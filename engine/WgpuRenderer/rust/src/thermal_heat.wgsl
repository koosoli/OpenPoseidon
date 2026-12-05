// VBS1R-THERMAL (WGR_THERMAL): the heat of what each pixel sees, half resolution, Rg16Float.
//   r = heat on the imager's scale (0 cold sky .. ~0.4 ground .. 0.8 a man .. 1+ an engine, a fire)
//   g = view distance, km (10 = sky)
//
// Written in the WORLD segment after the opaque world (the heat-haze slot), because that is the last
// moment the depth buffer holds the world. The display (thermal_display.wgsl) adds the surface's
// material from its colour, the gain, the detector's noise, white or black hot.
//
// The heat model after VBS1 Remastered (GPL-3.0-or-later, 4023860 "thermal imagers": the sun on the
// faces that see it, the night sky cooling what faces it, the hot parts of vehicles and men); its
// GLSL wrote heat from every material shader into an MRT. Here it is a post pass: the geometry from
// the depth buffer, the hot bodies from the engine's heat state as boxes and spots (ThermalModel.cpp)
// tested against the reconstructed surface point -- the "custom depth" approach of engine thermal
// post effects, without a second scene draw.

struct Params {
    inv_view_proj: mat4x4<f32>, // camera-relative (translation-free), reversed-Z, infinite far
    counts: vec4<f32>,          // x bodies, y spots, z fires, w 0
    env: vec4<f32>,             // x ambient heat, y day 0..1, z overcast 0..1, w 0
    sun: vec4<f32>,             // xyz towards the sun (world), w 0
    fires: array<vec4<f32>, 16>, // pairs: (centre xyz camera-relative, radius), (strength 0..1, 0, 0, 0)
};

@group(0) @binding(0) var<uniform> p: Params;
@group(0) @binding(1) var depth_tex: texture_depth_2d;
// bodies (4 x vec4 each: centre-rel + heat, half axis X + kind, half axis Y, half axis Z), then spots
// (2 x vec4 each: centre-rel + radius, heat)
@group(0) @binding(2) var<storage, read> things: array<vec4<f32>>;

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

fn unproject(ndc: vec3<f32>) -> vec3<f32> {
    let h = p.inv_view_proj * vec4<f32>(ndc, 1.0);
    let w = select(h.w, select(-1.0e-20, 1.0e-20, h.w >= 0.0), abs(h.w) < 1.0e-20);
    return h.xyz / w;
}

fn point_at(px: vec2<i32>, dims: vec2<i32>) -> vec3<f32> {
    let q = clamp(px, vec2<i32>(0), dims - vec2<i32>(1));
    let d = textureLoad(depth_tex, q, 0);
    let uv = (vec2<f32>(q) + vec2<f32>(0.5)) / vec2<f32>(dims);
    let ndc = vec2<f32>(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0);
    return unproject(vec3<f32>(ndc, 1.0 - max(d, 1.0e-7)));
}

@fragment
fn fs_heat(in: VsOut) -> @location(0) vec4<f32> {
    let dims = vec2<i32>(textureDimensions(depth_tex));
    let px = clamp(vec2<i32>(in.uv * vec2<f32>(dims)), vec2<i32>(0), dims - vec2<i32>(1));
    let d = textureLoad(depth_tex, px, 0);
    if (d <= 0.0) {
        return vec4<f32>(0.0, 10.0, 0.0, 1.0); // the sky: the coldest thing in the picture
    }
    let P = point_at(px, dims);
    let dist = length(P);
    if (!(dist < 1.0e6)) {
        return vec4<f32>(0.0, 10.0, 0.0, 1.0);
    }
    // the surface's normal from the depth around it (two texels out: steadier on foliage)
    let px_r = point_at(px + vec2<i32>(2, 0), dims);
    let px_d = point_at(px + vec2<i32>(0, 2), dims);
    var n = cross(px_d - P, px_r - P);
    let nl = length(n);
    n = select(vec3<f32>(0.0, 1.0, 0.0), n / max(nl, 1.0e-12), nl > 1.0e-12);
    if (dot(n, P) > 0.0) {
        n = -n;
    }
    // a normal across a depth edge is meaningless: lean it to "up" there
    let edge = smoothstep(0.03, 0.15, abs(length(px_r) - dist) / max(dist, 0.1))
             + smoothstep(0.03, 0.15, abs(length(px_d) - dist) / max(dist, 0.1));
    n = normalize(mix(n, vec3<f32>(0.0, 1.0, 0.0), clamp(edge, 0.0, 1.0) * 0.6));

    let amb = p.env.x;
    let day = clamp(p.env.y, 0.0, 1.0);
    let clear = 1.0 - 0.8 * clamp(p.env.z, 0.0, 1.0);
    let to_sun = p.sun.xyz;
    let sun_up = smoothstep(0.0, 0.15, to_sun.y);
    let ndl = max(dot(n, to_sun), 0.0);
    let wall = 1.0 - abs(n.y); // walls, trunks, the sides of rocks
    // the ground and what stands on it: the sun on the faces that see it by day, the night sky
    // cooling what faces it and the walls holding the day's heat at night
    var h = amb + 0.04
          + day * 0.06 * (ndl * sun_up * clear - 0.35)
          - (1.0 - day) * 0.04 * max(n.y, 0.0)
          + (1.0 - day) * 0.05 * wall;

    // the hot bodies: men and vehicles, as their boxes
    let nb = u32(clamp(p.counts.x, 0.0, 96.0));
    for (var i = 0u; i < nb; i = i + 1u) {
        let c = things[i * 4u];
        let ax = things[i * 4u + 1u];
        let ay = things[i * 4u + 2u];
        let az = things[i * 4u + 3u];
        let dv = P - c.xyz;
        let r2 = dot(ax.xyz, ax.xyz) + dot(ay.xyz, ay.xyz) + dot(az.xyz, az.xyz);
        if (dot(dv, dv) > r2 * 1.1) {
            continue;
        }
        let u = vec3<f32>(dot(dv, ax.xyz) / max(dot(ax.xyz, ax.xyz), 1.0e-6),
                          dot(dv, ay.xyz) / max(dot(ay.xyz, ay.xyz), 1.0e-6),
                          dot(dv, az.xyz) / max(dot(az.xyz, az.xyz), 1.0e-6));
        var w = 0.0;
        var bh = c.w;
        if (ax.w < 0.5) {
            // a man: a rounded column, warmest at the chest, the legs and boots cooler
            let radial = length(vec2<f32>(u.x, u.z));
            w = (1.0 - smoothstep(0.80, 1.02, radial)) * (1.0 - smoothstep(0.92, 1.03, abs(u.y)));
            // the ground he stands on is not him: an upward face in the lowest tenth of the column
            w *= 1.0 - smoothstep(0.6, 0.85, n.y) * (1.0 - smoothstep(-0.92, -0.80, u.y));
            bh = bh + 0.05 * clamp(u.y, -1.0, 0.6) - 0.03;
        } else {
            let m = max(abs(u.x), max(abs(u.y), abs(u.z)));
            w = 1.0 - smoothstep(0.92, 1.04, m);
        }
        if (w > 0.0) {
            // on a body too, the sun warms what faces it and the sky cools its top at night
            let shade = day * 0.05 * (ndl * sun_up * clear - 0.3) - (1.0 - day) * 0.03 * max(n.y, 0.0);
            h = mix(h, max(bh + shade, h), w);
        }
    }
    // the hot parts: faces, engine decks, exhausts, barrels, running gear
    let ns = u32(clamp(p.counts.y, 0.0, 128.0));
    let sb = nb * 4u;
    for (var i = 0u; i < ns; i = i + 1u) {
        let s = things[sb + i * 2u];
        let dv = P - s.xyz;
        let r2 = s.w * s.w;
        let q = dot(dv, dv);
        if (q < r2) {
            let f = 1.0 - q / r2;
            h += things[sb + i * 2u + 1u].x * f * f;
        }
    }
    // fires: the flame bed and the ground it bakes
    let nf = u32(clamp(p.counts.z, 0.0, 8.0));
    for (var i = 0u; i < nf; i = i + 1u) {
        let fc = p.fires[2u * i];
        let strength = p.fires[2u * i + 1u].x;
        let dv = P - fc.xyz;
        let rr = max(fc.w, 0.3);
        let q = length(dv) / rr;
        h += strength * (0.9 * (1.0 - smoothstep(0.6, 1.6, q)) + 0.25 * (1.0 - smoothstep(1.0, 4.0, q)));
    }
    return vec4<f32>(h, dist * 0.001, 0.0, 1.0);
}
