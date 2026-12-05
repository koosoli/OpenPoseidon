// FIRE-FROXEL (on by default; WGR_FIRE_FROXEL=0 turns it off): the fire boxes and the SMK-038 smoke field drawn as ONE medium
// through a camera froxel grid, instead of two marches composited one over the other.
//
// Two ideas from mjurczyk/openvdb (MIT; src/three-openvdb/frame: FrameInjectMaterial,
// FrameTemporalMaterial, FrameIntegrateMaterial, FrameEmissionLight), not its code:
//   * one frustum-aligned froxel grid that every volume writes into, its slices fitted to where
//     the volumes are, each froxel pre-integrated along its piece of the view ray and lit ONCE at
//     the visibility-weighted point of that piece; a front-to-back walk of the slices; the scene
//     reads it at its own depth. Overlapping boxes and the puff smoke now sort and hide each other
//     correctly, and the linear filtering of the froxels softens the cell-sized steps the dense
//     smoke showed at its edge.
//   * the history of the grid reprojected into this frame and clamped to the new froxel's
//     neighbours (against ghosting), so fewer sub-steps a frame give the same noise.
// What OP adds: the flames are lights. Each box's emission is summed into one point light at its
// glow-weighted centre (cs_emit), and every froxel -- the box's own soot, the other boxes', the
// puffs -- is lit by them: the fire sits inside its smoke and lights it from within. A shared
// world grid over the boxes holds the sun's and the sky's optical depth (cs_shadow_*), so smoke
// columns shadow each other and the ground.
//
// This file is appended to fire_march.wgsl (its group 0, its field and emission helpers).

struct FroxelParams {
    grid: vec4<f32>,            // W, H, D (slices), sub-steps per slice
    range: vec4<f32>,           // near, far (m along the ray), ln(far / near), this frame's jitter
    prev_view_proj: mat4x4<f32>, // last frame's view-projection, relative to last frame's camera
    prev_cam: vec4<f32>,        // this camera less last frame's (m), w: 1 = the history is usable
    prev_range: vec4<f32>,      // last frame's near, far, ln(far / near), w: weight of this frame
    shadow_origin: vec4<f32>,   // the shadow grid's min corner (camera-relative), w: cell (m)
    shadow_dims: vec4<f32>,     // its cells, w: 1 when it holds anything
    smk_origin: vec4<f32>,      // the SMK-038 field's min corner (camera-relative), w: cell (m)
    smk_dims: vec4<f32>,        // its cells, w: extinction scale (0: no puff smoke this frame)
    smk_light: vec4<f32>,       // sun-march steps, step (m), self-shadow strength, HG g
    smk_misc: vec4<f32>,        // default albedo, fire-light gain, the puffs' SMOKE-LOOK Angstrom exponent, 0
    shadow0_origin: vec4<f32>,  // FIRE-CASCADE: the fine grid's min corner (camera-relative), w: cell (m)
    shadow0_dims: vec4<f32>,    // its cells, w: 1 when it is used
    // x: multiple-scattering octaves (0: off), y: ground bounce gain, z: detail amplitude (0: off),
    // w: detail scale (m)
    look: vec4<f32>,
    // the camera (world, m) modulo 4096: FIRE-DETAIL's noise on the puff smoke stays put in the world
    cam: vec4<f32>,
};

struct EmitLight {
    pos: vec4<f32>,   // glow-weighted centre (camera-relative), w: spread radius (m)
    power: vec4<f32>, // emission x volume (rgb), w: total glow
};

@group(1) @binding(0) var<uniform> F: FroxelParams;
@group(1) @binding(1) var smkField: texture_3d<f32>;
@group(1) @binding(2) var froxA: texture_3d<f32>;
@group(1) @binding(3) var froxB: texture_3d<f32>;
@group(1) @binding(4) var froxOut: texture_storage_3d<rgba16float, write>;
@group(1) @binding(5) var<storage, read_write> emitLights: array<EmitLight, 12>;
@group(1) @binding(6) var froxC: texture_3d<f32>;
// FIRE-CASCADE: the fine shadow grid's optical depths (a dummy while it is not used)
@group(1) @binding(7) var froxD: texture_3d<f32>;

const FX_PI: f32 = 3.14159265;

fn sliceT(s: f32) -> f32 { return F.range.x * exp(F.range.z * s / F.grid.z); }
fn sliceOf(t: f32) -> f32 { return F.grid.z * log(max(t, F.range.x) / F.range.x) / F.range.z; }

fn froxelDir(c: vec2<f32>) -> vec3<f32> {
    let uv = (c + 0.5) / F.grid.xy;
    let ndc = vec2<f32>(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0);
    return normalize(unproject(ndc, 1.0));
}

// interleaved gradient noise (Jimenez), turned by the frame's golden-ratio jitter
fn ign(p: vec2<f32>) -> f32 {
    return fract(52.9829189 * fract(dot(p, vec2<f32>(0.06711056, 0.00583715))));
}

// box i's frame back to camera-relative (toBox inverted)
fn fromBox(i: u32, local: vec3<f32>) -> vec3<f32> {
    let f = M.boxes[i].frame;
    let cs = vec2<f32>(cos(f.w), sin(f.w));
    let e = local.xz - f.xz;
    return vec3<f32>(f.x + e.x * cs.x - e.y * cs.y, local.y, f.z + e.x * cs.y + e.y * cs.x);
}

// the smoke colour of box i where its field is f (the box's colour toward its grey share)
fn boxSmoke(i: u32, f: vec4<f32>) -> vec4<f32> {
    let greyShare = clamp(f.w / max(f.x, 1e-4), 0.0, 1.0);
    return vec4<f32>(mix(M.boxes[i].smoke.xyz, M.boxes[i].grey.xyz, greyShare), M.boxes[i].smoke.w);
}

// ---- the flames as lights ------------------------------------------------------------------

var<workgroup> wsum: array<vec4<f32>, 64>;
var<workgroup> wrgb: array<vec4<f32>, 64>;

// one workgroup per box: its emission summed over a 12 x 20 x 12 lattice, and where it is
@compute @workgroup_size(64)
fn cs_emit(@builtin(workgroup_id) wid: vec3<u32>, @builtin(local_invocation_index) li: u32) {
    let i = wid.x;
    let n = vec3<u32>(12u, 20u, 12u);
    let total = n.x * n.y * n.z;
    var pos = vec4<f32>(0.0);
    var rgb = vec3<f32>(0.0);
    if (i < u32(M.sizes.z)) {
        let b = M.boxes[i];
        for (var k = li; k < total; k += 64u) {
            let c = vec3<u32>(k % n.x, (k / n.x) % n.y, k / (n.x * n.y));
            let q = (vec3<f32>(c) + 0.5) / vec3<f32>(n);
            let raw = sampleField(i, q);
            let fade = boxFade(q) * b.dims_fade.w;
            let f = vec4<f32>(raw.x * fade, raw.y, raw.z * fade, raw.w * fade);
            let e = emissionBox(i, f, boxSmoke(i, f), b.look);
            let w = dot(e, vec3<f32>(0.2126, 0.7152, 0.0722));
            rgb += e;
            pos += vec4<f32>(q * w, w);
        }
    }
    wsum[li] = pos;
    wrgb[li] = vec4<f32>(rgb, 0.0);
    workgroupBarrier();
    for (var s = 32u; s > 0u; s = s >> 1u) {
        if (li < s) {
            wsum[li] += wsum[li + s];
            wrgb[li] += wrgb[li + s];
        }
        workgroupBarrier();
    }
    if (li == 0u) {
        var l: EmitLight;
        l.pos = vec4<f32>(0.0);
        l.power = vec4<f32>(0.0);
        if (i < u32(M.sizes.z) && wsum[0].w > 1e-6) {
            let b = M.boxes[i];
            let size = b.dims_fade.xyz * b.origin_cell.w;
            let q = wsum[0].xyz / wsum[0].w;
            let vol = size.x * size.y * size.z / f32(total);
            // the light spreads over the flames: a fifth of the box across, so a point beside them
            // is not lit as if the whole fire sat at one spot
            l.pos = vec4<f32>(fromBox(i, b.origin_cell.xyz + q * size), 0.2 * max(size.x, size.z));
            l.power = vec4<f32>(wrgb[0].xyz * vol, wsum[0].w);
        }
        emitLights[i] = l;
    }
}

// the soot between camera-relative `p` and a light at `l` (6 taps through the shared density
// grid, froxB in the inject pass; the light's own spread `r` is left out at its end)
// (SMOKE-LOOK 1: per colour channel, `s` the slice's spectral scale)
fn lightOcclusion(p: vec3<f32>, l: vec3<f32>, r: f32, s: vec3<f32>) -> vec3<f32> {
    if (F.shadow_dims.w < 0.5) { return vec3<f32>(1.0); }
    let d = l - p;
    let len = max(length(d) - r, 0.0);
    if (len <= 0.0) { return vec3<f32>(1.0); }
    let dir = d / max(length(d), 1e-4);
    let ds = len / 6.0;
    var tau = 0.0;
    for (var k = 0; k < 6; k++) {
        let uvw = (p + dir * ((f32(k) + 0.5) * ds) - F.shadow_origin.xyz) / (F.shadow_dims.xyz * F.shadow_origin.w);
        if (any(uvw < vec3<f32>(0.0)) || any(uvw > vec3<f32>(1.0))) { continue; }
        tau += textureSampleLevel(froxB, lin, uvw, 0.0).x * ds;
    }
    return exp(-tau * M.sun_radiance.w / 7.11 * s);
}

// the flames' light reaching camera-relative `p`, as the radiance a scatterer there takes up
// (isotropic: E / 4 pi from each light, its emission j V over 4 pi d^2), less the soot between
fn fireLight(p: vec3<f32>, s: vec3<f32>) -> vec3<f32> {
    var sum = vec3<f32>(0.0);
    for (var i = 0u; i < u32(M.sizes.z); i++) {
        let l = emitLights[i];
        if (l.power.w <= 0.0) { continue; }
        let d = p - l.pos.xyz;
        let e = l.power.xyz / (4.0 * FX_PI * (dot(d, d) + l.pos.w * l.pos.w));
        if (max(e.r, max(e.g, e.b)) * F.smk_misc.y < 1e-4) { continue; }
        sum += e * lightOcclusion(p, l.pos.xyz, l.pos.w, s);
    }
    return sum * F.smk_misc.y;
}

// ---- the shared shadow grid ----------------------------------------------------------------

fn shadowCell(c: vec3<i32>) -> vec3<f32> {
    return F.shadow_origin.xyz + (vec3<f32>(c) + 0.5) * F.shadow_origin.w;
}

// the boxes' extinction (1/m) in each cell of the grid
@compute @workgroup_size(4, 4, 4)
fn cs_shadow_density(@builtin(global_invocation_id) gid: vec3<u32>) {
    if (any(vec3<f32>(gid) >= F.shadow_dims.xyz)) { return; }
    let p = shadowCell(vec3<i32>(gid));
    var sigma = 0.0;
    for (var i = 0u; i < u32(M.sizes.z); i++) {
        sigma += max(fieldAt(i, p).x, 0.0) * M.boxes[i].smoke.w;
    }
    textureStore(froxOut, vec3<i32>(gid), vec4<f32>(sigma, 0.0, 0.0, 0.0));
}

fn shadowUvw(p: vec3<f32>) -> vec3<f32> {
    return (p - F.shadow_origin.xyz) / (F.shadow_dims.xyz * F.shadow_origin.w);
}

fn opticalDepthIn(start: vec3<f32>, dir: vec3<f32>) -> f32 {
    let cell = F.shadow_origin.w;
    var tau = 0.0;
    var t = 0.5 * cell;
    for (var k = 0; k < 28; k++) {
        let ds = cell * (1.0 + f32(k) * 0.35);
        let uvw = shadowUvw(start + dir * (t + 0.5 * ds));
        if (any(uvw < vec3<f32>(0.0)) || any(uvw > vec3<f32>(1.0))) { break; }
        tau += textureSampleLevel(froxA, lin, uvw, 0.0).x * ds;
        t += ds;
    }
    return tau;
}

// optical depth from each cell toward the sun (x), straight up to the sky (y) and, for the ground's
// bounce light (FIRE-BOUNCE), straight down (z)
@compute @workgroup_size(4, 4, 4)
fn cs_shadow_tau(@builtin(global_invocation_id) gid: vec3<u32>) {
    if (any(vec3<f32>(gid) >= F.shadow_dims.xyz)) { return; }
    let p = shadowCell(vec3<i32>(gid));
    var sun = 0.0;
    if (M.sun_dir.y > 0.0) { sun = opticalDepthIn(p, normalize(M.sun_dir.xyz)); }
    let up = opticalDepthIn(p, vec3<f32>(0.0, 1.0, 0.0));
    var down = 0.0;
    if (F.look.y > 0.0) { down = opticalDepthIn(p, vec3<f32>(0.0, -1.0, 0.0)); }
    textureStore(froxOut, vec3<i32>(gid), vec4<f32>(sun, up, down, 0.0));
}

// (sun, sky, ground) optical depth at camera-relative p through the boxes; 0 outside the grids.
// FIRE-CASCADE: the fine grid over the nearest boxes where it reaches, the whole one elsewhere.
fn shadowTau(p: vec3<f32>) -> vec3<f32> {
    if (F.shadow0_dims.w > 0.5) {
        let u0 = (p - F.shadow0_origin.xyz) / (F.shadow0_dims.xyz * F.shadow0_origin.w);
        let m = 2.0 / F.shadow0_dims.xyz;
        if (all(u0 > m) && all(u0 < vec3<f32>(1.0) - m)) {
            return textureSampleLevel(froxD, lin, u0, 0.0).xyz;
        }
    }
    if (F.shadow_dims.w < 0.5) { return vec3<f32>(0.0); }
    let uvw = shadowUvw(p);
    if (any(uvw < vec3<f32>(0.0)) || any(uvw > vec3<f32>(1.0))) { return vec3<f32>(0.0); }
    return textureSampleLevel(froxC, lin, uvw, 0.0).xyz;
}

// FIRE-MS: light that has scattered more than once, the octave approximation (Wrenninge, "Oz:
// The Great and Volumetric", 2013): each octave sees the shadow's optical depth halved and the
// phase function's lobe halved, at half the weight. Normalised by the weights, so thin smoke
// (no shadow) is lit exactly as before and only the shadowed cores open up.
fn msVis(tau: f32) -> f32 {
    let n = i32(F.look.x);
    var v = exp(-tau);
    if (n <= 0) { return v; }
    var a = 1.0;
    var b = 1.0;
    var wsum = 1.0;
    for (var i = 0; i < n; i++) {
        a *= 0.5;
        b *= 0.5;
        v += a * exp(-tau * b);
        wsum += a;
    }
    return v / wsum;
}
// msVis per colour channel (SMOKE-LOOK 1)
fn msVis3(tau: vec3<f32>) -> vec3<f32> {
    let n = i32(F.look.x);
    var v = exp(-tau);
    if (n <= 0) { return v; }
    var a = 1.0;
    var b = 1.0;
    var wsum = 1.0;
    for (var i = 0; i < n; i++) {
        a *= 0.5;
        b *= 0.5;
        v += a * exp(-tau * b);
        wsum += a;
    }
    return v / wsum;
}

// FIRE-DETAIL: smooth value noise for sub-cell detail (0..1)
fn dhash(p: vec3<f32>) -> f32 {
    let q = fract(p * vec3<f32>(0.1031, 0.1030, 0.0973));
    let r = q + dot(q, q.yxz + 33.33);
    return fract((r.x + r.y) * r.z);
}
fn dnoise(p: vec3<f32>) -> f32 {
    let i = floor(p);
    let f = fract(p);
    let u = f * f * (3.0 - 2.0 * f);
    let a = mix(mix(dhash(i), dhash(i + vec3<f32>(1.0, 0.0, 0.0)), u.x),
                mix(dhash(i + vec3<f32>(0.0, 1.0, 0.0)), dhash(i + vec3<f32>(1.0, 1.0, 0.0)), u.x), u.y);
    let b = mix(mix(dhash(i + vec3<f32>(0.0, 0.0, 1.0)), dhash(i + vec3<f32>(1.0, 0.0, 1.0)), u.x),
                mix(dhash(i + vec3<f32>(0.0, 1.0, 1.0)), dhash(i + vec3<f32>(1.0, 1.0, 1.0)), u.x), u.y);
    return mix(a, b, u.z);
}
// the smoke's density eroded and billowed below the solver's cell: thin smoke more than the
// core, rising slowly through the noise
fn detailAt(p: vec3<f32>, d: f32) -> f32 {
    let q = p / max(F.look.w, 0.05) + vec3<f32>(0.0, -M.sizes.w * 0.4, 0.0);
    let n = 0.65 * dnoise(q) + 0.35 * dnoise(q * 2.7 + vec3<f32>(3.1, 7.7, 1.3));
    let thin = 1.0 - smoothstep(0.3, 2.5, d);
    return max(0.0, 1.0 + F.look.z * thin * (2.0 * n - 1.0));
}
// a box's smoke: in its own frame (the noise moves with the box)
fn detail(i: u32, rel: vec3<f32>, d: f32) -> f32 {
    if (F.look.z <= 0.0) { return 1.0; }
    return detailAt(toBox(i, rel) - M.boxes[i].origin_cell.xyz + vec3<f32>(f32(i) * 17.0), d);
}

// ---- the puff smoke (SMK-038's field) -------------------------------------------------------

// x: extinction (1/m, faded at the field's walls), y: scattering albedo
fn smkAt(rel: vec3<f32>) -> vec2<f32> {
    let uvw = (rel - F.smk_origin.xyz) / (F.smk_dims.xyz * F.smk_origin.w);
    if (any(uvw < vec3<f32>(0.0)) || any(uvw > vec3<f32>(1.0))) { return vec2<f32>(0.0, F.smk_misc.x); }
    let edge = min(min(uvw.x, uvw.y), uvw.z);
    let edge2 = min(min(1.0 - uvw.x, 1.0 - uvw.y), 1.0 - uvw.z);
    let fade = smoothstep(0.0, 0.06, min(edge, edge2));
    let s = textureSampleLevel(smkField, lin, uvw, 0.0);
    return vec2<f32>(s.r * fade * F.smk_dims.w, s.g);
}

// smoke_volume.wgsl sun_transmittance: the puffs' own shadow, widening steps toward the sun
fn smkSunT(p: vec3<f32>) -> f32 {
    let steps = i32(F.smk_light.x);
    let len = F.smk_light.y;
    var tau = 0.0;
    for (var i = 0; i < steps; i++) {
        let t = len * (f32(i) + 0.5) * (1.0 + f32(i) * 0.5);
        tau += smkAt(p + M.sun_dir.xyz * t).x * len * (1.0 + f32(i) * 0.5);
    }
    return exp(-tau);
}

fn phaseHgNorm(c: f32, g: f32) -> f32 {
    let g2 = g * g;
    let d = 1.0 + g2 - 2.0 * g * c;
    return (1.0 - g2) / (4.0 * FX_PI * max(d * sqrt(max(d, 1e-4)), 1e-4));
}

// ---- inject: one froxel, pre-integrated over its slice, lit once ----------------------------

@compute @workgroup_size(8, 8, 1)
fn cs_inject(@builtin(global_invocation_id) gid: vec3<u32>) {
    if (any(vec3<f32>(gid) >= F.grid.xyz)) { return; }
    let id = vec3<i32>(gid);
    let dir = froxelDir(vec2<f32>(gid.xy));
    let t0 = sliceT(f32(gid.z));
    let t1 = sliceT(f32(gid.z) + 1.0);
    let count = u32(M.sizes.z);
    // the boxes this piece of the ray passes through
    var mask = 0u;
    var minCell = 1e9;
    for (var i = 0u; i < count; i++) {
        let s = boxSpan(i, dir);
        if (min(s.y, t1) > max(s.x, t0)) {
            mask |= 1u << i;
            minCell = min(minCell, M.boxes[i].origin_cell.w);
        }
    }
    var smk = false;
    if (F.smk_dims.w > 0.0) {
        let lo = F.smk_origin.xyz;
        let hi = lo + F.smk_dims.xyz * F.smk_origin.w;
        let inv = 1.0 / select(vec3<f32>(1e-6), dir, abs(dir) > vec3<f32>(1e-6));
        let a = lo * inv;
        let b = hi * inv;
        let near = max(max(min(a.x, b.x), min(a.y, b.y)), min(a.z, b.z));
        let far = min(min(max(a.x, b.x), max(a.y, b.y)), max(a.z, b.z));
        smk = min(far, t1) > max(near, t0);
    }
    if (mask == 0u && !smk) {
        textureStore(froxOut, id, vec4<f32>(0.0));
        return;
    }
    // a slice can be metres deep where the volumes span a long range; a flame is a few cells: in a
    // box at most two of its cells a step (up to 16), so the flames are not stepped over
    var n = max(u32(F.grid.w), 1u);
    if (mask != 0u) { n = clamp(u32(ceil((t1 - t0) / (2.0 * minCell))), n, 16u); }
    let ds = (t1 - t0) / f32(n);
    let jitter = fract(ign(vec2<f32>(gid.xy) + vec2<f32>(f32(gid.z) * 7.0, f32(gid.z) * 3.0)) + F.range.w);
    var trans = 1.0;
    var emit = vec3<f32>(0.0);
    var scatF = vec3<f32>(0.0);
    var scatS = vec3<f32>(0.0);
    var wsumT = 0.0;
    var tsum = 0.0;
    // SMOKE-LOOK 1: the opacity-weighted Angstrom exponent of what the slice holds
    var angSum = 0.0;
    for (var k = 0u; k < n; k++) {
        let t = t0 + (f32(k) + jitter) * ds;
        let rel = dir * t;
        var sigma = 0.0;
        var src = vec3<f32>(0.0);
        var albF = vec3<f32>(0.0);
        var angD = 0.0;
        for (var i = 0u; i < count; i++) {
            if ((mask & (1u << i)) == 0u) { continue; }
            var f = fieldAt(i, rel);
            if (M.flash_info.y > 0.5 && glow(f.z) > 0.01) { f = fieldAtCubic(i, rel); }
            if (f.x + glow(f.z) <= 0.002) { continue; }
            let dm = detail(i, rel, f.x);
            f.x *= dm;
            f.w *= dm;
            let sm = boxSmoke(i, f);
            let density = max(0.0, f.x) * sm.w;
            sigma += density + glow(f.z) * M.boxes[i].look.z;
            albF += sm.xyz * density;
            angD += M.boxes[i].grey.w * density;
            src += emissionBox(i, f, sm, M.boxes[i].look);
        }
        var albS = 0.0;
        if (smk) {
            let s = smkAt(rel);
            // FIRE-DETAIL on the puffs (and the boxes' handed-over smoke): in world space; the
            // field's density is per metre, its "thin" scale a tenth of a box's
            var sx = s.x;
            if (F.look.z > 0.0 && sx > 0.0) { sx *= detailAt(rel + F.cam.xyz, sx * 10.0); }
            sigma += sx;
            albS = sx * s.y;
            angD += F.smk_misc.z * sx;
        }
        if (sigma <= 1e-5) { continue; }
        let tau = sigma * ds;
        var integral = ds * (1.0 - 0.5 * tau + tau * tau / 6.0);
        if (tau >= 0.001) { integral = (1.0 - exp(-tau)) / sigma; }
        emit += trans * src * integral;
        scatF += trans * albF * integral;
        scatS += vec3<f32>(trans * albS * integral);
        let before = trans;
        trans *= 1.0 - min(1.0, sigma * integral);
        let w = before - trans;
        wsumT += w;
        tsum += w * t;
        angSum += w * angD / sigma;
    }
    let alpha = 1.0 - trans;
    if (alpha < 1e-5 || wsumT <= 0.0) {
        textureStore(froxOut, id, vec4<f32>(0.0));
        return;
    }
    // light the slice once, at the point where what it hides sits
    let pm = dir * (tsum / wsumT);
    let st = shadowTau(pm);
    // fire_march.wgsl's shadow strength (sun_radiance.w / 7.11 of the extinction)
    let k = M.sun_radiance.w / 7.11;
    // SMOKE-LOOK 1: each shadow taken per colour channel (grey while the exponent is 0)
    let spec = spectralScale(angSum / wsumT);
    var sunVis = msVis3(st.x * k * spec);
    if (smk) { sunVis *= mix(vec3<f32>(1.0), pow(vec3<f32>(smkSunT(pm)), spec), F.smk_light.z); }
    // SMOKE-LOOK 8: the sky's light is isotropic and what the smoke scatters of it is not lost: it
    // diffuses through at sqrt(3 (1 - a)(1 - g a)) of the extinction (diffusion theory; openvdb's
    // two-sided environment). A pale cloud stays pale under the sky; dark soot (rate > 1) keeps
    // its plain shadow.
    var skyRate = 1.0;
    if (M.smoke.z > 0.5) {
        let a = clamp(dot(scatF + scatS, vec3<f32>(0.2126, 0.7152, 0.0722)) / wsumT, 0.0, 0.99);
        let gs = M.sun_dir.w;
        skyRate = clamp(sqrt(3.0 * (1.0 - a) * (1.0 - gs * a)), 0.0, 1.0);
    }
    let skyVis = mix(vec3<f32>(0.1), vec3<f32>(1.0), msVis3(st.y * k * skyRate * spec));
    // FIRE-BOUNCE: the sunlit and skylit ground below sends some of it back up into the smoke's
    // underside (a grass-and-earth albedo of ~0.15), through what smoke lies between
    var bounce = vec3<f32>(0.0);
    if (F.look.y > 0.0) {
        let groundIn = M.sun_radiance.rgb * max(M.sun_dir.y, 0.0) * 0.8 + M.ambient.xyz;
        bounce = groundIn * (0.15 * F.look.y) * exp(-st.z * k * spec);
    }
    let fl = fireLight(pm, spec);
    let mu = dot(dir, M.sun_dir.xyz);
    let g = M.sun_dir.w;
    let phaseF = sunLobe(g, mu);
    let directF = M.sun_radiance.rgb * (0.35 + phaseF * 0.3);
    var sunOn = 0.0;
    if (M.sun_dir.y > 0.0) { sunOn = 1.0; }
    let litF = M.ambient.xyz * skyVis + directF * sunVis * sunOn + fl + bounce;
    let phaseS = mix(phaseHgNorm(mu, F.smk_light.w), phaseHgNorm(mu, -0.3), M.smoke.x);
    let litS = M.sun_radiance.rgb * (phaseS * sunVis * sunOn) + M.ambient.xyz * skyVis + fl + bounce;
    let radiance = emit + scatF * litF + scatS * litS;
    textureStore(froxOut, id, vec4<f32>(radiance, alpha));
}

// ---- temporal: the reprojected history, clamped to this frame's neighbours ------------------

@compute @workgroup_size(8, 8, 1)
fn cs_temporal(@builtin(global_invocation_id) gid: vec3<u32>) {
    if (any(vec3<f32>(gid) >= F.grid.xyz)) { return; }
    let id = vec3<i32>(gid);
    let cur = textureLoad(froxA, id, 0);
    if (F.prev_cam.w < 0.5) {
        textureStore(froxOut, id, cur);
        return;
    }
    let dir = froxelDir(vec2<f32>(gid.xy));
    let rel = dir * sliceT(f32(gid.z) + 0.5);
    let prel = rel + F.prev_cam.xyz;
    let clip = F.prev_view_proj * vec4<f32>(prel, 1.0);
    if (clip.w <= 1e-6) {
        textureStore(froxOut, id, cur);
        return;
    }
    let ndc = clip.xy / clip.w;
    let uv = vec2<f32>(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5);
    let ps = F.grid.z * log(max(length(prel), F.prev_range.x) / F.prev_range.x) / F.prev_range.z;
    if (any(uv < vec2<f32>(0.0)) || any(uv > vec2<f32>(1.0)) || ps < 0.0 || ps > F.grid.z) {
        textureStore(froxOut, id, cur);
        return;
    }
    let hist = textureSampleLevel(froxB, lin, vec3<f32>(uv, ps / F.grid.z), 0.0);
    let hi = vec3<i32>(F.grid.xyz) - vec3<i32>(1);
    var mn = cur;
    var mx = cur;
    for (var k = 0; k < 6; k++) {
        var o = vec3<i32>(0);
        let axis = k / 2;
        let sgn = select(-1, 1, (k & 1) == 1);
        if (axis == 0) { o.x = sgn; } else if (axis == 1) { o.y = sgn; } else { o.z = sgn; }
        let c = textureLoad(froxA, clamp(id + o, vec3<i32>(0), hi), 0);
        mn = min(mn, c);
        mx = max(mx, c);
    }
    textureStore(froxOut, id, mix(clamp(hist, mn, mx), cur, F.prev_range.w));
}

// ---- integrate: front to back along each column ---------------------------------------------

@compute @workgroup_size(8, 8, 1)
fn cs_integrate(@builtin(global_invocation_id) gid: vec3<u32>) {
    if (any(vec2<f32>(gid.xy) >= F.grid.xy)) { return; }
    var l = vec3<f32>(0.0);
    var trans = 1.0;
    for (var z = 0; z < i32(F.grid.z); z++) {
        let id = vec3<i32>(vec2<i32>(gid.xy), z);
        let s = textureLoad(froxA, id, 0);
        l += trans * s.rgb;
        trans *= 1.0 - clamp(s.a, 0.0, 1.0);
        textureStore(froxOut, id, vec4<f32>(l, trans));
    }
}

// ---- the scene reads it ---------------------------------------------------------------------

// (radiance, transmittance) of everything in front of distance t along the ray through uv
fn froxelAt(uv: vec2<f32>, t: f32) -> vec4<f32> {
    if (t <= F.range.x) { return vec4<f32>(0.0, 0.0, 0.0, 1.0); }
    let f = min(sliceOf(t), F.grid.z);
    if (f < 1.0) {
        let s0 = textureSampleLevel(froxA, lin, vec3<f32>(uv, 0.5 / F.grid.z), 0.0);
        return mix(vec4<f32>(0.0, 0.0, 0.0, 1.0), s0, f);
    }
    return textureSampleLevel(froxA, lin, vec3<f32>(uv, (f - 0.5) / F.grid.z), 0.0);
}

@fragment
fn fs_froxel_apply(@builtin(position) frag: vec4<f32>) -> @location(0) vec4<f32> {
    return froxel_apply_at(frag.xy, textureLoad(depthTex, vec2<i32>(frag.xy), 0));
}

// The grid's (radiance, transmittance * shadow) for one full-res pixel against surface `depth`.
fn froxel_apply_at(frag_xy: vec2<f32>, depth: f32) -> vec4<f32> {
    let frag = frag_xy;
    let size = max(M.sizes.xy, vec2<f32>(1.0));
    let ndc = vec2<f32>(frag.x / size.x * 2.0 - 1.0, 1.0 - frag.y / size.y * 2.0);
    let dir = normalize(unproject(ndc, 1.0));
    var limit = 1e9;
    var shadow = 1.0;
    if (depth > 1e-7) {
        let surf = unproject(ndc, depth);
        limit = length(surf);
        // BOOM-008 from the shared grid: the boxes' sun shadow on the surface
        if (M.sun_dir.y > 0.02) { shadow = mix(1.0, exp(-shadowTau(surf).x), 0.75); }
    }
    let v = froxelAt(frag.xy / size, limit);
    var radiance = v.rgb;
    if (M.flash_info.x > 0.0) {
        let jitter = ign(frag.xy + vec2<f32>(F.range.w * 97.0, 0.0));
        radiance += flashRadiance(dir, limit, jitter);
    }
    return vec4<f32>(radiance, v.a * shadow);
}

// FIRE-VEIL from the grid: (radiance, transmittance) to the scene depth and where the smoke sits
@fragment
fn fs_froxel_veil(@builtin(position) frag: vec4<f32>) -> VeilOut {
    var o: VeilOut;
    let px = frag.xy * 2.0;
    let size = max(M.sizes.xy, vec2<f32>(1.0));
    let ndc = vec2<f32>(px.x / size.x * 2.0 - 1.0, 1.0 - px.y / size.y * 2.0);
    let depth = textureLoad(depthTex, vec2<i32>(min(px, size - vec2<f32>(1.0))), 0);
    var limit = 1e9;
    if (depth > 1e-7) { limit = length(unproject(ndc, depth)); }
    let uv = px / size;
    let v = froxelAt(uv, limit);
    o.veil = v;
    // the opacity-weighted distance of the slices in front of the scene
    let last = min(sliceOf(limit), F.grid.z);
    var prev = 1.0;
    var atSum = 0.0;
    var opSum = 0.0;
    for (var z = 0; z < i32(F.grid.z); z++) {
        if (f32(z) >= last) { break; }
        let tr = textureSampleLevel(froxA, lin, vec3<f32>(uv, (f32(z) + 0.5) / F.grid.z), 0.0).a;
        let d = max(prev - tr, 0.0);
        atSum += d * sliceT(f32(z) + 0.5);
        opSum += d;
        prev = tr;
    }
    o.at = vec4<f32>(select(1e4, atSum / max(opSum, 1e-6), opSum > 1e-4), 0.0, 0.0, 0.0);
    return o;
}

// (OP, AA-SMOKE-MS, 2026-11-05) The apply is a full-screen draw over the MSAA scene, shaded once
// per pixel against the farthest-sample depth, so grenade dust or a burning wreck's smoke behind a
// fence, a tree or a roof edge put the far side's smoke on the near object's samples too and the
// edge turned into stairs (the failure AA-HORIZON fixed for the clouds). Under MSAA a pixel whose
// samples lie at clearly different depths is split into a near and a far cluster: the main draw
// shades the far one, the edge draw the near one, each through @builtin(sample_mask).
override ms_count: u32 = 4u;
@group(2) @binding(0) var fx_depth_ms: texture_depth_multisampled_2d;

struct FxMsOut {
    @location(0) color: vec4<f32>,
    @builtin(sample_mask) mask: u32,
};

struct FxSplit {
    near: u32,
    d_near: f32,
    d_far: f32,
};

fn fx_ms_all() -> u32 {
    return (1u << ms_count) - 1u;
}

fn fx_split(px: vec2<i32>) -> FxSplit {
    var r: FxSplit;
    r.near = 0u;
    r.d_near = 0.0;
    r.d_far = 1.0;
    for (var s = 0u; s < ms_count; s = s + 1u) {
        let d = textureLoad(fx_depth_ms, px, i32(s));
        r.d_near = max(r.d_near, d);
        r.d_far = min(r.d_far, d);
    }
    if (r.d_near <= 0.0 || (r.d_near - r.d_far) < 0.08 * r.d_near) {
        return r;
    }
    let mid = sqrt(r.d_near * max(r.d_far, 0.0));
    for (var s = 0u; s < ms_count; s = s + 1u) {
        if (textureLoad(fx_depth_ms, px, i32(s)) > mid) {
            r.near = r.near | (1u << s);
        }
    }
    return r;
}

@fragment
fn fs_froxel_apply_ms(@builtin(position) frag: vec4<f32>) -> FxMsOut {
    var o: FxMsOut;
    o.mask = fx_ms_all();
    o.color = froxel_apply_at(frag.xy, textureLoad(depthTex, vec2<i32>(frag.xy), 0));
    // Nothing along the far ray: the near rays are a prefix of it, so the pixel is untouched.
    if (o.color.a > 0.9995 && dot(o.color.rgb, vec3<f32>(1.0)) < 1.0e-5) {
        return o;
    }
    let k = fx_split(vec2<i32>(frag.xy));
    if (k.near != 0u) {
        o.mask = fx_ms_all() & ~k.near;
    }
    return o;
}

@fragment
fn fs_froxel_apply_ms_edge(@builtin(position) frag: vec4<f32>) -> FxMsOut {
    let k = fx_split(vec2<i32>(frag.xy));
    if (k.near == 0u) {
        discard;
    }
    var o: FxMsOut;
    o.color = froxel_apply_at(frag.xy, k.d_near);
    o.mask = k.near;
    return o;
}
