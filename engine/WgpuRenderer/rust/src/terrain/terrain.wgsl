// GPU terrain: a shared grid mesh instanced per node, heightmap-displaced in the
// vertex shader. Shares group 0 (the camera UBO + cascade shadow map) with the
// lit 3D pipeline, so terrain receives the same CSM shadows. The fragment shader
// blends the four surrounding land cells' detail-array layers (indexed by a
// per-cell index map) and modulates by a tiled high-frequency noise texture.

// Shares group(0) (the camera UBO + cascade shadow map) with the lit 3D
// pipeline via the frame module, so terrain receives the same CSM shadows and
// sun lighting.
// naga 30 / wgpu 30: binding_array needs its enable extension (before any #import or declaration).
enable wgpu_binding_array;

#import frame::{frame, sss_bend_occ, reverse_z, fog_factor, apply_fog_terrain, fog_sun_reach, sky_irradiance, sky_vis_ao, canopy_sky_ao, canopy_sun_shadow, cloud_sun_shadow, sky_vis_debug_on, sky_vis_debug_value, gtao_ao, gtao_debug_on, gtao_bent_normal_world, gtao_debug_colour, interior_sky_ao, interior_sky_reach, interior_rain_reach, interior_rain_coverage, interior_sky_debug_on, interior_sky_ambient_normal, normal_map_cavity, grad_scale}
#ifdef RT_SHADOW
#import frame::rt_auth_terrain
#endif
#import ground_puddles::{ground_puddle_mask, ground_puddle_land_factor, ground_puddle_rain_factor, ground_puddle_ripple_normal, puddle_noise}
#import frame::ground_sky_reflection
#import frame::wet_soil_debug_mode
#import rain_wet::{rain_wet_reach, rain_wet_darkening}
#import ground_wet::{cultivated_soil_fraction, soil_wet_amount, soil_wet_surface, soil_wet_fresnel, soil_wet_sun_specular, soil_wet_ground_reflection, soil_wet_environment_samples}
#import shadow::{shadow_strength, shadow_strength_lod}
#import lighting::{lights_contrib, eon_lambert_scale}
#import color::srgb_to_linear
#import hex_tiling::{hex_hash, hex_cells, hex_cell_uv}
#import asphalt::{asphalt_wear, AsphaltWear, asp_fbm, asp_noise}
#import terrain_smooth::{ts_weight, ts_coarse_step, ts_offset, ts_shape_gradient, ts_micro_gradient}
#import gbuffer::oct_encode
#import snow_material::{snow_powder_albedo, snow_powder_normal, snow_surface_coverage, snow_glitter, snow_wind_relief, snow_noise}
#ifdef LAWN
#import lawn::{LawnParams, LawnRay, LawnHit, lawn_pcg, lawn_rnd, lawn_vnoise, lawn_clump_noise, lawn_density_field, lawn_wind_lean, lawn_stands, lawn_pick, lawn_march, lawn_sun, lawn_atlas_uv, lawn_oct_decode, LawnShade, lawn_shade_none, lawn_ring_cover, lawn_shade_core}
#endif

struct TerrainParams {
    world_origin: vec2<f32>,
    land_grid: f32,
    terrain_grid: f32,
    hm_width: u32,
    hm_height: u32,
    land_range: u32,
    data_scale: f32,
    // Coast wet band (Stage 2c). sea_level + time (+ swash) move the damp intertidal line with
    // the water's edge; wet_height = m above the swash-moved sea level the band reaches;
    // wet_darken = albedo multiplier in the band (1 = off).
    sea_level: f32,
    time: f32,
    swash_speed: f32,
    swash_amp: f32,
    wet_height: f32,
    wet_darken: f32,
    // RFG-065: master weight for the NATIVE Enfusion ground material. 0 = the legacy
    // one-image-per-land-cell route, byte for byte. Never non-zero on a world whose
    // materials do not set `enfusion`, so this is inert everywhere but Reforger.
    enfusion_ground: f32,
    // Alpine snowline (dev weather tab): permanent cover above this height,
    // ramping over snowline_range. Negative height = off. Must stay in this
    // order after enfusion_ground: the C++/Rust ABI reads by offset.
    snowline_height: f32,
    snowline_range: f32,
    snowline_depth: f32,
    rain_wetness: f32, // cosmetic rain history [0,1], former padding at offset 72
    rain_strength: f32, // effective liquid rain, former padding at offset 76
    // TERRAIN-SMOOTH runtime weight (terrain/smooth.rs runtime_weight). Offset 80 carries the
    // wet-soil debug enum on the CPU side; only the GPU copy is overwritten (Terrain::gpu_params).
    smooth_w: f32,
    // RFG-PBR: metres per texel of the native surface map (surface_map); 0 = the land-cell index
    surface_grid: f32,
    // VBS1R-THAW (WGR_SNOW_MELT): metres the melt has taken off level open ground, how soaked the
    // cover is (slush 0..1), the meltwater standing in the hollows (0..1). All 0 = no thaw.
    snow_melt: f32,
    snow_slush: f32,
    snow_meltwater: f32,
    snow_pad: f32,
};

// Must match GRID_N in terrain/mod.rs.
const GRID_N: f32 = 32.0;

@group(1) @binding(0) var<uniform> tp: TerrainParams;
@group(1) @binding(1) var heightmap: texture_2d<f32>;
// Long-distance terrain sun-shadow mask (terrain_shadow.wgsl sweep): world-aligned
// on the heightmap grid, .r = lit factor (1 = lit, 0 = fully shadowed). One
// bilinear tap gives terrain-on-terrain self-shadowing at any range; it composes
// with CSM by max() (most-occluded wins), and terrain is never a CSM caster so the
// two never double-shadow the same ground.
@group(1) @binding(2) var shadow_mask: texture_2d<f32>;
@group(1) @binding(3) var shadow_mask_samp: sampler;
struct SnowData {
    info: vec4<f32>, // world origin xz, texel metres, undisturbed depth
    deficits: array<f32>,
};
@group(1) @binding(4) var<storage, read> snow: SnowData;

// Sinkhole W1 (port of Malprave terrainHole2 to wgpu): terrain holes -- world X/Z convex areas a hole-cutting
// object (memory-LOD `terrain_hole*` selection + roadway LOD) has cut out of the ground. Written by
// Engine::SetTerrainHoles via wgr_terrain_set_holes. edges[i] = {nx, nz, d, last}: a point is inside an area when
// nx*x + nz*z + d >= 0 for every edge of that area; last = 1 closes an area. info.x = record count (0 = no holes). Optional {0,0,ceilingY,2} precedes a bounded polygon.
struct TerrainHoles {
    info: vec4<f32>,
    edges: array<vec4<f32>, 64>,
};
@group(1) @binding(5) var<storage, read> holes: TerrainHoles;

fn in_terrain_hole(world: vec3<f32>) -> bool {
    let xz = world.xz;
    let n = min(u32(max(holes.info.x, 0.0)), 64u);
    if (n == 0u) { return false; }
    var inside = true;
    var bounded = false;
    var ceiling = 0.0;
    for (var i = 0u; i < n; i = i + 1u) {
        let e = holes.edges[i];
        // Optional record BEFORE a polygon: {0, 0, world ceiling Y, 2}.
        // It is metadata, never a zero-length edge or a polygon terminator.
        if (e.w == 2.0) {
            bounded = true;
            ceiling = e.z;
            continue;
        }
        // A collapsed edge must remain outside, never an unbounded whole-world cut.
        if (dot(e.xy, e.xy) < 0.25 || e.x * xz.x + e.y * xz.y + e.z < 0.0) { inside = false; }
        if (e.w > 0.5) {
            if (inside && (!bounded || world.y <= ceiling)) { return true; }
            inside = true;
            bounded = false;
            ceiling = 0.0;
        }
    }
    return false;
}

fn snow_depth(world_xz: vec2<f32>) -> f32 {
    if (snow.info.w <= 0.0) { return 0.0; }
    return max(0.0, snow.info.w * snow_drift(world_xz) - snow_deficit(world_xz));
}
// VBS1R-THAW (WGR_SNOW_MELT, after VBS1 Remastered's SnowThawRate / SnowThawed, 9eec9ef): how fast the
// snow at xz melts, 1 on open level ground -- unevenly, patches going before the rest (two scales of
// fixed world noise). A drift is not slower, only deeper (snow_drift): it goes last all the same.
fn thaw_hash(c: vec2<f32>) -> f32 {
    let q = vec2<u32>(vec2<i32>(c));
    var h = q.x * 1597334677u ^ q.y * 3812015801u;
    h = (h ^ (h >> 16u)) * 2246822519u;
    return f32(h ^ (h >> 13u)) / 4294967295.0;
}
fn thaw_noise(p: vec2<f32>) -> f32 {
    let b = floor(p);
    let f = fract(p);
    let w = f * f * (3.0 - 2.0 * f);
    return mix(mix(thaw_hash(b), thaw_hash(b + vec2<f32>(1.0, 0.0)), w.x),
               mix(thaw_hash(b + vec2<f32>(0.0, 1.0)), thaw_hash(b + vec2<f32>(1.0)), w.x), w.y);
}
fn snow_thaw_rate(xz: vec2<f32>) -> f32 {
    return (0.80 + 0.40 * thaw_noise(xz / 22.0 + vec2<f32>(1.7, 4.2)))
         * (0.75 + 0.50 * thaw_noise(xz / 4.3 + vec2<f32>(6.1, 2.9)));
}
// The deposited snow at xz before tracks: the drift, less what the thaw has taken (soaked through it
// settles a little, and the melt so far comes off at the rate there). Only the deposit melts; the
// permanent snowline does not. tp.snow_melt / snow_slush are 0 without a thaw: the old depth exactly.
fn snow_deposit(world_xz: vec2<f32>) -> f32 {
    let h = snow.info.w * snow_drift(world_xz);
    if (tp.snow_melt <= 0.0 && tp.snow_slush <= 0.0) { return h; }
    return max(h * (1.0 - 0.22 * tp.snow_slush) - tp.snow_melt * snow_thaw_rate(world_xz), 0.0);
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
// Alpine snowline (dev weather tab): permanent cover above snowline_height,
// ramping from first flakes to full cover over snowline_range. Negative
// height (or non-positive range) = off. This is WHERE snow lies, independent
// of the snowfall deposit above; the two combine by maximum. Shares the
// deposit drift so both snow families read as the same material.
fn snowline_depth(world_xz: vec2<f32>, world_y: f32) -> f32 {
    if (tp.snowline_height < 0.0 || tp.snowline_range <= 0.0) { return 0.0; }
    return tp.snowline_depth * snow_drift(world_xz)
        * smoothstep(tp.snowline_height, tp.snowline_height + tp.snowline_range, world_y);
}
// Total volumetric snow at a terrain point: snowfall deposit or altitude
// cover, whichever is deeper, minus track/rotor carving. Deposit-only scenes
// reduce to the old snow_depth formula exactly.
fn snow_cover(world_xz: vec2<f32>, world_y: f32) -> f32 {
    let line_depth = snowline_depth(world_xz, world_y);
    if (snow.info.w <= 0.0 && line_depth <= 0.0) { return 0.0; }
    return max(max(snow_deposit(world_xz), line_depth) - snow_deficit(world_xz), 0.0);
}
// --- OFP-SNOW-EARTH (WGR_OFP_SNOW_EARTH, per frame: tp.snow_pad bit 0, default on; =0 the cover before) ------------------
// The Whole World's snow rules on the island maps, after EARTH-SNOW (shader3d es_*, from SmartImposter's snow.glsl /
// globe.rchit, MIT, THIRD_PARTY_NOTICES 1.11). The cover is no contour and no even film: slopes that face north (OFP +z)
// hold it longer and lower and the south-facing ones lose it first; it ends in patches and tongues (noise at ~120 m and
// ~18 m moves the snowline by up to its range and the deposit by up to 2x either way); thin snow lies in patches, not
// as a grey film (sharpened up close by a ~3 m field); steep faces shed it along a noisy edge. Only the LOOK of the
// cover changes: the deposit (collision, tracks, the displaced surface and its normal) is the same depth as before.
fn ofp_rules(bit: u32) -> bool {
    return (u32(max(tp.snow_pad, 0.0) + 0.5) & bit) != 0u;
}
struct SnowShape {
    h: f32,   // the cover's depth as the look reads it (thin-set choice), m
    cov: f32, // the share of the ground under snow
};
fn snow_earth_shape(xz: vec2<f32>, world_y: f32, gn: vec3<f32>, fp: f32, dry: f32) -> SnowShape {
    // each noise only where it can show (EARTH-SNOW: the noises were most of its cost)
    let f_big = 1.0 - smoothstep(12.0, 48.0, fp);
    let f_fine = 1.0 - smoothstep(2.0, 8.0, fp);
    let f_patch = 1.0 - smoothstep(0.3, 1.2, fp);
    var n_big = 0.5;
    if (f_big > 0.0) {
        n_big = mix(0.5, thaw_noise(xz / 120.0 + vec2<f32>(91.0, 13.0)) * 0.65 + thaw_noise(xz / 53.0 + vec2<f32>(7.0, 61.0)) * 0.35, f_big);
    }
    var n_fine = 0.5;
    if (f_fine > 0.0) {
        n_fine = mix(0.5, thaw_noise(xz / 18.0 + vec2<f32>(67.0, 3.0)) * 0.65 + thaw_noise(xz / 7.7 + vec2<f32>(29.0, 41.0)) * 0.35, f_fine);
    }
    var n_patch = 0.5;
    if (f_patch > 0.0) {
        n_patch = thaw_noise(xz / 3.1 + vec2<f32>(5.0, 83.0)) * 0.6 + thaw_noise(xz / 1.3 + vec2<f32>(47.0, 19.0)) * 0.4;
    }
    // 1: faces north (holds the snow), -1: faces south; flat ground has no aspect
    let facing = clamp(gn.z * 2.5, -1.0, 1.0);
    let shift = 0.9 * facing + (n_big - 0.5) * 2.6 + (n_fine - 0.5) * 1.2;
    // (x2 per unit: a 5 cm fall thins to under a centimetre on a sunny south slope and patches out, round 2)
    let dep = snow_deposit(xz) * exp2(clamp(1.8 * shift, -5.0, 1.5));
    var line = 0.0;
    if (tp.snowline_height >= 0.0 && tp.snowline_range > 0.0) {
        line = snowline_depth(xz, world_y + tp.snowline_range * 0.6 * shift);
    }
    var o: SnowShape;
    o.h = max(max(dep, line) - snow_deficit(xz), 0.0) * dry;
    // steep faces shed it, along a noisy edge (a little harder than the even cut before: EARTH-SNOW's 0.34..0.5 slope)
    let up = gn.y - 0.05 + (n_fine - 0.5) * 0.14 + (n_patch - 0.5) * 0.06;
    var cov = snow_surface_coverage(o.h, up, 1.0);
    // thin snow in patches, not a film (EARTH-SNOW: sharpened up close)
    cov = mix(cov, smoothstep(0.3, 0.7, cov + (n_patch - 0.5) * 0.5), f_patch * (1.0 - smoothstep(0.06, 0.15, o.h)));
    o.cov = cov;
    return o;
}
fn snow_gradient(xz: vec2<f32>, world_y: f32, footprint: f32) -> vec3<f32> {
    // Resolve the trail slope over at least one projected pixel, rather than
    // letting subpixel 12.5cm track walls alias at aerial distances.
    let h = max(0.125, footprint);
    let dx = (snow_cover(xz + vec2<f32>(h, 0.0), world_y) - snow_cover(xz - vec2<f32>(h, 0.0), world_y)) / (2.0 * h);
    let dz = (snow_cover(xz + vec2<f32>(0.0, h), world_y) - snow_cover(xz - vec2<f32>(0.0, h), world_y)) / (2.0 * h);
    return vec3<f32>(-dx, 0.0, -dz);
}

// `wind`: snow_wind_relief(xz, footprint).yz -- the caller evaluates it once and shares it
fn terrain_snow_normal(xz: vec2<f32>, world_y: f32, geometric: vec3<f32>,
    footprint: f32, dry: f32, wind: vec2<f32>) -> vec3<f32> {
    // the wind's drifts and ripples (snow_wind_relief) on top of the deposited depth's own slope
    let shape = normalize(geometric + (snow_gradient(xz, world_y, footprint) - vec3<f32>(wind.x, 0.0, wind.y)) * geometric.y * dry);
    let powder = snow_powder_normal(vec3<f32>(xz.x, world_y, xz.y), shape, footprint);
    return powder;
}
// Bindless ground textures: one texture_2d per Landscape texture index, native
// size/format/mips. Indexed non-uniformly per fragment (needs the device's
// SAMPLED_TEXTURE_..._NON_UNIFORM_INDEXING feature).
@group(2) @binding(0) var ground: binding_array<texture_2d<f32>>;
@group(2) @binding(1) var ground_samp: sampler;
@group(2) @binding(2) var index_map: texture_2d<u32>;
@group(2) @binding(3) var detail: texture_2d<f32>;
@group(2) @binding(4) var ground_clamp_samp: sampler;
@group(2) @binding(5) var jitter_map: texture_2d<f32>;
#import terrain_material::{TerrainUv, TerrainMaterial, TERRAIN_SURFACE_SLOTS}
@group(2) @binding(6) var<storage, read> terrain_materials: array<TerrainMaterial>;
// RFG-PBR: a native Reforger world's surface map (palette index per texel; see surface_grid)
@group(2) @binding(7) var surface_map: texture_2d<u32>;

// TW-WATER W3b â€” Tidewater Native's wet sand (bind group 3, see shore_wet.rs). In Tidewater mode
// the coast's wetness comes from the shore simulation's wet channel, and the foam the draining
// water strands on the sand from its residue channel (Tidewater App.js terrainWetness; the
// readers are ShoreSim.js's, ported in water_tw/tw_sim.wgsl, repeated here for this group).
// With Current OP `tww.p.x` is 0 and OP's own coast wet band below is unchanged.
struct TwWet {
    regions: array<vec4<f32>, 2>, // per shore-simulation region: min xz, size (m), weight
    p: vec4<f32>,                 // x = on, y = sea level
    rain: vec4<f32>,              // RAIN-FLOW window: min xz, size (m), weight (0 = not running)
    gloss: vec4<f32>,             // dev panel live ground gloss: x gain (0 = build), y roughness (0 = class)
};
@group(3) @binding(0) var<uniform> tww: TwWet;
@group(3) @binding(1) var tw_sim_state: texture_2d_array<f32>;
@group(3) @binding(2) var tw_sim_lace: texture_2d<f32>;
// RAIN-FLOW (rain_flow.rs): r = water depth (m), g = flow speed (m/s); slot (x mod N, z mod N) holds
// absolute cell (x, z) of the window around the camera
@group(3) @binding(3) var rain_water: texture_2d<f32>;

fn rain_water_load(c: vec2<i32>, n: i32) -> vec2<f32> {
    return textureLoad(rain_water, ((c % n) + n) % n, 0).xy;
}

// (depth m, speed m/s, window weight) of the rain water at world xz; weight 0 outside the window
fn rain_water_at(xz: vec2<f32>) -> vec3<f32> {
    let w = tww.rain;
    if (w.w <= 0.0) { return vec3<f32>(0.0); }
    let rel = xz - w.xy;
    let edge = min(min(rel.x, rel.y), min(w.z - rel.x, w.z - rel.y));
    let weight = smoothstep(2.0, 12.0, edge) * w.w;
    if (weight <= 0.0) { return vec3<f32>(0.0); }
    let n = i32(textureDimensions(rain_water).x);
    let t = xz / (w.z / f32(n)) - 0.5;
    let b = floor(t);
    let f = t - b;
    let c = vec2<i32>(b);
    let v = mix(mix(rain_water_load(c, n), rain_water_load(c + vec2<i32>(1, 0), n), f.x),
                mix(rain_water_load(c + vec2<i32>(0, 1), n), rain_water_load(c + vec2<i32>(1, 1), n), f.x), f.y);
    return vec3<f32>(v, weight);
}

const TW_SIM_RES: f32 = 768.0;
const TW_LACE_TILE: f32 = 3.5;
const TW_LACE_N: i32 = 512;

fn tw_sim_inside(uv: vec2<f32>) -> f32 {
    // (W3k: 15% of the region, ~57 m, instead of Tidewater's 2%. Tidewater's one region covers its
    // whole bay, so its border never crosses the surf; OP's regions follow the camera along the
    // coast, and a 7.6 m fade drew the region's square outline across the whitewater.)
    return smoothstep(0.0, 0.15, uv.x) * smoothstep(1.0, 0.85, uv.x) * smoothstep(0.0, 0.15, uv.y) * smoothstep(1.0, 0.85, uv.y);
}

// (layer, inside x weight) of the region the point is deepest inside
fn tw_sim_pick(xz: vec2<f32>) -> vec2<f32> {
    var best = vec2<f32>(0.0, 0.0);
    for (var r = 0; r < 2; r++) {
        let uv = (xz - tww.regions[r].xy) / max(tww.regions[r].z, 1e-3);
        var k = 0.0;
        if (tww.regions[r].w > 0.0 && uv.x > 0.0 && uv.x < 1.0 && uv.y > 0.0 && uv.y < 1.0) {
            k = tw_sim_inside(uv) * tww.regions[r].w;
        }
        if (k > best.y + 1e-4) { best = vec2<f32>(f32(r), k); }
    }
    return best;
}

// bilinear state (foam, wetness, residue, flow) of region r at world xz, from 4 loads
fn tw_sim_state_at(xz: vec2<f32>, r: i32) -> vec4<f32> {
    let uv = (xz - tww.regions[r].xy) / max(tww.regions[r].z, 1e-3);
    let fp = clamp(uv * TW_SIM_RES - 0.5, vec2<f32>(0.0), vec2<f32>(TW_SIM_RES - 1.001));
    let i = vec2<i32>(floor(fp));
    let t = fract(fp);
    let a = textureLoad(tw_sim_state, i, r, 0);
    let b = textureLoad(tw_sim_state, i + vec2<i32>(1, 0), r, 0);
    let c = textureLoad(tw_sim_state, i + vec2<i32>(0, 1), r, 0);
    let d = textureLoad(tw_sim_state, i + vec2<i32>(1, 1), r, 0);
    return mix(mix(a, b, t.x), mix(c, d, t.x), t.y);
}

fn tw_lace_load(q: vec2<f32>) -> vec4<f32> {
    let fp = q / TW_LACE_TILE * f32(TW_LACE_N) - 0.5;
    let i = vec2<i32>(floor(fp));
    let t = fract(fp);
    let m = vec2<i32>(TW_LACE_N - 1);
    let a = textureLoad(tw_sim_lace, i & m, 0);
    let b = textureLoad(tw_sim_lace, (i + vec2<i32>(1, 0)) & m, 0);
    let c = textureLoad(tw_sim_lace, (i + vec2<i32>(0, 1)) & m, 0);
    let d = textureLoad(tw_sim_lace, (i + vec2<i32>(1, 1)) & m, 0);
    return mix(mix(a, b, t.x), mix(c, d, t.x), t.y);
}

// ShoreSim.js shoreSimSandFoam: foam left on the sand, 0..1 (fp: footprint in lace texels)
fn tw_sand_foam(xz: vec2<f32>, s: vec4<f32>, fp: f32) -> f32 {
    let r = s.z;
    var out = 0.0;
    if (r > 0.01) {
        let lace = tw_lace_load(xz + 11.3);
        let near = smoothstep(3.0, 1.2, fp);
        let keep = smoothstep(lace.w * 0.55, lace.w * 0.55 + 0.08, r);
        let lw = r * 0.1 + 0.06;
        let strand = (1.0 - smoothstep(lw, lw + 0.07, lace.x)) * (lace.z * 0.5 + 0.6);
        let lines = max(strand * smoothstep(0.02, 0.25, r) * keep, lace.y * keep * 0.8);
        out = mix(smoothstep(0.08, 0.6, r) * 0.12, lines, near) * 0.85;
    }
    return out;
}

// The inverse of color::srgb_to_linear, for the one place the ground path has to
// go back: the Enfusion middle tint below is applied in linear (it is a multiplier
// on radiance, RFG-071) while the ground blend stays in gamma until the fold at
// the end of fs_main. Piecewise, so it round-trips the toe exactly.
fn ground_linear_to_srgb(c: vec3<f32>) -> vec3<f32> {
    let lo = c * 12.92;
    let hi = 1.055 * pow(max(c, vec3<f32>(0.0)), vec3<f32>(1.0 / 2.4)) - 0.055;
    return select(hi, lo, c <= vec3<f32>(0.0031308));
}

fn hm_load(ix: i32, iz: i32) -> f32 {
    let cx = clamp(ix, 0, i32(tp.hm_width) - 1);
    let cz = clamp(iz, 0, i32(tp.hm_height) - 1);
    return textureLoad(heightmap, vec2<i32>(cx, cz), 0).x;
}

// World height at a world-xz, matching Landscape::SurfaceY's per-cell triangle
// interpolation (not bilinear) so surface decals stay coplanar with the mesh.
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
// shape (soil + 256 * scorch + 65536 * GRASS-FIRE flames, 0..255 each). Same cell-centre bilinear rule as CraterField::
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
// CRATER-BOUND (MrDudeX, 2026-11-19): and only near one. mod.rs crater_bound keeps a circle round
// everything the far view holds in the rut-water vec4's last three floats; one crater used to make
// every terrain pixel in the 512 m window read both views (r45e: +0.85 ms terrain colour).
fn crater_near(world_xz: vec2<f32>) -> bool {
    if (!crater_active()) { return false; }
    let c = vec3<f32>(snow.deficits[1048589u], snow.deficits[1048590u], snow.deficits[1048591u]);
    return c.z > 0.0 && distance(world_xz, c.xy) < c.z;
}
// BOOM-004 (owner, 2026-10-19: "you replaced it with a texture instead of doing a real groove"):
// a bullet's track through the snow, ray-traced. Each track is a straight cylinder of the hole's
// radius along the round's flight, from just above the snow surface down to where it struck the
// ground (SnowField::NearestBulletMarks). The snow surface is open wherever that cylinder breaks
// through it -- round for a steep shot, a long oval for a grazing one -- and a pixel there shows
// what the view ray really meets inside: the far wall of the track (its own normal, lit or in the
// shadow of the near rim depending on where the sun's ray from that point leaves the track) or,
// at the bottom, the earth the round stopped in. The 12.5 cm snow grid cannot carve a 5 cm hole;
// the drawn surface is interpolated between vertices metres apart, so no separate mesh could meet
// it -- solving the geometry where the surface is drawn is what makes the opening and the walls
// line up exactly from every side.
// [count, originX, originZ, 0] then per track (top - origin (y absolute), radius), (dir, length),
// (snowfall since, 0, 0, 0).
const SNOW_MARKS: u32 = 2097184u;
const SNOW_MARKS_END: u32 = 2097956u;
struct SnowTrack {
    open: f32,       // how much of this pixel is opening (anti-aliased edge)
    albedo: vec3<f32>, // what is seen down the track (its colour times its occlusion)
    normal: vec3<f32>, // that surface's normal
    rim: f32,        // the lip of broken crust round the opening
    slope: vec2<f32>, // the lip's outward tilt
};
// exit distance of a ray (origin inside the cylinder) from the cylinder axis A + D t, radius r
fn track_exit(o: vec3<f32>, v: vec3<f32>, A: vec3<f32>, D: vec3<f32>, r: f32) -> f32 {
    let m = o - A;
    let vd = dot(v, D);
    let md = dot(m, D);
    let qa = max(1.0 - vd * vd, 1e-6);
    let qb = 2.0 * (dot(m, v) - md * vd);
    let qc = dot(m, m) - md * md - r * r;
    let disc = max(qb * qb - 4.0 * qa * qc, 0.0);
    return (-qb + sqrt(disc)) / (2.0 * qa);
}
fn snow_bullet_tracks(world_abs: vec3<f32>, view: vec3<f32>, footprint: f32, to_sun: vec3<f32>) -> SnowTrack {
    var o: SnowTrack;
    o.albedo = vec3<f32>(1.0);
    o.normal = vec3<f32>(0.0, 1.0, 0.0);
    if (arrayLength(&snow.deficits) < SNOW_MARKS_END) { return o; }
    let count = min(u32(snow.deficits[SNOW_MARKS]), 64u);
    if (count == 0u) { return o; }
    let P = world_abs - vec3<f32>(snow.deficits[SNOW_MARKS + 1u], 0.0, snow.deficits[SNOW_MARKS + 2u]);
    let w = max(footprint, 0.001);
    for (var k = 0u; k < count; k = k + 1u) {
        let b = SNOW_MARKS + 4u + k * 12u;
        let A = vec3<f32>(snow.deficits[b], snow.deficits[b + 1u], snow.deficits[b + 2u]);
        let r = snow.deficits[b + 3u];
        let D = vec3<f32>(snow.deficits[b + 4u], snow.deficits[b + 5u], snow.deficits[b + 6u]);
        let L = snow.deficits[b + 7u];
        let m = P - A;
        // cheap reject: farther from the segment's bounding sphere than its radius + lip
        let mid = m - D * (L * 0.5);
        let reach = L * 0.5 + r * 3.0 + w * 2.0;
        if (dot(mid, mid) > reach * reach) { continue; }
        // fresh snow fills a track: gone after ~3 cm of new snowfall
        let fresh = 1.0 - smoothstep(0.0, 0.03, snow.deficits[b + 8u]);
        if (fresh <= 0.0) { continue; }
        let t = dot(m, D);
        if (t < -r || t > L + r) { continue; }
        let q = m - D * t;
        let dist = length(q);
        // the lip: crust broken and pushed up round the opening
        let lip = (1.0 - smoothstep(r, r * 2.2 + w, dist)) * smoothstep(r - w, r + w, dist) * fresh;
        o.rim = max(o.rim, lip);
        o.slope += select(vec2<f32>(0.0), q.xz / max(dist, 1e-5), dist > 1e-5) * lip;
        // the opening: this surface point lies inside the cylinder (between its ends)
        let inside = clamp((r - dist) / w + 0.5, 0.0, 1.0) * step(0.0, t) * step(t, L) * fresh;
        if (inside <= 0.0 || inside < o.open) { continue; }
        // the view ray from the surface on into the snow, to the track's far wall or its bottom
        var s = track_exit(P, view, A, D, r);
        var H = P + view * s;
        var tH = dot(H - A, D);
        var nrm = vec3<f32>(0.0);
        var earth = 0.0;
        if (tH > L) {
            // past the ground end: the bottom, where the round went into the earth
            let vd = dot(view, D);
            if (vd > 1e-4) { s = (L - t) / vd; H = P + view * s; }
            nrm = -D;
            earth = 1.0;
        } else {
            let radial = (H - A) - D * tH;
            nrm = -radial / max(length(radial), 1e-5); // the wall faces the axis
        }
        // the sun from that point: lit only if its ray leaves the track above the surface
        var lit = 0.0;
        if (dot(nrm, to_sun) > 0.0 && to_sun.y > 0.0) {
            let s2 = track_exit(H + nrm * 1e-4, to_sun, A, D, r);
            let Q = H + to_sun * s2;
            lit = smoothstep(-0.004, 0.004, Q.y - P.y);
        }
        // sky reaching down a narrow shaft: less the deeper
        let depth = max(P.y - H.y, 0.0);
        let sky = clamp(1.0 - depth / (8.0 * r), 0.2, 1.0);
        let snowCol = vec3<f32>(0.80, 0.86, 0.95); // packed snow walls take the blue of light through snow
        let soil = vec3<f32>(0.10, 0.08, 0.06);
        // direct sun is applied later from the normal; here: the share it does not get (shadowed)
        // and the sky the shaft hides
        let base = mix(snowCol, soil, earth);
        o.albedo = base * sky * mix(0.4, 1.0, lit);
        o.normal = nrm;
        o.open = inside;
    }
    return o;
}
fn crater_height_offset(world_xz: vec2<f32>) -> f32 {
    if (!crater_near(world_xz)) { return 0.0; }
    let near = crater_view(CRATER_NEAR, 0.25, world_xz);
    if (near.y >= 1.0) { return near.x; }
    let far = crater_view(CRATER_FAR, 1.0, world_xz);
    return mix(far.x * far.y, near.x, near.y);
}
// (soil, scorch, fire) 0..1 from CraterField::PackMaterial
fn crater_unpack(v: f32) -> vec3<f32> {
    let fire = floor(v / 65536.0);
    let rest = v - fire * 65536.0;
    let scorch = floor(rest / 256.0);
    return vec3<f32>(rest - scorch * 256.0, scorch, fire) / 255.0;
}
fn crater_material_view(base: u32, cell: f32, world_xz: vec2<f32>) -> vec4<f32> {
    let mb = base + CRATER_VIEW;
    if (snow.deficits[mb + 3u] <= 0.0 || snow.deficits[mb + 2u] != cell) { return vec4<f32>(0.0); }
    let origin = vec2<f32>(snow.deficits[mb], snow.deficits[mb + 1u]);
    let t = (world_xz - origin) / cell - vec2<f32>(0.5);
    if (any(t < vec2<f32>(0.0)) || any(t >= vec2<f32>(511.0))) { return vec4<f32>(0.0); }
    let b = vec2<u32>(floor(t));
    let f = fract(t);
    let i = mb + 4u + b.y * 512u + b.x;
    let m = mix(mix(crater_unpack(snow.deficits[i]), crater_unpack(snow.deficits[i + 1u]), f.x),
                mix(crater_unpack(snow.deficits[i + 512u]), crater_unpack(snow.deficits[i + 513u]), f.x), f.y);
    let edge = min(min(t.x, t.y), min(511.0 - t.x, 511.0 - t.y));
    return vec4<f32>(m, smoothstep(0.0, 24.0, edge));
}
// (soil, scorch, grass fire) 0..1 at a point.
fn crater_material(world_xz: vec2<f32>) -> vec3<f32> {
    if (!crater_near(world_xz)) { return vec3<f32>(0.0); }
    let near = crater_material_view(CRATER_NEAR, 0.25, world_xz);
    if (near.w >= 1.0) { return near.xyz; }
    let far = crater_material_view(CRATER_FAR, 1.0, world_xz);
    return mix(far.xyz * far.w, near.xyz, near.w);
}
fn crater_height_gradient(world_xz: vec2<f32>, footprint: f32) -> vec2<f32> {
    if (!crater_active()) { return vec2<f32>(0.0); }
    // two cells wide: a one-cell difference of the bilinear field shows its 0.25 m facets
    let h = max(0.5, footprint);
    return vec2<f32>(crater_height_offset(world_xz + vec2<f32>(h, 0.0)) - crater_height_offset(world_xz - vec2<f32>(h, 0.0)),
        crater_height_offset(world_xz + vec2<f32>(0.0, h)) - crater_height_offset(world_xz - vec2<f32>(0.0, h))) / (2.0 * h);
}

// BOOM-001: freshly thrown soil (linear albedo) and its micro relief, procedural: churned loam in
// three scales of clods, damp dark crevices between them, a pale dry crust on the up-facing tops,
// streaks of earth running down the slopes (`radial`: the crater's height gradient), small
// stones, and soot over the bowl (`scorch`). `p`: local metres (see the caller).
struct CraterSoil {
    rgb: vec3<f32>,
    bump: vec2<f32>,
    cover_noise: f32,
};
// Integer hash (owner, 2026-10-19: "i still saw the crater texture instead of a real crater"):
// mud_rut_hash is fract(sin(dot(p, ..)) * 43758), and the clod octaves reach p ~ 15000, where
// sin() of an argument in the millions has no precision left on the GPU -- the soil came out in
// hard-edged square blocks that read as a pasted texture. Bit mixing has no such limit.
fn crater_hash(cell: vec2<i32>) -> f32 {
    var h = bitcast<u32>(cell.x) * 1597334677u ^ bitcast<u32>(cell.y) * 3812015801u;
    h = (h ^ (h >> 16u)) * 2246822519u;
    h = (h ^ (h >> 13u)) * 3266489917u;
    h = h ^ (h >> 16u);
    return f32(h & 0x00ffffffu) / 16777215.0;
}
fn crater_noise(p: vec2<f32>) -> f32 {
    let i = vec2<i32>(floor(p));
    let f = fract(p);
    let u = f * f * (3.0 - 2.0 * f);
    return mix(mix(crater_hash(i), crater_hash(i + vec2<i32>(1, 0)), u.x),
               mix(crater_hash(i + vec2<i32>(0, 1)), crater_hash(i + vec2<i32>(1, 1)), u.x), u.y);
}
fn crater_fbm(p: vec2<f32>) -> f32 {
    return 0.5 * crater_noise(p) + 0.25 * crater_noise(p * 2.03 + vec2<f32>(5.1, 1.7))
         + 0.15 * crater_noise(p * 4.1 + vec2<f32>(2.3, 9.4)) + 0.1 * crater_noise(p * 8.3 + vec2<f32>(7.7, 3.3));
}
fn crater_soil(p: vec2<f32>, radial: vec2<f32>, up: f32, scorch: f32) -> CraterSoil {
    var o: CraterSoil;
    // clods: lumps ~25 cm and ~8 cm; crevices where the fine field is low
    let big = crater_fbm(p * 2.2);
    let clod = crater_fbm(p * 7.0 + vec2<f32>(big * 1.5));
    let crevice = smoothstep(0.45, 0.22, clod);
    // streaks along the slope: noise stretched down the fall line
    let slope = length(radial);
    let dir = select(vec2<f32>(1.0, 0.0), radial / max(slope, 1e-4), slope > 1e-3);
    let along = vec2<f32>(dot(p, dir), dot(p, vec2<f32>(-dir.y, dir.x)));
    let streak = crater_noise(vec2<f32>(along.x * 0.8, along.y * 9.0)) * smoothstep(0.05, 0.4, slope);
    // palette: dark damp loam -> mid brown -> dry tan crust
    let damp = vec3<f32>(0.045, 0.032, 0.022);
    let loam = vec3<f32>(0.098, 0.071, 0.048);
    let dry = vec3<f32>(0.215, 0.168, 0.118);
    var c = mix(damp, loam, smoothstep(0.25, 0.65, big));
    c = mix(c, dry, smoothstep(0.5, 0.95, clod) * up * (0.3 + 0.5 * big));
    c = mix(c, damp * 0.8, crevice * 0.6);
    c = mix(c, c * 0.72, streak * 0.6);
    // stones: one chance per 14 cm cell, a pale grey-beige pebble with a dark rim
    let cell = floor(p * 7.0);
    let h1 = crater_hash(vec2<i32>(cell));
    let h2 = crater_hash(vec2<i32>(cell) + vec2<i32>(7919, 104729));
    let centre = (cell + vec2<f32>(0.25 + 0.5 * h1, 0.25 + 0.5 * h2)) / 7.0;
    // (rare, small, earthy, irregular: a few stones in the soil, not eggs on it)
    let rad = (0.006 + 0.018 * h2) * step(0.86, h1);
    let dp = p - centre;
    let lumpy = length(dp) * (1.0 + 0.35 * sin(atan2(dp.y, dp.x) * 3.0 + h1 * 20.0));
    let stone = (1.0 - smoothstep(rad * 0.6, rad, lumpy)) * 0.85;
    let stoneCol = mix(vec3<f32>(0.085, 0.078, 0.068), vec3<f32>(0.15, 0.135, 0.115), h2);
    c = mix(c, stoneCol, stone);
    // soot: blotchy black over the bowl
    let soot = vec3<f32>(0.020, 0.018, 0.017) * (0.8 + 0.5 * big);
    c = mix(c, soot, clamp(scorch * (0.6 + 0.7 * big), 0.0, 0.95));
    o.rgb = c;
    // relief: clods up, crevices down, stones domed
    let e = 0.03;
    let h0 = clod - 0.6 * crevice;
    let hx = crater_fbm((p + vec2<f32>(e, 0.0)) * 7.0 + vec2<f32>(big * 1.5)) - h0 - 0.6 * crevice;
    let hz = crater_fbm((p + vec2<f32>(0.0, e)) * 7.0 + vec2<f32>(big * 1.5)) - h0 - 0.6 * crevice;
    var bump = vec2<f32>(hx, hz) * 0.9;
    if (stone > 0.0) { bump += dp / max(rad, 1e-3) * stone * 0.5; }
    o.bump = bump;
    o.cover_noise = big;
    return o;
}

// (OP, 2026-10-14) Beyond the map edge the heightfield clamps to its edge texels: an endless flat
// shelf at the edge's depth. The sea above it is drawn as open ocean (tw_water.wgsl
// materialTerrainHeightAt sinks the bed to sea level - 200 m over 400 m), so in a storm the wave
// troughs off the map dipped below that shelf and showed it as flat pale patches between the
// waves (Everon's south edge from 9975 470). The terrain follows the water's bed there -- only
// where the edge is already under the sea, so land running into a map edge is unchanged.
fn offmap_bed(world_xz: vec2<f32>, h: f32) -> f32 {
    let size = vec2<f32>(f32(tp.hm_width - 1u), f32(tp.hm_height - 1u)) * tp.terrain_grid;
    let r = world_xz - tp.world_origin;
    let outside = length(max(max(-r, r - size), vec2<f32>(0.0)));
    if (outside <= 0.0 || h >= tp.sea_level) { return h; }
    return mix(h, min(h, tp.sea_level - 200.0), smoothstep(0.0, 400.0, outside));
}

// TERRAIN-SMOOTH: the drawn ground's bounded offset from SurfaceY (shaders/terrain_smooth.wgsl).
// Twins: conform.wgsl ts_conform_offset, grass.wgsl ts_grass_offset -- same 16 loads, same call.
// Returns (offset, d/dx, d/dz of the fillet); the gradient goes to the fragment (VsOut.ts_grad).
fn ts_height_offset(world_xz: vec2<f32>) -> vec3<f32> {
    let w = ts_weight(world_xz, tp.smooth_w);
    if (w <= 0.0) {
        return vec3<f32>(0.0);
    }
    let step = ts_coarse_step(tp.land_grid, tp.terrain_grid);
    let cg = tp.terrain_grid * f32(step);
    let t = (world_xz - tp.world_origin) / cg;
    let b = floor(t);
    var p: array<f32, 16>;
    for (var j = 0; j < 4; j++) {
        for (var i = 0; i < 4; i++) {
            p[j * 4 + i] = hm_load((i32(b.x) + i - 1) * step, (i32(b.y) + j - 1) * step);
        }
    }
    return w * vec3<f32>(ts_offset(p, t - b, cg, world_xz), ts_shape_gradient(p, t - b, cg));
}

// Bends a normal by the fillet the vertex shader drew (VsOut.ts_grad, interpolated): the broad
// normal is a one-texel central difference of SurfaceY and would otherwise keep the facets.
fn ts_bend(n: vec3<f32>, g: vec2<f32>) -> vec3<f32> {
    if (all(g == vec2<f32>(0.0))) {
        return n;
    }
    return normalize(vec3<f32>(n.x - g.x * n.y, n.y, n.z - g.y * n.y));
}

// TERRAIN-SMOOTH on the fragment's ground normals: both take the fillet (`grad`, from the vertex
// shader); the fine one also takes the micro-relief, footprint-faded. Identity when the feature is off.
fn ts_ground_normals(raw: GroundNormalPair, world_xz: vec2<f32>, footprint: f32, grad: vec2<f32>) -> GroundNormalPair {
    let w = ts_weight(world_xz, tp.smooth_w);
    if (w <= 0.0) {
        return raw;
    }
    let micro = w * ts_micro_gradient(world_xz, footprint, raw.broad.y);
    return GroundNormalPair(ts_bend(raw.broad, grad), ts_bend(raw.fine, grad + micro));
}

fn sample_height(world_xz: vec2<f32>) -> f32 {
    let t = (world_xz - tp.world_origin) / tp.terrain_grid;
    let base = floor(t);
    let ix = i32(base.x);
    let iz = i32(base.y);
    let f = t - base; // f.x = x within cell, f.y = z within cell
    let y00 = hm_load(ix, iz);
    let y01 = hm_load(ix + 1, iz);
    let y10 = hm_load(ix, iz + 1);
    let y11 = hm_load(ix + 1, iz + 1);
    if (f.x <= 1.0 - f.y)
    {
        return offmap_bed(world_xz, y00 + (y10 - y00) * f.y + (y01 - y00) * f.x) + mud_height_offset(world_xz) + sand_height_offset(world_xz) + crater_height_offset(world_xz);
    }
    return offmap_bed(world_xz, y10 + (y01 - y11) - (y10 - y11) * f.x - (y01 - y11) * f.y) + mud_height_offset(world_xz) + sand_height_offset(world_xz) + crater_height_offset(world_xz);
}

// Central-difference normal at a fixed heightmap step. Taken per-fragment (not
// per-vertex) so it depends only on world position, never on the patch's LOD or
// morph state â€” that independence is what keeps even terrain evenly lit. A
// mesh/morph-derived normal ramps with camera distance within each patch and
// banded the lighting into radial stripes under grazing sun.
fn sample_normal(world_xz: vec2<f32>, step: f32) -> vec3<f32> {
    let hx0 = sample_height(world_xz - vec2<f32>(step, 0.0));
    let hx1 = sample_height(world_xz + vec2<f32>(step, 0.0));
    let hz0 = sample_height(world_xz - vec2<f32>(0.0, step));
    let hz1 = sample_height(world_xz + vec2<f32>(0.0, step));
    return normalize(vec3<f32>(-(hx1 - hx0), 2.0 * step, -(hz1 - hz0)));
}

// Resolve small mud relief against the actual pixel footprint, preserving the
// broad terrain normal and fading subpixel impressions instead of shimmering.
struct GroundNormalPair {
    broad: vec3<f32>,
    fine: vec3<f32>,
};
// The heightfield alone at a world-xz: sample_height without the mud and sand views.
fn grid_height(world_xz: vec2<f32>) -> f32 {
    let t = (world_xz - tp.world_origin) / tp.terrain_grid;
    let base = floor(t);
    let ix = i32(base.x);
    let iz = i32(base.y);
    let f = t - base;
    let y00 = hm_load(ix, iz);
    let y01 = hm_load(ix + 1, iz);
    let y10 = hm_load(ix, iz + 1);
    let y11 = hm_load(ix + 1, iz + 1);
    if (f.x <= 1.0 - f.y)
    {
        return offmap_bed(world_xz, y00 + (y10 - y00) * f.y + (y01 - y00) * f.x);
    }
    return offmap_bed(world_xz, y10 + (y01 - y11) - (y10 - y11) * f.x - (y01 - y11) * f.y);
}

fn sample_mud_normals(world_xz: vec2<f32>, step: f32, footprint: f32) -> GroundNormalPair {
    // (PERF, 2026-10-14) The broad normal's four heights at +-step and the step-scale mud/sand
    // gradients subtracted below read the SAME eight offsets; they were read twice (sample_normal,
    // then the step-scale mud and sand gradients). Read once, same arithmetic in the same order, so the
    // result is unchanged. 32 storage loads per terrain pixel.
    let hs = max(0.125, step); // the gradients' h; equal to `step` for any real terrain grid
    let px = world_xz + vec2<f32>(hs, 0.0);
    let nx = world_xz - vec2<f32>(hs, 0.0);
    let pz = world_xz + vec2<f32>(0.0, hs);
    let nz = world_xz - vec2<f32>(0.0, hs);
    let m_px = mud_height_offset(px);
    let m_nx = mud_height_offset(nx);
    let m_pz = mud_height_offset(pz);
    let m_nz = mud_height_offset(nz);
    let s_px = sand_height_offset(px);
    let s_nx = sand_height_offset(nx);
    let s_pz = sand_height_offset(pz);
    let s_nz = sand_height_offset(nz);
    let c_px = crater_height_offset(px);
    let c_nx = crater_height_offset(nx);
    let c_pz = crater_height_offset(pz);
    let c_nz = crater_height_offset(nz);
    var base: vec3<f32>;
    if (hs == step) {
        let hx0 = grid_height(nx) + m_nx + s_nx + c_nx;
        let hx1 = grid_height(px) + m_px + s_px + c_px;
        let hz0 = grid_height(nz) + m_nz + s_nz + c_nz;
        let hz1 = grid_height(pz) + m_pz + s_pz + c_pz;
        base = normalize(vec3<f32>(-(hx1 - hx0), 2.0 * step, -(hz1 - hz0)));
    } else {
        base = sample_normal(world_xz, step);
    }
    let mud_step = vec2<f32>(m_px - m_nx, m_pz - m_nz) / (2.0 * hs);
    var sand_step: vec2<f32>;
    if (step >= 0.125) {
        sand_step = vec2<f32>(s_px - s_nx, s_pz - s_nz) / (2.0 * hs);
    } else {
        sand_step = sand_height_gradient(world_xz, step);
    }
    let crater_step = vec2<f32>(c_px - c_nx, c_pz - c_nz) / (2.0 * hs);
    let delta = mud_height_gradient(world_xz, footprint) - mud_step
        + sand_height_gradient(world_xz, footprint) - sand_step
        + crater_height_gradient(world_xz, footprint) - crater_step;
    let fine = normalize(vec3<f32>(base.x - delta.x * base.y, base.y, base.z - delta.y * base.y));
    return GroundNormalPair(base, fine);
}
fn sample_mud_normal(world_xz: vec2<f32>, step: f32, footprint: f32) -> vec3<f32> {
    return sample_mud_normals(world_xz, step, footprint).fine;
}

// ---- Mud ruts: shading and tyre-tread relief inside wheel ruts -------------
// Inputs are only the signed mud field above, so the look follows the physics:
// where a wheel pressed the soil, the rut darkens, stays wet and carries a tread
// imprint. Untouched ground (rut depth 0) returns exactly what it had before.
fn mud_rut_depth(world_xz: vec2<f32>) -> f32 {
    return max(0.0, -mud_height_offset(world_xz));
}

// Far mud view (fourth signed view, MudField::SnapshotFar): 0.5 m cells over a
// 256 m window, ruts only. Lets ruts read well beyond the fine 64 m window.
// Standing water in mud ruts [0,1] (MudRutWaterLevel), one float after the four views.
fn mud_water_level() -> f32 {
    if (arrayLength(&snow.deficits) < 1048589u) { return 0.0; }
    // (VBS1R-RUTS: the integer part is the soil's dryness in sixteenths, mud_dryness; the fraction is the water)
    let raw = snow.deficits[1048588u];
    return clamp(raw - floor(raw), 0.0, 1.0);
}

// VBS1R-RUTS: 1 where the soil is dry, so a rut in it is pale DUST (not wet dark mud), 0 once it is wet enough
// for mud (MudField::Dryness, uploaded with the rut water, one float; the upload clamps it to 0..16).
fn mud_dryness() -> f32 {
    if (arrayLength(&snow.deficits) < 1048589u) { return 0.0; }
    return clamp(floor(snow.deficits[1048588u]) / 16.0, 0.0, 1.0);
}

// The pale dry earth a wheel lays bare in dust: lighter and warmer than the wet clay above.
fn dust_soil_colour(world_xz: vec2<f32>, tone: f32) -> vec3<f32> {
    let n = 0.6 * mud_rut_noise(world_xz * 2.3 + vec2<f32>(3.0, 11.0)) + 0.4 * mud_rut_noise(world_xz * 8.1 + vec2<f32>(1.9, 5.3));
    let t = clamp(0.5 * tone + 0.5 * n, 0.0, 1.0);
    return mix(vec3<f32>(0.088, 0.068, 0.047), vec3<f32>(0.158, 0.126, 0.090), t);
}

fn mud_far_depth(world_xz: vec2<f32>) -> f32 {
    if (arrayLength(&snow.deficits) < 1048588u) { return 0.0; }
    let origin = vec2<f32>(snow.deficits[786440u], snow.deficits[786441u]);
    let cell = snow.deficits[786442u];
    let limit = snow.deficits[786443u];
    if (limit <= 0.0 || cell != 0.5) { return 0.0; }
    let t = (world_xz - origin) / cell - vec2<f32>(0.5);
    if (any(t < vec2<f32>(0.0)) || any(t >= vec2<f32>(511.0))) { return 0.0; }
    let b = vec2<u32>(floor(t));
    let f = fract(t);
    let i = 786444u + b.y * 512u + b.x;
    let offset = mix(mix(snow.deficits[i], snow.deficits[i + 1u], f.x),
                     mix(snow.deficits[i + 512u], snow.deficits[i + 513u], f.x), f.y);
    let edge = min(min(t.x, t.y), min(511.0 - t.x, 511.0 - t.y));
    return clamp(-offset, 0.0, limit) * smoothstep(0.0, 16.0, edge);
}

// Distant ruts from the far view: the same darker, wetter compacted soil as up
// close plus a gentle normal from the coarse rut shape (the far terrain mesh is
// too coarse to carry the dip itself). `far` blends it in where the fine view's
// detail has faded; never darkens twice where both are present.
fn mud_far_surface(world_xz: vec2<f32>, far: f32, base: MudRutSurface) -> MudRutSurface {
    var out = base;
    if (far <= 0.0) { return out; }
    let e = 0.5;
    let depth = mud_far_depth(world_xz);
    let px = mud_far_depth(world_xz + vec2<f32>(e, 0.0));
    let nx = mud_far_depth(world_xz - vec2<f32>(e, 0.0));
    let pz = mud_far_depth(world_xz + vec2<f32>(0.0, e));
    let nz = mud_far_depth(world_xz - vec2<f32>(0.0, e));
    let near_rut = smoothstep(0.004, 0.035, max(max(depth, max(px, nx)), max(pz, nz))) * far;
    if (near_rut <= 0.0) { return out; }
    let rut = smoothstep(0.004, 0.035, depth) * far;
    // Tested in game: the near ruts' "dark and wet" read at 50-100 m as a smooth
    // pale band mirroring the sky -- a puddle, not a rut. Far off, a rut is churned
    // soil: darker and broken up (clumps ~1 m and ~0.3 m), only a little damp.
    let clump = 0.6 * mud_rut_noise(world_xz * 1.1) + 0.4 * mud_rut_noise(world_xz * 3.3 + vec2<f32>(17.0, 5.0));
    out.albedo = min(out.albedo, mix(1.0, mix(0.75, 1.0, clump), rut));
    out.wet = max(out.wet, 0.25 * rut);
    out.mud = max(out.mud, rut * 0.9);
    // Height is -depth, so the surface tilts towards the rut centre, rut walls included.
    let slope = clamp(vec2<f32>(nx - px, nz - pz) / (2.0 * e), vec2<f32>(-0.5), vec2<f32>(0.5)) * near_rut;
    out.normal = normalize(base.normal - vec3<f32>(slope.x, 0.0, slope.y));
    return out;
}

// 0 on untouched ground, 1 in a rut of ~4.5 cm or deeper.
fn mud_rut_amount(depth: f32) -> f32 {
    return smoothstep(0.004, 0.045, depth);
}

// Curvature (second derivatives) of the rut field at spacing h: (hxx, hzz, hxz).
fn mud_rut_hessian(world_xz: vec2<f32>, h: f32) -> vec3<f32> {
    let c = mud_height_offset(world_xz);
    let px = mud_height_offset(world_xz + vec2<f32>(h, 0.0));
    let nx = mud_height_offset(world_xz - vec2<f32>(h, 0.0));
    let pz = mud_height_offset(world_xz + vec2<f32>(0.0, h));
    let nz = mud_height_offset(world_xz - vec2<f32>(0.0, h));
    let pp = mud_height_offset(world_xz + vec2<f32>(h, h));
    let pn = mud_height_offset(world_xz + vec2<f32>(h, -h));
    let np = mud_height_offset(world_xz + vec2<f32>(-h, h));
    let nn = mud_height_offset(world_xz + vec2<f32>(-h, -h));
    return vec3<f32>((px - 2.0 * c + nx) / (h * h), (pz - 2.0 * c + nz) / (h * h),
                     (pp - pn - np + nn) / (4.0 * h * h));
}

// Rut direction from the curvature of the rut field: across a rut the soil
// bends sharply, along it barely at all. Two scales are combined so lumps in
// an uneven rut bottom do not swing the direction around. xy = unit direction
// of travel along the rut, z = confidence 0..1 (low in pits, lumps, flat ground).
fn mud_rut_along(world_xz: vec2<f32>) -> vec3<f32> {
    let k = mud_rut_hessian(world_xz, 0.125) * 0.4 + mud_rut_hessian(world_xz, 0.3) * 0.6;
    let hxx = k.x;
    let hzz = k.y;
    let hxz = k.z;
    let spread = sqrt((hxx - hzz) * (hxx - hzz) + 4.0 * hxz * hxz);
    let mean = 0.5 * (hxx + hzz);
    // Axis of the strongest bend (by magnitude) is "across"; travel is perpendicular.
    var theta = 0.5 * atan2(2.0 * hxz, hxx - hzz);
    if (abs(mean - 0.5 * spread) > abs(mean + 0.5 * spread)) {
        theta = theta + 1.5707963;
    }
    let across = vec2<f32>(cos(theta), sin(theta));
    var along = vec2<f32>(-across.y, across.x);
    // Canonical sign so neighbouring pixels agree and the tread pattern stays continuous.
    if (along.x < 0.0 || (along.x == 0.0 && along.y < 0.0)) {
        along = -along;
    }
    let anisotropy = clamp(spread / max(abs(hxx) + abs(hzz), 1e-4), 0.0, 1.0);
    let confidence = smoothstep(0.55, 0.9, anisotropy) * smoothstep(0.2, 0.9, spread);
    return vec3<f32>(along, confidence);
}

fn mud_rut_hash(p: vec2<f32>) -> f32 {
    return fract(sin(dot(p, vec2<f32>(127.1, 311.7))) * 43758.5453);
}

fn mud_rut_noise(p: vec2<f32>) -> f32 {
    let i = floor(p);
    let f = fract(p);
    let u = f * f * (3.0 - 2.0 * f);
    return mix(mix(mud_rut_hash(i), mud_rut_hash(i + vec2<f32>(1.0, 0.0)), u.x),
               mix(mud_rut_hash(i + vec2<f32>(0.0, 1.0)), mud_rut_hash(i + vec2<f32>(1.0, 1.0)), u.x), u.y);
}

// Small relief inside a rut, metres (<= 0): chevron tyre-lug imprints (angled
// away from the rut's centre seam, like an off-road tread), broken up and smeared
// by the soil, plus squeezed clumps. `side_sign` is +1/-1 for the two halves of
// the rut; `crisp` 1 = fresh rut with a clear tread, 0 = deep churned slop. Purely visual (a few mm); collision keeps the physical rut depth.
fn mud_rut_detail_height(p: vec2<f32>, along: vec3<f32>, side_sign: f32, rut: f32, crisp: f32) -> f32 {
    let dir = along.xy;
    let side = vec2<f32>(-dir.y, dir.x);
    let travel = dot(p, dir) * 7.0 + side_sign * dot(p, side) * 2.6;  // ~7 lugs/m, chevron
    let w = fract(travel);
    let lug = smoothstep(0.0, 0.12, w) * (1.0 - smoothstep(0.38, 0.55, w));
    // Mud smears and fills the imprint unevenly.
    let smear = 0.35 + 0.65 * smoothstep(0.2, 0.65, mud_rut_noise(p * 2.5 + vec2<f32>(7.3, 1.9)));
    let clumps = mud_rut_noise(p * 11.0);
    // Churned slop: fist-sized lumps and smeared ribs where the tread is gone
    // (second pass after in-game test: the floor read as a smooth even band).
    let churn = mud_rut_noise(p * 4.5 + vec2<f32>(3.7, 9.1)) * 0.6 + mud_rut_noise(p * 9.5 + vec2<f32>(1.3, 4.4)) * 0.4;
    return -rut * (0.008 * lug * smear * along.z * crisp + 0.005 * clumps + 0.011 * churn * (1.0 - 0.7 * crisp));
}

struct MudRutSurface {
    normal: vec3<f32>,
    albedo: f32,   // multiplier for the ground colour
    wet: f32,      // minimum soil wetness inside the rut
    mud: f32,      // 0..1 how much the ground colour is replaced by bare wet mud
    water: f32,    // 0..1 standing water in the rut floor
};

// Tested in game: a rut that only darkened the ground texture read as "pressed
// dark grass" on meadows. A wheel tears the turf: the rut floor is bare wet
// mud, the ridges churned soil with tufts of grass, the edge ragged. The mud
// colour is grey-brown clay, linear; tone 0 = dark wet floor, 1 = lighter slick.
fn mud_soil_colour(world_xz: vec2<f32>, tone: f32) -> vec3<f32> {
    let n = 0.6 * mud_rut_noise(world_xz * 1.7) + 0.4 * mud_rut_noise(world_xz * 6.3 + vec2<f32>(5.3, 1.9));
    let t = clamp(0.55 * tone + 0.45 * n, 0.0, 1.0);
    return mix(vec3<f32>(0.040, 0.031, 0.022), vec3<f32>(0.105, 0.085, 0.064), t);
}

// Soil a tyre pushed aside: churned, clumpy, wet ridges beside the rut (positive
// mud offset). Identity where the ground was never heaped.
fn mud_ridge_surface(world_xz: vec2<f32>, n: vec3<f32>, fade: f32, base: MudRutSurface) -> MudRutSurface {
    var out = base;
    let offset = mud_height_offset(world_xz);
    let heap = max(0.0, offset);
    let ridge = smoothstep(0.003, 0.035, heap);
    // Mud smeared over the turf at the very edge of the disturbance (the rut lip
    // and the toe of the ridge): no hard line between bare mud and grass.
    let smear_n = mud_rut_noise(world_xz * 5.0 + vec2<f32>(6.0, 2.0));
    let disturbed = smoothstep(0.0006, 0.005, abs(offset)) * (1.0 - ridge);
    out.mud = disturbed * mix(0.25, 0.75, smear_n);
    out.wet = max(out.wet, 0.4 * disturbed);
    if (ridge <= 0.0) {
        return out;
    }
    out.albedo = mix(1.0, 0.9, ridge);
    out.wet = 0.55 * ridge;
    // Churned soil with tufts of torn turf left in it: mostly mud, broken up.
    let tufts = mud_rut_noise(world_xz * 7.0 + vec2<f32>(11.0, 3.0));
    out.mud = max(out.mud, ridge * mix(0.45, 0.9, smoothstep(0.35, 0.65, tufts)));
    if (fade <= 0.0) {
        return out;
    }
    // Lumpy clods: two octaves of noise, a few mm to ~1.5 cm.
    let e = 0.01;
    let p = world_xz;
    let h = mud_ridge_lumps(p, ridge);
    let dhx = (mud_ridge_lumps(p + vec2<f32>(e, 0.0), ridge) - h) / e;
    let dhz = (mud_ridge_lumps(p + vec2<f32>(0.0, e), ridge) - h) / e;
    let slope = clamp(vec2<f32>(dhx, dhz), vec2<f32>(-0.8), vec2<f32>(0.8)) * fade;
    out.normal = normalize(n - vec3<f32>(slope.x, 0.0, slope.y));
    // Clod tops catch light, the gaps between them are dark and wet.
    out.albedo = out.albedo * (0.72 + 0.4 * clamp(h / 0.02, 0.0, 1.0));
    return out;
}

// Second pass (in game the ridges read as a plain stripe): chunky broken clods,
// ~10-20 cm across and up to ~2.5 cm proud, over the finer crumbs.
fn mud_ridge_lumps(p: vec2<f32>, ridge: f32) -> f32 {
    let clod = smoothstep(0.35, 0.8, mud_rut_noise(p * 6.0 + vec2<f32>(4.2, 0.6)));
    return ridge * (0.016 * clod + 0.006 * mud_rut_noise(p * 9.0) + 0.004 * mud_rut_noise(p * 23.0 + vec2<f32>(3.1, 7.7)));
}

// view: unit vector from the surface towards the camera. fade: 1 near, 0 far.
fn mud_rut_surface(world_xz: vec2<f32>, n: vec3<f32>, view: vec3<f32>, fade: f32) -> MudRutSurface {
    var out: MudRutSurface;
    out.normal = n;
    out.albedo = 1.0;
    out.wet = 0.0;
    out.mud = 0.0;
    out.water = 0.0;
    let depth = mud_rut_depth(world_xz);
    let rut = mud_rut_amount(depth);
    if (rut <= 0.0) {
        return mud_ridge_surface(world_xz, n, fade, out);
    }
    // Compacted, water-squeezed soil: wet even after the rain stops. The turf is
    // torn off the floor (bare mud); a shallow fresh rut keeps a ragged fringe of
    // flattened grass at its edge.
    let ragged = mud_rut_noise(world_xz * 9.0 + vec2<f32>(2.0, 8.0)) - 0.5;
    out.mud = smoothstep(0.004, 0.022, depth + ragged * 0.012) * 0.92;
    out.albedo = mix(1.0, 0.9, rut);
    out.wet = 0.8 * rut;
    // Standing water in the deepest stretches of the rut while the soil is soaked
    // (mud_water_level(), from the mud field's wetness): the fuller, the shallower the
    // ruts that hold it. Broken into pools along the rut by the floor's low spots.
    // Tested in game: one even water line along every deep rut. Now pools come and
    // go: stretches of a few metres stay dry however deep, others are low spots
    // that hold water even in shallower ruts, and the edge of each pool wanders.
    let level = mud_water_level();
    if (level > 0.0) {
        let pool = mud_rut_noise(world_xz * 0.33 + vec2<f32>(7.0, 19.0));
        let low = mud_rut_noise(world_xz * 1.2 + vec2<f32>(13.0, 4.0)) - 0.5;
        let fill = mix(0.11, 0.045, level) + (0.5 - pool) * 0.08;
        out.water = smoothstep(fill, fill + 0.015, depth + low * 0.03) * level
                  * smoothstep(0.36, 0.5, pool);
    }
    if (fade <= 0.0) {
        return out;
    }
    let along = mud_rut_along(world_xz);
    // Which half of the rut this is: the rut field rises away from its centre.
    let g = 0.125;
    let rise = vec2<f32>(mud_height_offset(world_xz + vec2<f32>(g, 0.0)) - mud_height_offset(world_xz - vec2<f32>(g, 0.0)),
                         mud_height_offset(world_xz + vec2<f32>(0.0, g)) - mud_height_offset(world_xz - vec2<f32>(0.0, g)));
    let side_sign = select(-1.0, 1.0, dot(rise, vec2<f32>(-along.y, along.x)) >= 0.0);
    // Single-step parallax: shift the detail lookup along the view ray by the
    // relief depth, so lug imprints read as recessed rather than painted on.
    // Deep, repeatedly churned ruts are smeared slop: the tread fades out with depth.
    // Tread prints sit on the rut floor; the steep walls are smeared, not printed.
    let wall = length(rise) / (2.0 * g);
    let crisp = (1.0 - smoothstep(0.10, 0.17, depth)) * smoothstep(0.3, 0.7, along.z)
              * (1.0 - smoothstep(0.12, 0.35, wall));
    let h0 = mud_rut_detail_height(world_xz, along, side_sign, rut, crisp);
    let p = world_xz + view.xz * h0 / max(view.y, 0.3);
    let e = 0.01;
    let h = mud_rut_detail_height(p, along, side_sign, rut, crisp);
    let dhx = (mud_rut_detail_height(p + vec2<f32>(e, 0.0), along, side_sign, rut, crisp) - h) / e;
    let dhz = (mud_rut_detail_height(p + vec2<f32>(0.0, e), along, side_sign, rut, crisp) - h) / e;
    let slope = clamp(vec2<f32>(dhx, dhz), vec2<f32>(-0.7), vec2<f32>(0.7)) * fade;
    out.normal = normalize(n - vec3<f32>(slope.x, 0.0, slope.y));
    // Cavity: the bottoms of lug imprints catch less light.
    out.albedo = out.albedo * (1.0 + clamp(h / 0.02, -1.0, 0.0) * 0.25 * fade);
    // Not one even colour: darker water-logged patches and lighter slick streaks
    // drawn out along the direction of travel (smeared by the tyres).
    let dir = along.xy;
    let q = vec2<f32>(dot(world_xz, dir) * 0.8, dot(world_xz, vec2<f32>(-dir.y, dir.x)) * 5.0);
    let streak = smoothstep(0.55, 0.85, mud_rut_noise(q + vec2<f32>(2.0, 7.0))) * along.z;
    let soak = smoothstep(0.45, 0.75, mud_rut_noise(world_xz * 1.3 + vec2<f32>(8.0, 3.0)));
    out.albedo = out.albedo * mix(1.0, mix(0.78, 1.0, 1.0 - soak) * (1.0 + 0.22 * streak), rut * fade);
    out.wet = out.wet * mix(1.0, 0.85 + 0.15 * soak, fade);
    return out;
}

// Index-map entry for a land cell, clamped to the map (row = z, column = x;
// same orientation as the heightmap and Landscape::GetTexture(z, x)). Bits
// 0-14 = ground-array layer; bit 15 = clamped transition tile (GL33's
// ClampU|ClampV: the texture maps exactly once onto its cell, edges extended,
// instead of tiling).
const CELL_LAYER_MASK: u32 = 0x7fffu;
const CELL_CLAMPED: u32 = 0x8000u;

fn surface_entry(texel: vec2<i32>) -> u32 {
    let dim = vec2<i32>(textureDimensions(surface_map));
    return textureLoad(surface_map, clamp(texel, vec2<i32>(0), dim - vec2<i32>(1)), 0).x;
}

fn cell_entry(cell: vec2<i32>) -> u32 {
    let cx = clamp(cell.x, 0, i32(tp.land_range) - 1);
    let cz = clamp(cell.y, 0, i32(tp.land_range) - 1);
    return textureLoad(index_map, vec2<i32>(cx, cz), 0).x;
}

// One land cell's contribution to the ground blend. Simple (tileable) layers
// sample at the global one-period-per-cell UV, so where neighbouring cells
// share a layer the blend stays an exact no-op. Clamped transition tiles
// sample in their own cell's [0,1] frame through the edge-extending sampler:
// a neighbour's contribution near the shared border is then that tile's
// matching edge row, not its wrapped-around opposite edge (which both smeared
// the wrong ground type across the border and put the tile's own wrap seam on
// the cell edge). Explicit gradients keep mip selection continuous across the
// frame switch and keep the call legal in non-uniform control flow.
// WGR_TERRAIN_JITTER=0 removes the per-cell UV offset entirely. An ABLATION: the offset is a
// piecewise-BILINEAR warp of the tiling UV, and a bilinear field has a crease along every cell
// boundary -- which is a candidate for the square lattice reported on Desert Island's sand.
override jitter_scale: f32 = 1.0;
// GROUND-PBR-DLSS: the fraction of the render-scale LOD bias (grad_scale) the photographed ground
// sets keep. The REN-TEMP-001D bias sharpens every ground tap by log2(render scale) so the upscaled
// image keeps native texel density; on the gravel set (2 m repeats of centimetre pebbles, a
// high-contrast _nohq and POM on top) that pushes the taps one mip under the pixel footprint, the
// sub-pixel jitter then reads a different pebble every frame, and DLSS can only average that noise
// into a smear. 0 = no bias on the sets (default); 1 = the full bias (WGR_GROUND_PBR_DLSS_BIAS=1).
override gp_dlss_bias: f32 = 0.0;

// (PERF, 2026-10-14) the alpha of the last layer sample_cell read: on a legacy layer it carries the
// Tidewater share (tw_cell), which took a second fetch of the same texel per cell before
var<private> tw_last_alpha: f32 = 0.0;
#ifdef GROUND_POM_ALL
// GROUND-POM-ALL: the self-shadow of an OFP layer's own relief (sample_authored_cell), joins gp_shadow in fs_main
var<private> ofp_rel_sh: f32 = 0.0;
#endif

fn sample_cell(entry: u32, cell: vec2<f32>, tile_uv: vec2<f32>,
               ddx: vec2<f32>, ddy: vec2<f32>) -> vec3<f32> {
    let layer = entry & CELL_LAYER_MASK;
    var t: vec4<f32>;
    if ((entry & CELL_CLAMPED) != 0u)
    {
        t = textureSampleGrad(ground[layer], ground_clamp_samp, tile_uv - cell, ddx, ddy);
    } else {
        t = textureSampleGrad(ground[layer], ground_samp, tile_uv, ddx, ddy);
    }
    tw_last_alpha = t.a;
    return t.rgb;
}

#ifdef OFP_GROUND_ARH
// OFP-GROUND-PBR (2026-11-28): a retail OFP layer's AO / roughness / height, derived from its own image at deploy
// time (bake_retail_ground_pbr.py, @OP_RetailHD) and bound on the layer's `mask` lane, which only the authored
// (surface_count > 0) route reads otherwise (TerrainWgpu.cpp). What the last sample_authored_cell read:
// x = roughness, y = 1 where the layer has one (0 = none: the albedo class stays, as before).
var<private> ofp_last_arh: vec2<f32> = vec2<f32>(1.0, 0.0);
// OFP-GROUND-RELIEF (2026-11-29, owner: "the ground glare makes the ground texture look flat"): the layer's cavity as
// an ALBEDO factor (ARH alpha x 2; bake v2 stores it divided by its own mean, so the mips average it to 1 and only the
// contrast moves: crevices between clods and stones darken in the sun too, not only in the ambient). Strength
// WGR_OFP_GROUND_CAVITY (percent, default 100; 0 = before, and the setting for a v1 pack, whose alpha is height).
var<private> ofp_last_cav: f32 = 1.0;

// The ARH texel in the layer's own UV (the frame sample_cell reads); returns the AO to apply: full near, eased off
// past 60..300 m where one texel covers many pixels and the cavity would only grey the ground.
fn ofp_arh_sample(material: TerrainMaterial, cell: vec2<f32>, uv: vec2<f32>, ddx: vec2<f32>, ddy: vec2<f32>,
                  view_pos: vec3<f32>) -> f32 {
    ofp_last_arh = vec2<f32>(1.0, 0.0);
    ofp_last_cav = 1.0;
    if (material.mask == 0u || material.surface_count != 0u || material.enfusion != 0u) {
        return 1.0;
    }
    var t: vec4<f32>;
    if ((material.legacy & CELL_CLAMPED) != 0u) {
        t = textureSampleGrad(ground[material.mask], ground_clamp_samp, uv - cell, ddx, ddy);
    } else {
        t = textureSampleGrad(ground[material.mask], ground_samp, uv, ddx, ddy);
    }
    ofp_last_arh = vec2<f32>(t.g, 1.0);
    ofp_last_cav = clamp(mix(1.0, 2.0 * t.a, f32(#{OFP_GROUND_CAVITY}) * 0.01), 0.3, 1.5);
    return mix(1.0, t.r, 0.5 * (1.0 - smoothstep(60.0, 300.0, length(view_pos))));
}
#endif

// --- (OP, 2026-10-13) Tidewater's beach sand, per pixel -------------------------------------------
//
// Owner: "the sand looks nothing like in tidewater" (matthewcosier/tidewater, island-expansion,
// src/world/Terrain.js). The baked layer (TerrainWgpuTidewaterGround.cpp) only recoloured OFP's
// sand image -- a 12.5 m photo stretched over the cell, its own grain blurred to nothing. Tidewater's
// sand is built per pixel: pale coral sand in macro drifts, grain at two scales, wind ripples, shell
// grit and a wrack line on the high-water band, damp sand below the berm, swash marks, ripple
// fields on the seabed, and a micro relief that lights all of it. This is that, ported.
//
// The layer's alpha carries the sand share (1 on pure sand, per pixel on a transition), read only
// where the material sets TWS_FLAG. Tidewater reads its noise from a baked detail texture; here it
// is value noise at the same scales, the fine octaves on a 64 m wrapped lattice (f32 keeps
// millimetres there), and every term finer than a few pixels fades to its mean by footprint --
// the ripples and the grain must not alias (DLSS turns aliasing into drift).
// (OP, 2026-10-13) Every OFP ground layer, not only sand and rock (owner: "could you do a do over of all
// ofp ground textures this way?"). A legacy layer names up to two surface KINDS (bits 16..19 and
// 20..23 of puddle_flags; TerrainWgpuTidewaterGround.cpp KindOf), the per-pixel share of the first in
// its alpha, the first kind's OFP mean colour (linear) in middle_color and the second's in
// (detail_scale, middle_scale, middle_blend), and Tidewater's detail heights as ground layer `middle`
// -- all Enfusion-only fields, free on a legacy layer. Kind 0 keeps OFP's own image (roads, runways,
// concrete, village ground).
const TWK_SAND: u32 = 1u;
const TWK_ROCK: u32 = 2u;
const TWK_GRASS: u32 = 3u;
const TWK_FOREST: u32 = 4u;
const TWK_GRAVEL: u32 = 5u;
const TWK_DIRT: u32 = 6u;
const TWK_FIELD: u32 = 7u;
// GROUND-PBR-ALL: Kolgujev tundra and peat (their own far colour and procedural cover, not generic dirt)
const TWK_MOOR: u32 = 8u;
const TWK_PEAT: u32 = 9u;
const TWK_COUNT: u32 = 10u;

// --- EVERON-LOOK (2026-11-21, owner look feedback; terrain/mod.rs passes them, each its own A/B switch) ---------------
// gp_grass_desat: the grass kind's ground colour pulled toward its own luminance by this share (WGR_GROUND_GRASS_DESAT,
//   default 0.5: the owner asked 30 %, then another 20 % out; 0 = before). Applied where the grass ground's colour is decided: the
//   photographed set (ground_pbr), the near Tidewater meadow (tw_cover) and its far colour (tw_far_kind). The OFP
//   grass blades take the same share (grass.wgsl look2), so they keep matching the ground they stand on.
// gp_dirt_var: bare soil's large- and mid-scale variation and contrast (WGR_GROUND_DIRT_VAR, default 1; 0 = before):
//   gp_soil_grade, on the soil inside the grass ground (the grass set's grass_soil variant and the meadow's soil
//   patches: the "dirt" of the owner's pose 1, an Everon tn meadow) and on the bare-soil kinds (field: pol / sp, dirt).
// gp_asphalt2: the runway tiles' procedural asphalt wear (WGR_ROAD_ASPHALT2, default 1; asphalt.wgsl).
override gp_grass_desat: f32 = 0.0;
override gp_dirt_var: f32 = 0.0;
override gp_asphalt2: f32 = 0.0;

fn gp_desat(c: vec3<f32>, k: f32) -> vec3<f32> {
    let l = dot(c, vec3<f32>(0.2126, 0.7152, 0.0722));
    return max(mix(c, vec3<f32>(l), clamp(k, 0.0, 1.0)), vec3<f32>(0.0));
}

struct TwCell {
    ka: u32,
    kb: u32,
    a: f32,
    ca: vec3<f32>,
    cb: vec3<f32>,
    det: u32,
};

fn tw_cell(entry: u32, alpha: f32) -> TwCell {
    let material = terrain_materials[entry & CELL_LAYER_MASK];
    var o: TwCell;
    o.ka = (material.puddle_flags >> 16u) & 15u;
    o.kb = (material.puddle_flags >> 20u) & 15u;
    o.a = 0.0;
    o.ca = material.middle_color;
    o.cb = vec3<f32>(material.detail_scale, material.middle_scale, material.middle_blend);
    o.det = material.middle;
    if (o.ka == 0u) { return o; }
    o.a = alpha;
#ifdef GROUND_PBR
    // a layer that carries a photographed set (TerrainWgpu.cpp, GROUND-PBR): the set is per kind, so
    // any of the four cells that names it serves the pixel
    if (material.surface_normals[0] != 0u && material.surfaces[0] != 0u) {
        gp_entry = (entry & CELL_LAYER_MASK) + 1u;
        // GROUND-PBR-PER-KIND: and per kind, so each kind of the pixel finds ITS set (see gp_kind_set)
        if (material.surface_normals[0] < 13u) {
            gp_kind_set[material.surface_normals[0]] = (entry & CELL_LAYER_MASK) + 1u;
        }
    }
#ifdef GROUND_POM_ALL
    // GROUND-POM-ALL: the kind this layer carries no set for (its second, on an edge layer) borrows one from a layer
    // that does (TerrainWgpu.cpp, surface_normals[5] = 1 + that material), unless a cell here already names one
    let fb = material.surface_normals[5];
    if (fb != 0u) {
        let fk = terrain_materials[fb - 1u].surface_normals[0];
        if (fk != 0u && fk < 13u && terrain_materials[fb - 1u].surfaces[0] != 0u && gp_kind_set[fk] == 0u) {
            gp_kind_set[fk] = fb;
        }
    }
#endif
#endif
    return o;
}

#ifdef GROUND_PBR
// --- GROUND-PBR (on by default, WGR_GROUND_PBR=0 off; 2026-11-06) ---------------------------------------------------
//
// Owner: "make sure the ground texture of the forest floor is replaced with something better, make
// sure it has normals and everything" and "make sure if new ground textures are used that they do
// not do tiling!!!". The retail ground is one image per 50 m cell, so a photo baked into it was lost
// to the stretch (memory cc0-ground-swap-no-gain). Here photographed sets are tiled in METRES of
// world space for one Tidewater kind (ground_pbr.json): albedo, a _nohq normal map (A = x, G = y
// down, the engine's layout), AO / roughness / height. Against repetition:
//   * every which is sampled through hex-tiling (Mikkelsen 2022, "Practical Real-Time Hex-Tiling",
//     JCGT 11(2)): three taps per pixel from the three hex cells around it, each cell with its own
//     random offset and rotation, blended by sharpened barycentric weights times height, so no two
//     neighbouring cells repeat and the seams follow the ground's own relief;
//   * up to three sets (base, variant, variant2: litter, moss, leaves) are placed by low-frequency
//     noise (47 m / 173 m) with height-blended edges;
//   * a macro layer of brightness, hue and wetness at tens of metres;
//   * the scale coarsens with distance (cross-faded 18..45 m), so no grid shows at mid range.
// Compiled out when the switch is off, so other ground and the default renderer pay nothing
// (shader-occupancy-dominates). GROUND_PBR_PLAIN (WGR_GROUND_PBR_HEX=0) samples each which once
// instead of through hex-tiling: the anti-tiling A/B.
var<private> gp_entry: u32 = 0u; // 1 + the material that carries the sets, 0 = none at this pixel
// GROUND-PBR-PER-KIND (owner 2026-11-10: retail-looking 50 m squares beside the photo ground, Everon
// from 750 m): gp_entry is ONE set per pixel -- the last of the four blended cells that carries one.
// Where the four cells carry sets of two kinds (grass beside forest, field beside grass) the other
// kind fell back to tw_far_kind, the retail layer's mean colour, and which kind won flipped on the
// half-cell lines of the four-cell neighbourhood: a hard 50 m square lattice the cell cross-fade
// (blend_width) never touches. gp_kind_set holds 1 + the set's material per KIND, so both kinds of a
// pixel take their own photographed set. WGR_GROUND_PBR_PER_KIND=0 is the single-set path before.
var<private> gp_kind_set: array<u32, 13>; // 12 = asphalt (runway tiles)
override gp_per_kind: u32 = 1u;

struct GroundPbr {
    albedo: vec3<f32>, // sRGB, as the legacy ground before its decode
    slope: vec2<f32>,  // d(height)/dx, /dz in metres per metre
    ao: f32,
    rough: f32,
    height: f32,
    shadow: f32, // GROUND-POM: the relief's own shadow toward the sun (0 without POM)
};

// one set's sample: colour (sRGB), slope in world xz, (ao, roughness, height)
struct GpTap {
    c: vec3<f32>,
    s: vec2<f32>,
    h: vec3<f32>,
};

// a _nohq texel -> the height field's slope along the texture's u and v (v = DirectX y, down)
fn gp_slope(t: vec4<f32>) -> vec2<f32> {
    let xy = vec2<f32>(t.a, t.g) * 2.0 - vec2<f32>(1.0);
    let z = sqrt(max(1.0 - dot(xy, xy), 0.04));
    return -xy / z;
}

fn gp_lum(c: vec3<f32>) -> f32 {
    return dot(c, vec3<f32>(0.2126, 0.7152, 0.0722));
}

fn gp_mix(a: GpTap, b: GpTap, t: f32) -> GpTap {
    var o: GpTap;
    o.c = mix(a.c, b.c, t);
    o.s = mix(a.s, b.s, t);
    o.h = mix(a.h, b.h, t);
    return o;
}

// integer hash of a hex cell -> two values in 0..1 (PCG; exact for any cell, no sin() precision)
fn gp_hash(p: vec2<i32>) -> vec2<f32> {
    return hex_hash(p); // shaders/hex_tiling.wgsl
}

// one tap of a which at `uv`, which was turned by `a`: the slope is turned back into world xz
fn gp_tap(e: u32, which: u32, uv: vec2<f32>, gx: vec2<f32>, gy: vec2<f32>, a: f32, full: bool) -> GpTap {
    var tc = terrain_materials[e].surfaces[0];
    var tn = terrain_materials[e].surfaces[1];
    var th = terrain_materials[e].surfaces[2];
    if (which == 1u) { tc = terrain_materials[e].surfaces[3]; tn = terrain_materials[e].surfaces[4]; th = terrain_materials[e].surfaces[5]; }
    if (which == 2u) { tc = terrain_materials[e].surface_normals[1]; tn = terrain_materials[e].surface_normals[2]; th = terrain_materials[e].surface_normals[3]; }
    var o: GpTap;
    o.c = vec3<f32>(0.0);
    o.h = vec3<f32>(1.0, 1.0, 0.5);
    o.s = tws_rot(gp_slope(textureSampleGrad(ground[tn], ground_samp, uv, gx, gy)), -a);
    if (full) {
        o.c = textureSampleGrad(ground[tc], ground_samp, uv, gx, gy).rgb;
        // (ao, roughness, height): the height rides the ARH map's ALPHA (DXT5, 8-bit endpoints per
        // block), not its blue (5 bits in DXT1, shared with two unrelated channels): POM needs it
        o.h = textureSampleGrad(ground[th], ground_samp, uv, gx, gy).rga;
    }
    return o;
}

// One hex cell's tap: the cell's own random offset and rotation about its centre (Mikkelsen's
// MakeCenST / LoadRot2x2, the angle from the hash). The offset is wrapped (fract) so the UV stays
// small where f32 has its precision; the texture wraps anyway.
fn gp_hex_tap(e: u32, which: u32, st: vec2<f32>, v: vec2<i32>, gx: vec2<f32>, gy: vec2<f32>,
              rot: f32, full: bool) -> GpTap {
    let c = hex_cell_uv(st, v, rot); // shaders/hex_tiling.wgsl
    let a = c.z;
    return gp_tap(e, which, c.xy, tws_rot(gx, a), tws_rot(gy, a), a, full);
}

// A which through hex-tiling at texture coordinate `st` (repeats); `full` = false fetches the normal
// alone (the near detail). Without GROUND_PBR_PLAIN: three taps per map.
fn gp_hex(e: u32, which: u32, st: vec2<f32>, gx: vec2<f32>, gy: vec2<f32>, rot: f32, full: bool) -> GpTap {
#ifdef GROUND_PBR_PLAIN
    return gp_tap(e, which, st - floor(st), gx, gy, 0.0, full);
#else
    // TriangleGrid: the skewed lattice of equilateral triangles whose vertices are the hex centres
    let cells = hex_cells(st); // shaders/hex_tiling.wgsl
    let w = cells.w;
    let t1 = gp_hex_tap(e, which, st, cells.va, gx, gy, rot, full);
    let t2 = gp_hex_tap(e, which, st, cells.vb, gx, gy, rot, full);
    let t3 = gp_hex_tap(e, which, st, cells.vc, gx, gy, rot, full);
    // contrast-preserving weights: the barycentrics sharpened (exponent 7), times each tap's height
    // with Mikkelsen's 0.6 fall-off, so the higher material wins the seam
    let w7 = w * w * w * w * w * w * w;
    var W = w7 * mix(vec3<f32>(1.0), vec3<f32>(t1.h.z, t2.h.z, t3.h.z) + vec3<f32>(0.05), 0.6);
    W = W / max(W.x + W.y + W.z, 1e-6);
    var o: GpTap;
    o.c = t1.c * W.x + t2.c * W.y + t3.c * W.z;
    o.s = t1.s * W.x + t2.s * W.y + t3.s * W.z;
    o.h = t1.h * W.x + t2.h * W.y + t3.h * W.z;
    return o;
#endif
}

// a which at its near scale, cross-faded to the coarser far scale with distance (no grid at mid range)
fn gp_set(e: u32, which: u32, abs_xz: vec2<f32>, per_m: f32, dx: vec2<f32>, dy: vec2<f32>,
          far_k: f32, far_scale: f32, rot: f32) -> GpTap {
    var o: GpTap;
    if (far_k < 1.0) {
        o = gp_hex(e, which, abs_xz * per_m, dx * per_m, dy * per_m, rot, true);
    }
    if (far_k > 0.0) {
        let sf = per_m * far_scale;
        let f = gp_hex(e, which, abs_xz * sf + vec2<f32>(0.37, 0.71), dx * sf, dy * sf, rot, true);
        if (far_k >= 1.0) { return f; }
        o = gp_mix(o, f, far_k);
    }
    return o;
}

#ifdef GROUND_PBR_FAR
// GROUND-PBR-FAR: a which's mean (its last mip: colour and AO/roughness/height, flat slope) -- what
// its hex taps average to once a repeat is a pixel or less, at one cached texel per map
fn gp_mean(e: u32, which: u32, abs_xz: vec2<f32>, per_m: f32, dx: vec2<f32>, dy: vec2<f32>, far_scale: f32) -> GpTap {
    var tc = terrain_materials[e].surfaces[0];
    var th = terrain_materials[e].surfaces[2];
    if (which == 1u) { tc = terrain_materials[e].surfaces[3]; th = terrain_materials[e].surfaces[5]; }
    if (which == 2u) { tc = terrain_materials[e].surface_normals[1]; th = terrain_materials[e].surface_normals[3]; }
    var o: GpTap;
    let mc = textureSampleLevel(ground[tc], ground_samp, vec2<f32>(0.5), 16.0).rgb;
    // GROUND-PBR-FAR-VAR: the mean alone is flat. Keep the photo's own variation at the macro scale:
    // two PLAIN (no hex) taps at coprime scales with ISOTROPIC gradients (the longer footprint axis
    // on both), so the mip rises with distance toward the mean and nothing streaks along the view.
    // Their ratio to the mean modulates it: a metre-scale patchwork that never repeats visibly.
    let sf = per_m * far_scale;
    // Owner 2026-11-09: "more contrast and detail". Gradients at 0.6x the footprint (one mip sharper),
    // a third finer tap, and the geometric-mean ratio pushed by 1.8 so the patchwork reads from 80 m up.
    let g = max(length(dx), length(dy)) * 0.6;
    let g1 = vec2<f32>(g * sf, 0.0);
    let g1b = vec2<f32>(0.0, g * sf);
    let g2 = vec2<f32>(g * sf * 0.43, 0.0);
    let g2b = vec2<f32>(0.0, g * sf * 0.43);
    let g3 = vec2<f32>(g * sf * 2.3, 0.0);
    let g3b = vec2<f32>(0.0, g * sf * 2.3);
    let t1 = textureSampleGrad(ground[tc], ground_samp, abs_xz * sf + vec2<f32>(0.37, 0.71), g1, g1b).rgb;
    let t2 = textureSampleGrad(ground[tc], ground_samp, abs_xz * sf * 0.43 + vec2<f32>(0.11, 0.53), g2, g2b).rgb;
    let t3 = textureSampleGrad(ground[tc], ground_samp, abs_xz * sf * 2.3 + vec2<f32>(0.83, 0.29), g3, g3b).rgb;
    let inv = vec3<f32>(1.0) / max(mc, vec3<f32>(0.02));
    let gm = pow(max(t1 * inv * t2 * inv * t3 * inv, vec3<f32>(1e-4)), vec3<f32>(1.0 / 3.0));
    // per-set far contrast (ground-pbr.json farContrast, default 1; field soil 1.5)
    let fc = max(terrain_materials[e].surface_uvs[3].u.z, 0.5);
    let ratio = clamp(pow(gm, vec3<f32>(1.8 * fc)), vec3<f32>(0.3 / fc), vec3<f32>(2.6 * fc));
#ifdef GROUND_PBR_FAR_VAR
    o.c = mc * ratio;
#else
    o.c = mc;
#endif
    o.s = vec2<f32>(0.0);
    o.h = textureSampleLevel(ground[th], ground_samp, vec2<f32>(0.5), 16.0).rga;
    return o;
}

// gp_set, or past the near distance the set's mean cross-faded in (mean_k), so the far pixels pay
// four taps instead of nine hex taps
fn gp_set_far(e: u32, which: u32, abs_xz: vec2<f32>, per_m: f32, dx: vec2<f32>, dy: vec2<f32>,
              far_k: f32, far_scale: f32, rot: f32, mean_k: f32) -> GpTap {
    var o: GpTap;
    if (mean_k < 1.0) {
        o = gp_set(e, which, abs_xz, per_m, dx, dy, far_k, far_scale, rot);
    }
    if (mean_k > 0.0) {
        let m = gp_mean(e, which, abs_xz, per_m, dx, dy, far_scale);
        if (mean_k >= 1.0) { return m; }
        o = gp_mix(o, m, mean_k);
    }
    return o;
}
#endif

#ifdef GROUND_PBR_POM
// --- GROUND-POM (WGR_GROUND_POM=1; 2026-11-06) -----------------------------------------------------------------------
//
// Owner: the forest floor should look 3D, like a photo-scanned ground patch with its twigs, moss
// clumps and soil standing out. Parallax occlusion mapping from the set's own height (the ARH alpha,
// 16-bit source stretched to 8), near the camera only, on the upgraded material only:
//   * the ray is marched in the set's texture space BEFORE the colour lookups, so every map of every
//     set (and the near detail normal) reads at the one displaced point and nothing shears;
//   * hex-tiling: the three hex cells (and their sharpened barycentric weights) are fixed at the
//     undisplaced point -- the ray moves a few centimetres, a cell spans ~40 cm -- and each cell's tap
//     moves along the ray turned into that cell's own rotated frame (uv_i + R(a_i) * d), so the
//     marched height is exactly the height the colour lookup blends. Cells under 2 % weight (most of
//     the area: the weights are sharpened by ^7) are dropped, so most pixels march ONE tap per step;
//   * steep-parallax steps (8 looking down .. 24 at grazing, halved toward the fade), then four
//     binary refinements, on the heights' short-axis mip (sharp to the fade, not flat past 3 m); the relief's mid height is the polygon's, so the ground keeps its place
//     against objects standing on it;
//   * heights are vertical, against the local plane of the terrain (its heightfield normal), so a
//     slope is marched in its own frame; the march is clamped at grazing (k >= 0.22: at most ~4.5
//     relief depths of sideways travel), where it would only swim;
//   * self-shadowing toward the sun: four taps up the sun ray from the hit, a soft horizon test,
//     folded into the sun shadow (max) so it removes only the direct light;
//   * depth fades to 0 over 0.6..1.0 x pomMetres (default 20 m) of distance: no pop, and past it
//     the set is exactly the non-POM one.
// Compiled out unless WGR_GROUND_POM=1 (shader-occupancy-dominates).

// three hex cells of one set at texture point st: per-cell base uv and rotation, and weights
struct GpHex3 {
    uv0: vec2<f32>,
    uv1: vec2<f32>,
    uv2: vec2<f32>,
    a: vec3<f32>,
    w: vec3<f32>,
};

fn gp_hex_cell_uv(st: vec2<f32>, v: vec2<i32>, rot: f32) -> vec3<f32> {
    let cen = vec2<f32>(f32(v.x), 0.5 * f32(v.x) + 0.8660254 * f32(v.y)) / 3.4641016;
    let r = gp_hash(v);
    let a = (r.y * 2.0 - 1.0) * 3.14159265 * rot;
    return vec3<f32>(tws_rot(st - cen, a) + fract(cen + r), a);
}

fn gp_hex3(st: vec2<f32>, rot: f32) -> GpHex3 {
    var o: GpHex3;
#ifdef GROUND_PBR_PLAIN
    o.uv0 = st - floor(st);
    o.uv1 = o.uv0;
    o.uv2 = o.uv0;
    o.a = vec3<f32>(0.0);
    o.w = vec3<f32>(1.0, 0.0, 0.0);
#else
    let sk = st * 3.4641016;
    let skewed = vec2<f32>(sk.x, -0.57735027 * sk.x + 1.15470054 * sk.y);
    let base = floor(skewed);
    let f = skewed - base;
    let z = 1.0 - f.x - f.y;
    let s = select(0.0, 1.0, z <= 0.0);
    let s2 = 2.0 * s - 1.0;
    let w = vec3<f32>(-z * s2, s - f.y * s2, s - f.x * s2);
    let bi = vec2<i32>(base);
    let si = i32(s);
    let c0 = gp_hex_cell_uv(st, bi + vec2<i32>(si, si), rot);
    let c1 = gp_hex_cell_uv(st, bi + vec2<i32>(si, 1 - si), rot);
    let c2 = gp_hex_cell_uv(st, bi + vec2<i32>(1 - si, si), rot);
    o.uv0 = c0.xy;
    o.uv1 = c1.xy;
    o.uv2 = c2.xy;
    o.a = vec3<f32>(c0.z, c1.z, c2.z);
    let w7 = w * w * w * w * w * w * w;
    // drop the cells that hardly show (^7: most of the area has one), renormalise the rest
    let wk = select(vec3<f32>(0.0), w7, w7 > vec3<f32>(0.02 * max(max(w7.x, w7.y), w7.z)));
    o.w = wk / max(wk.x + wk.y + wk.z, 1e-6);
#endif
    return o;
}

// the set's height (0 = bottom, 1 = top of the relief) at texture-space displacement d, through the
// fixed cells; d0..d2 = d turned into each cell's frame
fn gp_pom_h(th: u32, hx: GpHex3, d: vec2<f32>, lod: f32) -> f32 {
    var h = 0.0;
    if (hx.w.x > 0.0) { h += hx.w.x * textureSampleLevel(ground[th], ground_samp, hx.uv0 + tws_rot(d, hx.a.x), lod).a; }
    if (hx.w.y > 0.0) { h += hx.w.y * textureSampleLevel(ground[th], ground_samp, hx.uv1 + tws_rot(d, hx.a.y), lod).a; }
    if (hx.w.z > 0.0) { h += hx.w.z * textureSampleLevel(ground[th], ground_samp, hx.uv2 + tws_rot(d, hx.a.z), lod).a; }
    return h;
}

// FOOTPRINT-POM: 1 only in the dry near colour pair drawn while a print lies within 20 m (terrain/mod.rs
// dents_pipelines); 0 everywhere else, where the driver drops the print march and the shader is today's
override gp_dents: f32 = 0.0;
#ifdef GROUND_PBR_POM_DENTS
// --- FOOTPRINT-POM (WGR_FOOTPRINT_POM=1; 2026-11-18) -----------------------------------------------------------------
//
// Owner: footprints on the parallax grounds should read as real indentations, not flat decals. The boot
// prints and vehicle tracks the decals stand for (GroundDents.hpp, gathered by TerrainWgpu.cpp) are a list
// of tapered capsules in the shared storage buffer after the snow bullet holes:
//   [count, originX, originZ, binCell] + 40 x 40 bins of 1 m round the camera, each [n, i0..i6],
//   + 1024 records [ax, az, bx, bz] [r_a, r_b, depth, phase] (xz relative to origin; phase < 0: a boot,
//   >= 0: a belt or tyre, its tread phase in metres along the trail).
// The march presses the relief: inside a print every part of the set above the sole (the polygon plane
// minus the print's depth) is pushed down to it, so the floor is flat, the walls stand, the far wall
// hides behind the near one, and the self-shadow falls into the print under a low sun. A pixel whose
// 1 m bin is empty pays one read; the decal still darkens the print (its albedo is untouched here).
const GD: u32 = 2097956u;      // SNOW_MARKS_END: the section's header vec4 (shader index = buffer - 4)
const GD_BINS: u32 = 40u;
const GD_REC: u32 = 2110760u;  // GD + 4 + 40 * 40 * 8
const GD_END: u32 = 2118952u;  // GD_REC + 1024 * 8
var<private> gd_n: u32;
// the gathered records' buffer offsets (not their values: 32 floats of private arrays cost the terrain
// colour pass 0.03-0.5 ms with no print anywhere, measured 2026-11-19 against the compiled-out shader)
var<private> gd_i: vec4<u32>;
var<private> gd_slope: vec2<f32>; // the print's own slope at the visible point (height per metre)
var<private> gd_press: f32;       // 0..1: how much of the visible point is a pressed print floor

// the prints whose capsule comes within `reach` of q (origin-relative), at most four; returns their
// deepest depth (0: none, the march is the plain one)
fn gd_gather(q: vec2<f32>, reach: f32) -> f32 {
    gd_n = 0u;
    if (arrayLength(&snow.deficits) < GD_END) { return 0.0; }
    if (snow.deficits[GD] < 0.5) { return 0.0; }
    let cell = snow.deficits[GD + 3u];
    if (cell <= 0.0) { return 0.0; }
    let c = floor(q / cell);
    if (any(c < vec2<f32>(0.0)) || any(c >= vec2<f32>(f32(GD_BINS)))) { return 0.0; }
    let bi = GD + 4u + (u32(c.y) * GD_BINS + u32(c.x)) * 8u;
    let n = min(u32(snow.deficits[bi]), 7u);
    var dm = 0.0;
    for (var k = 0u; k < n; k++) {
        if (gd_n >= 4u) { break; }
        let r = GD_REC + min(u32(snow.deficits[bi + 1u + k]), 1023u) * 8u;
        let a = vec4<f32>(snow.deficits[r], snow.deficits[r + 1u], snow.deficits[r + 2u], snow.deficits[r + 3u]);
        let b = vec4<f32>(snow.deficits[r + 4u], snow.deficits[r + 5u], snow.deficits[r + 6u], snow.deficits[r + 7u]);
        if (b.z <= 0.0) { continue; }
        let ab = a.zw - a.xy;
        let t = clamp(dot(q - a.xy, ab) / max(dot(ab, ab), 1e-8), 0.0, 1.0);
        // the march travels (S/2 + depth) / k sideways at most: the caller passes that as reach (<= 0.45 m;
        // TerrainWgpu bins with 0.5 m). Prints farther off are skipped; most pixels of a bin gather none.
        // (+ the berm beside a belt or tyre rut, which only the shading normal sees)
        if (length(q - a.xy - ab * t) > max(b.x, b.y) + reach + gd_berm_w(b)) { continue; }
        gd_i[gd_n] = r;
        gd_n += 1u;
        dm = max(dm, b.z);
    }
    return dm;
}

// The berm beside a rut: what the belt or tyre pushed aside, heaped in a low ridge just outside its edge.
// Profile after Solstice crates/solstice-vehicle rut.rs profile()/berm_of() (MIT, SamG-Coder, e493ce20a):
// flat under the tread, rounded over the outer 28 % of the half width, a berm 0.1 + 0.5 * depth wide
// starting at 0.9 of the half width, at most 0.6 x the depth high. Boots leave none.
fn gd_berm_w(b: vec4<f32>) -> f32 {
    return select(0.0, 0.1 + 0.5 * b.z, b.w >= 0.0);
}

// the gathered prints at q: (depth below the plane, coverage 0..1, berm height above the plane); the
// deepest print wins, the highest berm outside every print
fn gd_depth(q: vec2<f32>) -> vec3<f32> {
    var o = vec3<f32>(0.0);
    for (var k = 0u; k < gd_n; k++) {
        let r0 = gd_i[k];
        let a = vec4<f32>(snow.deficits[r0], snow.deficits[r0 + 1u], snow.deficits[r0 + 2u], snow.deficits[r0 + 3u]);
        let b = vec4<f32>(snow.deficits[r0 + 4u], snow.deficits[r0 + 5u], snow.deficits[r0 + 6u], snow.deficits[r0 + 7u]);
        let ab = a.zw - a.xy;
        let L = max(length(ab), 1e-4);
        let rel = q - a.xy;
        let along = dot(rel, ab) / L;
        let t = clamp(along / L, 0.0, 1.0);
        let r = mix(b.x, b.y, t);
        let s = length(rel - ab * t);
        if (s > r + gd_berm_w(b)) { continue; }
        var inside = 0.0;
        var f = 1.0;
        if (b.w >= 0.0) {
            // a belt or a tyre: the rut's rounded shoulders, then its berm
            inside = 1.0 - smoothstep(0.72 * r, r, s);
            let bw = gd_berm_w(b);
            let v = (s - 0.9 * r) / bw;
            if (v > 0.0 && v < 1.0) {
                let bh = min(0.5 * b.z * r / (0.5 * bw), 0.6 * b.z);
                o.z = max(o.z, bh * smoothstep(0.0, 0.35, v) * (1.0 - smoothstep(0.35, 1.0, v)) * (1.0 - inside));
            }
            // a belt's grousers (every 15 cm) or a tyre's tread blocks (every 5 cm) stand up from the rut floor
            let belt = b.x > 0.2;
            let period = select(0.05, 0.15, belt);
            let g = fract((b.w + along) / period);
            f = 1.0 - select(0.3, 0.5, belt) * smoothstep(0.30, 0.40, g) * (1.0 - smoothstep(0.60, 0.70, g));
        } else {
            // a boot (t: 0 heel .. 1 toe): a crisp wall, the arch prints shallow, the sole's lugs leave bars
            let wall = min(0.4 * r, 0.02);
            inside = 1.0 - smoothstep(r - wall, r, s);
            let arch = smoothstep(0.30, 0.38, t) * (1.0 - smoothstep(0.48, 0.56, t));
            let g = fract(along / 0.024);
            let lug = smoothstep(0.05, 0.15, g) * (1.0 - smoothstep(0.45, 0.55, g));
            f = (1.0 - 0.6 * arch) * (1.0 - 0.25 * lug);
        }
        let d = b.z * f * inside;
        if (d > o.x) { o.x = d; o.y = inside; }
    }
    return o;
}

// The pressed surface's depth below the relief's top at q (0 outside every print): a print's sole lies
// `depth` under the plane (S/2 under the top); everything above it is pushed down to it. The march asks
// for it only where the set's own relief would already have stopped the ray (max(): a print can only
// lower the surface), so a pixel near a print pays a handful of evaluations, not one per step.
fn gd_sole(q: vec2<f32>, S: f32, gk: f32) -> f32 {
    let dd = gd_depth(q);
    return (0.5 * S + dd.x * gk) * dd.y;
}

// the print surface's height above the plane at q (for the shading normal): the sole inside, the berm
// outside; x: that height, y: the coverage
fn gd_height(q: vec2<f32>, gk: f32) -> vec2<f32> {
    let dd = gd_depth(q);
    return vec2<f32>((dd.z - dd.x * dd.y) * gk, dd.y);
}
#endif

// The march. st: the set's texture point, per_m: its repeats per metre, S: the relief depth in metres
// (already faded), rel: camera-relative position, gn: the heightfield normal, gx/gy: st per pixel.
// wxz: the pixel's world xz, dent_k: the prints' depth scale (FOOTPRINT-POM; 0 = none).
// Returns (world xz offset of the visible point, its self-shadow 0..1).
fn gp_pom(th: u32, st: vec2<f32>, per_m: f32, rot: f32, S_in: f32, rel: vec3<f32>, gn: vec3<f32>,
          gx: vec2<f32>, gy: vec2<f32>, fade_steps: f32, max_steps: f32, wxz: vec2<f32>, dent_k: f32) -> vec3<f32> {
    return gp_pom_hx(th, gp_hex3(st, rot), per_m, S_in, rel, gn, gx, gy, fade_steps, max_steps, wxz, dent_k,
                     -frame.sun_dir_world.xyz);
}

// GROUND-POM-ALL: the march on given hex cells (one plain cell for an OFP layer's own relief) and a sun
// direction in the march's frame (the steep side projection marches in the face's own frame)
fn gp_pom_hx(th: u32, hx: GpHex3, per_m: f32, S_in: f32, rel: vec3<f32>, gn: vec3<f32>,
             gx: vec2<f32>, gy: vec2<f32>, fade_steps: f32, max_steps: f32, wxz: vec2<f32>, dent_k: f32,
             L: vec3<f32>) -> vec3<f32> {
    let dims = vec2<f32>(textureDimensions(ground[th]));
    // The heights' mip from the footprint's SHORT axis (+ half a mip). The long axis (the one the
    // colour's anisotropic textureSampleGrad handles) grows as dist^2 / eye height on the ground: at
    // 1.7 m it is ~3.5 mips past the short one by 3 m and ~7 by 10 m, and an isotropic tap at that
    // level averaged the relief flat -- the parallax was gone after 2-3 m (owner, 2026-11-08). The
    // march itself walks along that long axis, so the short-axis level does not alias along it.
    let fs = min(length(gx * dims), length(gy * dims));
    let lod = max(log2(max(fs, 1e-6)) + 0.5, 0.0);
    // the local plane: height rises g . dxz per metre sideways
    let g = -gn.xz / max(gn.y, 0.25);
    let D = normalize(rel);
    // depth below the plane gained per metre along the ray
    let k_raw = dot(g, D.xz) - D.y;
    let k = max(k_raw, 0.22);
#ifdef GROUND_PBR_POM_GRAZE
    // GROUND-POM-GRAZE (2026-11-09): the relief fades with the view's grazing angle. At k ~ 0.2 (a
    // standing eye ~10 m out) the march crossed ~10 texels per step along the view at the short-axis
    // mip, and the sides of the pebbles came out as vertical curtains that crawl under DLSS. Full
    // depth from k 0.4 (looking down at the feet), none below 0.12; WGR_GROUND_POM_GRAZE=0 off.
    // 2026-11-10 (owner: parallax to ~15 m at walking height): a standing eye 5..15 m out has k_raw
    // 0.33..0.11. The full-depth fade is now smoothstep(0.03, 0.26) and a floor of the top 3 cm of
    // relief survives to k_raw 0.03 -- the curtains came from the TALL depth, not from a shallow one.
    let S = max(S_in * smoothstep(0.03, 0.26, k_raw), min(S_in, 0.03) * smoothstep(0.02, 0.07, k_raw));
    if (S <= 1e-4) { return vec3<f32>(0.0); }
#else
    let S = S_in;
#endif
    // texture-space travel per metre of depth
    let dir = D.xz / k * per_m;
    let ndv = clamp(k, 0.0, 1.0);
    // steps: 8 looking down .. 24 at grazing (the far, flat views travel furthest per relief depth),
    // halved toward the fade-out
#ifdef GROUND_PBR_POM_GRAZE
    // and more steps toward grazing, where the ray travels furthest per relief depth
    // max_steps: the material's cap (surface_uvs[3].v.x, 0 = 48; GROUND-ALLMAPS caps the other islands' sets)
    let n = clamp(floor(mix(max_steps, 8.0, ndv) * fade_steps), 6.0, max_steps);
#else
    let n = clamp(floor(mix(min(max_steps, 24.0), 8.0, ndv) * fade_steps), 6.0, min(max_steps, 24.0));
#endif
    // FOOTPRINT-POM: the prints near this pixel lower the march's floor to their sole (the plane minus
    // their depth); none here and the march is exactly the plain one
    var total = S;
#ifdef GROUND_PBR_POM_DENTS
    // the prints fade with the relief: its distance fade (dent_k) and its grazing fade (S / S_in)
    let gd_k = dent_k * S / max(S_in, 1e-6);
    let wdir = D.xz / k; // world metres sideways per metre of depth
    var q0 = vec2<f32>(0.0);
    var gd_on = false;
    if (gd_k > 0.0 && gp_dents > 0.5) {
        q0 = wxz - vec2<f32>(snow.deficits[GD + 1u], snow.deficits[GD + 2u]);
        let dm = gd_gather(q0, min((0.5 * S + 0.05) / k + 0.02, 0.45)) * gd_k;
        if (dm > 0.0) {
            gd_on = true;
            total = max(S, 0.5 * S + dm);
        }
    }
#endif
    let step_d = total / n;
    // from the top of the relief (depth 0) down; the plane is at mid depth (S/2)
    var d_prev = 0.0;
    var d = 0.0;
    var hit = total;
    var found = false;
    for (var i = 0u; i < 50u; i++) {
        var hd = (1.0 - gp_pom_h(th, hx, (d - 0.5 * S) * dir, lod)) * S;
#ifdef GROUND_PBR_POM_DENTS
        var jump = 0.0;
        if (gd_on && d >= hd) {
            hd = max(hd, gd_sole(q0 + (d - 0.5 * S) * wdir, S, gd_k));
            // inside a print above its floor: the floor is flat (a sole, a rut between its grousers), so
            // the ray meets it at the floor's depth -- go there in one step instead of stepping down
            // through it; a grouser or wall in between is caught by the check there and the refinement
            jump = hd;
        }
#endif
        if (d >= hd) { found = true; break; }
        d_prev = d;
#ifdef GROUND_PBR_POM_DENTS
        d = max(d + step_d, jump);
#else
        d += step_d;
#endif
        if (f32(i) >= n) { break; }
    }
    if (found) {
        // binary refinement between the last step above and the first below the surface
        var lo = d_prev;
        var hi = d;
        for (var j = 0u; j < 4u; j++) {
            let mid = 0.5 * (lo + hi);
            var hd = (1.0 - gp_pom_h(th, hx, (mid - 0.5 * S) * dir, lod)) * S;
#ifdef GROUND_PBR_POM_DENTS
            if (gd_on && mid >= hd) { hd = max(hd, gd_sole(q0 + (mid - 0.5 * S) * wdir, S, gd_k)); }
#endif
            if (mid >= hd) { hi = mid; } else { lo = mid; }
        }
        hit = 0.5 * (lo + hi);
    }
    let off_st = (hit - 0.5 * S) * dir;
#ifdef GROUND_PBR_POM_DENTS
    // the print's own slope where the ray landed on its pressed floor or wall, for the shading normal
    // (forward differences, 1 cm: three evaluations at the hit). On the set's own relief outside a print
    // only the berm tilts the normal; on a pressed floor or wall the print's shape does.
    if (gd_on) {
        let qh = q0 + (hit - 0.5 * S) * wdir;
        let h0 = gd_height(qh, gd_k);
        let e = 0.01;
        let hxe = gd_height(qh + vec2<f32>(e, 0.0), gd_k).x;
        let hze = gd_height(qh + vec2<f32>(0.0, e), gd_k).x;
        // a ray that hit the set's relief above the print's floor (a stone standing in a shallow print's
        // wall zone) keeps the set's normal there
        let on_print = h0.y <= 0.0 || gd_sole(qh, S, gd_k) >= hit - 0.003 * S - 0.0005;
        if (on_print) {
            gd_slope = vec2<f32>(hxe - h0.x, hze - h0.x) / e;
            gd_press = h0.y;
        }
    }
#endif
    // self-shadow: up the sun ray from the hit, four taps; occluded where the relief stands above it
    var sh = 0.0;
    let kl = L.y - dot(g, L.xz);
    if (kl > 0.02 && hit > 0.002 * S) {
        let ldir = L.xz / max(kl, 0.12) * per_m; // texture-space travel per metre of rise
        for (var j = 1u; j <= 4u; j++) {
            let rise = hit * (f32(j) - 0.5) * 0.25;
            var hd = (1.0 - gp_pom_h(th, hx, off_st + rise * ldir, lod)) * S;
#ifdef GROUND_PBR_POM_DENTS
            // a print can only lower the surface: it matters only where the set's relief would shade
            if (gd_on && hit - rise > hd) {
                hd = max(hd, gd_sole(q0 + (hit - 0.5 * S) * wdir + rise * L.xz / max(kl, 0.12), S, gd_k));
            }
#endif
            // how far the relief stands above the ray there, in relief depths; nearer taps count more
            sh = max(sh, (hit - rise - hd) / S * 6.0 * (1.0 - 0.15 * f32(j)));
        }
    }
    return vec3<f32>(off_st / per_m, clamp(sh, 0.0, 1.0));
}
#endif

// abs_p / rel: absolute and camera-relative position; mA, mB, mM: the 173 m, 47 m and 6.7 m noise;
// far_srgb: the kind's far colour (tw_far_kind) the photo hands over to; anchor: the OFP layer's
// mean (linear)
// --- GROUND-MEADOW (WGR_GROUND_MEADOW, 2026-11-17) --------------------------------------------------------------------
//
// Owner: "the grass ground texture needs a lot more contrast". The grass kind's ground read as one flat
// yellow-olive at every distance. Causes, measured:
//   * the macro variation (ground_pbr: +-40 % brightness, +-6 % hue) is driven by the Tidewater detail
//     map's fbm alpha, 0.5 + 0.55 * fbm: std 0.104, 5..95 % = 0.32..0.68 (measured offline,
//     sh/macro_dist.py), not 0..1 -- so one std of brightness was +-8 % and of hue +-1.5 %;
//   * the photo (Poly Haven sparse_grass, de-lit) has a pixel CV of 0.41 but only 0.07..0.19 once a
//     pixel covers 2..25 cm, so past a few metres its structure is gone;
//   * saturation 0.75 and chroma 0.6 toward the layer mean then flatten the hue that is left.
// Here, on the grass kind only: the macro fields are re-normalised to their real spread and drive
// greener / drier-yellower / darker-clump / soil patches at ~13 m, 47 m and 173 m (the slope's aspect
// and steepness push it drier), and the photo's own luminance structure is steepened about its mean.
// All multiplicative around the current colour, so the field's mean (and the blades on it) keeps its
// place. gp_meadow = strength (WGR_GROUND_MEADOW, default 1.5 after the A/B of 1 and 1.5; 0 = the grass ground
// before, exactly; 2 = max).
override gp_meadow: f32 = 1.5;
// GROVE-SEASONS (OP_GROVE_SEASONS, default on; terrain/mod.rs): 1 = the near photo ground follows the season lanes
// (frame.relief.z = share of the leaves down, .w = autumn colour 0..1 / spring freshness < 0): the grass
// kind dries toward straw-brown through the bare months, the forest kind takes fresh orange-brown leaf
// litter from mid-October that browns over the winter and is gone under the new green by May. 0 = untouched.
override gp_season: f32 = 0.0;
var<private> gp_det: u32 = 0u; // the Tidewater detail map (fs_terrain's tw_det), for the ~13 m field

// a macro fbm value (std 0.104) spread over 0..1: x3 maps its 5..95 % to 0.03..0.97
fn gp_spread(v: f32) -> f32 {
    return clamp(0.5 + (v - 0.5) * 3.0, 0.0, 1.0);
}

fn gp_meadow_grade(cl_in: vec3<f32>, lr: f32, mA: f32, mB: f32, mM: f32, abs_p: vec3<f32>, rel: vec3<f32>,
                   dwx: vec3<f32>, dwy: vec3<f32>, gn: vec3<f32>, scale: f32) -> vec3<f32> {
    // scale: the material's own share of the grade (GROUND-ALLMAPS: a third on Nogova's dark t1 meadow)
    let s = gp_meadow * scale;
    var cl = cl_in;
    // micro: the photo's luminance about its mean, steepened (x1.6 in log at strength 1), near only --
    // past ~40 m the set is its far mean, whose plain taps showed as diagonal streaks at 150 m when steepened
    let near_w = 1.0 - smoothstep(25.0, 60.0, length(rel));
    cl *= pow(clamp(lr, 0.15, 6.0), 0.6 * min(s, 1.0) * near_w);
    // a third macro field at ~13 m, with real gradients (it would alias from the air on mip 0)
    // The 47 m / 173 m fields are re-read here with real gradients: fs_terrain's macroA / macroB are mip-0
    // reads (zero gradient), harmless at their old +-8 % but, spread x3, their finest octaves alias into
    // diagonal moire streaks across a slope seen from 150 m. Same fields, same rotation, filtered.
    var n13 = 0.5;
    var fA = mA;
    var fB = mB;
    // the 13 m and 6.7 m fields hand over to their mean past ~40..120 m: seen at a grazing angle from far they
    // read as diagonal streaks across the slope (150 m capture); the 47 m / 173 m fields carry the far variation
    let fine_far = smoothstep(40.0, 120.0, length(rel));
    if (gp_det != 0u) {
        // (GROUND-ALLMAPS perf) the 13 m tap only where it still shows: past 120 m n1 is its mean exactly
        if (fine_far < 1.0) {
            let a13 = 2.9;
            n13 = twd(gp_det, tws_rot(abs_p.xz, a13) / 13.0, tws_rot(dwx.xz, a13) / 13.0, tws_rot(dwy.xz, a13) / 13.0).w;
        }
        fA = twd(gp_det, tws_rot(abs_p.xz, 0.7) / 173.0, tws_rot(dwx.xz, 0.7) / 173.0, tws_rot(dwy.xz, 0.7) / 173.0).w;
        fB = twd(gp_det, tws_rot(abs_p.xz, 2.1) / 47.0, tws_rot(dwx.xz, 2.1) / 47.0, tws_rot(dwy.xz, 2.1) / 47.0).w;
    }
    let nA = gp_spread(fA);
    let nB = gp_spread(fB);
    let n1 = mix(gp_spread(n13), 0.5, fine_far);
    let nM = mix(gp_spread(mM), 0.5, fine_far);
    // dry: south-facing (OFP +z is north) and steeper ground drains and burns off first
    let south = clamp(-gn.z, 0.0, 1.0);
    let steep = 1.0 - clamp(gn.y, 0.0, 1.0);
    let H = nB * 0.45 + nA * 0.3 + n1 * 0.25 + south * 0.25 + steep * 0.35 - 0.08 + ofp_lf_dry * 0.5; // (OFP-GROUND-EARTH)
    let dryK = smoothstep(0.58, 0.85, H);
    let lushK = smoothstep(0.56, 0.22, H);
    // lush (the larger share, toward the owner's green meadow reference): deeper, bluer green;
    // dry: yellower, lighter -- not orange
    cl *= mix(vec3<f32>(1.0), vec3<f32>(0.72, 1.06, 0.6), lushK * s);
    cl *= mix(vec3<f32>(1.0), vec3<f32>(1.2, 1.15, 0.8), dryK * s);
    // dark clumps (dense, shaded sward) and lighter thin turf: a brightness field of its own
    let V = n1 * 0.55 + nM * 0.25 + (1.0 - nB) * 0.2;
    cl *= mix(1.0, mix(0.66, 1.3, smoothstep(0.15, 0.85, V)), clamp(s, 0.0, 1.5));
    // soil showing through the thin, dry turf in places (metre-scale, near and mid range)
    let soilK = smoothstep(0.72, 0.92, n1 * 0.5 + nM * 0.5 + dryK * 0.25) * (1.0 - lushK) * clamp(s, 0.0, 1.0);
    var soil = srgb_to_linear(vec3<f32>(0.31, 0.26, 0.18)) * mix(0.8, 1.15, nM);
    // EVERON-LOOK (gp_dirt_var): the soil showing through is no flat tint: the photo's structure and the bare soil's
    // variation (dry / rich / damp patches, contrast) as on the field; only where soil shows (its noise is not free)
    if (gp_dirt_var > 0.0 && soilK > 0.0) {
        var soil_rough = 1.0;
        soil = gp_soil_grade(soil, lr, abs_p, length(rel), gn, &soil_rough);
    }
    cl = mix(cl, soil, soilK * 0.55);
    return cl;
}

// --- GROUND-ALLMAPS tundra (Kolgujev moor, 2026-11-18) ----------------------------------------------------------------
// The moor set (Megascans Stony Moss Ground) is one even olive: from 50 m up, where its means carry it, Kolgujev read
// as a flat sheet where OFP's own image had a strong mottle. Here the moor gets the island's large-scale patchwork back
// from the same macro fields the meadow uses (re-read with real gradients, spread to their real range): pale lichen
// heath, dark crowberry / dwarf-shrub heath and greener moss hollows at ~47 m and ~173 m, the 13 m field near only.
// Multiplicative about 1, so the moor's mean colour stays where the A/B put it.
fn gp_tundra_grade(cl_in: vec3<f32>, mA: f32, mB: f32, mM: f32, abs_p: vec3<f32>, rel: vec3<f32>,
                   dwx: vec3<f32>, dwy: vec3<f32>, gn: vec3<f32>) -> vec3<f32> {
    var cl = cl_in;
    var fA = mA;
    var fB = mB;
    var n13 = 0.5;
    let fine_far = smoothstep(40.0, 120.0, length(rel));
    // Round 3 (A/B 2026-11-18: the dark heath ran in diagonal bands across the 50 m view): one tap of the detail map's
    // fbm keeps that map's own grain direction, and spread x3 it showed as stripes. Each field is now the mean of taps
    // at rotations 60 / 90 degrees apart and incommensurate scales -- round, isotropic patches, no directional warp --
    // re-spread by sqrt(taps) for the variance the averaging removes.
    var spreadA = 3.0;
    var spreadB = 3.0;
    if (gp_det != 0u) {
        fA = (twd(gp_det, tws_rot(abs_p.xz, 0.7) / 173.0, tws_rot(dwx.xz, 0.7) / 173.0, tws_rot(dwy.xz, 0.7) / 173.0).w
            + twd(gp_det, tws_rot(abs_p.xz, 2.27) / 197.0, tws_rot(dwx.xz, 2.27) / 197.0, tws_rot(dwy.xz, 2.27) / 197.0).w) * 0.5;
        fB = (twd(gp_det, tws_rot(abs_p.xz, 0.35) / 43.0, tws_rot(dwx.xz, 0.35) / 43.0, tws_rot(dwy.xz, 0.35) / 43.0).w
            + twd(gp_det, tws_rot(abs_p.xz, 1.40) / 53.0, tws_rot(dwx.xz, 1.40) / 53.0, tws_rot(dwy.xz, 1.40) / 53.0).w
            + twd(gp_det, tws_rot(abs_p.xz, 2.45) / 61.0, tws_rot(dwx.xz, 2.45) / 61.0, tws_rot(dwy.xz, 2.45) / 61.0).w) / 3.0;
        spreadA = 4.2;
        spreadB = 5.2;
        if (fine_far < 1.0) {
            n13 = twd(gp_det, tws_rot(abs_p.xz, 2.9) / 13.0, tws_rot(dwx.xz, 2.9) / 13.0, tws_rot(dwy.xz, 2.9) / 13.0).w;
        }
    }
    let nA = clamp(0.5 + (fA - 0.5) * spreadA, 0.0, 1.0);
    let nB = clamp(0.5 + (fB - 0.5) * spreadB, 0.0, 1.0);
    let n1 = mix(gp_spread(n13), 0.5, fine_far);
    let nM = mix(gp_spread(mM), 0.5, fine_far);
    // exposed (convex, windward-dry) ground grows lichen; hollows hold moss and water
    let steep = 1.0 - clamp(gn.y, 0.0, 1.0);
    let H = nB * 0.5 + nA * 0.3 + n1 * 0.2 + steep * 0.2 - 0.05;
    let lichenK = smoothstep(0.6, 0.86, H);
    let heathK = smoothstep(0.42, 0.14, H);
    let mossK = smoothstep(0.58, 0.85, (1.0 - nA) * 0.6 + nM * 0.4) * (1.0 - lichenK);
    // lichen: pale sage-grey (round 2's 1.32/1.28/1.12 read ochre on the olive moss)
    cl *= mix(vec3<f32>(1.0), vec3<f32>(1.2, 1.24, 1.22), lichenK * 0.85);
    cl *= mix(vec3<f32>(1.0), vec3<f32>(0.62, 0.58, 0.52), heathK * 0.85);
    cl *= mix(vec3<f32>(1.0), vec3<f32>(0.82, 1.02, 0.78), mossK * 0.7);
    // a brightness field of its own at the 47 m scale, so even the plain heath is not one tone
    cl *= mix(0.82, 1.16, smoothstep(0.1, 0.9, nB * 0.6 + n1 * 0.4));
    return cl;
}

// --- EVERON-LOOK: bare soil (WGR_GROUND_DIRT_VAR, 2026-11-21) -------------------------------------------------------
// Owner: "the dirt texture needs more variation and more contrast" (pose [5018.8, 12033.2], an Everon tn meadow: the
// bare patches of the grass ground -- its grass_soil variant and the meadow grade's soil -- read as flat pale khaki
// blots; the same holds for the field soil, pol / sp, and the dirt set: one even brown at every distance). Here, multiplicative about the set's own colour so
// its mean keeps its place: the photo's light and dark steepened about its mean near the camera; dry, pale, dusty
// soil against darker humus-rich soil in patches at ~60 m and ~14 m (round, from three value-noise fields spread to
// their real range); a fine ~4 m breakup near; damp, darker, glossier patches in the low parts of those fields.
// Colour and roughness only: the set's relief and its parallax (GROUND-POM) are untouched. gp_dirt_var = strength
// (0 = before, exactly; 1 = default; 2 = max).
fn gp_soil_grade(cl_in: vec3<f32>, lr: f32, abs_p: vec3<f32>, dist: f32, gn: vec3<f32>, rough: ptr<function, f32>) -> vec3<f32> {
    let s = clamp(gp_dirt_var, 0.0, 2.0);
    var cl = cl_in;
    let near_w = 1.0 - smoothstep(30.0, 80.0, dist);
    // contrast: the photo's own structure, x1.7 in log at strength 1, near and mid range
    cl *= pow(clamp(lr, 0.2, 5.0), 0.7 * min(s, 1.5) * near_w);
    let p = abs_p.xz;
    let nL = clamp(0.5 + (asp_fbm(p / 61.0, 101u) - 0.5) * 3.2, 0.0, 1.0);
    let nM = clamp(0.5 + (asp_fbm(p / 14.3 + vec2<f32>(7.3, 2.9), 103u) - 0.5) * 3.2, 0.0, 1.0);
    let nF = mix(0.5, clamp(0.5 + (asp_fbm(p / 4.1 + vec2<f32>(1.7, 9.1), 107u) - 0.5) * 3.0, 0.0, 1.0), near_w);
    // slopes drain and dry first
    let steep = 1.0 - clamp(gn.y, 0.0, 1.0);
    let H = nL * 0.55 + nM * 0.45 + steep * 0.3;
    let dryK = smoothstep(0.58, 0.88, H) * s;
    let richK = smoothstep(0.45, 0.14, H) * s;
    cl *= mix(vec3<f32>(1.0), vec3<f32>(1.26, 1.18, 1.02), clamp(dryK, 0.0, 1.5));
    cl *= mix(vec3<f32>(1.0), vec3<f32>(0.7, 0.64, 0.58), clamp(richK, 0.0, 1.5));
    cl *= mix(1.0, mix(0.82, 1.18, nF), clamp(s, 0.0, 1.5));
    // clods, stones and moisture mottling at ~1.1 m and ~0.35 m: a bare patch of a few metres seen from 25 m (the
    // owner's pose) is one texel of the 14 m field and a blur of the photo's mips, so it needs its own fine breakup;
    // near only, past its reach it aliases
    let n1 = clamp(0.5 + (asp_fbm(p / 1.1 + vec2<f32>(4.3, 8.8), 109u) - 0.5) * 2.5, 0.0, 1.0);
    let n0 = asp_noise(p / 0.35 + vec2<f32>(2.2, 6.1), 113u);
    let k1 = (1.0 - smoothstep(60.0, 150.0, dist)) * clamp(s, 0.0, 1.5);
    let k0 = (1.0 - smoothstep(15.0, 45.0, dist)) * clamp(s, 0.0, 1.5);
    cl *= mix(1.0, mix(0.68, 1.2, n1), k1);
    cl *= mix(1.0, mix(0.86, 1.1, n0), k0);
    *rough = *rough + (dryK * 0.08 - richK * 0.05) + (n1 - 0.5) * 0.1 * k1;
    // damp patches in the hollows of the mid field: darker, a little more saturated and glossy
    let damp = smoothstep(0.66, 0.9, (1.0 - nM) * 0.6 + (1.0 - nL) * 0.25 + (1.0 - nF) * 0.15) * (1.0 - steep) * min(s, 1.0);
    cl = mix(cl, tws_sat(cl * 0.58, 1.15), damp);
    *rough = *rough * mix(1.0, 0.55, damp);
    return cl;
}

// OFP-GROUND-EARTH (ground_pbr): the landform's dryness index for the meadow grade (-0.5..0.5) and the damp hollows
var<private> ofp_lf_dry: f32 = 0.0;
var<private> ofp_lf_damp: f32 = 0.0;
fn ground_pbr(entry: u32, abs_p: vec3<f32>, rel: vec3<f32>, dwx: vec3<f32>, dwy: vec3<f32>,
              mA: f32, mB: f32, mM: f32, far_srgb: vec3<f32>, anchor: vec3<f32>, gn: vec3<f32>) -> GroundPbr {
    let m = terrain_materials[entry];
    let p = m.surface_uvs[0].u; // 1/metres, 1/variant metres, 1/detail metres, near distance
    let q = m.surface_uvs[0].v; // variant amount, height contrast, normal strength, tone
    let r = m.surface_uvs[1].u; // ao strength, 1/variant2 metres, variant2 amount, hex rotation
    let t = m.surface_uvs[1].v; // far scale, macro strength, wetness, -
    let dist = length(rel);
    let far_k = smoothstep(18.0, 45.0, dist);
#ifdef GROUND_PBR_FAR
    // GROUND-PBR-FAR: the hex taps within the old hand-over band (0.6..1.4x the near distance),
    // the sets' means beyond (the macro variation and the variant patches still place them). The
    // hex taps further out read as radial streaks on a slope seen from the air: a repeat is a few
    // pixels there and its footprint runs past the sampler's anisotropy along the view.
    let near_m = max(p.w, 5.0);
    let mean_k = smoothstep(0.6 * near_m, 1.4 * near_m, dist);
#endif
    // where the variants lie: mid-scale noise for the first (moss in the damp hollows of a slope's
    // 50 m), large-scale for the second (stands of broadleaf over the 170 m), soft-edged here and
    // sharpened by the height blend below
    var wb = 0.0;
    var wc = 0.0;
    if (m.surfaces[3] != 0u && q.x > 0.0) {
        wb = smoothstep(1.0 - q.x - 0.12, 1.0 - q.x + 0.12, mB * 0.65 + mM * 0.35);
    }
    if (m.surface_normals[1] != 0u && r.z > 0.0) {
        wc = smoothstep(1.0 - r.z - 0.15, 1.0 - r.z + 0.15, mA * 0.7 + (1.0 - mB) * 0.3);
    }
    // OFP-GROUND-EARTH (WGR_OFP_GROUND_EARTH=1, per frame: tp.snow_pad bit 1, default OFF -- the 2026-11-29 A/B was not
    // clearly better; off = the sets placed by noise alone, as before): the Whole World's layer rules (EARTH-GROUND3, after SmartImposter's groundMaterial, MIT,
    // THIRD_PARTY_NOTICES 1.11) placing the OFP sets by the landform instead of by noise alone. Grass: the bare soil
    // (variant) on convex, south-facing, steep ground that drains and burns off, lush turf in the hollows (the meadow grade follows the same index); forest: the moss
    // (variant) in damp hollows and on north-facing ground, thinned on dry ridges; both: the damp darkening of the macro
    // layer gathers in the hollows. Convexity from the heightfield at the grid's own spacing (5 taps).
    ofp_lf_dry = 0.0;
    let lf_kind = m.surface_normals[0];
    if (ofp_rules(2u) && (lf_kind == TWK_GRASS || lf_kind == TWK_FOREST) && dist < 400.0) {
        let d = max(tp.terrain_grid, 25.0);
        let h0 = grid_height(abs_p.xz);
        let lap = grid_height(abs_p.xz + vec2<f32>(d, 0.0)) + grid_height(abs_p.xz - vec2<f32>(d, 0.0))
                + grid_height(abs_p.xz + vec2<f32>(0.0, d)) + grid_height(abs_p.xz - vec2<f32>(0.0, d)) - 4.0 * h0;
        let convex = clamp(-lap / (d * d) * 400.0, -1.0, 1.0);
        let south = clamp(-gn.z * 2.5, -1.0, 1.0);
        let steep = 1.0 - clamp(gn.y, 0.0, 1.0);
        let nb = gp_spread(mB) - 0.5;
        let nm = gp_spread(mM) - 0.5;
        if (lf_kind == TWK_GRASS) {
            let dry_n = 0.45 + 0.4 * convex + 0.3 * south + 0.6 * steep + nb * 0.45 + nm * 0.25;
            ofp_lf_dry = clamp(dry_n - 0.5, -0.5, 0.5);
            wb = clamp(wb * mix(0.45, 1.5, smoothstep(0.3, 0.8, dry_n)), 0.0, 1.0);
        } else {
            let wet_n = 0.45 - 0.45 * convex - 0.25 * south - 0.4 * steep + nb * 0.5 + nm * 0.25;
            wb = clamp(max(wb * mix(0.35, 1.0, smoothstep(0.2, 0.6, wet_n)), smoothstep(0.55, 0.85, wet_n) * (q.x / 0.3)),
                       0.0, 1.0);
        }
        ofp_lf_damp = smoothstep(0.25, 0.85, -convex + nm * 0.6) * (1.0 - smoothstep(0.3, 0.6, steep));
    } else {
        ofp_lf_damp = 0.0;
    }
#ifdef GROUND_PBR_POM
    // GROUND-POM: march the set that dominates here (its own scale, offset and relief depth), then
    // read every map at the displaced point
    let pv = m.surface_uvs[2].v; // relief depth (m) of base, variant, variant2; POM distance (m)
    var xz = abs_p.xz;
    var pom_sh = 0.0;
#ifdef GROUND_PBR_POM_DENTS
    gd_slope = vec2<f32>(0.0);
    gd_press = 0.0;
#endif
    let pom_far = max(pv.w, 1.0);
    let pom_k = 1.0 - smoothstep(0.8 * pom_far, 1.3 * pom_far, dist);
    if (pom_k > 0.0) {
        var pw = 0u;
        var pS = pv.x;
        var pm = p.x;
        var po = vec2<f32>(0.0);
        let wa = 1.0 - max(wb, wc);
        if (wb > wa && wb >= wc) { pw = 1u; pS = pv.y; pm = p.y; po = vec2<f32>(17.3, 5.1); }
        if (wc > wa && wc > wb) { pw = 2u; pS = pv.z; pm = r.y; po = vec2<f32>(3.7, 29.9); }
        var th = m.surfaces[2];
        if (pw == 1u) { th = m.surfaces[5]; }
        if (pw == 2u) { th = m.surface_normals[3]; }
        if (pS > 0.0 && th != 0u) {
            let cap = m.surface_uvs[3].v.x;
            let pr = gp_pom(th, (xz + po) * pm, pm, r.w, pS * pom_k, rel, gn, dwx.xz * pm, dwy.xz * pm,
                            mix(0.5, 1.0, pom_k), select(cap, 48.0, cap <= 0.0), abs_p.xz, pom_k);
            xz += pr.xy;
            pom_sh = pr.z * pom_k;
        }
    }
#else
    let xz = abs_p.xz;
#endif
#ifdef GROUND_PBR_FAR
    var A = gp_set_far(entry, 0u, xz, p.x, dwx.xz, dwy.xz, far_k, t.x, r.w, mean_k);
#else
    var A = gp_set(entry, 0u, xz, p.x, dwx.xz, dwy.xz, far_k, t.x, r.w);
#endif
#ifdef GROUND_PBR_HARD
    // GROUND-PBR-ROCK: brightness, saturation, shore wetness, steep projection
    let hw = m.surface_uvs[2].u;
    // Steep faces (a set with `steep`): the top-down projection stretches a cliff's texels down
    // its fall line (1 / n.y: x2 at 60 degrees), so the base set is also projected on the
    // dominant vertical plane (biplanar) and blended in from n.y 0.85 down to 0.55. Only the
    // steep pixels pay the second set of taps. Its slope (texture u along the face, v down it) is
    // turned into the heightfield's d/dx, d/dz: u along the face's horizontal axis, v down the
    // fall line.
    if (hw.w > 0.5) {
        var sw = 1.0 - smoothstep(0.55, 0.85, gn.y);
#ifdef GROUND_PBR_FAR
        sw *= 1.0 - mean_k; // the mean has no projection
#endif
        if (sw > 0.0) {
            let xside = abs(gn.x) > abs(gn.z);
            let sp = select(vec2<f32>(abs_p.x, -abs_p.y), vec2<f32>(abs_p.z, -abs_p.y), xside);
            let sdx = select(vec2<f32>(dwx.x, -dwx.y), vec2<f32>(dwx.z, -dwx.y), xside);
            let sdy = select(vec2<f32>(dwy.x, -dwy.y), vec2<f32>(dwy.z, -dwy.y), xside);
            var s_off = vec2<f32>(0.0);
#ifdef GROUND_POM_ALL
#ifdef GROUND_PBR_POM
            // GROUND-POM-ALL (owner 2026-11-19: "on Malden the mountain texture has no parallax"): the side
            // projection that takes over a steep face had none -- the top-down march lands on the set the
            // face no longer shows. March the base set in the face's own frame: plane axes (u, v) = the
            // projection's (horizontal along the face, down), up = out of the face. An orthonormal map, so
            // gp_pom's dot products hold; the sun goes through the same map for the self-shadow.
            if (pom_k > 0.0 && pv.x > 0.0 && m.surfaces[2] != 0u) {
                let sg = select(sign(gn.z), sign(gn.x), xside);
                let sgn = select(1.0, sg, sg != 0.0);
                let Lw = -frame.sun_dir_world.xyz;
                let rel_f = select(vec3<f32>(rel.x, sgn * rel.z, -rel.y), vec3<f32>(rel.z, sgn * rel.x, -rel.y), xside);
                let gn_f = select(vec3<f32>(gn.x, sgn * gn.z, -gn.y), vec3<f32>(gn.z, sgn * gn.x, -gn.y), xside);
                let L_f = select(vec3<f32>(Lw.x, sgn * Lw.z, -Lw.y), vec3<f32>(Lw.z, sgn * Lw.x, -Lw.y), xside);
                let st_s = (sp + vec2<f32>(11.3, 7.9)) * p.x;
                let cap_s = m.surface_uvs[3].v.x;
                let prs = gp_pom_hx(m.surfaces[2], gp_hex3(st_s, r.w), p.x, pv.x * pom_k, rel_f, gn_f, sdx * p.x, sdy * p.x,
                                    mix(0.5, 1.0, pom_k), select(cap_s, 48.0, cap_s <= 0.0), abs_p.xz, 0.0, L_f);
                s_off = prs.xy;
                pom_sh = mix(pom_sh, prs.z * pom_k, sw);
            }
#endif
#endif
            var S = gp_set(entry, 0u, sp + s_off + vec2<f32>(11.3, 7.9), p.x, sdx, sdy, far_k, t.x, r.w);
            let fall = gn.xz / max(length(gn.xz), 1e-4);
            let along = select(vec2<f32>(1.0, 0.0), vec2<f32>(0.0, 1.0), xside);
            S.s = along * S.s.x + fall * S.s.y;
            A = gp_mix(A, S, sw);
        }
    }
#endif
    // height blend: each set's height plus its weight; the highest wins within a 0.25 band
    let ka = A.h.z + (1.0 - max(wb, wc)) * 2.0;
    var top = ka;
    var B: GpTap;
    var C: GpTap;
    var kb = -10.0;
    var kc = -10.0;
    if (wb > 0.01) {
#ifdef GROUND_PBR_FAR
        B = gp_set_far(entry, 1u, xz + vec2<f32>(17.3, 5.1), p.y, dwx.xz, dwy.xz, far_k, t.x, r.w, mean_k);
#else
        B = gp_set(entry, 1u, xz + vec2<f32>(17.3, 5.1), p.y, dwx.xz, dwy.xz, far_k, t.x, r.w);
#endif
        kb = B.h.z + wb * 2.0;
        top = max(top, kb);
    }
    if (wc > 0.01) {
#ifdef GROUND_PBR_FAR
        C = gp_set_far(entry, 2u, xz + vec2<f32>(3.7, 29.9), r.y, dwx.xz, dwy.xz, far_k, t.x, r.w, mean_k);
#else
        C = gp_set(entry, 2u, xz + vec2<f32>(3.7, 29.9), r.y, dwx.xz, dwy.xz, far_k, t.x, r.w);
#endif
        kc = C.h.z + wc * 2.0;
        top = max(top, kc);
    }
    let floor_h = top - 0.25;
    let ba = max(ka - floor_h, 0.0);
    let bb = max(kb - floor_h, 0.0);
    let bc = max(kc - floor_h, 0.0);
    let bs = max(ba + bb + bc, 1e-5);
    var c = A.c * (ba / bs);
    var sl = A.s * (ba / bs);
    var arh = A.h * (ba / bs);
    if (bb > 0.0) { c += B.c * (bb / bs); sl += B.s * (bb / bs); arh += B.h * (bb / bs); }
    if (bc > 0.0) { c += C.c * (bc / bs); sl += C.s * (bc / bs); arh += C.h * (bc / bs); }
    // near detail: the base set's own normal, finer, also hex-tiled (no repeat even at the feet)
    let dk = (1.0 - smoothstep(3.0, 12.0, dist)) * select(0.0, 1.0, p.z > 0.0);
    if (dk > 0.0) {
        let d = gp_hex(entry, 0u, xz * p.z + vec2<f32>(0.53, 0.19), dwx.xz * p.z, dwy.xz * p.z, r.w, false);
        sl += d.s * (dk * 0.45);
    }
    // the set's mean (its last mip): the reference for the tone and the far hand-over
    let ml = srgb_to_linear(textureSampleLevel(ground[m.surfaces[0]], ground_samp, vec2<f32>(0.5), 16.0).rgb);
    // the grade (brightness, saturation) of the photographs, before the variation
    let grade = m.surface_uvs[2].u;
    // slots: surface_uvs[2].u = brightness, saturation, shoreWet (rock, hw.z), steep (rock, hw.w);
    // surface_uvs[3].u = chroma, tint (grass/field/dirt)
    let ct = m.surface_uvs[3].u;
    var cl = tws_sat(srgb_to_linear(max(c, vec3<f32>(0.0))) * grade.x, grade.y);
    // GROUND-MEADOW: the photo's own brightness against its mean, before any grade toward OFP
    let gm_lr = gp_lum(cl) / max(gp_lum(tws_sat(ml * grade.x, grade.y)), 1e-4);
    var rough = arh.y;
    // macro variation at tens of metres: brightness, a drier-warmer / greener hue, damp hollows
    let mv = mA * 0.6 + mB * 0.4;
    cl *= 1.0 + (mv - 0.5) * 0.8 * t.y;
    cl *= mix(vec3<f32>(1.0), mix(vec3<f32>(0.94, 1.04, 0.95), vec3<f32>(1.06, 0.99, 0.9), smoothstep(0.3, 0.7, mB)), t.y);
    let wet = max(smoothstep(0.58, 0.8, 1.0 - (mA * 0.5 + mM * 0.5)), 0.7 * ofp_lf_damp) * t.z * t.y;
    cl *= mix(1.0, 0.62, wet);
    rough *= mix(1.0, 0.55, wet);
#ifdef GROUND_PBR_HARD
    // GROUND-PBR-ROCK: the damp band just above the sea (a set with `shoreWet`), as Tidewater's
    // sand has it (tw_beach_sand: the berm's height follows the slope, mottled drying patches)
    if (hw.z > 0.0) {
        let h_sea = abs_p.y - tp.sea_level;
        let grade = length(gn.xz) / max(gn.y, 0.2);
        let damp = smoothstep(clamp(grade * 5.0, 1.9, 3.0), 0.5, h_sea + (mM - 0.5) * 0.6)
                 * mix(0.6, 1.0, smoothstep(0.3, 0.7, mB + (mM - 0.5) * 0.4)) * hw.z;
        cl = mix(cl, tws_sat(cl * 0.55, 1.12), damp);
        rough *= mix(1.0, 0.45, damp);
    }
#endif
    // tone: toward the OFP layer's brightness by `tone` (keeps the island's balance)
#ifdef GROUND_PBR_HARD
    // GROUND-PBR-ROCK: sand, rock and gravel tone toward the far kind colour itself, per channel (its
    // mean colour, macro drifts and dry/damp shading included), so the photo hands over to the far
    // ground with no seam and the island keeps Tidewater's palette; the photo keeps its structure
    let gkind = m.surface_normals[0];
    if (gkind == TWK_SAND || gkind == TWK_ROCK || gkind == TWK_GRAVEL) {
        let fl = srgb_to_linear(far_srgb);
        cl = mix(cl, cl * clamp(fl / max(tws_sat(ml * grade.x, grade.y), vec3<f32>(1e-4)), vec3<f32>(0.25), vec3<f32>(4.0)),
                 clamp(q.w, 0.0, 1.0));
    } else if (gp_lum(anchor) > 0.0) {
#else
    if (gp_lum(anchor) > 0.0) {
#endif
        cl = mix(cl, cl * clamp(gp_lum(anchor) / max(gp_lum(ml) * grade.x, 1e-4), 0.4, 2.5), clamp(q.w, 0.0, 1.0));
        // chroma: toward the layer's mean colour per channel (hue as well as brightness), so a photo
        // set under the grass blades keeps OFP's green on average and only its structure shows
        if (ct.x > 0.0) {
            var mlc = ml;
            // GROUND-ALLMAPS (a material with its own meadow scale, ct.w > 0: Nogova): the pull is taken against the
            // mean of the sets ACTUALLY blended here, not the base set's alone. Against the base mean the pale,
            // blue-heavy grass_soil variant (sRGB mean 110,96,62 vs the base's 79,61,21: x3 in blue) was multiplied by
            // anchor / base mean per channel -- the pale blue-grey blotches on Nogova (A/B 2026-11-18, chroma 0.9).
#ifdef GROUND_FAR_CONTRAST
            // GROUND-FAR-CONTRAST: against the blended sets' mean on every map (the pale variant blotches)
            if (true) {
#else
            if (ct.w > 0.0) {
#endif
                var msum = ml * ba;
                if (bb > 0.0) {
                    msum += srgb_to_linear(textureSampleLevel(ground[m.surfaces[3]], ground_samp, vec2<f32>(0.5), 16.0).rgb) * bb;
                }
                if (bc > 0.0) {
                    msum += srgb_to_linear(textureSampleLevel(ground[m.surface_normals[1]], ground_samp, vec2<f32>(0.5), 16.0).rgb) * bc;
                }
                mlc = msum / bs;
            }
            let mg = tws_sat(mlc * grade.x, grade.y);
            cl = mix(cl, cl * clamp(anchor / max(mg, vec3<f32>(1e-4)), vec3<f32>(0.25), vec3<f32>(4.0)), clamp(ct.x, 0.0, 1.0));
        }
    }
    // tint (ct.y): > 0 pushes the layer toward a lush saturated green (the owner's meadow reference), < 0
    // darkens it to a loam brown; both fade out with the hand-over below, so the far colour is untouched
    if (ct.y > 0.0) {
        cl *= mix(vec3<f32>(1.0), vec3<f32>(0.70, 1.08, 0.70), clamp(ct.y, 0.0, 1.0));
    } else if (ct.y < 0.0) {
        cl *= mix(vec3<f32>(1.0), vec3<f32>(0.66, 0.62, 0.56), clamp(-ct.y, 0.0, 1.0));
    }
#ifdef GROUND_FAR_CONTRAST
    // GROUND-FAR-CONTRAST: past the feet the kinds without a grade of their own keep the photo's light and dark
    // steepened about its mean (x1.6 in log at strength 1), as the meadow grade does for the grass kind; out by
    // 90 m, where the set is its far mean (whose plain taps streak when steepened)
    if (m.surface_normals[0] != TWK_GRASS && m.surface_normals[0] != TWK_MOOR) {
        let sk = smoothstep(8.0, 25.0, dist) * (1.0 - smoothstep(50.0, 90.0, dist)) * clamp(gfc_strength, 0.0, 2.0);
        cl *= pow(clamp(gm_lr, 0.2, 5.0), 0.6 * sk);
    }
#endif
    // ct.w: the material's meadow-grade scale (0 = the default 1; GROUND-ALLMAPS sets a third on Nogova)
    let meadow_scale = select(ct.w, 1.0, ct.w <= 0.0);
    if (gp_meadow > 0.0 && m.surface_normals[0] == TWK_GRASS) {
        cl = gp_meadow_grade(cl, gm_lr, mA, mB, mM, abs_p, rel, dwx, dwy, gn, meadow_scale);
    }
    // EVERON-LOOK (gp_dirt_var): the grass set's soil variant (grass_soil: the pale, flat bare patches between the
    // turf, owner pose 1) takes the bare soil's variation and contrast, by its share of the height blend; its own
    // photo structure against its own mean drives the contrast
    if (gp_dirt_var > 0.0 && m.surface_normals[0] == TWK_GRASS && bb > 0.0) {
        let meanB = srgb_to_linear(textureSampleLevel(ground[m.surfaces[3]], ground_samp, vec2<f32>(0.5), 16.0).rgb);
        let lrB = gp_lum(srgb_to_linear(max(B.c, vec3<f32>(0.0)))) / max(gp_lum(meanB), 1e-4);
        var rB = rough;
        let gB = gp_soil_grade(cl, lrB, abs_p, dist, gn, &rB);
        let wB = bb / bs;
        cl = mix(cl, gB, wB);
        rough = mix(rough, rB, wB);
        // the turf's edge: darker, damper soil where the grass meets the bare patch
        cl *= 1.0 - 0.28 * (4.0 * wB * (1.0 - wB)) * clamp(gp_dirt_var, 0.0, 1.5);
    }
    if (m.surface_normals[0] == TWK_MOOR) {
        cl = gp_tundra_grade(cl, mA, mB, mM, abs_p, rel, dwx, dwy, gn);
    }
    if (gp_season > 0.5 && (frame.relief.z > 0.0 || frame.relief.w != 0.0)) {
        let s_lum = gp_lum(cl);
        if (m.surface_normals[0] == TWK_GRASS) {
            // winter turf: dull straw-brown, keeping the photo's light and dark
            let w = smoothstep(0.8, 1.0, frame.relief.z) * select(1.0, 0.0, frame.relief.w < 0.0 && frame.relief.z < 0.95);
            cl = mix(cl, vec3<f32>(s_lum) * vec3<f32>(1.30, 1.06, 0.62), 0.55 * w);
        } else if (m.surface_normals[0] == TWK_FOREST) {
            // leaf litter: fresh and warm while the leaves come down, browner through the winter, gone by May
            let fresh = smoothstep(0.02, 0.5, frame.relief.z) * smoothstep(0.3, 1.0, max(frame.relief.w, 0.0));
            let old = smoothstep(0.6, 1.0, frame.relief.z);
            let litter = mix(vec3<f32>(1.38, 0.92, 0.52), vec3<f32>(1.15, 0.92, 0.70), old) * s_lum;
            cl = mix(cl, litter, 0.45 * max(fresh, 0.7 * old));
        }
    }
    // EVERON-LOOK: the grass ground's saturation (gp_grass_desat), before the hand-over: the far kind colour it hands
    // over to (tw_far_kind) carries the same share already
    if (m.surface_normals[0] == TWK_GRASS) {
        cl = gp_desat(cl, gp_grass_desat);
    }
    // the hand-over: past ~0.6x the near distance the photo's structure rides the far kind colour,
    // so the far ground (and its satellite) meets it with no band
    let near = max(p.w, 5.0);
#ifdef GROUND_PBR_FAR
    // GROUND-PBR-FAR: no colour hand-over -- the far terrain carries the set too; the relief fades
    // over the old band with the taps (the means are flat) and the photo's colour stays the photo's
    let fade = 0.0;
    let nfade = mean_k;
#else
    let fade = smoothstep(0.6 * near, 1.4 * near, dist);
#endif
    if (fade > 0.0) {
        let structured = srgb_to_linear(far_srgb) * clamp(gp_lum(srgb_to_linear(c)) / max(gp_lum(ml), 1e-4), 0.5, 1.6);
        cl = mix(cl, structured, fade);
    }
    // EVERON-LOOK: the bare soil's variation and contrast (gp_dirt_var)
    if (gp_dirt_var > 0.0 && (m.surface_normals[0] == TWK_FIELD || m.surface_normals[0] == TWK_DIRT)) {
        cl = gp_soil_grade(cl, gm_lr, abs_p, dist, gn, &rough);
    }
    // ROAD-ASPHALT2: the runway tiles' wear, cracks, repairs and large-scale tone (asphalt.wgsl)
    if (gp_asphalt2 > 0.5 && m.surface_normals[0] == 12u) {
        let aw = asphalt_wear(abs_p.xz, abs_p.xz, -1.0, 1.0, max(length(dwx), length(dwy)), dist,
            vec2<i32>(floor(abs_p.xz / 32.0)));
        cl = mix(cl * aw.tint, aw.soil, aw.dirt);
        rough += aw.rough;
    }
    var o: GroundPbr;
    o.albedo = ground_linear_to_srgb(max(cl, vec3<f32>(0.0)));
#ifdef GROUND_PBR_POM_DENTS
    // FOOTPRINT-POM: a pressed print floor loses most of the set's own bumps; its walls tilt the normal
    sl *= 1.0 - 0.75 * gd_press;
#endif
#ifdef GROUND_PBR_FAR
    o.slope = sl * q.z * (1.0 - nfade);
#else
    o.slope = sl * q.z * (1.0 - fade);
#endif
#ifdef GROUND_PBR_POM_DENTS
    o.slope += gd_slope;
#endif
    o.ao = mix(mix(1.0, clamp(arh.x, 0.0, 1.0), clamp(r.x, 0.0, 1.0)), 1.0, fade);
    o.rough = clamp(rough, 0.05, 1.0);
    o.height = arh.z;
#ifdef GROUND_PBR_POM
    o.shadow = pom_sh * (1.0 - fade);
#else
    o.shadow = 0.0;
#endif
    return o;
}

#ifdef GROUND_PBR_SNOW
// --- GROUND-PBR-SNOW (WGR_GROUND_PBR_SNOW=1; 2026-11-07) ------------------------------------------------------------
//
// Owner: "add some better snow textures ... make sure they have again the parallax mapping that I like". The snow
// cover is dynamic (snowfall deposit or the snowline, snow_cover), so its photographed set is not a terrain kind:
// it rides one extra material past the layers (TerrainWgpu.cpp, kind lane 10, the LAST entry) and is laid wherever
// the cover lies, blended by the cover itself. The same machinery as ground_pbr -- hex-tiling, three sets with
// height-blended edges, the near detail normal, parallax with self-shadow -- with snow's own placement and grade:
//   * base: wind-crusted snow (a photograph with generated sastrugi in its height and normal);
//   * variant: the wind-shaped field (tens of metres), in patches by a 47 m noise;
//   * variant2: icy patches, where the cover is thin or pressed (refrozen melt) and the ground is flat;
//   * tone toward the procedural snow's brightness (exposure is calibrated against it; memory "sunlit snow is 5 EV
//     over grass"), so the photo brings structure and relief, not a brightness jump;
//   * a blue subsurface hint in the hollows of the relief (wetness lane), the existing glitter on top (snow_glitter);
//   * pressed snow (tracks, footprints: `compacted`) loses its relief: the parallax depth falls with it.
const TWK_SNOW: u32 = 10u;

struct SnowPbr {
    albedo: vec3<f32>, // linear
    slope: vec2<f32>,
    ao: f32,
    rough: f32,
    shadow: f32,
    k: f32, // the photo's share (fades to the procedural snow over 0.6..1.4x nearMetres)
};

// 1 + the snow set's material, or 0 when it is not bound
fn snow_pbr_entry() -> u32 {
    let n = arrayLength(&terrain_materials);
    if (n < 2u) { return 0u; }
    if (terrain_materials[n - 1u].surface_normals[0] != TWK_SNOW || terrain_materials[n - 1u].surfaces[0] == 0u) {
        return 0u;
    }
    return n;
}

// 1 + the thin / pressed snow set's material (kind lane 11, the entry before the snow's), or 0
const TWK_SNOW_THIN: u32 = 11u;
fn snow_thin_entry() -> u32 {
    let n = arrayLength(&terrain_materials);
    if (n < 3u) { return 0u; }
    if (terrain_materials[n - 2u].surface_normals[0] != TWK_SNOW_THIN || terrain_materials[n - 2u].surfaces[0] == 0u) {
        return 0u;
    }
    return n - 1u;
}

fn snow_pbr_mix(a: SnowPbr, b: SnowPbr, t: f32) -> SnowPbr {
    var o: SnowPbr;
    o.albedo = mix(a.albedo, b.albedo, t);
    o.slope = mix(a.slope, b.slope, t);
    o.ao = mix(a.ao, b.ao, t);
    o.rough = mix(a.rough, b.rough, t);
    o.shadow = mix(a.shadow, b.shadow, t);
    o.k = mix(a.k, b.k, t);
    return o;
}

fn snow_pbr(e: u32, abs_p: vec3<f32>, rel: vec3<f32>, dwx: vec3<f32>, dwy: vec3<f32>, gn: vec3<f32>,
            proc_lin: vec3<f32>, compacted: f32, depth: f32) -> SnowPbr {
    let m = terrain_materials[e];
    let p = m.surface_uvs[0].u; // 1/metres, 1/variant metres, 1/detail metres, near distance
    let q = m.surface_uvs[0].v; // variant amount, height contrast, normal strength, tone
    let r = m.surface_uvs[1].u; // ao strength, 1/variant2 metres, variant2 amount, hex rotation
    let t = m.surface_uvs[1].v; // far scale, macro strength, subsurface hint, -
    let dist = length(rel);
    var o: SnowPbr;
    o.albedo = proc_lin;
    o.ao = 1.0;
    o.rough = 1.0;
    let near = max(p.w, 5.0);
    o.k = 1.0 - smoothstep(0.6 * near, 1.4 * near, dist);
    if (o.k <= 0.0) { return o; }
    let far_k = smoothstep(18.0, 45.0, dist);
    // placement noise in local coordinates (f32 precision at Malden's x ~ 10 km)
    let lp = abs_p.xz - floor(abs_p.xz / 4096.0) * 4096.0;
    let nB = 0.5 + 0.5 * snow_noise(lp / 47.0).x;
    let nC = 0.5 + 0.5 * snow_noise(lp / 23.0 + vec2<f32>(13.1, 4.7)).x;
    var wb = 0.0;
    var wc = 0.0;
    if (m.surfaces[3] != 0u && q.x > 0.0) {
        wb = smoothstep(1.0 - q.x - 0.15, 1.0 - q.x + 0.15, nB);
    }
    if (m.surface_normals[1] != 0u && r.z > 0.0) {
        let thin = 1.0 - smoothstep(0.03, 0.15, depth);
        wc = smoothstep(1.0 - r.z - 0.12, 1.0 - r.z + 0.12, nC + 0.35 * max(thin, compacted)) * smoothstep(0.85, 0.97, gn.y);
    }
#ifdef GROUND_PBR_POM
    let pv = m.surface_uvs[2].v; // relief depth (m) of base, variant, variant2; POM distance (m)
    var xz = abs_p.xz;
    let pom_far = max(pv.w, 1.0);
    let pom_k = (1.0 - smoothstep(0.6 * pom_far, pom_far, dist)) * (1.0 - 0.8 * compacted);
    if (pom_k > 0.0) {
        var pS = pv.x;
        var pm = p.x;
        var po = vec2<f32>(0.0);
        var th = m.surfaces[2];
        let wa = 1.0 - max(wb, wc);
        if (wb > wa && wb >= wc) { pS = pv.y; pm = p.y; po = vec2<f32>(17.3, 5.1); th = m.surfaces[5]; }
        if (wc > wa && wc > wb) { pS = pv.z; pm = r.y; po = vec2<f32>(3.7, 29.9); th = m.surface_normals[3]; }
        if (pS > 0.0 && th != 0u) {
            let pr = gp_pom(th, (xz + po) * pm, pm, r.w, pS * pom_k, rel, gn, dwx.xz * pm, dwy.xz * pm, mix(0.5, 1.0, pom_k), 48.0,
                            abs_p.xz, 0.0);
            xz += pr.xy;
            o.shadow = pr.z * pom_k;
        }
    }
#else
    let xz = abs_p.xz;
#endif
    let A = gp_set(e, 0u, xz, p.x, dwx.xz, dwy.xz, far_k, t.x, r.w);
    let ka = A.h.z + (1.0 - max(wb, wc)) * 2.0;
    var top = ka;
    var B: GpTap;
    var C: GpTap;
    var kb = -10.0;
    var kc = -10.0;
    if (wb > 0.01) {
        B = gp_set(e, 1u, xz + vec2<f32>(17.3, 5.1), p.y, dwx.xz, dwy.xz, far_k, t.x, r.w);
        kb = B.h.z + wb * 2.0;
        top = max(top, kb);
    }
    if (wc > 0.01) {
        C = gp_set(e, 2u, xz + vec2<f32>(3.7, 29.9), r.y, dwx.xz, dwy.xz, far_k, t.x, r.w);
        kc = C.h.z + wc * 2.0;
        top = max(top, kc);
    }
    let floor_h = top - 0.25;
    let ba = max(ka - floor_h, 0.0);
    let bb = max(kb - floor_h, 0.0);
    let bc = max(kc - floor_h, 0.0);
    let bs = max(ba + bb + bc, 1e-5);
    var c = A.c * (ba / bs);
    var sl = A.s * (ba / bs);
    var arh = A.h * (ba / bs);
    if (bb > 0.0) { c += B.c * (bb / bs); sl += B.s * (bb / bs); arh += B.h * (bb / bs); }
    if (bc > 0.0) { c += C.c * (bc / bs); sl += C.s * (bc / bs); arh += C.h * (bc / bs); }
    let dk = (1.0 - smoothstep(3.0, 12.0, dist)) * select(0.0, 1.0, p.z > 0.0);
    if (dk > 0.0) {
        let d = gp_hex(e, 0u, xz * p.z + vec2<f32>(0.53, 0.19), dwx.xz * p.z, dwy.xz * p.z, r.w, false);
        sl += d.s * (dk * 0.45);
    }
    let ml = srgb_to_linear(textureSampleLevel(ground[m.surfaces[0]], ground_samp, vec2<f32>(0.5), 16.0).rgb);
    let grade = m.surface_uvs[2].u;
    var cl = tws_sat(srgb_to_linear(max(c, vec3<f32>(0.0))) * grade.x, grade.y);
    // tone: the base set's mean onto the procedural snow's brightness; the ice keeps its own darker share
    cl = mix(cl, cl * clamp(gp_lum(proc_lin) / max(gp_lum(ml) * grade.x, 1e-4), 0.3, 3.0), clamp(q.w, 0.0, 1.0));
    // a large-scale brightness drift (macro lane), as the wind leaves fresher and older snow
    cl *= 1.0 + (nB - 0.5) * 0.12 * t.y;
    // subsurface hint: light scattered inside the snow comes out bluer in the hollows of the relief
    cl *= mix(vec3<f32>(1.0), vec3<f32>(0.80, 0.89, 1.0), (1.0 - smoothstep(0.15, 0.6, arh.z)) * clamp(t.z, 0.0, 1.0));
    // pressed snow is smoother and a little greyer (the procedural snow already darkens it)
    o.albedo = max(cl, vec3<f32>(0.0));
    o.slope = sl * q.z * (1.0 - 0.7 * compacted);
    o.ao = mix(1.0, clamp(arh.x, 0.0, 1.0), clamp(r.x, 0.0, 1.0));
    o.rough = clamp(arh.y, 0.05, 1.0);
    return o;
}
#endif
#endif

// adds one cell's kinds, weighted by its cross-fade weight, to the per-kind weights / anchor sums
// (PERF, 2026-10-14) The kinds present at a pixel, in TWO register slots (the heaviest two of up to
// eight contributions from the four cross-faded cells). Per-kind arrays indexed by a runtime kind
// spilled to local memory and cost more than the shading itself.
struct TwSlots {
    k0: u32,
    w0: f32,
    c0: vec3<f32>,
    k1: u32,
    w1: f32,
    c1: vec3<f32>,
    total: f32,
};

fn tw_slot_add(s: ptr<function, TwSlots>, kind: u32, w: f32, c: vec3<f32>) {
    if (kind == 0u || w <= 0.0) { return; }
    (*s).total += w;
    if ((*s).k0 == kind || (*s).w0 <= 0.0) {
        (*s).k0 = kind;
        (*s).w0 += w;
        (*s).c0 += c * w;
    } else if ((*s).k1 == kind || (*s).w1 <= 0.0) {
        (*s).k1 = kind;
        (*s).w1 += w;
        (*s).c1 += c * w;
    } else if (w > (*s).w1) {
        (*s).k1 = kind;
        (*s).w1 = w;
        (*s).c1 = c * w;
    }
}

fn tw_acc(s: ptr<function, TwSlots>, t: TwCell, wc: f32) {
    if (t.ka == 0u) { return; }
    tw_slot_add(s, t.ka, wc * t.a, t.ca);
    tw_slot_add(s, t.kb, wc * (1.0 - t.a), t.cb);
}

// Tidewater Terrain.js's per-pixel detail samples (dN 1.9 m, dM 6.7 m, dF 0.63 m, the 173 m / 47 m
// macro), camera-relative like twr_tri
struct TwIn {
    dN: vec4<f32>,
    dM: vec4<f32>,
    dF: vec4<f32>,
    macroA: f32,
    macroB: f32,
    mcr: f32,
};

fn tw_rel_uv(rel: vec2<f32>, cam: vec2<f32>, a: f32, s: f32) -> vec2<f32> {
    return tws_rot(rel, a) / s + fract(tws_rot(cam, a) / s);
}

fn tw_inputs(det: u32, abs_p: vec3<f32>, rel: vec3<f32>, dwx: vec3<f32>, dwy: vec3<f32>) -> TwIn {
    let cam = frame.cam_pos.xz;
    var o: TwIn;
    o.macroA = twd(det, tws_rot(abs_p.xz, 0.7) / 173.0, vec2<f32>(0.0), vec2<f32>(0.0)).w;
    o.macroB = twd(det, tws_rot(abs_p.xz, 2.1) / 47.0, vec2<f32>(0.0), vec2<f32>(0.0)).w;
    o.mcr = o.macroA * 0.6 + o.macroB * 0.4;
    o.dN = twd(det, tw_rel_uv(rel.xz, cam, 0.0, 1.9), dwx.xz / 1.9, dwy.xz / 1.9);
    o.dM = twd(det, tw_rel_uv(rel.xz, cam, 1.3, 6.7) + 0.21, tws_rot(dwx.xz, 1.3) / 6.7, tws_rot(dwy.xz, 1.3) / 6.7);
    o.dF = twd(det, tw_rel_uv(rel.xz, cam, 2.4, 0.63) + 0.53, tws_rot(dwx.xz, 2.4) / 0.63, tws_rot(dwy.xz, 2.4) / 0.63);
    return o;
}

// Tidewater's palette carries OFP's colour: scaled per channel so its reference tone becomes the
// layer's own mean (Everon keeps its greens; only the structure is Tidewater's)
// (first capture: per channel alone carried Tidewater's saturated tropical greens over, and Everon's
// meadows went lime against the grass blades) -- the colour follows OFP's mean by luminance, and
// only 30 % of Tidewater's hue variation (dry, straw, lush patches) rides on it
fn tw_anchor(c: vec3<f32>, reference_srgb: vec3<f32>, anchor: vec3<f32>) -> vec3<f32> {
    if (anchor.x + anchor.y + anchor.z <= 0.0) { return c; }
    let reference = max(srgb_to_linear(reference_srgb), vec3<f32>(1e-4));
    let lw = vec3<f32>(0.2126, 0.7152, 0.0722);
    let toned = anchor * (dot(c, lw) / dot(reference, lw));
    let tinted = c * clamp(anchor / reference, vec3<f32>(0.25), vec3<f32>(4.0));
    return mix(toned, tinted, 0.3);
}

// TerrainShading.js terrainMeadowTone (MEADOW_* palette)
fn tw_meadow_tone(mA: f32, mB: f32, slope: f32, south: f32, detail: f32) -> vec3<f32> {
    let dd = detail - 0.5;
    let m = mA * 0.55 + mB * 0.45 + slope * 0.25 + south * 0.04 + dd * 0.28;
    let olive = smoothstep(0.52, 0.6, m);
    let yellow = smoothstep(0.6, 0.67, m);
    let straw = smoothstep(0.66, 0.73, m + (mB - 0.5) * 0.2);
    let lush = smoothstep(0.46, 0.37, mB * 0.7 + mA * 0.3 + slope * 0.2 + dd * 0.2);
    var c = mix(srgb_to_linear(vec3<f32>(0.25, 0.32, 0.1)), srgb_to_linear(vec3<f32>(0.36, 0.37, 0.14)), olive);
    c = mix(c, srgb_to_linear(vec3<f32>(0.5, 0.46, 0.2)), yellow * 0.8);
    c = mix(c, srgb_to_linear(vec3<f32>(0.62, 0.54, 0.33)), straw * 0.55);
    c = mix(c, srgb_to_linear(vec3<f32>(0.13, 0.2, 0.05)), lush * 0.75);
    return c;
}

// The land cover kinds (grass, forest floor, gravel, dirt, field), Terrain.js's land path: albedo
// in sRGB (as the legacy ground before its decode) and a micro-relief slope.
// anchor: the layer's OFP mean colour (linear); ofp: OFP's own blended colour here (sRGB, the field
// keeps its furrows from it); n: ground normal; rel: camera-relative position
fn tw_cover(kind: u32, det: u32, t: TwIn, anchor: vec3<f32>, ofp: vec3<f32>, abs_p: vec3<f32>, rel: vec3<f32>,
            n: vec3<f32>, dwx: vec3<f32>, dwy: vec3<f32>, wind: vec2<f32>) -> TwSand {
    let camDist = length(rel);
    let px = max(length(dwx), length(dwy));
    let cam = frame.cam_pos.xz;
    var col = vec3<f32>(0.0);
    var slope = vec2<f32>(0.0);
    if (kind == TWK_GRASS) {
        // tall-grass meadow: tone patches, clumps and tussocks, wind-combed streaks, soil between
        // the clumps seen from above, trodden patches
        var lawn = tw_meadow_tone(t.macroA, t.macroB, 1.0 - n.y, n.z, t.dM.w * 0.65 + t.dN.w * 0.35);
        let clump = t.dM.w * 0.6 + t.dN.y * 0.4;
        let clumpK = mix(0.34, 0.95, smoothstep(40.0, 140.0, camDist));
        lawn = lawn * ((clump - 0.5) * clumpK + 1.0) * ((t.dF.y - 0.4) * 0.22 + 1.0);
        lawn = lawn * mix(1.0, smoothstep(0.25, 0.55, t.dN.y * 0.5 + t.dM.y * 0.5) * 0.35 + 0.72, smoothstep(50.0, 160.0, camDist));
        let perp = vec2<f32>(-wind.y, wind.x);
        let combUV = vec2<f32>(dot(rel.xz, wind) / 7.5 + fract(dot(cam, wind) / 7.5),
                               dot(rel.xz, perp) / 0.9 + fract(dot(cam, perp) / 0.9)) + vec2<f32>(0.31, 0.77);
        let gx = vec2<f32>(dot(dwx.xz, wind) / 7.5, dot(dwx.xz, perp) / 0.9);
        let gy = vec2<f32>(dot(dwy.xz, wind) / 7.5, dot(dwy.xz, perp) / 0.9);
        let comb = twd(det, combUV, gx, gy).w;
        lawn = lawn * ((comb - 0.5) * 0.3 + 1.0);
        let NdV = clamp(dot(n, normalize(-rel)), 0.0, 1.0);
        let gapK = smoothstep(0.3, 0.95, NdV) * smoothstep(0.62, 0.3, clump);
        lawn = mix(lawn, srgb_to_linear(vec3<f32>(0.17, 0.13, 0.08)), gapK * 0.45);
        lawn = mix(lawn, tws_sat(lawn * 1.12, 1.15), smoothstep(0.45, 0.1, NdV) * 0.6);
        lawn = mix(lawn, srgb_to_linear(vec3<f32>(0.4, 0.33, 0.23)), smoothstep(0.72, 0.84, t.dN.y + (t.dM.y - 0.5) * 0.5) * 0.25);
        col = gp_desat(tw_anchor(lawn, vec3<f32>(0.3, 0.34, 0.12), anchor), gp_grass_desat);
    } else if (kind == TWK_FOREST) {
        // forest floor: leaf litter over dark humus, damp hollows, the greener cover from afar
        let litter = mix(srgb_to_linear(vec3<f32>(0.2, 0.15, 0.09)), srgb_to_linear(vec3<f32>(0.34, 0.25, 0.13)), t.dF.y);
        var floor_c = mix(srgb_to_linear(vec3<f32>(0.1, 0.16, 0.05)), litter, smoothstep(0.52, 0.7, t.dN.y));
        let far = smoothstep(40.0, 160.0, camDist);
        var cover = mix(srgb_to_linear(vec3<f32>(0.08, 0.13, 0.04)), srgb_to_linear(vec3<f32>(0.17, 0.24, 0.07)), smoothstep(0.3, 0.7, t.mcr));
        cover = mix(cover, srgb_to_linear(vec3<f32>(0.27, 0.29, 0.12)), smoothstep(0.66, 0.84, t.macroB + t.dM.w * 0.2) * 0.45);
        floor_c = mix(floor_c, cover, far * 0.8);
        floor_c = floor_c * ((t.mcr - 0.5) * 0.3 + 1.0);
        col = tw_anchor(floor_c, vec3<f32>(0.19, 0.18, 0.08), anchor);
        // litter relief: Tidewater's groundH, the soil channel at 1.9 m
        slope = tw_relief(det, rel.xz, cam, 1.9, 1, dwx, dwy) * 0.05;
    } else if (kind == TWK_GRAVEL) {
        // scree / shingle: stones of two tones, pale pebbles, a little moss between
        var scree = mix(srgb_to_linear(vec3<f32>(0.16, 0.13, 0.1)), srgb_to_linear(vec3<f32>(0.27, 0.24, 0.2)),
                        smoothstep(0.45, 0.75, t.dM.x + (t.dN.x - 0.5) * 0.3));
        let pebK = 1.0 - smoothstep(0.01, 0.04, px);
        scree = mix(scree, srgb_to_linear(vec3<f32>(0.5, 0.47, 0.42)), smoothstep(0.62, 0.8, t.dF.z) * 0.6 * pebK);
        scree = mix(scree, srgb_to_linear(vec3<f32>(0.13, 0.18, 0.06)), smoothstep(0.62, 0.8, t.dM.y + (t.dN.y - 0.45) * 0.5) * 0.35);
        scree = scree * ((t.dN.x - 0.5) * 0.3 + 1.0);
        col = tw_anchor(scree, vec3<f32>(0.24, 0.21, 0.17), anchor);
        slope = tw_relief(det, rel.xz, cam, 1.9, 0, dwx, dwy) * 0.04 + tw_relief(det, rel.xz, cam, 0.63, 2, dwx, dwy) * 0.01 * pebK;
    } else if (kind == TWK_MOOR || kind == TWK_PEAT) {
        // Kolgujev tundra / peat: dark olive-brown heath with grey-green moss patches (moor), dark wet fibrous
        // humus (peat); the tone is darker than the lit retail image on purpose (owner, round 3)
        let isPeat = kind == TWK_PEAT;
        var heath = mix(select(srgb_to_linear(vec3<f32>(0.22, 0.21, 0.13)), srgb_to_linear(vec3<f32>(0.13, 0.1, 0.07)), isPeat),
                        select(srgb_to_linear(vec3<f32>(0.33, 0.31, 0.2)), srgb_to_linear(vec3<f32>(0.2, 0.15, 0.1)), isPeat),
                        smoothstep(0.35, 0.75, t.dM.x + (t.dN.x - 0.5) * 0.4));
        heath = mix(heath, srgb_to_linear(vec3<f32>(0.2, 0.25, 0.16)), smoothstep(0.6, 0.8, t.dN.y) * select(0.45, 0.15, isPeat));
        heath = heath * ((t.dN.x - 0.5) * 0.4 + 1.0) * ((t.mcr - 0.5) * 0.25 + 1.0);
        col = tw_anchor(heath, select(vec3<f32>(0.26, 0.25, 0.16), vec3<f32>(0.16, 0.12, 0.08), isPeat), anchor) * select(0.78, 0.7, isPeat);
        slope = tw_relief(det, rel.xz, cam, 1.9, 1, dwx, dwy) * 0.05;
    } else {
        // bare / trodden earth (sandy soil, the field): two soil tones, small stones
        var dirt = mix(srgb_to_linear(vec3<f32>(0.38, 0.31, 0.23)), srgb_to_linear(vec3<f32>(0.5, 0.43, 0.32)), t.dM.w)
                   * ((t.dN.y - 0.4) * 0.35 + 0.95);
        dirt = mix(dirt, srgb_to_linear(vec3<f32>(0.56, 0.53, 0.48)), smoothstep(0.72, 0.82, t.dN.z) * 0.5);
        dirt = dirt * ((t.mcr - 0.5) * 0.25 + 1.0);
        col = tw_anchor(dirt, vec3<f32>(0.44, 0.37, 0.27), anchor);
        if (kind == TWK_FIELD) {
            // the field keeps OFP's furrows: its own luminance around the layer's mean
            let lum_o = dot(srgb_to_linear(ofp), vec3<f32>(0.2126, 0.7152, 0.0722));
            let lum_a = max(dot(anchor, vec3<f32>(0.2126, 0.7152, 0.0722)), 1e-4);
            col = col * clamp(lum_o / lum_a, 0.6, 1.5);
        }
        slope = tw_relief(det, rel.xz, cam, 1.9, 1, dwx, dwy) * 0.03;
    }
    var o: TwSand;
    o.albedo = ground_linear_to_srgb(max(col, vec3<f32>(0.0)));
    o.slope = slope;
    return o;
}

// (PERF, 2026-10-14) The far ground: past ~200 m every Tidewater term finer than its macro patches
// is sub-pixel (and faded out by footprint anyway), so a kind's colour there is its macro tone
// alone -- two detail taps instead of the 15-30 the near kinds take. Measured: the per-pixel ground
// cost 2.4 ms of a 1600x900 aerial frame on Everon (terrain colour 6.78 vs 4.39 ms without it).
fn tw_far_kind(kind: u32, macroA: f32, macroB: f32, anchor: vec3<f32>, n: vec3<f32>, h: f32) -> vec3<f32> {
    let mcr = macroA * 0.6 + macroB * 0.4;
    var col = vec3<f32>(0.0);
    if (kind == TWK_SAND) {
        let dryK = smoothstep(0.8, 3.0, h);
        col = mix(srgb_to_linear(vec3<f32>(0.83, 0.75, 0.6)), srgb_to_linear(vec3<f32>(0.9, 0.84, 0.72)),
                  smoothstep(0.3, 0.72, mcr + dryK * 0.2));
        col = mix(col, srgb_to_linear(vec3<f32>(0.84, 0.72, 0.55)), smoothstep(0.55, 0.8, 0.5 + (macroB - 0.5) * 0.6) * 0.45);
        let underW = smoothstep(0.12, -0.6, h);
        col = mix(col, mix(srgb_to_linear(vec3<f32>(0.84, 0.78, 0.64)), srgb_to_linear(vec3<f32>(0.72, 0.7, 0.58)),
                           smoothstep(1.0, 9.0, -h)), underW);
    } else if (kind == TWK_ROCK) {
        let rockMid = srgb_to_linear(vec3<f32>(0.3, 0.285, 0.265));
        col = mix(srgb_to_linear(vec3<f32>(0.15, 0.145, 0.135)), rockMid, smoothstep(0.1, 0.5, 0.45 + (mcr - 0.5) * 0.7));
        col = mix(col, srgb_to_linear(vec3<f32>(0.48, 0.455, 0.42)), smoothstep(0.5, 0.85, 0.45 + (mcr - 0.5) * 0.7));
        let lum = dot(anchor, vec3<f32>(0.2126, 0.7152, 0.0722));
        if (lum > 0.0) {
            col = col * clamp(lum / dot(rockMid, vec3<f32>(0.2126, 0.7152, 0.0722)), 0.6, 2.2);
        }
    } else if (kind == TWK_GRASS) {
        col = gp_desat(tw_anchor(tw_meadow_tone(macroA, macroB, 1.0 - n.y, n.z, 0.5), vec3<f32>(0.3, 0.34, 0.12), anchor),
                       gp_grass_desat);
    } else if (kind == TWK_FOREST) {
        var cover = mix(srgb_to_linear(vec3<f32>(0.08, 0.13, 0.04)), srgb_to_linear(vec3<f32>(0.17, 0.24, 0.07)), smoothstep(0.3, 0.7, mcr));
        cover = mix(cover, srgb_to_linear(vec3<f32>(0.27, 0.29, 0.12)), smoothstep(0.66, 0.84, macroB + 0.1) * 0.45);
        col = tw_anchor(cover * ((mcr - 0.5) * 0.3 + 1.0), vec3<f32>(0.19, 0.18, 0.08), anchor);
    } else if (kind == TWK_GRAVEL) {
        col = tw_anchor(srgb_to_linear(vec3<f32>(0.24, 0.21, 0.17)) * ((mcr - 0.5) * 0.3 + 1.0), vec3<f32>(0.24, 0.21, 0.17), anchor);
    } else if (kind == TWK_MOOR) {
        col = tw_anchor(srgb_to_linear(vec3<f32>(0.27, 0.26, 0.17)) * ((mcr - 0.5) * 0.35 + 1.0), vec3<f32>(0.27, 0.26, 0.17), anchor) * 0.78;
    } else if (kind == TWK_PEAT) {
        col = tw_anchor(srgb_to_linear(vec3<f32>(0.17, 0.13, 0.09)) * ((mcr - 0.5) * 0.3 + 1.0), vec3<f32>(0.17, 0.13, 0.09), anchor) * 0.7;
    } else if (kind == 12u) {
        // asphalt (runway tiles): worn grey, a little lighter than the road photo's mean
        col = srgb_to_linear(vec3<f32>(0.3, 0.3, 0.31)) * ((mcr - 0.5) * 0.15 + 1.0);
    } else {
        col = tw_anchor(srgb_to_linear(vec3<f32>(0.44, 0.37, 0.27)) * ((mcr - 0.5) * 0.25 + 1.0), vec3<f32>(0.44, 0.37, 0.27), anchor);
    }
    return ground_linear_to_srgb(max(col, vec3<f32>(0.0)));
}

// d/dx, d/dz of one detail channel (0 rock, 1 soil, 2 sand) on the top projection at `tile` m, by
// finite differences (no screen-space derivatives in a branch); 0 once a texel is under a pixel
fn tw_relief(det: u32, rel: vec2<f32>, cam: vec2<f32>, tile: f32, ch: i32, dwx: vec3<f32>, dwy: vec3<f32>) -> vec2<f32> {
    let px = max(length(dwx), length(dwy));
    let k = 1.0 - smoothstep(tile / 512.0, tile / 128.0, px);
    if (k <= 0.0) { return vec2<f32>(0.0); }
    let e = 1.0 / 512.0;
    let q = rel / tile + fract(cam / tile);
    let gx = dwx.xz / tile;
    let gy = dwy.xz / tile;
    let s0 = twd(det, q, gx, gy);
    let sx = twd(det, q + vec2<f32>(e, 0.0), gx, gy);
    let sz = twd(det, q + vec2<f32>(0.0, e), gx, gy);
    var h0 = s0.x;
    var hx = sx.x;
    var hz = sz.x;
    if (ch == 1) { h0 = s0.y; hx = sx.y; hz = sz.y; }
    if (ch == 2) { h0 = s0.z; hx = sx.z; hz = sz.z; }
    return vec2<f32>(hx - h0, hz - h0) / (e * tile) * k;
}


// value noise, 0..1; `period` > 0 wraps the lattice (cells)


fn tws_rot(p: vec2<f32>, a: f32) -> vec2<f32> {
    let c = cos(a);
    let s = sin(a);
    return vec2<f32>(c * p.x - s * p.y, s * p.x + c * p.y);
}

fn tws_sat(c: vec3<f32>, s: f32) -> vec3<f32> {
    let l = dot(c, vec3<f32>(0.2126, 0.7152, 0.0722));
    return max(mix(vec3<f32>(l), c, s), vec3<f32>(0.0));
}

struct TwSand {
    albedo: vec3<f32>, // sRGB, as the legacy ground before its decode
    slope: vec2<f32>,  // d(micro height)/dx, /dz
};

// one detail sample with explicit gradients (branch safe)
fn twd(det: u32, uv: vec2<f32>, gx: vec2<f32>, gy: vec2<f32>) -> vec4<f32> {
    return textureSampleGrad(ground[det], ground_samp, uv, gx, gy);
}

// Tidewater terrainTriplanar, on camera-relative coordinates: rel / tile plus the camera's own
// fractional tile (an absolute 10 km coordinate keeps only ~1/1000 of a tile in f32)
fn twr_tri(det: u32, rel: vec3<f32>, cam: vec3<f32>, w: vec3<f32>, tile: f32, dwx: vec3<f32>, dwy: vec3<f32>) -> vec4<f32> {
    let s = 1.0 / tile;
    let q = rel * s + fract(cam * s);
    let x = twd(det, q.zy, dwx.zy * s, dwy.zy * s);
    let y = twd(det, q.xz + 0.37, dwx.xz * s, dwy.xz * s);
    let z = twd(det, q.xy + 0.71, dwx.xy * s, dwy.xy * s);
    return x * w.x + y * w.y + z * w.z;
}

// Tidewater TerrainShading.js terrainRockSurface (seed 0.5, moss 1), with OFP's brightness: the
// palette is scaled so its mid tone meets the layer's own mean (pale granite stays pale).
// abs_p/rel: absolute and camera-relative position; n: ground normal; h: height over the sea;
// ofp_lum: the layer's mean linear luminance (0 = Tidewater's own)
fn tw_rock(det: u32, abs_p: vec3<f32>, rel: vec3<f32>, n: vec3<f32>, h: f32, dwx: vec3<f32>, dwy: vec3<f32>,
           ofp_lum: f32) -> TwSand {
    let cam = frame.cam_pos.xyz;
    let a2 = abs(n) * abs(n);
    let a4 = a2 * a2;
    let w = a4 / (a4.x + a4.y + a4.z);
    let big = twr_tri(det, rel, cam, w, 27.0, dwx, dwy);
    let mid = twr_tri(det, rel, cam, w, 6.1, dwx, dwy);
    let fine = twr_tri(det, rel, cam, w, 1.3, dwx, dwy);
    let macroA = twd(det, tws_rot(abs_p.xz, 0.7) / 173.0, vec2<f32>(0.0), vec2<f32>(0.0)).w;
    let macroB = twd(det, tws_rot(abs_p.xz, 2.1) / 47.0, vec2<f32>(0.0), vec2<f32>(0.0)).w;
    let mcr = macroA * 0.6 + macroB * 0.4;
    let px = max(length(dwx), length(dwy));
    let fineK = 1.0 - smoothstep(0.006, 0.02, px);
    let midK = 1.0 - smoothstep(0.03, 0.1, px);
    let hr = big.x * 0.45 + mid.x * 0.35 + ((fine.x - 0.5) * fineK + 0.5) * 0.2;
    // bedding on steep faces, faded out once a band is thinner than a few pixels
    let steep = 1.0 - smoothstep(0.55, 0.85, n.y);
    let bandY = abs_p.y + mid.w * 2.5 + mcr * 6.0;
    let fwY = abs(dwx.y) + abs(dwy.y);
    let strata = twd(det, vec2<f32>(bandY / 14.0, 0.5 * 0.37 + 0.13), vec2<f32>(fwY / 14.0, 0.0), vec2<f32>(0.0)).w;
    let strataAA = 1.0 - smoothstep(0.15, 0.6, fwY);
    let tone = hr * 0.9 + (mcr - 0.5) * 0.7 + (strata - 0.5) * 0.8 * steep * strataAA;
    let rockDark = srgb_to_linear(vec3<f32>(0.15, 0.145, 0.135));
    let rockMid = srgb_to_linear(vec3<f32>(0.3, 0.285, 0.265));
    let rockLight = srgb_to_linear(vec3<f32>(0.48, 0.455, 0.42));
    var col = mix(rockDark, rockMid, smoothstep(0.1, 0.5, tone));
    col = mix(col, rockLight, smoothstep(0.5, 0.85, tone));
    col = mix(col, srgb_to_linear(vec3<f32>(0.44, 0.37, 0.30)), smoothstep(0.62, 0.8, mid.w + mcr * 0.3) * 0.18);
    // joints between the big blocks, fainter between plates
    // (OP: deeper joints than Tidewater's 0.35 / 0.15 -- its rock is cliff, lit edge-on; OFP's lies on
    // gentle slopes under a high sun, where the cracks are what reads as stone)
    col = col * (smoothstep(0.05, 0.25, big.x) * 0.5 + 0.5) * (smoothstep(0.05, 0.25, mid.x) * 0.28 + 0.72);
    // rain streaks down steep faces
    let sdiv = vec3<f32>(3.1, 41.0, 3.1);
    let sq = rel / sdiv + fract(cam / sdiv);
    let sa = twd(det, vec2<f32>(sq.z, sq.y), vec2<f32>(dwx.z / 3.1, dwx.y / 41.0), vec2<f32>(dwy.z / 3.1, dwy.y / 41.0));
    let sb = twd(det, vec2<f32>(sq.x + 0.5, sq.y + 0.3), vec2<f32>(dwx.x / 3.1, dwx.y / 41.0), vec2<f32>(dwy.x / 3.1, dwy.y / 41.0));
    let n2 = n.xz * n.xz;
    let sw4 = n2 * n2;
    let stainS = (sa.w * sw4.x + sb.w * sw4.y) / (sw4.x + sw4.y + 1e-5);
    let stain = smoothstep(0.52, 0.72, stainS) * steep;
    col = col * (1.0 - stain * 0.4) * (smoothstep(0.35, 0.2, stainS) * steep * 0.12 + 1.0);
    // OFP's brightness for the stone itself, before lichen and moss (they keep their own colours)
    if (ofp_lum > 0.0) {
        let ref_lum = dot(rockMid, vec3<f32>(0.2126, 0.7152, 0.0722));
        col = col * clamp(ofp_lum / ref_lum, 0.6, 2.2);
    }
    // lichens on the dry upper faces
    let dry = smoothstep(2.6, 4.0, h);
    let lichen = smoothstep(0.6, 0.78, mid.y) * smoothstep(0.2, 0.7, n.y) * dry * smoothstep(0.45, 0.65, mcr);
    col = mix(col, srgb_to_linear(vec3<f32>(0.70, 0.70, 0.64)), lichen * 0.45);
    col = mix(col, srgb_to_linear(vec3<f32>(0.78, 0.50, 0.20)), smoothstep(0.8, 0.88, mid.y) * dry * smoothstep(0.5, 0.8, n.y) * 0.3);
    // moss / grass on ledges and tops
    let ledge = smoothstep(0.55, 0.7, strata) * steep * strataAA * smoothstep(0.4, 0.6, mid.w + (mcr - 0.5) * 0.4);
    // (OP) in patches: Tidewater's rock is cliff, where "up-facing" is a ledge; OFP lays its rock
    // layers on gentle ground too, and moss on every up-facing texel turned a whole rock field green
    let mossPatch = smoothstep(0.5, 0.72, mid.w + (mcr - 0.5) * 0.4 + (big.x - 0.5) * 0.3);
    let moss = max(smoothstep(0.62, 0.9, n.y + (big.x - 0.5) * 0.5 + (mcr - 0.5) * 0.3) * mossPatch, ledge * 0.8)
        * smoothstep(2.5, 5.0, h);
    col = mix(col, mix(srgb_to_linear(vec3<f32>(0.19, 0.29, 0.08)), srgb_to_linear(vec3<f32>(0.3, 0.34, 0.14)), mid.w), moss * 0.9);
    // shoreline zonation: black splash band, sun-bleached tops, barnacles and algae, wet foot
    let splash = smoothstep(0.5, 1.0, h) * smoothstep(2.8, 1.8, h + mid.w * 1.2) * smoothstep(0.35, 0.6, mcr + mid.w * 0.3);
    col = mix(col, srgb_to_linear(vec3<f32>(0.075, 0.075, 0.07)), splash * 0.55);
    col = mix(col, rockLight, smoothstep(0.35, 0.95, n.y) * smoothstep(1.5, 3.0, h) * 0.3);
    let inter = smoothstep(-0.7, -0.2, h) * smoothstep(0.7, 0.2, h);
    let barn = smoothstep(0.62, 0.72, fine.z) * inter * fineK;
    col = mix(col, srgb_to_linear(vec3<f32>(0.20, 0.27, 0.10)), inter * smoothstep(0.4, 0.6, mid.y) * 0.6);
    col = mix(col, srgb_to_linear(vec3<f32>(0.78, 0.76, 0.70)), barn * 0.8);
    let sub = smoothstep(-0.3, -1.2, h);
    col = mix(col, mix(srgb_to_linear(vec3<f32>(0.20, 0.27, 0.10)), srgb_to_linear(vec3<f32>(0.62, 0.44, 0.46)),
                       smoothstep(0.45, 0.7, mid.w)), sub * 0.55);
    let wet = smoothstep(1.0, 0.25, h + mid.w * 0.3);
    col = col * mix(1.0, 0.55, wet);

    // relief: Tidewater's hd = big*0.25 + mid*0.07 (+ grain), differentiated on the top projection
    // (finite differences of the detail field: no screen-space derivatives in this branch)
    let e = 1.0 / 512.0;
    let qb = rel.xz / 27.0 + fract(cam.xz / 27.0) + 0.37;
    let qm = rel.xz / 6.1 + fract(cam.xz / 6.1) + 0.37;
    let gb = dwx.xz / 27.0;
    let hb = dwy.xz / 27.0;
    let gm = dwx.xz / 6.1;
    let hm = dwy.xz / 6.1;
    let b0 = twd(det, qb, gb, hb).x;
    let bx = twd(det, qb + vec2<f32>(e, 0.0), gb, hb).x;
    let bz = twd(det, qb + vec2<f32>(0.0, e), gb, hb).x;
    let m0 = twd(det, qm, gm, hm).x;
    let mx = twd(det, qm + vec2<f32>(e, 0.0), gm, hm).x;
    let mz = twd(det, qm + vec2<f32>(0.0, e), gm, hm).x;
    // (x3 over Tidewater's hd: on gentle ground the plates' tilt is the relief that shows; owner, "i also
    // do not really see the new rock texture")
    let slope = (vec2<f32>(bx - b0, bz - b0) / (e * 27.0) * 0.25
               + vec2<f32>(mx - m0, mz - m0) / (e * 6.1) * 0.07 * (midK * 0.6 + 0.4)) * w.y * 3.0;

    var o: TwSand;
    o.albedo = ground_linear_to_srgb(max(col, vec3<f32>(0.0)));
    o.slope = slope;
    return o;
}

// The sand's ripple direction: FIXED in the world. Tidewater's frame.windDir is a constant of its
// scene; here the live wind turns with every gust, and ripples oriented by it rotated on the beach
// under a still camera (owner: "the sand normals are moving around, even when dlss is turned off").
// Sand ripples are the record of the prevailing wind, not of this second's gust.
const TWS_RIPPLE_DIR: vec2<f32> = vec2<f32>(0.8, 0.6);
const TWS_SWELL_DIR: vec2<f32> = vec2<f32>(0.6, -0.8);

// One ripple field: phase and its d/dxz along `dir`, camera-relative (the camera's own phase from
// the exact uniform, not from abs - rel: that difference is rounded per pixel at 10 km and made the
// pattern crawl). Returns (pow(s, e), d/dx, d/dz) with the rate band-limited by the footprint.
fn tws_ripple(rel: vec2<f32>, cam: vec2<f32>, dir: vec2<f32>, wavelength: f32, warp: f32, e: f32,
              fp: f32, lo: f32, hi: f32) -> vec4<f32> {
    let k = 6.2832 / wavelength;
    let ph = dot(rel, dir) * k + fract(dot(cam, dir) / wavelength) * 6.2832 + warp;
    let fade = 1.0 - smoothstep(lo, hi, fp * k);
    let s = sin(ph) * 0.5 + 0.5;
    let d = e * pow(max(s, 1e-4), e - 1.0) * 0.5 * cos(ph) * k;
    return vec4<f32>(pow(s, e), dir * d, fade);
}

// Tidewater Terrain.js beach sand. t: the detail samples (tw_inputs: dN 1.9 m, dM 6.7 m, dF 0.63 m and
// the macro); rel: camera-relative position; cam: the camera (frame.cam_pos.xz); h: height over the
// sea; fp: footprint (m per pixel); grade: |grad h| of the ground
fn tw_beach_sand(det: u32, t: TwIn, rel: vec3<f32>, cam: vec2<f32>, h: f32, fp: f32, grade: f32,
                 dwx: vec3<f32>, dwy: vec3<f32>) -> TwSand {
    let dMw = t.dM.w;
    let dMy = t.dM.y;
    let dMx = t.dM.x;
    let dNw = t.dN.w;
    let dNy = t.dN.y;
    let macroB = t.macroB;
    let mcr = t.mcr;
    // Tidewater's grain: the detail tile's sand channel (its mips filter it: no aliasing to fade)
    let grain = min(t.dN.z, 0.62);
    let grainF = min(t.dF.z, 0.62);
    let camDist = length(rel);

    // ---- beach sand: pale coral sand, drifts of warmer / coarser sand, grain
    let dryK = smoothstep(0.8, 3.0, h);
    var sand = mix(srgb_to_linear(vec3<f32>(0.83, 0.75, 0.6)), srgb_to_linear(vec3<f32>(0.9, 0.84, 0.72)),
                   smoothstep(0.3, 0.72, mcr + dryK * 0.2));
    sand = mix(sand, srgb_to_linear(vec3<f32>(0.84, 0.72, 0.55)), smoothstep(0.55, 0.8, dMw + (macroB - 0.5) * 0.6) * 0.45);
    sand = sand * ((dMw - 0.5) * 0.16 + 1.0) * ((dNw - 0.5) * 0.1 + 1.0);
    sand = sand * ((grain - 0.45) * 0.3 + 0.97) * ((grainF - 0.45) * 0.2 + 1.0);
    let trod = smoothstep(0.52, 0.7, dNy + (dMy - 0.5) * 0.6) * dryK;
    sand = sand * (1.0 - trod * 0.07);
    let hw = h + (dMw - 0.5) * 0.5;
    let wrackBand = smoothstep(1.15, 1.4, hw) * smoothstep(2.1, 1.7, hw);
    let landW = 1.0 - smoothstep(0.12, -0.6, h);
    let pebDensity = smoothstep(0.62, 0.85, macroB + dMw * 0.3) * 0.2 + wrackBand * smoothstep(0.3, 0.6, dMy);
    let pebW = smoothstep(0.66, 0.8, t.dN.z) * clamp(pebDensity, 0.0, 1.0) * landW * (1.0 - smoothstep(12.0, 35.0, camDist));
    let pebCol = mix(mix(srgb_to_linear(vec3<f32>(0.86, 0.82, 0.74)), srgb_to_linear(vec3<f32>(0.78, 0.64, 0.6)),
                         smoothstep(0.45, 0.75, dMx)),
                     srgb_to_linear(vec3<f32>(0.36, 0.33, 0.3)), smoothstep(0.74, 0.82, dMy));
    sand = mix(sand, pebCol, pebW * 0.75);
    let wrack = wrackBand * smoothstep(0.58, 0.72, dNy) * smoothstep(0.4, 0.6, macroB);
    sand = mix(sand, srgb_to_linear(vec3<f32>(0.24, 0.18, 0.11)), wrack * 0.8);

    // wind ripples on the dry sand, ~10.5 cm, bent by the detail noise
    let r1 = tws_ripple(rel.xz, cam, TWS_RIPPLE_DIR, 0.105, dMw * 24.0 + dNw * 7.0 + macroB * 30.0, 1.6, fp, 0.6, 2.2);
    let windK = r1.w * smoothstep(1.5, 2.2, h) * (1.0 - trod * 0.7) * smoothstep(0.2, 0.5, macroB + dMw * 0.3);
    sand = sand * ((r1.x - 0.5) * 0.12 * windK + 1.0);
    var slope = r1.yz * 0.005 * windK;

    // ---- seabed: lighter shallow sand, megaripple fields (~0.75 m) and wave ripples (~0.16 m)
    let underW = smoothstep(0.12, -0.6, h);
    let depth = -h;
    if (underW > 0.0) {
        var under = mix(srgb_to_linear(vec3<f32>(0.84, 0.78, 0.64)), srgb_to_linear(vec3<f32>(0.72, 0.7, 0.58)),
                        smoothstep(1.0, 9.0, depth));
        under = under * ((dMw - 0.5) * 0.14 + 1.0) * ((grain - 0.45) * 0.25 + 1.0);
        let r2 = tws_ripple(rel.xz, cam, TWS_SWELL_DIR, 0.75, dMw * 16.0 + macroB * 24.0, 1.4, fp, 0.5, 2.0);
        let r3 = tws_ripple(rel.xz, cam, TWS_SWELL_DIR, 0.16, dMw * 26.0 + dNw * 5.0, 1.5, fp, 0.6, 2.2);
        let fieldW = smoothstep(0.42, 0.62, macroB + (dMw - 0.5) * 0.35) * smoothstep(0.9, 2.0, depth);
        under = under * ((r2.x - 0.55) * 0.22 * fieldW * r2.w + 1.0);
        sand = mix(sand, under, underW);
        slope += (r3.yz * 0.012 * r3.w * smoothstep(-0.3, -0.9, h) + r2.yz * 0.035 * r2.w * fieldW) * underW;
    }

    // ---- damp sand below the berm, darker in mottled drying patches
    let dampMottle = smoothstep(0.3, 0.7, dMw + (dNy - 0.45) * 0.6 + (macroB - 0.5) * 0.4);
    // (the berm's height follows the slope, as the wet band's does: a steep OFP shore face is a few
    // metres of beach, not 1.7 m of height)
    let damp = smoothstep(clamp(grade * 5.0, 1.9, 3.0), 0.5, h + dMw * 0.3) * mix(0.3, 0.65, dampMottle) * landW;
    sand = mix(sand, tws_sat(sand * 0.58, 1.15) * vec3<f32>(0.97, 0.98, 1.0), damp);
    // swash marks: thin wavy lines of grit at the limits of earlier uprushes
    let sl = (h + dMw * 0.18 + dNw * 0.05) / 0.13;
    let slD = abs(fract(sl) - 0.5);
    let slW = fp * grade / 0.13 + 1e-4;
    let swashLine = smoothstep(slW * 1.5 + 0.04, 0.0, slD) * smoothstep(0.2, 0.4, h) * smoothstep(1.6, 1.2, h)
        * smoothstep(0.45, 0.65, dMy + (macroB - 0.5) * 0.4) * (1.0 - smoothstep(0.8, 2.0, slW * 10.0));
    sand = mix(sand * (1.0 - swashLine * 0.3), srgb_to_linear(vec3<f32>(0.9, 0.88, 0.84)),
               swashLine * smoothstep(0.6, 0.75, grainF) * 0.5);

    // grain relief: Tidewater's grain * 0.004 + grainF * 0.003 (+ pebbles), on the detail tiles
    slope += (tw_relief(det, rel.xz, cam, 1.9, 2, dwx, dwy) * 0.004 + tw_relief(det, rel.xz, cam, 0.63, 2, dwx, dwy) * 0.003)
             * (1.0 - underW * 0.5);

    var o: TwSand;
    o.albedo = ground_linear_to_srgb(max(sand, vec3<f32>(0.0)));
    o.slope = slope;
    return o;
}

fn terrain_uv(transform: TerrainUv, source_bit: u32, source_mask: u32,
              world_pos: vec3<f32>, tile_uv: vec2<f32>) -> vec2<f32> {
    let source = select(vec3<f32>(tile_uv, 0.0), world_pos, (source_mask & (1u << source_bit)) != 0u);
    return vec2<f32>(dot(source, transform.u.xyz) + transform.u.w,
                     dot(source, transform.v.xyz) + transform.v.w);
}

// OFP enhancement NOHQ uses X in alpha and Y in green, unlike the authored
// RGB whole-tile normal below. Reuse the slot, not its different decode/texgen.
fn sample_legacy_normal(material: TerrainMaterial, cell: vec2<f32>, tile_uv: vec2<f32>,
                        ddx: vec2<f32>, ddy: vec2<f32>, world_pos: vec3<f32>,
                        world_ddx: vec3<f32>, world_ddy: vec3<f32>, view_pos: vec3<f32>) -> vec3<f32> {
    if (material.surface_count != 0u || material.tile_normal == 0u || tile_normal_strength <= 0.0) {
        return vec3<f32>(0.0, 0.0, 1.0);
    }
    var texel: vec4<f32>;
    if ((material.legacy & CELL_CLAMPED) != 0u) {
        texel = textureSampleGrad(ground[material.tile_normal], ground_clamp_samp,
                                  tile_uv - cell, ddx, ddy);
    } else {
        texel = textureSampleGrad(ground[material.tile_normal], ground_samp, tile_uv, ddx, ddy);
    }
    let xy = vec2<f32>(texel.a, texel.g) * 2.0 - vec2<f32>(1.0);
    let z = sqrt(max(1.0 - dot(xy, xy), 1e-6));
    let original = normalize(vec3<f32>(xy * tile_normal_strength, z));
    if (material.enfusion != 0u || material.legacy_detail_normal == 0u || material.legacy_detail_scale <= 0.0) {
        return original;
    }
    let detail_weight = 1.0 - smoothstep(15.0, 35.0, length(view_pos));
    if (detail_weight > 0.0) {
        // Absolute world UVs avoid cell-edge or moving-camera phase discontinuities.
        // Mip gradients remove subpixel grains; the distant path pays no extra fetch.
        let scale = material.legacy_detail_scale;
        let detail = textureSampleGrad(ground[material.legacy_detail_normal], ground_samp,
            world_pos.xz * scale, world_ddx.xz * scale, world_ddy.xz * scale);
        let detail_xy = vec2<f32>(detail.a, detail.g) * 2.0 - vec2<f32>(1.0);
        let detail_z = sqrt(max(1.0 - dot(detail_xy, detail_xy), 1e-6));
        let slopes = xy / max(z, 0.01) + detail_weight * detail_xy / max(detail_z, 0.01);
        return normalize(vec3<f32>(slopes * tile_normal_strength, 1.0));
    }
    return original;
}

fn terrain_uv_gradient(transform: TerrainUv, source_bit: u32, source_mask: u32,
                       world_gradient: vec3<f32>, tile_gradient: vec2<f32>) -> vec2<f32> {
    let source = select(vec3<f32>(tile_gradient, 0.0), world_gradient, (source_mask & (1u << source_bit)) != 0u);
    return vec2<f32>(dot(source, transform.u.xyz), dot(source, transform.v.xyz));
}

// Both later families are authored as a satellite colour plus an LCA mask that
// SELECTS one of a stack of surfaces (Arma 2 / OA `TerrainX`: six slots; Arma 3
// `TerrainSNX`: five, plus a whole-tile normal map). The satellite retains its
// low-frequency tile variation; the mask controls the high-frequency surfaces.
// Legacy terrain descriptors have surface_count == 0 and take the original
// single-texture route exactly.
// Colour plus the tangent-space normal the authored surfaces carry. `normal_ts` is
// (0,0,1) -- flat -- for a legacy descriptor or when the material names no normal, so a
// caller can blend it unconditionally.
struct AuthoredCell {
    rgb: vec3<f32>,
    normal_ts: vec3<f32>,
    ambient_occlusion: f32,
    mud: f32,
};

// Tangent-space view direction for the terrain's world-aligned frame (T = +X, B = +Z,
// N = up). Terrain surface UVs are world-aligned by construction, so this needs no
// per-vertex tangent stream. `world_pos` is camera-relative, so the camera is at the
// origin and the view vector is simply -world_pos.
fn terrain_view_ts(world_pos: vec3<f32>) -> vec3<f32> {
    let v = normalize(-world_pos);
    // Floor the tangent-space Z HARD. The single-step offset below scales with xy/z,
    // and at a grazing view -- standing and looking out along the ground, which is
    // most of the time -- z goes to zero. A 1e-3 floor then multiplies the offset by
    // up to a thousand and samples the surface at essentially random coordinates, so
    // the near ground turns to mush and stops resolving detail as you walk toward it.
    // 0.3 caps the stretch at about 3x, which is the whole useful range of a one-step
    // offset anyway.
    //
    // This was latent until the detail fade started measuring camera distance
    // correctly (WLD-019): before that `parallax` was zero everywhere, so the
    // blowup never ran.
    return vec3<f32>(v.x, v.z, max(abs(v.y), 0.3));
}

// One authored surface: its colour, its tangent-space normal, and the parallax offset its
// own height asks for. `_nopx` packs all three -- Y in green, X in alpha, and the PX height
// in red, which `_nohq` leaves at zero (MAT-040). So the height costs no extra fetch beyond
// the normal, and the colour is then sampled at the displaced coordinate.
fn authored_surface(colour_tex: u32, normal_tex: u32, uv: vec2<f32>,
                    dwx: vec2<f32>, dwy: vec2<f32>, view_ts: vec3<f32>,
                    parallax: f32, out_normal: ptr<function, vec3<f32>>) -> vec3<f32> {
    var uv_shifted = uv;
    if (normal_tex != 0u) {
        let n_sample = textureSampleGrad(ground[normal_tex], ground_samp, uv, dwx, dwy);
        // Single-step parallax offset. A full occlusion march would multiply this
        // function's fetches by its step count on a surface that is already four-way
        // blended; one step recovers most of the depth cue at one fetch, and the fetch
        // was needed for the normal regardless.
        if (parallax > 0.0) {
            // Bounded as well as floored: a one-step offset is a depth CUE, so it may
            // never displace further than the depth it represents. Without this the
            // grazing case still smears even with the Z floor in place.
            let offset = (n_sample.r - 0.5) * parallax * view_ts.xy / view_ts.z;
            uv_shifted = uv + clamp(offset, vec2<f32>(-parallax), vec2<f32>(parallax));
        }
        let n_xy = vec2<f32>(n_sample.a, n_sample.g) * 2.0 - vec2<f32>(1.0);
        *out_normal = vec3<f32>(n_xy, sqrt(max(0.0, 1.0 - dot(n_xy, n_xy))));
    } else {
        *out_normal = vec3<f32>(0.0, 0.0, 1.0);
    }
    return textureSampleGrad(ground[colour_tex], ground_samp, uv_shifted, dwx, dwy).rgb;
}

// Reciprocal of an authored surface's own average colour, read from its own coarsest mip.
//
// A mip chain IS a box-average pyramid, so its smallest level is the texture's average --
// no CPU-side table, no per-material ABI field, and correct for ANY source albedo. That is
// the property the fixed x2 below was reaching for and only achieves on a source that
// happens to average 0.5.
//
// MEASURED CAVEAT: PAA chains bottom out at 4x4, not 1x1 (a 2048^2 `_co` carries 10 levels,
// 2048 -> 4), so one bilinear tap at the centre of the coarsest level is the mean of the
// four CENTRE texels of that 4x4 -- i.e. of the four quadrant averages -- not of all
// sixteen. On a tiling detail image those agree closely, and the residual is a constant per
// texture rather than a spatial artefact, because the tap coordinate is a constant.
//
// FLOORED AND CAPPED: a surface whose average is ~0 (a black or unbound source) must not
// become an unbounded multiplier. The cap binds below a mean of 1/16; the floor only stops
// the divide itself.
const SURFACE_GAIN_MAX: f32 = 16.0;
fn surface_gain(tex: u32) -> vec3<f32> {
    let level = f32(textureNumLevels(ground[tex]) - 1u);
    let mean = textureSampleLevel(ground[tex], ground_samp, vec2<f32>(0.5, 0.5), level).rgb;
    return min(vec3<f32>(1.0) / max(mean, vec3<f32>(1.0 / 255.0)), vec3<f32>(SURFACE_GAIN_MAX));
}

// --- Whole-tile normal (TerrainSNX Stage14, `n_<col>_<row>_no.paa`) ---------------
//
// CHANNEL CONVENTION, MEASURED on Stratis's own images, not assumed. `n_003_000_no.paa`
// is DXT1 with alpha min = max = 255 over the whole 1024x1024, so it CANNOT be the
// DXT5nm/`_nohq` packing the per-surface normals use (X in alpha, Y in green) -- that
// packing needs a live alpha channel and this one has none. Decoding `2*rgb-1` instead
// gives a unit vector: mean length 1.0002, sigma 0.0115 over 1M texels. So it is a plain
// tangent-space RGB = XYZ map with +Z out of the surface, and `authored_surface`'s
// alpha/green swizzle must NOT be copied here.
//
// WHAT IS IN IT is also measured, and it is not what the name suggests. It is a HIGH-PASS
// of the terrain: box-averaged to 16 m its tangent XY collapses to a mean slope of 0.009
// (0.5 deg) while the shipped 4 m heightfield's own slope over the same tiles averages
// 0.34, and its signed correlation with the heightfield gradient is ~0.02. At 1-4 m it
// carries real structure (|n_xy| mean 0.057-0.115, i.e. 3-7 deg, peaking near 0.6 on
// cliffs) whose AMPLITUDE tracks terrain steepness (magnitude correlation 0.40 against
// the heightfield gradient at the tile the filename names, and below 0.23 at every other
// tile and orientation -- which is also how the tile-to-world mapping was confirmed).
//
// So this is the band BETWEEN the heightfield and the per-surface `_nopx` maps: relief
// finer than the 4 m mesh can express and coarser than a detail texture. The macro shape
// is already gone from it, so it cannot double-count what `sample_normal` computes, and
// its 1-4 m features stay above one screen pixel out to kilometres -- long past where the
// per-surface normal band (150 -> 300 m) has faded to nothing.
//
// The TANGENT AXES come from the material's own satellite TexGen rather than a hard-coded
// guess: Stage14 declares `texGen 3`, the SAME TexGen as Stage0, on every Stratis material
// -- so the map is authored in the satellite's frame and needs no new transform. Reading
// that basis (aside/up/dir, transposed at load as LandSave does) gives u = 0.000946*X - 2.89
// and v = -0.000946*Z + 7.77, i.e. +U is world +X and +V is world -Z. Deriving the frame
// keeps this correct on a world whose satellite TexGen is signed differently instead of
// silently shearing its relief.
fn tile_normal_axis(row: vec4<f32>, world_source: bool, fallback: vec2<f32>) -> vec2<f32> {
    // A worldPos-sourced row multiplies (X, Y, Z), so its ground direction is (x, z).
    // A tex-sourced row multiplies (tile_u, tile_v, 0), and the tile UV is itself world
    // (X, Z) over the land grid, so its ground direction is (x, y).
    let axis = select(vec2<f32>(row.x, row.y), vec2<f32>(row.x, row.z), world_source);
    let len = length(axis);
    return select(fallback, axis / len, len > 1e-12);
}

fn sample_tile_normal(material: TerrainMaterial, uv: vec2<f32>,
                      dwx: vec2<f32>, dwy: vec2<f32>) -> vec3<f32> {
    // Arma 2 spends Stage14's slot on its sixth surface and Arma 1 has no such stage, so
    // `tile_normal` is 0 on most of the corpus. Returning a flat tangent normal here (not
    // a decoded black texel) is what makes the whole path a clean no-op on those worlds:
    // the whiteout blend below reproduces its other input exactly.
    if (tile_normal_strength <= 0.0 || material.tile_normal == 0u) {
        return vec3<f32>(0.0, 0.0, 1.0);
    }
    let texel = textureSampleGrad(ground[material.tile_normal], ground_samp, uv, dwx, dwy).rgb;
    let n = texel * 2.0 - vec3<f32>(1.0);
    let world_source = (material.uv_source_mask & 1u) != 0u;
    let u_axis = tile_normal_axis(material.satellite_uv.u, world_source, vec2<f32>(1.0, 0.0));
    let v_axis = tile_normal_axis(material.satellite_uv.v, world_source, vec2<f32>(0.0, 1.0));
    // Into the terrain's world-aligned tangent frame (T = +X, B = +Z), the same frame the
    // per-surface normals already use, so both layers compose without a tangent stream.
    let ground_xy = (n.x * u_axis + n.y * v_axis) * tile_normal_strength;
    return normalize(vec3<f32>(ground_xy, max(n.z, 1e-3)));
}

// Whiteout blend: add the tangent XY, multiply the Z. Chosen over replace-or-lerp for two
// reasons. It is EXACT at both identities -- a flat (0,0,1) on either side reproduces the
// other bit for bit, which is what lets the unauthored path and the far side of the
// per-surface normal fade cost nothing and change nothing -- and it keeps both layers'
// slopes instead of averaging them away, which a mix() toward one of them does precisely
// where both have something to say (a 4 deg tile ridge under a 30 deg surface grain).
fn blend_normal_ts(base: vec3<f32>, detail: vec3<f32>) -> vec3<f32> {
    return normalize(vec3<f32>(base.x + detail.x, base.y + detail.y, base.z * detail.z));
}

// Decode the LCA selector into one weight per surface slot.
//
// The mask is NOT a weight field. Measured over every shipped mask of both
// generations (67M texels on Stratis, 57M on Takistan): R, G and B hold only 0
// or 255 and are strictly one-hot -- 0.0000% of texels have two channels high --
// while alpha holds only 255, 128 or 0. It is an indexed surface SELECTOR, and
// the fractional coverage the ground needs comes from filtering it, not from the
// stored values.
//
// The index is BI's own "encoding tricks employed ... increased from four to
// six" (bohemia.net/en/blog/show-me-the-light):
//
//   alpha 255 -> the RGB one-hot picks slots 0..3 (none = slot 0, the base)
//   alpha 128 -> slot 4
//   alpha   0 -> slot 5
//
// Four surfaces in RGB plus two more addressed through alpha is exactly six.
// The correlation is exact across 284 tiles: alpha level 128 occurs only on
// tiles that bind a fifth surface (137/137 Takistan, 30/30 Stratis) and level 0
// only on tiles that bind a sixth (47/47) -- no counterexamples. Arma 3's
// TerrainSNX has five slots and correspondingly never authors level 0.
//
// Reading alpha as a fifth WEIGHT, which is what this did before, gave slot 4
// full coverage over the 90% of texels sitting at alpha 255 and left the base
// nothing. That is the washed-out ground with banding along the mask's hard
// edges, and on Arma 2 it was worse still: OA's masks are DXT1 with no alpha at
// all, so the decoder's constant 255 covered every tile completely.
//
// The three alpha levels are interpolated as a partition of unity, so a filtered
// tap between two authored levels crossfades instead of decoding as a level that
// was never painted. Every returned weight is non-negative and they sum to 1.
fn decode_mask(mask: vec4<f32>) -> array<f32, 6> {
    let a = mask.a;
    let group = clamp((a - 0.5) * 2.0, 0.0, 1.0);       // alpha 1.0 -> RGB slots
    let level_four = 1.0 - abs(a - 0.5) * 2.0;          // alpha 0.5 -> slot 4
    let level_five = clamp(1.0 - a * 2.0, 0.0, 1.0);    // alpha 0.0 -> slot 5
    // One-hot by construction, so the sum is the painted coverage and the
    // remainder is the base's. Clamped because a filtered tap across a seam can
    // overshoot by a rounding step.
    let painted = min(mask.r + mask.g + mask.b, 1.0);
    return array<f32, 6>(group * (1.0 - painted), group * mask.r, group * mask.g,
                         group * mask.b, level_four, level_five);
}

// Admission is a property of the SOURCE mask, not the subset of color textures
// currently bound. An unknown/unbound selected slot still occupies its source
// share, so dropping 80% rock cannot turn the remaining 20% mud into 100% mud.
fn source_mud_fraction(weights: array<f32, 6>, flags: u32) -> f32 {
    var selected = 0.0;
    var mud = 0.0;
    for (var i = 0u; i < TERRAIN_SURFACE_SLOTS; i = i + 1u) {
        selected += weights[i];
        if ((flags & (1u << (8u + i))) != 0u) {
            mud += weights[i];
        }
    }
    return clamp(mud / max(selected, 1e-6), 0.0, 1.0);
}

// `world_pos` is ABSOLUTE (the TexGens are authored in world space); `view_pos` is
// the same point camera-relative, and is the only thing distance and the view
// vector may be taken from. Passing the absolute position for both -- which is
// what this did -- makes `length()` the distance from the world origin, so on
// every real world the detail fade sat at zero from the first metre and the
// authored stack was never drawn at all. The only visible difference the flag
// made was satellite-instead-of-legacy, which is why turning it up measured as
// almost nothing.
fn sample_authored_cell(entry: u32, cell: vec2<f32>, tile_uv: vec2<f32>,
                        ddx: vec2<f32>, ddy: vec2<f32>, world_pos: vec3<f32>,
                        view_pos: vec3<f32>,
                        world_dwx: vec3<f32>, world_dwy: vec3<f32>) -> AuthoredCell {
    var material = terrain_materials[entry & CELL_LAYER_MASK];
#ifdef OFP_GROUND_ARH
    ofp_last_arh = vec2<f32>(1.0, 0.0);
#endif
    let legacy_mud = max(f32((material.puddle_flags & 2u) >> 1u),
        cultivated_soil_fraction(material.puddle_flags,
            fract((world_pos.xz - tp.world_origin) / tp.land_grid)));
    // The layer is a material-table lookup, but clamping belongs to the cell.
    material.legacy |= entry & CELL_CLAMPED;
    let authored_weight = clamp(a3_surface_blend, 0.0, 1.0);
    // --- RFG-065: the NATIVE Enfusion surface ----------------------------------------
    //
    // A Reforger `.emat` is not the Arma stack and must not be routed through it: it has
    // no LCA mask and no satellite tile, so `surface_count` is 0 and everything above
    // would early-out. What it DOES carry is the two things the legacy branch gets
    // wrong by a wide margin.
    //
    // 1. TILING. The legacy route maps one image onto each land cell, and a native
    //    Everon land cell is 12.5 m (12,800 m / a 1024-cell land grid). The corpus
    //    authors `ScaleUV` 2..8 m -- median 4, on 36 of the 51 shipped surfaces -- so
    //    the ground is drawn 12.5/ScaleUV times too coarse: 6.25x at ScaleUV 2, 3.1x at
    //    the median. It also parks the texture's period exactly on the land grid, so a
    //    cell IS a texture and the tiling reads as a lattice. The UV here is
    //    world-space, so it is continuous across cell borders and needs no jitter; the
    //    four-cell blend above still crossfades between SURFACES.
    //
    // 2. MIDDLE DISTANCE. Enfusion crossfades the detail map out over
    //    [DetailMaxDistance - DetailBlendDistance, DetailMaxDistance] and replaces it
    //    with `BCRMiddleMap` at `MiddleScaleUV` (20..150 m). At the authored 4 m tiling
    //    that fade is not optional decoration: it is what stops a 4 m period from
    //    becoming a lattice in the middle distance.
    //
    // NHO uses raw RG normal XY and A ambient occlusion. Height remains unused.
    // `SatMapBlend` is zero on 19 of the 37 that declare it
    // and needs Everon's 2,500 `_supertexture.edds` paged in, which is a build, not a
    // binding.
    if (material.enfusion != 0u && tp.enfusion_ground > 0.0) {
#ifdef TERRAIN_DEBUG_NATIVE_RED
        return AuthoredCell(vec3<f32>(0.5, 0.0, 0.0), vec3<f32>(0.0, 0.0, 1.0), 1.0, 0.0);
#endif
        let wxz = vec2<f32>(world_pos.x, world_pos.z);
        let duv = vec2<f32>(world_dwx.x, world_dwx.z);
        let dvv = vec2<f32>(world_dwy.x, world_dwy.z);
        var d_uv = wxz * material.detail_scale;
        // RFG-110: `ParallaxScale` (satellite_uv.v.w; 37 of 51 surfaces author one, Grass_03
        // 0.04) over the NHO's height channel -- Bohemia's texture table: NHO = normal X, normal
        // -Y, HEIGHT, AO; "Height: used for parallax ... of decal or terrain surface". The same
        // single-step offset as the legacy `_nopx` path, in detail-UV units, fading out with
        // distance where a texel is smaller than the offset anyway.
        let parallax_scale = select(0.0, material.satellite_uv.v.w, material.tile_normal != 0u);
        if (parallax_scale > 0.0 && tp.enfusion_ground > 0.0) {
            let near = 1.0 - smoothstep(10.0, 45.0, length(view_pos));
            if (near > 0.0) {
                let h = textureSampleGrad(ground[material.tile_normal], ground_samp, d_uv,
                                          duv * material.detail_scale, dvv * material.detail_scale).b;
                let to_eye = normalize(-view_pos);
                let offset = (h - 0.5) * parallax_scale * near * to_eye.xz / max(to_eye.y, 0.25);
                d_uv = d_uv + clamp(offset, vec2<f32>(-parallax_scale), vec2<f32>(parallax_scale));
            }
        }
        var rgb = textureSampleGrad(ground[material.legacy], ground_samp, d_uv,
                                    duv * material.detail_scale, dvv * material.detail_scale).rgb;
#ifdef TERRAIN_DEBUG_DETAIL
        return AuthoredCell(rgb, vec3<f32>(0.0, 0.0, 1.0), 1.0, 0.0);
#endif
        var normal_ts = vec3<f32>(0.0, 0.0, 1.0);
        var authored_ao = 1.0;
        let detail_end = max(material.detail_max, 1.0);
        let detail_far = smoothstep(max(detail_end - max(material.detail_fade, 1.0), 0.0),
                                    detail_end, length(view_pos));
        if (material.tile_normal != 0u && detail_far < 1.0) {
            let packed = textureSampleGrad(ground[material.tile_normal], ground_samp, d_uv,
                                          duv * material.detail_scale, dvv * material.detail_scale);
            let xy = packed.rg * 2.0 - vec2<f32>(1.0);
            // fs_main's terrain frame points T toward -X, B toward +Z.
            // Native UVs grow toward +X/+Z, unlike the legacy tile convention.
            let decoded = normalize(vec3<f32>(-xy.x, xy.y, sqrt(max(1.0 - dot(xy, xy), 1e-4))));
            normal_ts = normalize(mix(normal_ts, decoded, (1.0 - detail_far) * clamp(tp.enfusion_ground, 0.0, 1.0)));
#ifndef DISABLE_NATIVE_GROUND_AO
            // NHO alpha is linear ambient visibility, not coverage or normal X.
            // Reuse the normal tap and its detail band; no extra texture read.
            authored_ao = mix(1.0, clamp(packed.a, 0.0, 1.0),
                              (1.0 - detail_far) * clamp(tp.enfusion_ground, 0.0, 1.0));
#endif
        }
        if (material.middle != 0u && material.middle_blend > 0.0) {
            let m_uv = wxz * material.middle_scale;
            var mid = textureSampleGrad(ground[material.middle], ground_samp, m_uv,
                                        duv * material.middle_scale, dvv * material.middle_scale).rgb;
            // `MiddleColor` is a multiplier in LINEAR on the middle texel -- the rule
            // RFG-071 measured for `Color_N` against Enfusion's own bakes, and the one
            // the pairs in this corpus confirm: Dirt_01_Middle_BCR is a 216/216/216
            // brightness tile; times Dirt_01's MiddleColor (0.175, 0.137, 0.095) in
            // linear it lands on 97/86/73, beside Dirt_01_BCR's own measured mean of
            // 88/80/69, and Dirt_03's (190/185/181 x 0.262/0.23/0.192) on 103/94/85
            // against its detail's 102/96/89. Multiplied in gamma the same tile would
            // be 38/30/21, and left untinted it is the light grey the forest floor was
            // fading to past DetailMaxDistance. Applied here and not baked into the
            // tile because the tile is SHARED: one image, nine tints on Everon.
            // Skipped at 1,1,1 so the untinted materials pay no pow().
            if (any(material.middle_color < vec3<f32>(0.999))) {
                mid = ground_linear_to_srgb(srgb_to_linear(mid) * max(material.middle_color, vec3<f32>(0.0)));
            }
            // `detail_fade` is the WIDTH of the band, not its start: every surface in the
            // corpus has DetailBlendDistance <= DetailMaxDistance, and reading it as a
            // start would put Asphalt_01 (500/450) and Grass_03 (50/50) on opposite
            // sides of the same rule.
            let far = smoothstep(max(material.detail_max - material.detail_fade, 0.0),
                                 max(material.detail_max, 1.0), length(view_pos));
            rgb = mix(rgb, mid, far * clamp(material.middle_blend, 0.0, 1.0));
        }
        // RFG-PBR: the world's supertexture (TerrainWgpuEnfusionSurface BuildEnfusionSatmap),
        // flagged by legacy_satellite_generated == 2; satellite_uv.u = (1/extent, SatMapBlend).
        // Read as a LERP weight, the only reading a blend scalar in 0..1 admits: the material
        // hands that share of its colour to the satellite past its own DetailMaxDistance (the
        // band the middle map uses), and every material hands all of it over between 0.8 and
        // 2.5 km, where a 4 m detail tile can only alias. Satellite alpha 0 -- under the road
        // ribbons -- leaves the material's own colour.
        if (material.legacy_satellite_generated == 2u && material.satellite != 0u) {
            let dist = length(view_pos);
#ifdef SATMAP_NEAR_EXPERIMENT
            let near_band = 1.0;
#else
            let near_band = smoothstep(max(material.detail_max - material.detail_fade, 0.0),
                                       max(material.detail_max, 1.0), dist);
#endif
            let w_sat = max(clamp(material.satellite_uv.u.y, 0.0, 1.0) * near_band,
                            smoothstep(800.0, 2500.0, dist));
            if (w_sat > 0.0) {
                let s_scale = material.satellite_uv.u.x;
                let sat = textureSampleGrad(ground[material.satellite], ground_clamp_samp,
                                            (wxz - tp.world_origin) * s_scale, duv * s_scale, dvv * s_scale);
                rgb = mix(rgb, sat.rgb, w_sat * clamp(sat.a, 0.0, 1.0));
#ifdef TERRAIN_DEBUG_SATELLITE
                return AuthoredCell(vec3<f32>(sat.rgb), vec3<f32>(0.0, 0.0, 1.0), 1.0, 0.0);
#endif
            }
        }
#ifdef TERRAIN_DEBUG_SATELLITE
        return AuthoredCell(vec3<f32>(1.0, 0.0, 1.0), vec3<f32>(0.0, 0.0, 1.0), 1.0, 0.0);
#endif
        // Blended, not switched, so the dev panel's A/B is a crossfade and 0 is
        // BIT-EXACT the legacy sample below. Full on costs ONE fetch (two with a
        // middle map): the legacy tap is only taken while the slider is between.
        if (tp.enfusion_ground >= 0.999) {
            return AuthoredCell(rgb, normal_ts, authored_ao, legacy_mud);
        }
        let legacy_rgb = sample_cell(material.legacy, cell, tile_uv, ddx, ddy);
        return AuthoredCell(mix(legacy_rgb, rgb, clamp(tp.enfusion_ground, 0.0, 1.0)),
                            normal_ts, authored_ao, legacy_mud);
    }
    // The normal renderer must remain byte-for-byte on the established cell
    // path while the authored composition is evaluated and compared.
    // This also avoids applying an unavailable texgen to legacy descriptors.
    if (material.surface_count == 0u || authored_weight == 0.0) {
#ifdef GROUND_POM_ALL
        // GROUND-POM-ALL: an OFP layer that no photographed set covers (concrete, runways, village
        // ground, snow, painted pads) marches its own relief: a height field derived from the layer's
        // luminance at load (TerrainWgpu.cpp, surface_normals[4]: A = height, R/G = its slope per texel),
        // flat where a photographed set covers the layer. Same march as the sets (gp_pom_hx), one plain
        // cell, in the layer's own UV (one period per land cell); the OFP colour itself is kept.
        let rel_tex = material.surface_normals[4];
        let rel_par = material.surface_uvs[4].u; // depth (m), fade distance (m), normal strength, step cap
        let rel_dist = length(view_pos);
        if (rel_tex != 0u && rel_par.x > 0.0 && rel_dist < 1.3 * rel_par.y) {
            let rel_k = 1.0 - smoothstep(0.8 * rel_par.y, 1.3 * rel_par.y, rel_dist);
            let clamped = (material.legacy & CELL_CLAMPED) != 0u;
            let st0 = select(tile_uv, tile_uv - cell, clamped);
            let per_m = 1.0 / tp.land_grid;
            var hx1: GpHex3;
            hx1.uv0 = st0;
            hx1.uv1 = st0;
            hx1.uv2 = st0;
            hx1.a = vec3<f32>(0.0);
            hx1.w = vec3<f32>(1.0, 0.0, 0.0);
            let pr = gp_pom_hx(rel_tex, hx1, per_m, rel_par.x * rel_k, view_pos, vec3<f32>(0.0, 1.0, 0.0), ddx, ddy,
                               mix(0.5, 1.0, rel_k), rel_par.w, world_pos.xz, 0.0, -frame.sun_dir_world.xyz);
            let luv = tile_uv + pr.xy * per_m;
            ofp_rel_sh = max(ofp_rel_sh, pr.z * rel_k);
            // the relief's own normal at the visible point: R/G = 0.5 + the height's change per texel
            let rs = textureSampleGrad(ground[rel_tex], ground_samp, st0 + pr.xy * per_m, ddx, ddy);
            let texels_per_m = f32(textureDimensions(ground[rel_tex]).x) * per_m;
            let slope = (rs.rg - vec2<f32>(0.5)) * (rel_par.x * texels_per_m * rel_par.z * rel_k);
            let n0 = sample_legacy_normal(material, cell, luv, ddx, ddy, world_pos, world_dwx, world_dwy, view_pos);
            // terrain frame: T = -X, B = +Z, so a height slope (dh/dx, dh/dz) is (dh/dx, -dh/dz) in it
            let n1 = normalize(vec3<f32>(n0.xy / max(n0.z, 0.05) + vec2<f32>(slope.x, -slope.y), 1.0));
#ifdef OFP_GROUND_ARH
            let rel_ao = ofp_arh_sample(material, cell, luv, ddx, ddy, view_pos);
#else
            let rel_ao = 1.0;
#endif
#ifdef OFP_GROUND_ARH
            return AuthoredCell(sample_cell(material.legacy, cell, luv, ddx, ddy) * ofp_last_cav, n1, rel_ao, legacy_mud);
#else
            return AuthoredCell(sample_cell(material.legacy, cell, luv, ddx, ddy), n1, rel_ao, legacy_mud);
#endif
        }
#endif
        if (material.legacy_satellite_generated == 1u && material.satellite != 0u) {
            let far = smoothstep(800.0, 2400.0, length(view_pos));
#ifdef OFP_GROUND_ARH
            let sat_ao = select(ofp_arh_sample(material, cell, tile_uv, ddx, ddy, view_pos), 1.0, far >= 0.999);
#else
            let sat_ao = 1.0;
#endif
#ifdef OFP_GROUND_ARH
            let sat_cav = ofp_last_cav;
#else
            let sat_cav = 1.0;
#endif
            if (far <= 0.0) {
                return AuthoredCell(sample_cell(material.legacy,cell,tile_uv,ddx,ddy) * sat_cav,
                                    sample_legacy_normal(material,cell,tile_uv,ddx,ddy,world_pos,world_dwx,world_dwy,view_pos), sat_ao, legacy_mud);
            }
            let inv_span = 1.0 / (tp.land_grid * f32(tp.land_range));
            let uv = (world_pos.xz - tp.world_origin) * inv_span;
            let satellite = textureSampleGrad(ground[material.satellite], ground_clamp_samp,
                uv, world_dwx.xz * inv_span, world_dwy.xz * inv_span).rgb;
            if (far >= 0.999) {
                return AuthoredCell(satellite, vec3<f32>(0.0,0.0,1.0), 1.0, legacy_mud);
            }
            let near = sample_cell(material.legacy,cell,tile_uv,ddx,ddy) * sat_cav;
            let normal = sample_legacy_normal(material,cell,tile_uv,ddx,ddy,world_pos,world_dwx,world_dwy,view_pos);
            return AuthoredCell(mix(near,satellite,far),
                                normalize(mix(normal,vec3<f32>(0.0,0.0,1.0),far)), mix(sat_ao, 1.0, far), legacy_mud);
        }
#ifdef OFP_GROUND_ARH
        let cell_ao = ofp_arh_sample(material, cell, tile_uv, ddx, ddy, view_pos);
        let cell_cav = ofp_last_cav;
#else
        let cell_ao = 1.0;
        let cell_cav = 1.0;
#endif
        return AuthoredCell(sample_cell(material.legacy, cell, tile_uv, ddx, ddy) * cell_cav,
                            sample_legacy_normal(material,cell,tile_uv,ddx,ddy,world_pos,world_dwx,world_dwy,view_pos), cell_ao, legacy_mud);
    }
    // RVMAT `worldPos` is the engine's own world vector, Y up -- the same axes
    // the renderer already carries. The swizzle that used to sit here was
    // compensating for the transposed TexGen read (see LandSave's uvForStage);
    // with the basis transposed at load, the source needs no permutation, and
    // permuting it now would put the height back into the planar UV.
    let material_pos = world_pos;
    let material_dwx = world_dwx;
    let material_dwy = world_dwy;
    let satellite_uv = terrain_uv(material.satellite_uv, 0u, material.uv_source_mask, material_pos, tile_uv);
    let mask_uv = terrain_uv(material.mask_uv, 1u, material.uv_source_mask, material_pos, tile_uv);
    let satellite_dwx = terrain_uv_gradient(material.satellite_uv, 0u, material.uv_source_mask, material_dwx, ddx);
    let satellite_dwy = terrain_uv_gradient(material.satellite_uv, 0u, material.uv_source_mask, material_dwy, ddy);
    let mask_dwx = terrain_uv_gradient(material.mask_uv, 1u, material.uv_source_mask, material_dwx, ddx);
    let mask_dwy = terrain_uv_gradient(material.mask_uv, 1u, material.uv_source_mask, material_dwy, ddy);
    let satellite = textureSampleGrad(ground[material.satellite], ground_samp,
                                      satellite_uv, satellite_dwx, satellite_dwy).rgb;
    // The whole-tile normal rides the SATELLITE's UV and gradients -- Stage14 names the
    // same TexGen as Stage0 -- so it is fetched here, beside the satellite and BEFORE the
    // detail-band early-out below. That placement is the point of the feature: past
    // `detail_fade_end` the ground is a bare satellite photo lit by the 4 m mesh normal
    // alone, and this is the only surface relief left out there. It costs one fetch on a
    // fragment that was already paying for one, and its own mip chain fades it out at the
    // range where 1 m features stop resolving, so it needs no distance band of its own.
    let tile_normal = sample_tile_normal(material, satellite_uv, satellite_dwx, satellite_dwy);
    // Work out the detail's strength BEFORE fetching any of it. Past the fade the gain is
    // 1 and every surface sample is multiplied away, so computing the stack there is pure
    // waste -- and in any landscape view most of the screen is past it. Bailing here is
    // exact, not an approximation: the returned colour is the satellite either way.
    //
    // WHERE THAT LINE BELONGS IS A MEASURED QUESTION, and 120 m was far too close.
    // The satellite is one texel per ~1.03 m on Stratis (its TexGen puts 992 usable
    // texels of a 1024 image across a 1024 m tile) and per ~2 m on the OA worlds, so
    // past the fade the ground is a photo being MAGNIFIED, not minified: at a ~6.4e-4
    // rad/pixel view one satellite texel covers ~13 screen pixels at 120 m and does not
    // reach one pixel until ~1.6 km. Everything between those two distances was ground
    // drawn below screen resolution with the authored surfaces -- 2.4 mm/texel images
    // whose own trilinear mip tracks the pixel footprint exactly -- switched off.
    let view_dist = length(view_pos);
    let detail_fade = 1.0 - smoothstep(detail_fade_start, detail_fade_end, view_dist);
    let blend = authored_weight * detail_fade;
    if (blend <= 0.001) {
        return AuthoredCell(satellite, tile_normal, 1.0, 0.0);
    }
    let mask = textureSampleGrad(ground[material.mask], ground_samp, mask_uv, mask_dwx, mask_dwy).rgba;
    // `var`, not `let`: the loop below indexes it with a non-constant slot.
    var weights = decode_mask(mask);
    let view_ts = terrain_view_ts(view_pos);
    // The per-surface NORMAL is on its own, SHORTER band than the colour, and that is the
    // whole reason extending the colour band is affordable. A surface's normal costs one
    // texture fetch per selected slot and buys micro-shading whose features go sub-pixel
    // long before the albedo does; the colour costs the same fetch and buys structure that
    // stays above screen resolution to kilometres. So the far band keeps the colour and
    // drops the normal, which holds the FAR fetch count at satellite + mask + colour
    // instead of growing it with the distance the band now covers.
    //
    // `normal_tex = 0` is the existing "this surface names no normal" path in
    // authored_surface, so switching it off here needs no second code path: it skips the
    // fetch, skips the parallax offset, and returns a flat tangent-space normal.
    let normal_fade = 1.0 - smoothstep(detail_normal_start, detail_normal_end, view_dist);
    let normal_blend = authored_weight * normal_fade;
    let want_normal = normal_blend > 0.001;
    // Parallax fades out with the NORMAL it is read from (`_nopx` red), and is off entirely
    // beyond it: displacing a surface whose normal is no longer fetched has nothing to read.
    var parallax = select(0.0, terrain_parallax * (1.0 - smoothstep(10.0, 45.0, view_dist)),
                          want_normal);
    // A3-GROUND-POM: the surfaces' own `_nopx` height, marched (see a3_pom_march); every slot is then read at
    // the visible point it finds, and the single-step offset is off where it runs
    var surf_pos = material_pos;
    var surf_tile = tile_uv;
#ifdef A3_GROUND_POM
    // ARMA-GROUND-POM: an Arma 1 / Arma 2 / DayZ stack (TerrainWgpuArmaRelief) has its own depth and switch; every
    // generation's relief hangs BELOW the polygon, its top at the true height (a3_pom_march)
    let arma_gen = (material.uv_source_mask & TERRAIN_UV_ARMA_POM) != 0u;
    let pom_depth = select(a3_pom_depth, arma_pom_depth, arma_gen);
    // PERF-A3-POM-FAR (Altis): the far-only pipeline draws nodes wholly past TW_NEAR_END (200 m) and the march
    // ends at 1.3 x a3_pom_metres (<= 78 m) for every generation, so there it can never run -- compiled out of that
    // pipeline (a3_pom_far_keep = 1, WGR_A3_POM_FAR_STRIP=0, keeps it in as before).
    // OFP-PERF-REGRESS: a3_pom_live = 0 (terrain/mod.rs build_terrain_pipes: no material carries an authored
    // stack, so the slot loop below could find no slot) folds the whole march out of the pipeline.
    if (a3_pom_live != 0u && (tw_far_only == 0u || a3_pom_far_keep != 0u) && want_normal && pom_depth > 0.0 &&
        view_dist < 1.3 * a3_pom_metres) {
        // the two heaviest selected slots that carry a `_nopx`
        var ia = 99u;
        var ib = 99u;
        var wa = 0.0;
        var wb = 0.0;
        var wt = 0.0;
        for (var i = 0u; i < min(material.surface_count, TERRAIN_SURFACE_SLOTS); i = i + 1u) {
            let wi = weights[i];
            if (material.surfaces[i] == 0u || wi <= 0.0) { continue; }
            wt += wi;
            if (material.surface_normals[i] == 0u) { continue; }
            if (wi > wa) { ib = ia; wb = wa; ia = i; wa = wi; } else if (wi > wb) { ib = i; wb = wi; }
        }
        // a second slot under 10 % of the first hardly shows: one tap per step (most of the ground)
        if (wb < 0.1 * wa) { ib = 99u; wb = 0.0; }
        // only where the slots that carry a height are most of what is drawn here
        if (ia != 99u && wa + wb > 0.5 * wt) {
            let k_fade = 1.0 - smoothstep(0.8 * a3_pom_metres, 1.3 * a3_pom_metres, view_dist);
            let sa = a3_pom_slot(material, ia, wa / (wa + wb), material_pos, tile_uv, material_dwx, material_dwy, ddx, ddy);
            var sb = sa;
            sb.w = 0.0;
            if (ib != 99u) {
                sb = a3_pom_slot(material, ib, wb / (wa + wb), material_pos, tile_uv, material_dwx, material_dwy, ddx, ddy);
            }
            let pr = a3_pom_march(sa, sb, pom_depth * k_fade * normal_fade, view_pos, mix(0.5, 1.0, k_fade));
            surf_pos = material_pos + vec3<f32>(pr.x, 0.0, pr.y);
            surf_tile = tile_uv + pr.xy / tp.land_grid;
            a3_pom_sh = max(a3_pom_sh, pr.z * k_fade * blend);
            parallax = 0.0;
        }
    }
#endif
    // A slot the source left empty carries no surface, so its share is not spent:
    // the total is renormalised over the slots that resolved. Handing it to the
    // base instead would paint the base wherever a hole was selected, which is
    // the unbound-layer trap in its other direction.
    var surface = vec3<f32>(0.0);
    var normal_ts = vec3<f32>(0.0);
    var bound_weight = 0.0;
    for (var i = 0u; i < min(material.surface_count, TERRAIN_SURFACE_SLOTS); i = i + 1u) {
        let colour_tex = material.surfaces[i];
        if (colour_tex == 0u || weights[i] <= 0.0) {
            continue;
        }
        let slot_uv = terrain_uv(material.surface_uvs[i], 2u + i, material.uv_source_mask, surf_pos, surf_tile);
        let slot_dwx = terrain_uv_gradient(material.surface_uvs[i], 2u + i, material.uv_source_mask, material_dwx, ddx);
        let slot_dwy = terrain_uv_gradient(material.surface_uvs[i], 2u + i, material.uv_source_mask, material_dwy, ddy);
        var slot_normal_ts = vec3<f32>(0.0, 0.0, 1.0);
        let slot_normal_tex = select(0u, material.surface_normals[i], want_normal);
        // The gain a slot enters with, applied PER SLOT and inside the weighted sum rather
        // than once to the blended result: each surface has its own average, so one shared
        // divisor would leave a brightness step wherever the mask crosses from a dark
        // surface to a light one -- exactly the boundary the LCA exists to draw.
        //
        // Blended, not switched, and 2.0 is the identity: `surface_normalise = 0` is
        // BIT-EXACT legacy, since scaling every addend of a sum by a power of two scales
        // the sum by it exactly. The fetch is inside the branch so the off path also costs
        // exactly what it costs today.
        var slot_gain = vec3<f32>(2.0);
        if (surface_normalise > 0.0) {
            slot_gain = mix(vec3<f32>(2.0), surface_gain(colour_tex), surface_normalise);
        }
        surface += authored_surface(colour_tex, slot_normal_tex, slot_uv,
                                    slot_dwx, slot_dwy, view_ts, parallax,
                                    &slot_normal_ts) * slot_gain * weights[i];
        normal_ts += slot_normal_ts * weights[i];
        bound_weight += weights[i];
    }
    if (bound_weight <= 0.0) {
        // Every slot the mask selected here is a hole. The satellite is still the
        // right answer for the colour, so fall through with no detail at all
        // rather than dividing by zero. The tile normal is a property of the TILE, not of
        // the slots the mask selected, so it still applies here.
        return AuthoredCell(sample_cell(material.legacy, cell, tile_uv, ddx, ddy),
                            tile_normal, 1.0, 0.0);
    }
    // `surface` already carries each slot's gain (the x2, or 1/its own average), applied
    // per slot inside the sum above. From here it IS the multiplier the satellite takes.
    surface = surface / bound_weight;
    normal_ts = normal_ts / bound_weight;
    // The satellite is the colour authority at EVERY range, and the surface stack
    // MODULATES it -- it does not replace it.
    //
    // Replacing it is what made close range worse than the legacy path even with
    // the mask decoded correctly (owner-reported, and visible as flat pale ground
    // that has lost the satellite's local colour): a surface's `_co` is a
    // high-frequency detail image with an essentially uniform average, so
    // substituting it for the satellite throws away every metre-scale colour cue
    // the terrain has and keeps only the grain.
    //
    // Real Virtuality composites the other way round, and three independent things
    // in the corpus say so. Arma 1 carries an explicit per-surface `_mco` MACRO
    // colour beside every `_nohq`/`_co` (measured: 9,598 of 9,598 stage groups are
    // exactly that triple) -- a low-frequency colour for the detail to multiply.
    // Arma 2 and 3 drop `_mco` and gain the satellite, which is the same role at
    // world scale. And this renderer already carries the convention for OFP's own
    // detail layer a few lines below: `rgb *= 2.0 * detail.a`.
    //
    // So the surface enters as a gain around mid-grey, and the distance fade now fades that
    // gain to 1.0 rather than fading the colour back to the satellite. Zero remains the
    // exact legacy fallback. The override is no longer capped at 0.35: that cap was a guard
    // rail around a mask read as weights.
    //
    // WHAT "AROUND MID-GREY" MUST MEAN, and what the x2 assumed it meant. x2 is neutral
    // only where the source averages 0.5. That is TRUE of OFP's own detail layer --
    // `data\detail_dx.paa` alpha means 0.5085, so `rgb *= 2.0 * detail.a` a few lines below
    // is neutral by construction and must not be touched -- and FALSE of the authored
    // surface stack, which measures 0.105 (`en_grass1_ca`) to 0.144 (`en_soil_ca`) on DayZ.
    // At those averages x2 is a 3.5x DARKENING, not a neutral gain, and it is measurable
    // from outside the terrain entirely: grass drawn over the ground it replaces reads
    // 3.46x brighter than that ground on Enoch and 1.38x on Stratis against 1.09x on stock
    // OFP, where the stack is inert. Grass colour is world-independent, so a mismatch that
    // moves with the world cannot be the grass.
    //
    // `surface_normalise` replaces the assumed 0.5 with each surface's measured own average
    // (see `surface_gain`). It defaults to 0 -- the shipped x2 -- because turning it on
    // changes the look of every authored world.
    //
    // Stage 0 is not a repeating close-detail texture: both families provide a
    // separate TexGen for their continuous, low-frequency satellite colour.
    // Sampling it through the old cell frame is what made a genuine layered
    // A3 material look like a tiled single texture.
    let gain = mix(vec3<f32>(1.0), surface, blend);
    // The normal follows its OWN (shorter) fade, so a surface whose normal is no longer
    // fetched contributes exactly a flat tangent-space normal and the caller's guard falls
    // back to the geometric one. At normal_blend = 0 this is (0,0,1) exactly, which is what
    // makes dropping the fetch above a no-op rather than a discontinuity.
    // The tile normal joins AFTER that fade, not inside it: the two layers live on
    // different bands and must not share a distance ramp.
    return AuthoredCell(satellite * gain,
                        blend_normal_ts(normalize(mix(vec3<f32>(0.0, 0.0, 1.0), normal_ts, normal_blend)),
                                        tile_normal), 1.0, source_mud_fraction(weights, material.puddle_flags));
}

#ifdef A3_GROUND_POM
// --- A3-GROUND-POM (WGR_A3_GROUND_POM, 2026-11-21) ------------------------------------------------------------------
//
// Owner: the Arma 2 / Arma 3 ground layers get the parallax occlusion the OFP ground has (GROUND-POM-ALL), from
// their OWN height. Every TerrainSNX / TerrainX surface names a `_nopx` beside its `_co` (Stratis 10 of 10, Altis
// 19 of 19), and Arma 3 Tools' TexConvert.cfg says what it holds: `channelSwizzleR = "A"; //height field`,
// `channelSwizzleA = "1-R"; //normal X`. Measured on Stratis (census 2026-11-21): the slope of the red channel
// correlates with the stored normal at |r| 0.55..0.95 on 8 of the 10 layers, with the sign of a height whose
// 1 is the TOP -- the convention gp_pom_hx marches. Two are flat as authored (beach red std 0.020, concrete 0.011,
// |r| 0.06): they march to the polygon and show no offset, which is right for them.
//
// The march is GROUND-POM-ALL's (steep-parallax steps 8..cap by view angle, halved toward the fade, four binary
// refinements, the graze fade, the short-axis mip, four self-shadow taps toward the sun), with three differences
// the authored stack needs:
//   * heights are a BLEND of the (at most two) heaviest slots the LCA mask selects here, at the weights the colour
//     uses, so the marched relief is the one the colour lookup draws (the hex cells' rule);
//   * each slot has its own TexGen, so a world displacement reaches its texture through that slot's own 2x2
//     Jacobian (worldPos sources: the transform's x/z columns; tile sources: the same over the land grid);
//   * the visible point is returned in WORLD metres, and every slot's colour and `_nopx` normal is then read at it
//     (the single-step offset it replaces is switched off where the march runs).
// Depth a3_pom_depth (m, WGR_A3_GROUND_POM_DEPTH), full to 0.8x and gone at 1.3x a3_pom_metres
// (WGR_A3_GROUND_POM_METRES, default 20 m: full depth to 16 m). Compiled out with WGR_A3_GROUND_POM=0.
override a3_pom_depth: f32 = 0.25;
// ARMA-GROUND-POM (WGR_ARMA_GROUND_POM, 2026-11-21): the same march on the Arma 1 / Arma 2 / DayZ stacks, flagged
// per material (TERRAIN_UV_ARMA_POM, set by TerrainWgpu.cpp from the rvmat family). Their `_nopx` red is height as
// Arma 3's (census: A2 |r| 0.19..0.94, DayZ 0.23..0.92); DayZ's one inverted red and Arma 1's heightless `_nohq`
// are replaced at load by an image whose red is (TerrainWgpuArmaRelief). Depth WGR_ARMA_GROUND_POM_DEPTH; the
// fade and step cap are Arma 3's. 0 = off for these worlds only.
override arma_pom_depth: f32 = 0.25;
const TERRAIN_UV_ARMA_POM: u32 = 0x80000000u;
override a3_pom_metres: f32 = 20.0;
override a3_pom_steps: f32 = 16.0;
override a3_pom_live: u32 = 1u; // OFP-PERF-REGRESS: 0 = no authored stack in the world, the march folded away
override a3_pom_far_keep: u32 = 0u; // PERF-A3-POM-FAR lever (1 = the march compiled into the far pipeline too)
var<private> a3_pom_sh: f32 = 0.0; // the relief's self-shadow, joins the sun shadow in fs_main

struct A3PomSlot {
    tex: u32,
    w: f32,
    uv: vec2<f32>,
    jx: vec2<f32>, // texture units per world metre along +x
    jz: vec2<f32>, // and along +z
    lod: f32,
};

fn a3_pom_slot(m: TerrainMaterial, i: u32, w: f32, material_pos: vec3<f32>, tile_uv: vec2<f32>,
               material_dwx: vec3<f32>, material_dwy: vec3<f32>, ddx: vec2<f32>, ddy: vec2<f32>) -> A3PomSlot {
    var s: A3PomSlot;
    s.tex = m.surface_normals[i];
    s.w = w;
    let t = m.surface_uvs[i];
    s.uv = terrain_uv(t, 2u + i, m.uv_source_mask, material_pos, tile_uv);
    let world_src = (m.uv_source_mask & (1u << (2u + i))) != 0u;
    let sx = select(vec3<f32>(1.0 / tp.land_grid, 0.0, 0.0), vec3<f32>(1.0, 0.0, 0.0), world_src);
    let sz = select(vec3<f32>(0.0, 1.0 / tp.land_grid, 0.0), vec3<f32>(0.0, 0.0, 1.0), world_src);
    s.jx = vec2<f32>(dot(sx, t.u.xyz), dot(sx, t.v.xyz));
    s.jz = vec2<f32>(dot(sz, t.u.xyz), dot(sz, t.v.xyz));
    let gx = terrain_uv_gradient(t, 2u + i, m.uv_source_mask, material_dwx, ddx);
    let gy = terrain_uv_gradient(t, 2u + i, m.uv_source_mask, material_dwy, ddy);
    let dims = vec2<f32>(textureDimensions(ground[s.tex]));
    // the short footprint axis, as gp_pom_hx (the long one averages the relief flat past a few metres)
    let fs = min(length(gx * dims), length(gy * dims));
    s.lod = max(log2(max(fs, 1e-6)) + 0.5, 0.0);
    return s;
}

// the blended height (1 = top of the relief) at world displacement dw from the pixel
fn a3_pom_h(a: A3PomSlot, b: A3PomSlot, dw: vec2<f32>) -> f32 {
    var h = a.w * textureSampleLevel(ground[a.tex], ground_samp, a.uv + a.jx * dw.x + a.jz * dw.y, a.lod).r;
    if (b.w > 0.0) {
        h += b.w * textureSampleLevel(ground[b.tex], ground_samp, b.uv + b.jx * dw.x + b.jz * dw.y, b.lod).r;
    }
    return h;
}

// returns (world xz offset of the visible point, its self-shadow 0..1); rel = the camera-relative position.
// The relief's TOP is the polygon (the true ground height) and its crevices go down to depth S below it: the ray
// enters the relief where it crosses the polygon (displacement 0 at d = 0). Until 2026-11-21 Arma 3's straddled
// the polygon (d - 0.5 S), drawing the tops 0.125 m above the ground the objects stand on -- read as objects
// floating on Stratis (owner). Every generation now uses the surface-top convention.
fn a3_pom_march(a: A3PomSlot, b: A3PomSlot, S_in: f32, rel: vec3<f32>, fade_steps: f32) -> vec3<f32> {
    let D = normalize(rel);
    // the march is against the horizontal plane (GROUND-POM-ALL's OFP layers do the same)
    let k_raw = -D.y;
    let k = max(k_raw, 0.22);
#ifdef GROUND_PBR_POM_GRAZE
    let S_g = max(S_in * smoothstep(0.03, 0.26, k_raw), min(S_in, 0.03) * smoothstep(0.02, 0.07, k_raw));
#else
    let S_g = S_in;
#endif
    // with the top at the polygon every displacement is one-sided (up to S * |dirw|, twice the straddling march's
    // reach), and toward grazing that reach drew vertical curtains on Stratis: the depth halves there, so the
    // sideways reach stays the straddling one's while a steep view keeps the full depth
    let S = S_g * mix(0.5, 1.0, smoothstep(0.26, 0.5, k_raw));
    if (S <= 1e-4) { return vec3<f32>(0.0); }
    let dirw = D.xz / k; // world metres sideways per metre of depth
    let max_steps = clamp(a3_pom_steps, 6.0, 48.0);
    let n = clamp(floor(mix(max_steps, 8.0, clamp(k, 0.0, 1.0)) * fade_steps), 6.0, max_steps);
    let step_d = S / n;
    var d_prev = 0.0;
    var d = 0.0;
    var hit = S;
    var found = false;
    for (var i = 0u; i < 50u; i++) {
        let hd = (1.0 - a3_pom_h(a, b, d * dirw)) * S;
        if (d >= hd) { found = true; break; }
        d_prev = d;
        d += step_d;
        if (f32(i) >= n) { break; }
    }
    if (found) {
        var lo = d_prev;
        var hi = d;
        for (var j = 0u; j < 4u; j++) {
            let mid = 0.5 * (lo + hi);
            let hd = (1.0 - a3_pom_h(a, b, mid * dirw)) * S;
            if (mid >= hd) { hi = mid; } else { lo = mid; }
        }
        hit = 0.5 * (lo + hi);
    }
    let off = hit * dirw;
    var sh = 0.0;
    let L = -frame.sun_dir_world.xyz;
    if (L.y > 0.02 && hit > 0.002 * S) {
        let ldir = L.xz / max(L.y, 0.12);
        for (var j = 1u; j <= 4u; j++) {
            let rise = hit * (f32(j) - 0.5) * 0.25;
            let hd = (1.0 - a3_pom_h(a, b, off + rise * ldir)) * S;
            sh = max(sh, (hit - rise - hd) / S * 6.0 * (1.0 - 0.15 * f32(j)));
        }
    }
    return vec3<f32>(off, clamp(sh, 0.0, 1.0));
}
#endif

#ifdef LAWN
// --- LAWN (lawn/mod.rs, lawn/lawn.wgsl; after SmartImposter, MIT) ---------------------------------------------------
// The atlas of the baked blade tile, its numbers, and the grass's geography (where grass grows: bit 31, with the
// grass's own exclusions), lent by the grass every frame (grass/mod.rs lawn_inputs).
@group(4) @binding(0) var<uniform> lawn_p: LawnParams;
// LAWN-FOLD (terrain/mod.rs lawn_live_from_env): 0 while the layer is switched off (WGR_LAWN unset, so lawn_p.b.w is
// 0 and the march below never runs), the march folded out of the colour pipelines; 1 rebuilds them with it live.
override lawn_live: u32 = 1u;
@group(4) @binding(1) var lawn_hc: texture_2d<f32>;
@group(4) @binding(2) var lawn_alb: texture_2d<f32>;
@group(4) @binding(3) var lawn_nrm: texture_2d<f32>;
@group(4) @binding(4) var lawn_samp: sampler;
@group(4) @binding(5) var lawn_geo: texture_2d<u32>;

// grass.wgsl GEO_EXCLUDE_HARD / _SOFT: water, road, track, buildings; the forest flags
const LAWN_GEO_HARD: u32 = 0x00000c63u;
const LAWN_GEO_SOFT: u32 = 0x00000018u;

fn lawn_cell_blocked(geo: u32) -> bool {
    return (geo & LAWN_GEO_HARD) != 0u || (lawn_p.grass.x < 0.5 && (geo & LAWN_GEO_SOFT) != 0u);
}

fn lawn_geo_at(cell: vec2<i32>) -> u32 {
    let dims = vec2<i32>(textureDimensions(lawn_geo));
    return textureLoad(lawn_geo, clamp(cell, vec2<i32>(0), dims - vec2<i32>(1)), 0).x;
}

fn lawn_cell_weight(cell: vec2<i32>) -> f32 {
    let geo = lawn_geo_at(cell);
    return select(0.0, 1.0, (geo & 0x80000000u) != 0u && !lawn_cell_blocked(geo));
}

// grass.wgsl grass_edge_presence: how much of a full meadow this point carries, from the four
// geography cells around it, with the same warped margin (so the layer ends where the blades do).
fn lawn_presence(world_xz: vec2<f32>) -> f32 {
    let own = lawn_geo_at(vec2<i32>(floor((world_xz - tp.world_origin) / tp.land_grid)));
    if (lawn_cell_blocked(own)) { return 0.0; }
    let g = (world_xz - tp.world_origin) / tp.land_grid - vec2<f32>(0.5);
    let c0 = vec2<i32>(floor(g));
    let f = g - floor(g);
    let w00 = lawn_cell_weight(c0);
    let w10 = lawn_cell_weight(c0 + vec2<i32>(1, 0));
    let w01 = lawn_cell_weight(c0 + vec2<i32>(0, 1));
    let w11 = lawn_cell_weight(c0 + vec2<i32>(1, 1));
    let sum = w00 + w10 + w01 + w11;
    if (sum >= 3.999) { return 1.0; }
    if (sum <= 0.001) { return 0.0; }
    let b = mix(mix(w00, w10, f.x), mix(w01, w11, f.x), f.y);
    let cell_m = max(tp.land_grid, 1.0);
    let nz = lawn_clump_noise(world_xz, 1.7 / cell_m, 0x5e3a91c7u) * 0.6 +
             lawn_clump_noise(world_xz, 6.0 / cell_m, 0x2b7d40e5u) * 0.4;
    return smoothstep(0.30, 0.95, b + (nz - 0.5) * 0.45);
}

// The layer at a terrain pixel (lawn.wgsl lawn_shade_core): where the grass grows (the geography,
// its edge fade and exclusions, the density field, the sea), within the reach the grass hands over.
fn lawn_shade(world_xz: vec2<f32>, rel: vec3<f32>, up_in: vec3<f32>, footprint: f32, ground: vec3<f32>,
              frag: vec2<f32>, exclude: f32) -> LawnShade {
    let up = select(up_in, -up_in, up_in.y < 0.0);
    var cover = lawn_ring_cover(lawn_p, length(rel.xz), up.y) * (1.0 - exclude);
    if (cover <= 0.03 || rel.y + frame.cam_pos.y <= tp.sea_level + 0.35) { return lawn_shade_none(up, ground); }
    // (cs_place_mid keeps a clump with probability presence^2 x coverage x the density field)
    let presence = lawn_presence(world_xz);
    cover = cover * presence * presence * lawn_p.grass.y * lawn_density_field(world_xz, lawn_p);
    return lawn_shade_core(lawn_hc, lawn_alb, lawn_nrm, lawn_samp, lawn_p, world_xz, rel, up, footprint, ground, frag,
                           cover, -frame.sun_dir_world.xyz, frame.relief.z);
}
#endif

struct VsOut {
    @builtin(position) clip: vec4<f32>,
    @location(0) world_xz: vec2<f32>,  // absolute world-xz
    @location(1) fog: f32,             // 1 = keep colour, 0 = full fog
    @location(2) world_pos: vec3<f32>, // camera-relative
    @location(3) ts_grad: vec2<f32>,   // TERRAIN-SMOOTH fillet gradient (0 when off)
};

// Skirt drop, as a multiple of the patch's vertex spacing. Tunable via
// WGR_TERRAIN_SKIRT_K (0 = skirts flush with the surface, i.e. effectively off).
// --- GROUND-FAR-CONTRAST (WGR_GROUND_FAR_CONTRAST, 2026-11-18; default off) ------------------------------------------
// Owner, Everon (freefly 6509.54 7122.54 155.61, 12 m over a ploughed `pol` field, looking 50 degrees down): the
// ground "is far too flat from the distance, this needs to be much more contrasty". What draws there, 13..40 m out:
// the photographed set (ground_pbr) handing its 2 m hex taps over to the 5 m far taps (18..45 m) and then to its mean
// colour (GROUND-PBR-FAR, past ~0.6x nearMetres), pulled per channel to the OFP layer's one colour (chroma 1.0). The
// only variation left at that range is the photo's own (mip-averaged toward its mean) and the 47 / 173 m macro fields at
// +-8 % -- and the field / dirt / forest kinds have no grade of their own (gp_meadow_grade is the grass kind's), so a
// whole field is one even tone from ~15 m on. Real ground at that range is mottled: damp darker soil and pale dry
// crust, clumps and thin turf, from metres to the size of the field, and from the air a patchwork.
// This lays that mottle on top, multiplicative about 1, from ~8 m out (nothing under the feet):
//   * five scales: 6 m smooth mottle, soft-Voronoi patches at 17 m, 45 m and 140 m (each patch its own brightness and
//     hue, a few clearly dark or pale), and a 410 m swell; each scale fades in with distance as it grows out of the
//     near view and fades out once it is a few pixels wide (no shimmer toward the horizon);
//   * the patch lattice is domain-warped (+-20 m and +-4.5 m), so no edge is straight, and every value is a hash of the
//     world cell (no texture, nothing repeats);
//   * hue axis per kind: grass / moor lush blue-green <-> straw; field / dirt / forest / peat damp dark loam <-> pale
//     dry crust; weighted per Tidewater kind (asphalt and the forest floor none, sand and rock little; bare soil
//     carries 1.6x) and only on the Tidewater share of
//     the layer, so roads and villages keep their own image;
//   * in ground_pbr the photo's own luminance about its mean is steepened past the feet (8..25 m in, out by 90 m) on
//     the kinds without a grade of their own, and the chroma pull is taken against the mean of the sets actually
//     blended (the pale blue-grey variant blotches, as GROUND-ALLMAPS fixed on Nogova).
// gfc_strength: WGR_GROUND_FAR_CONTRAST's value (1 = the tuned strength, 0..2). Compiled out unless set.
#ifdef GROUND_FAR_CONTRAST
override gfc_strength: f32 = 1.0;

// a cheap two-channel hash for the value noise (one multiply round: smooth noise hides its weaker mixing)
fn gfc_hash2(c: vec2<i32>, salt: u32) -> vec2<f32> {
    var h = (bitcast<u32>(c.x) * 0x8da6b343u) ^ (bitcast<u32>(c.y) * 0xd8163841u) ^ (salt * 0xcb1ab31fu);
    h = (h ^ (h >> 16u)) * 0x7feb352du;
    h = h ^ (h >> 15u);
    return vec2<f32>(f32(h & 0xffffu), f32(h >> 16u)) / 65535.0;
}

// smooth value noise in 0..1 (two channels)
fn gfc_vnoise(p: vec2<f32>, salt: u32) -> vec2<f32> {
    let b = floor(p);
    let f = p - b;
    let w = f * f * (3.0 - 2.0 * f);
    let i = vec2<i32>(b);
    let a = gfc_hash2(i, salt);
    let bb = gfc_hash2(i + vec2<i32>(1, 0), salt);
    let c = gfc_hash2(i + vec2<i32>(0, 1), salt);
    let d = gfc_hash2(i + vec2<i32>(1, 1), salt);
    return mix(mix(a, bb, w.x), mix(c, d, w.x), w.y);
}

// soft Voronoi: each patch's three values, cross-faded over a narrow band at the patch borders. The 2x2 cells nearest
// p (their points jitter +-0.425 about the centres, so the nearest point is almost always among them; the soft
// weights hide the rare miss), one hash per cell re-mixed for the value: a quarter of a 3x3 search with two hashes.
fn gfc_patches(p: vec2<f32>, salt: u32) -> vec3<f32> {
    let bi = vec2<i32>(floor(p - vec2<f32>(0.5)));
    var acc = vec3<f32>(0.0);
    var ws = 0.0;
    for (var j = 0; j <= 1; j++) {
        for (var i = 0; i <= 1; i++) {
            let c = bi + vec2<i32>(i, j);
            var h = (bitcast<u32>(c.x) * 0x8da6b343u) ^ (bitcast<u32>(c.y) * 0xd8163841u) ^ (salt * 0xcb1ab31fu);
            h = (h ^ (h >> 15u)) * 0x2c1b3c6du;
            h = (h ^ (h >> 12u)) * 0x297a2d39u;
            h = h ^ (h >> 15u);
            let g = (h ^ (h >> 16u)) * 0x7feb352du;
            let pt = vec2<f32>(f32(h & 1023u), f32((h >> 10u) & 1023u)) / 1023.0;
            let v = vec3<f32>(f32(g & 2047u), f32((g >> 11u) & 2047u), f32((g >> 22u) & 1023u))
                / vec3<f32>(2047.0, 2047.0, 1023.0);
            let d = p - (vec2<f32>(c) + vec2<f32>(0.5) + (pt - vec2<f32>(0.5)) * 0.85);
            let w = exp2(-dot(d, d) * 20.0);
            acc += v * w;
            ws += w;
        }
    }
    return acc / max(ws, 1e-6);
}

fn gfc_kind_weight(k: u32) -> f32 {
    if (k == TWK_GRASS || k == TWK_FIELD) { return 1.0; }
    if (k == TWK_MOOR) { return 0.85; }
    // the forest floor: none. From the air it lies under the canopy (shaded for nothing: half of a wooded view's
    // cost), and in the stand its photographed set (litter, moss) is its own mottle
    if (k == TWK_FOREST) { return 0.0; }
    if (k == TWK_DIRT || k == TWK_PEAT) { return 0.8; }
    if (k == TWK_GRAVEL) { return 0.45; }
    if (k == TWK_ROCK) { return 0.35; }
    if (k == TWK_SAND) { return 0.2; }
    if (k == 12u) { return 0.0; }
    return 0.5;
}

// the soil hue axis (damp loam <-> dry crust) rather than the sward's (lush <-> straw)
fn gfc_kind_soil(k: u32) -> f32 {
    return select(0.0, 1.0, k == TWK_FIELD || k == TWK_DIRT || k == TWK_FOREST || k == TWK_PEAT || k == TWK_GRAVEL);
}

// one scale's fade: in as it grows out of the near view (d0..d1 m), out once a patch of `size` m is a few pixels
fn gfc_band(dist: f32, fp: f32, d0: f32, d1: f32, size: f32) -> f32 {
    return smoothstep(d0, d1, dist) * (1.0 - smoothstep(size / 14.0, size / 5.0, fp));
}

// rgb: the ground albedo (sRGB-encoded, before lighting); w: how much of this pixel takes it (kind and share);
// soil: its share on the soil hue axis; fp: the pixel's footprint on the ground in metres
fn ground_far_contrast(rgb: vec3<f32>, abs_xz: vec2<f32>, dist: f32, fp: f32, w: f32, soil: f32) -> vec3<f32> {
    let k = w * clamp(gfc_strength, 0.0, 2.0);
    if (k <= 0.001 || dist < 6.0) { return rgb; }
    let b0 = gfc_band(dist, fp, 6.0, 16.0, 6.0);
    let b1 = gfc_band(dist, fp, 8.0, 24.0, 17.0);
    let b2 = gfc_band(dist, fp, 10.0, 32.0, 45.0);
    let b3 = gfc_band(dist, fp, 20.0, 70.0, 140.0);
    let b4 = smoothstep(20.0, 70.0, dist);
    let wp = abs_xz + (gfc_vnoise(abs_xz / 61.0, 3u) - vec2<f32>(0.5)) * 40.0;
    // the fine warp bends only the small scales' edges (so it is not read once they are gone, and the large
    // patches never move with it)
    var wf = wp;
    if (b0 + b1 > 0.0) { wf += (gfc_vnoise(abs_xz / 13.0, 5u) - vec2<f32>(0.5)) * 9.0; }
    var m0 = 0.5;
    var P1 = vec3<f32>(0.5);
    var P2 = vec3<f32>(0.5);
    var P3 = vec3<f32>(0.5);
    if (b0 > 0.0) { m0 = gfc_vnoise(wf / 6.0 + vec2<f32>(7.1, 2.3), 41u).x * 0.6 + gfc_vnoise(wf / 2.7, 43u).x * 0.4; }
    if (b1 > 0.0) { P1 = gfc_patches(wf / 17.0 + vec2<f32>(3.3, 8.1), 19u); }
    if (b2 > 0.0) { P2 = gfc_patches(wp / 45.0 + vec2<f32>(17.3, 5.9), 23u); }
    if (b3 > 0.0) { P3 = gfc_patches(wp / 140.0, 11u); }
    let swell = gfc_vnoise(abs_xz / 410.0 + vec2<f32>(3.7, 1.3), 31u).x;
    // brightness, in stops
    var ev = (m0 - 0.5) * 0.9 * b0 + (P1.x - 0.5) * 0.8 * b1 + (P2.x - 0.5) * 0.9 * b2
           + (P3.x - 0.5) * 0.6 * b3 + (swell - 0.5) * 0.5 * b4;
    // a few patches clearly darker (damp, shaded, dense) or paler (dry, thin)
    ev -= smoothstep(0.78, 0.95, P2.z) * 0.5 * b2 + smoothstep(0.82, 0.96, P1.z) * 0.35 * b1;
    ev += smoothstep(0.85, 0.98, P3.z) * 0.3 * b3 + smoothstep(0.86, 0.98, P1.y) * 0.3 * b1;
    // hue 0..1 along the kind's axis; the paler ground leans dry
    let hue = clamp(0.5 + (P1.y - 0.5) * 0.7 * b1 + (P2.y - 0.5) * 1.1 * b2 + (P3.y - 0.5) * 0.9 * b3
                    + ev * 0.35, 0.0, 1.0);
    let sward = mix(vec3<f32>(0.88, 1.05, 0.84), vec3<f32>(1.12, 1.03, 0.78), hue);
    let soil_t = mix(vec3<f32>(0.76, 0.80, 0.90), vec3<f32>(1.18, 1.12, 0.93), hue); // wider damp-loam <-> dry-crust spread
    let tint = mix(sward, soil_t, clamp(soil, 0.0, 1.0));
    // bare soil carries more of it than the sward (a ploughed field is damp-dark and dry-pale in broad swathes; the
    // grass hides much of its ground)
    // owner 2026-11-19: "der lehmboden texture muss immer noch mehr kontrast bekommen" -> 1.6 -> 2.4
    ev *= mix(1.0, 2.4, clamp(soil, 0.0, 1.0));
    // the albedo is sRGB-encoded: a stop is x2 in linear, x2^(1/2.2) here
    var c = rgb * exp2(ev * k / 2.2);
    c *= mix(vec3<f32>(1.0), tint, min(k, 1.5) * max(max(b1, b2), b3));
    return c;
}
#endif

override skirt_k: f32 = 4.0;

@vertex
fn vs_terrain(
    @location(0) grid_in: vec3<f32>, // xy = unit grid position in [0,1]^2, z = skirt flag
    @location(1) origin: vec2<f32>,  // node world-xz origin
    @location(2) size: f32,          // node world size
    @location(3) lod: u32,
    @location(4) morph: vec2<f32>,   // (morph_start, morph_end) camera-distance band
) -> VsOut {
    let grid = grid_in.xy;
    let world_xz_fine = origin + grid * size;
    let height_fine = sample_height(world_xz_fine);
    let dist = length(vec3<f32>(world_xz_fine.x, height_fine, world_xz_fine.y) - frame.cam_pos.xyz);

    // Snap toward the coarser even lattice as the vertex nears morph_end, so the
    // edge meets the parent grid at the LOD switch without a crack.
    var morph_k = 0.0;
    if (morph.y > morph.x)
    {
        morph_k = clamp((dist - morph.x) / (morph.y - morph.x), 0.0, 1.0);
    }
    let gidx = grid * GRID_N;
    let grid_coarse = (round(gidx * 0.5) * 2.0) / GRID_N;
    let world_xz = origin + mix(grid, grid_coarse, morph_k) * size;

    let ts = ts_height_offset(world_xz);
    let bare_height = sample_height(world_xz) + ts.x;
    let snow_height = snow_cover(world_xz, bare_height) * smoothstep(tp.sea_level, tp.sea_level + 0.25, bare_height);
    // Skirts hide the hairline between nodes as seen from ABOVE. A camera under the ground (a tunnel or cellar under
    // a terrain hole) sees them from below instead: a coarse node's skirt hangs (size / GRID_N) * skirt_k -- tens of
    // metres -- straight down through the rooms and was drawn there as a stretched wall of ground texture (owner,
    // 13.11.: "eine Bodentextur kommt von oben nach ganz unten und ragt in einen Gang"). Only the openings of a hole
    // discard terrain pixels; a cave's hidden holes keep the terrain drawn, skirts included. So: no skirts while the
    // camera is more than a metre under the ground at its own position.
    var skirt = grid_in.z;
    if (skirt > 0.0 && frame.cam_pos.y < sample_height(frame.cam_pos.xz) - 1.0) {
        skirt = 0.0;
    }
    let height = bare_height + snow_height - skirt * max((size / GRID_N) * skirt_k, snow.info.w);
    let world_rel = vec3<f32>(world_xz.x, height, world_xz.y) - frame.cam_pos.xyz;

    var out: VsOut;
    out.clip = reverse_z(frame.proj * frame.view * vec4<f32>(world_rel, 1.0));
    // Texture + normal use the same morphed world position the geometry is drawn
    // at, so the UV stays locked to the mesh and morphs smoothly with it. (Using
    // the un-morphed position instead decouples the UV from the screen-space
    // interpolation and compresses the tiling wherever the morph collapses
    // vertices -> broken tiling at LOD > 0.)
    out.world_xz = world_xz;
    out.world_pos = world_rel;
    out.ts_grad = ts.yz;

    out.fog = fog_factor(length(world_rel));
    return out;
}

// Half-width (in land-cell fractions) of the texture cross-fade band centred on
// each cell boundary. Land cells are large (~50 m), so a full-cell linear blend
// smears a wide muddy seam; narrowing it to a band near the boundary keeps cell
// interiors crisp. 0 -> hard edges (GL33-like); 0.5 -> full-cell blend.
override blend_width: f32 = 0.15;
// TerrainSNX's authored LCA base/overlay detail contribution. Kept opt-in while
// it is verified against the legacy cell fallback; it is capped in
// sample_authored_cell so the satellite base remains continuous.
// Parallax depth for the authored terrain surfaces, in UV units of the surface's own
// TexGen. Height comes from `_nopx` red (MAT-040); `_nohq` holds that channel at zero, so
// a surface without one simply does not displace. Tunable via WGR_TERRAIN_PARALLAX.
override terrain_parallax: f32 = 0.02;
#ifdef GGX_GROUND_ALL
// GGX-GROUND-ALL: a roughness for ground that has no ARH map (every retail OFP layer, Arma's, the native Reforger
// surfaces, whose BCR alpha this shader never reads, so nothing is doubled) from its albedo's class, as
// OFP-MATERIALS derives it for objects: .x = roughness, .y = the floor the lobe may not go under. Grass reads
// green-dominant (0.95), bare soil is the default (0.9), sand light and warm (0.85), rock grey and not bright
// (0.7, the one class allowed under the 0.9 floor; exposed rock is the only ground that really is smoother than a
// soil crumb). Snow and white sand (too bright) keep rough = 1, their own glint is separate.
fn ground_class_rough(albedo: vec3<f32>) -> vec2<f32> {
    let lum = dot(albedo, vec3<f32>(0.2126, 0.7152, 0.0722));
    let mx = max(albedo.r, max(albedo.g, albedo.b));
    let mn = min(albedo.r, min(albedo.g, albedo.b));
    let sat = (mx - mn) / max(mx, 1e-4);
    let grass = smoothstep(0.0, 0.06, albedo.g - max(albedo.r, albedo.b) * 0.95) * smoothstep(0.03, 0.12, sat);
    let sand = smoothstep(0.18, 0.30, lum) * smoothstep(0.08, 0.2, sat) * (1.0 - grass);
    let rock = (1.0 - smoothstep(0.10, 0.22, sat)) * smoothstep(0.05, 0.12, lum) * (1.0 - smoothstep(0.35, 0.55, lum));
    let bright = smoothstep(0.55, 0.75, lum);
    var r = 0.9;
    r = mix(r, 0.95, grass);
    r = mix(r, 0.85, sand);
    r = mix(r, 0.7, rock);
    r = mix(r, 1.0, bright);
    return vec2<f32>(r, mix(0.9, 0.7, rock));
}
#endif

// Gloss of wet soil and rain puddles: scales the sky reflection, sun glint and
// puddle film (1 = the original look, 0 = matte). Tunable via WGR_TERRAIN_WET_SHINE.
override terrain_wet_shine: f32 = 0.6;
override a3_surface_blend: f32 = 0.0;
// Distance band (metres from the CAMERA -- WLD-019 amendment) over which the authored
// surface stack's colour gain eases back to neutral and the ground becomes the bare
// satellite. Past `detail_fade_end` the fragment costs ONE ground fetch.
//
// These were 25 -> 120 and that is where the "low resolution at mid distance" report
// comes from: the satellite is ~1.03 m/texel (Stratis) to ~2 m/texel (OA), which at a
// typical ~6.4e-4 rad/pixel view is one texel per ~13 screen pixels at 120 m and does
// not reach one texel per pixel until ~1.6 km. So the old band switched the detail off
// an order of magnitude closer than the point where it stops adding anything, and the
// detail was ALREADY half gone by ~55 m.
//
// Tunable via WGR_TERRAIN_DETAIL_START / WGR_TERRAIN_DETAIL_END. The exact pre-change
// behaviour is WGR_TERRAIN_DETAIL_START=25 WGR_TERRAIN_DETAIL_END=120
// WGR_TERRAIN_DETAIL_NORMAL_START=25 WGR_TERRAIN_DETAIL_NORMAL_END=120.
override detail_fade_start: f32 = 600.0;
override detail_fade_end: f32 = 900.0;
// The per-surface NORMAL's own, shorter band (WGR_TERRAIN_DETAIL_NORMAL_START / _END).
// It is deliberately separate from the colour: the normal is the fetch that does NOT
// have to grow with the extended colour band, so the far band stays at satellite + mask
// + colour. Parallax rides this band too -- its height is `_nopx` red, i.e. the same
// fetch. Set _END equal to detail_fade_end to keep normals for the whole band (one more
// fetch per selected slot); set it low to buy frame time back.
override detail_normal_start: f32 = 150.0;
override detail_normal_end: f32 = 300.0;
// Gain on the whole-tile normal's tangent XY (WGR_TERRAIN_TILE_NORMAL). 1 = as authored,
// 0 = off and the fetch is compiled out, >1 exaggerates the relief. This is the A/B switch
// for the feature: it toggles on ONE binary, so a before/after pair cannot drift on
// anything but the tile normal.
override tile_normal_strength: f32 = 1.0;
// WGR_TERRAIN_COST_STAGE (profiling only, default 0 = off): fs_terrain returns after stage N so
// the compiler drops the rest -- 1 ground colour, 2 + wet/mud/snow, 3 + shadows, 4 + lighting.
override cost_stage: u32 = 0u;
// WGR_TERRAIN_COST_SKIP (profiling only, default 0 = off): each set bit replaces ONE lighting term
// after stage 3 with its neutral value, so a run measures what that term costs with the rest of
// the picture intact (PERF, 2026-11-07). 1 bent normal (ambient along n), 2 sky SH (flat ambient),
// 4 interior sky AO, 8 canopy sky AO, 16 baked sky visibility, 32 GTAO, 64 normal-map cavity,
// 128 cloud sun shadow, 256 local lights, 512 froxel fog (legacy distance fog), 1024 fog sun
// reach, 2048 EON diffuse (Lambert), 4096 Tidewater coast wetness; and whole branches after
// stage 4 that a dry, snowless, fire-free frame never takes: 8192 wet soil + puddles, 16384 snow
// glitter, 32768 the three debug views, 65536 grass-fire glow. A skipped term is dead code
// once the override is folded, so the driver drops it; at 0 nothing changes.
override cost_skip: u32 = 0u;
fn cost_skips(bit: u32) -> bool { return (cost_skip & bit) != 0u; }
// PERF-TERRAIN-DEEP-SEA: tww.p.z = depth below the sea level tww.p.w from which the water hides the
// floor (0 = off; set per frame from water_tw::deep_sea_cut).
fn deep_sea_hidden(abs_pos: vec3<f32>) -> bool {
    let cut = tww.p.z;
    let sea = tww.p.w;
    return cut > 0.0 && frame.cam_pos.y > sea && abs_pos.y < sea - cut;
}
// PERF-TERRAIN-FAR-SHADOW: the sun-shadow receiver filter by distance, as tree crowns have it
// (PERF-FAR-CROWN): the full contact filter to `far_shadow_budget` m, its 8-tap budget mode to
// `far_shadow_tent` m, the plane-corrected 3x3 tent beyond. 0 = that step off
// (WGR_TERRAIN_FAR_SHADOW=0, or =<budget>,<tent>).
override far_shadow_budget: f32 = 40.0;
override far_shadow_tent: f32 = 120.0;
// PERF-TERRAIN-FAR-SPLIT: 1 in the pipeline that draws terrain nodes lying wholly beyond the
// Tidewater ground's near band (Terrain::draw). Every pixel there has farK = 1, so the near kinds
// (sand, rock, the land covers: 15-30 detail taps and most of the shader's registers) are dead
// code -- and compiling them out is the point: their mere presence cost the whole terrain shader
// its occupancy. Measured on Arma 2 Chernarus at 3440x1440 from 150 m: terrain colour 23.5 -> 13.1
// ms with the near kinds removed, although almost no pixel ever took them.
override tw_far_only: u32 = 0u;
// PERF-TERRAIN-DRY: 0 = the dry-ground twin, where the cells' soil (`mud`) is a constant 0 and
// everything that only exists to carry it to the wet-soil terms compiles out. Terrain::dry_now
// selects it only when that changes no pixel: the soil reaches the image solely through soil
// wetness (soil_wet_amount and soil_wet_surface's source), and wetness is exactly 0 when the
// cosmetic rain is <= 0.03 (smoothstep(0.03, ...) = 0), no rain-flow window is live and both mud
// views hold no rut -- which is what dry_now tests. Measured: terrain 1.92 -> 1.72 ms (Durras).
override wet_ground: u32 = 1u;
// The near band's outer edge: farK = smoothstep(130, TW_NEAR_END, distance). Terrain::draw keeps
// any node that can reach inside it on the full pipeline (TW_NEAR_END in terrain/mod.rs).
const TW_NEAR_END: f32 = 200.0;
// How much of the authored surface's gain comes from its OWN measured average instead of
// the assumed 0.5 behind the x2 (WGR_TERRAIN_SURFACE_NORMALISE). 0 = the shipped x2, exactly;
// 1 = `surface / mean(surface)`, neutral by construction for any source albedo; between =
// a lerp of the two gains, which is the tuning knob if the full correction reads too flat.
//
// DEFAULT 0 ON PURPOSE. This changes the ground of every authored world (Arma 2, Arma 3,
// DayZ) and nothing else, so the flip is a look decision, not a correctness one, and it is
// the owner's. To make it the default, change this line and the fallback in
// `terrain/mod.rs` to 1.0.
override surface_normalise: f32 = 0.0;
// HDR path (docs/hdr-pipeline-plan.md): 1 = decode ground albedo + sun/light/fog
// colours from sRGB to linear and drop the [0,1] radiance clamp. 0 = gamma-naive.
override linear: f32 = 0.0;

@fragment
fn fs_terrain(in: VsOut) -> @location(0) vec4<f32> {
    // The reflected pass keeps only terrain on/above the global water plane. Fragment
    // clipping is conservative for a displaced heightfield and avoids an oblique matrix.
    if (dot(frame.clip_plane.xyz, in.world_pos + frame.cam_pos.xyz) + frame.clip_plane.w < 0.0) {
        discard;
    }
    // Sinkhole W1: no ground where a hole-cutting object has cut it away. The prepass discards the same
    // pixels, so the colour pass's depth-equal test never sees a prepass depth for them.
    if (in_terrain_hole(in.world_pos + frame.cam_pos.xyz)) {
        discard;
    }
    // Receiver-plane derivatives must run in uniform control flow.
    let dwx = dpdx(in.world_pos);
    let dwy = dpdy(in.world_pos);
    let snow_footprint = max(length(dwx), length(dwy));
    let puddle_footprint = max(length(dwx.xz), length(dwy.xz));
    // PERF-TERRAIN-DEEP-SEA (2026-11-07): sea floor the water above hides is not shaded. Its colour
    // reaches the screen only through tw_water.wgsl's two extinction legs (down to the floor and
    // back up), which water_tw::deep_sea_cut keeps below 1e-5 at this depth. On the Iris Xe the
    // air view of a coast spent ~half the terrain pass on sea floor nobody can see -- off the map
    // it lies 200 m down (offmap_bed). Only with the camera above the sea: under water the floor
    // is seen through the underwater fog from close by.
    if (deep_sea_hidden(in.world_pos + frame.cam_pos.xyz)) {
        return vec4<f32>(0.0, 0.0, 0.0, 1.0);
    }

    // Continuous land-cell position; the ground texture repeats once per cell,
    // so this (plus jitter) doubles as the tiling UV. Blend the four cells
    // around the sample by fractional distance to their centres â€” where
    // neighbours share a layer the blend is a no-op (seamless), elsewhere it
    // cross-fades the hard cell edge.
    let cell_pos = (in.world_xz - tp.world_origin) / tp.land_grid;
    // Random UV offset breaking up the per-cell tiling repetition: the jitter
    // map holds Landscape::_random's per-grid-point offset (texel (x,z) = grid
    // point (x,z)), so a bilinear tap at cell_pos + half a texel reproduces the
    // corner interpolation GL33 bakes into its vertex UVs. Geography zeroes and
    // smooths the field around non-simple cells, so clamped transition tiles
    // are never warped off their designed edges.
    let jdim = vec2<f32>(textureDimensions(jitter_map));
    // SMOOTH the interpolation, do not just interpolate.
    //
    // A hardware bilinear tap is C0 but not C1: its gradient is piecewise-constant and jumps
    // across every texel boundary. Here one texel IS one land cell, so a plain bilinear jitter
    // gives the tiling UV a CREASE along every cell edge -- and a crease in a texture warp reads
    // as a straight line. That is the square lattice reported on Desert Island's sand: visible
    // looking steeply down from close, gone at a flat angle or from height, and (measured) gone
    // entirely with WGR_TERRAIN_JITTER=0.
    //
    // Ruled out first, each with its own capture: the ground texture's own wrap seam (bt.paa's
    // opposite edges differ by 8.3/255 against an adjacent-pixel variation of 6.5, so it tiles),
    // and mip selection from the jittered UV (WGR_TERRAIN_MIP_FROM_TILE, no change).
    //
    // The fix is Perlin's: keep the same values at the grid points -- which is what preserves
    // the GL33 vertex-UV parity this field exists for -- and interpolate with a smoothstep
    // weight, whose derivative is zero at both ends, so neighbouring cells meet with matching
    // gradients and there is no crease to see.
    let jcoord = cell_pos;
    let jbase = floor(jcoord);
    let jf = jcoord - jbase;
    let jw = jf * jf * (3.0 - 2.0 * jf);
    let ji = vec2<i32>(jbase);
    let jmax = vec2<i32>(jdim) - vec2<i32>(1, 1);
    let j00 = textureLoad(jitter_map, clamp(ji, vec2<i32>(0), jmax), 0).xy;
    let j10 = textureLoad(jitter_map, clamp(ji + vec2<i32>(1, 0), vec2<i32>(0), jmax), 0).xy;
    let j01 = textureLoad(jitter_map, clamp(ji + vec2<i32>(0, 1), vec2<i32>(0), jmax), 0).xy;
    let j11 = textureLoad(jitter_map, clamp(ji + vec2<i32>(1, 1), vec2<i32>(0), jmax), 0).xy;
    let jitter = mix(mix(j00, j10, jw.x), mix(j01, j11, jw.x), jw.y);
    let tile_uv = cell_pos + jitter * jitter_scale;
    // Gradients of the shared tiling UV, for every ground tap (see sample_cell).
    // REN-TEMP-001D: ground taps use textureSampleGrad, which ignores any sampler/mip bias,
    // so the render-scale correction multiplies the TEXTURE gradients instead (2^bias).
    // The raw dwx/dwy above stay unscaled â€” the shadow receiver-plane math they also feed
    // describes geometry, not texel density.
    let gscale = grad_scale();
    let duvdx = dpdx(tile_uv) * gscale;
    let duvdy = dpdy(tile_uv) * gscale;
    let dwx_tex = dwx * gscale;
    let dwy_tex = dwy * gscale;
    // GROUND-BLEND-WARP (2026-11-11, owner: set-to-set and set-to-retail edges were still hard straight
    // cell lines): the cell lattice the four-cell cross-fade runs on is displaced by smooth world noise
    // (about +-8 m at 70 m, +-4 m at 23 m), so a border between two sets / kinds wanders and the soft
    // band (blend_width, 15 m on a 50 m cell) follows it. Same world position -> same bwarp, so no seams.
    var bwarp = vec2<f32>(0.0);
#ifdef GROUND_PBR
    if (tp.surface_grid <= 0.0) {
        let wp = in.world_xz / 70.0;
        let wb = floor(wp);
        let wf = wp - wb;
        let ww = wf * wf * (3.0 - 2.0 * wf);
        let wi = vec2<i32>(wb);
        let n0 = mix(mix(gp_hash(wi), gp_hash(wi + vec2<i32>(1, 0)), ww.x),
                     mix(gp_hash(wi + vec2<i32>(0, 1)), gp_hash(wi + vec2<i32>(1, 1)), ww.x), ww.y);
        let wp2 = in.world_xz / 23.0 + vec2<f32>(11.3, 7.7);
        let wb2 = floor(wp2);
        let wf2 = wp2 - wb2;
        let ww2 = wf2 * wf2 * (3.0 - 2.0 * wf2);
        let wi2 = vec2<i32>(wb2);
        let n1 = mix(mix(gp_hash(wi2), gp_hash(wi2 + vec2<i32>(1, 0)), ww2.x),
                     mix(gp_hash(wi2 + vec2<i32>(0, 1)), gp_hash(wi2 + vec2<i32>(1, 1)), ww2.x), ww2.y);
        bwarp = ((n0 - vec2<f32>(0.5)) * 0.32 + (n1 - vec2<f32>(0.5)) * 0.16) * 1.0;
    }
#endif
    let cc = cell_pos - vec2<f32>(0.5) + bwarp;
    let base = floor(cc);
    var f = cc - base;
    let bi = vec2<i32>(i32(base.x), i32(base.y));
    var e00 = cell_entry(bi + vec2<i32>(0, 0));
    var e10 = cell_entry(bi + vec2<i32>(1, 0));
    var e01 = cell_entry(bi + vec2<i32>(0, 1));
    var e11 = cell_entry(bi + vec2<i32>(1, 1));
    var bw = clamp(blend_width, 0.001, 0.5);
    // RFG-PBR: on a native Reforger world the four entries come from the fine surface map (a few
    // metres a texel, from the 1 m authored masks) instead of the land cells, whose single index is
    // one 1 m sample at a 12.5 m cell's centre -- the staircase along every field edge. A full,
    // smoothstepped bilinear blend over each texel turns the 3 m steps into soft edges. Native
    // surfaces tile in world space, so the land-cell `base` stays the cell argument below (it only
    // positions clamped transition tiles, which these never are).
    if (tp.surface_grid > 0.0) {
        let sp = (in.world_xz - tp.world_origin) / tp.surface_grid - vec2<f32>(0.5);
        let sb = floor(sp);
        f = sp - sb;
        let si = vec2<i32>(sb);
        e00 = surface_entry(si);
        e10 = surface_entry(si + vec2<i32>(1, 0));
        e01 = surface_entry(si + vec2<i32>(0, 1));
        e11 = surface_entry(si + vec2<i32>(1, 1));
        bw = 0.5;
    }

    // Sharpen the fraction so the cross-fade concentrates in a band around the
    // cell boundary (f = 0.5) rather than ramping across the whole cell. Endpoints
    // stay 0/1, so neighbouring samples remain seamless.
    let fx = smoothstep(0.5 - bw, 0.5 + bw, f.x);
    let fy = smoothstep(0.5 - bw, 0.5 + bw, f.y);
    let w00 = (1.0 - fx) * (1.0 - fy);
    let w10 = fx * (1.0 - fy);
    let w01 = (1.0 - fx) * fy;
    let w11 = fx * fy;
    let absolute_world_pos = in.world_pos + frame.cam_pos.xyz;
    var rgb = vec3<f32>(0.0);
    var authored_normal_ts = vec3<f32>(0.0, 0.0, 1.0);
    var authored_ao = 1.0;
    var mud = 0.0;
#ifdef OFP_GROUND_ARH
    var ofp_arh = vec2<f32>(0.0); // OFP-GROUND-PBR: (sum of weight x roughness, sum of weight) over layers with one
#endif
    // The four-cell cross-fade exists to hide the LEGACY per-cell texture's hard cell
    // edge. When all four cells name the same entry it changes nothing -- and it is
    // the same entry over the whole interior of every cell, which is nearly the whole
    // screen -- so evaluating one tap there is EXACTLY equal, not an approximation.
    //
    // That equality is worth a lot now the authored composition is live: a legacy cell
    // is one texture fetch, but an authored one is a mask, a satellite and up to six
    // surfaces with a colour and a normal each, so the four taps went from 4 fetches to
    // as many as 56 per terrain fragment -- and terrain is most of the frame. This is
    // the optimisation with no visual cost, by construction.
    //
    // The exception is a CLAMPED transition tile: there `sample_cell` samples in the
    // cell's own [0,1] frame, so the four taps genuinely differ even for one entry.
    // Those keep the full blend.
    let uniform_cell = e00 == e10 && e00 == e01 && e00 == e11 && (e00 & CELL_CLAMPED) == 0u;
    var a00 = 0.0;
    var a10 = 0.0;
    var a01 = 0.0;
    var a11 = 0.0;
    if (uniform_cell) {
        let c = sample_authored_cell(e00, base, tile_uv, duvdx, duvdy, absolute_world_pos, in.world_pos, dwx_tex, dwy_tex);
        a00 = tw_last_alpha;
#ifdef OFP_GROUND_ARH
        ofp_arh = vec2<f32>(ofp_last_arh.x * ofp_last_arh.y, ofp_last_arh.y);
#endif
        rgb = c.rgb;
        authored_normal_ts = c.normal_ts;
        authored_ao = c.ambient_occlusion;
        mud = c.mud;
    } else {
#ifdef TERR_BLEND_ALL
        let c00 = sample_authored_cell(e00, base, tile_uv, duvdx, duvdy, absolute_world_pos, in.world_pos, dwx_tex, dwy_tex);
        a00 = tw_last_alpha;
#ifdef OFP_GROUND_ARH
        ofp_arh += w00 * vec2<f32>(ofp_last_arh.x * ofp_last_arh.y, ofp_last_arh.y);
#endif
        let c10 = sample_authored_cell(e10, base + vec2<f32>(1.0, 0.0), tile_uv, duvdx, duvdy, absolute_world_pos, in.world_pos, dwx_tex, dwy_tex);
        a10 = tw_last_alpha;
#ifdef OFP_GROUND_ARH
        ofp_arh += w10 * vec2<f32>(ofp_last_arh.x * ofp_last_arh.y, ofp_last_arh.y);
#endif
        let c01 = sample_authored_cell(e01, base + vec2<f32>(0.0, 1.0), tile_uv, duvdx, duvdy, absolute_world_pos, in.world_pos, dwx_tex, dwy_tex);
        a01 = tw_last_alpha;
#ifdef OFP_GROUND_ARH
        ofp_arh += w01 * vec2<f32>(ofp_last_arh.x * ofp_last_arh.y, ofp_last_arh.y);
#endif
        let c11 = sample_authored_cell(e11, base + vec2<f32>(1.0, 1.0), tile_uv, duvdx, duvdy, absolute_world_pos, in.world_pos, dwx_tex, dwy_tex);
        a11 = tw_last_alpha;
#ifdef OFP_GROUND_ARH
        ofp_arh += w11 * vec2<f32>(ofp_last_arh.x * ofp_last_arh.y, ofp_last_arh.y);
#endif
        rgb = w00 * c00.rgb + w10 * c10.rgb + w01 * c01.rgb + w11 * c11.rgb;
        // The authored surface normal, blended across the same four cells as the colour so it
        // stays continuous over a cell boundary.
        authored_normal_ts = w00 * c00.normal_ts + w10 * c10.normal_ts
                           + w01 * c01.normal_ts + w11 * c11.normal_ts;
        authored_ao = w00 * c00.ambient_occlusion + w10 * c10.ambient_occlusion
                    + w01 * c01.ambient_occlusion + w11 * c11.ambient_occlusion;
        mud = w00 * c00.mud + w10 * c10.mud + w01 * c01.mud + w11 * c11.mud;
#else
        // PERF-CELL-BLEND (2026-11-15; on an inland bench one cell instead of four saved
        // 1.4 ms of the ground's 9 ms): the four cells are only ALL in play right at a corner -- with a
        // narrow blend_width a pixel is inside one cell's own texture over most of the cell, on an edge
        // two -- yet all four were read every time (an authored cell is a mask, a satellite and its
        // surfaces). Now a cell whose weight is zero is not read, and neighbours with the same
        // (unclamped) entry share one read, exactly as `uniform_cell` already does for all four: the same
        // picture. Their Tidewater alpha is the shared read's; a zero-weight cell's only ever meets a zero
        // weight in tw_acc. WGR_TERR_BLEND_ALL=1 = the old four reads.
        var ce = array<u32, 4>(e00, e10, e01, e11);
        var cw = array<f32, 4>(w00, w10, w01, w11);
        var ca = array<f32, 4>(0.0, 0.0, 0.0, 0.0);
        var rep = array<i32, 4>(0, 1, 2, 3);
        let co = array<vec2<f32>, 4>(vec2<f32>(0.0, 0.0), vec2<f32>(1.0, 0.0), vec2<f32>(0.0, 1.0), vec2<f32>(1.0, 1.0));
        for (var k = 1; k < 4; k = k + 1) {
            if ((ce[k] & CELL_CLAMPED) != 0u) { continue; }
            for (var q = 0; q < k; q = q + 1) {
                if (ce[q] == ce[k] && rep[q] == q && (ce[q] & CELL_CLAMPED) == 0u) {
                    cw[q] = cw[q] + cw[k];
                    cw[k] = 0.0;
                    rep[k] = q;
                    break;
                }
            }
        }
        var wsum = 0.0;
        authored_normal_ts = vec3<f32>(0.0);
        authored_ao = 0.0;
        for (var k = 0; k < 4; k = k + 1) {
            if (cw[k] > 0.0) {
                let c = sample_authored_cell(ce[k], base + co[k], tile_uv, duvdx, duvdy, absolute_world_pos,
                                             in.world_pos, dwx_tex, dwy_tex);
                ca[k] = tw_last_alpha;
#ifdef OFP_GROUND_ARH
                ofp_arh += cw[k] * vec2<f32>(ofp_last_arh.x * ofp_last_arh.y, ofp_last_arh.y);
#endif
                rgb += cw[k] * c.rgb;
                authored_normal_ts += cw[k] * c.normal_ts;
                authored_ao += cw[k] * c.ambient_occlusion;
                mud += cw[k] * c.mud;
                wsum += cw[k];
            }
        }
        for (var k = 1; k < 4; k = k + 1) {
            if (rep[k] != k) { ca[k] = ca[rep[k]]; }
        }
        a00 = ca[0];
        a10 = ca[1];
        a01 = ca[2];
        a11 = ca[3];
        let inv = 1.0 / max(wsum, 1e-6);
        rgb *= inv;
        authored_normal_ts *= inv;
        authored_ao *= inv;
        mud *= inv;
#ifdef OFP_GROUND_ARH
        ofp_arh *= inv;
#endif
#endif
    }
    if (wet_ground == 0u) { mud = 0.0; } // PERF-TERRAIN-DRY (see the override)
    // (OP) Tidewater's ground where the layer says so (tw_cell), blended across the cells as the
    // colour is: a weight and an OFP anchor colour per surface kind; faded out where the satellite
    // takes over the far ground
    var tws: TwSlots;
    tws.k0 = 0u; tws.w0 = 0.0; tws.c0 = vec3<f32>(0.0);
    tws.k1 = 0u; tws.w1 = 0.0; tws.c1 = vec3<f32>(0.0);
    tws.total = 0.0;
    var tw_det = 0u;
    if (uniform_cell) {
        let t00 = tw_cell(e00, a00);
        tw_acc(&tws, t00, 1.0);
        tw_det = t00.det;
    } else {
        let t00 = tw_cell(e00, a00);
        let t10 = tw_cell(e10, a10);
        let t01 = tw_cell(e01, a01);
        let t11 = tw_cell(e11, a11);
        tw_acc(&tws, t00, w00);
        tw_acc(&tws, t10, w10);
        tw_acc(&tws, t01, w01);
        tw_acc(&tws, t11, w11);
        tw_det = max(max(t00.det, t10.det), max(t01.det, t11.det));
    }
    let tws_fade = 1.0 - smoothstep(800.0, 2400.0, length(in.world_pos));

    // High-frequency detail noise: alpha modulates around neutral (matches GL33's
    // r0.rgb *= t1.a * 2.0, detail UV = base UV * 32).
    let detail_a = textureSampleBias(detail, ground_samp, tile_uv * 32.0, frame.renscale.x).a;
    rgb *= detail_a * 2.0;
    // Per-pixel normal at a fixed heightmap step (independent of patch LOD/morph).
    let ground_normals = ts_ground_normals(sample_mud_normals(in.world_xz, tp.terrain_grid, snow_footprint),
                                           in.world_xz, snow_footprint, in.ts_grad);
    let geometric_n = ground_normals.fine;
    var tws_slope = vec2<f32>(0.0);
    let tw_total = tws.w0 + tws.w1;
#ifdef GROUND_FAR_CONTRAST
    var gfc_w = 0.0; // GROUND-FAR-CONTRAST: this pixel's kind-weighted Tidewater share
    var gfc_soil = 0.0; // and its share on the soil hue axis
#endif
#ifdef GROUND_PBR
    var gp_rough = 1.0; // GROUND-PBR: the photographed set's roughness, for EON below
    var gp_shadow = 0.0; // GROUND-POM: the relief's self-shadow, joins the sun shadow below
#endif
#ifdef GROUND_POM_ALL
    var ofp_cover = 0.0; // the Tidewater / photographed share over the OFP image (its relief shadow is the rest's)
#endif
    if (tw_total * tws_fade > 0.001 && tw_det != 0u) {
        let wind = normalize(frame.foliaged.zw + vec2<f32>(1e-4, 0.0));
        let h_sea = absolute_world_pos.y - tp.sea_level;
        let farK = select(smoothstep(130.0, TW_NEAR_END, length(in.world_pos)), 1.0, tw_far_only != 0u);
        let macroA = twd(tw_det, tws_rot(absolute_world_pos.xz, 0.7) / 173.0, vec2<f32>(0.0), vec2<f32>(0.0)).w;
        let macroB = twd(tw_det, tws_rot(absolute_world_pos.xz, 2.1) / 47.0, vec2<f32>(0.0), vec2<f32>(0.0)).w;
        var tin: TwIn;
        // (GROUND-ALLMAPS perf) where every kind here draws its photographed set, the Tidewater cover is never
        // built and only the 6.7 m field (gp_mM) is read: one detail tap instead of five
        var tin_full = true;
#ifdef GROUND_PBR
#ifdef GROUND_PBR_FAR
        if (gp_per_kind != 0u) {
            tin_full = false;
            for (var ts = 0u; ts < 2u; ts++) {
                let tk = select(tws.k1, tws.k0, ts == 0u);
                let tw = select(tws.w1, tws.w0, ts == 0u);
                if (tk == 0u || tw < 0.001) { continue; }
                let set_ok = tk < 13u && (tk < 10u || tk == 12u) && gp_kind_set[min(tk, 12u)] != 0u;
                if (!set_ok || tk == TWK_SAND || tk == TWK_ROCK) { tin_full = true; }
            }
        }
#endif
#endif
        if (farK < 1.0) {
            if (tin_full) {
                tin = tw_inputs(tw_det, absolute_world_pos, in.world_pos, dwx, dwy);
            } else {
                tin.dM = twd(tw_det, tw_rel_uv(in.world_pos.xz, frame.cam_pos.xz, 1.3, 6.7) + 0.21,
                             tws_rot(dwx.xz, 1.3) / 6.7, tws_rot(dwy.xz, 1.3) / 6.7);
            }
        }
        var acc = vec3<f32>(0.0);
#ifdef GROUND_PBR
        // GROUND-PBR: the photographed set of one kind (ground_pbr), and a height-blended boundary
        // between it and the other kind at this pixel
        // GROUND-PBR-PER-KIND: one set per SLOT (gp for k0, gp1 for k1), each kind its own (gp_kind_set)
        var gp_kind = 0u;  // slot 0's kind when it has a set, else 0
        var gp_kind1 = 0u; // slot 1's
        var gp: GroundPbr;
        var gp1: GroundPbr;
        var gp_w0 = tws.w0;
        var gp_w1 = tws.w1;
        var gk = 0.0;
        // GROUND-PBR-DLSS: keep gp_dlss_bias of the render-scale bias (dwx_tex carries all of it)
        let gp_g = pow(grad_scale(), gp_dlss_bias - 1.0);
        // tin (the 6.7 m noise) exists inside the near band only: hand it to its mean across
        // the band's edge, so the variant patches do not jump at 200 m
        let gp_mM = mix(tin.dM.w, 0.5, farK);
        gp_det = tw_det; // GROUND-MEADOW's ~13 m field
        for (var gs = 0u; gs < 2u; gs++) {
            let k = select(tws.k1, tws.k0, gs == 0u);
            if (k == 0u || k >= 13u || (k >= 10u && k != 12u)) { continue; }
            var ge = gp_kind_set[k];
            if (gp_per_kind == 0u) {
                // the single-set path before: only the last set of the four cells, for its kind alone
                ge = 0u;
                if (gp_entry != 0u && terrain_materials[gp_entry - 1u].surface_normals[0] == k) { ge = gp_entry; }
            }
            if (ge == 0u) { continue; }
            let gm = terrain_materials[ge - 1u];
#ifdef GROUND_PBR_FAR
            // GROUND-PBR-FAR: the set at every distance the Tidewater ground reaches (tws_fade), the
            // far-only nodes included; past 2.5x its near distance it costs its means alone
#else
            if (farK >= 1.0 || length(in.world_pos) >= 1.4 * max(gm.surface_uvs[0].u.w, 5.0)) { continue; }
#endif
            let ga = select(tws.c1 / max(tws.w1, 1e-5), tws.c0 / max(tws.w0, 1e-5), gs == 0u);
            let gfar = tw_far_kind(k, macroA, macroB, ga, geometric_n, h_sea);
            let g = ground_pbr(ge - 1u, absolute_world_pos, in.world_pos, dwx_tex * gp_g, dwy_tex * gp_g, macroA, macroB, gp_mM,
                               gfar, ga, geometric_n);
            gk = max(gk, clamp(gm.surface_uvs[0].v.y, 0.0, 32.0) * 0.5);
            if (gs == 0u) { gp = g; gp_kind = k; } else { gp1 = g; gp_kind1 = k; }
        }
        let wsum = tws.w0 + tws.w1;
        if ((gp_kind != 0u || gp_kind1 != 0u) && tws.w0 > 0.001 && tws.w1 > 0.001) {
            // height-blended boundary between the two kinds; a kind without a set stands at mid height
            // (with one set this is exactly the one-set blend before)
            let h0 = select(0.5, gp.height, gp_kind != 0u);
            let h1 = select(0.5, gp1.height, gp_kind1 != 0u);
            let th = clamp(0.5 + ((tws.w0 / wsum - 0.5) * 2.0 + h0 - h1) * gk, 0.0, 1.0);
            gp_w0 = th * wsum;
            gp_w1 = wsum - gp_w0;
        }
#endif
        for (var slot = 0u; slot < 2u; slot++) {
            let k = select(tws.k1, tws.k0, slot == 0u);
#ifdef GROUND_PBR
            let wk = select(gp_w1, gp_w0, slot == 0u);
#else
            let wk = select(tws.w1, tws.w0, slot == 0u);
#endif
            if (wk < 0.001 || k == 0u) { continue; }
#ifdef GROUND_PBR
            let anchor = select(tws.c1, tws.c0, slot == 0u) / max(select(tws.w1, tws.w0, slot == 0u), 1e-5);
#else
            let anchor = select(tws.c1, tws.c0, slot == 0u) / wk;
#endif
#ifdef GROUND_PBR
            // this slot's own photographed set (GROUND-PBR-PER-KIND)
            var gps = gp1;
            var gp_has = gp_kind1 != 0u;
            if (slot == 0u) { gps = gp; gp_has = gp_kind != 0u; }
#endif
            var s: TwSand;
            s.albedo = vec3<f32>(0.0);
            s.slope = vec2<f32>(0.0);
            if (farK > 0.0) {
#ifdef GROUND_PBR_FAR
                if (gp_has) {
                    s.albedo = gps.albedo;
                    s.slope = gps.slope;
                } else {
                    s.albedo = tw_far_kind(k, macroA, macroB, anchor, geometric_n, h_sea);
                }
#else
                s.albedo = tw_far_kind(k, macroA, macroB, anchor, geometric_n, h_sea);
#endif
            }
            if (farK >= 1.0) {
                acc += s.albedo * wk;
#ifdef GROUND_PBR_FAR
                tws_slope += s.slope * wk;
#endif
                continue;
            }
            let farAlbedo = s.albedo;
            if (k == TWK_SAND || k == TWK_ROCK) {
#ifdef GROUND_PBR_HARD
                // GROUND-PBR-ROCK: the kind's photographed set above the water; Tidewater's own
                // (seabed ripples, algae, barnacles) from 0.1 m above the sea down to 0.6 m below it
                var gk_hard = 0.0;
                if (gp_has) { gk_hard = smoothstep(-0.6, 0.12, h_sea); }
                if (gk_hard < 1.0) {
#endif
                if (k == TWK_SAND) {
                    s = tw_beach_sand(tw_det, tin, in.world_pos, frame.cam_pos.xz, h_sea, snow_footprint,
                                      length(geometric_n.xz) / max(geometric_n.y, 0.2), dwx, dwy);
                } else {
                    s = tw_rock(tw_det, absolute_world_pos, in.world_pos, geometric_n, h_sea, dwx, dwy,
                                dot(anchor, vec3<f32>(0.2126, 0.7152, 0.0722)));
                }
#ifdef GROUND_PBR_HARD
                }
                if (gk_hard > 0.0) {
                    s.albedo = mix(s.albedo, gps.albedo, gk_hard);
                    s.slope = mix(s.slope, gps.slope, gk_hard);
                }
#endif
            } else {
#ifdef GROUND_PBR
                if (gp_has) {
                    s.albedo = gps.albedo;
                    s.slope = gps.slope;
                } else {
                    s = tw_cover(k, tw_det, tin, anchor, rgb, absolute_world_pos, in.world_pos, geometric_n, dwx, dwy, wind);
                }
#else
                s = tw_cover(k, tw_det, tin, anchor, rgb, absolute_world_pos, in.world_pos, geometric_n, dwx, dwy, wind);
#endif
            }
            acc += mix(s.albedo, farAlbedo, farK) * wk;
            tws_slope += s.slope * (1.0 - farK) * wk;
        }
#ifdef GROUND_PBR
        var share = min(tw_total, 1.0) * tws_fade * (tw_total / max(tws.total, 1e-5));
        if (gp_kind != 0u || gp_kind1 != 0u) {
            // the sets' own fraction here, and their AO and roughness on the lighting below; the edge
            // against a layer's OFP-image part (a road, a village) is height-blended too. Both slots'
            // sets weighted by their share (with one set, exactly that set's values as before)
            let gw0 = select(0.0, gp_w0, gp_kind != 0u);
            let gw1 = select(0.0, gp_w1, gp_kind1 != 0u);
            let gn = 1.0 / max(gw0 + gw1, 1e-5);
            let gf = (gw0 + gw1) / max(tw_total, 1e-5);
            if (share > 0.001 && share < 0.999) {
                let g_h = (select(0.0, gp.height, gp_kind != 0u) * gw0 + select(0.0, gp1.height, gp_kind1 != 0u) * gw1) * gn;
                share = mix(share, clamp(0.5 + ((share - 0.5) * 2.0 + g_h - 0.5) * gk, 0.0, 1.0), gf);
            }
#ifdef GROUND_PBR_FAR
            let gpw = gf * share;
#else
            let gpw = gf * share * (1.0 - farK);
#endif
            let g_ao = (select(1.0, gp.ao, gp_kind != 0u) * gw0 + select(1.0, gp1.ao, gp_kind1 != 0u) * gw1) * gn;
            let g_ro = (select(1.0, gp.rough, gp_kind != 0u) * gw0 + select(1.0, gp1.rough, gp_kind1 != 0u) * gw1) * gn;
            let g_sh = (select(0.0, gp.shadow, gp_kind != 0u) * gw0 + select(0.0, gp1.shadow, gp_kind1 != 0u) * gw1) * gn;
            authored_ao *= mix(1.0, g_ao, gpw);
            gp_rough = mix(1.0, g_ro, gpw);
            gp_shadow = g_sh * gpw;
        }
#else
        let share = min(tw_total, 1.0) * tws_fade * (tw_total / max(tws.total, 1e-5));
#endif
        rgb = mix(rgb, acc / tw_total, share);
        tws_slope = tws_slope / tw_total * share;
#ifdef GROUND_POM_ALL
        ofp_cover = share;
#endif
#ifdef GROUND_FAR_CONTRAST
        // the Tidewater share of the layer (the fade with distance taken out: it is put back below)
        gfc_w = (tws.w0 * gfc_kind_weight(tws.k0) + tws.w1 * gfc_kind_weight(tws.k1)) / max(tw_total, 1e-5)
              * clamp(share / max(tws_fade, 1e-3), 0.0, 1.0);
        gfc_soil = (tws.w0 * gfc_kind_soil(tws.k0) + tws.w1 * gfc_kind_soil(tws.k1)) / max(tw_total, 1e-5);
#endif
    }
#ifdef GROUND_FAR_CONTRAST
    // past the Tidewater ground (800..2400 m) the OFP image is all there is: most of it as much as the grass
    rgb = ground_far_contrast(rgb, absolute_world_pos.xz, length(in.world_pos), snow_footprint,
                              mix(0.75, gfc_w, tws_fade), gfc_soil);
#endif
    // HDR path: decode the gamma-space ground albedo (blend + detail done in gamma,
    // the Â§5 pragmatic fold) to linear before lighting.
    if (linear > 0.5) {
        rgb = srgb_to_linear(rgb);
    }
    if (cost_stage == 1u) { return vec4<f32>(rgb, 1.0); }

    // Reuse the pre-existing broad normal: no additional height samples.
    // Keep actual horizon/pixel filtering outside material/admission branches.
    let moist_horizon = dot(reflect(-normalize(-in.world_pos), geometric_n), ground_normals.broad);
    let moist_horizon_width = fwidth(moist_horizon);
    let moist_normal_variation = length(fwidth(geometric_n));
    // Bound the cone's horizon variation with derivatives in uniform flow.
    // No derivative operation enters the wet/source-dependent sample loop.
    let moist_cone_horizon_width = max(moist_horizon_width,
        2.0*moist_normal_variation + length(fwidth(normalize(-in.world_pos)))
        + length(fwidth(ground_normals.broad)));
    // Apply the authored surfaces' own normal on top of the heightfield's. The terrain
    // frame is world-aligned by construction -- T = +X, B = +Z -- so this needs no tangent
    // stream, and a flat (0,0,1) from an unauthored cell leaves the geometric normal
    // exactly as it was.
    var n = geometric_n;
    // Only build a frame when there is actually a perturbation to apply. Guarding on the
    // tangent components rather than doing the maths and multiplying by zero is not an
    // optimisation: cross((0,0,1), n) is degenerate for a slope whose normal lies along Z,
    // normalize() of that is NaN, and NaN * 0 is still NaN -- so the unauthored path was
    // not the no-op it looked like.
    if (abs(authored_normal_ts.x) + abs(authored_normal_ts.y) > 1e-5) {
        // Pick the reference axis furthest from the normal so the cross stays well
        // conditioned on any slope.
        var reference = vec3<f32>(0.0, 0.0, 1.0);
        if (abs(geometric_n.z) > 0.9) {
            reference = vec3<f32>(1.0, 0.0, 0.0);
        }
        let t_axis = normalize(cross(reference, geometric_n));
        let b_axis = cross(geometric_n, t_axis);
        n = normalize(t_axis * authored_normal_ts.x
                    + b_axis * authored_normal_ts.y
                    + geometric_n * max(authored_normal_ts.z, 1e-3));
    }
    // the sand's micro relief (ripples, grain) on top: a height field's normal is (-dh/dx, 1, -dh/dz)
    if (abs(tws_slope.x) + abs(tws_slope.y) > 1e-6) {
        n = normalize(n - vec3<f32>(tws_slope.x, 0.0, tws_slope.y));
    }

    // Fine-surface world height, sampled once and shared by the snow cover
    // below and the terrain-shadow test further down (LOD/morph-independent).
    // Mud ruts: darker compacted soil and a tyre-tread imprint where wheels pressed
    // the mud field (identity on untouched ground). Detail fades out by 42 m (the
    // mud window reaches ~46 m ahead of the camera).
    let mud_view_dist = length(in.world_pos);
    let mud_near = mud_rut_surface(in.world_xz, n, normalize(-in.world_pos),
                                   1.0 - smoothstep(18.0, 42.0, mud_view_dist));
    // Beyond the fine detail (and the fine mesh), the far view keeps ruts visible
    // out to ~130 m ahead; it fades in as the near detail fades out.
    let mud_rut = mud_far_surface(in.world_xz,
        smoothstep(38.0, 48.0, mud_view_dist) * (1.0 - smoothstep(110.0, 140.0, mud_view_dist)), mud_near);
    n = mud_rut.normal;
    if (mud_rut.mud > 0.0) {
        // Bare mud replaces the ground texture (grass included) in ruts and ridges.
        let facing = clamp(dot(mud_rut.normal, vec3<f32>(0.0, 1.0, 0.0)) * 2.0 - 1.0, 0.0, 1.0);
        var soil = mud_soil_colour(in.world_xz, mix(0.55, facing, 0.35));
        // VBS1R-RUTS: on dry soil the ruts are dust, not wet clay.
        // Dry ruts do not replace the ground colour: they only darken and brown it a little (shade of the
        // groove), less at the soft edges and fading out from 30 m on (the coordinator found cream stripes unbelievable).
        let dry = mud_dryness();
        if (linear <= 0.5) { soil = ground_linear_to_srgb(soil); }
        rgb = mix(rgb, soil, mud_rut.mud * (1.0 - dry));
        let dust_far = 1.0 - 0.75 * smoothstep(30.0, 70.0, mud_view_dist);
        let dust_core = smoothstep(0.35, 0.9, mud_rut.mud);
        rgb = mix(rgb, rgb * vec3<f32>(0.78, 0.71, 0.62), dry * dust_core * 0.7 * dust_far);
    }
    rgb *= mud_rut.albedo;
    // BOOM-001: a crater's fresh soil and scorch replace the ground texture (grass included).
    let crater_mat = crater_material(in.world_xz);
    // GRASS-FIRE: the burning front's glow (0..1 heat, coloured), added as light after shading
    var fire_glow = vec3<f32>(0.0);
    if (crater_mat.x + crater_mat.y > 0.004) {
        // (local coordinates: at Malden's x ~ 9700 the fine noise ran on ~126000, where f32 has
        // no fraction left to interpolate and the soil came out in square tiles)
        let cxz = in.world_xz - floor(in.world_xz / 256.0) * 256.0;
        let radial = crater_height_gradient(in.world_xz, 0.5);
        let cs = crater_soil(cxz, radial, clamp(n.y, 0.0, 1.0), crater_mat.y);
        let cover = smoothstep(0.15, 0.55, crater_mat.x * (0.65 + 0.7 * cs.cover_noise));
        var earth = cs.rgb;
        if (linear <= 0.5) { earth = ground_linear_to_srgb(earth); }
        rgb = mix(rgb, earth, cover);
        n = normalize(n - vec3<f32>(cs.bump.x, 0.0, cs.bump.y) * cover);
        // GRASS-FIRE: grass a fire has run through -- scorch with no crater soil under it (a
        // crater's scorch sits in its bowl, under its soil): charred stubble, grey ash in patches,
        // the odd singed tuft that kept some colour
        // (only where a grass fire has been: its fire byte is never below CraterField::BurntMark,
        // 0.1, and a crater's own scorch between its rays of thrown soil has none)
        let burnt = crater_mat.y * (1.0 - smoothstep(0.05, 0.3, crater_mat.x)) * smoothstep(0.0, 0.08, crater_mat.z);
        if (burnt > 0.01) {
            let bxz = in.world_xz - floor(in.world_xz / 256.0) * 256.0;
            let n1 = crater_noise(bxz * 0.9);
            let n2 = crater_noise(bxz * 7.3 + vec2<f32>(17.3, 5.1));
            // charcoal, with only a faint fine dusting of grey ash (large pale blotches read as
            // camouflage paint across a burnt field)
            var ash = mix(vec3<f32>(0.020, 0.018, 0.015), vec3<f32>(0.055, 0.052, 0.048), smoothstep(0.6, 0.9, n2) * 0.7);
            if (linear <= 0.5) { ash = ground_linear_to_srgb(ash); }
            let singed = mix(ash, rgb * 0.35, smoothstep(0.72, 0.95, n1) * 0.6);
            rgb = mix(rgb, singed, smoothstep(0.15, 0.6, burnt * (0.7 + 0.6 * n1)));
        }
        // GRASS-FIRE: where it is burning now, a thin ragged line of flame along the edges of the
        // burning band, and scattered embers inside it, crawling and flickering -- one continuous
        // front at any range, where the flames above it are a few dozen sprites and volumes at
        // most. Read from the far 1 m view (a 1 m soft edge, not the near view's 0.25 m steps)
        // through a domain warp of up to a metre, so the fire's 2 m cells do not show.
        let fxz = in.world_xz - floor(in.world_xz / 256.0) * 256.0;
        let warp = vec2<f32>(crater_noise(fxz * 0.6 + vec2<f32>(3.1, 7.7)), crater_noise(fxz * 0.6 + vec2<f32>(11.3, 1.9)));
        let fw = crater_material_view(CRATER_FAR, 1.0, in.world_xz + (warp - vec2<f32>(0.5)) * 2.2);
        let fire = fw.z * fw.w;
        if (fire > 0.01) {
            let ft = tp.time - floor(tp.time / 512.0) * 512.0;
            let f1 = crater_noise(fxz * 1.3 + vec2<f32>(ft * 0.35, -ft * 0.6));
            let f2 = crater_noise(fxz * 4.7 - vec2<f32>(ft * 1.3, ft * 0.9));
            let line = 1.0 - smoothstep(0.0, 0.22, abs(fire - 0.45 - 0.2 * (f1 - 0.5)));
            let embers = smoothstep(0.74, 0.9, crater_noise(fxz * 3.1 + vec2<f32>(ft * 0.12, 0.0)))
                * smoothstep(0.45, 0.9, fire);
            let heat = max(line * (0.5 + 0.5 * f2), embers * (0.2 + 0.25 * f2));
            // charred under the flames, glowing deep red through orange to yellow at the hottest
            rgb *= 1.0 - 0.6 * smoothstep(0.2, 0.8, fire);
            fire_glow = mix(vec3<f32>(1.0, 0.16, 0.02), vec3<f32>(1.0, 0.5, 0.12), f2 * heat) * heat;
        }
    }
#ifdef LAWN
    // LAWN (lawn/mod.rs, after SmartImposter): past the blade rings the grass is a parallax layer
    // marched here, in the slab of one blade height above the ground. A blade: its colour, normal
    // and AO replace the ground's; between blades: the ground, in their shade. Snow (below) still
    // covers it; mud ruts and crater soil keep it off.
    var lawn_shadow = 0.0;
    if (lawn_live != 0u && lawn_p.b.w > 0.5) {
        var ground_lin = rgb;
        if (linear <= 0.5) { ground_lin = srgb_to_linear(rgb); }
        let lawn_excl = clamp(mud_rut.mud + crater_mat.x * 1.5 + crater_mat.y, 0.0, 1.0);
        let lw = lawn_shade(in.world_xz, in.world_pos, geometric_n, min(length(dwx), length(dwy)), ground_lin,
                            in.clip.xy, lawn_excl);
        if (lw.live) {
            if (lw.blade) {
                // EVERON-LOOK: the lawn's blades are the grass blades' far twin: the same desaturation (gp_grass_desat)
                var lawn_rgb = gp_desat(lw.albedo, gp_grass_desat);
                if (linear <= 0.5) { lawn_rgb = ground_linear_to_srgb(lawn_rgb); }
                rgb = lawn_rgb;
                n = lw.n;
            }
            authored_ao = authored_ao * lw.ao;
            lawn_shadow = 1.0 - lw.sun;
        }
    }
#endif
    let world_y = sample_height(in.world_xz);
    let line_depth = snowline_depth(in.world_xz, world_y);
    let initial_soil_wet = soil_wet_amount(mud, tp.rain_wetness, snow_cover(in.world_xz, world_y));
    var soil_wet = initial_soil_wet;
    var rain_puddle = 0.0;
    if (tp.rain_wetness > 0.0) {
        rain_puddle = ground_puddle_mask(in.world_xz, puddle_footprint, tp.rain_wetness)
            * ground_puddle_land_factor(geometric_n.y, world_y, tp.sea_level,
                                       snow_cover(in.world_xz, world_y));
    }
    // VBS1R-THAW: the meltwater stands in the hollows the snow has left (the rain-flow window, fed by
    // the same meltwater, takes over inside its reach)
    if (tp.snow_meltwater > 0.0) {
        rain_puddle = max(rain_puddle, ground_puddle_mask(in.world_xz, puddle_footprint, tp.snow_meltwater)
            * ground_puddle_land_factor(geometric_n.y, world_y, tp.sea_level, snow_cover(in.world_xz, world_y)));
    }
    // RAIN-FLOW: inside the simulated window the puddles are the water that actually gathered
    // there, and a running film wets the ground it flows over; the noise mask stays outside it
    let rain_flow = rain_water_at(in.world_xz);
    if (rain_flow.z > 0.0) {
        let snowless = 1.0 - smoothstep(0.002, 0.02, snow_cover(in.world_xz, world_y));
        let pool = smoothstep(0.003, 0.012, rain_flow.x) * snowless;
        rain_puddle = mix(rain_puddle, pool, rain_flow.z);
        soil_wet = max(soil_wet, smoothstep(0.0002, 0.0015, rain_flow.x) * rain_flow.z * snowless);
    }
    var snow_glint_cover = 0.0;
    // (OFP-SNOW-EARTH lowers the snowline in tongues: up to two ranges below its start)
    let line_reach = ofp_rules(1u) && tp.snowline_height >= 0.0 && tp.snowline_range > 0.0
                  && world_y > tp.snowline_height - 2.0 * tp.snowline_range;
    if (snow.info.w > 0.0 || line_depth > 0.0 || line_reach) {
        let dry = smoothstep(tp.sea_level, tp.sea_level + 0.25, world_y);
        let snow_h = snow_cover(in.world_xz, world_y) * dry;
        var coverage = snow_surface_coverage(snow_h, geometric_n.y, 1.0);
        // OFP-SNOW-EARTH: the cover's look by aspect, patches and a noisy snowline (snow_h stays the pressed reference)
        var snow_hc = snow_h;
        if (ofp_rules(1u)) {
            let ss = snow_earth_shape(in.world_xz, world_y, geometric_n, snow_footprint, dry);
            snow_hc = ss.h;
            coverage = ss.cov;
        }
        // Compact against the deepest base present, so pressed altitude tracks
        // darken exactly like pressed deposit snow. Deposit-only is unchanged.
        // (VBS1R-THAW: against what the melt has left, or a thawing field would read as pressed)
        let snow_ref = max(max(snow.info.w * (1.0 - 0.22 * tp.snow_slush) - tp.snow_melt, min(snow.info.w, 0.02)), line_depth);
        let compacted = clamp(1.0 - snow_h / max(snow_ref, 0.001), 0.0, 1.0);
        var snow_rgb = snow_powder_albedo(vec3<f32>(in.world_xz.x, world_y, in.world_xz.y), snow_footprint, compacted);
        // wind-shaped snow: the hollows between drifts and ripples sit in their own shade and
        // look a little darker and bluer, the crests a touch brighter
        let wind_relief = snow_wind_relief(in.world_xz, snow_footprint);
        let relief = wind_relief.x;
        snow_rgb = snow_rgb * (1.0 + 0.035 * relief) * mix(vec3<f32>(1.0), vec3<f32>(0.90, 0.95, 1.02), max(-relief, 0.0) * 0.7);
#ifdef GROUND_PBR_SNOW
        // GROUND-PBR-SNOW: the photographed snow set wherever the cover lies (snow_pbr), toned to this snow
        let sp_n = snow_pbr_entry();
        var sp: SnowPbr;
        if (sp_n != 0u && coverage > 0.0) {
            let sp_abs = vec3<f32>(in.world_xz.x, world_y, in.world_xz.y);
            sp = snow_pbr(sp_n - 1u, sp_abs, in.world_pos, dwx_tex, dwy_tex, geometric_n, snow_rgb, compacted, snow_h);
            // the thin cover (a few centimetres, the ground showing through) and the pressed snow of tracks and
            // paths take the second set (snowthin) where it is bound
            let st_n = snow_thin_entry();
            let wt = max(1.0 - smoothstep(0.03, 0.10, snow_hc), smoothstep(0.35, 0.75, compacted));
            if (st_n != 0u && wt > 0.01) {
                let st = snow_pbr(st_n - 1u, sp_abs, in.world_pos, dwx_tex, dwy_tex, geometric_n, snow_rgb, 0.0, snow_h);
                sp = snow_pbr_mix(sp, st, wt);
            }
            snow_rgb = mix(snow_rgb, sp.albedo, sp.k);
        }
#endif
        // VBS1R-THAW: slush. Water fills the snow's pores: grey and darker, blue-grey where it is soaked
        // right through, more where it has been trodden; the melt leaves the winter's grime on top in
        // flecks; pressed and churned it is brown with the ground under it; meltwater stands in the
        // prints and ruts. Its gloss is the wet-soil coat below (soil_wet).
        var slush_water = 0.0;
        let sl = tp.snow_slush;
        if (sl > 0.001) {
            let swp = in.world_xz;
            let soak = clamp(sl * (0.70 + 0.60 * puddle_noise(swp / 1.25)) + compacted * 0.45 * sl, 0.0, 1.0);
            let wet_a = mix(vec3<f32>(0.68, 0.71, 0.73), vec3<f32>(0.46, 0.52, 0.56), smoothstep(0.55, 1.0, soak));
            snow_rgb = mix(snow_rgb, wet_a, soak);
            let grime = smoothstep(0.60, 0.82, puddle_noise(swp / 0.43) * 0.6 + puddle_noise(swp / 0.14 + vec2<f32>(3.0, 1.0)) * 0.4);
            snow_rgb = mix(snow_rgb, vec3<f32>(0.40, 0.37, 0.32), grime * 0.40 * sl);
            snow_rgb = mix(snow_rgb, vec3<f32>(0.36, 0.33, 0.28), compacted * 0.5 * sl);
            slush_water = smoothstep(0.30 + 0.30 * (1.0 - sl), 0.80, compacted + (puddle_noise(swp / 0.6) - 0.5) * 0.25)
                        * smoothstep(0.15, 0.60, sl);
            snow_rgb *= mix(1.0, 0.6, slush_water);
        }
        if (linear <= 0.5) { snow_rgb = ground_linear_to_srgb(snow_rgb); }
        rgb = mix(rgb, snow_rgb, coverage);
        if (sl > 0.001) {
            // wet, it shines; the ground the melt has just bared round it is sodden
            soil_wet = max(soil_wet, sl * (0.65 * coverage + 0.6 * (1.0 - coverage)));
            rain_puddle = max(rain_puddle, slush_water * coverage);
        }
        // BOOM-003: crystals glint on loose powder; a pressed track has lost them
        snow_glint_cover = coverage * (1.0 - 0.8 * compacted);
        authored_ao = mix(authored_ao, 1.0, coverage);
        n = normalize(mix(n, terrain_snow_normal(in.world_xz, world_y, geometric_n, snow_footprint, dry, wind_relief.yz), coverage));
#ifdef GROUND_PBR_SNOW
        // the set's relief, AO, roughness and parallax self-shadow, by the cover
        if (sp.k > 0.0) {
            n = normalize(n - vec3<f32>(sp.slope.x, 0.0, sp.slope.y) * (sp.k * coverage));
            authored_ao = mix(authored_ao, mix(1.0, sp.ao, sp.k), coverage);
            gp_rough = mix(gp_rough, mix(1.0, sp.rough, sp.k), coverage);
            gp_shadow = max(gp_shadow, sp.shadow * sp.k * coverage);
        }
#endif
        // BOOM-004: bullet tracks, ray-traced (snow_bullet_tracks). Only within 60 m: beyond that
        // a 5 cm opening is a fraction of a pixel.
        if (dot(in.world_pos, in.world_pos) < 3600.0) {
            let sun_dir = -frame.sun_dir_world.xyz;
            let track = snow_bullet_tracks(in.world_pos + frame.cam_pos.xyz, normalize(in.world_pos), snow_footprint, sun_dir);
            if (track.open + track.rim > 0.0) {
                var trackRgb = track.albedo;
                if (linear <= 0.5) { trackRgb = ground_linear_to_srgb(trackRgb); }
                rgb = mix(rgb, trackRgb, track.open * coverage);
                n = normalize(mix(n, track.normal, track.open * coverage));
                n = normalize(n + vec3<f32>(track.slope.x, 0.0, track.slope.y) * 0.8 * coverage * (1.0 - track.open));
                snow_glint_cover *= 1.0 - min(track.open * 2.0 + track.rim * 0.5, 1.0);
            }
        }
    }
    if (cost_stage == 2u) { return vec4<f32>(rgb * (0.5 + 0.5 * n.y) * authored_ao + vec3<f32>(soil_wet * 0.01), 1.0); }

    // Combined sun shadow: CSM (objects + near contact) and the long-range
    // heightfield mask (terrain-on-terrain) compose by max() â€” whichever occludes
    // the sun more wins. Both fade out with fog. The mask stores, per column, the
    // world height below which that column is terrain-shadowed (.r = ceiling,
    // .g = penumbra half-width in metres, .b = strength), so a point is shadowed by
    // how far its world height sits below the ceiling. Its grid is `scale`x the
    // heightmap (sharper edges): sample in mask-texel space (world -> heightfield
    // texel -> * scale), landing on texel centres at (coord + 0.5)/dims.
    let shadow_dist = length(in.world_pos);
    let csm_lod = select(select(0u, 1u, far_shadow_budget > 0.0 && shadow_dist > far_shadow_budget), 2u,
                         far_shadow_tent > 0.0 && shadow_dist > far_shadow_tent);
#ifdef RT_SHADOW
    let csm_s = rt_auth_terrain(in.clip.xy, shadow_strength_lod(in.world_pos, n, in.fog, dwx, dwy, csm_lod));
#else
    let csm_s = shadow_strength_lod(in.world_pos, n, in.fog, dwx, dwy, csm_lod);
#endif
    let mask_dims = vec2<f32>(textureDimensions(shadow_mask));
    let mask_scale = mask_dims / vec2<f32>(f32(tp.hm_width), f32(tp.hm_height));
    let mask_coord = (in.world_xz - tp.world_origin) / tp.terrain_grid * mask_scale;
    let mask_uv = (mask_coord + vec2<f32>(0.5)) / mask_dims;
    let sm = textureSampleLevel(shadow_mask, shadow_mask_samp, mask_uv, 0.0);
    // Fine-surface world height for the shadow test, sampled from the heightmap at this
    // fragment rather than the interpolated mesh height. The mask's ceiling (sm.r) is
    // baked from the full-resolution heightfield, but in.world_pos.y sags toward the
    // coarse lattice at distant LODs; testing that mismatched height drops whole patches
    // below the ceiling and flashes tile-sized shadow blobs several km out. Sampling the
    // fine surface makes the test LOD/morph-independent, the same independence the
    // per-fragment normal above relies on (shared with the snow cover above, so
    // no extra heightmap tap).
    // (world_y was sampled once above for the snow cover; reused here.)
    let lit = smoothstep(sm.r - sm.g, sm.r + sm.g + 1e-3, world_y);
    let terrain_s = clamp(sm.b * (1.0 - lit), 0.0, 1.0) * in.fog;
#ifdef SSS_BEND_TERRAIN
    let terrain_sss = sss_bend_occ(in.clip.xy);
#else
    let terrain_sss = 0.0;
#endif
#ifdef GROUND_PBR
#ifdef GROUND_POM_ALL
    gp_shadow = max(gp_shadow, ofp_rel_sh * (1.0 - clamp(ofp_cover, 0.0, 1.0)));
#endif
    var shadow = max(max(max(max(csm_s, terrain_s), canopy_sun_shadow(vec3<f32>(in.world_xz.x, world_y, in.world_xz.y))), gp_shadow), terrain_sss);
#else
    var shadow = max(max(max(csm_s, terrain_s), canopy_sun_shadow(vec3<f32>(in.world_xz.x, world_y, in.world_xz.y))), terrain_sss);
#endif
#ifdef A3_GROUND_POM
    shadow = max(shadow, a3_pom_sh); // A3-GROUND-POM: the authored relief's self-shadow (direct light only)
#endif
#ifdef LAWN
    shadow = max(shadow, lawn_shadow); // LAWN: the blades between the pixel and the sun
#endif
    if (cost_stage == 3u) { return vec4<f32>(rgb * (0.5 + 0.5 * n.y) * authored_ao * (1.0 - 0.5 * shadow) + vec3<f32>(soil_wet * 0.01), 1.0); }

    // Coast wet band: near-flat terrain around the (swash-moved) sea level reads as damp sand â€”
    // darker albedo â€” strongest at the waterline, fading out over wet_height metres. Keyed on
    // the SAME sea level + swash the water uses, so the wet line registers with the water's edge.
    // Slope-gated by n.y so cliffs/steep coast stay dry. Cosmetic; zero gameplay impact.
    let sea_ref = tp.sea_level + sin(6.2831853 * tp.time * tp.swash_speed) * tp.swash_amp;
    let above_sea = world_y - sea_ref;
    let flat = smoothstep(0.55, 0.85, n.y);
    var wet = flat * (1.0 - smoothstep(0.0, tp.wet_height, above_sea));
    // TW-WATER W3b: in Tidewater mode, Tidewater's wetness instead (see TwWet above). The lace
    // footprint is needed only in the Tidewater branch. This UBO selector is uniform,
    // so the derivatives stay in uniform control flow without normal Current OP work.
    if (tww.p.x > 0.5 && !cost_skips(4096u)) {
        let tw_fp = length(fwidth(in.world_xz)) / TW_LACE_TILE * f32(TW_LACE_N);
        let h = world_y - tww.p.y;
        var sim = vec4<f32>(0.0);
        var inside = 0.0;
        if (h < 3.5 && h > -8.0) {
            let pick = tw_sim_pick(in.world_xz);
            inside = pick.y;
            if (inside > 0.0) { sim = tw_sim_state_at(in.world_xz, i32(pick.x)) * inside; }
        }
        // outside the simulated regions: Tidewater's static damp band
        // (OP, 2026-10-13) 0.8 m, not Tidewater's 0.45, and kept at 3/4 inside the simulated regions
        // instead of switched off there: OFP's beaches are steeper than Tidewater's, and the sand the
        // last waves and the tide left wet read as a hairline at the water's edge (owner, after the
        // swash fix: the wet band too narrow)
        // ... and measured in metres INLAND, not only of height: OFP's shore face rises steeply at the
        // water and flattens into the beach (a 12.5 m grid smooths one into the other), so any height
        // band was a hairline on the face (debug tint, 2026-10-13). The ground 2.5 m and 5 m downhill:
        // where it is under water, this sand is that close to the waterline.
        var band = smoothstep(0.8, 0.05, h);
        if (h < 3.0 && h > -0.2) {
            let down = normalize(geometric_n.xz + vec2<f32>(1e-5, 0.0));
            let h25 = sample_height(in.world_xz + down * 2.5) - tww.p.y;
            let h50 = sample_height(in.world_xz + down * 5.0) - tww.p.y;
            band = max(band, max(smoothstep(0.3, -0.1, h25), smoothstep(0.3, -0.1, h50) * 0.7));
        }
        // (Tidewater's landW: the seabed below the waterline is not the wet beach)
        let land = 1.0 - smoothstep(0.12, -0.6, h);
        let tw_wet = max(sim.y, band * (1.0 - inside * 0.25)) * flat * land;
        // Tidewater Terrain.js: wet sand is darker (wetDarken 0.58), a little more saturated and
        // a touch cooler
        let wet_c = rgb * 0.5; // (Tidewater 0.58; OFP's pale coral sand read barely damp at it)
        let lum = dot(wet_c, vec3<f32>(0.2126, 0.7152, 0.0722));
        let wet_albedo = mix(vec3<f32>(lum), wet_c, 1.15) * vec3<f32>(0.97, 0.98, 1.0);
        rgb = mix(rgb, wet_albedo, tw_wet);
        // foam stranded on the sand, lacy and popping (ShoreSim.sandFoam)
        let residue = tw_sand_foam(in.world_xz, sim, tw_fp) * flat * land;
        var foam_c = vec3<f32>(0.748414, 0.787412, 0.787412); // Tidewater srgb(0.88, 0.9, 0.9), linear
        if (linear <= 0.5) { foam_c = vec3<f32>(0.88, 0.9, 0.9); }
        rgb = mix(rgb, foam_c, residue);
        wet = 0.0;
    }
    rgb *= mix(1.0, tp.wet_darken, wet);

    // A shadow removes the direct sun (the N.L diffuse term); sky ambient and the
    // local point/spot lamps survive, so shadowed terrain settles to the ambient
    // tone rather than going black. This is why the darkening reads as a soft cast
    // shadow and never collapses to pure black when CSM's darkness constant is 0
    // (shadow maps disabled). Terrain has no material, so local lights modulate white.
    let cos_fi = max(dot(n, -frame.sun_dir_world.xyz), 0.0);
    var sun_diffuse = frame.sun_diffuse.rgb * fog_sun_reach(in.world_pos);
    if (cost_skips(1024u)) { sun_diffuse = frame.sun_diffuse.rgb; }
    var sun_ambient = frame.sun_ambient.rgb;
    var fog_color = frame.fog_color.rgb;
    // sun_diffuse.w = 1: sky-based lighting, sun/ambient are already physical linear radiance
    // (atmosphere-derived), so don't sRGB-decode them (that path only applies to legacy gamma sun).
    let sky_lit = frame.sun_diffuse.w > 0.5;
    if (linear > 0.5) {
        if (!sky_lit) {
            sun_diffuse = srgb_to_linear(sun_diffuse);
            sun_ambient = srgb_to_linear(sun_ambient);
        }
        fog_color = srgb_to_linear(fog_color);
    }
    // Sky-based lighting: replace the flat ambient with DIRECTIONAL sky irradiance (SH-9 env
    // projection, per surface normal), scaled by the skyAmbient knob in sun_ambient.w.
    if (sky_lit) {
        // Directional ambient (Stage 2): sky sampled along the bent normal â€” the average open
        // direction â€” rather than the surface normal, so a slope beside an occluder picks up
        // light from where it can actually see sky. Returns `n` when the path is off.
        var amb_n = n;
        if (!cost_skips(1u)) {
            amb_n = interior_sky_ambient_normal(
                in.world_pos + frame.cam_pos.xyz,
                gtao_bent_normal_world(in.clip.xy, n),
            );
        }
        sun_ambient = sky_irradiance(amb_n) * frame.sun_ambient.w;
        if (cost_skips(2u)) { sun_ambient = frame.sun_ambient.rgb * frame.sun_ambient.w; }
    }
    // Ambient occlusion: scale the ambient (directional SH or legacy flat) by how much sky this
    // point can see. Orthogonal to `shadow`, which removes the DIRECT sun. The two terms MULTIPLY
    // because they occlude independently and at disjoint scales (plan Â§6): sky-visibility is the
    // baked km-scale column factor that darkens valleys and cliff-bases, GTAO the screen-space
    // near/mid term that resolves local folds and object contact. Each returns 1 when off.
    //
    // Interior sky visibility joins them as a third independent occluder. Terrain is deliberately
    // absent from that MAP (a hillside is not a roof), but it must still RECEIVE the term: the
    // floor of a shed, a barrack or an archway is terrain, and leaving it at full sky ambient
    // while the walls around it darkened would look worse than not having the feature.
    //
    // The authored surfaces' own normal map joins them as a FOURTH occluder, at a scale none of
    // the three can resolve (their smallest feature is a depth-buffer pixel; a crevice in a
    // normal map has no depth at all). Same term, same derivation and the same never-brightens /
    // exactly-1-on-a-flat-map guarantees as the object path â€” frame::normal_map_cavity â€” because
    // the dawn ground is flat for exactly the reason a dawn wall is: with the sun's N.L gone,
    // nothing left in the frame was a function of the per-pixel normal at better than ~2 m.
    // `geometric_n` is the heightfield's central difference and `n` the surface-normal-mapped
    // result, which is precisely the (macro, micro) pair the term is defined on; at an unauthored
    // or fully faded-out cell they are the same vector and this is exactly 1.0.
    //
    // Dry terrain gets NO sky specular, and that is a judgement rather than an omission: the term is
    // scaled by the material's gloss and terrain has no material at all, so ground would take the
    // bare 4% dielectric reallocation â€” an invisible result for a per-pixel reflect() plus a
    // second SH evaluation on the single most fill-heavy surface in the frame.
    let local_sky_visibility = interior_sky_ao(in.world_pos + frame.cam_pos.xyz, n);
    let local_sky_vis = select(local_sky_visibility, 1.0, cost_skips(4u));
    var diagnostic_rain = vec3<f32>(0.0);
    let procedural_film = rain_puddle;
    if (rain_puddle > 0.0 || soil_wet > 0.0) {
        // Zenith geometry gates vertical rain independently of diffuse sky light
        // entering through windows or around a canopy. Only wet eligible puddle
        // pixels pay this one-layer query. Missing map coverage remains unproven.
        let rain_reach = interior_rain_reach(in.world_pos + frame.cam_pos.xyz);
        // Unknown physical coverage cannot prove an exposed ground surface.
        let rain_coverage = interior_rain_coverage(in.world_pos + frame.cam_pos.xyz);
        let rain_proof = ground_puddle_rain_factor(rain_reach, rain_coverage);
        diagnostic_rain = vec3<f32>(rain_coverage, rain_reach, rain_proof);
        rain_puddle *= rain_proof;
        soil_wet *= rain_proof;
    }
    // Proven wet soil absorbs through the authored substrate and uses the
    // rough moist-soil coat below. Keep the smooth film on the hard fraction.
    // Water squeezed into a rut keeps it wet after the rain has stopped.
    // Rut wetness is rough wet soil, not standing water: at a distance (grazing
    // view, high Fresnel) it must not turn into a sky mirror.
    soil_wet = max(soil_wet, mud_rut.wet * (1.0 - 0.65 * smoothstep(15.0, 45.0, mud_view_dist)) * (1.0 - mud_dryness()));
    let wet_surface = soil_wet_surface(mud, soil_wet, rain_puddle);
    // Render-only classification after actual source/snow/rain admission and
    // film partition. Water overlay stays present and marks its own survivors.
    let wet_debug = wet_soil_debug_mode();
    if (wet_debug == 1u) { return vec4<f32>(mud, initial_soil_wet, tp.rain_wetness, 1.0); }
    if (wet_debug == 2u) { return vec4<f32>(diagnostic_rain, 1.0); }
    if (wet_debug == 3u) { return vec4<f32>(soil_wet, wet_surface.y, procedural_film, 1.0); }
    if (wet_debug == 4u) { return vec4<f32>(0.08, 0.08, 0.08, 1.0); }
    rain_puddle = wet_surface.y;
    rgb *= wet_surface.x;
#ifdef RAIN_WET_SURFACES
    // RAIN-WET (WGR_RAIN_WET_SURFACES): the hard ground -- grass, rock, gravel, paving: all that is not the soft
    // soil soil_wet already soaks -- darkens as the rain soaks it too (rain_wet.wgsl, after Lagarde's porosity
    // model), from the same accumulated wetness, so it darkens in the rain and dries after it.
    if (wet_ground != 0u && tp.rain_wetness > 0.0) {
        let hard_wet = smoothstep(0.03, 0.6, tp.rain_wetness) * (1.0 - clamp(mud, 0.0, 1.0)) * (1.0 - rain_puddle)
            * rain_wet_reach(in.world_pos + frame.cam_pos.xyz)
            * (1.0 - smoothstep(0.002, 0.02, snow_cover(in.world_xz, world_y)));
        rgb *= rain_wet_darkening(0.5, hard_wet);
    }
#endif
    // Water standing in mud ruts: murky (darker underneath, a little less mirror
    // than clean rain water) and near only -- far off it would read as the shiny
    // strips the far ruts were cured of.
    let rut_water = mud_rut.water * (1.0 - smoothstep(28.0, 40.0, mud_view_dist));
    if (rut_water > 0.0) {
        rgb *= mix(1.0, 0.7, rut_water);
        rain_puddle = max(rain_puddle, rut_water * 0.85);
    }
    // PERF-TERRAIN-DRY (2026-11-07): the dry twin is drawn only when wetness and puddles are exactly 0
    // (Terrain::dry_now: cosmetic rain <= 0.03 makes soil_wet_amount's and ground_puddle_mask's
    // smoothsteps 0, no rain-flow window, no rut). Saying so as constants lets the compiler drop the
    // wet-soil and puddle shading below, which a runtime 0 could not: on an Intel Iris Xe those
    // untaken branches cost the whole shader its occupancy. No pixel changes.
    if (wet_ground == 0u) { soil_wet = 0.0; rain_puddle = 0.0; }
    let amb_sky_vis = select(sky_vis_ao(in.world_xz), 1.0, cost_skips(16u));
    let amb_canopy = select(canopy_sky_ao(vec3<f32>(in.world_xz.x, world_y, in.world_xz.y)), 1.0, cost_skips(8u));
    let amb_gtao = select(gtao_ao(in.clip.xy), 1.0, cost_skips(32u));
    if (cost_skips(64u)) {
        sun_ambient *= amb_sky_vis * amb_canopy * amb_gtao * local_sky_vis * authored_ao;
    } else {
        sun_ambient *= amb_sky_vis * amb_canopy * amb_gtao * local_sky_vis
            * normal_map_cavity(geometric_n, n) * authored_ao;
    }
    let cloud_sun = select(cloud_sun_shadow(in.world_xz), 1.0, cost_skips(128u));
    // CLD-020: cloud transmittance dims the DIRECT term only, leaving sky ambient intact, so
    // ground under a cloud settles toward ambient rather than toward black.
#ifdef EON_DIFFUSE
    // EON rough diffuse: ground is as rough as surfaces get (r = 1).
    let eon_v = normalize(-in.world_pos);
#ifdef GROUND_PBR
    var eon = eon_lambert_scale(rgb, gp_rough, cos_fi, dot(n, eon_v), dot(-frame.sun_dir_world.xyz, eon_v));
#else
    var eon = eon_lambert_scale(rgb, 1.0, cos_fi, dot(n, eon_v), dot(-frame.sun_dir_world.xyz, eon_v));
#endif
    if (cost_skips(2048u)) { eon = vec3<f32>(1.0); }
    let sun_raw = sun_diffuse * eon * cos_fi * (1.0 - shadow) * cloud_sun + sun_ambient;
#else
    let sun_raw = sun_diffuse * cos_fi * (1.0 - shadow) * cloud_sun + sun_ambient;
#endif
    // HDR keeps radiance uncapped into the float target; LDR saturates like GL33.
    let sun = select(min(sun_raw, vec3<f32>(1.0)), sun_raw, linear > 0.5);
    var local = lights_contrib(in.world_pos, n, vec3<f32>(1.0), vec3<f32>(1.0), linear);
    if (cost_skips(256u)) { local = vec3<f32>(0.0); }
    let light_sum = sun + local;
#ifdef GGX_GROUND_ALL
    let gx_albedo = rgb;
#endif
    rgb *= select(clamp(light_sum, vec3<f32>(0.0), vec3<f32>(1.0)), max(light_sum, vec3<f32>(0.0)), linear > 0.5);
#ifdef GGX_GROUND
    // GGX-ALL ground (WGR_GGX_ALL=1, WGR_GGX_GROUND=0 off): the photographed set's own roughness (ARH G) and AO
    // (ARH R) now reach a specular too, not only EON's diffuse: a dry GGX sun lobe at F0 0.04, with the same
    // height-correlated Smith visibility and multiple-scattering compensation as the objects (shading.wgsl
    // reflect_ggx / reflect_energy_comp), Lagarde's specular occlusion from the set's AO, and the shadow / cloud /
    // interior terms the diffuse sun takes. Where the soil is wet its own coat (ground_wet.wgsl) takes over.
    var gx_rough = 1.0;
    var gx_floor = 0.9;
    var gx_gain = 1.0;
    var gx_pbr = 0.0;
    var gx_wet_r = 0.0; // debug view: how much of this pixel is a photographed GROUND-PBR set
#ifdef GROUND_PBR
    gx_rough = gp_rough;
    gx_pbr = 1.0 - gp_rough; // non-zero wherever a set wrote its roughness
#endif
#ifdef GGX_GROUND_ALL
    // GGX-GROUND-ALL: ground without a roughness map takes its albedo class's (not under snow, which has its own
    // set above, and faded out past the near ground where the sun's forward lobe over a whole field was the
    // beige-wash risk)
    {
        var gc = ground_class_rough(gx_albedo);
        let gc_k = (1.0 - clamp(snow_glint_cover * 4.0, 0.0, 1.0))
                 * (1.0 - smoothstep(1500.0, 4000.0, length(in.world_pos)));
#ifdef OFP_GROUND_ARH
        // OFP-GROUND-PBR: where the retail layer carries its derived ARH, that roughness -- per texel: grass ~0.95,
        // soil ~0.86, mud, ruts and stone down to ~0.6 -- replaces the albedo class AND its 0.9 floor, so the sun
        // lobe follows what the ground is. Under a photographed GROUND-PBR set it lowers the floor only (the set's
        // own roughness stays), so OFP's mud patches and stony ground glint through the photo.
        if (ofp_arh.y > 0.001) {
            let r_ofp = ofp_arh.x / ofp_arh.y;
            let w_ofp = clamp(ofp_arh.y, 0.0, 1.0);
            gc = vec2<f32>(mix(gc.x, r_ofp, w_ofp), mix(gc.y, min(r_ofp, 0.9), w_ofp));
            if (gx_rough <= 0.999) {
                gx_floor = mix(gx_floor, min(r_ofp, 0.9), w_ofp * gc_k);
            }
        }
#endif
        if (gx_rough > 0.999) {
            gx_rough = mix(1.0, gc.x, gc_k);
            gx_floor = mix(0.9, gc.y, gc_k);
        }
        // WGR_GGX_GROUND_ALL_GAIN (percent, default 500; owner 2026-11-27) and the dev panel's live test act on
        // ALL ground, the near photographed GROUND-PBR sets too: limited to the derived ground, the near field
        // (where the PBR sets cover it) showed nothing and only distant slopes glinted (owner, 2026-11-27)
        let gx_live = select(f32(#{GGX_GROUND_ALL_GAIN}) * 0.01, tww.gloss.x, tww.gloss.x > 0.0);
        gx_gain = mix(1.0, gx_live, gc_k);
        // Ground roughness: the dev panel's live value, else the build default WGR_GGX_GROUND_ALL_ROUGH (percent,
        // default 30; owner 2026-11-27: the class roughness ~0.9 left the ground flat, 0.3 is the look he chose).
        // It replaces the ground's own roughness AND the floor; 0 = the albedo class and the 0.9 floor as before.
        let gx_r_live = select(f32(#{GGX_GROUND_ALL_ROUGH}) * 0.001, tww.gloss.y, tww.gloss.y > 0.0);
        if (gx_r_live > 0.0) {
            gx_rough = mix(1.0, gx_r_live, gc_k);
            gx_floor = gx_r_live;
        }
        // Wet ground is smoother: roughness and floor move toward WGR_GGX_GROUND_WET_ROUGH (permille, default 150;
        // dev panel live value) with the soil's wetness, and the lobe keeps its weight instead of fading out as the
        // soil wets (owner 2026-11-27: wet ground more reflective). 0 = the dry lobe fades with wetness as before.
        gx_wet_r = select(f32(#{GGX_GROUND_WET_ROUGH}) * 0.001, tww.gloss.w, tww.gloss.w > 0.0);
        if (gx_wet_r > 0.0) {
            let wk = clamp(soil_wet, 0.0, 1.0) * gc_k;
            gx_rough = mix(gx_rough, gx_wet_r, wk);
            gx_floor = mix(gx_floor, gx_wet_r, wk);
        }
    }
#endif
    if (linear > 0.5 && gx_rough < 0.999 && !cost_skips(2048u)) {
        let gv = normalize(-in.world_pos);
        let gl = -frame.sun_dir_world.xyz;
        let g_ndl = dot(n, gl);
        if (g_ndl > 0.0) {
            let gh = normalize(gv + gl);
            let g_ndv = clamp(dot(n, gv), 1e-4, 1.0);
            let g_ndh = clamp(dot(n, gh), 0.0, 1.0);
            let g_vdh = clamp(dot(gv, gh), 0.0, 1.0);
            // Ground is rough at the scale a pixel sees: clods, blades and pebbles shadow and mask each other far
            // more than one microfacet plane does, so the photo's roughness (often 0.4-0.7 for its flat scan) is
            // floored at 0.9 and the lobe takes a meso shadowing-masking term (both cosines at grazing). Organic
            // ground reflects ~2 % (F0 0.02). Against the light the first arm gave a forward peak four times the
            // diffuse -- the whole field read as washed-out beige (A/B 2026-11-25); this keeps a sheen.
            let g_r = clamp(max(gx_rough, gx_floor), 0.002, 1.0);
            let g_a2 = g_r * g_r * g_r * g_r;
            let g_dd = g_ndh * g_ndh * (g_a2 - 1.0) + 1.0;
            let g_d = g_a2 / (3.14159265 * g_dd * g_dd);
            let g_vis = 0.5 / max(g_ndl * sqrt(g_ndv * g_ndv * (1.0 - g_a2) + g_a2)
                                 + g_ndv * sqrt(g_ndl * g_ndl * (1.0 - g_a2) + g_a2), 1e-5);
            let g_c = 1.0 - g_vdh;
            let g_f = 0.02 + 0.98 * (g_c * g_c * g_c * g_c * g_c);
            // Karis' analytic E_ss (shading.wgsl reflect_dfg_ess): 1 + F0 (1 / E_ss - 1)
            let g_rr = vec4<f32>(-1.0, -0.0275, -0.572, 0.022) * g_r + vec4<f32>(1.0, 0.0425, 1.04, -0.04);
            let g_a004 = min(g_rr.x * g_rr.x, exp2(-9.28 * g_ndv)) * g_rr.x + g_rr.y;
            let g_ab = vec2<f32>(-1.04, 1.04) * g_a004 + g_rr.zw;
            let g_ess = clamp(g_ab.x + g_ab.y, 0.05, 1.0);
            let g_comp = 1.0 + 0.02 * (1.0 / g_ess - 1.0);
            let g_meso = clamp(4.0 * g_ndl * g_ndv, 0.0, 1.0);
            let g_ao = clamp(authored_ao, 0.0, 1.0);
            let g_so = clamp(pow(g_ndv + g_ao, exp2(-16.0 * g_r - 1.0)) - 1.0 + g_ao, 0.0, 1.0);
            let g_dry = select(1.0 - clamp(soil_wet, 0.0, 1.0), 1.0, gx_wet_r > 0.0);
            let g_lit = (1.0 - shadow) * cloud_sun * local_sky_vis;
            // energy: what the specular reflects at this angle the diffuse does not also scatter
            rgb = rgb * (1.0 - min(g_f * g_dry * g_lit * 0.5 * gx_gain, 0.5))
                + sun_diffuse * (g_d * g_vis * g_f * g_comp * g_ndl * g_meso) * g_so * g_dry * g_lit * gx_gain
#ifdef GGX_GROUND_ALL_PROOF
                  * 25.0 // WGR_GGX_GROUND_ALL_PROOF=1: x25, to see WHERE the lobe lands (a debug view, never a look)
#endif
                ;
        }
    }
#endif
    // GROUND-GLOSS DEBUG VIEW (dev panel "Ground gloss debug view", or WGR_GROUND_GLOSS_LIVE="gain,rough,1"):
    // R = the gloss lobe runs here (HDR and roughness < 1), G = sunlit share (shadow x cloud x interior),
    // B = a photographed GROUND-PBR set covers it. Magenta = the non-HDR path, where the lobe never runs.
    // Black = no lobe and in shadow: nothing can glint there.
    if (tww.gloss.z > 0.5) {
        if (linear < 0.5) { return vec4<f32>(1.0, 0.0, 1.0, 1.0); }
        var dbg_on = 0.0;
#ifdef GGX_GROUND
        dbg_on = select(0.0, 1.0, gx_rough < 0.999);
        let dbg_lit = (1.0 - shadow) * cloud_sun * local_sky_vis;
        return vec4<f32>(dbg_on, clamp(dbg_lit, 0.0, 1.0) * 0.8, clamp(gx_pbr * 4.0, 0.0, 1.0), 1.0);
#else
        return vec4<f32>(0.0, 0.0, 0.0, 1.0);
#endif
    }
    if (cost_stage == 4u) { return vec4<f32>(rgb + vec3<f32>(soil_wet * 0.01), 1.0); }
    if (cost_skips(8192u)) { soil_wet = 0.0; rain_puddle = 0.0; }
    if (cost_skips(16384u)) { snow_glint_cover = 0.0; }
    if (cost_skips(65536u)) { fire_glow = vec3<f32>(0.0); }
    if (soil_wet > 0.0) {
        let view = normalize(-in.world_pos);
        // (2026-10-14) Wet mud is not an even film: water stands in its small hollows and the
        // rest is dark, damp and dull. One coat over the whole field read as milky (owner). So the
        // glossy share is patchy (two noise octaves, ~0.5 m and ~0.2 m, spreading as it wets) and
        // the film is bumpy at mud scale, so the sky breaks into glints. The bump fades with the
        // pixel footprint; never the authored albedo grain or its fine normal map.
        let cov_field = puddle_noise(in.world_xz / 0.55) * 0.65 + puddle_noise(in.world_xz / 0.17) * 0.35;
        let cov = smoothstep(mix(0.66, 0.46, soil_wet), mix(0.78, 0.58, soil_wet), cov_field);
        let coat = soil_wet * (1.0 - rain_puddle) * mix(0.18, 1.0, cov);
        let be = 0.02;
        let bump = vec2<f32>(
            puddle_noise((in.world_xz + vec2<f32>(be, 0.0)) / 0.23) - puddle_noise((in.world_xz - vec2<f32>(be, 0.0)) / 0.23),
            puddle_noise((in.world_xz + vec2<f32>(0.0, be)) / 0.23) - puddle_noise((in.world_xz - vec2<f32>(0.0, be)) / 0.23))
            / (2.0 * be) * 0.014 * (1.0 - smoothstep(0.04, 0.25, moist_normal_variation));
        let moist_n = normalize(geometric_n + vec3<f32>(-bump.x, 0.0, -bump.y));
        let fresnel = soil_wet_fresnel(dot(moist_n, view));
        var reflected = sun_ambient;
        if (sky_lit) {
            // A wet soil coat reflects directional sky radiance. Diffuse SH
            // irradiance here washes the soil into a pale, cloudless coating.
            let samples = soil_wet_environment_samples(view, moist_n,
                coat, moist_normal_variation);
            let sky_scale = frame.sun_ambient.w * sky_vis_ao(in.world_xz) * local_sky_vis;
            var rough_reflected = vec3<f32>(0.0);
            var reflection_weight = 0.0;
            for (var i=0u; i<8u; i+=1u) {
                if (samples[i].w > 0.0) {
                    let sky_reflected = ground_sky_reflection(samples[i].xyz) * sky_scale;
                    // Every direction respects the same existing local plane;
                    // diffuse-ground fallback is approximate, never an SSR hit.
                    rough_reflected += soil_wet_ground_reflection(sky_reflected, rgb,
                        dot(samples[i].xyz, ground_normals.broad), moist_cone_horizon_width) * samples[i].w;
                    reflection_weight += samples[i].w;
                }
            }
            // Back-facing/no-sample geometry has no available reflected sky.
            reflected = select(rgb, rough_reflected, reflection_weight > 0.0);
        }
        let half_vector = normalize(view - frame.sun_dir_world.xyz + vec3<f32>(0.0, 1e-4, 0.0));
        rgb = mix(rgb, rgb * (1.0 - fresnel) + reflected * fresnel, coat * terrain_wet_shine);
        // Direct GGX already contains dielectric Fresnel; add after the sky mix.
        // Only the admitted moist fraction smooths its broad slope width;
        // geometric derivatives still widen it at unresolved pixel footprints.
        let solar_visibility = (1.0 - shadow) * cloud_sun
            * local_sky_vis;
        let solar_coat = soil_wet_sun_specular(
            clamp(dot(moist_n, view), 0.0, 1.0),
            clamp(dot(moist_n, -frame.sun_dir_world.xyz), 0.0, 1.0),
            clamp(dot(moist_n, half_vector), 0.0, 1.0),
            clamp(dot(view, half_vector), 0.0, 1.0),
            moist_normal_variation, coat, solar_visibility);
        rgb += sun_diffuse * 3.14159265359 * solar_coat * terrain_wet_shine;
    }
    if (rain_puddle > 0.0) {
        // Reflect actual directional sky/cloud radiance. Diffuse SH erased
        // cloud contrast and made these wet patches read as a pale paint film.
        let view = normalize(-in.world_pos);
        let water_n = ground_puddle_ripple_normal(in.world_xz, tp.time, tp.rain_strength, puddle_footprint);
        let grazing = 1.0 - clamp(dot(water_n, view), 0.0, 1.0);
        let fresnel = 0.02 + 0.98 * pow(grazing, 5.0);
        var reflected = sun_ambient;
        if (sky_lit) {
            reflected = ground_sky_reflection(reflect(-view, water_n)) * frame.sun_ambient.w
                * sky_vis_ao(in.world_xz) * local_sky_vis;
        }
        let half_vector = normalize(view - frame.sun_dir_world.xyz + vec3<f32>(0.0, 1e-4, 0.0));
        let sun_lobe = pow(max(dot(water_n, half_vector), 0.0), 96.0);
        reflected += sun_diffuse * sun_lobe * (1.0 - shadow) * cloud_sun
            * local_sky_vis;
        // Raw roof admission above suppresses both the film and its reflected sky.
        rgb = mix(rgb, rgb * (1.0 - fresnel) + reflected * fresnel, rain_puddle * terrain_wet_shine);
    }

    // BOOM-003: ice glitter -- only where the sun actually reaches the snow
    if (snow_glint_cover > 0.0) {
        let glint = snow_glitter(in.world_xz, normalize(-in.world_pos), -frame.sun_dir_world.xyz, snow_footprint);
        if (max(glint.x, max(glint.y, glint.z)) > 0.0) {
            rgb += sun_diffuse * glint * snow_glint_cover * (1.0 - shadow) * cloud_sun
                * local_sky_vis;
        }
    }

    // Debug: output the contrast-shaped sky-view factor as greyscale (unfogged) to inspect/tune the
    // mask â€” responds to radius/azimuths/downsample/contrast.
    if (sky_vis_debug_on() > 0.5 && !cost_skips(32768u)) {
        return vec4<f32>(vec3<f32>(sky_vis_debug_value(in.world_xz)), 1.0);
    }

    // Debug: the raw screen-space AO buffer as greyscale (unfogged), for tuning radius/strength/
    // slices/steps/blur against the buffer itself rather than through the lit result.
    if (gtao_debug_on() > 0.5 && !cost_skips(32768u)) {
        return vec4<f32>(gtao_debug_colour(in.clip.xy, n), 1.0);
    }

    // Debug: the interior sky-reach factor as greyscale (unfogged). Terrain and objects switch
    // together so the whole opaque scene shows the same buffer.
    if (interior_sky_debug_on() > 0.5 && !cost_skips(32768u)) {
        return vec4<f32>(vec3<f32>(interior_sky_reach(in.world_pos + frame.cam_pos.xyz)), 1.0);
    }

    // GRASS-FIRE: the front's glow is light of its own: bright against the night, and still
    // reading against a sunlit field (scaled up with the daylight, as the eye adapts down)
    if (fire_glow.x > 0.0) {
        let daylight = dot(sun_diffuse + sun_ambient, vec3<f32>(0.2126, 0.7152, 0.0722));
        rgb += fire_glow * (0.8 + 0.6 * daylight);
    }

    // fog_enabled: 2 = aerial perspective via the froxel volume (per-fragment); 1 =
    // legacy flat distance fog; 0 = off. in.fog is still used above for distance-faded
    // shadows regardless.
    if (frame.params.fog_enabled >= 1.5 && !cost_skips(512u)) {
        rgb = apply_fog_terrain(rgb, in.world_pos);
    } else {
        rgb = mix(fog_color, rgb, in.fog);
    }
    return vec4<f32>(rgb, 1.0);
}

// Depth + normal prepass fragment (docs/depth-prepass-plan.md). Reuses vs_terrain
// unchanged and writes ONLY the view-space octahedral normal into the Rg16Float
// G-buffer (depth is written by the fixed-function stage). The normal is the same
// per-fragment heightmap central difference fs_terrain derives, transformed to view
// space (view translation is zeroed, so the direction transform is a pure rotation).
@fragment
fn fs_terrain_prepass(in: VsOut) -> @location(0) vec2<f32> {
    if (in_terrain_hole(in.world_pos + frame.cam_pos.xyz)) {
        discard;
    }
    let footprint = max(length(dpdx(in.world_pos)), length(dpdy(in.world_pos)));
    var n = ts_ground_normals(sample_mud_normals(in.world_xz, tp.terrain_grid, footprint),
                              in.world_xz, footprint, in.ts_grad).fine;
    let py = sample_height(in.world_xz);
    if (snow.info.w > 0.0 || snowline_depth(in.world_xz, py) > 0.0
        || (ofp_rules(1u) && tp.snowline_height >= 0.0 && tp.snowline_range > 0.0
            && py > tp.snowline_height - 2.0 * tp.snowline_range)) {
        let dry = smoothstep(tp.sea_level, tp.sea_level + 0.25, py);
        var coverage = snow_surface_coverage(snow_cover(in.world_xz, py) * dry, n.y, 1.0);
        if (ofp_rules(1u)) { coverage = snow_earth_shape(in.world_xz, py, n, footprint, dry).cov; } // OFP-SNOW-EARTH
        n = normalize(mix(n, terrain_snow_normal(in.world_xz, py, n, footprint, dry, snow_wind_relief(in.world_xz, footprint).yz), coverage));
    }
    let n_view = (frame.view * vec4<f32>(n, 0.0)).xyz;
    return oct_encode(normalize(n_view));
}
