// SSR-ALL — stochastic screen-space reflections for every non-classified surface: trace and
// denoise (see ssr_all.rs).
//
// After AMD FidelityFX SSSR (MIT, https://github.com/GPUOpen-Effects/FidelityFX-SSSR): one
// GGX-VNDF-sampled ray per pixel, marched hierarchically against a nearest-depth pyramid, then
// temporal reprojection with a neighbourhood clamp and a depth-aware spatial filter. Differences,
// each forced by what this renderer has: the pyramid and the march are REFLECT-001's (ssr_march:
// GTAO's linear view-Z chain, McGuire & Mara screen-space stepping); the hit's radiance is last
// frame's lit image (`prev_color`, reprojected), as for SSGI; the ray is traced at HALF resolution
// on a 2x2 pattern that walks over four frames, and the resolve runs at full resolution.
//
// There is no G-buffer roughness, so the trace samples the lobe of one fixed alpha
// (WGR_SSR_ALL_ALPHA) and blurs the hit by that lobe's footprint (prev_color's mips); the SURFACE's
// own roughness is applied where it is known -- in shade(), which weighs this result by the
// material's gloss lane (frame::ssr_all_radiance) before it replaces the SH sky in the existing
// sky-specular split. The BRDF and its energy split are untouched: only the incoming radiance the
// split is fed changes.
//
// Output (full resolution, camera group binding 27): rgb = reflected radiance in shade()'s ambient
// unit once shade() divides out the sky-ambient knob (as SSGI does in its trace), PREMULTIPLIED by
// a = confidence.
#import ssr_march::{ssr_march, SsrMarchIn}
#import gbuffer::{oct_decode, oct_marked, oct_unmark}

struct SsrAllParams {
    proj: mat4x4<f32>,
    reproj: mat4x4<f32>,
    misc: vec4<f32>,  // x = on, y/z = full-resolution size, w = reach (m)
    tune: vec4<f32>,  // x = trace alpha (GGX), y = farthest view z traced, z = frame index, w = march budget
    blend: vec4<f32>, // x = new-sample weight, y = 1 / sky-ambient knob, z = prev_color valid, w = history valid
    extra: vec4<f32>, // x = prev_color top mip, y = confidence fade at the far z (0..1 of tune.y)
};

@group(0) @binding(0) var depth_mips: texture_2d<f32>;
@group(0) @binding(1) var normal_tex: texture_2d<f32>;
@group(0) @binding(2) var prev_color: texture_2d<f32>;
@group(0) @binding(3) var lin_samp: sampler;
@group(0) @binding(4) var<uniform> P: SsrAllParams;
@group(0) @binding(5) var raw_out: texture_storage_2d<rgba16float, write>;

const PI: f32 = 3.14159265359;
// Matches SKY_Z in gtao_depth_mips.wgsl.
const SKY_Z: f32 = 1.0e7;

fn ign(p: vec2<f32>, f: f32) -> f32 {
    let q = p + vec2<f32>(5.588238, 5.588238) * f;
    return fract(52.9829189 * fract(dot(q, vec2<f32>(0.06711056, 0.00583715))));
}

// Heitz 2018, "Sampling the GGX Distribution of Visible Normals" (isotropic), in the tangent frame
// with z = n. ve = view direction (toward the eye) in that frame.
fn sample_vndf(ve: vec3<f32>, alpha: f32, u1: f32, u2: f32) -> vec3<f32> {
    let vh = normalize(vec3<f32>(alpha * ve.x, alpha * ve.y, ve.z));
    let lensq = vh.x * vh.x + vh.y * vh.y;
    var t1 = vec3<f32>(1.0, 0.0, 0.0);
    if (lensq > 1e-7) {
        t1 = vec3<f32>(-vh.y, vh.x, 0.0) * inverseSqrt(lensq);
    }
    let t2 = cross(vh, t1);
    let r = sqrt(u1);
    let phi = 2.0 * PI * u2;
    let p1 = r * cos(phi);
    var p2 = r * sin(phi);
    let s = 0.5 * (1.0 + vh.z);
    p2 = (1.0 - s) * sqrt(max(1.0 - p1 * p1, 0.0)) + s * p2;
    let nh = p1 * t1 + p2 * t2 + sqrt(max(0.0, 1.0 - p1 * p1 - p2 * p2)) * vh;
    return normalize(vec3<f32>(alpha * nh.x, alpha * nh.y, max(nh.z, 1e-6)));
}

// rgb = radiance of the hit x confidence (premultiplied; 0 when none), a = confidence. Half resolution.
@compute @workgroup_size(8, 8)
fn cs_ssr_all_trace(@builtin(global_invocation_id) gid: vec3<u32>) {
    let od = vec2<i32>(textureDimensions(raw_out));
    let t = vec2<i32>(gid.xy);
    if (t.x >= od.x || t.y >= od.y) {
        return;
    }
    let dd = vec2<i32>(textureDimensions(depth_mips, 0));
    let fi = u32(P.tune.z + 0.5);
    let jit = vec2<i32>(i32(fi & 1u), i32((fi >> 1u) & 1u));
    let px = min(t * 2 + jit, dd - vec2<i32>(1));
    let z = textureLoad(depth_mips, px, 0).r;
    let code = textureLoad(normal_tex, px, 0).xy;
    // Classified surfaces (marked by the prepass) keep REFLECT-001's own trace; sky and the far
    // field trace nothing.
    if (P.misc.x < 0.5 || P.blend.z < 0.5 || z >= min(P.tune.y, SKY_Z) || z <= 0.0 || oct_marked(code)) {
        textureStore(raw_out, t, vec4<f32>(0.0));
        return;
    }
    let uv = (vec2<f32>(px) + vec2<f32>(0.5)) / vec2<f32>(dd);
    let ndc = vec2<f32>(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0);
    let pos = vec3<f32>(ndc.x / P.proj[0][0], ndc.y / P.proj[1][1], 1.0) * z;
    let v = normalize(pos);
    var n = oct_decode(oct_unmark(code));
    if (dot(n, v) > 0.0) {
        n = -n;
    }
    let up = select(vec3<f32>(0.0, 1.0, 0.0), vec3<f32>(1.0, 0.0, 0.0), abs(n.y) > 0.9);
    let tx = normalize(cross(up, n));
    let ty = cross(n, tx);
    let ve_w = -v;
    let ve = vec3<f32>(dot(ve_w, tx), dot(ve_w, ty), dot(ve_w, n));
    let u1 = ign(vec2<f32>(px), f32(fi));
    let u2 = ign(vec2<f32>(f32(px.y), f32(px.x)) + vec2<f32>(17.0, 31.0), f32(fi) * 1.7);
    let alpha = clamp(P.tune.x, 0.002, 1.0);
    let h_t = sample_vndf(ve, alpha, u1, u2);
    let h = normalize(tx * h_t.x + ty * h_t.y + n * h_t.z);
    var dir = reflect(v, h);
    if (dot(dir, n) <= 0.02) {
        // Below the horizon: the mirror direction instead (FidelityFX resamples; one ray is all
        // the budget has).
        dir = reflect(v, n);
    }
    let prm = SsrMarchIn(P.proj, P.reproj, P.misc, vec4<f32>(0.0, 0.0, 0.0, P.tune.w), P.proj[1][1]);
    let hit = ssr_march(depth_mips, prm, pos + n * 0.03, dir);
    var res = vec4<f32>(0.0);
    if (hit.w > 0.0) {
        // The lobe's footprint at the hit picks prev_color's mip (hit.z = pixels per unit alpha).
        let lod = clamp(log2(max(hit.z * alpha, 1.0)), 0.0, P.extra.x);
        let c = min(textureSampleLevel(prev_color, lin_samp, hit.xy, lod).rgb, vec3<f32>(64.0)) * P.blend.y;
        // Fade out toward the far end of the traced range, so the edge of SSR is not a line.
        let fade = 1.0 - smoothstep(P.extra.y * P.tune.y, P.tune.y, z);
        // PREMULTIPLIED by the confidence: the resolve averages and blends linearly, and a miss (0, 0)
        // must thin the result, not darken it.
        let conf = clamp(hit.w, 0.0, 1.0) * fade;
        res = vec4<f32>(c * conf, conf);
        if (any(res != res)) {
            res = vec4<f32>(0.0);
        }
    }
    textureStore(raw_out, t, res);
}

@group(0) @binding(10) var raw_in: texture_2d<f32>;
@group(0) @binding(11) var history: texture_2d<f32>;
@group(0) @binding(12) var hist_samp: sampler;
@group(0) @binding(13) var<uniform> R: SsrAllParams;
@group(0) @binding(14) var accum_out: texture_storage_2d<rgba16float, write>;
@group(0) @binding(15) var depth_full: texture_2d<f32>;
@group(0) @binding(16) var hist_z: texture_2d<f32>;
@group(0) @binding(17) var z_out: texture_storage_2d<r32float, write>;
@group(0) @binding(18) var normal_full: texture_2d<f32>;

// Full resolution: a depth-aware 4x4 of the half-resolution trace (the spatial filter and the
// upsample in one), the neighbourhood's min/max as the clamp box, then the reprojected history
// blended in where it saw the same surface.
@compute @workgroup_size(8, 8)
fn cs_ssr_all_resolve(@builtin(global_invocation_id) gid: vec3<u32>) {
    let od = vec2<i32>(textureDimensions(accum_out));
    let t = vec2<i32>(gid.xy);
    if (t.x >= od.x || t.y >= od.y) {
        return;
    }
    let z = textureLoad(depth_full, t, 0).r;
    if (R.misc.x < 0.5 || z <= 0.0 || z >= min(R.tune.y, SKY_Z) || oct_marked(textureLoad(normal_full, t, 0).xy)) {
        textureStore(accum_out, t, vec4<f32>(0.0));
        textureStore(z_out, t, vec4<f32>(0.0));
        return;
    }
    let rd = vec2<i32>(textureDimensions(raw_in));
    let dd = vec2<i32>(textureDimensions(depth_full, 0));
    let base = t / 2 - vec2<i32>(1);
    var s = vec4<f32>(0.0);
    var ws = 0.0;
    var lo = vec3<f32>(1e9);
    var hi = vec3<f32>(-1e9);
    for (var k = 0; k < 16; k++) {
        let q = clamp(base + vec2<i32>(k % 4, k / 4), vec2<i32>(0), rd - vec2<i32>(1));
        let r = textureLoad(raw_in, q, 0);
        // Its pixel's depth: the trace sampled one pixel of the 2x2 block, the block's z is close
        // enough for the bilateral weight (the march's own hit test is per pixel).
        let zq = textureLoad(depth_full, min(q * 2, dd - vec2<i32>(1)), 0).r;
        let dz = abs(zq - z) / (0.03 * z + 0.05);
        let d2 = vec2<f32>(q * 2 + vec2<i32>(1) - t);
        let w = exp(-dz * dz) * exp(-dot(d2, d2) * 0.12);
        s += r * w;
        ws += w;
        if (w > 0.2) {
            lo = min(lo, r.rgb);
            hi = max(hi, r.rgb);
        }
    }
    var cur = s / max(ws, 1e-4);
    var outc = cur;
    if (R.blend.w > 0.5) {
        let uv = (vec2<f32>(t) + vec2<f32>(0.5)) / vec2<f32>(od);
        let ndc = vec2<f32>(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0);
        let pos = vec3<f32>(ndc.x / R.proj[0][0], ndc.y / R.proj[1][1], 1.0) * z;
        let prev = R.reproj * vec4<f32>(pos, 1.0);
        if (prev.w > 0.05) {
            let puv = prev.xy / prev.w * vec2<f32>(0.5, -0.5) + vec2<f32>(0.5);
            if (all(puv > vec2<f32>(0.0)) && all(puv < vec2<f32>(1.0))) {
                let hp = vec2<i32>(puv * vec2<f32>(od));
                let pz = textureLoad(hist_z, clamp(hp, vec2<i32>(0), od - vec2<i32>(1)), 0).r;
                if (pz > 0.0 && abs(pz - prev.w) < 0.03 * prev.w + 0.1) {
                    var h = textureSampleLevel(history, hist_samp, puv, 0.0);
                    if (hi.x >= lo.x) {
                        // The clamp box, widened a little: one ray per four pixels is noisy, and a
                        // tight box re-injects that noise every frame.
                        let pad = (hi - lo) * 0.25 + vec3<f32>(0.02);
                        h = vec4<f32>(clamp(h.rgb, lo - pad, hi + pad), h.a);
                    }
                    outc = mix(h, cur, R.blend.x);
                }
            }
        }
    }
    textureStore(accum_out, t, select(outc, vec4<f32>(0.0), any(outc != outc)));
    textureStore(z_out, t, vec4<f32>(z, 0.0, 0.0, 0.0));
}
