// HEAT-HAZE (WGR_HEAT_HAZE): where the air shimmers, as a half-resolution mask.
//
// Written inside the WORLD segment, after the opaque world, water and clouds and before the
// first-person (post-ClearDepth) segment, because that is the last moment the depth buffer holds
// the world: the weapon segment clears depth and keeps only itself. The tonemap reads this mask
// later and bends its HDR sample by it (tonemap.wgsl, heat_offset); it never re-derives the mask.
//
//   r = hot air above a fire: a vertical column over every flame bed (fireplaces, burning wrecks,
//       explosion bursts), counted only where the column stands IN FRONT of the surface the pixel
//       sees -- so the wall behind a burning car wobbles and the road in front of it does not.
//   b = MIRAGE (WGR_MIRAGE, default off): where an inferior mirage can show, i.e. the grazing-angle
//       band over level far ground in hot clear daylight. The tonemap fetches the mirrored image.
//   g = the low band of air over sun-baked ground at a grazing angle near the horizon, in hot
//       clear daylight only (the caller sends 0 at night, in rain, on wet ground, with snow).
//
// Idea after codevember-2026 15-mirage (MIT, Adam Chernick): the heat bend there is a band near
// the horizon that fades out a little above it. Our own maths, our own masks.

struct Params {
    inv_view_proj: mat4x4<f32>, // camera-relative (translation-free), forward infinite-far
    cam_pos: vec4<f32>,         // xyz absolute camera position, w = source count
    band: vec4<f32>,            // x = band strength (0 = off), y = near (m), z = far (m), w = fire distance fade (m)
    mirage: vec4<f32>,          // WGR_MIRAGE: x = heat gate 0..1 (0 = off), y = band scale, z = near (m), w = strength unused here
    sources: array<vec4<f32>, 16>, // pairs: (base xyz absolute, bed radius), (strength, column height m, wind x, wind z)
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

// Same convention as tunnel_haze.wgsl: the near plane is ndc.z = 0, a stored reversed depth d
// unprojects at 1 - d, and ndc.z = 1 is the point at infinity (w == 0, guarded).
fn unproject(ndc: vec3<f32>) -> vec3<f32> {
    let h = p.inv_view_proj * vec4<f32>(ndc, 1.0);
    let w = select(h.w, select(-1.0e-20, 1.0e-20, h.w >= 0.0), abs(h.w) < 1.0e-20);
    return h.xyz / w;
}

@fragment
fn fs_mask(in: VsOut) -> @location(0) vec4<f32> {
    let dims = vec2<i32>(textureDimensions(depth_tex));
    // The mask is half resolution: take the nearest of the 2x2 depth texels it covers, so a thin
    // foreground post in front of a fire does not inherit the column behind it.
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
    var dist = 1.0e6; // sky
    if (d > 0.0) {
        let hit = length(unproject(vec3<f32>(ndc_xy, 1.0 - d)));
        if (hit >= 0.0 && hit < 1.0e6) {
            dist = hit;
        }
    }

    // --- r: columns of hot air over the fires ---
    var fire = 0.0;
    let n = u32(clamp(p.cam_pos.w, 0.0, 8.0));
    let dxz2 = max(dot(dir.xz, dir.xz), 1.0e-6);
    for (var k = 0u; k < n; k = k + 1u) {
        let a = p.sources[2u * k];
        let b = p.sources[2u * k + 1u];
        let c = a.xyz - p.cam_pos.xyz;      // the bed, camera-relative
        let radius = max(a.w, 0.2);
        let height = max(b.y, 1.0);
        // The plume leans downwind: aim at the column's mid-height, shifted by the wind.
        let lean = vec2<f32>(b.z, b.w) * 0.5;
        let axis = c.xz + lean;
        // The ray's closest approach to the (vertical) column axis, in the ground plane.
        let t = clamp(dot(axis, dir.xz) / dxz2, 0.0, 1.0e5);
        let off = t * dir.xz - axis;
        let radial = length(off);
        let h = t * dir.y - c.y;            // height above the bed at that point
        // The column widens a little as it rises.
        let r_at = radius * (1.1 + 0.35 * clamp(h / height, 0.0, 1.0)) + 0.4;
        let across = 1.0 - smoothstep(0.35 * r_at, r_at, radial);
        let up = smoothstep(-0.4, 0.5, h) * (1.0 - smoothstep(0.55 * height, height, h));
        // Only hot air standing in front of what this pixel sees bends it.
        let front = 1.0 - smoothstep(-0.5 * radius, 0.5 * radius, t - dist);
        let far = 1.0 - smoothstep(0.35 * p.band.w, p.band.w, t);
        fire = max(fire, clamp(b.x, 0.0, 1.0) * across * up * front * far);
    }

    // --- g: the shimmer over hot ground near the horizon ---
    var band = 0.0;
    if (p.band.x > 0.0) {
        let e = dir.y; // ray elevation (sin)
        // Below the horizon only where the ray meets the ground far enough out for the layer of
        // hot air to be crossed at a grazing angle; a little above it (sky, far hills) it fades.
        let grazing = smoothstep(-0.075, -0.02, e) * (1.0 - smoothstep(0.004, 0.022, e));
        let ground_reach = smoothstep(p.band.y, p.band.y * 2.5, dist) * (1.0 - smoothstep(p.band.z, p.band.z * 2.0, dist));
        // the sky itself only right at the horizon line, so the far skyline wavers
        let reach = select(ground_reach, 1.0 - smoothstep(0.0, 0.012, e), d <= 0.0);
        band = p.band.x * grazing * reach;
    }

    // --- b: MIRAGE (inferior mirage over hot flat ground; mrdoob/codevember-2026 day 15, MIT) ---
    var mirage = 0.0;
    if (p.mirage.x > 0.0 && d > 0.0) {
        let hit_p = unproject(vec3<f32>(ndc_xy, 1.0 - d));
        // level ground: the surface normal from the depth neighbours two texels away
        let px1 = clamp(base_px + vec2<i32>(2, 0), vec2<i32>(0), dims - vec2<i32>(1));
        let py1 = clamp(base_px + vec2<i32>(0, 2), vec2<i32>(0), dims - vec2<i32>(1));
        let d1 = textureLoad(depth_tex, px1, 0);
        let d2 = textureLoad(depth_tex, py1, 0);
        let uv1 = (vec2<f32>(px1) + vec2<f32>(0.5)) / vec2<f32>(dims);
        let uv2 = (vec2<f32>(py1) + vec2<f32>(0.5)) / vec2<f32>(dims);
        let h1 = unproject(vec3<f32>(uv1.x * 2.0 - 1.0, 1.0 - uv1.y * 2.0, 1.0 - d1));
        let h2 = unproject(vec3<f32>(uv2.x * 2.0 - 1.0, 1.0 - uv2.y * 2.0, 1.0 - d2));
        let nrm = cross(h2 - hit_p, h1 - hit_p);
        let nl = length(nrm);
        var level = 0.0;
        if (nl > 1.0e-12 && d1 > 0.0 && d2 > 0.0) {
            level = smoothstep(0.90, 0.98, abs(nrm.y) / nl);
        }
        // thermal criterion (Snell's law, stratified air): surface 303 K + up to 50 K, the air
        // cooling to 303 K with height; the critical downward slope is widened by the art scale.
        let eye_h = max(-hit_p.y, 0.0);
        let t_surf = 303.15 + 50.0 * p.mirage.x;
        let t_obs = 303.15 + (t_surf - 303.15) * exp(-eye_h / 0.8);
        let n_surf = 0.0786252 / t_surf + 1.0;
        let n_obs = 0.0786252 / t_obs + 1.0;
        let r = n_obs / n_surf;
        let crit = sqrt(max(r * r - 1.0, 0.0));
        let band_slope = max(crit * p.mirage.y, 0.00001);
        let down = -dir.y / max(length(dir.xz), 0.0001);
        let graze = (1.0 - smoothstep(band_slope * 0.82, band_slope * 1.05, down)) * smoothstep(0.00035, 0.0012, down);
        let far_ground = smoothstep(p.mirage.z, p.mirage.z * 2.6, dist) * (1.0 - smoothstep(10000.0, 24000.0, dist));
        mirage = level * far_ground * graze * p.mirage.x;
    }
    return vec4<f32>(clamp(fire, 0.0, 1.0), clamp(band, 0.0, 1.0), clamp(mirage, 0.0, 1.0), 1.0);
}
