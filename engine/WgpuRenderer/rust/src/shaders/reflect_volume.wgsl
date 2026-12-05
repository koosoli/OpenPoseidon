#define_import_path reflect_volume

// REFLECT-VOL (WGR_REFLECT_VOLUME=1, default off; docs/handover/REFLECT-VOLUME.md): where the
// screen-space march finds nothing, the reflected ray goes on through the voxel GI scene
// (gfx3d/gi_voxel.rs, REN-GI-011: the retained objects rasterised into a 64 x 24 x 64 m grid of
// 0.5 m voxels around the camera, lit by the sun through the sun proxy and by the probes) before
// the probe volume and then the sky take what is left. The order is the one Solstice states for
// its reflections ("screen space, then the volume, then sky", SamG-Coder/solstice, MIT; the
// idea, not code: see CREDITS.md).
//
// Shared by the half-resolution pass that serves opaque reflective surfaces
// (gfx3d/reflect_volume.wgsl) and the object shader's per-fragment path for window panes, which
// the depth prepass does not hold (gfx3d/shader3d.wgsl). Textures are parameters, as in
// ssr_march, so the one march runs in either place.
//
// Positions are CAMERA-RELATIVE world; `origin` is the grid's (0,0,0) corner in that space.

struct VolPlace {
    // xyz = camera-relative world of voxel (0,0,0)'s corner, w = voxel size (m)
    origin: vec3<f32>,
    size: f32,
    // voxel counts
    dims: vec3<f32>,
    // what a voxel's indirect (probe-lit) radiance and its direct-sun radiance are multiplied by
    // to read as the screen's radiance (gi_voxel.wgsl stores sun / pi and indirect without the
    // sky-ambient knob)
    amb_k: f32,
    sun_k: f32,
    // the farthest the ray goes (m)
    t_max: f32,
    // coarsest level the march may use first (0 = 0.5 m voxels): a rough lobe starts blurrier
    lod_start: f32,
};

// Front to back through the voxel scene from p along d (camera-relative world). Returns the
// radiance gathered (premultiplied: already weighted by what it passed) and the opacity met; the
// caller gives the remaining (1 - a) of the ray to the probe volume or the sky. `p` must already
// stand clear of the reflecting surface's own voxels (the caller pushes it out along the normal).
//
// The level grows with distance as a cone does -- the finest for the first 4 m, then 1 m and 2 m
// voxels -- and each level steps at 0.7 of its voxel, as the probes' march (gi_probes.wgsl
// vox_march) does. The sun part is only taken from the side the sun lights.
fn reflect_volume_march(vamb: texture_3d<f32>, vsun: texture_3d<f32>, vnrm: texture_3d<f32>,
                        samp: sampler, pl: VolPlace, p: vec3<f32>, d: vec3<f32>) -> vec4<f32> {
    var l = vec3<f32>(0.0);
    var a = 0.0;
    let ext = pl.dims * pl.size;
    let dd = select(d, vec3<f32>(1e-6), abs(d) < vec3<f32>(1e-6));
    let inv = 1.0 / dd;
    let t0 = (pl.origin - p) * inv;
    let t1 = (pl.origin + ext - p) * inv;
    let t_in = max(max(min(t0.x, t1.x), min(t0.y, t1.y)), min(t0.z, t1.z));
    let t_out = min(min(max(t0.x, t1.x), max(t0.y, t1.y)), max(t0.z, t1.z));
    var t = max(t_in, 0.0);
    let t_end = min(t_out, pl.t_max);
    for (var s = 0; s < 48; s++) {
        if (t >= t_end || a > 0.96) {
            break;
        }
        var lod = pl.lod_start;
        if (t > 4.0) {
            lod = max(lod, 1.0);
        }
        if (t > 12.0) {
            lod = 2.0;
        }
        let step = 0.7 * pl.size * exp2(lod);
        let uvw = (p + d * t - pl.origin) / ext;
        let am = textureSampleLevel(vamb, samp, uvw, lod);
        if (am.a > 0.003) {
            let sl = textureSampleLevel(vsun, samp, uvw, lod).rgb;
            let nm = textureSampleLevel(vnrm, samp, uvw, lod).xyz;
            let ln = length(nm);
            var facing = 1.0;
            if (ln > 0.05) {
                facing = smoothstep(-0.15, 0.25, dot(-d, nm / ln));
            }
            // Opacity is per voxel of its level; a step of 0.7 voxel crosses 0.7 of it.
            let a_step = 1.0 - pow(1.0 - min(am.a, 0.999), 0.7);
            let w = (1.0 - a) * a_step;
            l += w * (am.rgb * pl.amb_k + sl * (facing * pl.sun_k));
            a += w;
        }
        t += step;
    }
    return vec4<f32>(l, a);
}

// How far the start is pushed off the surface along its normal (m): 1.2 voxels, past the
// trilinear footprint of the surface's own voxel (a building's window sits in its wall's voxels;
// starting inside them, every pane mirrored its own wall).
const REFLECT_VOLUME_LIFT: f32 = 0.6;

// The roughness share that takes the probe volume rather than the sharp sky: a glossy lobe keeps
// the prefiltered environment for what leaves the grid, a rough one the probes' irradiance about
// its direction (E(d)/pi, the cosine-filtered stand-in for the radiance along d; GI-SOL-C1a uses
// the same reading for SSGI misses), which knows the street's walls and the barn's roof.
fn reflect_volume_probe_share(roughness: f32) -> f32 {
    return smoothstep(0.25, 0.7, roughness);
}

// The level the march starts at for a lobe of this roughness (0 sharp .. 1 for a matt lobe).
fn reflect_volume_start_lod(roughness: f32) -> f32 {
    return clamp((roughness - 0.3) * 2.5, 0.0, 1.0);
}

// Two halves into one u32 (x low, y high), the bit layout pack2x16float writes. Written out by
// hand because naga 30 only accepts pack2x16float/unpack2x16float with the SHADER_FLOAT16_IN_FLOAT32
// capability, which this renderer does not request (not every Vulkan driver on our target
// GPUs offers it). The values are radiance, opacity and view z: finite, clamped to the half range
// (65504), and below the smallest normal half (6.1e-5) they become 0 -- no denormals, no inf/NaN.
fn reflect_volume_half_bits(x: f32) -> u32 {
    let sign = (bitcast<u32>(x) >> 16u) & 0x8000u;
    let a = min(abs(x), 65504.0);
    if (!(a >= 6.103515625e-5)) {
        return sign;
    }
    let b = bitcast<u32>(a);
    // round to nearest, ties to even, on the 13 mantissa bits dropped
    let r = b + 0x0fffu + ((b >> 13u) & 1u);
    return sign | (((r >> 13u) - (112u << 10u)) & 0x7fffu);
}

fn reflect_volume_half_value(h: u32) -> f32 {
    let sign = (h & 0x8000u) << 16u;
    let em = h & 0x7fffu;
    if (em == 0u) {
        return bitcast<f32>(sign);
    }
    return bitcast<f32>(sign | ((em << 13u) + (112u << 23u)));
}

fn reflect_volume_pack_halves(v: vec2<f32>) -> u32 {
    return reflect_volume_half_bits(v.x) | (reflect_volume_half_bits(v.y) << 16u);
}

fn reflect_volume_unpack_halves(u: u32) -> vec2<f32> {
    return vec2<f32>(reflect_volume_half_value(u & 0xffffu), reflect_volume_half_value(u >> 16u));
}
