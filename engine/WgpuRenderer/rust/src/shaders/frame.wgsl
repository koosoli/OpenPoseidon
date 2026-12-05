#define_import_path frame
#import layered_fog_optics::{FogConsumer, fog_camera_matches, fog_legacy_closure, fog_surface_open, fog_ray_far, fog_transport}
#import veg_sway
#ifdef FOREST_SHADOW_GO
#import canopy_go::{go_floor_shade}
#endif

// Shared group(0): the per-frame camera/environment UBO plus the cascade shadow
// map + comparison sampler. Every 3D pipeline (lit meshes, terrain) binds this
// exact layout, so the structs and bindings live here once. The UBO global is
// deliberately named `frame` so importers can write `frame.proj` etc. unchanged.

struct FrameParams {
    fog_start: f32,
    fog_inv_range: f32,
    fog_enabled: f32, // 0 = off, 1 = on
    shadow_strength: f32,
};

struct ShadowBlock {
    cascade_vp: array<mat4x4<f32>, 4>,
    splits: vec4<f32>, // per-tier select distance (omni radius / frustum eye-depth)
    omni_radius: vec4<f32>,
    ctl: vec4<f32>,  // {count, omni_count, fade_range, bias_const}
    // `ctlb`, not `ctl2`: naga_oil forbids composable-module identifiers ending
    // in a digit (naga's namer reserves numeric suffixes for disambiguation).
    ctlb: vec4<f32>, // {texel_size, darkness, normal_offset_scale, pcf}
    cam_fwd: vec4<f32>, // w: contact filter (0 fixed, 1 full, 2 budget)
    sun_dir: vec4<f32>, // w: tan(sun angular radius)
    // LGT-010: one perspective view-projection per shadowing spot light, and
    // {count, darkness, texel_size, first_layer}. Separate from cascade_vp because
    // these are selected by light index rather than by distance.
    local_vp: array<mat4x4<f32>, 24>,
    local_ctl: vec4<f32>,
};

struct Frame {
    proj: mat4x4<f32>,
    view: mat4x4<f32>,
    fog_color: vec4<f32>,
    params: FrameParams,
    shadow: ShadowBlock,
    cam_pos: vec4<f32>, // world-space camera position (used by the terrain pipeline)
    sun_diffuse: vec4<f32>, // sun light, accommodation folded in (terrain)
    sun_ambient: vec4<f32>,
    sun_dir_world: vec4<f32>, // main light's surface-to-light direction (terrain)
    // inverse(view) * inverse(proj), computed Rust-side in f64 (the reversed-Z / infinite-far
    // proj is ill-conditioned to invert in f32; invert the two SEPARATELY, as the sky does).
    // Unprojects a forward-NDC point vec4(ndc.xy, 1 - stored_depth, 1) to a CAMERA-RELATIVE
    // world position (÷ w). Appended after the WgrCamera bytes in the camera upload, so it is
    // NOT part of the WgrCamera C ABI. Used by water seabed-depth reconstruction (Stage 2);
    // reusable by SSAO / refraction / contact shadows.
    inv_view_proj: mat4x4<f32>,
    // Foliage lighting knobs (docs/foliage-translucency-plan.md), appended after inv_view_proj
    // in the camera upload (mirrors WgrFoliage). Read by shade() for cutout/vegetation draws.
    //   foliage  = (trans_scale, distortion, trans_power, wrap)
    //   foliageb = (ambient_boost, normal_bend[bush], crown_y_offset[bush], fill_fade_end)
    //   foliagec = (gi_strength, tree_bend, tree_crown_y, dusk_curve)
    // `foliageb`/`foliagec` not `foliage2`/`foliage3`: naga_oil forbids composable identifiers
    // ending in a digit.
    //   foliaged = (sway_strength, sway_speed, wind_dir_x, wind_dir_z)
    //   foliagee = (sway_time, wind_gust, sway_leaf, sway_stiffness)
    // VEG-SWAY: geometric wind on vegetation MODELS, read by BOTH object vertex shaders
    // (shader3d::vs_main and gpu_driven::vs_gpu). Until this existed the wgpu path animated
    // grass and nothing else, so a forest stood dead still in a gale. The wind vector is the
    // World/Weather/WindModel sample -- the same one the grass field and the cloud deck read,
    // pushed from EngineWgpu -- so all three lean together instead of each inventing air.
    // `sway_time` rather than reusing `wateranim.x`: that lane is 0.0 on any world whose
    // water params were never set (lib.rs `underwater_params().unwrap_or(0.0)`), which would
    // silently freeze the canopy on exactly the imported worlds this was built for.
    foliage: vec4<f32>,
    foliageb: vec4<f32>,
    foliagec: vec4<f32>,
    foliaged: vec4<f32>,
    foliagee: vec4<f32>,
    // xyz = plane normal, w = offset; zero normal disables clipping. This is appended
    // by Rust, keeping WgrCamera's C++ ABI unchanged.
    clip_plane: vec4<f32>,
    // Screen-space AO gate (docs/screen-space-ao-plan.md), appended after clip_plane.
    //   x = 1 when the GTAO pass ran this frame and its buffer may be read (0 = off)
    //   y = 1 for the raw AO debug view
    //   z = 1 to steer sky irradiance by the bent normal (Stage 2 directional ambient)
    //   w = how much of the NORMAL MAP's angular deviation the directional sky ambient keeps,
    //       [0,1] (WGR_AMBIENT_NORMAL_MAPPED, default 1; 0 = the pre-fix look exactly).
    //       Shares this lane with the bent-normal gate because it modifies the same lookup --
    //       x/y/z say how the ambient DIRECTION is steered by occlusion, w says whether the
    //       per-pixel surface detail survives that steer. Unlike x/y/z it is NOT gated on the
    //       GTAO camera: it is a property of the surface, not of a screen-space buffer.
    //       Read by shading::shade; see the block there for why it is a rotation, not a blend.
    gtao: vec4<f32>,
    // Interior sky visibility (docs/interior-sky-visibility-plan.md), appended after gtao.
    //   skyvis_vp[i]  = ABSOLUTE world -> sky-map layer i's ortho clip space (w = 1, ortho)
    //   skyvis_dir[i] = that layer's direction toward the sky (xyz, world), w = its cosine weight
    //   skyvis        = (gate, debug, strength, floor)
    //   skyvisb       = (kernel_uv, bias_ndc, directional, unused)
    // The DIRECTIONS ride the UBO rather than living as constants here: they and the matrices are
    // one consistent set produced together on the CPU, and a WGSL copy of them is exactly the
    // "two twins of one buffer with nothing checking they agree" trap.
    // `skyvisb` not `skyvis2`: naga_oil forbids composable identifiers ending in a digit.
    skyvis_vp: array<mat4x4<f32>, 5>,
    skyvis_dir: array<vec4<f32>, 5>,
    skyvis: vec4<f32>,
    skyvisb: vec4<f32>,
    // Stage 2 (per-model BAKED volumes): (gate, strength, floor, debug). Its own lane rather
    // than sharing `skyvis` so the two implementations can be toggled independently and A/B'd
    // live — which is the only way to judge which one looks right.
    skyvisc: vec4<f32>,
    // TUNNEL-OPTIK A3-A5: underground local-light shading, already multiplied by the CAMERA's
    // underground factor on the CPU (so every lane is exactly 0 above ground and by default).
    //   x = per-lamp fill gain (WGR_CAVE_FILL), y = fill reach as a multiple of the lamp's reach
    //   (WGR_CAVE_FILL_RADIUS, not premultiplied), z = GTAO weight on local light
    //   (WGR_CAVE_LOCAL_AO), w = screen-space GI share kept underground (WGR_CAVE_SSGI).
    // Sits between skyvisc and gi: the sky block before it is addressed from the front and the
    // lanes after it from the end of the block, so inserting here moves neither.
    cave: vec4<f32>,
    // Material Debug (dev panel, Materials tab) for the RETAINED path:
    //   x = view      0 full material, 1 base colour only, 2 decoded normal
    //   y = flags     bit0 disable normal map, bit1 invert normal Y,
    //                 bit2 compose Multi layers (SET = compose, the default)
    // These are presentation switches, so they live here and are read per fragment
    // rather than being baked into the material records at registration -- baking
    // them is why the toggles did nothing on a world that was already loaded.
    // REN-GI-001: the probe volume. gi = (enabled, weight, interior AO mix, debug);
    // giorigin = (world origin xyz of probe (0,0,0), spacing). Two lanes before matdbg, which
    // Rust addresses from the END of the block, so the tail offsets there moved by 32 bytes.
    gi: vec4<f32>,
    giorigin: vec4<f32>,
    matdbg: vec4<f32>,
    // DZ-005 — DayZ water surface animation, read by BOTH object paths for sections that
    // declared themselves reflective (the CalmWater family). One frame-global lane rather
    // than a per-material field, because Enoch ships exactly ONE river flow map for all 804
    // river segments and the ripple constants are identical across every water `.emat`.
    //   x = engine time in seconds (WgrWaterParams.time, i.e. Glob.time — pauses when it does)
    //   y = ripple strength; 0 disables the world-space normal sample entirely (A/B switch)
    //   z = flow strength (StreamSpeedInfl); 0 = no scrolling along the flow map
    //   w = the flow map's BINDLESS texture slot, 0 when the world ships none (Chernarus)
    // `wateranim` and not `water_anim0`/`water2`: naga_oil forbids composable identifiers
    // ending in a digit (see `ctlb` above).
    wateranim: vec4<f32>,
    // Normal-map RELIEF UNDER AMBIENT LIGHT — the two terms that make a normal map read when
    // the sun is not carrying it. Appended after wateranim; it is now the LAST lane.
    //   x = cavity exponent   (WGR_NORMAL_CAVITY,  default 2, 0 = off/bit-identical)
    //   y = sky-specular gain (WGR_SKY_SPECULAR,   default 1, 0 = off/bit-identical)
    //   z = SEASON-LEAVES: the share of a generated tree's leaves the season has taken (0 = the
    //       summer crown, so a zero-filled camera loses none; veg_sway::season_leaf_gone). Also a
    //       per-camera property every view must agree on, which is why it rides this
    //       unconditional lane rather than a gated one; the cascades get it in ShadowPassUbo.
    //   w = SEASON-LEAVES: how far the leaves still on a generated tree have turned (0 = green,
    //       1 = all yellow/orange/russet/brown; gpu_driven.wgsl fs_gpu, colour only)
    // Its own lane rather than the spare halves of `matdbg`: those are DEBUG switches the dev
    // panel owns and resets, and a lighting term parked in one would be turned off by a UI
    // action that has nothing to do with it. Read by frame::normal_map_cavity /
    // frame::sky_specular_split, called from shading::shade and terrain's fs_terrain.
    relief: vec4<f32>,
    // FAR-FOG CLOSURE, the LAST lane (appended by Rust; WgrCamera's C ABI is unchanged).
    //   x = the fraction of the draw distance at which fog reaches FULL. 1.0 is the behaviour
    //       from before this lane existed, where fog saturates only exactly at the far plane.
    //       Lower closes the horizon earlier, which is what hides the edge of the drawn world.
    //   y = OnSurface (road/decal) per-pixel depth lift, flat metres
    //   z = the same, per metre of distance, BEFORE the grazing division
    //   w = ceiling on the total lift, as a fraction of the distance
    // Every lane reads 0 as "use the shipped default", so a zero-filled or never-written camera
    // behaves exactly as it did before the lane existed. The three road knobs live here rather
    // than as pipeline override constants because they were CONSTANTS: tuning them cost a
    // rebuild and a redeploy per value, which is how a ten-minute sweep became an afternoon.
    // See road_lift_flat / road_lift_per_m / road_lift_max_frac below.
    // (No longer the last lane — `renscale` was appended after it, REN-TEMP-001D.)
    fogfar: vec4<f32>,
    // REN-TEMP-001D — render-scale-aware texture LOD, the LAST lane (appended by Rust; the
    // WgrCamera C ABI is unchanged). When the 3D scene renders below the output resolution
    // (WGR_RENDER_SCALE), implicit-derivative texture sampling picks mips for the REDUCED
    // pixel density and the upscaled image goes soft. The fix is the standard one: bias the
    // sampled LOD by log2(render/output).
    //   x = mip bias, log2(render_width / output_width), <= 0 (0 at native scale)
    //   y = gradient scale, 2^x — multiplies EXPLICIT gradients (textureSampleGrad ignores
    //       bias, so the terrain path scales its ddx/ddy instead; same optics, other API)
    //   z = AST-012A mip-feedback ROTATION: this frame's group index
    //   w = AST-012A mip-feedback GROUP COUNT; 0 disables the feedback write entirely
    // The rotation pair rides here rather than in the feedback buffer's own header because
    // every fragment tests it: a uniform-buffer read folds into a constant for the draw, where
    // a storage load would be a memory access per fragment for a value that never varies.
    // A zero-filled camera reads bias 0 / grad_scale() 1.0 and no feedback — bit-identical to
    // pre-lane.
    renscale: vec4<f32>,
    // Renderer-private object snow, appended without changing WgrCamera's public ABI:
    // actual deposit metres, snowline height (-1 disabled), ramp range, snowline depth.
    // Raised roofs use their own fragment height and never the terrain shelter/track deficit.
    snow_surface: vec4<f32>,
    // Shared ground film: retained rain wetness, effective liquid rain, sea level, simulation time.
    // Renderer-private tail; the public WgrCamera layout is unchanged.
    ground_weather: vec4<f32>,
    // Physical vertical weather depth, independent of artistic sky/AO settings.
    // Absolute-world matrix of the map actually recorded before colour this frame.
    weather_vp: mat4x4<f32>,
    // ready, vertical bias in NDC, edge safety margin in UV, physical feature active.
    // Pending/aborted/disabled maps are ready=0 and provide no exposure proof.
    weather_cover: vec4<f32>,
    // This physical cull's actual GPU counters: opaque args, cutout args,
    // total record reservations, per-variant argument capacity. No fragment storage.
    weather_gpu: vec4<u32>,
    // Independent opt-in far physical map: private Rust tail.
    weather_far_vp: mat4x4<f32>,
    weather_far_cover: vec4<f32>,
    weather_far_gpu: vec4<u32>,
};

// REN-TEMP-001D helpers. Material/albedo/normal/cutout sampling uses `mip_bias()` via
// textureSampleBias; explicit-gradient sampling multiplies both gradients by `grad_scale()`.
// LUT / env / shadow / SampleLevel lookups take NEITHER — their LOD is not a function of
// screen pixel density.
fn mip_bias() -> f32 {
    return frame.renscale.x;
}
fn grad_scale() -> f32 {
    return select(frame.renscale.y, 1.0, frame.renscale.y <= 0.0);
}

// ---------------------------------------------------------------------------
// VEG-SWAY -- geometric wind on vegetation MODELS. The maths lives in veg_sway.wgsl, parameterised
// by the two wind lanes, so the cascade shadow pass (which has no frame group) sways its casters
// with exactly the same code (VEG-SWAY-SHADOW). These wrappers keep the names every importer of
// `frame` already uses and feed them frame.foliaged / frame.foliagee.
fn veg_sway_height(model_y: f32, bush: bool) -> f32 {
    return veg_sway::veg_sway_height(model_y, bush);
}
fn veg_sway_phase(phase_xz: vec2<f32>, leaf: f32) -> vec2<f32> {
    return veg_sway::veg_sway_phase(phase_xz, leaf);
}
fn branch_wind_weight(uv1: vec2<f32>) -> f32 {
    return veg_sway::branch_wind_weight(uv1);
}
fn branch_sway_at(uv1: vec2<f32>, amp: f32, t: f32, dir: vec2<f32>, gust_frac: f32) -> vec3<f32> {
    return veg_sway::branch_sway_at(uv1, amp, t, dir, gust_frac);
}
fn tree_instance_hash(uv1: vec2<f32>, xz: vec2<f32>) -> f32 {
    return veg_sway::tree_instance_hash(uv1, xz);
}
fn branch_sway_offset(uv1: vec2<f32>) -> vec3<f32> {
    return veg_sway::branch_sway_with(uv1, frame.foliaged, frame.foliagee);
}
// LEAF-FLUTTER (veg_sway.wgsl leaf_flutter_at): this frame's lanes.
fn leaf_flutter_offset(uv1: vec2<f32>, model_y: f32, phase_xz: vec2<f32>, k: f32) -> vec3<f32> {
    return veg_sway::leaf_flutter_with(uv1, model_y, phase_xz, k, frame.foliaged, frame.foliagee);
}
fn veg_sway_offset(model_y: f32, phase_xz: vec2<f32>, leaf: f32) -> vec3<f32> {
    return veg_sway::veg_sway_with(model_y, phase_xz, leaf, frame.foliaged, frame.foliagee);
}
fn season_leaf_gone(uv1: vec2<f32>, tree_h: f32, cutout: bool) -> bool {
    return veg_sway::season_leaf_gone(uv1, tree_h, cutout, frame.relief.z);
}

// Material Debug accessors. `flags` is a bitfield carried in a float lane, so it is
// rounded before masking rather than compared.
fn matdbg_view() -> u32 { return u32(frame.matdbg.x + 0.5); }
fn matdbg_flag(bit: u32) -> bool { return (u32(frame.matdbg.y + 0.5) & (1u << bit)) != 0u; }
// Stable view IDs shared by shader3d.wgsl, gpu_driven.wgsl and Engine.hpp. Keep these
// append-only: captures and command-line automation upload the integer directly.
const MATDBG_VIEW_FULL: u32 = 0u;
const MATDBG_VIEW_BASE_COLOR: u32 = 1u;
const MATDBG_VIEW_NORMAL: u32 = 2u;
const MATDBG_VIEW_AMBIENT_SHADOW: u32 = 3u;
const MATDBG_VIEW_SPECULAR_GLOSS: u32 = 4u;
const MATDBG_VIEW_UV: u32 = 5u;
const MATDBG_VIEW_LIGHTING: u32 = 6u;
const MATDBG_DISABLE_NORMAL: u32 = 0u;
const MATDBG_INVERT_NORMAL_Y: u32 = 1u;
const MATDBG_COMPOSE_MULTI: u32 = 2u;
// DZ-007 -- the dev panel's "Disable Fresnel / Environment" checkbox
// (Engine::MaterialDebugSettings::disableFresnelEnvironment). SET suppresses both the
// Fresnel sky reflection and the world-space water ripple, returning a CalmWater surface to
// its pre-DZ-003 look at runtime with no restart. Read by both object paths.
const MATDBG_DISABLE_FRESNEL_ENV: u32 = 3u;
// The dev panel's "Disable SMDI / Specular-Gloss" (MaterialDebugSettings::disableSpecularGloss,
// WGR_MATERIAL_DISABLE_SPECULAR). SET leaves `specular_slot` unsampled so the section shades
// with its flat specular constant, the state it was in before the map was bound. Read by the
// GPU-driven path only: the per-draw path carries no specular map to begin with.
const MATDBG_DISABLE_SPECULAR: u32 = 4u;

// One frame-global point or spot light. Positions are ABSOLUTE world space so a
// single upload serves every camera; the shader reconstructs the camera-relative
// offset via frame.cam_pos. Colours are pre-scaled by NightEffect on the CPU
// (fade out by day). Matches the C ABI WgrLight.
struct Light {
    pos: vec4<f32>,     // xyz = world-absolute position, w = start-attenuation distance
    diffuse: vec4<f32>, // rgb = diffuse * nightEffect
    ambient: vec4<f32>, // rgb = ambient * nightEffect
    dir: vec4<f32>,     // xyz = beam direction (spot), w = isSpot (1) else 0
                        // LAMP-CORE: fract(abs(w)) = 0.5 * (1 - source/core), lighting::light_flat_ratio
};

@group(0) @binding(0) var<uniform> frame: Frame;
@group(0) @binding(1) var shadow_map: texture_depth_2d_array;
@group(0) @binding(2) var shadow_samp: sampler_comparison;
// Frame-global light store, shared by the lit-mesh + terrain pipelines. The
// active light count for this camera rides in frame.cam_pos.w (the buffer itself
// is a fixed capacity, so its length is not the count).
@group(0) @binding(3) var<storage, read> lights: array<Light>;

// Long-range terrain sun-shadow mask (terrain_shadow.wgsl compute sweep), promoted
// into the shared frame group so BOTH terrain and lit meshes sample it — that is
// how objects (infantry, buildings, aircraft) receive a mountain's cast shadow, not
// just the terrain. Per column it stores the world height below which that column is
// terrain-shadowed: .r = ceiling, .g = penumbra half-width (m), .b = strength; a
// point at (xz, y) is occluded by how far y sits below the ceiling. `map` takes a
// world-xz to the mask's [0,1] UV; enabled = 0 until a heightmap is loaded.
struct TerrainShadowMap {
    origin: vec2<f32>,     // world_origin
    inv_span: vec2<f32>,   // 1 / (hm_dims * terrain_grid): world-xz -> [0,1] over the map
    half_texel: vec2<f32>, // 0.5 / mask_dims
    enabled: f32,
    // Sky-visibility (AO) controls (docs/sky-visibility-ambient-plan.md): strength scales the effect
    // (0 = off), floor keeps a minimum ambient in fully-occluded columns.
    sky_vis_strength: f32,
    sky_vis_floor: f32,
    sky_vis_debug: f32,    // 1 = terrain outputs the raw sky-view factor as greyscale
    sky_vis_contrast: f32, // occ = 1 - pow(V, contrast); >1 deepens the AO for near-1 V
    // Existing offset44 padding: opt-in wet-soil colour enum0..4, default0.
    pad_c: f32,
    // CLD-020: xy = the cloud transmittance map's snapped world-xz min corner, z = 1/span (m),
    // w = strength (0 = disabled -> fully lit).
    cloud_shadow: vec4<f32>,
};
@group(0) @binding(4) var terrain_shadow_mask: texture_2d<f32>;
@group(0) @binding(5) var terrain_shadow_samp: sampler;
@group(0) @binding(6) var<uniform> terrain_shadow_map: TerrainShadowMap;
fn wet_soil_debug_mode() -> u32 {
    let mode = terrain_shadow_map.pad_c;
    if (!(mode >= 1.0 && mode <= 4.0 && floor(mode) == mode)) { return 0u; }
    return u32(mode);
}

// Aerial-perspective froxel volume (filled by cs_froxel in sky.wgsl): XY = screen,
// Z = distance with a squared distribution. rgb = in-scattered light toward the camera,
// a = transmittance from the camera to that froxel. The forward shaders apply fog with
// ONE trilinear tap here — every fragment fogs by its OWN distance, so transparents and
// foliage are correct and 2D (which never samples this) is simply never fogged. The
// clamping sampler is shared with the terrain mask (binding 5).
@group(0) @binding(21) var layer_fog_tex: texture_3d<f32>;
@group(0) @binding(22) var<uniform> layer_fog_packet: FogConsumer;
@group(0) @binding(23) var layer_fog_solar_tex: texture_3d<f32>;
@group(0) @binding(24) var layer_fog_native_tex: texture_2d<f32>;
@group(0) @binding(7) var froxel_tex: texture_3d<f32>;
@group(0) @binding(8) var froxel_samp: sampler;

// Diffuse sky irradiance as 9 spherical-harmonic RGB coefficients, projected from the sky
// reflection env map each frame (sky_sh.wgsl / Sky::render_sh). The lit-mesh + terrain fragment
// shaders evaluate directional ambient from these on the sky-lit path (sky_irradiance), replacing
// the old flat ambient fill. rgb per coeff; w padding.
struct SkySh {
    c: array<vec4<f32>, 9>,
};
@group(0) @binding(9) var<uniform> sky_sh: SkySh;

// Coarse sky-visibility (sky-view factor) mask: R8Unorm, one bilinear tap gives the cosine-weighted
// fraction of sky a terrain column can see (1 = open, 0 = fully occluded). Terrain-owned, produced by
// the CPU horizon scan (terrain/skyvis.rs); sampled with the terrain-shadow sampler (binding 5) and
// mapping (binding 6). See terrain_sky_visibility / sky_vis_ao below.
@group(0) @binding(10) var terrain_skyvis_mask: texture_2d<f32>;

// Screen-space ambient occlusion (GTAO + bilateral blur, gfx3d/gtao*.wgsl) at render resolution:
//   rgb = bent normal, VIEW space, unit length — the average direction light still reaches this
//         pixel from (Stage 2)
//   a   = ambient visibility in [0,1], 1 = unoccluded
// Gfx3d-owned, produced from the depth+normal prepass each frame before the colour pass. Read
// with textureLoad at the fragment's OWN pixel — it is already a per-pixel screen-space quantity,
// and under MSAA every covered sample of a pixel legitimately shares one value (plan §5).
// See gtao_ao / gtao_bent_normal_world below.
@group(0) @binding(11) var gtao_tex: texture_2d<f32>;

// Interior sky-visibility map (gfx3d/sky_vis.rs): a top-down orthographic DEPTH map of the
// retained object set over a box around the camera, Depth32Float, forward-Z (0 = top of the box).
// Sampled with the CASCADE comparison sampler at binding 2 — its LessEqual compare is exactly
// "is my depth at or in front of the stored occluder", i.e. "can I see the sky", and the hardware
// 2x2 PCF gives each tap a sub-texel gradient for free. See interior_sky_reach below.
@group(0) @binding(12) var interior_sky_map: texture_depth_2d_array;
// CLD-020: sun transmittance through the cloud deck, one texel per world square, written each
// frame by cs_cloud_shadow. Sampled with the clamping terrain sampler (binding 5).
@group(0) @binding(13) var cloud_shadow_tex: texture_2d<f32>;
// REN-GI-001: the probe volume, six y-slabs of 8 (ambient-cube faces +X -X +Y -Y +Z -Z),
// each texel irradiance/pi. Sampled with the froxel's linear sampler.
@group(0) @binding(14) var gi_probes: texture_3d<f32>;
// REN-GI-003: the matching per-face distance moments (mean r, mean r^2), point-sampled.
@group(0) @binding(15) var gi_probe_dist: texture_3d<f32>;
// REN-GI-012 (gfx3d/ssgi.rs): screen-space GI at half the render resolution, rgb = irradiance/pi,
// a = the texel's linear view z (0 = none). A 1x1 zero dummy while the feature is off.
#ifdef GI_SSGI
@group(0) @binding(25) var ssgi_tex: texture_2d<f32>;
#endif
// SSS-BEND-001 (gfx3d/sss_bend.rs): screen-space sun visibility for ground vegetation, full
// resolution, r = 1 lit .. 0 shadowed. Only while WGR_SSS_BEND=1.
#ifdef SSS_BEND
@group(0) @binding(26) var sss_tex: texture_2d<f32>;
#endif
// SSR-ALL (gfx3d/ssr_all.rs): stochastic screen-space reflections for non-classified surfaces,
// full resolution, rgb = reflected radiance x confidence (premultiplied; last frame's image, the sky-ambient knob not divided out),
// a = confidence. Only while WGR_SSR_ALL=1.
#ifdef SSR_ALL
@group(0) @binding(27) var ssr_all_tex: texture_2d<f32>;
#endif

struct SurfaceRays {
    sun: vec4<f32>,
    color: vec4<f32>,
    tune: vec4<f32>,
    shape: vec4<f32>,
};
@group(0) @binding(16) var<uniform> surface_rays: SurfaceRays;
@group(0) @binding(17) var monitor_scene: texture_2d<f32>;
@group(0) @binding(18) var weather_depth_map: texture_depth_2d;
@group(0) @binding(20) var weather_far_depth_map: texture_depth_2d;
@group(0) @binding(19) var ground_sky_env: texture_2d<f32>;

// Existing atmosphere/cloud radiance, shared with the sea. Its coarse 256x128
// bake is already filtered; no sun disc or unresolved microtexture enters it.
fn ground_sky_reflection(dir: vec3<f32>) -> vec3<f32> {
    let u = fract(atan2(dir.z, dir.x) / 6.28318530718 + 0.5);
    let v = acos(clamp(dir.y, -1.0, 1.0)) / 3.14159265359;
    return textureSampleLevel(ground_sky_env, terrain_shadow_samp, vec2<f32>(u, v), 0.0).rgb;
}

// Diffuse sky irradiance for a world-space surface normal, from the SH-9 sky projection
// (Ramamoorthi, "An Efficient Representation for Irradiance Environment Maps"), divided by PI so
// it is the Lambertian ambient reflectance factor (final ambient = albedo * sky_irradiance * scale).
// A future sky-visibility (AO) term multiplies this per point by the fraction of sky it can see.
fn sky_irradiance(n: vec3<f32>) -> vec3<f32> {
    let l00 = sky_sh.c[0].rgb;
    let l1m1 = sky_sh.c[1].rgb;
    let l10 = sky_sh.c[2].rgb;
    let l11 = sky_sh.c[3].rgb;
    let l2m2 = sky_sh.c[4].rgb;
    let l2m1 = sky_sh.c[5].rgb;
    let l20 = sky_sh.c[6].rgb;
    let l21 = sky_sh.c[7].rgb;
    let l22 = sky_sh.c[8].rgb;
    let x = n.x;
    let y = n.y;
    let z = n.z;
    let c1 = 0.429043;
    let c2 = 0.511664;
    let c3 = 0.743125;
    let c4 = 0.886227;
    let c5 = 0.247708;
    let e = c1 * l22 * (x * x - y * y) + c3 * l20 * (z * z) + c4 * l00 - c5 * l20
        + 2.0 * c1 * (l2m2 * x * y + l21 * x * z + l2m1 * y * z)
        + 2.0 * c2 * (l11 * x + l1m1 * y + l10 * z);
    return max(e, vec3<f32>(0.0)) * (1.0 / 3.14159265359);
}

// ---------------------------------------------------------------------------
// Normal-map relief under AMBIENT light.
//
// THE PROBLEM, measured. Arma 3 Stratis stone wall, freefly 3094.20 2138.07 170.45 169.9 -6.3,
// fraction of wall pixels that WGR_MATERIAL_DISABLE_NORMAL moves by more than 8/255:
//   hour 10 (direct sun)      42.6%   mean |d| 11.18   at wall mean level 65
//   hour  6 (ambient)          6.5%   mean |d|  2.85   at wall mean level 39
// Steering the SH-9 sky-irradiance lookup along the mapped normal (the `gtao.w` term, see
// shading::shade) lifted the dawn figure to 10.3% and no further, which is the expected ceiling:
// an order-2 spherical-harmonic field is low-frequency BY CONSTRUCTION, so rotating its argument
// can change the average tone of a bumpy surface but cannot resolve a bump. Relief needs a term
// whose output is high-frequency in the normal, and there are exactly two honest candidates that
// do not invent light: micro-OCCLUSION (a crevice sees less sky) and Fresnel-weighted sky
// SPECULAR (the reflectance itself varies per pixel). Both live here rather than in shading.wgsl
// because the terrain shader is not allowed to import shading (its pipeline layout has no lights
// binding) and the ground has the same dawn flatness.
// ---------------------------------------------------------------------------

// Micro-occlusion of the AMBIENT term, derived from how far the normal map turned this pixel.
//
// DERIVATION, not a tuned curve. Treat the mapped normal as a microfacet sitting on the macro
// surface. The macro surface is an occluding half-space at that facet, and the cosine-weighted
// fraction of the facet's own hemisphere lying above a plane whose normal makes an angle t with
// it is exactly (1 + cos t)/2 -- the standard half-space ambient-occlusion result. cos t is
// dot(geometric, mapped), which for a tangent-space map is just its z. So the physical term is
// `0.5 + 0.5 * c`, needing no new texture fetch, no derivative and no authored data.
//
// The exponent `k` (WGR_NORMAL_CAVITY) generalises it because the half-space value is a LOWER
// BOUND on the occlusion: it counts one occluder, and a real micro-surface has neighbours on
// every side, so k = 1 is the provable floor and the shipped default of 2 is the honest estimate
// of a surface that occludes itself from more than one direction. k = 0 returns exactly 1.0 and
// the whole term vanishes -- a flat normal map (c == 1) is also exactly 1.0 at every k, so an
// unmapped surface is bit-identical either way. That double guarantee is the point: this may
// never brighten anything and may never touch a surface that has no relief to reveal.
//
// It multiplies the AMBIENT only. On direct sun it would double-count N.L (which already answers
// "how much sun does this facet catch") and produce the classic over-darkened normal map. It is
// also safe against double-darkening an authored occlusion map, because the wgpu material path
// binds none: SectionMaterial carries colour / normal / SMDI / Multi-layer slots and no ambient-
// shadow (`_as`) slot at all -- Engine::MaterialDebugSettings names an AmbientShadow view but
// nothing implements it. The one occlusion this cannot see is AO baked into a `_co` albedo by the
// artist, which is a constant of the texture and would be double-counted by ANY runtime AO term
// (GTAO and sky-vis included); it is not new exposure introduced here.
//
// `geo_n` may be zero (decal sections authored without normals) and `n` is assumed unit.
fn normal_map_cavity(geo_n: vec3<f32>, n: vec3<f32>) -> f32 {
    let k = frame.relief.x;
    if (k <= 0.0) {
        return 1.0;
    }
    let g2 = dot(geo_n, geo_n);
    if (g2 < 1e-8) {
        return 1.0;
    }
    // SATURATED at the far hemisphere, not guarded out of it. The ambient STEER refuses to act
    // when the mapped normal falls behind the geometric one (it would rotate by ~180 degrees
    // about an arbitrary axis), and copying that "no information, change nothing" stance here
    // was the first draft — but this term is a scalar, so bailing to 1.0 puts a hard step from
    // 0.5^k straight back to full brightness at exactly 90 degrees, i.e. a bright rim around the
    // steepest part of every crevice. Clamping instead makes the term continuous and monotone
    // everywhere and lands on the physically right value: a facet at or past the horizon sees
    // exactly half the hemisphere, which is what 0.5^k says.
    //
    // Unreachable in practice on an authored surface either way — decode_nohq reconstructs z as
    // a non-negative sqrt and terrain floors it at 1e-3, so a real normal map cannot produce a
    // negative cosine. It is the world-space water-ripple normal and broken tangent frames this
    // has to stay well-behaved for.
    let c = max(dot(geo_n * inverseSqrt(g2), n), 0.0);
    return pow(0.5 + 0.5 * c, k);
}

// Dielectric normal-incidence reflectance. 0.04 is the standard value for the non-metals this
// corpus is made of (stone, plaster, painted metal, wood); it is NOT the 0.02 of env_fresnel,
// which is specifically air/water for the DayZ CalmWater surfaces.
const SKY_SPEC_F0: f32 = 0.04;

// Grazing-angle SKY SPECULAR, returned as a REALLOCATION of the ambient rather than an addition.
//   .rgb = the specular radiance, already weighted by its Fresnel term
//   .a   = the weight the DIFFUSE sky term must be scaled by, i.e. 1 - that Fresnel term
// so the caller writes `sky_irradiance(diffuse_n) * split.a + split.rgb` and the total ambient
// energy is unchanged to the accuracy of "the two lobes see a similar sky". That construction is
// deliberate and is the answer to the standing complaint that sunlit walls blow out: this term
// CANNOT add energy, only move it between two lookups, so a bright surface stays exactly as
// bright and only its per-pixel VARIATION changes. At gain 0 it returns (0,0,0,1) and the caller
// is bit-identical to the pre-existing line.
//
// The relief comes from two places at once, and both are per-pixel: the Schlick term is a fifth
// power of (1 - N.V), so a bump that tips a facet toward grazing gains reflectance sharply; and
// the lookup direction is the MIRROR direction, which swings by twice the normal's deviation, so
// it walks much further across the sky's gradient than the diffuse normal does. That is why this
// resolves detail the SH steer alone cannot, even though it reads the same SH-9 field.
//
// ROUGHNESS-AWARE, via Lazarov's `max(gloss, F0)` ceiling on the grazing term: a rough surface
// does not become a mirror at grazing incidence, and letting Schlick run to 1.0 paints a bright
// Fresnel rim on every silhouette in the scene. `gloss` is derived from the material's Blinn
// exponent by the caller; a material with no authored specular has gloss 0, so it keeps a flat
// 4% reallocation and this term is (correctly) invisible on it.
//
// `mask` is the per-texel specular level (SMDI green, 1 when the material binds no map) — a real
// per-pixel signal already fetched, so it costs nothing to respect and it keeps the term off the
// parts of a surface the artist marked as non-reflective.
//
// SH-9 is used rather than the `sky_env` equirect map on purpose: an order-2 field is a good
// approximation of a WIDE specular lobe (the rough surfaces this term is for) and it is bound to
// every 3D pipeline, whereas sky_env is a group(1) binding that only the two object pipelines
// have and that is a 1x1 dummy until Sky lends the real view. A sharp lobe for genuinely glossy
// materials would need that map and is not attempted here.
//
// `view_dir` is the surface -> eye direction (camera-relative space puts the camera at 0, so it
// is normalize(-world_pos)); `n` is the MAPPED shading normal and must be unit.
fn sky_specular_split(n: vec3<f32>, view_dir: vec3<f32>, gloss: f32, mask: f32) -> vec4<f32> {
    let mirror = reflect(-view_dir, n);
    return sky_specular_split_l(n, view_dir, gloss, mask, sky_irradiance(mirror));
}

// The same split with the reflected radiance supplied by the caller (SSR-ALL); with
// sky_irradiance(reflect(-view_dir, n)) it is sky_specular_split exactly.
fn sky_specular_split_l(n: vec3<f32>, view_dir: vec3<f32>, gloss: f32, mask: f32, l: vec3<f32>) -> vec4<f32> {
    let gain = frame.relief.y;
    if (gain <= 0.0) {
        return vec4<f32>(0.0, 0.0, 0.0, 1.0);
    }
    let ndotv = clamp(dot(n, view_dir), 0.0, 1.0);
    let f_grazing = max(clamp(gloss, 0.0, 1.0), SKY_SPEC_F0);
    let c = 1.0 - ndotv;
    let c2 = c * c;
    let f = clamp(
        (SKY_SPEC_F0 + (f_grazing - SKY_SPEC_F0) * (c2 * c2 * c)) * clamp(mask, 0.0, 1.0) * gain,
        0.0,
        1.0);
    return vec4<f32>(l * f, 1.0 - f);
}

// SSR-ALL: the radiance a non-classified surface reflects, to feed sky_specular_split's existing
// Fresnel split in place of the SH sky (the split's weights are untouched -- only its incoming
// radiance changes). `sky_l` is what the split would have used (sky_irradiance(mirror)); `gloss`
// is the split's own roughness lane (1 - roughness), so the material work that drives it
// (feat/ofp-materials, WGR_GGX_ALL) drives the reflection too. Order: the screen-space hit where
// the ray found one, weighted by its confidence and faded in with gloss (a rough lobe's SH sky
// integral is already the right answer); then, where it missed, the probe volume's irradiance in
// the mirror direction -- the local light around the point, so an interior stops reflecting open
// sky -- shared by SSR_ALL_PROBE; then the SH sky as before. Main camera only (frame.gtao.x).
fn ssr_all_radiance(frag_coord: vec2<f32>, world_abs: vec3<f32>, mirror: vec3<f32>, gloss: f32,
                    sky_l: vec3<f32>) -> vec3<f32> {
#ifdef SSR_ALL
    if (frame.gtao.x < 0.5) {
        return sky_l;
    }
    var l = sky_l;
    let probe_share = f32(#{SSR_ALL_PROBE}) * 0.01;
    if (probe_share > 0.0) {
        let g = gi_irradiance(world_abs, mirror);
        l = mix(l, g.rgb, g.a * probe_share);
    }
    let dims = vec2<i32>(textureDimensions(ssr_all_tex));
    if (dims.x < 2) {
        return l;
    }
    let s = textureLoad(ssr_all_tex, clamp(vec2<i32>(frag_coord), vec2<i32>(0), dims - vec2<i32>(1)), 0);
    let full_at = f32(#{SSR_ALL_GLOSS}) * 0.01;
    // s is premultiplied (rgb = radiance x confidence): mix(l, rgb / a, a * g) = l (1 - a g) + rgb g.
    let g = smoothstep(0.5 * full_at, full_at, gloss);
    let a = clamp(s.a, 0.0, 1.0);
    if (a * g > 0.0) {
        l = l * (1.0 - a * g) + max(s.rgb, vec3<f32>(0.0)) * (g / max(frame.sun_ambient.w, 1e-3));
    }
    return l;
#else
    return sky_l;
#endif
}

// Blinn-Phong exponent -> gloss (1 - roughness), for sky_specular_split's grazing ceiling.
// Roughness from the exponent by the usual correspondence alpha = sqrt(2 / (p + 2)): p = 0 gives
// roughness 1 / gloss 0 (a material with no authored specular gets no sky specular beyond F0),
// p = 8 gives gloss 0.55, p = 64 gives 0.83.
fn spec_power_to_gloss(spec_power: f32) -> f32 {
    return clamp(1.0 - sqrt(2.0 / (max(spec_power, 0.0) + 2.0)), 0.0, 1.0);
}

// Aerial-perspective fog for a camera-relative fragment position. The froxel volume
// supplies only the fog COLOUR — the physically scattered airlight along this view ray,
// so it reddens toward the sun and meets the sky seamlessly at the horizon. The blend
// AMOUNT comes from the scene fog range (fogStart -> fogMax), NOT the froxel's physical
// transmittance: over the game's short (~km) view distance physical extinction is far
// too weak to dissolve distant geometry (objects would pop at the cull edge) and its
// inscatter is far too bright up close (uniform grey wash, since the airlight is on the
// sky's physical radiance scale while surfaces are legacy-lit ~1). Gating by the game
// fog factor fixes both by construction: near -> amount 0 -> untouched surface; at fogMax
// -> amount 1 -> surface fully replaced by the airlight, dissolving into the sky. The
// engine widens/narrows [fogStart, fogMax] per weather, so THAT is the atmosphere-density
// / "not every morning is foggy" control. Per-fragment: foliage, fences and transparents
// all fog by their own pixel distance; 2D never calls this.
//
// REN-ATM-001. `g_atmo_amount` records what this invocation's aerial-perspective blend actually
// was, so a caller can COUNT the term rather than assert it: -1 = apply_fog never ran or bailed
// (no atmosphere on this fragment), >= 0 = the airlight mix weight that was applied. It is a
// per-invocation private, so it costs a register and no memory traffic, and it is set by the fog
// code itself -- a census reading it cannot drift away from the path it is measuring the way a
// re-evaluated copy of the condition would.
var<private> g_atmo_amount: f32 = -1.0;
#ifdef FAR_FOREST_AERIAL
const FF_AERIAL: f32 = 4.0;
// SmartImposter hazeColor() (0.47, 0.58, 0.72) normalised to luminance 1.
const FF_HAZE_TINT: vec3<f32> = vec3<f32>(0.47, 0.58, 0.72) / 0.5654;
#endif

// REN-ATM-001: did THIS fragment receive the aerial-perspective term? See `g_atmo_amount`.
fn atmo_applied() -> bool {
    return g_atmo_amount >= 0.0;
}

fn apply_fog_receiver(rgb_lit: vec3<f32>, world_pos_rel: vec3<f32>, receiver: bool) -> vec3<f32> {
    if (frame.params.fog_enabled <= 0.5 || frame.params.fog_inv_range <= 0.0) {
        return rgb_lit;
    }
    let dist = length(world_pos_rel);
#ifdef FAR_FOREST_CANOPY_DEBUG
    // WGR_FAR_FOREST_CANOPY_DEBUG=1, only while the camera is above 900 m: the canopy grid under each surface.
    // R = blurred coverage (A), G = depth below the grid's canopy top (G - y) / 30 m, B = 1 where the grid has any
    // canopy (A > 0.002); magenta = the grid is off.
    if (frame.cam_pos.y > 900.0) {
        if (terrain_shadow_map.enabled < 0.5) { return vec3<f32>(1.0, 0.0, 1.0); }
        let dbg_abs = world_pos_rel + frame.cam_pos.xyz;
        let dbg_uv = (dbg_abs.xz - terrain_shadow_map.origin) * terrain_shadow_map.inv_span;
        let dbg_c = textureSampleLevel(terrain_skyvis_mask, terrain_shadow_samp, clamp(dbg_uv, vec2<f32>(0.0), vec2<f32>(1.0)), 0.0);
        return vec3<f32>(clamp(dbg_c.a, 0.0, 1.0), clamp((dbg_c.g - dbg_abs.y) / 30.0, 0.0, 1.0), select(0.0, 1.0, dbg_c.a > 0.002));
    }
#endif
#ifdef FAR_FOREST_CANOPY_AO
    let rgb_in = rgb_lit * far_canopy_ao(world_pos_rel + frame.cam_pos.xyz, dist);
#else
    let rgb_in = rgb_lit;
#endif
    // max_dist = fogStart + 1/fogInvRange = the scene fog-max range, which the engine also
    // uses as the camera far plane AND the terrain-grid cull distance — i.e. the real max
    // draw distance. Geometry cannot exist past it, so it's the anchor: at max_dist the fog
    // is full, so a terrain tile appearing at the far clip is already fully dissolved into
    // the sky (see cs_froxel: the far froxels ARE the sky) and fades in smoothly as it nears.
    let max_dist = frame.params.fog_start + 1.0 / frame.params.fog_inv_range;
    // Exponential (power) ramp, replacing the game's broad linear fogStart->fogMax fade:
    // pow(u, k) is ~0 across the near/mid field and rises hard only near the edge, so the
    // scene stays clear yet nothing pops at the cull distance. Density tracks the weather
    // fog range via max_dist (shorter range in fog -> u climbs sooner -> heavier fog), so
    // this stays weather-responsive with no gameplay impact (game fog logic is untouched).
    // Falloff exponent (frame.fog_color.w, from SkySettings::fogFalloff): high = clear near/
    // mid + fog only at the edge; low (~1) = dense fog throughout, revealing the froxel's
    // volumetric terrain sun-shadowing / god rays. Guarded so a zero-fill can't full-fog.
    let falloff = max(frame.fog_color.w, 0.1);
    // WHERE the fog finishes, not just how fast it gets there.
    //
    // `falloff` alone cannot solve "the far distance should be denser, to hide the terrain that
    // has been deleted", because it is a single exponent on a ramp pinned to reach 1.0 exactly AT
    // max_dist and nowhere before it. Lowering it to thicken the far field also thickens the near
    // and mid field -- it murks up the whole world to fix the last few hundred metres -- and even
    // then the horizon itself is only just barely closed.
    //
    // The horizon is where things actually disappear: the terrain grid, the object cull ring
    // (Scene::GetObjectDrawDistance) and the map's own edge all sit at or just inside max_dist,
    // and any of them showing through means watching the world end. Dividing by `close` moves the
    // point of FULL fog inward, so everything from there out is uniformly the sky's own airlight
    // and there is no edge left to see. Near and mid barely move, because pow() keeps them near
    // zero either way.
    //
    // This can only ever ADD cover at the far end, so it cannot reintroduce the object pop-in
    // that anchoring the cull to max_dist was there to prevent: an object arriving at the cull
    // edge is now fully fogged with margin rather than exactly at the boundary.
    let close = select(clamp(frame.fogfar.x, 0.3, 1.0), 1.0, frame.fogfar.x <= 0.0);
    let u = clamp(dist / (max_dist * close), 0.0, 1.0);
    let amount = pow(u, falloff);
    // Screen uv from a reprojection of the world position (matches cs_froxel's ndc->uv),
    // and distance -> slice with the fill's squared map (w = sqrt(dist / max)).
    let clip = frame.proj * frame.view * vec4<f32>(world_pos_rel, 1.0);
    let uv = (clip.xy / clip.w) * vec2<f32>(0.5, -0.5) + vec2<f32>(0.5, 0.5);
    let inscat = textureSampleLevel(froxel_tex, froxel_samp, vec3<f32>(uv, sqrt(u)), 0.0).rgb;
    g_atmo_amount = amount; // REN-ATM-001 census witness; see g_atmo_amount.
    // RFG-192: native worlds' aerial perspective (fog_enabled = 2 + extinction x 1e3, EngineWgpu):
    // exponential haze toward this direction's full airlight (the far froxel), UNDER the distance
    // ramp above, which still closes the horizon. 0 everywhere else (fog_enabled <= 2).
    var rgb = rgb_in;
    if (frame.params.fog_enabled > 2.0) {
        // RFG-202: code = 10 x round(airlight scale x 100) + extinction x 1e3 (< 1); tens 0 = 1.
        let code = frame.params.fog_enabled - 2.0;
        let tens = floor(code / 10.0);
        let sigma = (code - tens * 10.0) * 1.0e-3;
        let air_scale = select(1.0, tens / 100.0, tens > 0.5);
        let airlight = air_scale * textureSampleLevel(froxel_tex, froxel_samp, vec3<f32>(uv, 1.0), 0.0).rgb;
#ifdef FAR_FOREST_AERIAL
        // FAR-FOREST-AERIAL (WGR_FAR_FOREST_AERIAL=1, default off). The haze above is ONE extinction (green
        // Rayleigh + Mie, x3 on OFP worlds) for all three channels, toward an airlight EngineWgpu halves on OFP
        // worlds (WGR_OFP_AERIAL_AIR 0.5): every distance turns the same grey, a dark canopy gains blue at
        // 300-800 m (the teal far forest) and nothing lifts toward the sky by 2-4 km (far-forest-compare:
        // forest luma ~0.66 at every distance, sky/treeline 0.8-1.0).
        // Ported from SamG-Coder/SmartImposter (MIT, @34d4cb1, main.rgen "the forest scene's haze"): per-channel
        // beta = (Rayleigh 5.8, 13.5, 33.1 + aerosol 2.0) x 1e-6 /m x strength, T = exp(-beta t),
        // col = col T + haze (1 - T), haze = hazeColor() = (0.47, 0.58, 0.72) x 0.95, a blue-GREY. Ours: that
        // colour at the luminance of the far froxel's full physical airlight (not the air_scale above, which
        // halves it on OFP worlds). The froxel's own colour is a saturated blue and turned the far canopy blue
        // (round 1: hue 205). Strength FF_AERIAL (theirs 1 = a clear
        // day over tens of km; Everon's views end at ~4 km). Inside 100 m the stock haze stays (near unchanged).
        let ff_beta = (vec3<f32>(5.8e-6, 13.5e-6, 33.1e-6) + vec3<f32>(2.0e-6)) * FF_AERIAL;
        let ff_t = exp(-ff_beta * dist);
        let ff_haze = dot(airlight / air_scale, vec3<f32>(0.2126, 0.7152, 0.0722)) * FF_HAZE_TINT;
        let ff_rgb = rgb * ff_t + ff_haze * (vec3<f32>(1.0) - ff_t);
        rgb = mix(mix(rgb, airlight, 1.0 - exp(-dist * sigma)), ff_rgb, smoothstep(100.0, 250.0, dist));
#else
        rgb = mix(rgb, airlight, 1.0 - exp(-dist * sigma));
#endif
    }
    let background = mix(rgb, inscat, amount);
    if (!fog_camera_matches(layer_fog_packet, frame.view, frame.proj, frame.cam_pos.xyz)) { return background; }
    let absolute = world_pos_rel + frame.cam_pos.xyz;
    // A surface can block rain while outdoor mist still lies in front of it.
    let surface_open = fog_surface_open(weather_map_coverage(absolute), receiver);
    let ray_far=fog_ray_far(layer_fog_packet.control.y,frame.cam_pos.y,world_pos_rel.y/max(dist,0.00001),layer_fog_packet.camera.w,layer_fog_packet.control.w);
    // Shelter is asked of the AIR in front of the surface (0.3 m toward the camera), not the surface
    // point: the underside of a thin roof plank is within the cover map's bias of the roof top and
    // read as open.
    let air_in_front = absolute - world_pos_rel * (min(0.3, dist * 0.5) / max(dist, 0.00001));
    // Sheltered only where the cover map actually covers the point: outside it weather_map_reach is 0 too,
    // and reading that as a roof gave every surface past the map the unblended slice -- stepped fog bands
    // that bent over the hills (owner, 2026-11-04).
    let sheltered = weather_map_coverage(air_in_front) >= 0.5 && weather_map_reach(air_in_front) < 0.5;
    let local = fog_local_lookup(uv, sqrt(clamp(dist / ray_far, 0.0, 1.0)), sheltered);
    let distant = textureSampleLevel(layer_fog_tex, froxel_samp, vec3<f32>(uv, 1.0), 0.0);
    return fog_legacy_closure(rgb, inscat, amount, local, distant, surface_open);
}
// The layered fog volume stores, per depth slice, the fog accumulated to that slice's END, and its
// slices are metres long near the camera. Blending (and dithering) toward the slice that contains a
// surface reads fog from BEHIND it: under a roof that is the outdoor air beyond the wall and above
// the roof, which drew a grainy haze inside barns and houses that streaked as the camera moved
// (owner, 2026-11-04). A sheltered surface (rain cannot reach it) therefore takes the last whole
// slice that ends in front of it, unblended; open surfaces keep the blend and the dither.
fn fog_local_lookup(uv: vec2<f32>, w: f32, sheltered: bool) -> vec4<f32> {
    if (!sheltered) {
        return textureSampleLevel(layer_fog_tex, froxel_samp, vec3<f32>(uv, clamp(w + fog_slice_dither(uv), 0.0, 1.0)), 0.0);
    }
    let slices = f32(textureDimensions(layer_fog_tex).z);
    let slice = floor(w * slices - 0.5);
    if (slice < 0.0) { return vec4<f32>(0.0, 0.0, 0.0, 1.0); }
    return textureSampleLevel(layer_fog_tex, froxel_samp, vec3<f32>(uv, (slice + 0.5) / slices), 0.0);
}
// (OP, FOG-DITHER; WGR_FOG_DITHER=1, off until the owner has seen it) the layered fog volume has 32
// depth slices, and where its density turns sharply (the layer's top) the linear blend between
// slices kinks at each one: seen from cloud height every slice is a horizontal band across the fog
// and the clouds behind it (owner's screenshot). Half a slice of per-pixel jitter on the lookup turns
// the bands into grain the temporal resolve averages away. One hash.
fn fog_slice_dither(uv: vec2<f32>) -> f32 {
#ifdef FOG_DITHER
    let h = fract(sin(dot(floor(uv * vec2<f32>(4096.0, 2304.0)), vec2<f32>(12.9898, 78.233))) * 43758.5453);
    return (h - 0.5) / 32.0;
#else
    return 0.0;
#endif
}
// Whole world: ONLY the layered (ground/valley) fog in front of a surface, without the classic
// distance ramp -- that ramp is pinned to the island's fog range and would erase terrain 20+ km out.
fn apply_layered_fog(rgb: vec3<f32>, world_pos_rel: vec3<f32>) -> vec3<f32> {
    if (!fog_camera_matches(layer_fog_packet, frame.view, frame.proj, frame.cam_pos.xyz)) { return rgb; }
    let dist = length(world_pos_rel);
    let clip = frame.proj * frame.view * vec4<f32>(world_pos_rel, 1.0);
    let uv = (clip.xy / clip.w) * vec2<f32>(0.5, -0.5) + vec2<f32>(0.5, 0.5);
    let ray_far = fog_ray_far(layer_fog_packet.control.y, frame.cam_pos.y, world_pos_rel.y / max(dist, 0.00001),
                              layer_fog_packet.camera.w, layer_fog_packet.control.w);
    let local = textureSampleLevel(layer_fog_tex, froxel_samp,
        vec3<f32>(uv, clamp(sqrt(clamp(dist / ray_far, 0.0, 1.0)) + fog_slice_dither(uv), 0.0, 1.0)), 0.0);
    return fog_transport(rgb, local);
}
fn apply_fog(rgb: vec3<f32>, world_pos_rel: vec3<f32>) -> vec3<f32> {
    return apply_fog_receiver(rgb, world_pos_rel, true);
}
// Only the native terrain pass calls this: canopy rain shelter at its endpoint
// must not discard outdoor air already certified along the main-camera ray.
// Actual roof/underground samples remain absent from the encoded volume.
fn apply_fog_terrain(rgb: vec3<f32>, world_pos_rel: vec3<f32>) -> vec3<f32> {
    return apply_fog_receiver(rgb, world_pos_rel, true);
}


// Occlusion [0,1] of the sun by terrain at world position (xz, y): 0 = lit, 1 =
// fully in terrain shadow. Zero when the feature is off or the point is off the map
// or above the shadow ceiling. Shared by the terrain and lit-mesh fragment shaders.
// Fraction of direct sunlight reaching a world position through the clouds: 1 = full sun,
// 0 = fully shadowed. CLD-020.
//
// Returns 1 (fully lit) when disabled OR outside the map. That direction is deliberate and worth
// stating: absence of data must never invent shadow, because a dark band at the map's edge would
// track the camera and read as a rendering fault rather than as weather.
// CLD-021. Outside the map the lookup returns fully lit, which is the correct thing to say when
// there is no data: absence of data must never invent shadow, because a dark band at the map's
// edge would track the camera and read as a rendering fault rather than as weather.
//
// It was still a rendering fault, just the other way up. Stepping from "shadowed" to "fully lit"
// in one texel drew a dead-straight line across the landscape at the boundary, with everything
// past it in full sun, and the line moved with the camera. So the shadow now EASES to fully lit
// over the last CLOUD_SHADOW_EDGE_FADE of the map's half-extent. The direction above is preserved
// exactly -- the fade only ever mixes TOWARD 1.0, so it cannot darken a point the map says is lit
// and cannot produce the dark ring the hard return is there to prevent.
//
// Second line of defence, not the fix: Sky::select_cloud_shadow_span sizes the map to the
// camera's draw distance so the boundary normally sits past the far plane where nothing is drawn.
// This keeps the failure graceful when it cannot -- past the 16 km span cap, or on a camera whose
// fog range the engine never filled in.
const CLOUD_SHADOW_EDGE_FADE: f32 = 0.85;

fn cloud_sun_shadow(world_xz: vec2<f32>) -> f32 {
    // Cloud strength is baked into red by cs_cloud_shadow. Green is independent
    // smoke extinction and must still be sampled when cloud shadows are off.
    let uv = (world_xz - terrain_shadow_map.cloud_shadow.xy) * terrain_shadow_map.cloud_shadow.z;
    if (uv.x < 0.0 || uv.x > 1.0 || uv.y < 0.0 || uv.y > 1.0) {
        return 1.0;
    }
    // .r cloud x .g smoke: two independent occluders sharing one map.
    let t = textureSampleLevel(cloud_shadow_tex, terrain_shadow_samp, uv, 0.0);
    let shadow = clamp(t.r * t.g, 0.0, 1.0);
    // Chebyshev distance from the map's centre, normalised: 0 in the middle, 1 on the boundary.
    // Chebyshev and not Euclidean because the map is a SQUARE -- a radial fade would still leave a
    // hard step along the four sides beyond the inscribed circle.
    let edge = max(abs(uv.x - 0.5), abs(uv.y - 0.5)) * 2.0;
    let keep = 1.0 - smoothstep(CLOUD_SHADOW_EDGE_FADE, 1.0, edge);
    return mix(1.0, shadow, keep);
}

fn terrain_sun_shadow(world_xz: vec2<f32>, world_y: f32) -> f32 {
    if (terrain_shadow_map.enabled < 0.5) {
        return 0.0;
    }
    let uv = (world_xz - terrain_shadow_map.origin) * terrain_shadow_map.inv_span
             + terrain_shadow_map.half_texel;
    if (uv.x < 0.0 || uv.x > 1.0 || uv.y < 0.0 || uv.y > 1.0) {
        return 0.0;
    }
    let sm = textureSampleLevel(terrain_shadow_mask, terrain_shadow_samp, uv, 0.0);
    let lit = smoothstep(sm.r - sm.g, sm.r + sm.g + 1e-3, world_y);
    return clamp(sm.b * (1.0 - lit), 0.0, 1.0);
}

// Cosine-weighted fraction of sky a terrain column can see [0,1] (1 = open sky). Position-only
// (evaluated at the terrain surface); the AMBIENT-occlusion analogue of terrain_sun_shadow, which
// occludes the DIRECT sun. Returns 1 (full sky) off-map or before a heightmap loads so absence of
// data never darkens. Reuses the terrain-shadow mapping/sampler (no half-texel offset: the coarse,
// smooth mask relies on the clamping sampler at the edges).
fn terrain_sky_visibility(world_xz: vec2<f32>) -> f32 {
    if (terrain_shadow_map.enabled < 0.5) {
        return 1.0;
    }
    let uv = (world_xz - terrain_shadow_map.origin) * terrain_shadow_map.inv_span;
    if (uv.x < 0.0 || uv.x > 1.0 || uv.y < 0.0 || uv.y > 1.0) {
        return 1.0;
    }
    return textureSampleLevel(terrain_skyvis_mask, terrain_shadow_samp, uv, 0.0).r;
}

// Ambient-occlusion multiplier for the sky ambient term at a terrain column: blends from 1 (no AO)
// toward the sky-view factor by sky_vis_strength, then floors it so occluded ground never goes fully
// black. strength = 0 -> returns 1 (feature off). Multiply the sky ambient term by this.
fn sky_vis_ao(world_xz: vec2<f32>) -> f32 {
    let v = clamp(terrain_sky_visibility(world_xz), 0.0, 1.0);
    // Occlusion, contrast-shaped so the near-1 V of smooth heightfields still darkens visibly:
    // contrast = 1 -> occ = 1 - V (linear); contrast > 1 -> pow(V, contrast) < V -> deeper occ.
    let occ = 1.0 - pow(v, terrain_shadow_map.sky_vis_contrast);
    let ao = 1.0 - terrain_shadow_map.sky_vis_strength * occ;
    return max(ao, terrain_shadow_map.sky_vis_floor);
}

// Canopy sky occlusion at a WORLD-ABSOLUTE point [0,1], 1 = open. The terrain sky-visibility
// texture carries the canopy top (G, absolute m) and coverage (B) of every canopy-classed object the
// engine has drawn (EngineWgpu canopy map; trees, bushes, forests -- any world). A point below the
// local canopy top loses sky light in proportion to coverage and depth: crown tops stay lit, crown
// interiors, trunks and the floor under a forest go dark, as they do under a real canopy.
const CANOPY_DEPTH_START: f32 = 0.5;
const CANOPY_DEPTH_FULL: f32 = 6.0;
const CANOPY_STRENGTH: f32 = 0.85;
fn canopy_sky_ao(world_abs: vec3<f32>) -> f32 {
#ifdef GROVE_CANOPY_GI
    return canopy_sky_ao_w(world_abs, CANOPY_GI_STRENGTH);
#else
    return canopy_sky_ao_w(world_abs, 0.0);
#endif
}
// canopy_sky_ao for shade(): leaves take WGR_GROVE_CANOPY_GI_LEAF of the near closed-canopy term, everything
// else WGR_GROVE_CANOPY_GI. Without GROVE_CANOPY_GI both are canopy_sky_ao exactly.
fn canopy_sky_ao_receiver(world_abs: vec3<f32>, leaf: bool) -> f32 {
#ifdef GROVE_CANOPY_GI
    return canopy_sky_ao_w(world_abs, select(CANOPY_GI_STRENGTH, CANOPY_GI_LEAF_STRENGTH, leaf));
#else
    return canopy_sky_ao_w(world_abs, 0.0);
#endif
}
// `dense_w`: strength of the near-camera occlusion under a closed canopy (GROVE_CANOPY_GI below; 0 = the
// old term exactly). shade() passes a smaller one for leaves (WGR_GROVE_CANOPY_GI_LEAF).
fn canopy_sky_ao_w(world_abs: vec3<f32>, dense_w: f32) -> f32 {
    if (terrain_shadow_map.enabled < 0.5) {
        return 1.0;
    }
    let uv = (world_abs.xz - terrain_shadow_map.origin) * terrain_shadow_map.inv_span;
    if (uv.x < 0.0 || uv.x > 1.0 || uv.y < 0.0 || uv.y > 1.0) {
        return 1.0;
    }
    let c = textureSampleLevel(terrain_skyvis_mask, terrain_shadow_samp, uv, 0.0);
    // Alpha is the coverage blurred over two cells (terrain/mod.rs canopy_cover_blurred): how much
    // of the sky the crowns around a point hide. The raw cell coverage (b) darkened the whole
    // crown footprint behind a one-cell edge -- dark squares under tree clumps at a low sun.
    if (c.a <= 0.002) {
        return 1.0;
    }
    let occ = clamp(c.a, 0.0, 1.0) * smoothstep(CANOPY_DEPTH_START, CANOPY_DEPTH_FULL, c.g - world_abs.y);
    // Near the camera the geometry-based terms (sky-visibility maps, GTAO) resolve the real crown;
    // a 6.25 m canopy cell there blacked out the shaded side of a bush beside a lone tree with a
    // straight cell edge (OFP Everon 4979/4057). Hand over the same way canopy_sun_shadow does.
    let fade = smoothstep(25.0, 90.0, length(world_abs - frame.cam_pos.xyz));
    // GROVE-LOOK2 round 5 (WGR_GROVE_CANOPY_GI, percent, default on): under a CLOSED canopy the near-camera
    // half stays too. The fade above exists for the lone tree beside the camera (a 6 m cell drew a hard
    // square); inside a forest the blurred coverage is high everywhere, so there is no edge to draw, and
    // without it every trunk, fern and the floor within 25 m took the open sky (and the probe GI, which
    // shade() now scales by this too). Only where the blurred coverage says "forest", so a lone tree,
    // a hedge and the open field keep exactly the old term.
    let dense = smoothstep(CANOPY_GI_DENSE_LO, CANOPY_GI_DENSE_HI, c.a);
    return 1.0 - occ * max(CANOPY_STRENGTH * fade, dense_w * dense);
}
#ifdef FAR_FOREST_CANOPY_AO
// FAR-FOREST-CANOPY-AO (WGR_FAR_FOREST_CANOPY_AO=1, default off; apply_fog_receiver, so terrain, Grove crowns
// and the voxel far forest alike): past FF_CAO_NEAR..FF_CAO_FAR m, a surface BELOW the local canopy top loses
// light by the canopy's blurred coverage and its depth under the top -- the forest floor and the crown gaps go
// dark, the crown tops do not. SmartImposter (MIT, SamG-Coder) gets that floor from traced sun shadow plus 600 m
// AO rays (main.rgen); at these ranges our cascades and GTAO are gone, and canopy_sky_ao fades only the sky
// term. Their R1/R2 canopy p10 is ~0.11 against our 0.18-0.22. Uses the canopy grid (G = top, A = coverage).
const FF_CAO_NEAR: f32 = 110.0;
const FF_CAO_FAR: f32 = 170.0;
const FF_CAO_STRENGTH: f32 = 0.7;
fn far_canopy_ao(world_abs: vec3<f32>, dist: f32) -> f32 {
    let w = smoothstep(FF_CAO_NEAR, FF_CAO_FAR, dist);
    if (w <= 0.0 || terrain_shadow_map.enabled < 0.5) {
        return 1.0;
    }
    let uv = (world_abs.xz - terrain_shadow_map.origin) * terrain_shadow_map.inv_span;
    if (uv.x < 0.0 || uv.x > 1.0 || uv.y < 0.0 || uv.y > 1.0) {
        return 1.0;
    }
    let c = textureSampleLevel(terrain_skyvis_mask, terrain_shadow_samp, uv, 0.0);
    if (c.a <= 0.002) {
        return 1.0;
    }
    let occ = clamp(c.a, 0.0, 1.0) * smoothstep(1.0, 8.0, c.g - world_abs.y);
    return 1.0 - FF_CAO_STRENGTH * occ * w;
}
#endif
const CANOPY_GI_DENSE_LO: f32 = 0.45;
const CANOPY_GI_DENSE_HI: f32 = 0.8;
#ifdef GROVE_CANOPY_GI
const CANOPY_GI_STRENGTH: f32 = f32(#{GROVE_CANOPY_GI}) * 0.01;
const CANOPY_GI_LEAF_STRENGTH: f32 = f32(#{GROVE_CANOPY_GI_LEAF}) * 0.01;
#endif

// GROVE-LOOK2 round 4: the near-camera half of canopy_sky_ao -- the occlusion that canopy_sky_ao fades out
// inside 25-90 m of the camera (where a 6 m cell beside a lone tree drew a hard square). The product of the
// two is the full canopy sky occlusion at every distance. Used only for Grove bark (shade() grove_light 3):
// a trunk under a closed forest canopy took the open-sky ambient from every side and read pale and evenly
// lit (lighting-only view: trunks as bright as the sunlit crown tops). 1 = open.
fn canopy_sky_ao_near(world_abs: vec3<f32>) -> f32 {
    if (terrain_shadow_map.enabled < 0.5) {
        return 1.0;
    }
    let uv = (world_abs.xz - terrain_shadow_map.origin) * terrain_shadow_map.inv_span;
    if (uv.x < 0.0 || uv.x > 1.0 || uv.y < 0.0 || uv.y > 1.0) {
        return 1.0;
    }
    let c = textureSampleLevel(terrain_skyvis_mask, terrain_shadow_samp, uv, 0.0);
    if (c.a <= 0.002) {
        return 1.0;
    }
    let occ = clamp(c.a, 0.0, 1.0) * smoothstep(CANOPY_DEPTH_START, CANOPY_DEPTH_FULL, c.g - world_abs.y);
    let fade = smoothstep(25.0, 90.0, length(world_abs - frame.cam_pos.xyz));
    return 1.0 - CANOPY_STRENGTH * occ * (1.0 - fade);
}

// GROVE-LOOK2: light coming DOWN through the canopy at a world-absolute point [0,1] of the sun it started
// as: the canopy coverage around the point times exp(-k x the canopy depth above it). A leaf at the crown
// top keeps most, a trunk 15 m under it a few per cent. 0 where no canopy was drawn (open ground, lone
// objects outside the map) or the map is off. The callers gate it by terrain and cloud shadow.
const GROVE_CANOPY_K: f32 = 0.12;
fn canopy_downwelling(world_abs: vec3<f32>) -> f32 {
    if (terrain_shadow_map.enabled < 0.5) {
        return 0.0;
    }
    let uv = (world_abs.xz - terrain_shadow_map.origin) * terrain_shadow_map.inv_span;
    if (uv.x < 0.0 || uv.x > 1.0 || uv.y < 0.0 || uv.y > 1.0) {
        return 0.0;
    }
    let c = textureSampleLevel(terrain_skyvis_mask, terrain_shadow_samp, uv, 0.0);
    if (c.a <= 0.002) {
        return 0.0;
    }
    return clamp(c.a, 0.0, 1.0) * exp(-GROVE_CANOPY_K * max(c.g - world_abs.y, 0.0));
}

// Canopy SUN shadow at a world-absolute point [0,1], 1 = fully shadowed. Marches up the sun ray
// through the same canopy height field: if the canopy at the ray's footprint rises above the ray,
// the point is under foliage that the sun must pass through. The cascades cannot resolve this past a
// few hundred metres (a texel is wider than a crown there), which is why a distant forest otherwise
// takes full sun on every trunk and lower bough. Partial (CANOPY_SUN_OPACITY): foliage transmits
// some light, and the cascades still draw the sharp near shadow on top through the caller's max().
const CANOPY_SUN_OPACITY: f32 = 0.7;

// FOREST-SHADOW-BAND (WGR_FOREST_SHADOW_BAND = percent, default 85; 0 = the old term exactly): under a closed
// canopy the cascades resolve the crowns only in their nearest tier. Every farther tier casts the Grove crowns
// through a coarser cluster cut (GROVE-CASCADE: 4 px x 3^c of eye-measured error), which thins the leaves to
// almost nothing, while the trunks keep casting -- so past the first split the forest floor lay in full sun
// between trunk stripes: a lit "clearing" ahead that receded as the camera flew toward it. Past that split
// (WGR_FOREST_SHADOW_TIER, default 0) the floor and everything low under a dense canopy take the crowns'
// average shade instead, faded in over the same 15 % band the cascades blend in, so nothing pops: 1 - (1 -
// cover)^(1 / sin sun) at most FOREST_SHADOW_OPACITY (the share the crowns shade grows as the sun sinks --
// WW-CANOPY-SUN's curve and strength, so OFP and Whole World agree). Combined with the cascades by max(),
// so whatever the far tiers do resolve still shows. 0 inside the tier, 1 past its end. Shadows off -> 0.
#ifdef FOREST_SHADOW_BAND
const FOREST_SHADOW_OPACITY: f32 = f32(#{FOREST_SHADOW_BAND}) * 0.01;
const FOREST_SHADOW_TIER: i32 = i32(#{FOREST_SHADOW_TIER});
const FOREST_SHADOW_NEAR: f32 = f32(#{FOREST_SHADOW_NEAR});
#endif
fn forest_shadow_handover(world_rel: vec3<f32>) -> f32 {
#ifdef FOREST_SHADOW_BAND
    let n = i32(frame.shadow.ctl.x);
    if (n <= 0) {
        return 0.0;
    }
    let t = clamp(FOREST_SHADOW_TIER, 0, n - 1);
    // the tier's own select metric (shadow.wgsl shadow_strength_lod): omni tiers by 3D distance, the
    // frustum tiers by eye depth
    let metric = select(dot(world_rel, frame.shadow.cam_fwd.xyz), length(world_rel), t < i32(frame.shadow.ctl.y));
    var prev = 0.0;
    if (t > 0) {
        prev = frame.shadow.splits[t - 1];
    }
    let end = frame.shadow.splits[t];
    let band = max((end - prev) * 0.15, 0.001);
    // Measured 2026-12-03 (Everon 2727/4427, hour 12): the first tier itself thins the crowns too -- its cut is
    // 4 px of EYE-measured error -- and the lit floor began ~25 m out, inside tier 0. So the stand-in also comes
    // in by distance, over WGR_FOREST_SHADOW_NEAR .. 2x that (default 12..24 m), whichever is nearer.
    let by_dist = smoothstep(FOREST_SHADOW_NEAR, 2.0 * FOREST_SHADOW_NEAR, length(world_rel));
    return max(smoothstep(end - band, end, metric), by_dist);
#else
    return 0.0;
#endif
}
// The share of the forest floor the crowns shade [0,1] for a canopy cover share `cover` at a sun height given
// as sin(elevation): 1 - (1 - cover)^(1 / sin e), the WW-CANOPY-SUN curve. CANOPY-GO (WGR_FOREST_SHADOW_GO =
// crown height over crown width in percent, default off): the same law for crowns that are not balls
// (canopy_go.wgsl); 100 gives this curve again, 200 shades more of the floor under tall crowns at a low sun.
fn forest_floor_shade(cover: f32, sun_sin: f32) -> f32 {
    let c = clamp(cover, 0.0, 0.999);
#ifdef FOREST_SHADOW_GO
    return go_floor_shade(c, f32(#{FOREST_SHADOW_GO}) * 0.01, sun_sin);
#else
    return 1.0 - pow(1.0 - c, 1.0 / max(sun_sin, 0.15));
#endif
}
// The stand-in's sun occlusion [0,1] for a canopy cover share `cover` (FOREST-SHADOW-BAND; 0 when off).
fn forest_shadow_standin(cover: f32, sun_sin: f32) -> f32 {
#ifdef FOREST_SHADOW_BAND
    return FOREST_SHADOW_OPACITY * forest_floor_shade(cover, sun_sin);
#else
    return 0.0;
#endif
}

fn canopy_sun_shadow(world_abs: vec3<f32>) -> f32 {
    if (terrain_shadow_map.enabled < 0.5) {
        return 0.0;
    }
    let l = -frame.sun_dir_world.xyz;
    if (l.y < 0.05) {
        return 0.0;
    }
    // Near the camera the cascades draw the real crown shadow; a 6 m canopy cell drawn there is a
    // hard square on the ground beside a lone tree. Fade in where the cascades stop resolving crowns.
    // (PERF, 2026-10-14) Decided first: inside 60 m the four map taps below were multiplied by 0.
    let rel = world_abs - frame.cam_pos.xyz;
    let fade = smoothstep(60.0, 160.0, length(rel));
    // FOREST-SHADOW-BAND: past the first cascade, under a DENSE canopy (the blurred coverage that also says
    // "forest" to canopy_sky_ao, so a lone tree, a hedge or the open field keep the term above exactly) and
    // well below its top (the floor, ferns, bushes, trunks -- not the crowns, whose own shading is the crown AO's).
    var near_w = 0.0;
#ifdef FOREST_SHADOW_BAND
    let hand = forest_shadow_handover(rel);
    if (hand > 0.0) {
        let uv0 = (world_abs.xz - terrain_shadow_map.origin) * terrain_shadow_map.inv_span;
        if (uv0.x >= 0.0 && uv0.x <= 1.0 && uv0.y >= 0.0 && uv0.y <= 1.0) {
            let c0 = textureSampleLevel(terrain_skyvis_mask, terrain_shadow_samp, uv0, 0.0);
            near_w = hand * smoothstep(CANOPY_GI_DENSE_LO, CANOPY_GI_DENSE_HI, c0.a)
                   * smoothstep(4.0, 8.0, c0.g - world_abs.y);
        }
    }
#endif
    if (fade <= 0.0 && near_w <= 0.0) {
        return 0.0;
    }
    var shade = 0.0;
    // From 6 m up the ray: a tree's OWN cell would otherwise shadow its whole crown below the top
    // (self-shading is the crown AO's and n.l's job); the neighbours' canopy is what this adds.
    for (var k = 2; k <= 5; k++) {
        let p = world_abs + l * (f32(k) * 3.0 / l.y);
        let uv = (p.xz - terrain_shadow_map.origin) * terrain_shadow_map.inv_span;
        if (uv.x < 0.0 || uv.x > 1.0 || uv.y < 0.0 || uv.y > 1.0) {
            continue;
        }
        let c = textureSampleLevel(terrain_skyvis_mask, terrain_shadow_samp, uv, 0.0);
        shade = max(shade, clamp(c.b, 0.0, 1.0) * smoothstep(0.0, 2.0, c.g - p.y));
    }
    let far_s = CANOPY_SUN_OPACITY * shade * fade;
    // the marched cover says whether the sun ray really passes under the canopy (a forest edge lit from the
    // open side stays lit); the stand-in turns it into the crowns' mean shade at this sun height
    return max(far_s, forest_shadow_standin(shade, l.y) * near_w);
}

// Screen-space AO multiplier at this fragment [0,1], 1 = unoccluded. Returns 1 when the pass did
// not run: the AO texture RETAINS its last contents when GTAO is disabled or skipped, so an
// ungated read would shade the world with a frozen AO buffer — a failure that looks like a
// lighting bug rather than a missing pass. Multiply into the AMBIENT term only (plan §6): AO on
// direct sun is the classic over-darkening artifact, and direct occlusion is the shadow maps' job.
// SSS-BEND-001: the screen-space sun OCCLUSION at this fragment (0 = lit), for the receivers
// that opt in (grass, terrain). 0 when the feature is off. Combined with the cascade shadow by
// max(), like the other binary occluders.
fn sss_bend_occ(frag_coord: vec2<f32>) -> f32 {
#ifdef SSS_BEND
    let dims = vec2<i32>(textureDimensions(sss_tex));
    let q = clamp(vec2<i32>(frag_coord), vec2<i32>(0), dims - vec2<i32>(1));
    return 1.0 - clamp(textureLoad(sss_tex, q, 0).r, 0.0, 1.0);
#else
    return 0.0;
#endif
}

// SSS-ALL (gfx3d/sss_bend.rs): the screen-space sun occlusion for every OTHER surface (walls,
// vehicles, soldiers, props, trees, leaves), the mask's .g; 0 when WGR_SSS_ALL=0 or the mask is
// off. `world_pos_rel` is camera-relative. The mask stores the depth it was computed for (.b =
// sqrt(z / max_z)); a fragment that is not that surface -- glass, an MSAA edge sample, the
// background of a silhouette pixel -- ignores it (same tolerance as ssgi_irradiance), which is the
// halo guard on the receiving side. `leaf` (any vegetation) takes the reduced strength (WGR_SSS_ALL_LEAF).
fn sss_all_occ(frag_coord: vec2<f32>, world_pos_rel: vec3<f32>, leaf: bool) -> f32 {
#ifdef SSS_ALL
    // The mask is built off GTAO's depth chain for the GTAO camera only: any other camera (a
    // reflection, a probe capture) or a frame without the chain reads nothing.
    if (frame.gtao.x < 0.5) {
        return 0.0;
    }
    let dims = vec2<i32>(textureDimensions(sss_tex));
    let q = clamp(vec2<i32>(frag_coord), vec2<i32>(0), dims - vec2<i32>(1));
    let m = textureLoad(sss_tex, q, 0);
    let vz = abs((frame.view * vec4<f32>(world_pos_rel, 0.0)).z);
    let mz = m.b * m.b * f32(#{SSS_ALL_MAX_Z});
    let tol = 0.05 * vz + 0.1;
    let same = 1.0 - smoothstep(tol, 2.0 * tol, abs(mz - vz));
    // Vegetation: reduced, and only near (a crown is a depth soup the occluder window reads as solid).
    let strength = select(1.0, f32(#{SSS_ALL_LEAF}) * 0.01 * (1.0 - smoothstep(6.0, 16.0, vz)), leaf);
    return (1.0 - clamp(m.g, 0.0, 1.0)) * same * strength;
#else
    return 0.0;
#endif
}

// HW-RT authoritative sun shadow (gfx3d/rt_shadow.rs, WGR_RT_SHADOW=1 at launch on an RT adapter; the
// define exists nowhere else, so every other build compiles none of this). The RT pass writes into the
// SSS mask's .a: high nibble = 15 - authority (0..15), low nibble = the ray-traced visibility incl. the
// terrain patch and skinned soldiers (0..15); the screen pass writes 1.0 (= authority 0, visible).
// Within the authority the traced answer REPLACES the cascade term (sharp, no bias, no acne), blending
// back to the cascade by the RT range's edge.
#ifdef RT_SHADOW
fn rt_auth_decode(frag_coord: vec2<f32>) -> vec2<f32> {
    if (frame.gtao.x < 0.5) {
        return vec2<f32>(0.0, 1.0);
    }
    let dims = vec2<i32>(textureDimensions(sss_tex));
    let q = clamp(vec2<i32>(frag_coord), vec2<i32>(0), dims - vec2<i32>(1));
    let a8 = u32(round(clamp(textureLoad(sss_tex, q, 0).a, 0.0, 1.0) * 255.0));
    return vec2<f32>(f32(15u - (a8 >> 4u)) / 15.0, f32(a8 & 15u) / 15.0);
}

// Objects: the cascade (+ screen-space contact) occlusion `occ`, replaced by the ray-traced occlusion
// within the authority. Same receiver-depth guard as sss_all_occ (glass, MSAA edges, silhouettes).
fn rt_auth_object(frag_coord: vec2<f32>, world_pos_rel: vec3<f32>, occ: f32) -> f32 {
    let wv = rt_auth_decode(frag_coord);
    if (wv.x <= 0.0) {
        return occ;
    }
    let dims = vec2<i32>(textureDimensions(sss_tex));
    let q = clamp(vec2<i32>(frag_coord), vec2<i32>(0), dims - vec2<i32>(1));
    let m = textureLoad(sss_tex, q, 0);
    let vz = abs((frame.view * vec4<f32>(world_pos_rel, 0.0)).z);
    let mz = m.b * m.b * f32(#{SSS_ALL_MAX_Z});
    let tol = 0.05 * vz + 0.1;
    let same = 1.0 - smoothstep(tol, 2.0 * tol, abs(mz - vz));
    // .g = min(screen-space contact, traced): the contact of what the TLAS lacks (weapons, grass) stays.
    return mix(occ, 1.0 - clamp(m.g, 0.0, 1.0), wv.x * same);
}

// Terrain: the cascade occlusion replaced by the traced one (the low nibble: objects, soldiers --
// never the screen march, which shadows the relief itself).
fn rt_auth_terrain(frag_coord: vec2<f32>, occ: f32) -> f32 {
    let wv = rt_auth_decode(frag_coord);
    return mix(occ, 1.0 - wv.y, wv.x);
}
#endif

fn gtao_ao(frag_coord: vec2<f32>) -> f32 {
    if (frame.gtao.x < 0.5) {
        return 1.0;
    }
    let px = vec2<i32>(frag_coord);
    let dims = vec2<i32>(textureDimensions(gtao_tex));
    let q = clamp(px, vec2<i32>(0), dims - vec2<i32>(1));
    return clamp(textureLoad(gtao_tex, q, 0).a, 0.0, 1.0);
}

// The bent normal in WORLD space, or `fallback` (the geometric normal) when GTAO is off or the
// feature is disabled. This is the Stage-2 payload: sampling sky irradiance along the direction
// light actually arrives from, rather than along the surface normal, is what gives a shaded
// surface near an occluder some form instead of a flat wash.
//
// GTAO works in VIEW space, so rotate back. frame.view has its translation zeroed and is
// otherwise a rotation, so its inverse is its transpose — which `v * M` computes in WGSL
// (row-vector convention), avoiding an explicit inverse.
//
// frame.gtao.z gates it separately from gtao.x: the AO term is worth having on its own, and the
// directional ambient is the part most likely to need backing out if it looks wrong.
fn gtao_bent_normal_world(frag_coord: vec2<f32>, fallback: vec3<f32>) -> vec3<f32> {
    if (frame.gtao.x < 0.5 || frame.gtao.z < 0.5) {
        return fallback;
    }
    let px = vec2<i32>(frag_coord);
    let dims = vec2<i32>(textureDimensions(gtao_tex));
    let q = clamp(px, vec2<i32>(0), dims - vec2<i32>(1));
    let bent_view = textureLoad(gtao_tex, q, 0).xyz;
    if (dot(bent_view, bent_view) < 1e-6) {
        return fallback;
    }
    let bent_world = (vec4<f32>(normalize(bent_view), 0.0) * frame.view).xyz;
    return normalize(bent_world);
}

// Raw GTAO debug view mode: 0 = off, 1 = AO as greyscale, 2 = bent normal as RGB. Shipped WITH
// the effect, not after it: judging AO through a full lighting pipeline — sun, SH ambient, fog,
// tonemap — is much harder than looking at the buffer itself.
//
// Mode 2 exists because mode 1 shows only the scalar term, so the bent normal was invisible to
// inspection: toggling directional ambient changed nothing in the debug view and everything in
// the lit one, which is a confusing way to evaluate a feature.
fn gtao_debug_mode() -> f32 {
    return frame.gtao.y;
}

fn gtao_debug_on() -> f32 {
    return select(0.0, 1.0, frame.gtao.y > 0.5);
}

// What the debug view should draw at this pixel: greyscale AO, or the bent normal mapped from
// [-1,1] to [0,1] so directions read as colour.
fn gtao_debug_colour(frag_coord: vec2<f32>, fallback_n: vec3<f32>) -> vec3<f32> {
    if (frame.gtao.y > 1.5) {
        return gtao_bent_normal_world(frag_coord, fallback_n) * 0.5 + vec3<f32>(0.5);
    }
    return vec3<f32>(gtao_ao(frag_coord));
}

// Per-direction unoccluded fraction at a WORLD-ABSOLUTE point, for sky-map layer `i`.
// 1 = that direction's sky is visible from here, 0 = fully blocked. Returns 1 outside the map,
// because absence of data must never darken.
//
// Why a KERNEL and not a single tap: a hard "is anything above me" test gives black rooms and a
// razor edge at the doorway. Taking the fraction of taps over a small world-space disc makes the
// transition grade — under the middle of a roof every tap is blocked, at its lip some are not —
// and the kernel radius is roughly "how far light appears to reach in past an opening".
//
// The comparison sampler does the depth test: LessEqual returns 1 when the receiver's (biased)
// depth is at or in front of the stored occluder, i.e. nothing lies between it and the sky along
// this direction. The bias stops a surface that is its own highest geometry — open ground, a
// crate in the street — from shadowing itself.
fn interior_sky_reach_dir(world_abs: vec3<f32>, n: vec3<f32>, i: i32) -> f32 {
    // Orthographic: w is 1, so clip IS NDC.
    let clip = frame.skyvis_vp[i] * vec4<f32>(world_abs, 1.0);
    let uv = vec2<f32>(clip.x * 0.5 + 0.5, -clip.y * 0.5 + 0.5);
    if (clip.z < 0.0 || clip.z > 1.0) {
        return 1.0;
    }
    // SLOPE-SCALED bias. A fixed bias is only correct when the map looks straight at the surface;
    // for a TILTED direction meeting a wall at a grazing angle, one texel spans far more depth
    // than it does head-on, and a head-on bias leaves that wall shadowing itself in hard stripes.
    // Scaling by 1/cos of the angle between the surface and the sampled direction tracks exactly
    // that stretch. Clamped so a surface nearly edge-on to the direction cannot demand an
    // unbounded bias and start leaking light through itself.
    let ndotd = max(dot(n, frame.skyvis_dir[i].xyz), 0.15);
    let ref_d = clip.z - frame.skyvisb.y / ndotd;
    let k = frame.skyvisb.x;
    // TWO rings, not one. A single ring of 4 taps gives a direction only 6 possible values, and
    // at a kernel wide enough to soften a doorway (16 texels here) those 6 levels read as hard
    // stepped patches across a ceiling rather than a gradient — measured in a real building, and
    // the reason this pattern is not just "centre plus a cross". The inner ring is rotated 45 deg
    // against the outer so the taps do not line up along the same axes.
    var sum = textureSampleCompareLevel(interior_sky_map, shadow_samp, uv, i, ref_d) * 2.0;
    var offs = array<vec2<f32>, 8>(
        // outer ring
        vec2<f32>(1.0, 0.0), vec2<f32>(-1.0, 0.0),
        vec2<f32>(0.0, 1.0), vec2<f32>(0.0, -1.0),
        // inner ring, rotated 45 deg, at ~half the radius
        vec2<f32>(0.38, 0.38), vec2<f32>(-0.38, 0.38),
        vec2<f32>(0.38, -0.38), vec2<f32>(-0.38, -0.38),
    );
    for (var t = 0; t < 8; t++) {
        let p = clamp(uv + offs[t] * k, vec2<f32>(0.0), vec2<f32>(1.0));
        sum += textureSampleCompareLevel(interior_sky_map, shadow_samp, p, i, ref_d);
    }
    let reach = sum / 10.0;
    // Fade out at the box border instead of ending in a hard line: the map moves with the camera,
    // so a discontinuity at its edge would sweep across the world as the player walks.
    let edge = min(min(uv.x, 1.0 - uv.x), min(uv.y, 1.0 - uv.y));
    return mix(1.0, reach, smoothstep(0.0, 0.05, edge));
}

// Cosine-weighted fraction of the whole sky DOME reaching this point [0,1]. The zenith dominates
// (it carries weight 1 against the tilted directions' cos 50 deg), which matches the diffuse
// response — but the tilted maps are what let light in through a window, because their rays
// arrive near-horizontally and a zenith map cannot see a vertical opening at any resolution.
fn interior_sky_reach_n(world_abs: vec3<f32>, n: vec3<f32>) -> f32 {
    if (frame.skyvis.x < 0.5) {
        return 1.0;
    }
    var num = 0.0;
    var den = 0.0;
    for (var i = 0; i < 5; i++) {
        let w = frame.skyvis_dir[i].w;
        num += interior_sky_reach_dir(world_abs, n, i) * w;
        den += w;
    }
    return num / max(den, 1e-4);
}

// Normal-free form for the DEBUG view, which draws the factor as a property of the point rather
// than of the surface. Straight up stands in for the normal so the slope-scaled bias has
// something sane to work with.
fn interior_sky_reach(world_abs: vec3<f32>) -> f32 {
    return interior_sky_reach_n(world_abs, vec3<f32>(0.0, 1.0, 0.0));
}

// Vertical rain admission is a different query from diffuse sky lighting. A
// canopy can block the zenith while all four tilted sky directions stay open;
// their cosine-weighted diffuse reach is then ~0.72, not proof of rain access.
// Reuse the existing zenith depth layer and its filtered geometry comparison.
// Artistic ambient strength/floor and tilted directions do not affect rain.
// The near map retains its legacy OPEN edge internally. The separate physical
// map below removes that feather before blending; absent active-map proof closes
// the query outside near coverage. This remains bounded rendered geometry.
// Coverage proof separate from the lighting map's OPEN fallback. Snow on a raised surface
// must not interpret a disabled/out-of-box map as proof that an interior floor is outdoors.
fn near_rain_coverage(world_abs: vec3<f32>) -> f32 {
    if (frame.skyvis.x < 0.5) { return 0.0; }
    let clip = frame.skyvis_vp[0] * vec4<f32>(world_abs, 1.0);
    if (clip.z < 0.0 || clip.z > 1.0) { return 0.0; }
    let uv = vec2<f32>(clip.x * 0.5 + 0.5, -clip.y * 0.5 + 0.5);
    let edge = min(min(uv.x, 1.0 - uv.x), min(uv.y, 1.0 - uv.y));
    return smoothstep(0.0, 0.05, edge);
}

// The far cascade is only selected outside the planned near footprint.
// A near map which is pending/overflowed must not fall back to coarser proof.
fn weather_far_selected(world_abs: vec3<f32>) -> bool {
    if (frame.weather_cover.w < 0.5 || !all(abs(world_abs) < vec3<f32>(1e20))) { return false; }
    let clip = frame.weather_vp * vec4<f32>(world_abs, 1.0);
    let uv = vec2<f32>(clip.x * 0.5 + 0.5, -clip.y * 0.5 + 0.5);
    let edge = min(min(uv.x, 1.0 - uv.x), min(uv.y, 1.0 - uv.y));
    return clip.z < 0.0 || clip.z > 1.0 || edge < frame.weather_cover.z;
}
fn weather_cascade_coverage(world_abs: vec3<f32>, outer: bool) -> f32 {
    var ctl = frame.weather_cover;
    var counts = frame.weather_gpu;
    var vp = frame.weather_vp;
    if (outer) { ctl = frame.weather_far_cover; counts = frame.weather_far_gpu; vp = frame.weather_far_vp; }
    if (ctl.x < 0.5 || !all(abs(world_abs) < vec3<f32>(1e20))) { return 0.0; }
    if (counts.w > 0u && (counts.x > counts.w || counts.y > counts.w || counts.z > 2u * counts.w)) {
        return 0.0; // actual retained output overflow cannot certify physical openness
    }
    let clip = vp * vec4<f32>(world_abs, 1.0);
    if (clip.z < 0.0 || clip.z > 1.0) { return 0.0; }
    let uv = vec2<f32>(clip.x * 0.5 + 0.5, -clip.y * 0.5 + 0.5);
    let edge = min(min(uv.x, 1.0 - uv.x), min(uv.y, 1.0 - uv.y));
    return select(0.0, 1.0, edge >= ctl.z);
}
fn weather_map_coverage(world_abs: vec3<f32>) -> f32 {
    return weather_cascade_coverage(world_abs, weather_far_selected(world_abs));
}
fn weather_map_reach(world_abs: vec3<f32>) -> f32 {
    if (weather_map_coverage(world_abs) < 0.5) { return 0.0; }
    let outer = weather_far_selected(world_abs);
    var vp = frame.weather_vp;
    var bias = frame.weather_cover.y;
    if (outer) { vp = frame.weather_far_vp; bias = frame.weather_far_cover.y; }
    let clip = vp * vec4<f32>(world_abs, 1.0);
    let uv = vec2<f32>(clip.x * 0.5 + 0.5, -clip.y * 0.5 + 0.5);
    if (outer) { return textureSampleCompareLevel(weather_far_depth_map, shadow_samp, uv, clip.z - bias); }
    return textureSampleCompareLevel(weather_depth_map, shadow_samp, uv, clip.z - bias);
}

fn interior_rain_coverage(world_abs: vec3<f32>) -> f32 {
    return max(near_rain_coverage(world_abs), weather_map_coverage(world_abs));
}

fn interior_rain_reach(world_abs: vec3<f32>) -> f32 {
    if (weather_map_coverage(world_abs) > 0.5) {
        let far_reach = weather_map_reach(world_abs);
        let near_coverage = near_rain_coverage(world_abs);
        if (near_coverage <= 0.0) { return far_reach; }
        // Remove artistic OPEN feather before blending the physical maps.
        let near_feather = interior_sky_reach_dir(world_abs, vec3<f32>(0.0, 1.0, 0.0), 0);
        let near_raw = clamp((near_feather - (1.0 - near_coverage)) / near_coverage, 0.0, 1.0);
        return mix(far_reach, near_raw, near_coverage);
    }
    if (frame.weather_cover.w > 0.5 && near_rain_coverage(world_abs) <= 0.0) {
        return 0.0; // active physical query with no submitted map proof
    }
    if (frame.skyvis.x < 0.5) {
        return 1.0;
    }
    return interior_sky_reach_dir(world_abs, vec3<f32>(0.0, 1.0, 0.0), 0);
}

// Snow asks whether this actual surface receives precipitation, not how diffuse
// light reaches a room. Never reuse the artistic metre-wide ambient kernel here:
// comparing its uphill taps with the centre depth makes an open inclined roof
// shadow itself. Predict the local receiver plane at each stored texel centre.
// The view is the actual orthographic producer matrix; no camera/FOV assumption.
fn snow_receiver_depth_gradient(vp: mat4x4<f32>, n: vec3<f32>) -> vec2<f32> {
    let rx = vec3<f32>(vp[0].x, vp[1].x, vp[2].x);
    let ry = vec3<f32>(vp[0].y, vp[1].y, vp[2].y);
    let rz = vec3<f32>(vp[0].z, vp[1].z, vp[2].z);
    let bx = rx / max(dot(rx, rx), 1e-20);
    let by = ry / max(dot(ry, ry), 1e-20);
    let bz = rz / max(dot(rz, rz), 1e-20);
    let den = dot(n, bz);
    if (abs(den) < 1e-8) { return vec2<f32>(0.0); }
    // UV = (NDC.x/2+1/2, -NDC.y/2+1/2).
    return vec2<f32>(-2.0 * dot(n, bx), 2.0 * dot(n, by)) / den;
}

fn snow_receiver_four_taps(uv: vec2<f32>, clip_depth: f32, dims: vec2<f32>,
                          depth: vec4<f32>, gradient: vec2<f32>, bias: f32) -> f32 {
    let px = uv * dims - vec2<f32>(0.5);
    let base = floor(px);
    let f = fract(px);
    let weights = vec4<f32>((1.0-f.x)*(1.0-f.y), f.x*(1.0-f.y),
                            (1.0-f.x)*f.y, f.x*f.y);
    // Four occupied coplanar samples also reconstruct the roof at the receiver
    // centre. This rejects a FLAT receiver just below a tilted roof even when a
    // downslope texel is lower than that receiver. Do not bridge clear cutout
    // holes/overhang edges with this extra plane proof. 1cm planarity tolerance
    // scales with the same physical 8cm bias, never an enlarged slope bias.
    let coplanar = abs(depth.x + depth.w - depth.y - depth.z) <= max(bias * 0.125, 1e-7);
    if (all(depth < vec4<f32>(1.0)) && coplanar) {
        // This actual depth plane is stronger self-surface evidence than a
        // smooth authored vertex normal (stock tent fabric intentionally has
        // smooth normals across bent facets). It also closes the flat-below-
        // tilted-roof case. The remaining branch handles discontinuous/clear
        // edges, where only the bounded local receiver-plane assumption remains.
        return select(0.0, 1.0, clip_depth - bias <= dot(depth, weights));
    }
    let origin = (base + vec2<f32>(0.5)) / dims;
    let step = vec2<f32>(1.0) / dims;
    let receiver = vec4<f32>(
        clip_depth + dot(gradient, origin - uv),
        clip_depth + dot(gradient, origin + vec2<f32>(step.x,0.0) - uv),
        clip_depth + dot(gradient, origin + vec2<f32>(0.0,step.y) - uv),
        clip_depth + dot(gradient, origin + step - uv)) - vec4<f32>(bias);
    return dot(select(vec4<f32>(0.0), vec4<f32>(1.0), receiver <= depth), weights);
}

fn snow_receiver_map_reach(world_abs: vec3<f32>, n: vec3<f32>, far: bool) -> f32 {
    let outer = far && weather_far_selected(world_abs);
    var vp = frame.skyvis_vp[0];
    if (far) { vp = frame.weather_vp; }
    if (outer) { vp = frame.weather_far_vp; }
    let clip = vp * vec4<f32>(world_abs, 1.0);
    let uv = vec2<f32>(clip.x * 0.5 + 0.5, -clip.y * 0.5 + 0.5);
    var dims = vec2<f32>(textureDimensions(interior_sky_map));
    if (far) { dims = vec2<f32>(textureDimensions(weather_depth_map)); }
    if (outer) { dims = vec2<f32>(textureDimensions(weather_far_depth_map)); }
    let px = vec2<i32>(floor(uv * dims - vec2<f32>(0.5)));
    // Neither clamping nor an unrendered map border is physical open proof.
    if (any(px < vec2<i32>(0)) || any(px + vec2<i32>(1) >= vec2<i32>(dims))) { return 0.0; }
    var depth: vec4<f32>;
    if (outer) {
        depth = vec4<f32>(textureLoad(weather_far_depth_map, px, 0),
            textureLoad(weather_far_depth_map, px + vec2<i32>(1,0), 0),
            textureLoad(weather_far_depth_map, px + vec2<i32>(0,1), 0),
            textureLoad(weather_far_depth_map, px + vec2<i32>(1,1), 0));
    } else if (far) {
        depth = vec4<f32>(textureLoad(weather_depth_map, px, 0),
            textureLoad(weather_depth_map, px + vec2<i32>(1,0), 0),
            textureLoad(weather_depth_map, px + vec2<i32>(0,1), 0),
            textureLoad(weather_depth_map, px + vec2<i32>(1,1), 0));
    } else {
        depth = vec4<f32>(textureLoad(interior_sky_map, px, 0, 0),
            textureLoad(interior_sky_map, px + vec2<i32>(1,0), 0, 0),
            textureLoad(interior_sky_map, px + vec2<i32>(0,1), 0, 0),
            textureLoad(interior_sky_map, px + vec2<i32>(1,1), 0, 0));
    }
    // Near snow has its OWN tight physical bias, independent of artistic AO's
    // 25cm bias/kernel knobs. Far retains the actual producer's 8cm lane.
    let rz = vec3<f32>(vp[0].z, vp[1].z, vp[2].z);
    var bias = select(0.08 * length(rz), frame.weather_cover.y, far);
    if (outer) { bias = frame.weather_far_cover.y; }
    return snow_receiver_four_taps(uv, clip.z, dims, depth,
        snow_receiver_depth_gradient(vp, n), bias);
}

// Caller supplies its outward authored geometric normal, never powder/normal
// detail. Raw physical reach has NO cosmetic OPEN feather; coverage is separate.
fn snow_receiver_reach(world_abs: vec3<f32>, normal: vec3<f32>) -> f32 {
    if (!all(abs(normal) < vec3<f32>(1e20)) || !all(abs(world_abs) < vec3<f32>(1e20))) { return 0.0; }
    let len = length(normal);
    if (len < 1e-4 || normal.y / len <= 0.25) { return 0.0; }
    let n = normal / len;
    var near = near_rain_coverage(world_abs);
    // The lighting feather is not a valid physical sample when the four-tap
    // footprint straddles the image edge. Let a published far map own that
    // receiver completely, rather than blend an unknown near sample into it.
    let clip = frame.skyvis_vp[0] * vec4<f32>(world_abs, 1.0);
    let uv = vec2<f32>(clip.x * 0.5 + 0.5, -clip.y * 0.5 + 0.5);
    let dims = vec2<f32>(textureDimensions(interior_sky_map));
    let px = vec2<i32>(floor(uv * dims - vec2<f32>(0.5)));
    if (any(px < vec2<i32>(0)) || any(px + vec2<i32>(1) >= vec2<i32>(dims))) { near = 0.0; }
    let far = weather_map_coverage(world_abs);
    var near_reach = 0.0;
    if (near > 0.0) { near_reach = snow_receiver_map_reach(world_abs, n, false); }
    if (far > 0.5) {
        let far_reach = snow_receiver_map_reach(world_abs, n, true);
        return mix(far_reach, near_reach, near);
    }
    return near_reach;
}

// Ambient multiplier from interior sky visibility [0,1]. AMBIENT ONLY — direct sun is already
// occluded by the cascade shadow maps plus the terrain sun-shadow mask, and local lights are the
// thing keeping an interior readable at all.
//
// The floor is not a nicety: with the sun shadowed and few local lights, the sky ambient is the
// ONLY light in an OFP room, so an unfloored version of this is a black box.
fn interior_sky_ao(world_abs: vec3<f32>, n: vec3<f32>) -> f32 {
    if (frame.skyvis.x < 0.5) {
        return 1.0;
    }
    let occ = 1.0 - interior_sky_reach_n(world_abs, n);
    // RFG-215: the floor is the light an enclosed room keeps -- of the PHYSICAL sky. A native
    // world's sky is lifted to Lighting_Eden's outdoor indirect share (RFG-196, sh.c[0].w = the
    // factor, ~10x), and the floor applied to the lifted sky lit every room at a tenth of
    // outdoor shade, evenly: no falloff from the windows, no contact shadow, no visible GI (the
    // owner at 5086.9,3995.6 upstairs). Reforger's interior probes author LVDiffuseBrightness -4.8
    // (1/28 of outdoor). Divided back out, an interior gets exactly the pre-lift floor.
    let lifted = max(sky_sh.c[0].w, 1.0);
    return max(1.0 - frame.skyvis.z * occ, frame.skyvis.w / lifted);
}

// The direction the sky actually reaches this point FROM, world space — the sampled directions
// weighted by their own visibility and by how much this surface faces them. Falls back to the
// surface normal when nothing is visible or the feature is off.
//
// This is the difference between a room that is merely DARKER and a room that is LIT THROUGH ITS
// WINDOW. A visibility scalar can only scale brightness; it never says where the light came from,
// so with uniform dimming every wall of a room stays equally lit relative to the others and the
// opening reads as a bright patch rather than a light source. Steering the sky-irradiance lookup
// toward the open direction makes the wall facing the window brighter than the wall beside it,
// which is what the eye reads as light entering and bouncing.
fn interior_sky_ambient_normal(world_abs: vec3<f32>, n: vec3<f32>) -> vec3<f32> {
    if (frame.skyvis.x < 0.5 || frame.skyvisb.z <= 0.0) {
        return n;
    }
    var acc = vec3<f32>(0.0);
    for (var i = 0; i < 5; i++) {
        let d = frame.skyvis_dir[i].xyz;
        // Only the visible hemisphere contributes: a direction behind the surface cannot light it.
        let facing = max(dot(n, d), 0.0);
        if (facing > 0.0) {
            acc += d * (interior_sky_reach_dir(world_abs, n, i) * facing * frame.skyvis_dir[i].w);
        }
    }
    if (dot(acc, acc) < 1e-8) {
        return n;
    }
    return normalize(mix(n, normalize(acc), frame.skyvisb.z));
}

// 1 when the interior-sky debug view is on: surfaces draw the reach factor as greyscale instead
// of being lit by it. Shipped WITH the effect for the same reason the GTAO one was — judging this
// through sun + SH ambient + fog + tonemap is much harder than looking at the buffer.
fn interior_sky_debug_on() -> f32 {
    return select(0.0, 1.0, frame.skyvis.y > 0.5);
}

// 1 when the sky-visibility debug view is on (terrain shows the factor as greyscale). A helper
// so importers need not reference the terrain_shadow_map global directly.
fn sky_vis_debug_on() -> f32 {
    return terrain_shadow_map.sky_vis_debug;
}

// Contrast-shaped visibility for the debug view: pow(V, contrast). Unlike raw V (which sits near 1 on
// smooth terrain and reads as flat white), this pulls the factor down by the same contrast the AO
// uses, so the mask shape — and its response to radius/azimuths/downsample/contrast — is legible.
fn sky_vis_debug_value(world_xz: vec2<f32>) -> f32 {
    let v = clamp(terrain_sky_visibility(world_xz), 0.0, 1.0);
    return pow(v, terrain_shadow_map.sky_vis_contrast);
}

// Reversed-Z: the shared projection is forward (near->0, far->1). Remap to
// near->1, far->0 so the float depth buffer spends its exponent bits where
// geometry actually is (far from 0), which massively improves precision at range
// vs forward float depth. Pipelines use GreaterEqual + clear-to-0.
fn reverse_z(clip: vec4<f32>) -> vec4<f32> {
    var c = clip;
    c.z = c.w - c.z;
    // Perspective depth must be reversed BEFORE subtracting kilometre-sized
    // clip coordinates. The late subtraction loses the small near-plane term.
    if (frame.proj[3].w == 0.0 && frame.proj[2].w != 0.0
        && frame.proj[0].z == 0.0 && frame.proj[1].z == 0.0) {
        c.z = fma(1.0 - frame.proj[2].z / frame.proj[2].w, clip.w, -frame.proj[3].z);
    }
    return c;
}

// Scene fog blend factor in [0,1] for a camera distance: 1 = keep colour, 0 =
// full fog. Returns 1 unconditionally when fog is disabled.
fn fog_factor(dist: f32) -> f32 {
    let f = clamp(1.0 - (dist - frame.params.fog_start) * frame.params.fog_inv_range, 0.0, 1.0);
    return select(1.0, f, frame.params.fog_enabled > 0.5);
}

// The probe grid's dimensions, mirrored from gfx3d::gi (NX/NY/NZ). Separate float and integer
// constants rather than one vector: see the note on `iny` below.
const GI_DIM_X: f32 = 32.0;
const GI_DIM_Y: f32 = 8.0;
const GI_DIM_Z: f32 = 32.0;
const GI_NY_I: i32 = 8;

// REN-GI-001/003: irradiance/pi at a world point for normal n from the probe volume, and the
// weight to blend it with (0 outside the volume, or with the feature off).
//
// Stage 3 gathers the eight surrounding probes by hand instead of letting the hardware
// interpolate, because two weights have to be applied PER PROBE and trilinear filtering cannot
// carry them:
//
//   * a facing weight, so a probe behind the shaded surface contributes nothing;
//   * a Chebyshev VISIBILITY weight from that probe's distance moments in the direction of the
//     shaded point -- if the probe's rays that way stopped well short of the point, something
//     stands between them, and its light must not arrive. That is what stops a sunlit outdoor
//     probe bleeding through a wall into a room.
//
// Everything is INLINE on purpose. A `textureLoad` inside a helper function called from a loop
// makes naga's SPIR-V backend panic ("Expression [n] is not cached") at pipeline creation, i.e.
// when the renderer starts, and the game falls back to no renderer at all. A toy fragment
// shader over this module does NOT reproduce it; only the real object shader does, which is
// what the `gi_gather_survives_the_object_shader_backend` test builds.
#ifdef GI_SKY_SHARE
// GI-SKY-SHARE (gi_probes.wgsl cs_gi_probes_par): the last gi_irradiance call's SKY share, the
// probes' alpha of radiance slab 0 under the same corner weights. 1 = all sky (the old reading).
var<private> gi_sky_share: f32 = 1.0;
#endif
fn gi_irradiance(world_abs: vec3<f32>, n: vec3<f32>) -> vec4<f32> {
#ifdef GI_SKY_SHARE
    gi_sky_share = 1.0;
#endif
    if (frame.gi.x < 0.5) {
        return vec4<f32>(0.0);
    }
    let spacing = max(frame.giorigin.w, 0.01);
    let dims = vec3<f32>(GI_DIM_X, GI_DIM_Y, GI_DIM_Z);
    // A LITERAL, deliberately. `i32(dims.y)` -- an integer cast of a component of a
    // const-foldable vector -- makes wgpu's pipeline-constant pass declare the whole function
    // invalid at pipeline creation ("Function ... is invalid"), which takes the renderer down
    // at startup with no other diagnosis. naga's own validator accepts it, so only a real
    // pipeline test catches this (gi_gather_survives_the_object_shader_backend).
    let iny = GI_NY_I;
    // probe (i) sits at origin + (i + 0.5) * spacing, so probe-index space is:
    let local = (world_abs - frame.giorigin.xyz) / spacing - vec3<f32>(0.5);
    let hi = dims - vec3<f32>(1.0);
    let edge = min(min(min(local.x, hi.x - local.x), min(local.z, hi.z - local.z)),
                   min(local.y, hi.y - local.y));
    let w = clamp(edge * 0.5, 0.0, 1.0); // fades over two probes at the volume edge
    if (w <= 0.0) {
        return vec4<f32>(0.0);
    }
    let cl = clamp(local, vec3<f32>(0.0), hi);
    let base = floor(cl);
    let frac = cl - base;
    // Which ambient-cube face each axis of the normal reads.
    let n2 = n * n;
    let fx = i32(f32(n.x < 0.0));
    let fy = 2 + i32(f32(n.y < 0.0));
    let fz = 4 + i32(f32(n.z < 0.0));
    var sum = vec3<f32>(0.0);
    var wsum = 0.0;
#ifdef GI_SKY_SHARE
    var share_sum = 0.0;
#endif
    for (var c = 0; c < 8; c++) {
        let ox = f32(c & 1);
        let oy = f32((c >> 1) & 1);
        let oz = f32((c >> 2) & 1);
        let pf = min(base + vec3<f32>(ox, oy, oz), hi);
        let pi = vec3<i32>(i32(pf.x), i32(pf.y), i32(pf.z));
        // Trilinear weight of this corner.
        let tx = mix(1.0 - frac.x, frac.x, ox);
        let ty = mix(1.0 - frac.y, frac.y, oy);
        let tz = mix(1.0 - frac.z, frac.z, oz);
        var wt = tx * ty * tz;
        // The probe's world position, and the direction from it to the shaded point.
        let pw = frame.giorigin.xyz + (pf + vec3<f32>(0.5)) * spacing;
        let to_point = world_abs - pw;
        let dist = max(length(to_point), 1e-4);
        let dir = to_point / dist;
        // A probe behind the surface has nothing to say about it.
        wt = wt * clamp(dot(n, -dir) * 0.5 + 0.5, 0.0, 1.0);
        // Chebyshev visibility from this probe's distance moments along `dir`: if its rays that
        // way stopped well short of the point, something stands between them, and its light
        // must not arrive. This is what stops a sunlit outdoor probe bleeding through a wall.
        let ad = abs(dir);
        let y_dom = f32(ad.y > ad.x && ad.y >= ad.z);
        let z_dom = f32(ad.z > ad.x && ad.z > ad.y);
        let x_dom = 1.0 - y_dom - z_dom;
        let comp = dir.x * x_dom + dir.y * y_dom + dir.z * z_dom;
        let vf = i32((y_dom + 2.0 * z_dom) * 2.0 + f32(comp < 0.0));
        // Every load here is UNCONDITIONAL. A textureLoad inside an `if` inside this loop makes
        // wgpu's pipeline-constant pass reject the whole function ("Function is invalid", at
        // renderer startup); weighting by zero costs a fetch and keeps the shader legal.
        let m = textureLoad(gi_probe_dist, vec3<i32>(pi.x, pi.y + vf * iny, pi.z), 0).xy;
        let variance = max(m.y - m.x * m.x, 1e-4);
        let dd = max(dist - m.x, 0.0);
        let cheb = variance / (variance + dd * dd);
        wt = wt * clamp(cheb * cheb * cheb, 0.0, 1.0);
        if (frame.gi.w > 1.5) {
            // REN-GI-009: second-order SH. E(n)/pi = sum over l of (A_l / pi) * L_lm * Y_lm(n),
            // with A0/pi = 1, A1/pi = 2/3 and A2/pi = 1/4. Nine loads a corner against the
            // cube's three -- that is what this basis costs, and REN-GI-008 measured that the
            // four-coefficient version is not a cheaper way to get it.
            let c00v = textureLoad(gi_probes, vec3<i32>(pi.x, pi.y, pi.z), 0);
            let c00 = c00v.rgb;
#ifdef GI_SKY_SHARE
            share_sum += c00v.a * wt;
#endif
            let c1y = textureLoad(gi_probes, vec3<i32>(pi.x, pi.y + iny, pi.z), 0).rgb;
            let c1z = textureLoad(gi_probes, vec3<i32>(pi.x, pi.y + 2 * iny, pi.z), 0).rgb;
            let c1x = textureLoad(gi_probes, vec3<i32>(pi.x, pi.y + 3 * iny, pi.z), 0).rgb;
            let cxy = textureLoad(gi_probes, vec3<i32>(pi.x, pi.y + 4 * iny, pi.z), 0).rgb;
            let cyz = textureLoad(gi_probes, vec3<i32>(pi.x, pi.y + 5 * iny, pi.z), 0).rgb;
            let czz = textureLoad(gi_probes, vec3<i32>(pi.x, pi.y + 6 * iny, pi.z), 0).rgb;
            let cxz = textureLoad(gi_probes, vec3<i32>(pi.x, pi.y + 7 * iny, pi.z), 0).rgb;
            let cxx = textureLoad(gi_probes, vec3<i32>(pi.x, pi.y + 8 * iny, pi.z), 0).rgb;
            let band0 = c00 * 0.2820948;
            let band1 = (c1y * n.y + c1z * n.z + c1x * n.x) * (0.6666667 * 0.4886025);
            let band2 = (cxy * (1.0925484 * n.x * n.y)
                       + cyz * (1.0925484 * n.y * n.z)
                       + czz * (0.3153916 * (3.0 * n.z * n.z - 1.0))
                       + cxz * (1.0925484 * n.x * n.z)
                       + cxx * (0.5462742 * (n.x * n.x - n.y * n.y))) * 0.25;
            sum += max(band0 + band1 + band2, vec3<f32>(0.0)) * wt;
        } else if (frame.gi.w > 0.5) {
            // REN-GI-008: first-order SH. Slabs 0..3 hold L0 and the three L1 (y, z, x).
            // Irradiance/pi for normal n is A0/pi * Y0 * L0 + A1/pi * Y1 * dot(L1, n), with
            // A0 = pi and A1 = 2pi/3 -- the two constants below. Unlike the ambient cube this
            // cannot return zero for a normal merely because six faces could not hold the
            // arrival direction, which is what REN-GI-007 measured.
            let l0v = textureLoad(gi_probes, vec3<i32>(pi.x, pi.y, pi.z), 0);
            let l0 = l0v.rgb;
#ifdef GI_SKY_SHARE
            share_sum += l0v.a * wt;
#endif
            let ly = textureLoad(gi_probes, vec3<i32>(pi.x, pi.y + iny, pi.z), 0).rgb;
            let lz = textureLoad(gi_probes, vec3<i32>(pi.x, pi.y + 2 * iny, pi.z), 0).rgb;
            let lx = textureLoad(gi_probes, vec3<i32>(pi.x, pi.y + 3 * iny, pi.z), 0).rgb;
            let e = l0 * 0.2820948 + (ly * n.y + lz * n.z + lx * n.x) * 0.3257350;
            sum += max(e, vec3<f32>(0.0)) * wt;
        } else {
            let ex = textureLoad(gi_probes, vec3<i32>(pi.x, pi.y + fx * iny, pi.z), 0).rgb;
#ifdef GI_SKY_SHARE
            share_sum += textureLoad(gi_probes, vec3<i32>(pi.x, pi.y, pi.z), 0).a * wt;
#endif
            let ey = textureLoad(gi_probes, vec3<i32>(pi.x, pi.y + fy * iny, pi.z), 0).rgb;
            let ez = textureLoad(gi_probes, vec3<i32>(pi.x, pi.y + fz * iny, pi.z), 0).rgb;
            sum += (ex * n2.x + ey * n2.y + ez * n2.z) * wt;
        }
        wsum += wt;
    }
    if (wsum <= 1e-5) {
        // Every surrounding probe is occluded from this point: no GI, keep the sky ambient.
        return vec4<f32>(0.0);
    }
    // BLACK-UG C: the step above was a hard switch. Just past it, sum / wsum renormalises whatever sliver of
    // one or two probes the visibility test let through to FULL weight -- the light of a probe that is, by its
    // own test, on the other side of something. Under the terrain (every probe there sits inside the
    // heightfield or looks at its lid) that sliver changes with every probe update and camera move: black and
    // bright patches that flicker, then lifted up to 6x by the cave exposure. The GI weight now fades in over
    // the first 1 % of corner weight, so such a point keeps the sky ambient, as one with none does. A point
    // with any real probe support (typically 0.3-1) is unchanged.
#ifdef GI_SKY_SHARE
    gi_sky_share = clamp(share_sum / wsum, 0.0, 1.0);
#endif
    return vec4<f32>(sum / wsum, w * smoothstep(1e-5, GI_MIN_SUPPORT, wsum));
}
const GI_MIN_SUPPORT: f32 = 0.01;

// REN-GI-012: the screen-space GI at this fragment (rgb = irradiance/pi, a = weight 0..1), or 0
// where there is none (feature off, not the main camera, nothing traced there). Half resolution:
// the four texels around the fragment, each weighted by how well its stored view z matches the
// fragment's own, so a foreground edge does not take the background's light. Loads are
// unconditional (see gi_irradiance on why).
fn ssgi_irradiance(frag_coord: vec2<f32>, world_pos_rel: vec3<f32>) -> vec4<f32> {
#ifdef GI_SSGI
    if (frame.gtao.x < 0.5) {
        return vec4<f32>(0.0);
    }
    let dims = vec2<i32>(textureDimensions(ssgi_tex));
    if (dims.x < 2) {
        return vec4<f32>(0.0);
    }
    let vz = abs((frame.view * vec4<f32>(world_pos_rel, 0.0)).z);
    let h = frag_coord * 0.5 - vec2<f32>(0.5);
    let b = vec2<i32>(floor(h));
    let f = h - floor(h);
    let hi = dims - vec2<i32>(1);
    let a00 = textureLoad(ssgi_tex, clamp(b, vec2<i32>(0), hi), 0);
    let a10 = textureLoad(ssgi_tex, clamp(b + vec2<i32>(1, 0), vec2<i32>(0), hi), 0);
    let a01 = textureLoad(ssgi_tex, clamp(b + vec2<i32>(0, 1), vec2<i32>(0), hi), 0);
    let a11 = textureLoad(ssgi_tex, clamp(b + vec2<i32>(1, 1), vec2<i32>(0), hi), 0);
    let tol = 0.05 * vz + 0.1;
    let w00 = (1.0 - f.x) * (1.0 - f.y) * max(1.0 - abs(a00.a - vz) / tol, 0.0) * f32(a00.a > 0.0);
    let w10 = f.x * (1.0 - f.y) * max(1.0 - abs(a10.a - vz) / tol, 0.0) * f32(a10.a > 0.0);
    let w01 = (1.0 - f.x) * f.y * max(1.0 - abs(a01.a - vz) / tol, 0.0) * f32(a01.a > 0.0);
    let w11 = f.x * f.y * max(1.0 - abs(a11.a - vz) / tol, 0.0) * f32(a11.a > 0.0);
    let ws = w00 + w10 + w01 + w11;
    if (ws < 1e-3) {
        return vec4<f32>(0.0);
    }
    let e = (a00.rgb * w00 + a10.rgb * w10 + a01.rgb * w01 + a11.rgb * w11) / ws;
    return vec4<f32>(e, clamp(ws * 4.0, 0.0, 1.0));
#else
    return vec4<f32>(0.0);
#endif
}

// Incoming main-light fog attenuation, never camera-path alpha. Rain shelter
// cannot erase intervening air. Unknown domains/mismatched cameras stay neutral;
// actual surface CSM owns solid occlusion.
fn fog_sun_reach(world_pos_rel: vec3<f32>) -> f32 {
    if (!fog_camera_matches(layer_fog_packet,frame.view,frame.proj,frame.cam_pos.xyz)) { return 1.0; }
    let absolute=world_pos_rel+frame.cam_pos.xyz;
    if(layer_fog_packet.native.w<0.5 || layer_fog_packet.native.z<=0.0
        || min(layer_fog_packet.native_size.x,layer_fog_packet.native_size.y)<2u) {return 1.0;}
    if(any(textureDimensions(layer_fog_native_tex)!=layer_fog_packet.native_size.xy)){return 1.0;}
    let cell=(absolute.xz-layer_fog_packet.native.xy)/layer_fog_packet.native.z;
    let extent=vec2<f32>(layer_fog_packet.native_size.xy)-1.0;
    if(any(cell<vec2<f32>(0.0)) || any(cell>=extent)){return 1.0;}
    let ij=vec2<i32>(floor(cell));let q=fract(cell);
    let a=textureLoad(layer_fog_native_tex,ij,0).r;let b=textureLoad(layer_fog_native_tex,ij+vec2<i32>(1,0),0).r;
    let c=textureLoad(layer_fog_native_tex,ij+vec2<i32>(0,1),0).r;let d=textureLoad(layer_fog_native_tex,ij+vec2<i32>(1,1),0).r;
    let ground=select(b+c-d+(d-c)*q.x+(d-b)*q.y,a+(b-a)*q.x+(c-a)*q.y,q.x+q.y<=1.0);
    let agl=absolute.y-ground;
    if(agl < -0.05 || agl>=layer_fog_packet.solar_domain.w){return 1.0;}
    let uv=(absolute.xz-layer_fog_packet.solar_domain.xy)*layer_fog_packet.solar_domain.z;
    if(any(uv<vec2<f32>(0.0)) || any(uv>vec2<f32>(1.0))){return 1.0;}
    let dims=textureDimensions(layer_fog_solar_tex);
    let w=sqrt(max(agl,0.0)/layer_fog_packet.solar_domain.w);
    let z=(w*f32(dims.z-1u)+0.5)/f32(dims.z);
    let transmission=textureSampleLevel(layer_fog_solar_tex,froxel_samp,vec3<f32>(uv,z),0.0).r;
    if ((bitcast<u32>(transmission)&0x7f800000u)==0x7f800000u) { return 1.0; }
    return clamp(transmission,0.0,1.0);
}

// VBS1R-FOG-SHADOW (WGR_FOG_SHADOW, after VBS1 Remastered 1627182 "no shadows through fog"): the same
// sun transmittance as fog_sun_reach for a receiver whose height over the ground is already known --
// grass, which stands on it. One tap instead of five (no native-height lookup), so the meadow takes
// the fog's dimming of the sun, and with it the fading of every shadow, exactly as the ground beside
// it already does (shading.wgsl / terrain.wgsl). Neutral (1) wherever fog_sun_reach is.
fn fog_sun_reach_agl(world_pos_rel: vec3<f32>, agl: f32) -> f32 {
    if (!fog_camera_matches(layer_fog_packet,frame.view,frame.proj,frame.cam_pos.xyz)) { return 1.0; }
    if(layer_fog_packet.native.w<0.5 || layer_fog_packet.native.z<=0.0) {return 1.0;}
    if(agl < 0.0 || agl>=layer_fog_packet.solar_domain.w){return 1.0;}
    let absolute=world_pos_rel+frame.cam_pos.xyz;
    let uv=(absolute.xz-layer_fog_packet.solar_domain.xy)*layer_fog_packet.solar_domain.z;
    if(any(uv<vec2<f32>(0.0)) || any(uv>vec2<f32>(1.0))){return 1.0;}
    let dims=textureDimensions(layer_fog_solar_tex);
    let w=sqrt(agl/layer_fog_packet.solar_domain.w);
    let z=(w*f32(dims.z-1u)+0.5)/f32(dims.z);
    let transmission=textureSampleLevel(layer_fog_solar_tex,froxel_samp,vec3<f32>(uv,z),0.0).r;
    if ((bitcast<u32>(transmission)&0x7f800000u)==0x7f800000u) { return 1.0; }
    return clamp(transmission,0.0,1.0);
}
