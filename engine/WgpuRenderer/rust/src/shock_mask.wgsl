// SHOCKWAVE (WGR_SHOCKWAVE): the shell of compressed air an explosion drives out, as a
// half-resolution screen-space offset field.
//
// Ported from VBS1 Remastered (GPLv3) commit 60a1b09 (BlastWaves + EngineGL33's shock pass); see
// THIRD_PARTY_NOTICES.md. Written inside the WORLD segment, next to the heat-haze mask and for the
// same reason: it needs the world depth, and the first-person segment clears it. The tonemap
// reads it and bends its HDR sample by it (tonemap.wgsl, shock_offset).
//
// Each wave is a sphere of radius R round its centre with a shell `w` thick. A view ray that
// passes the shell (in front of the camera AND in front of what the pixel shows - a rim behind a
// hill bends nothing) is pushed outward just outside the rim and pulled inward just inside it,
// by the derivative-of-a-Gaussian profile x * exp(-1.3 x^2), x = (miss distance - R) / w. The
// push is converted to a screen offset by projecting the world-space displacement, so it has the
// right size and direction at any distance and any field of view. The rim also brightens a
// little (b), as the compressed air does in the fork.
//
//   rg = uv offset to add to the sample position, b = brightness gain (0 = none), a unused

struct Params {
    inv_view_proj: mat4x4<f32>, // camera-relative (translation-free), forward infinite-far
    view_proj: mat4x4<f32>,     // its inverse: camera-relative world -> clip
    info: vec4<f32>,            // x = wave count, y = debug view, z = strength gain, w unused
    waves: array<vec4<f32>, 16>, // pairs: (centre xyz camera-relative, radius m), (shell m, strength 0..1, -, -)
};

@group(0) @binding(0) var<uniform> p: Params;
@group(0) @binding(1) var depth_tex: texture_depth_2d;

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

// Same convention as heat_haze_mask.wgsl: the near plane is ndc.z = 0, a stored reversed depth d
// unprojects at 1 - d, ndc.z = 1 is the point at infinity (w == 0, guarded).
fn unproject(ndc: vec3<f32>) -> vec3<f32> {
    let h = p.inv_view_proj * vec4<f32>(ndc, 1.0);
    let w = select(h.w, select(-1.0e-20, 1.0e-20, h.w >= 0.0), abs(h.w) < 1.0e-20);
    return h.xyz / w;
}

// camera-relative world point -> uv (y down); w <= 0 (behind) returns a far-off sentinel
fn to_uv(q: vec3<f32>) -> vec2<f32> {
    let c = p.view_proj * vec4<f32>(q, 1.0);
    if (c.w <= 1.0e-6) {
        return vec2<f32>(-10.0);
    }
    let n = c.xy / c.w;
    return vec2<f32>(n.x * 0.5 + 0.5, 0.5 - n.y * 0.5);
}

@fragment
fn fs_mask(in: VsOut) -> @location(0) vec4<f32> {
    let dims = vec2<i32>(textureDimensions(depth_tex));
    // half resolution: the NEAREST of the 2x2 depth texels, so a thin post in front of a blast
    // is not bent by the shell behind it
    let base_px = clamp(vec2<i32>(in.uv * vec2<f32>(dims)), vec2<i32>(0), dims - vec2<i32>(1));
    var d = 0.0;
    for (var j = 0; j < 2; j = j + 1) {
        for (var i = 0; i < 2; i = i + 1) {
            let q = clamp(base_px + vec2<i32>(i, j) - vec2<i32>(1), vec2<i32>(0), dims - vec2<i32>(1));
            d = max(d, textureLoad(depth_tex, q, 0));
        }
    }
    let ndc_xy = vec2<f32>(in.uv.x * 2.0 - 1.0, 1.0 - in.uv.y * 2.0);
    let near_p = unproject(vec3<f32>(ndc_xy, 0.0));
    let near_len = length(near_p);
    if (!(near_len > 1.0e-12) || !(near_len < 1.0e30)) {
        return vec4<f32>(0.0);
    }
    let dir = near_p / near_len;
    var seen = 1.0e9; // sky
    if (d > 0.0) {
        seen = length(unproject(vec3<f32>(ndc_xy, 1.0 - d)));
    }

    var offs = vec2<f32>(0.0);
    var glow = 0.0;
    let n = min(i32(p.info.x + 0.5), 8);
    let gain = p.info.z;
    for (var k = 0; k < 8; k = k + 1) {
        if (k >= n) {
            break;
        }
        let C = p.waves[2 * k].xyz;
        let R = p.waves[2 * k].w;
        let w = max(p.waves[2 * k + 1].x, 0.05);
        let s = p.waves[2 * k + 1].y * gain;
        let tc = dot(C, dir);
        let to_ray = dir * tc - C;
        let D = length(to_ray);
        let x = (D - R) / w; // 0 on the rim, < 0 seen through the inside
        if (abs(x) > 3.0) {
            continue;
        }
        // where the ray crosses the shell: the near crossing, else the far one, and only in front
        // of the camera and of the surface the pixel shows
        let h = R * R - D * D;
        var t_hit = select(tc, tc - sqrt(max(h, 0.0)), h > 0.0);
        if (t_hit < 0.3 || t_hit > seen) {
            let t_far = select(-1.0, tc + sqrt(max(h, 0.0)), h > 0.0);
            if (t_far < 0.3 || t_far > seen) {
                continue;
            }
            t_hit = t_far;
        }
        let prof = x * exp(-x * x * 1.3);
        // the push, in metres, outward from the centre across the ray
        if (D < 1.0e-4) {
            continue;
        }
        let outward = to_ray / D;
        let hit = dir * t_hit;
        let push_m = prof * s * 1.6 * w;
        let uv0 = to_uv(hit);
        let uv1 = to_uv(hit + outward * push_m);
        if (uv0.x < -5.0 || uv1.x < -5.0) {
            continue;
        }
        var du = uv1 - uv0;
        // the fork's cap on the shift: never more than 1.4 % of the view at full strength
        let cap = 0.014 * s + 0.002;
        let l = length(du);
        if (l > cap) {
            du = du * (cap / l);
        }
        offs += du;
        glow += s * exp(-x * x * 2.0) * 0.05;
    }
    // (WGR_SHOCKWAVE_DEBUG is drawn by the tonemap from this same field)
    return vec4<f32>(offs, glow, 0.0);
}
