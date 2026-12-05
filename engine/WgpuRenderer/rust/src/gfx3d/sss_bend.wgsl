// SSS-BEND-001 — screen-space sun shadows for ground vegetation (gfx3d/sss_bend.rs).
//
// After Bend Studio's "Days Gone" screen-space shadows (Graham Aldridge, SIGGRAPH 2023): from
// every pixel, march the depth buffer TOWARD THE SUN for a short world distance; a depth sample
// that lies in front of the ray by less than an assumed occluder THICKNESS is a blade, a stone or
// a stem between this pixel and the sun. The output is a sun-visibility mask the grass and the
// terrain multiply into their direct sun ALONGSIDE the cascade shadow (max of the two
// occlusions), so near grass need not draw into the shadow map at all: the screen already holds
// it at pixel resolution, where a cascade texel is a whole clump.
//
// What is Bend's and what is not, yet:
//   * Taken: the march toward the light over the scene depth, a per-sample thickness test (a
//     thin blade shadows only what is right behind it, not everything beyond it), a near-to-far
//     softening (far samples cast lighter), a dither the existing spatial blur-free consumers
//     tolerate, and the fade with view distance.
//   * NOT yet: Bend's dispatch layout (one wave per light-space tile, the wave walking 64 pixels
//     of a line toward the projected light point with the depths shared through LDS). That is
//     how Bend makes it cost ~0.3 ms; it changes the cost, not the picture. This pass marches
//     per pixel, which gives the same mask, so the LOOK can be judged first (build -> look ->
//     measure -> optimise).
//
// Inputs: GTAO's linear view-Z chain (mip 0 = the nearest-resolved scene depth, positions
// reconstructed exactly as gtao.wgsl's view_pos) and the sun direction in that view space.
//
// SSS-ALL (WGR_SSS_ALL=1; default off = ground-only as before): the SAME march, the same depth
// loads, answers a second question in .g for every other surface (walls, sills, vehicles,
// soldiers, weapons, props, trees, Grove leaves; shading.wgsl shade() reads it). Channel .r is
// computed exactly as before, so grass and terrain see no change. What .g adds, after Godot's
// screen-space contact shadows (godotengine/godot PR #118045, MIT, itself after Bend):
//   * a SLOPE-AWARE bias: Godot pushes each sampled depth back by its one-pixel depth gradient
//     so a surface seen at a grazing angle does not shadow itself (acne). Here the gradient is
//     the receiver's own, from its prepass normal (one load per pixel instead of a second load
//     per sample): one pixel of depth slope, z * pixel_angle * tan(view angle), clamped.
//   * a thicker occluder window (window sills, limbs, door frames are 0.1-0.3 m deep, not a
//     blade), still a window: Godot's and Bend's halo control -- an occluder far in front of the
//     ray (a silhouette edge, the next house) is rejected, not taken as a wall.
//   * .b = sqrt(z / max_z), the receiver depth the mask was computed for, so a fragment whose
//     depth is not the prepass depth at its pixel (glass, an MSAA edge, a silhouette's
//     background) ignores the mask instead of borrowing a neighbour's shadow (frame.wgsl
//     sss_all_occ).
//   Not taken: Godot's frame-count jitter (the mask keeps the static per-pixel dither the grass
//   was tuned with; DLSS jitters the sampling position under it anyway) and its pixel-length
//   rays (this stays a world-length march, as the grass needs).

struct SssParams {
    proj: vec4<f32>,    // x = proj[0][0], y = proj[1][1], z = near, w = 1 when ON this frame
    screen: vec4<f32>,  // xy = size, zw = 1/size
    light: vec4<f32>,   // xyz = toward the sun, VIEW space (unit), w = sun height (world y)
    tune: vec4<f32>,    // x = reach (m), y = thickness (m), z = steps, w = max view z (m)
    all: vec4<f32>,     // SSS-ALL: x = 1 on, y = thickness (m), z = slope-bias scale (pixels), w = fade-out view z (m)
};

@group(0) @binding(0) var depth_mips: texture_2d<f32>;
@group(0) @binding(1) var<uniform> params: SssParams;
@group(0) @binding(2) var sss_out: texture_storage_2d<rgba8unorm, write>;
// SSS-ALL: the prepass's VIEW-space normal (octahedral, gbuffer.wgsl), same size as depth mip 0.
@group(0) @binding(3) var normal_tex: texture_2d<f32>;

const SKY_Z: f32 = 1.0e7;

fn view_pos(px: vec2<f32>, z: f32) -> vec3<f32> {
    let uv = (px + vec2<f32>(0.5)) * params.screen.zw;
    let ndc = vec2<f32>(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0);
    return vec3<f32>(ndc.x / params.proj.x, ndc.y / params.proj.y, 1.0) * z;
}

// The pixel a view-space point lands on (inverse of view_pos).
fn view_to_px(q: vec3<f32>) -> vec2<f32> {
    let ndc = vec2<f32>(q.x * params.proj.x, q.y * params.proj.y) / q.z;
    let uv = vec2<f32>(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5);
    return uv * params.screen.xy - vec2<f32>(0.5);
}

// gbuffer.wgsl oct_unmark + oct_decode, as gtao.wgsl inlines them (this module is not composed).
fn oct_normal(e_in: vec2<f32>) -> vec3<f32> {
    var e = e_in;
    if (abs(e.x) > 1.125) {
        e.x = sign(e.x) * min((abs(e.x) - 1.25) / 0.75, 1.0);
    }
    var v = vec3<f32>(e.xy, 1.0 - abs(e.x) - abs(e.y));
    if (v.z < 0.0) {
        let s = vec2<f32>(select(-1.0, 1.0, v.x >= 0.0), select(-1.0, 1.0, v.y >= 0.0));
        v = vec3<f32>((vec2<f32>(1.0) - abs(v.yx)) * s, v.z);
    }
    return normalize(v);
}

fn ign(px: vec2<f32>) -> f32 {
    return fract(52.9829189 * fract(dot(px, vec2<f32>(0.06711056, 0.00583715))));
}

@compute @workgroup_size(8, 8, 1)
fn cs_sss_bend(@builtin(global_invocation_id) gid: vec3<u32>) {
    let dims = vec2<i32>(textureDimensions(sss_out));
    let px = vec2<i32>(gid.xy);
    if (px.x >= dims.x || px.y >= dims.y) {
        return;
    }
    // Off this frame (the A/B toggle), sun below the horizon, or nothing here: fully lit.
    let z = textureLoad(depth_mips, px, 0).r;
    let max_z = params.tune.w;
    if (params.proj.w < 0.5 || params.light.w < 0.02 || z >= SKY_Z * 0.5 || z > max_z) {
        textureStore(sss_out, px, vec4<f32>(1.0));
        return;
    }
    let pxf = vec2<f32>(px);
    let p = view_pos(pxf, z);
    let l = params.light.xyz;
    let reach = params.tune.x;
    let steps = max(i32(params.tune.z), 1);
    // Thickness and bias grow with distance: a depth texel covers more metres further out, and a
    // fixed bias would either self-shadow far ground or miss near blades.
    let thickness = params.tune.y * (1.0 + z * 0.03);
    let bias = 0.015 + z * 0.0015;
    let noise = ign(pxf);
    var occ = 0.0;
    // SSS-ALL: the other surfaces' window and slope bias (see the header).
    let all_on = params.all.x > 0.5;
    var bias_all = bias;
    var thick_all = thickness;
    if (all_on) {
        let n = oct_normal(textureLoad(normal_tex, px, 0).xy);
        let v = normalize(p);
        let c = clamp(abs(dot(n, v)), 1.0e-3, 1.0);
        let tan_v = min(sqrt(max(1.0 - c * c, 0.0)) / c, 8.0);
        let pix = z * 2.0 / (params.proj.y * params.screen.y);
        bias_all = bias + params.all.z * pix * tan_v;
        thick_all = max(params.all.y * (1.0 + z * 0.03), bias_all * 2.0);
    }
    var occ_all = 0.0;
    for (var i = 0; i < steps; i = i + 1) {
        // Quadratic spacing: dense near the receiver, where contact shadows are decided.
        let f = (f32(i) + noise) / f32(steps);
        let t = reach * (0.02 + f * f);
        let q = p + l * t;
        if (q.z <= params.proj.z) {
            break;
        }
        let qp = view_to_px(q);
        if (any(qp < vec2<f32>(0.0)) || any(qp > params.screen.xy - vec2<f32>(1.0))) {
            break;
        }
        let zs = textureLoad(depth_mips, vec2<i32>(qp + vec2<f32>(0.5)), 0).r;
        // How far the scene surface at that pixel lies IN FRONT of the ray point.
        let dz = q.z - zs;
        // Bend's softening: what is far along the ray darkens less (a penumbra stand-in).
        let soft = 1.0 - 0.6 * smoothstep(0.3, 1.0, t / reach);
        if (dz > bias && dz < thickness) {
            occ = max(occ, soft);
        }
        if (all_on && dz > bias_all && dz < thick_all) {
            occ_all = max(occ_all, soft);
        }
    }
    // Fade the whole term out toward max_z, where a depth texel no longer resolves a blade.
    let fade = 1.0 - smoothstep(max_z * 0.6, max_z, z);
    occ = occ * fade;
    // .g is a CONTACT term: gone by all.w (30 m). Past it the cascade resolves what matters, and the growing
    // occluder window reads a whole tree crown as solid (mid-distance OFP trees went black, 2026-11-26).
    occ_all = occ_all * fade * (1.0 - smoothstep(params.all.w * 0.5, params.all.w, z));
    textureStore(sss_out, px, vec4<f32>(1.0 - occ, 1.0 - occ_all, sqrt(clamp(z / max_z, 0.0, 1.0)), 1.0));
}
