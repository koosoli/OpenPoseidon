// FAR-FOREST-SI impostor bake, step 3 (see si_bake.wgsl): bake.rgen's per-texel resolve over the scratch
// samples of the frame pass and the voxelised leaf area of the splat pass.

// HW-RT (WGR_SI_RT=1, si_impostor.rs): the SI_RT variant traces bake.rgen's AO / visibility rays against
// the plant's own BLAS (alpha-tested leaves through the candidate loop) instead of marching the voxel
// grid. Its `enable` directives are prepended by si_impostor.rs (si_resolve_rt_source): a directive
// inside #ifdef is not seen as leading the module.
#import si_impostor::{si_frame_dir, si_frame_basis, si_oct_encode, si_pcg, si_hash2}

// ---------------------------------------------------------------- resolve (compute)
struct ResolveParams {
    centre_radius: vec4<f32>,
    grid_ss: vec4<u32>,       // N, ss, square, mips
    res_crop: vec4<u32>,      // res across, up; crop across, up
    rays: vec4<f32>,          // aoRays, aoRange (m), visRays, 0
    box_min: vec4<f32>,       // w = voxel edge
    box_max: vec4<f32>,
    dims: vec4<u32>,
};

@group(0) @binding(0) var<uniform> rp: ResolveParams;
@group(0) @binding(1) var scratch_albedo: texture_2d<f32>;
@group(0) @binding(2) var scratch_normal: texture_2d<f32>;
@group(0) @binding(3) var<storage, read> voxel_area: array<u32>;
@group(0) @binding(4) var out_albedo: texture_storage_2d<rgba8unorm, write>;
@group(0) @binding(5) var out_nd: texture_storage_2d<rgba16float, write>;
@group(0) @binding(6) var out_vis: texture_storage_2d<rgba8unorm, write>;
#ifdef SI_RT
@group(0) @binding(7) var si_tlas: acceleration_structure;
@group(0) @binding(8) var<storage, read> si_geoms: array<vec4<u32>>;
@group(0) @binding(9) var<storage, read> si_pool_v0: array<f32>;
@group(0) @binding(10) var<storage, read> si_pool_i0: array<u32>;
@group(0) @binding(11) var<storage, read> si_pool_v1: array<f32>;
@group(0) @binding(12) var<storage, read> si_pool_i1: array<u32>;
@group(1) @binding(0) var si_textures: binding_array<texture_2d<f32>>;
@group(1) @binding(1) var si_samplers: binding_array<sampler, 8>;
#endif

struct Rng {
    s: u32,
};
fn rnd(g: ptr<function, Rng>) -> f32 {
    (*g).s = si_pcg((*g).s);
    return f32((*g).s) * (1.0 / 4294967296.0);
}
fn cosine_sample(n: vec3<f32>, g: ptr<function, Rng>) -> vec3<f32> {
    let u1 = rnd(g);
    let u2 = rnd(g);
    let r = sqrt(u1);
    let phi = 6.2831853 * u2;
    let t = normalize(select(cross(n, vec3<f32>(1.0, 0.0, 0.0)), cross(n, vec3<f32>(0.0, 1.0, 0.0)), abs(n.y) < 0.99));
    let b = cross(n, t);
    return normalize(t * (r * cos(phi)) + b * (r * sin(phi)) + n * sqrt(max(0.0, 1.0 - u1)));
}
fn uniform_sphere(g: ptr<function, Rng>) -> vec3<f32> {
    let z = 1.0 - 2.0 * rnd(g);
    let r = sqrt(max(0.0, 1.0 - z * z));
    let phi = 6.2831853 * rnd(g);
    return vec3<f32>(r * cos(phi), z, r * sin(phi));
}

// Leaf area density (m^2 / m^3) of the voxel holding p, 0 outside the grid.
fn density(p: vec3<f32>) -> f32 {
    let e = rp.box_min.w;
    let d = vec3<i32>(rp.dims.xyz);
    let v = vec3<i32>(floor((p - rp.box_min.xyz) / e));
    if (any(v < vec3<i32>(0)) || any(v >= d)) {
        return 0.0;
    }
    return f32(voxel_area[u32(v.x + d.x * (v.y + d.y * v.z))]) * 1.0e-4 / (e * e * e);
}

#ifdef SI_RT
// Visibility of the segment p + dir * [e (1 + jitter), len]: 0 when an opaque triangle or a leaf texel
// at or above its section's alpha_ref is on it (rt_shadow.wgsl's any-hit, inline), else 1. The split
// words of the pool windows ride in dims.w / box_max.w (bits); at most 16 transparent candidates.
fn transmittance(p: vec3<f32>, dir: vec3<f32>, len: f32, jitter: f32) -> f32 {
    let sv = rp.dims.w;
    let si = bitcast<u32>(rp.box_max.w);
    var rq: ray_query;
    rayQueryInitialize(&rq, si_tlas, RayDesc(RAY_FLAG_TERMINATE_ON_FIRST_HIT, 0xFFu, rp.box_min.w * (1.0 + jitter), len, p, dir));
    var cands = 0u;
    while (rayQueryProceed(&rq)) {
        let c = rayQueryGetCandidateIntersection(&rq);
        if (c.kind != RAY_QUERY_INTERSECTION_TRIANGLE) {
            continue;
        }
        cands = cands + 1u;
        if (cands > 16u) {
            rayQueryConfirmIntersection(&rq);
            continue;
        }
        let g = si_geoms[c.instance_custom_data + c.geometry_index];
        let tri = g.x + c.primitive_index * 3u;
        let i0 = select(si_pool_i1[tri - si], si_pool_i0[tri], tri < si);
        let i1 = select(si_pool_i1[tri + 1u - si], si_pool_i0[tri + 1u], tri + 1u < si);
        let i2 = select(si_pool_i1[tri + 2u - si], si_pool_i0[tri + 2u], tri + 2u < si);
        let w0 = (g.y + i0) * 17u + 6u;
        let w1 = (g.y + i1) * 17u + 6u;
        let w2 = (g.y + i2) * 17u + 6u;
        let b = c.barycentrics;
        let u0 = vec2<f32>(select(si_pool_v1[w0 - sv], si_pool_v0[w0], w0 < sv), select(si_pool_v1[w0 + 1u - sv], si_pool_v0[w0 + 1u], w0 + 1u < sv));
        let u1 = vec2<f32>(select(si_pool_v1[w1 - sv], si_pool_v0[w1], w1 < sv), select(si_pool_v1[w1 + 1u - sv], si_pool_v0[w1 + 1u], w1 + 1u < sv));
        let u2 = vec2<f32>(select(si_pool_v1[w2 - sv], si_pool_v0[w2], w2 < sv), select(si_pool_v1[w2 + 1u - sv], si_pool_v0[w2 + 1u], w2 + 1u < sv));
        let uv = u0 * (1.0 - b.x - b.y) + u1 * b.x + u2 * b.y;
        let a = textureSampleLevel(si_textures[g.z & 0xFFFFu], si_samplers[(g.z >> 16u) & 7u], uv, 0.0).a;
        if (a >= max(bitcast<f32>(g.w), 0.5)) {
            rayQueryConfirmIntersection(&rq);
        }
    }
    return select(1.0, 0.0, rayQueryGetCommittedIntersection(&rq).kind != RAY_QUERY_INTERSECTION_NONE);
}
#else
// Transmittance of the segment p + dir * [e, len] (the first voxel edge is the surface's own leaf).
fn transmittance(p: vec3<f32>, dir: vec3<f32>, len: f32, jitter: f32) -> f32 {
    let e = rp.box_min.w;
    var tau = 0.0;
    var t = e * (1.0 + jitter);
    loop {
        if (t >= len) {
            break;
        }
        let q = p + dir * t;
        if (any(q < rp.box_min.xyz) || any(q > rp.box_max.xyz)) {
            break;
        }
        tau += 0.5 * density(q) * e;
        if (tau > 12.0) {
            break;
        }
        t += e;
    }
    return exp(-tau);
}
#endif

@compute @workgroup_size(8, 8)
fn cs_resolve(@builtin(global_invocation_id) gid: vec3<u32>) {
    let n_frames = rp.grid_ss.x;
    let ss = rp.grid_ss.y;
    let square = f32(rp.grid_ss.z);
    let res = rp.res_crop.xy;
    let size = res * n_frames;
    if (gid.x >= size.x || gid.y >= size.y) {
        return;
    }
    let texel = vec2<i32>(gid.xy);
    let cell_u = gid.xy / res;
    let px = gid.xy % res + rp.res_crop.zw; // the texel in the uncropped square frame
    let cell = vec2<f32>(cell_u);
    let c = rp.centre_radius.xyz;
    let big_r = rp.centre_radius.w;
    let f = si_frame_dir(cell, f32(n_frames));
    let fb = si_frame_basis(f);
    var hits = 0u;
    var alb = vec3<f32>(0.0);
    var nsum = vec3<f32>(0.0);
    var hsum = 0.0;
    var psum = vec3<f32>(0.0);
    for (var sy = 0u; sy < ss; sy++) {
        for (var sx = 0u; sx < ss; sx++) {
            let st = vec2<i32>(gid.xy * ss + vec2<u32>(sx, sy));
            let a = textureLoad(scratch_albedo, st, 0);
            if (a.a < 0.5) {
                continue;
            }
            let nh = textureLoad(scratch_normal, st, 0);
            hits++;
            alb += a.rgb;
            nsum += nh.xyz;
            hsum += nh.w;
            let uv = (vec2<f32>(px) + (vec2<f32>(f32(sx), f32(sy)) + vec2<f32>(0.5)) / f32(ss)) / square;
            psum += c + fb.r * ((uv.x - 0.5) * 2.0 * big_r) + fb.u * ((uv.y - 0.5) * 2.0 * big_r) + f * (nh.w * big_r);
        }
    }
    if (hits == 0u) {
        textureStore(out_albedo, texel, vec4<f32>(0.0, 0.0, 0.0, 1.0));
        textureStore(out_nd, texel, vec4<f32>(0.0, 0.0, -1.0, 0.0));
        textureStore(out_vis, texel, vec4<f32>(1.0, 0.5, 0.5, 0.5));
        return;
    }
    let inv = 1.0 / f32(hits);
    let p = psum * inv;
    let nlen = length(nsum);
    let n = select(f, nsum / nlen, nlen > 1e-6);
    let e = rp.box_min.w;
    var g: Rng;
    g.s = si_hash2(px + cell_u * u32(square));
    // Ambient occlusion: aoRays cosine rays over aoRange (bake.rgen; material AO = 1).
    let ao_rays = u32(rp.rays.x);
    var occ = 0.0;
    for (var k = 0u; k < ao_rays; k++) {
        let d2 = cosine_sample(n, &g);
        occ += 1.0 - transmittance(p + n * (0.5 * e), d2, rp.rays.y, rnd(&g));
    }
    let ao = 1.0 - occ / f32(max(ao_rays, 1u));
    // Self-visibility in every direction through the whole tree (the sun moves, trees are rotated):
    // the linear fit V(L) = a + b . L.
    let vis_rays = u32(rp.rays.z);
    var va = 0.0;
    var vb = vec3<f32>(0.0);
    for (var k = 0u; k < vis_rays; k++) {
        let dir = uniform_sphere(&g);
        let side = select(-1.0, 1.0, dot(n, dir) >= 0.0);
        let v = transmittance(p + n * (side * 0.5 * e), dir, 2.2 * big_r, rnd(&g));
        va += v;
        vb += v * dir;
    }
    let inv_v = 1.0 / f32(max(vis_rays, 1u));
    textureStore(out_albedo, texel, vec4<f32>(sqrt(alb * inv), ao));
    textureStore(out_nd, texel, vec4<f32>(si_oct_encode(n), hsum * inv, f32(hits) / f32(ss * ss)));
    // x = a, y = |mean n| (normal spread), z = b.y, w = b.z (bake.rgen: vbSum * inv / 3 + 0.5 with vbSum
    // summing vis * dir * 3 / visRays per hit)
    let b = clamp(vb * inv_v + vec3<f32>(0.5), vec3<f32>(0.0), vec3<f32>(1.0));
    textureStore(out_vis, texel, vec4<f32>(va * inv_v, clamp(nlen * inv, 0.0, 1.0), b.y, b.z));
}

