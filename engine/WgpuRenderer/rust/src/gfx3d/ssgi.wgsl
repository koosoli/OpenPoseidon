// REN-GI-012 — screen-space GI: trace and temporal resolve (see ssgi.rs).
//
// Output per half-resolution texel: rgb = irradiance / pi at the pixel's surface (the same unit as
// frame::gi_irradiance, so shade() can use it in its place), a = the pixel's linear view z (the
// resolve's history test and shade()'s bilateral upsample both need it; 0 = nothing traced).
//
// Spaces as in reflect_ssr_trace.wgsl: the march runs in VIEW space (the prepass normals'),
// positions rebuilt from GTAO's linear z; `proj` takes view space to this frame's clip, `reproj`
// to the previous frame's clip (where prev_color's image is), `inv_view` back to camera-relative
// world (where the probe volume is looked up).
#import frame::{frame, gi_irradiance, sky_irradiance}
#import ssr_march::{ssr_march, SsrMarchIn}
#import gbuffer::{oct_decode, oct_unmark}

struct SsgiParams {
    proj: mat4x4<f32>,
    reproj: mat4x4<f32>,
    inv_view: mat4x4<f32>,
    misc: vec4<f32>,  // x = on, y/z = full-resolution size, w = reach (m)
    tune: vec4<f32>,  // x = rays, y = farthest view z traced, z = frame index (0..63), w = march budget
    blend: vec4<f32>, // x = new-sample weight, y = prev_color mip of a hit, z = prev_color valid
    hist: vec4<f32>,  // x = history valid, y = 1: the HW-RT trace wrote raw (wider spatial filter)
};

@group(1) @binding(0) var depth_mips: texture_2d<f32>;
@group(1) @binding(1) var normal_tex: texture_2d<f32>;
@group(1) @binding(2) var prev_color: texture_2d<f32>;
@group(1) @binding(3) var lin_samp: sampler;
@group(1) @binding(4) var<uniform> P: SsgiParams;
@group(1) @binding(5) var raw_out: texture_storage_2d<rgba16float, write>;

const PI: f32 = 3.14159265359;
// Matches SKY_Z in gtao_depth_mips.wgsl.
const SKY_Z: f32 = 1.0e7;

// Interleaved gradient noise (Jimenez 2014), one value per pixel and frame.
fn ign(p: vec2<f32>, f: f32) -> f32 {
    let q = p + vec2<f32>(5.588238, 5.588238) * f;
    return fract(52.9829189 * fract(dot(q, vec2<f32>(0.06711056, 0.00583715))));
}

@compute @workgroup_size(8, 8)
fn cs_ssgi_trace(@builtin(global_invocation_id) gid: vec3<u32>) {
    let od = vec2<i32>(textureDimensions(raw_out));
    let t = vec2<i32>(gid.xy);
    if (t.x >= od.x || t.y >= od.y) {
        return;
    }
    let dd = vec2<i32>(textureDimensions(depth_mips, 0));
    // The pixel this texel samples walks the 2x2 block over four frames; the resolve's history
    // gathers them.
    let fi = u32(P.tune.z + 0.5);
    let jit = vec2<i32>(i32(fi & 1u), i32((fi >> 1u) & 1u));
    let px = min(t * 2 + jit, dd - vec2<i32>(1));
    let z = textureLoad(depth_mips, px, 0).r;
    if (P.misc.x < 0.5 || z >= min(P.tune.y, SKY_Z) || z <= 0.0) {
        textureStore(raw_out, t, vec4<f32>(0.0));
        return;
    }
    let uv = (vec2<f32>(px) + vec2<f32>(0.5)) / vec2<f32>(dd);
    let ndc = vec2<f32>(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0);
    let pos = vec3<f32>(ndc.x / P.proj[0][0], ndc.y / P.proj[1][1], 1.0) * z;
    let v = normalize(pos);
    var n = oct_decode(oct_unmark(textureLoad(normal_tex, px, 0).xy));
    if (dot(n, v) > 0.0) {
        n = -n;
    }
    let n_w = normalize((P.inv_view * vec4<f32>(n, 0.0)).xyz);
    let p_w = (P.inv_view * vec4<f32>(pos, 1.0)).xyz + frame.cam_pos.xyz;
    // What a ray that leaves the screen or reaches no surface gets: the probe volume at this
    // pixel (lit by the voxel scene when REN-GI-011 is on), else the sky as shade() would take it.
    let g = gi_irradiance(p_w, n_w);
    var fallback = mix(sky_irradiance(n_w), g.rgb, g.a);
    // TUNNEL-OPTIK A5: underground with the screen-space share kept (frame.cave.w > 0, already
    // weighted by the camera's underground factor), shade() no longer fades this result by the
    // cave's 0.03 ambient floor -- so a MISS, which reads sky and probes, must take that fade
    // here, or a tunnel fills with daylight from off-screen. Chosen so that a miss ends up
    // exactly at the old 0.03 deep underground. 0 above ground / by default = unchanged.
    if (frame.cave.w > 0.0) {
        fallback = fallback * (0.03 / mix(0.03, 1.0, clamp(frame.cave.w, 0.0, 1.0)));
    }
    // Last frame's image is radiance as shaded, i.e. already multiplied by the sky-ambient knob
    // that shade() applies to this result again; divide it out so a hit is not counted twice.
    let inv_amb = 1.0 / max(frame.sun_ambient.w, 1e-3);
    // A tangent frame around n.
    let up = select(vec3<f32>(0.0, 1.0, 0.0), vec3<f32>(1.0, 0.0, 0.0), abs(n.y) > 0.9);
    let tx = normalize(cross(up, n));
    let ty = cross(n, tx);
    let rays = max(u32(P.tune.x + 0.5), 1u);
    let noise_a = ign(vec2<f32>(px), f32(fi));
    let noise_b = ign(vec2<f32>(f32(px.y), f32(px.x)) + vec2<f32>(17.0, 31.0), f32(fi) * 1.7);
    let prm = SsrMarchIn(P.proj, P.reproj, P.misc, vec4<f32>(0.0, 0.0, 0.0, P.tune.w), P.proj[1][1]);
    var sum = vec3<f32>(0.0);
    for (var i = 0u; i < rays; i++) {
        // Cosine-weighted: the mean of the radiances IS irradiance / pi.
        let r1 = fract(noise_a + f32(i) * 0.618034);
        let r2 = fract(noise_b + f32(i) * 0.7548777);
        let phi = 2.0 * PI * r1;
        let sr = sqrt(r2);
        let d = normalize(tx * (cos(phi) * sr) + ty * (sin(phi) * sr) + n * sqrt(max(1.0 - r2, 0.0)));
        let h = ssr_march(depth_mips, prm, pos + n * 0.03, d);
        var l = fallback;
        if (h.w > 0.0 && P.blend.z > 0.5) {
            let c = textureSampleLevel(prev_color, lin_samp, h.xy, P.blend.y).rgb;
            l = mix(fallback, min(c, vec3<f32>(64.0)) * inv_amb, clamp(h.w, 0.0, 1.0));
        }
        sum += l;
    }
    let e = sum / f32(rays);
    textureStore(raw_out, t, vec4<f32>(select(e, fallback, any(e != e)), z));
}

@group(1) @binding(10) var raw_in: texture_2d<f32>;
@group(1) @binding(11) var history: texture_2d<f32>;
@group(1) @binding(12) var hist_samp: sampler;
@group(1) @binding(13) var<uniform> R: SsgiParams;
@group(1) @binding(14) var accum_out: texture_storage_2d<rgba16float, write>;

// A depth-aware 3x3 of this frame's estimate, blended over the reprojected history where the
// history saw the same surface (its stored view z matches the point's depth last frame).
@compute @workgroup_size(8, 8)
fn cs_ssgi_resolve(@builtin(global_invocation_id) gid: vec3<u32>) {
    let od = vec2<i32>(textureDimensions(accum_out));
    let t = vec2<i32>(gid.xy);
    if (t.x >= od.x || t.y >= od.y) {
        return;
    }
    let c = textureLoad(raw_in, t, 0);
    let z = c.a;
    if (z <= 0.0) {
        textureStore(accum_out, t, vec4<f32>(0.0));
        return;
    }
    var s = vec3<f32>(0.0);
    var ws = 0.0;
    for (var k = 0; k < 9; k++) {
        let q = clamp(t + vec2<i32>(k % 3 - 1, k / 3 - 1), vec2<i32>(0), od - vec2<i32>(1));
        let r = textureLoad(raw_in, q, 0);
        let w = max(1.0 - abs(r.a - z) / (0.04 * z + 0.1), 0.0) * select(0.0, 1.0, r.a > 0.0);
        s += r.rgb * w;
        ws += w;
    }
    // HW-RT GI (rt_gi.rs) is 1 spp: a depth-aware 5x5 at stride 2 on top (an SVGF-style a-trous step;
    // the screen-space march keeps the 3x3 alone).
    if (R.hist.y > 0.5) {
        for (var k = 0; k < 25; k++) {
            let o = vec2<i32>(k % 5 - 2, k / 5 - 2) * 2;
            if (abs(o.x) <= 1 && abs(o.y) <= 1) {
                continue;
            }
            let q = clamp(t + o, vec2<i32>(0), od - vec2<i32>(1));
            let r = textureLoad(raw_in, q, 0);
            let w = max(1.0 - abs(r.a - z) / (0.04 * z + 0.1), 0.0) * select(0.0, 1.0, r.a > 0.0) * 0.5;
            s += r.rgb * w;
            ws += w;
        }
    }
    let cur = s / max(ws, 1e-4);
    var outc = cur;
    if (R.hist.x > 0.5) {
        let uv = (vec2<f32>(t) + vec2<f32>(0.5)) / vec2<f32>(od);
        let ndc = vec2<f32>(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0);
        let pos = vec3<f32>(ndc.x / R.proj[0][0], ndc.y / R.proj[1][1], 1.0) * z;
        let prev = R.reproj * vec4<f32>(pos, 1.0);
        if (prev.w > 0.05) {
            let puv = prev.xy / prev.w * vec2<f32>(0.5, -0.5) + vec2<f32>(0.5);
            if (all(puv > vec2<f32>(0.0)) && all(puv < vec2<f32>(1.0))) {
                let h = textureSampleLevel(history, hist_samp, puv, 0.0);
                if (h.a > 0.0 && abs(h.a - prev.w) < 0.04 * prev.w + 0.15) {
                    outc = mix(h.rgb, cur, R.blend.x);
                }
            }
        }
    }
    textureStore(accum_out, t, vec4<f32>(outc, z));
}
