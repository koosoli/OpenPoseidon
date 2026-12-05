// REN-GI-011 — lighting the voxel scene and building its mips (see gi_voxel.rs).
//
// Input: the raster's accumulation (per voxel: albedo sums x255 in r/g/b, a coverage count in
// the fourth word -- solid samples in the low 16 bits, alpha-tested ones (foliage, fences) in the
// high 16). Output, three volumes the probe march samples:
//
//   amb  rgb = radiance the voxel sends back from its INDIRECT light (isotropic), a = opacity
//   sun  rgb = radiance it sends back from DIRECT sun, only toward the side the sun lights
//   nrm  xyz = that side's normal (the sun proxy's normal at the voxel), 0 when unlit
//
// The direct sun is the sun proxy (RSM) used as a shadow map: a voxel is lit when the first
// surface the sun meets along its column is the voxel's own (within 0.75 m along the sun). The
// indirect light is the probes' previous answer at the voxel (their L0 band, the mean over all
// normals, since a voxel has no single normal), so each frame adds one more bounce.
#import frame::{frame, terrain_sun_shadow, cloud_sun_shadow, gi_probes, sky_irradiance, lights, Light}
#import lighting::{light_end_mult, light_axis, light_shape, light_fade, light_core_atten, light_rgb_diffuse,
    light_rgb_ambient, LOCAL_MIN_INSIDE2}

struct VoxLightParams {
    origin: vec4<f32>,      // xyz = absolute world of voxel (0,0,0)'s corner, w = voxel size
    dims: vec4<f32>,        // xyz = voxel counts, w = 1 once a raster has completed
    rsm_vp: mat4x4<f32>,    // ABSOLUTE world -> sun proxy clip (ortho)
    rsm_inv_vp: mat4x4<f32>,
    rsm: vec4<f32>,         // x = sun proxy valid, y = its resolution, z = sun gain, w = bounce gain
    knobs: vec4<f32>,       // x = opacity per alpha-tested sample (foliage); y = REN-GI-013 bounce
                            // cap x max(sun, zenith sky), 0 = off; z = GI-LOCAL gain (0 = off,
                            // and then the accumulation is 4 words a voxel, else 8); w = GI-LOCAL
                            // emissive gain
    local: vec4<f32>,       // GI-LOCAL: x = shadow march cap (m), y = max lights per workgroup;
                            // z = GI-PHYS (1 = the renderer's own radiance convention, see below)
};

@group(1) @binding(0) var<uniform> vox: VoxLightParams;
@group(1) @binding(1) var<storage, read> accum: array<u32>;
@group(1) @binding(2) var rsm_depth: texture_depth_2d;
@group(1) @binding(3) var rsm_normal: texture_2d<f32>;
@group(1) @binding(4) var out_amb: texture_storage_3d<rgba16float, write>;
@group(1) @binding(5) var out_sun: texture_storage_3d<rgba16float, write>;
@group(1) @binding(6) var out_nrm: texture_storage_3d<rgba8snorm, write>;

const PI: f32 = 3.14159265359;
// The probe grid's y count, as frame.wgsl's GI_NY_I: a literal (see the note there).
const GI_NY: i32 = 8;

// ---------------------------------------------------------------------------------------------
// GI-LOCAL (WGR_GI_LOCAL_LIGHTS, on by default, =0 off): the frame's point and spot lights, and the
// emissive texels of recognised light fixtures, injected into the voxel scene so the probes (and
// the SSGI misses that fall back to them) carry their bounce: a lamp-lit wall lights the street,
// a fire lights the room. Godot's VoxelGI light pass (servers/rendering/renderer_rd/shaders/
// environment/voxel_gi.glsl, MIT) is the model: per occupied cell, the light's attenuation and
// cone, a facing test against the cell's normal, then a SHADOW RAY MARCHED THROUGH THE VOXELS
// toward the light, starting at the cell's edge -- any solid cell on the way and the light does
// not arrive. That march is what stops a lamp inside a house lighting the outside of its own wall
// (the 0.5 m wall voxel is reached from inside, its outside face is not); the lit side is also
// stored as the voxel's direction in the sun/normal volumes, so the probe march only takes it
// from rays arriving on that side, the rule the sun already uses.
//
// The lights come from the frame light store (frame.cam_pos.w of them, world-absolute). One
// workgroup is a 2 m cube; its 64 threads first cull the whole list against the cube grown by
// each light's reach, so a voxel loops only over the lights that can reach it.
const LOCAL_MAX_WG: u32 = 32u;
var<workgroup> wg_lights: array<u32, 32>;
var<workgroup> wg_count: atomic<u32>;

fn vox_occ(c: vec3<i32>, dims: vec3<i32>, stride: u32) -> u32 {
    if (any(c < vec3<i32>(0)) || any(c >= dims)) {
        return 0u;
    }
    let j = u32(c.x + dims.x * (c.y + dims.y * c.z));
    return accum[j * stride + 3u];
}

// Transmittance from voxel centre p (grid units) toward the light at q (grid units): solid cells
// stop it, alpha-tested ones (leaves) thin it. Starts at the cell's edge toward the light, as
// Godot's does, so a cell does not shadow itself; ends a cell short of the light (the fixture's
// own voxel). Past `cap` cells the light is taken as unoccluded.
fn vox_shadow(p: vec3<f32>, q: vec3<f32>, dims: vec3<i32>, stride: u32, cap: f32) -> f32 {
    let d = q - p;
    let len = length(d);
    if (len < 1.5) {
        return 1.0;
    }
    let dir = d / len;
    let end = min(len - 1.0, cap);
    var t = 0.75;
    var tr = 1.0;
    for (var s = 0; s < 128; s++) {
        if (t >= end) {
            break;
        }
        let o = vox_occ(vec3<i32>(floor(p + dir * t)), dims, stride);
        if ((o & 0xffffu) != 0u) {
            return 0.0;
        }
        let fol = o >> 16u;
        if (fol != 0u) {
            tr *= exp(-vox.knobs.x * f32(fol));
            if (tr < 0.02) {
                return 0.0;
            }
        }
        t += 0.7;
    }
    return tr;
}

// One light at world point p: lighting.wgsl's falloff and cone (without the shadow atlas -- the
// voxel march stands in for it), linear colour in rgb, distance in w (0 = does not reach).
fn local_light_at(li: u32, p: vec3<f32>) -> vec4<f32> {
    let light = lights[li];
    let to_light = light.pos.xyz - p;
    let size2 = dot(to_light, to_light);
    let start2 = light.pos.w * light.pos.w;
    let end_mult = light_end_mult(light);
    let end2 = start2 * end_mult * end_mult;
    if (size2 >= end2 || size2 < 1e-6) {
        return vec4<f32>(0.0);
    }
    var cone = 1.0;
    if (light.dir.w > 0.5) {
        let inside = -dot(to_light, light_axis(light));
        if (inside <= 0.0) {
            return vec4<f32>(0.0);
        }
        let cos2 = (inside * inside) / size2;
        var min_inside2 = LOCAL_MIN_INSIDE2;
        if (light.diffuse.w > 0.0) {
            min_inside2 = light.diffuse.w;
        }
        if (cos2 < min_inside2) {
            return vec4<f32>(0.0);
        }
        let a_out = acos(sqrt(clamp(min_inside2, 0.0, 1.0)));
        let a_here = acos(sqrt(clamp(cos2, 0.0, 1.0)));
        let t = clamp((a_out - a_here) / max(a_out, 1e-4), 0.0, 1.0);
        cone = pow(t * t * (3.0 - 2.0 * t), light_shape(light));
    }
    let atten = light_core_atten(light, size2, start2) * light_fade(light, sqrt(size2 / max(end2, 1e-6)));
    let c = (light_rgb_diffuse(li, 1.0) + light_rgb_ambient(li, 1.0)) * (atten * cone);
    return vec4<f32>(c, sqrt(size2));
}

const LUMA: vec3<f32> = vec3<f32>(0.2126, 0.7152, 0.0722);

// GI-PHYS (WGR_GI_PHYS): what the lamp "gain 30" was standing in for. Two convention slips, both
// in this pass, made a voxel's radiance disagree with the pixel the main shader draws for the
// same surface under the same light:
//   1. shade() / lights_contrib() write radiance = albedo x light x N.L -- the light colour is
//      already irradiance/pi there (the probes' own ground hit uses the same form). This pass
//      divided by pi once more: every voxel sent back 1/pi of what its surface shows on screen.
//   2. The raster accumulates the texture as SAMPLED, i.e. sRGB-encoded (shade() decodes it with
//      srgb_to_linear first); this pass used it as linear reflectance. A 0.3 sRGB wall was taken
//      as 0.3 instead of 0.073 -- 4x too bright for dark albedos, 1.3x for light ones.
// The first is a flat 1/pi; the second partly hid it by day, which is why the sun bounce looked
// plausible while the lamps (whose bounce also loses the room's sky occlusion, GI_SKY_SHARE in
// shading.wgsl) needed x30. With GI-PHYS the voxel's radiance is exactly the main shader's:
// linear albedo, no extra pi, gain 1 for lamps and fixtures.
fn vox_srgb_to_linear(c: vec3<f32>) -> vec3<f32> {
    let lo = c / 12.92;
    let hi = pow((c + vec3<f32>(0.055)) / 1.055, vec3<f32>(2.4));
    return select(hi, lo, c <= vec3<f32>(0.04045));
}

@compute @workgroup_size(4, 4, 4)
fn cs_vox_light(@builtin(global_invocation_id) gid: vec3<u32>, @builtin(local_invocation_index) lid: u32,
                @builtin(workgroup_id) wid: vec3<u32>) {
    let dims = vec3<u32>(vox.dims.xyz);
    let local_on = vox.knobs.z > 0.0;
    let stride = select(4u, 8u, local_on);
    // --- GI-LOCAL: cull the light list against this workgroup's cube, before any return (every
    // invocation must reach the barriers).
    if (lid == 0u) {
        atomicStore(&wg_count, 0u);
    }
    workgroupBarrier();
    let cap_wg = min(u32(max(vox.local.y, 0.0)), LOCAL_MAX_WG);
    if (local_on) {
        let size_w = vox.origin.w;
        let lo = vox.origin.xyz + vec3<f32>(wid * 4u) * size_w;
        let hi = lo + vec3<f32>(4.0 * size_w);
        let count = min(u32(max(frame.cam_pos.w, 0.0)), 256u);
        for (var k = lid; k < count; k += 64u) {
            let light = lights[k];
            let reach = light.pos.w * light_end_mult(light);
            let dd = light.pos.xyz - clamp(light.pos.xyz, lo, hi);
            // A black light (by day NightEffect scales every colour to zero) is skipped too.
            let lum = dot(light_rgb_diffuse(k, 1.0) + light_rgb_ambient(k, 1.0), vec3<f32>(1.0));
            if (dot(dd, dd) < reach * reach && lum > 1e-5) {
                let slot = atomicAdd(&wg_count, 1u);
                if (slot < cap_wg) {
                    wg_lights[slot] = k;
                }
            }
        }
    }
    workgroupBarrier();
    let n_wg = min(atomicLoad(&wg_count), cap_wg);
    if (any(gid >= dims)) {
        return;
    }
    let v = vec3<i32>(gid);
    let i = gid.x + dims.x * (gid.y + dims.y * gid.z);
    let cnt = accum[i * stride + 3u];
    let solid = cnt & 0xffffu;
    let fol = cnt >> 16u;
    let n = solid + fol;
    if (n == 0u || vox.dims.w < 0.5) {
        textureStore(out_amb, v, vec4<f32>(0.0));
        textureStore(out_sun, v, vec4<f32>(0.0));
        textureStore(out_nrm, v, vec4<f32>(0.0));
        return;
    }
    var albedo = clamp(vec3<f32>(f32(accum[i * stride]), f32(accum[i * stride + 1u]), f32(accum[i * stride + 2u]))
        / (255.0 * f32(n)), vec3<f32>(0.0), vec3<f32>(1.0));
    // GI-PHYS: radiance = albedo x light, the main shader's form (see vox_srgb_to_linear).
    let phys = vox.local.z > 0.5;
    var inv_pi = 1.0 / PI;
    if (phys) {
        albedo = vox_srgb_to_linear(albedo);
        inv_pi = 1.0;
    }
    // Opaque as soon as any solid surface lies in it; alpha-tested coverage (leaves) builds up.
    var alpha = 1.0;
    if (solid == 0u) {
        alpha = min(1.0 - exp(-vox.knobs.x * f32(fol)), 0.85);
    }
    let size = vox.origin.w;
    let p = vox.origin.xyz + (vec3<f32>(gid) + vec3<f32>(0.5)) * size;

    // --- direct sun, through the sun proxy.
    let to_sun = normalize(-frame.sun_dir_world.xyz);
    var sun_l = vec3<f32>(0.0);
    var sun_n = vec3<f32>(0.0);
    if (vox.rsm.x > 0.5 && to_sun.y > 0.02) {
        let clip = vox.rsm_vp * vec4<f32>(p, 1.0);
        let uv = vec2<f32>(clip.x * 0.5 + 0.5, -clip.y * 0.5 + 0.5);
        if (all(uv > vec2<f32>(0.0)) && all(uv < vec2<f32>(1.0))) {
            let res = vox.rsm.y;
            // Four taps a voxel's width apart (~5 texels): a voxel is partly lit at a shadow edge.
            var lit = 0.0;
            var nsum = vec3<f32>(0.0);
            for (var k = 0; k < 4; k++) {
                let o = vec2<f32>(f32(k & 1) - 0.5, f32(k >> 1) - 0.5) * 2.5;
                let tc = vec2<i32>(clamp(uv * res + o, vec2<f32>(0.0), vec2<f32>(res - 1.0)));
                let d = textureLoad(rsm_depth, tc, 0);
                let ndc = vec2<f32>((f32(tc.x) + 0.5) / res * 2.0 - 1.0, 1.0 - (f32(tc.y) + 0.5) / res * 2.0);
                let wq = vox.rsm_inv_vp * vec4<f32>(ndc, d, 1.0);
                let q = wq.xyz / wq.w;
                // How far toward the sun the first surface lies from this voxel's centre.
                let ahead = dot(q - p, to_sun);
                let on = 1.0 - smoothstep(0.6 * size, 1.6 * size, ahead);
                lit += on;
                nsum += (textureLoad(rsm_normal, tc, 0).xyz * 2.0 - 1.0) * on;
            }
            lit *= 0.25;
            if (lit > 0.0) {
                sun_n = normalize(nsum + vec3<f32>(0.0, 1e-4, 0.0));
                let cos_s = max(dot(sun_n, to_sun), 0.0);
                let vis = (1.0 - terrain_sun_shadow(p.xz, p.y)) * cloud_sun_shadow(p.xz);
                sun_l = albedo * frame.sun_diffuse.rgb * (cos_s * vis * lit * vox.rsm.z * inv_pi);
            }
        }
    }

    // --- indirect: the probes' mean irradiance/pi at the voxel (their previous answer).
    var ind = vec3<f32>(0.0);
    if (frame.gi.x > 0.5) {
        let spacing = max(frame.giorigin.w, 0.01);
        let local = (p - frame.giorigin.xyz) / spacing - vec3<f32>(0.5);
        let pi = vec3<i32>(clamp(round(local), vec3<f32>(0.0), vec3<f32>(31.0, 7.0, 31.0)));
        if (frame.gi.w > 0.5) {
            // SH bases: L00 * Y00 is the mean of E(n)/pi over n (A0/pi = 1).
            ind = max(textureLoad(gi_probes, pi, 0).rgb * 0.2820948, vec3<f32>(0.0));
        } else {
            var s = vec3<f32>(0.0);
            for (var f = 0; f < 6; f++) {
                s += textureLoad(gi_probes, vec3<i32>(pi.x, pi.y + f * GI_NY, pi.z), 0).rgb;
            }
            ind = s / 6.0;
        }
    }
    if (vox.knobs.y > 0.0) {
        // REN-GI-013 (WGR_GI_MULTIBOUNCE): this feedback IS a bounce per frame already; with the
        // multi-bounce switch on it gets the same cap as the probes' ground and roof hits, so a
        // bright-walled room cannot run away whatever the albedo.
        let sd = frame.sun_diffuse.rgb;
        let k = sky_irradiance(vec3<f32>(0.0, 1.0, 0.0));
        ind = min(ind, vec3<f32>(vox.knobs.y * max(max(max(sd.r, sd.g), sd.b), max(max(k.r, k.g), k.b))));
    }
    var amb_l = albedo * ind * vox.rsm.w;
    var out_l = sun_l;
    var out_n = sun_n;
    if (local_on) {
        // --- GI-LOCAL: the lights that reach this workgroup, each shadowed through the voxels.
        // The cell's normal is the occupancy gradient (toward the empty side); a cell with no
        // clear one (a thin wall seen from both sides, a pole) takes each light as facing it.
        let di = vec3<i32>(dims);
        var g = vec3<f32>(0.0);
        g.x = f32(min(vox_occ(v - vec3<i32>(1, 0, 0), di, stride), 1u)) - f32(min(vox_occ(v + vec3<i32>(1, 0, 0), di, stride), 1u));
        g.y = f32(min(vox_occ(v - vec3<i32>(0, 1, 0), di, stride), 1u)) - f32(min(vox_occ(v + vec3<i32>(0, 1, 0), di, stride), 1u));
        g.z = f32(min(vox_occ(v - vec3<i32>(0, 0, 1), di, stride), 1u)) - f32(min(vox_occ(v + vec3<i32>(0, 0, 1), di, stride), 1u));
        let gl = length(g);
        let pg = vec3<f32>(gid) + vec3<f32>(0.5);
        var loc = vec3<f32>(0.0);
        var loc_dir = vec3<f32>(0.0);
        for (var k = 0u; k < n_wg; k++) {
            let li = wg_lights[k];
            let lc = local_light_at(li, p);
            if (lc.w <= 0.0) {
                continue;
            }
            let l_dir = (lights[li].pos.xyz - p) / lc.w;
            var facing = 1.0;
            if (gl > 0.5) {
                // Wrapped: a voxel is a 0.5 m lump, not a plane.
                facing = clamp((dot(g / gl, l_dir) + 0.3) / 1.3, 0.0, 1.0);
            }
            if (facing <= 0.0) {
                continue;
            }
            let q = (lights[li].pos.xyz - vox.origin.xyz) / size;
            let vis = vox_shadow(pg, q, di, stride, vox.local.x / size);
            if (vis <= 0.0) {
                continue;
            }
            let c = lc.rgb * (facing * vis);
            loc += c;
            loc_dir += l_dir * dot(c, LUMA);
        }
        let loc_l = albedo * loc * (vox.knobs.z * inv_pi);
        let wl = dot(loc_l, LUMA);
        if (wl > 0.0) {
            // The voxel's one stored direction, luminance-weighted between the sun's lit side and
            // the lights' (at night the sun term is zero: the lights' alone). Its LENGTH is the
            // coherence: lights from all sides shorten it and the probe march (ln < 0.05) then
            // takes the voxel as isotropic.
            let ws = dot(sun_l, LUMA);
            let coh = length(loc_dir) / max(dot(loc, LUMA), 1e-6);
            let ld = loc_dir / max(length(loc_dir), 1e-6);
            out_n = (sun_n * ws + ld * (wl * min(coh, 1.0))) / (ws + wl);
            out_l = sun_l + loc_l;
        }
        // Emissive fixtures (lamp glass, signal lamps): isotropic radiance the voxel sends
        // whatever lights it, faded by day like the shining faces it comes from.
        var e = vec3<f32>(f32(accum[i * stride + 4u]), f32(accum[i * stride + 5u]), f32(accum[i * stride + 6u]))
            / (64.0 * f32(n));
        if (phys) {
            // shade(): rgb = albedo x (emissive + ...), both decoded to linear. The part above 1
            // (the x12 lamp-glass boost) is HDR already and kept as it is.
            e = (vox_srgb_to_linear(min(e, vec3<f32>(1.0))) + max(e - vec3<f32>(1.0), vec3<f32>(0.0))) * albedo;
        }
        let day = clamp(frame.sun_dir_world.w, 0.0, 1.0);
        amb_l += e * (vox.knobs.w * (1.0 - day) * inv_pi);
    }
    textureStore(out_amb, v, vec4<f32>(amb_l, alpha));
    textureStore(out_sun, v, vec4<f32>(out_l, alpha));
    textureStore(out_nrm, v, vec4<f32>(out_n, 0.0));
}

@group(1) @binding(10) var src_amb: texture_3d<f32>;
@group(1) @binding(11) var src_sun: texture_3d<f32>;
@group(1) @binding(12) var src_nrm: texture_3d<f32>;
@group(1) @binding(13) var dst_amb: texture_storage_3d<rgba16float, write>;
@group(1) @binding(14) var dst_sun: texture_storage_3d<rgba16float, write>;
@group(1) @binding(15) var dst_nrm: texture_storage_3d<rgba8snorm, write>;

// One mip from the level below: radiance averaged by opacity (an empty child adds nothing to
// what the cell sends back), opacity as 2x the mean -- a one-voxel wall across a two-voxel cell
// still stops the ray that crosses the cell.
@compute @workgroup_size(4, 4, 4)
fn cs_vox_mip(@builtin(global_invocation_id) gid: vec3<u32>) {
    let dd = vec3<u32>(textureDimensions(dst_amb));
    if (any(gid >= dd)) {
        return;
    }
    let sd = vec3<i32>(textureDimensions(src_amb));
    var amb = vec3<f32>(0.0);
    var sun = vec3<f32>(0.0);
    var nrm = vec3<f32>(0.0);
    var a = 0.0;
    for (var c = 0; c < 8; c++) {
        let s = min(vec3<i32>(gid) * 2 + vec3<i32>(c & 1, (c >> 1) & 1, (c >> 2) & 1), sd - vec3<i32>(1));
        let va = textureLoad(src_amb, s, 0);
        let vs = textureLoad(src_sun, s, 0);
        let vn = textureLoad(src_nrm, s, 0);
        amb += va.rgb * va.a;
        sun += vs.rgb * va.a;
        nrm += vn.xyz * va.a;
        a += va.a;
    }
    let inv = 1.0 / max(a, 1e-4);
    let alpha = min(a * 0.25, 1.0);
    let ln = length(nrm);
    var n_out = vec3<f32>(0.0);
    if (ln > 1e-3) {
        n_out = nrm / ln;
    }
    textureStore(dst_amb, vec3<i32>(gid), vec4<f32>(amb * inv, alpha));
    textureStore(dst_sun, vec3<i32>(gid), vec4<f32>(sun * inv, alpha));
    textureStore(dst_nrm, vec3<i32>(gid), vec4<f32>(n_out, 0.0));
}
