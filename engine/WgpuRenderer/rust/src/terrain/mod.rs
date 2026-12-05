use bytemuck::Zeroable;
use wgpu::util::DeviceExt;

use crate::ffi::{WgrTerrainMaterial, WgrTerrainNode, WgrTerrainParams};
use crate::gfx3d::{NORMAL_FORMAT, depth_format};

mod rain_flow;
mod shore_wet;
mod skyvis;
pub(crate) mod smooth;
#[cfg(test)]
mod puddle_tests;

pub use shore_wet::{set_ground_gloss, TwWetParams};
/// The params as the GPU reads them: offset 80 (`_pad3`, the CPU's wet-soil debug enum, which the
/// WGSL never reads) carries the TERRAIN-SMOOTH runtime weight instead (terrain.wgsl `smooth_w`).
/// `self.params` keeps the caller's value, so wet_soil_debug_mode is unaffected.
pub(crate) fn gpu_params(params: WgrTerrainParams) -> WgrTerrainParams {
    let mut p = params;
    p._pad3 = smooth::world_weight(p.land_grid, p.terrain_grid);
    p
}
fn wet_soil_debug_mode(mode: f32) -> f32 {
    if mode.is_finite() && (0.0..=4.0).contains(&mode) && mode.fract() == 0.0 { mode }
    else { 0.0 }
}
#[test]
fn wet_soil_debug_padding_refuses_non_enum_values_and_resets_normal() {
    assert_eq!(std::mem::size_of::<WgrTerrainParams>(),104);
    assert_eq!(std::mem::offset_of!(WgrTerrainParams,_pad3),80);
    assert_eq!(std::mem::size_of::<TerrainShadowMap>(),64);
    assert_eq!(std::mem::offset_of!(TerrainShadowMap,_pad2),44);
    for mode in [0.0,1.0,2.0,3.0,4.0] { assert_eq!(wet_soil_debug_mode(mode),mode); }
    for mode in [-1.0,0.5,5.0,f32::NAN,f32::INFINITY] { assert_eq!(wet_soil_debug_mode(mode),0.0); }
}

/// PERF-CANOPY-BAND lever (WGR_CANOPY_BAND=0 = every canopy update re-uploads the whole map).
fn canopy_band_enabled() -> bool {
    static V: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    *V.get_or_init(|| std::env::var("WGR_CANOPY_BAND").map(|v| v.trim() != "0").unwrap_or(true))
}

/// WGR_CANOPY_AO_SOFT=0: the canopy sky-light term reads the raw cell coverage and stops at the
/// crowns' last cell, as before 2026-10-25 (A/B for canopy_cover_blurred).
fn canopy_ao_soft() -> bool {
    static V: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    *V.get_or_init(|| std::env::var("WGR_CANOPY_AO_SOFT").map(|v| v.trim() != "0").unwrap_or(true))
}

fn terrain_resource_reuse() -> bool {
    static ENABLED: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    // Installed edit A/B did not reduce stalls; retain only as an explicit experiment.
    *ENABLED.get_or_init(|| std::env::var("WGR_TERRAIN_RESOURCE_REUSE").is_ok_and(|v| v == "1"))
}

fn same_texture_size(old: (u32, u32), new: (u32, u32)) -> bool {
    old == new && new.0 != 0 && new.1 != 0
}

#[test]
fn terrain_resource_reuse_requires_matching_nonempty_dimensions() {
    assert!(same_texture_size((2048, 1024), (2048, 1024)));
    assert!(!same_texture_size((1024, 2048), (2048, 1024)));
    assert!(!same_texture_size((2048, 2048), (2048, 1024)));
    assert!(!same_texture_size((0, 1024), (0, 1024)));
    assert!(!same_texture_size((1024, 0), (1024, 0)));
}

// Which terrain pipeline a draw uses (docs/depth-prepass-plan.md). Color = the shading
// pass (depth write ON). ColorNoWrite = the prepassed segment's colour pass (depth
// already complete -> GreaterEqual/write-off). Prepass = the depth+normal G-buffer pass.
#[derive(Clone, Copy)]
pub enum TerrainPass {
    Color,
    ColorNoWrite,
    Prepass,
    Planar,
}

// Grid mesh resolution: GRID_N quads per axis, (GRID_N+1)^2 vertices, u16 indices.
const GRID_N: u32 = 32;

/// Sinkhole W1: the terrain hole buffer -- a vec4 header (x = record count) + 64 vec4 records, matching
/// `TerrainHoles` in terrain.wgsl and grass.wgsl and the 64-edge cap of the GL33 path.
pub const TERRAIN_HOLES_MAX_EDGES: usize = 64;
/// (WASSER-ZONEN) After the 64 records: the dry water zones (two vec4 lanes each, as
/// `WgrWaterParams::water_zones`), read by conform.wgsl `cave_zone_dark` -- a closed room under the sea
/// sees no sky. terrain.wgsl and grass.wgsl declare only the header and the edges and never read them.
pub const CAVE_ZONE_LANES: usize = crate::ffi::WGR_WATER_MAX_ZONES * 2;
pub const TERRAIN_HOLES_ZONES_AT: usize = 4 + TERRAIN_HOLES_MAX_EDGES * 4;
pub const TERRAIN_HOLES_FLOATS: usize = TERRAIN_HOLES_ZONES_AT + CAVE_ZONE_LANES * 4;
pub const TERRAIN_HOLES_BYTES: u64 = (TERRAIN_HOLES_FLOATS * 4) as u64;

/// BLACK-UG C: the header's spare lane y carries `1 - WGR_CAVE_GTAO` (the screen-space AO weight below the
/// drawn ground, 0..1, default 1 = full GTAO as before the knob), read by conform.wgsl `cave_gtao_weight`.
/// Stored inverted so a zero-filled buffer means the default; terrain.wgsl and grass.wgsl read only lane x.
pub(crate) fn cave_gtao_lane() -> f32 {
    let w = crate::tunables::tune_nonneg("WGR_CAVE_GTAO", 1.0);
    1.0 - if w.is_finite() { w.clamp(0.0, 1.0) } else { 1.0 }
}

// Capacity of the ground binding_array (and the device binding-array limit we
// request). Must match WGR_TERRAIN_MAX_GROUND_LAYERS in wgpu_renderer.hpp.
pub const TERRAIN_MAX_GROUND_LAYERS: u32 = 4096;

// Recompute the terrain sun-shadow mask only once the sun has moved past this
// angular threshold (cos of ~0.25Â°), so the amortized sweep skips most frames.
const SUN_MOVE_COS: f32 = 0.99999;

// Mask resolution multiplier over the heightmap grid: the occluder heightfield is
// coarse (~50 m texels) but the shadow boundary it casts is sharp, so a finer mask
// keeps that boundary crisp instead of smearing it over a heightmap texel. 2x is
// the sweet spot (higher shows no further improvement â€” the heightfield is the real
// limit). Capped so even large heightmaps stay within a sane VRAM budget.
const SHADOW_MASK_SCALE: u32 = 2;
const SHADOW_MASK_DIM_CAP: u32 = 4096;

// Uniform for the terrain sun-shadow compute sweep (terrain_shadow.wgsl). sun_dir
// is surface-to-light (the negated frame.sun_dir_world travel direction), so the
// sun above the horizon means sun_dir.y > 0. inv_scale maps a mask texel back to
// (fractional) heightfield-texel space. Layout matches the WGSL struct.
#[repr(C)]
#[derive(Clone, Copy, bytemuck::Pod, bytemuck::Zeroable)]
struct ShadowSweep {
    world_origin: glam::Vec2,
    terrain_grid: f32,
    penumbra: f32,
    inv_scale: glam::Vec2,
    hm_width: u32,
    hm_height: u32,
    mask_width: u32,
    mask_height: u32,
    max_steps: u32,
    strength: f32,
    sun_dir: glam::Vec4,
}

// World-xz -> shadow-mask-UV mapping, uploaded into the shared frame group(0) so
// the lit-mesh shader can sample terrain shadow by an object's world position (the
// terrain shader still maps from its own params). Matches TerrainShadowMap in
// frame.wgsl. `enabled` gates the sample off until a real heightmap is loaded.
#[repr(C)]
#[derive(Clone, Copy, bytemuck::Pod, bytemuck::Zeroable)]
pub struct TerrainShadowMap {
    pub origin: glam::Vec2,
    pub inv_span: glam::Vec2,
    pub half_texel: glam::Vec2,
    pub enabled: f32,
    // Sky-visibility (ambient-occlusion) controls, riding this shared group(0) uniform so all three
    // consumers (terrain/objects/water) read them without a new binding. strength scales the effect
    // (0 = off), floor keeps a minimum ambient in fully-occluded columns. See terrain_sky_visibility
    // in frame.wgsl and docs/sky-visibility-ambient-plan.md.
    pub sky_vis_strength: f32,
    pub sky_vis_floor: f32,
    // Debug: 1 = terrain fragments output the raw sky-view factor as greyscale (mask inspection).
    pub sky_vis_debug: f32,
    // Exaggeration exponent on the occlusion: occ = 1 - pow(V, contrast). 1 = physical/linear; >1
    // deepens the AO for the near-1 V that smooth heightfields produce (so it is actually visible).
    pub sky_vis_contrast: f32,
    // Existing offset44 padding now carries opted-in wet-soil diagnostic mode.
    // Main frame uploads this mapping even when terrain shadows are disabled.
    pub _pad2: f32,
    // CLD-020 cloud sun-transmittance mapping, riding this same shared group(0) uniform for the
    // same reason the sky-visibility controls do: terrain, objects and grass all need it and none
    // of them wants another binding. xy = the map's snapped world-xz min corner, z = 1/span in
    // metres, w = strength. w = 0 means every surface reads fully lit, which is also what an
    // off-map lookup returns -- missing data must never invent shadow.
    pub cloud_shadow: glam::Vec4,
}

// Terrain height-sampling params for the mesh conform pass (vegetation): the world->
// heightmap-texel mapping matching Landscape::SurfaceY / the terrain shader's
// `sample_height`. Bound (with the heightmap view) as the mesh conform group so an
// object vertex shader can conform ClipLand vegetation to the ground per vertex.
#[repr(C)]
#[derive(Clone, Copy, bytemuck::Pod, bytemuck::Zeroable)]
pub struct TerrainConformParams {
    pub origin: glam::Vec2, // world xz of heightmap texel (0,0)
    pub terrain_grid: f32,  // world metres per heightmap texel
    pub enabled: f32,       // 1 when a heightmap is loaded, else 0
    pub hm_width: u32,
    pub hm_height: u32,
    // WLD-023(c) -- the CDLOD lattice the terrain RASTERISES, so a conformed decal can be
    // placed on the surface the terrain draws instead of the one it evaluates. See
    // conform.wgsl `surface_y_raster`. cdlod_base = ranges[0] (metres), cdlod_ratio = the
    // per-level range multiplier, cdlod_morph = the fraction of each band spent morphing,
    // cdlod_mode = 0 off (default, exact previous behaviour) / 1 on.
    pub cdlod_base: f32,
    pub cdlod_ratio: f32,
    pub cdlod_morph: f32,
    pub cdlod_mode: f32,
    // TERRAIN-SMOOTH (former padding, layout unchanged): the runtime weight and the land cell
    // size, so a conformed road/plant rides the same drawn ground as the terrain (conform.wgsl
    // ts_conform_offset). Zero = off, which is what every zeroed copy of this struct means.
    pub smooth_w: f32,
    pub land_grid: f32,
}

// (baseMult, lodRatio, morphRegion, rasterConformMode) -- see conform_params().
static CONFORM_CDLOD_ENV: std::sync::OnceLock<(f32, f32, f32, f32)> = std::sync::OnceLock::new();

// Mask dimensions target `scale`x the heightmap, capped independently of source
// resolution. Large heightfields must not turn clamp's lower bound above its cap.
fn shadow_mask_dims(w: u32, h: u32, scale: u32, max_dim: u32) -> (u32, u32) {
    let cap = SHADOW_MASK_DIM_CAP.min(max_dim);
    let mw = w.saturating_mul(scale.max(1)).min(cap);
    let mh = h.saturating_mul(scale.max(1)).min(cap);
    (mw, mh)
}

#[test]
fn shadow_mask_large_heightfields_keep_a_bounded_shadow_allocation() {
    assert_eq!(shadow_mask_dims(2048, 2048, 2, 8192), (4096, 4096));
    assert_eq!(shadow_mask_dims(8192, 8192, 2, 8192), (4096, 4096));
    assert_eq!(shadow_mask_dims(16384, 8192, 1, 16384), (4096, 4096));
    assert_eq!(shadow_mask_dims(8192, 8192, 2, 2048), (2048, 2048));
    assert_eq!(shadow_mask_dims(1024, 512, 0, 8192), (1024, 512));
    assert_eq!(shadow_mask_dims(8192, 8192, u32::MAX, 8192), (4096, 4096));
}

// Source heightfield retained for re-running the sky-visibility scan when its ImGui-tuned options
// change (radius/K/downsample), without waiting for a fresh heightmap upload.
struct SkyvisSrc {
    heights: Vec<f32>,
    raw_visibility: Vec<f32>,
    w: u32,
    h: u32,
    terrain_grid: f32,
}

fn snow_surface_params(deposit: f32, height: f32, range: f32, depth: f32) -> [f32; 4] {
    let deposit = if deposit.is_finite() { deposit.max(0.0) } else { 0.0 };
    if height.is_finite() && height >= 0.0 && range.is_finite() && range > 0.0
        && depth.is_finite() && depth > 0.0 {
        [deposit, height, range, depth.clamp(0.0, 1.0)]
    } else {
        [deposit, -1.0, 0.0, 0.0]
    }
}

fn ground_weather_params(wetness: f32, rain: f32, sea_level: f32, time: f32) -> [f32; 4] {
    if !sea_level.is_finite() || !time.is_finite() { return [0.0; 4]; }
    let bounded = |v: f32| if v.is_finite() { v.clamp(0.0, 1.0) } else { 0.0 };
    [bounded(wetness), bounded(rain), sea_level, time]
}

// Signed mud: negative = ruts/footprints (down to -limit), positive = soil heaped
// beside ruts (up to MUD_MAX_RIM, MudField::MaxRim). A disabled view (limit 0) is flat.
const MUD_MAX_RIM: f32 = 0.10;
fn valid_mud_view(data: &[f32]) -> bool {
    data.len() == 4 + 512 * 512 && data.iter().all(|v| v.is_finite())
        && data[2] == 0.125 && data[3] >= 0.0 && data[3] <= 0.35
        && data[4..].iter().all(|v| *v >= -data[3] && *v <= if data[3] > 0.0 { MUD_MAX_RIM } else { 0.0 })
}

// Far mud view: 0.5 m cells, ruts only (never positive). Shading, not geometry.
fn valid_mud_far_view(data: &[f32]) -> bool {
    data.len() == 4 + 512 * 512 && data.iter().all(|v| v.is_finite())
        && data[2] == 0.5 && data[3] >= 0.0 && data[3] <= 0.35
        && data[4..].iter().all(|v| *v >= -data[3] && *v <= 0.0)
}

// BOOM-001: crater views, after the four views and the rut-water vec4 (floats). Each upload is a
// height view and a material view back to back; terrain.wgsl crater_* reads them at these offsets.
pub const CRATER_BASE: usize = 4 * (4 + 512 * 512) + 4;
/// BOOM-004: snow bullet tracks after the crater views: [count, originX, originZ, 0] then 64
/// tracks of three vec4: (top x - originX, top y, top z - originZ, radius), (unit direction, length),
/// (snowfall since, 0, 0, 0). terrain.wgsl ray-traces each as a cylinder through the snow.
pub const SNOW_MARKS_BASE: usize = CRATER_BASE + 4 * (4 + 512 * 512);
pub const SNOW_MARKS_MAX: usize = 64;
pub const SNOW_MARK_STRIDE: usize = 12;
pub const SNOW_MARKS_FLOATS: usize = 4 + SNOW_MARKS_MAX * SNOW_MARK_STRIDE;
// FOOTPRINT-POM: boot prints and vehicle tracks for the parallax march (terrain.wgsl gd_*), after the
// snow bullet holes: [count, originX, originZ, binCell] + 40 x 40 bins of [n, i0..i6] + 1024 records of
// [ax, az, bx, bz, r_a, r_b, depth, phase]. Written whole by TerrainWgpu.cpp (GroundDents::Pack).
pub const GROUND_DENTS_BASE: usize = SNOW_MARKS_BASE + SNOW_MARKS_FLOATS;
pub const GROUND_DENT_BINS: usize = 40;
pub const GROUND_DENT_BIN_FLOATS: usize = 8;
pub const GROUND_DENTS_MAX: usize = 1024;
pub const GROUND_DENT_STRIDE: usize = 8;
pub const GROUND_DENTS_FLOATS: usize =
    4 + GROUND_DENT_BINS * GROUND_DENT_BINS * GROUND_DENT_BIN_FLOATS + GROUND_DENTS_MAX * GROUND_DENT_STRIDE;

pub fn valid_ground_dents(data: &[f32]) -> bool {
    if data.len() != GROUND_DENTS_FLOATS || data.iter().any(|v| !v.is_finite()) { return false; }
    let count = data[0];
    if !(count >= 0.0 && count.fract() == 0.0 && count as usize <= GROUND_DENTS_MAX) { return false; }
    if count > 0.0 && data[3] <= 0.0 { return false; }
    let bins = &data[4..4 + GROUND_DENT_BINS * GROUND_DENT_BINS * GROUND_DENT_BIN_FLOATS];
    // every bin: n <= 7 integer indices below count (the shader trusts them as offsets)
    bins.chunks_exact(GROUND_DENT_BIN_FLOATS).all(|b| {
        let n = b[0];
        n >= 0.0 && n <= 7.0 && n.fract() == 0.0
            && b[1..1 + n as usize].iter().all(|i| *i >= 0.0 && i.fract() == 0.0 && *i < count)
    })
}

pub fn valid_snow_marks(data: &[f32]) -> bool {
    if data.len() < 4 || data.len() > SNOW_MARKS_FLOATS || data.iter().any(|v| !v.is_finite()) { return false; }
    let count = data[0];
    count >= 0.0 && count.fract() == 0.0 && data.len() == 4 + count as usize * SNOW_MARK_STRIDE
}
const CRATER_MAX_DEPTH: f32 = 6.0; // CraterField::MaxDepth
const CRATER_MAX_RISE: f32 = 1.5;  // CraterField::MaxRise
fn valid_crater_views(data: &[f32], far: bool) -> bool {
    const S: usize = 4 + 512 * 512;
    let cell = if far { 1.0 } else { 0.25 };
    if data.len() != 2 * S || !data.iter().all(|v| v.is_finite()) { return false; }
    let (h, m) = data.split_at(S);
    h[2] == cell && m[2] == cell && h[0] == m[0] && h[1] == m[1]
        && (h[3] == 0.0 || h[3] == CRATER_MAX_DEPTH) && m[3] == h[3]
        && h[4..].iter().all(|v| *v >= -CRATER_MAX_DEPTH && *v <= CRATER_MAX_RISE)
        // CraterField::PackMaterial: soil + 256 * scorch + 65536 * GRASS-FIRE flames, 0..255 each
        && m[4..].iter().all(|v| *v >= 0.0 && *v <= 16_777_215.0 && v.fract() == 0.0)
}

/// CRATER-BOUND (MrDudeX, 2026-11-19): (centre x, centre z, radius) of a circle round every far-view
/// cell holding a crater or a scorch, or zeros when none does. One crater made every terrain pixel in
/// the 512 m window read both crater views from then on (r45e: terrain colour 1.09 -> 1.95 ms, prepass
/// 0.09 -> 0.24 ms after a single shell); outside this circle there is nothing to read.
fn crater_bound(data: &[f32]) -> [f32; 3] {
    const S: usize = 4 + 512 * 512;
    let (h, m) = data.split_at(S);
    if h[3] <= 0.0 { return [0.0; 3]; }
    let (mut x0, mut z0, mut x1, mut z1) = (usize::MAX, usize::MAX, 0usize, 0usize);
    for z in 0..512 {
        let row = 4 + z * 512;
        for x in 0..512 {
            if h[row + x] != 0.0 || m[row + x] != 0.0 {
                x0 = x0.min(x); x1 = x1.max(x); z0 = z0.min(z); z1 = z1.max(z);
            }
        }
    }
    if x0 == usize::MAX { return [0.0; 3]; }
    let cell = h[2];
    // cell centres are at origin + (i + 0.5) * cell; one cell more each side for the bilinear reach
    let cx = h[0] + (x0 + x1 + 1) as f32 * 0.5 * cell;
    let cz = h[1] + (z0 + z1 + 1) as f32 * 0.5 * cell;
    let half = ((x1 - x0 + 3) as f32).hypot((z1 - z0 + 3) as f32) * 0.5 * cell;
    [cx, cz, half + 2.0]
}

#[test]
fn crater_bound_circles_what_is_there() {
    const S: usize = 4 + 512 * 512;
    let mut data = vec![0.0f32; 2 * S];
    data[..4].copy_from_slice(&[100.0, 200.0, 1.0, CRATER_MAX_DEPTH]);
    data[S..S + 4].copy_from_slice(&[100.0, 200.0, 1.0, CRATER_MAX_DEPTH]);
    assert_eq!(crater_bound(&data), [0.0; 3]);
    data[4 + 300 * 512 + 250] = -0.5; // a bowl at cell (250, 300)
    data[S + 4 + 302 * 512 + 254] = 256.0 * 40.0; // scorch at (254, 302)
    let [cx, cz, r] = crater_bound(&data);
    assert!((cx - (100.0 + 252.5)).abs() < 1e-3 && (cz - (200.0 + 301.5)).abs() < 1e-3);
    // both cells, and a cell's reach round them, lie inside
    for (x, z) in [(250.5f32, 300.5f32), (254.5, 302.5)] {
        assert!(((100.0 + x - cx).powi(2) + (200.0 + z - cz).powi(2)).sqrt() + 1.5 < r);
    }
    assert!(r < 10.0);
}

#[test]
fn crater_upload_accepts_bowls_and_lips_and_rejects_the_rest() {
    let mut data = vec![0.0; 2 * (4 + 512 * 512)];
    let s = 4 + 512 * 512;
    data[2] = 0.25; data[s + 2] = 0.25; data[3] = 6.0; data[s + 3] = 6.0;
    data[4] = -0.42; data[5] = 0.16; data[s + 4] = 255.0 + 256.0 * 90.0;
    assert!(valid_crater_views(&data, false));
    assert!(!valid_crater_views(&data, true));               // wrong cell for the far view
    data[s + 5] = 65536.0 * 255.0 + 256.0 * 115.0; assert!(valid_crater_views(&data, false)); // a burning cell
    data[s + 5] = 16_777_216.0; assert!(!valid_crater_views(&data, false)); // past three bytes
    data[s + 5] = 0.0;
    data[5] = 1.6; assert!(!valid_crater_views(&data, false)); // above MaxRise
    data[5] = 0.0; data[s + 4] = 0.5; assert!(!valid_crater_views(&data, false)); // material not packed
    data[s + 4] = 0.0; data[s + 3] = 0.0; assert!(!valid_crater_views(&data, false)); // headers disagree
    assert!(!valid_crater_views(&data[..data.len() - 1], false));
}

#[test]
fn snow_marks_upload_checks_count_and_size() {
    assert!(valid_snow_marks(&[0.0, 9728.0, 3968.0, 0.0]));
    let mut one = vec![1.0, 9728.0, 3968.0, 0.0, 12.5, 41.2, 30.25, 0.012, 0.95, -0.31, 0.0, 0.8, 0.0, 0.0, 0.0, 0.0];
    assert!(valid_snow_marks(&one));
    one[0] = 2.0; assert!(!valid_snow_marks(&one));             // count says more than was sent
    one[0] = 1.0; one[5] = f32::NAN; assert!(!valid_snow_marks(&one));
    assert!(!valid_snow_marks(&vec![65.0; 4 + 65 * SNOW_MARK_STRIDE])); // over the 64-track section
    // The section ends the buffer; the shader indexes it at SNOW_MARKS_BASE - 4 (header vec4).
    assert_eq!(SNOW_MARKS_BASE - 4, 2097184);
    assert_eq!(SNOW_MARKS_BASE - 4 + SNOW_MARKS_FLOATS, 2097956);
}

#[test]
fn ground_dents_layout_matches_the_shader_and_checks_indices() {
    // terrain.wgsl GD / GD_REC / GD_END (shader index = buffer index - 4, the header vec4)
    assert_eq!(GROUND_DENTS_BASE - 4, 2097956);
    assert_eq!(GROUND_DENTS_BASE - 4 + 4 + GROUND_DENT_BINS * GROUND_DENT_BINS * GROUND_DENT_BIN_FLOATS, 2110760);
    assert_eq!(GROUND_DENTS_BASE - 4 + GROUND_DENTS_FLOATS, 2118952);
    let src = include_str!("terrain.wgsl");
    assert!(src.contains("const GD: u32 = 2097956u;"));
    assert!(src.contains("const GD_REC: u32 = 2110760u;"));
    assert!(src.contains("const GD_END: u32 = 2118952u;"));
    let mut data = vec![0.0f32; GROUND_DENTS_FLOATS];
    assert!(valid_ground_dents(&data)); // empty: the clear
    data[0] = 1.0; data[3] = 1.0;
    data[4] = 1.0; data[5] = 0.0;   // bin 0 holds record 0
    assert!(valid_ground_dents(&data));
    data[5] = 1.0; assert!(!valid_ground_dents(&data)); // index past the count
    data[5] = 0.0; data[4] = 8.0; assert!(!valid_ground_dents(&data)); // more than seven per bin
    data[4] = 1.0; data[3] = 0.0; assert!(!valid_ground_dents(&data)); // records without a bin cell
    data[3] = 1.0; data[0] = 1025.0; assert!(!valid_ground_dents(&data));
    assert!(!valid_ground_dents(&data[..GROUND_DENTS_FLOATS - 1]));
}

fn valid_sand_view(data: &[f32]) -> bool {
    data.len() == 4 + 512 * 512 && data.iter().all(|v| v.is_finite())
        && data[2] == 0.125 && data[3] >= 0.0 && data[3] <= 0.15
        && data[4..].iter().all(|v| *v >= -data[3] && *v <= if data[3] > 0.0 { 0.02 } else { 0.0 })
}

fn sand_upload_receipt(data: &[f32]) -> (u64, usize, usize, f32, f32) {
    let mut hash = 14695981039346656037u64;
    let (mut negative, mut positive, mut minimum, mut maximum) = (0, 0, 0.0f32, 0.0f32);
    for (i, value) in data.iter().enumerate() {
        for byte in value.to_le_bytes() {
            hash = (hash ^ u64::from(byte)).wrapping_mul(1099511628211);
        }
        if i >= 4 && value.is_finite() {
            negative += usize::from(*value < 0.0);
            positive += usize::from(*value > 0.0);
            minimum = minimum.min(*value);
            maximum = maximum.max(*value);
        }
    }
    (hash, negative, positive, minimum, maximum)
}

#[test]
fn sand_upload_accepts_signed_rims_and_rejects_unbounded_or_disabled_geometry() {
    let mut data = vec![0.0; 4 + 512 * 512];
    data[2] = 0.125; data[3] = 0.15; data[4] = -0.10; data[5] = 0.02;
    assert!(valid_sand_view(&data));
    data[5] = 0.021; assert!(!valid_sand_view(&data));
    data[5] = 0.0; data[4] = -0.151; assert!(!valid_sand_view(&data));
    data[4] = f32::NAN; assert!(!valid_sand_view(&data));
    data[4] = 0.0; data[3] = 0.0; data[5] = 0.01; assert!(!valid_sand_view(&data));
    data[5] = 0.0; assert!(valid_sand_view(&data));
    data[2] = 0.25; assert!(!valid_sand_view(&data));
    assert!(!valid_sand_view(&data[..data.len()-1]));
}

#[test]
fn mud_upload_rejects_nonfinite_positive_and_excess_depth_without_touching_snow() {
    let mut data = vec![0.0; 4 + 512 * 512];
    data[2] = 0.125; data[3] = 0.06; data[4] = -0.03;
    assert!(valid_mud_view(&data));
    // Ridges beside ruts are positive, bounded by MudField::MaxRim.
    data[5] = 0.10; assert!(valid_mud_view(&data));
    data[5] = 0.101; assert!(!valid_mud_view(&data));
    data[5] = 0.0;
    data[3] = 0.0; data[4] = 0.0; data[6] = 0.01; assert!(!valid_mud_view(&data)); // disabled view stays flat
    data[6] = 0.0; data[3] = 0.06; data[4] = -0.03;
    data[4] = 0.11; assert!(!valid_mud_view(&data));
    data[4] = -0.061; assert!(!valid_mud_view(&data));
    data[4] = f32::NAN; assert!(!valid_mud_view(&data));
    data[4] = 0.0; data[2] = 0.25; assert!(!valid_mud_view(&data));
    data[2] = 0.125; data[3] = 0.35; data[4] = -0.24; assert!(valid_mud_view(&data));
    data[3] = 0.401; assert!(!valid_mud_view(&data));
    assert!(!valid_mud_view(&data[..data.len()-1]));
}

#[test]
fn mud_far_upload_accepts_only_coarse_ruts() {
    let mut data = vec![0.0; 4 + 512 * 512];
    data[2] = 0.5; data[3] = 0.35; data[4] = -0.2;
    assert!(valid_mud_far_view(&data));
    data[5] = 0.01; assert!(!valid_mud_far_view(&data));      // no ridges in the far view
    data[5] = 0.0; data[2] = 0.125; assert!(!valid_mud_far_view(&data));
    data[2] = 0.5; data[4] = -0.36; assert!(!valid_mud_far_view(&data));
    data[4] = f32::NAN; assert!(!valid_mud_far_view(&data));
    assert!(!valid_mud_far_view(&data[..data.len() - 1]));
}

#[test]
fn ground_weather_preserves_drying_film_without_rain_and_rejects_invalid_state() {
    assert_eq!(ground_weather_params(0.6, 0.0, -2.0, 25.0), [0.6, 0.0, -2.0, 25.0]);
    assert_eq!(ground_weather_params(2.0, -1.0, 0.0, 25.0), [1.0, 0.0, 0.0, 25.0]);
    for invalid in [f32::NAN, f32::INFINITY, f32::NEG_INFINITY] {
        assert_eq!(ground_weather_params(invalid, invalid, 0.0, 25.0), [0.0, 0.0, 0.0, 25.0]);
        assert_eq!(ground_weather_params(1.0, 1.0, invalid, 25.0), [0.0; 4]);
        assert_eq!(ground_weather_params(1.0, 1.0, 0.0, invalid), [0.0; 4]);
    }
}

#[test]
fn object_snow_uses_actual_deposit_and_finite_surface_altitude_params() {
    assert_eq!(snow_surface_params(0.18, 200.0, 50.0, 0.8), [0.18, 200.0, 50.0, 0.8]);
    assert_eq!(snow_surface_params(0.0, -1.0, 50.0, 0.8), [0.0, -1.0, 0.0, 0.0]);
    for invalid in [f32::NAN, f32::INFINITY, -1.0] {
        assert_eq!(snow_surface_params(invalid, -1.0, 0.0, 0.0), [0.0, -1.0, 0.0, 0.0]);
        assert_eq!(snow_surface_params(0.18, 200.0, invalid, 0.8), [0.18, -1.0, 0.0, 0.0]);
        assert_eq!(snow_surface_params(0.18, 200.0, 50.0, invalid), [0.18, -1.0, 0.0, 0.0]);
    }
    assert_eq!(snow_surface_params(0.18, 200.0, 50.0, 2.0), [0.18, 200.0, 50.0, 1.0]);
}

/// OFP-PERF-REGRESS: whether the A3-GROUND-POM march is built live for `authored` (a material table with an
/// authored surface stack). WGR_A3_POM_LIVE=1 keeps it live always (the old pipelines, the A/B arm).
fn a3_pom_live_from_env(authored: bool) -> bool {
    authored || std::env::var("WGR_A3_POM_LIVE").is_ok_and(|v| v.trim() == "1")
}

/// LAWN-FOLD (2026-11-22): whether the LAWN march is built live. The layer is compiled in by default but drawn only
/// with WGR_LAWN=1 (lawn::on_now, polled per frame; lawn_p.b.w is 0 otherwise, so no pixel runs the march), and its
/// march inlined into fs_terrain costs registers either way (shader-occupancy-dominates). Folded out through the
/// `lawn_live` override while the layer is off; Terrain::set_lawn_live rebuilds the set when it is switched on.
/// WGR_LAWN_FOLD=0 keeps it live always (the old pipelines, the A/B arm). Polled per frame.
pub fn lawn_live_from_env(drawing: bool) -> bool {
    drawing || std::env::var("WGR_LAWN_FOLD").is_ok_and(|v| v.trim() == "0")
}

/// OFP-PERF-REGRESS: what the colour pipeline set is built from, kept so set_materials can build it
/// again when the A3-GROUND-POM march must be live (see `a3_pom_live`).
struct TerrainPipeCfg {
    pso: std::sync::Arc<TerrainPso>,
    fs_constants: Vec<(&'static str, f64)>,
    surface_format: wgpu::TextureFormat,
    sample_count: u32,
}

/// The terrain's pipelines (see the Terrain fields of the same names).
struct TerrainPipes {
    wet: crate::pso_parallel::Deferred<WetPipelines>,
    dry_pipelines: Option<(
        (wgpu::RenderPipeline, wgpu::RenderPipeline),
        Option<(wgpu::RenderPipeline, wgpu::RenderPipeline)>,
    )>,
    dents_pipelines: Option<(wgpu::RenderPipeline, wgpu::RenderPipeline)>,
    prepass_pipeline: wgpu::RenderPipeline,
    planar_pipeline: crate::pso_parallel::Deferred<wgpu::RenderPipeline>,
}

/// OFP-PERF-REGRESS (2026-11-22): the A3-GROUND-POM march sits inside sample_authored_cell, which the
/// colour shader inlines at up to six call sites; compiled in, it made Everon's terrain colour pass
/// ~25-50 % dearer (town 3.2 -> 4.2 ms, meadow 1.5 -> 2.25 ms at 1280x720 MSAA 4) although no OFP
/// pixel ever runs it. `a3_live` = Some(false) folds it away through the `a3_pom_live` override; the
/// march can only run where a material carries an authored surface stack (surface_count != 0), which
/// OFP worlds never upload, so that set draws exactly the same picture there. None = the define (and
/// so the override) is not compiled in at all.
fn build_terrain_pipes(cfg: &TerrainPipeCfg, a3_live: Option<bool>, lawn_live: Option<bool>) -> TerrainPipes {
    let pso = &cfg.pso;
    let (surface_format, sample_count) = (cfg.surface_format, cfg.sample_count);
    let mut fs_constants = cfg.fs_constants.clone();
    if let Some(live) = a3_live {
        fs_constants.push(("a3_pom_live", if live { 1.0 } else { 0.0 }));
    }
    // LAWN-FOLD: the override exists exactly when the LAWN define is compiled in (lawn::compiled)
    if let Some(live) = lawn_live {
        fs_constants.push(("lawn_live", if live { 1.0 } else { 0.0 }));
    }
    let make_pipeline = |label: &str,
                         fs_entry: &str,
                         fs_constants: &[(&str, f64)],
                         target: wgpu::TextureFormat,
                         depth_write: bool,
                         pipeline_samples: u32| {
        pso.build(label, fs_entry, fs_constants, target, depth_write, pipeline_samples)
    };
    // KALTSTART-001 (05.11.2026, Intel Iris Xe): the pipelines below are variants of the same
    // ~3,100-line fs_terrain. With an empty or rejected pipeline cache the Intel driver needs
    // 10-16 s per compile; built one after another that was 99-166 s of the 136-203 s
    // renderer start on the laptop (docs/verification/wgpu-intel-igpu-20261105.md). They do
    // not depend on each other, so they are built on scoped threads. The pipelines are the
    // same either way; WGR_TERRAIN_PARALLEL_PSO=0 builds them one after another in the old
    // order (crate::pso_parallel has the switches and why errors still reach the handler).
    //
    // Of the ten, a dry frame draws only the prepass and the dry twins. The full (wet) colour
    // pipelines are needed only once rain, wet soil or a mud rut wets the ground, and the
    // planar one only for a planar water reflection; with the dry twins on they build in the
    // background after start-up (Terrain::start_deferred_pipelines), and a frame that needs
    // one first waits for it then. WGR_TERRAIN_DEFER=0 builds them here again.
    let parallel = crate::pso_parallel::enabled("TERRAIN");
    let far_split = std::env::var("WGR_TERRAIN_FAR_SPLIT").map(|v| v != "0").unwrap_or(true);
    let dry = dry_variant_enabled();
    let defer = dry && defer_enabled();
    let fs_base: Vec<(&'static str, f64)> = fs_constants.to_vec();
    let fs_far: Vec<(&'static str, f64)> =
        fs_constants.iter().copied().chain(std::iter::once(("tw_far_only", 1.0))).collect();
    let fs_dry: Vec<(&'static str, f64)> =
        fs_constants.iter().copied().chain(std::iter::once(("wet_ground", 0.0))).collect();
    let fs_dry_far: Vec<(&'static str, f64)> =
        fs_dry.iter().copied().chain(std::iter::once(("tw_far_only", 1.0))).collect();
    let make_pipeline = &make_pipeline;
    let (pso_ref, fs_base_s, fs_far_s) = (&pso, &fs_base[..], &fs_far[..]);
    let (fs_dry, fs_dry_far) = (&fs_dry[..], &fs_dry_far[..]);
    let (wet_now, dry_pipelines, prepass_pipeline, planar_now) = std::thread::scope(|s| {
        // Serial: built right here, in the order written. Parallel: one scoped thread each.
        macro_rules! build {
            ($($arg:expr),* $(,)?) => {
                crate::pso_parallel::pso_build!(s, parallel, make_pipeline, $($arg),*)
            };
        }
        // Not deferred: the wet set on a thread of this scope (it builds its four in parallel).
        let wet = (!defer).then(|| {
            crate::pso_parallel::pso_build!(s, parallel, || pso_ref.build_wet(
                parallel, fs_base_s, fs_far_s, surface_format, sample_count, far_split,
            ))
        });
        let dry = dry.then(|| {
            let near = (
                build!("wgr_terrain_pipeline_dry", "fs_terrain", fs_dry, surface_format, true, sample_count),
                build!("wgr_terrain_pipeline_no_write_dry", "fs_terrain", fs_dry, surface_format, false,
                       sample_count),
            );
            let far = far_split.then(|| {
                (
                    build!("wgr_terrain_pipeline_far_dry", "fs_terrain", fs_dry_far, surface_format, true,
                           sample_count),
                    build!("wgr_terrain_pipeline_no_write_far_dry", "fs_terrain", fs_dry_far, surface_format,
                           false, sample_count),
                )
            });
            (near, far)
        });
        let prepass = build!(
            "wgr_terrain_prepass_pipeline",
            "fs_terrain_prepass",
            &[],
            NORMAL_FORMAT,
            true,
            sample_count
        );
        let planar = (!defer).then(|| {
            build!("wgr_terrain_planar_pipeline", "fs_terrain", fs_base_s, surface_format, true, 1)
        });
        (
            wet.map(|w| w.get()),
            dry.map(|((a, b), far)| ((a.get(), b.get()), far.map(|(c, d)| (c.get(), d.get())))),
            prepass.get(),
            planar.map(|p| p.get()),
        )
    });
    // FOOTPRINT-POM: the print-march twin of the dry near pair (the far pipelines never reach POM range;
    // wet ground keeps today's shader: wet mud deforms for real)
    let dents_pipelines = (dry && crate::shaders::footprint_pom_on()).then(|| {
        let fs_dents: Vec<(&'static str, f64)> =
            fs_dry.iter().copied().chain(std::iter::once(("gp_dents", 1.0))).collect();
        (
            pso.build("wgr_terrain_pipeline_dry_dents", "fs_terrain", &fs_dents, surface_format, true, sample_count),
            pso.build("wgr_terrain_pipeline_no_write_dry_dents", "fs_terrain", &fs_dents, surface_format, false,
                      sample_count),
        )
    });
    let wet = match wet_now {
        Some(w) => crate::pso_parallel::Deferred::ready(w),
        None => {
            let (pso, fs_base, fs_far) = (pso.clone(), fs_base.clone(), fs_far.clone());
            crate::pso_parallel::Deferred::later(move || {
                pso.build_wet(parallel, &fs_base, &fs_far, surface_format, sample_count, far_split)
            })
        }
    };
    let planar_pipeline = match planar_now {
        Some(p) => crate::pso_parallel::Deferred::ready(p),
        None => {
            let (pso, fs_base) = (pso.clone(), fs_base.clone());
            crate::pso_parallel::Deferred::later(move || {
                pso.build("wgr_terrain_planar_pipeline", "fs_terrain", &fs_base, surface_format, true, 1)
            })
        }
    };
    TerrainPipes { wet, dry_pipelines, dents_pipelines, prepass_pipeline, planar_pipeline }
}

/// The full (wet-capable) colour pipelines: the shading pipeline (depth-write ON), its write-off
/// twin for the prepassed colour pass (docs/depth-prepass-plan.md), and -- PERF-TERRAIN-FAR-SPLIT
/// -- the same two compiled with `tw_far_only` for nodes wholly beyond the Tidewater ground's near
/// band (see `draw`; None when WGR_TERRAIN_FAR_SPLIT=0).
struct WetPipelines {
    pipeline: wgpu::RenderPipeline,
    pipeline_no_write: wgpu::RenderPipeline,
    far: Option<(wgpu::RenderPipeline, wgpu::RenderPipeline)>,
}

/// Everything a terrain pipeline is built from, owned, so the deferred variants can be built on a
/// thread of their own after Terrain::new has returned.
struct TerrainPso {
    device: wgpu::Device,
    layout: wgpu::PipelineLayout,
    shader: wgpu::ShaderModule,
    vs_constants: [(&'static str, f64); 1],
}

impl TerrainPso {
    /// All variants share the VS (skirt_k), the layout and the geometry; they differ in the
    /// fragment entry, its override constants, the target, depth write and the sample count.
    fn build(
        &self,
        label: &str,
        fs_entry: &str,
        fs_constants: &[(&str, f64)],
        target: wgpu::TextureFormat,
        depth_write: bool,
        pipeline_samples: u32,
    ) -> wgpu::RenderPipeline {
        let grid_attrs = wgpu::vertex_attr_array![0 => Float32x3];
        let inst_attrs = wgpu::vertex_attr_array![1 => Float32x2, 2 => Float32, 3 => Uint32, 4 => Float32x2];
        let vbuf_layouts = [
            Some(wgpu::VertexBufferLayout {
                array_stride: 12,
                step_mode: wgpu::VertexStepMode::Vertex,
                attributes: &grid_attrs,
            }),
            Some(wgpu::VertexBufferLayout {
                array_stride: std::mem::size_of::<WgrTerrainNode>() as u64,
                step_mode: wgpu::VertexStepMode::Instance,
                attributes: &inst_attrs,
            }),
        ];
        let device = &self.device;
        device.create_render_pipeline(&wgpu::RenderPipelineDescriptor {
            label: Some(label),
            layout: Some(&self.layout),
            vertex: wgpu::VertexState {
                module: &self.shader,
                entry_point: Some("vs_terrain"),
                compilation_options: wgpu::PipelineCompilationOptions {
                    constants: &self.vs_constants,
                    ..Default::default()
                },
                buffers: &vbuf_layouts,
            },
            primitive: wgpu::PrimitiveState {
                topology: wgpu::PrimitiveTopology::TriangleList,
                cull_mode: None,
                ..Default::default()
            },
            depth_stencil: Some(wgpu::DepthStencilState {
                format: depth_format(device),
                depth_write_enabled: Some(depth_write),
                // Reversed-Z: nearer geometry has the larger depth value.
                depth_compare: Some(wgpu::CompareFunction::GreaterEqual),
                stencil: wgpu::StencilState::default(),
                bias: wgpu::DepthBiasState::default(),
            }),
            multisample: wgpu::MultisampleState {
                count: pipeline_samples,
                ..Default::default()
            },
            fragment: Some(wgpu::FragmentState {
                module: &self.shader,
                entry_point: Some(fs_entry),
                compilation_options: wgpu::PipelineCompilationOptions {
                    constants: fs_constants,
                    ..Default::default()
                },
                targets: &[Some(wgpu::ColorTargetState {
                    format: target,
                    blend: None,
                    write_mask: wgpu::ColorWrites::ALL,
                })],
            }),
            multiview_mask: None,
            cache: crate::pipeline_cache::get(device),
        })
    }

    /// The full colour pipelines (near pair, far pair), in parallel unless `parallel` is off.
    fn build_wet(
        &self,
        parallel: bool,
        fs_base: &[(&str, f64)],
        fs_far: &[(&str, f64)],
        surface_format: wgpu::TextureFormat,
        sample_count: u32,
        far_split: bool,
    ) -> WetPipelines {
        let make_pipeline = &|label: &str, fs: &[(&str, f64)], depth_write: bool| {
            self.build(label, "fs_terrain", fs, surface_format, depth_write, sample_count)
        };
        std::thread::scope(|s| {
            use crate::pso_parallel::pso_build;
            let pipeline = pso_build!(s, parallel, make_pipeline, "wgr_terrain_pipeline", fs_base, true);
            let no_write = pso_build!(s, parallel, make_pipeline, "wgr_terrain_pipeline_no_write", fs_base, false);
            let far = far_split.then(|| {
                (
                    pso_build!(s, parallel, make_pipeline, "wgr_terrain_pipeline_far", fs_far, true),
                    pso_build!(s, parallel, make_pipeline, "wgr_terrain_pipeline_no_write_far", fs_far, false),
                )
            });
            WetPipelines {
                pipeline: pipeline.get(),
                pipeline_no_write: no_write.get(),
                far: far.map(|(a, b)| (a.get(), b.get())),
            }
        })
    }
}

/// KALTSTART-001 lever: WGR_TERRAIN_DEFER=0 builds the wet and planar variants inside
/// Terrain::new again instead of in the background after start-up.
fn defer_enabled() -> bool {
    std::env::var("WGR_TERRAIN_DEFER").map(|v| v.trim() != "0").unwrap_or(true)
}

pub struct Terrain {
    // LAWN (lawn/mod.rs): the parallax grass layer's group 4, when compiled in (WGR_LAWN set).
    pub lawn: Option<crate::lawn::Lawn>,
    group1_layout: wgpu::BindGroupLayout,
    group2_layout: wgpu::BindGroupLayout,

    params_ubo: wgpu::Buffer,
    medium_source: crate::rain_water_medium::SourceLifetime,
    snow_buffer: wgpu::Buffer,
    // Actual mission deposit from the accepted snow header. Ground deficits contain tracks
    // and roof shelter and therefore must NEVER be applied to a raised object surface.
    snow_deposit_depth: f32,
    holes_buffer: wgpu::Buffer,
    // CPU copy of the hole edges (the grass placement keeps its own GPU copy) and a counter it
    // watches to know when to refresh it.
    holes_data: Vec<f32>,
    holes_gen: u64,
    params: WgrTerrainParams,
    #[allow(dead_code)] // kept alive: group1_bind references its view
    heightmap: wgpu::Texture,
    group1_bind: wgpu::BindGroup,
    have_heightmap: bool,
    // Persistent view of the current heightmap, lent to the mesh conform bind group so
    // object vertex shaders sample SurfaceY for terrain-conformed vegetation. mask_gen
    // bumps on realloc (heightmap + mask recreate together), gating the rebuild.
    heightmap_view: wgpu::TextureView,

    // Long-distance terrain sun-shadow mask + its amortized compute sweep. The
    // mask (Rgba8Unorm, same grid as the heightmap) is storage-written by the
    // sweep and sampled in fs_terrain; recompute is gated on the sun moving or the
    // heightmap changing. world_origin/terrain_grid/hm_* feed the sweep uniform.
    #[allow(dead_code)] // kept alive: group1_bind + sweep_bind reference its view
    shadow_mask: wgpu::Texture,
    // Persistent view of the current mask, lent to the shared frame group(0) so lit
    // meshes sample terrain shadow; mask_gen bumps on realloc so that bind rebuilds.
    shadow_mask_view: wgpu::TextureView,
    mask_gen: u64,

    // Sky-visibility (sky-view factor) mask: a COARSE, CPU-computed R8Unorm texture (V in [0,1] per
    // column), lent to the shared frame group(0) so terrain/objects/water modulate their ambient by
    // it. Computed once per heightmap (sun-independent) in set_heightmap; a 1x1 stand-in until then.
    // See skyvis.rs + docs/sky-visibility-ambient-plan.md.
    #[allow(dead_code)] // kept alive: skyvis_view references it
    skyvis_mask: wgpu::Texture,
    skyvis_view: wgpu::TextureView,
    sky_vis_strength: f32,
    sky_vis_floor: f32,
    sky_vis_debug: f32,
    sky_vis_contrast: f32,
    skyvis_opts: skyvis::SkyvisOptions,
    // Source heightfield kept so the ImGui-tuned scan options (radius/K/downsample) can re-run the
    // scan without a fresh heightmap upload. None until the first heightmap arrives.
    skyvis_src: Option<SkyvisSrc>,
    // The last finished sky-view grid (w, h, values), kept so a canopy update can recompose the
    // shared texture without re-running the scan.
    skyvis_last: Option<(u32, u32, Vec<f32>)>,
    // Whole world: the sky-view scan of the newest patch, running on a worker (rebuild_skyvis), picked up
    // by poll_skyvis. A patch comes every second or so in flight, and the scan on the main thread was
    // 3-41 ms of each install (measured 2026-10-24) -- a hitch per patch.
    skyvis_job: Option<std::thread::JoinHandle<(u32, u32, Vec<f32>, Vec<f32>)>>,
    // Canopy occlusion grid (see set_canopy): n x n over the same world span as the sky-view map.
    canopy: Option<(u32, Vec<f32>, Vec<f32>)>,

    shadow_sweep_ubo: wgpu::Buffer,
    shadow_sweep_layout: wgpu::BindGroupLayout,
    shadow_sweep_bind: wgpu::BindGroup,
    shadow_pipeline: wgpu::ComputePipeline,
    mask_sampler: wgpu::Sampler,
    world_origin: glam::Vec2,
    terrain_grid: f32,
    max_height: f32,
    min_height: f32,
    hm_width: u32,
    hm_height: u32,
    mask_width: u32,
    mask_height: u32,
    shadow_scale: u32,
    shadow_max_steps: u32,
    shadow_penumbra: f32,
    shadow_strength_mul: f32,
    // WGR_HORIZON_SHADOW (render_shadow_mask): false sweeps the mask at strength 0.
    shadow_horizon_on: bool,
    shadow_dirty: bool,
    last_sun_dir: glam::Vec3,

    // group2 resources; group2_bind holds views into all of them. Kept so any
    // one can be replaced and the bind group rebuilt.
    ground_views: Vec<wgpu::TextureView>,
    // Fills unused binding_array slots when PARTIALLY_BOUND is unavailable.
    pad_view: wgpu::TextureView,
    partially_bound: bool,
    index_map: wgpu::Texture,
    // RFG-PBR: a native world's fine surface map (palette index per texel); 1x1 elsewhere
    surface_map: wgpu::Texture,
    detail_view: wgpu::TextureView,
    jitter_map: wgpu::Texture,
    materials: wgpu::Buffer,
    ground_sampler: wgpu::Sampler,
    ground_clamp_sampler: wgpu::Sampler,
    group2_bind: wgpu::BindGroup,

    grid_vbuf: wgpu::Buffer,
    grid_ibuf: wgpu::Buffer,
    grid_index_count: u32,

    instance_buf: wgpu::Buffer,
    instance_cap: u64,
    instance_count: u32,

    // The full shading pipelines -- wet ground included -- (see WetPipelines). KALTSTART-001:
    // with the dry twins on, a dry frame never draws them, so they build in the background after
    // start-up (start_deferred_pipelines) and the first wet frame waits only if they are not done.
    wet: crate::pso_parallel::Deferred<WetPipelines>,
    // PERF (2026-11-07): last dry/full choice logged by `draw` (0 none yet, 1 dry twin, 2 full), so
    // a capture's log says which shader it measured and why.
    dry_logged: std::sync::atomic::AtomicU8,
    // PERF-TERRAIN-DRY: the colour pipelines compiled with `wet_ground` = 0 -- (colour, no-write)
    // and the far pair -- drawn while dry_now() holds. None when WGR_TERRAIN_DRY=0.
    dry_pipelines: Option<(
        (wgpu::RenderPipeline, wgpu::RenderPipeline),
        Option<(wgpu::RenderPipeline, wgpu::RenderPipeline)>,
    )>,
    // PERF-TERRAIN-DRY: whether the last accepted near / far mud view held any non-zero value
    // (a rut, ridge or disturbed soil, all of which wet the ground in terrain.wgsl).
    mud_near_any: bool,
    mud_far_any: bool,
    // FOOTPRINT-POM: the dry near colour pair compiled with `gp_dents` = 1 (the print march), drawn only while
    // the last ground dents upload held a print (`dents_live`); every other pipeline is compiled with 0, so
    // without a print near the camera the terrain shader is today's. None unless WGR_FOOTPRINT_POM=1.
    dents_pipelines: Option<(wgpu::RenderPipeline, wgpu::RenderPipeline)>,
    dents_live: bool,
    // The nodes `prepare` uploaded, for the near/far split in `draw`.
    nodes_cpu: Vec<WgrTerrainNode>,
    // Highest heightmap sample per block, rebuilt by `set_heightmap`: the far split's bound on
    // how high a node's ground reaches, and the weather cover's on local snow (gfx3d).
    height_blocks: Option<std::sync::Arc<HeightBlocks>>,
    prepass_pipeline: wgpu::RenderPipeline,
    // The reflection is already resolution-scaled and mip-filtered by water. Keeping a
    // dedicated 1x variant avoids multiplying that secondary view by the main scene's MSAA.
    // KALTSTART-001: built in the background like `wet`; only a planar water reflection uses it.
    planar_pipeline: crate::pso_parallel::Deferred<wgpu::RenderPipeline>,
    // OFP-PERF-REGRESS: the pipeline set's build inputs, and whether it was built with the A3-GROUND-POM march
    // live (None: not compiled in). set_materials builds it again when an authored stack arrives or leaves.
    pipe_cfg: TerrainPipeCfg,
    a3_live: Option<bool>,
    /// LAWN-FOLD: whether the set was built with the lawn march live (None: LAWN not compiled in)
    lawn_live: Option<bool>,
    max_dim: u32,
    // TW-WATER W3b: Tidewater's wet sand (group 3; a placeholder with Current OP).
    shore_wet: shore_wet::ShoreWet,
    /// RAIN-FLOW: rain running off and gathering into puddles around the camera (rain_flow.rs)
    rain_flow: rain_flow::RainFlow,
}

impl Terrain {
    #[allow(clippy::too_many_arguments)]
    pub fn new(
        device: &wgpu::Device,
        queue: &wgpu::Queue,
        camera_layout: &wgpu::BindGroupLayout,
        surface_format: wgpu::TextureFormat,
        sample_count: u32,
        partially_bound: bool,
        white_view: wgpu::TextureView,
        composer: &mut naga_oil::compose::Composer,
    ) -> Self {
        // group 1 (vertex): terrain params UBO + heightmap (R32Float, textureLoad).
        let group1_layout = device.create_bind_group_layout(&wgpu::BindGroupLayoutDescriptor {
            label: Some("wgr_terrain_group1_layout"),
            entries: &[
                wgpu::BindGroupLayoutEntry {
                    binding: 0,
                    // Vertex reads grid/terrain spacing; fragment reads land_grid for tiling UVs.
                    visibility: wgpu::ShaderStages::VERTEX_FRAGMENT,
                    ty: wgpu::BindingType::Buffer {
                        ty: wgpu::BufferBindingType::Uniform,
                        has_dynamic_offset: false,
                        min_binding_size: wgpu::BufferSize::new(
                            std::mem::size_of::<WgrTerrainParams>() as u64,
                        ),
                    },
                    count: None,
                },
                wgpu::BindGroupLayoutEntry {
                    binding: 1,
                    // Vertex displaces by the height; fragment reads it again for a
                    // per-pixel, LOD/morph-independent normal (even lighting).
                    visibility: wgpu::ShaderStages::VERTEX_FRAGMENT,
                    ty: wgpu::BindingType::Texture {
                        sample_type: wgpu::TextureSampleType::Float { filterable: false },
                        view_dimension: wgpu::TextureViewDimension::D2,
                        multisampled: false,
                    },
                    count: None,
                },
                // Long-distance sun-shadow mask (filterable; one bilinear tap) +
                // its clamping sampler. Written by the compute sweep, sampled here.
                wgpu::BindGroupLayoutEntry {
                    binding: 2,
                    visibility: wgpu::ShaderStages::FRAGMENT,
                    ty: wgpu::BindingType::Texture {
                        sample_type: wgpu::TextureSampleType::Float { filterable: true },
                        view_dimension: wgpu::TextureViewDimension::D2,
                        multisampled: false,
                    },
                    count: None,
                },
                wgpu::BindGroupLayoutEntry {
                    binding: 3,
                    visibility: wgpu::ShaderStages::FRAGMENT,
                    ty: wgpu::BindingType::Sampler(wgpu::SamplerBindingType::Filtering),
                    count: None,
                },
                wgpu::BindGroupLayoutEntry {
                    binding: 4,
                    visibility: wgpu::ShaderStages::VERTEX_FRAGMENT,
                    ty: wgpu::BindingType::Buffer {
                        ty: wgpu::BufferBindingType::Storage { read_only: true },
                        has_dynamic_offset: false,
                        min_binding_size: wgpu::BufferSize::new((4 + 512 * 512) * 4),
                    },
                    count: None,
                },
                // Sinkhole W1: terrain hole edges (TerrainHoles in terrain.wgsl), read by the fragment
                // stages only -- the colour, prepass and planar passes discard the same pixels.
                wgpu::BindGroupLayoutEntry {
                    binding: 5,
                    visibility: wgpu::ShaderStages::FRAGMENT,
                    ty: wgpu::BindingType::Buffer {
                        ty: wgpu::BufferBindingType::Storage { read_only: true },
                        has_dynamic_offset: false,
                        min_binding_size: wgpu::BufferSize::new(TERRAIN_HOLES_BYTES),
                    },
                    count: None,
                },
            ],
        });

        // Compute-side layout for the sun-shadow sweep: sweep uniform + heightmap
        // (textureLoad) + the mask as a storage texture the sweep writes.
        let shadow_sweep_layout =
            device.create_bind_group_layout(&wgpu::BindGroupLayoutDescriptor {
                label: Some("wgr_terrain_shadow_sweep_layout"),
                entries: &[
                    wgpu::BindGroupLayoutEntry {
                        binding: 0,
                        visibility: wgpu::ShaderStages::COMPUTE,
                        ty: wgpu::BindingType::Buffer {
                            ty: wgpu::BufferBindingType::Uniform,
                            has_dynamic_offset: false,
                            min_binding_size: wgpu::BufferSize::new(
                                std::mem::size_of::<ShadowSweep>() as u64,
                            ),
                        },
                        count: None,
                    },
                    wgpu::BindGroupLayoutEntry {
                        binding: 1,
                        visibility: wgpu::ShaderStages::COMPUTE,
                        ty: wgpu::BindingType::Texture {
                            sample_type: wgpu::TextureSampleType::Float { filterable: false },
                            view_dimension: wgpu::TextureViewDimension::D2,
                            multisampled: false,
                        },
                        count: None,
                    },
                    wgpu::BindGroupLayoutEntry {
                        binding: 2,
                        visibility: wgpu::ShaderStages::COMPUTE,
                        ty: wgpu::BindingType::StorageTexture {
                            access: wgpu::StorageTextureAccess::WriteOnly,
                            format: wgpu::TextureFormat::Rgba16Float,
                            view_dimension: wgpu::TextureViewDimension::D2,
                        },
                        count: None,
                    },
                ],
            });

        // group 2 (fragment): bindless ground texture binding_array + filtering
        // sampler + per-cell index map (uint, textureLoad) + high-frequency
        // detail noise texture + an edge-extending sampler for clamped
        // transition tiles (index-map bit 15) + per-grid-point jitter map.
        let group2_layout = device.create_bind_group_layout(&wgpu::BindGroupLayoutDescriptor {
            label: Some("wgr_terrain_group2_layout"),
            entries: &[
                wgpu::BindGroupLayoutEntry {
                    binding: 0,
                    visibility: wgpu::ShaderStages::FRAGMENT,
                    ty: wgpu::BindingType::Texture {
                        sample_type: wgpu::TextureSampleType::Float { filterable: true },
                        view_dimension: wgpu::TextureViewDimension::D2,
                        multisampled: false,
                    },
                    count: Some(std::num::NonZeroU32::new(TERRAIN_MAX_GROUND_LAYERS).unwrap()),
                },
                wgpu::BindGroupLayoutEntry {
                    binding: 1,
                    visibility: wgpu::ShaderStages::FRAGMENT,
                    ty: wgpu::BindingType::Sampler(wgpu::SamplerBindingType::Filtering),
                    count: None,
                },
                wgpu::BindGroupLayoutEntry {
                    binding: 2,
                    visibility: wgpu::ShaderStages::FRAGMENT,
                    ty: wgpu::BindingType::Texture {
                        sample_type: wgpu::TextureSampleType::Uint,
                        view_dimension: wgpu::TextureViewDimension::D2,
                        multisampled: false,
                    },
                    count: None,
                },
                wgpu::BindGroupLayoutEntry {
                    binding: 3,
                    visibility: wgpu::ShaderStages::FRAGMENT,
                    ty: wgpu::BindingType::Texture {
                        sample_type: wgpu::TextureSampleType::Float { filterable: true },
                        view_dimension: wgpu::TextureViewDimension::D2,
                        multisampled: false,
                    },
                    count: None,
                },
                wgpu::BindGroupLayoutEntry {
                    binding: 4,
                    visibility: wgpu::ShaderStages::FRAGMENT,
                    ty: wgpu::BindingType::Sampler(wgpu::SamplerBindingType::Filtering),
                    count: None,
                },
                wgpu::BindGroupLayoutEntry {
                    binding: 5,
                    visibility: wgpu::ShaderStages::FRAGMENT,
                    ty: wgpu::BindingType::Texture {
                        sample_type: wgpu::TextureSampleType::Float { filterable: true },
                        view_dimension: wgpu::TextureViewDimension::D2,
                        multisampled: false,
                    },
                    count: None,
                },
                wgpu::BindGroupLayoutEntry {
                    binding: 6,
                    visibility: wgpu::ShaderStages::FRAGMENT,
                    ty: wgpu::BindingType::Buffer {
                        ty: wgpu::BufferBindingType::Storage { read_only: true },
                        has_dynamic_offset: false,
                        min_binding_size: wgpu::BufferSize::new(std::mem::size_of::<
                            WgrTerrainMaterial,
                        >() as u64),
                    },
                    count: None,
                },
                // RFG-PBR: a native world's fine surface map (set_surface_map); 1x1 elsewhere
                wgpu::BindGroupLayoutEntry {
                    binding: 7,
                    visibility: wgpu::ShaderStages::FRAGMENT,
                    ty: wgpu::BindingType::Texture {
                        sample_type: wgpu::TextureSampleType::Uint,
                        view_dimension: wgpu::TextureViewDimension::D2,
                        multisampled: false,
                    },
                    count: None,
                },
            ],
        });

        let params_ubo = device.create_buffer(&wgpu::BufferDescriptor {
            label: Some("wgr_terrain_params"),
            size: std::mem::size_of::<WgrTerrainParams>() as u64,
            usage: wgpu::BufferUsages::UNIFORM | wgpu::BufferUsages::COPY_DST,
            mapped_at_creation: false,
        });
        // Nonzero defaults so the shader never divides by zero before the first upload.
        let default_params = WgrTerrainParams {
            world_origin: glam::Vec2::ZERO,
            land_grid: 1.0,
            terrain_grid: 1.0,
            hm_width: 1,
            hm_height: 1,
            land_range: 1,
            data_scale: 1.0,
            sea_level: 0.0,
            time: 0.0,
            swash_speed: 0.15,
            swash_amp: 0.15,
            wet_height: 1.2,
            wet_darken: 0.55,
            enfusion_ground: 0.0,
            snowline_height: -1.0,
            snowline_range: 25.0,
            snowline_depth: 0.06,
            _pad1: 0.0,
            _pad2: 0.0,
            _pad3: 0.0,
            _pad4: 0.0,
            snow_melt: 0.0,
            snow_slush: 0.0,
            snow_meltwater: 0.0,
            _pad5: 0.0,
        };
        queue.write_buffer(&params_ubo, 0, bytemuck::bytes_of(&default_params));

        // 1x1 stand-in heightmap + ground array so the bind groups are valid before
        // any upload; terrain never draws until a real heightmap arrives.
        let (heightmap, heightmap_view) = create_heightmap(device, 1, 1);
        queue.write_texture(
            texel_copy(&heightmap),
            bytemuck::bytes_of(&0.0f32),
            wgpu::TexelCopyBufferLayout {
                offset: 0,
                bytes_per_row: Some(4),
                rows_per_image: Some(1),
            },
            wgpu::Extent3d {
                width: 1,
                height: 1,
                depth_or_array_layers: 1,
            },
        );
        // 1x1 stand-in mask + its clamping sampler; replaced (with the heightmap)
        // on the first real upload. Terrain never draws until then.
        let shadow_mask = create_shadow_mask(device, 1, 1);
        let shadow_mask_view = shadow_mask.create_view(&wgpu::TextureViewDescriptor::default());
        // 1x1 stand-in sky-visibility mask (fully visible = 255) until a heightmap loads.
        let (skyvis_mask, skyvis_view) = create_skyvis(device, queue, 1, 1, &skyvis_texels_empty());
        // Default-ON with the user-tuned values (2026-07-12). Terrain params reach the renderer only
        // via the SetShadowMapTuning FFI push, so â€” like the sun-shadow sweep â€” the RENDERER default is
        // what makes it on out of the box; the C++ ShadowMapTuning defaults mirror these for ImGui.
        // Env overrides: WGR_SKY_VIS = strength (0 = off), WGR_SKY_VIS_FLOOR, WGR_SKY_VIS_CONTRAST.
        let sky_vis_strength = env_f32("WGR_SKY_VIS", 0.70);
        let sky_vis_floor = env_f32("WGR_SKY_VIS_FLOOR", 0.30);
        let mask_sampler = device.create_sampler(&wgpu::SamplerDescriptor {
            label: Some("wgr_terrain_shadow_mask_sampler"),
            address_mode_u: wgpu::AddressMode::ClampToEdge,
            address_mode_v: wgpu::AddressMode::ClampToEdge,
            address_mode_w: wgpu::AddressMode::ClampToEdge,
            mag_filter: wgpu::FilterMode::Linear,
            min_filter: wgpu::FilterMode::Linear,
            mipmap_filter: wgpu::MipmapFilterMode::Nearest,
            ..Default::default()
        });
        let snow_buffer = device.create_buffer(&wgpu::BufferDescriptor {
            label: Some("wgr_experimental_snow"),
            // Snow occupies the first view, signed mud the second, sand the third, the far
            // (0.5 m) mud view the fourth. Reusing the storage binding keeps colour, depth
            // and conformed meshes aligned.
            // Four views, then one vec4 for the mud rut water level (set_mud_water), then the
            // BOOM-001 crater views (near heights, near materials, far heights, far materials).
            // FOOTPRINT-POM: then the ground dents (prints and tracks for the parallax march).
            size: ((GROUND_DENTS_BASE + GROUND_DENTS_FLOATS) * 4) as u64,
            usage: wgpu::BufferUsages::STORAGE | wgpu::BufferUsages::COPY_DST,
            mapped_at_creation: false,
        });
        let holes_buffer = device.create_buffer(&wgpu::BufferDescriptor {
            label: Some("wgr_terrain_holes"),
            size: TERRAIN_HOLES_BYTES,
            // UNIFORM too (Sinkhole W1b): the object shading reads the openings from the conform
            // group, and the GPU-driven path has no fragment storage slot left for it.
            usage: wgpu::BufferUsages::STORAGE | wgpu::BufferUsages::UNIFORM | wgpu::BufferUsages::COPY_DST,
            // Zero-initialised by wgpu: info.x = 0, no holes.
            mapped_at_creation: false,
        });
        let group1_bind = make_group1(
            device,
            &group1_layout,
            &params_ubo,
            &heightmap_view,
            &shadow_mask_view,
            &mask_sampler,
            &snow_buffer,
            &holes_buffer,
        );

        // Sun-shadow sweep: uniform + compute pipeline + bind group. Range cap =
        // max_steps * terrain_grid; both the step count and the penumbra (degrees)
        // are env-tunable, matching the other terrain knobs.
        let shadow_sweep_ubo = device.create_buffer(&wgpu::BufferDescriptor {
            label: Some("wgr_terrain_shadow_sweep"),
            size: std::mem::size_of::<ShadowSweep>() as u64,
            usage: wgpu::BufferUsages::UNIFORM | wgpu::BufferUsages::COPY_DST,
            mapped_at_creation: false,
        });
        let shadow_sweep_bind = make_sweep_bind(
            device,
            &shadow_sweep_layout,
            &shadow_sweep_ubo,
            &heightmap_view,
            &shadow_mask_view,
        );
        let shadow_shader = crate::shaders::make_module(
            device,
            composer,
            "wgr_terrain_shadow_shader",
            include_str!("terrain_shadow.wgsl"),
            "terrain/terrain_shadow.wgsl",
        );
        let shadow_pipeline_layout =
            device.create_pipeline_layout(&wgpu::PipelineLayoutDescriptor {
                label: Some("wgr_terrain_shadow_pipeline_layout"),
                bind_group_layouts: &[Some(&shadow_sweep_layout)],
                immediate_size: 0,
            });
        let shadow_pipeline = device.create_compute_pipeline(&wgpu::ComputePipelineDescriptor {
            label: Some("wgr_terrain_shadow_pipeline"),
            layout: Some(&shadow_pipeline_layout),
            module: &shadow_shader,
            entry_point: Some("sweep"),
            compilation_options: wgpu::PipelineCompilationOptions::default(),
            cache: crate::pipeline_cache::get(&device),
        });
        let shadow_max_steps = std::env::var("WGR_TERRAIN_SHADOW_STEPS")
            .ok()
            .and_then(|v| v.parse::<u32>().ok())
            .unwrap_or(512)
            .max(1);
        let shadow_penumbra = std::env::var("WGR_TERRAIN_SHADOW_PENUMBRA")
            .ok()
            .and_then(|v| v.parse::<f32>().ok())
            .unwrap_or(1.0)
            .to_radians();
        let shadow_scale = std::env::var("WGR_TERRAIN_SHADOW_SCALE")
            .ok()
            .and_then(|v| v.parse::<u32>().ok())
            .unwrap_or(SHADOW_MASK_SCALE)
            .max(1);

        // Stand-ins so the bind group is valid before any upload. Ground = the
        // shared 1x1 white; detail alpha = 0.5 (so the shader's 2*alpha
        // modulation is a no-op); index map = layer 0.
        let ground_views = vec![white_view.clone()];
        let materials = device.create_buffer_init(&wgpu::util::BufferInitDescriptor {
            label: Some("wgr_terrain_materials"),
            contents: bytemuck::bytes_of(&WgrTerrainMaterial::zeroed()),
            usage: wgpu::BufferUsages::STORAGE | wgpu::BufferUsages::COPY_DST,
        });
        let index_map = create_index_map(device, 1, 1);
        queue.write_texture(
            texel_copy(&index_map),
            bytemuck::bytes_of(&0u16),
            wgpu::TexelCopyBufferLayout {
                offset: 0,
                bytes_per_row: Some(2),
                rows_per_image: Some(1),
            },
            wgpu::Extent3d {
                width: 1,
                height: 1,
                depth_or_array_layers: 1,
            },
        );
        let detail = device.create_texture(&wgpu::TextureDescriptor {
            label: Some("wgr_terrain_detail_neutral"),
            size: wgpu::Extent3d {
                width: 1,
                height: 1,
                depth_or_array_layers: 1,
            },
            mip_level_count: 1,
            sample_count: 1,
            dimension: wgpu::TextureDimension::D2,
            format: wgpu::TextureFormat::Rgba8Unorm,
            usage: wgpu::TextureUsages::TEXTURE_BINDING | wgpu::TextureUsages::COPY_DST,
            view_formats: &[],
        });
        queue.write_texture(
            texel_copy(&detail),
            &[0x80, 0x80, 0x80, 0x80],
            wgpu::TexelCopyBufferLayout {
                offset: 0,
                bytes_per_row: Some(4),
                rows_per_image: Some(1),
            },
            wgpu::Extent3d {
                width: 1,
                height: 1,
                depth_or_array_layers: 1,
            },
        );
        // The view keeps the neutral stand-in texture alive.
        let detail_view = detail.create_view(&wgpu::TextureViewDescriptor::default());
        // Zero jitter until a real map arrives.
        let jitter_map = create_jitter_map(device, 1, 1);
        queue.write_texture(
            texel_copy(&jitter_map),
            &[0u8, 0u8],
            wgpu::TexelCopyBufferLayout {
                offset: 0,
                bytes_per_row: Some(2),
                rows_per_image: Some(1),
            },
            wgpu::Extent3d {
                width: 1,
                height: 1,
                depth_or_array_layers: 1,
            },
        );
        // 16x anisotropy: terrain is the worst case for isotropic mip selection
        // (large planes at grazing angles), and GL33's samplers already use it.
        let ground_sampler = device.create_sampler(&wgpu::SamplerDescriptor {
            label: Some("wgr_terrain_ground_sampler"),
            address_mode_u: wgpu::AddressMode::Repeat,
            address_mode_v: wgpu::AddressMode::Repeat,
            address_mode_w: wgpu::AddressMode::ClampToEdge,
            mag_filter: wgpu::FilterMode::Linear,
            min_filter: wgpu::FilterMode::Linear,
            mipmap_filter: wgpu::MipmapFilterMode::Linear,
            anisotropy_clamp: 16,
            ..Default::default()
        });
        // For clamped transition tiles: edge-extends the tile past its own cell
        // (GL33's ClampU|ClampV) instead of wrapping.
        let ground_clamp_sampler = device.create_sampler(&wgpu::SamplerDescriptor {
            label: Some("wgr_terrain_ground_clamp_sampler"),
            address_mode_u: wgpu::AddressMode::ClampToEdge,
            address_mode_v: wgpu::AddressMode::ClampToEdge,
            address_mode_w: wgpu::AddressMode::ClampToEdge,
            mag_filter: wgpu::FilterMode::Linear,
            min_filter: wgpu::FilterMode::Linear,
            mipmap_filter: wgpu::MipmapFilterMode::Linear,
            anisotropy_clamp: 16,
            ..Default::default()
        });
        let surface_map = create_surface_map(device, 1);
        let group2_bind = make_group2(
            device,
            &group2_layout,
            &ground_views,
            &white_view,
            partially_bound,
            &index_map,
            &detail_view,
            &jitter_map,
            &materials,
            &ground_sampler,
            &ground_clamp_sampler,
            &surface_map,
        );

        let (grid_vbuf, grid_ibuf, grid_index_count) = build_grid(device);

        let instance_cap = 64 * std::mem::size_of::<WgrTerrainNode>() as u64;
        let instance_buf = device.create_buffer(&wgpu::BufferDescriptor {
            label: Some("wgr_terrain_instances"),
            size: instance_cap,
            usage: wgpu::BufferUsages::VERTEX | wgpu::BufferUsages::COPY_DST,
            mapped_at_creation: false,
        });

        let shader = crate::shaders::make_module(
            device,
            composer,
            "wgr_terrain_shader",
            include_str!("terrain.wgsl"),
            "terrain/terrain.wgsl",
        );
        // Override constants baked from the environment (see terrain.wgsl).
        let blend_width = std::env::var("WGR_TERRAIN_BLEND_WIDTH")
            .ok()
            .and_then(|v| v.parse::<f64>().ok())
            .unwrap_or(0.15);
        let skirt_k = std::env::var("WGR_TERRAIN_SKIRT_K")
            .ok()
            .and_then(|v| v.parse::<f64>().ok())
            .unwrap_or(4.0);
        // Strength of the authored terrain composition (WLD-019): the satellite is the
        // colour authority and the decoded surface stack modulates it. ON by default as of
        // 2026-08-12, on the owner's look call across Takistan, Chernarus and Stratis.
        //
        // This cannot touch Operation Flashpoint. OFP worlds carry no authored terrain
        // materials at all -- `_a3TerrainMaterials` is only ever filled by LoadOprwModern --
        // so their `surface_count` is 0 and sample_authored_cell early-returns to the legacy
        // cell path byte for byte, whatever this value is.
        //
        // `WGR_TERRAIN_A3_SURFACES=0` restores the pre-decode look on Arma worlds.
        let a3_surface_blend = std::env::var("WGR_TERRAIN_A3_SURFACES")
            .ok()
            .and_then(|v| v.parse::<f64>().ok())
            .unwrap_or(1.0);
        // MAT-040: authored-surface parallax depth, in the surface's own UV units. Height
        // is `_nopx` red, which only terrain surfaces carry, so this is inert on any
        // material whose normals are `_nohq`.
        let terrain_parallax = std::env::var("WGR_TERRAIN_PARALLAX")
            .ok()
            .and_then(|v| v.parse::<f64>().ok())
            .unwrap_or(0.02);
        // Gloss of wet soil and rain puddles (terrain.wgsl `terrain_wet_shine`):
        // 1 = original, 0 = matte. Default 0.6 tones down the rain look.
        let terrain_wet_shine = std::env::var("WGR_TERRAIN_WET_SHINE")
            .ok()
            .and_then(|v| v.parse::<f64>().ok())
            .filter(|v| v.is_finite())
            .map(|v| v.clamp(0.0, 1.0))
            .unwrap_or(0.6);
        // Authored-detail distance bands (see terrain.wgsl). Two bands, not one: the
        // COLOUR reaches far because the satellite it modulates is ~1 texel per metre and
        // is therefore being magnified over the whole mid field, while the per-surface
        // NORMAL -- one extra fetch per selected slot -- stops much sooner because its
        // micro-shading goes sub-pixel first. Keeping them separate is what holds the far
        // band at satellite + mask + colour instead of letting the fetch count grow with
        // the distance the band covers.
        //
        // A/B from a capture command line:
        //   WGR_TERRAIN_DETAIL_START=25 WGR_TERRAIN_DETAIL_END=120 \
        //   WGR_TERRAIN_DETAIL_NORMAL_START=25 WGR_TERRAIN_DETAIL_NORMAL_END=120
        // is the pre-change behaviour exactly.
        let env_f64 = |name: &str, fallback: f64| {
            std::env::var(name)
                .ok()
                .and_then(|v| v.parse::<f64>().ok())
                .unwrap_or(fallback)
        };
        let detail_fade_start = env_f64("WGR_TERRAIN_DETAIL_START", 600.0);
        // Never let the band invert: a smoothstep with end <= start is a step, which pops.
        let detail_fade_end = env_f64("WGR_TERRAIN_DETAIL_END", 900.0).max(detail_fade_start + 1.0);
        let detail_normal_start = env_f64("WGR_TERRAIN_DETAIL_NORMAL_START", 150.0);
        let detail_normal_end =
            env_f64("WGR_TERRAIN_DETAIL_NORMAL_END", 300.0).max(detail_normal_start + 1.0);
        // Whole-tile normal gain (TerrainSNX Stage14). Arma 3 authors one on every material
        // -- 478 of 478 on Stratis -- and it was parsed, bound and uploaded but never
        // sampled. 0 compiles the fetch out entirely, which is the "before" side of the A/B.
        let tile_normal_strength = env_f64("WGR_TERRAIN_TILE_NORMAL", 1.0).max(0.0);
        // How much of each authored surface's gain is taken from its own measured average
        // (its coarsest mip) instead of the 0.5 the x2 in terrain.wgsl assumes. The
        // assumption is right for OFP's `detail_dx.paa` (alpha mean 0.5085) and wrong for
        // the authored stack (0.105-0.144 on DayZ), where the x2 darkens the ground ~3.5x.
        //
        // DEFAULTS TO 0 -- the shipped behaviour, bit for bit. Flipping it changes the look
        // of every Arma 2 / Arma 3 / DayZ world, so it ships measured and off; make it the
        // default by changing this 0.0 to 1.0 (and the `override` in terrain.wgsl to match).
        let surface_normalise = env_f64("WGR_TERRAIN_SURFACE_NORMALISE", 0.0).clamp(0.0, 1.0);
        let vs_constants = [("skirt_k", skirt_k)];
        // HDR path: the color target is Rgba16Float only when HDR is on (see gfx3d),
        // so it signals linear shading (albedo/sun/fog decode + no clamp).
        let linear = if surface_format == wgpu::TextureFormat::Rgba16Float {
            1.0
        } else {
            0.0
        };
        let fs_constants = [
            ("blend_width", blend_width),
            ("a3_surface_blend", a3_surface_blend),
            ("terrain_parallax", terrain_parallax),
            ("terrain_wet_shine", terrain_wet_shine),
            ("detail_fade_start", detail_fade_start),
            ("detail_fade_end", detail_fade_end),
            ("detail_normal_start", detail_normal_start),
            ("detail_normal_end", detail_normal_end),
            ("tile_normal_strength", tile_normal_strength),
            (
                "cost_stage",
                std::env::var("WGR_TERRAIN_COST_STAGE").ok().and_then(|v| v.parse::<f64>().ok()).unwrap_or(0.0),
            ),
            // PERF (2026-11-07): one lighting term at a time off, profiling only (terrain.wgsl).
            (
                "cost_skip",
                std::env::var("WGR_TERRAIN_COST_SKIP").ok().and_then(|v| v.trim().parse::<u32>().ok()).unwrap_or(0) as f64,
            ),
            ("far_shadow_budget", terrain_far_shadow().0),
            ("far_shadow_tent", terrain_far_shadow().1),
            ("surface_normalise", surface_normalise),
            ("linear", linear),
            // WGR_TERRAIN_MIP_FROM_TILE=1 restores mip selection from the JITTERED tiling UV,
            // whose derivative jumps at every cell boundary and stamps a hard square grid into
            // close, steeply-viewed ground. Default 0 = gradients from the smooth cell position.
            (
                "jitter_scale",
                std::env::var("WGR_TERRAIN_JITTER")
                    .ok()
                    .and_then(|v| v.parse::<f64>().ok())
                    .unwrap_or(1.0)
                    .clamp(0.0, 1.0),
            ),
            // GROUND-PBR-DLSS (2026-11-09): the fraction of the render-scale (DLSS) LOD bias the
            // photographed ground sets keep (terrain.wgsl `gp_dlss_bias`). 0 = none (default: the
            // sub-pixel gravel no longer aliases under the jitter and smears); 1 = the full bias,
            // the behaviour before (WGR_GROUND_PBR_DLSS_BIAS=1).
            (
                "gp_dlss_bias",
                std::env::var("WGR_GROUND_PBR_DLSS_BIAS")
                    .ok()
                    .and_then(|v| v.parse::<f64>().ok())
                    .filter(|v| v.is_finite())
                    .unwrap_or(0.0)
                    .clamp(0.0, 1.0),
            ),
            // GROUND-PBR-PER-KIND (2026-11-10): each Tidewater kind of a pixel takes its own
            // photographed set, not only the last set of the four blended cells -- the retail-
            // coloured 50 m squares beside the photo ground (terrain.wgsl `gp_kind_set`).
            // WGR_GROUND_PBR_PER_KIND=0 = the single-set path before.
            // GROUND-MEADOW (2026-11-17, owner: "the grass ground texture needs a lot more contrast"):
            // strength of the grass kind's meadow variation (terrain.wgsl `gp_meadow_grade`): greener,
            // drier and darker patches at 13 / 47 / 173 m, soil in places, the photo's structure
            // steepened. WGR_GROUND_MEADOW=0 = the grass ground before, exactly; default 1.5 (A/B of 1 and 1.5), 2 = max.
            (
                "gp_meadow",
                std::env::var("WGR_GROUND_MEADOW")
                    .ok()
                    .and_then(|v| v.trim().parse::<f64>().ok())
                    .filter(|v| v.is_finite())
                    .unwrap_or(1.5)
                    .clamp(0.0, 2.0),
            ),
            // EVERON-LOOK (2026-11-21, owner look feedback), each its own A/B switch, default on (terrain.wgsl):
            // the grass ground's desaturation (share 0..1, default 0.3), the bare soil's variation (0..2, default 1),
            // the runway's procedural asphalt wear (0/1, WGR_ROAD_ASPHALT2, which also picks the rebuilt set).
            ("gp_grass_desat", crate::shaders::grass_ground_desat()),
            ("gp_dirt_var", env_f64("WGR_GROUND_DIRT_VAR", 1.0).clamp(0.0, 2.0)),
            ("gp_asphalt2", if std::env::var("WGR_ROAD_ASPHALT2").is_ok_and(|v| v.trim().starts_with('0')) { 0.0 } else { 1.0 }),
            // GROVE-SEASONS: winter straw on the grass ground, autumn leaf litter on the forest floor (OP_GROVE_SEASONS, default on).
            ("gp_season", if crate::forest_vox::grove_seasons_from_env() { 1.0 } else { 0.0 }),
            (
                "gp_per_kind",
                if std::env::var("WGR_GROUND_PBR_PER_KIND").is_ok_and(|v| v.trim() == "0") { 0.0 } else { 1.0 },
            ),
        ];
        // GROUND-FAR-CONTRAST (terrain.wgsl ground_far_contrast): the far patchwork's strength, passed only when
        // WGR_GROUND_FAR_CONTRAST > 0 compiled the override in (shaders::shader_defs).
        let mut fs_constants = fs_constants.to_vec();
        let gfc = crate::shaders::ground_far_contrast_strength();
        if gfc > 0.0 {
            fs_constants.push(("gfc_strength", gfc));
        }
        // A3-GROUND-POM (terrain.wgsl a3_pom_march): relief depth in metres, the fade distance (full depth to
        // 0.8x, none past 1.3x) and the march's step cap; passed only when the define compiled the overrides in.
        if crate::shaders::a3_ground_pom_on() || crate::shaders::arma_ground_pom_on() {
            let env = |name: &str, default: f64, lo: f64, hi: f64| {
                std::env::var(name)
                    .ok()
                    .and_then(|v| v.trim().parse::<f64>().ok())
                    .filter(|v| v.is_finite())
                    .unwrap_or(default)
                    .clamp(lo, hi)
            };
            // each generation's depth is 0 when its own switch is off (ARMA-GROUND-POM: Arma 1 / 2 / DayZ)
            let a3_depth = if crate::shaders::a3_ground_pom_on() { env("WGR_A3_GROUND_POM_DEPTH", 0.25, 0.0, 0.5) } else { 0.0 };
            let arma_depth =
                if crate::shaders::arma_ground_pom_on() { env("WGR_ARMA_GROUND_POM_DEPTH", 0.25, 0.0, 0.5) } else { 0.0 };
            fs_constants.push(("a3_pom_depth", a3_depth));
            fs_constants.push(("arma_pom_depth", arma_depth));
            fs_constants.push(("a3_pom_metres", env("WGR_A3_GROUND_POM_METRES", 20.0, 1.0, 60.0)));
            fs_constants.push(("a3_pom_steps", env("WGR_A3_GROUND_POM_STEPS", 16.0, 6.0, 48.0)));
            // PERF-A3-POM-FAR: WGR_A3_POM_FAR_STRIP=0 keeps the march in the far-only pipeline (as before)
            if std::env::var("WGR_A3_POM_FAR_STRIP").is_ok_and(|v| v.trim() == "0") {
                fs_constants.push(("a3_pom_far_keep", 1.0));
            }
        }
        let rain_flow = rain_flow::RainFlow::new(device);
        let shore_wet = shore_wet::ShoreWet::new(device, queue, rain_flow.view().clone());
        // LAWN: the layer's atlas bakes on a thread (not in tests: they only need the layout and the stub).
        let lawn = crate::lawn::compiled().then(|| crate::lawn::Lawn::new(device, queue, !cfg!(test)));
        let pipeline_layout = device.create_pipeline_layout(&wgpu::PipelineLayoutDescriptor {
            label: Some("wgr_terrain_pipeline_layout"),
            bind_group_layouts: &[
                Some(camera_layout),
                Some(&group1_layout),
                Some(&group2_layout),
                Some(shore_wet.layout()),
                lawn.as_ref().map(|l| l.layout()),
            ],
            immediate_size: 0,
        });
        let pso = std::sync::Arc::new(TerrainPso {
            device: device.clone(),
            layout: pipeline_layout,
            shader,
            vs_constants,
        });
        let a3_live = (crate::shaders::a3_ground_pom_on() || crate::shaders::arma_ground_pom_on())
            .then(|| a3_pom_live_from_env(false));
        let pipe_cfg = TerrainPipeCfg { pso, fs_constants: fs_constants.to_vec(), surface_format, sample_count };
        let lawn_live = lawn.is_some().then(|| lawn_live_from_env(crate::lawn::on_now()));
        let TerrainPipes { wet, dry_pipelines, dents_pipelines, prepass_pipeline, planar_pipeline } =
            build_terrain_pipes(&pipe_cfg, a3_live, lawn_live);

        Terrain {
            lawn,
            group1_layout,
            group2_layout,
            params_ubo,
            snow_buffer,
            snow_deposit_depth: 0.0,
            holes_buffer,
            holes_data: vec![0.0; TERRAIN_HOLES_FLOATS],
            holes_gen: 0,
            params: default_params,
            medium_source: Default::default(),
            heightmap,
            heightmap_view,
            group1_bind,
            have_heightmap: false,
            shadow_mask,
            shadow_mask_view,
            mask_gen: 0,
            skyvis_mask,
            skyvis_view,
            sky_vis_strength,
            sky_vis_floor,
            sky_vis_debug: if std::env::var("WGR_SKY_VIS_DEBUG").is_ok() {
                1.0
            } else {
                0.0
            },
            sky_vis_contrast: env_f32("WGR_SKY_VIS_CONTRAST", 6.5),
            skyvis_opts: skyvis::SkyvisOptions {
                k_azimuths: 12,
                blur_radius: env_f32("WGR_SKY_VIS_BLUR", 1.0).max(0.0) as u32,
                ..skyvis::SkyvisOptions::default()
            },
            skyvis_src: None,
            skyvis_last: None,
            skyvis_job: None,
            canopy: None,
            shadow_sweep_ubo,
            shadow_sweep_layout,
            shadow_sweep_bind,
            shadow_pipeline,
            mask_sampler,
            world_origin: glam::Vec2::ZERO,
            terrain_grid: 1.0,
            max_height: 0.0,
            min_height: 0.0,
            hm_width: 1,
            hm_height: 1,
            mask_width: 1,
            mask_height: 1,
            shadow_scale,
            shadow_max_steps,
            shadow_penumbra,
            shadow_strength_mul: 1.0,
            shadow_horizon_on: true,
            // Force a recompute on the first frame after a heightmap arrives.
            shadow_dirty: true,
            last_sun_dir: glam::Vec3::ZERO,
            ground_views,
            pad_view: white_view,
            partially_bound,
            index_map,
            surface_map,
            detail_view,
            jitter_map,
            materials,
            ground_sampler,
            ground_clamp_sampler,
            group2_bind,
            grid_vbuf,
            grid_ibuf,
            grid_index_count,
            instance_buf,
            instance_cap,
            instance_count: 0,
            wet,
            dry_logged: std::sync::atomic::AtomicU8::new(0),
            dry_pipelines,
            dents_pipelines,
            dents_live: false,
            mud_near_any: false,
            mud_far_any: false,
            nodes_cpu: Vec::new(),
            height_blocks: None,
            prepass_pipeline,
            planar_pipeline,
            pipe_cfg,
            a3_live,
            lawn_live,
            max_dim: device.limits().max_texture_dimension_2d,
            shore_wet,
            rain_flow,
        }
    }

    // Cheap per-frame params refresh (no heightmap re-upload): the coast wet-band fields
    // (sea_level, time, swash, wet_*) animate every frame, and the static fields are re-sent
    // unchanged. Overwrites the whole params UBO.
    pub fn set_params(&mut self, queue: &wgpu::Queue, params: WgrTerrainParams) {
        let mut params = params;
        // VBS1R-THAW: WGR_SNOW_MELT=0 (live) draws the snow as if no thaw had happened; the engine's
        // melt state goes on (the same lever in the engine turns that off too)
        if !crate::tunables::tune_flag("WGR_SNOW_MELT", true) {
            params.snow_melt = 0.0;
            params.snow_slush = 0.0;
            params.snow_meltwater = 0.0;
        }
        queue.write_buffer(&self.params_ubo, 0, bytemuck::bytes_of(&gpu_params(params)));
        self.params = params;
    }

    pub fn set_snow(&mut self, queue: &wgpu::Queue, data: &[f32]) {
        if data.len() == 4 + 512 * 512 && data.iter().all(|v| v.is_finite()) {
            queue.write_buffer(&self.snow_buffer, 0, bytemuck::cast_slice(data));
            self.snow_deposit_depth = data[3].max(0.0);
        }
    }

    pub fn set_mud(&mut self, queue: &wgpu::Queue, data: &[f32]) {
        let accepted = valid_mud_view(data);
        if accepted {
            queue.write_buffer(&self.snow_buffer, (4 + 512 * 512) * 4, bytemuck::cast_slice(data));
            self.mud_near_any = data[4..].iter().any(|v| *v != 0.0);
        }
        static TRACE: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
        if *TRACE.get_or_init(|| std::env::var("WGR_MUD_UPLOAD_TRACE").is_ok_and(|v| v == "1")) {
            let body = data.get(4..).unwrap_or(&[]);
            let min = body.iter().copied().fold(0.0f32, f32::min);
            let max = body.iter().copied().fold(0.0f32, f32::max);
            let nonzero = body.iter().filter(|v| **v != 0.0).count();
            eprintln!("MUD_UPLOAD accepted={accepted} count={} header={:?} nonzero={nonzero} min={min:.4} max={max:.4}",
                data.len(), data.get(..4).unwrap_or(&[]));
        }
    }

    // Standing water in mud ruts [0,1], read by terrain.wgsl mud_water_level().
    pub fn set_mud_water(&mut self, queue: &wgpu::Queue, level: f32) {
        // VBS1R-RUTS: the integer part (0..16) is the soil's dryness in sixteenths (dust ruts, not wet
        // mud), the fraction the water level [0, 0.999] -- one float, the vec4's other three hold CRATER-BOUND.
        let v = if level.is_finite() { level.clamp(0.0, 16.999) } else { 0.0 };
        // (one float: the vec4's other three hold CRATER-BOUND, set_craters)
        queue.write_buffer(&self.snow_buffer, 4 * (4 + 512 * 512) * 4, bytemuck::cast_slice(&[v]));
    }

    pub fn set_mud_far(&mut self, queue: &wgpu::Queue, data: &[f32]) {
        if valid_mud_far_view(data) {
            queue.write_buffer(&self.snow_buffer, 3 * (4 + 512 * 512) * 4, bytemuck::cast_slice(data));
            self.mud_far_any = data[4..].iter().any(|v| *v != 0.0);
        }
    }

    pub fn set_craters(&mut self, queue: &wgpu::Queue, data: &[f32], far: bool) {
        if valid_crater_views(data, far) {
            let offset = CRATER_BASE + if far { 2 * (4 + 512 * 512) } else { 0 };
            queue.write_buffer(&self.snow_buffer, (offset * 4) as u64, bytemuck::cast_slice(data));
            if far {
                // CRATER-BOUND: the circle round everything the far view holds, in the rut-water
                // vec4's last three floats (terrain.wgsl crater_near)
                let bound = crater_bound(data);
                queue.write_buffer(&self.snow_buffer, ((4 * (4 + 512 * 512) + 1) * 4) as u64, bytemuck::cast_slice(&bound));
            }
        }
    }

    pub fn set_snow_marks(&mut self, queue: &wgpu::Queue, data: &[f32]) {
        if valid_snow_marks(data) {
            queue.write_buffer(&self.snow_buffer, (SNOW_MARKS_BASE * 4) as u64, bytemuck::cast_slice(data));
        }
    }

    // FOOTPRINT-POM: the prints and tracks near the camera (the whole section; count 0 clears it).
    pub fn set_ground_dents(&mut self, queue: &wgpu::Queue, data: &[f32]) {
        let accepted = valid_ground_dents(data);
        if accepted {
            queue.write_buffer(&self.snow_buffer, (GROUND_DENTS_BASE * 4) as u64, bytemuck::cast_slice(data));
            self.dents_live = data[0] > 0.5;
        }
        // WGR_GROUND_DENTS_TRACE=1: one stderr line per change of the packed count (the capture's
        // marker for the on/off windows, on the GPU_TRACE clock)
        static TRACE: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
        if *TRACE.get_or_init(|| std::env::var("WGR_GROUND_DENTS_TRACE").is_ok_and(|v| v == "1")) {
            static LAST: std::sync::atomic::AtomicI64 = std::sync::atomic::AtomicI64::new(-1);
            let count = if accepted { data[0] as i64 } else { -2 };
            if LAST.swap(count, std::sync::atomic::Ordering::Relaxed) != count {
                eprintln!("GROUND_DENTS t={:.0} count={count}", crate::upload_stats::clock_ms());
            }
        }
    }

    pub fn snow_surface_params(&self) -> [f32; 4] {
        snow_surface_params(self.snow_deposit_depth, self.params.snowline_height,
            self.params.snowline_range, self.params.snowline_depth)
    }

    pub fn set_sand(&mut self, queue: &wgpu::Queue, data: &[f32]) {
        let accepted = valid_sand_view(data);
        if accepted {
            queue.write_buffer(&self.snow_buffer, 2 * (4 + 512 * 512) * 4, bytemuck::cast_slice(data));
        }
        static TRACE: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
        if *TRACE.get_or_init(|| std::env::var("WGR_SAND_UPLOAD_TRACE").is_ok_and(|v| v == "1")) {
            let (hash, negative, positive, minimum, maximum) = sand_upload_receipt(data);
            let header = data.get(..4).unwrap_or(&[]);
            // accepted/write is not a GPU completion receipt. Exact hashes pair
            // this renderer-owned admission with the queued C++ source window.
            eprintln!("SAND_UPLOAD_RECEIVED accepted={accepted} count={} header={header:?} negative={negative} positive={positive} min={minimum:.8} max={maximum:.8} hash={hash:016x} byteOffset={} bufferBytes={}",
                data.len(), 2 * (4 + 512 * 512) * 4, self.snow_buffer.size());
        }
    }

    pub fn snow_buffer(&self) -> &wgpu::Buffer {
        &self.snow_buffer
    }

    pub fn ground_weather_params(&self) -> [f32; 4] {
        ground_weather_params(self.params._pad1, self.params._pad2,
            self.params.sea_level, self.params.time)
    }

    /// Existing sky-visibility source, borrowed only for an explicit Tidewater activation.
    pub fn shore_height_source(&self) -> Option<(&[f32], WgrTerrainParams)> {
        let source = self.skyvis_src.as_ref()?;
        let mut params = self.params;
        params.hm_width = source.w;
        params.hm_height = source.h;
        params.terrain_grid = source.terrain_grid;
        Some((&source.heights, params))
    }

    /// Sinkhole W1: the terrain hole edges for this frame, `edges` = n float4 records: XZ edges {nx, nz, d, last} and optional {0,0,ceilingY,2}
    /// (Landscape::TerrainHoleDrawEdges). At most TERRAIN_HOLES_MAX_EDGES records are kept; an empty slice clears them.
    /// Writes only when the set changed, so a world without holes costs one comparison per frame.
    pub fn set_holes(&mut self, queue: &wgpu::Queue, edges: &[f32]) {
        let n = (edges.len() / 4).min(TERRAIN_HOLES_MAX_EDGES);
        let mut data = vec![0.0f32; TERRAIN_HOLES_FLOATS];
        if edges[..n * 4].iter().all(|v| v.is_finite()) {
            data[0] = n as f32;
            data[4..4 + n * 4].copy_from_slice(&edges[..n * 4]);
        }
        data[1] = cave_gtao_lane();
        // the zones are set apart (set_cave_zones): keep them
        data[TERRAIN_HOLES_ZONES_AT..].copy_from_slice(&self.holes_data[TERRAIN_HOLES_ZONES_AT..]);
        if data != self.holes_data {
            queue.write_buffer(&self.holes_buffer, 0, bytemuck::cast_slice(&data));
            self.holes_data = data;
            self.holes_gen += 1;
        }
    }

    /// (WASSER-ZONEN) The dry zones for the sky visibility (conform.wgsl `cave_zone_dark`), from the
    /// water producer's zone lanes (water_tw `zone_lanes`: invalid slots already zeroed). Inside a sealed
    /// zone a point is a closed room: no sun, no sky, no sky reflection -- the room under the sea stops
    /// mirroring the sky. Flooded zones are never sent. `WGR_ZONE_SKY=0` turns it off (the look before).
    pub fn set_cave_zones(&mut self, queue: &wgpu::Queue, lanes: &[[f32; 4]; CAVE_ZONE_LANES]) {
        static OFF: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
        let off = *OFF.get_or_init(|| std::env::var("WGR_ZONE_SKY").as_deref() == Ok("0"));
        let mut changed = false;
        for (i, lane) in lanes.iter().enumerate() {
            for (k, v) in lane.iter().enumerate() {
                let v = if off { 0.0 } else { *v };
                let slot = &mut self.holes_data[TERRAIN_HOLES_ZONES_AT + i * 4 + k];
                if *slot != v {
                    *slot = v;
                    changed = true;
                }
            }
        }
        if changed {
            queue.write_buffer(&self.holes_buffer, 0, bytemuck::cast_slice(&self.holes_data));
            self.holes_gen += 1;
        }
    }

    pub fn holes_buffer(&self) -> &wgpu::Buffer {
        &self.holes_buffer
    }

    pub fn holes_data(&self) -> &[f32] {
        &self.holes_data
    }

    pub fn holes_gen(&self) -> u64 {
        self.holes_gen
    }

    pub fn set_heightmap(
        &mut self,
        device: &wgpu::Device,
        queue: &wgpu::Queue,
        heights: &[f32],
        params: WgrTerrainParams,
    ) {
        self.params = params;
        let (w, h) = (params.hm_width, params.hm_height);
        self.medium_source.begin_height(&params,w>0 && h>0 && w<=self.max_dim && h<=self.max_dim
            && heights.len()>=(w as usize*h as usize));
        if w == 0 || h == 0 || w > self.max_dim || h > self.max_dim {
            return;
        }
        if heights.len() < (w as usize * h as usize) {
            return;
        }

        let reuse_height = terrain_resource_reuse() && self.have_heightmap
            && same_texture_size((self.hm_width, self.hm_height), (w, h));
        let (heightmap, view) = if reuse_height {
            (self.heightmap.clone(), self.heightmap_view.clone())
        } else {
            create_heightmap(device, w, h)
        };
        queue.write_texture(
            texel_copy(&heightmap),
            bytemuck::cast_slice(&heights[..(w as usize * h as usize)]),
            wgpu::TexelCopyBufferLayout {
                offset: 0,
                bytes_per_row: Some(w * 4),
                rows_per_image: Some(h),
            },
            wgpu::Extent3d {
                width: w,
                height: h,
                depth_or_array_layers: 1,
            },
        );
        queue.write_buffer(&self.params_ubo, 0, bytemuck::bytes_of(&gpu_params(params)));

        // Keep same-size allocations through terrain edits. Queue ordering preserves
        // earlier frames; content generations and shadow recomputation still advance.
        let (mask_w, mask_h) = shadow_mask_dims(w, h, self.shadow_scale, self.max_dim);
        let reuse_shadow = terrain_resource_reuse() && self.have_heightmap
            && same_texture_size((self.mask_width, self.mask_height), (mask_w, mask_h));
        let (shadow_mask, mask_view) = if reuse_shadow {
            (self.shadow_mask.clone(), self.shadow_mask_view.clone())
        } else {
            let mask = create_shadow_mask(device, mask_w, mask_h);
            let view = mask.create_view(&wgpu::TextureViewDescriptor::default());
            (mask, view)
        };
        eprintln!("terrain upload: {w}x{h} height_reused={reuse_height} shadow_reused={reuse_shadow}");
        self.group1_bind = make_group1(
            device,
            &self.group1_layout,
            &self.params_ubo,
            &view,
            &mask_view,
            &self.mask_sampler,
            &self.snow_buffer,
            &self.holes_buffer,
        );
        self.shadow_sweep_bind = make_sweep_bind(
            device,
            &self.shadow_sweep_layout,
            &self.shadow_sweep_ubo,
            &view,
            &mask_view,
        );
        self.shadow_mask = shadow_mask;
        self.shadow_mask_view = mask_view;
        self.heightmap_view = view;
        self.mask_gen += 1;

        // Sky-visibility (sky-view factor): retain the source heightfield and (re)compute the coarse
        // AO grid from it. Sun-independent, so this is the only place it is produced from a new
        // heightmap. Phase A recomputes on every heightmap upload (including fractal subdivision) and
        // runs synchronously; Phase B adds the base-map-only gate + disk cache (plan Â§3/Â§4a).
        let previous_skyvis = self.skyvis_src.take();
        self.skyvis_src = Some(SkyvisSrc {
            heights: heights[..(w as usize * h as usize)].to_vec(),
            raw_visibility: Vec::new(),
            w,
            h,
            terrain_grid: params.terrain_grid,
        });
        // Whole world patches (sea_level -12000, TerrainWgpu applyPatch) scan off the main thread; a map's one
        // heightmap at world load keeps the synchronous scan, so its first frame has it.
        let earth_patch = params.sea_level <= -11999.0;
        self.rebuild_skyvis(device, queue, previous_skyvis.as_ref(), earth_patch);
        self.world_origin = params.world_origin;
        self.terrain_grid = params.terrain_grid;
        // Tallest terrain point: lets the march stop once the ray climbs above all
        // possible occluders (the auto-adapting range in terrain_shadow.wgsl).
        (self.min_height,self.max_height) = heights[..(w as usize * h as usize)]
            .iter().copied().fold((f32::MAX,f32::MIN),|(lo,hi),h|(lo.min(h),hi.max(h)));
        self.height_blocks = (params.terrain_grid > 0.0).then(|| {
            std::sync::Arc::new(HeightBlocks::build(&heights[..(w as usize * h as usize)], w, h,
                params.world_origin, params.terrain_grid))
        });
        self.hm_width = w;
        self.hm_height = h;
        self.mask_width = mask_w;
        self.mask_height = mask_h;
        self.shadow_dirty = true;
        self.heightmap = heightmap;
        self.have_heightmap = true;
    }

    // Amortized sun-shadow sweep: ray-march the heightfield toward the sun once
    // per texel into the mask, recomputing only when the heightmap changed or the
    // sun moved past SUN_MOVE_COS. `sun_to_light` is the (unit) surface-to-light
    // direction â€” the negation of frame.sun_dir_world. Records a compute pass into
    // the frame encoder before the render segments sample the mask.
    pub fn native_height_bounds(&self) -> [f32;2] { [self.min_height,self.max_height] }

    pub fn render_shadow_mask(
        &mut self,
        queue: &wgpu::Queue,
        encoder: &mut wgpu::CommandEncoder,
        sun_to_light: glam::Vec3,
    ) {
        if !self.have_heightmap {
            return;
        }
        let moved = self.last_sun_dir.dot(sun_to_light) < SUN_MOVE_COS;
        // VBS1R-HORIZON-SHADOW (VBS1 Remastered cb95513, "terrain horizon map: ridges shade valleys at low
        // sun"): ours had it already -- this mask, kilometres past the cascades. WGR_HORIZON_SHADOW=0 (live,
        // triRenderTune) sweeps it at strength 0 for an A/B; default on, as it always was.
        let horizon = crate::tunables::tune_flag("WGR_HORIZON_SHADOW", true);
        if horizon != self.shadow_horizon_on {
            self.shadow_horizon_on = horizon;
            self.shadow_dirty = true;
        }
        if !self.shadow_dirty && !moved {
            return;
        }

        let sweep = ShadowSweep {
            world_origin: self.world_origin,
            terrain_grid: self.terrain_grid,
            penumbra: self.shadow_penumbra,
            inv_scale: glam::Vec2::new(
                self.hm_width as f32 / self.mask_width as f32,
                self.hm_height as f32 / self.mask_height as f32,
            ),
            hm_width: self.hm_width,
            hm_height: self.hm_height,
            mask_width: self.mask_width,
            mask_height: self.mask_height,
            max_steps: self.shadow_max_steps,
            strength: if self.shadow_horizon_on { self.shadow_strength_mul } else { 0.0 },
            sun_dir: sun_to_light.extend(self.max_height),
        };
        queue.write_buffer(&self.shadow_sweep_ubo, 0, bytemuck::bytes_of(&sweep));

        // Marker pushed here (not around the call site) so it only appears on frames
        // the amortized sweep actually records â€” see the caller in lib.rs.
        encoder.push_debug_group("wgr_terrain_shadow_mask");
        let mut cp = encoder.begin_compute_pass(&wgpu::ComputePassDescriptor {
            label: Some("wgr_terrain_shadow_sweep"),
            timestamp_writes: None,
        });
        cp.set_pipeline(&self.shadow_pipeline);
        cp.set_bind_group(0, &self.shadow_sweep_bind, &[]);
        cp.dispatch_workgroups(self.mask_width.div_ceil(8), self.mask_height.div_ceil(8), 1);
        drop(cp);
        encoder.pop_debug_group();

        self.shadow_dirty = false;
        self.last_sun_dir = sun_to_light;
    }

    // Live-tune the sun-shadow sweep (debug overlay). Strength/steps/penumbra feed
    // the sweep uniform; changing the mask scale reallocates the mask (and the binds
    // that view it). Any change marks the sweep dirty so it recomputes next frame.
    pub fn set_sun_shadow_params(
        &mut self,
        device: &wgpu::Device,
        strength: f32,
        scale: u32,
        max_steps: u32,
        penumbra_deg: f32,
    ) {
        self.shadow_strength_mul = strength.max(0.0);
        self.shadow_max_steps = max_steps.max(1);
        self.shadow_penumbra = penumbra_deg.max(0.0).to_radians();

        let scale = scale.max(1);
        if scale != self.shadow_scale {
            self.shadow_scale = scale;
            if self.have_heightmap {
                let (mw, mh) = shadow_mask_dims(self.hm_width, self.hm_height, scale, self.max_dim);
                let hview = self
                    .heightmap
                    .create_view(&wgpu::TextureViewDescriptor::default());
                let mask = create_shadow_mask(device, mw, mh);
                let mview = mask.create_view(&wgpu::TextureViewDescriptor::default());
                self.group1_bind = make_group1(
                    device,
                    &self.group1_layout,
                    &self.params_ubo,
                    &hview,
                    &mview,
                    &self.mask_sampler,
                    &self.snow_buffer,
                    &self.holes_buffer,
                );
                self.shadow_sweep_bind = make_sweep_bind(
                    device,
                    &self.shadow_sweep_layout,
                    &self.shadow_sweep_ubo,
                    &hview,
                    &mview,
                );
                self.shadow_mask = mask;
                self.shadow_mask_view = mview;
                self.mask_gen += 1;
                self.mask_width = mw;
                self.mask_height = mh;
            }
        }
        self.shadow_dirty = true;
    }

    // Shared-group(0) accessors: the mask view + world->UV mapping + a generation
    // that bumps on realloc, so the camera bind group (which lends this mask to lit
    // meshes) rebuilds only when the texture actually moved.
    pub fn shadow_mask_view(&self) -> wgpu::TextureView {
        self.shadow_mask_view.clone()
    }

    pub fn shadow_gen(&self) -> u64 {
        self.mask_gen
    }

    pub fn shadow_mapping(&self) -> TerrainShadowMap {
        TerrainShadowMap {
            origin: self.world_origin,
            inv_span: glam::Vec2::new(
                1.0 / (self.terrain_grid * self.hm_width as f32),
                1.0 / (self.terrain_grid * self.hm_height as f32),
            ),
            half_texel: glam::Vec2::new(
                0.5 / self.mask_width as f32,
                0.5 / self.mask_height as f32,
            ),
            enabled: if self.have_heightmap { 1.0 } else { 0.0 },
            sky_vis_strength: self.sky_vis_strength,
            sky_vis_floor: self.sky_vis_floor,
            sky_vis_debug: self.sky_vis_debug,
            sky_vis_contrast: self.sky_vis_contrast,
            _pad2: wet_soil_debug_mode(self.params._pad3),
            // Filled by the caller from the Sky pass, which owns the map and its snapping. The
            // terrain has no way to know where the cloud map was placed this frame.
            cloud_shadow: glam::Vec4::new(0.0, 0.0, 1.0, 0.0),
        }
    }

    // Sky-visibility mask view, lent to the shared frame group(0) at binding 10 so all three
    // consumers modulate ambient by it. Reuses mask_gen (recreated in the same set_heightmap call
    // that bumps it) as the rebuild gate.
    pub fn skyvis_view(&self) -> wgpu::TextureView {
        self.skyvis_view.clone()
    }

    // Re-run the sky-view scan from the retained source heightfield with the current options and
    // upload the fresh mask. No-op before any heightmap has loaded. Bumps mask_gen so the shared
    // camera bind group (gfx3d ensure()) rebinds to the NEW skyvis view â€” without this, a live
    // radius/downsample re-scan produces a texture nothing samples (the bind keeps the old view).
    fn rebuild_skyvis(
        &mut self,
        device: &wgpu::Device,
        queue: &wgpu::Queue,
        previous: Option<&SkyvisSrc>,
        asynchronous: bool,
    ) {
        let Some(src) = &mut self.skyvis_src else {
            return;
        };
        let previous = previous
            .filter(|old| old.w == src.w && old.h == src.h && old.terrain_grid == src.terrain_grid);
        if asynchronous {
            // The newest patch's scan replaces any still running (its result is dropped when it ends).
            let heights = src.heights.clone();
            let (w, h, grid, opts) = (src.w, src.h, src.terrain_grid, self.skyvis_opts);
            let old = previous
                .filter(|old| old.raw_visibility.len() > 0)
                .map(|old| (old.heights.clone(), old.raw_visibility.clone()));
            self.skyvis_job = std::thread::Builder::new()
                .name("wgr-skyvis".into())
                .spawn(move || {
                    skyvis::compute_cached(&heights, w, h, grid, opts,
                        old.as_ref().map(|(hh, rv)| (hh.as_slice(), rv.as_slice())))
                })
                .ok();
            if self.skyvis_job.is_some() {
                return;
            }
        }
        let t_sv = std::time::Instant::now();
        let (sv_w, sv_h, raw, sv) = skyvis::compute_cached(
            &src.heights,
            src.w,
            src.h,
            src.terrain_grid,
            self.skyvis_opts,
            previous.map(|old| (old.heights.as_slice(), old.raw_visibility.as_slice())),
        );
        src.raw_visibility = raw;
        eprintln!("[wgr] terrain sky visibility: {sv_w}x{sv_h} in {:.0} ms", t_sv.elapsed().as_secs_f64() * 1000.0);
        self.skyvis_last = Some((sv_w, sv_h, sv));
        self.upload_skyvis(device, queue);
    }

    /// Whole world: a finished off-thread sky-view scan (rebuild_skyvis) into the texture. Every frame.
    pub fn poll_skyvis(&mut self, device: &wgpu::Device, queue: &wgpu::Queue) {
        if !self.skyvis_job.as_ref().is_some_and(|job| job.is_finished()) {
            return;
        }
        let Some(job) = self.skyvis_job.take() else { return };
        let Ok((sv_w, sv_h, raw, sv)) = job.join() else { return };
        if let Some(src) = &mut self.skyvis_src {
            src.raw_visibility = raw;
        }
        self.skyvis_last = Some((sv_w, sv_h, sv));
        self.upload_skyvis(device, queue);
    }

    // Compose the shared sky-visibility texture: R = the terrain sky-view factor, G = canopy top
    // height (absolute metres), B = canopy coverage [0,1]. At the canopy grid's resolution when one
    // is set (the sky-view grid is coarse and is resampled bilinearly), else at the sky-view grid's.
    fn upload_skyvis(&mut self, device: &wgpu::Device, queue: &wgpu::Queue) {
        let Some((sv_w, sv_h, sv)) = &self.skyvis_last else {
            return;
        };
        let (w, h, texels) = compose_skyvis_texels(*sv_w, *sv_h, sv, self.canopy.as_ref());
        if terrain_resource_reuse() && same_texture_size((self.skyvis_mask.width(), self.skyvis_mask.height()), (w, h)) {
            queue.write_texture(
                texel_copy(&self.skyvis_mask),
                bytemuck::cast_slice(&texels),
                wgpu::TexelCopyBufferLayout { offset: 0, bytes_per_row: Some(w * 8), rows_per_image: Some(h) },
                wgpu::Extent3d { width: w, height: h, depth_or_array_layers: 1 },
            );
        } else {
            let (skyvis_mask, skyvis_view) = create_skyvis(device, queue, w, h, &texels);
            self.skyvis_mask = skyvis_mask;
            self.skyvis_view = skyvis_view;
        }
        self.mask_gen += 1;
    }

    /// Canopy occlusion: an `n` x `n` grid over the sky-view map's world span, row-major (z, x):
    /// the highest canopy top (absolute metres) and the canopy coverage [0,1] in each cell. Ambient
    /// sky light is reduced for points below the local canopy top (frame.wgsl canopy_sky_ao).
    /// `n` 0 clears it.
    /// PERF-CANOPY-CPU-BAND: `set_canopy` with the caller's word that only rows z0..=z1 differ from
    /// the grid it handed over before (the C++ canopy worker diffs on its own thread). The same
    /// band write as set_canopy's own diff path, without the 2.5-4.4 ms diff on the render thread;
    /// anything this side cannot take on trust (no retained grid of that size, the band path off,
    /// a band out of range) goes through `set_canopy`.
    pub fn set_canopy_band(&mut self, device: &wgpu::Device, queue: &wgpu::Queue, n: u32, z0: u32, z1: u32,
                           top: &[f32], cover: &[f32]) {
        let cells = (n as usize) * (n as usize);
        let usable = n != 0 && z0 <= z1 && z1 < n && top.len() >= cells && cover.len() >= cells
            && canopy_band_enabled()
            && same_texture_size((self.skyvis_mask.width(), self.skyvis_mask.height()), (n, n))
            && self.skyvis_last.is_some()
            && matches!(&self.canopy, Some((old_n, _, _)) if *old_n == n);
        if !usable {
            self.set_canopy(device, queue, n, top, cover);
            return;
        }
        self.apply_canopy_band(queue, n, &top[..cells], &cover[..cells], z0, z1);
    }

    /// Copy rows z0..=z1 of the new grid into the retained one, recompose that band of the
    /// sky-view texture and write it in place (same texture, so nothing that binds it rebuilds).
    fn apply_canopy_band(&mut self, queue: &wgpu::Queue, n: u32, top: &[f32], cover: &[f32], z0: u32, z1: u32) {
        let Some((sv_w, sv_h, sv)) = &self.skyvis_last else { return };
        let (sv_w, sv_h) = (*sv_w, *sv_h);
        // Only the band changed: copy those rows into the retained grid in place
        // rather than cloning both 16 MB arrays.
        let band = (z0 as usize * n as usize)..((z1 as usize + 1) * n as usize);
        let mut next = self.canopy.take().expect("checked by the callers");
        next.1[band.clone()].copy_from_slice(&top[band.clone()]);
        next.2[band.clone()].copy_from_slice(&cover[band]);
        // The blurred coverage of a row reads CANOPY_BLUR_CELLS rows either side, so the rows
        // around a changed band change too.
        let z0 = z0.saturating_sub(CANOPY_BLUR_CELLS);
        let z1 = (z1 + CANOPY_BLUR_CELLS).min(n - 1);
        let texels = compose_skyvis_rows(sv_w, sv_h, sv, Some(&next), n, n, z0..z1 + 1,
                                         skyvis_compose_threads());
        let mut copy = texel_copy(&self.skyvis_mask);
        copy.origin = wgpu::Origin3d { x: 0, y: z0, z: 0 };
        queue.write_texture(
            copy,
            bytemuck::cast_slice(&texels),
            wgpu::TexelCopyBufferLayout { offset: 0, bytes_per_row: Some(n * 8), rows_per_image: Some(z1 - z0 + 1) },
            wgpu::Extent3d { width: n, height: z1 - z0 + 1, depth_or_array_layers: 1 },
        );
        self.canopy = Some(next);
    }

    pub fn set_canopy(&mut self, device: &wgpu::Device, queue: &wgpu::Queue, n: u32, top: &[f32], cover: &[f32]) {
        let cells = (n as usize) * (n as usize);
        let valid = n != 0 && top.len() >= cells && cover.len() >= cells;
        // PERF-CANOPY-BAND: streaming trees in and out re-sends the whole n x n grid (2048^2 on
        // Everon) every ~1.5 s of travel, and this recomposed and re-uploaded the whole sky-view
        // texture (32 MB) on the render thread each time -- 20-56 ms worker frames, felt as
        // stutter while moving. A change from streaming is local, so when the grid keeps its size
        // and the texture is updated in place, only the band of rows that differs is recomposed
        // and written. The texture object is the same, so no bind group (and no consumer keyed
        // on mask_gen, layered fog's cache included) needs to rebuild. Texel for texel what the
        // full path writes. WGR_CANOPY_BAND=0 always uploads the whole map.
        if valid && canopy_band_enabled()
            && same_texture_size((self.skyvis_mask.width(), self.skyvis_mask.height()), (n, n))
        {
            if let (Some((old_n, old_top, old_cover)), Some((sv_w, sv_h, sv))) = (&self.canopy, &self.skyvis_last) {
                if *old_n == n {
                    let (top, cover) = (&top[..cells], &cover[..cells]);
                    let t0 = std::time::Instant::now();
                    let Some((z0, z1)) = canopy_dirty_rows(n, (old_top, old_cover), (top, cover)) else {
                        return; // identical: nothing to recompose or upload
                    };
                    {
                        static N: std::sync::atomic::AtomicU32 = std::sync::atomic::AtomicU32::new(0);
                        if N.fetch_add(1, std::sync::atomic::Ordering::Relaxed) % 8 == 0 {
                            eprintln!("[wgr] terrain canopy band: rows {z0}..={z1} of {n} (diff {:.1} ms)",
                                t0.elapsed().as_secs_f64() * 1000.0);
                        }
                    }
                    let _ = (sv_w, sv_h, sv);
                    self.apply_canopy_band(queue, n, top, cover, z0, z1);
                    return;
                }
            }
        }
        eprintln!("[wgr] terrain canopy: full upload (n {n}, valid {valid}, band {}, reuse {}, tex {}x{})",
            canopy_band_enabled(), terrain_resource_reuse(), self.skyvis_mask.width(), self.skyvis_mask.height());
        self.canopy = if valid {
            Some((n, top[..cells].to_vec(), cover[..cells].to_vec()))
        } else {
            None
        };
        self.upload_skyvis(device, queue);
    }

    // Live sky-visibility tuning from the ImGui shadow tab (via wgr_terrain_set_sky_visibility).
    // strength/floor/contrast/debug are cheap (uniform values, applied next frame via
    // shadow_mapping()). The scan options (radius/K/downsample) only re-run the CPU scan when they
    // actually change, so idle frames cost nothing; a change recomputes synchronously.
    #[allow(clippy::too_many_arguments)]
    pub fn set_sky_visibility(
        &mut self,
        device: &wgpu::Device,
        queue: &wgpu::Queue,
        strength: f32,
        contrast: f32,
        floor: f32,
        radius_m: f32,
        k_azimuths: u32,
        downsample: u32,
        debug: bool,
    ) {
        self.sky_vis_strength = strength;
        self.sky_vis_floor = floor;
        self.sky_vis_contrast = contrast.max(0.01);
        self.sky_vis_debug = if debug { 1.0 } else { 0.0 };
        let k = k_azimuths.max(1);
        let ds = downsample.max(1);
        let opts_changed = (self.skyvis_opts.radius_m - radius_m).abs() > 1e-3
            || self.skyvis_opts.k_azimuths != k
            || self.skyvis_opts.downsample != ds;
        if opts_changed {
            self.skyvis_opts.radius_m = radius_m;
            self.skyvis_opts.k_azimuths = k;
            self.skyvis_opts.downsample = ds;
            self.rebuild_skyvis(device, queue, None, false);
        }
    }

    // Mesh-conform (vegetation) accessors: the heightmap view + its sampling params,
    // lent to the mesh conform bind group so object vertex shaders sample SurfaceY.
    // Reuses mask_gen (heightmap + mask realloc together) as the rebuild gate.
    pub fn heightmap_view(&self) -> wgpu::TextureView {
        self.heightmap_view.clone()
    }

    pub fn heightmap_gen(&self) -> u64 {
        self.mask_gen
    }

    pub fn conform_params(&self) -> TerrainConformParams {
        // WLD-023(c). The CDLOD selector lives on the C++ side (TerrainWgpu::BuildQuadtree ->
        // ComputeCdlodRanges, CdlodMorphBand in World/Terrain/TerrainCdlod.hpp) and its three
        // inputs are process env vars, so the Rust side reads THE SAME VARIABLES rather than
        // inventing a second control. The defaults below are copied from TerrainWgpu.cpp:219-221
        // and must be kept in step with them; a divergence here does not fail, it silently
        // conforms decals to a lattice the terrain does not draw.
        //
        // ranges[0] = leafSize * baseMult and leafSize = TerrainGridN * terrain_grid
        // (TerrainCdlod.hpp BuildCdlodTree), with TerrainGridN == GRID_N == 32 here.
        //
        // Read ONCE: conform_params() runs every frame (lib.rs) and std::env::var takes a
        // process-wide lock on Windows -- the same cost DrawSectionTL already had to cache away
        // (EngineWgpu.cpp:2382-2385). The answer cannot change during a run.
        let (base_mult, ratio, morph, mode) = *CONFORM_CDLOD_ENV.get_or_init(|| {
            let f = |name: &str, fallback: f32| {
                std::env::var(name)
                    .ok()
                    .and_then(|v| v.parse::<f32>().ok())
                    .filter(|v| v.is_finite())
                    .unwrap_or(fallback)
            };
            // Default OFF: turning this on changes where every road/decal vertex sits on every
            // world, and the previous behaviour is the shipped one. WGR_CONFORM_RASTER=1 enables.
            let on = std::env::var("WGR_CONFORM_RASTER")
                .map(|v| !v.is_empty() && v != "0")
                .unwrap_or(false);
            (
                f("WGR_TERRAIN_LOD_BASE", 4.0),
                f("WGR_TERRAIN_LOD_RATIO", 2.0).max(1.001),
                f("WGR_TERRAIN_MORPH", 0.50).clamp(0.05, 1.0),
                if on { 1.0f32 } else { 0.0f32 },
            )
        });
        TerrainConformParams {
            origin: self.world_origin,
            terrain_grid: self.terrain_grid,
            enabled: if self.have_heightmap { 1.0 } else { 0.0 },
            hm_width: self.hm_width,
            hm_height: self.hm_height,
            // TERRAIN-SMOOTH splits the leaf 2^subdiv times (TerrainWgpu::BuildQuadtree)
            cdlod_base: GRID_N as f32 * self.terrain_grid * base_mult
                / if smooth::settings().enabled { (1u32 << smooth::settings().subdiv) as f32 } else { 1.0 },
            cdlod_ratio: ratio,
            cdlod_morph: morph,
            cdlod_mode: mode,
            smooth_w: smooth::world_weight(self.params.land_grid, self.terrain_grid),
            land_grid: self.params.land_grid,
        }
    }

    pub fn set_rain_water_medium_source(&mut self,source:crate::ffi::WgrRainWaterSourceKey) {
        self.medium_source.set_source(source);
    }
    pub(crate) fn rain_water_medium_resources(&self)->crate::rain_water_medium::Resources<'_> {
        crate::rain_water_medium::Resources {params:&self.params_ubo,indices:&self.index_map,
            materials:&self.materials,revision:self.medium_source.revision(),control:self.medium_source.control()}
    }

    pub fn params(&self) -> WgrTerrainParams {
        self.params
    }

    pub fn has_heightmap(&self) -> bool {
        self.have_heightmap
    }

    // Ground layers as views into the shared texture registry (missing handles
    // already resolved to the white fallback by the caller). Truncated to the
    // binding_array capacity; the index-map upload clamps cell indices to match.
    pub fn set_ground_layers(&mut self, device: &wgpu::Device, mut views: Vec<wgpu::TextureView>) {
        views.truncate(TERRAIN_MAX_GROUND_LAYERS as usize);
        if views.is_empty() {
            views.push(self.pad_view.clone());
        }
        self.ground_views = views;
        self.rebuild_group2(device);
    }

    pub fn set_index_map(
        &mut self,
        device: &wgpu::Device,
        queue: &wgpu::Queue,
        width: u32,
        height: u32,
        indices: &[u16],
    ) {
        self.medium_source.replace_index(width,height,width>0 && height>0 && width<=self.max_dim && height<=self.max_dim
            && indices.len()>=(width as usize*height as usize));
        if width == 0 || height == 0 || width > self.max_dim || height > self.max_dim {
            return;
        }
        if indices.len() < width as usize * height as usize {
            return;
        }
        let index_map = create_index_map(device, width, height);
        queue.write_texture(
            texel_copy(&index_map),
            bytemuck::cast_slice(&indices[..width as usize * height as usize]),
            wgpu::TexelCopyBufferLayout {
                offset: 0,
                bytes_per_row: Some(width * 2),
                rows_per_image: Some(height),
            },
            wgpu::Extent3d {
                width,
                height,
                depth_or_array_layers: 1,
            },
        );
        self.index_map = index_map;
        self.rebuild_group2(device);
    }

    /// RFG-PBR: a native Reforger world's surface map, `edge` x `edge` palette indices (u8) over the
    /// whole land; the terrain shader blends it instead of the one-sample-per-land-cell index when
    /// the params' `surface_grid` (metres per texel) is above zero. Empty data clears it.
    pub fn set_surface_map(&mut self, device: &wgpu::Device, queue: &wgpu::Queue, edge: u32, data: &[u8]) {
        if edge == 0 || edge > self.max_dim || data.len() < (edge as usize) * (edge as usize) {
            self.surface_map = create_surface_map(device, 1);
            self.rebuild_group2(device);
            return;
        }
        let map = create_surface_map(device, edge);
        queue.write_texture(
            texel_copy(&map),
            &data[..(edge as usize) * (edge as usize)],
            wgpu::TexelCopyBufferLayout { offset: 0, bytes_per_row: Some(edge), rows_per_image: Some(edge) },
            wgpu::Extent3d { width: edge, height: edge, depth_or_array_layers: 1 },
        );
        self.surface_map = map;
        self.rebuild_group2(device);
    }

    /// OFP-PERF-REGRESS / LAWN-FOLD: build the colour pipeline set again for the current a3_live / lawn_live.
    fn rebuild_pipes(&mut self) {
        let pipes = build_terrain_pipes(&self.pipe_cfg, self.a3_live, self.lawn_live);
        pipes.wet.start("wgr-terrain-wet-pso");
        pipes.planar_pipeline.start("wgr-terrain-planar-pso");
        self.wet = pipes.wet;
        self.dry_pipelines = pipes.dry_pipelines;
        self.dents_pipelines = pipes.dents_pipelines;
        self.prepass_pipeline = pipes.prepass_pipeline;
        self.planar_pipeline = pipes.planar_pipeline;
    }

    /// LAWN-FOLD: per frame, with whether the layer draws this frame (lawn::on_now). Rebuilds the set when the
    /// march must come live (the layer switched on, or WGR_LAWN_FOLD=0) or may fold away again. Returns a log line.
    pub fn poll_folds(&mut self, lawn_drawing: bool) -> Option<String> {
        let live = self.lawn_live?;
        let want = lawn_live_from_env(lawn_drawing);
        if want == live {
            return None;
        }
        self.lawn_live = Some(want);
        self.rebuild_pipes();
        Some(format!("LAWN-FOLD: terrain pipelines rebuilt with the lawn march {}", if want { "live" } else { "folded away" }))
    }

    pub fn set_materials(
        &mut self,
        device: &wgpu::Device,
        queue: &wgpu::Queue,
        materials: &[WgrTerrainMaterial],
    ) {
        self.medium_source.replace_materials(!materials.is_empty());
        // OFP-PERF-REGRESS: the A3-GROUND-POM march is live only while some material carries an authored
        // stack (the march's slot loop runs over surface_count, so without one it never runs)
        if let Some(live) = self.a3_live {
            let want = a3_pom_live_from_env(materials.iter().any(|m| m.surface_count != 0));
            if want != live {
                self.a3_live = Some(want);
                self.rebuild_pipes();
                eprintln!("[wgr] OFP-PERF-REGRESS: terrain pipelines rebuilt with the A3 ground march {}",
                          if want { "live" } else { "folded away" });
            }
        }
        let upload = if materials.is_empty() {
            &[WgrTerrainMaterial::zeroed()][..]
        } else {
            materials
        };
        // PERF-TERRAIN-MATERIAL-REUSE (2026-11-21, Altis): a paged ground re-centre re-sends the WHOLE material
        // table (14,731 entries, ~5.6 MB on Altis) every ~240 m of travel. It went into a new buffer each time
        // (an allocation of that size, and the group-2 bind group rebuilt around it). Same size = the same
        // buffer, overwritten in queue order (before the next submit, as a new buffer's contents would be), and
        // the bind group, which already points at it, is kept. WGR_TERRAIN_MATERIAL_REUSE=0 = always a new one.
        let bytes: &[u8] = bytemuck::cast_slice(upload);
        if material_reuse_enabled() && self.materials.size() == bytes.len() as u64 {
            queue.write_buffer(&self.materials, 0, bytes);
            return;
        }
        self.materials = device.create_buffer_init(&wgpu::util::BufferInitDescriptor {
            label: Some("wgr_terrain_materials"),
            contents: bytes,
            usage: wgpu::BufferUsages::STORAGE | wgpu::BufferUsages::COPY_DST,
        });
        self.rebuild_group2(device);
    }

    pub fn set_jitter_map(
        &mut self,
        device: &wgpu::Device,
        queue: &wgpu::Queue,
        width: u32,
        height: u32,
        offsets: &[i8],
    ) {
        if width == 0 || height == 0 || width > self.max_dim || height > self.max_dim {
            return;
        }
        if offsets.len() < 2 * width as usize * height as usize {
            return;
        }
        let jitter_map = create_jitter_map(device, width, height);
        queue.write_texture(
            texel_copy(&jitter_map),
            bytemuck::cast_slice(&offsets[..2 * width as usize * height as usize]),
            wgpu::TexelCopyBufferLayout {
                offset: 0,
                bytes_per_row: Some(width * 2),
                rows_per_image: Some(height),
            },
            wgpu::Extent3d {
                width,
                height,
                depth_or_array_layers: 1,
            },
        );
        self.jitter_map = jitter_map;
        self.rebuild_group2(device);
    }

    // Detail noise as a view into the shared texture registry.
    pub fn set_detail_layer(&mut self, device: &wgpu::Device, view: wgpu::TextureView) {
        self.detail_view = view;
        self.rebuild_group2(device);
    }

    fn rebuild_group2(&mut self, device: &wgpu::Device) {
        self.group2_bind = make_group2(
            device,
            &self.group2_layout,
            &self.ground_views,
            &self.pad_view,
            self.partially_bound,
            &self.index_map,
            &self.detail_view,
            &self.jitter_map,
            &self.materials,
            &self.ground_sampler,
            &self.ground_clamp_sampler,
            &self.surface_map,
        );
    }

    pub fn prepare(
        &mut self,
        device: &wgpu::Device,
        queue: &wgpu::Queue,
        nodes: &[WgrTerrainNode],
    ) {
        self.instance_count = nodes.len() as u32;
        self.nodes_cpu.clear();
        self.nodes_cpu.extend_from_slice(nodes);
        if nodes.is_empty() {
            return;
        }
        let needed = std::mem::size_of_val(nodes) as u64;
        if needed > self.instance_cap {
            let cap = needed.next_power_of_two();
            self.instance_buf = device.create_buffer(&wgpu::BufferDescriptor {
                label: Some("wgr_terrain_instances"),
                size: cap,
                usage: wgpu::BufferUsages::VERTEX | wgpu::BufferUsages::COPY_DST,
                mapped_at_creation: false,
            });
            self.instance_cap = cap;
        }
        queue.write_buffer(&self.instance_buf, 0, bytemuck::cast_slice(nodes));
    }

    /// RAIN-FLOW: one frame of the rain water around the camera (world xz), recorded into `encoder`
    /// before the terrain draws sample it.
    pub fn step_rain_flow(
        &mut self,
        device: &wgpu::Device,
        queue: &wgpu::Queue,
        encoder: &mut wgpu::CommandEncoder,
        cam_xz: [f32; 2],
    ) {
        let hm_gen = self.heightmap_gen();
        self.rain_flow.step(device, queue, encoder, &self.heightmap_view, hm_gen, &self.params, cam_xz);
        self.shore_wet.set_rain(queue, self.rain_flow.window());
    }

    /// PERF-TERRAIN-DEEP-SEA: per frame, the depth below the sea level from which the water hides
    /// the sea floor and that sea level (water_tw `deep_sea_cut`), or None to shade all of it.
    pub fn set_deep_sea(&mut self, queue: &wgpu::Queue, cut: Option<(f32, f32)>) {
        self.shore_wet.set_deep_sea(queue, cut);
    }

    /// TW-WATER W3b: Tidewater's wet sand for this frame (state, lace, generation, params), or
    /// None for OP's own coast wet band. See shore_wet.rs.
    pub fn set_shore_wetness(
        &mut self,
        device: &wgpu::Device,
        queue: &wgpu::Queue,
        wet: Option<(&wgpu::TextureView, &wgpu::TextureView, u64, TwWetParams)>,
    ) {
        self.shore_wet.set(device, queue, wet);
    }

    // Draw one batch (a [first_node, first_node+node_count) run of the prepared
    // instances) with the given camera bind group + dynamic offset.
    pub fn draw(
        &self,
        pass: &mut wgpu::RenderPass<'_>,
        camera_bind: &wgpu::BindGroup,
        camera_offset: u32,
        first_node: u32,
        node_count: u32,
        kind: TerrainPass,
        cam: Option<[f32; 3]>,
    ) {
        if !self.have_heightmap || node_count == 0 {
            return;
        }
        if first_node + node_count > self.instance_count {
            return;
        }
        // PERF-TERRAIN-DRY: the dry twins while nothing can wet the ground (dry_now).
        let dry = if self.dry_now() { self.dry_pipelines.as_ref() } else { None };
        self.log_dry_choice(dry.is_some());
        // KALTSTART-001: the full set is asked for only when a colour pass cannot use the dry twins;
        // if its background build is not done yet, this waits for it.
        let wet = match (kind, dry) {
            (TerrainPass::Color | TerrainPass::ColorNoWrite, None) => Some(self.wet.get()),
            _ => None,
        };
        let pipeline = match (kind, dry, wet) {
            (TerrainPass::Color, Some(((p, _), _)), _) => p,
            (TerrainPass::ColorNoWrite, Some(((_, p), _)), _) => p,
            (TerrainPass::Color, None, Some(w)) => &w.pipeline,
            (TerrainPass::ColorNoWrite, None, Some(w)) => &w.pipeline_no_write,
            (TerrainPass::Prepass, ..) => &self.prepass_pipeline,
            (TerrainPass::Planar, ..) => self.planar_pipeline.get(),
            (TerrainPass::Color | TerrainPass::ColorNoWrite, None, None) => unreachable!("wet set fetched above"),
        };
        // FOOTPRINT-POM: a print within 20 m on dry ground: the near colour pair with the print march
        let pipeline = match (kind, dry.is_some() && self.dents_live, self.dents_pipelines.as_ref()) {
            (TerrainPass::Color, true, Some((p, _))) => p,
            (TerrainPass::ColorNoWrite, true, Some((_, p))) => p,
            _ => pipeline,
        };
        let far_pipelines = match (dry, wet) {
            (Some((_, far)), _) => far.as_ref(),
            (None, Some(w)) => w.far.as_ref(),
            (None, None) => None,
        };
        // PERF-TERRAIN-FAR-SPLIT: the colour pass draws each run of nodes that lies wholly beyond
        // the Tidewater near band with the far-only pipeline. Exact: the shader's band test uses
        // the 3D distance, never less than the horizontal distance measured here, so every pixel
        // of such a node already took the far path. The margin covers f32 rounding.
        let far = match (kind, cam, far_pipelines) {
            (TerrainPass::Color, Some(c), Some((p, _))) => Some((c, p)),
            (TerrainPass::ColorNoWrite, Some(c), Some((_, p))) => Some((c, p)),
            _ => None,
        };
        self.bind_for_draw(pass, camera_bind, camera_offset);
        // PERF-TERRAIN-PREPASS-ORDER: the depth prepass shades every fragment that passes its depth
        // test (a heightmap normal per fragment), so it draws the batch's nodes nearest first and
        // the depth test rejects what they hide before the shader runs. The nodes arrive in
        // quadtree order. Same depth and normals: each pixel still ends with its nearest surface.
        if let (TerrainPass::Prepass, Some(cam)) = (kind, cam) {
            if prepass_order_enabled() {
                pass.set_pipeline(pipeline);
                let mut order: Vec<(f32, u32)> = (first_node..first_node + node_count)
                    .map(|i| {
                        let n = &self.nodes_cpu[i as usize];
                        let dx = (n.origin.x - cam[0]).max(cam[0] - (n.origin.x + n.size)).max(0.0);
                        let dz = (n.origin.y - cam[2]).max(cam[2] - (n.origin.y + n.size)).max(0.0);
                        (dx * dx + dz * dz, i)
                    })
                    .collect();
                order.sort_by(|a, b| a.0.total_cmp(&b.0).then(a.1.cmp(&b.1)));
                let mut k = 0;
                while k < order.len() {
                    let start = order[k].1;
                    let mut stop = start + 1;
                    k += 1;
                    while k < order.len() && order[k].1 == stop {
                        stop += 1;
                        k += 1;
                    }
                    pass.draw_indexed(0..self.grid_index_count, 0, start..stop);
                }
                return;
            }
        }
        let Some((cam, far_pipeline)) = far else {
            pass.set_pipeline(pipeline);
            pass.draw_indexed(0..self.grid_index_count, 0, first_node..first_node + node_count);
            return;
        };
        let end = first_node + node_count;
        let is_far = |i: u32| {
            let n = &self.nodes_cpu[i as usize];
            let dx = (n.origin.x - cam[0]).max(cam[0] - (n.origin.x + n.size)).max(0.0);
            let dz = (n.origin.y - cam[2]).max(cam[2] - (n.origin.y + n.size)).max(0.0);
            // The camera's height over the node's highest possible ground (heightmap block maximum
            // plus FAR_SPLIT_HEIGHT_MARGIN for snow, crater rims and sand) adds to the distance.
            let dy = (cam[1] - self.node_max_height(n)).max(0.0);
            dx * dx + dz * dz + dy * dy >= (TW_NEAR_END + 1.0) * (TW_NEAR_END + 1.0)
        };
        // Far runs first, then near runs: one pipeline switch per batch however the LOD order
        // interleaves them (alternating cost more than the far pipeline saved at low altitude).
        // Order-independent: the depth test decides visibility, and where both pipelines could
        // shade one pixel they compute the same value.
        for far_pass in [true, false] {
            let mut bound = false;
            let mut start = first_node;
            while start < end {
                let far_run = is_far(start);
                let mut stop = start + 1;
                while stop < end && is_far(stop) == far_run {
                    stop += 1;
                }
                if far_run == far_pass {
                    if !bound {
                        pass.set_pipeline(if far_pass { far_pipeline } else { pipeline });
                        bound = true;
                    }
                    pass.draw_indexed(0..self.grid_index_count, 0, start..stop);
                }
                start = stop;
            }
        }
    }

    /// KALTSTART-001: start building the variants a dry start does not need (the full colour set and
    /// the planar one) in the background. Renderer::new calls it once everything it waits for is
    /// built, so they do not compete with the start itself. Harmless if they are already built.
    pub fn start_deferred_pipelines(&self) {
        self.wet.start("wgr-terrain-wet-pso");
        self.planar_pipeline.start("wgr-terrain-planar-pso");
    }

    /// Log once per change which colour shader the terrain draws and, for the full one, why.
    fn log_dry_choice(&self, dry: bool) {
        let now = if dry { 1u8 } else { 2u8 };
        if self.dry_logged.swap(now, std::sync::atomic::Ordering::Relaxed) == now {
            return;
        }
        if dry {
            eprintln!("[wgr] PERF-TERRAIN-DRY: dry twin drawn");
        } else {
            eprintln!(
                "[wgr] PERF-TERRAIN-DRY: full shader drawn (twin built={}, rain wetness {:.3} > 0.03={}, \
                 wet-soil debug={}, rain-flow window={}, mud near={} far={})",
                self.dry_pipelines.is_some(),
                self.params._pad1,
                self.params._pad1 > 0.03,
                wet_soil_debug_mode(self.params._pad3) != 0.0,
                self.rain_flow.window()[3] > 0.0,
                self.mud_near_any,
                self.mud_far_any,
            );
        }
    }

    /// PERF-TERRAIN-DRY: true when the dry twin draws exactly what the full shader would: no
    /// cosmetic rain above the wetness threshold (terrain.wgsl soil_wet_amount's 0.03), no live
    /// rain-flow window, no rut in either mud view, and no wet-soil debug view (which shows the
    /// soil itself).
    fn dry_now(&self) -> bool {
        self.dry_pipelines.is_some()
            && self.params._pad1 <= 0.03
            // VBS1R-THAW: slush and meltwater are wet ground
            && !(self.params.snow_slush > 0.0)
            && !(self.params.snow_meltwater > 0.0)
            && wet_soil_debug_mode(self.params._pad3) == 0.0
            && self.rain_flow.window()[3] <= 0.0
            && !self.mud_near_any
            && !self.mud_far_any
    }

    /// Upper bound on the ground height anywhere in node `n`: the block maxima under its
    /// footprint plus a margin for what the vertex shader adds (snow depth, crater rims, sand).
    /// +inf when there is no heightmap.
    fn node_max_height(&self, n: &WgrTerrainNode) -> f32 {
        match &self.height_blocks {
            Some(hb) => {
                hb.max_in_rect(n.origin.x, n.origin.y, n.origin.x + n.size, n.origin.y + n.size)
                    + FAR_SPLIT_HEIGHT_MARGIN
            }
            None => f32::INFINITY,
        }
    }

    /// The heightmap's block maxima, shared with the weather-cover policy (gfx3d).
    pub fn height_blocks(&self) -> Option<std::sync::Arc<HeightBlocks>> {
        self.height_blocks.clone()
    }

    fn bind_for_draw(&self, pass: &mut wgpu::RenderPass<'_>, camera_bind: &wgpu::BindGroup, camera_offset: u32) {
        pass.set_bind_group(0, camera_bind, &[camera_offset]);
        pass.set_bind_group(1, &self.group1_bind, &[]);
        pass.set_bind_group(2, &self.group2_bind, &[]);
        pass.set_bind_group(3, self.shore_wet.bind(), &[]);
        if let Some(lawn) = &self.lawn {
            pass.set_bind_group(4, lawn.bind(), &[]);
        }
        pass.set_vertex_buffer(0, self.grid_vbuf.slice(..));
        pass.set_vertex_buffer(1, self.instance_buf.slice(..));
        pass.set_index_buffer(self.grid_ibuf.slice(..), wgpu::IndexFormat::Uint16);
    }
}

/// PERF-TERRAIN-MATERIAL-REUSE: WGR_TERRAIN_MATERIAL_REUSE=0 = a new material buffer on every set_materials.
fn material_reuse_enabled() -> bool {
    static ON: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    *ON.get_or_init(|| !std::env::var("WGR_TERRAIN_MATERIAL_REUSE").is_ok_and(|v| v.trim() == "0"))
}

/// PERF-TERRAIN-DRY lever: WGR_TERRAIN_DRY=0 builds no dry twins and always draws the full shader.
fn dry_variant_enabled() -> bool {
    std::env::var("WGR_TERRAIN_DRY").map(|v| v.trim() != "0").unwrap_or(true)
}

/// PERF-TERRAIN-PREPASS-ORDER lever: WGR_TERRAIN_PREPASS_ORDER=0 draws the prepass in node order.
fn prepass_order_enabled() -> bool {
    static ON: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    *ON.get_or_init(|| std::env::var("WGR_TERRAIN_PREPASS_ORDER").map(|v| v.trim() != "0").unwrap_or(true))
}

/// PERF-TERRAIN-FAR-SHADOW: (budget-from, tent-from) metres for the terrain's sun-shadow filter.
/// WGR_TERRAIN_FAR_SHADOW=0 = the full filter everywhere; =<budget>,<tent> overrides 40,120.
fn terrain_far_shadow() -> (f64, f64) {
    match std::env::var("WGR_TERRAIN_FAR_SHADOW") {
        Ok(v) if v.trim() == "0" => (0.0, 0.0),
        Ok(v) => {
            let mut it = v.split(',').map(|x| x.trim().parse::<f64>().ok());
            match (it.next().flatten(), it.next().flatten()) {
                (Some(b), Some(t)) => (b.max(0.0), t.max(0.0)),
                _ => (40.0, 120.0),
            }
        }
        Err(_) => (40.0, 120.0),
    }
}

/// PERF-TERRAIN-FAR-SPLIT: terrain.wgsl's TW_NEAR_END, the outer edge of the Tidewater ground's
/// near band in metres. Keep the two equal.
const TW_NEAR_END: f32 = 200.0;
/// Heightmap samples per side of one `HeightBlocks` cell.
const HEIGHT_BLOCK: u32 = 16;

/// The highest heightmap sample in each HEIGHT_BLOCK x HEIGHT_BLOCK block of the terrain: a cheap
/// conservative bound on how high the ground reaches inside any world rectangle.
pub struct HeightBlocks {
    blocks: Vec<f32>,
    blocks_w: u32,
    hm_w: u32,
    hm_h: u32,
    origin: crate::ffi::WgrVec2,
    grid: f32,
}

impl HeightBlocks {
    fn build(heights: &[f32], w: u32, h: u32, origin: crate::ffi::WgrVec2, grid: f32) -> Self {
        let bw = w.div_ceil(HEIGHT_BLOCK);
        let bh = h.div_ceil(HEIGHT_BLOCK);
        let mut blocks = vec![f32::NEG_INFINITY; (bw * bh) as usize];
        for z in 0..h {
            let brow = (z / HEIGHT_BLOCK * bw) as usize;
            let src = &heights[(z * w) as usize..((z + 1) * w) as usize];
            for (x, &v) in src.iter().enumerate() {
                let slot = &mut blocks[brow + x / HEIGHT_BLOCK as usize];
                if v > *slot {
                    *slot = v;
                }
            }
        }
        Self { blocks, blocks_w: bw, hm_w: w, hm_h: h, origin, grid }
    }

    /// The highest heightmap sample under the world rectangle [x0, x1] x [z0, z1]. Outside the map
    /// the ground is the clamped edge sample (lowered further off-map), so the sample range is
    /// clamped to the map -- a rectangle wholly off-map is bounded by its nearest edge.
    pub fn max_in_rect(&self, x0: f32, z0: f32, x1: f32, z1: f32) -> f32 {
        let (w, h) = (self.hm_w as i64, self.hm_h as i64);
        let ix0 = (((x0 - self.origin.x) / self.grid).floor() as i64).clamp(0, w - 1);
        let ix1 = (((x1 - self.origin.x) / self.grid).ceil() as i64).clamp(0, w - 1);
        let iz0 = (((z0 - self.origin.y) / self.grid).floor() as i64).clamp(0, h - 1);
        let iz1 = (((z1 - self.origin.y) / self.grid).ceil() as i64).clamp(0, h - 1);
        let b = HEIGHT_BLOCK as i64;
        let mut top = f32::NEG_INFINITY;
        for bz in iz0 / b..=iz1 / b {
            let row = (bz as usize) * self.blocks_w as usize;
            for bx in ix0 / b..=ix1 / b {
                top = top.max(self.blocks[row + bx as usize]);
            }
        }
        top
    }
}
/// Metres above the heightmap the vertex shader can raise the ground: snow cover, crater rims and
/// sand offsets are decimetres to a few metres; this keeps the bound conservative.
const FAR_SPLIT_HEIGHT_MARGIN: f32 = 25.0;

fn texel_copy(texture: &wgpu::Texture) -> wgpu::TexelCopyTextureInfo<'_> {
    wgpu::TexelCopyTextureInfo {
        texture,
        mip_level: 0,
        origin: wgpu::Origin3d::ZERO,
        aspect: wgpu::TextureAspect::All,
    }
}

fn create_heightmap(device: &wgpu::Device, w: u32, h: u32) -> (wgpu::Texture, wgpu::TextureView) {
    let tex = device.create_texture(&wgpu::TextureDescriptor {
        label: Some("wgr_terrain_heightmap"),
        size: wgpu::Extent3d {
            width: w,
            height: h,
            depth_or_array_layers: 1,
        },
        mip_level_count: 1,
        sample_count: 1,
        dimension: wgpu::TextureDimension::D2,
        format: wgpu::TextureFormat::R32Float,
        usage: wgpu::TextureUsages::TEXTURE_BINDING | wgpu::TextureUsages::COPY_DST,
        view_formats: &[],
    });
    let view = tex.create_view(&wgpu::TextureViewDescriptor::default());
    (tex, view)
}

// Rgba16Float mask on the heightmap grid: storage-written by the sweep (.r =
// shadow-ceiling world height, .g = penumbra half-width in metres, .b = strength),
// sampled with hardware bilinear in fs_terrain. Rgba16Float is the sweet spot â€”
// core-guaranteed storage-writable *and* filterable (no FLOAT32_FILTERABLE), with
// ample precision to store a world height (~0.5 m at 500 m).
fn create_shadow_mask(device: &wgpu::Device, w: u32, h: u32) -> wgpu::Texture {
    device.create_texture(&wgpu::TextureDescriptor {
        label: Some("wgr_terrain_shadow_mask"),
        size: wgpu::Extent3d {
            width: w,
            height: h,
            depth_or_array_layers: 1,
        },
        mip_level_count: 1,
        sample_count: 1,
        dimension: wgpu::TextureDimension::D2,
        format: wgpu::TextureFormat::Rgba16Float,
        usage: wgpu::TextureUsages::STORAGE_BINDING | wgpu::TextureUsages::TEXTURE_BINDING,
        view_formats: &[],
    })
}

// Coarse sky-visibility mask (R8Unorm, filterable): CPU-computed V in [0,1] per column, uploaded
// once per heightmap. R8Unorm avoids the f32->f16 conversion an R16Float upload would need and is
// ample for a smooth, low-frequency AO factor. `Queue::write_texture` repacks arbitrary row pitches,
// so the 1-byte-per-texel rows need no 256-byte alignment.
fn create_skyvis(
    device: &wgpu::Device,
    queue: &wgpu::Queue,
    w: u32,
    h: u32,
    texels: &[u16],
) -> (wgpu::Texture, wgpu::TextureView) {
    let tex = device.create_texture(&wgpu::TextureDescriptor {
        label: Some("wgr_terrain_skyvis_mask"),
        size: wgpu::Extent3d {
            width: w,
            height: h,
            depth_or_array_layers: 1,
        },
        mip_level_count: 1,
        sample_count: 1,
        dimension: wgpu::TextureDimension::D2,
        format: wgpu::TextureFormat::Rgba16Float,
        usage: wgpu::TextureUsages::TEXTURE_BINDING | wgpu::TextureUsages::COPY_DST,
        view_formats: &[],
    });
    queue.write_texture(
        texel_copy(&tex),
        bytemuck::cast_slice(texels),
        wgpu::TexelCopyBufferLayout {
            offset: 0,
            bytes_per_row: Some(w * 8),
            rows_per_image: Some(h),
        },
        wgpu::Extent3d {
            width: w,
            height: h,
            depth_or_array_layers: 1,
        },
    );
    let view = tex.create_view(&wgpu::TextureViewDescriptor::default());
    (tex, view)
}

// IEEE half from f32 (round to nearest, overflow to inf, subnormals flushed). The sky-visibility
// texture is Rgba16Float, and heights to a few hundred metres need the exponent a unorm lacks.
fn f32_to_f16_bits(v: f32) -> u16 {
    let x = v.to_bits();
    let sign = ((x >> 16) & 0x8000) as u16;
    let exp = ((x >> 23) & 0xff) as i32 - 127 + 15;
    let mant = x & 0x7f_ffff;
    if exp <= 0 {
        return sign;
    }
    if exp >= 31 {
        return sign | 0x7c00;
    }
    let half = sign | ((exp as u16) << 10) | ((mant >> 13) as u16);
    // round to nearest
    if (mant & 0x1000) != 0 { half.wrapping_add(1) } else { half }
}

// The 1x1 stand-in: open sky, no canopy.
fn skyvis_texels_empty() -> [u16; 4] {
    [f32_to_f16_bits(1.0), f32_to_f16_bits(-60000.0), 0, f32_to_f16_bits(1.0)]
}

// R = sky-view factor, G = canopy top, B = canopy cover, A = 1; see Terrain::upload_skyvis.
fn compose_skyvis_texels(sv_w: u32, sv_h: u32, sv: &[f32], canopy: Option<&(u32, Vec<f32>, Vec<f32>)>) -> (u32, u32, Vec<u16>) {
    compose_skyvis_texels_on(sv_w, sv_h, sv, canopy, skyvis_compose_threads())
}

fn compose_skyvis_texels_on(
    sv_w: u32,
    sv_h: u32,
    sv: &[f32],
    canopy: Option<&(u32, Vec<f32>, Vec<f32>)>,
    threads: usize,
) -> (u32, u32, Vec<u16>) {
    let (w, h) = match canopy {
        Some((n, _, _)) => (*n, *n),
        None => (sv_w, sv_h),
    };
    (w, h, compose_skyvis_rows(sv_w, sv_h, sv, canopy, w, h, 0..h, threads))
}

/// Rows `rows` of the composed sky-visibility image (w x h, 4 x f16 per texel), row-major. The
/// whole image is rows 0..h; PERF-CANOPY-BAND recomposes only the band a canopy update changed.
#[allow(clippy::too_many_arguments)]
fn compose_skyvis_rows(
    sv_w: u32,
    sv_h: u32,
    sv: &[f32],
    canopy: Option<&(u32, Vec<f32>, Vec<f32>)>,
    w: u32,
    h: u32,
    rows: std::ops::Range<u32>,
    threads: usize,
) -> Vec<u16> {
    let no_top = f32_to_f16_bits(-60000.0);
    let band = rows.end.saturating_sub(rows.start);
    let mut out = vec![0u16; (w as usize) * (band as usize) * 4];
    let row_len = (w as usize) * 4;
    let compose_row = |z: u32, row: &mut [u16]| {
        for x in 0..w {
            // the sky-view value at this texel's centre, bilinear over its own grid
            let vis = if w == sv_w && h == sv_h {
                sv[(z * sv_w + x) as usize]
            } else {
                let fx = ((x as f32 + 0.5) / w as f32) * sv_w as f32 - 0.5;
                let fz = ((z as f32 + 0.5) / h as f32) * sv_h as f32 - 0.5;
                let x0 = fx.floor().clamp(0.0, (sv_w - 1) as f32) as u32;
                let z0 = fz.floor().clamp(0.0, (sv_h - 1) as f32) as u32;
                let x1 = (x0 + 1).min(sv_w - 1);
                let z1 = (z0 + 1).min(sv_h - 1);
                let tx = (fx - x0 as f32).clamp(0.0, 1.0);
                let tz = (fz - z0 as f32).clamp(0.0, 1.0);
                let at = |cx: u32, cz: u32| sv[(cz * sv_w + cx) as usize];
                let a = at(x0, z0) + (at(x1, z0) - at(x0, z0)) * tx;
                let b = at(x0, z1) + (at(x1, z1) - at(x0, z1)) * tx;
                a + (b - a) * tz
            };
            let o = (x as usize) * 4;
            row[o] = f32_to_f16_bits(vis.clamp(0.0, 1.0));
            match canopy {
                Some((n, top, cover)) => {
                    let c = (z * n + x) as usize;
                    // The grid's top is dilated past the crowns (EngineWgpu BuildCanopyGrid), so the
                    // bilinear tap never meets the sentinel inside the blurred coverage's reach.
                    let soft = canopy_ao_soft();
                    let has_top = if soft { top[c] > -59999.0 } else { cover[c] > 0.0 };
                    row[o + 1] = if has_top { f32_to_f16_bits(top[c]) } else { no_top };
                    row[o + 2] = f32_to_f16_bits(cover[c].clamp(0.0, 1.0));
                    let ao_cover = if soft { canopy_cover_blurred(*n, cover, x, z) } else { cover[c] };
                    row[o + 3] = f32_to_f16_bits(ao_cover.clamp(0.0, 1.0));
                }
                None => {
                    row[o + 1] = no_top;
                    row[o + 2] = 0;
                    row[o + 3] = 0;
                }
            }
        }
    };
    // PERF (2026-10-14): every canopy update recomposes the whole map on the render thread --
    // 2048^2 texels on a native world, ~160 ms a time while objects stream in. Rows are
    // independent, so a large map is split across a few scoped threads; each texel gets the
    // same value either way. WGR_SKYVIS_COMPOSE_THREADS=1 composes on the calling thread.
    if threads > 1 && band >= 256 && row_len > 0 {
        let rows_per_chunk = (band as usize).div_ceil(threads);
        std::thread::scope(|scope| {
            for (chunk_index, chunk) in out.chunks_mut(rows_per_chunk * row_len).enumerate() {
                let compose_row = &compose_row;
                let first_row = rows.start + (chunk_index * rows_per_chunk) as u32;
                scope.spawn(move || {
                    for (i, row) in chunk.chunks_mut(row_len).enumerate() {
                        compose_row(first_row + i as u32, row);
                    }
                });
            }
        });
    } else {
        for (z, row) in out.chunks_mut(row_len.max(1)).enumerate() {
            compose_row(rows.start + z as u32, row);
        }
    }
    let _ = h;
    out
}

/// Rows of the canopy grid that one composed texel's blurred coverage reads on either side.
const CANOPY_BLUR_CELLS: u32 = 2;

/// Canopy coverage at (x, z) under a 5x5 binomial ([1 4 6 4 1] per axis, close to a round
/// Gaussian of one cell -- a tent left square halos round the crowns): the sky light a point on
/// the floor loses depends on how much of its sky the crowns hide, not on whether a crown sits
/// straight overhead. A lone tree hides part of it and its edge fades over a crown's width; a
/// closed forest stays covered. Sampled by canopy_sky_ao (frame.wgsl) from the texture's alpha.
fn canopy_cover_blurred(n: u32, cover: &[f32], x: u32, z: u32) -> f32 {
    const W: [f32; 5] = [1.0, 4.0, 6.0, 4.0, 1.0];
    let r = CANOPY_BLUR_CELLS as i64;
    let (n, x, z) = (n as i64, x as i64, z as i64);
    let mut sum = 0.0;
    for dz in -r..=r {
        let sz = (z + dz).clamp(0, n - 1);
        let row = &cover[(sz * n) as usize..((sz + 1) * n) as usize];
        let mut acc = 0.0;
        for dx in -r..=r {
            acc += W[(dx + r) as usize] * row[(x + dx).clamp(0, n - 1) as usize];
        }
        sum += W[(dz + r) as usize] * acc;
    }
    (sum / 256.0).clamp(0.0, 1.0)
}

/// PERF-CANOPY-BAND: the first and last row (inclusive) in which two n x n canopy grids differ,
/// compared bit for bit; None when they are identical.
fn canopy_dirty_rows(n: u32, old: (&[f32], &[f32]), new: (&[f32], &[f32])) -> Option<(u32, u32)> {
    let row = n as usize;
    let differs = |z: usize| {
        let r = z * row..(z + 1) * row;
        bytemuck::cast_slice::<f32, u32>(&old.0[r.clone()]) != bytemuck::cast_slice::<f32, u32>(&new.0[r.clone()])
            || bytemuck::cast_slice::<f32, u32>(&old.1[r.clone()]) != bytemuck::cast_slice::<f32, u32>(&new.1[r])
    };
    let first = (0..n as usize).find(|&z| differs(z))?;
    let last = (first..n as usize).rev().find(|&z| differs(z)).unwrap_or(first);
    Some((first as u32, last as u32))
}

#[cfg(test)]
mod skyvis_compose_tests {
    use super::compose_skyvis_texels_on;

    // PERF-CANOPY-BAND: a recomposed band is exactly those rows of the full image, threaded or not,
    // and the dirty-row finder brackets exactly the rows that changed.
    #[test]
    fn band_compose_matches_full_rows() {
        let (sv_w, sv_h) = (173u32, 211u32);
        let sv: Vec<f32> = (0..sv_w * sv_h).map(|i| (i.wrapping_mul(2654435761) % 1000) as f32 / 999.0).collect();
        let n = 300u32;
        let top: Vec<f32> = (0..n * n).map(|i| (i.wrapping_mul(40503) % 5000) as f32 * 0.1 - 50.0).collect();
        let cover: Vec<f32> = (0..n * n).map(|i| ((i.wrapping_mul(7919) % 13) as f32 - 4.0) / 8.0).collect();
        let canopy = (n, top.clone(), cover.clone());
        let (_, _, full) = compose_skyvis_texels_on(sv_w, sv_h, &sv, Some(&canopy), 1);
        for threads in [1usize, 4] {
            let band = super::compose_skyvis_rows(sv_w, sv_h, &sv, Some(&canopy), n, n, 17..290, threads);
            let row = (n as usize) * 4;
            assert_eq!(band.as_slice(), &full[17 * row..290 * row]);
        }
        let mut top2 = top.clone();
        top2[(40 * n + 7) as usize] += 1.0;
        top2[(123 * n + 299) as usize] -= 2.0;
        assert_eq!(super::canopy_dirty_rows(n, (&top, &cover), (&top2, &cover)), Some((40, 123)));
        assert_eq!(super::canopy_dirty_rows(n, (&top, &cover), (&top, &cover)), None);
    }

    // The threaded composition is the serial one, texel for texel, on a grid that takes the
    // bilinear path (sky-view and canopy grids of different sizes) and has empty cells.
    #[test]
    fn threaded_compose_matches_serial() {
        let (sv_w, sv_h) = (173u32, 211u32);
        let sv: Vec<f32> = (0..sv_w * sv_h).map(|i| (i.wrapping_mul(2654435761) % 1000) as f32 / 999.0).collect();
        let n = 300u32;
        let top: Vec<f32> = (0..n * n).map(|i| (i.wrapping_mul(40503) % 5000) as f32 * 0.1 - 50.0).collect();
        let cover: Vec<f32> = (0..n * n).map(|i| ((i.wrapping_mul(7919) % 13) as f32 - 4.0) / 8.0).collect();
        let canopy = (n, top, cover);
        let serial = compose_skyvis_texels_on(sv_w, sv_h, &sv, Some(&canopy), 1);
        for threads in [2usize, 3, 8] {
            let threaded = compose_skyvis_texels_on(sv_w, sv_h, &sv, Some(&canopy), threads);
            assert_eq!(serial, threaded, "threads={threads}");
        }
        let plain_serial = compose_skyvis_texels_on(sv_w, sv_h, &sv, None, 1);
        let plain_threaded = compose_skyvis_texels_on(sv_w, sv_h, &sv, None, 8);
        assert_eq!(plain_serial, plain_threaded);
    }
}

// Threads for compose_skyvis_texels: up to 8, WGR_SKYVIS_COMPOSE_THREADS to pin (1 = serial).
fn skyvis_compose_threads() -> usize {
    static THREADS: std::sync::OnceLock<usize> = std::sync::OnceLock::new();
    *THREADS.get_or_init(|| {
        let pinned = std::env::var("WGR_SKYVIS_COMPOSE_THREADS").ok();
        if let Some(n) = pinned.and_then(|v| v.parse::<usize>().ok()) {
            return n.max(1);
        }
        std::thread::available_parallelism().map(|n| n.get()).unwrap_or(1).min(8)
    })
}

// Parse a float env var, falling back to `default` when unset or unparseable.
fn env_f32(name: &str, default: f32) -> f32 {
    std::env::var(name)
        .ok()
        .and_then(|v| v.parse::<f32>().ok())
        .unwrap_or(default)
}

fn make_group1(
    device: &wgpu::Device,
    layout: &wgpu::BindGroupLayout,
    params: &wgpu::Buffer,
    heightmap_view: &wgpu::TextureView,
    mask_view: &wgpu::TextureView,
    mask_sampler: &wgpu::Sampler,
    snow_buffer: &wgpu::Buffer,
    holes_buffer: &wgpu::Buffer,
) -> wgpu::BindGroup {
    device.create_bind_group(&wgpu::BindGroupDescriptor {
        label: Some("wgr_terrain_group1_bind"),
        layout,
        entries: &[
            wgpu::BindGroupEntry {
                binding: 0,
                resource: params.as_entire_binding(),
            },
            wgpu::BindGroupEntry {
                binding: 1,
                resource: wgpu::BindingResource::TextureView(heightmap_view),
            },
            wgpu::BindGroupEntry {
                binding: 2,
                resource: wgpu::BindingResource::TextureView(mask_view),
            },
            wgpu::BindGroupEntry {
                binding: 3,
                resource: wgpu::BindingResource::Sampler(mask_sampler),
            },
            wgpu::BindGroupEntry {
                binding: 4,
                resource: snow_buffer.as_entire_binding(),
            },
            wgpu::BindGroupEntry {
                binding: 5,
                resource: holes_buffer.as_entire_binding(),
            },
        ],
    })
}

fn make_sweep_bind(
    device: &wgpu::Device,
    layout: &wgpu::BindGroupLayout,
    sweep_ubo: &wgpu::Buffer,
    heightmap_view: &wgpu::TextureView,
    mask_view: &wgpu::TextureView,
) -> wgpu::BindGroup {
    device.create_bind_group(&wgpu::BindGroupDescriptor {
        label: Some("wgr_terrain_shadow_sweep_bind"),
        layout,
        entries: &[
            wgpu::BindGroupEntry {
                binding: 0,
                resource: sweep_ubo.as_entire_binding(),
            },
            wgpu::BindGroupEntry {
                binding: 1,
                resource: wgpu::BindingResource::TextureView(heightmap_view),
            },
            wgpu::BindGroupEntry {
                binding: 2,
                resource: wgpu::BindingResource::TextureView(mask_view),
            },
        ],
    })
}

fn create_surface_map(device: &wgpu::Device, edge: u32) -> wgpu::Texture {
    device.create_texture(&wgpu::TextureDescriptor {
        label: Some("wgr_terrain_surface_map"),
        size: wgpu::Extent3d { width: edge, height: edge, depth_or_array_layers: 1 },
        mip_level_count: 1,
        sample_count: 1,
        dimension: wgpu::TextureDimension::D2,
        format: wgpu::TextureFormat::R8Uint,
        usage: wgpu::TextureUsages::TEXTURE_BINDING | wgpu::TextureUsages::COPY_DST,
        view_formats: &[],
    })
}

fn create_index_map(device: &wgpu::Device, w: u32, h: u32) -> wgpu::Texture {
    device.create_texture(&wgpu::TextureDescriptor {
        label: Some("wgr_terrain_index_map"),
        size: wgpu::Extent3d {
            width: w,
            height: h,
            depth_or_array_layers: 1,
        },
        mip_level_count: 1,
        sample_count: 1,
        dimension: wgpu::TextureDimension::D2,
        format: wgpu::TextureFormat::R16Uint,
        usage: wgpu::TextureUsages::TEXTURE_BINDING | wgpu::TextureUsages::COPY_DST,
        view_formats: &[],
    })
}

// Per-grid-point ground UV jitter (Landscape::_random), snorm UV offsets.
fn create_jitter_map(device: &wgpu::Device, w: u32, h: u32) -> wgpu::Texture {
    device.create_texture(&wgpu::TextureDescriptor {
        label: Some("wgr_terrain_jitter_map"),
        size: wgpu::Extent3d {
            width: w,
            height: h,
            depth_or_array_layers: 1,
        },
        mip_level_count: 1,
        sample_count: 1,
        dimension: wgpu::TextureDimension::D2,
        format: wgpu::TextureFormat::Rg8Snorm,
        usage: wgpu::TextureUsages::TEXTURE_BINDING | wgpu::TextureUsages::COPY_DST,
        view_formats: &[],
    })
}

#[allow(clippy::too_many_arguments)]
fn make_group2(
    device: &wgpu::Device,
    layout: &wgpu::BindGroupLayout,
    ground_views: &[wgpu::TextureView],
    pad_view: &wgpu::TextureView,
    partially_bound: bool,
    index_map: &wgpu::Texture,
    detail_view: &wgpu::TextureView,
    jitter_map: &wgpu::Texture,
    materials: &wgpu::Buffer,
    sampler: &wgpu::Sampler,
    clamp_sampler: &wgpu::Sampler,
    surface_map: &wgpu::Texture,
) -> wgpu::BindGroup {
    // Without PARTIALLY_BOUND_BINDING_ARRAY every declared slot must be bound,
    // so pad the tail; the shader never indexes past the real layer count.
    let mut ground_refs: Vec<&wgpu::TextureView> = ground_views.iter().collect();
    if !partially_bound {
        ground_refs.resize(TERRAIN_MAX_GROUND_LAYERS as usize, pad_view);
    }
    let index_view = index_map.create_view(&wgpu::TextureViewDescriptor::default());
    let jitter_view = jitter_map.create_view(&wgpu::TextureViewDescriptor::default());
    let surface_view = surface_map.create_view(&wgpu::TextureViewDescriptor::default());
    device.create_bind_group(&wgpu::BindGroupDescriptor {
        label: Some("wgr_terrain_group2_bind"),
        layout,
        entries: &[
            wgpu::BindGroupEntry {
                binding: 0,
                resource: wgpu::BindingResource::TextureViewArray(&ground_refs),
            },
            wgpu::BindGroupEntry {
                binding: 1,
                resource: wgpu::BindingResource::Sampler(sampler),
            },
            wgpu::BindGroupEntry {
                binding: 2,
                resource: wgpu::BindingResource::TextureView(&index_view),
            },
            wgpu::BindGroupEntry {
                binding: 3,
                resource: wgpu::BindingResource::TextureView(detail_view),
            },
            wgpu::BindGroupEntry {
                binding: 4,
                resource: wgpu::BindingResource::Sampler(clamp_sampler),
            },
            wgpu::BindGroupEntry {
                binding: 5,
                resource: wgpu::BindingResource::TextureView(&jitter_view),
            },
            wgpu::BindGroupEntry {
                binding: 6,
                resource: materials.as_entire_binding(),
            },
            wgpu::BindGroupEntry {
                binding: 7,
                resource: wgpu::BindingResource::TextureView(&surface_view),
            },
        ],
    })
}

// The reusable unit grid: (GRID_N+1)^2 vertices over [0,1]^2, two triangles per
// quad, plus a border skirt. Vertex is (u, v, skirt); the shader drops skirt
// vertices below the surface to wall off LOD-transition cracks.
fn build_grid(device: &wgpu::Device) -> (wgpu::Buffer, wgpu::Buffer, u32) {
    let side = GRID_N + 1;
    let unit = 1.0 / GRID_N as f32;
    let mut verts: Vec<[f32; 3]> = Vec::with_capacity((side * side) as usize);
    for z in 0..side {
        for x in 0..side {
            verts.push([x as f32 * unit, z as f32 * unit, 0.0]);
        }
    }
    let mut indices: Vec<u16> = Vec::with_capacity((GRID_N * GRID_N * 6) as usize);
    for z in 0..GRID_N {
        for x in 0..GRID_N {
            let i0 = (z * side + x) as u16;
            let i1 = i0 + 1;
            let i2 = i0 + side as u16;
            let i3 = i2 + 1;
            indices.extend_from_slice(&[i0, i2, i1, i1, i2, i3]);
        }
    }

    // One skirt wall per border edge segment: two triangles joining the edge pair
    // to a dropped duplicate. Winding is irrelevant (the pipeline culls nothing).
    let mut wall = |tops: [u16; 2], a: [f32; 2], b: [f32; 2]| {
        let s0 = verts.len() as u16;
        verts.push([a[0], a[1], 1.0]);
        let s1 = verts.len() as u16;
        verts.push([b[0], b[1], 1.0]);
        indices.extend_from_slice(&[tops[0], s0, tops[1], tops[1], s0, s1]);
    };
    for i in 0..GRID_N {
        let f = i as f32 * unit;
        let g = (i + 1) as f32 * unit;
        let b = GRID_N * side;
        // top (z=0) / bottom (z=GRID_N)
        wall([i as u16, (i + 1) as u16], [f, 0.0], [g, 0.0]);
        wall([(b + i) as u16, (b + i + 1) as u16], [f, 1.0], [g, 1.0]);
        // left (x=0) / right (x=GRID_N)
        wall(
            [(i * side) as u16, ((i + 1) * side) as u16],
            [0.0, f],
            [0.0, g],
        );
        wall(
            [(i * side + GRID_N) as u16, ((i + 1) * side + GRID_N) as u16],
            [1.0, f],
            [1.0, g],
        );
    }

    let vbuf = device.create_buffer_init(&wgpu::util::BufferInitDescriptor {
        label: Some("wgr_terrain_grid_vbuf"),
        contents: bytemuck::cast_slice(&verts),
        usage: wgpu::BufferUsages::VERTEX,
    });
    let ibuf = device.create_buffer_init(&wgpu::util::BufferInitDescriptor {
        label: Some("wgr_terrain_grid_ibuf"),
        contents: bytemuck::cast_slice(&indices),
        usage: wgpu::BufferUsages::INDEX,
    });
    (vbuf, ibuf, indices.len() as u32)
}

#[cfg(test)]
mod enfusion_ground_tests {
    use crate::ffi::{WgrTerrainMaterial, WgrTerrainParams};

    #[test]
    fn native_ground_ao_composes_with_and_without_ablation() {
        use naga_oil::compose::{NagaModuleDescriptor, ShaderDefValue};
        for disabled in [false, true] {
            let mut composer = crate::shaders::build_composer();
            let mut defs = std::collections::HashMap::new();
            if disabled {
                defs.insert("DISABLE_NATIVE_GROUND_AO".to_string(), ShaderDefValue::Bool(true));
            }
            let result = composer.make_naga_module(NagaModuleDescriptor {
                source: include_str!("terrain.wgsl"),
                file_path: "terrain/terrain.wgsl",
                shader_defs: defs,
                ..Default::default()
            });
            if let Err(error) = result {
                panic!("{}", error.emit_to_string(&composer));
            }
        }
        let source = include_str!("terrain.wgsl");
        assert!(source.contains("authored_ao = mix(authored_ao, 1.0, coverage)"));
    }

    // GROUND-PBR: the photographed-set block compiles and validates both ways, so the default
    // (switch off, block compiled out) cannot break while tests only see it on, and the far-only
    // pipeline's override folds it away cleanly.
    #[test]
    fn ground_pbr_composes_and_validates_on_and_off() {
        use naga_oil::compose::{NagaModuleDescriptor, ShaderDefValue};
        for (on, plain) in [(false, false), (true, false), (true, true)] {
            let mut composer = crate::shaders::build_composer();
            let mut defs = std::collections::HashMap::new();
            if on {
                defs.insert("GROUND_PBR".to_string(), ShaderDefValue::Bool(true));
            }
            if plain {
                defs.insert("GROUND_PBR_PLAIN".to_string(), ShaderDefValue::Bool(true));
            }
            let module = match composer.make_naga_module(NagaModuleDescriptor {
                source: include_str!("terrain.wgsl"),
                file_path: "terrain/terrain.wgsl",
                shader_defs: defs,
                ..Default::default()
            }) {
                Ok(module) => module,
                Err(error) => panic!("GROUND_PBR={on}: {}", error.emit_to_string(&composer)),
            };
            naga::valid::Validator::new(naga::valid::ValidationFlags::all(), naga::valid::Capabilities::all())
                .validate(&module)
                .unwrap_or_else(|e| panic!("GROUND_PBR={on}: {e:?}"));
            let has = module.functions.iter().any(|(_, f)| f.name.as_deref() == Some("ground_pbr"));
            assert_eq!(has, on, "ground_pbr must exist exactly when GROUND_PBR is defined");
            // hex-tiling (gp_hex_tap) is called only when the plain A/B arm is not compiled; naga keeps
            // the declaration either way, so check the source split instead
            let src = include_str!("terrain.wgsl");
            assert!(src.contains("#ifdef GROUND_PBR_PLAIN"), "the plain arm must stay switchable");
        }
    }

    // GROUND-FAR-CONTRAST: the far patchwork composes and validates with and without the define, with and
    // without the photographed sets, and is absent from the default (off) shader.
    #[test]
    fn ground_far_contrast_composes_on_and_off() {
        use naga_oil::compose::{NagaModuleDescriptor, ShaderDefValue};
        for (gfc, pbr) in [(false, true), (true, true), (true, false)] {
            let mut composer = crate::shaders::build_composer();
            let mut defs = std::collections::HashMap::new();
            if pbr {
                defs.insert("GROUND_PBR".to_string(), ShaderDefValue::Bool(true));
                defs.insert("GROUND_PBR_FAR".to_string(), ShaderDefValue::Bool(true));
            }
            if gfc {
                defs.insert("GROUND_FAR_CONTRAST".to_string(), ShaderDefValue::Bool(true));
            }
            let module = match composer.make_naga_module(NagaModuleDescriptor {
                source: include_str!("terrain.wgsl"),
                file_path: "terrain/terrain.wgsl",
                shader_defs: defs,
                ..Default::default()
            }) {
                Ok(module) => module,
                Err(error) => panic!("GROUND_FAR_CONTRAST={gfc}: {}", error.emit_to_string(&composer)),
            };
            naga::valid::Validator::new(naga::valid::ValidationFlags::all(), naga::valid::Capabilities::all())
                .validate(&module)
                .unwrap_or_else(|e| panic!("GROUND_FAR_CONTRAST={gfc}: {e:?}"));
            let has = module.functions.iter().any(|(_, f)| f.name.as_deref() == Some("ground_far_contrast"));
            assert_eq!(has, gfc, "ground_far_contrast must exist exactly when GROUND_FAR_CONTRAST is defined");
            let ov = module.overrides.iter().any(|(_, o)| o.name.as_deref() == Some("gfc_strength"));
            assert_eq!(ov, gfc, "gfc_strength is declared only with the define (it is passed only then)");
        }
    }

    // GROUND-PBR-ROCK: the sand / rock dispatch, the wet shore and the steep projection compile and
    // validate with every neighbouring switch, and the hard kinds keep Tidewater's own ground under water.
    #[test]
    fn ground_pbr_snow_compiles_on_and_off() {
        // GROUND-PBR-SNOW: the snow set on the dynamic cover composes and validates with and without the define,
        // with and without the parallax
        use naga_oil::compose::{NagaModuleDescriptor, ShaderDefValue};
        for (snow, pom) in [(false, true), (true, false), (true, true)] {
            let mut composer = crate::shaders::build_composer();
            let mut defs = std::collections::HashMap::new();
            defs.insert("GROUND_PBR".to_string(), ShaderDefValue::Bool(true));
            for (on, name) in [(snow, "GROUND_PBR_SNOW"), (pom, "GROUND_PBR_POM")] {
                if on {
                    defs.insert(name.to_string(), ShaderDefValue::Bool(true));
                }
            }
            let module = match composer.make_naga_module(NagaModuleDescriptor {
                source: include_str!("terrain.wgsl"),
                file_path: "terrain/terrain.wgsl",
                shader_defs: defs,
                ..Default::default()
            }) {
                Ok(module) => module,
                Err(error) => panic!("SNOW={snow} POM={pom}: {}", error.emit_to_string(&composer)),
            };
            naga::valid::Validator::new(naga::valid::ValidationFlags::all(), naga::valid::Capabilities::all())
                .validate(&module)
                .unwrap_or_else(|e| panic!("SNOW={snow} POM={pom}: {e:?}"));
        }
    }

    // FOOTPRINT-POM: the print march composes and validates with and without its define, with and
    // without the grazing fade, and exists only under GROUND_PBR_POM_DENTS.
    #[test]
    fn ground_pom_footprint_dents_compile_on_and_off() {
        use naga_oil::compose::{NagaModuleDescriptor, ShaderDefValue};
        for (dents, graze) in [(false, true), (true, true), (true, false)] {
            let mut composer = crate::shaders::build_composer();
            let mut defs = std::collections::HashMap::new();
            defs.insert("GROUND_PBR".to_string(), ShaderDefValue::Bool(true));
            defs.insert("GROUND_PBR_POM".to_string(), ShaderDefValue::Bool(true));
            for (on, name) in [(dents, "GROUND_PBR_POM_DENTS"), (graze, "GROUND_PBR_POM_GRAZE")] {
                if on {
                    defs.insert(name.to_string(), ShaderDefValue::Bool(true));
                }
            }
            let module = match composer.make_naga_module(NagaModuleDescriptor {
                source: include_str!("terrain.wgsl"),
                file_path: "terrain/terrain.wgsl",
                shader_defs: defs,
                ..Default::default()
            }) {
                Ok(module) => module,
                Err(error) => panic!("DENTS={dents} GRAZE={graze}: {}", error.emit_to_string(&composer)),
            };
            naga::valid::Validator::new(naga::valid::ValidationFlags::all(), naga::valid::Capabilities::all())
                .validate(&module)
                .unwrap_or_else(|e| panic!("DENTS={dents} GRAZE={graze}: {e:?}"));
            let has = module.functions.iter().any(|(_, f)| f.name.as_deref() == Some("gd_depth"));
            assert_eq!(has, dents, "gd_depth must exist exactly under GROUND_PBR_POM_DENTS");
        }
    }

    #[test]
    fn ground_pbr_hard_kinds_compile_on_and_off() {
        use naga_oil::compose::{NagaModuleDescriptor, ShaderDefValue};
        for (hard, pom, plain) in [(false, true, false), (true, false, false), (true, true, false), (true, true, true)] {
            let mut composer = crate::shaders::build_composer();
            let mut defs = std::collections::HashMap::new();
            defs.insert("GROUND_PBR".to_string(), ShaderDefValue::Bool(true));
            for (on, name) in [(hard, "GROUND_PBR_HARD"), (pom, "GROUND_PBR_POM"), (plain, "GROUND_PBR_PLAIN")] {
                if on {
                    defs.insert(name.to_string(), ShaderDefValue::Bool(true));
                }
            }
            let module = match composer.make_naga_module(NagaModuleDescriptor {
                source: include_str!("terrain.wgsl"),
                file_path: "terrain/terrain.wgsl",
                shader_defs: defs,
                ..Default::default()
            }) {
                Ok(module) => module,
                Err(error) => panic!("HARD={hard} POM={pom} PLAIN={plain}: {}", error.emit_to_string(&composer)),
            };
            naga::valid::Validator::new(naga::valid::ValidationFlags::all(), naga::valid::Capabilities::all())
                .validate(&module)
                .unwrap_or_else(|e| panic!("HARD={hard} POM={pom} PLAIN={plain}: {e:?}"));
        }
        let src = include_str!("terrain.wgsl");
        assert!(src.contains("if (gp_has) { gk_hard = smoothstep(-0.6, 0.12, h_sea); }"));
    }

    // GROUND-POM: the parallax block compiles and validates on and off, with and without the hex
    // arm; the march exists exactly when GROUND_PBR_POM is defined (and only under GROUND_PBR), and
    // its self-shadow reaches the sun shadow only through the GROUND_PBR arm of `shadow`.
    #[test]
    fn ground_pom_compiles_on_and_off() {
        use naga_oil::compose::{NagaModuleDescriptor, ShaderDefValue};
        for (pbr, pom, plain) in [(true, false, false), (true, true, false), (true, true, true), (false, true, false)] {
            let mut composer = crate::shaders::build_composer();
            let mut defs = std::collections::HashMap::new();
            if pbr {
                defs.insert("GROUND_PBR".to_string(), ShaderDefValue::Bool(true));
            }
            if pom {
                defs.insert("GROUND_PBR_POM".to_string(), ShaderDefValue::Bool(true));
            }
            if plain {
                defs.insert("GROUND_PBR_PLAIN".to_string(), ShaderDefValue::Bool(true));
            }
            let module = match composer.make_naga_module(NagaModuleDescriptor {
                source: include_str!("terrain.wgsl"),
                file_path: "terrain/terrain.wgsl",
                shader_defs: defs,
                ..Default::default()
            }) {
                Ok(module) => module,
                Err(error) => panic!("PBR={pbr} POM={pom} PLAIN={plain}: {}", error.emit_to_string(&composer)),
            };
            naga::valid::Validator::new(naga::valid::ValidationFlags::all(), naga::valid::Capabilities::all())
                .validate(&module)
                .unwrap_or_else(|e| panic!("PBR={pbr} POM={pom} PLAIN={plain}: {e:?}"));
            let has = module.functions.iter().any(|(_, f)| f.name.as_deref() == Some("gp_pom"));
            assert_eq!(has, pbr && pom, "gp_pom must exist exactly under GROUND_PBR + GROUND_PBR_POM");
        }
        let src = include_str!("terrain.wgsl");
        // the march itself (gp_pom is the hex wrapper around it since GROUND-POM-ALL)
        let pom = src.split("fn gp_pom_hx(").nth(1).expect("gp_pom_hx").split("\n}\n").next().unwrap();
        // the march is bounded, refined, and samples explicit LODs (non-uniform control flow)
        assert!(pom.contains("for (var i = 0u; i < 50u; i++)"), "the march bound covers the 48 grazing steps");
        assert!(pom.contains("for (var j = 0u; j < 4u; j++)"));
        // the heights' mip follows the footprint's SHORT axis: the long one flattened the relief past 2-3 m
        assert!(pom.contains("let fs = min(length(gx * dims), length(gy * dims));"));
        assert!(!pom.contains("let fp = max("), "the long-axis mip averages the relief flat");
        assert!(!pom.contains("textureSample("), "no implicit-derivative samples inside the march");
        // its height is the ARH alpha, as the colour lookup's blend height
        assert!(src.contains("textureSampleLevel(ground[th], ground_samp, hx.uv0 + tws_rot(d, hx.a.x), lod).a"));
        assert!(src.contains("o.h = textureSampleGrad(ground[th], ground_samp, uv, gx, gy).rga;"));
        assert!(src.contains("canopy_sun_shadow(vec3<f32>(in.world_xz.x, world_y, in.world_xz.y))), gp_shadow)"));
    }

    // GROUND-POM-ALL: the steep side-projection march and the OFP layers' own relief compose and validate with
    // the hard kinds on and off, with the footprint dents and the plain (no hex) arm, and exist only under the define.
    #[test]
    fn ground_pom_all_compiles_on_and_off() {
        use naga_oil::compose::{NagaModuleDescriptor, ShaderDefValue};
        for (all, hard, dents, plain) in [
            (false, true, false, false),
            (true, true, false, false),
            (true, false, false, false),
            (true, true, true, false),
            (true, true, false, true),
        ] {
            let mut composer = crate::shaders::build_composer();
            let mut defs = std::collections::HashMap::new();
            defs.insert("GROUND_PBR".to_string(), ShaderDefValue::Bool(true));
            defs.insert("GROUND_PBR_POM".to_string(), ShaderDefValue::Bool(true));
            defs.insert("GROUND_PBR_POM_GRAZE".to_string(), ShaderDefValue::Bool(true));
            for (on, name) in [
                (all, "GROUND_POM_ALL"),
                (hard, "GROUND_PBR_HARD"),
                (dents, "GROUND_PBR_POM_DENTS"),
                (plain, "GROUND_PBR_PLAIN"),
            ] {
                if on {
                    defs.insert(name.to_string(), ShaderDefValue::Bool(true));
                }
            }
            let module = match composer.make_naga_module(NagaModuleDescriptor {
                source: include_str!("terrain.wgsl"),
                file_path: "terrain/terrain.wgsl",
                shader_defs: defs,
                ..Default::default()
            }) {
                Ok(module) => module,
                Err(error) => panic!("ALL={all} HARD={hard} DENTS={dents} PLAIN={plain}: {}", error.emit_to_string(&composer)),
            };
            naga::valid::Validator::new(naga::valid::ValidationFlags::all(), naga::valid::Capabilities::all())
                .validate(&module)
                .unwrap_or_else(|e| panic!("ALL={all} HARD={hard} DENTS={dents} PLAIN={plain}: {e:?}"));
            let has = module.global_variables.iter().any(|(_, g)| g.name.as_deref() == Some("ofp_rel_sh"));
            assert_eq!(has, all, "the OFP relief exists exactly under GROUND_POM_ALL");
        }
    }

    // A3-GROUND-POM: the authored surfaces' `_nopx` march composes and validates with and without the graze fade
    // and with the OFP grounds off, reads the height from RED (TexConvert.cfg: `channelSwizzleR = "A"; //height
    // field`), and exists only under its define.
    #[test]
    fn a3_ground_pom_compiles_on_and_off() {
        use naga_oil::compose::{NagaModuleDescriptor, ShaderDefValue};
        for (a3, graze, pbr) in [(false, true, true), (true, true, true), (true, false, true), (true, false, false)] {
            let mut composer = crate::shaders::build_composer();
            let mut defs = std::collections::HashMap::new();
            for (on, name) in [
                (pbr, "GROUND_PBR"),
                (pbr, "GROUND_PBR_POM"),
                (pbr, "GROUND_POM_ALL"),
                (graze, "GROUND_PBR_POM_GRAZE"),
                (a3, "A3_GROUND_POM"),
            ] {
                if on {
                    defs.insert(name.to_string(), ShaderDefValue::Bool(true));
                }
            }
            let module = match composer.make_naga_module(NagaModuleDescriptor {
                source: include_str!("terrain.wgsl"),
                file_path: "terrain/terrain.wgsl",
                shader_defs: defs,
                ..Default::default()
            }) {
                Ok(module) => module,
                Err(error) => panic!("A3={a3} GRAZE={graze} PBR={pbr}: {}", error.emit_to_string(&composer)),
            };
            naga::valid::Validator::new(naga::valid::ValidationFlags::all(), naga::valid::Capabilities::all())
                .validate(&module)
                .unwrap_or_else(|e| panic!("A3={a3} GRAZE={graze} PBR={pbr}: {e:?}"));
            let has = module.global_variables.iter().any(|(_, g)| g.name.as_deref() == Some("a3_pom_sh"));
            assert_eq!(has, a3, "the authored relief exists exactly under A3_GROUND_POM");
            // ARMA-GROUND-POM: the other generations' depth is an override of the same module
            let arma = module.overrides.iter().any(|(_, o)| o.name.as_deref() == Some("arma_pom_depth"));
            assert_eq!(arma, a3, "arma_pom_depth exists exactly under A3_GROUND_POM");
            // OFP-PERF-REGRESS: build_terrain_pipes passes a3_pom_live exactly when the define is on
            let live = module.overrides.iter().any(|(_, o)| o.name.as_deref() == Some("a3_pom_live"));
            assert_eq!(live, a3, "a3_pom_live exists exactly under A3_GROUND_POM");
        }
        let src = include_str!("terrain.wgsl");
        assert!(src.contains("textureSampleLevel(ground[a.tex], ground_samp, a.uv + a.jx * dw.x + a.jz * dw.y, a.lod).r"));
        assert!(src.contains("let slot_uv = terrain_uv(material.surface_uvs[i], 2u + i, material.uv_source_mask, surf_pos, surf_tile);"));
        // ARMA-GROUND-POM: the per-material flag is the C ABI's bit; every generation's relief top is the polygon
        // (A3-POM-SURFACE-TOP: the march never offsets by half the depth)
        let header = include_str!("../../../include/wgpu_renderer.hpp");
        assert!(header.contains("#define WGR_TERRAIN_UV_ARMA_POM 0x80000000u"));
        assert!(src.contains("const TERRAIN_UV_ARMA_POM: u32 = 0x80000000u;"));
        assert!(src.contains("let off = hit * dirw;"));
        assert!(!src.contains("a3_pom_h(a, b, (d - 0.5 * S)"), "no generation straddles the polygon any more");
    }

    #[test]
    fn native_ground_normals_use_raw_rg_and_skip_distant_fetches() {
        let src = include_str!("terrain.wgsl");
        let native = src.split("if (material.enfusion != 0u && tp.enfusion_ground > 0.0) {")
            .nth(1).unwrap().split("if (material.surface_count == 0u").next().unwrap();
        assert!(native.contains("material.tile_normal != 0u && detail_far < 1.0"));
        assert!(native.contains("let xy = packed.rg * 2.0"));
        assert!(!native.contains("srgb_to_linear(packed"));
        assert!(native.contains("vec3<f32>(-xy.x, xy.y,"));
        assert!(native.contains("clamp(tp.enfusion_ground, 0.0, 1.0)"));
        assert!(native.contains("return AuthoredCell(rgb, normal_ts, authored_ao, legacy_mud)"));
        assert!(native.contains("clamp(packed.a, 0.0, 1.0)"));
        assert!(src.contains("* normal_map_cavity(geometric_n, n) * authored_ao"));
        assert!(src.contains("authored_ao = c.ambient_occlusion"));
        assert!(src.contains("w11 * c11.ambient_occlusion"));
    }

    // RFG-065. The Enfusion block is read by OFFSET, not by name: a field added to the
    // WGSL struct in a different order than to the two Rust/C++ ones renders as the
    // wrong ground rather than as an error, which is the failure mode the existing size
    // assert exists to catch and cannot catch on its own. So pin the tail order too.
    #[test]
    fn the_shader_carries_the_enfusion_block_in_the_abi_order() {
        assert!(include_str!("terrain.wgsl").contains("#import terrain_material::{TerrainUv, TerrainMaterial, TERRAIN_SURFACE_SLOTS}"));
        let src = include_str!("../shaders/terrain_material.wgsl");
        let tail = src
            .split("surface_uvs: array<TerrainUv, 6>,")
            .nth(1)
            .expect("terrain.wgsl must declare the surface UV array");
        let fields: Vec<&str> = [
            "enfusion: u32,",
            "detail_scale: f32,",
            "middle: u32,",
            "middle_scale: f32,",
            "middle_blend: f32,",
            "detail_max: f32,",
            "detail_fade: f32,",
            "middle_color: vec3<f32>,",
        ]
        .into_iter()
        .collect();
        let mut at = 0usize;
        for field in fields {
            let found = tail[at..]
                .find(field)
                .unwrap_or_else(|| panic!("terrain.wgsl is missing `{field}` after surface_uvs"));
            at += found + field.len();
        }
        // 336 before the block, 48 after it: 32 of scalars, then MiddleColor on its own
        // 16-byte row (a WGSL vec3 aligns to 16). A skew here is silent on the GPU.
        assert_eq!(std::mem::size_of::<WgrTerrainMaterial>(), 384);
        assert_eq!(std::mem::offset_of!(WgrTerrainMaterial, middle_color), 368);
    }

    // The tint is a multiplier in LINEAR (RFG-071), and the ground blend runs in gamma
    // until the fold at the end of fs_main. If the multiply ever moves out of that
    // round-trip it becomes the "multiply in gamma" reading RFG-071 measured at 0.66x,
    // and Dirt_01's middle tile goes from 97/86/73 to 38/30/21.
    #[test]
    fn the_middle_tint_multiplies_in_linear_space() {
        let src = include_str!("terrain.wgsl");
        assert!(
            src.contains("ground_linear_to_srgb(srgb_to_linear(mid) * max(material.middle_color"),
            "MiddleColor must multiply the middle texel between a decode and a re-encode"
        );
    }

    #[test]
    fn legacy_normals_keep_ag_decode_cell_clamping_and_far_early_out() {
        let src = include_str!("terrain.wgsl");
        let helper = src.split("fn sample_legacy_normal(").nth(1).unwrap()
            .split("fn terrain_uv_gradient(").next().unwrap();
        assert!(helper.contains("vec2<f32>(texel.a, texel.g)"));
        assert!(helper.contains("material.surface_count != 0u"));
        assert!(helper.contains("tile_uv - cell"));
        assert!(helper.contains("material.legacy_detail_normal == 0u"));
        assert!(helper.contains("world_pos.xz * scale, world_ddx.xz * scale, world_ddy.xz * scale"));
        assert!(helper.contains("smoothstep(15.0, 35.0, length(view_pos))"));
        assert!(helper.contains("vec2<f32>(detail.a, detail.g)"));
        assert!(src.contains("material.legacy |= entry & CELL_CLAMPED;"));
        let far = src.split("if (far >= 0.999) {").nth(1).unwrap();
        let exit = far.find("return AuthoredCell(satellite,").unwrap();
        let normal = far.find("sample_legacy_normal(").unwrap();
        assert!(exit < normal, "far satmap must not sample detail normals");
    }

    // The master weight sits in the terrain params, not in a pipeline override, so the
    // dev panel can A/B it live. If it stops being read the switch becomes a no-op that
    // still moves in the UI.
    #[test]
    fn the_master_weight_is_a_per_frame_uniform_the_shader_reads() {
        let src = include_str!("terrain.wgsl");
        assert!(
            src.contains("enfusion_ground: f32,"),
            "TerrainParams must carry the master weight"
        );
        assert!(
            src.contains("tp.enfusion_ground > 0.0"),
            "the Enfusion ground branch must be gated on the per-frame weight"
        );
        assert!(
            src.contains("tp.enfusion_ground >= 0.999"),
            "full on must skip the legacy tap rather than blending against it"
        );
        // Zero-initialised, so no world that never sets it can take the branch.
        assert_eq!(std::mem::size_of::<WgrTerrainParams>(), 104);
    }
}

#[cfg(test)]
mod terrain_hole_tests {
    use naga_oil::compose::NagaModuleDescriptor;

    fn compose(source: &'static str, path: &'static str) -> naga::Module {
        let mut composer = crate::shaders::build_composer();
        let module = composer.make_naga_module(NagaModuleDescriptor {
            source,
            file_path: path,
            ..Default::default()
        });
        let module = match module {
            Ok(m) => m,
            Err(error) => panic!("{}", error.emit_to_string(&composer)),
        };
        naga::valid::Validator::new(naga::valid::ValidationFlags::all(), naga::valid::Capabilities::all())
            .validate(&module)
            .expect("shader validates");
        module
    }

    #[test]
    fn retained_cave_lighting_keeps_soft_ground_storage_out_of_fragments() {
        let module = compose(include_str!("../gfx3d/gpu_driven.wgsl"), "gfx3d/gpu_driven.wgsl");
        let info = naga::valid::Validator::new(
            naga::valid::ValidationFlags::all(), naga::valid::Capabilities::all())
            .validate(&module).expect("actual retained shader validates");
        let mut fragments = 0;
        let mut cave_used = false;
        for (index, entry) in module.entry_points.iter().enumerate() {
            if entry.stage != naga::ShaderStage::Fragment { continue; }
            fragments += 1;
            let usage = info.get_entry_point(index);
            let mut storage_count = 0;
            for (handle, global) in module.global_variables.iter() {
                let used = !usage[handle].is_empty();
                if matches!(global.space, naga::AddressSpace::Storage { .. }) && used {
                    storage_count += 1;
                }
                if let Some(binding) = &global.binding {
                    if binding.group == 4 && binding.binding == 2 {
                        assert!(!used, "soft ground is vertex-only in the retained layout");
                    }
                    if binding.group == 4 && binding.binding == 3 && used {
                        cave_used = true;
                    }
                }
            }
            assert!(storage_count <= 8, "actual fragment needs {storage_count} storage slots");
        }
        assert!(fragments > 0 && cave_used, "must exercise live retained cave lighting");
    }

    // Sinkhole W1: the hole test composes and validates in both shaders that use it.
    #[test]
    fn terrain_and_grass_compose_with_the_hole_test() {
        compose(include_str!("terrain.wgsl"), "terrain/terrain.wgsl");
        compose(include_str!("../grass/grass.wgsl"), "grass/grass.wgsl");
    }

    // The colour and prepass fragments must discard the same pixels, or the colour pass's depth-equal test
    // would draw ground over a hole wherever the prepass wrote depth.
    #[test]
    fn colour_and_prepass_both_discard_inside_holes() {
        let src = include_str!("terrain.wgsl");
        let colour = src.split("fn fs_terrain(").nth(1).unwrap();
        let prepass = src.split("fn fs_terrain_prepass(").nth(1).unwrap();
        assert!(colour[..colour.find("dpdx").unwrap()].contains("in_terrain_hole(in.world_pos + frame.cam_pos.xyz)"));
        assert!(prepass[..400].contains("in_terrain_hole(in.world_pos + frame.cam_pos.xyz)"));
        assert!(src.contains("@group(1) @binding(5) var<storage, read> holes: TerrainHoles;"));
    }

    #[test]
    fn grass_skips_holes_in_every_placement_pass() {
        let src = include_str!("../grass/grass.wgsl");
        assert_eq!(src.matches("if (in_terrain_hole(vec3<f32>(world_xz.x, y, world_xz.y))) { return; }").count(), 3);
        assert!(src.contains("@group(1) @binding(3) var<storage, read> holes: TerrainHoles;"));
    }

    // The underground sun test lives in the shared `shading` module; both object shaders that import it
    // must still compose and validate (they bind the conform heightmap group it reads).
    #[test]
    fn object_shaders_compose_with_the_underground_sun_test() {
        let src = include_str!("../shaders/shading.wgsl");
        assert!(src.contains("let underground_s = 1.0 - cave.x;"));
        assert!(src.contains("let underground_amb = mix(1.0, 0.03, underground_amb_s);"));
        let conform = include_str!("../shaders/conform.wgsl");
        assert!(conform.contains("fn cave_daylight(world: vec3<f32>) -> f32"));
        assert!(conform.contains("fn cave_daylight2(world: vec3<f32>) -> vec2<f32>"));
        assert!(conform.contains("@group(4) @binding(3) var<uniform> cave_openings: CaveOpenings;"));
        assert!(src.contains("* leaf_cavity * mix(mat.native_ao, 1.0, snow_cover) * underground_amb;"));
        compose(include_str!("../gfx3d/shader3d.wgsl"), "gfx3d/shader3d.wgsl");
        compose(include_str!("../gfx3d/gpu_driven.wgsl"), "gfx3d/gpu_driven.wgsl");
    }

    // A collapsed outline (zero-length edges) must never read as "inside everywhere".
    #[test]
    fn a_zero_length_edge_is_outside() {
        for src in [include_str!("terrain.wgsl"), include_str!("../grass/grass.wgsl")] {
            assert!(src.contains("if (dot(e.xy, e.xy) < 0.25 || e.x * xz.x + e.y * xz.y + e.z < 0.0) { inside = false; }"));
        }
    }

    #[test]
    fn the_hole_buffer_matches_the_shader_struct() {
        // vec4 header + 64 vec4 edges (terrain.wgsl, grass.wgsl), then WASSER-ZONEN's 16 zone lanes (conform.wgsl)
        assert_eq!(super::TERRAIN_HOLES_ZONES_AT * 4, 16 + 64 * 16);
        assert_eq!(super::TERRAIN_HOLES_BYTES, (16 + 64 * 16 + 16 * 16) as u64);
    }
}

#[cfg(test)]
mod hole_ceiling_tests;
#[cfg(test)]
mod parallel_pso_tests;
