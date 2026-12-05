#define_import_path rain_wet
#import frame::{interior_rain_reach, interior_rain_coverage}

// RAIN-WET (WGR_RAIN_WET_SURFACES=1, shader def RAIN_WET_SURFACES, default off): surfaces that rain has wetted.
// Pure arithmetic; every caller passes the engine's own accumulated wetness (frame.ground_weather.x: it rises
// while it rains and dries with sun and wind, TerrainWgpu.cpp _puddleWetness) and its rain (ground_weather.y).
//
// The wet-surface model follows Sebastien Lagarde, "Water drop 3b - Physically based wet surfaces" (2013,
// https://seblagarde.wordpress.com/2013/04/14/water-drop-3b-physically-based-wet-surfaces/): a porous surface
// darkens (water fills its pores, so less light scatters out of it) and gets glossier; a sealed one (paint,
// glass, metal) hardly darkens and only gains the water film's gloss; porosity is guessed from the gloss when
// the material does not author it. Written fresh from the article's description, no code taken.
// The drops on glass are this file's own: a static drop layer at two scales, drops that run down the pane
// leaving a trail, and the film they wipe away -- the general idea is the one popularised by Martijn
// Steinrucken's Shadertoy "Heartfelt" (CC BY-NC-SA 3.0); nothing of its code is used.

// How much rain reaches the absolute world point p: the physical rain maps (roofs, the weather depth map) where
// they cover it, open beyond them -- a road or a roof out of the maps' reach is out in the open. Unlike the
// ground puddles (ground_puddle_rain_factor) an unproven point is not kept dry: wetness has no standing water to
// misplace indoors, and a dry far town in a downpour is the more visible error.
fn rain_wet_reach(p: vec3<f32>) -> f32 {
    let cov = interior_rain_coverage(p);
    if (cov <= 0.0) { return 1.0; }
    let raw = clamp((interior_rain_reach(p) - (1.0 - cov)) / max(cov, 1e-5), 0.0, 1.0);
    return mix(1.0, smoothstep(0.6, 0.95, raw), cov);
}

// How much of the rain reaches a surface facing n: tops 1, walls ~0.55 (driven rain, run-off), undersides ~0.1.
fn rain_wet_exposure(n: vec3<f32>) -> f32 {
    let up = n.y;
    return 0.55 + 0.45 * smoothstep(0.0, 0.8, up) - 0.45 * smoothstep(-0.1, -0.7, up);
}

// Lagarde's guess of porosity from gloss: gloss above one half is sealed. spec_power: Blinn-Phong exponent,
// level: the material's specular level (0..1).
fn rain_wet_porosity(spec_power: f32, level: f32) -> f32 {
    let gloss = clamp(1.0 - sqrt(2.0 / (max(spec_power, 0.0) + 2.0)), 0.0, 1.0);
    let sealed = max(gloss, clamp((level - 0.15) * 2.0, 0.0, 1.0));
    return clamp(1.25 - 2.5 * sealed, 0.0, 1.0);
}

// Linear-albedo multiplier: a fully soaked fully porous surface keeps ~40 % (Lagarde: down to 0.2).
fn rain_wet_darkening(porosity: f32, wet: f32) -> f32 {
    return mix(1.0, mix(1.0, 0.4, porosity), clamp(wet, 0.0, 1.0));
}

// The water film's share of a surface: a sealed surface beads it up at once, a porous one first soaks and
// only shows a film once it is saturated.
fn rain_wet_film(porosity: f32, wet: f32) -> f32 {
    let w = clamp(wet, 0.0, 1.0);
    return mix(w, smoothstep(0.35, 1.0, w), porosity);
}

// Schlick, water over the surface (F0 0.02)
fn rain_wet_fresnel(cos_vn: f32) -> f32 {
    let c = clamp(1.0 - cos_vn, 0.0, 1.0);
    let c2 = c * c;
    return 0.02 + 0.98 * c2 * c2 * c;
}

// A reflection direction's environment weight: the environment map is the sky; near and below the horizon a
// wet surface mirrors streets, houses and trees, which are darker (RFG-168 does the same for window glass).
fn rain_wet_env_horizon(refl_dir: vec3<f32>) -> f32 {
    return mix(0.3, 1.0, smoothstep(0.0, 0.5, refl_dir.y));
}

// ---- drops on glass ----
fn rw_hash(p: vec2<i32>, seed: u32) -> f32 {
    var h = (bitcast<u32>(p.x) * 1597334677u) ^ (bitcast<u32>(p.y) * 3812015801u) ^ (seed * 2654435769u);
    h = h * 747796405u + 2891336453u;
    h = ((h >> ((h >> 28u) + 4u)) ^ h) * 277803737u;
    h = (h >> 22u) ^ h;
    return f32(h & 0xffffffu) / 16777215.0;
}

// one layer of beaded drops on a grid of `cell` metres; s: pane coordinates (m). Returns xy = the drop's surface
// slope (pane frame), z = its coverage. density: share of cells holding a drop. A drop lives for a while, then
// is replaced (only while it rains; once the rain stops the drops stay until the pane dries).
fn rw_static_layer(s: vec2<f32>, cell: f32, density: f32, time: f32, raining: f32, seed: u32) -> vec3<f32> {
    let g = s / cell;
    let ic = vec2<i32>(floor(g));
    let f = fract(g);
    var o = vec3<f32>(0.0);
    for (var j = -1; j <= 0; j++) {
        for (var i = -1; i <= 0; i++) {
            // the four cells whose drops can reach this point (drops are < half a cell across)
            let c = ic + vec2<i32>(i + select(0, 1, f.x > 0.5), j + select(0, 1, f.y > 0.5));
            let period = mix(6.0, 14.0, rw_hash(c, seed + 1u));
            let clock = time / period + rw_hash(c, seed + 2u);
            let gen = i32(floor(clock)) * i32(raining > 0.05);
            let cc = c + vec2<i32>(gen * 7919, gen * 104729);
            if (rw_hash(cc, seed + 3u) > density) { continue; }
            let centre = (vec2<f32>(c) + vec2<f32>(0.25) + vec2<f32>(rw_hash(cc, seed + 4u), rw_hash(cc, seed + 5u)) * 0.5) * cell;
            let r = cell * mix(0.12, 0.3, rw_hash(cc, seed + 6u));
            let d = (s - centre) / r;
            let l2 = dot(d, d);
            if (l2 >= 1.0) { continue; }
            // grow in, while it rains; beads have a spherical cap profile
            let grow = select(1.0, smoothstep(0.0, 0.08, fract(clock)), raining > 0.05);
            let cap = sqrt(1.0 - l2);
            o = vec3<f32>(d / max(cap, 0.2) * 0.6, max(o.z, grow * smoothstep(1.0, 0.8, l2)));
        }
    }
    return o;
}

// Drops on a pane. s: pane coordinates in metres (x across, horizontal; y up the pane), steep: 0 a flat pane ..
// 1 a vertical one, time (s), rain 0..1, wet: accumulated wetness 0..1, fp: pixel footprint (m).
// Returns xy = surface slope of the water (pane frame), z = drop coverage, w = the thin film between drops.
fn rain_glass_drops(s: vec2<f32>, steep: f32, time: f32, rain: f32, wet: f32, fp: f32) -> vec4<f32> {
    let w = clamp(wet, 0.0, 1.0);
    if (w <= 0.0) { return vec4<f32>(0.0); }
    // beyond a few millimetres a pixel holds many drops: keep their average (a faint film), not their noise
    let detail = 1.0 - smoothstep(0.003, 0.009, fp);
    var slope = vec2<f32>(0.0);
    var cov = 0.0;
    var trail_clear = 0.0;
    // drops that run down a steep pane, each with the wet trail it leaves; they sweep the beads away
    if (steep > 0.3 && rain > 0.05 && detail > 0.0) {
        let colw = 0.06;
        let col = i32(floor(s.x / colw));
        let lane = vec2<i32>(col, 17);
        if (rw_hash(lane, 61u) < 0.55 * smoothstep(0.05, 0.6, rain)) {
            let speed = mix(0.05, 0.16, rw_hash(lane, 62u)) * steep;
            let span = mix(0.5, 1.2, rw_hash(lane, 63u));
            let run = time * speed / span + rw_hash(lane, 64u);
            let head_y = (1.0 - fract(run)) * span;
            let ly = s.y - floor(s.y / span) * span;
            let wig = sin(s.y * 37.0 + f32(col)) * 0.003 + sin(s.y * 91.0 + f32(col) * 3.0) * 0.0012;
            let cx = (f32(col) + 0.5 + (rw_hash(lane, 65u) - 0.5) * 0.4) * colw + wig;
            let dx = s.x - cx;
            // the head: a drop a little longer than wide
            let hd = vec2<f32>(dx / 0.005, (ly - head_y) / 0.007);
            let hl2 = dot(hd, hd);
            if (hl2 < 1.0) {
                let cap = sqrt(1.0 - hl2);
                slope = hd / max(cap, 0.2) * 0.6;
                cov = smoothstep(1.0, 0.75, hl2);
            }
            // the trail above it, broken into small beads, fading with height above the head
            let above = ly - head_y;
            if (above > 0.0 && above < 0.25) {
                let fade = 1.0 - above / 0.25;
                trail_clear = (1.0 - smoothstep(0.004, 0.009, abs(dx))) * fade;
                let bead_c = vec2<i32>(col, i32(floor(above / 0.012)) + i32(floor(run)) * 977);
                if (rw_hash(bead_c, 66u) < 0.6 * fade) {
                    let by = (floor(above / 0.012) + 0.5) * 0.012;
                    let bd = vec2<f32>(dx, above - by) / (0.0022 * mix(0.6, 1.2, rw_hash(bead_c, 67u)));
                    let bl2 = dot(bd, bd);
                    if (bl2 < 1.0 && cov <= 0.0) {
                        slope = bd / max(sqrt(1.0 - bl2), 0.2) * 0.6;
                        cov = smoothstep(1.0, 0.75, bl2);
                    }
                }
            }
        }
    }
    // beaded drops at two scales, fewer on a flat pane than on a steep one (they run together there)
    if (cov <= 0.0 && detail > 0.0) {
        let density = w * mix(0.6, 0.45, steep) * (1.0 - trail_clear);
        let a = rw_static_layer(s, 0.022, density, time, rain, 71u);
        let b = rw_static_layer(s + vec2<f32>(0.0051, 0.0033), 0.01, density * 0.8, time, rain, 83u);
        if (a.z > 0.0) { slope = a.xy; cov = a.z; } else if (b.z > 0.0) { slope = b.xy; cov = b.z; }
    }
    // the film: everything a pixel too coarse to resolve the drops sees, plus the wet trails
    let film = w * mix(0.35, 0.15, detail) + trail_clear * 0.3;
    return vec4<f32>(slope * detail, cov * detail, clamp(film, 0.0, 1.0));
}
