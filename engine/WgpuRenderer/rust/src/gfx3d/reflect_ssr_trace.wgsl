// REFLECT-001 R.6: the screen-space reflection march, once per pixel, before the colour pass.
//
// Measured 2026-11-02 at the owner's settings (2560x1080, MSAA 8x, render scale 125 % -> 3D at
// 3200x1350): with the march inside the object shader the 21-Peugeot scene fell from 120 FPS
// (reflections off) to 44 (Medium) and 38 (Very high). Every paint fragment the colour pass
// shaded marched -- dense car meshes under 8x MSAA shade several fragments for many pixels, and
// a pixel covered by a hidden car marched for that one too. Here every pixel marches at most
// once (Medium and High: one pixel in four), and the colour pass only reads the result
// (shader3d.wgsl reflect_ssr_gather).
//
// Inputs are what GTAO already has this frame: the linear view-Z chain built from the depth
// prepass (the march's nearest-surface pyramid) and the single-sample view-space normal. The
// object prepass marks the surfaces that reflect (R.6d, gbuffer.wgsl oct_mark), so only those
// pixels march, and only up to tune.y metres. Window panes are not in the prepass at all: they keep
// marching per fragment in the object shader.
//
// The march runs in VIEW space (the space the prepass normals are in; positions reconstructed
// from linear z as gtao.wgsl does), with `proj` taking it to clip space and `reproj` to the
// previous frame's clip space (reflect_ssr.rs: reproj * inverse(view)).

#import ssr_march::{ssr_march, SsrMarchIn}
#import gbuffer::{oct_decode, oct_marked, oct_unmark}

struct TraceParams {
    // The main camera's projection: view space -> this frame's clip space.
    proj: mat4x4<f32>,
    // View space -> the previous frame's clip space.
    reproj: mat4x4<f32>,
    // x = 1 when the march runs this frame, y/z = full-resolution size, w = reach (m).
    misc: vec4<f32>,
    // x = pixels per trace texel along each axis (1 or 2), y = farthest view z traced (m),
    // z = finest pyramid level (0), w = iteration budget.
    tune: vec4<f32>,
};

@group(0) @binding(0) var ssr_depth: texture_2d<f32>;
@group(0) @binding(1) var normal_tex: texture_2d<f32>;
@group(0) @binding(2) var<uniform> params: TraceParams;
// x = hit uv in the previous frame, y = (log2(1 + pixels per unit GGX alpha at the hit) / 16,
// confidence), both pack2x16unorm. 0 = no hit.
@group(0) @binding(3) var hits: texture_storage_2d<rg32uint, write>;

// Matches SKY_Z in gtao_depth_mips.wgsl: nothing was drawn there.
const SKY_Z: f32 = 1.0e7;

@compute @workgroup_size(8, 8)
fn cs_trace(@builtin(global_invocation_id) gid: vec3<u32>) {
    let odims = vec2<i32>(textureDimensions(hits));
    let t = vec2<i32>(gid.xy);
    if (t.x >= odims.x || t.y >= odims.y) {
        return;
    }
    let scale = max(i32(params.tune.x + 0.5), 1);
    let ddims = vec2<i32>(textureDimensions(ssr_depth, 0));
    // The texel stands for the top-left pixel of its block (the colour pass weighs it there).
    let px = min(t * scale, ddims - vec2<i32>(1));
    var res = vec2<u32>(0u, 0u);
    let z = textureLoad(ssr_depth, px, 0).r;
    // R.6d: only pixels whose surface reflects (marked by the object prepass); the ground, the
    // trees and the sky around a car do not march.
    let code = textureLoad(normal_tex, px, 0).xy;
    if (params.misc.x > 0.5 && z < min(params.tune.y, SKY_Z) && oct_marked(code)) {
        let uv = (vec2<f32>(px) + vec2<f32>(0.5)) / vec2<f32>(ddims);
        let ndc = vec2<f32>(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0);
        let pos = vec3<f32>(ndc.x / params.proj[0][0], ndc.y / params.proj[1][1], 1.0) * z;
        let v = normalize(pos);
        var n = oct_decode(oct_unmark(code));
        // Towards the camera, as the object shader's geometric normal is.
        if (dot(n, v) > 0.0) {
            n = -n;
        }
        let dir = reflect(v, n);
        let prm = SsrMarchIn(params.proj, params.reproj, params.misc, params.tune, params.proj[1][1]);
        let hit = ssr_march(ssr_depth, prm, pos + n * 0.02, dir);
        if (hit.w > 0.0) {
            // The lobe scale as log2(1 + px) / 16 (exact to well under 1 % up to 65535 px, where
            // every lobe is the blurriest mip anyway); unorm pairs need no f16 capability.
            res = vec2<u32>(pack2x16unorm(clamp(hit.xy, vec2<f32>(0.0), vec2<f32>(1.0))),
                            pack2x16unorm(vec2<f32>(log2(1.0 + clamp(hit.z, 0.0, 65535.0)) / 16.0,
                                                    clamp(hit.w, 0.0, 1.0))));
        }
    }
    textureStore(hits, t, vec4<u32>(res, 0u, 0u));
}
