// MOTION-BLUR (visual-gap audit item 9, motion_blur.rs): per-pixel camera + object motion blur
// from the DLSS/TAAU velocity buffer, at output resolution after the upscaler and DOF.
//
// A port of Bevy's motion blur (bevy_core_pipeline/src/motion_blur/motion_blur.wgsl, MIT OR
// Apache-2.0, https://github.com/bevyengine/bevy): samples spread symmetrically along the pixel's
// own exposure vector (velocity x shutter angle) with interleaved-gradient-noise jitter, and the
// velocity test that keeps a still foreground from bleeding into a moving background (a sample in
// front of the pixel counts only if its own motion could have carried it over the pixel). Bevy's
// argument for the velocity test over a depth heuristic holds here too (it is scale-free).
//
// Changes for this renderer:
//   * velocity is render resolution (Rg16Float, uv units, current - previous, y down; temporal.wgsl
//     fs_velocity) and the image is output resolution, so both are read by uv;
//   * depth is reversed-Z (near = 1, sky = 0), as Bevy's;
//   * the FIRST-PERSON WEAPON is excluded: its pixels carry the camera's reprojection (velocity of
//     a point at the weapon's depth that the camera turned past), not its own motion -- the same
//     mismatch as RFG-136's sway smear. A pixel nearer than `near_depth` (stored depth above it,
//     ~1.2 m) is neither blurred nor taken as a sample;
//   * the exposure vector is capped in pixels, so a teleport frame cannot smear the screen.
struct MbParams {
    // x = shutter angle (strength), y = samples per side, z = frame index, w = max exposure (px)
    a: vec4<f32>,
    // x = stored depth at the weapon-exclusion distance (pixels with depth > x are excluded),
    // y/z = output size, w = 1 / output aspect (unused)
    b: vec4<f32>,
};

@group(0) @binding(0) var src: texture_2d<f32>;
@group(0) @binding(1) var samp: sampler;
@group(0) @binding(2) var velocity: texture_2d<f32>;
@group(0) @binding(3) var depth: texture_depth_2d;
@group(0) @binding(4) var<uniform> P: MbParams;

struct VsOut {
    @builtin(position) pos: vec4<f32>,
    @location(0) uv: vec2<f32>,
};

@vertex
fn vs_mb(@builtin(vertex_index) vi: u32) -> VsOut {
    let x = f32((vi << 1u) & 2u);
    let y = f32(vi & 2u);
    var o: VsOut;
    o.pos = vec4<f32>(x * 2.0 - 1.0, 1.0 - y * 2.0, 0.0, 1.0);
    o.uv = vec2<f32>(x, y);
    return o;
}

fn ign(p: vec2<f32>, f: f32) -> f32 {
    let q = p + vec2<f32>(5.588238, 5.588238) * f;
    return fract(52.9829189 * fract(dot(q, vec2<f32>(0.06711056, 0.00583715))));
}

fn vel_at(uv: vec2<f32>) -> vec2<f32> {
    let d = vec2<i32>(textureDimensions(velocity));
    let c = clamp(vec2<i32>(uv * vec2<f32>(d)), vec2<i32>(0), d - vec2<i32>(1));
    return textureLoad(velocity, c, 0).rg;
}

fn depth_at(uv: vec2<f32>) -> f32 {
    let d = vec2<i32>(textureDimensions(depth));
    let c = clamp(vec2<i32>(uv * vec2<f32>(d)), vec2<i32>(0), d - vec2<i32>(1));
    return textureLoad(depth, c, 0);
}

@fragment
fn fs_mb(in: VsOut) -> @location(0) vec4<f32> {
    let size = vec2<f32>(textureDimensions(src));
    let base = textureSampleLevel(src, samp, in.uv, 0.0);
    let this_depth = depth_at(in.uv);
    // The first-person weapon (and anything else within the exclusion distance) stays sharp.
    if (this_depth > P.b.x) {
        return base;
    }
    var mv = vel_at(in.uv);
    if (any(mv != mv)) {
        return base;
    }
    var exposure = P.a.x * mv;
    let ex_px = length(exposure * size);
    if (ex_px > P.a.w) {
        exposure = exposure * (P.a.w / ex_px);
    }
    if (dot(exposure * size, exposure * size) < 1.0) {
        return base;
    }
    let n = max(i32(P.a.y), 1);
    let ddims = vec2<i32>(textureDimensions(depth));
    let vdims = vec2<i32>(textureDimensions(velocity));
    let noise = ign(in.pos.xy, P.a.z);
    var acc = vec4<f32>(0.0);
    var wsum = 0.0;
    for (var i = -n; i < n; i++) {
        let step_v = 0.5 * exposure * (f32(i) + noise) / f32(n);
        let suv = in.uv + step_v;
        if (any(suv < vec2<f32>(0.0)) || any(suv > vec2<f32>(1.0))) {
            continue;
        }
        // Loads inline, not through vel_at/depth_at: a textureLoad in a helper called from a loop
        // is the naga SPIR-V "Expression not cached" trap (hybrid-gi-probe-volume).
        let sd = textureLoad(depth, clamp(vec2<i32>(suv * vec2<f32>(ddims)), vec2<i32>(0), ddims - vec2<i32>(1)), 0);
        // A weapon pixel is never a sample: its colour would smear over the world it covers.
        if (sd > P.b.x) {
            continue;
        }
        var w = 1.0;
        let in_fg = !(sd < this_depth && sd > 0.0);
        if (sd != 0.0 && in_fg) {
            let sm = textureLoad(velocity, clamp(vec2<i32>(suv * vec2<f32>(vdims)), vec2<i32>(0), vdims - vec2<i32>(1)), 0).rg;
            let frag_speed = length(step_v);
            let sample_speed = length(sm) * 0.5;
            let cos_a = dot(step_v, sm) / max(frag_speed * sample_speed * 2.0, 1e-9);
            if (sample_speed * clamp(abs(cos_a), 0.0, 1.0) < frag_speed) {
                w = 0.0;
            }
        }
        wsum += w;
        acc += w * textureSampleLevel(src, samp, suv, 0.0);
    }
    if (wsum <= 0.0) {
        return base;
    }
    return acc / wsum;
}
