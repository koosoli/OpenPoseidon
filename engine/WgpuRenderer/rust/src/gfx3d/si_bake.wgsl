// FAR-FOREST-SI impostor bake (WGR_FAR_FOREST_SI=1; gfx3d/si_impostor.rs). SmartImposter's bake.rgen
// (MIT, SamG-Coder @34d4cb1) done with raster passes instead of rays, as the brief allows:
//
//   1. vs_frame / fs_frame: every frame (i, j) of the hemi-octahedral grid, the tree's finest resident
//      LOD drawn orthographically along -si_frame_dir((i, j), N), `ss` x `ss` samples per texel, into a
//      scratch atlas: linear albedo + coverage, model-space normal (turned to face the frame) + height.
//      The depth test keeps the first surface the frame sees -- what bake.rgen's primary ray hits.
//   2. vs_splat / fs_splat: the same LOD drawn along x, y and z with no depth test, every fragment
//      adding its share of leaf area to a voxel grid over the tree's box (one-sided area: each axis
//      sees A |n_axis|, so dividing by |n_x| + |n_y| + |n_z| sums to A). The grid stands in for the
//      tree's BLAS: bake.rgen's AO and visibility rays become Beer-Lambert marches through it,
//      transmittance exp(-0.5 x leaf area density x length) = the chance a ray gets through randomly
//      oriented leaves.
//   3. cs_resolve (si_resolve.wgsl): one invocation per atlas texel, bake.rgen's main() over the scratch samples:
//      sqrt(albedo), AO (aoRays cosine rays, aoRange), oct normal, mean height, coverage, and the
//      directional self-visibility a + b . L from visRays uniform-sphere rays.
//   4. cs_mip (si_mip.wgsl): mip.comp, the coverage-weighted 2 x 2 downsample.
// The frame maths is shaders/si_impostor.wgsl, the module the readers import.

// naga 30 / wgpu 30: binding_array needs its enable extension (before any #import or declaration).
enable wgpu_binding_array;
#import si_impostor::{si_frame_dir, si_frame_basis}
#import color::{srgb_to_linear}

override cutout_mip_alpha: f32 = 0.0;

// ---------------------------------------------------------------- raster passes
struct BakePass {
    cell_n: vec4<f32>,        // frame mode: x, y = grid cell, z = N; w = 0 frame, 1 + axis = splat along axis
    crop: vec4<f32>,          // frame mode: x0, y0, x1, y1 of the cropped frame in the square's [-1, 1]
    centre_radius: vec4<f32>, // bounding-sphere centre (model space), radius
    box_min: vec4<f32>,       // voxel grid min corner (model space), w = voxel edge (m)
    box_max: vec4<f32>,       // voxel grid max corner, w = leaf area (m^2) of one splat fragment
    dims: vec4<u32>,          // voxel grid dims xyz
};

// One drawn range's material (si_impostor.rs BakeSectionGpu).
struct BakeSection {
    texture_slot: u32,
    sampler_idx: u32,
    alpha_ref: f32,
    flags: u32,
    uv0: vec4<f32>,
    colour0: vec4<f32>,
};

@group(0) @binding(0) var<uniform> pass_: BakePass;
@group(0) @binding(1) var<storage, read> bake_sections: array<BakeSection>;
@group(0) @binding(2) var<storage, read_write> voxels: array<atomic<u32>>;
@group(1) @binding(0) var textures: binding_array<texture_2d<f32>>;
@group(2) @binding(0) var samplers: binding_array<sampler, 8>;

// gpu_driven.wgsl SECTION_GROVE_TWIG and grove_bv_decode: a Grove twig card may carry its baked crown
// visibility as a code in its uv; the vertex shaders strip it, so the bake must too or it samples
// the leaf atlas at the code.
const SECTION_GROVE_TWIG: u32 = 4096u;
fn bake_uv(uv: vec2<f32>, flags: u32) -> vec2<f32> {
    if (uv.x > 2.5 && (flags & SECTION_GROVE_TWIG) != 0u) {
        let c = floor((uv - vec2<f32>(0.5)) * 0.5);
        return uv - 2.0 * c - vec2<f32>(1.0);
    }
    return uv;
}

struct BakeVsOut {
    @builtin(position) clip: vec4<f32>,
    @location(0) uv: vec2<f32>,
    @location(1) normal: vec3<f32>,
    @location(2) q: vec3<f32>,     // model-space position
    @location(3) @interpolate(flat) section: u32,
};

@vertex
fn vs_bake(
    @builtin(instance_index) section: u32,
    @location(0) pos: vec3<f32>,
    @location(1) norm: vec3<f32>,
    @location(2) uv: vec2<f32>,
) -> BakeVsOut {
    var out: BakeVsOut;
    out.uv = bake_uv(uv, bake_sections[section].flags);
    // MeshBuild stores the normal already negated; the GPU-driven VS lights it as-is, so does the bake.
    out.normal = norm;
    out.q = pos;
    out.section = section;
    let mode = pass_.cell_n.w;
    if (mode < 0.5) {
        let r = pass_.centre_radius.w;
        let q = (pos - pass_.centre_radius.xyz) / r;
        let f = si_frame_dir(pass_.cell_n.xy, pass_.cell_n.z);
        let b = si_frame_basis(f);
        let x = dot(q, b.r);
        let y = dot(q, b.u);
        let lo = pass_.crop.xy;
        let span = pass_.crop.zw - pass_.crop.xy;
        // texel rows grow with the frame's up (si_impostor.wgsl), raster rows downwards: y flips
        out.clip = vec4<f32>((x - lo.x) / span.x * 2.0 - 1.0, 1.0 - (y - lo.y) / span.y * 2.0,
                             clamp(0.5 - 0.5 * dot(q, f), 0.0, 1.0), 1.0);
    } else {
        // splat along axis k: screen = the other two axes over the voxel box
        let k = u32(mode - 0.5);
        let lo = pass_.box_min.xyz;
        let ext = pass_.box_max.xyz - lo;
        let t = (pos - lo) / ext;
        var s = vec2<f32>(t.y, t.z);
        if (k == 1u) {
            s = vec2<f32>(t.x, t.z);
        } else if (k == 2u) {
            s = vec2<f32>(t.x, t.y);
        }
        out.clip = vec4<f32>(s.x * 2.0 - 1.0, 1.0 - s.y * 2.0, 0.5, 1.0);
    }
    return out;
}

// The leaf texture's coverage test (gbuffer.wgsl mip_alpha_boost inlined: the derivative is this
// fragment's own). Returns the linear albedo, or a negative alpha for a discarded texel.
fn bake_texel(in: BakeVsOut) -> vec4<f32> {
    let sm = bake_sections[in.section];
    let uv = in.uv * sm.uv0.xy + sm.uv0.zw;
    let c = textureSample(textures[sm.texture_slot], samplers[sm.sampler_idx], uv);
    let dims = vec2<f32>(textureDimensions(textures[sm.texture_slot]));
    let dx = dpdx(uv) * dims;
    let dy = dpdy(uv) * dims;
    if (sm.alpha_ref > 0.0) {
        var a = c.a;
        if (cutout_mip_alpha > 0.0) {
            let lod = 0.5 * log2(max(max(dot(dx, dx), dot(dy, dy)), 1e-8));
            a = clamp(a * (1.0 + max(lod, 0.0) * cutout_mip_alpha), 0.0, 1.0);
        }
        if (a < sm.alpha_ref) {
            return vec4<f32>(0.0, 0.0, 0.0, -1.0);
        }
    }
    // the albedo SmartImposter traces: the texture's colour in linear light, worn in Color_N (RFG-072)
    return vec4<f32>(srgb_to_linear(c.rgb) * sm.colour0.rgb, 1.0);
}

struct FrameOut {
    @location(0) albedo: vec4<f32>,
    @location(1) normal: vec4<f32>,
};

@fragment
fn fs_frame(in: BakeVsOut) -> FrameOut {
    let t = bake_texel(in);
    if (t.a < 0.0) {
        discard;
    }
    let f = si_frame_dir(pass_.cell_n.xy, pass_.cell_n.z);
    var n = normalize(in.normal);
    // bake.rgen: n = dot(pl.n, f) < 0.0 ? -pl.n : pl.n
    if (dot(n, f) < 0.0) {
        n = -n;
    }
    let h = dot((in.q - pass_.centre_radius.xyz) / pass_.centre_radius.w, f);
    var out: FrameOut;
    out.albedo = vec4<f32>(t.rgb, 1.0);
    out.normal = vec4<f32>(n, h);
    return out;
}

fn voxel_index(p: vec3<f32>) -> u32 {
    let d = vec3<i32>(pass_.dims.xyz);
    let v = clamp(vec3<i32>(floor((p - pass_.box_min.xyz) / pass_.box_min.w)), vec3<i32>(0), d - vec3<i32>(1));
    return u32(v.x + d.x * (v.y + d.y * v.z));
}

@fragment
fn fs_splat(in: BakeVsOut) {
    let t = bake_texel(in);
    if (t.a < 0.0) {
        discard;
    }
    let n = abs(normalize(in.normal));
    let a = pass_.box_max.w / max(n.x + n.y + n.z, 1.0);
    // units of 1 cm^2
    atomicAdd(&voxels[voxel_index(in.q)], u32(round(a * 1.0e4)));
}
