#import frame::{frame, sss_bend_occ, reverse_z, apply_fog, sky_irradiance, terrain_sun_shadow, sky_vis_ao, canopy_sky_ao, canopy_sun_shadow, cloud_sun_shadow, gi_irradiance, fog_sun_reach_agl}
#import gbuffer::{oct_encode, a2c_coverage}
#import shadow::{shadow_strength, shadow_strength_cheap}
#import terrain_smooth::{ts_weight, ts_coarse_step, ts_offset}

// Diagnostic A/B only; coverage, placement and shadow geometry are unchanged.
override GRASS_FILTER_SUBPIXEL: bool = true;
override GRASS_MEDIUM_LIGHTING: bool = true;
// PERF-GRASS-SHADOW (WGR_GRASS_SHADOW=cheap): the shadows cast onto the blades use
// shadow_strength_cheap (shadow.wgsl), one filtered tap, instead of the full receiver filter.
// false (the default) = the full filter, exactly as before.
override GRASS_SHADOW_CHEAP: bool = false;
// GRASS-SKY-TRANSMIT (WGR_GRASS_SKY_TRANSMIT, 0 = off): sky light shining through the blade, so the
// shaded side is not a dead ambient-only green. Strength; pipelines that do not set it use this default.
override GRASS_SKY_TRANSMIT: f32 = 0.30;
// GROVE-SEASONS (OP_GROVE_SEASONS, default on; grass/mod.rs): 1 = the meadow dries toward straw through the bare months,
// driven by the season lane frame.relief.z (the share of the leaves down; 1 from late November to early April).
// 0 (the flag off) = exactly the grass before it.
override GRASS_SEASON_DRY: f32 = 0.0;
// EVERON-LOOK (WGR_GROUND_GRASS_DESAT, default 0.5; grass/mod.rs): the OFP blades pulled toward their own luminance by
// the same share as the grass ground they stand on (terrain.wgsl gp_grass_desat), so the two keep matching. 0 = before.
override GRASS_GROUND_DESAT: f32 = 0.0;
// (OFP worlds only: a native world's blades take their colour from its own ground, grass.native.x > 0)
fn grass_ground_desat(c: vec3<f32>) -> vec3<f32> {
    if (grass.native.x > 0.0) { return c; }
    let l = dot(c, vec3<f32>(0.2126, 0.7152, 0.0722));
    return max(mix(c, vec3<f32>(l), clamp(GRASS_GROUND_DESAT, 0.0, 1.0)), vec3<f32>(0.0));
}

struct TerrainParams {
    world_origin: vec2<f32>,
    land_grid: f32,
    terrain_grid: f32,
    hm_width: u32,
    hm_height: u32,
    land_range: u32,
    data_scale: f32,
    sea_level: f32,
    time: f32,
    swash_speed: f32,
    swash_amp: f32,
    wet_height: f32,
    wet_darken: f32,
    pad_a: f32,
    pad_b: f32,
    pad_c: f32,
    pad_d: f32,
    pad_e: f32,
    pad_f: f32,
    // TERRAIN-SMOOTH runtime weight, offset 80 (terrain/mod.rs gpu_params)
    smooth_w: f32,
};

struct GrassTrack {
    x: f32,
    z: f32,
    radius: f32,
    age: f32,
};
struct GrassDownwash { x: f32, z: f32, radius: f32, strength: f32, };

struct GrassParams {
    density: f32,
    spacing: f32,
    near_radius: f32,
    enabled: f32,
    blade_height: f32,
    wind_strength: f32,
    wind_direction: f32,
    far_radius: f32,
    interactor_x: f32,
    interactor_z: f32,
    interactor_radius: f32,
    interactor_strength: f32,
    tracks: array<GrassTrack, 256>,
    downwash: array<GrassDownwash, 4>,
    debug_flags: vec4<f32>,
    // MUST match the tail of GrassParams in grass/mod.rs, four scalars per vec4:
    //   .x = cast_shadows, .y = apply_fog,
    //   .z = density noise scale, .w = density noise strength
    render_flags: vec4<f32>,
    //   .x = weed fraction, .y = flower fraction (grass takes the remainder),
    //   .z = blade width scale, .w = use_photo_tuft
    species_mix: vec4<f32>,
    //   .x = albedo saturation (1.0 = untouched)
    //   .y = dry-patch amount, .z = dry-patch noise scale, .w = mid-clump radius
    look: vec4<f32>,
    //   .x = shape variety (0 = legacy three profiles, 1 = eight distinct)
    //   .y = per-blade taper jitter, .z = per-blade bend jitter
    //   .w = blade texture strength (0 = ignore the photo array entirely)
    shape_mix: vec4<f32>,
    //   .x = alpha cut-out cards on/off, .y = alpha cutoff
    //   .z = card widening applied when cards are on, .w spare
    cards: vec4<f32>,
    // .x = GRS-030 multi-blade clump renderer; 0 retains legacy ribbons.
    // .y = photographed A3 clump brightness; .z/.w = mixed-photo coverage / patch size.
    renderer: vec4<f32>,
    // PHOTOGRAPHED CLUMP CARDS ONLY. Nothing here touches procedural ribbons,
    // the procedural mid ring or the far coverage proxy.
    //   .x = contrast about the plate's own mid-luma (1 = the raw photograph)
    //   .y = contour normal strength rebuilt from the plate's luma gradient
    //   .z = grass-on-grass self-shadow strength, .w = root ambient occlusion
    photo: vec4<f32>,
    //   .x = near placement grid edge in cells, .y = mid grid edge (both sized
    //        from their radius by the renderer, so density is radius-independent)
    //   .z = LOD dissolve band in metres, .w = photo-card alpha cutoff
    place: vec4<f32>,
    //   .x = forced photo atlas layer (-1 = normal selection, 0..8 = that layer)
    //   .y = photographed-card saturation about the plate's own luma
    //   .z = walked-imprint lifetime in seconds, .w = imprint depth
    photo_mix: vec4<f32>,
    // Relative selection weights for atlas layers 1..8, four per vec4.
    layer_weights: array<vec4<f32>, 2>,
    //   .x/.y/.z = near / mid / far coverage multipliers on top of `density`
    //   .w = photo-card placement spacing in metres (see card_placement_spacing)
    lod_density: vec4<f32>,
    // Albedo tints applied before lighting. `tint_procedural` covers procedural
    // blades, ribbons and the far proxy; `tint_photo` covers photographed cards.
    tint_procedural: vec4<f32>,
    tint_photo: vec4<f32>,
    // PHOTO CARD COVERAGE (see card_coverage_for).
    //   .x = fraction of clutter-grid cells that grow a card, 0..1
    //   .y = auto: 1 = authored cells keep the map's own density and .x is only
    //        the fallback where the bake did not answer; 0 = .x applies everywhere
    //   .z = card size multiplier (1 = the stock card; see photo_card_scale)
    //   .w = shadow blade stride (renderer-owned; read by vs_grass_shadow only)
    card_look: vec4<f32>,
    // PROCEDURAL BLADES ONLY (near blades + mid ribbons; cards and the far proxy
    // ignore this). Defaults reproduce the pre-existing look exactly.
    //   .x = blade-on-blade self shadow (0 = off), .y = contrast (1 = untouched)
    //   .z = per-patch hue variation (0 = none), .w = root darkening (0.70 = stock)
    blade_look: vec4<f32>,
    // PHOTO CARDS ONLY; renderer-owned (CardTone in grass/mod.rs).
    //   .x = per-layer tone target luma (0 = off), .y = tone gain cap
    //        (see card_tone_gain), .z = wind flutter the cards take, 0..1
    //        (see vs_grass_mid_tuft), .w spare
    card_tone: vec4<f32>,
    // RFG-090: .x = near ring keeps blades while cards are on (native Reforger worlds:
    // the world's own blade atlas on the near ring, its clutter plants as mid cards
    // from the camera outward). .yzw spare. Mirrors `near_blades_only` in mod.rs.
    native: vec4<f32>,
    // RFG-091: .x = how far the native blade takes the ground colour in native.yzw
    // (the PlantMat's SatMapLerp); .y gust variation (-1 = previous gusts),
    // .z front size in metres, .w = 1 the real sun (grass_light_dir).
    native2: vec4<f32>,
    // Opaque bounding box per photo layer, (u0, u1, v0, v1) in texture space.
    // The card quad is trimmed to it: the margin outside can never survive the
    // alpha test, so rasterising it was pure overdraw on a fill-bound path.
    layer_bounds: array<vec4<f32>, 32>,
    // Mean linear colour of each layer's covered texels. The contrast pivot: a
    // fixed pivot made contrast a brightness change, and a DISTANCE-dependent
    // one, because mips average each texel toward exactly this value.
    layer_means: array<vec4<f32>, 32>,
    // Renderer-integrated phases, shared with shadow geometry. A weather
    // change alters velocity without multiplying it by elapsed mission time.
    wind_advection: vec4<f32>,
    wind_flutter: vec4<f32>,
    // Separate blade_tex means, linear and source-opacity weighted; w=0 invalid.
    blade_layer_means: array<vec4<f32>, 8>,
    // Per photo-card layer: x = selection weight within its surface's run (0 everywhere =
    // uniform), y = max draw distance as a fraction of the card ring's reach. Renderer-owned,
    // set by wgr_grass_set_layer_pick from the map's own clutter definitions.
    layer_pick: array<vec4<f32>, 32>,
    // RFG-116: .x = bit per atlas layer whose run belongs to a surface naming no PlantMat;
    // the near ring places no blade on a cell whose run starts there. .yzw spare.
    blade_skip: vec4<u32>,
    // RFG-117: the near ring as Reforger's PlantMat plants -- each instance BladesCount crossed
    // cards of a whole atlas tuft, cut out by the atlas alpha. .x = 1 on (native only), .y cards
    // per plant, .z Zenith lean (deg), .w ZenithRandomOffset (deg).
    native_tuft: vec4<f32>,
    // .x card height (m), .y HeightRandomOffset, .z plants per m^2 (the PlantMat's Plants), .w spare.
    native_tuft2: vec4<f32>,
    // Per blade layer (8): width / height of its atlas rectangle, and its ScaleDistribution.
    tuft_aspect: array<vec4<f32>, 2>,
    tuft_scale: array<vec4<f32>, 2>,
    // RFG-138: per-surface PlantMat blade sets (blade_set_of picks the set from the cell's run).
    // Set s: tuft_sets[2s] = cards, Zenith deg, ZenithRandomOffset deg, height m;
    //        tuft_sets[2s+1] = HeightRandomOffset, Plants/m2, ground-colour lerp, has mask.
    // tuft_set_aspect / tuft_set_scale: set s, layer k at [2s + k/4][k%4]. All zero = one set.
    tuft_sets: array<vec4<f32>, 16>,
    tuft_set_aspect: array<vec4<f32>, 16>,
    tuft_set_scale: array<vec4<f32>, 16>,
    // .x = bit per atlas layer whose run grows blades only (no cards); .y = bit per layer whose
    // cards are drawn at full coverage (RFG-143 crop distance cards). .zw spare.
    card_skip: vec4<u32>,
    // RFG-159 (native_tuft_shade): .x on, .y root occlusion strength, .z translucency, .w the
    // NTOMap green sign (-1 DirectX, 0 = no per-texel normal).
    native_look: vec4<f32>,
    // .x receive cascade shadows, .y up-bend of the shading normal, .z NormalPower multiplier,
    // .w cascade fade-out distance (m).
    native_look2: vec4<f32>,
    // RFG-160 (native near ring): .x distance past which plants thin as d0/d, .y the widening
    // exponent of the survivors, .z height floor in the outer dissolve, .w radius multiplier
    // (applied by grass/mod.rs to near_radius).
    native_ring: vec4<f32>,
    // GRS-VAR (grass/mod.rs resolve_variety): .x on, .y head brightness, .z head share, .w drift
    // field frequency (1/m); look_weights = the per-slot weights pick_look draws from.
    variety: vec4<f32>,
    look_weights: array<vec4<f32>, 4>,
    // PERF-GRASS-VIEW-PREFILTER (grass/mod.rs prepare_terrain): .x/.y the lowest/highest ground
    // the terrain can have (heightmap bounds -/+ a margin for mud, sand, craters and snow), .z 1
    // when known (0 on the Earth ground: no prefilter).
    height_bounds: vec4<f32>,
    // PERF-GRASS-TRACK-BOUNDS (grass/mod.rs track_bounds): the xz box (min x, min z, max x,
    // max z) holding every stamped footprint's whole radius; empty (min > max) with none.
    track_bounds: vec4<f32>,
    // WGPU-036 (grass/mod.rs mid_lod_lanes): procedural mid-ring screen-density LOD. .x = d0 (m)
    // past which clumps thin as d0/d (0 = off), .y = survivors' widening exponent, .z = segment collapse
    // distance, .w = VBS1R-FOG-SHADOW runtime lane (grass_sun_open; 1 = the fog dims the sun).
    mid_lod: vec4<f32>,
};

// 32 bytes. `pos_seed` stays f32 for world precision; everything the compute
// placement pass can resolve once per blade rides in `packed`, because the
// vertex shaders re-derived it for all 60 (near) / 24 (mid) vertices of an
// instance from inputs that only ever depended on the instance position.
//   packed.x = pack2x16snorm(flatten direction)
//   packed.y = pack2x16unorm(flatten strength, rotor-wash turbulence)
//   packed.z, packed.w = reserved (cached wind, archetype/palette)
struct GrassInstance {
    pos_seed: vec4<f32>,
    packed: vec4<u32>,
};

// A low-frequency travelling direction field plus a tighter gust field. This
// is the reference project's two-noise wind idea, implemented from the
// renderer's deterministic world-space value noise so it needs no texture
// upload and remains stable while the camera moves.
struct WindField {
    direction: vec2<f32>,
    gust: f32,
    turbulence: f32,
};

@group(1) @binding(0) var<uniform> terrain: TerrainParams;
@group(1) @binding(1) var heightmap: texture_2d<f32>;
@group(1) @binding(2) var geography: texture_2d<u32>;
// RFG-PBR: a native world's satellite over the whole land (sRGB-encoded, alpha 0 where it has no
// say); a 1x1 placeholder elsewhere. Read by grass_ground_colour.
@group(1) @binding(4) var grass_satellite: texture_2d<f32>;
// RFG-107/109: what a native world's grass keeps out of, per land cell
// (TerrainWgpu::UploadGrassRoadCells):
//   [0]           land range n (0 = nothing; also ignored when it is not this ground's range)
//   [1]           word offset of the shape table
//   [2 .. 2+n*n]  per cell: (word offset of its index list << 8) | shape count
//   index lists   u32 shape numbers
//   shape table   6 words per shape (f32 bits, world metres):
//                   road:   ax, az, bx, bz, half width, -1
//                   object: centre x, z, unit axis x, z, half extent along, across
@group(1) @binding(5) var<storage, read> road_cells: array<u32>;

// Sinkhole W1 (port of Malprave terrainHole2 to wgpu): terrain holes -- world X/Z convex areas a hole-cutting
// object (memory-LOD `terrain_hole*` selection + roadway LOD) has cut out of the ground. Written by
// Engine::SetTerrainHoles via wgr_terrain_set_holes. edges[i] = {nx, nz, d, last}: a point is inside an area when
// nx*x + nz*z + d >= 0 for every edge of that area; last = 1 closes an area. info.x = record count (0 = no holes). Optional {0,0,ceilingY,2} precedes a bounded polygon.
struct TerrainHoles {
    info: vec4<f32>,
    edges: array<vec4<f32>, 64>,
};
@group(1) @binding(3) var<storage, read> holes: TerrainHoles;

// BOOM-001: explosion craters near the camera (TerrainWgpu uploads the nearest 64): no grass grows
// on a crater's fresh soil. discs[i] = (x, z, soil radius, seed); the edge is ragged like the
// thrown soil the terrain draws there.
struct GrassCraters {
    info: vec4<f32>,
    discs: array<vec4<f32>, 64>,
};
@group(1) @binding(6) var<storage, read> grass_craters: GrassCraters;
fn on_crater_soil(xz: vec2<f32>) -> bool {
    let n = min(u32(max(grass_craters.info.x, 0.0)), 64u);
    for (var i = 0u; i < n; i = i + 1u) {
        let c = grass_craters.discs[i];
        let d = xz - c.xy;
        let d2 = dot(d, d);
        if (d2 > c.z * c.z * 1.44) { continue; }
        let a = atan2(d.y, d.x);
        let ragged = 0.88 + 0.12 * sin(5.0 * a + c.w) + 0.08 * sin(11.0 * a + c.w * 1.7)
                   + 0.10 * fract(sin(dot(floor(xz * 3.0), vec2<f32>(12.9898, 78.233))) * 43758.5453);
        if (d2 < c.z * c.z * ragged * ragged) { return true; }
    }
    return false;
}

// GRASS-FIRE: the terrain's crater views (terrain.wgsl SnowData and crater_material_view: the far
// 1 m material view, soil + 256 * scorch per cell). Ground a grass fire has burnt -- scorch with no
// crater soil -- grows no grass until the scorch is gone.
struct GrassBurn {
    info: vec4<f32>,
    deficits: array<f32>,
};
@group(1) @binding(7) var<storage, read> grass_burn: GrassBurn;
const BURN_CRATER_FAR: u32 = 1572888u;  // terrain.wgsl CRATER_FAR
const BURN_CRATER_VIEW: u32 = 262148u;  // terrain.wgsl CRATER_VIEW
const BURN_CRATER_END: u32 = 2097184u;  // terrain.wgsl CRATER_END
fn burnt_ground(xz: vec2<f32>) -> bool {
    if (arrayLength(&grass_burn.deficits) < BURN_CRATER_END) { return false; }
    let mb = BURN_CRATER_FAR + BURN_CRATER_VIEW;
    if (grass_burn.deficits[mb + 3u] <= 0.0 || grass_burn.deficits[mb + 2u] != 1.0) { return false; }
    let origin = vec2<f32>(grass_burn.deficits[mb], grass_burn.deficits[mb + 1u]);
    let t = (xz - origin) - vec2<f32>(0.5);
    if (any(t < vec2<f32>(0.0)) || any(t >= vec2<f32>(511.0))) { return false; }
    let b = vec2<u32>(floor(t));
    let v = grass_burn.deficits[mb + 4u + b.y * 512u + b.x];
    // CraterField::PackMaterial: soil + 256 * scorch + 65536 * fire. Only where a grass fire has
    // been (fire at least CraterField::BurntMark): a crater's own scorch keeps its grass as before.
    let fire = floor(v / 65536.0) / 255.0;
    if (fire < 0.05) { return false; }
    let rest = v - floor(v / 65536.0) * 65536.0;
    let scorch = floor(rest / 256.0) / 255.0;
    let soil = (rest - floor(rest / 256.0) * 256.0) / 255.0;
    // the burnt edge frays: a few blades stand in the last half of the transition
    let fray = fract(sin(dot(floor(xz * 2.0), vec2<f32>(12.9898, 78.233))) * 43758.5453);
    return soil < 0.1 && scorch > 0.25 + 0.35 * fray;
}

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
@group(2) @binding(0) var<uniform> grass: GrassParams;
@group(2) @binding(1) var<storage, read_write> instances: array<GrassInstance>;
@group(2) @binding(2) var<storage, read_write> placement_count: array<atomic<u32>>;
// GRS-D blade albedo: one layer per archetype, mipped. Fragment stage only.
@group(2) @binding(3) var blade_tex: texture_2d_array<f32>;
@group(2) @binding(4) var blade_samp: sampler;
// GRS-E: the game's own photographed grass tuft, used by the mid LOD's crossed
// cards. Cutout alpha -- fs_grass_mid alpha-tests it.
@group(2) @binding(5) var tuft_tex: texture_2d_array<f32>;
// FRAGMENT CENSUS (WGR_GRASS_COUNT_FRAGMENTS=1; grass/mod.rs builds the draw pipelines
// with the *_count entries below instead of the production ones). A millisecond
// without its count cannot say whether a pass is paying per blade or per pixel, and
// the instance/vertex counts the placement counters already give are only half of
// that ratio. FRAG_LANES lanes of FRAG_STRIPES counters each: lane 0 near prepass,
// 1 mid prepass, 2 near colour, 3 mid colour, 4 near shadow (grass_shadow.wgsl),
// summed on readback. Striped by pixel x so a warp's atomics spread over 32
// addresses rather than serialising on one. Measurement only: the atomics cost
// time and may cost early-Z, so timings from a counting run are not quotable.
@group(2) @binding(6) var<storage, read_write> frag_counts: array<atomic<u32>>;
const FRAG_STRIPES: u32 = 32u;
fn count_fragment(lane: u32, pos: vec4<f32>) {
    atomicAdd(&frag_counts[lane * FRAG_STRIPES + (u32(pos.x) & (FRAG_STRIPES - 1u))], 1u);
}

// The near grid edge is dynamic (grass.place.x); only its output cap is fixed.
const MAX_INSTANCES: u32 = 1048576u;
const FAR_GRID_DIM: u32 = 384u;
const MAX_FAR_INSTANCES: u32 = 147456u;
// The mid grid edge is dynamic (grass.place.y); this is its output cap, equal to
// MID_GRID_MAX^2 in grass/mod.rs. It was 147456 -- a quarter of the buffer --
// which capped mid coverage at high density for no reason.
const MID_PLACEMENT_SPACING: f32 = 0.82;
const MAX_MID_INSTANCES: u32 = 1048576u;
const LAYERS: u32 = 8u;

// Which rings draw PHOTO CARDS this frame. species_mix.w is only set once the
// atlas is actually resident (grass/mod.rs gates it on have_tuft), so a world
// with no plates keeps the blade spacing below rather than a sparse ribbon field.
// The near ring swaps to cards only under the clump renderer (renderer.x), which
// is the same condition draw() uses to pick near_tuft_* over the blade pipeline.
fn cards_on_mid() -> bool { return grass.species_mix.w > 0.5; }
// native.x carries the world's own blade HEIGHT in metres when it is on (0 = off), so one
// lane says both "blades on the near ring" and how tall Reforger authored them.
fn cards_on_near() -> bool { return cards_on_mid() && grass.renderer.x > 0.5 && grass.native.x <= 0.0; }
// RFG-090: the stock near blade is ~0.45 m; a PlantMat's `Height 0.1` is the cover Reforger
// draws, and a knee-high field of it would be neither world's grass.
fn native_blade_height_scale() -> f32 {
    return select(1.0, clamp(grass.native.x / 0.45, 0.15, 1.0), grass.native.x > 0.0);
}
// RFG-090: cards on the mid ring only, so they must reach the camera themselves.
fn mid_cards_from_camera() -> bool { return cards_on_mid() && !cards_on_near(); }

// Placement spacing for photo cards, in metres, shared by BOTH rings when they
// draw cards. This is the density control for the card path and it is
// deliberately not the blade spacing: a card is ~1.5 m across against a blade's
// centimetres, so placing cards on the 0.16 m blade grid stacked ~90 plates
// over every point of ground -- a solid mat, ~20 layers of alpha-tested
// overdraw, and every one of those edges shimmering in the wind. That is the
// "horrible, flickering, far too dense" report on the map-clutter path.
//
// One card = one clutter object, so the natural unit is the map's own clutter
// grid: Arma's world configs place clutter on `clutterGrid` (1.11 m on the A2/A3
// worlds this path exists for) and thin it by the surface character's
// probability -- which the geography bake already applies (authored_thinned).
// The default in grass/mod.rs is that 1.11 m; WGR_GRASS_CARD_SPACING overrides.
//
// Using ONE spacing for near and mid means the two rings are the same field: the
// near ring exists only to draw its own pipeline (shadow, prepass split), so its
// join with the mid ring must be a change of nothing, not of density.
fn card_placement_spacing() -> f32 {
    return clamp(grass.lod_density.w, 0.06, 4.0);
}

// Must mirror `near_placement_spacing` in grass/mod.rs: the shader decides where
// candidates land, the renderer decides how many cells exist.
// RFG-117: the near ring draws whole Reforger tufts (native_tuft.x), one PlantMat plant per cell.
fn native_tufts_on() -> bool { return grass.native_tuft.x > 0.5 && grass.native.x > 0.0; }

fn near_placement_spacing() -> f32 {
    // `Plants` per square metre: one plant per cell of 1/sqrt(Plants) metres.
    if (native_tufts_on()) {
        return inverseSqrt(clamp(grass.native_tuft2.z, 0.25, 64.0)) / sqrt(max(grass.density, 1.0));
    }
    let blade = grass.spacing * select(1.72, 3.20, grass.renderer.x > 0.5);
    return select(blade, card_placement_spacing(), cards_on_near()) / sqrt(max(grass.density, 1.0));
}

// Must mirror `mid_placement_spacing` in grass/mod.rs.
fn mid_placement_spacing() -> f32 {
    // Above-one coverage is extra plants per square metre; thinning alone
    // cannot represent it. CPU dispatch sizing uses this same refined spacing.
    let requested = mid_requested_spacing();
    // Two cells of margin keep the entire requested ring inside the bounded
    // dispatch even when its centres are jittered. Mirrors bounded_mid_spacing.
    return max(requested, mid_requested_radius() / 1218.0);
}

fn mid_requested_spacing() -> f32 {
    return select(MID_PLACEMENT_SPACING, card_placement_spacing(), cards_on_mid()) /
        sqrt(max(grass.density, 1.0) * max(grass.lod_density.y, 1.0));
}

fn mid_coverage_width_scale(packed: u32) -> f32 {
    // Bit 11 marks only mid instances: photographed near cards use the same
    // vertex entry point, and must retain their original size.
    return select(1.0, mid_placement_spacing() / mid_requested_spacing(),
        (packed & (1u << 11u)) != 0u);
}

// Geography bits, mirroring GeographyInfo in engine/Poseidon/AI/Path/AITypes.hpp:
//   0-1 waterDepth, 2 full, 3 forestInner, 4 forestOuter, 5 road, 6 track,
//   7 slow, 8-9 howManyObjects, 10-11 howManyHardObjects, 12-14 gradient.
//
// HARD exclusions are never bypassed, not even by the legacy compatibility
// path: grass on a road or inside a building is always wrong, and no amount of
// bad 2001 map data makes it right. Water is here for the same reason.
const GEO_EXCLUDE_HARD: u32 = 0x00000c63u; // waterDepth | road | track | howManyHardObjects
// SOFT exclusions the diagnostic override may relax. Some legacy Everon WRP
// revisions mark broad ordinary ground as forest, which would otherwise leave
// the whole island bare.
const GEO_EXCLUDE_SOFT: u32 = 0x00000018u; // forestInner | forestOuter
// Bit 2 (`full`) is deliberately in NEITHER: legacy Everon marks normal ground
// with it, so excluding it removes every blade from valid grass terrain.
//
// The upper half of the word is written by TerrainWgpu::BakeAuthoredGrassMask
// from the map's OWN per-texel LCA surface mask (see the layout comment in
// TerrainWgpu.cpp -- change both together):
//   bit  15     the cell's answer is authored, so the fields below are real
//   bits 16-22  clutter coverage 0..127, relative to the world's densest
//               clutter character. This is what makes Takistan's grass
//               (character total 0.94) and its desert (0.12) different fields.
//   bits 23-27  a dense surface id for the surface dominating the cell,
//               31 = none. Carried for per-surface clutter VARIETY; unused here.
const GEO_AUTHORED: u32 = 0x00008000u;
const GEO_COVERAGE_MASK: u32 = 0x007f0000u;
const GEO_COVERAGE_SHIFT: u32 = 16u;
const GEO_SURFACE_MASK: u32 = 0x0f800000u;
const GEO_SURFACE_SHIFT: u32 = 23u;
const BLADE_SEGMENTS: u32 = 5u;
const VERTS_PER_CARD: u32 = BLADE_SEGMENTS * 6u;
const NEAR_CLUMP_BLADES: u32 = 6u;
const VERTS_PER_NEAR_BLADE: u32 = BLADE_SEGMENTS * 6u;
const VERTS_PER_NEAR_CLUMP: u32 = NEAR_CLUMP_BLADES * VERTS_PER_NEAR_BLADE;
// UNIQUE vertices per blade, which is what the vertex shader is now invoked for.
//
// A blade is a strip of BLADE_SEGMENTS quads, and drawing it non-indexed issues six
// vertices per quad -- 30 for five segments. But a quad's upper two corners are the
// next quad's lower two, and this shader derives EVERY output from just `t` (the row)
// and `left` (the side): see the `corner` decode this replaces, where `upper` and
// `left` were the only things `corner` fed. So the duplicated corners were producing
// bit-identical vertices, 30 invocations for 12 distinct results.
//
// Indexed, the post-transform cache reuses each computed vertex and the shader runs
// (BLADE_SEGMENTS + 1) * 2 times instead. That is 12 instead of 30 for the near blade
// and 8 instead of 18 for the mid one -- a 2.5x and 2.25x cut in vertex work for
// geometry that is identical by construction, not merely similar.
const VERTS_PER_NEAR_BLADE_UNIQUE: u32 = (BLADE_SEGMENTS + 1u) * 2u;
// Mid LOD's unit is a clump: six independently varied three-segment ribbons.
// It deliberately uses opaque geometry rather than a photographed alpha card,
// preserving early-Z while keeping a volumetric silhouette at 25-160 m.
const MID_CLUMP_BLADES: u32 = 6u;
const MID_BLADE_SEGMENTS: u32 = 3u;
const VERTS_PER_MID_BLADE: u32 = MID_BLADE_SEGMENTS * 6u;
const VERTS_PER_MID_CLUMP: u32 = MID_CLUMP_BLADES * VERTS_PER_MID_BLADE;
const VERTS_PER_MID_BLADE_UNIQUE: u32 = (MID_BLADE_SEGMENTS + 1u) * 2u;

fn hash11(p: vec2<f32>) -> f32 {
    let h = dot(p, vec2<f32>(127.1, 311.7));
    return fract(sin(h) * 43758.5453123);
}

// Stable integer-cell random numbers. The old sine hash plus a half-cell
// jitter left the placement grid faintly visible on broad terrain. This
// avalanche hash and deliberately overlapping jitter remove the rows while
// retaining deterministic world-space placement as the camera moves.
fn hash_u32(x_in: u32) -> u32 {
    var x = x_in;
    x = (x ^ (x >> 16u)) * 0x7feb352du;
    x = (x ^ (x >> 15u)) * 0x846ca68bu;
    return x ^ (x >> 16u);
}

fn hash_cell(cell: vec2<i32>, salt: u32) -> u32 {
    let x = bitcast<u32>(cell.x);
    let z = bitcast<u32>(cell.y);
    return hash_u32(x * 0x9e3779b9u ^ z * 0x85ebca6bu ^ salt);
}

fn hash_cell01(cell: vec2<i32>, salt: u32) -> f32 {
    return f32(hash_cell(cell, salt) >> 8u) * (1.0 / 16777216.0);
}

fn hash_cell2(cell: vec2<i32>, salt: u32) -> vec2<f32> {
    return vec2<f32>(hash_cell01(cell, salt), hash_cell01(cell, salt ^ 0x68bc21ebu));
}

// Smooth world-space value noise is the deterministic equivalent of the
// reference project's clump texture. It controls a broad field, while the
// per-cell hash keeps neighbouring blades from becoming visibly uniform.
fn clump_noise(world_xz: vec2<f32>, frequency: f32, salt: u32) -> f32 {
    let p = world_xz * frequency;
    let base = vec2<i32>(floor(p));
    let f = fract(p);
    let s = f * f * (vec2<f32>(3.0) - 2.0 * f);
    let a = hash_cell01(base, salt);
    let b = hash_cell01(base + vec2<i32>(1, 0), salt);
    let c = hash_cell01(base + vec2<i32>(0, 1), salt);
    let d = hash_cell01(base + vec2<i32>(1, 1), salt);
    return mix(mix(a, b, s.x), mix(c, d, s.x), s.y);
}

// Begin pure straw palette.
// A dry root remains darker than its tip. The previous 0.55 luma-independent
// floor could lift low-albedo blades into pale grey masses under blue sky fill.
// Keep a warm straw reflectance, with less blue and a modestly lower floor.
// Shared by point shading and its exact affine footprint integral below.
fn grass_straw_palette() -> vec4<f32> {
    return vec4<f32>(0.70, 0.58, 0.20, 0.42);
}
fn grass_straw_luma_gain() -> f32 { return 1.25; }
fn blade_dry_point(colour: vec3<f32>, height_t: f32, patch_mask: f32) -> vec3<f32> {
    let palette = grass_straw_palette();
    let luma = dot(colour, vec3<f32>(0.2126, 0.7152, 0.0722));
    let straw = palette.rgb * (palette.w + grass_straw_luma_gain() * luma);
    return mix(colour, straw, patch_mask * (0.45 + 0.55 * height_t));
}
// End pure straw palette.

// Sun-bleached patches: broad areas of the field shift toward dry straw and
// brighten, the way real meadow burns off unevenly. Driven by its own coarse
// noise field rather than the density or tint fields, so dry ground does not
// correlate with thin ground -- correlated variation reads as one pattern
// rather than several.
//
// `height_t` biases it up the blade: tips dry out first, roots stay green.
fn dry_patch(colour: vec3<f32>, world_xz: vec2<f32>, height_t: f32) -> vec3<f32> {
    var amount = clamp(grass.look.y, 0.0, 1.0);
    if (GRASS_SEASON_DRY > 0.5) {
        // winter: most of the meadow dull straw-brown, some green left at the roots and in the sheltered patches
        amount = max(amount, 0.85 * smoothstep(0.8, 1.0, frame.relief.z));
    }
    if (amount <= 0.001) { return colour; }
    let scale = max(grass.look.z, 0.002);
    let field = clump_noise(world_xz, scale, 0x93b5e1a7u);
    // Only the top of the noise range dries, so this makes PATCHES rather than
    // washing the whole field. A broad smooth fade avoids sharply mottled colour islands.
    // Not `patch`: that is a WGSL reserved keyword and fails composition.
    let patch_mask = smoothstep(1.0 - amount, 1.0 - amount * 0.05, field);
    // Straw keeps the source's luminance structure so blade detail survives.
    return blade_dry_point(colour, height_t, patch_mask);
}

// Grass albedo saturation, pushed about the luma axis so brightness is
// unchanged. Applied to every grass LOD from one control, before lighting, so
// what the sun does to the field is unaffected.
fn grass_saturation(colour: vec3<f32>) -> vec3<f32> {
    let amount = clamp(grass.look.x, 0.0, 2.0);
    let luma = dot(colour, vec3<f32>(0.2126, 0.7152, 0.0722));
    return max(mix(vec3<f32>(luma), colour, amount), vec3<f32>(0.0));
}

// Blade texture detail is a near-LOD feature: a 64x256 blade texture on a
// ribbon a few pixels wide aliases badly, and the mid ring starts past 25 m.
// Fading by distance covers both LODs with one fragment shader.
fn blade_texture_strength(world_rel: vec3<f32>) -> f32 {
    return 1.0 - smoothstep(14.0, 35.0, length(world_rel));
}

// Outer edge of the mid blade ring, shared by cs_place_mid (which grows up to it)
// and cs_place_far (which starts past it).
//
// `far_radius` may only CLAMP this when the far ring is actually on. Clamping it
// unconditionally meant far_radius = 0 ("no outer ring") collapsed mid_end to 0,
// and cs_place_mid's `mid_end <= near_radius` guard then rejected every mid
// candidate -- turning the far ring off silently deleted the mid ring with it and
// ended all grass at the near radius.
// MID_RING_MAX matches GrassSettings::midRadius' upper bound. It used to be 160
// here against a 210 m slider, so the top 50 m of that slider did nothing.
const MID_RING_MAX: f32 = 1000.0;
fn mid_requested_radius() -> f32 {
    let natural = max(grass.near_radius + 10.0, min(MID_RING_MAX, grass.near_radius * 2.5));
    return clamp(select(natural, grass.look.w, grass.look.w > grass.near_radius), grass.near_radius + 10.0, MID_RING_MAX);
}
fn mid_ring_end() -> f32 {
    let want = mid_requested_radius();
    // Defensive reach guard. Bounded spacing and the two-cell dispatch margin
    // now preserve the requested disc even at high coverage and card density.
    let reach = max(grass.place.y * 0.5 - 1.0, 1.0) * mid_placement_spacing();
    return clamp(min(want, reach), grass.near_radius + 10.0, MID_RING_MAX);
}

// LOD dissolve band, in metres. Each ring thins out across it while the next
// thickens, so a ring no longer ends on a hard circle and swap to a different
// representation in one step.
fn lod_band() -> f32 {
    return clamp(grass.place.z, 0.0, 40.0);
}

// Stochastic dissolve. `presence` is the ring's coverage at this distance; a
// per-cell hash decides whether this particular candidate survives. Because the
// hash is world-space deterministic, an individual clump does not blink in and
// out as the camera moves -- it disappears once, at its own threshold distance.
//
// A DIFFERENT salt from the coverage hash on purpose: reusing the density seed
// would remove exactly the same candidates the density test already thinned, so
// the two would compound into a visible hole rather than a fade.
fn lod_dissolve(cell_id: vec2<i32>, presence: f32) -> bool {
    if (presence >= 0.999) { return true; }
    if (presence <= 0.001) { return false; }
    return hash_cell01(cell_id, 0x5a1c93b7u) <= presence;
}

// WGPU-036: the procedural mid ring's screen-density LOD (grass/mod.rs mid_lod_lanes). Past d0 a
// mid blade is under WGR_GRASS_MID_LOD_PX pixels wide; clumps thin as d0/d and the survivors widen
// by d/d0, so the expected blade area per pixel stays what it was. Photo cards keep their density
// (their own card grid), and so does everything nearer than d0. The salt is its own (lod_dissolve).
fn mid_screen_keep(distance: f32) -> f32 {
    let d0 = grass.mid_lod.x;
    if (d0 <= 0.5 || distance <= d0 || cards_on_mid()) { return 1.0; }
    return d0 / distance;
}
fn mid_screen_thinned(cell_id: vec2<i32>, distance: f32) -> bool {
    return hash_cell01(cell_id, 0x5be0cd19u) > mid_screen_keep(distance);
}
fn mid_segments_collapsed(distance: f32) -> bool {
    return grass.mid_lod.z > 0.5 && distance > grass.mid_lod.z && !cards_on_mid();
}
fn mid_screen_widen(distance: f32) -> f32 {
    return pow(1.0 / mid_screen_keep(distance), clamp(grass.mid_lod.y, 0.0, 1.0));
}

// Cache the surviving fraction so the vertex shaders can also taper the blade,
// which turns the last few metres of a ring into a shrink rather than a pop.
fn pack_lod_fade(fade: f32) -> u32 {
    return pack2x16unorm(vec2<f32>(clamp(fade, 0.0, 1.0), 0.0));
}

fn pack_lod_fade_edge(fade: f32, presence: f32) -> u32 {
    return pack2x16unorm(vec2<f32>(clamp(fade, 0.0, 1.0), 1.0 - clamp(presence, 0.0, 1.0)));
}

// Height multiplier from the cached fade. It deliberately stops at 0.45 rather
// than 0: the dissolve removes the clump, so shrinking it to nothing as well
// would thin the join twice over.
fn lod_height_scale(packed_z: u32) -> f32 {
    // x = ring fade (floored at 0.45: the dissolve already removes clumps), y = how far into a
    // meadow margin the clump stands (grass_edge_presence, stored inverted so 0 = full height):
    // margin blades come down to a quarter, which is what makes the edge read as a fade.
    let f = unpack2x16unorm(packed_z);
    return mix(0.45, 1.0, f.x) * (1.0 - 0.75 * f.y);
}

// RFG-160: a native world's tufts keep (most of) their height into the ring's outer dissolve --
// shrinking them to 0.45 there flattened the meadow from 20 m on -- and past native_ring.x metres
// they thin as d0/d, so the plants per unit of screen stay about constant out to the larger ring,
// the survivors widened by (d/d0)^native_ring.y so the meadow keeps its cover. The thinning hash
// has a salt of its own (see lod_dissolve on why salts must differ).
fn native_lod_height_scale(packed_z: u32) -> f32 {
    let f = unpack2x16unorm(packed_z);
    return mix(clamp(grass.native_ring.z, 0.0, 1.0), 1.0, f.x) * (1.0 - 0.75 * f.y);
}
fn native_tuft_keep(distance: f32) -> f32 {
    let d0 = grass.native_ring.x;
    if (d0 <= 0.5 || distance <= d0) { return 1.0; }
    return d0 / distance;
}
fn native_tuft_thinned(cell_id: vec2<i32>, distance: f32) -> bool {
    return hash_cell01(cell_id, 0x2b7e1516u) > native_tuft_keep(distance);
}
fn native_tuft_widen(distance: f32) -> f32 {
    return pow(1.0 / native_tuft_keep(distance), clamp(grass.native_ring.y, 0.0, 1.0));
}

// Which photographed atlas layer a clump uses. Layer 0 is the primary clump and
// 1..8 are the local families, each with its own weight so a single suspect
// plate can be removed -- or isolated with the force override -- without
// touching the rest of the field.
// Opaque box of a photo layer, (u0, u1, v0, v1). Defaults to the full quad, so
// a layer with no transparent margin -- or no atlas at all -- is untrimmed.
fn photo_layer_bounds(layer: u32) -> vec4<f32> {
    let b = grass.layer_bounds[min(layer, 31u)];
    // A degenerate or unset box would collapse the card; fall back to the quad.
    if (b.y - b.x < 0.02 || b.w - b.z < 0.02) { return vec4<f32>(0.0, 1.0, 0.0, 1.0); }
    return b;
}

// RFG-108: a layer holding a plant rasterised from its own model carries the world size of its
// full square in layer_pick.z (base on the bottom edge) and its MinScale..MaxScale spread in .w.
// 0 = a stock photo/sheet card, sized the old way. Mirrored in grass_shadow.wgsl.
fn plant_card_size(layer: u32, xz: vec2<f32>) -> f32 {
    let pick = grass.layer_pick[min(layer, 31u)];
    if (pick.z <= 0.0) { return 0.0; }
    return pick.z * (1.0 + pick.w * (hash11(xz + 13.0) * 2.0 - 1.0));
}

fn photo_layer_weight(index: u32) -> f32 {
    return max(grass.layer_weights[index / 4u][index % 4u], 0.0);
}

// The atlas run this blade's SURFACE declares, unpacked from the instance.
//
//   bits 0-2  species (unchanged)
//   bits 3-7  first atlas layer, 0-31
//   bits 8-10 how many layers follow it, 0 = this surface has none
//
// The whole point of the contiguous run is that selection is `first + hash*count`
// -- an unpack and a multiply, no loop over a mask and no second texture fetch.
// The field arrives free: cs_place* already has the geography texel in a register
// for the exclusion tests, so writing it into the instance costs nothing there,
// and the vertex shader already reads `packed.w` for the species.
fn instance_layer_run(packed_w: u32) -> vec2<u32> {
    return vec2<u32>((packed_w >> 3u) & 31u, (packed_w >> 8u) & 7u);
}

// RFG-138: the blade set (0..7) the run starting on atlas layer `first` draws its near-ring tufts
// from -- 3 bits per layer across blade_skip.yzw, layer L at bit 3L. 0 when no sets were uploaded.
fn blade_set_of(first: u32) -> u32 {
    let bit = min(first, 31u) * 3u;
    let word = bit / 32u;
    let shift = bit % 32u;
    let lo = select(select(grass.blade_skip.w, grass.blade_skip.z, word == 1u), grass.blade_skip.y, word == 0u);
    var v = lo >> shift;
    if (shift > 29u) {
        let hi = select(grass.blade_skip.w, grass.blade_skip.z, word == 0u);
        v = v | (hi << (32u - shift));
    }
    return v & 7u;
}

fn blade_sets_on() -> bool { return grass.tuft_sets[0].x > 0.5; }

// RFG-138: the cell's run grows blades only (a PlantMat surface with no ClutterConfig: crop fields).
fn cell_skips_cards(geo: u32) -> bool {
    if (grass.card_skip.x == 0u || (geo & GEO_AUTHORED) == 0u || ((geo >> 28u) & 7u) == 0u) { return false; }
    return ((grass.card_skip.x >> ((geo & GEO_SURFACE_MASK) >> GEO_SURFACE_SHIFT)) & 1u) != 0u;
}

// RFG-143: the cell's run is a crop surface's PlantMat distance card (card_skip.y): full coverage.
fn cell_full_cards(geo: u32) -> bool {
    if (grass.card_skip.y == 0u || (geo & GEO_AUTHORED) == 0u || ((geo >> 28u) & 7u) == 0u) { return false; }
    return ((grass.card_skip.y >> ((geo & GEO_SURFACE_MASK) >> GEO_SURFACE_SHIFT)) & 1u) != 0u;
}

// RFG-116: the cell's run starts on a layer whose surface names no PlantMat.
fn cell_skips_blades(geo: u32) -> bool {
    if (grass.blade_skip.x == 0u || (geo & GEO_AUTHORED) == 0u || ((geo >> 28u) & 7u) == 0u) { return false; }
    return ((grass.blade_skip.x >> ((geo & GEO_SURFACE_MASK) >> GEO_SURFACE_SHIFT)) & 1u) != 0u;
}

// The "Photo grass mix" slider (renderer.z): the fraction of world-space patches
// that draw from the FULL variety. 0 = ONE variety everywhere -- the surface's
// first clutter class on a map-clutter world, the primary clump on a loose-card
// world -- which is the owner's "a single variety stopped the flicker" setting,
// now reachable on both paths. Before this it was only consulted on the legacy
// global-mix path, so on every map that declares its own clutter runs (Takistan,
// Stratis) the slider did nothing at all.
fn photo_variety_mix() -> f32 {
    // RFG-108: a native world's cards are its own plants at its own per-plant frequencies; the
    // single-variety default (0) was a cure for A3 photo plates and leaves a Reforger meadow one
    // species of dry grass.
    if (grass.native2.w > 0.5) { return 1.0; }
    return clamp(grass.renderer.z, 0.0, 1.0);
}

fn pick_photo_layer_run(patch_cell: vec2<f32>, run: vec2<u32>) -> u32 {
    let forced = grass.photo_mix.x;
    if (forced > -0.5) { return min(u32(forced + 0.5), 31u); }
    // A surface whose clutter the map actually declares picks from its own run.
    if (run.y > 0u) {
        // Patches outside the mix keep the run's first class: single variety.
        if (hash11(patch_cell + vec2<f32>(19.0, 71.0)) >= photo_variety_mix()) {
            return min(run.x, 31u);
        }
        // Weighted by the map's own per-plant frequency when it gives one (Reforger: collection
        // Occurrence x plant Density; layer_pick.x). Uniform when every weight in the run is 0.
        let h = hash11(patch_cell + vec2<f32>(43.0, 11.0));
        var total = 0.0;
        for (var i = 0u; i < run.y; i++) {
            total += max(grass.layer_pick[min(run.x + i, 31u)].x, 0.0);
        }
        if (total > 0.0) {
            var acc = 0.0;
            for (var i = 0u; i < run.y; i++) {
                acc += max(grass.layer_pick[min(run.x + i, 31u)].x, 0.0) / total;
                if (h < acc) {
                    return min(run.x + i, 31u);
                }
            }
            return min(run.x + run.y - 1u, 31u);
        }
        let pick = u32(h * f32(run.y));
        return min(run.x + min(pick, run.y - 1u), 31u);
    }
    // Otherwise the legacy global mix: every OFP world, and any Arma surface
    // whose clutter classes all failed to resolve a model.
    return pick_photo_layer(patch_cell);
}

fn pick_photo_layer(patch_cell: vec2<f32>) -> u32 {
    let forced = grass.photo_mix.x;
    if (forced > -0.5) { return min(u32(forced + 0.5), 31u); }
    if (hash11(patch_cell + vec2<f32>(19.0, 71.0)) >= photo_variety_mix()) {
        return 0u;
    }
    var total = 0.0;
    for (var i = 0u; i < 8u; i = i + 1u) { total = total + photo_layer_weight(i); }
    // Every family switched off is a legitimate request for the primary clump
    // only, not a reason to divide by zero.
    if (total <= 0.0001) { return 0u; }
    var pick = hash11(patch_cell + vec2<f32>(43.0, 11.0)) * total;
    var chosen = 8u;
    for (var i = 0u; i < 8u; i = i + 1u) {
        let w = photo_layer_weight(i);
        if (pick < w && chosen == 8u) { chosen = i; }
        pick = pick - w;
    }
    return chosen + 1u;
}

// The map's own clutter density for this cell, 0..1.
//
// A cell the bake did not answer -- every OFP cell, and any Arma cell whose
// material carries no authored mask -- returns 1.0, so those worlds keep exactly
// the density they had. Where it IS authored, the number is the fraction of the
// cell's mask texels that selected a clutter-bearing surface, multiplied by that
// surface's own authored probability total, which is deliberately not normalised
// per surface: the remainder is bare ground, and that is what separates a field
// from scree.
fn geo_clutter_coverage(geo: u32) -> f32 {
    if ((geo & GEO_AUTHORED) == 0u) { return 1.0; }
    return f32((geo & GEO_COVERAGE_MASK) >> GEO_COVERAGE_SHIFT) * (1.0 / 127.0);
}

// A geography cell grass may never enter: water, road, track, hard objects (buildings), and the
// forest flags unless the diagnostic override relaxes them. Never faded into, never spilled onto.
fn grass_cell_blocked(geo: u32) -> bool {
    // RFG-109: hard-object bits (10-11) are the footprints' job where this ground has them.
    let hard = select(GEO_EXCLUDE_HARD, GEO_EXCLUDE_HARD & ~0x00000c00u, grass_has_exclusion_shapes());
    return (geo & hard) != 0u ||
        (grass.debug_flags.x < 0.5 && (geo & GEO_EXCLUDE_SOFT) != 0u);
}

fn grass_cell_weight(cell: vec2<i32>) -> f32 {
    let c = clamp(cell, vec2<i32>(0), vec2<i32>(i32(terrain.land_range) - 1));
    let geo = textureLoad(geography, c, 0).x;
    return select(0.0, 1.0, (geo & 0x80000000u) != 0u && !grass_cell_blocked(geo));
}

// How much of a full meadow this point carries, 0..1, from the grass/no-grass state of the four
// geography cells around it. The cells are tens of metres wide on OFP worlds, and testing only the
// point's own cell drew every meadow as a hard-edged square block. Interpolating the four cell
// centres and sharpening with a warped threshold gives an edge that thins over ~a third of a cell
// and wanders like a real field margin. A point in a blocked cell is 0 outright, and a blocked
// neighbour counts as bare ground, so grass thins TOWARDS a road or building cell and never into
// it. GRASS_HARD_CELL_EDGES (WGR_GRASS_EDGE_FADE=0) restores the square cells.
fn grass_edge_presence(world_xz: vec2<f32>, own_geo: u32) -> f32 {
    if (grass_cell_blocked(own_geo)) { return 0.0; }
#ifdef GRASS_HARD_CELL_EDGES
    return select(0.0, 1.0, (own_geo & 0x80000000u) != 0u);
#else
    let g = (world_xz - terrain.world_origin) / terrain.land_grid - vec2<f32>(0.5);
    let c0 = vec2<i32>(floor(g));
    let f = g - floor(g);
    let w00 = grass_cell_weight(c0);
    let w10 = grass_cell_weight(c0 + vec2<i32>(1, 0));
    let w01 = grass_cell_weight(c0 + vec2<i32>(0, 1));
    let w11 = grass_cell_weight(c0 + vec2<i32>(1, 1));
    // Uniform neighbourhoods (the inside of a meadow, open bare ground) skip the noise.
    let sum = w00 + w10 + w01 + w11;
    if (sum >= 3.999) { return 1.0; }
    if (sum <= 0.001) { return 0.0; }
    // Linear, not smoothstepped: a smoothstep is steepest exactly on the cell boundary, which
    // squeezed the whole margin into a few metres there.
    let b = mix(mix(w00, w10, f.x), mix(w01, w11, f.x), f.y);
    // Two octaves of value noise, ~0.6 and ~0.17 of a cell, scaled to the cell so a coarse world and a fine
    // one get the same proportion of wander.
    let cell_m = max(terrain.land_grid, 1.0);
    let n = clump_noise(world_xz, 1.7 / cell_m, 0x5e3a91c7u) * 0.6 +
            clump_noise(world_xz, 6.0 / cell_m, 0x2b7d40e5u) * 0.4;
    // Full meadow only near the middle of a grass cell; the margin runs from there to a little
    // past the boundary (blocked cells stay 0 regardless). The noise keeps it off a straight line.
    return smoothstep(0.30, 0.95, b + (n - 0.5) * 0.45);
#endif
}

// RFG-109: true when this ground has the per-cell shapes. The geography's hard-object bits
// then stop blocking whole cells: on a native world they mark every 12.5 m cell holding a
// fence post or a boulder, and the footprints below keep blades out of the objects themselves.
fn grass_has_exclusion_shapes() -> bool {
    let n = road_cells[0];
    return n != 0u && n == terrain.land_range;
}

// RFG-107/109: how much grass `world_xz` keeps next to roads and hard objects, 0..1: 0 on a
// road or inside a footprint, 1 from ~1.6 m past a road's edge and ~0.6 m past a footprint's.
// The noise keeps the verge off a ruled line. Multiplies the meadow-edge presence, so the
// margin is sparser AND shorter.
fn grass_exclusion_presence(world_xz: vec2<f32>) -> f32 {
    if (!grass_has_exclusion_shapes()) { return 1.0; }
    let n = road_cells[0];
    let cell = vec2<i32>(floor((world_xz - terrain.world_origin) / terrain.land_grid));
    if (any(cell < vec2<i32>(0)) || any(cell >= vec2<i32>(i32(n)))) { return 1.0; }
    let entry = road_cells[2u + u32(cell.y) * n + u32(cell.x)];
    let count = entry & 0xffu;
    if (count == 0u) { return 1.0; }
    let first = entry >> 8u;
    let table = road_cells[1];
    var road_d = 1e9;
    var obj_d = 1e9;
    for (var i = 0u; i < count; i = i + 1u) {
        let w = table + road_cells[first + i] * 6u;
        let a = vec2<f32>(bitcast<f32>(road_cells[w]), bitcast<f32>(road_cells[w + 1u]));
        let b = vec2<f32>(bitcast<f32>(road_cells[w + 2u]), bitcast<f32>(road_cells[w + 3u]));
        let e = bitcast<f32>(road_cells[w + 4u]);
        let f = bitcast<f32>(road_cells[w + 5u]);
        if (f < 0.0) {
            let ab = b - a;
            let t = clamp(dot(world_xz - a, ab) / max(dot(ab, ab), 1e-6), 0.0, 1.0);
            road_d = min(road_d, length(world_xz - (a + ab * t)) - e);
        } else {
            // b is the box's unit axis; e and f its half extents along and across it.
            let d = world_xz - a;
            let q = abs(vec2<f32>(dot(d, b), dot(d, vec2<f32>(-b.y, b.x)))) - vec2<f32>(e, f);
            obj_d = min(obj_d, length(max(q, vec2<f32>(0.0))) + min(max(q.x, q.y), 0.0));
        }
    }
    if (road_d > 3.0 && obj_d > 1.5) { return 1.0; }
    let jitter = clump_noise(world_xz, 0.45, 0x7b3e19a5u) - 0.5;
    return smoothstep(0.05, 1.6, road_d + jitter * 0.6) * smoothstep(0.0, 0.6, obj_d + jitter * 0.3);
}

// Stable thinning by the authored coverage. Keyed on a salt of its own rather
// than reusing the candidate's survival seed, so the coverage field thins the
// set independently instead of correlating with the density hash and carving
// the same blades out of every ring.
fn authored_thinned(cell_id: vec2<i32>, geo: u32) -> bool {
    let cover = geo_clutter_coverage(geo);
    if (cover >= 0.999) { return false; }
    return hash_cell01(cell_id, 0x51a3f7c9u) >= cover;
}

// PHOTO CARD coverage for this cell, 0..1: the fraction of clutter-grid cells
// (card_placement_spacing, 1.11 m) that grow a card. Blades ignore this.
//
// One card = one clutter object, so on a cell the map's own bake answered
// (GEO_AUTHORED) the map's density is `authored_thinned` alone: a card per
// clutter cell, thinned by the surface's authored probability -- which is what
// Arma does with clutterGrid x probability. Where the bake did NOT answer (every
// OFP world with cards forced on, any unmasked Arma cell) there is no authored
// number, and card_look.x (0.24 by default) stands in. With auto off, card_look.x
// multiplies everywhere, on top of the bake's own thinning, so 1.0 is the map's
// density and 0.24 is a quarter of it.
//
// Coverage <-> spacing: mean card spacing = card grid / sqrt(coverage), so 0.24
// on the 1.11 m grid is one card every ~2.3 m, ~0.19 cards per m^2.
// Photo card size. The stock card is 0.5-2.3 m tall and wider than tall
// (vs_grass_mid_tuft: 0.34-0.78 x blade_height 1.4 x 1.7 x family 0.62-1.24),
// against Arma clutter plants of ~0.3-0.9 m -- two to three times the plant it
// stands for, which at the map's own density is most of what reads as a solid
// mat. 1.0 keeps the stock size so nothing changes until the slider moves; the
// shadow shader applies the same factor.
fn photo_card_scale() -> f32 {
    let s = grass.card_look.z;
    return select(clamp(s, 0.25, 2.0), 1.0, s <= 0.0);
}

fn card_coverage_for(geo: u32) -> f32 {
    // RFG-143: a crop field's cards are the field itself, not scattered meadow plants -- full.
    if (cell_full_cards(geo)) { return 1.0; }
    let manual = clamp(grass.card_look.x, 0.0, 1.0);
    let authored = (geo & GEO_AUTHORED) != 0u;
    return select(manual, 1.0, authored && grass.card_look.y > 0.5);
}

// Stable card thinning, salted apart from both the density seed and the
// authored-coverage seed so the three thin the field independently.
fn card_thinned(cell_id: vec2<i32>, geo: u32) -> bool {
    if (cell_skips_cards(geo)) { return true; } // RFG-138
    let cover = card_coverage_for(geo);
    if (cover >= 0.999) { return false; }
    return hash_cell01(cell_id, 0x2e7d9b41u) >= cover;
}

// RFG-153: inside card_skip.z metres of the camera a native world's clutter plants are drawn as
// their own models (TerrainWgpuNativeClutterMeshes.cpp), so the card yields -- entirely inside the
// handover band, with probability 1 - smoothstep(r - 4, r, d) across it; the mesh ring keeps the
// complement. Crop distance cards and unauthored cells keep their cards. 0 = off.
fn card_yields_to_mesh(world_xz: vec2<f32>, distance: f32, geo: u32) -> bool {
    let r = bitcast<f32>(grass.card_skip.z);
    if (!(r > 4.0) || (geo & GEO_AUTHORED) == 0u || cell_full_cards(geo)) { return false; }
    let keep = smoothstep(r - 4.0, r, distance);
    return hash11(world_xz + vec2<f32>(71.3, 29.7)) >= keep;
}

// Coverage multiplier from a world-space noise map, so density is patchy rather
// than uniform. Strength 0 = flat; 0.55 reproduces the previous hardcoded
// 0.45..1.35 range. `clumping` stays the master blend so it can still be
// dialled out entirely from the Grass tab.
fn density_field(world_xz: vec2<f32>) -> f32 {
    let strength = clamp(grass.render_flags.w, 0.0, 1.0);
    let scale = max(grass.render_flags.z, 0.002);
    let field = clump_noise(world_xz, scale, 0xc7136d5bu);
    let patchy = mix(1.0 - strength, 1.0 + strength * 0.64, field);
    // A second, metre-scale field creates deliberate bare pockets rather than
    // merely tinting a uniform lawn. It is gated by the existing noise strength:
    // zero remains a useful flat-density diagnostic setting.
    let bare_gap = smoothstep(0.12, 0.30, clump_noise(world_xz, 0.24, 0x8f54a231u));
    return mix(1.0, patchy * bare_gap, grass.debug_flags.y);
}

// The renderer integrates the scroll slider and weather into shared phases.
// Reading the phase here avoids t * v(t), whose jumps grow with mission age.
// RFG-142: the wind lanes that move from frame to frame, so the grass velocity pass can evaluate
// the same field for the PREVIOUS frame (motion vectors) -- see vs_grass_velocity.
struct WindLanes {
    strength: f32,
    direction: f32,
    advection: vec4<f32>,
    flutter: vec4<f32>,
};

fn wind_lanes_now() -> WindLanes {
    var lanes: WindLanes;
    lanes.strength = grass.wind_strength;
    lanes.direction = grass.wind_direction;
    lanes.advection = grass.wind_advection;
    lanes.flutter = grass.wind_flutter;
    return lanes;
}

fn sample_wind_field(world_xz: vec2<f32>, height_t: f32, seed: f32) -> WindField {
    return sample_wind_field_lanes(world_xz, height_t, seed, wind_lanes_now());
}

fn sample_wind_field_lanes(world_xz: vec2<f32>, height_t: f32, seed: f32, lanes: WindLanes) -> WindField {
    let strength = clamp(lanes.strength, 0.0, 3.0);
    let base_angle = lanes.direction * 0.01745329252;
    let base_direction = vec2<f32>(cos(base_angle), sin(base_angle));
    // Advect two fields at distinct scales.  The broad field turns coherent
    // gusts gradually; the smaller field supplies strength and tip flutter.
    //
    // Convention: `wind_direction` is the direction the wind travels TOWARD,
    // which is also the direction blades bend. Sampling noise at `p + v*t`
    // makes the pattern travel along `-v`, so the scroll is negated -- gust
    // fronts previously swept across the field opposite to the blades' lean.
    let broad_scroll = lanes.advection.xy;
    let gust_scroll = lanes.advection.zw;
    let direction_noise = clump_noise(world_xz + broad_scroll, 0.006, 0x0d7e31a5u);
    // Stretch the existing gust sample into coherent fronts perpendicular to
    // the wind. Integrated phase keeps their location stable when weather or
    // the camera changes. This replaces a sample; it does not add a noise field.
    let gust_position = world_xz + gust_scroll;
    let front_size = max(grass.native2.z, 10.0);
    // Frozen heading lives in the existing flutter spare lanes. Changing the
    // wind turns transport velocity, never absolute world-space coordinates.
    let front_direction = lanes.flutter.zw;
    let cross_direction = vec2<f32>(-front_direction.y, front_direction.x);
    let front_position = vec2<f32>(dot(gust_position, front_direction),
                                  dot(gust_position, cross_direction) / 3.0) / front_size;
    let gust_coordinates = select(gust_position * 0.022, front_position, grass.native2.y >= 0.0);
    let gust_noise = clump_noise(gust_coordinates, 1.0, 0xa12f7c59u);
    // There is always a small travelling sway. Stronger, soft-edged gusts
    // ride on top of it instead of leaving most of the field motionless,
    // which is the important visual distinction in the reference shader.
    let gust_pulse = pow(smoothstep(0.40, 0.84, gust_noise), 2.0);
    let local_gust = mix(0.18, 1.0, gust_pulse);
    let gust = select(local_gust, mix(0.55, local_gust, clamp(grass.native2.y, 0.0, 1.0)), grass.native2.y >= 0.0);
    let direction_angle = base_angle + (direction_noise - 0.5) * min(strength, 1.5) * 1.10;
    let flutter_scroll = lanes.flutter.xy;
    let flutter_noise = clump_noise(world_xz + flutter_scroll + base_direction * (height_t * height_t * 4.0) +
                                    vec2<f32>(seed * 19.0, seed * 31.0),
                                    0.105, 0x3f5a91c7u);
    var result: WindField;
    result.direction = vec2<f32>(cos(direction_angle), sin(direction_angle));
    result.gust = gust;
    // Phase-shift the fine field up the blade: roots stay locked while tips
    // gain small independent turbulence inside a travelling gust.
    result.turbulence = (flutter_noise - 0.5) * (0.035 + 0.085 * gust) * height_t;
    return result;
}

// Two seed-offset, advected noise fields replace the former short shared sine
// cycles, so rotor flutter never visibly restarts in unison across the field.
fn rotor_flutter_direction(world_xz: vec2<f32>, seed: f32) -> vec2<f32> {
    let time_a = vec2<f32>(terrain.time * 13.7, -terrain.time * 9.1);
    let time_b = vec2<f32>(-terrain.time * 7.3, terrain.time * 15.9);
    let a = clump_noise(world_xz * 0.65 + time_a + vec2<f32>(seed * 37.0, seed * 61.0), 0.38, 0x49c28e17u);
    let b = clump_noise(world_xz * 0.65 + time_b + vec2<f32>(seed * 71.0, seed * 23.0), 0.38, 0xb71d4a63u);
    let direction = vec2<f32>(a - 0.5, b - 0.5);
    return select(vec2<f32>(1.0, 0.0), normalize(direction), dot(direction, direction) > 0.0001);
}

fn hm_load(ix: i32, iz: i32) -> f32 {
    let x = clamp(ix, 0, i32(terrain.hm_width) - 1);
    let z = clamp(iz, 0, i32(terrain.hm_height) - 1);
    return textureLoad(heightmap, vec2<i32>(x, z), 0).x;
}

// TERRAIN-SMOOTH: twin of terrain.wgsl ts_height_offset, so the grass stands on the drawn ground.
fn ts_grass_offset(world_xz: vec2<f32>) -> f32 {
    let w = ts_weight(world_xz, terrain.smooth_w);
    if (w <= 0.0) {
        return 0.0;
    }
    let step = ts_coarse_step(terrain.land_grid, terrain.terrain_grid);
    let cg = terrain.terrain_grid * f32(step);
    let t = (world_xz - terrain.world_origin) / cg;
    let b = floor(t);
    var p: array<f32, 16>;
    for (var j = 0; j < 4; j++) {
        for (var i = 0; i < 4; i++) {
            p[j * 4 + i] = hm_load((i32(b.x) + i - 1) * step, (i32(b.y) + j - 1) * step);
        }
    }
    return w * ts_offset(p, t - b, cg, world_xz);
}

fn sample_height(world_xz: vec2<f32>) -> f32 {
    return sample_height_linear(world_xz) + ts_grass_offset(world_xz);
}

fn sample_height_linear(world_xz: vec2<f32>) -> f32 {
    let coord = (world_xz - terrain.world_origin) / terrain.terrain_grid;
    let cell = floor(coord);
    let f = coord - cell;
    let ix = i32(cell.x);
    let iz = i32(cell.y);
    let y00 = hm_load(ix, iz);
    let y01 = hm_load(ix + 1, iz);
    let y10 = hm_load(ix, iz + 1);
    let y11 = hm_load(ix + 1, iz + 1);
    if (f.x <= 1.0 - f.y) {
        return y00 + (y10 - y00) * f.y + (y01 - y00) * f.x;
    }
    return y10 + (y01 - y11) - (y10 - y11) * f.x - (y01 - y11) * f.y;
}

fn sample_normal(world_xz: vec2<f32>) -> vec3<f32> {
    let s = terrain.terrain_grid;
    let hx0 = sample_height_linear(world_xz - vec2<f32>(s, 0.0));
    let hx1 = sample_height_linear(world_xz + vec2<f32>(s, 0.0));
    let hz0 = sample_height_linear(world_xz - vec2<f32>(0.0, s));
    let hz1 = sample_height_linear(world_xz + vec2<f32>(0.0, s));
    return normalize(vec3<f32>(-(hx1 - hx0), 2.0 * s, -(hz1 - hz0)));
}

// Player/vehicle contact and the persistent track ring, resolved once per
// accepted blade. Returns xy = flatten direction, z = strength and w = the
// rotor-wash turbulence amount. Persistent tracks intentionally keep w at 0.
//
// This used to run per VERTEX in vs_grass/vs_grass_mid: a 96-iteration loop
// with a length() and two smoothsteps, repeated 60 times per near blade even
// though every input is the instance position. The shadow shader skipped it
// entirely, so flattened grass still cast upright shadows.
fn eval_flatten(world_xz: vec2<f32>) -> vec4<f32> {
    let interactor_delta = world_xz - vec2<f32>(grass.interactor_x, grass.interactor_z);
    let interactor_distance = length(interactor_delta);
    var strength = 0.0;
    var rotor_wash = 0.0;
    if (grass.interactor_radius > 0.01) {
        // A controlled helicopter encodes RPM as (1, 1.5]. Decode it before
        // applying the pressure, while ordinary player/vehicle contact keeps
        // its direct [0, 1] strength.
        let controlled_rotor = grass.interactor_strength > 1.001;
        let interactor_strength = select(grass.interactor_strength,
                                        (grass.interactor_strength - 1.0) * 2.0,
                                        controlled_rotor);
        strength = (1.0 - smoothstep(grass.interactor_radius * 0.25, grass.interactor_radius, interactor_distance)) *
            min(interactor_strength, 1.0);
        if (controlled_rotor) {
            rotor_wash = strength;
        }
    }
    var direction = select(vec2<f32>(0.0), interactor_delta / interactor_distance, interactor_distance > 0.001);
    // Contact stamps hold their full imprint and then recover over the last
    // third of their life, so a trail thins out instead of blinking away. The
    // lifetime is a setting rather than the former fixed 25-60 s, and the ring
    // is now consumed by distance walked rather than by elapsed time, so what
    // survives is a length of trail.
    let lifetime = max(grass.photo_mix.z, 5.0);
    let recover_from = lifetime * 0.66;
    // PERF-GRASS-TRACK-BOUNDS: a footprint's imprint is exactly 0 at or beyond its radius, so
    // outside the box round all of them the loop cannot change `strength` -- and it was most of
    // the mid placement's cost (0.66 of 0.85 ms at Durras), run for every placed card.
    let in_tracks = all(world_xz >= grass.track_bounds.xy) && all(world_xz <= grass.track_bounds.zw);
    for (var i = 0u; i < select(0u, 256u, in_tracks); i = i + 1u) {
        let track = grass.tracks[i];
        // GRASS-TRACKS: the stamped slots come first (grass/mod.rs packed_tracks), and a vehicle's
        // track or wheel line is stamped with a NEGATIVE radius: a flat belt pressed down hard.
        let radius = abs(track.radius);
        if (radius <= 0.01) { break; }
        if (track.age >= lifetime) { continue; }
        let heavy = track.radius < 0.0;
        let delta = world_xz - vec2<f32>(track.x, track.z);
        let distance = length(delta);
        let imprint = (1.0 - smoothstep(radius * select(0.20, 0.55, heavy), radius, distance)) *
            (1.0 - smoothstep(recover_from, lifetime, track.age)) * select(1.0, heavy_press(), heavy);
        if (imprint > strength) {
            strength = imprint;
            rotor_wash = 0.0;
            // A track crushes the plants into the ground where they stand; bent aside at full length
            // they would still cover the belt, and the tracks pressed into the soil would not show.
            direction = select(select(vec2<f32>(0.0), delta / distance, distance > 0.001), vec2<f32>(0.0), heavy);
        }
    }
    // Rotor wash spreads out from the rotor disc. It is deliberately steady:
    // downwash presses the field flat, it does not make the blades bounce.
    for (var i = 0u; i < 4u; i = i + 1u) {
        let wash = grass.downwash[i];
        if (wash.radius <= 0.01 || wash.strength <= 0.01) { continue; }
        let delta = world_xz - vec2<f32>(wash.x, wash.z);
        let distance = length(delta);
        let bend = (1.0 - smoothstep(wash.radius * 0.12, wash.radius, distance)) * wash.strength;
        // Prefer active rotor wash on equal pressure so a player helicopter's
        // normal controlled-vehicle footprint still receives turbulence.
        if (bend >= strength) {
            strength = bend;
            rotor_wash = bend;
            direction = select(vec2<f32>(0.0), delta / distance, distance > 0.001);
        }
    }
    return vec4<f32>(direction, strength, rotor_wash);
}

// How far a crushed plant is pressed down, as a fraction of its own height.
// 0.55 is the constant this replaces, so the default is the long-standing look.
fn imprint_depth() -> f32 {
    return clamp(grass.photo_mix.w, 0.0, 0.95);
}

// The same, for a photographed clump card. A card needs a MUCH stronger response
// than a blade to read as walked-on: one plate stands for a whole clump and is
// nearly two metres across, so tipping it the ~30 degrees that flattens a blade
// leaves an obviously upright bush. This lays it down and shortens it hard, which
// is what makes a photo-grass trail look like the procedural one.
fn imprint_depth_card() -> f32 {
    return min(0.95, imprint_depth() * 1.45);
}

// GRASS-TRACKS: how much harder a vehicle presses than a footprint -- down to 95 % of the plant's
// height whatever the footprint depth is set to.
fn heavy_press() -> f32 {
    return clamp(0.95 / max(imprint_depth(), 0.05), 1.0, 2.0);
}

// GRASS-TRACKS: the instance stores its crush HALVED (pack_flatten) so a vehicle's heavy press
// fits; an ordinary footprint decodes to 0..1 exactly as before, a vehicle line up to heavy_press().
fn unpack_crush(packed_y: u32) -> vec2<f32> {
    let c = unpack2x16unorm(packed_y);
    return vec2<f32>(c.x * 2.0, c.y);
}
// End GRASS-TRACKS helpers.

// Species layers in blade_atlas.rs: 0..4 grass, 4..6 weed, 6..8 flower.
const SPECIES_GRASS_END: u32 = 4u;
const SPECIES_WEED_END: u32 = 6u;

// Species, chosen per CLUMP rather than per blade. Two independent fields:
// a coarse one decides which GROUP a patch belongs to (so weeds and flowers
// appear in drifts, the way they actually grow), and a finer one varies the
// member within that group. Picking independently per blade would turn eight
// distinct silhouettes into uniform visual noise.
fn pick_species(world_xz: vec2<f32>) -> u32 {
    let weed = clamp(grass.species_mix.x, 0.0, 1.0);
    let flower = clamp(grass.species_mix.y, 0.0, 1.0 - weed);
    // Coarse patch field (~25 m) -> group.
    let group_noise = clump_noise(world_xz, 0.04, 0x6f2ad913u);
    // Finer field (~7 m) -> member of that group.
    let member = clump_noise(world_xz, 0.14, 0x2b91f4d7u);
    if (group_noise < flower) {
        return SPECIES_WEED_END + min(u32(member * f32(LAYERS - SPECIES_WEED_END)),
                                      LAYERS - SPECIES_WEED_END - 1u);
    }
    if (group_noise < flower + weed) {
        return SPECIES_GRASS_END + min(u32(member * f32(SPECIES_WEED_END - SPECIES_GRASS_END)),
                                       SPECIES_WEED_END - SPECIES_GRASS_END - 1u);
    }
    return min(u32(member * f32(SPECIES_GRASS_END)), SPECIES_GRASS_END - 1u);
}

// Per-species blade shape. Weeds are broader and shorter; flowers are narrower
// stems that must NOT taper away at the tip or the petal head would be drawn on
// a point. Returns (width scale, height scale, taper exponent).
// Legacy shape: three profiles for eight species, so the four grass species were
// geometrically IDENTICAL and only differed by texture. That is what "all the
// blades are the same shape" looks like from the outside. Kept as the blend
// target for variety = 0 so the old look is still exactly reachable.
fn species_shape_legacy(species: u32) -> vec3<f32> {
    if (species >= SPECIES_WEED_END) {
        // Flower: slim stem, taller, and a near-constant width so the head reads.
        return vec3<f32>(0.85, 1.15, 0.18);
    }
    if (species >= SPECIES_GRASS_END) {
        // Weed: broad flat leaf, shorter, blunt tip.
        return vec3<f32>(1.9, 0.82, 0.42);
    }
    return vec3<f32>(1.0, 1.0, 0.65);
}

// One profile per species: (width scale, height scale, taper exponent). The
// taper exponent is what actually reads as "a different kind of grass" -- a high
// exponent narrows to a needle, a low one keeps width to a blunt tip.
fn species_shape_varied(species: u32) -> vec3<f32> {
    switch (species) {
        // 0..4 grass: fine upright, stock, broad arching, tall wisp.
        // The taper EXPONENT decides whether this reads as grass or as a spike, and the values
        // here were far too high. width = pow(1 - t, exponent), so 0.65 is already down to 64%
        // width at mid-height -- a spear. A real blade holds most of its width up the stem and
        // gives it all up near the tip, which is a LOW exponent: 0.26 is still 83% at mid-height
        // and then falls away quickly.
        case 0u: { return vec3<f32>(0.74, 1.06, 0.34); }
        case 1u: { return vec3<f32>(1.00, 1.00, 0.26); }
        case 2u: { return vec3<f32>(1.34, 0.92, 0.20); }
        case 3u: { return vec3<f32>(0.62, 1.18, 0.46); }
        // 4..6 weed: broad flat leaf, then a shorter blunter one.
        case 4u: { return vec3<f32>(1.90, 0.82, 0.22); }
        case 5u: { return vec3<f32>(1.52, 0.70, 0.15); }
        // 6..8 flower: stem, then a taller thinner stem. Near-constant so a head can read.
        case 6u: { return vec3<f32>(0.85, 1.15, 0.12); }
        default: { return vec3<f32>(0.68, 1.32, 0.09); }
    }
}

// variety 0 reproduces the legacy three profiles exactly; 1 gives eight distinct
// ones. Blending rather than switching means the dev-tools slider is continuous
// and an A/B against the old look needs no rebuild.
fn species_shape_mixed(species: u32, variety: f32) -> vec3<f32> {
    return mix(species_shape_legacy(species), species_shape_varied(species), clamp(variety, 0.0, 1.0));
}

// RGB is the thin-blade transmission tint and W is authored thickness. Grass
// stays green-gold, broad weeds transmit more olive light, and flower stems are
// cooler and weaker instead of sharing one orange plastic backlight.
fn species_transmission(species: u32) -> vec4<f32> {
    switch (species) {
        case 0u: { return vec4<f32>(0.78, 0.90, 0.24, 0.72); }
        case 1u: { return vec4<f32>(0.66, 0.82, 0.18, 0.88); }
        case 2u: { return vec4<f32>(0.72, 0.86, 0.20, 1.00); }
        case 3u: { return vec4<f32>(0.84, 0.92, 0.30, 0.58); }
        case 4u: { return vec4<f32>(0.58, 0.72, 0.16, 1.18); }
        case 5u: { return vec4<f32>(0.62, 0.76, 0.18, 1.05); }
        case 6u: { return vec4<f32>(0.74, 0.84, 0.42, 0.50); }
        default: { return vec4<f32>(0.78, 0.88, 0.48, 0.44); }
    }
}

// GRS-VAR -- the meadow's per-clump LOOK, packed.w bits 12-15. Bits 0-2 (species), 3-10 (the
// surface's atlas run, which the native card decode reads) and 11 (the mid-ring flag) do not
// move. 0 is the look before GRS-VAR in every species group, so WGR_GRASS_VARIETY=0, which
// writes 0, is the old image exactly, and a native world (variety_on() false) never sees one.
//   grass  : 0 plain, 1 foxtail seed head, 2 short bent, 14 seeding fescue
//   weed   : 0 clover/broadleaf, 3 nettle, 4 thistle, 5 dock/sorrel
//   flower : 6 daisy, 7 poppy, 8 dandelion, 9 cornflower, 10 buttercup, 11 red clover,
//            12 yarrow, 13 cranesbill; 15 spare
// The colour comes from here, not from the blade atlas: on OFP the atlas is the photo leaf set
// and grass_shade keeps only its luminance relief, so a coloured atlas layer would never show.
// look_shape is mirrored literally by grass_shadow.wgsl (the tests compare the two).
const LOOK_SHIFT: u32 = 12u;
const LOOK_HEAD_BIT: u32 = 16u;
// GRS-VAR phase 3: this vertex belongs to a real flower head (ofp_near_vertex), not a blade.
const LOOK_HEAD_GEOM: u32 = 32u;

fn variety_on() -> bool {
    return grass.variety.x > 0.5 && grass.native.x <= 0.0 && grass.native2.w < 0.5;
}

fn instance_look(packed_w: u32) -> u32 { return (packed_w >> LOOK_SHIFT) & 15u; }

// Slot -> look id. Slots are what the weights index (a look id can sit in two groups: 0 is
// plain grass and clover): grass 0-3, weed 4-7, flower 8-15.
fn slot_look(slot: u32) -> u32 {
    switch (slot) {
        case 0u, 4u: { return 0u; }
        case 1u: { return 1u; }
        case 2u: { return 2u; }
        case 3u: { return 14u; }
        case 5u: { return 3u; }
        case 6u: { return 4u; }
        case 7u: { return 5u; }
        default: { return slot - 2u; }
    }
}

// The dry_patch mask at a point (same field and threshold, so the seed heads land where the
// field browns).
fn dry_patch_mask(world_xz: vec2<f32>) -> f32 {
    let amount = clamp(grass.look.y, 0.0, 1.0);
    if (amount <= 0.001) { return 0.0; }
    let field = clump_noise(world_xz, max(grass.look.z, 0.002), 0x93b5e1a7u);
    return smoothstep(1.0 - amount, 1.0 - amount * 0.05, field);
}

fn slot_weight(slot: u32, dry: f32) -> f32 {
    let w = max(grass.look_weights[slot / 4u][slot % 4u], 0.0);
    // Seeding grasses and dock take over where the meadow dries: x3 at the patch centre.
    let seeding = slot == 1u || slot == 3u || slot == 7u;
    return w * select(1.0, 1.0 + 2.0 * dry, seeding);
}

fn pick_look(world_xz: vec2<f32>, species: u32) -> u32 {
    if (!variety_on()) { return 0u; }
    // A drift field of its own (variety.w, ~11 m by default), folded so each look forms drifts
    // with a light sprinkle of its neighbours; the ~25 m group field in pick_species still
    // decides grass / weed / flower.
    let field = clump_noise(world_xz, clamp(grass.variety.w, 0.005, 1.0), 0x3c6ef372u);
    let h = fract(field * 3.0 + hash11(world_xz * 0.37 + vec2<f32>(5.3, 1.7)) * 0.3);
    var first = 0u;
    var count = 4u;
    if (species >= SPECIES_WEED_END) {
        first = 8u;
        count = 8u;
    } else if (species >= SPECIES_GRASS_END) {
        first = 4u;
    }
    let dry = dry_patch_mask(world_xz);
    var total = 0.0;
    for (var i = 0u; i < count; i = i + 1u) { total = total + slot_weight(first + i, dry); }
    if (total <= 0.0) { return slot_look(first); }
    let goal = h * total;
    var acc = 0.0;
    for (var i = 0u; i < count; i = i + 1u) {
        acc = acc + slot_weight(first + i, dry);
        if (goal < acc) { return slot_look(first + i); }
    }
    return slot_look(first + count - 1u);
}

// (width scale, height scale) on top of species_shape_mixed. (1, 1) for look 0.
fn look_shape(look: u32) -> vec2<f32> {
    switch (look) {
        case 1u: { return vec2<f32>(0.80, 1.18); }
        case 2u: { return vec2<f32>(0.80, 0.70); }
        case 3u: { return vec2<f32>(0.95, 1.30); }
        case 4u: { return vec2<f32>(1.15, 1.18); }
        case 5u: { return vec2<f32>(0.85, 1.38); }
        case 7u: { return vec2<f32>(1.00, 1.10); }
        case 8u: { return vec2<f32>(1.00, 0.72); }
        case 10u: { return vec2<f32>(1.00, 0.92); }
        case 14u: { return vec2<f32>(0.85, 1.12); }
        default: { return vec2<f32>(1.0, 1.0); }
    }
}

// Whole-blade albedo multiplier: nettle darker and bluer, thistle grey-green, dock warm.
fn look_tint(look: u32) -> vec3<f32> {
    switch (look) {
        case 2u: { return vec3<f32>(0.92, 1.02, 0.96); }
        case 3u: { return vec3<f32>(0.72, 0.90, 0.80); }
        case 4u: { return vec3<f32>(1.02, 1.00, 1.10); }
        case 5u: { return vec3<f32>(1.08, 0.96, 0.84); }
        default: { return vec3<f32>(1.0); }
    }
}

struct LookHead {
    colour: vec3<f32>,
    // Disc floret colour (kind 0 only).
    centre: vec3<f32>,
    // Share of the blade, from the tip, the head occupies; 0 = no head.
    fraction: f32,
    // 0 = a disc flower seen side-on, 1 = a spike / panicle filling the head region.
    kind: f32,
};

// Linear albedo before the head brightness lane (variety.y): real-world reflectance ratios
// against the meadow's green ramp, muted by that lane.
fn look_head(look: u32) -> LookHead {
    var h: LookHead;
    h.colour = vec3<f32>(0.0);
    h.centre = vec3<f32>(0.0);
    h.fraction = 0.0;
    h.kind = 0.0;
    switch (look) {
        case 1u: { h.colour = vec3<f32>(0.42, 0.37, 0.18); h.fraction = 0.24; h.kind = 1.0; }
        case 4u: { h.colour = vec3<f32>(0.40, 0.14, 0.40); h.fraction = 0.12; h.kind = 1.0; }
        case 5u: { h.colour = vec3<f32>(0.20, 0.09, 0.05); h.fraction = 0.34; h.kind = 1.0; }
        case 6u: { h.colour = vec3<f32>(0.74, 0.74, 0.68); h.centre = vec3<f32>(0.78, 0.55, 0.06); h.fraction = 0.18; }
        case 7u: { h.colour = vec3<f32>(0.62, 0.06, 0.03); h.centre = vec3<f32>(0.04, 0.03, 0.03); h.fraction = 0.20; }
        case 8u: { h.colour = vec3<f32>(0.82, 0.60, 0.03); h.centre = vec3<f32>(0.78, 0.50, 0.02); h.fraction = 0.20; }
        case 9u: { h.colour = vec3<f32>(0.10, 0.18, 0.62); h.centre = vec3<f32>(0.20, 0.10, 0.40); h.fraction = 0.17; }
        case 10u: { h.colour = vec3<f32>(0.86, 0.68, 0.04); h.centre = vec3<f32>(0.70, 0.62, 0.10); h.fraction = 0.15; }
        case 11u: { h.colour = vec3<f32>(0.56, 0.14, 0.30); h.centre = vec3<f32>(0.48, 0.10, 0.26); h.fraction = 0.16; }
        case 12u: { h.colour = vec3<f32>(0.64, 0.62, 0.54); h.fraction = 0.16; h.kind = 1.0; }
        case 13u: { h.colour = vec3<f32>(0.36, 0.22, 0.58); h.centre = vec3<f32>(0.62, 0.52, 0.66); h.fraction = 0.16; }
#ifdef GRASS_LOOK2
        // GRASS-LOOK2: a ripe panicle is buff straw (the Fab tundra / wild-grass heads); the
        // flowering mauve read as magenta stubble across the whole field.
        case 14u: { h.colour = vec3<f32>(0.40, 0.33, 0.21); h.fraction = 0.30; h.kind = 1.0; }
#else
        case 14u: { h.colour = vec3<f32>(0.30, 0.19, 0.20); h.fraction = 0.30; h.kind = 1.0; }
#endif
        default: {}
    }
    return h;
}

// The flat varying a blade carries: its clump's look, plus LOOK_HEAD_BIT when this blade of the
// clump bears the head (a variety.z share of them -- every blade of a flower clump flowering
// reads as a bouquet, not a meadow).
fn blade_look(inst: vec4<f32>, inst_packed: vec4<u32>, blade: u32, near: bool) -> u32 {
#ifdef GRASS_LOOK2
    // GRASS-LOOK2: bits 8-15 carry this blade's own 8-bit hash, so the fragment can tell the
    // blades of one clump apart (colour, dead blades, dieback). Bits 0-5 are untouched.
    let bits = look2_blade_bits(inst, blade);
#else
    let bits = 0u;
#endif
    let look = instance_look(inst_packed.w);
    if (look == 0u || look_head(look).fraction <= 0.0) { return look | bits; }
    // Near-ring disc flowers carry real heads (ofp_near_vertex); their stems stay green.
    if (near && near_head_count(look) > 0u) { return look | bits; }
#ifdef GRASS_LOOK2
    // Near-ring weeds are broadleaf rosettes / clover (look2_broadleaf_vertex): no head on a leaf.
    let sp = inst_packed.w & 7u;
    if (near && sp >= SPECIES_GRASS_END && sp < SPECIES_WEED_END) { return look | bits; }
    // The tall culms (look2_panicle_height) are the ones that carry the panicle.
    if (near && (look == 1u || look == 14u) && sp < SPECIES_GRASS_END) {
        return look | select(0u, LOOK_HEAD_BIT, (blade % 2u) == 0u) | bits;
    }
#endif
    let h = hash11(inst.xz + vec2<f32>(f32(blade) * 37.0 + 2.0, f32(blade) * 5.0 + 61.0));
    return look | select(0u, LOOK_HEAD_BIT, h < clamp(grass.variety.z, 0.0, 1.0)) | bits;
}

// GRASS-LOOK2 ------------------------------------------------------------------------------------
// The Fab/Megascans meadow clumps (Wild Grass, Grass Clumps, Tundra Grass) read as real grass at no
// more geometry than ours mostly through COLOUR: within one clump every blade has its own value and
// hue, a share of the blades are dead straw (more of them where the meadow dries), and the tips die
// back. Ours gave the whole clump one colour. These are fragment-only terms on the existing blades;
// geometry, vertex count and texture taps are unchanged. Inspiration only -- no Fab data is used.
const LOOK2_BLADE_SHIFT: u32 = 8u;
// The mid ring is vertex/primitive-bound, so this is three ALU ops, no sin(): the clump's random
// seed (inst.w, uniform 0..1) stepped by the golden ratio per blade -- every blade of a clump gets
// a different, well-spread value, and neighbouring clumps differ through their seeds.
fn look2_blade_bits(inst: vec4<f32>, blade: u32) -> u32 {
    let h = fract(inst.w * 7.31 + f32(blade) * 0.6180340);
    return min(u32(h * 256.0), 255u) << LOOK2_BLADE_SHIFT;
}
// Share of dead blades: a few everywhere, about a third in the middle of a dry patch.
// Round 3 (owner's reference: lush green, a few straw blades for variation): 1 % + 5 % in a dry
// patch. GRASS_LOOK2_ROUND1 (WGR_GRASS_LOOK2_GRADE=0) keeps the round-1 look for an A/B.
#ifdef GRASS_LOOK2_ROUND1
fn look2_dead_share(dry: f32) -> f32 { return 0.05 + 0.20 * dry; }
#else
fn look2_dead_share(dry: f32) -> f32 { return 0.01 + 0.05 * dry; }
#endif
// A dead blade's straw keeps a little of the live blade's luminance structure (photo relief).
fn look2_straw(albedo: vec3<f32>, height_t: f32) -> vec3<f32> {
    let luma = dot(albedo, vec3<f32>(0.2126, 0.7152, 0.0722));
    return vec3<f32>(0.46, 0.38, 0.19) * (0.18 + 0.20 * height_t + 1.0 * luma);
}
// `detail` is the blade's resolved width (blade_shading_detail): unresolved ribbons take the
// expected value of the per-blade terms instead of their per-pixel draw, so far grass does not
// sparkle, and the field's mean colour does not change with distance.
fn look2_blade_albedo(albedo: vec3<f32>, look_word: u32, height_t: f32, dry: f32, detail: f32) -> vec3<f32> {
    let h = f32((look_word >> LOOK2_BLADE_SHIFT) & 255u) * (1.0 / 255.0);
    let h2 = fract(h * 13.731 + 0.217);
    let h3 = fract(h * 71.137 + 0.631);
    let share = look2_dead_share(dry);
    let straw = look2_straw(albedo, height_t);
    // Live blade: value +-15%, hue from warm yellow-green to cool blue-green.
    let value = mix(0.85, 1.15, h2);
    let hue = mix(vec3<f32>(1.07, 1.0, 0.84), vec3<f32>(0.93, 1.0, 1.10), h3);
    // Tip dieback: the top fifth of a blade yellows, by a per-blade amount.
    let tip = smoothstep(0.78, 1.0, height_t) * mix(0.10, 0.45, h3);
    let dead = select(0.0, 1.0, h < share) * mix(0.70, 1.0, height_t);
    let drawn = mix(albedo * value * hue, straw, max(dead, tip * LOOK2_TIP_STRAW));
    // Expected value: E[value*hue] ~ (1, 1, 0.97); E[tip] = tip curve at mean 0.40; E[dead] = share.
    let tip_mean = smoothstep(0.78, 1.0, height_t) * 0.275 * LOOK2_TIP_STRAW;
    let dead_mean = share * mix(0.70, 1.0, height_t);
    let mean = mix(albedo * vec3<f32>(1.0, 1.0, 0.97), straw, clamp(dead_mean + tip_mean * (1.0 - dead_mean), 0.0, 1.0));
    return mix(mean, drawn, clamp(detail, 0.0, 1.0));
}
// The photographed layer's own colour, as a ratio to its layer mean: the dry tip, brown flecks and
// paler midrib of the CC0 blade, on top of the procedural ramp (which keeps the meadow's palette).
fn look2_layer_chroma(sampled: vec3<f32>, layer_mean: vec4<f32>) -> vec3<f32> {
    if (layer_mean.w <= 0.0) { return vec3<f32>(1.0); }
    let luma_w = vec3<f32>(0.2126, 0.7152, 0.0722);
    let s = sampled / max(dot(sampled, luma_w), 0.004);
    let m = layer_mean.rgb / max(dot(layer_mean.rgb, luma_w), 0.004);
    return clamp(s / max(m, vec3<f32>(0.02)), vec3<f32>(0.6), vec3<f32>(1.6));
}
// The real sun's share on OFP blades. 1.0 is physically "grass albedo under the sun", but the OFP
// ground textures are far brighter than real turf, so at 1.0 the meadow out-shone its lawn, bleached
// to cream and dragged the auto exposure (and sky) down ~1.5 EV. Tuned on the Everon meadow so the
// field sits just under the lawn and the exposure barely moves.
const LOOK2_SUN_GAIN: f32 = 0.38;
// Chlorophyll green, not grey: saturation about luma for the OFP blade albedo.
const LOOK2_SATURATION: f32 = 1.45;
// Flower heads (albedo 0.6-0.8) blew out to bloom glints under the real sun.
const LOOK2_HEAD_GAIN: f32 = 0.8;
// Round 2 grade toward the owner's reference meadow (toni-forest f_011, lower third mean sRGB
// (68, 83, 23): a saturated yellow-green, R/G 0.64 and B/G 0.10 in linear). The round-1 meadow
// was (114, 121, 76): straw-beige, R/G 0.88, B/G 0.38. Linear albedo gains, after saturation.
// Round 2 (0.55, 0.80, 0.30) moved the meadow only to (115, 124, 62); round 3 goes further.
#ifdef GRASS_LOOK2_ROUND1
const LOOK2_GRADE: vec3<f32> = vec3<f32>(1.0, 1.0, 1.0);
const LOOK2_TIP_STRAW: f32 = 0.6;
const LOOK2_GRADE_SATURATION: f32 = 1.0;
#else
const LOOK2_GRADE: vec3<f32> = vec3<f32>(0.36, 0.66, 0.14);
// How far a dying tip goes to straw (round 1: 0.6).
const LOOK2_TIP_STRAW: f32 = 0.15;
// Extra chlorophyll saturation about luma, after the grade.
const LOOK2_GRADE_SATURATION: f32 = 1.35;
#endif
// End GRASS-LOOK2 --------------------------------------------------------------------------------

// Applied to the finished OFP albedo, after the green-pivot grading (which would turn a petal
// muddy). `uv_x` runs 0..1 across the ribbon, `t` 0 at the root and 1 at the tip.
fn look_albedo(albedo: vec3<f32>, look_word: u32, uv: vec2<f32>, t: f32, seed: f32) -> vec3<f32> {
    let look = look_word & 15u;
    if ((look_word & LOOK_HEAD_GEOM) != 0u) { return head_disc_albedo(look, uv, seed); }
    let uv_x = uv.x;
    let tinted = albedo * look_tint(look);
    if ((look_word & LOOK_HEAD_BIT) == 0u) { return tinted; }
    let head = look_head(look);
    let start = 1.0 - head.fraction;
    if (t <= start) { return tinted; }
    let hv = (t - start) / max(head.fraction, 0.01);
    var cover = smoothstep(0.0, 0.25, hv);
    var colour = head.colour;
    if (head.kind < 0.5) {
        // A disc seen side-on across the ribbon; its middle is the disc floret.
        let d = length(vec2<f32>(uv_x * 2.0 - 1.0, (hv - 0.55) * 2.2));
        cover = 1.0 - smoothstep(0.80, 1.0, d);
        colour = mix(head.colour, head.centre, 1.0 - smoothstep(0.22, 0.40, d));
    }
    return mix(tinted, colour * clamp(grass.variety.y, 0.0, 2.0) * (0.9 + 0.2 * seed), cover);
}

// In daylight backlight, blue sky fill used to dominate the shaded grass side.
// Move that fill towards neutral warm light at unchanged luminance; keep the
// nighttime sky and the direct/transmitted sunlight untouched.
fn grass_sky_fill(n: vec3<f32>, view_dir: vec3<f32>, light_dir: vec3<f32>) -> vec3<f32> {
    let sky = sky_irradiance(n);
    let luma = dot(sky, vec3<f32>(0.2126, 0.7152, 0.0722));
    let warm = vec3<f32>(1.02, 1.0, 0.90);
    let neutral = warm * luma / dot(warm, vec3<f32>(0.2126, 0.7152, 0.0722));
    // Day is judged from the true sun height, whichever sign grass_light_dir uses: on OFP the
    // legacy sign put light_dir BELOW the horizon at noon, so this read as night.
    let daylight = smoothstep(-0.02, 0.15, -frame.sun_dir_world.y);
    // In every view direction, not only "backlit": inside a meadow the shaded side of a blade sees
    // mostly other blades and ground, not open sky. Gating it on backlight made the field turn
    // blue whenever the view swung away from that direction -- on OFP, where grass keeps the
    // legacy sun sign, that was every view TOWARDS the sun.
    return mix(sky, neutral, daylight * 0.65);
}

// `geo` carries the surface's atlas run in bits 23-30 (see the geography word
// layout in TerrainWgpu.cpp); it is moved into packed.w bits 3-10 so the vertex
// shader can read it from the instance it already loads.
fn pack_flatten(flatten: vec4<f32>, species: u32, geo: u32) -> vec4<u32> {
    let first = (geo >> 23u) & 31u;
    let count = (geo >> 28u) & 7u;
    return vec4<u32>(pack2x16snorm(clamp(flatten.xy, vec2<f32>(-1.0), vec2<f32>(1.0))),
                     pack2x16unorm(vec2<f32>(clamp(flatten.z * 0.5, 0.0, 1.0), clamp(flatten.w, 0.0, 1.0))),
                     0u, (species & 7u) | (first << 3u) | (count << 8u));
}

// The player helicopter uses an elevated interactor strength as a rotor marker.
// Re-evaluate that marker at draw time as well as caching it in the instance:
// this guarantees active downwash keeps moving even when a persistent track
// later becomes the strongest flattening source for the same blade.
fn active_rotor_wash(world_xz: vec2<f32>, crush: f32, cached_wash: f32) -> f32 {
    if (grass.interactor_strength <= 1.001 || grass.interactor_radius <= 0.01) {
        return cached_wash;
    }
    let delta = world_xz - vec2<f32>(grass.interactor_x, grass.interactor_z);
    let distance = length(delta);
    let live_wash = (1.0 - smoothstep(grass.interactor_radius * 0.18, grass.interactor_radius, distance)) * min(crush, 1.0);
    return max(cached_wash, live_wash);
}

@compute @workgroup_size(8, 8, 1)
fn cs_place(@builtin(global_invocation_id) gid: vec3<u32>) {
    let grid_dim = u32(max(grass.place.x, 8.0));
    if (gid.x >= grid_dim || gid.y >= grid_dim || grass.enabled < 0.5) { return; }
    // Six ribbons replace the old two crossed ribbons, so one clump covers
    // roughly three former cells and stays within the established vertex budget.
    //
    // This spacing is deliberately INDEPENDENT of near_radius: the grid is sized
    // to the radius instead (see NEAR_GRID_MAX in grass/mod.rs). Deriving spacing
    // from the radius kept the accepted count constant, so the slider only ever
    // thinned the field -- and made the disc around the player sparser than the
    // fixed-spacing mid ring beyond it.
    //
    // Photo cards do NOT use the blade spacing at all -- see card_placement_spacing.
    let near_spacing = near_placement_spacing();
    let half = f32(grid_dim) * 0.5;
    let snap = floor(frame.cam_pos.xz / near_spacing) * near_spacing;
    let cell = vec2<f32>(f32(gid.x) - half, f32(gid.y) - half);
    let cell_world = snap + cell * near_spacing;
    let cell_id = vec2<i32>(floor(cell_world / near_spacing));
    let seed = hash_cell01(cell_id, 0x4d2f91c3u);
    // ±0.925 cells: candidates may cross their nominal cell boundaries, so
    // the dense field has no obvious square lattice or marching rows.
    let jitter = (hash_cell2(cell_id, 0x19a8b437u) - vec2<f32>(0.5)) * (near_spacing * 1.85);
    let world_xz = cell_world + jitter;
    let delta = world_xz - frame.cam_pos.xz;
    // RFG-160: a native world's tufts thin with distance (native_tuft_thinned) before anything
    // costlier is evaluated; past the ring nothing survives the dissolve below anyway.
    if (native_tufts_on()) {
        if (length(delta) > grass.near_radius || native_tuft_thinned(cell_id, length(delta))) { return; }
    }
    let coverage = min(grass.density, 1.0) * clamp(grass.lod_density.x, 0.0, 1.0) * density_field(world_xz);
    if (seed > coverage) { return; }
    // Dissolve out over the last `band` metres instead of stopping dead on the
    // near radius; cs_place_mid fades in across exactly the same band.
    //
    // Capped at HALF the radius, which matters the moment the radius is derived
    // rather than dialled. The dissolve band is a fixed 30 m by default, so a
    // near radius below 30 m made `max(near_radius - band, 0)` collapse to 0 and
    // the ring dissolved from the CAMERA outward -- full density only exactly at
    // the eye, and mean presence over the ring falling from 55% to 24%. The old
    // fixed 83 m radius always exceeded the band, so this could never fire; the
    // projected-size clamp is what exposed it, and it is a latent bug in its own
    // right that any short near radius would have hit.
    let band = min(lod_band(), grass.near_radius * 0.5);
    let distance = length(delta);
    let near_fade = 1.0 - smoothstep(max(grass.near_radius - band, 0.0), grass.near_radius, distance);
    if (!lod_dissolve(cell_id, near_fade)) { return; }
    let map_max = terrain.world_origin + vec2<f32>(f32(terrain.hm_width - 1u), f32(terrain.hm_height - 1u)) * terrain.terrain_grid;
    if (any(world_xz < terrain.world_origin) || any(world_xz >= map_max)) { return; }
    let geocell = clamp(vec2<i32>(floor((world_xz - terrain.world_origin) / terrain.land_grid)), vec2<i32>(0), vec2<i32>(i32(terrain.land_range) - 1));
    let geo = textureLoad(geography, geocell, 0).x;
    // C++ marks only cells whose base terrain texture is a named grass material.
    // This prevents the procedural pass from treating clear desert or dirt as grass.
    // Exclude water, roads/tracks, forest areas, and hard building/obstacle
    // cells. Bit 2 (`full`) is intentionally NOT excluded: legacy Everon
    // marks broad normal ground with it, so rejecting it removes every blade
    // despite the surface being valid grass terrain.
    // Blocked cells (roads, buildings, water) stay bare; meadow margins thin out instead of
    // ending on the cell's square edge (grass_edge_presence).
    let presence = grass_edge_presence(world_xz, geo) * grass_exclusion_presence(world_xz);
    if (presence <= 0.0 || hash_cell01(cell_id, 0x6d2b79f5u) >= presence * presence) { return; }
    if (authored_thinned(cell_id, geo)) { return; }
    // Cards only: the card coverage (map's own where authored, else card_look.x).
    if (cards_on_near() && card_thinned(cell_id, geo)) { return; }
    // RFG-116: blades only where the cell's surface names a PlantMat. A Reforger forest or dirt
    // floor grows its clutter (needles, ferns, moss) on the card ring and no grass at all.
    if (!cards_on_near() && cell_skips_blades(geo)) { return; }
    let y = sample_height(world_xz);
    if (in_terrain_hole(vec3<f32>(world_xz.x, y, world_xz.y))) { return; } // preserve ground above a bounded cave mouth
    if (on_crater_soil(world_xz) || burnt_ground(world_xz)) { return; }
    if (y <= terrain.sea_level + 0.35) { return; }
    let normal = sample_normal(world_xz);
    if (normal.y < 0.70) { return; }
    let rel = vec3<f32>(world_xz.x, y, world_xz.y) - frame.cam_pos.xyz;
    let clip = frame.proj * frame.view * vec4<f32>(rel, 1.0);
    if (clip.w <= 0.0 || abs(clip.x) > clip.w * 1.15 || abs(clip.y) > clip.w * 1.15) { return; }
    let out_index = atomicAdd(&placement_count[0], 1u);
    if (out_index >= MAX_INSTANCES) {
        // The counter is copied straight into the indirect instance count, so an
        // overflowing count would ask the draw for instances the buffer does not
        // hold. Pin it at capacity; only overflowing threads pay for this.
        atomicMin(&placement_count[0], MAX_INSTANCES);
        return;
    }
    instances[out_index].pos_seed = vec4<f32>(world_xz.x, y, world_xz.y, seed);
    let species = pick_species(world_xz);
    var packed = pack_flatten(eval_flatten(world_xz), species, geo);
    packed.w |= pick_look(world_xz, species) << LOOK_SHIFT;
    // The margin is shorter as well as sparser.
    packed.z = pack_lod_fade_edge(near_fade, presence);
    instances[out_index].packed = packed;
}

// The middle ring uses a stable half-density grid and opaque multi-blade clumps.
// It bridges the detailed near clumps and distant coverage without any
// camera-facing tile swap or frame-to-frame randomisation.
// PERF-GRASS-VIEW-PREFILTER: can a candidate at `xz` pass the placement view test at ANY ground
// height the terrain can have? Clip coordinates are linear in height, so if both ends of the
// [lowest, highest] segment lie outside the same frustum plane, every height between does too
// and the real test (after sample_height) would reject it. Tested at 1.16 against the real
// test's 1.15 (and w < -0.01 against w <= 0), so rounding can never reject a candidate the real
// test keeps: the placed set is unchanged, only the sample_height of rejected ones is saved.
fn place_may_be_visible(xz: vec2<f32>) -> bool {
    if (grass.height_bounds.z < 0.5) { return true; }
    let vp = frame.proj * frame.view;
    let a = vp * vec4<f32>(xz.x - frame.cam_pos.x, grass.height_bounds.x - frame.cam_pos.y, xz.y - frame.cam_pos.z, 1.0);
    let b = vp * vec4<f32>(xz.x - frame.cam_pos.x, grass.height_bounds.y - frame.cam_pos.y, xz.y - frame.cam_pos.z, 1.0);
    if (a.w < -0.01 && b.w < -0.01) { return false; }
    if (a.x > a.w * 1.16 && b.x > b.w * 1.16) { return false; }
    if (-a.x > a.w * 1.16 && -b.x > b.w * 1.16) { return false; }
    if (a.y > a.w * 1.16 && b.y > b.w * 1.16) { return false; }
    if (-a.y > a.w * 1.16 && -b.y > b.w * 1.16) { return false; }
    return true;
}

@compute @workgroup_size(8, 8, 1)
fn cs_place_mid(@builtin(global_invocation_id) gid: vec3<u32>) {
    let mid_grid_dim = u32(max(grass.place.y, 8.0));
    if (gid.x >= mid_grid_dim || gid.y >= mid_grid_dim || grass.enabled < 0.5) { return; }
    let mid_end = mid_ring_end();
    if (mid_end <= grass.near_radius) { return; }
    // Radius controls coverage only: this spacing is fixed and the grid is sized
    // from the radius instead, so mid density is unchanged all the way to 400 m.
    // Photo cards place on the card grid instead (card_placement_spacing).
    let mid_spacing = mid_placement_spacing();
    let half = f32(mid_grid_dim) * 0.5;
    let snap = floor(frame.cam_pos.xz / mid_spacing) * mid_spacing;
    let cell = vec2<f32>(f32(gid.x) - half, f32(gid.y) - half);
    let cell_world = snap + cell * mid_spacing;
    let cell_id = vec2<i32>(floor(cell_world / mid_spacing));
    let seed = hash_cell01(cell_id, 0x37c4a51du);
    let jitter = (hash_cell2(cell_id, 0x9426d87bu) - vec2<f32>(0.5)) * (mid_spacing * 1.85);
    let world_xz = cell_world + jitter;
    let delta = world_xz - frame.cam_pos.xz;
    let distance2 = dot(delta, delta);
    // The SAME cap cs_place applies. The two rings are complementary -- near
    // thins out across exactly the band mid thickens in across -- so if only one
    // of them clamped, a short near radius would leave the pair either
    // double-covering or under-covering the join.
    let band = min(lod_band(), grass.near_radius * 0.5);
    // A small overlap avoids a bare annulus at the detailed/mid and mid/far
    // joins; the dissolve band widens that overlap into a real crossfade.
    let mid_start = select(max(0.0, grass.near_radius - mid_spacing * 1.5 - band), 0.0, mid_cards_from_camera());
    if (distance2 < mid_start * mid_start || distance2 > mid_end * mid_end) { return; }
    let map_max = terrain.world_origin + vec2<f32>(f32(terrain.hm_width - 1u), f32(terrain.hm_height - 1u)) * terrain.terrain_grid;
    if (any(world_xz < terrain.world_origin) || any(world_xz >= map_max)) { return; }
    // PERF (2026-10-14): the view test FIRST. The ring is a whole disc round the camera
    // and the frustum sees a wedge of it, so most of its ~3 million candidates used to run
    // the coverage noise, the geography neighbourhood, the road/footprint distance loop
    // and the normal fetch only to be thrown away here. Every test in this function is a
    // side-effect-free predicate of the candidate until the atomicAdd, so their order
    // cannot change which blades are placed -- only how much work the rejected ones do.
    if (!place_may_be_visible(world_xz)) { return; }
    let y = sample_height(world_xz);
    let rel = vec3<f32>(world_xz.x, y, world_xz.y) - frame.cam_pos.xyz;
    let clip = frame.proj * frame.view * vec4<f32>(rel, 1.0);
    if (clip.w <= 0.0 || abs(clip.x) > clip.w * 1.15 || abs(clip.y) > clip.w * 1.15) { return; }
    let coverage = min(grass.density, 1.0) * clamp(grass.lod_density.y, 0.0, 1.0) * density_field(world_xz);
    if (seed > coverage) { return; }
    // Fade IN as the near ring fades out, and OUT as the far ring fades in.
    let distance = sqrt(distance2);
    let fade_in = select(smoothstep(mid_start, max(mid_start, grass.near_radius), distance), 1.0, mid_cards_from_camera());
    let fade_out = 1.0 - smoothstep(max(mid_end - band, mid_start), mid_end, distance);
    let mid_fade = min(fade_in, fade_out);
    if (!lod_dissolve(cell_id, mid_fade)) { return; }
    if (mid_screen_thinned(cell_id, distance)) { return; }
    let geocell = clamp(vec2<i32>(floor((world_xz - terrain.world_origin) / terrain.land_grid)), vec2<i32>(0), vec2<i32>(i32(terrain.land_range) - 1));
    let geo = textureLoad(geography, geocell, 0).x;
    let presence = grass_edge_presence(world_xz, geo) * grass_exclusion_presence(world_xz);
    if (presence <= 0.0 || hash_cell01(cell_id, 0x6d2b79f5u) >= presence * presence) { return; }
    if (authored_thinned(cell_id, geo)) { return; }
    // Cards only: the card coverage (map's own where authored, else card_look.x).
    if (cards_on_mid() && card_thinned(cell_id, geo)) { return; }
    if (cards_on_mid() && card_yields_to_mesh(world_xz, distance, geo)) { return; }
    if (in_terrain_hole(vec3<f32>(world_xz.x, y, world_xz.y))) { return; } // preserve ground above a bounded cave mouth
    if (on_crater_soil(world_xz) || burnt_ground(world_xz)) { return; }
    if (y <= terrain.sea_level + 0.35 || sample_normal(world_xz).y < 0.70) { return; }
    let out_index = atomicAdd(&placement_count[0], 1u);
    if (out_index >= MAX_MID_INSTANCES) {
        atomicMin(&placement_count[0], MAX_MID_INSTANCES);
        return;
    }
    instances[out_index].pos_seed = vec4<f32>(world_xz.x, y, world_xz.y, seed);
    let species = pick_species(world_xz);
    var packed = pack_flatten(eval_flatten(world_xz), species, geo);
    packed.z = pack_lod_fade_edge(mid_fade, presence);
    packed.w |= (1u << 11u) | (pick_look(world_xz, species) << LOOK_SHIFT);
    instances[out_index].packed = packed;
}

// Coarse outer ring: a terrain-conforming coverage field. This follows the
// reference project's distance-LOD principle without visible CPU tile
// relocation or hard mesh swaps at tile borders.
@compute @workgroup_size(8, 8, 1)
fn cs_place_far(@builtin(global_invocation_id) gid: vec3<u32>) {
    if (gid.x >= FAR_GRID_DIM || gid.y >= FAR_GRID_DIM || grass.enabled < 0.5) { return; }
    // The outer edge dissolves over `band` metres BEYOND the requested radius,
    // never inside it: fading inward would quietly shorten the draw distance the
    // slider asks for. So the candidate grid has to reach `far_radius + band`,
    // and the band is capped at a fraction of the radius so the short presets do
    // not dilate their spacing much (see the density note below).
    // Floored so the dissolve's two smoothstep edges can never coincide: the
    // Grass tab can set the band to 0, and `smoothstep(e, e, x)` is a division by
    // zero. At 1 mm the edge is hard again, which is what a 0 band asks for.
    let far_band = max(min(lod_band(), grass.far_radius * 0.10), 0.001);
    let far_end = grass.far_radius + far_band;
    // Keep the fixed 384x384 far candidate grid bounded even at the 5 km
    // developer radius: farther fields automatically use wider, cheaper cells.
    // The grid is a FIXED 384^2, so widening the reach costs no candidates, no
    // instances and no memory -- only a slightly wider cell, which thins the far
    // field by (1 + far_band/far_radius)^-2. At the default 30 m dissolve that is
    // -4.8% at the 1200 m flying preset, and the 0.10 cap bounds the worst case
    // at -17.4% for radii under 300 m, where the far ring is a minor contributor
    // anyway.
    let far_spacing = max(max(grass.spacing * 4.0, 1.0), far_end / (f32(FAR_GRID_DIM) * 0.5 - 1.0));
    let half = f32(FAR_GRID_DIM) * 0.5;
    let snap = floor(frame.cam_pos.xz / far_spacing) * far_spacing;
    let cell = vec2<f32>(f32(gid.x) - half, f32(gid.y) - half);
    let cell_world = snap + cell * far_spacing;
    let cell_id = vec2<i32>(floor(cell_world / far_spacing));
    let seed = hash_cell01(cell_id, 0xb1e4c025u);
    // Small stable jitter plus overlapping coverage tiles avoids regular rows
    // without leaving kilometre-scale holes in the distant field.
    let jitter = (hash_cell2(cell_id, 0x7b32d119u) - vec2<f32>(0.5)) * (far_spacing * 0.30);
    let world_xz = cell_world + jitter;
    let delta = world_xz - frame.cam_pos.xz;
    let distance2 = dot(delta, delta);
    // Start one coarse cell after the near ring; this avoids double-drawing
    // while keeping the LOD join visually continuous.
    let mid_end = mid_ring_end();
    let near_start = mid_end + far_spacing * 0.5;
    // Keep the outer ring visually continuous. It is still economical (one
    // triangle per tuft), but no longer becomes invisible just past 60 m.
    let far_coverage = grass.density * clamp(grass.lod_density.z, 0.0, 1.0) * density_field(world_xz);
    if (distance2 <= near_start * near_start || distance2 > far_end * far_end || seed > far_coverage) { return; }
    // Thicken in across the same band the mid ring thins out over, so the outer
    // proxy does not appear as a complete disc edge at one distance.
    //
    // And thin out again over the last band, which the mid ring has always done
    // (`fade_out` above) and this ring never did: it rejected everything past
    // `far_radius` outright, so the whole field ended on one hard circle. From
    // the air that circle is the horizon of the grass and it tracks the camera,
    // which is the same complaint as vegetation popping in.
    let band = lod_band();
    let distance = sqrt(distance2);
    let fade_in = smoothstep(near_start, near_start + band, distance);
    let fade_out = 1.0 - smoothstep(max(grass.far_radius, near_start), far_end, distance);
    let far_fade = min(fade_in, fade_out);
    if (!lod_dissolve(cell_id, far_fade)) { return; }
    let map_max = terrain.world_origin + vec2<f32>(f32(terrain.hm_width - 1u), f32(terrain.hm_height - 1u)) * terrain.terrain_grid;
    if (any(world_xz < terrain.world_origin) || any(world_xz >= map_max)) { return; }
    let geocell = clamp(vec2<i32>(floor((world_xz - terrain.world_origin) / terrain.land_grid)), vec2<i32>(0), vec2<i32>(i32(terrain.land_range) - 1));
    let geo = textureLoad(geography, geocell, 0).x;
    let presence = grass_edge_presence(world_xz, geo) * grass_exclusion_presence(world_xz);
    if (presence <= 0.0 || hash_cell01(cell_id, 0x6d2b79f5u) >= presence * presence) { return; }
    if (authored_thinned(cell_id, geo)) { return; }
    let y = sample_height(world_xz);
    if (in_terrain_hole(vec3<f32>(world_xz.x, y, world_xz.y))) { return; } // preserve ground above a bounded cave mouth
    if (on_crater_soil(world_xz) || burnt_ground(world_xz)) { return; }
    if (y <= terrain.sea_level + 0.35) { return; }
    let normal = sample_normal(world_xz);
    if (normal.y < 0.70) { return; }
    let rel = vec3<f32>(world_xz.x, y, world_xz.y) - frame.cam_pos.xyz;
    let clip = frame.proj * frame.view * vec4<f32>(rel, 1.0);
    if (clip.w <= 0.0 || abs(clip.x) > clip.w * 1.15 || abs(clip.y) > clip.w * 1.15) { return; }
    let out_index = atomicAdd(&placement_count[0], 1u);
    if (out_index >= MAX_FAR_INSTANCES) {
        atomicMin(&placement_count[0], MAX_FAR_INSTANCES);
        return;
    }
    instances[out_index].pos_seed = vec4<f32>(world_xz.x, y, world_xz.y, seed);
    // The outer coverage proxy is a ground-conforming quad: nothing to flatten.
    instances[out_index].packed = vec4<u32>(0u);
}

struct VsOut {
    @builtin(position) clip: vec4<f32>,
    @location(0) world_rel: vec3<f32>,
    @location(1) normal: vec3<f32>,
    @location(2) height_t: f32,
    @location(3) seed: f32,
    @location(4) wind_gust: f32,
    // .xy = blade UV (u across the ribbon, v = 1 - height_t), .z = archetype
    // layer, .w = texture strength (faded out by distance so sub-pixel blades
    // sample flat colour instead of sparkling).
    @location(5) blade_uv: vec4<f32>,
    // Constant on each ribbon, including its near-ring taper jitter.
    @location(6) @interpolate(flat) blade_taper: f32,
    // GRS-VAR: blade_look() -- the clump's look id | LOOK_HEAD_BIT. 0 everywhere else.
    @location(7) @interpolate(flat) look: u32,
};

// RFG-142: native tufts sway visibly in calm weather too. The live wind strength is speed x 0.2 x
// gain -- ~0.3 on a calm Everon day, which bent a 0.6 m tuft's tip 1-8 cm and read as frozen
// (owner: "no wind sway"). Floored like the trees' calm floor; stronger wind still scales it.
const NATIVE_TUFT_WIND_FLOOR: f32 = 0.8;

struct NativeTuftGeo {
    valid: bool,
    local: vec3<f32>,
    axis: vec3<f32>,
    up: vec3<f32>,
    u: f32,
    layer_index: u32,
    gust: f32,
};

// One Reforger PlantMat card's corner, relative to its instance, under the given wind lanes.
fn native_tuft_geometry(inst: vec4<f32>, inst_packed: vec4<u32>, card: u32, t: f32, left: bool,
                        lanes: WindLanes) -> NativeTuftGeo {
    var g: NativeTuftGeo;
    g.valid = false;
    // RFG-138: this cell's PlantMat set -- wheat on a crop field, Grass_02's own tufts on Grass_02.
    let run = instance_layer_run(inst_packed.w);
    let sets = blade_sets_on();
    let bset = select(0u, blade_set_of(run.x), sets && run.y > 0u);
    var p0 = vec4<f32>(grass.native_tuft.y, grass.native_tuft.z, grass.native_tuft.w, grass.native_tuft2.x);
    var p1 = vec4<f32>(grass.native_tuft2.y, grass.native_tuft2.z, 0.0, 0.0);
    if (sets) {
        p0 = grass.tuft_sets[bset * 2u];
        p1 = grass.tuft_sets[bset * 2u + 1u];
    }
    let cards = u32(clamp(p0.x, 1.0, 6.0));
    if (card >= cards) {
        return g;
    }
    let seed = inst.w;
    let pick = hash11(inst.xz + vec2<f32>(f32(card) * 31.0 + 5.0, f32(card) * 17.0 + 13.0));
    let layer = min(u32(pick * 8.0), 7u);
    var aspect = clamp(grass.tuft_aspect[layer / 4u][layer % 4u], 0.1, 6.0);
    var scale = clamp(grass.tuft_scale[layer / 4u][layer % 4u], 0.1, 4.0);
    if (sets) {
        aspect = clamp(grass.tuft_set_aspect[bset * 2u + layer / 4u][layer % 4u], 0.1, 6.0);
        scale = clamp(grass.tuft_set_scale[bset * 2u + layer / 4u][layer % 4u], 0.1, 4.0);
    }
    let jitter = hash11(inst.xz + vec2<f32>(f32(card) * 7.0 + 1.0, 41.0)) - 0.5;
    let height = max(p0.w, 0.01) * scale *
        (1.0 + jitter * 2.0 * clamp(p1.x, 0.0, 1.0)) * native_lod_height_scale(inst_packed.z);
    // RFG-160: thinned with distance in cs_place, widened here by the same distance.
    let widen = native_tuft_widen(length(inst.xz - frame.cam_pos.xz));
    let crush_dir = unpack2x16snorm(inst_packed.x);
    let crush = unpack_crush(inst_packed.y).x;
    let depth = imprint_depth();
    let crushed_height = height * (1.0 - depth * crush);
    let crush_bend = vec3<f32>(crush_dir.x, 0.0, crush_dir.y) * height * (depth * crush);
    // Crossed evenly over half a turn, the plant as a whole turned by its seed.
    let yaw = seed * 6.2831853 + f32(card) * (3.14159265 / f32(cards));
    g.axis = vec3<f32>(cos(yaw), 0.0, sin(yaw));
    let facing = vec3<f32>(-sin(yaw), 0.0, cos(yaw));
    let lean_rand = hash11(inst.xz + vec2<f32>(f32(card) * 11.0 + 3.0, 97.0));
    let zenith = radians(clamp(p0.y + (lean_rand - 0.5) * 2.0 * p0.z, -60.0, 60.0));
    g.up = vec3<f32>(0.0, cos(zenith), 0.0) + facing * sin(zenith);
    let wind = sample_wind_field_lanes(inst.xz, t, seed + pick, lanes);
    // The bend scales with the card's own height, so a 0.2 m stubble and a 0.6 m wheat head lean
    // by the same ANGLE (it was absolute metres, tuned for 0.6 m).
    let sway = max(lanes.strength, NATIVE_TUFT_WIND_FLOOR) * (height / 0.6);
    let wind_bend = vec3<f32>(wind.direction.x, 0.0, wind.direction.y) * sway *
        (0.035 + 0.21 * wind.gust + wind.turbulence) * (1.0 - depth * crush);
    g.u = select(1.0, 0.0, left);
    g.local = g.axis * ((g.u - 0.5) * height * aspect * widen) + g.up * (crushed_height * t) +
        (wind_bend + crush_bend) * (t * t);
    // RFG-138: set s owns array layers 16s..16s+7 (colour) and 16s+8.. (its SatMapBlendMask), so
    // native_sat_mask's +8 stays inside the set.
    g.layer_index = bset * 16u + layer;
    g.gust = wind.gust;
    g.valid = true;
    return g;
}

// RFG-117: one Reforger PlantMat plant. `native_tuft.y` crossed cards, each showing a WHOLE atlas
// tuft, as wide as the tuft's own rectangle is (tuft_aspect), as tall as Height x that rectangle's
// ScaleDistribution x HeightRandomOffset jitter, leaning Zenith +- ZenithRandomOffset degrees. No
// taper: the silhouette is the atlas alpha (fs_grass_native_tuft*). Card slots past the card count
// collapse outside clip space.
fn vs_native_tuft(inst: vec4<f32>, inst_packed: vec4<u32>, card: u32, t: f32, left: bool) -> VsOut {
    var out: VsOut;
    let g = native_tuft_geometry(inst, inst_packed, card, t, left, wind_lanes_now());
    if (!g.valid) {
        out.clip = vec4<f32>(2.0, 2.0, 2.0, 1.0);
        out.normal = vec3<f32>(0.0, 1.0, 0.0);
        return out;
    }
    let rel = inst.xyz + g.local - frame.cam_pos.xyz;
    out.clip = reverse_z(frame.proj * frame.view * vec4<f32>(rel, 1.0));
    out.world_rel = rel;
    out.normal = normalize(cross(g.axis, g.up));
    out.height_t = t;
    out.seed = inst.w;
    out.wind_gust = g.gust;
    out.blade_uv = vec4<f32>(g.u, 1.0 - t, f32(g.layer_index), blade_texture_strength(rel));
    out.blade_taper = 1.0;
    return out;
}

// RFG-142: motion vectors for the native near ring. Without them DLSS took every swaying tuft for
// a static surface and smeared it (the failure RFG-136 fixed for trees). Same geometry as
// vs_native_tuft, evaluated for this frame's wind lanes and the previous frame's; conventions as
// in velocity_obj.wgsl (jittered raster for the depth test, unjittered matrices for the motion,
// previous position relative to the previous camera, output = UV-space motion current -> previous).
struct GrassVelParams {
    jittered_vp: mat4x4<f32>,
    cur_vp: mat4x4<f32>,
    prev_vp: mat4x4<f32>,
    misc: vec4<f32>,           // x = relative depth tolerance
    cam_delta: vec4<f32>,      // cam_cur - cam_prev
    prev_wind: vec4<f32>,      // x = strength, y = direction (deg)
    prev_advection: vec4<f32>,
    prev_flutter: vec4<f32>,
};
@group(3) @binding(0) var<uniform> gvel: GrassVelParams;
@group(3) @binding(1) var gvel_scene_depth: texture_depth_2d;

struct GrassVelOut {
    @builtin(position) pos: vec4<f32>,
    @location(0) cur_clip: vec4<f32>,
    @location(1) prev_clip: vec4<f32>,
    @location(2) uv: vec3<f32>,
};

@vertex
fn vs_grass_velocity(@builtin(vertex_index) vertex_index: u32,
                     @builtin(instance_index) instance_index: u32) -> GrassVelOut {
    var out: GrassVelOut;
    out.pos = vec4<f32>(2.0, 2.0, 2.0, 1.0);
    if (!native_tufts_on()) {
        return vs_ofp_blade_velocity(vertex_index, instance_index);
    }
    let inst = instances[instance_index].pos_seed;
    let inst_packed = instances[instance_index].packed;
    let blade = vertex_index / VERTS_PER_NEAR_BLADE_UNIQUE;
    let packed = vertex_index % VERTS_PER_NEAR_BLADE_UNIQUE;
    let t = f32(packed / 2u) / f32(BLADE_SEGMENTS);
    let left = (packed % 2u) == 0u;
    let cur = native_tuft_geometry(inst, inst_packed, blade, t, left, wind_lanes_now());
    if (!cur.valid) {
        return out;
    }
    var prev_lanes: WindLanes;
    prev_lanes.strength = gvel.prev_wind.x;
    prev_lanes.direction = gvel.prev_wind.y;
    prev_lanes.advection = gvel.prev_advection;
    prev_lanes.flutter = gvel.prev_flutter;
    let prev = native_tuft_geometry(inst, inst_packed, blade, t, left, prev_lanes);
    let base = inst.xyz - frame.cam_pos.xyz;
    let cur_pos = vec4<f32>(base + cur.local, 1.0);
    let prev_pos = vec4<f32>(base + gvel.cam_delta.xyz + prev.local, 1.0);
    var raster = gvel.jittered_vp * cur_pos;
    raster.z = raster.w - raster.z;
    out.pos = raster;
    out.cur_clip = gvel.cur_vp * cur_pos;
    out.prev_clip = gvel.prev_vp * prev_pos;
    out.uv = vec3<f32>(cur.u, 1.0 - t, f32(cur.layer_index));
    return out;
}

// An OFP blade's motion (see ofp_blade): its uv.z is -1, the blade is cut by its geometry, not a
// card's alpha.
fn vs_ofp_blade_velocity(vertex_index: u32, instance_index: u32) -> GrassVelOut {
    var out: GrassVelOut;
    out.pos = vec4<f32>(2.0, 2.0, 2.0, 1.0);
    let inst = instances[instance_index].pos_seed;
    let inst_packed = instances[instance_index].packed;
    let blade = vertex_index / VERTS_PER_NEAR_BLADE_UNIQUE;
    let packed = vertex_index % VERTS_PER_NEAR_BLADE_UNIQUE;
    let row = packed / 2u;
    let left = (packed % 2u) == 0u;
    let cur = ofp_near_vertex(inst, inst_packed, blade, row, left, wind_lanes_now()).b;
    var prev_lanes: WindLanes;
    prev_lanes.strength = gvel.prev_wind.x;
    prev_lanes.direction = gvel.prev_wind.y;
    prev_lanes.advection = gvel.prev_advection;
    prev_lanes.flutter = gvel.prev_flutter;
    let prev = ofp_near_vertex(inst, inst_packed, blade, row, left, prev_lanes).b;
    let base = inst.xyz - frame.cam_pos.xyz;
    let cur_pos = vec4<f32>(base + cur.local, 1.0);
    let prev_pos = vec4<f32>(base + gvel.cam_delta.xyz + prev.local, 1.0);
    var raster = gvel.jittered_vp * cur_pos;
    raster.z = raster.w - raster.z;
    out.pos = raster;
    out.cur_clip = gvel.cur_vp * cur_pos;
    out.prev_clip = gvel.prev_vp * prev_pos;
    out.uv = vec3<f32>(0.0, 0.0, -1.0);
    return out;
}

@fragment
fn fs_grass_velocity(in: GrassVelOut) -> @location(0) vec2<f32> {
    // The card's own silhouette, as the colour pass cuts it (an OFP blade, uv.z < 0, has none).
    if (in.uv.z >= 0.0 && textureSampleLevel(blade_tex, blade_samp, in.uv.xy, blade_layer(in.uv.z), 0.0).a <
        tuft_alpha_cutoff()) {
        discard;
    }
    // Visible surface only (velocity_obj.wgsl fs_velocity): no depth attachment on this pass.
    let scene_d = textureLoad(gvel_scene_depth, vec2<i32>(in.pos.xy), 0);
    if (in.pos.z < scene_d * (1.0 - gvel.misc.x)) {
        discard;
    }
    if (in.prev_clip.w <= 1e-6) {
        return vec2<f32>(0.0, 0.0);
    }
    let d = in.cur_clip.xy / max(in.cur_clip.w, 1e-6) - in.prev_clip.xy / in.prev_clip.w;
    return vec2<f32>(d.x * 0.5, d.y * -0.5);
}

@vertex
fn vs_grass(@builtin(vertex_index) vertex_index: u32, @builtin(instance_index) instance_index: u32) -> VsOut {
    let inst = instances[instance_index].pos_seed;
    let seed = inst.w;
    let inst_packed = instances[instance_index].packed;
    let shape = species_shape_mixed(inst_packed.w & 7u, grass.shape_mix.x);
    let crush_dir = unpack2x16snorm(inst_packed.x);
    let crush_data = unpack_crush(inst_packed.y);
    let crush = crush_data.x;
    let rotor_wash = active_rotor_wash(inst.xz, crush, crush_data.y);
    // `vertex_index` is now an INDEX VALUE, not a draw-order slot: the index buffer
    // (build_blade_indices in mod.rs) maps the six corners of each quad onto the two
    // rows they share with their neighbours. Row and side are all this shader ever
    // needed; see VERTS_PER_NEAR_BLADE_UNIQUE.
    let blade = vertex_index / VERTS_PER_NEAR_BLADE_UNIQUE;
    let blade_count = select(6.0, 12.0, grass.renderer.x > 0.5);
    let packed = vertex_index % VERTS_PER_NEAR_BLADE_UNIQUE;
    let row = packed / 2u;
    let left = (packed % 2u) == 0u;
    let t = f32(row) / f32(BLADE_SEGMENTS);
    if (native_tufts_on()) {
        return vs_native_tuft(inst, inst_packed, blade, t, left);
    }
    let v = ofp_near_vertex(inst, inst_packed, blade, row, left, wind_lanes_now());
    let b = v.b;
    let world = inst.xyz + b.local;
    let rel = world - frame.cam_pos.xyz;
    var out: VsOut;
    out.clip = reverse_z(frame.proj * frame.view * vec4<f32>(rel, 1.0));
    out.world_rel = rel;
    out.normal = normalize(cross(b.blade_axis, b.tangent));
    out.height_t = t;
    out.seed = seed;
    out.wind_gust = b.gust;
    out.blade_uv = vec4<f32>(select(1.0, 0.0, left), 1.0 - t, f32(inst_packed.w & 7u),
                             blade_texture_strength(rel));
    out.blade_taper = b.taper_exp;
    out.look = blade_look(inst, inst_packed, blade, true);
    if (v.head) {
        // The whole head is "tip" for the ramp, and it samples no leaf texture.
        out.height_t = 1.0;
        out.blade_uv = vec4<f32>(v.uv, f32(inst_packed.w & 7u), 0.0);
        out.look = instance_look(inst_packed.w) | LOOK_HEAD_GEOM;
    }
    return out;
}

// FIRE-002 round (owner, 2026-10-13: "grass is smearing when I fly around ... DLSS"): an OFP
// near-ring blade, for this frame's wind lanes or the last frame's. The colour pass and the
// velocity pass share it, so the motion vectors describe the sway that is drawn -- before this only
// the native (Reforger) tufts had any (RFG-142) and every OFP blade swayed as a "static" surface.
struct OfpBlade {
    local: vec3<f32>,
    tangent: vec3<f32>,
    blade_axis: vec3<f32>,
    gust: f32,
    taper_exp: f32,
};

// GRASS GI (WGR_GRASS_GI=1, card_skip.w bit 1): the hybrid GI probe volume (REN-GI-001..003) as the
// grass ambient, the way shading.wgsl uses it for objects, so a meadow beside a wall, a roof or a tree
// takes the same coloured sky/bounce light as the things next to it. Off: returns `ambient` untouched.
// The probes never see trees, so the canopy and root occlusion in `occ` still apply on top; the hue is
// pulled half-way to the neutral the sky fill uses by day (grass reads blue under a raw sky tint).
fn grass_gi_ambient(ambient: vec3<f32>, world_abs: vec3<f32>, n: vec3<f32>, occ: f32) -> vec3<f32> {
    if ((grass.card_skip.w & 2u) == 0u) { return ambient; }
    let g = gi_irradiance(world_abs, n);
    if (g.a <= 0.0) { return ambient; }
    let luma_w = vec3<f32>(0.2126, 0.7152, 0.0722);
    let warm = vec3<f32>(1.02, 1.0, 0.90);
    let neutral = warm * dot(g.rgb, luma_w) / dot(warm, luma_w);
    let gi_amb = mix(g.rgb, neutral, 0.5) * sky_vis_ao(world_abs.xz) * occ * frame.sun_ambient.w;
    return mix(ambient, gi_amb, clamp(g.a * frame.gi.y, 0.0, 1.0));
}

// STEPPE look (WGR_GRASS_LOOK=steppe, card_skip.w bit 0; bits 8-15 = carpet width in percent, WGR_GRASS_STEPPE_WIDTH): a dry-meadow variant of the OFP near ring --
// narrower blades, and ~5% of blades become tall thin stems standing over the carpet. (height, width)
// multipliers, EXACTLY (1, 1) when off, so the stock image is untouched. Faded out over 16..36 m so the
// mid ring (which keeps its stock blades) takes over without a pop. Mirrored literally by
// grass_shadow.wgsl (a test compares the two).
fn steppe_mods(inst: vec4<f32>, blade: u32, dist: f32) -> vec2<f32> {
    if ((grass.card_skip.w & 1u) == 0u || grass.native.x > 0.0) { return vec2<f32>(1.0); }
    let fade = 1.0 - smoothstep(16.0, 36.0, dist);
    let h = hash11(inst.xz + vec2<f32>(f32(blade) * 37.0 + 9.0, 53.0));
    let stem = h < 0.05;
    let carpet = mix(0.8, 1.2, fract(h * 17.0));
    let tall = 1.9 * mix(0.85, 1.2, fract(h * 53.0));
    return vec2<f32>(mix(1.0, select(carpet, tall, stem), fade), mix(1.0, select(1.0, 0.9, stem) * f32((grass.card_skip.w >> 8u) & 255u) * 0.01, fade));
}

fn ofp_blade(inst: vec4<f32>, inst_packed: vec4<u32>, blade: u32, t: f32, left: bool, lanes: WindLanes) -> OfpBlade {
    let seed = inst.w;
    let shape = species_shape_mixed(inst_packed.w & 7u, grass.shape_mix.x) *
        vec3<f32>(look_shape(instance_look(inst_packed.w)), 1.0);
    let crush_dir = unpack2x16snorm(inst_packed.x);
    let crush_data = unpack_crush(inst_packed.y);
    let crush = crush_data.x;
    let rotor_wash = active_rotor_wash(inst.xz, crush, crush_data.y);
    let blade_count = select(6.0, 12.0, grass.renderer.x > 0.5);
    // Four clump archetypes: compact upright, open meadow, low splayed, tall wisp.
    let archetype = u32(seed * 4.0);
    // Most meadow clumps stay short; the occasional wisp preserves a layered
    // field without returning the whole near ring to the former tall profile.
    let clump_height = select(select(select(0.60, 0.75, archetype == 1u), 0.52, archetype == 2u), 0.90, archetype == 3u);
    let clump_spread = select(select(select(0.10, 0.20, archetype == 1u), 0.28, archetype == 2u), 0.14, archetype == 3u);
    let clump_bend = select(select(select(0.70, 1.05, archetype == 1u), 1.45, archetype == 2u), 0.88, archetype == 3u);
    let blade_seed = hash11(inst.xz + vec2<f32>(f32(blade) * 17.0 + 3.0, f32(blade) * 29.0 + 11.0));
    let base_angle = seed * 6.2831853 + f32(blade) * (6.2831853 / blade_count) + (blade_seed - 0.5) * 0.55;
    let radial = vec3<f32>(cos(base_angle), 0.0, sin(base_angle));
    let blade_axis = vec3<f32>(-sin(base_angle), 0.0, cos(base_angle));
    let base_offset = radial * (clump_spread * mix(0.18, 1.0, blade_seed));
    let steppe = steppe_mods(inst, blade, length(inst.xz - frame.cam_pos.xz));
    let height = mix(0.32, 0.81, hash11(inst.xz + vec2<f32>(f32(blade) * 7.0, f32(blade) * 13.0))) *
        grass.blade_height * shape.y * clump_height * lod_height_scale(inst_packed.z) * native_blade_height_scale() * steppe.x
        * look2_panicle_height(inst, inst_packed, blade);
    let card_widen = mix(1.0, max(grass.cards.z, 1.0), grass.cards.x);
    let width = mix(0.016, 0.043, blade_seed) * shape.x * max(grass.species_mix.z, 0.05) * card_widen * steppe.y;
    let bend_jitter = 1.0 + (hash11(inst.xz + vec2<f32>(f32(blade) * 23.0, 57.0)) * 2.0 - 1.0) * clamp(grass.shape_mix.z, 0.0, 1.0);
    let static_bend = radial * mix(0.10, 0.34, hash11(inst.xz + vec2<f32>(f32(blade) * 19.0, 31.0))) * bend_jitter * max(grass.cards.w, 0.0) * height * clump_bend;
    let depth = imprint_depth();
    let crush_bend = vec3<f32>(crush_dir.x, 0.0, crush_dir.y) * height * (depth * crush);
    let crushed_height = height * (1.0 - depth * crush);
    let wind = sample_wind_field_lanes(inst.xz + base_offset.xz, t, seed + blade_seed, lanes);
    let wind_bend = vec3<f32>(wind.direction.x, 0.0, wind.direction.y) * lanes.strength *
        (0.035 + 0.21 * wind.gust + wind.turbulence);
    // Rotor wash has its own fast, per-blade turbulence. It is driven by the
    // cached crush amount so normal grass remains governed solely by weather.
    let flutter_dir = rotor_flutter_direction(inst.xz + base_offset.xz, seed + blade_seed);
    let crush_flutter = vec3<f32>(flutter_dir.x, 0.0, flutter_dir.y) * height * (0.95 * rotor_wash);
    // Flowers use a near-flat taper exponent so the stem keeps its width up to
    // the tip -- a petal head painted on a point would vanish.
    // Per-blade taper jitter, multiplicative about 1.0 for the same reason as the
    // bend jitter: 0 is the stock look, not a shifted one.
    let taper_jitter = 1.0 + (hash11(inst.xz + vec2<f32>(f32(blade) * 13.0, 71.0)) * 2.0 - 1.0) * clamp(grass.shape_mix.y, 0.0, 1.0);
    let taper = pow(max(1.0 - t, 0.0), max(shape.z * taper_jitter, 0.05));
    let half_width = width * taper;
    let standing_bend = (static_bend + wind_bend) * (1.0 - depth * crush) + crush_flutter;
    let curve = (standing_bend + crush_bend) * (t * t);
    let tangent = vec3<f32>(0.0, crushed_height, 0.0) + (standing_bend + crush_bend) * (2.0 * t);
    // Preserve a minimum apparent silhouette when a card is nearly edge-on
    // to the camera. This mirrors the reference's view-space widening without
    // reconstructing a second model matrix or making distant ribbons explode.
    let blade_normal = normalize(cross(blade_axis, tangent));
    let view_dir = normalize(frame.cam_pos.xyz - inst.xyz);
    let edge_on = pow(1.0 - abs(dot(blade_normal, view_dir)), 4.0);
    let lateral = select(blade_axis * half_width, -blade_axis * half_width, left) * (1.0 + edge_on * 1.6);
    let local = base_offset + lateral + vec3<f32>(0.0, crushed_height * t, 0.0) + curve;
    var o: OfpBlade;
    o.local = local;
    o.tangent = tangent;
    o.blade_axis = blade_axis;
    o.gust = wind.gust;
    o.taper_exp = max(shape.z * taper_jitter, 0.05);
    return o;
}

// GRS-VAR phase 3: which looks draw a real head on the near ring, and how many of a clump's
// blades become heads (its LAST blades; each sits on the tip of stem blade 0 or 1). Mirrored
// literally by grass_shadow.wgsl, which collapses those blades (tests compare the two).
fn look_has_disc_head(look: u32) -> bool { return (look >= 6u && look <= 11u) || look == 13u; }

fn near_head_count(look: u32) -> u32 {
    let share = clamp(grass.variety.z, 0.0, 1.0);
    if (!look_has_disc_head(look) || share <= 0.0) { return 0u; }
    return select(1u, 2u, share >= 0.5);
}

// Head radius (m): roughly the real flower, x1.25 so it still reads at a few metres.
fn look_head_radius(look: u32) -> f32 {
    switch (look) {
        case 6u: { return 0.026; }
        case 7u: { return 0.042; }
        case 8u: { return 0.026; }
        case 9u: { return 0.022; }
        case 10u: { return 0.016; }
        case 11u: { return 0.017; }
        default: { return 0.020; }
    }
}

// Petal count for head_disc_albedo; 0 = a clover-type floret ball.
fn look_petals(look: u32) -> f32 {
    switch (look) {
        case 6u: { return 16.0; }
        case 7u: { return 4.0; }
        case 8u: { return 28.0; }
        case 9u: { return 9.0; }
        case 10u: { return 5.0; }
        case 11u: { return 0.0; }
        default: { return 5.0; }
    }
}

struct OfpVertex {
    b: OfpBlade,
    uv: vec2<f32>,
    head: bool,
};

// One near-ring vertex. A disc flower clump's last near_head_count() blades are not drawn as
// blades: their twelve vertices (six rows x two sides) become one round disc -- each row a chord
// of the circle -- on the tip of stem blade 0 or 1, under that stem's wind, crush and LOD fade.
// Same vertex count, same index buffer, no discard (the near pass keeps early-Z). The colour,
// prepass and velocity passes all come through here, so the head moves with its stem.
fn ofp_near_vertex(inst: vec4<f32>, inst_packed: vec4<u32>, blade: u32, row: u32, left: bool,
                   lanes: WindLanes) -> OfpVertex {
    var o: OfpVertex;
    let t = f32(row) / f32(BLADE_SEGMENTS);
    o.uv = vec2<f32>(select(1.0, 0.0, left), 1.0 - t);
    o.head = false;
    let look = instance_look(inst_packed.w);
    let heads = near_head_count(look);
    let count = select(6u, 12u, grass.renderer.x > 0.5);
#ifdef GRASS_LOOK2
    let species = inst_packed.w & 7u;
    if (species >= SPECIES_GRASS_END && species < SPECIES_WEED_END) {
        o.b = ofp_blade(inst, inst_packed, blade, t, left, lanes);
        return look2_broadleaf_vertex(o, inst, inst_packed, blade, count, t, left);
    }
#endif
    if (heads == 0u || blade + heads < count) {
        o.b = ofp_blade(inst, inst_packed, blade, t, left, lanes);
        return o;
    }
    let stem = blade + heads - count;
    // At t = 1 the blade's lateral offset is zero, so local is the stem's centre-line tip.
    let tip = ofp_blade(inst, inst_packed, stem, 1.0, true, lanes);
    let jitter = hash11(inst.xz + vec2<f32>(f32(stem) * 41.0 + 7.0, 23.0));
    let yaw = jitter * 6.2831853;
    let tilt = mix(0.45, 1.1, hash11(inst.xz + vec2<f32>(f32(stem) * 13.0 + 3.0, 89.0)));
    // Facing up the stem, turned 25-50 degrees to one side so the head reads from eye height.
    let n = normalize(normalize(tip.tangent) + vec3<f32>(cos(yaw), 0.0, sin(yaw)) * tilt);
    var u_axis = cross(vec3<f32>(0.0, 1.0, 0.0), n);
    u_axis = select(normalize(u_axis), vec3<f32>(1.0, 0.0, 0.0), length(u_axis) < 1e-4);
    let v_axis = cross(n, u_axis);
    let y = -cos(3.14159265 * t);
    let half_w = sqrt(max(1.0 - y * y, 0.0));
    let x = select(half_w, -half_w, left);
#ifdef GRASS_LOOK2
    // GRASS-LOOK2: real-size heads x1.6 so a wildflower patch reads from eye height at 5-15 m.
    let radius = look_head_radius(look) * 1.6 * mix(0.8, 1.2, jitter) * lod_height_scale(inst_packed.z);
#else
    let radius = look_head_radius(look) * mix(0.8, 1.2, jitter) * lod_height_scale(inst_packed.z);
#endif
    o.b = tip;
    o.b.local = tip.local + (u_axis * x + v_axis * y) * radius;
    // vs_grass's normal is cross(blade_axis, tangent) = cross(u, v) = n.
    o.b.blade_axis = u_axis;
    o.b.tangent = v_axis;
    o.uv = vec2<f32>(0.5 + 0.5 * x, 0.5 + 0.5 * y);
    o.head = true;
    return o;
}

// GRASS-LOOK2: in a seeding-grass clump (foxtail, fescue) every other blade is a flowering culm
// standing ~60 % above the leaf layer, its panicle painted on the top 25-30 % (look_head). Near ring
// only; 1.0 everywhere else and in the stock build.
fn look2_panicle_height(inst: vec4<f32>, inst_packed: vec4<u32>, blade: u32) -> f32 {
#ifdef GRASS_LOOK2
    let look = instance_look(inst_packed.w);
    let seeding = (look == 1u || look == 14u) && (inst_packed.w & 7u) < SPECIES_GRASS_END;
    return select(1.0, 1.6, seeding && (blade % 2u) == 0u);
#else
    return 1.0;
#endif
}

#ifdef GRASS_LOOK2
// GRASS-LOOK2 broadleaf plants (owner 2026-11-07: "new plant elements, not just tints"): a weed
// clump's blades are no longer narrow upright ribbons. Clover (weed look 0) becomes stalks of three
// round leaflets a hand above the ground; dock, nettle and thistle (looks 3-5) become rosettes of
// broad lanceolate leaves splayed low around the root -- plantain/dandelion/dock shapes. Same vertex
// slots, same index buffer, no discard (early-Z kept); near ring only (the mid ring keeps ribbons,
// where a 10 cm leaf is under a pixel). The shadow pass keeps the stock blade (a few cm of shadow).
fn look2_broadleaf_vertex(o_in: OfpVertex, inst: vec4<f32>, inst_packed: vec4<u32>, blade: u32,
                          count: u32, t: f32, left: bool) -> OfpVertex {
    var o = o_in;
    let look = instance_look(inst_packed.w);
    let scale = lod_height_scale(inst_packed.z);
    let side = select(1.0, -1.0, left);
    let up = vec3<f32>(0.0, 1.0, 0.0);
    if (look == 0u) {
        // Clover: blade -> one leaflet; three leaflets per stalk.
        let stalk = blade / 3u;
        let leaf = blade % 3u;
        let hs = hash11(inst.xz + vec2<f32>(f32(stalk) * 31.0 + 5.0, 17.0));
        let ang = inst.w * 6.2831853 + f32(stalk) * 2.39996;
        let centre = vec3<f32>(cos(ang), 0.0, sin(ang)) * (0.03 + 0.11 * hs) +
            up * (0.05 + 0.08 * fract(hs * 7.3));
        let la = ang + f32(leaf) * 2.0943951 + hs;
        let r = (0.020 + 0.008 * fract(hs * 3.7)) * scale;
        let u_axis = vec3<f32>(-sin(la), 0.0, cos(la));
        let v_axis = normalize(vec3<f32>(cos(la), 0.25, sin(la)));
        let y = -cos(3.14159265 * t);
        let x = sqrt(max(1.0 - y * y, 0.0)) * side;
        // Leaflet centre sits one radius out from the stalk, heart-shaped notch omitted.
        o.b.local = centre * scale + v_axis * r * (y + 1.0) + u_axis * x * r;
        o.b.blade_axis = u_axis;
        o.b.tangent = v_axis;
        o.uv = vec2<f32>(0.5 + 0.5 * x, 0.5 + 0.5 * y);
        return o;
    }
    // Rosette leaf: radiating from the root, rising 12-35 degrees, tip curling down.
    let hb = hash11(inst.xz + vec2<f32>(f32(blade) * 13.0 + 7.0, 29.0));
    let ang = inst.w * 6.2831853 + f32(blade) * (6.2831853 / f32(count)) + (hb - 0.5) * 0.6;
    let radial = vec3<f32>(cos(ang), 0.0, sin(ang));
    let across = vec3<f32>(-sin(ang), 0.0, cos(ang));
    let leaf_len = select(0.12, 0.20, look == 5u || look == 4u) * mix(0.75, 1.25, hb) * scale;
    let rise = mix(0.22, 0.60, fract(hb * 5.1));
    let lift = sin(rise) * t - 0.55 * sin(rise) * t * t;
    let local = (radial * cos(rise) * t + up * lift) * leaf_len;
    let tangent = (radial * cos(rise) + up * (sin(rise) - 1.1 * sin(rise) * t)) * leaf_len;
    let half_width = select(0.022, 0.034, look == 5u) * mix(0.8, 1.2, fract(hb * 9.7)) * scale *
        pow(max(sin(3.14159265 * min(t * 1.05, 1.0)), 0.0), 0.7);
    o.b.local = local + across * half_width * side + up * 0.005;
    o.b.blade_axis = across;
    o.b.tangent = tangent;
    o.uv = vec2<f32>(select(1.0, 0.0, left), 1.0 - t);
    return o;
}
#endif

// The head's own albedo: petals with darker gaps towards the rim, the disc floret in the middle
// (or a floret ball for clover). Replaces the blade colour outright.
fn head_disc_albedo(look: u32, uv: vec2<f32>, seed: f32) -> vec3<f32> {
    let head = look_head(look);
    let p = uv * 2.0 - 1.0;
    let r = length(p);
    let petals = look_petals(look);
    var shade = 1.0;
    var centre = 0.0;
    if (petals > 0.5) {
        let lobe = abs(cos(atan2(p.y, p.x) * petals * 0.5));
        shade = mix(1.0, mix(0.55, 1.0, lobe), smoothstep(0.35, 0.95, r));
        centre = 1.0 - smoothstep(0.24, 0.36, r);
    } else {
        let cell = floor(p * 5.0);
        shade = 0.8 + 0.25 * fract(sin(dot(cell, vec2<f32>(12.9898, 78.233))) * 43758.5453);
    }
    shade = shade * (1.0 - 0.25 * smoothstep(0.75, 1.0, r));
    let colour = mix(head.colour * shade, head.centre, centre);
    return colour * clamp(grass.variety.y, 0.0, 2.0) * (0.9 + 0.2 * seed);
}

@vertex
fn vs_grass_mid(@builtin(vertex_index) vertex_index: u32, @builtin(instance_index) instance_index: u32) -> VsOut {
    return grass_mid_vertex(vertex_index, instance_index);
}

// The mid blade vertex, shared by vs_grass_mid and the compute rasteriser (cs_mid_craster).
// A mid blade split by how often each part changes: per blade (MidBlade), per row of the blade
// (MidRow: the wind sample and the bend), per vertex (left or right edge). grass_mid_vertex composes
// all three for one vertex; cs_mid_craster evaluates the blade once and each row once for both edges.
// Same expressions in the same order either way, so both paths place a vertex identically.
struct MidBlade {
    inst: vec4<f32>,
    packed: vec4<u32>,
    blade: u32,
    shape: vec3<f32>,
    collapsed: bool,
    blade_axis: vec3<f32>,
    base_offset: vec3<f32>,
    width: f32,
    static_bend: vec3<f32>,
    depth: f32,
    crush: f32,
    crush_bend: vec3<f32>,
    crushed_height: f32,
    crush_flutter: vec3<f32>,
    wind_seed: f32,
    view_dir: vec3<f32>,
};

struct MidRow {
    t: f32,
    wind_gust: f32,
    curve: vec3<f32>,
    tangent: vec3<f32>,
    taper: f32,
    edge: f32,
};

fn mid_blade(instance_index: u32, blade: u32) -> MidBlade {
    var b: MidBlade;
    let inst = instances[instance_index].pos_seed;
    let seed = inst.w;
    let inst_packed = instances[instance_index].packed;
    b.inst = inst;
    b.packed = inst_packed;
    b.blade = blade;
    let shape = species_shape_mixed(inst_packed.w & 7u, grass.shape_mix.x) *
        vec3<f32>(look_shape(instance_look(inst_packed.w)), 1.0);
    b.shape = shape;
    let crush_dir = unpack2x16snorm(inst_packed.x);
    let crush_data = unpack_crush(inst_packed.y);
    let crush = crush_data.x;
    b.crush = crush;
    let rotor_wash = active_rotor_wash(inst.xz, crush, crush_data.y);
    // WGPU-039: past mid_lod.z a blade is under WGR_GRASS_MID_SEG_PX pixels wide and its curve no
    // longer resolves: rows 1..3 all go to the tip, so segments 2 and 3 have zero area (culled before
    // the rasteriser) and the blade is one base-to-tip piece. Same clump, same blades, same tip.
    b.collapsed = mid_segments_collapsed(length(inst.xz - frame.cam_pos.xz));
    // Each member gets a stable radial base, orientation, height and bend. The
    // spacing remains at the clump centre, so interaction and placement stay
    // exactly as before while the rendered unit becomes a tuft of real blades.
    let blade_seed = hash11(inst.xz + vec2<f32>(f32(blade) * 17.0 + 3.0, f32(blade) * 29.0 + 11.0));
    let base_angle = seed * 6.2831853 + f32(blade) * 1.0471976 + (blade_seed - 0.5) * 0.55;
    let radial = vec3<f32>(cos(base_angle), 0.0, sin(base_angle));
    b.blade_axis = vec3<f32>(-sin(base_angle), 0.0, cos(base_angle));
    let coverage_width = mid_coverage_width_scale(inst_packed.w);
    let base_offset = radial * mix(0.025, 0.16, blade_seed) * coverage_width;
    b.base_offset = base_offset;
    let height = mix(0.29, 0.71, hash11(inst.xz + vec2<f32>(f32(blade) * 7.0, f32(blade) * 13.0))) *
        grass.blade_height * shape.y * lod_height_scale(inst_packed.z) * native_blade_height_scale();
    // WGPU-036: horizontal distance, the same one cs_place_mid thinned the clump by.
    b.width = mix(0.016, 0.038, blade_seed) * shape.x * max(grass.species_mix.z, 0.05) * coverage_width *
        mid_screen_widen(length(inst.xz - frame.cam_pos.xz));
    b.static_bend = radial * mix(0.10, 0.32, hash11(inst.xz + vec2<f32>(f32(blade) * 19.0, 31.0))) * height;
    let depth = imprint_depth();
    b.depth = depth;
    b.crush_bend = vec3<f32>(crush_dir.x, 0.0, crush_dir.y) * height * (depth * crush);
    b.crushed_height = height * (1.0 - depth * crush);
    b.wind_seed = seed + blade_seed;
    // PERF-GRASS-MID-FLUTTER-GATE: the flutter is scaled by the rotor wash, zero on almost every clump,
    // so its two noise fields are only evaluated where a rotor is actually washing the grass.
    var crush_flutter = vec3<f32>(0.0);
    if (rotor_wash > 0.0) {
        let flutter_dir = rotor_flutter_direction(inst.xz + base_offset.xz, seed + blade_seed);
        crush_flutter = vec3<f32>(flutter_dir.x, 0.0, flutter_dir.y) * height * (0.95 * rotor_wash);
    }
    b.crush_flutter = crush_flutter;
    b.view_dir = normalize(frame.cam_pos.xyz - inst.xyz);
    return b;
}

fn mid_row(b: MidBlade, row: u32) -> MidRow {
    var r: MidRow;
    var t = f32(row) / f32(MID_BLADE_SEGMENTS);
    if (row > 0u && b.collapsed) { t = 1.0; }
    r.t = t;
    let wind = sample_wind_field(b.inst.xz + b.base_offset.xz, t, b.wind_seed);
    r.wind_gust = wind.gust;
    let wind_bend = vec3<f32>(wind.direction.x, 0.0, wind.direction.y) * grass.wind_strength *
        (0.030 + 0.18 * wind.gust + wind.turbulence);
    let bend = (b.static_bend + wind_bend) * (1.0 - b.depth * b.crush) + b.crush_flutter;
    r.curve = (bend + b.crush_bend) * (t * t);
    r.tangent = vec3<f32>(0.0, b.crushed_height, 0.0) + (bend + b.crush_bend) * (2.0 * t);
    let blade_normal = normalize(cross(b.blade_axis, r.tangent));
    let edge_on = pow(1.0 - abs(dot(blade_normal, b.view_dir)), 4.0);
    r.taper = pow(max(1.0 - t, 0.0), b.shape.z);
    r.edge = 1.0 + edge_on * 1.25;
    return r;
}

fn mid_vertex_rel(b: MidBlade, r: MidRow, left: bool) -> vec3<f32> {
    let lateral = select(b.blade_axis, -b.blade_axis, left) * b.width * r.taper * r.edge;
    return b.inst.xyz + b.base_offset + lateral + vec3<f32>(0.0, b.crushed_height * r.t, 0.0) + r.curve - frame.cam_pos.xyz;
}

fn mid_vertex_clip(rel: vec3<f32>) -> vec4<f32> {
    return reverse_z(frame.proj * frame.view * vec4<f32>(rel, 1.0));
}

fn grass_mid_vertex(vertex_index: u32, instance_index: u32) -> VsOut {
    let blade = vertex_index / VERTS_PER_MID_BLADE_UNIQUE;
    let packed = vertex_index % VERTS_PER_MID_BLADE_UNIQUE;
    let b = mid_blade(instance_index, blade);
    return mid_vertex_out(b, mid_row(b, packed / 2u), (packed % 2u) == 0u);
}

fn mid_vertex_out(b: MidBlade, r: MidRow, left: bool) -> VsOut {
    let rel = mid_vertex_rel(b, r, left);
    var out: VsOut;
    out.clip = mid_vertex_clip(rel);
    out.world_rel = rel;
    out.normal = normalize(cross(b.blade_axis, r.tangent));
    out.height_t = r.t;
    out.seed = b.inst.w;
    out.wind_gust = r.wind_gust;
    out.blade_uv = vec4<f32>(select(1.0, 0.0, left), 1.0 - r.t, f32(b.packed.w & 7u),
                             blade_texture_strength(rel));
    out.blade_taper = b.shape.z;
    out.look = blade_look(b.inst, b.packed, b.blade, false);
    return out;
}

// GRS-E — Arma-style mid LOD: two crossed quads carrying the game's own
// photographed tuft, instead of one procedural blade. One instance now stands
// for a clump rather than a single plant, which is why the mid ring can be far
// sparser and still read as continuous cover.
//
// 12 vertices (2 cards x 6) against the procedural path's 24, and the photo
// supplies detail no closed-form function reproduces. The trade is the alpha
// test: fs_grass_mid_tuft discards, so this path gives up early-Z. That is
// acceptable here and NOT on the dense near ring, which stays opaque ribbons.
@vertex
fn vs_grass_mid_tuft(@builtin(vertex_index) vertex_index: u32, @builtin(instance_index) instance_index: u32) -> VsOut {
    let inst = instances[instance_index].pos_seed;
    let seed = inst.w;
    let inst_packed = instances[instance_index].packed;
    let field = clump_noise(inst.xz, 0.075, 0x48ac2f19u);
    let angle = mix(seed * 6.2831853, field * 6.2831853, grass.debug_flags.y);
    // Two cards at 90 degrees, so the clump keeps volume from any viewing angle.
    let card = vertex_index / 6u;
    let card_angle = angle + select(0.0, 1.5707963, card != 0u);
    let axis = vec3<f32>(cos(card_angle), 0.0, sin(card_angle));

    let corner = vertex_index % 6u;
    // Quad: (0,0) (1,0) (1,1) / (0,0) (1,1) (0,1) in (u, vertical) space.
    let right = corner == 1u || corner == 2u || corner == 4u;
    let top = corner == 2u || corner == 4u || corner == 5u;
    let quad_u = select(0.0, 1.0, right);
    let quad_v = select(0.0, 1.0, top);
    // Trim the quad to the plate's opaque box. The margin outside it is texels
    // the alpha test always discarded -- but only after rasterising them and
    // sampling the texture, on a path that is entirely fill-bound. Shrinking the
    // geometry to the box removes that work and leaves the image identical,
    // because the plant occupies exactly the same world space either way.
    let patch_cell = floor(inst.xz / max(grass.renderer.w, 4.0));
    let layer = pick_photo_layer_run(patch_cell, instance_layer_run(inst_packed.w));
    let bounds = photo_layer_bounds(layer);
    let u = mix(bounds.x, bounds.y, quad_u);
    // Texture v runs downward, so the BOTTOM of the content is bounds.w and the
    // top is bounds.z; vh is the fraction of full card height, as before.
    let img_v = mix(bounds.w, bounds.z, quad_v);
    let vh = 1.0 - img_v;

    let height_seed = mix(hash11(inst.xz + 13.0), clump_noise(inst.xz, 0.21, 0xa47f3cd1u), grass.debug_flags.y * 0.72);
    // A tuft is a clump, so it is wider and taller than the single blade this
    // instance used to represent.
    // Four stable clump families stop one photographed silhouette repeating:
    // compact, open, tall and low/splayed. All are world-space deterministic.
    let family = u32(seed * 4.0);
    let family_height = select(select(select(0.78, 1.00, family == 1u), 1.24, family == 2u), 0.62, family == 3u);
    let family_width = select(select(select(0.72, 1.00, family == 1u), 1.20, family == 2u), 1.38, family == 3u);
    // A plant's own max draw distance (layer_pick.y, a fraction of the card ring's reach): it
    // shrinks away over the last 15% of its range instead of being drawn to the ring's edge.
    let pick_far = grass.layer_pick[layer].y;
    let layer_reach = select(1.0e9, pick_far * mid_ring_end(), pick_far > 0.0);
    let layer_fade = 1.0 - smoothstep(0.85, 1.0, length(inst.xz - frame.cam_pos.xz) / max(layer_reach, 1.0));
    var height = mix(0.34, 0.78, height_seed) * grass.blade_height * 1.7 * family_height *
        lod_height_scale(inst_packed.z) * photo_card_scale() * layer_fade;
    var half_width = height * mix(0.55, 0.85, hash11(inst.xz + 23.0)) * family_width *
        mid_coverage_width_scale(inst_packed.w);
    let plant_size = plant_card_size(layer, inst.xz);
    if (plant_size > 0.0) {
        // The plant's own size and proportions: the square is as wide as it is tall.
        height = plant_size * lod_height_scale(inst_packed.z) * layer_fade;
        half_width = height * 0.5;
    }
    // NATIVE-NO-MEADOW (owner 2026-11-25): on a native Reforger world a surface whose clutter did not resolve
    // fell back to layer 0, the loose A3 meadow clump -- a saturated grass Reforger does not have. Draw nothing
    // there instead (a zero-size card; a forced debug layer still draws).
    if (grass.native2.w > 0.5 && layer == 0u && grass.photo_mix.x < -0.5) {
        height = 0.0;
        half_width = 0.0;
    }

    let crush_dir = unpack2x16snorm(inst_packed.x);
    let crush_data = unpack_crush(inst_packed.y);
    let card_depth = imprint_depth_card();
    let crush = min(crush_data.x, 0.95 / max(card_depth, 0.05));
    let rotor_wash = active_rotor_wash(inst.xz, crush, crush_data.y);
    let crushed_height = height * (1.0 - card_depth * crush);
    // 1.35x the vertical press as horizontal displacement, so a crushed card
    // rotates toward the ground rather than merely shrinking in place.
    let crush_bend = vec3<f32>(crush_dir.x, 0.0, crush_dir.y) * height * (card_depth * 1.35 * crush);

    let wind = sample_wind_field(inst.xz, vh, seed);
    // A card sways on the GUST field only, plus card_tone.z of the turbulence.
    // The turbulence term is blade-TIP flutter -- a 0.105 /m noise scrolled at
    // ~97 m/s (gust_scroll * 2.1) is a ~10 Hz signal of +-3..6 cm at the tip.
    // On a 5 cm blade tip that reads as flutter; on a rigid 1-2 m plate it is
    // the whole plant vibrating at 10 Hz (~1 px at 50 m, ~8 px at 5 m) under a
    // 1 px alpha transition, which is temporal aliasing by construction and
    // reads as flicker at a fixed camera. The gust field (45 m features at
    // 30-45 m/s, ~1 Hz) is the smooth wind that remains. Mirrored in
    // vs_grass_tuft_shadow so the shadow sways with the card. Renderer default 0;
    // WGR_GRASS_CARD_FLUTTER=1 is the exact old motion for an A/B.
    let card_flutter = clamp(grass.card_tone.z, 0.0, 1.0);
    let wind_bend = vec3<f32>(wind.direction.x, 0.0, wind.direction.y) * grass.wind_strength *
        (0.030 + 0.18 * wind.gust + wind.turbulence * card_flutter);
    let flutter_dir = rotor_flutter_direction(inst.xz, seed);
    let crush_flutter = vec3<f32>(flutter_dir.x, 0.0, flutter_dir.y) * height * (0.95 * rotor_wash);
    // The whole card leans; roots stay pinned. Quadratic in height, as the
    // procedural blades bend, so a clump does not shear against its neighbours.
    let lean = (wind_bend * (1.0 - card_depth * crush) + crush_bend + crush_flutter) * (vh * vh);
    let lateral = axis * (u - 0.5) * 2.0 * half_width;
    let rel = inst.xyz + lateral + vec3<f32>(0.0, crushed_height * vh, 0.0) + lean - frame.cam_pos.xyz;

    var out: VsOut;
    out.clip = reverse_z(frame.proj * frame.view * vec4<f32>(rel, 1.0));
    out.world_rel = rel;
    // Card normal faces the viewer's side of the plane; the fragment shader
    // pulls it upright anyway, so a flat billboard normal is enough here.
    out.normal = normalize(vec3<f32>(-axis.z, 1.15, axis.x));
    out.height_t = vh;
    out.seed = seed;
    out.wind_gust = wind.gust;
    // Variation from ONE source image, so scattered clumps do not read as the
    // same stamp repeated: mirror half of them, and take a slightly different
    // horizontal slice per clump. Both are deterministic in world space, so a
    // clump keeps its identity as the camera moves.
    // The slice inset works within the trimmed box, not the raw image, so a
    // trimmed card still samples the same content it did untrimmed.
    let mirror = hash11(inst.xz + 5.0) < 0.5;
    // A rasterised plant is not sliced: the slice would stretch it off its true width.
    let slice = select(mix(0.0, 0.18, hash11(inst.xz + 41.0)), 0.0, plant_size > 0.0) * (bounds.y - bounds.x);
    var uu = clamp(mix(bounds.x + slice, bounds.y - slice, quad_u), bounds.x, bounds.y);
    if (mirror) { uu = bounds.x + bounds.y - uu; }
    out.blade_uv = vec4<f32>(uu, img_v, f32(layer), 1.0);
    return out;
}

#ifdef GRASS_PLANTS
// GRASS-PLANTS (default on since 2026-11-07, WGR_GRASS_PLANTS=0 off; compiled out without the define): real meadow
// plants mixed into the near ring -- clover/sorrel trefoils and dock leaves low between the blades,
// dandelion rosettes, yellow / white / pink-purple wildflowers, tall seed-head grasses standing
// above the blade layer, and dry straw stalks. Each is one CC0 Poly Haven plant, rasterised from
// its model into an alpha card (scripts/build_grass_plant_atlas.py), loaded behind the photo-clump
// layers of tuft_tex (TerrainWgpu::UploadGrassTuft). A separate draw over the same near instances,
// two crossed cards per plant, after the opaque blades; the blade pipelines are untouched.
//
// Table generated by the atlas builder: (card side in metres, kind). Kind 0 low broadleaf/clover,
// 1 flower, 2 tall seed-head grass, 3 rosette, 4 dry stalk.
const PLANT_CARDS = array<vec2<f32>, 20>(vec2<f32>(0.145, 0.0), vec2<f32>(0.162, 0.0), vec2<f32>(0.169, 0.0), vec2<f32>(0.291, 0.0), vec2<f32>(0.204, 0.0), vec2<f32>(0.360, 3.0), vec2<f32>(0.329, 3.0), vec2<f32>(0.199, 3.0), vec2<f32>(0.525, 1.0), vec2<f32>(0.381, 1.0), vec2<f32>(0.457, 1.0), vec2<f32>(0.688, 1.0), vec2<f32>(0.490, 1.0), vec2<f32>(0.411, 1.0), vec2<f32>(0.367, 1.0), vec2<f32>(0.615, 2.0), vec2<f32>(0.658, 2.0), vec2<f32>(0.529, 2.0), vec2<f32>(0.658, 4.0), vec2<f32>(0.226, 4.0));
const PLANT_CARD_COUNT: u32 = 20u;
// First plant layer in tuft_tex: the primary clump plus eight photo families come first.
const PLANT_LAYER0: u32 = 9u;
// Share of near clumps that carry a plant (flowers / everything else) outside and inside a patch.
// Round 2 (owner's reference f_011): flowers are SPRINKLED over the whole meadow, not only in
// patches, and denser again where plants gather.
// Round 3: 40 % fewer than round 2 (0.07 / 0.28), so the green dominates as in f_011.
const PLANT_FLOWER_BASE: f32 = 0.042;
const PLANT_FLOWER_PATCH: f32 = 0.17;
const PLANT_OTHER_BASE: f32 = 0.02;
const PLANT_OTHER_PATCH: f32 = 0.16;
// Mid ring: flower dots only, one in PLANT_MID_FLOWER_BASE of the (sparser, larger) mid clumps,
// more in a patch, so the meadow reads as flowered at 30-80 m.
const PLANT_MID_FLOWER_BASE: f32 = 0.03;
const PLANT_MID_FLOWER_PATCH: f32 = 0.12;
// Per-kind size on top of the card's own size: flowers and seed heads stand above the blade
// layer, leaf plants read at close range. Kind 0 leaf, 1 flower, 2 seed head, 3 rosette, 4 dry.
fn plant_kind_scale(kind: f32) -> f32 {
    return select(select(select(select(1.3, 1.6, kind == 3.0), 1.3, kind == 2.0), 2.0, kind == 1.0), 1.9, kind == 0.0);
}

// The n-th card of `kind` in PLANT_CARDS, or PLANT_CARD_COUNT.
fn plant_card_nth(kind: f32, n: u32) -> u32 {
    var pick = n;
    for (var i = 0u; i < PLANT_CARD_COUNT; i++) {
        if (PLANT_CARDS[i].y == kind) {
            if (pick == 0u) { return i; }
            pick -= 1u;
        }
    }
    return PLANT_CARD_COUNT;
}

// Which flower: 75 % yellow (celandine x2, stinkkruid), 20 % white (heliophila x2), 5 %
// pink-purple (periwinkle x2), as in the reference meadow.
fn plant_flower_pick(h: f32) -> u32 {
    let n = select(select(select(select(select(select(6u, 5u, h < 0.975), 4u, h < 0.95), 3u, h < 0.85),
        2u, h < 0.75), 1u, h < 0.53), 0u, h < 0.27);
    return plant_card_nth(1.0, n);
}

// Which plant card (0..PLANT_CARD_COUNT) this clump carries, or PLANT_CARD_COUNT for none.
// Patchy: a ~5 m noise field decides where plants gather, and every 3.5 m cell has one dominant
// kind (a clover patch, a buttercup patch, a stand of seeding grass) for the non-flower plants
// and one dominant flower species for the flowers in it. All world-space deterministic.
fn plant_card_of(xz: vec2<f32>, mid: bool) -> u32 {
    let roll = hash11(xz + vec2<f32>(91.0, 7.0));
    // PERF: the largest share any clump can have (gathering = 1); above it there is no plant, and
    // the patch noise below is never evaluated. Same result as without the test.
    let max_share = select(PLANT_FLOWER_BASE + PLANT_FLOWER_PATCH + PLANT_OTHER_BASE + PLANT_OTHER_PATCH,
                           PLANT_MID_FLOWER_BASE + PLANT_MID_FLOWER_PATCH, mid);
    if (roll >= max_share) { return PLANT_CARD_COUNT; }
    let gathering = smoothstep(0.50, 0.80, clump_noise(xz, 0.19, 0x3c6ef372u));
    let cell = floor(xz / 3.5);
    let own = hash11(xz + vec2<f32>(5.0, 61.0));
    let flower_share = select(PLANT_FLOWER_BASE + PLANT_FLOWER_PATCH * gathering,
                              PLANT_MID_FLOWER_BASE + PLANT_MID_FLOWER_PATCH * gathering, mid);
    if (roll < flower_share) {
        // Sprinkled flowers take any species; in a cell's patch most share the cell's species.
        let h = select(hash11(xz + vec2<f32>(37.0, 29.0)), hash11(cell + vec2<f32>(3.0, 47.0)),
                       own < 0.65 && gathering > 0.3);
        return plant_flower_pick(h);
    }
    if (mid) { return PLANT_CARD_COUNT; }
    let other_share = PLANT_OTHER_BASE + PLANT_OTHER_PATCH * gathering;
    if (roll >= flower_share + other_share) { return PLANT_CARD_COUNT; }
    // Dominant non-flower kind of the cell: leaf .40, seed head .30, rosette .18, dry .12.
    let cell_roll = hash11(cell + vec2<f32>(17.0, 3.0));
    var kind = select(select(select(4.0, 3.0, cell_roll < 0.88), 2.0, cell_roll < 0.70), 0.0, cell_roll < 0.40);
    if (own >= 0.70) {
        let r = fract(own * 13.7);
        kind = select(select(select(4.0, 3.0, r < 0.88), 2.0, r < 0.70), 0.0, r < 0.40);
    }
    var count = 0u;
    for (var i = 0u; i < PLANT_CARD_COUNT; i++) {
        count += select(0u, 1u, PLANT_CARDS[i].y == kind);
    }
    let n = min(u32(hash11(xz + vec2<f32>(37.0, 29.0)) * f32(count)), max(count, 1u) - 1u);
    return plant_card_nth(kind, n);
}

fn plant_vertex(vertex_index: u32, instance_index: u32, mid: bool) -> VsOut {
    var out: VsOut;
    let inst = instances[instance_index].pos_seed;
    let inst_packed = instances[instance_index].packed;
    // PERF: vertex_index is an index VALUE 0..7 (PLANT_INDICES in grass/mod.rs): four corners per
    // card, (0,0) (1,0) (1,1) (0,1), the two triangles sharing the diagonal -- 8 vertex shader
    // invocations per plant instead of 12, same triangles.
    // A plant stands beside the clump's root, not in it.
    let jitter = (vec2<f32>(hash11(inst.xz + 71.0), hash11(inst.xz + 83.0)) - 0.5) * select(0.24, 0.8, mid);
    let xz = inst.xz + jitter;
    let card_index = plant_card_of(inst.xz, mid);
    let dist = length(xz - frame.cam_pos.xz);
    // Near: the whole ring, thinning out over its outer fifth where the mid dots take over.
    // Mid: fades in across the near ring's edge and out over the last 30 % of the mid ring.
    let near_r = max(grass.near_radius, 1.0);
    let fade = select(1.0 - smoothstep(0.80, 1.0, dist / near_r),
                      smoothstep(0.80, 1.0, dist / near_r) * (1.0 - smoothstep(0.70, 1.0, dist / max(mid_ring_end(), near_r + 1.0))),
                      mid);
    if (card_index >= PLANT_CARD_COUNT || fade <= 0.0) {
        out.clip = vec4<f32>(0.0, 0.0, -1.0, 1.0); // every vertex the same point: no triangle
        return out;
    }
    let card_info = PLANT_CARDS[card_index];
    let layer = PLANT_LAYER0 + card_index;
    let seed = inst.w;
    let angle = hash11(inst.xz + 3.0) * 6.2831853;
    let card = vertex_index / 4u;
    let card_angle = angle + select(0.0, 1.5707963, card != 0u);
    let axis = vec3<f32>(cos(card_angle), 0.0, sin(card_angle));
    let corner = vertex_index % 4u;
    let right = corner == 1u || corner == 2u;
    let top = corner == 2u || corner == 3u;
    let quad_u = select(0.0, 1.0, right);
    let quad_v = select(0.0, 1.0, top);
    let bounds = photo_layer_bounds(layer);
    let u = mix(bounds.x, bounds.y, quad_u);
    let img_v = mix(bounds.w, bounds.z, quad_v);
    let vh = 1.0 - img_v;
    // The card's full square, base on the bottom edge, at the plant's own size +-20 % times its
    // kind's scale. A mid-ring flower keeps its full size (a dot of the right size), the fade only
    // thins it in and out.
    let size_fade = select(fade, mix(0.6, 1.0, fade), mid);
    let side = card_info.x * plant_kind_scale(card_info.y) * mix(0.8, 1.2, hash11(inst.xz + 19.0)) *
        lod_height_scale(inst_packed.z) * size_fade;

    let crush_dir = unpack2x16snorm(inst_packed.x);
    let crush = min(unpack_crush(inst_packed.y).x, 0.9);
    let crush_bend = vec3<f32>(crush_dir.x, 0.0, crush_dir.y) * side * (1.2 * crush);
    let wind = sample_wind_field(xz, vh, seed);
    let wind_bend = vec3<f32>(wind.direction.x, 0.0, wind.direction.y) * grass.wind_strength *
        (0.020 + 0.12 * wind.gust) * side;
    let lean = (wind_bend + crush_bend) * (vh * vh);
    let lateral = axis * (u - 0.5) * side;
    let base = vec3<f32>(xz.x, inst.y, xz.y);
    let rel = base + lateral + vec3<f32>(0.0, side * (1.0 - crush * 0.7) * vh, 0.0) + lean - frame.cam_pos.xyz;

    out.clip = reverse_z(frame.proj * frame.view * vec4<f32>(rel, 1.0));
    out.world_rel = rel;
    out.normal = normalize(vec3<f32>(-axis.z, 1.15, axis.x));
    out.height_t = vh;
    out.seed = seed;
    out.wind_gust = wind.gust;
    let mirror = hash11(inst.xz + 5.0) < 0.5;
    var uu = u;
    if (mirror) { uu = bounds.x + bounds.y - uu; }
    // .w < 0 marks a plant card for tuft_shade: the model's own albedo under the real sun.
    out.blade_uv = vec4<f32>(uu, img_v, f32(layer), -1.0);
    return out;
}

@vertex
fn vs_grass_plant(@builtin(vertex_index) vertex_index: u32, @builtin(instance_index) instance_index: u32) -> VsOut {
    return plant_vertex(vertex_index, instance_index, false);
}

// PERF: the mid ring's flower dots are drawn only on the mid clumps that carry one. cs_plant_mid_list
// runs after cs_place_mid and appends those clumps' indices (about 5-15 % of ~480k) to
// plant_mid_list[1..]; [0] is the count, copied into the indirect draw's instance count. ONE
// buffer, not two: the compute stage is at the 8-storage-buffer limit. Before this every mid clump
// ran 12 vertices to emit a degenerate card.
@group(3) @binding(3) var<storage, read_write> plant_mid_list: array<atomic<u32>>;
const PLANT_MID_LIST_MAX: u32 = 262143u;

@compute @workgroup_size(64)
fn cs_plant_mid_list(@builtin(global_invocation_id) gid: vec3<u32>) {
    let i = gid.x + gid.y * 65535u * 64u;
    if (i >= atomicLoad(&placement_count[0])) { return; }
    if (plant_card_of(instances[i].pos_seed.xz, true) >= PLANT_CARD_COUNT) { return; }
    let slot = atomicAdd(&plant_mid_list[0], 1u);
    if (slot < PLANT_MID_LIST_MAX) { atomicStore(&plant_mid_list[1u + slot], i); }
}

// The mid ring's flower dots, over the listed mid instances (mid_data_bind + plant_mid_list).
@vertex
fn vs_grass_plant_mid(@builtin(vertex_index) vertex_index: u32, @builtin(instance_index) instance_index: u32) -> VsOut {
    return plant_vertex(vertex_index, atomicLoad(&plant_mid_list[1u + instance_index]), true);
}
#endif

@vertex
fn vs_grass_far(@builtin(vertex_index) vertex_index: u32, @builtin(instance_index) instance_index: u32) -> VsOut {
    let inst = instances[instance_index].pos_seed;
    // A true distant-grass representation is coverage, not a handful of
    // giant vertical blades. Each retained coarse cell becomes one slightly
    // lifted, terrain-conforming quad. The field therefore remains legible
    // at kilometre ranges while retaining one indirect draw and no texture.
    let far_spacing = max(max(grass.spacing * 4.0, 1.0), grass.far_radius / (f32(FAR_GRID_DIM) * 0.5 - 1.0));
    let corners = array<vec2<f32>, 6>(
        vec2<f32>(-1.0, -1.0), vec2<f32>(1.0, -1.0), vec2<f32>(1.0, 1.0),
        vec2<f32>(-1.0, -1.0), vec2<f32>(1.0, 1.0), vec2<f32>(-1.0, 1.0));
    let jitter = (hash_cell2(vec2<i32>(floor(inst.xz / far_spacing)), 0x6d3b718fu) - vec2<f32>(0.5)) * 0.12;
    // The 0.66 half extent overlaps the at-most 0.30-cell placement jitter,
    // giving a continuous proxy field rather than separated distant patches.
    let world_xz = inst.xz + (corners[vertex_index] * 0.66 + jitter) * far_spacing;
    let y = sample_height(world_xz) + 0.045;
    let rel = vec3<f32>(world_xz.x, y, world_xz.y) - frame.cam_pos.xyz;
    var out: VsOut;
    out.clip = reverse_z(frame.proj * frame.view * vec4<f32>(rel, 1.0));
    out.world_rel = rel;
    out.normal = sample_normal(world_xz);
    out.height_t = 0.65;
    out.seed = inst.w;
    out.wind_gust = sample_wind_field(inst.xz, 0.65, inst.w).gust;
    // The outer coverage quad has no blade to texture; fs_grass_far ignores this.
    out.blade_uv = vec4<f32>(0.0);
    return out;
}

// Alpha cut-out variant. This exists as a SEPARATE entry point, rather than an
// `if` inside fs_grass, because the mere PRESENCE of `discard` in a fragment
// shader makes the driver disable early-Z for that pipeline -- whether or not the
// branch is ever taken. Measured on the reference mission: keeping the cutout
// behind a runtime flag inside fs_grass cost 1.761 ms against 1.053 ms in the
// grass colour pass, a 67% penalty paid with the feature switched OFF. Two
// pipelines, one shading function, no penalty on the default path.
@fragment
fn fs_grass_cards(in: VsOut) -> @location(0) vec4<f32> {
    let cutout = textureSampleBias(blade_tex, blade_samp, in.blade_uv.xy, blade_layer(in.blade_uv.z), frame.renscale.x);
    if (cutout.a < grass.cards.y) {
        discard;
    }
    return grass_shade(in);
}

@fragment
fn fs_grass(in: VsOut) -> @location(0) vec4<f32> {
    return grass_shade(in);
}

// PROCEDURAL BLADE look controls (grass.blade_look), near blades and mid ribbons.
// Every default is the value that reproduces the pre-existing shading exactly,
// so the field only changes when a slider is moved:
//   .x self shadow 0   .y contrast 1.0   .z hue variation 0   .w root shade 0.70
fn blade_root_shade() -> f32 { return clamp(grass.blade_look.w, 0.0, 0.95); }
fn blade_contrast() -> f32 { return clamp(grass.blade_look.y, 0.25, 3.0); }
fn blade_hue_variation() -> f32 { return clamp(grass.blade_look.z, 0.0, 1.0); }
fn blade_self_shadow() -> f32 { return clamp(grass.blade_look.x, 0.0, 1.0); }

// Blade-on-blade shadowing, the cheap way: (a) occlusion toward the root of the
// tuft -- the lower a point on a blade, the more of its neighbours stand between
// it and the sky and the sun -- and (b) the cascade the near grass itself writes
// (draw_shadow submits the near ring), sampled at the blade like tuft_csm_shadow
// does for cards. Contact range only, for the same reason as the cards: past the
// first cascades a shadow texel is larger than a tuft and the sample degenerates
// into a flat darkening of the distance. Returns (sun occlusion 0..1, ambient AO
// multiplier 0..1); both are identity at strength 0.
fn blade_self_shadow_terms(world_rel: vec3<f32>, normal: vec3<f32>, height_t: f32,
                           taper: f32, detail: f32) -> vec2<f32> {
    let strength = blade_self_shadow();
    // Root occlusion: at full strength the base sees ~35% of the light a tip
    // does, and the occlusion reaches most of the way up the blade -- neighbours
    // in a closed field stand shoulder-height, not knee-height.
    var height_ao = smoothstep(0.0, 0.85, height_t);
    if (detail < 1.0 && strength > 0.001) {
        height_ao = mix(blade_height_ao_mean(taper), height_ao, detail);
    }
    let tuft_ao = mix(1.0 - 0.65 * strength, 1.0, height_ao);
    // Derivatives outside the branch: they must come from uniform control flow.
    let dwx = grass_ddx_world(world_rel);
    let dwy = grass_ddy_world(world_rel);
    var cast_shadow = 0.0;
    if (strength > 0.001) {
        let range_fade = 1.0 - smoothstep(30.0, 60.0, length(world_rel));
        if (GRASS_SHADOW_CHEAP) {
            cast_shadow = shadow_strength_cheap(world_rel, normal) * strength * range_fade;
        } else {
            cast_shadow = shadow_strength(world_rel, normal, 1.0, dwx, dwy) * strength * range_fade;
        }
    }
    // The tuft occlusion also dims the sun a little (blades in the middle of a
    // clump are shaded by the ones in front), at half the ambient weight.
    let sun_occlusion = max(cast_shadow, (1.0 - tuft_ao) * 0.5);
    return vec2<f32>(sun_occlusion, tuft_ao);
}

// A blade can be unresolved even inside the near ring, especially from above.
// UV derivatives measure its projected width, so this works at every camera
// pitch and render resolution rather than relying on world distance.
fn blade_shading_detail(uv: vec2<f32>) -> f32 {
    let width_gradient = length(vec2<f32>(grass_ddx_uv(uv).x, grass_ddy_uv(uv).x));
    let width_pixels = 1.0 / max(width_gradient, 0.0001);
    return select(1.0, smoothstep(0.75, 3.0, width_pixels), GRASS_FILTER_SUBPIXEL);
}

// Begin pure medium grass lighting.
// A thin blade can still resolve its vertical root/tip ramp. UV-y derivatives
// measure projected height, not world height: foreshortened aerial blades stay
// filtered. Require 3..12 pixels before restoring this lower-frequency detail.
fn blade_height_resolution(height_gradient: f32) -> f32 {
    return smoothstep(3.0, 12.0, 1.0 / max(height_gradient, 0.0001));
}
fn grass_medium_view_weight(view_vertical: f32) -> f32 {
    return 1.0 - smoothstep(0.70, 0.90, abs(view_vertical));
}
fn grass_ramp_detail(width_detail: f32, height_detail: f32, view_vertical: f32, enabled: bool) -> f32 {
    return select(width_detail, max(width_detail, height_detail * grass_medium_view_weight(view_vertical)), enabled);
}
// Rough leaf-cuticle response: a wide cosine^4 lobe, at most 3.5% of sun
// radiance. Its orientation belongs to metre-scale clumps, never seed/atlas
// fibres or moving per-blade normals. No extra sheen in unresolved/top views.
fn grass_broad_sun_response(alignment: f32, height_detail: f32, view_vertical: f32, enabled: bool) -> f32 {
    let lobe = pow(clamp(alignment, 0.0, 1.0), 4.0);
    return select(0.0, 0.035 * lobe * clamp(height_detail, 0.0, 1.0) * grass_medium_view_weight(view_vertical), enabled);
}
// End pure medium grass lighting.

// Pure footprint moments. An unresolved ribbon represents its entire tapered
// area, not whichever bright tip happened to hit the sample this frame. Width
// is (1-t)^p, so E[t^k] = k! / ((p+2)...(p+k+1)). Integrate the colour ramp,
// quadratic root shade and linear gust highlight together to retain their mean.
// This averages albedo only; it does not change silhouette or sample coverage.
struct BladeRampMean {
    colour: vec3<f32>,
    height_colour: vec3<f32>,
    height: f32,
};
fn blade_ramp_mean(base: vec3<f32>, tip: vec3<f32>, root_shade: f32,
                   gust_amount: f32, taper: f32) -> BladeRampMean {
    let p = max(taper, 0.05);
    let m1 = 1.0 / (p + 2.0);
    let m2 = m1 * 2.0 / (p + 3.0);
    let m3 = m2 * 3.0 / (p + 4.0);
    let m4 = m3 * 4.0 / (p + 5.0);
    let m5 = m4 * 5.0 / (p + 6.0);
    let a = 1.0 - root_shade;
    let delta = tip - base;
    let c0 = base * a;
    let c1 = delta * a;
    let c2 = base * root_shade;
    let c3 = delta * root_shade;
    let unlit = c0 + c1 * m1 + c2 * m2 + c3 * m3;
    let height_unlit = c0 * m1 + c1 * m2 + c2 * m3 + c3 * m4;
    let height2_unlit = c0 * m2 + c1 * m3 + c2 * m4 + c3 * m5;
    let gust_base = 1.0 + gust_amount * 0.035;
    let gust_tip = gust_amount * 0.075;
    return BladeRampMean(unlit * gust_base + height_unlit * gust_tip,
                         height_unlit * gust_base + height2_unlit * gust_tip, m1);
}

// dry_patch is affine in colour and height*colour. Keep that correlation:
// merely grading the mean at the mean height would lose the dry, bright tips.
fn blade_dry_mean(mean: BladeRampMean, patch_mask: f32) -> vec3<f32> {
    let luma = vec3<f32>(0.2126, 0.7152, 0.0722);
    let dry_colour = mean.colour * 0.45 + mean.height_colour * 0.55;
    let palette = grass_straw_palette();
    let straw = palette.rgb *
        (palette.w * (0.45 + 0.55 * mean.height) + grass_straw_luma_gain() * dot(dry_colour, luma));
    return mean.colour + patch_mask * (straw - dry_colour);
}

// Integral of smoothstep(0, .85, t) under the same taper area. The tail moments
// integrate t^2/t^3 over [.85,1], where the AO ramp has already reached one.
fn blade_height_ao_mean(taper: f32) -> f32 {
    let p = max(taper, 0.05);
    let m2 = 2.0 / ((p + 2.0) * (p + 3.0));
    let m3 = m2 * 3.0 / (p + 4.0);
    let q = 0.15;
    let tail = pow(q, p + 1.0);
    let q1 = q * (p + 1.0) / (p + 2.0);
    let q2 = q * q * (p + 1.0) / (p + 3.0);
    let q3 = q * q * q * (p + 1.0) / (p + 4.0);
    let tail2 = tail * (1.0 - 2.0 * q1 + q2);
    let tail3 = tail * (1.0 - 3.0 * q1 + 3.0 * q2 - q3);
    return clamp(3.0 * (m2 - tail2) / (0.85 * 0.85)
        - 2.0 * (m3 - tail3) / (0.85 * 0.85 * 0.85) + tail, 0.0, 1.0);
}
// Preserve the authored species palette on an unresolved native ribbon. Its
// opacity-weighted CPU mean excludes transparent margins; sampled alpha still
// belongs to coverage and is never altered here. Empty layers retain the sample.
// RFG-138: the array layer a blade's interpolated `blade_uv.z` names. ROUNDED, never truncated:
// the value is constant per card but interpolated, and 16.0 arrives as 15.9999 on some pixels --
// truncated, a set-1 card sampled set 0's last SatMapBlendMask layer (solid white) there and drew
// as a sparkling white rectangle. Layer 0 cannot fall below itself, which hid this until sets.
fn blade_layer(z: f32) -> i32 { return i32(z + 0.5); }

fn native_blade_colour(sampled: vec3<f32>, mean: vec4<f32>, detail: f32) -> vec3<f32> {
    return select(sampled, mix(mean.rgb, sampled, detail), mean.w > 0.0);
}
// End pure footprint moments.

// frame.sun_dir_world is the light's TRAVEL direction (lighting.wgsl); surface -> sun is its
// negation. Grass took it un-negated from its first commit, so its sun term was zero at every
// elevation and the field has lived on sky fill alone: black on native Reforger cover, and the
// OFP meadow palette was tuned under that. native2.w = 1 (native worlds) takes the real sun;
// the OFP look keeps the old sign until it is re-tuned under the sun. WGR_GRASS_SUN=1 forces the
// real sun everywhere, WGR_GRASS_SUN=0 the old sign everywhere (shaders/mod.rs).
// The share of the direct sun that reaches a blade past what stands in the way: the clouds, and with
// VBS1R-FOG-SHADOW (WGR_FOG_SHADOW=1, default off until the owner has seen the A/B; after VBS1 Remastered
// 1627182) the layered fog between the blade and the sun. The ground and every object beside the meadow
// already take that fog (shading.wgsl / terrain.wgsl fog_sun_reach): in a morning fog they lost the sun and
// their shadows faded while the grass on them stayed sunlit with hard cascade shadows. The fog itself is
// the same volume, so a clear day is unchanged. mid_lod.w is the runtime lane (grass/mod.rs
// fog_shadow_lane: 1 on, 0 in the OFF windows of WGR_FOG_SHADOW_TOGGLE_S). 0.25 m: a blade's mean height
// over the ground, well inside one slice of the solar table.
fn grass_sun_open(world_rel: vec3<f32>, world_xz: vec2<f32>) -> f32 {
    var open = cloud_sun_shadow(world_xz);
#ifdef FOG_SHADOW
    if (grass.mid_lod.w > 0.5) {
        open = open * fog_sun_reach_agl(world_rel, 0.25);
    }
#endif
    return open;
}

fn grass_light_dir() -> vec3<f32> {
#ifdef GRASS_LOOK2
    // GRASS-LOOK2 re-tunes the OFP palette under the real sun (the legacy sign left n.l = 0, so
    // the meadow had no sun side, no shade side and no backlit glow).
    return normalize(-frame.sun_dir_world.xyz);
#else
#ifdef GRASS_LEGACY_SUN_SIGN
    return normalize(frame.sun_dir_world.xyz);
#else
#ifdef GRASS_SUN_ALL
    return normalize(-frame.sun_dir_world.xyz);
#else
    return normalize(select(1.0, -1.0, grass.native2.w > 0.5) * frame.sun_dir_world.xyz);
#endif
#endif
#endif
}

// RFG-PBR: the ground colour a native blade leans towards (SatMapLerp): the satellite under it
// when the world has one -- what Reforger's PlantMat names -- else the surface's mean albedo.
// RFG-201: whether a real satellite is bound. Everon's satellite is PAGED, so the grass gets the
// 1x1 placeholder and grass_ground_colour fell back to the surface's mean albedo -- a straw
// average Reforger never uses -- and SatMapLerp 0.8 pulled the green carpet 80% of the way to it
// (groundDown G/R 1.00 vs Reforger's 1.18). Workbench, cp_grass_03 overridden at matched poses:
// SatMapLerp 0 vs 0.8 leaves Reforger's carpet at G/R 1.17 vs 1.18 -- the atlas carries the green.
// So without a satellite, the atlas colour stands.
fn grass_has_satellite() -> bool {
    return textureDimensions(grass_satellite).x > 1u;
}

fn grass_ground_colour(world_xz: vec2<f32>) -> vec3<f32> {
    if (textureDimensions(grass_satellite).x > 1u) {
        let extent = terrain.land_grid * f32(terrain.land_range);
        let s = textureSampleLevel(grass_satellite, blade_samp,
                                   (world_xz - terrain.world_origin) / max(extent, 1.0), 0.0);
        if (s.a > 0.5) {
            return pow(s.rgb, vec3<f32>(2.2));
        }
    }
    return grass.native.yzw;
}

// PERF-GRASS-MID-CRASTER: the screen derivatives grass_shade takes. The hardware passes get them from
// the quad (dpdx/dpdy, implicit-LOD sampling); the compute-rasterised mid ring shades in a fullscreen
// pass whose quads straddle unrelated blades, so it supplies them analytically from each pixel's own
// triangle (craster_pixel) through these private lanes instead.
#ifdef MID_CRASTER
var<private> cr_duv_dx: vec2<f32>;
var<private> cr_duv_dy: vec2<f32>;
var<private> cr_dw_dx: vec3<f32>;
var<private> cr_dw_dy: vec3<f32>;
#endif
fn grass_ddx_uv(uv: vec2<f32>) -> vec2<f32> {
#ifdef MID_CRASTER
    return cr_duv_dx;
#else
    return dpdx(uv);
#endif
}
fn grass_ddy_uv(uv: vec2<f32>) -> vec2<f32> {
#ifdef MID_CRASTER
    return cr_duv_dy;
#else
    return dpdy(uv);
#endif
}
fn grass_ddx_world(w: vec3<f32>) -> vec3<f32> {
#ifdef MID_CRASTER
    return cr_dw_dx;
#else
    return dpdx(w);
#endif
}
fn grass_ddy_world(w: vec3<f32>) -> vec3<f32> {
#ifdef MID_CRASTER
    return cr_dw_dy;
#else
    return dpdy(w);
#endif
}
fn grass_blade_sample(uv: vec2<f32>, layer: i32) -> vec4<f32> {
#ifdef MID_CRASTER
    let s = exp2(frame.renscale.x);
    return textureSampleGrad(blade_tex, blade_samp, uv, layer, cr_duv_dx * s, cr_duv_dy * s);
#else
    return textureSampleBias(blade_tex, blade_samp, uv, layer, frame.renscale.x);
#endif
}

// RFG-117: how far the ground colour may pull this texel (the PlantMat's SatMapBlendMask, uploaded
// as blade layers 8..15 when native_tuft2.w is set; 1 = everywhere, the pre-mask behaviour). The
// array is sRGB, the mask is authored linear: re-encode what the sampler decoded.
fn native_sat_mask(uv: vec4<f32>) -> f32 {
    if (grass.native_tuft2.w < 0.5) { return 1.0; }
    let m = grass_blade_sample(uv.xy, blade_layer(uv.z) + 8).r;
    return select(1.055 * pow(m, 1.0 / 2.4) - 0.055, m * 12.92, m <= 0.0031308);
}

fn grass_shade(in: VsOut) -> vec4<f32> {
    let shading_detail = blade_shading_detail(in.blade_uv.xy);
    let height_detail = blade_height_resolution(length(vec2<f32>(grass_ddx_uv(in.blade_uv.xy).y, grass_ddy_uv(in.blade_uv.xy).y)));
    let view_dir = -in.world_rel / max(length(in.world_rel), 0.0001);
    let ramp_detail = grass_ramp_detail(shading_detail, height_detail, view_dir.y, GRASS_MEDIUM_LIGHTING);
    let world = in.world_rel + frame.cam_pos.xyz;
    let base = vec3<f32>(0.055, 0.095, 0.034);
    let tip = vec3<f32>(0.18, 0.23, 0.10);
    // 0.70 root shade = the long-standing mix(0.30, 1.0, t*t).
    let root = mix(1.0 - blade_root_shade(), 1.0, in.height_t * in.height_t);
    let field_tint = clump_noise(world.xz, 0.003, 0x5e3a91c7u);
    let blade_tint = mix(in.seed, field_tint, 0.55);
    let variation = mix(1.0, mix(0.78, 1.20, blade_tint), grass.debug_flags.z);
    // A restrained, field-coherent highlight makes gusts readable without
    // turning grass into emissive green waves.
    let gust_highlight = 1.0 + in.wind_gust * clamp(grass.wind_strength, 0.0, 1.5) * (0.035 + 0.075 * in.height_t);
    let procedural = mix(base, tip, in.height_t) * root * variation * gust_highlight;
    // GRS-D: the archetype layer supplies midrib, fibre and dry-tip detail. It
    // is blended toward the procedural colour by distance so the field-scale
    // tint, gust highlight and per-blade variation all still apply -- the
    // texture adds surface detail, it does not replace the palette.
    // The layer already carries the species' own root-to-tip gradient, so it
    // REPLACES the procedural ramp rather than multiplying it. Multiplying was
    // wrong: the atlas averages ~0.17 linear, so `procedural * blade * 2` scaled
    // near grass to about a third of its brightness while barely showing detail.
    // Photo veins can alias as sub-pixel blades move in the wind. A small
    // positive mip bias stabilises that fine detail while keeping it readable
    // at the close ranges where this near-LOD texture is actually visible.
    let blade = grass_blade_sample(in.blade_uv.xy, blade_layer(in.blade_uv.z));
    var blade_colour = blade.rgb;
    if (grass.native.x > 0.0) {
        // RFG-138: the means are measured for set 0's eight layers only; another set keeps its own
        // sampled colour rather than drifting towards grass_03's green with distance.
        let mean_layer = u32(blade_layer(in.blade_uv.z));
        let layer_mean_native = select(vec4<f32>(0.0), grass.blade_layer_means[min(mean_layer, 7u)], mean_layer < 8u);
        blade_colour = native_blade_colour(blade.rgb, layer_mean_native, shading_detail);
    } else {
        // The procedural atlas has several green, yellow and brown species.
        // Keep their fibres and luminance relief, but give the OFP meadow one
        // restrained palette rather than small contrasting colour islands.
        let luma_weights = vec3<f32>(0.2126, 0.7152, 0.0722);
        let layer_mean = grass.blade_layer_means[min(u32(in.blade_uv.z), 7u)];
        let mean_luma = select(0.17, dot(layer_mean.rgb, luma_weights), layer_mean.w > 0.0);
        let texture_relief = clamp(dot(blade.rgb, luma_weights) / max(mean_luma, 0.02), 0.75, 1.25);
        blade_colour = mix(base, tip, in.height_t) * texture_relief;
#ifdef GRASS_LOOK2
        // GRASS-LOOK2: the photographed CC0 blade's own hue variation, about the meadow palette.
        blade_colour = blade_colour * mix(vec3<f32>(1.0), look2_layer_chroma(blade.rgb, layer_mean), 0.5);
#endif
    }
    // Alpha cut-out cards: the silhouette comes from the texture, not the quad,
    // which is what buys shape variety without more geometry. It costs the early-Z
    // the solid path enjoys, so it is a toggle and not the default -- measure
    // before switching it on for good.
    // The atlas carries its own species gradient, but it is authored shallow --
    // multiplied straight in, the near field lost the root ramp entirely and
    // read as one pale wash (the owner's "grass looks flat"). Re-apply 75% of
    // the procedural root shade on top, so the Blade root shade slider governs
    // the textured near field too instead of going inert inside 35 m.
    var textured = blade_colour * variation * gust_highlight * mix(1.0, root, 0.75);
    if (grass.native.x > 0.0 && grass.native2.x > 0.0 && grass_has_satellite()) {
        // RFG-091: Reforger's blade layer is authored grey-green and takes its colour from
        // the satellite map (`SatMapLerp 0.8`). With no satellite pages on the native path,
        // the ground's mean albedo stands in: the atlas keeps its luminance structure, the
        // ground lends its hue and saturation.
        let luma = vec3<f32>(0.2126, 0.7152, 0.0722);
        let ground = grass_ground_colour(world.xz);
        let recoloured = ground * (dot(blade_colour, luma) / max(dot(ground, luma), 0.02));
        // No root shade: the atlas tuft carries its own base darkening.
        // RFG-117: SatMapLerp scaled per texel by the PlantMat's SatMapBlendMask (layers 8..15).
        // RFG-138: each PlantMat its own SatMapLerp (wheat 0.65, cut wheat 0.5, grass 0.8); the set
        // is the array layer's 16-layer block.
        var lerp = grass.native2.x;
        if (blade_sets_on() && native_tufts_on()) {
            lerp = grass.tuft_sets[min(u32(in.blade_uv.z + 0.5) / 16u, 7u) * 2u + 1u].z;
        }
        textured = mix(blade_colour, recoloured, clamp(lerp, 0.0, 1.0) * native_sat_mask(in.blade_uv)) *
            variation * gust_highlight;
    }
    // shape_mix.w scales the photo texture globally on top of the distance fade
    // already in blade_uv.w, so the detail can be dialled back without deleting
    // the atlas and falling all the way to procedural.
    let texture_amount = in.blade_uv.w * clamp(grass.shape_mix.w, 0.0, 1.0);
#ifdef GRASS_LOOK2
    // GRASS-LOOK2 pays for its own terms here: the stock path evaluates the same dry-patch noise
    // field up to three times per fragment (dry_patch, the footprint mean, the look picker's
    // mask); LOOK2 evaluates it once and hands it to all three. Same field, same values.
    let l2_dry = dry_patch_mask(world.xz);
    var dry_colour = blade_dry_point(mix(procedural, textured, texture_amount), in.height_t, l2_dry);
#else
    var dry_colour = dry_patch(mix(procedural, textured, texture_amount), world.xz, in.height_t);
#endif
    if (ramp_detail < 1.0 && grass.native.x <= 0.0) {
        // Seed tint is constant per blade, and field tint fades across roughly 333 metres; keep
        // both rather than erasing the meadow's stable colour variation.
        var mean = blade_ramp_mean(base, tip, blade_root_shade(),
            in.wind_gust * clamp(grass.wind_strength, 0.0, 1.5), in.blade_taper);
        mean.colour *= variation;
        mean.height_colour *= variation;
#ifdef GRASS_LOOK2
        let patch_mask = l2_dry;
#else
        let amount = clamp(grass.look.y, 0.0, 1.0);
        var patch_mask = 0.0;
        if (amount > 0.001) {
            let field = clump_noise(world.xz, max(grass.look.z, 0.002), 0x93b5e1a7u);
            patch_mask = smoothstep(1.0 - amount, 1.0 - amount * 0.05, field);
        }
#endif
        dry_colour = mix(blade_dry_mean(mean, patch_mask), dry_colour, ramp_detail);
    }
    let graded = grass_saturation(dry_colour);
    // Per-patch hue drift on top of the luminance-only colour variation above:
    // warm straw one way, cool blue-green the other, on a smooth ~333 m field of its own
    // so it lines up with neither the dry patches nor the density. 0 = none.
    let hue_field = clump_noise(world.xz, 0.003, 0x7a1c3e5du);
    let hue_tint = mix(vec3<f32>(1.10, 1.00, 0.78), vec3<f32>(0.88, 1.00, 1.12), hue_field);
    // The hue drift exists for the procedural blades; on a native atlas it read as lilac.
    let hued = graded * mix(vec3<f32>(1.0), hue_tint, blade_hue_variation() * select(1.0, 0.0, grass.native.x > 0.0));
    // Contrast about the palette's own mid-tone (the root/tip pair at half height
    // and mean root shade), so 1.0 is exactly the untouched palette. Applied
    // before the tint, so the tint still does what it did.
    let pivot = mix(base, tip, 0.5) * 0.65;
    var albedo = grass.tint_procedural.rgb *
        max((hued - pivot) * blade_contrast() + pivot, vec3<f32>(0.0));
#ifdef GRASS_LOOK2
    if ((in.look & 255u) != 0u) {
        albedo = look_albedo(albedo, in.look & 255u, in.blade_uv.xy, in.height_t, in.seed);
    }
    if (grass.native.x <= 0.0) {
        if ((in.look & (LOOK_HEAD_GEOM | LOOK_HEAD_BIT)) == 0u) {
            albedo = look2_blade_albedo(albedo, in.look, in.height_t, l2_dry, shading_detail);
            let l2_luma = dot(albedo, vec3<f32>(0.2126, 0.7152, 0.0722));
            albedo = max(mix(vec3<f32>(l2_luma), albedo, LOOK2_SATURATION), vec3<f32>(0.0)) * LOOK2_GRADE;
            let l2_graded_luma = dot(albedo, vec3<f32>(0.2126, 0.7152, 0.0722));
            albedo = max(mix(vec3<f32>(l2_graded_luma), albedo, LOOK2_GRADE_SATURATION), vec3<f32>(0.0));
            albedo = grass_ground_desat(albedo);
        } else {
            albedo = albedo * LOOK2_HEAD_GAIN;
        }
    }
#else
    if (in.look != 0u) {
        albedo = look_albedo(albedo, in.look, in.blade_uv.xy, in.height_t, in.seed);
    }
#endif
    if ((grass.card_skip.w & 1u) != 0u && grass.native.x <= 0.0) {
        // STEPPE look: ~40 m drifts of cured, golden grass with wide, soft edges, drier towards the tips
        // (and so on the tall stems). The first cut used ~8 m cells and a narrow edge; the owner read
        // that as a camouflage pattern (2026-10-31). Pure arithmetic, no texture taps.
        let cured = smoothstep(0.30, 0.80, clump_noise(world.xz, 0.025, 0x2c9d41b7u));
        let blade_luma = dot(albedo, vec3<f32>(0.2126, 0.7152, 0.0722));
        // A real straw reflectance (not scaled from the green blade, whose luma is far too low to show).
        let straw = vec3<f32>(0.50, 0.37, 0.13) * (0.7 + 3.0 * blade_luma);
        albedo = mix(albedo, straw, cured * mix(0.55, 0.95, in.height_t));
    }
    if (grass.native.x > 0.0) {
        // RFG-091: the grading chain above (saturation, dry patches, hue drift, contrast
        // about a GREEN pivot, the procedural tint) was built for the procedural blades;
        // on a grey-brown native atlas the contrast step pushed every blade away from
        // green -- towards magenta. The native blade is its atlas, ground-tinted, lit.
        albedo = textured;
    }
    // Bend card normals toward an upright rounded-blade normal. This avoids
    // the flat dark-side look of a raw ribbon while preserving its silhouette.
    let upright = vec3<f32>(0.0, 1.0, 0.0);
#ifdef GRASS_LOOK2
    // GRASS-LOOK2: under the real sun a meadow is lit as a canopy, not as vertical cards -- a high
    // sun lit only a blade's edge and the field stayed a dark stubble on a sunlit lawn.
    let look2_up = select(0.24, 0.50, grass.native.x <= 0.0);
    let resolved_normal = normalize(mix(normalize(in.normal), upright, look2_up));
#else
    let resolved_normal = normalize(mix(normalize(in.normal), upright, 0.24));
#endif
    let n = normalize(mix(upright, resolved_normal, shading_detail));
    let light_dir = grass_light_dir();
    let ndl = max(dot(n, light_dir), 0.0);
    let wrap = max((dot(n, light_dir) + 0.35) / 1.35, 0.0);
    let terrain_shadow = max(terrain_sun_shadow(world.xz, world.y), canopy_sun_shadow(world));
    let cloud_lit = grass_sun_open(in.world_rel, world.xz);
    // Blade-on-blade: (sun occlusion, ambient AO). Identity at strength 0.
    // RFG-091: the blade-on-blade terms assume a bare procedural blade; the native atlas is
    // already a lit tuft, and the two together were black.
    let self_shadow = select(blade_self_shadow_terms(in.world_rel, n, in.height_t,
                             in.blade_taper, ramp_detail), vec2<f32>(0.0, 1.0),
                             grass.native.x > 0.0);
#ifdef GRASS_LOOK2
    // GRASS-LOOK2: under the real sun the lower blade is shaded by its neighbours (no extra shadow
    // tap: the clump's own occlusion profile, its footprint mean when the blade is unresolved).
    // Unresolved: the profile's footprint mean (0.55 for the meadow tapers, blade_height_ao_mean
    // 0.50-0.60) as a constant -- the closed form costs a pow and a dozen divides per fragment.
    let look2_occl = mix(0.55, smoothstep(0.0, 0.85, in.height_t), ramp_detail);
    let look2_sun = select(1.0, LOOK2_SUN_GAIN * mix(0.30, 1.0, look2_occl), grass.native.x <= 0.0);
    let look2_sss = select(1.0, LOOK2_SUN_GAIN, grass.native.x <= 0.0);
#else
    let look2_sun = 1.0;
    let look2_sss = 1.0;
#endif
    let direct = frame.sun_diffuse.rgb * mix(ndl, wrap, 0.35) *
        (1.0 - max(max(terrain_shadow, self_shadow.x), sss_bend_occ(in.clip.xy))) * cloud_lit * look2_sun;
    let ambient_sky = grass_sky_fill(normalize(mix(n, vec3<f32>(0.0, 1.0, 0.0), 0.45)), view_dir, light_dir) * sky_vis_ao(world.xz) *
        canopy_sky_ao(world) * self_shadow.y;
    let ambient = grass_gi_ambient(ambient_sky, world, normalize(mix(n, vec3<f32>(0.0, 1.0, 0.0), 0.45)),
        canopy_sky_ao(world) * self_shadow.y);
    let transmission = species_transmission(u32(in.blade_uv.z));
    let transmission_amount = pow(max(dot(view_dir, -light_dir), 0.0), 1.5) * (1.0 - ndl) *
        grass.debug_flags.w * transmission.w;
    let subsurface = transmission.rgb * transmission_amount * frame.sun_diffuse.rgb * (1.0 - terrain_shadow) * cloud_lit * look2_sss;
    // Reuse the existing 6m/11m stable fields for rounded clump orientation.
    // The width-filtered blade normal above remains the diffuse authority.
    let clump_normal = normalize(vec3<f32>((field_tint - 0.5) * 0.24, 1.0, (hue_field - 0.5) * 0.24));
    let half_direction = (light_dir + view_dir) / max(length(light_dir + view_dir), 0.0001);
    let sheen_amount = grass_broad_sun_response(dot(clump_normal, half_direction), height_detail,
        view_dir.y, GRASS_MEDIUM_LIGHTING);
    let sheen = frame.sun_diffuse.rgb * vec3<f32>(0.85, 1.0, 0.75) * sheen_amount *
        (1.0 - max(max(terrain_shadow, self_shadow.x), sss_bend_occ(in.clip.xy))) * cloud_lit * look2_sss;
    // GRASS-SKY-TRANSMIT: the sky/GI ambient (already occluded) passes through the thin blade, tinted by
    // the species transmission colour; less where the sun already lights the face.
    let sky_transmit = transmission.rgb * transmission.w * ambient * (GRASS_SKY_TRANSMIT * (1.0 - 0.5 * ndl));
    let lit = albedo * (ambient + direct + subsurface + sky_transmit) + sheen;
#ifdef GRASS_DEBUG_ALBEDO
    return vec4<f32>(albedo, 1.0);
#endif
#ifdef GRASS_DEBUG_DIRECT
    return vec4<f32>(direct * 0.25, 1.0);
#endif
#ifdef GRASS_DEBUG_AMBIENT
    return vec4<f32>(ambient, 1.0);
#endif
#ifdef GRASS_DEBUG_TERMS
    return vec4<f32>(terrain_shadow, cloud_lit, ndl, 1.0);
#endif
    let fogged = apply_fog(lit, in.world_rel);
    return vec4<f32>(select(lit, fogged, grass.render_flags.y >= 0.5), 1.0);
}

@fragment
fn fs_grass_far(in: VsOut) -> @location(0) vec4<f32> {
    let world = in.world_rel + frame.cam_pos.xyz;
    let field_noise = clump_noise(world.xz, 0.003, 0x5e3a91c7u);
    // Keep the proxy close to terrain colour: it supplies the distant grassy
    // field, not bright individual blades. The same aerial fog removes it
    // naturally at the horizon.
    let gust_highlight = 1.0 + in.wind_gust * clamp(grass.wind_strength, 0.0, 1.5) * 0.05;
    // The outer proxy's colour is DERIVED from the grass it stands in for, not
    // authored separately. Two hardcoded greens were the reason this ring read as
    // a different material painted on the ground: they were tuned against the
    // 2001 palette and never moved when the field switched to photographed
    // plates, so the far ring stayed dark olive while everything nearer went
    // green. Take the primary plate's measured mean through the same correction
    // chain as the cards when they are in use, and the procedural blade palette
    // when they are not, so the join is a change of detail, not of material.
    let photo_far = grass.species_mix.w > 0.5;
    // Same chain as tuft_shade, tone lift included, or the proxy would sit at
    // the plates' RAW tone under lifted cards -- the material change this ring
    // exists to avoid.
    let mean_a3 = grass.layer_means[0].rgb * PHOTO_TONE_CORRECTION *
        clamp(grass.renderer.y, 0.5, 2.5) * card_tone_gain(0u);
    let mean_luma = dot(mean_a3, vec3<f32>(0.2126, 0.7152, 0.0722));
    let photo_base = mix(vec3<f32>(mean_luma), mean_a3, clamp(grass.photo_mix.y, 0.0, 2.0));
    // The procedural blades run root-to-tip base..tip; a ground proxy stands for
    // the whole blade, so it uses the same pair averaged toward the tip.
    let procedural_base = mix(vec3<f32>(0.055, 0.095, 0.034), vec3<f32>(0.18, 0.23, 0.10), 0.65);
    let field_base = select(procedural_base, photo_base, photo_far);
    // Keep the field-scale light/dark mottle the proxy always had, about the
    // chosen base rather than between two constants.
    let tint_source = select(grass.tint_procedural.rgb, grass.tint_photo.rgb, photo_far);
    let albedo = grass_ground_desat(tint_source *
        grass_saturation(dry_patch(field_base * mix(0.72, 1.28, field_noise) * gust_highlight,
                                   world.xz, 0.65)));
    let macro_dx = clump_noise(world.xz + vec2<f32>(1.0, 0.0), 0.075, 0x4f93d71bu) -
        clump_noise(world.xz - vec2<f32>(1.0, 0.0), 0.075, 0x4f93d71bu);
    let macro_dz = clump_noise(world.xz + vec2<f32>(0.0, 1.0), 0.075, 0x4f93d71bu) -
        clump_noise(world.xz - vec2<f32>(0.0, 1.0), 0.075, 0x4f93d71bu);
    let macro_normal = normalize(vec3<f32>(-macro_dx * 0.24, 1.0, -macro_dz * 0.24));
    let n = normalize(mix(mix(in.normal, macro_normal, 0.42), vec3<f32>(0.0, 1.0, 0.0), 0.48));
    let light_dir = grass_light_dir();
    let diffuse = max((dot(n, light_dir) + 0.35) / 1.35, 0.0);
    let terrain_shadow = max(terrain_sun_shadow(world.xz, world.y), canopy_sun_shadow(world));
    let cloud_lit = grass_sun_open(in.world_rel, world.xz);
    let direct = frame.sun_diffuse.rgb * diffuse * (1.0 - terrain_shadow) * cloud_lit;
    let ambient = sky_irradiance(n) * sky_vis_ao(world.xz);
    let lit = albedo * (ambient + direct);
    let fogged = apply_fog(lit, in.world_rel);
    return vec4<f32>(select(lit, fogged, grass.render_flags.y >= 0.5), 1.0);
}

// GRS-E — photographed tuft card. Alpha-tested cutout, so it must discard in
// BOTH the colour and prepass entries or the prepass would stamp opaque
// rectangles into the depth/normal buffer.
// The atlas mip chain preserves coverage against 0.5 (blade_atlas.rs), so that
// stays the neutral value; the control exists because several local family
// plates carry JPEG opacity maps whose compression noise around thin stems
// flickers, and trimming those partial texels is the direct remedy.
fn tuft_alpha_cutoff() -> f32 {
    return clamp(grass.place.w, 0.05, 0.95);
}

// The A2/A3 tone correction every photographed plate goes through before the
// user's brightness: A3's clutter albedo is authored warmer/duller than CWA's
// meadow palette. ONE definition, so the card, its contrast pivot and the far
// proxy that stands in for it cannot drift apart.
const PHOTO_TONE_CORRECTION: vec3<f32> = vec3<f32>(0.74, 1.22, 0.56);

// PHOTO CARD TONE LIFT (card_tone.x = target luma, .y = gain cap; renderer-owned,
// see CardTone in grass/mod.rs). Per LAYER, from the plate mean the renderer
// measures at upload (layer_means), never below 1 and never above the cap.
//
// This stands in for the clutter MATERIAL, which the card path never reads. An
// Arma clutter plate is authored to be multiplied by its rvmat's lighting gains
// -- Takistan's c_plants / c_grass_desert rvmats are ambient 10, forcedDiffuse
// 2.5, diffuse 0 -- so the texels themselves are dark: the seven Takistan
// plates decode (Bohemia's ImageToPAA) to opaque linear luma means of 0.054 to
// 0.243, against 0.63 for the A3 stock plate this whole chain was tuned on.
// Drawn raw, under a sun that puts the terrain at ~0.44 linear, a TK card is a
// flat dark silhouette in BOTH rings. Lifting each plate's mean to the target
// puts every atlas where the tuning was done; a plate already at or above it is
// untouched, so an A3 atlas renders exactly as before.
//
// Not premultiplied alpha, measured: the plates' transparent texels carry
// colour and their partial-alpha texels are as bright as the opaque ones, so
// dividing by alpha would be wrong. Not the contrast pivot: layer_means are
// linear and per layer. The exact per-class gains want the C++ atlas builder to
// read each class's rvmat and pass a per-layer gain over the ABI; this is the
// data-driven stand-in until then. 0 target = off (the raw look, for A/B).
fn card_tone_gain(layer: u32) -> f32 {
    // Not `target`: a WGSL reserved word, and composition fails on it.
    let tone_target = grass.card_tone.x;
    if (tone_target <= 0.001) { return 1.0; }
    let plate_mean = grass.layer_means[min(layer, 31u)].rgb * PHOTO_TONE_CORRECTION;
    let plate_luma = dot(plate_mean, vec3<f32>(0.2126, 0.7152, 0.0722));
    return clamp(tone_target / max(plate_luma, 0.005), 1.0, max(grass.card_tone.y, 1.0));
}

// Near clumps already render into the cascade shadow map. Sample that same map
// at the cut-out cards so one clump can shade another -- grass-on-grass
// shadowing is most of what stops a field of photographed plates reading as
// stickers. Strength is a Grass-tab control: terrain and cloud shadows remain
// the authoritative long-range occluders, so this only has to supply contact
// contrast, and solid-black cards are a worse error than a flat one.
fn tuft_csm_shadow(world_rel: vec3<f32>, normal: vec3<f32>) -> f32 {
    // Contact shadowing only. Past the first cascades a shadow texel is larger
    // than a whole clump, so every card samples a map that its neighbours have
    // filled and the result degenerates into a flat darkening of the distance --
    // the second reason photographed grass got darker as it receded. Fade it out
    // where it stops describing anything.
    let range_fade = 1.0 - smoothstep(45.0, 95.0, length(world_rel));
    return shadow_strength(world_rel, normal, 1.0, dpdx(world_rel), dpdy(world_rel)) *
        clamp(grass.photo.z, 0.0, 1.0) * range_fade;
}

fn tuft_luma(uv: vec2<f32>, layer: i32) -> f32 {
    let c = textureSampleBias(tuft_tex, blade_samp, uv, layer, 0.75);
    // Weight by alpha so the transparent gaps BETWEEN stems read as background
    // rather than as dark texels, which would invert the contour of every edge.
    return dot(c.rgb, vec3<f32>(0.2126, 0.7152, 0.0722)) * c.a;
}

// Rebuild a per-texel surface normal from the photograph's own luma, so
// individual stems inside one card catch the sun differently. The base stays
// upright: the two crossed cards face different ways, and lighting their card
// normal made the same clump brighten or darken as the camera orbited it.
//
// `card_normal` is what vs_grass_mid_tuft wrote, from which the card's
// horizontal axis is recoverable exactly: n = normalize(-axis.z, 1.15, axis.x).
fn tuft_contour_normal(uv: vec2<f32>, layer: i32, card_normal: vec3<f32>) -> vec3<f32> {
    let strength = clamp(grass.photo.y, 0.0, 2.0);
    let up = vec3<f32>(0.0, 1.0, 0.0);
    if (strength <= 0.001) { return up; }
    let n = normalize(card_normal);
    let tangent = normalize(vec3<f32>(n.z, 0.0, -n.x));
    // Horizontal facing of the card, used for the vertical gradient's tilt.
    let facing_xz = vec3<f32>(n.x, 0.0, n.z);
    let facing = select(tangent, normalize(facing_xz), dot(facing_xz, facing_xz) > 0.0001);
    // Keep close relief, but filter it as the photograph becomes unresolved.
    // Preserving full-strength gradients at every mip made tiny wind-blown
    // stems flash between sunlit and shaded in aerial views.
    let footprint = max(length(dpdx(uv)), length(dpdy(uv)));
    let texel = max(2.0 / 1024.0, footprint * 1.5);
    let dimensions = vec2<f32>(textureDimensions(tuft_tex));
    let texel_footprint = max(length(dpdx(uv) * dimensions), length(dpdy(uv) * dimensions));
    let relief_detail = select(1.0, 1.0 - smoothstep(2.0, 8.0, texel_footprint), GRASS_FILTER_SUBPIXEL);
    let du = tuft_luma(uv + vec2<f32>(texel, 0.0), layer) - tuft_luma(uv - vec2<f32>(texel, 0.0), layer);
    // Texture v runs downward, so a positive dv means brighter BELOW.
    let dv = tuft_luma(uv + vec2<f32>(0.0, texel), layer) - tuft_luma(uv - vec2<f32>(0.0, texel), layer);
    let k = strength * 3.2;
    let tilt = tangent * (-du * k) + facing * (dv * k * 0.6);
    // Bound the tilt. `du` is an alpha-weighted luma difference, so at a stem
    // edge it is the whole stem luma: on a bright plate that is k * 0.5 = 3 at
    // the default strength, a normal 71 degrees off vertical whose sun term
    // swings from full to nothing across ONE texel. Every frame the wind moves
    // the taps a fraction of a texel, so that swing is per-pixel lighting
    // noise -- sparkle. Capping the tangent length at 1.2 (~50 degrees) keeps the
    // relief on every plate and removes only the flip; plates whose gradients
    // never reach it (the dark A2 sets, du ~0.05-0.1) are untouched.
    let tilt_len = length(tilt);
    let bounded = tilt * (min(tilt_len, 1.2) / max(tilt_len, 1e-5));
    return normalize(up + bounded * relief_detail);
}

// The ONE texture fetch every card entry point makes. Thin photographed stems
// otherwise flip alpha coverage between adjacent mip levels as the camera moves;
// a modest positive bias makes the card settle before it reaches sub-pixel size
// without softening close clumps. Colour, prepass and A2C twins all go through
// here so they sample the same mip of the same texel and agree on the alpha.
fn tuft_sample(in: VsOut) -> vec4<f32> {
    return textureSampleBias(tuft_tex, blade_samp, in.blade_uv.xy, blade_layer(in.blade_uv.z), 0.75);
}

// Alpha-to-coverage for the cards under MSAA (grass/mod.rs builds the *_a2c
// pipelines with alpha_to_coverage_enabled when the scene is multisampled).
//
// This is what the "flickering" on the card path actually was. A card's alpha
// test used to be one hard `discard` at the pixel centre; the cards sway in the
// wind every frame (sample_wind_field runs on terrain.time), so a stem edge a
// pixel wide crossing a pixel centre pops that whole pixel on and off from one
// frame to the next -- and with several plates stacked over every point of the
// field, every pixel had several such edges. Nothing else on this path varies at
// a fixed camera: placement is a hash of the integer world cell, the atomic
// compaction only permutes instance ORDER, and depth resolves order.
//
// A2C gives an edge four coverage levels instead of one, so a moving edge
// slides through 25% steps rather than snapping, and the sharpen (the same
// Wyman/McGuire rescale the object foliage uses, gbuffer::a2c_coverage) keeps
// the transition ~1 px wide so JPEG alpha noise near the cutoff dithers instead
// of popping. The colour pass and the prepass twin MUST emit the same coverage
// or the prepass writes depth to samples the colour pass never shades: both call
// this from uniform control flow, before any discard, on the same sample.
fn tuft_coverage(tex_a: f32) -> f32 {
    return a2c_coverage(tex_a, tuft_alpha_cutoff());
}

// Shading shared by the discard and A2C colour entries. `tex` is tuft_sample(in).
fn tuft_shade(in: VsOut, tex: vec4<f32>) -> vec3<f32> {
    let world = in.world_rel + frame.cam_pos.xyz;
    let height_detail = blade_height_resolution(length(vec2<f32>(dpdx(in.blade_uv.y), dpdy(in.blade_uv.y))));
    // The photo already carries base-to-tip shading, so only the field-scale
    // tint and gust highlight are applied on top -- re-adding the procedural
    // root darkening would double up what the photograph already shows.
    let field_tint = clump_noise(world.xz, 0.006, 0x5e3a91c7u);
    let variation = mix(1.0, mix(0.82, 1.16, mix(in.seed, field_tint, 0.55)), grass.debug_flags.z);
    let gust_highlight = 1.0 + in.wind_gust * clamp(grass.wind_strength, 0.0, 1.5) * 0.05;
    // The authored clump is already the right colour -- measured opaque mean
    // (0.525, 0.622, 0.127), green on every texel -- so its own albedo is used
    // directly. No palette substitution: that was only needed for the legacy
    // 2001 PAA fallback, whose hue is grey-teal. If that fallback is ever the
    // active texture the mid ring will look desaturated, which is why the
    // authored PNG is preferred at load time.
    // A3's clutter albedo is authored warmer/duller than CWA's sunlit meadow
    // palette. Calibrate only the photographed-tuft path, never legacy grass.
    // The source plate is deliberately dry/brown and CWA's blue skylight makes
    // its uncorrected shadowed stems read slate grey. Lift green enough for a
    // meadow while retaining red/blue stem variation; the former 1.85 green
    // multiplier made bright patches unnaturally saturated.
    let photo_brightness = clamp(grass.renderer.y, 0.5, 2.5);
    // The per-layer material stand-in (card_tone_gain) multiplies BOTH the
    // sample and its contrast pivot below, so contrast stays brightness-neutral.
    let tone_gain = card_tone_gain(u32(in.blade_uv.z));
    // A native world's clutter atlas is authored albedo, lit by the real sun (grass_light_dir):
    // the A3 plate calibration and its white sun sheen were both made for sky-lit A3 plates and
    // bleach it to mint.
#ifdef GRASS_PLANTS
    // GRASS-PLANTS cards (vs_grass_plant, blade_uv.w < 0) are a plant's own albedo too.
    let plant_card = in.blade_uv.w < 0.0;
    let native_card = grass.native2.w > 0.5 || plant_card;
#else
    let native_card = grass.native2.w > 0.5;
#endif
    let tone_correction = select(PHOTO_TONE_CORRECTION, vec3<f32>(1.0), native_card);
    let a3_albedo = tex.rgb * tone_correction * photo_brightness * tone_gain;
    // The source plates have strong chlorophyll green. Keep their natural
    // stem variation but pull this card-only correction toward luma before
    // the user's global grass saturation is applied.
    let photo_luma = dot(a3_albedo, vec3<f32>(0.2126, 0.7152, 0.0722));
    // Saturation of the photographed cards about their own luma, exposed
    // separately from the field-wide grass saturation so the plates can be
    // matched to the procedural grass rather than moved with it.
    let photo_sat = clamp(grass.photo_mix.y, 0.0, 2.0);
    let photo_natural = mix(vec3<f32>(photo_luma), a3_albedo, photo_sat);
    // Contour contrast. The source plates are flatly lit by design, so pushing
    // contrast about their own mean is what separates individual stems from the
    // mass behind them. 1.0 leaves the photograph exactly as authored.
    //
    // The pivot is the LAYER'S OWN mean, run through the same correction chain
    // as the sample so the two are directly comparable. A constant pivot made
    // contrast darken every plate whose mean fell below it -- and darken it MORE
    // with distance, because mip averaging pulls each texel toward that mean, so
    // the near-field cancellation between bright stems and dark gaps disappears.
    let contrast = clamp(grass.photo.x, 0.5, 2.5);
    let mean_a3 = grass.layer_means[min(u32(in.blade_uv.z), 31u)].rgb *
        tone_correction * photo_brightness * tone_gain;
    let mean_luma = dot(mean_a3, vec3<f32>(0.2126, 0.7152, 0.0722));
    let plate_pivot = mix(vec3<f32>(mean_luma), mean_a3, photo_sat);
    let shaped = max((photo_natural - plate_pivot) * contrast + plate_pivot, vec3<f32>(0.0));
    // Light does not reach the base of a clump. Occluding it there gives the
    // card a bottom, which is most of why an unoccluded plate floats.
    let root_ao = mix(1.0 - clamp(grass.photo.w, 0.0, 1.0), 1.0, smoothstep(0.0, 0.55, in.height_t));
    var albedo = grass_ground_desat(grass.tint_photo.rgb *
        grass_saturation(dry_patch(shaped * variation * gust_highlight * root_ao, world.xz, in.height_t)));
    // RFG-108: a native card is the plant's own authored albedo, rasterised from its model.
    // The chain above is A3 plate calibration -- saturation 0.62, contrast 1.35 about the
    // plate mean, straw dry patches, the field tint -- and turned Everon's nettles and
    // thistles grey-white. Only the base occlusion and the per-plant variation stay.
    if (native_card) {
        albedo = tex.rgb * variation * root_ao;
    }
    // Photo cards are crossed billboards, so the base normal stays upright:
    // lighting the card's own facing made one clump brighten or darken as the
    // camera orbited it. The photograph's luma gradient then perturbs that
    // upright normal per texel, which is view-stable and gives the silhouette
    // real relief instead of one flat value across the whole plate.
    let n = tuft_contour_normal(in.blade_uv.xy, blade_layer(in.blade_uv.z), in.normal);
#ifdef GRASS_PLANTS
    // A plant is lit by the real sun whatever sign the OFP blades use.
    let light_dir = select(grass_light_dir(), normalize(-frame.sun_dir_world.xyz), plant_card);
#else
    let light_dir = grass_light_dir();
#endif
    let ndl = max(dot(n, light_dir), 0.0);
    let wrap = max((dot(n, light_dir) + 0.35) / 1.35, 0.0);
    let terrain_shadow = max(terrain_sun_shadow(world.xz, world.y), canopy_sun_shadow(world));
    // Grass shadowing grass. The cascade already contains these same cards
    // (draw_shadow submits the near and mid tuft rings), so this is a real
    // occlusion test, not a fake.
    // SSS-BEND-001: the screen-space sun shadow joins the cascade's (0 when off).
    let clump_shadow = max(tuft_csm_shadow(in.world_rel, n), sss_bend_occ(in.clip.xy));
    let cloud_lit = grass_sun_open(in.world_rel, world.xz);
    let direct = frame.sun_diffuse.rgb * mix(ndl, wrap, 0.5) *
        (1.0 - max(terrain_shadow, clump_shadow)) * cloud_lit;
    // Ambient keeps the softer half-upright normal: the contour detail belongs
    // in the sun term, and applying it to skylight only flattens it again.
    let view_dir = -in.world_rel / max(length(in.world_rel), 0.0001);
    let ambient_sky = grass_sky_fill(normalize(mix(n, vec3<f32>(0.0, 1.0, 0.0), 0.45)), view_dir, light_dir) * sky_vis_ao(world.xz);
    let ambient = grass_gi_ambient(ambient_sky, world, normalize(mix(n, vec3<f32>(0.0, 1.0, 0.0), 0.45)), 1.0);
    let broad_field = clump_noise(world.xz, 0.005, 0x7a1c3e5du);
    let clump_normal = normalize(vec3<f32>((field_tint - 0.5) * 0.24, 1.0, (broad_field - 0.5) * 0.24));
    let half_direction = (light_dir + view_dir) / max(length(light_dir + view_dir), 0.0001);
    let sheen_amount = grass_broad_sun_response(dot(clump_normal, half_direction), height_detail,
        view_dir.y, GRASS_MEDIUM_LIGHTING);
    let sheen = frame.sun_diffuse.rgb * vec3<f32>(0.85, 1.0, 0.75) * sheen_amount *
        (1.0 - max(terrain_shadow, clump_shadow)) * cloud_lit * select(1.0, 0.0, native_card);
    let sky_tint = min(albedo * 1.8 / max(dot(albedo, vec3<f32>(0.2126, 0.7152, 0.0722)), 0.02) * 0.5, vec3<f32>(1.5));
    let lit = albedo * (ambient + direct + sky_tint * ambient * (GRASS_SKY_TRANSMIT * (1.0 - 0.5 * ndl))) + sheen;
#ifdef GRASS_DEBUG_ALBEDO
    return albedo;
#endif
#ifdef GRASS_DEBUG_DIRECT
    return direct * 0.25;
#endif
#ifdef GRASS_DEBUG_AMBIENT
    return ambient;
#endif
    let fogged = apply_fog(lit, in.world_rel);
    return select(lit, fogged, grass.render_flags.y >= 0.5);
}

// Hard-cutout card colour: the 1x (no MSAA) path, and the WGR_GRASS_CARD_A2C=0 A/B.
@fragment
fn fs_grass_mid_tuft(in: VsOut) -> @location(0) vec4<f32> {
    let tex = tuft_sample(in);
    if (tex.a < tuft_alpha_cutoff()) { discard; }
    return vec4<f32>(tuft_shade(in, tex), 1.0);
}

// A2C card colour: .a is the sharpened coverage the pipeline dithers across the
// MSAA samples. Coverage is computed BEFORE the discard (fwidth needs uniform
// control flow) and the discard only skips shading of fully uncovered fragments.
@fragment
fn fs_grass_mid_tuft_a2c(in: VsOut) -> @location(0) vec4<f32> {
    let tex = tuft_sample(in);
    let cov = tuft_coverage(tex.a);
    if (cov <= 0.0) { discard; }
    return vec4<f32>(tuft_shade(in, tex), cov);
}

@fragment
fn fs_grass_mid_tuft_prepass(in: VsOut) -> @location(0) vec2<f32> {
    if (tuft_sample(in).a < tuft_alpha_cutoff()) { discard; }
    let normal_view = (frame.view * vec4<f32>(normalize(in.normal), 0.0)).xyz;
    return oct_encode(normalize(normal_view));
}

// A2C prepass twin: the same coverage as fs_grass_mid_tuft_a2c in .a, so the
// prepass writes depth to exactly the samples the colour pass will shade. The
// Rg16Float normal attachment drops .b/.a on write; .a still drives coverage.
@fragment
fn fs_grass_mid_tuft_prepass_a2c(in: VsOut) -> @location(0) vec4<f32> {
    let cov = tuft_coverage(tuft_sample(in).a);
    if (cov <= 0.0) { discard; }
    let normal_view = (frame.view * vec4<f32>(normalize(in.normal), 0.0)).xyz;
    let oct = oct_encode(normalize(normal_view));
    return vec4<f32>(oct.x, oct.y, 0.0, cov);
}

// RFG-117: native near-ring tuft cards (vs_native_tuft). The silhouette is the atlas alpha, so
// these discard / emit coverage exactly like the mid tufts, prepass twins included -- a prepass
// that wrote the whole card would stamp its transparent margin into depth over the ground.
// Two-sided: the back face shades with the flipped normal, bent half way to upright so a card
// seen edge-on to the sun does not go black (the old blades' dark side).
fn native_tuft_alpha(in: VsOut) -> f32 {
    return textureSampleBias(blade_tex, blade_samp, in.blade_uv.xy, blade_layer(in.blade_uv.z), frame.renscale.x).a;
}
fn native_tuft_facing(in: VsOut, front: bool) -> VsOut {
    var o = in;
    o.normal = normalize(mix(select(-in.normal, in.normal, front), vec3<f32>(0.0, 1.0, 0.0), 0.5));
    return o;
}

// RFG-159: a Reforger PlantMat tuft lit as a tuft, not as a sheet of paper.
//
// The RFG-117 shading lit every card with one normal -- the card's, bent half way to upright,
// then another quarter -- and no occlusion: every texel of a tuft took the same light, so the
// meadow read as flat painted cards (the owner's "grass looks flat next to Reforger"). What gives
// Reforger's tufts their volume is in the PlantMat: its NTOMap carries a per-texel normal for the
// atlas (R = along the card, G = down the image, DirectX convention; measured on cp_grass_01: the
// covered texels' normals average 34 degrees off the card, the tuft tops lean image-up), scaled by
// `NormalPower`; `Occlusion` darkens the base (wheat 21, grass_03 8, grass_01 0). The loader puts
// the NTO normal in the G/B channels of each colour layer's SatMapBlendMask twin (R stays the
// mask), and the set's Occlusion and NormalPower in tuft_sets[2s+1].w (16 x Occlusion +
// NormalPower; NormalPower 0 = the set has no NTOMap). On top: the tufts receive the cascade
// shadows (buildings and trees shade the meadow; RFG-117 cards took only the terrain's own
// shadow) and transmit sun through the blades when backlit.
fn native_srgb_encode(m: f32) -> f32 {
    return select(1.055 * pow(m, 1.0 / 2.4) - 0.055, m * 12.92, m <= 0.0031308);
}

fn native_tuft_shade(in: VsOut, front: bool) -> vec4<f32> {
    let world = in.world_rel + frame.cam_pos.xyz;
    let dist = max(length(in.world_rel), 0.0001);
    let view_dir = -in.world_rel / dist;
    let up = vec3<f32>(0.0, 1.0, 0.0);
    let luma = vec3<f32>(0.2126, 0.7152, 0.0722);
    let shading_detail = blade_shading_detail(in.blade_uv.xy);
    let layer = blade_layer(in.blade_uv.z);
    let bset = min(u32(max(layer, 0)) / 16u, 7u);
    let set_word = select(0.0, grass.tuft_sets[bset * 2u + 1u].w, blade_sets_on());
    let occlusion = floor(max(set_word, 0.0) / 16.0);
    let normal_power = max(set_word - occlusion * 16.0, 0.0);
    // Derivatives first: uniform control flow (the shadow lookup below sits in a branch).
    let dwx = dpdx(in.world_rel);
    let dwy = dpdy(in.world_rel);

    // Albedo: the atlas, leaning towards the ground colour by SatMapLerp x SatMapBlendMask (as
    // grass_shade does for a native blade), the per-plant and field variation, the gust highlight.
    let blade = textureSampleBias(blade_tex, blade_samp, in.blade_uv.xy, layer, frame.renscale.x);
    let aux = textureSampleBias(blade_tex, blade_samp, in.blade_uv.xy, layer + 8, frame.renscale.x);
    let field_tint = clump_noise(world.xz, 0.003, 0x5e3a91c7u);
    let variation = mix(1.0, mix(0.78, 1.20, mix(in.seed, field_tint, 0.55)), grass.debug_flags.z);
    let gust_highlight = 1.0 + in.wind_gust * clamp(grass.wind_strength, 0.0, 1.5) * (0.035 + 0.075 * in.height_t);
    let mean_layer = u32(max(layer, 0));
    let layer_mean = select(vec4<f32>(0.0), grass.blade_layer_means[min(mean_layer, 7u)], mean_layer < 8u);
    let blade_colour = native_blade_colour(blade.rgb, layer_mean, shading_detail);
    var albedo = blade_colour;
    if (grass.native2.x > 0.0 && grass_has_satellite()) {
        let ground = grass_ground_colour(world.xz);
        let recoloured = ground * (dot(blade_colour, luma) / max(dot(ground, luma), 0.02));
        var lerp = grass.native2.x;
        if (blade_sets_on()) {
            lerp = grass.tuft_sets[bset * 2u + 1u].z;
        }
        let mask = select(1.0, native_srgb_encode(aux.r), grass.native_tuft2.w > 0.5);
        albedo = mix(blade_colour, recoloured, clamp(lerp, 0.0, 1.0) * mask);
    }
    albedo *= variation * gust_highlight;

    // The card's frame: u runs along the card's horizontal axis, the image's v runs down it.
    let card_n = normalize(in.normal);
    let tangent = normalize(vec3<f32>(card_n.z, 0.0, -card_n.x));
    let card_up = cross(card_n, tangent);
    let face = select(-card_n, card_n, front);
    let nto = vec2<f32>(native_srgb_encode(aux.g), native_srgb_encode(aux.b)) * 2.0 - 1.0;
    let k = normal_power * clamp(grass.native_look2.z, 0.0, 4.0) * select(0.0, 1.0, abs(grass.native_look.w) > 0.5);
    let z0 = sqrt(max(1.0 - dot(nto, nto), 0.04));
    let ts = normalize(vec3<f32>(nto.x * k, nto.y * k * grass.native_look.w, z0));
    let bumped = normalize(tangent * ts.x + card_up * ts.y + face * ts.z);
    let bent = normalize(mix(bumped, up, clamp(grass.native_look2.y, 0.0, 1.0)));
    // Sub-pixel tufts: their texels average, so does their light -- towards upright.
    let n = normalize(mix(up, bent, shading_detail));

    let light_dir = grass_light_dir();
    let ndl_raw = dot(n, light_dir);
    let ndl = max(ndl_raw, 0.0);
    let wrap = max((ndl_raw + 0.35) / 1.35, 0.0);
    let terrain_shadow = max(terrain_sun_shadow(world.xz, world.y), canopy_sun_shadow(world));
    let cloud_lit = grass_sun_open(in.world_rel, world.xz);
    var cascade = 0.0;
    if (grass.native_look2.x > 0.5) {
        let reach = max(grass.native_look2.w, 10.0);
        cascade = shadow_strength(in.world_rel, face, 1.0, dwx, dwy) *
            (1.0 - smoothstep(reach * 0.6, reach, dist));
    }
    let sun_vis = (1.0 - max(max(terrain_shadow, cascade), sss_bend_occ(in.clip.xy))) * cloud_lit;
    // Occlusion towards the base: neighbours stand between it and the sky (all of it) and the
    // sun (half of it).
    let occ = clamp(occlusion / 20.0, 0.0, 1.0) * clamp(grass.native_look.y, 0.0, 1.0);
    let root_ao = mix(1.0 - occ, 1.0, smoothstep(0.0, 0.75, in.height_t));
    let direct = frame.sun_diffuse.rgb * mix(ndl, wrap, 0.25) * sun_vis * mix(1.0, root_ao, 0.5);
    let ambient_sky = grass_sky_fill(normalize(mix(n, up, 0.35)), view_dir, light_dir) * sky_vis_ao(world.xz) *
        canopy_sky_ao(world) * root_ao;
    let ambient = grass_gi_ambient(ambient_sky, world, normalize(mix(n, up, 0.35)), canopy_sky_ao(world) * root_ao);
    // Sun through the blade: light arriving on the side the viewer does not see, strongest
    // looking towards the sun. Tinted by the blade itself (leaf transmission is its own green).
    let behind = max(-dot(face, light_dir), 0.0);
    let forward = pow(max(dot(view_dir, -light_dir), 0.0), 3.0);
    let transmission = frame.sun_diffuse.rgb * (behind * (0.35 + 0.65 * forward)) *
        clamp(grass.native_look.z, 0.0, 2.0) * sun_vis * root_ao;
    let tint = min(albedo * 1.8 / max(dot(albedo, luma), 0.02) * 0.5, vec3<f32>(1.5));
    let lit = albedo * (ambient + direct) + albedo * tint * (transmission + ambient * (GRASS_SKY_TRANSMIT * (1.0 - 0.5 * ndl)));
#ifdef GRASS_DEBUG_ALBEDO
    return vec4<f32>(albedo, 1.0);
#endif
#ifdef GRASS_DEBUG_DIRECT
    return vec4<f32>(direct * 0.25, 1.0);
#endif
#ifdef GRASS_DEBUG_AMBIENT
    return vec4<f32>(ambient, 1.0);
#endif
    let fogged = apply_fog(lit, in.world_rel);
    return vec4<f32>(select(lit, fogged, grass.render_flags.y >= 0.5), 1.0);
}

fn native_tuft_colour(in: VsOut, front: bool) -> vec4<f32> {
    if (grass.native_look.x > 0.5) {
        return native_tuft_shade(in, front);
    }
    return grass_shade(native_tuft_facing(in, front));
}
@fragment
fn fs_grass_native_tuft(in: VsOut, @builtin(front_facing) front: bool) -> @location(0) vec4<f32> {
    if (native_tuft_alpha(in) < tuft_alpha_cutoff()) { discard; }
    return native_tuft_colour(in, front);
}
@fragment
fn fs_grass_native_tuft_a2c(in: VsOut, @builtin(front_facing) front: bool) -> @location(0) vec4<f32> {
    let cov = a2c_coverage(native_tuft_alpha(in), tuft_alpha_cutoff());
    if (cov <= 0.0) { discard; }
    return vec4<f32>(native_tuft_colour(in, front).rgb, cov);
}
@fragment
fn fs_grass_native_tuft_prepass(in: VsOut, @builtin(front_facing) front: bool) -> @location(0) vec2<f32> {
    if (native_tuft_alpha(in) < tuft_alpha_cutoff()) { discard; }
    let n = native_tuft_facing(in, front).normal;
    return oct_encode(normalize((frame.view * vec4<f32>(n, 0.0)).xyz));
}
@fragment
fn fs_grass_native_tuft_prepass_a2c(in: VsOut, @builtin(front_facing) front: bool) -> @location(0) vec4<f32> {
    let cov = a2c_coverage(native_tuft_alpha(in), tuft_alpha_cutoff());
    if (cov <= 0.0) { discard; }
    let n = native_tuft_facing(in, front).normal;
    let oct = oct_encode(normalize((frame.view * vec4<f32>(n, 0.0)).xyz));
    return vec4<f32>(oct.x, oct.y, 0.0, cov);
}

@fragment
fn fs_grass_prepass(in: VsOut) -> @location(0) vec2<f32> {
    let normal_view = (frame.view * vec4<f32>(normalize(in.normal), 0.0)).xyz;
    return oct_encode(normalize(normal_view));
}

// Fragment-census twins (see frag_counts). Same output as the entry they shadow,
// plus one atomic per fragment. `in.clip` is the window position in this stage.
@fragment
fn fs_grass_count_near(in: VsOut) -> @location(0) vec4<f32> {
    count_fragment(2u, in.clip);
    return grass_shade(in);
}

@fragment
fn fs_grass_count_mid(in: VsOut) -> @location(0) vec4<f32> {
    count_fragment(3u, in.clip);
    return grass_shade(in);
}

@fragment
fn fs_grass_prepass_count_near(in: VsOut) -> @location(0) vec2<f32> {
    count_fragment(0u, in.clip);
    let normal_view = (frame.view * vec4<f32>(normalize(in.normal), 0.0)).xyz;
    return oct_encode(normalize(normal_view));
}

@fragment
fn fs_grass_prepass_count_mid(in: VsOut) -> @location(0) vec2<f32> {
    count_fragment(1u, in.clip);
    let normal_view = (frame.view * vec4<f32>(normalize(in.normal), 0.0)).xyz;
    return oct_encode(normalize(normal_view));
}

#ifdef MID_CRASTER
// PERF-GRASS-MID-CRASTER (test, WGR_GRASS_MID_CRASTER=1): the mid ring's depth+normal prepass
// rasterised in compute instead of by the fixed-function pipeline, which the mid ring saturates
// with 19 M sub-pixel triangles. One thread per blade evaluates the blade's eight vertices with
// the vertex shader's own function and rasterises its six triangles at pixel centres (8 subpixel
// bits, top-left rule) into a 64-bit key per pixel: reverse-Z depth bits above, the triangle's id
// below (clump << 6 | blade << 3 | segment << 1 | half), atomicMax keeps the nearest. Two fullscreen
// passes then rebuild each covered pixel's triangle from its id (craster_pixel: three vertices,
// perspective-correct attributes, analytic screen derivatives) -- one writes the prepass depth and
// normal, the other shades with grass_shade in place of the hardware mid colour draw. The mid ring's
// 26 M vertices are evaluated once a frame instead of twice; shading runs once per covered pixel.
struct CrasterParams {
    size: vec2<u32>,
    pad: vec2<u32>,
};
@group(3) @binding(0) var<storage, read_write> craster_keys: array<atomic<u64>>;
@group(3) @binding(1) var<uniform> craster: CrasterParams;

const CRASTER_MAX_SPAN: i32 = 96;

fn craster_sub(c: vec4<f32>) -> vec2<i32> {
    let size = vec2<f32>(craster.size);
    let ndc = clamp(c.xy / c.w, vec2<f32>(-8.0), vec2<f32>(8.0));
    let px = (ndc.x * 0.5 + 0.5) * size.x;
    let py = (0.5 - ndc.y * 0.5) * size.y;
    return vec2<i32>(i32(round(px * 256.0)), i32(round(py * 256.0)));
}

fn craster_top_left(u: vec2<i32>, v: vec2<i32>) -> bool {
    let d = v - u;
    return (d.y == 0 && d.x > 0) || d.y < 0;
}

fn craster_edge(u: vec2<i32>, v: vec2<i32>, p: vec2<i32>) -> i32 {
    return (v.x - u.x) * (p.y - u.y) - (v.y - u.y) * (p.x - u.x);
}

fn craster_tri(a: vec4<f32>, b_in: vec4<f32>, c_in: vec4<f32>, id: u32) {
    if (a.w <= 1e-4 || b_in.w <= 1e-4 || c_in.w <= 1e-4) {
        return;
    }
    var b = b_in;
    var c = c_in;
    let sa = craster_sub(a);
    var sb = craster_sub(b);
    var sc = craster_sub(c);
    var area = craster_edge(sa, sb, sc);
    if (area == 0) {
        return;
    }
    if (area < 0) {
        let tb = b;
        b = c;
        c = tb;
        let ts = sb;
        sb = sc;
        sc = ts;
        area = -area;
    }
    let za = a.z / a.w;
    let zb = b.z / b.w;
    let zc = c.z / c.w;
    if (min(za, min(zb, zc)) < 0.0 || max(za, max(zb, zc)) > 1.0) {
        return;
    }
    let lo = min(sa, min(sb, sc));
    let hi = max(sa, max(sb, sc));
    let w = i32(craster.size.x);
    let h = i32(craster.size.y);
    // Pixel x has its centre at x * 256 + 128 subpixels.
    let x0 = max((lo.x - 128 + 255) >> 8u, 0);
    let y0 = max((lo.y - 128 + 255) >> 8u, 0);
    let x1 = min((hi.x - 128) >> 8u, w - 1);
    let y1 = min((hi.y - 128) >> 8u, h - 1);
    if (x1 < x0 || y1 < y0) {
        return;
    }
    if (x1 - x0 > CRASTER_MAX_SPAN || y1 - y0 > CRASTER_MAX_SPAN) {
        return;
    }
    let tl0 = craster_top_left(sb, sc);
    let tl1 = craster_top_left(sc, sa);
    let tl2 = craster_top_left(sa, sb);
    var min0 = 1;
    if (tl0) { min0 = 0; }
    var min1 = 1;
    if (tl1) { min1 = 0; }
    var min2 = 1;
    if (tl2) { min2 = 0; }
    let inv_area = 1.0 / f32(area);
    for (var y = y0; y <= y1; y = y + 1) {
        for (var x = x0; x <= x1; x = x + 1) {
            let p = vec2<i32>(x * 256 + 128, y * 256 + 128);
            let e0 = craster_edge(sb, sc, p);
            let e1 = craster_edge(sc, sa, p);
            let e2 = craster_edge(sa, sb, p);
            if (e0 < min0 || e1 < min1 || e2 < min2) {
                continue;
            }
            let l0 = f32(e0) * inv_area;
            let l1 = f32(e1) * inv_area;
            let l2 = f32(e2) * inv_area;
            let z = l0 * za + l1 * zb + l2 * zc;
            if (z <= 0.0) {
                continue;
            }
            let key = (u64(bitcast<u32>(z)) << 32u) | u64(id);
            atomicMax(&craster_keys[u32(y) * craster.size.x + u32(x)], key);
        }
    }
}

@compute @workgroup_size(64, 1, 1)
fn cs_mid_craster(@builtin(global_invocation_id) gid: vec3<u32>, @builtin(num_workgroups) nwg: vec3<u32>) {
    let id = gid.y * (nwg.x * 64u) + gid.x;
    let count = min(atomicLoad(&placement_count[0]), MAX_MID_INSTANCES);
    let clump = id / MID_CLUMP_BLADES;
    if (clump >= count) {
        return;
    }
    let blade = id % MID_CLUMP_BLADES;
    let base = blade * VERTS_PER_MID_BLADE_UNIQUE;
    let tri_id = (clump << 6u) | (blade << 3u);
    // The blade once, each row once for both edges (grass_mid_vertex would redo both per vertex).
    let b = mid_blade(clump, blade);
    let r0 = mid_row(b, 0u);
    var pl = mid_vertex_clip(mid_vertex_rel(b, r0, true));
    var pr = mid_vertex_clip(mid_vertex_rel(b, r0, false));
    for (var row = 1u; row <= MID_BLADE_SEGMENTS; row = row + 1u) {
        let r = mid_row(b, row);
        let ul = mid_vertex_clip(mid_vertex_rel(b, r, true));
        let ur = mid_vertex_clip(mid_vertex_rel(b, r, false));
        if (craster.pad.y != 0u) {
            // Diagnostic (WGR_GRASS_MID_CRASTER_NORASTER=1): the vertices only, one atomic per row
            // so they are not optimised away -- what the vertex evaluation alone costs.
            let k = u64(bitcast<u32>(ul.x + ur.y + pl.z + pr.w));
            atomicMax(&craster_keys[id % (craster.size.x * craster.size.y)], k);
        } else {
            // build_blade_indices: (row L, row R, row+1 R) and (row L, row+1 R, row+1 L).
            let seg = (row - 1u) << 1u;
            craster_tri(pl, pr, ur, tri_id | seg);
            craster_tri(pl, ur, ul, tri_id | seg | 1u);
        }
        pl = ul;
        pr = ur;
    }
}

// The fullscreen passes read the keys as plain words (x = id, y = depth bits; 0 = no mid blade).
@group(3) @binding(2) var<storage, read> craster_keys_r: array<vec2<u32>>;

fn craster_key(pos: vec2<f32>) -> vec2<u32> {
    let p = vec2<u32>(pos);
    return craster_keys_r[p.y * craster.size.x + p.x];
}

// Depth as the prepass holds it: a hair farther than the compute found (CrasterParams.pad.x, the
// relative bias), so the colour pass's GreaterEqual test always passes on its own pixels.
fn craster_depth(key: vec2<u32>) -> f32 {
    return bitcast<f32>(key.y) * bitcast<f32>(craster.pad.x);
}

fn craster_screen(c: vec4<f32>) -> vec2<f32> {
    let size = vec2<f32>(craster.size);
    let ndc = c.xy / c.w;
    return vec2<f32>((ndc.x * 0.5 + 0.5) * size.x, (0.5 - ndc.y * 0.5) * size.y);
}

fn craster_cross(u: vec2<f32>, v: vec2<f32>, p: vec2<f32>) -> f32 {
    return (v.x - u.x) * (p.y - u.y) - (v.y - u.y) * (p.x - u.x);
}

// Perspective-correct weights of the three vertices at screen point p (extrapolated off the
// triangle for the derivative taps, as a hardware quad does).
fn craster_weights(s0: vec2<f32>, s1: vec2<f32>, s2: vec2<f32>, q: vec3<f32>, p: vec2<f32>) -> vec3<f32> {
    let area = craster_cross(s0, s1, s2);
    let l = vec3<f32>(craster_cross(s1, s2, p), craster_cross(s2, s0, p), craster_cross(s0, s1, p)) / area;
    let w = l * q;
    return w / (w.x + w.y + w.z);
}

// Rebuild the mid blade triangle a key names and interpolate its vertex outputs at pixel `pos`;
// sets the analytic derivative lanes grass_shade reads (cr_duv_*, cr_dw_*).
fn craster_pixel(pos: vec2<f32>, key: vec2<u32>) -> VsOut {
    let id = key.x;
    let clump = id >> 6u;
    let blade = (id >> 3u) & 7u;
    let seg = (id >> 1u) & 3u;
    // build_blade_indices: half 0 = (row L, row R, row+1 R), half 1 = (row L, row+1 R, row+1 L).
    // One blade and its two rows, not three whole vertex evaluations.
    let b = mid_blade(clump, blade);
    let lo = mid_row(b, seg);
    let hi = mid_row(b, seg + 1u);
    let half1 = (id & 1u) == 1u;
    let v0 = mid_vertex_out(b, lo, true);
    var r1 = lo;
    if (half1) { r1 = hi; }
    let v1 = mid_vertex_out(b, r1, false);
    let v2 = mid_vertex_out(b, hi, half1);
    let s0 = craster_screen(v0.clip);
    let s1 = craster_screen(v1.clip);
    let s2 = craster_screen(v2.clip);
    let q = vec3<f32>(1.0 / v0.clip.w, 1.0 / v1.clip.w, 1.0 / v2.clip.w);
    let w = craster_weights(s0, s1, s2, q, pos);
    let wx = craster_weights(s0, s1, s2, q, pos + vec2<f32>(1.0, 0.0)) - w;
    let wy = craster_weights(s0, s1, s2, q, pos + vec2<f32>(0.0, 1.0)) - w;
    var out: VsOut;
    out.clip = vec4<f32>(pos, craster_depth(key), 1.0);
    out.world_rel = v0.world_rel * w.x + v1.world_rel * w.y + v2.world_rel * w.z;
    out.normal = v0.normal * w.x + v1.normal * w.y + v2.normal * w.z;
    out.height_t = v0.height_t * w.x + v1.height_t * w.y + v2.height_t * w.z;
    out.seed = v0.seed * w.x + v1.seed * w.y + v2.seed * w.z;
    out.wind_gust = v0.wind_gust * w.x + v1.wind_gust * w.y + v2.wind_gust * w.z;
    out.blade_uv = v0.blade_uv * w.x + v1.blade_uv * w.y + v2.blade_uv * w.z;
    // Flat attributes take the first vertex, as @interpolate(flat) does.
    out.blade_taper = v0.blade_taper;
    out.look = v0.look;
    cr_duv_dx = v0.blade_uv.xy * wx.x + v1.blade_uv.xy * wx.y + v2.blade_uv.xy * wx.z;
    cr_duv_dy = v0.blade_uv.xy * wy.x + v1.blade_uv.xy * wy.y + v2.blade_uv.xy * wy.z;
    cr_dw_dx = v0.world_rel * wx.x + v1.world_rel * wx.y + v2.world_rel * wx.z;
    cr_dw_dy = v0.world_rel * wy.x + v1.world_rel * wy.y + v2.world_rel * wy.z;
    return out;
}

@vertex
fn vs_craster_full(@builtin(vertex_index) i: u32) -> @builtin(position) vec4<f32> {
    let x = f32((i << 1u) & 2u);
    let y = f32(i & 2u);
    return vec4<f32>(x * 2.0 - 1.0, 1.0 - y * 2.0, 0.0, 1.0);
}

struct CrasterPrepassOut {
    @builtin(frag_depth) depth: f32,
    @location(0) normal: vec2<f32>,
};

// In place of the mid ring's prepass draw (fs_grass_prepass).
@fragment
fn fs_mid_craster_prepass(@builtin(position) pos: vec4<f32>) -> CrasterPrepassOut {
    let key = craster_key(pos.xy);
    if (key.y == 0u) {
        discard;
    }
    let v = craster_pixel(pos.xy, key);
    let normal_view = (frame.view * vec4<f32>(normalize(v.normal), 0.0)).xyz;
    var out: CrasterPrepassOut;
    out.depth = craster_depth(key);
    out.normal = oct_encode(normalize(normal_view));
    return out;
}

struct CrasterColourOut {
    @builtin(frag_depth) depth: f32,
    @location(0) colour: vec4<f32>,
};

// In place of the mid ring's colour draw (fs_grass).
@fragment
fn fs_mid_craster_colour(@builtin(position) pos: vec4<f32>) -> CrasterColourOut {
    let key = craster_key(pos.xy);
    if (key.y == 0u) {
        discard;
    }
    let v = craster_pixel(pos.xy, key);
    var out: CrasterColourOut;
    out.depth = craster_depth(key);
    out.colour = grass_shade(v);
    return out;
}
#endif
