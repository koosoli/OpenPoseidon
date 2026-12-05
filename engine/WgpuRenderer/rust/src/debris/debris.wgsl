// IMPACT-001 -- chips, splinters and sparks knocked out of a surface by a round or a blast
// (debris/mod.rs). One storage ring of SLOTS pieces, simulated and drawn on the GPU:
//   * The CPU writes new pieces into the ring (mod.rs expands each WgrDebrisBurst: size by a power
//     law -- many fine chips, few big ones -- launch velocity out of the surface and along the
//     ricochet, the surface's own colour, a shape per material).
//   * cs_update (one thread per slot): gravity and a drag that grows as the piece shrinks; it
//     bounces off whatever the scene depth holds (walls, floors, vehicles) and off the terrain,
//     loses speed and spin on every contact, comes to rest on anything that faces up, lies there
//     and fades out at the end of its life.
//   * vs_chip / fs_chip: an irregular eight-faced solid per piece (24 vertices), its six tips
//     pulled in and out by the piece's own hash and squashed into flakes (plaster, tiles) or drawn
//     out into splinters (wood); flat-shaded with the sun (cascade shadow, cloud shadow), the sky
//     dimmed indoors, and a hot glow that cools in a few tenths of a second (sparks off metal and
//     the hot fragments of a blast).
//
// Opaque with a dithered fade: no blending, no sort, depth tested against the scene and written
// by none (the pieces are centimetres across). Free slots collapse off screen in the vertex shader.

#import frame::{frame, reverse_z, apply_fog, sky_irradiance, cloud_sun_shadow, interior_sky_ao}
#import shadow::{shadow_strength_cheap}

override linear: f32 = 1.0;
// WGR_DEBRIS_DEBUG=1: r = the CSM shadow strength, g = n.l, b = cascades on (a diagnosis view)
override debug_view: f32 = 0.0;
// SPARK-VIS (debris/mod.rs spark_vis; WGR_SPARK_VIS / WGR_DUDEX_VFX, 0 by default): MrDudeX's spark look
override spark_vis: f32 = 0.0;

struct DebrisParams {
    // x dt, y time, z frame counter, w slots
    a: vec4<f32>,
    // heightmap: xy origin, z grid (m per texel), w on
    hm: vec4<f32>,
    // x hm width, y hm height, z depth collision on, w draw distance (m)
    c: vec4<f32>,
    // x gravity (m/s^2), y rest speed (m/s), z fade seconds, w glow gain
    d: vec4<f32>,
    // P0-4 (force-field-vfx-threejs sparks.js, MIT, (c) 2026 lejrimostfa, ideas ported): x spark-colour gain (0: the
    // SPARK-P1 white-yellow head), y the blast air's rise (m/s, 0: none), zw unused
    e: vec4<f32>,
};

struct Piece {
    pos: vec4<f32>,   // world xyz, age (s; < 0 = free)
    vel: vec4<f32>,   // world xyz, life (s)
    rot: vec4<f32>,   // spin axis xyz (unit), angle (rad)
    look: vec4<f32>,  // linear albedo rgb, size (m: the largest half-extent)
    shape: vec4<f32>, // x spin rate (rad/s), y elongation, z flatness, w hash
    state: vec4<f32>, // x resting (0/1), y glow at birth, z restitution, w friction
};

@group(1) @binding(0) var<uniform> P: DebrisParams;
@group(1) @binding(1) var<storage, read_write> pieces: array<Piece>;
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

// Landscape::SurfaceY, as leaf_fall.wgsl.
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

// The surface normal at a pixel from the depth around it (camera-relative positions); up when the
// neighbours are not on the same surface.
fn surface_normal(px: vec2<i32>, c0: vec3<f32>) -> vec3<f32> {
    let ex = scene_surface(px + vec2<i32>(1, 0));
    let ey = scene_surface(px + vec2<i32>(0, 1));
    var n = vec3<f32>(0.0, 1.0, 0.0);
    if (ex.w > 0.5 && ey.w > 0.5 && length(ex.xyz - c0) < 0.5 && length(ey.xyz - c0) < 0.5) {
        n = normalize(cross(ey.xyz - c0, ex.xyz - c0));
        if (dot(n, c0) > 0.0) {
            n = -n;
        }
    }
    return n;
}

// A contact: the normal part of the velocity reflected and cut by the restitution, the tangential
// part cut by the friction, the spin slowed.
fn bounce(p: ptr<function, Piece>, n: vec3<f32>) {
    let v = (*p).vel.xyz;
    let vn = dot(v, n);
    if (vn >= 0.0) {
        return;
    }
    let vt = v - n * vn;
    let e = (*p).state.z;
    let mu = (*p).state.w;
    var out = vt * (1.0 - mu) - n * vn * e;
    // the rest of the energy goes into the tumble, which a rough contact also brakes
    (*p).shape.x *= 0.55;
    if (length(out) < P.d.y && n.y > 0.55) {
        // too slow to bounce again on something it can lie on: it settles (a spark lies glowing)
        out = vec3<f32>(0.0);
        (*p).state.x = select(1.0, 3.5, (*p).state.x > 2.5);
        (*p).shape.x = 0.0;
    }
    (*p).vel = vec4<f32>(out, (*p).vel.w);
}

@compute @workgroup_size(64)
fn cs_update(@builtin(global_invocation_id) gid: vec3<u32>) {
    let i = gid.x;
    if (i >= u32(P.a.w)) {
        return;
    }
    var p = pieces[i];
    if (p.pos.w < 0.0) {
        return;
    }
    let dt = P.a.x;
    let cam = frame.cam_pos.xyz;
    p.pos.w += dt;
    if (p.state.x > 1.5 && p.state.x < 2.5) {
        // DUST-001: a ball of dust. It is thrown out of the hit and stopped by the air within a
        // few tenths of a second (shape.y, 1/s), then sinks slowly and goes with the wind; it
        // spreads on the ground instead of passing through it.
        let k = p.shape.y;
        var v = p.vel.xyz * exp(-k * dt);
        let settle = smoothstep(0.25, 1.0, p.pos.w);
        let wind_dir = frame.foliaged.zw;
        let wl = length(wind_dir);
        let wind = select(vec2<f32>(0.0), wind_dir / max(wl, 1.0e-4), wl > 1.0e-4) * 0.35;
        let pull = 1.0 - exp(-0.9 * dt * settle);
        v = vec3<f32>(mix(v.x, wind.x, pull), mix(v.y, -p.shape.z, pull), mix(v.z, wind.y, pull));
        p.pos = vec4<f32>(p.pos.xyz + v * dt, p.pos.w);
        let ground = ground_y(p.pos.xz);
        let r = p.look.w * (1.0 + p.shape.x * (1.0 - exp(-4.0 * p.pos.w)));
        if (p.pos.y < ground + r * 0.55) {
            p.pos.y = ground + r * 0.55;
            v.y = max(v.y, 0.0);
        }
        p.vel = vec4<f32>(v, p.vel.w);
        if (p.pos.w > p.vel.w || distance(p.pos.xyz, cam) > P.c.w * 1.5) {
            p.pos.w = -1.0;
        }
        pieces[i] = p;
        return;
    }
    // SPARK-STREAK: a flying spark (state.x 3) flies like a chip; one at rest (3.5) lies glowing
    let streak = p.state.x > 2.5;
    if (p.state.x < 0.5 || (streak && p.state.x < 3.25)) {
        // Airborne. Drag on a chip of size s goes as 1/s (area over mass): a dust-sized chip
        // stops in a metre, a fist-sized one flies on. A spark is a speck of burning metal or
        // grit: little drag, it arcs down under gravity like the reference's (RedefineFX rocket).
        var k = clamp(0.012 / max(p.look.w, 0.002), 0.02, 4.0);
        var g_share = 1.0;
        if (streak) {
            // SPARK-P1 (course 3.1): drag 0.75-1.25 for embers, a little more for an impact's sparks; a
            // spark's own share of gravity (shape.y) and a curl force (shape.z, m/s^2) so it does not
            // fall straight
            k = select(1.4, 1.0, p.rot.x > 0.5);
            g_share = p.shape.y;
        }
        var v = p.vel.xyz * exp(-k * dt);
        v.y -= P.d.x * g_share * dt;
        if (streak) {
            let h = p.shape.w * 37.0;
            let q = p.pos.xyz * 1.3 + vec3<f32>(h, h * 1.7, h * 2.3) + P.a.y * vec3<f32>(0.9, 1.3, 1.1);
            // a cheap solenoidal swirl: the curl of three sine waves, about a metre across
            let curl = vec3<f32>(cos(q.y) - sin(q.z), cos(q.z) - sin(q.x), cos(q.x) - sin(q.y));
            v += curl * (0.5 * p.shape.z * dt);
            // P0-4 part 2 (force-field sparks.js: a spark rides the gas, v -> air at 1.6/s): no gas field is bound
            // here, so the air is the blast's own -- a hot column rising at P.e.y m/s that dies away over a second
            // or so, swirling -- and an ember is carried up with it before it arcs down
            if (P.e.y > 0.0 && p.rot.x > 0.5) {
                let air = vec3<f32>(0.0, P.e.y * exp(-p.pos.w / 1.2), 0.0) + curl * (0.35 * P.e.y * exp(-p.pos.w / 1.2));
                v = mix(v, air, 1.0 - exp(-1.6 * dt));
            }
        }
        let step = v * dt;
        let old_pos = p.pos.xyz;
        p.pos = vec4<f32>(p.pos.xyz + step, p.pos.w);
        p.vel = vec4<f32>(v, p.vel.w);
        p.rot.w += p.shape.x * dt;
        if (P.c.z > 0.5) {
            // Crossed a surface the camera sees (in front of it a step ago, behind it now, within
            // a band of the step's length): put it back on the surface and bounce.
            let rel_new = p.pos.xyz - cam;
            let rel_old = old_pos - cam;
            let behind_new = behind_surface(rel_new);
            let band = 0.05 + length(step) * 1.5;
            if (behind_new > 0.0 && behind_new < band && behind_surface(rel_old) <= 0.0) {
                let px = screen_px(rel_new).xy;
                let c0 = scene_surface(px);
                if (c0.w > 0.5) {
                    let n = surface_normal(px, c0.xyz);
                    p.pos = vec4<f32>(cam + c0.xyz + n * max(p.look.w * 0.5, 0.004), p.pos.w);
                    bounce(&p, n);
                }
            }
        }
        let ground = ground_y(p.pos.xz);
        let lift = max(p.look.w * 0.45, 0.003);
        if (p.pos.y <= ground + lift) {
            p.pos.y = ground + lift;
            bounce(&p, vec3<f32>(0.0, 1.0, 0.0));
        }
        if (p.pos.y < ground - 3.0) {
            p.pos.w = -1.0;
        }
    }
    if (p.pos.w > p.vel.w || distance(p.pos.xyz, cam) > P.c.w * 1.5) {
        p.pos.w = -1.0;
    }
    pieces[i] = p;
}

struct VsOut {
    @builtin(position) clip: vec4<f32>,
    @location(0) rel: vec3<f32>,
    @location(1) @interpolate(flat) normal: vec3<f32>,
    @location(2) @interpolate(flat) albedo: vec3<f32>,
    @location(3) @interpolate(flat) misc: vec2<f32>, // x fade, y glow
};

fn rotate(v: vec3<f32>, axis: vec3<f32>, angle: f32) -> vec3<f32> {
    let c = cos(angle);
    let s = sin(angle);
    return v * c + cross(axis, v) * s + axis * dot(axis, v) * (1.0 - c);
}

// The six tips of the piece in its own frame: +x, -x, +y, -y, +z, -z, each pulled in or out by the
// piece's hash; y squashed by the flatness (flakes), x drawn out by the elongation (splinters).
fn tip(k: u32, h: u32, elong: f32, flat: f32) -> vec3<f32> {
    let r = 0.45 + 0.55 * hash(h * 7u + k * 131u);
    switch k {
        case 0u: { return vec3<f32>(r * elong, 0.0, 0.0); }
        case 1u: { return vec3<f32>(-r * elong, 0.0, 0.0); }
        case 2u: { return vec3<f32>(0.0, r * flat, 0.0); }
        case 3u: { return vec3<f32>(0.0, -r * flat, 0.0); }
        case 4u: { return vec3<f32>(0.0, 0.0, r); }
        default: { return vec3<f32>(0.0, 0.0, -r); }
    }
}

@vertex
fn vs_chip(@builtin(vertex_index) vid: u32, @builtin(instance_index) iid: u32) -> VsOut {
    var out: VsOut;
    let p = pieces[iid];
    let rel_c = p.pos.xyz - frame.cam_pos.xyz;
    // SPARK-VIS (r50): a spark is a few millimetres wide -- under half a pixel from 14 m, and a
    // triangle that thin covers no pixel centre, so the rasteriser drew nothing at all. A glowing
    // piece is never drawn thinner than about a pixel and a half.
    let size = select(p.look.w, max(p.look.w, length(rel_c) * 0.0012), p.state.y > 0.0 && spark_vis > 0.5);
    // free, or too far to be more than a pixel
    if (p.pos.w < 0.0 || p.state.x > 1.5 || length(rel_c) > P.c.w || size < length(rel_c) * 0.0004) {
        out.clip = vec4<f32>(2.0, 2.0, 2.0, 1.0);
        return out;
    }
    // eight faces, three tips each, every face sharing the +z or -z tip
    let faces = array<vec3<u32>, 8>(vec3(0u, 2u, 4u), vec3(2u, 1u, 4u), vec3(1u, 3u, 4u), vec3(3u, 0u, 4u),
                                    vec3(2u, 0u, 5u), vec3(1u, 2u, 5u), vec3(3u, 1u, 5u), vec3(0u, 3u, 5u));
    let face = faces[vid / 3u];
    let h = u32(p.shape.w * 16777216.0);
    let elong = p.shape.y;
    let flat = p.shape.z;
    let a = tip(face.x, h, elong, flat);
    let b = tip(face.y, h, elong, flat);
    let c = tip(face.z, h, elong, flat);
    let corner = select(select(c, b, vid % 3u == 1u), a, vid % 3u == 0u);
    var n = normalize(cross(b - a, c - a));
    if (dot(n, a + b + c) < 0.0) {
        n = -n;
    }
    let axis = normalize(p.rot.xyz + vec3<f32>(1.0e-5, 0.0, 0.0));
    let local = rotate(corner * size, axis, p.rot.w);
    let rel = rel_c + local;
    out.normal = rotate(n, axis, p.rot.w);
    // IMPACT-003 (r7 diagnosis view, 2026-11-11): the pieces write no depth and draw both sides, so the
    // far faces painted over the near ones in no particular order -- and a far face is turned away from
    // the camera, and with the sun behind the camera away from the sun too: every resting chip read n.l
    // 0 and showed only the sky's light. The piece is convex, so its back faces are simply dropped.
    let face_c = rel_c + rotate((a + b + c) * (size / 3.0), axis, p.rot.w);
    if (dot(out.normal, face_c) > 0.0) {
        out.clip = vec4<f32>(2.0, 2.0, 2.0, 1.0);
        return out;
    }
    out.clip = reverse_z(frame.proj * frame.view * vec4<f32>(rel, 1.0));
    out.rel = rel;
    // a little colour per piece: the fractured inside of a wall is paler than its painted face
    let shade = 0.8 + 0.4 * hash(h + 17u);
    out.albedo = p.look.rgb * shade;
    // SPARK-VIS (MrDudeX, 2026-11-19; owner: "die Funken sind nicht zu sehen oder viel zu schwach"):
    // a piece fades over its last P.d.z = 2 s, and a spark lives 0.4 s -- so it was born 80-90 % faded,
    // and the fade is a dither: nine of ten of a spark's few pixels were thrown away from its first
    // frame. A glowing piece fades over its last third instead, and the hotter it is born the slower
    // it cools (born at 8, a blast's spark keeps a third of its glow after half a second).
    let hot0 = p.state.y;
    let fade_len = select(P.d.z, max(0.05, p.vel.w * 0.35), hot0 > 0.0 && spark_vis > 0.5);
    let fade = clamp(p.pos.w * 20.0, 0.0, 1.0) * clamp((p.vel.w - p.pos.w) / max(fade_len, 0.05), 0.0, 1.0);
    // a hot fragment glows white-orange and cools within a few tenths of a second
    let glow = hot0 * exp(-p.pos.w * 7.0 / select(1.0, 1.0 + 0.25 * hot0, spark_vis > 0.5));
    out.misc = vec2<f32>(fade, glow);
    return out;
}

@fragment
fn fs_chip(in: VsOut) -> @location(0) vec4<f32> {
    let cell = vec2<u32>(in.clip.xy);
    if (hash(cell.x * 1973u + cell.y * 9277u) > in.misc.x) {
        discard;
    }
    let n = normalize(in.normal);
    let world = in.rel + frame.cam_pos.xyz;
    // IMPACT-003 (r6 diagnosis view, 2026-11-11): n.l read 0 on every piece, sunlit or not, while the
    // CSM lookup was right -- the pieces got sky light only, as pale in the house's shadow as on the
    // sunlit sand. The shadow block's sun direction is the one the cascades are built from; take it
    // when the frame's own is unset.
    let frame_sun = -frame.sun_dir_world.xyz;
    let to_sun = select(frame_sun, -frame.shadow.sun_dir.xyz, dot(frame_sun, frame_sun) < 0.25);
    let ndl = max(dot(n, to_sun), 0.0);
    let csm = shadow_strength_cheap(in.rel, n);
    if (debug_view > 0.5) {
        // r the CSM shadow, g n.l, b the frame's sun direction is set
        return vec4<f32>(csm, ndl, select(0.0, 1.0, dot(frame_sun, frame_sun) > 0.25), 1.0);
    }
    let lit = (1.0 - csm) * cloud_sun_shadow(world.xz);
    let ao = interior_sky_ao(world, n);
    var rgb: vec3<f32>;
    if (linear > 0.5 && frame.sun_diffuse.w > 0.5) {
        let sky = sky_irradiance(n) * frame.sun_ambient.w * ao;
        rgb = in.albedo * (sky + frame.sun_diffuse.rgb * 3.14159265 * ndl * lit);
    } else {
        rgb = in.albedo * (frame.sun_ambient.rgb * ao + frame.sun_diffuse.rgb * ndl * lit);
    }
    // black body-ish: white-yellow when fresh, deep orange as it cools
    let g = in.misc.y;
    if (g > 0.001) {
        let hot = mix(vec3<f32>(1.0, 0.32, 0.06), vec3<f32>(1.0, 0.85, 0.55), clamp(g, 0.0, 1.0));
        rgb += hot * g * P.d.w;
    }
    return vec4<f32>(apply_fog(rgb, in.rel), 1.0);
}

// The upscalers' reactive mask: the pieces write no motion vectors.
@fragment
fn fs_chip_mask(in: VsOut) -> @location(0) vec4<f32> {
    if (in.misc.x <= 0.0) {
        discard;
    }
    return vec4<f32>(1.0, 0.0, 0.0, 1.0);
}

// ---------------------------------------------------------------------------------------------
// DUST-001 -- the dust a hit throws out of a wall (reference: RedefineFX "bullet hit" clip, frame by
// frame, claude/vfx-referenz-analyse.md). What reads in the reference is not the chips but a
// pale, almost solid, cauliflower-like bush of dust: fingers of balls radiating out of the hit,
// modelled by the sun, dark in its core, 0.35 m across after a tenth of a second and about a metre
// after half, then sinking and drifting for three seconds.
//
// Each ball is one slot of the ring (state.x = 2), drawn as a sphere impostor: a camera-facing
// quad, the sphere's own normal and DEPTH per fragment. Opaque with a dither and depth written, so
// the balls cut into each other and into the wall like solid lumps -- which is exactly what gives
// the bush its form -- and need no blending and no sort. Lit like everything else (sun with the
// cascade and cloud shadows, sky), plus the bush's own shadow: balls on the far side of the hit
// from the sun and balls deep in the core are darker.
//   pos xyz/age, vel xyz/life, rot = the hit (world xyz) and the bush's final radius,
//   look = albedo and the ball's first radius, shape = growth, drag, sink speed, hash.

struct PuffOut {
    @builtin(position) clip: vec4<f32>,
    @location(0) uv: vec2<f32>,
    @location(1) @interpolate(flat) centre: vec3<f32>, // camera-relative
    @location(2) @interpolate(flat) albedo: vec3<f32>,
    @location(3) @interpolate(flat) misc: vec4<f32>,   // radius, fade, hash, age
    @location(4) @interpolate(flat) origin: vec4<f32>, // the hit, camera-relative; w the bush's radius now
};

fn puff_basis(centre: vec3<f32>) -> mat3x3<f32> {
    let to_cam = normalize(-centre);
    var right = cross(vec3<f32>(0.0, 1.0, 0.0), to_cam);
    if (dot(right, right) < 1.0e-6) {
        right = vec3<f32>(1.0, 0.0, 0.0);
    }
    right = normalize(right);
    let up = cross(to_cam, right);
    return mat3x3<f32>(right, up, to_cam);
}

@vertex
fn vs_puff(@builtin(vertex_index) vid: u32, @builtin(instance_index) iid: u32) -> PuffOut {
    var out: PuffOut;
    let p = pieces[iid];
    let centre = p.pos.xyz - frame.cam_pos.xyz;
    let dist = length(centre);
    let age = p.pos.w;
    let r = p.look.w * (1.0 + p.shape.x * (1.0 - exp(-4.0 * age))) * (1.0 + 0.22 * age);
    // free, not dust, too far to be a pixel, or the camera is inside it
    if (age < 0.0 || abs(p.state.x - 2.0) > 0.5 || dist > P.c.w || r < dist * 0.0006 || dist < r * 1.2) {
        out.clip = vec4<f32>(2.0, 2.0, 2.0, 1.0);
        return out;
    }
    let corners = array<vec2<f32>, 6>(vec2(-1.0, -1.0), vec2(1.0, -1.0), vec2(1.0, 1.0),
                                      vec2(-1.0, -1.0), vec2(1.0, 1.0), vec2(-1.0, 1.0));
    let uv = corners[vid % 6u];
    let b = puff_basis(centre);
    // the quad stands on the sphere's near pole, so its depth never hides what is in front of the ball
    let rel = centre + (b[0] * uv.x + b[1] * uv.y) * r + b[2] * r;
    out.clip = reverse_z(frame.proj * frame.view * vec4<f32>(rel, 1.0));
    out.uv = uv;
    out.centre = centre;
    out.albedo = p.look.rgb;
    let life = p.vel.w;
    // solid for the first half of its life (the reference's fresh bush is opaque), then thinning out
    let fade = clamp(age * 40.0, 0.0, 1.0) * (1.0 - smoothstep(0.35 * life, life, age));
    out.misc = vec4<f32>(r, fade, p.shape.w, age);
    let bush = max(p.rot.w * (1.0 - exp(-p.shape.y * age)), 0.06) + r;
    out.origin = vec4<f32>(p.rot.xyz - frame.cam_pos.xyz, bush);
    return out;
}

struct PuffSurface {
    n: vec3<f32>,  // which way the surface faces, in the ball's own frame (z towards the eye)
    z: f32,        // how far it stands towards the eye, in radii
    inside: bool,
};

// Smooth noise over the plane, 0 to 1, for roughening a ball.
fn puff_noise(p: vec2<f32>, seed: u32) -> f32 {
    let cell = floor(p);
    let f = p - cell;
    let u = f * f * (3.0 - 2.0 * f);
    let i = vec2<u32>(vec2<i32>(cell) + vec2<i32>(64));
    let a = hash(seed + i.x + i.y * 131u);
    let b = hash(seed + i.x + 1u + i.y * 131u);
    let c = hash(seed + i.x + (i.y + 1u) * 131u);
    let d = hash(seed + i.x + 1u + (i.y + 1u) * 131u);
    return mix(mix(a, b, u.x), mix(c, d, u.x), u.y);
}

// The ball's surface: not one sphere but a clump, a middle ball with seven smaller ones grown out
// of it (a few large, more small, each ball's placed its own way), blended where they meet and
// roughened at two scales. DUST-004, 2026-11-11: plain spheres with a scalloped rim read as
// snowballs (r10); this is the shape the Solstice puffs use, where it reads as billowing dust.
fn puff_surface(uv: vec2<f32>, h: f32) -> PuffSurface {
    var s: PuffSurface;
    let core = 0.66;
    var height = -1.0;
    var normal = vec3<f32>(0.0, 0.0, 1.0);
    let inside = core * core - dot(uv, uv);
    if (inside > 0.0) {
        height = sqrt(inside);
        normal = vec3<f32>(uv, height) / core;
    }
    let seed = u32(h * 65521.0);
    for (var i = 0u; i < 7u; i = i + 1u) {
        let r0 = hash(seed + i * 3u + 11u);
        let r1 = hash(seed + i * 3u + 12u);
        let r2 = hash(seed + i * 3u + 13u);
        let around = 6.2831853 * (f32(i) + r0) / 7.0;
        let radius = mix(0.2, 0.5, r2 * r2) * 0.88;
        let out_by = min(core * (0.5 + 0.55 * r1), 1.0 - radius);
        let centre = vec2<f32>(cos(around), sin(around)) * out_by;
        let lift = sqrt(max(core * core - dot(centre, centre), 0.0)) * 0.7;
        let d = uv - centre;
        let within = radius * radius - dot(d, d);
        if (within > 0.0) {
            let hh = sqrt(within);
            let over = clamp(0.5 + 0.5 * (lift + hh - height) / 0.16, 0.0, 1.0);
            height = mix(height, lift + hh, over) + 0.16 * over * (1.0 - over);
            normal = mix(normal, vec3<f32>(d, hh) / radius, over);
        }
    }
    s.inside = height > 0.0;
    if (s.inside) {
        let coarse = vec2<f32>(puff_noise(uv * 3.7, seed), puff_noise(uv * 3.7, seed + 977u)) - vec2<f32>(0.5);
        let fine = vec2<f32>(puff_noise(uv * 9.1, seed + 31u), puff_noise(uv * 9.1, seed + 613u)) - vec2<f32>(0.5);
        normal = normalize(normal + vec3<f32>((coarse + fine * 0.55) * 1.1, 0.0));
        height = max(height + (coarse.x + fine.y * 0.5) * 0.15, 0.001);
    }
    s.n = normal;
    s.z = height;
    return s;
}

struct PuffFrag {
    @location(0) color: vec4<f32>,
    @builtin(frag_depth) depth: f32,
};

@fragment
fn fs_puff(in: PuffOut) -> PuffFrag {
    var out: PuffFrag;
    let r = in.misc.x;
    let h = in.misc.z;
    let s = puff_surface(in.uv, h);
    if (!s.inside) {
        discard;
    }
    // Solid, with only a narrow soft rim; the whole ball thins as it ages. The dither is
    // interleaved gradient noise shifted every frame (r8n, 2026-11-11: a fixed hash showed as
    // coarse grain on a ball seen from 6 m), so the temporal resolve averages it into a real
    // translucency once the ball has slowed down (fs_puff_mask keeps only the young ones reactive).
    // Fresh, the ball is a solid lump with a narrow rim; as it ages the rim widens until the whole
    // ball is a soft wisp (reference: the bush is crisp for half a second, then turns to haze).
    let rim = mix(0.2, 0.95, smoothstep(0.35, 1.6, in.misc.w));
    let alpha = in.misc.y * smoothstep(0.02, rim, s.z);
    let ign_xy = in.clip.xy + vec2<f32>(5.588238, 5.588238) * f32(u32(P.a.z) % 64u) + vec2<f32>(h * 37.0, h * 91.0);
    let ign = fract(52.9829189 * fract(dot(ign_xy, vec2<f32>(0.06711056, 0.00583715))));
    if (ign >= alpha) {
        discard;
    }
    let b = puff_basis(in.centre);
    let n = normalize(b[0] * s.n.x + b[1] * s.n.y + b[2] * s.n.z);
    let rel = in.centre + (b[0] * in.uv.x + b[1] * in.uv.y + b[2] * s.z) * r;
    // between the clump's balls less of the sky is seen (their rims are where they meet)
    let bump = s.n.z * 2.0 - 1.0;
    let clip = reverse_z(frame.proj * frame.view * vec4<f32>(rel, 1.0));
    out.depth = clamp(clip.z / clip.w, 0.0, 1.0);
    let world = rel + frame.cam_pos.xyz;
    let frame_sun = -frame.sun_dir_world.xyz;
    let to_sun = select(frame_sun, -frame.shadow.sun_dir.xyz, dot(frame_sun, frame_sun) < 0.25);
    // dust scatters: the sun wraps round the ball instead of cutting off at its terminator
    let ndl = clamp(dot(n, to_sun) * 0.6 + 0.4, 0.0, 1.0);
    let lit = (1.0 - shadow_strength_cheap(rel, to_sun)) * cloud_sun_shadow(world.xz);
    // the bush's own shadow: by how far behind the hit the point lies along the sun's ray, and
    // by how deep in the core it is
    let from_hit = rel - in.origin.xyz;
    let bush = max(in.origin.w, 0.05);
    let self_sun = mix(0.2, 1.0, smoothstep(-0.8, 0.5, dot(from_hit, to_sun) / bush));
    let core = mix(0.42, 1.0, smoothstep(0.15, 0.85, length(from_hit) / bush));
    // the bush also hides the sky from its own lower half, and a crease sees less of it than a crest
    let under = mix(0.6, 1.0, smoothstep(-0.6, 0.6, from_hit.y / bush));
    let ao = interior_sky_ao(world, n) * core * under * (0.78 + 0.22 * bump);
    var rgb: vec3<f32>;
    if (linear > 0.5 && frame.sun_diffuse.w > 0.5) {
        // Dust scatters light many times inside itself: the sky's blue from above and the ground's
        // bounce from below mix (r8: a shaded bush came out blue on top and yellow underneath).
        let up = vec3<f32>(0.0, 1.0, 0.0);
        // r9: still yellow in the shade of the house (the sand's bounce): less of the ground, and
        // half of what colour is left taken out -- pulverised masonry in shade is a neutral pale grey.
        let mixed = sky_irradiance(up) * 0.8 + sky_irradiance(-up) * 0.2;
        var amb = mix(sky_irradiance(n), mixed, 0.65);
        amb = mix(amb, vec3<f32>(dot(amb, vec3<f32>(0.2126, 0.7152, 0.0722))), 0.5);
        let sky = amb * frame.sun_ambient.w * ao;
        rgb = in.albedo * (sky + frame.sun_diffuse.rgb * 3.14159265 * ndl * lit * self_sun);
    } else {
        rgb = in.albedo * (frame.sun_ambient.rgb * ao + frame.sun_diffuse.rgb * ndl * lit * self_sun);
    }
    if (debug_view > 0.5) {
        rgb = vec3<f32>(1.0 - lit, ndl, self_sun);
    }
    out.color = vec4<f32>(apply_fog(rgb, rel), 1.0);
    return out;
}

@fragment
fn fs_puff_mask(in: PuffOut) -> @location(0) vec4<f32> {
    // only while it is thrown out (no motion vectors); a slow ball is left to the temporal resolve
    let s = puff_surface(in.uv, in.misc.z);
    if (!s.inside || in.misc.y <= 0.0 || in.misc.w > 0.35) {
        discard;
    }
    return vec4<f32>(1.0, 0.0, 0.0, 1.0);
}

// ---------------------------------------------------------------------------------------------
// SPARK-STREAK (MrDudeX, 2026-11-21; owner: "es sieht aus wie sehr grobe Polygon Stücke"). The
// reference (RedefineFX rocket launcher, frame by frame) shows sparks as hair-thin glowing lines:
// each one the path its speck of hot metal or grit covers while the shutter is open, white-yellow
// as it leaves the blast, orange as it cools, arcing down and lying on the ground as a red dot
// that goes dark. So a spark (state.x 3 in flight, 3.5 at rest) is no longer a solid but a
// camera-facing ribbon from where it was a shutter time ago to where it is, never thinner than a
// pixel and a bit, its light ADDED to the scene (it is a light source, not a surface): no
// lighting, no sort, depth tested, no depth written.

struct StreakOut {
    @builtin(position) clip: vec4<f32>,
    @location(0) across: f32,                             // -1..1 across the ribbon
    @location(1) @interpolate(flat) light: vec3<f32>,     // the head's colour times the brightness
    @location(2) rel: vec3<f32>,                          // camera-relative, for the fog
    @location(3) along: f32,                              // 0 at the tail, 1 at the head
    @location(4) @interpolate(flat) tail: vec3<f32>,      // the tail's colour times the brightness
};

// black body-ish: white-yellow when fresh, orange, then deep red as it cools
fn spark_colour(g: f32) -> vec3<f32> {
    let t = clamp(g, 0.0, 1.0);
    let deep = vec3<f32>(1.0, 0.18, 0.03);
    let orange = vec3<f32>(1.0, 0.45, 0.1);
    let white = vec3<f32>(1.0, 0.9, 0.7);
    return select(mix(orange, white, (t - 0.5) * 2.0), mix(deep, orange, t * 2.0), t < 0.5);
}

@vertex
fn vs_streak(@builtin(vertex_index) vid: u32, @builtin(instance_index) iid: u32) -> StreakOut {
    var out: StreakOut;
    let p = pieces[iid];
    let head = p.pos.xyz - frame.cam_pos.xyz;
    let dist = length(head);
    if (p.pos.w < 0.0 || p.state.x < 2.5 || dist > P.c.w || dist < 0.05) {
        out.clip = vec4<f32>(2.0, 2.0, 2.0, 1.0);
        return out;
    }
    // SPARK-P1 (course 3.1): an ember stays at full brightness until about 88 % of its life -- in flight
    // and lying on the ground -- then goes out; an impact's spark is dim and gone by the middle of its life
    let hot0 = max(p.state.y, 0.5);
    let age = p.pos.w;
    let ember = p.rot.x > 0.5;
    let f = age / max(p.vel.w, 0.05);
    var g = hot0 * (1.0 - smoothstep(0.86, 0.97, f));
    if (!ember) {
        g = hot0 * 0.35 * clamp(1.0 - f * 2.0, 0.0, 1.0);
    }
    let fade = clamp(age * 60.0, 0.0, 1.0) * select(0.0, 1.0, f < 1.0);
    // a world-space pixel at this distance, for 1080 lines (r71: the scene depth and the fog are not bound
    // for the vertex stage -- the pipeline was invalid and every frame came out black)
    let pixel = 2.0 * dist / (max(frame.proj[1][1], 0.1) * 1080.0);
    // the shutter: 1/40 s of travel (as the reference's motion blur), at most 0.5 m long
    var tail_v = p.vel.xyz * (1.0 / 40.0);
    let tl = length(tail_v);
    if (tl > 0.5) {
        tail_v *= 0.5 / tl;
    }
    // (an ember shrinks only once it lies on the ground, towards its end)
    let shrink = select(1.0, 1.0 - 0.5 * smoothstep(0.5, 0.95, f), p.state.x > 3.25);
    let half_w = max(p.look.w * 0.5 * shrink, pixel * 0.65);
    let to_cam = -head / dist;
    var axis = -tail_v;
    var side = cross(axis, to_cam);
    if (length(side) < half_w * 0.5) {
        // at rest or flying at the eye: a dot
        var right = cross(vec3<f32>(0.0, 1.0, 0.0), to_cam);
        if (dot(right, right) < 1.0e-6) {
            right = vec3<f32>(1.0, 0.0, 0.0);
        }
        side = normalize(right);
        axis = cross(to_cam, side) * half_w;
    } else {
        side = normalize(side);
    }
    let along = normalize(axis);
    // the ribbon: from the tail (head + axis) to the head, each end rounded out by half the width
    let corners = array<vec2<f32>, 6>(vec2(0.0, -1.0), vec2(1.0, -1.0), vec2(1.0, 1.0),
                                      vec2(0.0, -1.0), vec2(1.0, 1.0), vec2(0.0, 1.0));
    let c = corners[vid % 6u];
    let rel = head - along * half_w + (axis + along * 2.0 * half_w) * c.x + side * half_w * c.y;
    out.clip = reverse_z(frame.proj * frame.view * vec4<f32>(rel, 1.0));
    out.across = c.y;
    out.along = c.x;
    // A thin ribbon covers few pixels: its light is spread over the pixel-wide line it really
    // smears over, so a spark far off is as bright per pixel as one near (the width floor above).
    let thin = clamp(p.look.w / max(2.0 * half_w, 1.0e-4), 0.25, 1.0);
    // Colour along the streak (the course's fountain): the head white-yellow, the tail the spark's own
    // orange to red (look.rgb); a spark at rest is a glowing point of its own colour.
    let resting = p.state.x > 3.25;
    // (an ember in flight at 0.4 of its birth glow -- held for seconds now, not a tenth; on the ground a
    // glowing point at a third of that)
    let held = select(1.0, select(0.4, 0.13, resting), ember);
    let bright = g * held * P.d.w * fade * mix(1.0, thin, 0.5);
    let head_col = select(vec3<f32>(1.0, 0.86, 0.55), p.look.xyz, resting);
    out.light = head_col * bright;
    out.tail = p.look.xyz * bright;
    if (P.e.x > 0.0) {
        // P0-4: a spark is a saturated HDR orange, (1, 0.42, 0.1) * (heat^2 * 16 + 0.6) -- its white comes from the
        // bloom, not from its colour; the tail the same light, redder and at half. (0.12: equal luminance to the old
        // head at full heat for gain 1)
        let heat = clamp(g / hot0, 0.0, 1.0);
        let ff = (heat * heat * 16.0 + 0.6) * 0.12 * P.e.x * held * P.d.w * fade * mix(1.0, thin, 0.5) * hot0;
        out.light = vec3<f32>(1.0, 0.42, 0.1) * ff;
        out.tail = vec3<f32>(1.0, 0.2, 0.03) * ff * 0.5;
    }
    out.rel = rel;
    return out;
}

@fragment
fn fs_streak(in: StreakOut) -> @location(0) vec4<f32> {
    // a soft line: bright core, falling off to nothing at the edge
    let edge = 1.0 - in.across * in.across;
    let lit = mix(in.tail, in.light, in.along * in.along);
    // the fog dims the light on its way to the eye; it must not add its own colour to an additive line
    let seen = max(apply_fog(lit, in.rel) - apply_fog(vec3<f32>(0.0), in.rel), vec3<f32>(0.0));
    return vec4<f32>(seen * edge * edge, 0.0);
}

@fragment
fn fs_streak_mask(in: StreakOut) -> @location(0) vec4<f32> {
    if (dot(in.light, in.light) + dot(in.tail, in.tail) <= 1.0e-6) {
        discard;
    }
    return vec4<f32>(1.0, 0.0, 0.0, 1.0);
}
