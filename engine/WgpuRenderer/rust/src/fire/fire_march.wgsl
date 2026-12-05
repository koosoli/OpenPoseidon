// FIRE-001: the fire volumes drawn into the lit scene.
//
// Port of the camera march and shading of dgreenheck/threejs-fire-pro @ c284f0b1 (MIT,
// (c) 2026 Daniel Greenheck; see CREDITS.md): volume-march.wgsl (front-to-back integration with
// the analytic step integral, jittered samples), fire-emission.wgsl (smoke absorption and
// scattering, flame absorption from its glow, Kirchhoff emission j = sigma_a B(T) with the
// temperature from heat and the blackbody table of blackbody.ts) and the sun lobe of
// fireProDirect.
//
// What OP changes: one full-screen pass over up to twelve dense boxes (six burning, the rest smoke thinning out), nearest first; the march
// stops at OP's reversed-Z scene depth; the smoke is lit by OP's sun and ambient with a short
// march toward the sun through the same box for its self-shadow (Fire Pro: a light volume).

const MAX_FIRES: u32 = 12u;

struct Box {
    origin_cell: vec4<f32>, // min corner relative to the camera (m), w: cell size
    dims_fade: vec4<f32>,   // nx, ny, nz, fade in (0..1)
    smoke: vec4<f32>,       // smoke colour (linear albedo), w: density (1/m per unit)
    frame: vec4<f32>,       // the frame's pivot (camera-relative), w: its turn about +y (rad)
    look: vec4<f32>,        // FIRE-002: brightness, soot glow, flame opacity (1/m), temperature (K)
    grey: vec4<f32>,        // FIRE-002: the albedo of the smoke's grey share (fields .w); w: SMOKE-LOOK Angstrom exponent
};

struct MarchParams {
    boxes: array<Box, 12>,
    inv_view_proj: mat4x4<f32>, // camera-relative
    sizes: vec4<f32>,           // render width, height, box count, time
    sun_dir: vec4<f32>,         // toward the sun, w: Henyey-Greenstein g
    sun_radiance: vec4<f32>,    // w: smoke self-shadow density
    ambient: vec4<f32>,         // w: FIRE-MS strength (fire/mod.rs fire_ms)
    // SMOKE-LOOK (fire/mod.rs smoke_look_bits): back-lobe weight, soot emissivity exponent, sky
    // diffusion (1/0), FIRE-FOLDS strength (fire/mod.rs fire_folds)
    smoke: vec4<f32>,
    fire: vec4<f32>,            // temperature (K), brightness, flame opacity (1/m), gain
    // BOOM-005: muzzle flashes, two vec4 each: (muzzle camera-relative, age s), (barrel, size)
    flashes: array<vec4<f32>, 16>,
    flash_info: vec4<f32>,      // x: count, y: FIRE-SMOOTH on, z: gain, w: FIRE-LIGHT on
    // P0 (force-field-vfx-threejs, MIT, (c) 2026 lejrimostfa, ideas ported): x hold-hue k, y smoke-body edge,
    // z relief, w fire-colour curve share; 0 = off each (fire/mod.rs look2)
    look2: vec4<f32>,
    // x: P0-3 flame body (0 off); y: FIRE-JANGA soot edge (0 off), z: FIRE-JANGA hot core (0 off; FIRE-JANGA-2:
    // also the hot gas's thinner flame body and the hold-hue split in fs_fire), w: DUST-OPACITY (0 off)
    look3: vec4<f32>,
    // PLUME-LOOK (fire/mod.rs fire_plume_look; every switch off by default): look4 = (soot albedo 0 off, shadow density
    // factor, shadow taps 0 = as before, shadow length factor), look5 = (ambient factor, sky shadow 0 off, powder 0 off,
    // density contrast 0 off), look6 = (any switch on, every box, blast slots bit mask, MARCH-SKIP on)
    look4: vec4<f32>,
    look5: vec4<f32>,
    look6: vec4<f32>,
    // SMOKE-GREY-2 (fire/mod.rs fire_big_smoke_look; blast boxes only): x soot albedo floor after SOOT_EDGE in cold gas
    // (0 off), y SOOT_EDGE on the soot share alone (1/0), z FIRE-MS factor (1 = as before)
    look7: vec4<f32>,
    // FIRE-ORIGINAL (fire/mod.rs flame_look; MrDudeX 2026-11-30, fire as before VFX): x the slots the VFX smoke levers act
    // on (bit i = slot i: explosion, thrown earth, plain smoke; every box with WGR_DUDEX_FIRE), y FIRE-FOLDS on the flame
    // (1/0), z FIRE-JANGA's soot-edge cut on the soot glow (1/0), w unused
    look8: vec4<f32>,
};

@group(0) @binding(0) var<uniform> M: MarchParams;

// FIRE-ORIGINAL: the VFX smoke levers (EDGE, RELIEF, SOOT_EDGE albedo, DUST-OPACITY, FIRE-MS, FIRE-SCATTER, the smoke
// folds, FIRE-DUST-COLD) act on box slot i. Off for a burning wreck, a camp fire, a wreck's column and a crater's
// smoulder unless WGR_DUDEX_FIRE: those draw as at 802ae8743.
fn vfxBox(i: u32) -> bool {
    return ((u32(M.look8.x) >> i) & 1u) != 0u;
}
@group(0) @binding(1) var lin: sampler;
@group(0) @binding(2) var depthTex: texture_depth_2d;
@group(0) @binding(3) var lut: texture_2d<f32>;
@group(0) @binding(4) var field0: texture_3d<f32>;
@group(0) @binding(5) var field1: texture_3d<f32>;
@group(0) @binding(6) var field2: texture_3d<f32>;
@group(0) @binding(7) var field3: texture_3d<f32>;
@group(0) @binding(8) var field4: texture_3d<f32>;
@group(0) @binding(9) var field5: texture_3d<f32>;
@group(0) @binding(10) var field6: texture_3d<f32>;
@group(0) @binding(11) var field7: texture_3d<f32>;
@group(0) @binding(12) var field8: texture_3d<f32>;
@group(0) @binding(13) var field9: texture_3d<f32>;
@group(0) @binding(14) var field10: texture_3d<f32>;
@group(0) @binding(15) var field11: texture_3d<f32>;
// FIRE-LIGHT: each box's light volume (fire_sim.wgsl cs_light), when flash_info.w > 0.5
@group(0) @binding(16) var light0: texture_3d<f32>;
@group(0) @binding(17) var light1: texture_3d<f32>;
@group(0) @binding(18) var light2: texture_3d<f32>;
@group(0) @binding(19) var light3: texture_3d<f32>;
@group(0) @binding(20) var light4: texture_3d<f32>;
@group(0) @binding(21) var light5: texture_3d<f32>;
@group(0) @binding(22) var light6: texture_3d<f32>;
@group(0) @binding(23) var light7: texture_3d<f32>;
@group(0) @binding(24) var light8: texture_3d<f32>;
@group(0) @binding(25) var light9: texture_3d<f32>;
@group(0) @binding(26) var light10: texture_3d<f32>;
@group(0) @binding(27) var light11: texture_3d<f32>;

@vertex
fn vs_fullscreen(@builtin(vertex_index) vi: u32) -> @builtin(position) vec4<f32> {
    let x = f32((vi << 1u) & 2u) * 2.0 - 1.0;
    let y = f32(vi & 2u) * 2.0 - 1.0;
    return vec4<f32>(x, y, 0.0, 1.0);
}

fn unproject(ndc: vec2<f32>, depth_rev: f32) -> vec3<f32> {
    let p = M.inv_view_proj * vec4<f32>(ndc, 1.0 - depth_rev, 1.0);
    return p.xyz / p.w;
}

fn sampleField(i: u32, q: vec3<f32>) -> vec4<f32> {
    switch i {
        case 0u: { return textureSampleLevel(field0, lin, q, 0.0); }
        case 1u: { return textureSampleLevel(field1, lin, q, 0.0); }
        case 2u: { return textureSampleLevel(field2, lin, q, 0.0); }
        case 3u: { return textureSampleLevel(field3, lin, q, 0.0); }
        case 4u: { return textureSampleLevel(field4, lin, q, 0.0); }
        case 5u: { return textureSampleLevel(field5, lin, q, 0.0); }
        case 6u: { return textureSampleLevel(field6, lin, q, 0.0); }
        case 7u: { return textureSampleLevel(field7, lin, q, 0.0); }
        case 8u: { return textureSampleLevel(field8, lin, q, 0.0); }
        case 9u: { return textureSampleLevel(field9, lin, q, 0.0); }
        case 10u: { return textureSampleLevel(field10, lin, q, 0.0); }
        default: { return textureSampleLevel(field11, lin, q, 0.0); }
    }
}

fn sampleLight(i: u32, q: vec3<f32>) -> vec4<f32> {
    switch i {
        case 0u: { return textureSampleLevel(light0, lin, q, 0.0); }
        case 1u: { return textureSampleLevel(light1, lin, q, 0.0); }
        case 2u: { return textureSampleLevel(light2, lin, q, 0.0); }
        case 3u: { return textureSampleLevel(light3, lin, q, 0.0); }
        case 4u: { return textureSampleLevel(light4, lin, q, 0.0); }
        case 5u: { return textureSampleLevel(light5, lin, q, 0.0); }
        case 6u: { return textureSampleLevel(light6, lin, q, 0.0); }
        case 7u: { return textureSampleLevel(light7, lin, q, 0.0); }
        case 8u: { return textureSampleLevel(light8, lin, q, 0.0); }
        case 9u: { return textureSampleLevel(light9, lin, q, 0.0); }
        case 10u: { return textureSampleLevel(light10, lin, q, 0.0); }
        default: { return textureSampleLevel(light11, lin, q, 0.0); }
    }
}

// a camera-relative point / direction in box i's frame (a plume box is turned to the wind about
// the vertical through its source; an upright box's turn is 0 and this is the identity)
fn toBox(i: u32, rel: vec3<f32>) -> vec3<f32> {
    let f = M.boxes[i].frame;
    let cs = vec2<f32>(cos(f.w), sin(f.w));
    let d = rel.xz - f.xz;
    return vec3<f32>(f.x + d.x * cs.x + d.y * cs.y, rel.y, f.z - d.x * cs.y + d.y * cs.x);
}
fn dirToBox(i: u32, dir: vec3<f32>) -> vec3<f32> {
    let cs = vec2<f32>(cos(M.boxes[i].frame.w), sin(M.boxes[i].frame.w));
    return vec3<f32>(dir.x * cs.x + dir.z * cs.y, dir.y, -dir.x * cs.y + dir.z * cs.x);
}
// box i's texture coordinates of camera-relative `rel`
fn boxQ(i: u32, rel: vec3<f32>) -> vec3<f32> {
    let b = M.boxes[i];
    return (toBox(i, rel) - b.origin_cell.xyz) / (b.dims_fade.xyz * b.origin_cell.w);
}

// the fade at the box's sides and top, so the box never shows (the bottom stands on the ground
// and keeps its edge). In a strong wind the plume leans into the downwind wall and the top, and a
// fade over a tenth of the box, flat as the wall, still drew its straight edge through the smoke
// (owner, 2026-10-26: "make sure if there is a lot of wind, that the bounding box limit of the
// fire does not become obvious"): the fade is wider, and its edge is warped by a slowly drifting
// ripple about a twelfth of the box deep, so where the smoke thins is not a plane.
fn boxFade(q: vec3<f32>) -> f32 {
    let t = M.sizes.w;
    // (2026-10-26, owner: "i still see the end of the bounding box") wider still, a finer and faster
    // ripple on top of the broad one, and the density thinned gradually (a squared smoothstep) so no
    // single surface carries the cut: the top of a tall column dissolves over its upper 45%
    let warp = 0.06 * (sin(dot(q, vec3<f32>(9.1, 6.3, 7.7)) + t * 0.9)
        + sin(dot(q, vec3<f32>(-5.3, 11.2, 8.4)) - t * 0.7) * 0.6
        + sin(dot(q, vec3<f32>(13.7, -4.1, -10.9)) + t * 1.3) * 0.4)
        + 0.03 * sin(dot(q, vec3<f32>(31.0, 23.0, -27.0)) + t * 2.1);
    let side = min(min(q.x, 1.0 - q.x), min(q.z, 1.0 - q.z)) + warp;
    let top = 1.0 - q.y + warp;
    let fs = smoothstep(0.0, 0.22, side);
    let ft = smoothstep(0.0, 0.45, top);
    return fs * fs * ft * ft;
}

// the field at camera-relative `rel`, faded out at the box's sides and top (boxFade)
fn fieldAt(i: u32, rel: vec3<f32>) -> vec4<f32> {
    let b = M.boxes[i];
    let q = boxQ(i, rel);
    if (any(q < vec3<f32>(0.0)) || any(q > vec3<f32>(1.0))) { return vec4<f32>(0.0); }
    let fade = boxFade(q) * b.dims_fade.w;
    let f = sampleField(i, q);
    return vec4<f32>(f.x * fade, f.y, f.z * fade, f.w * fade);
}

// MARCH-SKIP (look6.w > 0.5; WGR_FIRE_MARCH_SKIP=0 off): fieldAt for a view-ray sample at box coordinates `q`, whose
// softened smoke and glow (`soft` on the smoke, as marchRay applies it) is `limit` or less -- the march draws nothing
// for such a sample -- skips the box fade, whose five sines were most of what an empty sample cost. Exact: the fade and
// `soft` only scale the sample down (both in 0..1, glow() rises with its input), so a sample under the limit raw is
// under it faded; and one under the limit never takes FIRE-SMOOTH's cubic path either (that needs a glow of 0.01).
// The caller steps `q` along the ray (box coordinates are affine in the ray's t) instead of turning every sample
// into the box frame (a cos and a sin each).
fn fieldAtMarchQ(i: u32, q: vec3<f32>, soft: f32, limit: f32) -> vec4<f32> {
    if (any(q < vec3<f32>(0.0)) || any(q > vec3<f32>(1.0))) { return vec4<f32>(0.0); }
    let f = sampleField(i, q);
    if (max(f.x, 0.0) * soft + glow(f.z) <= limit) { return vec4<f32>(0.0); }
    let fade = boxFade(q) * M.boxes[i].dims_fade.w;
    return vec4<f32>(f.x * fade, f.y, f.z * fade, f.w * fade);
}

// FIRE-SMOOTH (flash_info.y > 0.5): the field reconstructed with a cubic B-spline from 8 trilinear
// fetches (Sigg & Hadwiger, GPU Gems 2 ch. 20; Fire Pro's volume-reconstruction.wgsl), used where
// a sample shows flame. Trilinear heat has a kink at every cell face and the black-body colour
// turns each kink into a visible band across the flame.
fn fieldAtCubic(i: u32, rel: vec3<f32>) -> vec4<f32> {
    let b = M.boxes[i];
    let q = boxQ(i, rel);
    if (any(q < vec3<f32>(0.0)) || any(q > vec3<f32>(1.0))) { return vec4<f32>(0.0); }
    let fade = boxFade(q) * b.dims_fade.w;
    let n = b.dims_fade.xyz;
    let st = q * n - 0.5;
    let fr = fract(st);
    let w0 = (1.0 - fr) * (1.0 - fr) * (1.0 - fr) / 6.0;
    let w1 = (4.0 - 6.0 * fr * fr + 3.0 * fr * fr * fr) / 6.0;
    let w2 = (1.0 + 3.0 * fr + 3.0 * fr * fr - 3.0 * fr * fr * fr) / 6.0;
    let w3 = fr * fr * fr / 6.0;
    let g0 = w0 + w1;
    let g1 = w2 + w3;
    let c0 = (floor(st) - 1.0 + w1 / g0 + 0.5) / n;
    let c1 = (floor(st) + 1.0 + w3 / g1 + 0.5) / n;
    var f = vec4<f32>(0.0);
    for (var k = 0; k < 8; k++) {
        let o = vec3<bool>((k & 1) != 0, (k & 2) != 0, (k & 4) != 0);
        let c = select(c0, c1, o);
        let w = select(g0, g1, o);
        f += sampleField(i, c) * (w.x * w.y * w.z);
    }
    return vec4<f32>(f.x * fade, f.y, f.z * fade, f.w * fade);
}

fn boxSpan(i: u32, dirWorld: vec3<f32>) -> vec2<f32> {
    let b = M.boxes[i];
    let dir = dirToBox(i, dirWorld);
    let lo = b.origin_cell.xyz - toBox(i, vec3<f32>(0.0));
    let hi = lo + b.dims_fade.xyz * b.origin_cell.w;
    let inv = 1.0 / select(vec3<f32>(1e-6), dir, abs(dir) > vec3<f32>(1e-6));
    let t0 = lo * inv;
    let t1 = hi * inv;
    let tmin = min(t0, t1);
    let tmax = max(t0, t1);
    return vec2<f32>(max(max(max(tmin.x, tmin.y), tmin.z), 0.0), min(min(tmax.x, tmax.y), tmax.z));
}

// FIRE-FOLDS (MrDudeX, 2026-11-18; M.smoke.w the strength, 0: off): sub-cell detail in the march.
// The owner, 16.11.: the fireball's first half second is smooth, its eddies and soot folds missing.
// The grid cannot hold them (a cell is 10-20 cm, a fold a few cm) and the froxel path's FIRE-DETAIL
// went with the froxels (off since ce14898). Two octaves of value noise, in the box's own frame and
// rising slowly through it, break the smoke into folds and the flame's edge into tongues; the mean
// is kept, so the amount of smoke and fire does not change.
fn fhash(p: vec3<f32>) -> f32 {
    let q = fract(p * vec3<f32>(0.1031, 0.1030, 0.0973));
    let r = q + dot(q, q.yxz + 33.33);
    return fract((r.x + r.y) * r.z);
}
fn fnoise(p: vec3<f32>) -> f32 {
    let i = floor(p);
    let f = fract(p);
    let u = f * f * (3.0 - 2.0 * f);
    let a = mix(mix(fhash(i), fhash(i + vec3<f32>(1.0, 0.0, 0.0)), u.x),
                mix(fhash(i + vec3<f32>(0.0, 1.0, 0.0)), fhash(i + vec3<f32>(1.0, 1.0, 0.0)), u.x), u.y);
    let b = mix(mix(fhash(i + vec3<f32>(0.0, 0.0, 1.0)), fhash(i + vec3<f32>(1.0, 0.0, 1.0)), u.x),
                mix(fhash(i + vec3<f32>(0.0, 1.0, 1.0)), fhash(i + vec3<f32>(1.0, 1.0, 1.0)), u.x), u.y);
    return mix(a, b, u.z);
}
// the factor (mean ~1) on the smoke (x) and on the flame's glow (y) at camera-relative `rel`
fn folds(i: u32, rel: vec3<f32>) -> vec2<f32> {
    let amount = M.smoke.w;
    if (amount <= 0.0) { return vec2<f32>(1.0); }
    let cell = M.boxes[i].origin_cell.w;
    let t = M.sizes.w;
    // metres in the box's frame, in units of three cells; the detail climbs with the hot gas
    let p = (toBox(i, rel) - M.boxes[i].origin_cell.xyz) / (3.0 * cell) - vec3<f32>(0.0, t * 0.9, 0.0);
    let n1 = fnoise(p + vec3<f32>(0.0, 0.0, t * 0.3));
    let n2 = fnoise(p * 2.6 + vec3<f32>(5.2, 1.3, 8.7) - vec3<f32>(t * 0.5, 0.0, 0.0));
    let n = 0.62 * n1 + 0.38 * n2; // ~0.5 on average, 0.15..0.85 in practice
    // smoke: folds (dense ridges, thin troughs); flame: tongues, a harder cut
    let smoke = clamp(1.0 + amount * 1.6 * (n - 0.5), 0.0, 2.0);
    let flame = clamp(1.0 + amount * 2.4 * (n - 0.5), 0.0, 2.2);
    return vec2<f32>(smoke, flame);
}

// fire-emission.wgsl fireProGlow
fn glow(life: f32) -> f32 { return clamp(life * 5.0, 0.0, 1.0); }

// fireProEmission: thermal emission of the flame and the hot soot (look: the box's own
// brightness, soot glow, flame opacity and temperature)
fn emission(f: vec4<f32>, smoke: vec4<f32>, look: vec4<f32>) -> vec3<f32> {
    return emissionJ(f, smoke, look, 1.0, true);
}

// FIRE-ORIGINAL: the emission of box slot i (FIRE-DUST-COLD only in the VFX smoke boxes, see vfxBox)
fn emissionBox(i: u32, f: vec4<f32>, smoke: vec4<f32>, look: vec4<f32>) -> vec3<f32> {
    return emissionJ(f, smoke, look, 1.0, vfxBox(i));
}

// FIRE-JANGA-2: the hot-core share (0..1) of the last emissionJ call with `janga` 1 (0 otherwise); marchRay sums the
// emission's luminance by it, so fs_fire can tell a core pixel from a rim pixel (see the hold-hue there)
var<private> g_coreW: f32 = 0.0;

// FIRE-JANGA-2 (WGR_FIRE_CORE, M.look3.z, 0..2): how far the gas at `heat` belongs to the hot core. FIRE-JANGA's
// fixed 0.6..0.92 heat share was reached only by the source cells for a tenth of a second (a blast's heat is
// 30/s over a ~0.2 s charge, spread by the expansion: a few units, heat share 0.5-0.7 in the ball); the band now
// comes down with the value (1: 0.49..0.82, 2: 0.38..0.72).
fn coreWeight(heat: f32) -> f32 {
    let c = min(M.look3.z, 2.0);
    let h = max(0.0, heat);
    return smoothstep(0.6 - 0.11 * c, 0.92 - 0.1 * c, h / (h + 2.0));
}

// FIRE-JANGA (2026-11-25; reference: a JangaFX EmberGen ground explosion rendered in Blender): `janga` 1 applies the
// soot-edge and hot-core switches (M.look3.y / .z, 0 = off each, then bit-identical to before); the FIRE-SCATTER
// ember glow passes 0, so its red nests in the dust stay as they were.
fn emissionJ(f: vec4<f32>, smoke: vec4<f32>, look: vec4<f32>, janga: f32, vfx: bool) -> vec3<f32> {
    g_coreW = 0.0;
    let absorption = (vec3<f32>(1.0) - smoke.xyz) * max(0.0, f.x) * smoke.w;
    // FIRE-DUST-COLD (r84/r85, 2026-11-24): the grey share is pulverised wall, not soot -- it does not glow with the
    // heat as soot does. With the spike groups' dust three times thicker, the whole cloud a second on burned orange
    // like flame (r85: the same with the scatter glow at 0.4); the reference's dust stays grey, red only in nests.
    let greyShare = clamp(f.w / max(f.x, 1e-4), 0.0, 1.0);
    let heat = max(0.0, f.y);
    let heatN = heat / (heat + 2.0);
    // (FIRE-ORIGINAL: only in the VFX smoke boxes -- a wreck's grey share glowed as soot at 802ae8743)
    var sootGlow = absorption * look.y;
    if (vfx) { sootGlow = sootGlow * (1.0 - 0.9 * greyShare); }
    // FIRE-JANGA soot edge (WGR_FIRE_SOOT_EDGE, M.look3.y, 0..2): the soot only glows where the gas is still hot; below
    // that it is black at once. Without it the soot glows down to the coolest gas and the fireball wears a broad
    // orange rim; the reference goes from orange flame straight to near-black soot. The threshold rises and the ramp
    // narrows with the value (1: heat share 0.15..0.40, 2: 0.30..0.47).
    // (FIRE-ORIGINAL: this cut sets the flame's brightness -- only with WGR_DUDEX_FIRE, look8.z)
    if (janga > 0.0 && M.look3.y > 0.0 && M.look8.z > 0.5) {
        let e = min(M.look3.y, 2.0);
        let lo = 0.15 * e;
        let k = smoothstep(lo, lo + 0.5 / (1.0 + e), heatN);
        sootGlow = sootGlow * mix(1.0, k, min(e, 1.0));
    }
    let source = sootGlow + vec3<f32>(glow(f.z) * look.z);
    if (all(source == vec3<f32>(0.0))) { return vec3<f32>(0.0); }
    let kelvin = 800.0 + heat / (heat + 2.0) * (look.w - 800.0);
    let size = f32(textureDimensions(lut).x);
    let u = (clamp((kelvin - 500.0) / 9500.0, 0.0, 1.0) * (size - 1.0) + 0.5) / size;
    let spectrum = textureSampleLevel(lut, lin, vec2<f32>(u, 0.5), 0.0);
    var thermal = spectrum.rgb * exp2(clamp(spectrum.a, -24.0, 10.0));
    // P0-1 FIRE-COLOUR (force-field optics fireColor, MIT, (c) 2026 lejrimostfa): the flame's hue from a curve -- red
    // rims, orange through most of the fire, yellow, white only in the hottest core -- instead of the black body's,
    // which goes yellow-white early; the black body's brightness is kept, only the colour moves
    if (M.look2.w > 0.0) {
        let tt = 2.1 * heat / (heat + 2.0);
        let red = vec3<f32>(1.0, 0.03, 0.015);
        let orange = vec3<f32>(1.0, 0.2, 0.015);
        let yellow = vec3<f32>(1.0, 0.42, 0.05);
        let white = vec3<f32>(1.0, 0.72, 0.32);
        let curve = mix(mix(mix(red, orange, smoothstep(0.16, 0.5, tt)), yellow, smoothstep(0.75, 1.25, tt)), white, smoothstep(1.4, 2.1, tt));
        let lw = vec3<f32>(0.2126, 0.7152, 0.0722);
        let recoloured = curve / max(dot(curve, lw), 1e-4) * dot(thermal, lw);
        thermal = mix(thermal, recoloured, M.look2.w);
    }
    // FIRE-JANGA hot core (WGR_FIRE_CORE, M.look3.z, 0..2): where the gas is hottest (coreWeight) the colour goes on
    // to a yellow-white and the light grows, up to 1 + 1.5 x the value.
    // FIRE-JANGA-2 (2026-11-25, the owner's capture: CORE=2 left the ball an even yellow-orange lump): a brighter,
    // whiter core alone could not show -- (1) the hold-hue in fs_fire (k 0.22) squeezes every bright pixel to the same
    // peak of 1/k = 4.5 along its own hue, so a fireball's emission (look.x 5 x the black body, far above 4.5) comes
    // out one flat brightness and the core's 1 + 1.5c is divided away again; (2) the flame body (look3.x 4: five
    // times the flame's opacity) stops the eye in the ball's outer, cooler layer, so the core is not on screen at
    // all; (3) the old band (heat share 0.6..0.92) was rarely reached. Now: the band lower (coreWeight), the rim
    // below it darker and redder, the hot gas's flame body thinner (marchRay), and the hold-hue's peak raised for the
    // core's share of a pixel's light and lowered for the rim's (fs_fire) -- a contrast inside to outside, not only
    // more light.
    if (janga > 0.0 && M.look3.z > 0.0) {
        let c = min(M.look3.z, 2.0);
        let ce = min(c, 1.0);
        let wc = coreWeight(heat);
        let lw = vec3<f32>(0.2126, 0.7152, 0.0722);
        let hot = vec3<f32>(1.0, 0.93, 0.80);
        let deep = vec3<f32>(1.0, 0.13, 0.012);
        let lum = dot(thermal, lw);
        let whiteAtLum = hot / dot(hot, lw) * lum;
        let deepAtLum = deep / dot(deep, lw) * lum;
        // the rim: toward a deep orange-red and down to 1 / (1 + 0.6c) of its light
        let rimHue = mix(thermal, deepAtLum, 0.3 * ce * (1.0 - wc));
        thermal = mix(rimHue, whiteAtLum, ce * wc) * ((1.0 + 1.5 * c * wc) / (1.0 + 0.6 * c * (1.0 - wc)));
        g_coreW = ce * wc;
    }
    return thermal * sootTilt() * source * look.x * M.fire.w;
}

// SMOKE-LOOK 4: soot does not radiate as a black body: its emissivity falls as lambda^-1.39
// (openvdb's 'soot' emission spectrum), which tilts the flame from red toward orange and yellow.
// Normalised to equal luminance, so only the colour moves.
fn sootTilt() -> vec3<f32> {
    let e = M.smoke.y;
    if (e <= 0.0) { return vec3<f32>(1.0); }
    // log2 of 650 / 550 and 450 / 550 (the red and blue channels against green)
    let w = exp2(-e * vec3<f32>(0.2410, 0.0, -0.2895));
    return w / dot(w, vec3<f32>(0.2126, 0.7152, 0.0722));
}

// SMOKE-LOOK 1: per-channel extinction relative to 550 nm, (lambda / 550)^-angstrom
fn spectralScale(angstrom: f32) -> vec3<f32> {
    return exp2(-angstrom * vec3<f32>(0.2410, 0.0, -0.2895));
}

// SMOKE-LOOK 2: the sun lobe's Henyey-Greenstein (unnormalised, as fireProDirect) with a weak back
// lobe (g -0.3) at weight M.smoke.x
fn hgUn(g: f32, mu: f32) -> f32 {
    return (1.0 - g * g) / pow(max(0.05, 1.0 + g * g - 2.0 * g * mu), 1.5);
}
fn sunLobe(g: f32, mu: f32) -> f32 {
    return mix(hgUn(g, mu), hgUn(-0.3, mu), M.smoke.x);
}

// ---- BOOM-005: the muzzle flash, calculated ------------------------------------------------
// (owner, 2026-10-19: "it must not look like a cartoony texture but should be calculated")
// No sheet and no sprite: an emission field marched like the fire, its light the blackbody
// radiance of the gas's temperature (the same table). What leaves a rifle's muzzle, in the
// local frame (x along the barrel, metres for a rifle; `size` scales it):
//   primary flash   -- the propellant gas at the exit, white-hot (~3400 K), a few cm, round the
//                      first shock cell (the Mach disc) ~3.5 cm out;
//   port jets       -- the flash hider's slots blow 4-5 thin jets out sideways and forward,
//                      cooling as they spread;
//   secondary flash -- a decimetre or two out the fuel-rich gas meets the air and burns: a
//                      larger, turbulent, cooler (1900-2400 K) orange-yellow cloud, the bulk of
//                      what one sees. It grows as the frame goes on.
// A 60 fps frame lasts longer than the flash itself (~2-10 ms), so like a camera the frame
// the shot falls in shows all of it; it is gone within two more.
fn flashHash(p: vec3<i32>, salt: u32) -> f32 {
    var h = (bitcast<u32>(p.x) * 1597334677u) ^ (bitcast<u32>(p.y) * 3812015801u) ^ (bitcast<u32>(p.z) * 2798796415u) ^ salt;
    h = (h ^ (h >> 16u)) * 2246822519u;
    h = (h ^ (h >> 13u)) * 3266489917u;
    return f32((h ^ (h >> 16u)) & 0x00ffffffu) / 16777215.0;
}
fn flashNoise(p: vec3<f32>, salt: u32) -> f32 {
    let i = vec3<i32>(floor(p));
    let f = fract(p);
    let u = f * f * (3.0 - 2.0 * f);
    let a = mix(mix(flashHash(i, salt), flashHash(i + vec3<i32>(1, 0, 0), salt), u.x),
                mix(flashHash(i + vec3<i32>(0, 1, 0), salt), flashHash(i + vec3<i32>(1, 1, 0), salt), u.x), u.y);
    let b = mix(mix(flashHash(i + vec3<i32>(0, 0, 1), salt), flashHash(i + vec3<i32>(1, 0, 1), salt), u.x),
                mix(flashHash(i + vec3<i32>(0, 1, 1), salt), flashHash(i + vec3<i32>(1, 1, 1), salt), u.x), u.y);
    return mix(a, b, u.z);
}
fn blackbody(kelvin: f32) -> vec3<f32> {
    let size = f32(textureDimensions(lut).x);
    let u = (clamp((kelvin - 500.0) / 9500.0, 0.0, 1.0) * (size - 1.0) + 0.5) / size;
    let spectrum = textureSampleLevel(lut, lin, vec2<f32>(u, 0.5), 0.0);
    return spectrum.rgb * exp2(clamp(spectrum.a, -24.0, 10.0));
}
// (emission density 1/m, temperature K) at local point q (metres / size)
fn flashField(q: vec3<f32>, grow: f32, salt: u32) -> vec2<f32> {
    let rho2 = q.y * q.y + q.z * q.z;
    // primary flash round the first shock cell
    let c = q - vec3<f32>(0.035, 0.0, 0.0);
    // (first capture, 2026-10-19: at 140 the core outshone everything and bloomed into a round
    // white blob; the hider's star is what a rifle flash looks like in daylight)
    let core = 75.0 * exp(-dot(c, c) / (0.014 * 0.014));
    // the gas column out of the bore, widening
    let r0 = 0.006 + 0.12 * max(q.x, 0.0);
    let bore = 60.0 * exp(-rho2 / (r0 * r0)) * (1.0 - smoothstep(0.0, 0.07, q.x)) * step(-0.005, q.x);
    // the hider's port jets
    let ports = 4.0 + floor(flashHash(vec3<i32>(7, 3, 1), salt) * 2.0);
    let turn = flashHash(vec3<i32>(1, 9, 4), salt) * 6.2831853;
    var jets = 0.0;
    for (var k = 0.0; k < ports; k += 1.0) {
        let a = turn + k * 6.2831853 / ports;
        let j = normalize(vec3<f32>(0.55, cos(a), sin(a)));
        let s = dot(q, j);
        // each jet its own length: the prongs of the star are never even
        let reach = 0.08 + 0.06 * flashHash(vec3<i32>(i32(k), 5, 2), salt);
        if (s <= 0.0 || s > reach) { continue; }
        let perp = q - j * s;
        let r = 0.003 + 0.07 * s;
        jets += 120.0 * exp(-dot(perp, perp) / (r * r)) * (1.0 - s / reach);
    }
    // the secondary flash: an ellipsoid out ahead, eaten into tongues by turbulence
    let centre = vec3<f32>(0.11 * grow, 0.0, 0.0);
    let e = (q - centre) / vec3<f32>(0.10 * grow, 0.04 * grow, 0.04 * grow);
    let n = 0.55 * flashNoise(q * 38.0, salt) + 0.3 * flashNoise(q * 85.0 + vec3<f32>(3.1, 7.7, 1.3), salt)
          + 0.15 * flashNoise(q * 170.0, salt);
    let body = 1.0 - dot(e, e);
    let burn = 16.0 * smoothstep(0.1, 0.5, body + 1.2 * (n - 0.5));
    let density = core + bore + jets + burn;
    if (density < 0.01) { return vec2<f32>(0.0); }
    // temperature: the density-weighted mix of the parts (one table lookup per sample)
    // (the ports' gas is nearly as hot as the bore's: at 2400 K the jets were invisible beside a
    // 3200 K core -- blackbody brightness falls steeply with temperature)
    let kelvin = (core * 3000.0 + bore * 2950.0 + jets * 2850.0 + burn * (2100.0 + 400.0 * n)) / density;
    return vec2<f32>(density, kelvin);
}
// the flashes' light along the ray (nearer than any fire in practice: added in front)
fn flashRadiance(dir: vec3<f32>, limit: f32, jitter: f32) -> vec3<f32> {
    let count = u32(M.flash_info.x);
    var sum = vec3<f32>(0.0);
    for (var i = 0u; i < count; i++) {
        let a = M.flashes[2u * i];
        let b = M.flashes[2u * i + 1u];
        let age = a.w;
        let fade = select(exp(-(age - 0.017) / 0.008), 1.0, age < 0.017);
        if (fade < 0.01) { continue; }
        let size = b.w;
        let grow = 1.0 + 1.2 * clamp(age / 0.02, 0.0, 1.0);
        let fwd = normalize(b.xyz);
        let centre = a.xyz + fwd * (0.09 * size * grow);
        let radius = 0.15 * size * grow;
        // the ray against the flash's bounding sphere
        let tc = dot(centre, dir);
        let d2 = dot(centre, centre) - tc * tc;
        if (d2 > radius * radius) { continue; }
        let half = sqrt(radius * radius - d2);
        let t0 = max(tc - half, 0.0);
        let t1 = min(tc + half, limit);
        if (t1 <= t0) { continue; }
        // the barrel frame
        var side = cross(fwd, vec3<f32>(0.0, 1.0, 0.0));
        if (dot(side, side) < 1e-4) { side = cross(fwd, vec3<f32>(1.0, 0.0, 0.0)); }
        side = normalize(side);
        let up = cross(side, fwd);
        // every shot shaped differently: seeded from where it was fired (camera-relative, so
        // it also changes as the shooter moves)
        let salt = bitcast<u32>(a.x) ^ (bitcast<u32>(a.z) * 2654435761u) ^ bitcast<u32>(a.y);
        // ~5 mm steps: the port jets are 3-10 mm thick (28 steps over a 0.5 m sphere stepped
        // over them and left a haze); only the pixels round a muzzle pay for it
        let steps = 64u;
        let ds = (t1 - t0) / f32(steps);
        var light = vec3<f32>(0.0);
        for (var k = 0u; k < steps; k++) {
            let p = dir * (t0 + (f32(k) + jitter) * ds) - a.xyz;
            let q = vec3<f32>(dot(p, fwd), dot(p, side), dot(p, up)) / size;
            let f = flashField(q, grow, salt);
            if (f.x > 0.0) { light += blackbody(f.y) * (f.x * ds / size); }
        }
        sum += light * fade;
    }
    return sum * 0.012 * M.flash_info.z;
}

// optical depth toward the sun through the same box (four widening steps)
// optical depth along `dir` through the same box, in `taps` widening steps (a flame's box: 2,
// reaching ~7 cells; a plume's: 4, reaching ~26 cells -- Fire Pro reads a light volume instead)
// BOOM-008 (owner, 2026-10-19: "smoke from explosion should also create shadows"): the smoke's
// shadow on whatever the pixel shows. The sun's ray from the surface point through each box, its
// optical depth marched in 12 steps; the direct sun the surface had is cut by what gets through.
// (The cloud shadow map's smoke blobs are ~8 m a texel: an explosion's column fell between them.)
fn boxSpanFrom(i: u32, origin: vec3<f32>, dirWorld: vec3<f32>) -> vec2<f32> {
    let b = M.boxes[i];
    let dir = dirToBox(i, dirWorld);
    let lo = b.origin_cell.xyz - toBox(i, origin);
    let hi = lo + b.dims_fade.xyz * b.origin_cell.w;
    let inv = 1.0 / select(vec3<f32>(1e-6), dir, abs(dir) > vec3<f32>(1e-6));
    let t0 = lo * inv;
    let t1 = hi * inv;
    let tmin = min(t0, t1);
    let tmax = max(t0, t1);
    return vec2<f32>(max(max(max(tmin.x, tmin.y), tmin.z), 0.0), min(min(tmax.x, tmax.y), tmax.z));
}
fn smokeSunShadow(rel: vec3<f32>, count: u32) -> f32 {
    if (M.sun_dir.y <= 0.02) { return 1.0; }
    let sd = normalize(M.sun_dir.xyz);
    var trans = 1.0;
    for (var i = 0u; i < count; i++) {
        let s = boxSpanFrom(i, rel, sd);
        if (s.y <= s.x) { continue; }
        let ds = (s.y - s.x) / 12.0;
        var tau = 0.0;
        for (var k = 0u; k < 12u; k++) {
            tau += max(fieldAt(i, rel + sd * (s.x + (f32(k) + 0.5) * ds)).x, 0.0) * ds;
        }
        trans *= exp(-tau * M.boxes[i].smoke.w);
    }
    // on a sunny day about three quarters of what lights a surface is the direct sun
    return mix(1.0, trans, 0.75);
}

// PLUME-LOOK: the PLUME-LOOK switches act on box slot i (one is on, and the box is a blast's or WGR_FIRE_LOOK_ALL)
fn plumeLook(i: u32) -> bool {
    if (M.look6.x < 0.5) { return false; }
    return M.look6.y > 0.5 || ((u32(M.look6.z) >> i) & 1u) != 0u;
}

// PLUME-LOOK: shadowAlong with its taps' lengths times `lenK` and the density times `densK`
fn shadowAlongK(i: u32, rel: vec3<f32>, dir: vec3<f32>, taps: i32, lenK: f32, densK: f32) -> f32 {
    let cell = M.boxes[i].origin_cell.w;
    var tau = 0.0;
    var t = cell;
    for (var k = 0; k < taps; k++) {
        let ds = cell * (2.0 + f32(k) * 3.0) * lenK;
        tau += max(fieldAt(i, rel + dir * (t + ds * 0.5)).x, 0.0) * ds;
        t += ds;
    }
    return exp(-tau * densK * M.sun_radiance.w * M.boxes[i].smoke.w / 7.11);
}

fn shadowAlong(i: u32, rel: vec3<f32>, dir: vec3<f32>, taps: i32) -> f32 {
    let cell = M.boxes[i].origin_cell.w;
    var tau = 0.0;
    var t = cell;
    for (var k = 0; k < taps; k++) {
        let ds = cell * (2.0 + f32(k) * 3.0);
        tau += max(fieldAt(i, rel + dir * (t + ds * 0.5)).x, 0.0) * ds;
        t += ds;
    }
    return exp(-tau * M.sun_radiance.w * M.boxes[i].smoke.w / 7.11);
}

// What the boxes do to the ray through full-resolution pixel `px`: the light they add in front of
// the scene, how much of the scene still shows, and where along the ray (metres from the camera,
// weighted by the opacity each step took) the smoke that took it sits. fs_fire composites the
// first two; fs_fire_veil hands all three to the blended draws that come after (FIRE-VEIL).
struct MarchOut {
    radiance: vec3<f32>,
    transmittance: f32,
    at: f32,
    // FIRE-JANGA-2 (only summed while M.look3.z > 0): the luminance of the flame emission that reached the eye, all
    // of it and its hot-core share
    emis: f32,
    core: f32,
};

fn marchRay(px: vec2<f32>, ndc: vec2<f32>, dir: vec3<f32>) -> MarchOut {
    let count = u32(M.sizes.z);
    let depth = textureLoad(depthTex, vec2<i32>(px), 0);
    var limit = 1e9;
    if (depth > 1e-7) { limit = length(unproject(ndc, depth)); }
    var seed = vec3<u32>(vec2<u32>(px), u32(M.sizes.w * 60.0)) * 1664525u + 1013904223u;
    seed.x += seed.y * seed.z;
    seed ^= seed >> vec3<u32>(16u);
    seed.x += seed.y * seed.z;
    let jitter = f32(seed.x >> 8u) / 16777216.0;

    let mu = dot(dir, M.sun_dir.xyz);
    let g = M.sun_dir.w;
    let phase = sunLobe(g, mu);
    let direct = M.sun_radiance.rgb * (0.35 + phase * 0.3);
    let sunLit = M.sun_dir.y > 0.0 && max(direct.r, max(direct.g, direct.b)) > 0.02;

    var transmittance = 1.0;
    var atSum = 0.0;
    var opSum = 0.0;
    var emisSum = 0.0;
    var coreSum = 0.0;
    // BOOM-005: the muzzle flashes, pure emission (the gas is transparent), in front
    var radiance = flashRadiance(dir, limit, jitter);
    // boxes arrive nearest first (the CPU sorts them); they do not overlap in practice
    for (var i = 0u; i < count; i++) {
        let s = boxSpan(i, dir);
        let t0 = s.x;
        let t1 = min(s.y, limit);
        if (t1 <= t0 || transmittance < 0.008) { continue; }
        let cell = M.boxes[i].origin_cell.w;
        let len = t1 - t0;
        let steps = clamp(u32(ceil(len / cell)), 1u, 96u);
        let ds = len / f32(steps);
        // soft contact: smoke thins out over the last couple of cells before the ground or a wall
        // behind it, instead of ending in a hard cut where the volume meets the depth (owner,
        // 2026-10-31: "smoke must not clip into the terrain")
        let softDepth = max(2.0 * cell, 0.75);
        // MARCH-SKIP: the ray in box coordinates, q = q0 + dq t
        let skip = M.look6.w > 0.5;
        let q0 = boxQ(i, vec3<f32>(0.0));
        let dq = boxQ(i, dir) - q0;
        for (var k = 0u; k < steps; k++) {
            let tk = t0 + (f32(k) + jitter) * ds;
            let rel = dir * tk;
            let soft = clamp((limit - tk) / softDepth, 0.0, 1.0);
            var f: vec4<f32>;
            if (skip) { f = fieldAtMarchQ(i, q0 + dq * tk, soft, 0.002); } else { f = fieldAt(i, rel); }
            if (M.flash_info.y > 0.5 && glow(f.z) > 0.01) { f = fieldAtCubic(i, rel); }
            f.x *= soft;
            f.w *= soft;
            if (f.x + glow(f.z) > 0.002) {
                // FIRE-ORIGINAL: the smoke folds in the VFX smoke boxes only, the flame tongues only with look8.y
                let vfx = vfxBox(i);
                let fo = folds(i, rel);
                if (vfx) {
                    f.x *= fo.x;
                    f.w *= fo.x;
                }
                if (M.look8.y > 0.5) { f.z *= fo.y; }
                // the smoke's colour here: the box's, mixed toward grey by the grey share it carries
                let greyShare = clamp(f.w / max(f.x, 1e-4), 0.0, 1.0);
                let smoke = vec4<f32>(mix(M.boxes[i].smoke.xyz, M.boxes[i].grey.xyz, greyShare), M.boxes[i].smoke.w);
                // P0-2 SMOKE-BODY (force-field optics: sigma = rho^2 / (rho + edge)): thin haze fades and thick gas turns
                // solid, so the smoke reads as a body with an edge instead of a fog
                var rho = max(0.0, f.x);
                let pl = plumeLook(i);
                // PLUME-LOOK density contrast (WGR_FIRE_DENSITY_CONTRAST, M.look5.w): haze below half the value cut away,
                // full density from 1.5 x the value -- a sharp edge on the lobes (the view ray only)
                if (pl && M.look5.w > 0.0) { rho = rho * smoothstep(0.5 * M.look5.w, 1.5 * M.look5.w, rho); }
                if (vfx && M.look2.y > 0.0) { rho = rho * rho / (rho + M.look2.y) * (1.0 + M.look2.y); }
                // DUST-OPACITY (WGR_FIRE_DUST_OPACITY, M.look3.w, 0..1; Epic's Grid3D_Gas_DustExplosion renders its dust
                // over the density range 0-0.5 instead of 0-1): the grey dust share of the gas is twice as dense and
                // saturates at half the template's density (one of our units at WGR_FIRE_DUST_UNIT 2; fixed here) -- thin dust
                // ropes read solid, full cover from half density. The dust keeps its colour (the template's albedo 0.25
                // is its own dust's); the soot share, the shadows and the depth pass are unchanged.
                if (vfx && M.look3.w > 0.0) {
                    let wd = rho * greyShare;
                    rho = rho + min(M.look3.w, 1.0) * (2.0 * min(wd, 1.0) - wd);
                }
                let density = rho * smoke.w;
                var scattering = vec3<f32>(0.0);
                if (density > 0.0) {
                    // the self-shadow only matters while the sun is up
                    // a plume (bright, wide) needs the longer shadow march and its core darkened
                    // under the sky too; a flame's soot is lit by the fire anyway
                    let plume = M.boxes[i].dims_fade.w > 0.0 && smoke.x + smoke.y + smoke.z > 0.3;
                    // a plume's shadow reaches across the box (6 taps, ~57 cells): its far side and
                    // underside go dark, which is what gives smoke its shape in sunlight
                    let taps = select(2, 6, plume);
                    var sunVis = 1.0;
                    var skyVis = 1.0;
                    var fireLit = vec3<f32>(0.0);
                    // PLUME-LOOK albedo (WGR_FIRE_SMOKE_ALBEDO, M.look4.x): the soot share's albedo a fixed value in the
                    // box's hue (Epic 0.25; ours 0.022), the grey dust share as it was
                    var scatAlb = smoke.xyz;
                    if (pl && M.look4.x > 0.0) {
                        let base = M.boxes[i].smoke.xyz;
                        let hue = base / max((base.x + base.y + base.z) / 3.0, 1e-4);
                        scatAlb = mix(hue * M.look4.x, M.boxes[i].grey.xyz, greyShare);
                    }
                    if (M.flash_info.w > 0.5) {
                        // FIRE-LIGHT: one fetch of the light volume for the same shadows (the 2- or
                        // 6-tap sun reach, the plume's sky) the marches below take, plus the flames'
                        // own light on their smoke: their glow gathered around this point, in the
                        // box's flame colour and brightness (the emission's scale, fireProEmission)
                        let lv = sampleLight(i, boxQ(i, rel));
                        let k = M.sun_radiance.w * smoke.w / 7.11;
                        if (sunLit) {
                            if (pl) { sunVis = exp(-select(lv.x, lv.y, plume) * k * M.look4.y); } else { sunVis = exp(-select(lv.x, lv.y, plume) * k); }
                        }
                        if (plume) { skyVis = mix(0.1, 1.0, exp(-lv.z * k)); }
                        else if (pl && M.look5.y > 0.0) { skyVis = mix(1.0, mix(0.1, 1.0, exp(-lv.z * k)), M.look5.y); }
                        let lk = M.boxes[i].look;
                        fireLit = blackbody(lk.w) * (lv.w * lk.x * lk.z * M.fire.w);
                    } else {
                        if (sunLit) {
                            // PLUME-LOOK shadow (M.look4.yzw): taps, their length and the density toward the sun
                            if (pl) {
                                let tp = select(taps, i32(M.look4.z), M.look4.z >= 1.0);
                                sunVis = shadowAlongK(i, rel, M.sun_dir.xyz, tp, M.look4.w, M.look4.y);
                            } else {
                                sunVis = shadowAlong(i, rel, M.sun_dir.xyz, taps);
                            }
                        }
                        if (plume) { skyVis = mix(0.1, 1.0, shadowAlong(i, rel, vec3<f32>(0.0, 1.0, 0.0), 4)); }
                        // PLUME-LOOK sky shadow (WGR_FIRE_SKY_SHADOW, M.look5.y): the plume's sky occlusion for dark soot too
                        else if (pl && M.look5.y > 0.0) {
                            skyVis = mix(1.0, mix(0.1, 1.0, shadowAlong(i, rel, vec3<f32>(0.0, 1.0, 0.0), 4)), M.look5.y);
                        }
                    }
                    // PLUME-LOOK powder (WGR_FIRE_POWDER, M.look5.z): Beer-powder on the sun light, 2 (1 - exp(-2 tau)) with
                    // tau the optical depth across two cells here -- dense bulges brighter, thin rims and gaps darker;
                    // faded out toward the sun (a back-lit silver lining stays)
                    if (pl && M.look5.z > 0.0 && sunLit) {
                        let tl = density * 2.0 * M.boxes[i].origin_cell.w;
                        let pw = 2.0 * (1.0 - exp(-2.0 * tl));
                        sunVis = sunVis * mix(1.0, pw, M.look5.z * (0.5 - 0.5 * mu));
                    }
                    // FIRE-MS (MrDudeX, 2026-11-18; M.ambient.w, 0: off): light scattered more than
                    // once. A pale dust cloud is lit through itself -- the light its own grains throw on
                    // -- so its shaded side is not near black (r41: a hand grenade's dry dust, albedo
                    // 0.45, stood as a dark cloud). Grows with the albedo squared: black soot keeps
                    // its shadows, grey smoke softens, pale dust brightens most.
                    let mean = (scatAlb.x + scatAlb.y + scatAlb.z) / 3.0;
                    // SMOKE-GREY-2 (WGR_FIRE_BIG_SMOKE_MS, M.look7.z, 1 = as before): a blast's dense column filled more
                    let big = ((u32(M.look6.z) >> i) & 1u) != 0u;
                    let msK = select(1.0, M.look7.z, big);
                    let ms = select(0.0, clamp(M.ambient.w * 2.0 * mean * mean * msK, 0.0, 0.85), vfx);
                    sunVis = sunVis + (1.0 - sunVis) * ms;
                    skyVis = skyVis + (1.0 - skyVis) * ms;
                    // P0-3 RELIEF (force-field volume.js folds): a surface normal from the density's slope shades the
                    // folds and bulges the coarse shadow cannot; only where the smoke is thick enough to have a surface
                    var folds = 1.0;
                    if (vfx && M.look2.z > 0.0 && f.x > 0.05) {
                        let e = M.boxes[i].origin_cell.w;
                        let g = vec3<f32>(fieldAt(i, rel + vec3<f32>(e, 0.0, 0.0)).x, fieldAt(i, rel + vec3<f32>(0.0, e, 0.0)).x,
                                          fieldAt(i, rel + vec3<f32>(0.0, 0.0, e)).x) - vec3<f32>(f.x);
                        let n = normalize(-g + vec3<f32>(1e-5));
                        let facing = dot(n, normalize(M.sun_dir.xyz)) * 0.5 + 0.5;
                        let toEye = max(dot(n, -dir), 0.0);
                        folds = (toEye * 0.35 + facing * 0.65) * M.look2.z + (1.0 - M.look2.z);
                    }
                    // FIRE-JANGA soot edge (M.look3.y): fresh soot next to the flame is near black and greys as it
                    // cools -- the albedo of the soot share (not the grey dust) falls with the value and the heat, so
                    // the cloud is darkest round the fireball and lightens over the following seconds
                    var albedo = scatAlb;
                    if (vfx && M.look3.y > 0.0) {
                        let hN = max(0.0, f.y) / (max(0.0, f.y) + 2.0);
                        if (big && (M.look7.y > 0.5 || M.look7.x > 0.0)) {
                            // SMOKE-GREY-2 (blast boxes): the soot share's albedo apart -- WGR_FIRE_SOOT_EDGE_SPLIT (look7.y):
                            // SOOT_EDGE darkens the soot alone, the grey share keeps its own; WGR_FIRE_SOOT_ALBEDO_MIN
                            // (look7.x): the darkened soot no darker than the floor where the gas is cold
                            var sootA = M.boxes[i].smoke.xyz;
                            if (pl && M.look4.x > 0.0) {
                                sootA = sootA / max((sootA.x + sootA.y + sootA.z) / 3.0, 1e-4) * M.look4.x;
                            }
                            let hue = sootA / max((sootA.x + sootA.y + sootA.z) / 3.0, 1e-4);
                            let floorA = hue * (M.look7.x * (1.0 - smoothstep(0.1, 0.4, hN)));
                            if (M.look7.y > 0.5) {
                                let sootE = max(sootA / (1.0 + min(M.look3.y, 2.0) * (0.8 + 2.0 * hN)), floorA);
                                albedo = mix(sootE, M.boxes[i].grey.xyz, greyShare);
                            } else {
                                // (split off: the mixed albedo darkened as before, raised to the floor only)
                                albedo = max(albedo / (1.0 + min(M.look3.y, 2.0) * (1.0 - greyShare) * (0.8 + 2.0 * hN)), floorA);
                            }
                        } else {
                            albedo = albedo / (1.0 + min(M.look3.y, 2.0) * (1.0 - greyShare) * (0.8 + 2.0 * hN));
                        }
                    }
                    // PLUME-LOOK ambient (WGR_FIRE_AMBIENT, M.look5.x): the sky light on the smoke scaled
                    var amb = M.ambient.xyz;
                    if (pl) { amb = amb * M.look5.x; }
                    scattering = albedo * (amb * skyVis + (direct * sunVis + fireLit) * folds) * density;
                }
                let look = M.boxes[i].look;
                // P0-3 FLAME BODY (force-field flameBody): the flame made opaque, so the eye sees its outer layer's
                // structure instead of the summed glow of the whole fireball
                // FIRE-JANGA-2 (M.look3.z): the hot core's flame body thinner (down to 1 - 0.3c of it), so the eye sees
                // into the core through the cooler shell -- deepest at the ball's middle, where the path through the
                // shell is short; the limb stays opaque and orange
                var body = M.look3.x;
                if (M.look3.z > 0.0) { body = body * (1.0 - 0.3 * min(M.look3.z, 2.0) * coreWeight(f.y)); }
                let sigma = density + glow(f.z) * look.z * (1.0 + body);
                let em = emissionBox(i, f, smoke, look);
                let emCore = g_coreW;
                var src = scattering + em;
                // FIRE-SCATTER (ue-vfx-quellcode-analyse.md 2.1 step 11 / P3 of the audit, 2026-11-24; M.fire.y the
                // strength, 0: off): the heat lights the smoke and dust around it, not only where it is. A blurred
                // temperature -- here the mean of six taps 2.5 cells out and the sample itself -- glows in the
                // soot and dust by its black-body colour wherever it is hotter than the gas at the sample: red
                // nests of embers inside the dust, the reference's look, where the flame itself has gone.
                if (vfx && M.fire.y > 0.0 && density > 0.0) {
                    let r = 2.5 * M.boxes[i].origin_cell.w;
                    var hb = max(0.0, f.y);
                    hb += max(0.0, fieldAt(i, rel + vec3<f32>(r, 0.0, 0.0)).y);
                    hb += max(0.0, fieldAt(i, rel - vec3<f32>(r, 0.0, 0.0)).y);
                    hb += max(0.0, fieldAt(i, rel + vec3<f32>(0.0, r, 0.0)).y);
                    hb += max(0.0, fieldAt(i, rel - vec3<f32>(0.0, r, 0.0)).y);
                    hb += max(0.0, fieldAt(i, rel + vec3<f32>(0.0, 0.0, r)).y);
                    hb += max(0.0, fieldAt(i, rel - vec3<f32>(0.0, 0.0, r)).y);
                    hb = hb / 7.0;
                    let extra = max(0.0, hb - max(0.0, f.y));
                    if (extra > 0.0) {
                        // the dust is lit by it as well as the soot glowing with it: the dust's albedo, not
                        // the soot's darkness, is what shows the red
                        // (r84: at the heat's full share the dust a second on burned orange like the flame itself;
                        // the reference's nests are a deep red in grey dust -- a cooler colour, a weaker light)
                        let warm = emissionJ(vec4<f32>(f.x, 0.45 * extra, 0.0, 0.0), vec4<f32>(vec3<f32>(0.0), smoke.w), look, 0.0, true);
                        src += warm * M.fire.y * (0.35 + 0.65 * (smoke.x + smoke.y + smoke.z) / 3.0);
                    }
                }
                let tau = sigma * ds;
                var integral = ds * (1.0 - 0.5 * tau + tau * tau / 6.0);
                if (tau >= 0.001) { integral = (1.0 - exp(-tau)) / sigma; }
                radiance += transmittance * src * integral;
                if (M.look3.z > 0.0) {
                    let emL = transmittance * integral * dot(em, vec3<f32>(0.2126, 0.7152, 0.0722));
                    emisSum += emL;
                    coreSum += emL * emCore;
                }
                let before = transmittance;
                transmittance *= 1.0 - min(1.0, sigma * integral);
                atSum += (before - transmittance) * tk;
                opSum += before - transmittance;
                if (transmittance < 0.008) { break; }
            }
        }
    }
    var o: MarchOut;
    o.radiance = radiance;
    o.transmittance = transmittance;
    o.at = select(1e4, atSum / max(opSum, 1e-6), opSum > 1e-4);
    o.emis = emisSum;
    o.core = coreSum;
    return o;
}

@fragment
fn fs_fire(@builtin(position) frag: vec4<f32>) -> @location(0) vec4<f32> {
    let size = max(M.sizes.xy, vec2<f32>(1.0));
    let ndc = vec2<f32>(frag.x / size.x * 2.0 - 1.0, 1.0 - frag.y / size.y * 2.0);
    let dir = normalize(unproject(ndc, 1.0));
    let count = u32(M.sizes.z);
    // any box on this ray at all? (most pixels leave here)
    var hit = false;
    for (var i = 0u; i < count; i++) {
        let s = boxSpan(i, dir);
        if (s.y > s.x) { hit = true; }
    }
    // BOOM-008: or the surface here lies in a box's sun shadow
    let surfDepth = textureLoad(depthTex, vec2<i32>(frag.xy), 0);
    var shadow = 1.0;
    if (surfDepth > 1e-7 && M.sun_dir.y > 0.02 && M.fire.w >= 0.0) {
        let surf = unproject(ndc, surfDepth);
        let sd = normalize(M.sun_dir.xyz);
        var inShadow = false;
        for (var i = 0u; i < count; i++) {
            let s = boxSpanFrom(i, surf, sd);
            if (s.y > s.x) { inShadow = true; }
        }
        if (inShadow) {
            shadow = smokeSunShadow(surf, count);
            hit = true;
        }
    }
    // BOOM-005: or a muzzle flash's bounding sphere
    for (var i = 0u; i < u32(M.flash_info.x); i++) {
        let fa = M.flashes[2u * i];
        let fb = M.flashes[2u * i + 1u];
        let fc = fa.xyz + normalize(fb.xyz) * (0.2 * fb.w);
        let ftc = dot(fc, dir);
        let fr = 0.34 * fb.w;
        if (ftc > -fr && dot(fc, fc) - ftc * ftc < fr * fr) { hit = true; }
    }
    if (!hit) { return vec4<f32>(0.0, 0.0, 0.0, 1.0); }
    // debug (WGR_FIRE_GAIN < 0): the box, and the largest smoke / heat / flame along the ray
    if (M.fire.w < 0.0) {
        var mx = vec4<f32>(0.0);
        for (var i = 0u; i < count; i++) {
            let s = boxSpan(i, dir);
            if (s.y <= s.x) { continue; }
            for (var k = 0u; k < 64u; k++) {
                let t = s.x + (s.y - s.x) * (f32(k) + 0.5) / 64.0;
                mx = max(mx, sampleField(i, boxQ(i, dir * t)));
            }
        }
        return vec4<f32>(0.05 + min(mx.y, 4.0), min(mx.z, 1.0) * 4.0, min(mx.x, 4.0), 0.5);
    }

    let m = marchRay(frag.xy, ndc, dir);
    var radiance = m.radiance;
    // P0-1 HOLD-HUE (force-field optics holdHue): bright light squeezed along its own colour, so thick fire stays
    // orange instead of every channel saturating to cream white
    // FIRE-JANGA-2 (M.look3.z): the peak 1/k of the squeeze raised by the hot core's share of this pixel's light (up
    // to 1 + 1.5c) and lowered by the rim emission's share (to 1 / (1 + 0.35c)) -- otherwise every saturated pixel
    // of the ball lands on the same 4.5 and the core cannot stand out. Smoke-only light (no emission) as before.
    if (M.look2.x > 0.0) {
        var k = M.look2.x;
        if (M.look3.z > 0.0 && m.emis > 0.0) {
            let c = min(M.look3.z, 2.0);
            let total = max(dot(radiance, vec3<f32>(0.2126, 0.7152, 0.0722)), 1e-6);
            let coreShare = clamp(m.core / total, 0.0, 1.0);
            let rimShare = clamp((m.emis - m.core) / total, 0.0, 1.0);
            k = k * (1.0 + 0.35 * c * rimShare) / (1.0 + 1.5 * c * coreShare);
        }
        radiance = radiance / (max(max(radiance.x, radiance.y), radiance.z) * k + 1.0);
    }
    let transmittance = m.transmittance;
    // premultiplied: the pipeline blends src + dst * srcAlpha; the smoke's sun shadow on the
    // surface behind dims the scene there
    return vec4<f32>(radiance, transmittance * shadow);
}

// FIRE-VEIL: the alpha-blended draws come after this volume's composite (it stops at the scene
// depth, which they do not write), so a window, a facade strip or a smoke sprite behind the dust
// was drawn over it (owner's report, 2026-10-31: the Morton cafe's frames crisp through a
// grenade's dust). Half resolution, single sample: (radiance, transmittance) of the boxes up to
// the scene depth, and the opacity-weighted distance of the smoke, for shader3d.wgsl to apply to
// a blended fragment that lies behind it. No box on the ray: nothing (radiance 0, transmittance 1).
struct VeilOut {
    @location(0) veil: vec4<f32>,
    @location(1) at: vec4<f32>,
};

@fragment
fn fs_fire_veil(@builtin(position) frag: vec4<f32>) -> VeilOut {
    var o: VeilOut;
    o.veil = vec4<f32>(0.0, 0.0, 0.0, 1.0);
    o.at = vec4<f32>(1e4, 0.0, 0.0, 0.0);
    let px = frag.xy * 2.0;
    let size = max(M.sizes.xy, vec2<f32>(1.0));
    let ndc = vec2<f32>(px.x / size.x * 2.0 - 1.0, 1.0 - px.y / size.y * 2.0);
    let dir = normalize(unproject(ndc, 1.0));
    var hit = false;
    for (var i = 0u; i < u32(M.sizes.z); i++) {
        let s = boxSpan(i, dir);
        if (s.y > s.x) { hit = true; }
    }
    if (!hit || M.fire.w < 0.0) { return o; }
    let m = marchRay(min(px, size - vec2<f32>(1.0)), ndc, dir);
    o.veil = vec4<f32>(m.radiance, m.transmittance);
    o.at = vec4<f32>(m.at, 0.0, 0.0, 0.0);
    return o;
}

// the upscalers' history-control ("reactive") mask: the fire moves without motion vectors, so
// DLSS is told to trust the current frame where it is (a coarse march of its opacity)
@fragment
fn fs_fire_mask(@builtin(position) frag: vec4<f32>) -> @location(0) vec4<f32> {
    let size = max(M.sizes.xy, vec2<f32>(1.0));
    let ndc = vec2<f32>(frag.x / size.x * 2.0 - 1.0, 1.0 - frag.y / size.y * 2.0);
    let dir = normalize(unproject(ndc, 1.0));
    let depth = textureLoad(depthTex, vec2<i32>(frag.xy), 0);
    var limit = 1e9;
    if (depth > 1e-7) { limit = length(unproject(ndc, depth)); }
    var tau = 0.0;
    for (var i = 0u; i < u32(M.sizes.z); i++) {
        let s = boxSpan(i, dir);
        let t1 = min(s.y, limit);
        if (t1 <= s.x) { continue; }
        let ds = (t1 - s.x) / 16.0;
        for (var k = 0u; k < 16u; k++) {
            let f = fieldAt(i, dir * (s.x + (f32(k) + 0.5) * ds));
            tau += (max(f.x, 0.0) * M.boxes[i].smoke.w + glow(f.z) * M.boxes[i].look.z * 3.0) * ds;
        }
    }
    return vec4<f32>(clamp((1.0 - exp(-tau)) * 2.0, 0.0, 1.0), 0.0, 0.0, 1.0);
}
