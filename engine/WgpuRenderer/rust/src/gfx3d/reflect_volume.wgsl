// REFLECT-VOL (WGR_REFLECT_VOLUME=1; reflect_volume.rs, shaders/reflect_volume.wgsl): what an
// opaque reflective pixel's ray meets when the screen cannot answer it, at HALF resolution.
//
// One texel per 2x2 block of the scene depth. It takes the first pixel of its block the object
// prepass marked as reflecting (gbuffer.wgsl oct_marked) -- the same set the screen-space trace
// marches -- reflects the view ray about that pixel's prepass normal, and records:
//
//   x, y = the voxel scene along the ray: radiance (premultiplied) and the opacity met, f16
//   z, w = what the probe volume holds about the ray's direction (radiance, f16) and the
//          pixel's linear view z (f16), which the colour pass weighs the texel by
//
// The colour pass (shader3d.wgsl reflect_volume_gather) blends four texels by depth, so a car's
// edge never takes the ground's texel. It decides there, per fragment and by the lobe's
// roughness, how the miss splits between the probes and the sky (it has the material; this pass
// does not). Empty texel (nothing marked in the block): all zero.
//
// Group 0 is the camera group (frame UBO, sky SH, probe textures) at the main camera's offset,
// as the SSGI trace binds it; group 1 is this pass's own.
#import frame::{frame, gi_irradiance, sky_irradiance}
#import gbuffer::{oct_decode, oct_marked, oct_unmark}
#import reflect_volume::{VolPlace, reflect_volume_march, REFLECT_VOLUME_LIFT, reflect_volume_pack_halves}

struct VolParams {
    // view space -> this frame's clip space
    proj: mat4x4<f32>,
    // view space -> camera-relative world (no translation: geometry is camera-relative)
    inv_view: mat4x4<f32>,
    // x = 1 when the pass runs, y = farthest view z served (m), z/w unused
    misc: vec4<f32>,
    // xyz = ABSOLUTE world of voxel (0,0,0)'s corner, w = voxel size
    vox_origin: vec4<f32>,
    // xyz = voxel counts, w = 1 once the grid holds a raster
    vox_dims: vec4<f32>,
    // x = indirect gain (times frame.sun_ambient.w), y = sun gain, z = reach (m), w unused
    knobs: vec4<f32>,
};

@group(1) @binding(0) var ssr_depth: texture_2d<f32>;
@group(1) @binding(1) var normal_tex: texture_2d<f32>;
@group(1) @binding(2) var<uniform> V: VolParams;
@group(1) @binding(3) var vol_out: texture_storage_2d<rgba32uint, write>;
@group(1) @binding(4) var vox_amb: texture_3d<f32>;
@group(1) @binding(5) var vox_sun: texture_3d<f32>;
@group(1) @binding(6) var vox_nrm: texture_3d<f32>;
@group(1) @binding(7) var vox_samp: sampler;

// Matches SKY_Z in gtao_depth_mips.wgsl: nothing was drawn there.
const SKY_Z: f32 = 1.0e7;

@compute @workgroup_size(8, 8)
fn cs_reflect_volume(@builtin(global_invocation_id) gid: vec3<u32>) {
    let od = vec2<i32>(textureDimensions(vol_out));
    let t = vec2<i32>(gid.xy);
    if (t.x >= od.x || t.y >= od.y) {
        return;
    }
    let dd = vec2<i32>(textureDimensions(ssr_depth, 0));
    var px = vec2<i32>(-1);
    var z = 0.0;
    var code = vec2<f32>(0.0);
    if (V.misc.x > 0.5) {
        for (var k = 0; k < 4; k++) {
            let q = min(t * 2 + vec2<i32>(k & 1, k >> 1u), dd - vec2<i32>(1));
            let zq = textureLoad(ssr_depth, q, 0).r;
            let cq = textureLoad(normal_tex, q, 0).xy;
            if (px.x < 0 && zq > 0.0 && zq < min(V.misc.y, SKY_Z) && oct_marked(cq)) {
                px = q;
                z = zq;
                code = cq;
            }
        }
    }
    if (px.x < 0) {
        textureStore(vol_out, t, vec4<u32>(0u));
        return;
    }
    let uv = (vec2<f32>(px) + vec2<f32>(0.5)) / vec2<f32>(dd);
    let ndc = vec2<f32>(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0);
    let pos = vec3<f32>(ndc.x / V.proj[0][0], ndc.y / V.proj[1][1], 1.0) * z;
    let v = normalize(pos);
    var n = oct_decode(oct_unmark(code));
    // Towards the camera, as the object shader's geometric normal is.
    if (dot(n, v) > 0.0) {
        n = -n;
    }
    let dir = reflect(v, n);
    let p_w = (V.inv_view * vec4<f32>(pos, 1.0)).xyz;
    let n_w = normalize((V.inv_view * vec4<f32>(n, 0.0)).xyz);
    let d_w = normalize((V.inv_view * vec4<f32>(dir, 0.0)).xyz);

    var vox = vec4<f32>(0.0);
    if (V.vox_dims.w > 0.5) {
        var pl: VolPlace;
        pl.origin = V.vox_origin.xyz - frame.cam_pos.xyz;
        pl.size = V.vox_origin.w;
        pl.dims = V.vox_dims.xyz;
        pl.amb_k = V.knobs.x * frame.sun_ambient.w;
        pl.sun_k = V.knobs.y;
        pl.t_max = V.knobs.z;
        pl.lod_start = 0.0;
        vox = reflect_volume_march(vox_amb, vox_sun, vox_nrm, vox_samp, pl, p_w + n_w * REFLECT_VOLUME_LIFT, d_w);
    }
    // What leaves the grid: the probes about the ray's direction where the volume covers the
    // pixel, else the sky's irradiance about it -- both in the sky-ambient units shade() scales by
    // frame.sun_ambient.w, so scaled here to read as radiance.
    let g = gi_irradiance(p_w + frame.cam_pos.xyz, d_w);
    let probe = mix(sky_irradiance(d_w), g.rgb, g.a) * frame.sun_ambient.w;
    let c = clamp(vox.rgb, vec3<f32>(0.0), vec3<f32>(60000.0));
    let pr = clamp(probe, vec3<f32>(0.0), vec3<f32>(60000.0));
    textureStore(vol_out, t, vec4<u32>(reflect_volume_pack_halves(c.rg), reflect_volume_pack_halves(vec2<f32>(c.b, clamp(vox.a, 0.0, 1.0))),
                                       reflect_volume_pack_halves(pr.rg), reflect_volume_pack_halves(vec2<f32>(pr.b, z))));
}
