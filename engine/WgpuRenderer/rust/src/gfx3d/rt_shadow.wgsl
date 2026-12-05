// HW-RT phase 1 consumer (gfx3d/rt_shadow.rs): ray-traced sun shadows for near surfaces.
//
// One inline ray query per pixel toward the sun against the frame's TLAS (gfx3d/rt_scene.rs: the
// retained static objects' LOD 0 near the camera, in this camera's VIEW space -- the space the
// linear-Z chain reconstructs, so the ray needs no matrix). The answer TIGHTENS the existing
// screen-space sun-visibility mask (sss_bend.wgsl) in place: r (grass, terrain) and g (every other
// surface) become min(screen-space, ray-traced), b keeps the receiver depth the consumers check.
// The consumers (frame.wgsl sss_bend_occ / sss_all_occ) are untouched and combine it with the
// cascade shadow by max() as before, so RT can add the occlusion the cascade and the screen march
// miss (thin parts, contact, off-screen occluders, peter-panning) and can never lighten anything.
//
// SmartImposter PR 12 traces with rgen/rchit pipelines; wgpu has no hit shaders, so the same
// question ("is anything between this point and the sun") is a ray query with
// TERMINATE_ON_FIRST_HIT here -- the any-hit shadow ray without an any-hit shader.
//
// Softness: the ray is jittered inside the sun's disc (cone half-angle `tune.z`), with a per-pixel,
// per-frame noise; the temporal upscaler/AA integrates it into a penumbra that widens with the
// distance to the occluder, as a real sun's does. 0 = hard.
enable wgpu_ray_query;
enable wgpu_binding_array;

struct RtShadowParams {
    proj: vec4<f32>,    // x = proj[0][0], y = proj[1][1], z = near, w = the mask's max view z (m)
    screen: vec4<f32>,  // xy = size, zw = 1/size
    light: vec4<f32>,   // xyz = toward the sun, VIEW space (unit), w = sun height (world y)
    tune: vec4<f32>,    // x = fade-out view z (m), y = ray length (m), z = tan(cone half-angle), w = frame
    tune2: vec4<f32>,   // x = bias (m), y = bias per metre of depth, z = terrain t_min (m), w = 1: terrain hits count
    split: vec4<u32>,   // x = first word of pool_v1 (pool_v0 holds the words below), y = same for pool_i1, z = bits of tan(terrain cone / 2)
    auth: vec4<f32>,    // x = authority range (m, 0 = additive only), y = alpha-test range (m), z = max transparent candidates
};

@group(0) @binding(0) var depth_mips: texture_2d<f32>;
@group(0) @binding(1) var normal_tex: texture_2d<f32>;
@group(0) @binding(2) var prev_mask: texture_2d<f32>;
@group(0) @binding(3) var out_mask: texture_storage_2d<rgba8unorm, write>;
@group(0) @binding(4) var tlas: acceleration_structure;
@group(0) @binding(5) var<uniform> params: RtShadowParams;
// HW-RT 1.5: the per-geometry material table (rt_scene.rs RtGeom: first index, base vertex,
// slot | sampler << 16 | cutout << 24, alpha_ref bits), the geometry pool (vertices as words,
// indices) and the bindless object textures -- what an any-hit shader would read, for the
// alpha test of non-opaque (cutout) candidates.
@group(0) @binding(6) var<storage, read> geoms: array<vec4<u32>>;
// The geometry pool can outgrow one storage binding (2 GiB on the 3070): each buffer is bound as two
// windows, the second starting at word `split`.
@group(0) @binding(7) var<storage, read> pool_v0: array<f32>;
@group(0) @binding(8) var<storage, read> pool_i0: array<u32>;
@group(0) @binding(9) var<storage, read> pool_v1: array<f32>;
@group(0) @binding(10) var<storage, read> pool_i1: array<u32>;
@group(1) @binding(0) var textures: binding_array<texture_2d<f32>>;
@group(1) @binding(1) var samplers: binding_array<sampler, 8>;

// WgrMeshVertex: pos 3, norm 3, uv 2, conform 1, tangent 3, binormal 3, uv1 2 words.
const VERT_WORDS: u32 = 17u;
const UV_WORD: u32 = 6u;

const SKY_Z: f32 = 1.0e7;
const MASK_OBJECTS: u32 = 1u;
const MASK_TERRAIN: u32 = 2u;
const MASK_DYNAMIC: u32 = 4u;

fn view_pos(px: vec2<f32>, z: f32) -> vec3<f32> {
    let uv = (px + vec2<f32>(0.5)) * params.screen.zw;
    let ndc = vec2<f32>(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0);
    return vec3<f32>(ndc.x / params.proj.x, ndc.y / params.proj.y, 1.0) * z;
}

// gbuffer.wgsl oct_unmark + oct_decode, as sss_bend.wgsl inlines them (this module is not composed).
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
fn cs_rt_shadow(@builtin(global_invocation_id) gid: vec3<u32>) {
    let dims = vec2<i32>(textureDimensions(out_mask));
    let px = vec2<i32>(gid.xy);
    if (px.x >= dims.x || px.y >= dims.y) {
        return;
    }
    let prev = textureLoad(prev_mask, px, 0);
    let z = textureLoad(depth_mips, px, 0).r;
    let fade_z = params.tune.x;
    // Nothing to trace (sky, past the fade, sun down): the mask exactly as the screen pass wrote it.
    if (params.light.w < 0.02 || z >= SKY_Z * 0.5 || z > fade_z || z > params.proj.w) {
        textureStore(out_mask, px, prev);
        return;
    }
    let pxf = vec2<f32>(px);
    let p = view_pos(pxf, z);
    let l = params.light.xyz;
    // Start the ray a little toward the camera (in front of the surface the pixel sees, whatever
    // its normal -- the terrain's prepass normal is not trusted here) and a little toward the sun.
    let bias = params.tune2.x + params.tune2.y * z;
    let n = oct_normal(textureLoad(normal_tex, px, 0).xy);
    let ndl = dot(n, l);
    let to_cam = -normalize(p);
    let origin = p + to_cam * bias + l * (bias * 0.5) + n * (bias * 0.5 * step(0.0, ndl));
    // Jitter inside the sun's disc.
    var dir = l;
    let cone = params.tune.z;
    if (cone > 0.0) {
        let f = params.tune.w;
        let u1 = fract(ign(pxf + vec2<f32>(f * 5.588238, f * 2.3743)) + f * 0.618034);
        let u2 = fract(ign(pxf.yx + vec2<f32>(f * 3.1, f * 7.7)) + f * 0.754878);
        let r = cone * sqrt(u1);
        let phi = 6.2831853 * u2;
        let up = select(vec3<f32>(0.0, 1.0, 0.0), vec3<f32>(1.0, 0.0, 0.0), abs(l.y) > 0.9);
        let t1 = normalize(cross(up, l));
        let t2 = cross(l, t1);
        dir = normalize(l + (t1 * cos(phi) + t2 * sin(phi)) * r);
    }
    let tmax = params.tune.y;

    // Opaque geometry commits by itself; a cutout (leaf) candidate is committed only where its
    // texture's alpha passes the section's alpha_ref -- the any-hit shader, inline.
    var rq: ray_query;
    // Past the alpha range a leaf card counts as solid (FORCE_OPAQUE: no candidate loop at all), and a
    // ray that has rejected auth.z transparent candidates counts as blocked -- the cost caps.
    let alpha_near = z <= params.auth.y;
    let rflags = select(RAY_FLAG_TERMINATE_ON_FIRST_HIT | RAY_FLAG_FORCE_OPAQUE, RAY_FLAG_TERMINATE_ON_FIRST_HIT, alpha_near);
    let max_cands = u32(params.auth.z);
    var cands = 0u;
    // Characters (MASK_DYNAMIC): traced only with auth.w = 1 (WGR_RT_CHAR_SHADOW=1). By default they are
    // DETECTORS: a ray that meets one hands the pixel back to the cascade (authority 0 below), so a
    // character's shadow is always the cascade's -- the owner judged the traced one worse (2026-11-29).
    let char_traced = params.auth.w >= 0.5;
    let obj_mask = select(MASK_OBJECTS, MASK_OBJECTS | MASK_DYNAMIC, char_traced);
    rayQueryInitialize(&rq, tlas, RayDesc(rflags, obj_mask, 0.0, tmax, origin, dir));
    while (rayQueryProceed(&rq)) {
        let c = rayQueryGetCandidateIntersection(&rq);
        if (c.kind != RAY_QUERY_INTERSECTION_TRIANGLE) {
            continue;
        }
        cands = cands + 1u;
        if (cands > max_cands) {
            rayQueryConfirmIntersection(&rq);
            continue;
        }
        let g = geoms[c.instance_custom_data + c.geometry_index];
        let tri = g.x + c.primitive_index * 3u;
        // Inline (no helper with loads inside the loop: naga's SPIR-V caching trap, REN-GI-003).
        // select() reads both windows; WGSL clamps the out-of-range one, so it is safe.
        let si = params.split.y;
        let sv = params.split.x;
        let i0 = select(pool_i1[tri - si], pool_i0[tri], tri < si);
        let i1 = select(pool_i1[tri + 1u - si], pool_i0[tri + 1u], tri + 1u < si);
        let i2 = select(pool_i1[tri + 2u - si], pool_i0[tri + 2u], tri + 2u < si);
        let v0 = (g.y + i0) * VERT_WORDS + UV_WORD;
        let v1 = (g.y + i1) * VERT_WORDS + UV_WORD;
        let v2 = (g.y + i2) * VERT_WORDS + UV_WORD;
        let b = c.barycentrics;
        let u0 = vec2<f32>(select(pool_v1[v0 - sv], pool_v0[v0], v0 < sv), select(pool_v1[v0 + 1u - sv], pool_v0[v0 + 1u], v0 + 1u < sv));
        let u1 = vec2<f32>(select(pool_v1[v1 - sv], pool_v0[v1], v1 < sv), select(pool_v1[v1 + 1u - sv], pool_v0[v1 + 1u], v1 + 1u < sv));
        let u2 = vec2<f32>(select(pool_v1[v2 - sv], pool_v0[v2], v2 < sv), select(pool_v1[v2 + 1u - sv], pool_v0[v2 + 1u], v2 + 1u < sv));
        let uv = u0 * (1.0 - b.x - b.y) + u1 * b.x + u2 * b.y;
        let slot = g.z & 0xFFFFu;
        let smp = (g.z >> 16u) & 7u;
        let a = textureSampleLevel(textures[slot], samplers[smp], uv, 1.0).a;
        let aref = max(bitcast<f32>(g.w), 0.5);
        if (a >= aref) {
            rayQueryConfirmIntersection(&rq);
        }
    }
    let hit_obj = rayQueryGetCommittedIntersection(&rq).kind != RAY_QUERY_INTERSECTION_NONE;
    var hit_char = false;
    if (!char_traced && params.auth.x > 0.0) {
        var rq3: ray_query;
        rayQueryInitialize(&rq3, tlas, RayDesc(RAY_FLAG_TERMINATE_ON_FIRST_HIT | RAY_FLAG_FORCE_OPAQUE, MASK_DYNAMIC, 0.0, tmax, origin, dir));
        rayQueryProceed(&rq3);
        hit_char = rayQueryGetCommittedIntersection(&rq3).kind != RAY_QUERY_INTERSECTION_NONE;
    }

    var hit_ter = false;
    if (!hit_obj && params.tune2.w > 0.5) {
        // The terrain ray: its own, wider cone (split.z), other noise than the object ray's.
        var tdir = l;
        let tcone = bitcast<f32>(params.split.z);
        if (tcone > 0.0) {
            let f = params.tune.w;
            let u1 = fract(ign(pxf + vec2<f32>(f * 3.7, f * 9.1)) + f * 0.381966);
            let u2 = fract(ign(pxf.yx + vec2<f32>(f * 6.3, f * 1.9)) + f * 0.569840);
            let r = tcone * sqrt(u1);
            let phi = 6.2831853 * u2;
            let up = select(vec3<f32>(0.0, 1.0, 0.0), vec3<f32>(1.0, 0.0, 0.0), abs(l.y) > 0.9);
            let t1 = normalize(cross(up, l));
            let t2 = cross(l, t1);
            tdir = normalize(l + (t1 * cos(phi) + t2 * sin(phi)) * r);
        }
        var rq2: ray_query;
        rayQueryInitialize(&rq2, tlas, RayDesc(RAY_FLAG_TERMINATE_ON_FIRST_HIT | RAY_FLAG_FORCE_OPAQUE, MASK_TERRAIN, params.tune2.z, tmax, origin, tdir));
        rayQueryProceed(&rq2);
        hit_ter = rayQueryGetCommittedIntersection(&rq2).kind != RAY_QUERY_INTERSECTION_NONE;
    }

    let fade = 1.0 - smoothstep(fade_z * 0.7, fade_z, z);
    let b = sqrt(clamp(z / params.proj.w, 0.0, 1.0));
    if (params.auth.x > 0.0) {
        // Authoritative: .g = min(screen contact, traced) at full strength inside the range (the
        // receivers blend it in by the authority), .a = authority + traced visibility nibbles.
        // A character between the point and the sun: no authority, the cascade (which draws the character's
        // shadow) decides this pixel.
        let w = select(1.0 - smoothstep(params.auth.x * 0.75, params.auth.x, z), 0.0, hit_char);
        let wq = u32(round(clamp(w, 0.0, 1.0) * 15.0));
        // The terrain receiver takes objects and soldiers only (its own relief is the long-range terrain shadow's job).
        let vq = select(15u, 0u, hit_obj);
        let a = f32(((15u - wq) << 4u) | vq) / 255.0;
        let vis_g = select(1.0, 0.0, hit_obj || hit_ter);
        textureStore(out_mask, px, vec4<f32>(prev.r, min(prev.g, vis_g), b, a));
        return;
    }
    let occ_r = select(0.0, 1.0, hit_obj) * fade;
    let occ_g = select(0.0, 1.0, hit_obj || hit_ter) * fade;
    textureStore(out_mask, px, vec4<f32>(min(prev.r, 1.0 - occ_r), min(prev.g, 1.0 - occ_g), b, prev.a));
}
