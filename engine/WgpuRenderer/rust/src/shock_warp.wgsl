// SHOCKWAVE (WGR_SHOCKWAVE): bend the OPAQUE scene through the blast shells.
//
// Runs in the world segment right after shock_mask.wgsl, before the volumetric smoke and the
// transparent replay. The scene colour at this point is copied (or MSAA-resolved) into a snapshot;
// this pass samples the snapshot at the bent position and writes it back over the target, only
// where a shell bends anything (elsewhere it discards and the target keeps its own samples). The
// smoke, the particles and the first-person weapon are drawn afterwards, unbent: bending the
// finished frame in the tonemap pulled the sky through smoke over a hillside and left blue blobs
// in the plume (2026-11-28 A/B).

@group(0) @binding(0) var mask_tex: texture_2d<f32>;
@group(0) @binding(1) var scene_tex: texture_2d<f32>;
@group(0) @binding(2) var samp: sampler;
@group(0) @binding(3) var<uniform> wp: vec4<f32>; // x = debug view

struct VsOut {
    @builtin(position) clip: vec4<f32>,
    @location(0) uv: vec2<f32>,
};

@vertex
fn vs_main(@builtin(vertex_index) vi: u32) -> VsOut {
    let uv = vec2<f32>(f32((vi << 1u) & 2u), f32(vi & 2u));
    var out: VsOut;
    out.uv = uv;
    out.clip = vec4<f32>(uv * vec2<f32>(2.0, -2.0) + vec2<f32>(-1.0, 1.0), 0.0, 1.0);
    return out;
}

@fragment
fn fs_warp(in: VsOut) -> @location(0) vec4<f32> {
    let m = textureSampleLevel(mask_tex, samp, in.uv, 0.0).rgb;
    if (dot(m.xy, m.xy) < 1.0e-10 && m.z < 1.0e-4) {
        discard;
    }
    let src = clamp(in.uv + m.xy, vec2<f32>(0.0), vec2<f32>(1.0));
    var c = textureSampleLevel(scene_tex, samp, src, 0.0).rgb * (1.0 + m.z);
    if (wp.x > 0.5) {
        // WGR_SHOCKWAVE_DEBUG: the shift in red over a blue tint (the tint = the pass ran here)
        c = mix(c * vec3<f32>(0.8, 0.9, 1.2), vec3<f32>(4.0, 0.0, 0.0), clamp(length(m.xy) * 150.0, 0.0, 1.0));
    }
    return vec4<f32>(c, 1.0);
}
