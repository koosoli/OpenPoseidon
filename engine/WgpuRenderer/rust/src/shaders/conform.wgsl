#define_import_path conform

#import terrain_smooth::{ts_weight, ts_coarse_step, ts_offset}

// The terrain heightmap + its sampling params, bound at group(4) by both the lit
// mesh pipeline (shader3d) and the shadow depth pass (shadow_depth), so each conforms
// ClipLand vegetation to the ground (SurfaceY) per vertex without the CPU rewriting the
// shared mesh. The R32Float heightmap is read with textureLoad in the vertex stage
// (non-filterable); HmParams mirrors the Rust TerrainConformParams (48 bytes). Both the
// color and shadow passes import surface_y from HERE — the CPU gameplay conform
// (Object::Animate → occlusion/LOS) evaluates the same SurfaceY, so a single shared
// definition keeps the rendered geometry aligned with the gameplay occluders.
struct HmParams {
    origin: vec2<f32>,   // world xz of heightmap texel (0,0)
    terrain_grid: f32,   // world metres per heightmap texel
    enabled: f32,        // 1 when a heightmap is loaded
    hm_width: u32,
    hm_height: u32,
    // WLD-023(c): the CDLOD lattice the terrain RASTERISES. See surface_y_raster.
    cdlod_base: f32,     // ranges[0] in metres (leafSize * WGR_TERRAIN_LOD_BASE)
    cdlod_ratio: f32,    // per-level range multiplier (WGR_TERRAIN_LOD_RATIO)
    cdlod_morph: f32,    // fraction of each band spent morphing (WGR_TERRAIN_MORPH)
    cdlod_mode: f32,     // 0 = evaluate the fine surface (default), 1 = the rasterised one
    // TERRAIN-SMOOTH (former padding): runtime weight + land cell size (m). See ts_conform_offset.
    smooth_w: f32,
    land_grid: f32,
};
@group(4) @binding(0) var hm: texture_2d<f32>;
@group(4) @binding(1) var<uniform> hm_params: HmParams;

struct SnowData {
    info: vec4<f32>,
    deficits: array<f32>,
};
@group(4) @binding(2) var<storage, read> snow: SnowData;

// Sinkhole W1b: the terrain's OPEN holes (cave mouths, stairwells -- the same edges the terrain pass
// discards, see terrain.wgsl TerrainHoles): edges[i] = {nx, nz, d, last}, inside an area when
// nx*x + nz*z + d >= 0 for all its edges. Optional {0,0,ceilingY,2} makes the following
// polygon a bounded horizontal mouth, excluded from vertical daylight. Uniform (no additional storage slot).
struct CaveOpenings {
    info: vec4<f32>, // x = edge count
    edges: array<vec4<f32>, 64>,
    // WASSER-ZONEN: the sealed dry zones (terrain/mod.rs set_cave_zones), two lanes each as tw_water.wgsl
    // `insideZone`: {centre xyz, half y}, {half x, half z, cos yaw, sin yaw}; half x = 0 = unused slot.
    zones: array<vec4<f32>, 16>,
};
@group(4) @binding(3) var<uniform> cave_openings: CaveOpenings;

// WASSER-ZONEN (MrDudeX, 2026-12-03): a point inside a sealed dry zone is in a closed room (a dock under the
// sea, a bunker): no sun, no sky light, no sky in its reflections -- the way a cave far from its openings is.
// Applied where the cave estimates are used (cave_daylight here, the `cave` term in shading.wgsl), so the
// cave helpers themselves stay as they are.
// 0 outside every zone, rising to 1 within 0.5 m inside a zone's walls so a wall's outer face does not
// flip. A flooded zone is not sent, so the sea's ordinary light comes back with the water. Before every
// heightmap test: the zones stand in the sea, where there is no terrain above them.
fn cave_zone_dark(world: vec3<f32>) -> f32 {
    var dark = 0.0;
    for (var i = 0u; i < 8u; i = i + 1u) {
        let z1 = cave_openings.zones[i * 2u + 1u];
        if (z1.x <= 0.0) { continue; }
        let z0 = cave_openings.zones[i * 2u];
        let d = world - z0.xyz;
        let lx = z1.z * d.x + z1.w * d.z;
        let lz = z1.z * d.z - z1.w * d.x;
        // depth inside the box: the smallest distance to one of its six faces (negative = outside)
        let inside = min(min(z1.x - abs(lx), z1.y - abs(lz)), z0.w - abs(d.y));
        dark = max(dark, smoothstep(0.0, 0.5, inside));
    }
    return dark;
}

// How much daylight reaches a point under the terrain, as (direct sun, sky/bounce ambient):
// (1, 1) in the open, (0, 0) deep in a cave.
//
// Light enters a cave only through its openings. DIRECT sun falls straight through an opening's footprint and
// nowhere else -- a cave roof a few metres from a stairwell is still under rock, and must not catch the sun
// (or the shadows of the grass on the ground above it). What spreads from an opening into the cave is the soft
// sky and bounce light: that fades with how far a point reaches into the cave from the nearest opening --
// horizontally, and more slowly with depth straight under one. The same idea as DayZ's underground transition
// triggers, derived from the hole geometry instead of authored per cave. Above the terrain, and in the thin
// 0.05-0.25 m contact band under it, nothing changes.
fn cave_daylight2(world: vec3<f32>) -> vec2<f32> {
    return cave_light(world).xy;
}

// BLACK-UG A (2026-11-11): the DRAWN ground dips into an explosion crater (CraterField, crater_height_offset),
// but the cave test measured depth under the UNDEFORMED SurfaceY, so a soldier lying in an open crater at noon
// counted as 1-2 m underground, far from any opening, and went black. The caller hands the crater offset at the
// fragment (computed where the crater views are readable: per fragment in shader3d, per vertex -> varying in
// gpu_driven, whose fragment stage cannot bind the storage buffer); 0 = the undeformed ground = before the fix.
// Only a DIP counts: a crater's raised rim never makes a point more underground than it was.
var<private> cave_ground_dip: f32 = 0.0;
fn cave_set_ground_dip(offset: f32) {
    cave_ground_dip = clamp(offset, -64.0, 0.0);
}

// BLACK-UG B: the rim of an opening. A hole outline is a polygon (at most 16 corners on the circle), so a round
// shaft wall stands up to R * (1 - cos(pi / n)) OUTSIDE the chords -- 0.24 m on the Fab tunnel's 12.75 m shaft --
// and a wall, a pipe or a ring a little further out is still in the opening as far as the sky is concerned. Sun:
// the footprint's soft edge starts past the chord error. Sky/bounce: the reach is measured from CAVE_RIM_SKY
// outside the outline. Points further from every opening are lit exactly as before (no reach changes there).
const CAVE_RIM_SUN0: f32 = 0.25;
const CAVE_RIM_SUN1: f32 = 0.55;
const CAVE_RIM_SKY: f32 = 1.5;

// (direct sun, sky/bounce ambient, under, rim): `under` = how far below the drawn ground the point is
// (0 above / in the contact band, 1 from 0.25 m down), `rim` = 1 inside an opening or within CAVE_RIM_SKY of its
// outline, fading to 0 one metre further out. shading.wgsl uses the last two to replace the column-keyed sky
// visibility and the heightfield-traced probe GI (both see the terrain as a closed lid over the hole) by this
// estimate in and around an opening.
fn cave_light(world: vec3<f32>) -> vec4<f32> {
    if (hm_params.enabled < 0.5) {
        return vec4<f32>(1.0, 1.0, 0.0, 0.0);
    }
    // A cave roof is the authored terrain, not the camera-local soft-ground
    // footprint grid. This also keeps the retained fragment path within its
    // eight storage bindings; signed snow/mud/sand remains vertex-only there.
    // Crater dips arrive through cave_set_ground_dip (BLACK-UG A).
    let depth = bare_surface_y(world.xz) + cave_ground_dip - world.y;
    if (depth <= 0.05) {
        return vec4<f32>(1.0, 1.0, 0.0, 0.0);
    }
    // Distance in xz to the nearest opening: for a convex outline, the largest outward edge distance
    // (0 inside it). A collapsed outline (zero-length normals) is skipped, never "inside everywhere".
    var nearest = 1.0e6;
    var outside = -1.0e6;
    var valid = false;
    var bounded = false;
    let n = min(u32(max(cave_openings.info.x, 0.0)), 64u);
    for (var i = 0u; i < n; i = i + 1u) {
        let e = cave_openings.edges[i];
        // A bounded hillside mouth is not a vertical sky aperture.
        if (e.w == 2.0) { bounded = true; continue; }
        if (dot(e.xy, e.xy) >= 0.25) {
            outside = max(outside, -(e.x * world.x + e.y * world.z + e.z));
            valid = true;
        }
        if (e.w > 0.5) {
            if (valid && !bounded) {
                nearest = min(nearest, max(outside, 0.0));
            }
            outside = -1.0e6;
            valid = false;
            bounded = false;
        }
    }
    let under = smoothstep(0.05, 0.25, depth);
    // direct: inside an opening's footprint (past the chord error, with a 0.3 m soft edge), fading over the
    // first 12 m of depth
    let direct = (1.0 - smoothstep(CAVE_RIM_SUN0, CAVE_RIM_SUN1, nearest)) * (1.0 - smoothstep(4.0, 12.0, depth));
    // ambient: the reach from the nearest opening's rim
    let ambient = 1.0 - smoothstep(1.0, 9.0, max(nearest - CAVE_RIM_SKY, 0.0) + 0.35 * depth);
    let rim = 1.0 - smoothstep(CAVE_RIM_SKY, CAVE_RIM_SKY + 1.0, nearest);
    return vec4<f32>(mix(1.0, direct, under), mix(1.0, ambient, under), under, rim);
}

// BLACK-UG C: the screen-space AO weight below the drawn ground, 1 = full GTAO (the default and the look before
// the knob). Carried in the opening buffer's spare header lane as 1 - weight (terrain/mod.rs set_holes, tunable
// WGR_CAVE_GTAO), so a zero-filled buffer reads 1 and no binding or layout changes.
fn cave_gtao_weight() -> f32 {
    return clamp(1.0 - cave_openings.info.y, 0.0, 1.0);
}

// The ambient part alone (reflections, GI): see cave_daylight2.
// WASSER-ZONEN: and none of it in a closed room under the sea (cave_zone_dark) -- no sky in its glass,
// its water or its lacquer. shading.wgsl applies the same room to the lit surface (its `cave` term).
fn cave_daylight(world: vec3<f32>) -> f32 {
    return cave_daylight2(world).y * (1.0 - cave_zone_dark(world));
}

// Corner where the hole edge LINES a and b meet ({nx, nz, d}, n.p + d = 0): (x, z, 1), or z = 0
// when the two are (near) parallel -- a collapsed outline, which then takes no aperture part.
fn cave_edge_corner(a: vec4<f32>, b: vec4<f32>) -> vec3<f32> {
    let det = a.x * b.y - a.y * b.x;
    if (abs(det) < 1e-3) {
        return vec3<f32>(0.0);
    }
    return vec3<f32>((a.y * b.z - a.z * b.y) / det, (a.z * b.x - a.x * b.z) / det, 1.0);
}

// One edge a -> b of Lambert's polygon form factor (x 2 pi) about the axis `axis`: summed over a
// closed polygon lying wholly in front of p, |sum| / 2 pi is the cosine-weighted share of the
// hemisphere around `axis` that the polygon covers.
fn cave_lambert_edge(p: vec3<f32>, a: vec3<f32>, b: vec3<f32>, axis: vec3<f32>) -> f32 {
    let ra = normalize(a - p);
    let rb = normalize(b - p);
    let g = cross(ra, rb);
    let gl = length(g);
    if (gl < 1e-6) {
        return 0.0;
    }
    return acos(clamp(dot(ra, rb), -1.0, 1.0)) * (dot(g, axis) / gl);
}

// Owner report 2026-11-11 ("schwarzer Schleier", Fab tunnel shaft and craters): cave_daylight2
// for a LIT SURFACE, as (direct sun, sky ambient). Same openings, same (1, 1) above the ground;
// what changes is how an opening lets light in, now from its actual geometry rather than from a
// distance ramp:
//  * DIRECT sun: the sun ray from the point is followed up to the terrain's level; the sun
//    reaches the point when that crossing lies inside an opening (0.3 m soft edge). That is the
//    shadow of the opening's rim on the shaft wall and on the floor of a deep shaft -- the
//    distance ramp gave no sun to a shaft wall standing more than 0.3 m outside the opening's
//    polygon (a 16-gon cuts up to 0.3 m inside a round wall, the source of the saw-tooth light
//    band) and none below 12 m. Only points within 2.5 m of an opening's footprint qualify, so a
//    tunnel beside a shaft never takes sun through rock.
//  * SKY ambient: the exact form factor of each opening (Lambert's polygon formula). About the
//    surface normal when the whole opening lies in front of the surface (a shaft wall), divided
//    by the open-air sky share of that normal, (1 + n.y) / 2 -- the sky ambient already carries
//    the normal's own cosine, so the wall must not lose its back half twice. Otherwise about the
//    vertical from 0.75 m in front of the surface. Never darker than the old reach ramp, which
//    stays as the floor for what lies beside an opening (the bounce into a cave).
//  * `dip` (<= 0): how far the DRAWN ground lies below the authored terrain here (an explosion
//    crater, CraterField). A crater is an open bowl, not a cave: depth is measured from the
//    ground that is actually drawn. Callers without the soft-ground buffer pass 0.
fn cave_light_surface(world: vec3<f32>, to_sun: vec3<f32>, n: vec3<f32>, dip: f32) -> vec2<f32> {
    if (hm_params.enabled < 0.5) {
        return vec2<f32>(1.0, 1.0);
    }
    let ground = bare_surface_y(world.xz);
    let depth = ground + min(dip, 0.0) - world.y;
    if (depth <= 0.05) {
        return vec2<f32>(1.0, 1.0);
    }
    // Where the sun ray from this point rises through the terrain's level (one refinement for
    // sloped ground), and the point the sky is gathered at: 0.75 m out of the surface.
    var q = world.xz;
    let sun_up = to_sun.y > 0.02;
    if (sun_up) {
        let t0 = max(ground - world.y, 0.0) / to_sun.y;
        let q0 = world.xz + vec2<f32>(to_sun.x, to_sun.z) * t0;
        let t1 = max(bare_surface_y(q0) - world.y, 0.0) / to_sun.y;
        q = world.xz + vec2<f32>(to_sun.x, to_sun.z) * t1;
    }
    var nn = vec3<f32>(0.0, 1.0, 0.0);
    if (dot(n, n) > 1e-8) {
        nn = normalize(n);
    }
    let pa = world + nn * 0.75;
    let pa_open = pa.y >= ground - 0.05;
    let reach_out = 2.0 + 0.15 * depth;

    var nearest = 1.0e6;
    var direct = 0.0;
    var sky = 0.0;
    // Per polygon: largest outward edge distance of this point, of the sun crossing and of the
    // gather point (0 inside), and the running Lambert sum over its corners.
    var out_p = -1.0e6;
    var out_q = -1.0e6;
    var out_a = -1.0e6;
    var valid = false;
    var whole = true;
    var bounded = false;
    var first = vec4<f32>(0.0);
    var prev = vec4<f32>(0.0);
    var have_first = false;
    var c_first = vec3<f32>(0.0);
    var c_last = vec3<f32>(0.0);
    var have_corner = false;
    var lambert = 0.0;   // about the vertical, from pa
    var lambert_n = 0.0; // about the normal, from the surface point
    var behind = false;  // a corner behind the surface's tangent plane: the normal form is invalid
    let up = vec3<f32>(0.0, 1.0, 0.0);
    let open_n = (1.0 + nn.y) * 0.5;
    let n_rec = min(u32(max(cave_openings.info.x, 0.0)), 64u);
    for (var i = 0u; i < n_rec; i = i + 1u) {
        let e = cave_openings.edges[i];
        if (e.w == 2.0) { bounded = true; continue; }
        if (dot(e.xy, e.xy) >= 0.25) {
            out_p = max(out_p, -(e.x * world.x + e.y * world.z + e.z));
            out_q = max(out_q, -(e.x * q.x + e.y * q.y + e.z));
            out_a = max(out_a, -(e.x * pa.x + e.y * pa.z + e.z));
            valid = true;
        } else {
            whole = false;
        }
        if (!have_first) {
            first = e;
            have_first = true;
        } else {
            let c = cave_edge_corner(prev, e);
            if (c.z < 0.5) {
                whole = false;
            } else {
                let v = vec3<f32>(c.x, ground, c.y);
                behind = behind || dot(v - world, nn) <= 0.0;
                if (have_corner) {
                    lambert = lambert + cave_lambert_edge(pa, c_last, v, up);
                    lambert_n = lambert_n + cave_lambert_edge(world, c_last, v, nn);
                } else {
                    c_first = v;
                    have_corner = true;
                }
                c_last = v;
            }
        }
        prev = e;
        if (e.w > 0.5) {
            if (valid && !bounded) {
                let op = max(out_p, 0.0);
                nearest = min(nearest, op);
                let reach = 1.0 - smoothstep(1.0, 2.5, op);
                if (sun_up) {
                    direct = max(direct, (1.0 - smoothstep(0.0, 0.3, max(out_q, 0.0))) * reach);
                }
                let c0 = cave_edge_corner(e, first);
                if (whole && have_corner && c0.z > 0.5) {
                    let v0 = vec3<f32>(c0.x, ground, c0.y);
                    var f = abs(lambert + cave_lambert_edge(pa, c_last, v0, up)
                        + cave_lambert_edge(pa, v0, c_first, up)) * 0.15915494;
                    if (!behind && dot(v0 - world, nn) > 0.0 && open_n > 0.25) {
                        let f_n = abs(lambert_n + cave_lambert_edge(world, c_last, v0, nn)
                            + cave_lambert_edge(world, v0, c_first, nn)) * 0.15915494;
                        f = max(f, f_n / open_n);
                    }
                    if (pa_open) {
                        f = 1.0;
                    }
                    sky = sky + min(f, 1.0) * (1.0 - smoothstep(0.75, reach_out, max(out_a, 0.0)));
                }
            }
            out_p = -1.0e6;
            out_q = -1.0e6;
            out_a = -1.0e6;
            valid = false;
            whole = true;
            bounded = false;
            have_first = false;
            have_corner = false;
            lambert = 0.0;
            lambert_n = 0.0;
            behind = false;
        }
    }
    let under = smoothstep(0.05, 0.25, depth);
    let ambient = max(1.0 - smoothstep(1.0, 9.0, nearest + 0.35 * depth), min(sky, 1.0));
    return vec2<f32>(mix(1.0, direct, under), mix(1.0, ambient, under));
}

// Same buffer and evaluation as terrain.wgsl. The source parity test keeps this
// sampling identical despite the different bind-group locations of both pipelines.
fn snow_depth(world_xz: vec2<f32>) -> f32 {
    if (snow.info.w <= 0.0) { return 0.0; }
    return max(0.0, snow.info.w * snow_drift(world_xz) - snow_deficit(world_xz));
}
// Fixed world-space drifts; never camera/time noise. Keep the maximum at
// the CPU depth so culling bounds remain conservative.
fn snow_drift(world_xz: vec2<f32>) -> f32 {
    return 0.90 + 0.05 * sin(dot(world_xz, vec2<f32>(0.37, 0.81)))
                + 0.05 * sin(dot(world_xz, vec2<f32>(1.73, -0.79)));
}
// Snow pressed away by tracks/rotors at this point (deficit grid around the
// camera, edge-feathered). Kept separate from the global depth so the altitude
// snowline below can share the same carving.
fn snow_deficit(world_xz: vec2<f32>) -> f32 {
    let t = (world_xz - snow.info.xy) / max(snow.info.z, 0.125) - vec2<f32>(0.5);
    if (any(t < vec2<f32>(0.0)) || any(t >= vec2<f32>(511.0))) { return 0.0; }
    let b = vec2<u32>(floor(t));
    let f = fract(t);
    let i = b.y * 512u + b.x;
    let deficit = mix(mix(snow.deficits[i], snow.deficits[i + 1u], f.x),
                      mix(snow.deficits[i + 512u], snow.deficits[i + 513u], f.x), f.y);
    // Detail LOD only: leaving this window never deletes the persistent CPU track.
    let edge = min(min(t.x, t.y), min(511.0 - t.x, 511.0 - t.y));
    return deficit * smoothstep(0.0, 24.0, edge);
}

// The second view in this binding holds signed mud, independent of snow cover.
// Old/snow-only probe buffers are safely undeformed until a full mud view exists.
fn mud_height_offset(world_xz: vec2<f32>) -> f32 {
    if (arrayLength(&snow.deficits) < 524292u) { return 0.0; }
    let origin = vec2<f32>(snow.deficits[262144u], snow.deficits[262145u]);
    let cell = snow.deficits[262146u];
    let limit = snow.deficits[262147u];
    if (limit <= 0.0 || cell != 0.125) { return 0.0; }
    let t = (world_xz - origin) / cell - vec2<f32>(0.5);
    if (any(t < vec2<f32>(0.0)) || any(t >= vec2<f32>(511.0))) { return 0.0; }
    let b = vec2<u32>(floor(t));
    let f = fract(t);
    let i = 262148u + b.y * 512u + b.x;
    let offset = mix(mix(snow.deficits[i], snow.deficits[i + 1u], f.x),
                     mix(snow.deficits[i + 512u], snow.deficits[i + 513u], f.x), f.y);
    let edge = min(min(t.x, t.y), min(511.0 - t.x, 511.0 - t.y));
    // Negative: ruts/footprints. Positive: soil heaped beside ruts (MudField::MaxRim).
    return clamp(offset, -limit, 0.1) * smoothstep(0.0, 24.0, edge);
}

// Third signed view: sand compaction and positive loose-grain rims.
fn sand_height_offset(world_xz: vec2<f32>) -> f32 {
    if (arrayLength(&snow.deficits) < 786440u) { return 0.0; }
    let origin = vec2<f32>(snow.deficits[524292u], snow.deficits[524293u]);
    let cell = snow.deficits[524294u];
    let limit = snow.deficits[524295u];
    if (limit <= 0.0 || cell != 0.125) { return 0.0; }
    let t = (world_xz - origin) / cell - vec2<f32>(0.5);
    if (any(t < vec2<f32>(0.0)) || any(t >= vec2<f32>(511.0))) { return 0.0; }
    let b = vec2<u32>(floor(t));
    let f = fract(t);
    let i = 524296u + b.y * 512u + b.x;
    let offset = mix(mix(snow.deficits[i], snow.deficits[i + 1u], f.x),
                     mix(snow.deficits[i + 512u], snow.deficits[i + 513u], f.x), f.y);
    let edge = min(min(t.x, t.y), min(511.0 - t.x, 511.0 - t.y));
    return clamp(offset, -limit, 0.02) * smoothstep(0.0, 24.0, edge);
}
fn sand_height_gradient(world_xz: vec2<f32>, footprint: f32) -> vec2<f32> {
    // A resolved pixel differentiates the same bilinear signed field as CPU
    // support. A compulsory two-cell stencil erased narrow boot impressions
    // even when a pixel covered only millimetres. Keep that filtered stencil
    // once the footprint reaches one cell, so distant relief cannot glitter.
    if (footprint >= 0.125) {
        let h = max(0.125, footprint);
        return vec2<f32>(sand_height_offset(world_xz + vec2<f32>(h, 0.0)) - sand_height_offset(world_xz - vec2<f32>(h, 0.0)),
            sand_height_offset(world_xz + vec2<f32>(0.0, h)) - sand_height_offset(world_xz - vec2<f32>(0.0, h))) / (2.0 * h);
    }
    if (arrayLength(&snow.deficits) < 786440u) { return vec2<f32>(0.0); }
    let origin = vec2<f32>(snow.deficits[524292u], snow.deficits[524293u]);
    let cell = snow.deficits[524294u];
    let limit = snow.deficits[524295u];
    if (limit <= 0.0 || cell != 0.125) { return vec2<f32>(0.0); }
    let t = (world_xz - origin) / cell - vec2<f32>(0.5);
    if (any(t < vec2<f32>(0.0)) || any(t >= vec2<f32>(511.0))) { return vec2<f32>(0.0); }
    let b = vec2<u32>(floor(t));
    let f = fract(t);
    let i = 524296u + b.y * 512u + b.x;
    let a = snow.deficits[i];
    let c = snow.deficits[i + 512u];
    let d = snow.deficits[i + 513u];
    let e = snow.deficits[i + 1u];
    let offset = mix(mix(a, e, f.x), mix(c, d, f.x), f.y);
    var gradient = vec2<f32>(mix(e - a, d - c, f.y), mix(c - a, d - e, f.x)) / cell;
    if (offset <= -limit || offset >= 0.02) { gradient = vec2<f32>(0.0); }
    let edge = min(min(t.x, t.y), min(511.0 - t.x, 511.0 - t.y));
    var edge_gradient = vec2<f32>(0.0);
    if (edge > 0.0 && edge < 24.0) {
        let q = edge / 24.0;
        let slope = 6.0 * q * (1.0 - q) / (24.0 * cell);
        if (edge == t.x) { edge_gradient.x = slope; }
        else if (edge == t.y) { edge_gradient.y = slope; }
        else if (edge == 511.0 - t.x) { edge_gradient.x = -slope; }
        else { edge_gradient.y = -slope; }
    }
    let resolved = gradient * smoothstep(0.0, 24.0, edge)
        + clamp(offset, -limit, 0.02) * edge_gradient;
    if (footprint <= 0.0625) { return resolved; }
    let h = 0.125;
    let filtered = vec2<f32>(sand_height_offset(world_xz + vec2<f32>(h, 0.0)) - sand_height_offset(world_xz - vec2<f32>(h, 0.0)),
        sand_height_offset(world_xz + vec2<f32>(0.0, h)) - sand_height_offset(world_xz - vec2<f32>(0.0, h))) / (2.0 * h);
    return mix(resolved, filtered, smoothstep(0.0625, 0.125, footprint));
}

fn mud_height_gradient(world_xz: vec2<f32>, footprint: f32) -> vec2<f32> {
    let h = max(0.125, footprint);
    return vec2<f32>(mud_height_offset(world_xz + vec2<f32>(h, 0.0)) - mud_height_offset(world_xz - vec2<f32>(h, 0.0)),
        mud_height_offset(world_xz + vec2<f32>(0.0, h)) - mud_height_offset(world_xz - vec2<f32>(0.0, h))) / (2.0 * h);
}

// BOOM-001: explosion craters (CraterField). Two views in the shared storage buffer after the
// mud/sand views: near 0.25 m cells over 128 m, far 1 m cells over 512 m; each a header
// [originX, originZ, cell, limit] + 512*512 signed heights, then a material view of the same
// shape (soil + 256 * scorch, 0..255 each). Same cell-centre bilinear rule as CraterField::
// HeightOffsetAt, so the drawn crater is the one men and vehicles stand in. Returns
// (height, coverage): coverage fades over the window's last 24 cells.
const CRATER_NEAR: u32 = 1048592u; // deficits[] starts after the vec4 header: (4 views + rut-water vec4) - 4
const CRATER_FAR: u32 = 1572888u;
const CRATER_VIEW: u32 = 262148u;
const CRATER_END: u32 = 2097184u;
fn crater_view(base: u32, cell: f32, world_xz: vec2<f32>) -> vec2<f32> {
    let limit = snow.deficits[base + 3u];
    if (limit <= 0.0 || snow.deficits[base + 2u] != cell) { return vec2<f32>(0.0); }
    let origin = vec2<f32>(snow.deficits[base], snow.deficits[base + 1u]);
    let t = (world_xz - origin) / cell - vec2<f32>(0.5);
    if (any(t < vec2<f32>(0.0)) || any(t >= vec2<f32>(511.0))) { return vec2<f32>(0.0); }
    let b = vec2<u32>(floor(t));
    let f = fract(t);
    let i = base + 4u + b.y * 512u + b.x;
    let h = mix(mix(snow.deficits[i], snow.deficits[i + 1u], f.x),
                mix(snow.deficits[i + 512u], snow.deficits[i + 513u], f.x), f.y);
    let edge = min(min(t.x, t.y), min(511.0 - t.x, 511.0 - t.y));
    return vec2<f32>(clamp(h, -limit, 1.5), smoothstep(0.0, 24.0, edge));
}
// One load: the 512 m far view holds every crater the near view can (it contains it), so an
// empty far view means nothing to look up. sample_height runs many times per terrain pixel
// (snow cover, normals); without this gate a crater-free snowy map paid ~3 ms of buffer reads.
fn crater_active() -> bool {
    return arrayLength(&snow.deficits) >= CRATER_END && snow.deficits[CRATER_FAR + 3u] > 0.0;
}
fn crater_height_offset(world_xz: vec2<f32>) -> f32 {
    if (!crater_active()) { return 0.0; }
    let near = crater_view(CRATER_NEAR, 0.25, world_xz);
    if (near.y >= 1.0) { return near.x; }
    let far = crater_view(CRATER_FAR, 1.0, world_xz);
    return mix(far.x * far.y, near.x, near.y);
}
fn hm_load(ix: i32, iz: i32) -> f32 {
    let cx = clamp(ix, 0, i32(hm_params.hm_width) - 1);
    let cz = clamp(iz, 0, i32(hm_params.hm_height) - 1);
    return textureLoad(hm, vec2<i32>(cx, cz), 0).x;
}

// TERRAIN-SMOOTH: the drawn ground's offset from SurfaceY, twin of terrain.wgsl ts_height_offset,
// so ClipLandOn roads and ClipLandKeep plants ride the ground the terrain DRAWS. Vertex paths
// only (surface_y, lattice_y); bare_surface_y stays the authored SurfaceY for the per-fragment
// rigid-pavement and cave tests.
fn ts_conform_offset(world_xz: vec2<f32>) -> f32 {
    let w = ts_weight(world_xz, hm_params.smooth_w);
    if (w <= 0.0 || hm_params.enabled < 0.5) {
        return 0.0;
    }
    let step = ts_coarse_step(hm_params.land_grid, hm_params.terrain_grid);
    let cg = hm_params.terrain_grid * f32(step);
    let t = (world_xz - hm_params.origin) / cg;
    let b = floor(t);
    var p: array<f32, 16>;
    for (var j = 0; j < 4; j++) {
        for (var i = 0; i < 4; i++) {
            p[j * 4 + i] = hm_load((i32(b.x) + i - 1) * step, (i32(b.y) + j - 1) * step);
        }
    }
    return w * ts_offset(p, t - b, cg, world_xz);
}

// Absolute terrain height at world xz, matching Landscape::SurfaceY and the terrain
// shader's sample_height exactly (per-cell two-triangle interpolation, NOT bilinear),
// so conformed vegetation sits on the same ground the terrain pass renders.
// The bare authored height is also sampled by grounded rigid pavement FRAGMENTS.
// It intentionally excludes soft-ground displacement: rigid paving does not sink.
// Validity is separate so a missing map or clamped edge cannot license height zero.
fn bare_surface_valid(world_xz: vec2<f32>) -> bool {
    let dims = textureDimensions(hm);
    if (!(hm_params.enabled >= 0.5 && hm_params.terrain_grid > 0.0 &&
          hm_params.terrain_grid < 1000000.0) || hm_params.hm_width < 2u ||
          hm_params.hm_height < 2u || dims.x != hm_params.hm_width ||
          dims.y != hm_params.hm_height) { return false; }
    let t = (world_xz - hm_params.origin) / hm_params.terrain_grid;
    return all(t >= vec2<f32>(0.0)) &&
        all(t < vec2<f32>(f32(dims.x - 1u), f32(dims.y - 1u)));
}
fn bare_surface_y(world_xz: vec2<f32>) -> f32 {
    if (hm_params.enabled < 0.5) {
        return 0.0;
    }
    let t = (world_xz - hm_params.origin) / hm_params.terrain_grid;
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

fn rigid_ground_fragment(world_abs: vec3<f32>, authored_normal: vec3<f32>,
                         camera_relative: vec3<f32>) -> bool {
    let n2 = dot(authored_normal, authored_normal);
    // Never infer an upward authored side from derivative/fallback normals.
    if (!(n2 > 1e-8 && n2 < 1e20) ||
        !(authored_normal.y * inverseSqrt(n2) >= 0.995) ||
        !(dot(authored_normal, camera_relative) <= 0.0) ||
        !bare_surface_valid(world_abs.xz)) { return false; }
    return abs(world_abs.y - bare_surface_y(world_abs.xz)) <= 0.15;
}

fn surface_y(world_xz: vec2<f32>) -> f32 {
    if (hm_params.enabled < 0.5) { return 0.0; }
    return bare_surface_y(world_xz) + mud_height_offset(world_xz) + sand_height_offset(world_xz) + crater_height_offset(world_xz)
        + ts_conform_offset(world_xz);
}

// ---------------------------------------------------------------------------
// WLD-023(c) -- the surface the terrain RASTERISES, not the one it EVALUATES.
//
// `surface_y` above is the FULL-RESOLUTION height field. The terrain pass only evaluates
// that field at its CDLOD lattice vertices and linearly interpolates between them
// (terrain.wgsl vs_terrain: one node of world size S is tessellated into GRID_N=32 quads,
// so its vertex spacing is S/32 = one heightmap texel x 2^level). On CONVEX ground the fine
// field sits ABOVE the coarse chord, and a road pinned to the fine field therefore wins
// `depth_compare: GreaterEqual` against the ridge in front of it -- with depth_write = false
// and no depth-prepass entry, the ridge can never paint back over it. That is the road drawn
// through the mountain. A constant world-space depth bias bounds the symptom but cannot
// remove it, because the chord error grows with LOD while the bias does not.
//
// The fix is to evaluate the height field on the SAME lattice the terrain draws:
//
//   * level      L = ceil(log(dist / ranges[0]) / log(ratio)), floored at 0. This mirrors
//                  SelectCdlod (TerrainCdlod.hpp): a node is emitted at the coarsest level
//                  whose range still contains it. APPROXIMATION: the selector measures the
//                  distance to the node's AABB, we measure it to the point. The two differ
//                  by at most one node radius, i.e. only within one patch of a LOD boundary.
//   * spacing    step = terrain_grid * 2^L texels. The quadtree always halves (BuildCdlodNode),
//                  independent of cdlod_ratio, which scales the DISTANCE bands only.
//   * morph      k = clamp((dist - morphStart) / (morphEnd - morphStart)), matching
//                  CdlodMorphBand + terrain.wgsl:586-593.
//
// The lattice is anchored on heightmap texel (0,0). Real node origins are
// rootOriginTexel + n*32*2^L and rootOriginTexel is a whole number of leaves (32 texels),
// so for L <= 5 every lattice point lands on a texel index that is a multiple of 2^L --
// EXACT. Above L = 5 (spacing > 32 texels, i.e. kilometres out on any real world) the
// anchor can be off by up to 32 texels; the surface is still a chord of the right length,
// just not the same chord.
//
// The morph blend mixes the two lattice interpolants rather than reproducing the per-vertex
// snap. It is EXACT at both ends (k = 0 is the fine lattice, k = 1 is the coarse one, which
// is what a fully-morphed patch actually draws) and monotone between them.
const CDLOD_MAX_LEVEL: f32 = 12.0;

// The two-triangle interpolant of the height field on a lattice of `step` heightmap texels,
// anchored at texel (0,0). `step` = 1 reproduces surface_y bit-for-bit. The diagonal is the
// ANTI-diagonal, matching both Landscape::SurfaceY and the terrain grid mesh's index order
// (terrain/mod.rs build_grid emits [i0,i2,i1] = (x,z),(x,z+1),(x+1,z) as its first triangle).
// (`step_texels`, not `step`: `step` is a WGSL predeclared built-in function name and
// shadowing one is the class of mistake that costs a deploy here.)
fn lattice_y(world_xz: vec2<f32>, step_texels: f32) -> f32 {
    let cell = hm_params.terrain_grid * step_texels;
    let t = (world_xz - hm_params.origin) / cell;
    let base = floor(t);
    let f = t - base;
    let n = i32(step_texels);
    let ix = i32(base.x) * n;
    let iz = i32(base.y) * n;
    let y00 = hm_load(ix, iz);
    let y01 = hm_load(ix + n, iz);
    let y10 = hm_load(ix, iz + n);
    let y11 = hm_load(ix + n, iz + n);
    if (f.x <= 1.0 - f.y) {
        return y00 + (y10 - y00) * f.y + (y01 - y00) * f.x + mud_height_offset(world_xz) + sand_height_offset(world_xz) + crater_height_offset(world_xz) + ts_conform_offset(world_xz);
    }
    return y10 + (y01 - y11) - (y10 - y11) * f.x - (y01 - y11) * f.y + mud_height_offset(world_xz) + sand_height_offset(world_xz) + crater_height_offset(world_xz) + ts_conform_offset(world_xz);
}

// Absolute terrain height at world xz ON THE DRAWN SURFACE. `cam_pos` is the ABSOLUTE camera
// position (both object vertex shaders work camera-relative and already reconstruct it).
// Falls back to surface_y when the feature is off or the CDLOD description is missing, so an
// unpopulated params buffer degrades to the previous behaviour instead of to a flat world.
fn surface_y_raster(world_xz: vec2<f32>, cam_pos: vec3<f32>) -> f32 {
    if (hm_params.enabled < 0.5) {
        return 0.0;
    }
    if (hm_params.cdlod_mode < 0.5 || hm_params.cdlod_base <= 0.0 || hm_params.cdlod_ratio <= 1.0) {
        return surface_y(world_xz);
    }
    // Distance is measured to the point ON the fine surface, the same quantity
    // terrain.wgsl:582 uses to drive morph_k.
    let y_fine = surface_y(world_xz);
    let d = max(length(vec3<f32>(world_xz.x, y_fine, world_xz.y) - cam_pos), 1e-3);
    let level = clamp(ceil(log2(d / hm_params.cdlod_base) / log2(hm_params.cdlod_ratio)),
                      0.0, CDLOD_MAX_LEVEL);
    if (level < 0.5) {
        // Level 0 IS the full-resolution lattice; skip the second set of taps. This is also
        // the arm the WGR_TERRAIN_LOD_BASE pin exercises, so it must be exactly surface_y.
        let range0 = hm_params.cdlod_base;
        let ms0 = range0 * (1.0 - hm_params.cdlod_morph);
        var k0 = 0.0;
        if (range0 > ms0) {
            k0 = clamp((d - ms0) / (range0 - ms0), 0.0, 1.0);
        }
        if (k0 <= 0.0) {
            return y_fine;
        }
        return mix(y_fine, lattice_y(world_xz, 2.0), k0);
    }
    let lod_step = exp2(level);
    let range_end = hm_params.cdlod_base * pow(hm_params.cdlod_ratio, level);
    let range_prev = hm_params.cdlod_base * pow(hm_params.cdlod_ratio, level - 1.0);
    let morph_start = range_end - (range_end - range_prev) * hm_params.cdlod_morph;
    var k = 0.0;
    if (range_end > morph_start) {
        k = clamp((d - morph_start) / (range_end - morph_start), 0.0, 1.0);
    }
    let y_lod = lattice_y(world_xz, lod_step);
    if (k <= 0.0) {
        return y_lod;
    }
    return mix(y_lod, lattice_y(world_xz, lod_step * 2.0), k);
}

// Terrain height gradient (dSy/dx, dSy/dz) at world xz — the analytic derivative of
// surface_y's two-triangle interpolation (piecewise-constant per triangle). Used to tilt
// conformed vegetation normals so they follow the ground slope, matching the CPU's
// InvalidateNormals over the deformed faces. Same triangle split as surface_y.
fn surface_grad(world_xz: vec2<f32>) -> vec2<f32> {
    if (hm_params.enabled < 0.5) {
        return vec2<f32>(0.0, 0.0);
    }
    let t = (world_xz - hm_params.origin) / hm_params.terrain_grid;
    let base = floor(t);
    let ix = i32(base.x);
    let iz = i32(base.y);
    let f = t - base;
    let y00 = hm_load(ix, iz);
    let y01 = hm_load(ix + 1, iz);
    let y10 = hm_load(ix, iz + 1);
    let y11 = hm_load(ix + 1, iz + 1);
    var dhx: f32;
    var dhz: f32;
    if (f.x <= 1.0 - f.y) {
        dhx = y01 - y00;
        dhz = y10 - y00;
    } else {
        dhx = -(y10 - y11);
        dhz = -(y01 - y11);
    }
    return vec2<f32>(dhx, dhz) / hm_params.terrain_grid + mud_height_gradient(world_xz, 0.125) + sand_height_gradient(world_xz, 0.125);
}
