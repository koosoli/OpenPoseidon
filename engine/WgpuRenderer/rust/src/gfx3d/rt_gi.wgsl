// HW-RT phase 2: ray-traced diffuse GI (gfx3d/rt_gi.rs, WGR_RT_GI=1 on an RT adapter).
//
// SmartImposter's path-traced light (main.rgen: "one cosine-weighted direction per pixel and frame,
// TAA / DLSS average them") with ray queries in compute instead of an rgen/rchit pipeline. It replaces
// the screen-space GI TRACE (ssgi.wgsl cs_ssgi_trace) and writes the very same texel: rgb = irradiance
// / pi at the pixel's surface (frame::gi_irradiance's unit), a = the pixel's linear view z. SSGI's
// temporal + depth-aware spatial resolve denoises it and shade() consumes it unchanged, so with
// WGR_RT_GI unset nothing here is compiled or bound and the frame is the SSGI one bit for bit.
//
// Per half-resolution texel, 1 spp:
//   bounce 1: one cosine ray against the frame's TLAS (objects with alpha-tested leaves, terrain patch,
//             skinned soldiers), closest hit;
//   at the hit: if the hit point is on screen now (depth agrees), last frame's lit image there (all
//             lights, emissive, exact shading -- the screen-space radiance cache); otherwise the hit is
//             shaded here: albedo from the material table + bindless texture, the sun through ONE
//             shadow ray, and
//   bounce 2: the probe volume's irradiance at the hit (gi_irradiance, lit by the voxel scene) -- the
//             multi-bounce tail, as SmartImposter folds its ambient into the hit;
//   a miss:   the sky in that direction (upward) or the probe/sky fallback the SSGI miss takes.
//
// The TLAS lives in VIEW space (rt_scene.rs), the space the linear-Z chain reconstructs, so rays need
// no matrix; only the probe/sky lookups go to camera-relative world through inv_view.
enable wgpu_ray_query;
enable wgpu_binding_array;
#import frame::{frame, gi_irradiance, sky_irradiance}
#import gbuffer::{oct_decode, oct_unmark}

struct RtGiParams {
    proj: mat4x4<f32>,
    reproj: mat4x4<f32>,
    inv_view: mat4x4<f32>,
    misc: vec4<f32>,   // x = on, y/z = full-resolution size, w = ray length (m)
    tune: vec4<f32>,   // x = rays, y = farthest view z traced, z = frame index (0..63), w = alpha-test range (m)
    sun: vec4<f32>,    // xyz = toward the sun, VIEW space, w = its world height (y)
    up: vec4<f32>,     // xyz = world up in VIEW space, w = prev_color valid
    split: vec4<u32>,  // x = first word of rt_pool_v1, y = same for rt_pool_i1, z = max transparent candidates
    alb: vec4<f32>,    // rgb = terrain albedo where the hit is off screen, w = prev_color mip
};

@group(1) @binding(0) var rt_depth: texture_2d<f32>;
@group(1) @binding(1) var rt_normal: texture_2d<f32>;
@group(1) @binding(2) var rt_prev_color: texture_2d<f32>;
@group(1) @binding(3) var rt_lin_samp: sampler;
@group(1) @binding(4) var<uniform> G: RtGiParams;
@group(1) @binding(5) var rt_out: texture_storage_2d<rgba16float, write>;
@group(1) @binding(6) var rt_tlas: acceleration_structure;
@group(1) @binding(7) var<storage, read> rt_geoms: array<vec4<u32>>;
@group(1) @binding(8) var<storage, read> rt_pool_v0: array<f32>;
@group(1) @binding(9) var<storage, read> rt_pool_i0: array<u32>;
@group(1) @binding(10) var<storage, read> rt_pool_v1: array<f32>;
@group(1) @binding(11) var<storage, read> rt_pool_i1: array<u32>;
@group(2) @binding(0) var rt_textures: binding_array<texture_2d<f32>>;
@group(2) @binding(1) var rt_samplers: binding_array<sampler, 8>;

const PI: f32 = 3.14159265359;
const SKY_Z: f32 = 1.0e7;
// WgrMeshVertex: pos 3, norm 3, uv 2, conform 1, tangent 3, binormal 3, uv1 2 words.
const VERT_WORDS: u32 = 17u;
const UV_WORD: u32 = 6u;
const NORMAL_WORD: u32 = 3u;
const MASK_ALL: u32 = 7u;
// rt_scene.rs: the terrain patch's and the skinned meshes' instance custom data (no material rows).
const CUSTOM_TERRAIN: u32 = 0xFFFFFFu;
const CUSTOM_SKINNED: u32 = 0xFFFFFEu;

fn ign(p: vec2<f32>, f: f32) -> f32 {
    let q = p + vec2<f32>(5.588238, 5.588238) * f;
    return fract(52.9829189 * fract(dot(q, vec2<f32>(0.06711056, 0.00583715))));
}

fn pool_index(i: u32) -> u32 {
    return select(rt_pool_i1[i - G.split.y], rt_pool_i0[i], i < G.split.y);
}

fn pool_word(w: u32) -> f32 {
    return select(rt_pool_v1[w - G.split.x], rt_pool_v0[w], w < G.split.x);
}

// Is anything between `o` and the sun? Opaque test only (leaf cards count solid): the hit's own
// shading is a second-order term and one candidate loop per pixel is the budget.
fn sun_visible(o: vec3<f32>) -> f32 {
    var rq: ray_query;
    rayQueryInitialize(&rq, rt_tlas, RayDesc(RAY_FLAG_TERMINATE_ON_FIRST_HIT | RAY_FLAG_FORCE_OPAQUE, MASK_ALL, 0.0, 200.0, o, G.sun.xyz));
    rayQueryProceed(&rq);
    return select(1.0, 0.0, rayQueryGetCommittedIntersection(&rq).kind != RAY_QUERY_INTERSECTION_NONE);
}

@compute @workgroup_size(8, 8)
fn cs_rt_gi_trace(@builtin(global_invocation_id) gid: vec3<u32>) {
    let od = vec2<i32>(textureDimensions(rt_out));
    let t = vec2<i32>(gid.xy);
    if (t.x >= od.x || t.y >= od.y) {
        return;
    }
    let dd = vec2<i32>(textureDimensions(rt_depth, 0));
    // The 2x2 block walk of the SSGI trace: the resolve's history gathers the four.
    let fi = u32(G.tune.z + 0.5);
    let jit = vec2<i32>(i32(fi & 1u), i32((fi >> 1u) & 1u));
    let px = min(t * 2 + jit, dd - vec2<i32>(1));
    let z = textureLoad(rt_depth, px, 0).r;
    if (G.misc.x < 0.5 || z >= min(G.tune.y, SKY_Z) || z <= 0.0) {
        textureStore(rt_out, t, vec4<f32>(0.0));
        return;
    }
    let uv = (vec2<f32>(px) + vec2<f32>(0.5)) / vec2<f32>(dd);
    let ndc = vec2<f32>(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0);
    let pos = vec3<f32>(ndc.x / G.proj[0][0], ndc.y / G.proj[1][1], 1.0) * z;
    let v = normalize(pos);
    var n = oct_decode(oct_unmark(textureLoad(rt_normal, px, 0).xy));
    if (dot(n, v) > 0.0) {
        n = -n;
    }
    let n_w = normalize((G.inv_view * vec4<f32>(n, 0.0)).xyz);
    let p_w = (G.inv_view * vec4<f32>(pos, 1.0)).xyz + frame.cam_pos.xyz;
    // The SSGI miss: the probe volume at this pixel, else the sky as shade() would take it.
    let g0 = gi_irradiance(p_w, n_w);
    var fallback = mix(sky_irradiance(n_w), g0.rgb, g0.a);
    var cave = 1.0;
    if (frame.cave.w > 0.0) {
        cave = 0.03 / mix(0.03, 1.0, clamp(frame.cave.w, 0.0, 1.0));
        fallback = fallback * cave;
    }
    // Shaded radiance already carries the sky-ambient knob shade() applies to this result again.
    let inv_amb = 1.0 / max(frame.sun_ambient.w, 1e-3);
    let up = select(vec3<f32>(0.0, 1.0, 0.0), vec3<f32>(1.0, 0.0, 0.0), abs(n.y) > 0.9);
    let tx = normalize(cross(up, n));
    let ty = cross(n, tx);
    let rays = max(u32(G.tune.x + 0.5), 1u);
    let noise_a = ign(vec2<f32>(px), f32(fi));
    let noise_b = ign(vec2<f32>(f32(px.y), f32(px.x)) + vec2<f32>(17.0, 31.0), f32(fi) * 1.7);
    let origin = pos + n * (0.03 + 0.002 * z);
    let alpha_near = z <= G.tune.w;
    let rflags = select(RAY_FLAG_FORCE_OPAQUE, RAY_FLAG_NONE, alpha_near);
    let sun_up = G.sun.w > 0.02;
    var sum = vec3<f32>(0.0);
    for (var i = 0u; i < rays; i++) {
        // Cosine-weighted: the mean of the radiances IS irradiance / pi.
        let r1 = fract(noise_a + f32(i) * 0.618034);
        let r2 = fract(noise_b + f32(i) * 0.7548777);
        let phi = 2.0 * PI * r1;
        let sr = sqrt(r2);
        let d = normalize(tx * (cos(phi) * sr) + ty * (sin(phi) * sr) + n * sqrt(max(1.0 - r2, 0.0)));

        var rq: ray_query;
        rayQueryInitialize(&rq, rt_tlas, RayDesc(rflags, MASK_ALL, 0.0, G.misc.w, origin, d));
        var cands = 0u;
        while (rayQueryProceed(&rq)) {
            let c = rayQueryGetCandidateIntersection(&rq);
            if (c.kind != RAY_QUERY_INTERSECTION_TRIANGLE) {
                continue;
            }
            cands = cands + 1u;
            if (cands > G.split.z) {
                rayQueryConfirmIntersection(&rq);
                continue;
            }
            // The alpha test of a cutout candidate (rt_shadow.wgsl's any-hit, inline; no helper with
            // loads inside the loop -- naga's SPIR-V caching trap).
            let g = rt_geoms[c.instance_custom_data + c.geometry_index];
            let tri = g.x + c.primitive_index * 3u;
            let si = G.split.y;
            let sv = G.split.x;
            let i0 = select(rt_pool_i1[tri - si], rt_pool_i0[tri], tri < si);
            let i1 = select(rt_pool_i1[tri + 1u - si], rt_pool_i0[tri + 1u], tri + 1u < si);
            let i2 = select(rt_pool_i1[tri + 2u - si], rt_pool_i0[tri + 2u], tri + 2u < si);
            let w0 = (g.y + i0) * VERT_WORDS + UV_WORD;
            let w1 = (g.y + i1) * VERT_WORDS + UV_WORD;
            let w2 = (g.y + i2) * VERT_WORDS + UV_WORD;
            let b = c.barycentrics;
            let u0 = vec2<f32>(select(rt_pool_v1[w0 - sv], rt_pool_v0[w0], w0 < sv), select(rt_pool_v1[w0 + 1u - sv], rt_pool_v0[w0 + 1u], w0 + 1u < sv));
            let u1 = vec2<f32>(select(rt_pool_v1[w1 - sv], rt_pool_v0[w1], w1 < sv), select(rt_pool_v1[w1 + 1u - sv], rt_pool_v0[w1 + 1u], w1 + 1u < sv));
            let u2 = vec2<f32>(select(rt_pool_v1[w2 - sv], rt_pool_v0[w2], w2 < sv), select(rt_pool_v1[w2 + 1u - sv], rt_pool_v0[w2 + 1u], w2 + 1u < sv));
            let tuv = u0 * (1.0 - b.x - b.y) + u1 * b.x + u2 * b.y;
            let a = textureSampleLevel(rt_textures[g.z & 0xFFFFu], rt_samplers[(g.z >> 16u) & 7u], tuv, 1.0).a;
            if (a >= max(bitcast<f32>(g.w), 0.5)) {
                rayQueryConfirmIntersection(&rq);
            }
        }
        let h = rayQueryGetCommittedIntersection(&rq);
        var l = fallback;
        if (h.kind == RAY_QUERY_INTERSECTION_NONE) {
            // Nothing within reach: upward, the sky there (the sky SH is the cosine-smoothed sky,
            // a radiance estimate with the sun's disc filtered out); downward, ground past the
            // patch -- the SSGI miss.
            let d_w = normalize((G.inv_view * vec4<f32>(d, 0.0)).xyz);
            if (d_w.y > 0.0) {
                l = mix(fallback, sky_irradiance(d_w) * cave, smoothstep(0.0, 0.25, d_w.y));
            }
        } else {
            let hp = origin + d * h.t;
            // On screen now and the surface the depth chain sees there? Then last frame's lit image.
            var cached = false;
            let hc = G.proj * vec4<f32>(hp, 1.0);
            if (G.up.w > 0.5 && hc.w > 0.05) {
                let huv = hc.xy / hc.w * vec2<f32>(0.5, -0.5) + vec2<f32>(0.5);
                if (all(huv > vec2<f32>(0.0)) && all(huv < vec2<f32>(1.0))) {
                    let hpx = min(vec2<i32>(huv * vec2<f32>(dd)), dd - vec2<i32>(1));
                    let hz = textureLoad(rt_depth, hpx, 0).r;
                    if (abs(hz - hp.z) < 0.04 * hp.z + 0.15) {
                        let pc = G.reproj * vec4<f32>(hp, 1.0);
                        if (pc.w > 0.05) {
                            let puv = pc.xy / pc.w * vec2<f32>(0.5, -0.5) + vec2<f32>(0.5);
                            if (all(puv > vec2<f32>(0.0)) && all(puv < vec2<f32>(1.0))) {
                                let c = textureSampleLevel(rt_prev_color, rt_lin_samp, puv, G.alb.w).rgb;
                                l = min(c, vec3<f32>(64.0)) * inv_amb;
                                cached = true;
                            }
                        }
                    }
                }
            }
            if (!cached) {
                // Shade the hit: albedo, normal, sun through one shadow ray, probe irradiance.
                var alb = G.alb.rgb;
                var nh = G.up.xyz;
                if (h.instance_custom_data == CUSTOM_SKINNED) {
                    alb = vec3<f32>(0.18, 0.18, 0.14);
                    nh = -d;
                } else if (h.instance_custom_data != CUSTOM_TERRAIN) {
                    let g = rt_geoms[h.instance_custom_data + h.geometry_index];
                    let tri = g.x + h.primitive_index * 3u;
                    let va = (g.y + pool_index(tri)) * VERT_WORDS;
                    let vb = (g.y + pool_index(tri + 1u)) * VERT_WORDS;
                    let vc = (g.y + pool_index(tri + 2u)) * VERT_WORDS;
                    let b = h.barycentrics;
                    let wa = 1.0 - b.x - b.y;
                    let tuv = vec2<f32>(pool_word(va + UV_WORD), pool_word(va + UV_WORD + 1u)) * wa
                        + vec2<f32>(pool_word(vb + UV_WORD), pool_word(vb + UV_WORD + 1u)) * b.x
                        + vec2<f32>(pool_word(vc + UV_WORD), pool_word(vc + UV_WORD + 1u)) * b.y;
                    let no = vec3<f32>(pool_word(va + NORMAL_WORD), pool_word(va + NORMAL_WORD + 1u), pool_word(va + NORMAL_WORD + 2u)) * wa
                        + vec3<f32>(pool_word(vb + NORMAL_WORD), pool_word(vb + NORMAL_WORD + 1u), pool_word(vb + NORMAL_WORD + 2u)) * b.x
                        + vec3<f32>(pool_word(vc + NORMAL_WORD), pool_word(vc + NORMAL_WORD + 1u), pool_word(vc + NORMAL_WORD + 2u)) * b.y;
                    let o2w = h.object_to_world;
                    let nv = o2w * vec4<f32>(no, 0.0);
                    nh = normalize(select(-d, nv, dot(nv, nv) > 1e-8));
                    alb = textureSampleLevel(rt_textures[g.z & 0xFFFFu], rt_samplers[(g.z >> 16u) & 7u], tuv, 3.0).rgb;
                }
                // Facing the ray (two-sided leaves, back faces of thin walls).
                if (dot(nh, d) > 0.0) {
                    nh = -nh;
                }
                let nh_w = normalize((G.inv_view * vec4<f32>(nh, 0.0)).xyz);
                let hp_w = (G.inv_view * vec4<f32>(hp, 1.0)).xyz + frame.cam_pos.xyz;
                let gh = gi_irradiance(hp_w, nh_w);
                let amb = mix(sky_irradiance(nh_w), gh.rgb, gh.a) * cave;
                var direct = vec3<f32>(0.0);
                let ndl = dot(nh, G.sun.xyz);
                if (sun_up && ndl > 0.0) {
                    direct = frame.sun_diffuse.rgb * (ndl * sun_visible(hp + nh * 0.05) * inv_amb);
                }
                l = min(alb * (amb + direct), vec3<f32>(64.0));
            }
        }
        sum += l;
    }
    let e = sum / f32(rays);
    textureStore(rt_out, t, vec4<f32>(select(e, fallback, any(e != e)), z));
}
