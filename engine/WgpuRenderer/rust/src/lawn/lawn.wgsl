// SPDX-License-Identifier: GPL-3.0-or-later
// Portions ported from SmartImposter (c) 2026 SamG-Coder, MIT; see THIRD_PARTY_NOTICES.md
// (shaders/lawn.glsl, shaders/lawnh.glsl, shaders/shared.glsl lawnFrameDir / lawnFrameCoord).
//
// LAWN (lawn/mod.rs): grass as a tiling parallax layer. Only functions: the textures come in as
// arguments, so the terrain shader (terrain.wgsl, group 4 under #ifdef LAWN) and any other ground
// shader can march the same atlas.
//
// Tile space: x, z are world metres, y the height above the ground. A view (frame) from direction
// f stores, for the line along f through every point of the plane of the blade tips, the height
// of the first blade on that line (hc.r), its coverage (hc.g), colour, normal and AO. The frame
// coordinates of a point P are therefore
//     uv = (P.xz - lean * P.y / H + f.xz / f.y * (H - P.y)) / T        height = P.y / H
// which is linear in P: a ray is a straight line in every frame. `lean` is OUR addition, the wind:
// the blades' tips are blown `lean` metres downwind, so a point at height y belongs to the blade
// rooted lean * y / H upwind of it. Linear in y, so the ray stays straight and the march is as
// SmartImposter's.

#define_import_path lawn

// MUST match LawnParams in lawn/mod.rs.
struct LawnParams {
    a: vec4<f32>,              // blade height H (m), tile edge T (m), azimuths, slopes
    b: vec4<f32>,              // texels per view, gutter texels, atlas levels, on
    c: vec4<f32>,              // steepest / flattest view slope (cot elevation), start (m), band (m)
    d: vec4<f32>,              // fade end (m), colour gain, low end of the height patches, frame
    wind: vec4<f32>,           // grass wind strength, direction (deg), gust front size (m), gust mode
    wind_advection: vec4<f32>, // grass wind phases (grass/wind.rs)
    wind_flutter: vec4<f32>,
    grass: vec4<f32>,          // x ignore forest exclusions, y density, z/w density noise scale/strength
    grassb: vec4<f32>,         // x patchy density on (debug_flags.y) (naga_oil: no digit at the end of a name)
    tint: vec4<f32>,           // the baked blades' mean colour (linear): the ground colour takes its place; w the pull
    palette: vec4<f32>,        // the blades' procedural tint rgb, w the season's dry flag (GRASS_SEASON_DRY)
    dry: vec4<f32>,            // the blades' dry-patch amount and noise scale, straw-fleck strength
};

// What one march needs (SmartImposter `struct Lawn`).
struct LawnRay {
    h: f32,          // blade height (m)
    t: f32,          // tile edge (m)
    n: vec2<f32>,    // views: azimuths, slopes
    slopes: vec2<f32>,
    res: f32,        // texels per view
    gut: f32,        // of which gutter on each side
    lod: f32,
    march_lod: f32,
    thr: f32,        // this pixel's coverage threshold
    cover: f32,      // how much of the lawn's coverage is there (amount here x distance fade)
    lean: vec2<f32>, // the wind: how far downwind the tips are blown (m)
    px: f32,         // the slab's height on screen (pixels): the march takes no more steps than it can show
};

struct LawnHit {
    blade: bool,
    s: f32,
    uv: vec2<f32>,
};

// (SmartImposter shared.glsl pcg)
fn lawn_pcg(v: u32) -> u32 {
    let state = v * 747796405u + 2891336453u;
    let word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
    return (word >> 22u) ^ word;
}

fn lawn_rnd(seed: ptr<function, u32>) -> f32 {
    *seed = lawn_pcg(*seed);
    return f32(*seed >> 8u) * (1.0 / 16777216.0);
}

fn lawn_hash01(c: vec2<i32>, salt: u32) -> f32 {
    let h = lawn_pcg((bitcast<u32>(c.x) * 0x9E3779B9u) ^ lawn_pcg(bitcast<u32>(c.y) + salt));
    return f32(h >> 8u) * (1.0 / 16777216.0);
}

fn lawn_vnoise(p: vec2<f32>, salt: u32) -> f32 {
    let base = vec2<i32>(floor(p));
    let f = fract(p);
    let s = f * f * (vec2<f32>(3.0) - 2.0 * f);
    let a = lawn_hash01(base, salt);
    let b = lawn_hash01(base + vec2<i32>(1, 0), salt);
    let c = lawn_hash01(base + vec2<i32>(0, 1), salt);
    let d = lawn_hash01(base + vec2<i32>(1, 1), salt);
    return mix(mix(a, b, s.x), mix(c, d, s.x), s.y);
}

// ---- the grass's own noise (grass.wgsl hash_u32 / hash_cell01 / clump_noise), so the layer's
// wind and density are the very fields the blades sample
fn lawn_grass_hash_u32(x_in: u32) -> u32 {
    var x = x_in;
    x = (x ^ (x >> 16u)) * 0x7feb352du;
    x = (x ^ (x >> 15u)) * 0x846ca68bu;
    return x ^ (x >> 16u);
}
fn lawn_grass_hash01(cell: vec2<i32>, salt: u32) -> f32 {
    let x = bitcast<u32>(cell.x);
    let z = bitcast<u32>(cell.y);
    return f32(lawn_grass_hash_u32(x * 0x9e3779b9u ^ z * 0x85ebca6bu ^ salt) >> 8u) * (1.0 / 16777216.0);
}
fn lawn_clump_noise(world_xz: vec2<f32>, frequency: f32, salt: u32) -> f32 {
    let p = world_xz * frequency;
    let base = vec2<i32>(floor(p));
    let f = fract(p);
    let s = f * f * (vec2<f32>(3.0) - 2.0 * f);
    let a = lawn_grass_hash01(base, salt);
    let b = lawn_grass_hash01(base + vec2<i32>(1, 0), salt);
    let c = lawn_grass_hash01(base + vec2<i32>(0, 1), salt);
    let d = lawn_grass_hash01(base + vec2<i32>(1, 1), salt);
    return mix(mix(a, b, s.x), mix(c, d, s.x), s.y);
}

// grass.wgsl density_field: the grass's patchy density (bare pockets and thicker drifts).
fn lawn_density_field(world_xz: vec2<f32>, p: LawnParams) -> f32 {
    let strength = clamp(p.grass.w, 0.0, 1.0);
    let scale = max(p.grass.z, 0.002);
    let field = lawn_clump_noise(world_xz, scale, 0xc7136d5bu);
    let patchy = mix(1.0 - strength, 1.0 + strength * 0.64, field);
    let bare_gap = smoothstep(0.12, 0.30, lawn_clump_noise(world_xz, 0.24, 0x8f54a231u));
    return mix(1.0, patchy * bare_gap, p.grassb.x);
}

// The blades' tip lean (m) in the grass wind: grass.wgsl sample_wind_field_lanes at the tip
// (height_t = 1) and mid_row's bend, wind_bend = dir * strength * (0.030 + 0.18 gust + turbulence).
fn lawn_wind_lean(world_xz: vec2<f32>, p: LawnParams) -> vec2<f32> {
    let strength = clamp(p.wind.x, 0.0, 3.0);
    let base_angle = p.wind.y * 0.01745329252;
    let base_direction = vec2<f32>(cos(base_angle), sin(base_angle));
    let direction_noise = lawn_clump_noise(world_xz + p.wind_advection.xy, 0.006, 0x0d7e31a5u);
    let gust_position = world_xz + p.wind_advection.zw;
    let front_size = max(p.wind.z, 10.0);
    let front_direction = p.wind_flutter.zw;
    let cross_direction = vec2<f32>(-front_direction.y, front_direction.x);
    let front_position = vec2<f32>(dot(gust_position, front_direction),
                                   dot(gust_position, cross_direction) / 3.0) / front_size;
    let gust_coordinates = select(gust_position * 0.022, front_position, p.wind.w >= 0.0);
    let gust_noise = lawn_clump_noise(gust_coordinates, 1.0, 0xa12f7c59u);
    let gust_pulse = pow(smoothstep(0.40, 0.84, gust_noise), 2.0);
    let local_gust = mix(0.18, 1.0, gust_pulse);
    let gust = select(local_gust, mix(0.55, local_gust, clamp(p.wind.w, 0.0, 1.0)), p.wind.w >= 0.0);
    let direction_angle = base_angle + (direction_noise - 0.5) * min(strength, 1.5) * 1.10;
    let flutter_noise = lawn_clump_noise(world_xz + p.wind_flutter.xy + base_direction * 4.0, 0.105, 0x3f5a91c7u);
    let turbulence = (flutter_noise - 0.5) * (0.035 + 0.085 * gust);
    return vec2<f32>(cos(direction_angle), sin(direction_angle)) * strength * (0.030 + 0.18 * gust + turbulence);
}

// OUR addition: the mid blade ring's clumps. The ring stands a clump of blades every 0.82 m (grass.wgsl
// MID_PLACEMENT_SPACING), and from 50 m out the meadow reads as those clumps -- pale tips over darker gaps --
// which a tile of single blades, a few millimetres each, averages away in its mips. Past the tufts (lawn_shade_core)
// the layer takes the same speckle: one clump per jittered 0.82 m cell, straw-pale on it, darker between.
// grass.wgsl grass_straw_palette / blade_dry_point: straw of the blade's own luminance.
fn lawn_straw(colour: vec3<f32>) -> vec3<f32> {
    let luma = dot(colour, vec3<f32>(0.2126, 0.7152, 0.0722));
    return vec3<f32>(0.70, 0.58, 0.20) * (0.42 + 1.25 * luma);
}

// grass.wgsl dry_patch's mask: the meadow's dry patches (look.y over its look.z field), and through the bare months
// (GRASS_SEASON_DRY, season = frame.relief.z) most of it.
fn lawn_dry_mask(xz: vec2<f32>, p: LawnParams, season: f32) -> f32 {
    var amount = clamp(p.dry.x, 0.0, 1.0);
    if (p.palette.w > 0.5) {
        amount = max(amount, 0.85 * smoothstep(0.8, 1.0, season));
    }
    if (amount <= 0.001) { return 0.0; }
    let field = lawn_clump_noise(xz, max(p.dry.y, 0.002), 0x93b5e1a7u);
    return smoothstep(1.0 - amount, 1.0 - amount * 0.05, field);
}

// Returns (on a clump x strength, strength).
fn lawn_clumps(xz: vec2<f32>, dist: f32, strength: f32) -> vec2<f32> {
    let g = xz / 0.82;
    let c = vec2<i32>(floor(g));
    let j = vec2<f32>(lawn_hash01(c, 0x71u), lawn_hash01(c, 0x72u)) * 0.7 + vec2<f32>(0.15);
    let on = 1.0 - smoothstep(0.16, 0.30, length(fract(g) - j) * 0.82);
    let k = smoothstep(40.0, 90.0, dist) * clamp(strength, 0.0, 2.0);
    let w = clamp(k, 0.0, 1.0);
    return vec2<f32>(on * w, w);
}

// SmartImposter lawnh.glsl lawnStands: how much of its height the lawn stands at around a place,
// patches a few metres across between `low` and all of it.
fn lawn_stands(xz: vec2<f32>, low: f32) -> f32 {
    return mix(low, 1.0, smoothstep(0.2, 0.8, 0.6 * lawn_vnoise(xz * 0.23 + vec2<f32>(11.3), 0x2au)
                                             + 0.4 * lawn_vnoise(xz * 0.9, 0x3bu)));
}

// SmartImposter shared.glsl lawnFrameDir: view `cell` = (azimuth index, slope index), from the
// lawn towards the viewer (lawn/bake.rs frame_dir).
fn lawn_frame_dir(cell: vec2<f32>, n: vec2<f32>, slopes: vec2<f32>) -> vec3<f32> {
    let az = cell.x / n.x * 6.2831853;
    let s = slopes.x * pow(slopes.y / slopes.x, cell.y / (n.y - 1.0));
    return normalize(vec3<f32>(s * cos(az), 1.0, s * sin(az)));
}

// Where direction v lies among the views: x in [0, n.x) (it wraps), y in [0, n.y - 1].
fn lawn_frame_coord(v: vec3<f32>, n: vec2<f32>, slopes: vec2<f32>) -> vec2<f32> {
    let az = atan2(v.z, v.x) / 6.2831853;
    let s = clamp(length(v.xz) / max(v.y, 1e-4), slopes.x, slopes.y);
    return vec2<f32>(fract(az + 1.0) * n.x, log(s / slopes.x) / log(slopes.y / slopes.x) * (n.y - 1.0));
}

// SmartImposter lawnTile: every copy of the tile is shifted by its own random amount (the tile
// wraps, so a shifted copy is whole) and the borders between copies are ragged, so no clump lines
// up with its copies into rows. (In frame coordinates: a ray along the view stays in one copy.)
// The raggedness is value noise here, not sin(): uv runs to thousands, where sin() of it is noise.
fn lawn_tile(uv: vec2<f32>) -> vec2<f32> {
    let rag = vec2<f32>(lawn_vnoise(uv.yx * 9.0, 0x51u), lawn_vnoise(uv.yx * 9.0 + vec2<f32>(17.0, 5.0), 0x93u))
            - vec2<f32>(0.5);
    let c = vec2<i32>(floor(uv + 0.09 * rag));
    let h = lawn_pcg((bitcast<u32>(c.x) * 0x9E3779B9u) ^ lawn_pcg(bitcast<u32>(c.y) + 0x51u));
    return fract(uv + vec2<f32>(f32(h & 0xFFFFu), f32(h >> 16u)) * (1.0 / 65536.0));
}

fn lawn_atlas_uv(m: LawnRay, cell: vec2<f32>, uv: vec2<f32>) -> vec2<f32> {
    let t = (vec2<f32>(m.gut) + lawn_tile(uv) * (m.res - 2.0 * m.gut)) / m.res;
    return (cell + t) / m.n;
}

// The frame coordinates of P: uv (tile units) and the height (blade heights).
fn lawn_frame_point(m: LawnRay, sh: vec2<f32>, p: vec3<f32>) -> vec3<f32> {
    return vec3<f32>((p.xz - m.lean * (p.y / m.h) + sh * (m.h - p.y)) / m.t, p.y / m.h);
}

// Is the point with frame coordinates S at or behind the first blade seen from the frame (and
// within `thick` of it: a blade is a thin sheet, not everything below its tip)?
fn lawn_solid(hc: texture_2d<f32>, samp: sampler, m: LawnRay, cell: vec2<f32>, s: vec3<f32>, thick: f32) -> bool {
    let dz = textureSampleLevel(hc, samp, lawn_atlas_uv(m, cell, s.xy), m.march_lod).rg;
    return dz.y * m.cover > 0.02 && s.z <= dz.x && s.z >= dz.x - thick;
}

// One of the four views around direction v (towards the viewer), with probability its sharpened
// bilinear weight: the nearest view nearly always, a mix only half way between two.
fn lawn_pick(m: LawnRay, v: vec3<f32>, xi: f32) -> vec2<f32> {
    let gp = lawn_frame_coord(v, m.n, m.slopes);
    let base = floor(gp);
    let fr = gp - base;
    var w = vec4<f32>((1.0 - fr.x) * (1.0 - fr.y), fr.x * (1.0 - fr.y), (1.0 - fr.x) * fr.y, fr.x * fr.y);
    w = w * w;
    w = w * w;
    w = w * w;
    w = w / (w.x + w.y + w.z + w.w);
    var k = 3;
    if (xi < w.x) {
        k = 0;
    } else if (xi < w.x + w.y) {
        k = 1;
    } else if (xi < w.x + w.y + w.z) {
        k = 2;
    }
    let cell = base + vec2<f32>(f32(k & 1), f32(k >> 1u));
    return vec2<f32>(cell.x - floor(cell.x / m.n.x) * m.n.x, min(cell.y, m.n.y - 1.0));
}

// March P0 + D s, s in [0, s1], through the view `cell`: the first place the ray goes from free
// space into a blade, decided by coverage once per crossing (SmartImposter lawnMarch).
fn lawn_march(hc: texture_2d<f32>, samp: sampler, mp: ptr<function, LawnRay>, cell: vec2<f32>,
              p0: vec3<f32>, d: vec3<f32>, s1: f32) -> LawnHit {
    let f = lawn_frame_dir(cell, (*mp).n, (*mp).slopes);
    let sh = f.xz / f.y;
    let a = lawn_frame_point(*mp, sh, p0);
    let b = vec3<f32>((d.xz - (*mp).lean * (d.y / (*mp).h) - sh * d.y) / (*mp).t, d.y / (*mp).h);
    // How far behind the first blade of its line a point still counts as blade: thick in the
    // steep views, and never longer along the ground than a lawn blade is high (4.5 cm), however
    // flat the view or tall the grass (SmartImposter's SHELL).
    let shell = clamp(0.045 / ((*mp).h * max(length(sh), 1e-3)), 0.04, 0.4);
    // Steps: no more than 80% of the shell in height, nor ~1.5 texels sideways, per step; past
    // MAX the ray is marched through a coarser level instead, blurred rather than aliased.
    let max_steps = clamp(ceil(2.5 * (*mp).px), 6.0, 32.0);
    var texels = length(b.xy) * s1 * ((*mp).res - 2.0 * (*mp).gut) * exp2(-(*mp).march_lod);
    if (texels > 1.5 * max_steps) {
        let up = ceil(log2(texels / (1.5 * max_steps)));
        (*mp).march_lod = (*mp).march_lod + up;
        (*mp).lod = max((*mp).lod, (*mp).march_lod);
        texels = texels * exp2(-up);
    }
    let m = *mp;
    let steps = clamp(i32(ceil(max(abs(b.z) * s1 / (0.8 * shell), texels / 1.5))), 6, i32(max_steps));
    let dt = s1 / f32(steps);
    var t_prev = 0.0;
    var inside = false;
    var out: LawnHit;
    out.blade = false;
    out.s = s1;
    out.uv = (a + b * s1).xy;
    for (var i = 0; i <= steps; i = i + 1) {
        let t = dt * f32(i);
        let s = lawn_solid(hc, samp, m, cell, a + b * t, shell);
        if (inside || i == 0) {
            inside = s;
            t_prev = t;
            continue;
        }
        if (s) {
            var lo = t_prev;
            var hi = t;
            for (var k = 0; k < 5; k = k + 1) {
                let mid = 0.5 * (lo + hi);
                if (lawn_solid(hc, samp, m, cell, a + b * mid, shell)) {
                    hi = mid;
                } else {
                    lo = mid;
                }
            }
            let sc = a + b * hi;
            let cov = textureSampleLevel(hc, samp, lawn_atlas_uv(m, cell, sc.xy), m.march_lod).g * m.cover;
            if (cov > m.thr) {
                out.blade = true;
                out.s = hi;
                out.uv = sc.xy;
                return out;
            }
            inside = true;
        }
        t_prev = t;
    }
    return out;
}

// How much sun reaches the point P of the slab (0..1): the view nearest the sun is a shadow map;
// P is lit if nothing on its line towards the sun is above it (SmartImposter lawnSun).
fn lawn_sun(hc: texture_2d<f32>, samp: sampler, m: LawnRay, p: vec3<f32>, l: vec3<f32>, xi: f32, jitter: f32) -> f32 {
    if (l.y <= 0.02) {
        return 1.0;
    }
    let cell = lawn_pick(m, l, xi);
    let f = lawn_frame_dir(cell, m.n, m.slopes);
    let sh = f.xz / f.y;
    let s_exit = (m.h - p.y) / l.y;
    var lit = 1.0;
    for (var k = 0; k < 4; k = k + 1) {
        let q = p + l * (s_exit * (f32(k) + 0.25 + 0.5 * jitter) / 4.0);
        let s = lawn_frame_point(m, sh, q);
        let dz = textureSampleLevel(hc, samp, lawn_atlas_uv(m, cell, s.xy), m.march_lod).rg;
        lit = lit * (1.0 - dz.y * m.cover * smoothstep(0.04, 0.22, dz.x - s.z));
    }
    return lit;
}

// Octahedral normal about +Y (lawn/bake.rs oct_encode).
fn lawn_oct_decode(e: vec2<f32>) -> vec3<f32> {
    let p = e * 2.0 - vec2<f32>(1.0);
    let y = 1.0 - abs(p.x) - abs(p.y);
    var xz = p;
    if (y < 0.0) {
        xz = (vec2<f32>(1.0) - abs(p.yx)) * select(vec2<f32>(-1.0), vec2<f32>(1.0), p >= vec2<f32>(0.0));
    }
    return normalize(vec3<f32>(xz.x, y, xz.y));
}

// What the layer gives a ground pixel.
struct LawnShade {
    live: bool,
    blade: bool,
    albedo: vec3<f32>, // linear
    n: vec3<f32>,
    ao: f32,
    sun: f32,          // sun reaching the point through the blades, 0..1
};

fn lawn_shade_none(up: vec3<f32>, ground: vec3<f32>) -> LawnShade {
    var o: LawnShade;
    o.live = false;
    o.blade = false;
    o.albedo = ground;
    o.n = up;
    o.ao = 1.0;
    o.sun = 1.0;
    return o;
}

// The layer's own reach at horizontal distance `hdist` on ground facing `up_y`: it comes in under
// the blade ring's last band (the ring's fade_out), fades into the ground texture towards fade end,
// and keeps off slopes the grass does not grow on (cs_place_mid: normal.y >= 0.70).
fn lawn_ring_cover(p: LawnParams, hdist: f32, up_y: f32) -> f32 {
    let start = p.c.z;
    let band = p.c.w;
    let fade_end = p.d.x;
    if (hdist < start - band || hdist > fade_end) { return 0.0; }
    return smoothstep(start - band, start, hdist) * (1.0 - smoothstep(0.6 * fade_end, fade_end, hdist))
         * smoothstep(0.66, 0.74, up_y);
}

// SmartImposter tri.rchit's lawn block, for a raster pixel. rel = camera to the ground point (m),
// up = the ground's normal (pointing up), footprint = the pixel's width on the ground (m), ground =
// the ground's linear albedo (the blades take on its colour), frag = the pixel, cover = how much of
// the meadow is here (0..1, the caller's: reach x where grass grows x density), to_sun = towards
// the sun.
fn lawn_shade_core(hc: texture_2d<f32>, alb: texture_2d<f32>, nrm: texture_2d<f32>, samp: sampler, p: LawnParams,
                   world_xz: vec2<f32>, rel: vec3<f32>, up: vec3<f32>, footprint: f32, ground: vec3<f32>,
                   frag: vec2<f32>, cover: f32, to_sun: vec3<f32>, season: f32) -> LawnShade {
    var o = lawn_shade_none(up, ground);
    let dist = length(rel);
    if (cover <= 0.03 || dist < 0.5) { return o; }
    let d = rel / dist;
    let down = -dot(d, up); // how fast the ray comes down on the ground
    if (down <= 1e-3) { return o; }
    o.live = true;
    var m: LawnRay;
    m.h = p.a.x;
    m.t = p.a.y;
    m.n = p.a.zw;
    m.slopes = p.c.xy;
    m.res = p.b.x;
    m.gut = p.b.y;
    m.cover = cover;
    m.lean = lawn_wind_lean(world_xz, p);
    // A real meadow is not one square repeated: the blades' height varies over a few metres (the
    // baked blades are squashed: the ray is stretched the other way, and marched as baked), in
    // tufts a foot across with their own shade, and the tiling is bent by a slow offset.
    var tall = lawn_stands(world_xz, p.d.z);
    let tufts = 1.0 - smoothstep(30.0, 110.0, dist);
    let tuft = vec2<f32>(lawn_vnoise(world_xz * 3.3 + vec2<f32>(5.0), 0x61u),
                         lawn_vnoise(world_xz * 5.9 + vec2<f32>(17.0), 0x62u));
    tall = tall * mix(1.0, mix(0.84, 1.0, tuft.x), tufts);
    let bend = (vec2<f32>(lawn_vnoise(world_xz * 0.31 + vec2<f32>(3.7), 0x63u),
                          lawn_vnoise(world_xz * 0.31 + vec2<f32>(57.1), 0x64u)) - vec2<f32>(0.5)) * 0.22
             + (vec2<f32>(lawn_vnoise(world_xz * 0.07 + vec2<f32>(23.9), 0x65u),
                          lawn_vnoise(world_xz * 0.07 + vec2<f32>(91.3), 0x66u)) - vec2<f32>(0.5)) * 0.8;
    // tile space: world x and z, y the height above the ground (up, also on a slope) in baked heights
    let dd = vec3<f32>(d.x, -down / (max(up.y, 0.3) * tall), d.z);
    let s1 = min(1.04 * m.h / -dd.y, dist - 0.25);
    let p0 = vec3<f32>(world_xz.x + bend.x, 0.0, world_xz.y + bend.y) - dd * s1;
    let sun = normalize(vec3<f32>(to_sun.x, to_sun.y / tall, to_sun.z));
    let texel = m.t / (m.res - 2.0 * m.gut);
    m.lod = clamp(log2(max(footprint / texel, 1e-6)) - 1.0, 0.0, p.b.z - 1.0);
    m.march_lod = floor(m.lod + 0.5);
    var seed = lawn_pcg((u32(frag.x) * 1973u) ^ lawn_pcg((u32(frag.y) * 9277u) ^ (u32(p.d.w) * 26699u)));
    m.thr = mix(0.03, 0.97, lawn_rnd(&seed));
    let cell = lawn_pick(m, normalize(-dd), lawn_rnd(&seed));
    // The slab's height on screen. Under a pixel there is no parallax left to march (OUR addition: SmartImposter's
    // lawn ends at 220 m): one look-up at the middle of the slab, through the coarse level the footprint asks for.
    m.px = m.h * tall / max(footprint, 1e-4);
    var hit: LawnHit;
    if (m.px < 0.75) {
        let f = lawn_frame_dir(cell, m.n, m.slopes);
        let s_mid = (1.04 - 0.5) * m.h / -dd.y;
        let sc = lawn_frame_point(m, f.xz / f.y, p0 + dd * s_mid);
        let cov = textureSampleLevel(hc, samp, lawn_atlas_uv(m, cell, sc.xy), m.march_lod).g * m.cover;
        hit.blade = cov > m.thr;
        hit.s = select(s1, s_mid, hit.blade);
        hit.uv = sc.xy;
    } else {
        hit = lawn_march(hc, samp, &m, cell, p0, dd, s1);
    }
    // Down between the blades without meeting one: from above that is the ground. Seen at a low
    // angle it cannot be (the ray has crossed the whole depth of the meadow sideways): then it is
    // the base of the blades, deep in their shade. (As often as the meadow is there: cover.)
    var blade = hit.blade;
    var deep = 1.0;
    let xi_deep = lawn_rnd(&seed);
    let xi_cover = lawn_rnd(&seed);
    if (!blade && xi_deep > smoothstep(0.2, 0.6, -normalize(dd).y) && xi_cover < cover) {
        blade = true;
        deep = 0.45;
    }
    let xi_sun = lawn_rnd(&seed);
    let jit = lawn_rnd(&seed);
    if (blade) {
        let auv = lawn_atlas_uv(m, cell, hit.uv);
        let a = textureSampleLevel(alb, samp, auv, m.lod);
        let nv = textureSampleLevel(nrm, samp, auv, m.lod);
        // (the atlas stores sqrt(albedo)) The blades take on the colour of the ground they grow
        // from: lush, mossy or dry as the ground texture is there.
        let tint = clamp(ground / max(p.tint.rgb, vec3<f32>(1e-4)), vec3<f32>(0.3), vec3<f32>(3.0));
        o.albedo = a.rgb * a.rgb * mix(vec3<f32>(1.0), tint, p.tint.w)
                 * mix(0.82, 1.12, lawn_vnoise(world_xz * 0.55 + vec2<f32>(41.0), 0x67u))
                 * mix(1.0, mix(0.88, 1.1, tuft.y), tufts) * p.d.y;
        // the mid ring's clumps: darker between, their pale straw and seed-head tips on them
        let clump = lawn_clumps(world_xz, dist, p.grassb.y);
        // the blades' own palette (grass.wgsl): their procedural tint, their dry patches and the season's drying
        // (dry_patch, GRASS_SEASON_DRY with frame.relief.z), and their straw (grass_straw_palette) on the clump tips
        o.albedo = o.albedo * p.palette.rgb;
        o.albedo = mix(o.albedo, lawn_straw(o.albedo), lawn_dry_mask(world_xz, p, season) * 0.85);
        o.albedo = mix(o.albedo * (1.0 - 0.28 * clump.y), lawn_straw(o.albedo) * p.d.y, clump.x * p.dry.z);
        // (shade: how much of the baked blades' own shading the raster lighting takes -- OUR knob: SmartImposter's
        // path tracer gives the blades translucency and bounce light, this terrain lighting has neither, and the full
        // self-shadow, AO and blade normals made the layer far darker than the blade ring it replaces)
        let shade = clamp(p.grassb.z, 0.0, 1.0);
        o.n = normalize(mix(up, lawn_oct_decode(nv.xy), shade));
        o.ao = mix(1.0, a.a * deep, shade);
        // blade normals point every way within a texel: the spread scales the sunlight, and the
        // blades towards the sun shade it
        o.sun = mix(1.0, clamp(nv.z, 0.2, 1.0) * lawn_sun(hc, samp, m, p0 + dd * hit.s, sun, xi_sun, jit) * deep, shade);
        o.blade = true;
    } else {
        let shade = clamp(p.grassb.z, 0.0, 1.0);
        o.ao = mix(1.0, mix(1.0, 0.45, cover), shade);
        o.sun = mix(1.0, lawn_sun(hc, samp, m, p0 + dd * s1, sun, xi_sun, jit), shade);
    }
    return o;
}
