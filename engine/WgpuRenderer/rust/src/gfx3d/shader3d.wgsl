// Unlit textured 3D, plain (vs_main) and GPU-skinned (vs_skinned) variants
// sharing fs_main (and, for OnSurface road/decal pipelines on the plain path, its
// frag_depth-writing twin fs_surface). The two group(1) declarations coexist because each entry
// point statically uses only one (binding collisions are validated per entry
// point): the plain pipeline binds `object`, the skinned pipeline binds the
// bone `palette` (from the skin module). Shadowing is the shared cascade kernel.

// naga 30 / wgpu 30: binding_array needs its enable extension (before any #import or declaration).
enable wgpu_binding_array;

#import frame::{frame, reverse_z, fog_factor, atmo_applied, terrain_sun_shadow, apply_fog, apply_layered_fog, apply_fog_terrain, veg_sway_offset, veg_sway_height, gtao_ao, matdbg_view, matdbg_flag, MATDBG_VIEW_FULL, MATDBG_VIEW_BASE_COLOR, MATDBG_VIEW_NORMAL, MATDBG_VIEW_AMBIENT_SHADOW, MATDBG_VIEW_SPECULAR_GLOSS, MATDBG_VIEW_UV, MATDBG_VIEW_LIGHTING, MATDBG_DISABLE_FRESNEL_ENV, MATDBG_DISABLE_SPECULAR, sky_irradiance}
#import shadow::{shadow_strength, shadow_strength_lod, csm_occlusion_point}
#import snow_material::{snow_powder_albedo, snow_powder_normal, snow_powder_pair, snow_surface_coverage, snow_noise}
#import frame::{surface_rays, cloud_shadow_tex, terrain_shadow_samp, terrain_shadow_map, cloud_sun_shadow}
#import frame::{forest_shadow_handover, forest_shadow_standin, forest_floor_shade}
#import frame::monitor_scene
#import skin::{skin_pos, skin_normal, skin_set_block}
#import lighting::lights_contrib
#import color::srgb_to_linear
#ifdef EARTH_LAWN
#import lawn::{LawnParams, LawnShade, lawn_ring_cover, lawn_shade_core}
#endif
#import hex_tiling::hex_hash
#import asphalt::{asphalt_wear, AsphaltWear, asp_lin_to_srgb, asp_noise, road_piece_id, asphalt_relief, asp_cell_edge_id, Pothole, road_pothole_at, road_pothole_march, road_pothole_grad, road_pothole_r, road_pothole_shadow}
#import rain_wet::{rain_wet_reach, rain_wet_exposure, rain_wet_porosity, rain_wet_darkening, rain_wet_film, rain_wet_fresnel, rain_wet_env_horizon, rain_glass_drops}
#import ground_puddles::ground_puddle_ripple_normal
#import boot_relief::{boot_relief_height, boot_relief_normal, boot_relief_parallax, boot_relief_multiplier, boot_relief_composite}
#import gbuffer::{oct_encode, oct_mark, a2c_coverage, mip_alpha_boost}
#import ssr_march::{ssr_march, SsrMarchIn}
#import reflect_volume::{VolPlace, reflect_volume_march, REFLECT_VOLUME_LIFT, reflect_volume_probe_share, reflect_volume_start_lod, reflect_volume_unpack_halves}
#import frame::gi_irradiance
// Shared fragment shading, also used by the GPU-driven indirect path (gpu_driven.wgsl).
#import shading::{shade, glass_lamp_specular, ShadeMaterial, surface_normal, object_snow_coverage, object_snow_normal, reflect_classified, reflect_class_mirrors, reflect_base_reflectance, reflect_coat_refracted_cos, reflect_dfg_fit}
#import tree_snow::{tree_snow_height, tree_snow_coverage}
// Group(4) terrain heightmap + surface_y, shared with the shadow depth pass.
// surface_grad tilts conformed veg normals to follow the ground slope (color pass only).
#import conform::{surface_y, surface_grad, bare_surface_y, bare_surface_valid, surface_y_raster, hm_params, snow_depth, snow_deficit, rigid_ground_fragment, cave_daylight, crater_height_offset, cave_set_ground_dip}

// BEGIN_MUZZLE_FLASH_HELPERS (actual helper exercised by the GPU probe)
// The warmed sheet encodes its heat in chroma (MuzzleFlashAppearance.hpp: blue/red =
// 0.07 + 0.73*hot), so the hot core can be recovered here without a new material lane.
// The core is HDR radiance well above the bloom knee (a real flash outshines the scene
// by orders of magnitude, day or night); the cooler petals stay a modest orange.
const MUZZLE_EDGE_GAIN: f32 = 1.5;
const MUZZLE_CORE_GAIN: f32 = 16.0;
fn stock_muzzle_flash_radiance(srgb: vec3<f32>, linear: f32) -> vec3<f32> {
    let bounded = clamp(srgb, vec3<f32>(0.0), vec3<f32>(1.0));
    let heat = clamp((bounded.b / max(bounded.r, 1e-4) - 0.07) / 0.73, 0.0, 1.0);
    let gain = MUZZLE_EDGE_GAIN + (MUZZLE_CORE_GAIN - MUZZLE_EDGE_GAIN) * heat * heat;
    return select(bounded, srgb_to_linear(bounded) * gain, linear > 0.5);
}
// END_MUZZLE_FLASH_HELPERS

// BEGIN_UNIFORM_CLOTH_HELPERS (also exercised directly by the shader probe)
fn uniform_cloth_rect(uv: vec2<f32>, lo: vec2<f32>, hi: vec2<f32>, pad: vec2<f32>) -> f32 {
    let edge = min(uv - lo, hi - uv) / max(pad, vec2<f32>(0.000001));
    return clamp(min(edge.x, edge.y), 0.0, 1.0);
}

fn uniform_cloth_mask(uv: vec2<f32>, encoded: f32, footprint: vec2<f32>) -> f32 {
    if (encoded <= 1.0) { return 1.0; }
    let pad = max(footprint * 2.0, vec2<f32>(2.0 / 1024.0));
    // Verified 1024px stock merged atlases mix cloth with skin/boots/helmets
    // and baked whole-body far LODs. Only the main cloth islands receive wetness.
    // West hand-photo islands: x=256..304,456..560,720..772,y=220..344;
    // East: x=508..564,712..820,972..1024,y=246..350.
    // Expand exclusions as minification increases, never select skin
    // by colour. Articulated hands/faces bind separate xicht_a, never admitted.
    var mask = uniform_cloth_rect(uv, vec2<f32>(0.0), vec2<f32>(1.0, 0.50), pad);
    if (encoded < 4.0) {
        let hand_a = uniform_cloth_rect(uv, vec2<f32>(0.245, 0.210) - pad * 2.0,
                                       vec2<f32>(0.300, 0.340) + pad * 2.0, pad);
        let hand_b = uniform_cloth_rect(uv, vec2<f32>(0.440, 0.210) - pad * 2.0,
                                       vec2<f32>(0.550, 0.340) + pad * 2.0, pad);
        let hand_c = uniform_cloth_rect(uv, vec2<f32>(0.700, 0.210) - pad * 2.0,
                                       vec2<f32>(0.760, 0.340) + pad * 2.0, pad);
        let hands = max(hand_a, max(hand_b, hand_c));
        let helmet = uniform_cloth_rect(uv, vec2<f32>(0.750, 0.375) - pad * 2.0,
                                       vec2<f32>(1.0, 0.50) + pad * 2.0, pad);
        mask *= (1.0 - hands) * (1.0 - helmet);
    } else {
        let hand_a = uniform_cloth_rect(uv, vec2<f32>(0.490, 0.235) - pad * 2.0,
                                       vec2<f32>(0.555, 0.345) + pad * 2.0, pad);
        let hand_b = uniform_cloth_rect(uv, vec2<f32>(0.685, 0.235) - pad * 2.0,
                                       vec2<f32>(0.810, 0.345) + pad * 2.0, pad);
        let hand_c = uniform_cloth_rect(uv, vec2<f32>(0.945, 0.235) - pad * 2.0,
                                       vec2<f32>(1.0, 0.345) + pad * 2.0, pad);
        let hands = max(hand_a, max(hand_b, hand_c));
        let boots = uniform_cloth_rect(uv, vec2<f32>(0.25, 0.375) - pad * 2.0,
                                      vec2<f32>(0.50, 0.50) + pad * 2.0, pad);
        let boot_tops = uniform_cloth_rect(uv, vec2<f32>(0.50, 0.460) - pad * 2.0,
                                          vec2<f32>(1.0, 0.50) + pad * 2.0, pad);
        mask *= (1.0 - hands) * (1.0 - max(boots, boot_tops));
    }
    return mask;
}

fn uniform_cloth_wetness(encoded: f32, uv: vec2<f32>, footprint: vec2<f32>) -> f32 {
    if (!(encoded > 0.0)) { return 0.0; }
    var wetness = encoded;
    if (encoded >= 4.0) { wetness -= 4.0; }
    else if (encoded >= 2.0) { wetness -= 2.0; }
    return clamp(wetness, 0.0, 1.0) * uniform_cloth_mask(uv, encoded, footprint);
}

fn uniform_cloth_color(rgb: vec3<f32>, encoded: f32, uv: vec2<f32>, footprint: vec2<f32>) -> vec3<f32> {
    let wet = uniform_cloth_wetness(encoded, uv, footprint);
    if (wet <= 0.0) { return rgb; }
    // A visibly soaked textile retains 45% of its dry linear reflectance.
    // The smooth early absorption response makes accumulated dampness visible
    // before saturation: w=.2 retains .802, w=.38 retains .6614. The original
    // linear22% response at w=.38 changed sRGB by only about4%, easily hidden
    // by ordinary weather/exposure. Hue and authored detail remain unchanged;
    // The shared lighting adds a separate broad, bounded wet-textile sheen.
    // This absorption helper preserves authored hue and detail.
    let absorption = wet * (2.0 - wet);
    let c = srgb_to_linear(rgb) * (1.0 - 0.55 * absorption);
    return select(1.055 * pow(c, vec3<f32>(1.0 / 2.4)) - 0.055, c * 12.92,
                  c <= vec3<f32>(0.0031308));
}
// END_UNIFORM_CLOTH_HELPERS

// BEGIN_VEHICLE_MUD_HELPERS
// Mud caked on vehicles (engine Weather/MudCoat.hpp). The per-draw material's
// light_ambient.w is the material ambient alpha (never negative) except on a
// muddy vehicle, where it is -(1 + round(wheels*127) + body); light_diffuse.w is
// then the world height of the vehicle's lowest point. Mud is laid on the lower
// part of the model by height above that point -- wheels and sills first,
// creeping up the body as `body` grows -- and broken up by noise in UV space,
// so the patches and flecks stay put on the panels as the vehicle moves.
fn vmud_hash(p: vec2<f32>) -> f32 {
    let q = fract(p * vec2<f32>(0.1031, 0.1030));
    let r = q + dot(q, q.yx + vec2<f32>(33.33, 33.33));
    return fract((r.x + r.y) * r.x);
}

fn vmud_noise(p: vec2<f32>) -> f32 {
    let i = floor(p);
    let f = fract(p);
    let u = f * f * (vec2<f32>(3.0, 3.0) - 2.0 * f);
    let a = mix(vmud_hash(i), vmud_hash(i + vec2<f32>(1.0, 0.0)), u.x);
    let b = mix(vmud_hash(i + vec2<f32>(0.0, 1.0)), vmud_hash(i + vec2<f32>(1.0, 1.0)), u.x);
    return mix(a, b, u.y);
}

// Height of a world point above the vehicle's lowest point, measured along the
// vehicle's own up axis (packed as in MudCoat.hpp PackMudUp), so the mud line
// stays on the panels when the vehicle pitches or rolls.
fn vehicle_mud_height(world_abs: vec3<f32>, packed_up: f32, plane_d: f32) -> f32 {
    let qx = floor(packed_up / 4096.0);
    let qz = packed_up - qx * 4096.0;
    let ux = qx / 4095.0 * 2.0 - 1.0;
    let uz = qz / 4095.0 * 2.0 - 1.0;
    let up = vec3<f32>(ux, sqrt(max(0.0, 1.0 - ux * ux - uz * uz)), uz);
    return dot(world_abs, up) - plane_d;
}

// x = mud cover 0..1, y = how fresh/wet that mud is 0..1. h: vehicle_mud_height.
fn vehicle_mud_cover(encoded: f32, h: f32, uv: vec2<f32>, normal: vec3<f32>,
                     footprint: vec2<f32>) -> vec2<f32> {
    if (!(encoded <= -1.0)) { return vec2<f32>(0.0, 0.0); }
    let t = -encoded - 1.0;
    let whole_all = floor(t + 0.0001);
    // (the dust steps ride above the wheel steps, MudCoat.hpp EncodeMudCoat)
    let whole = whole_all - 128.0 * floor(whole_all / 128.0);
    let wheels = clamp(whole / 127.0, 0.0, 1.0);
    let body = clamp(t - whole_all, 0.0, 1.0);
    // Fine detail fades where one pixel covers a lot of texture (distant or grazing).
    let detail = 1.0 - smoothstep(0.003, 0.012, max(footprint.x, footprint.y));
    let n1 = vmud_noise(uv * 18.0);
    let n2 = vmud_noise(uv * 70.0 + vec2<f32>(17.3, 5.1));
    let n = mix(n1, n1 * 0.6 + n2 * 0.4, detail);
    let jitter = (n - 0.5) * 0.45;
    // Wheels turn, so a tyre is caked all the way round, not only below its hub:
    // the wheel band reaches past the top of a truck tyre (~1.1 m) at full strength,
    // taking the frame rails and other low parts along with it.
    let low = wheels * (1.0 - smoothstep(1.35, 1.75, h + jitter * 0.5));
    let reach = mix(0.8, 2.3, body);
    let high = body * (1.0 - smoothstep(reach * 0.55, reach, h + jitter));
    // On the body, faces pointing down or sideways catch the spray; tops collect less.
    // Not in the wheel band: a turning tyre's tread faces every way in turn.
    let facing = 1.0 - 0.45 * clamp(normal.y, 0.0, 1.0);
    // Below the top of the tyres the wheel coat decides (it is never lower than
    // the body coat while mud builds up), so a wheel-deep ford visibly washes the
    // tyres and frame while the mud higher up stays.
    let above_wheels = smoothstep(1.25, 1.6, h + jitter * 0.5);
    let amount = mix(low, max(low, high * facing), above_wheels);
    // Soft, partial coverage (thin smears blend into the paint); the hard-edged
    // patch threshold tried in step 20 read as plastic in game.
    var cover = clamp(amount * 1.35 - (1.0 - n) * 0.55, 0.0, 1.0);
    // Flecks flung higher than the coat itself.
    let fleck = step(0.8, vmud_noise(uv * 140.0 + vec2<f32>(3.7, 9.2))) * detail
              * (1.0 - smoothstep(reach, reach * 1.6, h))
              * mix(wheels * 0.5, max(body, wheels * 0.5), above_wheels);
    cover = max(cover, fleck * 0.85);
    // Low down it stays wet and dark; higher splashes dry lighter.
    let wet = clamp(1.0 - h / max(reach, 0.5), 0.0, 1.0);
    return vec2<f32>(cover, wet);
}

// VBS1R-RUTS: the dust film on a vehicle, 0..1 (MudCoat::dust, 15 steps above the wheel steps). Settles on
// everything but most on upward faces (bonnet, roof, hull top, sponsons) and low down where the tyres and
// belts throw it; never fully opaque, thin and patchy like a fine film. Mud is laid over it afterwards.
fn vehicle_dust_cover(encoded: f32, h: f32, uv: vec2<f32>, normal: vec3<f32>, footprint: vec2<f32>) -> f32 {
    if (!(encoded <= -1.0)) { return 0.0; }
    let whole_all = floor(-encoded - 1.0 + 0.0001);
    let dust = floor(whole_all / 128.0) / 15.0;
    if (dust <= 0.0) { return 0.0; }
    let detail = 1.0 - smoothstep(0.003, 0.012, max(footprint.x, footprint.y));
    let n1 = vmud_noise(uv * 13.0 + vec2<f32>(4.1, 2.7));
    let n2 = vmud_noise(uv * 57.0 + vec2<f32>(9.3, 1.1));
    let n = mix(n1, n1 * 0.65 + n2 * 0.35, detail);
    let up = clamp(normal.y, 0.0, 1.0);
    let low = 1.0 - smoothstep(0.5, 2.4, h);
    let amount = dust * (0.30 + 0.45 * low + 0.45 * up);
    return clamp(amount * (0.5 + 0.8 * n), 0.0, 0.6);
}

fn vehicle_dust_albedo(uv: vec2<f32>) -> vec3<f32> {
    let v = vmud_noise(uv * 23.0 + vec2<f32>(6.7, 3.3));
    return vec3<f32>(0.42, 0.36, 0.27) * (0.88 + 0.24 * v);
}

fn vehicle_mud_albedo(uv: vec2<f32>, wet: f32) -> vec3<f32> {
    let v = vmud_noise(uv * 31.0 + vec2<f32>(1.3, 7.1));
    let wet_mud = vec3<f32>(0.17, 0.12, 0.08);
    let dry_mud = vec3<f32>(0.40, 0.33, 0.24);
    return mix(dry_mud, wet_mud, clamp(wet * 0.8 + v * 0.3, 0.0, 1.0)) * (0.85 + 0.3 * v);
}
// END_VEHICLE_MUD_HELPERS

struct Object {
    world: mat4x4<f32>,
    // Terrain-conform plane, published per instance by the CPU (ForestPlain).
    // When conform2.z (mode) > 0 the vertex shader conforms this instance to the ground
    // exactly like ForestPlain::Animate's two-triangle bilinear fit, so the shared
    // forest mesh can be uploaded ONCE undeformed instead of rewritten per instance.
    conform0: vec4<f32>,   // inv_land_grid, -xf, -zf, bias(=BoundingCenter().y)
    conform1: vec4<f32>,   // y00, y10, d1000, d0100
    conform2: vec4<f32>,   // d1011, d0111, mode(0=none,1=forest), _pad
};

// Per-draw material lighting, folded on the CPU exactly like GL33's
// UploadVSMaterialConstants (raw sun colour x material, sun-enable already in the
// sun terms). Bound at group(1)/binding(1) for BOTH the plain and skinned
// pipelines — binding(0) is `object` (plain) or the skin module's `palette`
// (skinned), so the material coexists with either. Only rgb is read.
struct Material {
    emissive: vec4<f32>,
    sun_ambient: vec4<f32>,
    sun_diffuse: vec4<f32>,
    // Modulation for the frame-global point/spot lights (GL33's matDif/matAmb).
    light_diffuse: vec4<f32>,
    light_ambient: vec4<f32>,
    // Sun-only Blinn-Phong highlight (GL33's c18): rgb = sun diffuse x material
    // specular (sun-enable folded in), w = power. Added per-fragment when w > 0.
    specular: vec4<f32>,
    // x = bindless Stage1 NOHQ texture/sampler, y = MaterialDebug View,
    // z = Stage1 enabled. NOHQ is decoded strictly as X=A, Y=G, Z reconstructed.
    // w retains the small BITFIELD (see MATFLAG_* below), not a bool.
    normal_map: vec4<f32>,
    local_specular: vec4<f32>, // w = admitted uniform wetness/mask category (0..1, 2..3, 4..5)
    // REFLECT-001 (ReflectMaterial.hpp). All zero = not classified, nothing below reads it.
    reflect0: vec4<f32>, // roughness, F0, metal, clear coat
    reflect1: vec4<f32>, // class id, clear-coat roughness, source id, debug view (0 = off)
};

// Material.normal_map.w bits.
const MATFLAG_INVERT_NORMAL_Y: u32 = 1u;
// DZ-003: this draw's material declared itself reflective (WGR_DRAW3D_REFLECTIVE) --
// DayZ's CalmWater family, and nothing else.
const MATFLAG_REFLECTIVE: u32 = 2u;
// WGR_DRAW3D_NIGHT_EMITTER: a recognised light fixture, exempt from the emissive_night fade.
const MATFLAG_NIGHT_EMITTER: u32 = 4u;
// MAT-051 (WGR_DRAW3D_GLASS): classic glass pane. Output alpha is floored so the pane still
// reads at normal incidence, where Fresnel gives ~F0 and an OFP-era 11%-alpha texture would
// otherwise vanish from the pilot seat. 0.18 is the retail tint's own average (46/255).
const MATFLAG_GLASS: u32 = 8u;
const GLASS_MIN_ALPHA: f32 = 0.18;
// RFG-164: the Fresnel curve of Reforger's window_glass.emat (FresnelBias, FresnelPower).
const GLASS_FRESNEL_BIAS: f32 = 0.05;
const GLASS_FRESNEL_POWER: f32 = 1.333;
// GLASS-DARK-OVERLAY (WGR_GLASS_DARK_OVERLAY, default on): MAT-051 recognises glass by the alpha
// histogram alone (LegacyGlass.hpp: no clear texels, mostly partial, mean alpha < 128). A shadow
// or dirt overlay laid over a wall -- a near-black texture at ~45 % alpha, e.g. the MGS2 Big Shell's
// w12b1_kage_01_ovl_alp (RGB 2,2,3) -- has exactly that histogram, so it got the glass sky-mirror
// and the alpha floor and read as milky blue-white glass instead of darkening the wall as GL33
// draws it. Glass is a light tint; no pane is authored black. So the texel's own colour (sRGB, max
// channel) decides how much of the MAT-051 glass treatment it keeps: none at or below 0.03
// (~8/255), all of it from 0.06 (~15/255) up. Every lighter pane keeps exactly what it had.
const GLASS_DARK_OVERLAY_LO: f32 = 0.03;
const GLASS_DARK_OVERLAY_HI: f32 = 0.06;
// MAT-052 second half (WGR_DRAW3D_COCKPIT): a first-person cockpit draw. shade() takes the
// FLAT scene ambient for these instead of the sky-dome irradiance -- an interior plate lit
// by the full outdoor sky washes to near-sky brightness and reads as a TRANSPARENT cockpit
// against the sky (fine against dark terrain), which is exactly the owner's report on the
// stock T72 and UH-60 alike.
const MATFLAG_COCKPIT: u32 = 16u;
const MATFLAG_NORMAL_RG: u32 = 128u;
const MATFLAG_SNOW_RECEIVER: u32 = 2048u;
const MATFLAG_GROUND_RECEIVER: u32 = 4096u;
// RFG-129: WGR_DRAW3D_BLEND_SECTION -- a back-to-front section not on a surface; see mod.rs.
const MATFLAG_BLEND_SECTION: u32 = 8192u;
const MATFLAG_BOOT_RELIEF: u32 = 16384u;
const MATFLAG_EARTH_SURFACE: u32 = 32768u;
// WGR_DRAW3D_GROVE_LEAF (GROVE-LOOK2): Grove's opaque leaf pieces are leaves although they have no alpha
// test -- the per-draw twin of gpu_driven.wgsl SECTION_GROVE_LEAF.
const MATFLAG_GROVE_LEAF: u32 = 65536u;
// TUNNEL-GLOW / TUNNEL-LAMPGLASS (WGR_DRAW3D_SHINING_GLOW / _LIGHT_GLOW_UNDERGROUND): lamp glass on
// the per-draw path -- a shining face without RVMAT, or an RVMAT light fixture capped at its family
// target. Under the ground (1 - cave_daylight) its emissive is blended toward the retained path's
// lamp-glass peak (gpu_driven.wgsl SHINING_GLOW_GAIN x 0.5 = 6); above ground nothing changes.
const MATFLAG_SHINING_GLOW: u32 = 131072u;
const MATFLAG_LIGHT_GLOW_UNDERGROUND: u32 = 262144u;
// ROAD-ASPHALT2 (WGR_DRAW3D_ROAD_ASPHALT, WGR_ROAD_ASPHALT2): a stock asphalt road section; shade_fragment lays the
// procedural wear (asphalt.wgsl) over its rebuilt asphalt and keeps its parallax to millimetres.
const MATFLAG_ROAD_ASPHALT: u32 = 524288u;
// MAT-LEGACY-RVMAT-SKINNED (WGR_DRAW3D_SPECULAR_MAP): an addon legacy section whose CfgTextureToMaterial RVMAT
// names an SMDI map; its slot rides in reflect1.z (gfx3d direct_reflect1) and its G scales the highlight like the
// retained path.
const MATFLAG_SPECULAR_MAP: u32 = 1048576u;
// the asphalt's relief in UV units of the road tile (9.1 m across u): ~8 mm
const ROAD_ASPHALT_POM_UV: f32 = 0.0009;
// ROAD-POM (WGR_ROAD_POM): the coarse aggregate's real relief, metres
const ROAD_POM_AGG_M: f32 = 0.015;
const LAMP_GLASS_PEAK: f32 = 6.0;

fn material_flags(m: Material) -> u32 {
    return u32(m.normal_map.w + 0.5);
}

// BEGIN_EARTH_GROUND_DETAIL_HELPERS
// Matched inverse chart: EarthSurfaceStream::NearPoint. The analytic gradient
// keeps the existing trilinear/anisotropic sampler's true pixel footprint.
fn earth_near_uv(uv: vec2<f32>) -> vec4<f32> {
    let q = 2.0 * uv - vec2<f32>(1.0);
    let denominator = vec2<f32>(0.25) + 0.75 * abs(q);
    return vec4<f32>(vec2<f32>(0.5) + 0.5 * q / denominator,
                     vec2<f32>(0.25) / (denominator * denominator));
}
// Three fixed world-metre bands, 24 bounded integer corner hashes total.
// High ECEF lattice coordinates stay separate from small local coordinates so
// neither Earth-sized float cancellation nor camera motion drives the grain.
fn earth_ground_hash(cell: vec3<i32>) -> f32 {
    let bits = bitcast<vec3<u32>>(cell);
    var h = (bits.x * 1597334677u) ^ (bits.y * 3812015801u) ^ (bits.z * 2798796415u);
    h = (h ^ (h >> 16u)) * 2246822519u;
    h = (h ^ (h >> 13u)) * 3266489917u;
    return f32((h ^ (h >> 16u)) & 65535u) / 65535.0;
}

fn earth_ground_noise(high: vec3<f32>, low: vec3<f32>, frequency: f32) -> vec4<f32> {
    let p = low * frequency;
    let cell = vec3<i32>(high * frequency) + vec3<i32>(floor(p));
    let f = fract(p);
    let s = f * f * (vec3<f32>(3.0) - 2.0 * f);
    let ds = 6.0 * f * (vec3<f32>(1.0) - f);
    var value = 0.0;
    var gradient = vec3<f32>(0.0);
    for (var z = 0; z < 2; z++) {
        for (var y = 0; y < 2; y++) {
            for (var x = 0; x < 2; x++) {
                let corner = earth_ground_hash(cell + vec3<i32>(x,y,z));
                let w = select(vec3<f32>(1.0) - s, s, vec3<bool>(x == 1,y == 1,z == 1));
                let dw = select(-ds, ds, vec3<bool>(x == 1,y == 1,z == 1));
                value += corner * w.x * w.y * w.z;
                gradient += corner * vec3<f32>(dw.x * w.y * w.z, w.x * dw.y * w.z, w.x * w.y * dw.z);
            }
        }
    }
    return vec4<f32>(value, gradient * frequency);
}

// ---- EARTH-SNOW (WGR_EARTH_SNOW=1; EngineWgpu::SubmitEarthHorizon packs reflect1.y): snow where the climate has it
// lying, after SmartImposter's shaders/snow.glsl (MIT, see THIRD_PARTY_NOTICES 1.11). KEEP es_climate_temp and
// es_snow_cover IN STEP with engine/Poseidon/World/Terrain/EarthClimateSnow.hpp (the objects' snowline, the trees).
fn es_blob(lat: f32, lon: f32, clat: f32, clon: f32, rlat: f32, rlon: f32) -> f32 {
    var dl = lon - clon;
    dl = dl - 360.0 * floor(dl / 360.0 + 0.5);
    let d = vec2<f32>((lat - clat) / rlat, dl / rlon);
    return exp(-dot(d, d));
}
// The mean air temperature (C) at a place: x now, y in its warmest month; winter_n 1 mid northern winter, -1 summer.
fn es_climate_temp(lat: f32, lon: f32, elev: f32, winter_n: f32) -> vec2<f32> {
    let sl = max(abs(sin(radians(lat))), 1.0e-6);
    let hemi = clamp(lat / 8.0, -1.0, 1.0);
    let winter = winter_n * hemi;
    let depth = (2.0 + 14.0 * pow(sl, 1.2)) * mix(0.55, 1.0, hemi * 0.5 + 0.5);
    let ann = 27.0 - 40.0 * pow(sl, 2.2)
            + 7.0 * es_blob(lat, lon, 55.0, 5.0, 16.0, 35.0)
            + 12.0 * es_blob(lat, lon, 33.0, 88.0, 7.0, 16.0)
            + 8.0 * es_blob(lat, lon, 40.0, -110.0, 9.0, 9.0)
            + 9.0 * es_blob(lat, lon, -19.0, -67.5, 8.0, 5.0);
    let dev = 9.0 * es_blob(lat, lon, 54.0, -2.0, 12.0, 16.0)
            + 16.0 * es_blob(lat, lon, 50.0, -127.0, 12.0, 8.0)
            - 8.0 * es_blob(lat, lon, 50.0, -98.0, 14.0, 26.0)
            - 10.0 * es_blob(lat, lon, 62.0, 110.0, 14.0, 40.0);
    let lapse = mix(0.0056, 0.0065, smoothstep(0.2, 0.6, sl)) * max(elev, 0.0);
    return vec2<f32>(ann - depth * winter + dev * max(winter, 0.0), ann + depth) - vec2<f32>(lapse);
}
// How much of the ground lies under snow: the season's where it is freezing now, the lasting where even the warmest
// month cannot melt it.
fn es_snow_cover(t: vec2<f32>) -> f32 {
    return max(1.0 - smoothstep(-2.5, 1.5, t.x), 1.0 - smoothstep(2.0, 5.5, t.y));
}
// Earth-fixed value noise in [0, 1]; `period` > 0 wraps the lattice (the tile mode's z19 units wrap every 256).
// PERF-EARTH-SNOW: every period the callers pass is a power of two (256 << k, / 2, / 4), where the two's-complement
// mask IS the non-negative modulo -- bit for bit the old ((c % p) + p) % p, without the four emulated integer
// divisions per lattice corner (48 per fbm) that were most of the snow's ALU. Other periods keep the division.
fn es_cell(c: vec2<i32>, period: i32) -> vec2<i32> {
    if (period <= 0) { return c; }
    if ((period & (period - 1)) == 0) { return c & vec2<i32>(period - 1); }
    return ((c % vec2<i32>(period)) + vec2<i32>(period)) % vec2<i32>(period);
}
fn es_vnoise(p: vec2<f32>, period: i32) -> f32 {
    let i = vec2<i32>(floor(p));
    let f = fract(p);
    let u = f * f * (3.0 - 2.0 * f);
    // the wrap is per axis: the four corners are two wrapped columns times two wrapped rows
    let i0 = es_cell(i, period);
    let i1 = es_cell(i + vec2<i32>(1, 1), period);
    let a = hex_hash(i0).x;
    let b = hex_hash(vec2<i32>(i1.x, i0.y)).x;
    let c = hex_hash(vec2<i32>(i0.x, i1.y)).x;
    let d = hex_hash(i1).x;
    return mix(mix(a, b, u.x), mix(c, d, u.x), u.y);
}
// three octaves; p already scaled to the first octave's lattice, `period` that lattice's wrap (0: none)
fn es_fbm(p: vec2<f32>, period: i32) -> f32 {
    var s = 0.0;
    var amp = 0.5;
    var q = p;
    var per = period;
    for (var o = 0; o < 3; o++) {
        s += amp * es_vnoise(q, per);
        q = q * 2.0;
        per = per * 2;
        amp *= 0.5;
    }
    return s / 0.875;
}

fn earth_ground_band(footprint: f32, frequency: f32, distance: f32) -> f32 {
    return (1.0 - smoothstep(0.12, 0.5, footprint * frequency)) *
        (1.0 - smoothstep(25.0, 180.0, distance));
}

struct EarthGroundDetailSample { normal: vec3<f32>, reflectance: f32, };
fn earth_ground_detail(absolute: vec3<f32>, normal: vec3<f32>, footprint: f32, distance: f32,
                       high: vec3<f32>, low: vec3<f32>) -> EarthGroundDetailSample {
    var result: EarthGroundDetailSample;
    result.normal = normal;
    result.reflectance = 1.0;
    if (distance >= 180.0) { return result; }
    let up = normalize(high + low);
    let east = normalize(vec3<f32>(-up.z, 0.0, up.x));
    let north = cross(east, up);
    let local = absolute - vec3<f32>(6400.0,0.0,6400.0);
    let p = low + east * local.x + up * local.y + north * local.z;
    let coarse = earth_ground_noise(high, p, 0.125);
    let middle = earth_ground_noise(high, p, 1.0);
    let fine = earth_ground_noise(high, p, 8.0);
    let weights = vec3<f32>(earth_ground_band(footprint,0.125,distance),
        earth_ground_band(footprint,1.0,distance),earth_ground_band(footprint,8.0,distance));
    result.reflectance = 1.0 + dot((vec3<f32>(coarse.x,middle.x,fine.x) * 2.0 - vec3<f32>(1.0)) * weights,
        vec3<f32>(0.12,0.09,0.04));
    let gradient = coarse.yzw * (0.12 * weights.x) + middle.yzw * (0.035 * weights.y) + fine.yzw * (0.004 * weights.z);
    let local_gradient = vec3<f32>(dot(gradient,east),dot(gradient,up),dot(gradient,north));
    result.normal = normalize(normal - (local_gradient - normal * dot(local_gradient,normal)));
    return result;
}
// Sunlight transmittance down to a point of the globe whose local sun height (cosine of the
// zenith angle) is `mu`: the Rayleigh, Mie and ozone columns of the sky's default atmosphere
// (Engine::SkySettings), each along a Chapman-like air mass that is 1/mu overhead and finite
// (~sqrt(pi R / 2H)) on the horizon. A few exps, evaluated only for the Earth surface.
fn earth_air_mass(mu: f32, horizon: f32) -> f32 {
    return 1.0 / max(mu + exp(-max(mu, -0.05) * horizon * 0.6) / horizon, 1e-3);
}
fn earth_sun_transmittance(mu: f32, altitude: f32) -> vec3<f32> {
    let h = max(altitude, 0.0);
    let rayleigh = vec3<f32>(5.8e-6, 13.5e-6, 33.1e-6) * 8000.0 * exp(-h / 8000.0) * earth_air_mass(mu, 35.4);
    let mie = 6.0e-6 * 1.11 * 1200.0 * exp(-h / 1200.0) * earth_air_mass(mu, 91.0);
    let ozone = vec3<f32>(0.650e-6, 1.881e-6, 0.085e-6) * 25000.0 * earth_air_mass(mu, 9.0);
    return exp(-(rayleigh + vec3<f32>(mie) + ozone));
}
// END_EARTH_GROUND_DETAIL_HELPERS

#ifdef WHOLE_WORLD
// --- FABLEFLIGHT WP2: Whole World ground materials that keep the satellite colour --------------------------------
// Portions ported from FableFlight (c) 2026 Rolandjg, MIT; see THIRD_PARTY_NOTICES.md (terrain.wgsl "ground":
// the photo-colour classification of unmapped ground, and the colour rule "layer colour relative to the
// layer's mean, multiplied onto the photo").
// The atlas (assets/earth/ground/earth_ground_layers.png, scripts/Prepare-EarthGroundMaterials.py): 4 x 4 tiles;
// layer i at column i % 4, rows 2 (i / 4) (detail rgb / 2, height) and 2 (i / 4) + 1 (normal xy, cavity / 2).
// The detail has mean 1, so from a distance the photo is unchanged. Tiled in web-mercator z19 tile units (the
// tile pyramid's own coordinate): continuous over the planet, so an origin rebase does not move it.
// Anti-tiling without a hex lattice: every cell of two texture repeats takes one of the eight square symmetries
// and its own offset, four cells blended by sharpened bilinear weights times height. Cells are INTEGER, so the
// pattern repeats exactly with the 256-tile wrap of the coordinate (the hex lattice's irrational skew left a
// seam on every wrap line, ~12 km apart at 52 N). The latitude scale steps in powers of two (so the wrap stays
// exact) and cross-fades over +-1.4 degrees of latitude at each step instead of switching.
// Switched on per draw (EngineWgpu: WGR_EARTH_GROUND_MATERIALS, on by default; =0 off): the atlas rides the
// draw's earth_material_texture_id, which the renderer packs into local_specular.w.
struct EgmTap {
    d: vec4<f32>, // detail rgb (mean 1), height
    s: vec2<f32>, // the height field's slope (east, north) at strength 1
    cav: f32,
    sh: f32,      // EARTH-GROUND-POM: the relief's self-shadow on the visible point, 0..1 (0 without the march)
    po: f32,      // EARTH-GROUND-POM: how far the march moved the visible point (m; the debug view)
};
// EARTH-GROUND-POM's mode this draw (EngineWgpu::SubmitEarthHorizon, light_ambient.w - 1): bit 0 the 2026-11-29 relief
// (deeper, farther, firmer self-shadow), bit 1 the debug view, bit 2 WW-GROUND-POM (v2 depth and reach, old shadow).
// Set by the fragment before earth_ground_materials.
var<private> egm_relief_mode: u32 = 1u;
#ifdef EARTH_SAND_SEAS
// EARTH-SAND-SEAS (WGR_EARTH_SAND_SEAS=1; SI-DEEP-AUDIT WP10), after SmartImposter's dem.rs SAND_SEAS / sand_sea (MIT,
// THIRD_PARTY_NOTICES 1.11e): WorldCover has an erg as "bare", like a gravel plain, and where the dunes are is not in
// the data, so the great sand seas are listed: centre (lat, lon), half-extent (degrees of latitude, of longitude) and
// their sand's LINEAR albedo (a Munsell 2.5YR 5/8 red sand is 0.50, 0.165, 0.058 -- values that look right as screen
// colours are far too grey). Set by the caller before earth_ground_materials: rgb the sand, w how far in (0 .. 1).
var<private> egm_sand: vec4<f32> = vec4<f32>(0.0);
const EARTH_SAND_SEA_EXTENT = array<vec4<f32>, 24>(
    vec4<f32>(-24.9, 15.3, 2.4, 1.0),
    vec4<f32>(20.0, 50.5, 4.6, 6.2),
    vec4<f32>(28.3, 41.0, 1.4, 2.6),
    vec4<f32>(21.9, 58.8, 0.9, 0.55),
    vec4<f32>(31.0, 7.5, 2.0, 2.6),
    vec4<f32>(30.3, 0.8, 1.4, 2.6),
    vec4<f32>(26.5, -3.5, 2.0, 3.2),
    vec4<f32>(31.15, -4.0, 0.2, 0.15),
    vec4<f32>(27.3, 12.0, 0.9, 2.1),
    vec4<f32>(24.8, 13.2, 1.2, 1.4),
    vec4<f32>(26.5, 26.0, 2.6, 1.4),
    vec4<f32>(18.5, 12.5, 1.9, 2.6),
    vec4<f32>(38.9, 82.5, 1.7, 5.2),
    vec4<f32>(40.0, 102.3, 0.9, 1.3),
    vec4<f32>(30.0, 59.2, 0.8, 0.6),
    vec4<f32>(-25.5, 137.5, 1.6, 1.9),
    vec4<f32>(32.0, -114.2, 0.45, 0.75),
    vec4<f32>(32.95, -115.1, 0.28, 0.28),
    vec4<f32>(32.82, -106.28, 0.2, 0.15),
    vec4<f32>(37.75, -105.55, 0.07, 0.08),
    vec4<f32>(36.6, -117.1, 0.04, 0.05),
    vec4<f32>(-2.55, -43.0, 0.25, 0.45),
    vec4<f32>(-14.3, -75.72, 0.55, 0.22),
    vec4<f32>(40.0, 93.2, 0.55, 1.7));
const EARTH_SAND_SEA_COLOUR = array<vec3<f32>, 24>(
    vec3<f32>(0.5, 0.165, 0.058), // Namib Sand Sea,
    vec3<f32>(0.52, 0.235, 0.088), // Rub' al Khali,
    vec3<f32>(0.5, 0.2, 0.078), // An Nafud,
    vec3<f32>(0.5, 0.245, 0.1), // Wahiba Sands,
    vec3<f32>(0.57, 0.35, 0.155), // Grand Erg Oriental,
    vec3<f32>(0.57, 0.34, 0.15), // Grand Erg Occidental,
    vec3<f32>(0.57, 0.35, 0.155), // Erg Chech, Erg Iguidi,
    vec3<f32>(0.55, 0.25, 0.09), // Erg Chebbi,
    vec3<f32>(0.56, 0.31, 0.13), // Idehan Ubari,
    vec3<f32>(0.56, 0.3, 0.125), // Idehan Murzuq,
    vec3<f32>(0.6, 0.41, 0.21), // Great Sand Sea,
    vec3<f32>(0.57, 0.35, 0.16), // Tenere, Erg of Bilma,
    vec3<f32>(0.42, 0.34, 0.22), // Taklamakan,
    vec3<f32>(0.48, 0.34, 0.19), // Badain Jaran,
    vec3<f32>(0.45, 0.3, 0.16), // Rig-e Yalan (Lut),
    vec3<f32>(0.38, 0.09, 0.04), // Simpson Desert,
    vec3<f32>(0.5, 0.36, 0.21), // Gran Desierto de Altar,
    vec3<f32>(0.5, 0.36, 0.21), // Algodones Dunes,
    vec3<f32>(0.72, 0.72, 0.69), // White Sands (gypsum),
    vec3<f32>(0.4, 0.31, 0.21), // Great Sand Dunes,
    vec3<f32>(0.5, 0.4, 0.26), // Mesquite Flat,
    vec3<f32>(0.7, 0.68, 0.6), // Lencois Maranhenses,
    vec3<f32>(0.55, 0.41, 0.25), // Ica (Huacachina),
    vec3<f32>(0.5, 0.4, 0.27), // Kumtag
);
// The sand sea a place lies in: its sand's colour and how far in (0 outside, 1 from 15 % of the way in).
fn earth_sand_sea(lat_deg: f32, lon_deg: f32) -> vec4<f32> {
    var best = vec4<f32>(0.0);
    if (lat_deg < -28.0 || lat_deg > 42.0) { return best; }
    for (var i = 0; i < 24; i++) {
        let e = EARTH_SAND_SEA_EXTENT[i];
        let d = length(vec2<f32>((lat_deg - e.x) / e.z, (lon_deg - e.y) / e.w));
        let k = smoothstep(0.0, 1.0, (1.0 - d) / 0.15);
        if (k > best.w) { best = vec4<f32>(EARTH_SAND_SEA_COLOUR[i], k); }
    }
    return best;
}
#endif
fn egm_tile(slot: u32, layer: u32, row: u32, uv: vec2<f32>, gx: vec2<f32>, gy: vec2<f32>) -> vec4<f32> {
    let cell = vec2<f32>(f32(layer % 4u), f32(row + 2u * (layer / 4u)));
    // EARTH-GROUND3: the atlas is 4 x 4 tiles, or 4 x 8 with layers 8..15 stacked under it (EngineWgpu
    // EarthGroundMaterials); the tile height in uv follows from the texture's own size
    let dim = vec2<f32>(textureDimensions(textures[slot], 0));
    let sc = vec2<f32>(0.25, 0.25 * dim.x / dim.y);
    // 4 texels of inset at each tile edge: bilinear and the first mips never read the neighbour
    let a = (cell + vec2<f32>(0.0078125) + fract(uv) * 0.984375) * sc;
    return textureSampleGrad(textures[slot], samplers[0], a, gx * 0.984375 * sc, gy * 0.984375 * sc);
}
// the eight symmetries of the square: bit 0 transpose, bit 1 mirror x, bit 2 mirror y (orthogonal: inverse = undo)
fn egm_sym(p: vec2<f32>, d: u32) -> vec2<f32> {
    var q = p;
    if ((d & 1u) != 0u) { q = q.yx; }
    if ((d & 2u) != 0u) { q.x = -q.x; }
    if ((d & 4u) != 0u) { q.y = -q.y; }
    return q;
}
fn egm_sym_inv(p: vec2<f32>, d: u32) -> vec2<f32> {
    var q = p;
    if ((d & 4u) != 0u) { q.y = -q.y; }
    if ((d & 2u) != 0u) { q.x = -q.x; }
    if ((d & 1u) != 0u) { q = q.yx; }
    return q;
}
// the cell's symmetry: any of the eight, except for the strata scans (EARTH-GROUND3 cliff 10, lichen rock 13),
// which are only mirrored so their bands stay parallel from cell to cell
fn egm_sym_pick(layer: u32, r: f32) -> u32 {
    if (layer == 10u || layer == 13u || layer == 17u) { return u32(r * 3.999) << 1u; }
    return u32(r * 7.999);
}
// one cell's sample at st: its symmetry and offset from the cell's hash (cells wrap with `period`)
fn egm_cell(slot: u32, layer: u32, st: vec2<f32>, cell: vec2<i32>, period: i32, gx: vec2<f32>, gy: vec2<f32>,
            normals: bool) -> EgmTap {
    let wrapped = vec2<i32>(((cell.x % period) + period) % period, ((cell.y % period) + period) % period);
    let r = hex_hash(wrapped + vec2<i32>(i32(layer) * 7919));
    let d = egm_sym_pick(layer, r.x);
    let uv = egm_sym(st, d) + r;
    let rgx = egm_sym(gx, d);
    let rgy = egm_sym(gy, d);
    let top = egm_tile(slot, layer, 0u, uv, rgx, rgy);
    var o: EgmTap;
    o.d = vec4<f32>(top.rgb * 2.0, top.a);
    o.s = vec2<f32>(0.0);
    o.cav = 1.0;
    o.sh = 0.0;
    o.po = 0.0;
    if (normals) {
        let bottom = egm_tile(slot, layer, 1u, uv, rgx, rgy);
        // the GL normal map's y points up the image, which is -uv.y here (uv.y = north): back into (east, north)
        let xy = vec2<f32>(bottom.r * 2.0 - 1.0, -(bottom.g * 2.0 - 1.0));
        let z = sqrt(max(1.0 - dot(xy, xy), 0.04));
        o.s = egm_sym_inv(-xy / z, d);
        o.cav = bottom.b * 2.0;
    }
    return o;
}
// The height of the cell that dominates st (parallax search: one tap a step)
fn egm_height(slot: u32, layer: u32, st: vec2<f32>, period: i32, gx: vec2<f32>, gy: vec2<f32>) -> f32 {
    let c = floor(st * 0.5);
    let cell = vec2<i32>(c);
    let r = hex_hash(vec2<i32>(((cell.x % period) + period) % period, ((cell.y % period) + period) % period) + vec2<i32>(i32(layer) * 7919));
    let d = egm_sym_pick(layer, r.x);
    return egm_tile(slot, layer, 0u, egm_sym(st, d) + r, egm_sym(gx, d), egm_sym(gy, d)).a;
}
// one layer: four cells of two repeats, sharpened bilinear weights times height; taps under 2 % skipped
fn egm_layer(slot: u32, layer: u32, st: vec2<f32>, period: i32, gx: vec2<f32>, gy: vec2<f32>, normals: bool) -> EgmTap {
    let c = st * 0.5 - vec2<f32>(0.5);
    let base = floor(c);
    let f = c - base;
    let b = vec2<i32>(base);
    let wx = vec2<f32>(1.0 - f.x, f.x);
    let wy = vec2<f32>(1.0 - f.y, f.y);
    var acc: EgmTap;
    acc.d = vec4<f32>(0.0);
    acc.s = vec2<f32>(0.0);
    acc.cav = 0.0;
    acc.sh = 0.0;
    acc.po = 0.0;
    var total = 0.0;
    // the strongest cell's sharpened weight: taps under 2 % of it are skipped (never all four)
    let m = max(wx.x, wx.y) * max(wy.x, wy.y);
    let wmax = m * m * m * m;
    for (var k = 0u; k < 4u; k++) {
        let i = k & 1u;
        let j = k >> 1u;
        var w = wx[i] * wy[j];
        w = w * w * w * w; // sharpened: most pixels see one cell
        if (w < 0.02 * wmax) { continue; }
        let t = egm_cell(slot, layer, st, b + vec2<i32>(i32(i), i32(j)), period, gx, gy, normals);
        w = w * (t.d.a + 0.05);
        acc.d += t.d * w;
        acc.s += t.s * w;
        acc.cav += t.cav * w;
        total += w;
    }
    if (total <= 0.0) {
        acc.d = vec4<f32>(1.0, 1.0, 1.0, 0.5); // neutral: the photo as it is
        acc.cav = 1.0;
        return acc;
    }
    let inv = 1.0 / total;
    acc.d *= inv;
    acc.s *= inv;
    acc.cav *= inv;
    return acc;
}
// Repeats of a layer per z19 tile at the equator: 2.4 m grass, soil, sand; 4.8 m rock, asphalt
fn egm_base_repeats(layer: u32) -> f32 {
    if (layer == 5u) { return 16.0; } // EARTH-GROUND2 forest floor: a 3 m scan
    if (layer == 6u) { return 24.0; } // paving: a 2 m scan
    // EARTH-GROUND3 (8 moss, 9 dry grass, 10 cliff, 11 snow, 12 scree, 13 lichen rock, 14 pebbles, 15 wet grass)
    // EARTH-MATERIAL-GROUND round 3: 16 glacier ice, 17 snow cliff (Megascans Icelandic Glacier, Snow Cliff; their
    // CC0 stand-ins the snow and cliff scans), 18..19 spare
    // (a switch, not a local array: a runtime index into a function-scope array puts it in scratch memory, on
    // every pixel of the material ground that reads it)
    switch (layer) {
        case 8u, 9u, 15u: { return 32.0; }
        case 10u, 13u, 17u: { return 16.0; }
        case 11u, 12u: { return 24.0; }
        case 14u: { return 40.0; }
        case 16u: { return 12.0; }
        default: {}
    }
    return select(32.0, 16.0, layer == 2u || layer == 3u);
}
// EARTH-GROUND2 (WGR_EARTH_GROUND2=1): layers 5 forest floor (polyhaven forest_leaves_02) and 6 paving
// (cobblestone_floor_08) in the atlas's row 2..3, columns 1..2; the cover classes of the second class tile
// (column 3, row 2: forest, cropland, built-up, grassland) choose them.
struct EarthGroundMaterial {
    k: vec3<f32>,     // multiplier onto the photo's linear colour
    slope: vec2<f32>, // added relief (east, north)
    offset: vec2<f32>, // parallax shift of the tile coordinate (z19 tiles), for the caller's own samples
    sun: f32,         // EARTH-GROUND-POM: the relief's self-shadow as a factor on the direct sun (1 = none)
    own: vec3<f32>,   // EARTH-GROUND3: the layer's own linear albedo (scan detail times its equalised colour)
    own_w: f32,       // how much of it replaces the photo (0 = the photo times k, as before)
    pom_dbg: vec3<f32>, // EARTH-GROUND-POM debug view: r the march's shift (30 cm = 1), g its self-shadow, b 1 where it ran
};
#ifdef EARTH_GROUND_POM
// v2: the heights a ray reads all come from the cell it starts in (its symmetry and offset; the tile repeats
// seamlessly), not from whichever cell dominates each tap: the switch between cells is a cliff in the height
// field, and the self-shadow drew every cell border as a line (debug view, 2026-11-29)
struct EgmCell {
    d: u32,
    r: vec2<f32>,
};
fn egm_cell_at(layer: u32, st: vec2<f32>, period: i32) -> EgmCell {
    let cell = vec2<i32>(floor(st * 0.5));
    var o: EgmCell;
    o.r = hex_hash(vec2<i32>(((cell.x % period) + period) % period, ((cell.y % period) + period) % period) + vec2<i32>(i32(layer) * 7919));
    o.d = egm_sym_pick(layer, o.r.x);
    return o;
}
fn egm_pom_h(slot: u32, layer: u32, p: vec2<f32>, period: i32, ix: vec2<f32>, iy: vec2<f32>, c: EgmCell, v2: bool) -> f32 {
    if (!v2) { return egm_height(slot, layer, p, period, ix, iy); }
    return egm_tile(slot, layer, 0u, egm_sym(p, c.d) + c.r, egm_sym(ix, c.d), egm_sym(iy, c.d)).a;
}
// EARTH-GROUND-POM (2026-11-21, owner rule: parallax on every relief surface): the island ground's march
// (terrain.wgsl gp_pom_hx: GROUND-POM, -GRAZE, the self-shadow) on the Earth layers' own heights. It replaces the
// six-step linear search that stopped at the first tap above the ray, started at the top of the relief (so the
// whole texture slid by the full depth) and cast no shadow. The heights are read at the footprint's SHORT axis
// mip, as there: the anisotropic long axis averaged the relief flat a few metres out. The plane is mid-depth, so
// the visible point moves both ways and the mean texture stays where it was. WGR_EARTH_GROUND_POM=0: the old search.
// st: the layer's texture point (repeats), per_m: repeats per metre, S_in: relief depth (m, already faded),
// view: unit vector toward the camera, sun_to: toward the sun (x east, y up, z north). Returns (st offset, shadow).
fn egm_pom(slot: u32, layer: u32, st: vec2<f32>, period: i32, gx: vec2<f32>, gy: vec2<f32>, per_m: f32,
           S_in: f32, view: vec3<f32>, sun_to: vec3<f32>) -> vec3<f32> {
    let fs = max(min(length(gx), length(gy)) * 1.41421356, 1e-7);
    let ix = vec2<f32>(fs, 0.0);
    let iy = vec2<f32>(0.0, fs);
    let k_raw = view.y;
    let k = max(k_raw, 0.22);
    // WW-GROUND-POM (mode bit 2, WGR_EARTH_GROUND_POM_WW; default on): v2's depths, reach and steps with the old,
    // hard self-shadow -- the relief shows to 25 m without v2's soft shadow darkening the whole ground
    let v2 = (egm_relief_mode & 5u) != 0u;
    // GROUND-POM-GRAZE: full depth looking down, the top 3 cm still at a standing eye's 15 m. v2 (2026-11-29): a
    // standing eye's 10..30 m has k_raw 0.17..0.06, where the old floor left 3 cm of relief at most -- below a pixel
    // there; the floor is now the top 8 cm, kept to k_raw 0.05 (the curtains the fade exists for came from the TALL
    // depth over few steps: v2 also takes up to 32 steps at grazing)
    var S = max(S_in * smoothstep(0.03, 0.26, k_raw), min(S_in, 0.03) * smoothstep(0.02, 0.07, k_raw));
    var n_max = 24.0;
    if (v2) {
        S = max(S_in * smoothstep(0.03, 0.2, k_raw), min(S_in, 0.08) * smoothstep(0.012, 0.05, k_raw));
        n_max = 32.0;
    }
    if (S <= 1e-4) { return vec3<f32>(0.0); }
    let dir = -vec2<f32>(view.x, view.z) / k * per_m; // texture travel per metre of depth, away from the eye
    let n = clamp(floor(mix(n_max, 8.0, clamp(k, 0.0, 1.0))), 6.0, n_max);
    let step_d = S / n;
    let c0 = egm_cell_at(layer, st, period);
    var d_prev = 0.0;
    var d = 0.0;
    var hit = S;
    var found = false;
    for (var i = 0u; i < 34u; i++) {
        let hd = (1.0 - egm_pom_h(slot, layer, st + (d - 0.5 * S) * dir, period, ix, iy, c0, v2)) * S;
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
            let hd = (1.0 - egm_pom_h(slot, layer, st + (mid - 0.5 * S) * dir, period, ix, iy, c0, v2)) * S;
            if (mid >= hd) { hi = mid; } else { lo = mid; }
        }
        hit = 0.5 * (lo + hi);
    }
    let off = (hit - 0.5 * S) * dir;
    // self-shadow: up the sun ray from the hit, four taps; occluded where the relief stands above it
    var sh = 0.0;
    if (sun_to.y > 0.02 && hit > 0.002 * S) {
        let ldir = vec2<f32>(sun_to.x, sun_to.z) / max(sun_to.y, 0.12) * per_m;
        // v2: six taps up the sun ray over the whole relief above the hit, and a soft edge: relief that comes within
        // a fifth of the depth of the ray already shades (a penumbra), so a sun higher than the scans' slopes -- most
        // of the day: their relief is a few cm over tens of cm, and no ray was ever blocked (the 2026-11-29 debug view
        // showed shadow only on cell borders) -- still models every clod and pebble on its far side
        if ((egm_relief_mode & 1u) != 0u) {
            for (var j = 1u; j <= 6u; j++) {
                let rise = hit * (f32(j) - 0.5) / 6.0;
                let hd = (1.0 - egm_pom_h(slot, layer, st + off + rise * ldir, period, ix, iy, c0, true)) * S;
                let occ = (hit - rise - hd) / S;
                sh = max(sh, smoothstep(-0.2, 0.12, occ) * (1.0 - 0.5 * f32(j) / 8.0));
            }
        } else {
            for (var j = 1u; j <= 4u; j++) {
                let rise = hit * (f32(j) - 0.5) * 0.25;
                let hd = (1.0 - egm_height(slot, layer, st + off + rise * ldir, period, ix, iy)) * S;
                sh = max(sh, (hit - rise - hd) / S * 6.0 * (1.0 - 0.15 * f32(j)));
            }
        }
    }
    return vec3<f32>(off, clamp(sh, 0.0, 1.0));
}
// relief depth (m) per layer: grass, soil, rock, paved, sand
fn egm_pom_depth(layer: u32) -> f32 {
    // 8..15 EARTH-GROUND3: the sets' displacement maps (Prepare-EarthGround3.py) at their scans' relief
    var depth = array<f32, 20>(0.03, 0.06, 0.08, 0.015, 0.035, 0.05, 0.02, 0.0,
                               0.035, 0.04, 0.12, 0.03, 0.08, 0.07, 0.06, 0.035, 0.04, 0.10, 0.03, 0.03);
    // v2 (2026-11-29): the scans' own relief over their repeat (a 1.5..3 m tile of clods, stones, litter and
    // gravel stands 8..25 cm, not 3..8): the old depths moved the visible point by less than a pixel past ~3 m
    var depth2 = array<f32, 20>(0.06, 0.13, 0.18, 0.025, 0.07, 0.11, 0.05, 0.0,
                                0.07, 0.08, 0.25, 0.05, 0.16, 0.15, 0.13, 0.07, 0.08, 0.22, 0.05, 0.05);
    if ((egm_relief_mode & 5u) != 0u) { return depth2[min(layer, 19u)]; }
    return depth[min(layer, 19u)];
}
#endif
// One layer at one latitude scale, with parallax.
fn egm_scaled(slot: u32, layer: u32, t: vec2<f32>, scale: f32, dx: vec2<f32>, dy: vec2<f32>, view: vec3<f32>,
              metres_per_tile: f32, distance: f32, sun_to: vec3<f32>) -> EgmTap {
    let rep = egm_base_repeats(layer) * scale;
    let period = i32(round(256.0 * rep * 0.5)); // cells of two repeats over the 256-tile wrap
    var st = t * rep;
    let gx = dx * rep;
    let gy = dy * rep;
#ifdef EARTH_GROUND_POM
    // full depth to 15 m, gone by 30 m (a standing eye sees it as far as the island ground's)
    // v2: full depth to 25 m, gone by 40 m (the owner's 1..30 m); the old: full to 15 m, gone by 30 m
    var pom_sh = 0.0;
    var pom_po = 0.0;
    let v2 = (egm_relief_mode & 5u) != 0u; // (WW-GROUND-POM: bit 2 takes v2's reach too)
    let pom_full = select(15.0, 25.0, v2);
    let pom_end = select(30.0, 40.0, v2);
    if (distance < pom_end) {
        let S = egm_pom_depth(layer) * (1.0 - smoothstep(pom_full, pom_end, distance));
        let r = egm_pom(slot, layer, st, period, gx, gy, rep / metres_per_tile, S, view, sun_to);
        st += r.xy;
        pom_sh = r.z * (1.0 - smoothstep(pom_end - 10.0, pom_end, distance));
        pom_po = length(r.xy) / max(rep / metres_per_tile, 1e-6);
    }
    var tap = egm_layer(slot, layer, st, period, gx, gy, distance < 90.0);
    tap.sh = pom_sh;
    tap.po = pom_po;
    return tap;
#else
    // parallax (owner rule: on every relief surface): a short linear search along the view, near ground only
    if (distance < 25.0) {
        let depth = select(0.04, 0.025, layer == 0u || layer == 4u); // metres of relief
        let toward = vec2<f32>(view.x, view.z) / max(view.y, 0.25);
        let total = toward * depth * rep / metres_per_tile * (1.0 - smoothstep(12.0, 25.0, distance));
        var level = 1.0;
        var cur = st;
        for (var i = 0; i < 6; i++) {
            if (egm_height(slot, layer, cur, period, gx, gy) >= level) { break; }
            cur -= total / 6.0;
            level -= 1.0 / 6.0;
        }
        st = cur;
    }
    return egm_layer(slot, layer, st, period, gx, gy, distance < 90.0);
#endif
}
// photo: the imagery's sRGB colour; t: mercator position in z19 tiles (x east, y NORTH), wrapped; lat: radians;
// up: the ground normal's vertical component; dx, dy: t's screen derivatives; view: unit vector toward the
// camera (x east, y up, z north).
// classes: ESA WorldCover over the near patch as layer weights (grass, soil, paved, bare; EngineWgpu
// SetEarthGroundClasses), zero where unknown.
// EARTH-GROUND2: ground2 on; classes2 the second class tile (forest, cropland, built-up, grassland); wxz the absolute
// world position (the layer edges' noise).
fn earth_ground_materials(slot: u32, photo: vec3<f32>, t: vec2<f32>, lat: f32, up: f32,
                          dx: vec2<f32>, dy: vec2<f32>, view: vec3<f32>, distance: f32,
                          classes: vec4<f32>, sun_to: vec3<f32>, ground2: bool, classes2: vec4<f32>,
                          wxz: vec2<f32>, ground3: bool, bio: vec4<f32>, alt: f32, nrm: vec3<f32>,
                          dwx: vec3<f32>, dwy: vec3<f32>) -> EarthGroundMaterial {
    var o: EarthGroundMaterial;
    o.k = vec3<f32>(1.0);
    o.slope = vec2<f32>(0.0);
    o.offset = vec2<f32>(0.0);
    o.sun = 1.0;
    o.own = vec3<f32>(0.0);
    o.own_w = 0.0;
    o.pom_dbg = vec3<f32>(0.0);
    // EARTH-GROUND2 carries the layers twice as far (the cover-driven layers are what it is for)
    let fade = select(1.0 - smoothstep(110.0, 220.0, distance), 1.0 - smoothstep(160.0, 320.0, distance), ground2);
    if (fade <= 0.0) { return o; }
    // FableFlight's unmapped-ground rule (terrain.wgsl "ground", default case): lawn where the photo is green,
    // paving where it is grey, bare earth otherwise; plus pale warm ground as sand and steep ground as rock.
    let sum = photo.r + photo.g + photo.b + 0.02;
    let gex = (2.0 * photo.g - photo.r - photo.b) / sum;
    let lum = sum / 3.0;
    let veg = clamp(gex * 9.0 - 0.1, 0.0, 1.0) * (1.0 - smoothstep(0.35, 0.6, lum));
    let grey = 1.0 - smoothstep(0.03, 0.09, (photo.r - photo.b) / sum);
    let pale = smoothstep(0.38, 0.52, lum) * (1.0 - grey);
    let steep = smoothstep(0.82, 0.62, up);
    var w = array<f32, 16>(veg, (1.0 - veg) * (1.0 - grey) * (1.0 - pale), 0.0, (1.0 - veg) * grey, (1.0 - veg) * pale,
                           0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0);
    // WorldCover's class leads where it is known (FableFlight's mask leads the same way); the photo still
    // tells green from bare inside a class, and pale from dark
    let known = classes.r + classes.g + classes.b + classes.a;
    if (known > 0.1) {
        let k = classes / known;
        w[0] = 0.65 * k.r + 0.35 * w[0];
        w[1] = 0.65 * k.g + 0.35 * w[1];
        w[3] = 0.65 * k.b + 0.35 * w[3];
        w[4] = 0.65 * k.a * pale + 0.35 * w[4];
        w[2] = 0.65 * k.a * (1.0 - pale);
    }
    var n_layers = 5u;
    if (ground2) {
        // EARTH-GROUND2, after SmartImposter's ground (README "Ground": cover-driven layers, edges broken by noise at
        // several scales): forest floor under the tree cover, cropland as tilled soil with the photo's green as its
        // crop, built-up ground as asphalt and paving by the photo's grey (lawns stay grass), grassland as grass
        n_layers = 7u;
        let k2 = classes2;
        let forest = k2.r;
        let crop = k2.g;
        let built = k2.b;
        let grass = k2.a;
        if (forest + crop + built + grass > 0.1) {
            let total = forest + crop + built + grass;
            let f = forest / total;
            let c = crop / total;
            let u = built / total;
            let g = grass / total;
            w[5] = 0.8 * f;
            w[0] = w[0] * (1.0 - 0.8 * f) * (1.0 - 0.5 * c) + 0.5 * g * veg;
            w[1] = w[1] * (1.0 - 0.8 * f) + 0.6 * c * (1.0 - veg);
            w[0] = w[0] + 0.6 * c * veg;
            // built-up: dark grey is asphalt, pale grey is paving (squares, walks, yards); both arms used to resolve
            // built-up ground to asphalt alike, so GROUND2 changed nothing in towns
            let dark = 1.0 - smoothstep(0.30, 0.45, lum);
            w[3] = w[3] * (1.0 - 0.8 * f) * (1.0 - 0.8 * u) + 0.7 * u * grey * dark;
            w[6] = 0.8 * u * grey * (1.0 - dark) * (1.0 - veg);
        }
        // the edges: every weight wobbles with its own noise at ~16 m and ~3 m, so the layers interleave naturally
        for (var i = 0u; i < 7u; i++) {
            let o = vec2<f32>(f32(i) * 37.0, f32(i) * 11.0);
            w[i] *= 0.55 + 0.6 * er2_noise(wxz / 16.0 + o) + 0.3 * er2_noise(wxz / 3.1 - o);
        }
    }
    // EARTH-GROUND3, after SmartImposter's ground (MIT; tri.rchit / globe.rchit groundMaterial, see
    // THIRD_PARTY_NOTICES.md): the layers from a biome mask (EngineWgpu SetEarthGroundClasses rgba3: canopy cover,
    // water proximity, curvature, wet soil) and the landform -- leaf litter under closed canopy, moss on wet ground
    // and under scattered trees, grass and dry grass in the open (dry on convex, sun-facing ground, lush in
    // hollows), rock where it is too steep for soil, scree and snow by altitude, pebbles, mud and wet grass along
    // the water; edges broken by noise at ~3, 16 and 80 m. Built-up and cropland keep GROUND2's layers.
    var mud = 0.0;
    var g3_low = 0.0;
    var g3_n = vec4<f32>(0.5);
    if (ground3) {
        n_layers = 16u;
        let nA = er2_noise(wxz / 3.1 + vec2<f32>(3.7, 1.3)) * 0.6 + er2_noise(wxz / 1.4) * 0.4;
        let nB = er2_noise(wxz / 16.0 + vec2<f32>(17.0, 5.0)) * 0.65 + er2_noise(wxz / 7.0 + vec2<f32>(9.0)) * 0.35;
        let nC = er2_noise(wxz / 80.0 + vec2<f32>(41.0, 23.0)) * 0.65 + er2_noise(wxz / 35.0 + vec2<f32>(2.0)) * 0.35;
        let nD = er2_noise(wxz / 24.0 + vec2<f32>(93.0, 61.0));
        let slope = 1.0 - up;
        let canopy = bio.r;
        let water = bio.g;
        let curv = bio.b * 2.0 - 1.0; // > 0 convex
        let wetsoil = bio.a;
        // altitude zones: a treeline by latitude (Alps ~1900 m, Scandinavia ~700 m), SmartImposter's bands above it
        let alat = abs(lat) * 57.29578;
        let tl = 1900.0 - 48.0 * clamp(alat - 45.0, 0.0, 25.0) + 30.0 * clamp(45.0 - alat, 0.0, 15.0);
        let a_n = alt + (nC - 0.5) * 160.0;
        let alpine = smoothstep(tl - 100.0, tl + 100.0, a_n);
        let rock_slope = mix(0.3, 0.2, alpine);
        let bare = classes.a / max(classes.r + classes.g + classes.b + classes.a, 0.1);
        let rock_all = clamp(smoothstep(rock_slope, rock_slope + 0.1, slope + (nC - 0.5) * 0.12 + (nB - 0.5) * 0.06)
                             + 0.6 * bare * alpine * smoothstep(0.15, 0.3, slope), 0.0, 1.0);
        let high = smoothstep(tl + 350.0, tl + 550.0, alt + (nC - 0.5) * 220.0);
        let snow = smoothstep(tl + 750.0, tl + 880.0, alt + (nC - 0.5) * 200.0) * (1.0 - smoothstep(0.45, 0.7, slope));
        let scree = max(max(alpine * smoothstep(0.1, 0.18, slope) * (1.0 - smoothstep(0.28, 0.38, slope))
                            * smoothstep(0.35, 0.6, nB + (nA - 0.5) * 0.3), bare * alpine), 0.85 * high) * (1.0 - snow);
        let lichen_f = (1.0 - smoothstep(0.45, 0.7, slope)) * (1.0 - smoothstep(tl + 250.0, tl + 500.0, alt));
        let rock_w = rock_all * (1.0 - snow);
        let w_cliff = rock_w * (1.0 - lichen_f);
        let w_lichen = rock_w * lichen_f;
        let w_scree = scree * (1.0 - rock_all);
        let mtn = clamp(w_cliff + w_lichen + snow + w_scree, 0.0, 1.0);
        // lowland: litter under closed canopy (ragged), scattered litter near trees
        var w_floor = smoothstep(0.4, 0.75, canopy + (nA - 0.5) * 0.45 + (nB - 0.5) * 0.2);
        w_floor = max(w_floor, smoothstep(0.65, 0.8, nA) * smoothstep(0.2, 0.5, canopy) * 0.7);
        let open = 1.0 - w_floor;
        let wet_n = max(water * 0.6, wetsoil) + max(-curv, 0.0) * 0.5 + (nB - 0.5) * 0.6 + (nA - 0.5) * 0.3;
        let w_moss = (smoothstep(0.42, 0.78, wet_n) + 0.7 * smoothstep(0.15, 0.6, canopy + (nA - 0.5) * 0.3)
                      + 0.8 * smoothstep(0.6, 0.78, nD + (nA - 0.5) * 0.25)) * (open + 0.4 * w_floor);
        // sun-facing slopes dry out; convex ground drains; the photo's own straw colour counts too
        let sun_h = normalize(vec2<f32>(sun_to.x, sun_to.z) + vec2<f32>(1e-4, 0.0));
        let sunny = dot(vec2<f32>(nrm.x, nrm.z), sun_h);
        let photo_dry = clamp((photo.r - photo.g) / sum * 6.0 + 0.3 - veg * 0.4, 0.0, 1.0);
        let dry_n = 0.25 + 0.5 * max(curv, 0.0) + 0.35 * photo_dry + 1.2 * sunny + (nC - 0.5) * 0.2 + (nB - 0.5) * 0.3
                  + (nA - 0.5) * 0.25;
        let w_dry = open * smoothstep(0.45, 0.8, dry_n) * (1.0 - 0.7 * water);
        let w_grass = open * (1.0 - 0.6 * smoothstep(0.4, 0.8, wet_n)) * (1.0 - smoothstep(0.35, 0.75, dry_n));
        // river banks: pebble bars at the water, mud, then wet grass on the floodplain
        let b_n = water + (nA - 0.5) * 0.12 + (nB - 0.5) * 0.1;
        let w_peb = smoothstep(0.9, 0.97, b_n);
        let w_mud = smoothstep(0.66, 0.86, b_n) * (1.0 - w_peb) * smoothstep(0.35, 0.65, nB + 0.2);
        let w_wetg = smoothstep(0.2, 0.55, b_n) * (1.0 - w_peb) * (1.0 - w_mud);
        let riv = clamp(w_peb + w_mud + w_wetg, 0.0, 1.0) * (1.0 - mtn);
        let low = (1.0 - mtn) * (1.0 - riv);
        // the cover classes GROUND2 handles itself: built-up (asphalt, paving) and cropland (tilled soil, crop)
        let k2 = classes2 / max(classes2.r + classes2.g + classes2.b + classes2.a, 0.1);
        let keep2 = clamp(k2.b + 0.85 * k2.g, 0.0, 1.0) * (1.0 - mtn);
        let nat = 1.0 - keep2;
        for (var i = 0u; i < 16u; i++) { w[i] *= keep2; }
        w[5] += w_floor * low * nat;
        w[8] += w_moss * low * nat;
        w[0] += w_grass * low * nat;
        w[9] += w_dry * low * nat;
        w[10] += w_cliff;
        w[13] += w_lichen;
        w[11] += snow;
        w[12] += w_scree;
        w[14] += w_peb * (1.0 - mtn) * nat;
        w[1] += w_mud * (1.0 - mtn) * nat;
        w[15] += w_wetg * (1.0 - mtn) * nat;
        mud = w_mud * (1.0 - mtn) * nat;
        g3_low = low * nat;
        // the edges: every weight wobbles at ~80, 16 and 3 m (SmartImposter's three scales), each layer with its own
        // signs of the three noises already taken (cost: no noise per layer)
        for (var i = 0u; i < 16u; i++) {
            if (w[i] <= 0.0) { continue; }
            let c = select(nC, 1.0 - nC, (i & 1u) != 0u);
            let bb = select(nB, 1.0 - nB, (i & 2u) != 0u);
            let aa = select(nA, 1.0 - nA, (i & 4u) != 0u);
            w[i] *= 0.45 + 0.35 * c + 0.5 * bb + 0.3 * aa;
        }
        g3_n = vec4<f32>(nA, nB, nC, nD);
    }
    // EARTH-SAND-SEAS: inside an erg the bare ground is dune sand, all of it, clean and of one colour, and no rock (a
    // crest is steep for a few metres and is sand). Plants and wet ground keep their cover: only the bare share turns.
    var sand_k = 0.0;
#ifdef EARTH_SAND_SEAS
    if (egm_sand.w > 0.0) {
        let bare_share = select(pale, classes.a / max(known, 1e-4), known > 0.1);
        sand_k = egm_sand.w * clamp(bare_share, 0.0, 1.0);
        for (var i = 0u; i < 16u; i++) { w[i] *= 1.0 - sand_k; }
        w[4] += sand_k;
    }
#endif
    // (GROUND3 has its own rock rule above: the old steep rule stands down)
    let rock_class = w[2];
    let steep3 = select(steep, 0.0, ground3) * (1.0 - sand_k);
    for (var i = 0u; i < 16u; i++) { w[i] *= 1.0 - steep3; }
    w[2] = max(steep3, rock_class * (1.0 - steep3));
    var a = 0u;
    for (var i = 1u; i < n_layers; i++) { if (w[i] > w[a]) { a = i; } }
    var b = select(0u, 1u, a == 0u);
    for (var i = 0u; i < n_layers; i++) { if (i != a && w[i] > w[b]) { b = i; } }
    // the latitude's power-of-two scale, cross-faded at each step
    let l = log2(max(cos(lat), 0.04));
    let k0 = exp2(floor(l));
    let blend = smoothstep(0.47, 0.53, l - floor(l)); // 0: k0, 1: 2 k0
    let mpt = 76.43702829 * cos(lat); // metres of one z19 tile here
    var ta = egm_scaled(slot, a, t, k0, dx, dy, view, mpt, distance, sun_to);
    if (blend > 0.001) {
        let tb2 = egm_scaled(slot, a, t, k0 * 2.0, dx, dy, view, mpt, select(distance, max(distance, 30.0), ground3), sun_to);
        ta.d = mix(ta.d, tb2.d, blend);
        ta.s = mix(ta.s, tb2.s, blend);
        ta.cav = mix(ta.cav, tb2.cav, blend);
        ta.sh = mix(ta.sh, tb2.sh, blend);
        ta.po = mix(ta.po, tb2.po, blend);
    }
    let share = w[b] / max(w[a] + w[b], 1e-4);
    var hb_layer = 0.0;
    // the second layer only where it matters (cost: the first layer alone covers most ground)
    let share_min = select(0.15, 0.28, ground3);
    let b_reach = select(100.0, 70.0, ground3);
    if (share > share_min && distance < b_reach) {
        let tb = egm_scaled(slot, b, t, select(k0, k0 * 2.0, blend > 0.5), dx, dy, view, mpt,
                            select(distance, max(distance, 30.0), ground3), sun_to);
        let hb = clamp((share - 0.5) * 2.0 + (tb.d.a - ta.d.a) * 0.8 + 0.5, 0.0, 1.0);
        hb_layer = hb;
        ta.d = mix(ta.d, tb.d, hb);
        ta.s = mix(ta.s, tb.s, hb);
        ta.cav = mix(ta.cav, tb.cav, hb);
        ta.sh = mix(ta.sh, tb.sh, hb);
        ta.po = mix(ta.po, tb.po, hb);
    }
    // EARTH-GROUND3: rock faces take the scan projected on the face (triplanar: a top-down projection smears down a
    // cliff), mixed by the normal's fourth powers; the face coordinate is (metres along it, altitude)
    if (ground3 && (a == 10u || a == 13u) && up < 0.85 && distance < 80.0) {
        let tx = pow(abs(nrm.x), 4.0);
        let tz = pow(abs(nrm.z), 4.0);
        let ty = pow(max(up, 0.0), 4.0);
        var acc_d = ta.d * ty;
        var acc_s = ta.s * ty;
        var acc_c = ta.cav * ty;
        var acc_w = ty;
        let tsum = max(tx + ty + tz, 1e-4);
        if (tx >= tz && tx / tsum > 0.05) {
            let p = egm_scaled(slot, a, vec2<f32>(wxz.y, -alt) / mpt, k0, vec2<f32>(dwx.z, -dwx.y) / mpt,
                               vec2<f32>(dwy.z, -dwy.y) / mpt, view, mpt, max(distance, 30.0), sun_to);
            acc_d += p.d * tx;
            acc_s += p.s * tx;
            acc_c += p.cav * tx;
            acc_w += tx;
        }
        if (tz > tx && tz / tsum > 0.05) {
            let p = egm_scaled(slot, a, vec2<f32>(wxz.x, -alt) / mpt, k0, vec2<f32>(dwx.x, -dwx.y) / mpt,
                               vec2<f32>(dwy.x, -dwy.y) / mpt, view, mpt, max(distance, 30.0), sun_to);
            acc_d += p.d * tz;
            acc_s += p.s * tz;
            acc_c += p.cav * tz;
            acc_w += tz;
        }
        let inv_w = 1.0 / max(acc_w, 1e-4);
        ta.d = acc_d * inv_w;
        ta.s = acc_s * inv_w;
        ta.cav = acc_c * inv_w;
    }
    // the colour rule: detail relative to its mean, times a cavity term that keeps the mean (both have mean 1)
    let detail = ta.d.rgb * mix(1.0, ta.cav, 0.6);
    o.k = mix(vec3<f32>(1.0), detail, fade);
    if (ground3) {
        // the layers' own colour, equalised (SmartImposter's per-layer gain: the scans' means differ ~10x, so each
        // layer is given a plausible linear ground albedo instead), and how much of the photo it replaces: under
        // the canopy the photo shows the crowns, not the floor; in the open the photo's colour still leads
        var col = array<vec3<f32>, 16>(
            vec3<f32>(0.050, 0.080, 0.026), vec3<f32>(0.060, 0.048, 0.034), vec3<f32>(0.15, 0.14, 0.12),
            vec3<f32>(0.08, 0.08, 0.08), vec3<f32>(0.30, 0.26, 0.20), vec3<f32>(0.085, 0.062, 0.040),
            vec3<f32>(0.20, 0.19, 0.17), vec3<f32>(0.1, 0.1, 0.1), vec3<f32>(0.040, 0.066, 0.020),
            vec3<f32>(0.17, 0.14, 0.080), vec3<f32>(0.17, 0.16, 0.14), vec3<f32>(0.78, 0.80, 0.84),
            vec3<f32>(0.15, 0.145, 0.135), vec3<f32>(0.15, 0.155, 0.12), vec3<f32>(0.17, 0.15, 0.12),
            vec3<f32>(0.035, 0.060, 0.022));
        var take = array<f32, 16>(0.3, 0.0, 0.0, 0.0, 0.0, 0.85, 0.0, 0.0, 0.65, 0.5, 0.55, 0.9, 0.6, 0.6, 0.75, 0.55);
        var own = col[a];
        var tk_a = take[a];
        if (a == 1u) { tk_a = 0.75 * clamp(mud / max(w[1], 1e-4), 0.0, 1.0); }
        var tk_b = take[b];
        if (b == 1u) { tk_b = 0.75 * clamp(mud / max(w[1], 1e-4), 0.0, 1.0); }
        own = mix(own, col[b], hb_layer);
        tk_a = mix(tk_a, tk_b, hb_layer);
        // rock faces read as rock: horizontal strata
        if (a == 10u || a == 13u) {
            own *= 0.82 + 0.3 * er2_noise(vec2<f32>(alt * 0.22 + 0.5 * er2_noise(wxz * 0.01), (wxz.x + wxz.y) * 0.004));
        }
        // large-scale variation of the living ground: brightness over ~80 m and ~24 m, warm/cool over ~16 m
        let vC = g3_n.z;
        let vD = g3_n.w;
        let vB = 1.0 - g3_n.y;
        let vary = g3_low;
        own *= mix(1.0, mix(0.75, 1.18, vC) * mix(0.85, 1.12, vD), vary)
             * mix(vec3<f32>(1.0), mix(vec3<f32>(1.10, 1.0, 0.82), vec3<f32>(0.92, 1.03, 1.12), smoothstep(0.3, 0.7, vB)), vary);
        o.own = own * detail;
        o.own_w = clamp(tk_a, 0.0, 1.0) * fade * (1.0 - smoothstep(90.0, 240.0, distance));
        // small relief the mesh cannot hold (hummocks and bumps of 2-20 m), stronger on steep ground
        if (distance < 120.0) {
            let q = wxz * 0.11;
            let h0 = er2_noise(q);
            let hx = er2_noise(q + vec2<f32>(0.066, 0.0));
            let hz = er2_noise(q + vec2<f32>(0.0, 0.066));
            let amp = (0.35 + 1.2 * smoothstep(0.1, 0.4, 1.0 - up)) * 0.12 * (1.0 - smoothstep(60.0, 120.0, distance));
            o.slope = vec2<f32>(hx - h0, hz - h0) / 0.6 * amp;
        }
    }
#ifdef EARTH_SAND_SEAS
    if (sand_k > 0.0) {
        // the erg's own sand under the layer's detail (both arms: without GROUND3 the photo times k was all there was)
        o.own = mix(select(detail, o.own, ground3), egm_sand.rgb * detail, sand_k);
        o.own_w = max(o.own_w, sand_k * fade * (1.0 - smoothstep(90.0, 240.0, distance)));
        // wind ripples, ~0.6 m apart across the wind, bent over ~4 m; a steep lee face, a gentle stoss side. They
        // are left out once a pixel is wider than a fifth of them (no shimmer from altitude).
        let rfp = max(length(dwx), length(dwy));
        let keep = (1.0 - smoothstep(0.08, 0.14, rfp / 0.6)) * sand_k * (1.0 - smoothstep(25.0, 40.0, distance));
        if (keep > 0.0) {
            let dir = normalize(vec2<f32>(0.94, 0.34) + (vec2<f32>(er2_noise(wxz / 60.0), er2_noise(wxz / 60.0 + vec2<f32>(7.0))) - 0.5) * 0.5);
            let ph = dot(wxz, dir) / 0.6 + 1.2 * er2_noise(wxz / 4.0);
            let f = fract(ph);
            // a sawtooth, 8 mm high: rises over 70 % of a wavelength (stoss), falls over 30 % (lee)
            let dh = select(-1.0 / 0.3, 1.0 / 0.7, f < 0.7) * 0.008 / 0.6;
            o.slope += dir * dh * keep;
        }
    }
#endif
    var strength = 0.35;
    if (a == 1u || a == 2u || a == 5u) { strength = 0.6; }
    if (a == 3u) { strength = 0.15; }
    if (a == 6u) { strength = 0.4; }
    if (ground3 && a >= 8u) {
        var st3 = array<f32, 8>(0.4, 0.35, 0.7, 0.3, 0.6, 0.6, 0.65, 0.35);
        strength = st3[a - 8u];
    }
    o.slope += ta.s * strength * fade;
    o.sun = 1.0 - select(0.8, 0.85, (egm_relief_mode & 1u) != 0u) * ta.sh;
    o.pom_dbg = vec3<f32>(ta.po * 3.3, ta.sh, select(0.0, 1.0, distance < select(30.0, 40.0, (egm_relief_mode & 5u) != 0u)));
    return o;
}
#endif

// Per-draw world matrix + material as read-only storage arrays, indexed by
// @builtin(instance_index) (fed as the draw's base_instance). One upload per
// frame, group(1) bound once — no per-draw dynamic offsets. The skinned pipeline
// binds the bone `palette` (from the skin module) at binding(0) instead of
// `objects`; each entry point statically uses only one, so both coexist.
@group(1) @binding(0) var<storage, read> objects: array<Object>;   // plain pipeline
@group(1) @binding(1) var<storage, read> materials: array<Material>;
#ifdef SKIN_PALETTE_ARRAY
// SKIN-PALETTE-ARRAY: each draw slot's palette block (gfx3d/mod.rs skin_blocks; 0 for a slot that is not skinned).
@group(1) @binding(12) var<storage, read> skin_blocks: array<u32>;
#endif
// DZ-003 -- Sky's reflection environment map (equirect, LINEAR radiance) and its sampler
// (U wraps across the azimuth seam, V clamps at the poles). The same view water reflects.
// Sampled only by draws flagged MATFLAG_REFLECTIVE; a 1x1 dummy is bound until Sky lends
// the real view, so the binding is always valid.
@group(1) @binding(2) var sky_env: texture_2d<f32>;
@group(1) @binding(3) var sky_env_samp: sampler;

// AST-012A -- GPU MIP FEEDBACK, the per-draw path's half. One word per bindless texture slot
// holding the FINEST mip any fragment asked for, atomicMax-ed so a plain clear-to-zero is the
// per-frame reset and 0 reads as "not sampled". The identical buffer the GPU-driven path
// writes at its own group(1) binding 8: both paths index the same bindless array, so both must
// report into the same table or the answer is only true of whichever path happened to draw.
//
// See gpu_driven.wgsl's copy of this for the full argument; the constants must agree with it
// and with mip_feedback.rs.
@group(1) @binding(4) var<storage, read_write> mip_feedback: array<atomic<u32>>;

// REFLECT-001 phase E -- screen-space reflections (gfx3d/reflect_ssr.rs). The previous frame's
// lit HDR image, THIS frame's linear view-Z (GTAO's chain, mip 0, metres), and the matrix that
// takes a point relative to this frame's camera into the previous frame's clip space.
struct SsrParams {
    reproj: mat4x4<f32>,
    misc: vec4<f32>, // x = enabled, y/z = prev-colour size, w = max march distance (m)
    tune: vec4<f32>, // x = normal-map share of the reflected direction, y = top mip of prev colour,
                     // z = live entries in `glass`, w = 1 while FIRE-VEIL is written
    // REFLECT R.5/R.6: x = finest pyramid level of the panes' march, y = its step budget,
    // z = pixels per trace texel along each axis (R.6, 1)
    march: vec4<f32>,
    // R.6b: x = panes march (1/0), y/z = pane distance (m) where its hits start to fade / where
    // panes stop marching, w = opaque surfaces read the trace pass' hits (1/0)
    pane: vec4<f32>,
    // REFLECT TJS: x = WGR_REFLECT_TJS bit mask, y = spec-AA threshold, z = its variance scale
    tjs: vec4<f32>,
    // WGR_WINDOW_GLASS: broken building panes nearest the camera, (world x, y, z, radius)
    // (World/Effects/WindowGlass.hpp; reflect_ssr.rs GLASS_BREAKS_MAX).
    glass: array<vec4<f32>, 64>,
    // REFLECT-VOL (gfx3d/reflect_volume.rs shader_lanes): the voxel scene's ABSOLUTE corner (xyz)
    // and voxel size (w); its counts (xyz) and 1 once it holds a raster (w); x = on, y = indirect
    // gain (times frame.sun_ambient.w), z = sun gain, w = debug view (1 radiance, 2 opacity).
    vol_origin: vec4<f32>,
    vol_dims: vec4<f32>,
    vol_knobs: vec4<f32>,
};
@group(1) @binding(5) var ssr_prev_color: texture_2d<f32>;
@group(1) @binding(6) var ssr_depth: texture_2d<f32>;
@group(1) @binding(7) var ssr_samp: sampler;
@group(1) @binding(8) var<uniform> ssr: SsrParams;
// FIRE-VEIL (fire_march.wgsl fs_fire_veil): the fire and dust volumes at half resolution --
// (radiance, transmittance) up to the scene depth, and the opacity-weighted distance of the smoke
// (metres). Live while ssr.tune.w is 1.
@group(1) @binding(9) var fire_veil: texture_2d<f32>;
@group(1) @binding(10) var fire_veil_at: texture_2d<f32>;
// R.6: this frame's hits, marched once per pixel (or per 2x2 block) by the trace pass before the
// colour pass (gfx3d/reflect_ssr_trace.wgsl): x = uv in the previous frame (unorm16 pair),
// y = (log2(1 + pixels per unit GGX alpha at the hit) / 16, confidence) as unorm16; 0 = no hit.
@group(1) @binding(11) var ssr_trace: texture_2d<u32>;
#ifdef REFLECT_VOLUME
// REFLECT-VOL (gfx3d/reflect_volume.wgsl): per 2x2 block of the opaque reflective pixels, what the
// reflected ray met in the voxel scene and what the probes hold about its direction, with the
// pixel's view z; and the voxel scene itself, for the panes' own march.
@group(1) @binding(13) var vol_trace: texture_2d<u32>;
@group(1) @binding(14) var vol_amb: texture_3d<f32>;
@group(1) @binding(15) var vol_sun: texture_3d<f32>;
@group(1) @binding(16) var vol_nrm: texture_3d<f32>;
#endif

const MIPFB_HEADER_WORDS: u32 = 8u;
const MIPFB_CODE_BASE: u32 = 16u;

// Record the mip this fragment wanted of `slot`. `duvx`/`duvy` are the caller's UV derivatives,
// taken in uniform control flow -- derivative builtins are illegal inside the group test, and
// the test is what keeps this to a fraction of the fragments: only slots congruent to
// frame.renscale.z modulo frame.renscale.w write, so one frame covers one group's worth of the
// texture table. renscale.w == 0 disables it; slot 0 is the white bindless fallback.
// REN-OBJ-003: the per-draw path's share of the object fragment census (words 0/1; it has no
// prepass twin of its own). Same buffer, same words as gpu_driven.wgsl.
// REN-ATM-001 adds words 4..7 (atmosphere by family) here too -- see the word map in
// gpu_driven.wgsl. Both paths write the same words on purpose: the question they answer is
// per-family, not per-path, so the two must sum rather than be told apart.
fn census(word: u32) {
    if (count_fragments > 0.5) {
        atomicAdd(&mip_feedback[word], 1u);
    }
}

fn mip_feedback_note(slot: u32, duvx: vec2<f32>, duvy: vec2<f32>) {
    let groups = u32(max(frame.renscale.w, 0.0));
    if (groups == 0u || slot == 0u || (slot % groups) != u32(max(frame.renscale.z, 0.0))) {
        return;
    }
    let dims = vec2<f32>(textureDimensions(textures[slot], 0));
    let dx = duvx * dims;
    let dy = duvy * dims;
    let rho = max(dot(dx, dx), dot(dy, dy));
    var lod = 0.0;
    if (rho > 0.0) {
        lod = 0.5 * log2(rho) + frame.renscale.x;
    }
    let level = u32(clamp(floor(lod), 0.0, f32(MIPFB_CODE_BASE) - 1.0));
    atomicMax(&mip_feedback[MIPFB_HEADER_WORDS + slot], MIPFB_CODE_BASE - level);
}

// Equirect lookup into the sky reflection env map. Copied from water.wgsl's sky_env_sample
// so both consumers agree with fs_sky_env's convention in sky.wgsl: u = azimuth
// (atan2(z, x)/2pi + 0.5, U-wrapped), v = 0 at zenith .. 1 at nadir (acos(y)/pi). `dir` is
// a world-space direction; the result is LINEAR radiance.
const ENV_TWO_PI: f32 = 6.28318530718;
fn sky_env_sample(dir: vec3<f32>) -> vec3<f32> {
    let u = 0.5 + atan2(dir.z, dir.x) / ENV_TWO_PI;
    let v = acos(clamp(dir.y, -1.0, 1.0)) / (ENV_TWO_PI * 0.5);
    return textureSampleLevel(sky_env, sky_env_samp, vec2<f32>(u, v), 0.0).rgb;
}

// Schlick with the air/water normal-incidence reflectance; see gpu_driven.wgsl's twin.
const ENV_F0: f32 = 0.02;
fn env_fresnel(cos_view_normal: f32) -> f32 {
    let c = clamp(1.0 - cos_view_normal, 0.0, 1.0);
    let c2 = c * c;
    return ENV_F0 + (1.0 - ENV_F0) * (c2 * c2 * c);
}

// DZ-005 -- the world-space water ripple. Verbatim twin of gpu_driven.wgsl's copy, which
// carries the full derivation; the short version is that DayZ water cannot be normal-mapped
// through its mesh uv (all 185 Enoch pond meshes carry UV (0,0) at every vertex; the 804 river
// meshes are ~360x anisotropic), and its `.emat` addresses the map in WORLD space instead --
// `NormalMapping 0.1` is one tile per 10 m.
const WATER_RIPPLE_PERIOD_A: f32 = 10.0;
const WATER_RIPPLE_PERIOD_B: f32 = 3.3;
const WATER_RIPPLE_POWER_A: f32 = 1.55;
const WATER_RIPPLE_POWER_B: f32 = 0.80;

// The still-water drift; twin of gpu_driven.wgsl's, which carries the reasoning. Two octaves
// crawling in different directions at different speeds, slowly -- a pond ripples, it does not
// flow. Negative because sampling at `uv - d` shifts the pattern by `+d`.
const WATER_DRIFT_DIR_A: vec2<f32> = vec2<f32>(0.8, 0.6);
const WATER_DRIFT_DIR_B: vec2<f32> = vec2<f32>(-0.5547, 0.8321);
const WATER_DRIFT_SPEED_A: f32 = 0.12;
const WATER_DRIFT_SPEED_B: f32 = 0.075;
fn water_drift(dir: vec2<f32>, speed: f32, period: f32, t: f32) -> vec2<f32> {
    return -dir * (speed * t / period);
}

// One octave, returned as a world-xz slope. `samplers[0]` is linear + REPEAT on both axes; the
// material's own sampler may clamp, which on a world-space uv smears one edge texel across a
// whole lake. textureSampleGrad takes the world-position derivatives from the caller so the
// call stays legal inside the reflective branch and still picks a correct mip.
//
// The decode is s.rg, NOT the OFP NOHQ (X in alpha, Y in green) convention used above: these
// maps are DXT1 with a constant 255 alpha and a unit normal in RGB (measured on
// enoch_pond_nohq.edds / enoch_river_nohq.edds, which are byte-identical).
fn water_octave(slot: u32, xz: vec2<f32>, cam_xz: vec2<f32>, dxz_dx: vec2<f32>, dxz_dy: vec2<f32>,
                period: f32, drift: vec2<f32>) -> vec2<f32> {
    let inv = 1.0 / period;
    // fract() on the camera's share keeps the uv inside f32's useful mantissa at 12.8 km out.
    let uv = xz * inv + fract(cam_xz * inv) + drift;
    let s = textureSampleGrad(textures[slot], samplers[0], uv, dxz_dx * inv, dxz_dy * inv);
    return s.rg * 2.0 - vec2<f32>(1.0);
}

// The rippled shading normal for a reflective (CalmWater) fragment. `drift` is the per-octave
// uv scroll -- zero for a still surface, the flow term for a river.
fn water_ripple_normal(slot: u32, geometric: vec3<f32>, world_pos: vec3<f32>,
                       dwx: vec3<f32>, dwy: vec3<f32>, drift_a: vec2<f32>, drift_b: vec2<f32>,
                       strength: f32) -> vec3<f32> {
    let xz = vec2<f32>(world_pos.x, world_pos.z);
    let cam_xz = vec2<f32>(frame.cam_pos.x, frame.cam_pos.z);
    let dxz_dx = vec2<f32>(dwx.x, dwx.z);
    let dxz_dy = vec2<f32>(dwy.x, dwy.z);
    var slope = water_octave(slot, xz, cam_xz, dxz_dx, dxz_dy, WATER_RIPPLE_PERIOD_A, drift_a)
                * WATER_RIPPLE_POWER_A;
    slope = slope + water_octave(slot, xz, cam_xz, dxz_dx, dxz_dy, WATER_RIPPLE_PERIOD_B, drift_b)
                    * WATER_RIPPLE_POWER_B;
    slope = slope * strength;
    // Horizontal quads, so the map's tangent X/Y are world X/Z; water.wgsl's convention turns
    // an xz slope into normalize(vec3(-sx, 1, -sy)). The up axis keeps the geometric sign.
    let up = select(-1.0, 1.0, geometric.y >= 0.0);
    return normalize(vec3<f32>(-slope.x, up, -slope.y));
}

// Fresnel-weighted sky reflection. `world_pos` is CAMERA-RELATIVE (camera at the origin),
// `fog` is frame::fog_factor (1 = clear). Verbatim twin of gpu_driven.wgsl's env_reflection
// -- the two paths must not disagree about what a reflective surface looks like.
fn env_reflection(shaded: vec3<f32>, normal: vec3<f32>, world_pos: vec3<f32>, fog: f32) -> vec3<f32> {
    let view_dir = normalize(-world_pos);
    // Face the normal at the viewer first: a quad whose winding puts its normal downward
    // would otherwise reflect into the nadir and read as a dark blotch.
    let n = select(-normal, normal, dot(normal, view_dir) >= 0.0);
    let cos_view_normal = clamp(dot(n, view_dir), 0.0, 1.0);
    let env = sky_env_sample(reflect(-view_dir, n));
    // Sinkhole W1b: a cave mirrors no sky -- the reflected environment is daylight, faded like the rest.
    let daylight = cave_daylight(world_pos + frame.cam_pos.xyz);
    return mix(shaded, env, env_fresnel(cos_view_normal) * clamp(fog, 0.0, 1.0) * daylight);
}
// Bindless object textures + the 8-variant sampler array, bound once for the whole
// lit-mesh + prepass. Each draw's texture/sampler index is packed per-instance into
// material.emissive.w (docs/bindless-textures-plan.md): (tex_slot << 3) | sampler.
@group(2) @binding(0) var textures: binding_array<texture_2d<f32>>;
@group(3) @binding(0) var samplers: binding_array<sampler, 8>;

#ifdef WHOLE_WORLD
// --- (OP) Whole world imagery as a tile pyramid (EarthTileCache.hpp, POSEIDON_EARTH_TILES=1) ---------------
// The atlas (bound as the draw's texture): 30 x 30 slots of 272 texels, a 256 tile in each with an 8-texel
// border of its own edge. The lookup table (the specular-map slot, reflect1.z): per zoom level a row with
// the 16x16 window's origin tile, then 16 rows of entries (slot in r + 256 g, a = 1 when loaded).
const ET_ATLAS: f32 = 8192.0;
const ET_SLOT: f32 = 272.0;
const ET_BORDER: f32 = 8.0;
const ET_PER_ROW: i32 = 30;
const ET_WINDOW: i32 = 16;
const ET_ROWS: i32 = 17;
const ET_NIGHT_BASE: i32 = 772; // EarthTileCache::NightBase: Black Marble zoom 3, 8 x 8 tiles
const ET_NIGHT_FINE: i32 = 836; // EarthTileCache::NightFineBase: zoom 6, an 8 x 8 window, slot (y % 8) * 8 + x % 8
const ET_NIGHT_ROW: i32 = 340;  // EarthTileCache::NightFineRow: per fine slot the tile it holds (r = x, g = y)
fn et_u24(c: vec4<f32>) -> i32 {
    let b = vec3<i32>(round(c.rgb * 255.0));
    return b.x + b.y * 256 + b.z * 65536;
}
// The finest LOADED tile under the point (ref19 + off19, zoom-19 tile units), at most as fine as one texel a
// pixel: the zoom from the ground footprint, then down to the nearest ancestor in the atlas -- ground that
// was on screen never drops while a finer tile loads. sRGB rgb; a = 0 when nothing at all is loaded.
// City lights on the night side (EarthTileCache night slots), at web-mercator position `merc` in [0, 1):
// the zoom-6 window where it holds the tile and is fine enough to matter, else zoom 3. Linear out.
fn earth_night_sample(atlas: u32, samp: u32, slot: i32, f: vec2<f32>, lod: f32) -> vec3<f32> {
    let corner = vec2<f32>(f32(slot % ET_PER_ROW), f32(slot / ET_PER_ROW)) * ET_SLOT + ET_BORDER;
    let uv = (corner + clamp(f, vec2<f32>(0.002), vec2<f32>(0.998)) * 256.0) / ET_ATLAS;
    return srgb_to_linear(textureSampleLevel(textures[atlas], samplers[samp], uv, lod).rgb);
}
fn earth_night_lights(atlas: u32, samp: u32, lut: u32, merc: vec2<f32>, footprint: f32) -> vec3<f32> {
    let m = clamp(merc, vec2<f32>(0.0), vec2<f32>(0.999999));
    let texel3 = 19567.88 / cosh(3.14159265 * (1.0 - 2.0 * m.y)); // one zoom-3 texel here, metres
    var c = vec3<f32>(-1.0);
    if (footprint < texel3 * 0.5) {
        let t = m * 64.0;
        let tile = vec2<i32>(floor(t));
        let s = (tile.y % 8) * 8 + tile.x % 8;
        let e = textureLoad(textures[lut], vec2<i32>(s % ET_WINDOW, ET_NIGHT_ROW + s / ET_WINDOW), 0);
        if (e.a > 0.5 && i32(round(e.r * 255.0)) == tile.x && i32(round(e.g * 255.0)) == tile.y) {
            let lod = clamp(log2(max(footprint / (texel3 * 0.125), 1.0e-4)), 0.0, 2.0);
            c = earth_night_sample(atlas, samp, ET_NIGHT_FINE + s, fract(t), lod);
        }
    }
    if (c.x < 0.0) {
        let t = m * 8.0;
        let tile = vec2<i32>(floor(t));
        let lod = clamp(log2(max(footprint / texel3, 1.0e-4)), 0.0, 2.0);
        c = earth_night_sample(atlas, samp, ET_NIGHT_BASE + tile.y * 8 + tile.x, fract(t), lod);
    }
    // The composite carries moonlit land, sea and snow under the lights, navy to blue-grey (red/blue ~0.2-0.35
    // in linear); lights are warm or white (>= 1). A ratio, so it holds through the mips, where a threshold on
    // brightness lost every averaged-down town on the far globe.
    return c * smoothstep(0.5, 0.9, c.r / max(c.b, 1.0e-4));
}

fn earth_tile_albedo(atlas: u32, samp: u32, lut: u32, ref19: vec2<f32>, off19: vec2<f32>, footprint: f32) -> vec4<f32> {
    let y01 = (ref19.y + off19.y) / 524288.0;
    let lat = atan(sinh(3.14159265 * (1.0 - 2.0 * y01)));
    let metres = 156543.03392 * max(cos(lat), 0.01); // one texel of zoom 0
    var level = i32(clamp(ceil(log2(metres / max(footprint, 0.01))), 0.0, 19.0));
    loop {
        if (level < 0) { break; }
        let s = exp2(f32(19 - level));
        let rf = floor(ref19 / s);
        let local = (ref19 - rf * s) / s + off19 / s;
        let tile = rf + floor(local);
        let in_tile = fract(local);
        let n = i32(1u << u32(level));
        let ty = i32(tile.y);
        if (ty >= 0 && ty < n) {
            let tx = ((i32(tile.x) % n) + n) % n;
            let row = level * ET_ROWS;
            let ox = et_u24(textureLoad(textures[lut], vec2<i32>(0, row), 0));
            let oy = et_u24(textureLoad(textures[lut], vec2<i32>(1, row), 0));
            let dx = ((tx - ox) % n + n) % n;
            let dy = ty - oy;
            if (dx < ET_WINDOW && dy >= 0 && dy < ET_WINDOW) {
                let e = textureLoad(textures[lut], vec2<i32>(dx, row + 1 + dy), 0);
                if (e.a > 0.5) {
                    let slot = i32(round(e.r * 255.0)) + i32(round(e.g * 255.0)) * 256;
                    let corner = vec2<f32>(f32(slot % ET_PER_ROW), f32(slot / ET_PER_ROW)) * ET_SLOT + ET_BORDER;
                    let uv = (corner + in_tile * 256.0) / ET_ATLAS;
                    let lod = clamp(log2(max(footprint / (metres / exp2(f32(level))), 1.0e-4)), 0.0, 2.0);
                    return vec4<f32>(textureSampleLevel(textures[atlas], samplers[samp], uv, lod).rgb, 1.0);
                }
            }
        }
        level = level - 1;
    }
    return vec4<f32>(0.0);
}
#endif

#ifdef WHOLE_WORLD
// --- EARTH-ROADS2 (EarthRoads2.cpp, WGR_EARTH_ROADS2=1): the OSM road ribbons' material ---------------------------
// After SmartImposter's street shading (shaders/globe.rchit cityGround, (c) 2026 SamG-Coder, MIT; see
// THIRD_PARTY_NOTICES.md): asphalt from three noise bands, dashed lane paint every 9 m, edge lines, kerb stone and
// paved walks, each line box-filtered by the pixel's footprint so it averages out with distance instead of aliasing.
// The ribbon's vertex frame: tangent = (across m, along m, junction 0..1), binormal = (half width, fade weight,
// kind + 8 inner + 64 lanes + 1024 marks). Kinds: 0 asphalt, 1 kerb stone, 2 slab walk, 3 unpaved, 4 fade to the
// imagery (inner = the kind it fades from), 5 block pavers. Marks: 1 edge lines, 2 centre line, 4 lane lines, 8 one way.
fn er2_hash(c: vec2<i32>) -> f32 {
    let b = bitcast<vec2<u32>>(c);
    var h = (b.x * 1597334677u) ^ (b.y * 3812015801u);
    h = (h ^ (h >> 16u)) * 2246822519u;
    h = (h ^ (h >> 13u)) * 3266489917u;
    return f32((h ^ (h >> 16u)) & 65535u) / 65535.0;
}
fn er2_noise(p: vec2<f32>) -> f32 {
    let i = vec2<i32>(floor(p));
    let f = fract(p);
    let s = f * f * (vec2<f32>(3.0) - 2.0 * f);
    let a = er2_hash(i);
    let b = er2_hash(i + vec2<i32>(1, 0));
    let c = er2_hash(i + vec2<i32>(0, 1));
    let d = er2_hash(i + vec2<i32>(1, 1));
    return mix(mix(a, b, s.x), mix(c, d, s.x), s.y);
}

// ---- EARTH-SI-BUILDINGS ---------------------------------------------------------------------------------------
// After SmartImposter's shaders/building.rchit (city branch, (c) 2026 SamG-Coder, MIT; see THIRD_PARTY_NOTICES.md
// 1.11), in WGSL and on the engine's own building meshes: glass told apart cell by cell (each window a little
// different: coating, blinds), the sky mirrored in it with Fresnel, a lit room behind about one window in five at
// dusk (warm or cool, some dimmer), large-scale grime and rain streaks down the walls, the roofs' stained membrane.
// Detail the pixel cannot resolve fades to its average. The facade kit's glass is its palette tones (the window-cell
// textures' glass is the same blue-black), so glass is found by its colour on an upright face; a palette face has a
// constant uv (v = 0.5, u < 1), a window-cell face its cell counts, which is the window's identity.
struct SiBuilding { surface: vec3<f32>, emit: vec3<f32> }
fn si_building(s0: vec3<f32>, n: vec3<f32>, ap: vec3<f32>, uv: vec2<f32>, fp: f32, distance: f32,
               sun_height: f32, sun_scale: f32, view: vec3<f32>, ww_glass: f32, ww_cell: vec2<i32>) -> SiBuilding {
    var s = s0;
    var emit = vec3<f32>(0.0);
    let lum = dot(s, vec3<f32>(0.2126, 0.7152, 0.0722));
    let upright = abs(n.y) < 0.35;
    let detail = 1.0 - smoothstep(0.8, 3.0, fp);
    let wear = 1.0 - smoothstep(300.0, 1500.0, distance);
    if (upright && ww_glass >= 0.0) {
        // WW-FACADES: the facade said where its glass is (ww_glass, the pixel's share) and which window (ww_cell):
        // the same mirror and lit rooms, window by window, and the wall's weathering on the rest
        let h1 = er2_hash(ww_cell);
        let h2 = er2_hash(ww_cell + vec2<i32>(7919, 104729));
        let h3 = er2_hash(ww_cell + vec2<i32>(31, 17));
        let ndv = clamp(abs(dot(n, view)), 0.0, 1.0);
        let fres = 0.1 + 0.9 * pow(1.0 - ndv, 5.0);
        let r = reflect(-view, n);
        let up_r = normalize(vec3<f32>(r.x, abs(r.y) + 0.2, r.z));
        emit = emit + sky_irradiance(up_r) * frame.sun_ambient.w * fres * mix(0.7, 1.0, h2) * 0.5 * ww_glass;
        let dark = 1.0 - smoothstep(-0.10, 0.02, sun_height);
        if (dark > 0.0) {
            let lit = mix(0.22, step(h3, 0.22), detail);
            let room = mix(vec3<f32>(1.0, 0.56, 0.24), vec3<f32>(0.85, 0.9, 1.0), step(0.88, h1)) * mix(0.5, 1.0, h2);
            emit = emit + room * (lit * dark * sun_scale * 0.03 * ww_glass);
        }
        let grime = mix(0.92, 1.04, er2_noise(ap.xz * 0.11 + vec2<f32>(ap.y * 0.07, 0.0)));
        let streak = mix(0.72, 1.0, er2_noise(vec2<f32>((ap.x + ap.z) * 2.3, ap.y * 0.07)));
        s = s * mix(1.0, grime * mix(1.0, streak, mix(0.45, 0.9, detail)), wear * (1.0 - ww_glass));
        return SiBuilding(s, emit);
    }
    if (upright && (s.b - s.r) > 0.014 && lum < 0.07) {
        // glass
        let palette_face = abs(uv.y - 0.5) < 1.0e-4 && uv.x < 1.0;
        var cell = vec2<i32>(floor(uv)) + vec2<i32>(floor(ap.xz / 16.0)) * 131;
        if (palette_face) {
            let t = vec2<f32>(-n.z, n.x);
            cell = vec2<i32>(floor(vec2<f32>(dot(ap.xz, t) / 1.7, ap.y / 3.6)));
        }
        let h1 = er2_hash(cell);
        let h2 = er2_hash(cell + vec2<i32>(7919, 104729));
        let h3 = er2_hash(cell + vec2<i32>(31, 17));
        s = s * mix(1.0, mix(0.82, 1.18, h1), detail);
        // the coating's mirror: the sky, Fresnel from 0.1 head-on
        let ndv = clamp(abs(dot(n, view)), 0.0, 1.0);
        let fres = 0.1 + 0.9 * pow(1.0 - ndv, 5.0);
        let r = reflect(-view, n);
        let up_r = normalize(vec3<f32>(r.x, abs(r.y) + 0.2, r.z));
        emit = emit + sky_irradiance(up_r) * frame.sun_ambient.w * fres * mix(0.7, 1.0, h2) * 0.5;
        // a lit room behind two windows in nine at dusk, its average where the pixel holds many windows
        let dark = 1.0 - smoothstep(-0.10, 0.02, sun_height);
        if (dark > 0.0) {
            let lit = mix(0.22, step(h3, 0.22), detail);
            let room = mix(vec3<f32>(1.0, 0.56, 0.24), vec3<f32>(0.85, 0.9, 1.0), step(0.88, h1)) * mix(0.5, 1.0, h2);
            emit = emit + room * (lit * dark * sun_scale * 0.03);
        }
    } else if (upright) {
        // walls: weathering, rain streaks down them (building.rchit: grime, the streak noise on x + z and height)
        let grime = mix(0.92, 1.04, er2_noise(ap.xz * 0.11 + vec2<f32>(ap.y * 0.07, 0.0)));
        let streak = mix(0.72, 1.0, er2_noise(vec2<f32>((ap.x + ap.z) * 2.3, ap.y * 0.07)));
        s = s * mix(1.0, grime * mix(1.0, streak, mix(0.45, 0.9, detail)), wear);
    } else if (n.y > 0.6) {
        // roofs: a stained membrane (gravel in two bands), one in each building's own tone already
        let nr = er2_noise(ap.xz * 0.6) * 0.6 + er2_noise(ap.xz * 2.7) * 0.4;
        s = s * mix(1.0, mix(0.85, 1.1, nr) * mix(0.9, 1.06, er2_noise(ap.xz * 0.05 + vec2<f32>(3.0, 3.0))), wear);
    }
    return SiBuilding(s, emit);
}

// ---- WW-FACADES (WGR_EARTH_SHADER_FACADES, reflect1.y bit 6; EarthBuildingStream ChooseFacade / MarkWall) --------
// The plain extrusions' walls drawn as facades, with no texture and no extra triangles: storeys and window bays,
// the glass (a dark room, blinds or curtains in some), frames and sills, mullions, a shop front with its sign band,
// a string course, the plinth. After Earth Online's far box (duolahypercho/earthonline native/eo-render
// far_box.wgsl, (c) its authors, Apache-2.0; see THIRD_PARTY_NOTICES.md): every periodic term is a pulse train
// integrated over the pixel's footprint on the wall, so a window smaller than a pixel gives its share and nothing
// shimmers, and per-window variation fades to its mean. The wall's vertex frame: tangent = (metres along the wall,
// metres above the building's ground, the wall's length), binormal = (storey height, bay width + 16 * floors, code:
// kind | shop << 3 | string course << 4 | seed << 5 | tone << 17 | dark frames << 20).
const WW_PUNCHED: u32 = 1u;
const WW_BAND: u32 = 2u;
const WW_CURTAIN: u32 = 3u;
const WW_INDUSTRIAL: u32 = 4u;
const WW_BLIND: u32 = 5u;
const WW_ROOM: vec3<f32> = vec3<f32>(0.022, 0.026, 0.030);    // the room behind a pane by day (far_box FB_ROOM)
const WW_BLINDS: vec3<f32> = vec3<f32>(0.36, 0.35, 0.33);     // a white blind behind clear glazing (FB_BLIND_ALBEDO)
const WW_SPANDREL: vec3<f32> = vec3<f32>(0.085, 0.092, 0.10); // a curtain wall's opaque panel (FB_SPANDREL)
struct WwFacade { surface: vec3<f32>, glass: f32, cell: vec2<i32> }
// the integral of a pulse train: pulses of `duty` from every whole number (far_box fb_pulse_int)
fn ww_pulse_int(t: f32, duty: f32) -> f32 {
    let f = floor(t);
    return f * duty + min(t - f, duty);
}
// the share of [x - w / 2, x + w / 2] the pulses cover (far_box fb_pulse)
fn ww_pulse(x: f32, duty: f32, w: f32) -> f32 {
    if (duty <= 0.0) { return 0.0; }
    if (duty >= 1.0) { return 1.0; }
    if (w < 1.0e-4) { return select(0.0, 1.0, fract(x) < duty); }
    // (clamped: float rounding of the two integrals left 1.00002 at tiny footprints)
    return clamp((ww_pulse_int(x + 0.5 * w, duty) - ww_pulse_int(x - 0.5 * w, duty)) / w, 0.0, 1.0);
}
// the share of [x - w / 2, x + w / 2] inside [a, b] (far_box fb_span)
fn ww_span(x: f32, a: f32, b: f32, w: f32) -> f32 {
    let ww = max(w, 1.0e-4);
    return clamp((min(x + 0.5 * ww, b) - max(x - 0.5 * ww, a)) / ww, 0.0, 1.0);
}
// wall tones, linear albedo: four the building's palette tone picks (plaster cream, white, grey, sand), four
// more (brick red, ochre, pale yellow, concrete)
fn ww_tone(i: u32) -> vec3<f32> {
    var c = vec3<f32>(0.56, 0.51, 0.42);
    switch i {
        case 1u: { c = vec3<f32>(0.66, 0.64, 0.60); }
        case 2u: { c = vec3<f32>(0.40, 0.39, 0.37); }
        case 3u: { c = vec3<f32>(0.52, 0.42, 0.29); }
        case 4u: { c = vec3<f32>(0.30, 0.12, 0.07); }
        case 5u: { c = vec3<f32>(0.55, 0.37, 0.17); }
        case 6u: { c = vec3<f32>(0.64, 0.56, 0.34); }
        case 7u: { c = vec3<f32>(0.36, 0.36, 0.34); }
        default: {}
    }
    return c;
}
fn ww_facade(t: vec3<f32>, b: vec3<f32>, fp: f32) -> WwFacade {
    let code = u32(max(b.z, 0.0) + 0.5);
    let kind = code & 7u;
    let shop = ((code >> 3u) & 1u) != 0u;
    let course = ((code >> 4u) & 1u) != 0u;
    let seed = i32((code >> 5u) & 4095u);
    let tone = (code >> 17u) & 7u;
    let dark_frames = ((code >> 20u) & 1u) != 0u;
    let storey = max(b.x, 2.0);
    let floors = floor(b.y / 16.0);
    let bay0 = max(b.y - floors * 16.0, 1.0);
    let along = t.x;
    let h = t.y;
    let wlen = max(t.z, 0.1);
    let w = max(fp, 1.0e-3);
    let hs = er2_hash(vec2<i32>(seed, 3));
    let wall = ww_tone(tone) * mix(0.9, 1.08, hs);
    var c = wall;
    // the bays: the wall's run less a margin at each corner, cut into whole bays
    let margin = select(min(0.9, wlen * 0.12), 0.0, kind == WW_CURTAIN || kind == WW_BAND);
    let usable = wlen - 2.0 * margin;
    let n = max(floor(usable / bay0 + 0.5), 1.0);
    let bay = max(usable / n, 0.5);
    let xb = (along - margin) / bay;
    let run = ww_span(along, margin, wlen - margin, w) * select(0.0, 1.0, usable > bay0 * 0.55);
    let top = floors * storey;
    let body = ww_span(h, 0.0, top, w);
    let fy = h / storey;
    // the window in its bay and storey, by kind
    var ratio = mix(0.36, 0.54, er2_hash(vec2<i32>(seed, 5)));
    var sill = 0.9;
    var head = storey - 0.45;
    if (kind == WW_BAND) { ratio = 0.88; sill = 0.95; head = storey - 0.4; }
    if (kind == WW_CURTAIN) { ratio = 1.0 - 0.06 / bay; sill = 0.0; head = storey - 0.55; }
    if (kind == WW_INDUSTRIAL) { ratio = 0.7; sill = storey - 1.7; head = storey - 0.5; }
    var windows = run * body * select(1.0, 0.0, kind == WW_BLIND);
    let gx = ww_pulse(xb - 0.5 * (1.0 - ratio), ratio, w / bay);
    let gy = ww_pulse(fy - sill / storey, (head - sill) / storey, w / storey);
    var glass = gx * gy * windows;
    // frames round each window (sash and casing, 0.08 m) and a sill under it
    let fr = 0.08;
    let fx = ww_pulse(xb - 0.5 * (1.0 - ratio) + fr / bay, ratio + 2.0 * fr / bay, w / bay);
    let fyy = ww_pulse(fy - (sill - fr) / storey, (head - sill + 2.0 * fr) / storey, w / storey);
    var frame = max(fx * fyy * windows - glass, 0.0);
    var sill_band = 0.0;
    if (kind == WW_PUNCHED) {
        let sx = ww_pulse(xb - 0.5 * (1.0 - ratio) + 0.12 / bay, ratio + 0.24 / bay, w / bay);
        let sy = ww_pulse(fy - (sill - fr - 0.07) / storey, 0.07 / storey, w / storey);
        sill_band = sx * sy * windows;
    }
    // mullions: bands and curtain walls every 1.5 m
    if (kind == WW_BAND || kind == WW_CURTAIN) {
        let m = ww_pulse(along / 1.5, 0.06 / 1.5, w / 1.5);
        frame = frame + glass * m;
        glass = glass * (1.0 - m);
    }
    // the shop front: the ground floor glazed between piers over a stall riser, a dark sign band above
    let ground = ww_span(h, -1.0, storey, w);
    if (shop) {
        let sx = ww_pulse(xb - 0.15 / bay, 1.0 - 0.3 / bay, w / bay) * run;
        let shop_glass = sx * ww_span(h, 0.5, storey - 0.85, w);
        let sign = ww_span(h, storey - 0.8, storey - 0.15, w) * run;
        glass = mix(glass, shop_glass, ground);
        frame = mix(frame, max(sx * ww_span(h, 0.42, storey - 0.8, w) - shop_glass, 0.0), ground);
        sill_band = sill_band * (1.0 - ground);
        c = mix(c, vec3<f32>(0.05, 0.05, 0.055), sign);
    } else if (kind != WW_CURTAIN) {
        // the plinth: a darker, rougher base to about half a metre
        c = mix(c, wall * 0.6, ww_span(h, -2.0, 0.45, w));
    }
    // a string course at each floor line, and a curtain wall's spandrels
    if (course) {
        c = mix(c, wall * 1.18, ww_pulse(fy + 0.06 / storey, 0.2 / storey, w / storey) * ww_span(h, storey - 0.2, top, w));
    }
    if (kind == WW_CURTAIN) {
        c = mix(c, WW_SPANDREL, body * run * (1.0 - gy));
    }
    // the glass: a dark room, in some windows a drawn blind or curtain; per window, fading to the mean under a pixel
    let cell = vec2<i32>(i32(floor(xb)) + seed * 97 + i32(wlen * 13.0), i32(floor(fy)));
    let vary = 1.0 - smoothstep(0.5, 1.5, w / max(bay * ratio, 0.1));
    let blind_share = select(0.45, 0.2, kind == WW_BAND || kind == WW_CURTAIN);
    let blinds = mix(blind_share, step(er2_hash(cell + vec2<i32>(11, 59)), blind_share), vary)
               * mix(0.35, 0.8, er2_hash(cell + vec2<i32>(3, 7)) * vary + 0.5 * (1.0 - vary));
    var pane = mix(WW_ROOM, WW_BLINDS, blinds);
    if (kind == WW_CURTAIN) { pane = mix(vec3<f32>(0.018, 0.03, 0.045), WW_BLINDS, blinds * 0.3); }
    let frame_col = select(vec3<f32>(0.70, 0.69, 0.66), vec3<f32>(0.035, 0.038, 0.04), dark_frames);
    c = mix(c, wall * 1.15, sill_band);
    c = mix(c, frame_col, clamp(frame, 0.0, 1.0));
    c = mix(c, pane, clamp(glass, 0.0, 1.0));
    return WwFacade(c, clamp(glass, 0.0, 1.0), cell);
}

// a noise band faded to its mean (0.5) where the pixel is coarser than its cells
fn er2_band(p: vec2<f32>, cell: f32, fp: f32) -> f32 {
    return mix(er2_noise(p / cell), 0.5, smoothstep(0.35, 1.0, fp / cell));
}
// coverage of the stripe [c - w, c + w] by a pixel of footprint fp at x (box filter)
fn er2_stripe(x: f32, c: f32, w: f32, fp: f32) -> f32 {
    let h = max(fp, 1.0e-3) * 0.5;
    return clamp(min(x + h, c + w) - max(x - h, c - w), 0.0, 2.0 * h) / (2.0 * h);
}
// a dash pattern of `period` with `duty` painted, box-filtered along by fp (the integral of the square wave)
fn er2_dash_int(x: f32, duty: f32) -> f32 { return floor(x) * duty + min(fract(x), duty); }
fn er2_dash(s: f32, period: f32, duty: f32, fp: f32) -> f32 {
    let h = max(fp, 1.0e-3) * 0.5 / period;
    let x = s / period;
    return (er2_dash_int(x + h, duty) - er2_dash_int(x - h, duty)) / (2.0 * h);
}
fn er2_lum(c: vec3<f32>) -> f32 { return dot(c, vec3<f32>(0.2126, 0.7152, 0.0722)); }
// one surface kind at the ribbon point
fn er2_surface(kind: u32, sat: vec3<f32>, a: f32, s: f32, hw: f32, lanes: u32, marks: u32, j: f32, w: vec2<f32>,
               fp: f32, dist: f32) -> vec3<f32> {
    let lum = er2_lum(sat);
    if (kind == 0u) {
        // asphalt: grain, mottling and repaired patches; its brightness leans on the photo's (concrete roads stay
        // pale), more so with distance so the far roads are the photo's
        let n1 = er2_band(w, 0.35, fp);
        let n2 = er2_band(w, 3.0, fp);
        let n3 = er2_noise(w / 23.0);
        var c = vec3<f32>(0.070, 0.069, 0.066) * mix(0.82, 1.18, n1) * mix(0.9, 1.1, n2) * mix(0.86, 1.14, n3);
        c = c * mix(1.0, 0.8, smoothstep(0.72, 0.76, er2_noise(w / 11.0 + vec2<f32>(17.0, 3.0))));
        let k = mix(0.45, 1.0, smoothstep(300.0, 1500.0, dist));
        c = c * mix(1.0, clamp(lum / 0.07, 0.6, 2.2), k);
        // the paint: worn, none in the junctions
        var paint = 0.0;
        let one = (marks & 8u) != 0u;
        let n = f32(max(lanes, 1u));
        if ((marks & 1u) != 0u) {
            paint = max(paint, er2_stripe(a, hw - 0.35, 0.075, fp));
            paint = max(paint, er2_stripe(a, -(hw - 0.35), 0.075, fp));
        }
        let lw = 2.0 * hw / n;
        if (!one && (marks & 2u) != 0u && lanes >= 2u) {
            paint = max(paint, er2_stripe(a, 0.0, 0.06, fp) * er2_dash(s, 9.0, 0.333, fp));
        }
        if ((marks & 4u) != 0u) {
            // the lane lines: across a one-way road; on a two-way road within each half
            if (one) {
                for (var k2 = 1u; k2 < min(lanes, 6u); k2++) {
                    paint = max(paint, er2_stripe(a, -hw + lw * f32(k2), 0.075, fp) * er2_dash(s, 12.0, 0.25, fp));
                }
            } else {
                let half_lanes = max(lanes / 2u, 1u);
                let lh = hw / f32(half_lanes);
                for (var k2 = 1u; k2 < min(half_lanes, 4u); k2++) {
                    paint = max(paint, er2_stripe(abs(a), lh * f32(k2), 0.06, fp) * er2_dash(s, 9.0, 0.333, fp));
                }
            }
        }
        paint = paint * (1.0 - j) * mix(0.6, 1.0, er2_band(w, 0.6, fp));
        return mix(c, vec3<f32>(0.46, 0.46, 0.44), paint);
    }
    if (kind == 1u) {
        // kerb stone: grey granite with a speckle
        return vec3<f32>(0.24, 0.235, 0.225) * mix(0.85, 1.15, er2_band(w, 0.05, fp)) * mix(0.9, 1.1, er2_noise(w / 2.0));
    }
    if (kind == 2u) {
        // walk: 30 cm concrete slabs with their joints, a granite kerb along the road edge
        let v = abs(a) - hw;
        if (v < 0.16) {
            return vec3<f32>(0.24, 0.235, 0.225) * mix(0.88, 1.12, er2_band(w, 0.05, fp));
        }
        let q = vec2<f32>(s, v - 0.16) / 0.3;
        let cellq = vec2<i32>(floor(q));
        let tone = mix(0.88, 1.1, er2_hash(cellq + vec2<i32>(i32(hw * 10.0), 0)));
        let jx = er2_stripe(fract(q.x) * 0.3, 0.0, 0.006, fp) + er2_stripe(fract(q.x) * 0.3, 0.3, 0.006, fp);
        let jy = er2_stripe(fract(q.y) * 0.3, 0.0, 0.006, fp) + er2_stripe(fract(q.y) * 0.3, 0.3, 0.006, fp);
        let joint = clamp(jx + jy, 0.0, 1.0);
        var c = vec3<f32>(0.205, 0.198, 0.188) * tone * mix(0.9, 1.1, er2_noise(w / 4.0));
        c = c * mix(1.0, clamp(lum / 0.15, 0.7, 1.5), 0.3);
        return c * mix(1.0, 0.55, joint);
    }
    if (kind == 5u) {
        // block pavers (20 x 10 cm, running bond), warm grey
        let q = vec2<f32>(s / 0.2, a / 0.1);
        let row = floor(q.y);
        let qx = q.x + 0.5 * (row - 2.0 * floor(row * 0.5));
        let tone = mix(0.86, 1.12, er2_hash(vec2<i32>(i32(floor(qx)), i32(row))));
        let joint = clamp(er2_stripe(fract(qx) * 0.2, 0.0, 0.004, fp) + er2_stripe(fract(qx) * 0.2, 0.2, 0.004, fp)
                        + er2_stripe(fract(q.y) * 0.1, 0.0, 0.004, fp) + er2_stripe(fract(q.y) * 0.1, 0.1, 0.004, fp), 0.0, 1.0);
        var c = vec3<f32>(0.19, 0.172, 0.158) * tone;
        c = c * mix(1.0, clamp(lum / 0.13, 0.6, 1.6), 0.5);
        return mix(c * mix(1.0, 0.6, joint), sat, smoothstep(hw * 0.75, hw, abs(a)) * 0.6);
    }
    // unpaved: the photo's ground, gravelled and rutted, fading out at its edges
    let gravel = mix(0.8, 1.2, er2_band(w, 0.12, fp)) * mix(0.9, 1.1, er2_noise(w / 1.7));
    var c = mix(sat, vec3<f32>(0.20, 0.17, 0.13) * clamp(lum / 0.12, 0.6, 1.5), 0.45) * gravel;
    if (hw > 1.1) {
        c = c * mix(1.0, 0.82, er2_stripe(abs(a), 0.78, 0.2, fp));
    }
    return mix(c, sat, smoothstep(hw * 0.6, hw, abs(a)) * (0.5 + 0.5 * er2_noise(w / 0.9)));
}
fn earth_road2(sat: vec3<f32>, t: vec3<f32>, b: vec3<f32>, w: vec2<f32>, fp: f32, dist: f32) -> vec3<f32> {
    let code = u32(b.z + 0.5);
    let kind = code & 7u;
    let inner = (code >> 3u) & 7u;
    let lanes = (code >> 6u) & 15u;
    let marks = (code >> 10u) & 15u;
    let a = t.x;
    let s = t.y;
    let j = clamp(t.z, 0.0, 1.0);
    let hw = b.x;
    if (kind == 4u) {
        // the shoulder: the inner surface broken into the photo, noisily
        let fade = smoothstep(0.0, 1.0, clamp(b.y + (er2_noise(w / 0.7) - 0.5) * 0.7, 0.0, 1.0));
        let edge = er2_surface(inner, sat, a, s, hw, lanes, 0u, 1.0, w, fp, dist);
        return mix(edge, sat * mix(0.85, 1.0, fade), fade);
    }
    return er2_surface(kind, sat, a, s, hw, lanes, marks, j, w, fp, dist);
}
#endif

#ifdef WHOLE_WORLD
// --- (OP) Whole world ground from the elevation pyramid (docs/earth-elevation-pyramid.md) ---------------------------
// EarthHeightCache's atlas (256 x 256 slots, Terrarium-encoded RGBA8) and lookup (per zoom a 16 x 16 window, as the
// imagery's), at group 4 beside the terrain heightmap. Read in the vertex stage only (conform mode 3).
@group(4) @binding(4) var earth_heights: texture_2d<f32>;
@group(4) @binding(5) var earth_height_lut: texture_2d<f32>;
// The terrain sun shadow (gfx3d/earth_shadow.rs): two cascades side by side, each texel the height a point must be
// above to see the sun; and their placement: c0, c1 = (world x, z of the corner, texel metres, samples a side),
// info = (tan sun elevation, 1 when valid, ...).
struct EarthShadowPlace {
    c0: vec4<f32>,
    c1: vec4<f32>,
    info: vec4<f32>,
};
@group(4) @binding(6) var earth_shadow_map: texture_2d<f32>;
@group(4) @binding(7) var<uniform> earth_shadow_place: EarthShadowPlace;
// EARTH-COAST (on unless WGR_EARTH_COAST=0, EarthOcean.hpp): NOAA's ETOPO 2022 on a 5' grid, 4320 x 2160 RGBA8 -- R, G the
// elevation + 32768 m, B the signed distance to the coast (128 + 4 x cells, + land), A 255 over the flood-filled
// ocean; row 0 north. Its width is also the switch: 1 (the stand-in) = off, 2 = on without the grid (the elevation
// pyramid's shoreline field alone), 4320 = on.
@group(4) @binding(8) var earth_ocean: texture_2d<f32>;
#ifdef EARTH_CITIES
// --- EARTH-CITIES on the Whole World ground (earth_city/mod.rs, plan.rs; after SmartImposter PR 12's globe.rchit
// cityGround, MIT) -------------------------------------------------------------------------------------------------------
// The streets of the procedural town plan drawn on the ground where WorldCover says there is a town. The plan is
// plan.rs's, number for number: KEEP THE TWO IN STEP (earth_city tests check the constants). Group 4 bindings 14
// (the WorldCover mask, earth_city/mod.rs: R built-up, G the ~600 m share, B the ~3 km share, A 255 land / 128 water
// / 0 unknown) and 15 (win: its zoom-19 corner, texel and side; opt: on, debug, street opacity).
struct EarthCityParams {
    win: vec4<f32>,
    opt: vec4<f32>,
};
@group(4) @binding(14) var earth_city_mask: texture_2d<f32>;
@group(4) @binding(15) var<uniform> earth_city: EarthCityParams;
const EC_BX: f32 = 128.0;
const EC_BY: f32 = 104.0;
const EC_REGION: f32 = 1024.0;
const EC_TOWN_LO: f32 = 0.16;
fn ec_hash(v: u32) -> u32 {
    var x = v;
    x = x ^ (x >> 16u);
    x = x * 0x7feb352du;
    x = x ^ (x >> 15u);
    x = x * 0x846ca68bu;
    return x ^ (x >> 16u);
}
// plan.rs Region::bh: the block's hash with the region's key
fn ec_bh(key: u32, i: i32, j: i32, s: u32) -> u32 {
    return ec_hash((bitcast<u32>(i) * 0x9E3779B1u) ^ ec_hash(bitcast<u32>(j) + s * 0x85EBCA6Bu) ^ key);
}
fn ec_bu(key: u32, i: i32, j: i32, s: u32) -> f32 { return f32(ec_bh(key, i, j, s) >> 8u) / 16777216.0; }
fn ec_line_x(key: u32, i: i32) -> f32 { return f32(i) * EC_BX + (ec_bu(key, i, 0, 40u) - 0.5) * 24.0; }
fn ec_line_y(key: u32, j: i32) -> f32 { return f32(j) * EC_BY + (ec_bu(key, 0, j, 41u) - 0.5) * 20.0; }
fn ec_mod(i: i32, m: i32) -> i32 { return i - m * i32(floor(f32(i) / f32(m))); }
fn ec_art_x(i: i32) -> bool { return ec_mod(i, 6) == 0; }
fn ec_art_y(j: i32) -> bool { return ec_mod(j, 5) == 0; }
fn ec_half(a: bool) -> f32 { return select(7.0, 11.0, a); }
fn ec_side(a: bool) -> f32 { return select(3.0, 4.0, a); }
// plan.rs warp / to_plan (five fixed-point steps)
fn ec_warp(q: vec2<f32>) -> vec2<f32> {
    return vec2<f32>(50.0 * sin(q.y / 330.0 + 1.3) + 18.0 * sin(q.y / 140.0 + q.x / 500.0 + 0.4),
                     40.0 * sin(q.x / 380.0 + 2.1) + 15.0 * sin(q.x / 150.0 + q.y / 520.0 + 2.9));
}
fn ec_to_plan(c: vec2<f32>) -> vec2<f32> {
    var q = c;
    for (var k = 0; k < 5; k = k + 1) {
        q = c - ec_warp(q);
    }
    return q;
}
// value noise for the asphalt's and walks' wear (not part of the plan)
fn ec_corner(i: vec2<i32>) -> f32 {
    return f32(ec_hash((bitcast<u32>(i.x) * 0x9E3779B1u) ^ ec_hash(bitcast<u32>(i.y))) >> 8u) / 16777216.0;
}
fn ec_noise(p: vec2<f32>) -> f32 {
    let i = vec2<i32>(floor(p));
    let f = fract(p);
    let u = f * f * (vec2<f32>(3.0) - 2.0 * f);
    let a = ec_corner(i);
    let b = ec_corner(i + vec2<i32>(1, 0));
    let c = ec_corner(i + vec2<i32>(0, 1));
    let d = ec_corner(i + vec2<i32>(1, 1));
    return mix(mix(a, b, u.x), mix(c, d, u.x), u.y);
}
fn ec_fbm(p: vec2<f32>) -> f32 {
    return 0.65 * ec_noise(p) + 0.35 * ec_noise(p * 2.03 + vec2<f32>(17.0));
}
// The mask, bilinear (textureLoad: the stand-in's format is not filterable), at a position in zoom-19 tiles from
// its corner.
fn ec_mask(rel: vec2<f32>) -> vec4<f32> {
    let n = i32(earth_city.win.w);
    let t = rel / earth_city.win.z - vec2<f32>(0.5);
    let f = fract(t);
    let i0 = vec2<i32>(floor(t));
    let lim = vec2<i32>(n - 1);
    let a = textureLoad(earth_city_mask, clamp(i0, vec2<i32>(0), lim), 0);
    let b = textureLoad(earth_city_mask, clamp(i0 + vec2<i32>(1, 0), vec2<i32>(0), lim), 0);
    let c = textureLoad(earth_city_mask, clamp(i0 + vec2<i32>(0, 1), vec2<i32>(0), lim), 0);
    let d = textureLoad(earth_city_mask, clamp(i0 + vec2<i32>(1, 1), vec2<i32>(0), lim), 0);
    return mix(mix(a, b, f.x), mix(c, d, f.x), f.y);
}
// The town's streets at a ground pixel (its zoom-19 tile and offset, the tile-mode ground's ref19 / off19; its
// footprint in metres): their linear colour, and how much of the pixel they cover (0 outside a town).
fn earth_city_streets(ref19: vec2<f32>, off19: vec2<f32>, footprint: f32) -> vec4<f32> {
    if (earth_city.opt.x < 0.5) {
        return vec4<f32>(0.0);
    }
    let rel = (ref19 - earth_city.win.xy) + off19;
    let span = earth_city.win.w * earth_city.win.z;
    if (any(rel < vec2<f32>(0.0)) || any(rel > vec2<f32>(span))) {
        return vec4<f32>(0.0);
    }
    let m = ec_mask(rel);
    if (earth_city.opt.y > 0.5) {
        return vec4<f32>(m.r, m.g, m.b, 0.75); // WGR_EARTH_CITIES_DEBUG=1: the mask itself
    }
    let edge = min(min(rel.x, rel.y), min(span - rel.x, span - rel.y)) / earth_city.win.z; // texels from its edge
    let town = smoothstep(EC_TOWN_LO, EC_TOWN_LO + 0.12, m.g) * smoothstep(0.8, 0.97, m.a) * smoothstep(4.0, 48.0, edge);
    if (town <= 0.002) {
        return vec4<f32>(0.0);
    }
    // the region and its plane (plan.rs Region): the scale at its middle row
    let reg = floor((ref19 + off19) / EC_REGION);
    let mid = (reg + vec2<f32>(0.5)) * EC_REGION;
    let lat = atan(sinh(3.14159265 * (1.0 - 2.0 * mid.y / 524288.0)));
    let metres = 40075016.6856 * cos(lat) / 524288.0;
    let dd = (ref19 - mid) + off19;
    let cw = vec2<f32>(dd.x, -dd.y) * metres;
    let key = ec_hash((bitcast<u32>(i32(reg.x)) * 0x27d4eb2fu) ^ ec_hash(bitcast<u32>(i32(reg.y))));
    let c = ec_to_plan(cw);
    // the block (plan.rs cell) and the nearest street lines
    var i = i32(floor(c.x / EC_BX));
    var j = i32(floor(c.y / EC_BY));
    if (c.x < ec_line_x(key, i)) { i = i - 1; } else if (c.x >= ec_line_x(key, i + 1)) { i = i + 1; }
    if (c.y < ec_line_y(key, j)) { j = j - 1; } else if (c.y >= ec_line_y(key, j + 1)) { j = j + 1; }
    let lx0 = ec_line_x(key, i);
    let lx1 = ec_line_x(key, i + 1);
    let ly0 = ec_line_y(key, j);
    let ly1 = ec_line_y(key, j + 1);
    let f = c - vec2<f32>(lx0, ly0);
    let bw = lx1 - lx0;
    let bh = ly1 - ly0;
    let li = select(i + 1, i, f.x < 0.5 * bw);
    let lj = select(j + 1, j, f.y < 0.5 * bh);
    let e = vec2<f32>(min(f.x, bw - f.x), min(f.y, bh - f.y));
    let ax = ec_art_x(li);
    let ay = ec_art_y(lj);
    let hw = vec2<f32>(ec_half(ax), ec_half(ay));
    let road = hw - vec2<f32>(ec_side(ax), ec_side(ay));
    let fw = max(footprint, 0.03);
    let in_rx = 1.0 - smoothstep(road.x - fw, road.x + fw, e.x);
    let in_ry = 1.0 - smoothstep(road.y - fw, road.y + fw, e.y);
    let in_sx = 1.0 - smoothstep(hw.x - fw, hw.x + fw, e.x);
    let in_sy = 1.0 - smoothstep(hw.y - fw, hw.y + fw, e.y);
    let road_w = max(in_rx, in_ry);
    let street_w = max(in_sx, in_sy);
    if (street_w <= 0.002) {
        return vec4<f32>(0.0);
    }
    let n1 = ec_fbm(c * 0.12);
    let n2 = ec_fbm(c * 0.9 + vec2<f32>(7.0));
    let n3 = ec_fbm(c * 0.02 + vec2<f32>(3.0));
    let shown = 1.0 - smoothstep(0.25, 0.8, fw); // can a pixel show paint and joints?
    // asphalt, with SmartImposter's paint: double yellow centre lines and dashed lanes on the arterials, zebra
    // crossings where one is involved
    var asphalt = vec3<f32>(0.075, 0.075, 0.078) * mix(0.8, 1.2, n1) * mix(0.92, 1.08, n2) * mix(0.85, 1.12, n3);
    {
        let only = 1.0 - min(in_rx, in_ry); // not in the crossing itself
        var yel = 0.0;
        var wht = 0.0;
        if (ax) {
            yel = max(yel, (1.0 - smoothstep(0.06, 0.06 + fw, abs(e.x - 0.2))) * in_rx * only);
            wht = max(wht, (1.0 - smoothstep(0.06, 0.06 + fw, abs(e.x - road.x * 0.5))) * step(fract(c.y / 9.0), 0.35) * in_rx * only);
        }
        if (ay) {
            yel = max(yel, (1.0 - smoothstep(0.06, 0.06 + fw, abs(e.y - 0.2))) * in_ry * only);
            wht = max(wht, (1.0 - smoothstep(0.06, 0.06 + fw, abs(e.y - road.y * 0.5))) * step(fract(c.x / 9.0), 0.35) * in_ry * only);
        }
        if (ax || ay) {
            wht = max(wht, in_rx * step(road.y + 0.6, e.y) * step(e.y, road.y + 3.4) * step(fract(e.x), 0.5));
            wht = max(wht, in_ry * step(road.x + 0.6, e.x) * step(e.x, road.x + 3.4) * step(fract(e.y), 0.5));
        }
        let amt = max(yel, wht) * shown * mix(0.7, 1.0, n2);
        asphalt = mix(asphalt, select(vec3<f32>(0.6, 0.6, 0.58), vec3<f32>(0.55, 0.42, 0.10), yel > wht), amt);
    }
    // sidewalks: slabs with joints, a kerb, a grass verge on the residential streets
    let sj = abs(fract(c / 1.5) - vec2<f32>(0.5));
    let joint = (1.0 - smoothstep(0.46, 0.5, max(sj.x, sj.y))) * shown;
    var walk = vec3<f32>(0.21, 0.205, 0.195) * mix(0.8, 1.1, n1) * mix(1.0, 0.86, 1.0 - joint);
    let curb = max((1.0 - smoothstep(0.0, 0.25 + fw, abs(e.x - road.x))) * in_sx, (1.0 - smoothstep(0.0, 0.25 + fw, abs(e.y - road.y))) * in_sy);
    walk = mix(walk, vec3<f32>(0.30, 0.295, 0.28), curb * shown);
    let verge = select(0.0, (1.0 - smoothstep(road.x + 1.4, road.x + 1.4 + fw, e.x)) * in_sx, !ax)
              + select(0.0, (1.0 - smoothstep(road.y + 1.4, road.y + 1.4 + fw, e.y)) * in_sy, !ay);
    let lawn = vec3<f32>(0.062, 0.085, 0.030) * mix(0.72, 1.18, ec_fbm(c * 0.3 + vec2<f32>(5.0)));
    walk = mix(walk, lawn, clamp(verge, 0.0, 1.0) * (1.0 - curb));
    let col = mix(walk, asphalt, road_w);
    // where a street is a fraction of a pixel it is a tint, not a line: weaker past a few metres a pixel
    let far = 1.0 - 0.4 * smoothstep(3.0, 12.0, fw);
    return vec4<f32>(col, street_w * town * far * earth_city.opt.z);
}
#endif
#ifdef EARTH_LAWN
// --- LAWN on the Whole World ground (lawn/mod.rs, lawn/lawn.wgsl; after SmartImposter, MIT) --------------------------
// The terrain's parallax grass layer, past the blade rings' end (they stand on the near patch, to the mid radius), to
// WGR_LAWN_EARTH_END, wherever the imagery is meadow. Group 4 bindings 9..13 (gfx3d ConformGroup with_lawn).
@group(4) @binding(9) var<uniform> earth_lawn_p: LawnParams;
@group(4) @binding(10) var earth_lawn_hc: texture_2d<f32>;
@group(4) @binding(11) var earth_lawn_alb: texture_2d<f32>;
@group(4) @binding(12) var earth_lawn_nrm: texture_2d<f32>;
@group(4) @binding(13) var earth_lawn_samp: sampler;
// How much the imagery's colour (sRGB) is meadow: TerrainWgpu::UploadEarthGrass's rule for the blades' geography (green
// dominant, neither the dark of a canopy nor the grey of road, roof and rock, nor water or snow; dry grass counts too),
// with soft edges instead of its yes / no.
fn earth_lawn_meadow(c: vec3<f32>) -> f32 {
    let lum = dot(c, vec3<f32>(0.299, 0.587, 0.114));
    let gr = c.g / max(c.r, 1e-3);
    let gb = c.g / max(c.b, 1e-3);
    let meadow = smoothstep(0.91, 0.97, gr) * smoothstep(1.06, 1.14, gb) * smoothstep(0.14, 0.18, lum);
    let dry = (1.0 - smoothstep(0.97, 1.0, gr)) * smoothstep(1.10, 1.18, gb) * (1.0 - smoothstep(0.10, 0.13, c.r - c.g))
            * smoothstep(0.26, 0.30, lum);
    return max(meadow, 0.8 * dry) * (1.0 - smoothstep(0.72, 0.78, lum));
}
#endif
const EH_PER_ROW: i32 = 16;  // EarthHeightCache::SlotsPerRow
const EH_ROWS: i32 = 17;     // EarthHeightCache::LookupRowsPerLevel
const EH_MAX_LEVEL: i32 = 15;
const EH_RADIUS: f32 = 6378137.0;
const EH_ANCHOR: f32 = 6400.0;
// metres a texel may span per metre of distance: 5 m at 1 km (finer than the node grid there: a node 1 km away
// is 330-660 m wide, 10-20 m between vertices). EarthGroundNodes' Detail.
const EH_DETAIL: f32 = 0.005;

fn eh_u24(c: vec4<f32>) -> i32 {
    return i32(round(c.r * 255.0)) + i32(round(c.g * 255.0)) * 256 + i32(round(c.b * 255.0)) * 65536;
}
// The atlas slot of tile (level, tx, ty), or -1 when it is not resident.
fn eh_slot(level: i32, tx: i32, ty: i32) -> i32 {
    let n = 1 << u32(level);
    if (ty < 0 || ty >= n) { return -1; }
    let x = ((tx % n) + n) % n;
    let row = level * EH_ROWS;
    let ox = eh_u24(textureLoad(earth_height_lut, vec2<i32>(0, row), 0));
    let oy = eh_u24(textureLoad(earth_height_lut, vec2<i32>(1, row), 0));
    let dx = ((x - ox) % n + n) % n;
    let dy = ty - oy;
    if (dx >= 16 || dy < 0 || dy >= 16) { return -1; }
    let e = textureLoad(earth_height_lut, vec2<i32>(dx, row + 1 + dy), 0);
    if (e.a < 0.5) { return -1; }
    return eh_u24(e);
}
// A Terrarium-encoded texel's height (m).
fn eh_decode(c: vec4<f32>) -> f32 {
    return round(c.r * 255.0) * 256.0 + round(c.g * 255.0) + round(c.b * 255.0) / 256.0 - 32768.0;
}
// One texel (lx, ly may step one past the tile's edge into its neighbour): (height, 1) or (0, 0) when not resident.
fn eh_texel(level: i32, tx: i32, ty: i32, lx: i32, ly: i32) -> vec2<f32> {
    var x = tx;
    var y = ty;
    var px = lx;
    var py = ly;
    if (px < 0) { x = x - 1; px = px + 256; } else if (px > 255) { x = x + 1; px = px - 256; }
    if (py < 0) { y = y - 1; py = py + 256; } else if (py > 255) { y = y + 1; py = py - 256; }
    let slot = eh_slot(level, x, y);
    if (slot < 0) { return vec2<f32>(0.0, 0.0); }
    let c = textureLoad(earth_heights, vec2<i32>((slot % EH_PER_ROW) * 256 + px, (slot / EH_PER_ROW) * 256 + py), 0);
    return vec2<f32>(eh_decode(c), 1.0);
}
struct EhPoint {
    tile: vec2<i32>,
    local: vec2<f32>, // texels, [0, 256)
};
// A point of node (nz, nx, ny) at its (u, v) as a tile of zoom `level` and a place in it, without losing precision.
fn eh_point(level: i32, nz: i32, nx: i32, ny: i32, uv: vec2<f32>) -> EhPoint {
    if (level <= nz) {
        let s = u32(nz - level);
        let mask = (1 << s) - 1;
        return EhPoint(vec2<i32>(nx >> s, ny >> s),
                       (vec2<f32>(f32(nx & mask), f32(ny & mask)) + uv) / f32(1 << s) * 256.0);
    }
    let s = u32(level - nz);
    let scaled = uv * f32(1 << s);
    let whole = floor(scaled);
    return EhPoint(vec2<i32>(nx << s, ny << s) + vec2<i32>(whole), (scaled - whole) * 256.0);
}
// The bilinear patch of four texels at (t.x, t.y): (height, its slope per texel east, per texel south).
fn eh_bilinear(a: f32, b: f32, c: f32, d: f32, t: vec2<f32>) -> vec3<f32> {
    return vec3<f32>(mix(mix(a, b, t.x), mix(c, d, t.x), t.y), mix(b - a, d - c, t.y), mix(c - a, d - b, t.x));
}
// Bilinear height at zoom `level` and its slope: (height, slope per texel east, per texel south, 1), or zeros when a
// texel is not resident.
fn eh_height_level(level: i32, nz: i32, nx: i32, ny: i32, uv: vec2<f32>) -> vec4<f32> {
    let p = eh_point(level, nz, nx, ny, uv);
    let q = p.local - 0.5;
    let i = floor(q);
    let t = q - i;
    let ix = i32(i.x);
    let iy = i32(i.y);
    if (ix >= 0 && ix < 255 && iy >= 0 && iy < 255) {
        // all four in this tile (every sample but the tile's edge rows): its slot once, not per texel
        let slot = eh_slot(level, p.tile.x, p.tile.y);
        if (slot < 0) { return vec4<f32>(0.0); }
        let o = vec2<i32>((slot % EH_PER_ROW) * 256 + ix, (slot / EH_PER_ROW) * 256 + iy);
        let ta = eh_decode(textureLoad(earth_heights, o, 0));
        let tb = eh_decode(textureLoad(earth_heights, o + vec2<i32>(1, 0), 0));
        let tc = eh_decode(textureLoad(earth_heights, o + vec2<i32>(0, 1), 0));
        let td = eh_decode(textureLoad(earth_heights, o + vec2<i32>(1, 1), 0));
        return vec4<f32>(eh_bilinear(ta, tb, tc, td, t), 1.0);
    }
    let a = eh_texel(level, p.tile.x, p.tile.y, ix, iy);
    let b = eh_texel(level, p.tile.x, p.tile.y, ix + 1, iy);
    let c = eh_texel(level, p.tile.x, p.tile.y, ix, iy + 1);
    let d = eh_texel(level, p.tile.x, p.tile.y, ix + 1, iy + 1);
    if (a.y * b.y * c.y * d.y < 0.5) { return vec4<f32>(0.0); }
    return vec4<f32>(eh_bilinear(a.x, b.x, c.x, d.x, t), 1.0);
}
// The height at a point, from the zoom its distance asks for (blended with the next finer one, so the height is a
// continuous function of place and camera and neighbouring nodes agree on their shared edge), falling back to the
// nearest resident ancestor.
fn eh_height(level_f: f32, nz: i32, nx: i32, ny: i32, uv: vec2<f32>, cos_lat: f32) -> vec3<f32> {
    // returns (height, its slope east, its slope north), the slopes in metres a metre
    let texel0 = 40075016.0 * max(cos_lat, 1e-4) / 256.0; // metres a texel at zoom 0
    let l0 = i32(floor(level_f));
    var h = vec3<f32>(0.0);
    var found = false;
    for (var l = l0; l >= 0; l = l - 1) {
        let r = eh_height_level(l, nz, nx, ny, uv);
        if (r.w > 0.5) {
            h = vec3<f32>(r.x, vec2<f32>(r.y, -r.z) * (f32(1 << u32(l)) / texel0));
            found = true;
            break;
        }
    }
    let t = level_f - f32(l0);
    if (found && t > 0.001 && l0 + 1 <= EH_MAX_LEVEL) {
        let r = eh_height_level(l0 + 1, nz, nx, ny, uv);
        if (r.w > 0.5) {
            h = mix(h, vec3<f32>(r.x, vec2<f32>(r.y, -r.z) * (f32(1 << u32(l0 + 1)) / texel0)), t);
        }
    }
    return h;
}
// Node of the mercator quadtree (conform mode 3), as EngineWgpu::SubmitEarthNode packs it:
// conform0 = (latitude of its north edge - origin latitude, its north Gudermannian Y, its Y span, west longitude -
// origin longitude), conform1 = (longitude span, sin(origin latitude), morph start, morph end) -- radians and
// metres -- conform2 = (x, y as bits, 3 = mode, zoom).
struct EarthNode {
    dp_north: f32, y_north: f32, d_y: f32, dl_west: f32, d_lon: f32, sin_p0: f32, cos_p0: f32,
    nz: i32, nx: i32, ny: i32,
};
fn earth_node(obj: Object) -> EarthNode {
    let sp = obj.conform1.y;
    return EarthNode(obj.conform0.x, obj.conform0.y, obj.conform0.z, obj.conform0.w, obj.conform1.x, sp,
                     sqrt(max(1.0 - sp * sp, 0.0)), i32(round(obj.conform2.w)),
                     bitcast<i32>(obj.conform2.x), bitcast<i32>(obj.conform2.y));
}
// The ground point of node `n` at (u, v), height `h` above the sea datum, camera-relative, in the origin's
// tangent-plane frame (EarthFrame.hpp ToLocal; the y is the height less the curvature drop, as the patch meshes
// were). From differences only -- the latitude's by the Gudermannian difference, the longitude's by haversines --
// so a point near the camera is exact to millimetres in f32. Also returns cos(latitude) in .w.
fn earth_node_point(n: EarthNode, uv: vec2<f32>, h: f32) -> vec4<f32> {
    let dyv = -uv.y * n.d_y;
    let num = 2.0 * cosh(n.y_north + dyv * 0.5) * sinh(dyv * 0.5);
    let den = 1.0 + sinh(n.y_north + dyv) * sinh(n.y_north);
    let dp = n.dp_north + atan2(num, den);
    let dl = n.dl_west + uv.x * n.d_lon;
    let cp = n.cos_p0 * cos(dp) - n.sin_p0 * sin(dp);
    let sh = sin(dl * 0.5);
    let hav = 2.0 * sh * sh;
    let sq = sin(dp * 0.5);
    let east = cp * sin(dl);
    let north = sin(dp) + n.sin_p0 * cp * hav;
    let drop = 2.0 * sq * sq + n.cos_p0 * cp * hav;
    let world = vec3<f32>(EH_ANCHOR + EH_RADIUS * east, h - EH_RADIUS * drop, EH_ANCHOR + EH_RADIUS * north);
    return vec4<f32>(world - frame.cam_pos.xyz, cp);
}
// How much of the sun reaches the Earth ground at world point p [0, 1]: from the finer cascade where p is inside
// it (with a margin to blend), else the coarser, else 1. The edge is softened over about a texel of rise.
fn earth_shadow_cascade(c: vec4<f32>, offset: f32, p: vec3<f32>, band_texel: f32) -> f32 {
    let t = (p.xz - c.xy) / c.z - 0.5;
    let base = floor(t);
    let f = t - base;
    let n = i32(c.w);
    let i = clamp(vec2<i32>(base), vec2<i32>(0), vec2<i32>(n - 2));
    let o = vec2<i32>(i32(offset), 0);
    let a = textureLoad(earth_shadow_map, o + i, 0).x;
    let b = textureLoad(earth_shadow_map, o + i + vec2<i32>(1, 0), 0).x;
    let cc = textureLoad(earth_shadow_map, o + i + vec2<i32>(0, 1), 0).x;
    let d = textureLoad(earth_shadow_map, o + i + vec2<i32>(1, 1), 0).x;
    let threshold = mix(mix(a, b, f.x), mix(cc, d, f.x), f.y);
    // a texel of rise (at this sun) of bias, so the threshold's own coarseness never shades a lit slope, and as
    // much again of soft edge (band_texel: the texel that is measured in, see earth_terrain_lit)
    let band = band_texel * (0.5 + earth_shadow_place.info.x) + 2.0;
    return smoothstep(threshold - band, threshold + band, p.y + band);
}
fn earth_terrain_lit(p: vec3<f32>) -> f32 {
    if (earth_shadow_place.info.y < 0.5) { return 1.0; }
    let c0 = earth_shadow_place.c0;
    let c1 = earth_shadow_place.c1;
    let in0 = min(min(p.x - c0.x, p.z - c0.y), min(c0.x + c0.z * c0.w - p.x, c0.y + c0.z * c0.w - p.z));
    let in1 = min(min(p.x - c1.x, p.z - c1.y), min(c1.x + c1.z * c1.w - p.x, c1.y + c1.z * c1.w - p.z));
    if (in1 <= c1.z) { return 1.0; }
    // Near the fine cascade the coarse one's bias and soft edge narrow toward the fine one's (from its own 128 m
    // texel 2 km out to two fine texels at the edge), and the two blend over 2 km: with each keeping its own, the
    // coarse shadows stood smaller and softer, a faint seam 4 km from the camera (2026-10-25).
    let coarse_band = mix(2.0 * c0.z, c1.z, smoothstep(0.0, 2000.0, -in0));
    let far = mix(1.0, earth_shadow_cascade(c1, c1.w, p, coarse_band), smoothstep(c1.z, 8.0 * c1.z, in1));
    if (in0 <= c0.z) { return far; }
    return mix(far, earth_shadow_cascade(c0, 0.0, p, c0.z), smoothstep(c0.z, 128.0 * c0.z, in0));
}
// EARTH-CANOPY-SHADOW (earth_shadow.wgsl, WGR_EARTH_CANOPY_SHADOW): the crowns' optical depth on the way to the sun, in the
// map's second channel (info.z = 1 when the shown map counted them; off: never read), blended between the
// cascades as earth_terrain_lit blends them. Returns the share of the sun that passes: a crown lets 15 % through
// (WW-CANOPY-SUN's 85 % cap), so 1 - 0.85 (1 - exp(-depth)).
fn earth_canopy_depth(c: vec4<f32>, offset: f32, p: vec3<f32>) -> f32 {
    let t = (p.xz - c.xy) / c.z - 0.5;
    let base = floor(t);
    let f = t - base;
    let n = i32(c.w);
    let i = clamp(vec2<i32>(base), vec2<i32>(0), vec2<i32>(n - 2));
    let o = vec2<i32>(i32(offset), 0);
    let a = textureLoad(earth_shadow_map, o + i, 0).y;
    let b = textureLoad(earth_shadow_map, o + i + vec2<i32>(1, 0), 0).y;
    let cc = textureLoad(earth_shadow_map, o + i + vec2<i32>(0, 1), 0).y;
    let d = textureLoad(earth_shadow_map, o + i + vec2<i32>(1, 1), 0).y;
    return max(mix(mix(a, b, f.x), mix(cc, d, f.x), f.y), 0.0);
}
fn earth_canopy_lit(p: vec3<f32>) -> f32 {
    if (earth_shadow_place.info.y < 0.5 || earth_shadow_place.info.z < 0.5) { return 1.0; } // no map, or no crowns in it
    let c0 = earth_shadow_place.c0;
    let c1 = earth_shadow_place.c1;
    let in0 = min(min(p.x - c0.x, p.z - c0.y), min(c0.x + c0.z * c0.w - p.x, c0.y + c0.z * c0.w - p.z));
    let in1 = min(min(p.x - c1.x, p.z - c1.y), min(c1.x + c1.z * c1.w - p.x, c1.y + c1.z * c1.w - p.z));
    if (in1 <= c1.z) { return 1.0; }
    let far = mix(0.0, earth_canopy_depth(c1, c1.w, p), smoothstep(c1.z, 8.0 * c1.z, in1));
    var depth = far;
    if (in0 > c0.z) {
        depth = mix(far, earth_canopy_depth(c0, 0.0, p), smoothstep(c0.z, 128.0 * c0.z, in0));
    }
    return 1.0 - 0.85 * (1.0 - exp(-depth));
}
// --- EARTH-COAST: the shore per pixel ----------------------------------------------------------------------------
// After SmartImposter (github.com/SamG-Coder/SmartImposter, MIT): its tiles carry a signed distance to the drawn water
// and globe.rchit filters it per pixel for the shallows, the foam, the wet strip and the beach. Ours rides in the
// elevation atlas's alpha (EarthHeightCache::CoastField: 128 + 8 x texels, + land, +-16 texels), with the ETOPO grid
// above for where the pyramid holds no tile.
struct EarthCoast {
    sd: f32,    // signed distance to the shore, metres (+ land, - sea); +-1e7: farther than any source reaches
    depth: f32, // metres of water under the sea level here (0 on land), from the heights
    cell: f32,  // metres a texel of the source spans (how sharp sd is)
    known: f32, // 1 when a source answered
};
fn earth_coast_mode() -> u32 { return textureDimensions(earth_ocean).x; }
// One texel of the height atlas as (field byte 0..255, height, 1), or zeros when its tile is not resident.
fn eh_coast_texel(level: i32, tx: i32, ty: i32, lx: i32, ly: i32) -> vec3<f32> {
    var x = tx;
    var y = ty;
    var px = lx;
    var py = ly;
    if (px < 0) { x = x - 1; px = px + 256; } else if (px > 255) { x = x + 1; px = px - 256; }
    if (py < 0) { y = y - 1; py = py + 256; } else if (py > 255) { y = y + 1; py = py - 256; }
    let slot = eh_slot(level, x, y);
    if (slot < 0) { return vec3<f32>(0.0); }
    let c = textureLoad(earth_heights, vec2<i32>((slot % EH_PER_ROW) * 256 + px, (slot / EH_PER_ROW) * 256 + py), 0);
    return vec3<f32>(c.a * 255.0, eh_decode(c), 1.0);
}
// The field and the height at zoom `level`, bilinear, at the z19 position ref19 + off19 (EarthTileCache's tile mode:
// integers and a fraction, so the place is exact): (field byte, height, 1), or zeros when a texel is not resident.
fn eh_coast_level(level: i32, ref19: vec2<f32>, off19: vec2<f32>) -> vec3<f32> {
    let s = u32(19 - level);
    let r = vec2<i32>(ref19);
    let tile = vec2<i32>(r.x >> s, r.y >> s);
    let m = (1 << s) - 1;
    let local = (vec2<f32>(f32(r.x & m), f32(r.y & m)) + off19) / f32(1u << s) * 256.0;
    let q = local - 0.5;
    let i = floor(q);
    let t = q - i;
    let ix = i32(i.x);
    let iy = i32(i.y);
    if (ix >= 0 && ix < 255 && iy >= 0 && iy < 255) {
        // all four in this tile (every pixel but the tile's edge rows): its slot once, not per texel
        let slot = eh_slot(level, tile.x, tile.y);
        if (slot < 0) { return vec3<f32>(0.0); }
        let o = vec2<i32>((slot % EH_PER_ROW) * 256 + ix, (slot / EH_PER_ROW) * 256 + iy);
        let ta = textureLoad(earth_heights, o, 0);
        let tb = textureLoad(earth_heights, o + vec2<i32>(1, 0), 0);
        let tc = textureLoad(earth_heights, o + vec2<i32>(0, 1), 0);
        let td = textureLoad(earth_heights, o + vec2<i32>(1, 1), 0);
        let fa = vec2<f32>(ta.a * 255.0, eh_decode(ta));
        let fb = vec2<f32>(tb.a * 255.0, eh_decode(tb));
        let fc = vec2<f32>(tc.a * 255.0, eh_decode(tc));
        let fd = vec2<f32>(td.a * 255.0, eh_decode(td));
        return vec3<f32>(mix(mix(fa, fb, t.x), mix(fc, fd, t.x), t.y), 1.0);
    }
    let a = eh_coast_texel(level, tile.x, tile.y, ix, iy);
    let b = eh_coast_texel(level, tile.x, tile.y, ix + 1, iy);
    let c = eh_coast_texel(level, tile.x, tile.y, ix, iy + 1);
    let d = eh_coast_texel(level, tile.x, tile.y, ix + 1, iy + 1);
    if (a.z * b.z * c.z * d.z < 0.5) { return vec3<f32>(0.0); }
    return vec3<f32>(mix(mix(a.xy, b.xy, t.x), mix(c.xy, d.xy, t.x), t.y), 1.0);
}
// The ETOPO grid at a place: (signed coast distance in cells, elevation m, ocean flag 0..1), bilinear.
fn earth_ocean_at(lat: f32, lon: f32) -> vec3<f32> {
    let g = vec2<f32>((lon + 180.0) * 12.0 - 0.5, (90.0 - lat) * 12.0 - 0.5);
    let i = floor(g);
    let t = g - i;
    let x0 = ((i32(i.x) % 4320) + 4320) % 4320;
    let x1 = (x0 + 1) % 4320;
    let y0 = clamp(i32(i.y), 0, 2159);
    let y1 = min(y0 + 1, 2159);
    let a = textureLoad(earth_ocean, vec2<i32>(x0, y0), 0);
    let b = textureLoad(earth_ocean, vec2<i32>(x1, y0), 0);
    let c = textureLoad(earth_ocean, vec2<i32>(x0, y1), 0);
    let d = textureLoad(earth_ocean, vec2<i32>(x1, y1), 0);
    let v = mix(mix(a, b, t.x), mix(c, d, t.x), t.y);
    // the elevation's two bytes do not filter: the nearest cell's
    var n = a;
    if (t.x >= 0.5 && t.y < 0.5) { n = b; } else if (t.x < 0.5 && t.y >= 0.5) { n = c; } else if (t.x >= 0.5 && t.y >= 0.5) { n = d; }
    let e = round(n.r * 255.0) * 256.0 + round(n.g * 255.0) - 32768.0;
    return vec3<f32>((v.b * 255.0 - 128.0) / 4.0, e, v.a);
}
// The shore at a ground pixel: the finest resident pyramid level no finer than the pixel asks for (its texel about
// the pixel's footprint), else the ETOPO grid.
fn earth_coast(ref19: vec2<f32>, off19: vec2<f32>, footprint: f32) -> EarthCoast {
    let merc_y = (ref19.y + off19.y) / 524288.0;
    let k = 3.14159265 * (1.0 - 2.0 * merc_y);
    let cos_lat = 1.0 / cosh(k);
    let texel0 = 40075016.0 * cos_lat / 256.0; // metres a texel at zoom 0
    let want = i32(clamp(floor(log2(texel0 / max(footprint, 0.05))), 0.0, f32(EH_MAX_LEVEL)));
    for (var l = want; l >= max(want - 6, 0); l = l - 1) {
        let r = eh_coast_level(l, ref19, off19);
        if (r.z > 0.5) {
            let cell = texel0 / f32(1 << u32(l));
            var sd = (r.x - 128.0) / 8.0 * cell;
            if (abs(r.x - 128.0) > 126.0) { sd = sign(r.x - 128.0) * 1.0e7; } // saturated: beyond the field's reach
            // the ETOPO grid's flood fill vetoes a "sea" more than 3 of its cells from the ocean (a depression inland;
            // tiles baked before the grid had loaded carry no veto of their own)
            if (sd < 0.0 && earth_coast_mode() > 2u) {
                let o = earth_ocean_at(degrees(atan(sinh(k))), (ref19.x + off19.x) / 524288.0 * 360.0 - 180.0);
                if (o.x > 3.0) { sd = 1.0e7; }
            }
            return EarthCoast(sd, max(-r.y, 0.0), cell, 1.0);
        }
    }
    if (earth_coast_mode() > 2u) {
        let lat = degrees(atan(sinh(k)));
        let lon = (ref19.x + off19.x) / 524288.0 * 360.0 - 180.0;
        let o = earth_ocean_at(lat, lon);
        let cell = 9266.0 * sqrt(max(cos_lat, 0.05));
        var sd = o.x * cell;
        if (abs(o.x) > 31.5) { sd = sign(o.x) * 1.0e7; }
        // the ocean flag decides the sign where the distance is ambiguous (a cell's own state)
        if (o.z > 0.5 && sd > 0.0) { sd = -0.5 * cell; }
        return EarthCoast(sd, max(-o.y, 0.0), cell, 1.0);
    }
    return EarthCoast(1.0e7, 0.0, 1.0e7, 0.0);
}

// --- EARTH-COVER / EARTH-MATERIAL-GROUND: a material-first ground to the horizon ---------------------------------
// After SmartImposter (github.com/SamG-Coder/SmartImposter, MIT; globe.rchit groundMaterial, dem.rs cover_warp, see
// THIRD_PARTY_NOTICES.md): the ground's albedo is calibrated materials blended by ESA WorldCover's class shares at
// every distance, lit once by our own sun -- not the photograph, which brings its own sun, shadows, season and haze.
// The shares ride the elevation pyramid's cover atlas (EarthHeightCache::CoverFractions: 64 x 64 texels a tile in two
// halves, (trees, grass/shrub/moss, cropland, built-up) and (bare, snow, water, wetland)), through the same lookup as
// the heights. The photograph stays only as (a) a de-lit, low-frequency hue inside each class (its chromaticity at a
// ~40 m footprint, clamped to the class's plausible range, never its lightness: no baked shadow, winter tile or haze
// survives), with a strength knob (WGR_EARTH_MATERIAL_TINT), (b) towns (built-up keeps most of the photo: roofs and
// streets), (c) the inland water, and (d) where WorldCover has no answer yet or at all.
struct EarthCover {
    a: vec4<f32>, // trees, grass/shrub/moss, cropland, built-up (shares, summing with b to 1)
    b: vec4<f32>, // bare, snow and ice, water, wetland
    known: f32,   // 0 where no resident tile holds cover here
};
const ECV_TILE: f32 = 64.0; // EarthHeightCache::CoverTile
// The cover at z19 position ref19 + off19 from the finest resident pyramid tile no finer than the footprint asks for
// (falling back to coarser ones; zoom 6 is the coarsest that carries cover), bilinear inside the tile.
fn earth_cover(slot: u32, ref19: vec2<f32>, off19: vec2<f32>, footprint: f32, distance: f32) -> EarthCover {
    var o: EarthCover;
    o.a = vec4<f32>(0.0);
    o.b = vec4<f32>(0.0);
    o.known = 0.0;
    if (slot == 0u) { return o; }
    let merc_y = (ref19.y + off19.y) / 524288.0;
    let cos_lat = 1.0 / cosh(3.14159265 * (1.0 - 2.0 * merc_y));
    let texel0 = 40075016.0 * cos_lat / ECV_TILE; // metres a cover texel spans at zoom 0
    // the finest level the ground nodes hold here (earth_node_level: what the vertex stage reads), at most one finer
    // than the footprint asks: a wish finer than the resident tiles cost three lookups a level on the way down
    let want = i32(clamp(min(floor(earth_node_level(distance, cos_lat)), floor(log2(texel0 / max(footprint, 1.0))) + 1.0),
                         6.0, f32(EH_MAX_LEVEL)));
    let dim = vec2<f32>(textureDimensions(textures[slot], 0));
    let r = vec2<i32>(ref19);
    for (var l = want; l >= 6; l = l - 1) {
        let s = u32(19 - l);
        let span = f32(1u << s);
        let m = (1 << s) - 1;
        let inside = vec2<f32>(f32(r.x & m), f32(r.y & m)) + off19; // z19 tiles from the level-l tile's corner
        let step = floor(inside / span);
        let tile = vec2<i32>(r.x >> s, r.y >> s) + vec2<i32>(step);
        let slot_i = eh_slot(l, tile.x, tile.y);
        if (slot_i < 0) { continue; }
        let local = clamp((inside - step * span) / span * ECV_TILE, vec2<f32>(0.5), vec2<f32>(ECV_TILE - 0.5));
        let corner = vec2<f32>(f32((slot_i % EH_PER_ROW) * 128), f32((slot_i / EH_PER_ROW) * 64));
        let a = textureSampleLevel(textures[slot], samplers[3], (corner + local) / dim, 0.0);
        let b = textureSampleLevel(textures[slot], samplers[3], (corner + vec2<f32>(ECV_TILE, 0.0) + local) / dim, 0.0);
        let k = dot(a, vec4<f32>(1.0)) + dot(b, vec4<f32>(1.0));
        if (k < 0.3) { continue; } // this tile's cover is not in yet (or unknown): a coarser one
        o.a = a / k;
        o.b = b / k;
        o.known = smoothstep(0.3, 0.8, k);
        return o;
    }
    return o;
}
// the material's own lightness with the photo's hue: its chromaticity clamped to the class's plausible range
// (+-25 % a channel: wider let the photo's greens turn meadows lime), never its lightness
fn emg_tint(mat: vec3<f32>, photo: vec3<f32>, s: f32) -> vec3<f32> {
    let lw = vec3<f32>(0.2126, 0.7152, 0.0722);
    let ml = max(dot(mat, lw), 1.0e-5);
    let mc = mat / ml;
    var pc = clamp(photo / max(dot(photo, lw), 1.0e-5), mc * 0.75, mc * 1.25);
    pc = pc / max(dot(pc, lw), 1.0e-5);
    return ml * mix(mc, pc, s);
}
// EARTH-MATERIAL-GROUND round 4: where WorldCover has no answer (yet or at all) the pure material ground does not fall
// back to the photograph: a neutral class blend by latitude and altitude (temperate mosaic of meadow, fields and wood;
// boreal and tundra toward the poles, rainforest toward the equator; above the treeline scree, grass and snow).
fn emg_neutral(lat: f32, alt: f32) -> EarthCover {
    let alat = abs(lat) * 57.29578;
    let treeline = 1900.0 - 48.0 * clamp(alat - 45.0, 0.0, 25.0) + 30.0 * clamp(45.0 - alat, 0.0, 15.0);
    let tropic = 1.0 - smoothstep(18.0, 28.0, alat);
    let polar = smoothstep(58.0, 70.0, alat);
    let alp = smoothstep(treeline - 150.0, treeline + 250.0, alt);
    let high = smoothstep(treeline + 600.0, treeline + 1200.0, alt);
    var o: EarthCover;
    // trees, grass, crop, built | bare, snow, water, wet
    o.a = mix(mix(vec4<f32>(0.32, 0.36, 0.28, 0.02), vec4<f32>(0.6, 0.3, 0.1, 0.0), tropic), vec4<f32>(0.25, 0.45, 0.0, 0.0), polar);
    o.b = mix(vec4<f32>(0.0, 0.0, 0.0, 0.02), vec4<f32>(0.2, 0.05, 0.0, 0.05), polar);
    o.a = o.a * vec4<f32>(1.0 - alp, 1.0 - 0.5 * alp, 1.0 - alp, 1.0 - alp);
    o.b = o.b + vec4<f32>(0.5 * alp * (1.0 - high), 0.8 * high, 0.0, 0.0);
    let k = dot(o.a, vec4<f32>(1.0)) + dot(o.b, vec4<f32>(1.0));
    o.a = o.a / k;
    o.b = o.b / k;
    o.known = 1.0;
    return o;
}
// What earth_material_ground chooses for a pixel: the far-field colour (every scan detail has mean 1, so this is what
// the ground averages to from a distance) and the scan layers that carry its detail near and mid range.
struct EmgOut {
    albedo: vec3<f32>, // linear
    layer_a: u32,      // the dominant scan layer of the ground-material atlas (255: none -- canopy, water)
    layer_b: u32,      // the second, near the camera
    share_b: f32,
    photo_detail: f32, // how much of the photograph's luminance detail shows (bare rock, cliffs, glaciers)
};
// two value noises from one set of corner hashes (EARTH-MATERIAL-GROUND round 3: the bands that share a scale share
// the hashing; each hash's 32 bits give two independent 16-bit lattices)
fn er2_hash2(c: vec2<i32>) -> vec2<f32> {
    let b = bitcast<vec2<u32>>(c);
    var h = (b.x * 1597334677u) ^ (b.y * 3812015801u);
    h = (h ^ (h >> 16u)) * 2246822519u;
    h = (h ^ (h >> 13u)) * 3266489917u;
    h = h ^ (h >> 16u);
    return vec2<f32>(f32(h & 65535u), f32(h >> 16u)) / 65535.0;
}
fn er2_noise2(p: vec2<f32>) -> vec2<f32> {
    let i = vec2<i32>(floor(p));
    let f = fract(p);
    let s = f * f * (vec2<f32>(3.0) - 2.0 * f);
    let a = er2_hash2(i);
    let b = er2_hash2(i + vec2<i32>(1, 0));
    let c = er2_hash2(i + vec2<i32>(0, 1));
    let d = er2_hash2(i + vec2<i32>(1, 1));
    return mix(mix(a, b, s.x), mix(c, d, s.x), s.y);
}
// the two heaviest scan layers, one candidate at a time (round 3: no local array, no scratch memory)
struct EmgTop2 {
    a: u32,
    b: u32,
    wa: f32,
    wb: f32,
};
fn emg_top2(t: ptr<function, EmgTop2>, w: f32, i: u32) {
    if (w > (*t).wa) {
        (*t).wb = (*t).wa;
        (*t).b = (*t).a;
        (*t).wa = w;
        (*t).a = i;
    } else if (w > (*t).wb) {
        (*t).wb = w;
        (*t).b = i;
    }
}
// The material-first ground of a pixel. photo: the imagery (linear) at the pixel's footprint; coarse_srgb: the imagery
// (sRGB) at a few times that footprint (40 m at least); wxz: world metres (Earth-fixed noise); fp: the footprint (m);
// up: the ground normal's vertical; alt: metres above the sea; lat: radians; near_trees: 1 where the near patch's own
// tree models stand (their floor shows, not a canopy colour); tint: the photo hue's strength.
// Colours: linear albedos calibrated against SmartImposter's ground (README overview.jpg / from_above.jpg: sunlit
// meadow sRGB ~(124, 123, 53), an olive green with red about equal to green) and its GAIN table (sand 0.34, rock ~0.15).
// Round 3: the scan layers come from the pixel's two strongest classes only, and each class has its own scans (paving
// and asphalt belong to built-up cover alone, and only where the photograph there is not green); five noise calls
// where round 2 made ten.
fn earth_material_ground(cov: EarthCover, photo: vec3<f32>, coarse_srgb: vec3<f32>, wxz: vec2<f32>, fp: f32, up: f32,
                         alt: f32, lat: f32, near_trees: f32, tint: f32) -> EmgOut {
    // the class edges: tongues and islands from noise at ~140 and ~28 m (faded where the pixel is coarser), each class
    // with its own signs, sharpened where the pixel is fine enough to see an edge (SmartImposter's organic thresholds)
    let n140 = er2_noise2(wxz / 140.0 + vec2<f32>(13.1, 7.7)); // x: the edges' large band, y: the 140 m brightness
    let nA = n140.x;
    // (each band only while the pixel is fine enough to see it: the far ground pays for the large ones alone)
    var nB = 0.5;
    var clump = 0.5;
    if (fp < 30.0) {
        let n28 = er2_noise2(wxz / 28.0 + vec2<f32>(3.3, 91.0));
        nB = mix(n28.x, 0.5, smoothstep(8.0, 25.0, fp));
        clump = mix(n28.y, 0.5, smoothstep(8.0, 30.0, fp));
    }
    // (round 4, after SmartImposter's land pass of 2026-11-30, globe.rchit organic(): from a step's length, where two
    // covers meet -- only there -- a finer noise of ~8 m makes the edge ragged, tongues and islands of a few metres,
    // and the edge sharper, not a band a dozen metres wide in which one ground fades through the other)
    let near_e = 1.0 - smoothstep(0.4, 3.0, fp);
    if (near_e > 0.0) {
        let most = max(max(max(cov.a.x, cov.a.y), max(cov.a.z, cov.a.w)), max(max(cov.b.x, cov.b.y), max(cov.b.z, cov.b.w)));
        if (most < 0.97) {
            nB = nB + (er2_noise(wxz / 8.0 + vec2<f32>(9.0, 4.0)) - 0.5) * 0.7 * near_e;
        }
    }
    let edge = 1.0 - smoothstep(25.0, 140.0, fp);
    let sharp = mix(1.0, 2.4, edge) + 1.2 * near_e;
    // (classes 0..3 in fa, 4..7 in fb; bit 0 of the class flips the large band, bit 1 the small one. Round 3: vectors,
    // no local arrays: an array indexed by the top classes would put them in scratch memory)
    let sA = vec4<f32>(nA, 1.0 - nA, nA, 1.0 - nA);
    let sB = vec4<f32>(nB, nB, 1.0 - nB, 1.0 - nB);
    let gm = mix(vec4<f32>(1.0), vec4<f32>(0.3) + 0.9 * sA + 0.5 * sB, edge);
    var fa = pow(max(cov.a * gm, vec4<f32>(0.0)), vec4<f32>(sharp));
    var fb = pow(max(cov.b * gm, vec4<f32>(0.0)), vec4<f32>(sharp));
    let inv = 1.0 / max(dot(fa, vec4<f32>(1.0)) + dot(fb, vec4<f32>(1.0)), 1.0e-5);
    fa *= inv;
    fb *= inv;
    // the two strongest classes: they alone choose the scans
    let top1 = max(max(max(fa.x, fa.y), max(fa.z, fa.w)), max(max(fb.x, fb.y), max(fb.z, fb.w)));
    let ra = select(fa, vec4<f32>(-1.0), fa >= vec4<f32>(top1));
    let rb = select(fb, vec4<f32>(-1.0), fb >= vec4<f32>(top1));
    let top2 = max(max(max(ra.x, ra.y), max(ra.z, ra.w)), max(max(rb.x, rb.y), max(rb.z, rb.w)));
    let ga = select(vec4<f32>(0.0), fa, fa >= vec4<f32>(max(top2, 1.0e-6)));
    let gb = select(vec4<f32>(0.0), fb, fb >= vec4<f32>(max(top2, 1.0e-6)));
    // the photo's coarse colour, for choices inside a class (green crop or bare tilth, straw or sand)
    // (round 4: tint 0 is the pure material ground -- no photograph is loaded, and every choice it made is made by
    // Earth-fixed noise, altitude and the cover itself, as SmartImposter's ground is)
    let no_photo = tint < 0.001;
    let ps = coarse_srgb;
    let photo_coarse = srgb_to_linear(coarse_srgb);
    let sum = ps.r + ps.g + ps.b + 0.02;
    let gex = (2.0 * ps.g - ps.r - ps.b) / sum;
    var veg = clamp(gex * 9.0 - 0.1, 0.0, 1.0);
    var pale = smoothstep(0.36, 0.52, sum / 3.0) * (1.0 - veg);
    // the pixel's own photo green (sRGB-ish): a lawn, park or verge inside built-up cover is grass, never paving
    let pfs = sqrt(max(photo, vec3<f32>(0.0)));
    var veg_fine = clamp(((2.0 * pfs.g - pfs.r - pfs.b) / (pfs.r + pfs.g + pfs.b + 0.02)) * 9.0 - 0.1, 0.0, 1.0);
    // sand only by the sea or where the photo is truly bright and warm (a pale grey clearing inland is litter: the
    // Harz deadwood photographs near white)
    let warm = smoothstep(0.06, 0.16, (ps.r - ps.b) / sum * 3.0);
    var sandy = pale * max(1.0 - smoothstep(40.0, 120.0, alt), smoothstep(0.52, 0.64, sum / 3.0) * warm);
    if (no_photo) {
        // fields green or bare by the ~140 m field noise, pale (dry, stubble) on the large band; lawns and yards in a
        // town on the ~28 m clumps (fine pixels only: beyond, the yards' average); sand only on bare ground near the sea
        veg = smoothstep(0.38, 0.62, 1.0 - n140.y);
        pale = 0.6 * smoothstep(0.55, 0.8, nA) * (1.0 - veg);
        veg_fine = mix(smoothstep(0.3, 0.5, clump), 0.7, smoothstep(8.0, 30.0, fp));
        sandy = 1.0 - smoothstep(6.0, 25.0, alt);
    }
    // landform (SmartImposter's rules): rock wherever the slope is too steep for soil or snow, whatever the cover says;
    // above the treeline bare ground is scree, and steep ground there is cliff
    let alat = abs(lat) * 57.29578;
    let treeline = 1900.0 - 48.0 * clamp(alat - 45.0, 0.0, 25.0) + 30.0 * clamp(45.0 - alat, 0.0, 15.0);
    let alpine = smoothstep(treeline - 150.0, treeline + 250.0, alt + (nA - 0.5) * 200.0);
    let steep = smoothstep(0.80, 0.62, up + (nB - 0.5) * 0.08);
    let steep_snow = smoothstep(0.66, 0.5, up + (nB - 0.5) * 0.08); // snow clings to ~50 degrees
    let sheer = smoothstep(0.45, 0.3, up + (nB - 0.5) * 0.08);      // and is gone from rock faces past ~65
    // crowns of ~6 m from the air (gone once the pixel averages them)
    var crown = 0.5;
    if (fp < 7.0) { crown = mix(er2_noise(wxz / 6.0 + vec2<f32>(5.1, 2.9)), 0.5, smoothstep(2.0, 7.0, fp)); }
    // ~2.3 km: brightness and the conifer / broadleaf mix (one call)
    let n2300 = er2_noise2(wxz / 2300.0 + vec2<f32>(7.0, 3.0));
    let m1 = n2300.x;
    let kind = smoothstep(0.3, 0.7, n2300.y); // conifer 0 .. broadleaf 1
    let canopy = mix(vec3<f32>(0.030, 0.040, 0.016), vec3<f32>(0.050, 0.062, 0.020), kind)
               * (0.62 + 0.76 * crown) * (0.8 + 0.4 * clump);
    let floor_c = vec3<f32>(0.036, 0.029, 0.019);
    let near_floor = near_trees;
    let trees = mix(canopy, floor_c, near_floor);
    // (under the near patch's own trees the grass is shaded and damp: little straw)
    let dry = clamp(0.6 * pale + 0.35 * (nA - 0.3), 0.0, 1.0) * (1.0 - 0.7 * near_floor);
    let moss = smoothstep(0.62, 0.8, clump) * (1.0 - dry) * 0.6;
    let grass = mix(mix(vec3<f32>(0.088, 0.094, 0.030), vec3<f32>(0.135, 0.115, 0.064), dry), vec3<f32>(0.062, 0.070, 0.024), moss);
    let crop = mix(mix(vec3<f32>(0.100, 0.076, 0.050), vec3<f32>(0.19, 0.16, 0.095), pale), vec3<f32>(0.084, 0.092, 0.030), veg);
    let paved = 1.0 - smoothstep(0.3, 0.7, nB);
    var built = mix(mix(vec3<f32>(0.075, 0.072, 0.07), vec3<f32>(0.19, 0.18, 0.16), paved), photo, 0.7);
    if (no_photo) {
        // a town without the photograph (after SmartImposter's built-up ground, globe.rchit: yards of worn earth and
        // grass, a little grey gravel, never blotches of another colour): asphalt and paving, lawns and worn yards;
        // the roofs are the buildings', the streets the town plan's and the road ribbons'
        // (retest: the first cut's pale paving, 0.15, and straw yards read as white and yellow camouflage blobs over
        // the whole town: now mostly worn yards a little drier than the meadow beside it, hard surfaces dark and grey)
        let hard = mix(vec3<f32>(0.050, 0.050, 0.049), vec3<f32>(0.085, 0.080, 0.072), paved);
        let yard = mix(vec3<f32>(0.072, 0.076, 0.036), vec3<f32>(0.088, 0.080, 0.050), smoothstep(0.4, 0.7, nA));
        built = mix(hard, yard, veg_fine);
    }
    let rock = vec3<f32>(0.15, 0.14, 0.12);
    var bare = mix(mix(vec3<f32>(0.075, 0.06, 0.042), vec3<f32>(0.30, 0.26, 0.20), sandy * (1.0 - alpine)),
                   vec3<f32>(0.17, 0.16, 0.145), alpine);
    bare = mix(bare, floor_c * 1.3, near_floor * (1.0 - alpine));
    let snow = vec3<f32>(0.70, 0.72, 0.76);
    let water = select(mix(photo_coarse, vec3<f32>(0.012, 0.022, 0.026), 0.5), vec3<f32>(0.013, 0.024, 0.028), no_photo);
    var wet = vec3<f32>(0.050, 0.062, 0.030);
#ifdef EARTH_FAR_UNDERSTORY
    // EARTH-FAR-UNDERSTORY (WGR_EARTH_FAR_UNDERSTORY=1; SI-DEEP-AUDIT WP8, after SmartImposter d1785db, MIT): past the
    // near grass a wetland's ground takes its reeds' colour in stands -- olive where they are green, straw where the
    // large band says they are dry -- instead of one wet-meadow green to the horizon. Stands of ~60 m, only where the
    // pixel is too coarse for the blades (beyond about 1 m a pixel).
    if (fb.w > 0.01) {
        let stand = smoothstep(0.42, 0.62, er2_noise(wxz / 60.0 + vec2<f32>(57.0, 21.0)) * 0.7 + nB * 0.3);
        let reed = mix(vec3<f32>(0.064, 0.072, 0.033), vec3<f32>(0.125, 0.110, 0.062), smoothstep(0.35, 0.75, nA));
        wet = mix(wet, reed, 0.85 * stand * smoothstep(1.0, 4.0, fp));
    }
#endif
    var nat = trees * fa.x + grass * fa.y + crop * fa.z + bare * fb.x + wet * fb.w;
    let nat_w = fa.x + fa.y + fa.z + fb.x + fb.w;
    nat = mix(nat, rock * nat_w, steep);
    // coherent macro variation: brightness over ~2.3 km, ~520 m and ~140 m, warm / cool with the largest (Earth-fixed)
    let m2 = er2_noise(wxz / 520.0 + vec2<f32>(1.7, 9.2));
    let m3 = mix(n140.y, 0.5, smoothstep(30.0, 90.0, fp));
    let hue = mix(vec3<f32>(1.05, 1.0, 0.9), vec3<f32>(0.95, 1.01, 1.08), smoothstep(0.2, 0.8, 1.0 - m1));
    nat = nat * (mix(0.84, 1.16, m1) * mix(0.88, 1.12, m2) * mix(0.9, 1.1, m3)) * hue;
    if (!no_photo) { nat = emg_tint(max(nat, vec3<f32>(1.0e-4)), photo_coarse, tint); }
    let snow_w = fb.y * (1.0 - steep_snow);
    var o: EmgOut;
    o.albedo = nat + built * fa.w + snow * snow_w + mix(snow * 0.8, rock, sheer) * fb.y * steep_snow + water * fb.z;
    // the scan layers by weight, from the two strongest classes alone (atlas: 0 grass, 1 tilled soil, 2 rock, 3 asphalt,
    // 4 sand, 5 forest floor, 6 paving, 8 moss, 9 dry grass, 10 cliff, 11 snow, 12 scree, 13 lichen rock, 14 pebbles,
    // 15 wet grass, 16 glacier ice, 17 snow cliff)
    let soil = 1.0 - steep;
    // glacier where the snow class's photo is grey or blue (old ice, firn) rather than fresh white
    let ice = select(smoothstep(0.80, 0.62, sum / 3.0), smoothstep(0.6, 0.75, nA), no_photo) * alpine;
    let built_paved = ga.w * (1.0 - veg_fine);
    let rocky = ga.x + ga.y + ga.z + gb.x + gb.w;
    var tp: EmgTop2;
    tp.a = 255u;
    tp.b = 255u;
    tp.wa = 0.0;
    tp.wb = 0.0;
    emg_top2(&tp, (ga.y * (1.0 - dry) * (1.0 - moss) + ga.z * veg) * soil + ga.w * veg_fine, 0u); // grass, green crop, lawns
    emg_top2(&tp, ga.z * (1.0 - veg) * soil, 1u);                                       // tilled soil
    // (lowland bare cover is clear-cut, deadwood or a quarry floor: litter, never pale rock -- the Harz floor under
    // the near trees read pale in sun; rock comes from slope and altitude)
    emg_top2(&tp, built_paved * (1.0 - paved), 3u);                                     // asphalt
    emg_top2(&tp, gb.x * sandy * (1.0 - alpine) * soil, 4u);                             // sand
    emg_top2(&tp, (ga.x * near_floor + gb.x * (1.0 - sandy) * (1.0 - alpine)) * soil, 5u); // forest floor, lowland bare
    emg_top2(&tp, built_paved * paved, 6u);                                             // paving
    emg_top2(&tp, ga.y * moss * soil, 8u);                                               // moss
    emg_top2(&tp, ga.y * dry * soil, 9u);                                                // dry grass
    emg_top2(&tp, (rocky + gb.y * sheer) * max(steep, sheer) * (1.0 - 0.5 * (1.0 - alpine)), 10u); // cliff
    emg_top2(&tp, gb.y * (1.0 - steep_snow) * (1.0 - ice), 11u);                         // snow
    emg_top2(&tp, gb.x * alpine * soil, 12u);                                            // scree
    emg_top2(&tp, rocky * steep * 0.5 * (1.0 - alpine), 13u);                            // lichen rock
    emg_top2(&tp, gb.w * soil, 15u);                                                     // wet grass
    emg_top2(&tp, gb.y * (1.0 - steep_snow) * ice, 16u);                                 // glacier ice
    emg_top2(&tp, gb.y * steep_snow * (1.0 - sheer), 17u);                               // snow cliff
    // below 0.08 the pixel keeps its far-field colour (canopy, water)
    let a = select(255u, tp.a, tp.wa > 0.08);
    let b = tp.b;
    let wa = tp.wa;
    let wb = tp.wb;
    o.layer_a = a;
    o.layer_b = b;
    o.share_b = wb / max(wa + wb, 1.0e-4);
    // the photograph's luminance detail on bare rock, cliffs and glaciers (crevasses, strata, scree fans): the scans
    // cannot know them, and lightness detail that small carries no baked season or haze (never under the near trees:
    // a clearing's pale deadwood brightened their floor)
    o.photo_detail = select(clamp(fb.x * alpine + fb.y + steep * nat_w * 0.8, 0.0, 1.0), 0.0, no_photo);
    return o;
}
// The scan detail (mean 1) of a material-first pixel: the base laying of its layers (with relief, parallax and the
// near ground's normals) within a few tens of metres, then the same scan laid again at 4, 32 and 256 times its repeat
// (6 m, 47 m and 376 m tiles at 52 N) to kilometres, and the class's flat colour beyond (every scan averages to 1).
// Round 3 (cost): each macro laying spans 0.3 .. 4 texels a pixel (round 2: 0.25 .. 16), and the scales being 8 apart
// a laying's fade-out (2.4 .. 4) is exactly its coarser neighbour's fade-in (0.3 .. 0.5): a pixel reads ONE laying,
// two only inside that cross-fade (about a quarter of the pixels), where round 2 read two nearly everywhere. The
// coarsest keeps its long tail (nothing follows it). Powers of two keep every laying exact over the 256-tile wrap.
fn emg_detail(slot: u32, a_in: u32, b_in: u32, share_b: f32, t: vec2<f32>, lat: f32, dx: vec2<f32>, dy: vec2<f32>,
              view: vec3<f32>, distance: f32, sun_to: vec3<f32>, fp: f32, base_ok: bool) -> EgmTap {
    var o: EgmTap;
    o.d = vec4<f32>(1.0, 1.0, 1.0, 0.5);
    o.s = vec2<f32>(0.0);
    o.cav = 1.0;
    o.sh = 0.0;
    o.po = 0.0;
    if (slot == 0u || a_in > 19u) { return o; }
    // layers 16.. need the round-3 atlas (EngineWgpu EarthGroundMaterials: 10 tile rows); else their CC0 stand-ins
    let adim = textureDimensions(textures[slot], 0);
    let rows10 = f32(adim.y) > f32(adim.x) * 2.4;
    var a = a_in;
    var b = b_in;
    if (!rows10) {
        if (a == 16u) { a = 11u; } else if (a == 17u) { a = 10u; }
        if (b == 16u) { b = 11u; } else if (b == 17u) { b = 10u; }
    }
    let k0 = exp2(floor(log2(max(cos(lat), 0.04))));
    let mpt = 76.43702829 * cos(lat);
    let tpp0 = fp * egm_base_repeats(a) * k0 / mpt * 512.0; // the base laying's texels a pixel
    var d = vec3<f32>(1.0);
    let base = base_ok && tpp0 < 24.0;
    if (base) {
        var ta = egm_scaled(slot, a, t, k0, dx, dy, view, mpt, distance, sun_to);
        if (b <= 19u && share_b > 0.2 && distance < 70.0) {
            let tb = egm_scaled(slot, b, t, k0, dx, dy, view, mpt, distance, sun_to);
            let hb = clamp((share_b - 0.5) * 2.0 + (tb.d.a - ta.d.a) * 0.8 + 0.5, 0.0, 1.0);
            ta.d = mix(ta.d, tb.d, hb);
            ta.s = mix(ta.s, tb.s, hb);
            ta.cav = mix(ta.cav, tb.cav, hb);
            ta.sh = mix(ta.sh, tb.sh, hb);
        }
        let wb = 1.0 - smoothstep(8.0, 24.0, tpp0);
        d = mix(vec3<f32>(1.0), ta.d.rgb * mix(1.0, ta.cav, 0.6), wb);
        o.s = ta.s * wb;
        o.sh = ta.sh * wb;
        o.d.a = ta.d.a;
    }
    let iso = vec2<f32>(max(length(dx), length(dy)), 0.0);
    for (var i = 0u; i < 3u; i++) {
        let scale = exp2(-2.0 - 3.0 * f32(i)); // 4, 32, 256 times the repeat
        let tpp = tpp0 * scale;
        // (round 4: the cross-fade narrowed from 2.4..4 / 0.3..0.5 to 3.2..4 / 0.4..0.5: the band where a pixel reads
        // two layings was about a quarter of the macro ground, now under a tenth; the scales stay 8 apart)
        // (and the coarsest one's tail ends at 4..8 texels a pixel, not 6..16: past that the scan is its mip's mean to
        // within a few per cent, and the far ground -- most of a view from a few hundred metres up -- read it anyway)
        let fall = select(1.0 - smoothstep(3.2, 4.0, tpp), 1.0 - smoothstep(4.0, 8.0, tpp), i == 2u);
        let rise = smoothstep(0.4, 0.5, tpp);
        let wl = fall * rise * (0.75 - 0.15 * f32(i));
        if (wl < 0.02) { continue; }
        let rep = egm_base_repeats(a) * k0 * scale;
        let period = max(i32(round(256.0 * rep * 0.5)), 1);
        let tp = egm_layer(slot, a, t * rep, period, iso * rep, iso.yx * rep, false);
        d *= mix(vec3<f32>(1.0), tp.d.rgb, wl);
    }
    o.d = vec4<f32>(d, o.d.a);
    return o;
}

fn earth_node_level(dist: f32, cos_lat: f32) -> f32 {
    return clamp(log2(40075016.0 * max(cos_lat, 0.01) / (256.0 * max(dist, 1.0) * EH_DETAIL)), 0.0, f32(EH_MAX_LEVEL));
}
// The ground vertex at (u, v) and its normal: heights from the pyramid at the zoom its distance asks for, the
// normal from their slope on the globe's east and north there (the slope of the same four texels: three height
// lookups a vertex for its neighbours' finite difference were 2026-10-24's 6 ms of GPU a frame).
struct EarthNodeVertex {
    pos: vec3<f32>,
    normal: vec3<f32>,
};
fn earth_node_vertex(n: EarthNode, uv: vec2<f32>) -> EarthNodeVertex {
    let flat = earth_node_point(n, uv, 0.0);
    let level = earth_node_level(length(flat.xyz), flat.w);
    let h = eh_height(level, n.nz, n.nx, n.ny, uv, flat.w);
    // the globe's frame at the point, from the same differences as earth_node_point (GlobeNormal's derivatives)
    let dyv = -uv.y * n.d_y;
    let dp = n.dp_north + atan2(2.0 * cosh(n.y_north + dyv * 0.5) * sinh(dyv * 0.5), 1.0 + sinh(n.y_north + dyv) * sinh(n.y_north));
    let dl = n.dl_west + uv.x * n.d_lon;
    let cp = flat.w;
    let sp = n.sin_p0 * cos(dp) + n.cos_p0 * sin(dp);
    let sdl = sin(dl);
    let cdl = cos(dl);
    let up = vec3<f32>(cp * sdl, n.sin_p0 * sp + n.cos_p0 * cp * cdl, n.cos_p0 * sp - n.sin_p0 * cp * cdl);
    let east = vec3<f32>(cdl, -n.cos_p0 * sdl, n.sin_p0 * sdl);
    let north = vec3<f32>(-sp * sdl, n.sin_p0 * cp - n.cos_p0 * sp * cdl, n.cos_p0 * cp + n.sin_p0 * sp * cdl);
    return EarthNodeVertex(flat.xyz + vec3<f32>(0.0, h.x, 0.0), normalize(up - h.y * east - h.z * north));
}
#endif

#ifdef WHOLE_WORLD
// --- (OP) Tidewater's beach sand on the whole world's beaches ------------------------------------
// terrain.wgsl tw_beach_sand, the sand the native islands' beaches have (owner: "can you give also the
// island the tidewave sand texture?"), on Earth near ground: pale coral sand in drifts, grain at two
// scales, wind ripples, shell grit and a wrack line on the high-water band, damp sand below the berm,
// swash marks and seabed ripple fields, with the same micro relief. Its noise is the same Tidewater
// detail tile (TerrainWgpuTidewaterDetail.cpp), bound in the draw's Stage1 normal slot (EngineWgpu
// SubmitEarthHorizon) and read through the repeating sampler. Linear albedo out.
struct EarthTwIn {
    dN: vec4<f32>,
    dM: vec4<f32>,
    dF: vec4<f32>,
    macroB: f32,
    mcr: f32,
};
struct EarthTwSand {
    albedo: vec3<f32>,
    slope: vec2<f32>,
};
fn ews_rot(p: vec2<f32>, a: f32) -> vec2<f32> {
    let c = cos(a);
    let s = sin(a);
    return vec2<f32>(c * p.x - s * p.y, s * p.x + c * p.y);
}
fn ews_sat(c: vec3<f32>, s: f32) -> vec3<f32> {
    let l = dot(c, vec3<f32>(0.2126, 0.7152, 0.0722));
    return max(mix(vec3<f32>(l), c, s), vec3<f32>(0.0));
}
fn ews_d(det: u32, uv: vec2<f32>, gx: vec2<f32>, gy: vec2<f32>) -> vec4<f32> {
    return textureSampleGrad(textures[det], samplers[0u], uv, gx, gy);
}
fn ews_rel_uv(rel: vec2<f32>, cam: vec2<f32>, a: f32, s: f32) -> vec2<f32> {
    return ews_rot(rel, a) / s + fract(ews_rot(cam, a) / s);
}
fn ews_inputs(det: u32, abs_p: vec3<f32>, rel: vec3<f32>, dwx: vec3<f32>, dwy: vec3<f32>) -> EarthTwIn {
    let cam = frame.cam_pos.xz;
    var o: EarthTwIn;
    let macroA = ews_d(det, ews_rot(abs_p.xz, 0.7) / 173.0, vec2<f32>(0.0), vec2<f32>(0.0)).w;
    o.macroB = ews_d(det, ews_rot(abs_p.xz, 2.1) / 47.0, vec2<f32>(0.0), vec2<f32>(0.0)).w;
    o.mcr = macroA * 0.6 + o.macroB * 0.4;
    o.dN = ews_d(det, ews_rel_uv(rel.xz, cam, 0.0, 1.9), dwx.xz / 1.9, dwy.xz / 1.9);
    o.dM = ews_d(det, ews_rel_uv(rel.xz, cam, 1.3, 6.7) + 0.21, ews_rot(dwx.xz, 1.3) / 6.7, ews_rot(dwy.xz, 1.3) / 6.7);
    o.dF = ews_d(det, ews_rel_uv(rel.xz, cam, 2.4, 0.63) + 0.53, ews_rot(dwx.xz, 2.4) / 0.63, ews_rot(dwy.xz, 2.4) / 0.63);
    return o;
}
// d/dx, d/dz of the detail tile's sand channel at `tile` m, by finite differences; 0 once a texel is
// under a pixel (terrain.wgsl tw_relief)
fn ews_relief(det: u32, rel: vec2<f32>, cam: vec2<f32>, tile: f32, dwx: vec3<f32>, dwy: vec3<f32>) -> vec2<f32> {
    let px = max(length(dwx), length(dwy));
    let k = 1.0 - smoothstep(tile / 512.0, tile / 128.0, px);
    if (k <= 0.0) { return vec2<f32>(0.0); }
    let e = 1.0 / 512.0;
    let q = rel / tile + fract(cam / tile);
    let gx = dwx.xz / tile;
    let gy = dwy.xz / tile;
    let h0 = ews_d(det, q, gx, gy).z;
    let hx = ews_d(det, q + vec2<f32>(e, 0.0), gx, gy).z;
    let hz = ews_d(det, q + vec2<f32>(0.0, e), gx, gy).z;
    return vec2<f32>(hx - h0, hz - h0) / (e * tile) * k;
}
fn ews_ripple(rel: vec2<f32>, cam: vec2<f32>, dir: vec2<f32>, wavelength: f32, warp: f32, e: f32,
              fp: f32, lo: f32, hi: f32) -> vec4<f32> {
    let k = 6.2832 / wavelength;
    let ph = dot(rel, dir) * k + fract(dot(cam, dir) / wavelength) * 6.2832 + warp;
    let fade = 1.0 - smoothstep(lo, hi, fp * k);
    let s = sin(ph) * 0.5 + 0.5;
    let d = e * pow(max(s, 1e-4), e - 1.0) * 0.5 * cos(ph) * k;
    return vec4<f32>(pow(s, e), dir * d, fade);
}
// abs_p: world position; rel: camera-relative position; h: height over the sea; fp: footprint (m per
// pixel); grade: |grad h| of the ground
fn earth_tw_sand(det: u32, abs_p: vec3<f32>, rel: vec3<f32>, h: f32, fp: f32, grade: f32,
                 dwx: vec3<f32>, dwy: vec3<f32>) -> EarthTwSand {
    let cam = frame.cam_pos.xz;
    let t = ews_inputs(det, abs_p, rel, dwx, dwy);
    let dMw = t.dM.w;
    let dMy = t.dM.y;
    let dMx = t.dM.x;
    let dNw = t.dN.w;
    let dNy = t.dN.y;
    let macroB = t.macroB;
    let grain = min(t.dN.z, 0.62);
    let grainF = min(t.dF.z, 0.62);
    let camDist = length(rel);

    // beach sand: pale coral sand, drifts of warmer / coarser sand, grain
    let dryK = smoothstep(0.8, 3.0, h);
    var sand = mix(srgb_to_linear(vec3<f32>(0.83, 0.75, 0.6)), srgb_to_linear(vec3<f32>(0.9, 0.84, 0.72)),
                   smoothstep(0.3, 0.72, t.mcr + dryK * 0.2));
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

    // wind ripples on the dry sand, ~10.5 cm, fixed in the world (terrain.wgsl TWS_RIPPLE_DIR)
    let r1 = ews_ripple(rel.xz, cam, vec2<f32>(0.8, 0.6), 0.105, dMw * 24.0 + dNw * 7.0 + macroB * 30.0, 1.6, fp, 0.6, 2.2);
    let windK = r1.w * smoothstep(1.5, 2.2, h) * (1.0 - trod * 0.7) * smoothstep(0.2, 0.5, macroB + dMw * 0.3);
    sand = sand * ((r1.x - 0.5) * 0.12 * windK + 1.0);
    var slope = r1.yz * 0.005 * windK;

    // seabed: lighter shallow sand, megaripple fields (~0.75 m) and wave ripples (~0.16 m)
    let underW = smoothstep(0.12, -0.6, h);
    let depth = -h;
    if (underW > 0.0) {
        var under = mix(srgb_to_linear(vec3<f32>(0.84, 0.78, 0.64)), srgb_to_linear(vec3<f32>(0.72, 0.7, 0.58)),
                        smoothstep(1.0, 9.0, depth));
        under = under * ((dMw - 0.5) * 0.14 + 1.0) * ((grain - 0.45) * 0.25 + 1.0);
        let r2 = ews_ripple(rel.xz, cam, vec2<f32>(0.6, -0.8), 0.75, dMw * 16.0 + macroB * 24.0, 1.4, fp, 0.5, 2.0);
        let r3 = ews_ripple(rel.xz, cam, vec2<f32>(0.6, -0.8), 0.16, dMw * 26.0 + dNw * 5.0, 1.5, fp, 0.6, 2.2);
        let fieldW = smoothstep(0.42, 0.62, macroB + (dMw - 0.5) * 0.35) * smoothstep(0.9, 2.0, depth);
        under = under * ((r2.x - 0.55) * 0.22 * fieldW * r2.w + 1.0);
        sand = mix(sand, under, underW);
        slope += (r3.yz * 0.012 * r3.w * smoothstep(-0.3, -0.9, h) + r2.yz * 0.035 * r2.w * fieldW) * underW;
    }

    // damp sand below the berm, darker in mottled drying patches
    let dampMottle = smoothstep(0.3, 0.7, dMw + (dNy - 0.45) * 0.6 + (macroB - 0.5) * 0.4);
    let damp = smoothstep(clamp(grade * 5.0, 1.9, 3.0), 0.5, h + dMw * 0.3) * mix(0.3, 0.65, dampMottle) * landW;
    sand = mix(sand, ews_sat(sand * 0.58, 1.15) * vec3<f32>(0.97, 0.98, 1.0), damp);
    // swash marks: thin wavy lines of grit at the limits of earlier uprushes
    let sl = (h + dMw * 0.18 + dNw * 0.05) / 0.13;
    let slD = abs(fract(sl) - 0.5);
    let slW = fp * grade / 0.13 + 1e-4;
    let swashLine = smoothstep(slW * 1.5 + 0.04, 0.0, slD) * smoothstep(0.2, 0.4, h) * smoothstep(1.6, 1.2, h)
        * smoothstep(0.45, 0.65, dMy + (macroB - 0.5) * 0.4) * (1.0 - smoothstep(0.8, 2.0, slW * 10.0));
    sand = mix(sand * (1.0 - swashLine * 0.3), srgb_to_linear(vec3<f32>(0.9, 0.88, 0.84)),
               swashLine * smoothstep(0.6, 0.75, grainF) * 0.5);

    slope += (ews_relief(det, rel.xz, cam, 1.9, dwx, dwy) * 0.004 + ews_relief(det, rel.xz, cam, 0.63, dwx, dwy) * 0.003)
             * (1.0 - underW * 0.5);

    var o: EarthTwSand;
    o.albedo = max(sand, vec3<f32>(0.0));
    o.slope = slope;
    return o;
}
#endif

// Baked per-pipeline (pipeline-overridable constants): the alpha-test cutout
// threshold and whether this is a shadow-darken pipeline. Keeping them out of a
// per-draw binding avoids a 5th bind group (wgpu's default maxBindGroups is 4).
override alpha_ref: f32 = 0.0;   // discard fragments with alpha below this (0 = off)
override weather_depth: f32 = 0.0; // dedicated physical map only; ordinary paths unchanged
override is_shadow: f32 = 0.0;   // 1 = output black + shadow-strength alpha
// 1 = this cutout pipeline uses alpha-to-coverage (MSAA foliage): the fragment emits a
// sharpened coverage alpha instead of a hard discard, and the pipeline has
// alpha_to_coverage_enabled. Set only on cutout (alpha_ref > 0), non-shadow pipelines under
// MSAA; the prepass twin (fs_prepass_a2c) emits the same coverage so the masks match.
override a2c: f32 = 0.0;
override foliage_screen_ao: f32 = 0.0; // REN-OBJ-001, as in gpu_driven.wgsl
// PERF-FAR-CROWN (as in gpu_driven.wgsl): leaf-card shadow filter distances, m; budget 0 = off.
override far_crown_shadow_budget: f32 = 40.0;
override far_crown_shadow_tent: f32 = 120.0;
override blend_section_screen_ao: f32 = 0.0; // RFG-129
override count_fragments: f32 = 0.0;   // REN-OBJ-003, as in gpu_driven.wgsl (colour pass only here)
// 1 = an alpha-blended (glass) pipeline: the shared shading damps its diffuse sky-irradiance
// ambient so transparent cockpit canopies don't wash out to the sky (and crash auto-exposure).
override translucent: f32 = 0.0;

// Brightness a fully terrain-shadowed alpha-tested surface (foliage cutout) keeps.
// Dense canopy self-occludes its sky ambient — which the world-space terrain mask
// can't model and foliage materials inflate for the sunlit look — so shadowed
// leaves stay too bright under the ambient-preserving model that suits solid
// ground/decals. This extra multiply darkens only alpha-tested foliage in terrain
// shadow toward the close-up CSM look. 1 = off (no extra darkening).
override foliage_shadow_ao: f32 = 0.35;
// Decal/overlay depth bias in reversed-NDC depth units, pulling the draw toward the
// camera. Applied in the vertex shader (not DepthBiasState, which is a no-op on the
// float depth format this backend gets) so roads/decals/overlays win the depth test
// against coplanar geometry.
override depth_bias: f32 = 0.0;
// HDR path (docs/hdr-pipeline-plan.md): 1 = decode the sampled albedo + folded
// material/light colours from sRGB to linear and drop the [0,1] radiance clamp, so
// shading writes linear radiance (that can exceed 1.0) into the HDR target. 0 = the
// exact gamma-naive GL33 behaviour for the LDR-direct path.
override linear: f32 = 0.0;
// Fraction of a draw's MATERIAL EMISSIVE that survives at full night. 1 = the shipped
// behaviour (emissive is absolute radiance, unaffected by time of day) and the default.
//
// WHY IT EXISTS (owner report 2026-08-16, Arma 2 Takistan, hour 0 vs hour 12, capture
// .tmp-shadow/owner/road-night/): the road reads (40.6, 41.0, 44.5) at midnight while the
// terrain one metre beside it reads (0.26, 0.22, 0.09) -- ~195x. By DAY the same road is
// correctly DARKER than the sand (186.9 vs 233.7), so this is not albedo and not the
// texture. Terrain and objects share one ambient expression (terrain.wgsl:852 and
// shading.wgsl:176 are the same `sky_irradiance(n) * sun_ambient.w`), so the only term an
// object can carry that terrain cannot is `m_emissive` -- which shade() adds as absolute
// radiance and nothing scales by the day/night level. Note the road's night brightness still
// falls with distance (40.6 -> 3.8), i.e. fog IS applied: it is specifically the sun/night
// factor that is missing, which is exactly the shape of an unattenuated emissive.
//
// A lit window or a lamp glass SHOULD stay lit at night, and this constant cannot tell one
// from the other -- so the CPU does: EngineWgpu's MaterialEmitsAtNight marks recognised
// fixture families with WGR_DRAW3D_NIGHT_EMITTER (bit 2 of material.normal_map.w) and those
// are exempt. Everything else fades with the sun. Default 0 since 2026-08-16: with 1.0 the
// forests self-illuminated at midnight on Arma 2, Arma 3 and DayZ (Takistan hour 0 with
// WGR_AUTO_EXPOSURE=0: dead trees ~150/255, canopy ~60, terrain 0.2 -- exposure exonerated).
// WGR_EMISSIVE_NIGHT=1 is the A/B back to the old behaviour.
override emissive_night: f32 = 0.0;
// Per-mip alpha gain for cutout foliage (WGR_CUTOUT_MIP_ALPHA); see gbuffer.wgsl
// mip_alpha_boost and gpu_driven.wgsl's twin.
override cutout_mip_alpha: f32 = 0.0;
// WGR_ROAD_PIXEL_CONFORM / WGR_ROAD_PIXEL_LIFT -- metres an OnSurface (road/decal) fragment is
// pulled TOWARD THE CAMERA along its view ray after fs_surface has re-seated its depth on the
// terrain (see surface_pixel_depth). Only fs_surface reads it; fs_main never writes depth.
override pixel_lift: f32 = 0.02;
// WGR_ROAD_KILL_DOOR=1 -- see fs_surface. A probe, never a look.
override road_kill_door: f32 = 0.0;
// WGR_ALPHA_KILL_DOOR=1 -- forces blended fragments opaque. A probe, never a look.
override alpha_kill_door: f32 = 0.0;

struct VsOut {
    @builtin(position) clip: vec4<f32>,
    @location(0) uv: vec2<f32>,
    @location(1) fog: f32,             // 1 = keep colour, 0 = full fog
    @location(2) world_pos: vec3<f32>, // camera-relative
    @location(3) normal: vec3<f32>,    // world space, outward
    // Draw slot, carried flat so fs_main can index its material. Equals the draw's
    // base_instance (see draw_one); both vertex paths pass it through.
    @location(4) @interpolate(flat) instance: u32,
    // Authored ODOL tangent/binormal frame when supplied, otherwise zero. Kept
    // separate from the normal so fs_main can retain its safe derivative fallback.
    @location(5) tangent: vec3<f32>,
    @location(6) binormal: vec3<f32>,
    // 1 where the vertex was PINNED to the terrain (mode 2, conform_sel 2 -- roads and other
    // ClipLandOn geometry), 0 elsewhere. Interpolated, so fs_surface can weight its per-pixel
    // depth re-seat across a triangle that mixes pinned and rigid vertices. Skinned draws
    // and every rigid vertex carry 0, which makes fs_surface a no-op for them.
    @location(7) conform_w: f32,
    @location(8) tree_snow: vec2<f32>, // authored crown height, actual cached external exposure
    // ROAD-WEAR v2: the object's origin (absolute world xz) -- a road piece's identity, so the wear laid in the
    // piece's own frame (its v restarts at each piece) differs from piece to piece. 0 for skinned / ground draws.
    @location(9) @interpolate(flat) piece: vec2<f32>,
};

// world_pos is camera-relative (the world matrix / palette is offset by the
// camera position on the C++ side), so its length is the camera distance.
fn finish_vertex(
    world_pos: vec4<f32>, normal_ws: vec3<f32>, tangent_ws: vec3<f32>, binormal_ws: vec3<f32>,
    uv: vec2<f32>, instance: u32, conform_w: f32, tree_snow: vec2<f32>, piece: vec2<f32>,
) -> VsOut {
    var out: VsOut;
    out.clip = reverse_z(frame.proj * frame.view * world_pos);
    if (weather_depth > 0.5) {
        out.clip = frame.weather_vp * vec4<f32>(world_pos.xyz + frame.cam_pos.xyz, 1.0);
        if (weather_depth > 1.5) { out.clip = frame.weather_far_vp * vec4<f32>(world_pos.xyz + frame.cam_pos.xyz, 1.0); }
    }
    // Bias toward the camera (larger reversed depth) so decals/overlays win the
    // depth test against coplanar geometry.
    //
    // SCALED BY DEPTH SQUARED, not constant. This replaced glPolygonOffset(-1,-1),
    // which is denominated in RESOLVABLE DEPTH UNITS AT THE FRAGMENT and therefore
    // self-scales with distance; a constant offset in NDC does not, and reversed-Z NDC
    // is wildly non-linear in distance (stored depth is near/z for this
    // forward-infinite-far projection). A constant 1e-5 pulls a surface toward the
    // camera by z^2 * bias / near: about 1 m at 100 m, but ~95 m at 1 km and ~716 m at
    // 3 km. That is why a road could be seen THROUGH a mountain ridge - it was being
    // depth-tested as though it stood hundreds of metres in front of itself, and
    // roads carry NoZWrite so the ridge could not paint back over them.
    //
    // ndc^2 undoes exactly that: with depth = near/z, holding (bias * ndc^2) constant in
    // NDC is holding a constant WORLD-SPACE pull, which is what the GL call meant. Near
    // geometry is unaffected (ndc ~ 1 there, so this matches the old value), and the
    // far-field error disappears.
    //
    // Not env-gated, unlike most changes on this branch: the constant-NDC form is not a
    // behaviour worth preserving, it is a porting error with a measured failure mode.
    // WGR_DECAL_SCALE still tunes the magnitude, and near geometry is unchanged.
    let ndc_z = select(1.0, out.clip.z / out.clip.w, out.clip.w != 0.0);
    out.clip.z += depth_bias * ndc_z * ndc_z * out.clip.w;
    out.uv = uv;
    out.world_pos = world_pos.xyz;
    out.normal = normal_ws;
    out.tangent = tangent_ws;
    out.binormal = binormal_ws;
    out.fog = fog_factor(length(world_pos.xyz));
    out.instance = instance;
    out.conform_w = conform_w;
    out.tree_snow = tree_snow;
    out.piece = piece;
    return out;
}

@vertex
fn vs_main(
    @builtin(instance_index) instance: u32,
    @location(0) pos: vec3<f32>,
    @location(1) norm: vec3<f32>,
    @location(2) uv: vec2<f32>,
    @location(5) conform_sel: u32,   // per-vertex conform selector (mode 2): 0/1/2
    @location(6) tangent: vec3<f32>,
    @location(7) binormal: vec3<f32>,
) -> VsOut {
    let obj = objects[instance];
    let world = obj.world;
    var world_pos = world * vec4<f32>(pos, 1.0);
    // Vertex normals arrive already negated (MeshBuild::BuildVertices stores
    // -Norm, the D3D convention). GL33 rotates that stored normal to world space
    // and lights with it as-is (EngineGL33_Shaders VSNormal: `mat3(world)*normal`,
    // no extra negation), so do the same here — negating again would flip N and
    // invert the diffuse/specular/local-light terms relative to the sun.
    let rot = mat3x3<f32>(world[0].xyz, world[1].xyz, world[2].xyz);
    var normal_ws = rot * norm;
    // Terrain conform: the shared base mesh is uploaded undeformed and conformed here
    // per instance. world_pos is camera-relative, so heights are evaluated in ABSOLUTE
    // world xz (+ frame.cam_pos) and written back camera-relative. conform2.z = mode:
    // 1 = ForestPlain bilinear plane, 2 = per-vertex ClipLand vegetation (heightmap).
    let mode = obj.conform2.z;
#ifdef WHOLE_WORLD
    if (mode < -1.5 && weather_depth < 0.5) {
        // WW-ROAD-SEAT (conform mode -2, EngineWgpu::SubmitEarthRoads2; WGR_EARTH_ROAD_SEAT=0 off): the ribbons stand on
        // the patch heights, the drawn ground is the node grid (chords coarser with distance) and, in the patch's last
        // 40 cells, blended to the pyramid's heights. Two moves that keep every vertex where it is on screen:
        // 1. in that rim band the ribbon sinks with the blend (the ground there is no longer the one it was built on,
        //    so it goes under it instead of floating over it); outside the patch it is gone below the ground;
        // 2. past 30..120 m each vertex slides toward the camera ALONG ITS OWN RAY -- the screen position stays, only the
        //    depth moves -- by the island roads' pixel lift (road_lift_per_m over the grazing angle, at most
        //    road_lift_max_frac of the distance), so a chord standing a few decimetres above the ribbon cannot swallow it.
        var rp = world_pos.xyz;
        let rxz = rp.xz + frame.cam_pos.xz;
        var rim = 0.0;
        if (bare_surface_valid(rxz)) {
            let t = (rxz - hm_params.origin) / hm_params.terrain_grid;
            let last = vec2<f32>(f32(hm_params.hm_width - 1u), f32(hm_params.hm_height - 1u));
            rim = smoothstep(2.0, 40.0, min(min(t.x, t.y), min(last.x - t.x, last.y - t.y)));
        }
        rp.y = rp.y - (1.0 - rim) * 1.5;
        let rd = length(rp);
        if (rd > 1.0e-3) {
            let dir = rp / rd;
            let pull = min(road_lift_per_m() * rd / max(abs(dir.y), 0.05), road_lift_max_frac() * rd)
                     * smoothstep(30.0, 120.0, rd);
            rp = rp - dir * pull;
        }
        world_pos = vec4<f32>(rp, 1.0);
    }
    if (mode > 2.5) {
        // Whole world ground node (conform mode 3, EngineWgpu::SubmitEarthNode): the shared 33 x 33 grid placed on the
        // node's piece of the globe, heights from the elevation pyramid. CDLOD morph: past the node's morph start the
        // odd grid vertices slide onto their even neighbours' line, so at its range it is its parent's grid exactly.
        let n = earth_node(obj);
        let flat = earth_node_point(n, uv, 0.0);
        let k = clamp((length(flat.xyz) - obj.conform1.z) / max(obj.conform1.w - obj.conform1.z, 1.0), 0.0, 1.0);
        let g = uv * 32.0;
        let muv = (g - fract(g * 0.5) * 2.0 * k) / 32.0;
        let v = earth_node_vertex(n, muv);
        var p = v.pos;
        var nrm = v.normal;
        if (obj.conform2.z > 3.25) {
            // Inside the gameplay window (the patch heightmap, installed for this origin: mode 3.5) the ground is the
            // one feet stand on -- Landscape::SurfaceY's triangles -- not the pyramid's z15 texels, which differ from it
            // by a median 0.65 m on Alpine slopes (2026-10-25). Blended back to the pyramid over the window's last
            // 40 cells, as the patch's own near mesh blended into its horizon.
            let wxz = p.xz + frame.cam_pos.xz;
            if (bare_surface_valid(wxz)) {
                let t = (wxz - hm_params.origin) / hm_params.terrain_grid;
                let last = vec2<f32>(f32(hm_params.hm_width - 1u), f32(hm_params.hm_height - 1u));
                let edge = min(min(t.x, t.y), min(last.x - t.x, last.y - t.y));
                let w = smoothstep(2.0, 40.0, edge);
                if (w > 0.0) {
                    p.y = mix(p.y, bare_surface_y(wxz) - frame.cam_pos.y, w);
                    // the normal from a cell either side (smooth, as the patch mesh's vertex normals were): a
                    // triangle's own slope showed every 6.25 m cell as a facet
                    let e = hm_params.terrain_grid;
                    let gx = bare_surface_y(wxz + vec2<f32>(e, 0.0)) - bare_surface_y(wxz - vec2<f32>(e, 0.0));
                    let gz = bare_surface_y(wxz + vec2<f32>(0.0, e)) - bare_surface_y(wxz - vec2<f32>(0.0, e));
                    nrm = normalize(mix(nrm, normalize(vec3<f32>(-gx, 2.0 * e, -gz)), w));
                }
            }
        }
        if (pos.y > 0.5) {
            // a skirt vertex (EarthGroundNodes): a metre below its edge, hiding the hairline between nodes. Half a
            // grid cell (12 m on a zoom-15 node) stood as a dark wall in clear shallow sea wherever two nodes'
            // floors met with a small step (Helgoland, 2026-10-25).
            p.y = p.y - 1.0;
        }
        // imagery: zoom-19 mercator offsets from the node's corner (the tile-mode ground shader's off19)
        let off19 = muv * f32(1 << u32(max(19 - n.nz, 0)));
        return finish_vertex(vec4<f32>(p, 1.0), nrm, vec3<f32>(0.0), vec3<f32>(0.0), off19, instance, 0.0, vec2<f32>(0.0), vec2<f32>(0.0));
    }
#endif
    // 1 for a vertex pinned onto the terrain (see VsOut.conform_w). Vertex-only knowledge;
    // fs_surface uses it to decide where its per-pixel depth re-seat applies.
    var conform_w = 0.0;
    if (mode > 1.5) {
        // Mode 2: individual ClipLand vegetation, conformed per vertex to SurfaceY,
        // matching Object::Animate (Object.cpp:395-423). conform_sel: 1 = ClipLandKeep
        // (keep height above the surface), 2 = ClipLandOn (pin onto it), 0 = rigid.
        let abs_x = world_pos.x + frame.cam_pos.x;
        let abs_z = world_pos.z + frame.cam_pos.z;
        let abs_xz = vec2<f32>(abs_x, abs_z);
        let sy = surface_y(abs_xz);
        if (conform_sel == 1u) {
            // world.y_abs = SurfaceY + undeformedWorldY - bcSurfaceY (conform0.x); the
            // cam.y offset cancels between the two camera-relative terms.
            //
            // ClipLandKeep deliberately keeps the FINE surface even under WGR_CONFORM_RASTER:
            // this vertex sits a fixed height ABOVE the ground, where a chord error of a few
            // decimetres is invisible, and the raster surface is camera-distance dependent --
            // a plant tracking it would visibly rise and sink as the camera walked. The
            // coplanar depth-fight the raster surface exists to fix is a ClipLandOn problem.
            world_pos.y = sy + world_pos.y - obj.conform0.x;
        } else if (conform_sel == 2u) {
            // WLD-023(c): pin to the surface the terrain RASTERISES, not the one it
            // evaluates, so a road cannot sit above the coarse chord of the ridge in front
            // of it. Returns surface_y exactly when WGR_CONFORM_RASTER is unset (default).
            world_pos.y = surface_y_raster(abs_xz, frame.cam_pos.xyz) - frame.cam_pos.y;
            conform_w = 1.0;
        }
        // Tilt the conformed vertex's normal by the terrain slope (inverse-transpose of
        // the vertical height-field shear, same as mode 1) so lighting follows the ground
        // the CPU's InvalidateNormals would have produced. Rigid verts (sel 0) keep theirs.
        //
        // This stays on the FINE gradient under WGR_CONFORM_RASTER, deliberately: terrain
        // shades from the fine field too, per-fragment and explicitly LOD/morph-independent
        // (terrain.wgsl:112-123 — a mesh-derived normal banded the lighting into radial
        // stripes). Matching the drawn POSITION is a depth question; matching the drawn
        // NORMAL would reintroduce the banding that comment records.
        if (conform_sel != 0u) {
            let g = surface_grad(vec2<f32>(abs_x, abs_z));
            normal_ws = vec3<f32>(normal_ws.x - g.x * normal_ws.y, normal_ws.y,
                                  normal_ws.z - g.y * normal_ws.y);
        }
    } else if (mode > 0.5) {
        // Mode 1: ForestPlain bilinear plane fit (ObjectClasses.cpp:571-605).
        let s = obj.conform0.x;                          // inv_land_grid
        let xIn = (world_pos.x + frame.cam_pos.x) * s + obj.conform0.y;  // *invLand - xf
        let zIn = (world_pos.z + frame.cam_pos.z) * s + obj.conform0.z;  // *invLand - zf
        let y00 = obj.conform1.x; let y10 = obj.conform1.y;
        let d1000 = obj.conform1.z; let d0100 = obj.conform1.w;
        let d1011 = obj.conform2.x; let d0111 = obj.conform2.y;
        let triA = xIn <= 1.0 - zIn;
        let py = select(y10 + d0111 - d1011 * xIn - zIn * d0111,
                        y00 + d1000 * zIn + d0100 * xIn,
                        triA);
        // Camera-relative conformed height: absolute plane height + the vertex's own
        // model height above surface (conform0.w = BoundingCenter().y), minus cam.y.
        world_pos.y = py - frame.cam_pos.y + pos.y + obj.conform0.w;
        // Tilt the undeformed normal by the plane gradient (inverse-transpose of the
        // affine y-shear) so lighting matches the CPU's post-deform InvalidateNormals.
        let gx = select(-d1011, d0100, triA) * s;
        let gz = select(-d0111, d1000, triA) * s;
        normal_ws = vec3<f32>(normal_ws.x - gx * normal_ws.y, normal_ws.y, normal_ws.z - gz * normal_ws.y);
    }
    // VEG-SWAY, the direct-path twin of gpu_driven::vs_gpu. Applied AFTER conform for the same
    // reason: conform samples terrain height at the vertex's XZ, so swaying first would make the
    // plant ride the ground height of wherever the wind had just pushed it.
    //
    // The vegetation gate is `sun_ambient.w` (1 = bush, 2 = tree/forest) — the direct path's
    // equivalent of the retained path's INST_CANOPY_* instance flags. Unlike the canopy-normal
    // block below, sway is NOT restricted to alpha-cut sections: a trunk has to lean with its
    // own crown or the tree tears apart at the bark line.
    let foliage_kind = materials[instance].sun_ambient.w;
    if (foliage_kind > 0.5 && frame.foliaged.x > 0.0) {
        // world[3] is the object origin, already camera-relative on this path (the C++ side
        // offsets the world matrix by the camera position), so the camera position is added
        // back to seed the phase from an ABSOLUTE world XZ. Seeding from the camera-relative
        // value would make every plant swim as the camera walks.
        let phase_xz = world[3].xz + frame.cam_pos.xz;
        let leaf = select(select(0.0, 1.0, alpha_ref > 0.0), -1.0, foliage_kind > 2.5);
        let sway = veg_sway_offset(veg_sway_height(pos.y, foliage_kind < 1.5), phase_xz, leaf);
        world_pos = vec4<f32>(world_pos.xyz + sway, world_pos.w);
    }
    // REGRESSION GUARD (CWA stock-tree canopies): legacy leaf cards have arbitrary authored
    // normals, so a visible card can point sideways or downward and receive almost no daylight
    // or directional sky. Without this direct-path radial-crown correction, standard CWA trees
    // such as `data3d\str buk.p3d` regress to large black canopy slabs in daylight, even though
    // their PAC texture and alpha cutout are correct. The retained/GPU-driven path already bends
    // cutout canopy normals this way; keep this direct-path equivalent. sun_ambient.w carries
    // 1=bush or 2=tree/forest, so only alpha-cut vegetation changes.
    var bend_canopy = alpha_ref > 0.0 && foliage_kind > 0.5;
#ifdef NATIVE_AUTHORED_NORMALS
    // Kind 3 identifies native trees independently of the wind amplitude.
    bend_canopy = bend_canopy && foliage_kind < 2.5;
#endif
    if (bend_canopy) {
        let is_tree = foliage_kind > 1.5;
        let crown_y = select(frame.foliageb.z, frame.foliagec.z, is_tree);
        let bend = select(frame.foliageb.y, frame.foliagec.y, is_tree);
        let crown_center = world[3].xyz + vec3<f32>(0.0, crown_y, 0.0);
        let radial = world_pos.xyz - crown_center;
        if (dot(radial, radial) > 1e-6) {
            normal_ws = normalize(mix(normal_ws, normalize(radial), clamp(bend, 0.0, 1.0)));
        }
    }
    return finish_vertex(world_pos, normal_ws, rot * tangent, rot * binormal, uv, instance, conform_w,
        vec2<f32>(tree_snow_height(pos.y, obj.conform0.y, obj.conform0.z, obj.conform2.w), obj.conform1.x),
        world[3].xz + frame.cam_pos.xz);
}

// Linear-blend skinning (see the skin module). Vertices with no skin weight
// carry a single weight of 1.0 on a reserved bone whose palette entry is just
// `world`, so no zero-weight fallback is needed.
@vertex
fn vs_skinned(
    @builtin(instance_index) instance: u32,
    @location(0) pos: vec3<f32>,
    @location(1) norm: vec3<f32>,
    @location(2) uv: vec2<f32>,
    @location(3) bones: vec4<u32>,   // Uint8x4: palette indices
    @location(4) weights: vec4<f32>, // Unorm8x4: normalised weights
    @location(6) tangent: vec3<f32>,
    @location(7) binormal: vec3<f32>,
) -> VsOut {
#ifdef SKIN_PALETTE_ARRAY
    skin_set_block(skin_blocks[instance]);
#endif
    let world_pos = skin_pos(pos, bones, weights);
    // As in vs_main: `norm` is the already-negated stored normal (SetSkinData
    // uploads -OrigNorm), skin_normal rotates it into world space, and we light
    // with it as-is to match GL33 — no extra negation.
    let normal_ws = skin_normal(norm, bones, weights);
    // PERF-GPU-PARTS: vehicles now take this path for their animated parts, and their paint
    // is normal-mapped; the authored tangent frame (zero where there is none, which keeps the
    // derivative fallback) rotates with the bone like the normal.
    var tangent_ws = vec3<f32>(0.0);
    var binormal_ws = vec3<f32>(0.0);
    if (dot(tangent, tangent) > 0.0) {
        tangent_ws = skin_normal(tangent, bones, weights);
        binormal_ws = skin_normal(binormal, bones, weights);
    }
    return finish_vertex(world_pos, normal_ws, tangent_ws, binormal_ws, uv, instance, 0.0, vec2<f32>(0.0), vec2<f32>(0.0));
}

// The colour-pass fragment. Depth is fixed-function (no frag_depth), so early-Z stays on for
// every ordinary draw; the OnSurface variant below (fs_surface) shares this body and adds
// only a depth output.
// REFLECT-001 phase C -- what a classified surface mirrors: the sky env map, widened by
// roughness with a five-tap cone (the map has one mip; phase D replaces this with a
// prefiltered chain), and dimmed where the reflection ray meets the world instead of sky --
// toward and below the horizon a car mirrors street, ground and trees, which the sky map
// does not hold (the same reading RFG-168 gives window glass).
// REFLECT-001 phase D: the sky env map carries GGX-prefiltered mips (sky/env_prefilter.rs);
// level = roughness x max level. Pinned to env_prefilter::ENV_MIPS by a Rust test.
const ENV_PREFILTER_MAX_LOD: f32 = 5.0;
fn sky_env_sample_rough(dir: vec3<f32>, roughness: f32) -> vec3<f32> {
    let u = 0.5 + atan2(dir.z, dir.x) / ENV_TWO_PI;
    let v = acos(clamp(dir.y, -1.0, 1.0)) / (ENV_TWO_PI * 0.5);
    let r = clamp(roughness, 0.0, 1.0);
    // TJS bit 8: the chain's levels sit at roughness 1 - sqrt(1 - k / max)
    // (env_prefilter::level_roughness_tjs), so the level is max * r * (2 - r).
    let lod = select(r, r * (2.0 - r), reflect_tjs(REFLECT_TJS_PREFILTER)) * ENV_PREFILTER_MAX_LOD;
    if (lod >= 1.0) {
        return textureSampleLevel(sky_env, sky_env_samp, vec2<f32>(u, v), lod).rgb;
    }
    // REFLECT-001 R.1: a clear coat (roughness ~0.03) reads level 0 magnified hundreds of times
    // across a door. Bilinear filtering is piecewise LINEAR there, and the kinks at every texel
    // edge read as steps across the panel (owner, 2026-10-30: "Stufen" in the paint by day and
    // by night). A cubic B-spline through the same texels has no kinks; between it and level 1
    // the usual blend.
    let sharp = sky_env_bicubic(vec2<f32>(u, v));
    if (lod <= 0.0) {
        return sharp;
    }
    return mix(sharp, textureSampleLevel(sky_env, sky_env_samp, vec2<f32>(u, v), 1.0).rgb, lod);
}

// Cubic B-spline lookup of level 0 in four bilinear taps (Sigg & Hadwiger, GPU Gems 2 ch. 20).
// U wraps through the sampler (the azimuth seam), V clamps at the poles.
fn sky_env_bicubic(uv: vec2<f32>) -> vec3<f32> {
    let size = vec2<f32>(textureDimensions(sky_env, 0));
    let p = uv * size - vec2<f32>(0.5);
    let i = floor(p);
    let f = p - i;
    let f2 = f * f;
    let f3 = f2 * f;
    let w0 = (vec2<f32>(1.0) - 3.0 * f + 3.0 * f2 - f3) / 6.0;
    let w1 = (vec2<f32>(4.0) - 6.0 * f2 + 3.0 * f3) / 6.0;
    let w2 = (vec2<f32>(1.0) + 3.0 * f + 3.0 * f2 - 3.0 * f3) / 6.0;
    let w3 = f3 / 6.0;
    let g0 = w0 + w1;
    let g1 = w2 + w3;
    let h0 = (w1 / max(g0, vec2<f32>(1e-6))) - vec2<f32>(0.5) + i;
    let h1 = (w3 / max(g1, vec2<f32>(1e-6))) + vec2<f32>(1.5) + i;
    let t00 = textureSampleLevel(sky_env, sky_env_samp, (vec2<f32>(h0.x, h0.y) + vec2<f32>(0.5)) / size, 0.0).rgb;
    let t10 = textureSampleLevel(sky_env, sky_env_samp, (vec2<f32>(h1.x, h0.y) + vec2<f32>(0.5)) / size, 0.0).rgb;
    let t01 = textureSampleLevel(sky_env, sky_env_samp, (vec2<f32>(h0.x, h1.y) + vec2<f32>(0.5)) / size, 0.0).rgb;
    let t11 = textureSampleLevel(sky_env, sky_env_samp, (vec2<f32>(h1.x, h1.y) + vec2<f32>(0.5)) / size, 0.0).rgb;
    return g0.y * (g0.x * t00 + g1.x * t10) + g1.y * (g0.x * t01 + g1.x * t11);
}

// Split-sum environment BRDF, Karis' analytic fit (UE4 mobile): the scale and bias that turn
// F0 into the hemisphere-integrated specular of a GGX surface. Replaces the roughness-aware
// Schlick and the (1-r)^1.5 fade of phase C, which only stood in for this.
fn reflect_env_brdf(f0: vec3<f32>, roughness: f32, ndv: f32) -> vec3<f32> {
    // TJS bit 32: the fit of this renderer's own lobe (shading.wgsl, reflect_dfg_fit).
    if (reflect_tjs(REFLECT_TJS_DFG_FIT)) {
        let ab = reflect_dfg_fit(roughness, ndv);
        return f0 * ab.x + vec3<f32>(ab.y);
    }
    let c0 = vec4<f32>(-1.0, -0.0275, -0.572, 0.022);
    let c1 = vec4<f32>(1.0, 0.0425, 1.04, -0.04);
    let r = roughness * c0 + c1;
    let a004 = min(r.x * r.x, exp2(-9.28 * ndv)) * r.x + r.y;
    let ab = vec2<f32>(-1.04, 1.04) * a004 + r.zw;
    return f0 * ab.x + vec3<f32>(ab.y);
}

// REFLECT TJS (sky/env_prefilter.rs::tjs_mask): which of the three.js-analysis changes run.
const REFLECT_TJS_MULTISCATTER: u32 = 1u;
const REFLECT_TJS_SPEC_OCCLUSION: u32 = 2u;
const REFLECT_TJS_SPEC_AA: u32 = 4u;
const REFLECT_TJS_PREFILTER: u32 = 8u;
const REFLECT_TJS_COAT_REFRACTED: u32 = 16u;
const REFLECT_TJS_DFG_FIT: u32 = 32u;
fn reflect_tjs(bit: u32) -> bool {
    return (u32(max(ssr.tjs.x, 0.0) + 0.5) & bit) != 0u;
}

// TJS bit 2: specular occlusion from ambient occlusion (Lagarde & de Rousiers, "Moving
// Frostbite to PBR", 2014). A narrow lobe looking straight out of a crease is mostly unblocked
// where the cosine-weighted AO says half the hemisphere is; at grazing angles it is blocked
// more. A rough lobe takes the AO as it is.
fn reflect_spec_occlusion(ndv: f32, ao: f32, roughness: f32) -> f32 {
    return clamp(pow(ndv + ao, exp2(-16.0 * roughness - 1.0)) - 1.0 + ao, 0.0, 1.0);
}

// TJS bit 4: specular anti-aliasing (Tokuyoshi & Kaplanyan 2019, as Filament ships it). Where the
// interpolated normal turns fast across a pixel -- body lines, wheel arches, chrome trim, a
// distant car -- a sharp lobe would sparkle and crawl from frame to frame; its alpha^2 grows by
// the normal's screen-space variance instead. A flat face (dN = 0) is unchanged.
fn reflect_spec_aa_kernel(dn_x: vec3<f32>, dn_y: vec3<f32>) -> f32 {
    let variance = ssr.tjs.z * (dot(dn_x, dn_x) + dot(dn_y, dn_y));
    return min(2.0 * variance, ssr.tjs.y);
}
fn reflect_widen_roughness(roughness: f32, kernel: f32) -> f32 {
    let a = clamp(roughness, 0.0, 1.0);
    let a2 = a * a;
    return sqrt(sqrt(clamp(a2 * a2 + kernel, 0.0, 1.0)));
}

fn reflect_env_radiance(dir: vec3<f32>, roughness: f32) -> vec3<f32> {
    let env = sky_env_sample_rough(dir, roughness);
    // Above the horizon: sky, a little dimmed near it where street, houses and trees stand,
    // and desaturated by half as RFG-208 does for window glass (Reforger's probes author
    // ReflectionDesaturation 0.5). Undesaturated, the env map's deep blue turned red cars
    // purple at low sun (first test, 2026-10-22: Arma 1 hatchback, Arma 2 Skoda).
    var sky = env * mix(0.6, 1.0, smoothstep(0.0, 0.45, dir.y));
    // Phase D: 0.3 instead of 0.5 -- with sharp, correctly weighted reflections the owner wants
    // the sky's colour back in roofs and bonnets (reference renders, 2026-10-22).
    sky = mix(sky, vec3<f32>(dot(sky, vec3<f32>(0.2126, 0.7152, 0.0722))), 0.3);
    // Below it: the ground, lit the way the renderer lights the ground -- sky ambient plus sun --
    // at a typical ground albedo. A flat dark constant made the lower half of every body panel
    // darker than before on bright sand (first test, 2026-10-22: Peugeot white doors went grey).
    let to_sun = -frame.sun_dir_world.xyz;
    let ground = REFLECT_GROUND_ALBEDO *
        (sky_irradiance(vec3<f32>(0.0, 1.0, 0.0)) * frame.sun_ambient.w + frame.sun_diffuse.rgb * max(to_sun.y, 0.0));
    // D.1: the first ~10 degrees above the horizon are scenery, not sky -- tree lines, houses,
    // dunes. With sky right down to the horizon every door and sill (which face sideways and
    // reflect exactly that band) took the brightest, bluest part of the sky and went grey or
    // purple (reflectD-5728c24: Arma 2 Skoda sill, Arma 3 SUV). The band takes the lit ground
    // instead, and widens with roughness the way the prefiltered sky above it does.
    let band = 0.1 * clamp(roughness, 0.0, 1.0);
    return mix(ground, sky, smoothstep(-0.02 - band, 0.15 + band, dir.y));
}
const REFLECT_GROUND_ALBEDO: f32 = 0.2;

// Owner, 2026-10-23: matt surfaces reflect nothing -- no sky in the shadowed flank of a tank,
// no ground in the sill of a military truck. Matt (1), PaintMatt (2), Rubber (10) and Plastic
// (11) keep their diffuse body and the sun's broad highlight, and skip the environment and the
// screen-space march entirely (which is also most of what the reflection costs).
// reflect_class_mirrors lives in shading.wgsl (the sky-ambient split needs it too).

// Phase E: march `dir` from `origin` (camera-relative metres) against this frame's depth.
// Returns the hit in the PREVIOUS frame's image: .xy = its uv there, .z = how many pixels one
// unit of GGX alpha spreads over at the hit (E.3: what a lobe of that roughness blurs), .w =
// confidence (0 = no hit: keep the phase-D environment). Main scene camera only -- frame.gtao.x is GTAO's own
// per-camera gate, 1 exactly where its depth chain is this camera's.
fn reflect_ssr(origin: vec3<f32>, dir: vec3<f32>, pixel: vec2<f32>) -> vec4<f32> {
    if (ssr.misc.x < 0.5 || frame.gtao.x < 0.5 || ssr.pane.x < 0.5) {
        return vec4<f32>(0.0);
    }
    // R.6b (2026-11-02, 21 Peugeots at 2560x1080 / MSAA 8x: 46 FPS against 120 without the march
    // although the trace pass itself costs little): every pane fragment marches here, and a row
    // of cars is many small panes, two to four deep where one looks through a car, shaded in 2x2
    // quads under 8x MSAA by the heaviest pipeline there is. A pane reflects ~4 % head-on; past
    // ssr.pane.z metres what it mirrors is a few pixels of a few percent, so it keeps the
    // prefiltered environment, and its hits fade out from ssr.pane.y. Half the paint's budget:
    // a pane's reflection is faint and the stride stays well under its detail.
    let dist = length(origin);
    if (dist >= ssr.pane.z) {
        return vec4<f32>(0.0);
    }
    // R.6: the march lives in shaders/ssr_march.wgsl, shared with the once-per-pixel trace pass;
    // here it serves the panes the depth prepass does not hold. ssr.march.z carries the trace
    // pass' scale since R.6, so the finest pyramid level (0) is given explicitly.
    let budget = max(floor(ssr.march.y * 0.5), 48.0);
    let p = SsrMarchIn(frame.proj * frame.view, ssr.reproj, ssr.misc,
                       vec4<f32>(ssr.tune.x, ssr.tune.y, 0.0, budget), frame.proj[1][1]);
    var hit = ssr_march(ssr_depth, p, origin, dir);
    hit.w = hit.w * (1.0 - smoothstep(ssr.pane.y, ssr.pane.z, dist));
    return hit;
}

// The previous frame's colour at a hit, blurred to the width of a lobe of this roughness.
fn reflect_ssr_color(hit: vec4<f32>, roughness: f32) -> vec3<f32> {
    let a = roughness * roughness;
    let lod = clamp(log2(max(hit.z * a, 1.0)), 0.0, ssr.tune.y);
    return max(textureSampleLevel(ssr_prev_color, ssr_samp, hit.xy, lod).rgb, vec3<f32>(0.0));
}

// How much of a lobe of this roughness the (unfiltered) screen image may stand in for.
// E.3: with the blurred mips a rough lobe reads a correctly soft image, so it may take the
// screen's colour up to a matt finish; only past ~0.75 does the prefiltered environment's
// wider average serve better than a 64x-reduced screen.
fn reflect_ssr_rough_weight(roughness: f32) -> f32 {
    return 1.0 - smoothstep(0.45, 0.8, roughness);
}

// R.6: what the trace pass found for this fragment, blended over the trace texels around it.
// Each texel stands for one full-resolution pixel (the top-left of its block); a texel counts
// only where its pixel shows THIS surface (linear depth within a few cm plus 2 % of the
// distance), so a car's edge never takes the hit of the ground behind it. Colours are blended,
// not hit positions: two neighbours that see different things (a person's edge) must not
// average to a point between them. `dv` is the view-space difference between this fragment's
// reflected direction (normal map included) and the one the trace pass marched (the prepass
// normal, without the map): the hit moves by it, `.z` pixels per radian, so the normal map
// still bends the reflected world. Returns (base, coat) colours and the confidence in .w of
// each; confidence 0 where nothing was found.
struct SsrGathered {
    base: vec3<f32>,
    coat: vec3<f32>,
    w: f32,
};

fn reflect_ssr_gather(pixel: vec2<f32>, frag_z: f32, dv: vec3<f32>, rough: f32, coat_rough: f32) -> SsrGathered {
    var g: SsrGathered;
    g.base = vec3<f32>(0.0);
    g.coat = vec3<f32>(0.0);
    g.w = 0.0;
    if (ssr.misc.x < 0.5 || frame.gtao.x < 0.5 || ssr.pane.w < 0.5) {
        return g;
    }
    let tdims = vec2<i32>(textureDimensions(ssr_trace));
    let ddims = vec2<i32>(textureDimensions(ssr_depth, 0));
    if (tdims.x < 2 || tdims.y < 2) {
        return g;
    }
    let scale = max(i32(ssr.march.z + 0.5), 1);
    let f = floor(pixel) / f32(scale);
    let t0 = vec2<i32>(floor(f));
    let fr = f - floor(f);
    let zt = 0.05 + 0.02 * frag_z;
    let inv_size = vec2<f32>(1.0) / max(ssr.misc.yz, vec2<f32>(1.0));
    let shift = vec2<f32>(dv.x, -dv.y);
    var tot = 0.0;
    var wsum = 0.0;
    var cb = vec3<f32>(0.0);
    var cc = vec3<f32>(0.0);
    for (var k = 0; k < 4; k = k + 1) {
        let o = vec2<i32>(k & 1, k >> 1u);
        let bw = select(1.0 - fr.x, fr.x, o.x == 1) * select(1.0 - fr.y, fr.y, o.y == 1);
        if (bw <= 0.0) {
            continue;
        }
        let t = min(t0 + o, tdims - vec2<i32>(1));
        let zp = textureLoad(ssr_depth, min(t * scale, ddims - vec2<i32>(1)), 0).r;
        let wt = bw * clamp(1.0 - abs(zp - frag_z) / zt, 0.0, 1.0);
        if (wt <= 0.0) {
            continue;
        }
        tot = tot + wt;
        let raw = textureLoad(ssr_trace, t, 0).xy;
        let sw = unpack2x16unorm(raw.y);
        if (sw.y <= 0.0) {
            continue;
        }
        let lobe = exp2(sw.x * 16.0) - 1.0;
        let off = clamp(shift * lobe, vec2<f32>(-48.0), vec2<f32>(48.0)) * inv_size;
        let hit = vec4<f32>(unpack2x16unorm(raw.x) + off, lobe, sw.y);
        cb = cb + (wt * sw.y) * reflect_ssr_color(hit, rough);
        cc = cc + (wt * sw.y) * reflect_ssr_color(hit, coat_rough);
        wsum = wsum + wt * sw.y;
    }
    if (tot <= 1e-4 || wsum <= 1e-6) {
        return g;
    }
    g.base = cb / wsum;
    g.coat = cc / wsum;
    g.w = wsum / tot;
    return g;
}

// REFLECT-VOL: what a reflection the screen did not answer meets past it -- `vox` the voxel
// scene's radiance (premultiplied) and opacity, `probe` the probes' (or the sky's) radiance about
// the ray's direction, `w` how much of this fragment the answer covers (0 = none: the
// environment stays exactly as it was).
struct VolGathered {
    vox: vec4<f32>,
    probe: vec3<f32>,
    w: f32,
};

#ifdef REFLECT_VOLUME
// Opaque surfaces: the half-resolution pass's texels around this fragment, bilinear over the
// 2x2-block grid and weighed by depth as the hit gather is (a car's edge does not take the
// ground's texel). Looser in depth than the hits: the answer is a 0.5-2 m voxel average.
fn reflect_volume_gather(pixel: vec2<f32>, frag_z: f32) -> VolGathered {
    var g: VolGathered;
    g.vox = vec4<f32>(0.0);
    g.probe = vec3<f32>(0.0);
    g.w = 0.0;
    let tdims = vec2<i32>(textureDimensions(vol_trace));
    if (ssr.vol_knobs.x < 0.5 || tdims.x < 2 || tdims.y < 2) {
        return g;
    }
    let f = (floor(pixel) + vec2<f32>(0.5)) * 0.5 - vec2<f32>(0.5);
    let t0 = vec2<i32>(floor(f));
    let fr = f - floor(f);
    let zt = 0.1 + 0.04 * frag_z;
    var wsum = 0.0;
    var vox = vec4<f32>(0.0);
    var probe = vec3<f32>(0.0);
    for (var k = 0; k < 4; k = k + 1) {
        let o = vec2<i32>(k & 1, k >> 1u);
        let bw = select(1.0 - fr.x, fr.x, o.x == 1) * select(1.0 - fr.y, fr.y, o.y == 1);
        let t = clamp(t0 + o, vec2<i32>(0), tdims - vec2<i32>(1));
        let raw = textureLoad(vol_trace, t, 0);
        let pz = reflect_volume_unpack_halves(raw.w);
        if (pz.y <= 0.0) {
            continue;
        }
        let wt = max(bw, 1e-3) * clamp(1.0 - abs(pz.y - frag_z) / zt, 0.0, 1.0);
        if (wt <= 0.0) {
            continue;
        }
        let vrg = reflect_volume_unpack_halves(raw.x);
        let vba = reflect_volume_unpack_halves(raw.y);
        let prg = reflect_volume_unpack_halves(raw.z);
        vox = vox + wt * vec4<f32>(vrg, vba);
        probe = probe + wt * vec3<f32>(prg, pz.x);
        wsum = wsum + wt;
    }
    if (wsum <= 1e-5) {
        return g;
    }
    g.vox = max(vox / wsum, vec4<f32>(0.0));
    g.probe = max(probe / wsum, vec3<f32>(0.0));
    g.w = 1.0;
    return g;
}

// Panes (not in the depth prepass, so not in the half-resolution pass): march here, inside the
// panes' own distance limit, from just off the pane along its reflected direction.
fn reflect_volume_pane(pos: vec3<f32>, gn: vec3<f32>, dir: vec3<f32>, rough: f32) -> VolGathered {
    var g: VolGathered;
    g.vox = vec4<f32>(0.0);
    g.probe = vec3<f32>(0.0);
    g.w = 0.0;
    let dist = length(pos);
    if (ssr.vol_knobs.x < 0.5 || dist >= ssr.pane.z) {
        return g;
    }
    if (ssr.vol_dims.w > 0.5) {
        var pl: VolPlace;
        pl.origin = ssr.vol_origin.xyz - frame.cam_pos.xyz;
        pl.size = ssr.vol_origin.w;
        pl.dims = ssr.vol_dims.xyz;
        pl.amb_k = ssr.vol_knobs.y * frame.sun_ambient.w;
        pl.sun_k = ssr.vol_knobs.z;
        pl.t_max = 32.0;
        pl.lod_start = reflect_volume_start_lod(rough);
        g.vox = reflect_volume_march(vol_amb, vol_sun, vol_nrm, ssr_samp, pl, pos + gn * REFLECT_VOLUME_LIFT, dir);
    }
    let gp = gi_irradiance(pos + frame.cam_pos.xyz, dir);
    g.probe = mix(sky_irradiance(dir), gp.rgb, gp.a) * frame.sun_ambient.w;
    g.w = 1.0 - smoothstep(ssr.pane.y, ssr.pane.z, dist);
    return g;
}
#endif

// REFLECT-VOL: the environment a reflection falls back to, with the volume in front of it.
// `env` is the prefiltered environment as before (already occluded); the voxel scene's answer
// covers its share of the ray (fogged like a screen hit), and what passes the grid takes the
// probes for a rough lobe, the environment for a glossy one. w = 0 returns `env` unchanged.
fn reflect_volume_env(env: vec3<f32>, vg: VolGathered, rough: f32, occ: f32, fog_v: f32) -> vec3<f32> {
    if (vg.w <= 0.0) {
        return env;
    }
    let rest = mix(env, vg.probe * occ, reflect_volume_probe_share(rough));
    let with_vol = vg.vox.rgb * fog_v + (1.0 - clamp(vg.vox.a, 0.0, 1.0)) * rest;
    return mix(env, with_vol, clamp(vg.w, 0.0, 1.0));
}

// REFLECT-001 debug colours. View 1 = surface class (fixed palette), 2 = roughness (grey),
// 3 = F0 / metal (red = F0 x 10, green = metal), 4 = clear coat (blue = strength, green =
// 1 - coat roughness), 5 = source (declared / RVMAT / part rule / body rule / default).
fn reflect_class_color(cls: u32) -> vec3<f32> {
    switch cls {
        case 1u: { return vec3<f32>(0.35, 0.35, 0.35); }   // matt
        case 2u: { return vec3<f32>(0.25, 0.40, 0.15); }   // paint matt (military)
        case 3u: { return vec3<f32>(0.90, 0.20, 0.20); }   // paint gloss
        case 4u: { return vec3<f32>(1.00, 0.55, 0.10); }   // paint metallic
        case 5u: { return vec3<f32>(0.95, 0.95, 1.00); }   // chrome
        case 6u: { return vec3<f32>(0.20, 0.60, 1.00); }   // glass
        case 7u: { return vec3<f32>(0.00, 1.00, 1.00); }   // mirror
        case 8u: { return vec3<f32>(1.00, 1.00, 0.30); }   // lamp, glass cover
        case 9u: { return vec3<f32>(0.80, 1.00, 0.30); }   // lamp, plastic cover
        case 10u: { return vec3<f32>(0.05, 0.05, 0.05); }  // rubber
        case 11u: { return vec3<f32>(0.55, 0.30, 0.65); }  // plastic
        case 12u: { return vec3<f32>(0.60, 0.70, 0.75); }  // bare metal
        case 13u: { return vec3<f32>(0.10, 0.95, 0.45); }  // building window glass
        default: { }
    }
    return vec3<f32>(1.0, 0.0, 1.0); // unclassified: magenta
}

// WGR_WINDOW_GLASS (ReflectMaterial.hpp, IsBuildingGlass). OFP keeps a building's glass in its
// textures' translucent texels: a pane texture is translucent all over (a10_sklo.paa 0.2,
// kiowa_sklo.paa 0.47), the cafe facade hospa_s2_tga.paa is opaque wall with panes at 0.4-0.47.
// So the texel's own alpha says how much of it is glass: none where it is opaque (wall, frame),
// all of it through the translucent range, fading over the last few percent before 1 so the
// filtered edge between a frame and its pane has no seam.
const BUILDING_GLASS_CLASS: u32 = 13u;
// What a pane's lit tint keeps of its diffuse light (glass absorbs, it does not scatter).
const BUILDING_GLASS_FILM: f32 = 0.35;
fn building_glass_weight(a: f32) -> f32 {
    return smoothstep(0.0, 0.02, a) * (1.0 - smoothstep(0.86, 0.96, a));
}

fn glass_hash3(p: vec3<f32>) -> f32 {
    let q = fract(p * vec3<f32>(0.1031, 0.1030, 0.0973));
    let r = q + dot(q, q.yzx + 33.33);
    return fract((r.x + r.y) * r.z);
}

// WGR_WINDOW_GLASS: is this pane texel (absolute world position) inside a break -- the glass
// shot or blown out? Not a clean sphere: the edge runs in and out along a coarse cell pattern
// between 0.7 and 1.1 of the radius, so what stays in the frame are jagged shards.
fn building_glass_broken(world: vec3<f32>) -> bool {
    let n = min(u32(ssr.tune.z + 0.5), 64u);
    for (var i = 0u; i < n; i = i + 1u) {
        let b = ssr.glass[i];
        let d = distance(world, b.xyz) / max(b.w, 1e-3);
        if (d < 1.1) {
            let jag = glass_hash3(floor((world - b.xyz) * 7.0) + vec3<f32>(f32(i) * 17.0));
            if (d < mix(0.7, 1.1, jag)) {
                return true;
            }
        }
    }
    return false;
}

// REFLECT-001 D.1 -- the section's lanes after its per-texel specular map (SMDI, RVMAT
// SpecularDetail). Arma 1-3 paint a whole car on one atlas, so the class (paint, from the body
// texture's name) also covered the tyres, the black trim and the dirt, and their clear coat
// reflected the sky: grey tyres, a grey sill, a pale V3S cab (test run reflectD-5728c24,
// 2026-10-23). SMDI G is the specular level the authors painted per texel and B the gloss
// (frame.wgsl / gpu_driven.wgsl, measured over 40 maps): a texel the authors left without
// specular gets no coat, no F0 and no metal; a dull one gets rougher. CWA has no such map and
// keeps its lanes as they were.
struct ReflLanes {
    a: vec4<f32>,
    b: vec4<f32>,
    specmap: vec3<f32>, // G level, B gloss, 1 = a map was bound (debug view 6)
};

fn reflect_lanes_with_specmap(r0: vec4<f32>, r1: vec4<f32>, uv: vec2<f32>, duv_dx: vec2<f32>,
                              duv_dy: vec2<f32>) -> ReflLanes {
    var o: ReflLanes;
    o.a = r0;
    o.b = r1;
    o.specmap = vec3<f32>(0.0);
    if (r1.x <= 0.5) {
        return o;
    }
    let refl_packed = bitcast<u32>(r1.z);
    o.b.z = f32(refl_packed & 7u);
    let slot = refl_packed >> 6u;
    if (slot != 0u) {
        // Explicit gradients: this branch is per-draw (non-uniform) control flow.
        let s = textureSampleGrad(textures[slot], samplers[(refl_packed >> 3u) & 7u], uv, duv_dx, duv_dy);
        let level = smoothstep(0.02, 0.25, s.g);
        o.a.y = r0.y * level;
        o.a.z = r0.z * level;
        o.a.w = r0.w * level;
        o.a.x = max(r0.x, 0.95 - 0.85 * clamp(s.b, 0.0, 1.0));
        o.specmap = vec3<f32>(s.g, s.b, 1.0);
    }
    // F.3: a coated paint's base is flake and pigment -- rough (>= 0.55) whatever the class or an
    // addon declares; the clear coat above carries the sharp reflection.
    let cls = u32(r1.x + 0.5);
    if ((cls == 3u || cls == 4u) && o.a.w > 0.0) {
        o.a.x = max(o.a.x, 0.55);
    }
    return o;
}

fn reflect_debug_color(r0: vec4<f32>, r1: vec4<f32>, view: u32) -> vec3<f32> {
    if (view == 1u) {
        return reflect_class_color(u32(r1.x + 0.5));
    }
    if (view == 2u) {
        return vec3<f32>(r0.x);
    }
    if (view == 3u) {
        return vec3<f32>(clamp(r0.y * 10.0, 0.0, 1.0), r0.z, 0.0);
    }
    if (view == 4u) {
        return vec3<f32>(0.0, r0.w * (1.0 - r1.y), r0.w);
    }
    let src = u32(r1.z + 0.5); // already unpacked by reflect_lanes_with_specmap
    return vec3<f32>(select(0.0, 1.0, src == 1u || src == 4u), select(0.0, 1.0, src == 2u || src == 4u),
                     select(0.0, 1.0, src == 3u || src == 5u)) * select(1.0, 0.5, src == 5u);
}

@fragment
fn fs_main(in: VsOut) -> @location(0) vec4<f32> {
    census(0u);
    if (alpha_ref > 0.0) {
        census(1u);
    }
    return shade_fragment(in, direct_ground_receiver(in));
}

#ifdef EARLY_DEPTH
// REN-OBJ-004: fs_main with the depth test forced before the shader; used only by prepassed
// pipelines (depth writes off), see gpu_driven.wgsl's fs_gpu_early for the reasoning.
@fragment
@early_depth_test(force)
fn fs_main_early(in: VsOut) -> @location(0) vec4<f32> {
    census(0u);
    if (alpha_ref > 0.0) {
        census(1u);
    }
    return shade_fragment(in, direct_ground_receiver(in));
}
#endif

// OnSurface (roads, footprint decals) colour output plus an explicit depth. Only pipelines
// built for Offset::Decal on the plain (non-skinned) path use this entry point: writing
// frag_depth turns early-Z off, which is acceptable for the handful of road/decal draws a
// frame and not for everything else.
struct SurfaceOut {
    @location(0) color: vec4<f32>,
    @builtin(frag_depth) depth: f32,
};

@fragment
fn fs_surface(in: VsOut) -> SurfaceOut {
    var out: SurfaceOut;
    // KILL DOOR (WGR_ROAD_KILL_DOOR=1). Paint every OnSurface fragment solid magenta and hand
    // it the nearest possible depth, so nothing downstream can hide it. It answers one question
    // and only one: is this road tile RASTERISED AT ALL?
    //
    // That is the question left after the Malden hole, and the two answers need opposite fixes.
    // Magenta appears -> the tile is submitted and drawn, and something after rasterisation
    // loses it (depth, blending, a later pass). Hole stays -> the tile never reaches the
    // rasteriser, and the fault is upstream in culling, LOD or the draw list, where no amount of
    // depth-conform tuning will ever reach it.
    //
    // Four things have already been eliminated by ablation and none of them was it: the
    // GPU-driven path, the CPU road split, the conform height source, and the lift itself
    // (raising it closes the fringes and never closes this hole). Guessing a fifth is worth
    // less than this one measurement.
    if (road_kill_door > 0.5) {
        out.color = vec4<f32>(1.0, 0.0, 1.0, 1.0);
        out.depth = 1.0; // reversed-Z near plane: wins every comparison
        return out;
    }
    out.color = shade_fragment(in, in.conform_w > 0.99);
    // The road's distance-scaled depth lift is not physical elevation. Do not let
    // it pull a ground-pinned road/decal through an opaque snow cover. Tracks and
    // roof shelter use the same deficit buffer as the terrain; rigid bridges stay.
    // Altitude snowline cover intentionally does NOT discard here: a mountain road
    // reads as cleared asphalt, which is the correct look, not a defect.
    if (in.conform_w > 0.99 && snow_depth(in.world_pos.xz + frame.cam_pos.xz) >= 0.04) {
        discard;
    }
    out.depth = surface_pixel_depth(in);
    return out;
}

// WGR_ROAD_PIXEL_CONFORM -- per-PIXEL terrain conform of an OnSurface draw's DEPTH.
//
// The vertex conform (vs_main, conform_sel 2) pins each road VERTEX to the terrain, but
// between two road vertices the road is a flat chord while the terrain is not: wherever the
// ground bulges up between them the terrain wins `GreaterEqual` and pokes through the ribbon
// as terrain-triangle-shaped patches (owner, Arma 2 Takistan, .tmp-shadow/a2clip). A
// vertex-side fix cannot reach a between-vertex error (WGR_CONFORM_RASTER moved 0.76% of the
// pixels), and the CPU road split along terrain triangles the old engine used
// (WGR_ROAD_CPU_SPLIT) was rejected as too expensive. So the depth is re-seated per fragment:
//
//   1. Take the fragment's view ray (camera-relative world_pos; the camera is at the origin).
//   2. Walk that ray onto the SAME height source the vertex conform reads (surface_y_raster,
//      i.e. surface_y unless WGR_CONFORM_RASTER=1) -- a short fixed-point iteration, because
//      the terrain height at the road-plane hit is not yet the terrain hit along the ray. At a
//      grazing 10 degrees a 0.2 m height gap is a 1.1 m slide along the ray, so lifting the
//      point vertically would leave the terrain fragment nearer and STILL winning. Three
//      steps converge to sub-cm on any slope the iteration is stable on (|slope| < 1/tan(el)),
//      and the lift below covers the residual.
//   3. Pull the seated point `pixel_lift` (+ 0.5 mm/m of distance) toward the camera ALONG
//      THE RAY -- always nearer under reversed-Z regardless of whether the camera looks down
//      onto or up at the road, unlike a vertical lift -- and re-apply the vertex path's
//      ndc-squared decal bias so WGR_DECAL_SCALE still means what it meant.
//
// The COLOUR position, shading and uv are untouched; only the depth this fragment is tested
// with moves. The rigid parts of a partly-pinned draw keep their fixed-function depth
// (conform_w = 0), and so does everything drawn before a heightmap exists.
const PIXEL_CONFORM_STEPS: i32 = 3;
// Below this |dir.y| the ray is too flat to solve for its terrain hit (a 1 m height gap is
// a 20 m slide); the point is seated vertically instead, which the lift then covers.
const PIXEL_CONFORM_MIN_DIR_Y: f32 = 0.05;
// How far the seated point may still be from the terrain before the solve is declared failed
// and the fragment keeps its vertex-conformed depth. Generous: the conform is worth having
// whenever it is roughly right, and this only has to catch the runaway case, where the error is
// metres rather than centimetres.
const PIXEL_CONFORM_MAX_RESIDUAL: f32 = 0.75;
// Per metre of seated distance, BEFORE the grazing division below. Sweepable, because the
// value that matters is the product of this and 1/|dir.y| and neither half is guessable.
override pixel_lift_per_m: f32 = 0.0067;
// Upper bound on the along-ray pull, as a fraction of the seated distance. The grazing
// compensation below is a division and therefore unbounded as the ray flattens; without a cap a
// near-horizontal ray would pull the road far enough toward the camera to show through a rise in
// front of it. Default 3.5% (the owner's value) = 2.8 m at 80 m: generous, because the residual it
// covers is itself metres along the ray once the grazing division is in play.
override pixel_lift_max_frac: f32 = 0.04;

// ROAD / DECAL per-pixel depth conform knobs, from the reserved fogfar lanes. Each reads 0 as
// "use the shipped default", so an unwritten camera is bit-identical to the pre-lane behaviour.
// The defaults here are the values swept on Malden -- see surface_pixel_depth in shader3d.wgsl
// for what they do and why the per-metre term is divided by the grazing angle.
fn road_lift_flat() -> f32 {
    return select(clamp(frame.fogfar.y, 0.0, 1.0), 0.02, frame.fogfar.y <= 0.0);
}
fn road_lift_per_m() -> f32 {
    return select(clamp(frame.fogfar.z, 0.0, 0.2), 0.0067, frame.fogfar.z <= 0.0);
}
fn road_lift_max_frac() -> f32 {
    return select(clamp(frame.fogfar.w, 0.0005, 2.0), 0.04, frame.fogfar.w <= 0.0);
}

fn surface_pixel_depth(in: VsOut) -> f32 {
    let w = clamp(in.conform_w, 0.0, 1.0);
    let dist = length(in.world_pos);
    if (w <= 0.0 || hm_params.enabled < 0.5 || dist <= 1e-3) {
        return in.clip.z;
    }
    let cam = frame.cam_pos.xyz;
    let dir = in.world_pos / dist;
    var p = in.world_pos;
    var i = 0;
    loop {
        if (i >= PIXEL_CONFORM_STEPS) { break; }
        // Camera-relative terrain height under the current point.
        let hy = surface_y_raster(p.xz + cam.xz, cam) - cam.y;
        if (abs(dir.y) > PIXEL_CONFORM_MIN_DIR_Y) {
            // Slide along the ray to where it reaches that height. Clamped so a step onto a
            // steep facing slope cannot throw the point far past the road it belongs to.
            let t = clamp(hy / dir.y, 0.5 * dist, 1.5 * dist);
            p = dir * t;
        } else {
            p = vec3<f32>(p.x, hy, p.z);
        }
        i = i + 1;
    }
    // DID THE ITERATION ACTUALLY CONVERGE? Three steps of a fixed-point solve are enough on any
    // slope the solve is stable on -- and it is NOT stable everywhere. The step slides along the
    // ray by hy / dir.y, so at a grazing angle a small height error is a large slide, and the
    // clamp above then pins the point at 1.5x its true distance. A fragment placed half again as
    // far away as the road really is loses the depth test against the terrain by TENS OF METRES,
    // which is why raising the lift narrowed the fringes and never closed the owner's hole on
    // Malden: the lift is centimetres and the error is not.
    //
    // Established by kill door (WGR_ROAD_KILL_DOOR=1): with depth forced to the near plane the
    // road is a continuous ribbon with no hole at all, so every fragment IS rasterised and the
    // loss is downstream in depth. Four upstream suspects had already been eliminated by
    // ablation -- GPU-driven, the CPU road split, the conform height source, and the lift.
    //
    // So: measure the residual and, when the solve did not land on the terrain, return the
    // VERTEX-conformed depth this function was handed. That is the depth the road had before
    // per-pixel conform existed -- imperfect, but never catastrophically wrong. A refinement
    // that cannot converge must not be allowed to return something worse than its input.
    let residual_y = surface_y_raster(p.xz + cam.xz, cam) - cam.y;
    if (abs(p.y - residual_y) > PIXEL_CONFORM_MAX_RESIDUAL) {
        return in.clip.z;
    }
    let seated_dist = length(p);
    // GRAZING COMPENSATION. The iteration above leaves a small height residual, and the comment
    // at the head of this function already states the conversion: a height gap becomes an
    // ALONG-RAY distance of gap / |dir.y|, which is 6x at the ~9 degrees you get looking down a
    // road from standing height, and 20x at the floor below. The lift has to cover the residual
    // in the same units the depth test sees it in, so it takes the same division -- otherwise a
    // constant that is generous when looking straight down is a coin toss at a grazing angle,
    // and the road breaks into a staggered chequer of tiles that win and lose the depth test
    // alternately. That is exactly what was reported on Malden: continuous from above,
    // continuous close up, and in pieces across the middle distance.
    //
    // Only the DISTANCE term is divided. `pixel_lift` stays flat so the near field and the
    // top-down view are bit-identical to before; there was nothing wrong with either.
    let graze = max(abs(dir.y), PIXEL_CONFORM_MIN_DIR_Y);
    // Live from the dev panel's Roads section via the reserved fogfar lanes; the override
    // constants remain as the env-var seed for a headless A/B and as the value an unwritten
    // camera falls back to.
    let flat = select(road_lift_flat(), pixel_lift, frame.fogfar.y <= 0.0 && pixel_lift > 0.0);
    let per_m = select(road_lift_per_m(), pixel_lift_per_m, frame.fogfar.z <= 0.0);
    let max_frac = select(road_lift_max_frac(), pixel_lift_max_frac, frame.fogfar.w <= 0.0);
    let lift = min(flat + per_m * seated_dist / graze, max_frac * seated_dist);
    let pulled = p * max(seated_dist - lift, 1e-3) / max(seated_dist, 1e-3);
    let clip = reverse_z(frame.proj * frame.view * vec4<f32>(pulled, 1.0));
    if (clip.w <= 1e-6) {
        return in.clip.z;
    }
    var ndc = clip.z / clip.w;
    ndc = ndc + depth_bias * ndc * ndc;
    return mix(in.clip.z, clamp(ndc, 0.0, 1.0), w);
}

fn direct_snow_receiver(in: VsOut) -> bool {
    // Keep vertices leave conform_w zero; only pinned On vertices set it to one.
    // CPU source admission separately proves mode-2 meshes contain no On hints.
    let material = materials[in.instance];
    let flags = material_flags(material);
    return (flags & MATFLAG_SNOW_RECEIVER) != 0u &&
        (flags & (2u | 4u | 8u | 16u | 32u)) == 0u &&
        // Solid cutout fabric/mesh keeps the unchanged base-alpha discard/A2C
        // coverage. Snow changes RGB, never its holes or sample mask.
        translucent <= 0.5 && material.sun_ambient.w <= 0.0 &&
        dot(material.emissive.rgb, material.emissive.rgb) < 1e-8 &&
        dot(in.normal, in.normal) > 1e-8 && in.conform_w <= 0.0;
}

fn direct_ground_receiver(in: VsOut) -> bool {
    if (frame.ground_weather.x <= 0.18 || linear <= 0.5) { return false; }
    let material = materials[in.instance];
    let flags = material_flags(material);
    if ((flags & MATFLAG_GROUND_RECEIVER) == 0u ||
        (flags & (2u | 4u | 8u | 16u | 32u)) != 0u || translucent > 0.5 ||
        material.sun_ambient.w > 0.0 || dot(material.emissive.rgb, material.emissive.rgb) >= 1e-8 ||
        in.conform_w > 0.0) { return false; }
    return rigid_ground_fragment(in.world_pos + frame.cam_pos.xyz, in.normal, in.world_pos);
}

fn direct_tree_snow_cover(in: VsOut) -> f32 {
    let material = materials[in.instance];
    if (alpha_ref <= 0.0 || translucent > 0.5 || linear <= 0.5 ||
        material.sun_ambient.w < 1.5 || (material_flags(material) & (2u | 4u | 8u | 16u | 32u)) != 0u) { return 0.0; }
    return tree_snow_coverage(in.world_pos, in.tree_snow.x, in.tree_snow.y);
}

fn shade_fragment(in: VsOut, ground_surface: bool) -> vec4<f32> {
    // Derivatives must run in uniform control flow — before the discard.
    let dwx = dpdx(in.world_pos);
    let dwy = dpdy(in.world_pos);
    // BLACK-UG A: the cave test measures depth under the DRAWN ground, crater dips included. This path's
    // fragment stage binds the crater views (snow_depth below reads the same buffer), so per fragment.
    cave_set_ground_dip(crater_height_offset(in.world_pos.xz + frame.cam_pos.xz));
    let uniform_uv_footprint = fwidth(in.uv);
    let boot_duv_dx = dpdx(in.uv);
    let boot_duv_dy = dpdy(in.uv);
    // REFLECT TJS bit 4: how fast the interpolated normal turns per pixel (specular AA).
    let refl_dn_x = dpdx(in.normal);
    let refl_dn_y = dpdy(in.normal);
    // The reflected camera carries an absolute-world water clip plane in Frame.
    // Terrain already honours it; apply the same plane to retained/skinned objects
    // so submerged geometry cannot leak into or occlude the planar reflection.
    // Main cameras upload a zero plane, making this branch compile to a cheap no-op.
    let clip_len2 = dot(frame.clip_plane.xyz, frame.clip_plane.xyz);
    if (clip_len2 > 0.0 &&
        dot(frame.clip_plane.xyz, in.world_pos + frame.cam_pos.xyz) + frame.clip_plane.w < 0.0) {
        discard;
    }
    // Per-draw material for this draw slot (base_instance == draw slot). Its emissive.w
    // packs the bindless texture + sampler indices ((tex_slot << 3) | sampler); the index
    // is uniform across a derivative quad (one instance per primitive), so implicit-mip
    // textureSample stays legal.
    let material = materials[in.instance];
    let packed = bitcast<u32>(material.emissive.w);
    let normal_packed = bitcast<u32>(material.normal_map.x);
    // AST-012A: report the albedo slot's wanted mip. The UV derivatives are the RAW ones --
    // `uv` below may have been displaced by parallax, and a POM step's derivative describes
    // the search, not the surface. The albedo alone is reported because it is the slot a
    // residency decision is about; the normal map shares its fate.
    mip_feedback_note(packed >> 3u, dpdx(in.uv), dpdy(in.uv));

#ifdef WHOLE_WORLD
    // Whole-world surfaces exist only in a whole-world process (shaders::shader_defs); elsewhere this
    // branch is not compiled, so the island game pays nothing for it.
    if ((material_flags(material) & MATFLAG_EARTH_SURFACE) != 0u) {
        // The global sphere is outside the finite landscape heightmap. Sampling
        // that map's cave, shadow, wetness or GI receivers would turn its curved
        // surface black below the local datum. Marked near ground adds bounded
        // detail and actual scene CSM/depth AO; the globe keeps global light.
        var sample_uv = in.uv;
        var sample_dx = boot_duv_dx;
        var sample_dy = boot_duv_dy;
        if (material.specular.w > 0.5) {
            let chart = earth_near_uv(in.uv);
            sample_uv = chart.xy;
            sample_dx *= chart.zw;
            sample_dy *= chart.zw;
        }
        var albedo = vec3<f32>(0.0);
        var merc = vec2<f32>(-1.0); // web-mercator position, tile mode only (the night lights)
        var egm_t = vec2<f32>(0.0); // FABLEFLIGHT WP2: z19 tile units, wrapped every 256 tiles, y north
        var coast_ref19 = vec2<f32>(0.0); // EARTH-COAST: the z19 position, tile mode only
        var coast_off19 = vec2<f32>(0.0);
        let tile_mode = u32(material.reflect0.z + 0.5);
        // EARTH-MATERIAL-GROUND (WGR_EARTH_MATERIAL_GROUND, EngineWgpu::SubmitEarthHorizon: reflect0.w = 1 + 0.98 x the
        // photo hue's strength on the tile pyramid's ground draws; the road ribbons' 7 is another thing)
        let emg_on = tile_mode != 0u && material.reflect0.w > 0.5 && material.reflect0.w < 2.5;
        // round 4: tint 0 (reflect0.w exactly 1) is the pure material ground -- the tile pyramid holds only the globe's
        // coarse levels then, and the photograph is not read at all (its level walk alone was ~two lookups a level).
        // A road ribbon over it says so with reflect0.w 7.25: its shoulders fade into a verge colour.
        let emg_pf = emg_on && material.reflect0.w < 1.001;
        // WW-GROUND-AUTO (EarthTileCache::PhotoShare): reflect0.w 2..2.49 is the photograph's share by the camera's
        // height above the ground -- the materials take its hue and then give way to it
        let emg_auto = select(0.0, clamp((material.reflect0.w - 2.0) / 0.49, 0.0, 1.0), emg_on && material.reflect0.w > 1.999);
        let road_pf = material.reflect0.w > 7.1 && material.reflect0.w < 7.5;
        var emg_coarse = vec3<f32>(0.0); // the imagery at a footprint of 40 m or more (sRGB): the de-lit hue's source
        if (tile_mode != 0u) {
            // The tile pyramid (EarthTileCache): mode 1 = mercator offsets from reflect0.xy, 2 = the globe's
            // equirectangular UVs, converted here.
            var ref19 = material.reflect0.xy;
            var off19 = in.uv;
            if (tile_mode == 2u) {
                let lon = in.uv.x * 360.0 - 180.0;
                let lat = clamp(90.0 - in.uv.y * 180.0, -85.0511, 85.0511) * 3.14159265 / 180.0;
                let m = vec2<f32>((lon + 180.0) / 360.0, (1.0 - asinh(tan(lat)) / 3.14159265) * 0.5) * 524288.0;
                ref19 = floor(m);
                off19 = m - ref19;
            }
            merc = (ref19 + off19) / 524288.0;
            coast_ref19 = ref19;
            coast_off19 = off19;
            egm_t = vec2<f32>(f32(i32(ref19.x) & 255) + off19.x, -(f32(i32(ref19.y) & 255) + off19.y));
            let lut = bitcast<u32>(material.reflect1.z) >> 6u;
            if (emg_pf) {
                albedo = vec3<f32>(0.0); // set from the materials below
            } else if (road_pf) {
                albedo = vec3<f32>(0.30, 0.30, 0.20); // a worn verge (sRGB): what the ribbon's shoulders fade into
            } else {
                let t = earth_tile_albedo(packed >> 3u, packed & 7u, lut, ref19, off19, max(length(dwx), length(dwy)));
                albedo = t.rgb;
            }
            if (emg_on && !emg_pf) {
                // a few times the pixel's footprint (40 m at least): the hue's source, and the reference the fine
                // photo's luminance detail is taken against on rock and ice
                emg_coarse = earth_tile_albedo(packed >> 3u, packed & 7u, lut, ref19, off19, max(max(length(dwx), length(dwy)) * 6.0, 40.0)).rgb;
            }
        } else {
            albedo = textureSampleGrad(textures[packed >> 3u], samplers[packed & 7u],
                                       sample_uv, sample_dx, sample_dy).rgb;
        }
        // (a zero normal resolved to the face's, as every other surface does: shading.wgsl surface_normal)
        var n = surface_normal(in.normal, in.world_pos, dwx, dwy);
        let ground_detail = material.light_ambient.w > 0.5;
        let distance = length(in.world_pos);
        var reflectance = 1.0;
        if (ground_detail) {
            let detail = earth_ground_detail(in.world_pos + frame.cam_pos.xyz, n,
                max(length(dwx),length(dwy)), distance, material.light_diffuse.xyz, material.light_ambient.xyz);
            n = detail.normal;
            reflectance = detail.reflectance;
        }
        // Sun height at THIS point of the globe (radial up from the planet centre, which sits a
        // radius below the origin anchor), not at the camera: the terminator is a twilight band,
        // not a knife edge, and the night side must not keep the camera's daytime sky light.
        // The Earth's centre and the Earth origin's up in world coordinates: (6400, -R, 6400) and +Y in the
        // Earth frame; from the moon frame the globe arrives through a frame transform and these come with
        // it (EngineWgpu::SubmitEarthHorizon). Detailed near ground carries its ECEF origin there instead.
        var earth_centre = vec3<f32>(6400.0, -6378137.0, 6400.0);
        var origin_up = vec3<f32>(0.0, 1.0, 0.0);
        if (!ground_detail && dot(material.light_ambient.xyz, material.light_ambient.xyz) > 0.5) {
            earth_centre = material.light_diffuse.xyz;
            origin_up = material.light_ambient.xyz;
        }
        let radial_up = normalize(in.world_pos + frame.cam_pos.xyz - earth_centre);
        // The light on the globe: from altitude the astronomical sun (material.specular.xyz, EngineWgpu
        // SubmitEarthHorizon), not the frame's main light, which is the moon while the origin has night --
        // the night side seen from space was lit by it. Near the ground the frame's light as before.
        let earth_aloft = smoothstep(12000.0, 50000.0, length(frame.cam_pos.xyz - earth_centre) - 6378137.0);
        var sun_travel = frame.sun_dir_world.xyz;
        if (dot(material.specular.xyz, material.specular.xyz) > 0.5) {
            sun_travel = normalize(mix(frame.sun_dir_world.xyz, material.specular.xyz, earth_aloft) + vec3<f32>(0.0, 1.0e-6, 0.0));
        }
        let sun_height = dot(radial_up, -sun_travel);
        // Mesh normals are built in the origin's flat tangent frame (up = +Y); tilt them onto the true
        // radial up so the globe and far horizon shade as a sphere. Near the origin this is a no-op.
        n = normalize(n + radial_up - origin_up);
        // Snow: the same snowline and deposit the objects and trees use (the Whole World producer sets a
        // real-world line from latitude and season), by altitude above the globe rather than the flat
        // frame's Y, which drops with curvature and stripped distant peaks. Cliffs stay bare.
        var surface = srgb_to_linear(albedo);
        // EARTH-MATERIAL-GROUND: calibrated materials by WorldCover's shares instead of the photograph (earth_cover,
        // earth_material_ground), with the ground-material atlas's scans as their detail at every distance (emg_detail;
        // in place of earth_ground_materials below); the photograph where the cover is not known
        var emg_sun = 1.0;
        var emg_canopy = 0.0; // round 4: the share of sky the near patch's own crowns hide (see the lighting below)
        let egm_t_dx = dpdx(egm_t);
        let egm_t_dy = dpdy(egm_t);
        if (emg_on && merc.x >= 0.0) {
            let emg_fp = max(length(dwx), length(dwy));
            let emg_wxz = in.world_pos.xz + frame.cam_pos.xz;
            // the cover read at a point bent by an Earth-fixed warp about a cover texel wide (SmartImposter's
            // cover_warp): the class edges never follow the texel grid. Round 3: near only (both axes from one noise
            // call); past ~8 m a pixel the edge noise of earth_material_ground breaks the grid on its own
            // (WGR_EARTH_MATERIAL_PROFILE, reflect1.y bits 16..17: 1 no scan layings, 2 the cover read alone -- cost
            // splits inside one launch)
            let emg_prof = (u32(max(material.reflect1.y, 0.0) + 0.5) >> 16u) & 3u;
            var warp = vec2<f32>(0.0);
            if (emg_fp < 8.0) {
                let warp_m = max(16.0, emg_fp * 1.5);
                warp = (er2_noise2(emg_wxz / (warp_m * 3.0) + vec2<f32>(17.0, 3.0)) - 0.5) * 2.0 * warp_m
                     * (1.0 - smoothstep(4.0, 8.0, emg_fp));
            }
            let emg_mpt = 76.43702829 / cosh(3.14159265 * (1.0 - 2.0 * merc.y)); // metres a z19 tile here
            // (world z is north; the z19 rows run south)
            var cov = earth_cover(bitcast<u32>(material.local_specular.w) >> 16u, coast_ref19,
                                  coast_off19 + vec2<f32>(warp.x, -warp.y) / emg_mpt, emg_fp, distance);
            let emg_alt = length(in.world_pos + frame.cam_pos.xyz - earth_centre) - 6378137.0;
            let emg_lat = atan(sinh(3.14159265 * (1.0 - 2.0 * merc.y)));
            if (emg_pf && cov.known < 0.999) {
                // no answer from WorldCover here: the neutral blend near; from far up (the globe beyond the resident
                // cover) the coarse photograph the plan still holds, zoom 0..5
                let nb = emg_neutral(emg_lat, emg_alt);
                cov.a = mix(nb.a, cov.a, cov.known);
                cov.b = mix(nb.b, cov.b, cov.known);
                let far_ph = smoothstep(250.0, 1000.0, emg_fp) * (1.0 - cov.known);
                if (far_ph > 0.0) {
                    let lut_f = bitcast<u32>(material.reflect1.z) >> 6u;
                    albedo = earth_tile_albedo(packed >> 3u, packed & 7u, lut_f, coast_ref19, coast_off19, max(emg_fp, 2000.0)).rgb;
                    surface = srgb_to_linear(albedo);
                }
                cov.known = 1.0 - far_ph;
            }
            if (cov.known > 0.0 && emg_prof != 2u) {
                // the near patch's own tree models stand on their floor; beyond them the canopy colour stands in
                var emg_near_trees = 0.0;
                if (ground_detail && material.local_specular.z > 1.0) {
                    let cuv = (emg_wxz - material.local_specular.xy) / material.local_specular.z;
                    // (and only as near as their crowns hide the ground: from a few km up the patch's floor read as a
                    // brown square under trees too small to cover it)
                    // WW-CANOPY-ALT (reflect1.y bit 20, WGR_EARTH_CANOPY_ALT; only with WW-GROUND-AUTO on): the brown
                    // square from above is gone by the camera's height (the photograph takes over from 50..100 m), so
                    // the floor no longer fades with the distance -- it stays wherever the tree models stand
                    let emg_far_fade = select(1.0 - smoothstep(350.0, 1100.0, distance), 1.0 - emg_auto,
                                              (u32(max(material.reflect1.y, 0.0) + 0.5) & 1048576u) != 0u);
                    emg_near_trees = smoothstep(0.0, 0.05, min(min(cuv.x, cuv.y), min(1.0 - cuv.x, 1.0 - cuv.y)))
                                   * emg_far_fade;
                }
                let emg_up = surface_normal(in.normal, in.world_pos, dwx, dwy).y;
                let emg_tint_s = select(select(clamp((material.reflect0.w - 1.0) / 0.98, 0.0, 1.0), emg_auto,
                                               material.reflect0.w > 1.999), 0.0, emg_pf);
                let mo = earth_material_ground(cov, surface, emg_coarse, emg_wxz, emg_fp, emg_up, emg_alt, emg_lat,
                                               emg_near_trees, emg_tint_s);
                var emg_col = mo.albedo;
                // the photograph's luminance detail (finer than its coarse sample) on rock and ice, clamped
                if (mo.photo_detail > 0.01) {
                    let lw = vec3<f32>(0.2126, 0.7152, 0.0722);
                    let ratio = dot(surface, lw) / max(dot(srgb_to_linear(emg_coarse), lw), 1.0e-4);
                    emg_col = emg_col * mix(1.0, clamp(ratio, 0.45, 1.7), mo.photo_detail);
                }
                // the scans, near to far (the near ground's relief, parallax and self-shadow included)
                let egm_slot_m = (bitcast<u32>(material.local_specular.w) >> 3u) & 0x1fffu;
                egm_relief_mode = select(0u, u32(max(material.light_ambient.w - 1.0, 0.0) + 0.5), ground_detail);
                let det = emg_detail(egm_slot_m, select(mo.layer_a, 255u, emg_prof == 1u), mo.layer_b, mo.share_b, egm_t,
                                     emg_lat, egm_t_dx, egm_t_dy, normalize(-in.world_pos), distance, -sun_travel, emg_fp,
                                     ground_detail);
                let emg_keep = cov.known * (1.0 - emg_auto); // WW-GROUND-AUTO: the photograph's share given back
                surface = mix(surface, emg_col * det.d.rgb, emg_keep);
                if (emg_pf) {
                    // what the later imagery tests read (the lawn's meadow, the beach sand, the snow's canopy): the
                    // material's far-field colour, in sRGB as the photograph's was
                    albedo = pow(max(mix(surface, emg_col, cov.known), vec3<f32>(0.0)), vec3<f32>(1.0 / 2.2));
                }
                n = normalize(n - vec3<f32>(det.s.x, 0.0, det.s.y) * 0.4 * emg_keep);
                emg_sun = 1.0 - 0.8 * det.sh * emg_keep;
                emg_canopy = cov.a.x * emg_near_trees * emg_keep;
            }
        }
        var relief_town = 0.0; // EARTH-RELIEF: the town plan's cover, which is built and paved (no gullies in it)
#ifdef EARTH_CITIES
        // EARTH-CITIES: the town plan's streets over the imagery (earth_city_streets)
        if (tile_mode != 0u) {
            let town_streets = earth_city_streets(coast_ref19, coast_off19, max(length(dwx), length(dwy)));
            relief_town = max(town_streets.a, 0.0);
            surface = mix(surface, town_streets.rgb, town_streets.a);
        }
#endif
        // EARTH-ROADS2: a road ribbon (EngineWgpu::SubmitEarthRoads2 marks it reflect0.w = 7) over the imagery it lies on
        let earth_road = material.reflect0.w > 6.5 && material.reflect0.w < 7.5;
        if (earth_road) {
            surface = earth_road2(surface, in.tangent, in.binormal, in.world_pos.xz + frame.cam_pos.xz,
                                  max(length(dwx), length(dwy)), distance);
        }
        // The sea floor: past a few metres of water the imagery photographs the sea's surface, not its floor, and its
        // zooms (and sources: Esri, EOX where Esri fails) disagree about the sea's colour -- under the drawn sea
        // that showed as rings round the camera (Helgoland at 9 km, 2026-10-25). A silt seabed there, as far up as
        // the sea is drawn (tw_water.wgsl EARTH_SEA_CEILING); above that the imagery is the ocean.
        {
            let floor_abs = in.world_pos + frame.cam_pos.xyz;
            let floor_h = length(floor_abs - earth_centre) - 6378137.0;
            let cam_alt = length(frame.cam_pos.xyz - earth_centre) - 6378137.0;
            let floor_w = smoothstep(-6.0, -20.0, floor_h) * (1.0 - smoothstep(30000.0, 40000.0, cam_alt));
            if (floor_w > 0.0) {
                surface = mix(surface, vec3<f32>(0.13, 0.12, 0.09), floor_w);
            }
        }
        // EARTH-COAST (on unless WGR_EARTH_COAST=0): the shore from the field, not the photograph. The sea's colour from above
        // the Tidewater sea's ceiling (it fades out from 30 to 40 km; below, Tidewater shades the water over this
        // ground), a foam line at the waterline, wet ground just above it and the beach strip by distance from it.
        var coast_sea = -1.0; // the sea weight for the glint below; -1: the coast is off (the old colour test)
        var coast_sd = 1.0e7;
        let coast_fp = max(length(dwx), length(dwy));
        let coast_cam_alt = length(frame.cam_pos.xyz - earth_centre) - 6378137.0;
        // only where it can show: the foam, wet and beach strips near the camera, the sea's colour and glint from
        // altitude (below 12 km the far sea is Tidewater's, drawn over this ground)
        if (earth_coast_mode() > 1u && merc.x >= 0.0 && !earth_road && (distance < 2500.0 || coast_cam_alt > 12000.0)) {
            let co = earth_coast(coast_ref19, coast_off19, coast_fp);
            if (co.known > 0.5) {
                coast_sd = co.sd;
                // the mapped shore is texels made smooth: break it with Earth-fixed noise a few metres wide
                let cn = earth_ground_noise(vec3<f32>(0.0), in.world_pos + frame.cam_pos.xyz, 0.08).x;
                let wobble = (cn - 0.5) * min(co.cell * 0.6, 4.0);
                let sd = co.sd + wobble;
                let aa = max(coast_fp, 0.5);
                let sea = smoothstep(aa, -aa, sd);
                // Open sea only: at least ~10 m deep (the heights, not the shelf below) and a couple of km off the
                // shore (a saturated field is farther than it reaches). Tidal flats, the Wadden Sea and estuaries are
                // shallow and narrow: there the photograph is the truth (flats, sediment, channels) and stays.
                let open_sea = smoothstep(4.0, 12.0, co.depth) * smoothstep(1500.0, 4000.0, -sd);
                coast_sea = sea * open_sea;
                let own = smoothstep(30000.0, 40000.0, coast_cam_alt);
                if (sea > 0.0) {
                    // depth: the shelf off the shore, then the sea floor (SmartImposter's globe.rchit)
                    let off = max(-sd, 0.0);
                    let depth = max(min(off * 0.4, 12.0), co.depth * smoothstep(15.0, 30.0, off));
                    // open ocean from orbit: a dark navy; over a shelf a little greener; shallows a muted teal
                    // (linear albedo, lit like the ground; orbital true-colour photographs of the North Sea and the
                    // open Atlantic as the reference)
                    let deep = vec3<f32>(0.0030, 0.0095, 0.0260);
                    let shelf = vec3<f32>(0.0045, 0.0170, 0.0300);
                    let shallow = vec3<f32>(0.0110, 0.0380, 0.0440);
                    var water = mix(shelf, deep, smoothstep(30.0, 200.0, depth));
                    water = mix(shallow, water, smoothstep(2.0, 20.0, depth));
                    surface = mix(surface, water, sea * open_sea * own);
                }
                // foam: a thin, broken line that runs up and back at the waterline
                let t = frame.foliagee.x;
                let band = 2.5 + 2.0 * cn;
                let swash = sin(t * 0.9 + cn * 6.28) * 0.5 + 0.5;
                let line = smoothstep(-band, -band * 0.3, sd) * (1.0 - smoothstep(-band * 0.2 + swash * 1.5, 0.6 + swash * 1.5, sd));
                let lace = earth_ground_noise(vec3<f32>(0.0), in.world_pos + frame.cam_pos.xyz + vec3<f32>(t * 0.3, 0.0, 0.0), 0.6).x;
                // (only where the field is fine enough to place a waterline a few metres wide: its zero crossing
                // from a tile coarser than ~10 m a texel is a guess, and traced steps under the water)
                let foam = line * smoothstep(0.35, 0.7, lace) * (1.0 - smoothstep(band * 0.5, band * 2.0, coast_fp))
                         * (1.0 - smoothstep(8.0, 16.0, co.cell));
                surface = mix(surface, vec3<f32>(0.80, 0.82, 0.82), foam * 0.85);
                // wet ground: right at the waterline, darker
                let world_c = in.world_pos + frame.cam_pos.xyz;
                let hc = length(world_c - earth_centre) - 6378137.0;
                let damp = smoothstep(1.5 + 1.2 * cn, 0.0, sd) * (1.0 - sea) * (1.0 - smoothstep(2.0, 5.0, hc));
                surface = surface * mix(1.0, 0.6, damp);
            }
        }
        // FABLEFLIGHT WP2: ground materials below the photo's texel (WGR_EARTH_GROUND_MATERIALS=1).
        var egm_sun = emg_sun; // EARTH-GROUND-POM: the relief's self-shadow, onto sun_occlusion below
        var egm_debug = false; // EARTH-GROUND-POM debug view (WGR_EARTH_POM_DEBUG=1)
        var egm_dbg = vec3<f32>(0.0);
        let egm_slot = (bitcast<u32>(material.local_specular.w) >> 3u) & 0x1fffu; // (16..31: EARTH-COVER's slot)
        if (ground_detail && tile_mode != 0u && egm_slot != 0u && merc.y >= 0.0 && !emg_on
            && distance < select(220.0, 320.0, material.light_diffuse.w > 0.5)) {
            let egm_lat = atan(sinh(3.14159265 * (1.0 - 2.0 * merc.y)));
            let egm_up = dot(surface_normal(in.normal, in.world_pos, dwx, dwy), vec3<f32>(0.0, 1.0, 0.0));
            let egm_view = normalize(-in.world_pos);
            // the class map rides the atlas's free tile (column 3, row 3: 128 x 128 texels over the near patch whose
            // origin and span are local_specular.xyz in the local frame)
            var egm_classes = vec4<f32>(0.0);
            let egm_dim = vec2<f32>(textureDimensions(textures[egm_slot], 0));
            if (material.local_specular.z > 1.0) {
                let cuv = (in.world_pos.xz + frame.cam_pos.xz - material.local_specular.xy) / material.local_specular.z;
                if (all(cuv > vec2<f32>(0.0)) && all(cuv < vec2<f32>(1.0))) {
                    egm_classes = textureSampleLevel(textures[egm_slot], samplers[0],
                        (vec2<f32>(1536.0) + cuv * 127.0 + vec2<f32>(0.5)) / egm_dim, 0.0);
                }
            }
            // EARTH-GROUND2 (EngineWgpu::SubmitEarthHorizon: light_diffuse.w = 1 while WGR_EARTH_GROUND2=1): the second
            // class tile (column 3, row 2) and the cover-driven layers
            let egm_ground2 = material.light_diffuse.w > 0.5;
            var egm_classes2 = vec4<f32>(0.0);
            if (egm_ground2 && material.local_specular.z > 1.0) {
                let cuv2 = (in.world_pos.xz + frame.cam_pos.xz - material.local_specular.xy) / material.local_specular.z;
                if (all(cuv2 > vec2<f32>(0.0)) && all(cuv2 < vec2<f32>(1.0))) {
                    egm_classes2 = textureSampleLevel(textures[egm_slot], samplers[0],
                        (vec2<f32>(1536.0, 1024.0) + cuv2 * 127.0 + vec2<f32>(0.5)) / egm_dim, 0.0);
                }
            }
            // EARTH-GROUND3 (light_diffuse.w = 2 while WGR_EARTH_GROUND3 is on and its biome mask is in the atlas,
            // column 3, row 2, texels 128..255): canopy, water proximity, curvature, wet soil
            let egm_ground3 = material.light_diffuse.w > 1.5 && egm_dim.y > egm_dim.x * 1.5;
            var egm_bio = vec4<f32>(0.0, 0.0, 0.5, 0.0);
            if (egm_ground3 && material.local_specular.z > 1.0) {
                let cuv3 = (in.world_pos.xz + frame.cam_pos.xz - material.local_specular.xy) / material.local_specular.z;
                if (all(cuv3 > vec2<f32>(0.0)) && all(cuv3 < vec2<f32>(1.0))) {
                    egm_bio = textureSampleLevel(textures[egm_slot], samplers[0],
                        (vec2<f32>(1664.0, 1024.0) + cuv3 * 127.0 + vec2<f32>(0.5)) / egm_dim, 0.0);
                }
            }
#ifdef EARTH_SAND_SEAS
            egm_sand = earth_sand_sea(egm_lat * 57.29578, merc.x * 360.0 - 180.0);
#endif
            let egm_nrm = surface_normal(in.normal, in.world_pos, dwx, dwy);
            let egm_alt = length(in.world_pos + frame.cam_pos.xyz - earth_centre) - 6378137.0;
            egm_relief_mode = u32(max(material.light_ambient.w - 1.0, 0.0) + 0.5);
            let egm = earth_ground_materials(egm_slot, albedo, egm_t, egm_lat, egm_up, dpdx(egm_t), dpdy(egm_t), egm_view,
                                             distance, egm_classes, -sun_travel, egm_ground2, egm_classes2,
                                             in.world_pos.xz + frame.cam_pos.xz, egm_ground3, egm_bio, egm_alt, egm_nrm,
                                             dwx, dwy);
            surface = mix(surface * egm.k, egm.own, egm.own_w);
            egm_sun = egm.sun;
            n = normalize(n - vec3<f32>(egm.slope.x, 0.0, egm.slope.y));
            egm_debug = (egm_relief_mode & 2u) != 0u;
            egm_dbg = egm.pom_dbg;
        }
        // EARTH-RELIEF (WGR_EARTH_RELIEF=1, reflect1.y bit 4): the sub-30 m gullies and hummocks the heights are too coarse to
        // hold, as a normal, after SmartImposter's dem.rs relief() (MIT, THIRD_PARTY_NOTICES 1.11): creased valleys 150 m and
        // 64 m apart and bumps of 28 m, as strong as the ground is steep (none below a 1.2 % grade, full at 33 %), none under
        // roads, the town plan or the shore band, and a wave is left out once a pixel is wider than a fifth of it.
        if ((u32(max(material.reflect1.y, 0.0) + 0.5) & 16u) != 0u && tile_mode != 0u && !earth_road && distance < 9000.0) {
            let rn = normalize(surface_normal(in.normal, in.world_pos, dwx, dwy) + radial_up - origin_up);
            let rc = max(dot(rn, radial_up), 0.2);
            let rt = clamp((sqrt(max(1.0 - rc * rc, 0.0)) / rc - 0.012) / 0.32, 0.0, 1.0);
            var rsteep = rt * rt * (3.0 - 2.0 * rt) * (1.0 - relief_town);
            if (coast_sea >= 0.0) {
                rsteep *= smoothstep(20.0, 80.0, coast_sd);
            }
            if (rsteep > 0.0) {
                let rworld = in.world_pos + frame.cam_pos.xyz;
                let rfp = max(length(dwx), length(dwy));
                var rg = vec3<f32>(0.0);
                for (var k = 0; k < 3; k++) {
                    let wave = select(select(28.0, 64.0, k == 1), 150.0, k == 0);
                    let weight = select(select(0.22, 0.5, k == 1), 1.0, k == 0);
                    let keep = 1.0 - clamp((rfp / wave - 0.12) / 0.14, 0.0, 1.0);
                    if (keep > 0.0) {
                        let v = earth_ground_noise(vec3<f32>(0.0), rworld + vec3<f32>(17.3 * f32(k) * wave), 1.0 / wave);
                        // the two larger: creases along their lows; the third plain bumps
                        let dv = select(2.0, 4.0 * sign(2.0 * v.x - 1.0), k < 2);
                        rg += v.yzw * (weight * keep * dv);
                    }
                }
                rg *= 2.8 * rsteep;
                n = normalize(n - (rg - n * dot(rg, n)));
            }
        }
        // Beaches: Tidewater's sand (earth_tw_sand) on pale, warm, gentle ground from a few metres under
        // the sea to a few above it -- OFP's sand on a placed island, real beaches in the imagery. The
        // detail tile rides in the Stage1 slot (normal_map.z: bound).
        if (ground_detail && material.normal_map.z > 0.5 && distance < 2500.0) {
            let world_abs = in.world_pos + frame.cam_pos.xyz;
            let h = length(world_abs - earth_centre) - 6378137.0;
            let up = max(dot(surface_normal(in.normal, in.world_pos, dwx, dwy), vec3<f32>(0.0, 1.0, 0.0)), 0.2);
            let grade = sqrt(max(1.0 - up * up, 0.0)) / up;
            let lum = dot(albedo, vec3<f32>(0.2126, 0.7152, 0.0722));
            let sandy = smoothstep(0.30, 0.42, lum) * smoothstep(0.02, 0.07, albedo.r - albedo.b);
            var w = sandy * smoothstep(6.0, 3.5, h) * smoothstep(-6.0, -3.0, h) * smoothstep(0.5, 0.25, grade)
                  * (1.0 - smoothstep(1500.0, 2500.0, distance));
            // EARTH-COAST: also the strip along the shore by distance from it (out to ~45 m, a few metres into the
            // water), up to 8 m above the sea -- the height band alone missed beaches on raised shores
            if (coast_sea >= 0.0) {
                let beach = smoothstep(45.0, 25.0, coast_sd) * smoothstep(-8.0, -2.0, coast_sd);
                w = max(w, sandy * beach * smoothstep(8.0, 4.0, h) * smoothstep(0.5, 0.25, grade)
                           * (1.0 - smoothstep(1500.0, 2500.0, distance)));
            }
            if (w > 0.001) {
                let sand = earth_tw_sand(normal_packed >> 3u, world_abs, in.world_pos, h,
                                         max(length(dwx), length(dwy)), grade, dwx, dwy);
                surface = mix(surface, sand.albedo, w);
                n = normalize(n - vec3<f32>(sand.slope.x, 0.0, sand.slope.y) * w);
                // EARTH-BAYS (WGR_EARTH_BAYS=1, reflect1.y bit 2; after SmartImposter's globe.rchit, MIT): on a sea
                // beach the swash keeps a band of sand dark and wet, and a broken dark wrack line -- seaweed and
                // driftwood of the last high tide -- runs a few metres up it
                if ((u32(max(material.reflect1.y, 0.0) + 0.5) & 2u) != 0u && coast_sea >= 0.0 && coast_sd > -4.0 && coast_sd < 30.0) {
                    let bn0 = earth_ground_noise(vec3<f32>(0.0), world_abs, 0.11).x;
                    let damp = 0.75 * (1.0 - smoothstep(0.6, 4.5 + 3.0 * bn0, coast_sd));
                    surface = surface * mix(1.0, 0.55, damp * w);
                    let at = 7.5 + 4.0 * (earth_ground_noise(vec3<f32>(0.0), world_abs, 0.05).x - 0.5);
                    let wr = (1.0 - smoothstep(0.2, 1.4, abs(coast_sd - at)))
                           * smoothstep(0.45, 0.7, earth_ground_noise(vec3<f32>(0.0), world_abs, 0.7).x);
                    surface = mix(surface, surface * vec3<f32>(0.42, 0.38, 0.30), wr * 0.85 * w);
                }
            }
        }
#ifdef EARTH_LAWN
        // LAWN: the grass layer marched over meadow imagery (the snow below still covers it)
        var earth_lawn_ao = 1.0;
        var earth_lawn_sun = 1.0;
        if (earth_lawn_p.b.w > 0.5 && !earth_road) {
            let lawn_up = normalize(surface_normal(in.normal, in.world_pos, dwx, dwy) + radial_up - origin_up);
            let lawn_cover = lawn_ring_cover(earth_lawn_p, length(in.world_pos.xz), lawn_up.y) * earth_lawn_meadow(albedo)
                           * earth_lawn_p.grass.y;
            if (lawn_cover > 0.03) {
                let lw = lawn_shade_core(earth_lawn_hc, earth_lawn_alb, earth_lawn_nrm, earth_lawn_samp, earth_lawn_p,
                                         in.world_pos.xz + frame.cam_pos.xz, in.world_pos, lawn_up,
                                         min(length(dwx), length(dwy)), surface, in.clip.xy, lawn_cover, -sun_travel,
                                         frame.relief.z);
                if (lw.live) {
                    if (lw.blade) {
                        surface = lw.albedo;
                        n = normalize(lw.n + radial_up - origin_up);
                    }
                    earth_lawn_ao = lw.ao;
                    earth_lawn_sun = lw.sun;
                }
            }
        }
#endif
        // (EARTH-SNOW lays the climate's snow below instead of this altitude line: the line is then the objects')
        let es_climate = (u32(max(material.reflect1.y, 0.0) + 0.5) & 1u) != 0u;
        let snowline_on = frame.snow_surface.y >= 0.0 && frame.snow_surface.z > 0.0 && !es_climate;
        if (frame.snow_surface.x > 0.0 || snowline_on) {
            let world_abs = in.world_pos + frame.cam_pos.xyz;
            let altitude = length(world_abs - earth_centre) - 6378137.0;
            var depth = frame.snow_surface.x;
            if (snowline_on) {
                depth = max(depth, smoothstep(frame.snow_surface.y, frame.snow_surface.y + frame.snow_surface.z, altitude)
                    * frame.snow_surface.w);
            }
            // Footprints and tracks (the deficit window around the camera) press into the cover: the
            // carved snow is compacted (darker) and its walls tilt the normal, so a trail reads as depth.
            let deficit = snow_deficit(world_abs.xz);
            let carved = clamp(deficit / max(depth, 0.01), 0.0, 1.0);
            // Real alpine cover clings to slopes well past the 45 degrees fresh-fall shading allows.
            let up = dot(n, radial_up);
            // Near ground only: on the coarse distant mesh the cover cut hard-edged white polygons over
            // the satellite imagery, which already shows the real snow from there.
            let cover = smoothstep(0.002, 0.04, depth) * smoothstep(0.18, 0.45, up) *
                        (1.0 - smoothstep(1500.0, 5000.0, distance));
            if (cover > 0.0) {
                let footprint = max(length(dwx), length(dwy));
                let powder = snow_powder_pair(world_abs, n, footprint, carved);
                var snow_n = powder.normal;
                if (deficit > 0.0) {
                    let e = 0.125;
                    let gx = snow_deficit(world_abs.xz + vec2<f32>(e, 0.0)) - snow_deficit(world_abs.xz - vec2<f32>(e, 0.0));
                    let gz = snow_deficit(world_abs.xz + vec2<f32>(0.0, e)) - snow_deficit(world_abs.xz - vec2<f32>(0.0, e));
                    snow_n = normalize(snow_n + vec3<f32>(gx, 0.0, gz) / (2.0 * e));
                }
                surface = mix(surface, powder.albedo, cover);
                n = normalize(mix(n, snow_n, cover));
            }
        }
        // EARTH-SNOW (WGR_EARTH_SNOW=1): snow where the climate has it lying, per pixel, from the place's latitude,
        // longitude and height and the time of year (SmartImposter's globe.rchit snow, MIT). The snowline is not a
        // contour: slopes that face the pole keep it longer and lower, it ends in patches and tongues, cliffs shed it,
        // the sea and open water stay bare, lakes freeze where it is well below freezing, roads are ploughed. Unlike
        // the snowline above it reaches the horizon and orbit: the imagery is a summer photograph.
        let es_bits = u32(max(material.reflect1.y, 0.0) + 0.5);
        if ((es_bits & 1u) != 0u) {
            let es_abs = in.world_pos + frame.cam_pos.xyz;
            let es_elev = length(es_abs - earth_centre) - 6378137.0;
            var es_lat = 0.0;
            var es_lon = 0.0;
            var es_q = vec2<f32>(0.0);    // Earth-fixed noise coordinates, ~one z19 tile (or 50 m) a unit
            var es_period = 0;
            if (merc.x >= 0.0) {
                es_lon = merc.x * 360.0 - 180.0;
                es_lat = degrees(atan(sinh(3.14159265 * (1.0 - 2.0 * merc.y))));
                es_q = egm_t;
                es_period = 256;
            } else {
                // no tile pyramid on this draw: the origin's latitude and longitude ride in reflect1.zw
                let lat0 = radians(material.reflect1.z);
                let pole = vec3<f32>(0.0, sin(lat0), cos(lat0));
                let meridian = vec3<f32>(0.0, cos(lat0), -sin(lat0));
                es_lat = degrees(asin(clamp(dot(radial_up, pole), -1.0, 1.0)));
                es_lon = material.reflect1.w + degrees(atan2(radial_up.x, dot(radial_up, meridian)));
                es_q = es_abs.xz / 50.0;
            }
            let es_winter = f32((es_bits >> 8u) & 255u) / 127.5 - 1.0;
            let es_kind = (es_bits >> 2u) & 3u;
            let es_t = es_climate_temp(es_lat, es_lon, es_elev, es_winter);
            let es_fp = max(length(dwx), length(dwy));
            if (es_snow_cover(es_t - vec2<f32>(6.0)) > 0.0) {
                let f_big = 1.0 - smoothstep(60.0, 250.0, es_fp);
                let f_fine = 1.0 - smoothstep(4.0, 16.0, es_fp);
                // (each noise only where it can show: they were most of the cost, 2-3 ms at 720p over a snowed-in view)
                var n_big = 0.5;
                if (f_big > 0.0) {
                    n_big = mix(0.5, es_fbm(es_q * 0.25 + vec2<f32>(91.0), select(0, es_period / 4, es_period > 0)), f_big);
                }
                var n_fine = 0.5;
                if (f_fine > 0.0) {
                    n_fine = mix(0.5, es_fbm(es_q * 2.0 + vec2<f32>(67.0), es_period * 2), f_fine);
                }
                let frozen = es_t.x + (n_big - 0.5) * 3.0 < -4.0;
                var patch_n = 0.5;
                if (frozen) {
                    patch_n = es_fbm(es_q * 0.5 + vec2<f32>(23.0), select(0, es_period / 2, es_period > 0));
                }
                let img = srgb_to_linear(albedo);
                // open water in the photograph (the sea, a lake the map has no outline for): the colour (deep blue,
                // darker than land), and the sea field where it is known
                let img_water = smoothstep(0.02, 0.08, img.b - max(img.r, img.g * 0.85))
                              * (1.0 - smoothstep(0.12, 0.3, dot(img, vec3<f32>(0.2126, 0.7152, 0.0722))));
                var open_water = select(img_water, 0.0, frozen);
                if (coast_sea >= 0.0) { open_water = max(open_water * (1.0 - smoothstep(-2.0, 2.0, coast_sd)), coast_sea); }
                if (es_kind == 2u) {
                    // a lake: frozen over, the snow on the ice blown off it in places; open, it stays water
                    if (frozen) {
                        let s = min(es_snow_cover(es_t) + 0.5, 1.0) * mix(0.35, 1.0, smoothstep(0.3, 0.5, patch_n * 0.7 + n_fine * 0.3));
                        surface = mix(vec3<f32>(0.24, 0.30, 0.34), snow_powder_albedo(es_abs, es_fp, 0.0), s);
                        n = radial_up;
                    }
                } else if (es_kind == 1u) {
                    // a ploughed road: dark and wet, grey slush left in drifts along it
                    let s = es_snow_cover(es_t);
                    surface = mix(surface * mix(1.0, 0.8, s), vec3<f32>(0.5, 0.51, 0.53), s * 0.45 * smoothstep(0.35, 0.75, n_fine));
                } else {
                    let ng = normalize(surface_normal(in.normal, in.world_pos, dwx, dwy) + radial_up - origin_up);
                    let slope = 1.0 - max(dot(ng, radial_up), 0.0);
                    let north = normalize(vec3<f32>(0.0, 0.0, 1.0) - radial_up * radial_up.z + vec3<f32>(0.0, 0.0, 1.0e-5));
                    let facing = clamp(dot(ng, north) * sign(es_lat) * 2.5, -1.0, 1.0); // 1: faces the pole
                    let dt = -2.2 * facing + (n_big - 0.5) * 5.0 + (n_fine - 0.5) * 2.2;
                    var s = es_snow_cover(es_t + vec2<f32>(dt));
                    // (thin snow lies in patches, not as a grey film: sharpened up close)
                    s = mix(s, smoothstep(0.3, 0.7, s + (n_fine - 0.5) * 0.5), f_fine);
                    s *= 1.0 - smoothstep(0.34, 0.5, slope + (n_big - 0.5) * 0.1 + (n_fine - 0.5) * 0.08);
                    s *= 1.0 - open_water;
                    if (frozen) {
                        // ice under the photograph's lakes: the snow on it in drifts
                        s = mix(s, min(s + 0.5, 1.0) * mix(0.35, 1.0, smoothstep(0.3, 0.5, patch_n * 0.7 + n_fine * 0.3)), img_water);
                        surface = mix(surface, vec3<f32>(0.24, 0.30, 0.34), img_water * (1.0 - open_water));
                    }
                    if (s > 0.0) {
                        // a snowed-in forest from afar: dark crowns loaded with white (the imagery's dark canopy),
                        // not a white sheet; near, the trees stand on the snow themselves
                        let lum = dot(img, vec3<f32>(0.2126, 0.7152, 0.0722));
                        let canopy = (1.0 - smoothstep(0.03, 0.08, lum)) * smoothstep(1500.0, 4000.0, distance) * (1.0 - img_water);
                        let powder = snow_powder_pair(es_abs, n, es_fp, 0.0);
                        let snow_alb = mix(powder.albedo, vec3<f32>(0.25, 0.27, 0.29), canopy * 0.85);
                        // the snow's own relief: soft pillows and hollows of 5-15 m (fine powder grain below)
                        var snow_n = powder.normal;
                        if (es_fp < 14.0) {
                            let pil = snow_noise(es_abs.xz * 0.085 + vec2<f32>(31.0));
                            let k = 0.5 * 0.085 * (1.0 - smoothstep(4.0, 14.0, es_fp));
                            snow_n = normalize(snow_n - vec3<f32>(pil.y * k, 0.0, pil.z * k));
                        }
                        surface = mix(surface, snow_alb, s);
                        n = normalize(mix(n, snow_n, s));
                    }
                }
            }
        }
        // EARTH-SI-BUILDINGS (WGR_EARTH_SI_BUILDINGS, reflect1.y bit 5, set per building draw): SmartImposter's
        // building shading (shaders/building.rchit) on the engine's facade kit and extrusions, si_building
        var bld_emit = vec3<f32>(0.0);
        // WW-FACADES (WGR_EARTH_SHADER_FACADES, reflect1.y bit 6): an extrusion wall with its facade in the vertex frame
        var ww_glass = -1.0;
        var ww_cell = vec2<i32>(0);
        if ((u32(max(material.reflect1.y, 0.0) + 0.5) & 64u) != 0u && in.binormal.x >= 2.0 && abs(in.normal.y) < 0.35) {
            let wf = ww_facade(in.tangent, in.binormal, max(length(dwx), length(dwy)));
            surface = wf.surface;
            ww_glass = wf.glass;
            ww_cell = wf.cell;
        }
        if ((u32(max(material.reflect1.y, 0.0) + 0.5) & 32u) != 0u) {
            let bld = si_building(surface, n, in.world_pos + frame.cam_pos.xyz, in.uv, max(length(dwx), length(dwy)),
                                  distance, sun_height, material.sun_diffuse.w, -normalize(in.world_pos), ww_glass, ww_cell);
            surface = bld.surface;
            bld_emit = bld.emit;
        }
        let twilight = smoothstep(-0.12, 0.05, sun_height);     // sky light: gone ~7 degrees below
        let sun_reach = smoothstep(-0.015, 0.06, sun_height);   // direct sun thins out through the air
        let daylight = max(dot(n, -sun_travel), 0.0) * sun_reach;
        var ambient_occlusion = 1.0;
        var sun_occlusion = 1.0;
        // WW-GROUND-FAR-SHADOW (reflect1.y bit 19, WGR_EARTH_GROUND_FAR_SHADOW): the ground read the sun's map only to
        // 200..400 m, the map itself reaches its last split (1,200 m by default) -- trees and buildings read it that far,
        // the floor between them did not, so a sunny "clearing" 200..400 m out closed up on approach. Now the floor
        // reads the map to its end (shadow_strength fades there by itself), past 200 m with the cheap 3x3 tent.
        let ww_far_shadow = (u32(max(material.reflect1.y, 0.0) + 0.5) & 524288u) != 0u;
        let n_casc = i32(frame.shadow.ctl.x);
        let map_end = select(0.0, frame.shadow.splits[clamp(n_casc - 1, 0, 3)], n_casc > 0);
        let ground_shadow_reach = select(400.0, max(400.0, map_end * 1.45), ww_far_shadow);
        if ((ground_detail || earth_road) && distance < ground_shadow_reach) {
            // Actual camera-relative scene CSM and depth AO, with their existing
            // readiness guards. Never sample the finite island's cave/GI maps.
            let receiver = 1.0 - smoothstep(200.0,400.0,distance);
            ambient_occlusion = mix(1.0,gtao_ao(in.clip.xy),receiver);
            if (ww_far_shadow) {
                sun_occlusion = 1.0 - shadow_strength_lod(in.world_pos, n, 1.0, dwx, dwy, select(0u, 2u, distance > 200.0));
            } else {
                sun_occlusion = 1.0 - receiver * shadow_strength(in.world_pos, n, 1.0, dwx, dwy);
            }
        }
        // WW-CANOPY-SHADE (WGR_EARTH_CANOPY_SHADE, reflect1.y bit 18): the shadow map ends 200..400 m from the camera,
        // and beyond it the floor under the tree models was in full sun -- a shaded disc that travelled with the camera.
        // Past that band the floor keeps the crowns' average shade (about 70 % of the canopy share), faded in exactly as
        // the map's own shadow fades out, so the two meet without a seam.
        if ((u32(max(material.reflect1.y, 0.0) + 0.5) & 262144u) != 0u && emg_canopy > 0.0) {
            // where the real map still lights the floor the stand-in steps back: 200..400 m before, with
            // WW-GROUND-FAR-SHADOW the map's own fade at its end (the same ramp shadow.wgsl applies there)
            let eye_depth_c = dot(in.world_pos, frame.shadow.cam_fwd.xyz);
            let map_fade = clamp((map_end - eye_depth_c) / max(frame.shadow.ctl.z, 0.001), 0.0, 1.0);
            let map_share = select(0.0, select(1.0 - smoothstep(200.0, 400.0, distance), map_fade, ww_far_shadow),
                                   ground_detail || earth_road);
            // WW-CANOPY-SUN: the share of floor the crowns shade grows as the sun sinks (the same cover casts longer
            // shadows): 1 - (1 - c)^(1 / sin e), at most 85 % (gaps in the leaves); at a high sun about the cover c
            let c = clamp(emg_canopy, 0.0, 0.999);
            let shaded = forest_floor_shade(c, sun_height);
            sun_occlusion = sun_occlusion * mix(1.0 - 0.85 * shaded, 1.0, map_share);
            // FOREST-SHADOW-BAND (WGR_FOREST_SHADOW_BAND): inside the map the crowns cast only from its first
            // cascade (the farther ones take a thinned cluster cut); past it the floor keeps at least the same
            // stand-in shade, by min() so the cascades' own shadow is never deepened twice
            sun_occlusion = min(sun_occlusion, 1.0 - forest_shadow_standin(c, sun_height) * forest_shadow_handover(in.world_pos));
        }
        // Cloud shadows. The deck's shadow map is marched from sea level; this ground can stand kilometres
        // higher, so look it up where the sun ray through this point would leave sea level -- that is the
        // same ray through the deck, and the shadow lands under its cloud instead of beside it.
        {
            let sun_to = -sun_travel;
            let world = in.world_pos + frame.cam_pos.xyz;
            let shift = sun_to.xz / max(sun_to.y, 0.05) * max(world.y, 0.0);
            sun_occlusion = sun_occlusion * cloud_sun_shadow(world.xz - shift);
#ifdef WHOLE_WORLD
            // The mountains' shadows (earth_shadow.rs): the Earth ground is no shadow-map caster
            sun_occlusion = sun_occlusion * earth_terrain_lit(world);
            // EARTH-CANOPY-SHADOW: the crowns' shade on the sun's side, past where the sun's shadow map draws the real
            // trees (faded in over its last 15 %; everywhere when it has no cascades). By min(): the floor that the
            // WW-CANOPY-SHADE stand-in already shades is not darkened twice.
            let eye_depth_k1 = dot(in.world_pos, frame.shadow.cam_fwd.xyz);
            let k1_w = select(1.0, smoothstep(0.85 * map_end, map_end, eye_depth_k1), n_casc > 0);
            if (k1_w > 0.0 && earth_shadow_place.info.z > 0.5) {
                sun_occlusion = min(sun_occlusion, mix(1.0, earth_canopy_lit(world), k1_w));
            }
#endif
        }
#ifdef EARTH_LAWN
        ambient_occlusion = ambient_occlusion * earth_lawn_ao;
        sun_occlusion = sun_occlusion * earth_lawn_sun;
#endif
        sun_occlusion = sun_occlusion * egm_sun;
        // EARTH-MATERIAL-GROUND round 4, the Harz's pale floor at 20 m: the ground under the near patch's tree models
        // took the whole open sky's light (the screen-space AO cannot see crowns overhead from a low camera), so the
        // shade between the trees read as a pale, bluish lawn and the sunlit gaps as bleached litter. Under a closed
        // canopy about a third of the sky gets through.
        ambient_occlusion = ambient_occlusion * (1.0 - 0.65 * emg_canopy);
        var light = material.sun_ambient.rgb * ambient_occlusion * twilight + material.sun_diffuse.rgb * daylight * sun_occlusion;
        var glint = vec3<f32>(0.0);
        if (frame.sun_diffuse.w > 0.5 && (packed >> 3u) != 0u) {
            // The producer's material light is legacy-scaled. Match the rest
            // of the physical scene using this frame's sun and directional sky,
            // without finite-map receivers or an artificial night-time floor.
            // Slot zero keeps the producer's legacy plain-fallback tint.
            // The sky irradiance is the camera's sky; from space that is not the light reaching the
            // ground and it flattened the whole lit hemisphere. There, skylight is a small fraction of
            // the sun, so the disc darkens toward the terminator as it does in orbital photographs.
            let cam_altitude = length(frame.cam_pos.xyz - earth_centre) - 6378137.0;
            let space = smoothstep(30000.0, 100000.0, cam_altitude);
            // The frame's sun is the sun where the CAMERA is. From altitude each point of the globe
            // gets its own: the unattenuated sun (sun_diffuse.w, SubmitEarthHorizon) through the air
            // above THAT point, so the day side is white sunlight even while the origin is in night,
            // and the ground reddens toward the terminator as it does in orbital photographs.
            // Below 12 km the weight is 0 and the frame's sun is used exactly as before.
            let local_sun = material.sun_diffuse.w * earth_sun_transmittance(sun_height,
                length(in.world_pos + frame.cam_pos.xyz - earth_centre) - 6378137.0);
            let sun_light = mix(frame.sun_diffuse.rgb, local_sun, smoothstep(12000.0, 50000.0, cam_altitude));
            let sky_light = mix(sky_irradiance(n) * frame.sun_ambient.w,
                                sun_light * 0.05 * clamp(sun_height * 2.0 + 0.2, 0.0, 1.0), space);
            light = sky_light * ambient_occlusion * twilight + sun_light * daylight * sun_occlusion;
            // Sun glint off the sea, from altitude only: a wind-roughened (Beckmann m 0.2) mirror,
            // Fresnel ~0.02 at normal incidence rising toward the limb. The sea is told apart by its
            // colour (deep blue, darker than land); the imagery carries no water mask.
            let aloft = smoothstep(12000.0, 50000.0, cam_altitude);
            if (aloft > 0.0) {
                var water = smoothstep(0.02, 0.08, surface.b - max(surface.r, surface.g * 0.85))
                          * (1.0 - smoothstep(0.12, 0.3, dot(surface, vec3<f32>(0.2126, 0.7152, 0.0722))));
                if (coast_sea >= 0.0) { water = coast_sea; } // EARTH-COAST: the field knows the sea
                let view = -normalize(in.world_pos);
                let to_sun = -sun_travel;
                let h = normalize(view + to_sun);
                let ndh = max(dot(radial_up, h), 1e-3);
                let ndl = max(dot(radial_up, to_sun), 0.0);
                let ndv = max(dot(radial_up, view), 0.05);
                let t2 = (1.0 - ndh * ndh) / (ndh * ndh);
                let beckmann = exp(-t2 / 0.04) / (3.14159265 * 0.04 * ndh * ndh * ndh * ndh);
                let fresnel = 0.02 + 0.98 * pow(1.0 - max(dot(h, view), 0.0), 5.0);
                glint = local_sun * (water * aloft * beckmann * fresnel * ndl / (4.0 * ndv));
            }
        }
        // Local lights -- the head torch, flares, a vehicle's lamps -- on the near ground, as the island terrain
        // takes them (terrain.wgsl). The Earth branch had none: a diver's torch left the sea floor black.
        if ((ground_detail || earth_road) && distance < 200.0) {
            light = light + lights_contrib(in.world_pos, n, vec3<f32>(1.0), vec3<f32>(1.0), linear)
                          * (1.0 - smoothstep(150.0, 200.0, distance));
        }
        // City lights where the sun has set, seen from far off: an airliner's or orbit's view of the night
        // side. Near ground they would be a glow in the soil, so they fade in from 3 to 15 km away.
        // Scale: as an orbital night photograph is exposed, not physical. A city centre is ~3e-5 of sunlit
        // ground (VIIRS DNB ~100 nW/cm2/sr against ~3e6), and at that the night side stayed black beside
        // the stars; ~300 times it reads as the photographs do (night3 against night4, 2026-10-24).
        var night_glow = vec3<f32>(0.0);
        if (merc.x >= 0.0) {
            let dark = 1.0 - smoothstep(-0.10, 0.02, sun_height);
            let far = smoothstep(3000.0, 15000.0, distance);
            if (dark * far > 0.0) {
                night_glow = earth_night_lights(packed >> 3u, packed & 7u, bitcast<u32>(material.reflect1.z) >> 6u, merc,
                                                max(length(dwx), length(dwy)))
                           * (material.sun_diffuse.w * 1.0e-2 * dark * far);
            }
        }
        // EARTH-GROUND-POM debug view (WGR_EARTH_POM_DEBUG=1): red the march's shift (30 cm = full), green its
        // self-shadow, blue where it ran; flat-lit at this pixel's mean light, so it reads under the tonemap
        if (egm_debug) {
            let flat_l = max(dot(frame.sun_diffuse.rgb, vec3<f32>(0.2126, 0.7152, 0.0722)), 1e-3) * 0.6;
            return vec4<f32>(clamp(egm_dbg, vec3<f32>(0.0), vec3<f32>(1.0)) * vec3<f32>(1.0, 1.0, 0.35) * 0.5 * flat_l, 1.0);
        }
        // Ground and valley fog (layered fog) in front of the Earth surface; whole-world terrain used to
        // skip every fog term.
        return vec4<f32>(apply_layered_fog(surface * reflectance * light + glint + night_glow + bld_emit, in.world_pos), 1.0);
    }
#endif

    if ((material_flags(material) & MATFLAG_BOOT_RELIEF) != 0u) {
        let fade = 1.0 - smoothstep(4.0, 12.0, length(in.world_pos));
        if (fade <= 0.0) { return vec4<f32>(0.0, 0.0, 0.0, 1.0); }
        let slot = packed >> 3u;
        let samp = packed & 7u;
        let dims = vec2<f32>(textureDimensions(textures[slot], 0));
        let texel = 1.0 / max(dims, vec2<f32>(1.0));
        let rho = max(length(boot_duv_dx * dims), length(boot_duv_dy * dims));
        let lod = max(0.0, log2(max(rho, 1.0)) + frame.renscale.x);
        let centre = textureSampleLevel(textures[slot], samplers[samp], in.uv, lod);
        let height = boot_relief_height(centre);
        let determinant = boot_duv_dx.x * boot_duv_dy.y - boot_duv_dx.y * boot_duv_dy.x;
        if (abs(determinant) < 0.000000000001) { return vec4<f32>(0.0, 0.0, 0.0, 1.0); }
        let tangent = (dwx * boot_duv_dy.y - dwy * boot_duv_dx.y) / determinant;
        let bitangent = (dwy * boot_duv_dx.x - dwx * boot_duv_dy.x) / determinant;
        let n = surface_normal(in.normal, in.world_pos, dwx, dwy);
        let view = -in.world_pos / max(length(in.world_pos), 0.0001);
        let shifted = clamp(in.uv + boot_relief_parallax(view, n, tangent, bitangent, height) * fade,
                            texel * 0.5, vec2<f32>(1.0) - texel * 0.5);
        let mask = textureSampleLevel(textures[slot], samplers[samp], shifted, lod);
        let hp = boot_relief_height(textureSampleLevel(textures[slot], samplers[samp], shifted + vec2<f32>(texel.x, 0.0), lod));
        let hm = boot_relief_height(textureSampleLevel(textures[slot], samplers[samp], shifted - vec2<f32>(texel.x, 0.0), lod));
        let vp = boot_relief_height(textureSampleLevel(textures[slot], samplers[samp], shifted + vec2<f32>(0.0, texel.y), lod));
        let vm = boot_relief_height(textureSampleLevel(textures[slot], samplers[samp], shifted - vec2<f32>(0.0, texel.y), lod));
        let gradient = vec2<f32>((hp - hm) / (2.0 * texel.x), (vp - vm) / (2.0 * texel.y));
        let relieved = boot_relief_normal(n, tangent, bitangent, gradient);
        let sun = -frame.sun_dir_world.xyz;
        let light = sun / max(length(sun), 0.0001);
        let direct = max(frame.sun_diffuse.r, max(frame.sun_diffuse.g, frame.sun_diffuse.b));
        let multiplier = boot_relief_multiplier(n, relieved, light, boot_relief_height(mask),
            material.local_specular.w * min(mask.a, centre.a), fade, direct);
        let airlight = apply_fog_terrain(vec3<f32>(0.0), in.world_pos);
        return boot_relief_composite(multiplier, airlight);
    }
    // Parallax occlusion mapping, carried in the normal map's RED channel.
    //
    // R is free and it is free by MEASUREMENT, not by hope: every shipped Arma NOHQ in this
    // programme's corpus has R constant 0 (40 of 40), because the format stores X in alpha and Y in
    // green and reconstructs Z. So a stock texture yields height 0, the loop below finds no
    // displacement, and the offset is exactly zero -- this is self-gating and needs no uniform, no
    // ABI change and no extra texture binding. An enhanced texture carries height there and gets
    // relief. Both sample the SAME already-bound normal map.
    //
    // Height taps use textureSampleLevel: the march is per-pixel control flow, and implicit-mip
    // sampling inside non-uniform flow is undefined. The final base/normal samples below stay
    // implicit-mip and unconditional, so their derivatives remain valid.
    var uv = in.uv;
    // ROAD-POM (WGR_ROAD_POM): the road march's results -- its offset in the road frame (m: x along, y across) and in
    // world xz, so the procedural wear is read where the ray landed, and its own sun shadow.
    var road_pom_dq = vec2<f32>(0.0);
    var road_pom_dw = vec2<f32>(0.0);
    var road_pom_shadow = 0.0;
#ifdef ROAD_POM
    let road_pom_on = (material_flags(material) & MATFLAG_ROAD_ASPHALT) != 0u;
#else
    let road_pom_on = false;
#endif
    // NOT on alpha-tested surfaces. The parallax offset moves the uv the BASE colour is sampled
    // at, and the cutout test below runs on that sample's alpha -- so on a cutout texture the
    // shifted uv can land in a transparent region and discard the pixel, punching see-through
    // holes in vehicles and foliage. Displacing a surface whose silhouette is defined by its alpha
    // is wrong in any case: the hole would move with the view while its edge stayed put.
    // alpha_ref is the existing cutout threshold, so this costs nothing to ask.
    // RG normals spend red on normal X, never on parallax height.
    let normal_rg = (material_flags(material) & MATFLAG_NORMAL_RG) != 0u;
    // ROAD-POM: roads ARE alpha-tested (the retail edge profile in the asphalt's alpha) -- which is why their parallax
    // never ran. Their alpha is only the across-road edge fade, and the march moves the uv by centimetres, so the
    // edge moves by as much and no hole can open: the road march runs under the cutout too.
    if (material.normal_map.z > 0.5 && (alpha_ref <= 0.0 || road_pom_on) && !normal_rg) {
        // Tangent frame for the view vector, derived the same way the shading frame below is, so
        // the displacement runs along the surface's real UV directions.
        let duv_dx = dpdx(in.uv);
        let duv_dy = dpdy(in.uv);
        let n_geo = surface_normal(in.normal, in.world_pos, dwx, dwy);
        var t_raw = dwx * duv_dy.y - dwy * duv_dx.y;
        var b_raw = dwy * duv_dx.x - dwx * duv_dy.x;
        if (dot(in.tangent, in.tangent) > 1e-10 && dot(in.binormal, in.binormal) > 1e-10) {
            t_raw = in.tangent;
            b_raw = in.binormal;
        }
        let t_ortho = t_raw - n_geo * dot(n_geo, t_raw);
        if (dot(t_ortho, t_ortho) > 1e-10 && dot(b_raw, b_raw) > 1e-10) {
            let tan = normalize(t_ortho);
            var hand = 1.0;
            if (dot(cross(n_geo, tan), b_raw) < 0.0) {
                hand = -1.0;
            }
            let bit = normalize(cross(n_geo, tan)) * hand;
            // Surface -> eye. world_pos is camera-relative, so the eye is at the origin.
            let v = normalize(-in.world_pos);
            let v_ts = vec3<f32>(dot(v, tan), dot(v, bit), dot(v, n_geo));
            // Distance fade: relief is a close-up cue and the march is the expensive part, so it
            // fades out well before the texture does. Beyond the fade there is no march at all.
            let dist_fade = 1.0 - smoothstep(35.0, 60.0, length(in.world_pos));
            // Self-gating needs an explicit early-out, not just the maths working out. A FLAT R=0
            // field is not "no displacement": the march would walk the ray to the bottom of the
            // height range and apply the FULL offset, shifting the texture on every stock
            // normal-mapped surface in the game. Stock NOHQ has R exactly 0, so one tap at the
            // undisplaced uv separates "no height authored" from "height authored and dark here".
            let h_probe = textureSampleLevel(textures[normal_packed >> 3u], samplers[normal_packed & 7u], in.uv, 0.0).r;
            if (dist_fade > 0.001 && v_ts.z > select(0.15, 0.03, road_pom_on) && (h_probe > 0.004 || road_pom_on)) {
#ifdef ROAD_POM
                if (road_pom_on) {
                    // ROAD-POM: the asphalt in real depths -- the coarse aggregate (texture R) 1.5 cm, the wear layers
                    // (asphalt.wgsl asphalt_relief: crack grooves, broken edge, ravelled patches) to 3 cm -- in metres
                    // of the road frame (u x 9.1 m across, v x 6.25 m along, as asphalt_wear), then shadowed toward
                    // the sun. More steps near, fewer far; it fades out with distance and toward grazing (v_ts.z
                    // 0.3 -> 0.15) so it never stair-steps or pops at the cut-off. Height taps use the pixel's own
                    // gradients (textureSampleGrad): a level-0 tap swims at distance.
                    let dist_r = length(in.world_pos);
                    let near = 1.0 - smoothstep(3.0, 30.0, dist_r);
                    // v2 (owner: "road POM does not work"): a standing player sees the road at v.n < 0.3 beyond ~5 m and
                    // < 0.15 beyond ~11 m, so the first cut (fade 0.3 -> 0.15) only ever showed at his feet. The march
                    // now runs down to v.n 0.03; its offset is capped (dir_m: v.n clamped at 0.3), so a grazing ray
                    // cannot stair-step, and the self-shadow, which does not depend on the view, fades with distance only.
                    let dist_k = 1.0 - smoothstep(30.0, 55.0, dist_r);
                    let fade = dist_k * smoothstep(0.03, 0.1, v_ts.z);
                    // the relief's full depth (for the shadow) at every view angle; only the view offset fades at grazing
                    let amp = ROAD_POM_AGG_M * dist_k;
                    let to_uv = vec2<f32>(1.0 / 9.1, 1.0 / 6.25);
                    // tangent metres moved per metre of depth along the view ray
                    let dir_m = -v_ts.xy / max(v_ts.z, 0.3);
                    let pa0 = in.world_pos.xz + frame.cam_pos.xz;
                    let q0 = vec2<f32>(in.uv.y * 6.25, in.uv.x * 9.1);
                    let fp_r = max(length(dwx), length(dwy));
                    let pid = road_piece_id(in.piece, pa0);
                    var off_m = vec2<f32>(0.0); // (along u, along v) metres
                    var wear_h = 0.0;
#ifdef ROAD_WEAR
                    if (fade > 0.0 && dist_r < 25.0) {
                        // the wear relief: two rounds of offset mapping (its grooves are narrow; a march over them
                        // would cost a full relief evaluation per step)
                        let w0 = asphalt_relief(pa0, q0, clamp(in.uv.x, 0.0, 1.0), 9.1, fp_r, dist_r, pid) * fade;
                        let m1 = dir_m * -w0;
                        let w1 = asphalt_relief(pa0 + tan.xz * m1.x + bit.xz * m1.y, q0 + vec2<f32>(m1.y, m1.x),
                            clamp(in.uv.x + m1.x / 9.1, 0.0, 1.0), 9.1, fp_r, dist_r, pid) * fade;
                        wear_h = min(w1, 0.0);
                        off_m = dir_m * -wear_h;
                    }
#endif
                    // the aggregate: a linear march through texture R from where the wear put the ray
                    let uv_s = in.uv + off_m * to_uv;
                    let max_uv = dir_m * amp * to_uv * smoothstep(0.03, 0.1, v_ts.z);
                    let steps = clamp(mix(6.0, 20.0, near) * mix(1.4, 1.0, clamp(v_ts.z, 0.0, 1.0)), 6.0, 28.0);
                    let dstep = 1.0 / steps;
                    var cur_h = 1.0;
                    var cur_uv = uv_s;
                    var h = textureSampleGrad(textures[normal_packed >> 3u], samplers[normal_packed & 7u], cur_uv, duv_dx, duv_dy).r;
                    var i = 0.0;
                    loop {
                        if (i >= steps || h >= cur_h) { break; }
                        cur_h = cur_h - dstep;
                        cur_uv = uv_s + max_uv * (1.0 - cur_h);
                        h = textureSampleGrad(textures[normal_packed >> 3u], samplers[normal_packed & 7u], cur_uv, duv_dx, duv_dy).r;
                        i = i + 1.0;
                    }
                    let prev_uv = cur_uv - max_uv * dstep;
                    let prev_h = textureSampleGrad(textures[normal_packed >> 3u], samplers[normal_packed & 7u], prev_uv, duv_dx, duv_dy).r - (cur_h + dstep);
                    let this_h = h - cur_h;
                    let wr = this_h / max(this_h - prev_h, 1e-5);
                    uv = mix(cur_uv, prev_uv, clamp(wr, 0.0, 1.0));
                    let hit_t = mix(cur_h, cur_h + dstep, clamp(wr, 0.0, 1.0)); // texture height at the hit, 0..1
                    let dm = (uv - in.uv) / to_uv;
                    road_pom_dq = vec2<f32>(dm.y, dm.x);
                    road_pom_dw = tan.xz * dm.x + bit.xz * dm.y;
                    // the sun shadow: a short march from the hit toward the sun, back up to the road's top
                    let l = -frame.sun_dir_world.xyz;
                    let l_ts = vec3<f32>(dot(l, tan), dot(l, bit), dot(l, n_geo));
                    let depth = (1.0 - hit_t) * amp - wear_h; // metres below the top
                    if (l_ts.z > 0.02 && depth > 0.0005) {
                        let rise = max(l_ts.z, 0.08);
                        var occ = 0.0;
                        for (var k = 1; k <= 5; k++) {
                            let climb = depth * f32(k) / 5.0;
                            let sm = dm + l_ts.xy / rise * climb;
                            let ray_z = -depth + climb;
                            let st = textureSampleGrad(textures[normal_packed >> 3u], samplers[normal_packed & 7u], in.uv + sm * to_uv, duv_dx, duv_dy).r;
                            // the wear layer held at the hit's own depth: a lowered patch (ravelling) is lowered all
                            // round, so it does not shadow itself, and no relief evaluation per step (its cost)
                            let surf = (st - 1.0) * amp + wear_h;
                            occ = max(occ, clamp((surf - ray_z) / 0.002, 0.0, 1.0));
                        }
                        road_pom_shadow = occ * dist_k;
                    }
                } else {
#endif
                // Step count falls off at grazing angles rather than rising: a grazing ray needs the
                // most steps and is also where a bounded march looks worst, so this trades a little
                // accuracy there for a hard cost ceiling.
                let steps = mix(8.0, 20.0, clamp(v_ts.z, 0.0, 1.0)) ;
                let amplitude = select(0.02, ROAD_ASPHALT_POM_UV, (material_flags(material) & MATFLAG_ROAD_ASPHALT) != 0u)
                              * dist_fade;
                let max_offset = (v_ts.xy / max(v_ts.z, 0.15)) * amplitude;
                let dstep = 1.0 / steps;
                var cur_h = 1.0;
                var cur_uv = in.uv;
                var h = textureSampleLevel(textures[normal_packed >> 3u], samplers[normal_packed & 7u], cur_uv, 0.0).r;
                var i = 0.0;
                loop {
                    if (i >= steps || h >= cur_h) { break; }
                    cur_h = cur_h - dstep;
                    cur_uv = in.uv - max_offset * (1.0 - cur_h);
                    h = textureSampleLevel(textures[normal_packed >> 3u], samplers[normal_packed & 7u], cur_uv, 0.0).r;
                    i = i + 1.0;
                }
                // One linear refine between the last two steps: without it the silhouette of the
                // relief stairsteps at exactly the step count, which is more obvious than the
                // undersampling it comes from.
                let prev_uv = cur_uv + max_offset * dstep;
                let prev_h = textureSampleLevel(textures[normal_packed >> 3u], samplers[normal_packed & 7u], prev_uv, 0.0).r - (cur_h + dstep);
                let this_h = h - cur_h;
                let w = this_h / max(this_h - prev_h, 1e-5);
                uv = mix(cur_uv, prev_uv, clamp(w, 0.0, 1.0));
#ifdef ROAD_POM
                }
#endif
            }
        }
    }

#ifdef ROAD_WEAR
    // ROAD-WEAR potholes (asphalt.wgsl road_pothole_*): a parallax march through the pothole's own procedural
    // relief in the road frame (q: along = v x 6.25 m, across = u x 9.1 m, as asphalt_wear), then the asphalt is
    // read where the ray meets the pothole's floor or wall. Near roads only; a pixel outside every pothole stops
    // at one cell hash.
    var pot: Pothole;
    pot.on = 0.0;
    var pot_hit = vec3<f32>(0.0); // hit (road frame) and its depth below the road (m)
    var road_along = vec3<f32>(0.0);
    var road_across = vec3<f32>(0.0);
    var pot_n_up = vec3<f32>(0.0);
    let road_flag = (material_flags(material) & MATFLAG_ROAD_ASPHALT) != 0u;
    if (road_flag) {
        let det = boot_duv_dx.x * boot_duv_dy.y - boot_duv_dx.y * boot_duv_dy.x;
        // dP/du and dP/dv from the screen derivatives: dwx = T dudx + B dvdx, dwy = T dudy + B dvdy
        let t_raw = (dwx * boot_duv_dy.y - dwy * boot_duv_dx.y) * sign(det);
        let b_raw = (dwy * boot_duv_dx.x - dwx * boot_duv_dy.x) * sign(det);
        if (abs(det) > 0.0 && dot(t_raw, t_raw) > 1e-20 && dot(b_raw, b_raw) > 1e-20) {
            road_across = normalize(t_raw);
            road_along = normalize(b_raw);
        }
        if (length(in.world_pos) < 45.0 && dot(road_along, road_along) > 0.5) {
            let q0 = vec2<f32>(in.uv.y * 6.25, in.uv.x * 9.1);
            let pa0 = in.world_pos.xz + frame.cam_pos.xz;
            pot = road_pothole_at(q0, pa0, 9.1, asp_cell_edge_id(pa0 / 48.0, 101u).y, road_piece_id(in.piece, pa0));
            if (pot.on > 0.5 && length((q0 - pot.centre) / pot.radius) < 1.7) {
                let v = normalize(-in.world_pos);
                // the road's up, facing the eye (a road's authored normals may point either way)
                let n_s = surface_normal(in.normal, in.world_pos, dwx, dwy);
                let n_g = select(-n_s, n_s, dot(n_s, v) >= 0.0);
                let v_r = vec3<f32>(dot(v, road_along), dot(v, road_across), dot(v, n_g));
                if (v_r.z > 0.05) {
                    pot_n_up = n_g;
                    pot_hit = road_pothole_march(q0, v_r, pot);
                    let dq = pot_hit.xy - q0;
                    uv = uv + vec2<f32>(dq.y / 9.1, dq.x / 6.25);
                }
            }
        }
    }
#endif
    // REN-TEMP-001D: material samples take the render-scale mip bias (0 at native scale).
    var base = textureSampleBias(textures[packed >> 3u], samplers[packed & 7u], uv, frame.renscale.x);
    // GLASS-DARK-OVERLAY: how much of this MAT-051 glass texel really is glass, read off the
    // texture's own colour before anything tints it (see GLASS_DARK_OVERLAY_LO). 1 for every draw
    // that is not MATFLAG_GLASS, and for every glass texel lighter than ~15/255.
    var glass_tint_w = 1.0;
#ifndef GLASS_DARK_OVERLAY_OFF
    if ((material_flags(material) & MATFLAG_GLASS) != 0u) {
        glass_tint_w = smoothstep(GLASS_DARK_OVERLAY_LO, GLASS_DARK_OVERLAY_HI,
                                  max(base.r, max(base.g, base.b)));
    }
#endif
    // Uniform derivatives before cutout discard. RGB only: depth, alpha,
    // shadow coverage and the prepass retain their authored values.
    base = vec4<f32>(uniform_cloth_color(base.rgb, material.local_specular.w, in.uv, uniform_uv_footprint), base.a);
    // Mud caked on vehicles (MudCoat.hpp): replaces the paint where it covers it.
    let vehicle_h = vehicle_mud_height(in.world_pos + frame.cam_pos.xyz, material.sun_diffuse.w, material.light_diffuse.w);
    let vehicle_mud = vehicle_mud_cover(material.light_ambient.w, vehicle_h, in.uv, in.normal, uniform_uv_footprint);
    // VBS1R-RUTS: dust first, mud over it.
    let vehicle_dust = vehicle_dust_cover(material.light_ambient.w, vehicle_h, in.uv, in.normal, uniform_uv_footprint);
    base = vec4<f32>(mix(base.rgb, vehicle_dust_albedo(in.uv), vehicle_dust), base.a);
    base = vec4<f32>(mix(base.rgb, vehicle_mud_albedo(in.uv, vehicle_mud.y), vehicle_mud.x), base.a);
    // ROAD-ASPHALT2: the stock asphalt road's wear -- wheel paths, oil strip, cracks, repairs, verge soil and the
    // large-scale tone -- in world metres and in the road's own frame (asphalt.wgsl): along = v x the tile's 6.25 m,
    // across = u x its 9.1 m (materials.json road_asphalt), straight from the UV, so nothing here depends on screen
    // derivatives. Colour and gloss only; the relief is the texture's (parallax through its R height).
    var asphalt_spec = 1.0;
    var road_grad = vec3<f32>(0.0); // ROAD-WEAR: world gradient of the crack / pothole relief, for the normal
    var road_rut = 0.0;
    var road_metal = 0.0;
    var road_wet = 0.0;              // RAIN-WET: the road's wetness after shelter (0 with the switch off)
    if ((material_flags(material) & MATFLAG_ROAD_ASPHALT) != 0u) {
        // ROAD-POM: read where the parallax ray landed (zero offsets without it)
        let pa = in.world_pos.xz + frame.cam_pos.xz + road_pom_dw;
        let q_a = vec2<f32>(in.uv.y * 6.25, in.uv.x * 9.1) + road_pom_dq;
        let aw = asphalt_wear(pa, q_a, clamp(in.uv.x + road_pom_dq.y / 9.1, 0.0, 1.0), 9.1, max(length(dwx), length(dwy)), length(in.world_pos),
            road_piece_id(in.piece, pa));
        let lin_a = srgb_to_linear(base.rgb);
        var road_lin = mix(lin_a * aw.tint, aw.soil, aw.dirt);
        asphalt_spec = clamp(1.0 - aw.rough * 2.5, 0.2, 1.6);
#ifdef ROAD_WEAR
        road_grad = vec3<f32>(aw.grad.x, 0.0, aw.grad.y);
        road_rut = aw.rut;
        road_metal = aw.metal;
        asphalt_spec = mix(asphalt_spec, 1.6, aw.metal);
        if (pot_hit.z > 0.0005) {
            // inside a pothole: the broken binder and loose gravel of its floor, darker the deeper it lies
            let pg = road_pothole_grad(pot_hit.xy, pot, max(length(dwx), length(dwy)));
            road_grad = road_along * pg.x + road_across * pg.y;
            let deep = clamp(pot_hit.z / max(pot.depth, 1e-4), 0.0, 1.0);
            let gravel = vec3<f32>(0.11, 0.1, 0.085) * mix(0.7, 1.3, asp_noise(pot_hit.xy * 40.0, 142u));
            road_lin = mix(lin_a * 0.85, gravel, smoothstep(0.2, 0.7, deep) * 0.7) * mix(1.0, 0.6, deep);
            asphalt_spec = mix(asphalt_spec, 0.3, deep);
            // its own wall shades the floor from the sun (the sky light stays): a march toward the sun
            let sun_w = normalize(-frame.sun_dir_world.xyz);
            let sun_r = vec3<f32>(dot(sun_w, road_along), dot(sun_w, road_across), dot(sun_w, pot_n_up));
            road_lin *= 1.0 - 0.55 * road_pothole_shadow(pot_hit, sun_r, pot);
        } else if (pot.on > 0.5) {
            // the broken lip round it: binder knocked off, the paler aggregate and grit showing
            let pr = road_pothole_r(q_a, pot);
            let lip = (1.0 - smoothstep(1.0, 1.18, pr)) * step(0.98, pr)
                * smoothstep(0.3, 0.6, asp_noise(q_a * 30.0, 145u));
            road_lin = mix(road_lin, lin_a * 1.18, lip * 0.7);
        }
#endif
#ifdef RAIN_WET_SURFACES
        // RAIN-WET: asphalt is porous -- it darkens as it soaks (rain_wet_darkening) and turns glossy; the film,
        // the puddles in its ruts and potholes and their ripples are laid after shading.
        if (frame.ground_weather.x > 0.0 && linear > 0.5) {
            road_wet = clamp(frame.ground_weather.x, 0.0, 1.0)
                * rain_wet_reach(in.world_pos + frame.cam_pos.xyz + vec3<f32>(0.0, 0.2, 0.0));
            road_lin *= rain_wet_darkening(mix(0.65, 0.2, road_metal), road_wet);
            asphalt_spec = mix(asphalt_spec, 1.6, road_wet);
        }
#endif
        base = vec4<f32>(asp_lin_to_srgb(road_lin), base.a);
    }
    if ((material_flags(material) & 32u) != 0u && linear > 0.5) {
        let dims = vec2<f32>(textureDimensions(monitor_scene));
        let screen_uv = in.clip.xy / dims;
        let scene = textureSampleLevel(monitor_scene, terrain_shadow_samp, screen_uv, 0.0).rgb;
        let luminance = dot(scene, vec3<f32>(0.2126, 0.7152, 0.0722));
        // Texture alpha defines the authored display aperture, including its black rim.
        let aperture = 1.0 - smoothstep(0.90, 1.0, base.a);
        let footprint = max(fwidth(uv.y) * 256.0, 0.0);
        let lines = 1.0 - 0.10 * (0.5 + 0.5 * cos(uv.y * 256.0 * 6.2831853))
            * (1.0 - smoothstep(0.5, 1.5, footprint));
        let phosphor = vec3<f32>(0.30, 0.85, 0.48);
        let signal = (luminance * 0.85 + 0.008) * lines;
        return vec4<f32>(phosphor * signal * aperture, 1.0);
    }
    let normal_sample = textureSampleBias(textures[normal_packed >> 3u], samplers[normal_packed & 7u], uv, frame.renscale.x);
    var normal_ts_xy = vec2<f32>(select(normal_sample.a, normal_sample.r, normal_rg), normal_sample.g) * 2.0 - vec2<f32>(1.0);
    if ((material_flags(material) & MATFLAG_INVERT_NORMAL_Y) != 0u) {
        normal_ts_xy.y = -normal_ts_xy.y;
    }
    let normal_ts = vec3<f32>(normal_ts_xy, sqrt(max(0.0, 1.0 - dot(normal_ts_xy, normal_ts_xy))));
    // Cutout: A2C emits a sharpened coverage alpha (edge dithered across MSAA samples);
    // otherwise the classic hard discard. a2c is a compile-time override, so exactly one
    // path is compiled and control flow stays uniform for the derivatives above/below.
    // Cutout alpha with the mip-coverage lift (the sampled alpha stays what it was for the
    // shading below). alpha_ref is a pipeline constant, so this folds away on opaque draws.
    var base_alpha = base.a;
#ifdef ROAD_POM
    // ROAD-POM: the road's cutout keeps its UNSHIFTED alpha -- the depth prepass tests the authored uv, and a pixel
    // the colour pass discards at the parallax-shifted uv stays the clear colour (black holes in the road).
    if (road_pom_on) {
        base_alpha = textureSampleGrad(textures[packed >> 3u], samplers[packed & 7u], in.uv, boot_duv_dx, boot_duv_dy).a;
    }
#endif
    var cut_a = base_alpha;
    if (alpha_ref > 0.0) {
        let dims0 = vec2<f32>(textureDimensions(textures[packed >> 3u]));
        cut_a = mip_alpha_boost(base_alpha, in.uv, dims0, cutout_mip_alpha);
    }
    var out_a = base_alpha;
    if (a2c > 0.5) {
        // OPAQUE sections take full coverage and must not reach the coverage sharpener at all.
        // With alpha_to_coverage_enabled the fragment's alpha IS its sample mask, so any value
        // below 1 punches holes in solid geometry. An opaque section has alpha_ref 0, and
        // a2c_coverage(a, 0) is clamp(a / fwidth(a) + 0.5, 0, 1) -- which is 1 for a texture
        // whose alpha really is 1 everywhere, but is NOT 1 for the many legacy textures that
        // carry a non-coverage alpha channel.
        //
        // gpu_driven.wgsl -- this shader's retained twin, same inputs, same intent -- has the
        // identical guard. The two draw the same sections depending only on whether a model
        // registered for GPU-driven rendering, so any divergence between them is a bug by
        // construction: the same geometry would render differently for a reason that has
        // nothing to do with how it should look.
        if (alpha_ref > 0.0) {
            out_a = a2c_coverage(cut_a, alpha_ref);
            if (out_a <= 0.0) {
                discard;
            }
        } else {
            out_a = 1.0;
        }
    } else if (cut_a < alpha_ref) {
        discard;
    }
    // WGR_ALPHA_KILL_DOOR=1 -- force every blended fragment fully opaque. One question only:
    // is a translucent-looking surface translucent because of its ALPHA, or because of the
    // order it is drawn in? Those need opposite fixes and a screenshot cannot tell them apart.
    // Written for the Malden town sign, whose plate texture measures 89% fully opaque and still
    // shows the houses behind it.
    if (alpha_kill_door > 0.5) {
        // Solid red at alpha 1, not just alpha 1. Forcing the alpha alone cannot tell three
        // cases apart, and on the Malden sign that ambiguity cost a wrong conclusion: nothing
        // changed, and "the alpha is not the cause" and "the probe never reached this draw"
        // look identical. With a colour: red and opaque = the probe reached it and the blend is
        // over, so the fault is upstream of alpha. Red and still see-through = it reached it and
        // the blend is NOT over. Unchanged = it never reached this draw at all.
        return vec4<f32>(1.0, 0.0, 0.0, 1.0);
    }
    if (is_shadow > 0.5) {
        // An alpha shadow changes the receiver behind the intervening air.
        // Compositing black after surface fog also blackened that air, exposing
        // rectangular projected-shadow meshes on distant roads. Transport black
        // through the same medium so its in-scattering survives the overlay.
        var shadow_rgb = vec3<f32>(0.0);
        if (frame.params.fog_enabled >= 1.5) {
            shadow_rgb = apply_fog(shadow_rgb, in.world_pos);
        } else if (frame.params.fog_enabled > 0.5) {
            let air = select(frame.fog_color.rgb, srgb_to_linear(frame.fog_color.rgb), linear > 0.5);
            shadow_rgb = air * (1.0 - in.fog);
        }
        return vec4<f32>(shadow_rgb, frame.params.shadow_strength * base.a);
    }
    // Material debug is global for the Dev Tools path. Keep the old per-draw lane as a fallback
    // for the explicit WGR_MATERIAL_DEBUG_RVMAT selector, so capture fixtures and the live panel
    // share one set of view IDs without changing the WgrDraw3D ABI.
    let global_material_view = matdbg_view();
    let material_view = select(u32(material.normal_map.y + 0.5), global_material_view,
                               global_material_view != MATDBG_VIEW_FULL);
    // The material colours are already sun-FOLDED on the CPU (mat_sun_* = raw × sun); hand
    // them to the shared shading straight. The GPU-driven path folds raw × frame-sun instead,
    // then calls the same shade(). srgb-decode of albedo + terms happens inside shade().
    var m: ShadeMaterial;
    // The same filtered source mask drives absorption and the rough wet layer.
    // Never infer wetness from rainfall, owner type or albedo colour here.
    m.wet_cloth = uniform_cloth_wetness(material.local_specular.w, in.uv, uniform_uv_footprint);
    m.native_cavity = 1.0;
    m.native_ao = 1.0;
    m.foliage_trans = 1.0;
    m.leaf_transmission = 0.0;
    m.relief_sun_shadow = road_pom_shadow; // ROAD-POM: the asphalt's own relief hides the sun (0 elsewhere)
#ifdef NATIVE_LEAF_CAVITY
    if ((material_flags(material) & 1024u) != 0u && material.normal_map.z > 0.5) {
        m.native_cavity = clamp(normal_sample.a, 0.0, 1.0);
    }
#endif
    m.emissive = material.emissive.rgb;
    if (emissive_night < 1.0 && (material_flags(material) & MATFLAG_NIGHT_EMITTER) == 0u) {
        // At EVERY hour, not only at night. The first cut faded this in with the sun-only
        // daylight factor, and the owner's 05:25 Takistan shots showed why that is not enough:
        // at dawn the ramp is already up while the real light is at its weakest, so the dead
        // trees went white and the bushes lit up exactly when they should be darkest. Legacy
        // compensation emissive is not radiance at noon either -- it is merely invisible under
        // full sun. Fixtures (MATFLAG_NIGHT_EMITTER) are the only exemption.
        m.emissive = m.emissive * clamp(emissive_night, 0.0, 1.0);
    }
    let lamp_flags = material_flags(material) & (MATFLAG_SHINING_GLOW | MATFLAG_LIGHT_GLOW_UNDERGROUND);
    if (lamp_flags != 0u) {
        // Exactly today's emissive where cave_daylight = 1 (everything above the ground).
        let lamp_under = 1.0 - cave_daylight(in.world_pos + frame.cam_pos.xyz);
        let lamp_raw = material.emissive.rgb;
        let lamp_peak = max(lamp_raw.r, max(lamp_raw.g, lamp_raw.b));
        if (lamp_under > 0.0 && lamp_peak > 1e-5) {
            // Same colour, peak lifted to the lamp-glass level (never dimmed below the authored value).
            let lamp_glow = lamp_raw * max(LAMP_GLASS_PEAK / lamp_peak, 1.0);
            m.emissive = mix(m.emissive, lamp_glow, lamp_under);
        }
    }
    m.sun_ambient = material.sun_ambient.rgb;
    m.sun_diffuse = material.sun_diffuse.rgb;
    m.light_diffuse = material.light_diffuse.rgb;
    m.light_ambient = material.light_ambient.rgb;
    m.specular = material.specular.rgb;
    m.local_specular = material.local_specular.rgb;
    m.spec_power = material.specular.w;
    // The per-draw path carries no specular map: this is the ~7 sections a frame that reach
    // DrawSectionTL, not the retained set. 1.0 leaves the flat constant exactly as before.
    m.spec_mask = 1.0;
    // REFLECT-001: zero unless WGR_REFLECT / WGR_REFLECT_DEBUG classified this section.
    m.refl_a = material.reflect0;
    m.refl_b = material.reflect1;
    let refl_lanes = reflect_lanes_with_specmap(material.reflect0, material.reflect1, uv, boot_duv_dx,
                                                 boot_duv_dy);
    m.refl_a = refl_lanes.a;
    m.refl_b = refl_lanes.b;
    // WGR_WINDOW_GLASS: a building section is glass only where its texture is translucent (the
    // pane), never where it is opaque (wall, frame, sill). Those texels go back to unclassified
    // and shade exactly as with the switch off.
    let glass_w = select(0.0, building_glass_weight(base.a), u32(m.refl_b.x + 0.5) == BUILDING_GLASS_CLASS);
    if (u32(m.refl_b.x + 0.5) == BUILDING_GLASS_CLASS && glass_w <= 0.0) {
        m.refl_a = vec4<f32>(0.0);
        m.refl_b = vec4<f32>(0.0);
    }
    // A broken pane: its glass texels are gone (the frame, the wall and the room behind stay).
    if (glass_w > 0.5 && building_glass_broken(in.world_pos + frame.cam_pos.xyz)) {
        discard;
    }
    // REFLECT TJS: the specular-AA widening goes into the material, so the sun, the lamps, the
    // environment and the screen-space march all see the same lobe; the other two flags tell
    // shade() (shading.wgsl) what to do with it.
    if (m.refl_b.x > 0.5 && reflect_tjs(REFLECT_TJS_SPEC_AA)) {
        let aa = reflect_spec_aa_kernel(refl_dn_x, refl_dn_y);
        m.refl_a.x = reflect_widen_roughness(m.refl_a.x, aa);
        m.refl_b.y = reflect_widen_roughness(m.refl_b.y, aa);
    }
    m.refl_c = vec4<f32>(select(0.0, 1.0, reflect_tjs(REFLECT_TJS_MULTISCATTER)),
                         select(0.0, 1.0, reflect_tjs(REFLECT_TJS_COAT_REFRACTED)),
                         select(0.0, 1.0, reflect_tjs(REFLECT_TJS_DFG_FIT)), 0.0);
    // Caked mud is matte where it has dried and only dully glossy where wet.
    m.spec_mask = (1.0 - vehicle_mud.x * (0.9 - 0.4 * vehicle_mud.y)) * (1.0 - 0.7 * vehicle_dust) * asphalt_spec;
    // Without WGR_DRAW3D_SPECULAR_MAP the direct path has no SMDI binding: the debug view shows the constant
    // specular lane and its normalized power, with blue = 0 to make the absence of a texel map explicit.
    var specular_debug = vec3<f32>(
        clamp(max(material.specular.r, max(material.specular.g, material.specular.b)), 0.0, 1.0),
        clamp(material.specular.w / 128.0, 0.0, 1.0), 0.0);
    // MAT-LEGACY-RVMAT-SKINNED: the per-texel specular level (SMDI G) of an addon RVMAT, on the animated / skinned
    // per-draw path (a mech body worn by a soldier proxy) -- the twin of the retained path's specular_slot. The slot
    // rides in reflect1.z; an unclassified section gives z back as 0 so nothing downstream reads it as a source.
    if ((material_flags(material) & MATFLAG_SPECULAR_MAP) != 0u) {
        let smdi_packed = bitcast<u32>(material.reflect1.z);
        let smdi_slot = smdi_packed >> 6u;
        if (m.refl_b.x <= 0.5) {
            m.refl_b.z = 0.0;
        }
        if (smdi_slot != 0u && !matdbg_flag(MATDBG_DISABLE_SPECULAR)) {
            // Explicit gradients: per-draw (non-uniform) control flow, as reflect_lanes_with_specmap.
            let smdi = textureSampleGrad(textures[smdi_slot], samplers[(smdi_packed >> 3u) & 7u], uv, boot_duv_dx,
                                         boot_duv_dy);
            m.spec_mask = m.spec_mask * smdi.g;
            specular_debug = vec3<f32>(smdi.g, smdi.b, 1.0);
        }
    }
    // Stage 2 MapType gate: foliage lighting (leaf SSS + canopy AO) applies only to real
    // VEGETATION cutouts, so roads / characters / fences don't pick up the leaf look. The object's
    // MapType is published per draw in the free .w of the sun-ambient material lane (only .rgb is
    // read for shading) — set from GCurrentIsVegetation in EngineWgpu::DrawSectionTL. The
    // alpha-test discard above stays keyed on alpha_ref (every cutout still discards).
    let veg_cutout = material.sun_ambient.w > 0.5 &&
        (alpha_ref > 0.0 || (material_flags(material) & MATFLAG_GROVE_LEAF) != 0u);
    // GROVE-LOOK2: the Grove leaf light (shade() grove_light 1), as gpu_driven.wgsl.
    if (veg_cutout && (material_flags(material) & MATFLAG_GROVE_LEAF) != 0u) {
        m.grove_light = 1.0;
    }
    // The mesh has no authored tangent stream in this production path. Recover a
    // tangent frame from the actual interpolated UV0/world-position derivatives;
    // this is deterministic and lets Stage1 use its declared `tex` source without
    // fabricating tangent handedness in the canonical model representation.
    let geometric_normal = surface_normal(in.normal, in.world_pos, dwx, dwy);
    var shading_normal = geometric_normal;
    if (material.normal_map.z > 0.5) {
        let authored_frame = dot(in.tangent, in.tangent) > 1e-10 && dot(in.binormal, in.binormal) > 1e-10;
        let duv_dx = dpdx(in.uv);
        let duv_dy = dpdy(in.uv);
        // Scale-invariant cotangent frame; see the matching block in gpu_driven.wgsl.
        // The previous form multiplied the world-space and UV footprints together and
        // tested the result against an absolute epsilon, so the frame was rejected --
        // and the normal map silently dropped -- once a surface came close enough that
        // both footprints were small. Crossing with the geometric normal first also
        // makes the frame perpendicular to it by construction, which is what the
        // orthonormalisation step used to be for.
        var tangent_raw = cross(dwy, geometric_normal) * duv_dx.x + cross(geometric_normal, dwx) * duv_dy.x;
        var bitangent_raw = cross(dwy, geometric_normal) * duv_dx.y + cross(geometric_normal, dwx) * duv_dy.y;
        if (authored_frame) {
            // An authored frame is already the right shape; only make it perpendicular.
            let tangent_ortho = in.tangent - geometric_normal * dot(geometric_normal, in.tangent);
            tangent_raw = tangent_ortho;
            bitangent_raw = cross(geometric_normal, tangent_ortho) *
                            select(-1.0, 1.0, dot(cross(geometric_normal, tangent_ortho), in.binormal) >= 0.0);
        }
        let frame_scale2 = max(dot(tangent_raw, tangent_raw), dot(bitangent_raw, bitangent_raw));
        if (frame_scale2 > 0.0) {
            let inv_scale = inverseSqrt(frame_scale2);
            let tangent = tangent_raw * inv_scale;
            let bitangent = bitangent_raw * inv_scale;
            shading_normal = normalize(tangent * normal_ts.x + bitangent * normal_ts.y + geometric_normal * normal_ts.z);
        }
    }
#ifdef ROAD_WEAR
    // ROAD-WEAR: the crack grooves' and the pothole's relief tilt the normal: n - grad h, in the surface's plane.
    if (dot(road_grad, road_grad) > 0.0) {
        let gt = road_grad - geometric_normal * dot(geometric_normal, road_grad);
        // tilt against the side of the surface that faces the eye
        let up_side = select(-1.0, 1.0, dot(geometric_normal, -in.world_pos) >= 0.0);
        shading_normal = normalize(shading_normal - gt * up_side);
    }
#endif
    // DZ-005 -- reflective (CalmWater) draws OVERRIDE the tangent-space result with a
    // world-space sample of the same normal map; see water_ripple_normal. Kept in step with
    // gpu_driven.wgsl's copy on purpose: DayZ water reaches the retained path in practice, but
    // the two paths must not disagree about what a water surface looks like.
    // RFG-164: a reflective GLASS pane (native Enfusion window glass) is a flat mirror, not water:
    // it takes no ripple.
    if ((material_flags(material) & MATFLAG_REFLECTIVE) != 0u && frame.wateranim.y > 0.0
        && (material_flags(material) & MATFLAG_GLASS) == 0u
        && !matdbg_flag(MATDBG_DISABLE_FRESNEL_ENV)) {
        let t = frame.wateranim.x;
        shading_normal = water_ripple_normal(
            normal_packed >> 3u, geometric_normal, in.world_pos, dwx, dwy,
            water_drift(WATER_DRIFT_DIR_A, WATER_DRIFT_SPEED_A, WATER_RIPPLE_PERIOD_A, t),
            water_drift(WATER_DRIFT_DIR_B, WATER_DRIFT_SPEED_B, WATER_RIPPLE_PERIOD_B, t),
            frame.wateranim.y);
    }
    // REFLECT-001 phase B debug views (WGR_REFLECT_DEBUG on the CPU side writes reflect1.w).
    // Zero for every draw unless that switch is set, so this branch never changes a normal frame.
    let reflect_view = u32(material.reflect1.w + 0.5);
    if (reflect_view == 6u) {
        // D.1: the specular map as the reflection reads it -- red = level (G), green = gloss
        // (B), blue = a map is bound. Black = classified section without a map (CWA, OFP).
        return vec4<f32>(refl_lanes.specmap, 1.0);
    }
    // View 7 (phase E, screen-space reflection) is drawn in the reflection block below.
    if (reflect_view != 0u && reflect_view != 7u) {
        return vec4<f32>(reflect_debug_color(m.refl_a, m.refl_b, reflect_view), 1.0);
    }
    // Debug views are before shared lighting, fog and environment reflection. That keeps the
    // outputs useful for isolating source/material mistakes instead of mixing them with exposure.
    if (material_view == MATDBG_VIEW_BASE_COLOR) {
        // Same contract as the retained path: what shade() consumes.
        var base_dbg = base.rgb;
        if (linear > 0.5) {
            base_dbg = srgb_to_linear(base_dbg);
        }
        return vec4<f32>(base_dbg, out_a);
    }
    if (material_view == MATDBG_VIEW_NORMAL) {
        return vec4<f32>(normal_ts * 0.5 + vec3<f32>(0.5), out_a);
    }
    if (material_view == MATDBG_VIEW_AMBIENT_SHADOW) {
        return vec4<f32>(vec3<f32>(gtao_ao(in.clip.xy)), out_a);
    }
    if (material_view == MATDBG_VIEW_SPECULAR_GLOSS) {
        return vec4<f32>(specular_debug, 1.0);
    }
    if (material_view == MATDBG_VIEW_UV) {
        let uv0 = fract(in.uv);
        return vec4<f32>(uv0.x, uv0.y, 0.0, out_a);
    }
    if (material_view == MATDBG_VIEW_LIGHTING) {
        base = vec4<f32>(1.0, 1.0, 1.0, base.a);
    }
#ifdef RAIN_WET_SURFACES
    // RAIN-WET: a wet object -- vehicles, houses, walls, trunks: porous surfaces darken as they soak, every surface
    // gains the water film's gloss, tops more than walls and undersides hardly (rain_wet.wgsl). Glass takes
    // drops instead (below); people keep their own cloth wetness (local_specular.w); roads are done above.
    var obj_film = 0.0;
    // glass: the classified panes (MAT-051 MATFLAG_GLASS, WGR_WINDOW_GLASS building glass) and, for the drops, any
    // other alpha-blended pane that is partly see-through at this texel (OFP vehicle glass often misses MAT-051's
    // histogram) -- not the ground, roads, foliage, lamps, nor a camera-facing billboard (a particle)
    let blended_pane = translucent > 0.5 && base.a > 0.02 && base.a < 0.92 && !ground_surface && !veg_cutout
        && (material_flags(material) & (MATFLAG_ROAD_ASPHALT | MATFLAG_SHINING_GLOW | MATFLAG_NIGHT_EMITTER)) == 0u
        && material.sun_ambient.w <= 0.5
        && abs(dot(geometric_normal, normalize(-in.world_pos))) < 0.995;
    let wet_glass = (material_flags(material) & MATFLAG_GLASS) != 0u || glass_w > 0.5 || blended_pane;
    if (frame.ground_weather.x > 0.0 && linear > 0.5 && !veg_cutout && !ground_surface && !wet_glass
        && (material_flags(material) & (MATFLAG_COCKPIT | MATFLAG_ROAD_ASPHALT)) == 0u
        && material.local_specular.w == 0.0 && material_view != MATDBG_VIEW_LIGHTING) {
        let obj_wet = clamp(frame.ground_weather.x, 0.0, 1.0) * rain_wet_exposure(geometric_normal)
            * rain_wet_reach(in.world_pos + frame.cam_pos.xyz + geometric_normal * 0.25);
        if (obj_wet > 0.0) {
            let por = rain_wet_porosity(material.specular.w,
                max(material.specular.r, max(material.specular.g, material.specular.b)));
            base = vec4<f32>(base.rgb * pow(rain_wet_darkening(por, obj_wet), 1.0 / 2.2), base.a);
            obj_film = rain_wet_film(por, obj_wet);
            m.spec_power = mix(m.spec_power, max(m.spec_power, 150.0), obj_film);
            m.specular = mix(m.specular, max(m.specular, m.sun_diffuse * 0.5), obj_film);
            m.spec_mask = mix(m.spec_mask, max(m.spec_mask, 1.0), obj_film);
        }
    }
    if (road_wet > 0.0) {
        m.spec_power = mix(m.spec_power, max(m.spec_power, 120.0), road_wet);
        m.specular = mix(m.specular, max(m.specular, m.sun_diffuse * 0.45), road_wet);
    }
#endif
#ifdef ROAD_GGX
    // ROAD-GGX (WGR_ROAD_GGX, owner: "matteness that depends on the sun, like Reforger's ground"): the asphalt's sun
    // highlight from its own roughness instead of the retail material's fixed Blinn colour -- the aggregate matte
    // (~0.7), the polished wheel paths and bleeding glossier, standing water near mirror (asphalt_spec carries all of
    // it: asphalt_wear's rough, the potholes, the rain film). The lobe is GGX's Blinn equivalent (power = 2/a^2 - 2,
    // a = r^2) with its normalisation (n + 8) / 8, Schlick Fresnel (F0 0.04) and N.L folded into m.specular, so the
    // legacy term in shade() becomes the physical one: a broad dull sheen toward the sun, a glint at low sun.
    if ((material_flags(material) & MATFLAG_ROAD_ASPHALT) != 0u && linear > 0.5) {
        let r = clamp(0.68 - (asphalt_spec - 1.0) * 0.48, 0.08, 0.95);
        let a2 = max(r * r * r * r, 1e-4);
        let pw = min(2.0 / a2 - 2.0, 4000.0);
        let lv = -frame.sun_dir_world.xyz;
        let vv = normalize(-in.world_pos);
        let hv = normalize(lv + vv);
        let fres = 0.04 + 0.96 * pow(1.0 - clamp(dot(vv, hv), 0.0, 1.0), 5.0);
        let ndl = clamp(dot(shading_normal, lv), 0.0, 1.0);
        let sun_lin = srgb_to_linear(m.sun_diffuse);
        m.specular = asp_lin_to_srgb(sun_lin * fres * (pw + 8.0) / 8.0 * ndl);
        m.spec_power = pw;
        m.spec_mask = 1.0;
    }
#endif
    var rgb = shade(
        // `geometric_normal` rides along beside the shading normal so the directional sky
        // ambient can recover how far the normal map turned this pixel; see shade()'s
        // `geo_normal` parameter.
        base.rgb, m, shading_normal, geometric_normal, in.world_pos, in.fog, dwx, dwy, linear,
        // The per-draw path has no retained model id, so no baked volume applies.
        1.0, vec3<f32>(0.0), foliage_shadow_ao,
        // shade()'s `is_translucent` damps the sky-dome ambient to 0.2 so a canopy pane
        // reads as GLAZING rather than a lit diffuse dome. `translucent` alone cannot carry
        // that: it is a PIPELINE override (line 242) meaning "this draw went through the
        // alpha-blend pipeline", and shading.wgsl's own note at the damp site says so --
        // "`is_translucent` means 'this draw is alpha-blended', not 'this is glass'".
        //
        // MEASURED (PoseidonTools model inspect --classify, O.pbo road/): every original
        // OFP/CWA road surface is such a draw. asf_new.paa / sil_new.paa / ces_hned.paa all
        // classify BLEND, so asf/sil/ces/kos/kr_new_* -- the whole Everon/Malden/Kolgujev
        // road set -- lost 80% of its sky ambient as if it were a cockpit window. It is not
        // remotely glass by the engine's own measured discriminator: MAT-051 demands
        // pctClear < 5, pctPartial > 80, aMean < 128 (EngineWgpu.cpp:4956), and asf_new.paa
        // reports pctClear 11.5, pctPartial 10.4, aMean 212 -- an opaque asphalt strip with
        // a soft alpha edge, i.e. a road DECAL.
        //
        // So key the damp on the flag that already answers "is this glass" -- the same
        // MAT-051 classification that grants the sheen -- instead of on the blend pipeline.
        // Narrowing only: a draw that gets MATFLAG_GLASS is by construction one that also
        // set `translucent`, so every genuine glass pane keeps exactly the shading it had.
        // The retained path already passes `false` here (gpu_driven.wgsl:933), so this also
        // removes a standing disagreement between the two paths about the same surface.
        // `translucent` is kept in the conjunction rather than dropped: an override the
        // module no longer references can be eliminated before pipeline creation, and the
        // constant mod.rs supplies for it (gfx3d/mod.rs:4517) then has no target.
        veg_cutout, translucent > 0.5 && (material_flags(material) & MATFLAG_GLASS) != 0u, veg_cutout,
        material.sun_ambient.w > 0.5,
        (material_flags(material) & MATFLAG_COCKPIT) != 0u, in.clip.xy,
        !(veg_cutout && foliage_screen_ao < 0.5) &&
            !(translucent > 0.5 && (material_flags(material) & MATFLAG_BLEND_SECTION) != 0u &&
              blend_section_screen_ao < 0.5),
        direct_snow_receiver(in), 0.0,
        direct_tree_snow_cover(in),
        ground_surface,
        select(0.0, snow_depth(in.world_pos.xz + frame.cam_pos.xz), ground_surface),
        vec2<f32>(far_crown_shadow_budget, far_crown_shadow_tent),
        // A man or vehicle in an explosion crater stands in an open bowl, not a cave.
        min(crater_height_offset(in.world_pos.xz + frame.cam_pos.xz), 0.0),
    );
    if (material.local_specular.w == -1.0) {
        // Only exact authored animated stock muzzle sections receive this value.
        // Evaluate shade uniformly first: its texture derivatives stay valid.
        // The flame itself is radiance, not diffuse geometry receiving sun/SH.
        rgb = stock_muzzle_flash_radiance(base.rgb, linear);
        // The flash draws ADDITIVELY (EngineWgpu): the air between it and the camera
        // is already in the destination, so fog may only attenuate the emission.
        // fog(rgb) - fog(0) is exactly rgb * transmittance for either fog model.
        if (frame.params.fog_enabled >= 1.5) {
            rgb = max(apply_fog(rgb, in.world_pos) - apply_fog(vec3<f32>(0.0), in.world_pos), vec3<f32>(0.0));
        } else {
            rgb = rgb * in.fog;
        }
    }
    // REN-ATM-001: the per-draw twin of gpu_driven.wgsl's atmosphere census -- same words, same
    // witness. Both paths draw vegetation (retained trees go GPU-driven, scripted/near ones do
    // not), so counting only one of them would leave exactly the gap the measurement exists to
    // close. `alpha_ref` is the pipeline override here, not a per-section field.
    if (atmo_applied()) {
        census(select(4u, 5u, alpha_ref > 0.0));
        if (veg_cutout) {
            census(6u);
        }
    } else {
        census(7u);
    }
    // DZ-003 -- Fresnel-weighted sky reflection for materials that declared themselves
    // reflective. Every other draw takes the branch not-taken and is bit-identical to
    // before. `linear` gates it to the HDR target: the env map is linear radiance that
    // routinely exceeds 1.0, and on an LDR target it would clip to white.
    //
    // DZ-007: and only while the dev panel's "Disable Fresnel / Environment" checkbox is
    // clear. `frame.matdbg` is documented as the RETAINED path's lane, but it is the dev
    // panel's single copy of this state in the shared frame UBO and both paths can see it --
    // the per-draw path's own per-instance debug lane is a legacy of the material-debug
    // slice and would give the panel two switches for one checkbox.
    var out_rgb = rgb;
    var out_a2 = out_a;
#ifdef RAIN_WET_SURFACES
    // RAIN-WET: the water film on a wet object mirrors its surroundings (the sky map, darkened toward the
    // horizon where streets and houses would be); classified reflective sections already mirror and are skipped.
    if (obj_film > 0.0 && !reflect_classified(m, linear) && (material_flags(material) & MATFLAG_REFLECTIVE) == 0u) {
        let wv = normalize(-in.world_pos);
        let wn = select(-geometric_normal, geometric_normal, dot(geometric_normal, wv) >= 0.0);
        let wr = reflect(-wv, normalize(mix(wn, shading_normal, 0.3)));
        let wenv = sky_env_sample_rough(wr, mix(0.45, 0.15, obj_film)) * rain_wet_env_horizon(wr);
        let wf = rain_wet_fresnel(dot(wn, wv)) * obj_film * clamp(in.fog, 0.0, 1.0)
            * cave_daylight(in.world_pos + frame.cam_pos.xyz) * gtao_ao(in.clip.xy);
        out_rgb = mix(out_rgb, wenv, wf);
    }
    // RAIN-WET on the road: a film over the wet asphalt (rough), water standing in the ruts and potholes (a
    // mirror broken by the rain's ripples), from the same wetness that darkened it above.
    if (road_wet > 0.0) {
        let pa_w = in.world_pos.xz + frame.cam_pos.xz;
        let fp_w = max(length(dwx), length(dwy));
        let wv = normalize(-in.world_pos);
        let daylight_w = cave_daylight(in.world_pos + frame.cam_pos.xyz) * clamp(in.fog, 0.0, 1.0);
        var water = smoothstep(0.45, 0.95, road_wet) * road_rut
            * smoothstep(0.4, 0.7, asp_noise(pa_w / 1.4, 143u) * 0.7 + asp_noise(pa_w / 0.45, 144u) * 0.3 + road_wet * 0.15);
#ifdef ROAD_WEAR
        if (pot_hit.z > 0.0005) {
            // the pothole fills from its floor up as the rain goes on
            let level = pot.depth * smoothstep(0.15, 0.85, road_wet);
            water = max(water, smoothstep(pot.depth - level - 0.002, pot.depth - level + 0.002, pot_hit.z));
        }
#endif
        water *= 1.0 - road_metal;
        let film = rain_wet_film(0.65, road_wet) * (1.0 - water);
        let film_n = normalize(mix(geometric_normal, shading_normal, 0.5));
        let fr = reflect(-wv, film_n);
        let fenv = sky_env_sample_rough(fr, mix(0.55, 0.3, road_wet)) * rain_wet_env_horizon(fr);
        out_rgb = mix(out_rgb, fenv, rain_wet_fresnel(dot(film_n, wv)) * film * daylight_w * 0.6);
        if (water > 0.0) {
            let wn = ground_puddle_ripple_normal(pa_w, frame.ground_weather.w, frame.ground_weather.y, fp_w);
            let wr = reflect(-wv, wn);
            let wenv = sky_env_sample(wr) * rain_wet_env_horizon(wr);
            let wf = rain_wet_fresnel(dot(wn, wv));
            // the bed seen through the water: darker; the surface: a mirror
            out_rgb = mix(out_rgb, out_rgb * 0.8 * (1.0 - wf) + wenv * wf * daylight_w, water);
        }
    }
#endif
    if ((material_flags(material) & MATFLAG_REFLECTIVE) != 0u && linear > 0.5
        && !matdbg_flag(MATDBG_DISABLE_FRESNEL_ENV)) {
        if (translucent > 0.5) {
            // RFG-137: a translucent reflective surface (a river over its bed). The reflection
            // sits ON TOP of the film, so it is not scaled by the film's alpha:
            //   out = env*F + (1-F) * (a*shaded + (1-a)*bed)
            // which standard alpha blending gives with A = 1-(1-F)(1-a) and src = (env*F +
            // (1-F)*a*shaded) / A. Scaling a mix() by the film alpha instead capped every
            // reflection at a -- a grazing river would never mirror the sky.
            let view_dir = normalize(-in.world_pos);
            let n = select(-shading_normal, shading_normal, dot(shading_normal, view_dir) >= 0.0);
            let daylight = cave_daylight(in.world_pos + frame.cam_pos.xyz);
            // RFG-164: glass (MATFLAG_GLASS on a reflective draw) reflects by the curve Reforger's
            // window_glass.emat authors -- FresnelBias 0.05, FresnelPower 1.333 -- read as
            // bias + (1 - bias) * (1 - cos)^power. Far stronger off-axis than water's Schlick:
            // 0.24 at 45 degrees, which is why Reforger's panes read as sky mirrors.
            let cos_vn = clamp(dot(n, view_dir), 0.0, 1.0);
            var fres = env_fresnel(cos_vn);
            if ((material_flags(material) & MATFLAG_GLASS) != 0u) {
                fres = GLASS_FRESNEL_BIAS + (1.0 - GLASS_FRESNEL_BIAS) * pow(1.0 - cos_vn, GLASS_FRESNEL_POWER);
            }
            // GLASS-DARK-OVERLAY: a black overlay is not glass and mirrors nothing (glass_tint_w 0);
            // with f = 0 the composite below is the plain alpha blend of the shaded texel.
            let f = fres * clamp(in.fog, 0.0, 1.0) * daylight * glass_tint_w;
            let refl_dir = reflect(-view_dir, n);
            var env = sky_env_sample(refl_dir);
            if ((material_flags(material) & MATFLAG_GLASS) != 0u) {
                // RFG-168: a window mirrors the street, not open sky: near the horizon its
                // reflection meets houses, trees and ground, which the sky map does not hold.
                // The first build mirrored a clean horizon gradient in every pane (bright blue
                // windows; Reforger's read dark with a soft sheen).
                env = env * mix(0.25, 1.0, smoothstep(0.05, 0.6, refl_dir.y));
                // RFG-208: and desaturated by half, as Reforger's environment probes author it
                // (ProbeHouse_Base: ReflectionDesaturation 0.5). The sky map alone tinted every
                // pane blue; Reforger's read neutral grey (houseNear).
                env = mix(env, vec3<f32>(dot(env, vec3<f32>(0.2126, 0.7152, 0.0722))), 0.5);
            }
            // WASSER-ZONEN step 3: the lamps that light the pane show in it (on top, like the sky; not faded
            // by the cave light: a lamp in a closed room is exactly what the room still mirrors).
            // WGR_GLASS_LOCAL_SPEC=0 = sky only, as before.
            var lamps = vec3<f32>(0.0);
#ifndef GLASS_LOCAL_SPEC_OFF
            if ((material_flags(material) & MATFLAG_GLASS) != 0u) {
                lamps = glass_lamp_specular(n, in.world_pos, linear, GLASS_FRESNEL_BIAS, GLASS_FRESNEL_POWER)
                    * clamp(in.fog, 0.0, 1.0) * glass_tint_w;
            }
#endif
            let a = clamp(out_a, 0.0, 1.0);
            let a_out = 1.0 - (1.0 - f) * (1.0 - a);
            out_rgb = (env * f + lamps + (1.0 - f) * a * out_rgb) / max(a_out, 1e-4);
            out_a2 = a_out;
        } else {
            out_rgb = env_reflection(out_rgb, shading_normal, in.world_pos, in.fog);
        }
    }
    // REFLECT-001 phase C: environment reflection of classified surfaces (base layer + clear
    // coat). Skipped where DZ-003 above already mirrored the sky, and on LDR targets for the
    // reason given there. Occluded by GTAO and the cave fade like any other sky light.
    if (reflect_classified(m, linear) && reflect_class_mirrors(m)
        && (material_flags(material) & MATFLAG_REFLECTIVE) == 0u
        && !matdbg_flag(MATDBG_DISABLE_FRESNEL_ENV)) {
        let view_dir = normalize(-in.world_pos);
        let n = select(-shading_normal, shading_normal, dot(shading_normal, view_dir) >= 0.0);
        // Fresnel from the GEOMETRIC normal, the reflected direction from the mapped one. With
        // the mapped normal in both, a normal map that tilts far from the surface (Arma 3's
        // C_SUV_01_F, C_Offroad_01_F) gave grazing Fresnel across whole panels: the red SUV came
        // out a white mirror in the clean run of 2026-10-22, while the Hatchback was fine.
        let gn = select(-geometric_normal, geometric_normal, dot(geometric_normal, view_dir) >= 0.0);
        let ndv = clamp(dot(gn, view_dir), 1e-4, 1.0);
        // The reflected direction keeps only part of the normal map's tilt (ssr.tune.x, 0.35 by
        // default). Vehicle normal maps carry dents, dirt and panel detail, not the mirror
        // flatness of a lacquered panel: at full strength Arma 3's C_SUV_01_F aimed its sides,
        // tyres and shaded flanks at the sky and came out blue-grey (D.1 run, 2026-10-23).
        let n_refl = normalize(mix(gn, n, clamp(ssr.tune.x, 0.0, 1.0)));
        let refl_dir = reflect(-view_dir, n_refl);
        let rough = clamp(m.refl_a.x, 0.0, 1.0);
        let coat = clamp(m.refl_a.w, 0.0, 1.0);
        let albedo_lin = srgb_to_linear(base.rgb);
        let ao = gtao_ao(in.clip.xy);
        let occ_rest = cave_daylight(in.world_pos + frame.cam_pos.xyz) * clamp(in.fog, 0.0, 1.0);
        let occ = ao * occ_rest;
        // Phase D: prefiltered environment (sharp for the clear coat, blurred for a rough base)
        // weighted by the split-sum environment BRDF.
        let coat_rough = clamp(m.refl_b.y, 0.0, 1.0);
        // TJS bit 2: each lobe its own specular occlusion; plain AO otherwise.
        var occ_b = occ;
        var occ_c = occ;
        if (reflect_tjs(REFLECT_TJS_SPEC_OCCLUSION)) {
            occ_b = reflect_spec_occlusion(ndv, ao, rough) * occ_rest;
            occ_c = reflect_spec_occlusion(ndv, ao, coat_rough) * occ_rest;
        }
        // Under a clear coat the paint's own reflection sees light that already refracted into
        // the lacquer: the paint/lacquer interface has almost no index jump, so no grazing
        // Fresnel rise. Evaluating the base at normal incidence keeps the coat as the only
        // layer that brightens towards the edge -- the reference renders' doors stay green
        // where the base's own rise had turned a green Peugeot's sills sand-beige.
        // TJS bit 16: at the angle inside the lacquer (shading.wgsl, reflect_coat_refracted_cos).
        let base_ndv = select(select(ndv, 1.0, coat > 0.0), reflect_coat_refracted_cos(ndv),
                              coat > 0.0 && reflect_tjs(REFLECT_TJS_COAT_REFRACTED));
        let base_f0 = reflect_base_reflectance(m, albedo_lin);
        var fb = reflect_env_brdf(base_f0, rough, base_ndv);
        var fc = reflect_env_brdf(vec3<f32>(0.04), coat_rough, ndv).x * coat;
        if (reflect_tjs(REFLECT_TJS_MULTISCATTER)) {
            // TJS bit 1: E_ss = the split sum at F0 = 1; what a single bounce loses comes back
            // in the lobe's own colour (Turquin / Filament), so a rough metal stops going dark.
            let ess_b = clamp(reflect_env_brdf(vec3<f32>(1.0), rough, base_ndv).x, 0.05, 1.0);
            let ess_c = clamp(reflect_env_brdf(vec3<f32>(1.0), coat_rough, ndv).x, 0.05, 1.0);
            fb = fb * (vec3<f32>(1.0) + base_f0 * (1.0 / ess_b - 1.0));
            fc = fc * (1.0 + 0.04 * (1.0 / ess_c - 1.0));
        }
        let building_glass = u32(m.refl_b.x + 0.5) == BUILDING_GLASS_CLASS;
        if (building_glass) {
            // A building window reflects by RFG-164's window curve (Reforger's window_glass.emat):
            // 5 % head-on, 24 % at 45 degrees and a mirror towards grazing (2026-10-31).
            fb = vec3<f32>(GLASS_FRESNEL_BIAS + (1.0 - GLASS_FRESNEL_BIAS) * pow(1.0 - ndv, GLASS_FRESNEL_POWER));
        }
        // Phase E: what the world in front of the surface shows (trees, houses, other
        // vehicles, the ground), where the screen has it; the prefiltered sky elsewhere. The
        // sky part keeps the sky's occlusion, the hit is a real surface and only takes fog.
        // R.6: opaque surfaces read what the trace pass marched for their pixel; panes, which
        // the depth prepass does not hold, still march here (translucent is a pipeline constant,
        // so an opaque pipeline carries no march at all).
        var ssr_g: SsrGathered;
#ifdef REFLECT_VOLUME
        var vol_g: VolGathered;
#endif
        if (translucent > 0.5) {
            // R.6b: the inner face of a pane (the far window seen through a car, a canopy from
            // inside) mirrors the dark cabin -- the environment below gives it its share --
            // and does not march.
            let pane_inside = (material_flags(material) & MATFLAG_COCKPIT) != 0u
                || dot(geometric_normal, view_dir) < 0.0;
            if (!pane_inside) {
                let ssr_hit = reflect_ssr(in.world_pos + gn * 0.02, refl_dir, in.clip.xy);
                ssr_g.base = reflect_ssr_color(ssr_hit, rough);
                ssr_g.coat = reflect_ssr_color(ssr_hit, coat_rough);
                ssr_g.w = ssr_hit.w;
#ifdef REFLECT_VOLUME
                // Main scene camera only, as the screen march (frame.gtao.x; the cockpit and
                // planar-reflection views keep the environment). Not where the screen already
                // answered the whole lobe.
                if (frame.gtao.x > 0.5 && ssr_g.w < 0.999) {
                    vol_g = reflect_volume_pane(in.world_pos, gn, refl_dir, rough);
                }
#endif
            }
        } else {
            let frag_z = (frame.view * vec4<f32>(in.world_pos, 1.0)).z;
            let dv = (frame.view * vec4<f32>(refl_dir - reflect(-view_dir, gn), 0.0)).xyz;
            ssr_g = reflect_ssr_gather(in.clip.xy, frag_z, dv, rough, coat_rough);
#ifdef REFLECT_VOLUME
            if (frame.gtao.x > 0.5 && ssr.pane.w > 0.5) {
                vol_g = reflect_volume_gather(in.clip.xy, frag_z);
            }
#endif
        }
        let fog_v = clamp(in.fog, 0.0, 1.0);
        let ssr_base = ssr_g.base * fog_v;
        let ssr_coat = ssr_g.coat * fog_v;
        let wb = ssr_g.w * reflect_ssr_rough_weight(rough);
        let wc = ssr_g.w * reflect_ssr_rough_weight(coat_rough);
        if (u32(material.reflect1.w + 0.5) == 7u) {
            // What the march found, at its confidence; dark blue where it found nothing.
            return vec4<f32>(mix(vec3<f32>(0.0, 0.0, 0.12), ssr_coat, ssr_g.w), 1.0);
        }
        // Seen from INSIDE (the first-person cockpit draw, or the back of a pane), the reflected
        // ray goes into the cabin, which is dark -- not up into the sky the environment map
        // holds. Taking the sky there made the windscreen a bright mirror you could not see out
        // of (owner, 2026-10-25, civil Skoda). The interior gets a dark cabin's share instead;
        // a screen-space hit is still the real thing and stays.
        let inside = (material_flags(material) & MATFLAG_COCKPIT) != 0u || dot(geometric_normal, view_dir) < 0.0;
        let env_sky = select(1.0, 0.06, inside);
        var miss_base = reflect_env_radiance(refl_dir, rough) * occ_b * env_sky;
        var miss_coat = reflect_env_radiance(refl_dir, coat_rough) * occ_c * env_sky;
        // REFLECT-VOL: never from inside -- that ray goes into the dark cabin the voxel scene does
        // not hold (the owner's windscreen gate); vol_g.w is 0 whenever the volume is off.
#ifdef REFLECT_VOLUME
        if (!inside && vol_g.w > 0.0) {
            if (ssr.vol_knobs.w > 0.5) {
                // WGR_REFLECT_VOLUME_DEBUG: 1 = the voxel scene's radiance alone, 2 = its opacity.
                let dbg = select(vol_g.vox.rgb, vec3<f32>(vol_g.vox.a), ssr.vol_knobs.w > 1.5);
                return vec4<f32>(dbg * vol_g.w, 1.0);
            }
            miss_base = reflect_volume_env(miss_base, vol_g, rough, occ_b, fog_v);
            miss_coat = reflect_volume_env(miss_coat, vol_g, coat_rough, occ_c, fog_v);
        }
#endif
        let env_base = mix(miss_base, ssr_base, wb);
        let env_coat = mix(miss_coat, ssr_coat, wc);
        // WGR_WINDOW_GLASS: the pane reflects as much as its texel is glass (1 for every other
        // class, which leaves their arithmetic exactly as it was).
        let gw = select(1.0, glass_w, building_glass);
        let spec = (env_base * fb * (1.0 - fc) + env_coat * fc) * gw;
        // What the reflection takes, the diffuse body no longer scatters (energy, roughly).
        let keep = (1.0 - fc * occ_c * gw) *
            (1.0 - max(fb.r, max(fb.g, fb.b)) * occ_b * (1.0 - clamp(m.refl_a.z, 0.0, 1.0)) * gw);
        if (translucent > 0.5) {
            // A pane over what is behind it: the reflection sits on top of the film (RFG-137's form).
            let f = clamp(max(fb.r, max(fb.g, fb.b)) * (1.0 - fc) + fc, 0.0, 1.0) * occ * gw;
            var a = clamp(out_a2, 0.0, 1.0);
            var film = out_rgb;
            if (u32(m.refl_b.x + 0.5) == 6u) {
                // F.4: window glass absorbs, it does not scatter. A 2001 pane texture is a light
                // tint at ~60 % coverage (the Peugeot's skl.paa: 196/155/142, alpha 147); lit like
                // paint it became an opaque milky sheet in sunlight, with or without reflections,
                // where the owner's reference renders look through the glass at the seats. Read
                // the texture as a filter: a dark tint over ~two thirds of what is behind it, and
                // the Fresnel reflection above that.
                film = out_rgb * 0.15;
                a = a * 0.55;
            }
            if (building_glass) {
                // The same reading for a building pane, gentler: its tint keeps the coverage the
                // texture gives it (the room behind stays as visible as the author made it), but
                // lit like plaster the cafe's panes were a matte grey-green sheet in sunlight.
                film = mix(out_rgb, out_rgb * BUILDING_GLASS_FILM, gw);
            }
            let a_out = 1.0 - (1.0 - f) * (1.0 - a);
            out_rgb = (spec + (1.0 - f) * a * film) / max(a_out, 1e-4);
            out_a2 = a_out;
        } else {
            out_rgb = out_rgb * keep + spec;
        }
    }
    // MAT-051: a glass pane keeps a minimum presence head-on. Applied AFTER the
    // reflection so the floor composites the reflected colour, not the bare albedo.
    if ((material_flags(material) & MATFLAG_GLASS) != 0u) {
        // GLASS-DARK-OVERLAY: and only as far as the texel is glass.
        out_a2 = mix(out_a2, max(out_a2, GLASS_MIN_ALPHA), glass_tint_w);
    }
#ifdef RAIN_WET_SURFACES
    // RAIN-WET: drops on glass (rain_wet.wgsl rain_glass_drops) -- beads that sit, drops that run down a steep
    // pane with their trail, and the film between. Pane coordinates in metres from a 64 m local origin (world
    // based, so the drops of a moving vehicle do not ride with it). Each drop is a small lens: it mirrors the
    // surroundings off its curved top and shows a darker rim; it is more opaque than the pane.
    if (wet_glass && linear > 0.5 && frame.ground_weather.x > 0.0) {
        let gwa = in.world_pos + frame.cam_pos.xyz;
        let gv = normalize(-in.world_pos);
        let gn = select(-geometric_normal, geometric_normal, dot(geometric_normal, gv) >= 0.0);
        let g_wet = clamp(frame.ground_weather.x, 0.0, 1.0) * rain_wet_reach(gwa + gn * 0.3)
            * (0.35 + 0.65 * rain_wet_exposure(gn));
        if (g_wet > 0.0) {
            let steep = sqrt(clamp(1.0 - gn.y * gn.y, 0.0, 1.0));
            var gt = vec3<f32>(1.0, 0.0, 0.0);
            if (steep > 0.05) { gt = normalize(cross(vec3<f32>(0.0, 1.0, 0.0), gn)); }
            let gb = normalize(cross(gn, gt)); // up the pane
            let lp = gwa - floor(gwa / 64.0) * 64.0;
            let drops = rain_glass_drops(vec2<f32>(dot(lp, gt), dot(lp, gb)), steep, frame.ground_weather.w,
                frame.ground_weather.y, g_wet, max(length(dwx), length(dwy)));
            let dn = normalize(gn + gt * drops.x + gb * drops.y);
            let dr = reflect(-gv, dn);
            let denv = sky_env_sample(dr) * rain_wet_env_horizon(dr) * cave_daylight(gwa);
            let df = rain_wet_fresnel(dot(dn, gv));
            let rim = clamp(length(drops.xy) * 0.9, 0.0, 1.0);
            let sun_h = normalize(gv - frame.sun_dir_world.xyz);
            let glint = frame.sun_diffuse.rgb * pow(max(dot(dn, sun_h), 0.0), 300.0) * 0.8;
            // the body: the scene through a lens, darker toward its rim; the sky caught on its curved top
            let drop_rgb = out_rgb * mix(0.9, 0.4, rim) + denv * df * 0.6 + glint;
            let film_rgb = mix(out_rgb, denv, 0.08);
            var gl_rgb = mix(out_rgb, film_rgb, drops.w);
            var gl_a = mix(out_a2, min(out_a2 + 0.1, 1.0), drops.w);
            gl_rgb = mix(gl_rgb, drop_rgb, drops.z);
            gl_a = mix(gl_a, max(gl_a, mix(0.55, 0.85, rim)), drops.z);
            out_rgb = gl_rgb;
            out_a2 = gl_a;
        }
    }
#endif
    // Bit 6 marks only prepassed world draws whose colour is replayed after
    // atmospheric compositing. It does not turn them into alpha/glass materials.
    if ((translucent > 0.5 || (material_flags(material) & 64u) != 0u) && linear > 0.5) {
        out_rgb = out_rgb + surface_scattering(in.world_pos);
    }
    // FIRE-VEIL: the fire and dust volumes were composited before this blended draw (they stop at
    // the scene depth, which blended draws do not write), so a window or facade strip behind a
    // grenade's dust was drawn crisp over the cloud. Behind the smoke, the fragment gets what the
    // opaque world behind it got: dimmed by the transmittance, the smoke's light added. Blended
    // over that world as src * a + dst * (1 - a) this gives (a surface + (1 - a) scene) T + L.
    // In front of the smoke (or with no fire burning) nothing changes.
    if (translucent > 0.5 && ssr.tune.w > 0.5 && material.local_specular.w != -1.0) {
        let veil_uv = in.clip.xy / (vec2<f32>(textureDimensions(fire_veil)) * 2.0);
        let veil = textureSampleLevel(fire_veil, ssr_samp, veil_uv, 0.0);
        let veil_at = textureSampleLevel(fire_veil_at, ssr_samp, veil_uv, 0.0).r;
        let behind = smoothstep(veil_at - 1.5, veil_at + 1.5, length(in.world_pos));
        out_rgb = mix(out_rgb, out_rgb * veil.a + veil.rgb, behind);
    }
    return vec4<f32>(out_rgb, out_a2);
}

// Blended surfaces do not write scene depth. Integrate only the air IN FRONT
// of this fragment; compositing the screen-space rays afterwards sees its background.
fn surface_scattering(pos: vec3<f32>) -> vec3<f32> {
    let end = min(length(pos), surface_rays.tune.z);
    if (surface_rays.tune.x <= 0.0 || end <= 1.0) {
        return vec3<f32>(0.0);
    }
    let ray = normalize(pos);
    let sun = normalize(surface_rays.sun.xyz);
    let g = clamp(surface_rays.shape.x, 0.0, 0.95);
    let phase = (1.0 - g * g) / (12.566370614 * pow(max(1.0 + g * g - 2.0 * g * dot(ray, sun), 1e-4), 1.5));
    let steps = i32(clamp(surface_rays.tune.w, 4.0, 48.0));
    var previous = 0.0;
    var transmit = 1.0;
    var scatter = 0.0;
    for (var i = 0; i < steps; i = i + 1) {
        let u = f32(i + 1) / f32(steps);
        let next = end * u * u;
        let rel = ray * ((previous + next) * 0.5);
        let world = frame.cam_pos.xyz + rel;
        let sigma = surface_rays.tune.y * exp(-max(world.y, 0.0) / max(surface_rays.color.w, 1.0));
        let segment = exp(-sigma * (next - previous));
        let ground = world.xz - sun.xz * (world.y / max(sun.y, 0.05));
        let uv = (ground - terrain_shadow_map.cloud_shadow.xy) * terrain_shadow_map.cloud_shadow.z;
        var cloud = 1.0;
        if (all(uv >= vec2<f32>(0.0)) && all(uv <= vec2<f32>(1.0))) {
            let tap = textureSampleLevel(cloud_shadow_tex, terrain_shadow_samp, uv, 0.0);
            let strength = terrain_shadow_map.cloud_shadow.w;
            var t = tap.r;
            if (strength > 0.25) { t = clamp(1.0 - (1.0 - t) / strength, 0.0, 1.0); }
            if (strength <= 0.001) { t = 1.0; }
            let visibility = mix(1.0, t, surface_rays.shape.y) * tap.g;
            let edge = max(abs(uv.x - 0.5), abs(uv.y - 0.5)) * 2.0;
            cloud = mix(visibility, 1.0, smoothstep(0.85, 1.0, edge));
        }
        let terrain = terrain_sun_shadow(world.xz, world.y);
        // The god rays' own lookup (shadow.wgsl csm_occlusion_point); WGR_SURFACE_RAYS_FILTER=1
        // restores the receiver filter here for an A/B.
#ifdef SURFACE_RAYS_RECEIVER_FILTER
        let object = shadow_strength(rel, sun, 1.0, vec3<f32>(0.0), vec3<f32>(0.0));
#else
        let object = csm_occlusion_point(rel);
#endif
        scatter = scatter + transmit * cloud * (1.0 - max(terrain, object)) * (1.0 - segment);
        transmit = transmit * segment;
        previous = next;
    }
    return surface_rays.color.rgb * (scatter * phase * surface_rays.tune.x * surface_rays.sun.w);
}

// Depth + normal prepass fragment (docs/depth-prepass-plan.md). Reuses vs_main/
// vs_skinned unchanged (same VS + override constants -> bit-for-bit depth as fs_main),
// and writes ONLY the view-space octahedral normal into the Rg16Float G-buffer; depth is
// written by the fixed-function stage. Cutout foliage (alpha_ref > 0) applies the SAME
// hard discard as fs_main so prepass coverage matches the colour pass by construction.
// `alpha_ref` is a pipeline-override constant, so the branch is compile-time uniform and
// the textureSample stays legal.
@fragment
fn fs_prepass(in: VsOut) -> @location(0) vec2<f32> {
    let dwx = dpdx(in.world_pos);
    let dwy = dpdy(in.world_pos);
    let surface_n = surface_normal(in.normal, in.world_pos, dwx, dwy);
    let snow_cover = object_snow_coverage(in.world_pos, surface_n, direct_snow_receiver(in) && linear > 0.5, 0.0);
    let snow_surface_n = object_snow_normal(in.world_pos, surface_n, surface_n, dwx, dwy, snow_cover);
    census(2u);
    if (alpha_ref > 0.0) {
        let packed = bitcast<u32>(materials[in.instance].emissive.w);
        let dims0 = vec2<f32>(textureDimensions(textures[packed >> 3u]));
        let a = mip_alpha_boost(textureSampleBias(textures[packed >> 3u], samplers[packed & 7u], in.uv, frame.renscale.x).a, in.uv, dims0,
                                cutout_mip_alpha);
        if (a < alpha_ref) {
            discard;
        }
    }
    // in.normal is world space (camera-relative world uses the same orientation); the
    // view matrix's translation is zeroed, so multiplying the direction gives view space.
    let n_view = (frame.view * vec4<f32>(snow_surface_n, 0.0)).xyz;
    return prepass_normal_code(normalize(n_view), materials[in.instance]);
}

// REFLECT-001 R.6d: the prepass normal of a surface the colour pass will give a screen-space
// reflection is marked (gbuffer.wgsl oct_mark), so the trace pass marches its pixels and no
// others. The same test as the colour pass' (classified, a class that mirrors, not the DZ-003
// sky mirror), on the section's class: a specular map can only make a texel matter, and a
// texel traced in vain costs a march, never a wrong picture. NOT gated on `linear`: the prepass
// pipelines do not set that constant (it is 0 there), and a mark gated on it marked nothing
// (debug view 7 all dark blue, 7fb4d64).
fn prepass_normal_code(n_view: vec3<f32>, mat: Material) -> vec2<f32> {
    let e = oct_encode(n_view);
    let cls = u32(mat.reflect1.x + 0.5);
    let mirrors = cls != 0u && cls != 1u && cls != 2u && cls != 10u && cls != 11u;
    if (mirrors && (material_flags(mat) & MATFLAG_REFLECTIVE) == 0u) {
        return oct_mark(e);
    }
    return e;
}

// Real direct geometry/pose/wind, without shading or reading the target being written.
@fragment
fn fs_weather_depth(in: VsOut) {
    if (alpha_ref > 0.0) {
        let packed = bitcast<u32>(materials[in.instance].emissive.w);
        let dims = vec2<f32>(textureDimensions(textures[packed >> 3u]));
        let alpha = mip_alpha_boost(textureSampleBias(textures[packed >> 3u],
            samplers[packed & 7u], in.uv, frame.renscale.x).a, in.uv, dims, cutout_mip_alpha);
        if (alpha < alpha_ref) { discard; }
    }
}

// A2C prepass twin (MSAA cutout foliage). Same normal output as fs_prepass, but returns a
// vec4 so location(0)'s .a carries the sharpened coverage for alpha-to-coverage — the extra
// .b/.a components are dropped by the Rg16Float attachment write but still drive the coverage
// mask. Emits the SAME coverage as fs_main so the prepass writes depth to exactly the samples
// the colour pass will shade (terrain fills the rest -> no background halo at edges).
@fragment
fn fs_prepass_a2c(in: VsOut) -> @location(0) vec4<f32> {
    let dwx = dpdx(in.world_pos);
    let dwy = dpdy(in.world_pos);
    let surface_n = surface_normal(in.normal, in.world_pos, dwx, dwy);
    let snow_cover = object_snow_coverage(in.world_pos, surface_n, direct_snow_receiver(in) && linear > 0.5, 0.0);
    let snow_surface_n = object_snow_normal(in.world_pos, surface_n, surface_n, dwx, dwy, snow_cover);
    census(2u);
    census(3u);
    let packed = bitcast<u32>(materials[in.instance].emissive.w);
    let dims0 = vec2<f32>(textureDimensions(textures[packed >> 3u]));
    let alpha = mip_alpha_boost(textureSampleBias(textures[packed >> 3u], samplers[packed & 7u], in.uv, frame.renscale.x).a, in.uv, dims0,
                                cutout_mip_alpha);
    let cov = a2c_coverage(alpha, alpha_ref);
    if (cov <= 0.0) {
        discard;
    }
    let n_view = (frame.view * vec4<f32>(snow_surface_n, 0.0)).xyz;
    let oct = prepass_normal_code(normalize(n_view), materials[in.instance]);
    return vec4<f32>(oct.x, oct.y, 0.0, cov);
}
