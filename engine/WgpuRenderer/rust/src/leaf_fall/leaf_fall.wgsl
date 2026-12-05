// LEAFFALL-001 -- leaves the wind tears off the trees around the camera (leaf_fall/mod.rs).
//
// One storage ring of SLOTS leaves, all on the GPU:
//   * cs_update (one thread per slot): a free slot may take a new leaf -- at a random point within
//     `radius` of the camera, kept only where the canopy map (frame group binding 10: G = crown top,
//     B = cover) has a crown, with a probability that rises with the wind and its gusts. A live
//     leaf drifts toward the wind with a slow terminal fall, tumbles (a sideways flutter on its own
//     phase), and settles on the terrain, where it lies for a few seconds before it fades.
//   * vs_leaf / fs_leaf: six vertices per slot, a small two-sided leaf blade turning about its own
//     axis, lit like the crowns it came from (sky + sun, cloud and canopy shadow), fogged.
//
// No CPU readback and no per-tree data: the canopy map already says where the crowns are.

#import frame::{frame, reverse_z, apply_fog, sky_irradiance, cloud_sun_shadow, canopy_sun_shadow, terrain_shadow_map, terrain_skyvis_mask, terrain_shadow_samp}

override linear: f32 = 1.0;

struct LeafParams {
    // x dt, y time, z frame (as f32 bits are not needed: a float counter), w slots
    a: vec4<f32>,
    // x radius (m), y leaves per second at reference wind, z wind speed (m/s) at reference sway,
    // w reference sway strength (frame.foliaged.x that counts as "reference wind")
    b: vec4<f32>,
    // heightmap: xy origin, z grid (m per texel), w on (1 when a heightmap is bound)
    hm: vec4<f32>,
    // x hm width, y hm height, z enabled (0 = kill everything), w leaf size (m)
    c: vec4<f32>,
    // LEAFFALL-002: x depth collision on (1 when the scene depth is bound), y thickness band (m)
    d: vec4<f32>,
};

struct Leaf {
    pos: vec4<f32>,  // world xyz, age (s; < 0 = free)
    vel: vec4<f32>,  // world xyz, life (s)
    misc: vec4<f32>, // flutter phase, spin rate, landed (0/1), colour hash
};

@group(1) @binding(0) var<uniform> P: LeafParams;
@group(1) @binding(1) var<storage, read_write> leaves: array<Leaf>;
@group(1) @binding(2) var hm: texture_2d<f32>;
@group(1) @binding(3) var scene_depth: texture_depth_2d;

fn hash(n: u32) -> f32 {
    var x = n;
    x ^= x >> 16u;
    x *= 0x7feb352du;
    x ^= x >> 15u;
    x *= 0x846ca68bu;
    x ^= x >> 16u;
    return f32(x >> 8u) / 16777216.0;
}

fn hm_load(ix: i32, iz: i32) -> f32 {
    let cx = clamp(ix, 0, i32(P.c.x) - 1);
    let cz = clamp(iz, 0, i32(P.c.y) - 1);
    return textureLoad(hm, vec2<i32>(cx, cz), 0).x;
}

// Landscape::SurfaceY (conform.wgsl bare_surface_y): the two-triangle interpolation of one cell.
fn ground_y(xz: vec2<f32>) -> f32 {
    if (P.hm.w < 0.5) {
        return -1.0e6;
    }
    let t = (xz - P.hm.xy) / P.hm.z;
    let base = floor(t);
    let ix = i32(base.x);
    let iz = i32(base.y);
    let f = t - base;
    let y00 = hm_load(ix, iz);
    let y01 = hm_load(ix + 1, iz);
    let y10 = hm_load(ix, iz + 1);
    let y11 = hm_load(ix + 1, iz + 1);
    if (f.x <= 1.0 - f.y) {
        return y00 + (y10 - y00) * f.y + (y01 - y00) * f.x;
    }
    return y10 + (y01 - y11) - (y10 - y11) * f.x - (y01 - y11) * f.y;
}

// The canopy map at world xz: (crown top, cover); cover 0 where there is no crown.
fn canopy_at(xz: vec2<f32>) -> vec2<f32> {
    if (terrain_shadow_map.enabled < 0.5) {
        return vec2<f32>(0.0, 0.0);
    }
    let uv = (xz - terrain_shadow_map.origin) * terrain_shadow_map.inv_span;
    if (uv.x < 0.0 || uv.x > 1.0 || uv.y < 0.0 || uv.y > 1.0) {
        return vec2<f32>(0.0, 0.0);
    }
    let c = textureSampleLevel(terrain_skyvis_mask, terrain_shadow_samp, uv, 0.0);
    if (c.g < -50000.0) {
        return vec2<f32>(0.0, 0.0);
    }
    return vec2<f32>(c.g, c.b);
}


// LEAFFALL-002: collision with whatever the scene depth buffer holds (roofs, walls, vehicles,
// objects). Camera-relative world position of the surface at pixel `px`; w = 0 where there is none.
fn scene_surface(px: vec2<i32>) -> vec4<f32> {
    let dims = textureDimensions(scene_depth);
    let c = clamp(px, vec2<i32>(0), vec2<i32>(dims) - vec2<i32>(1));
    let d = textureLoad(scene_depth, c, 0);
    if (d <= 0.0) {
        return vec4<f32>(0.0);
    }
    let ndc = vec2<f32>((f32(c.x) + 0.5) / f32(dims.x) * 2.0 - 1.0, 1.0 - (f32(c.y) + 0.5) / f32(dims.y) * 2.0);
    let p = frame.inv_view_proj * vec4<f32>(ndc, 1.0 - d, 1.0);
    return vec4<f32>(p.xyz / p.w, 1.0);
}

// Pixel of a camera-relative point; z = 1 when it is on screen and in front of the camera.
fn screen_px(rel: vec3<f32>) -> vec3<i32> {
    let clip = reverse_z(frame.proj * frame.view * vec4<f32>(rel, 1.0));
    if (clip.w <= 1.0e-4) {
        return vec3<i32>(0);
    }
    let ndc = clip.xy / clip.w;
    if (abs(ndc.x) >= 1.0 || abs(ndc.y) >= 1.0) {
        return vec3<i32>(0);
    }
    let dims = vec2<f32>(textureDimensions(scene_depth));
    let px = vec2<i32>(vec2<f32>((ndc.x * 0.5 + 0.5) * dims.x, (0.5 - ndc.y * 0.5) * dims.y));
    return vec3<i32>(px, 1);
}

// How far behind the scene surface a camera-relative point is, along the view ray (m); negative
// when in front; -1e6 when it is off screen or the pixel holds no surface.
fn behind_surface(rel: vec3<f32>) -> f32 {
    let s = screen_px(rel);
    if (s.z == 0) {
        return -1.0e6;
    }
    let surf = scene_surface(s.xy);
    if (surf.w < 0.5) {
        return -1.0e6;
    }
    return length(rel) - length(surf.xyz);
}

// 0 in calm air, 1 at the reference wind, more above it.
fn wind_level() -> f32 {
    return clamp(frame.foliaged.x / max(P.b.w, 1.0e-3), 0.0, 3.0);
}

fn wind_velocity(age: f32, phase: f32) -> vec3<f32> {
    let dir = vec2<f32>(frame.foliaged.z, frame.foliaged.w);
    let gust = 1.0 + 0.6 * frame.foliagee.y + 0.25 * sin(age * 0.7 + phase * 6.28);
    let v = dir * (P.b.z * wind_level() * max(gust, 0.2));
    return vec3<f32>(v.x, 0.0, v.y);
}

@compute @workgroup_size(64)
fn cs_update(@builtin(global_invocation_id) gid: vec3<u32>) {
    let i = gid.x;
    if (i >= u32(P.a.w)) {
        return;
    }
    var l = leaves[i];
    let dt = P.a.x;
    let cam = frame.cam_pos.xyz;
    let seed = i * 9781u + u32(P.a.z) * 6271u;
    if (P.c.z < 0.5) {
        l.pos.w = -1.0;
        leaves[i] = l;
        return;
    }

    if (l.pos.w < 0.0) {
        // A free slot. Leaves come off in proportion to the wind, most of them on the gusts.
        let w = wind_level();
        let gust = max(frame.foliagee.y, 0.0);
        let rate = P.b.y * (0.04 + w * w) * (1.0 + 2.0 * gust);
        let chance = rate * dt / max(P.a.w, 1.0);
        if (hash(seed) >= chance) {
            return;
        }
        let r = P.b.x * sqrt(hash(seed + 1u));
        let a = 6.2831853 * hash(seed + 2u);
        let xz = cam.xz + vec2<f32>(cos(a), sin(a)) * r;
        let crown = canopy_at(xz);
        if (crown.y < 0.25 || hash(seed + 3u) > crown.y) {
            return;
        }
        let ground = ground_y(xz);
        let depth = clamp((crown.x - ground) * 0.5, 1.0, 8.0);
        let y = crown.x - hash(seed + 4u) * depth;
        if (y < ground + 1.0) {
            return;
        }
        l.pos = vec4<f32>(xz.x, y, xz.y, 0.0);
        let wv = wind_velocity(0.0, hash(seed + 5u));
        l.vel = vec4<f32>(wv * 0.5, 9.0 + hash(seed + 6u) * 12.0);
        l.misc = vec4<f32>(hash(seed + 5u), 2.0 + hash(seed + 7u) * 6.0, 0.0, hash(seed + 8u));
        leaves[i] = l;
        return;
    }

    l.pos.w += dt;
    if (l.misc.z < 0.5) {
        // Airborne: drag toward the wind, a terminal fall of under a metre a second, and the
        // tumble -- a sideways swing across the wind on the leaf's own phase.
        let wv = wind_velocity(l.pos.w, l.misc.x);
        let kh = 1.0 - exp(-1.6 * dt);
        let kv = 1.0 - exp(-2.5 * dt);
        let fall = 0.55 + 0.45 * l.misc.w;
        var v = l.vel.xyz;
        v.x += (wv.x - v.x) * kh;
        v.z += (wv.z - v.z) * kh;
        v.y += (-fall - v.y) * kv;
        let dir = normalize(vec3<f32>(frame.foliaged.z, 0.0, frame.foliaged.w) + vec3<f32>(1.0e-4, 0.0, 0.0));
        let side = vec3<f32>(-dir.z, 0.0, dir.x);
        let swing = sin(l.pos.w * (1.6 + l.misc.w) + l.misc.x * 6.28) * 0.9;
        l.pos = vec4<f32>(l.pos.xyz + (v + side * swing + vec3<f32>(0.0, abs(swing) * 0.25, 0.0)) * dt, l.pos.w);
        l.vel = vec4<f32>(v, l.vel.w);
        if (P.d.x > 0.5) {
            // Crossed a surface the camera sees this frame (in front of it a step ago, behind it
            // now, within the band): rest on it if it faces up, else slide down it.
            let rel_new = l.pos.xyz - cam;
            let rel_old = rel_new - (v + side * swing + vec3<f32>(0.0, abs(swing) * 0.25, 0.0)) * dt;
            let behind_new = behind_surface(rel_new);
            let band = P.d.y + length(rel_new - rel_old);
            if (behind_new > 0.0 && behind_new < band && behind_surface(rel_old) <= 0.0) {
                let px = screen_px(rel_new).xy;
                let c0 = scene_surface(px);
                let ex = scene_surface(px + vec2<i32>(1, 0));
                let ey = scene_surface(px + vec2<i32>(0, 1));
                var n = vec3<f32>(0.0, 1.0, 0.0);
                if (ex.w > 0.5 && ey.w > 0.5 && length(ex.xyz - c0.xyz) < 1.0 && length(ey.xyz - c0.xyz) < 1.0) {
                    n = normalize(cross(ey.xyz - c0.xyz, ex.xyz - c0.xyz));
                    if (dot(n, c0.xyz) > 0.0) {
                        n = -n;
                    }
                }
                l.pos = vec4<f32>(cam + c0.xyz + n * 0.03, l.pos.w);
                if (n.y > 0.6) {
                    l.misc.z = 1.0;
                    l.vel = vec4<f32>(0.0, 0.0, 0.0, min(l.vel.w, l.pos.w + 3.0 + 3.0 * l.misc.w));
                } else {
                    let vn = dot(l.vel.xyz, n);
                    l.vel = vec4<f32>(l.vel.xyz - n * min(vn, 0.0), l.vel.w);
                }
            }
        }
        let ground = ground_y(l.pos.xz);
        if (l.pos.y <= ground + 0.02) {
            // landed: it lies on the ground a few seconds more
            l.pos.y = ground + 0.02;
            l.misc.z = 1.0;
            l.vel = vec4<f32>(0.0, 0.0, 0.0, min(l.vel.w, l.pos.w + 3.0 + 3.0 * l.misc.w));
        }
    }
    let far = distance(l.pos.xz, cam.xz) > P.b.x * 1.6;
    if (l.pos.w > l.vel.w || far) {
        l.pos.w = -1.0;
    }
    leaves[i] = l;
}

struct VsOut {
    @builtin(position) clip: vec4<f32>,
    @location(0) uv: vec2<f32>,
    @location(1) rel: vec3<f32>,
    @location(2) normal: vec3<f32>,
    @location(3) albedo: vec3<f32>,
    @location(4) fade: f32,
};

@vertex
fn vs_leaf(@builtin(vertex_index) vid: u32, @builtin(instance_index) iid: u32) -> VsOut {
    var out: VsOut;
    let l = leaves[iid];
    if (l.pos.w < 0.0) {
        out.clip = vec4<f32>(2.0, 2.0, 2.0, 1.0);
        return out;
    }
    let corners = array<vec2<f32>, 6>(vec2(-1.0, -1.0), vec2(1.0, -1.0), vec2(1.0, 1.0),
                                      vec2(-1.0, -1.0), vec2(1.0, 1.0), vec2(-1.0, 1.0));
    let q = corners[vid];
    let size = P.c.w * (0.75 + 0.5 * l.misc.w);
    // the blade's frame: tumbling in the air about a tilted axis, flat on the ground once landed
    let ang = l.pos.w * l.misc.y + l.misc.x * 6.28;
    let tilt = l.misc.x * 6.28;
    var u = vec3<f32>(cos(tilt), 0.0, sin(tilt));
    var v = vec3<f32>(-sin(tilt) * cos(ang), sin(ang), cos(tilt) * cos(ang));
    if (l.misc.z > 0.5) {
        v = vec3<f32>(-sin(tilt), 0.0, cos(tilt));
    }
    v = normalize(v - u * dot(u, v));
    let world = l.pos.xyz + (u * q.x * 0.55 + v * q.y) * size;
    let rel = world - frame.cam_pos.xyz;
    out.clip = reverse_z(frame.proj * frame.view * vec4<f32>(rel, 1.0));
    out.uv = q;
    out.rel = rel;
    out.normal = normalize(cross(u, v));
    // summer greens with a share of yellowed and browned leaves (the ones that come off first)
    let h = l.misc.w;
    let green = vec3<f32>(0.10, 0.17, 0.04);
    let yellow = vec3<f32>(0.32, 0.28, 0.06);
    let brown = vec3<f32>(0.20, 0.11, 0.04);
    out.albedo = select(mix(green, yellow, h * 1.6), mix(yellow, brown, (h - 0.6) * 2.5), h > 0.6);
    // fade in the first half second and out in the last two
    out.fade = clamp(l.pos.w * 2.0, 0.0, 1.0) * clamp((l.vel.w - l.pos.w) * 0.5, 0.0, 1.0);
    return out;
}

@fragment
fn fs_leaf(in: VsOut, @builtin(front_facing) front: bool) -> @location(0) vec4<f32> {
    // leaf blade: wide in the lower middle, pointed at the tip, a short stalk below
    let y = in.uv.y;
    let width = 0.95 * sqrt(max(1.0 - y * y, 0.0)) * (1.0 - 0.35 * y);
    if (abs(in.uv.x) > width) {
        discard;
    }
    // dithered fade (no blending: the leaves write no depth and need no sort)
    let cell = vec2<u32>(in.clip.xy);
    let dither = hash(cell.x * 1973u + cell.y * 9277u);
    if (dither > in.fade) {
        discard;
    }
    let world = in.rel + frame.cam_pos.xyz;
    var n = select(-in.normal, in.normal, front);
    let to_sun = -frame.sun_dir_world.xyz;
    let ndl = max(dot(n, to_sun), 0.0);
    // thin tissue: light through the blade from behind
    let through = max(-dot(n, to_sun), 0.0) * 0.45;
    let shadow = cloud_sun_shadow(world.xz) * canopy_sun_shadow(world);
    var albedo = in.albedo;
    // the midrib
    albedo *= 1.0 - 0.25 * (1.0 - smoothstep(0.0, 0.08, abs(in.uv.x)));
    var rgb: vec3<f32>;
    if (linear > 0.5 && frame.sun_diffuse.w > 0.5) {
        let sky = sky_irradiance(n) * frame.sun_ambient.w;
        rgb = albedo * (sky + frame.sun_diffuse.rgb * 3.14159265 * (ndl + through) * shadow);
    } else {
        rgb = albedo * (frame.sun_ambient.rgb + frame.sun_diffuse.rgb * (ndl + through) * shadow);
    }
    return vec4<f32>(apply_fog(rgb, in.rel), 1.0);
}

// The upscalers' reactive (history-control) mask: the leaves have no motion vectors, so where a
// leaf is, the temporal upscaler must trust the current frame (as for water spray and fire).
@fragment
fn fs_leaf_mask(in: VsOut) -> @location(0) vec4<f32> {
    let y = in.uv.y;
    let width = 0.95 * sqrt(max(1.0 - y * y, 0.0)) * (1.0 - 0.35 * y);
    if (abs(in.uv.x) > width || in.fade <= 0.0) {
        discard;
    }
    return vec4<f32>(1.0, 0.0, 0.0, 1.0);
}