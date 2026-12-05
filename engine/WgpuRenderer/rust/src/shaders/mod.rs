//! Shader composition via naga_oil.
//!
//! The 3D pipelines share a lot of WGSL — the group(0) frame/shadow bindings,
//! the cascaded-shadow kernel, GPU skinning, sun lighting. Rather than
//! copy-paste, the shared pieces live in the sibling `*.wgsl` files here as
//! naga_oil composable modules (`#define_import_path`), and the entry-point
//! shaders `#import` them. This module builds the composer and turns a composed
//! source into a `wgpu::ShaderModule`.
//!
//! Pipeline-overridable `override` constants stay in the entry shaders, never in
//! a shared module: naga_oil's own `override` keyword means virtual-function
//! override, so keeping them separate sidesteps the collision, and they survive
//! composition as ordinary naga `Override` entries (wgpu still applies them via
//! `PipelineCompilationOptions`).

use std::borrow::Cow;

#[cfg(test)]
mod shadow_tent_tests;
#[cfg(test)]
mod forest_shadow_band_tests;
#[cfg(test)]
mod canopy_go_tests;

#[cfg(test)]
mod rain_cover_tests;
#[cfg(test)]
mod weather_cover_tests;
#[cfg(test)]
mod snow_receiver_tests;

#[cfg(test)]
mod snow_material_tests;
#[cfg(test)]
mod tree_snow_tests;
#[cfg(test)]
mod eon_tests;
#[cfg(test)]
mod lamp_core_tests;

#[cfg(test)]
mod ground_puddles_tests;

#[cfg(test)]
mod mud_geometry_tests;
#[cfg(test)]
mod ground_road_tests;
#[cfg(test)]
mod ground_mesh_tests;
#[cfg(test)]
mod ground_wet_tests;
#[cfg(test)]
mod sand_geometry_tests;

use naga_oil::compose::{
    ComposableModuleDescriptor, Composer, NagaModuleDescriptor, ShaderLanguage,
};

/// Build a composer with every shared module registered. Registration order
/// matters: a module must be added before anything that `#import`s it — `shadow`
/// and `lighting` import `frame`.
// REN-OBJ-004: whether the device was created with SHADER_EARLY_DEPTH_TEST. Set once by the
// renderer before any shader is composed. When true the composer validates the
// EARLY_DEPTH_TEST capability and every module is composed with the EARLY_DEPTH define, which
// is what lets a shader carry an `@early_depth_test(force)` entry at all -- naga rejects the
// whole module otherwise, switch or no switch (which is how the first attempt took the game
// down at startup).
static EARLY_DEPTH_SUPPORTED: std::sync::OnceLock<bool> = std::sync::OnceLock::new();

pub fn set_early_depth_supported(on: bool) {
    let _ = EARLY_DEPTH_SUPPORTED.set(on);
}

pub fn early_depth_supported() -> bool {
    *EARLY_DEPTH_SUPPORTED.get().unwrap_or(&false)
}

/// UMBAU-B1: the 3D direct path's per-draw group (world/material, or the bone palette at a
/// per-draw dynamic offset) moves from group 1 to group 5, behind the bindless texture array
/// (group 2), the sampler array (3) and the conform heightmap (4); group 1 stays empty in those
/// two pipeline layouts. wgpu-core re-walks every bound group from the lowest re-set index on
/// the next draw (`Binder::assign_group` -> `flush_bindings_helper`), so with the palette at
/// group 1 each skinned draw re-registered every bindless texture: ~18 ms of `finish()` per
/// frame in the Everon firefight (docs/verification/wgpu-umbau-20261102.md A.7). Only binding
/// numbers move, no data. On by default; `WGR_OBJ_GROUP_LAST=0` = the old layout. Tests keep the
/// old layout unless the variable is `1` (their devices request 5 bind groups).
pub fn obj_group_last() -> bool {
    static V: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    *V.get_or_init(|| match std::env::var("WGR_OBJ_GROUP_LAST") {
        Ok(v) => v.trim() != "0",
        Err(_) => !cfg!(test),
    })
}

/// UMBAU-B1: the per-draw group's index in the 3D direct path's pipeline layouts.
pub fn obj_group() -> u32 {
    if obj_group_last() {
        5
    } else {
        1
    }
}

/// UMBAU-B1: the per-draw 3D shader as composed. With `obj_group_last` every `@group(1)` of
/// shader3d.wgsl becomes `@group(5)` and it imports `skin_last` (the skin module with its palette
/// at group 5) instead of `skin`; the shadow depth pass keeps `skin` at group 1. The WGSL files
/// stay as they are: naga_oil applies every `#define` of a shader to its imports even inside an
/// `#ifdef`, so a shader-side switch could not keep the shadow pass apart.
pub fn shader3d_source() -> &'static str {
    static SRC: std::sync::OnceLock<&'static str> = std::sync::OnceLock::new();
    SRC.get_or_init(|| {
        let src = include_str!("../gfx3d/shader3d.wgsl");
        if !obj_group_last() {
            return src;
        }
        Box::leak(obj_group_last_source(src).into_boxed_str())
    })
}

/// SKIN-PALETTE-ARRAY tests: the group-5 rewrite of shader3d.wgsl.
#[cfg(test)]
pub(crate) fn obj_group_last_source_for_tests(src: &str) -> String {
    obj_group_last_source(src)
}

/// UMBAU-B1: the rewrite behind `shader3d_source` (separate for the tests).
fn obj_group_last_source(src: &str) -> String {
    let out = src.replace("@group(1) ", "@group(5) ").replace("#import skin::", "#import skin_last::");
    debug_assert!(!out.contains("@group(1)"), "a group-1 declaration in shader3d.wgsl kept its index");
    out
}

/// UMBAU-M1 (measurement switch): LIGHT-SOFT (7e69b39) turned the local spot/point shadow filter
/// into PCSS -- per local light and pixel a 12-load blocker search plus up to 13 compare taps where
/// the old filter took 9. `WGR_LOCAL_PCSS=0` makes `local_source_radius` return 0, which skips the
/// search and takes the old 3x3 kernel (`soft_texels` stays 0): exactly the pre-LIGHT-SOFT local
/// shadow, so its cost can be measured in one build. Unset = the source as committed.
/// GRASS-LOOK2: default ON since the owner approved the round-3 look (2026-11-07);
/// `WGR_GRASS_LOOK2=0` turns it off. The C++ side reads the same variable to pick the look2 blade
/// layers (TerrainWgpu::UploadGrassBladeAtlas).
pub fn grass_look2() -> bool {
    std::env::var("WGR_GRASS_LOOK2").as_deref() != Ok("0")
}

/// GRASS-PLANTS round 3: `WGR_GRASS_LOOK2_GRADE=0` keeps LOOK2's round-1 colour (A/B only).
pub fn grass_look2_round1() -> bool {
    std::env::var("WGR_GRASS_LOOK2_GRADE").as_deref() == Ok("0")
}

/// GRASS-PLANTS: default ON since the owner approved the round-3 look (2026-11-07);
/// `WGR_GRASS_PLANTS=0` turns it off. Meadow plant cards in the near and mid rings (grass.wgsl
/// vs_grass_plant / vs_grass_plant_mid); the C++ side reads the same variable to append the plant
/// layers to the tuft atlas (TerrainWgpu::UploadGrassTuft). Off, the entry points are compiled out.
pub fn grass_plants() -> bool {
    std::env::var("WGR_GRASS_PLANTS").as_deref() != Ok("0")
}

/// COAST-ROCKS: the shore rocks and their water-side shading are switched on (on by default; OP_COAST_ROCKS=0 turns them off).
/// FOOTPRINT-POM: default ON since 2026-11-19 (owner: "mach ... standart"); WGR_FOOTPRINT_POM=0 off. Read by the terrain defines and
/// by the C++ upload (same variable), so the shader and the data are on together.
/// A3-GROUND-POM: the Arma 2 / Arma 3 terrain surfaces march their own `_nopx` height (terrain.wgsl
/// a3_pom_march). Default on; WGR_A3_GROUND_POM=0 compiles it out. Tests always compile it.
pub fn a3_ground_pom_on() -> bool {
    cfg!(test) || std::env::var("WGR_A3_GROUND_POM").as_deref() != Ok("0")
}

/// ARMA-GROUND-POM: the same march on the Arma 1 / Arma 2 / DayZ surface stacks (flagged per material,
/// TERRAIN_UV_ARMA_POM). Default on; WGR_ARMA_GROUND_POM=0 off for those worlds only (the C++ upload reads the
/// same variable, so the replaced height images go with it). Tests always compile it.
pub fn arma_ground_pom_on() -> bool {
    cfg!(test) || std::env::var("WGR_ARMA_GROUND_POM").as_deref() != Ok("0")
}

pub fn footprint_pom_on() -> bool {
    std::env::var("WGR_FOOTPRINT_POM").as_deref() != Ok("0")
}

/// GROUND-FAR-CONTRAST strength: WGR_GROUND_FAR_CONTRAST as a number (0..2), default 1.0 when unset (owner 2026-11-19: the A/B with more contrast is better); "0" turns it off.
/// > 0 compiles the far ground patchwork in (shader_defs) and is its `gfc_strength` (terrain/mod.rs).
pub fn ground_far_contrast_strength() -> f64 {
    std::env::var("WGR_GROUND_FAR_CONTRAST")
        .ok()
        .and_then(|v| v.trim().parse::<f64>().ok())
        .filter(|v| v.is_finite())
        .map(|v| v.clamp(0.0, 2.0))
        .unwrap_or(1.0)
}

/// EVERON-LOOK (owner 2026-11-21: "the grass ground texture is too saturated green, about 30 % down"): the share the
/// grass kind's ground colour (terrain.wgsl gp_grass_desat) and the OFP grass blades on it (grass.wgsl) are pulled
/// toward their own luminance. WGR_GROUND_GRASS_DESAT as a number (0..1), default 0.5 (owner 2026-11-21: 0.3 still too green, another 20 % out); "0" = before.
pub fn grass_ground_desat() -> f64 {
    std::env::var("WGR_GROUND_GRASS_DESAT")
        .ok()
        .and_then(|v| v.trim().parse::<f64>().ok())
        .filter(|v| v.is_finite())
        .map(|v| v.clamp(0.0, 1.0))
        .unwrap_or(0.5)
}

pub fn coast_rocks_on() -> bool {
    std::env::var("OP_COAST_ROCKS").as_deref() != Ok("0")
}

pub fn local_pcss_off() -> bool {
    static V: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    *V.get_or_init(|| std::env::var("WGR_LOCAL_PCSS").is_ok_and(|v| v.trim() == "0"))
}

pub fn lighting_source() -> &'static str {
    static SRC: std::sync::OnceLock<&'static str> = std::sync::OnceLock::new();
    SRC.get_or_init(|| {
        let src = include_str!("lighting.wgsl");
        if local_pcss_off() { Box::leak(local_pcss_off_source(src).into_boxed_str()) } else { src }
    })
}

fn local_pcss_off_source(src: &str) -> String {
    src.replacen(
        "    return clamp(start_atten * LOCAL_SOURCE_PER_METRE, LOCAL_SOURCE_MIN, LOCAL_SOURCE_MAX);",
        "    return 0.0 * start_atten; // UMBAU-M1: WGR_LOCAL_PCSS=0",
        1,
    )
}

#[test]
fn umbau_m1_local_pcss_off_rewrites_only_the_source_radius() {
    let src = include_str!("lighting.wgsl");
    let off = local_pcss_off_source(src);
    assert_ne!(off, src, "the radius line must exist, or the switch silently does nothing");
    assert!(off.contains("return 0.0 * start_atten;"));
    assert_eq!(off.len() as isize - src.len() as isize,
               "    return 0.0 * start_atten; // UMBAU-M1: WGR_LOCAL_PCSS=0".len() as isize
               - "    return clamp(start_atten * LOCAL_SOURCE_PER_METRE, LOCAL_SOURCE_MIN, LOCAL_SOURCE_MAX);".len() as isize);
}

/// UMBAU-B1: skin.wgsl as the importable module `skin_last`, palette at group 5.
fn skin_last_source() -> String {
    include_str!("skin.wgsl")
        .replacen("#define_import_path skin", "#define_import_path skin_last", 1)
        .replace("@group(1) @binding(0) var<", "@group(5) @binding(0) var<")
}

pub(crate) fn shader_defs() -> std::collections::HashMap<String, naga_oil::compose::ShaderDefValue> {
    let mut defs = std::collections::HashMap::new();
    // PERF-CELL-BLEND: WGR_TERR_BLEND_ALL=1 = read all four land cells' ground for every pixel off a
    // uniform cell (the old way; terrain.wgsl TERR_BLEND_ALL), for an A/B.
    if std::env::var("WGR_TERR_BLEND_ALL").map(|v| v.trim() == "1").unwrap_or(false) {
        defs.insert("TERR_BLEND_ALL".to_string(), naga_oil::compose::ShaderDefValue::Bool(true));
    }
    // Whole-world (Earth) shading exists only in a whole-world process. Without the define every
    // Earth path folds to a constant-false branch the driver removes, so the island game's sky and
    // object shaders carry none of it (unexecuted code still costs registers and occupancy).
    // Tests always compile them: they validate the Earth paths too.
    if cfg!(test) || std::env::var("POSEIDON_WHOLE_WORLD").as_deref() == Ok("1") {
        defs.insert("WHOLE_WORLD".to_string(), naga_oil::compose::ShaderDefValue::Bool(true));
        // EARTH-GROUND-POM (shader3d.wgsl egm_pom, 2026-11-21): the island ground's parallax march with
        // self-shadow on the Whole World ground materials. WGR_EARTH_GROUND_POM=0 compiles the old six-step search.
        if cfg!(test) || std::env::var("WGR_EARTH_GROUND_POM").as_deref() != Ok("0") {
            defs.insert("EARTH_GROUND_POM".to_string(), naga_oil::compose::ShaderDefValue::Bool(true));
        }
    }
    // CLOUD-MS: multiple-scattering octaves in the cloud march (sky.wgsl). On by default since the
    // owner signed it off from A/B captures (2026-10-25; cloud march cost equal within noise).
    // WGR_CLOUD_MS=0 compiles the clouds exactly as before.
    // LAWN (lawn/mod.rs): the parallax grass layer in the terrain shader, with its group 4. Always compiled:
    // WGR_LAWN=1 (polled per frame; the dev tools' Grass tab checkbox) switches it on, default off.
    if crate::lawn::compiled() {
        defs.insert("LAWN".to_string(), naga_oil::compose::ShaderDefValue::Bool(true));
    }
    // ... and on the Whole World ground (gfx3d shader3d.wgsl, group 4 bindings 9..13): a whole-world process only,
    // never in tests (lawn::tests composes it on its own).
    if crate::lawn::earth_compiled() {
        defs.insert("EARTH_LAWN".to_string(), naga_oil::compose::ShaderDefValue::Bool(true));
    }
    // EARTH-CITIES (earth_city/mod.rs, WGR_EARTH_CITIES=1, default off): the town plan's streets on the Whole World
    // ground, group 4 bindings 14..15. A whole-world process only, never in tests (earth_city::tests composes it).
    if crate::earth_city::compiled() {
        defs.insert("EARTH_CITIES".to_string(), naga_oil::compose::ShaderDefValue::Bool(true));
    }
    if std::env::var("WGR_CLOUD_MS").as_deref() != Ok("0") {
        defs.insert("CLOUD_MS".to_string(), naga_oil::compose::ShaderDefValue::Bool(true));
    }
    // look pack (2026-10-25), off by default until the owner picks it from A/B captures: TW_FOAM2
    // two-stage whitecaps (water_tw::foam2_enabled switches the FFT side with the same variable)
    for (var, def) in [("WGR_TW_FOAM2", "TW_FOAM2")] {
        if std::env::var(var).as_deref() == Ok("1") {
            defs.insert(def.to_string(), naga_oil::compose::ShaderDefValue::Bool(true));
        }
    }
    // signed off by the owner in game (2026-10-26), so on unless set to 0: CLOUD_DECK two-stream
    // light in thick cloud, SEA_SPECAA specular anti-aliasing of the sea's sun lobe, SEA_GLINTS the
    // sun's glitter on the sea (switched off at run time by the Water tab's "TW sun glitter")
    // SEA_HYDRO short waves bunched on crests and downwind faces, SEA_SMEAR froth trailing downwind
    // (both 2026-10-26; the Water tab's switches turn each off at run time), CLOUD_SHADE darker bases
    // on broken cloud (2026-10-26; the Sky tab's "Dark bases" scales it at run time), FOG_DITHER half a
    // slice of jitter on the layered fog lookup (2026-10-27, owner: "i still have the fog lines")
    for (var, def) in [("WGR_CLOUD_DECK", "CLOUD_DECK"), ("WGR_SEA_SPECAA", "SEA_SPECAA"), ("WGR_SEA_GLINTS", "SEA_GLINTS"), ("WGR_SEA_HYDRO", "SEA_HYDRO"), ("WGR_SEA_SMEAR", "SEA_SMEAR"), ("WGR_CLOUD_SHADE", "CLOUD_SHADE"), ("WGR_FOG_DITHER", "FOG_DITHER")] {
        if std::env::var(var).as_deref() != Ok("0") {
            defs.insert(def.to_string(), naga_oil::compose::ShaderDefValue::Bool(true));
        }
    }
    // VBS1R-FOG-SHADOW (grass.wgsl grass_sun_open, grass/mod.rs fog_shadow_lane): the layered fog dims the
    // grass's sun as it already dims the ground's. Off by default (a look change, owner A/B pending); compiled
    // out when off. Tests always compile it.
    if cfg!(test) || crate::grass::fog_shadow_enabled() {
        defs.insert("FOG_SHADOW".to_string(), naga_oil::compose::ShaderDefValue::Bool(true));
    }
    // REN-GI-011 / REN-GI-012 (gfx3d/gi_voxel.rs, gfx3d/ssgi.rs): the voxel scene the probe rays
    // march, and the screen-space GI term shade() reads. Both default OFF and compile out entirely
    // when off (code that never runs still costs occupancy); tests always compile them.
    if cfg!(test) || crate::gfx3d::gi_voxel::enabled_by_env() {
        defs.insert("GI_VOXEL".to_string(), naga_oil::compose::ShaderDefValue::Bool(true));
    }
    // GI-SKY-SHARE (shading.wgsl, gi_probes.wgsl): the room's sky occluders act on the probes' sky share
    // only. Off by default and when off the shader text is the old one exactly. Not forced in tests: the object-shader
    // backend test (gi_gather_survives_the_object_shader_backend) already fails on the trunk at the 16-texture
    // default limit (28 sampled textures), so it cannot vouch for the variant either way; the game's own pipeline
    // build at WGR_GI_SKY_SHARE=1 is the check.
    if crate::gfx3d::gi::sky_share_by_env() {
        defs.insert("GI_SKY_SHARE".to_string(), naga_oil::compose::ShaderDefValue::Bool(true));
    }
    // GI_SSGI is NOT forced in tests: it binds a 17th fragment texture in the camera group, past
    // the default device limit the tests run at. gi_voxel_and_ssgi_shaders_compose covers it.
    if crate::gfx3d::ssgi::enabled_by_env() {
        defs.insert("GI_SSGI".to_string(), naga_oil::compose::ShaderDefValue::Bool(true));
    }
    // SSR-ALL (gfx3d/ssr_all.rs): screen-space reflections on every non-classified surface,
    // binding 27. Not forced in tests (texture limit, as GI_SSGI); its knobs are always defined so
    // the value substitutions in frame.wgsl resolve either way.
    if crate::gfx3d::ssr_all::enabled_by_env() {
        defs.insert("SSR_ALL".to_string(), naga_oil::compose::ShaderDefValue::Bool(true));
    }
    {
        let (gloss, probe) = crate::gfx3d::ssr_all::consumer_knobs();
        defs.insert("SSR_ALL_GLOSS".to_string(), naga_oil::compose::ShaderDefValue::UInt((gloss * 100.0).round() as u32));
        defs.insert("SSR_ALL_PROBE".to_string(), naga_oil::compose::ShaderDefValue::UInt((probe * 100.0).round() as u32));
    }
    // SSS-BEND-001 (gfx3d/sss_bend.rs): the screen-space sun-shadow mask, binding 26. Not forced in
    // tests for the same texture-limit reason as GI_SSGI.
    if crate::gfx3d::sss_bend::enabled_by_env() {
        defs.insert("SSS_BEND".to_string(), naga_oil::compose::ShaderDefValue::Bool(true));
        // Owner 2026-11-10: on the 3.125 m relief terrain the screen-space march made the terrain shadow
        // ITSELF -- long hard black slivers (A/B: gone with WGR_SSS_BEND=0, unchanged at 6.25 m grid). The
        // terrain receives it only with WGR_SSS_BEND_TERRAIN=1; vegetation and grass keep it.
        if std::env::var("WGR_SSS_BEND_TERRAIN").as_deref() == Ok("1") {
            defs.insert("SSS_BEND_TERRAIN".to_string(), naga_oil::compose::ShaderDefValue::Bool(true));
        }
    }
    // SSS-ALL: every other surface reads the mask's .g (WGR_SSS_ALL=0 = ground-only). Its knobs are
    // always defined so a test composing with SSS_ALL resolves them.
    if crate::gfx3d::sss_bend::all_enabled() {
        defs.insert("SSS_ALL".to_string(), naga_oil::compose::ShaderDefValue::Bool(true));
        // HW-RT authoritative sun shadow: only on an RT device with WGR_RT_SHADOW=1 at launch (and the
        // mask it rides in). Without it no receiver compiles a line of it.
        if crate::gfx3d::rt_shadow::authoritative_compiled() {
            defs.insert("RT_SHADOW".to_string(), naga_oil::compose::ShaderDefValue::Bool(true));
        }
    }
    defs.insert("SSS_ALL_LEAF".to_string(), naga_oil::compose::ShaderDefValue::UInt(crate::gfx3d::sss_bend::all_leaf_pct()));
    defs.insert("SSS_ALL_MAX_Z".to_string(), naga_oil::compose::ShaderDefValue::UInt(crate::gfx3d::sss_bend::max_z_whole()));
    // GROVE-LOOK2 round 5 (frame.wgsl canopy_sky_ao_w): the canopy's sky occlusion also near the camera under
    // a closed canopy and on the probe / screen-space GI term. WGR_GROVE_CANOPY_GI = strength in percent
    // (default 55; the far term keeps its 85); 0 compiles the old term exactly. WGR_GROVE_CANOPY_GI_LEAF = the
    // same for leaves (default 40 since GROVE-LOOK2 round 7, when the narrower forest-grown crowns let more sun
    // into the stand and the canopy seen from below lifted; 0 = leaves keep the old term). Tests always compile it.
    // Round 8 (sparser crowns, docs/handover/GROVE-LOOK2.md): GI 55 -> 30 (the shaded floor 150 m in was ~4x darker
    // than the reference's; 30 lifts it ~1.6x and keeps it dark) and LEAF 40 -> 60 (holds the brighter look-up).
    {
        let pct = |var: &str, default: u32| {
            std::env::var(var).ok().and_then(|v| v.trim().parse::<u32>().ok()).map(|v| v.min(100)).unwrap_or(default)
        };
        let gi = if cfg!(test) { 55 } else { pct("WGR_GROVE_CANOPY_GI", 30) };
        if gi > 0 {
            defs.insert("GROVE_CANOPY_GI".to_string(), naga_oil::compose::ShaderDefValue::UInt(gi));
            defs.insert(
                "GROVE_CANOPY_GI_LEAF".to_string(),
                naga_oil::compose::ShaderDefValue::UInt(pct("WGR_GROVE_CANOPY_GI_LEAF", 60)),
            );
        }
    }
    // FOREST-SHADOW-BAND (frame.wgsl canopy_sun_shadow / forest_shadow_handover, shader3d WW-CANOPY-SHADE): past
    // the first cascade the floor under a dense canopy takes the crowns' mean shade. WGR_FOREST_SHADOW_BAND = its
    // strength in percent (default 85, the WW-CANOPY-SUN cap; 0 compiles the old terms exactly);
    // WGR_FOREST_SHADOW_TIER = the cascade it takes over after (default 0, clamped to the cascades present);
    // WGR_FOREST_SHADOW_NEAR = metres from which it also comes in by distance, full at twice that (default 12).
    {
        let (pct, tier) = forest_shadow_band_from(
            std::env::var("WGR_FOREST_SHADOW_BAND").ok().as_deref(),
            std::env::var("WGR_FOREST_SHADOW_TIER").ok().as_deref(),
        );
        if cfg!(test) || pct > 0 {
            defs.insert("FOREST_SHADOW_BAND".to_string(), naga_oil::compose::ShaderDefValue::UInt(pct.max(1)));
            defs.insert("FOREST_SHADOW_TIER".to_string(), naga_oil::compose::ShaderDefValue::UInt(tier));
            let near = std::env::var("WGR_FOREST_SHADOW_NEAR").ok().and_then(|v| v.trim().parse::<u32>().ok())
                .map_or(12, |v| v.clamp(1, 2000));
            defs.insert("FOREST_SHADOW_NEAR".to_string(), naga_oil::compose::ShaderDefValue::UInt(near));
        }
    }
    // EARTH-FAR-UNDERSTORY (shader3d.wgsl earth_material_ground; SI-DEEP-AUDIT WP8): WGR_EARTH_FAR_UNDERSTORY=1, far
    // wetland takes its reeds' colour in stands. Default off. Tests compile it.
    if cfg!(test) || std::env::var("WGR_EARTH_FAR_UNDERSTORY").ok().is_some_and(|v| v.trim() == "1") {
        defs.insert("EARTH_FAR_UNDERSTORY".to_string(), naga_oil::compose::ShaderDefValue::Bool(true));
    }
    // EARTH-SAND-SEAS (shader3d.wgsl earth_sand_sea / earth_ground_materials; SI-DEEP-AUDIT WP10): WGR_EARTH_SAND_SEAS=1,
    // the bare ground inside the 24 great sand seas becomes clean dune sand of the erg's colour, without rock, with
    // wind ripples near. Default off. Tests compile it.
    if cfg!(test) || std::env::var("WGR_EARTH_SAND_SEAS").ok().is_some_and(|v| v.trim() == "1") {
        defs.insert("EARTH_SAND_SEAS".to_string(), naga_oil::compose::ShaderDefValue::Bool(true));
    }
    // EARTH-WEATHER-MAP (sky.wgsl earth_planet_cloud, sky/weather.rs; SI-DEEP-AUDIT WP7): WGR_EARTH_WEATHER_MAP=1, the
    // globe's clouds from a prebuilt weather map (fronts, cyclones, decks, the ITCZ) instead of noise and three
    // latitude bands. Default off. Tests compile it.
    if cfg!(test) || crate::sky::weather::enabled() {
        defs.insert("EARTH_WEATHER_MAP".to_string(), naga_oil::compose::ShaderDefValue::Bool(true));
    }
    // CLOUD-AUREOLE (sky.wgsl cs_cloud_shadow; SI-DEEP-AUDIT WP4c): WGR_CLOUD_AUREOLE=1, the ground's cloud shadow
    // as beam plus aureole (soft edges, dark cores). Default off. Tests compile it.
    if cfg!(test) || std::env::var("WGR_CLOUD_AUREOLE").ok().is_some_and(|v| v.trim() == "1") {
        defs.insert("CLOUD_AUREOLE".to_string(), naga_oil::compose::ShaderDefValue::Bool(true));
    }
    // CLOUD-DRAINE (sky.wgsl cloud_droplet_phase; SI-DEEP-AUDIT WP4a): WGR_CLOUD_DRAINE = the cloud droplets' diameter in
    // micrometres (5..50; 10..20 for cumulus). Unset or 0 = off, the two HG lobes exactly. Tests compile it (at 15).
    {
        let d = cloud_draine_from(std::env::var("WGR_CLOUD_DRAINE").ok().as_deref());
        if cfg!(test) || d > 0 {
            defs.insert("CLOUD_DRAINE".to_string(), naga_oil::compose::ShaderDefValue::UInt(if d > 0 { d } else { 15 }));
        }
    }
    // CLOUD-SURFING ports (sky.wgsl march_clouds / cloud_density; see design notes): each
    // behind its own switch, all default OFF (owner A/B), set to 1 to compile in. Tests compile every one.
    // CLOUD_WORLEY is default ON since 2026-12-05 (owner chose it from the A/B); WGR_CLOUD_WORLEY=0 turns it off.
    for (var, def) in [("WGR_CLOUD_ORIENT", "CLOUD_ORIENT"), ("WGR_CLOUD_VIS", "CLOUD_VIS")] {
        if cfg!(test) || std::env::var(var).as_deref() == Ok("1") {
            defs.insert(def.to_string(), naga_oil::compose::ShaderDefValue::Bool(true));
        }
    }
    if cfg!(test) || cloud_worley_enabled() {
        defs.insert("CLOUD_WORLEY".to_string(), naga_oil::compose::ShaderDefValue::Bool(true));
    }
    // CANOPY-GO (canopy_go.wgsl; frame.wgsl forest_floor_shade): WGR_FOREST_SHADOW_GO = the crowns' height over their
    // width in percent (25..400). Unset or 0 = off, the old curve exactly. Tests compile it (at 150).
    {
        let aspect = forest_shadow_go_from(std::env::var("WGR_FOREST_SHADOW_GO").ok().as_deref());
        if cfg!(test) || aspect > 0 {
            defs.insert(
                "FOREST_SHADOW_GO".to_string(),
                naga_oil::compose::ShaderDefValue::UInt(if aspect > 0 { aspect } else { 150 }),
            );
        }
    }
    // GROVE-LEAF-SPEC (shading.wgsl, grove_light 1): a soft GGX sun glint on Grove leaves. On by default (owner, 2026-11-25): WGR_GROVE_LEAF_SPEC=0 compiles it out, WGR_GROVE_LEAF_SPEC_GAIN scales it (default 1.0,
    // 0..8). Tests compile it.
    {
        let on = std::env::var("WGR_GROVE_LEAF_SPEC").as_deref() != Ok("0");
        if cfg!(test) || on {
            let gain = std::env::var("WGR_GROVE_LEAF_SPEC_GAIN").ok().and_then(|v| v.trim().parse::<f32>().ok())
                .filter(|v| v.is_finite() && *v >= 0.0).map(|v| v.min(8.0)).unwrap_or(1.0);
            defs.insert("GROVE_LEAF_SPEC".to_string(), naga_oil::compose::ShaderDefValue::UInt((gain * 100.0).round() as u32));
        }
    }
    // OFP-GLARE (shading.wgsl ofp_glint): VEG_SPEC = a soft GGX sun glint on OFP's own vegetation cutouts, DEFAULT_SPEC = on
    // unclassified per-draw surfaces that had no specular power. Default ON; WGR_VEG_SPEC=0 / WGR_DEFAULT_SPEC=0 compile
    // them out, *_GAIN scales (default 1.0, 0..8). Tests compile both.
    for (name, var, gvar) in [("VEG_SPEC", "WGR_VEG_SPEC", "WGR_VEG_SPEC_GAIN"), ("DEFAULT_SPEC", "WGR_DEFAULT_SPEC", "WGR_DEFAULT_SPEC_GAIN")] {
        if cfg!(test) || std::env::var(var).as_deref() != Ok("0") {
            let gain = std::env::var(gvar).ok().and_then(|v| v.trim().parse::<f32>().ok())
                .filter(|v| v.is_finite() && *v >= 0.0).map(|v| v.min(8.0)).unwrap_or(1.0);
            defs.insert(name.to_string(), naga_oil::compose::ShaderDefValue::UInt((gain * 100.0).round() as u32));
        }
    }
    // REFLECT-VOL (gfx3d/reflect_volume.rs): reflection misses march the voxel scene, then the
    // probes, then the sky. Default off (WGR_REFLECT_VOLUME=1); compiled out when off; tests always
    // compile it, and the object pipelines' group 1 carries its bindings exactly then.
    if crate::gfx3d::reflect_volume::compiled() {
        defs.insert("REFLECT_VOLUME".to_string(), naga_oil::compose::ShaderDefValue::Bool(true));
    }
    // EON_DIFFUSE: the EON rough-diffuse sun term on objects and terrain (lighting.wgsl). Signed off by
    // the owner from A/B captures (2026-10-31: "Yes, default on"); WGR_EON=0 compiles plain Lambert.
    if std::env::var("WGR_EON").as_deref() != Ok("0") {
        defs.insert("EON_DIFFUSE".to_string(), naga_oil::compose::ShaderDefValue::Bool(true));
    }
    // GROUND-FAR-CONTRAST (terrain.wgsl ground_far_contrast, 2026-11-18): a field / patch patchwork of brightness
    // and hue on the ground from ~40 m out (owner: Everon from 150 m "far too flat"). Off until the owner has seen
    // the A/B: WGR_GROUND_FAR_CONTRAST=1 (its value is the strength, 0..2; terrain/mod.rs `gfc_strength`).
    // Compiled out otherwise; tests compile it.
    if cfg!(test) || ground_far_contrast_strength() > 0.0 {
        defs.insert("GROUND_FAR_CONTRAST".to_string(), naga_oil::compose::ShaderDefValue::Bool(true));
    }
    // A3-GROUND-POM (terrain.wgsl a3_pom_march, 2026-11-21, owner: parallax on the Arma 3 maps' own ground): the
    // authored TerrainSNX / TerrainX surfaces march their own `_nopx` height. Independent of GROUND-PBR (those
    // sets never cover an authored layer). Default ON; WGR_A3_GROUND_POM=0 compiles it out. Tests compile it.
    // ARMA-GROUND-POM shares the march: the define is on when either switch is, and the off one's depth is 0.
    if a3_ground_pom_on() || arma_ground_pom_on() {
        defs.insert("A3_GROUND_POM".to_string(), naga_oil::compose::ShaderDefValue::Bool(true));
    }
    // GROUND-PBR (terrain.wgsl ground_pbr): photographed ground sets tiled in metres, per surface kind
    // (forest floor first). Default ON since 2026-11-06 (owner, from the captures: "Yes, deploy on",
    // with the hex anti-tiling); WGR_GROUND_PBR=0 compiles it out of the terrain shader entirely, and
    // TerrainWgpu.cpp then binds none of its layers. Tests always compile it.
    if cfg!(test) || std::env::var("WGR_GROUND_PBR").as_deref() != Ok("0") {
        defs.insert("GROUND_PBR".to_string(), naga_oil::compose::ShaderDefValue::Bool(true));
        // WGR_GROUND_PBR_HEX=0: each set sampled once instead of through hex-tiling (the A/B of
        // the anti-tiling's cost and look)
        if !cfg!(test) && std::env::var("WGR_GROUND_PBR_HEX").as_deref() == Ok("0") {
            defs.insert("GROUND_PBR_PLAIN".to_string(), naga_oil::compose::ShaderDefValue::Bool(true));
        }
        // GROUND-POM (terrain.wgsl gp_pom): parallax occlusion with self-shadowing on the sets'
        // height, within ~20 m. On by default since 2026-11-06 (owner, from the captures: "Yes, turn
        // on"); WGR_GROUND_POM=0 turns it off. Tests always compile it (and
        // terrain::tests::ground_pom_compiles_on_and_off both arms).
        if cfg!(test) || std::env::var("WGR_GROUND_POM").as_deref() != Ok("0") {
            defs.insert("GROUND_PBR_POM".to_string(), naga_oil::compose::ShaderDefValue::Bool(true));
            // GROUND-POM-ALL (2026-11-19, owner: "I want ALL ground textures to have it"): parallax on the
            // steep side projection of the rock sets (Malden's mountains) and on every OFP layer no
            // photographed set covers, from a relief derived from the layer itself (TerrainWgpu.cpp).
            // Default ON; WGR_GROUND_POM_ALL=0 compiles it out (and TerrainWgpu.cpp binds no relief).
            if cfg!(test) || std::env::var("WGR_GROUND_POM_ALL").as_deref() != Ok("0") {
                defs.insert("GROUND_POM_ALL".to_string(), naga_oil::compose::ShaderDefValue::Bool(true));
            }
            // GROUND-POM-GRAZE (2026-11-09): the relief fades with the grazing angle and the march takes
            // more steps there (the gravel's vertical POM curtains). Default ON; WGR_GROUND_POM_GRAZE=0 off.
            if cfg!(test) || std::env::var("WGR_GROUND_POM_GRAZE").as_deref() != Ok("0") {
                defs.insert("GROUND_PBR_POM_GRAZE".to_string(), naga_oil::compose::ShaderDefValue::Bool(true));
            }
            // FOOTPRINT-POM (2026-11-18): boot prints and vehicle tracks press into the parallax relief
            // (terrain.wgsl gd_*; the prints from TerrainWgpu.cpp). Off by default until the owner has seen
            // the A/B: WGR_FOOTPRINT_POM=1 compiles it in (and the C++ side uploads the prints).
            if cfg!(test) || footprint_pom_on() {
                defs.insert("GROUND_PBR_POM_DENTS".to_string(), naga_oil::compose::ShaderDefValue::Bool(true));
            }
        }
        // GROUND-PBR-FAR (2026-11-09, owner: "can those textures not work from afar as well?"): the
        // sets carry on past their near distance into the far terrain (the hex taps to 2.5x the near
        // distance, the sets' mean colours beyond) instead of handing over to the Tidewater cover and
        // far kind colours. Default ON; WGR_GROUND_PBR_FAR=0 restores the hand-over. Tests compile it.
        if cfg!(test) || std::env::var("WGR_GROUND_PBR_FAR").as_deref() != Ok("0") {
            defs.insert("GROUND_PBR_FAR".to_string(), naga_oil::compose::ShaderDefValue::Bool(true));
        }
        // GROUND-PBR-FAR-VAR: the far mean keeps the photo's macro variation (plain isotropic taps).
        // Default ON; WGR_GROUND_PBR_FAR_VAR=0 gives the flat mean.
        if cfg!(test) || std::env::var("WGR_GROUND_PBR_FAR_VAR").as_deref() != Ok("0") {
            defs.insert("GROUND_PBR_FAR_VAR".to_string(), naga_oil::compose::ShaderDefValue::Bool(true));
        }
        // GROUND-PBR-ROCK (2026-11-07): photographed sets on the rock, gravel and sand kinds -- the
        // sand / rock dispatch to the set, the wet shore band and the steep (side) projection. Off by
        // default until the owner has seen the captures: WGR_GROUND_PBR_ROCK / _GRAVEL / _SAND = 1 each
        // (TerrainWgpuGroundPbr.cpp binds that kind's set), WGR_GROUND_PBR_HARD=1 all three. Compiled
        // out otherwise, so the default terrain pays nothing for it (shader-occupancy-dominates).
        // Rock and gravel default ON since 2026-11-07 (owner saw the sheets): compiled in unless both are "0".
        let opt_in = ["WGR_GROUND_PBR_HARD", "WGR_GROUND_PBR_SAND"]
            .iter()
            .any(|k| std::env::var(k).as_deref() == Ok("1"));
        let default_on = ["WGR_GROUND_PBR_ROCK", "WGR_GROUND_PBR_GRAVEL", "WGR_GROUND_PBR_SAND"]
            .iter()
            .any(|k| !std::env::var(k).as_deref().is_ok_and(|v| v.starts_with('0')));
        let hard = opt_in || default_on;
        if cfg!(test) || hard {
            defs.insert("GROUND_PBR_HARD".to_string(), naga_oil::compose::ShaderDefValue::Bool(true));
        }
        // GROUND-PBR-SNOW (2026-11-07): the photographed snow set on the dynamic snow cover (terrain.wgsl snow_pbr).
        // Off by default until the owner has seen the captures: WGR_GROUND_PBR_SNOW=1. Compiled out otherwise.
        if cfg!(test) || std::env::var("WGR_GROUND_PBR_SNOW").is_ok_and(|v| v.starts_with('1')) {
            defs.insert("GROUND_PBR_SNOW".to_string(), naga_oil::compose::ShaderDefValue::Bool(true));
        }
    }
    // COAST-ROCKS (2026-11-07): the wet waterline on objects in the sea (shading.wgsl) and the foam where the sea
    // meets them (tw_water.wgsl), with the shore rocks the engine lays (CoastRocks.cpp). Off by default until the
    // owner has seen the captures: OP_COAST_ROCKS=1 (WGR_COAST_WET=0 keeps the rocks without it). Tests always
    // compile it (shaders::tests::coast_rocks_compiles_on_and_off).
    if cfg!(test) || (coast_rocks_on() && std::env::var("WGR_COAST_WET").as_deref() != Ok("0")) {
        defs.insert("COAST_ROCKS".to_string(), naga_oil::compose::ShaderDefValue::Bool(true));
    }
    // OBJECT-POM (the development guidelines 1f2): parallax on `objectpom` objects (the shore rocks, the forest floor's stones), height
    // in their normal map's R. Off by default until the owner has seen captures: WGR_OBJECT_POM=1, or with the coast
    // rocks (OP_COAST_ROCKS=1). Tests always compile it.
    if cfg!(test) || coast_rocks_on() || std::env::var("WGR_OBJECT_POM").as_deref() == Ok("1") {
        defs.insert("OBJECT_POM".to_string(), naga_oil::compose::ShaderDefValue::Bool(true));
    }
    // ROOF-ANTITILE (OFP-BUILDINGS-V2): per-course random rows and a macro variation on catalogue roofs laid per face
    // (gpu_driven.wgsl align_downslope_uv / align_macro). Default ON; WGR_ROOF_ANTITILE=0 compiles it out. Tests
    // always compile it.
    if cfg!(test) || std::env::var("WGR_ROOF_ANTITILE").as_deref() != Ok("0") {
        defs.insert("ROOF_ANTITILE".to_string(), naga_oil::compose::ShaderDefValue::Bool(true));
    }
    // BARK-POM (gpu_driven.wgsl bark_pom_uv): parallax on the generated forest trees' bark, near only.
    // Default ON (owner preview); WGR_BARK_POM=0 compiles it out. Tests always do.
    if cfg!(test) || std::env::var("WGR_BARK_POM").as_deref() != Ok("0") {
        defs.insert("BARK_POM".to_string(), naga_oil::compose::ShaderDefValue::Bool(true));
    }
    // OFP-MATERIALS (gpu_driven.wgsl ofp_*): an OFP surface's family material and its own PBR map (the SMDI lane read
    // as AO / roughness / metal), per-texel roughness and cavity derived from the albedo where it has no map. Off by
    // default until the owner has seen the A/B: WGR_OFP_MATERIALS=1 (the C++ side fills the lanes with the same switch).
    // Default ON since 2026-11-25 (owner: "all OFP textures should have specular from their roughness map");
    // WGR_OFP_MATERIALS=0 compiles it out.
    let ofp_materials = std::env::var("WGR_OFP_MATERIALS").as_deref() != Ok("0");
    if cfg!(test) || ofp_materials {
        defs.insert("OFP_MATERIALS".to_string(), naga_oil::compose::ShaderDefValue::Bool(true));
    }
    // GGX-ALL (gpu_driven.wgsl ggx_all_*, shading.wgsl REFLECT_CLASS_PBR): every retained surface through one GGX
    // BRDF (Filament's: height-correlated Smith, Schlick, multiple-scattering energy compensation), specular
    // anti-aliasing (Tokuyoshi-Kaplanyan normal-variance widening), specular occlusion from GTAO (Lagarde), and
    // SMDI's B read as gloss (Arma: power = specularPower * B). Off by default: WGR_GGX_ALL=1. WGR_GGX_GROUND=0
    // keeps the dry ground without its GGX sun lobe while the rest is on.
    // Default ON since 2026-11-25; WGR_GGX_ALL=0 compiles it out (OFP sections keep GGX while OFP_MATERIALS is on:
    // GGX_ANY).
    let ggx_all = std::env::var("WGR_GGX_ALL").as_deref() != Ok("0");
    if cfg!(test) || ofp_materials || ggx_all {
        defs.insert("GGX_ANY".to_string(), naga_oil::compose::ShaderDefValue::Bool(true));
    }
    if cfg!(test) || ggx_all {
        defs.insert("GGX_ALL".to_string(), naga_oil::compose::ShaderDefValue::Bool(true));
        if cfg!(test) || std::env::var("WGR_GGX_GROUND").as_deref() != Ok("0") {
            defs.insert("GGX_GROUND".to_string(), naga_oil::compose::ShaderDefValue::Bool(true));
            // GGX-GROUND-ALL (terrain.wgsl ground_class_rough): ground WITHOUT an ARH roughness map (retail OFP and
            // Arma layers, native Reforger surfaces) gets the same sun lobe from a roughness derived from its albedo
            // class. Default ON; WGR_GGX_GROUND_ALL=0 = the photographed sets only.
            if cfg!(test) || std::env::var("WGR_GGX_GROUND_ALL").as_deref() != Ok("0") {
                defs.insert("GGX_GROUND_ALL".to_string(), naga_oil::compose::ShaderDefValue::Bool(true));
                let gain = std::env::var("WGR_GGX_GROUND_ALL_GAIN").ok().and_then(|v| v.trim().parse::<u32>().ok()).unwrap_or(100).min(1000);
                defs.insert("GGX_GROUND_ALL_GAIN".to_string(), naga_oil::compose::ShaderDefValue::UInt(gain));
                // permille: 0 = the albedo class (owner 2026-11-27); 1..1000 = 0.001..1
                let rough = std::env::var("WGR_GGX_GROUND_ALL_ROUGH").ok().and_then(|v| v.trim().parse::<u32>().ok()).unwrap_or(0).min(1000);
                defs.insert("GGX_GROUND_ALL_ROUGH".to_string(), naga_oil::compose::ShaderDefValue::UInt(rough));
                // permille: the roughness wet soil moves toward (owner: wet ground more reflective); 0 = off
                let wet = std::env::var("WGR_GGX_GROUND_WET_ROUGH").ok().and_then(|v| v.trim().parse::<u32>().ok()).unwrap_or(150).min(1000);
                defs.insert("GGX_GROUND_WET_ROUGH".to_string(), naga_oil::compose::ShaderDefValue::UInt(wet));
                // OFP-GROUND-PBR (2026-11-28): retail OFP layers read the ARH derived from their own image (@OP_RetailHD,
                // TerrainWgpu.cpp binds it on the layer's `mask` lane): its per-texel roughness replaces the albedo
                // class and its floor. Default ON; WGR_OFP_GROUND_PBR=0 compiles it out (and nothing is bound).
                if cfg!(test) || std::env::var("WGR_OFP_GROUND_PBR").as_deref() != Ok("0") {
                    defs.insert("OFP_GROUND_ARH".to_string(), naga_oil::compose::ShaderDefValue::Bool(true));
                    // OFP-GROUND-RELIEF (2026-11-29): the ARH alpha's cavity on the layer's albedo, percent (default
                    // 100; 0 = before, and the setting for a v1 @OP_RetailHD, whose alpha is the height)
                    let cav = std::env::var("WGR_OFP_GROUND_CAVITY").ok().and_then(|v| v.trim().parse::<u32>().ok()).unwrap_or(100).min(200);
                    defs.insert("OFP_GROUND_CAVITY".to_string(), naga_oil::compose::ShaderDefValue::UInt(cav));
                }
                if std::env::var("WGR_GGX_GROUND_ALL_PROOF").as_deref() == Ok("1") {
                    defs.insert("GGX_GROUND_ALL_PROOF".to_string(), naga_oil::compose::ShaderDefValue::Bool(true));
                }
            }
        }
        // OFP-MATERIALS debug views (gpu_driven.wgsl): WGR_OFP_MATERIALS_DEBUG=1 roughness, =2 the sun's GGX specular.
        match std::env::var("WGR_OFP_MATERIALS_DEBUG").as_deref() {
            Ok("1") => { defs.insert("OFP_DEBUG_ROUGH".to_string(), naga_oil::compose::ShaderDefValue::Bool(true)); }
            Ok("2") => { defs.insert("OFP_DEBUG_SPEC".to_string(), naga_oil::compose::ShaderDefValue::Bool(true)); }
            _ => {}
        }
    }
    // FOREST-LEAF-LOOK (gpu_driven.wgsl): leaf albedo variation, backlight and a waxy sun sheen on the
    // generated forest trees' leaves (`forestinterior` sections only, i.e. only with OP_FOREST_TREES=1).
    // On by default; WGR_FOREST_LEAF_LOOK=0 compiles it out. Tests always compile it.
    if cfg!(test) || std::env::var("WGR_FOREST_LEAF_LOOK").as_deref() != Ok("0") {
        defs.insert("FOREST_LEAF_LOOK".to_string(), naga_oil::compose::ShaderDefValue::Bool(true));
    }
    // FAR-FOREST look (gpu_driven.wgsl Grove crowns past ~110 m, forest_vox/vox.wgsl, frame.wgsl apply_fog): the
    // SmartImposter port (MIT, SamG-Coder), one switch per gap, all off by default: WGR_FAR_FOREST_CONTRAST=1 (sky
    // fill under the sun), _HUE=1 (yellow-green), _VARY=1 (crown-to-crown tint), _AERIAL=1 (Rayleigh haze past
    // 100 m), _CANOPY_AO=1 (forest floor and crown gaps under far canopy). Tests always compile all four.
    let mut far_forest_any = false;
    for (env, def) in [
        ("WGR_FAR_FOREST_CONTRAST", "FAR_FOREST_CONTRAST"),
        ("WGR_FAR_FOREST_HUE", "FAR_FOREST_HUE"),
        ("WGR_FAR_FOREST_VARY", "FAR_FOREST_VARY"),
        ("WGR_FAR_FOREST_AERIAL", "FAR_FOREST_AERIAL"),
        ("WGR_FAR_FOREST_CANOPY_AO", "FAR_FOREST_CANOPY_AO"),
        ("WGR_FAR_FOREST_CANOPY_DEBUG", "FAR_FOREST_CANOPY_DEBUG"),
        // FAR-FOREST-SI: SmartImposter's far-tree shading, ported whole (gpu_driven.wgsl / vox.wgsl si_far_crown)
        ("WGR_FAR_FOREST_SI", "FAR_FOREST_SI"),
    ] {
        if cfg!(test) || std::env::var(env).as_deref() == Ok("1") {
            defs.insert(def.to_string(), naga_oil::compose::ShaderDefValue::Bool(true));
            far_forest_any |= !matches!(def, "FAR_FOREST_AERIAL" | "FAR_FOREST_CANOPY_AO" | "FAR_FOREST_CANOPY_DEBUG");
        }
    }
    if far_forest_any {
        defs.insert("FAR_FOREST_ANY".to_string(), naga_oil::compose::ShaderDefValue::Bool(true));
    }
    if std::env::var("WGR_TREE_SNOW").as_deref() == Ok("0") {
        defs.insert("DISABLE_TREE_SNOW".to_string(), naga_oil::compose::ShaderDefValue::Bool(true));
    }
    if std::env::var("WGR_FOREST_SNOW_COVER_DEBUG").as_deref() == Ok("1") {
        defs.insert("FOREST_SNOW_COVER_DEBUG".to_string(), naga_oil::compose::ShaderDefValue::Bool(true));
        static REPORTED: std::sync::OnceLock<()> = std::sync::OnceLock::new();
        if REPORTED.set(()).is_ok() {
            eprintln!("[wgr] forest snow coverage diagnostic: enabled=1 scope=admitted-retained-forest-leaves-only-preserve-alpha");
        }
    }
    if std::env::var("WGR_SNOW_POWDER").as_deref() == Ok("0") {
        defs.insert("DISABLE_SNOW_POWDER_DETAIL".to_string(), naga_oil::compose::ShaderDefValue::Bool(true));
    }
    // Native (.xob) trees keep their authored leaf normals: the spherical crown
    // bend flattens dense native crowns into a smooth wash (Reference-spot A/B:
    // authored = modeled light/shade with depth, bent = flat bright). Default ON;
    // WGR_NATIVE_AUTHORED_NORMALS=0 restores the bend. Legacy trees can never take
    // this path (kind 3 / the coherent-wind bit require a .xob model name), so
    // legacy output is identical either way.
    if std::env::var("WGR_NATIVE_AUTHORED_NORMALS").as_deref() != Ok("0") {
        defs.insert("NATIVE_AUTHORED_NORMALS".to_string(), naga_oil::compose::ShaderDefValue::Bool(true));
    }
    if std::env::var("WGR_NATIVE_LEAF_CAVITY").as_deref() == Ok("1") {
        defs.insert("NATIVE_LEAF_CAVITY".to_string(), naga_oil::compose::ShaderDefValue::Bool(true));
    }
    if std::env::var("WGR_REFORGER_PBR_PREVIEW").as_deref() == Ok("1") {
        defs.insert("NATIVE_PBR_PREVIEW".to_string(), naga_oil::compose::ShaderDefValue::Bool(true));
        if ["WGR_REFORGER_GLOBAL_OVERLAY_PREVIEW", "WGR_REFORGER_LAYER_ORDER_PREVIEW", "WGR_REFORGER_SRGB_PREVIEW"]
            .iter().all(|key| std::env::var(key).as_deref() == Ok("1")) {
            defs.insert("NATIVE_PBR_GLOBAL_OVERLAY".to_string(), naga_oil::compose::ShaderDefValue::Bool(true));
        }
        if ["WGR_REFORGER_TANGENT_PREVIEW", "WGR_REFORGER_NORMAL_PREVIEW", "WGR_REFORGER_LAYER_ORDER_PREVIEW"]
            .iter().all(|key| std::env::var(key).as_deref() == Ok("1")) {
            defs.insert("NATIVE_PBR_TANGENTS".to_string(), naga_oil::compose::ShaderDefValue::Bool(true));
        }
    }
    // Native-terrain diagnostics (terrain.wgsl, native Enfusion branch), to name what a ground
    // pixel IS before reasoning about its colour: NATIVE_RED paints every native surface red (grass
    // and objects stay as they are -- this is how the pale near meadow was shown to be grass
    // blades, not terrain), DETAIL = the detail BCR alone, SATELLITE = the supertexture alone
    // (magenta where a surface takes none). All flat-normal, AO 1. WGR_SATMAP_NEAR=1 applies the
    // surface's SatMapBlend at every distance instead of past DetailMaxDistance -- an open
    // question about Reforger's semantics, measured as a small change at the tree pose.
    match std::env::var("WGR_OBJECT_DEBUG_VIEW").as_deref() {
        Ok("albedo") => { defs.insert("OBJECT_DEBUG_ALBEDO".to_string(), naga_oil::compose::ShaderDefValue::Bool(true)); }
        Ok("light") => { defs.insert("OBJECT_DEBUG_LIGHT".to_string(), naga_oil::compose::ShaderDefValue::Bool(true)); }
        // 2026-11-11 black veil under the ground: see shading.wgsl OBJECT_DEBUG_CAVE / _AMBIENT.
        Ok("cave") => { defs.insert("OBJECT_DEBUG_CAVE".to_string(), naga_oil::compose::ShaderDefValue::Bool(true)); }
        Ok("ambient") => { defs.insert("OBJECT_DEBUG_AMBIENT".to_string(), naga_oil::compose::ShaderDefValue::Bool(true)); }
        Ok("terms") => { defs.insert("OBJECT_DEBUG_TERMS".to_string(), naga_oil::compose::ShaderDefValue::Bool(true)); }
        _ => {}
    }
    if std::env::var("WGR_TERRAIN_DEBUG_DETAIL").as_deref() == Ok("1") {
        defs.insert("TERRAIN_DEBUG_DETAIL".to_string(), naga_oil::compose::ShaderDefValue::Bool(true));
    }
    if std::env::var("WGR_TERRAIN_DEBUG_SATELLITE").as_deref() == Ok("1") {
        defs.insert("TERRAIN_DEBUG_SATELLITE".to_string(), naga_oil::compose::ShaderDefValue::Bool(true));
    }
    if std::env::var("WGR_TERRAIN_DEBUG_NATIVE_RED").as_deref() == Ok("1") {
        defs.insert("TERRAIN_DEBUG_NATIVE_RED".to_string(), naga_oil::compose::ShaderDefValue::Bool(true));
    }
    // RFG-156 native leaf gloss: 1 = roughness 0.45, 2 = 0.3, 3 = 0.6 (gpu_driven.wgsl).
    match std::env::var("WGR_NATIVE_LEAF_GLOSS").as_deref() {
        Ok("1") | Ok("2") | Ok("3") => {
            defs.insert("NATIVE_LEAF_GLOSS".to_string(), naga_oil::compose::ShaderDefValue::Bool(true));
            if std::env::var("WGR_NATIVE_LEAF_GLOSS").as_deref() == Ok("2") {
                defs.insert("NATIVE_LEAF_GLOSS_SMOOTH".to_string(), naga_oil::compose::ShaderDefValue::Bool(true));
            }
            if std::env::var("WGR_NATIVE_LEAF_GLOSS").as_deref() == Ok("3") {
                defs.insert("NATIVE_LEAF_GLOSS_ROUGH".to_string(), naga_oil::compose::ShaderDefValue::Bool(true));
            }
        }
        _ => {}
    }
    if std::env::var("WGR_SATMAP_NEAR").as_deref() == Ok("1") {
        defs.insert("SATMAP_NEAR_EXPERIMENT".to_string(), naga_oil::compose::ShaderDefValue::Bool(true));
    }
    // RFG-LIGHT (shading.wgsl): WGR_NATIVE_GI_AO=0 = the GI ambient ignores a native texel's authored AO, as before.
    if std::env::var("WGR_NATIVE_GI_AO").as_deref() == Ok("0") {
        defs.insert("DISABLE_NATIVE_GI_AO".to_string(), naga_oil::compose::ShaderDefValue::Bool(true));
    }
    // RFG-LIGHT 2 (gpu_driven.wgsl sky_host, Gfx3d::update_sky_hosts): WGR_SKY_HOST=0 = a row reads only its own
    // model's baked sky volume, as before.
    if std::env::var("WGR_SKY_HOST").as_deref() == Ok("0") {
        defs.insert("DISABLE_SKY_HOST".to_string(), naga_oil::compose::ShaderDefValue::Bool(true));
    }
    if std::env::var("WGR_NATIVE_GROUND_AO").as_deref() == Ok("0") {
        defs.insert("DISABLE_NATIVE_GROUND_AO".to_string(), naga_oil::compose::ShaderDefValue::Bool(true));
    }
    // Grass shading terms as colour, to split "the texture is dark" from "the light is":
    // WGR_GRASS_DEBUG_VIEW=albedo|direct|ambient (cards and blades).
    match std::env::var("WGR_GRASS_DEBUG_VIEW").as_deref() {
        Ok("albedo") => { defs.insert("GRASS_DEBUG_ALBEDO".to_string(), naga_oil::compose::ShaderDefValue::Bool(true)); }
        Ok("direct") => { defs.insert("GRASS_DEBUG_DIRECT".to_string(), naga_oil::compose::ShaderDefValue::Bool(true)); }
        Ok("ambient") => { defs.insert("GRASS_DEBUG_AMBIENT".to_string(), naga_oil::compose::ShaderDefValue::Bool(true)); }
        Ok("terms") => { defs.insert("GRASS_DEBUG_TERMS".to_string(), naga_oil::compose::ShaderDefValue::Bool(true)); }
        _ => {}
    }
    // Grass / far-proxy sun sign (grass.wgsl grass_light_dir): unset = real sun on native worlds
    // only, 1 = real sun everywhere, 0 = the old (sky-only) sign everywhere.
    match std::env::var("WGR_GRASS_SUN").as_deref() {
        Ok("1") => { defs.insert("GRASS_SUN_ALL".to_string(), naga_oil::compose::ShaderDefValue::Bool(true)); }
        Ok("0") => { defs.insert("GRASS_LEGACY_SUN_SIGN".to_string(), naga_oil::compose::ShaderDefValue::Bool(true)); }
        _ => {}
    }
    // GRASS-LOOK2 (grass.wgsl, OFP procedural blades only): photographed CC0 blade layers keep
    // their colour, per-blade colour / dead-blade / tip-dieback variation, and the real sun.
    // Same geometry and texture taps; off by default until the owner has seen the captures.
    if grass_look2() {
        defs.insert("GRASS_LOOK2".to_string(), naga_oil::compose::ShaderDefValue::Bool(true));
    }
    if grass_plants() {
        defs.insert("GRASS_PLANTS".to_string(), naga_oil::compose::ShaderDefValue::Bool(true));
    }
    // GRASS-PLANTS round 3: WGR_GRASS_LOOK2_GRADE=0 keeps LOOK2's round-1 colour (no green grade,
    // round-1 straw shares and seeding weights) -- the "today" arm of the look A/B.
    if grass_look2_round1() {
        defs.insert("GRASS_LOOK2_ROUND1".to_string(), naga_oil::compose::ShaderDefValue::Bool(true));
    }
    // Meadow margins fade across geography cells (grass.wgsl grass_edge_presence); 0 = square cells.
    if std::env::var("WGR_GRASS_EDGE_FADE").as_deref() == Ok("0") {
        defs.insert("GRASS_HARD_CELL_EDGES".to_string(), naga_oil::compose::ShaderDefValue::Bool(true));
    }
    if std::env::var("WGR_SURFACE_RAYS_FILTER").as_deref() == Ok("1") {
        defs.insert("SURFACE_RAYS_RECEIVER_FILTER".to_string(), naga_oil::compose::ShaderDefValue::Bool(true));
    }
    // GLASS-DARK-OVERLAY (shader3d.wgsl): a near-black MAT-051 "glass" texel (a shadow/dirt overlay
    // with glass's alpha histogram) takes no sky mirror and no alpha floor. Default on;
    // WGR_GLASS_DARK_OVERLAY=0 = every MAT-051 texel is glass, as before.
    if std::env::var("WGR_GLASS_DARK_OVERLAY").as_deref() == Ok("0") {
        defs.insert("GLASS_DARK_OVERLAY_OFF".to_string(), naga_oil::compose::ShaderDefValue::Bool(true));
    }
    // WASSER-ZONEN step 3 (shader3d.wgsl): MAT-051 glass shows the highlights of the lamps that light
    // it (shading.wgsl glass_lamp_specular). Default on; WGR_GLASS_LOCAL_SPEC=0 = the sky alone, as before.
    if std::env::var("WGR_GLASS_LOCAL_SPEC").as_deref() == Ok("0") {
        defs.insert("GLASS_LOCAL_SPEC_OFF".to_string(), naga_oil::compose::ShaderDefValue::Bool(true));
    }
    if std::env::var("WGR_COALESCED_PCF").as_deref() == Ok("1") {
        defs.insert("COALESCED_PCF".to_string(), naga_oil::compose::ShaderDefValue::Bool(true));
    }
    if early_depth_supported() {
        defs.insert("EARLY_DEPTH".to_string(), naga_oil::compose::ShaderDefValue::Bool(true));
    }
    // SKIN-PALETTE-ARRAY (gfx3d/mod.rs skin_palette_array): the bone palette as one storage array.
    if crate::gfx3d::skin_palette_array() {
        defs.insert("SKIN_PALETTE_ARRAY".to_string(), naga_oil::compose::ShaderDefValue::Bool(true));
    }
    // ROAD-WEAR (asphalt.wgsl, shader3d.wgsl): the used-road wear and procedural potholes on the asphalt roads.
    // Default ON since 2026-11-24 (v2: rare irregular repairs, FHWA distress types); WGR_ROAD_WEAR=0 = off.
    if road_wear() {
        defs.insert("ROAD_WEAR".to_string(), naga_oil::compose::ShaderDefValue::Bool(true));
    }
    // ROAD-AGE (asphalt.wgsl): how far a resurfaced stretch's colour and roughness move from the road's mean, percent of
    // the 2026-11-24 contrast (new 0.72x, old 1.16x and warm). Default 30 since 2026-11-29: at 100 a stretch joint read
    // as a hard-edged shadow across the road (owner, Everon 7024/5988). WGR_ROAD_AGE_CONTRAST=100 = before.
    let road_age = std::env::var("WGR_ROAD_AGE_CONTRAST").ok().and_then(|v| v.trim().parse::<u32>().ok()).unwrap_or(30).min(100);
    defs.insert("ROAD_AGE_CONTRAST".to_string(), naga_oil::compose::ShaderDefValue::UInt(road_age));
    // ROAD-POM (shader3d.wgsl): the asphalt roads' parallax in real depths (aggregate 1.5 cm, wear layers to 3 cm) with
    // its own sun shadow. Default on; WGR_ROAD_POM=0 = the old 8 mm march.
    if road_pom() {
        defs.insert("ROAD_POM".to_string(), naga_oil::compose::ShaderDefValue::Bool(true));
    }
    // ROAD-GGX (shader3d.wgsl): the asphalt's sun highlight from its roughness (GGX-equivalent lobe, Fresnel).
    // Default on; WGR_ROAD_GGX=0 = the retail material's Blinn colour.
    if road_ggx() {
        defs.insert("ROAD_GGX".to_string(), naga_oil::compose::ShaderDefValue::Bool(true));
    }
    // RAIN-WET (rain_wet.wgsl): wet roads, ground, vehicles and objects, drops on glass. Default off.
    if rain_wet_surfaces() {
        defs.insert("RAIN_WET_SURFACES".to_string(), naga_oil::compose::ShaderDefValue::Bool(true));
    }
    defs
}

/// ROAD-WEAR: default ON since 2026-11-24 (v2); WGR_ROAD_WEAR=0 = off (not compiled).
pub(crate) fn road_wear() -> bool {
    !std::env::var("WGR_ROAD_WEAR").is_ok_and(|v| v.trim() == "0")
}

/// ROAD-GGX: default ON (2026-11-25); WGR_ROAD_GGX=0 = off (not compiled).
pub(crate) fn road_ggx() -> bool {
    !std::env::var("WGR_ROAD_GGX").is_ok_and(|v| v.trim() == "0")
}

/// ROAD-POM: default ON (2026-11-24); WGR_ROAD_POM=0 = off (not compiled).
pub(crate) fn road_pom() -> bool {
    !std::env::var("WGR_ROAD_POM").is_ok_and(|v| v.trim() == "0")
}

/// RAIN-WET: default ON since 2026-11-24 (owner: "yes to the wet streets"); WGR_RAIN_WET_SURFACES=0 = off (not compiled).
pub(crate) fn rain_wet_surfaces() -> bool {
    !std::env::var("WGR_RAIN_WET_SURFACES").is_ok_and(|v| v.trim() == "0")
}

pub fn build_composer() -> Composer {
    build_composer_with_smooth(crate::terrain::smooth::shader_source())
}

/// build_composer with an explicit terrain_smooth.wgsl text: the tests compose the ENABLED module
/// too, so a shader error in it fails `cargo test` instead of a game launch with WGR_TERRAIN_SMOOTH=1.
pub fn build_composer_with_smooth(terrain_smooth: &str) -> Composer {
    // naga_oil validates the composed module itself, defaulting to zero
    // capabilities — so it rejects our shaders' use of texture binding arrays
    // (terrain's bindless ground layers, indexed non-uniformly). Grant the
    // capabilities matching the device features the backend requests
    // (TEXTURE_BINDING_ARRAY + SAMPLED_TEXTURE_..._NON_UNIFORM_INDEXING). wgpu
    // still re-validates against the real device caps at pipeline creation.
    let mut capabilities = naga::valid::Capabilities::TEXTURE_AND_SAMPLER_BINDING_ARRAY
        | naga::valid::Capabilities::TEXTURE_AND_SAMPLER_BINDING_ARRAY_NON_UNIFORM_INDEXING;
    if early_depth_supported() {
        capabilities |= naga::valid::Capabilities::EARLY_DEPTH_TEST;
    }
    let mut composer = Composer::default().with_capabilities(capabilities);
    for (source, file_path) in [
        (include_str!("color.wgsl"), "color.wgsl"),
        // GROUND-PBR and the Whole World ground materials (FABLEFLIGHT WP2) share the hex-tiling lattice.
        (include_str!("hex_tiling.wgsl"), "hex_tiling.wgsl"),
        // ROAD-ASPHALT2: the procedural asphalt wear, shared by the runway tiles (terrain.wgsl) and the road
        // sections (shader3d.wgsl).
        (include_str!("asphalt.wgsl"), "asphalt.wgsl"),
        // LAWN (lawn/mod.rs): the parallax grass layer's march, imported by terrain.wgsl under #ifdef LAWN.
        (include_str!("../lawn/lawn.wgsl"), "lawn/lawn.wgsl"),
        (include_str!("boot_relief.wgsl"), "boot_relief.wgsl"),
        (
            include_str!("../water/fft_sampling.wgsl"),
            "water/fft_sampling.wgsl",
        ),
        (include_str!("../water/shore_surf.wgsl"), "water/shore_surf.wgsl"),
        (include_str!("../water/curling_breaker.wgsl"), "water/curling_breaker.wgsl"),
        // WRL-002: the one optical model shared by the water surface and the underwater
        // compositor (absorption / scattering / transmittance / in-scatter).
        (
            include_str!("../water/water_optics.wgsl"),
            "water/water_optics.wgsl",
        ),
        (include_str!("gbuffer.wgsl"), "gbuffer.wgsl"),
        // FAR-FOREST-SI: SmartImposter's impostor frame maths, shared by the bake (gfx3d/si_bake.wgsl,
        // si_resolve.wgsl, si_mip.wgsl) and the reader (gfx3d/gpu_driven.wgsl).
        (include_str!("si_impostor.wgsl"), "si_impostor.wgsl"),
        // REFLECT-001 R.6: the screen-space reflection march, shared by the object shader (panes)
        // and the once-per-pixel trace pass (gfx3d/reflect_ssr_trace.wgsl).
        (include_str!("ssr_march.wgsl"), "ssr_march.wgsl"),
        // REFLECT-VOL: the reflection ray's march through the voxel scene, shared by the
        // half-resolution pass (gfx3d/reflect_volume.wgsl) and the object shader's panes.
        (include_str!("reflect_volume.wgsl"), "reflect_volume.wgsl"),
        (include_str!("layered_fog_optics.wgsl"), "layered_fog_optics.wgsl"),
        // VEG-SWAY: the wind maths, shared by frame (colour paths) and the cascade shadow pass.
        (include_str!("veg_sway.wgsl"), "veg_sway.wgsl"),
        // CANOPY-GO: light through a stand of crowns from areas alone; imported by frame (WGR_FOREST_SHADOW_GO).
        (include_str!("canopy_go.wgsl"), "canopy_go.wgsl"),
        (include_str!("frame.wgsl"), "frame.wgsl"),
        (include_str!("rain_water_body.wgsl"), "rain_water_body.wgsl"),
        (include_str!("rain_water_optics.wgsl"), "rain_water_optics.wgsl"),
        (include_str!("terrain_material.wgsl"), "terrain_material.wgsl"),
        (include_str!("../rain_water_reflections.wgsl"), "rain_water_reflections.wgsl"),
        (include_str!("snow_material.wgsl"), "snow_material.wgsl"),
        (include_str!("ground_puddles.wgsl"), "ground_puddles.wgsl"),
        (include_str!("ground_wet.wgsl"), "ground_wet.wgsl"),
        // RAIN-WET (WGR_RAIN_WET_SURFACES): wet surfaces and drops on glass, shared by the object paths.
        (include_str!("rain_wet.wgsl"), "rain_wet.wgsl"),
        (include_str!("rain_water_medium.wgsl"), "rain_water_medium.wgsl"),
        (include_str!("tree_snow.wgsl"), "tree_snow.wgsl"),
        (include_str!("skin.wgsl"), "skin.wgsl"),
        // TERRAIN-SMOOTH: imported by conform, terrain and grass, so it registers before them.
        (terrain_smooth, "terrain_smooth.wgsl"),
        (include_str!("conform.wgsl"), "conform.wgsl"),
        (lighting_source(), "lighting.wgsl"), // UMBAU-M1: WGR_LOCAL_PCSS=0 rewrites it
        (include_str!("shadow.wgsl"), "shadow.wgsl"),
        // Shared object fragment shading, imported by both the per-draw (shader3d) and the
        // GPU-driven (gpu_driven) paths; depends on frame/shadow/lighting/color above.
        (include_str!("shading.wgsl"), "shading.wgsl"),
    ] {
        if let Err(e) = composer.add_composable_module(ComposableModuleDescriptor {
            source,
            file_path,
            language: ShaderLanguage::Wgsl,
            ..Default::default()
        }) {
            // Static shaders: a compose failure is a build-time bug, not a
            // runtime condition. emit_to_string points at the offending line.
            panic!(
                "shared shader module {file_path}: {}",
                e.emit_to_string(&composer)
            );
        }
    }
    // UMBAU-B1: the skin module for shader3d with its per-draw group last (see shader3d_source).
    let skin_last = skin_last_source();
    if let Err(e) = composer.add_composable_module(ComposableModuleDescriptor {
        source: &skin_last,
        file_path: "skin_last.wgsl",
        language: ShaderLanguage::Wgsl,
        ..Default::default()
    }) {
        panic!("shared shader module skin_last.wgsl: {}", e.emit_to_string(&composer));
    }
    composer
}

// LOAD-SHADER-MEMO: composing an entry shader through naga_oil is the largest single start-up
// cost (2026-10-20, OFP Everon from a clean install: 27 compositions, 944 ms, all on the main
// thread; gpu_driven.wgsl alone composed five times with identical inputs at 38-97 ms each).
// Composition is deterministic -- no @binding(auto) anywhere -- so a result is remembered under
// everything that can change it: the entry source and path, the shader defs, the composer's
// capabilities and every importable module it holds (name + sanitized source). prewarm_shaders()
// composes the heaviest ones on background threads while the renderer builds everything else;
// whoever asks first does the work and everyone else waits for it. WGR_SHADER_MEMO=0 = off.
type ComposeCell = std::sync::Arc<std::sync::OnceLock<Result<naga::Module, String>>>;
static COMPOSED: std::sync::LazyLock<std::sync::Mutex<std::collections::HashMap<u64, ComposeCell>>> =
    std::sync::LazyLock::new(Default::default);

fn memo_enabled() -> bool {
    static ON: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    *ON.get_or_init(|| std::env::var("WGR_SHADER_MEMO").as_deref() != Ok("0"))
}

fn compose_key(composer: &Composer, source: &str, file_path: &str,
               defs: &std::collections::HashMap<String, naga_oil::compose::ShaderDefValue>) -> u64 {
    use std::hash::{Hash, Hasher};
    let mut h = std::collections::hash_map::DefaultHasher::new();
    source.hash(&mut h);
    file_path.hash(&mut h);
    composer.capabilities.bits().hash(&mut h);
    let mut d: Vec<String> = defs.iter().map(|(k, v)| format!("{k}={v:?}")).collect();
    d.sort();
    d.hash(&mut h);
    let mut names: Vec<&String> = composer.module_sets.keys().collect();
    names.sort();
    for name in names {
        name.hash(&mut h);
        composer.module_sets[name].sanitized_source.hash(&mut h);
    }
    h.finish()
}

/// An entry shader composed with a caller's own composer (HW-RT: rt_gi.rs grants the ray-query
/// capability the standard composer lacks), through the same memo.
pub(crate) fn compose_entry(composer: &mut Composer, label: &str, source: &str, file_path: &str) -> naga::Module {
    compose_memo(composer, label, source, file_path, &[])
}

/// compose_entry with extra boolean shader defs (HW-RT: si_resolve.wgsl's SI_RT variant).
pub(crate) fn compose_entry_with(composer: &mut Composer, label: &str, source: &str, file_path: &str, extra: &[&str]) -> naga::Module {
    compose_memo(composer, label, source, file_path, extra)
}

fn compose_memo(composer: &mut Composer, label: &str, source: &str, file_path: &str, extra: &[&str]) -> naga::Module {
    let mut defs = shader_defs();
    for d in extra {
        defs.insert((*d).to_string(), naga_oil::compose::ShaderDefValue::Bool(true));
    }
    let compose = |composer: &mut Composer, defs| {
        composer
            .make_naga_module(NagaModuleDescriptor { source, file_path, shader_defs: defs, ..Default::default() })
            .map_err(|e| e.emit_to_string(composer))
    };
    if !memo_enabled() {
        return compose(composer, defs).unwrap_or_else(|e| panic!("compose {label} ({file_path}): {e}"));
    }
    let key = compose_key(composer, source, file_path, &defs);
    let cell = COMPOSED.lock().unwrap().entry(key).or_default().clone();
    match cell.get_or_init(|| compose(composer, defs)) {
        Ok(module) => module.clone(),
        Err(e) => panic!("compose {label} ({file_path}): {e}"),
    }
}

/// LOAD-SHADER-MEMO: start composing the heaviest entry shaders on background threads, each
/// with its own standard composer. Call once, as early as the renderer starts; make_module then
/// finds them ready (or waits for the one still in flight). Never needed for correctness.
pub fn prewarm_shaders() {
    if !memo_enabled() {
        return;
    }
    static STARTED: std::sync::Once = std::sync::Once::new();
    STARTED.call_once(|| {
        let jobs: [(&'static str, &'static str, &'static [&'static str]); 7] = [
            (include_str!("../gfx3d/gpu_driven.wgsl"), "gfx3d/gpu_driven.wgsl", &[]),
            (crate::water_tw::TW_WATER_WGSL, "water_tw/tw_water.wgsl", &[]),
            // the sea's rain variant (water_tw draws it while it rains)
            (crate::water_tw::TW_WATER_WGSL, "water_tw/tw_water.wgsl", &["SEA_RAIN"]),
            (shader3d_source(), "gfx3d/shader3d.wgsl", &[]), // UMBAU-B1: the variant the renderer composes
            (include_str!("../terrain/terrain.wgsl"), "terrain/terrain.wgsl", &[]),
            (include_str!("../grass/grass.wgsl"), "grass/grass.wgsl", &[]),
            (include_str!("../layered_fog.wgsl"), "layered_fog.wgsl", &[]),
        ];
        for (source, file_path, extra) in jobs {
            let _ = std::thread::Builder::new().name("wgr-shader-prewarm".into()).spawn(move || {
                let mut composer = build_composer();
                let mut defs = shader_defs();
                for d in extra {
                    defs.insert((*d).to_string(), naga_oil::compose::ShaderDefValue::Bool(true));
                }
                let key = compose_key(&composer, source, file_path, &defs);
                let cell = COMPOSED.lock().unwrap().entry(key).or_default().clone();
                cell.get_or_init(|| {
                    composer
                        .make_naga_module(NagaModuleDescriptor { source, file_path, shader_defs: defs, ..Default::default() })
                        .map_err(|e| e.emit_to_string(&composer))
                });
            });
        }
    });
}

/// Compose an entry-point shader source (which may `#import` the shared modules)
/// into a wgpu shader module.
pub fn make_module(
    device: &wgpu::Device,
    composer: &mut Composer,
    label: &str,
    source: &str,
    file_path: &str,
) -> wgpu::ShaderModule {
    make_module_with_defs(device, composer, label, source, file_path, &[])
}

/// `make_module` with extra boolean shader defs on top of `shader_defs()`: a variant of one
/// entry shader, e.g. the Tidewater sea with SEA_RAIN for rainy weather.
/// CLOUD-WORLEY: the Perlin-Worley cloud volume with mips (sky/cloud_worley.rs), WGR_CLOUD_WORLEY=1. Read once by
/// the shader defs and by the volume's bake, so the two always agree.
pub(crate) fn cloud_worley_enabled() -> bool {
    static ON: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    // Default ON since 2026-12-05 (owner, from the A/B); WGR_CLOUD_WORLEY=0 = the old value-noise volume.
    *ON.get_or_init(|| std::env::var("WGR_CLOUD_WORLEY").map_or(true, |v| v.trim() != "0"))
}

/// CLOUD-DRAINE: the droplet diameter in micrometres from WGR_CLOUD_DRAINE, 0 = off. Unset, unparsable or 0 -> 0.
pub(crate) fn cloud_draine_from(v: Option<&str>) -> u32 {
    match v.and_then(|v| v.trim().parse::<u32>().ok()) {
        Some(0) | None => 0,
        Some(d) => d.clamp(5, 50),
    }
}

/// CANOPY-GO: the crown aspect in percent from WGR_FOREST_SHADOW_GO, 0 = off. Unset, unparsable or 0 -> 0.
pub(crate) fn forest_shadow_go_from(v: Option<&str>) -> u32 {
    match v.and_then(|v| v.trim().parse::<u32>().ok()) {
        Some(0) | None => 0,
        Some(a) => a.clamp(25, 400),
    }
}

/// FOREST-SHADOW-BAND: (strength percent 0..100, cascade tier 0..3) from WGR_FOREST_SHADOW_BAND /
/// WGR_FOREST_SHADOW_TIER. Unset or unparsable -> 85 / 0.
pub(crate) fn forest_shadow_band_from(band: Option<&str>, tier: Option<&str>) -> (u32, u32) {
    let pct = band.and_then(|v| v.trim().parse::<u32>().ok()).map_or(85, |v| v.min(100));
    let tier = tier.and_then(|v| v.trim().parse::<u32>().ok()).map_or(0, |v| v.min(3));
    (pct, tier)
}

pub fn make_module_with_defs(
    device: &wgpu::Device,
    composer: &mut Composer,
    label: &str,
    source: &str,
    file_path: &str,
    extra: &[&str],
) -> wgpu::ShaderModule {
    let t0 = std::time::Instant::now();
    let module = compose_memo(composer, label, source, file_path, extra);
    let t1 = std::time::Instant::now();
    let m = device.create_shader_module(wgpu::ShaderModuleDescriptor {
        label: Some(label),
        source: wgpu::ShaderSource::Naga(Cow::Owned(module)),
    });
    if std::env::var_os("WGR_SHADER_TIMING").is_some() {
        eprintln!("[wgr] shader timing {label}: compose {:.1} ms, module {:.1} ms",
                  (t1 - t0).as_secs_f64() * 1e3, t1.elapsed().as_secs_f64() * 1e3);
    }
    m
}

#[cfg(test)]
mod tests {
    use super::*;

    // Compose every entry-point shader through the shared modules. This runs
    // naga_oil's full import resolution + naga validation without needing a GPU
    // device, so it catches broken imports, duplicate-binding rejections, and
    // capability gaps that would otherwise only surface at device init.
    fn compose(source: &str, file_path: &str) {
        let mut composer = build_composer();
        if let Err(e) = composer.make_naga_module(NagaModuleDescriptor {
            source,
            file_path,
            ..Default::default()
        }) {
            panic!("{file_path}: {}", e.emit_to_string(&composer));
        }
    }

    #[test]
    fn contact_shadow_orthographic_radius_is_cascade_invariant() {
        let slope = 0.266_f64.to_radians().tan();
        for separation in [0.0, 0.1, 3.0, 20.0, 80.0] {
            let expected = separation * slope;
            for depth_range in [64.0, 256.0, 1024.0] {
                for width in [32.0, 128.0, 512.0] {
                    let depth_delta = separation / depth_range;
                    let radius_uv = depth_delta / (1.0 / depth_range) * slope / width;
                    assert!((radius_uv * width - expected).abs() < 1e-10);
                }
            }
        }
        let source = include_str!("shadow.wgsl");
        let helper = source.split("fn contact_filter").nth(1).unwrap()
            .split("// Cascaded shadow strength").next().unwrap();
        assert!(!helper.contains("eye_depth"));
        assert!(!helper.contains("splits["));
        assert!(helper.contains("textureLoad(shadow_map"));
        assert!(helper.contains("point * length(point) * search_uv"));
        assert!(helper.contains("budget && lit > 0.0 && lit < f32(taps)"));
        // Refinement completes, rather than duplicates, the reference disk.
        let mut visited = [0; 16];
        for i in 0..8 { visited[i * 2] += 1; visited[i * 2 + 1] += 1; }
        assert!(visited.iter().all(|&count| count == 1));
        for i in 0..16 {
            let r = ((i as f64 + 0.5) / 16.0).sqrt();
            assert!(r * r > 0.0 && r * r < 1.0);
            assert!(r * r <= r);
        }
        assert!(!helper.contains("return plane_compare("));
        assert!(helper.contains("smoothstep(0.5, 1.5, radius_texels)"));
        // Continuous reconstruction-to-penumbra handoff, including both endpoints.
        let blend = |radius: f64| {
            let t = (radius - 0.5).clamp(0.0, 1.0);
            t * t * (3.0 - 2.0 * t)
        };
        assert_eq!(blend(0.0), 0.0);
        assert_eq!(blend(0.5), 0.0);
        assert_eq!(blend(1.5), 1.0);
        assert!(blend(0.50001) < 1e-8);
        assert!(1.0 - blend(1.49999) < 1e-8);
        assert!(!helper.contains("centre_separation"));
        assert!(helper.contains("min(separation / blockers, 100.0)"));
        // SUN-PCSS (mode 3): full near disk, 40 m search, wide refinement from 3 texels;
        // modes 0..2 keep their old bounds.
        assert!(helper.contains("let v2 = frame.shadow.cam_fwd.w > 2.5;"));
        assert!(helper.contains("(frame.shadow.cam_fwd.w > 1.5 && !v2) || force_budget"));
        assert!(helper.contains("select(100.0, 40.0, v2)"));
        assert!(helper.contains("radius_texels > select(6.0, 3.0, v2)"));
        // A finite occluder's umbra diminishes as its penumbra grows, without
        // an arbitrary distance multiplier on shadow strength. Infinite/wide
        // blockers must still be allowed to cast fully dark direct shadows.
        let blocked_fraction = |half_width: f64, gap: f64, angle: f64| {
            let radius = gap * angle.to_radians().tan();
            if radius == 0.0 { 1.0 } else { (half_width / radius).min(1.0) }
        };
        assert_eq!(blocked_fraction(0.05, 0.0, 1.0), 1.0);
        assert!(blocked_fraction(0.05, 12.0, 1.0) < blocked_fraction(0.05, 3.0, 1.0));
        assert_eq!(blocked_fraction(100.0, 12.0, 1.0), 1.0);
        for (source, file_path) in [
            (include_str!("../gfx3d/shader3d.wgsl"), "gfx3d/shader3d.wgsl"),
            (include_str!("../gfx3d/gpu_driven.wgsl"), "gfx3d/gpu_driven.wgsl"),
            (include_str!("../terrain/terrain.wgsl"), "terrain/terrain.wgsl"),
        ] {
            compose(source, file_path);
        }
    }

    // UMBAU-B1: the rewritten per-draw shader (obj_group_last_source) moves every group-1 global
    // (objects, materials, env, SSR, fire veil and the bone palette from skin_last) to group 5 and
    // leaves group 1 empty; everything else keeps its group and the composition still validates.
    // The shadow depth pass imports the original skin module and keeps its palette at group 1.
    #[test]
    fn obj_group_last_moves_only_the_per_draw_object_group() {
        let groups = |source: &str, file_path: &str| -> Vec<(String, u32)> {
            let mut composer = build_composer();
            let module = composer
                .make_naga_module(NagaModuleDescriptor { source, file_path, ..Default::default() })
                .unwrap_or_else(|e| panic!("{file_path}: {}", e.emit_to_string(&composer)));
            module
                .global_variables
                .iter()
                .filter_map(|(_, g)| g.binding.as_ref().map(|b| (g.name.clone().unwrap_or_default(), b.group)))
                .collect()
        };
        let s3d = include_str!("../gfx3d/shader3d.wgsl");
        let off = groups(s3d, "gfx3d/shader3d.wgsl");
        let on = groups(&obj_group_last_source(s3d), "gfx3d/shader3d.wgsl");
        assert!(off.iter().any(|(n, g)| n.starts_with("palette") && *g == 1), "{off:?}");
        assert!(off.iter().any(|(n, g)| n == "objects" && *g == 1), "{off:?}");
        assert!(on.iter().all(|(_, g)| *g != 1), "group 1 must be empty: {on:?}");
        assert!(on.iter().any(|(n, g)| n.starts_with("palette") && *g == 5), "{on:?}");
        assert_eq!(off.len(), on.len());
        let base = |n: &str| n.split('X').next().unwrap_or(n).to_string();
        for ((n0, g0), (n1, g1)) in off.iter().zip(&on) {
            assert_eq!(base(n0), base(n1));
            if *g0 == 1 {
                assert_eq!(*g1, 5, "{n0}");
            } else {
                assert_eq!(g0, g1, "{n0} must not move");
            }
        }
        let shadow = groups(include_str!("../gfx3d/shadow_depth.wgsl"), "gfx3d/shadow_depth.wgsl");
        assert!(shadow.iter().any(|(n, g)| n.starts_with("palette") && *g == 1), "shadow pass: {shadow:?}");
    }

    // UMBAU-B1 on a real device (any Vulkan adapter, lavapipe included; skipped without one): the
    // rewritten per-draw shader builds plain and skinned pipelines whose per-draw group is 5 and
    // whose group 1 stays empty, with the limits the game requests (6 groups; sampled textures as
    // lib.rs asks for them). The old source is built alongside as the control.
    #[test]
    fn obj_group_last_pipelines_build_on_a_real_device() {
        let instance = wgpu::Instance::new(wgpu::InstanceDescriptor::new_without_display_handle_from_env());
        let Ok(adapter) = pollster::block_on(instance.request_adapter(&wgpu::RequestAdapterOptions::default())) else {
            return;
        };
        let bindless = wgpu::Features::TEXTURE_BINDING_ARRAY
            | wgpu::Features::SAMPLED_TEXTURE_AND_STORAGE_BUFFER_ARRAY_NON_UNIFORM_INDEXING;
        if !adapter.features().contains(bindless) || adapter.limits().max_bind_groups < 6 {
            return;
        }
        let Ok((device, _queue)) = pollster::block_on(adapter.request_device(&wgpu::DeviceDescriptor {
            required_features: bindless,
            required_limits: wgpu::Limits {
                max_bind_groups: 6,
                max_binding_array_elements_per_shader_stage: 128,
                max_binding_array_sampler_elements_per_shader_stage: 8,
                max_sampled_textures_per_shader_stage: adapter.limits().max_sampled_textures_per_shader_stage.clamp(16, 64),
                max_storage_buffers_per_shader_stage: adapter.limits().max_storage_buffers_per_shader_stage.min(16),
                ..wgpu::Limits::default()
            },
            ..Default::default()
        })) else {
            return;
        };
        let src = include_str!("../gfx3d/shader3d.wgsl");
        let rewritten = obj_group_last_source(src);
        let attrs = wgpu::vertex_attr_array![
            0 => Float32x3, 1 => Float32x3, 2 => Float32x2, 5 => Uint32, 6 => Float32x3, 7 => Float32x3
        ];
        let skin_attrs = wgpu::vertex_attr_array![3 => Uint8x4, 4 => Unorm8x4];
        for (label, source) in [("old", src), ("obj_group_last", rewritten.as_str())] {
            let mut composer = build_composer();
            let module = make_module(&device, &mut composer, label, source, "gfx3d/shader3d.wgsl");
            for (vs, skinned) in [("vs_main", false), ("vs_skinned", true)] {
                let mut buffers = vec![Some(wgpu::VertexBufferLayout {
                    array_stride: std::mem::size_of::<crate::ffi::WgrMeshVertex>() as u64,
                    step_mode: wgpu::VertexStepMode::Vertex,
                    attributes: &attrs,
                })];
                if skinned {
                    buffers.push(Some(wgpu::VertexBufferLayout {
                        array_stride: 8,
                        step_mode: wgpu::VertexStepMode::Vertex,
                        attributes: &skin_attrs,
                    }));
                }
                let scope = device.push_error_scope(wgpu::ErrorFilter::Validation);
                let pipeline = device.create_render_pipeline(&wgpu::RenderPipelineDescriptor {
                    label: Some(label),
                    layout: None,
                    vertex: wgpu::VertexState {
                        module: &module,
                        entry_point: Some(vs),
                        compilation_options: Default::default(),
                        buffers: &buffers,
                    },
                    primitive: wgpu::PrimitiveState::default(),
                    depth_stencil: None,
                    multisample: wgpu::MultisampleState::default(),
                    fragment: Some(wgpu::FragmentState {
                        module: &module,
                        entry_point: Some("fs_main"),
                        compilation_options: Default::default(),
                        targets: &[Some(wgpu::ColorTargetState {
                            format: wgpu::TextureFormat::Rgba16Float,
                            blend: None,
                            write_mask: wgpu::ColorWrites::ALL,
                        })],
                    }),
                    multiview_mask: None,
                    cache: None,
                });
                if let Some(e) = pollster::block_on(scope.pop()) {
                    panic!("{label} {vs}: {e}");
                }
                // The derived layout must have the per-draw group where the switch puts it.
                let per_draw = if label == "old" { 1 } else { 5 };
                let _ = pipeline.get_bind_group_layout(per_draw);
                let _ = pipeline.get_bind_group_layout(2);
            }
        }
    }

    #[test]
    fn native_authored_normals_compose_without_changing_legacy_canopy_gate() {
        for (source, file_path, gate) in [
            (include_str!("../gfx3d/shader3d.wgsl"), "gfx3d/shader3d.wgsl",
             "bend_canopy = bend_canopy && foliage_kind < 2.5;"),
            (include_str!("../gfx3d/gpu_driven.wgsl"), "gfx3d/gpu_driven.wgsl",
             "bend_canopy = bend_canopy && (inst.flags & INST_COHERENT_TREE_WIND) == 0u;"),
        ] {
            assert!(source.contains(gate));
            for enabled in [false, true] {
                let mut composer = build_composer();
                let mut defs = std::collections::HashMap::new();
                if enabled {
                    defs.insert("NATIVE_AUTHORED_NORMALS".to_string(),
                                naga_oil::compose::ShaderDefValue::Bool(true));
                }
                if let Err(e) = composer.make_naga_module(NagaModuleDescriptor {
                    source, file_path, shader_defs: defs, ..Default::default()
                }) {
                    panic!("{file_path}: {}", e.emit_to_string(&composer));
                }
            }
        }
    }

    #[test]
    fn legacy_zero_normals_reach_the_geometric_fallback_in_colour_and_prepass() {
        for shader in [include_str!("../gfx3d/shader3d.wgsl"), include_str!("../gfx3d/gpu_driven.wgsl")] {
            assert!(!shader.contains("normalize(in.normal)"),
                    "normalizing first destroys the zero-normal sentinel on legacy signs");
            assert!(shader.contains("let geometric_normal = surface_normal(in.normal"));
            assert_eq!(shader.matches("let surface_n = surface_normal(in.normal").count(), 2,
                       "both the 1x and A2C normal prepasses must use the same fallback");
        }
    }

    #[test]
    fn receiver_plane_filter_does_not_bias_through_thin_occluders() {
        let source = include_str!("shadow.wgsl");
        assert!(source.contains("textureLoad(shadow_map, coordinate, layer, 0)"));
        assert!(!source.contains("let plane_bias"));
        for slope in [0.0_f32, 0.001, 0.01] {
            for separation in [-0.0005_f32, 0.0005] {
                let mut lit = 0.0;
                for x in [-0.5_f32, 0.5] {
                    for y in [-0.5_f32, 0.5] {
                        let reference = 0.5 + slope * (x + y);
                        let depth = reference + separation;
                        lit += if reference <= depth { 0.25 } else { 0.0 };
                    }
                }
                assert_eq!(lit, if separation > 0.0 { 1.0 } else { 0.0 });
            }
        }
    }

    #[test]
    fn entry_shaders_compose() {
        compose(include_str!("../gfx3d/velocity_obj.wgsl"), "gfx3d/velocity_obj.wgsl");
        compose(
            include_str!("../gfx3d/shader3d.wgsl"),
            "gfx3d/shader3d.wgsl",
        );
        compose(
            include_str!("../gfx3d/reflect_ssr_trace.wgsl"),
            "gfx3d/reflect_ssr_trace.wgsl",
        );
        compose(
            include_str!("../gfx3d/shadow_depth.wgsl"),
            "gfx3d/shadow_depth.wgsl",
        );
        compose(
            include_str!("../gfx3d/skin_bake.wgsl"),
            "gfx3d/skin_bake.wgsl",
        );
        compose(
            include_str!("../gfx3d/gpu_driven.wgsl"),
            "gfx3d/gpu_driven.wgsl",
        );
        compose(
            include_str!("../gfx3d/gpu_driven_shadow.wgsl"),
            "gfx3d/gpu_driven_shadow.wgsl",
        );
        compose(
            include_str!("../gfx3d/cull_debug.wgsl"),
            "gfx3d/cull_debug.wgsl",
        );
        // FAR-FOREST-SI bake passes
        compose(include_str!("../gfx3d/si_bake.wgsl"), "gfx3d/si_bake.wgsl");
        compose(include_str!("../gfx3d/si_resolve.wgsl"), "gfx3d/si_resolve.wgsl");
        compose(include_str!("../gfx3d/si_mip.wgsl"), "gfx3d/si_mip.wgsl");
        compose(
            include_str!("../terrain/terrain.wgsl"),
            "terrain/terrain.wgsl",
        );
        compose(
            include_str!("../terrain/terrain_shadow.wgsl"),
            "terrain/terrain_shadow.wgsl",
        );
        compose(include_str!("../far/far.wgsl"), "far/far.wgsl");
        compose(include_str!("../grass/grass.wgsl"), "grass/grass.wgsl");
        compose(
            include_str!("../grass/grass_shadow.wgsl"),
            "grass/grass_shadow.wgsl",
        );
        compose(include_str!("../water/water.wgsl"), "water/water.wgsl");
        compose(
            include_str!("../water/whitewater_render.wgsl"),
            "water/whitewater_render.wgsl",
        );
        compose(
            include_str!("../water/interaction.wgsl"),
            "water/interaction.wgsl",
        );
        compose(include_str!("../water/foam.wgsl"), "water/foam.wgsl");
        compose(
            include_str!("../water/fft_spectrum.wgsl"),
            "water/fft_spectrum.wgsl",
        );
        compose(include_str!("../water/fft_row.wgsl"), "water/fft_row.wgsl");
        compose(
            include_str!("../water/fft_compose.wgsl"),
            "water/fft_compose.wgsl",
        );
        compose(
            include_str!("../water/whitewater.wgsl"),
            "water/whitewater.wgsl",
        );
    }

    #[test]
    fn point_shadow_penumbra_attenuates_backface_ambient() {
        let shader = include_str!("lighting.wgsl");
        assert!(shader.contains("let occl = select(point_occl, cone, shadow_slot >= 0);"));
        assert!(shader.contains("var point_occl = 1.0;"));
        // Spotlight shaping remains independent; no cube means unchanged ambient.
        let visibility = |spot: bool, cone: f32, point: f32| if spot { cone } else { point };
        assert_eq!(visibility(false, 1.0, 1.0), 1.0);
        assert_eq!(visibility(false, 0.25, 0.25), 0.25);
        assert_eq!(visibility(false, 0.0, 0.0), 0.0);
        assert_eq!(visibility(true, 0.1, 1.0), 0.1);
    }

    #[test]
    fn native_wind_preserves_branch_attachment_across_mesh_density() {
        // A branch may attach inside a long trunk edge, rather than at its vertex.
        // Nonlinear per-vertex bending cannot commute with that interpolation.
        let old = |y: f64| (y.max(0.0) / 12.0).powf(1.6);
        assert!(((old(4.0) + old(20.0)) * 0.5 - old(12.0)).abs() > 0.2);
        for phase in [-2.0, -0.5, 0.0, 0.7, 2.0] {
            for (a, b) in [(-1.0, 24.0), (0.0, 12.0), (4.0, 20.0), (20.0, 48.0)] {
                for fraction in [0.0, 0.1, 0.5, 0.8, 1.0] {
                    let bend = |y: f64| y / 12.0 * phase;
                    let y = a + (b - a) * fraction;
                    let trunk = bend(a) + (bend(b) - bend(a)) * fraction;
                    assert!((trunk - bend(y)).abs() < 1e-12);
                }
            }
        }
        // VEG-SWAY: the formula lives in veg_sway.wgsl (frame.wgsl only wraps it).
        for source in [include_str!("veg_sway.wgsl"),
                       include_str!("../gfx3d/velocity_obj.wgsl"),
                       include_str!("../gfx3d/gpu_driven.wgsl")] {
            assert!(source.contains("leaf < 0.0"));
            assert!(source.contains("if (leaf > 0.0)"));
        }
        assert!(include_str!("../gfx3d/shader3d.wgsl").contains("-1.0, foliage_kind > 2.5"));
        // Native stem/crown coherence shares one world-space phase anchor; the
        // gpu_driven call stays on the per-object phase until its sway behavior
        // is measured (deferred with the shared-path sway change).
        let sway = include_str!("veg_sway.wgsl");
        assert!(sway.contains("fn veg_sway_phase(phase_xz: vec2<f32>, leaf: f32)"));
        assert!(sway.contains("veg_sway_phase(phase_xz, leaf)"));
        // VEG-SWAY-SHADOW: the cascade casters sway with the same code and the same coherent-wind gate.
        let shadow = include_str!("../gfx3d/gpu_driven_shadow.wgsl");
        assert!(shadow.contains("veg_sway_with(") && shadow.contains("branch_sway_with("));
        assert!(shadow.contains("-1.0, (inst.flags & INST_COHERENT_TREE_WIND) != 0u)"));
        assert_eq!(include_str!("../gfx3d/gpu_driven.wgsl")
            .matches("-1.0, (inst.flags & INST_COHERENT_TREE_WIND) != 0u)").count(), 2);
    }

    #[test]
    fn road_and_terrain_share_snow_depth_evaluation() {
        fn body(source: &str) -> String {
            let start = source.find("fn snow_depth(").unwrap();
            source[start..].split("\n}").next().unwrap().replace('\r', "")
        }
        assert_eq!(body(include_str!("conform.wgsl")),
                   body(include_str!("../terrain/terrain.wgsl")));
        let shader = include_str!("../gfx3d/shader3d.wgsl");
        assert!(shader.contains("in.conform_w > 0.99 && snow_depth(in.world_pos.xz + frame.cam_pos.xz) >= 0.04"));
        // Shading computes derivatives before the conditional discard.
        let start = shader.find("fn fs_surface(").unwrap();
        let surface = &shader[start..shader[start..].find("fn surface_pixel_depth(").unwrap() + start];
        assert!(surface.find("out.color = shade_fragment(in, in.conform_w > 0.99);").unwrap() < surface.find("snow_depth(").unwrap());
    }

    #[test]
    fn retained_draws_do_not_consume_a_ninth_fragment_storage_slot() {
        let gfx = include_str!("../gfx3d/mod.rs");
        let start = gfx.find("label: Some(\"wgr_gpu_conform_layout\")").unwrap();
        let layout = gfx[start..].split("let gpu_bind =").next().unwrap();
        assert_eq!(layout.matches("BufferBindingType::Storage").count(), 1);
        assert!(layout.contains("visibility: wgpu::ShaderStages::VERTEX | wgpu::ShaderStages::COMPUTE"));
        let start = gfx.find("let gpu_velocity_pipeline = cull::build_gpu_velocity_pipeline(").unwrap();
        let pipelines = gfx[start..].split("let cull_debug_layout").next().unwrap();
        // The far weather-depth pipeline also uses the vertex/compute-only
        // conform layout; adding it must not expose storage to fragments.
        // RFG-188: +3 for the cutout variant's double-sided twins (colour/prepass, early-Z colour,
        // planar reflection), all on the same vertex/compute-only conform layout.
        // REN-GI-011: +1 for the voxel raster (gi_voxel.rs), same vertex/compute-only layout.
        // FOREST-TREES: +1 for the paired-cutout culled shadow twin, same layout.
        assert_eq!(pipelines.matches("&conform.gpu_layout").count(), 13);
        assert!(!pipelines.contains("&conform.layout"));
        assert_eq!(gfx.matches("self.conform.gpu_bind.as_ref()").count(), 4);
    }
}
mod timing_probe;

/// REN-GI-011/012: every shader the voxel scene and the screen-space GI touch composes and
/// validates with both features compiled in (tests define GI_VOXEL and GI_SSGI) -- on the CPU,
/// no device needed, so a type error cannot wait for a game launch to show.
#[cfg(test)]
// SSS-BEND-001: the receivers of the screen-space sun-shadow mask compose and validate with the
// feature compiled in (and, by the ordinary tests, without it).
#[test]
fn sss_bend_receivers_compose() {
    let mut composer = build_composer();
    for (label, source, path) in [
        ("terrain", include_str!("../terrain/terrain.wgsl"), "terrain/terrain.wgsl"),
        ("grass", include_str!("../grass/grass.wgsl"), "grass/grass.wgsl"),
        // SSS-ALL: the object receivers (shade() via both object paths).
        ("shader3d", shader3d_source(), "gfx3d/shader3d.wgsl"),
        ("gpu_driven", include_str!("../gfx3d/gpu_driven.wgsl"), "gfx3d/gpu_driven.wgsl"),
    ] {
        let _ = compose_memo(&mut composer, label, source, path, &["GI_SSGI", "SSS_BEND", "SSS_BEND_TERRAIN", "SSS_ALL"]);
        // HW-RT: the authoritative receivers compose too.
        let _ = compose_memo(&mut composer, label, source, path, &["GI_SSGI", "SSS_BEND", "SSS_ALL", "RT_SHADOW"]);
    }
}

#[test]
fn gi_voxel_and_ssgi_shaders_compose() {
    let mut composer = build_composer();
    for (label, source, path) in [
        ("gi_voxel", include_str!("../gfx3d/gi_voxel.wgsl"), "gfx3d/gi_voxel.wgsl"),
        ("ssgi", include_str!("../gfx3d/ssgi.wgsl"), "gfx3d/ssgi.wgsl"),
        // REFLECT-VOL: the half-resolution pass (the object shader's half is in shader3d below).
        ("reflect_volume", include_str!("../gfx3d/reflect_volume.wgsl"), "gfx3d/reflect_volume.wgsl"),
        ("gi_probes", include_str!("../gfx3d/gi_probes.wgsl"), "gfx3d/gi_probes.wgsl"),
        ("gpu_driven_shadow", include_str!("../gfx3d/gpu_driven_shadow.wgsl"), "gfx3d/gpu_driven_shadow.wgsl"),
        ("shader3d", shader3d_source(), "gfx3d/shader3d.wgsl"),
    ] {
        let _ = compose_memo(&mut composer, label, source, path, &["GI_SSGI"]);
    }
}

/// COAST-ROCKS: the objects' wet waterline (shading.wgsl, through shader3d and the GPU-driven path) and the sea's
/// contact foam (tw_water.wgsl) compose and validate with COAST_ROCKS defined and without it (the default build).
#[cfg(test)]
#[test]
fn coast_rocks_compiles_on_and_off() {
    use naga_oil::compose::NagaModuleDescriptor;
    for on in [false, true] {
        for (source, path) in [
            (shader3d_source(), "gfx3d/shader3d.wgsl"),
            (include_str!("../gfx3d/gpu_driven.wgsl"), "gfx3d/gpu_driven.wgsl"),
            (crate::water_tw::TW_WATER_WGSL, "water_tw/tw_water.wgsl"),
        ] {
            let mut composer = build_composer();
            let mut defs = shader_defs();
            if !on {
                defs.remove("COAST_ROCKS");
            }
            let module = composer
                .make_naga_module(NagaModuleDescriptor { source, file_path: path, shader_defs: defs, ..Default::default() })
                .unwrap_or_else(|e| panic!("{path} COAST_ROCKS={on}: {}", e.emit_to_string(&composer)));
            naga::valid::Validator::new(naga::valid::ValidationFlags::all(), naga::valid::Capabilities::all())
                .validate(&module)
                .unwrap_or_else(|e| panic!("{path} COAST_ROCKS={on}: {e:?}"));
        }
    }
    assert!(include_str!("shading.wgsl").contains("#ifdef COAST_ROCKS"));
}

/// OFP-MATERIALS / GGX-ALL: the retained objects, the per-draw path (which imports the same shade()) and the
/// terrain compose and validate in every combination of the two switches (and GGX_GROUND off).
#[cfg(test)]
#[test]
fn ofp_materials_and_ggx_all_compile_on_and_off() {
    use naga_oil::compose::NagaModuleDescriptor;
    for (ofp, ggx, ground) in [(false, false, false), (true, false, false), (false, true, true), (false, true, false), (true, true, true), (true, true, false)] {
        for (source, path) in [
            (include_str!("../gfx3d/gpu_driven.wgsl"), "gfx3d/gpu_driven.wgsl"),
            (shader3d_source(), "gfx3d/shader3d.wgsl"),
            (include_str!("../terrain/terrain.wgsl"), "terrain/terrain.wgsl"),
        ] {
            let mut composer = build_composer();
            let mut defs = shader_defs();
            for (on, name) in [(ofp, "OFP_MATERIALS"), (ggx, "GGX_ALL"), (ground, "GGX_GROUND"), (ground, "GGX_GROUND_ALL"), (ofp || ggx, "GGX_ANY")] {
                if !on {
                    defs.remove(name);
                }
            }
            if ofp && ggx {
                defs.insert(if ground { "OFP_DEBUG_SPEC" } else { "OFP_DEBUG_ROUGH" }.to_string(),
                            naga_oil::compose::ShaderDefValue::Bool(true));
            }
            let module = composer
                .make_naga_module(NagaModuleDescriptor { source, file_path: path, shader_defs: defs, ..Default::default() })
                .unwrap_or_else(|e| panic!("{path} OFP={ofp} GGX={ggx} GROUND={ground}: {}", e.emit_to_string(&composer)));
            naga::valid::Validator::new(naga::valid::ValidationFlags::all(), naga::valid::Capabilities::all())
                .validate(&module)
                .unwrap_or_else(|e| panic!("{path} OFP={ofp} GGX={ggx} GROUND={ground}: {e:?}"));
        }
    }
    assert!(include_str!("../gfx3d/gpu_driven.wgsl").contains("#ifdef OFP_MATERIALS"));
    assert!(include_str!("../terrain/terrain.wgsl").contains("#ifdef GGX_GROUND"));
}

/// FAR-FOREST look: the Grove crowns (gpu_driven), the voxel far forest and the aerial haze (frame.wgsl, through
/// every apply_fog caller) compose and validate with all switches on and with none.
#[cfg(test)]
#[test]
fn far_forest_compiles_on_and_off() {
    use naga_oil::compose::NagaModuleDescriptor;
    for on in [false, true] {
        for (source, path) in [
            (include_str!("../gfx3d/gpu_driven.wgsl"), "gfx3d/gpu_driven.wgsl"),
            (include_str!("../forest_vox/vox.wgsl"), "forest_vox/vox.wgsl"),
            (shader3d_source(), "gfx3d/shader3d.wgsl"),
        ] {
            let mut composer = build_composer();
            let mut defs = shader_defs();
            if !on {
                for d in ["FAR_FOREST_ANY", "FAR_FOREST_CONTRAST", "FAR_FOREST_HUE", "FAR_FOREST_VARY", "FAR_FOREST_AERIAL", "FAR_FOREST_CANOPY_AO", "FAR_FOREST_CANOPY_DEBUG", "FAR_FOREST_SI"] {
                    defs.remove(d);
                }
            }
            let module = composer
                .make_naga_module(NagaModuleDescriptor { source, file_path: path, shader_defs: defs, ..Default::default() })
                .unwrap_or_else(|e| panic!("{path} FAR_FOREST={on}: {}", e.emit_to_string(&composer)));
            naga::valid::Validator::new(naga::valid::ValidationFlags::all(), naga::valid::Capabilities::all())
                .validate(&module)
                .unwrap_or_else(|e| panic!("{path} FAR_FOREST={on}: {e:?}"));
        }
    }
    assert!(crate::water_tw::TW_WATER_WGSL.contains("contactFoam"));
}
