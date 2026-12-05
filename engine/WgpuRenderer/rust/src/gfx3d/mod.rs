use rustc_hash::FxHashMap;
use slotmap::{Key, KeyData, SlotMap};
use wgpu::util::DeviceExt;

pub(crate) mod pool;
pub(crate) mod earth_shadow;
mod allocation_report;
mod pipeline_keys;
mod mesh_facts;
#[cfg(test)]
mod object_snow_tests;
#[cfg(test)]
mod church_snow_tests;
mod mesh_ack;
mod palette_content_witness;
pub(crate) mod main_count_completion;
mod registered_mesh_refs;
mod section_refresh;
mod section_span_pool;
mod local_pose_cache;
#[cfg(test)]
mod uniform_wetness_tests;
#[cfg(test)]
mod muzzle_flash_tests;
#[cfg(test)]
mod boot_relief_tests;
#[cfg(test)]
mod forest_leaf_look_tests;
#[cfg(test)]
mod road_rain_tests;
#[cfg(test)]
mod glass_dark_overlay_tests;
#[cfg(test)]
mod zone_glass_tests;
#[cfg(test)]
mod native_pbr_tests;
#[cfg(test)]
mod earth_ground_detail_tests;
#[cfg(test)]
mod sand_seas_tests;
#[cfg(test)]
mod ww_facade_tests;
#[cfg(test)]
mod ww_ground_tests;
#[cfg(test)]
mod tidewater_pipeline_tests;
#[cfg(test)]
mod shadow_sway_tests;
#[cfg(test)]
mod season_leaves_tests;
mod interior_publication;
mod weather_cover;
mod weather_cover_policy;
mod interior_cached_count;
mod cached_count_equivalence;
mod local_cached_count;
mod gi_rsm_publication;
mod gi_rsm_cached_count;
mod local_publication;
pub(crate) mod geometry_pass_facts;
mod lod_feedback;
mod lod_usage;
#[allow(dead_code)]
pub(crate) mod view_reference_facts;
use pool::{GeometryPool, MeshAlloc};

// GPU cull + LOD + indirect-arg compaction (docs/gpu-culling-and-depth-plan.md Stage 3).
// Stage 3a builds the data model + compute + frustum math; the live data source (C++
// retained-scene FFI) and dispatch/submission land in Stage 3b, so the items are unused
// for now.
#[allow(dead_code)]
pub mod cull;
pub(crate) mod cull_cells; // CULL-CELLS (WGR_CULL_CELLS)
pub(crate) mod cluster_lod;
mod shadow_receiver; // SOLSTICE-PORT-2 (b)

// Hi-Z depth pyramid for GPU-driven occlusion culling (docs/gpu-culling-and-depth-plan.md §5).
mod gtao_depth_mips;
pub(crate) mod reflect_ssr; // REFLECT-001 phase E
pub(crate) mod reflect_volume; // REFLECT-VOL
mod camera_upload;
mod hiz;
// AST-012A: GPU mip feedback — the finest mip each bindless slot was actually asked for.
pub mod mip_feedback;
use mip_feedback::MipFeedback;
pub mod sky_bake;
pub mod sky_vis;
pub mod gi; // REN-GI-001
pub mod si_bc; // FAR-FOREST-SI BC atlases (WGR_SI_BC)
pub mod si_bounds; // FAR-FOREST-SI march bounds (WGR_SI_MARCH_BOUNDS)
pub mod si_impostor; // FAR-FOREST-SI
pub mod gi_voxel; // REN-GI-011
pub mod ssgi; // REN-GI-012
pub mod ssr_all; // SSR-ALL (visual-gap audit item 6)
pub mod sss_bend; // SSS-BEND-001
pub(crate) mod rt_scene; // HW-RT phase 1: acceleration structures
pub(crate) mod rt_shadow; // HW-RT phase 1: ray-traced sun shadows (WGR_RT_SHADOW=1)
pub(crate) mod rt_gi; // HW-RT phase 2: ray-traced diffuse GI (WGR_RT_GI=1)
use sky_vis::{SkyVisSettings, SkyVisView};

use crate::ffi::{
    DRAW3D_ON_SURFACE, DRAW3D_ZBIAS_MASK, DRAW3D_ZBIAS_SHIFT, NO_PALETTE, WgrBlend, WgrCamera,
    WgrCmd, WgrCmdKind, WgrDepthMode, WgrDraw3D, WgrInstance, WgrLight, WgrMat4, WgrMeshVertex,
    WgrModelLod, WgrModelMaterial, WgrModelSection, WgrShadowCaster, WgrShadowPass, WgrVec4,
};
use crate::grass::Grass;
use crate::textures::SharedTextures;

// REFLECT-001 D.1: reflect1.z leaves the CPU as the source id (1..5, a float) and reaches the
// shader as bits -- (specular-map slot << 6) | (sampler << 3) | source -- the same bindless
// packing emissive.w and normal_map.x use. An unclassified draw stays all-zero (bits 0 = 0.0).
pub(crate) fn reflect1_with_specular_map(reflect1: WgrVec4, spec_slot: u32, sampler: u32) -> WgrVec4 {
    if reflect1[0] <= 0.5 {
        return reflect1;
    }
    let source = (reflect1[2].max(0.0) + 0.5) as u32 & 7;
    let mut out = reflect1;
    out[2] = f32::from_bits((spec_slot << 6) | ((sampler & 7) << 3) | source);
    out
}

/// MAT-LEGACY-RVMAT-SKINNED: the per-draw material's reflect1. A classified section keeps the
/// REFLECT-001 packing; an unclassified one whose draw carries WGR_DRAW3D_SPECULAR_MAP gets the same
/// slot/sampler packing in z (source 0), so the shader can scale the highlight by the SMDI map.
pub(crate) fn direct_reflect1(reflect1: WgrVec4, flags: u32, spec_slot: u32, sampler: u32) -> WgrVec4 {
    if reflect1[0] <= 0.5 && (flags & crate::ffi::WGR_DRAW3D_SPECULAR_MAP) != 0 && spec_slot != 0 {
        let mut out = reflect1;
        out[2] = f32::from_bits((spec_slot << 6) | ((sampler & 7) << 3));
        return out;
    }
    reflect1_with_specular_map(reflect1, spec_slot, sampler)
}

fn direct_material_flags(flags: u32, misc: u32, late_surface: bool) -> u32 {
    let material_bits = crate::ffi::WGR_DRAW3D_REFLECTIVE
        | crate::ffi::WGR_DRAW3D_NIGHT_EMITTER
        | crate::ffi::WGR_DRAW3D_GLASS
        | crate::ffi::WGR_DRAW3D_COCKPIT
        | crate::ffi::WGR_DRAW3D_MONITOR
        | crate::ffi::WGR_DRAW3D_SNOW_RECEIVER
        | crate::ffi::WGR_DRAW3D_GROUND_RECEIVER
        | crate::ffi::WGR_DRAW3D_BOOT_RELIEF
        | crate::ffi::WGR_DRAW3D_EARTH_SURFACE
        | crate::ffi::WGR_DRAW3D_NORMAL_RG
        | crate::ffi::WGR_DRAW3D_NATIVE_CAVITY
        // RFG-129: a blend-pass section that is not on a surface (glass, nets). Its texels are
        // not in the depth prepass, so the screen-space AO under it is the AO of whatever is
        // BEHIND it: a pane over a dark room drew black. The shader skips GTAO for these.
        | crate::ffi::WGR_DRAW3D_BLEND_SECTION
        | crate::ffi::WGR_DRAW3D_GROVE_LEAF
        // TUNNEL-GLOW / TUNNEL-LAMPGLASS: lamp glass glows under the ground (shader3d.wgsl).
        | crate::ffi::WGR_DRAW3D_SHINING_GLOW
        | crate::ffi::WGR_DRAW3D_LIGHT_GLOW_UNDERGROUND
        // ROAD-ASPHALT2: a stock asphalt road section takes the procedural wear (shader3d.wgsl).
        | crate::ffi::WGR_DRAW3D_ROAD_ASPHALT
        // MAT-LEGACY-RVMAT-SKINNED: the SMDI map scales the highlight (shader3d.wgsl).
        | crate::ffi::WGR_DRAW3D_SPECULAR_MAP;
    ((misc >> 8) & 1) | (flags & material_bits) | (u32::from(late_surface) << 6)
}

#[test]
fn direct_normal_channels_keep_flags_and_exclude_red_from_parallax() {
    assert_eq!(
        direct_material_flags(crate::ffi::WGR_DRAW3D_NORMAL_RG, 0, false),
        128
    );
    assert_eq!(
        direct_material_flags(DRAW3D_ON_SURFACE | DRAW3D_ZBIAS_MASK, 0, false),
        0
    );
    assert_eq!(direct_material_flags(u32::MAX, 0, true), 56574 | crate::ffi::WGR_DRAW3D_BLEND_SECTION
        | crate::ffi::WGR_DRAW3D_GROVE_LEAF
        | crate::ffi::WGR_DRAW3D_SHINING_GLOW | crate::ffi::WGR_DRAW3D_LIGHT_GLOW_UNDERGROUND
        | crate::ffi::WGR_DRAW3D_ROAD_ASPHALT | crate::ffi::WGR_DRAW3D_SPECULAR_MAP);
    assert_eq!(direct_material_flags(u32::MAX, 0xffff_0100, true), 56575 | crate::ffi::WGR_DRAW3D_BLEND_SECTION
        | crate::ffi::WGR_DRAW3D_GROVE_LEAF
        | crate::ffi::WGR_DRAW3D_SHINING_GLOW | crate::ffi::WGR_DRAW3D_LIGHT_GLOW_UNDERGROUND
        | crate::ffi::WGR_DRAW3D_ROAD_ASPHALT | crate::ffi::WGR_DRAW3D_SPECULAR_MAP);
    assert_eq!(direct_material_flags(crate::ffi::WGR_DRAW3D_NATIVE_CAVITY, 0, false), 1024);
    assert_eq!(direct_material_flags(crate::ffi::WGR_DRAW3D_GROUND_RECEIVER, 0, false), 4096);
    let src = include_str!("shader3d.wgsl");
    assert!(src.contains("const MATFLAG_NORMAL_RG: u32 = 128u;"));
    assert!(src.contains("alpha_ref <= 0.0 && !normal_rg"));
    assert!(src.contains("select(normal_sample.a, normal_sample.r, normal_rg)"));
    // A neutral RG map can have dark cavity in alpha; AG would tilt it sideways.
    let texel = [0.5_f32, 0.5, 0.2, 0.1];
    assert_eq!(texel[0] * 2.0 - 1.0, 0.0);
    assert!((texel[3] * 2.0 - 1.0).abs() > 0.7);
}

// Depth + stencil: the stencil aspect gives per-poly shadow exclusion (a pixel is
// darkened by at most one shadow polygon, so overlapping shadow casters don't
// compound — mirrors GL33's stencil EQUAL 0 / INCR shadow path).
pub fn depth_format(device: &wgpu::Device) -> wgpu::TextureFormat {
    depth_format_for_features(device.features())
}

// Reversed Z needs floating-point storage to retain shoreline precision at 50 km.
// Keep stencil for projected shadows, with a fallback for older adapters.
fn depth_format_for_features(features: wgpu::Features) -> wgpu::TextureFormat {
    if features.contains(wgpu::Features::DEPTH32FLOAT_STENCIL8) {
        wgpu::TextureFormat::Depth32FloatStencil8
    } else {
        wgpu::TextureFormat::Depth24PlusStencil8
    }
}

#[test]
fn scene_depth_uses_float_when_enabled_and_preserves_stencil_fallback() {
    assert_eq!(depth_format_for_features(wgpu::Features::DEPTH32FLOAT_STENCIL8),
               wgpu::TextureFormat::Depth32FloatStencil8);
    assert_eq!(depth_format_for_features(wgpu::Features::empty()),
               wgpu::TextureFormat::Depth24PlusStencil8);
}

fn scene_depth_can_serve_ui(samples: u32, scene: (u32, u32), output: (u32, u32)) -> bool {
    samples == 1 && scene == output
}

#[test]
fn ui_depth_requires_matching_sample_count_and_size() {
    assert!(scene_depth_can_serve_ui(1, (1280, 720), (1280, 720)));
    assert!(!scene_depth_can_serve_ui(4, (1280, 720), (1280, 720)));
    assert!(!scene_depth_can_serve_ui(1, (858, 482), (1280, 720)));
    assert!(!scene_depth_can_serve_ui(1, (2560, 1440), (1280, 720)));
}

// Depth+normal prepass G-buffer target (docs/depth-prepass-plan.md, decision 9): a
// view-space octahedral normal, Rg16Float (compact + banding-free for SSAO/GTAO/SSR).
// Written unconditionally by the prepass; sampled by no consumer yet (Stage 1).
pub const NORMAL_FORMAT: wgpu::TextureFormat = wgpu::TextureFormat::Rg16Float;
// AO + bent normal in ONE target: rgb = bent normal (view space), a = ambient visibility.
//
// R8Unorm would be plenty of precision for a bare visibility term, but it is NOT a core WebGPU
// storage-texture format: creating the target with STORAGE_BINDING silently invalidates the
// texture AND every bind-group layout naming the format, which surfaces far downstream as
// "TextureView is invalid" on the shared camera bind group. Rgba16Float is core-guaranteed for
// write-only storage, carries the Stage-2 bent normal in the same fetch, and lets the bilateral
// blur filter direction and visibility with identical weights (see gtao.wgsl).
pub const AO_FORMAT: wgpu::TextureFormat = wgpu::TextureFormat::Rgba16Float;

// Cascade shadow depth maps: one D32 array layer per cascade.
const SHADOW_FORMAT: wgpu::TextureFormat = wgpu::TextureFormat::Depth32Float;
// Single-sample target the MSAA depth is resolved into (depth-only; the resolve keeps depth
// but drops stencil, which no depth consumer samples). Depth32Float samples as Depth like the
// 1x depth aspect, so the Hi-Z copy layout is unchanged.
const RESOLVED_DEPTH_FORMAT: wgpu::TextureFormat = wgpu::TextureFormat::Depth32Float;
const MAX_CASCADES: u32 = 4;
// The shadow pass UBO's slot reserved for the interior sky-visibility map's ortho VP. It sits
// past every cascade so the two never collide however many cascades are active, which is what
// lets the sky map reuse the cascades' pass-UBO layout (and therefore their whole pipeline)
// instead of duplicating one.
const SKY_UBO_SLOT: usize = MAX_CASCADES as usize;
// LGT-010: the shadow pass UBO's slots for LOCAL light views (spot shadows). Past the
// cascades AND past the sky-visibility block, so all three families can be live in the same
// frame without a slot ever colliding -- which is the whole reason the sky map could reuse
// the cascade pipeline, and the reason these can too.
// LGT-015: sixteen local shadow VIEWS, all in ONE extra depth layer.
//
// Four was one layer each, at the cascades' own resolution -- 16 MB of depth per light at
// 2048, which is why the count could not grow and why a point light (six faces) was ruled
// out as unaffordable. It is a tiling problem, not a memory problem: one 2048 layer holds a
// 4x4 grid of 512 tiles, and 512 is ample for a lamp or a headlight. So sixteen views now
// cost what ONE used to, a point light's cube is six tiles, and the array grows by exactly
// one layer no matter how many local lights there are.
// LGT-021: twenty-four views, an 8x8 grid. Sixteen was two point lights, so in a village with
// twenty street lamps two of them cast a shadow and the owner reasonably said street lamps do
// not cast shadows. Twenty-four is FOUR lamps -- the nearest four, which is what you are
// looking at. The ceiling is the u32 `cascade_mask`: a caster's view bit is cascadeCount + k,
// so 32 - 4 cascades = 28 local views is the hard limit of the current bucketing.
// Tiles drop 512 -> 256, which for a lamp lighting ~10 m is about 8 cm per texel.
const MAX_LOCAL_SHADOWS: usize = 24;
const LOCAL_ATLAS_GRID: u32 = 8; // 8x8 tiles in the one local layer

/// LIGHT-HERO (owner 2026-11-08: a flashlight's shadow on a house wall "sieht sehr schlecht aus",
/// big square steps). Every local view had a 256^2 tile; a torch held at the eye projects almost
/// like the screen, so one shadow texel covered 5-6 screen pixels at any distance. With the hero
/// layout the atlas is a 6x6 grid: view 0 -- the best-scored light, which the snapshot ranks by
/// distance over range, so the torch in the player's hand -- owns a 3x3 block (1023^2 at 2048, 4x
/// the linear density), and views 1..23 take the 27 cells around it (341^2, 1.33x). The ENGINE
/// decides per frame (EngineWgpu::LocalShadowHeroThisFrame: WGR_LOCAL_SHADOW_HERO not "0" and view
/// 0 a spot) and sends it in `local_flags` bit 2; the shaders get the same verdict in local_ctl.w's
/// fraction (shaders/lighting.wgsl local_tile_rect). One decision, read by both.
pub(crate) const LOCAL_FLAG_HERO: u32 = 4;
pub(crate) fn local_shadow_hero(local_flags: u32) -> bool {
    local_flags & LOCAL_FLAG_HERO != 0
}

/// Pixel rectangle (x, y, size) of local view `k` in an atlas layer of `res` texels.
fn local_tile_rect(k: u32, res: u32, hero: bool) -> (u32, u32, u32) {
    if !hero {
        let tile = res / LOCAL_ATLAS_GRID;
        return ((k % LOCAL_ATLAS_GRID) * tile, (k / LOCAL_ATLAS_GRID) * tile, tile);
    }
    let tile = res / 6;
    if k == 0 {
        return (0, 0, 3 * tile);
    }
    let c = k - 1;
    let (cx, cy) = if c < 9 { (3 + c % 3, c / 3) } else { ((c - 9) % 6, 3 + (c - 9) / 6) };
    (cx * tile, cy * tile, tile)
}
#[cfg(test)]
mod local_tile_rect_tests {
    #[test]
    fn lights_linear_base_matches_max_lights() {
        // LIGHT-LIN: the shaders read the linearised half of the light buffer at a constant
        // offset; it must be the buffer's MAX_LIGHTS, or they read the wrong lights.
        let wgsl = include_str!("../shaders/lighting.wgsl");
        assert!(
            wgsl.contains(&format!("const LIGHTS_LINEAR_BASE: u32 = {}u;", super::MAX_LIGHTS)),
            "LIGHTS_LINEAR_BASE in lighting.wgsl must equal MAX_LIGHTS"
        );
    }

    #[test]
    fn hero_layout_tiles_do_not_overlap_and_fit() {
        for res in [1024u32, 2048, 4096] {
            for hero in [false, true] {
                let mut used = vec![false; 64];
                let unit = if hero { res / 6 } else { res / 8 };
                for k in 0..super::MAX_LOCAL_SHADOWS as u32 {
                    let (x, y, s) = super::local_tile_rect(k, res, hero);
                    assert!(x + s <= res && y + s <= res, "view {k} leaves the atlas");
                    for cy in (y / unit)..((y + s) / unit) {
                        for cx in (x / unit)..((x + s) / unit) {
                            let i = (cy * 8 + cx) as usize;
                            assert!(!used[i], "view {k} overlaps another (res {res}, hero {hero})");
                            used[i] = true;
                        }
                    }
                }
                if hero {
                    assert_eq!(super::local_tile_rect(0, res, true).2, 3 * (res / 6));
                }
            }
        }
    }
}

const LOCAL_UBO_SLOT: usize = SKY_UBO_SLOT + sky_vis::DIRECTION_COUNT + 1;

// Local tile k=0 follows active solar views in the cull array. Keep this
// routing separate from solar cascade 0, especially when solar_count is zero.
fn local0_count_view_index(solar_count: usize, local_count: usize,
                           refresh: &[usize], closed: bool, cull_mask: u32) -> Option<usize> {
    let c = solar_count;
    (local_count > 0 && refresh.contains(&0) && closed && c < u32::BITS as usize &&
        cull_mask & (1 << c) != 0).then_some(c)
}

#[cfg(test)]
#[test]
fn local0_count_route_requires_fresh_closed_tile_at_day_and_night() {
    assert_eq!(local0_count_view_index(4, 1, &[0], true, 1 << 4), Some(4));
    assert_eq!(local0_count_view_index(0, 1, &[0], true, 1), Some(0));
    assert_eq!(local0_count_view_index(4, 1, &[], true, 1 << 4), None);
    assert_eq!(local0_count_view_index(0, 0, &[0], true, 1), None);
    assert_eq!(local0_count_view_index(0, 1, &[0], false, 1), None);
    assert_eq!(local0_count_view_index(0, 1, &[0], true, 0), None);
}

// Polygon-offset variants (mirror GL33's SetPolygonOffsetForDecals / ..ForShadows):
// decals nudge coplanar overlays toward the camera; ZBias overlay faces (signs) get
// a stronger, level-scaled push; shadows need a much stronger, angle-independent
// constant bias so ground shadows stay above their surface.
#[derive(Clone, Copy, PartialEq, Eq, Hash, Debug)]
enum Offset {
    None,
    Decal,
    ZBias(u8), // ZBias level 1..3
    Shadow,
}

// Identifies one 3D render-pipeline variant. Variants are built lazily as draws
// demand new (blend, depth, offset, cutout-threshold) combinations, keyed here so
// identical draws share a pipeline. `alpha_ref`/`is_shadow` are baked as
// pipeline-overridable constants, so the cutout threshold is part of the key.
#[derive(Clone, Copy, PartialEq, Eq, Hash, Debug)]
struct PipelineKey {
    blend: u8,           // WgrBlend
    depth: u8,           // WgrDepthMode
    offset: Offset,      // polygon-offset variant
    alpha_ref_bits: u32, // f32::to_bits of the cutout threshold
    skinned: bool,
    // Enfusion `Cull none` (WGR_DRAW3D_DOUBLE_SIDED): this draw skips backface
    // culling. Part of the key so single-sided draws keep their culled
    // pipeline; the variant only materialises for draws that ask for it.
    double_sided: bool,
    // Colour-pass depth-write override for the depth prepass (decision 2/4): when the
    // prepass already laid down this segment's opaque depth, the colour pass draws the
    // prepassed set GreaterEqual + write-OFF. Same key otherwise, so post-ClearDepth
    // segments (no prepass) still get the write-ON variant.
    depth_write_off: bool,
}

// Identifies one depth+normal prepass pipeline variant (docs/depth-prepass-plan.md,
// decision 3). The prepass draws the opaque set (blend Opaque, offset None, depth
// TestWrite), so blend/depth/offset are fixed and drop out of the key — only the VS path
// (skinned) and the cutout threshold (foliage vs pure opaque) vary. `solid_blend` is the
// MAT-053 variant for blend-pass sections: depth for their fully solid texels only.
#[derive(Clone, Copy, PartialEq, Eq, Hash, Debug)]
struct PrepassKey {
    skinned: bool,
    alpha_ref_bits: u32,
    solid_blend: bool,
}

// MAT-053: texture alpha at or above this is "solid" for a blend-pass section's prepass.
// Just under 1 so the 4-bit (ARGB4444) and DXT5 top codes count, nothing partial does.
const SOLID_BLEND_ALPHA: f32 = 0.98;

// MAT-053 -- see-through floors and camo nets. A texture whose alpha is mostly solid with a
// few partial texels (spec_destrb_d big2b.paa: 91.7% opaque, 5.3% partial, 3.1% clear; the
// Fortress camo net) classifies Blend, so every section using it draws in the back-to-front
// pass with depth-test only (MAT-048). That pass orders OBJECTS, never the triangles of one
// draw, so a building's far floors paint over its near ones and whatever stands behind a net
// shows through its solid leaves. The prepass lays depth for the texels the colour pass will
// draw fully opaque; the colour pass still blends every texel (its GreaterEqual test passes
// the equal depth), so partial edges and real glass (MAT-051 panes are all partial) are
// unchanged. WGR_BLEND_SOLID_DEPTH=0 turns it off for A/B in one binary.
// MAT-053, colour pass: the same draw as an ordinary blended draw, but depth test + WRITE and
// discarding every texel under SOLID_BLEND_ALPHA. Issued immediately before the ordinary draw,
// so a section's solid texels occlude whatever is drawn after them -- including its own
// farther triangles, which a per-object back-to-front sort never orders -- whichever segment the
// draw lands in. The ordinary draw then repaints the solid texels identically (alpha ~1, equal
// depth passes GreaterEqual) and blends the partial ones once.
fn solid_blend_write_key(mut key: PipelineKey) -> PipelineKey {
    key.depth = WgrDepthMode::TestWrite as u8;
    key.alpha_ref_bits = SOLID_BLEND_ALPHA.to_bits();
    key.depth_write_off = false;
    key
}

// WGPU-035: the colour twin's solid-texel test reads the PLAIN texture alpha, like its prepass
// (build_prepass_pipeline: `solid_blend` -> no mip lift). It used to inherit the foliage cutout
// mip lift (cutout_mip_alpha, 0.5), so on a minified texture it wrote depth -- and painted -- for
// texels down to plain alpha ~0.49 that its own prepass had left open, and those half-transparent
// texels were then blended twice (twin, then the blend). Without the lift the twin covers only
// alpha >= SOLID_BLEND_ALPHA, which is also what bounds the twin-batching deviation of
// WGR_DIRECT_BATCH=all to (1 - alpha) <= 2% (see DirectBatchMode). WGR_SOLID_TWIN_MIP_LIFT=1 = old.
fn solid_twin_mip_lift() -> bool {
    static ON: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    *ON.get_or_init(|| std::env::var("WGR_SOLID_TWIN_MIP_LIFT").is_ok_and(|v| v.trim() == "1"))
}

// The colour pipeline solid_blend_write_key builds: an alpha-blended, depth-writing draw with the
// MAT-053 threshold. No other draw carries alpha_ref == SOLID_BLEND_ALPHA with blending.
fn is_solid_blend_write_key(key: &PipelineKey) -> bool {
    key.blend == WgrBlend::Alpha as u8
        && key.depth == WgrDepthMode::TestWrite as u8
        && key.alpha_ref_bits == SOLID_BLEND_ALPHA.to_bits()
}

fn colour_pipeline_mip_alpha(key: &PipelineKey) -> f64 {
    if is_solid_blend_write_key(key) && !solid_twin_mip_lift() {
        0.0
    } else {
        cutout_mip_alpha() as f64
    }
}

pub(crate) fn draw_solid_blend_prepassed(d: &WgrDraw3D) -> bool {
    static ENABLED: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    let enabled = *ENABLED.get_or_init(|| std::env::var("WGR_BLEND_SOLID_DEPTH").map(|v| v != "0").unwrap_or(true));
    enabled && solid_blend_candidate(d)
}

// WGPU-032: rigid direct draws bind the geometry pool (or the baked skin buffer) WHOLE and
// address the mesh through base_vertex, as draw_indirect already does, instead of re-slicing the
// vertex buffer at every mesh change. The object shaders never read @builtin(vertex_index), so
// the fetched vertices are the same; only the VS-skinning fallback keeps the slice (its slot-1
// skin buffer is per mesh and must stay aligned at base_vertex 0). `WGR_VB_WHOLE=0` = old slices.
fn vb_whole() -> bool {
    static ENABLED: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    *ENABLED.get_or_init(|| std::env::var("WGR_VB_WHOLE").map(|v| v != "0").unwrap_or(true))
}

// WGPU-033 -- the colour pass drew every barrier draw (transparent sections, decals, ...) as
// its own draw_indexed, and a MAT-053 blend section as TWO (solid-texel twin, then the blend),
// each on its own pipeline. On the MGS2 Big Shell deck that is ~2,600 draws and ~5,000 pipeline
// switches per frame, ~15 ms of GPU and most of the render worker's encode time. Consecutive
// draws that share the pipeline, camera and every replay filter differ only in what the args of
// an indirect draw carry (first_index, base_vertex, first_instance -> their world/material
// slot), so a run of them becomes one multi_draw_indexed_indirect. Without twins that is the
// same draw sequence on the GPU: draws in one multi-draw execute and blend in order.
//
// With twins it is not: a run draws all its twins, then all its blends, where it used to
// alternate twin_i, blend_i. A blend draw can now fail the depth test against a LATER section's
// twin texels, or be painted under a later section's twin instead of over it -- only where two
// sections of one run overlap on screen, and only on texels a twin draws. Those are NOT just
// alpha >= SOLID_BLEND_ALPHA: the colour twin keeps the cutout mip lift (cutout_mip_alpha, 0.5;
// shader3d.wgsl tests the lifted alpha, blends the plain one), so on a minified texture a twin
// covers texels down to 0.98 / (1 + 0.5 * lod) -- 0.49 at lod 2 -- and the colour change reaches
// ~15% for two overlapping sections (review of WGPU-033, 2026-10-21). With WGR_CUTOUT_MIP_ALPHA=0
// it is at most (1 - alpha) <= 2%. WGPU-035 (2026-10-22): the twin no longer takes the mip lift
// (colour_pipeline_mip_alpha), so the bound is that 2% with the foliage lift untouched, and the
// owner chose to batch twin runs by default on that bound. One exception is not bounded: where
// the back-to-front object sort had a nearer section's blend BEFORE a farther section's twin
// (sorted by object centre), the old order painted the twin over it; batched, the blend now
// shows in front -- the geometrically right result, and the only place a larger change appears.
//   WGR_DIRECT_BATCH=0      every draw on its own, as before
//   WGR_DIRECT_BATCH=exact  batch only runs without twins (bit-identical to the unbatched path)
//   default (or =all, =1)   batch twin runs too (Big Shell flight: 63.7 -> 77.5 fps)
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
enum DirectBatchMode {
    Off,
    Exact,
    All,
}

fn direct_batch_mode() -> DirectBatchMode {
    static MODE: std::sync::OnceLock<DirectBatchMode> = std::sync::OnceLock::new();
    *MODE.get_or_init(|| parse_direct_batch_mode(std::env::var("WGR_DIRECT_BATCH").ok().as_deref()))
}

fn parse_direct_batch_mode(v: Option<&str>) -> DirectBatchMode {
    match v.map(str::trim) {
        Some("0") | Some("off") => DirectBatchMode::Off,
        Some("exact") => DirectBatchMode::Exact,
        _ => DirectBatchMode::All,
    }
}

// What two consecutive Direct ops must share to be one multi-draw: the camera (group-0 dynamic
// offset), the pipeline key, and every per-draw predicate a replay filters on, so a batch is
// always kept or skipped whole by render_ops (prepassed / water filters, either cutout mode).
#[derive(Clone, Copy, PartialEq, Eq)]
struct DirectBatchSig {
    camera: u32,
    pipeline: PipelineKey,
    twin: bool,
    replay: u8,
    // UMBAU-U1a: the run reads the shared baked skin buffer instead of the geometry pool.
    baked: bool,
}

// UMBAU-U1a: compute-baked skinned draws (docs/compute-skin-bake-plan.md) already draw through
// the RIGID pipeline from the shared baked vertex buffer, whole-bound with the bake's base as
// base_vertex (draw_one) -- exactly what an indirect arg can carry. They were kept out of
// WGPU-033 runs only by the `mesh.skin.is_some()` guard, so every figure section was its own
// draw_indexed. In a run they become members like any other; the multi-draw executes them in
// the same order, so the image is the same. VS-skinned draws (no bake this frame) stay single.
// WGR_BATCH_BAKED=1 on, unset/0 = old.
fn batch_baked() -> bool {
    static ON: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    *ON.get_or_init(|| std::env::var("WGR_BATCH_BAKED").is_ok_and(|v| v.trim() == "1"))
}

// UMBAU-U1c: plan_3d treats every skinned draw as a barrier, so one figure section between two
// houses splits their instanced run (A4: ~164 splits a frame in the Everon firefight). A BAKED
// opaque section draws through the rigid opaque pipeline like the run around it, depth-tested and
// written, so it is order-independent in the same sense as the run's buckets: it joins the run
// as a single draw (it cannot share a bucket -- its vertices are its own bake), and at the flush
// the run's baked draws follow its buckets, grouped by (camera, pipeline) in first-seen order, so
// WGPU-033 + U1a can draw each group as one multi-draw. Only pixels where two draws of one run
// meet at exactly the same depth can differ (as for the run's buckets themselves).
// WGR_BAKED_REORDER=1 on, unset/0 = old.
fn baked_reorder() -> bool {
    static ON: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    *ON.get_or_init(|| std::env::var("WGR_BAKED_REORDER").is_ok_and(|v| v.trim() == "1"))
}

// UMBAU-U1b: the depth prepass replayed every WGPU-033 member one by one. A run shares the
// prepass pipeline too (PrepassKey derives from the pipeline key + twin flag, both in the
// signature) and the replay filters (replay bits), and depth written GreaterEqual is the same
// whatever the order, so the prepass draws the run as one multi-draw as well.
// WGR_PREPASS_BATCH=1 on, unset/0 = old.
pub(crate) fn prepass_batch() -> bool {
    static ON: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    *ON.get_or_init(|| std::env::var("WGR_PREPASS_BATCH").is_ok_and(|v| v.trim() == "1"))
}
static DRAW_SW_SKIN_VB_TRACK: std::sync::atomic::AtomicBool = std::sync::atomic::AtomicBool::new(true);
static DRAW_SW_SKIN_INSTANCE: std::sync::atomic::AtomicBool = std::sync::atomic::AtomicBool::new(true);
/// SKIN-PALETTE-ARRAY: `WGR_SKIN_INSTANCE=0` (polled per frame) keeps every skinned draw / caster on its own while the
/// palette array stays bound -- the in-launch A/B of the instancing the array allows.
fn skin_instance_on() -> bool {
    DRAW_SW_SKIN_INSTANCE.load(std::sync::atomic::Ordering::Relaxed)
}
/// SKIN-VB-TRACK (2026-11-22, `WGR_SKIN_VB_TRACK=0` = before, polled per frame): skip re-binding a VS-skinned draw's
/// skin buffer at vertex slot 1 when the previous draw of the pass bound the same one.
fn skin_vb_track() -> bool {
    DRAW_SW_SKIN_VB_TRACK.load(std::sync::atomic::Ordering::Relaxed)
}
/// SKIN-VB-TRACK: re-read once per frame (from prepare_shadows), so a shot sequence can flip it inside one launch.
pub(crate) fn refresh_draw_switches() {
    let on = |k: &str| !std::env::var(k).is_ok_and(|v| v.trim() == "0");
    DRAW_SW_SKIN_VB_TRACK.store(on("WGR_SKIN_VB_TRACK"), std::sync::atomic::Ordering::Relaxed);
    DRAW_SW_SKIN_INSTANCE.store(on("WGR_SKIN_INSTANCE"), std::sync::atomic::Ordering::Relaxed);
}

// SKIN-PALETTE-ARRAY (2026-11-22, `WGR_SKIN_PALETTE_ARRAY=0` = before, read once): the bone palette is bound as ONE
// storage array (shaders/skin.wgsl) instead of one 128-matrix uniform block per draw at a dynamic offset, and every
// skinned draw / caster names its block through a per-slot u32 array (skin_blocks, shadow_skin_blocks). Same matrices
// and arithmetic, so the skinned vertices are bit-identical; what it buys is that skinned sections sharing mesh,
// section and pipeline can be ONE instanced draw (plan_3d buckets, shadow caster buckets) -- in the firefight the
// figures were ~700 colour + ~700 prepass + ~2,000 shadow draws, each on its own.
pub(crate) fn skin_palette_array() -> bool {
    static ON: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    *ON.get_or_init(|| !std::env::var("WGR_SKIN_PALETTE_ARRAY").is_ok_and(|v| v.trim() == "0"))
}

// SKIN-PALETTE-ARRAY: both arms of the skinned shaders compose and validate, in both object-group placements, and the
// array arm reads its block through skin_blocks at binding 12 while the uniform arm has neither.
#[test]
fn skin_palette_array_shaders_compose_both_ways() {
    use naga_oil::compose::{NagaModuleDescriptor, ShaderDefValue};
    for array in [false, true] {
        for (name, src) in [
            ("shader3d", crate::shaders::obj_group_last_source_for_tests(include_str!("shader3d.wgsl"))),
            ("shader3d group1", include_str!("shader3d.wgsl").to_string()),
            ("shadow_depth", include_str!("shadow_depth.wgsl").to_string()),
        ] {
            let mut composer = crate::shaders::build_composer();
            let mut defs = crate::shaders::shader_defs();
            defs.remove("SKIN_PALETTE_ARRAY");
            if array {
                defs.insert("SKIN_PALETTE_ARRAY".to_string(), ShaderDefValue::Bool(true));
            }
            let module = composer
                .make_naga_module(NagaModuleDescriptor { source: &src, file_path: name, shader_defs: defs, ..Default::default() })
                .unwrap_or_else(|e| panic!("{name} array={array}: {}", e.emit_to_string(&composer)));
            naga::valid::Validator::new(naga::valid::ValidationFlags::all(), naga::valid::Capabilities::all())
                .validate(&module)
                .unwrap_or_else(|e| panic!("{name} array={array}: {e:?}"));
            let has = |n: &str| module.global_variables.iter().any(|(_, g)| g.name.as_deref() == Some(n));
            assert_eq!(has("skin_blocks"), array, "{name}");
            let has_in = |n: &str| module.global_variables.iter().any(|(_, g)| g.name.as_deref().is_some_and(|m| m.contains(n)));
            assert_eq!(has_in("palette_all"), array, "{name} (imports are name-mangled)");
            let b12 = module.global_variables.iter().any(|(_, g)| {
                g.name.as_deref() == Some("skin_blocks") && g.binding.as_ref().is_some_and(|b| b.binding == 12)
            });
            assert_eq!(b12, array, "{name}: the blocks at binding 12");
        }
    }
}

// UMBAU-A4: per-frame breakdown of the replayed Direct ops (WGR_DIRECT_CLASS=1, every 300 frames).
fn direct_class_on() -> bool {
    static ON: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    *ON.get_or_init(|| std::env::var("WGR_DIRECT_CLASS").is_ok_and(|v| v.trim() == "1"))
}

// UMBAU-U1a: where a Direct op's vertices come from when it joins a run, or None if it must stay
// single. `has_skin` = the mesh carries skin data; `baked_base` = this frame's bake base for the
// draw's (palette, mesh), None when it is not baked (VS skinning, or no palette: bind pose drawn
// from the pool by draw_one, which WGPU-033 never batched either).
fn direct_batch_vertex_source(has_skin: bool, baked_base: Option<u32>, pool_base: u32, allow_baked: bool) -> Option<(bool, u32)> {
    if !has_skin {
        return Some((false, pool_base));
    }
    if !allow_baked {
        return None;
    }
    baked_base.map(|b| (true, b))
}

#[test]
fn umbau_u1a_only_baked_skinned_draws_join_runs() {
    // rigid: pool, whatever the switch
    assert_eq!(direct_batch_vertex_source(false, None, 7, false), Some((false, 7)));
    assert_eq!(direct_batch_vertex_source(false, None, 7, true), Some((false, 7)));
    // skinned, switch off: single as before
    assert_eq!(direct_batch_vertex_source(true, Some(40), 7, false), None);
    // baked: the baked buffer at the bake's base
    assert_eq!(direct_batch_vertex_source(true, Some(40), 7, true), Some((true, 40)));
    // skinned without a bake (VS skinning / bind pose): single
    assert_eq!(direct_batch_vertex_source(true, None, 7, true), None);
}

// Maximal runs (length >= 2) of consecutive equal `Some` signatures; `None` never joins a run.
fn direct_batch_runs<T: PartialEq>(sigs: &[Option<T>]) -> Vec<std::ops::Range<usize>> {
    let mut runs = Vec::new();
    let mut i = 0;
    while i < sigs.len() {
        if sigs[i].is_none() {
            i += 1;
            continue;
        }
        let mut j = i + 1;
        while j < sigs.len() && sigs[j] == sigs[i] {
            j += 1;
        }
        if j - i >= 2 {
            runs.push(i..j);
        }
        i = j;
    }
    runs
}

#[test]
fn direct_batch_runs_join_only_equal_neighbours() {
    let s = [None, Some(1), Some(1), Some(1), Some(2), None, Some(2), Some(2), Some(3), Some(1), Some(1)];
    assert_eq!(direct_batch_runs(&s), vec![1..4, 6..8, 9..11]);
    // a lone draw and a None in between stay single; equal values across a None never merge
    assert_eq!(direct_batch_runs(&[Some(5), None, Some(5)]), Vec::<std::ops::Range<usize>>::new());
    assert!(direct_batch_runs::<u8>(&[]).is_empty());
    assert!(direct_batch_runs(&[None::<u8>, None]).is_empty());
}

#[test]
fn direct_batch_mode_switch_parses() {
    assert_eq!(parse_direct_batch_mode(None), DirectBatchMode::All);
    assert_eq!(parse_direct_batch_mode(Some("1")), DirectBatchMode::All);
    assert_eq!(parse_direct_batch_mode(Some("all")), DirectBatchMode::All);
    assert_eq!(parse_direct_batch_mode(Some("0")), DirectBatchMode::Off);
    assert_eq!(parse_direct_batch_mode(Some("off")), DirectBatchMode::Off);
    assert_eq!(parse_direct_batch_mode(Some(" exact ")), DirectBatchMode::Exact);
}

fn direct_batch_replay_bits(d: &WgrDraw3D) -> u8 {
    (draw_replays_before_rays(d, false) as u8)
        | ((draw_replays_before_rays(d, true) as u8) << 1)
        | ((draw_replays_before_water(d) as u8) << 2)
        | ((draw_is_prepassed(d) as u8) << 3)
}

fn solid_blend_candidate(d: &WgrDraw3D) -> bool {
    let key = PipelineKey::from_draw(d, false);
    d.flags & crate::ffi::WGR_DRAW3D_BLEND_SECTION != 0
        && d.flags & (crate::ffi::WGR_DRAW3D_COCKPIT | crate::ffi::WGR_DRAW3D_MONITOR) == 0
        && key.blend == WgrBlend::Alpha as u8
        && key.offset == Offset::None
        && key.depth == WgrDepthMode::Test as u8
}

#[test]
fn solid_blend_prepass_takes_only_blend_pass_sections() {
    assert_eq!(crate::ffi::WGR_DRAW3D_BLEND_SECTION,8192);
    assert_eq!(crate::ffi::WGR_DRAW3D_BLEND_SECTION & (crate::ffi::WGR_DRAW3D_SNOW_RECEIVER | crate::ffi::WGR_DRAW3D_GROUND_RECEIVER),0);
    let mut d: WgrDraw3D = unsafe { std::mem::zeroed() };
    d.blend = WgrBlend::Alpha;
    d.depth = WgrDepthMode::Test;
    d.flags = crate::ffi::WGR_DRAW3D_BLEND_SECTION;
    assert!(solid_blend_candidate(&d));
    // not from the blend pass (a NoZWrite line, a particle)
    d.flags = 0;
    assert!(!solid_blend_candidate(&d));
    // cockpit glass: later segment, no prepass
    d.flags = crate::ffi::WGR_DRAW3D_BLEND_SECTION | crate::ffi::WGR_DRAW3D_COCKPIT;
    assert!(!solid_blend_candidate(&d));
    // decal offset
    d.flags = crate::ffi::WGR_DRAW3D_BLEND_SECTION | crate::ffi::DRAW3D_ON_SURFACE;
    assert!(!solid_blend_candidate(&d));
    // additive, or legacy depth-writing blend (WGR_COCKPIT_BLEND_LEGACY=1)
    d.flags = crate::ffi::WGR_DRAW3D_BLEND_SECTION;
    d.blend = WgrBlend::Additive;
    assert!(!solid_blend_candidate(&d));
    d.blend = WgrBlend::Alpha;
    d.depth = WgrDepthMode::TestWrite;
    assert!(!solid_blend_candidate(&d));
    // and the opaque set is unchanged
    d.blend = WgrBlend::Opaque;
    d.flags = 0;
    assert!(PipelineKey::from_draw(&d, false).prepassed());
    assert!(!solid_blend_candidate(&d));
}

#[test]
fn solid_twin_colour_pipeline_takes_no_mip_lift() {
    // WGPU-035: only the twin solid_blend_write_key builds loses the lift; its blend draw and
    // every cutout pipeline keep cutout_mip_alpha().
    let mut d: WgrDraw3D = unsafe { std::mem::zeroed() };
    d.blend = WgrBlend::Alpha;
    d.depth = WgrDepthMode::Test;
    d.flags = crate::ffi::WGR_DRAW3D_BLEND_SECTION;
    let base = PipelineKey::from_draw(&d, false);
    let twin = solid_blend_write_key(base);
    assert!(is_solid_blend_write_key(&twin));
    assert!(!is_solid_blend_write_key(&base));
    assert_eq!(colour_pipeline_mip_alpha(&twin), 0.0);
    assert_eq!(colour_pipeline_mip_alpha(&base), cutout_mip_alpha() as f64);
    // a foliage cutout (opaque, alpha_ref 0.5) keeps its lift
    d.blend = WgrBlend::Opaque;
    d.alpha_ref = 0.5;
    d.flags = 0;
    let leaf = PipelineKey::from_draw(&d, false);
    assert!(!is_solid_blend_write_key(&leaf));
    assert_eq!(colour_pipeline_mip_alpha(&leaf), cutout_mip_alpha() as f64);
}

// Per-level constant depth-bias magnitude for ZBias overlay faces (signs).
// Tunable live via WGR_ZBIAS_SCALE for z-fight debugging; default 4 per level.
fn zbias_scale() -> f32 {
    env_f32("WGR_ZBIAS_SCALE", 4.0)
}

// OnSurface decal offset magnitude (roads, footprint decals, notebook text).
// Tunable live via WGR_DECAL_SCALE; default 1 → the classic glPolygonOffset(-1,-1).
fn decal_scale() -> f32 {
    env_f32("WGR_DECAL_SCALE", 1.0)
}

// WGR_ROAD_PIXEL_CONFORM (default ON; 0 = the vertex-only conform): OnSurface draws on the
// plain per-draw path use `fs_surface`, which re-seats every FRAGMENT's depth on the terrain
// height field the vertex conform reads (shader3d.wgsl surface_pixel_depth). Owner, Arma 2
// Takistan (.tmp-shadow/a2clip): between two road vertices the road is a flat chord and the
// terrain is not, so wherever the ground bulges up between them it wins the depth test and
// pokes through the ribbon as terrain-triangle-shaped patches. No vertex-side fix can reach a
// between-vertex error; the per-pixel one hugs the rasterised ground everywhere.
pub(crate) fn road_pixel_conform() -> bool {
    static ON: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    *ON.get_or_init(|| {
        std::env::var("WGR_ROAD_PIXEL_CONFORM")
            .map(|v| !v.is_empty() && v != "0")
            .unwrap_or(true)
    })
}

// Metres an fs_surface fragment is pulled toward the camera along its view ray after the
// re-seat, on top of the vertex path's WGR_DECAL_SCALE bias. Small on purpose: the owner has
// also seen roads THROUGH mountains, which is what over-biasing looks like.
pub(crate) fn road_pixel_lift() -> f32 {
    env_f32("WGR_ROAD_PIXEL_LIFT", 0.02).min(1.0)
}

/// Ceiling on the along-ray road lift, as a fraction of the seated distance. The grazing
/// compensation in `surface_pixel_depth` is a division by |dir.y| and so is unbounded as the
/// ray flattens; this is what stops a near-horizontal ray pulling a road far enough forward to
/// show through a rise in front of it. `WGR_ROAD_PIXEL_LIFT_MAX_FRAC` sweeps it without a
/// rebuild, which is how the shipped value was chosen.
pub(crate) fn road_pixel_lift_max_frac() -> f32 {
    // 0.0716: the owner's swept value (2026-08-30), up from the first-guess 0.04.
    env_f32("WGR_ROAD_PIXEL_LIFT_MAX_FRAC", 0.0716).clamp(0.0005, 2.0)
}

/// Along-ray lift per metre of distance, before the grazing division. `WGR_ROAD_PIXEL_LIFT_PER_M`.
pub(crate) fn road_pixel_lift_per_m() -> f32 {
    env_f32("WGR_ROAD_PIXEL_LIFT_PER_M", 0.0067).clamp(0.0, 0.2)
}

/// The GAME-log announcement (the launcher discards stderr): which arm drew the roads.
pub(crate) fn road_pixel_conform_log_line() -> String {
    if road_pixel_conform() {
        format!(
            "wgpu road pixel conform: ON (WGR_ROAD_PIXEL_CONFORM=1) -- OnSurface draws re-seat \
             depth per fragment on the terrain height field, lift {:.3} m (WGR_ROAD_PIXEL_LIFT) \
             + 0.5 mm/m",
            road_pixel_lift()
        )
    } else {
        "wgpu road pixel conform: OFF (WGR_ROAD_PIXEL_CONFORM=0) -- vertex-only conform, \
         terrain can poke through the road ribbon between road vertices"
            .to_string()
    }
}

// Fraction of a NON-FIXTURE material's emissive kept at full night; see the `emissive_night`
// override in shader3d.wgsl for the measurement that motivates it. Default 0: the imported
// corpora use the lane as fixed-function brightness compensation (Arma 2 vegetation 2.6, Arma 3
// tree crowns 1.0), and at 1.0 whole forests self-illuminated at midnight -- surviving
// WGR_AUTO_EXPOSURE=0, so exposure was never the cause. Recognised fixtures are exempt via
// WGR_DRAW3D_NIGHT_EMITTER / WGR_MODEL_SECTION_NIGHT_EMITTER. WGR_EMISSIVE_NIGHT=1 is the A/B
// back to the old behaviour. Shared by the per-draw and the GPU-driven pipelines.
pub(crate) fn emissive_night() -> f32 {
    env_f32("WGR_EMISSIVE_NIGHT", 0.0).clamp(0.0, 1.0)
}

// Per-mip alpha gain for cutout foliage (gbuffer.wgsl mip_alpha_boost). Owner, Arma 2: "the
// leaves of trees only render when one comes extremely close" -- the canopy dissolves to
// speckle past ~15 m while its shadow stays full, because a sparse leaf card's mip alpha sinks
// under the 0.5 cutoff a few mips down. 0.5 per mip is the customary starting point;
// WGR_CUTOUT_MIP_ALPHA=0 restores the old behaviour for an A/B.
// REN-OBJ-001: whether vegetation cutouts sample GTAO + the interior-sky volume per fragment.
// Default OFF (they keep their canopy term); WGR_FOLIAGE_SCREEN_AO=1 is the A/B and the old look.
/// PERF-FAR-CROWN: (budget-filter from, tent-filter from) metres for leaf-card shadows.
/// WGR_FAR_CROWN_SHADOW=0 = off; =<budget>,<tent> overrides 40,120.
pub(crate) fn far_crown_shadow() -> (f32, f32) {
    static V: std::sync::OnceLock<(f32, f32)> = std::sync::OnceLock::new();
    *V.get_or_init(|| match std::env::var("WGR_FAR_CROWN_SHADOW") {
        Ok(v) if v.trim() == "0" => (0.0, 0.0),
        Ok(v) => {
            let p: Vec<f32> = v.split(',').filter_map(|s| s.trim().parse().ok()).collect();
            if p.len() == 2 && p[0] > 0.0 && p[1] >= p[0] { (p[0], p[1]) } else { (40.0, 120.0) }
        }
        Err(_) => (40.0, 120.0),
    })
}

/// PERF-FAR-OBJECT-SHADOW lever: on (default) hands shade() a negative tent distance, which
/// extends the crown's distance shadow filter to every surface. WGR_FAR_OBJECT_SHADOW=0 = leaf
/// cards only (the pre-2026-10-23 behaviour).
pub(crate) fn far_crown_shadow_tent_signed() -> f32 {
    static ON: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    let on = *ON.get_or_init(|| std::env::var("WGR_FAR_OBJECT_SHADOW").map(|v| v.trim() != "0").unwrap_or(true));
    let tent = far_crown_shadow().1;
    if on { -tent } else { tent }
}

pub(crate) fn foliage_screen_ao() -> f32 {
    static V: std::sync::OnceLock<f32> = std::sync::OnceLock::new();
    *V.get_or_init(|| {
        std::env::var("WGR_FOLIAGE_SCREEN_AO")
            .map(|v| if v.trim() == "1" { 1.0 } else { 0.0 })
            .unwrap_or(0.0)
    })
}

// RFG-129: whether blend-pass sections off any surface (glass) sample GTAO. Default OFF: what
// they would read is the AO of the geometry behind them. WGR_BLEND_SECTION_SCREEN_AO=1 = old look.
pub(crate) fn blend_section_screen_ao() -> f32 {
    static V: std::sync::OnceLock<f32> = std::sync::OnceLock::new();
    *V.get_or_init(|| {
        std::env::var("WGR_BLEND_SECTION_SCREEN_AO")
            .map(|v| if v.trim() == "1" { 1.0 } else { 0.0 })
            .unwrap_or(0.0)
    })
}

// REN-OBJ-003: WGR_OBJECT_COUNT_FRAGMENTS=1 builds the object pipelines with the fragment census
// on. Off by default: a counting run's timings are not quotable.
pub(crate) fn count_fragments() -> f32 {
    static V: std::sync::OnceLock<f32> = std::sync::OnceLock::new();
    *V.get_or_init(|| {
        std::env::var("WGR_OBJECT_COUNT_FRAGMENTS")
            .map(|v| if v.trim() == "1" { 1.0 } else { 0.0 })
            .unwrap_or(0.0)
    })
}

// REN-OBJ-004: the prepassed colour pipelines (both families) test depth before the fragment
// shader runs. ON by default since 2026-09-03: Everon perf_combat, three alternating runs per
// arm, Objects colour alpha-test 1.77 -> 0.29 ms, colour solid 0.37 -> 0.08, GPU frame
// 22.4 -> 19.1, crops identical. WGR_OBJECT_EARLY_Z=0 restores the late test; inert on a
// device without SHADER_EARLY_DEPTH_TEST, where the early entries are not compiled at all.
pub(crate) fn object_early_z() -> bool {
    static V: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    *V.get_or_init(|| {
        crate::shaders::early_depth_supported()
            && !std::env::var("WGR_OBJECT_EARLY_Z").map(|v| v.trim() == "0").unwrap_or(false)
    })
}

/// SHADOW-LAYER-KEEP (see prepare_shadows). Default ON, polled per frame; `WGR_SHADOW_LAYER_KEEP=0` = before.
pub(crate) fn shadow_layer_keep() -> bool {
    !std::env::var("WGR_SHADOW_LAYER_KEEP").is_ok_and(|v| v.trim() == "0")
}

// OBJ-DEPTH-EQUAL (default ON since 2026-11-16, WGR_OBJECT_DEPTH_EQUAL=0 off): the prepassed main colour pass of the
// retained set tests depth EQUAL instead of GreaterEqual, so a cutout card's transparent texels (nearer
// than the depth behind them) are rejected before the colour shader instead of shaded and discarded.
// Exact because every colour-drawn fragment has the prepass's depth: when PREPASS-OCCL kept instances
// out of the prepass (last frame's Hi-Z) that this frame's colour cull admits, a DEPTH REFILL pass
// (draw_gpu_driven_refill, compare Greater) writes their depth + normal first.
pub(crate) fn object_depth_equal() -> bool {
    static V: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    *V.get_or_init(|| {
        object_early_z() && std::env::var("WGR_OBJECT_DEPTH_EQUAL").map(|v| v.trim() != "0").unwrap_or(true)
    })
}

/// REFILL-MARK: whether the prepass cull keeps its per-cluster Hi-Z test under OBJ-DEPTH-EQUAL
/// (WGR_DEPTH_EQUAL_MAIN_CLUSTERS, default 1). Off, the prepass draws every cluster of an instance it keeps:
/// in the Grove forest that cost 0.6-1.3 ms of prepass (2026-11-16, forest M0 poses).
pub(crate) fn depth_equal_main_clusters() -> bool {
    static V: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    *V.get_or_init(|| std::env::var("WGR_DEPTH_EQUAL_MAIN_CLUSTERS").map(|v| v.trim() != "0").unwrap_or(true))
}

/// OBJ-DEPTH-EQUAL: how the instances the prepass cull left out get drawn. Default (SPLIT-DRAW): through the
/// depth-writing GreaterEqual colour pipeline, as before. WGR_DEPTH_EQUAL_REFILL=1: a depth refill pass first
/// (prepass shader, compare Greater) and then EQUAL like the rest -- slower whenever an instance is marked
/// for one hidden cluster, since the refill redraws it whole (roadside 17.1 M vs 11.6 M prepass fragments).
pub(crate) fn depth_equal_solid() -> bool {
    static V: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    *V.get_or_init(|| std::env::var("WGR_DEPTH_EQUAL_SOLID").map(|v| v.trim() == "1").unwrap_or(false))
}

pub(crate) fn depth_equal_refill() -> bool {
    static V: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    *V.get_or_init(|| std::env::var("WGR_DEPTH_EQUAL_REFILL").map(|v| v.trim() == "1").unwrap_or(false))
}

pub(crate) fn cutout_mip_alpha() -> f32 {
    env_f32("WGR_CUTOUT_MIP_ALPHA", 0.5).clamp(0.0, 4.0)
}

// Restore the historical PANIC when a per-frame staging allocation is refused.
//
// OFF by default: a refused allocation is an out-of-memory condition, and unwinding the
// render thread for it turns a recoverable frame into a lost one. Measured on DayZ
// Chernarus at 2.85x the residency budget (6.13 GB tracked / 2.15 GB budget): 697 identical
// `.expect("world staging view")` unwinds in a single ten-minute run. Set
// WGR_STAGING_STRICT=1 to get the panic (and a backtrace) back for a reproducible failure.
fn staging_strict() -> bool {
    static STRICT: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    *STRICT.get_or_init(|| std::env::var("WGR_STAGING_STRICT").is_ok_and(|v| v != "0"))
}

// 1, 10, 100, ... — the throttle for a diagnostic whose failure mode repeats every frame.
fn is_power_of_ten(n: u64) -> bool {
    let mut v = n;
    if v == 0 {
        return false;
    }
    while v % 10 == 0 {
        v /= 10;
    }
    v == 1
}

// WGR_LOD_CENSUS=1: log the main view's heaviest models every 600 frames (diagnostic only).
fn lod_census_enabled() -> bool {
    static ON: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    *ON.get_or_init(|| std::env::var("WGR_LOD_CENSUS").as_deref() == Ok("1"))
}
fn lod_census_names() -> &'static std::sync::Mutex<std::collections::HashMap<u32, String>> {
    static NAMES: std::sync::OnceLock<std::sync::Mutex<std::collections::HashMap<u32, String>>> =
        std::sync::OnceLock::new();
    NAMES.get_or_init(Default::default)
}

pub(crate) fn env_f32(name: &'static str, default: f32) -> f32 {
    use std::collections::HashMap;
    use std::sync::{Mutex, OnceLock};
    static CACHE: OnceLock<Mutex<HashMap<&'static str, f32>>> = OnceLock::new();
    let mut map = CACHE
        .get_or_init(|| Mutex::new(HashMap::new()))
        .lock()
        .unwrap();
    *map.entry(name).or_insert_with(|| {
        std::env::var(name)
            .ok()
            .and_then(|v| v.parse::<f32>().ok())
            // `> 0.0` here silently swallowed the single most useful value these knobs have.
            // Every one of them is a SCALE multiplied into an effect, so 0 means "ablate this
            // and show me the frame without it" — and it was being turned back into 1.0, i.e.
            // the effect at FULL strength. So `WGR_DECAL_SCALE=0` did not disable the decal
            // depth bias, it left it exactly as it was, and every prior conclusion of the form
            // "ablated the decal bias, nothing changed, therefore the bias is not the mechanism"
            // is void: that ablation never ran. Accept 0, reject only negatives and NaN
            // (NaN is excluded by the comparison, which is false for NaN in either direction).
            .filter(|v| *v >= 0.0 && v.is_finite())
            .unwrap_or(default)
    })
}

/// Only this set already has depth before water/clouds/shafts are composited.
pub(crate) fn draw_is_prepassed(d: &WgrDraw3D) -> bool {
    PipelineKey::from_draw(d, false).prepassed()
}

fn weather_source_draw(d: &WgrDraw3D) -> bool {
    d.index_count > 0 && draw_is_prepassed(d) &&
        d.flags & (crate::ffi::DRAW3D_ON_SURFACE | crate::ffi::WGR_DRAW3D_COCKPIT |
            crate::ffi::WGR_DRAW3D_MONITOR) == 0
}

pub(crate) fn draw_replays_before_rays(d: &WgrDraw3D, cutout_only: bool) -> bool {
    draw_is_prepassed(d) && (!cutout_only || d.alpha_ref > 0.0)
        && d.flags & (crate::ffi::WGR_DRAW3D_COCKPIT | crate::ffi::WGR_DRAW3D_MONITOR) == 0
}

/// Solid colour submitted after the sea still belongs in front of its transparent pass.
/// Prepassed cutouts too: their depth is already in the buffer, so drawn after the sea they painted
/// over it -- a swimmer's alpha-tested uniform showed whole and dry 1.4 m under the surface, with no
/// waterline (owner, 2026-10-10). Before the sea, the water covers what is under it.
/// Ground-conformed road decals also belong here: replaying their alpha colour after
/// clouds would paint roads over an opaque cloud bank. Their receiver is the terrain
/// already in depth; moving colour needs neither an alpha depth write nor another pass.
pub(crate) fn draw_replays_before_water(d: &WgrDraw3D) -> bool {
    let ground_decal = d.flags & crate::ffi::DRAW3D_ON_SURFACE != 0
        && d.flags & (crate::ffi::WGR_DRAW3D_COCKPIT | crate::ffi::WGR_DRAW3D_MONITOR |
            crate::ffi::WGR_DRAW3D_GLASS) == 0
        && d.palette_slot == NO_PALETTE
        && d.conform2[2] == 2.0
        && matches!(d.depth, WgrDepthMode::Test | WgrDepthMode::TestWrite)
        && matches!(d.blend, WgrBlend::Alpha | WgrBlend::Opaque);
    draw_replays_before_rays(d, false) || ground_decal
}

#[test]
fn ground_road_colour_precedes_clouds_without_moving_glass_or_overlays() {
    let mut road: WgrDraw3D = unsafe { std::mem::zeroed() };
    road.flags = crate::ffi::DRAW3D_ON_SURFACE;
    road.blend = WgrBlend::Alpha;
    road.depth = WgrDepthMode::Test;
    road.palette_slot = NO_PALETTE;
    road.conform2[2] = 2.0;
    assert!(draw_replays_before_water(&road));
    assert!(!draw_is_prepassed(&road), "road alpha must not acquire opaque depth");
    for flag in [crate::ffi::WGR_DRAW3D_COCKPIT, crate::ffi::WGR_DRAW3D_MONITOR,
        crate::ffi::WGR_DRAW3D_GLASS] {
        let mut excluded = road;
        excluded.flags |= flag;
        assert!(!draw_replays_before_water(&excluded));
    }
    for mode in [0.0, 1.0, f32::NAN] {
        let mut excluded = road;
        excluded.conform2[2] = mode;
        assert!(!draw_replays_before_water(&excluded));
    }
    let mut excluded = road;
    excluded.flags = 0;
    assert!(!draw_replays_before_water(&excluded));
    excluded = road;
    excluded.depth = WgrDepthMode::None;
    assert!(!draw_replays_before_water(&excluded));
    excluded = road;
    excluded.palette_slot = 0;
    assert!(!draw_replays_before_water(&excluded));
    for blend in [WgrBlend::Shadow, WgrBlend::Additive, WgrBlend::ReliefMultiply] {
        excluded = road;
        excluded.blend = blend;
        assert!(!draw_replays_before_water(&excluded));
    }
}

#[test]
fn cutout_ray_replay_preserves_solids_blends_and_cockpits() {
    let mut d: WgrDraw3D = unsafe { std::mem::zeroed() };
    d.blend = WgrBlend::Opaque;
    d.depth = WgrDepthMode::TestWrite;
    d.palette_slot = NO_PALETTE;
    assert!(!draw_replays_before_rays(&d, true));
    assert!(draw_replays_before_rays(&d, false));
    d.alpha_ref = 0.5;
    assert!(draw_replays_before_rays(&d, true));
    d.blend = WgrBlend::Alpha;
    assert!(!draw_replays_before_rays(&d, true));
    d.blend = WgrBlend::Opaque;
    d.flags |= crate::ffi::WGR_DRAW3D_COCKPIT;
    assert!(!draw_replays_before_rays(&d, true));
    d.flags = crate::ffi::WGR_DRAW3D_MONITOR;
    assert!(!draw_replays_before_rays(&d, true));
}

#[test]
fn water_replay_moves_only_solid_prepassed_world_geometry() {
    let mut d: WgrDraw3D = unsafe { std::mem::zeroed() };
    d.blend = WgrBlend::Opaque;
    d.depth = WgrDepthMode::TestWrite;
    d.palette_slot = NO_PALETTE;
    assert!(draw_replays_before_water(&d));
    d.alpha_ref = 0.5;
    assert!(draw_replays_before_water(&d), "a prepassed cutout (a swimmer's uniform) belongs under the sea");
    d.alpha_ref = 0.0;
    d.blend = WgrBlend::Alpha;
    assert!(!draw_replays_before_water(&d));
    d.blend = WgrBlend::Opaque;
    d.flags = crate::ffi::WGR_DRAW3D_COCKPIT;
    assert!(!draw_replays_before_water(&d));
}

#[test]
fn atmospheric_replay_only_moves_prepassed_objects() {
    let key = PipelineKey {
        blend: WgrBlend::Opaque as u8,
        depth: WgrDepthMode::TestWrite as u8,
        offset: Offset::None,
        alpha_ref_bits: 0.0f32.to_bits(),
        skinned: false,
        double_sided: false,
        depth_write_off: false,
    };
    assert!(key.prepassed());
    assert!(PipelineKey { alpha_ref_bits: 0.5f32.to_bits(), skinned: true, ..key }.prepassed());
    for blend in [WgrBlend::Alpha, WgrBlend::Shadow] {
        assert!(!PipelineKey { blend: blend as u8, ..key }.prepassed());
    }
    for depth in [WgrDepthMode::None, WgrDepthMode::Test, WgrDepthMode::TestSoft] {
        assert!(!PipelineKey { depth: depth as u8, ..key }.prepassed());
    }
    for offset in [Offset::Decal, Offset::ZBias(1), Offset::Shadow] {
        assert!(!PipelineKey { offset, ..key }.prepassed());
    }
}

impl PipelineKey {
    fn from_draw(d: &WgrDraw3D, skinned: bool) -> Self {
        let zbias_level = ((d.flags & DRAW3D_ZBIAS_MASK) >> DRAW3D_ZBIAS_SHIFT) as u8;
        let offset = if d.blend == WgrBlend::Shadow {
            Offset::Shadow
        } else if d.flags & DRAW3D_ON_SURFACE != 0 {
            Offset::Decal
        } else if zbias_level > 0 {
            Offset::ZBias(zbias_level)
        } else {
            Offset::None
        };
        PipelineKey {
            blend: d.blend as u8,
            depth: d.depth as u8,
            offset,
            alpha_ref_bits: d.alpha_ref.to_bits(),
            skinned,
            double_sided: d.flags & crate::ffi::WGR_DRAW3D_DOUBLE_SIDED != 0,
            depth_write_off: false,
        }
    }

    // The prepassed opaque set (decision 4): opaque blend, no polygon offset, depth
    // test+write. Foliage (alpha_ref > 0) qualifies; skinned qualifies. Transparents,
    // decals/ZBias and the shadow-darken pass do not. Derives entirely from the key.
    fn prepassed(&self) -> bool {
        self.blend == WgrBlend::Opaque as u8
            && self.offset == Offset::None
            && self.depth == WgrDepthMode::TestWrite as u8
    }

    fn with_write_off(mut self) -> Self {
        self.depth_write_off = true;
        self
    }
}

// The engine's bone-palette cap (MATRIX_4_ARRAY(matrix, 128)); one skinned draw
// occupies this many matrices in the palette pool and in the shader UBO.
const PALETTE_SIZE: usize = 128;

pub(crate) fn palette_upload_batch_enabled() -> bool {
    static ENABLED: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    *ENABLED.get_or_init(|| std::env::var("WGR_PALETTE_UPLOAD_BATCH").map(|v| v != "0").unwrap_or(true))
}

fn contiguous_palette_bytes(palette: &[WgrMat4], stride: u64) -> Option<&[u8]> {
    let slots = palette.len() / PALETTE_SIZE;
    let block_bytes = (PALETTE_SIZE * std::mem::size_of::<WgrMat4>()) as u64;
    if slots == 0 || stride != block_bytes {
        return None;
    }
    Some(bytemuck::cast_slice(&palette[..slots * PALETTE_SIZE]))
}

#[test]
fn palette_batch_matches_every_legacy_slot_byte() {
    let stride = (PALETTE_SIZE * std::mem::size_of::<WgrMat4>()) as u64;
    for slots in [1, 2, 320] {
        let matrices: Vec<WgrMat4> = (0..slots * PALETTE_SIZE + 3)
            .map(|i| std::array::from_fn(|j| f32::from_bits(0x7fc00000 | (i * 16 + j) as u32)))
            .collect();
        let mut legacy = Vec::new();
        for s in 0..slots {
            legacy.extend_from_slice(bytemuck::cast_slice(&matrices[s * PALETTE_SIZE..(s + 1) * PALETTE_SIZE]));
        }
        assert_eq!(contiguous_palette_bytes(&matrices, stride).unwrap(), legacy);
    }
}

#[test]
fn palette_batch_keeps_padded_or_incomplete_layouts_on_legacy_path() {
    let stride = (PALETTE_SIZE * std::mem::size_of::<WgrMat4>()) as u64;
    let matrices = vec![[0.0; 16]; PALETTE_SIZE];
    assert!(contiguous_palette_bytes(&matrices, stride + 256).is_none());
    assert!(contiguous_palette_bytes(&matrices, stride - 256).is_none());
    assert!(contiguous_palette_bytes(&matrices[..PALETTE_SIZE - 1], stride).is_none());
    assert!(contiguous_palette_bytes(&[], stride).is_none());
}

// Eight vec4 lanes, matching Material in shader3d.wgsl, including separate
// sun-folded and raw local specular so sunset cannot erase lamp highlights.
const MATERIAL_SIZE: u64 = 160;

// Fixed capacity of the frame-global light storage buffer (group 0). The
// active count per frame rides in WgrCamera::cam_pos.w; slots beyond it aren't read.
const MAX_LIGHTS: u64 = 256;

// shaders/color.wgsl `srgb_to_linear`, per channel, for the linear half of the light buffer.
// The shader's select() takes `lo` for c <= 0.04045 and the pow otherwise; pow of a negative
// base is undefined there and only reachable through `lo`, so the branch is the same.
fn srgb_to_linear_light(c: f32) -> f32 {
    if c <= 0.04045 {
        c / 12.92
    } else {
        ((c + 0.055) / 1.055).powf(2.4)
    }
}

// One per-draw entry in the world storage buffer, indexed by @builtin(instance_index).
// The world matrix plus the terrain-conform plane (see WgrDraw3D::conform* and
// the `Object` struct in shader3d.wgsl). Widened from a bare matrix so vegetation can
// upload one shared undeformed mesh and conform per instance in the vertex shader.
#[repr(C)]
#[derive(Clone, Copy, bytemuck::Pod, bytemuck::Zeroable)]
struct ObjectGpu {
    world: WgrMat4,
    conform0: WgrVec4,
    conform1: WgrVec4,
    conform2: WgrVec4,
}

// Per-draw material lighting, uploaded into the group(1)/binding(1) UBO. Fields
// are already folded on the C++ side (WgrDraw3D::mat_*); this is just the GPU
// layout. Only rgb is read by the shader.
#[repr(C)]
#[derive(Clone, Copy, bytemuck::Pod, bytemuck::Zeroable)]
struct MaterialUbo {
    emissive: [f32; 4],
    sun_ambient: [f32; 4],
    sun_diffuse: [f32; 4],
    light_diffuse: [f32; 4],
    light_ambient: [f32; 4],
    specular: [f32; 4],
    normal_map: [f32; 4], // x packed texture/sampler, y debug view, z enabled
    local_specular: [f32; 4],
    reflect0: [f32; 4], // REFLECT-001: roughness, F0, metal, clear coat (zero = off)
    reflect1: [f32; 4], // class, coat roughness, source, debug view
}

const _: () = assert!(std::mem::size_of::<MaterialUbo>() == MATERIAL_SIZE as usize);

#[cfg(test)]
mod local_specular_tests {
    #[test]
    fn raw_local_specular_reaches_both_object_paths() {
        assert!(include_str!("shader3d.wgsl").contains("m.local_specular = material.local_specular.rgb"));
        assert!(include_str!("gpu_driven.wgsl").contains("m.local_specular = sm.specular.rgb"));
        let lighting = include_str!("../shaders/lighting.wgsl");
        assert!(lighting.contains("gloss * atten * cone"));
        let shading = include_str!("../shaders/shading.wgsl");
        assert!(shading.contains("m_local_specular = m_local_specular * mat.spec_mask"));
        assert!(shading.contains("let raw = sun + local.diffuse"));
    }
}

#[cfg(test)]
mod reflect_lane_tests {
    // WGR_WINDOW_GLASS: a building-glass section (class 13, ReflectMaterial.hpp) is glass only on
    // its translucent texels. Its opaque texels -- the wall of a facade that carries its panes --
    // are unclassified BEFORE shade(), so they draw exactly as with the switch off, and the
    // reflection composite is scaled by the same per-texel weight.
    #[test]
    fn building_glass_is_masked_by_texel_alpha() {
        let src = include_str!("shader3d.wgsl");
        assert!(src.contains("const BUILDING_GLASS_CLASS: u32 = 13u;"));
        assert!(src.contains("return smoothstep(0.0, 0.02, a) * (1.0 - smoothstep(0.86, 0.96, a));"));
        let reset = src.find("if (u32(m.refl_b.x + 0.5) == BUILDING_GLASS_CLASS && glass_w <= 0.0) {").unwrap();
        assert!(reset < src.find("var rgb = shade(").unwrap(), "opaque texels must be unclassified before shade()");
        assert!(src.contains("let spec = (env_base * fb * (1.0 - fc) + env_coat * fc) * gw;"));
        assert!(src.contains("* occ_b * (1.0 - clamp(m.refl_a.z, 0.0, 1.0)) * gw);"));
        assert!(src.contains("case 13u: { return vec3<f32>(0.10, 0.95, 0.45); }"));
        // The window curve (RFG-164) and the absorbing tint apply to building panes only.
        assert!(src.contains(
            "fb = vec3<f32>(GLASS_FRESNEL_BIAS + (1.0 - GLASS_FRESNEL_BIAS) * pow(1.0 - ndv, GLASS_FRESNEL_POWER));"
        ));
        assert!(src.contains("film = mix(out_rgb, out_rgb * BUILDING_GLASS_FILM, gw);"));
        // Breakable panes: the break list rides in the SSR uniform, sized like the Rust side, and
        // only pane texels (glass_w > 0.5) are cut -- the wall of a facade never is.
        assert!(src.contains("glass: array<vec4<f32>, 64>,"));
        assert_eq!(super::reflect_ssr::GLASS_BREAKS_MAX, 64);
        assert!(src.contains("if (glass_w > 0.5 && building_glass_broken(in.world_pos + frame.cam_pos.xyz)) {"));
        // FIRE-VEIL: the alpha-blended draws read the fire volumes' veil (group 1, 9/10) behind the
        // smoke, and only while it is live this frame; the march writes it (fs_fire_veil).
        assert!(src.contains("@group(1) @binding(9) var fire_veil: texture_2d<f32>;"));
        assert!(src.contains("@group(1) @binding(10) var fire_veil_at: texture_2d<f32>;"));
        assert!(src.contains("if (translucent > 0.5 && ssr.tune.w > 0.5 && material.local_specular.w != -1.0) {"));
        assert!(src.contains("out_rgb = mix(out_rgb, out_rgb * veil.a + veil.rgb, behind);"));
        let march = include_str!("../fire/fire_march.wgsl");
        assert!(march.contains("fn fs_fire_veil(") && march.contains("let m = marchRay(frag.xy, ndc, dir);"));
        let shading = include_str!("../shaders/shading.wgsl");
        assert!(shading.contains("const REFLECT_CLASS_BUILDING_GLASS: u32 = 13u;"));
        assert!(shading.contains("spec_r = building_glass_glint(max(spec_r, vec3<f32>(0.0)), 3.0 * max(sun_peak, 1e-3));"));
        assert!(shading.contains("lamps = building_glass_glint(lamps, 2.0);"));
    }

    // D.1: the specular-map slot rides in reflect1.z; the shader takes the source back out.
    #[test]
    fn specular_map_slot_packs_into_reflect1_z() {
        let packed = super::reflect1_with_specular_map([3.0, 0.08, 4.0, 0.0], 1234, 2);
        assert_eq!(packed[0], 3.0);
        assert_eq!(packed[1], 0.08);
        let bits = packed[2].to_bits();
        assert_eq!(bits >> 6, 1234);
        assert_eq!((bits >> 3) & 7, 2);
        assert_eq!(bits & 7, 4);
        // Unclassified (WGR_REFLECT off): untouched zero lanes.
        assert_eq!(super::reflect1_with_specular_map([0.0; 4], 99, 1), [0.0; 4]);
        // MAT-LEGACY-RVMAT-SKINNED: unclassified + SPECULAR_MAP packs slot and sampler, source 0.
        let direct = super::direct_reflect1([0.0; 4], crate::ffi::WGR_DRAW3D_SPECULAR_MAP, 99, 1);
        assert_eq!(direct[2].to_bits(), (99 << 6) | (1 << 3));
        assert_eq!(super::direct_reflect1([0.0; 4], 0, 99, 1), [0.0; 4]);
        assert_eq!(super::direct_reflect1([0.0; 4], crate::ffi::WGR_DRAW3D_SPECULAR_MAP, 0, 1), [0.0; 4]);
        assert_eq!(super::direct_reflect1([3.0, 0.08, 4.0, 0.0], crate::ffi::WGR_DRAW3D_SPECULAR_MAP, 1234, 2),
                   super::reflect1_with_specular_map([3.0, 0.08, 4.0, 0.0], 1234, 2));
        let src = include_str!("shader3d.wgsl");
        assert!(src.contains("let refl_packed = bitcast<u32>(r1.z);"));
        assert!(src.contains("o.b.z = f32(refl_packed & 7u);"));
    }

    // REFLECT-001 phase B: the two appended lanes reach the per-draw Material in the same
    // order the C ABI declares them, and only a non-zero debug view reads them, so a frame
    // with WGR_REFLECT off (all-zero lanes) shades exactly as before.
    #[test]
    fn reflect_lanes_are_appended_and_inert_when_zero() {
        let src = include_str!("shader3d.wgsl");
        let material = src.split("struct Material {").nth(1).unwrap().split("};").next().unwrap();
        let ls = material.find("local_specular:").unwrap();
        let r0 = material.find("reflect0:").unwrap();
        let r1 = material.find("reflect1:").unwrap();
        assert!(ls < r0 && r0 < r1, "reflect lanes must follow local_specular, in ABI order");
        assert!(src.contains("let reflect_view = u32(material.reflect1.w + 0.5);"));
        assert!(src.contains("if (reflect_view != 0u && reflect_view != 7u) {"));
        // Phase C: the lanes reach shade() and the env reflection, and a classified surface
        // takes neither the legacy Blinn lobe nor the SH sky sheen (no double highlight).
        assert!(src.contains("m.refl_a = material.reflect0;") && src.contains("m.refl_b = material.reflect1;"));
        assert!(src.contains("if (reflect_classified(m, linear) && reflect_class_mirrors(m)"));
        let shading = include_str!("../shaders/shading.wgsl");
        assert!(shading.contains("} else if (m_spec_power > 0.0) {"));
        assert!(shading.contains("sky_spec = vec4<f32>(0.0, 0.0, 0.0, 1.0);"));
        assert!(shading.contains("return mat.refl_b.x > 0.5 && linear > 0.5;"));
        assert_eq!(super::MATERIAL_SIZE, 160);
        assert_eq!(std::mem::size_of::<crate::ffi::WgrDraw3D>(), 336);
    }
}

#[test]
fn material_debug_views_are_shared_by_both_object_paths() {
    // These are presentation-only views. Pin the shared IDs and both shader consumers so a
    // new mode cannot silently work for retained objects while the direct path keeps an older
    // numeric mapping (or vice versa).
    let frame = include_str!("../shaders/frame.wgsl");
    for (name, value) in [
        ("MATDBG_VIEW_FULL", 0u32),
        ("MATDBG_VIEW_BASE_COLOR", 1),
        ("MATDBG_VIEW_NORMAL", 2),
        ("MATDBG_VIEW_AMBIENT_SHADOW", 3),
        ("MATDBG_VIEW_SPECULAR_GLOSS", 4),
        ("MATDBG_VIEW_UV", 5),
        ("MATDBG_VIEW_LIGHTING", 6),
    ] {
        assert!(
            frame.contains(&format!("const {name}: u32 = {value}u;")),
            "frame.wgsl must own stable material-debug ID {name}"
        );
    }
    for (name, src) in [
        ("shader3d.wgsl", include_str!("shader3d.wgsl")),
        ("gpu_driven.wgsl", include_str!("gpu_driven.wgsl")),
    ] {
        for view in [
            "MATDBG_VIEW_BASE_COLOR",
            "MATDBG_VIEW_NORMAL",
            "MATDBG_VIEW_AMBIENT_SHADOW",
            "MATDBG_VIEW_SPECULAR_GLOSS",
            "MATDBG_VIEW_UV",
            "MATDBG_VIEW_LIGHTING",
        ] {
            assert!(src.contains(view), "{name} must consume {view}");
        }
        assert!(src.contains("gtao_ao(in.clip.xy)"), "{name} must expose the screen-AO view");
    }
}

// One indexed indirect draw command, the layout every backend's
// draw_indexed_indirect / multi_draw_indexed_indirect consumes (Vulkan/DX/Metal all
// agree, 20 bytes). Stage 2 (docs/gpu-culling-and-depth-plan.md) builds these on the
// CPU from the instancing plan; Stage 3's cull compute writes the same layout. Under
// indirect the pool buffers are bound WHOLE, so `base_vertex` = the mesh's vbase and
// `first_index` = its ibase + the section start; `first_instance` = the bucket's
// base_instance (needs the INDIRECT_FIRST_INSTANCE feature), selecting each instance's
// world/material slot exactly as the direct path's base_instance range does.
#[repr(C)]
#[derive(Clone, Copy, bytemuck::Pod, bytemuck::Zeroable)]
struct DrawIndexedIndirectArgs {
    index_count: u32,
    instance_count: u32,
    first_index: u32,
    base_vertex: i32,
    first_instance: u32,
}

const INDIRECT_ARG_SIZE: u64 = std::mem::size_of::<DrawIndexedIndirectArgs>() as u64;

// Column-major identity, packed into the per-instance world SSBO / ShadowCasterGpu for
// a baked skinned draw: the compute bake already folded the camera-relative world into
// the palette (palette[i] = world * bone[i]), so the rigid pipeline must NOT re-apply it.
const IDENTITY_MAT4: WgrMat4 = [
    1.0, 0.0, 0.0, 0.0, //
    0.0, 1.0, 0.0, 0.0, //
    0.0, 0.0, 1.0, 0.0, //
    0.0, 0.0, 0.0, 1.0,
];

// The per-draw entry for the world SSBO (REN-TEMP-002). A draw the skin bake covers
// (bake is on AND prepare_skin_bake planned this (palette_slot, mesh)) MUST pack an
// identity world + no conform: the C++ side folds the camera-relative world into every
// palette matrix (EngineWgpu.cpp BeginMeshTL), so the baked vertices are already
// world-transformed, and the rigid pipeline the baked draw routes through applies
// objects[instance].world on top of them. Packing the real world here applies the
// world TWICE and moves every skinned character far off-screen — the "invisible
// soldiers, floating rigid weapon proxies" DLSS symptom. The predicate must mirror
// baked_draw_base exactly (same map, same key), or draw routing and world packing
// disagree — which is precisely how the bug shipped: 728f4035 disconnected routing and
// (consistently) disabled this identity pack; 60c9d63c reconnected routing but not the
// pack. Free function so the seam is testable without a device (see
// baked_world_packing tests).
fn object_gpu_for_draw(
    d: &WgrDraw3D,
    bake_on: bool,
    base_map: &FxHashMap<(u32, u64), u32>,
) -> ObjectGpu {
    let baked =
        bake_on && d.palette_slot != NO_PALETTE && base_map.contains_key(&(d.palette_slot, d.mesh));
    if baked {
        ObjectGpu {
            world: IDENTITY_MAT4,
            conform0: [0.0; 4],
            conform1: [0.0; 4],
            conform2: [0.0; 4],
        }
    } else {
        ObjectGpu {
            world: d.world,
            conform0: d.conform0,
            conform1: d.conform1,
            conform2: d.conform2,
        }
    }
}

// One compute-skin-bake dispatch (docs/compute-skin-bake-plan.md): all instances of one
// skinned mesh, baked into `skinned_vbuf` starting at `out_base_vertex`. Phase 1 always
// has instance_count == 1 (one dispatch per distinct palette_slot); Phase 2 flattens
// same-mesh instances into a single dispatch. `palette_base` is the absolute palette
// block of instance 0 (== the draw/caster's palette_slot).
struct BakeGroup {
    mesh: MeshKey,
    palette_base: u32,
    out_base_vertex: u32,
    instance_count: u32,
    vert_count: u32,
    // The mesh's first vertex in the shared geometry pool: the bake reads its rest-pose
    // source from `pool.vbuf` starting here (docs/gpu-culling-and-depth-plan.md §2.1).
    in_base_vertex: u32,
    // HW-RT: the camera of the colour draw that planned this group, or BAKE_FROM_CASTER when only a
    // shadow caster did. Only the main camera's own draws enter the RT scene: a caster group can be
    // the model's low shadow LOD (a smooth hull, no limbs) or a body the camera does not draw at all
    // (the player under the freefly camera) -- the flat wedge of 2026-11-29.
    rt_camera: u32,
}

/// BakeGroup::rt_camera of a group planned by a shadow caster only.
pub(crate) const BAKE_FROM_CASTER: u32 = u32::MAX;

// Per-dispatch uniform for the skin bake, mirrored by `BakeParams` in skin_bake.wgsl.
#[repr(C)]
#[derive(Clone, Copy, bytemuck::Pod, bytemuck::Zeroable)]
struct BakeParamsGpu {
    vert_count: u32,
    instance_count: u32,
    palette_base: u32,
    out_base_vertex: u32,
    // First source vertex of this mesh in the shared pool vbuf (the bake now reads its
    // rest pose from the pool, not a per-mesh buffer). Padded to a 16-byte multiple so
    // the dynamic-offset UBO stride stays aligned.
    in_base_vertex: u32,
    _pad: [u32; 3],
}

// Bytes per baked vertex = one WgrMeshVertex (pos+norm+uv+conform+tangent/binormal).
const BAKED_VERT_SIZE: u64 = std::mem::size_of::<WgrMeshVertex>() as u64;
// FAR-FOREST-SI: SectionMaterialGpu::flags bit of an impostor section (gpu_driven.wgsl SECTION_SI_IMPOSTOR).
// Renderer-internal: register_model clears it from the flags C++ hands over.
pub const SI_IMPOSTOR_SECTION_FLAG: u32 = 0x8000_0000;

// REN-TEMP-001H: the rigid dynamic-object velocity pass (velocity_obj.wgsl). Owned by
// Gfx3d because it re-draws pool geometry — the pool, the mesh table and the depth
// resolve are all private here, and draw_one's addressing (vbuf sliced to vbase,
// first_index = ibase + index_begin) must be mirrored exactly.
struct VelocityObjPass {
    pipeline: wgpu::RenderPipeline,
    layout: wgpu::BindGroupLayout,
    uniform: wgpu::Buffer,
    ssbo: wgpu::Buffer,
    ssbo_cap: u64,
    bind: Option<wgpu::BindGroup>,
    bound_depth_gen: u64,
    // REN-TEMP-001I skinned variant: previous pose from the ping-ponged bake buffer.
    // Its bind is rebuilt every frame — the prev buffer identity alternates by design.
    skin_pipeline: wgpu::RenderPipeline,
    skin_layout: wgpu::BindGroupLayout,
    skin_ssbo: wgpu::Buffer,
    skin_ssbo_cap: u64,
    // REN-TEMP-001T vegetation-sway variant: cutout cards are double-sided, so its
    // pipeline draws uncculled; its bind is rebuilt per frame (uniform + instances).
    veg_pipeline: wgpu::RenderPipeline,
    veg_layout: wgpu::BindGroupLayout,
    veg_uniform: wgpu::Buffer,
    veg_ssbo: wgpu::Buffer,
    veg_ssbo_cap: u64,
}

impl VelocityObjPass {
    // All pipeline/BGL construction for both variants lives here so the headless device
    // test can build them without a full Gfx3d — a lazily-built pipeline that first runs
    // in-game is exactly the validation gap the test suite exists to close.
    fn new(device: &wgpu::Device) -> Self {
        {
            let shader = device.create_shader_module(wgpu::ShaderModuleDescriptor {
                label: Some("wgr_velocity_obj_shader"),
                source: wgpu::ShaderSource::Wgsl(include_str!("velocity_obj.wgsl").into()),
            });
            let layout = device.create_bind_group_layout(&wgpu::BindGroupLayoutDescriptor {
                label: Some("wgr_velocity_obj_layout"),
                entries: &[
                    wgpu::BindGroupLayoutEntry {
                        binding: 0,
                        visibility: wgpu::ShaderStages::VERTEX_FRAGMENT,
                        ty: wgpu::BindingType::Buffer {
                            ty: wgpu::BufferBindingType::Uniform,
                            has_dynamic_offset: false,
                            min_binding_size: None,
                        },
                        count: None,
                    },
                    wgpu::BindGroupLayoutEntry {
                        binding: 1,
                        visibility: wgpu::ShaderStages::VERTEX,
                        ty: wgpu::BindingType::Buffer {
                            ty: wgpu::BufferBindingType::Storage { read_only: true },
                            has_dynamic_offset: false,
                            min_binding_size: None,
                        },
                        count: None,
                    },
                    wgpu::BindGroupLayoutEntry {
                        binding: 2,
                        visibility: wgpu::ShaderStages::FRAGMENT,
                        ty: wgpu::BindingType::Texture {
                            sample_type: wgpu::TextureSampleType::Depth,
                            view_dimension: wgpu::TextureViewDimension::D2,
                            multisampled: false,
                        },
                        count: None,
                    },
                ],
            });
            let pipeline_layout = device.create_pipeline_layout(&wgpu::PipelineLayoutDescriptor {
                label: Some("wgr_velocity_obj_pipeline_layout"),
                bind_group_layouts: &[Some(&layout)],
                immediate_size: 0,
            });
            // Position-only view of the pool vertex layout: same stride, one attribute.
            let vbuf_layout = Some(wgpu::VertexBufferLayout {
                array_stride: BAKED_VERT_SIZE,
                step_mode: wgpu::VertexStepMode::Vertex,
                attributes: &wgpu::vertex_attr_array![0 => Float32x3],
            });
            let pipeline = device.create_render_pipeline(&wgpu::RenderPipelineDescriptor {
                label: Some("wgr_velocity_obj_pipeline"),
                layout: Some(&pipeline_layout),
                vertex: wgpu::VertexState {
                    module: &shader,
                    entry_point: Some("vs_velocity"),
                    buffers: &[vbuf_layout],
                    compilation_options: Default::default(),
                },
                primitive: wgpu::PrimitiveState {
                    topology: wgpu::PrimitiveTopology::TriangleList,
                    front_face: wgpu::FrontFace::Cw,
                    cull_mode: Some(wgpu::Face::Back),
                    ..Default::default()
                },
                depth_stencil: None,
                multisample: wgpu::MultisampleState::default(),
                fragment: Some(wgpu::FragmentState {
                    module: &shader,
                    entry_point: Some("fs_velocity"),
                    targets: &[Some(wgpu::ColorTargetState {
                        format: wgpu::TextureFormat::Rg16Float,
                        blend: None,
                        write_mask: wgpu::ColorWrites::ALL,
                    })],
                    compilation_options: Default::default(),
                }),
                multiview_mask: None,
                cache: crate::pipeline_cache::get(&device),
            });
            let uniform_buf = device.create_buffer(&wgpu::BufferDescriptor {
                label: Some("wgr_velocity_obj_uniform"),
                size: std::mem::size_of::<crate::temporal::ObjVelUniform>() as u64,
                usage: wgpu::BufferUsages::UNIFORM | wgpu::BufferUsages::COPY_DST,
                mapped_at_creation: false,
            });
            let ssbo = device.create_buffer(&wgpu::BufferDescriptor {
                label: Some("wgr_velocity_obj_worlds"),
                size: 128 * 128,
                usage: wgpu::BufferUsages::STORAGE | wgpu::BufferUsages::COPY_DST,
                mapped_at_creation: false,
            });
            // Skinned variant: bindings 0 (mats), 3 (per-instance prev base), 4 (prev
            // baked floats), 2 (depth) — group indices match velocity_obj.wgsl.
            let skin_layout = device.create_bind_group_layout(&wgpu::BindGroupLayoutDescriptor {
                label: Some("wgr_velocity_skin_layout"),
                entries: &[
                    wgpu::BindGroupLayoutEntry {
                        binding: 0,
                        visibility: wgpu::ShaderStages::VERTEX_FRAGMENT,
                        ty: wgpu::BindingType::Buffer {
                            ty: wgpu::BufferBindingType::Uniform,
                            has_dynamic_offset: false,
                            min_binding_size: None,
                        },
                        count: None,
                    },
                    wgpu::BindGroupLayoutEntry {
                        binding: 2,
                        visibility: wgpu::ShaderStages::FRAGMENT,
                        ty: wgpu::BindingType::Texture {
                            sample_type: wgpu::TextureSampleType::Depth,
                            view_dimension: wgpu::TextureViewDimension::D2,
                            multisampled: false,
                        },
                        count: None,
                    },
                    wgpu::BindGroupLayoutEntry {
                        binding: 3,
                        visibility: wgpu::ShaderStages::VERTEX,
                        ty: wgpu::BindingType::Buffer {
                            ty: wgpu::BufferBindingType::Storage { read_only: true },
                            has_dynamic_offset: false,
                            min_binding_size: None,
                        },
                        count: None,
                    },
                    wgpu::BindGroupLayoutEntry {
                        binding: 4,
                        visibility: wgpu::ShaderStages::VERTEX,
                        ty: wgpu::BindingType::Buffer {
                            ty: wgpu::BufferBindingType::Storage { read_only: true },
                            has_dynamic_offset: false,
                            min_binding_size: None,
                        },
                        count: None,
                    },
                ],
            });
            let skin_pipeline_layout =
                device.create_pipeline_layout(&wgpu::PipelineLayoutDescriptor {
                    label: Some("wgr_velocity_skin_pipeline_layout"),
                    bind_group_layouts: &[Some(&skin_layout)],
                    immediate_size: 0,
                });
            let skin_vbuf_layout = Some(wgpu::VertexBufferLayout {
                array_stride: BAKED_VERT_SIZE,
                step_mode: wgpu::VertexStepMode::Vertex,
                attributes: &wgpu::vertex_attr_array![0 => Float32x3],
            });
            let skin_pipeline = device.create_render_pipeline(&wgpu::RenderPipelineDescriptor {
                label: Some("wgr_velocity_skin_pipeline"),
                layout: Some(&skin_pipeline_layout),
                vertex: wgpu::VertexState {
                    module: &shader,
                    entry_point: Some("vs_skinned_velocity"),
                    buffers: &[skin_vbuf_layout],
                    compilation_options: Default::default(),
                },
                primitive: wgpu::PrimitiveState {
                    topology: wgpu::PrimitiveTopology::TriangleList,
                    front_face: wgpu::FrontFace::Cw,
                    cull_mode: Some(wgpu::Face::Back),
                    ..Default::default()
                },
                depth_stencil: None,
                multisample: wgpu::MultisampleState::default(),
                fragment: Some(wgpu::FragmentState {
                    module: &shader,
                    entry_point: Some("fs_velocity"),
                    targets: &[Some(wgpu::ColorTargetState {
                        format: wgpu::TextureFormat::Rg16Float,
                        blend: None,
                        write_mask: wgpu::ColorWrites::ALL,
                    })],
                    compilation_options: Default::default(),
                }),
                multiview_mask: None,
                cache: crate::pipeline_cache::get(&device),
            });
            let skin_ssbo = device.create_buffer(&wgpu::BufferDescriptor {
                label: Some("wgr_velocity_skin_insts"),
                size: 16 * 256,
                usage: wgpu::BufferUsages::STORAGE | wgpu::BufferUsages::COPY_DST,
                mapped_at_creation: false,
            });
            // Vegetation-sway variant: bindings 0 (mats), 2 (depth), 5 (sway params),
            // 6 (instances) — indices match velocity_obj.wgsl.
            let veg_layout = device.create_bind_group_layout(&wgpu::BindGroupLayoutDescriptor {
                label: Some("wgr_velocity_veg_layout"),
                entries: &[
                    wgpu::BindGroupLayoutEntry {
                        binding: 0,
                        visibility: wgpu::ShaderStages::VERTEX_FRAGMENT,
                        ty: wgpu::BindingType::Buffer {
                            ty: wgpu::BufferBindingType::Uniform,
                            has_dynamic_offset: false,
                            min_binding_size: None,
                        },
                        count: None,
                    },
                    wgpu::BindGroupLayoutEntry {
                        binding: 2,
                        visibility: wgpu::ShaderStages::FRAGMENT,
                        ty: wgpu::BindingType::Texture {
                            sample_type: wgpu::TextureSampleType::Depth,
                            view_dimension: wgpu::TextureViewDimension::D2,
                            multisampled: false,
                        },
                        count: None,
                    },
                    wgpu::BindGroupLayoutEntry {
                        binding: 5,
                        visibility: wgpu::ShaderStages::VERTEX,
                        ty: wgpu::BindingType::Buffer {
                            ty: wgpu::BufferBindingType::Uniform,
                            has_dynamic_offset: false,
                            min_binding_size: None,
                        },
                        count: None,
                    },
                    wgpu::BindGroupLayoutEntry {
                        binding: 6,
                        visibility: wgpu::ShaderStages::VERTEX,
                        ty: wgpu::BindingType::Buffer {
                            ty: wgpu::BufferBindingType::Storage { read_only: true },
                            has_dynamic_offset: false,
                            min_binding_size: None,
                        },
                        count: None,
                    },
                ],
            });
            let veg_pipeline_layout =
                device.create_pipeline_layout(&wgpu::PipelineLayoutDescriptor {
                    label: Some("wgr_velocity_veg_pipeline_layout"),
                    bind_group_layouts: &[Some(&veg_layout)],
                    immediate_size: 0,
                });
            let veg_vbuf_layout = Some(wgpu::VertexBufferLayout {
                array_stride: BAKED_VERT_SIZE,
                step_mode: wgpu::VertexStepMode::Vertex,
                attributes: &wgpu::vertex_attr_array![0 => Float32x3],
            });
            let veg_pipeline = device.create_render_pipeline(&wgpu::RenderPipelineDescriptor {
                label: Some("wgr_velocity_veg_pipeline"),
                layout: Some(&veg_pipeline_layout),
                vertex: wgpu::VertexState {
                    module: &shader,
                    entry_point: Some("vs_veg_velocity"),
                    buffers: &[veg_vbuf_layout],
                    compilation_options: Default::default(),
                },
                primitive: wgpu::PrimitiveState {
                    topology: wgpu::PrimitiveTopology::TriangleList,
                    front_face: wgpu::FrontFace::Cw,
                    // Vegetation cards are double-sided; culling would drop half the
                    // canopy's velocity.
                    cull_mode: None,
                    ..Default::default()
                },
                depth_stencil: None,
                multisample: wgpu::MultisampleState::default(),
                fragment: Some(wgpu::FragmentState {
                    module: &shader,
                    entry_point: Some("fs_velocity"),
                    targets: &[Some(wgpu::ColorTargetState {
                        format: wgpu::TextureFormat::Rg16Float,
                        blend: None,
                        write_mask: wgpu::ColorWrites::ALL,
                    })],
                    compilation_options: Default::default(),
                }),
                multiview_mask: None,
                cache: crate::pipeline_cache::get(&device),
            });
            let veg_uniform = device.create_buffer(&wgpu::BufferDescriptor {
                label: Some("wgr_velocity_veg_uniform"),
                size: std::mem::size_of::<crate::temporal::VegVelUniform>() as u64,
                usage: wgpu::BufferUsages::UNIFORM | wgpu::BufferUsages::COPY_DST,
                mapped_at_creation: false,
            });
            let veg_ssbo = device.create_buffer(&wgpu::BufferDescriptor {
                label: Some("wgr_velocity_veg_insts"),
                size: 80 * 512,
                usage: wgpu::BufferUsages::STORAGE | wgpu::BufferUsages::COPY_DST,
                mapped_at_creation: false,
            });
            VelocityObjPass {
                pipeline,
                layout,
                uniform: uniform_buf,
                ssbo,
                ssbo_cap: 128 * 128,
                bind: None,
                bound_depth_gen: u64::MAX,
                skin_pipeline,
                skin_layout,
                skin_ssbo,
                skin_ssbo_cap: 16 * 256,
                veg_pipeline,
                veg_layout,
                veg_uniform,
                veg_ssbo,
                veg_ssbo_cap: 80 * 512,
            }
        }
    }
}


// Blocking copy of one D32 texture layer into `out` (row 0 = top).
fn read_depth_layer(
    device: &wgpu::Device,
    queue: &wgpu::Queue,
    tex: &wgpu::Texture,
    res: u32,
    layer: u32,
    out: &mut [f32],
) -> bool {
    let res = res as usize;
    let unpadded = (res * 4) as u32;
    let padded =
        unpadded.div_ceil(wgpu::COPY_BYTES_PER_ROW_ALIGNMENT) * wgpu::COPY_BYTES_PER_ROW_ALIGNMENT;
    let buf = device.create_buffer(&wgpu::BufferDescriptor {
        label: Some("wgr_depth_readback"),
        size: padded as u64 * res as u64,
        usage: wgpu::BufferUsages::COPY_DST | wgpu::BufferUsages::MAP_READ,
        mapped_at_creation: false,
    });
    let mut encoder = device.create_command_encoder(&wgpu::CommandEncoderDescriptor {
        label: Some("wgr_depth_readback"),
    });
    encoder.copy_texture_to_buffer(
        wgpu::TexelCopyTextureInfo {
            texture: tex,
            mip_level: 0,
            origin: wgpu::Origin3d {
                x: 0,
                y: 0,
                z: layer,
            },
            aspect: wgpu::TextureAspect::DepthOnly,
        },
        wgpu::TexelCopyBufferInfo {
            buffer: &buf,
            layout: wgpu::TexelCopyBufferLayout {
                offset: 0,
                bytes_per_row: Some(padded),
                rows_per_image: Some(res as u32),
            },
        },
        wgpu::Extent3d {
            width: res as u32,
            height: res as u32,
            depth_or_array_layers: 1,
        },
    );
    queue.submit(std::iter::once(encoder.finish()));

    let slice = buf.slice(..);
    let (tx, rx) = std::sync::mpsc::channel();
    slice.map_async(wgpu::MapMode::Read, move |r| {
        let _ = tx.send(r);
    });
    if device.poll(wgpu::PollType::wait_indefinitely()).is_err() || !matches!(rx.recv(), Ok(Ok(())))
    {
        return false;
    }
    let data = slice.get_mapped_range().expect("wgpu: mapped range of a mapped buffer");
    for y in 0..res {
        let row = &data[y * padded as usize..y * padded as usize + unpadded as usize];
        out[y * res..(y + 1) * res].copy_from_slice(bytemuck::cast_slice(row));
    }
    drop(data);
    buf.unmap();
    true
}

// Synchronous read of the first `words` u32s of a GPU buffer. Diagnostic use only (it stalls on
// a device poll); the buffer must carry COPY_SRC.
fn read_u32_buffer(
    device: &wgpu::Device,
    queue: &wgpu::Queue,
    src: &wgpu::Buffer,
    words: u64,
) -> Vec<u32> {
    let bytes = words * 4;
    let staging = device.create_buffer(&wgpu::BufferDescriptor {
        label: Some("wgr_u32_readback"),
        size: bytes,
        usage: wgpu::BufferUsages::COPY_DST | wgpu::BufferUsages::MAP_READ,
        mapped_at_creation: false,
    });
    let mut encoder = device.create_command_encoder(&wgpu::CommandEncoderDescriptor {
        label: Some("wgr_u32_readback"),
    });
    encoder.copy_buffer_to_buffer(src, 0, &staging, 0, bytes);
    queue.submit(std::iter::once(encoder.finish()));
    let slice = staging.slice(..);
    let (tx, rx) = std::sync::mpsc::channel();
    slice.map_async(wgpu::MapMode::Read, move |r| {
        let _ = tx.send(r);
    });
    if device.poll(wgpu::PollType::wait_indefinitely()).is_err() || !matches!(rx.recv(), Ok(Ok(())))
    {
        return Vec::new();
    }
    let data = slice.get_mapped_range().expect("wgpu: mapped range of a mapped buffer");
    let out = bytemuck::cast_slice::<u8, u32>(&data).to_vec();
    drop(data);
    staging.unmap();
    out
}

slotmap::new_key_type! {
    struct MeshKey;
}

struct Mesh {
    // Where this mesh's geometry lives in the shared GeometryPool (docs/
    // gpu-culling-and-depth-plan.md §2.1). `vbase`/`ibase` are the mesh's first vertex
    // / first index in the pool; indices are stored 0-based mesh-local (Uint32).
    alloc: MeshAlloc,
    index_count: u32,
    vert_count: u32,
    // Per-vertex skin data (4 bone indices + 4 weights, 8 bytes/vertex); present
    // only for skinned meshes. Standalone (0-based), bound at vertex slot 1 with
    // base_vertex = 0 alongside the pool vbuf sliced to `vbase`.
    skin: Option<wgpu::Buffer>,
    // PERF-GPU-PARTS: every vertex rides exactly one bone at full weight -- a vehicle whose
    // animated parts are skinned (Animation.cpp), not a character. Its rest pose is a valid
    // picture, so while a skinned pipeline variant is still compiling it draws rigid instead
    // of not at all.
    skin_rigid: bool,
    // Model-space AABB, computed once here while the vertices are still on the CPU. The
    // sky-visibility bake (docs/interior-sky-visibility-plan.md §3c) needs a model's extent to
    // place its volume, and this is the only moment the positions are cheaply available —
    // afterwards they live in the GPU pool and recovering them means a readback.
    aabb_min: [f32; 3],
    aabb_max: [f32; 3],
    // FAR-FOREST-SI: the farthest vertex from the AABB's vertical axis, horizontally (the impostor
    // frame's crop across, si_impostor.rs SiInfo::layout).
    reach_xz: f32,
    // FAR-FOREST-SI disk cache: a hash of the mesh vertices and indices (0 when the baker is off).
    si_key: u64,
}

// FAR-FOREST-SI: Mesh::reach_xz of `verts` about the centre of their AABB.
fn mesh_reach_xz(verts: &[WgrMeshVertex], aabb_min: [f32; 3], aabb_max: [f32; 3]) -> f32 {
    let cx = (aabb_min[0] + aabb_max[0]) * 0.5;
    let cz = (aabb_min[2] + aabb_max[2]) * 0.5;
    verts.iter().map(|v| ((v.pos.x - cx).powi(2) + (v.pos.z - cz).powi(2)).sqrt()).fold(0.0f32, f32::max)
}

// One GPU-driven section's registration source: the mesh handle it lives in, its mesh-local
// index range, and its pipeline variant. Kept so base_vertex / first_index can be re-resolved
// from the current generational mesh map after structural changes. Live offsets never move.
#[derive(Clone, Copy)]
struct GpuSectionSrc {
    mesh: u64,
    index_begin: u32,
    index_count: u32,
    variant: u32,
}

/// PERF-SECTION-INCREMENTAL lever: WGR_SECTION_REFRESH_INCREMENTAL=0 = every structural change
/// re-resolves every section (the old behaviour).
fn section_incremental_enabled() -> bool {
    static ON: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    *ON.get_or_init(|| std::env::var("WGR_SECTION_REFRESH_INCREMENTAL").as_deref() != Ok("0"))
}

fn resolve_registered_section(meshes: &SlotMap<MeshKey, Mesh>, src: &GpuSectionSrc) -> cull::SectionGpu {
    let key: MeshKey = KeyData::from_ffi(src.mesh).into();
    match meshes.get(key) {
        // Bound WHOLE under indirect: base_vertex = the mesh's pool vbase, first_index =
        // its ibase + the section's mesh-local start (indices are 0-based mesh-local).
        // LOD-STREAM: an evicted mesh (counts zeroed) draws nothing, like a missing one.
        Some(mesh) if mesh.vert_count != 0 => cull::SectionGpu {
            first_index: mesh.alloc.ibase + src.index_begin,
            index_count: src.index_count,
            base_vertex: mesh.alloc.vbase,
            variant: src.variant,
        },
        _ => cull::SectionGpu {
            first_index: 0,
            index_count: 0,
            base_vertex: 0,
            variant: src.variant,
        },
    }
}

// Check the same final section resolution used for drawing, with the full
// generational mesh handle. A stale handle or changed source cannot inherit a
// former model incarnation's rigid proof.
fn palette_independent_section(
    meshes: &SlotMap<MeshKey, Mesh>, source: &GpuSectionSrc, resolved: &cull::SectionGpu,
) -> bool {
    let key: MeshKey = KeyData::from_ffi(source.mesh).into();
    let Some(mesh) = meshes.get(key) else { return false; };
    source.index_count != 0 &&
        source.index_begin.checked_add(source.index_count).is_some_and(|end| end <= mesh.index_count) &&
        mesh.alloc.ibase.checked_add(source.index_begin)
            .and_then(|first| first.checked_add(source.index_count)).is_some() &&
        mesh.skin.is_none() && resolve_registered_section(meshes, source) == *resolved
}

fn palette_request_current(
    witness: Option<&palette_content_witness::PaletteContentWitness>,
    stamp: Option<(u64, u64)>, token: u64,
) -> bool {
    witness.is_none_or(|witness| stamp.is_some_and(|(request, serial)|
        request == token && witness.image_serial() == Some(serial)))
}

#[cfg(test)]
mod palette_section_tests {
    use super::*;

    #[test]
    fn current_generational_rigid_mesh_and_exact_source_are_required() {
        let mut meshes: SlotMap<MeshKey, Mesh> = SlotMap::with_key();
        let make_mesh = || Mesh {
            alloc: MeshAlloc { vbase: 2, ibase: 4 }, index_count: 9, vert_count: 3,
            skin: None, skin_rigid: false, aabb_min: [0.0; 3], aabb_max: [0.0; 3], reach_xz: 0.0, si_key: 0,
        };
        let first = meshes.insert(make_mesh());
        let source = GpuSectionSrc { mesh: first.data().as_ffi(), index_begin: 2,
            index_count: 3, variant: 0 };
        let resolved = resolve_registered_section(&meshes, &source);
        assert!(palette_independent_section(&meshes, &source, &resolved));
        assert!(!palette_independent_section(&meshes, &GpuSectionSrc { index_begin: 8, ..source }, &resolved));
        assert!(!palette_independent_section(&meshes, &source,
            &cull::SectionGpu { first_index: 7, ..resolved }));
        meshes.remove(first);
        let next = meshes.insert(make_mesh());
        assert_ne!(first.data().as_ffi(), next.data().as_ffi());
        assert!(!palette_independent_section(&meshes, &source, &resolved),
            "a new incarnation cannot satisfy the old full-generational handle");
    }

    #[test]
    fn cached_count_publication_refuses_palette_change_during_request() {
        let mut witness = palette_content_witness::PaletteContentWitness::default();
        assert!(palette_request_current(None, None, 9), "disabled flag keeps old behavior");
        assert!(!palette_request_current(Some(&witness), None, 9));
        let mut matrices = [[0.0; 16]; 128];
        assert!(witness.observe(&matrices, 8192, false));
        let stamp = (9, witness.image_serial().unwrap());
        assert!(palette_request_current(Some(&witness), Some(stamp), 9));
        assert!(!palette_request_current(Some(&witness), Some(stamp), 10));
        matrices[0][0] = 1.0;
        assert!(witness.observe(&matrices, 8192, false));
        assert!(!palette_request_current(Some(&witness), Some(stamp), 9));
        assert!(witness.observe(&matrices, 0, false));
        assert!(!palette_request_current(Some(&witness), Some(stamp), 9));
    }
}

struct ShadowTarget {
    tex: wgpu::Texture,
    layer_views: Vec<wgpu::TextureView>,
    sample_view: wgpu::TextureView,
    res: u32,
    layers: u32,
}

/// SHADOW-CACHE: what one static cascade layer was drawn from (see `shadow_static`).
#[derive(Clone, Copy, PartialEq)]
struct ShadowStaticKey {
    layer_gen: u64,     // shadow_static_gen of the layer
    epoch: u64,         // the retained set's instance epoch
    canopy_static: bool, // whether the layer holds the canopies too (no dynamic GPU draw)
    leaf: u32,          // SEASON-LEAVES loss (bits) it was drawn with, when it holds canopies
    vp: [f32; 16],      // camera-relative light VP it was drawn with ...
    cam: [f32; 3],      // ... relative to this camera
}

/// SHADOW-CACHE: the knob that decides per cascade whether its canopies are dynamic. Default 4
/// = never static: every swaying crown and bush is drawn every frame in every cascade, so wind
/// sway and falling leaves move exactly as without the cache. `=3` treats cascade 3's canopies as
/// static (their sway freezes there between static re-draws), `=0` freezes them everywhere.
fn shadow_cache_canopy_static_from() -> u32 {
    static V: std::sync::OnceLock<u32> = std::sync::OnceLock::new();
    *V.get_or_init(|| {
        std::env::var("WGR_SHADOW_CACHE_CANOPY_STATIC_FROM")
            .ok()
            .and_then(|v| v.trim().parse::<u32>().ok())
            .unwrap_or(4)
    })
}

/// SHADOW-CACHE: whether a static layer drawn with `key` is what `vp` (relative to `cam`) samples:
/// the key's matrix carried to the new camera (vp_old * T(cam - cam_old), as
/// ShadowMath::CarryCascadeVP) must equal it -- the linear part bit for bit (a carry never touches
/// it), the translation to 1e-4 NDC (0.1 px at 2048; a refit is at least a whole pixel away).
fn shadow_static_matches(key: &ShadowStaticKey, vp: &[f32; 16], cam: [f32; 3]) -> bool {
    if key.vp[..12] != vp[..12] {
        return false;
    }
    let old = glam::Mat4::from_cols_array(&key.vp);
    let d = glam::Vec3::new(cam[0] - key.cam[0], cam[1] - key.cam[1], cam[2] - key.cam[2]);
    let carried = (old * glam::Mat4::from_translation(d)).to_cols_array();
    (12..16).all(|i| (carried[i] - vp[i]).abs() <= 1e-4)
}

struct ShadowPipelines {
    solid: wgpu::RenderPipeline,
    alpha: wgpu::RenderPipeline,
    skin_solid: wgpu::RenderPipeline,
    skin_alpha: wgpu::RenderPipeline,
}

impl ShadowPipelines {
    fn get(&self, skinned: bool, alpha: bool) -> &wgpu::RenderPipeline {
        match (skinned, alpha) {
            (false, false) => &self.solid,
            (false, true) => &self.alpha,
            (true, false) => &self.skin_solid,
            (true, true) => &self.skin_alpha,
        }
    }
}

// One per-caster entry in the shadow-caster storage buffer, indexed by
// @builtin(instance_index) (the draw's base_instance). The cutout threshold is baked as
// a pipeline override (always 0.5), so no alpha_ref rides here and the fragment stage
// never touches this buffer.
#[repr(C)]
#[derive(Clone, Copy, bytemuck::Pod, bytemuck::Zeroable)]
struct ShadowCasterGpu {
    world: WgrMat4,
    conform0: [f32; 4], // x = bcSurfaceY (mode 2)
    conform2: [f32; 4], // z = conform mode (0 = none, 2 = per-vertex ClipLand heightmap)
}

// One instanced draw in a cascade's shadow plan (see prepare_shadows). `repr` is a
// caster index supplying the mesh/section/texture/sampler/skin shared by the bucket;
// `base..base+count` is the base_instance range into the reordered caster SSBO.
struct ShadowBucket {
    repr: u32,
    base: u32,
    count: u32,
    // UMBAU-U1d: 0 = an ordinary bucket; n >= 2 = the first of n baked casters drawn by one
    // multi_draw_indexed_indirect from `arg_offset` in shadow_batch_args; SHADOW_RUN_MEMBER =
    // drawn by such a run, skipped by the loop.
    multi: u32,
    arg_offset: u32,
}

const SHADOW_RUN_MEMBER: u32 = u32::MAX;

// UMBAU-U1d: compute-baked casters (figures, part-skinned vehicles) were each their own count-1
// bucket and draw_indexed in every view they fall in. They all draw through the rigid depth
// pipeline from the whole-bound baked buffer (base_vertex = bake base, identity world), so the
// baked casters of one view that share pipeline, texture and sampler become one multi-draw.
// Depth-only, so the order inside a view does not change the map; they are grouped by that key.
// Needs state tracking (whole-buffer binding) and first_instance in indirect args.
// WGR_SHADOW_BATCH_BAKED=1 on, unset/0 = old.
fn shadow_batch_baked() -> bool {
    static ON: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    *ON.get_or_init(|| std::env::var("WGR_SHADOW_BATCH_BAKED").is_ok_and(|v| v.trim() == "1"))
}

// UMBAU-U1d: group (key, payload) pairs by key in first-seen key order; members keep their order.
fn group_by_first_seen<K: std::hash::Hash + Eq + Copy, T: Clone>(items: &[(K, T)]) -> Vec<(K, Vec<T>)> {
    let mut groups: Vec<(K, Vec<T>)> = Vec::new();
    let mut index: FxHashMap<K, usize> = FxHashMap::default();
    for (k, t) in items {
        let gi = *index.entry(*k).or_insert_with(|| {
            groups.push((*k, Vec::new()));
            groups.len() - 1
        });
        groups[gi].1.push(t.clone());
    }
    groups
}

// UMBAU-U1f: the same for the RIGID caster buckets of a view. Each bucket (one mesh section,
// possibly instanced) was its own draw_indexed; buckets that share pipeline (alpha), texture and
// sampler -- the repr's, exactly what the loop binds for it -- become one multi-draw, each arg
// carrying the bucket's own instance range. On the MGS2 Big Shell that is ~13,700 shadow draws a
// frame over 4 views (3,655 mostly unique casters). Depth only: the order does not change the map.
// WGR_SHADOW_MULTI=1 on, unset/0 = old.
fn shadow_multi_rigid() -> bool {
    static ON: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    *ON.get_or_init(|| std::env::var("WGR_SHADOW_MULTI").is_ok_and(|v| v.trim() == "1"))
}

#[test]
fn umbau_u1d_groups_keep_first_seen_order() {
    let g = group_by_first_seen(&[(1, 'a'), (2, 'b'), (1, 'c'), (3, 'd'), (2, 'e')]);
    assert_eq!(g, vec![(1, vec!['a', 'c']), (2, vec!['b', 'e']), (3, vec!['d'])]);
    assert!(group_by_first_seen::<u8, u8>(&[]).is_empty());
}

// Coalesce key for instanceable (non-skinned) shadow casters. Solid casters sample no
// texture, so their texture/sampler are normalized to 0 in the key to let same-mesh
// solids merge regardless of their (unused) material.
#[derive(PartialEq, Eq, Hash)]
struct ShadowBucketKey {
    mesh: u64,
    index_begin: u32,
    index_count: u32,
    alpha: bool,
    texture_id: u64,
    sampler: u32,
}

// group(0) of the shadow depth pass: the light view-projection for one cascade plus
// the camera world position (casters are camera-relative, so surface_y needs cam_pos
// to reconstruct absolute world xz). One per cascade (dynamic offset).
#[repr(C)]
#[derive(Clone, Copy, bytemuck::Pod, bytemuck::Zeroable)]
struct ShadowPassUbo {
    light_vp: WgrMat4,
    // xyz: the camera the casters are relative to; w: SEASON-LEAVES leaf loss (Gfx3d::leaf_loss),
    // read by vs_gpu_shadow. Zero (no loss) wherever a pass casts no generated tree.
    cam_pos: [f32; 4],
    // VEG-SWAY-SHADOW: frame.foliaged / frame.foliagee for the retained casters, so a tree's
    // shadow sways with the tree (gpu_driven_shadow.wgsl). Zero for passes that cast no foliage.
    sway_d: [f32; 4],
    sway_e: [f32; 4],
}

// Group 0 of the lit 3D pipelines: the per-camera UBO (dynamic offset) plus the
// cascade shadow map + comparison sampler. The bind group is recreated when the
// UBO regrows or the shadow target changes (tracked by `shadow_gen`).
struct CameraGroup {
    layout: wgpu::BindGroupLayout,
    sampler: wgpu::Sampler,
    stride: u64,
    bind_size: u64,
    buf: Option<wgpu::Buffer>,
    cap: u64,
    bind: Option<wgpu::BindGroup>,
    weather_bind: Option<wgpu::BindGroup>, // binding18 dummy while writing physical map
    bound_weather_gen: u64,
    bound_weather_far_gen: u64,
    bound_fog_native_gen: u64,
    bound_shadow_gen: u64,
    // Frame-global light storage buffer (binding 3). Fixed capacity, created
    // once, so it stays valid across camera-UBO regrowth / shadow-target swaps.
    lights_buf: wgpu::Buffer,
    surface_rays_buf: wgpu::Buffer,
    monitor_view: wgpu::TextureView,
    monitor_gen: u64,
    // Terrain sun-shadow (bindings 4-6): a clamping filter sampler and the
    // world->UV mapping uniform (both created once); the mask texture is owned by
    // Terrain and lent by view, so the bind rebuilds when its generation changes.
    mask_sampler: wgpu::Sampler,
    mapping_buf: wgpu::Buffer,
    bound_mask_gen: u64,
    // Generation of the GTAO target bound at @binding(11); see Gfx3d::depth_gen.
    bound_ao_gen: u64,
    // Generation of the interior sky-visibility map bound at @binding(12); see
    // Gfx3d::interior_sky_gen.
    bound_interior_sky_gen: u64,
    bound_gi_gen: u64, // REN-GI-001
}

impl CameraGroup {
    fn new(device: &wgpu::Device) -> Self {
        // The GPU `Frame` UBO is the WgrCamera bytes plus a Rust-appended `inv_view_proj`
        // (mat4, 64 B), the foliage knob block (3×vec4, 48 B = sizeof(WgrFoliage)), the clip
        // plane (vec4) and the GTAO knobs (vec4), written after each camera in the upload loop —
        // so the bind size is NOT the raw C-ABI size. Keep the three in sync (see prepare's
        // camera upload + frame.wgsl).
        let bind_size = std::mem::size_of::<WgrCamera>() as u64
            + 96 // independent far physical VP/readiness/GPU counters
            + 64
            + std::mem::size_of::<crate::ffi::WgrFoliage>() as u64
            + 16
            + 16
            // Interior sky visibility: one ortho VP (mat4) and one direction vec4 per sampled
            // sky direction, plus two knob vec4s.
            + 64 * sky_vis::DIRECTION_COUNT as u64
            + 16 * sky_vis::DIRECTION_COUNT as u64
            + 16
            + 16
            // Stage 2 baked-volume knobs.
            + 16
            // TUNNEL-OPTIK A3-A5: the `cave` lane (frame.wgsl), between skyvisc and gi.
            + 16
            // REN-GI-001: the `gi` and `giorigin` lanes (frame.wgsl), before matdbg.
            + 16
            + 16
            // Material Debug lane for the retained path (frame.wgsl `matdbg`).
            + 16
            // DZ-005 water surface animation (frame.wgsl `wateranim`): time, ripple
            // strength, flow strength, flow-map bindless slot.
            + 16
            // Normal-map relief under ambient light (frame.wgsl `relief`): cavity exponent,
            // sky-specular gain. The LAST lane — the two write_buffer calls at the end of the
            // camera upload address matdbg and wateranim from `bind_size` backwards, so adding
            // here moves them and both offsets are updated with it.
            + 16
            // Far-fog closure (frame.wgsl `fogfar`): the fraction of the draw distance at which
            // distance fog reaches full. The three writes above it are addressed from
            // bind_size backwards and all three moved with it.
            + 16
            // REN-TEMP-001D render-scale texture LOD (frame.wgsl `renscale`): mip bias +
            // gradient scale. NOW the last lane; the four writes above it moved again.
            + 16
            // Renderer-private raised-surface snow state; public WgrCamera ABI unchanged.
            + 16
            // Shared ground puddle weather, independent of water feature activation.
            + 16
            // Private physical-weather VP, readiness and GPU capacity proof.
            + 96;
        let layout = device.create_bind_group_layout(&wgpu::BindGroupLayoutDescriptor {
            label: Some("wgr_3d_camera_layout"),
            entries: &{ let mut entries = vec![
                wgpu::BindGroupLayoutEntry {
                    binding: 0,
                    // The grass placement compute pass reuses Frame.camera at this
                    // dynamic offset; the remaining camera-group resources retain
                    // their graphics-only visibility.
                    visibility: wgpu::ShaderStages::VERTEX_FRAGMENT | wgpu::ShaderStages::COMPUTE,
                    ty: wgpu::BindingType::Buffer {
                        ty: wgpu::BufferBindingType::Uniform,
                        has_dynamic_offset: true,
                        min_binding_size: wgpu::BufferSize::new(bind_size),
                    },
                    count: None,
                },
                wgpu::BindGroupLayoutEntry {
                    binding: 1,
                    visibility: wgpu::ShaderStages::FRAGMENT | wgpu::ShaderStages::COMPUTE,
                    ty: wgpu::BindingType::Texture {
                        sample_type: wgpu::TextureSampleType::Depth,
                        view_dimension: wgpu::TextureViewDimension::D2Array,
                        multisampled: false,
                    },
                    count: None,
                },
                wgpu::BindGroupLayoutEntry {
                    binding: 2,
                    visibility: wgpu::ShaderStages::FRAGMENT | wgpu::ShaderStages::COMPUTE,
                    ty: wgpu::BindingType::Sampler(wgpu::SamplerBindingType::Comparison),
                    count: None,
                },
                // Frame-global point/spot lights, read-only storage. Shared by the
                // lit-mesh + terrain pipelines (terrain reuses this exact layout).
                wgpu::BindGroupLayoutEntry {
                    binding: 3,
                    visibility: wgpu::ShaderStages::FRAGMENT | wgpu::ShaderStages::COMPUTE,
                    ty: wgpu::BindingType::Buffer {
                        ty: wgpu::BufferBindingType::Storage { read_only: true },
                        has_dynamic_offset: false,
                        min_binding_size: wgpu::BufferSize::new(std::mem::size_of::<
                            crate::ffi::WgrLight,
                        >() as u64),
                    },
                    count: None,
                },
                // Long-range terrain sun-shadow mask (Rgba16Float, filterable) +
                // its clamping sampler + the world->UV mapping uniform. Written by
                // the terrain compute sweep; sampled here so lit meshes (not just
                // terrain) receive a mountain's cast shadow.
                wgpu::BindGroupLayoutEntry {
                    binding: 4,
                    visibility: wgpu::ShaderStages::FRAGMENT | wgpu::ShaderStages::COMPUTE,
                    ty: wgpu::BindingType::Texture {
                        sample_type: wgpu::TextureSampleType::Float { filterable: true },
                        view_dimension: wgpu::TextureViewDimension::D2,
                        multisampled: false,
                    },
                    count: None,
                },
                wgpu::BindGroupLayoutEntry {
                    binding: 5,
                    visibility: wgpu::ShaderStages::FRAGMENT | wgpu::ShaderStages::COMPUTE,
                    ty: wgpu::BindingType::Sampler(wgpu::SamplerBindingType::Filtering),
                    count: None,
                },
                wgpu::BindGroupLayoutEntry {
                    binding: 6,
                    visibility: wgpu::ShaderStages::FRAGMENT | wgpu::ShaderStages::COMPUTE,
                    ty: wgpu::BindingType::Buffer {
                        ty: wgpu::BufferBindingType::Uniform,
                        has_dynamic_offset: false,
                        min_binding_size: wgpu::BufferSize::new(std::mem::size_of::<
                            crate::terrain::TerrainShadowMap,
                        >() as u64),
                    },
                    count: None,
                },
                // Aerial-perspective froxel volume (3D) + its sampler (the mask sampler
                // is reused for it). Sampled per-fragment by the lit-mesh + terrain
                // fragment shaders (frame::froxel_fog). Owned by Sky, lent by view.
                wgpu::BindGroupLayoutEntry {
                    binding: 7,
                    visibility: wgpu::ShaderStages::FRAGMENT | wgpu::ShaderStages::COMPUTE,
                    ty: wgpu::BindingType::Texture {
                        sample_type: wgpu::TextureSampleType::Float { filterable: true },
                        view_dimension: wgpu::TextureViewDimension::D3,
                        multisampled: false,
                    },
                    count: None,
                },
                wgpu::BindGroupLayoutEntry {
                    binding: 8,
                    visibility: wgpu::ShaderStages::FRAGMENT | wgpu::ShaderStages::COMPUTE,
                    ty: wgpu::BindingType::Sampler(wgpu::SamplerBindingType::Filtering),
                    count: None,
                },
                // SH-9 sky-irradiance coefficients (Sky-owned, lent by buffer), for directional sky
                // ambient on the lit-mesh + terrain fragment shaders (frame::sky_irradiance); VERTEX for the
                // Tidewater spray, which lights each particle in its vertex stage (tw_spray.wgsl).
                wgpu::BindGroupLayoutEntry {
                    binding: 9,
                    visibility: wgpu::ShaderStages::VERTEX | wgpu::ShaderStages::FRAGMENT | wgpu::ShaderStages::COMPUTE,
                    ty: wgpu::BindingType::Buffer {
                        ty: wgpu::BufferBindingType::Uniform,
                        has_dynamic_offset: false,
                        min_binding_size: wgpu::BufferSize::new(9 * 16),
                    },
                    count: None,
                },
                // Coarse sky-visibility (sky-view factor) mask (Terrain-owned, R8Unorm, lent by view),
                // sampled with the terrain-shadow sampler (binding 5) + mapping (binding 6) to modulate
                // ambient by terrain sky occlusion (frame::terrain_sky_visibility).
                wgpu::BindGroupLayoutEntry {
                    binding: 10,
                    visibility: wgpu::ShaderStages::FRAGMENT | wgpu::ShaderStages::COMPUTE,
                    ty: wgpu::BindingType::Texture {
                        sample_type: wgpu::TextureSampleType::Float { filterable: true },
                        view_dimension: wgpu::TextureViewDimension::D2,
                        multisampled: false,
                    },
                    count: None,
                },
                // Screen-space AO, blurred (Gfx3d-owned, R8Unorm, lent by view). Non-filterable:
                // it is read with textureLoad at the fragment's own pixel, never interpolated —
                // it is already a per-pixel screen-space quantity, so there is nothing to filter.
                wgpu::BindGroupLayoutEntry {
                    binding: 11,
                    visibility: wgpu::ShaderStages::FRAGMENT | wgpu::ShaderStages::COMPUTE,
                    ty: wgpu::BindingType::Texture {
                        sample_type: wgpu::TextureSampleType::Float { filterable: false },
                        view_dimension: wgpu::TextureViewDimension::D2,
                        multisampled: false,
                    },
                    count: None,
                },
                // Interior sky-visibility depth map (Gfx3d-owned, Depth32Float, lent by view):
                // the top-down ortho map of the retained object set. Sampled with the COMPARISON
                // sampler at binding 2 — its LessEqual compare IS the "is my depth at or above the
                // stored occluder" test, and the hardware 2x2 PCF gives the softening kernel its
                // sub-texel gradient for free.
                wgpu::BindGroupLayoutEntry {
                    binding: 12,
                    visibility: wgpu::ShaderStages::FRAGMENT | wgpu::ShaderStages::COMPUTE,
                    ty: wgpu::BindingType::Texture {
                        sample_type: wgpu::TextureSampleType::Depth,
                        view_dimension: wgpu::TextureViewDimension::D2Array,
                        multisampled: false,
                    },
                    count: None,
                },
                // CLD-020 cloud sun-transmittance map. Filterable float: the map is coarse
                // (~8 m per texel) and its whole job is to be sampled smoothly.
                wgpu::BindGroupLayoutEntry {
                    binding: 13,
                    visibility: wgpu::ShaderStages::FRAGMENT | wgpu::ShaderStages::COMPUTE,
                    ty: wgpu::BindingType::Texture {
                        sample_type: wgpu::TextureSampleType::Float { filterable: true },
                        view_dimension: wgpu::TextureViewDimension::D2,
                        multisampled: false,
                    },
                    count: None,
                },
                // REN-GI-001: the probe volume (six y-slabs of ambient-cube faces).
                wgpu::BindGroupLayoutEntry {
                    binding: 14,
                    visibility: wgpu::ShaderStages::FRAGMENT | wgpu::ShaderStages::COMPUTE,
                    ty: wgpu::BindingType::Texture {
                        sample_type: wgpu::TextureSampleType::Float { filterable: true },
                        view_dimension: wgpu::TextureViewDimension::D3,
                        multisampled: false,
                    },
                    count: None,
                },
                // REN-GI-003: its distance moments, for the visibility test.
                wgpu::BindGroupLayoutEntry {
                    binding: 15,
                    visibility: wgpu::ShaderStages::FRAGMENT | wgpu::ShaderStages::COMPUTE,
                    ty: wgpu::BindingType::Texture {
                        sample_type: wgpu::TextureSampleType::Float { filterable: true },
                        view_dimension: wgpu::TextureViewDimension::D3,
                        multisampled: false,
                    },
                    count: None,
                },
                wgpu::BindGroupLayoutEntry {
                    binding: 16,
                    visibility: wgpu::ShaderStages::FRAGMENT,
                    ty: wgpu::BindingType::Buffer {
                        ty: wgpu::BufferBindingType::Uniform,
                        has_dynamic_offset: false,
                        min_binding_size: wgpu::BufferSize::new(64),
                    },
                    count: None,
                },
                wgpu::BindGroupLayoutEntry {
                    binding: 17,
                    visibility: wgpu::ShaderStages::FRAGMENT,
                    ty: wgpu::BindingType::Texture {
                        sample_type: wgpu::TextureSampleType::Float { filterable: true },
                        view_dimension: wgpu::TextureViewDimension::D2,
                        multisampled: false,
                    },
                    count: None,
                },
                wgpu::BindGroupLayoutEntry {
                    binding: 18,
                    visibility: wgpu::ShaderStages::FRAGMENT | wgpu::ShaderStages::COMPUTE,
                    ty: wgpu::BindingType::Texture {sample_type: wgpu::TextureSampleType::Depth,
                        view_dimension: wgpu::TextureViewDimension::D2, multisampled: false},
                    count: None,
                },
                wgpu::BindGroupLayoutEntry {
                    binding: 20,
                    visibility: wgpu::ShaderStages::FRAGMENT | wgpu::ShaderStages::COMPUTE,
                    ty: wgpu::BindingType::Texture {sample_type: wgpu::TextureSampleType::Depth,
                        view_dimension: wgpu::TextureViewDimension::D2, multisampled: false},
                    count: None,
                },
                // Borrow Sky's existing disc-free radiance map. Puddles need
                // directional reflection, not the diffuse SH convolution.
                wgpu::BindGroupLayoutEntry {
                    binding: 19,
                    visibility: wgpu::ShaderStages::FRAGMENT,
                    ty: wgpu::BindingType::Texture {
                        sample_type: wgpu::TextureSampleType::Float { filterable: true },
                        view_dimension: wgpu::TextureViewDimension::D2,
                        multisampled: false,
                    },
                    count: None,
                },
                wgpu::BindGroupLayoutEntry {binding:21,visibility:wgpu::ShaderStages::FRAGMENT | wgpu::ShaderStages::COMPUTE,
                    ty:wgpu::BindingType::Texture {sample_type:wgpu::TextureSampleType::Float {filterable:true},view_dimension:wgpu::TextureViewDimension::D3,multisampled:false},count:None},
                wgpu::BindGroupLayoutEntry {binding:22,visibility:wgpu::ShaderStages::FRAGMENT | wgpu::ShaderStages::COMPUTE,
                    ty:wgpu::BindingType::Buffer {ty:wgpu::BufferBindingType::Uniform,has_dynamic_offset:false,min_binding_size:None},count:None},
                wgpu::BindGroupLayoutEntry {binding:23,visibility:wgpu::ShaderStages::FRAGMENT | wgpu::ShaderStages::COMPUTE,
                    ty:wgpu::BindingType::Texture {sample_type:wgpu::TextureSampleType::Float {filterable:true},view_dimension:wgpu::TextureViewDimension::D3,multisampled:false},count:None},
                wgpu::BindGroupLayoutEntry {binding:24,visibility:wgpu::ShaderStages::FRAGMENT | wgpu::ShaderStages::COMPUTE,
                    ty:wgpu::BindingType::Texture {sample_type:wgpu::TextureSampleType::Float {filterable:false},view_dimension:wgpu::TextureViewDimension::D2,multisampled:false},count:None},
            ];
            // REN-GI-012: the screen-space GI result (gfx3d/ssgi.rs), textureLoad only. Only while
            // the feature is on: it is the 17th sampled texture of the fragment stage, one past
            // WebGPU's default limit (the renderer asks the adapter for more; tests do not).
            if ssgi::enabled_by_env() {
                entries.push(wgpu::BindGroupLayoutEntry {binding:25,visibility:wgpu::ShaderStages::FRAGMENT | wgpu::ShaderStages::COMPUTE,
                    ty:wgpu::BindingType::Texture {sample_type:wgpu::TextureSampleType::Float {filterable:false},view_dimension:wgpu::TextureViewDimension::D2,multisampled:false},count:None});
            }
            // SSS-BEND-001: the screen-space sun-shadow mask (gfx3d/sss_bend.rs), textureLoad only,
            // gated exactly like SSGI's binding above.
            if sss_bend::enabled_by_env() {
                entries.push(wgpu::BindGroupLayoutEntry {binding:26,visibility:wgpu::ShaderStages::FRAGMENT | wgpu::ShaderStages::COMPUTE,
                    ty:wgpu::BindingType::Texture {sample_type:wgpu::TextureSampleType::Float {filterable:false},view_dimension:wgpu::TextureViewDimension::D2,multisampled:false},count:None});
            }
            // SSR-ALL: the screen-space reflections for non-classified surfaces (gfx3d/ssr_all.rs),
            // textureLoad only, gated like the two above.
            if ssr_all::enabled_by_env() {
                entries.push(wgpu::BindGroupLayoutEntry {binding:27,visibility:wgpu::ShaderStages::FRAGMENT | wgpu::ShaderStages::COMPUTE,
                    ty:wgpu::BindingType::Texture {sample_type:wgpu::TextureSampleType::Float {filterable:false},view_dimension:wgpu::TextureViewDimension::D2,multisampled:false},count:None});
            }
            entries },
        });
        let lights_buf = device.create_buffer(&wgpu::BufferDescriptor {
            label: Some("wgr_lights"),
            // Two halves: the lights as the engine sent them, then the same lights with their
            // colours already in linear light (LIGHT-LIN, upload_lights).
            size: 2 * MAX_LIGHTS * std::mem::size_of::<crate::ffi::WgrLight>() as u64,
            usage: wgpu::BufferUsages::STORAGE | wgpu::BufferUsages::COPY_DST,
            mapped_at_creation: false,
        });
        let surface_rays_buf = device.create_buffer(&wgpu::BufferDescriptor {
            label: Some("wgr_surface_rays"),
            size: 64,
            usage: wgpu::BufferUsages::UNIFORM | wgpu::BufferUsages::COPY_DST,
            mapped_at_creation: false,
        });
        let monitor_view = device.create_texture(&wgpu::TextureDescriptor {
            label: Some("wgr_monitor_fallback"),
            size: wgpu::Extent3d { width: 1, height: 1, depth_or_array_layers: 1 },
            mip_level_count: 1,
            sample_count: 1,
            dimension: wgpu::TextureDimension::D2,
            format: wgpu::TextureFormat::Rgba16Float,
            usage: wgpu::TextureUsages::TEXTURE_BINDING,
            view_formats: &[],
        }).create_view(&wgpu::TextureViewDescriptor::default());
        // Bilinear 2x2 hardware PCF per compare tap; LessEqual = lit when the
        // receiver is at or in front of the stored occluder depth.
        let sampler = device.create_sampler(&wgpu::SamplerDescriptor {
            label: Some("wgr_shadow_compare_sampler"),
            mag_filter: wgpu::FilterMode::Linear,
            min_filter: wgpu::FilterMode::Linear,
            compare: Some(wgpu::CompareFunction::LessEqual),
            ..Default::default()
        });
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
        let mapping_buf = device.create_buffer(&wgpu::BufferDescriptor {
            label: Some("wgr_terrain_shadow_mapping"),
            size: std::mem::size_of::<crate::terrain::TerrainShadowMap>() as u64,
            usage: wgpu::BufferUsages::UNIFORM | wgpu::BufferUsages::COPY_DST,
            mapped_at_creation: false,
        });
        // Dynamic uniform offsets must be multiples of the device alignment. The
        // camera block itself is larger than that alignment, so round its size UP to
        // the next alignment multiple instead of using its raw size as the alignment.
        let align = device.limits().min_uniform_buffer_offset_alignment as u64;
        CameraGroup {
            layout,
            sampler,
            stride: bind_size.div_ceil(align) * align,
            bind_size,
            buf: None,
            cap: 0,
            bind: None,
            weather_bind: None,
            bound_weather_gen: u64::MAX,
            bound_weather_far_gen: u64::MAX,
            bound_fog_native_gen: u64::MAX,
            bound_shadow_gen: u64::MAX,
            lights_buf,
            surface_rays_buf,
            monitor_view,
            monitor_gen: u64::MAX,
            mask_sampler,
            mapping_buf,
            bound_mask_gen: u64::MAX,
            bound_ao_gen: u64::MAX,
            bound_interior_sky_gen: u64::MAX,
            bound_gi_gen: u64::MAX,
        }
    }

    // Upload the frame's active lights (clamped to the buffer capacity).
    // The per-camera count travels separately in WgrCamera::cam_pos.w.
    fn upload_lights(&self, queue: &wgpu::Queue, lights: &[crate::ffi::WgrLight]) {
        let n = lights.len().min(MAX_LIGHTS as usize);
        if n > 0 {
            queue.write_buffer(&self.lights_buf, 0, bytemuck::cast_slice(&lights[..n]));
            // LIGHT-LIN: the HDR path decoded every light's diffuse and ambient from sRGB per
            // FRAGMENT, before even the reach test -- six pow() per light per pixel, 256 lights,
            // in the terrain, object and wet-specular loops. On a lit Nogova night that loop was
            // most of a 10 ms terrain and 16 ms object colour pass. The colours are the same for
            // every pixel, so decode them once here; the shaders read the second half
            // (lighting::light_rgb_diffuse / light_rgb_ambient). Same function, so the image does not change.
            let linear: Vec<crate::ffi::WgrLight> = lights[..n]
                .iter()
                .map(|l| {
                    let mut o = *l;
                    for c in 0..3 {
                        o.diffuse[c] = srgb_to_linear_light(l.diffuse[c]);
                        o.ambient[c] = srgb_to_linear_light(l.ambient[c]);
                    }
                    o
                })
                .collect();
            let off = MAX_LIGHTS * std::mem::size_of::<crate::ffi::WgrLight>() as u64;
            queue.write_buffer(&self.lights_buf, off, bytemuck::cast_slice(&linear));
        }
    }

    #[allow(clippy::too_many_arguments)]
    fn ensure(
        &mut self,
        device: &wgpu::Device,
        count: usize,
        shadow_view: &wgpu::TextureView,
        shadow_gen: u64,
        mask_view: &wgpu::TextureView,
        mask_gen: u64,
        froxel_view: &wgpu::TextureView,
        sky_sh_buf: &wgpu::Buffer,
        skyvis_view: &wgpu::TextureView,
        ao_view: &wgpu::TextureView,
        ao_gen: u64,
        interior_sky_view: &wgpu::TextureView,
        interior_sky_gen: u64,
        cloud_shadow_view: &wgpu::TextureView,
        gi_view: &wgpu::TextureView,
        gi_dist_view: &wgpu::TextureView,
        ssgi_view: &wgpu::TextureView,
        sss_view: &wgpu::TextureView,
        ssr_all_view: &wgpu::TextureView,
        gi_gen: u64,
        weather_view: &wgpu::TextureView,
        weather_dummy: &wgpu::TextureView,
        weather_gen: u64,
        weather_far_view: &wgpu::TextureView,
        weather_far_gen: u64,
        sky_env_view: &wgpu::TextureView,
        fog_view: &wgpu::TextureView, fog_consumer: &wgpu::Buffer, fog_solar: &wgpu::TextureView, fog_native: &wgpu::TextureView, fog_native_gen: u64,
    ) {
        let needed = count as u64 * self.stride;
        let grow = self.cap < needed || self.buf.is_none();
        if grow {
            let cap = needed.next_power_of_two().max(self.stride * 8);
            self.buf = Some(device.create_buffer(&wgpu::BufferDescriptor {
                label: Some("wgr_3d_camera_ubo"),
                size: cap,
                usage: wgpu::BufferUsages::UNIFORM | wgpu::BufferUsages::COPY_DST,
                mapped_at_creation: false,
            }));
            self.cap = cap;
        }
        if grow
            || self.bound_shadow_gen != shadow_gen
            || self.bound_mask_gen != mask_gen
            // The AO target is reallocated on every resize, so the bind group must follow it or
            // it keeps a view of a destroyed texture.
            || self.bound_ao_gen != ao_gen
            // Same reason as the AO target: the sky map is reallocated when its resolution
            // changes (or dropped when the feature is turned off), and a stale bind group would
            // hold a view of a destroyed texture.
            || self.bound_interior_sky_gen != interior_sky_gen
            || self.bound_gi_gen != gi_gen
            || self.bound_weather_gen != weather_gen
            || self.bound_weather_far_gen != weather_far_gen
            || self.bound_fog_native_gen != fog_native_gen
            || self.bind.is_none()
        {
            let make_bind = |physical_view: &wgpu::TextureView, far_view: &wgpu::TextureView| device.create_bind_group(&wgpu::BindGroupDescriptor {
                label: Some("wgr_3d_camera_bind"),
                layout: &self.layout,
                entries: &{ let mut entries = vec![
                    wgpu::BindGroupEntry {
                        binding: 0,
                        resource: wgpu::BindingResource::Buffer(wgpu::BufferBinding {
                            buffer: self.buf.as_ref().unwrap(),
                            offset: 0,
                            size: wgpu::BufferSize::new(self.bind_size),
                        }),
                    },
                    wgpu::BindGroupEntry {
                        binding: 1,
                        resource: wgpu::BindingResource::TextureView(shadow_view),
                    },
                    wgpu::BindGroupEntry {
                        binding: 2,
                        resource: wgpu::BindingResource::Sampler(&self.sampler),
                    },
                    wgpu::BindGroupEntry {
                        binding: 3,
                        resource: self.lights_buf.as_entire_binding(),
                    },
                    wgpu::BindGroupEntry {
                        binding: 4,
                        resource: wgpu::BindingResource::TextureView(mask_view),
                    },
                    wgpu::BindGroupEntry {
                        binding: 5,
                        resource: wgpu::BindingResource::Sampler(&self.mask_sampler),
                    },
                    wgpu::BindGroupEntry {
                        binding: 6,
                        resource: self.mapping_buf.as_entire_binding(),
                    },
                    wgpu::BindGroupEntry {
                        binding: 7,
                        resource: wgpu::BindingResource::TextureView(froxel_view),
                    },
                    wgpu::BindGroupEntry {
                        binding: 8,
                        resource: wgpu::BindingResource::Sampler(&self.mask_sampler),
                    },
                    wgpu::BindGroupEntry {
                        binding: 9,
                        resource: sky_sh_buf.as_entire_binding(),
                    },
                    wgpu::BindGroupEntry {
                        binding: 10,
                        resource: wgpu::BindingResource::TextureView(skyvis_view),
                    },
                    wgpu::BindGroupEntry {
                        binding: 11,
                        resource: wgpu::BindingResource::TextureView(ao_view),
                    },
                    wgpu::BindGroupEntry {
                        binding: 12,
                        resource: wgpu::BindingResource::TextureView(interior_sky_view),
                    },
                    wgpu::BindGroupEntry {
                        binding: 13,
                        resource: wgpu::BindingResource::TextureView(cloud_shadow_view),
                    },
                    wgpu::BindGroupEntry {
                        binding: 14,
                        resource: wgpu::BindingResource::TextureView(gi_view),
                    },
                    wgpu::BindGroupEntry {
                        binding: 15,
                        resource: wgpu::BindingResource::TextureView(gi_dist_view),
                    },
                    wgpu::BindGroupEntry {
                        binding: 16,
                        resource: self.surface_rays_buf.as_entire_binding(),
                    },
                    wgpu::BindGroupEntry {
                        binding: 17,
                        resource: wgpu::BindingResource::TextureView(&self.monitor_view),
                    },
                    wgpu::BindGroupEntry {
                        binding: 18,
                        resource: wgpu::BindingResource::TextureView(physical_view),
                    },
                    wgpu::BindGroupEntry {
                        binding: 20,
                        resource: wgpu::BindingResource::TextureView(far_view),
                    },
                    wgpu::BindGroupEntry {
                        binding: 19,
                        resource: wgpu::BindingResource::TextureView(sky_env_view),
                    },
                    wgpu::BindGroupEntry {binding:21,resource:wgpu::BindingResource::TextureView(fog_view)},
                    wgpu::BindGroupEntry {binding:22,resource:fog_consumer.as_entire_binding()},
                    wgpu::BindGroupEntry {binding:23,resource:wgpu::BindingResource::TextureView(fog_solar)},
                    wgpu::BindGroupEntry {binding:24,resource:wgpu::BindingResource::TextureView(fog_native)},
                ];
                if ssgi::enabled_by_env() {
                    entries.push(wgpu::BindGroupEntry {binding:25,resource:wgpu::BindingResource::TextureView(ssgi_view)});
                }
                if sss_bend::enabled_by_env() {
                    entries.push(wgpu::BindGroupEntry {binding:26,resource:wgpu::BindingResource::TextureView(sss_view)});
                }
                if ssr_all::enabled_by_env() {
                    entries.push(wgpu::BindGroupEntry {binding:27,resource:wgpu::BindingResource::TextureView(ssr_all_view)});
                }
                entries },
            });
            let main_bind = make_bind(weather_view, weather_far_view);
            let weather_bind = make_bind(weather_dummy, weather_dummy);
            self.bind = Some(main_bind);
            self.weather_bind = Some(weather_bind);
            self.bound_shadow_gen = shadow_gen;
            self.bound_mask_gen = mask_gen;
            self.bound_ao_gen = ao_gen;
            self.bound_interior_sky_gen = interior_sky_gen;
            self.bound_gi_gen = gi_gen;
            self.bound_weather_gen = weather_gen;
            self.bound_weather_far_gen = weather_far_gen;
            self.bound_fog_native_gen = fog_native_gen;
        }
    }

    // Upload the world->UV shadow-mask mapping for this frame (cheap; overwrites).
    fn upload_mapping(&self, queue: &wgpu::Queue, mapping: &crate::terrain::TerrainShadowMap) {
        queue.write_buffer(&self.mapping_buf, 0, bytemuck::bytes_of(mapping));
    }
}

// Holds a dynamic uniform buffer + its bind group, regrown as the frame needs.
struct DynUbo {
    layout: wgpu::BindGroupLayout,
    stride: u64,
    bind_size: u64,
    buf: Option<wgpu::Buffer>,
    bind: Option<wgpu::BindGroup>,
    cap: u64,
    // Distinct buffer label (e.g. "wgr_3d_palette") so per-instance writes are
    // identifiable in a capture instead of a shared "wgr_dyn_ubo".
    label: &'static str,
}

impl DynUbo {
    fn new(
        device: &wgpu::Device,
        label: &'static str,
        bind_size: u64,
        visibility: wgpu::ShaderStages,
    ) -> Self {
        let layout = device.create_bind_group_layout(&wgpu::BindGroupLayoutDescriptor {
            label: Some(label),
            entries: &[wgpu::BindGroupLayoutEntry {
                binding: 0,
                visibility,
                ty: wgpu::BindingType::Buffer {
                    ty: wgpu::BufferBindingType::Uniform,
                    has_dynamic_offset: true,
                    min_binding_size: wgpu::BufferSize::new(bind_size),
                },
                count: None,
            }],
        });
        let align = device
            .limits()
            .min_uniform_buffer_offset_alignment
            .max(bind_size as u32) as u64;
        let stride = bind_size.div_ceil(align) * align;
        DynUbo {
            layout,
            stride,
            bind_size,
            buf: None,
            bind: None,
            cap: 0,
            label,
        }
    }

    // Ensure capacity for `count` entries; (re)create buffer + bind group on
    // growth. Returns true when the buffer was (re)created, so callers that build
    // their own combined bind groups over `buf` know to rebuild them.
    fn ensure(&mut self, device: &wgpu::Device, count: usize) -> bool {
        let needed = count as u64 * self.stride;
        if self.cap >= needed && self.buf.is_some() {
            return false;
        }
        let cap = needed.next_power_of_two().max(self.stride * 64);
        let buf = device.create_buffer(&wgpu::BufferDescriptor {
            label: Some(self.label),
            size: cap,
            // SKIN-PALETTE-ARRAY binds the palette's blocks as one storage array too
            usage: wgpu::BufferUsages::UNIFORM | wgpu::BufferUsages::STORAGE | wgpu::BufferUsages::COPY_DST,
            mapped_at_creation: false,
        });
        self.bind = Some(device.create_bind_group(&wgpu::BindGroupDescriptor {
            label: Some("wgr_dyn_ubo_bind"),
            layout: &self.layout,
            entries: &[wgpu::BindGroupEntry {
                binding: 0,
                resource: wgpu::BindingResource::Buffer(wgpu::BufferBinding {
                    buffer: &buf,
                    offset: 0,
                    size: wgpu::BufferSize::new(self.bind_size),
                }),
            }],
        }));
        self.buf = Some(buf);
        self.cap = cap;
        true
    }
}

// Growable read-only storage buffer holding one packed element per draw, uploaded
// with a single `write_buffer` and indexed in-shader by `@builtin(instance_index)`
// (fed as the draw's `base_instance`). This replaces the per-draw dynamic-offset
// UBO uploads — one `write_buffer` per draw — that dominated frame-start
// buffer-copy/barrier traffic, and lays out the per-instance data exactly as
// Stage-3 instancing needs it (a run of instances = a contiguous slot range).
struct StorageArray {
    buf: Option<wgpu::Buffer>,
    cap: u64,
    label: &'static str,
}

impl StorageArray {
    fn new(label: &'static str) -> Self {
        StorageArray {
            buf: None,
            cap: 0,
            label,
        }
    }

    // Ensure capacity for `bytes`; (re)create the buffer on growth. Returns true
    // when the buffer moved, so callers rebuild any bind group that borrows it.
    fn ensure(&mut self, device: &wgpu::Device, bytes: u64) -> bool {
        if self.cap >= bytes && self.buf.is_some() {
            return false;
        }
        let cap = bytes.next_power_of_two().max(4096);
        // RFG-078: remember the largest request per label. When a buffer comes back
        // invalid the only question is whether the ASK was absurd (a count overflowed
        // into next_power_of_two) or the card was simply full, and the log had neither
        // number.
        crate::gfx3d::storage_array_note(self.label, cap);
        self.buf = Some(device.create_buffer(&wgpu::BufferDescriptor {
            label: Some(self.label),
            size: cap,
            usage: wgpu::BufferUsages::STORAGE | wgpu::BufferUsages::COPY_DST,
            mapped_at_creation: false,
        }));
        self.cap = cap;
        true
    }

    // Append-only atlases keep stable offsets. Copy their existing prefix on
    // occasional growth instead of staging the entire atlas again after every
    // added item. Queue order preserves prior writes and in-flight readers.
    fn ensure_preserving(&mut self, device: &wgpu::Device, queue: &wgpu::Queue, bytes: u64) -> bool {
        if self.cap >= bytes && self.buf.is_some() { return false; }
        let cap = bytes.next_power_of_two().max(4096);
        crate::gfx3d::storage_array_note(self.label, cap);
        let next = device.create_buffer(&wgpu::BufferDescriptor {
            label: Some(self.label), size: cap,
            usage: wgpu::BufferUsages::STORAGE | wgpu::BufferUsages::COPY_DST | wgpu::BufferUsages::COPY_SRC,
            mapped_at_creation: false,
        });
        if let Some(old) = self.buf.as_ref() {
            let mut encoder = device.create_command_encoder(&wgpu::CommandEncoderDescriptor {
                label: Some("wgr_atlas_grow"),
            });
            encoder.copy_buffer_to_buffer(old, 0, &next, 0, self.cap);
            queue.submit([encoder.finish()]);
        }
        self.buf = Some(next);
        self.cap = cap;
        true
    }

    // Drop the buffer and forget its capacity, so the next `ensure` builds a fresh one.
    //
    // `ensure` records the size it ASKED for, not the size it GOT: wgpu answers an
    // out-of-memory `create_buffer` with an *invalid* buffer handle rather than an error
    // return, and `cap >= bytes` is then true forever after. Without this, one transient
    // OOM poisons the field for the rest of the process and every later upload into it is
    // refused — which is exactly the shape of the 697 consecutive staging failures measured
    // on DayZ Chernarus, not 697 independent ones.
    fn invalidate(&mut self) {
        self.buf = None;
        self.cap = 0;
    }
}

// Build a combined group-1 bind group. For the plain pipeline both bindings are
// whole-buffer read-only storage (world @0, material @1), indexed by
// instance_index and bound once per frame. For the skinned pipeline binding 0 is
// instead the dynamic-offset bone palette (`slot0_dynamic` = Some(one-block size)).
/// SKIN-PALETTE-ARRAY: the palette buffer's whole size as a storage binding, clamped to the device limit (a palette
/// buffer past the limit would leave its last blocks unreadable; at 8 KiB a block the default 128 MiB holds 16,384).
fn palette_storage_size(device: &wgpu::Device, buf: &wgpu::Buffer) -> u64 {
    let limit = u64::from(device.limits().max_storage_buffer_binding_size);
    let size = buf.size().min(limit);
    if buf.size() > limit {
        static SAID: std::sync::atomic::AtomicBool = std::sync::atomic::AtomicBool::new(false);
        if !SAID.swap(true, std::sync::atomic::Ordering::Relaxed) {
            eprintln!("[wgr] WARNING SKIN-PALETTE-ARRAY: palette buffer {} B past the storage binding limit {} B", buf.size(), limit);
        }
    }
    size - size % 64
}

fn build_group1_bind(
    device: &wgpu::Device,
    layout: &wgpu::BindGroupLayout,
    slot0: &wgpu::Buffer,
    // Some(one-block size) → dynamic-offset palette (skinned); None → whole-buffer
    // read-only storage (plain world array, indexed by instance_index).
    slot0_dynamic: Option<u64>,
    material: &wgpu::Buffer,
    // DZ-003: Sky's equirect reflection env map + sampler (a 1x1 dummy until Sky lends
    // the real one), for the Fresnel reflection on materials naming an EnvironmentMap.
    env_view: &wgpu::TextureView,
    env_sampler: &wgpu::Sampler,
    // AST-012A: the shared mip-feedback buffer (binding 4).
    mip_feedback: &wgpu::Buffer,
    // REFLECT-001 phase E: bindings 5-8 (reflect_ssr.rs).
    ssr_color: &wgpu::TextureView,
    ssr_depth: &wgpu::TextureView,
    ssr: &reflect_ssr::ReflectSsr,
    // REFLECT-VOL: bindings 12-15 (reflect_volume.rs) -- the half-resolution pass's result and the
    // voxel scene the panes march.
    vol: &reflect_volume::ReflectVolume,
    voxel: &gi_voxel::GiVoxel,
    label: &str,
    // SKIN-PALETTE-ARRAY: the per-slot palette blocks (binding 12); slot 0 is then the whole palette buffer,
    // clamped to the device's storage binding limit.
    skin_blocks: Option<(&wgpu::Buffer, u64)>,
) -> wgpu::BindGroup {
    let slot0_binding = wgpu::BufferBinding {
        buffer: slot0,
        offset: 0,
        size: match skin_blocks {
            Some((_, whole)) => wgpu::BufferSize::new(whole),
            None => slot0_dynamic.and_then(wgpu::BufferSize::new),
        },
    };
    let mut entries = vec![
            wgpu::BindGroupEntry {
                binding: 0,
                resource: wgpu::BindingResource::Buffer(slot0_binding),
            },
            wgpu::BindGroupEntry {
                binding: 1,
                resource: material.as_entire_binding(),
            },
            wgpu::BindGroupEntry {
                binding: 2,
                resource: wgpu::BindingResource::TextureView(env_view),
            },
            wgpu::BindGroupEntry {
                binding: 3,
                resource: wgpu::BindingResource::Sampler(env_sampler),
            },
            wgpu::BindGroupEntry {
                binding: 4,
                resource: mip_feedback.as_entire_binding(),
            },
            wgpu::BindGroupEntry {
                binding: 5,
                resource: wgpu::BindingResource::TextureView(ssr_color),
            },
            wgpu::BindGroupEntry {
                binding: 6,
                resource: wgpu::BindingResource::TextureView(ssr_depth),
            },
            wgpu::BindGroupEntry {
                binding: 7,
                resource: wgpu::BindingResource::Sampler(&ssr.sampler),
            },
            wgpu::BindGroupEntry {
                binding: 8,
                resource: ssr.params.as_entire_binding(),
            },
            wgpu::BindGroupEntry {
                binding: 9,
                resource: wgpu::BindingResource::TextureView(ssr.veil_views().0),
            },
            wgpu::BindGroupEntry {
                binding: 10,
                resource: wgpu::BindingResource::TextureView(ssr.veil_views().1),
            },
            wgpu::BindGroupEntry {
                binding: 11,
                resource: wgpu::BindingResource::TextureView(ssr.trace_view()),
            },
        ];
    if reflect_volume::compiled() {
        // REFLECT-VOL (reflect_volume.rs): bindings 13-16 (12 is SKIN-PALETTE-ARRAY's).
        entries.push(wgpu::BindGroupEntry { binding: 13, resource: wgpu::BindingResource::TextureView(vol.view()) });
        entries.push(wgpu::BindGroupEntry { binding: 14, resource: wgpu::BindingResource::TextureView(voxel.amb_view()) });
        entries.push(wgpu::BindGroupEntry { binding: 15, resource: wgpu::BindingResource::TextureView(voxel.sun_view()) });
        entries.push(wgpu::BindGroupEntry { binding: 16, resource: wgpu::BindingResource::TextureView(voxel.nrm_view()) });
    }
    if let Some((blocks, _)) = skin_blocks {
        entries.push(wgpu::BindGroupEntry { binding: 12, resource: blocks.as_entire_binding() });
    }
    device.create_bind_group(&wgpu::BindGroupDescriptor { label: Some(label), layout, entries: &entries })
}

// Group 4 of the lit mesh pipelines: the terrain heightmap + its sampling params, so
// vs_main can conform ClipLand vegetation to the ground (SurfaceY) per vertex without
// the CPU rewriting the shared mesh. The heightmap is owned by Terrain and lent by
// view; the bind rebuilds when the heightmap generation bumps (realloc on set_heightmap).
// The R32Float heightmap is sampled with textureLoad in the vertex stage (non-filterable),
// exactly like the terrain shader's sample_height (== Landscape::SurfaceY).
struct ConformGroup {
    layout: wgpu::BindGroupLayout,
    gpu_layout: wgpu::BindGroupLayout,
    params_buf: wgpu::Buffer,
    bind: Option<wgpu::BindGroup>,
    gpu_bind: Option<wgpu::BindGroup>,
    bound_gen: u64,
    // Whole world elevation pyramid (docs/earth-elevation-pyramid.md): the height atlas and its lookup at bindings
    // 4 and 5, read by vs_main's conform mode 3. A 1x1 stand-in until the Earth gives its textures.
    earth_dummy: wgpu::TextureView,
    bound_earth: [u64; 2],
    // Whole World terrain sun shadow (earth_shadow.rs): its front map at binding 6, the map's placement at 7
    earth_shadow_dummy: wgpu::TextureView,
    earth_shadow_buf: wgpu::Buffer,
    bound_shadow: u64,
    // EARTH-COAST: the ocean grid at binding 8 (texture id; 0 = the 1x1 stand-in, which is the switch's "off")
    bound_ocean: u64,
    // LAWN on the Whole World ground (lawn::earth_compiled): the layer's numbers, atlas and sampler at bindings
    // 9..13, stand-ins until the lawn lends its own (Gfx3d::set_lawn_earth); None when not compiled in.
    lawn_stub: Option<crate::lawn::LawnEarthBind>,
    bound_lawn: u64,
    // EARTH-CITIES (earth_city::compiled): the WorldCover mask and the plan's numbers at bindings 14 and 15, and the
    // plan itself (Gfx3d::set_earth_city_mask); None when not compiled in.
    city: Option<crate::earth_city::EarthCity>,
    bound_city: u64,
}

impl ConformGroup {
    fn new(device: &wgpu::Device) -> Self {
        // VERTEX | FRAGMENT: the vertex conform reads the heightmap per vertex; fs_surface
        // (WGR_ROAD_PIXEL_CONFORM) reads the SAME heightmap per fragment to re-seat an
        // OnSurface draw's depth on the terrain. Broadening visibility costs nothing for the
        // shaders that never touch it from the fragment stage.
        let base_entries = [
                wgpu::BindGroupLayoutEntry {
                    binding: 0,
                    visibility: wgpu::ShaderStages::VERTEX_FRAGMENT | wgpu::ShaderStages::COMPUTE, // REN-GI-001: the probe compute reads the heightmap too
                    ty: wgpu::BindingType::Texture {
                        sample_type: wgpu::TextureSampleType::Float { filterable: false },
                        view_dimension: wgpu::TextureViewDimension::D2,
                        multisampled: false,
                    },
                    count: None,
                },
                wgpu::BindGroupLayoutEntry {
                    binding: 1,
                    visibility: wgpu::ShaderStages::VERTEX_FRAGMENT | wgpu::ShaderStages::COMPUTE, // REN-GI-001: the probe compute reads the heightmap too
                    ty: wgpu::BindingType::Buffer {
                        ty: wgpu::BufferBindingType::Uniform,
                        has_dynamic_offset: false,
                        min_binding_size: wgpu::BufferSize::new(std::mem::size_of::<
                            crate::terrain::TerrainConformParams,
                        >() as u64),
                    },
                    count: None,
                },
                wgpu::BindGroupLayoutEntry {
                    binding: 2,
                    visibility: wgpu::ShaderStages::VERTEX_FRAGMENT | wgpu::ShaderStages::COMPUTE,
                    ty: wgpu::BindingType::Buffer {
                        ty: wgpu::BufferBindingType::Storage { read_only: true },
                        has_dynamic_offset: false,
                        min_binding_size: None,
                    },
                    count: None,
                },
                // Sinkhole W1b: the terrain's open holes (cave mouths, stairwells) for the cave
                // light term in shading.wgsl. Uniform, not storage: the GPU-driven path is at its
                // fragment storage limit.
                wgpu::BindGroupLayoutEntry {
                    binding: 3,
                    visibility: wgpu::ShaderStages::FRAGMENT,
                    ty: wgpu::BindingType::Buffer {
                        ty: wgpu::BufferBindingType::Uniform,
                        has_dynamic_offset: false,
                        min_binding_size: wgpu::BufferSize::new(crate::terrain::TERRAIN_HOLES_BYTES),
                    },
                    count: None,
                },
                // Whole world elevation pyramid: the Terrarium-encoded height atlas and its lookup (conform mode 3);
                // the fragment stage reads the shoreline field in the atlas's alpha (EARTH-COAST).
                wgpu::BindGroupLayoutEntry {
                    binding: 4,
                    visibility: wgpu::ShaderStages::VERTEX_FRAGMENT,
                    ty: wgpu::BindingType::Texture {
                        sample_type: wgpu::TextureSampleType::Float { filterable: false },
                        view_dimension: wgpu::TextureViewDimension::D2,
                        multisampled: false,
                    },
                    count: None,
                },
                wgpu::BindGroupLayoutEntry {
                    binding: 5,
                    visibility: wgpu::ShaderStages::VERTEX_FRAGMENT,
                    ty: wgpu::BindingType::Texture {
                        sample_type: wgpu::TextureSampleType::Float { filterable: false },
                        view_dimension: wgpu::TextureViewDimension::D2,
                        multisampled: false,
                    },
                    count: None,
                },
                // Whole World terrain sun shadow (earth_shadow.rs): the map and its placement, for the ground's shading.
                wgpu::BindGroupLayoutEntry {
                    binding: 6,
                    visibility: wgpu::ShaderStages::FRAGMENT,
                    ty: wgpu::BindingType::Texture {
                        sample_type: wgpu::TextureSampleType::Float { filterable: false },
                        view_dimension: wgpu::TextureViewDimension::D2,
                        multisampled: false,
                    },
                    count: None,
                },
                wgpu::BindGroupLayoutEntry {
                    binding: 7,
                    visibility: wgpu::ShaderStages::FRAGMENT,
                    ty: wgpu::BindingType::Buffer {
                        ty: wgpu::BufferBindingType::Uniform,
                        has_dynamic_offset: false,
                        min_binding_size: wgpu::BufferSize::new(48),
                    },
                    count: None,
                },
                // EARTH-COAST: the ETOPO ocean grid (EarthOcean.hpp), or a stand-in whose width is the switch.
                wgpu::BindGroupLayoutEntry {
                    binding: 8,
                    visibility: wgpu::ShaderStages::FRAGMENT,
                    ty: wgpu::BindingType::Texture {
                        sample_type: wgpu::TextureSampleType::Float { filterable: false },
                        view_dimension: wgpu::TextureViewDimension::D2,
                        multisampled: false,
                    },
                    count: None,
                },
        ];
        let mut layout_entries = base_entries.to_vec();
        if crate::lawn::earth_compiled() {
            layout_entries.extend(crate::lawn::Lawn::layout_entries()[..5].iter().map(|e| wgpu::BindGroupLayoutEntry {
                binding: e.binding + 9,
                ..*e
            }));
        }
        if crate::earth_city::compiled() {
            layout_entries.extend(crate::earth_city::EarthCity::layout_entries());
        }
        let layout = device.create_bind_group_layout(&wgpu::BindGroupLayoutDescriptor {
            label: Some("wgr_3d_conform_layout"),
            entries: &layout_entries,
        });
        let params_buf = device.create_buffer(&wgpu::BufferDescriptor {
            label: Some("wgr_3d_conform_params"),
            size: std::mem::size_of::<crate::terrain::TerrainConformParams>() as u64,
            usage: wgpu::BufferUsages::UNIFORM | wgpu::BufferUsages::COPY_DST,
            mapped_at_creation: false,
        });
        // A 1x1 dummy heightmap so the bind is valid before terrain loads and for the
        // shadow-depth probe. Its params default to enabled=0, so surface_y() is a no-op
        // and rigid (mode 0) draws are unaffected; ensure() swaps in the real heightmap.
        let dummy = device.create_texture(&wgpu::TextureDescriptor {
            label: Some("wgr_3d_conform_dummy_hm"),
            size: wgpu::Extent3d {
                width: 1,
                height: 1,
                depth_or_array_layers: 1,
            },
            mip_level_count: 1,
            sample_count: 1,
            dimension: wgpu::TextureDimension::D2,
            format: wgpu::TextureFormat::R32Float,
            usage: wgpu::TextureUsages::TEXTURE_BINDING,
            view_formats: &[],
        });
        let dummy_view = dummy.create_view(&wgpu::TextureViewDescriptor::default());
        // Retained vertex conform reads signed mud geometry. Keep this storage
        // binding invisible to fragments, which already use eight slots.
        let gpu_layout = device.create_bind_group_layout(&wgpu::BindGroupLayoutDescriptor {
            label: Some("wgr_gpu_conform_layout"),
            entries: &[
                wgpu::BindGroupLayoutEntry {
                    binding: 0,
                    visibility: wgpu::ShaderStages::VERTEX_FRAGMENT | wgpu::ShaderStages::COMPUTE,
                    ty: wgpu::BindingType::Texture {
                        sample_type: wgpu::TextureSampleType::Float { filterable: false },
                        view_dimension: wgpu::TextureViewDimension::D2,
                        multisampled: false,
                    },
                    count: None,
                },
                wgpu::BindGroupLayoutEntry {
                    binding: 1,
                    visibility: wgpu::ShaderStages::VERTEX_FRAGMENT | wgpu::ShaderStages::COMPUTE,
                    ty: wgpu::BindingType::Buffer {
                        ty: wgpu::BufferBindingType::Uniform,
                        has_dynamic_offset: false,
                        min_binding_size: wgpu::BufferSize::new(std::mem::size_of::<crate::terrain::TerrainConformParams>() as u64),
                    },
                    count: None,
                },
                wgpu::BindGroupLayoutEntry {
                    binding: 2,
                    visibility: wgpu::ShaderStages::VERTEX | wgpu::ShaderStages::COMPUTE,
                    ty: wgpu::BindingType::Buffer {
                        ty: wgpu::BufferBindingType::Storage { read_only: true },
                        has_dynamic_offset: false,
                        min_binding_size: None,
                    },
                    count: None,
                },
                // Sinkhole W1b: the terrain's open holes (cave mouths, stairwells) for the cave
                // light term in shading.wgsl. Uniform, not storage: the GPU-driven path is at its
                // fragment storage limit.
                wgpu::BindGroupLayoutEntry {
                    binding: 3,
                    visibility: wgpu::ShaderStages::FRAGMENT,
                    ty: wgpu::BindingType::Buffer {
                        ty: wgpu::BufferBindingType::Uniform,
                        has_dynamic_offset: false,
                        min_binding_size: wgpu::BufferSize::new(crate::terrain::TERRAIN_HOLES_BYTES),
                    },
                    count: None,
                },
            ],
        });
        // Zero-filled: no openings until the terrain hands its buffer over in ensure().
        let dummy_holes = device.create_buffer(&wgpu::BufferDescriptor {
            label: Some("wgr_3d_conform_dummy_holes"),
            size: crate::terrain::TERRAIN_HOLES_BYTES,
            usage: wgpu::BufferUsages::UNIFORM,
            mapped_at_creation: false,
        });
        // Zero depth exits before the variable-length deficit array is sampled.
        let dummy_snow = device.create_buffer(&wgpu::BufferDescriptor {
            label: Some("wgr_3d_conform_dummy_snow"),
            size: 32,
            usage: wgpu::BufferUsages::STORAGE,
            mapped_at_creation: false,
        });
        let gpu_bind = Self::make_gpu_bind(device, &gpu_layout, &dummy_view, &params_buf, &dummy_snow, &dummy_holes);
        let earth_dummy = device
            .create_texture(&wgpu::TextureDescriptor {
                label: Some("wgr_3d_conform_earth_dummy"),
                size: wgpu::Extent3d { width: 1, height: 1, depth_or_array_layers: 1 },
                mip_level_count: 1,
                sample_count: 1,
                dimension: wgpu::TextureDimension::D2,
                format: wgpu::TextureFormat::Rgba8Unorm,
                usage: wgpu::TextureUsages::TEXTURE_BINDING,
                view_formats: &[],
            })
            .create_view(&wgpu::TextureViewDescriptor::default());
        let earth_shadow_dummy = device
            .create_texture(&wgpu::TextureDescriptor {
                label: Some("wgr_3d_conform_earth_shadow_dummy"),
                size: wgpu::Extent3d { width: 1, height: 1, depth_or_array_layers: 1 },
                mip_level_count: 1,
                sample_count: 1,
                dimension: wgpu::TextureDimension::D2,
                format: wgpu::TextureFormat::R32Float,
                usage: wgpu::TextureUsages::TEXTURE_BINDING,
                view_formats: &[],
            })
            .create_view(&wgpu::TextureViewDescriptor::default());
        let earth_shadow_buf = device.create_buffer(&wgpu::BufferDescriptor {
            label: Some("wgr_3d_conform_earth_shadow"),
            size: 48,
            usage: wgpu::BufferUsages::UNIFORM | wgpu::BufferUsages::COPY_DST,
            mapped_at_creation: false,
        });
        let lawn_stub = crate::lawn::earth_compiled().then(|| crate::lawn::Lawn::earth_stub(device));
        let city = crate::earth_city::compiled().then(|| crate::earth_city::EarthCity::new(device));
        let bind = device.create_bind_group(&wgpu::BindGroupDescriptor {
            label: Some("wgr_3d_conform_bind_dummy"),
            layout: &layout,
            entries: &Self::with_lawn(vec![
                wgpu::BindGroupEntry {
                    binding: 6,
                    resource: wgpu::BindingResource::TextureView(&earth_shadow_dummy),
                },
                wgpu::BindGroupEntry {
                    binding: 7,
                    resource: earth_shadow_buf.as_entire_binding(),
                },
                wgpu::BindGroupEntry {
                    binding: 4,
                    resource: wgpu::BindingResource::TextureView(&earth_dummy),
                },
                wgpu::BindGroupEntry {
                    binding: 5,
                    resource: wgpu::BindingResource::TextureView(&earth_dummy),
                },
                wgpu::BindGroupEntry {
                    binding: 8,
                    resource: wgpu::BindingResource::TextureView(&earth_dummy),
                },
                wgpu::BindGroupEntry {
                    binding: 0,
                    resource: wgpu::BindingResource::TextureView(&dummy_view),
                },
                wgpu::BindGroupEntry {
                    binding: 1,
                    resource: params_buf.as_entire_binding(),
                },
                wgpu::BindGroupEntry {
                    binding: 2,
                    resource: dummy_snow.as_entire_binding(),
                },
                wgpu::BindGroupEntry {
                    binding: 3,
                    resource: dummy_holes.as_entire_binding(),
                },
            ], lawn_stub.as_ref(), city.as_ref()),
        });
        ConformGroup {
            layout,
            gpu_layout,
            params_buf,
            bind: Some(bind),
            gpu_bind: Some(gpu_bind),
            bound_gen: u64::MAX,
            earth_dummy,
            bound_earth: [0, 0],
            earth_shadow_dummy,
            earth_shadow_buf,
            bound_shadow: u64::MAX,
            lawn_stub,
            bound_lawn: 0,
            bound_ocean: 0,
            city,
            bound_city: 0,
        }
    }

    /// The bind group entries plus the lawn's (bindings 9..13, after EARTH-COAST's ocean at 8) when the layout has them.
    fn with_lawn<'a>(mut entries: Vec<wgpu::BindGroupEntry<'a>>, lawn: Option<&'a crate::lawn::LawnEarthBind>,
                     city: Option<&'a crate::earth_city::EarthCity>) -> Vec<wgpu::BindGroupEntry<'a>> {
        if let Some(c) = city {
            entries.extend(c.bind_entries());
        }
        if let Some(l) = lawn {
            entries.push(wgpu::BindGroupEntry { binding: 9, resource: l.params.as_entire_binding() });
            for k in 0..3 {
                entries.push(wgpu::BindGroupEntry {
                    binding: 10 + k as u32,
                    resource: wgpu::BindingResource::TextureView(&l.views[k]),
                });
            }
            entries.push(wgpu::BindGroupEntry { binding: 13, resource: wgpu::BindingResource::Sampler(&l.sampler) });
        }
        entries
    }

    fn make_gpu_bind(device: &wgpu::Device, layout: &wgpu::BindGroupLayout,
                     heightmap: &wgpu::TextureView, params: &wgpu::Buffer, snow: &wgpu::Buffer, holes: &wgpu::Buffer) -> wgpu::BindGroup {
        device.create_bind_group(&wgpu::BindGroupDescriptor {
            label: Some("wgr_gpu_conform_bind"),
            layout,
            entries: &[
                wgpu::BindGroupEntry { binding: 0, resource: wgpu::BindingResource::TextureView(heightmap) },
                wgpu::BindGroupEntry { binding: 1, resource: params.as_entire_binding() },
                wgpu::BindGroupEntry { binding: 2, resource: snow.as_entire_binding() },
                wgpu::BindGroupEntry { binding: 3, resource: holes.as_entire_binding() },
            ],
        })
    }

    // Upload the current params and (re)build the bind group when the heightmap moved
    // (generation bumped) or on first use.
    fn ensure(
        &mut self,
        device: &wgpu::Device,
        queue: &wgpu::Queue,
        heightmap_view: &wgpu::TextureView,
        generation: u64,
        params: &crate::terrain::TerrainConformParams,
        snow: &wgpu::Buffer,
        holes: &wgpu::Buffer,
        // the whole world's height atlas and lookup (texture ids, and their views; ids 0: the stand-in)
        earth: ([u64; 2], Option<(&wgpu::TextureView, &wgpu::TextureView)>),
        // the terrain sun shadow's front map (its generation, view; None: the stand-in) and its placement
        shadow: (u64, Option<&wgpu::TextureView>, [[f32; 4]; 3]),
        // EARTH-COAST: the ocean grid (texture id, view; None: the stand-in)
        ocean: (u64, Option<&wgpu::TextureView>),
        // LAWN: the layer's binding for the Whole World ground (None: the stand-in, when compiled in)
        lawn: Option<&crate::lawn::LawnEarthBind>,
    ) {
        queue.write_buffer(&self.params_buf, 0, bytemuck::bytes_of(params));
        queue.write_buffer(&self.earth_shadow_buf, 0, bytemuck::cast_slice(&shadow.2));
        let shadow_gen = if shadow.1.is_some() { shadow.0 } else { 0 };
        let ocean_id = if ocean.1.is_some() { ocean.0 } else { 0 };
        let lawn = if self.lawn_stub.is_some() { lawn.or(self.lawn_stub.as_ref()) } else { None };
        let lawn_gen = lawn.map_or(0, |l| l.generation);
        if self.bind.is_none() || self.bound_gen != generation || self.bound_earth != earth.0 || self.bound_shadow != shadow_gen
            || self.bound_ocean != ocean_id || self.bound_lawn != lawn_gen
            || self.bound_city != self.city.as_ref().map_or(0, |c| c.generation)
        {
            let ocean_view = ocean.1.unwrap_or(&self.earth_dummy);
            let shadow_view = shadow.1.unwrap_or(&self.earth_shadow_dummy);
            let (earth_atlas, earth_lookup) = earth.1.unwrap_or((&self.earth_dummy, &self.earth_dummy));
            self.gpu_bind = Some(Self::make_gpu_bind(device, &self.gpu_layout, heightmap_view, &self.params_buf, snow, holes));
            self.bind = Some(device.create_bind_group(&wgpu::BindGroupDescriptor {
                label: Some("wgr_3d_conform_bind"),
                layout: &self.layout,
                entries: &Self::with_lawn(vec![
                    wgpu::BindGroupEntry {
                        binding: 0,
                        resource: wgpu::BindingResource::TextureView(heightmap_view),
                    },
                    wgpu::BindGroupEntry {
                        binding: 1,
                        resource: self.params_buf.as_entire_binding(),
                    },
                    wgpu::BindGroupEntry {
                        binding: 2,
                        resource: snow.as_entire_binding(),
                    },
                    wgpu::BindGroupEntry {
                        binding: 3,
                        resource: holes.as_entire_binding(),
                    },
                    wgpu::BindGroupEntry {
                        binding: 4,
                        resource: wgpu::BindingResource::TextureView(earth_atlas),
                    },
                    wgpu::BindGroupEntry {
                        binding: 5,
                        resource: wgpu::BindingResource::TextureView(earth_lookup),
                    },
                    wgpu::BindGroupEntry {
                        binding: 6,
                        resource: wgpu::BindingResource::TextureView(shadow_view),
                    },
                    wgpu::BindGroupEntry {
                        binding: 7,
                        resource: self.earth_shadow_buf.as_entire_binding(),
                    },
                    wgpu::BindGroupEntry {
                        binding: 8,
                        resource: wgpu::BindingResource::TextureView(ocean_view),
                    },
                ], lawn, self.city.as_ref()),
            }));
            self.bound_city = self.city.as_ref().map_or(0, |c| c.generation);
            self.bound_ocean = ocean_id;
            self.bound_gen = generation;
            self.bound_earth = earth.0;
            self.bound_shadow = shadow_gen;
            self.bound_lawn = lawn_gen;
        }
    }
}

// MSAA depth resolve. WebGPU has no depth resolve_target, so a tiny fullscreen pass reduces the
// multisampled depth (bound as texture_depth_multisampled_2d) to a single-sample Depth32Float
// target that the Hi-Z build (+ future SSAO / depth-based water opacity) can sample like the 1x
// depth aspect. Present only when sample_count > 1.
pub(crate) struct DepthResolve {
    pipeline: wgpu::RenderPipeline,
    layout: wgpu::BindGroupLayout,
    // Per-size: the resolved depth target's view (both the resolve pass' depth attachment and the
    // sample view handed to depth_sample_view) + the bind group over the MSAA source depth.
    // The texture rides along for native interop (REN-TEMP-001M: NGX wants the VkImage).
    texture: Option<wgpu::Texture>,
    view: Option<wgpu::TextureView>,
    bind: Option<wgpu::BindGroup>,
}

impl DepthResolve {
    // `reduce_far` picks the per-sample reduction: false = nearest (Hi-Z occlusion), true = farthest
    // (the true seabed for water depth — skips A2C foliage/rotor edges that would ring as foam).
    pub(crate) fn new(device: &wgpu::Device, sample_count: u32, reduce_far: bool) -> Self {
        let module = device.create_shader_module(wgpu::ShaderModuleDescriptor {
            label: Some("wgr_depth_resolve"),
            source: wgpu::ShaderSource::Wgsl(include_str!("depth_resolve.wgsl").into()),
        });
        let layout = device.create_bind_group_layout(&wgpu::BindGroupLayoutDescriptor {
            label: Some("wgr_depth_resolve_layout"),
            entries: &[wgpu::BindGroupLayoutEntry {
                binding: 0,
                visibility: wgpu::ShaderStages::FRAGMENT,
                ty: wgpu::BindingType::Texture {
                    sample_type: wgpu::TextureSampleType::Depth,
                    view_dimension: wgpu::TextureViewDimension::D2,
                    multisampled: true,
                },
                count: None,
            }],
        });
        let pl = device.create_pipeline_layout(&wgpu::PipelineLayoutDescriptor {
            label: Some("wgr_depth_resolve_pipeline_layout"),
            bind_group_layouts: &[Some(&layout)],
            immediate_size: 0,
        });
        // The FS unrolls a per-sample reduction over the source; the sample count + reduction
        // direction are spec constants so the loop bound + branch resolve at pipeline creation.
        let constants = [
            ("sample_count", sample_count as f64),
            ("reduce_far", if reduce_far { 1.0 } else { 0.0 }),
        ];
        let pipeline = device.create_render_pipeline(&wgpu::RenderPipelineDescriptor {
            label: Some("wgr_depth_resolve_pipeline"),
            layout: Some(&pl),
            vertex: wgpu::VertexState {
                module: &module,
                entry_point: Some("vs_main"),
                compilation_options: Default::default(),
                buffers: &[],
            },
            primitive: wgpu::PrimitiveState::default(),
            depth_stencil: Some(wgpu::DepthStencilState {
                format: RESOLVED_DEPTH_FORMAT,
                depth_write_enabled: Some(true),
                depth_compare: Some(wgpu::CompareFunction::Always),
                stencil: wgpu::StencilState::default(),
                bias: wgpu::DepthBiasState::default(),
            }),
            multisample: wgpu::MultisampleState::default(),
            fragment: Some(wgpu::FragmentState {
                module: &module,
                entry_point: Some("fs_main"),
                compilation_options: wgpu::PipelineCompilationOptions {
                    constants: &constants,
                    ..Default::default()
                },
                targets: &[],
            }),
            multiview_mask: None,
            cache: crate::pipeline_cache::get(&device),
        });
        Self {
            pipeline,
            layout,
            texture: None,
            view: None,
            bind: None,
        }
    }

    // (Re)allocate the resolved depth target for `w x h` and bind `src` (the MSAA depth's DepthOnly
    // aspect view) as the resolve source. Returns a clone of the resolved view for depth_sample_view.
    pub(crate) fn resize(
        &mut self,
        device: &wgpu::Device,
        w: u32,
        h: u32,
        src: &wgpu::TextureView,
    ) -> wgpu::TextureView {
        let tex = device.create_texture(&wgpu::TextureDescriptor {
            label: Some("wgr_3d_depth_resolved"),
            size: wgpu::Extent3d {
                width: w,
                height: h,
                depth_or_array_layers: 1,
            },
            mip_level_count: 1,
            sample_count: 1,
            dimension: wgpu::TextureDimension::D2,
            format: RESOLVED_DEPTH_FORMAT,
            usage: wgpu::TextureUsages::RENDER_ATTACHMENT | wgpu::TextureUsages::TEXTURE_BINDING,
            view_formats: &[],
        });
        let view = tex.create_view(&wgpu::TextureViewDescriptor::default());
        self.bind = Some(device.create_bind_group(&wgpu::BindGroupDescriptor {
            label: Some("wgr_depth_resolve_bind"),
            layout: &self.layout,
            entries: &[wgpu::BindGroupEntry {
                binding: 0,
                resource: wgpu::BindingResource::TextureView(src),
            }],
        }));
        self.view = Some(view.clone());
        self.texture = Some(tex);
        view
    }

    // Record the resolve pass (MSAA depth -> single-sample). Recorded after the prepass depth is
    // complete and before the Hi-Z build reads the resolved view.
    pub(crate) fn resolve(&self, encoder: &mut wgpu::CommandEncoder) {
        let (Some(view), Some(bind)) = (self.view.as_ref(), self.bind.as_ref()) else {
            return;
        };
        let mut pass = encoder.begin_render_pass(&wgpu::RenderPassDescriptor {
            label: Some("wgr_depth_resolve"),
            color_attachments: &[],
            depth_stencil_attachment: Some(wgpu::RenderPassDepthStencilAttachment {
                view,
                depth_ops: Some(wgpu::Operations {
                    load: wgpu::LoadOp::Clear(0.0),
                    store: wgpu::StoreOp::Store,
                }),
                stencil_ops: None,
            }),
            timestamp_writes: None,
            occlusion_query_set: None,
            multiview_mask: None,
        });
        pass.set_pipeline(&self.pipeline);
        pass.set_bind_group(0, bind, &[]);
        pass.draw(0..3, 0..1);
    }
}

// Single-sample resolve of the prepass' oct-encoded view-space normal target, the one
// input GTAO needs that the prepass does not already produce (screen-space-ao-plan §2).
// MSAA only — at 1x the prepass normal is already single-sample and this is not built.
//
// Built but NOT yet recorded per frame: nothing samples the resolved normal until the GTAO
// pass lands, and adding a fullscreen pass with no consumer would be per-frame GPU cost for
// nothing. `resolve` is called by GTAO when it arrives. Same "present, deliberately unwired"
// shape the compute skin bake uses.
#[test]
fn gtao_blur_is_edge_aware_on_both_depth_and_normal() {
    let src = include_str!("gtao_blur.wgsl");
    let module = naga::front::wgsl::parse_str(src).expect("gtao_blur.wgsl parse");
    naga::valid::Validator::new(
        naga::valid::ValidationFlags::all(),
        naga::valid::Capabilities::all(),
    )
    .validate(&module)
    .expect("gtao_blur.wgsl validate");

    // With no TAA this blur IS the denoise. Both rejection terms are required and it is
    // tempting to drop the normal one as redundant: it is not, because two surfaces meeting
    // at a crease sit at nearly the same depth, so depth alone smears a wall-floor contact
    // shadow flat.
    assert!(
        src.contains("w_depth"),
        "blur must reject across depth discontinuities"
    );
    assert!(
        src.contains("w_normal"),
        "blur must reject across normal discontinuities"
    );

    // Reversed-Z is non-linear, so the depth test has to be relative. An absolute epsilon
    // tuned near the camera rejects nothing at distance, where reversed-Z values crowd.
    assert!(
        src.contains("/ max(max(dq, d_centre), 1e-6)"),
        "depth rejection must be relative, not an absolute epsilon"
    );

    // Sky must not be pulled into a surface's AO, nor filtered itself.
    assert!(
        src.contains("if (d_centre <= 0.0)"),
        "blur must early-out on sky"
    );
}

// SSILVB-001: the sector arithmetic of gtao.wgsl `vb_sector_bits`, mirrored. A thin trunk at
// 3 m in a slice whose normal faces the eye blocks a sliver of the arc; the slab that a WALL
// becomes (front to back covering the side) blocks that whole side. GTAO's single horizon would
// have closed everything above the trunk's top edge.
#[test]
fn ssilvb_thin_occluders_block_only_their_arc() {
    use std::f32::consts::PI;
    fn bits(a0: f32, a1: f32, g: f32) -> u32 {
        let r0 = (a0.min(a1) - g).clamp(-0.5 * PI, 0.5 * PI);
        let r1 = (a0.max(a1) - g).clamp(-0.5 * PI, 0.5 * PI);
        let (x0, x1) = (0.5 + 0.5 * r0.sin(), 0.5 + 0.5 * r1.sin());
        let start = (x0 * 32.0).floor().clamp(0.0, 31.0) as u32;
        let count = ((x1 - x0) * 32.0).ceil().clamp(0.0, 32.0) as u32;
        if count == 0 { 0 } else { (if count < 32 { (1u32 << count) - 1 } else { u32::MAX }) << start }
    }
    // Slice coordinates (v toward the eye, w across); a trunk 2.8 m away, 45 degrees up the arc,
    // slab 0.75 m deep.
    let v = glam::Vec2::new(1.0, 0.0);
    let sp = glam::Vec2::new(2.0, 2.0);
    let back = sp - v * 0.75;
    let ang = |d: glam::Vec2| d.normalize().dot(v).clamp(-1.0, 1.0).acos();
    let thin = bits(ang(sp), ang(back), 0.0);
    assert!(thin.count_ones() <= 6, "thin slab blocked {} of 32 sectors", thin.count_ones());
    assert!(thin.count_ones() >= 1);
    // A wall: the union of slabs along the side, from the horizon up, closes that half.
    let mut wall = 0u32;
    for k in 0..16 {
        let a = 0.5 * PI * k as f32 / 16.0;
        wall |= bits(a, a + 0.15, 0.0);
    }
    assert!(wall.count_ones() >= 16, "a wall left {} sectors open on its side", 32 - wall.count_ones());
    // The shader carries the entry point the pipeline asks for, and no frame term (no TAA here).
    let src = include_str!("gtao.wgsl");
    assert!(src.contains("fn cs_gtao_vb("));
    assert!(!src.contains("frame_index"));
}

#[test]
fn gtao_validates_and_keeps_its_no_taa_constraints() {
    let src = include_str!("gtao.wgsl");
    let module = naga::front::wgsl::parse_str(src).expect("gtao.wgsl parse");
    naga::valid::Validator::new(
        naga::valid::ValidationFlags::all(),
        naga::valid::Capabilities::all(),
    )
    .validate(&module)
    .expect("gtao.wgsl validate");

    // This project runs MSAA and no TAA (plan §0), so the noise has to be resolvable by a
    // spatial blur alone. A frame-varying rotation is the standard GTAO trick and is exactly
    // wrong here: with no history to accumulate into it becomes crawling per-frame noise.
    // Pin the absence, because adding one looks like an improvement.
    //
    // Scan CODE only. Scanning the raw source made this assertion fire on the word "Real-Time"
    // in a paper citation, which is a false positive that teaches you to weaken the test.
    let code: String = src
        .lines()
        .map(|l| l.split("//").next().unwrap_or(""))
        .collect::<Vec<_>>()
        .join("\n");
    for temporal in ["frame_index", "frame_count", "time", "jitter"] {
        assert!(
            !code.contains(temporal),
            "GTAO must stay spatial-only with no TAA to resolve a temporal term (found {temporal})"
        );
    }
    // Sky must be left unoccluded rather than marched: cleared reversed-Z is 0, and
    // integrating horizons against a surface that was never drawn produces garbage.
    assert!(
        src.contains("if (z >= SKY_Z * 0.5)"),
        "GTAO must early-out where nothing was drawn"
    );
    // World-space radius projected per pixel is what makes AO scale-stable.
    assert!(
        src.contains("radius / dist"),
        "GTAO radius must be world-space, projected per pixel"
    );

    // The slice must be weighted by the PROJECTED normal and its angle carried into the
    // integral. Scaling the finished slice by n.v instead is the tempting shortcut, and it
    // silently darkens flat unoccluded ground by cos(view angle) — see the numeric test below.
    assert!(
        src.contains("proj_len * (gtao_arc(hn, gamma) + gtao_arc(hp, gamma))"),
        "GTAO must weight each slice by the projected normal, not by a global n.v"
    );
    assert!(
        !src.contains("n_dot_v"),
        "GTAO must not scale slice visibility by a global n.v factor"
    );
}

#[test]
fn gtao_round_trips_a_view_point_through_depth_and_back() {
    // Full round trip across BOTH shaders: take a known view-space point, push it through the
    // exact path the geometry takes (forward projection -> frame::reverse_z's `z = w - z` ->
    // perspective divide -> depth buffer), linearise it the way gtao_depth_mips.wgsl does, then
    // reconstruct the position the way gtao.wgsl does, and require the original point back.
    //
    // This is the test that was missing when GTAO fed the raw stored depth into an inverse
    // projection. The projection is FORWARD; the reversal happens afterwards in the vertex
    // shader, so the buffer holds `1 - forward_depth`. For an infinite-far forward projection
    // that works out to exactly `near / z`, which is why the linearisation is a divide.
    //
    // Assert on the RECONSTRUCTED POSITION, not on shader text: the wrong version still
    // validates, still runs, and still produces a plausible picture — it just silently puts
    // every sample outside the search radius so no occlusion is ever found.
    let near = 0.0957_f32;
    let (proj_xx, proj_yy) = (1.4286_f32, 1.9048_f32);
    let proj = glam::Mat4::from_cols(
        glam::Vec4::new(proj_xx, 0.0, 0.0, 0.0),
        glam::Vec4::new(0.0, proj_yy, 0.0, 0.0),
        glam::Vec4::new(0.0, 0.0, 1.0, 1.0),
        glam::Vec4::new(0.0, 0.0, -near, 0.0),
    );

    for &z in &[0.5_f32, 2.0, 10.0, 95.0] {
        for &(x, y) in &[(0.0_f32, 0.0_f32), (0.4, -0.3)] {
            let p = glam::Vec3::new(x * z, y * z, z);
            // Vertex path: project, reverse-z, divide.
            let clip = proj * p.extend(1.0);
            let stored = (clip.w - clip.z) / clip.w;
            let ndc = glam::Vec2::new(clip.x / clip.w, clip.y / clip.w);

            // gtao_depth_mips.wgsl cs_linearise.
            let z_lin = near / stored.max(1e-9);
            assert!(
                (z_lin - z).abs() < 1e-3 * z.max(1.0),
                "linearisation must recover view z: sent {z}, stored {stored:.6}, got {z_lin}"
            );

            // gtao.wgsl view_pos.
            let got = glam::Vec3::new(ndc.x / proj_xx, ndc.y / proj_yy, 1.0) * z_lin;
            assert!(
                (got - p).length() < 0.01 * z.max(1.0),
                "reconstruction must recover the original point: sent {p:?}, got {got:?}"
            );
        }
    }

    // And pin both halves in the shaders, since the arithmetic above only proves the maths.
    assert!(
        include_str!("gtao_depth_mips.wgsl").contains("params.proj.x / max(d, 1e-9)"),
        "the mip chain must linearise stored depth as near / d"
    );
    assert!(
        include_str!("gtao.wgsl").contains("* z;"),
        "gtao.wgsl must scale the reconstructed ray by linear z"
    );
}

#[test]
fn gtao_reconstructs_positions_in_the_same_space_the_prepass_normals_are_in() {
    // The single most damaging way to get GTAO wrong, and it is invisible to every other test
    // here: the normal and the position must live in the SAME space. Every prepass writes
    // `frame.view * normal`, i.e. VIEW space. This engine's Frame.inv_view_proj unprojects to
    // CAMERA-RELATIVE WORLD, which differs by the camera rotation, so reaching for the matrix
    // that is already in the frame UBO — the obvious thing to do — silently rotates the normal
    // relative to everything it is dotted against.
    //
    // It does not read as noise, which is why it needs pinning. The error is constant for a given
    // face orientation, so it renders as whole walls in flat black next to whole walls in flat
    // white: structured enough to look like a feature until someone points out that real AO is
    // smooth and lives in the corners.
    for (name, src) in [
        ("shader3d.wgsl", include_str!("shader3d.wgsl")),
        ("gpu_driven.wgsl", include_str!("gpu_driven.wgsl")),
        (
            "../terrain/terrain.wgsl",
            include_str!("../terrain/terrain.wgsl"),
        ),
    ] {
        assert!(
            src.contains("frame.view * vec4<f32>("),
            "{name}'s prepass must write a VIEW-space normal; GTAO's unprojection assumes it"
        );
    }
    let gtao = include_str!("gtao.wgsl");
    // View-space positions reconstructed from linear z and the projection's scale terms.
    assert!(
        gtao.contains("vec3<f32>(ndc.x / params.proj.x, ndc.y / params.proj.y, 1.0) * z"),
        "GTAO must reconstruct VIEW-space positions from linear z, matching the prepass normals"
    );
    assert!(
        !gtao.contains("inv_view_proj"),
        "GTAO must NOT use Frame.inv_view_proj: it yields camera-relative WORLD, not view space"
    );
}

#[test]
fn gtao_resources_are_valid_on_a_real_device() {
    // The naga-only tests above validate the SHADERS. They cannot see whether the resources
    // wgpu is asked to build are legal, and that gap shipped a real bug: AO_FORMAT was R8Unorm,
    // which is not a core storage-texture format, so the AO texture and both bind-group layouts
    // naming it came back invalid. Nothing failed loudly — the breakage surfaced as
    // "TextureView is invalid" on the shared camera bind group, one frame graph away from the
    // cause, and only when the game was launched. Build the real objects here instead.
    let Some((device, queue)) = crate::gfx3d::cull::tests::headless() else {
        return;
    };
    let scope = device.push_error_scope(wgpu::ErrorFilter::Validation);

    // AO_FORMAT must actually be usable as a write-only storage texture, which is the property
    // R8Unorm silently lacked.
    assert!(
        AO_FORMAT
            .guaranteed_format_features(wgpu::Features::empty())
            .allowed_usages
            .contains(wgpu::TextureUsages::STORAGE_BINDING),
        "AO_FORMAT ({AO_FORMAT:?}) must be a core storage-texture format"
    );

    let (w, h) = (64u32, 48u32);
    let depth = device
        .create_texture(&wgpu::TextureDescriptor {
            label: Some("gtao_test_depth"),
            size: wgpu::Extent3d {
                width: w,
                height: h,
                depth_or_array_layers: 1,
            },
            mip_level_count: 1,
            sample_count: 1,
            dimension: wgpu::TextureDimension::D2,
            format: wgpu::TextureFormat::Depth32Float,
            usage: wgpu::TextureUsages::RENDER_ATTACHMENT | wgpu::TextureUsages::TEXTURE_BINDING,
            view_formats: &[],
        })
        .create_view(&wgpu::TextureViewDescriptor::default());
    let normal = device
        .create_texture(&wgpu::TextureDescriptor {
            label: Some("gtao_test_normal"),
            size: wgpu::Extent3d {
                width: w,
                height: h,
                depth_or_array_layers: 1,
            },
            mip_level_count: 1,
            sample_count: 1,
            dimension: wgpu::TextureDimension::D2,
            format: NORMAL_FORMAT,
            usage: wgpu::TextureUsages::RENDER_ATTACHMENT | wgpu::TextureUsages::TEXTURE_BINDING,
            view_formats: &[],
        })
        .create_view(&wgpu::TextureViewDescriptor::default());

    let mut mips = crate::gfx3d::gtao_depth_mips::GtaoDepthMips::new(&device);
    mips.resize(&device, w, h);
    let mut gtao = Gtao::new(&device);
    let mut blur = GtaoBlur::new(&device);
    let ao = gtao.resize(&device, w, h, mips.view().unwrap(), &normal);
    blur.resize(&device, w, h, &depth, &normal, &ao);

    // And record both dispatches, so a bad workgroup size or an unbound resource fails here too.
    gtao.upload(
        &queue,
        &GtaoParams {
            proj: [1.4286, 1.9048, 0.0957, (mips.mips() - 1) as f32],
            screen: [w as f32, h as f32, 1.0 / w as f32, 1.0 / h as f32],
            tuning: [1.5, 1.0, 3.0, 10.0],
            // Scale 1: this harness pins the per-pixel march, which is the reference path the
            // block-replicated one has to agree with on a flat surface.
            limits: [512.0, 1.0, 1.0, 0.0],
        },
    );
    blur.upload(&queue, w, h, 6.0, 24.0, 8.0);
    let mut enc = device.create_command_encoder(&wgpu::CommandEncoderDescriptor { label: None });
    gtao.dispatch(&mut enc, w, h, 1);
    blur.dispatch(&mut enc, w, h);
    queue.submit(std::iter::once(enc.finish()));
    device.poll(wgpu::PollType::wait_indefinitely()).unwrap();

    let err = pollster::block_on(scope.pop());
    assert!(err.is_none(), "GTAO resources failed validation: {err:?}");
}

// Minimal IEEE half -> f32 for reading back an Rgba16Float target. Written out rather than
// pulling in a `half` dependency for one assertion; only finite normals/zero occur here.
#[cfg(test)]
fn f16_to_f32(bits: u16) -> f32 {
    let sign = ((bits >> 15) & 1) as u32;
    let exp = ((bits >> 10) & 0x1f) as u32;
    let frac = (bits & 0x3ff) as u32;
    let out = if exp == 0 {
        // Zero or subnormal; subnormals are far below anything asserted on, so flush to signed 0.
        sign << 31
    } else if exp == 0x1f {
        (sign << 31) | (0xff << 23) | (frac << 13)
    } else {
        (sign << 31) | ((exp + 127 - 15) << 23) | (frac << 13)
    };
    f32::from_bits(out)
}

#[test]
fn gtao_writes_full_visibility_where_nothing_was_drawn() {
    // End-to-end through the real compute pass: dispatch over a depth buffer cleared to the
    // reversed-Z far plane (0 = sky, nothing drawn) and read the AO target back.
    //
    // "It launches without validation errors" is NOT evidence the pass produced anything — a
    // dispatch whose stores never land looks identical from the log. Sky is the one input whose
    // output is exactly known (1.0, fully unoccluded) without authoring a synthetic scene, so it
    // is what pins the write path: uniform, storage binding, workgroup coverage and store.
    let Some((device, queue)) = crate::gfx3d::cull::tests::headless() else {
        return;
    };
    let (w, h) = (64u32, 48u32);
    let extent = wgpu::Extent3d {
        width: w,
        height: h,
        depth_or_array_layers: 1,
    };
    let depth_tex = device.create_texture(&wgpu::TextureDescriptor {
        label: Some("gtao_sky_depth"),
        size: extent,
        mip_level_count: 1,
        sample_count: 1,
        dimension: wgpu::TextureDimension::D2,
        format: wgpu::TextureFormat::Depth32Float,
        usage: wgpu::TextureUsages::RENDER_ATTACHMENT | wgpu::TextureUsages::TEXTURE_BINDING,
        view_formats: &[],
    });
    let depth = depth_tex.create_view(&wgpu::TextureViewDescriptor::default());
    let normal_tex = device.create_texture(&wgpu::TextureDescriptor {
        label: Some("gtao_sky_normal"),
        size: extent,
        mip_level_count: 1,
        sample_count: 1,
        dimension: wgpu::TextureDimension::D2,
        format: NORMAL_FORMAT,
        usage: wgpu::TextureUsages::RENDER_ATTACHMENT | wgpu::TextureUsages::TEXTURE_BINDING,
        view_formats: &[],
    });
    let normal = normal_tex.create_view(&wgpu::TextureViewDescriptor::default());

    let mut mips = crate::gfx3d::gtao_depth_mips::GtaoDepthMips::new(&device);
    mips.resize(&device, w, h);
    let mut gtao = Gtao::new(&device);
    gtao.resize(&device, w, h, mips.view().unwrap(), &normal);
    let mut enc = device.create_command_encoder(&wgpu::CommandEncoderDescriptor { label: None });
    // Clear the depth target to the reversed-Z far plane. No draws: the whole frame is sky.
    drop(enc.begin_render_pass(&wgpu::RenderPassDescriptor {
        label: Some("gtao_sky_clear"),
        color_attachments: &[Some(wgpu::RenderPassColorAttachment {
            view: &normal,
            depth_slice: None,
            resolve_target: None,
            ops: wgpu::Operations {
                load: wgpu::LoadOp::Clear(wgpu::Color::TRANSPARENT),
                store: wgpu::StoreOp::Store,
            },
        })],
        depth_stencil_attachment: Some(wgpu::RenderPassDepthStencilAttachment {
            view: &depth,
            depth_ops: Some(wgpu::Operations {
                load: wgpu::LoadOp::Clear(0.0),
                store: wgpu::StoreOp::Store,
            }),
            stencil_ops: None,
        }),
        timestamp_writes: None,
        occlusion_query_set: None,
        multiview_mask: None,
    }));
    // The chain is the pass' actual input, so build it from the cleared depth first. Full chain
    // (top_mip = every level) so this harness keeps exercising the reduce path even though the
    // shipped GtaoSettings::max_mip is 0 and the runtime build now stops at mip 0.
    mips.build(&device, &queue, &mut enc, &depth, 0.0957, mips.mips());
    // Scale 2 (the shipped default) on purpose: this test reads back EVERY texel, so it is also
    // the check that the block store covers the whole target. A store loop that dropped the last
    // column or row of a block would leave those texels never written, and they would fail the
    // full-visibility assert below rather than passing quietly.
    //
    // The params MUST be uploaded, not left zeroed: limits.z carries the same scale the dispatch
    // grid was sized from, and a zeroed uniform would make the shader walk 1x1 blocks over a grid
    // sized for 2x2 and leave three quarters of the target untouched.
    gtao.upload(
        &queue,
        &GtaoParams {
            proj: [1.4286, 1.9048, 0.0957, (mips.mips() - 1) as f32],
            screen: [w as f32, h as f32, 1.0 / w as f32, 1.0 / h as f32],
            tuning: [1.5, 1.0, 3.0, 10.0],
            limits: [512.0, 1.0, 2.0, 0.0],
        },
    );
    gtao.dispatch(&mut enc, w, h, 2);

    // Copy the AO target out. Rgba16Float = 8 B/texel; the row stride must be 256-aligned.
    let row = (w * 8).div_ceil(256) * 256;
    let readback = device.create_buffer(&wgpu::BufferDescriptor {
        label: Some("gtao_sky_readback"),
        size: (row * h) as u64,
        usage: wgpu::BufferUsages::COPY_DST | wgpu::BufferUsages::MAP_READ,
        mapped_at_creation: false,
    });
    // Read back the GTAO target ITSELF, not the blur's output. Going through the blur made an
    // earlier version of this test vacuous: the blur early-outs on sky and stores 1.0 without
    // consulting its input at all, so it passed with the compute pass contributing nothing.
    enc.copy_texture_to_buffer(
        wgpu::TexelCopyTextureInfo {
            texture: gtao.ao_texture().expect("AO target allocated by resize"),
            mip_level: 0,
            origin: wgpu::Origin3d::ZERO,
            aspect: wgpu::TextureAspect::All,
        },
        wgpu::TexelCopyBufferInfo {
            buffer: &readback,
            layout: wgpu::TexelCopyBufferLayout {
                offset: 0,
                bytes_per_row: Some(row),
                rows_per_image: Some(h),
            },
        },
        extent,
    );
    queue.submit(std::iter::once(enc.finish()));

    let slice = readback.slice(..);
    slice.map_async(wgpu::MapMode::Read, |_| {});
    device.poll(wgpu::PollType::wait_indefinitely()).unwrap();
    let data = slice.get_mapped_range().expect("wgpu: mapped range of a mapped buffer");
    let mut seen = 0usize;
    for y in 0..h as usize {
        for x in 0..w as usize {
            // rgb = bent normal, a = AO; visibility is the last of four f16 lanes.
            let o = y * row as usize + x * 8 + 6;
            let v = f16_to_f32(u16::from_le_bytes([data[o], data[o + 1]]));
            assert!(
                (v - 1.0).abs() < 1e-3,
                "sky pixel ({x},{y}) must be fully unoccluded, got {v}"
            );
            seen += 1;
        }
    }
    assert_eq!(seen, (w * h) as usize, "every pixel must have been written");
    drop(data);
    readback.unmap();
}

// The GTAO slice integral, transcribed from gtao.wgsl's gtao_arc. Kept in Rust so the
// normalisation below is checkable without a GPU.
#[cfg(test)]
fn gtao_arc(h: f32, g: f32) -> f32 {
    0.25 * (g.cos() - (2.0 * h - g).cos() + 2.0 * h * g.sin())
}

#[test]
fn gtao_slice_integral_leaves_unoccluded_surfaces_fully_lit() {
    // An unoccluded surface must come out at AO = 1 whatever angle it is viewed from —
    // otherwise every flat field darkens toward the horizon and the effect reads as fog.
    // That property is NOT per-slice (a single slice can exceed 1); it emerges only from
    // weighting each slice by |projected normal| and integrating from that slice's own gamma.
    // This is what makes the shortcut of scaling by n.v wrong, so measure it rather than
    // asserting on the source alone.
    let slices = 256;
    for tilt_deg in [0.0_f32, 15.0, 30.0, 45.0, 60.0, 75.0] {
        let a = tilt_deg.to_radians();
        // View direction is +z; the normal tilts away from it in the xz plane.
        let (n_x, n_z) = (a.sin(), a.cos());
        let mut visibility = 0.0_f32;
        for s in 0..slices {
            let phi = s as f32 * std::f32::consts::PI / slices as f32;
            // In-plane basis (v, w); the normal has no y component so n.w is n_x * cos(phi).
            let n_v = n_z;
            let n_w = n_x * phi.cos();
            let proj_len = (n_v * n_v + n_w * n_w).sqrt();
            let gamma = n_w.atan2(n_v);
            // Nothing occludes: both horizons sit on the tangent plane after the clamp.
            let hp = gamma + std::f32::consts::FRAC_PI_2;
            let hn = gamma - std::f32::consts::FRAC_PI_2;
            visibility += proj_len * (gtao_arc(hn, gamma) + gtao_arc(hp, gamma));
        }
        visibility /= slices as f32;
        assert!(
            (visibility - 1.0).abs() < 0.01,
            "unoccluded AO at {tilt_deg} deg tilt should be 1.0, got {visibility}"
        );
    }
}

#[test]
fn gtao_slice_integral_darkens_as_horizons_close_in() {
    // The counterpart: with the horizons pulled in toward the view direction (a surface in a
    // pit), visibility must fall monotonically.
    //
    // Deliberately tested at a NON-ZERO gamma. At gamma = 0 the arc integral is symmetric
    // (F(-h) == F(h)), so an implementation that mishandles the negative half is
    // indistinguishable there — a seeded sign error passed a version of this test written at
    // gamma = 0. Everything sign-sensitive about this function lives off-axis.
    let gamma = 0.6_f32;
    let half_open = std::f32::consts::FRAC_PI_2;
    let mut last = f32::INFINITY;
    for closed in [0.0_f32, 0.2, 0.4, 0.6, 0.8] {
        let span = half_open * (1.0 - closed);
        let v = gtao_arc(gamma - span, gamma) + gtao_arc(gamma + span, gamma);
        assert!(
            v < last,
            "visibility must decrease as horizons close (closed={closed}, v={v}, last={last})"
        );
        assert!(v >= 0.0, "visibility must never go negative: {v}");
        last = v;
    }

    // Asymmetry check: the normal leans toward +w (gamma > 0), so most of the cosine lobe sits
    // on that side. Closing the +w horizon must therefore cost MORE visibility than closing the
    // -w horizon by the same angle. This is what actually distinguishes the two half-arcs, and
    // it is exactly what a dropped sign or a swapped h_pos/h_neg destroys.
    let bite = 0.5_f32;
    let full = gtao_arc(gamma - half_open, gamma) + gtao_arc(gamma + half_open, gamma);
    let close_pos = gtao_arc(gamma - half_open, gamma) + gtao_arc(gamma + half_open - bite, gamma);
    let close_neg = gtao_arc(gamma - half_open + bite, gamma) + gtao_arc(gamma + half_open, gamma);
    assert!(
        close_pos < close_neg && close_neg < full,
        "closing the horizon the normal faces must cost more \
         (full={full}, close_pos={close_pos}, close_neg={close_neg})"
    );
}

#[test]
fn normal_resolve_takes_a_single_sample_rather_than_averaging() {
    let src = include_str!("normal_resolve.wgsl");
    let module = naga::front::wgsl::parse_str(src).expect("normal_resolve.wgsl parse");
    naga::valid::Validator::new(
        naga::valid::ValidationFlags::all(),
        naga::valid::Capabilities::all(),
    )
    .validate(&module)
    .expect("normal_resolve.wgsl validate");

    // The reduction is the whole correctness question here. Octahedral codes wrap, so a
    // texel-space average of two samples either side of the fold points nowhere near either
    // normal. Taking sample 0 is what makes this correct-if-coarse; averaging raw texels
    // would be quietly wrong, and looks more principled, so pin it.
    assert!(
        src.contains("textureLoad(src, p, 0)"),
        "normal resolve must select a sample, not blend"
    );
    for wrong in ["+ textureLoad", "* 0.25", "/ f32(sample_count)"] {
        assert!(
            !src.contains(wrong),
            "normal resolve must not average oct-encoded texels (found {wrong})"
        );
    }
}

/// AO march resolution gate. DEFAULT 2 (one march per 2x2 block, denoised back to full
/// resolution) — the owner's call after the full-res march measured as the frame's most
/// resolution-hungry pass. `WGR_GTAO_SCALE=1` restores the per-pixel march for an A/B capture or
/// for anyone who wants it back; the dev panel's AO quality control drives the same value live
/// through `Gfx3d::set_gtao_scale`.
///
/// Logs what it resolved to, like the other WGR_* gates, so a benchmark log says which path ran.
/// DZ-005 — the world-space water ripple's master strength, and its A/B switch.
///
/// Fixed once at renderer construction rather than read per frame, for the same reason
/// `MaterialIsReflective`'s `WGR_ENV_REFLECTION` is: a before/after capture must be two runs
/// of the SAME binary differing in exactly one term, and a value that can drift mid-run (or
/// be re-read after a world load) is not that. `WGR_WATER_RIPPLE=0` restores the pre-DZ-005
/// glassy surface exactly — the shader's whole world-space branch is gated on this being > 0.
/// Fraction of the draw distance at which distance fog reaches FULL, matching
/// `Engine::SkySettings::fogFarClose`. See the note where it is used for why the two must agree.
const FOG_FAR_CLOSE_DEFAULT: f32 = 0.85;

/// `WGR_FOG_CLOSE=<0.3..1.0>` -- startup override, for the same reason the sky ones exist:
/// `--benchmark` and `--test-type screenshot` run `--no-dev`, so the Sky tab is unreachable and
/// the control could not otherwise be captured or ablated at all.
fn fog_far_close_from_env() -> Option<f32> {
    let v = std::env::var("WGR_FOG_CLOSE")
        .ok()?
        .trim()
        .parse::<f32>()
        .ok()?
        .clamp(0.3, 1.0);
    eprintln!("[wgr] fog: far closure {} from WGR_FOG_CLOSE", v);
    Some(v)
}

fn water_ripple_strength_from_env() -> f32 {
    let strength = std::env::var("WGR_WATER_RIPPLE")
        .ok()
        .and_then(|v| v.parse::<f32>().ok())
        .unwrap_or(1.0)
        .clamp(0.0, 8.0);
    eprintln!("[wgr] water ripple strength: {strength} from WGR_WATER_RIPPLE (0 = glassy)");
    strength
}

/// How much of the normal map's own angular deviation the DIRECTIONAL SKY AMBIENT keeps, in
/// [0,1] — published to the shader in `frame.gtao.w` and consumed by `shading::shade`.
///
/// 1 (the default) rotates the bent/interior sky-ambient direction by the same rotation the
/// normal map applied to this pixel, so a normal-mapped surface has relief in its ambient term.
/// **0 restores the pre-fix look exactly**: the shader skips the branch and samples along the
/// unmodified steer, which is what shipped before this knob existed. That is the A/B arm.
///
/// Read through `env_f32`, which caches per name, so the value is fixed for the run — an A/B
/// must be two runs of the same binary differing in exactly one term.
/// PERF-SHADOW-CULL-SKIP: skip the GPU cull of kept far cascades (WGR_SHADOW_CULL_SKIP=0 = cull all).
pub(crate) fn shadow_cull_skip() -> bool {
    static V: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    *V.get_or_init(|| std::env::var("WGR_SHADOW_CULL_SKIP").map(|v| v.trim() != "0").unwrap_or(true))
}

/// PREPASS-OCCL: the prepass cull tests last frame's Hi-Z (WGR_PREPASS_OCCLUSION=1 = on; default OFF so the default look stays the trunk's, owner 2026-11-14).
/// Grove forest 2026-11-09 (default cluster PX): prepass 59.5 -> 15.8 M triangles, GPU 66 -> 47 ms.
pub(crate) fn prepass_occlusion() -> bool {
    static V: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    *V.get_or_init(|| std::env::var("WGR_PREPASS_OCCLUSION").map(|v| v.trim() == "1").unwrap_or(false))
}

/// PERF-R3: the shadow-caster loop's state tracking (WGR_SHADOW_STATE_TRACK=0 = re-set every bucket).
pub(crate) fn shadow_state_track() -> bool {
    static V: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    *V.get_or_init(|| std::env::var("WGR_SHADOW_STATE_TRACK").map(|v| v.trim() != "0").unwrap_or(true))
}

pub(crate) fn ambient_normal_mapped() -> f32 {
    env_f32("WGR_AMBIENT_NORMAL_MAPPED", 1.0).clamp(0.0, 1.0)
}

/// The one-line announcement of the above, for the GAME log. Not `eprintln!`: the launcher
/// discards stderr, so a lever announced only there cannot be proven to have fired from a
/// captured run — the same lesson the grass card-spacing knob paid for.
pub(crate) fn ambient_normal_mapped_log_line() -> String {
    let w = ambient_normal_mapped();
    format!(
        "wgpu ambient normal-mapping: {w:.2} (WGR_AMBIENT_NORMAL_MAPPED) — {}",
        if w <= 0.0 {
            "OFF, sky ambient samples the bent/interior steer only (pre-fix look)"
        } else {
            "sky irradiance is sampled along the normal-mapped direction, so ambient-dominated \
             surfaces (dawn/dusk/overcast/shadow/interior) keep their relief"
        }
    )
}

/// Exponent on the normal map's half-space micro-occlusion of the AMBIENT term — published in
/// `frame.relief.x` and consumed by `frame::normal_map_cavity` (objects and terrain).
///
/// **0 is off and is bit-identical to the pre-fix look** (the shader returns 1.0 before touching
/// anything), so it is the A/B arm. 1 is the provable half-space value `(1 + cos t)/2`; the
/// default of **2** is the argued one: the half-space result counts a SINGLE occluding plane, and
/// a real micro-surface occludes itself from every side, so 1 is a lower bound rather than an
/// estimate. Squaring it is the cheapest honest way to say "more than one occluder" and it keeps
/// the mean cost small — for a typical `_nohq` (mean deviation ~20 degrees) the mean ambient loses
/// ~6%, i.e. about 2 levels at the measured dawn wall level of 38.8, while a 45-degree facet loses
/// 27%. The complaint being answered is about CONTRAST, so the term is shaped to spend its budget
/// on the steep pixels and almost nothing on the flat ones.
///
/// Values above ~4 read as a painted-on dirt map: the surface stops looking lit and starts looking
/// textured with shadow. Not clamped to that, because judging it is the owner's job, but the log
/// line says what was asked for.
pub(crate) fn normal_cavity() -> f32 {
    env_f32("WGR_NORMAL_CAVITY", 2.0).clamp(0.0, 8.0)
}

/// Gain on the grazing-angle SKY SPECULAR — published in `frame.relief.y`, consumed by
/// `frame::sky_specular_split` on the object paths only (terrain has no gloss to drive it).
///
/// 1 (the default) is the physical term: a Fresnel-weighted mirror-direction sky lookup, with the
/// diffuse sky scaled by exactly the weight the specular took, so the ambient is REALLOCATED and
/// never increased. That is why the default is 1 rather than something timid — the standing
/// complaint that sunlit walls blow out cannot be caused by a term that conserves energy by
/// construction. 0 skips it and is bit-identical to the pre-fix look.
pub(crate) fn sky_specular() -> f32 {
    env_f32("WGR_SKY_SPECULAR", 1.0).clamp(0.0, 1.0)
}

/// The one-line announcement of both, for the GAME log — same reasoning as
/// `ambient_normal_mapped_log_line`: the launcher discards stderr, so a lever announced only
/// there cannot be matched to a captured dawn screenshot.
/// RFG-050: set when the skin bake had to be skipped because the shared vertex pool
/// outgrew `max_storage_buffer_binding_size`. Reported from `lib.rs` rather than
/// logged here, which is this module's convention -- it has no logger of its own.
/// The skin bake's pool window step (vertices) and the pool vertex size (WgrMeshVertex, 17 words).
const SKIN_WINDOW_VERTS: u32 = 64;
const SKIN_VERT_BYTES: u64 = 68;

pub(crate) static SKIN_BAKE_OVER_LIMIT: std::sync::atomic::AtomicU64 =
    std::sync::atomic::AtomicU64::new(0);

/// The one-shot line for it, or None while the pool fits.
pub(crate) fn skin_bake_over_limit_log_line() -> Option<String> {
    let size = SKIN_BAKE_OVER_LIMIT.swap(0, std::sync::atomic::Ordering::Relaxed);
    if size == 0 {
        return None;
    }
    Some(format!(
        "skin bake disabled: the shared vertex pool is {} bytes and a bind group entry          cannot exceed max_storage_buffer_binding_size. Characters lose GPU skinning          until the resident mesh set shrinks.",
        size
    ))
}

/// RFG-078: the largest `StorageArray::ensure` request seen since the last report,
/// with its label. Reported from lib.rs; this module has no logger.
static STORAGE_ARRAY_MAX: std::sync::Mutex<Option<(&'static str, u64)>> = std::sync::Mutex::new(None);
pub(crate) fn storage_array_note(label: &'static str, bytes: u64) {
    if let Ok(mut g) = STORAGE_ARRAY_MAX.lock() {
        if g.map(|(_, b)| bytes > b).unwrap_or(true) {
            *g = Some((label, bytes));
        }
    }
}
pub(crate) fn storage_array_log_line() -> Option<String> {
    let taken = STORAGE_ARRAY_MAX.lock().ok().and_then(|mut g| g.take());
    taken.map(|(label, bytes)| format!("storage array grew: {} to {:.1} MB", label, bytes as f64 / 1048576.0))
}

pub(crate) fn normal_relief_log_line() -> String {
    let cav = normal_cavity();
    let spec = sky_specular();
    format!(
        "wgpu normal relief: cavity {cav:.2} (WGR_NORMAL_CAVITY), sky specular {spec:.2} \
         (WGR_SKY_SPECULAR) — {}",
        match (cav > 0.0, spec > 0.0) {
            (false, false) =>
                "BOTH OFF, ambient carries no per-pixel normal detail beyond the SH steer \
                 (pre-fix look)",
            (true, false) => "cavity only: crevices darken under ambient, no sky specular",
            (false, true) => "sky specular only: grazing/glossy relief, no cavity darkening",
            (true, true) =>
                "the normal map occludes its own ambient and reflects the sky at grazing angles; \
                 both multiply/reallocate, neither adds energy",
        }
    )
}

// RFG-124: the GTAO thickness fade used to scale a receding sample's horizon cosine toward 0
// (a horizon 90 degrees off the view ray) instead of toward the hemisphere's low horizon, so an
// occluder far outside the radius still occluded. WGR_GTAO_FADE_LEGACY=1 restores it.
/// SSILVB-001: `WGR_SSILVB=1` (default off) runs GTAO as the visibility-bitmask formulation
/// (gtao.wgsl `cs_gtao_vb`): every depth sample is a slab of finite thickness, so thin trunks
/// and leaves block only the arc they cover. Returns (radius m, slab thickness m), from
/// `WGR_SSILVB_RADIUS` (4.0: a forest interior needs more reach than GTAO's 2 m, and the bitmask
/// can afford it without over-darkening) and `WGR_SSILVB_THICKNESS` (0.75). `WGR_SSILVB_AFTER_S`
/// keeps it off for the first <s> seconds -- the in-launch A/B for look captures.
pub(crate) fn ssilvb_now() -> Option<(f32, f32)> {
    static CFG: std::sync::OnceLock<Option<(f32, f32, Option<(std::time::Instant, f32)>)>> = std::sync::OnceLock::new();
    let cfg = CFG.get_or_init(|| {
        if std::env::var("WGR_SSILVB").as_deref() != Ok("1") {
            return None;
        }
        let f = |n: &str, d: f32| {
            std::env::var(n).ok().and_then(|v| v.trim().parse::<f32>().ok()).filter(|v| v.is_finite() && *v > 0.0).unwrap_or(d)
        };
        let r = f("WGR_SSILVB_RADIUS", 4.0).clamp(0.25, 16.0);
        let t = f("WGR_SSILVB_THICKNESS", 0.75).clamp(0.05, 8.0);
        let after = std::env::var("WGR_SSILVB_AFTER_S").ok().and_then(|v| v.trim().parse::<f32>().ok())
            .filter(|v| v.is_finite() && *v > 0.0).map(|s| (std::time::Instant::now(), s));
        eprintln!("[wgr] SSILVB-001 visibility-bitmask AO: on, radius {r} m, slab {t} m");
        Some((r, t, after))
    });
    let (r, t, after) = (*cfg)?;
    if let Some((t0, s)) = after {
        if t0.elapsed().as_secs_f32() < s {
            return None;
        }
    }
    // `WGR_SSILVB_TOGGLE_S=<p>`: on in the odd <p>-second windows of the WALL CLOCK, off in the
    // even ones. GTAO keeps no history, so the switch is exact on the next frame: a one-launch
    // A/B where a screenshot's file time says which arm it is (transitions logged with unix ms).
    static TOGGLE: std::sync::OnceLock<Option<f64>> = std::sync::OnceLock::new();
    let toggle = *TOGGLE.get_or_init(|| {
        std::env::var("WGR_SSILVB_TOGGLE_S").ok().and_then(|v| v.trim().parse::<f64>().ok()).filter(|v| v.is_finite() && *v > 0.0)
    });
    if let Some(p) = toggle {
        let now = std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).map(|d| d.as_secs_f64()).unwrap_or(0.0);
        let on = ((now / p).floor() as i64) % 2 == 1;
        static LAST: std::sync::atomic::AtomicI8 = std::sync::atomic::AtomicI8::new(-1);
        if LAST.swap(on as i8, std::sync::atomic::Ordering::Relaxed) != on as i8 {
            eprintln!("[wgr] SSILVB-001 toggle: {} at unix_ms {}", if on { "ON" } else { "OFF" }, (now * 1000.0) as u64);
        }
        if !on {
            return None;
        }
    }
    Some((r, t))
}

fn gtao_fade_legacy() -> bool {
    static LEGACY: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    *LEGACY.get_or_init(|| std::env::var("WGR_GTAO_FADE_LEGACY").as_deref() == Ok("1"))
}

/// WGR_GTAO=0 hard-disables screen-space AO (see `Gfx3d::gtao_force_off`). Read once at renderer
/// construction so an A/B is two runs of the same binary differing in exactly one term.
fn gtao_force_off_from_env() -> bool {
    let off = std::env::var("WGR_GTAO").map(|v| v == "0").unwrap_or(false);
    if off {
        eprintln!(
            "[wgr] gtao: FORCED OFF by WGR_GTAO=0 (the ambient AO term stays 1.0 everywhere)"
        );
    }
    off
}

/// REN-SKY-003: the interior sky-visibility maps are cached per layer and re-rendered only when
/// the snapped view or the retained instance set changed, one layer per frame. Default ON;
/// WGR_INTERIOR_SKY_CACHE=0 redraws all five layers every frame (the pre-cache behaviour).
pub(crate) fn interior_sky_cache() -> bool {
    static V: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    *V.get_or_init(|| {
        let on = std::env::var("WGR_INTERIOR_SKY_CACHE").map(|v| v.trim() != "0").unwrap_or(true);
        eprintln!(
            "[wgr] interior sky cache: {} (WGR_INTERIOR_SKY_CACHE)",
            if on { "on, at most one layer per frame" } else { "OFF, all layers every frame" }
        );
        on
    })
}

/// GROVE-PERF sky box: a cached interior-sky layer is invalidated only by a retained-content
/// change whose cull sphere can reach that layer's box (the four side planes the sky cull itself
/// tests), not by every change on the map. Exact: a row outside the planes is culled from the
/// layer before and after the change. Default ON; WGR_SKY_CACHE_BOX=0 = the global-epoch rule.
/// Only with interior publications off (their witness keys on the global epoch).
pub(crate) fn sky_cache_box() -> bool {
    static V: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    *V.get_or_init(|| {
        let on = std::env::var("WGR_SKY_CACHE_BOX").map(|v| v.trim() != "0").unwrap_or(true);
        eprintln!("[wgr] interior sky cache box invalidation: {} (WGR_SKY_CACHE_BOX)", if on { "on" } else { "OFF, global epoch" });
        on
    })
}

/// GROVE-INVISIBLE 1b: how far (metres, per axis) the camera may move before the interior-sky views are
/// rebuilt from its new position. WGR_SKY_CAM_STICKY_MM, default 1 mm (a sky texel is 6 cm); 0 = every frame.
fn sky_cam_sticky_m() -> f32 {
    static V: std::sync::OnceLock<f32> = std::sync::OnceLock::new();
    *V.get_or_init(|| {
        let mm = std::env::var("WGR_SKY_CAM_STICKY_MM").ok().and_then(|v| v.trim().parse::<f32>().ok())
            .unwrap_or(1.0).clamp(0.0, 10.0);
        eprintln!("[wgr] interior sky camera stickiness: {mm} mm (WGR_SKY_CAM_STICKY_MM, 0 = off)");
        mm * 1.0e-3
    })
}

/// WGR_SKY_CACHE_DIAG=1: once a second, why interior-sky layers were redrawn.
fn sky_cache_diag() -> bool {
    static V: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    *V.get_or_init(|| std::env::var("WGR_SKY_CACHE_DIAG").map(|v| v.trim() == "1").unwrap_or(false))
}

/// Whether a world sphere can pass the sky cull's frustum test for `view` (absolute view_proj).
/// Same planes as cull::params_from_shadow_cascade (the ortho near plane is a no-op there), with a
/// margin for the camera-relative f32 arithmetic on the GPU side.
fn sky_layer_reaches(view: &SkyVisView, center: glam::Vec3, radius: f32) -> bool {
    let r = radius * 1.01 + 0.5;
    !cull::frustum_planes(view.view_proj).iter().any(|p| {
        glam::Vec3::new(p[0], p[1], p[2]).dot(center) + p[3] < -r
    })
}

#[test]
fn sky_layer_box_reaches_near_rows_not_far_ones() {
    let cam = glam::Vec3::new(5000.3, 40.0, 6000.7);
    let s = SkyVisSettings::default();
    for v in sky_vis::build_views(cam, &s) {
        assert!(sky_layer_reaches(&v, cam, 1.0), "the camera's own spot is in every layer");
        assert!(!sky_layer_reaches(&v, cam + glam::Vec3::new(3000.0, 0.0, 3000.0), 10.0),
            "a tree 4 km away on the ground cannot reach a layer around the camera");
    }
}

// A cached layer is useful for lighting but cannot answer a new COUNT request.
pub(crate) fn sky0_count_pass_ready(active: bool, refresh: &[usize], draw_closed: bool) -> bool {
    active && refresh.contains(&0) && draw_closed
}

fn local_shadow_refresh_needed(stale: bool, unpublished: bool) -> bool {
    stale || unpublished
}

#[test]
fn unpublished_local_tile_retries_without_refreshing_other_cached_tiles() {
    assert!(local_shadow_refresh_needed(false, true));
    assert!(!local_shadow_refresh_needed(false, false));
    assert!(local_shadow_refresh_needed(true, false));
}

fn interior_sky_refresh_needed(cache_stale: bool, unpublished: bool) -> bool {
    cache_stale || unpublished
}

fn same_sky_view(a: SkyVisView, b: SkyVisView) -> bool {
    a.view_proj.to_cols_array().map(f32::to_bits) == b.view_proj.to_cols_array().map(f32::to_bits) &&
        a.kernel_uv.to_bits() == b.kernel_uv.to_bits() && a.bias_ndc.to_bits() == b.bias_ndc.to_bits()
}

#[test]
fn unpublished_direction_retries_without_refreshing_other_cached_directions() {
    let unpublished = [false, false, true, false, false];
    assert!(!interior_sky_refresh_needed(false, unpublished[1]));
    assert!(interior_sky_refresh_needed(false, unpublished[2]));
    assert!(!interior_sky_refresh_needed(false, unpublished[3]));
    assert!(interior_sky_refresh_needed(true, false));
}

#[test]
fn sky_publication_view_identity_includes_sampling_constants() {
    let settings = SkyVisSettings::default();
    let a = sky_vis::build_views(glam::Vec3::ZERO, &settings)[2];
    let mut b = a;
    assert!(same_sky_view(a, b));
    b.kernel_uv = f32::from_bits(b.kernel_uv.to_bits() ^ 1);
    assert!(!same_sky_view(a, b));
    b = a;
    b.bias_ndc = f32::from_bits(b.bias_ndc.to_bits() ^ 1);
    assert!(!same_sky_view(a, b));
    b = a;
    b.view_proj.x_axis.x = f32::from_bits(b.view_proj.x_axis.x.to_bits() ^ 1);
    assert!(!same_sky_view(a, b));
}

/// LGT-026: local-light shadow views are cached per view and re-rendered only when something
/// that can change their contents changes. Default ON; WGR_LOCAL_SHADOW_CACHE=0 redraws every
/// view every frame (the pre-cache behaviour, and the A/B arm every measurement here is against).
/// The engine can force the same thing per frame through `WgrShadowPass::local_flags` -- that is
/// the dev-tools switch, so a suspected stale tile can be ruled in or out without a restart.
pub(crate) fn local_shadow_cache_env() -> bool {
    static V: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    *V.get_or_init(|| {
        let on = std::env::var("WGR_LOCAL_SHADOW_CACHE")
            .map(|v| v.trim() != "0")
            .unwrap_or(true);
        eprintln!(
            "[wgr] local shadow cache: {} (WGR_LOCAL_SHADOW_CACHE)",
            if on { "on" } else { "OFF, every view every frame" }
        );
        on
    })
}

/// Bit 0 of `WgrShadowPass::local_flags`: the engine's own cache switch (the Lighting tab).
const LOCAL_FLAG_CACHE: u32 = 1 << 0;
/// Bit 1: re-render every local view THIS frame, whatever the keys say. The switch that makes a
/// stale tile a one-keypress question rather than an investigation.
const LOCAL_FLAG_FORCE_REFRESH: u32 = 1 << 1;

/// A 64-bit FNV-1a over the pieces of a local view's key. Not cryptographic and does not need to
/// be: a collision costs one frame of a stale tile, and every input is quantised first so that
/// float jitter cannot produce a spurious MISS -- which is the failure that matters, because a
/// key that never matches is a cache that never caches and reports itself as working.
#[inline]
fn key_mix(h: u64, v: u64) -> u64 {
    (h ^ v).wrapping_mul(0x0000_0100_0000_01B3)
}

/// Quantise a world-space metre to centimetres. `abs = rel + cam_pos` is reconstructed in f32 at
/// world coordinates in the thousands, where one ulp is around half a millimetre, so the low bits
/// of an absolute position move whenever the CAMERA moves even though the object did not. A
/// centimetre grid is below anything a shadow map at these texel densities can resolve.
#[inline]
fn key_pos_cm(v: f32) -> u64 {
    ((v * 100.0).round() as i64) as u64
}

fn gtao_scale_from_env() -> u32 {
    let scale = std::env::var("WGR_GTAO_SCALE")
        .ok()
        .and_then(|v| v.parse::<u32>().ok())
        .unwrap_or(2)
        .clamp(1, 2);
    eprintln!(
        "[wgr] gtao march scale: {scale} ({}) from WGR_GTAO_SCALE",
        if scale == 1 {
            "one march per pixel"
        } else {
            "one march per 2x2 block, bilateral-upsampled by the denoise"
        }
    );
    scale
}

#[repr(C)]
#[derive(Clone, Copy, bytemuck::Pod, bytemuck::Zeroable)]
pub(crate) struct GtaoParams {
    // x = proj[0][0], y = proj[1][1], z = near plane, w = highest mip index in the depth chain.
    // No inverse-projection matrix: the chain stores LINEAR view z, so a view position is
    // (ndc/proj_scale, 1) * z. See gtao.wgsl.
    pub proj: [f32; 4],
    // xy = size in px, zw = 1/size.
    pub screen: [f32; 4],
    // x = world radius (m), y = strength, z = slices, w = steps per slice.
    pub tuning: [f32; 4],
    // x = max screen radius (px, a sanity bound), y = thickness falloff, z = AO scale
    // (screen pixels per marched sample, 1 or 2 — see cs_gtao), w unused.
    pub limits: [f32; 4],
}

const _: () = assert!(std::mem::size_of::<GtaoParams>() == 64);

// GTAO compute pass (screen-space-ao-plan section 3). Owns its AO target and its own
// uniform rather than riding the frame group: that group is shared by every 3D pipeline,
// so extending it is the LAST step of this feature, not the first — a layout change with
// nothing bound fails validation in every pass at once.
//
// Built but not dispatched yet; the bilateral blur and the ambient consumers come next.
pub(crate) struct Gtao {
    pipeline: wgpu::ComputePipeline,
    /// SSILVB-001: the visibility-bitmask variant (gtao.wgsl `cs_gtao_vb`), used while
    /// `ssilvb_now()` says so. Same layout, same target.
    pipeline_vb: wgpu::ComputePipeline,
    layout: wgpu::BindGroupLayout,
    params: wgpu::Buffer,
    // The texture as well as its view: a view alone keeps it alive, but the texture handle is
    // what a copy_texture_to_buffer needs, which is how the AO buffer gets read back and checked.
    tex: Option<wgpu::Texture>,
    view: Option<wgpu::TextureView>,
    bind: Option<wgpu::BindGroup>,
}

impl Gtao {
    pub(crate) fn new(device: &wgpu::Device) -> Self {
        let module = device.create_shader_module(wgpu::ShaderModuleDescriptor {
            label: Some("wgr_gtao"),
            source: wgpu::ShaderSource::Wgsl(include_str!("gtao.wgsl").into()),
        });
        let layout = device.create_bind_group_layout(&wgpu::BindGroupLayoutDescriptor {
            label: Some("wgr_gtao_layout"),
            entries: &[
                // The linear-view-Z mip chain, not the depth target: GTAO marches it by mip.
                wgpu::BindGroupLayoutEntry {
                    binding: 0,
                    visibility: wgpu::ShaderStages::COMPUTE,
                    ty: wgpu::BindingType::Texture {
                        sample_type: wgpu::TextureSampleType::Float { filterable: false },
                        view_dimension: wgpu::TextureViewDimension::D2,
                        multisampled: false,
                    },
                    count: None,
                },
                wgpu::BindGroupLayoutEntry {
                    binding: 1,
                    visibility: wgpu::ShaderStages::COMPUTE,
                    // Non-filterable on purpose: the shader textureLoads exact texels.
                    // Oct-encoded normals must never be bilinearly sampled — interpolating
                    // across the octahedral fold gives a direction near neither neighbour.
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
                    ty: wgpu::BindingType::Buffer {
                        ty: wgpu::BufferBindingType::Uniform,
                        has_dynamic_offset: false,
                        min_binding_size: None,
                    },
                    count: None,
                },
                wgpu::BindGroupLayoutEntry {
                    binding: 3,
                    visibility: wgpu::ShaderStages::COMPUTE,
                    ty: wgpu::BindingType::StorageTexture {
                        access: wgpu::StorageTextureAccess::WriteOnly,
                        format: AO_FORMAT,
                        view_dimension: wgpu::TextureViewDimension::D2,
                    },
                    count: None,
                },
            ],
        });
        let pl = device.create_pipeline_layout(&wgpu::PipelineLayoutDescriptor {
            label: Some("wgr_gtao_pipeline_layout"),
            bind_group_layouts: &[Some(&layout)],
            immediate_size: 0,
        });
        let pipeline = device.create_compute_pipeline(&wgpu::ComputePipelineDescriptor {
            label: Some("wgr_gtao_pipeline"),
            layout: Some(&pl),
            module: &module,
            entry_point: Some("cs_gtao"),
            compilation_options: Default::default(),
            cache: crate::pipeline_cache::get(&device),
        });
        let pipeline_vb = device.create_compute_pipeline(&wgpu::ComputePipelineDescriptor {
            label: Some("wgr_gtao_vb_pipeline"),
            layout: Some(&pl),
            module: &module,
            entry_point: Some("cs_gtao_vb"),
            compilation_options: Default::default(),
            cache: crate::pipeline_cache::get(&device),
        });
        let params = device.create_buffer(&wgpu::BufferDescriptor {
            label: Some("wgr_gtao_params"),
            size: std::mem::size_of::<GtaoParams>() as u64,
            usage: wgpu::BufferUsages::UNIFORM | wgpu::BufferUsages::COPY_DST,
            mapped_at_creation: false,
        });
        Self {
            pipeline,
            pipeline_vb,
            layout,
            params,
            tex: None,
            view: None,
            bind: None,
        }
    }

    // (Re)allocate the AO target and bind the prepass inputs. `normal` must be the
    // SINGLE-SAMPLE normal — normal_sample_view() under MSAA, normal_view() at 1x.
    pub(crate) fn resize(
        &mut self,
        device: &wgpu::Device,
        w: u32,
        h: u32,
        depth: &wgpu::TextureView,
        normal: &wgpu::TextureView,
    ) -> wgpu::TextureView {
        let tex = device.create_texture(&wgpu::TextureDescriptor {
            label: Some("wgr_gtao_ao"),
            size: wgpu::Extent3d {
                width: w,
                height: h,
                depth_or_array_layers: 1,
            },
            mip_level_count: 1,
            sample_count: 1,
            dimension: wgpu::TextureDimension::D2,
            format: AO_FORMAT,
            // COPY_SRC so the finished AO buffer can be read back — both by the test that pins
            // the pass actually writes, and by any future frame dump. Costs nothing otherwise.
            usage: wgpu::TextureUsages::STORAGE_BINDING
                | wgpu::TextureUsages::TEXTURE_BINDING
                | wgpu::TextureUsages::COPY_SRC,
            view_formats: &[],
        });
        let view = tex.create_view(&wgpu::TextureViewDescriptor::default());
        self.tex = Some(tex);
        self.bind = Some(device.create_bind_group(&wgpu::BindGroupDescriptor {
            label: Some("wgr_gtao_bind"),
            layout: &self.layout,
            entries: &[
                wgpu::BindGroupEntry {
                    binding: 0,
                    resource: wgpu::BindingResource::TextureView(depth),
                },
                wgpu::BindGroupEntry {
                    binding: 1,
                    resource: wgpu::BindingResource::TextureView(normal),
                },
                wgpu::BindGroupEntry {
                    binding: 2,
                    resource: self.params.as_entire_binding(),
                },
                wgpu::BindGroupEntry {
                    binding: 3,
                    resource: wgpu::BindingResource::TextureView(&view),
                },
            ],
        }));
        self.view = Some(view.clone());
        view
    }

    pub(crate) fn upload(&self, queue: &wgpu::Queue, params: &GtaoParams) {
        queue.write_buffer(&self.params, 0, bytemuck::bytes_of(params));
    }

    // `scale` = screen pixels per marched sample; MUST equal GtaoParams.limits.z, because the
    // shader indexes blocks and this sizes the grid of blocks. Passing them separately is the
    // one way they can disagree, so the caller derives both from the same value.
    pub(crate) fn dispatch(&self, encoder: &mut wgpu::CommandEncoder, w: u32, h: u32, scale: u32) {
        let Some(bind) = self.bind.as_ref() else {
            return;
        };
        let scale = scale.max(1);
        encoder.push_debug_group("wgr_gtao");
        let mut pass = encoder.begin_compute_pass(&wgpu::ComputePassDescriptor {
            label: Some("wgr_gtao"),
            timestamp_writes: None,
        });
        pass.set_pipeline(if ssilvb_now().is_some() { &self.pipeline_vb } else { &self.pipeline });
        pass.set_bind_group(0, bind, &[]);
        // One invocation per scale x scale BLOCK. Workgroup is 8x8; round up so edge blocks are
        // covered (the shader bounds-checks every store).
        pass.dispatch_workgroups(
            w.div_ceil(scale).div_ceil(8),
            h.div_ceil(scale).div_ceil(8),
            1,
        );
        drop(pass);
        encoder.pop_debug_group();
    }

    pub(crate) fn ao_view(&self) -> Option<&wgpu::TextureView> {
        self.view.as_ref()
    }

    #[cfg(test)]
    pub(crate) fn ao_texture(&self) -> Option<&wgpu::Texture> {
        self.tex.as_ref()
    }
}

#[repr(C)]
#[derive(Clone, Copy, bytemuck::Pod, bytemuck::Zeroable)]
pub(crate) struct GtaoBlurParams {
    // xy = size in px, zw = 1/size.
    pub screen: [f32; 4],
    // x = axis (0 = horizontal, 1 = vertical), y = radius in taps,
    // z = depth rejection scale, w = normal rejection power.
    pub tuning: [f32; 4],
}

const _: () = assert!(std::mem::size_of::<GtaoBlurParams>() == 32);

// Separable bilateral denoise over the GTAO output. Two dispatches: AO -> scratch
// (horizontal), scratch -> AO (vertical), so the result lands back in the texture the
// ambient term will sample and no consumer needs to know a scratch buffer exists.
//
// Two uniform buffers rather than one rewritten between dispatches: the axis differs per
// pass, and both dispatches are recorded into the same encoder before anything is
// submitted, so a single buffer would have both passes read whichever value was written
// last. That is a genuinely nasty bug — it would look like the blur simply being weak.
pub(crate) struct GtaoBlur {
    pipeline: wgpu::ComputePipeline,
    layout: wgpu::BindGroupLayout,
    params_h: wgpu::Buffer,
    params_v: wgpu::Buffer,
    scratch: Option<wgpu::TextureView>,
    bind_h: Option<wgpu::BindGroup>,
    bind_v: Option<wgpu::BindGroup>,
}

impl GtaoBlur {
    pub(crate) fn new(device: &wgpu::Device) -> Self {
        let module = device.create_shader_module(wgpu::ShaderModuleDescriptor {
            label: Some("wgr_gtao_blur"),
            source: wgpu::ShaderSource::Wgsl(include_str!("gtao_blur.wgsl").into()),
        });
        let tex = |binding: u32, sample_type: wgpu::TextureSampleType| wgpu::BindGroupLayoutEntry {
            binding,
            visibility: wgpu::ShaderStages::COMPUTE,
            ty: wgpu::BindingType::Texture {
                sample_type,
                view_dimension: wgpu::TextureViewDimension::D2,
                multisampled: false,
            },
            count: None,
        };
        let layout = device.create_bind_group_layout(&wgpu::BindGroupLayoutDescriptor {
            label: Some("wgr_gtao_blur_layout"),
            entries: &[
                tex(0, wgpu::TextureSampleType::Depth),
                // Non-filterable for the same reason as the GTAO pass: oct-encoded normals
                // must be loaded, never interpolated across the octahedral fold.
                tex(1, wgpu::TextureSampleType::Float { filterable: false }),
                tex(2, wgpu::TextureSampleType::Float { filterable: false }),
                wgpu::BindGroupLayoutEntry {
                    binding: 3,
                    visibility: wgpu::ShaderStages::COMPUTE,
                    ty: wgpu::BindingType::Buffer {
                        ty: wgpu::BufferBindingType::Uniform,
                        has_dynamic_offset: false,
                        min_binding_size: None,
                    },
                    count: None,
                },
                wgpu::BindGroupLayoutEntry {
                    binding: 4,
                    visibility: wgpu::ShaderStages::COMPUTE,
                    ty: wgpu::BindingType::StorageTexture {
                        access: wgpu::StorageTextureAccess::WriteOnly,
                        format: AO_FORMAT,
                        view_dimension: wgpu::TextureViewDimension::D2,
                    },
                    count: None,
                },
            ],
        });
        let pl = device.create_pipeline_layout(&wgpu::PipelineLayoutDescriptor {
            label: Some("wgr_gtao_blur_pipeline_layout"),
            bind_group_layouts: &[Some(&layout)],
            immediate_size: 0,
        });
        let pipeline = device.create_compute_pipeline(&wgpu::ComputePipelineDescriptor {
            label: Some("wgr_gtao_blur_pipeline"),
            layout: Some(&pl),
            module: &module,
            entry_point: Some("cs_gtao_blur"),
            compilation_options: Default::default(),
            cache: crate::pipeline_cache::get(&device),
        });
        let mk_buf = |label| {
            device.create_buffer(&wgpu::BufferDescriptor {
                label: Some(label),
                size: std::mem::size_of::<GtaoBlurParams>() as u64,
                usage: wgpu::BufferUsages::UNIFORM | wgpu::BufferUsages::COPY_DST,
                mapped_at_creation: false,
            })
        };
        Self {
            pipeline,
            layout,
            params_h: mk_buf("wgr_gtao_blur_params_h"),
            params_v: mk_buf("wgr_gtao_blur_params_v"),
            scratch: None,
            bind_h: None,
            bind_v: None,
        }
    }

    // Allocate the scratch target and build both bind groups. `ao` is the GTAO output,
    // which is also the final destination of the vertical pass.
    pub(crate) fn resize(
        &mut self,
        device: &wgpu::Device,
        w: u32,
        h: u32,
        depth: &wgpu::TextureView,
        normal: &wgpu::TextureView,
        ao: &wgpu::TextureView,
    ) {
        let tex = device.create_texture(&wgpu::TextureDescriptor {
            label: Some("wgr_gtao_blur_scratch"),
            size: wgpu::Extent3d {
                width: w,
                height: h,
                depth_or_array_layers: 1,
            },
            mip_level_count: 1,
            sample_count: 1,
            dimension: wgpu::TextureDimension::D2,
            format: AO_FORMAT,
            usage: wgpu::TextureUsages::STORAGE_BINDING | wgpu::TextureUsages::TEXTURE_BINDING,
            view_formats: &[],
        });
        let scratch = tex.create_view(&wgpu::TextureViewDescriptor::default());
        let mk_bind =
            |label, src: &wgpu::TextureView, dst: &wgpu::TextureView, buf: &wgpu::Buffer| {
                device.create_bind_group(&wgpu::BindGroupDescriptor {
                    label: Some(label),
                    layout: &self.layout,
                    entries: &[
                        wgpu::BindGroupEntry {
                            binding: 0,
                            resource: wgpu::BindingResource::TextureView(depth),
                        },
                        wgpu::BindGroupEntry {
                            binding: 1,
                            resource: wgpu::BindingResource::TextureView(normal),
                        },
                        wgpu::BindGroupEntry {
                            binding: 2,
                            resource: wgpu::BindingResource::TextureView(src),
                        },
                        wgpu::BindGroupEntry {
                            binding: 3,
                            resource: buf.as_entire_binding(),
                        },
                        wgpu::BindGroupEntry {
                            binding: 4,
                            resource: wgpu::BindingResource::TextureView(dst),
                        },
                    ],
                })
            };
        self.bind_h = Some(mk_bind(
            "wgr_gtao_blur_bind_h",
            ao,
            &scratch,
            &self.params_h,
        ));
        self.bind_v = Some(mk_bind(
            "wgr_gtao_blur_bind_v",
            &scratch,
            ao,
            &self.params_v,
        ));
        self.scratch = Some(scratch);
    }

    pub(crate) fn upload(
        &self,
        queue: &wgpu::Queue,
        w: u32,
        h: u32,
        radius: f32,
        depth_scale: f32,
        normal_power: f32,
    ) {
        let screen = [
            w as f32,
            h as f32,
            1.0 / w.max(1) as f32,
            1.0 / h.max(1) as f32,
        ];
        queue.write_buffer(
            &self.params_h,
            0,
            bytemuck::bytes_of(&GtaoBlurParams {
                screen,
                tuning: [0.0, radius, depth_scale, normal_power],
            }),
        );
        queue.write_buffer(
            &self.params_v,
            0,
            bytemuck::bytes_of(&GtaoBlurParams {
                screen,
                tuning: [1.0, radius, depth_scale, normal_power],
            }),
        );
    }

    pub(crate) fn dispatch(&self, encoder: &mut wgpu::CommandEncoder, w: u32, h: u32) {
        let (Some(bh), Some(bv)) = (self.bind_h.as_ref(), self.bind_v.as_ref()) else {
            return;
        };
        encoder.push_debug_group("wgr_gtao_blur");
        // PERF-GTAO-BLUR-STRIP: one 64-pixel strip per workgroup along the pass's axis
        // (horizontal first, then vertical), one workgroup row per image row / column.
        for (bind, (along, across)) in [(bh, (w, h)), (bv, (h, w))] {
            let mut pass = encoder.begin_compute_pass(&wgpu::ComputePassDescriptor {
                label: Some("wgr_gtao_blur"),
                timestamp_writes: None,
            });
            pass.set_pipeline(&self.pipeline);
            pass.set_bind_group(0, bind, &[]);
            pass.dispatch_workgroups(along.div_ceil(64), across, 1);
        }
        encoder.pop_debug_group();
    }
}

// Live GTAO knobs. Mirrors the C ABI WgrGtao, but kept as its own type so the renderer's
// internal defaults don't depend on the FFI struct being pushed (it is, every frame — but the
// pass has to be correct on frame 0 too, before the first push lands).
#[derive(Clone, Copy, PartialEq)]
pub struct GtaoSettings {
    pub enabled: bool,
    pub radius_m: f32,
    pub strength: f32,
    pub slices: u32,
    pub steps: u32,
    pub max_radius_px: f32,
    pub thickness: f32,
    pub blur_radius: f32,
    pub blur_depth_scale: f32,
    pub blur_normal_power: f32,
    // Raw debug view: 0 = off, 1 = AO as greyscale, 2 = bent normal as RGB. A mode rather than
    // a bool because mode 1 shows only the scalar term, so the bent normal was invisible to
    // inspection — toggling directional ambient changed nothing in the debug view and everything
    // in the lit one.
    pub debug_mode: u32,
    // Stage 2: steer the SH sky-irradiance lookup by the bent normal instead of the surface
    // normal. Separate from `enabled` because the scalar AO is worth having on its own and this
    // is the part most likely to need backing out if it looks wrong.
    pub bent_normal: bool,
    // Highest mip the horizon march may climb. 0 = every tap at full resolution (the stable
    // default). Higher trades temporal stability for reach up close — see gtao.wgsl.
    pub max_mip: u32,
}

impl Default for GtaoSettings {
    fn default() -> Self {
        // Default ON since 2026-08-05 — it HAS now been seen on a real island, and the GPU cost
        // it used to ship without is measured (Region::GtaoPrep/Compute/Blur). Kept in sync with
        // C++ Engine::AoSettings, which pushes every frame and therefore wins; this value only
        // decides frame 0.
        //
        // max_radius_px is the value that matters and it is MEASURED, not guessed. It is a cost
        // clamp, but it silently shortens the world radius whenever it bites, and at 800x600 with
        // proj_yy=1.9 the old 96 px bit for everything nearer than ~10 m:
        //
        //   dist  2 m -> 429 px wanted, capped 96 -> effective radius 0.34 m (asked for 1.5)
        //   dist  3 m -> 286 px wanted, capped 96 -> effective radius 0.50 m
        //   dist  5 m -> 171 px wanted, capped 96 -> effective radius 0.84 m
        //
        // Which is why AO showed up on foliage and fingers but not on a room's walls, floor or
        // ceiling: indoors the horizon search never reached them. Steps go up with the cap so the
        // wider span is not undersampled.
        //
        // The clamp also makes AO WEAKEN as you walk toward a surface, because the shortfall grows
        // as the wanted pixel radius grows — a wall visibly brightens as you approach it, which is
        // the opposite of what a world-space radius is for. Measured at radius 2.0 m:
        //
        //   dist  1 m -> wants 1143 px | cap 256 -> 0.45 m | cap 512 -> 0.90 m
        //   dist  2 m -> wants  571 px | cap 256 -> 0.90 m | cap 512 -> 1.79 m
        //   dist  3 m -> wants  381 px | cap 256 -> 1.34 m | cap 512 -> 2.00 m
        //   dist  5 m -> wants  229 px | cap 256 -> 2.00 m | cap 512 -> 2.00 m
        //
        // 512 pushes the onset from ~5 m in to ~3 m and doubles close-range reach. It costs
        // almost nothing: the tap COUNT is `steps`, not the cap — the cap only sets how far apart
        // the taps are spread, so raising it trades cache coherence, not bandwidth.
        //
        // It MITIGATES rather than removes: any fixed screen clamp shortens the world radius
        // somewhere. The real fix is a hierarchical-depth (Hi-Z mip) march, which makes a large
        // screen radius O(log n) instead of O(n) — plan Stage 3, and the one genuinely useful
        // idea to take from ZenRCAO. The Hi-Z pyramid already exists here for occlusion culling.
        Self {
            enabled: true,
            radius_m: 2.0,
            strength: 1.0,
            slices: 3,
            steps: 12,
            max_radius_px: 512.0,
            thickness: 1.0,
            blur_radius: 6.0,
            blur_depth_scale: 24.0,
            blur_normal_power: 8.0,
            debug_mode: 0,
            bent_normal: true,
            max_mip: 0,
        }
    }
}

pub(crate) struct NormalResolve {
    pipeline: wgpu::RenderPipeline,
    layout: wgpu::BindGroupLayout,
    view: Option<wgpu::TextureView>,
    bind: Option<wgpu::BindGroup>,
}

impl NormalResolve {
    pub(crate) fn new(device: &wgpu::Device) -> Self {
        let module = device.create_shader_module(wgpu::ShaderModuleDescriptor {
            label: Some("wgr_normal_resolve"),
            source: wgpu::ShaderSource::Wgsl(include_str!("normal_resolve.wgsl").into()),
        });
        let layout = device.create_bind_group_layout(&wgpu::BindGroupLayoutDescriptor {
            label: Some("wgr_normal_resolve_layout"),
            entries: &[wgpu::BindGroupLayoutEntry {
                binding: 0,
                visibility: wgpu::ShaderStages::FRAGMENT,
                ty: wgpu::BindingType::Texture {
                    sample_type: wgpu::TextureSampleType::Float { filterable: false },
                    view_dimension: wgpu::TextureViewDimension::D2,
                    multisampled: true,
                },
                count: None,
            }],
        });
        let pl = device.create_pipeline_layout(&wgpu::PipelineLayoutDescriptor {
            label: Some("wgr_normal_resolve_pipeline_layout"),
            bind_group_layouts: &[Some(&layout)],
            immediate_size: 0,
        });
        let pipeline = device.create_render_pipeline(&wgpu::RenderPipelineDescriptor {
            label: Some("wgr_normal_resolve_pipeline"),
            layout: Some(&pl),
            vertex: wgpu::VertexState {
                module: &module,
                entry_point: Some("vs_main"),
                compilation_options: Default::default(),
                buffers: &[],
            },
            primitive: wgpu::PrimitiveState::default(),
            depth_stencil: None,
            multisample: wgpu::MultisampleState::default(),
            fragment: Some(wgpu::FragmentState {
                module: &module,
                entry_point: Some("fs_main"),
                compilation_options: Default::default(),
                targets: &[Some(wgpu::ColorTargetState {
                    format: NORMAL_FORMAT,
                    blend: None,
                    write_mask: wgpu::ColorWrites::ALL,
                })],
            }),
            multiview_mask: None,
            cache: crate::pipeline_cache::get(&device),
        });
        Self {
            pipeline,
            layout,
            view: None,
            bind: None,
        }
    }

    // (Re)allocate the resolved normal target and bind `src` (the MSAA prepass normal view).
    // Returns a clone of the resolved view for normal_sample_view.
    pub(crate) fn resize(
        &mut self,
        device: &wgpu::Device,
        w: u32,
        h: u32,
        src: &wgpu::TextureView,
    ) -> wgpu::TextureView {
        let tex = device.create_texture(&wgpu::TextureDescriptor {
            label: Some("wgr_3d_normal_resolved"),
            size: wgpu::Extent3d {
                width: w,
                height: h,
                depth_or_array_layers: 1,
            },
            mip_level_count: 1,
            sample_count: 1,
            dimension: wgpu::TextureDimension::D2,
            format: NORMAL_FORMAT,
            usage: wgpu::TextureUsages::RENDER_ATTACHMENT | wgpu::TextureUsages::TEXTURE_BINDING,
            view_formats: &[],
        });
        let view = tex.create_view(&wgpu::TextureViewDescriptor::default());
        self.bind = Some(device.create_bind_group(&wgpu::BindGroupDescriptor {
            label: Some("wgr_normal_resolve_bind"),
            layout: &self.layout,
            entries: &[wgpu::BindGroupEntry {
                binding: 0,
                resource: wgpu::BindingResource::TextureView(src),
            }],
        }));
        self.view = Some(view.clone());
        view
    }

    // Record the resolve (MSAA normal -> single-sample). Must run after the prepass has
    // written the normal target and before GTAO reads it.
    pub(crate) fn resolve(&self, encoder: &mut wgpu::CommandEncoder) {
        let (Some(view), Some(bind)) = (self.view.as_ref(), self.bind.as_ref()) else {
            return;
        };
        let mut pass = encoder.begin_render_pass(&wgpu::RenderPassDescriptor {
            label: Some("wgr_normal_resolve"),
            color_attachments: &[Some(wgpu::RenderPassColorAttachment {
                view,
                depth_slice: None,
                resolve_target: None,
                ops: wgpu::Operations {
                    load: wgpu::LoadOp::Clear(wgpu::Color::TRANSPARENT),
                    store: wgpu::StoreOp::Store,
                },
            })],
            depth_stencil_attachment: None,
            timestamp_writes: None,
            occlusion_query_set: None,
            multiview_mask: None,
        });
        pass.set_pipeline(&self.pipeline);
        pass.set_bind_group(0, bind, &[]);
        pass.draw(0..3, 0..1);
    }
}

type LocalPoseSample = (u64, u32, u64, u64, u32, u32);
struct LocalPoseTraceEvent {
    plan: u64,
    counts: [u32; 3],
    refresh_mask: u32,
    unwitnessed_mask: u32,
    rendered: u32,
    cached: u32,
    epoch: u64,
    light_dirty: u32,
    sample: LocalPoseSample,
}
impl LocalPoseTraceEvent {
    fn log(&self, event: bool, enabled: bool) {
        let label = if event { "local pose cache event" } else { "local pose cache" };
        let (mesh, palette, revision, world_key, begin, count) = self.sample;
        eprintln!("[wgr] {}: enabled={} cpuCasters={} changedCasters={} unwitnessedCasters={} poseRefreshMask={} unwitnessedMask={} rendered={} cached={} instanceEpoch={} lightDirtyMask={} mesh={} palette={} revision={} worldContentKey={} indexBegin={} indexCount={} sourcePlan={}",
            label, enabled, self.counts[0], self.counts[1], self.counts[2], self.refresh_mask,
            self.unwitnessed_mask, self.rendered, self.cached, self.epoch, self.light_dirty,
            mesh, palette, revision, world_key, begin, count, self.plan);
    }
}
struct LocalPoseTrace {
    plans: u64,
    rows: u32,
    // Numeric same-plan event only; no pointers/allocations or broad world proof.
    last_change: Option<LocalPoseTraceEvent>,
}

pub struct Gfx3d {
    // Explicit snapshot diagnostic only: no allocation/callback/poll when OFF.
    mesh_ack_enabled: bool,
    registered_mesh_refs_enabled: bool,
    mesh_ack: Option<Box<mesh_ack::MeshAck>>,
    main_count_completion: Option<main_count_completion::Witness>,
    view_applicability: Option<view_reference_facts::ApplicabilityPlan>,
    // Only armed for private cached COUNT requests. Foreign dynamic casters
    // must invalidate an image even when target rows and static epoch agree.
    count_dynamic_stamp: Option<(u64, u64)>,
    // Opt-in image-input stamp captured when the private COUNT request is armed.
    // A palette edit before cache publication must not certify the old image
    // under the new current serial.
    count_palette_stamp: Option<(u64, u64)>,
    cameras: CameraGroup,
    conform: ConformGroup,
    // LAWN (lawn/mod.rs) on the Whole World ground: lent by the terrain's lawn every frame (set_lawn_earth)
    lawn_earth: Option<crate::lawn::LawnEarthBind>,
    // the whole world's elevation pyramid (wgr_earth_heights): atlas and lookup texture ids, 0 = none
    earth_heights: [u64; 2],
    // EARTH-COVER (wgr_earth_cover): the pyramid's WorldCover atlas, 0 = none; its bindless slot rides the Earth
    // ground draws' local_specular.w beside the material atlas's (shader3d earth_cover)
    earth_cover: u64,
    // EARTH-COAST (wgr_earth_ocean): the ocean grid's texture id, 0 = none
    earth_ocean: u64,
    // the whole world's terrain sun shadow (earth_shadow.rs)
    pub earth_shadow: earth_shadow::EarthShadow,
    gi: gi::GiProbes, // REN-GI-001
    pub(crate) ssgi: ssgi::Ssgi, // REN-GI-012
    pub(crate) sss_bend: sss_bend::SssBend, // SSS-BEND-001
    pub(crate) rt: rt_scene::RtScene, // HW-RT phase 1 (inert unless RT is active and asked for)
    rt_shadow: Option<rt_shadow::RtShadow>, // HW-RT, created on first use
    rt_gi: Option<rt_gi::RtGi>, // HW-RT phase 2, created on first use
    // HW-RT: this frame's CPU-posed skinned draws (mesh id, camera, camera-relative world), one per mesh
    // and camera, for the TLAS (rt_scene.rs 4c). Filled in prepare_skin_bake; empty unless RT wants a scene.
    pub(crate) rt_posed: Vec<(u64, u32, [f32; 16])>,
    // HW-RT diagnostics of the character paths, this frame: [draws with a palette, draws of a mesh with skin
    // data but no palette, distinct meshes whose vertices were rewritten, all 3D draws].
    pub(crate) rt_char_diag: [u32; 8],
    // The skin bake reads the pool through a per-mesh window (the pool outgrew one storage binding).
    skin_bake_windowed: bool,
    pub(crate) ssr_all: ssr_all::SsrAll, // SSR-ALL
    // Per-draw world matrix, one entry per draw slot, read-only storage indexed by
    // instance_index (the draw's base_instance). Uploaded in a single write_buffer.
    world: StorageArray,
    // SKIN-PALETTE-ARRAY: each draw slot's palette block (binding 12 of the skinned group 1), and the shadow casters'
    // (binding 12 of the skinned shadow group 1, parallel to the packed casters) with that group's layout and bind.
    skin_blocks: StorageArray,
    shadow_skin_blocks: StorageArray,
    shadow_skin_layout: Option<wgpu::BindGroupLayout>,
    shadow_skin_bind: Option<wgpu::BindGroup>,
    shadow_skin_blocks_grew: bool,
    // Skinned draws: one PALETTE_SIZE-matrix block per slot, dynamic-offset UBO.
    palette: DynUbo,
    palette_content_witness: Option<Box<palette_content_witness::PaletteContentWitness>>,
    // Per-draw material lighting, one entry per draw slot, read-only storage
    // indexed by instance_index. Bound at group(1)/binding(1) for both the plain
    // and skinned group-1 bind groups (combined with world / palette below).
    material: StorageArray,
    // Combined group-1 bind groups: {world|palette @0, material @1}. Rebuilt when
    // any of their backing buffers regrows (tracked via DynUbo::ensure's return).
    group1_plain_layout: wgpu::BindGroupLayout,
    group1_skinned_layout: wgpu::BindGroupLayout,
    group1_plain_bind: Option<wgpu::BindGroup>,
    group1_skinned_bind: Option<wgpu::BindGroup>,

    // DZ-003 -- Sky's equirect reflection env map (linear radiance) + its sampler, lent to
    // BOTH object paths' group(1). Only sections/draws whose material named an
    // EnvironmentMap sample it; everything else never touches the binding. Starts as a 1x1
    // dummy so the layouts are satisfiable from frame one, exactly like water's.
    env_view: wgpu::TextureView,
    env_sampler: wgpu::Sampler,
    // REFLECT-001 phase E: previous-frame colour + params for the object pass's screen-space
    // reflections (group 1 bindings 5-8). `ssr_bound` = (reflect_ssr.generation, depth_gen) the
    // group-1 binds were built against; either moving rebuilds them.
    pub(crate) reflect_ssr: reflect_ssr::ReflectSsr,
    // REFLECT-VOL: reflection misses through the voxel scene (group 1 bindings 13-16).
    pub(crate) reflect_volume: reflect_volume::ReflectVolume,
    ssr_bound: (u64, u64, u64),
    // Generation of the bound env view. u64::MAX = the dummy is still bound. The env
    // texture is created once and never resized, so this flips exactly once.
    env_gen: u64,

    // Pipeline build inputs, kept so variants can be created lazily as draws
    // demand new (blend, depth, polygon-offset, cutout-threshold) combinations.
    shader: wgpu::ShaderModule,
    plain_layout: wgpu::PipelineLayout,
    skinned_layout: wgpu::PipelineLayout,
    surface_format: wgpu::TextureFormat,
    // MSAA sample count of the scene targets (1 = no MSAA). Every scene-targeting object
    // pipeline (colour + prepass + GPU-driven) is built with it; the shadow-depth pipelines
    // stay single-sample (the shadow map is never multisampled).
    sample_count: u32,
    // Alpha-to-coverage for cutout foliage (needs MSAA). When set, cutout (blend Opaque,
    // alpha_ref > 0) colour + prepass pipelines enable alpha_to_coverage and emit a sharpened
    // coverage instead of a hard discard, antialiasing leaf/grass edges across the MSAA samples.
    foliage_a2c: bool,
    vbuf_attrs: [wgpu::VertexAttribute; 6],
    skin_attrs: [wgpu::VertexAttribute; 2],
    pipelines: FxHashMap<PipelineKey, wgpu::RenderPipeline>,
    // Depth+normal prepass variants (docs/depth-prepass-plan.md), built lazily
    // alongside the colour pipelines for every opaque draw the frame submits.
    prepass_pipelines: FxHashMap<PrepassKey, wgpu::RenderPipeline>,
    // PERF-PIPE-ASYNC: the background compiler for the two maps above (None = synchronous).
    pipe_worker: Option<PipeWorker>,
    pipe_wait_last_report: Option<std::time::Instant>,
    pipe_wait_reported: bool,
    /// ROAD-LOAD: the keys this machine has drawn with (pipeline_keys.rs), appended as new ones arrive.
    pipe_key_log: Option<pipeline_keys::KeyLog>,
    /// ROAD-LOAD: (jobs queued at start-up, jobs still out, when) -- for the one "prewarm done" line.
    pipe_prewarm: Option<(usize, usize, std::time::Instant)>,

    depth: Option<(wgpu::Texture, wgpu::TextureView)>,
    // View-space normal G-buffer, allocated with (and to the same size as) the depth
    // target; the prepass' one colour attachment. Sampled by no consumer yet (Stage 1).
    normal: Option<(wgpu::Texture, wgpu::TextureView)>,
    depth_size: (u32, u32),
    // Depth-aspect view fed to the Hi-Z copy pass (+ future SSAO / depth-based water opacity).
    // 1x path: the DepthOnly aspect of the depth target (Depth24PlusStencil8 needs an explicit
    // aspect to sample). MSAA path: the single-sample resolved depth (`depth_resolve`), since
    // WebGPU cannot resolve depth via a render-pass resolve_target and consumers want a plain
    // single-sample texture. Rebuilt with the depth target.
    depth_sample_view: Option<wgpu::TextureView>,
    // Farthest-sample counterpart of depth_sample_view for water's seabed reconstruction: at 1x the
    // same depth aspect; under MSAA a SEPARATE far-resolve (min under reversed-Z) so A2C foliage /
    // rotor edges don't poison the water column depth into a foam ring. Rebuilt with the depth target.
    water_depth_view: Option<wgpu::TextureView>,
    // AA-HORIZON: the MSAA depth's own DepthOnly view (None at 1x), for full-screen passes over
    // the MSAA scene that must tell an edge pixel's sky samples from its geometry samples.
    msaa_depth_view: Option<wgpu::TextureView>,
    // Bumped whenever the sampleable depth views are (re)created (resize), so external consumers that
    // build their own bind group over them (e.g. Water) rebuild only when they actually changed.
    depth_gen: u64,
    // MSAA depth resolves (Some only when sample_count > 1). Tiny fullscreen passes reducing the
    // multisampled depth to single-sample Depth32Float: `depth_resolve` = nearest (Hi-Z, feeds
    // depth_sample_view); `depth_resolve_far` = farthest (water, feeds water_depth_view).
    depth_resolve: Option<DepthResolve>,
    depth_resolve_far: Option<DepthResolve>,
    // MSAA-only single-sample normal for GTAO (screen-space-ao-plan §2). Present but not
    // recorded per frame until the GTAO pass consumes it.
    normal_resolve: Option<NormalResolve>,
    normal_sample_view: Option<wgpu::TextureView>,
    // GTAO. Allocated at both 1x and MSAA — its inputs are single-sample either way.
    // The depth chain is GTAO's own: the Hi-Z pyramid next door reduces the FARTHEST surface
    // (right for culling, backwards for AO). See gtao_depth_mips.rs.
    gtao_depth_mips: gtao_depth_mips::GtaoDepthMips,
    gtao: Gtao,
    gtao_blur: GtaoBlur,
    // Live GTAO tuning (ImGui / WgrRenderParams). `enabled` gates the whole pass: when off the
    // AO target keeps whatever it last held, which is why the consumers read it through the same
    // `strength` gate rather than sampling unconditionally.
    gtao_settings: GtaoSettings,
    // Screen pixels per marched AO sample (1 or 2). Deliberately NOT a field of GtaoSettings:
    // C++ pushes that struct every frame, so anything living in it is frame-0-only from the
    // renderer's side and an env override would be silently reverted. See `set_gtao_scale`.
    gtao_scale: u32,
    // Material Debug (dev panel) for the retained path, pushed straight into the frame
    // UBO each frame. Presentation state, never baked into the material records.
    material_debug_view: u32,
    material_debug_flags: u32,
    // DZ-005 water surface animation, pushed into frame.wgsl's `wateranim` lane every frame:
    // (time_s, ripple_strength, flow_strength, flow_map_bindless_slot). See `set_water_anim`.
    water_anim: [f32; 4],
    /// frame.wgsl `fogfar`: x = the fraction of the draw distance at which distance fog reaches
    /// full, yzw reserved. See `set_fog_far_close`.
    fog_far: [f32; 4],
    // REN-TEMP-001D: frame.wgsl `renscale` — (mip bias log2(render/output), gradient scale
    // 2^bias, then AST-012A's mip-feedback rotation pair: this frame's group index and the
    // group count, 0 = feedback off). Set once per frame; all-zero = native, no feedback.
    render_scale_lane: [f32; 4],
    snow_surface: [f32; 4],
    ground_weather: [f32; 4],
    /// TUNNEL-OPTIK A3-A5: frame.wgsl `cave` (fill gain, fill reach mult, local AO, SSGI kept),
    /// premultiplied by the camera's underground factor. All zero = today's image.
    cave_lane: [f32; 4],
    layer_fog_requested: bool,
    world_max_height: f32,
    // PERF-COVER-LOCAL-SNOW: the terrain's block maxima, so each weather-cover map judges
    // snowline snow against the ground inside its own square instead of the world's peak.
    terrain_height_blocks: Option<std::sync::Arc<crate::terrain::HeightBlocks>>,
    object_snow_enabled: bool,
    snow_surface_trace: bool,
    snow_surface_trace_rows: u8,
    // AST-012A: the feedback buffer, its readback ring and the harvested per-slot answers.
    mip_feedback: MipFeedback,
    // Set when `ensure_mip_feedback` allocated (or reallocated) that buffer, so the group-1
    // binds that borrow it are rebuilt on the next prepare_cull. A separate flag rather than
    // an extra return value because the allocation happens outside prepare_cull — the
    // bindless capacity it is sized from lives on SharedTextures, which prepare_cull is not
    // given.
    mip_feedback_grew: bool,
    // Live-tunable absolute mip-bias override (None = auto half log2(scale)). Seeded
    // from WGR_MIP_BIAS at startup.
    mip_bias_override: Option<f32>,
    // (proj_xx, proj_yy, near) per camera, cached from `prepare` so the GTAO dispatch uses the
    // SAME projection the prepass rasterised with. Recomputing it at dispatch time from a
    // separately-chosen camera is how AO ends up subtly offset from the depth it is reading.
    // `near` is the whole linearisation: stored reversed-Z depth d gives view z = near / d.
    cam_gtao_proj: Vec<[f32; 3]>,
    /// REFLECT-001 R.6: (proj, view) per camera, for the reflection trace pass.
    cam_ssr_mats: Vec<([f32; 16], [f32; 16])>,
    // WGR_GTAO=0: hard-disable screen-space AO for an ablation arm. Deliberately NOT a field of
    // GtaoSettings, for exactly the reason `gtao_scale` above is not — C++ pushes that struct
    // every frame (Engine::AoSettings), so anything living in it is frame-0-only from the
    // renderer's side and an env override would be silently reverted before the first capture.
    //
    // It exists because GTAO is the one term that can drive a lit pixel to EXACTLY (0,0,0):
    // shading.wgsl folds it into `amb_ao`, ambient is `sky_irradiance * sun_ambient.w * amb_ao`,
    // and gtao_ao() returns a clamped [0,1] texture read (frame.wgsl:410). Indoors, with no
    // direct sun on a wall, ambient is the whole radiance — so AO = 0 renders the same exact
    // black as an untouched clear. Any argument of the form "the pixel is 0, therefore nothing
    // drew it" has to eliminate this first, and it is fed BY the depth prepass, so it also
    // vanishes under WGR_PREPASS=0.
    gtao_force_off: bool,
    // Single-sample depth-stencil for the post-tonemap UI phase (Some only when sample_count > 1).
    // That phase composites display-referred 2D to the 1x swapchain, so it can't share the MSAA
    // scene depth (mismatched sample counts). Cleared per use; world occlusion isn't carried into
    // the HUD (the UI segment already clears depth even on the 1x path).
    ui_depth: Option<(wgpu::Texture, wgpu::TextureView)>,
    ui_depth_size: (u32, u32),
    // REN-TEMP-001H: rigid dynamic-object velocity (lazy; only exists once the temporal
    // path has actually asked for it).
    velocity_obj: Option<VelocityObjPass>,
    // Hi-Z depth pyramid + GPU-driven occlusion cull toggle (docs §5). The pyramid is built
    // from the post-prepass depth; the color-pass cull samples it. occlusion_enabled gates the
    // whole path (env WGR_GPU_OCCLUSION + ImGui Culling tab); when off, the color pass reuses
    // the main frustum-cull args (identical to the pre-occlusion behaviour).
    hiz: hiz::HiZ,
    occlusion_enabled: bool,
    // PREPASS-OCCL: this frame's camera-relative proj*view + eye + Hi-Z size (set in prepare),
    // promoted to `occl_prev` when build_hiz fills the pyramid from it; the next frame's main
    // cull tests against that pyramid. `take()`n each frame, so a frame without a Hi-Z build
    // leaves the next one unoccluded rather than reading a stale pyramid.
    occl_cur: Option<(glam::Mat4, glam::Vec3, (u32, u32))>,
    occl_prev: Option<(glam::Mat4, glam::Vec3, (u32, u32))>,

    shadow_pass_ubo: DynUbo, // one ShadowPassUbo per cascade
    // Per-caster data as one whole-buffer storage array (indexed by base_instance),
    // uploaded in a single write_buffer — replaces the old per-caster dynamic UBO writes.
    // Laid out per (cascade, bucket) so each bucket's instances are contiguous; a caster
    // in N cascades appears N times (its GPU data is cascade-independent, but bucketing
    // isn't). Built alongside `shadow_plan` in prepare_shadows.
    shadow_caster_ssbo: StorageArray,
    // Per-cascade instanced draw plan over `shadow_caster_ssbo` (built in prepare_shadows,
    // replayed in render_shadow_passes). Indexed [cascade][bucket].
    shadow_plan: Vec<Vec<ShadowBucket>>,
    // UMBAU-U1d: indirect args of the views' baked-caster multi-draws; grow-only.
    shadow_batch_args: Option<wgpu::Buffer>,
    shadow_batch_args_cap: u64,
    // LGT-010: how many local light views this frame has, and which depth-array layer they
    // start at. Both are read by the render pass and by the sampling side, so they are state
    // rather than arguments -- and `local_shadow_count == 0` is the single, well-defined
    // "no local shadows" that every consumer gates on.
    local_shadow_count: usize,
    local_shadow_first_layer: usize,
    // LGT-026 -- the local-view cache. A street lamp does not move, and neither does the house
    // beside it, so its six faces were producing an identical depth map sixty times a second.
    // Per view: the key it was last RENDERED with (None = the tile has never been drawn and
    // must not be sampled). `local_view_refresh` is this frame's re-render set, read by BOTH
    // the cull dispatch and the depth pass so the two can never disagree about which tiles are
    // being rebuilt.
    //
    // WHY THE CAMERA IS NOT IN THE KEY. `pass.local_vp[k]` is camera-relative (LGT-025), so it
    // changes every time the camera moves -- but the MAP it produces does not. The depth pass
    // composes that matrix with caster worlds expressed in the SAME origin, so the two camera
    // terms cancel and the depth written for a given absolute point is identical whatever the
    // origin. What IS camera-relative is the per-camera LOOKUP matrix, and that is rebuilt from
    // scratch every frame regardless (a matrix multiply, not a depth pass). Hence the key is
    // built from ABSOLUTE, camera-independent quantities only: the light's own parameters
    // (hashed C++-side, arriving as `local_dirty_mask`), the retained-set epoch, and the CPU
    // casters' absolute positions quantised to a centimetre so f32 jitter in `abs = rel + cam`
    // cannot pass for movement.
    // Eight-byte optional pointer tax; allocation ONLY in explicit private fixture mode.
    geometry_pass_facts: Option<Box<std::cell::Cell<geometry_pass_facts::WgrGeometryPassFacts>>>,
    // Fixture-only dispatch witness; reset before the frame and consumed after a closed
    // shadow depth pass. A prepared view alone is not proof that its cull ran.
    geometry_shadow_cull_mask: std::cell::Cell<u32>,
    // PERF-SHADOW-CULL-SKIP: this frame's kept far cascades (WgrShadowPass::cascade_keep_mask,
    // stored by prepare_shadows) and the cascades whose cull cull_dispatch_shadows skipped.
    shadow_keep_mask: std::cell::Cell<u32>,
    shadow_cull_skipped_mask: std::cell::Cell<u32>,
    // SOLSTICE-PORT-2 (b): the receiver planes each sun cascade's layer was last culled with
    // (shadow_receiver.rs). A kept layer whose planes no longer hold this frame's slice is
    // re-rendered: prepare_cull clears its bit in shadow_keep_mask.
    shadow_receiver_stamps: [Option<shadow_receiver::Stamp>; 4],
    // SHADOW-CACHE x SOLSTICE-PORT-2: the receiver planes each split cascade's STATIC layer was
    // drawn with. The static layer outlives the frame it was culled for, exactly as a kept layer
    // does, so it is re-drawn when its planes no longer hold this frame's slice.
    shadow_static_receiver_stamps: [Option<shadow_receiver::Stamp>; 4],
    // SHADOW-CACHE (EngineWgpu::UpdateShadowStaticCache, WgrShadowPass::cascade_keep_mask bits
    // 8..11/16..19). `shadow_static` holds each split cascade's static layer (the retained set
    // without canopies); every frame it is copied into the cascade and the dynamic casters are
    // drawn over it. split = cascades drawn that way this frame, dynamic = those whose canopies
    // are drawn per frame (all of them unless WGR_SHADOW_CACHE_CANOPY_STATIC_FROM says otherwise),
    // refresh = static layers re-drawn first. The key is what a static layer was drawn from; it is
    // re-drawn whenever this frame's matrix is not that one carried to the new camera, so the
    // renderer can never sample a static layer through a matrix it was not drawn with.
    shadow_static: Option<ShadowTarget>,
    shadow_static_gen: u64,
    shadow_split_mask: std::cell::Cell<u32>,
    shadow_split_dynamic: std::cell::Cell<u32>,
    shadow_static_refresh: std::cell::Cell<u32>,
    shadow_static_key: [std::cell::Cell<Option<ShadowStaticKey>>; 4],
    // (split cascade-frames, static re-draws, of which the renderer forced) since the last log line.
    shadow_static_stats: std::cell::Cell<[u32; 3]>,
    // One opt-in cascade-0 depth-draw closure. A prepared view or cull dispatch
    // alone cannot authorize an absence readback.
    shadow_target_draw_closed_mask: std::cell::Cell<u32>,
    // Distinct from solar bit zero: at night local tile zero uses cull index zero.
    local0_target_draw_closed: std::cell::Cell<bool>,
    gi_target_draw_closed: std::cell::Cell<bool>,
    // Optional CPU-only RSM cache publication witness; absent on the default path.
    gi_rsm_publication: Option<std::cell::Cell<gi_rsm_publication::GiRsmPublication>>,
    gi_rsm_pending_view: Option<(SkyVisView, u64, u64)>,
    gi_rsm_published_view: Option<(SkyVisView, u64, u64)>,
    gi_rsm_cached_count: Option<gi_rsm_cached_count::CachedCount>,
    gi_rsm_publication_rows: u8,
    reflection_target_draw_closed: std::cell::Cell<bool>,
    sky0_target_draw_closed: std::cell::Cell<bool>,
    batch_sky_draw_closed_mask: std::cell::Cell<u8>,
    batch_local_draw_closed_mask: std::cell::Cell<u32>,
    local_view_key: [Option<u64>; MAX_LOCAL_SHADOWS],
    // Optional CPU-only publication gates. The legacy flag covers tile zero;
    // WGR_GEOMETRY_LOCAL_PUBLICATION=1 covers every active tile. No default allocation.
    local_publications: Option<Box<[std::cell::Cell<local_publication::LocalTilePublication>; MAX_LOCAL_SHADOWS]>>,
    local_publication_scope: usize,
    local_publication_rows: u8,
    // Default-off COUNT binding for each exact published local tile.
    local_cached_counts: Option<Box<[local_cached_count::CachedCount; MAX_LOCAL_SHADOWS]>>,
    // Exact bounded CPU-caster pose witnesses; lazily allocated only when a
    // cached local view has an actual skinned caster. Retained/sky and concurrent
    // vertex-update freshness are separate contracts, not solved by this field.
    local_pose_cache: Option<Box<local_pose_cache::LocalPoseCache>>,
    local_pose_cache_enabled: bool, // Experimental until runtime/performance proof.
    local_pose_trace: Option<LocalPoseTrace>, // periodic rows+last event share128-row cap
    local_view_refresh: Vec<usize>,
    // Last frame's shape. Any change here re-renders everything: the tiles move, the layer is
    // reallocated, or the cull view indices shift under the cached tiles.
    local_cache_shape: (u32, usize, u32, u64),
    // What the log line and the Lighting tab report.
    local_views_rendered: u32,
    local_views_cached: u32,
    // Depth-only pipeline that writes 1.0 over one tile. `LoadOp::Clear` clears the whole
    // attachment and is not scissored, so it cannot be used to reset ONE tile of a shared
    // layer -- which is exactly what a per-light cache needs. Three vertices.
    local_tile_clear: Option<wgpu::RenderPipeline>,
    shadow_caster_layout: wgpu::BindGroupLayout,
    shadow_caster_bind: Option<wgpu::BindGroup>,
    shadow_shader: wgpu::ShaderModule,
    shadow_layout: wgpu::PipelineLayout,
    shadow_skinned_layout: wgpu::PipelineLayout,
    shadow_pipelines: Option<ShadowPipelines>,
    shadow_target: Option<ShadowTarget>,
    // Bumped on shadow-target recreation so the camera bind group refreshes.
    shadow_gen: u64,
    // The shadow_gen the cascade layers were last rendered into. A kept cascade
    // (WgrShadowPass::cascade_keep_mask) is honoured only while this still equals shadow_gen:
    // a reallocated target holds nothing worth keeping.
    shadow_gen_rendered: std::cell::Cell<u64>,
    // 1x1 stand-in bound while no shadow map exists (the layout always binds).
    dummy_shadow_view: wgpu::TextureView,
    // 1x1 stand-in for the GTAO target before the first ensure_depth (see its creation).
    dummy_ao_view: wgpu::TextureView,

    // Interior sky visibility (docs/interior-sky-visibility-plan.md §4). The map is a plain
    // Depth32Float target rendered by the SHADOW depth pipeline over the sky cull view's args —
    // no new pipeline, no new pass UBO layout: the ortho VP goes into the shadow pass UBO's
    // reserved slot (SKY_UBO_SLOT), so this is genuinely the reflection/cascade pattern again.
    interior_sky: SkyVisSettings,
    // Per-model sky-visibility bake (Stage 2). Off by default: it is a synchronous load-time
    // bake with none of §3d's caching or scheduling yet, so enabling it on a full model library
    // is the load stall that plan section warns about. WGR_SKY_BAKE_VOLUMES=1 opts in.
    sky_bake_enabled: bool,
    // Bakes submitted at registration whose readback has not completed yet; drained by
    // collect_sky_bakes() each frame. A model without its volume yet simply reads as
    // fully open sky — the pre-bake behaviour — until the result lands a frame or two later.
    sky_bakes_pending: Vec<(u32, sky_bake::PendingBake, Option<std::path::PathBuf>)>,
    sky_bake: Option<sky_bake::SkyBake>,
    // Model index -> (volume, padded model-space AABB, stable GPU atlas offset).
    sky_volumes: FxHashMap<u32, (Vec<[f32; 4]>, [f32; 3], [f32; 3], usize)>,
    // RFG-LIGHT 2 (update_sky_hosts): the sliced host scan.
    sky_host_scan: SkyHostScan,
    sky_volume_uploads: Vec<u32>,
    sky_volume_voxels: usize,
    sky_volume_free: Vec<usize>,
    // Diagnostics awaiting a log sink (sky bake, staging refusals); drained by lib.rs each
    // frame. Gfx3d has no log sink of its own, and `eprintln!` never reaches --log-file.
    queued_log: Vec<String>,
    // FAR-FOREST-SI (si_impostor.rs, WGR_FAR_FOREST_SI=1): the impostor baker (none when off, so the
    // default build creates no extra pipeline), the models a tree / bush / forest-tree instance has named
    // and that wait for their bake (model, frames waited), each model's state (1 queued, 2 baked,
    // 3 refused), the baked atlases (the bindless array holds their views), their bytes, the shared
    // impostor quad (pool mesh handle, 0 = not made yet), and the decisions for the summary line
    // (baked, no foliage, over budget, textures never resident, no geometry).
    si_baker: Option<si_impostor::SiBaker>,
    si_queue: Vec<(u32, u32)>,
    si_state: FxHashMap<u32, u8>,
    si_atlases: Vec<si_impostor::SiAtlas>,
    si_bytes: u64,
    si_quad: u64,
    si_counts: [u32; 5],
    si_counts_logged: [u32; 5],
    // WGR_SI_BC disk cache: encoded atlases being read back for writing, and the load statistics
    // (cache hits, their ms, cold bakes, their ms on the render thread).
    si_cache_pending: Vec<SiCachePending>,
    si_cache_stats: [f64; 4],
    // How many per-frame staging uploads wgpu has refused (out of memory) since start, per
    // buffer. Counted rather than printed per occurrence: the failure mode is one OOM followed
    // by every subsequent frame failing the same way, so an unthrottled line is thousands of
    // identical rows in the log and a throttled one with no count hides the scale.
    staging_refusals: FxHashMap<&'static str, u64>,
    // The volumes packed for the GPU: `sky_volume_meta` is indexed by model id and holds
    // (bbox_min, offset) / (bbox_max, dims-code); `sky_volume_data` is every volume concatenated.
    // Rebuilt when a new model bakes, which is a load-time event, not a per-frame one.
    sky_volume_meta: StorageArray,
    sky_volume_data: StorageArray,
    /// RFG-084: what the bake gate decided, for the log. Every registered model was baked
    /// and every bake was KEPT -- 16,384 voxels x 16 bytes = 256 KB each -- so a 100k-model
    /// Everon put `wgr_sky_volume_data` at 1,024 MB on an 8 GB card, one eighth of the heap
    /// for volumes that mostly said "the sky is fully visible here" (a tree, a fence, a
    /// rock). Kept: volumes that enclose something; dropped: the open ones, and anything
    /// past the byte budget.
    sky_bakes_kept: u32,
    sky_bakes_dropped_open: u32,
    sky_bakes_dropped_budget: u32,
    sky_bake_bytes: u64,
    /// RFG-085: the gate's two knobs, set from C++ (`wgr_set_sky_bake_gate`); the
    /// environment seeds them at construction so a launch script still works.
    sky_gate_min_enclosed: f32,
    sky_gate_budget_bytes: u64,
    sky_volumes_dirty: bool,
    // Depth ARRAY: one layer per sampled sky direction. (texture, per-layer render views,
    // the D2Array view the shader samples).
    interior_sky_target: Option<(wgpu::Texture, Vec<wgpu::TextureView>, wgpu::TextureView)>,
    // Bumped when the target is (re)allocated or dropped, so the camera bind group follows it.
    interior_sky_gen: u64,
    weather_cover: weather_cover::Map,
    weather_cover_far: weather_cover::Map,
    weather_pipelines: FxHashMap<PrepassKey, wgpu::RenderPipeline>,
    weather_far_pipelines: FxHashMap<PrepassKey, wgpu::RenderPipeline>,
    // WGPU-038: weather-cover pipelines compiling off the render thread (ensure_weather_pipeline).
    weather_pending: FxHashMap<PrepassKey, std::sync::mpsc::Receiver<(wgpu::RenderPipeline, Option<wgpu::RenderPipeline>, f64)>>,
    weather_gpu_pipeline: wgpu::RenderPipeline,
    weather_far_gpu_pipeline: wgpu::RenderPipeline,
    // This frame's snapped ortho view, Some only while the feature is live. Also the per-frame
    // gate the shader reads: no view -> reach reads 1 everywhere -> no darkening.
    interior_sky_view: Option<SkyVisView>,
    // Per-direction views, index-aligned with sky_vis::directions(). Only meaningful while
    // interior_sky_view is Some.
    interior_sky_views: [SkyVisView; sky_vis::DIRECTION_COUNT],
    // REN-SKY-003: the layer cache. The maps depend on the (texel-snapped) camera position and
    // the retained instance set, nothing else, so a layer is re-rendered only when its snapped
    // view or the instance epoch changed since it was last drawn -- and then at most ONE layer
    // per frame, round-robin. `interior_sky_views` holds the views the layers were actually
    // drawn with (what the forward shader and the cull must use), not this frame's fresh ones.
    interior_sky_rendered: [Option<(SkyVisView, u64)>; sky_vis::DIRECTION_COUNT],
    // Private CPU-only cache publication witness. None by default: no COUNT copy,
    // staging buffer, or additional view dispatch is created by this state.
    interior_publications: Option<[std::cell::Cell<interior_publication::InteriorPublication>; sky_vis::DIRECTION_COUNT]>,
    interior_cached_counts: Option<[interior_cached_count::CachedCount; sky_vis::DIRECTION_COUNT]>,
    interior_count_published_mask: u8,
    interior_pending_views: [Option<(SkyVisView, u64, u64)>; sky_vis::DIRECTION_COUNT],
    interior_publication_rows: u8,
    interior_sky_cursor: usize,
    // GROVE-PERF sky box: a retained change reached this layer's box since it was last drawn.
    interior_sky_dirty: [bool; sky_vis::DIRECTION_COUNT],
    /// PERF-EARTH-SNOW: this frame's retained changes (centre, radius; None = anything), drained ONCE from the
    /// cull's log for every cache that keys on them (the interior sky layers, the weather cover maps).
    retained_changes: Vec<Option<(glam::Vec3, f32)>>,
    // GROVE-INVISIBLE 1b: the camera position the interior-sky views were last built from.
    interior_sky_cam: Option<glam::Vec3>,
    // WGR_SKY_CACHE_DIAG counters: [view, box_dirty, epoch_only (old rule would redraw), all, rows, rows_hit, globals, cam_held]
    interior_sky_diag: (Option<std::time::Instant>, [u64; 8]),
    // The layers to cull and draw this frame.
    interior_sky_refresh: Vec<usize>,
    // Group-1 draw binds over each sky cull view's records (same layout as the cascade ones).
    gpu_sky_group1: Vec<Option<wgpu::BindGroup>>,
    // 1x1 stand-in bound at @binding(12) whenever the map does not exist.
    dummy_interior_sky_view: wgpu::TextureView,

    // Compute skin bake (docs/compute-skin-bake-plan.md). WGR_SKIN_BAKE=0 disables it and
    // falls back to per-pass VS skinning (the skinned pipelines above); default on.
    skin_bake_enabled: bool,
    skin_bake_pipeline: wgpu::ComputePipeline,
    // group(0) = {in_v ro, in_s ro, palette ro, out rw}; rebuilt per dispatch (mesh
    // buffers differ). group(1) = BakeParams (dynamic-offset UBO, one slot per group).
    skin_bake_layout: wgpu::BindGroupLayout,
    skin_bake_params: DynUbo,
    // The whole palette as a flat STORAGE buffer (block b = matrices [b*128..b*128+128)),
    // uploaded once/frame when the bake is on (replaces the fallback dynamic-offset UBO).
    palette_buf: StorageArray,
    // Every baked instance's output verts, base_vertex-addressed; STORAGE (compute writes)
    // + VERTEX (every pass reads). Grow-only.
    skinned_vbuf: Option<wgpu::Buffer>,
    skinned_cap: u64,
    // This frame's bake plan (one dispatch per distinct skinned mesh+pose) and the
    // draw/caster-side lookup palette_slot -> baked base_vertex. Rebuilt in prepare_skin_bake.
    bake_groups: Vec<BakeGroup>,
    // Keyed by (palette_slot, mesh id): one skeleton (slot) is drawn as SEVERAL
    // meshes (body, head, weapon...), and every one of them needs its own baked
    // slice. The original slot-only key with first-seen-wins handed every sibling
    // mesh the FIRST mesh's baked verts — the full-screen triangle-shard corruption
    // that shipped (and was reverted) on 2026-08-30.
    skin_base_vertex: FxHashMap<(u32, u64), u32>,
    // group(0) skin-bake bind ({vbuf, skin, palette_buf, skinned_vbuf}) cached by mesh.
    // palette_buf/skinned_vbuf are whole-buffer and vbuf/skin are per-mesh-constant, so a
    // mesh's bind is stable frame-to-frame — rebuilt only when palette_buf or skinned_vbuf
    // is (re)allocated (rare growth), evicted on mesh destroy/reskin. This turns the
    // per-frame "one vkUpdateDescriptorSets per skinned mesh" into zero on steady frames.
    bake_bind_cache: FxHashMap<MeshKey, wgpu::BindGroup>,
    // REN-TEMP-001I: LAST frame's bake output (ping-ponged with skinned_vbuf every
    // enabled prepare_skin_bake), read by the skinned velocity pass as "previous pose".
    // The bind cache swaps alongside so each cache still pins the buffer it was built
    // against. `skinned_prev_valid` = the prev buffer really holds last frame's bake.
    skinned_vbuf_prev: Option<wgpu::Buffer>,
    skinned_cap_prev: u64,
    bake_bind_cache_prev: FxHashMap<MeshKey, wgpu::BindGroup>,
    skinned_prev_valid: bool,
    skinned_baked_this_frame: bool,

    // Merged geometry pool: one shared vertex buffer + one shared Uint32 index buffer
    // that every mesh suballocates into (docs/gpu-culling-and-depth-plan.md §2.1). Each
    // Mesh holds only pool offsets; draws address the pool via slice + ibase.
    pool: GeometryPool,

    // GPU-driven indirect draw (docs/gpu-culling-and-depth-plan.md Stage 2). When on, the
    // instancing plan's opaque-rigid buckets submit from a CPU-built indirect args buffer
    // instead of direct draw_indexed; off (flag or missing INDIRECT_FIRST_INSTANCE) keeps
    // the whole opaque set on the direct draw_one path.
    indirect_enabled: bool,
    // This frame's DrawIndexedIndirectArgs, one per indirect bucket, packed by
    // build_indirect in plan-op order (grow-only; INDIRECT for the draw + STORAGE for the
    // Stage-3 compute writer).
    indirect_args: Option<wgpu::Buffer>,
    indirect_args_cap: u64,
    // WGPU-033: this frame's DrawIndexedIndirectArgs for the colour pass's batched Direct runs
    // (build_direct_batches), one per member in op order; same grow-only rule.
    direct_batch_args: Option<wgpu::Buffer>,
    direct_batch_args_cap: u64,
    direct_batch_frames: u32,

    // GPU-driven rendering (docs/gpu-culling-and-depth-plan.md Stage 3): the cull compute +
    // retained scene, the GPU-driven opaque draw pipeline, and its group-1 bind group
    // (instances/records/materials, rebuilt when the cull buffers grow). Gated by
    // WGR_GPU_DRIVEN; inert until C++ registers models/instances (Stage 3b-3).
    gpu_driven_enabled: bool,
    // Per-section registration source (mesh handle + mesh-local range + variant), parallel to
    // the cull's sections table and in the same append order. The pool can relocate a mesh's
    // vertices (VB release + recreate on LOD optimisation / shape reload changes its vbase), so
    // base_vertex / first_index are re-resolved after structural mesh/model changes or pool
    // buffer generation changes. A live allocation never moves; updates/skinning rewrite only
    // content. Clean frames retain the exact previous resolution, including missing handles.
    gpu_section_src: Vec<GpuSectionSrc>,
    /// LOD-STREAM: meshes whose pool storage is evicted (handle kept, vert/index count 0).
    evicted_meshes: rustc_hash::FxHashSet<u64>,
    // PERF-SECTION-INCREMENTAL: mesh handle -> section rows naming it (built by a full refresh,
    // appended by register_model; validated against gpu_section_src on use), the meshes whose
    // resolution may have changed since, and rows registered since.
    section_mesh_rows: rustc_hash::FxHashMap<u64, Vec<u32>>,
    section_mesh_rows_valid: bool,
    section_dirty_meshes: rustc_hash::FxHashSet<u64>,
    section_dirty_rows: Vec<u32>,
    lod_residency_flags_set: bool,
    pool_split_tick: u64,
    // Address validity only: fixed source descriptors + generational mesh map.
    // 16 bytes of scalar state; no allocation, clock, per-source bit or frame scan.
    gpu_section_refresh: section_refresh::SectionRefreshValidity,
    // Diagnostic: last-reported count of sections whose mesh handle resolved to nothing
    // (stale/destroyed). u32::MAX = never reported. Logged under WGR_GPU_DEBUG when it changes.
    gpu_dbg_stale: u32,
    // MULTI_DRAW_INDIRECT_COUNT is available (desktop Vulkan/DX12; Metal lacks it). When set,
    // draw_gpu_driven trims the no-op tail via the GPU count buffer instead of dispatching the
    // full conservative capacity (3b-4).
    multi_draw_count_enabled: bool,
    // Engine-derived cull + LOD inputs (objectsZ / Camera::Left() / Scene::_lodInvWidth /
    // pixel_limit), pushed each frame from C++ (wgr_set_cull_params). Default is inert-safe
    // (draw everything at finest LOD within objects_z) until the first push.
    cull_inputs: cull::CullInputs,
    cull: cull::CullState,
    gpu_pipeline: wgpu::RenderPipeline,
    /// REN-OBJ-004: the main-view colour pipeline with the forced early depth test and depth
    /// writes off; Some only under WGR_OBJECT_EARLY_Z=1 on a device that supports it, and then
    /// it replaces gpu_pipeline for the prepassed main-view draw only.
    gpu_pipeline_early: Option<wgpu::RenderPipeline>,
    // RFG-188: double-sided twins for the cutout variant (None = WGR_CROWN_DOUBLE_SIDED=0).
    gpu_pipeline_cutout: Option<wgpu::RenderPipeline>,
    gpu_pipeline_early_cutout: Option<wgpu::RenderPipeline>,
    /// OBJ-DEPTH-EQUAL: the depth refill (prepass shader, compare Greater) and its double-sided twin.
    gpu_prepass_refill: Option<wgpu::RenderPipeline>,
    /// OBJ-DEPTH-EQUAL SPLIT-DRAW: the pre-EQUAL early colour pipelines (forced early depth, GreaterEqual, no
    /// depth write) for the instances the prepass cull left out, and the double-sided twin.
    gpu_pipeline_early_ge: Option<wgpu::RenderPipeline>,
    gpu_pipeline_early_ge_cutout: Option<wgpu::RenderPipeline>,
    gpu_prepass_refill_cutout: Option<wgpu::RenderPipeline>,
    gpu_prepass_pipeline_cutout: Option<wgpu::RenderPipeline>,
    gpu_reflection_pipeline_cutout: Option<wgpu::RenderPipeline>,
    // The double-sided twins above serve Enfusion crowns only: every other cutout section's
    // back faces are discarded in the fragment shader anyway (cutout_back_face_rejected, crown
    // bit 0x2000 of far_normals). Until a crown section is registered the cutout variant is
    // drawn with the culled pipeline: same picture, no rasterised-then-discarded back faces.
    // Measured 2026-11-06 (ptree-1s-ce93020, Everon, no crowns): -2.4 ms at the forest edge with
    // generated trees, -1.2 ms with the stock ones; the pictures identical. Counts registered
    // crown sections (append-only, like the models).
    crown_sections: u32,
    // Mirrored-view variant of gpu_pipeline. Reflection reverses triangle winding, so it
    // deliberately uses the opposite front face while retaining back-face culling.
    gpu_reflection_pipeline: wgpu::RenderPipeline,
    // Depth+normal prepass variant of gpu_pipeline (vs_gpu / fs_gpu_prepass): writes depth +
    // the view-space normal G-buffer so the GPU-driven set participates in the prepass.
    gpu_prepass_pipeline: wgpu::RenderPipeline,
    // REN-TEMP-001T retained-path vegetation velocity twin + its group(2) resources.
    gpu_velocity_pipeline: wgpu::RenderPipeline,
    gpu_vel_layout: wgpu::BindGroupLayout,
    gpu_vel_uniform: wgpu::Buffer,
    gpu_vel_bind: Option<wgpu::BindGroup>,
    gpu_vel_bound_gen: u64,
    // GPU-driven cascade shadow depth pipeline (§6 multi-view, vs_gpu_shadow / fs_gpu_shadow):
    // the retained set cast into each cascade's depth map. Group 0 = the shadow pass UBO.
    gpu_shadow_pipeline: wgpu::RenderPipeline,
    // FOREST-TREES paired cutouts (variant 2): the culled shadow twin; None = WGR_PAIRED_CUTOUT=0.
    gpu_shadow_pipeline_paired: Option<wgpu::RenderPipeline>,
    // SHADOW-SOLID-DEPTH-ONLY: variant 0 (solid) without a fragment stage (cull::shadow_solid_depth_only).
    gpu_shadow_pipeline_solid: wgpu::RenderPipeline,
    gpu_rsm_pipeline: wgpu::RenderPipeline, // REN-GI-002: the sun proxy
    sun_dir: glam::Vec3,                   // unit direction TO the sun (sky runtime)
    // VEG-SWAY-SHADOW: this frame's sway lanes (frame.foliaged, frame.foliagee) for ShadowPassUbo.
    shadow_sway: [[f32; 4]; 2],
    // SEASON-LEAVES (wgr_set_leaf_season): the share of a generated tree's leaves the season has
    // taken (0 = the summer crown; frame.relief.z for the views, ShadowPassUbo.cam_pos.w for the
    // casters) and how far the rest have coloured (frame.relief.w, colour pass only).
    leaf_loss: f32,
    leaf_turn: f32,
    gpu_group1_layout: wgpu::BindGroupLayout,
    gpu_group1_bind: Option<wgpu::BindGroup>,
    gpu_reflection_group1_bind: Option<wgpu::BindGroup>,
    // Color-pass draw bind (instances + the OCCLUSION view's records + materials). Same layout
    // as gpu_group1_bind, only the records differ (the occlusion-culled color set vs the main
    // prepass set). None when occlusion is off; then the color draw reuses gpu_group1_bind.
    gpu_color_group1_bind: Option<wgpu::BindGroup>,
    // Per-cascade group-1 draw binds (instances + THAT cascade's records + materials). Parallel
    // to the cull's shadow views; rebuilt with gpu_group1_bind when a shared buffer grows.
    gpu_shadow_group1: Vec<Option<wgpu::BindGroup>>,

    // Cull-sphere DEBUG pass (ImGui Culling tab): instanced line-list wireframe of every
    // retained instance's frustum-cull sphere. Bind = instances + models; rebuilt with
    // gpu_group1_bind when a buffer grows.
    cull_debug_pipeline: wgpu::RenderPipeline,
    cull_debug_layout: wgpu::BindGroupLayout,
    cull_debug_bind: Option<wgpu::BindGroup>,

    meshes: SlotMap<MeshKey, Mesh>,
    // RFG-127: retained meshes with byte-identical geometry share one pool allocation.
    shared_meshes: SharedMeshes,
}

// RFG-127: content-keyed sharing of static mesh geometry. A Reforger prefab's colour variants
// (RFG-121, 402 on Everon) are each their own model with the SAME vertices and indices, and every
// one used to take its own copy in the pool -- enough to push the vertex buffer from 1088 MB to
// 2176 MB, whose doubling step (old + new live during the copy) then intermittently failed on an
// 8 GB card: an invalid `wgr_geo_pool_vbuf` and a black frame. Only the retained static path
// opts in (`mesh_create_shared`); a mesh that is ever rewritten in place (`mesh_update`) is
// created unshared, and an update aimed at a shared one is refused rather than written into a
// twin. WGR_MESH_DEDUP=0 turns it off.
type MeshContentKey = [u64; 4];

#[derive(Default)]
struct SharedMeshes {
    by_content: std::collections::HashMap<MeshContentKey, (MeshAlloc, u32)>,
    of_mesh: std::collections::HashMap<MeshKey, MeshContentKey>,
    hits: u64,
    saved_bytes: u64,
    reported_hits: u64,
}

fn mesh_dedup_enabled() -> bool {
    static ON: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    *ON.get_or_init(|| std::env::var("WGR_MESH_DEDUP").as_deref() != Ok("0"))
}

// Two independent 64-bit word hashes plus both counts: a false match would draw one model's
// triangles as another's, so the key is wide rather than fast-and-hopeful.
fn mesh_content_key(verts: &[WgrMeshVertex], indices: &[u32]) -> MeshContentKey {
    fn words(bytes: &[u8], mut f: impl FnMut(u64)) {
        let mut chunks = bytes.chunks_exact(8);
        for c in &mut chunks {
            f(u64::from_le_bytes(c.try_into().unwrap()));
        }
        let rest = chunks.remainder();
        if !rest.is_empty() {
            let mut w = [0u8; 8];
            w[..rest.len()].copy_from_slice(rest);
            f(u64::from_le_bytes(w));
        }
    }
    let (mut a, mut b) = (0x243f_6a88_85a3_08d3u64, 0x1319_8a2e_0370_7344u64);
    for bytes in [bytemuck::cast_slice::<WgrMeshVertex, u8>(verts), bytemuck::cast_slice::<u32, u8>(indices)] {
        words(bytes, |w| {
            a = (a.rotate_left(5) ^ w).wrapping_mul(0x51_7cc1_b727_220a_95);
            let mut z = w ^ b;
            z = (z ^ (z >> 30)).wrapping_mul(0xbf58_476d_1ce4_e5b9);
            z = (z ^ (z >> 27)).wrapping_mul(0x94d0_49bb_1331_11eb);
            b = (b.rotate_left(17) ^ z ^ (z >> 31)).wrapping_add(0x9e37_79b9_7f4a_7c15);
        });
    }
    [a, b, verts.len() as u64, indices.len() as u64]
}

#[test]
fn mesh_content_key_separates_geometry_and_matches_copies() {
    let v = |x: f32| {
        let mut m: WgrMeshVertex = bytemuck::Zeroable::zeroed();
        m.pos.x = x;
        m
    };
    let a = mesh_content_key(&[v(1.0), v(2.0), v(3.0)], &[0, 1, 2]);
    assert_eq!(a, mesh_content_key(&[v(1.0), v(2.0), v(3.0)], &[0, 1, 2]));
    assert_ne!(a, mesh_content_key(&[v(1.0), v(2.0), v(3.5)], &[0, 1, 2]));
    assert_ne!(a, mesh_content_key(&[v(1.0), v(2.0), v(3.0)], &[0, 2, 1]));
}

/// A BC bake whose blocks are being read back for the disk cache (gfx3d/si_bc.rs).
struct SiCachePending {
    key: u64,
    info: si_impostor::SiInfo,
    bufs: [wgpu::Buffer; 4],
    done: std::sync::Arc<std::sync::atomic::AtomicU32>,
}

/// STREAM-HITCH probe (WGR_PIPELINE_TIMING=1): a lazily created pipeline is compiled on the render
/// thread mid-frame; log every creation with its cost.
struct PipelineCreateTimer(&'static str, std::time::Instant, String);
impl PipelineCreateTimer {
    fn new(kind: &'static str) -> Self { Self(kind, std::time::Instant::now(), String::new()) }
    /// ROAD-LOAD: the key, so a slow compile says WHICH variant was late (a road is `offset: Decal`).
    fn keyed(kind: &'static str, key: impl std::fmt::Debug) -> Self {
        Self(kind, std::time::Instant::now(), format!(" {key:?}"))
    }
}
impl Drop for PipelineCreateTimer {
    fn drop(&mut self) {
        static ON: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
        let ms = self.1.elapsed().as_secs_f64() * 1e3;
        let on = *ON.get_or_init(|| std::env::var_os("WGR_PIPELINE_TIMING").is_some());
        if on {
            eprintln!("[wgr] pipeline created at runtime: {} {ms:.1} ms{}", self.0, self.2);
        }
        // eprintln reaches nothing in the windowed game, so a slow compile (or every one with
        // WGR_PIPELINE_TIMING) also goes to the log file, through Gfx3d::prepare's queued_log.
        if on || ms >= SLOW_PIPELINE_MS {
            let thread = std::thread::current().name().unwrap_or("?").to_string();
            if let Ok(mut q) = PIPELINE_TIMING_LOG.lock() {
                if q.len() < 64 {
                    q.push(format!("pipeline created at runtime: {} {ms:.1} ms on thread {thread}{}", self.0, self.2));
                }
            }
        }
    }
}
/// ROAD-LOAD: colour draws left out because their pipeline set was still compiling, since the
/// last report (all, and the OnSurface ones -- roads and decals). Reported by
/// `report_pipeline_waits`; a run whose pipelines were all ready logs nothing.
static PIPE_WAIT_DRAWS: std::sync::atomic::AtomicU64 = std::sync::atomic::AtomicU64::new(0);
static PIPE_WAIT_SURFACE_DRAWS: std::sync::atomic::AtomicU64 = std::sync::atomic::AtomicU64::new(0);
/// A runtime pipeline compile at least this long is always logged (PipelineCreateTimer).
const SLOW_PIPELINE_MS: f64 = 40.0;
static PIPELINE_TIMING_LOG: std::sync::Mutex<Vec<String>> = std::sync::Mutex::new(Vec::new());

/// The pipelines a draw's passes use: its colour key, the prepassed colour twin (write-off) or
/// MAT-053's solid-texel write, and its prepass. The one list both the builder and the
/// readiness gate read, so they cannot disagree.
fn required_pipelines(d: &WgrDraw3D, skinned: bool) -> ([Option<PipelineKey>; 2], Option<PrepassKey>) {
    let key = PipelineKey::from_draw(d, skinned);
    if key.prepassed() {
        (
            [Some(key), Some(key.with_write_off())],
            Some(PrepassKey { skinned, alpha_ref_bits: key.alpha_ref_bits, solid_blend: false }),
        )
    } else if draw_solid_blend_prepassed(d) {
        (
            [Some(key), Some(solid_blend_write_key(key))],
            Some(PrepassKey { skinned, alpha_ref_bits: SOLID_BLEND_ALPHA.to_bits(), solid_blend: true }),
        )
    } else {
        ([Some(key), None], None)
    }
}

// PERF-PIPE-ASYNC (2026-10-20). Object pipelines are built lazily, one variant per new
// (blend, depth, offset, cutout threshold, ...) combination, and the cutout threshold is a
// pipeline constant -- so every Reforger material with its own AlphaTest value meant two or three
// fresh compiles, 30-80 ms each, on the render thread in the middle of a frame: 16 of them
// (405 ms) on one 15 m/s Durras flight, the largest render-side hitch once the shore field was
// fixed. They now compile on two background threads; a draw whose set is not ready yet is
// simply not drawn (a newly streamed object appears a few frames later instead of freezing the
// frame). The pipelines built are the same ones. WGR_PIPELINE_ASYNC=0 = compile in place.
/// Background pipeline compiles must not take a core from the main or render thread.
fn below_normal_priority() {
    #[cfg(windows)]
    {
        #[link(name = "kernel32")]
        unsafe extern "system" {
            fn GetCurrentThread() -> *mut core::ffi::c_void;
            fn SetThreadPriority(thread: *mut core::ffi::c_void, priority: i32) -> i32;
        }
        // THREAD_PRIORITY_BELOW_NORMAL
        unsafe { SetThreadPriority(GetCurrentThread(), -1) };
    }
}

/// PIPE-WARM-WAIT (2026-12-01): object pipelines queued or being compiled, all renderers together.
/// Raised in `PipeWorker::submit`, lowered when a worker has built a job or a closing queue drops
/// it. The mission loading screen waits on it (`wgr_pipelines_pending`): after a `shader3d.wgsl`
/// change every variant misses the Vulkan cache, and a draw without its pipeline is left out, so
/// the first mission start showed half the world -- the MGS4 RAY body among it -- for 2 minutes.
pub(crate) static PIPE_PENDING: std::sync::atomic::AtomicUsize = std::sync::atomic::AtomicUsize::new(0);
/// PIPE-WARM-WAIT: while set (the loading screen is waiting), the extra boost workers compile too.
pub(crate) static PIPE_BOOST: std::sync::atomic::AtomicBool = std::sync::atomic::AtomicBool::new(false);

fn pipe_job_count(job: &PipeJob) -> usize {
    job.mains.len() + job.prepass.len()
}

/// PIPE-WARM-WAIT: workers beyond the two everyday ones, used only while PIPE_BOOST is set.
/// `WGR_PIPELINE_BOOST_WORKERS` overrides (0 = none); default half the hardware threads minus two,
/// at most six (24 threads -> 6, 8 in all).
fn pipe_boost_workers() -> usize {
    if let Ok(v) = std::env::var("WGR_PIPELINE_BOOST_WORKERS") {
        if let Ok(n) = v.trim().parse::<usize>() {
            return n.min(32);
        }
    }
    let threads = std::thread::available_parallelism().map_or(4, |n| n.get());
    (threads / 2).saturating_sub(2).min(6)
}

fn pipe_async_enabled() -> bool {
    static ON: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    *ON.get_or_init(|| std::env::var("WGR_PIPELINE_ASYNC").as_deref() != Ok("0"))
}

struct PipeJob {
    ctx: PipeCtx,
    device: wgpu::Device,
    mains: Vec<PipelineKey>,
    prepass: Vec<PrepassKey>,
    /// ROAD-LOAD: queued at start-up from the key list, not by a draw (see PipelinePrewarm).
    prewarm: bool,
}

struct PipeDone {
    mains: Vec<(PipelineKey, wgpu::RenderPipeline)>,
    prepass: Vec<(PrepassKey, wgpu::RenderPipeline)>,
    prewarm: bool,
}

/// ROAD-LOAD: the workers' job queue. A job a draw is waiting for (`urgent`) is always taken
/// before a start-up prewarm job (`warm`); a draw that wants a key still sitting in `warm` moves
/// that job to the front of `urgent` (`promote`).
#[derive(Default)]
struct PipeQueue {
    urgent: std::collections::VecDeque<PipeJob>,
    warm: std::collections::VecDeque<PipeJob>,
    closed: bool,
}

struct PipeWorker {
    queue: std::sync::Arc<(std::sync::Mutex<PipeQueue>, std::sync::Condvar)>,
    done_rx: std::sync::mpsc::Receiver<PipeDone>,
    pending_main: rustc_hash::FxHashSet<PipelineKey>,
    pending_prepass: rustc_hash::FxHashSet<PrepassKey>,
}

impl PipeWorker {
    fn new() -> Self {
        let (done_tx, done_rx) = std::sync::mpsc::channel::<PipeDone>();
        let queue = std::sync::Arc::new((std::sync::Mutex::new(PipeQueue::default()), std::sync::Condvar::new()));
        // PIPE-WARM-WAIT: two everyday workers as before, plus boost workers that only take jobs while
        // the loading screen waits (PIPE_BOOST); in play they sleep, so a running game keeps two.
        let boost = pipe_boost_workers();
        for index in 0..2 + boost {
            let boost_only = index >= 2;
            let queue = queue.clone();
            let done_tx = done_tx.clone();
            let name = if boost_only { "wgr-pipeline-boost" } else { "wgr-pipeline" };
            let _ = std::thread::Builder::new().name(name.into()).spawn(move || {
                below_normal_priority();
                loop {
                    // The lock is held only to take a job; a closed queue (renderer gone) ends it.
                    let job = {
                        let (lock, ready) = &*queue;
                        let Ok(mut q) = lock.lock() else { return };
                        loop {
                            if q.closed {
                                return;
                            }
                            let may_take =
                                !boost_only || PIPE_BOOST.load(std::sync::atomic::Ordering::Relaxed);
                            if may_take {
                                if let Some(job) = q.urgent.pop_front().or_else(|| q.warm.pop_front()) {
                                    break job;
                                }
                            }
                            // A boost worker cannot be woken by the flag itself: it looks again often.
                            q = if boost_only {
                                match ready.wait_timeout(q, std::time::Duration::from_millis(100)) {
                                    Ok((q, _)) => q,
                                    Err(_) => return,
                                }
                            } else {
                                match ready.wait(q) {
                                    Ok(q) => q,
                                    Err(_) => return,
                                }
                            };
                        }
                    };
                    let count = pipe_job_count(&job);
                    let done = PipeDone {
                        mains: job.mains.iter().map(|&k| (k, build_main_pipeline(&job.ctx, &job.device, k))).collect(),
                        prepass: job
                            .prepass
                            .iter()
                            .map(|&k| (k, build_prepass_pipeline(&job.ctx, &job.device, k)))
                            .collect(),
                        prewarm: job.prewarm,
                    };
                    PIPE_PENDING.fetch_sub(count, std::sync::atomic::Ordering::AcqRel);
                    if done_tx.send(done).is_err() {
                        return;
                    }
                }
            });
        }
        Self { queue, done_rx, pending_main: Default::default(), pending_prepass: Default::default() }
    }

    fn submit(&mut self, job: PipeJob) {
        let (lock, ready) = &*self.queue;
        if let Ok(mut q) = lock.lock() {
            PIPE_PENDING.fetch_add(pipe_job_count(&job), std::sync::atomic::Ordering::AcqRel);
            if job.prewarm {
                q.warm.push_back(job);
            } else {
                q.urgent.push_back(job);
            }
            ready.notify_one();
        }
    }

    /// ROAD-LOAD: a draw needs these keys now; any prewarm job holding one of them jumps the queue.
    fn promote(&mut self, mains: &[PipelineKey], prepass: &[PrepassKey]) {
        let (lock, _) = &*self.queue;
        let Ok(mut q) = lock.lock() else { return };
        let q = &mut *q;
        let mut i = 0;
        while i < q.warm.len() {
            let hit = q.warm[i].mains.iter().any(|k| mains.contains(k))
                || q.warm[i].prepass.iter().any(|k| prepass.contains(k));
            if hit {
                if let Some(job) = q.warm.remove(i) {
                    q.urgent.push_front(job);
                }
            } else {
                i += 1;
            }
        }
    }
}

impl Drop for PipeWorker {
    fn drop(&mut self) {
        let (lock, ready) = &*self.queue;
        if let Ok(mut q) = lock.lock() {
            q.closed = true;
            let dropped: usize = q.urgent.iter().chain(q.warm.iter()).map(pipe_job_count).sum();
            PIPE_PENDING.fetch_sub(dropped, std::sync::atomic::Ordering::AcqRel);
            q.urgent.clear();
            q.warm.clear();
        }
        ready.notify_all();
    }
}

/// Everything the object pipeline builders read, cloned out of Gfx3d (wgpu handles are
/// reference-counted) so a variant can also be compiled off the render thread (PERF-PIPE-ASYNC).
#[derive(Clone)]
struct PipeCtx {
    shader: wgpu::ShaderModule,
    plain_layout: wgpu::PipelineLayout,
    skinned_layout: wgpu::PipelineLayout,
    surface_format: wgpu::TextureFormat,
    sample_count: u32,
    foliage_a2c: bool,
    vbuf_attrs: [wgpu::VertexAttribute; 6],
    skin_attrs: [wgpu::VertexAttribute; 2],
}

fn build_main_pipeline(ctx: &PipeCtx, device: &wgpu::Device, key: PipelineKey) -> wgpu::RenderPipeline {
    let _pipe_timer = PipelineCreateTimer::keyed("main", key);

    let module = &ctx.shader;
    let (vs_entry, layout) = if key.skinned {
        ("vs_skinned", &ctx.skinned_layout)
    } else {
        ("vs_main", &ctx.plain_layout)
    };

    let vbuf_layout = Some(wgpu::VertexBufferLayout {
        array_stride: std::mem::size_of::<WgrMeshVertex>() as wgpu::BufferAddress,
        step_mode: wgpu::VertexStepMode::Vertex,
        attributes: &ctx.vbuf_attrs,
    });
    let skin_layout = Some(wgpu::VertexBufferLayout {
        array_stride: 8,
        step_mode: wgpu::VertexStepMode::Vertex,
        attributes: &ctx.skin_attrs,
    });
    let plain_buffers = [vbuf_layout.clone()];
    let skinned_buffers = [vbuf_layout, skin_layout];
    let buffers: &[Option<wgpu::VertexBufferLayout>] = if key.skinned {
        &skinned_buffers
    } else {
        &plain_buffers
    };

    // WgrDepthMode: 0 none, 1 test (no write), 2 test + write.
    let (test, mut write) = match key.depth {
        0 => (false, false),
        1 => (true, false),
        _ => (true, true),
    };
    // Prepassed opaque draws in the colour pass keep GreaterEqual but stop writing:
    // the prepass already holds the frontmost depth (decision 2). GreaterEqual (not
    // Equal) is robust to any sub-ULP VS drift; write-off just removes redundant writes.
    if key.depth_write_off {
        write = false;
    }
    // Shadows still use DepthBiasState (works well enough for them: drawn
    // depth-test-no-write on the surface). Decal/ZBias overlays instead bias in
    // the vertex shader (depth_bias below) — DepthBiasState's constant term is
    // unreliable / a no-op on float depth formats, so it did nothing for close
    // UI (notebook) and coplanar sign overlays.
    // Reversed-Z: nearer = larger depth, so a toward-camera bias is positive
    // (the forward-Z code used negatives). DepthBiasState's constant term is a
    // no-op on this backend's float depth anyway, but keep the sign correct for
    // formats/GPUs where it does apply.
    let bias = match key.offset {
        Offset::Shadow => wgpu::DepthBiasState {
            constant: 64,
            slope_scale: 1.0,
            clamp: 0.0,
        },
        _ => wgpu::DepthBiasState::default(),
    };

    // Vertex-shader depth bias in [0,1] NDC depth. WGR_DECAL_SCALE / WGR_ZBIAS_SCALE
    // multiply the base unit; ZBias also scales with its 1..3 level.
    const DEPTH_BIAS_UNIT: f32 = 1.0e-5;

    // DECAL is now a SEPARATE unit, because the ndc-squared fix silently rescaled it by four
    // orders of magnitude and nobody adjusted the constant to match.
    //
    // The history: the bias used to be a constant NDC offset. Under reversed-Z, depth is
    // near/z, so a constant NDC offset is a distance-DEPENDENT world pull — it dragged a road
    // ~95 m forward at 1 km and 716 m at 3 km, which is why roads appeared through mountains.
    // The fix multiplied by ndc squared, which is correct in SHAPE: it makes the pull a
    // constant in WORLD space. But it changed the magnitude at the same time, and the constant
    // was left at the value that had been tuned for the old meaning.
    //
    // With the ndc-squared form the world-space pull is `depth_bias * near`. This file's own
    // calibration comment upstream uses near = 0.1 m, so 1.0e-5 buys 1.0e-6 m — ONE MICRON.
    // That is not a small bias, it is no bias: the previous session traded a 716 m over-pull
    // for zero, which is exactly why applying it did not fix the see-through and why the road
    // agent's census found the mechanism still live.
    //
    // 5.0e-2 * 0.1 m = 0.005 m, which is ZRoadEpsilon (EngineWgpu.hpp:104) — the same
    // world-space lift GL33 and the CPU path give a road at ClipShape.cpp:240, and which wgpu
    // loses because GGpuTerrainConform makes the GPU conform pin the vertex flat
    // (shader3d.wgsl:295 assigns world_pos.y and discards pos.y). So this is not a tuned
    // magic number; it restores the documented parity value the wgpu path dropped.
    //
    // WGR_DECAL_SCALE still scales it, and now that env_f32 accepts 0 (see above) the
    // ablation arm works for the first time: WGR_DECAL_SCALE=0 is genuinely no bias, and
    // WGR_DECAL_SCALE=0.0002 reproduces the old 1e-5 behaviour for an A/B.
    //
    // ZBias is deliberately LEFT ALONE at the old unit even though the ndc-squared change
    // nulled it by the same factor. It plausibly has the identical defect — but it is applied
    // to coplanar geometry all over every world at three different levels, and correcting it
    // 5000x blind, on a night with no way to check for z-fighting across that surface area,
    // risks trading one reported bug for an unreported one on content nobody is looking at.
    // It needs its own measurement. Recorded rather than fixed.
    const DECAL_BIAS_UNIT: f32 = 5.0e-2;
    let depth_bias = match key.offset {
        Offset::Decal => decal_scale() * DECAL_BIAS_UNIT,
        Offset::ZBias(level) => level as f32 * zbias_scale() * DEPTH_BIAS_UNIT,
        _ => 0.0,
    } as f64;

    let alpha_ref = f32::from_bits(key.alpha_ref_bits) as f64;
    let is_shadow = if key.blend == WgrBlend::Shadow as u8 {
        1.0
    } else {
        0.0
    };
    // HDR path: the scene color target is Rgba16Float only when the HDR pipeline
    // is on, so it doubles as the `linear` shading signal (decode + no clamp).
    let linear = if ctx.surface_format == wgpu::TextureFormat::Rgba16Float {
        1.0
    } else {
        0.0
    };
    // Alpha-to-coverage for this pipeline: cutout foliage (opaque blend, alpha_ref > 0), not
    // the shadow-darken pass, and only under MSAA. Drives the shader's coverage path and the
    // pipeline's alpha_to_coverage_enabled below.
    let a2c = ctx.foliage_a2c && key.blend == WgrBlend::Opaque as u8 && alpha_ref > 0.0;
    // Alpha-blended draws (glass canopies) are flagged so the shared shading damps their diffuse
    // sky-irradiance ambient — a transparent surface isn't a diffuse reflector, and a full sky
    // wash blows out cockpit glass (and spikes auto-exposure). Only Alpha; Additive effects and
    // the opaque/cutout GPU-driven set stay at the default 0.
    let translucent = if key.blend == WgrBlend::Alpha as u8 {
        1.0
    } else {
        0.0
    };
    let constants = [
        ("alpha_ref", alpha_ref),
        ("is_shadow", is_shadow),
        ("depth_bias", depth_bias),
        ("linear", linear),
        ("a2c", if a2c { 1.0 } else { 0.0 }),
        ("foliage_screen_ao", foliage_screen_ao() as f64),
        ("far_crown_shadow_budget", far_crown_shadow().0 as f64),
        ("far_crown_shadow_tent", far_crown_shadow_tent_signed() as f64),
        ("blend_section_screen_ao", blend_section_screen_ao() as f64),
        ("count_fragments", count_fragments() as f64),
        ("translucent", translucent),

        ("emissive_night", emissive_night() as f64),
        ("cutout_mip_alpha", colour_pipeline_mip_alpha(&key)),
        ("pixel_lift", road_pixel_lift() as f64),
        (
            "alpha_kill_door",
            if std::env::var("WGR_ALPHA_KILL_DOOR").map(|v| v != "0").unwrap_or(false) {
                1.0
            } else {
                0.0
            },
        ),
        (
            "road_kill_door",
            if std::env::var("WGR_ROAD_KILL_DOOR").map(|v| v != "0").unwrap_or(false) {
                1.0
            } else {
                0.0
            },
        ),
        ("pixel_lift_max_frac", road_pixel_lift_max_frac() as f64),
        ("pixel_lift_per_m", road_pixel_lift_per_m() as f64),
    ];
    // OnSurface (Offset::Decal) draws on the plain path take the frag_depth-writing twin
    // so the road hugs the terrain at every PIXEL (WGR_ROAD_PIXEL_CONFORM). Plain only:
    // fs_surface reads `objects`-conformed varyings and the heightmap group, and the
    // skinned pipeline binds the bone palette at that slot; roads are never skinned.
    // Everything else keeps fs_main and its early-Z. Decal draws are never prepassed
    // (PipelineKey::prepassed requires Offset::None), so no prepass twin has to agree.
    let fs_entry = if key.offset == Offset::Decal && !key.skinned && road_pixel_conform() {
        "fs_surface"
    } else if !write && object_early_z() {
        // REN-OBJ-004: prepassed (write-off) colour draws test depth before shading.
        "fs_main_early"
    } else {
        "fs_main"
    };

    // Shadow draws exclude already-shadowed pixels via the stencil: test EQUAL
    // 0 (stencil is cleared to 0 each segment; opaque geometry leaves it 0) and
    // INCR on pass, so the first shadow polygon over a pixel darkens it and any
    // overlapping ones fail the test. Non-shadow pipelines leave the stencil
    // untouched (default = disabled).
    let stencil = if key.blend == WgrBlend::Shadow as u8 {
        let face = wgpu::StencilFaceState {
            compare: wgpu::CompareFunction::Equal,
            fail_op: wgpu::StencilOperation::Keep,
            depth_fail_op: wgpu::StencilOperation::Keep,
            pass_op: wgpu::StencilOperation::IncrementClamp,
        };
        wgpu::StencilState {
            front: face,
            back: face,
            read_mask: 0xff,
            write_mask: 0xff,
        }
    } else {
        wgpu::StencilState::default()
    };

    let pipeline = device.create_render_pipeline(&wgpu::RenderPipelineDescriptor {
        label: Some("wgr_3d_pipeline"),
        layout: Some(layout),
        vertex: wgpu::VertexState {
            module,
            entry_point: Some(vs_entry),
            compilation_options: wgpu::PipelineCompilationOptions {
                constants: &constants,
                ..Default::default()
            },
            buffers,
        },
        primitive: wgpu::PrimitiveState {
            topology: wgpu::PrimitiveTopology::TriangleList,
            front_face: wgpu::FrontFace::Cw,
            // WGR_NO_CULL=1 disables backface culling on the object pipelines.
            // Diagnostic only: a single-sided face whose winding the loader got
            // backwards is INVISIBLE, and from inside a cockpit that reads as a
            // transparent airframe rather than as missing geometry. One run with
            // this set separates "not drawn because culled" from every other
            // reason a surface can fail to appear. Per-draw `double_sided`
            // (Enfusion `Cull none`) takes the same no-cull variant.
            cull_mode: if key.double_sided
                || std::env::var("WGR_NO_CULL").map(|v| v != "0").unwrap_or(false) {
                None
            } else {
                Some(wgpu::Face::Back)
            },
            ..Default::default()
        },
        depth_stencil: Some(wgpu::DepthStencilState {
            format: depth_format(device),
            depth_write_enabled: Some(write),
            depth_compare: Some(if test {
                // Reversed-Z (see shader3d.wgsl): nearer geometry has the larger
                // depth value, so the "keep closer" test is GreaterEqual.
                wgpu::CompareFunction::GreaterEqual
            } else {
                wgpu::CompareFunction::Always
            }),
            stencil,
            bias,
        }),
        multisample: wgpu::MultisampleState {
            count: ctx.sample_count,
            alpha_to_coverage_enabled: a2c,
            ..Default::default()
        },
        fragment: Some(wgpu::FragmentState {
            module,
            entry_point: Some(fs_entry),
            compilation_options: wgpu::PipelineCompilationOptions {
                constants: &constants,
                ..Default::default()
            },
            targets: &[Some(wgpu::ColorTargetState {
                format: ctx.surface_format,
                blend: Gfx3d::blend_state(key.blend),
                write_mask: wgpu::ColorWrites::ALL,
            })],
        }),
        multiview_mask: None,
        cache: crate::pipeline_cache::get(&device),
    });
    pipeline
}


// Create the depth+normal prepass pipeline for `key` if absent. Reuses the colour
// pass' VS entry + pipeline layout + vertex buffers + override constants (VS parity
// is load-bearing — see the plan's hazards), writes depth GreaterEqual/write-ON and
// the view-space normal into NORMAL_FORMAT via fs_prepass. All prepassed draws have
// offset None, so depth_bias is 0 here, matching their colour VS exactly.
fn build_prepass_pipeline(ctx: &PipeCtx, device: &wgpu::Device, key: PrepassKey) -> wgpu::RenderPipeline {
    let _pipe_timer = PipelineCreateTimer::keyed("prepass", key);
    let module = &ctx.shader;
    let (vs_entry, layout) = if key.skinned {
        ("vs_skinned", &ctx.skinned_layout)
    } else {
        ("vs_main", &ctx.plain_layout)
    };
    let vbuf_layout = Some(wgpu::VertexBufferLayout {
        array_stride: std::mem::size_of::<WgrMeshVertex>() as wgpu::BufferAddress,
        step_mode: wgpu::VertexStepMode::Vertex,
        attributes: &ctx.vbuf_attrs,
    });
    let skin_layout = Some(wgpu::VertexBufferLayout {
        array_stride: 8,
        step_mode: wgpu::VertexStepMode::Vertex,
        attributes: &ctx.skin_attrs,
    });
    let plain_buffers = [vbuf_layout.clone()];
    let skinned_buffers = [vbuf_layout, skin_layout];
    let buffers: &[Option<wgpu::VertexBufferLayout>] = if key.skinned {
        &skinned_buffers
    } else {
        &plain_buffers
    };
    let alpha_ref = f32::from_bits(key.alpha_ref_bits) as f64;
    // cutout_mip_alpha MUST match the colour pipeline's, or the prepass lays depth for
    // texels the colour pass discards (gpu_driven.wgsl's prepass_match rationale). A
    // blend-pass section (MAT-053) has no cutout in its colour pass, so no mip lift here.
    let mip_alpha = if key.solid_blend { 0.0 } else { cutout_mip_alpha() as f64 };
    let constants = [
        ("alpha_ref", alpha_ref),
        ("depth_bias", 0.0),
        ("cutout_mip_alpha", mip_alpha),
        ("count_fragments", count_fragments() as f64),
    ];
    // Cutout foliage under MSAA: the A2C prepass twin emits a vec4 whose .a carries coverage,
    // and the pipeline enables alpha_to_coverage so it writes depth to exactly the samples the
    // colour pass will shade. Pure-opaque prepass (alpha_ref == 0) keeps the vec2 fs_prepass,
    // and so does MAT-053's hard solid-texel test (its colour pass blends, never covers).
    let a2c = ctx.foliage_a2c && alpha_ref > 0.0 && !key.solid_blend;
    let fs_entry = if a2c { "fs_prepass_a2c" } else { "fs_prepass" };
    let pipeline = device.create_render_pipeline(&wgpu::RenderPipelineDescriptor {
        label: Some("wgr_3d_prepass_pipeline"),
        layout: Some(layout),
        vertex: wgpu::VertexState {
            module,
            entry_point: Some(vs_entry),
            compilation_options: wgpu::PipelineCompilationOptions {
                constants: &constants,
                ..Default::default()
            },
            buffers,
        },
        primitive: wgpu::PrimitiveState {
            topology: wgpu::PrimitiveTopology::TriangleList,
            front_face: wgpu::FrontFace::Cw,
            // WGR_NO_CULL=1 disables backface culling on the object pipelines.
            // Diagnostic only: a single-sided face whose winding the loader got
            // backwards is INVISIBLE, and from inside a cockpit that reads as a
            // transparent airframe rather than as missing geometry. One run with
            // this set separates "not drawn because culled" from every other
            // reason a surface can fail to appear.
            cull_mode: if std::env::var("WGR_NO_CULL").map(|v| v != "0").unwrap_or(false) {
                None
            } else {
                Some(wgpu::Face::Back)
            },
            ..Default::default()
        },
        depth_stencil: Some(wgpu::DepthStencilState {
            format: depth_format(device),
            depth_write_enabled: Some(true),
            // Reversed-Z: nearer geometry has the larger depth value.
            depth_compare: Some(wgpu::CompareFunction::GreaterEqual),
            stencil: wgpu::StencilState::default(),
            bias: wgpu::DepthBiasState::default(),
        }),
        multisample: wgpu::MultisampleState {
            count: ctx.sample_count,
            alpha_to_coverage_enabled: a2c,
            ..Default::default()
        },
        fragment: Some(wgpu::FragmentState {
            module,
            entry_point: Some(fs_entry),
            compilation_options: wgpu::PipelineCompilationOptions {
                constants: &constants,
                ..Default::default()
            },
            targets: &[Some(wgpu::ColorTargetState {
                format: NORMAL_FORMAT,
                blend: None,
                write_mask: wgpu::ColorWrites::ALL,
            })],
        }),
        multiview_mask: None,
        cache: crate::pipeline_cache::get(&device),
    });
    pipeline
}

impl Gfx3d {
    #[allow(clippy::too_many_arguments)]
    pub fn new(
        device: &wgpu::Device,
        textures: &SharedTextures,
        surface_format: wgpu::TextureFormat,
        sample_count: u32,
        composer: &mut naga_oil::compose::Composer,
        skin_bake_enabled: bool,
        indirect_enabled: bool,
        gpu_driven_enabled: bool,
        multi_draw_count_enabled: bool,
    ) -> Self {
        let shader = crate::shaders::make_module(
            device,
            composer,
            "wgr_3d_shader",
            // UMBAU-B1: per-draw group at 5 unless WGR_OBJ_GROUP_LAST=0 (shaders::shader3d_source).
            crate::shaders::shader3d_source(),
            "gfx3d/shader3d.wgsl",
        );

        // Group 0 = camera UBO + shadow map + comparison sampler. World + material
        // are per-draw storage arrays indexed by instance_index (one upload each);
        // palette is one PALETTE_SIZE-matrix block per skinned draw (dynamic offset).
        let cameras = CameraGroup::new(device);
        let conform = ConformGroup::new(device);
        let mut gi = gi::GiProbes::new(device, composer, &cameras.layout, &conform.layout);
        let ssgi = ssgi::Ssgi::new(device, composer, &cameras.layout); // REN-GI-012
        let reflect_volume = reflect_volume::ReflectVolume::new(device, composer, &cameras.layout); // REFLECT-VOL
        let world = StorageArray::new("wgr_3d_world_ssbo");
        let palette = DynUbo::new(
            device,
            "wgr_3d_palette_layout",
            (PALETTE_SIZE * std::mem::size_of::<WgrMat4>()) as u64,
            wgpu::ShaderStages::VERTEX,
        );
        let material = StorageArray::new("wgr_3d_material_ssbo");

        // DZ-003 -- 1x1 stand-in for Sky's reflection env map, so both object paths'
        // group(1) is valid before set_env_view runs (and on any frame Sky is absent).
        // Rgba16Float to match the real env target; the sampler wraps in U (the equirect
        // azimuth seam) and clamps V (the poles), same as water's.
        let dummy_env_view = device
            .create_texture(&wgpu::TextureDescriptor {
                label: Some("wgr_3d_dummy_env"),
                size: wgpu::Extent3d {
                    width: 1,
                    height: 1,
                    depth_or_array_layers: 1,
                },
                mip_level_count: 1,
                sample_count: 1,
                dimension: wgpu::TextureDimension::D2,
                format: wgpu::TextureFormat::Rgba16Float,
                usage: wgpu::TextureUsages::TEXTURE_BINDING,
                view_formats: &[],
            })
            .create_view(&wgpu::TextureViewDescriptor::default());
        let env_sampler = device.create_sampler(&wgpu::SamplerDescriptor {
            label: Some("wgr_3d_env_sampler"),
            address_mode_u: wgpu::AddressMode::Repeat,
            address_mode_v: wgpu::AddressMode::ClampToEdge,
            address_mode_w: wgpu::AddressMode::ClampToEdge,
            mag_filter: wgpu::FilterMode::Linear,
            min_filter: wgpu::FilterMode::Linear,
            mipmap_filter: wgpu::MipmapFilterMode::Linear,
            ..Default::default()
        });

        // Group 1 for the lit pipelines. Binding 1 (material) is a whole-buffer
        // read-only storage array for both pipelines, indexed by instance_index.
        // Binding 0 differs: the plain pipeline binds the world storage array (also
        // instance-indexed, whole-buffer); the skinned pipeline binds the
        // dynamic-offset bone palette UBO. `slot0_dynamic` selects between them. The
        // shadow-depth pipelines keep their own palette layout, so are unaffected.
        // SKIN-PALETTE-ARRAY: `skin_array` = the skinned layout with the palette as one read-only storage array and the
        // per-slot palette blocks at binding 12.
        let group1_layout = |label: &str, slot0_dynamic: Option<u64>, skin_array: bool| {
            let slot0 = match slot0_dynamic {
                Some(_) if skin_array => wgpu::BindingType::Buffer {
                    ty: wgpu::BufferBindingType::Storage { read_only: true },
                    has_dynamic_offset: false,
                    min_binding_size: wgpu::BufferSize::new(std::mem::size_of::<WgrMat4>() as u64),
                },
                Some(size) => wgpu::BindingType::Buffer {
                    ty: wgpu::BufferBindingType::Uniform,
                    has_dynamic_offset: true,
                    min_binding_size: wgpu::BufferSize::new(size),
                },
                None => wgpu::BindingType::Buffer {
                    ty: wgpu::BufferBindingType::Storage { read_only: true },
                    has_dynamic_offset: false,
                    min_binding_size: wgpu::BufferSize::new(std::mem::size_of::<ObjectGpu>() as u64),
                },
            };
            let mut entries = vec![
                    wgpu::BindGroupLayoutEntry {
                        binding: 0,
                        visibility: wgpu::ShaderStages::VERTEX,
                        ty: slot0,
                        count: None,
                    },
                    wgpu::BindGroupLayoutEntry {
                        binding: 1,
                        // The direct vertex path reads the foliage class from the free
                        // sun_ambient.w lane to bend legacy canopy-card normals; fs_main
                        // continues to read the same material record for shading.
                        visibility: wgpu::ShaderStages::VERTEX_FRAGMENT,
                        ty: wgpu::BindingType::Buffer {
                            ty: wgpu::BufferBindingType::Storage { read_only: true },
                            has_dynamic_offset: false,
                            min_binding_size: wgpu::BufferSize::new(MATERIAL_SIZE),
                        },
                        count: None,
                    },
                    // DZ-003: Sky's equirect reflection env map + its sampler. Read only
                    // by draws whose material named an EnvironmentMap; every other draw
                    // never samples it, so this costs one binding and nothing else.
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
                    // AST-012A mip feedback, the same buffer the GPU-driven path writes.
                    // BOTH object paths have to report or the numbers are a fiction: on
                    // perf_combat the per-draw path issues 2,093 of the 2,162 object draws,
                    // so instrumenting only the GPU-driven set would have called 878 resident
                    // textures "never sampled" when almost all of them were being sampled
                    // every frame by a shader that simply had nowhere to say so.
                    wgpu::BindGroupLayoutEntry {
                        binding: 4,
                        visibility: wgpu::ShaderStages::FRAGMENT,
                        ty: wgpu::BindingType::Buffer {
                            ty: wgpu::BufferBindingType::Storage { read_only: false },
                            has_dynamic_offset: false,
                            min_binding_size: None,
                        },
                        count: None,
                    },
                    // REFLECT-001 phase E (reflect_ssr.rs): previous frame's lit HDR image,
                    // this frame's linear view-Z (GTAO chain, textureLoad), their sampler and
                    // the reprojection params. 1x1 dummies until both exist.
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
                        ty: wgpu::BindingType::Texture {
                            sample_type: wgpu::TextureSampleType::Float { filterable: false },
                            view_dimension: wgpu::TextureViewDimension::D2,
                            multisampled: false,
                        },
                        count: None,
                    },
                    wgpu::BindGroupLayoutEntry {
                        binding: 7,
                        visibility: wgpu::ShaderStages::FRAGMENT,
                        ty: wgpu::BindingType::Sampler(wgpu::SamplerBindingType::Filtering),
                        count: None,
                    },
                    wgpu::BindGroupLayoutEntry {
                        binding: 8,
                        visibility: wgpu::ShaderStages::FRAGMENT,
                        ty: wgpu::BindingType::Buffer {
                            ty: wgpu::BufferBindingType::Uniform,
                            has_dynamic_offset: false,
                            min_binding_size: wgpu::BufferSize::new(
                                std::mem::size_of::<reflect_ssr::SsrParams>() as u64,
                            ),
                        },
                        count: None,
                    },
                    // FIRE-VEIL (fire_march.wgsl fs_fire_veil): the fire volumes' half-resolution
                    // (radiance, transmittance) and smoke distance, for the blended draws.
                    wgpu::BindGroupLayoutEntry {
                        binding: 9,
                        visibility: wgpu::ShaderStages::FRAGMENT,
                        ty: wgpu::BindingType::Texture {
                            sample_type: wgpu::TextureSampleType::Float { filterable: true },
                            view_dimension: wgpu::TextureViewDimension::D2,
                            multisampled: false,
                        },
                        count: None,
                    },
                    wgpu::BindGroupLayoutEntry {
                        binding: 10,
                        visibility: wgpu::ShaderStages::FRAGMENT,
                        ty: wgpu::BindingType::Texture {
                            sample_type: wgpu::TextureSampleType::Float { filterable: true },
                                                        view_dimension: wgpu::TextureViewDimension::D2,
                            multisampled: false,
                        },
                        count: None,
                    },
                    // R.6: the trace pass' hits (reflect_ssr_trace.wgsl), Rg32Uint, textureLoad.
                    wgpu::BindGroupLayoutEntry {
                        binding: 11,
                        visibility: wgpu::ShaderStages::FRAGMENT,
                        ty: wgpu::BindingType::Texture {
                            sample_type: wgpu::TextureSampleType::Uint,
                            view_dimension: wgpu::TextureViewDimension::D2,
                            multisampled: false,
                        },
                        count: None,
                    },
                ];
            if reflect_volume::compiled() {
                // REFLECT-VOL (reflect_volume.rs): the half-resolution volume answer for opaque
                // reflective pixels (Rgba32Uint, textureLoad), and the voxel scene's three volumes for
                // the panes' own march (sampled with binding 7's sampler). Bindings 13-16: 12 is
                // SKIN-PALETTE-ARRAY's. Off, the layout is exactly the old entries.
                let tex = |binding: u32, sample_type: wgpu::TextureSampleType, view_dimension: wgpu::TextureViewDimension| {
                    wgpu::BindGroupLayoutEntry {
                        binding,
                        visibility: wgpu::ShaderStages::FRAGMENT,
                        ty: wgpu::BindingType::Texture { sample_type, view_dimension, multisampled: false },
                        count: None,
                    }
                };
                let f3d = wgpu::TextureSampleType::Float { filterable: true };
                entries.push(tex(13, wgpu::TextureSampleType::Uint, wgpu::TextureViewDimension::D2));
                entries.push(tex(14, f3d, wgpu::TextureViewDimension::D3));
                entries.push(tex(15, f3d, wgpu::TextureViewDimension::D3));
                entries.push(tex(16, f3d, wgpu::TextureViewDimension::D3));
            }
            if skin_array {
                entries.push(wgpu::BindGroupLayoutEntry {
                    binding: 12,
                    visibility: wgpu::ShaderStages::VERTEX,
                    ty: wgpu::BindingType::Buffer {
                        ty: wgpu::BufferBindingType::Storage { read_only: true },
                        has_dynamic_offset: false,
                        min_binding_size: wgpu::BufferSize::new(4),
                    },
                    count: None,
                });
            }
            device.create_bind_group_layout(&wgpu::BindGroupLayoutDescriptor { label: Some(label), entries: &entries })
        };
        let group1_plain_layout = group1_layout("wgr_3d_group1_plain_layout", None, false);
        let group1_skinned_layout = group1_layout(
            "wgr_3d_group1_skinned_layout",
            Some((PALETTE_SIZE * std::mem::size_of::<WgrMat4>()) as u64),
            skin_palette_array(),
        );

        // Groups 2/3 are the BINDLESS object-texture array + the 8-variant sampler array
        // (docs/bindless-textures-plan.md), bound once for the whole lit-mesh + prepass;
        // the per-instance texture/sampler indices ride the material array. The shadow
        // pipelines keep their own single-texture layouts.
        // UMBAU-B1 (crate::shaders::obj_group_last): the per-draw group goes LAST (group 5, group 1
        // empty), so re-setting it per skinned draw no longer makes wgpu-core re-walk the bindless
        // array; `false` = the old order with it at group 1.
        fn obj_layouts<'a>(
            camera: &'a wgpu::BindGroupLayout,
            group1: &'a wgpu::BindGroupLayout,
            bindless: &'a wgpu::BindGroupLayout,
            samplers: &'a wgpu::BindGroupLayout,
            conform: &'a wgpu::BindGroupLayout,
        ) -> Vec<Option<&'a wgpu::BindGroupLayout>> {
            if crate::shaders::obj_group_last() {
                vec![Some(camera), None, Some(bindless), Some(samplers), Some(conform), Some(group1)]
            } else {
                vec![Some(camera), Some(group1), Some(bindless), Some(samplers), Some(conform)]
            }
        }
        let pipeline_layout = device.create_pipeline_layout(&wgpu::PipelineLayoutDescriptor {
            label: Some("wgr_3d_pipeline_layout"),
            bind_group_layouts: &obj_layouts(
                &cameras.layout,
                &group1_plain_layout,
                &textures.bindless_layout,
                &textures.sampler_array_layout,
                &conform.layout,
            ),
            immediate_size: 0,
        });
        // Skinned layout swaps the per-draw world matrix (group-1 binding 0) for the
        // bone palette; groups 0/2/3 (camera/textures/samplers) are identical.
        let skinned_layout = device.create_pipeline_layout(&wgpu::PipelineLayoutDescriptor {
            label: Some("wgr_3d_skinned_pipeline_layout"),
            bind_group_layouts: &obj_layouts(
                &cameras.layout,
                &group1_skinned_layout,
                &textures.bindless_layout,
                &textures.sampler_array_layout,
                &conform.layout,
            ),
            immediate_size: 0,
        });

        // Vertex attributes stored on the struct so pipeline variants can be
        // (re)built lazily; VertexBufferLayout only borrows them at build time.
        // Location 5 = per-vertex terrain-conform selector (0/1/2). Locations 6/7 carry
        // an optional authored tangent/binormal frame from ODOL; zero values retain the
        // derivative fallback. They stay clear of the skinned path's bone/weight inputs
        // at 3/4. Offsets are byte 32 (conform), 36 (tangent), and 48 (binormal).
        let vbuf_attrs = wgpu::vertex_attr_array![0 => Float32x3, 1 => Float32x3, 2 => Float32x2, 5 => Uint32,
                                     6 => Float32x3, 7 => Float32x3];
        // Skin buffer: 8 bytes/vertex — Uint8x4 bone indices + Unorm8x4 weights.
        let skin_attrs = wgpu::vertex_attr_array![3 => Uint8x4, 4 => Unorm8x4];

        let shadow_shader = crate::shaders::make_module(
            device,
            composer,
            "wgr_shadow_depth_shader",
            include_str!("shadow_depth.wgsl"),
            "gfx3d/shadow_depth.wgsl",
        );
        let shadow_pass_ubo = DynUbo::new(
            device,
            "wgr_shadow_pass_layout",
            std::mem::size_of::<ShadowPassUbo>() as u64,
            wgpu::ShaderStages::VERTEX,
        );
        // Per-caster data is a whole-buffer read-only storage array indexed by
        // base_instance (VERTEX only — the fragment bakes its cutout threshold), bound
        // once per pass instead of one dynamic-offset UBO slot per caster.
        let shadow_caster_layout =
            device.create_bind_group_layout(&wgpu::BindGroupLayoutDescriptor {
                label: Some("wgr_shadow_caster_layout"),
                entries: &[wgpu::BindGroupLayoutEntry {
                    binding: 0,
                    visibility: wgpu::ShaderStages::VERTEX,
                    ty: wgpu::BindingType::Buffer {
                        ty: wgpu::BufferBindingType::Storage { read_only: true },
                        has_dynamic_offset: false,
                        min_binding_size: wgpu::BufferSize::new(
                            std::mem::size_of::<ShadowCasterGpu>() as u64,
                        ),
                    },
                    count: None,
                }],
            });
        let shadow_caster_ssbo = StorageArray::new("wgr_shadow_caster_ssbo");
        // Group 4 = the terrain heightmap conform group (shared with the lit pipelines),
        // so the depth pass conforms ClipLand vegetation to the same ground per vertex.
        let shadow_layout = device.create_pipeline_layout(&wgpu::PipelineLayoutDescriptor {
            label: Some("wgr_shadow_pipeline_layout"),
            bind_group_layouts: &[
                Some(&shadow_pass_ubo.layout),
                Some(&shadow_caster_layout),
                Some(&textures.texture_layout),
                Some(&textures.sampler_layout),
                Some(&conform.layout),
            ],
            immediate_size: 0,
        });
        // Skinned depth pipelines swap the caster UBO (group 1) for the bone palette.
        // SKIN-PALETTE-ARRAY: the palette as one storage array (binding 0) + the casters' blocks (binding 12).
        let shadow_skin_layout = skin_palette_array().then(|| {
            let ro = |binding: u32, min: u64| wgpu::BindGroupLayoutEntry {
                binding,
                visibility: wgpu::ShaderStages::VERTEX,
                ty: wgpu::BindingType::Buffer {
                    ty: wgpu::BufferBindingType::Storage { read_only: true },
                    has_dynamic_offset: false,
                    min_binding_size: wgpu::BufferSize::new(min),
                },
                count: None,
            };
            device.create_bind_group_layout(&wgpu::BindGroupLayoutDescriptor {
                label: Some("wgr_shadow_skin_array_layout"),
                entries: &[ro(0, std::mem::size_of::<WgrMat4>() as u64), ro(12, 4)],
            })
        });
        let shadow_skinned_layout =
            device.create_pipeline_layout(&wgpu::PipelineLayoutDescriptor {
                label: Some("wgr_shadow_skinned_pipeline_layout"),
                bind_group_layouts: &[
                    Some(&shadow_pass_ubo.layout),
                    Some(shadow_skin_layout.as_ref().unwrap_or(&palette.layout)),
                    Some(&textures.texture_layout),
                    Some(&textures.sampler_layout),
                    Some(&conform.layout),
                ],
                immediate_size: 0,
            });

        let dummy_shadow = device.create_texture(&wgpu::TextureDescriptor {
            label: Some("wgr_shadow_dummy"),
            size: wgpu::Extent3d {
                width: 1,
                height: 1,
                depth_or_array_layers: 1,
            },
            mip_level_count: 1,
            sample_count: 1,
            dimension: wgpu::TextureDimension::D2,
            format: SHADOW_FORMAT,
            usage: wgpu::TextureUsages::TEXTURE_BINDING,
            view_formats: &[],
        });
        let dummy_shadow_view = dummy_shadow.create_view(&wgpu::TextureViewDescriptor {
            dimension: Some(wgpu::TextureViewDimension::D2Array),
            ..Default::default()
        });

        // Stand-in for frame @binding(11) before the first ensure_depth. Content is irrelevant —
        // the consumers gate on frame.gtao.x, which is 0 until the pass is enabled AND has run —
        // but the binding must exist from the first frame or every 3D pipeline fails validation.
        let dummy_ao = device.create_texture(&wgpu::TextureDescriptor {
            label: Some("wgr_gtao_dummy"),
            size: wgpu::Extent3d {
                width: 1,
                height: 1,
                depth_or_array_layers: 1,
            },
            mip_level_count: 1,
            sample_count: 1,
            dimension: wgpu::TextureDimension::D2,
            format: AO_FORMAT,
            usage: wgpu::TextureUsages::TEXTURE_BINDING,
            view_formats: &[],
        });
        let dummy_ao_view = dummy_ao.create_view(&wgpu::TextureViewDescriptor::default());

        // Stand-in for frame @binding(12) whenever no sky-visibility map exists (feature off, or
        // before the first frame that renders one). Its CONTENT matters more than the AO dummy's:
        // it is sampled with a comparison sampler, and a cleared depth texture reads 0 = "an
        // occluder at the very top of the box", i.e. everything indoors. That is why the shader
        // gates on frame.skyvis.x instead of trusting the texture — see interior_sky_reach.
        let dummy_interior_sky = device.create_texture(&wgpu::TextureDescriptor {
            label: Some("wgr_interior_sky_dummy"),
            size: wgpu::Extent3d {
                width: 1,
                height: 1,
                depth_or_array_layers: 1,
            },
            mip_level_count: 1,
            sample_count: 1,
            dimension: wgpu::TextureDimension::D2,
            format: SHADOW_FORMAT,
            usage: wgpu::TextureUsages::TEXTURE_BINDING,
            view_formats: &[],
        });
        let dummy_interior_sky_view =
            dummy_interior_sky.create_view(&wgpu::TextureViewDescriptor {
                dimension: Some(wgpu::TextureViewDimension::D2Array),
                ..Default::default()
            });

        // Compute skin bake (docs/compute-skin-bake-plan.md). group(0) = the four
        // storage buffers (source verts / skin data / palette / baked output), all
        // whole-buffer so min_binding_size is left open; group(1) = BakeParams.
        let skin_bake_shader = crate::shaders::make_module(
            device,
            composer,
            "wgr_skin_bake_shader",
            include_str!("skin_bake.wgsl"),
            "gfx3d/skin_bake.wgsl",
        );
        // Runtime-sized arrays: min_binding_size is one element (4 B for the u32 vertex/
        // skin/output arrays, 64 B for the mat4 palette). All bound whole-buffer.
        let storage_arr = |read_only: bool, min: u64| wgpu::BindingType::Buffer {
            ty: wgpu::BufferBindingType::Storage { read_only },
            has_dynamic_offset: false,
            min_binding_size: wgpu::BufferSize::new(min),
        };
        let skin_bake_layout = device.create_bind_group_layout(&wgpu::BindGroupLayoutDescriptor {
            label: Some("wgr_skin_bake_layout"),
            entries: &[
                wgpu::BindGroupLayoutEntry {
                    binding: 0,
                    visibility: wgpu::ShaderStages::COMPUTE,
                    ty: storage_arr(true, 4),
                    count: None,
                },
                wgpu::BindGroupLayoutEntry {
                    binding: 1,
                    visibility: wgpu::ShaderStages::COMPUTE,
                    ty: storage_arr(true, 4),
                    count: None,
                },
                wgpu::BindGroupLayoutEntry {
                    binding: 2,
                    visibility: wgpu::ShaderStages::COMPUTE,
                    ty: storage_arr(true, 64),
                    count: None,
                },
                wgpu::BindGroupLayoutEntry {
                    binding: 3,
                    visibility: wgpu::ShaderStages::COMPUTE,
                    ty: storage_arr(false, 4),
                    count: None,
                },
            ],
        });
        let skin_bake_params = DynUbo::new(
            device,
            "wgr_skin_bake_params",
            std::mem::size_of::<BakeParamsGpu>() as u64,
            wgpu::ShaderStages::COMPUTE,
        );
        let skin_bake_pipeline_layout =
            device.create_pipeline_layout(&wgpu::PipelineLayoutDescriptor {
                label: Some("wgr_skin_bake_pipeline_layout"),
                bind_group_layouts: &[Some(&skin_bake_layout), Some(&skin_bake_params.layout)],
                immediate_size: 0,
            });
        let skin_bake_pipeline = device.create_compute_pipeline(&wgpu::ComputePipelineDescriptor {
            label: Some("wgr_skin_bake_pipeline"),
            layout: Some(&skin_bake_pipeline_layout),
            module: &skin_bake_shader,
            entry_point: Some("main"),
            compilation_options: wgpu::PipelineCompilationOptions::default(),
            cache: crate::pipeline_cache::get(&device),
        });

        // Alpha-to-coverage for cutout foliage: needs MSAA; default-on there, WGR_FOLIAGE_A2C=0
        // opts out. Drives both the shader coverage path and alpha_to_coverage_enabled on the
        // cutout colour + prepass pipelines (per-draw and GPU-driven).
        let foliage_a2c = sample_count > 1
            && std::env::var("WGR_FOLIAGE_A2C")
                .map(|v| v != "0")
                .unwrap_or(true);

        // GPU-driven rendering (Stage 3): retained scene + cull compute + the opaque draw
        // pipeline. Groups 0/2/3 (camera, bindless textures, samplers) are shared with the
        // per-draw path; group 1 is instances/records/materials.
        let cull = cull::CullState::new(device);
        let gpu_group1_layout = cull::gpu_group1_layout(device);
        let gpu_vel_layout = device.create_bind_group_layout(&wgpu::BindGroupLayoutDescriptor {
            label: Some("wgr_gpu_velocity_group2"),
            entries: &[
                wgpu::BindGroupLayoutEntry {
                    binding: 0,
                    visibility: wgpu::ShaderStages::VERTEX_FRAGMENT,
                    ty: wgpu::BindingType::Buffer {
                        ty: wgpu::BufferBindingType::Uniform,
                        has_dynamic_offset: false,
                        min_binding_size: None,
                    },
                    count: None,
                },
                wgpu::BindGroupLayoutEntry {
                    binding: 1,
                    visibility: wgpu::ShaderStages::FRAGMENT,
                    ty: wgpu::BindingType::Texture {
                        sample_type: wgpu::TextureSampleType::Depth,
                        view_dimension: wgpu::TextureViewDimension::D2,
                        multisampled: false,
                    },
                    count: None,
                },
            ],
        });
        let gpu_vel_uniform = device.create_buffer(&wgpu::BufferDescriptor {
            label: Some("wgr_gpu_velocity_uniform"),
            size: std::mem::size_of::<crate::temporal::GpuVegVelParams>() as u64,
            usage: wgpu::BufferUsages::UNIFORM | wgpu::BufferUsages::COPY_DST,
            mapped_at_creation: false,
        });
        let gpu_velocity_pipeline = cull::build_gpu_velocity_pipeline(
            device,
            composer,
            &cameras.layout,
            &gpu_group1_layout,
            &textures.bindless_layout,
            &gpu_vel_layout,
            &conform.gpu_layout,
        );
        let (gpu_pipeline, gpu_prepass_pipeline) = cull::build_gpu_pipeline(
            device,
            composer,
            &cameras.layout,
            &gpu_group1_layout,
            &textures.bindless_layout,
            &textures.sampler_array_layout,
            &conform.gpu_layout,
            surface_format,
            sample_count,
            foliage_a2c,
            wgpu::FrontFace::Cw,
            false,
            Some(wgpu::Face::Back),
        );
        // RFG-188: the cutout variant's double-sided twins (colour + its prepass, early-Z colour,
        // planar reflection). WGR_CROWN_DOUBLE_SIDED=0 keeps every cutout single-sided.
        let crown_double_sided = std::env::var("WGR_CROWN_DOUBLE_SIDED").map(|v| v.trim() != "0").unwrap_or(true);
        let (gpu_pipeline_cutout, gpu_prepass_pipeline_cutout) = if crown_double_sided {
            let (c, p) = cull::build_gpu_pipeline(
                device,
                composer,
                &cameras.layout,
                &gpu_group1_layout,
                &textures.bindless_layout,
                &textures.sampler_array_layout,
                &conform.gpu_layout,
                surface_format,
                sample_count,
                foliage_a2c,
                wgpu::FrontFace::Cw,
                false,
                None,
            );
            (Some(c), Some(p))
        } else {
            (None, None)
        };
        let weather_gpu_pipeline = weather_cover::retained_pipeline(device, composer,
            &cameras.layout, &gpu_group1_layout, &textures.bindless_layout,
            &textures.sampler_array_layout, &conform.gpu_layout, false);
        let weather_far_gpu_pipeline = weather_cover::retained_pipeline(device, composer,
            &cameras.layout, &gpu_group1_layout, &textures.bindless_layout,
            &textures.sampler_array_layout, &conform.gpu_layout, true);
        let gpu_pipeline_early = if object_early_z() {
            Some(
                cull::build_gpu_pipeline(
                    device,
                    composer,
                    &cameras.layout,
                    &gpu_group1_layout,
                    &textures.bindless_layout,
                    &textures.sampler_array_layout,
                    &conform.gpu_layout,
                    surface_format,
                    sample_count,
                    foliage_a2c,
                    wgpu::FrontFace::Cw,
                    true,
                    Some(wgpu::Face::Back),
                ),
            )
        } else {
            None
        };
        let build_early_ge = |device: &wgpu::Device, composer: &mut naga_oil::compose::Composer, cull_face: Option<wgpu::Face>| {
            cull::build_gpu_pipeline_with(
                device,
                composer,
                &cameras.layout,
                &gpu_group1_layout,
                &textures.bindless_layout,
                &textures.sampler_array_layout,
                &conform.gpu_layout,
                surface_format,
                sample_count,
                foliage_a2c,
                wgpu::FrontFace::Cw,
                true,
                cull_face,
                false,
            )
            .0
        };
        let gpu_pipeline_early_ge = (object_early_z() && object_depth_equal())
            .then(|| build_early_ge(device, composer, Some(wgpu::Face::Back)));
        let gpu_pipeline_early_ge_cutout = (object_early_z() && object_depth_equal() && crown_double_sided)
            .then(|| build_early_ge(device, composer, None));
        let (gpu_pipeline_early, gpu_prepass_refill) = match gpu_pipeline_early {
            Some((c, r)) => (Some(c), object_depth_equal().then_some(r)),
            None => (None, None),
        };
        let gpu_pipeline_early_cutout = if object_early_z() && crown_double_sided {
            Some(
                cull::build_gpu_pipeline(
                    device,
                    composer,
                    &cameras.layout,
                    &gpu_group1_layout,
                    &textures.bindless_layout,
                    &textures.sampler_array_layout,
                    &conform.gpu_layout,
                    surface_format,
                    sample_count,
                    foliage_a2c,
                    wgpu::FrontFace::Cw,
                    true,
                    None,
                ),
            )
        } else {
            None
        };
        let (gpu_pipeline_early_cutout, gpu_prepass_refill_cutout) = match gpu_pipeline_early_cutout {
            Some((c, r)) => (Some(c), object_depth_equal().then_some(r)),
            None => (None, None),
        };
        let (gpu_reflection_pipeline, _) = cull::build_gpu_pipeline(
            device,
            composer,
            &cameras.layout,
            &gpu_group1_layout,
            &textures.bindless_layout,
            &textures.sampler_array_layout,
            &conform.gpu_layout,
            surface_format,
            // The planar target is resolution-scaled and mip-filtered before water samples
            // it. Main-scene 4x MSAA here multiplied the complete retained reflection pass for
            // no useful output quality; cutouts use their normal hard threshold at 1x.
            1,
            false,
            wgpu::FrontFace::Ccw,
            false,
            Some(wgpu::Face::Back),
        );
        let gpu_reflection_pipeline_cutout = if crown_double_sided {
            Some(
                cull::build_gpu_pipeline(
                    device,
                    composer,
                    &cameras.layout,
                    &gpu_group1_layout,
                    &textures.bindless_layout,
                    &textures.sampler_array_layout,
                    &conform.gpu_layout,
                    surface_format,
                    1,
                    false,
                    wgpu::FrontFace::Ccw,
                    false,
                    None,
                )
                .0,
            )
        } else {
            None
        };
        // GPU-driven cascade shadow depth pipeline (§6 multi-view): the retained set cast into
        // each cascade's depth map. Group 0 is the shadow pass UBO (light-VP), so it shares the
        // gpu_group1/bindless/conform layouts with the colour path.
        let gpu_shadow_pipeline = cull::build_gpu_shadow_pipeline(
            device,
            composer,
            &shadow_pass_ubo.layout,
            &gpu_group1_layout,
            &textures.bindless_layout,
            &textures.sampler_array_layout,
            &conform.gpu_layout,
        );
        // FOREST-TREES paired cutouts: the culled twin for variant 2 (WGR_PAIRED_CUTOUT=0: none).
        let gpu_shadow_pipeline_paired = if std::env::var("WGR_PAIRED_CUTOUT").map(|v| v.trim() != "0").unwrap_or(true) {
            Some(cull::build_gpu_shadow_pipeline_cull(
                device,
                composer,
                &shadow_pass_ubo.layout,
                &gpu_group1_layout,
                &textures.bindless_layout,
                &textures.sampler_array_layout,
                &conform.gpu_layout,
                Some(wgpu::Face::Back),
            ))
        } else {
            None
        };
        let gpu_shadow_pipeline_solid = cull::build_gpu_shadow_pipeline_depth_only(
            device,
            composer,
            &shadow_pass_ubo.layout,
            &gpu_group1_layout,
            &textures.bindless_layout,
            &textures.sampler_array_layout,
            &conform.gpu_layout,
        );
        let gpu_rsm_pipeline = cull::build_gpu_rsm_pipeline(
            device,
            composer,
            &shadow_pass_ubo.layout,
            &gpu_group1_layout,
            &textures.bindless_layout,
            &textures.sampler_array_layout,
            &conform.gpu_layout,
        );
        // REN-GI-011: the voxel scene's raster, on the same layouts behind its own group 0.
        gi.voxel.build_raster_pipeline(
            device,
            composer,
            &gpu_group1_layout,
            &textures.bindless_layout,
            &textures.sampler_array_layout,
            &conform.gpu_layout,
        );
        let cull_debug_layout = cull::cull_debug_layout(device);
        let cull_debug_pipeline = cull::build_cull_debug_pipeline(
            device,
            composer,
            &cameras.layout,
            &cull_debug_layout,
            surface_format,
            sample_count,
        );
        // MSAA depth resolves: built only when the scene is multisampled. Reduce the MSAA depth to
        // single-sample textures — nearest for the Hi-Z build, farthest for water's seabed depth.
        let depth_resolve =
            (sample_count > 1).then(|| DepthResolve::new(device, sample_count, false));
        let depth_resolve_far =
            (sample_count > 1).then(|| DepthResolve::new(device, sample_count, true));
        // Same MSAA-only condition: at 1x the prepass normal is already single-sample.
        let normal_resolve = (sample_count > 1).then(|| NormalResolve::new(device));
        let gtao = Gtao::new(device);
        let gtao_blur = GtaoBlur::new(device);

        let local_publication_scope = if std::env::var("WGR_GEOMETRY_LOCAL_PUBLICATION").as_deref() == Ok("1") {
            MAX_LOCAL_SHADOWS
        } else if std::env::var("WGR_GEOMETRY_LOCAL0_PUBLICATION").as_deref() == Ok("1") {
            1
        } else { 0 };
        let mut g = Gfx3d {
            mesh_ack_enabled: std::env::var("WGR_GEOMETRY_MESH_ACK").is_ok_and(|v| v == "1"),
            registered_mesh_refs_enabled: std::env::var("WGR_GEOMETRY_REGISTERED_REFS").is_ok_and(|v| v == "1"),
            mesh_ack: None,
            main_count_completion: None,
            view_applicability: None,
            count_dynamic_stamp: None,
            count_palette_stamp: None,
            cameras,
            conform,
            earth_heights: [0, 0],
            earth_cover: 0,
            lawn_earth: None,
            earth_ocean: 0,
            earth_shadow: earth_shadow::EarthShadow::new(device),
            gi,
            world,
            skin_blocks: StorageArray::new("wgr_3d_skin_blocks"),
            shadow_skin_blocks: StorageArray::new("wgr_shadow_skin_blocks"),
            shadow_skin_layout,
            shadow_skin_bind: None,
            shadow_skin_blocks_grew: false,
            palette,
            palette_content_witness: (std::env::var("WGR_GEOMETRY_PALETTE_CONTENT_WITNESS").as_deref() == Ok("1"))
                .then(|| Box::new(palette_content_witness::PaletteContentWitness::default())),
            material,
            group1_plain_layout,
            group1_skinned_layout,
            group1_plain_bind: None,
            group1_skinned_bind: None,
            env_view: dummy_env_view,
            env_sampler,
            reflect_ssr: reflect_ssr::ReflectSsr::new(device, composer),
            ssgi,
            sss_bend: sss_bend::SssBend::new(device),
            rt: rt_scene::RtScene::new(),
            rt_shadow: None,
            rt_gi: None,
            rt_posed: Vec::new(),
            rt_char_diag: [0; 8],
            skin_bake_windowed: false,
            ssr_all: ssr_all::SsrAll::new(device, composer),
            reflect_volume,
            ssr_bound: (u64::MAX, u64::MAX, u64::MAX),
            env_gen: u64::MAX,
            shader,
            plain_layout: pipeline_layout,
            skinned_layout,
            surface_format,
            sample_count,
            foliage_a2c,
            vbuf_attrs,
            skin_attrs,
            pipelines: FxHashMap::default(),
            prepass_pipelines: FxHashMap::default(),
            pipe_worker: None,
            pipe_wait_last_report: None,
            pipe_wait_reported: false,
            pipe_key_log: None,
            pipe_prewarm: None,
            depth: None,
            normal: None,
            depth_size: (0, 0),
            gpu_color_group1_bind: None,
            depth_sample_view: None,
            water_depth_view: None,
            msaa_depth_view: None,
            depth_gen: 0,
            depth_resolve,
            depth_resolve_far,
            normal_resolve,
            normal_sample_view: None,
            gtao_depth_mips: gtao_depth_mips::GtaoDepthMips::new(device),
            gtao,
            gtao_blur,
            gtao_settings: GtaoSettings::default(),
            gtao_scale: gtao_scale_from_env(),
            gtao_force_off: gtao_force_off_from_env(),
            material_debug_view: 0,
            material_debug_flags: 1 << 2, // compose Multi layers, matching the C++ default
            water_anim: [0.0, water_ripple_strength_from_env(), 0.0, 0.0],
            // MUST equal Engine::SkySettings::fogFarClose. Nothing pushes the sky settings at
            // startup -- the dev panel's Sky tab is the only caller of SetFogFarClose -- so this
            // IS the value a release build and every --no-dev run render with. A mismatch means
            // the shipped game never gets the setting the header says it has.
            fog_far: [
                fog_far_close_from_env().unwrap_or(FOG_FAR_CLOSE_DEFAULT),
                0.0,
                0.0,
                0.0,
            ],
            render_scale_lane: [0.0; 4],
            snow_surface: [0.0, -1.0, 0.0, 0.0],
            ground_weather: [0.0; 4],
            cave_lane: [0.0, 1.0, 0.0, 0.0],
            layer_fog_requested: false,
            world_max_height: f32::NAN,
            terrain_height_blocks: None,
            object_snow_enabled: std::env::var("WGR_OBJECT_SNOW").as_deref() != Ok("0"),
            snow_surface_trace: std::env::var("WGR_SNOW_SURFACE_FIXTURE").as_deref() == Ok("1"),
            snow_surface_trace_rows: 0,
            mip_feedback: MipFeedback::new(),
            mip_feedback_grew: false,
            mip_bias_override: std::env::var("WGR_MIP_BIAS")
                .ok()
                .and_then(|v| v.parse::<f32>().ok()),
            cam_gtao_proj: Vec::new(),
            cam_ssr_mats: Vec::new(),
            ui_depth: None,
            ui_depth_size: (0, 0),
            velocity_obj: None,
            hiz: hiz::HiZ::new(device),
            // GPU Hi-Z occlusion: default on when GPU-driven is on (the point of this feature),
            // opt-out via WGR_GPU_OCCLUSION=0; also toggleable live from the ImGui Culling tab.
            occlusion_enabled: gpu_driven_enabled
                && std::env::var("WGR_GPU_OCCLUSION")
                    .map(|v| v != "0")
                    .unwrap_or(true),
            occl_cur: None,
            occl_prev: None,
            shadow_pass_ubo,
            shadow_caster_ssbo,
            shadow_plan: Vec::new(),
            shadow_batch_args: None,
            shadow_batch_args_cap: 0,
            local_shadow_count: 0,
            local_shadow_first_layer: 0,
            geometry_pass_facts: if std::env::var("WGR_GEOMETRY_PAGE_FIXTURE").as_deref()==Ok("1") {
                Some(Box::new(std::cell::Cell::new(geometry_pass_facts::WgrGeometryPassFacts::new())))
            } else {None},
            geometry_shadow_cull_mask: std::cell::Cell::new(0),
            shadow_keep_mask: std::cell::Cell::new(0),
            shadow_cull_skipped_mask: std::cell::Cell::new(0),
            shadow_receiver_stamps: [None, None, None, None],
            shadow_static_receiver_stamps: [None, None, None, None],
            shadow_static: None,
            shadow_static_gen: 0,
            shadow_split_mask: std::cell::Cell::new(0),
            shadow_split_dynamic: std::cell::Cell::new(0),
            shadow_static_refresh: std::cell::Cell::new(0),
            shadow_static_key: Default::default(),
            shadow_static_stats: std::cell::Cell::new([0; 3]),
            shadow_target_draw_closed_mask: std::cell::Cell::new(0),
            local0_target_draw_closed: std::cell::Cell::new(false),
            gi_target_draw_closed: std::cell::Cell::new(false),
            gi_rsm_publication: (std::env::var("WGR_GEOMETRY_GI_RSM_PUBLICATION").as_deref() == Ok("1") ||
                std::env::var("WGR_GEOMETRY_GI_RSM_CACHED_COUNT").as_deref() == Ok("1"))
                .then(|| std::cell::Cell::new(gi_rsm_publication::GiRsmPublication::default())),
            gi_rsm_pending_view: None,
            gi_rsm_published_view: None,
            gi_rsm_cached_count: (std::env::var("WGR_GEOMETRY_GI_RSM_CACHED_COUNT").as_deref() == Ok("1"))
                .then(gi_rsm_cached_count::CachedCount::default),
            gi_rsm_publication_rows: 0,
            reflection_target_draw_closed: std::cell::Cell::new(false),
            sky0_target_draw_closed: std::cell::Cell::new(false),
            batch_sky_draw_closed_mask: std::cell::Cell::new(0),
            batch_local_draw_closed_mask: std::cell::Cell::new(0),
            local_view_key: [None; MAX_LOCAL_SHADOWS],
            local_publications: (local_publication_scope != 0).then(|| Box::new(std::array::from_fn(|_| {
                std::cell::Cell::new(local_publication::LocalTilePublication::default())
            }))),
            local_publication_scope,
            local_publication_rows: 0,
            local_cached_counts: (local_publication_scope != 0)
                .then(|| Box::new(std::array::from_fn(|_| local_cached_count::CachedCount::default()))),
            local_pose_cache: None,
            local_pose_cache_enabled: std::env::var("WGR_LOCAL_SHADOW_POSE_CACHE").is_ok_and(|v| v == "1"),
            local_pose_trace: std::env::var("WGR_LOCAL_POSE_CACHE_TRACE").is_ok_and(|v| v == "1")
                .then_some(LocalPoseTrace { plans: 0, rows: 0, last_change: None }),
            local_view_refresh: Vec::new(),
            local_cache_shape: (0, 0, 0, 0),
            local_views_rendered: 0,
            local_views_cached: 0,
            local_tile_clear: None,
            shadow_caster_layout,
            shadow_caster_bind: None,
            shadow_shader,
            shadow_layout,
            shadow_skinned_layout,
            shadow_pipelines: None,
            shadow_target: None,
            shadow_gen: 0,
            shadow_gen_rendered: std::cell::Cell::new(u64::MAX),
            dummy_shadow_view,
            dummy_ao_view,
            interior_sky: SkyVisSettings::default(),
            // ON by default so Stage 2 has volumes to read (owner call, 2026-08-05).
            // WGR_SKY_BAKE_VOLUMES=0 disables it — which is the switch to reach for if the
            // load-time bake (~20 ms per model, no disk cache yet) becomes intolerable before
            // §3d's caching lands.
            sky_bake_enabled: std::env::var("WGR_SKY_BAKE_VOLUMES")
                .map(|v| v != "0")
                .unwrap_or(true),
            sky_bake: None,
            sky_bakes_pending: Vec::new(),
            sky_volumes: FxHashMap::default(),
            sky_host_scan: SkyHostScan::default(),
            sky_volume_uploads: Vec::new(),
            sky_volume_voxels: 0,
            sky_volume_free: Vec::new(),
            // Announced through the GAME log (drained by lib.rs into the LogSink on the first
            // frame) so a captured road screenshot can be matched to which arm produced it.
            queued_log: vec![road_pixel_conform_log_line()],
            si_baker: si_impostor::enabled_from_env().then(|| {
                si_impostor::SiBaker::new(
                    device,
                    composer,
                    &textures.bindless_layout,
                    &textures.sampler_array_layout,
                    BAKED_VERT_SIZE,
                    si_impostor::SiSettings::from_env(),
                )
            }),
            si_queue: Vec::new(),
            si_state: FxHashMap::default(),
            si_atlases: Vec::new(),
            si_bytes: 0,
            si_quad: 0,
            si_counts: [0; 5],
            si_counts_logged: [0; 5],
            si_cache_pending: Vec::new(),
            si_cache_stats: [0.0; 4],
            staging_refusals: FxHashMap::default(),
            sky_volume_meta: StorageArray::new("wgr_sky_volume_meta"),
            sky_volume_data: StorageArray::new("wgr_sky_volume_data"),
            sky_bakes_kept: 0,
            sky_bakes_dropped_open: 0,
            sky_bakes_dropped_budget: 0,
            sky_bake_bytes: 0,
            sky_gate_min_enclosed: std::env::var("WGR_SKY_BAKE_MIN_ENCLOSED")
                .ok()
                .and_then(|v| v.parse::<f32>().ok())
                .unwrap_or(0.02),
            sky_gate_budget_bytes: std::env::var("WGR_SKY_VOLUME_MB")
                .ok()
                .and_then(|v| v.parse::<u64>().ok())
                .unwrap_or(256)
                * 1_048_576,
            sky_volumes_dirty: false,
            interior_sky_target: None,
            interior_sky_gen: 0,
            weather_cover: weather_cover::Map::new(device),
            weather_cover_far: weather_cover::Map::new_cascade(device, true),
            weather_pipelines: FxHashMap::default(),
            weather_far_pipelines: FxHashMap::default(),
            weather_pending: FxHashMap::default(),
            weather_gpu_pipeline,
            weather_far_gpu_pipeline,
            interior_sky_view: None,
            interior_sky_views: sky_vis::build_views(glam::Vec3::ZERO, &SkyVisSettings::default()),
            interior_sky_rendered: [None; sky_vis::DIRECTION_COUNT],
            interior_publications: (std::env::var("WGR_GEOMETRY_INTERIOR0_PUBLICATION").as_deref() == Ok("1"))
                .then(|| std::array::from_fn(|_| std::cell::Cell::new(interior_publication::InteriorPublication::default()))),
            interior_cached_counts: (std::env::var("WGR_GEOMETRY_INTERIOR0_PUBLICATION").as_deref() == Ok("1"))
                .then(|| std::array::from_fn(|_| interior_cached_count::CachedCount::default())),
            interior_count_published_mask: 0,
            interior_pending_views: [None; sky_vis::DIRECTION_COUNT],
            interior_publication_rows: 0,
            interior_sky_cursor: 0,
            interior_sky_dirty: [false; sky_vis::DIRECTION_COUNT],
            retained_changes: Vec::new(),
            interior_sky_cam: None,
            interior_sky_diag: (None, [0; 8]),
            interior_sky_refresh: Vec::new(),
            gpu_sky_group1: Vec::new(),
            dummy_interior_sky_view,
            skin_bake_enabled,
            skin_bake_pipeline,
            skin_bake_layout,
            skin_bake_params,
            palette_buf: StorageArray::new("wgr_skin_palette_ssbo"),
            skinned_vbuf: None,
            skinned_cap: 0,
            bake_groups: Vec::new(),
            skin_base_vertex: FxHashMap::default(),
            bake_bind_cache: FxHashMap::default(),
            skinned_vbuf_prev: None,
            skinned_cap_prev: 0,
            bake_bind_cache_prev: FxHashMap::default(),
            skinned_prev_valid: false,
            skinned_baked_this_frame: false,
            pool: GeometryPool::new(device),
            indirect_enabled,
            indirect_args: None,
            indirect_args_cap: 0,
            direct_batch_args: None,
            direct_batch_args_cap: 0,
            direct_batch_frames: 0,
            gpu_driven_enabled,
            gpu_section_src: Vec::new(),
            evicted_meshes: Default::default(),
            section_mesh_rows: Default::default(),
            section_mesh_rows_valid: false,
            section_dirty_meshes: Default::default(),
            section_dirty_rows: Vec::new(),
            lod_residency_flags_set: false,
            pool_split_tick: 0,
            gpu_section_refresh: section_refresh::SectionRefreshValidity::from_setting(
                std::env::var("WGR_CULL_SECTION_REFRESH").ok().as_deref()),
            gpu_dbg_stale: u32::MAX,
            multi_draw_count_enabled,
            cull_inputs: cull::CullInputs::default(),
            cull,
            gpu_pipeline,
            gpu_pipeline_early,
            gpu_pipeline_cutout,
            gpu_pipeline_early_cutout,
            gpu_prepass_refill,
            gpu_prepass_refill_cutout,
            gpu_pipeline_early_ge,
            gpu_pipeline_early_ge_cutout,
            gpu_prepass_pipeline_cutout,
            gpu_reflection_pipeline_cutout,
            crown_sections: 0,
            gpu_reflection_pipeline,
            gpu_prepass_pipeline,
            gpu_velocity_pipeline,
            gpu_vel_layout,
            gpu_vel_uniform,
            gpu_vel_bind: None,
            gpu_vel_bound_gen: u64::MAX,
            gpu_shadow_pipeline,
            gpu_shadow_pipeline_paired,
            gpu_shadow_pipeline_solid,
            gpu_rsm_pipeline,
            sun_dir: glam::Vec3::Y,
            shadow_sway: [[0.0; 4]; 2],
            leaf_loss: 0.0,
            leaf_turn: 0.0,
            gpu_group1_layout,
            gpu_group1_bind: None,
            gpu_reflection_group1_bind: None,
            gpu_shadow_group1: Vec::new(),
            cull_debug_pipeline,
            cull_debug_layout,
            cull_debug_bind: None,
            meshes: SlotMap::with_key(),
            shared_meshes: SharedMeshes::default(),
        };
        g.start_pipeline_prewarm(device);
        g
    }

    // Blend state for a WgrBlend id (None = opaque, no colour blend).
    fn blend_state(blend: u8) -> Option<wgpu::BlendState> {
        match blend {
            b if b == WgrBlend::Alpha as u8 => Some(wgpu::BlendState {
                color: wgpu::BlendComponent {
                    src_factor: wgpu::BlendFactor::SrcAlpha,
                    dst_factor: wgpu::BlendFactor::OneMinusSrcAlpha,
                    operation: wgpu::BlendOperation::Add,
                },
                alpha: wgpu::BlendComponent {
                    src_factor: wgpu::BlendFactor::One,
                    dst_factor: wgpu::BlendFactor::OneMinusSrcAlpha,
                    operation: wgpu::BlendOperation::Add,
                },
            }),
            b if b == WgrBlend::Additive as u8 => Some(wgpu::BlendState {
                color: wgpu::BlendComponent {
                    src_factor: wgpu::BlendFactor::SrcAlpha,
                    dst_factor: wgpu::BlendFactor::One,
                    operation: wgpu::BlendOperation::Add,
                },
                alpha: wgpu::BlendComponent::OVER,
            }),
            b if b == WgrBlend::Shadow as u8 => Some(wgpu::BlendState {
                // Shadow RGB is transported black: zero in clear air, the same
                // in-scattering as its receiver in fog. Preserve that air when
                // darkening the receiver; clear-air legacy output is unchanged.
                color: wgpu::BlendComponent {
                    src_factor: wgpu::BlendFactor::SrcAlpha,
                    dst_factor: wgpu::BlendFactor::OneMinusSrcAlpha,
                    operation: wgpu::BlendOperation::Add,
                },
                alpha: wgpu::BlendComponent {
                    src_factor: wgpu::BlendFactor::One,
                    dst_factor: wgpu::BlendFactor::Zero,
                    operation: wgpu::BlendOperation::Add,
                },
            }),
            b if b == WgrBlend::ReliefMultiply as u8 => Some(wgpu::BlendState {
                color: wgpu::BlendComponent {
                    src_factor: wgpu::BlendFactor::One,
                    dst_factor: wgpu::BlendFactor::SrcAlpha,
                    operation: wgpu::BlendOperation::Add,
                },
                alpha: wgpu::BlendComponent {
                    src_factor: wgpu::BlendFactor::Zero,
                    dst_factor: wgpu::BlendFactor::One,
                    operation: wgpu::BlendOperation::Add,
                },
            }),
            _ => None,
        }
    }

    // Create the pipeline for `key` if it doesn't exist yet.
    fn pipe_ctx(&self) -> PipeCtx {
        PipeCtx {
            shader: self.shader.clone(),
            plain_layout: self.plain_layout.clone(),
            skinned_layout: self.skinned_layout.clone(),
            surface_format: self.surface_format,
            sample_count: self.sample_count,
            foliage_a2c: self.foliage_a2c,
            vbuf_attrs: self.vbuf_attrs,
            skin_attrs: self.skin_attrs,
        }
    }

    fn ensure_pipeline(&mut self, device: &wgpu::Device, key: PipelineKey) {
        if !self.pipelines.contains_key(&key) {
            let pipeline = build_main_pipeline(&self.pipe_ctx(), device, key);
            self.pipelines.insert(key, pipeline);
        }
    }

    fn ensure_prepass_pipeline(&mut self, device: &wgpu::Device, key: PrepassKey) {
        if !self.prepass_pipelines.contains_key(&key) {
            let pipeline = build_prepass_pipeline(&self.pipe_ctx(), device, key);
            self.prepass_pipelines.insert(key, pipeline);
        }
    }

    /// PERF-PIPE-ASYNC: queue whatever this draw's variants still lack (one job per draw, so a
    /// draw's set arrives together and not behind a whole frame's worth of compiles).
    fn request_pipelines(&mut self, device: &wgpu::Device, d: &WgrDraw3D, skinned: bool) {
        let (mains, prepass) = required_pipelines(d, skinned);
        let mains: Vec<PipelineKey> =
            mains.into_iter().flatten().filter(|k| !self.pipelines.contains_key(k)).collect();
        let prepass: Vec<PrepassKey> =
            prepass.into_iter().filter(|k| !self.prepass_pipelines.contains_key(k)).collect();
        if mains.is_empty() && prepass.is_empty() {
            return;
        }
        let Some(w) = self.pipe_worker.as_mut() else { return };
        if mains.iter().all(|k| w.pending_main.contains(k)) && prepass.iter().all(|k| w.pending_prepass.contains(k)) {
            // ROAD-LOAD: queued already -- possibly as a start-up prewarm job behind others; a draw
            // is waiting for it now, so it goes first.
            w.promote(&mains, &prepass);
            return;
        }
        let ctx = self.pipe_ctx();
        let Some(w) = self.pipe_worker.as_mut() else { return };
        let mains: Vec<PipelineKey> = mains.into_iter().filter(|k| w.pending_main.insert(*k)).collect();
        let prepass: Vec<PrepassKey> = prepass.into_iter().filter(|k| w.pending_prepass.insert(*k)).collect();
        if !mains.is_empty() || !prepass.is_empty() {
            w.submit(PipeJob { ctx, device: device.clone(), mains, prepass, prewarm: false });
        }
    }

    /// PERF-PIPE-ASYNC: install every variant the worker has finished.
    fn poll_pipelines(&mut self) {
        let Some(w) = self.pipe_worker.as_mut() else { return };
        while let Ok(done) = w.done_rx.try_recv() {
            for (k, p) in done.mains {
                w.pending_main.remove(&k);
                self.pipelines.insert(k, p);
                if let Some(log) = self.pipe_key_log.as_mut() {
                    log.note(pipeline_keys::AnyKey::Main(k));
                }
            }
            for (k, p) in done.prepass {
                w.pending_prepass.remove(&k);
                self.prepass_pipelines.insert(k, p);
                if let Some(log) = self.pipe_key_log.as_mut() {
                    log.note(pipeline_keys::AnyKey::Prepass(k));
                }
            }
            if done.prewarm {
                if let Some((total, left, began)) = self.pipe_prewarm.as_mut() {
                    *left = left.saturating_sub(1);
                    if *left == 0 {
                        self.queued_log.push(format!(
                            "pipeline prewarm: {total} recorded variants built in {:.1} s (WGR_PIPELINE_PREWARM)",
                            began.elapsed().as_secs_f64()
                        ));
                    }
                }
            }
        }
    }

    /// ROAD-LOAD: create the background compile workers with the object renderer, and queue every
    /// pipeline variant an earlier run recorded (pipeline_keys.rs), so they compile during the menu
    /// and the world load rather than after the world is on screen.
    fn start_pipeline_prewarm(&mut self, device: &wgpu::Device) {
        // Unit tests build renderers on headless devices: no workers, no machine-wide key list.
        if cfg!(test) || !pipe_async_enabled() {
            return;
        }
        if self.pipe_worker.is_none() {
            self.pipe_worker = Some(PipeWorker::new());
        }
        if !pipeline_keys::enabled() {
            self.queued_log.push("pipeline prewarm: off (WGR_PIPELINE_PREWARM=0)".to_string());
            return;
        }
        let path = pipeline_keys::default_path();
        let keys = path.as_deref().map(pipeline_keys::load).unwrap_or_default();
        self.pipe_key_log = Some(pipeline_keys::KeyLog::new(path.clone(), &keys));
        let ctx = self.pipe_ctx();
        let Some(w) = self.pipe_worker.as_mut() else { return };
        let mut jobs = 0;
        for key in &keys {
            // One key per job, so both workers share the list.
            let (mains, prepass) = match *key {
                pipeline_keys::AnyKey::Main(k) if w.pending_main.insert(k) => (vec![k], Vec::new()),
                pipeline_keys::AnyKey::Prepass(k) if w.pending_prepass.insert(k) => (Vec::new(), vec![k]),
                _ => continue,
            };
            w.submit(PipeJob { ctx: ctx.clone(), device: device.clone(), mains, prepass, prewarm: true });
            jobs += 1;
        }
        if jobs > 0 {
            self.pipe_prewarm = Some((jobs, jobs, std::time::Instant::now()));
        }
        self.queued_log.push(format!(
            "pipeline prewarm: {jobs} recorded variants queued from {} (WGR_PIPELINE_PREWARM=0 = off)",
            path.as_deref().map_or_else(|| "(no cache directory)".into(), |p| p.display().to_string())
        ));
    }

    /// ROAD-LOAD: once a second while draws are being left out for compiling pipelines, one log
    /// line with the counts; one more when the last pending pipeline has arrived.
    fn report_pipeline_waits(&mut self) {
        use std::sync::atomic::Ordering::Relaxed;
        let now = std::time::Instant::now();
        if self.pipe_wait_last_report.is_some_and(|t| now.duration_since(t).as_secs_f32() < 1.0) {
            return;
        }
        let pending = self.pipe_worker.as_ref().map_or(0, |w| w.pending_main.len() + w.pending_prepass.len());
        let waited = PIPE_WAIT_DRAWS.swap(0, Relaxed);
        let surface = PIPE_WAIT_SURFACE_DRAWS.swap(0, Relaxed);
        if waited > 0 {
            self.pipe_wait_reported = true;
            self.queued_log.push(format!(
                "pipeline wait: {waited} colour draws ({surface} on-surface: roads/decals) left out in the last second, {pending} pipelines still compiling (PERF-PIPE-ASYNC)"
            ));
        } else if self.pipe_wait_reported && pending == 0 {
            self.pipe_wait_reported = false;
            self.queued_log.push("pipeline wait: none -- every requested pipeline is built".to_string());
        }
        self.pipe_wait_last_report = Some(now);
    }

    /// PERF-PIPE-ASYNC: every pipeline this draw's passes use exists. A draw whose set is still
    /// compiling is left out of ALL its passes; drawn by some and not others, a prepass could
    /// lay depth for a surface its colour pass never paints.
    fn draw_ready(&self, d: &WgrDraw3D, skinned: bool) -> bool {
        if self.pipe_worker.is_none() {
            return true;
        }
        let (mains, prepass) = required_pipelines(d, skinned);
        mains.into_iter().flatten().all(|k| self.pipelines.contains_key(&k))
            && prepass.is_none_or(|k| self.prepass_pipelines.contains_key(&k))
    }

    /// The weather-cover depth pipelines for `key` (near, and far while the far cascade is live).
    /// True when they are ready to draw with.
    ///
    /// WGPU-038: one new alpha-test threshold meant two compiles of the whole object shader
    /// here, on the render thread, mid-frame: ~170 ms each, a 330-370 ms stall at the same two
    /// spots of every Nogova flight (frame lap: gfx3d.prepare=338-363 ms, nothing else). With
    /// PERF-PIPE-ASYNC on (the default) they now compile on a thread of their own; until they
    /// arrive the caller leaves the draw out and marks the cover incomplete, which
    /// render_weather_cover_pass already treats as "keep the previous cover".
    fn ensure_weather_pipeline(&mut self, device: &wgpu::Device, key: PrepassKey) -> bool {
        let need_far = self.weather_cover_far.view.is_some();
        let ready = |s: &Self| s.weather_pipelines.contains_key(&key) && (!need_far || s.weather_far_pipelines.contains_key(&key));
        if ready(self) {return true;}
        if let Some(rx) = self.weather_pending.get(&key) {
            match rx.try_recv() {
                Ok((near, far, ms)) => {
                    self.weather_pending.remove(&key);
                    self.weather_pipelines.insert(key, near);
                    if let Some(far) = far {self.weather_far_pipelines.insert(key, far);}
                    self.queued_log.push(format!(
                        "weather-cover pipelines compiled off the render thread: {ms:.1} ms (alpha_ref {:.3}, skinned {})",
                        f32::from_bits(key.alpha_ref_bits), key.skinned));
                    // A far cascade that came up while this was compiling still needs its own.
                    if ready(self) {return true;}
                }
                Err(std::sync::mpsc::TryRecvError::Empty) => return false,
                Err(std::sync::mpsc::TryRecvError::Disconnected) => {self.weather_pending.remove(&key);}
            }
        }
        let shader = self.shader.clone();
        let layout = if key.skinned {self.skinned_layout.clone()} else {self.plain_layout.clone()};
        let (vbuf_attrs, skin_attrs) = (self.vbuf_attrs, self.skin_attrs);
        let build = move |device: &wgpu::Device| {
            let _pipe_timer = PipelineCreateTimer::new("weather");
            let t0 = std::time::Instant::now();
            let vertex = wgpu::VertexBufferLayout {array_stride: BAKED_VERT_SIZE,
                step_mode: wgpu::VertexStepMode::Vertex, attributes: &vbuf_attrs};
            let skin = wgpu::VertexBufferLayout {array_stride: 8,
                step_mode: wgpu::VertexStepMode::Vertex, attributes: &skin_attrs};
            let buffers = if key.skinned {vec![Some(vertex),Some(skin)]} else {vec![Some(vertex)]};
            let entry = if key.skinned {"vs_skinned"} else {"vs_main"};
            let alpha = f32::from_bits(key.alpha_ref_bits);
            let near = weather_cover::depth_pipeline(device, &shader, &layout, &buffers, entry, "fs_weather_depth", alpha, false);
            let far = need_far.then(|| weather_cover::depth_pipeline(device, &shader, &layout, &buffers, entry,
                "fs_weather_depth", alpha, true));
            (near, far, t0.elapsed().as_secs_f64() * 1e3)
        };
        if !pipe_async_enabled() {
            let (near, far, _) = build(device);
            if let Some(far) = far {self.weather_far_pipelines.insert(key, far);}
            self.weather_pipelines.insert(key, near);
            return true;
        }
        let (tx, rx) = std::sync::mpsc::channel();
        let device = device.clone();
        let spawned = std::thread::Builder::new().name("wgr-weather-pipe".into()).spawn(move || {
            let _ = tx.send(build(&device));
        });
        if spawned.is_ok() {self.weather_pending.insert(key, rx);}
        false
    }

    pub fn mesh_create(
        &mut self,
        device: &wgpu::Device,
        queue: &wgpu::Queue,
        verts: &[WgrMeshVertex],
        indices: &[u32],
    ) -> u64 {
        // Suballocate into the shared geometry pool (Uint32 indices throughout).
        // Returns None (=> the 0 handle) for an empty mesh, matching the old behaviour.
        let gen_before = self.pool.generation();
        let Some(alloc) = self.pool.alloc(device, queue, verts, indices) else {
            return 0;
        };
        // A pool growth reallocates the vbuf that every cached skin-bake bind references
        // (binding 0), so drop the cache when the pool moved.
        if self.pool.generation() != gen_before {
            self.bake_bind_cache.clear();
            self.bake_bind_cache_prev.clear();
        }
        let (mut aabb_min, mut aabb_max) = ([f32::MAX; 3], [f32::MIN; 3]);
        for v in verts {
            let p = [v.pos.x, v.pos.y, v.pos.z];
            for a in 0..3 {
                aabb_min[a] = aabb_min[a].min(p[a]);
                aabb_max[a] = aabb_max[a].max(p[a]);
            }
        }
        let reach_xz = mesh_reach_xz(verts, aabb_min, aabb_max);
        let key = self.meshes.insert(Mesh {
            alloc,
            index_count: indices.len() as u32,
            vert_count: verts.len() as u32,
            skin: None,
            skin_rigid: false,
            aabb_min,
            aabb_max,
            reach_xz,
            si_key: if self.si_baker.is_some() {
                let k = mesh_content_key(verts, indices);
                k[0] ^ k[1].rotate_left(1)
            } else {
                0
            },
        });
        // New full-generational identity can change a formerly missing source.
        let created = key.data().as_ffi();
        self.note_section_mesh(created);
        created
    }

    /// LOD-STREAM: give a static, unshared, rigid mesh's pool ranges back while keeping its
    /// handle. Sections naming it resolve to nothing and their LOD rows are flagged not resident,
    /// so the cull draws the next coarser level. Refused (false) for skinned meshes and for an
    /// allocation another mesh shares by content (RFG-127).
    pub fn mesh_evict(&mut self, handle: u64) -> bool {
        let key: MeshKey = KeyData::from_ffi(handle).into();
        let Some(mesh) = self.meshes.get(key) else { return false };
        if mesh.vert_count == 0 || mesh.skin.is_some() {
            return false;
        }
        if let Some(content) = self.shared_meshes.of_mesh.get(&key).copied() {
            match self.shared_meshes.by_content.get(&content) {
                Some((_, refs)) if *refs > 1 => return false,
                _ => {
                    self.shared_meshes.by_content.remove(&content);
                    self.shared_meshes.of_mesh.remove(&key);
                }
            }
        }
        let mesh = self.meshes.get_mut(key).unwrap();
        self.pool.free(&mesh.alloc, mesh.vert_count, mesh.index_count);
        mesh.vert_count = 0;
        mesh.index_count = 0;
        self.evicted_meshes.insert(handle);
        self.bake_bind_cache.remove(&key);
        self.bake_bind_cache_prev.remove(&key);
        self.note_section_mesh(handle);
        true
    }

    /// LOD-STREAM: upload an evicted mesh's geometry again under the same handle.
    pub fn mesh_restore(&mut self, device: &wgpu::Device, queue: &wgpu::Queue, handle: u64,
                        verts: &[WgrMeshVertex], indices: &[u32]) -> bool {
        if !self.evicted_meshes.contains(&handle) {
            return false;
        }
        let key: MeshKey = KeyData::from_ffi(handle).into();
        if !self.meshes.contains_key(key) {
            self.evicted_meshes.remove(&handle);
            return false;
        }
        let gen_before = self.pool.generation();
        let Some(alloc) = self.pool.alloc(device, queue, verts, indices) else { return false };
        if self.pool.generation() != gen_before {
            self.bake_bind_cache.clear();
            self.bake_bind_cache_prev.clear();
        }
        let mesh = self.meshes.get_mut(key).unwrap();
        mesh.alloc = alloc;
        mesh.vert_count = verts.len() as u32;
        mesh.index_count = indices.len() as u32;
        self.evicted_meshes.remove(&handle);
        self.note_section_mesh(handle);
        true
    }

    /// LOD-STREAM: see cull::CullState::lod_distance_demand.
    pub fn lod_distance_demand(&self, margin: u32, out: &mut Vec<u8>) {
        self.cull.lod_distance_demand(margin, out);
    }

    /// LOD-STREAM: evicted mesh count, for the residency log line.
    pub fn evicted_mesh_count(&self) -> usize {
        self.evicted_meshes.len()
    }

    // RFG-127: `mesh_create` for geometry that is never rewritten in place. Byte-identical
    // content reuses the live allocation of its first copy (see SharedMeshes).
    pub fn mesh_create_shared(
        &mut self,
        device: &wgpu::Device,
        queue: &wgpu::Queue,
        verts: &[WgrMeshVertex],
        indices: &[u32],
    ) -> u64 {
        if !mesh_dedup_enabled() || verts.is_empty() || indices.is_empty() {
            return self.mesh_create(device, queue, verts, indices);
        }
        let content = mesh_content_key(verts, indices);
        if let Some((alloc, refs)) = self.shared_meshes.by_content.get_mut(&content) {
            *refs += 1;
            let alloc = *alloc;
            let (mut aabb_min, mut aabb_max) = ([f32::MAX; 3], [f32::MIN; 3]);
            for v in verts {
                let p = [v.pos.x, v.pos.y, v.pos.z];
                for a in 0..3 {
                    aabb_min[a] = aabb_min[a].min(p[a]);
                    aabb_max[a] = aabb_max[a].max(p[a]);
                }
            }
            let reach_xz = mesh_reach_xz(verts, aabb_min, aabb_max);
            let key = self.meshes.insert(Mesh {
                alloc,
                index_count: indices.len() as u32,
                vert_count: verts.len() as u32,
                skin: None,
                skin_rigid: false,
                aabb_min,
                aabb_max,
                reach_xz,
                si_key: content[0] ^ content[1].rotate_left(1),
            });
            self.shared_meshes.of_mesh.insert(key, content);
            self.shared_meshes.hits += 1;
            self.shared_meshes.saved_bytes += (std::mem::size_of_val(verts) + std::mem::size_of_val(indices)) as u64;
            let s = &mut self.shared_meshes;
            if s.hits >= s.reported_hits.saturating_mul(2).max(1) {
                s.reported_hits = s.hits;
                eprintln!(
                    "[wgr] mesh dedup (RFG-127): {} meshes share an existing allocation, {:.1} MB of pool not written",
                    s.hits,
                    s.saved_bytes as f64 / 1048576.0
                );
            }
            let created = key.data().as_ffi();
            self.note_section_mesh(created);
            return created;
        }
        let id = self.mesh_create(device, queue, verts, indices);
        if id != 0 {
            let key: MeshKey = KeyData::from_ffi(id).into();
            if let Some(mesh) = self.meshes.get(key) {
                self.shared_meshes.by_content.insert(content, (mesh.alloc, 1));
                self.shared_meshes.of_mesh.insert(key, content);
            }
        }
        id
    }

    pub fn mesh_is_shared(&self, handle: u64) -> bool {
        self.shared_meshes.of_mesh.contains_key(&KeyData::from_ffi(handle).into())
    }

    pub fn set_geometry_pressure_budget(&mut self, bytes: u64) {
        self.pool.set_pressure_budget(bytes);
    }

    /// RFG-140: see GeometryPool::reserve.
    pub fn reserve_geometry(&mut self, device: &wgpu::Device, queue: &wgpu::Queue, vert_bytes: u64, index_bytes: u64) {
        self.pool.reserve(device, queue, vert_bytes, index_bytes);
    }

    pub fn geometry_residency(&self) -> pool::GeometryResidency {
        self.pool.residency()
    }

    pub(crate) fn mesh_handle_facts(&self, handles: &[u64], out: &mut [crate::ffi::WgrMeshHandleFact])
        -> crate::ffi::WgrMeshHandleFactSummary {
        self.mesh_handle_facts_snapshot(handles,out).0
    }

    fn mesh_handle_facts_snapshot(&self, handles: &[u64], out: &mut [crate::ffi::WgrMeshHandleFact])
        -> (crate::ffi::WgrMeshHandleFactSummary,pool::GeometryResidency) {
        let facts=mesh_facts::collect(handles,out,|handle| {
            let key: MeshKey=KeyData::from_ffi(handle).into();
            let mesh=self.meshes.get(key)?;
            Some((u64::from(mesh.vert_count)*std::mem::size_of::<WgrMeshVertex>() as u64,
                u64::from(mesh.index_count)*std::mem::size_of::<u32>() as u64))
        });
        // O(1) record count; existing allocator free-span/retired metadata walk
        // remains explicit on-demand cost, not a bounded whole-registry scan.
        let pool=self.pool.residency();
        (mesh_facts::with_pool_scope(facts,self.meshes.len() as u64,pool.live_bytes,self.pool.generation()),pool)
    }

    /// Explicit bounded census only. No current-frame/uploader/bake ownership,
    /// queue completion, deallocation decision or cached output lifetime claim.
    pub(crate) fn registered_mesh_refs(&self, handles: &[u64], out: &mut [crate::ffi::WgrRegisteredMeshRef],
        summary: &mut crate::ffi::WgrRegisteredMeshRefSummary) -> u32 {
        if !self.registered_mesh_refs_enabled { return 0; }
        if out.len() < handles.len() || !registered_mesh_refs::valid_handles(handles) { return 2; }
        let (models, lods) = self.cull.registered_reference_tables();
        let (rows, totals) = registered_mesh_refs::collect(handles, models, lods, &self.gpu_section_src,
            |src| src.mesh, |handle| self.meshes.contains_key(KeyData::from_ffi(handle).into()),
            registered_mesh_refs::LIMITS);
        out[..rows.len()].copy_from_slice(&rows); *summary = totals;
        1
    }

    pub(crate) fn request_mesh_snapshot_ack(&mut self, epoch: u64, handles: &[u64],
        out: &mut [crate::ffi::WgrMeshHandleFact], summary: &mut crate::ffi::WgrMeshHandleFactSummary,
        ack: &mut crate::ffi::WgrMeshSnapshotAck) -> u32 {
        *ack = Default::default();
        if !self.mesh_ack_enabled { return mesh_ack::DISABLED; }
        if epoch == 0 || handles.len() > mesh_facts::MAX_HANDLES || out.len() < handles.len() {
            ack.state = mesh_ack::INVALID; return ack.state;
        }
        let state = self.mesh_ack.get_or_insert_with(|| Box::new(mesh_ack::MeshAck::new()));
        let available = state.can_request(epoch, handles.len());
        if available != mesh_ack::QUEUED { ack.state = available; return available; }
        let mut rows = Vec::new();
        if rows.try_reserve_exact(handles.len()).is_err() { ack.state = mesh_ack::BUSY; return ack.state; }
        rows.resize(handles.len(), crate::ffi::WgrMeshHandleFact::default());
        // No owner yield or policy mutation between exact generational lookup,
        // pool metadata and request publication. Pool values stay immutable.
        let (totals,pool) = self.mesh_handle_facts_snapshot(handles, &mut rows);
        let meta = crate::ffi::WgrMeshSnapshotAck {
            pool_generation: self.pool.generation(), pool_live_bytes: pool.live_bytes,
            pool_capacity_bytes: pool.capacity_bytes, pool_retired_bytes: pool.retired_bytes,
            ..Default::default()
        };
        let state = self.mesh_ack.as_mut().unwrap();
        let ticket = match state.request(epoch, rows, totals, meta) {
            Ok(ticket) => ticket, Err(status) => { ack.state = status; return status; }
        };
        let (rows, totals, meta) = state.snapshot(ticket).unwrap();
        out[..rows.len()].copy_from_slice(rows); *summary = totals; *ack = meta;
        meta.state
    }

    pub(crate) fn poll_mesh_snapshot_ack(&self, ticket: u64,
        out: Option<&mut [crate::ffi::WgrMeshHandleFact]>,
        summary: &mut crate::ffi::WgrMeshHandleFactSummary, ack: &mut crate::ffi::WgrMeshSnapshotAck) -> u32 {
        *ack = Default::default();
        if !self.mesh_ack_enabled { return mesh_ack::DISABLED; }
        let Some(state) = &self.mesh_ack else { ack.state = mesh_ack::UNKNOWN; return ack.state; };
        let (rows, totals, meta) = match state.snapshot(ticket) {
            Ok(snapshot) => snapshot, Err(status) => { ack.state = status; return status; }
        };
        if let Some(out) = out {
            if out.len() < rows.len() { ack.state = mesh_ack::INVALID; return ack.state; }
            out[..rows.len()].copy_from_slice(rows);
        }
        *summary = totals; *ack = meta; meta.state
    }

    pub(crate) fn cancel_mesh_snapshot_ack(&mut self, ticket: u64) -> u32 {
        if !self.mesh_ack_enabled { return mesh_ack::DISABLED; }
        self.mesh_ack.as_mut().map_or(mesh_ack::UNKNOWN, |state| state.cancel(ticket))
    }

    pub(crate) fn geometry_allocation_report(&self, ids: &[u32], max_rows: usize, max_visits: usize)
        -> (Vec<crate::ffi::WgrGeometryAllocationRow>, crate::ffi::WgrGeometryAllocationSummary) {
        let models: Vec<_> = ids.iter().map(|&id| (id, self.cull.allocation_lods(id))).collect();
        let (rows, mut summary) = allocation_report::collect(&models, &self.gpu_section_src,
            max_rows, max_visits, |handle| {
                let key: MeshKey = KeyData::from_ffi(handle).into();
                let mesh = self.meshes.get(key)?;
                // Exact live suballocated range payload, using the actual Rust layouts.
                // Standalone skin/bake buffers and driver alignment are outside this scope.
                Some((u64::from(mesh.vert_count) * std::mem::size_of::<WgrMeshVertex>() as u64,
                    u64::from(mesh.index_count) * std::mem::size_of::<u32>() as u64))
            });
        let pool = self.pool.residency();
        summary.pool_live_bytes = pool.live_bytes;
        summary.pool_capacity_bytes = pool.capacity_bytes;
        summary.pool_retired_bytes = pool.retired_bytes;
        summary.rows_written = rows.len() as u32;
        (rows, summary)
    }

    pub fn frame_submitted(&mut self, device: &wgpu::Device, queue: &wgpu::Queue) {
        // Called immediately after the MAIN queue submission. Earlier same-queue
        // reflection work is covered too. This is not GPU/device memory release.
        if let Some(state) = &mut self.mesh_ack {
            state.main_submitted(|signal| queue.on_submitted_work_done(move || signal.complete()));
        }
        if self.mesh_ack.as_ref().is_some_and(|state| state.completion_pending()) ||
            self.main_count_completion.as_ref().is_some_and(main_count_completion::Witness::completion_pending) {
            let _ = device.poll(wgpu::PollType::Poll); // Never wait.
        }
        // REN-RES-002: the pool may reallocate DOWN here. A shrink moves the pool buffers
        // exactly as a growth does, so it invalidates the same cache — the skin-bake binds
        // hold the vbuf at binding 0. mesh_create already does this for the growth case.
        if self.pool.frame_submitted(device, queue) {
            self.bake_bind_cache.clear();
            self.bake_bind_cache_prev.clear();
        }
    }

    // Attach interleaved per-vertex skin data (4 bone indices + 4 weights).
    pub fn mesh_set_skin(
        &mut self,
        device: &wgpu::Device,
        handle: u64,
        bones: &[u8],
        weights: &[u8],
    ) {
        let key: MeshKey = KeyData::from_ffi(handle).into();
        let Some(mesh) = self.meshes.get_mut(key) else {
            return;
        };
        let n = mesh.vert_count as usize;
        if bones.len() < n * 4 || weights.len() < n * 4 {
            return;
        }
        mesh.skin_rigid = (0..n).all(|v| weights[v * 4] == 255);
        // Interleave to 8 bytes/vertex: [b0 b1 b2 b3 w0 w1 w2 w3].
        let mut data = Vec::with_capacity(n * 8);
        for v in 0..n {
            data.extend_from_slice(&bones[v * 4..v * 4 + 4]);
            data.extend_from_slice(&weights[v * 4..v * 4 + 4]);
        }
        mesh.skin = Some(
            device.create_buffer_init(&wgpu::util::BufferInitDescriptor {
                label: Some("wgr_3d_skin"),
                contents: &data,
                // STORAGE so the compute skin bake reads bones/weights; VERTEX so the
                // fallback VS-skinning path (WGR_SKIN_BAKE=0) can still bind it as attrs.
                usage: wgpu::BufferUsages::VERTEX | wgpu::BufferUsages::STORAGE,
            }),
        );
        // A cached skin-bake bind would reference the old (or absent) skin buffer.
        self.bake_bind_cache.remove(&key);
        self.bake_bind_cache_prev.remove(&key);
        // The new skin data can move or reshape a shadow caster without
        // changing its instance row. Keep private target COUNT/image facts
        // from reusing an older geometry revision.
        self.cull.advance_retained_target_revision_with_kind(3); // skin data
    }

    // Re-upload vertex data for an existing (dynamic) mesh, e.g. a skeletally
    // animated character whose vertices are CPU-transformed each frame. The
    // topology (indices) is unchanged; only positions/normals/uvs are rewritten.
    pub fn mesh_update(&mut self, queue: &wgpu::Queue, handle: u64, verts: &[WgrMeshVertex]) {
        let Some(mesh) = self.meshes.get(KeyData::from_ffi(handle).into()) else {
            return;
        };
        if verts.is_empty() || verts.len() as u32 > mesh.vert_count {
            return;
        }
        // RFG-127: shared geometry belongs to every twin; writing it would move them all.
        if self.shared_meshes.of_mesh.contains_key(&KeyData::from_ffi(handle).into()) {
            static SAID: std::sync::atomic::AtomicBool = std::sync::atomic::AtomicBool::new(false);
            if !SAID.swap(true, std::sync::atomic::Ordering::Relaxed) {
                eprintln!("[wgr] mesh_update refused on a shared (RFG-127) mesh {handle:#x}");
            }
            return;
        }
        let vbase = mesh.alloc.vbase;
        self.pool.update_verts(queue, vbase, verts);
        // The pool handle can be shared by multiple model sections. Until a
        // complete reverse owner map exists, advance the optional per-model
        // witness after a successful on-renderer vertex update. Old samples
        // fail; new samples can use the new serial. The off-handle uploader
        // remains a separate unobserved path.
        self.cull.advance_retained_target_revision_with_kind(4); // owner mesh write
    }

    pub fn retained_target_revision(&self) -> Option<(u32, u64)> {
        self.cull.retained_target_revision()
    }

    // Recompute from the CURRENT renderer model/LOD/section tables and full
    // generational mesh handles. The exact pilot's MeshCreate-only sections
    // pass; any stale resolution, missing mesh, new skin or oversized model
    // keeps the old conservative target-revision invalidation.
    fn armed_target_palette_independent(&self) -> bool {
        if self.palette_content_witness.is_none() { return false; }
        self.cull.armed_target_palette_independent(self.gpu_section_src.len(), |section, resolved| {
            let Some(source) = self.gpu_section_src.get(section) else { return false; };
            palette_independent_section(&self.meshes, source, resolved)
        })
    }

    fn palette_image_serial(&self) -> Option<u64> {
        // The opt-in witness is absent on the default path, preserving existing
        // cached-key behavior and adding no default palette snapshot.
        self.palette_content_witness.as_ref().map_or(Some(0), |witness| witness.image_serial())
    }

    pub fn texture_content_changed(&mut self) {
        // The texture owner of an alpha-tested caster is not available here.
        // Conservatively invalidate only an armed private COUNT witness.
        self.cull.advance_retained_target_revision_with_kind(5); // texture content
    }

    pub fn observe_uploader_mutation_serial(&mut self, serial: u64) {
        self.cull.observe_uploader_mutation_serial(serial);
    }

    // REN-THR-009 — the three reads an off-handle upload needs, exposed without the
    // `&mut self` that `mesh_update` carries for no reason. `vbase` and `vert_count` are
    // fixed for the life of a mesh (the pool never compacts); the pool buffer is NOT, which
    // is why `pool_generation` is published alongside it and the renderer republishes at
    // the two sites where the epoch can move.
    pub fn mesh_upload_meta(&self, handle: u64) -> Option<(u32, u32)> {
        let mesh = self.meshes.get(KeyData::from_ffi(handle).into())?;
        Some((mesh.alloc.vbase, mesh.vert_count))
    }

    pub fn pool_generation(&self) -> u64 {
        self.pool.generation()
    }

    pub fn pool_vbuf(&self) -> &wgpu::Buffer {
        self.pool.vbuf()
    }

    pub fn mesh_destroy(&mut self, handle: u64) {
        if handle != 0 {
            let key: MeshKey = KeyData::from_ffi(handle).into();
            // Return the mesh's pool ranges to the free-list so a later load reuses them.
            if let Some(mesh) = self.meshes.remove(key) {
                self.note_section_mesh(handle);
                // RFG-127: a shared allocation is freed by its last user only.
                let free_now = match self.shared_meshes.of_mesh.remove(&key) {
                    Some(content) => match self.shared_meshes.by_content.get_mut(&content) {
                        Some((_, refs)) if *refs > 1 => {
                            *refs -= 1;
                            false
                        }
                        _ => {
                            self.shared_meshes.by_content.remove(&content);
                            true
                        }
                    },
                    None => true,
                };
                // LOD-STREAM: an evicted mesh already gave its ranges back.
                if free_now && mesh.vert_count != 0 {
                    self.pool
                        .free(&mesh.alloc, mesh.vert_count, mesh.index_count);
                }
                self.evicted_meshes.remove(&handle);
            }
            // Drop any cached skin-bake bind that referenced this mesh's skin buffer.
            self.bake_bind_cache.remove(&key);
            self.bake_bind_cache_prev.remove(&key);
        }
    }

    // The baked-vertex offset for a skinned draw/caster, or None when the skin bake is
    // off or this slot isn't skinned (docs/compute-skin-bake-plan.md). When Some, the
    // Draw-side routing: colour/prepass/shadow draws of baked skinned meshes read the
    // bake output through the rigid pipelines (identity world + base_vertex slice).
    // This was disconnected for half a day on 2026-08-30 while its "corruption" was
    // hunted — the actual bug was skin_bake.wgsl still writing the historical 9-word
    // vertex into a world of 17-word readers (see WORDS_PER_VERT there). Kept as a
    // separate seam from baked_base_vertex so the two consumers (draws vs velocity)
    // can be split again in one line if that ever needs re-testing.
    fn baked_draw_base(&self, palette_slot: u32, mesh: u64) -> Option<u32> {
        self.baked_base_vertex(palette_slot, mesh)
    }

    // Velocity-pass association only (collect_skin_bases + render_object_velocity).
    fn baked_base_vertex(&self, palette_slot: u32, mesh: u64) -> Option<u32> {
        if !self.skin_bake_enabled || palette_slot == NO_PALETTE {
            return None;
        }
        self.skin_base_vertex.get(&(palette_slot, mesh)).copied()
    }

    // REN-TEMP-001I: this frame's (object id, mesh) -> baked base_vertex, for the skinned
    // velocity association. Call after prepare_skin_bake; identified skinned draws only.
    pub fn collect_skin_bases(&self, draws: &[WgrDraw3D]) -> Vec<(u32, u64, u32)> {
        let mut out = Vec::new();
        for d in draws {
            let id = d.misc >> 16;
            if id == 0 || d.palette_slot == NO_PALETTE {
                continue;
            }
            if let Some(base) = self.baked_base_vertex(d.palette_slot, d.mesh) {
                out.push((id, d.mesh, base));
            }
        }
        out
    }

    // Build this frame's skin-bake plan (docs/compute-skin-bake-plan.md) from BOTH the
    // color draws and the shadow casters, deduped by palette_slot (1:1 with a mesh+pose),
    // upload the palette as one flat storage buffer, and grow the shared output vertex
    // buffer. Must run BEFORE prepare_shadows + prepare so those pack an identity world
    // for every baked entry. No-op (and clears state) when the bake is disabled.
    pub fn prepare_skin_bake(
        &mut self,
        device: &wgpu::Device,
        queue: &wgpu::Queue,
        draws: &[WgrDraw3D],
        casters: &[WgrShadowCaster],
        palette: &[WgrMat4],
    ) {
        self.bake_groups.clear();
        self.skin_base_vertex.clear();
        // HW-RT: the CPU-posed characters (skinned meshes drawn without a palette) for the RT scene.
        self.rt_posed.clear();
        if crate::rt::active() {
            // The meshes whose vertices were rewritten since the last frame: CPU-animated characters.
            let updated: rustc_hash::FxHashSet<u64> = crate::rt::take_mesh_updates().into_iter().collect();
            {
                let meshes = &self.meshes;
                let palette = draws.iter().filter(|d| d.palette_slot != NO_PALETTE).count() as u32;
                let skin_np = draws
                    .iter()
                    .filter(|d| d.palette_slot == NO_PALETTE && meshes.get(KeyData::from_ffi(d.mesh).into()).is_some_and(|m| m.skin.is_some()))
                    .count() as u32;
                // [4] palette draws whose mesh is missing, [5] whose mesh has no skin data; [6]/[7] below.
                let pal_missing = draws
                    .iter()
                    .filter(|d| d.palette_slot != NO_PALETTE && meshes.get(KeyData::from_ffi(d.mesh).into()).is_none())
                    .count() as u32;
                let pal_noskin = draws
                    .iter()
                    .filter(|d| d.palette_slot != NO_PALETTE && meshes.get(KeyData::from_ffi(d.mesh).into()).is_some_and(|m| m.skin.is_none()))
                    .count() as u32;
                self.rt_char_diag = [palette, skin_np, updated.len() as u32, draws.len() as u32, pal_missing, pal_noskin, 0, 0];
            }
            if self.rt.wanted {
                let meshes = &self.meshes;
                self.rt_posed = rt_scene::select_posed(draws, NO_PALETTE, |id| {
                    meshes
                        .get(KeyData::from_ffi(id).into())
                        .is_some_and(|m| m.vert_count > 0 && (m.skin.is_some() || updated.contains(&id)))
                });
            }
        }
        // bake_bind_cache persists across frames (mesh-keyed); it is invalidated only on
        // buffer growth (below) or mesh destroy/reskin, not rebuilt per frame.
        if !self.skin_bake_enabled {
            return;
        }
        // REN-TEMP-001I: ping-pong the bake output. LAST frame's baked vertices become
        // this frame's previous pose (skinned velocity pass); the old prev becomes this
        // frame's write target (its stale contents are fully overwritten by the bake).
        std::mem::swap(&mut self.skinned_vbuf, &mut self.skinned_vbuf_prev);
        std::mem::swap(&mut self.skinned_cap, &mut self.skinned_cap_prev);
        std::mem::swap(&mut self.bake_bind_cache, &mut self.bake_bind_cache_prev);
        self.skinned_prev_valid = self.skinned_baked_this_frame && self.skinned_vbuf_prev.is_some();
        self.skinned_baked_this_frame = false;

        // Collect distinct skinned instances by (palette_slot, mesh). One palette
        // block is one skeleton's POSE, but that skeleton is drawn as several meshes
        // (body, head, weapon), each of which needs its own baked slice against the
        // same block. Deduping by slot alone corrupts every sibling mesh.
        let mut out_base: u32 = 0;
        let mut consider = |mesh_id: u64, palette_slot: u32, rt_camera: u32, this: &mut Self| {
            if palette_slot == NO_PALETTE {
                return;
            }
            let Some(mesh) = this.meshes.get(KeyData::from_ffi(mesh_id).into()) else {
                return;
            };
            if mesh.skin.is_none() || mesh.vert_count == 0 {
                return;
            }
            if this.skin_base_vertex.contains_key(&(palette_slot, mesh_id)) {
                return;
            }
            let key = KeyData::from_ffi(mesh_id).into();
            this.skin_base_vertex.insert((palette_slot, mesh_id), out_base);
            this.bake_groups.push(BakeGroup {
                mesh: key,
                palette_base: palette_slot,
                out_base_vertex: out_base,
                instance_count: 1,
                vert_count: mesh.vert_count,
                in_base_vertex: mesh.alloc.vbase,
                rt_camera,
            });
            out_base += mesh.vert_count;
        };
        for d in draws {
            consider(d.mesh, d.palette_slot, d.camera, self);
        }
        // HW-RT diagnostics: the groups planned from the draws, before the casters and the buffer checks.
        self.rt_char_diag[6] = self.bake_groups.len() as u32;
        for c in casters {
            consider(c.mesh, c.palette_slot, BAKE_FROM_CASTER, self);
        }
        if self.bake_groups.is_empty() {
            return;
        }

        // Palette (all blocks) as a flat storage buffer, block b at b*128. Uploaded once
        // here for the compute bake; the fallback VS path's dynamic-offset UBO is skipped
        // in prepare() when the bake is on. `ensure` reports growth so the (whole-buffer)
        // cached binds referencing it can be dropped only when it actually moved.
        let mut buffers_grew = false;
        if !palette.is_empty() {
            buffers_grew |= self
                .palette_buf
                .ensure(device, std::mem::size_of_val(palette) as u64);
            queue.write_buffer(
                self.palette_buf.buf.as_ref().unwrap(),
                0,
                bytemuck::cast_slice(palette),
            );
        }

        // Grow the shared output vertex buffer (STORAGE for the compute write + VERTEX for
        // every pass' read). `out_base` is the total baked vertex count.
        let needed = out_base as u64 * BAKED_VERT_SIZE;
        if self.skinned_cap < needed || self.skinned_vbuf.is_none() {
            let cap = needed.next_power_of_two().max(64 * 1024);
            self.skinned_vbuf = Some(device.create_buffer(&wgpu::BufferDescriptor {
                label: Some("wgr_skinned_vbuf"),
                size: cap,
                // HW-RT: skinned soldiers' BLAS are built from the baked vertices (empty unless RT is active).
                usage: wgpu::BufferUsages::STORAGE | wgpu::BufferUsages::VERTEX | crate::rt::blas_input_usage(),
                mapped_at_creation: false,
            }));
            self.skinned_cap = cap;
            buffers_grew = true;
        }
        // A cached group(0) bind pins the specific palette_buf/skinned_vbuf it was built
        // against; when either regrows they are stale, so flush.
        if buffers_grew {
            self.bake_bind_cache.clear();
            self.bake_bind_cache_prev.clear();
        }

        // All group params in ONE upload (the dynamic-offset UBO strides entries by
        // min_uniform_buffer_offset_alignment). Building the whole strided region in a
        // scratch buffer and writing it once replaces the per-group write_buffer that
        // showed up in captures as a copy-per-group.
        // HW-RT diagnostics: the groups that reached the upload (casters included).
        self.rt_char_diag[7] = self.bake_groups.len() as u32;
        // The pool can outgrow one storage binding (2 GiB on the 3070; 2.28 GB on Everon with the Grove trees).
        // The bake used to stop there -- characters fell back to VS skinning, and nothing posed reached the
        // RT scene (HW-RT skinned=0, 2026-11-29). Instead each mesh reads the pool through its own window,
        // starting at a vertex that is a multiple of SKIN_WINDOW_VERTS (68-byte vertices: 64 of them are
        // 4352 bytes = 17 x 256, so the offset meets any storage-offset alignment up to 256). A pool that fits
        // keeps the whole-pool binding and the old base vertex exactly.
        let windowed = self.pool.vbuf().size() > device.limits().max_storage_buffer_binding_size as u64;
        if windowed != self.skin_bake_windowed {
            self.skin_bake_windowed = windowed;
            self.bake_bind_cache.clear();
            self.bake_bind_cache_prev.clear();
        }
        self.skin_bake_params.ensure(device, self.bake_groups.len());
        let pbuf = self.skin_bake_params.buf.as_ref().unwrap();
        let stride = self.skin_bake_params.stride as usize;
        let mut scratch = vec![0u8; self.bake_groups.len() * stride];
        for (i, g) in self.bake_groups.iter().enumerate() {
            let p = BakeParamsGpu {
                vert_count: g.vert_count,
                instance_count: g.instance_count,
                palette_base: g.palette_base,
                out_base_vertex: g.out_base_vertex,
                in_base_vertex: if windowed { g.in_base_vertex % SKIN_WINDOW_VERTS } else { g.in_base_vertex },
                _pad: [0; 3],
            };
            let off = i * stride;
            scratch[off..off + std::mem::size_of::<BakeParamsGpu>()]
                .copy_from_slice(bytemuck::bytes_of(&p));
        }
        queue.write_buffer(pbuf, 0, &scratch);

        // Ensure a cached group(0) bind exists for each group's mesh (device available
        // here; skin_bake only records). Whole-buffer palette/output + per-mesh vbuf/skin,
        // so one bind serves every instance of a mesh and persists across frames. Build
        // missing ones into a temp Vec first, then insert — keeps the self borrows disjoint.
        let (Some(pal_buf), Some(out_buf)) =
            (self.palette_buf.buf.as_ref(), self.skinned_vbuf.as_ref())
        else {
            self.bake_groups.clear();
            self.skin_base_vertex.clear();
            return;
        };
        // The bake reads every mesh's rest pose from the shared pool vbuf (binding 0),
        // offset per-group by in_base_vertex; only the per-mesh skin buffer (binding 1)
        // differs between meshes. Whole-buffer, so the bind is stable frame-to-frame.
        let pool_vbuf = self.pool.vbuf();

        // RFG-050: binding 0 is the WHOLE shared vertex pool, and a bind group entry
        // cannot exceed `max_storage_buffer_binding_size`. On stock content the pool is
        // nowhere near it; with 3,118 distinct Reforger meshes resident it reached
        // 2,281,701,376 bytes against a 2,147,483,644 limit, wgpu refused the bind, and
        // every frame after that failed `get_current_texture`. A black window, and the
        // auto-screenshot still reporting success.
        //
        // Skipping the bake is a real loss -- characters stop being GPU-skinned -- but a
        // world that says so and keeps drawing is worth more than one that dies, and the
        // line names the number that has to come down. Checked here rather than at pool
        // growth because this is the only place the whole pool is bound.
        let max_binding = device.limits().max_storage_buffer_binding_size as u64;
        let align = u64::from(device.limits().min_storage_buffer_offset_alignment.max(1));
        if windowed && (SKIN_WINDOW_VERTS as u64 * SKIN_VERT_BYTES) % align != 0 {
            // A device whose offset alignment does not divide the window step: the old refusal.
            SKIN_BAKE_OVER_LIMIT.store(pool_vbuf.size(), std::sync::atomic::Ordering::Relaxed);
            self.bake_groups.clear();
            self.skin_base_vertex.clear();
            return;
        }
        let _ = max_binding;

        let mut new_binds: Vec<(MeshKey, wgpu::BindGroup)> = Vec::new();
        for g in &self.bake_groups {
            if self.bake_bind_cache.contains_key(&g.mesh)
                || new_binds.iter().any(|(k, _)| *k == g.mesh)
            {
                continue;
            }
            let Some(mesh) = self.meshes.get(g.mesh) else {
                continue;
            };
            let Some(skin) = mesh.skin.as_ref() else {
                continue;
            };
            let bind = device.create_bind_group(&wgpu::BindGroupDescriptor {
                label: Some("wgr_skin_bake_bind"),
                layout: &self.skin_bake_layout,
                entries: &[
                    wgpu::BindGroupEntry {
                        binding: 0,
                        resource: if windowed {
                            let start = (g.in_base_vertex / SKIN_WINDOW_VERTS) as u64 * SKIN_WINDOW_VERTS as u64;
                            let verts = g.in_base_vertex as u64 - start + g.vert_count as u64;
                            wgpu::BindingResource::Buffer(wgpu::BufferBinding {
                                buffer: pool_vbuf,
                                offset: start * SKIN_VERT_BYTES,
                                size: std::num::NonZeroU64::new(verts * SKIN_VERT_BYTES),
                            })
                        } else {
                            pool_vbuf.as_entire_binding()
                        },
                    },
                    wgpu::BindGroupEntry {
                        binding: 1,
                        resource: skin.as_entire_binding(),
                    },
                    wgpu::BindGroupEntry {
                        binding: 2,
                        resource: pal_buf.as_entire_binding(),
                    },
                    wgpu::BindGroupEntry {
                        binding: 3,
                        resource: out_buf.as_entire_binding(),
                    },
                ],
            });
            new_binds.push((g.mesh, bind));
        }
        for (k, b) in new_binds {
            self.bake_bind_cache.insert(k, b);
        }
        // REN-TEMP-001I: next frame's swap may trust this buffer as "previous pose".
        self.skinned_baked_this_frame = true;
    }

    // Record the compute skin-bake pass: one dispatch per BakeGroup, skinning its verts
    // into `skinned_vbuf`. Recorded FIRST in the frame encoder so wgpu's automatic
    // storage->vertex barrier covers every later read (shadows, prepass, forward). No-op
    // when the bake is off or the frame has no skinned geometry.
    pub fn skin_bake(&self, encoder: &mut wgpu::CommandEncoder) {
        if !self.skin_bake_enabled || self.bake_groups.is_empty() {
            return;
        }
        let Some(params_bind) = self.skin_bake_params.bind.as_ref() else {
            return;
        };
        encoder.push_debug_group("wgr_skin_bake");
        let mut cp = encoder.begin_compute_pass(&wgpu::ComputePassDescriptor {
            label: Some("wgr_skin_bake"),
            timestamp_writes: None,
        });
        cp.set_pipeline(&self.skin_bake_pipeline);
        // group(0) is per-mesh (cached); only rebind it when the mesh changes from the
        // previous dispatch. group(1) is the same buffer at a per-group dynamic offset —
        // a cheap offset rebind, not a descriptor update.
        let mut last_mesh: Option<MeshKey> = None;
        for (i, g) in self.bake_groups.iter().enumerate() {
            let Some(bind) = self.bake_bind_cache.get(&g.mesh) else {
                continue;
            };
            if last_mesh != Some(g.mesh) {
                cp.set_bind_group(0, bind, &[]);
                last_mesh = Some(g.mesh);
            }
            cp.set_bind_group(
                1,
                params_bind,
                &[(i as u64 * self.skin_bake_params.stride) as u32],
            );
            let threads = g.vert_count * g.instance_count;
            cp.dispatch_workgroups(threads.div_ceil(64), 1, 1);
        }
        drop(cp);
        encoder.pop_debug_group();
    }

    // (Re)create the depth target to match the surface
    pub fn ensure_depth(&mut self, device: &wgpu::Device, width: u32, height: u32) {
        let size = (width.max(1), height.max(1));
        if self.depth_size == size && self.depth.is_some() {
            return;
        }
        if self.gi_rsm_cached_count.is_some() {
            self.abort_gi_rsm_publication();
        }
        let texture = device.create_texture(&wgpu::TextureDescriptor {
            label: Some("wgr_3d_depth"),
            size: wgpu::Extent3d {
                width: size.0,
                height: size.1,
                depth_or_array_layers: 1,
            },
            mip_level_count: 1,
            sample_count: self.sample_count,
            dimension: wgpu::TextureDimension::D2,
            format: depth_format(device),
            // TEXTURE_BINDING so the depth aspect can be sampled: the Hi-Z copy pass reads it
            // directly at 1x, and the MSAA depth-resolve pass reads it multisampled at Nx.
            usage: wgpu::TextureUsages::RENDER_ATTACHMENT | wgpu::TextureUsages::TEXTURE_BINDING,
            view_formats: &[],
        });
        let view = texture.create_view(&wgpu::TextureViewDescriptor::default());
        // Depth-aspect view (Depth24PlusStencil8 must pick an aspect explicitly).
        let depth_aspect = texture.create_view(&wgpu::TextureViewDescriptor {
            label: Some("wgr_3d_depth_sample"),
            aspect: wgpu::TextureAspect::DepthOnly,
            ..Default::default()
        });
        if let Some(dr) = self.depth_resolve.as_mut() {
            // MSAA: the depth-aspect view above is multisampled — bind it as the resolve pass'
            // source, and hand its single-sample resolved output to the Hi-Z / sampling path.
            self.depth_sample_view = Some(dr.resize(device, size.0, size.1, &depth_aspect));
            // Water gets the farthest-sample resolve (its own target) off the same MSAA source.
            self.water_depth_view = self
                .depth_resolve_far
                .as_mut()
                .map(|dr_far| dr_far.resize(device, size.0, size.1, &depth_aspect));
            self.msaa_depth_view = Some(depth_aspect);
        } else {
            self.msaa_depth_view = None;
            // 1x: consumers sample the depth target's own depth aspect directly (exact — a single
            // sample, so no A2C edge poisoning; water and Hi-Z share it).
            self.depth_sample_view = Some(depth_aspect.clone());
            self.water_depth_view = Some(depth_aspect);
        }
        self.depth = Some((texture, view));
        // View-space normal G-buffer, matched to the depth size and sample count (it is the
        // prepass' colour attachment, co-rendered with the MSAA depth). TEXTURE_BINDING is
        // harmless now; SSAO will additionally need a resolve_target on the prepass normal
        // attachment to sample it single-sample (nothing samples it yet).
        let normal = device.create_texture(&wgpu::TextureDescriptor {
            label: Some("wgr_3d_normal"),
            size: wgpu::Extent3d {
                width: size.0,
                height: size.1,
                depth_or_array_layers: 1,
            },
            mip_level_count: 1,
            sample_count: self.sample_count,
            dimension: wgpu::TextureDimension::D2,
            format: NORMAL_FORMAT,
            usage: wgpu::TextureUsages::RENDER_ATTACHMENT | wgpu::TextureUsages::TEXTURE_BINDING,
            view_formats: &[],
        });
        let normal_view = normal.create_view(&wgpu::TextureViewDescriptor::default());
        self.normal = Some((normal, normal_view));
        // Resolve target for GTAO, sized with its source. MSAA only; at 1x the prepass
        // normal above is already single-sample and normal_sample_view stays None.
        self.normal_sample_view = self.normal_resolve.as_mut().map(|nr| {
            let src = self
                .normal
                .as_ref()
                .expect("normal target just created")
                .1
                .clone();
            nr.resize(device, size.0, size.1, &src)
        });
        // GTAO reads the SINGLE-SAMPLE normal: the resolve under MSAA, the prepass target
        // itself at 1x. Depth is the nearest resolve, which is what AO wants (front surface)
        // and is already built for Hi-Z — the plan is explicit that this must be reused
        // rather than duplicated.
        self.gtao_depth_mips.resize(device, size.0, size.1);
        if let (Some(depth), Some(normal), Some(mips)) = (
            self.depth_sample_view.clone(),
            self.normal_sample_view
                .clone()
                .or_else(|| self.normal.as_ref().map(|(_, v)| v.clone())),
            self.gtao_depth_mips.view().cloned(),
        ) {
            // GTAO marches the mip chain; the blur still rejects on raw depth, which is exact
            // per-pixel and needs no chain.
            let ao = self.gtao.resize(device, size.0, size.1, &mips, &normal);
            self.gtao_blur
                .resize(device, size.0, size.1, &depth, &normal, &ao);
        }
        self.depth_size = size;
        self.depth_gen += 1;
        // The Hi-Z pyramid tracks this size; (re)allocated in prepare_cull (gated on occlusion
        // being active) so a live toggle picks up the current size without a resize.
    }

    // Single-sample UI-phase depth-stencil: the post-tonemap 2D composites to the
    // 1x swapchain and needs a matching-sample depth attachment for its (1x) pipelines. Sized
    // separately from the scene depth — under render scale (REN-TEMP-001B) the scene depth is
    // render-resolution while this one must match the OUTPUT-resolution swapchain.
    pub fn ensure_ui_depth(&mut self, device: &wgpu::Device, width: u32, height: u32) {
        let size = (width.max(1), height.max(1));
        if scene_depth_can_serve_ui(self.sample_count, self.depth_size, size) {
            self.ui_depth = None;
            return;
        }
        if self.ui_depth.is_some() && self.ui_depth_size == size {
            return;
        }
        let tex = device.create_texture(&wgpu::TextureDescriptor {
            label: Some("wgr_3d_ui_depth"),
            size: wgpu::Extent3d {
                width: size.0,
                height: size.1,
                depth_or_array_layers: 1,
            },
            mip_level_count: 1,
            sample_count: 1,
            dimension: wgpu::TextureDimension::D2,
            format: depth_format(device),
            usage: wgpu::TextureUsages::RENDER_ATTACHMENT,
            view_formats: &[],
        });
        let view = tex.create_view(&wgpu::TextureViewDescriptor::default());
        self.ui_depth = Some((tex, view));
        self.ui_depth_size = size;
    }

    pub fn depth_view(&self) -> Option<&wgpu::TextureView> {
        self.depth.as_ref().map(|(_, v)| v)
    }

    // Farthest-sample sceen depth for water's seabed reconstruction (see the field comment). Under
    // MSAA this is stale until resolve_water_depth records the far-resolve; at 1x it's the live 1x
    // depth aspect. Paired with depth_gen() for bind-group rebuild tracking.
    /// The scene depth target itself (its size, sample count and format size the water's own depth).
    pub fn depth_texture(&self) -> Option<&wgpu::Texture> {
        self.depth.as_ref().map(|(t, _)| t)
    }

    pub fn water_depth_view(&self) -> Option<&wgpu::TextureView> {
        self.water_depth_view.as_ref()
    }

    /// The multisampled scene depth (DepthOnly aspect) under MSAA, None at 1x. Same lifetime and
    /// generation as `water_depth_view` (both are rebuilt by ensure_depth only).
    pub fn msaa_depth_view(&self) -> Option<&wgpu::TextureView> {
        self.msaa_depth_view.as_ref()
    }

    // Optional post-processing snapshot: nearest covered sample, refreshed at
    // the caller's world/UI boundary rather than relying on an earlier Hi-Z pass.
    // Both the live 1x view and MSAA resolve are single-sample depth textures.
    pub fn scene_depth_snapshot(&self, encoder: &mut wgpu::CommandEncoder) -> Option<&wgpu::TextureView> {
        self.resolve_depth_sample(encoder);
        self.depth_sample_view.as_ref()
    }

    // REN-TEMP-001M: the TEXTURE behind water_depth_view, for native (NGX) interop: the
    // far-resolve under MSAA, the depth target itself at 1x (water_depth_view is then its
    // depth aspect). Without the 1x case DLSS refused to run with MSAA off and the chain fell
    // through to FSR 1, so turning MSAA off silently swapped the upscaler.
    pub fn water_depth_texture(&self) -> Option<&wgpu::Texture> {
        if self.depth_resolve.is_some() {
            self.depth_resolve_far.as_ref().and_then(|d| d.texture.as_ref())
        } else {
            self.depth.as_ref().map(|(t, _)| t)
        }
    }

    // Record the water far-resolve (MSAA depth → single-sample farthest). No-op at 1x (water_depth_view
    // is the live depth aspect). Called from the frame graph right before the water pass, independent
    // of Hi-Z occlusion (which owns the separate nearest resolve), so water always samples fresh depth.
    pub fn resolve_water_depth(&self, encoder: &mut wgpu::CommandEncoder) {
        if let Some(dr_far) = self.depth_resolve_far.as_ref() {
            dr_far.resolve(encoder);
        }
    }

    pub fn depth_gen(&self) -> u64 {
        self.depth_gen
    }

    // REN-TEMP-001H: re-draw the frame's MOVING rigid draws into the velocity target
    // (LoadOp::Load — the fullscreen camera reprojection is already there). `subset`
    // is (draws3d index, previous world relative to the previous camera), built by
    // Temporal::object_velocity_subset. Occlusion is a fragment-shader compare against
    // the far-depth resolve (this pass has no depth attachment: the scene depth is
    // multisampled, the velocity target is 1x). Mirrors draw_one's mesh addressing.
    #[allow(clippy::too_many_arguments)]
    pub fn render_object_velocity(
        &mut self,
        device: &wgpu::Device,
        queue: &wgpu::Queue,
        encoder: &mut wgpu::CommandEncoder,
        target: &wgpu::TextureView,
        draws: &[crate::ffi::WgrDraw3D],
        subset: &[(u32, [f32; 16])],
        skin_subset: &[(u32, u32)],
        veg_subset: &[(u32, f32, f32)],
        uniform: &crate::temporal::ObjVelUniform,
        veg_uniform: Option<&crate::temporal::VegVelUniform>,
    ) {
        // Skinned entries are drawable only when both sides of the bake ping-pong exist.
        let skin_ready = !skin_subset.is_empty()
            && self.skinned_prev_valid
            && self.skinned_vbuf.is_some()
            && self.skinned_vbuf_prev.is_some();
        // One-shot proof the SKINNED velocity path went live (it never had before
        // 2026-08-30: the bake it reads was default-off, and the gate above failed
        // silently). Says so once in the capture stderr, then stays quiet.
        if skin_ready {
            static SKIN_LIVE: std::sync::Once = std::sync::Once::new();
            SKIN_LIVE.call_once(|| {
                eprintln!(
                    "[wgr] skinned velocity live: {} skinned draw(s) this frame (bake ping-pong valid)",
                    skin_subset.len()
                );
            });
        }
        let veg_ready = veg_uniform.is_some() && !veg_subset.is_empty();
        if subset.is_empty() && !skin_ready && !veg_ready {
            return;
        }
        let Some(depth) = self.water_depth_view.clone() else {
            return;
        };
        if self.velocity_obj.is_none() {
            self.velocity_obj = Some(VelocityObjPass::new(device));
        }
        // Per-entry payload = velocity_obj.wgsl `VelObj`: current world then previous.
        let mut data: Vec<f32> = Vec::with_capacity(subset.len() * 32);
        for (idx, prev_rel) in subset {
            let d = &draws[*idx as usize];
            data.extend_from_slice(&d.world);
            data.extend_from_slice(prev_rel);
        }
        let bytes: &[u8] = bytemuck::cast_slice(&data);
        let vp = self.velocity_obj.as_mut().expect("velocity obj pass");
        if !bytes.is_empty() {
            if (bytes.len() as u64) > vp.ssbo_cap {
                vp.ssbo_cap = (bytes.len() as u64).next_power_of_two();
                vp.ssbo = device.create_buffer(&wgpu::BufferDescriptor {
                    label: Some("wgr_velocity_obj_worlds"),
                    size: vp.ssbo_cap,
                    usage: wgpu::BufferUsages::STORAGE | wgpu::BufferUsages::COPY_DST,
                    mapped_at_creation: false,
                });
                vp.bind = None;
            }
            queue.write_buffer(&vp.ssbo, 0, bytes);
        }
        queue.write_buffer(&vp.uniform, 0, bytemuck::bytes_of(uniform));
        // Skinned per-instance data (velocity_obj.wgsl `SkinInst`) + this frame's bind —
        // rebuilt every call, because the prev-pose buffer alternates by design.
        let mut skin_bind: Option<wgpu::BindGroup> = None;
        if skin_ready {
            let insts: Vec<[u32; 4]> = skin_subset
                .iter()
                .map(|(_, prev_base)| [*prev_base, 0, 0, 0])
                .collect();
            let ibytes: &[u8] = bytemuck::cast_slice(&insts);
            if (ibytes.len() as u64) > vp.skin_ssbo_cap {
                vp.skin_ssbo_cap = (ibytes.len() as u64).next_power_of_two();
                vp.skin_ssbo = device.create_buffer(&wgpu::BufferDescriptor {
                    label: Some("wgr_velocity_skin_insts"),
                    size: vp.skin_ssbo_cap,
                    usage: wgpu::BufferUsages::STORAGE | wgpu::BufferUsages::COPY_DST,
                    mapped_at_creation: false,
                });
            }
            queue.write_buffer(&vp.skin_ssbo, 0, ibytes);
            skin_bind = Some(device.create_bind_group(&wgpu::BindGroupDescriptor {
                label: Some("wgr_velocity_skin_bind"),
                layout: &vp.skin_layout,
                entries: &[
                    wgpu::BindGroupEntry {
                        binding: 0,
                        resource: vp.uniform.as_entire_binding(),
                    },
                    wgpu::BindGroupEntry {
                        binding: 2,
                        resource: wgpu::BindingResource::TextureView(&depth),
                    },
                    wgpu::BindGroupEntry {
                        binding: 3,
                        resource: vp.skin_ssbo.as_entire_binding(),
                    },
                    wgpu::BindGroupEntry {
                        binding: 4,
                        resource: self
                            .skinned_vbuf_prev
                            .as_ref()
                            .expect("skin_ready implies prev buffer")
                            .as_entire_binding(),
                    },
                ],
            }));
        }
        let mut veg_bind: Option<wgpu::BindGroup> = None;
        if veg_ready {
            let mut vdata: Vec<f32> = Vec::with_capacity(veg_subset.len() * 20);
            for (idx, leaf, bush) in veg_subset {
                let d = &draws[*idx as usize];
                vdata.extend_from_slice(&d.world);
                vdata.extend_from_slice(&[*leaf, *bush, 0.0, 0.0]);
            }
            let vbytes: &[u8] = bytemuck::cast_slice(&vdata);
            if (vbytes.len() as u64) > vp.veg_ssbo_cap {
                vp.veg_ssbo_cap = (vbytes.len() as u64).next_power_of_two();
                vp.veg_ssbo = device.create_buffer(&wgpu::BufferDescriptor {
                    label: Some("wgr_velocity_veg_insts"),
                    size: vp.veg_ssbo_cap,
                    usage: wgpu::BufferUsages::STORAGE | wgpu::BufferUsages::COPY_DST,
                    mapped_at_creation: false,
                });
            }
            queue.write_buffer(&vp.veg_ssbo, 0, vbytes);
            queue.write_buffer(
                &vp.veg_uniform,
                0,
                bytemuck::bytes_of(veg_uniform.expect("veg_ready")),
            );
            veg_bind = Some(device.create_bind_group(&wgpu::BindGroupDescriptor {
                label: Some("wgr_velocity_veg_bind"),
                layout: &vp.veg_layout,
                entries: &[
                    wgpu::BindGroupEntry {
                        binding: 0,
                        resource: vp.uniform.as_entire_binding(),
                    },
                    wgpu::BindGroupEntry {
                        binding: 2,
                        resource: wgpu::BindingResource::TextureView(&depth),
                    },
                    wgpu::BindGroupEntry {
                        binding: 5,
                        resource: vp.veg_uniform.as_entire_binding(),
                    },
                    wgpu::BindGroupEntry {
                        binding: 6,
                        resource: vp.veg_ssbo.as_entire_binding(),
                    },
                ],
            }));
        }
        if vp.bind.is_none() || vp.bound_depth_gen != self.depth_gen {
            vp.bind = Some(device.create_bind_group(&wgpu::BindGroupDescriptor {
                label: Some("wgr_velocity_obj_bind"),
                layout: &vp.layout,
                entries: &[
                    wgpu::BindGroupEntry {
                        binding: 0,
                        resource: vp.uniform.as_entire_binding(),
                    },
                    wgpu::BindGroupEntry {
                        binding: 1,
                        resource: vp.ssbo.as_entire_binding(),
                    },
                    wgpu::BindGroupEntry {
                        binding: 2,
                        resource: wgpu::BindingResource::TextureView(&depth),
                    },
                ],
            }));
            vp.bound_depth_gen = self.depth_gen;
        }
        // Buffer growth and bind caching above needed `vp` mutable; the draw loops
        // below interleave immutable `self` lookups (meshes, baked bases), so reborrow
        // immutably before recording.
        let vp = self.velocity_obj.as_ref().expect("velocity obj pass");
        encoder.push_debug_group("wgr_velocity_obj");
        let mut pass = encoder.begin_render_pass(&wgpu::RenderPassDescriptor {
            label: Some("wgr_velocity_obj"),
            color_attachments: &[Some(wgpu::RenderPassColorAttachment {
                view: target,
                depth_slice: None,
                resolve_target: None,
                ops: wgpu::Operations {
                    load: wgpu::LoadOp::Load,
                    store: wgpu::StoreOp::Store,
                },
            })],
            depth_stencil_attachment: None,
            timestamp_writes: None,
            occlusion_query_set: None,
            multiview_mask: None,
        });
        pass.set_index_buffer(self.pool.ibuf().slice(..), wgpu::IndexFormat::Uint32);
        if !subset.is_empty() {
            pass.set_pipeline(&vp.pipeline);
            pass.set_bind_group(0, vp.bind.as_ref().expect("velocity obj bind"), &[]);
            for (i, (idx, _)) in subset.iter().enumerate() {
                let d = &draws[*idx as usize];
                let key: MeshKey = slotmap::KeyData::from_ffi(d.mesh).into();
                let Some(mesh) = self.meshes.get(key) else {
                    continue;
                };
                // Rigid only, and stay inside the mesh's index range (mirrors draw_one).
                if d.index_begin + d.index_count > mesh.index_count {
                    continue;
                }
                let vert_off = mesh.alloc.vbase as u64 * BAKED_VERT_SIZE;
                pass.set_vertex_buffer(0, self.pool.vbuf().slice(vert_off..));
                let first = mesh.alloc.ibase + d.index_begin;
                pass.draw_indexed(first..first + d.index_count, 0, i as u32..i as u32 + 1);
            }
        }
        // REN-TEMP-001I: skinned draws — current pose from this frame's bake output
        // (sliced to the draw's baked base, exactly like draw_one), previous pose read
        // in-shader from the ping-ponged buffer by mesh-local vertex index.
        if let Some(skin_bind) = skin_bind.as_ref() {
            let cur_baked = self.skinned_vbuf.as_ref().expect("skin_ready implies cur");
            pass.set_pipeline(&vp.skin_pipeline);
            pass.set_bind_group(0, skin_bind, &[]);
            for (i, (idx, _)) in skin_subset.iter().enumerate() {
                let d = &draws[*idx as usize];
                let key: MeshKey = slotmap::KeyData::from_ffi(d.mesh).into();
                let Some(mesh) = self.meshes.get(key) else {
                    continue;
                };
                if d.index_begin + d.index_count > mesh.index_count {
                    continue;
                }
                let Some(cur_base) = self.baked_base_vertex(d.palette_slot, d.mesh) else {
                    continue;
                };
                pass.set_vertex_buffer(0, cur_baked.slice(cur_base as u64 * BAKED_VERT_SIZE..));
                let first = mesh.alloc.ibase + d.index_begin;
                pass.draw_indexed(first..first + d.index_count, 0, i as u32..i as u32 + 1);
            }
        }
        // REN-TEMP-001T: swaying vegetation — real motion vectors from the closed-form
        // sway evaluated at both frames' wind parameters. Drawn last so its (small)
        // deltas also override the camera-only reprojection under the canopy.
        if let Some(veg_bind) = veg_bind.as_ref() {
            pass.set_pipeline(&vp.veg_pipeline);
            pass.set_bind_group(0, veg_bind, &[]);
            for (i, (idx, _, _)) in veg_subset.iter().enumerate() {
                let d = &draws[*idx as usize];
                let key: MeshKey = slotmap::KeyData::from_ffi(d.mesh).into();
                let Some(mesh) = self.meshes.get(key) else {
                    continue;
                };
                if d.index_begin + d.index_count > mesh.index_count {
                    continue;
                }
                let vert_off = mesh.alloc.vbase as u64 * BAKED_VERT_SIZE;
                pass.set_vertex_buffer(0, self.pool.vbuf().slice(vert_off..));
                let first = mesh.alloc.ibase + d.index_begin;
                pass.draw_indexed(first..first + d.index_count, 0, i as u32..i as u32 + 1);
            }
        }
        drop(pass);
        encoder.pop_debug_group();
    }

    // Single-sample UI-phase depth (Some only under MSAA); the post-tonemap 2D uses it instead of
    // the multisampled scene depth so its 1x pipelines / swapchain target match.
    pub fn ui_depth_view(&self) -> Option<&wgpu::TextureView> {
        self.ui_depth.as_ref().map(|(_, v)| v)
    }

    // The prepass' view-space normal G-buffer view (the prepass colour attachment).
    pub fn normal_view(&self) -> Option<&wgpu::TextureView> {
        self.normal.as_ref().map(|(_, v)| v)
    }

    // The cascade shadow depth map as a D2Array view (or the 1x1 dummy when no shadows),
    // lent to the froxel fill so it can occlude the fog by objects + terrain (god rays).
    pub fn shadow_sample_view(&self) -> &wgpu::TextureView {
        self.shadow_target
            .as_ref()
            .map(|t| &t.sample_view)
            .unwrap_or(&self.dummy_shadow_view)
    }

    // Group-0 (camera UBO + shadow map) layout, shared with the terrain pipeline so
    // terrain reuses the world camera and shadow resources.
    pub fn camera_layout(&self) -> &wgpu::BindGroupLayout {
        &self.cameras.layout
    }

    /// The cascade light-VP dynamic UBO layout, lent to the grass shadow
    /// pipeline so blades land in the same depth array as scene casters.
    pub fn shadow_pass_layout(&self) -> &wgpu::BindGroupLayout {
        &self.shadow_pass_ubo.layout
    }

    // Camera bind group for the current frame (valid after `prepare`); index a
    // camera by `slot * camera_stride()` as the dynamic offset.
    pub fn camera_bind(&self) -> Option<&wgpu::BindGroup> {
        self.cameras.bind.as_ref()
    }

    pub fn camera_stride(&self) -> u64 {
        self.cameras.stride
    }

    fn ensure_shadow_target(&mut self, device: &wgpu::Device, res: u32, layers: u32) {
        if let Some(t) = &self.shadow_target {
            if t.res == res && t.layers == layers {
                return;
            }
        }
        let tex = device.create_texture(&wgpu::TextureDescriptor {
            label: Some("wgr_shadow_map"),
            size: wgpu::Extent3d {
                width: res,
                height: res,
                depth_or_array_layers: layers,
            },
            mip_level_count: 1,
            sample_count: 1,
            dimension: wgpu::TextureDimension::D2,
            format: SHADOW_FORMAT,
            // COPY_DST: SHADOW-CACHE copies a cascade's static layer in before its dynamic casters.
            usage: wgpu::TextureUsages::RENDER_ATTACHMENT
                | wgpu::TextureUsages::TEXTURE_BINDING
                | wgpu::TextureUsages::COPY_SRC
                | wgpu::TextureUsages::COPY_DST,
            view_formats: &[],
        });
        let layer_views = (0..layers)
            .map(|l| {
                tex.create_view(&wgpu::TextureViewDescriptor {
                    label: Some("wgr_shadow_layer"),
                    dimension: Some(wgpu::TextureViewDimension::D2),
                    base_array_layer: l,
                    array_layer_count: Some(1),
                    ..Default::default()
                })
            })
            .collect();
        let sample_view = tex.create_view(&wgpu::TextureViewDescriptor {
            label: Some("wgr_shadow_sample"),
            dimension: Some(wgpu::TextureViewDimension::D2Array),
            ..Default::default()
        });
        self.shadow_target = Some(ShadowTarget {
            tex,
            layer_views,
            sample_view,
            res,
            layers,
        });
        self.shadow_gen += 1;
        if std::env::var("WGR_SHADOW_TARGET_TRACE").is_ok_and(|v| v.trim() == "1") {
            static N: std::sync::atomic::AtomicU32 = std::sync::atomic::AtomicU32::new(0);
            let n = N.fetch_add(1, std::sync::atomic::Ordering::Relaxed);
            if n % 20 == 0 {
                self.queued_log.push(format!("[wgr] shadow target (re)allocated #{}: {res}^2 x {layers}", n + 1));
            }
        }
    }

    /// SHADOW-CACHE: the static cascade layers, one per sun cascade, same size and format as
    /// the cascade target (copied into it whole every frame). Created on first use only; a
    /// reallocation bumps `shadow_static_gen`, which invalidates every key.
    fn ensure_shadow_static(&mut self, device: &wgpu::Device, res: u32, layers: u32) {
        if let Some(t) = &self.shadow_static {
            if t.res == res && t.layers == layers {
                return;
            }
        }
        let tex = device.create_texture(&wgpu::TextureDescriptor {
            label: Some("wgr_shadow_static"),
            size: wgpu::Extent3d { width: res, height: res, depth_or_array_layers: layers },
            mip_level_count: 1,
            sample_count: 1,
            dimension: wgpu::TextureDimension::D2,
            format: SHADOW_FORMAT,
            usage: wgpu::TextureUsages::RENDER_ATTACHMENT | wgpu::TextureUsages::COPY_SRC,
            view_formats: &[],
        });
        let layer_views = (0..layers)
            .map(|l| {
                tex.create_view(&wgpu::TextureViewDescriptor {
                    label: Some("wgr_shadow_static_layer"),
                    dimension: Some(wgpu::TextureViewDimension::D2),
                    base_array_layer: l,
                    array_layer_count: Some(1),
                    ..Default::default()
                })
            })
            .collect();
        let sample_view = tex.create_view(&wgpu::TextureViewDescriptor {
            label: Some("wgr_shadow_static_all"),
            dimension: Some(wgpu::TextureViewDimension::D2Array),
            ..Default::default()
        });
        self.shadow_static = Some(ShadowTarget { tex, layer_views, sample_view, res, layers });
        self.shadow_static_gen += 1;
    }

    /// SHADOW-CACHE: this frame's (split, dynamic) cascade masks from the engine's request. Split
    /// needs the retained set (the static layer IS the retained set); without it there is nothing
    /// to cache and the cascade renders as before.
    fn shadow_split_plan(&self, pass: &WgrShadowPass, count: u32) -> (u32, u32) {
        if !self.gpu_driven_enabled || count == 0 {
            return (0, 0);
        }
        let split = (pass.cascade_keep_mask >> 8) & 0xF & ((1u32 << count.min(4)) - 1);
        let sway = self.shadow_sway[0][0] > 0.0;
        let from = shadow_cache_canopy_static_from();
        let mut dynamic = 0;
        for c in 0..count.min(4) {
            if (split >> c) & 1 != 0 && sway && c < from {
                dynamic |= 1 << c;
            }
        }
        (split, dynamic)
    }

    fn ensure_shadow_pipelines(&mut self, device: &wgpu::Device) {
        if self.shadow_pipelines.is_some() {
            return;
        }
        let vbuf_layout = Some(wgpu::VertexBufferLayout {
            array_stride: std::mem::size_of::<WgrMeshVertex>() as wgpu::BufferAddress,
            step_mode: wgpu::VertexStepMode::Vertex,
            attributes: &self.vbuf_attrs,
        });
        let skin_layout = Some(wgpu::VertexBufferLayout {
            array_stride: 8,
            step_mode: wgpu::VertexStepMode::Vertex,
            attributes: &self.skin_attrs,
        });
        let plain_buffers = [vbuf_layout.clone()];
        let skinned_buffers = [vbuf_layout, skin_layout];
        let build = |vs: &str, fs: Option<&str>, skinned: bool| {
            device.create_render_pipeline(&wgpu::RenderPipelineDescriptor {
                label: Some("wgr_shadow_depth_pipeline"),
                layout: Some(if skinned {
                    &self.shadow_skinned_layout
                } else {
                    &self.shadow_layout
                }),
                vertex: wgpu::VertexState {
                    module: &self.shadow_shader,
                    entry_point: Some(vs),
                    compilation_options: Default::default(),
                    buffers: if skinned {
                        &skinned_buffers
                    } else {
                        &plain_buffers
                    },
                },
                primitive: wgpu::PrimitiveState {
                    topology: wgpu::PrimitiveTopology::TriangleList,
                    front_face: wgpu::FrontFace::Cw,
                    // No culling: single-sided walls/roofs must still cast.
                    cull_mode: None,
                    ..Default::default()
                },
                depth_stencil: Some(wgpu::DepthStencilState {
                    format: SHADOW_FORMAT,
                    depth_write_enabled: Some(true),
                    depth_compare: Some(wgpu::CompareFunction::LessEqual),
                    stencil: wgpu::StencilState::default(),
                    bias: wgpu::DepthBiasState {
                        constant: 4,
                        slope_scale: 2.5,
                        clamp: 0.0,
                    },
                }),
                multisample: wgpu::MultisampleState::default(),
                fragment: fs.map(|entry| wgpu::FragmentState {
                    module: &self.shadow_shader,
                    entry_point: Some(entry),
                    compilation_options: Default::default(),
                    targets: &[],
                }),
                multiview_mask: None,
                cache: crate::pipeline_cache::get(&device),
            })
        };
        self.shadow_pipelines = Some(ShadowPipelines {
            solid: build("vs_solid", None, false),
            alpha: build("vs_alpha", Some("fs_alpha"), false),
            skin_solid: build("vs_skin_solid", None, true),
            skin_alpha: build("vs_skin_alpha", Some("fs_skin_alpha"), true),
        });
    }

    // LGT-026: the depth-only "clear one tile" pipeline. `LoadOp::Clear` clears the whole
    // attachment and takes no notice of the scissor, so with every local view sharing one
    // tiled layer there is no clear op that resets a SINGLE tile -- and without one, a cache
    // is impossible: view 0's clear would wipe the 23 tiles it is meant to preserve. Three
    // vertices at z = far, depth-compare Always, viewport+scissor already set to the tile.
    fn ensure_local_tile_clear(&mut self, device: &wgpu::Device) {
        if self.local_tile_clear.is_some() {
            return;
        }
        const SRC: &str = concat!(
            "@vertex\n",
            "fn vs_tile_clear(@builtin(vertex_index) vi: u32) -> @builtin(position) vec4<f32> {\n",
            "    var p = array<vec2<f32>, 3>(vec2<f32>(-1.0, -3.0), vec2<f32>(-1.0, 1.0), vec2<f32>(3.0, 1.0));\n",
            "    return vec4<f32>(p[vi], 1.0, 1.0);\n",
            "}\n",
        );
        let module = device.create_shader_module(wgpu::ShaderModuleDescriptor {
            label: Some("wgr_local_tile_clear"),
            source: wgpu::ShaderSource::Wgsl(SRC.into()),
        });
        let layout = device.create_pipeline_layout(&wgpu::PipelineLayoutDescriptor {
            label: Some("wgr_local_tile_clear_layout"),
            bind_group_layouts: &[],
            immediate_size: 0,
        });
        self.local_tile_clear = Some(device.create_render_pipeline(
            &wgpu::RenderPipelineDescriptor {
                label: Some("wgr_local_tile_clear_pipe"),
                layout: Some(&layout),
                vertex: wgpu::VertexState {
                    module: &module,
                    entry_point: Some("vs_tile_clear"),
                    buffers: &[],
                    compilation_options: Default::default(),
                },
                primitive: wgpu::PrimitiveState {
                    topology: wgpu::PrimitiveTopology::TriangleList,
                    cull_mode: None,
                    ..Default::default()
                },
                depth_stencil: Some(wgpu::DepthStencilState {
                    format: SHADOW_FORMAT,
                    depth_write_enabled: Some(true),
                    // Always, not Less: this OVERWRITES whatever the tile held last frame.
                    depth_compare: Some(wgpu::CompareFunction::Always),
                    stencil: Default::default(),
                    bias: Default::default(),
                }),
                multisample: Default::default(),
                fragment: None,
                multiview_mask: None,
                cache: crate::pipeline_cache::get(&device),
            },
        ));
    }

    // Optional demand-camera provenance. No COUNT reads, render selection or
    // retirement mutation. Required families are frozen before resource gates.
    pub(crate) fn configure_demand_view_snapshot(&self,tracker:&mut crate::demand_view_snapshot::Tracker,
        shadow:&WgrShadowPass,planar_active:bool,request:Option<(u64,u32,u64)>) {
        use crate::demand_view_snapshot as demand;
        let identity=self.cull.main_target_count_fact().identity;
        let source=request.filter(|(token,model,generation)|
            *token==identity.token&&*model==identity.model_id&&*generation==identity.source_generation).map(|_|identity);
        tracker.configure(demand::required_mask(shadow.count,shadow.local_count,
            self.interior_sky.enabled&&self.gpu_driven_enabled,self.gi.rsm_eligible.get(),planar_active),
            self.cull.instance_epoch(),source);
    }
    pub(crate) fn capture_demand_view_snapshot(&self,tracker:&mut crate::demand_view_snapshot::Tracker,
        shadow:&WgrShadowPass,reflected:Option<&WgrCamera>,reflection_size:Option<(u32,u32)>,main:Option<&WgrCamera>) {
        use crate::demand_view_snapshot as demand;
        use crate::gfx3d::view_reference_facts as indices;
        tracker.verify_instance_epoch(self.cull.instance_epoch());
        let shadow_res=self.shadow_target.as_ref().map(|target|target.res);
        for c in 0..(shadow.count as usize).min(MAX_CASCADES as usize) {
            let res=shadow_res.unwrap_or(0);
            let mut row=demand::combined_row(demand::SOLAR,2,shadow.light_vp[c],shadow.cam_pos,(res,res,0,0),0);
            if shadow_res!=Some(shadow.resolution){row.status=5;}
            tracker.capture(indices::CASCADES.start+c,row);
        }
        for k in 0..(shadow.local_count as usize).min(MAX_LOCAL_SHADOWS) {
            let (origin_x,origin_y,tile)=local_tile_rect(k as u32,shadow_res.unwrap_or(0),local_shadow_hero(shadow.local_flags));
            let mut row=demand::combined_row(demand::LOCAL,3,shadow.local_vp[k],shadow.cam_pos,
                (tile,tile,origin_x,origin_y),0);
            if shadow_res!=Some(shadow.resolution)||k>=self.local_shadow_count {row.status=5;}
            tracker.capture(indices::LOCALS.start+k,row);
        }
        // Reflection is copied from the actual widened, mirrored prepared camera,
        // not reconstructed from main getters. Atlas/target dimensions are actual.
        if let Some(camera)=reflected {
            let size=reflection_size.unwrap_or((0,0));
            tracker.capture(indices::REFLECTION,demand::Row{kind:demand::REFLECTION,provenance:4,flags:demand::NONJITTERED,
                viewport_width:size.0,viewport_height:size.1,origin:[camera.cam_pos[0],camera.cam_pos[1],camera.cam_pos[2],0.],
                projection:camera.proj,view:camera.view,..Default::default()});
        }
        let Some(camera)=main else{return;};
        let position=glam::Vec3::new(camera.cam_pos[0],camera.cam_pos[1],camera.cam_pos[2]);
        let origin=[position.x,position.y,position.z,0.];let rebase=glam::Mat4::from_translation(position);
        // EXACT retained views used by prepare_cull and frame UBO; rebuilding
        // fresh sky_vis views would describe a different round-robin cached map.
        for i in 0..sky_vis::DIRECTION_COUNT {
            let res=self.interior_sky_target.as_ref().map(|(target,_,_)|target.width()).unwrap_or(0);
            let vp=(self.interior_sky_views[i].view_proj*rebase).to_cols_array();
            let mut row=demand::combined_row(demand::INTERIOR,5,vp,origin,(res,res,0,0),demand::RETAINED_MATRIX);
            if self.interior_sky_view.is_none(){row.status=5;}
            tracker.capture(indices::INTERIOR.start+i,row);
        }
        // Planned next-draw GI matrix is numerically known independently of old
        // sampled RSM/COUNT/publication. This row proves none of those contents.
        let vp=(self.gi.rsm_view.view_proj*rebase).to_cols_array();
        let mut row=demand::combined_row(demand::GI,6,vp,origin,(gi::RSM_RES,gi::RSM_RES,0,0),demand::PLANNED_MATRIX);
        if self.interior_sky_view.is_none()||!self.gi.settings.enabled {row.status=5;}
        tracker.capture(indices::GI,row);
    }

    // Optional fixture recorder; no planning epoch is exported as a draw witness.
    pub fn begin_geometry_pass_facts(&self,shadow:&WgrShadowPass) {
        self.geometry_shadow_cull_mask.set(0);
        self.shadow_target_draw_closed_mask.set(0);
        self.local0_target_draw_closed.set(false);
        self.gi_target_draw_closed.set(false);
        self.reflection_target_draw_closed.set(false);
        self.sky0_target_draw_closed.set(false);
        self.batch_sky_draw_closed_mask.set(0);
        self.batch_local_draw_closed_mask.set(0);
        if let Some(cell)=&self.geometry_pass_facts {let mut f=cell.get();f.begin(self.cull.instance_epoch(),shadow.count,shadow.local_count);cell.set(f);}
    }
    pub fn geometry_pass_reflection_configured(&self,active:bool) {
        if active {if let Some(cell)=&self.geometry_pass_facts {let mut f=cell.get();f.required|=geometry_pass_facts::REFLECTION;cell.set(f);}}
    }
    pub fn record_geometry_reflection(&self) {
        if let Some(cell)=&self.geometry_pass_facts {let mut f=cell.get();f.record_reflection();cell.set(f);}
    }
    pub fn record_reflection_target_draw_closed(&self) {
        self.reflection_target_draw_closed.set(true);
    }
    pub fn geometry_pass_facts(&self)->Option<geometry_pass_facts::WgrGeometryPassFacts> {self.geometry_pass_facts.as_ref().map(|f|f.get().snapshot())}
    fn geometry_depth_recordable(&self,group:Option<&wgpu::BindGroup>,args:Option<&wgpu::Buffer>,counters:Option<&wgpu::Buffer>)->bool {
        self.gpu_driven_enabled && self.shadow_pass_ubo.bind.is_some() && group.is_some() && args.is_some() &&
            (!self.multi_draw_count_enabled || counters.is_some())
    }

    // LGT-026: decide which local views re-render this frame. See the field comment on
    // `local_view_key` for why the CAMERA is deliberately not part of a key.
    fn plan_local_cache(
        &mut self,
        pass: &WgrShadowPass,
        casters: &[WgrShadowCaster],
        palette: &[WgrMat4],
        count: usize,
        local: usize,
    ) {
        self.local_view_refresh.clear();
        if local == 0 {
            self.local_views_rendered = 0;
            self.local_views_cached = 0;
            self.local_view_key = [None; MAX_LOCAL_SHADOWS];
            self.local_pose_cache = None;
            self.abort_local_publications();
            return;
        }
        // The shape the cached tiles were drawn under. A change in ANY of it moves the tiles,
        // reallocates the layer, or shifts the cull-view index a cached tile was filled from --
        // all of which make a retained tile meaningless rather than merely stale.
        let shape = (pass.resolution, count, local as u32, self.shadow_gen);
        let shape_changed = shape != self.local_cache_shape;
        self.local_cache_shape = shape;
        if shape_changed {
            if let Some(caches) = &mut self.local_cached_counts {
                for cache in caches.iter_mut() { cache.invalidate(); }
            }
        }
        if shape_changed {if let Some(cell)=&self.geometry_pass_facts {let mut f=cell.get();f.local_valid_mask=0;cell.set(f);}}
        if let Some(cells) = &self.local_publications {
            // A removed light or rebuilt atlas cannot retain a publication for
            // a tile the current shape no longer addresses.
            for k in 0..self.local_publication_scope {
                if shape_changed || k >= local {
                    let cell = &cells[k];
                    let mut state = cell.get(); state.abort(); cell.set(state);
                    self.local_view_key[k] = None;
                }
            }
        }

        let flags = pass.local_flags;
        let cache_on = local_shadow_cache_env() && (flags & LOCAL_FLAG_CACHE) != 0;
        let forced = (flags & LOCAL_FLAG_FORCE_REFRESH) != 0;
        let epoch = self.cull.instance_epoch();
        // These frames draw fresh contents without observing poses. Discard old
        // witnesses so returning to cache cannot trust a pre-toggle pose.
        local_pose_cache::reset_if_uncached(&mut self.local_pose_cache, self.local_pose_cache_enabled && cache_on, forced);
        let mut pose_frame_started = false;
        let mut pose_refresh_mask = 0u32;
        let mut pose_unwitnessed_mask = 0u32;
        let mut pose_counts = [0u32; 3]; // trace-only actual/changed/unwitnessed caster observations
        let mut pose_sample = None;
        let mut pose_change_sample = None;
        let pose_trace_active = self.local_pose_trace.as_ref().is_some_and(|trace| trace.rows < 128);

        // Per-view content key over what the CPU caster list contributes to that view. The
        // GPU-driven retained set contributes too, and it is not walkable from here -- its
        // stand-in is `epoch`, which InstanceTable bumps on every add/update/remove.
        let mut keys = [0u64; MAX_LOCAL_SHADOWS];
        for key in keys.iter_mut().take(local) {
            *key = key_mix(0xcbf2_9ce4_8422_2325, epoch);
        }
        for caster in casters.iter() {
            if caster.index_count == 0 {
                continue;
            }
            let mask = caster.cascade_mask >> count;
            if mask == 0 {
                continue;
            }
            let pose_eligible = self.local_pose_cache_enabled && cache_on && !forced && caster.palette_slot != NO_PALETTE &&
                self.meshes.get(KeyData::from_ffi(caster.mesh).into()).is_some_and(|m| m.skin.is_some());
            let mut pose_observation = None;
            if pose_eligible {
                let cache = self.local_pose_cache.get_or_insert_with(|| Box::new(local_pose_cache::LocalPoseCache::new()));
                if !pose_frame_started { cache.begin_frame(); pose_frame_started = true; }
                // OR, separate from the legacy XOR content hash: duplicated
                // caster contributions must not cancel a changed-pose verdict.
                let observation = cache.observe(caster.palette_slot, palette);
                pose_observation = observation;
                pose_refresh_mask |= local_pose_cache::refresh_mask(observation, mask);
                pose_unwitnessed_mask |= local_pose_cache::unwitnessed_mask(observation, mask);
                if pose_trace_active {
                    pose_counts[0] = pose_counts[0].saturating_add(1);
                    if observation.is_some_and(|(_, changed)| changed) { pose_counts[1] = pose_counts[1].saturating_add(1); }
                    if observation.is_none() { pose_counts[2] = pose_counts[2].saturating_add(1); }
                }
            }
            // ABSOLUTE position, quantised: `world` is camera-relative, and the point of the
            // key is to be blind to the camera and sensitive to the caster.
            let ax = key_pos_cm(caster.world[12] + pass.cam_pos[0]);
            let ay = key_pos_cm(caster.world[13] + pass.cam_pos[1]);
            let az = key_pos_cm(caster.world[14] + pass.cam_pos[2]);
            // ...and its orientation, at ~1e-3, so a turning vehicle invalidates but numerical
            // noise in a parked one does not.
            let mut rot = 0u64;
            for i in [0usize, 1, 2, 4, 5, 6, 8, 9, 10] {
                rot = key_mix(rot, ((caster.world[i] * 1000.0).round() as i64) as u64);
            }
            let ident = key_mix(
                key_mix(
                    key_mix(caster.mesh, u64::from(caster.index_begin)),
                    u64::from(caster.index_count),
                ),
                u64::from(caster.palette_slot),
            );
            let contrib = key_mix(key_mix(key_mix(key_mix(ident, ax), ay), az), rot);
            if pose_trace_active && pose_eligible {
                let sample = (caster.mesh, caster.palette_slot, pose_observation.map_or(0, |p| p.0),
                    contrib, caster.index_begin, caster.index_count);
                if pose_sample.is_none() { pose_sample = Some(sample); }
                if pose_change_sample.is_none() && pose_observation.is_some_and(|(_, changed)| changed) {
                    pose_change_sample = Some(sample);
                }
            }
            for (k, key) in keys.iter_mut().enumerate().take(local) {
                if mask & (1u32 << k) != 0 {
                    // XOR-accumulate: the caster list's ORDER is not part of what a view
                    // renders, and making it part of the key would invalidate on a re-sort.
                    *key ^= contrib;
                }
            }
        }

        for k in 0..local {
            // The light's own parameters are hashed engine-side (absolute space); bit k of
            // local_dirty_mask is that verdict.
            let light_moved = (pass.local_dirty_mask & (1u32 << k)) != 0;
            let stale = match self.local_view_key[k] {
                Some(prev) => prev != keys[k] || light_moved,
                // Never drawn: it MUST render. A tile nobody filled is not "cached", it is
                // whatever the allocator left there, and it is sampled every frame.
                None => true,
            };
            let unpublished = self.local_publications.as_ref().is_some_and(|cells| {
                k < self.local_publication_scope && cells[k].get().needs_refresh()
            });
            let stale = local_shadow_refresh_needed(stale, unpublished);
            if !cache_on || forced || shape_changed || stale || pose_refresh_mask & (1u32 << k) != 0 {
                if let Some(caches) = &mut self.local_cached_counts { caches[k].invalidate(); }
                self.local_view_refresh.push(k);
                if let Some(cell)=&self.geometry_pass_facts {let mut f=cell.get();f.invalidate_local(k);cell.set(f);}
                // Refused pose witnesses may draw, but cannot certify cached
                // tile contents. Reentry must refresh even if old valid pose returns.
                let candidate = local_pose_cache::published_key(keys[k], pose_unwitnessed_mask & (1u32 << k) != 0);
                if k < self.local_publication_scope {
                    if let Some(cells) = &self.local_publications {
                        let cell = &cells[k];
                        let mut state = cell.get();
                        let identity = local_publication::LocalTileIdentity {
                            tile_index: k,
                            key: keys[k], instance_epoch: epoch, shape,
                            cull_index: count + k,
                        };
                        if candidate.is_some() && state.plan(identity) {
                            // Keep the old key unpublished until the final submit and
                            // successful render return. Failure forces a fresh tile.
                            cell.set(state);
                            continue;
                        }
                        state.abort();
                        cell.set(state);
                        self.local_view_key[k] = None;
                        continue;
                    }
                }
                self.local_view_key[k] = candidate;
            }
        }
        self.local_views_rendered = self.local_view_refresh.len() as u32;
        self.local_views_cached = (local - self.local_view_refresh.len()) as u32;
        if let Some(trace) = &mut self.local_pose_trace {
            trace.plans = trace.plans.saturating_add(1);
            if trace.rows < 128 {
                // Preserve actual event fields together. A brief transition
                // between periodic samples must not disappear from diagnostics.
                if let Some(sample) = pose_change_sample {
                    trace.last_change = Some(LocalPoseTraceEvent { plan: trace.plans, counts: pose_counts,
                        refresh_mask: pose_refresh_mask, unwitnessed_mask: pose_unwitnessed_mask,
                        rendered: self.local_views_rendered, cached: self.local_views_cached, epoch,
                        light_dirty: pass.local_dirty_mask, sample });
                }
                if trace.plans <= 4 || trace.plans % 120 == 0 {
                    LocalPoseTraceEvent { plan: trace.plans, counts: pose_counts,
                        refresh_mask: pose_refresh_mask, unwitnessed_mask: pose_unwitnessed_mask,
                        rendered: self.local_views_rendered, cached: self.local_views_cached, epoch,
                        light_dirty: pass.local_dirty_mask,
                        sample: pose_sample.unwrap_or((0, NO_PALETTE, 0, 0, 0, 0)) }.log(false, self.local_pose_cache_enabled);
                    trace.rows += 1;
                    if trace.rows < 128 {
                        if let Some(event) = trace.last_change.take() {
                            event.log(true, self.local_pose_cache_enabled); trace.rows += 1;
                        }
                    }
                    if trace.rows == 128 {
                        trace.last_change = None;
                        eprintln!("[wgr] local pose cache: trace truncated after128rows; CPU-listed scope only");
                    }
                }
            }
        }
    }

    /// LGT-026: how many local shadow views re-rendered / were re-used this frame.
    pub fn local_shadow_view_stats(&self) -> (u32, u32) {
        (self.local_views_rendered, self.local_views_cached)
    }

    pub fn prepare_shadows(
        &mut self,
        device: &wgpu::Device,
        queue: &wgpu::Queue,
        pass: &WgrShadowPass,
        casters: &[WgrShadowCaster],
        palette: &[WgrMat4],
        grass: &Grass,
    ) {
        refresh_draw_switches();
        let count = pass.count.min(MAX_CASCADES);
        // Bits 0..3 only: the SHADOW-CACHE bits above them are read through shadow_split_plan.
        self.shadow_keep_mask.set(if count > 0 { pass.cascade_keep_mask & 0xF } else { 0 });
        self.shadow_split_mask.set(0);
        self.shadow_split_dynamic.set(0);
        self.shadow_static_refresh.set(0);
        // LGT-010: local views are work too. At night the sun has no cascades (count == 0)
        // and this used to return immediately -- so a spot light's shadow was impossible for
        // exactly the hours a spot light exists for.
        let want_local = (pass.local_count as usize).min(MAX_LOCAL_SHADOWS);
        // The GPU-driven set casts its own shadows (draw_gpu_driven_shadow), so the target +
        // pass UBO must be set up even when there are no CPU casters this frame; only the CPU
        // caster bucketing below is skipped when `casters` is empty.
        let gpu_shadows = self.gpu_driven_enabled;
        // The third term is a "nothing to draw" test, and it was written when the only
        // possible caster sources were the sun's. A local view still needs its TARGET and its
        // pass UBO built even on a frame with no casters at all -- otherwise shadow_map_read
        // has nothing to read and the map cannot even be looked at.
        if (count == 0 && want_local == 0)
            || pass.resolution == 0
            || (casters.is_empty() && !gpu_shadows && !grass.casts_shadows() && want_local == 0)
        {
            self.shadow_plan.clear();
            self.local_shadow_count = 0;
            self.local_view_refresh.clear();
            self.local_views_rendered = 0;
            self.local_views_cached = 0;
            // Nothing renders this frame, so nothing that is cached can be trusted next frame
            // either -- the tiles keep their contents but the world moved on without them.
            self.local_view_key = [None; MAX_LOCAL_SHADOWS];
            self.abort_local_publications();
            return;
        }
        // LGT-010: local light views live in layers count..count+local-1 of the SAME depth
        // array. One array, three families -- the cascades, the sky-visibility map and now
        // the spots -- which is what keeps this to one pipeline and one bind group.
        let local = (pass.local_count as usize).min(MAX_LOCAL_SHADOWS);
        self.local_shadow_count = local;
        self.local_shadow_first_layer = count as usize;
        // LGT-015: the local views share ONE layer, tiled. `+1` not `+local`.
        // SHADOW-LAYER-KEEP (2026-11-22, `WGR_SHADOW_LAYER_KEEP=0` = before): the local views' layer, once
        // allocated, stays while the resolution does. A daylight point light that blinks (a muzzle flash) used to
        // resize the array every time it came and went -- a new texture, every sun cascade re-rendered (shadow_gen)
        // and the local layer drawn into fresh, uninitialised memory. An unused layer is never sampled (local_ctl.x
        // is the light count), so keeping it changes no pixel; it costs one layer of VRAM after the first light.
        let want_layers = count + u32::from(local > 0);
        let layers = match &self.shadow_target {
            Some(t) if shadow_layer_keep() && t.res == pass.resolution && t.layers == want_layers + 1 && local == 0 => t.layers,
            _ => want_layers,
        };
        self.ensure_shadow_target(device, pass.resolution, layers);
        // SHADOW-CACHE: which cascades split this frame, and which of their static layers must be
        // re-drawn first -- the engine's reasons (bits 16..19) plus the renderer's own: a new
        // layer, a changed retained set, a changed canopy partition, or a matrix that is not the
        // layer's own carried to this camera.
        let (split, dynamic) = self.shadow_split_plan(pass, count);
        self.shadow_split_mask.set(split);
        self.shadow_split_dynamic.set(dynamic);
        let mut refresh = 0u32;
        if split != 0 {
            self.ensure_shadow_static(device, pass.resolution, count);
            let epoch = self.cull.instance_epoch();
            let cam = [pass.cam_pos[0], pass.cam_pos[1], pass.cam_pos[2]];
            let mut forced = 0u32;
            for c in 0..count.min(4) as usize {
                if (split >> c) & 1 == 0 {
                    self.shadow_static_key[c].set(None);
                    continue;
                }
                let asked = (pass.cascade_keep_mask >> (16 + c)) & 1 != 0;
                let canopy_static = (dynamic >> c) & 1 == 0;
                let leaf = if canopy_static { self.leaf_loss.to_bits() } else { 0 };
                let valid = self.shadow_static_key[c].get().is_some_and(|k| {
                    k.layer_gen == self.shadow_static_gen && k.epoch == epoch && k.canopy_static == canopy_static &&
                        k.leaf == leaf && shadow_static_matches(&k, &pass.light_vp[c], cam)
                });
                if asked || !valid {
                    refresh |= 1 << c;
                    forced += u32::from(!asked);
                }
            }
            let mut st = self.shadow_static_stats.get();
            st[0] += split.count_ones();
            st[1] += refresh.count_ones();
            st[2] += forced;
            if st[0] >= 1800 {
                self.queued_log.push(format!(
                    "[wgr] shadow cache: {} of {} split cascade-frames re-drew the static layer ({} on the renderer's \
                     own check: new layer, retained-set change or matrix mismatch); canopies dynamic mask 0x{:X}",
                    st[1], st[0], st[2], dynamic));
                st = [0; 3];
            }
            self.shadow_static_stats.set(st);
        } else {
            for k in &self.shadow_static_key {
                k.set(None);
            }
        }
        self.shadow_static_refresh.set(refresh);
        self.ensure_shadow_pipelines(device);
        self.ensure_local_tile_clear(device);
        self.plan_local_cache(pass, casters, palette, count as usize, local);

        self.shadow_pass_ubo
            .ensure(device, LOCAL_UBO_SLOT + MAX_LOCAL_SHADOWS);
        let buf = self.shadow_pass_ubo.buf.as_ref().unwrap();
        for c in 0..count as usize {
            let entry = ShadowPassUbo {
                light_vp: pass.light_vp[c],
                cam_pos: [pass.cam_pos[0], pass.cam_pos[1], pass.cam_pos[2], self.shadow_season_lane()],
                sway_d: self.shadow_sway[0],
                sway_e: self.shadow_sway[1],
            };
            queue.write_buffer(
                buf,
                c as u64 * self.shadow_pass_ubo.stride,
                bytemuck::bytes_of(&entry),
            );
        }
        for k in 0..local {
            let entry = ShadowPassUbo {
                light_vp: pass.local_vp[k],
                cam_pos: [pass.cam_pos[0], pass.cam_pos[1], pass.cam_pos[2], self.shadow_season_lane()],
                sway_d: self.shadow_sway[0],
                sway_e: self.shadow_sway[1],
            };
            queue.write_buffer(
                buf,
                (LOCAL_UBO_SLOT + k) as u64 * self.shadow_pass_ubo.stride,
                bytemuck::bytes_of(&entry),
            );
        }

        // No CPU casters (GPU-driven set casts on its own): the target + pass UBO above are all
        // the GPU shadow draw needs, so skip the CPU bucketing entirely.
        self.shadow_plan.clear();
        if casters.is_empty() {
            return;
        }

        // Bucket casters per cascade into instanced draws (mirrors plan_3d for the color
        // pass). Depth-only casters are all order-independent, so within a cascade we
        // coalesce non-skinned casters by (mesh, section, alpha, texture, sampler) and
        // pack their GPU data contiguously — one instanced draw per bucket instead of one
        // draw per caster. Skinned casters can't instance (per-caster palette offset), so
        // each is its own count-1 bucket. The packed array is laid out per (cascade,
        // bucket); a caster in several cascades is packed once per cascade (its data is
        // cascade-independent, but its bucket position isn't).
        let mut caster_gpu: Vec<ShadowCasterGpu> = Vec::with_capacity(casters.len());
        // SKIN-PALETTE-ARRAY: each packed caster's palette block (0 for a rigid one), and the skinned casters' own
        // buckets: with the palette as one array they instance like rigid ones (mesh, section, alpha, texture).
        let skin_array = skin_palette_array();
        let mut caster_blocks: Vec<u32> = Vec::with_capacity(if skin_array { casters.len() } else { 0 });
        let mut skin_bucket_index: FxHashMap<ShadowBucketKey, usize> = FxHashMap::default();
        let mut bucket_index: FxHashMap<ShadowBucketKey, usize> = FxHashMap::default();
        // UMBAU-U1d (see shadow_batch_baked)
        let u1d = shadow_batch_baked() && shadow_state_track() && self.indirect_enabled && self.skinned_vbuf.is_some();
        let mut baked_list: Vec<((bool, u64, usize), (u32, u32))> = Vec::new();
        let mut shadow_args: Vec<DrawIndexedIndirectArgs> = Vec::new();
        // UMBAU-U1f (see shadow_multi_rigid): same gates as U1d
        let u1f = shadow_multi_rigid() && shadow_state_track() && self.indirect_enabled;
        let mut rigid_multi: Vec<(usize, u32, u32)> = Vec::new();
        // UMBAU-A4: [bucket draws without U1d, draw calls now] over all views, plus baked casters
        let class_on = direct_class_on();
        let mut shadow_class = [0u32; 2];
        // LGT-010: views, not cascades. 0..count are the sun's; count..count+local are the
        // spot lights'. A caster's mask bit is its VIEW index throughout -- C++ sets bit
        // count+k for the lights whose volume it falls in -- so one plan and one loop serve
        // both families and there is no second index space to get wrong.
        for c in 0..(count as usize + local) {
            // Buckets in first-seen order + their member caster indices.
            let mut buckets: Vec<(u32, Vec<u32>)> = Vec::new();
            bucket_index.clear();
            let mut skin_buckets: Vec<(u32, Vec<u32>)> = Vec::new();
            skin_bucket_index.clear();
            let mut cascade: Vec<ShadowBucket> = Vec::new();
            for (i, caster) in casters.iter().enumerate() {
                if caster.cascade_mask & (1 << c) == 0 || caster.index_count == 0 {
                    continue;
                }
                let Some(mesh) = self.meshes.get(KeyData::from_ffi(caster.mesh).into()) else {
                    continue;
                };
                if caster.index_begin + caster.index_count > mesh.index_count {
                    continue;
                }
                let alpha = caster.alpha_ref > 0.0;
                // Baked casters (docs/compute-skin-bake-plan.md) route through the RIGID
                // depth pipeline reading skinned_vbuf; `skinned` = the VS-skinning fallback.
                let baked = if mesh.skin.is_some() {
                    self.baked_draw_base(caster.palette_slot, caster.mesh)
                } else {
                    None
                };
                let skinned =
                    caster.palette_slot != NO_PALETTE && mesh.skin.is_some() && baked.is_none();
                if skinned && skin_array && skin_instance_on() {
                    let key = ShadowBucketKey {
                        mesh: caster.mesh,
                        index_begin: caster.index_begin,
                        index_count: caster.index_count,
                        alpha,
                        texture_id: if alpha { caster.texture_id } else { 0 },
                        sampler: if alpha { caster.sampler.0 } else { 0 },
                    };
                    let bi = *skin_bucket_index.entry(key).or_insert_with(|| {
                        skin_buckets.push((i as u32, Vec::new()));
                        skin_buckets.len() - 1
                    });
                    skin_buckets[bi].1.push(i as u32);
                } else if skinned {
                    // Skinned casters read the bone palette, not the SSBO; base_instance is
                    // unused by their shader, but pack an entry so the array stays dense.
                    let base = caster_gpu.len() as u32;
                    caster_gpu.push(ShadowCasterGpu {
                        world: caster.world,
                        conform0: caster.conform0,
                        conform2: caster.conform2,
                    });
                    // SKIN-PALETTE-ARRAY with WGR_SKIN_INSTANCE=0: one caster, its own block
                    if skin_array { caster_blocks.push(caster.palette_slot); }
                    cascade.push(ShadowBucket {
                        repr: i as u32,
                        base,
                        count: 1,
                        multi: 0,
                        arg_offset: 0,
                    });
                } else if let Some(bv) = baked.filter(|_| u1d) {
                    // UMBAU-U1d: grouped below, after the view's casters are walked.
                    let tex = if alpha { caster.texture_id } else { 0 };
                    baked_list.push(((alpha, tex, caster.sampler.index()), (i as u32, bv)));
                } else if baked.is_some() {
                    // Baked caster: the rigid vs_solid/vs_alpha reads casters[instance].world,
                    // so pack an IDENTITY world (the pose's world is folded into the palette,
                    // already applied by the bake). Each pose is unique, so it can't coalesce
                    // with the rigid mesh's buffer — its own count-1 bucket.
                    let base = caster_gpu.len() as u32;
                    caster_gpu.push(ShadowCasterGpu {
                        world: IDENTITY_MAT4,
                        conform0: [0.0; 4],
                        conform2: [0.0; 4],
                    });
                    if skin_array { caster_blocks.push(0); }
                    cascade.push(ShadowBucket {
                        repr: i as u32,
                        base,
                        count: 1,
                        multi: 0,
                        arg_offset: 0,
                    });
                } else {
                    let key = ShadowBucketKey {
                        mesh: caster.mesh,
                        index_begin: caster.index_begin,
                        index_count: caster.index_count,
                        alpha,
                        texture_id: if alpha { caster.texture_id } else { 0 },
                        sampler: if alpha { caster.sampler.0 } else { 0 },
                    };
                    let bi = *bucket_index.entry(key).or_insert_with(|| {
                        buckets.push((i as u32, Vec::new()));
                        buckets.len() - 1
                    });
                    buckets[bi].1.push(i as u32);
                }
            }
            // UMBAU-U1f: rigid buckets grouped by what the loop binds for them.
            let buckets: Vec<(u32, Vec<u32>)> = if u1f && buckets.len() > 1 {
                let keyed: Vec<((bool, u64, usize), (u32, Vec<u32>))> = buckets
                    .into_iter()
                    .map(|(repr, members)| {
                        let c = &casters[repr as usize];
                        let alpha = c.alpha_ref > 0.0;
                        ((alpha, if alpha { c.texture_id } else { 0 }, c.sampler.index()), (repr, members))
                    })
                    .collect();
                let mut out = Vec::with_capacity(keyed.len());
                // where the flush below will pack the next bucket
                let mut packed = caster_gpu.len() as u32;
                for (_, group) in group_by_first_seen(&keyed) {
                    let n = group.len() as u32;
                    let arg_offset = (shadow_args.len() as u64 * INDIRECT_ARG_SIZE) as u32;
                    for (k, (repr, members)) in group.into_iter().enumerate() {
                        let base = packed;
                        packed += members.len() as u32;
                        if n >= 2 {
                            let c = &casters[repr as usize];
                            let (ibase, vbase) = self
                                .meshes
                                .get(KeyData::from_ffi(c.mesh).into())
                                .map_or((0, 0), |m| (m.alloc.ibase, m.alloc.vbase));
                            shadow_args.push(DrawIndexedIndirectArgs {
                                index_count: c.index_count,
                                instance_count: members.len() as u32,
                                first_index: ibase + c.index_begin,
                                base_vertex: vbase as i32,
                                first_instance: base,
                            });
                            rigid_multi.push((out.len(), if k == 0 { n } else { SHADOW_RUN_MEMBER }, arg_offset));
                        }
                        out.push((repr, members));
                    }
                }
                out
            } else {
                buckets
            };
            let flush_start = cascade.len();
            // Flush the cascade's coalesced buckets: pack each contiguously.
            for (repr, members) in buckets {
                let base = caster_gpu.len() as u32;
                let bcount = members.len() as u32;
                for &mi in &members {
                    let caster = &casters[mi as usize];
                    caster_gpu.push(ShadowCasterGpu {
                        world: caster.world,
                        conform0: caster.conform0,
                        conform2: caster.conform2,
                    });
                    if skin_array { caster_blocks.push(0); }
                }
                cascade.push(ShadowBucket {
                    repr,
                    base,
                    count: bcount,
                    multi: 0,
                    arg_offset: 0,
                });
            }
            for (i, multi, arg_offset) in rigid_multi.drain(..) {
                cascade[flush_start + i].multi = multi;
                cascade[flush_start + i].arg_offset = arg_offset;
            }
            // SKIN-PALETTE-ARRAY: the skinned buckets, each one instanced draw over its members' records.
            for (repr, members) in skin_buckets {
                let base = caster_gpu.len() as u32;
                for &mi in &members {
                    let caster = &casters[mi as usize];
                    caster_gpu.push(ShadowCasterGpu { world: caster.world, conform0: caster.conform0, conform2: caster.conform2 });
                    caster_blocks.push(caster.palette_slot);
                }
                cascade.push(ShadowBucket { repr, base, count: members.len() as u32, multi: 0, arg_offset: 0 });
            }
            // UMBAU-U1d: this view's baked casters, one multi-draw per (alpha, texture, sampler).
            for (_, members) in group_by_first_seen(&baked_list) {
                let n = members.len() as u32;
                let arg_offset = (shadow_args.len() as u64 * INDIRECT_ARG_SIZE) as u32;
                for (k, &(mi, bv)) in members.iter().enumerate() {
                    let caster = &casters[mi as usize];
                    let base = caster_gpu.len() as u32;
                    caster_gpu.push(ShadowCasterGpu {
                        world: IDENTITY_MAT4,
                        conform0: [0.0; 4],
                        conform2: [0.0; 4],
                    });
                    if skin_array { caster_blocks.push(0); }
                    let multi = if n < 2 { 0 } else if k == 0 { n } else { SHADOW_RUN_MEMBER };
                    if n >= 2 {
                        // the mesh was resolved when the caster was bucketed a moment ago
                        let ibase = self.meshes.get(KeyData::from_ffi(caster.mesh).into()).map_or(0, |m| m.alloc.ibase);
                        shadow_args.push(DrawIndexedIndirectArgs {
                            index_count: caster.index_count,
                            instance_count: 1,
                            first_index: ibase + caster.index_begin,
                            base_vertex: bv as i32,
                            first_instance: base,
                        });
                    }
                    cascade.push(ShadowBucket { repr: mi, base, count: 1, multi, arg_offset });
                }
            }
            baked_list.clear();
            if class_on {
                // without U1d every bucket is one call; with it a run's members are not
                shadow_class[0] += cascade.len() as u32;
                shadow_class[1] += cascade.iter().filter(|b| b.multi != SHADOW_RUN_MEMBER).count() as u32;
            }
            self.shadow_plan.push(cascade);
        }
        // UMBAU-U1d: the views' baked-caster runs.
        if !shadow_args.is_empty() {
            let bytes = shadow_args.len() as u64 * INDIRECT_ARG_SIZE;
            if self.shadow_batch_args_cap < bytes || self.shadow_batch_args.is_none() {
                let cap = bytes.next_power_of_two().max(4096);
                self.shadow_batch_args = Some(device.create_buffer(&wgpu::BufferDescriptor {
                    label: Some("wgr_shadow_batch_args"),
                    size: cap,
                    usage: wgpu::BufferUsages::INDIRECT | wgpu::BufferUsages::COPY_DST,
                    mapped_at_creation: false,
                }));
                self.shadow_batch_args_cap = cap;
            }
            queue.write_buffer(self.shadow_batch_args.as_ref().unwrap(), 0, bytemuck::cast_slice(&shadow_args));
        }
        if class_on {
            static FRAMES: std::sync::atomic::AtomicU32 = std::sync::atomic::AtomicU32::new(0);
            if FRAMES.fetch_add(1, std::sync::atomic::Ordering::Relaxed) % 300 == 0 {
                let baked = casters.iter().filter(|c| {
                    self.meshes.get(KeyData::from_ffi(c.mesh).into()).is_some_and(|m| m.skin.is_some())
                        && self.baked_draw_base(c.palette_slot, c.mesh).is_some()
                }).count();
                self.queued_log.push(format!(
                    "[wgr] UMBAU-A4 shadow class: {} views, {} casters ({} baked) | bucket draws {} -> draw calls {} (U1d {}, U1f {})",
                    count as usize + local, casters.len(), baked, shadow_class[0], shadow_class[1],
                    if u1d { "on" } else { "off" }, if u1f { "on" } else { "off" }
                ));
            }
        }
        // Upload the whole reordered array in ONE write_buffer (indexed in-shader by
        // base_instance) — replaces the per-caster dynamic-UBO write loop.
        let grew = self
            .shadow_caster_ssbo
            .ensure(device, std::mem::size_of_val(caster_gpu.as_slice()) as u64);
        let buf = self.shadow_caster_ssbo.buf.as_ref().unwrap();
        if !caster_gpu.is_empty() {
            queue.write_buffer(buf, 0, bytemuck::cast_slice(&caster_gpu));
        }
        if skin_array {
            debug_assert_eq!(caster_blocks.len(), caster_gpu.len());
            self.shadow_skin_blocks_grew |= self.shadow_skin_blocks.ensure(device, (caster_blocks.len().max(1) * 4) as u64);
            if let Some(b) = self.shadow_skin_blocks.buf.as_ref() {
                if !caster_blocks.is_empty() {
                    queue.write_buffer(b, 0, bytemuck::cast_slice(&caster_blocks));
                }
            }
            self.shadow_skin_blocks_grew |= grew;
        }
        if grew || self.shadow_caster_bind.is_none() {
            self.shadow_caster_bind = Some(device.create_bind_group(&wgpu::BindGroupDescriptor {
                label: Some("wgr_shadow_caster_bind"),
                layout: &self.shadow_caster_layout,
                entries: &[wgpu::BindGroupEntry {
                    binding: 0,
                    resource: buf.as_entire_binding(),
                }],
            }));
        }
    }

    pub fn render_shadow_passes(
        &self,
        device: &wgpu::Device,
        encoder: &mut wgpu::CommandEncoder,
        textures: &SharedTextures,
        pass: &WgrShadowPass,
        casters: &[WgrShadowCaster],
        grass: &Grass,
        timers: &crate::gpu_timers::GpuTimers,
    ) {
        let count = pass.count.min(MAX_CASCADES);
        // LGT-010: see prepare_shadows -- a night frame has no sun cascades and still has
        // local light views to render.
        let gpu_shadows = self.gpu_driven_enabled;
        if (count == 0 && self.local_shadow_count == 0)
            || (casters.is_empty() && !gpu_shadows && !grass.casts_shadows())
        {
            return;
        }
        let (Some(target), Some(pass_bind)) = (
            self.shadow_target.as_ref(),
            self.shadow_pass_ubo.bind.as_ref(),
        ) else {
            return;
        };
        // CPU caster resources (absent when this frame has no CPU casters).
        let cpu = self
            .shadow_pipelines
            .as_ref()
            .zip(self.shadow_caster_bind.as_ref());

        // Which cascades get grass blades. C++ derives the mask from the cascade split
        // distances and the grass reach (see the note at the draw_shadow call below).
        //
        // WGR_GRASS_SHADOW_CASCADES OVERRIDES the mask rather than intersecting it, so
        // `=4` restores the old unconditional behaviour exactly and the optimisation can be
        // A/B'd on one binary. Intersecting would have made the "off" arm impossible to
        // express, which is how a change ends up shipped with no measured before-and-after.
        let grass_mask: u32 = {
            static ONCE: std::sync::OnceLock<Option<u32>> = std::sync::OnceLock::new();
            let forced = *ONCE.get_or_init(|| {
                std::env::var("WGR_GRASS_SHADOW_CASCADES")
                    .ok()
                    .and_then(|v| v.parse::<u32>().ok())
                    .map(|n| {
                        let n = n.min(MAX_CASCADES);
                        if n == 0 { 0 } else { (1u32 << n) - 1 }
                    })
            });
            forced.unwrap_or(pass.grass_cascade_mask)
        };
        let local = self.local_shadow_count;
        // LGT-015: locals are tiles in ONE layer now, so the layer count no longer caps the
        // view count -- clamping `total_views` to it would have silently dropped every local
        // view past the first.
        let total_views = count as usize + local;
        let local_hero = local_shadow_hero(pass.local_flags);
        // LGT-026: one bracket around the whole local block (see the region choice below).
        let mut local_timer_open = false;
        for c in 0..total_views {
            // Which pass-UBO slot holds this view's light view-projection. The cascades are
            // slots 0..count-1; the locals sit past the sky-visibility block so all three
            // families can be live in one frame without colliding.
            let ubo_slot = if c < count as usize {
                c
            } else {
                LOCAL_UBO_SLOT + (c - count as usize)
            };
            let is_local = c >= count as usize;
            // LGT-015: every local view renders into the SAME layer, each in its own tile, so
            // only the first may clear it -- the rest must load or they erase their neighbours.
            let attach_layer = if is_local { count as usize } else { c };
            let local_index = c - count as usize;
            // LGT-026: a cached tile is not re-rendered at all. This is the whole saving --
            // no pass, no cull consumption, no clear.
            if is_local && !self.local_view_refresh.contains(&local_index) {
                continue;
            }
            // PERF 2026-10-14: a far sun cascade the engine kept from an earlier frame is the
            // same saving -- its layer already holds depth for the box it is sampled with.
            // shadow_keep_mask, not pass.cascade_keep_mask: prepare_cull may have vetoed a keep
            // whose receiver planes no longer cover the slice (SOLSTICE-PORT-2 (b)).
            if !is_local && c < 32 && (self.shadow_keep_mask.get() >> c) & 1 != 0 &&
                self.shadow_gen_rendered.get() == self.shadow_gen {
                continue;
            }
            // PERF-SHADOW-CULL-SKIP guard: this cascade renders, so its args must be this frame's.
            if !is_local && c < 32 && (self.shadow_cull_skipped_mask.get() >> c) & 1 != 0 {
                self.cull.dispatch_shadow(encoder, c);
                self.shadow_cull_skipped_mask.set(self.shadow_cull_skipped_mask.get() & !(1 << c));
            }
            // SHADOW-CACHE: a split cascade starts from its static layer rather than a clear.
            let split_c = !is_local && c < 4 && (self.shadow_split_mask.get() >> c) & 1 != 0 &&
                self.shadow_static.as_ref().is_some_and(|s| s.res == target.res && (c as u32) < s.layers);
            let dynamic_c = split_c && (self.shadow_split_dynamic.get() >> c) & 1 != 0;
            // LGT-026: and so a local view can no longer CLEAR THE LAYER, because the tiles it
            // would wipe are the cached ones it is being run beside. Every local view loads and
            // resets only its own tile, with the clear-quad below.
            let depth_load = if is_local || split_c {
                wgpu::LoadOp::Load
            } else {
                wgpu::LoadOp::Clear(1.0)
            };
            // PERF-005: one region PER CASCADE. Shadows were the largest single unattributed
            // suspect and a single "shadows" number cannot tell you which cascade to shrink —
            // cascade 0 covers metres and cascade 3 covers hundreds of them, so their costs and
            // their fixes are unrelated. Bracketed on the ENCODER around the whole cascade pass,
            // which needs no TIMESTAMP_QUERY_INSIDE_PASSES and captures the depth clear too.
            // LGT-026: SHADOW_CASCADE_REGIONS has exactly MAX_CASCADES entries and is indexed by
            // cascade number, so every local view used to fall off the end of it and was timed by
            // nothing at all -- up to 24 depth passes a frame that no region named. They get ONE
            // region between them, bracketed ONCE around the whole local block rather than per
            // view: a region is one begin/end pair per frame, so re-bracketing it per view would
            // report the LAST view's cost under a name that reads as all of them.
            let region = if is_local {
                None
            } else {
                crate::gpu_timers::SHADOW_CASCADE_REGIONS.get(c).copied()
            };
            if is_local && !local_timer_open {
                local_timer_open = true;
                timers.cpu_begin(crate::gpu_timers::Region::LocalShadow);
                timers.begin(encoder, crate::gpu_timers::Region::LocalShadow);
            }
            if let Some(r) = region {
                timers.cpu_begin(r);
                timers.begin(encoder, r);
            }
            // SHADOW-CACHE, inside the cascade's timer region so its cost is this cascade's:
            // (1) re-draw the static layer when asked -- the retained set under the STATIC
            // partition (no canopies, or everything when the canopies count as static here),
            // nothing else; (2) copy it into the cascade; (3) cull the canopies for the dynamic
            // draw below. The CPU casters and grass then draw over it exactly as into a cleared
            // layer, with the same matrix the static layer was drawn with.
            if split_c {
                let st = self.shadow_static.as_ref().unwrap();
                let off = (ubo_slot as u64 * self.shadow_pass_ubo.stride) as u32;
                if (self.shadow_static_refresh.get() >> c) & 1 != 0 {
                    self.cull.dispatch_shadow_alt(encoder, c);
                    {
                        let mut sp = encoder.begin_render_pass(&wgpu::RenderPassDescriptor {
                            label: Some("wgr_shadow_static"),
                            color_attachments: &[],
                            depth_stencil_attachment: Some(wgpu::RenderPassDepthStencilAttachment {
                                view: &st.layer_views[c],
                                depth_ops: Some(wgpu::Operations {
                                    load: wgpu::LoadOp::Clear(1.0),
                                    store: wgpu::StoreOp::Store,
                                }),
                                stencil_ops: None,
                            }),
                            timestamp_writes: None,
                            occlusion_query_set: None,
                            multiview_mask: None,
                        });
                        self.draw_gpu_driven_shadow(&mut sp, textures, off, c);
                    }
                    let canopy_static = !dynamic_c;
                    self.shadow_static_key[c].set(Some(ShadowStaticKey {
                        layer_gen: self.shadow_static_gen,
                        epoch: self.cull.instance_epoch(),
                        canopy_static,
                        leaf: if canopy_static { self.leaf_loss.to_bits() } else { 0 },
                        vp: pass.light_vp[c],
                        cam: [pass.cam_pos[0], pass.cam_pos[1], pass.cam_pos[2]],
                    }));
                }
                encoder.copy_texture_to_texture(
                    wgpu::TexelCopyTextureInfo {
                        texture: &st.tex,
                        mip_level: 0,
                        origin: wgpu::Origin3d { x: 0, y: 0, z: c as u32 },
                        aspect: wgpu::TextureAspect::All,
                    },
                    wgpu::TexelCopyTextureInfo {
                        texture: &target.tex,
                        mip_level: 0,
                        origin: wgpu::Origin3d { x: 0, y: 0, z: c as u32 },
                        aspect: wgpu::TextureAspect::All,
                    },
                    wgpu::Extent3d { width: target.res, height: target.res, depth_or_array_layers: 1 },
                );
                if dynamic_c {
                    self.cull.dispatch_shadow(encoder, c);
                }
            }
            let mut rp = encoder.begin_render_pass(&wgpu::RenderPassDescriptor {
                label: Some("wgr_shadow_cascade"),
                color_attachments: &[],
                depth_stencil_attachment: Some(wgpu::RenderPassDepthStencilAttachment {
                    view: &target.layer_views[attach_layer],
                    depth_ops: Some(wgpu::Operations {
                        load: depth_load,
                        store: wgpu::StoreOp::Store,
                    }),
                    stencil_ops: None,
                }),
                timestamp_writes: None,
                occlusion_query_set: None,
                multiview_mask: None,
            });

            // Group 0 (pass UBO, this cascade's light-VP) shares one layout across every
            // shadow pipeline and is bound first, so a later pipeline switch never
            // invalidates it — set it once per cascade instead of per draw.
            let pass_ubo_off = (ubo_slot as u64 * self.shadow_pass_ubo.stride) as u32;
            if is_local {
                // This view's tile. The scissor matters as much as the viewport: a viewport
                // only maps NDC, it does not stop a triangle that lands outside the tile from
                // writing into a neighbour's depth.
                let (tx, ty, local_tile) = local_tile_rect(local_index as u32, target.res, local_hero);
                rp.set_viewport(tx as f32, ty as f32, local_tile as f32, local_tile as f32, 0.0, 1.0);
                rp.set_scissor_rect(tx, ty, local_tile, local_tile);
                // LGT-026: reset THIS tile and nothing else. The attachment loaded, because the
                // other tiles in this layer are cached and a LoadOp::Clear would take them with
                // it; the scissor above confines these three vertices to the tile.
                if let Some(clear) = self.local_tile_clear.as_ref() {
                    rp.set_pipeline(clear);
                    rp.draw(0..3, 0..1);
                }
            }
            // AFTER the tile clear, not before: that pipeline's layout has no bind groups at
            // all, and a pipeline whose layout is incompatible invalidates what is bound.
            rp.set_bind_group(0, pass_bind, &[pass_ubo_off]);

            // CPU casters for this cascade (the retained GPU set is drawn below; a section
            // owned by the GPU is suppressed CPU-side in AddShadowCaster, so no double-draw).
            if let (Some((pipes, caster_bind)), Some(conform_bind), Some(plan)) =
                (cpu, self.conform.bind.as_ref(), self.shadow_plan.get(c))
            {
                // PERF-R3/R4 (docs/perf/AUDIT-20261017.md): the loop set the pipeline, four bind
                // groups and both buffers for EVERY bucket. With state tracking a call is skipped
                // when it would re-set what is already bound (wgpu state persists within the
                // pass), and a rigid/baked caster binds its WHOLE vertex buffer and offsets by
                // base_vertex instead of slicing per mesh (shadow_depth.wgsl reads no
                // vertex_index), so consecutive casters share one binding. The VS-skinned fallback
                // keeps its per-mesh slice (its slot-1 skin buffer is indexed from the mesh's own
                // first vertex). Exact by construction; WGR_SHADOW_STATE_TRACK=0 = the old loop.
                let track = shadow_state_track();
                let mut last_pipe: *const wgpu::RenderPipeline = std::ptr::null();
                let mut last_b1: (*const wgpu::BindGroup, u64) = (std::ptr::null(), u64::MAX);
                let mut last_b2 = None;
                let mut last_b3 = None;
                let mut b4_set = false;
                let mut ibuf_set = false;
                let mut last_v0: (*const wgpu::Buffer, u64) = (std::ptr::null(), u64::MAX);
                let mut last_v1: usize = 0; // SKIN-VB-TRACK
                for bucket in plan {
                    // UMBAU-U1d: drawn by its run's first bucket.
                    if bucket.multi == SHADOW_RUN_MEMBER {
                        continue;
                    }
                    let caster = &casters[bucket.repr as usize];
                    let Some(mesh) = self.meshes.get(KeyData::from_ffi(caster.mesh).into()) else {
                        continue;
                    };
                    let alpha = caster.alpha_ref > 0.0;
                    // Baked casters route through the rigid pipeline reading skinned_vbuf at
                    // base_vertex (identity world in the SSBO); `skin` = the VS-skinning fallback.
                    let baked = if caster.palette_slot != NO_PALETTE {
                        self.baked_draw_base(caster.palette_slot, caster.mesh)
                    } else {
                        None
                    };
                    let skin = if caster.palette_slot != NO_PALETTE && baked.is_none() {
                        mesh.skin.as_ref()
                    } else {
                        None
                    };
                    let pipe = pipes.get(skin.is_some(), alpha);
                    if !track || !std::ptr::eq(pipe, last_pipe) {
                        rp.set_pipeline(pipe);
                        last_pipe = pipe;
                    }
                    if let Some(skin) = skin {
                        // SKIN-PALETTE-ARRAY: the array bind, no offset (the block rides skin_blocks[instance])
                        let array = skin_palette_array();
                        let Some(palette_bind) = (if array { self.shadow_skin_bind.as_ref() } else { self.palette.bind.as_ref() }) else {
                            continue;
                        };
                        let off = if array { u64::MAX - 2 } else { caster.palette_slot as u64 * self.palette.stride };
                        if !track || !std::ptr::eq(palette_bind, last_b1.0) || off != last_b1.1 {
                            let o = off as u32;
                            let offsets: &[u32] = if array { &[] } else { std::slice::from_ref(&o) };
                            rp.set_bind_group(1, palette_bind, offsets);
                            last_b1 = (palette_bind, off);
                        }
                        let skin_id = skin as *const wgpu::Buffer as usize;
                        if !track || !skin_vb_track() || last_v1 != skin_id {
                            rp.set_vertex_buffer(1, skin.slice(..));
                            last_v1 = skin_id;
                        }
                    } else {
                        // Whole-buffer storage bound once; each instance's slot travels as
                        // base_instance (read via @builtin(instance_index)) — no dynamic offset.
                        let cb: &wgpu::BindGroup = caster_bind;
                        if !track || !std::ptr::eq(cb, last_b1.0) || last_b1.1 != u64::MAX - 1 {
                            rp.set_bind_group(1, cb, &[]);
                            last_b1 = (cb, u64::MAX - 1);
                        }
                    }
                    // Keyed by texture id / sampler index, not by bind-group address (WGPU-032 review):
                    // texture_bind may create and cache groups as it goes, and a cache that grows can
                    // move its entries, so a new group could sit where the last one was and be skipped.
                    let tex_id = if alpha { caster.texture_id } else { 0 };
                    if !track || last_b2 != Some(tex_id) {
                        rp.set_bind_group(2, textures.texture_bind(device, tex_id), &[]);
                        last_b2 = Some(tex_id);
                    }
                    let sampler_index = caster.sampler.index();
                    if !track || last_b3 != Some(sampler_index) {
                        rp.set_bind_group(3, textures.sampler_bind(sampler_index), &[]);
                        last_b3 = Some(sampler_index);
                    }
                    if !track || !b4_set {
                        rp.set_bind_group(4, conform_bind, &[]);
                        b4_set = true;
                    }
                    // Baked casters pull baked verts from the shared skinned buffer at the
                    // baked slice offset; rigid/VS-skinned pull from the geometry pool at the
                    // mesh's vbase. Sliced to that byte offset with base_vertex 0 (as in
                    // draw_one); the index buffer is always the pool's Uint32 ibuf, its range
                    // offset by the mesh's ibase.
                    let (vbuf, vert_off) = match baked {
                        Some(bv) if self.skinned_vbuf.is_some() => (
                            self.skinned_vbuf.as_ref().unwrap(),
                            bv as u64 * BAKED_VERT_SIZE,
                        ),
                        _ => (self.pool.vbuf(), mesh.alloc.vbase as u64 * BAKED_VERT_SIZE),
                    };
                    // Whole buffer + base_vertex when tracking (and not the VS-skin fallback);
                    // the old per-mesh slice otherwise.
                    let whole = track && skin.is_none();
                    let (bind_off, base_vertex) =
                        if whole { (0u64, (vert_off / BAKED_VERT_SIZE) as i32) } else { (vert_off, 0i32) };
                    let vb: &wgpu::Buffer = vbuf;
                    if !track || !std::ptr::eq(vb, last_v0.0) || bind_off != last_v0.1 {
                        rp.set_vertex_buffer(0, vb.slice(bind_off..));
                        last_v0 = (vb, bind_off);
                    }
                    if !track || !ibuf_set {
                        rp.set_index_buffer(self.pool.ibuf().slice(..), wgpu::IndexFormat::Uint32);
                        ibuf_set = true;
                    }
                    // UMBAU-U1d: a baked run -- bound exactly as its first caster (whole baked
                    // buffer, rigid pipeline, its texture/sampler, which every member shares).
                    if bucket.multi >= 2 {
                        if let Some(args) = self.shadow_batch_args.as_ref() {
                            rp.multi_draw_indexed_indirect(args, bucket.arg_offset as u64, bucket.multi);
                        }
                        continue;
                    }
                    let first = mesh.alloc.ibase + caster.index_begin;
                    rp.draw_indexed(
                        first..(first + caster.index_count),
                        base_vertex,
                        bucket.base..(bucket.base + bucket.count),
                    );
                }
            }

            // GPU-driven retained set casts into this cascade (no-op when GPU-driven is off,
            // or when the cascade has no survivors). Drawn last into the same depth attachment.
            // SHADOW-CACHE: a split cascade's retained casters are in its static layer, except the
            // canopies it draws per frame (culled above under the DYNAMIC partition).
            let gpu_depth_draw_recorded = if split_c && !dynamic_c {
                false
            } else {
                self.draw_gpu_driven_shadow(&mut rp, textures, pass_ubo_off, c)
            };
            // GRASS SHADOWS ARE THE ENTIRE SHADOW COST, AND MOST OF IT IS SPENT OFF-SCREEN.
            //
            // draw_shadow has no cascade awareness: it submits the near-ring blade instances
            // into whichever pass it is handed, so with 4 cascades it runs 4 times. Measured on
            // perf_abel @1920x1080, grass Ultra vs Off, the four cascades cost 4.443 ms vs
            // 0.121 -- objects are 0.12 ms of it and grass is the rest. The cost is flat in
            // shadow-map resolution (2048 vs 512: no change) and flat in caster triangle count
            // (1.4k vs 89k: no change) but linear in cascade COUNT, which is what vertex-bound
            // instancing looks like: the blades are transformed for every cascade and then
            // clipped away by the ones whose depth range the near ring never reaches.
            //
            // WGR_GRASS_SHADOW_CASCADES caps how many cascades receive them. Default 4 keeps
            // today's behaviour exactly; the point of the knob is to measure what the far
            // cascades actually contribute before changing what anyone sees.
            // Grass casts into the SUN's cascades only. A headlight transforming the whole
            // near ring would be the single most expensive thing in this feature, and the
            // shadow of a blade under a car is not what anyone opened it for.
            if !is_local && (grass_mask & (1u32 << c)) != 0 {
                grass.draw_shadow(&mut rp, pass_bind, pass_ubo_off, timers);
            }
            // The pass must CLOSE before the encoder-level end timestamp — writing it while `rp`
            // is alive is a validation error, not a slightly wrong number.
            drop(rp);
            // Only the sun's 0..count views may publish solar COUNT evidence;
            // local atlas tiles follow them and must never masquerade as cascades.
            if !is_local && c < 4 && self.cull.shadow_count_armed(c) && gpu_depth_draw_recorded &&
                self.geometry_shadow_cull_mask.get() & (1 << c) != 0 {
                debug_assert!(count > c as u32);
                self.shadow_target_draw_closed_mask.set(
                    self.shadow_target_draw_closed_mask.get() | (1 << c));
            }
            if is_local && local_index == 0 && self.cull.local0_count_armed() &&
                gpu_depth_draw_recorded &&
                self.geometry_shadow_cull_mask.get() & (1 << c) != 0 {
                self.local0_target_draw_closed.set(true);
            }
            if is_local && (1..MAX_LOCAL_SHADOWS).contains(&local_index) &&
                self.cull.batch_target_count_armed() && gpu_depth_draw_recorded &&
                c < u32::BITS as usize && self.geometry_shadow_cull_mask.get() & (1 << c) != 0 {
                self.batch_local_draw_closed_mask.set(self.batch_local_draw_closed_mask.get() | (1 << local_index));
            }
            if is_local && local_index < self.local_publication_scope && gpu_depth_draw_recorded {
                if let Some(cells) = &self.local_publications {
                    let cell = &cells[local_index];
                    let mut state = cell.get(); state.draw_closed(c); cell.set(state);
                }
            }
            if let Some(cell)=&self.geometry_pass_facts {
                if gpu_depth_draw_recorded && c < u32::BITS as usize &&
                    self.geometry_shadow_cull_mask.get() & (1 << c) != 0 {
                    let mut f=cell.get();f.record_shadow(c,count as usize);cell.set(f);
                }
            }
            if let Some(r) = region {
                timers.end(encoder, r);
                timers.cpu_end(r);
            }
        }
        if local_timer_open {
            timers.end(encoder, crate::gpu_timers::Region::LocalShadow);
            timers.cpu_end(crate::gpu_timers::Region::LocalShadow);
        }
        if count > 0 {
            self.shadow_gen_rendered.set(self.shadow_gen);
        }
    }

    // Synchronous readback of one cascade layer, row 0 = top; returns the
    // resolution, or 0 when unavailable.
    pub fn shadow_map_read(
        &self,
        device: &wgpu::Device,
        queue: &wgpu::Queue,
        layer: u32,
        out: &mut [f32],
    ) -> u32 {
        let Some(target) = self.shadow_target.as_ref() else {
            return 0;
        };
        if layer >= target.layers || out.len() < (target.res * target.res) as usize {
            return 0;
        }
        if read_depth_layer(device, queue, &target.tex, target.res, layer, out) {
            target.res
        } else {
            0
        }
    }

    // Render a caller-supplied triangle soup with the solid shadow depth
    // pipeline into a scratch map and read it back (row 0 = top). Validates the
    // GPU depth path against the ShadowMath::CpuRasterDepth CPU reference.
    #[allow(clippy::too_many_arguments)]
    pub fn shadow_depth_probe(
        &mut self,
        device: &wgpu::Device,
        queue: &wgpu::Queue,
        textures: &SharedTextures,
        light_vp: &[f32; 16],
        verts_xyz: &[f32],
        res: u32,
        out: &mut [f32],
    ) -> bool {
        let vert_count = verts_xyz.len() / 3;
        if vert_count == 0 || !vert_count.is_multiple_of(3) || vert_count > u16::MAX as usize {
            return false;
        }
        if out.len() < (res * res) as usize {
            return false;
        }
        self.ensure_shadow_pipelines(device);
        let pipes = self.shadow_pipelines.as_ref().unwrap();

        let verts: Vec<WgrMeshVertex> = verts_xyz
            .chunks_exact(3)
            .map(|p| WgrMeshVertex {
                pos: glam::Vec3::new(p[0], p[1], p[2]),
                norm: glam::Vec3::ZERO,
                uv: glam::Vec2::ZERO,
                conform: 0,
                tangent: glam::Vec3::ZERO,
                binormal: glam::Vec3::ZERO,
                uv1: glam::Vec2::ZERO,
            })
            .collect();
        let indices: Vec<u16> = (0..vert_count as u16).collect();
        let vbuf = device.create_buffer_init(&wgpu::util::BufferInitDescriptor {
            label: Some("wgr_probe_vbuf"),
            contents: bytemuck::cast_slice(&verts),
            usage: wgpu::BufferUsages::VERTEX,
        });
        let ibuf = device.create_buffer_init(&wgpu::util::BufferInitDescriptor {
            label: Some("wgr_probe_ibuf"),
            contents: bytemuck::cast_slice(&indices),
            usage: wgpu::BufferUsages::INDEX,
        });

        self.shadow_pass_ubo.ensure(device, 1);
        let pass_entry = ShadowPassUbo {
            light_vp: *light_vp,
            cam_pos: [0.0; 4],
            sway_d: self.shadow_sway[0],
            sway_e: self.shadow_sway[1],
        };
        queue.write_buffer(
            self.shadow_pass_ubo.buf.as_ref().unwrap(),
            0,
            bytemuck::bytes_of(&pass_entry),
        );
        let identity = ShadowCasterGpu {
            world: {
                let mut m = [0.0f32; 16];
                m[0] = 1.0;
                m[5] = 1.0;
                m[10] = 1.0;
                m[15] = 1.0;
                m
            },
            conform0: [0.0; 4],
            conform2: [0.0; 4], // mode 0: probe triangle is rigid, no conform
        };
        self.shadow_caster_ssbo
            .ensure(device, std::mem::size_of::<ShadowCasterGpu>() as u64);
        let caster_buf = self.shadow_caster_ssbo.buf.as_ref().unwrap();
        queue.write_buffer(caster_buf, 0, bytemuck::bytes_of(&identity));
        let caster_bind = device.create_bind_group(&wgpu::BindGroupDescriptor {
            label: Some("wgr_probe_caster_bind"),
            layout: &self.shadow_caster_layout,
            entries: &[wgpu::BindGroupEntry {
                binding: 0,
                resource: caster_buf.as_entire_binding(),
            }],
        });

        let tex = device.create_texture(&wgpu::TextureDescriptor {
            label: Some("wgr_probe_depth"),
            size: wgpu::Extent3d {
                width: res,
                height: res,
                depth_or_array_layers: 1,
            },
            mip_level_count: 1,
            sample_count: 1,
            dimension: wgpu::TextureDimension::D2,
            format: SHADOW_FORMAT,
            usage: wgpu::TextureUsages::RENDER_ATTACHMENT | wgpu::TextureUsages::COPY_SRC,
            view_formats: &[],
        });
        let view = tex.create_view(&wgpu::TextureViewDescriptor::default());

        let mut encoder = device.create_command_encoder(&wgpu::CommandEncoderDescriptor {
            label: Some("wgr_probe"),
        });
        {
            let mut rp = encoder.begin_render_pass(&wgpu::RenderPassDescriptor {
                label: Some("wgr_probe_pass"),
                color_attachments: &[],
                depth_stencil_attachment: Some(wgpu::RenderPassDepthStencilAttachment {
                    view: &view,
                    depth_ops: Some(wgpu::Operations {
                        load: wgpu::LoadOp::Clear(1.0),
                        store: wgpu::StoreOp::Store,
                    }),
                    stencil_ops: None,
                }),
                timestamp_writes: None,
                occlusion_query_set: None,
                multiview_mask: None,
            });
            rp.set_pipeline(&pipes.solid);
            rp.set_bind_group(0, self.shadow_pass_ubo.bind.as_ref().unwrap(), &[0]);
            rp.set_bind_group(1, &caster_bind, &[]);
            rp.set_bind_group(2, textures.texture_bind(device, 0), &[]);
            rp.set_bind_group(3, textures.sampler_bind(0), &[]);
            rp.set_bind_group(4, self.conform.bind.as_ref().unwrap(), &[]);
            rp.set_vertex_buffer(0, vbuf.slice(..));
            rp.set_index_buffer(ibuf.slice(..), wgpu::IndexFormat::Uint16);
            rp.draw_indexed(0..vert_count as u32, 0, 0..1);
        }
        queue.submit(std::iter::once(encoder.finish()));

        read_depth_layer(device, queue, &tex, res, 0, out)
    }

    // Upload cameras, per-draw world matrices, and the skinned-draw bone palette;
    // regrow the dynamic UBOs. `palette` is a flat pool of PALETTE_SIZE-matrix
    // blocks, one per palette slot (world already pre-multiplied in on the C++ side).
    #[allow(clippy::too_many_arguments)]
    // DZ-003 -- adopt Sky's equirect reflection env map for the object paths' group(1),
    // mirroring Water::set_env_view. Returns whether the view actually changed, so the
    // caller rebuilds the bind groups that borrow it. The env texture is created once and
    // never resized, so `view_gen` is effectively constant and this flips exactly once.
    fn set_env_view(&mut self, env: &wgpu::TextureView, view_gen: u64) -> bool {
        if self.env_gen == view_gen {
            return false;
        }
        self.env_view = env.clone();
        self.env_gen = view_gen;
        true
    }

    /// LAWN: the parallax grass layer's atlas and numbers for the Whole World ground (lawn::earth_compiled).
    pub fn set_lawn_earth(&mut self, lawn: Option<crate::lawn::LawnEarthBind>) {
        self.lawn_earth = lawn;
    }

    /// The whole world's elevation pyramid: its atlas and lookup textures (ids from the texture registry; 0 = none).
    pub fn set_earth_heights(&mut self, atlas: u64, lookup: u64) {
        self.earth_heights = [atlas, lookup];
    }

    /// EARTH-COVER: the elevation pyramid's WorldCover atlas (a texture id; 0 = none).
    pub fn set_earth_cover(&mut self, atlas: u64) {
        self.earth_cover = atlas;
    }

    /// EARTH-CITIES: a new WorldCover mask round the camera (earth_city/mod.rs); false when the towns are not
    /// compiled in (WGR_EARTH_CITIES unset).
    pub fn set_earth_city_mask(&mut self, device: &wgpu::Device, queue: &wgpu::Queue, mask: crate::earth_city::CityMask) -> bool {
        match self.conform.city.as_mut() {
            Some(c) => {
                c.set_mask(device, queue, mask);
                true
            }
            None => false,
        }
    }

    /// EARTH-COAST: the ocean grid's texture id (EarthOcean.hpp), 0 = none (the coast is off).
    pub fn set_earth_ocean(&mut self, texture: u64) {
        self.earth_ocean = texture;
    }

    /// The whole world's terrain sun shadow: the next rows of a map under way (before the scene's passes).
    pub fn earth_shadow_update(&mut self, device: &wgpu::Device, queue: &wgpu::Queue, encoder: &mut wgpu::CommandEncoder,
                               textures: &SharedTextures) {
        if self.earth_heights[0] == 0 || self.earth_heights[1] == 0 {
            return;
        }
        let atlas = textures.texture_view(self.earth_heights[0]);
        let lookup = textures.texture_view(self.earth_heights[1]);
        let to_sun = self.sun_dir;
        // EARTH-CANOPY-SHADOW: the WorldCover atlas beside the heights (same slots); only a live one
        let cover = (self.earth_cover != 0 && textures.is_live(self.earth_cover))
            .then(|| (self.earth_cover, textures.texture_view(self.earth_cover)));
        self.earth_shadow.update(device, queue, encoder, Some((self.earth_heights, &atlas, &lookup)), cover, to_sun);
    }

    pub fn set_surface_rays(&self, queue: &wgpu::Queue, params: &[[f32; 4]; 4]) {
        queue.write_buffer(&self.cameras.surface_rays_buf, 0, bytemuck::cast_slice(params));
    }

    pub fn set_monitor_view(&mut self, view: &wgpu::TextureView, generation: u64) {
        if self.cameras.monitor_gen != generation {
            self.cameras.monitor_view = view.clone();
            self.cameras.monitor_gen = generation;
            self.cameras.bind = None;
        }
    }

    pub fn prepare(
        &mut self,
        device: &wgpu::Device,
        queue: &wgpu::Queue,
        // Resolves each draw's texture handle to its bindless slot for packing into the
        // per-instance material (the fragment shader indexes the bindless arrays with it).
        textures: &SharedTextures,
        cameras: &[WgrCamera],
        draws: &[WgrDraw3D],
        // Slot -> draws index, the instancing plan's upload order (see plan_3d): a
        // bucket's instances occupy contiguous slots so one instanced draw covers them.
        // The per-draw storage arrays (world, material) are packed in this order and
        // read in-shader by @builtin(instance_index) == base_instance == slot.
        order: &[u32],
        late_surface_slots: &[bool],
        palette: &[WgrMat4],
        lights: &[WgrLight],
        shadow_mask_view: &wgpu::TextureView,
        shadow_mask_gen: u64,
        shadow_mapping: &crate::terrain::TerrainShadowMap,
        heightmap_view: &wgpu::TextureView,
        heightmap_gen: u64,
        conform_params: &crate::terrain::TerrainConformParams,
        snow: &wgpu::Buffer,
        holes: &wgpu::Buffer,
        froxel_view: &wgpu::TextureView,
        fog_view: &wgpu::TextureView, fog_consumer: &wgpu::Buffer, fog_solar: &wgpu::TextureView, fog_native: &wgpu::TextureView,
        sky_sh_buf: &wgpu::Buffer,
        skyvis_view: &wgpu::TextureView,
        // CLD-020 cloud sun-transmittance map, owned by the Sky pass.
        cloud_shadow_view: &wgpu::TextureView,
        // DZ-003 -- Sky's equirect reflection env map (linear radiance), the same view
        // water already reflects. Lent, not owned; bound into both object paths' group(1).
        env_view: &wgpu::TextureView,
        foliage: &crate::ffi::WgrFoliage,
        // (camera index, sea level). Only the reflected camera uses this conservative
        // above-water clip; main cameras retain their existing behaviour.
        reflection_clip: Option<(usize, f32)>,
        // The camera GTAO is computed for. Only this camera may READ the AO buffer — see the
        // per-camera gate in the upload loop below.
        gtao_camera: usize,
    ) {
        self.shadow_sway = [
            [foliage.sway_strength, foliage.sway_speed, foliage.wind_dir_x, foliage.wind_dir_z],
            [foliage.sway_time, foliage.wind_gust, foliage.sway_leaf, foliage.sway_stiffness],
        ];
        // Lend the terrain heightmap + its sampling params to the mesh conform group
        // (group 4) so vs_main can conform ClipLand vegetation to SurfaceY per vertex.
        let earth_views = (self.earth_heights[0] != 0 && self.earth_heights[1] != 0)
            .then(|| (textures.texture_view(self.earth_heights[0]), textures.texture_view(self.earth_heights[1])));
        let (shadow_view, shadow_params) = self.earth_shadow.front();
        let ocean_view = (self.earth_ocean != 0).then(|| textures.texture_view(self.earth_ocean));
        let shadow_live = earth_views.is_some() && shadow_params[2][1] > 0.5;
        self.conform.ensure(device, queue, heightmap_view, heightmap_gen, conform_params, snow, holes,
                            (if earth_views.is_some() { self.earth_heights } else { [0, 0] }, earth_views),
                            (self.earth_shadow.generation, shadow_live.then_some(shadow_view), shadow_params),
                            (self.earth_ocean, ocean_view),
                            self.lawn_earth.as_ref());
        // DZ-003: take Sky's reflection env map. The env texture is created once and never
        // resized, so gen 0 binds it exactly once and this is a no-op every frame after.
        // Both the per-draw group-1 binds (below) and the GPU-driven group-1 binds
        // (rebuild_gpu_group1) borrow it, so a change forces both to rebuild.
        // R.5: which env the objects read follows the runtime reflection level (Sky's own 256x128
        // map while off, the objects' 1024x512 bake while on), so its generation does too: the
        // group(1) binds are rebuilt when the level crosses Off.
        let env_changed = self.set_env_view(env_view, if crate::sky::env_prefilter::enabled() { 2 } else { 1 });
        if env_changed {
            self.gpu_group1_bind = None;
        }
        // Frame-global lights into the group-0 storage buffer (shared with
        // terrain via the camera bind group). The per-camera count is in cam_pos.w.
        self.cameras.upload_lights(queue, lights);
        // Terrain sun-shadow world->UV mapping for the lit-mesh sampler (group 0).
        self.cameras.upload_mapping(queue, shadow_mapping);
        if cameras.is_empty() {
            self.weather_cover.invalidate(self.cameras.buf.as_ref());
            self.weather_cover.view = None;
            self.weather_cover.direct.clear();
            self.weather_cover_far.invalidate(self.cameras.buf.as_ref());
            self.weather_cover_far.view = None;
            self.weather_cover_far.direct.clear();
        }
        if !cameras.is_empty() {
            // Interior sky-visibility map + this frame's snapped ortho view, BEFORE the camera
            // bind group is built (it binds the map) and before the per-camera upload (it writes
            // the view's matrix). Keyed on the main scene camera — the map is a world-space
            // structure, so every camera in the frame reads the same one correctly.
            let main = cameras.get(gtao_camera).unwrap_or(&cameras[0]);
            let sky_cam = glam::Vec3::new(main.cam_pos[0], main.cam_pos[1], main.cam_pos[2]);
            {
                let mut changes = std::mem::take(&mut self.retained_changes);
                changes.clear();
                self.cull.drain_sky_changes(|c| changes.push(c));
                self.weather_cover.mark_changes(&changes);
                self.weather_cover_far.mark_changes(&changes);
                self.retained_changes = changes;
            }
            self.prepare_interior_sky(device, sky_cam);
            // Snow that can reach a surface on this world, not every configured snowline -- and,
            // per map, a surface INSIDE that map (PERF-COVER-LOCAL-SNOW): nothing reads a cover map
            // outside its own square, so snow on a peak 5 km away needs neither. Chernarus' 645 m
            // snowline kept both maps drawing over the coast (1.7 ms of a 24 ms owner-settings
            // frame) because its highest summit reaches it.
            // WGR_WEATHER_COVER_LOCAL_SNOW=0: judge against the world's peak again.
            static LOCAL_SNOW: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
            let local_snow = *LOCAL_SNOW.get_or_init(|| {
                std::env::var("WGR_WEATHER_COVER_LOCAL_SNOW").map(|v| v.trim() != "0").unwrap_or(true)
            });
            let local_max = |extent: f32| -> f32 {
                let world = self.world_max_height;
                match &self.terrain_height_blocks {
                    Some(hb) if world.is_finite() && local_snow => {
                        // The map's view is snapped to its texel grid: one cover texel of slack is
                        // enough, 64 m is plenty.
                        let r = extent + 64.0;
                        hb.max_in_rect(sky_cam.x - r, sky_cam.z - r, sky_cam.x + r, sky_cam.z + r).min(world)
                    }
                    _ => world,
                }
            };
            let cover_snow = weather_cover::snow_for_cover(self.snow_surface, local_max(weather_cover::EXTENT));
            let cover_snow_far = weather_cover::snow_for_cover(self.snow_surface, local_max(weather_cover::FAR_EXTENT));
            self.weather_cover.prepare(device, queue, sky_cam, self.cull.instance_epoch(),
                cover_snow, self.ground_weather, self.gpu_driven_enabled && self.cull.instance_count() > 0, self.layer_fog_requested);
            self.weather_cover.camera_offset = (gtao_camera as u64 * self.cameras.stride) as u32;
            self.weather_cover_far.prepare(device, queue, sky_cam, self.cull.instance_epoch(),
                cover_snow_far, self.ground_weather, self.gpu_driven_enabled && self.cull.instance_count() > 0, self.layer_fog_requested);
            self.weather_cover_far.camera_offset = (gtao_camera as u64 * self.cameras.stride) as u32;
            let epoch = self.cull.instance_epoch();
            let gi_retry = self.gi_rsm_publication.as_ref()
                .is_some_and(|cell| cell.get().needs_retry());
            let (gi_origin, gi_spacing) = self.gi.prepare(queue, sky_cam, self.sun_dir, epoch,
                gi_retry);
            // REFLECT-VOL: the panes' march reads the grid where THIS frame's shaders find it.
            self.reflect_ssr.set_volume_lanes(queue, reflect_volume::shader_lanes(self.gi.voxel.lanes()));
            if let Some(cell) = &self.gi_rsm_publication {
                let mut state = cell.get();
                if !self.gi.rsm_eligible.get() {
                    state.abort();
                    self.gi_rsm_pending_view = None;
                    self.gi_rsm_published_view = None;
                    if let Some(cache) = &mut self.gi_rsm_cached_count { cache.invalidate(); }
                } else if self.gi.rsm_refresh.get() {
                    self.gi_rsm_published_view = None;
                    if let Some(cache) = &mut self.gi_rsm_cached_count { cache.invalidate(); }
                    self.gi_rsm_pending_view = state.plan(epoch).then_some((
                        self.gi.rsm_view, epoch, self.gi.rsm_image_generation));
                }
                cell.set(state);
            }
            if let Some(cell)=&self.geometry_pass_facts {if self.gi.rsm_refresh.get() {let mut f=cell.get();f.invalidate_gi();cell.set(f);}}
            // Bind the current shadow map (or the dummy while none exists); the
            // depth passes for this frame were prepared before this call, so the
            // target is final.
            let shadow_view = self
                .shadow_target
                .as_ref()
                .map(|t| &t.sample_view)
                .unwrap_or(&self.dummy_shadow_view);
            let interior_sky_view = self
                .interior_sky_target
                .as_ref()
                .map(|(_, _, v)| v)
                .unwrap_or(&self.dummy_interior_sky_view);
            // REN-GI-012: the screen-space GI target follows the scene depth's size.
            self.ssgi.ensure(device, self.depth_size);
            self.sss_bend.ensure(device, self.depth_size);
            self.ssr_all.ensure(device, self.depth_size);
            self.cameras.ensure(
                device,
                cameras.len(),
                shadow_view,
                self.shadow_gen,
                shadow_mask_view,
                shadow_mask_gen,
                froxel_view,
                sky_sh_buf,
                skyvis_view,
                self.gtao.ao_view().unwrap_or(&self.dummy_ao_view),
                self.depth_gen,
                interior_sky_view,
                self.interior_sky_gen,
                cloud_shadow_view,
                &self.gi.view,
                &self.gi.dist_view,
                self.ssgi.view(),
                self.sss_bend.view(),
                self.ssr_all.view(),
                self.gi.generation ^ (self.ssgi.generation << 32) ^ (self.sss_bend.generation << 48)
                    ^ (self.ssr_all.generation << 56),
                self.weather_cover.target.as_ref().map(|(_,v)|v).unwrap_or(&self.weather_cover.dummy),
                &self.weather_cover.dummy,
                self.weather_cover.generation,
                self.weather_cover_far.target.as_ref().map(|(_,v)|v).unwrap_or(&self.weather_cover.dummy),
                self.weather_cover_far.generation,
                env_view, fog_view, fog_consumer, fog_solar, fog_native, heightmap_gen,
            );
            let buf = self.cameras.buf.as_ref().unwrap();
            let mut camera_upload = camera_upload::CameraUpload::new(
                queue, buf, (cameras.len() as u64 - 1) * self.cameras.stride + self.cameras.bind_size,
            );
            for (i, c) in cameras.iter().enumerate() {
                let base = i as u64 * self.cameras.stride;
                camera_upload.write_buffer(buf, base, bytemuck::bytes_of(c));
                // Append inv(proj·view) for depth→world unprojection (Frame.inv_view_proj).
                // Invert view and proj SEPARATELY in f64: the reversed-Z/infinite-far proj has
                // an ill-conditioned z-row and inverting the combined f32 matrix smears that
                // into x/y (same fix the sky uses, lib.rs). The view already has its translation
                // zeroed (geometry is camera-relative), so this maps NDC → camera-relative world.
                let view = glam::DMat4::from_cols_array(&c.view.map(f64::from));
                let proj = glam::DMat4::from_cols_array(&c.proj.map(f64::from));
                let inv_vp = (view.inverse() * proj.inverse()).as_mat4().to_cols_array();
                camera_upload.write_buffer(
                    buf,
                    base + std::mem::size_of::<WgrCamera>() as u64,
                    bytemuck::cast_slice(&inv_vp),
                );
                // GTAO's projection terms. It reconstructs VIEW-space positions to match the
                // view-space normals the prepass wrote (mixing the two spaces turns whole faces
                // solid black — see gtao.wgsl), and does it from linear z, so it needs only the
                // two scale terms plus the near plane rather than an inverted matrix.
                //
                // near comes out of the projection's z column: this is a forward, infinite-far
                // projection, so proj[14] = -near.
                if self.cam_gtao_proj.len() <= i {
                    self.cam_gtao_proj.resize(i + 1, [1.0, 1.0, 0.1]);
                }
                self.cam_gtao_proj[i] = [c.proj[0], c.proj[5], -c.proj[14]];
                // REFLECT-001 R.6: the trace pass marches in this camera's view space.
                if self.cam_ssr_mats.len() <= i {
                    self.cam_ssr_mats.resize(i + 1, ([0.0; 16], [0.0; 16]));
                }
                self.cam_ssr_mats[i] = (c.proj, c.view);
                // HW-RT: the TLAS is built camera-relative, so it needs each camera's world position.
                self.rt.note_camera(i, c.cam_pos);
                // Foliage knobs (frame.foliage / frame.foliageb) after inv_view_proj — same
                // append pattern; 32 B, matching the +32 in CameraGroup::new's bind_size.
                camera_upload.write_buffer(
                    buf,
                    base + std::mem::size_of::<WgrCamera>() as u64 + 64,
                    bytemuck::bytes_of(foliage),
                );
                let clip = match reflection_clip {
                    Some((reflected_index, sea)) if i == reflected_index => [0.0, 1.0, 0.0, -sea],
                    _ => [0.0; 4],
                };
                camera_upload.write_buffer(
                    buf,
                    base + std::mem::size_of::<WgrCamera>() as u64
                        + 64
                        + std::mem::size_of::<crate::ffi::WgrFoliage>() as u64,
                    bytemuck::cast_slice(&clip),
                );
                // GTAO gate + debug (frame.gtao). The gate is here rather than left implicit in
                // the AO texture because that texture keeps its last contents when the pass is
                // skipped — an ungated consumer would shade with a frozen AO buffer, which is far
                // harder to recognise than no AO at all.
                //
                // Gated PER CAMERA, not just per frame. GTAO is computed once, from the main
                // scene camera's depth buffer. Any other camera in the frame — the first-person
                // weapon segment (its own near/far, drawn after a depth clear, with no prepass),
                // cockpit/optics views, the planar reflection — covers the same pixels with
                // DIFFERENT geometry, so sampling by screen position there reads the AO of
                // whatever the main camera had behind it. In the debug view that makes the
                // weapon vanish into the world behind it; in the lit path it is a quieter wrong
                // ambient. Neither has a valid AO value available, so they get 1.0.
                let g = &self.gtao_settings;
                // The frame-UBO gate must follow the same force-off as render_gtao, or the shader
                // would keep sampling the AO target the pass no longer refreshes.
                let on = g.enabled && !self.gtao_force_off && i == gtao_camera;
                let gtao = [
                    if on { 1.0f32 } else { 0.0 },
                    if on { g.debug_mode.min(2) as f32 } else { 0.0 },
                    if on && g.bent_normal { 1.0 } else { 0.0 },
                    // NOT gated on `on`. The other three lanes describe a screen-space buffer
                    // that only the GTAO camera may read; this one is how much of the normal
                    // map's own deviation the ambient direction keeps, and that is true of
                    // every camera in the frame whether GTAO ran for it or not. Gating it here
                    // would leave the weapon segment and the planar reflection shading their
                    // normal-mapped surfaces flat while the main view did not.
                    ambient_normal_mapped(),
                ];
                camera_upload.write_buffer(
                    buf,
                    base + std::mem::size_of::<WgrCamera>() as u64
                        + 64
                        + std::mem::size_of::<crate::ffi::WgrFoliage>() as u64
                        + 16,
                    bytemuck::cast_slice(&gtao),
                );
                // Interior sky visibility: every layer's ABSOLUTE-space ortho VP, the matching
                // sky directions, and the knobs.
                //
                // Not gated per camera, unlike GTAO immediately above, and the difference is
                // worth stating: GTAO is a SCREEN-space buffer, so it is only valid for the
                // camera that produced it. This map is a WORLD-space structure — the weapon
                // segment, a cockpit view and the planar reflection all sample it at their own
                // world positions and all get the right answer.
                let sv = &self.interior_sky;
                let on = self.interior_sky_active();
                let dirs = sky_vis::directions();
                let mut vp = [0.0f32; 16 * sky_vis::DIRECTION_COUNT];
                let mut dir = [0.0f32; 4 * sky_vis::DIRECTION_COUNT];
                for i in 0..sky_vis::DIRECTION_COUNT {
                    if on {
                        vp[i * 16..(i + 1) * 16]
                            .copy_from_slice(&self.interior_sky_views[i].view_proj.to_cols_array());
                    }
                    dir[i * 4..(i + 1) * 4].copy_from_slice(&dirs[i].to_array());
                }
                let (kernel_uv, bias_ndc) = if on {
                    (
                        self.interior_sky_views[0].kernel_uv,
                        self.interior_sky_views[0].bias_ndc,
                    )
                } else {
                    (0.0, 0.0)
                };
                let knobs = [
                    if on { 1.0f32 } else { 0.0 },
                    if on && sv.debug { 1.0 } else { 0.0 },
                    sv.strength,
                    sv.floor,
                ];
                // .w (spare until FOREST-VOX-DEFAULT): the LOD metric per metre the object cull uses
                // this frame, k = lod_inv_width * lod_scale -- level L is drawn from r_L / k metres on.
                // The forest-vox hand-over band (gpu_driven.wgsl vox_fade_rejected, vox.wgsl) starts
                // where the voxel-replaced level does, which this is the only way for a shader to know.
                let vox_k = self.cull_inputs.lod_inv_width * self.cull_inputs.lod_scale;
                let knobs_b = [kernel_uv, bias_ndc, sv.directional, if vox_k.is_finite() { vox_k } else { 0.0 }];
                let sky_base = base
                    + std::mem::size_of::<WgrCamera>() as u64
                    + 64
                    + std::mem::size_of::<crate::ffi::WgrFoliage>() as u64
                    + 16
                    + 16;
                let dir_off = sky_base + 64 * sky_vis::DIRECTION_COUNT as u64;
                let knob_off = dir_off + 16 * sky_vis::DIRECTION_COUNT as u64;
                camera_upload.write_buffer(buf, sky_base, bytemuck::cast_slice(&vp));
                camera_upload.write_buffer(buf, dir_off, bytemuck::cast_slice(&dir));
                camera_upload.write_buffer(buf, knob_off, bytemuck::cast_slice(&knobs));
                camera_upload.write_buffer(buf, knob_off + 16, bytemuck::cast_slice(&knobs_b));
                // Baked volumes (Stage 2): gated on the runtime switch AND on a volume actually
                // existing, so the knob cannot darken anything before a bake has run.
                let baked_on = sv.baked && !self.sky_volumes.is_empty();
                let knobs_c = [
                    if baked_on { 1.0f32 } else { 0.0 },
                    sv.strength,
                    sv.floor,
                    if baked_on && sv.debug { 1.0 } else { 0.0 },
                ];
                camera_upload.write_buffer(buf, knob_off + 32, bytemuck::cast_slice(&knobs_c));
                // REN-GI-001: the two lanes before matdbg (see frame.wgsl).
                let gs = &self.gi.settings;
                let gi_lane = [
                    if gs.enabled { 1.0f32 } else { 0.0 },
                    gs.weight,
                    gs.interior_mix,
                    // REN-GI-008: the basis the gather must reconstruct with. This lane used to
                    // carry `gs.debug`, which no shader ever read.
                    gs.basis as f32,
                ];
                let gi_origin_lane = [gi_origin.x, gi_origin.y, gi_origin.z, gi_spacing];
                // TUNNEL-OPTIK A3-A5 (frame.wgsl `cave`), unconditional: all zero above ground.
                camera_upload.write_buffer(buf, base + self.cameras.bind_size - 352, bytemuck::cast_slice(&self.cave_lane));
                camera_upload.write_buffer(buf, base + self.cameras.bind_size - 336, bytemuck::cast_slice(&gi_lane));
                camera_upload.write_buffer(buf, base + self.cameras.bind_size - 320, bytemuck::cast_slice(&gi_origin_lane));
                // Material Debug (frame.wgsl `matdbg`). Written unconditionally and derived
                // from bind_size rather than from the sky offsets above, which live inside a
                // conditional: the retained shader reads this every frame and a stale lane
                // would leave a debug view stuck on.
                let matdbg = [
                    self.material_debug_view as f32,
                    self.material_debug_flags as f32,
                    0.0f32,
                    0.0f32,
                ];
                camera_upload.write_buffer(
                    buf,
                    base + self.cameras.bind_size - 304,
                    bytemuck::cast_slice(&matdbg),
                );
                // DZ-005 water surface animation (frame.wgsl `wateranim`).
                // Same reasoning as matdbg: unconditional, so a world that stops publishing
                // water params cannot leave the ripple frozen at a stale time.
                camera_upload.write_buffer(
                    buf,
                    base + self.cameras.bind_size - 288,
                    bytemuck::cast_slice(&self.water_anim),
                );
                // Normal-map relief under ambient light (frame.wgsl `relief`), the LAST lane.
                //
                // Written for EVERY camera and never gated, exactly like the ambient normal-
                // mapping weight it works with: these describe how a SURFACE takes sky light,
                // not how a screen-space buffer may be read, so the weapon segment, a cockpit
                // view and the planar reflection must all shade their normal-mapped surfaces the
                // same way the main view does. Gating a surface property on the GTAO camera is
                // how you get a rifle whose receiver is flat while the wall behind it is not.
                // z, w: SEASON-LEAVES leaf loss and turn, the same for every view (frame.wgsl `relief`).
                let relief = [normal_cavity(), sky_specular(), self.leaf_loss, self.leaf_turn];
                camera_upload.write_buffer(
                    buf,
                    base + self.cameras.bind_size - 272,
                    bytemuck::cast_slice(&relief),
                );
                // Far-fog closure (frame.wgsl `fogfar`). Unconditional for the same reason as
                // the three above: a camera that skipped it would read whatever the previous
                // frame left there.
                camera_upload.write_buffer(
                    buf,
                    base + self.cameras.bind_size - 256,
                    bytemuck::cast_slice(&self.fog_far),
                );
                // REN-TEMP-001D render-scale texture LOD (frame.wgsl `renscale`), the LAST
                // lane. Unconditional like the four above, and for one more reason: the lane
                // must read 0/0 the moment the render scale returns to native, not whenever
                // the next camera happens to rewrite it.
                camera_upload.write_buffer(
                    buf,
                    base + self.cameras.bind_size - 240,
                    bytemuck::cast_slice(&self.render_scale_lane),
                );
                camera_upload.write_buffer(
                    buf,
                    base + self.cameras.bind_size - 224,
                    bytemuck::cast_slice(&self.snow_surface),
                );
                camera_upload.write_buffer(
                    buf,
                    base + self.cameras.bind_size - 208,
                    bytemuck::cast_slice(&self.ground_weather),
                );
                let weather_vp = self.weather_cover.view.map(|v|v.view_proj)
                    .unwrap_or(glam::Mat4::IDENTITY).to_cols_array();
                camera_upload.write_buffer(buf, base + self.cameras.bind_size - 192,
                    bytemuck::cast_slice(&weather_vp));
                let ready_offset = base + self.cameras.bind_size - 128;
                camera_upload.write_buffer(buf, ready_offset,
                    bytemuck::cast_slice(&self.weather_cover.params(false)));
                self.weather_cover.ready_offsets.push(ready_offset);
                camera_upload.write_buffer(buf, base + self.cameras.bind_size - 112,
                    bytemuck::cast_slice(&[0_u32;4]));
                let weather_far_vp = self.weather_cover_far.view.map(|v|v.view_proj)
                    .unwrap_or(glam::Mat4::IDENTITY).to_cols_array();
                camera_upload.write_buffer(buf, base + self.cameras.bind_size - 96,
                    bytemuck::cast_slice(&weather_far_vp));
                let far_ready_offset = base + self.cameras.bind_size - 32;
                camera_upload.write_buffer(buf, far_ready_offset,
                    bytemuck::cast_slice(&self.weather_cover_far.params(false)));
                self.weather_cover_far.ready_offsets.push(far_ready_offset);
                camera_upload.write_buffer(buf, base + self.cameras.bind_size - 16,
                    bytemuck::cast_slice(&[0_u32;4]));
            }
            camera_upload.finish();
        }
        // Track buffer regrowth so the combined group-1 bind groups (which borrow
        // these buffers) are rebuilt only when one actually moved.
        let mut world_grew = false;
        let mut skin_blocks_grew = false;
        let mut palette_grew = false;
        let mut material_grew = false;
        if !order.is_empty() {
            // Pack the whole frame's world matrices + materials contiguously, one upload each,
            // indexed in-shader by instance_index. The pack order is the instancing plan's slot
            // order (not raw draw order): a bucket's instances land in a contiguous slot range so
            // one draw covers them all.
            //
            // write_buffer_with hands us a WRITE-ONLY view of wgpu's staging memory (it may be
            // write-combined, so reads are disallowed). We build each struct straight into that view
            // via into_chunks + write_iter — no intermediate scratch Vec and no second memcpy, which
            // is what plain write_buffer would cost (build a Vec, then memcpy it into staging).
            // obj_bytes/mat_bytes are exact multiples of the element size, so the chunk remainder is
            // always empty.
            let n = order.len();
            // A baked skinned draw routes through the rigid pipeline: its world is folded
            // into the palette (baked position is camera-relative world space already), so
            // pack an identity world + no conform so vs_main leaves the baked verts alone.
            let bake_on = self.skin_bake_enabled;
            let base_map = &self.skin_base_vertex;
            const OBJ_SZ: usize = std::mem::size_of::<ObjectGpu>();
            let obj_bytes = (n * OBJ_SZ) as u64;
            world_grew = self.world.ensure(device, obj_bytes);
            if let Some(sz) = wgpu::BufferSize::new(obj_bytes) {
                // `wgpu::Buffer` is a refcounted handle; cloning it (once per frame) releases
                // the borrow of `self.world` so the failure arm can invalidate it in place.
                let dst = self.world.buf.clone();
                let staged = dst.as_ref().and_then(|b| queue.write_buffer_with(b, 0, sz));
                match staged {
                    Some(mut view) => {
                        let (chunks, _rem) = view.slice(..).into_chunks::<OBJ_SZ>();
                        chunks.write_iter(order.iter().map(|&i| {
                            let d = &draws[i as usize];
                            // REN-TEMP-002: identity world for bake-covered draws —
                            // the whole WHY lives on object_gpu_for_draw.
                            let obj = object_gpu_for_draw(d, bake_on, base_map);
                            bytemuck::cast::<ObjectGpu, [u8; OBJ_SZ]>(obj)
                        }));
                    }
                    // `write_buffer_with` returns None when wgpu refuses the write: either the
                    // destination came back invalid from an out-of-memory `create_buffer`, or the
                    // staging allocation itself was refused. Both are OOM, and neither is worth
                    // unwinding the render thread for. Degrade: drop the (possibly poisoned)
                    // buffer so the next frame builds a fresh one, and clear the group-1 binds so
                    // this frame's direct-path objects are SKIPPED rather than drawn against
                    // whatever transforms the buffer happens to hold (draw_one already returns
                    // early on an absent bind).
                    None => {
                        if staging_strict() {
                            panic!("world staging view");
                        }
                        self.world.invalidate();
                        self.group1_plain_bind = None;
                        self.note_staging_refusal("world", obj_bytes, n);
                    }
                }
            }

            // SKIN-PALETTE-ARRAY: each slot's palette block, read by vs_skinned (0 for every other slot).
            if skin_palette_array() {
                let blocks: Vec<u32> = order
                    .iter()
                    .map(|&i| {
                        let p = draws[i as usize].palette_slot;
                        if p == NO_PALETTE { 0 } else { p }
                    })
                    .collect();
                skin_blocks_grew = self.skin_blocks.ensure(device, (blocks.len() * 4) as u64);
                if let Some(b) = self.skin_blocks.buf.as_ref() {
                    queue.write_buffer(b, 0, bytemuck::cast_slice(&blocks));
                }
            }
            const MAT_SZ: usize = std::mem::size_of::<MaterialUbo>();
            let mat_bytes = (n * MAT_SZ) as u64;
            material_grew = self.material.ensure(device, mat_bytes);
            if let Some(sz) = wgpu::BufferSize::new(mat_bytes) {
                let dst = self.material.buf.clone();
                let staged = dst.as_ref().and_then(|b| queue.write_buffer_with(b, 0, sz));
                if staged.is_none() {
                    // Same OOM degrade as the world buffer above. The material array backs BOTH
                    // group-1 binds, so both go, and both come back on the next frame's `ensure`
                    // (the rebuild block below is itself guarded on the buffers being present, so
                    // it will not resurrect a bind over a dropped buffer).
                    if staging_strict() {
                        panic!("material staging view");
                    }
                    self.material.invalidate();
                    self.group1_plain_bind = None;
                    self.group1_skinned_bind = None;
                    self.note_staging_refusal("material", mat_bytes, n);
                }
                let earth_cover_slot = textures.texture_slot(self.earth_cover);
                if let Some(mut view) = staged {
                    let (chunks, _rem) = view.slice(..).into_chunks::<MAT_SZ>();
                    chunks.write_iter(order.iter().enumerate().map(|(material_slot, &i)| {
                        let d = &draws[i as usize];
                        // Pack the bindless indices into the material's spare emissive.w
                        // (only emissive.rgb is read for shading): (tex_slot << 3) | sampler.
                        // The fragment shader unpacks it to index the bindless texture +
                        // sampler arrays, so texture/sampler need no per-draw bind and drop
                        // out of the instancing key (plan_3d).
                        let slot = textures.texture_slot(d.texture_id);
                        let packed = (slot << 3) | (d.sampler.index() as u32 & 0x7);
                        let mut emissive = d.mat_emissive;
                        emissive[3] = f32::from_bits(packed);
                        let normal_slot = textures.texture_slot(d.normal_texture_id);
                        let normal_packed = (normal_slot << 3) | (d.sampler.index() as u32 & 0x7);
                        // FABLEFLIGHT WP2: the Earth ground draws' material atlas rides local_specular.w
                        // (the Earth branch of shader3d returns before that lane's other readers).
                        let mut local_specular = d.mat_local_specular;
                        if d.earth_material_texture_id != 0 {
                            // bits 3..15 the material atlas's slot, 16..31 EARTH-COVER's (0 = none; object_cap 8192)
                            local_specular[3] = f32::from_bits(
                                ((textures.texture_slot(d.earth_material_texture_id) & 0x1fff) << 3)
                                    | ((earth_cover_slot & 0xffff) << 16),
                            );
                        }
                        bytemuck::cast::<MaterialUbo, [u8; MAT_SZ]>(MaterialUbo {
                            emissive,
                            sun_ambient: d.mat_sun_ambient,
                            sun_diffuse: d.mat_sun_diffuse,
                            light_diffuse: d.mat_light_diffuse,
                            light_ambient: d.mat_light_ambient,
                            specular: d.mat_specular,
                            local_specular,
                            reflect0: d.mat_reflect0,
                            reflect1: direct_reflect1(
                                d.mat_reflect1,
                                d.flags,
                                textures.texture_slot(d.reflect_specular_texture_id),
                                d.sampler.index() as u32,
                            ),
                            // w is a small BITFIELD, not a bool: bit 0 = invert the normal
                            // map's Y (the material-debug toggle it already carried), bit 1 =
                            // DZ-003 reflective (the material named an EnvironmentMap), bit 2 =
                            // night emitter (a fixture whose emissive survives the night). Kept
                            // in this lane to preserve the existing flag encoding.
                            normal_map: [
                                f32::from_bits(normal_packed),
                                (d.misc & 0xff) as f32,
                                if d.normal_texture_id != 0 { 1.0 } else { 0.0 },
                                direct_material_flags(
                                    d.flags,
                                    d.misc,
                                    late_surface_slots.get(material_slot).copied().unwrap_or(false),
                                ) as f32,
                            ],
                        })
                    }));
                }
            }
        }
        // One dynamic-UBO slot per PALETTE_SIZE-matrix block. A block is exactly
        // the UBO bind size, so slot s lives at s * stride. Uploaded regardless of the
        // compute bake, retaining the VS-skinning fallback. Contiguous slots can
        // share one copy command without changing offsets or matrix bits.
        let slots = palette.len() / PALETTE_SIZE;
        static TRACE_UPLOAD: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
        if *TRACE_UPLOAD.get_or_init(|| std::env::var("WGR_PALETTE_UPLOAD_TRACE").map(|v| v == "1").unwrap_or(false)) {
            static TRACE_FRAME: std::sync::atomic::AtomicU64 = std::sync::atomic::AtomicU64::new(0);
            if TRACE_FRAME.fetch_add(1, std::sync::atomic::Ordering::Relaxed) % 120 == 0 {
                self.queued_log.push(format!(
                    "palette upload: slots={} stride={} cameras={} batched={}", slots,
                    self.palette.stride, cameras.len(), palette_upload_batch_enabled()
                        && contiguous_palette_bytes(palette, self.palette.stride).is_some()
                ));
            }
        }
        if slots > 0 {
            palette_grew = self.palette.ensure(device, slots);
            let buf = self.palette.buf.as_ref().unwrap();
            let contiguous = palette_upload_batch_enabled()
                .then(|| contiguous_palette_bytes(palette, self.palette.stride))
                .flatten();
            if let Some(bytes) = contiguous {
                queue.write_buffer(buf, 0, bytes);
            } else {
                for s in 0..slots {
                    let block = &palette[s * PALETTE_SIZE..(s + 1) * PALETTE_SIZE];
                    queue.write_buffer(
                        buf,
                        s as u64 * self.palette.stride,
                        bytemuck::cast_slice(block),
                    );
                }
            }
        }
        // Optional exact-content observation starts before COUNT requests, so
        // identical rewrites can preserve a known baseline. Changed foreign
        // slots/order, removed slots, stride/reallocation or refused bounded
        // snapshot still invalidate. Normal rendering retains no snapshot and
        // keeps the existing conservative successful-upload behavior.
        let palette_mutated = self.palette_content_witness.as_mut().map_or(slots > 0,
            |witness| witness.observe(&palette[..slots * PALETTE_SIZE], self.palette.stride, palette_grew));
        if palette_mutated {
            let independent = self.armed_target_palette_independent();
            let image_serial = self.palette_image_serial();
            self.cull.palette_upload_changed(independent, image_serial);
        }

        // (Re)build the combined group-1 bind groups when a backing buffer moved
        // (or on first use). The plain bind needs the world + material buffers;
        // the skinned bind the palette + material buffers.
        // AST-012A: binding 4 of both binds. The buffer is allocated by ensure_mip_feedback,
        // which the renderer calls before this every frame — including when the instrument is
        // switched off, at one word, precisely so it is never None here. If it somehow were,
        // the binds are simply left as they are rather than rebuilt: an object draw with last
        // frame's bind is recoverable, an object draw with no bind at all is not.
        let mipfb_moved = self.mip_feedback_grew;
        let mipfb = self.mip_feedback.buffer().cloned();
        // REFLECT-001 phase E: the SSR inputs moved (prev-colour realloc, depth resize). R.6: the
        // trace pass' hit target follows the depth size and the level's resolution; a new one
        // bumps the generation, so it is (re)made here, before the binds.
        self.reflect_ssr.ensure_trace(device, self.depth_size);
        // REFLECT-VOL: its half-resolution target follows the depth size too.
        self.reflect_volume.ensure(device, self.depth_size);
        let ssr_key = (self.reflect_ssr.generation, self.depth_gen, self.reflect_volume.generation);
        let ssr_moved = ssr_key != self.ssr_bound;
        let ssr_color = self.reflect_ssr.color_view().clone();
        let ssr_depth = self
            .gtao_depth_mips
            .view()
            .cloned()
            .unwrap_or_else(|| self.reflect_ssr.dummy_depth.clone());
        if let (Some(mipfb), Some(world_buf), Some(mat_buf)) = (
            mipfb.as_ref(),
            self.world.buf.as_ref(),
            self.material.buf.as_ref(),
        ) {
            if world_grew || material_grew || env_changed || mipfb_moved || ssr_moved || self.group1_plain_bind.is_none() {
                self.group1_plain_bind = Some(build_group1_bind(
                    device,
                    &self.group1_plain_layout,
                    world_buf,
                    None,
                    mat_buf,
                    &self.env_view,
                    &self.env_sampler,
                    mipfb,
                    &ssr_color,
                    &ssr_depth,
                    &self.reflect_ssr,
                    &self.reflect_volume,
                    &self.gi.voxel,
                    "wgr_3d_group1_plain_bind",
                    None,
                ));
            }
        }
        if let (Some(mipfb), Some(pal_buf), Some(mat_buf)) = (
            mipfb.as_ref(),
            self.palette.buf.as_ref(),
            self.material.buf.as_ref(),
        ) {
            let skin_array = if skin_palette_array() {
                self.skin_blocks.buf.as_ref().map(|b| (b, palette_storage_size(device, pal_buf)))
            } else {
                None
            };
            if (skin_palette_array() && skin_array.is_none()) {
                self.group1_skinned_bind = None;
            } else if palette_grew || material_grew || env_changed || mipfb_moved || ssr_moved || skin_blocks_grew
                || self.group1_skinned_bind.is_none() {
                self.group1_skinned_bind = Some(build_group1_bind(
                    device,
                    &self.group1_skinned_layout,
                    pal_buf,
                    Some(self.palette.bind_size),
                    mat_buf,
                    &self.env_view,
                    &self.env_sampler,
                    mipfb,
                    &ssr_color,
                    &ssr_depth,
                    &self.reflect_ssr,
                    &self.reflect_volume,
                    &self.gi.voxel,
                    "wgr_3d_group1_skinned_bind",
                    skin_array,
                ));
            }
        }
        // SKIN-PALETTE-ARRAY: the skinned shadow casters' group 1 (palette array + their blocks), rebuilt with the palette.
        if let (Some(layout), Some(pal_buf), Some(blocks)) =
            (self.shadow_skin_layout.as_ref(), self.palette.buf.as_ref(), self.shadow_skin_blocks.buf.as_ref())
        {
            if palette_grew || self.shadow_skin_blocks_grew || self.shadow_skin_bind.is_none() {
                let whole = palette_storage_size(device, pal_buf);
                self.shadow_skin_bind = Some(device.create_bind_group(&wgpu::BindGroupDescriptor {
                    label: Some("wgr_shadow_skin_array_bind"),
                    layout,
                    entries: &[
                        wgpu::BindGroupEntry {
                            binding: 0,
                            resource: wgpu::BindingResource::Buffer(wgpu::BufferBinding {
                                buffer: pal_buf,
                                offset: 0,
                                size: wgpu::BufferSize::new(whole),
                            }),
                        },
                        wgpu::BindGroupEntry { binding: 12, resource: blocks.as_entire_binding() },
                    ],
                }));
                self.shadow_skin_blocks_grew = false;
            }
        }
        // A bind skipped above (its buffers not yet allocated) is None and builds against the
        // current inputs the frame it can, so the key is current either way.
        self.ssr_bound = ssr_key;

        // Build any pipeline variants this frame's draws need before the render
        // pass records them (pipeline creation needs &mut self; draw_one is &self).
        // PERF-PIPE-ASYNC: or have them compiled off this thread (see PipeWorker).
        if self.pipe_worker.is_none() && pipe_async_enabled() {
            self.pipe_worker = Some(PipeWorker::new());
        }
        self.poll_pipelines();
        self.report_pipeline_waits();
        if let Ok(mut q) = PIPELINE_TIMING_LOG.lock() {
            self.queued_log.append(&mut q);
        }
        for d in draws {
            let (has_skin, rigid_skin) = self
                .meshes
                .get(KeyData::from_ffi(d.mesh).into())
                .map_or((false, false), |m| (m.skin.is_some(), m.skin.is_some() && m.skin_rigid));
            // A baked draw draws through the RIGID pipeline (identity world + baked verts),
            // so build the plain variant for it, not the skinned one.
            let baked = self.baked_draw_base(d.palette_slot, d.mesh).is_some() && has_skin;
            let skinned = d.palette_slot != NO_PALETTE && has_skin && !baked;
            if self.pipe_worker.is_some() {
                self.request_pipelines(device, d, skinned);
                // PERF-GPU-PARTS: the rest-pose stand-in while the skinned set compiles.
                if skinned && rigid_skin {
                    self.request_pipelines(device, d, false);
                }
                continue;
            }
            let (mains, prepass) = required_pipelines(d, skinned);
            for key in mains.into_iter().flatten() {
                self.ensure_pipeline(device, key);
            }
            if let Some(key) = prepass {
                self.ensure_prepass_pipeline(device, key);
            }
        }
        if self.weather_cover.view.is_some() {
            for (slot, &index) in order.iter().enumerate() {
                let d = &draws[index as usize];
                if d.camera as usize != gtao_camera || !weather_source_draw(d) {continue;}
                let Some(mesh) = self.meshes.get(KeyData::from_ffi(d.mesh).into()) else {
                    self.weather_cover.direct_complete = false; self.weather_cover_far.direct_complete = false; continue;
                };
                if d.index_begin.checked_add(d.index_count).is_none_or(|end|end > mesh.index_count) {
                    self.weather_cover.direct_complete = false; self.weather_cover_far.direct_complete = false; continue;
                }
                let baked = if mesh.skin.is_some() {self.baked_draw_base(d.palette_slot,d.mesh)} else {None};
                let skinned = d.palette_slot != NO_PALETTE && mesh.skin.is_some() && baked.is_none();
                let key = PrepassKey {skinned,alpha_ref_bits:d.alpha_ref.to_bits(),solid_blend:false};
                if !self.ensure_weather_pipeline(device,key) {
                    // Still compiling (WGPU-038): this frame's cover is not complete without it.
                    self.weather_cover.direct_complete = false; self.weather_cover_far.direct_complete = false; continue;
                }
                self.weather_cover.direct.push((*d,slot as u32));
                if self.weather_cover_far.view.is_some() { self.weather_cover_far.direct.push((*d,slot as u32)); }
            }
        }
        // PERF-EARTH-SNOW: draw each cover map again only when what it shows can have changed.
        {
            let cam = cameras.get(gtao_camera).or(cameras.first()).map_or([0.0; 3], |c| [c.cam_pos[0], c.cam_pos[1], c.cam_pos[2]]);
            let retained = self.gpu_driven_enabled && self.cull.instance_count() > 0;
            for far in [false, true] {
                let map = if far { &self.weather_cover_far } else { &self.weather_cover };
                if map.view.is_none() { continue; }
                let dynamic = self.cull.dynamic_hash_in(map.bounds);
                let map = if far { &mut self.weather_cover_far } else { &mut self.weather_cover };
                let mut keys = std::mem::take(&mut map.frame_direct);
                weather_cover::direct_keys(&map.direct, cam, &mut keys);
                map.frame_direct = keys;
                map.decide_reuse(dynamic, retained);
            }
        }
    }

    // Build the frame's instancing plan from the command stream. Consecutive
    // "standard opaque" 3D draws (blend Opaque, no polygon offset, depth test+write,
    // not skinned) are order-independent, so within a maximal run of them we bucket by
    // (mesh, section, texture, sampler, camera, pipeline): every bucket collapses to
    // one instanced draw whose instances read their own world/conform/material from the
    // per-draw storage arrays via @builtin(instance_index). The upload order (`order`)
    // lays each bucket's instances in a contiguous slot range so base_instance covers
    // them. Anything not instanceable (transparent, decal/ZBias, skinned, non-standard
    // depth) is a barrier: it flushes the run and is emitted as a count-1 draw in place,
    // preserving draw order across it. Terrain / 2D / ClearDepth also flush and pass
    // through, so the plan mirrors the stream's ordering exactly.
    pub fn plan_3d(&self, cmds: &[WgrCmd], draws: &[WgrDraw3D]) -> Plan3d {
        // slot -> draws index (the storage-array pack order).
        let mut order: Vec<u32> = Vec::with_capacity(cmds.len());
        let mut ops: Vec<Plan3dOp> = Vec::with_capacity(cmds.len());
        // The current reorderable run: buckets in first-seen order + their members
        // (draws indices), and a key->bucket map to coalesce.
        let mut buckets: Vec<(u32, Vec<u32>)> = Vec::new();
        let mut bucket_index: FxHashMap<BucketKey, usize> = FxHashMap::default();
        // UMBAU-U1c: the current run's baked opaque draws ((camera, pipeline), draws index).
        let mut baked_run: Vec<((u32, PipelineKey), u32)> = Vec::new();
        let reorder_baked = baked_reorder();

        // Emit the current run's buckets (each becomes one instanced draw over a
        // contiguous slot range) and reset it. Called at every barrier.
        fn flush_run(
            order: &mut Vec<u32>,
            ops: &mut Vec<Plan3dOp>,
            buckets: &mut Vec<(u32, Vec<u32>)>,
            bucket_index: &mut FxHashMap<BucketKey, usize>,
            baked: &mut Vec<((u32, PipelineKey), u32)>,
        ) {
            flush_buckets(order, ops, buckets, bucket_index);
            // UMBAU-U1c: the run's baked draws, after its buckets, grouped by (camera, pipeline).
            if !baked.is_empty() {
                for (_, members) in group_by_first_seen(baked) {
                    for arg in members {
                        let base = order.len() as u32;
                        order.push(arg);
                        ops.push(Plan3dOp::Draw3D { draw: arg, base, count: 1, kind: DrawKind::Direct });
                    }
                }
                baked.clear();
            }
        }
        fn flush_buckets(
            order: &mut Vec<u32>,
            ops: &mut Vec<Plan3dOp>,
            buckets: &mut Vec<(u32, Vec<u32>)>,
            bucket_index: &mut FxHashMap<BucketKey, usize>,
        ) {
            for (repr, members) in buckets.drain(..) {
                let base = order.len() as u32;
                let count = members.len() as u32;
                order.extend_from_slice(&members);
                ops.push(Plan3dOp::Draw3D {
                    draw: repr,
                    base,
                    count,
                    // Every bucket is instanceable opaque-rigid (the only path that
                    // buckets), so it is a candidate for the indirect draw path.
                    kind: DrawKind::IndirectEligible,
                });
            }
            bucket_index.clear();
        }

        for cmd in cmds {
            if cmd.kind == WgrCmdKind::Draw3D as u32 {
                let Some(d) = draws.get(cmd.arg as usize) else {
                    continue;
                };
                // Drops draws that render nothing (missing/invalid mesh, empty range),
                // exactly as draw_one would bail on them — they never reach the GPU, so
                // omitting them from the plan (and their storage slot) is equivalent.
                if d.index_count == 0 {
                    continue;
                }
                let Some(mesh) = self.meshes.get(KeyData::from_ffi(d.mesh).into()) else {
                    continue;
                };
                if d.index_begin + d.index_count > mesh.index_count {
                    continue;
                }
                let skinned = d.palette_slot != NO_PALETTE && mesh.skin.is_some();
                let pkey = PipelineKey::from_draw(d, false);
                let opaque_tw = d.blend == WgrBlend::Opaque
                    && pkey.offset == Offset::None
                    && d.depth == WgrDepthMode::TestWrite;
                // SKIN-PALETTE-ARRAY: a VS-skinned opaque section instances too -- each instance reads its own
                // palette block (skin_blocks[instance]) and material. Like the rigid buckets it leaves its place in
                // the run: only pixels where two draws of one run meet at exactly the same depth can differ.
                let skin_instanced = skinned
                    && opaque_tw
                    && skin_palette_array()
                    && skin_instance_on()
                    && self.baked_draw_base(d.palette_slot, d.mesh).is_none();
                let instanceable = (!skinned && opaque_tw) || skin_instanced;
                if instanceable {
                    let key = BucketKey {
                        mesh: d.mesh,
                        index_begin: d.index_begin,
                        index_count: d.index_count,
                        camera: d.camera,
                        pipeline: pkey,
                        skinned,
                    };
                    let bi = *bucket_index.entry(key).or_insert_with(|| {
                        buckets.push((cmd.arg, Vec::new()));
                        buckets.len() - 1
                    });
                    buckets[bi].1.push(cmd.arg);
                } else if reorder_baked
                    && skinned
                    && d.blend == WgrBlend::Opaque
                    && pkey.offset == Offset::None
                    && d.depth == WgrDepthMode::TestWrite
                    && self.baked_draw_base(d.palette_slot, d.mesh).is_some()
                {
                    // UMBAU-U1c: a baked opaque section stays in the run (see baked_reorder).
                    baked_run.push(((d.camera, pkey), cmd.arg));
                } else {
                    // Barrier draw: keep its position by flushing the run first, then
                    // emit it standalone (its own slot, count 1).
                    flush_run(&mut order, &mut ops, &mut buckets, &mut bucket_index, &mut baked_run);
                    let base = order.len() as u32;
                    order.push(cmd.arg);
                    ops.push(Plan3dOp::Draw3D {
                        draw: cmd.arg,
                        base,
                        count: 1,
                        // Barrier draw (transparent / decal / skinned / non-standard
                        // depth): always submitted directly via draw_one.
                        kind: DrawKind::Direct,
                    });
                }
            } else if cmd.kind == WgrCmdKind::Draw2D as u32 {
                flush_run(&mut order, &mut ops, &mut buckets, &mut bucket_index, &mut baked_run);
                ops.push(Plan3dOp::Draw2D(cmd.arg));
            } else if cmd.kind == WgrCmdKind::DrawTerrain as u32 {
                flush_run(&mut order, &mut ops, &mut buckets, &mut bucket_index, &mut baked_run);
                ops.push(Plan3dOp::Terrain(cmd.arg));
            } else if cmd.kind == WgrCmdKind::DrawWater as u32 {
                flush_run(&mut order, &mut ops, &mut buckets, &mut bucket_index, &mut baked_run);
                ops.push(Plan3dOp::Water(cmd.arg));
            } else if cmd.kind == WgrCmdKind::DrawGrass as u32 {
                flush_run(&mut order, &mut ops, &mut buckets, &mut bucket_index, &mut baked_run);
                ops.push(Plan3dOp::Grass(cmd.arg));
            } else if cmd.kind == WgrCmdKind::ClearDepth as u32 {
                flush_run(&mut order, &mut ops, &mut buckets, &mut bucket_index, &mut baked_run);
                ops.push(Plan3dOp::ClearDepth);
            } else if cmd.kind == WgrCmdKind::Resolve as u32 {
                flush_run(&mut order, &mut ops, &mut buckets, &mut bucket_index, &mut baked_run);
                ops.push(Plan3dOp::Resolve);
            }
        }
        flush_run(&mut order, &mut ops, &mut buckets, &mut bucket_index, &mut baked_run);
        Plan3d { order, ops }
    }

    // Build this frame's indirect draw args from the instancing plan (docs/
    // gpu-culling-and-depth-plan.md Stage 2). For each instanceable opaque-rigid bucket
    // (DrawKind::IndirectEligible) it writes one DrawIndexedIndirectArgs addressing the
    // shared pool — base_vertex = the mesh's vbase, first_index = its ibase + the section
    // start, first_instance = the bucket's base_instance — and upgrades the op to
    // Indirect(byte_offset). No-op (leaving buckets on the direct draw_one path) when
    // indirect is disabled. Mutates `ops` in place; call after plan_3d, before the replay.
    pub fn build_indirect(
        &mut self,
        device: &wgpu::Device,
        queue: &wgpu::Queue,
        draws: &[WgrDraw3D],
        ops: &mut [Plan3dOp],
    ) {
        if !self.indirect_enabled {
            return;
        }
        let mut args: Vec<DrawIndexedIndirectArgs> = Vec::new();
        for op in ops.iter_mut() {
            let Plan3dOp::Draw3D {
                draw,
                base,
                count,
                kind,
            } = op
            else {
                continue;
            };
            if !matches!(kind, DrawKind::IndirectEligible) {
                continue;
            }
            let d = &draws[*draw as usize];
            // The bucket exists only because plan_3d validated the mesh + range; re-guard
            // (drop back to the direct path) rather than panic if the mesh is gone.
            let Some(mesh) = self.meshes.get(KeyData::from_ffi(d.mesh).into()) else {
                *kind = DrawKind::Direct;
                continue;
            };
            // SKIN-PALETTE-ARRAY: a skinned bucket binds its own skin stream at slot 1 and its vertices sliced from the
            // mesh's base, which an indirect arg over the whole pool cannot express: it stays an instanced draw_one.
            if d.palette_slot != NO_PALETTE && mesh.skin.is_some() {
                *kind = DrawKind::Direct;
                continue;
            }
            let offset = args.len() as u64 * INDIRECT_ARG_SIZE;
            args.push(DrawIndexedIndirectArgs {
                index_count: d.index_count,
                instance_count: *count,
                first_index: mesh.alloc.ibase + d.index_begin,
                base_vertex: mesh.alloc.vbase as i32,
                first_instance: *base,
            });
            *kind = DrawKind::Indirect(offset as u32);
        }
        if args.is_empty() {
            return;
        }
        let bytes = args.len() as u64 * INDIRECT_ARG_SIZE;
        self.ensure_indirect_args(device, bytes);
        queue.write_buffer(
            self.indirect_args.as_ref().unwrap(),
            0,
            bytemuck::cast_slice(&args),
        );
    }

    fn ensure_indirect_args(&mut self, device: &wgpu::Device, bytes: u64) {
        if self.indirect_args_cap >= bytes && self.indirect_args.is_some() {
            return;
        }
        let cap = bytes.next_power_of_two().max(4096);
        self.indirect_args = Some(device.create_buffer(&wgpu::BufferDescriptor {
            label: Some("wgr_indirect_args"),
            size: cap,
            usage: wgpu::BufferUsages::INDIRECT
                | wgpu::BufferUsages::STORAGE
                | wgpu::BufferUsages::COPY_DST,
            mapped_at_creation: false,
        }));
        self.indirect_args_cap = cap;
    }

    // WGPU-033: the batching signature of one op, or None when it must stay a single draw.
    // Only Direct ops whose draw_one would take the plain rigid path with the whole pool vertex
    // buffer (no skin buffer, not baked) can share an args buffer; `mode` Exact keeps twin draws
    // out. Mirrors draw_one's own guards so a batch never holds a draw draw_one would drop.
    // UMBAU-U1a: baked skinned draws join too when `allow_baked` (see batch_baked).
    fn direct_batch_sig(&self, op: &Plan3dOp, draws: &[WgrDraw3D], mode: DirectBatchMode, allow_baked: bool) -> Option<DirectBatchSig> {
        Some(self.direct_batch_member(op, draws, mode, allow_baked)?.0)
    }

    // The signature plus the member's base_vertex in the buffer its run binds.
    fn direct_batch_member(&self, op: &Plan3dOp, draws: &[WgrDraw3D], mode: DirectBatchMode, allow_baked: bool) -> Option<(DirectBatchSig, u32)> {
        let Plan3dOp::Draw3D { draw, count, kind: DrawKind::Direct, .. } = op else {
            return None;
        };
        let d = draws.get(*draw as usize)?;
        if d.index_count == 0 || *count == 0 {
            return None;
        }
        let mesh = self.meshes.get(KeyData::from_ffi(d.mesh).into())?;
        if d.index_begin + d.index_count > mesh.index_count {
            return None;
        }
        let has_skin = mesh.skin.is_some();
        let baked_base = if has_skin { self.baked_draw_base(d.palette_slot, d.mesh) } else { None };
        let (baked, vbase) = direct_batch_vertex_source(has_skin, baked_base, mesh.alloc.vbase, allow_baked)?;
        if baked && self.skinned_vbuf.is_none() {
            return None; // draw_one drops it
        }
        let twin = draw_solid_blend_prepassed(d);
        if twin && mode != DirectBatchMode::All {
            return None;
        }
        Some((DirectBatchSig {
            camera: d.camera,
            pipeline: PipelineKey::from_draw(d, false),
            twin,
            replay: direct_batch_replay_bits(d),
            baked,
        }, vbase))
    }

    // UMBAU-A4: what the Direct ops of this frame's plan are, and how many draw calls the colour
    // pass and the prepass issue for them now / with baked draws batched (U1a) / with the prepass
    // batched (U1b). `islands` = runs of consecutive skinned ops with an instanced op on both
    // sides: each one split a plan_3d bucket run (plan_3d treats every skinned draw as a barrier).
    fn direct_class_log(&mut self, draws: &[WgrDraw3D], ops: &[Plan3dOp], mode: DirectBatchMode) {
        static FRAMES: std::sync::atomic::AtomicU32 = std::sync::atomic::AtomicU32::new(0);
        if FRAMES.fetch_add(1, std::sync::atomic::Ordering::Relaxed) % 300 != 0 {
            return;
        }
        let mode = if mode == DirectBatchMode::Off { DirectBatchMode::All } else { mode };
        // [instanced ops, direct, baked prepassed, baked other, vs-skinned, rigid prepassed, rigid other]
        let mut c = [0u32; 7];
        let mut islands = 0u32;
        // 0 = no instanced op since the last barrier, 1 = instanced op seen, 2 = inside a skinned
        // island that followed an instanced op
        let mut island_state = 0u8;
        let prepass_drawn = |d: &WgrDraw3D| PipelineKey::from_draw(d, false).prepassed() || draw_solid_blend_prepassed(d);
        for op in ops {
            let Plan3dOp::Draw3D { draw, kind, .. } = op else {
                island_state = 0;
                continue;
            };
            let Some(d) = draws.get(*draw as usize) else { continue };
            if matches!(kind, DrawKind::IndirectEligible | DrawKind::Indirect(_)) {
                c[0] += 1;
                if island_state == 2 {
                    islands += 1;
                }
                island_state = 1;
                continue;
            }
            c[1] += 1;
            let has_skin = self.meshes.get(KeyData::from_ffi(d.mesh).into()).is_some_and(|m| m.skin.is_some());
            let skinned = has_skin && d.palette_slot != NO_PALETTE;
            let baked = has_skin && self.baked_draw_base(d.palette_slot, d.mesh).is_some();
            let pre = draw_is_prepassed(d);
            c[match (skinned, baked, pre) {
                (true, true, true) => 2,
                (true, true, false) => 3,
                (true, false, _) => 4,
                (false, _, true) => 5,
                (false, _, false) => 6,
            }] += 1;
            island_state = match (skinned, island_state) {
                (true, 1) | (true, 2) => 2,
                (true, _) => 0,
                (false, _) => 0,
            };
        }
        // Draw calls for the direct ops: every op is one call, a run of n saves n - 1.
        let calls = |allow_baked: bool, prepass: bool| -> (u32, u32) {
            let sigs: Vec<Option<DirectBatchSig>> =
                ops.iter().map(|op| self.direct_batch_sig(op, draws, mode, allow_baked)).collect();
            let drawn = |i: usize| match &ops[i] {
                Plan3dOp::Draw3D { draw, kind: DrawKind::Direct, .. } => {
                    draws.get(*draw as usize).is_some_and(|d| !prepass || prepass_drawn(d))
                }
                _ => false,
            };
            let all = (0..ops.len()).filter(|&i| drawn(i)).count() as u32;
            let saved: u32 = direct_batch_runs(&sigs)
                .into_iter()
                .filter(|r| drawn(r.start))
                .map(|r| (r.end - r.start - 1) as u32)
                .sum();
            (all, all - saved)
        };
        let (colour_all, colour_now) = calls(false, false);
        let (_, colour_baked) = calls(true, false);
        let (prepass_all, prepass_rigid) = calls(false, true);
        let (_, prepass_baked) = calls(true, true);
        self.queued_log.push(format!(
            "[wgr] UMBAU-A4 direct class: instanced ops {} | direct {} (baked prepassed {}, baked other {}, \
             vs-skinned {}, rigid prepassed {}, rigid other {}) | skinned islands splitting runs {} | \
             colour calls {} -> WGPU-033 now {} -> +baked {} | prepass calls {} -> batched {} -> +baked {} ({mode:?})",
            c[0], c[1], c[2], c[3], c[4], c[5], c[6], islands,
            colour_all, colour_now, colour_baked, prepass_all, prepass_rigid, prepass_baked
        ));
    }

    // WGPU-033: fold runs of consecutive Direct ops with one signature into a DirectBatch op
    // (see DirectBatchMode). Call after build_indirect, before the replay. Needs first_instance
    // in indirect args (the same INDIRECT_FIRST_INSTANCE gate as build_indirect) and whole-buffer
    // vertex binding (WGPU-032); otherwise, or with WGR_DIRECT_BATCH=0, it leaves `ops` alone.
    pub fn build_direct_batches(
        &mut self,
        device: &wgpu::Device,
        queue: &wgpu::Queue,
        draws: &[WgrDraw3D],
        ops: &mut [Plan3dOp],
    ) {
        let mode = direct_batch_mode();
        if direct_class_on() {
            self.direct_class_log(draws, ops, mode);
        }
        if mode == DirectBatchMode::Off || !self.indirect_enabled || !vb_whole() {
            return;
        }
        let allow_baked = batch_baked();
        let members: Vec<Option<(DirectBatchSig, u32)>> =
            ops.iter().map(|op| self.direct_batch_member(op, draws, mode, allow_baked)).collect();
        let sigs: Vec<Option<DirectBatchSig>> = members.iter().map(|m| m.map(|(s, _)| s)).collect();
        let runs_found = direct_batch_runs(&sigs);
        let mut args: Vec<DrawIndexedIndirectArgs> = Vec::new();
        let (mut runs, mut twin_runs) = (0u32, 0u32);
        for run in runs_found {
            let (i, j) = (run.start, run.end);
            let twin = sigs[i].is_some_and(|s| s.twin);
            let arg_offset = (args.len() as u64 * INDIRECT_ARG_SIZE) as u32;
            for (k, op) in ops[i..j].iter_mut().enumerate() {
                let Plan3dOp::Draw3D { draw, base, count, kind } = op else {
                    unreachable!("direct_batch_sig accepts Draw3D ops only");
                };
                let d = &draws[*draw as usize];
                // direct_batch_member resolved this mesh a moment ago; nothing ran in between.
                let key: MeshKey = KeyData::from_ffi(d.mesh).into();
                let mesh = &self.meshes[key];
                // UMBAU-U1a: the pool's vbase, or the bake's base in the baked buffer.
                let vbase = members[i + k].map_or(mesh.alloc.vbase, |(_, v)| v);
                args.push(DrawIndexedIndirectArgs {
                    index_count: d.index_count,
                    instance_count: *count,
                    first_index: mesh.alloc.ibase + d.index_begin,
                    base_vertex: vbase as i32,
                    first_instance: *base,
                });
                *kind = DrawKind::Batched;
            }
            if let Plan3dOp::Draw3D { kind, .. } = &mut ops[i] {
                *kind = DrawKind::DirectBatch { arg_offset, draws: (j - i) as u32 };
            }
            runs += 1;
            twin_runs += twin as u32;
        }
        let singles = sigs.iter().filter(|s| s.is_some()).count() - args.len();
        static TRACE: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
        if *TRACE.get_or_init(|| std::env::var("WGR_DIRECT_BATCH_TRACE").is_ok_and(|v| v != "0")) {
            if self.direct_batch_frames % 300 == 0 {
                self.queued_log.push(format!(
                    "[wgr] WGPU-033 direct batches ({mode:?}): {runs} runs ({twin_runs} with twins) \
                     hold {} draws; {singles} direct draws stay single",
                    args.len()
                ));
            }
            self.direct_batch_frames = self.direct_batch_frames.wrapping_add(1);
        }
        if args.is_empty() {
            return;
        }
        let bytes = args.len() as u64 * INDIRECT_ARG_SIZE;
        if self.direct_batch_args_cap < bytes || self.direct_batch_args.is_none() {
            let cap = bytes.next_power_of_two().max(4096);
            self.direct_batch_args = Some(device.create_buffer(&wgpu::BufferDescriptor {
                label: Some("wgr_direct_batch_args"),
                size: cap,
                usage: wgpu::BufferUsages::INDIRECT | wgpu::BufferUsages::COPY_DST,
                mapped_at_creation: false,
            }));
            self.direct_batch_args_cap = cap;
        }
        queue.write_buffer(self.direct_batch_args.as_ref().unwrap(), 0, bytemuck::cast_slice(&args));
    }

    // Issue one (possibly instanced) indexed draw. `d` supplies the mesh, section,
    // texture, sampler, camera and pipeline shared by every instance; `base..base+count`
    // is the base_instance range, selecting each instance's world/conform/material slot
    // in the prepared storage arrays via @builtin(instance_index). `st` carries the
    // bind/pipeline/buffer state already set on `pass` so redundant re-binds are
    // skipped — three of the five bind groups (camera, world/material, conform) are
    // frame-constant, so within a run of 3D draws they are set once, not per draw.
    // The caller resets `st` (Pass3dState::default) whenever another pipeline runs on
    // the pass (terrain/2D) or a new pass begins, since that invalidates this state.
    #[allow(clippy::too_many_arguments)]
    pub fn draw_one(
        &self,
        pass: &mut wgpu::RenderPass<'_>,
        textures: &SharedTextures,
        d: &WgrDraw3D,
        base: u32,
        count: u32,
        st: &mut Pass3dState,
        mode: Pass3dMode,
    ) {
        if d.index_count == 0 {
            return;
        }
        let Some(camera_bind) = self.cameras.bind.as_ref() else {
            return;
        };
        let Some(conform_bind) = self.conform.bind.as_ref() else {
            return;
        };
        let Some(mesh) = self.meshes.get(KeyData::from_ffi(d.mesh).into()) else {
            return;
        };
        if d.index_begin + d.index_count > mesh.index_count {
            return;
        }
        // Compute skin bake (docs/compute-skin-bake-plan.md): a baked skinned draw routes
        // through the RIGID pipeline (identity world packed in prepare) reading the shared
        // baked vertex buffer at `base_vertex`, so it is NOT `skinned` for pipeline/bind
        // selection. Only the true VS-skinning fallback (WGR_SKIN_BAKE=0) sets `skinned`.
        let baked = if mesh.skin.is_some() {
            self.baked_draw_base(d.palette_slot, d.mesh)
        } else {
            None
        };
        if baked.is_some() && self.skinned_vbuf.is_none() {
            return;
        }
        let mut skinned = d.palette_slot != NO_PALETTE && mesh.skin.is_some() && baked.is_none();
        let weather = matches!(mode, Pass3dMode::Weather | Pass3dMode::WeatherFar);
        // PERF-GPU-PARTS: a vehicle's first draws through the skinned path need skinned variants
        // of its materials, compiled off the render thread (~1-1.7 s each, 2026-10-31: a driving
        // Peugeot was invisible for ten seconds, its shadow there). Until they arrive a rigid-
        // parts mesh draws its rest pose with the rigid variant -- the vertex buffer holds exactly
        // that, placed by the draw's own world -- so at worst a wheel stands still for a moment.
        if skinned && !weather && mesh.skin_rigid && !self.draw_ready(d, true) && self.draw_ready(d, false) {
            skinned = false;
        }
        let base_key = PipelineKey::from_draw(d, skinned);
        if !weather && !self.draw_ready(d, skinned) {
            // ROAD-LOAD: counted, so a run says how many draws a compile kept off screen
            // (OnSurface = roads and decals, separately: the owner's "road loads late").
            if matches!(mode, Pass3dMode::Color { .. }) {
                PIPE_WAIT_DRAWS.fetch_add(1, std::sync::atomic::Ordering::Relaxed);
                if d.flags & DRAW3D_ON_SURFACE != 0 {
                    PIPE_WAIT_SURFACE_DRAWS.fetch_add(1, std::sync::atomic::Ordering::Relaxed);
                }
            }
            return;
        }
        if matches!(mode, Pass3dMode::Color { .. }) && draw_solid_blend_prepassed(d) {
            self.draw_one(pass, textures, d, base, count, st, Pass3dMode::SolidBlendWrite);
        }
        // Pipeline by pass mode. Prepass draws ONLY the opaque set (self-filter here so
        // the caller can replay a whole segment); the colour pass flips the same set to
        // its write-off variant when the prepass already laid its depth (decision 2/4).
        let pipeline = match mode {
            Pass3dMode::Weather | Pass3dMode::WeatherFar => {
                let pipelines = if matches!(mode, Pass3dMode::WeatherFar) {&self.weather_far_pipelines} else {&self.weather_pipelines};
                let Some(p) = pipelines.get(&PrepassKey {
                    skinned,alpha_ref_bits:base_key.alpha_ref_bits,solid_blend:false}) else {return;};
                p
            }
            Pass3dMode::Prepass => {
                let pkey = if base_key.prepassed() {
                    PrepassKey {
                        skinned,
                        alpha_ref_bits: base_key.alpha_ref_bits,
                        solid_blend: false,
                    }
                } else if draw_solid_blend_prepassed(d) {
                    PrepassKey {
                        skinned,
                        alpha_ref_bits: SOLID_BLEND_ALPHA.to_bits(),
                        solid_blend: true,
                    }
                } else {
                    return;
                };
                let Some(p) = self.prepass_pipelines.get(&pkey) else {
                    return;
                };
                p
            }
            Pass3dMode::SolidBlendWrite => {
                let Some(p) = self.pipelines.get(&solid_blend_write_key(base_key)) else {
                    return;
                };
                p
            }
            Pass3dMode::Color { depth_write_off } => {
                let key = if depth_write_off && base_key.prepassed() {
                    base_key.with_write_off()
                } else {
                    base_key
                };
                let Some(p) = self.pipelines.get(&key) else {
                    return;
                };
                p
            }
        };
        // Bail (without touching `st`) if the group-1 backing the draw needs isn't ready.
        if skinned && self.group1_skinned_bind.is_none() {
            return;
        }
        if !skinned && self.group1_plain_bind.is_none() {
            return;
        }

        // A plain<->skinned switch changes the group-1 layout, so group 1 is re-bound. Groups 2..=4
        // are NOT: their layouts are the same in both pipeline layouts, wgpu-core keeps them
        // assigned across set_pipeline and re-sends them itself (Binder::change_pipeline_layout ->
        // update_expectations). Re-setting them here re-merged every bindless texture into the
        // pass's usage scope on each switch -- merge_single/register_init_action were ~6% of the
        // render thread in Arma 2 Chernarus (Nsight ns-a2). WGR_REBIND_ON_SKIN_SWITCH=1 = old.
        if st.last_skinned.is_some() && st.last_skinned != Some(skinned) {
            st.group1_plain = false;
            st.skinned_off = None;
            if rebind_on_skin_switch() {
                st.bindless = false;
                st.conform = false;
            }
        }
        st.last_skinned = Some(skinned);

        let pipe_id = pipeline as *const wgpu::RenderPipeline as usize;
        if st.pipeline != Some(pipe_id) {
            pass.set_pipeline(pipeline);
            st.pipeline = Some(pipe_id);
        }

        // Group 0: camera UBO (dynamic offset). One camera for the whole 3D pass in
        // practice, so this binds once.
        let cam_off = (d.camera as u64 * self.cameras.stride) as u32;
        if st.cam_off != Some(cam_off) {
            let bind = if matches!(mode,Pass3dMode::Weather | Pass3dMode::WeatherFar) {
                let Some(bind) = self.cameras.weather_bind.as_ref() else {return;}; bind
            } else {camera_bind};
            pass.set_bind_group(0, bind, &[cam_off]);
            st.cam_off = Some(cam_off);
        }

        // Group 1: plain = whole-buffer world/material (frame-constant, bind once);
        // skinned = bone palette at a per-draw dynamic offset.
        if skinned {
            // SKIN-PALETTE-ARRAY: one bind for every skinned draw (the block rides skin_blocks[instance]).
            let array = skin_palette_array();
            let off = if array { u32::MAX } else { (d.palette_slot as u64 * self.palette.stride) as u32 };
            if st.skinned_off != Some(off) {
                // UMBAU-B1: group 5 by default (crate::shaders::obj_group).
                bind_stat(2); // UMBAU-A3
                let offsets: &[u32] = if array { &[] } else { std::slice::from_ref(&off) };
                pass.set_bind_group(crate::shaders::obj_group(), self.group1_skinned_bind.as_ref().unwrap(), offsets);
                st.skinned_off = Some(off);
            }
            st.group1_plain = false;
            // SKIN-VB-TRACK: a figure's sections are consecutive draws of one mesh, so its skin buffer was re-set
            // for every section; only the slot-1 binding is skipped, the draw is the same.
            let skin = mesh.skin.as_ref().unwrap();
            let skin_id = skin as *const wgpu::Buffer as usize;
            if !skin_vb_track() || st.vbuf1 != Some(skin_id) {
                pass.set_vertex_buffer(1, skin.slice(..));
                st.vbuf1 = Some(skin_id);
            }
        } else if !st.group1_plain {
            bind_stat(2); // UMBAU-A3
            pass.set_bind_group(crate::shaders::obj_group(), self.group1_plain_bind.as_ref().unwrap(), &[]);
            st.group1_plain = true;
            st.skinned_off = None;
        }

        // Groups 2 (bindless object textures) + 3 (8-variant sampler array) are
        // frame-constant, bound once per run — the per-instance texture/sampler indices
        // ride the material array, so these are no longer per-draw.
        if !st.bindless {
            bind_stat(0); // UMBAU-A3
            pass.set_bind_group(2, textures.bindless_bind(), &[]);
            pass.set_bind_group(3, textures.sampler_array_bind(), &[]);
            st.bindless = true;
        }

        // Group 4: conform heightmap (frame-constant, bind once).
        if !st.conform {
            pass.set_bind_group(4, conform_bind, &[]);
            st.conform = true;
        }

        // Vertex source at slot 0: baked draws pull from the shared skinned output buffer,
        // rigid/VS-skinned draws from the geometry pool, starting at the baked base / the
        // mesh's vbase. Since WGPU-032 the buffer is bound WHOLE and that start rides as
        // base_vertex (shader3d.wgsl never reads @builtin(vertex_index), so the fetched
        // attributes are the same). The VS-skinning fallback still SLICES to the byte offset
        // with base_vertex 0, so its per-mesh slot-1 skin buffer stays aligned. The index
        // buffer is always the pool's Uint32 ibuf (bound once per run); the draw range is
        // offset by the mesh's ibase.
        let (vertex_buf, vert_base) = match baked {
            Some(bv) => (self.skinned_vbuf.as_ref().unwrap(), bv),
            None => (self.pool.vbuf(), mesh.alloc.vbase),
        };
        // WGPU-032: whole buffer + base_vertex for every draw without a slot-1 skin buffer.
        let whole = !skinned && vb_whole();
        let (vert_off, base_vertex) = if whole {
            (0u64, vert_base as i32)
        } else {
            (vert_base as u64 * BAKED_VERT_SIZE, 0i32)
        };
        let vbuf_id = (vertex_buf as *const wgpu::Buffer as usize, vert_off);
        if st.vbuf != Some(vbuf_id) {
            pass.set_vertex_buffer(0, vertex_buf.slice(vert_off..));
            st.vbuf = Some(vbuf_id);
        }
        let ibuf = self.pool.ibuf();
        let ibuf_id = ibuf as *const wgpu::Buffer as usize;
        if st.ibuf != Some(ibuf_id) {
            pass.set_index_buffer(ibuf.slice(..), wgpu::IndexFormat::Uint32);
            st.ibuf = Some(ibuf_id);
        }

        let first = mesh.alloc.ibase + d.index_begin;
        pass.draw_indexed(first..(first + d.index_count), base_vertex, base..(base + count));
    }

    // Submit one instanceable opaque-rigid bucket via the indirect args buffer (docs/
    // gpu-culling-and-depth-plan.md Stage 2). Mirrors draw_one's PLAIN path — the same
    // pipeline selection by pass mode plus the same frame-constant binds and Pass3dState
    // tracking, so it interleaves correctly with direct draw_one calls sharing that state
    // — but binds the pool buffers WHOLE (indirect can't slice per sub-draw; base_vertex /
    // first_index / first_instance all ride the args) and ends in draw_indexed_indirect.
    // `arg_offset` is the bucket's byte offset in `indirect_args` (DrawKind::Indirect).
    #[allow(clippy::too_many_arguments)]
    pub fn draw_indirect(
        &self,
        pass: &mut wgpu::RenderPass<'_>,
        textures: &SharedTextures,
        d: &WgrDraw3D,
        arg_offset: u32,
        st: &mut Pass3dState,
        mode: Pass3dMode,
    ) {
        let (Some(camera_bind), Some(conform_bind), Some(args), Some(group1_plain)) = (
            self.cameras.bind.as_ref(),
            self.conform.bind.as_ref(),
            self.indirect_args.as_ref(),
            self.group1_plain_bind.as_ref(),
        ) else {
            return;
        };
        // Eligible buckets are always plain opaque-rigid (see plan_3d): never skinned,
        // never baked, so pipeline + bind selection is the plain, non-skinned path.
        let base_key = PipelineKey::from_draw(d, false);
        if !self.draw_ready(d, false) {
            return;
        }
        let pipeline = match mode {
            Pass3dMode::Weather | Pass3dMode::WeatherFar => return, // weather replays exact direct source slots
            Pass3dMode::Prepass => {
                if !base_key.prepassed() {
                    return;
                }
                let Some(p) = self.prepass_pipelines.get(&PrepassKey {
                    skinned: false,
                    alpha_ref_bits: base_key.alpha_ref_bits,
                    solid_blend: false,
                }) else {
                    return;
                };
                p
            }
            // indirect buckets are opaque-rigid only
            Pass3dMode::SolidBlendWrite => return,
            Pass3dMode::Color { depth_write_off } => {
                let key = if depth_write_off && base_key.prepassed() {
                    base_key.with_write_off()
                } else {
                    base_key
                };
                let Some(p) = self.pipelines.get(&key) else {
                    return;
                };
                p
            }
        };

        self.bind_plain_whole(pass, textures, d, pipeline, camera_bind, group1_plain, conform_bind, st, self.pool.vbuf());
        pass.draw_indexed_indirect(args, arg_offset as u64);
    }

    // The plain rigid binding shared by draw_indirect and draw_direct_batch: pipeline, the
    // frame-constant groups 0..=4 and the pool buffers bound WHOLE (offset 0) -- the args'
    // base_vertex/first_index address each mesh, so nothing is sliced per sub-draw. Tracks
    // `st` exactly like draw_one so all three interleave on one pass.
    #[allow(clippy::too_many_arguments)]
    fn bind_plain_whole(
        &self,
        pass: &mut wgpu::RenderPass<'_>,
        textures: &SharedTextures,
        d: &WgrDraw3D,
        pipeline: &wgpu::RenderPipeline,
        camera_bind: &wgpu::BindGroup,
        group1_plain: &wgpu::BindGroup,
        conform_bind: &wgpu::BindGroup,
        st: &mut Pass3dState,
        vbuf: &wgpu::Buffer,
    ) {
        // A skinned->plain switch invalidated bind groups 1..=4 (different group-1 pipeline
        // layout); mirror draw_one so the shared Pass3dState stays coherent across paths.
        if st.last_skinned.is_some() && st.last_skinned != Some(false) {
            st.group1_plain = false;
            st.skinned_off = None;
            if rebind_on_skin_switch() {
                st.bindless = false;
                st.conform = false;
            }
        }
        st.last_skinned = Some(false);

        let pipe_id = pipeline as *const wgpu::RenderPipeline as usize;
        if st.pipeline != Some(pipe_id) {
            pass.set_pipeline(pipeline);
            st.pipeline = Some(pipe_id);
        }

        let cam_off = (d.camera as u64 * self.cameras.stride) as u32;
        if st.cam_off != Some(cam_off) {
            pass.set_bind_group(0, camera_bind, &[cam_off]);
            st.cam_off = Some(cam_off);
        }
        if !st.group1_plain {
            bind_stat(2); // UMBAU-A3
            pass.set_bind_group(crate::shaders::obj_group(), group1_plain, &[]);
            st.group1_plain = true;
            st.skinned_off = None;
        }
        if !st.bindless {
            bind_stat(0); // UMBAU-A3
            pass.set_bind_group(2, textures.bindless_bind(), &[]);
            pass.set_bind_group(3, textures.sampler_array_bind(), &[]);
            st.bindless = true;
        }
        if !st.conform {
            pass.set_bind_group(4, conform_bind, &[]);
            st.conform = true;
        }

        // Pool buffers bound WHOLE (offset 0): the args' base_vertex/first_index address
        // the mesh's slice, so slicing per sub-draw is neither possible nor needed.
        // `vbuf` = the pool, or the baked skin buffer for a UMBAU-U1a run (same whole binding
        // and (buffer, 0) state id as draw_one gives a baked draw).
        let vbuf_id = (vbuf as *const wgpu::Buffer as usize, 0u64);
        if st.vbuf != Some(vbuf_id) {
            pass.set_vertex_buffer(0, vbuf.slice(..));
            st.vbuf = Some(vbuf_id);
        }
        let ibuf = self.pool.ibuf();
        let ibuf_id = ibuf as *const wgpu::Buffer as usize;
        if st.ibuf != Some(ibuf_id) {
            pass.set_index_buffer(ibuf.slice(..), wgpu::IndexFormat::Uint32);
            st.ibuf = Some(ibuf_id);
        }
    }

    // WGPU-033: submit one batched run of Direct ops (DrawKind::DirectBatch) in the colour pass:
    // `draws` args from `arg_offset` in direct_batch_args, built by build_direct_batches from
    // ops that share `d`'s pipeline, camera and twin flag. A twin run issues the MAT-053 solid
    // twin for the whole run first, then the blends (the ordering change DirectBatchMode
    // documents); otherwise it is the same draws draw_one would issue one by one.
    #[allow(clippy::too_many_arguments)]
    pub fn draw_direct_batch(
        &self,
        pass: &mut wgpu::RenderPass<'_>,
        textures: &SharedTextures,
        d: &WgrDraw3D,
        arg_offset: u32,
        draws: u32,
        st: &mut Pass3dState,
        mode: Pass3dMode,
    ) {
        let (Some(camera_bind), Some(conform_bind), Some(args), Some(group1_plain)) = (
            self.cameras.bind.as_ref(),
            self.conform.bind.as_ref(),
            self.direct_batch_args.as_ref(),
            self.group1_plain_bind.as_ref(),
        ) else {
            return;
        };
        // UMBAU-U1a: a baked run (the signature makes every member agree) reads the baked
        // buffer; draw_one would bind exactly that for each member.
        let baked = self.meshes.get(KeyData::from_ffi(d.mesh).into()).is_some_and(|m| m.skin.is_some());
        let vbuf = if baked {
            let Some(b) = self.skinned_vbuf.as_ref() else { return };
            b
        } else {
            self.pool.vbuf()
        };
        let base_key = PipelineKey::from_draw(d, false);
        // PERF-PIPE-ASYNC: draw_one skips a draw whose pipeline set is still compiling. That set
        // depends only on the pipeline key and the twin flag (required_pipelines), both part of
        // the batch signature, so the representative answers for every member.
        if !self.draw_ready(d, false) {
            return;
        }
        let depth_write_off = match mode {
            Pass3dMode::Color { depth_write_off } => depth_write_off,
            // UMBAU-U1b: the prepass pipeline draw_one picks for each member (plain, never
            // skinned: rigid or baked), from the same key the whole run shares.
            Pass3dMode::Prepass => {
                let pkey = if base_key.prepassed() {
                    PrepassKey { skinned: false, alpha_ref_bits: base_key.alpha_ref_bits, solid_blend: false }
                } else if draw_solid_blend_prepassed(d) {
                    PrepassKey { skinned: false, alpha_ref_bits: SOLID_BLEND_ALPHA.to_bits(), solid_blend: true }
                } else {
                    return;
                };
                let Some(p) = self.prepass_pipelines.get(&pkey) else {
                    return;
                };
                self.bind_plain_whole(pass, textures, d, p, camera_bind, group1_plain, conform_bind, st, vbuf);
                pass.multi_draw_indexed_indirect(args, arg_offset as u64, draws);
                return;
            }
            _ => return,
        };
        if draw_solid_blend_prepassed(d) {
            if let Some(p) = self.pipelines.get(&solid_blend_write_key(base_key)) {
                self.bind_plain_whole(pass, textures, d, p, camera_bind, group1_plain, conform_bind, st, vbuf);
                pass.multi_draw_indexed_indirect(args, arg_offset as u64, draws);
            }
        }
        let key = if depth_write_off && base_key.prepassed() {
            base_key.with_write_off()
        } else {
            base_key
        };
        let Some(p) = self.pipelines.get(&key) else {
            return;
        };
        self.bind_plain_whole(pass, textures, d, p, camera_bind, group1_plain, conform_bind, st, vbuf);
        pass.multi_draw_indexed_indirect(args, arg_offset as u64, draws);
    }

    // --- GPU-driven rendering (docs/gpu-culling-and-depth-plan.md Stage 3) ---

    // Mutable access to the retained scene for the FFI registration path (Stage 3b-3).
    #[allow(dead_code)] // wired to the model/instance FFI in Stage 3b-3
    pub fn cull_scene(&mut self) -> &mut cull::CullState {
        // Mutable escape hatch must not bypass section-table validity.
        self.gpu_section_refresh.invalidate();
        self.cull.disable_section_reuse();
        &mut self.cull
    }

    // Resolve one section's addressing from the CURRENT generational mesh map. A live
    // allocation never moves; registration and structural changes require fresh resolution. An
    // unknown mesh handle draws nothing (index_count = 0), keeping the tables parallel.
    fn resolve_section(&self, src: &GpuSectionSrc) -> cull::SectionGpu {
        resolve_registered_section(&self.meshes, src)
    }

    // Resolve registered sections only after structural changes. MeshAlloc offsets are fixed
    // for a mesh lifetime; recreation has a new full-generational identity. Vertex uploads and
    // skin-bake writes do not alter this function's inputs. Pool growth/tail shrink preserve
    // live offsets too, but generation changes conservatively force the original full refresh.
    // This skips no mutation/cull/upload work outside the section-address refresh itself.
    /// PERF-SECTION-INCREMENTAL: a mesh's resolution may have changed (created, evicted,
    /// restored, destroyed). Recorded for the incremental refresh, or a full one when there is
    /// no reverse index yet / WGR_SECTION_REFRESH_INCREMENTAL=0.
    fn note_section_mesh(&mut self, handle: u64) {
        if self.section_mesh_rows_valid && section_incremental_enabled() {
            self.section_dirty_meshes.insert(handle);
        } else {
            self.gpu_section_refresh.invalidate();
        }
    }

    /// PERF-SECTION-INCREMENTAL: re-resolve only the rows naming a changed mesh (and the rows
    /// registered since), and re-derive LOD residency only for the LODs owning them. Same
    /// resolve_section and the same residency rule as the full refresh.
    fn refresh_cull_sections_incremental(&mut self) {
        if self.section_dirty_meshes.is_empty() && self.section_dirty_rows.is_empty() {
            return;
        }
        let mut rows = std::mem::take(&mut self.section_dirty_rows);
        for mesh in self.section_dirty_meshes.drain() {
            if let Some(list) = self.section_mesh_rows.get_mut(&mesh) {
                // Drop rows that no longer name this mesh (retired / reused spans) on the way.
                list.retain(|&r| self.gpu_section_src.get(r as usize).is_some_and(|s| s.mesh == mesh));
                rows.extend_from_slice(list);
            }
        }
        rows.sort_unstable();
        rows.dedup();
        let updates: Vec<(usize, cull::SectionGpu)> = rows
            .iter()
            .filter_map(|&r| self.gpu_section_src.get(r as usize).map(|s| (r as usize, self.resolve_section(s))))
            .collect();
        let evicted = &self.evicted_meshes;
        let sources = &self.gpu_section_src;
        self.cull.update_sections_incremental(&updates, |s| sources.get(s).is_some_and(|src| evicted.contains(&src.mesh)));
        self.lod_residency_flags_set |= !evicted.is_empty();
        // WGR_SECTION_REFRESH_VERIFY=1: compare against what a full refresh would produce.
        static VERIFY: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
        if *VERIFY.get_or_init(|| std::env::var("WGR_SECTION_REFRESH_VERIFY").as_deref() == Ok("1")) {
            let (table, lods) = self.cull.verify_view();
            let mut bad_rows = 0usize;
            for (row, src) in self.gpu_section_src.iter().enumerate() {
                if table.get(row).is_some_and(|t| *t != self.resolve_section(src)) {
                    bad_rows += 1;
                }
            }
            let mut bad_lods = 0usize;
            for (base, count, flag) in lods {
                let evicted = (base..base + count).any(|s| {
                    self.gpu_section_src.get(s).is_some_and(|src| self.evicted_meshes.contains(&src.mesh))
                });
                if evicted != flag && (evicted || self.lod_residency_flags_set) {
                    bad_lods += 1;
                }
            }
            eprintln!("SECTION_VERIFY rows={} updated={} badRows={} badLods={}", self.gpu_section_src.len(), updates.len(), bad_rows, bad_lods);
        }
    }

    fn refresh_cull_sections(&mut self) {
        if let Some(line) = self.cull.take_section_reuse_notice() { self.queued_log.push(line); }
        if let Some(line) = self.cull.take_lod_reuse_notice() { self.queued_log.push(line); }
        self.cull.validate_source_table_length(self.gpu_section_src.len());
        let sources = &mut self.gpu_section_src;
        let incremental = self.section_mesh_rows_valid && section_incremental_enabled();
        if self.cull.clear_retired_sections(|span| {
            sources[span.base..span.base + span.count].fill(GpuSectionSrc {
                mesh: 0, index_begin: 0, index_count: 0, variant: 0 });
        }) && !incremental { self.gpu_section_refresh.invalidate(); }

        let pool_generation = self.pool.generation();
        let validity = self.gpu_section_refresh;
        if incremental && !validity.needs_refresh(pool_generation) {
            self.refresh_cull_sections_incremental();
            return;
        }
        let refreshed = validity.run_if_needed(pool_generation, || {
            if self.gpu_section_src.is_empty() {
                return;
            }
            let mut stale = 0u32;
            let resolved: Vec<cull::SectionGpu> = self
                .gpu_section_src
                .iter()
                .map(|s| {
                    let r = self.resolve_section(s);
                    // A non-empty section that resolves to 0 indices => its mesh handle is gone.
                    if s.index_count != 0 && r.index_count == 0 {
                        stale += 1;
                    }
                    r
                })
                .collect();
            if stale != self.gpu_dbg_stale {
                eprintln!(
                    "[wgr] refresh_cull_sections: {}/{} sections have a STALE/destroyed mesh handle \
                     (resolve -> 0 indices); those draw nothing",
                    stale,
                    self.gpu_section_src.len(),
                );
                self.gpu_dbg_stale = stale;
            }
            self.cull.set_sections(&resolved);
            // PERF-SECTION-INCREMENTAL: the reverse index the next frames refresh through.
            self.section_mesh_rows.clear();
            for (row, s) in self.gpu_section_src.iter().enumerate() {
                if s.mesh != 0 {
                    self.section_mesh_rows.entry(s.mesh).or_default().push(row as u32);
                }
            }
            self.section_mesh_rows_valid = true;
            self.section_dirty_meshes.clear();
            self.section_dirty_rows.clear();
            // LOD-STREAM: rows naming an evicted mesh step to a coarser resident level.
            if !self.evicted_meshes.is_empty() || self.lod_residency_flags_set {
                let evicted = &self.evicted_meshes;
                let sources = &self.gpu_section_src;
                self.cull.apply_lod_residency(|s| sources.get(s).is_some_and(|src| evicted.contains(&src.mesh)));
                self.lod_residency_flags_set = !evicted.is_empty();
            }
        });
        // Callback completion only: panic/allocation failure leaves the original live
        // dirty state (or different pool generation) intact for the next attempt.
        self.gpu_section_refresh = refreshed;
    }

    // Register a GPU-driven model from the FFI descriptors (docs/gpu-culling-and-depth-plan.md
    // Stage 3b-3). Resolves each section's mesh handle to its shared-pool base_vertex/first_index
    // and each material's texture handle to a bindless slot, then appends to the retained tables.
    // A section whose mesh handle is unknown draws nothing (index_count = 0), keeping the
    // section/material/LOD arrays parallel. Returns the model id.
    pub fn register_model(
        &mut self,
        device: &wgpu::Device,
        queue: &wgpu::Queue,
        bounding_sphere: f32,
        lods: &[WgrModelLod],
        sections: &[WgrModelSection],
        materials: &[WgrModelMaterial],
        textures: &mut SharedTextures,
        name: Option<&str>,
    ) -> u32 {
        let gpu_lods: Vec<cull::LodGpu> = lods
            .iter()
            .map(|l| cull::LodGpu {
                resolution: l.resolution,
                section_base: l.section_base,
                section_count: l.section_count,
                is_decal: l.is_decal,
            })
            .collect();
        let debug = std::env::var_os("WGR_GPU_DEBUG").is_some();
        let srcs: Vec<GpuSectionSrc> = sections
            .iter()
            .map(|s| GpuSectionSrc {
                mesh: s.mesh,
                index_begin: s.index_begin,
                index_count: s.index_count,
                variant: s.variant,
            })
            .collect();
        // Validate + optionally dump the registration-time resolution (diagnostics only; the
        // authoritative resolution runs after structural changes in refresh_cull_sections).
        for (k, s) in srcs.iter().enumerate() {
            let key: MeshKey = KeyData::from_ffi(s.mesh).into();
            match self.meshes.get(key) {
                Some(mesh) => {
                    let end = s.index_begin.saturating_add(s.index_count);
                    if end > mesh.index_count {
                        eprintln!(
                            "[wgr] SECTION OVERFLOW sec {k}: mesh {:#x} index_count={} but \
                             section wants [{}, {}) (vbase={} ibase={} vert_count={})",
                            s.mesh,
                            mesh.index_count,
                            s.index_begin,
                            end,
                            mesh.alloc.vbase,
                            mesh.alloc.ibase,
                            mesh.vert_count,
                        );
                    }
                    if debug && k < 8 {
                        eprintln!(
                            "[wgr] sec {k}: mesh {:#x} vbase={} first_index={} idx_count={} \
                             variant={} | mesh vert_count={} index_count={} local_begin={}",
                            s.mesh,
                            mesh.alloc.vbase,
                            mesh.alloc.ibase + s.index_begin,
                            s.index_count,
                            s.variant,
                            mesh.vert_count,
                            mesh.index_count,
                            s.index_begin,
                        );
                    }
                }
                None => eprintln!("[wgr] section mesh {:#x} NOT FOUND (draws nothing)", s.mesh),
            }
        }
        let gpu_sections: Vec<cull::SectionGpu> =
            srcs.iter().map(|s| self.resolve_section(s)).collect();
        // RFG-188: a crown (Enfusion tree crown, far_normals bit 13) is the only cutout whose back
        // faces show; the first one switches the cutout variant to its double-sided twins.
        let crowns = materials.iter().filter(|m| m.far_normals & 0x2000 != 0).count() as u32;
        if crowns != 0 {
            if self.crown_sections == 0 && self.gpu_pipeline_cutout.is_some() {
                self.queued_log.push(format!(
                    "[wgr] RFG-188: first crown sections ({crowns}, model={}): cutouts now drawn double-sided",
                    name.unwrap_or("(unnamed)")));
            }
            self.crown_sections = self.crown_sections.saturating_add(crowns);
        }
        // Invalidate before append, including any exceptional partial mutation. Incremental
        // (PERF-SECTION-INCREMENTAL): the rows below are resolved right here, so only they are
        // recorded -- a full refresh of every section in the world per registered model was
        // 10-230 ms of the render thread while streaming.
        let incremental = self.section_mesh_rows_valid && section_incremental_enabled();
        if !incremental {
            self.gpu_section_refresh.invalidate();
        }

        // `materials` is parallel to `sections` (one material per section), so the
        // section's flags word rides across here in WgrModelSection::flags.
        // WgrModelMaterial carries the independent texture/scalar payload.
        // zip() stops at the shorter of the two, which is the same defensive length rule
        // the section/material pairing already relies on.
        const NATIVE_PBR: u32 = 64;
        const NATIVE_PBR_SRGB: u32 = 256;
        let mut srgb_admission = (0usize, 0usize);
        let mut global_overlay_admission = (0usize, 0usize);
        let gpu_materials: Vec<cull::SectionMaterialGpu> = materials
            .iter()
            .zip(sections.iter())
            .map(|(m, s)| {
                let mut flags = s.flags & !SI_IMPOSTOR_SECTION_FLAG;
                let mut srgb_bcr_slots = [0; 4];
                if flags & NATIVE_PBR_SRGB != 0 && flags & NATIVE_PBR != 0 {
                    srgb_admission.0 += 1;
                    let handles = [m.texture_id, m.layer_texture_id[0], m.layer_texture_id[1], m.layer_texture_id[2]];
                    let mut complete = true;
                    for (i, handle) in handles.into_iter().enumerate() {
                        if i != 0 && handle == 0 { continue; }
                        match textures.srgb_slot(handle) {
                            Some(slot) => srgb_bcr_slots[i] = slot,
                            None => complete = false,
                        }
                    }
                    if complete {
                        srgb_admission.1 += 1;
                    } else {
                        flags &= !NATIVE_PBR_SRGB;
                        srgb_bcr_slots = [0; 4];
                    }
                } else { flags &= !NATIVE_PBR_SRGB; }
                // RFG-118: a production GlobalMCR (mode bit 0) rides the same lane with w = 3 +
                // (multiply 1, uv1 2); the linear preview keeps w = 1.
                let global_overlay = if m.global_overlay_mode & 1 != 0 {
                    cull::global_mcr_parameters(textures.texture_slot(m.global_overlay_texture_id),
                        m.global_overlay_mode, m.global_overlay_black, m.global_overlay_white)
                } else {
                    cull::global_overlay_parameters(
                        textures.texture_slot(m.global_overlay_texture_id), flags,
                        m.native_pbr_scales[3], m.global_overlay_black, m.global_overlay_white)
                };
                if m.global_overlay_texture_id != 0 {
                    global_overlay_admission.0 += 1;
                    if global_overlay[3] > 0.5 { global_overlay_admission.1 += 1; }
                }
                cull::SectionMaterialGpu {
                    emissive: m.emissive,
                    ambient: m.ambient,
                    diffuse: m.diffuse,
                    specular: m.specular,
                    texture_slot: textures.texture_slot(m.texture_id),
                    sampler: m.sampler,
                    alpha_ref: m.alpha_ref,
                    specular_slot: textures.texture_slot(m.specular_texture_id),
                    normal_slot: textures.texture_slot(m.normal_texture_id),
                    mask_slot: textures.texture_slot(m.mask_texture_id),
                    layer_slot: [
                        textures.texture_slot(m.layer_texture_id[0]),
                        textures.texture_slot(m.layer_texture_id[1]),
                        textures.texture_slot(m.layer_texture_id[2]),
                    ],
                    flags,
                    layer_normal_slot: [
                        textures.texture_slot(m.layer_normal_texture_id[0]),
                        textures.texture_slot(m.layer_normal_texture_id[1]),
                        textures.texture_slot(m.layer_normal_texture_id[2]),
                    ],
                    _pad_layer: [0; 3],
                    layer_uv: m.layer_uv,
                    layer_colour: m.layer_colour,
                    normal_power: m.normal_power,
                    far_normals: m.far_normals,
                    _pad_np: [0; 2],
                    crown_ao_p0: m.crown_ao_p0,
                    crown_ao_p1: m.crown_ao_p1,
                    native_pbr_scales: m.native_pbr_scales,
                    srgb_bcr_slots,
                    global_normal_uv: m.global_normal_uv,
                    detail_normal_strength: m.detail_normal_strength,
                    global_overlay,
                    ofp_pbr: [m.ofp_pbr[0], m.ofp_pbr[1], 0, 0],
                    layer_mask: std::array::from_fn(|i| {
                        let slot = textures.texture_slot(m.layer_mask_texture_id[i]);
                        debug_assert!(slot < 0x8000_0000);
                        let params = m.layer_mask_params[i];
                        let packed = slot | if params[3] == 1.0 { 0x8000_0000 } else { 0 };
                        [f32::from_bits(packed), params[0], params[1], params[2]]
                    }),
                }
            })
            .collect();
        if srgb_admission.0 != 0 {
            self.queued_log.push(format!(
                "[wgr] native PBR sRGB views: model={} admittedSections={}/{}",
                name.unwrap_or("(unnamed)"), srgb_admission.1, srgb_admission.0));
        }
        if global_overlay_admission.0 != 0 {
            self.queued_log.push(format!(
                "[wgr] native global overlay bindings: model={} admittedSections={}/{}",
                name.unwrap_or("(unnamed)"), global_overlay_admission.1, global_overlay_admission.0));
        }
        // Source allocation precedes the coherent three-table commit; IDs remain append-only.
        self.gpu_section_src.reserve(srcs.len());
        let previous_source_len = self.gpu_section_src.len();
        let previous_lod_len = self.cull.lod_reuse_length();
        self.cull.validate_source_table_length(self.gpu_section_src.len());
        let (model, span) = self.cull
            .register_model_span(bounding_sphere, &gpu_lods, &gpu_sections, &gpu_materials);
        section_span_pool::write_span(&mut self.gpu_section_src, span, &srcs);
        if incremental {
            for (i, s) in srcs.iter().enumerate() {
                let row = (span.base + i) as u32;
                self.section_mesh_rows.entry(s.mesh).or_default().push(row);
                self.section_dirty_rows.push(row);
            }
        }
        // Positive proof is queued only AFTER all three arrays and immutable birth IDs commit.
        if let Some(line) = self.cull.note_committed_section_reuse(model, span, previous_source_len) {
            self.queued_log.push(line);
        }
        if let Some(line) = self.cull.note_committed_lod_reuse(model, previous_lod_len) {
            self.queued_log.push(line);
        }
        self.bake_model_sky_visibility(device, queue, model, lods, sections, name);
        if lod_census_enabled() {
            if let Ok(mut names) = lod_census_names().lock() {
                names.insert(model, name.unwrap_or("(unnamed)").to_owned());
            }
        }
        model
    }

    // Bake this model's sky-visibility volume (docs/interior-sky-visibility-plan.md §3c) from its
    // LOD 0 geometry, straight out of the geometry pool.
    //
    // LOD 0 only: it is the silhouette the player stands inside, and a coarser LOD would bake a
    // building whose walls are in slightly the wrong place — the one error this whole approach
    // exists to avoid.
    //
    // §3d's requirements (content-hashed disk cache, background scheduling, a reach = 1 fallback
    // while a volume is missing) are NOT met yet, which is exactly why this is gated off by
    // default: a synchronous bake of a whole model library at load time is the load stall §3d
    // warns about.
    fn bake_model_sky_visibility(
        &mut self,
        device: &wgpu::Device,
        queue: &wgpu::Queue,
        model: u32,
        lods: &[WgrModelLod],
        sections: &[WgrModelSection],
        name: Option<&str>,
    ) {
        if !self.sky_bake_enabled {
            return;
        }
        let Some(lod0) = lods.first() else {
            return;
        };
        let (mut lo, mut hi) = ([f32::MAX; 3], [f32::MIN; 3]);
        let mut ranges: Vec<sky_bake::PoolRange> = Vec::new();
        for i in 0..lod0.section_count {
            let Some(sec) = sections.get((lod0.section_base + i) as usize) else {
                continue;
            };
            let key: MeshKey = KeyData::from_ffi(sec.mesh).into();
            let Some(mesh) = self.meshes.get(key) else {
                continue;
            };
            for a in 0..3 {
                lo[a] = lo[a].min(mesh.aabb_min[a]);
                hi[a] = hi[a].max(mesh.aabb_max[a]);
            }
            ranges.push((
                mesh.alloc.ibase + sec.index_begin,
                sec.index_count,
                mesh.alloc.vbase as i32,
            ));
        }
        if ranges.is_empty() || lo[0] > hi[0] {
            return;
        }
        // A volume whose every voxel sees the sky is identical to no volume, and a
        // bush or roadside rock has no interior a 16k-voxel bake can discover — but it
        // costs exactly as much as a church. Models below this bounding-box volume are
        // not baked (they read as fully open sky, which is what their surfaces see).
        // WGR_SKY_BAKE_MIN_VOLUME_M3 overrides; 0 restores bake-everything.
        static MIN_VOLUME_M3: std::sync::OnceLock<f32> = std::sync::OnceLock::new();
        let min_volume = *MIN_VOLUME_M3.get_or_init(|| {
            std::env::var("WGR_SKY_BAKE_MIN_VOLUME_M3")
                .ok()
                .and_then(|v| v.parse().ok())
                .unwrap_or(4.0)
        });
        let volume = (hi[0] - lo[0]) * (hi[1] - lo[1]) * (hi[2] - lo[2]);
        if volume < min_volume {
            return;
        }
        // Derived-data cache (roadmap Phase 6): the bake is deterministic in the model
        // geometry, so a volume computed once is a volume forever. Keyed by the model
        // NAME plus its lod0 bounding box (the box moves whenever the geometry the bake
        // sees moves, which is the practical invalidation for repacked content) and a
        // format version. WGR_SKY_BAKE_CACHE=0 disables both read and write.
        let cache_path = name.and_then(|n| sky_bake_cache_path(n, &lo, &hi));
        if let Some(path) = cache_path.as_deref() {
            if let Some((vis, bmin, bmax)) = sky_bake_cache_read(path) {
                self.finish_sky_bake(model, vis, bmin, bmax);
                return;
            }
        }
        let bake = self
            .sky_bake
            .get_or_insert_with(|| sky_bake::SkyBake::new(device, BAKED_VERT_SIZE));
        let dirs = sky_bake::hemisphere_directions();
        let settings = sky_bake::BakeSettings::default();
        let Some(pending) = bake.bake_begin(
            device,
            queue,
            sky_bake::BakeSource::Pool {
                vbuf: self.pool.vbuf(),
                ibuf: self.pool.ibuf(),
                ranges: &ranges,
                bbox_min: lo,
                bbox_max: hi,
            },
            &dirs,
            &settings,
        ) else {
            return;
        };
        // Registration does NOT wait for the GPU round-trip (that wait was 61% of the
        // whole cold-model admission cost). collect_sky_bakes() picks the result up.
        self.sky_bakes_pending.push((model, pending, cache_path));
    }

    // Drain completed sky bakes. Called once per frame after submit; the map callbacks
    // fire during device polls/submissions, so results typically land 1-2 frames after
    // the registration that started them.
    pub fn collect_sky_bakes(&mut self, device: &wgpu::Device) {
        if self.sky_bakes_pending.is_empty() {
            return;
        }
        let _ = device.poll(wgpu::PollType::Poll);
        let mut i = 0;
        while i < self.sky_bakes_pending.len() {
            let (model, pending, _) = &self.sky_bakes_pending[i];
            let model = *model;
            match pending.try_take() {
                None => {
                    i += 1;
                    continue;
                }
                Some(None) => {
                    self.sky_bakes_pending.swap_remove(i);
                }
                Some(Some((vis, bmin, bmax))) => {
                    let (_, _, cache_path) = self.sky_bakes_pending.swap_remove(i);
                    if let Some(path) = cache_path.as_deref() {
                        sky_bake_cache_write(path, &vis, &bmin, &bmax);
                    }
                    self.finish_sky_bake(model, vis, bmin, bmax);
                }
            }
        }
    }

    fn finish_sky_bake(&mut self, model: u32, vis: Vec<[f32; 4]>, bmin: [f32; 3], bmax: [f32; 3]) {
        let dims = sky_bake::BakeSettings::default().dims;
        if vis.len() != (dims[0] * dims[1] * dims[2]) as usize { return; }
        let previous_bytes = self.sky_volumes.get(&model).map_or(0, |old| (old.0.len() * 16) as u64);
        // Report the first few, because a bake that silently produces an all-open volume is
        // indistinguishable from a working one downstream — the same failure mode the per-frame
        // map's coverage check exists for. `enclosed` is the fraction of voxels that see less
        // than half the sky; a building with any interior must have some.
        let enclosed = vis.iter().filter(|v| v[3] < 0.5).count() as f32 / vis.len() as f32;
        // RFG-084: the gate. An open volume is one the shader would read as "no volume" --
        // every voxel sees the sky -- so dropping it changes nothing on screen and saves its
        // 256 KB. The floor and the budget are both overridable, and the decision is counted
        // so the summary line below can say what was kept.
        //   WGR_SKY_BAKE_MIN_ENCLOSED   fraction of voxels seeing < half the sky (default 0.02)
        //   WGR_SKY_VOLUME_MB           byte budget for all kept volumes (default 256)
        let min_enclosed = self.sky_gate_min_enclosed;
        let budget_bytes = self.sky_gate_budget_bytes;
        let bytes = (vis.len() * 16) as u64;
        let verdict = if enclosed < min_enclosed {
            self.sky_bakes_dropped_open += 1;
            false
        } else if self.sky_bake_bytes - previous_bytes + bytes > budget_bytes {
            self.sky_bakes_dropped_budget += 1;
            false
        } else {
            self.sky_bakes_kept += 1;
            self.sky_bake_bytes = self.sky_bake_bytes - previous_bytes + bytes;
            true
        };
        let decided = self.sky_bakes_kept + self.sky_bakes_dropped_open + self.sky_bakes_dropped_budget;
        if decided % 500 == 0 || (self.sky_bakes_dropped_budget == 1 && !verdict) {
            self.queued_log.push(format!(
                "[wgr] sky bake gate: {} kept ({:.1} MB), {} dropped as open (< {:.0}% enclosed), {} dropped over the {} MB budget",
                self.sky_bakes_kept,
                self.sky_bake_bytes as f64 / 1048576.0,
                self.sky_bakes_dropped_open,
                min_enclosed * 100.0,
                self.sky_bakes_dropped_budget,
                budget_bytes / 1_048_576,
            ));
        }
        if !verdict {
            return;
        }
        if self.sky_volumes.len() < 8 {
            let mean = vis.iter().map(|v| v[3]).sum::<f32>() / vis.len() as f32;
            // Queued rather than printed: Gfx3d has no log sink, and eprintln! never reaches
            // --log-file, so a diagnostic written that way is missing exactly when it is read.
            self.queued_log.push(format!(
                    "[wgr] sky bake model {model}: {} voxels, mean vis {mean:.3}, {:.1}% enclosed,                      bbox {:.1}x{:.1}x{:.1} m",
                    vis.len(),
                    enclosed * 100.0,
                    bmax[0] - bmin[0],
                    bmax[1] - bmin[1],
                    bmax[2] - bmin[2],
            ));
        }
        let offset = if let Some(old) = self.sky_volumes.get(&model) {
            if old.0.len() != vis.len() { return; }
            old.3
        } else if let Some(offset) = self.sky_volume_free.pop() {
            offset
        } else {
            let offset = self.sky_volume_voxels;
            self.sky_volume_voxels += vis.len();
            offset
        };
        self.sky_volumes.insert(model, (vis, bmin, bmax, offset));
        self.sky_volume_uploads.push(model);
        self.sky_volumes_dirty = true;
    }

    /// CLUSTER-LOD: attach a registered model's cluster DAG (see cluster_lod.rs). Returns the
    /// clusters accepted (0 = the model keeps drawing its ordinary LOD 0).
    pub fn set_model_clusters(&mut self, model: u32, clusters: &[crate::ffi::WgrModelCluster]) -> u32 {
        let accepted = self.cull.set_model_clusters(model, clusters);
        if accepted == 0 && cluster_lod::enabled() && !clusters.is_empty() {
            self.queued_log.push(format!("[wgr] CLUSTER-LOD refused for model {model} ({} clusters)", clusters.len()));
        }
        accepted
    }

    pub fn retire_model(&mut self, model: u32) {
        // Retired rows are zeroed in both tables by clear_retired_sections; no other row moves.
        if !(self.section_mesh_rows_valid && section_incremental_enabled() && self.cull.section_reuse_active()) {
            self.gpu_section_refresh.invalidate();
        }
        self.cull.retire_model(model);
        // A completed readback of a dead model must not consume its slot again.
        self.sky_bakes_pending.retain(|(id, _, _)| *id != model);
        if let Some((vis, _, _, offset)) = self.sky_volumes.remove(&model) {
            self.sky_bake_bytes -= (vis.len() * 16) as u64;
            self.sky_volume_free.push(offset);
            self.sky_volume_uploads.push(model); // zero old metadata before drawing
            self.sky_volumes_dirty = true;
        }
    }

    pub fn register_crown_centres(&mut self, centres: &[[f32; 4]]) -> u32 {
        self.cull.register_crown_centres(centres)
    }

    pub fn instance_add(&mut self, inst: &WgrInstance) -> u32 {
        self.si_note_instance(inst.model, inst.flags);
        self.cull.instance_add(instance_to_gpu(inst))
    }

    // FAR-FOREST-SI: the instance flags are where the renderer learns a model is a plant (C++ classifies
    // by MapType): a model is queued for its impostor the first time a tree, bush or forest-tree instance
    // names it. A FOREST-PROXY block (an empty LOD 0) is refused at bake time.
    fn si_note_instance(&mut self, model: u32, flags: u32) {
        if self.si_baker.is_none() {
            return;
        }
        // WgrInstanceFlags (wgpu_renderer.hpp): CANOPY_BUSH 1, CANOPY_TREE 2, CANOPY_FOREST 4, FOREST_NEAR 512.
        // Trees and forest trees; bushes only with WGR_SI_BUSHES=1 (a far bush is a few pixels, and the
        // atlas budget goes to the trees that make the far forest).
        static BUSHES: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
        let bushes = *BUSHES.get_or_init(|| std::env::var("WGR_SI_BUSHES").as_deref().map(str::trim) == Ok("1"));
        let forest_tree = flags & 512 != 0;
        if !forest_tree && flags & 2 == 0 && !(bushes && flags & 1 != 0) {
            return;
        }
        let state = self.si_state.entry(model).or_insert(0);
        if *state == 0 {
            *state = 1;
            // the far forest's own trees first: they replace the voxel volume
            if forest_tree {
                self.si_queue.insert(0, (model, 0));
            } else {
                self.si_queue.push((model, 0));
            }
        }
    }

    /// WGR_SI_BC disk cache: write the species whose encoded blocks have arrived (the file write is
    /// off the render thread).
    fn si_cache_poll(&mut self, device: &wgpu::Device) {
        if self.si_cache_pending.is_empty() {
            return;
        }
        let _ = device.poll(wgpu::PollType::Poll);
        let pending = std::mem::take(&mut self.si_cache_pending);
        for p in pending {
            let n = p.done.load(std::sync::atomic::Ordering::Acquire);
            if n < 4 {
                self.si_cache_pending.push(p);
                continue;
            }
            if n != 4 {
                continue; // a failed map: no cache file for this species
            }
            let lv = si_bc::BcLevels::of(&p.info);
            let data: Vec<Vec<u8>> =
                p.bufs.iter().map(|b| b.slice(..).get_mapped_range().map(|r| r.to_vec()).unwrap_or_default()).collect();
            if data.iter().any(|d| d.len() < lv.total_blocks as usize * 16) {
                continue;
            }
            let (key, info) = (p.key, p.info);
            std::thread::spawn(move || {
                let file = si_bc::cache_encode(key, &info, &lv, [&data[0], &data[1], &data[2], &data[3]]);
                if let Some(path) = si_bc::cache_path(key) {
                    if let Some(dir) = path.parent() {
                        let _ = std::fs::create_dir_all(dir);
                    }
                    let tmp = path.with_extension("tmp");
                    if std::fs::write(&tmp, &file).is_ok() {
                        let _ = std::fs::rename(&tmp, &path);
                    }
                }
            });
        }
    }

    /// FAR-FOREST-SI: bake the impostors whose inputs are ready, a few per frame. Call after the
    /// bindless array is current for this frame (the bake samples through it); true when a new atlas
    /// entered the array, which the caller must then rebuild. A model is ready when its finest
    /// resident LOD's geometry is in the pool and every texture it names is resident (an empty slot
    /// reads the white fallback, and a bake of that is a white tree for the session).
    pub fn process_si_impostor_bakes(
        &mut self,
        device: &wgpu::Device,
        queue: &wgpu::Queue,
        textures: &mut SharedTextures,
    ) -> bool {
        if self.si_baker.is_none() {
            return false;
        }
        self.si_cache_poll(device);
        let baker = self.si_baker.as_ref().expect("checked above");
        if self.si_queue.is_empty() {
            return false;
        }
        let settings = *baker.settings();
        const BAKED: usize = 0;
        const NO_FOLIAGE: usize = 1;
        const BUDGET: usize = 2;
        const GAVE_UP: usize = 3;
        const NO_GEOMETRY: usize = 4;
        // Thirty seconds at 60 fps of a texture or a level that never becomes resident is one that is
        // not coming; the model keeps its meshes.
        const MAX_WAIT_FRAMES: u32 = 1800;
        struct Job {
            model: u32,
            ranges: Vec<si_impostor::BakeRange>,
            info: si_impostor::SiInfo,
            from_level: u32,
            // the disk-cache key (None = not cacheable) and the cached file when there is one
            key: Option<u64>,
            cached: Option<Vec<u8>>,
        }
        let use_cache = baker.bc_on() && !si_impostor::rt_bake_wanted();
        let mut bake_jobs = 0u32;
        let mut jobs: Vec<Job> = Vec::new();
        let mut refused: Vec<(u32, usize)> = Vec::new();
        let mut keep: Vec<(u32, u32)> = Vec::new();
        let mut planned = self.si_bytes;
        for (model, waited) in std::mem::take(&mut self.si_queue) {
            if bake_jobs >= settings.per_frame || jobs.len() >= 12 {
                keep.push((model, waited));
                continue;
            }
            let Some(m) = self.cull.model_row(model) else {
                refused.push((model, NO_GEOMETRY));
                continue;
            };
            let Some(lod0) = self.cull.lod_row(m.lod_base) else {
                refused.push((model, NO_GEOMETRY));
                continue;
            };
            if m.lod_count == 0 || lod0.section_count == 0 {
                // a FOREST-PROXY block (its trees are their own instances) or an empty model
                refused.push((model, NO_GEOMETRY));
                continue;
            }
            // the finest drawable level whose geometry is resident (LOD-STREAM evicts far trees' LOD 0)
            let mut level_rows = None;
            for level in 0..m.lod_count {
                let Some(lod) = self.cull.lod_row(m.lod_base + level) else { break };
                if lod.is_decal & 1 != 0 || lod.section_count == 0 {
                    continue;
                }
                if lod.is_decal & 2 == 0 {
                    level_rows = Some(lod);
                    break;
                }
            }
            let Some(lod) = level_rows else {
                if waited + 1 > MAX_WAIT_FRAMES {
                    refused.push((model, GAVE_UP));
                } else {
                    keep.push((model, waited + 1));
                }
                continue;
            };
            let mut ranges = Vec::new();
            let mut ready = true;
            let mut foliage = false;
            let mut skey = si_bc::mix(0x5349_4243, u64::from(si_impostor::BC_CACHE_VERSION));
            let mut key_ok = use_cache;
            let (mut lo, mut hi, mut reach) = ([f32::MAX; 3], [f32::MIN; 3], 0.0f32);
            for gsec in lod.section_base..lod.section_base + lod.section_count {
                let (Some(sec), Some(mat), Some(src)) =
                    (self.cull.section_row(gsec), self.cull.section_material_row(gsec), self.gpu_section_src.get(gsec as usize))
                else {
                    ready = false;
                    break;
                };
                let key: MeshKey = KeyData::from_ffi(src.mesh).into();
                let Some(mesh) = self.meshes.get(key) else {
                    ready = false;
                    break;
                };
                if mesh.vert_count == 0 || (mat.texture_slot != 0 && !textures.slot_bound(mat.texture_slot)) {
                    ready = false;
                    break;
                }
                // SECTION_GROVE_TWIG | SECTION_GROVE_LEAF: Grove's twig cards and opaque leaf pieces
                let tex_content = if mat.texture_slot != 0 { textures.slot_content(mat.texture_slot) } else { 1 };
                key_ok &= tex_content != 0 && mesh.si_key != 0;
                for w in [
                    mesh.si_key,
                    tex_content,
                    u64::from(sec.index_count),
                    u64::from(mat.sampler),
                    u64::from(mat.alpha_ref.to_bits()),
                    u64::from(mat.flags),
                    u64::from(mat.layer_uv[0][0].to_bits()),
                    u64::from(mat.layer_uv[0][1].to_bits()),
                    u64::from(mat.layer_uv[0][2].to_bits()),
                    u64::from(mat.layer_uv[0][3].to_bits()),
                    u64::from(mat.layer_colour[0][0].to_bits()),
                    u64::from(mat.layer_colour[0][1].to_bits()),
                    u64::from(mat.layer_colour[0][2].to_bits()),
                    u64::from(mat.layer_colour[0][3].to_bits()),
                ] {
                    skey = si_bc::mix(skey, w);
                }
                foliage |= mat.alpha_ref > 0.0 || mat.flags & (4096 | 16_777_216) != 0;
                for a in 0..3 {
                    lo[a] = lo[a].min(mesh.aabb_min[a]);
                    hi[a] = hi[a].max(mesh.aabb_max[a]);
                }
                reach = reach.max(mesh.reach_xz);
                ranges.push(si_impostor::BakeRange {
                    first_index: sec.first_index,
                    index_count: sec.index_count,
                    base_vertex: sec.base_vertex as i32,
                    texture_slot: mat.texture_slot,
                    sampler: mat.sampler,
                    alpha_ref: mat.alpha_ref,
                    flags: mat.flags,
                    uv0: mat.layer_uv[0],
                    colour0: mat.layer_colour[0],
                });
            }
            if !ready || lo[0] > hi[0] {
                if waited + 1 > MAX_WAIT_FRAMES {
                    refused.push((model, GAVE_UP));
                } else {
                    keep.push((model, waited + 1));
                }
                continue;
            }
            if !foliage {
                refused.push((model, NO_FOLIAGE));
                continue;
            }
            let info = si_impostor::SiInfo::layout(&settings, lo, hi, reach);
            if info.radius > 40.0 {
                // a merged forest patch, not a plant
                refused.push((model, NO_GEOMETRY));
                continue;
            }
            let bytes = baker.bytes_of(&info);
            if planned + bytes > settings.budget_bytes {
                refused.push((model, BUDGET));
                continue;
            }
            planned += bytes;
            let mut key = key_ok.then_some(skey);
            if let Some(k) = key.as_mut() {
                for v in [
                    u64::from(settings.frames),
                    u64::from(settings.texel.to_bits()),
                    u64::from(settings.max_res),
                    u64::from(settings.ss),
                    u64::from(settings.ao_rays),
                    u64::from(settings.ao_range.to_bits()),
                    u64::from(settings.vis_rays),
                    u64::from(cutout_mip_alpha().to_bits()),
                ] {
                    *k = si_bc::mix(*k, v);
                }
                for v in lo.iter().chain(hi.iter()).chain([reach].iter()) {
                    *k = si_bc::mix(*k, u64::from(v.to_bits()));
                }
            }
            let cached = key.and_then(si_bc::cache_path).and_then(|p| std::fs::read(p).ok());
            if cached.is_none() {
                bake_jobs += 1;
            }
            jobs.push(Job { model, ranges, info, from_level: m.lod_count - 1, key, cached });
        }
        self.si_queue = keep;
        for (model, why) in refused {
            self.si_state.insert(model, 3);
            self.si_counts[why] += 1;
        }
        let mut adopted = false;
        if !jobs.is_empty() && self.si_quad == 0 {
            // the unit quad every impostor section draws: corners at +-1, both windings (the colour
            // pass keeps the face turned towards it, whatever the pipeline's cull mode)
            let corner = |x: f32, y: f32| WgrMeshVertex {
                pos: glam::Vec3::new(x, y, 0.0),
                norm: glam::Vec3::new(0.0, 0.0, 1.0),
                uv: glam::Vec2::new(x * 0.5 + 0.5, 0.5 - y * 0.5),
                conform: 0,
                tangent: glam::Vec3::ZERO,
                binormal: glam::Vec3::ZERO,
                uv1: glam::Vec2::new(x * 0.5 + 0.5, 0.5 - y * 0.5),
            };
            let verts = [corner(-1.0, -1.0), corner(1.0, -1.0), corner(1.0, 1.0), corner(-1.0, 1.0)];
            let indices = [0u32, 1, 2, 0, 2, 3, 0, 2, 1, 0, 3, 2];
            self.si_quad = self.mesh_create(device, queue, &verts, &indices);
        }
        // HW-RT impostor bake (WGR_SI_RT=1): the compute twin of the bindless array the any-hit test samples.
        let rt_tex = if si_impostor::rt_bake_wanted() {
            let (l, b, _) = textures.rt_compute_bind(device);
            Some((l.clone(), b.clone()))
        } else {
            None
        };
        for job in jobs {
            let t0 = std::time::Instant::now();
            let model_tlas = if rt_tex.is_some() { self.rt_model_tlas(device, queue, job.model) } else { None };
            let si_rt = match (&model_tlas, &rt_tex) {
                (Some(m), Some((l, b))) => Some(si_impostor::SiRt {
                    tlas: &m.tlas,
                    geoms: &m.geoms,
                    pool_v: self.pool.vbuf(),
                    pool_i: self.pool.ibuf(),
                    tex_layout: l,
                    tex_bind: b,
                }),
                _ => None,
            };
            let baker = self.si_baker.as_ref().expect("checked above");
            let warm = match (&job.cached, job.key) {
                (Some(file), Some(key)) => baker.from_cache(device, queue, job.info, key, file),
                _ => None,
            };
            let was_hit = warm.is_some();
            let atlas = match warm {
                Some(a) => a,
                None => baker.bake(
                    device,
                    queue,
                    textures.bindless_bind(),
                    textures.sampler_array_bind(),
                    self.pool.vbuf(),
                    self.pool.ibuf(),
                    &job.ranges,
                    job.info,
                    si_rt.as_ref(),
                    job.key.is_some(),
                ),
            };
            self.si_cache_stats[if was_hit { 0 } else { 2 }] += 1.0;
            self.si_cache_stats[if was_hit { 1 } else { 3 }] += t0.elapsed().as_secs_f64() * 1e3;
            if rt_tex.is_some() {
                eprintln!(
                    "[wgr] HW-RT impostor bake: model {} {} ({} BLAS tris)",
                    job.model,
                    if si_rt.is_some() { "traced" } else { "voxel march (no BLAS)" },
                    model_tlas.as_ref().map_or(0, |m| m.tris)
                );
            }
            let slots: Vec<u32> = atlas.views.iter().map(|v| textures.adopt_view(v.clone())).collect();
            // WGR_SI_MARCH_BOUNDS: the per-frame bounds table of the depth + coverage atlas (0 = the full march)
            let bounds_slot = baker.bounds_view(device, queue, &atlas).map_or(0, |v| textures.adopt_view(v));
            if slots.contains(&0) || self.si_quad == 0 {
                // the bindless array is full: the mesh stays
                self.si_state.insert(job.model, 3);
                self.si_counts[BUDGET] += 1;
                continue;
            }
            adopted = true;
            let info = job.info;
            let mut mat = <cull::SectionMaterialGpu as bytemuck::Zeroable>::zeroed();
            mat.texture_slot = slots[0];
            // uncompressed: (normal + depth + coverage, visibility); BC: (normal, visibility, depth + coverage)
            mat.layer_slot = if atlas.bc { [slots[1], slots[3], slots[2]] } else { [slots[1], slots[2], 0] };
            // point<<2 | clampV<<1 | clampU: linear, clamped (si_atlas_uv's inset keeps the filter in a frame)
            mat.sampler = 3;
            mat.alpha_ref = 0.5;
            mat.flags = SI_IMPOSTOR_SECTION_FLAG;
            mat.diffuse = [1.0; 4];
            mat.ambient = [1.0; 4];
            mat.layer_uv = [
                [1.0, 1.0, 0.0, 0.0],
                [info.centre[0], info.centre[1], info.centre[2], info.radius],
                [info.frames as f32, info.res[0] as f32, info.res[1] as f32, info.mips as f32],
                [info.ext[0], info.ext[1], info.square as f32, if atlas.bc { 1.0 } else { 0.0 }],
            ];
            mat.layer_colour = [
                [1.0; 4],
                [info.bmin[0], info.bmin[1], info.bmin[2], 0.0],
                [info.bmax[0], info.bmax[1], info.bmax[2], 0.0],
                [bounds_slot as f32, 0.0, 0.0, 0.0],
            ];
            mat.normal_power = 1.0;
            let src = GpuSectionSrc { mesh: self.si_quad, index_begin: 0, index_count: 12, variant: 1 };
            let resolved = self.resolve_section(&src);
            self.gpu_section_src.push(src);
            let section = self.cull.append_section(resolved, mat);
            self.cull.set_model_impostor(job.model, section, job.from_level);
            self.si_state.insert(job.model, 2);
            self.si_counts[BAKED] += 1;
            let atlas_bytes = if atlas.bc { info.bytes_bc() } else { info.bytes() };
            self.si_bytes += atlas_bytes;
            if self.si_counts[BAKED] <= 6 {
                self.queued_log.push(format!(
                    "[wgr] FAR-FOREST-SI impostor baked: model {} ({} sections, r {:.1} m, frames {}x{} of {}x{} px (square {}), {} mips, {:.1} MB, replaces level {}+) in {:.1} ms",
                    job.model, job.ranges.len(), info.radius, info.frames, info.frames, info.res[0], info.res[1],
                    info.square, info.mips, atlas_bytes as f64 / 1_048_576.0, job.from_level,
                    t0.elapsed().as_secs_f64() * 1e3));
            }
            let mut atlas = atlas;
            if let (Some(bufs), Some(key)) = (atlas.readback.take(), job.key) {
                let done = std::sync::Arc::new(std::sync::atomic::AtomicU32::new(0));
                for b in &bufs {
                    let d = done.clone();
                    b.slice(..).map_async(wgpu::MapMode::Read, move |r| {
                        d.fetch_add(if r.is_ok() { 1 } else { 100 }, std::sync::atomic::Ordering::Release);
                    });
                }
                self.si_cache_pending.push(SiCachePending { key, info: job.info, bufs, done });
            }
            self.si_atlases.push(atlas);
        }
        if self.si_queue.is_empty() && self.si_counts != self.si_counts_logged {
            self.si_counts_logged = self.si_counts;
            let c = self.si_counts;
            self.queued_log.push(format!(
                "[wgr] FAR-FOREST-SI impostors: {} baked ({:.1} MB, {}), refused {} no foliage, {} over budget, {} never resident, {} no plant geometry; load: {} cold bakes {:.0} ms, {} cache hits {:.0} ms",
                c[BAKED], self.si_bytes as f64 / 1_048_576.0, if self.si_baker.as_ref().is_some_and(|b| b.bc_on()) { "BC3/BC5" } else { "Rgba8/Rgba16F" },
                c[NO_FOLIAGE], c[BUDGET], c[GAVE_UP], c[NO_GEOMETRY],
                self.si_cache_stats[2], self.si_cache_stats[3], self.si_cache_stats[0], self.si_cache_stats[1]));
        }
        adopted
    }

    pub fn instance_update(&mut self, slot: u32, inst: &WgrInstance) {
        self.cull.instance_update(slot, instance_to_gpu(inst));
    }

    pub fn instance_remove(&mut self, slot: u32) {
        self.cull.instance_remove(slot);
    }

    /// Read one actual retained row from the owner CPU table. This does not
    /// prepare a frame, upload, scan, or mutate stale-handle accounting.
    pub(crate) fn instance_cpu_lookup(&self, handle: u32) -> (u64, cull::InstanceCpuLookup) {
        self.cull.instance_cpu_lookup(handle)
    }

    pub fn set_dynamic(&mut self, instances: &[WgrInstance]) {
        // Convert explicitly rather than transmuting the slice (keeps the FFI + GPU structs
        // decoupled).
        let gpu: Vec<cull::InstanceGpu> = instances.iter().map(instance_to_gpu).collect();
        self.cull.set_dynamic(&gpu);
    }

    // Upload the retained buffers + this frame's cull params, rebuilding the GPU-driven
    // group-1 bind if a buffer grew. No-op when GPU-driven rendering is off.
    // Store the engine's per-frame cull + LOD inputs (objectsZ / Camera::Left() /
    // Scene::_lodInvWidth / pixel_limit) for the next prepare_cull. Cheap; called once/frame.
    pub fn set_cull_inputs(
        &mut self,
        objects_z: f32,
        lod_scale: f32,
        lod_inv_width: f32,
        pixel_limit: f32,
    ) {
        self.cull_inputs = cull::CullInputs {
            objects_z,
            lod_scale,
            lod_inv_width,
            pixel_limit,
        };
    }

    /// This frame's engine cull + LOD inputs, exactly as last pushed by wgr_set_cull_params.
    ///
    /// Read by the FAR INSTANCE TIER, whose start rule is the COMPLEMENT of the object cull:
    /// it accepts precisely what these four numbers make the object cull drop. Exposed as a
    /// getter rather than passed through a second C ABI call because the C++ side already
    /// pushes them once per frame and a second copy could only ever disagree with this one.
    pub fn cull_inputs(&self) -> cull::CullInputs {
        self.cull_inputs
    }

    /// Drain queued diagnostics (sky bake, staging refusals) for the caller's log sink.
    pub fn take_queued_log(&mut self) -> Vec<String> {
        std::mem::take(&mut self.queued_log)
    }

    // Record one refused per-frame staging upload and queue a log line on the 1st, 10th,
    // 100th ... occurrence. Uses the same queue as the bake diagnostics because Gfx3d has no
    // log sink and `eprintln!` never reaches --log-file — which is exactly where this needs
    // to be visible, since the condition that produces it is only reproducible in a long run.
    fn note_staging_refusal(&mut self, which: &'static str, bytes: u64, draws: usize) {
        let count = self.staging_refusals.entry(which).or_insert(0);
        *count += 1;
        let n = *count;
        if !is_power_of_ten(n) {
            return;
        }
        self.queued_log.push(format!(
            "[wgr] {which} staging upload REFUSED by wgpu ({bytes} B for {draws} draws) \
             — out of GPU memory. Occurrence {n}. The buffer is dropped and rebuilt next \
             frame; this frame's direct-path objects are skipped rather than drawn with \
             stale transforms. WGR_STAGING_STRICT=1 restores the old panic."
        ));
    }

    pub fn set_interior_sky_settings(&mut self, s: SkyVisSettings) {
        self.interior_sky = s;
    }

    pub fn interior_sky_settings(&self) -> &SkyVisSettings {
        &self.interior_sky
    }

    // Whether the map exists and this frame's view was built — the single gate every consumer
    // (cull dispatch, depth pass, camera UBO, shader) reads. False leaves reach = 1 everywhere,
    // which is "no darkening", the correct absence behaviour for an occlusion term.
    pub fn interior_sky_active(&self) -> bool {
        self.interior_sky_view.is_some() && self.interior_sky_target.is_some()
    }

    // REN-GI-002: draw the sun proxy (depth + albedo + normal from the sun over the probe
    // volume's box) with the GPU-driven path, when its view or the retained set changed.
    pub fn render_gi_rsm_pass(
        &self,
        encoder: &mut wgpu::CommandEncoder,
        textures: &SharedTextures,
        timers: &crate::gpu_timers::GpuTimers,
    ) {
        // A diagnostic that can say "did not run", and why: four gates, each of which has
        // silently swallowed this pass once.
        let i = sky_vis::DIRECTION_COUNT;
        let why = if !self.gi.settings.enabled {
            "GI off"
        } else if !self.gi.rsm_refresh.get() {
            "nothing changed (view + instance epoch identical)"
        } else if !self.interior_sky_active() {
            "the interior-sky maps are inactive, so there is no sky cull view to draw from"
        } else if self.shadow_pass_ubo.bind.is_none() {
            "no shadow pass UBO"
        } else if self.gpu_sky_group1.get(i).and_then(|b| b.as_ref()).is_none() {
            "no group-1 bind for the sun view"
        } else if self.cull.sky_out_args(i).is_none() {
            "the sun view has no cull output (sky_view_count too small?)"
        } else {
            ""
        };
        if !why.is_empty() {
            static ONCE: std::sync::atomic::AtomicU32 = std::sync::atomic::AtomicU32::new(0);
            let n = ONCE.fetch_add(1, std::sync::atomic::Ordering::Relaxed);
            if n < 3 || n % 600 == 0 {
                eprintln!("[wgr] GI sun proxy did not draw: {why} (occurrence {})", n + 1);
            }
            return;
        }
        let Some(pass_bind) = self.shadow_pass_ubo.bind.as_ref() else {
            return;
        };
        timers.begin(encoder, crate::gpu_timers::Region::GiRsm);
        // Written out rather than built by a closure: a closure returning an attachment that
        // borrows its argument cannot name the lifetime (the borrow checker refuses it).
        let clear_ops = wgpu::Operations {
            load: wgpu::LoadOp::Clear(wgpu::Color::TRANSPARENT),
            store: wgpu::StoreOp::Store,
        };
        let albedo_at = wgpu::RenderPassColorAttachment {
            view: &self.gi.rsm_albedo_view,
            depth_slice: None,
            resolve_target: None,
            ops: clear_ops,
        };
        let normal_at = wgpu::RenderPassColorAttachment {
            view: &self.gi.rsm_normal_view,
            depth_slice: None,
            resolve_target: None,
            ops: clear_ops,
        };
        let mut rp = encoder.begin_render_pass(&wgpu::RenderPassDescriptor {
            label: Some("wgr_gi_rsm"),
            color_attachments: &[Some(albedo_at), Some(normal_at)],
            depth_stencil_attachment: Some(wgpu::RenderPassDepthStencilAttachment {
                view: &self.gi.rsm_depth_view,
                depth_ops: Some(wgpu::Operations {
                    load: wgpu::LoadOp::Clear(1.0),
                    store: wgpu::StoreOp::Store,
                }),
                stencil_ops: None,
            }),
            timestamp_writes: None,
            occlusion_query_set: None,
            multiview_mask: None,
        });
        let off = ((SKY_UBO_SLOT + i) as u64 * self.shadow_pass_ubo.stride) as u32;
        rp.set_bind_group(0, pass_bind, &[off]);
        let drew_gpu = self.draw_gpu_driven_with(
            &mut rp,
            &self.gpu_rsm_pipeline,
            textures,
            off,
            self.gpu_sky_group1.get(i).and_then(|b| b.as_ref()),
            self.cull.sky_out_args(i),
            self.cull.sky_counter_buf(i),
        );
        drop(rp);
        timers.end(encoder, crate::gpu_timers::Region::GiRsm);
        // REN-GI-011: the voxel scene, from the same cull output (its box lies inside this view).
        self.render_gi_voxel_raster(encoder, textures, timers, i);
        // The ordinary path treats even a cleared, draw-less RSM as valid. The
        // opt-in publication witness requires an actual indirect draw and waits
        // for final submit/FFI success before advancing the cached generation.
        if let Some(cell) = &self.gi_rsm_publication {
            self.gi.mark_rsm_sample_ready();
            if drew_gpu {
                let mut state = cell.get(); state.draw_closed(i); cell.set(state);
            }
        } else {
            self.gi.mark_rsm_drawn();
        }
        if !drew_gpu { return; }
        if self.cull.shadow_count_armed(4) {
            self.gi_target_draw_closed.set(true);
        }
        if let Some(cell)=&self.geometry_pass_facts {
            if self.geometry_depth_recordable(self.gpu_sky_group1.get(i).and_then(|b|b.as_ref()),self.cull.sky_out_args(i),self.cull.sky_counter_buf(i)) {
                let mut f=cell.get();f.record_gi();cell.set(f);
            }
        }
        {
            static ONCE: std::sync::atomic::AtomicU32 = std::sync::atomic::AtomicU32::new(0);
            let n = ONCE.fetch_add(1, std::sync::atomic::Ordering::Relaxed);
            if n < 3 || n % 600 == 0 {
                eprintln!("[wgr] GI sun proxy drawn (redraw {})", n + 1);
            }
        }
    }

    // REN-GI-011: rasterise the retained set into the voxel grid along each axis, reusing the sun
    // proxy's cull view `i` (its frustum holds the grid). Same budget as the sun proxy: called only
    // where that pass actually drew.
    fn render_gi_voxel_raster(
        &self,
        encoder: &mut wgpu::CommandEncoder,
        textures: &SharedTextures,
        timers: &crate::gpu_timers::GpuTimers,
        i: usize,
    ) {
        let vox = &self.gi.voxel;
        let Some(pipeline) = vox.raster_pipeline.as_ref() else {
            return;
        };
        timers.begin(encoder, crate::gpu_timers::Region::GiVoxelRaster);
        vox.clear_accum(encoder);
        let mut rp = encoder.begin_render_pass(&wgpu::RenderPassDescriptor {
            label: Some("wgr_gi_voxel_raster"),
            color_attachments: &[],
            depth_stencil_attachment: Some(wgpu::RenderPassDepthStencilAttachment {
                view: &vox.raster_depth_view,
                depth_ops: Some(wgpu::Operations { load: wgpu::LoadOp::Clear(1.0), store: wgpu::StoreOp::Discard }),
                stencil_ops: None,
            }),
            timestamp_writes: None,
            occlusion_query_set: None,
            multiview_mask: None,
        });
        let mut drew = true;
        for k in 0..3 {
            let (w, h) = gi_voxel::GiVoxel::viewport(k);
            rp.set_viewport(0.0, 0.0, w, h, 0.0, 1.0);
            drew &= self.draw_gpu_driven_group0(
                &mut rp,
                pipeline,
                textures,
                &vox.raster_bind,
                gi_voxel::GiVoxel::raster_offset(k),
                self.gpu_sky_group1.get(i).and_then(|b| b.as_ref()),
                self.cull.sky_out_args(i),
                self.cull.sky_counter_buf(i),
            );
        }
        drop(rp);
        timers.end(encoder, crate::gpu_timers::Region::GiVoxelRaster);
        if drew {
            vox.mark_rastered();
        }
    }

    pub fn set_sun_dir(&mut self, to_sun: [f32; 3]) {
        let v = glam::Vec3::from(to_sun);
        if v.length_squared() > 1e-6 {
            self.sun_dir = v.normalize();
        }
    }

    // REN-GI-001: re-integrate this frame's batch of probes. Needs the camera group (the
    // shared frame bindings) and the conform group (the heightmap); after the shadow cascades
    // and the interior sky maps, before the colour pass that samples the volume.
    pub fn gi_dispatch(
        &mut self,
        encoder: &mut wgpu::CommandEncoder,
        cam_off: u32,
        timers: &crate::gpu_timers::GpuTimers,
    ) {
        let (Some(camera_bind), Some(conform_bind)) = (self.cameras.bind.as_ref(), self.conform.bind.as_ref())
        else {
            return;
        };
        self.gi.dispatch(encoder, camera_bind, cam_off, conform_bind, timers);
    }

    pub fn set_gi_settings(&mut self, p: &crate::ffi::WgrGi) {
        let previous = self.gi.settings;
        self.gi.settings.apply(p);
        if self.gi.settings != previous {
            self.abort_gi_rsm_publication();
        }
    }

    // (Re)allocate the sky depth target and build this frame's snapped ortho view. Called from
    // prepare() BEFORE the camera bind group is built, because that bind group binds this
    // texture at @binding(12).
    //
    // Requires GPU-driven rendering: the map is drawn entirely from the cull compute's indirect
    // args, so with the CPU path there is nothing to render into it. Silently inert rather than
    // half-working — a map containing only some of the world would darken by accident.
    fn select_interior_sky_refresh(&mut self, i: usize, view: SkyVisView, epoch: u64) {
        // the redraw sees every retained change so far (the cull uploads after this, same frame)
        self.interior_sky_dirty[i] = false;
        if let Some(caches) = &mut self.interior_cached_counts { caches[i].invalidate(); }
        self.interior_sky_views[i] = view;
        if let Some(cells) = &self.interior_publications {
            let cell = &cells[i];
            let mut state = cell.get();
            let planned = state.plan(i, epoch);
            cell.set(state);
            // The previous cache entry stays unpublished until the exact selected
            // direction's cull, closed draw, final submit, and render success.
            self.interior_pending_views[i] = planned.then_some((view, epoch, self.interior_sky_gen));
        } else {
            self.interior_sky_rendered[i] = Some((view, epoch));
        }
        self.interior_sky_refresh.push(i);
    }

    fn prepare_interior_sky(&mut self, device: &wgpu::Device, cam_pos: glam::Vec3) {
        if !(self.interior_sky.enabled && self.gpu_driven_enabled) {
            if self.interior_sky_target.is_some() {
                self.interior_sky_target = None;
                self.interior_sky_gen += 1;
            }
            self.interior_sky_view = None;
            self.abort_interior_publications();
            return;
        }
        let res = self.interior_sky.resolution.max(1);
        let layers = sky_vis::DIRECTION_COUNT as u32;
        let stale = self
            .interior_sky_target
            .as_ref()
            .is_none_or(|(t, _, _)| t.width() != res || t.depth_or_array_layers() != layers);
        if stale {
            let tex = device.create_texture(&wgpu::TextureDescriptor {
                label: Some("wgr_interior_sky_map"),
                size: wgpu::Extent3d {
                    width: res,
                    height: res,
                    depth_or_array_layers: layers,
                },
                mip_level_count: 1,
                sample_count: 1,
                dimension: wgpu::TextureDimension::D2,
                format: SHADOW_FORMAT,
                usage: wgpu::TextureUsages::RENDER_ATTACHMENT
                    | wgpu::TextureUsages::TEXTURE_BINDING
                    | wgpu::TextureUsages::COPY_SRC,
                view_formats: &[],
            });
            let layer_views = (0..layers)
                .map(|l| {
                    tex.create_view(&wgpu::TextureViewDescriptor {
                        label: Some("wgr_interior_sky_layer"),
                        dimension: Some(wgpu::TextureViewDimension::D2),
                        base_array_layer: l,
                        array_layer_count: Some(1),
                        ..Default::default()
                    })
                })
                .collect();
            let sample_view = tex.create_view(&wgpu::TextureViewDescriptor {
                label: Some("wgr_interior_sky_sample"),
                dimension: Some(wgpu::TextureViewDimension::D2Array),
                ..Default::default()
            });
            self.interior_sky_target = Some((tex, layer_views, sample_view));
            self.interior_sky_gen += 1;
            self.interior_sky_rendered = [None; sky_vis::DIRECTION_COUNT];
            self.abort_interior_publications();
            if let Some(cell)=&self.geometry_pass_facts {let mut f=cell.get();f.interior_valid_mask=0;cell.set(f);}
        }
        if let Some(cell)=&self.geometry_pass_facts {let mut f=cell.get();f.required|=geometry_pass_facts::INTERIOR;
            if self.gi.settings.enabled {f.required|=geometry_pass_facts::GI;}cell.set(f);}
        // GROVE-INVISIBLE 1b: a parked camera whose position wobbles by float noise across a texel-snap
        // boundary re-snapped a layer every few frames (inside pose: 11-15 view redraws/s). Build the views
        // from the last position used while the camera stays within WGR_SKY_CAM_STICKY_MM of it: each map
        // is then one the old rule draws for a camera that much away, and a parked camera redraws nothing.
        let sticky = sky_cam_sticky_m();
        let cam_pos = match self.interior_sky_cam {
            Some(p) if sticky > 0.0 && (p - cam_pos).abs().max_element() <= sticky => {
                if p != cam_pos && sky_cache_diag() { self.interior_sky_diag.1[7] += 1; }
                p
            }
            _ => { self.interior_sky_cam = Some(cam_pos); cam_pos }
        };
        let fresh = sky_vis::build_views(cam_pos, &self.interior_sky);
        // Round-robin refresh may leave an older image in use. Its COUNT
        // cannot describe a newly requested view, even before that layer draws.
        if let Some(caches) = &mut self.interior_cached_counts {
            for i in 0..sky_vis::DIRECTION_COUNT {
                if self.interior_sky_rendered[i].is_some_and(|(view, _)| !same_sky_view(view, fresh[i])) {
                    caches[i].invalidate();
                }
            }
        }
        let epoch = self.cull.instance_epoch();
        self.interior_sky_refresh.clear();
        let n = sky_vis::DIRECTION_COUNT;
        // GROVE-PERF sky box: fold this frame's retained changes into per-layer dirty bits, each
        // tested against the view the layer was last DRAWN with (the image now in the map).
        let boxed = sky_cache_box() && self.interior_publications.is_none();
        let diag = sky_cache_diag();
        if boxed {
            let rendered = self.interior_sky_rendered;
            let dirty = &mut self.interior_sky_dirty;
            let (mut hit, mut globals) = (0u64, 0u64);
            let changes = std::mem::take(&mut self.retained_changes);
            let rows = changes.len();
            for &c in &changes {
                let mut any = false;
                for i in 0..n {
                    let reach = match (c, rendered[i]) {
                        (_, None) => false, // never drawn: redrawn whole below anyway
                        (None, Some(_)) => true,
                        (Some((ctr, r)), Some((v, _))) => sky_layer_reaches(&v, ctr, r),
                    };
                    if reach { dirty[i] = true; any = true; }
                }
                if c.is_none() { globals += 1; } else if any { hit += 1; }
            }
            self.retained_changes = changes;
            if diag { let d = &mut self.interior_sky_diag.1; d[4] += rows as u64; d[5] += hit; d[6] += globals; }
        }
        if !interior_sky_cache() || self.interior_sky_rendered.iter().any(|r| r.is_none()) {
            if diag { self.interior_sky_diag.1[3] += n as u64; }
            // Cache off (the A/B), or a layer that has never been drawn: every layer this
            // frame, as before REN-SKY-003. An undrawn layer must not be sampled.
            self.interior_sky_views = fresh;
            for i in 0..n {
                self.select_interior_sky_refresh(i, fresh[i], epoch);
            }
        } else {
            // One stale layer per frame, round-robin from the cursor. Standing still with a
            // settled retained set: nothing is stale and nothing is drawn.
            for k in 0..n {
                let i = (self.interior_sky_cursor + k) % n;
                let stale = match self.interior_sky_rendered[i] {
                    Some((v, e)) => {
                        let view_moved = !same_sky_view(v, fresh[i]);
                        let content = if boxed { self.interior_sky_dirty[i] } else { e != epoch };
                        if diag && !view_moved && e != epoch && !content { self.interior_sky_diag.1[2] += 1; }
                        if diag && (view_moved || content) {
                            self.interior_sky_diag.1[if view_moved { 0 } else { 1 }] += 1;
                        }
                        view_moved || content
                    }
                    None => true,
                };
                let stale = interior_sky_refresh_needed(stale,
                    self.interior_publications.as_ref()
                        .is_some_and(|cells| cells[i].get().needs_refresh()));
                if stale {
                    self.select_interior_sky_refresh(i, fresh[i], epoch);
                    self.interior_sky_cursor = (i + 1) % n;
                    break;
                }
            }
        }
        if let Some(cell)=&self.geometry_pass_facts {let mut f=cell.get();for &i in &self.interior_sky_refresh {f.invalidate_interior(i);}cell.set(f);}
        self.interior_sky_view = Some(self.interior_sky_views[0]);
        if diag {
            let now = std::time::Instant::now();
            let t0 = *self.interior_sky_diag.0.get_or_insert(now);
            if now.duration_since(t0).as_secs_f32() >= 1.0 {
                let d = std::mem::take(&mut self.interior_sky_diag.1);
                eprintln!("[wgr] sky-cache 1s: redraw view={} content={} all={} | skipped_far_epoch={} | rows={} rows_in_box={} global={} box={} cam_held={}",
                    d[0], d[1], d[3], d[2], d[4], d[5], d[6], boxed, d[7]);
                self.interior_sky_diag.0 = Some(now);
            }
        }
    }

    // Record the sky-visibility cull. Recorded before render_interior_sky_pass so wgpu barriers
    // the compute writes -> that pass's indirect reads.
    pub fn cull_dispatch_interior_sky(
        &self,
        encoder: &mut wgpu::CommandEncoder,
        timers: &crate::gpu_timers::GpuTimers,
    ) {
        // These current-frame physical weather maps are separate from the
        // directional interior-sky refreshes below. Attribute each cascade once.
        // PERF-EARTH-SNOW: a republished map keeps the cull output (and COUNT) it was drawn with.
        for weather in [&self.weather_cover, &self.weather_cover_far] {
            if weather.reuse && weather.view.is_some() {
                let mut p = weather.publication.get(); p.cull_recorded(); weather.publication.set(p);
            }
        }
        if self.weather_cover.view.is_some() && !self.weather_cover.reuse && self.gpu_driven_enabled && self.cull.instance_count() > 0 {
            timers.begin(encoder, crate::gpu_timers::Region::WeatherCoverNearCull);
            if self.cull.dispatch_sky(encoder, weather_cover::CULL_VIEW) {
                let mut p = self.weather_cover.publication.get(); p.cull_recorded();
                self.weather_cover.publication.set(p);
            }
            timers.end(encoder, crate::gpu_timers::Region::WeatherCoverNearCull);
        }
        if self.weather_cover_far.view.is_some() && !self.weather_cover_far.reuse && self.gpu_driven_enabled && self.cull.instance_count() > 0 {
            timers.begin(encoder, crate::gpu_timers::Region::WeatherCoverFarCull);
            if self.cull.dispatch_sky(encoder, weather_cover::FAR_CULL_VIEW) {
                let mut p = self.weather_cover_far.publication.get(); p.cull_recorded();
                self.weather_cover_far.publication.set(p);
            }
            timers.end(encoder, crate::gpu_timers::Region::WeatherCoverFarCull);
        }
        if !self.interior_sky_active() {
            return;
        }
        timers.begin(encoder, crate::gpu_timers::Region::InteriorSkyCull);
        for &i in &self.interior_sky_refresh {
            if i < self.cull.sky_view_count() && self.cull.dispatch_sky(encoder, i) {
                if let Some(cells) = &self.interior_publications {
                    let cell = &cells[i];
                    let mut state = cell.get(); state.cull_recorded(i); cell.set(state);
                }
            }
        }
        timers.end(encoder, crate::gpu_timers::Region::InteriorSkyCull);
        if self.gi.rsm_refresh.get() && self.gi.settings.enabled {
            let i = gi_rsm_publication::GI_CULL_VIEW;
            if self.cull.dispatch_sky(encoder, i) {
                if let Some(cell) = &self.gi_rsm_publication {
                    let mut state = cell.get(); state.cull_recorded(i); cell.set(state);
                }
            }
        }
    }

    // Separate physical map: current registered retained meshes plus current direct
    // submissions, never the sun-distance-filtered CPU shadow caster list.
    fn render_weather_cover_pass(&self, encoder: &mut wgpu::CommandEncoder, textures: &SharedTextures, far: bool,
        timers: &crate::gpu_timers::GpuTimers) {
        let weather = if far {&self.weather_cover_far} else {&self.weather_cover};
        let pipelines = if far {&self.weather_far_pipelines} else {&self.weather_pipelines};
        if weather.view.is_none() {return;}
        let (Some((_,target)),Some(camera_bind),Some(conform),Some(buffer),Some(queue)) =
            (weather.target.as_ref(),self.cameras.weather_bind.as_ref(),
             self.conform.gpu_bind.as_ref(),self.cameras.buf.as_ref(),weather.queue.as_ref())
            else {weather.invalidate(self.cameras.buf.as_ref());return;};
        let retained = self.gpu_driven_enabled && self.cull.instance_count() > 0;
        let i = if far {weather_cover::FAR_CULL_VIEW} else {weather_cover::CULL_VIEW};
        let group = self.gpu_sky_group1.get(i).and_then(|v|v.as_ref());
        let args = self.cull.sky_out_args(i);
        let counts = self.cull.sky_counter_buf(i);
        let cap = self.cull.variant_capacity();
        if weather.reuse {
            // PERF-EARTH-SNOW: the target already holds exactly this map (Map::decide_reuse); publish it again,
            // with the COUNT its cull left (no cull ran since for this view).
            if retained && counts.is_none() { weather.invalidate(Some(buffer)); return; }
            let mut state = weather.publication.get(); state.depth_recorded(true);
            let ready = state.readable(weather.identity); weather.publication.set(state);
            for &offset in &weather.ready_offsets {
                queue.write_buffer(buffer,offset,bytemuck::cast_slice(&weather.params(ready)));
                if retained {
                    encoder.copy_buffer_to_buffer(counts.unwrap(),0,buffer,offset+16,12);
                    queue.write_buffer(buffer,offset+28,bytemuck::bytes_of(&cap));
                }
            }
            return;
        }
        if self.cull.instance_epoch() != weather.identity.instance_epoch || !weather.direct_complete ||
            (retained && (group.is_none() || args.is_none() || cap == 0 ||
                counts.is_none())) {
            weather.invalidate(Some(buffer));return;
        }
        // draw_one fails closed for missing source resources. Prove those resources
        // before calling it, so a skipped source cannot publish an OPEN cleared map.
        for (d,_) in &weather.direct {
            let Some(mesh) = self.meshes.get(KeyData::from_ffi(d.mesh).into()) else {
                weather.invalidate(Some(buffer));return;
            };
            let baked = if mesh.skin.is_some() {self.baked_draw_base(d.palette_slot,d.mesh)} else {None};
            let skin = d.palette_slot != NO_PALETTE && mesh.skin.is_some() && baked.is_none();
            if d.index_count == 0 || d.index_begin.checked_add(d.index_count).is_none_or(|n|n>mesh.index_count) ||
                (baked.is_some() && self.skinned_vbuf.is_none()) ||
                (skin && (self.group1_skinned_bind.is_none() || self.palette.bind.is_none())) ||
                (!skin && self.group1_plain_bind.is_none()) || self.conform.bind.is_none() ||
                !pipelines.contains_key(&PrepassKey {skinned:skin,alpha_ref_bits:d.alpha_ref.to_bits(),solid_blend:false}) {
                weather.invalidate(Some(buffer));return;
            }
        }
        let region = if far {crate::gpu_timers::Region::WeatherCoverFarDraw}
            else {crate::gpu_timers::Region::WeatherCoverNearDraw};
        timers.begin(encoder, region);
        encoder.push_debug_group("wgr_physical_weather_cover");
        let mut pass = encoder.begin_render_pass(&wgpu::RenderPassDescriptor {
            label: Some("wgr_physical_weather_cover"), color_attachments: &[],
            depth_stencil_attachment: Some(wgpu::RenderPassDepthStencilAttachment {
                view: target, depth_ops: Some(wgpu::Operations {load:wgpu::LoadOp::Clear(1.0),store:wgpu::StoreOp::Store}),
                stencil_ops: None}), ..Default::default()
        });
        if retained {
            pass.set_pipeline(if far {&self.weather_far_gpu_pipeline} else {&self.weather_gpu_pipeline});
            pass.set_bind_group(0,camera_bind,&[weather.camera_offset]);
            pass.set_bind_group(1,group.unwrap(),&[]);
            bind_stat(3); // UMBAU-A3
            pass.set_bind_group(2,textures.bindless_bind(),&[]);
            pass.set_bind_group(3,textures.sampler_array_bind(),&[]);
            pass.set_bind_group(4,conform,&[]);
            pass.set_vertex_buffer(0,self.pool.vbuf().slice(..));
            pass.set_index_buffer(self.pool.ibuf().slice(..),wgpu::IndexFormat::Uint32);
            for variant in 0..cull::CULL_VARIANT_COUNT {
                let offset = variant as u64 * cap as u64 * INDIRECT_ARG_SIZE;
                if self.multi_draw_count_enabled {
                    pass.multi_draw_indexed_indirect_count(args.unwrap(),offset,counts.unwrap(),variant as u64*4,cap);
                } else {pass.multi_draw_indexed_indirect(args.unwrap(),offset,cap);}
            }
        }
        let mut direct_state = Pass3dState::default();
        for (d,slot) in &weather.direct {self.draw_one(&mut pass,textures,d,*slot,1,&mut direct_state,if far {Pass3dMode::WeatherFar} else {Pass3dMode::Weather});}
        drop(pass);encoder.pop_debug_group();
        timers.end(encoder, region);
        let mut state = weather.publication.get(); state.depth_recorded(true);
        let ready = state.readable(weather.identity); weather.publication.set(state);
        weather.drawn.set(if ready { weather.wanted } else { None });
        // This write is ordered before the encoder's submission. The recorded map
        // precedes main colour in that encoder; no old VP/new texture alias is sampled.
        for &offset in &weather.ready_offsets {
            queue.write_buffer(buffer,offset,bytemuck::cast_slice(&weather.params(ready)));
            if retained {
                // COUNT/EMIT writes opaque/cutout argument counts then the total
                // record reservation cursor. Copy the actual current GPU facts;
                // no CPU readback or new fragment storage binding is needed.
                encoder.copy_buffer_to_buffer(counts.unwrap(),0,buffer,offset+16,12);
                queue.write_buffer(buffer,offset+28,bytemuck::bytes_of(&cap));
            }
        }
    }

    // Render the top-down depth map: one depth-only pass over the sky cull view's args, drawn by
    // the SAME GPU-driven shadow pipeline the cascades use (same depth format, same forward-Z
    // LessEqual convention, same group layouts) with the ortho VP supplied through the shadow
    // pass UBO's reserved slot.
    pub fn render_interior_sky_pass(
        &self,
        encoder: &mut wgpu::CommandEncoder,
        textures: &SharedTextures,
        timers: &crate::gpu_timers::GpuTimers,
    ) {
        self.render_weather_cover_pass(encoder, textures, false, timers);
        self.render_weather_cover_pass(encoder, textures, true, timers);
        if !self.interior_sky_active() {
            return;
        }
        let (Some((_, layer_views, _)), Some(pass_bind)) = (
            self.interior_sky_target.as_ref(),
            self.shadow_pass_ubo.bind.as_ref(),
        ) else {
            return;
        };
        // One depth-only pass per sampled direction, all bracketed as a single timed region:
        // the cost that matters to a decision ("is sampling the dome affordable") is the whole
        // set, not any one layer.
        timers.begin(encoder, crate::gpu_timers::Region::InteriorSkyDraw);
        for &i in &self.interior_sky_refresh {
            let Some(target_view) = layer_views.get(i) else {
                continue;
            };
            let mut rp = encoder.begin_render_pass(&wgpu::RenderPassDescriptor {
                label: Some("wgr_interior_sky_map"),
                color_attachments: &[],
                depth_stencil_attachment: Some(wgpu::RenderPassDepthStencilAttachment {
                    view: target_view,
                    depth_ops: Some(wgpu::Operations {
                        // Clear to the FAR plane: an untouched texel means "nothing between this
                        // point and the sky", so open sky is the default and only real geometry
                        // can take it away.
                        load: wgpu::LoadOp::Clear(1.0),
                        store: wgpu::StoreOp::Store,
                    }),
                    stencil_ops: None,
                }),
                timestamp_writes: None,
                occlusion_query_set: None,
                multiview_mask: None,
            });
            let off = ((SKY_UBO_SLOT + i) as u64 * self.shadow_pass_ubo.stride) as u32;
            rp.set_bind_group(0, pass_bind, &[off]);
            let drew_gpu = self.draw_gpu_driven_depth(
                &mut rp,
                textures,
                off,
                self.gpu_sky_group1.get(i).and_then(|b| b.as_ref()),
                self.cull.sky_out_args(i),
                self.cull.sky_counter_buf(i),
            );
            drop(rp);
            if drew_gpu {
                if i == 0 { self.sky0_target_draw_closed.set(true); }
                if (1..sky_vis::DIRECTION_COUNT).contains(&i) && self.cull.batch_target_count_armed() {
                    self.batch_sky_draw_closed_mask.set(self.batch_sky_draw_closed_mask.get() | (1 << (i - 1)));
                }
                if let Some(cells) = &self.interior_publications {
                    let cell = &cells[i];
                    let mut state = cell.get(); state.draw_closed(i); cell.set(state);
                }
            }
            if let Some(cell)=&self.geometry_pass_facts {
                if self.geometry_depth_recordable(self.gpu_sky_group1.get(i).and_then(|b|b.as_ref()),self.cull.sky_out_args(i),self.cull.sky_counter_buf(i)) {
                    let mut f=cell.get();f.record_interior(i);cell.set(f);
                }
            }
        }
        timers.end(encoder, crate::gpu_timers::Region::InteriorSkyDraw);
    }

    // Read back EVERY sky-map layer and report (resolution, per-direction fraction of texels
    // holding an occluder). Index 0 is the zenith; the rest are the tilted directions.
    //
    // Per layer, not just the zenith, because the tilted maps are the entire reason this feature
    // can see through a window — and a tilted layer that renders nothing is invisible in every
    // other signal: it clears to the far plane, every comparison passes, its reach reads 1, and
    // the result is simply the zenith-only behaviour wearing a five-direction costume.
    //
    // Synchronous and slow (a depth readback + device poll per layer); one-shot diagnostic only.
    pub fn interior_sky_map_coverage(
        &self,
        device: &wgpu::Device,
        queue: &wgpu::Queue,
    ) -> Option<(u32, [f32; sky_vis::DIRECTION_COUNT])> {
        let (tex, _, _) = self.interior_sky_target.as_ref()?;
        let res = tex.width();
        let mut px = vec![0.0f32; (res * res) as usize];
        let mut cov = [0.0f32; sky_vis::DIRECTION_COUNT];
        for (layer, slot) in cov.iter_mut().enumerate() {
            if !read_depth_layer(device, queue, tex, res, layer as u32, &mut px) {
                return None;
            }
            // Cleared texels hold exactly the far plane; anything less is geometry.
            let occluded = px.iter().filter(|d| **d < 0.999).count();
            *slot = occluded as f32 / px.len() as f32;
        }
        Some((res, cov))
    }

    // Which link of the sky-map chain is missing, for the one-shot diagnostic in lib.rs:
    // (cull views prepared, draw binds built, retained instances, sub-draws the ZENITH cull
    // emitted).
    //
    // The last number is the one that matters and the reason this is not just booleans: "the
    // args buffer exists" says nothing about whether anything survived into it, and an empty map
    // is equally consistent with a cull that rejected the world and a draw that never ran.
    pub fn interior_sky_debug_state(
        &self,
        device: &wgpu::Device,
        queue: &wgpu::Queue,
    ) -> (bool, bool, u32, [u32; cull::CULL_VARIANT_COUNT as usize]) {
        // Read the ARGS, not the counters: the counter buffers carry no COPY_SRC, and the args
        // are the actual draw payload anyway. instance_count 0 is the unfilled tail.
        //
        // EVERY variant, and no word cap. Both were wrong together and in the same direction:
        // args are laid out variant-major (variant * variant_capacity + slot), the cap was
        // 1 << 20 words and one variant alone is 262144 * 5 = 1310720 of them -- so the read
        // saw 80% of variant 0 and NOTHING of variant 1, and reported "0 sub-draws" for a cull
        // that had emitted plenty of them. A diagnostic that reads part of the buffer and
        // reports a whole-buffer conclusion is worse than none: it was quoted as evidence that
        // the sky cull emits nothing. 2 variants x 262144 slots x 20 B is 10.5 MB read once
        // per request, which is what a one-shot diagnostic can afford.
        let cap = self.cull.variant_capacity() as u64;
        let arg_words = (INDIRECT_ARG_SIZE / 4) as usize;
        let words = cull::CULL_VARIANT_COUNT as u64 * cap * arg_words as u64;
        let mut survivors = [0u32; cull::CULL_VARIANT_COUNT as usize];
        if let Some(a) = self.cull.sky_out_args(0) {
            let raw = read_u32_buffer(device, queue, a, words);
            for (v, slot) in survivors.iter_mut().enumerate() {
                let lo = v * cap as usize * arg_words;
                let hi = (lo + cap as usize * arg_words).min(raw.len());
                if lo >= hi {
                    continue;
                }
                *slot = raw[lo..hi]
                    .chunks_exact(arg_words)
                    .filter(|d| d[1] != 0)
                    .count() as u32;
            }
        }
        (
            self.cull.sky_out_args(0).is_some(),
            !self.gpu_sky_group1.is_empty(),
            self.cull.instance_count(),
            survivors,
        )
    }

    pub fn prepare_cull(
        &mut self,
        device: &wgpu::Device,
        queue: &wgpu::Queue,
        cam: &WgrCamera,
        shadow: &WgrShadowPass,
        reflected_cam: Option<&WgrCamera>,
        reflection_detail_reduction: f32,
    ) {
        if !self.gpu_driven_enabled {
            return;
        }
        // CULL-ARGS-NOCLEAR: only with GPU-counted draws (every reader of the args stops at counters[v]).
        self.cull.set_args_clear_skip(self.multi_draw_count_enabled && cull::cull_args_noclear());
        if lod_census_enabled() {
            static FRAMES: std::sync::atomic::AtomicU32 = std::sync::atomic::AtomicU32::new(0);
            if FRAMES.fetch_add(1, std::sync::atomic::Ordering::Relaxed) % 600 == 599 {
                let rows = self.cull.main_lod_census(30);
                let names = lod_census_names().lock().map(|n| n.clone()).unwrap_or_default();
                let total: u64 = rows.iter().map(|r| r.2).sum();
                self.queued_log.push(format!("[wgr] lod census (main view, top 30 = {total} tris):"));
                for (model, n, tris, hist) in rows {
                    let ladder: Vec<String> = self.cull.model_lod_ladder(model).iter()
                        .map(|(r, t)| format!("{r:.1}:{t}")).collect();
                    self.queued_log.push(format!("[wgr]   {tris:>9} tris  {n:>6} inst  levels={hist:?}  ladder=[{}]  {}",
                        ladder.join(" "), names.get(&model).map_or("?", |s| s.as_str())));
                }
            }
        }
        // Re-resolve section pool addressing from the current mesh allocs (a mesh's vbase can
        // move when its VB is recreated), so the cull emits correct base_vertex/first_index.
        let pc_t0 = std::time::Instant::now();
        self.refresh_cull_sections();
        let pc_refresh = pc_t0.elapsed().as_secs_f32() * 1e3;
        if self.weather_cover.view.is_some() {
            self.weather_cover.identity.instance_epoch = self.cull.instance_epoch();
            self.weather_cover.publication.get_mut().plan(self.weather_cover.identity,
                self.cull.instance_count() > 0);
        }
        if self.weather_cover_far.view.is_some() {
            self.weather_cover_far.identity.instance_epoch = self.cull.instance_epoch();
            self.weather_cover_far.publication.get_mut().plan(self.weather_cover_far.identity,
                self.cull.instance_count() > 0);
        }
        let view = glam::Mat4::from_cols_array(&cam.view);
        let proj = glam::Mat4::from_cols_array(&cam.proj);
        let cam_pos = glam::Vec3::new(cam.cam_pos[0], cam.cam_pos[1], cam.cam_pos[2]);
        // CLUSTER-LOD: the per-cluster cut's error budget is in pixels of the larger of the render
        // target and the output (under DLSS/FSR the output pixel is the smaller one).
        let out_h = if self.ui_depth.is_some() { self.ui_depth_size.1 } else { 0 };
        let cluster_h = self.depth_size.1.max(out_h) as f32;
        self.cull.set_cluster_px_scale(cluster_lod::px_scale(proj.col(1).y.abs(), cluster_h));
        // FAR-FOREST-SI: a tree switches to its impostor once its sphere projects under the frame's
        // texels (cull.wgsl classify), measured in the same pixels.
        self.cull.set_si_impostor_scale(match self.si_baker.as_ref() {
            Some(b) => cluster_h * 0.5 * proj.col(1).y.abs() / b.settings().max_res as f32,
            None => 0.0,
        });
        self.cull.set_params(cull::params_from_camera(
            view,
            proj,
            cam_pos,
            self.cull_inputs,
        ));
        if let Some(cam) = reflected_cam {
            let view = glam::Mat4::from_cols_array(&cam.view);
            let proj = glam::Mat4::from_cols_array(&cam.proj);
            let pos = glam::Vec3::new(cam.cam_pos[0], cam.cam_pos[1], cam.cam_pos[2]);
            // The planar target is both lower resolution and wider-FOV than the main view.
            // Reusing the main viewport's LOD metric made the reflection render model detail
            // that cannot occupy a pixel in its target. Correct the metric, shared by every
            // retained compatibility layer, while preserving draw distance and frustum rules.
            let reflection_inputs = self
                .cull_inputs
                .for_reduced_view(reflection_detail_reduction);
            self.cull.set_reflection_params(
                device,
                cull::params_from_camera(view, proj, pos, reflection_inputs),
            );
        } else {
            self.cull.clear_reflection_view();
        }
        // Color-pass Hi-Z occlusion view (§5): (re)size the pyramid to the depth target and set
        // the color params (same frustum/LOD as the main view + the occlusion tail). set_hiz(None)
        // when off leaves color_active() false, so the color draw falls back to the main args.
        if self.occlusion_enabled {
            let (vw, vh) = self.depth_size;
            self.hiz.ensure(device, vw, vh);
            self.cull.set_hiz(self.hiz.view().cloned());
            let mut color_params = cull::params_from_camera_occlude(
                view,
                proj,
                cam_pos,
                self.cull_inputs,
                [vw as f32, vh as f32],
                self.hiz.mips(),
                true,
            );
            color_params.sway_pad = cull::sway_pad_bits(self.shadow_sway, cull::leaf_flutter(), cull::branch_wind());
            self.cull.set_color_params(color_params);
            // PREPASS-OCCL: the prepass cull against last frame's pyramid. Gated to small camera
            // moves: what it keeps out of the prepass is drawn by the colour pass (re-culled
            // against this frame's pyramid) without writing depth, so after a cut or a fast turn
            // it would hand most of the scene to that path for a frame. Objects wholly outside
            // last frame's view are never judged hidden (cull.wgsl occluded()).
            let prev = self.occl_prev.take();
            let vp = proj * view;
            let occl = prev.and_then(|(pvp, pcam, size)| {
                let moved = (cam_pos - pcam).length();
                let fwd = |m: glam::Mat4| glam::Vec3::new(m.row(3).x, m.row(3).y, m.row(3).z).normalize_or_zero();
                let turn = fwd(vp).dot(fwd(pvp));
                (prepass_occlusion() && size == (vw, vh) && moved < 4.0 && turn > 0.985)
                    .then(|| (pvp * glam::Mat4::from_translation(cam_pos - pcam), [vw as f32, vh as f32], self.hiz.mips()))
            });
            self.cull.set_main_occlusion(occl);
            let sway_pad = cull::sway_pad_bits(self.shadow_sway, cull::leaf_flutter(), cull::branch_wind());
            self.cull.set_sway_pad(sway_pad);
            self.occl_cur = Some((vp, cam_pos, (vw, vh)));
        } else {
            self.cull.set_hiz(None);
            self.cull.set_main_occlusion(None);
            self.occl_cur = None;
            self.occl_prev = None;
        }
        // Shadow-cascade cull views (§6 multi-view): one per active cascade, each culling the
        // retained scene against that cascade's light frustum (LOD from the main view). The GPU
        // then casts survivors into the cascade depth map (draw_gpu_driven_shadow). count = 0
        // (shadows off) clears the views so no shadow dispatch runs.
        let n_cascades = (shadow.count as usize).min(MAX_CASCADES as usize);
        // LGT-010: the local light views are more entries in the SAME cull view set, which is
        // a Vec rather than a fixed array -- so the GPU-driven static set (where the buildings
        // are, and therefore where a headlight's interesting shadow comes from) casts into
        // them with no new culling path at all.
        let n_local = (shadow.local_count as usize).min(MAX_LOCAL_SHADOWS);
        self.cull
            .set_shadow_view_count(device, n_cascades + n_local);
        let scam = glam::Vec3::new(shadow.cam_pos[0], shadow.cam_pos[1], shadow.cam_pos[2]);
        // Cascades from WGR_SHADOW_LOD_FLOOR_FROM on (default 2: the near two keep the main
        // view's LOD, so nothing inside their range self-shadows against a coarser caster) floor
        // their LOD metric at the cascade's texel size (WGR_DEPTH_VIEW_LOD_FLOOR, 0 = off). The
        // weather-cover maps below take the same floor.
        let lod_floor = env_f32("WGR_DEPTH_VIEW_LOD_FLOOR", 1.0);
        let lod_floor_from = env_f32("WGR_SHADOW_LOD_FLOOR_FROM", 2.0).max(0.0) as usize;
        let main_width = self.depth_size.0 as f32;
        // SOLSTICE-PORT-2 (b): receiver planes per frustum tier (shadow_receiver.rs).
        let recv_fwd = glam::Vec3::new(cam.shadow.cam_fwd[0], cam.shadow.cam_fwd[1], cam.shadow.cam_fwd[2]);
        let recv_rays = if shadow_receiver::enabled() && n_cascades > 0 {
            shadow_receiver::corner_rays(proj * view, recv_fwd)
        } else {
            None
        };
        let keep_in = if self.shadow_gen_rendered.get() == self.shadow_gen { self.shadow_keep_mask.get() } else { 0 };
        let mut keep_veto = 0u32;
        // SHADOW-CACHE partitions: a split cascade's main cull takes the canopies (its per-frame
        // dynamic draw), its alt cull the rest (the static layer) -- or everything when its
        // canopies count as static, with no main cull at all. Every other view is unpartitioned.
        let (split, dynamic) = self.shadow_split_plan(shadow, n_cascades as u32);
        for c in 0..n_cascades + n_local {
            let (part, alt) = if c < 4 && (split >> c) & 1 != 0 {
                if (dynamic >> c) & 1 != 0 {
                    (cull::CULL_PART_DYNAMIC, Some(cull::CULL_PART_STATIC))
                } else {
                    (0, Some(0))
                }
            } else {
                (0, None)
            };
            self.cull.set_shadow_partition(c, part, alt);
        }
        for c in 0..n_cascades {
            let lvp = glam::Mat4::from_cols_array(&shadow.light_vp[c]);
            let mut p = cull::params_from_shadow_cascade(lvp, scam, self.cull_inputs);
            if c >= lod_floor_from {
                p = cull::with_texel_lod_floor(p, lvp, shadow.resolution, main_width, lod_floor);
            }
            if shadow_receiver::enabled() {
                let omni_n = cam.shadow.ctl[1].max(0.0) as usize;
                let kept = (keep_in >> c) & 1 != 0;
                let splits = cam.shadow.splits;
                let stamp = if c < omni_n || c >= 4 {
                    None
                } else if let Some(rays) = recv_rays.as_ref() {
                    let far = splits[c];
                    // As tier c-1's blend partner this layer is read back to 15 % of that tier's
                    // span before its split (shadow.wgsl shadow_strength_lod); the first frustum
                    // tier also serves the frustum corners inside the omni radius: no near plane.
                    let near = (c > omni_n).then(|| {
                        let prev = if c >= 2 { splits[c - 2] } else { 0.0 };
                        splits[c - 1] - 0.15 * (splits[c - 1] - prev)
                    });
                    let region = shadow_receiver::tier_region(rays, recv_fwd, near, far);
                    let row0 = glam::Vec3::new(lvp.x_axis.x, lvp.y_axis.x, lvp.z_axis.x).length();
                    let texel = if row0 > 0.0 && shadow.resolution > 0 { 2.0 / (row0 * shadow.resolution as f32) } else { 1.0 };
                    let slope = cam.shadow.sun_dir[3].max(0.0);
                    // PCSS search/disk reach 100 m x slope; tent, bilinear and normal offset a
                    // few texels; 1 m for jitter and the sway the caster radius may not hold.
                    let footprint = 1.0 + 150.0 * slope + (8.0 + 2.0 * cam.shadow.ctlb[2].max(0.0)) * texel;
                    let pad = footprint + shadow_receiver::slack_fraction() * far;
                    let sun = glam::Vec3::new(cam.shadow.sun_dir[0], cam.shadow.sun_dir[1], cam.shadow.sun_dir[2]);
                    let planes = shadow_receiver::caster_planes(&region, sun, pad);
                    if kept {
                        let ok = self.shadow_receiver_stamps[c]
                            .as_ref()
                            .is_some_and(|s| shadow_receiver::stamp_covers(s, &region.corners, cam_pos));
                        if !ok {
                            keep_veto |= 1 << c;
                        }
                    }
                    if c < 4 && (split >> c) & 1 != 0 && (self.shadow_static_refresh.get() >> c) & 1 == 0 {
                        // SHADOW-CACHE: the static layer was culled with older planes.
                        let ok = self.shadow_static_receiver_stamps[c]
                            .as_ref()
                            .is_some_and(|s| shadow_receiver::stamp_covers(s, &region.corners, cam_pos));
                        if !ok {
                            self.shadow_static_refresh.set(self.shadow_static_refresh.get() | (1 << c));
                        }
                    }
                    p = cull::with_extra_planes(p, &shadow_receiver::rebase(&planes, cam_pos, scam));
                    Some(shadow_receiver::Stamp { planes, cam: cam_pos, footprint })
                } else {
                    // No usable view frustum this frame: this cascade culls as before, so its
                    // layer holds every caster in its box.
                    Some(shadow_receiver::Stamp { planes: Vec::new(), cam: cam_pos, footprint: 0.0 })
                };
                if c < 4 && (split >> c) & 1 != 0 && (self.shadow_static_refresh.get() >> c) & 1 != 0 {
                    // SHADOW-CACHE: this frame's alt cull re-draws the static layer with these planes.
                    self.shadow_static_receiver_stamps[c] = stamp.clone();
                }
                if c < 4 && (!kept || (keep_veto >> c) & 1 != 0) {
                    self.shadow_receiver_stamps[c] = stamp;
                }
            }
            self.cull.set_shadow_params(c, p);
            // GROVE-CASCADE: a farther sun cascade takes a coarser cluster cut (its texels are
            // larger, so the finer clusters only add triangles it cannot resolve).
            self.cull.coarsen_shadow_cut(c, cluster_lod::shadow_cascade_step().powi(c as i32));
        }
        if keep_veto != 0 {
            self.shadow_keep_mask.set(self.shadow_keep_mask.get() & !keep_veto);
        }
        for k in 0..n_local {
            // Same helper as a cascade: it takes a view-projection and builds frustum planes
            // from it, and a perspective VP has six perfectly good planes like an ortho one.
            let lvp = glam::Mat4::from_cols_array(&shadow.local_vp[k]);
            let mut p = cull::params_from_shadow_cascade(lvp, scam, self.cull_inputs);
            // LOCAL-DEPTH-PLANES: the light's own near/far, which a perspective view needs (exact; cull.rs)
            if cull::local_depth_planes_on() {
                p = cull::with_view_depth_planes(p, lvp, 1.0);
            }
            self.cull.set_shadow_params(n_cascades + k, p);
        }
        // Interior sky-visibility view: its own ortho frustum over the same retained set. The
        // view itself was built in prepare() (the camera UBO needed it); here it becomes a cull
        // view + a pass-UBO slot.
        //
        // SPACES, the one thing that is easy to get silently wrong here: the GPU-driven depth VS
        // makes each vertex camera-relative before applying light_vp, and the cull's frustum test
        // is camera-relative too. sky_vis::build_view returns the ABSOLUTE-space matrix (that is
        // what the fragment shader needs, and it is the same for every camera in the frame), so
        // both consumers here take it right-multiplied by a +cam_pos translation.
        if self.interior_sky_view.is_some() {
            let dirs = sky_vis::directions();
            // REN-GI-002: view DIRECTION_COUNT is the sun proxy's.
            self.cull
                .set_sky_view_count(device, sky_vis::DIRECTION_COUNT + 1 +
                    usize::from(self.weather_cover.view.is_some()) + usize::from(self.weather_cover_far.view.is_some()));
            self.shadow_pass_ubo
                .ensure(device, SKY_UBO_SLOT + sky_vis::DIRECTION_COUNT + 1);
            {
                let i = sky_vis::DIRECTION_COUNT;
                let vp_rel = self.gi.rsm_view.view_proj * glam::Mat4::from_translation(cam_pos);
                // REN-GI-011: the voxel raster's three axis projections, relative to the same camera.
                self.gi.voxel.write_raster_ubo(queue, cam_pos);
                if let Some(buf) = self.shadow_pass_ubo.buf.as_ref() {
                    let entry = ShadowPassUbo {
                        light_vp: vp_rel.to_cols_array(),
                        cam_pos: [cam_pos.x, cam_pos.y, cam_pos.z, self.shadow_season_lane()],
                        sway_d: self.shadow_sway[0],
                        sway_e: self.shadow_sway[1],
                    };
                    queue.write_buffer(
                        buf,
                        (SKY_UBO_SLOT + i) as u64 * self.shadow_pass_ubo.stride,
                        bytemuck::bytes_of(&entry),
                    );
                }
                self.cull.set_sky_params(
                    i,
                    cull::params_from_shadow_cascade(vp_rel, cam_pos, self.cull_inputs),
                );
            }
            for i in 0..sky_vis::DIRECTION_COUNT {
                let vp_rel =
                    self.interior_sky_views[i].view_proj * glam::Mat4::from_translation(cam_pos);
                if let Some(buf) = self.shadow_pass_ubo.buf.as_ref() {
                    let entry = ShadowPassUbo {
                        light_vp: vp_rel.to_cols_array(),
                        cam_pos: [cam_pos.x, cam_pos.y, cam_pos.z, self.shadow_season_lane()],
                        sway_d: self.shadow_sway[0],
                        sway_e: self.shadow_sway[1],
                    };
                    queue.write_buffer(
                        buf,
                        (SKY_UBO_SLOT + i) as u64 * self.shadow_pass_ubo.stride,
                        bytemuck::bytes_of(&entry),
                    );
                }
                let _ = dirs;
                self.cull.set_sky_params(
                    i,
                    cull::params_from_shadow_cascade(vp_rel, cam_pos, self.cull_inputs),
                );
            }
        } else {
            self.cull.set_sky_view_count(device,
                if self.weather_cover_far.view.is_some() {weather_cover::FAR_CULL_VIEW+1}
                else if self.weather_cover.view.is_some() {weather_cover::CULL_VIEW+1} else {0});
        }
        if let Some(view) = self.weather_cover.view {
            let vp_rel = view.view_proj * glam::Mat4::from_translation(cam_pos);
            self.cull.set_sky_params(weather_cover::CULL_VIEW, cull::with_texel_lod_floor(
                cull::params_from_shadow_cascade(vp_rel, cam_pos, self.cull_inputs),
                vp_rel, weather_cover::RESOLUTION, main_width, lod_floor));
        }
        if let Some(view) = self.weather_cover_far.view {
            let vp_rel = view.view_proj * glam::Mat4::from_translation(cam_pos);
            self.cull.set_sky_params(weather_cover::FAR_CULL_VIEW, cull::with_texel_lod_floor(
                cull::params_from_shadow_cascade(vp_rel, cam_pos, self.cull_inputs),
                vp_rel, weather_cover::RESOLUTION, main_width, lod_floor));
        }
        // Seed the dummies on the first call so the group-1 layout is satisfiable
        // immediately, bake or no bake.
        if self.sky_volume_meta.buf.is_none() {
            self.sky_volumes_dirty = true;
        }
        self.update_sky_hosts(cam_pos);
        let volumes_grew = self.upload_sky_volumes(device, queue);
        let pc_t1 = std::time::Instant::now();
        let grew = self.cull.prepare(device, queue) || volumes_grew;
        let pc_upload = pc_t1.elapsed().as_secs_f32() * 1e3;
        {
            static LIMIT: std::sync::OnceLock<f32> = std::sync::OnceLock::new();
            let limit = *LIMIT.get_or_init(|| std::env::var("WGR_FRAME_LAP_MS").ok().and_then(|v| v.parse().ok()).unwrap_or(f32::MAX));
            let total = pc_t0.elapsed().as_secs_f32() * 1e3;
            if total >= limit * 0.25 {
                self.queued_log.push(format!("prepare_cull lap {total:.1} ms: refresh_sections={pc_refresh:.1} cull.prepare={pc_upload:.1} ({})",
                    self.cull.last_upload_summary()));
            }
        }
        if let Some(line) = self.cull.take_model_row_activation() { self.queued_log.push(line); }
        if let Some(line) = self.cull.take_model_row_commit_notice() { self.queued_log.push(line); }
        let mipfb_grew = std::mem::take(&mut self.mip_feedback_grew);
        if grew
            || mipfb_grew
            || self.gpu_group1_bind.is_none()
            || self.gpu_shadow_group1.len() != n_cascades
            // The sky view is allocated on first enable and dropped on disable, so its records
            // buffer appears/disappears without any of the growth signals firing.
            || self.gpu_sky_group1.len() != self.cull.sky_view_count()
        {
            self.rebuild_gpu_group1(device);
        }
    }

    // Pack every baked volume into the two storage buffers the draw samples. Returns whether a
    // buffer moved, so the group-1 binds that borrow them are rebuilt.
    //
    // One flat data buffer with manual trilinear in the shader, rather than a 3D texture atlas:
    // a 3D texture caps out (2048 on the largest axis, so ~128 models at 16 voxels deep) and an
    // R8Unorm 3D storage texture is not a core format anyway. A buffer has neither limit, and
    // eight fetches is a small price for a term that only modulates ambient.
    // RFG-LIGHT 2: link every retained row near the camera to the BAKED building volume it stands in.
    //
    // A model's sky volume (LIT-020 Stage 2) is baked from that model alone, so it darkens only the
    // model's own surfaces. An OFP house carries its furniture in the house model; a Reforger building
    // is a shell plus separate entities -- doors, windows, furniture, props -- and every one of them
    // read the open sky (WGR_INTERIOR_SKY_DEBUG: shell at the floor, props white), so a dark garage
    // held a brightly lit workbench. The host is the smallest baked model whose bake box holds the
    // row's centre; the shader (gpu_driven.wgsl sky_host) samples that volume at the fragment and
    // takes the darker of it and the row's own. Shading only: the lane rides `_pad` and does not
    // advance the retained epoch. Rows past SKY_HOST_RADIUS keep their last link (the shader checks
    // containment, so a stale link reads nothing). WGR_SKY_HOST=0 = off (pass and shader).
    fn update_sky_hosts(&mut self, cam: glam::Vec3) {
        const SKY_HOST_RADIUS: f32 = 96.0;
        const CELL: f32 = 32.0;
        // Rows visited per frame. A streamed Everon holds ~200k retained rows, and one pass over all of them
        // measured 4-7 ms on the render thread; sliced, the pass costs a fraction of that per frame and a full
        // cycle (collect hosts, then link) takes about a second.
        const SLICE: usize = 8192;
        static ON: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
        if !*ON.get_or_init(|| std::env::var("WGR_SKY_HOST").map(|v| v != "0").unwrap_or(true)) {
            return;
        }
        if !self.interior_sky.baked || self.sky_volumes.is_empty() {
            return;
        }
        let t0 = std::time::Instant::now();
        let epoch = self.cull.instance_epoch();
        let volumes = self.sky_volumes.len();
        let scan = &mut self.sky_host_scan;
        if scan.phase == 0 {
            // Idle: start a cycle when the retained set, the kept volumes or the camera (a quarter radius) moved.
            let moved = scan.cam.distance(cam) > SKY_HOST_RADIUS * 0.25;
            if scan.started && scan.epoch == epoch && scan.volumes == volumes && !moved {
                return;
            }
            scan.started = true;
            scan.phase = 1;
            scan.cursor = 0;
            scan.grid.clear();
            scan.cam = cam;
            scan.epoch = epoch;
            scan.volumes = volumes;
            scan.linked = 0;
            scan.changed = 0;
        }
        let c = scan.cam;
        let r2 = SKY_HOST_RADIUS * SKY_HOST_RADIUS;
        let dims = sky_bake::BakeSettings::default().dims;
        let cell_of = |x: f32| (x / CELL).floor() as i32;
        let rows = self.cull.instance_rows();
        let end = (scan.cursor + SLICE).min(rows.len());
        let mut writes: Vec<(u32, u32)> = Vec::new();
        if scan.phase == 1 {
            // Hosts: rows of a baked model near the camera, binned by the xz extent of their bake box.
            for slot in scan.cursor..end {
                let row = &rows[slot];
                // Distance first: it rejects most of a streamed world before any hash lookup.
                let (dx, dz) = (row.world[12] - c.x, row.world[14] - c.z);
                if row.model == cull::INVALID_MODEL || dx * dx + dz * dz > r2 * 1.5 {
                    continue;
                }
                let Some((_, lo, hi, _)) = self.sky_volumes.get(&row.model) else { continue; };
                let w = glam::Mat4::from_cols_array(&row.world);
                let (mut mn, mut mx) = (glam::Vec3::splat(f32::MAX), glam::Vec3::splat(f32::MIN));
                for k in 0..8 {
                    let corner = glam::Vec3::new(
                        if k & 1 == 0 { lo[0] } else { hi[0] },
                        if k & 2 == 0 { lo[1] } else { hi[1] },
                        if k & 4 == 0 { lo[2] } else { hi[2] },
                    );
                    let p = w.transform_point3(corner);
                    mn = mn.min(p);
                    mx = mx.max(p);
                }
                if (mx.x - mn.x) > 512.0 || (mx.z - mn.z) > 512.0 {
                    continue;
                }
                for cx in cell_of(mn.x)..=cell_of(mx.x) {
                    for cz in cell_of(mn.z)..=cell_of(mx.z) {
                        scan.grid.entry((cx, cz)).or_default().push(slot as u32);
                    }
                }
            }
        } else {
            for slot in scan.cursor..end {
                let row = &rows[slot];
                if row.model == cull::INVALID_MODEL {
                    continue;
                }
                let centre = glam::Vec3::new(row.center[0], row.center[1], row.center[2]);
                let d = centre - c;
                if d.x * d.x + d.z * d.z > r2 {
                    continue;
                }
                let mut best = 0u32;
                let mut best_vis = f32::MAX;
                if let Some(cands) = scan.grid.get(&(cell_of(centre.x), cell_of(centre.z))) {
                    for &h in cands {
                        if h as usize == slot || h as usize >= rows.len() {
                            continue;
                        }
                        let hr = &rows[h as usize];
                        let Some((vis_data, lo, hi, _)) = self.sky_volumes.get(&hr.model) else { continue; };
                        let w = &hr.world;
                        let c0 = glam::Vec3::new(w[0], w[1], w[2]);
                        let c1 = glam::Vec3::new(w[4], w[5], w[6]);
                        let c2 = glam::Vec3::new(w[8], w[9], w[10]);
                        let rel = centre - glam::Vec3::new(w[12], w[13], w[14]);
                        let p = glam::Vec3::new(
                            rel.dot(c0) / c0.length_squared().max(1e-12),
                            rel.dot(c1) / c1.length_squared().max(1e-12),
                            rel.dot(c2) / c2.length_squared().max(1e-12),
                        );
                        // Half a metre of slack: a door or window frame sits in the shell's wall, its centre on or
                        // just past the bake box's face (the shader samples in front of each surface and checks
                        // the box itself).
                        if !(0..3).all(|a| p[a] >= lo[a] - 0.5 && p[a] <= hi[a] + 0.5) {
                            continue;
                        }
                        // Of several baked models around the centre (a room, and a shelf or stair beside the
                        // prop), the one that ENCLOSES it most answers "does sky reach here": the lowest baked
                        // visibility at the centre (nearest voxel) wins -- the room over its furniture.
                        let mut idx = [0usize; 3];
                        for a in 0..3 {
                            let t = ((p[a] - lo[a]) / (hi[a] - lo[a]).max(1e-4)).clamp(0.0, 0.9999);
                            idx[a] = (t * dims[a] as f32) as usize;
                        }
                        let vis = vis_data
                            .get(idx[0] + idx[1] * dims[0] as usize + idx[2] * (dims[0] * dims[1]) as usize)
                            .map_or(1.0, |v| v[3]);
                        if vis < best_vis {
                            best_vis = vis;
                            best = h + 1;
                        }
                    }
                }
                if row._pad != best {
                    writes.push((slot as u32, best));
                }
            }
        }
        let total = rows.len();
        scan.cursor = end;
        scan.changed += writes.len();
        scan.linked += writes.iter().filter(|w| w.1 != 0).count();
        let mut finished = false;
        if scan.cursor >= total {
            scan.cursor = 0;
            if scan.phase == 1 {
                scan.phase = 2;
            } else {
                scan.phase = 0;
                finished = true;
            }
        }
        let (cells, changed, linked) = (scan.grid.len(), scan.changed, scan.linked);
        for (slot, host) in writes {
            self.cull.set_instance_host(slot, host);
        }
        // Announced so a capture can show the pass ran and what it cost: the first cycles, and any slow slice.
        static CYCLES: std::sync::atomic::AtomicU32 = std::sync::atomic::AtomicU32::new(0);
        let ms = t0.elapsed().as_secs_f32() * 1e3;
        if finished {
            let n = CYCLES.fetch_add(1, std::sync::atomic::Ordering::Relaxed);
            if n < 6 {
                self.queued_log.push(format!(
                    "[wgr] sky host cycle #{n}: {total} rows, {} hosts in {cells} cells, {changed} lanes rewritten ({linked} to a host)",
                    self.sky_volumes.len()
                ));
            }
        }
        static SLICES: std::sync::atomic::AtomicU64 = std::sync::atomic::AtomicU64::new(0);
        static MICROS: std::sync::atomic::AtomicU64 = std::sync::atomic::AtomicU64::new(0);
        let n = SLICES.fetch_add(1, std::sync::atomic::Ordering::Relaxed) + 1;
        let us = MICROS.fetch_add((ms * 1000.0) as u64, std::sync::atomic::Ordering::Relaxed) + (ms * 1000.0) as u64;
        if ms > 1.0 || n % 2000 == 0 {
            self.queued_log.push(format!(
                "[wgr] sky host slice: {ms:.3} ms (mean {:.3} ms over {n} slices)",
                us as f64 / 1000.0 / n as f64
            ));
        }
    }

    fn upload_sky_volumes(&mut self, device: &wgpu::Device, queue: &wgpu::Queue) -> bool {
        if !self.sky_volumes_dirty {
            return false;
        }
        self.sky_volumes_dirty = false;
        static INCREMENTAL: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
        let incremental = *INCREMENTAL.get_or_init(||
            std::env::var("WGR_SKY_VOLUME_INCREMENTAL").map_or(true, |v| v != "0"));
        if incremental {
            let models = self.sky_volumes.keys().copied().chain(self.sky_volume_uploads.iter().copied())
                .max().unwrap_or(0) as u64 + 1;
            let mut grew = self.sky_volume_meta.ensure_preserving(device, queue, models * 32);
            grew |= self.sky_volume_data.ensure_preserving(device, queue,
                (self.sky_volume_voxels as u64 * 16).max(16));
            if self.sky_volume_voxels == 0 {
                queue.write_buffer(self.sky_volume_data.buf.as_ref().unwrap(), 0,
                    bytemuck::cast_slice(&[[0.0f32, 1.0, 0.0, 1.0]]));
            }
            for model in self.sky_volume_uploads.drain(..) {
                if let Some((vis, lo, hi, offset)) = self.sky_volumes.get(&model) {
                    let meta = [[lo[0], lo[1], lo[2], *offset as f32],
                                [hi[0], hi[1], hi[2], 1.0]];
                    queue.write_buffer(self.sky_volume_meta.buf.as_ref().unwrap(), u64::from(model) * 32,
                        bytemuck::cast_slice(&meta));
                    queue.write_buffer(self.sky_volume_data.buf.as_ref().unwrap(), *offset as u64 * 16,
                        bytemuck::cast_slice(vis));
                } else {
                    queue.write_buffer(self.sky_volume_meta.buf.as_ref().unwrap(), u64::from(model) * 32,
                        bytemuck::cast_slice(&[[0.0f32; 4]; 2]));
                }
            }
            return grew;
        }
        let max_pending = self.sky_volume_uploads.iter().copied().max().unwrap_or(0);
        self.sky_volume_uploads.clear();
        let d = sky_bake::BakeSettings::default().dims;
        let stride = (d[0] * d[1] * d[2]) as usize;
        let n_models = self.sky_volumes.keys().copied().max().unwrap_or(0).max(max_pending) as usize + 1;
        // meta[model] = (min.xyz, offset_in_voxels) then (max.xyz, has_volume)
        let mut meta = vec![[0.0f32; 4]; n_models * 2];
        let mut data: Vec<[f32; 4]> = Vec::with_capacity(self.sky_volumes.len() * stride);
        for (&model, (vis, lo, hi, _)) in self.sky_volumes.iter() {
            if vis.len() != stride {
                continue;
            }
            let off = data.len();
            data.extend_from_slice(vis);
            let m = model as usize * 2;
            meta[m] = [lo[0], lo[1], lo[2], off as f32];
            meta[m + 1] = [hi[0], hi[1], hi[2], 1.0];
        }
        if data.is_empty() {
            // Never leave a zero-sized storage buffer: the bind group would fail validation and
            // take every GPU-driven draw down with it, feature enabled or not.
            data.push([0.0, 1.0, 0.0, 1.0]);
        }
        let mut grew = self
            .sky_volume_meta
            .ensure(device, (meta.len() * 16).max(16) as u64);
        grew |= self
            .sky_volume_data
            .ensure(device, (data.len() * 16).max(16) as u64);
        if let Some(b) = self.sky_volume_meta.buf.as_ref() {
            queue.write_buffer(b, 0, bytemuck::cast_slice(&meta));
        }
        if let Some(b) = self.sky_volume_data.buf.as_ref() {
            queue.write_buffer(b, 0, bytemuck::cast_slice(&data));
        }
        grew
    }

    fn rebuild_gpu_group1(&mut self, device: &wgpu::Device) {
        // The two sky-volume buffers are always present (upload_sky_volumes seeds a one-element
        // dummy when nothing is baked) so the shared layout never has an absent binding.
        let (Some(inst), Some(rec), Some(mat), Some(crown), Some(vmeta), Some(vdata), Some(mipfb)) = (
            self.cull.instance_buf(),
            self.cull.out_records(),
            self.cull.section_material_buf(),
            self.cull.crown_centre_buf(),
            self.sky_volume_meta.buf.as_ref(),
            self.sky_volume_data.buf.as_ref(),
            self.mip_feedback.buffer(),
        ) else {
            self.gpu_group1_bind = None;
            self.gpu_color_group1_bind = None;
            self.cull_debug_bind = None;
            return;
        };
        // Every view's group-1 bind is the SAME layout over the SAME shared buffers, differing
        // only in which cull view's records it points at — so build them all through one helper
        // rather than repeating the four-entry descriptor per view.
        let build = |label: &'static str, records: &wgpu::Buffer| {
            device.create_bind_group(&wgpu::BindGroupDescriptor {
                label: Some(label),
                layout: &self.gpu_group1_layout,
                entries: &[
                    wgpu::BindGroupEntry {
                        binding: 0,
                        resource: inst.as_entire_binding(),
                    },
                    wgpu::BindGroupEntry {
                        binding: 1,
                        resource: records.as_entire_binding(),
                    },
                    wgpu::BindGroupEntry {
                        binding: 2,
                        resource: mat.as_entire_binding(),
                    },
                    wgpu::BindGroupEntry {
                        binding: 3,
                        resource: crown.as_entire_binding(),
                    },
                    wgpu::BindGroupEntry {
                        binding: 4,
                        resource: vmeta.as_entire_binding(),
                    },
                    wgpu::BindGroupEntry {
                        binding: 5,
                        resource: vdata.as_entire_binding(),
                    },
                    // DZ-003: Sky's equirect reflection env map + sampler, for sections
                    // whose material named an EnvironmentMap. A 1x1 dummy until Sky lends
                    // the real view, so the layout is satisfied from the first frame.
                    wgpu::BindGroupEntry {
                        binding: 6,
                        resource: wgpu::BindingResource::TextureView(&self.env_view),
                    },
                    wgpu::BindGroupEntry {
                        binding: 7,
                        resource: wgpu::BindingResource::Sampler(&self.env_sampler),
                    },
                    // AST-012A mip feedback. Shared by every view's bind, so the shadow and
                    // reflection draws point at the same buffer even though only fs_gpu writes
                    // it — one buffer, one clear, one readback per frame.
                    wgpu::BindGroupEntry {
                        binding: 8,
                        resource: mipfb.as_entire_binding(),
                    },
                ],
            })
        };
        self.gpu_group1_bind = Some(build("wgr_gpu_driven_group1_bind", rec));
        self.gpu_reflection_group1_bind = self
            .cull
            .reflection_out_records()
            .map(|r| build("wgr_gpu_driven_reflection_group1_bind", r));
        // Interior sky-visibility views' records — one per sampled direction, empty when off.
        self.gpu_sky_group1 = (0..self.cull.sky_view_count())
            .map(|i| {
                self.cull
                    .sky_out_records(i)
                    .map(|r| build("wgr_gpu_driven_sky_group1_bind", r))
            })
            .collect();
        // Color-pass draw bind: instances + the occlusion view's records + shared materials.
        // Only when the color view is live (occlusion active); else the color draw reuses the
        // main bind.
        self.gpu_color_group1_bind = self
            .cull
            .color_out_records()
            .map(|r| build("wgr_gpu_driven_color_group1_bind", r));
        // Cull-sphere debug bind (instances + models) — rebuilt on the same buffer-growth signal.
        self.cull_debug_bind = self.cull.model_buf().map(|models| {
            device.create_bind_group(&wgpu::BindGroupDescriptor {
                label: Some("wgr_cull_debug_bind"),
                layout: &self.cull_debug_layout,
                entries: &[
                    wgpu::BindGroupEntry {
                        binding: 0,
                        resource: inst.as_entire_binding(),
                    },
                    wgpu::BindGroupEntry {
                        binding: 1,
                        resource: models.as_entire_binding(),
                    },
                ],
            })
        });
        // Per-cascade shadow group-1 draw binds: instances + THAT cascade's records + the shared
        // materials. Same layout as the colour group-1, only the records differ per cascade.
        let n = self.cull.shadow_view_count();
        self.gpu_shadow_group1.clear();
        for c in 0..n {
            let bind = self
                .cull
                .shadow_out_records(c)
                .map(|r| build("wgr_gpu_driven_shadow_group1_bind", r));
            self.gpu_shadow_group1.push(bind);
        }
    }

    // Runtime toggle from the ImGui Culling tab: skip the GPU frustum test.
    pub fn set_cull_no_frustum(&mut self, no_frustum: bool) {
        self.cull.set_no_frustum(no_frustum);
    }

    // Cull-sphere debug pass: one instanced line-list wireframe sphere per retained instance at
    // the exact centre + radius the cull tests. Draws on top (depth compare Always, no write).
    // No-op when GPU-driven is off or the scene is empty.
    pub fn draw_cull_spheres(&self, pass: &mut wgpu::RenderPass<'_>, cam_off: u32) {
        if !self.gpu_driven_enabled {
            return;
        }
        let (Some(camera_bind), Some(bind)) =
            (self.cameras.bind.as_ref(), self.cull_debug_bind.as_ref())
        else {
            return;
        };
        let instances = self.cull.instance_count();
        if instances == 0 {
            return;
        }
        // 3 rings * SEG(32) segments * 2 endpoints = 192 line vertices per instance.
        const VERTS_PER_SPHERE: u32 = 3 * 32 * 2;
        pass.set_pipeline(&self.cull_debug_pipeline);
        pass.set_bind_group(0, camera_bind, &[cam_off]);
        pass.set_bind_group(1, bind, &[]);
        pass.draw(0..VERTS_PER_SPHERE, 0..instances);
    }

    // Record the cull compute dispatch (before the render passes that read its args). No-op
    // when GPU-driven rendering is off or nothing is registered.
    // --- PERF-005 object accounting (see cull.rs STATS_*) ---

    /// Latest harvested per-view counts: instances, records, draw args, triangles and the
    /// selected-LOD histogram.
    pub fn object_stats(&self) -> cull::CullStats {
        self.cull.stats()
    }

    /// Registered retained instances (the denominator the per-view survivor counts divide into).
    pub fn retained_instance_count(&self) -> u32 {
        self.cull.instance_count()
    }

    /// Stale instance handles refused since startup (ID-3), so the engine can report the
    /// count rather than only the first eight log lines.
    pub fn stale_instance_ops(&self) -> u64 {
        self.cull.stale_instance_ops()
    }

    /// Zero every cull view's stats slice. Must be recorded before the frame's first cull.
    pub fn begin_frame_object_stats(&self, encoder: &mut wgpu::CommandEncoder) {
        self.cull.begin_frame_stats(encoder);
    }
    pub fn start_lod_demand(&mut self, device: &wgpu::Device, epoch: u64, ids: &[u32], frames: u32) -> u32 {
        if !self.gpu_driven_enabled { return 0; }
        self.cull.start_lod_demand(device, epoch, ids, frames)
    }
    pub fn cancel_lod_demand(&mut self, epoch: u64) { self.cull.cancel_lod_demand(epoch); }
    pub fn lod_demand_report(&self, epoch: u64) -> Option<crate::ffi::WgrLodDemandReport> { self.cull.lod_demand_report(epoch) }
    pub fn begin_lod_demand(&mut self) { self.cull.begin_lod_demand(); }
    pub fn resolve_lod_demand(&self) { self.cull.resolve_lod_demand(); }
    pub fn harvest_lod_demand(&self, device: &wgpu::Device) { self.cull.harvest_lod_demand(device); }

    /// Copy this frame's stats into the readback ring (after every cull dispatch, before submit).
    pub fn resolve_object_stats(&mut self, encoder: &mut wgpu::CommandEncoder) {
        self.cull.resolve_stats(encoder);
    }

    /// Drain completed stats readbacks (after queue.submit, alongside GpuTimers::harvest).
    pub fn harvest_object_stats(&mut self, device: &wgpu::Device) {
        self.cull.harvest_stats(device);
        // LOD-STREAM: every ~10 s at 60 fps, the pool's live/prefix/capacity per buffer.
        self.pool_split_tick = self.pool_split_tick.wrapping_add(1);
        if self.pool_split_tick % 600 == 0 {
            self.queued_log.push(format!("{} ({} evicted LOD meshes)", self.pool.split_line(), self.evicted_meshes.len()));
        }
        if lod_usage::enabled() {
            // PERF-LOD-USAGE: pool bytes per mesh, keyed by its vbase (what a section names).
            let by_vbase: FxHashMap<u32, u64> = self.meshes.values()
                .map(|m| (m.alloc.vbase, u64::from(m.vert_count) * std::mem::size_of::<WgrMeshVertex>() as u64
                    + u64::from(m.index_count) * 4))
                .collect();
            if let Some((v, samples)) = self.cull.harvest_lod_usage(device, |vb| by_vbase.get(&vb).copied()) {
                const MB: f64 = 1048576.0;
                self.queued_log.push(format!(
                    "LOD usage (main view, {samples} samples / 10 s): geometry {:.0} MB in {} models ({} drawn);                      drawn levels {:.0} MB, + one finer margin level + coarser fallbacks {:.0} MB,                      models not drawn at all {:.0} MB, finer-than-margin levels of drawn models {:.0} MB                      (WGR_LOD_USAGE_REPORT)",
                    v.total as f64 / MB, v.models, v.models_drawn, v.drawn as f64 / MB,
                    v.needed_with_margin as f64 / MB, v.undrawn_models as f64 / MB,
                    (v.total - v.needed_with_margin - v.undrawn_models) as f64 / MB));
            }
        }
    }

    pub fn arm_main_target_count(&mut self, device: &wgpu::Device, token: u64,
                                 model_id: u32, source_generation: u64) -> bool {
        self.view_applicability = None;
        self.count_dynamic_stamp = None;
        self.count_palette_stamp = None;
        if let Some(witness) = self.main_count_completion.as_mut() { witness.invalidate(); }
        if let Some(caches) = &mut self.interior_cached_counts {
            // The cull arm replaces its one-request answer. Keep an already
            // mapped answer for the published cache image before that reset.
            self.cull.harvest_sky0_target_count(device);
            caches[0].observe(self.cull.sky0_target_count_fact());
            self.cull.harvest_batch_target_count(device);
            for i in 1..sky_vis::DIRECTION_COUNT {
                caches[i].observe(self.cull.batch_target_count_fact(i - 1));
            }
        }
        if let Some(cache) = &mut self.gi_rsm_cached_count {
            // Preserve a completed answer before the next request resets the
            // one-shot GI view-5 fact. The image key is checked at read time.
            self.cull.harvest_shadow_target_count(device, 4);
            cache.observe(self.cull.shadow_target_count_fact(4));
        }
        if let Some(caches) = &mut self.local_cached_counts {
            self.cull.harvest_local0_target_count(device);
            caches[0].observe(self.cull.local0_target_count_fact());
            self.cull.harvest_batch_target_count(device);
            for k in 1..MAX_LOCAL_SHADOWS {
                caches[k].observe(self.cull.batch_target_count_fact(4 + k - 1));
            }
        }
        let armed = self.gpu_driven_enabled && self.cull.arm_main_target_count(
            device, token, model_id, source_generation);
        if armed {
            self.count_dynamic_stamp = self.cull.arm_dynamic_image_mutation()
                .map(|serial| (token, serial));
            self.count_palette_stamp = self.palette_content_witness.as_ref()
                .and_then(|witness| witness.image_serial()).map(|serial| (token, serial));
            let identity = self.cull.main_target_count_fact().identity;
            self.main_count_completion.get_or_insert_with(main_count_completion::Witness::new).arm(identity);
            if let Some(caches) = &mut self.interior_cached_counts {
                for cache in caches { cache.source_changed(identity); }
            }
            if let Some(cache) = &mut self.gi_rsm_cached_count { cache.source_changed(identity); }
            if let Some(caches) = &mut self.local_cached_counts {
                for cache in caches.iter_mut() { cache.source_changed(identity); }
            }
        } else if let Some(caches) = &mut self.interior_cached_counts {
            for cache in caches { cache.invalidate(); }
        }
        if !armed {
            if let Some(cache) = &mut self.gi_rsm_cached_count { cache.invalidate(); }
            if let Some(caches) = &mut self.local_cached_counts {
                for cache in caches.iter_mut() { cache.invalidate(); }
            }
        }
        armed
    }
    /// A request that fails before arming (for example, no main camera) must
    /// not expose the previous request's completed applicability snapshot.
    pub fn begin_view_reference_request(&mut self) {
        self.view_applicability = None;
        self.count_dynamic_stamp = None;
        if let Some(witness) = self.main_count_completion.as_mut() { witness.invalidate(); }
    }
    /// Freeze applicability for this exact request before any view draw is attempted.
    /// Counts come from the immutable frame packet; feature eligibility comes from
    /// this frame's prepared policy. Resource availability cannot shrink this mask.
    pub fn freeze_view_applicability(&mut self, token: u64, shadow: &WgrShadowPass,
                                     planar_active: bool) -> bool {
        let identity = self.cull.main_target_count_fact().identity;
        if identity.token != token || self.view_applicability.is_some() { return false; }
        self.view_applicability = view_reference_facts::ApplicabilityPlan::from_frame(
            identity, shadow.count, shadow.local_count,
            self.interior_sky.enabled && self.gpu_driven_enabled,
            self.gi.rsm_eligible.get(), planar_active);
        self.view_applicability.is_some()
    }
    pub fn copy_main_target_count(&mut self, encoder: &mut wgpu::CommandEncoder) -> bool {
        self.cull.copy_main_target_count(encoder)
    }
    pub fn copy_shadow_target_count(&mut self, encoder: &mut wgpu::CommandEncoder,
                                    cascade: usize) -> bool {
        cascade < 4 && self.shadow_target_draw_closed_mask.get() & (1 << cascade) != 0 &&
            self.cull.copy_shadow_target_count(encoder, cascade)
    }
    pub fn copy_gi_target_count(&mut self, encoder: &mut wgpu::CommandEncoder) -> bool {
        self.gi_target_draw_closed.get() && self.cull.copy_shadow_target_count(encoder, 4)
    }
    pub fn copy_local0_target_count(&mut self, encoder: &mut wgpu::CommandEncoder) -> bool {
        let solar_count = self.cull.shadow_view_count().saturating_sub(self.local_shadow_count);
        let Some(c) = local0_count_view_index(solar_count, self.local_shadow_count,
            &self.local_view_refresh, self.local0_target_draw_closed.get(),
            self.geometry_shadow_cull_mask.get()) else { return false; };
        self.cull.copy_local0_target_count(encoder, c)
    }
    pub fn copy_reflection_target_count(&mut self, encoder: &mut wgpu::CommandEncoder) -> bool {
        self.reflection_target_draw_closed.get() &&
            self.cull.copy_reflection_target_count(encoder)
    }
    pub fn copy_sky0_target_count(&mut self, encoder: &mut wgpu::CommandEncoder) -> bool {
        sky0_count_pass_ready(self.interior_sky_active(), &self.interior_sky_refresh,
            self.sky0_target_draw_closed.get()) && self.cull.copy_sky0_target_count(encoder)
    }
    pub fn copy_batch_target_count(&mut self, encoder: &mut wgpu::CommandEncoder) -> bool {
        let solar_count = self.cull.shadow_view_count().saturating_sub(self.local_shadow_count);
        let local_closed = self.batch_local_draw_closed_mask.get();
        let sky_closed = if self.interior_sky_active() { self.batch_sky_draw_closed_mask.get() } else { 0 };
        self.cull.copy_batch_target_count(encoder, sky_closed, local_closed,
            solar_count, self.geometry_shadow_cull_mask.get())
    }
    pub fn batch_target_count_before_submit(&mut self, token: u64) -> bool {
        self.cull.batch_target_count_before_submit(token)
    }
    pub fn batch_target_count_submitted(&mut self, token: u64) -> bool {
        self.cull.batch_target_count_submitted(token)
    }
    pub fn batch_target_count_fact(&mut self, device: &wgpu::Device, index: usize) -> cull::MainCountFact {
        self.cull.harvest_batch_target_count(device);
        let raw = self.cull.batch_target_count_fact(index);
        if index < sky_vis::DIRECTION_COUNT - 1 {
            let key = self.interior_current_count_key(index + 1);
            if let Some(caches) = &mut self.interior_cached_counts {
                let cache = &mut caches[index + 1];
                cache.observe(raw);
                return self.cull.validate_target_fact(cache.fact(key));
            }
        }
        raw
    }
    // Called strictly after the final main encoder's Queue::submit returns.
    // The FFI success/abort boundary below decides whether this submission can
    // become a published cache generation. This does not poll or copy the GPU.
    pub fn interior_publications_submitted(&self) {
        let mut weather = self.weather_cover.publication.get(); weather.submitted();
        self.weather_cover.publication.set(weather);
        let mut weather = self.weather_cover_far.publication.get(); weather.submitted();
        self.weather_cover_far.publication.set(weather);
        if let Some(cells) = &self.interior_publications {
            for cell in cells {
                let mut state = cell.get(); state.final_submit_accepted(); cell.set(state);
            }
        }
    }
    pub fn gi_rsm_publication_submitted(&self) {
        if let Some(cell) = &self.gi_rsm_publication {
            let mut state = cell.get(); state.final_submit_accepted(); cell.set(state);
        }
    }
    pub fn commit_gi_rsm_publication(&mut self) {
        let Some(cell) = &self.gi_rsm_publication else { return; };
        let mut state = cell.get();
        let pending = self.gi_rsm_pending_view.take();
        let Some((view, epoch, image)) = pending else {
            if state.planned_epoch().is_some() { state.abort(); cell.set(state); }
            return;
        };
        if state.planned_epoch() != Some(epoch) || self.cull.instance_epoch() != epoch ||
            !self.gi.rsm_eligible.get() || !self.gi.rsm_refresh.get() ||
            !self.interior_sky_active() || !same_sky_view(self.gi.rsm_view, view) ||
            self.gi.rsm_image_generation != image {
            state.abort(); cell.set(state); return;
        }
        let publication = state.commit(epoch);
        cell.set(state);
        if let Some((generation, _)) = publication {
            self.gi_rsm_published_view = Some((view, epoch, image));
            if let Some(cache) = &mut self.gi_rsm_cached_count { cache.invalidate(); }
            self.gi.mark_rsm_drawn();
            if self.gi_rsm_publication_rows < 16 {
                self.gi_rsm_publication_rows += 1;
                eprintln!("[wgr] GI RSM publication: generation={generation} instanceEpoch={epoch} view={} committed=true (CPU submit witness; no GPU completion or all-view proof)",
                    gi_rsm_publication::GI_CULL_VIEW);
            }
        }
    }
    pub fn abort_gi_rsm_publication(&mut self) {
        self.gi_rsm_pending_view = None;
        self.gi_rsm_published_view = None;
        if let Some(cache) = &mut self.gi_rsm_cached_count { cache.invalidate(); }
        if let Some(cell) = &self.gi_rsm_publication {
            let mut state = cell.get(); state.abort(); cell.set(state);
        }
    }
    pub fn local_publications_submitted(&self) {
        if let Some(cells) = &self.local_publications {
            for cell in cells.iter().take(self.local_publication_scope) {
                let mut state = cell.get(); state.final_submit_accepted(); cell.set(state);
            }
        }
    }
    pub fn commit_local_publications(&mut self) {
        let Some(cells) = &self.local_publications else { return; };
        let first_local = self.cull.shadow_view_count().saturating_sub(self.local_shadow_count);
        for k in 0..self.local_publication_scope {
            let cell = &cells[k];
            let mut state = cell.get();
            let Some(pending) = state.pending() else { continue; };
            if k >= self.local_shadow_count || self.shadow_target.is_none() {
                state.abort(); cell.set(state); self.local_view_key[k] = None; continue;
            }
            let current = local_publication::LocalTileIdentity {
                tile_index: k,
                key: pending.key,
                instance_epoch: self.cull.instance_epoch(),
                shape: self.local_cache_shape,
                cull_index: first_local + k,
            };
            let publication = state.commit(current);
            cell.set(state);
            if let Some(caches) = &mut self.local_cached_counts { caches[k].invalidate(); }
            if let Some((generation, identity)) = publication {
                self.local_view_key[k] = Some(identity.key);
                if self.local_publication_rows < 16 {
                    self.local_publication_rows += 1;
                    eprintln!("[wgr] local tile{} publication: generation={generation} instanceEpoch={} cullIndex={} committed=true (CPU submit witness; no GPU completion or all-view proof)",
                        k, identity.instance_epoch, identity.cull_index);
                }
            } else {
                self.local_view_key[k] = None;
            }
        }
    }
    pub fn abort_local_publications(&mut self) {
        if let Some(caches) = &mut self.local_cached_counts {
            for cache in caches.iter_mut() { cache.invalidate(); }
        }
        if let Some(cells) = &self.local_publications {
            for (k, cell) in cells.iter().enumerate().take(self.local_publication_scope) {
                let mut state = cell.get(); state.abort(); cell.set(state);
                self.local_view_key[k] = None;
            }
        }
    }
    pub fn commit_interior_publications(&mut self) {
        let id = self.weather_cover.identity;
        let committed = self.weather_cover.view.is_some() &&
            self.cull.instance_epoch() == id.instance_epoch &&
            self.weather_cover.publication.get().commit(id);
        if !committed {self.weather_cover.invalidate(self.cameras.buf.as_ref());}
        if self.weather_cover.trace_changed() {
            self.weather_cover.trace_rows.set(self.weather_cover.trace_rows.get()+1);
            eprintln!("[wgr] weather cover map: frame={} instanceEpoch={} image={} resolution={} extent={} retained={} direct={} ready={} submitted={} scope=registered-retained-and-current-direct-no-all-world-dynamic-proof",
                id.frame,id.instance_epoch,id.image,weather_cover::RESOLUTION,weather_cover::EXTENT,
                self.cull.instance_count(),self.weather_cover.direct.len(),
                self.weather_cover.publication.get().readable(id),committed);
            eprintln!("[wgr] weather cover bounds: cascade=near vp={:?}", self.weather_cover.view.unwrap().view_proj.to_cols_array());
        }
        let id = self.weather_cover_far.identity;
        let committed = self.weather_cover_far.view.is_some() &&
            self.cull.instance_epoch() == id.instance_epoch &&
            self.weather_cover_far.publication.get().commit(id);
        if !committed {self.weather_cover_far.invalidate(self.cameras.buf.as_ref());}
        if self.weather_cover_far.trace_changed() {
            self.weather_cover_far.trace_rows.set(self.weather_cover_far.trace_rows.get()+1);
            eprintln!("[wgr] weather cover far map: frame={} instanceEpoch={} image={} resolution={} extent={} retained={} direct={} ready={} submitted={} scope=registered-retained-and-current-direct-no-all-world-dynamic-proof",
                id.frame,id.instance_epoch,id.image,weather_cover::RESOLUTION,weather_cover::FAR_EXTENT,
                self.cull.instance_count(),self.weather_cover_far.direct.len(),
                self.weather_cover_far.publication.get().readable(id),committed);
            eprintln!("[wgr] weather cover bounds: cascade=far vp={:?}", self.weather_cover_far.view.unwrap().view_proj.to_cols_array());
        }
        self.interior_count_published_mask = 0;
        let Some(cells) = &self.interior_publications else { return; };
        for i in 0..sky_vis::DIRECTION_COUNT {
            let cell = &cells[i];
            let mut state = cell.get();
            let pending = self.interior_pending_views[i].take();
            let Some((view, epoch, target_gen)) = pending else {
                if state.planned().is_some() { state.abort(); cell.set(state); }
                continue;
            };
            if state.planned() != Some((i, epoch)) ||
                !self.interior_sky_active() || self.interior_sky_gen != target_gen ||
                self.cull.instance_epoch() != epoch ||
                !same_sky_view(self.interior_sky_views[i], view) {
                state.abort(); cell.set(state); continue;
            }
            let publication = state.commit(i, epoch);
            cell.set(state);
            if let Some((generation, selected, selected_epoch)) = publication {
                debug_assert_eq!((selected, selected_epoch), (i, epoch));
                self.interior_sky_rendered[i] = Some((view, epoch));
                self.interior_count_published_mask |= 1 << i;
                // A new image generation starts without a mapped COUNT. The
                // count commit below may bind the exact submitted request.
                if let Some(caches) = &mut self.interior_cached_counts { caches[i].invalidate(); }
                if self.interior_publication_rows < 16 {
                    self.interior_publication_rows += 1;
                    eprintln!("[wgr] interior sky publication: direction={i} generation={generation} instanceEpoch={epoch} committed=true (CPU submit witness; no GPU completion or all-view proof)");
                }
            }
        }
    }
    pub fn abort_interior_publications(&mut self) {
        self.weather_cover.invalidate(self.cameras.buf.as_ref());
        self.weather_cover_far.invalidate(self.cameras.buf.as_ref());
        self.interior_count_published_mask = 0;
        if let Some(caches) = &mut self.interior_cached_counts {
            for cache in caches { cache.invalidate(); }
        }
        self.interior_pending_views = [None; sky_vis::DIRECTION_COUNT];
        if let Some(cells) = &self.interior_publications {
            for cell in cells {
                let mut state = cell.get(); state.abort(); cell.set(state);
            }
        }
    }
    pub fn sky0_target_count_before_submit(&mut self, token: u64) -> bool {
        self.cull.sky0_target_count_before_submit(token)
    }
    pub fn sky0_target_count_submitted(&mut self, token: u64) -> bool {
        self.cull.sky0_target_count_submitted(token)
    }
    pub fn reflection_target_count_before_submit(&mut self, token: u64) -> bool {
        self.cull.reflection_target_count_before_submit(token)
    }
    pub fn reflection_target_count_submitted(&mut self, token: u64) -> bool {
        self.cull.reflection_target_count_submitted(token)
    }
    pub fn local0_target_count_before_submit(&mut self, token: u64) -> bool {
        self.cull.local0_target_count_before_submit(token)
    }
    pub fn local0_target_count_submitted(&mut self, token: u64) -> bool {
        self.cull.local0_target_count_submitted(token)
    }
    pub fn shadow_target_count_before_submit(&mut self, token: u64, cascade: usize) -> bool {
        self.cull.shadow_target_count_before_submit(token, cascade)
    }
    pub fn shadow_target_count_submitted(&mut self, token: u64, cascade: usize) -> bool {
        self.cull.shadow_target_count_submitted(token, cascade)
    }
    pub fn main_target_count_before_submit(&mut self, token: u64) -> bool {
        self.cull.main_target_count_before_submit(token)
    }
    pub fn main_target_count_submitted(&mut self, token: u64, queue: &wgpu::Queue) -> bool {
        if !self.cull.main_target_count_submitted(token) { return false; }
        let identity = self.cull.main_target_count_fact().identity;
        if identity.token == token {
            if let Some(witness) = self.main_count_completion.as_mut() {
                witness.submitted(identity, |signal|
                    queue.on_submitted_work_done(move || signal.complete()));
            }
        }
        true
    }
    pub fn main_target_count_commit(&mut self, token: u64) -> bool {
        let main = self.cull.main_target_count_commit(token);
        let dynamic_current = self.count_dynamic_stamp.is_some_and(|(request, stamp)|
            request == token &&
            self.cull.dynamic_row_relation(stamp) == cull::DynamicRowRelation::Unchanged);
        let palette_current = palette_request_current(
            self.palette_content_witness.as_deref(), self.count_palette_stamp, token);
        if main {
            if let Some(witness) = self.main_count_completion.as_mut() { witness.commit(token); }
            for cascade in 0..5 {
                if self.cull.shadow_target_count_commit(token, cascade) && cascade == 4 {
                    let identity = self.cull.shadow_target_count_fact(4).identity;
                    let key = self.gi_rsm_current_count_key();
                    if let (Some(cache), Some(key)) = (&mut self.gi_rsm_cached_count, key) {
                        if identity.token == token && dynamic_current && palette_current { cache.publish(key, identity); }
                    }
                }
            }
            if self.cull.local0_target_count_commit(token) {
                let identity = self.cull.local0_target_count_fact().identity;
                let key = self.local_current_count_key(0);
                if let (Some(caches), Some(key)) = (&mut self.local_cached_counts, key) {
                    if identity.token == token && dynamic_current && palette_current { caches[0].publish(key, identity); }
                }
            }
            self.cull.reflection_target_count_commit(token);
            let sky0_committed = self.cull.sky0_target_count_commit(token);
            if sky0_committed && self.interior_count_published_mask & 1 != 0 {
                let identity = self.cull.sky0_target_count_fact().identity;
                let key = self.interior_current_count_key(0);
                if let (Some(caches), Some(key)) = (&mut self.interior_cached_counts, key) {
                    if identity.token == token && dynamic_current && palette_current { caches[0].publish(key, identity); }
                }
            }
            if self.cull.batch_target_count_commit(token) {
                let copied = self.cull.batch_target_count_committed_sky_mask(token);
                let local_copied = self.cull.batch_target_count_committed_local_mask(token);
                for k in 1..self.local_publication_scope {
                    if local_copied & (1 << k) == 0 { continue; }
                    let identity = self.cull.batch_target_count_fact(4 + k - 1).identity;
                    let key = self.local_current_count_key(k);
                    if let (Some(caches), Some(key)) = (&mut self.local_cached_counts, key) {
                        if identity.token == token && dynamic_current && palette_current { caches[k].publish(key, identity); }
                    }
                }
                for i in 1..sky_vis::DIRECTION_COUNT {
                    if copied & (1 << (i - 1)) == 0 ||
                        self.interior_count_published_mask & (1 << i) == 0 { continue; }
                    let identity = self.cull.batch_target_count_fact(i - 1).identity;
                    let key = self.interior_current_count_key(i);
                    if let (Some(caches), Some(key)) = (&mut self.interior_cached_counts, key) {
                        if identity.token == token && dynamic_current && palette_current { caches[i].publish(key, identity); }
                    }
                }
            }
        }
        self.interior_count_published_mask = 0;
        main
    }
    pub fn main_target_count_abort(&mut self, token: u64) {
        if self.count_dynamic_stamp.is_some_and(|(request, _)| request == token) {
            self.count_dynamic_stamp = None;
        }
        if self.count_palette_stamp.is_some_and(|(request, _)| request == token) {
            self.count_palette_stamp = None;
        }
        if self.view_applicability.is_some_and(|p| p.identity.token == token) {
            self.view_applicability = None;
        }
        self.interior_count_published_mask = 0;
        if let Some(caches) = &mut self.interior_cached_counts {
            for cache in caches { cache.invalidate(); }
        }
        if let Some(cache) = &mut self.gi_rsm_cached_count { cache.invalidate(); }
        if let Some(caches) = &mut self.local_cached_counts {
            for cache in caches.iter_mut() { cache.invalidate(); }
        }
        if let Some(witness) = self.main_count_completion.as_mut() { witness.abort(token); }
        self.cull.main_target_count_abort(token);
        for cascade in 0..5 { self.cull.shadow_target_count_abort(token, cascade); }
        self.cull.local0_target_count_abort(token);
        self.cull.reflection_target_count_abort(token);
        self.cull.sky0_target_count_abort(token);
        self.cull.batch_target_count_abort(token);
    }
    pub fn main_target_count_fact(&mut self, device: &wgpu::Device) -> cull::MainCountFact {
        self.cull.harvest_main_target_count(device);
        self.cull.main_target_count_fact()
    }
    pub fn main_target_count_snapshot(&self) -> cull::MainCountFact {
        self.cull.main_target_count_fact()
    }
    pub fn take_main_count_probe_event(&mut self, lane: usize) -> Option<(u64, u32, u64, u64, u64, u64)> {
        self.cull.take_count_probe_event(lane)
    }
    pub fn retained_target_last_mutation(&self) -> u32 {
        self.cull.retained_target_last_mutation()
    }
    pub fn main_target_completion_fact(&self) -> main_count_completion::Fact {
        self.main_count_completion.as_ref().map_or(main_count_completion::Fact::default(),
            |witness| witness.fact(self.cull.instance_epoch()))
    }
    /// One renderer-owned snapshot. Every fact comes from its existing producer;
    /// the getter adds no dispatch, copy, or allocation to the render path.
    pub fn view_reference_facts(&mut self, device: &wgpu::Device)
        -> view_reference_facts::WgrViewReferenceFacts {
        use view_reference_facts::{aggregate_existing_counts, VIEWS};
        let request_token = self.cull.main_target_count_fact().identity.token;
        if !self.count_dynamic_stamp.is_some_and(|(token, stamp)|
            token != 0 && token == request_token &&
            self.cull.dynamic_row_relation(stamp) == cull::DynamicRowRelation::Unchanged) {
            return view_reference_facts::WgrViewReferenceFacts::default();
        }
        let completion = self.main_target_completion_fact();
        let mut facts = [cull::MainCountFact::default(); VIEWS];
        facts[0] = self.main_target_count_fact(device);
        for cascade in 0..4 {
            facts[1 + cascade] = self.shadow_target_count_fact(device, cascade);
        }
        for tile in 0..MAX_LOCAL_SHADOWS {
            facts[5 + tile] = if tile == 0 { self.local0_target_count_fact(device) }
                else { self.local_target_count_fact(device, tile) };
        }
        for direction in 0..sky_vis::DIRECTION_COUNT {
            facts[29 + direction] = if direction == 0 { self.sky0_target_count_fact(device) }
                else { self.batch_target_count_fact(device, direction - 1) };
        }
        facts[34] = self.gi_target_count_fact(device);
        facts[35] = self.reflection_target_count_fact(device);
        let mut published_cached = 0u64;
        if let Some(caches) = &self.local_cached_counts {
            for tile in 0..self.local_publication_scope {
                if caches[tile].fact(self.local_current_count_key(tile)) == facts[5 + tile] &&
                    facts[5 + tile].status != cull::MainCountStatus::Unknown {
                    published_cached |= 1u64 << (5 + tile);
                }
            }
        }
        if let Some(caches) = &self.interior_cached_counts {
            for direction in 0..sky_vis::DIRECTION_COUNT {
                if caches[direction].fact(self.interior_current_count_key(direction)) ==
                    facts[29 + direction] &&
                    facts[29 + direction].status != cull::MainCountStatus::Unknown {
                    published_cached |= 1u64 << (29 + direction);
                }
            }
        }
        if let Some(cache) = &self.gi_rsm_cached_count {
            if cache.fact(self.gi_rsm_current_count_key()) == facts[34] &&
                facts[34].status != cull::MainCountStatus::Unknown {
                published_cached |= 1u64 << 34;
            }
        }
        let mut snapshot = aggregate_existing_counts(completion, &facts,
            published_cached, self.view_applicability);
        // Count only exact current-request copies that are still in-flight and
        // still Unknown in the applicable set. The existing rings do not track
        // dropped copies, so report an explicit unavailable sentinel instead
        // of a misleading zero. Neither field changes the status/proof gates.
        snapshot.pending_samples = (self.cull.pending_target_count_mask(completion.identity)
            & snapshot.unknown & snapshot.required).count_ones();
        snapshot.dropped_samples = u32::MAX;
        snapshot
    }

    /// Internal read-only diagnostic. A matching COUNT input across unrelated
    /// epoch churn is *not* a current image and cannot enter the all-view
    /// absence mask. This does not harvest, dispatch, copy or mutate a cache.
    pub fn cached_count_epoch_diagnostic(&self) -> cached_count_equivalence::Snapshot {
        use cached_count_equivalence::Snapshot;
        let mut out = Snapshot::default();
        let Some(plan) = self.view_applicability else { return out; };
        let target = self.cull.retained_target_revision().and_then(|(model, revision)|
            (model == plan.identity.model_id && revision != 0)
                .then_some((model, plan.identity.source_generation, revision)));
        let epoch = self.cull.instance_epoch();
        if let Some(caches) = &self.local_cached_counts {
            for tile in 0..self.local_publication_scope {
                if plan.required & (1u64 << (5 + tile)) != 0 {
                    out.record(5 + tile, caches[tile].diagnose(
                        self.local_count_diagnostic_candidate(tile), target, epoch));
                }
            }
        }
        if let Some(caches) = &self.interior_cached_counts {
            for direction in 0..sky_vis::DIRECTION_COUNT {
                if plan.required & (1u64 << (29 + direction)) != 0 {
                    out.record(29 + direction, caches[direction].diagnose(
                        self.interior_count_diagnostic_candidate(direction), target, epoch));
                }
            }
        }
        if let Some(cache) = &self.gi_rsm_cached_count {
            if plan.required & (1u64 << 34) != 0 {
                out.record(34, cache.diagnose(self.gi_rsm_count_diagnostic_candidate(), target, epoch));
            }
        }
        out
    }

    fn gi_rsm_count_diagnostic_candidate(&self) -> Option<gi_rsm_cached_count::Key> {
        if !self.interior_sky_active() || !self.gi.rsm_eligible.get() ||
            self.gi.rsm_refresh.get() { return None; }
        let (generation, epoch) = self.gi_rsm_publication.as_ref()?.get().published()?;
        let (view, rendered_epoch, image) = self.gi_rsm_published_view?;
        if epoch != rendered_epoch || image != self.gi.rsm_image_generation ||
            !same_sky_view(view, self.gi.rsm_view) { return None; }
        let cull = self.cull.sky_count_cull_key(sky_vis::DIRECTION_COUNT)?;
        Some(gi_rsm_cached_count::Key::new(generation, image, view, epoch, cull)
            .with_dynamic_serial(self.cull.dynamic_image_mutation_serial()?)
            .with_palette_serial(self.palette_image_serial()?))
    }

    fn local_count_diagnostic_candidate(&self, index: usize) -> Option<local_cached_count::Key> {
        if index >= self.local_publication_scope || index >= self.local_shadow_count { return None; }
        let (publication, tile) = self.local_publications.as_ref()?.get(index)?.get().published()?;
        if tile.tile_index != index { return None; }
        let target = self.shadow_target.as_ref()?;
        let first_local = self.cull.shadow_view_count().checked_sub(self.local_shadow_count)?;
        let shape = (target.res, first_local, self.local_shadow_count as u32, self.shadow_gen);
        let cull = self.cull.shadow_count_cull_key(tile.cull_index)?;
        let dynamic_serial = self.cull.dynamic_image_mutation_serial()?;
        local_cached_count::Key::current(publication, tile, shape, self.local_cache_shape,
            target.layers, self.local_view_key[index], tile.instance_epoch, cull)
            .and_then(|key| self.palette_image_serial().map(|serial|
                key.with_dynamic_serial(dynamic_serial).with_palette_serial(serial)))
    }

    fn interior_count_diagnostic_candidate(&self, i: usize) -> Option<interior_cached_count::Key> {
        if !self.interior_sky_active() || i >= sky_vis::DIRECTION_COUNT { return None; }
        let (generation, direction, epoch) = self.interior_publications.as_ref()?
            .get(i)?.get().published()?;
        let (view, rendered_epoch) = self.interior_sky_rendered[i]?;
        if direction != i || epoch != rendered_epoch ||
            !same_sky_view(view, self.interior_sky_views[i]) { return None; }
        let cull = self.cull.sky_count_cull_key(i)?;
        Some(interior_cached_count::Key::new(i, generation, self.interior_sky_gen, view, epoch, cull)
            .with_dynamic_serial(self.cull.dynamic_image_mutation_serial()?)
            .with_palette_serial(self.palette_image_serial()?))
    }
    pub fn shadow_target_count_fact(&mut self, device: &wgpu::Device,
                                    cascade: usize) -> cull::MainCountFact {
        self.cull.harvest_shadow_target_count(device, cascade);
        self.cull.shadow_target_count_fact(cascade)
    }
    pub fn gi_target_count_fact(&mut self, device: &wgpu::Device) -> cull::MainCountFact {
        self.cull.harvest_shadow_target_count(device, 4);
        let raw = self.cull.shadow_target_count_fact(4);
        let key = self.gi_rsm_current_count_key();
        if let Some(cache) = &mut self.gi_rsm_cached_count {
            cache.observe(raw);
            self.cull.validate_target_fact(cache.fact(key))
        } else { raw }
    }

    fn gi_rsm_current_count_key(&self) -> Option<gi_rsm_cached_count::Key> {
        if !self.interior_sky_active() || !self.gi.rsm_eligible.get() ||
            self.gi.rsm_refresh.get() { return None; }
        let (generation, epoch) = self.gi_rsm_publication.as_ref()?.get().published()?;
        let (view, rendered_epoch, image) = self.gi_rsm_published_view?;
        if epoch != rendered_epoch || epoch != self.cull.instance_epoch() ||
            image != self.gi.rsm_image_generation ||
            !same_sky_view(view, self.gi.rsm_view) { return None; }
        let cull = self.cull.sky_count_cull_key(sky_vis::DIRECTION_COUNT)?;
        Some(gi_rsm_cached_count::Key::new(generation, image, view, epoch, cull)
            .with_dynamic_serial(self.cull.dynamic_image_mutation_serial()?)
            .with_palette_serial(self.palette_image_serial()?))
    }
    pub fn local0_target_count_fact(&mut self, device: &wgpu::Device) -> cull::MainCountFact {
        self.cull.harvest_local0_target_count(device);
        let raw = self.cull.local0_target_count_fact();
        let key = self.local_current_count_key(0);
        if let Some(caches) = &mut self.local_cached_counts {
            caches[0].observe(raw);
            self.cull.validate_target_fact(caches[0].fact(key))
        } else { raw }
    }

    pub fn local_target_count_fact(&mut self, device: &wgpu::Device, tile: usize) -> cull::MainCountFact {
        if !(1..MAX_LOCAL_SHADOWS).contains(&tile) { return cull::MainCountFact::default(); }
        self.cull.harvest_batch_target_count(device);
        let raw = self.cull.batch_target_count_fact(4 + tile - 1);
        if tile >= self.local_publication_scope { return raw; }
        let key = self.local_current_count_key(tile);
        if let Some(caches) = &mut self.local_cached_counts {
            caches[tile].observe(raw);
            self.cull.validate_target_fact(caches[tile].fact(key))
        } else { raw }
    }

    fn local_current_count_key(&self, index: usize) -> Option<local_cached_count::Key> {
        if index >= self.local_publication_scope || index >= self.local_shadow_count { return None; }
        let (publication, tile) = self.local_publications.as_ref()?.get(index)?.get().published()?;
        if tile.tile_index != index { return None; }
        let target = self.shadow_target.as_ref()?;
        let first_local = self.cull.shadow_view_count().checked_sub(self.local_shadow_count)?;
        let shape = (target.res, first_local, self.local_shadow_count as u32, self.shadow_gen);
        let cull = self.cull.shadow_count_cull_key(tile.cull_index)?;
        let dynamic_serial = self.cull.dynamic_image_mutation_serial()?;
        local_cached_count::Key::current(publication, tile, shape, self.local_cache_shape,
            target.layers, self.local_view_key[index], self.cull.instance_epoch(), cull)
            .and_then(|key| self.palette_image_serial().map(|serial|
                key.with_dynamic_serial(dynamic_serial).with_palette_serial(serial)))
    }

    pub fn reflection_target_count_fact(&mut self, device: &wgpu::Device) -> cull::MainCountFact {
        self.cull.harvest_reflection_target_count(device);
        self.cull.reflection_target_count_fact()
    }
    pub fn sky0_target_count_fact(&mut self, device: &wgpu::Device) -> cull::MainCountFact {
        self.cull.harvest_sky0_target_count(device);
        let raw = self.cull.sky0_target_count_fact();
        let key = self.interior_current_count_key(0);
        if let Some(caches) = &mut self.interior_cached_counts {
            caches[0].observe(raw);
            self.cull.validate_target_fact(caches[0].fact(key))
        } else { raw }
    }

    fn interior_current_count_key(&self, i: usize) -> Option<interior_cached_count::Key> {
        if !self.interior_sky_active() || i >= sky_vis::DIRECTION_COUNT { return None; }
        let (generation, direction, epoch) = self.interior_publications.as_ref()?
            .get(i)?.get().published()?;
        let (view, rendered_epoch) = self.interior_sky_rendered[i]?;
        if direction != i || epoch != rendered_epoch || epoch != self.cull.instance_epoch() ||
            !same_sky_view(view, self.interior_sky_views[i]) { return None; }
        let cull = self.cull.sky_count_cull_key(i)?;
        Some(interior_cached_count::Key::new(i, generation, self.interior_sky_gen, view, epoch, cull)
            .with_dynamic_serial(self.cull.dynamic_image_mutation_serial()?)
            .with_palette_serial(self.palette_image_serial()?))
    }

    pub fn cull_dispatch(
        &self,
        encoder: &mut wgpu::CommandEncoder,
        timers: &crate::gpu_timers::GpuTimers,
    ) {
        if !self.gpu_driven_enabled {
            return;
        }
        // PERF-005: encoder-level bracket (the cull is three standalone compute passes), so this
        // measures the whole COUNT -> EMIT -> SCATTER chain including the clears in front of it.
        timers.cpu_begin(crate::gpu_timers::Region::ObjCullMain);
        timers.begin(encoder, crate::gpu_timers::Region::ObjCullMain);
        self.cull.dispatch(encoder);
        timers.end(encoder, crate::gpu_timers::Region::ObjCullMain);
        timers.cpu_end(crate::gpu_timers::Region::ObjCullMain);
    }

    /// FOREST-VOX: the main view's cull inputs for forest_vox's selection pass.
    pub fn vox_cull_inputs(&self) -> Option<(&wgpu::Buffer, &wgpu::Buffer, &wgpu::Buffer, &wgpu::Buffer, u32)> {
        if !self.gpu_driven_enabled {
            return None;
        }
        self.cull.vox_inputs()
    }

    /// FOREST-VOX: flag `model`'s levels from `far_level` up for the voxel volume; returns the
    /// first flagged level's LOD resolution (where the hand-over band starts), None if refused.
    pub fn set_vox_levels(&mut self, model: u32, far_level: u32) -> Option<f32> {
        self.cull.set_vox_levels(model, far_level)
    }

    pub fn cull_dispatch_reflection(&self, encoder: &mut wgpu::CommandEncoder) -> bool {
        self.gpu_driven_enabled && self.cull.dispatch_reflection(encoder)
    }

    // Whether the color-pass Hi-Z occlusion path is live this frame: GPU-driven on, occlusion
    // enabled, and the color cull view prepared (Hi-Z bound). When false the color draw reuses
    // the main frustum-cull args. Consulted by lib.rs to gate the Hi-Z build + color dispatch.
    pub fn occlusion_active(&self) -> bool {
        self.gpu_driven_enabled && self.occlusion_enabled && self.cull.color_active()
    }

    // Runtime toggle (ImGui Culling tab / WGR_GPU_OCCLUSION): enable/disable GPU Hi-Z occlusion.
    // Takes effect next frame (prepare_cull (re)allocates or drops the color view).
    pub fn set_occlusion_enabled(&mut self, enabled: bool) {
        self.occlusion_enabled = enabled;
    }

    // Build this frame's Hi-Z pyramid from the post-prepass depth (§5). Recorded AFTER the depth
    // prepass render pass closes and BEFORE cull_dispatch_color. No-op unless occlusion is active.
    pub fn build_hiz(&mut self, device: &wgpu::Device, encoder: &mut wgpu::CommandEncoder) {
        if !self.occlusion_active() {
            return;
        }
        let Some(depth) = self.depth_sample_view.clone() else {
            return;
        };
        // MSAA: depth_sample_view is the resolved single-sample target, which is stale until the
        // resolve pass fills it from this frame's freshly-completed prepass depth. No-op at 1x
        // (depth_sample_view is the depth target's own aspect, already current).
        self.resolve_depth_sample(encoder);
        self.hiz.build(device, encoder, &depth);
        self.occl_prev = self.occl_cur.take();
    }

    // MSAA depth -> single-sample nearest (depth_sample_view). No-op at 1x, where
    // depth_sample_view is the depth target's own aspect and is already current. Both Hi-Z and
    // GTAO need this, and only one of them may be active, so it is its own call.
    fn resolve_depth_sample(&self, encoder: &mut wgpu::CommandEncoder) {
        if let Some(dr) = self.depth_resolve.as_ref() {
            dr.resolve(encoder);
        }
    }

    // Render-target size the GTAO pass works at (== the depth target).
    pub fn render_size(&self) -> (u32, u32) {
        self.depth_size
    }

    /// REN-OBJ-003 + REN-ATM-001: the last harvested object fragment census (mip-feedback
    /// header words 0..7). Word map in gpu_driven.wgsl.
    pub fn object_fragment_census(&self) -> [u32; 8] {
        self.mip_feedback.fragment_counts()
    }

    pub fn set_material_debug(&mut self, view: u32, flags: u32) {
        self.material_debug_view = view;
        self.material_debug_flags = flags;
    }

    /// DZ-005 — publish this frame's water surface animation into the frame UBO.
    ///
    /// `time` is the engine's own water clock (`WgrWaterParams.time` = `Glob.time`), so the
    /// ripple pauses exactly when the simulation does and two launches of the same test
    /// mission animate identically. The ripple strength is *not* taken from the caller: it is
    /// an A/B switch fixed at construction from `WGR_WATER_RIPPLE`, so a before/after capture
    /// is two runs of one binary with one term different, which is the only comparison that
    /// cannot drift.
    ///
    /// `flow_slot` is the bindless slot of the world's river flow map (0 = none; Chernarus
    /// ships none at all), and `flow_strength` its `StreamSpeedInfl`.
    /// Fraction of the draw distance at which distance fog reaches FULL. 1.0 restores the
    /// behaviour from before this existed (fog saturates only at the far plane); lower closes the
    /// horizon earlier, hiding the terrain grid's edge and the object cull ring. Clamped in the
    /// shader as well, so a garbage push cannot black the screen.
    pub fn set_fog_far_close(&mut self, close: f32) {
        self.fog_far[0] = close.clamp(0.3, 1.0);
    }

    // REN-TEMP-001D: render-scale texture LOD (frame.wgsl `renscale`). `scale` is
    // render_width / output_width; 1.0 (or anything >= 1.0) writes the all-zero native lane.
    // WGR_MIP_BIAS overrides the derived log2(scale) bias — the A/B knob for the
    // sharpness-vs-distant-shimmer trade under a temporal upscaler (0 = no bias, softest
    // and calmest; log2(0.67) = -0.58 is the textbook value and the default).
    pub fn set_mip_bias_override(&mut self, bias: Option<f32>) {
        self.mip_bias_override = bias;
    }

    pub fn mip_bias_effective(&self) -> f32 {
        self.render_scale_lane[0]
    }

    /// SEASON-LEAVES: the share of a generated tree's leaves autumn or winter has taken, 0..1
    /// (veg_sway.wgsl season_leaf_gone), and how far the rest have coloured (gpu_driven.wgsl fs_gpu).
    /// Clamped; NaN reads as 0 (the summer crown).
    /// GROVE-SEASONS: `turn` may be negative (-1..0 = the spring freshness of new leaves); the generated
    /// trees' fs_gpu only reads turn > 0, so a negative turn leaves them green.
    pub fn set_leaf_season(&mut self, loss: f32, turn: f32) {
        let unit = |v: f32| if v.is_finite() { v.clamp(0.0, 1.0) } else { 0.0 };
        self.leaf_loss = unit(loss);
        self.leaf_turn = if turn.is_finite() { turn.clamp(-1.0, 1.0) } else { 0.0 };
    }

    /// The cascades' season lane (ShadowPassUbo cam_pos.w): the loss, NEGATIVE in spring (turn < 0) so the
    /// shadow shader knows which way a tree's own timing shifts it (veg_sway.wgsl grove_season_loss);
    /// gpu_driven_shadow.wgsl reads abs() for the loss.
    fn shadow_season_lane(&self) -> f32 {
        if self.leaf_turn < 0.0 { -self.leaf_loss } else { self.leaf_loss }
    }

    pub fn set_render_scale_lane(&mut self, scale: f32) {
        let over = self.mip_bias_override;
        self.render_scale_lane = if scale < 1.0 && scale > 0.0 {
            // Default = HALF the textbook log2(scale): the owner's measured sweet spot
            // on this content (2026-08-29) — full bias keeps distant grass/terrain above
            // the frequency the accumulator can settle and reads as far-field shimmer.
            // Still scale-derived per plan §8; WGR_MIP_BIAS pins an absolute value.
            let bias = over.unwrap_or_else(|| 0.5 * scale.log2()).clamp(-4.0, 0.0);
            // Gradient scale for textureSampleGrad paths mirrors the bias: 2^bias.
            [bias, bias.exp2(), 0.0, 0.0]
        } else {
            [0.0; 4]
        };
        // z/w belong to AST-012A and are rewritten every frame by the caller straight after
        // this; writing them here as zeros first is what keeps "feedback off" the state a
        // renderer that never calls the setter below ends up in.
    }

    /// AST-012A — allocate the mip-feedback buffer for `capacity` bindless slots and publish
    /// this frame's rotation pair into `renscale.zw`. Called once per frame BEFORE the cameras
    /// are uploaded (the pair travels in the camera uniform) and before the frame's first
    /// object draw.
    pub fn ensure_mip_feedback(&mut self, device: &wgpu::Device, capacity: u32) {
        // Allocated even when the instrument is OFF, at one word instead of the full table.
        // Binding 8 is part of the shared group-1 layout, so an absent buffer would leave every
        // GPU-driven bind group unbuildable and take the whole object draw with it — the
        // ablation arm must change what the shader writes, never whether it can run.
        let capacity = if self.mip_feedback.enabled() {
            capacity
        } else {
            1
        };
        if self.mip_feedback.ensure(device, capacity) {
            self.mip_feedback_grew = true;
        }
        self.mip_feedback.advance();
        let (group, groups) = self.mip_feedback.lane();
        self.render_scale_lane[2] = group as f32;
        self.render_scale_lane[3] = groups as f32;
    }

    /// Advance the rotation and zero the per-slot codes. Must be recorded into the frame
    /// encoder before the first object draw.
    pub fn begin_frame_mip_feedback(&mut self, encoder: &mut wgpu::CommandEncoder) {
        self.mip_feedback.begin_frame(encoder);
    }

    /// Copy this frame's codes into the readback ring (after the last object draw, before submit).
    pub fn resolve_mip_feedback(&mut self, encoder: &mut wgpu::CommandEncoder) {
        self.mip_feedback.resolve(encoder);
    }

    /// Drain completed mip-feedback readbacks (after queue.submit).
    pub fn harvest_mip_feedback(&mut self, device: &wgpu::Device) {
        self.mip_feedback.harvest(device);
    }

    pub fn invalidate_texture_feedback(&mut self, slot: u32) {
        self.mip_feedback.invalidate_slot(slot);
    }

    pub fn mip_feedback_state(&self) -> &MipFeedback {
        &self.mip_feedback
    }

    /// The three OnSurface (road / decal) per-pixel depth-conform knobs, live from the dev
    /// panel. They ride the reserved `fogfar` yzw lanes, so nothing about the struct layout or
    /// the C ABI moves. 0 in any lane means "use the shipped default", which is what an
    /// unwritten camera and every headless run get.
    ///
    /// Live rather than pipeline override constants because they WERE constants: finding the
    /// value that closes a road on Malden cost one rebuild and one redeploy per sample.
    pub fn set_road_conform(&mut self, flat: f32, per_m: f32, max_frac: f32) {
        self.fog_far[1] = flat.clamp(0.0, 1.0);
        self.fog_far[2] = per_m.clamp(0.0, 0.2);
        // Wide on purpose. The DEFAULT is bounded at 0.04 (see Engine::RoadSettings), because
        // past it a road is pulled far enough forward to draw over houses; the control itself
        // is the user's to push.
        self.fog_far[3] = max_frac.clamp(0.0, 2.0);
    }

    pub fn set_water_anim(&mut self, time: f32, flow_slot: u32, flow_strength: f32) {
        self.water_anim[0] = time;
        self.water_anim[2] = flow_strength;
        self.water_anim[3] = flow_slot as f32;
    }

    // All cameras receive the effective state. The ablation is object-only, leaving terrain
    // snow and the owner's profile alone. Return bounded opt-in evidence through the game log.
    pub fn set_snow_surface(&mut self, params: [f32; 4]) -> Option<String> {
        let effective = if self.object_snow_enabled { params } else { [0.0, -1.0, 0.0, 0.0] };
        let changed = self.snow_surface != effective;
        self.snow_surface = effective;
        if self.snow_surface_trace && self.snow_surface_trace_rows < 32
            && (changed || self.snow_surface_trace_rows == 0) {
            self.snow_surface_trace_rows += 1;
            Some(format!("wgpu object snow: enabled={} deposit={:.4} snowlineHeight={:.2} snowlineRange={:.2} snowlineDepth={:.4}",
                u8::from(self.object_snow_enabled), effective[0], effective[1], effective[2], effective[3]))
        } else { None }
    }

    pub fn set_layer_fog_requested(&mut self, active:bool) {self.layer_fog_requested=active;}
    /// Highest terrain point of the loaded world (NaN = unknown); see weather_cover::snow_for_cover.
    pub fn set_world_max_height(&mut self, h: f32) {self.world_max_height=h;}
    pub fn set_terrain_height_blocks(&mut self, blocks: Option<std::sync::Arc<crate::terrain::HeightBlocks>>) {
        self.terrain_height_blocks = blocks;
    }
    // Exact current encoder publication, not yesterday's committed map. Overflow
    // remains a GPU refusal through the real COUNT/EMIT buffers.
    pub fn layer_fog_weather_inputs(&self)->crate::layered_fog::WeatherInputs {
        let maps=[&self.weather_cover,&self.weather_cover_far];
        let retained=self.gpu_driven_enabled && self.cull.instance_count()>0;
        crate::layered_fog::WeatherInputs {
            views:std::array::from_fn(|i|maps[i].target.as_ref().map(|(_,v)|v).unwrap_or(&maps[i].dummy).clone()),
            matrices:std::array::from_fn(|i|maps[i].view.map(|v|v.view_proj.to_cols_array_2d()).unwrap_or([[0.0;4];4])),
            controls:std::array::from_fn(|i|maps[i].params(maps[i].publication.get().readable(maps[i].identity))),
            counts:std::array::from_fn(|i|if retained {self.cull.sky_counter_buf(if i==0 {weather_cover::CULL_VIEW}else{weather_cover::FAR_CULL_VIEW}).cloned()}else{None}),
            capacities:[if retained {self.cull.variant_capacity()}else{0};2],
        }
    }
    /// TUNNEL-OPTIK A3-A5: this frame's underground local-light lane (frame.wgsl `cave`).
    pub fn set_cave_lane(&mut self, lane: [f32; 4]) {
        self.cave_lane = lane;
    }

    pub fn set_ground_weather(&mut self, params: [f32; 4]) {
        self.ground_weather = params;
    }

    pub fn gtao_settings(&self) -> &GtaoSettings {
        &self.gtao_settings
    }

    /// Screen pixels per marched AO sample (1 = per pixel, 2 = per 2x2 block).
    pub fn gtao_scale(&self) -> u32 {
        self.gtao_scale
    }

    /// Live override for the AO march resolution, for the dev panel's AO quality control.
    /// Clamped to 1..=2: the block-replicate + bilateral-upsample argument holds for a 2x2 block,
    /// and past that the denoise can no longer reconstruct a contact shadow it never sampled.
    pub fn set_gtao_scale(&mut self, scale: u32) {
        self.gtao_scale = scale.clamp(1, 2);
    }

    /// RFG-085: the sky-bake gate's knobs (see `finish_sky_bake`). Applies to bakes that
    /// finish after the call; volumes already kept stay until the next world load.
    pub fn set_sky_bake_gate(&mut self, min_enclosed: f32, budget_mb: u32) {
        self.sky_gate_min_enclosed = min_enclosed.clamp(0.0, 1.0);
        self.sky_gate_budget_bytes = budget_mb as u64 * 1_048_576;
    }

    pub fn gtao_debug_on(&self) -> bool {
        self.gtao_settings.enabled && self.gtao_settings.debug_mode > 0
    }

    pub fn set_gtao_settings(&mut self, s: GtaoSettings) {
        self.gtao_settings = s;
    }

    // GTAO + its bilateral denoise (screen-space-ao-plan §3/§4), recorded after the depth+normal
    // prepass and before the forward colour pass. Reads the resolved single-sample depth/normal;
    // writes the AO target the ambient terms sample.
    //
    // `camera` selects which camera's unprojection to use and MUST be the one the prepass
    // rasterised with — the depth buffer this reads is that camera's.
    pub fn render_gtao(
        &mut self,
        device: &wgpu::Device,
        queue: &wgpu::Queue,
        encoder: &mut wgpu::CommandEncoder,
        camera: usize,
        timers: &crate::gpu_timers::GpuTimers,
        // HW-RT: the bindless textures, for the ray query's alpha test (only touched with RT active).
        textures: &mut crate::textures::SharedTextures,
    ) {
        let s = self.gtao_settings;
        if !s.enabled || self.gtao_force_off {
            return;
        }
        let Some(&[proj_xx, proj_yy, near]) = self.cam_gtao_proj.get(camera) else {
            return;
        };
        let (w, h) = self.depth_size;
        // Timed in three parts because they answer different questions: PREP is the fixed setup
        // cost paid before any AO exists (and is partly shared with occlusion culling), COMPUTE
        // scales with slices x steps, and BLUR scales with its radius. One combined number would
        // hide which knob to reach for.
        timers.begin(encoder, crate::gpu_timers::Region::GtaoPrep);
        // Hi-Z may have resolved the depth already this frame, but it only runs when occlusion
        // culling is on. Recording it twice would be redundant GPU work, not a correctness bug;
        // skipping it when occlusion is off would make GTAO read a stale depth buffer, which is
        // the far worse failure and would look like AO lagging the camera by a frame.
        if !self.occlusion_active() {
            self.resolve_depth_sample(encoder);
        }
        // MSAA only: reduce the prepass normal to single-sample (sample 0). No-op at 1x, where
        // GTAO was bound to the prepass normal target directly.
        if let Some(nr) = self.normal_resolve.as_ref() {
            nr.resolve(encoder);
        }
        // Linear-view-Z chain from this frame's resolved depth. Must precede the GTAO dispatch;
        // wgpu barriers the storage writes -> GTAO's textureLoads.
        //
        // `top_mip` is both what the shader is told it may climb to AND how far the chain is
        // actually built: they are the same number by construction, so the build can never
        // produce a level nothing reads (at the shipped max_mip = 0 that is the whole reduce
        // chain) nor stop short of one the march would sample.
        let top_mip = s.max_mip.min(self.gtao_depth_mips.mips().saturating_sub(1));
        // REFLECT-001 R.5b: the reflection march walks this chain hierarchically up to level 6
        // (64-pixel tiles, shader3d.wgsl reflect_ssr). GTAO alone builds nothing above its own
        // top (none at the shipped default), and an unbuilt level reads zero there -- the march
        // then never skipped a tile and spent its budget climbing and descending in place: half
        // the reach, so far ground and buildings went missing from the paint (test 2026-10-31,
        // 151ab46). Building to 6 is six small dispatches; GTAO is still told its own top.
        let ssr_top = if (crate::gfx3d::reflect_ssr::ssr_level_marches(crate::sky::env_prefilter::level())
            && crate::gfx3d::reflect_ssr::ssr_enabled_by_env())
            // REN-GI-012: the screen-space GI rays walk the same pyramid.
            || self.ssgi.enabled
            // SSR-ALL walks it too.
            || self.ssr_all.enabled
        {
            6
        } else {
            0
        };
        let build_top = top_mip.max(ssr_top).min(self.gtao_depth_mips.mips().saturating_sub(1));
        if let Some(depth) = self.depth_sample_view.clone() {
            self.gtao_depth_mips
                .build(device, queue, encoder, &depth, near, build_top);
        }
        timers.end(encoder, crate::gpu_timers::Region::GtaoPrep);
        self.gtao.upload(
            queue,
            &GtaoParams {
                proj: [proj_xx, proj_yy, near, top_mip as f32],
                screen: [
                    w as f32,
                    h as f32,
                    1.0 / w.max(1) as f32,
                    1.0 / h.max(1) as f32,
                ],
                tuning: [
                    // SSILVB-001 brings its own reach (see ssilvb_now).
                    ssilvb_now().map_or(s.radius_m, |v| v.0).max(0.01),
                    s.strength.max(0.0),
                    s.slices.max(1) as f32,
                    s.steps.max(1) as f32,
                ],
                limits: [
                    s.max_radius_px.max(2.0),
                    // SSILVB-001: the slab thickness, in place of GTAO's thickness falloff.
                    ssilvb_now().map_or(s.thickness, |v| v.1).max(0.01),
                    // Must match the `scale` handed to `dispatch` below — see its comment.
                    self.gtao_scale.max(1) as f32,
                    // RFG-124: 1 = the old fade toward a 90-degree horizon (WGR_GTAO_FADE_LEGACY=1).
                    if gtao_fade_legacy() { 1.0 } else { 0.0 },
                ],
            },
        );
        self.gtao_blur.upload(
            queue,
            w,
            h,
            s.blur_radius,
            s.blur_depth_scale,
            s.blur_normal_power,
        );
        timers.begin(encoder, crate::gpu_timers::Region::GtaoCompute);
        self.gtao.dispatch(encoder, w, h, self.gtao_scale);
        timers.end(encoder, crate::gpu_timers::Region::GtaoCompute);
        timers.begin(encoder, crate::gpu_timers::Region::GtaoBlur);
        self.gtao_blur.dispatch(encoder, w, h);
        timers.end(encoder, crate::gpu_timers::Region::GtaoBlur);
        // REFLECT-001 R.6: the reflection march, once per pixel, off the same chain and normal.
        if let (Some(mips), Some(normal), Some((proj, view))) = (
            self.gtao_depth_mips.view().cloned(),
            self.normal_sample_view
                .clone()
                .or_else(|| self.normal.as_ref().map(|(_, v)| v.clone())),
            self.cam_ssr_mats.get(camera).copied(),
        ) {
            self.reflect_ssr
                .dispatch_trace(device, queue, encoder, &mips, &normal, self.depth_gen, &proj, &view);
            // SSS-BEND-001: the screen-space sun-shadow mask, off the same chain, before the colour pass.
            if self.sss_bend.enabled {
                self.sss_bend.dispatch(device, queue, encoder, &mips, &normal, self.depth_gen, proj_xx, proj_yy, near, &view, self.sun_dir);
                // HW-RT phase 1: the acceleration structures + the ray-traced tightening of that mask.
                // Inert (nothing created or dispatched) unless RT is active and a consumer is on.
                self.rt_after_sss(device, queue, encoder, camera, &mips, &normal, proj_xx, proj_yy, near, &view, textures);
            }
            // SSR-ALL: the reflections of every non-classified surface, off the same chain, normal
            // and previous image, before the colour pass. Timed by FrameTotal A/B (no own row:
            // a new region would change the C ABI's region count).
            if self.ssr_all.enabled {
                self.ssr_all.dispatch(
                    device,
                    queue,
                    encoder,
                    &mips,
                    &normal,
                    self.depth_gen,
                    self.reflect_ssr.color_view(),
                    self.reflect_ssr.generation,
                    self.reflect_ssr.prev_ready(),
                    self.reflect_ssr.prev_mips(),
                    &proj,
                    &view,
                );
            }
            // REFLECT-VOL: what the opaque reflective pixels' rays meet in the voxel scene, at half
            // resolution, where the screen-space march may not answer (the colour pass decides).
            if self.reflect_volume.enabled && self.reflect_ssr.march_on() {
                if let Some(camera_bind) = self.cameras.bind.as_ref() {
                    let cam_off = (camera as u64 * self.cameras.stride) as u32;
                    self.reflect_volume.dispatch(
                        device,
                        queue,
                        encoder,
                        camera_bind,
                        cam_off,
                        &mips,
                        &normal,
                        self.depth_gen,
                        &self.gi.voxel,
                        &proj,
                        &view,
                    );
                }
            }
            // REN-GI-012: the screen-space GI, off the same chain and normal, before the colour pass.
            if self.ssgi.enabled {
                if let Some(camera_bind) = self.cameras.bind.as_ref() {
                    let cam_off = (camera as u64 * self.cameras.stride) as u32;
                    // HW-RT phase 2 (rt_gi.rs): with WGR_RT_GI=1 and this frame's RT scene built, rays
                    // against the TLAS replace the screen-space march; everything after is SSGI's.
                    let rt_ready = rt_gi::on_this_frame() && self.rt.tlas().is_some() && self.rt.geom_buffer().is_some();
                    let mut rt_fn;
                    let rt_trace: Option<&mut dyn FnMut(&mut wgpu::CommandEncoder, ssgi::RtTraceFrame<'_>)> = if rt_ready {
                        let (tex_layout, tex_bind, _) = textures.rt_compute_bind(device);
                        let rt_gi = &mut self.rt_gi;
                        let rt = &self.rt;
                        let pool = &self.pool;
                        let cameras_layout = &self.cameras.layout;
                        let (mips_r, normal_r) = (&mips, &normal);
                        let depth_gen = self.depth_gen;
                        let prev_color = self.reflect_ssr.color_view();
                        let prev_gen = self.reflect_ssr.generation;
                        let prev_ok = self.reflect_ssr.prev_ready();
                        let to_sun_world = self.sun_dir;
                        let full = self.depth_size;
                        let (proj_r, view_r) = (&proj, &view);
                        rt_fn = move |enc: &mut wgpu::CommandEncoder, f: ssgi::RtTraceFrame<'_>| {
                            let g = rt_gi.get_or_insert_with(|| rt_gi::RtGi::new(device, cameras_layout, tex_layout));
                            let scene = rt_gi::RtGiScene {
                                tlas: rt.tlas().unwrap(),
                                tlas_gen: rt.tlas_generation,
                                geoms: rt.geom_buffer().unwrap(),
                                geoms_gen: rt.geom_generation,
                                pool_v: pool.vbuf(),
                                pool_i: pool.ibuf(),
                                pool_gen: pool.generation(),
                                tex_bind,
                                to_sun_world,
                            };
                            g.trace(
                                device, queue, enc, camera_bind, cam_off, &scene, mips_r, normal_r, depth_gen, prev_color, prev_gen,
                                prev_ok, f.sampler, f.raw, f.raw_gen, f.dims, proj_r, f.reproj_view, f.inv_view, view_r, full, f.frame,
                                f.prev_mip,
                            );
                        };
                        Some(&mut rt_fn)
                    } else {
                        None
                    };
                    self.ssgi.dispatch(
                        device,
                        queue,
                        encoder,
                        camera_bind,
                        cam_off,
                        &mips,
                        &normal,
                        self.depth_gen,
                        self.reflect_ssr.color_view(),
                        self.reflect_ssr.generation,
                        self.reflect_ssr.prev_ready(),
                        &proj,
                        &view,
                        self.depth_size,
                        timers,
                        rt_trace,
                    );
                }
            }
        }
    }

    // Record the color-pass occlusion cull (main_occlude), reading this frame's Hi-Z. Recorded
    // after build_hiz and before the color pass. No-op unless occlusion is active.
    pub fn cull_dispatch_color(&self, encoder: &mut wgpu::CommandEncoder) {
        if !self.occlusion_active() {
            return;
        }
        self.cull.dispatch_color(encoder);
    }

    // Record one cull dispatch per active shadow cascade (§6 multi-view), producing each
    // cascade's depth-pass indirect args. Recorded before render_shadow_passes so wgpu barriers
    // the compute writes -> the depth pass's indirect reads. No-op when GPU-driven is off.
    pub fn cull_dispatch_shadows(
        &self,
        encoder: &mut wgpu::CommandEncoder,
        timers: &crate::gpu_timers::GpuTimers,
    ) {
        self.shadow_cull_skipped_mask.set(0);
        if !self.gpu_driven_enabled {
            return;
        }
        // PERF-005: ONE bracket over every cascade's cull, not one per cascade. The per-cascade
        // question this instrumentation exists to answer is about the DEPTH RENDER cost
        // (ShadowCascade0..3), which is where the geometry actually rasterises; splitting the
        // cull too would spend four more query pairs to resolve a sub-0.1 ms item.
        timers.cpu_begin(crate::gpu_timers::Region::ObjCullShadow);
        timers.begin(encoder, crate::gpu_timers::Region::ObjCullShadow);
        // LGT-026: a local view whose tile is being re-used does not need its cull re-run either
        // -- nothing consumes the args it would produce. The cull views are laid out cascades
        // first, locals after (see prepare_cull), and `local_view_refresh` is the SAME set the
        // depth pass skips by, so the two cannot disagree about which tiles are being rebuilt.
        let n_cascades = self
            .cull
            .shadow_view_count()
            .saturating_sub(self.local_shadow_count);
        // PERF-SHADOW-CULL-SKIP: the same holds for a far sun cascade the engine KEPT from an
        // earlier frame (UpdateShadowCascadeCache) -- render_shadow_passes skips its depth pass
        // under exactly this test, so its cull's args were computed and never read. The cull has
        // no other output (no demand/residency writes). render_shadow_passes re-dispatches a
        // skipped cull itself should a skipped cascade render after all, so the two cannot
        // disagree. WGR_SHADOW_CULL_SKIP=0 culls every cascade every frame.
        let keep = if shadow_cull_skip() && self.shadow_gen_rendered.get() == self.shadow_gen {
            self.shadow_keep_mask.get()
        } else {
            0
        };
        let mut skipped = 0u32;
        for c in 0..self.cull.shadow_view_count() {
            if c >= n_cascades && !self.local_view_refresh.contains(&(c - n_cascades)) {
                continue;
            }
            if c < n_cascades && c < 32 && (keep >> c) & 1 != 0 {
                skipped |= 1 << c;
                continue;
            }
            // SHADOW-CACHE: a split cascade culls inside render_shadow_passes, in the order its
            // two partitions are drawn (static re-draw first, then the canopies).
            if c < n_cascades && c < 4 && (self.shadow_split_mask.get() >> c) & 1 != 0 {
                continue;
            }
            let dispatched = self.cull.dispatch_shadow(encoder, c);
            if dispatched && c >= n_cascades && c - n_cascades < self.local_publication_scope &&
                self.local_view_refresh.contains(&(c - n_cascades)) {
                if let Some(cells) = &self.local_publications {
                    let cell = &cells[c - n_cascades];
                    let mut state = cell.get(); state.cull_recorded(c); cell.set(state);
                }
            }
            if dispatched &&
                (self.geometry_pass_facts.is_some() ||
                 (c < n_cascades && self.cull.shadow_count_armed(c)) ||
                 (c == n_cascades && self.cull.local0_count_armed()) ||
                 (c >= n_cascades && self.cull.batch_target_count_armed())) &&
                c < u32::BITS as usize {
                self.geometry_shadow_cull_mask.set(self.geometry_shadow_cull_mask.get() | (1 << c));
            }
        }
        self.shadow_cull_skipped_mask.set(skipped);
        timers.end(encoder, crate::gpu_timers::Region::ObjCullShadow);
        timers.cpu_end(crate::gpu_timers::Region::ObjCullShadow);
    }

    // Draw the GPU-driven retained set into cascade `c`'s depth map, INSIDE that cascade's
    // already-open depth render pass (see render_shadow_passes). One multi_draw per pipeline
    // variant over the cascade's cull args; the shadow pass UBO (group 0) supplies this
    // cascade's light-VP via the dynamic offset. No-op when GPU-driven is off or the cascade
    // has no bind/args yet.
    fn draw_gpu_driven_shadow(
        &self,
        pass: &mut wgpu::RenderPass<'_>,
        textures: &SharedTextures,
        pass_ubo_off: u32,
        c: usize,
    ) -> bool {
        self.draw_gpu_driven_depth(
            pass,
            textures,
            pass_ubo_off,
            self.gpu_shadow_group1.get(c).and_then(|b| b.as_ref()),
            self.cull.shadow_out_args(c),
            self.cull.shadow_counter_buf(c),
        )
    }

    // Depth-only GPU-driven draw for ONE view whose VP lives in the shadow pass UBO: a shadow
    // cascade, or the interior sky-visibility map. Same pipeline, same group layouts, same
    // forward-Z convention — only the pass-UBO slot, the records bind and the indirect args
    // differ, which is exactly why the sky map needed no new pipeline.
    fn draw_gpu_driven_depth(
        &self,
        pass: &mut wgpu::RenderPass<'_>,
        textures: &SharedTextures,
        pass_ubo_off: u32,
        group1: Option<&wgpu::BindGroup>,
        args: Option<&wgpu::Buffer>,
        counters: Option<&wgpu::Buffer>,
    ) -> bool {
        let Some(pass_bind) = self.shadow_pass_ubo.bind.as_ref() else {
            return false;
        };
        // FOREST-TREES paired cutouts (variant 2): both faces of a pair cast the same depth, so the
        // culled twin casts one of them. Every other variant keeps the unculled shadow pipeline.
        // SHADOW-SOLID-DEPTH-ONLY: solids (variant 0, alpha_ref 0) need no fragment stage at all.
        let solid = if cull::shadow_solid_depth_only() { Some(&self.gpu_shadow_pipeline_solid) } else { None };
        self.draw_gpu_driven_variants(pass, &self.gpu_shadow_pipeline, solid, self.gpu_shadow_pipeline_paired.as_ref(),
            textures, pass_bind, pass_ubo_off, group1, args, counters)
    }

    // The depth draw over a cull view's records with the given pipeline (the shadow one, or
    // REN-GI-002's sun proxy with its colour targets).
    #[allow(clippy::too_many_arguments)]
    fn draw_gpu_driven_with(
        &self,
        pass: &mut wgpu::RenderPass<'_>,
        pipeline: &wgpu::RenderPipeline,
        textures: &SharedTextures,
        pass_ubo_off: u32,
        group1: Option<&wgpu::BindGroup>,
        args: Option<&wgpu::Buffer>,
        counters: Option<&wgpu::Buffer>,
    ) -> bool {
        let Some(pass_bind) = self.shadow_pass_ubo.bind.as_ref() else {
            return false;
        };
        self.draw_gpu_driven_group0(pass, pipeline, textures, pass_bind, pass_ubo_off, group1, args, counters)
    }

    /// `draw_gpu_driven_with` over a caller's own group 0 (REN-GI-011's voxel raster binds its
    /// accumulation there beside the pass data).
    #[allow(clippy::too_many_arguments)]
    fn draw_gpu_driven_group0(
        &self,
        pass: &mut wgpu::RenderPass<'_>,
        pipeline: &wgpu::RenderPipeline,
        textures: &SharedTextures,
        group0: &wgpu::BindGroup,
        group0_off: u32,
        group1: Option<&wgpu::BindGroup>,
        args: Option<&wgpu::Buffer>,
        counters: Option<&wgpu::Buffer>,
    ) -> bool {
        self.draw_gpu_driven_group0_paired(pass, pipeline, None, textures, group0, group0_off, group1, args, counters)
    }

    /// `draw_gpu_driven_group0` with an optional twin pipeline for the paired-cutout variant.
    #[allow(clippy::too_many_arguments)]
    fn draw_gpu_driven_group0_paired(
        &self,
        pass: &mut wgpu::RenderPass<'_>,
        pipeline: &wgpu::RenderPipeline,
        paired: Option<&wgpu::RenderPipeline>,
        textures: &SharedTextures,
        group0: &wgpu::BindGroup,
        group0_off: u32,
        group1: Option<&wgpu::BindGroup>,
        args: Option<&wgpu::Buffer>,
        counters: Option<&wgpu::Buffer>,
    ) -> bool {
        self.draw_gpu_driven_variants(pass, pipeline, None, paired, textures, group0, group0_off, group1, args, counters)
    }

    /// `draw_gpu_driven_group0_paired` with an optional own pipeline for variant 0 (solid) as well
    /// (SHADOW-SOLID-DEPTH-ONLY); `pipeline` then draws variant 1 and, without `paired`, variant 2.
    #[allow(clippy::too_many_arguments)]
    fn draw_gpu_driven_variants(
        &self,
        pass: &mut wgpu::RenderPass<'_>,
        pipeline: &wgpu::RenderPipeline,
        solid: Option<&wgpu::RenderPipeline>,
        paired: Option<&wgpu::RenderPipeline>,
        textures: &SharedTextures,
        group0: &wgpu::BindGroup,
        group0_off: u32,
        group1: Option<&wgpu::BindGroup>,
        args: Option<&wgpu::Buffer>,
        counters: Option<&wgpu::Buffer>,
    ) -> bool {
        if !self.gpu_driven_enabled {
            return false;
        }
        let (Some(group1), Some(args)) = (group1, args) else {
            return false;
        };
        let cap = self.cull.variant_capacity();
        if cap == 0 { return false; }
        pass.set_pipeline(solid.unwrap_or(pipeline));
        pass.set_bind_group(0, group0, &[group0_off]);
        pass.set_bind_group(1, group1, &[]);
        bind_stat(1); // UMBAU-A3
        pass.set_bind_group(2, textures.bindless_bind(), &[]);
        pass.set_bind_group(3, textures.sampler_array_bind(), &[]);
        if let Some(conform_bind) = self.conform.gpu_bind.as_ref() {
            pass.set_bind_group(4, conform_bind, &[]);
        }
        pass.set_vertex_buffer(0, self.pool.vbuf().slice(..));
        pass.set_index_buffer(self.pool.ibuf().slice(..), wgpu::IndexFormat::Uint32);
        if self.multi_draw_count_enabled {
            let Some(counters) = counters else {
                return false;
            };
            for v in 0..cull::CULL_VARIANT_COUNT {
                if v == 1 && solid.is_some() {
                    pass.set_pipeline(pipeline);
                }
                if v == cull::CULL_VARIANT_PAIRED {
                    if let Some(p) = paired {
                        pass.set_pipeline(p);
                    }
                }
                let offset = v as u64 * cap as u64 * INDIRECT_ARG_SIZE;
                pass.multi_draw_indexed_indirect_count(args, offset, counters, v as u64 * 4, cap);
            }
        } else {
            for v in 0..cull::CULL_VARIANT_COUNT {
                if v == 1 && solid.is_some() {
                    pass.set_pipeline(pipeline);
                }
                if v == cull::CULL_VARIANT_PAIRED {
                    if let Some(p) = paired {
                        pass.set_pipeline(p);
                    }
                }
                let offset = v as u64 * cap as u64 * INDIRECT_ARG_SIZE;
                pass.multi_draw_indexed_indirect(args, offset, cap);
            }
        }
        true
    }

    // Draw the GPU-driven opaque set into the colour pass: one multi_draw per pipeline-
    // variant partition over the compute-produced indirect args. `cam_off` selects the
    // camera UBO slot (as in draw_one). Bound once; the pool buffers are shared. No-op until
    // the retained scene has data (empty args are instance_count = 0 no-op draws).
    // GPU-driven opaque COLOUR draw (fs_gpu). Uses the OCCLUSION-culled color args when the Hi-Z
    // path is active this frame, else the main frustum-cull args (identical pre-occlusion
    // behaviour). See draw_gpu_driven_impl.
    pub fn draw_gpu_driven(
        &self,
        pass: &mut wgpu::RenderPass<'_>,
        textures: &SharedTextures,
        cam_off: u32,
        timers: &crate::gpu_timers::GpuTimers,
    ) -> bool {
        let (args, group1, counters) = if self.occlusion_active() {
            (
                self.cull.color_out_args(),
                self.gpu_color_group1_bind.as_ref(),
                self.cull.color_counter_buf(),
            )
        } else {
            (
                self.cull.out_args(),
                self.gpu_group1_bind.as_ref(),
                self.cull.counter_buf(),
            )
        };
        let drawn = self.draw_gpu_driven_impl_at(
            pass,
            textures,
            cam_off,
            self.gpu_pipeline_early.as_ref().unwrap_or(&self.gpu_pipeline),
            self.crown_twin(if self.gpu_pipeline_early.is_some() {
                self.gpu_pipeline_early_cutout.as_ref()
            } else {
                self.gpu_pipeline_cutout.as_ref()
            }),
            args,
            group1,
            counters,
            Some((
                timers,
                [
                    crate::gpu_timers::Region::ObjColorSolid,
                    crate::gpu_timers::Region::ObjColorAlpha,
                ],
            )),
            0,
            // OBJ-DEPTH-EQUAL is for the cutouts (the transparent card texels it rejects); the solid variant has
            // no discard, gains nothing and keeps the GreaterEqual early pipeline (WGR_DEPTH_EQUAL_SOLID=1: EQUAL).
            if depth_equal_solid() { None } else { self.gpu_pipeline_early_ge.as_ref() },
        );
        // OBJ-DEPTH-EQUAL SPLIT-DRAW: the colour cull filed the instances the prepass cull left out (whole or a
        // cluster of them) into their own args (cull.wgsl REFILL-SPLIT; the args above cover only the rest).
        // They have no prepass depth to be EQUAL to, so they draw exactly as before OBJ-DEPTH-EQUAL: the early-depth
        // GreaterEqual colour pipeline without depth writes (the depth-writing late-Z pipeline shaded 10x the
        // fragments at the roadside pose). Same pixels: a fragment of theirs is shaded where it passes
        // GreaterEqual against the prepass depth, last writer wins among equal depths, as before.
        // (WGR_DEPTH_EQUAL_REFILL=1: the refill gave them the depth, so they draw EQUAL like the rest.)
        if self.occlusion_active() && self.cull.refill_split_armed() {
            let refilled = depth_equal_refill() && self.gpu_pipeline_early.is_some();
            self.draw_gpu_driven_impl_at(
                pass,
                textures,
                cam_off,
                if refilled {
                    self.gpu_pipeline_early.as_ref().unwrap_or(&self.gpu_pipeline)
                } else {
                    self.gpu_pipeline_early_ge.as_ref().unwrap_or(&self.gpu_pipeline)
                },
                self.crown_twin(if refilled {
                    self.gpu_pipeline_early_cutout.as_ref()
                } else if self.gpu_pipeline_early_ge.is_some() {
                    self.gpu_pipeline_early_ge_cutout.as_ref()
                } else {
                    self.gpu_pipeline_cutout.as_ref()
                }),
                args,
                group1,
                counters,
                // COLOUR-UNTIMED: this draw had no row; it is the colour of every instance the prepass cull left out.
                Some((
                    timers,
                    [
                        crate::gpu_timers::Region::ObjColorRefillSolid,
                        crate::gpu_timers::Region::ObjColorRefillAlpha,
                    ],
                )),
                self.cull.refill_args_offset(),
                None,
            );
        }
        drawn
    }

    // Draw only the reflected view's independently culled retained opaque scene. The mirrored
    // pipeline flips its front face; the normal main-camera args and bind are never reused.
    pub fn draw_gpu_driven_reflection(
        &self,
        pass: &mut wgpu::RenderPass<'_>,
        textures: &SharedTextures,
        cam_off: u32,
    ) -> bool {
        self.draw_gpu_driven_impl(
            pass,
            textures,
            cam_off,
            &self.gpu_reflection_pipeline,
            self.crown_twin(self.gpu_reflection_pipeline_cutout.as_ref()),
            self.cull.reflection_out_args(),
            self.gpu_reflection_group1_bind.as_ref(),
            self.cull
                .reflection_counter_buf()
                .unwrap_or(self.cull.counter_buf()),
            None,
        )
    }

    /// OBJ-DEPTH-EQUAL: whether the depth refill must run before this frame's colour pass (the colour
    /// draw tests EQUAL and the colour args come from the Hi-Z cull, which may admit instances the
    /// prepass skipped).
    pub fn depth_refill_needed(&self) -> bool {
        // REFILL-MARK: only when this frame's prepass cull left instances out (cull.main_occlusion_armed);
        // the refill's vs_gpu then draws only the instances that cull marked.
        depth_equal_refill() && self.gpu_prepass_refill.is_some() && self.occlusion_active() && prepass_occlusion()
            && self.cull.refill_split_armed()
    }

    /// OBJ-DEPTH-EQUAL depth refill: the colour args through the prepass shader, depth compare Greater
    /// (only what is nearer than the prepass depth writes depth + normal). Recorded after the colour
    /// cull, before the colour pass, into a pass with the prepass's normal target + depth loaded.
    pub fn draw_gpu_driven_refill(
        &self,
        pass: &mut wgpu::RenderPass<'_>,
        textures: &SharedTextures,
        cam_off: u32,
    ) {
        let Some(refill) = self.gpu_prepass_refill.as_ref() else { return };
        self.draw_gpu_driven_impl_at(
            pass,
            textures,
            cam_off,
            refill,
            self.crown_twin(self.gpu_prepass_refill_cutout.as_ref()),
            self.cull.color_out_args(),
            self.gpu_color_group1_bind.as_ref(),
            self.cull.color_counter_buf(),
            None,
            // REFILL-SPLIT: the colour cull's second args set, over the marked instances only.
            self.cull.refill_args_offset(),
            None,
        );
    }

    // GPU-driven depth+normal PREPASS draw (fs_gpu_prepass): the MAIN (frustum-only, occluder)
    // args — the prepass generates the depth the Hi-Z is built from, so it must draw the full
    // in-frustum set, never the occlusion-culled subset. Writes depth + the view-space normal
    // G-buffer so the GPU-driven set participates in the prepass (SSAO normals, early-Z).
    pub fn draw_gpu_driven_prepass(
        &self,
        pass: &mut wgpu::RenderPass<'_>,
        textures: &SharedTextures,
        cam_off: u32,
        timers: &crate::gpu_timers::GpuTimers,
    ) {
        self.draw_gpu_driven_impl(
            pass,
            textures,
            cam_off,
            &self.gpu_prepass_pipeline,
            self.crown_twin(self.gpu_prepass_pipeline_cutout.as_ref()),
            self.cull.out_args(),
            self.gpu_group1_bind.as_ref(),
            self.cull.counter_buf(),
            Some((
                timers,
                [
                    crate::gpu_timers::Region::ObjPrepassSolid,
                    crate::gpu_timers::Region::ObjPrepassAlpha,
                ],
            )),
        );
    }

    // REN-TEMP-001T: retained-path vegetation velocity — replays the prepass'
    // in-frustum indirect stream through the velocity twin pipeline into the velocity
    // target. Non-canopy instances collapse in the VS, so the cost is dominated by
    // the vegetation actually on screen.
    #[allow(clippy::too_many_arguments)]
    pub fn render_gpu_driven_velocity(
        &mut self,
        device: &wgpu::Device,
        queue: &wgpu::Queue,
        encoder: &mut wgpu::CommandEncoder,
        target: &wgpu::TextureView,
        textures: &SharedTextures,
        cam_off: u32,
        params: &crate::temporal::GpuVegVelParams,
    ) {
        if !self.gpu_driven_enabled {
            return;
        }
        let Some(depth_view) = self.water_depth_view.clone() else {
            return;
        };
        let (Some(camera_bind), Some(group1), Some(args)) = (
            self.cameras.bind.as_ref(),
            self.gpu_group1_bind.as_ref(),
            self.cull.out_args(),
        ) else {
            return;
        };
        let Some(conform_bind) = self.conform.gpu_bind.as_ref() else {
            return;
        };
        queue.write_buffer(&self.gpu_vel_uniform, 0, bytemuck::bytes_of(params));
        if self.gpu_vel_bind.is_none() || self.gpu_vel_bound_gen != self.depth_gen {
            self.gpu_vel_bind = Some(device.create_bind_group(&wgpu::BindGroupDescriptor {
                label: Some("wgr_gpu_velocity_bind"),
                layout: &self.gpu_vel_layout,
                entries: &[
                    wgpu::BindGroupEntry {
                        binding: 0,
                        resource: self.gpu_vel_uniform.as_entire_binding(),
                    },
                    wgpu::BindGroupEntry {
                        binding: 1,
                        resource: wgpu::BindingResource::TextureView(&depth_view),
                    },
                ],
            }));
            self.gpu_vel_bound_gen = self.depth_gen;
        }
        encoder.push_debug_group("wgr_gpu_veg_velocity");
        let mut pass = encoder.begin_render_pass(&wgpu::RenderPassDescriptor {
            label: Some("wgr_gpu_veg_velocity"),
            color_attachments: &[Some(wgpu::RenderPassColorAttachment {
                view: target,
                depth_slice: None,
                resolve_target: None,
                ops: wgpu::Operations {
                    load: wgpu::LoadOp::Load,
                    store: wgpu::StoreOp::Store,
                },
            })],
            depth_stencil_attachment: None,
            timestamp_writes: None,
            occlusion_query_set: None,
            multiview_mask: None,
        });
        pass.set_pipeline(&self.gpu_velocity_pipeline);
        pass.set_bind_group(0, camera_bind, &[cam_off]);
        pass.set_bind_group(1, group1, &[]);
        bind_stat(1); // UMBAU-A3
        pass.set_bind_group(2, textures.bindless_bind(), &[]);
        pass.set_bind_group(3, self.gpu_vel_bind.as_ref().expect("built above"), &[]);
        pass.set_bind_group(4, conform_bind, &[]);
        pass.set_vertex_buffer(0, self.pool.vbuf().slice(..));
        pass.set_index_buffer(self.pool.ibuf().slice(..), wgpu::IndexFormat::Uint32);
        let cap = self.cull.variant_capacity();
        let counters = self.cull.counter_buf();
        for v in 0..cull::CULL_VARIANT_COUNT {
            let offset = v as u64 * cap as u64 * INDIRECT_ARG_SIZE;
            if self.multi_draw_count_enabled {
                pass.multi_draw_indexed_indirect_count(args, offset, counters, v as u64 * 4, cap);
            } else {
                pass.multi_draw_indexed_indirect(args, offset, cap);
            }
        }
        drop(pass);
        encoder.pop_debug_group();
    }

    #[allow(clippy::too_many_arguments)]
    // RFG-188 twin only while a crown is registered (see crown_sections); None draws the cutout
    // variant with the pass's culled pipeline.
    fn crown_twin<'a>(&self, twin: Option<&'a wgpu::RenderPipeline>) -> Option<&'a wgpu::RenderPipeline> {
        if self.crown_sections != 0 { twin } else { None }
    }

    #[allow(clippy::too_many_arguments)]
    fn draw_gpu_driven_impl(
        &self,
        pass: &mut wgpu::RenderPass<'_>,
        textures: &SharedTextures,
        cam_off: u32,
        pipeline: &wgpu::RenderPipeline,
        cutout_pipeline: Option<&wgpu::RenderPipeline>,
        args: Option<&wgpu::Buffer>,
        group1: Option<&wgpu::BindGroup>,
        counters: &wgpu::Buffer,
        regions: Option<(
            &crate::gpu_timers::GpuTimers,
            [crate::gpu_timers::Region; 2],
        )>,
    ) -> bool {
        self.draw_gpu_driven_impl_at(pass, textures, cam_off, pipeline, cutout_pipeline, args, group1, counters, regions, 0, None)
    }

    // draw_gpu_driven_impl with the variants' args starting `args_base` bytes into `args` (REFILL-SPLIT).
    #[allow(clippy::too_many_arguments)]
    fn draw_gpu_driven_impl_at(
        &self,
        pass: &mut wgpu::RenderPass<'_>,
        textures: &SharedTextures,
        cam_off: u32,
        pipeline: &wgpu::RenderPipeline,
        // RFG-188: the cutout variant's double-sided twin; None draws it with `pipeline`.
        cutout_pipeline: Option<&wgpu::RenderPipeline>,
        args: Option<&wgpu::Buffer>,
        group1: Option<&wgpu::BindGroup>,
        counters: &wgpu::Buffer,
        // PERF-005: optional per-VARIANT timer regions, [solid, alpha-cutout], matching the
        // variant partition the loop below already draws in. Passed in rather than derived
        // because this one impl serves the prepass, the colour pass and the planar reflection,
        // and only the first two are worth four query pairs — the reflection's objects are
        // already covered end-to-end by WGR_GPU_TIMER_PLANAR_OBJECTS.
        regions: Option<(
            &crate::gpu_timers::GpuTimers,
            [crate::gpu_timers::Region; 2],
        )>,
        args_base: u64,
        // OBJ-DEPTH-EQUAL: the solid variant's own pipeline (None = `pipeline`).
        solid_pipeline: Option<&wgpu::RenderPipeline>,
    ) -> bool {
        if !self.gpu_driven_enabled {
            return false;
        }
        let (Some(camera_bind), Some(group1), Some(args)) =
            (self.cameras.bind.as_ref(), group1, args)
        else {
            return false;
        };
        pass.set_pipeline(solid_pipeline.unwrap_or(pipeline));
        pass.set_bind_group(0, camera_bind, &[cam_off]);
        pass.set_bind_group(1, group1, &[]);
        bind_stat(1); // UMBAU-A3
        pass.set_bind_group(2, textures.bindless_bind(), &[]);
        pass.set_bind_group(3, textures.sampler_array_bind(), &[]);
        // Group 4: terrain-conform heightmap — vs_gpu conforms ClipLand instances to SurfaceY.
        if let Some(conform_bind) = self.conform.gpu_bind.as_ref() {
            pass.set_bind_group(4, conform_bind, &[]);
        }
        pass.set_vertex_buffer(0, self.pool.vbuf().slice(..));
        pass.set_index_buffer(self.pool.ibuf().slice(..), wgpu::IndexFormat::Uint32);
        let cap = self.cull.variant_capacity();
        // Variant 0 solid and 2 paired cutout draw with the back-face-culled `pipeline`; variant 1
        // with the cutout's double-sided twin when there is one. The timer regions are [solid,
        // alpha]: the alpha region spans variants 1 and 2 (both are alpha-tested foliage), so it
        // opens at v == 1 and closes after the last variant.
        let last = cull::CULL_VARIANT_COUNT - 1;
        for v in 0..cull::CULL_VARIANT_COUNT {
            let offset = args_base + v as u64 * cap as u64 * INDIRECT_ARG_SIZE;
            if v == 1 {
                if let Some(cp) = cutout_pipeline {
                    pass.set_pipeline(cp);
                }
            } else if v == cull::CULL_VARIANT_PAIRED && (cutout_pipeline.is_some() || solid_pipeline.is_some()) {
                pass.set_pipeline(pipeline);
            }
            if v == 1 && cutout_pipeline.is_none() && solid_pipeline.is_some() {
                pass.set_pipeline(pipeline);
            }
            let region = regions.and_then(|(t, rs)| rs.get(v.min(1) as usize).map(|r| (t, *r)));
            if v <= 1 {
                if let Some((t, r)) = region {
                    t.cpu_begin(r);
                    t.begin_pass(pass, r);
                }
            }
            if self.multi_draw_count_enabled {
                // Trim the no-op tail: draw min(counter[v], cap) sub-draws per variant, the GPU
                // count buffer supplying the actual survivor count (3b-4). Avoids dispatching the
                // full conservative capacity of instance_count = 0 no-ops each frame.
                pass.multi_draw_indexed_indirect_count(args, offset, counters, v as u64 * 4, cap);
            } else {
                // Conservative fallback (e.g. Metal, no MULTI_DRAW_INDIRECT_COUNT): one multi_draw
                // of `capacity` sub-draws per variant, the unfilled tail being instance_count = 0
                // no-ops.
                pass.multi_draw_indexed_indirect(args, offset, cap);
            }
            if v == 0 || v == last {
                if let Some((t, r)) = region {
                    t.end_pass(pass, r);
                    t.cpu_end(r);
                }
            }
        }
        // Both variant indirect draw commands have been encoded. This does not prove
        // a nonzero survivor count, visible pixels, submission or GPU completion.
        true
    }
}

// Convert an FFI retained instance to the GPU layout. Converted field-by-field (rather than
// transmuted) to keep the FFI + GPU structs decoupled.
// RFG-LIGHT 2: state of Gfx3d::update_sky_hosts between frames. phase 0 = idle, 1 = collecting hosts,
// 2 = linking rows; `cam`, `epoch` and `volumes` are what the current / last cycle was started for.
#[derive(Default)]
struct SkyHostScan {
    started: bool,
    phase: u8,
    cursor: usize,
    grid: FxHashMap<(i32, i32), Vec<u32>>,
    cam: glam::Vec3,
    epoch: u64,
    volumes: usize,
    changed: usize,
    linked: usize,
}

fn instance_to_gpu(inst: &WgrInstance) -> cull::InstanceGpu {
    cull::InstanceGpu {
        world: inst.world,
        center: inst.center,
        model: inst.model,
        flags: inst.flags,
        cull_radius: inst.cull_radius,
        _pad: inst._pad,
        // Terrain-conform plane (conform2.z = mode); the GPU-driven VS conforms per vertex.
        conform0: inst.conform0,
        conform1: inst.conform1,
        conform2: inst.conform2,
    }
}

// Coalesce key for instanceable draws: two draws merge into one instanced draw only
// when every field draw_one reads from the WgrDraw3D (other than the per-instance
// world/conform/material, which ride the storage arrays) is identical. Texture + sampler
// are NOT here: they're bindless (indexed per-instance from the material), so same-mesh
// draws with different textures/samplers merge into one instanced draw.
#[derive(PartialEq, Eq, Hash)]
struct BucketKey {
    mesh: u64,
    index_begin: u32,
    index_count: u32,
    camera: u32,
    pipeline: PipelineKey,
    // SKIN-PALETTE-ARRAY: a bucket of VS-skinned draws (one instanced draw_one; never the indirect path)
    skinned: bool,
}

// How a Draw3D op is submitted (docs/gpu-culling-and-depth-plan.md Stage 2).
// `IndirectEligible` marks an instanceable opaque-rigid bucket at plan_3d time;
// build_indirect then either upgrades it to `Indirect(byte_offset)` into the indirect
// args buffer (when GPU-driven indirect is on) or leaves it eligible (falls back to the
// direct draw_one path in the replay). `Direct` is a barrier draw (transparent, decal,
// skinned/baked, non-standard depth) that always goes through draw_one.
// WGPU-033: build_direct_batches folds a run of consecutive `Direct` ops that the colour pass
// would draw with the same pipeline into one multi_draw_indexed_indirect: the run's first op
// becomes `DirectBatch` (args byte offset + member count), the rest `Batched`, which the colour
// replay skips. Every other replay (prepass, stats) still treats both as one draw per op.
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum DrawKind {
    Direct,
    IndirectEligible,
    Indirect(u32),
    DirectBatch { arg_offset: u32, draws: u32 },
    Batched,
}

// One replayable step in the instancing plan (see plan_3d). Draw3D carries the repr
// draw (mesh/section/texture/pipeline) plus the base_instance range of its instances.
pub enum Plan3dOp {
    ClearDepth,
    Draw2D(u32),  // batch index
    Terrain(u32), // terrain batch index
    Water(u32),   // water batch index
    Grass(u32),   // grass batch index
    Draw3D {
        draw: u32,
        base: u32,
        count: u32,
        kind: DrawKind,
    },
    // Scene->UI seam: tonemap the HDR target to the swapchain; ops after this are
    // display-referred UI (drawn straight to the swapchain).
    Resolve,
}

// The frame's instancing plan: `order[slot]` = the draws index whose world/material
// packs into that storage slot (base_instance), and `ops` replays the stream with 3D
// runs collapsed into instanced draws. Ownership is separate from Gfx3d so it can be
// held across the &mut prepare() borrow and consumed in the render loop.
pub struct Plan3d {
    pub order: Vec<u32>,
    pub ops: Vec<Plan3dOp>,
}

// Colour-only flag in the existing per-instance material: no replay/order/depth
// changes. Glass already has fragment-distance scattering through its alpha path.
pub(crate) fn late_surface_scattering_slots(plan: &Plan3d, draws: &[WgrDraw3D], enabled: bool) -> Vec<bool> {
    if !enabled { return Vec::new(); }
    let end = plan.ops.iter().position(|op| matches!(op, Plan3dOp::ClearDepth | Plan3dOp::Resolve))
        .unwrap_or(plan.ops.len());
    let Some(water) = plan.ops[..end].iter().rposition(|op| matches!(op, Plan3dOp::Water(_))) else {
        return Vec::new();
    };
    let mut slots = vec![false; plan.order.len()];
    for op in &plan.ops[water+1..end] {
        if let Plan3dOp::Draw3D { base, count, .. } = op {
            for slot in *base as usize..(*base as usize).saturating_add(*count as usize).min(slots.len()) {
                if let Some(d) = draws.get(plan.order[slot] as usize) {
                    slots[slot] = draw_is_prepassed(d)
                        && d.flags & (crate::ffi::WGR_DRAW3D_COCKPIT | crate::ffi::WGR_DRAW3D_MONITOR) == 0;
                }
            }
        }
    }
    slots
}

#[test]
fn late_surface_scattering_is_per_instance_and_excludes_other_segments() {
    fn opaque() -> WgrDraw3D {
        let mut d: WgrDraw3D = unsafe { std::mem::zeroed() };
        d.blend = WgrBlend::Opaque;
        d.depth = WgrDepthMode::TestWrite;
        d.palette_slot = NO_PALETTE;
        d
    }
    fn op(base: u32, count: u32) -> Plan3dOp {
        Plan3dOp::Draw3D { draw: 0, base, count, kind: DrawKind::Direct }
    }
    let mut draws = vec![opaque(); 6];
    draws[1].alpha_ref = 0.5;
    draws[2].blend = WgrBlend::Alpha;
    draws[3].flags |= DRAW3D_ON_SURFACE;
    draws[4].flags |= crate::ffi::WGR_DRAW3D_COCKPIT;
    draws[5].flags |= crate::ffi::WGR_DRAW3D_MONITOR;
    let mut plan = Plan3d { order: vec![0, 0, 1, 2, 3, 4, 5, 0],
        ops: vec![op(0, 1), Plan3dOp::Water(0), op(1, 6), Plan3dOp::ClearDepth, op(7, 1)] };
    assert_eq!(late_surface_scattering_slots(&plan, &draws, true),
        vec![false, true, true, false, false, false, false, false]);
    assert!(late_surface_scattering_slots(&plan, &draws, false).is_empty());
    plan.ops[1] = Plan3dOp::Terrain(0);
    assert!(late_surface_scattering_slots(&plan, &draws, true).is_empty());
    plan.ops[1] = Plan3dOp::Water(0);
    plan.ops[3] = Plan3dOp::Resolve;
    assert!(!late_surface_scattering_slots(&plan, &draws, true)[7]);
    // Several water batches still establish one final atmosphere boundary.
    plan.ops.insert(3, Plan3dOp::Water(1));
    assert!(late_surface_scattering_slots(&plan, &draws, true).iter().all(|v| !v));
}

// Which pass draw_one records into (docs/depth-prepass-plan.md). Prepass = the
// depth+normal G-buffer (opaque set only, self-filtered). Color = the shading pass;
// `depth_write_off` is set for the prepassed segment so its opaque set draws
// GreaterEqual/write-off over the already-complete depth.
#[derive(Clone, Copy)]
pub enum Pass3dMode {
    Prepass,
    Weather,
    WeatherFar,
    Color { depth_write_off: bool },
    // MAT-053: the depth-writing first half of a mostly-solid blend section's colour draw
    // (texels with alpha >= SOLID_BLEND_ALPHA only). draw_one issues it itself, ahead of the
    // ordinary Color draw of the same section; callers never pass it.
    SolidBlendWrite,
}

// Bind/pipeline/buffer state already set on a render pass, so draw_one can skip
// redundant re-binds across a run of 3D draws. Reset (Default) whenever another
// pipeline runs on the pass (terrain/2D) or a new render pass begins — both invalidate
// everything tracked here.
#[derive(Default)]
pub struct Pass3dState {
    pipeline: Option<usize>, // last render pipeline (pointer identity)
    last_skinned: Option<bool>,
    cam_off: Option<u32>,
    group1_plain: bool,         // plain group-1 (world/material) currently bound
    skinned_off: Option<u32>,   // skinned group-1 palette offset currently bound
    bindless: bool,             // groups 2/3 (bindless textures + sampler array) bound
    conform: bool,              // group-4 conform heightmap currently bound
    vbuf: Option<(usize, u64)>, // vertex buffer at slot 0 (pointer identity + slice byte offset)
    ibuf: Option<usize>,        // index buffer (pointer identity)
    vbuf1: Option<usize>,       // SKIN-VB-TRACK: the skin buffer at slot 1 (pointer identity, whole buffer)
}

// MAT-048. The layer NORMALS travel four layouts that no compiler checks against each other:
// the C ABI struct, the GPU section-material struct, and its two WGSL mirrors. Getting the
// offsets wrong does not fail — it silently feeds layer_uv from the wrong bytes, which renders
// as white buildings.
#[test]
fn multi_layer_normals_keep_every_layout_in_step() {
    use crate::ffi::WgrModelMaterial;
    // Mirrors the C++ static_assert in include/wgpu_renderer.hpp.
    assert_eq!(
        std::mem::size_of::<WgrModelMaterial>(),
        472,
        "WgrModelMaterial includes native PBR scales; wgpu_renderer.hpp must agree"
    );
    assert_eq!(
        std::mem::offset_of!(WgrModelMaterial, layer_normal_texture_id),
        128,
        "layer normals must follow layer_texture_id[3], leaving every earlier lane put"
    );
    assert_eq!(std::mem::offset_of!(WgrModelMaterial, layer_uv), 152);
    assert_eq!(std::mem::offset_of!(WgrModelMaterial, layer_colour), 216);
    assert_eq!(std::mem::offset_of!(WgrModelMaterial, native_pbr_scales), 316);
    assert_eq!(std::mem::offset_of!(WgrModelMaterial, layer_mask_texture_id), 336);
    assert_eq!(std::mem::offset_of!(WgrModelMaterial, layer_mask_params), 360);
    assert_eq!(std::mem::offset_of!(WgrModelMaterial, global_normal_uv), 408);
    assert_eq!(std::mem::offset_of!(WgrModelMaterial, detail_normal_strength), 424);
    assert_eq!(std::mem::offset_of!(WgrModelMaterial, global_overlay_texture_id), 440);
    assert_eq!(std::mem::offset_of!(WgrModelMaterial, global_overlay_black), 448);
    assert_eq!(std::mem::offset_of!(WgrModelMaterial, global_overlay_white), 452);

    // The GPU-side struct: WGSL 16-aligns the trailing array<vec4<f32>>, Rust does not, so
    // the pad words are explicit and the offsets are the contract.
    assert_eq!(
        std::mem::offset_of!(cull::SectionMaterialGpu, layer_normal_slot),
        104
    );
    assert_eq!(
        std::mem::offset_of!(cull::SectionMaterialGpu, layer_uv),
        128
    );
    assert_eq!(
        std::mem::offset_of!(cull::SectionMaterialGpu, layer_colour),
        192
    );
    assert_eq!(std::mem::size_of::<cull::SectionMaterialGpu>(), 448);
    assert_eq!(std::mem::offset_of!(cull::SectionMaterialGpu, native_pbr_scales), 304);
    assert_eq!(std::mem::offset_of!(cull::SectionMaterialGpu, layer_mask), 320);
    assert_eq!(std::mem::offset_of!(cull::SectionMaterialGpu, srgb_bcr_slots), 368);
    assert_eq!(std::mem::offset_of!(cull::SectionMaterialGpu, global_normal_uv), 384);
    assert_eq!(std::mem::offset_of!(cull::SectionMaterialGpu, detail_normal_strength), 400);
    assert_eq!(std::mem::offset_of!(cull::SectionMaterialGpu, global_overlay), 416);
    assert_eq!(
        std::mem::offset_of!(cull::SectionMaterialGpu, normal_power),
        256
    );
    assert_eq!(
        std::mem::offset_of!(cull::SectionMaterialGpu, crown_ao_p0),
        272
    );

    // Both WGSL mirrors must declare the field, in the same place, with the same padding.
    for (name, src) in [
        ("gpu_driven.wgsl", include_str!("gpu_driven.wgsl")),
        (
            "gpu_driven_shadow.wgsl",
            include_str!("gpu_driven_shadow.wgsl"),
        ),
    ] {
        assert!(
            src.contains("layer_normal_slot: array<u32, 3>,"),
            "{name} must mirror SectionMaterialGpu::layer_normal_slot"
        );
        assert!(
            src.contains("layer_colour: array<vec4<f32>, 4>,"),
            "{name} must mirror SectionMaterialGpu::layer_colour (RFG-072)"
        );
        assert!(
            src.contains("normal_power: f32,"),
            "{name} must mirror SectionMaterialGpu::normal_power"
        );
        for pad in [
            "far_normals: u32,",
            "_pad_np1: u32,",
            "_pad_np2: u32,",
        ] {
            assert!(
                src.contains(pad),
                "{name} needs three pad words after normal_power for the 16 stride"
            );
        }
        for field in ["crown_ao_p0: vec4<f32>,", "crown_ao_p1: vec4<f32>,", "native_pbr_scales: vec4<f32>,", "layer_mask: array<vec4<f32>, 3>,", "srgb_bcr_slots: vec4<u32>,", "global_normal_uv: vec4<f32>,", "detail_normal_strength: vec4<f32>,", "global_overlay: vec4<f32>,", "ofp_pbr: vec4<u32>,"] {
            assert!(
                src.contains(field),
                "{name} must mirror SectionMaterialGpu::{field}"
            );
        }
        for pad in [
            "_pad_layer0: u32,",
            "_pad_layer1: u32,",
            "_pad_layer2: u32,",
        ] {
            assert!(
                src.contains(pad),
                "{name} needs three pad words after layer_normal_slot to 16-align layer_uv"
            );
        }
    }
}

// MAT-048. The bug this pins: the albedo blended up to four layers while the normal stayed
// layer 0's for the whole surface, so a wall whose mask selected plaster wore brick relief.
#[test]
fn multi_blends_layer_normals_with_the_same_weights_as_the_colours() {
    let src = include_str!("gpu_driven.wgsl");
    // One mask sample, one weight vector, used by both blends. If the normals ever grow their
    // own weights they can disagree with the colours per fragment, which is the same class of
    // bug in a subtler form.
    assert!(
        src.contains("layer_w = lw;"),
        "the colour blend must publish its final per-layer weights for the normal blend"
    );
    assert!(
        src.contains("blended + tint_albedo(layer.rgb, sm.layer_colour[i + 1u].rgb) * lw[i]"),
        "colours must use the renormalised weights (and RFG-072: each layer in its own Color_N)"
    );
    // RGBA samples retain layer alpha for authored roughness; only RGB enters
    // the albedo blend. Its coverage is the original base alpha, not mask sum.
    assert!(src.contains("var layer_slot = sm.layer_slot[i];"));
    assert!(src.contains("let layer = textureSampleBias(textures[layer_slot], samplers[sm.sampler_idx], uv_i, frame.renscale.x);"));
    assert!(src.contains("lw = lw / total;"));
    assert!(src.contains("base = vec4<f32>(base.rgb * layer_base_weight + blended, base.a);"));
    assert!(
        src.contains("layer_n * layer_w[i]"),
        "layer normals must be weighted by the SAME mask weights the colours use"
    );
    // Each layer's normal at its OWN layer's uv transform -- brick tiles far denser than the
    // plaster beside it, and a normal sampled at the wrong rate is worse than none.
    assert!(
        src.contains("let uvn = in.uv * sm.layer_uv[i + 1u].xy + sm.layer_uv[i + 1u].zw;"),
        "a layer normal must use its own colour layer's uv transform"
    );
    assert!(
        src.contains("let uv0 = in.uv * sm.layer_uv[0].xy + sm.layer_uv[0].zw;"),
        "layer 0's normal must use layer 0's transform, like layer 0's colour"
    );
    // Tangent-space VECTORS, not packed texels: `_nohq` is DXT5nm (X in A, Y in G, Z
    // reconstructed), and z is not linear in the stored channels, so a mix of raw texels
    // tilts the surface wrongly exactly at the mask transitions.
    assert!(
        src.contains("fn decode_nohq_packed(texel: vec4<f32>, rg_packed: bool) -> vec3<f32>"),
        "the NOHQ decode must be factored out so every layer is unpacked BEFORE blending"
    );
    // RFG-047: the CHANNEL PAIR is a per-section property, and both the base normal and the
    // three layer normals must read the same one. A compressed Enfusion `_NMO` puts x/y in
    // (r, g); every PAA `_nohq` and every decoded `_NMO` (RFG-045 copies R into A) is (a, g).
    // One flag read, passed to both call sites -- if the layers ever took a different value
    // than layer 0, a Multi wall would blend two conventions and tilt at the mask seams.
    assert!(
        src.contains("let normal_rg = (sm.flags & SECTION_NORMAL_RG) != 0u;"),
        "the RG-packed convention must come from the section flag, not be guessed per texture"
    );
    let compact = src.split_whitespace().collect::<Vec<_>>().join(" ");
    assert!(
        compact.contains("normal_ts = decode_nohq_packed(normal_sample, normal_rg);")
            && compact.contains("var layer_n = decode_nohq_packed(layer_sample, normal_rg);"),
        "both the base normal and the layer normals must decode with the same convention flag"
    );
    // A typed RGBA sample is also read for authored PBR channels. Its normal
    // is still decoded before any vector accumulation, never mixed packed.
    let layer_sample =
        "textureSampleBias(textures[sm.layer_normal_slot[i]], samplers[sm.sampler_idx], uvn, frame.renscale.x)";
    assert!(
        src.contains(layer_sample),
        "each layer normal must be sampled at its own uv"
    );
    assert!(
        compact.contains(&format!("let layer_sample = {layer_sample};"))
            && compact.contains("var layer_n = decode_nohq_packed(layer_sample, normal_rg);")
            && compact.contains("n_sum = n_sum + layer_n * layer_w[i];"),
        "each layer's normal must be decoded at its sample site, not blended packed"
    );
    assert!(
        src.contains("normal_ts = normalize(mixed);"),
        "the weighted sum of unit normals must be renormalised"
    );
    // A layer that names no normal (a procedural color(...,DT) stage) keeps layer 0's normal
    // for its share; slot 0 is the white bindless fallback and would decode leaning hard +X.
    assert!(
        src.contains("if (sm.layer_normal_slot[i] == 0u || layer_w[i] <= 0.0) {"),
        "an unbound layer normal must fall back to layer 0 rather than sample slot 0"
    );
}

#[test]
fn gtao_depth_chain_reduces_toward_the_nearest_surface() {
    let src = include_str!("gtao_depth_mips.wgsl");
    let module = naga::front::wgsl::parse_str(src).expect("gtao_depth_mips.wgsl parse");
    naga::valid::Validator::new(
        naga::valid::ValidationFlags::all(),
        naga::valid::Capabilities::all(),
    )
    .validate(&module)
    .expect("gtao_depth_mips.wgsl validate");

    // The reduction DIRECTION is the whole correctness question, and it is inverted relative to
    // the Hi-Z pyramid next door. Hi-Z min-reduces REVERSED-Z, which keeps the FARTHEST surface —
    // correct for occlusion culling, which must never cull something that might be visible. This
    // chain stores LINEAR z, so the same `min` keeps the NEAREST surface, which is what a horizon
    // search wants. Reusing Hi-Z here, or storing reversed-Z here, both silently under-occlude,
    // worse at every coarser mip — it would look like AO fading out with distance rather than
    // like a bug.
    assert!(
        src.contains("m = min(m,"),
        "the chain must min-reduce (nearest surface, because it stores LINEAR z)"
    );
    assert!(
        src.contains("params.proj.x / max(d, 1e-9)"),
        "mip0 must store LINEAR view z; a reversed-Z reduction is not a depth in any useful sense"
    );
    // Sky must not be able to win the min and invent an occluder at a silhouette.
    assert!(
        src.contains("select(SKY_Z, params.proj.x / max(d, 1e-9), d > 0.0)"),
        "cleared depth must reduce to the far sentinel, not to 0"
    );

    // And the march must actually climb the chain, otherwise the whole thing is dead weight and
    // the pixel-radius clamp is back to shortening the world radius.
    let gtao = include_str!("gtao.wgsl");
    assert!(
        gtao.contains("let mip = clamp(log2(max(step_px, 1.0)) - 1.0, 0.0, f32(max_mip));"),
        "the horizon march must step up a mip with distance"
    );
    // And the level must stay CONTINUOUS. The mip a tap wants scales with camera distance, so
    // rounding it here makes the level flip as the camera moves, the sampled depth jump, and the
    // AO pop — a flicker while moving and nothing at all while still. There is no temporal filter
    // to absorb that (plan §0), so the discontinuity has to not exist rather than be smoothed
    // later. This regressed once already, between the mip march landing and this test.
    assert!(
        gtao.contains("return mix(z_lo, z_hi, f);"),
        "the march must blend between neighbouring mips, not snap to one"
    );
}

#[test]
fn gtao_bent_normal_reaches_the_ambient_term() {
    // Stage 2 is only worth anything if the bent normal actually replaces the surface normal in
    // the sky-irradiance lookup. Every link in that chain is easy to leave half-connected, and a
    // half-connected version looks exactly like "Stage 2 does not help much".
    let frame = include_str!("../shaders/frame.wgsl");
    assert!(
        frame.contains("fn gtao_bent_normal_world("),
        "frame.wgsl must expose the bent normal in world space"
    );
    // View -> world by the transpose (frame.view is a rotation with translation zeroed).
    assert!(
        frame.contains("(vec4<f32>(normalize(bent_view), 0.0) * frame.view).xyz"),
        "the bent normal must be rotated out of VIEW space before sampling world-space SH"
    );
    for (name, src) in [
        (
            "shaders/shading.wgsl",
            include_str!("../shaders/shading.wgsl"),
        ),
        (
            "terrain/terrain.wgsl",
            include_str!("../terrain/terrain.wgsl"),
        ),
    ] {
        // The bent normal must still REACH the lookup now that LIT-020 steers the same value a
        // second time: the interior term wraps it (interior_sky_ambient_normal(world, bent))
        // rather than replacing it, so both occluders compose instead of one quietly winning.
        assert!(
            src.contains("sky_irradiance(gtao_bent_normal_world(")
                || src.contains("let amb_n = gtao_bent_normal_world(")
                || (src.contains("gtao_bent_normal_world(")
                    && src.contains("interior_sky_ambient_normal(")
                    && src.contains("sky_irradiance(amb_n)")),
            "{name} must sample sky irradiance along the bent normal, not the surface normal"
        );
    }
}

// The normal map must reach the DIRECTIONAL SKY AMBIENT.
//
// Measured failure this guards (Stratis stone wall, freefly 3094.20 2138.07 170.45 169.9 -6.3):
// with the sun on the wall, toggling WGR_MATERIAL_DISABLE_NORMAL moved 42.6% of the wall's pixels
// (mean |d| 11.18, wall mean level 65); at dawn it moved 6.5% (mean |d| 2.85, level 39). The
// normal map was reaching the picture only through the sun's N.L, because the ambient direction
// came from the GTAO bent normal (a DEPTH-buffer quantity at ~2 m scale, which cannot contain
// per-pixel detail and which REPLACES the shading normal when it is on) steered further by the
// interior term. Every link below is easy to leave half-connected, and half-connected looks
// exactly like "the normals do not really work".
#[test]
fn normal_map_reaches_the_directional_sky_ambient() {
    let shading = include_str!("../shaders/shading.wgsl");
    // shade() cannot recover the map's deviation from the mapped normal alone; the caller has to
    // hand it the pre-map basis.
    assert!(
        shading.contains("geo_normal: vec3<f32>,"),
        "shade() must take the geometric (pre-normal-map) normal"
    );
    // The steer is ROTATED by the map's deviation, not replaced by it and not blended away from
    // it. A blend would dilute LIT-020's interior steer; a replacement would delete the occlusion
    // direction the bent normal exists to carry.
    assert!(
        shading.contains("fn rotate_between("),
        "the map's deviation must be applied as a rotation"
    );
    assert!(
        shading.contains("let mapped_steer = rotate_between(n_geo_amb, nrm, amb_steer);")
            && shading.contains("amb_n = normalize(mix(amb_steer, mapped_steer, amb_map_w));")
            && shading.contains("sky_irradiance(amb_n)"),
        "sky irradiance must be sampled along the steer ROTATED by the normal map's deviation"
    );
    // Directionality only. If the STEER ever starts scaling the ambient it is double-counting the
    // occlusion amb_ao applies -- the exact mistake the plan's §6 forbids. The magnitude factors
    // that ARE allowed on this line are named explicitly, so a fifth one cannot arrive unnoticed:
    // amb_ao (the three independent occluders), `cavity` (the normal map's own micro-occlusion,
    // which is an occluder and multiplies for the same reason they do) and the sky-specular
    // split, which is a reallocation between two lookups and cannot change the total.
    assert!(
        shading.contains(
            "(sky_irradiance(amb_n) * sky_spec.w + sky_spec.rgb) * frame.sun_ambient.w * amb_ao * cavity;"
        ),
        "ambient magnitude must be amb_ao x cavity and an energy-conserving specular split; \
         the steer itself stays directional only"
    );
    // Foliage keeps its own treatment: a leaf card's normal is authored, not relief, and the
    // two-sided flip above leaves the vertex normal a 180-degree reference with an arbitrary
    // rotation axis.
    assert!(
        shading
            .contains("if (amb_map_w > 0.0 && !is_foliage && geo_len > 1e-4 && n_len >= 1e-4) {"),
        "the rotation must be skipped for foliage and for degenerate normals"
    );
    // Both object paths, or a normal-mapped wall shades differently depending on which one drew
    // it -- the split this codebase keeps paying for.
    for (name, src) in [
        ("gfx3d/shader3d.wgsl", include_str!("shader3d.wgsl")),
        ("gfx3d/gpu_driven.wgsl", include_str!("gpu_driven.wgsl")),
    ] {
        assert!(
            src.contains(
                "base.rgb, m, shading_normal, geometric_normal, in.world_pos, in.fog, dwx, dwy, linear,"
            ),
            "{name} must pass the geometric normal alongside the shading normal"
        );
    }
    // And the knob has to actually be published, or the shader reads a lane nobody writes and the
    // branch is dead at weight 0.
    let frame = include_str!("../shaders/frame.wgsl");
    assert!(
        shading.contains("clamp(frame.gtao.w, 0.0, 1.0)")
            && frame.contains("WGR_AMBIENT_NORMAL_MAPPED"),
        "the weight must ride in frame.gtao.w and be documented on the struct"
    );
    // Default ON: the fix ships enabled, and 0 is the restore-the-old-look arm.
    if std::env::var("WGR_AMBIENT_NORMAL_MAPPED").is_err() {
        assert_eq!(
            ambient_normal_mapped(),
            1.0,
            "the fix must be on by default; WGR_AMBIENT_NORMAL_MAPPED=0 is the A/B arm"
        );
    }
    // ... and be announced somewhere a captured run can prove it fired. The launcher discards
    // stderr, so the line has to name the knob and go to the game log (lib.rs forwards it).
    let line = ambient_normal_mapped_log_line();
    assert!(
        line.contains("WGR_AMBIENT_NORMAL_MAPPED"),
        "the log line must name the knob, got: {line}"
    );
    let lib = include_str!("../lib.rs");
    assert!(
        lib.contains("&crate::gfx3d::ambient_normal_mapped_log_line(),")
            && !lib.contains("eprintln!(\"{}\", crate::gfx3d::ambient_normal_mapped_log_line()"),
        "the announcement must go through the LogSink (game log), not eprintln! -- the launcher \
         discards stderr, so a stderr-only line cannot prove which arm a screenshot came from"
    );
}

// Rust mirrors of the two shader terms, so their PROPERTIES can be proven over a sweep rather
// than asserted about a string. Each is pinned to the WGSL it mirrors by the tests below, which
// is what stops the mirror drifting away from the shader it claims to describe.
#[cfg(test)]
fn cavity_ref(cos_deviation: f32, k: f32) -> f32 {
    if k <= 0.0 {
        return 1.0;
    }
    (0.5 + 0.5 * cos_deviation.max(0.0)).powf(k)
}

#[cfg(test)]
fn sky_spec_fresnel_ref(ndotv: f32, gloss: f32, mask: f32, gain: f32) -> f32 {
    if gain <= 0.0 {
        return 0.0;
    }
    const F0: f32 = 0.04;
    let f_grazing = gloss.clamp(0.0, 1.0).max(F0);
    let c = 1.0 - ndotv.clamp(0.0, 1.0);
    ((F0 + (f_grazing - F0) * c.powi(5)) * mask.clamp(0.0, 1.0) * gain).clamp(0.0, 1.0)
}

// CAVITY. The mechanism that makes a crevice darker than a face when there is no sun to do it.
//
// The failure mode this guards is not "it does nothing" — it is the far more likely "it does
// something, and that something is a brightness change". The measured complaint at hour 6 is
// about CONTRAST at a wall mean level of 38.8, so a term that lifts or drops the mean is a
// regression even if the relief improves, and a term that can exceed 1.0 anywhere is a term that
// invents light out of a texture.
#[test]
fn normal_map_cavity_only_darkens_the_ambient_and_is_inert_on_a_flat_map() {
    // 1. Never brighter than 1, monotone in the deviation, and EXACTLY 1 on a flat normal map at
    //    every strength — the guarantee that an unmapped or normal-map-less surface is
    //    bit-identical whatever the knob is set to.
    for k in [0.0f32, 0.5, 1.0, 2.0, 4.0, 8.0] {
        assert_eq!(
            cavity_ref(1.0, k),
            1.0,
            "a flat normal map (deviation 0) must be exactly 1.0 at strength {k}"
        );
        let mut prev = 1.0f32;
        for step in 0..=90 {
            let t = (step as f32).to_radians();
            let v = cavity_ref(t.cos(), k);
            assert!(
                (0.0..=1.0).contains(&v),
                "cavity must stay in [0,1]: {v} at {step} deg, k = {k}"
            );
            assert!(
                v <= prev + 1e-6,
                "cavity must fall monotonically with deviation: {v} > {prev} at {step} deg"
            );
            prev = v;
        }
    }
    // 2. k = 0 is the OFF arm and is exactly 1 at every deviation, so WGR_NORMAL_CAVITY=0 restores
    //    the previous look bit-for-bit rather than approximately.
    for step in 0..=90 {
        let t = (step as f32).to_radians();
        assert_eq!(cavity_ref(t.cos(), 0.0), 1.0, "k = 0 must be a hard no-op");
    }
    // 3. The shipped default has to be worth shipping AND cheap on the mean. At a typical `_nohq`
    //    deviation (~20 deg) it costs a few percent of the ambient; at a real crevice edge
    //    (45-60 deg) it is a fifth to a third. Those two numbers together are the whole design:
    //    contrast concentrated on the steep pixels, mean barely moved.
    let d = normal_cavity();
    let typical = cavity_ref(20.0f32.to_radians().cos(), d);
    let steep = cavity_ref(50.0f32.to_radians().cos(), d);
    assert!(
        (0.90..=0.98).contains(&typical),
        "the default must cost only a few percent on a typical texel, got {typical}"
    );
    assert!(
        steep < 0.80,
        "the default must visibly darken a steep facet (>20%), got {steep}"
    );
    // 4. And it must be the AMBIENT it multiplies, on both object branches and on terrain — never
    //    the sun (which already has N.L and would over-darken) and never as an addition.
    let shading = include_str!("../shaders/shading.wgsl");
    assert!(
        shading
            .contains("let cavity = select(normal_map_cavity(geo_normal, nrm), 1.0, is_foliage);"),
        "shade() must derive the cavity from the geometric/mapped normal pair, foliage exempt"
    );
    assert!(
        shading.contains("* amb_ao * cavity;")
            && shading
                .contains("m_sun_ambient * amb_ao * cavity + m_sun_diffuse * ndotl * sun_vis * leaf_cavity;"),
        "the cavity must multiply the ambient on BOTH the sky-lit and the legacy branch"
    );
    assert!(
        !shading.contains("ndotl * sun_vis * cavity") && !shading.contains("cavity * sun_vis"),
        "the cavity must never touch the direct sun term"
    );
    let terrain = include_str!("../terrain/terrain.wgsl");
    assert!(
        terrain.contains("* normal_map_cavity(geometric_n, n) * authored_ao;"),
        "terrain must take the same term on its ambient — the dawn ground is flat for the same \
         reason the dawn wall is"
    );
    // Native leaf cavity is a DIFFERENT authored contract (ambient+diffuse).
    // Snow removes that underlying material term, while zero snow retains it;
    // neither path moves normal-map cavity onto the direct sun term.
    assert!(shading.contains("let leaf_cavity = mix(select(1.0, mat.native_cavity, is_foliage), 1.0, snow_cover);"));
    assert!(shading.contains("if (snow_cover > 0.0) {"));
    // 5. The shader must be the maths the mirror above claims it is.
    let frame = include_str!("../shaders/frame.wgsl");
    assert!(
        frame.contains("return pow(0.5 + 0.5 * c, k);")
            && frame.contains("let c = max(dot(geo_n * inverseSqrt(g2), n), 0.0);")
            && frame.contains("let k = frame.relief.x;"),
        "normal_map_cavity must be the half-space term (1 + cos)/2 raised to the knob, SATURATED \
         (not bailed out of) past the horizon — a bail leaves a bright step at 90 degrees"
    );
}

// SKY SPECULAR. The second per-pixel mechanism, and the one with a standing constraint attached:
// the owner's complaint is that sunlit walls blow out, so a term that ADDS ambient light is not
// acceptable however good the relief is. It is therefore built as a reallocation, and the
// property that makes that true — diffuse weight + specular weight == 1 — is proven here rather
// than asserted in a comment.
#[test]
fn sky_specular_reallocates_the_ambient_and_cannot_add_energy() {
    for &gloss in &[0.0f32, 0.25, 0.55, 0.83, 1.0] {
        for &mask in &[0.0f32, 0.3, 1.0] {
            for step in 0..=90 {
                let ndotv = (step as f32).to_radians().cos();
                let f = sky_spec_fresnel_ref(ndotv, gloss, mask, sky_specular());
                assert!(
                    (0.0..=1.0).contains(&f),
                    "the split weight must stay in [0,1]: {f}"
                );
                // The caller computes `diffuse * (1 - f) + spec * f`. If both lookups returned
                // the same radiance L, the result must be exactly L — that is what "cannot add
                // energy" means, and it is what keeps the wall's mean level where it was.
                let l = 42.0f32;
                let out = l * (1.0 - f) + l * f;
                assert!(
                    (out - l).abs() < 1e-4,
                    "the split must conserve energy: {out} != {l}"
                );
            }
        }
    }
    // Roughness ceiling. Schlick run to 1.0 at grazing paints a bright Fresnel rim on every
    // silhouette in the scene; Lazarov's max(gloss, F0) ceiling is what keeps a rough surface
    // rough. A material with NO authored specular (gloss 0) must stay at the flat dielectric 4%.
    let flat = sky_spec_fresnel_ref(0.0, 0.0, 1.0, 1.0);
    assert!(
        (flat - 0.04).abs() < 1e-4,
        "a gloss-0 material must keep a flat 4% reallocation even at grazing, got {flat}"
    );
    let glossy = sky_spec_fresnel_ref(0.0, 0.83, 1.0, 1.0);
    assert!(
        glossy > 0.7 && glossy <= 0.84,
        "a glossy material must reach most of its grazing reflectance, got {glossy}"
    );
    // Head-on it is 4% regardless of gloss: this is a GRAZING-angle mechanism and must not be
    // sold as anything else.
    for &gloss in &[0.0f32, 0.55, 1.0] {
        let head_on = sky_spec_fresnel_ref(1.0, gloss, 1.0, 1.0);
        assert!(
            (head_on - 0.04).abs() < 1e-4,
            "head-on reflectance must be F0 at gloss {gloss}, got {head_on}"
        );
    }
    // Gain 0 is a hard no-op: (0,0,0,1) leaves the caller's line bit-identical.
    assert_eq!(sky_spec_fresnel_ref(0.0, 1.0, 1.0, 0.0), 0.0);

    // Wiring. It must be driven by the MAPPED normal (or it has no per-pixel content at all),
    // sample the MIRROR direction (or it is just a second diffuse lookup), and ride inside the
    // same occlusion as the diffuse sky (or crevices acquire glints).
    let frame = include_str!("../shaders/frame.wgsl");
    assert!(
        frame.contains("let mirror = reflect(-view_dir, n);")
            && frame.contains("return vec4<f32>(sky_irradiance(mirror) * f, 1.0 - f);"),
        "the specular must sample the mirror direction and return its own complement as the \
         diffuse weight"
    );
    assert!(
        frame.contains("let f_grazing = max(clamp(gloss, 0.0, 1.0), SKY_SPEC_F0);"),
        "the grazing term must be ceilinged by gloss (Lazarov), not run to a mirror"
    );
    let shading = include_str!("../shaders/shading.wgsl");
    assert!(
        shading.contains("nrm, view_dir_sky, spec_power_to_gloss(m_spec_power), m_spec_mask);"),
        "the split must be driven by the MAPPED normal and the material's own gloss/spec mask"
    );
    assert!(
        shading.contains("(sky_irradiance(amb_n) * sky_spec.w + sky_spec.rgb) * frame.sun_ambient.w * amb_ao * cavity;"),
        "the specular must sit inside the same amb_ao x cavity occlusion as the diffuse sky"
    );
    // Terrain deliberately does NOT take it — a null result, recorded so a later reader does not
    // "fix" the omission. Ground has no material and therefore gloss 0, so it would buy the bare
    // 4% reallocation for a reflect() plus a second SH evaluation on the frame's heaviest fill.
    let terrain = include_str!("../terrain/terrain.wgsl");
    assert!(
        !terrain.contains("sky_specular_split"),
        "terrain must not pay for a sky specular it has no gloss to drive"
    );
}

// shader3d.wgsl and gpu_driven.wgsl draw the SAME sections -- which one runs depends only on
// whether a model registered for GPU-driven rendering -- so a difference between them renders the
// same geometry two ways for a reason unrelated to how it should look.
//
// This pins the one that actually diverged. Under alpha_to_coverage the fragment's alpha IS its
// sample mask, so an OPAQUE section (alpha_ref 0) must be forced to full coverage and must not
// reach the sharpener: a2c_coverage(a, 0) is not 1 for the many legacy textures whose alpha
// channel carries something other than coverage, and the result is holes punched in solid
// geometry. gpu_driven.wgsl had the guard from the start; shader3d.wgsl did not, and nothing
// noticed because both compile and both look plausible.
#[test]
fn both_object_shaders_force_full_coverage_on_opaque_sections() {
    for (name, src, aref) in [
        ("shader3d.wgsl", include_str!("shader3d.wgsl"), "alpha_ref"),
        (
            "gpu_driven.wgsl",
            include_str!("gpu_driven.wgsl"),
            "sm.alpha_ref",
        ),
    ] {
        let at = src
            .find("if (a2c > 0.5) {")
            .unwrap_or_else(|| panic!("{name} has no alpha-to-coverage branch"));
        let window = &src[at..(at + 2400).min(src.len())];
        assert!(
            window.contains(&format!("if ({aref} > 0.0) {{")),
            "{name} must gate the coverage sharpener on a cutout alpha reference"
        );
        assert!(
            window.contains("out_a = 1.0;"),
            "{name} must force full coverage on opaque sections; without it              alpha_to_coverage turns a non-coverage alpha channel into holes"
        );
    }
}

// REN-ATM-001. The Arma 3 complaint this pins, in the owner's words: "trees are not affected by
// god rays, because of that during sun set they look too dark". The mechanism behind that
// complaint is a vegetation path that skips the atmospheric term the rest of the scene gets, so
// at low sun the landscape loses contrast and the foliage does not, and the trees stand out as
// hard dark shapes.
//
// Here there is exactly ONE aerial-perspective implementation -- frame.wgsl's apply_fog_receiver,
// with apply_fog as its generic-role wrapper -- and every geometry family calls it. This test is what
// keeps that true. It is a source audit rather than a render comparison on purpose: "the trees
// look dark at sunset" is true of a correct renderer too, so a screenshot cannot decide it, and
// the thing that WOULD decide it is whether the leaf fragments went through the same function.
#[test]
fn every_world_geometry_family_takes_the_same_aerial_perspective() {
    // The one implementation. If a second one ever appears, this is the test that should be
    // failing rather than a bug report six months later about foliage that does not sit in the
    // air the way the terrain behind it does.
    let frame = include_str!("../shaders/frame.wgsl");
    assert!(
        frame.contains("fn apply_fog_receiver(rgb: vec3<f32>, world_pos_rel: vec3<f32>, vegetation: bool) -> vec3<f32> {"),
        "frame.wgsl must own the single role-aware aerial-perspective implementation"
    );
    assert!(
        frame.contains("let inscat = textureSampleLevel(froxel_tex, froxel_samp,"),
        "apply_fog must take its colour from the aerial-perspective froxel, not a flat constant"
    );
    // Every family that puts world geometry on screen. shading.wgsl covers BOTH object paths
    // (shader3d and gpu_driven call the same shade()), which is where vegetation lives.
    for (name, src, call) in [
        ("shaders/shading.wgsl", include_str!("../shaders/shading.wgsl"), "apply_fog_receiver("),
        ("terrain/terrain.wgsl", include_str!("../terrain/terrain.wgsl"), "apply_fog_terrain("),
        ("grass/grass.wgsl", include_str!("../grass/grass.wgsl"), "apply_fog("),
        ("far/far.wgsl", include_str!("../far/far.wgsl"), "apply_fog("),
    ] {
        assert!(
            src.contains(call),
            "{name} must apply the shared aerial perspective"
        );
    }
    // The object path's fog must sit in the SHARED tail of shade(), after the lighting and
    // outside any foliage branch -- that is the property that makes a leaf card and a wall take
    // the same atmosphere. Nothing between the leaf lighting and the fog may return early.
    let shading = include_str!("../shaders/shading.wgsl");
    let at = shading
        .find("rgb = apply_fog_receiver(rgb, world_pos, is_vegetation && !is_cockpit && cave.y >= 0.999);")
        .expect("shading.wgsl must fog all object sections through the shared role-aware implementation");
    assert!(frame.contains("return apply_fog_receiver(rgb, world_pos_rel, false);"),
        "Generic geometry must delegate to the same implementation with no plant exception");
    let tail = &shading[at..];
    assert!(
        tail.matches("return rgb;").count() >= 1,
        "apply_fog must be on shade()'s single common exit path"
    );
    // And the census witness is set by the fog itself, so a count of it cannot drift away from
    // the code path it claims to measure.
    assert!(
        frame.contains("g_atmo_amount = amount;") && frame.contains("fn atmo_applied() -> bool {"),
        "apply_fog must record what it did for the REN-ATM-001 census"
    );
}

// REN-ATM-001, the measuring half: both object paths bin their shaded fragments by whether the
// atmospheric term reached them, into the same census words. Vegetation gets its own word
// because "cutout" also means fences, grills and decals, and the question was about leaves.
#[test]
fn both_object_shaders_count_the_atmosphere_by_family() {
    for (name, src, aref) in [
        ("shader3d.wgsl", include_str!("shader3d.wgsl"), "alpha_ref"),
        (
            "gpu_driven.wgsl",
            include_str!("gpu_driven.wgsl"),
            "sm.alpha_ref",
        ),
    ] {
        // Git may check these shaders out as CRLF; the census contract is identical.
        let src = src.replace("\r\n", "\n");
        assert!(
            src.contains(&format!("census(select(4u, 5u, {aref} > 0.0));")),
            "{name} must split the with-term count into opaque (4) and cutout (5)"
        );
        assert!(
            src.contains("if (veg_cutout) {\n            census(6u);"),
            "{name} must count the vegetation subset into word 6"
        );
        assert!(
            src.contains("census(7u);"),
            "{name} must count shaded fragments that got NO atmospheric term into word 7, or the \
             census has no way to report the defect it exists to detect"
        );
        // The slot region starts after the header, and the shaders carry their own copy of where
        // that is. A disagreement reinterprets every stored mip code as another slot's.
        assert!(
            src.contains(&format!(
                "const MIPFB_HEADER_WORDS: u32 = {}u;",
                crate::gfx3d::mip_feedback::HEADER_WORDS
            )),
            "{name}'s MIPFB_HEADER_WORDS must equal mip_feedback::HEADER_WORDS"
        );
    }
}

// The knobs must reach the GPU and be announced. `relief` is the LAST lane of the camera UBO and
// the two lanes before it are addressed BACKWARDS from bind_size, so appending it moved both —
// exactly the kind of edit that silently writes the water animation over the material-debug lane
// and leaves a debug view stuck on.
#[test]
fn normal_relief_knobs_reach_the_shader_and_the_game_log() {
    let frame = include_str!("../shaders/frame.wgsl");
    assert!(
        frame.contains("WGR_NORMAL_CAVITY") && frame.contains("WGR_SKY_SPECULAR"),
        "both knobs must be documented on the struct they ride in"
    );
    // The three trailing lanes, in order, each at its own offset. Pinned as a set: any one of
    // them alone looks right.
    let src = include_str!("mod.rs");
    for (offset, payload) in [
        ("bind_size - 352", "cast_slice(&self.cave_lane)"),
        ("bind_size - 336", "cast_slice(&gi_lane)"),
        ("bind_size - 320", "cast_slice(&gi_origin_lane)"),
        ("bind_size - 304", "cast_slice(&matdbg)"),
        ("bind_size - 288", "cast_slice(&self.water_anim)"),
        ("bind_size - 272", "cast_slice(&relief)"),
        ("bind_size - 256", "cast_slice(&self.fog_far)"),
        ("bind_size - 240", "cast_slice(&self.render_scale_lane)"),
        ("bind_size - 224", "cast_slice(&self.snow_surface)"),
        ("bind_size - 208", "cast_slice(&self.ground_weather)"),
        ("bind_size - 192", "cast_slice(&weather_vp)"),
        ("bind_size - 96", "cast_slice(&weather_far_vp)"),
        ("bind_size - 112", "cast_slice(&[0_u32;4])"),
    ] {
        let at = src
            .find(&format!("{offset},"))
            .unwrap_or_else(|| panic!("no camera-UBO write at {offset}"));
        let window = &src[at..(at + 200).min(src.len())];
        assert!(
            window.contains(payload),
            "the write at {offset} must carry {payload}; the three trailing lanes are addressed \
             backwards from bind_size, so appending one moves the others"
        );
    }
    // ...and the WGSL must declare them in that same order, or the offsets address the wrong
    // fields with no error anywhere.
    let matdbg_at = frame.find("    matdbg: vec4<f32>,").expect("matdbg lane");
    let water_at = frame
        .find("    wateranim: vec4<f32>,")
        .expect("wateranim lane");
    let relief_at = frame.find("    relief: vec4<f32>,").expect("relief lane");
    let fogfar_at = frame.find("    fogfar: vec4<f32>,").expect("fogfar lane");
    let renscale_at = frame
        .find("    renscale: vec4<f32>,")
        .expect("renscale lane");
    assert!(
        matdbg_at < water_at
            && water_at < relief_at
            && relief_at < fogfar_at
            && fogfar_at < renscale_at
            && renscale_at < frame.find("    snow_surface: vec4<f32>,").expect("snow surface lane")
            && frame.find("    snow_surface: vec4<f32>,").unwrap()
                < frame.find("    ground_weather: vec4<f32>,").expect("ground weather lane")
            && frame.find("    ground_weather: vec4<f32>,").unwrap()
                < frame.find("    weather_vp: mat4x4<f32>,").expect("physical weather matrix")
            && frame.find("    weather_vp: mat4x4<f32>,").unwrap()
                < frame.find("    weather_cover: vec4<f32>,").expect("physical weather readiness")
            && frame.find("    weather_cover: vec4<f32>,").unwrap()
                < frame.find("    weather_gpu: vec4<u32>,").expect("physical weather GPU capacity proof"),
        "the WGSL lane order must match the upload offsets"
    );
    // Defaults: both ON, because both are constructed so they cannot brighten anything — the
    // cavity only multiplies and the specular only reallocates. 0 is the A/B arm for each.
    if std::env::var("WGR_NORMAL_CAVITY").is_err() {
        assert_eq!(normal_cavity(), 2.0, "cavity ships on; 0 is the A/B arm");
    }
    if std::env::var("WGR_SKY_SPECULAR").is_err() {
        assert_eq!(
            sky_specular(),
            1.0,
            "sky specular ships on; 0 is the A/B arm"
        );
    }
    // Announced through the GAME log naming both knobs, for the same reason as the ambient
    // normal-mapping line: the launcher discards stderr, so a stderr-only announcement cannot be
    // matched to a captured dawn screenshot.
    let line = normal_relief_log_line();
    assert!(
        line.contains("WGR_NORMAL_CAVITY") && line.contains("WGR_SKY_SPECULAR"),
        "the log line must name both knobs, got: {line}"
    );
    let lib = include_str!("../lib.rs");
    assert!(
        lib.contains("log.log(log_level::INFO, &crate::gfx3d::normal_relief_log_line());")
            && !lib.contains("eprintln!(\"{}\", crate::gfx3d::normal_relief_log_line()"),
        "the announcement must go through the LogSink (game log), not eprintln!"
    );
}

// WGR_ROAD_PIXEL_CONFORM: the road's DEPTH is re-seated on the terrain per FRAGMENT, on a
// separate entry point that only OnSurface (Offset::Decal) plain-path pipelines use. Guards the
// four ways this silently stops working: fs_main growing a frag_depth (early-Z off for every
// draw), fs_surface losing its heightmap taps, the pipeline selection drifting to some other
// key, and the heightmap group not being visible to the fragment stage at all.
#[test]
fn road_pixel_conform_reseats_onsurface_depth_per_fragment() {
    let shader = include_str!("shader3d.wgsl");
    // The plain colour fragment keeps fixed-function depth (early-Z on).
    assert!(
        shader.contains("fn fs_main(in: VsOut) -> @location(0) vec4<f32> {"),
        "fs_main must not write frag_depth; only the OnSurface twin does"
    );
    // The OnSurface twin writes frag_depth from the SAME height source the vertex conform
    // reads (surface_y_raster), walked along the view ray, on top of the vertex decal bias.
    let fs_surface = shader
        .find("fn fs_surface(in: VsOut) -> SurfaceOut {")
        .expect("fs_surface");
    let depth_fn = shader
        .find("fn surface_pixel_depth(in: VsOut) -> f32 {")
        .expect("surface_pixel_depth");
    assert!(
        fs_surface < depth_fn,
        "fs_surface must precede its depth helper in the source"
    );
    let depth_body = &shader[depth_fn..];
    let depth_body = &depth_body[..depth_body
        .find("\nfn shade_fragment")
        .expect("shade_fragment follows")];
    for needle in [
        "@builtin(frag_depth) depth: f32,",
        "surface_y_raster(p.xz + cam.xz, cam) - cam.y",
        "if (w <= 0.0 || hm_params.enabled < 0.5 || dist <= 1e-3) {",
        "let t = clamp(hy / dir.y, 0.5 * dist, 1.5 * dist);",
        "ndc = ndc + depth_bias * ndc * ndc;",
        "return mix(in.clip.z, clamp(ndc, 0.0, 1.0), w);",
    ] {
        assert!(
            shader.contains(needle) && (needle.starts_with('@') || depth_body.contains(needle)),
            "surface_pixel_depth must contain `{needle}`"
        );
    }
    // The pull is ALONG THE RAY toward the camera, not a vertical lift: looking up at a road
    // on a hillside, a vertical lift moves the point AWAY under reversed-Z and the terrain wins.
    assert!(
        depth_body
            .contains("let pulled = p * max(seated_dist - lift, 1e-3) / max(seated_dist, 1e-3);"),
        "the lift must move the seated point toward the camera along its view ray"
    );
    // The vertex path tells the fragment which vertices were pinned; skinned draws never are.
    assert!(
        shader.contains("@location(7) conform_w: f32,")
            && shader.contains("conform_w = 1.0;")
            && shader.contains("tangent_ws, binormal_ws, uv, instance, 0.0, vec2<f32>(0.0), vec2<f32>(0.0));"),
        "conform_w must be 1 for pinned (conform_sel 2) vertices and 0 for skinned draws"
    );
    // Pipeline selection: Offset::Decal, plain path, knob on -> fs_surface; nothing else.
    let this = include_str!("mod.rs");
    assert!(
        this.contains("let fs_entry = if key.offset == Offset::Decal && !key.skinned && road_pixel_conform() {")
            && this.contains("entry_point: Some(fs_entry),"),
        "only OnSurface plain-path colour pipelines may take the frag_depth entry point"
    );
    // The prepass never sees a Decal draw, so its fs_prepass twin needs no depth agreement.
    assert!(
        this.contains("&& self.offset == Offset::None") && this.contains("(\"depth_bias\", 0.0),"),
        "prepassed() must keep excluding Offset::Decal, or the prepass depth would disagree"
    );
    // The heightmap group must be visible to the fragment stage, or wgpu rejects the pipeline.
    // (LAWN: the entries are listed first, as `base_entries`, so the Whole World lawn's can be appended)
    let conform_layout = this
        .find("impl ConformGroup {")
        .and_then(|at| this[at..].find("let base_entries = [").map(|k| at + k))
        .expect("conform layout");
    let conform_layout = &this[conform_layout..conform_layout + 1200];
    assert_eq!(
        conform_layout
            .matches("visibility: wgpu::ShaderStages::VERTEX_FRAGMENT | wgpu::ShaderStages::COMPUTE,")
            .count(),
        2,
        "both conform bindings (heightmap + params) must be VERTEX_FRAGMENT | COMPUTE (the probe compute reads the heightmap too)"
    );
    // The lift constant is published to the shader.
    assert!(
        this.contains("(\"pixel_lift\", road_pixel_lift() as f64),")
            && shader.contains("override pixel_lift: f32 = 0.02;"),
        "WGR_ROAD_PIXEL_LIFT must reach the pixel_lift override"
    );
    // Default ON; 0 is the vertex-only A/B arm.
    if std::env::var("WGR_ROAD_PIXEL_CONFORM").is_err() {
        assert!(
            road_pixel_conform(),
            "the fix ships on; WGR_ROAD_PIXEL_CONFORM=0 is the A/B arm"
        );
    }
    if std::env::var("WGR_ROAD_PIXEL_LIFT").is_err() {
        assert_eq!(
            road_pixel_lift(),
            0.02,
            "a few centimetres, not metres: the owner has seen roads through mountains"
        );
    }
    // Announced through the GAME log (queued in Gfx3d::new, drained by render_frame), naming
    // the knob, so a captured screenshot can be matched to its arm. Not stderr.
    let line = road_pixel_conform_log_line();
    assert!(
        line.contains("WGR_ROAD_PIXEL_CONFORM"),
        "the log line must name the knob, got: {line}"
    );
    assert!(
        this.contains("queued_log: vec![road_pixel_conform_log_line()],")
            && !this.contains("eprintln!(\"{}\", road_pixel_conform_log_line()"),
        "the announcement must ride the queued game log, not eprintln!"
    );
    let lib = include_str!("../lib.rs");
    assert!(
        lib.contains("for line in self.gfx3d.take_queued_log() {"),
        "render_frame must still drain the queued log into the LogSink"
    );
}

// The interior steer must WRAP the bent normal, not discard it. Written separately from the test
// above because the failure it guards is the opposite one: a later edit that drops
// gtao_bent_normal_world and passes the raw surface normal into the interior steer would still
// satisfy "the interior term is wired up" while silently deleting the screen-space term.
#[test]
fn interior_sky_steer_composes_with_the_bent_normal() {
    for (name, src) in [
        (
            "shaders/shading.wgsl",
            include_str!("../shaders/shading.wgsl"),
        ),
        (
            "terrain/terrain.wgsl",
            include_str!("../terrain/terrain.wgsl"),
        ),
    ] {
        assert!(
            src.contains("interior_sky_ambient_normal(")
                && !src.contains("interior_sky_ambient_normal(world_abs, nrm)")
                && !src
                    .contains("interior_sky_ambient_normal(in.world_pos + frame.cam_pos.xyz, n)"),
            "{name} must feed the BENT normal into the interior steer, not the raw surface normal"
        );
    }
    let frame = include_str!("../shaders/frame.wgsl");
    // The steer is what turns visibility into direction; without the reach weighting it is just
    // an expensive way to return the normal.
    assert!(
        frame.contains("interior_sky_reach_dir(world_abs, n, i) * facing"),
        "the steered direction must be weighted by each direction's own visibility"
    );
}

// Test-only access to the shared group(0) camera layout.
//
// Modules that bind it (terrain, grass, the far tier) can only build their REAL pipelines in
// a headless test if they can get the REAL layout: a hand-copied stand-in would pass while
// silently drifting from the thing production uses, which is the precise failure mode a
// device test exists to rule out.
#[cfg(test)]
pub(crate) fn camera_layout_for_tests(device: &wgpu::Device) -> wgpu::BindGroupLayout {
    CameraGroup::new(device).layout
}

#[cfg(test)]
mod staging_tests {
    use super::{StorageArray, is_power_of_ten};

    #[test]
    fn conform_layouts_fit_the_fragment_storage_limit_on_device() {
        let Some((device, _queue)) = crate::gfx3d::cull::tests::headless() else {
            eprintln!("SKIP: no headless GPU for conform layout validation");
            return;
        };
        let scope = device.push_error_scope(wgpu::ErrorFilter::Validation);
        let conform = super::ConformGroup::new(&device);
        let limit = device.limits().max_storage_buffers_per_shader_stage;
        for (count, layout) in [(limit, &conform.gpu_layout), (limit - 1, &conform.layout)] {
            let entries: Vec<_> = (0..count).map(|binding| wgpu::BindGroupLayoutEntry {
                binding,
                visibility: wgpu::ShaderStages::FRAGMENT,
                ty: wgpu::BindingType::Buffer {
                    ty: wgpu::BufferBindingType::Storage { read_only: true },
                    has_dynamic_offset: false,
                    min_binding_size: None,
                },
                count: None,
            }).collect();
            let budget = device.create_bind_group_layout(&wgpu::BindGroupLayoutDescriptor {
                label: Some("snow_test_other_fragment_storage"),
                entries: &entries,
            });
            let _pipeline_layout = device.create_pipeline_layout(&wgpu::PipelineLayoutDescriptor {
                label: Some("snow_test_total_fragment_budget"),
                bind_group_layouts: &[Some(&budget), Some(layout)],
                immediate_size: 0,
            });
        }
        let error = pollster::block_on(scope.pop());
        assert!(error.is_none(), "conform layout exceeded device limits: {error:?}");
    }

    // The bug this guards: `ensure` caches the size it ASKED for, so once a `create_buffer`
    // comes back invalid (which is how wgpu reports out of memory) the same poisoned handle is
    // handed out for the rest of the process and every upload into it is refused. `invalidate`
    // is the only thing that lets the next frame try again — without it the second `ensure`
    // below returns false and nothing is ever rebuilt.
    #[test]
    fn invalidate_forces_the_next_ensure_to_rebuild() {
        let Some((device, _queue)) = crate::gfx3d::cull::tests::headless() else {
            return; // no GPU adapter in this environment
        };
        let mut array = StorageArray::new("wgr_test_storage");
        assert!(array.ensure(&device, 4096), "first ensure must create");
        assert!(
            !array.ensure(&device, 4096),
            "a satisfied capacity must not recreate"
        );
        array.invalidate();
        assert!(array.buf.is_none(), "invalidate must drop the handle");
        assert_eq!(
            array.cap, 0,
            "invalidate must forget the asked-for capacity"
        );
        assert!(
            array.ensure(&device, 4096),
            "after invalidate the next ensure must rebuild"
        );
        assert!(array.buf.is_some());
    }

    #[test]
    fn refusal_log_throttle_fires_on_decades_only() {
        let fired: Vec<u64> = (1..=1000).filter(|&n| is_power_of_ten(n)).collect();
        assert_eq!(fired, vec![1, 10, 100, 1000]);
        assert!(!is_power_of_ten(0));
    }
}

// REN-TEMP-001H/I: both velocity-object pipelines (rigid + skinned) are lazily built at
// runtime; this builds them on a real device so a WGSL/BGL mismatch fails HERE, not on
// the first frame someone enables WGR_TEMPORAL in-game. Skips silently with no adapter.
#[test]
fn velocity_obj_pipelines_build_on_a_real_device() {
    let instance =
        wgpu::Instance::new(wgpu::InstanceDescriptor::new_without_display_handle_from_env());
    let Ok(adapter) = pollster::block_on(instance.request_adapter(&wgpu::RequestAdapterOptions {
        power_preference: wgpu::PowerPreference::default(),
        compatible_surface: None,
        force_fallback_adapter: false,
        apply_limit_buckets: false,
    })) else {
        return;
    };
    let Ok((device, _queue)) =
        pollster::block_on(adapter.request_device(&wgpu::DeviceDescriptor::default()))
    else {
        return;
    };
    let _pass = VelocityObjPass::new(&device);
    device.poll(wgpu::PollType::wait_indefinitely()).unwrap();
}

// The 2026-08-30 lesson, pinned: skin_bake.wgsl and velocity_obj.wgsl hard-code the
// WgrMeshVertex word count in WGSL, where no compiler can check it against the Rust
// struct. When the vertex grew 9 -> 17 words, the bake silently wrote interleaved
// garbage for months of commits (default-off hid it), and the hunt cost a day. Any
// future vertex-layout change now fails HERE first, naming both files to update.
#[cfg(test)]
mod baked_vertex_stride_guard {
    #[test]
    fn wgsl_strides_match_the_rust_vertex() {
        let words = std::mem::size_of::<crate::ffi::WgrMeshVertex>() / 4;
        let tag = format!("WORDS_PER_VERT: u32 = {words}u");
        assert!(
            include_str!("skin_bake.wgsl").contains(&tag),
            "skin_bake.wgsl WORDS_PER_VERT != WgrMeshVertex ({words} words) — update the \
             shader's layout (positions/normals/uv/conform/tangent/binormal/uv1) too"
        );
        let vel_tag = format!("* {words}u");
        assert!(
            include_str!("velocity_obj.wgsl").contains(&vel_tag),
            "velocity_obj.wgsl prev_baked stride != WgrMeshVertex ({words} words)"
        );
    }
}

// ---- Sky-bake derived-data cache (module-level; no Gfx3d state) ---------------------------

// Bump when the bake output format or semantics change; old files are simply misses.
const SKY_BAKE_CACHE_VERSION: u32 = 1;

fn sky_bake_cache_enabled() -> bool {
    static ON: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    *ON.get_or_init(|| std::env::var("WGR_SKY_BAKE_CACHE").map(|v| v != "0").unwrap_or(true))
}

fn sky_bake_cache_dir() -> Option<std::path::PathBuf> {
    let base = std::env::var_os("LOCALAPPDATA")?;
    let dir = std::path::Path::new(&base).join("OpenPoseidon").join("skybake");
    std::fs::create_dir_all(&dir).ok()?;
    Some(dir)
}

fn sky_bake_cache_path(name: &str, lo: &[f32; 3], hi: &[f32; 3]) -> Option<std::path::PathBuf> {
    if !sky_bake_cache_enabled() {
        return None;
    }
    // FNV-1a over the lowered name + the lod0 bbox bits + the format version.
    let mut h: u64 = 0xcbf2_9ce4_8422_2325;
    let mut eat = |b: u8| {
        h ^= b as u64;
        h = h.wrapping_mul(0x0000_0100_0000_01b3);
    };
    for b in name.bytes() {
        eat(b.to_ascii_lowercase());
    }
    for v in lo.iter().chain(hi.iter()) {
        for b in v.to_le_bytes() {
            eat(b);
        }
    }
    for b in SKY_BAKE_CACHE_VERSION.to_le_bytes() {
        eat(b);
    }
    Some(sky_bake_cache_dir()?.join(format!("{h:016x}.skv")))
}

fn sky_bake_cache_read(path: &std::path::Path) -> Option<(Vec<[f32; 4]>, [f32; 3], [f32; 3])> {
    let data = std::fs::read(path).ok()?;
    if data.len() < 16 || &data[0..4] != b"SKV1" {
        return None;
    }
    let count = u32::from_le_bytes(data[4..8].try_into().ok()?) as usize;
    let expected = 16 + 24 + count * 16;
    if data.len() != expected {
        return None;
    }
    let mut bmin = [0f32; 3];
    let mut bmax = [0f32; 3];
    let mut off = 16;
    for v in bmin.iter_mut().chain(bmax.iter_mut()) {
        *v = f32::from_le_bytes(data[off..off + 4].try_into().ok()?);
        off += 4;
    }
    let mut vis = Vec::with_capacity(count);
    for _ in 0..count {
        let mut e = [0f32; 4];
        for v in e.iter_mut() {
            *v = f32::from_le_bytes(data[off..off + 4].try_into().ok()?);
            off += 4;
        }
        vis.push(e);
    }
    Some((vis, bmin, bmax))
}

fn sky_bake_cache_write(path: &std::path::Path, vis: &[[f32; 4]], bmin: &[f32; 3], bmax: &[f32; 3]) {
    let mut data = Vec::with_capacity(16 + 24 + vis.len() * 16);
    data.extend_from_slice(b"SKV1");
    data.extend_from_slice(&(vis.len() as u32).to_le_bytes());
    data.extend_from_slice(&[0u8; 8]); // reserved
    for v in bmin.iter().chain(bmax.iter()) {
        data.extend_from_slice(&v.to_le_bytes());
    }
    for e in vis {
        for v in e {
            data.extend_from_slice(&v.to_le_bytes());
        }
    }
    // Write-then-rename so a crash mid-write can never leave a torn file a later run trusts.
    // The temp name must be PRIVATE to this writer: `path.with_extension("tmp")` is one name
    // for every process baking this key, so two writers interleave into a single file and the
    // rename then publishes the mixture -- which is the exact failure the rename was added to
    // prevent. pid plus a process-local counter makes each attempt its own file.
    static TMP_SEQ: std::sync::atomic::AtomicU64 = std::sync::atomic::AtomicU64::new(0);
    let seq = TMP_SEQ.fetch_add(1, std::sync::atomic::Ordering::Relaxed);
    let tmp = path.with_extension(format!("tmp{}-{}", std::process::id(), seq));
    if std::fs::write(&tmp, &data).is_ok() && std::fs::rename(&tmp, path).is_err() {
        // A private temp that never got published is litter, not a cache entry.
        let _ = std::fs::remove_file(&tmp);
    }
}

// REN-TEMP-002, pinned: a bake-covered draw routes through the RIGID pipeline whose
// vertices are ALREADY world-transformed (the C++ palette premultiply), so its world
// SSBO entry must be identity. This decision lived inline in prepare() and was once
// left disabled (`false && bake_on`) when the draw routing it must mirror was
// reconnected — draws applied the world twice and every skinned character vanished
// off-screen under DLSS. These tests hold the seam so routing and packing cannot
// disagree silently again.
#[cfg(test)]
mod skin_bake_window_tests {
    // HW-RT round 5: the posed vertices the RT scene builds its soldier BLAS from, checked on a real device.
    // A mesh at pool vertex 130 (not on a window boundary), skinned with two bones; the bake through the
    // whole-pool binding and through the per-mesh window must both equal the CPU linear blend.
    #[test]
    fn windowed_skin_bake_matches_the_cpu_reference() {
        let Some((device, queue)) = crate::gfx3d::cull::tests::headless() else {
            return;
        };
        use wgpu::util::DeviceExt;
        const W: usize = 17;
        let vbase = 130u32;
        let count = 5u32;
        let pool_verts = 260usize;
        let mut pool = vec![0u32; pool_verts * W];
        let mut src = Vec::new();
        for v in 0..count as usize {
            let p = [0.1 + v as f32, 1.5 - 0.2 * v as f32, -0.3 * v as f32];
            let n = [0.0f32, 1.0, 0.0];
            let o = (vbase as usize + v) * W;
            for k in 0..3 {
                pool[o + k] = p[k].to_bits();
                pool[o + 3 + k] = n[k].to_bits();
            }
            pool[o + 6] = (0.25f32 * v as f32).to_bits();
            src.push(p);
        }
        // bones 0 and 1, weights 0.75 / 0.25 (Unorm8: 191 / 64)
        let skin: Vec<u32> = (0..count).flat_map(|_| [0u32 | (1 << 8), 191u32 | (64 << 8)]).collect();
        let m0 = glam::Mat4::from_rotation_y(0.7) * glam::Mat4::from_translation(glam::Vec3::new(2.0, 0.0, -1.0));
        let m1 = glam::Mat4::from_translation(glam::Vec3::new(0.0, 3.0, 0.5)) * glam::Mat4::from_scale(glam::Vec3::splat(1.5));
        let mut palette = vec![glam::Mat4::IDENTITY; 128];
        palette[0] = m0;
        palette[1] = m1;
        let module = device.create_shader_module(wgpu::ShaderModuleDescriptor {
            label: Some("t_skin_bake"),
            source: wgpu::ShaderSource::Wgsl(include_str!("skin_bake.wgsl").into()),
        });
        let pipeline = device.create_compute_pipeline(&wgpu::ComputePipelineDescriptor {
            label: None,
            layout: None,
            module: &module,
            entry_point: Some("main"),
            compilation_options: Default::default(),
            cache: None,
        });
        let pool_buf = device.create_buffer_init(&wgpu::util::BufferInitDescriptor { label: None, contents: bytemuck::cast_slice(&pool), usage: wgpu::BufferUsages::STORAGE });
        let skin_buf = device.create_buffer_init(&wgpu::util::BufferInitDescriptor { label: None, contents: bytemuck::cast_slice(&skin), usage: wgpu::BufferUsages::STORAGE });
        let pal: Vec<f32> = palette.iter().flat_map(|m| m.to_cols_array()).collect();
        let pal_buf = device.create_buffer_init(&wgpu::util::BufferInitDescriptor { label: None, contents: bytemuck::cast_slice(&pal), usage: wgpu::BufferUsages::STORAGE });
        let run = |windowed: bool| -> Vec<u32> {
            let out = device.create_buffer(&wgpu::BufferDescriptor {
                label: None,
                size: (count as u64) * super::SKIN_VERT_BYTES,
                usage: wgpu::BufferUsages::STORAGE | wgpu::BufferUsages::COPY_SRC,
                mapped_at_creation: false,
            });
            let start = (vbase / super::SKIN_WINDOW_VERTS) as u64 * super::SKIN_WINDOW_VERTS as u64;
            let in_res = if windowed {
                wgpu::BindingResource::Buffer(wgpu::BufferBinding {
                    buffer: &pool_buf,
                    offset: start * super::SKIN_VERT_BYTES,
                    size: std::num::NonZeroU64::new((vbase as u64 - start + count as u64) * super::SKIN_VERT_BYTES),
                })
            } else {
                pool_buf.as_entire_binding()
            };
            let p = super::BakeParamsGpu {
                vert_count: count,
                instance_count: 1,
                palette_base: 0,
                out_base_vertex: 0,
                in_base_vertex: if windowed { vbase % super::SKIN_WINDOW_VERTS } else { vbase },
                _pad: [0; 3],
            };
            let ubo = device.create_buffer_init(&wgpu::util::BufferInitDescriptor { label: None, contents: bytemuck::bytes_of(&p), usage: wgpu::BufferUsages::UNIFORM });
            let b0 = device.create_bind_group(&wgpu::BindGroupDescriptor {
                label: None,
                layout: &pipeline.get_bind_group_layout(0),
                entries: &[
                    wgpu::BindGroupEntry { binding: 0, resource: in_res },
                    wgpu::BindGroupEntry { binding: 1, resource: skin_buf.as_entire_binding() },
                    wgpu::BindGroupEntry { binding: 2, resource: pal_buf.as_entire_binding() },
                    wgpu::BindGroupEntry { binding: 3, resource: out.as_entire_binding() },
                ],
            });
            let b1 = device.create_bind_group(&wgpu::BindGroupDescriptor {
                label: None,
                layout: &pipeline.get_bind_group_layout(1),
                entries: &[wgpu::BindGroupEntry { binding: 0, resource: ubo.as_entire_binding() }],
            });
            let read = device.create_buffer(&wgpu::BufferDescriptor {
                label: None,
                size: out.size(),
                usage: wgpu::BufferUsages::MAP_READ | wgpu::BufferUsages::COPY_DST,
                mapped_at_creation: false,
            });
            let mut enc = device.create_command_encoder(&Default::default());
            {
                let mut cp = enc.begin_compute_pass(&Default::default());
                cp.set_pipeline(&pipeline);
                cp.set_bind_group(0, &b0, &[]);
                cp.set_bind_group(1, &b1, &[]);
                cp.dispatch_workgroups(1, 1, 1);
            }
            enc.copy_buffer_to_buffer(&out, 0, &read, 0, out.size());
            queue.submit([enc.finish()]);
            read.slice(..).map_async(wgpu::MapMode::Read, |_| {});
            let _ = device.poll(wgpu::PollType::wait_indefinitely());
            let v: Vec<u32> = bytemuck::cast_slice(&read.slice(..).get_mapped_range().expect("mapped")).to_vec();
            v
        };
        let whole = run(false);
        let window = run(true);
        assert_eq!(whole, window, "the window must read the same source vertices bit for bit");
        let (w0, w1) = (191.0f32 / 255.0, 64.0f32 / 255.0);
        for v in 0..count as usize {
            let p = glam::Vec3::from(src[v]).extend(1.0);
            let want = (m0 * p) * w0 + (m1 * p) * w1;
            let o = v * W;
            let got = glam::Vec3::new(f32::from_bits(window[o]), f32::from_bits(window[o + 1]), f32::from_bits(window[o + 2]));
            assert!((got - want.truncate()).length() < 1e-4, "vertex {v}: got {got} want {}", want.truncate());
            assert_eq!(window[o + 6], (0.25f32 * v as f32).to_bits(), "uv passes through");
        }
    }

    // The windowed skin bake (pool past one storage binding): the window starts on a 256-byte boundary, holds
    // the whole mesh, and the shader's (in_base_vertex + v) lands on the same source vertex.
    #[test]
    fn the_window_is_aligned_and_covers_the_mesh() {
        assert_eq!(super::SKIN_VERT_BYTES, std::mem::size_of::<crate::ffi::WgrMeshVertex>() as u64);
        for (vbase, count) in [(0u32, 10u32), (63, 1), (64, 500), (33_554_431, 4000), (31_000_123, 2)] {
            let start = (vbase / super::SKIN_WINDOW_VERTS) as u64 * super::SKIN_WINDOW_VERTS as u64;
            let offset = start * super::SKIN_VERT_BYTES;
            assert_eq!(offset % 256, 0);
            let local = vbase % super::SKIN_WINDOW_VERTS;
            assert_eq!(start + local as u64, vbase as u64, "same source vertex");
            let size = (vbase as u64 - start + count as u64) * super::SKIN_VERT_BYTES;
            assert!(offset + size >= (vbase as u64 + count as u64) * super::SKIN_VERT_BYTES);
            assert!(size <= (count as u64 + 63) * super::SKIN_VERT_BYTES);
        }
    }
}

#[cfg(test)]
mod baked_world_packing {
    use super::*;

    fn draw(mesh: u64, palette_slot: u32) -> WgrDraw3D {
        // WgrDraw3D is ABI-frozen plain data; zeroed + the fields under test.
        let mut d: WgrDraw3D = unsafe { std::mem::zeroed() };
        d.mesh = mesh;
        d.palette_slot = palette_slot;
        d.world = [
            2.0, 0.0, 0.0, 0.0, //
            0.0, 2.0, 0.0, 0.0, //
            0.0, 0.0, 2.0, 0.0, //
            5.0, 6.0, 7.0, 1.0,
        ];
        d.conform0 = [1.0, 2.0, 3.0, 4.0];
        d
    }

    fn base_map(entries: &[(u32, u64)]) -> FxHashMap<(u32, u64), u32> {
        entries.iter().map(|&(s, m)| ((s, m), 0u32)).collect()
    }

    #[test]
    fn a_bake_covered_draw_packs_identity_world_and_no_conform() {
        let d = draw(7, 3);
        let obj = object_gpu_for_draw(&d, true, &base_map(&[(3, 7)]));
        assert_eq!(obj.world, IDENTITY_MAT4, "baked verts already carry the world");
        assert_eq!(obj.conform0, [0.0; 4], "conform is folded pre-bake too");
    }

    #[test]
    fn an_uncovered_skinned_draw_keeps_its_real_world() {
        // Skinned but not planned by prepare_skin_bake (e.g. bake map miss): the
        // VS-skinning fallback ignores the object world, but routing (baked_draw_base)
        // answers None for it, so the SSBO entry must stay the draw's own.
        let d = draw(7, 3);
        let obj = object_gpu_for_draw(&d, true, &base_map(&[(3, 8)]));
        assert_eq!(obj.world, d.world);
        assert_eq!(obj.conform0, d.conform0);
    }

    #[test]
    fn bake_off_packs_the_real_world_even_with_a_stale_map() {
        let d = draw(7, 3);
        let obj = object_gpu_for_draw(&d, false, &base_map(&[(3, 7)]));
        assert_eq!(obj.world, d.world);
    }

    #[test]
    fn a_rigid_draw_is_never_treated_as_baked() {
        let d = draw(7, NO_PALETTE);
        let obj = object_gpu_for_draw(&d, true, &base_map(&[(NO_PALETTE, 7)]));
        assert_eq!(obj.world, d.world);
    }

    // The key is (palette_slot, mesh), not palette_slot alone: one skeleton pose is
    // drawn as several sibling meshes, and keying by slot only once corrupted every
    // sibling (see prepare_skin_bake). Pin the compound key.
    #[test]
    fn sibling_meshes_on_one_palette_slot_are_keyed_independently() {
        let body = draw(7, 3);
        let head = draw(9, 3);
        let map = base_map(&[(3, 7)]);
        assert_eq!(object_gpu_for_draw(&body, true, &map).world, IDENTITY_MAT4);
        assert_eq!(object_gpu_for_draw(&head, true, &map).world, head.world);
    }
}

#[cfg(test)]
mod vegetation_flutter_tests {
    #[test]
    fn colour_and_both_motion_paths_bound_the_same_leaf_only_term() {
        // VEG-SWAY: the colour formula lives in veg_sway.wgsl (frame.wgsl only wraps it).
        for source in [
            include_str!("../shaders/veg_sway.wgsl"),
            include_str!("gpu_driven.wgsl"),
            include_str!("velocity_obj.wgsl"),
        ] {
            assert!(source.contains("(min(amp * hs * 0.22 * gust, 0.025) * f)"));
            assert!(!source.contains("(amp * hs * 0.22 * f * gust)"));
            assert!(source.contains("var bend = dir * (amp * hs * s * gust);"));
        }
    }

    // BRANCH-WIND (Grove): colour + prepass, both motion lanes and the cascades move a branch the same way.
    #[test]
    fn grove_branch_wind_reaches_every_retained_vertex_path() {
        let gpu = include_str!("gpu_driven.wgsl");
        assert!(gpu.contains("grove_branch_wind_with(uv1, rot, phase_xz, branch_wind, frame.foliaged, frame.foliagee)"));
        assert!(gpu.contains("grove_branch_wind_with(uv1, vrot, phase_xz, branch_wind, frame.foliaged, frame.foliagee)"));
        assert!(gpu.contains("grove_branch_wind_at(uv1, vrot, phase_xz, branch_wind, velp.sway_prev.x"));
        assert!(gpu.contains("l_prev + g_prev"));
        let shadow = include_str!("gpu_driven_shadow.wgsl");
        assert!(shadow.contains("phase_xz, branch_wind, pass_data.sway_d, pass_data.sway_e)"));
        let cull = include_str!("cull.rs");
        assert_eq!(cull.matches("(\"branch_wind\", branch_wind())").count(), 3);
    }

    #[test]
    fn leaf_flutter_stays_small_without_suppressing_calm_wind_response() {
        let amplitude = |amp: f32, height: f32, gust: f32, flutter: f32| {
            (amp * height * 0.22 * gust).min(0.025) * flutter
        };
        assert_eq!(amplitude(0.0, 1.0, 1.0, 1.0), 0.0);
        assert_eq!(amplitude(1.0, 0.0, 1.0, 1.0), 0.0);
        assert_eq!(amplitude(1.0, 1.0, 1.0, 0.0), 0.0);
        assert_eq!(amplitude(0.01, 0.1, 1.0, 1.0), 0.01 * 0.1 * 0.22);
        assert_eq!(amplitude(1.05, 5.0, 1.65, 1.0), 0.025);
        assert_eq!(amplitude(1.05, 5.0, 1.65, 2.0), 0.05);
    }
}


#[cfg(test)]
mod sky_atlas_tests {
    #[test]
    fn atlas_growth_preserves_prior_payload_and_zeroes_unwritten_rows() {
        let instance = wgpu::Instance::default();
        let adapter = pollster::block_on(instance.request_adapter(&wgpu::RequestAdapterOptions::default())).unwrap();
        let (device, queue) = pollster::block_on(adapter.request_device(&wgpu::DeviceDescriptor::default())).unwrap();
        let mut atlas = super::StorageArray::new("sky_atlas_test");
        assert!(atlas.ensure_preserving(&device, &queue, 16));
        let first = [1.25f32, 2.5, 3.75, 4.0];
        queue.write_buffer(atlas.buf.as_ref().unwrap(), 0, bytemuck::cast_slice(&first));
        assert!(!atlas.ensure_preserving(&device, &queue, 32));
        assert!(atlas.ensure_preserving(&device, &queue, 8192));
        let second = [9.0f32, 8.0, 7.0, 6.0];
        queue.write_buffer(atlas.buf.as_ref().unwrap(), 4096, bytemuck::cast_slice(&second));
        let staging = device.create_buffer(&wgpu::BufferDescriptor {
            label: Some("sky_atlas_readback"), size: 8192,
            usage: wgpu::BufferUsages::COPY_DST | wgpu::BufferUsages::MAP_READ,
            mapped_at_creation: false,
        });
        let mut encoder = device.create_command_encoder(&wgpu::CommandEncoderDescriptor::default());
        encoder.copy_buffer_to_buffer(atlas.buf.as_ref().unwrap(), 0, &staging, 0, 8192);
        queue.submit([encoder.finish()]);
        let (tx, rx) = std::sync::mpsc::channel();
        staging.slice(..).map_async(wgpu::MapMode::Read, move |r| { let _ = tx.send(r); });
        device.poll(wgpu::PollType::wait_indefinitely()).unwrap();
        rx.recv().unwrap().unwrap();
        let data = staging.slice(..).get_mapped_range().expect("wgpu: mapped range of a mapped buffer");
        let values: &[f32] = bytemuck::cast_slice(&data);
        assert_eq!(&values[..4], &first);
        assert_eq!(&values[1024..1028], &second);
        assert!(values[4..1024].iter().all(|&x| x == 0.0));
        assert!(values[1028..].iter().all(|&x| x == 0.0));
    }
}

/// UMBAU-A3 (measuring tool): `WGR_BIND_STATS=1` counts, per frame, how often the bindless
/// object-texture array is bound explicitly -- [0] direct path (draw_one / bind_plain_whole),
/// [1] GPU-driven draws, [3] weather cover -- and how often the per-draw object group is set [2].
/// Every bindless set makes wgpu-core register every texture of the array at `finish()`
/// (docs/verification/wgpu-umbau-20261102.md A.7). lib.rs logs the means every 300 frames.
/// Off = no counting.
pub(crate) static BIND_STATS: [std::sync::atomic::AtomicU32; 4] =
    [const { std::sync::atomic::AtomicU32::new(0) }; 4];

pub(crate) fn bind_stats_on() -> bool {
    static FLAG: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    *FLAG.get_or_init(|| std::env::var("WGR_BIND_STATS").is_ok_and(|v| v.trim() == "1"))
}

#[inline]
fn bind_stat(i: usize) {
    if bind_stats_on() {
        BIND_STATS[i].fetch_add(1, std::sync::atomic::Ordering::Relaxed);
    }
}

/// WGR_REBIND_ON_SKIN_SWITCH=1: re-set bind groups 2..=4 after a plain<->skinned switch (the
/// behaviour before 2026-10-20).
fn rebind_on_skin_switch() -> bool {
    static FLAG: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    *FLAG.get_or_init(|| std::env::var("WGR_REBIND_ON_SKIN_SWITCH").map(|v| v == "1").unwrap_or(false))
}
