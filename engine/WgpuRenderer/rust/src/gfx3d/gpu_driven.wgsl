// GPU-driven object draw (docs/gpu-culling-and-depth-plan.md Stage 3). Consumes the cull
// compute's output: multi_draw_indexed_indirect over out_args, one sub-draw per surviving
// (section, instance) pair, first_instance = the record slot. The VS reads the record to
// find the instance transform (absolute world -> camera-relative in-shader) and the global
// section id; the FS folds that section's RAW material with the frame sun (the fold GL33 /
// the per-draw path do CPU-side) and hands it to the shared shade() so the lit look matches
// the per-draw path exactly.
//
// Rigid opaque only: terrain-conformed vegetation, skinned, and transparent draws stay on
// the CPU path (they never enter the retained instance set), so this VS has no conform.

// naga 30 / wgpu 30: binding_array needs its enable extension (before any #import or declaration).
enable wgpu_binding_array;

#import frame::{frame, reverse_z, fog_factor, atmo_applied, veg_sway_offset, veg_sway_height, branch_sway_offset, branch_sway_at, leaf_flutter_offset, tree_instance_hash, season_leaf_gone, gtao_ao, matdbg_view, matdbg_flag, MATDBG_VIEW_FULL, MATDBG_VIEW_BASE_COLOR, MATDBG_VIEW_NORMAL, MATDBG_VIEW_AMBIENT_SHADOW, MATDBG_VIEW_SPECULAR_GLOSS, MATDBG_VIEW_UV, MATDBG_VIEW_LIGHTING, MATDBG_DISABLE_NORMAL, MATDBG_INVERT_NORMAL_Y, MATDBG_COMPOSE_MULTI, MATDBG_DISABLE_FRESNEL_ENV, MATDBG_DISABLE_SPECULAR}
#import shading::{shade, ShadeMaterial, surface_normal, object_snow_coverage, object_snow_normal, object_snow_baked_exposure}
#import tree_snow::{tree_snow_height, tree_snow_coverage, forest_snow_coverage, forest_snow_sample_uv, forest_snow_diagnostic_colour}
#import frame::interior_rain_coverage
#import rain_wet::{rain_wet_reach, rain_wet_exposure, rain_wet_porosity, rain_wet_darkening, rain_wet_film, rain_wet_fresnel, rain_wet_env_horizon}
#import color::srgb_to_linear
#import hex_tiling::hex_hash
#import veg_sway::{leaf_flutter_at, grove_branch_wind_with, grove_branch_wind_at, grove_wind_band}
#import veg_sway::{grove_season_kind, grove_season_mix, grove_tree_seed, grove_season_loss, grove_season_turn, grove_piece_gone, grove_season_leafness, grove_card_texel, grove_season_haze, grove_season_cells, GROVE_LEAF_TEXEL, GROVE_TWIG_HAZE, GROVE_SEASON_EVERGREEN}
#import gbuffer::{oct_encode, a2c_coverage, mip_alpha_boost}
// Terrain conform (group 4 heightmap + surface_y/surface_grad), shared with shader3d /
// shadow_depth. Lets the GPU-driven VS conform ClipLand vegetation/fences to the ground per
// vertex, matching the per-draw path — so these objects no longer have to stay on the CPU.
#ifdef FAR_FOREST_SI
#import frame::{apply_fog, cloud_sun_shadow}
#import shadow::csm_occlusion_point
#import si_impostor::{SiCtx, si_frame_basis, si_hash2, si_atlas_uv, si_in_frame, si_frame_line, si_hemi_oct_encode, si_oct_decode, si_plant_tint}
#import frame::sky_irradiance
#endif
#import conform::{surface_y, surface_grad, surface_y_raster, rigid_ground_fragment, cave_daylight, crater_height_offset, cave_set_ground_dip}

// Pipeline-overridable constants (kept out of a per-draw binding), same as shader3d.
override linear: f32 = 0.0;
override weather_depth: f32 = 0.0; // dedicated physical map only
override foliage_shadow_ao: f32 = 0.35;
// 1 = alpha-to-coverage active on this (single) GPU-driven pipeline under MSAA. The set mixes
// opaque + cutout sections, so cutout-ness is decided per-fragment (sm.alpha_ref > 0, uniform
// per quad): cutout emits sharpened coverage, opaque emits 1.0 (full coverage -> unchanged).
override a2c: f32 = 0.0;
// REN-OBJ-001: 1 = vegetation cutouts also sample GTAO + the interior-sky volume (the pre-2026-09-02
// behaviour, WGR_FOLIAGE_SCREEN_AO=1); 0 = they take only their canopy term. See shade().
override foliage_screen_ao: f32 = 0.0;
// PERF-FAR-CROWN: distance (m) past which leaf cards take the 8-tap budget shadow filter, and
// past which the 3x3 tent (shadow::shadow_strength_lod), 40 / 120 m. Budget 0 = off (WGR_FAR_CROWN_SHADOW=0);
// WGR_FAR_CROWN_SHADOW=<budget>,<tent> moves them. Supplied by BOTH pipeline families.
override far_crown_shadow_budget: f32 = 40.0;
override far_crown_shadow_tent: f32 = 120.0;
override count_fragments: f32 = 0.0; // REN-OBJ-003 object fragment census, see census()
// 1 = the depth+normal PREPASS fragment applies the colour pass' FULL discard set, so the depth
// it lays down covers exactly the pixels fs_gpu will shade. 0 restores the pre-fix behaviour
// (raw-uv cutout test only, no clip plane) for an A/B. Driven by WGR_PREPASS_MATCH (cull.rs).
//
// Why this exists: a prepass fragment that survives where the colour fragment discards writes
// depth for a pixel nothing ever colours. Terrain, sky and every object behind it then fail the
// reversed-Z GreaterEqual test, so the pixel keeps the scene target's CLEAR value — a hard-edged
// black hole, not a shading error. The CPU path has this parity by construction (shader3d's
// fs_prepass shares fs_main's `alpha_ref` override and samples the same uv); the GPU-driven twin
// lost it when Multi's per-layer UV transform landed in fs_gpu alone (023ebd5).
override prepass_match: f32 = 1.0;
// PREPASS-ALPHA-FIRST (fs_gpu_prepass, cull.rs/mod.rs constants): 1 = the cutout discard runs before the normal work.
override prepass_alpha_first: f32 = 0.0;
// Fraction of a NON-FIXTURE section's emissive kept at full night (WGR_EMISSIVE_NIGHT, cull.rs);
// see shader3d.wgsl's twin for the measurement. 0 by default: the imported corpora use the lane
// as fixed-function brightness compensation and it made forests glow at midnight.
override emissive_night: f32 = 0.0;
// Per-mip alpha gain for cutout sections (WGR_CUTOUT_MIP_ALPHA, cull.rs). See
// gbuffer.wgsl mip_alpha_boost: without it Arma 2 canopies dissolve to speckle past ~15 m
// while their shadows stay full (owner: "leaves only render when one comes extremely close").
override cutout_mip_alpha: f32 = 0.0;
// RFG-185: how far a native crown's card normals go onto the FarLOD radial field at distance
// (0 = authored normals at every distance, the pre-185 look; a pipeline override, default 1).
override far_lod_normal_blend: f32 = 1.0;
// FAR-FOREST-NTC (WGR_GROVE_FAR_NORMALS, default 0 = off; on the grove-look2-r4 twig cards it measured no
// visible change, so it stays a switch): Reforger's far crown look on the Grove
// twig-card trees past ~90 m (grove_far_card_normals). Strength of the blend, 0..1.
override grove_far_card_normals: f32 = 0.0;
// RFG-189: the sun a native crown's shadowed leaf receives through the leaves in front of it.
// A green leaf transmits ~10-20% and a crown point sees through one to a few of them, diffusely;
// 0.3 was a start value against the Workbench backlit pose (roadVillageSun), set while the native
// sky was ~3% of the sun. With it lifted to half (RFG-196) the 0.3 double-counted the fill: the
// backlit forest (forestOwner) read +1.6 EV over Reforger; 0.1 measured +1.2, 0 +1.0, and 0.1 with
// the albedo crown AO below +0.9 (treeNear +0.41). WGR_LEAF_TRANSMISSION overrides.
override native_leaf_transmission: f32 = 0.1;
// OFP-TREES: the same through-crown sun for OFP/legacy foliage (RustBakedVoxelLighting-style leaf
// transmission). 0 = off (stock); WGR_OFP_LEAF_TRANSMISSION sets it (cull.rs). Only the foliage
// branch of shade() reads it, so non-foliage sections are unaffected.
override ofp_leaf_transmission: f32 = 0.0;
// OFP-CROWN-AO: sky visibility inside an OFP crown (RustBakedVoxelLighting's crown/volume sky term,
// done analytically): leaves deep in the crown and under it get less sky light than its outer, upper
// shell. Strength 0 = off (stock); WGR_OFP_CROWN_AO sets it (cull.rs). Ambient only, like RFG-106's
// crown_occ on the ambient path, so the sun side is untouched.
override ofp_crown_ao: f32 = 0.0;
// GROVE-TWIG-FIX: ambient occlusion at the core of a Grove twig-card crown (vs_gpu, twig_r > 0).
const GROVE_TWIG_CROWN_AO: f32 = 0.6;
// LEAF-FLUTTER (veg_sway.wgsl leaf_flutter_at): per-leaf flutter strength on Grove near-level leaf pieces
// (WGR_LEAF_FLUTTER=0 off, WGR_LEAF_FLUTTER_STRENGTH scales; cull.rs leaf_flutter()). The colour,
// prepass, velocity (gpu_driven.wgsl) and cascade (gpu_driven_shadow.wgsl) pipelines all take it.
override leaf_flutter: f32 = 1.0;
// BRANCH-WIND on Grove trees (veg_sway.wgsl grove_branch_wind_at): per-branch swing strength (WGR_BRANCH_WIND=0
// off, WGR_BRANCH_WIND_STRENGTH scales; cull.rs branch_wind()). The same four pipelines take it.
override branch_wind: f32 = 1.0;
// GROVE-LOOK2 round 4 (GROVE-REVIEW-FABLE step 7): a Grove twig card's inner depth -- the generator's
// `_nohq` R channel, 0 at the twig's front leaves (and in every pack before round 4), 1 at its back -- takes
// this share of the light (sun and ambient, via the leaf cavity): the leaf-on-leaf shade the card was
// baked with, now applied to the light instead of the albedo. WGR_GROVE_TWIG_DEPTH, 0 = off (round 4-5: 0.6; round 6
// default 0.9 with the clumped pack: the forest edge at 40-90 m darker, look-up unchanged).
override grove_twig_depth: f32 = 0.9;
// GROVE-LOOK2 round 4: share of the canopy's spherical normal bend (frame.foliagec.y) a Grove twig card
// keeps. Bent toward its crown's outside, every card on the sun side faced the sun and the 40-90 m forest
// edge lit as one smooth bright ball (lighting-only view 2.6x the near level at the 25 m switch); the
// near level's real leaves already keep their own normals. WGR_GROVE_TWIG_BEND, 1 = the old bend.
override grove_twig_bend: f32 = 0.0;
// GROVE-LOOK2 round 4: the sun a Grove twig card keeps after the path through its own crown towards the sun,
// exp(-k x path / crown radius) through the crown sphere (Beer-Lambert: the light left after the leaves in
// front of it). The cards have no casters fine enough for a crown's leaf-on-leaf shadow (taking the leaves'
// self-shadow lookup changed nothing at 40-90 m), so the whole crown stood in full sun, interior and shell
// alike, and the forest edge read pale. Only the twig cards: the near level's real leaves cast their own.
// k: WGR_GROVE_TWIG_CROWN_SUN (default 2.5 since round 6, was 1.4: crown centre 0.08, far underside ~0.007); 0 = off;
// 8 = debug view
// (twig cards red = their transmittance, everything else as usual).
override grove_twig_crown_sun: f32 = 2.5;
// GROVE-LOOK2 round 7: a twig card stands for a twig's leaves spread through the outer crown, not for a leaf on its
// surface, so the card's sun path above starts that share of the crown radius further in (towards the centre):
// the visible shell no longer sits in full sun on every card (round 6 debug view: transmittance ~1 on the whole
// shell at 40-90 m). Faded in from 25 m (the near level's hand-over, its leaves cast their own) to 55 m.
// WGR_GROVE_TWIG_SHELL, 0 = off (round 6).
override grove_twig_shell: f32 = 0.6;
// GROVE-LOOK2 round 4: Grove bark under the canopy loses the sky the crowns hide near the camera too
// (shade() grove_light 3, frame::canopy_sky_ao_near). WGR_GROVE_BARK_CANOPY_AO=0 = off.
override grove_bark_canopy_ao: f32 = 1.0;
// GROVE-LOOK2 round 5: the Grove leaf grade (fs_gpu, Grove leaves and twig cards): linear gains on green
// texels. WGR_GROVE_LEAF_PALETTE="r,g,b" (default below), 0 = off (on = 0).
override grove_leaf_palette_on: f32 = 1.0;
override grove_leaf_palette_r: f32 = 0.33;
override grove_leaf_palette_g: f32 = 0.55;
override grove_leaf_palette_b: f32 = 0.38;
// GROVE-FROM-MEGAPLANTS S4 (design notes section 4): light a Grove leaf (near leaf piece or
// twig card) transmits to its far side is yellower than the light it reflects (Megaplants translucency tint 0.50,
// 0.42, 0.23). WGR_GROVE_TRANS_TINT="r,g,b" multiplies shade()'s back term, normalised to luminance 1 so the energy
// stays; unset or "0" = off (1, 1, 1). Proposed: 1,0.83,0.47.
override grove_trans_tint_r: f32 = 1.0;
override grove_trans_tint_g: f32 = 1.0;
override grove_trans_tint_b: f32 = 1.0;
// GROVE-FROM-MEGAPLANTS S4: WGR_GROVE_LEAF_THICKNESS (0..1, default 0 = off): a Grove NEAR leaf's transmission x
// mix(1, 1 - R, strength), R = the leaf `_nohq` red channel (grove-gen --leaf-thickness: midrib and veins thick,
// blade thin). Packs without the map hold R = 0 and are unchanged at any strength.
override grove_leaf_thickness: f32 = 0.0;
// GROVE-LOOK2 round 6: crown depth on the sky light of Grove leaves and twig cards seen from outside. The crown's
// core and underside (model-space position against the crown in far_normals bit 31) keep less of the ambient,
// faded in from GROVE_CROWN_DEPTH_NEAR to _FAR m from the camera: there the cards stand in for leaves whose
// leaf-on-leaf shadow the cascades no longer resolve, so a forest edge at 40-90 m read as one evenly lit shell.
// Inside GROVE_CROWN_DEPTH_NEAR (the near level, the look-up views) nothing changes, and near and mid take the
// same weight at the same distance (no step at the ~25 m hand-over). WGR_GROVE_CROWN_DEPTH = strength, 0 = off,
// 2 = debug view (crowned leaf/card sections red-yellow: green channel = ambient kept).
override grove_crown_depth: f32 = 0.8;
const GROVE_CROWN_DEPTH_NEAR: f32 = 22.0;
const GROVE_CROWN_DEPTH_FAR: f32 = 55.0;
// GROVE-BAKED-VIS (design notes section 11, grove-gen --baked-vis, bakedvis.rs): a Grove
// twig card or spray plate carries its crown self-visibility, baked from the tree's own leaves, in its texture UV's
// integer part -- AO and the sun fit V(L) = a + b_up L.y + b_out (L . r), r the horizontal unit vector from the crown
// axis to the card. WGR_GROVE_BAKED_VIS = exponent on both (default 2, cull.rs; 1 = as baked; 0 = off: the analytic crown terms
// grove_twig_crown_sun / _shell / grove_crown_depth light the card as before). 8 = debug view (red = sun visibility,
// green = AO). The UV is stripped in every vertex stage whatever the flag (grove_bv_decode), so a baked pack with
// the flag off draws as the same pack without the bake.
override grove_baked_vis: f32 = 0.0;
// FAR-FOREST-SI debug view (cull.rs WGR_SI_DEBUG): 1 magenta, 2 atlas albedo unlit, 3 coverage.
override si_debug: f32 = 0.0;
// FAR-FOREST-SI A/B lever (cull.rs WGR_SI_FOG): 1 = our fog over the impostor (default), 0 = their forest haze only.
override si_fog: f32 = 1.0;
// FAR-FOREST-SI mip bias (cull.rs WGR_SI_MIP_BIAS): theirs is -0.75, sharper than the footprint, the aliasing
// left to their TAA.
override si_mip_bias: f32 = -0.75;
#ifdef FAR_FOREST_SI
// FAR-FOREST-SI (WGR_FAR_FOREST_SI=1, default off): SmartImposter's far-tree shading, ported 1:1 from
// SamG-Coder/SmartImposter (MIT, @34d4cb1) -- main.rgen (direct, leaf transmission, impostor sheen, sky fill,
// forest haze), impostor.rchit (shortened normal, sky-visibility AO, transmission colour), shared.glsl treeTint.
// Their maths and constants; only the inputs are ours. Units: their sun E = (1, 0.92, 0.8) x 4.6 lights
// alb / pi x E; ours lights alb x sun_diffuse, so E = sun_diffuse x pi and every constant radiance of theirs
// (sky fill, ground, haze colour) is scaled by k = lum(E) / lum(their E = 4.6 x (1, 0.92, 0.8)).
const SI_PI: f32 = 3.14159265;
fn si_lum(c: vec3<f32>) -> f32 { return dot(c, vec3<f32>(0.2126, 0.7152, 0.0722)); }
fn si_pcg(v: u32) -> u32 {
    let state = v * 747796405u + 2891336453u;
    let word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
    return (word >> 22u) ^ word;
}
// shared.glsl treeTint(seed, leafiness = 1). Seed: a ~7 m world cell (theirs is the plant's own seed; our far
// crowns come as forest-block instances and voxels, with no per-tree id).
fn si_tree_tint(xz: vec2<f32>) -> vec3<f32> {
    let c = bitcast<vec2<u32>>(vec2<i32>(floor(xz / 7.0)));
    let s = si_pcg((c.x * 7919u) ^ si_pcg(c.y + 0x51ed27u));
    let h1 = f32(s & 0xFFFFu) / 65535.0;
    let h2 = f32(s >> 16u) / 65535.0;
    return mix(vec3<f32>(0.82, 1.0, 0.70), vec3<f32>(1.18, 1.02, 0.62), h1) * mix(0.78, 1.18, h2);
}
// alb: leaf albedo (linear); n: unit normal; spread: |mean leaf normal| (impostor.rchit clamps it to >= 0.2);
// dir: view ray (camera -> point); sh: sun visibility (their traced shadow); sky_vis: impostor.rchit skyVis;
// t: hit distance (m). Returns the radiance in our units (our fog goes on top, in place of their haze).
fn si_far_crown(alb_in: vec3<f32>, xz: vec2<f32>, n: vec3<f32>, spread: f32, dir: vec3<f32>, sh: f32,
                sky_vis: f32, t: f32) -> vec3<f32> {
    let E = frame.sun_diffuse.rgb * SI_PI;
    let L = normalize(-frame.sun_dir_world.xyz);
    let alb = alb_in * si_tree_tint(xz);
    let ns = n * clamp(spread, 0.2, 1.0); // impostor.rchit: pl.n = n * spread
    let ndl = dot(ns, L);
    let ndl_dir = dot(n, L);
    var direct = alb / SI_PI * E * max(ndl, 0.0) * sh;
    // leaf transmission, impostor lobe; trans = alb x species trans (renderer.rs 0.33 x translucency_tint 0.5)
    let trans = alb * (0.33 * 0.5);
    direct += trans * 2.0 / SI_PI * E * (0.25 * (1.0 - ndl_dir)) * sh;
    // impostor sheen (IMP_SHEEN 1.05): Fresnel of the view / sun geometry
    let V = -dir;
    let VdH = max(dot(V, normalize(L + V)), 0.0);
    let F = 0.04 + 0.96 * pow(1.0 - VdH, 5.0);
    direct += E * (1.05 * F / (8.0 * SI_PI)) * sh;
    // sky fill: their ground-to-sky structure by the shortened normal's y with OUR sky's radiance (as the
    // impostors, si_shade); their constant (0.13, 0.20, 0.36) x k was a blue lift on every shaded texel.
    // impostor AO = a x mix(0.7, 1, skyVis) (a: baked AO, 1 here)
    let amb = mix(sky_irradiance(vec3<f32>(0.0, -1.0, 0.0)), sky_irradiance(vec3<f32>(0.0, 1.0, 0.0)),
                  ns.y * 0.5 + 0.5) * frame.sun_ambient.w;
    let ao = mix(0.7, 1.0, clamp(sky_vis, 0.0, 1.0));
    // their forest haze is left to our fog (applied by the caller), as for the impostors
    return direct + alb * amb * ao;
}
#endif
#ifdef FAR_FOREST_ANY
// FAR-FOREST look constants (fs_gpu_body; SmartImposter port, MIT SamG-Coder). Mirrored in forest_vox/vox.wgsl.
const FF_NEAR: f32 = 110.0;
const FF_FAR: f32 = 170.0;
const FF_HUE_TINT: vec3<f32> = vec3<f32>(1.2, 1.1, 0.6);
const FF_SKY_FILL: f32 = 0.6;
const FF_GAP_AO: f32 = 0.45;
const FF_SUN_GAIN: f32 = 1.6;
// SmartImposter shared.glsl treeTint() divided by its mean (1.0, 1.01, 0.66) x 0.98: the spread alone.
fn ff_crown_vary(xz: vec2<f32>) -> vec3<f32> {
    let c = bitcast<vec2<u32>>(vec2<i32>(floor(xz / 7.0)));
    let s = grove_season_mix(c.x * 7919u ^ grove_season_mix(c.y + 0x51ed27u));
    let h1 = f32(s & 0xffffu) / 65535.0;
    let h2 = f32(s >> 16u) / 65535.0;
    let t = mix(vec3<f32>(0.82, 1.0, 0.70), vec3<f32>(1.18, 1.02, 0.62), h1) * mix(0.78, 1.18, h2);
    return t / (vec3<f32>(1.0, 1.01, 0.66) * 0.98);
}
#endif
// (uv stripped of its code, vec4(AO, a, b_up, b_out)); x < 0 = no code on this vertex
struct GroveBv {
    uv: vec2<f32>,
    v: vec4<f32>,
};
fn grove_bv_decode(uv: vec2<f32>, flags: u32) -> GroveBv {
    var r: GroveBv;
    r.uv = uv;
    r.v = vec4<f32>(-1.0);
    if (uv.x > 2.5 && (flags & SECTION_GROVE_TWIG) != 0u) {
        let c = floor((uv - vec2<f32>(0.5)) * 0.5);
        r.uv = uv - 2.0 * c - vec2<f32>(1.0);
        let cu = u32(max(c.x - 1.0, 0.0));
        let cv = u32(max(c.y - 1.0, 0.0));
        r.v = vec4<f32>(f32(cu >> 4u) / 15.0, f32(cu & 15u) / 15.0, f32(cv >> 4u) / 7.5 - 1.0, f32(cv & 15u) / 7.5 - 1.0);
    }
    return r;
}
// The baked card's crown_ao varying: 2 + 2 x round(AO x 255) + sun visibility x 0.99 (both constant per card, so the
// interpolated value keeps its integer part); every other value stays below 1.5 (grove_baked_split).
fn grove_baked_pack(sun: f32, ao: f32) -> f32 {
    return 2.0 + 2.0 * round(clamp(ao, 0.0, 1.0) * 255.0) + clamp(sun, 0.0, 1.0) * 0.99;
}
// (sun, AO); AO < 0 = not a baked card (x = the crown_ao as it was)
fn grove_baked_split(raw: f32) -> vec2<f32> {
    if (raw < 1.5) { return vec2<f32>(raw, -1.0); }
    let q = floor(raw * 0.5) - 1.0;
    return vec2<f32>(clamp((raw - 2.0 * (q + 1.0)) / 0.99, 0.0, 1.0), q / 255.0);
}
// LEAF-SHADE (WGR_LEAF_SHADE=1, default 0 = off): two cheap leaf-look terms for every retained
// canopy (stock OFP trees, forest blocks, hedges, SW Vegetation trees):
//  * per-TREE colour variation (+-9 % value, a small yellow/blue lean) for canopies that do not
//    already carry the BRANCH-WIND per-tree tint -- a forest block's trees each by their own crown
//    centre, any other plant by its instance -- so a wood of one model stops reading as copies;
//  * leaf UNDERSIDES: where the crown normal faces down (the leaves seen from below), a paler,
//    yellower tint, as a real leaf's lower surface is (lighter, waxier, less chlorophyll).
// Colour only: no new taps, no varyings (the tint bucket rides in is_veg's upper bits).
override leaf_shade: f32 = 0.0;
// RFG-197: a native crown's occlusion darkens its AMBIENT only, as Reforger's does (Workbench,
// MatPBRTreeCrown Geometry/Ellipsoid AO: "affects ambient only", reforger-workbench-measurements).
// Applied to the albedo it also dimmed every sunlit leaf tip; with the native sky lifted to half
// the sun (RFG-196) that flattened whole crowns. 0 = the old albedo multiply (WGR_CROWN_AO_AMBIENT=0).
// MEASURED OFF BY DEFAULT: ambient-only made forestOwner +1.60 EV vs +0.91 on the albedo (same
// transmission), treeNear +0.70 vs +0.41 -- our baked/volume occlusion is weaker than Reforger's,
// and on the albedo it stands in for the crown self-shadowing we do not yet render.
// WGR_CROWN_AO_AMBIENT=1 selects ambient-only.
override crown_ao_ambient: f32 = 0.0;
const FAR_LOD_NORMAL_NEAR: f32 = 20.0;
const FAR_LOD_NORMAL_FAR: f32 = 80.0;

// FAR-FOREST-NTC: Reforger's far crown card (MatPBRTreeCrown `*_atlas_MLOD.emat`, game data) sets
// `NormalsToCamera 1` with `FarLODDistanceOffset 40` / `FarLODHeightOffset 6`: the card's normals
// radiate from a point 40 m BEHIND the crown (seen from the camera) and 6 m up, so the whole crown
// shades as one view-facing rounded mass -- no per-card sun glints, no lime caps on the sun-facing
// top cards. RFG-181/185 do this for native crowns; this is the same field for a Grove twig-card
// tree's ONE crown centre (crown, camera-relative), eased in over 90..150 m so the near leaves the
// Grove look owns (0-90 m) are untouched. Strength = grove_far_card_normals (0 = no-op).
const GROVE_FAR_NTC_NEAR: f32 = 90.0;
const GROVE_FAR_NTC_FAR: f32 = 150.0;
const GROVE_FAR_NTC_BEHIND: f32 = 40.0;
const GROVE_FAR_NTC_UP: f32 = 6.0;
fn grove_far_card_normal(n: vec3<f32>, world_pos: vec3<f32>, crown: vec3<f32>) -> vec3<f32> {
    if (grove_far_card_normals <= 0.0) {
        return n;
    }
    let cd = length(crown);
    let w = smoothstep(GROVE_FAR_NTC_NEAR, GROVE_FAR_NTC_FAR, cd) * clamp(grove_far_card_normals, 0.0, 1.0);
    if (w <= 0.0 || cd < 1e-3) {
        return n;
    }
    let origin = crown + crown / cd * GROVE_FAR_NTC_BEHIND + vec3<f32>(0.0, GROVE_FAR_NTC_UP, 0.0);
    let d = world_pos - origin;
    let dl = length(d);
    if (dl < 1e-3) {
        return n;
    }
    return normalize(mix(n, d / dl, w));
}

// InstanceGpu / RecordGpu / SectionMaterialGpu (cull.rs). conform0/1/2 is the terrain-conform
// plane (WgrDraw3D::conform* parity); conform2.z = mode (0 rigid, 1 ForestPlain plane, 2
// per-vertex ClipLand SurfaceY with conform0.x = bcSurfaceY).
struct Instance {
    world: mat4x4<f32>,
    center: vec4<f32>,
    model: u32,
    flags: u32,
    cull_radius: u32, // used by the cull compute only, not this VS
    _pad: u32,
    conform0: vec4<f32>,
    conform1: vec4<f32>,
    conform2: vec4<f32>,
};
struct Record {
    instance: u32, // bits 0-23 the instance; 24-31 the LOD-TIMED-FADE tag (cull.wgsl timed_tag)
    section: u32,
};
// LOD-TIMED-FADE (cull.wgsl lod_timed): the VS hands the whole tagged word to the FS as `model_id`, so
// the FS can recover the instance (its model, and a `lodfade` block's fade-cell state) and the tag.
const TIMED_INST_MASK: u32 = 0xFFFFFFu;
fn retained_model(tagged: u32) -> u32 {
    return instances[tagged & TIMED_INST_MASK].model;
}
struct SectionMaterial {
    emissive: vec4<f32>,
    ambient: vec4<f32>,
    diffuse: vec4<f32>,
    specular: vec4<f32>, // w = specular power
    texture_slot: u32,
    sampler_idx: u32,
    alpha_ref: f32,
    // SMDI (or a family equivalent), 0 = none. Slot 0 is the white fallback, so this must be
    // tested rather than sampled blind: white would read as maximum specular everywhere,
    // which is the blowout the flat constant was scaled down to avoid.
    specular_slot: u32,
    // RVMAT Stage1, 0 = none. Same reason as specular_slot: slot 0 is the white fallback,
    // which would decode to a normal leaning hard in +X and light every surface wrongly.
    normal_slot: u32,
    // Multi's blend mask (0 = not layered) and its three further layer colours.
    mask_slot: u32,
    layer_slot: array<u32, 3>,
    // Per-section flags, carried over the ABI in WgrModelSection::flags. Bit 0 =
    // SECTION_REFLECTIVE (DZ-003). Occupies the first of the three explicit pad words.
    flags: u32,
    // MAT-048: the further layers' OWN normal maps (RVMAT Stage12/13/14), 0 = this layer
    // keeps layer 0's normal. Sampled at layer_uv[i + 1], its colour's transform.
    layer_normal_slot: array<u32, 3>,
    // Explicit, because WGSL would insert this padding itself to 16-align layer_uv while
    // Rust would not, and the silent disagreement corrupts every later field.
    _pad_layer0: u32,
    _pad_layer1: u32,
    _pad_layer2: u32,
    // Per layer, layer 0 at index 0: (scale_u, scale_v, offset_u, offset_v).
    layer_uv: array<vec4<f32>, 4>,
    // RFG-072: per layer, layer 0 at index 0: the LINEAR colour multiplier on the layer's
    // tile (Enfusion `Color_N`); identity for every other material.
    layer_colour: array<vec4<f32>, 4>,
    // Enfusion's per-material normal-map intensity (`NormalPower`): multiplier on the
    // decoded tangent-space XY, renormalised after. 1.0 = no-op default. Trailing
    // scalar with explicit pads so the array stride stays 16 on both sides (272).
    normal_power: f32,
    // RFG-181: Enfusion NormalsToCamera (bit 15 on, 0-14 distance dm, 16-31 height dm i16).
    far_normals: u32,
    _pad_np1: u32,
    _pad_np2: u32,
    // Crown self-occlusion volume (xyz = trunk-axis centre in model space,
    // w = intensity 0 = off; second lane x = height reserved, y = radius).
    crown_ao_p0: vec4<f32>,
    crown_ao_p1: vec4<f32>,
    native_pbr_scales: vec4<f32>,
    layer_mask: array<vec4<f32>, 3>,
    srgb_bcr_slots: vec4<u32>,
    global_normal_uv: vec4<f32>,
    detail_normal_strength: vec4<f32>,
    global_overlay: vec4<f32>,
    // OFP-MATERIALS: x = pack4x8unorm(roughness, metal, reflectance, derive), y = family | flags |
    // aoStrength << 16 | valid << 31 (OfpMaterial.hpp), zw reserved. Zero = no OFP material.
    ofp_pbr: vec4<u32>,
};

@group(1) @binding(0) var<storage, read> instances: array<Instance>;
@group(1) @binding(1) var<storage, read> records: array<Record>;
@group(1) @binding(2) var<storage, read> section_materials: array<SectionMaterial>;
// Per-tree crown centres (MODEL space, .xyz; .w unused), foliage-translucency-plan.md §9 Approach
// A. A merged forest mesh has one meaningless inst.center, so each forest vertex indexes this
// table (via its conform word) for its own tree's radial-normal centre. Register-once (cull.rs).
@group(1) @binding(3) var<storage, read> crown_centres: array<vec4<f32>>;
// Per-model BAKED sky visibility (LIT-020 Stage 2, docs/interior-sky-visibility-plan.md §3c).
// `sky_volume_meta` holds two vec4s per model — (bbox_min.xyz, first voxel index) and
// (bbox_max.xyz, 1 when a volume exists) — and `sky_volume_data` is every model's volume
// concatenated, x-major.
//
// A flat buffer with manual trilinear rather than a 3D texture: a 3D texture caps at 2048 on its
// largest axis (~128 models at 16 voxels deep) and R8Unorm 3D storage is not a core format. Eight
// fetches is a small price for a term that only modulates ambient.
@group(1) @binding(4) var<storage, read> sky_volume_meta: array<vec4<f32>>;
@group(1) @binding(5) var<storage, read> sky_volume_data: array<vec4<f32>>;
// DZ-003 -- Sky's reflection environment map (equirect, LINEAR radiance) and its sampler
// (U wraps across the azimuth seam, V clamps at the poles). The same view water reflects.
// Sampled only by sections whose material set SECTION_REFLECTIVE; a 1x1 dummy is bound
// until Sky lends the real view, so the binding is always valid.
@group(1) @binding(6) var sky_env: texture_2d<f32>;
@group(1) @binding(7) var sky_env_samp: sampler;

// SectionMaterial.flags bit 0 (WgrModelSection::flags / WGR_MODEL_SECTION_REFLECTIVE):
// this surface is reflective. Set for DayZ's CalmWater family and nothing else -- water
// whose authored colour is RGB (10,14,17) and whose whole appearance is the reflection.
const SECTION_REFLECTIVE: u32 = 1u;
// OFP-MATERIALS: SectionMaterial::ofp_pbr.y bits (OfpMaterial.hpp kFlag*).
const OFP_OWN_MAP: u32 = 256u;        // the SMDI lane holds the replacement's own map: R AO, G roughness
const OFP_ORM: u32 = 512u;            // ... in glTF ORM layout (B metal) rather than ARH (B/A height)
const OFP_AO_IN_ALBEDO: u32 = 1024u;  // the albedo has that AO multiplied in already: it occludes the specular only
const OFP_VALID: u32 = 2147483648u;
// GGX-ALL: the REFLECT class id shading.wgsl takes as "every other surface, one GGX BRDF".
const GGX_ALL_CLASS: f32 = 14.0;
// SectionMaterial.flags bit 1 (WGR_MODEL_SECTION_NIGHT_EMITTER): a recognised light fixture,
// whose emissive is real radiance and is exempt from the `emissive_night` fade.
const SECTION_NIGHT_EMITTER: u32 = 2u;
// TUNNEL-GLOW (WGR_MODEL_SECTION_SHINING_GLOW): a legacy shining face -- lamp glass, signal lamps.
// Emits HDR at night and under the ground (so bloom can find it), nothing by day.
const SECTION_SHINING_GLOW: u32 = 65536u;
const SHINING_GLOW_GAIN: f32 = 12.0;
// TUNNEL-LAMPGLASS (WGR_MODEL_SECTION_LIGHT_GLOW_UNDERGROUND): an RVMAT light-fixture face
// (`\lights\`, `\lamps\`, runway/warning lights -- StaticEmitterRadianceTarget < 1, not a window).
// Its emissive is capped at the family target (0.08 / 0.015, sRGB-coded: ~0.007 linear), which is
// right in the open but leaves lamp glass dark in a tunnel; under the ground it is lifted to the
// shining-face peak (SHINING_GLOW_GAIN x 0.5), by the cave rule, so it glows and blooms like one.
const SECTION_LIGHT_GLOW_UNDERGROUND: u32 = 536870912u; // bit 29: 16-19 forest-snow atlas, 26-28 GROVE-SEASONS
// SectionMaterial.flags bit 2 (WGR_MODEL_SECTION_MASK_UV1): the Multi mask stage's TexGen names
// uvSource "tex1", so it is sampled with the second UV set. This is the norm in the BI corpora
// (walls_l3.rvmat: TexGen4 tex1, every layer TexGen tex); sampling the mask with the tiling uv
// painted its plaster/dirt/metal regions as rectangles across the wall.
const SECTION_MASK_UV1: u32 = 4u;
// SectionMaterial.flags bit 3 (WGR_MODEL_SECTION_NORMAL_RG, RFG-047): this section's normal
// map is an Enfusion `_NMO` uploaded COMPRESSED (BC5 or BC7), so its x/y live in (r, g), not
// in the DXT5nm (a, g). While these textures were decoded to 32-bit, RFG-045 copied R into A
// on the CPU and this shader never had to know; a compressed upload has no CPU-side pixel to
// write, so the convention rides here instead. Clear for every PAA `_nohq` and for a decoded
// `_NMO`, both of which keep the (a, g) read.
const SECTION_NORMAL_RG: u32 = 8u;
const SECTION_NATIVE_PBR_PREVIEW: u32 = 64u;
const SECTION_NO_OBJECT_SNOW: u32 = 128u;
const SECTION_FOREST_INTERIOR: u32 = 8192u; // WGR_MODEL_SECTION_FOREST_INTERIOR
const SECTION_GROVE_TWIG: u32 = 4096u;      // WGR_MODEL_SECTION_GROVE_TWIG (GROVE-TWIG-FIX)
// WGR_MODEL_SECTION_GROVE_LEAF (GROVE-LOOK2): Grove's OPAQUE leaf pieces (`--near-leaves`). They are leaves
// with no alpha test, so every leaf-lighting gate below that reads "a vegetation cutout" as alpha_ref > 0
// asks section_is_leaf() instead. The alpha test, the prepass, the snow and the sway stay on alpha_ref.
const SECTION_GROVE_LEAF: u32 = 16777216u;
// WGR_MODEL_SECTION_GROVE_BARK (GROVE-LOOK2): Grove bark, which takes the canopy's downwelling light
// (shade() grove_light 2, GROVE-REVIEW-FABLE step 3).
const SECTION_GROVE_BARK: u32 = 33554432u;
fn section_is_leaf(alpha_ref: f32, flags: u32) -> bool {
    return alpha_ref > 0.0 || (flags & SECTION_GROVE_LEAF) != 0u;
}
const SECTION_BARK_POM: u32 = 16384u;       // WGR_MODEL_SECTION_BARK_POM
// SectionMaterial.flags bit 5 (WGR_MODEL_SECTION_GLOBALNMO_UV1): the global
// normal map (`UVSrcGlobNormal "UV set 2"`) is painted in the object's own
// unwrap, so it is sampled with uv1, unscaled -- the tiling transform belongs
// to the colour tile, not to the global map.
const SECTION_GLOBALNMO_UV1: u32 = 32u;

// Equirect lookup into the sky reflection env map. Copied from water.wgsl's sky_env_sample
// rather than reinvented, so both consumers agree with fs_sky_env's convention in sky.wgsl:
// u = azimuth (atan2(z, x)/2pi + 0.5, U-wrapped), v = 0 at zenith .. 1 at nadir (acos(y)/pi).
// `dir` is a world-space direction; the result is LINEAR radiance, which is why the caller
// only applies it on the HDR path.
// RFG-072: wear a layer tile in its `Color_N`. The tile arrives sRGB-encoded (the albedo
// formats are Unorm and shade() decodes them), and the colour is a LINEAR multiplier --
// RFG-071 measured multiplying in gamma at 0.656x the authored bake against 1.29x in
// linear -- so on the HDR path the sample is decoded, scaled and re-encoded here. The
// gamma-naive LDR path multiplies as-is, which is the only arithmetic it has.
fn tint_albedo(c: vec3<f32>, k: vec3<f32>) -> vec3<f32> {
    if (linear > 0.5) {
        let lin = srgb_to_linear(c) * k;
        let lo = lin * 12.92;
        let hi = 1.055 * pow(max(lin, vec3<f32>(0.0)), vec3<f32>(1.0 / 2.4)) - 0.055;
        return select(hi, lo, lin <= vec3<f32>(0.0031308));
    }
    return c * k;
}

// RFG-118: GlobalMCRMode. Overlay: the map's dark half darkens with OverlayBlackPower and its
// light half lightens with OverlayWhitePower (0.5 neutral) -- the same blend the linear preview
// (native_pbr_global_overlay) uses, here on encoded colour. Multiply: a straight product.
fn global_mcr_apply(base: vec3<f32>, mcr: vec3<f32>, powers: vec2<f32>, multiply: bool) -> vec3<f32> {
    if (multiply) { return base * mcr; }
    let strength = select(vec3<f32>(powers.y), vec3<f32>(powers.x), mcr < vec3<f32>(0.5));
    let q = clamp(vec3<f32>(0.5) + (mcr - vec3<f32>(0.5)) * strength, vec3<f32>(0.0), vec3<f32>(1.0));
    let low = 2.0 * base * q;
    let high = vec3<f32>(1.0) - 2.0 * (vec3<f32>(1.0) - base) * (vec3<f32>(1.0) - q);
    return select(low, high, q > vec3<f32>(0.5));
}

#ifdef NATIVE_PBR_PREVIEW
const SECTION_NATIVE_PBR_SRGB: u32 = 256u;
const SECTION_NATIVE_PBR_NORMALS: u32 = 512u;
const SECTION_NATIVE_PBR_LAYER_AO: u32 = 2048u;
fn native_pbr_layer_ao(alpha: f32, scale: f32) -> f32 {
    // Clamp each contributor before composition; clamping the weighted sum
    // permits an over-range layer to brighten unrelated layers.
    return clamp(alpha * scale, 0.0, 1.0);
}
fn native_pbr_normal_rg(rg: vec2<f32>) -> vec2<f32> {
    return select(rg, vec2<f32>(rg.x, 1.0 - rg.y), matdbg_flag(MATDBG_INVERT_NORMAL_Y));
}
// Decode each detail normal at its own intensity before ordered interpolation.
// Do not normalize here: strong detail vectors and overlapping mask weights
// must retain their relative lengths until the final world-space normal.
fn native_pbr_detail_normal(rg: vec2<f32>, strength: f32) -> vec3<f32> {
    let xy = (rg * 2.0 - vec2<f32>(1.0)) * strength;
    return vec3<f32>(xy, sqrt(1.0 - clamp(dot(xy, xy), 0.0, 1.0)));
}

fn native_pbr_global_normal(rg: vec2<f32>, strength: f32) -> vec3<f32> {
    let xy = (rg * 2.0 - vec2<f32>(1.0)) * strength;
    return vec3<f32>(xy, sqrt(1.00001001358 - clamp(dot(xy, xy), 0.0, 1.0)));
}

// Shortest-arc rotation carries the global perturbation onto the detail normal.
// Qualification restricts the global map to its forward hemisphere. The frame
// remains the renderer's derivative frame; no authored tangent stream is implied.
fn native_pbr_composed_normal(geo: vec3<f32>, tangent: vec3<f32>, bitangent: vec3<f32>,
                              global_ts: vec3<f32>, detail_ts: vec3<f32>) -> vec3<f32> {
    let global_world = normalize(tangent * global_ts.x + bitangent * global_ts.y + geo * global_ts.z);
    let detail_world = tangent * detail_ts.x + bitangent * detail_ts.y + geo * detail_ts.z;
    let axis = cross(geo, global_world);
    let rotated = detail_world + cross(axis, detail_world) +
        cross(axis, cross(axis, detail_world)) / max(1.0 + dot(geo, global_world), 1.0e-5);
    let length2 = dot(rotated, rotated);
    if (length2 > 1.0e-8) { return rotated * inverseSqrt(length2); }
    return geo;
}

#ifdef NATIVE_PBR_TANGENTS
const SECTION_NATIVE_PBR_TANGENTS: u32 = 1024u;
fn native_pbr_valid_axis(v: vec3<f32>) -> bool {
    return dot(v,v) > 1e-12 && all(abs(v) < vec3<f32>(1e10));
}
fn native_pbr_authored_frame(m: mat3x3<f32>, t: vec3<f32>, b: vec3<f32>, n: vec3<f32>) -> mat3x3<f32> {
    let wt = m*t;
    let wb = m*b;
    let wn = m*n;
    if (abs(dot(m[0], cross(m[1],m[2]))) > 1e-12 && native_pbr_valid_axis(wt) &&
        native_pbr_valid_axis(wb) && native_pbr_valid_axis(wn)) {
        return mat3x3<f32>(normalize(wt), normalize(wb), normalize(wn));
    }
    return mat3x3<f32>(vec3<f32>(0.0),vec3<f32>(0.0),vec3<f32>(0.0));
}
// Authored axes are normalized at vertices, then interpolated independently.
// Keep that frame shape, including mirrored B and the interpolated N length.
fn native_pbr_authored_composed_normal(geo: vec3<f32>, t: vec3<f32>, b: vec3<f32>,
                                       global_ts: vec3<f32>, detail_ts: vec3<f32>) -> vec3<f32> {
    let global_world = normalize(t * global_ts.x + b * global_ts.y + geo * global_ts.z);
    let detail_world = t * detail_ts.x + b * detail_ts.y + geo * detail_ts.z;
    let d = max(1.0 + dot(geo, global_world), 1e-5);
    let scale = inverseSqrt(2.0 * d);
    let q = cross(geo, global_world) * scale;
    let w = d * scale;
    let rotated = (w*w - dot(q,q)) * detail_world + 2.0 * q * dot(q,detail_world) +
                  2.0 * w * cross(q,detail_world);
    if (native_pbr_valid_axis(rotated)) { return normalize(rotated); }
    return normalize(geo);
}
#endif

// Hardware sRGB views decode before filtering. Keep their samples linear for
// tint and layer mixing; encode once only at the existing shade() boundary.
#ifdef NATIVE_PBR_GLOBAL_OVERLAY
// Linear overlay data is applied to composed layers. RGB has independent
// dark/light powers; alpha directly overlays roughness without those powers.
fn native_pbr_global_overlay(base: vec4<f32>, data: vec4<f32>, powers: vec2<f32>) -> vec4<f32> {
    let strength = select(vec3<f32>(powers.y), vec3<f32>(powers.x), data.rgb < vec3<f32>(0.5));
    let rgb = clamp(vec3<f32>(0.5) + (data.rgb - vec3<f32>(0.5)) * strength, vec3<f32>(0.0), vec3<f32>(1.0));
    let q = vec4<f32>(rgb, data.a);
    let low = 2.0 * base * q;
    let high = vec4<f32>(1.0) - 2.0 * (vec4<f32>(1.0) - base) * (vec4<f32>(1.0) - q);
    return select(low, high, q > vec4<f32>(0.5));
}
#endif
fn native_pbr_encode_albedo(c: vec3<f32>) -> vec3<f32> {
    let lo = c * 12.92;
    let hi = 1.055 * pow(max(c, vec3<f32>(0.0)), vec3<f32>(1.0 / 2.4)) - 0.055;
    return select(hi, lo, c <= vec3<f32>(0.0031308));
}
#endif

const ENV_TWO_PI: f32 = 6.28318530718;
fn sky_env_sample(dir: vec3<f32>) -> vec3<f32> {
    let u = 0.5 + atan2(dir.z, dir.x) / ENV_TWO_PI;
    let v = acos(clamp(dir.y, -1.0, 1.0)) / (ENV_TWO_PI * 0.5);
    return textureSampleLevel(sky_env, sky_env_samp, vec2<f32>(u, v), 0.0).rgb;
}

// Schlick, with the air/water normal-incidence reflectance. 0.02 is the dielectric constant
// for water and is the same value water.wgsl's godot_water_fresnel mixes toward; DayZ's own
// FresnelRange is parsed but not carried across the ABI (see MaterialIsReflective in
// EngineWgpu.cpp), and Chernarus's water rvmats declare no value at all.
const ENV_F0: f32 = 0.02;
fn env_fresnel(cos_view_normal: f32) -> f32 {
    let c = clamp(1.0 - cos_view_normal, 0.0, 1.0);
    let c2 = c * c;
    return ENV_F0 + (1.0 - ENV_F0) * (c2 * c2 * c);
}

// DZ-005 -- the world-space water ripple. Verbatim twin of shader3d.wgsl's copy.
//
// DayZ water CANNOT be normal-mapped through its mesh UV, and that is measured on the shipped
// meshes rather than inferred: all 185 Enoch pond meshes carry UV (0,0) at EVERY vertex, so the
// cotangent frame below degenerates (frame_scale2 == 0) and the normal map was never applied at
// all; the 804 river meshes carry one wildly anisotropic set -- ~20,740 m per unit u along the
// flow against ~57.6 m per unit v across it -- so a 1024-wide map spans about 1.7 texels over a
// 50 m quad along the river. Both surfaces therefore read as glass.
//
// The `.emat` says how it is meant to be addressed instead. `NormalMapping 0.1` on both
// enoch_river.emat and enoch_pond.emat is a WORLD-space frequency: one tile per 10 m. That is
// also why the authoring tool never needed real UVs on these quads.
//
// Periods/powers are the authored values (`NormalMapping`, `NormalPower`). The second octave is
// this renderer's, at a deliberately non-integer ratio so the 10 m tile does not read as a grid.
const WATER_RIPPLE_PERIOD_A: f32 = 10.0;
const WATER_RIPPLE_PERIOD_B: f32 = 3.3;
const WATER_RIPPLE_POWER_A: f32 = 1.55;
const WATER_RIPPLE_POWER_B: f32 = 0.80;

// The still-water drift: the two octaves crawl in DIFFERENT directions at different speeds,
// which is the standard way two scrolling normal maps animate calm water without the whole
// surface reading as one rigid sheet sliding sideways. Slow on purpose -- ponds author
// `WindInfl 0.2` and `TimeMul 0.7` and nothing else, so a pond ripples, it does not flow.
//
// Directions are unit vectors; speeds are metres per second of engine time. A river's own
// flow, read from its `WaterStreamMap`, is NOT this and is not implemented -- see the report.
const WATER_DRIFT_DIR_A: vec2<f32> = vec2<f32>(0.8, 0.6);
const WATER_DRIFT_DIR_B: vec2<f32> = vec2<f32>(-0.5547, 0.8321);
const WATER_DRIFT_SPEED_A: f32 = 0.12;
const WATER_DRIFT_SPEED_B: f32 = 0.075;

// The per-octave uv scroll for a still surface at time `t`.
//
// NEGATIVE: sampling at `uv - d` makes the pattern appear shifted by `+d`, so travelling in
// `dir` means subtracting it. Divided by the period because the uv is world metres / period.
fn water_drift(dir: vec2<f32>, speed: f32, period: f32, t: f32) -> vec2<f32> {
    return -dir * (speed * t / period);
}

// One octave of the water normal map, sampled in world space, returned as a world-xz SLOPE.
//
// `samplers[0]` explicitly (linear, REPEAT on both axes) rather than the material's own
// sampler: an authored CLAMP would smear one edge texel across a whole lake once the uv is a
// world coordinate instead of a mesh one.
//
// textureSampleGrad, not textureSample: the gradients come from the world-position derivatives
// taken unconditionally at the top of the fragment, which both keeps the call legal inside this
// branch and gives a correct mip for a tiling frequency the mesh uv knows nothing about --
// without one, the far half of a river aliases into static.
fn water_octave(slot: u32, xz: vec2<f32>, cam_xz: vec2<f32>, dxz_dx: vec2<f32>, dxz_dy: vec2<f32>,
                period: f32, drift: vec2<f32>) -> vec2<f32> {
    let inv = 1.0 / period;
    // fract() on the camera's share keeps the uv small. The absolute world position reaches
    // 12.8 km on Enoch, and 12800/3.3 = 3879 leaves only ~5e-4 of a uv unit of f32 mantissa --
    // coarse enough to stair-step the ripple. The tile is periodic, so dropping whole tiles
    // changes nothing.
    let uv = xz * inv + fract(cam_xz * inv) + drift;
    let s = textureSampleGrad(textures[slot], samplers[0], uv, dxz_dx * inv, dxz_dy * inv);
    // DXT1 RGB, NOT the OFP NOHQ (X in alpha, Y in green) convention the tangent-space path
    // decodes. Measured on enoch_pond_nohq.edds and enoch_river_nohq.edds (byte-identical
    // 1024x1024 DXT1, 11 mips): alpha is a constant 255 and R/G/B carry a unit normal (mean
    // |2v-1| = 0.928, R/G both centred on 128 with a +-28/255 swing). Read as (a, g) those give
    // a constant (+1.00, -0.02) -- a normal tipped a full 90 degrees, identically everywhere,
    // which is an independent second reason this surface never rippled.
    return s.rg * 2.0 - vec2<f32>(1.0);
}

// The rippled shading normal for a reflective (CalmWater) fragment, or `geometric` unchanged
// when this world/material cannot supply one. `drift` is the per-octave uv scroll -- zero for a
// still surface, the flow term for a river.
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
    // These quads are horizontal, so the map's tangent X/Y ARE world X/Z and the slope becomes
    // a normal exactly the way water.wgsl builds its own: normalize(vec3(-sx, 1, -sy)). The up
    // axis takes the geometric normal's sign so a quad wound face-down keeps facing down.
    let up = select(-1.0, 1.0, geometric.y >= 0.0);
    return normalize(vec3<f32>(-slope.x, up, -slope.y));
}

// The reflective term itself, shared verbatim with shader3d.wgsl's copy. `world_pos` is
// CAMERA-RELATIVE, so the camera sits at the origin and the view vector is just -world_pos.
//
// Gated on `linear` by the caller: the env map holds linear radiance that routinely exceeds
// 1.0, and adding it to a non-HDR target would clip to white rather than reflect.
//
// `fog` is frame::fog_factor (1 = clear, 0 = fully fogged). shade() has already dissolved
// the surface into the fog by the time this runs, so the reflection is faded by the same
// amount rather than painted crisply on top of a fogged-out lake.
fn env_reflection(shaded: vec3<f32>, normal: vec3<f32>, world_pos: vec3<f32>, fog: f32) -> vec3<f32> {
    let view_dir = normalize(-world_pos);
    // Face the normal at the viewer first. A water quad whose winding puts its normal
    // downward would otherwise reflect straight into the nadir and read as a dark blotch,
    // which is the exact artefact this term exists to remove.
    let n = select(-normal, normal, dot(normal, view_dir) >= 0.0);
    let cos_view_normal = clamp(dot(n, view_dir), 0.0, 1.0);
    let reflect_dir = reflect(-view_dir, n);
    let env = sky_env_sample(reflect_dir);
    // Sinkhole W1b: a cave mirrors no sky -- the reflected environment is daylight, faded like the rest.
    let daylight = cave_daylight(world_pos + frame.cam_pos.xyz);
    return mix(shaded, env, env_fresnel(cos_view_normal) * clamp(fog, 0.0, 1.0) * daylight);
}

// Volume dimensions. Must match sky_bake::BakeSettings::default().dims — the one place a Rust
// value and its WGSL twin can silently disagree here, so a mismatch is a wrong-looking building
// rather than an error. Guarded by a field-order test on the Rust side.
const SKY_VOL_X: u32 = 32u;
const SKY_VOL_Y: u32 = 16u;
const SKY_VOL_Z: u32 = 32u;

// xyz = the direction the sky arrives from (model space), w = visibility.
fn sky_vol_fetch(base: u32, c: vec3<u32>) -> vec4<f32> {
    let i = base + c.x + c.y * SKY_VOL_X + c.z * SKY_VOL_X * SKY_VOL_Y;
    if (i >= arrayLength(&sky_volume_data)) {
        return vec4<f32>(0.0, 1.0, 0.0, 1.0);
    }
    return sky_volume_data[i];
}

// Trilinear tap of the volume, both channels at once.
fn sky_vol_sample(model: u32, model_pos: vec3<f32>) -> vec4<f32> {
    let m = model * 2u;
    if (m + 1u >= arrayLength(&sky_volume_meta) || sky_volume_meta[m + 1u].w < 0.5) {
        return vec4<f32>(0.0, 0.0, 0.0, 1.0);
    }
    let lo = sky_volume_meta[m].xyz;
    let hi = sky_volume_meta[m + 1u].xyz;
    let base = u32(sky_volume_meta[m].w);
    let dims = vec3<f32>(f32(SKY_VOL_X), f32(SKY_VOL_Y), f32(SKY_VOL_Z));
    // Half-voxel offset so samples sit on voxel CENTRES, where the bake evaluated them.
    let t = clamp((model_pos - lo) / max(hi - lo, vec3<f32>(1e-4)), vec3<f32>(0.0), vec3<f32>(1.0));
    let v = clamp(t * dims - vec3<f32>(0.5), vec3<f32>(0.0), dims - vec3<f32>(1.0));
    let i0 = vec3<u32>(floor(v));
    let i1 = min(i0 + vec3<u32>(1u), vec3<u32>(SKY_VOL_X - 1u, SKY_VOL_Y - 1u, SKY_VOL_Z - 1u));
    let f = v - floor(v);
    let c00 = mix(sky_vol_fetch(base, vec3<u32>(i0.x, i0.y, i0.z)), sky_vol_fetch(base, vec3<u32>(i1.x, i0.y, i0.z)), f.x);
    let c10 = mix(sky_vol_fetch(base, vec3<u32>(i0.x, i1.y, i0.z)), sky_vol_fetch(base, vec3<u32>(i1.x, i1.y, i0.z)), f.x);
    let c01 = mix(sky_vol_fetch(base, vec3<u32>(i0.x, i0.y, i1.z)), sky_vol_fetch(base, vec3<u32>(i1.x, i0.y, i1.z)), f.x);
    let c11 = mix(sky_vol_fetch(base, vec3<u32>(i0.x, i1.y, i1.z)), sky_vol_fetch(base, vec3<u32>(i1.x, i1.y, i1.z)), f.x);
    return mix(mix(c00, c10, f.y), mix(c01, c11, f.y), f.z);
}

// The baked incoming-sky direction at a model-space point, rotated to WORLD space, or a zero
// vector when the model has no volume. Unlike the five-direction per-frame steer, this is
// integrated over 41 directions and then trilinearly filtered, so it varies smoothly across a
// surface instead of jumping between a handful of discrete directions — which is what made the
// per-frame version produce hard shadow patches.
fn baked_sky_direction(model: u32, model_pos: vec3<f32>, rot: mat3x3<f32>) -> vec3<f32> {
    if (frame.skyvisc.x < 0.5) {
        return vec3<f32>(0.0);
    }
    let d = sky_vol_sample(model, model_pos).xyz;
    if (dot(d, d) < 1e-6) {
        return vec3<f32>(0.0);
    }
    return normalize(rot * d);
}

// Baked sky visibility at a MODEL-space position, trilinearly filtered. 1 (no darkening) when the
// model has no volume, which is also the correct answer while a bake is still pending.
fn baked_sky_visibility(model: u32, model_pos: vec3<f32>) -> f32 {
    if (frame.skyvisc.x < 0.5) {
        return 1.0;
    }
    let m = model * 2u;
    if (m + 1u >= arrayLength(&sky_volume_meta) || sky_volume_meta[m + 1u].w < 0.5) {
        return 1.0;
    }
    let vis = clamp(sky_vol_sample(model, model_pos).w, 0.0, 1.0);
    // strength blends toward the occluded result; floor keeps a sealed room playable, for the
    // same reason the per-frame path needs one — with the sun shadowed and no local lights, the
    // sky ambient is the only light in an OFP room.
    return max(1.0 - frame.skyvisc.y * (1.0 - vis), frame.skyvisc.z);
}

// RFG-LIGHT 2: the baked volume of the building this row stands in (Gfx3d::update_sky_hosts writes its
// slot + 1 into the row's `_pad`), sampled at the fragment in the HOST's model space. A Reforger room's
// doors, windows and furniture are separate models with no volume of their own; without this they read
// the open sky inside a dark shell. `ok` false = no host, the host has no volume, or the fragment lies
// outside the host's bake box (a stale link after a slot was reused). WGR_SKY_HOST=0 = off.
struct SkyHost {
    ok: bool,
    model: u32,
    pos: vec3<f32>,
    rot: mat3x3<f32>,
};
fn sky_host(tagged: u32, world_abs: vec3<f32>) -> SkyHost {
    var h: SkyHost;
    h.ok = false;
    h.model = 0u;
    h.pos = vec3<f32>(0.0);
    h.rot = mat3x3<f32>(vec3<f32>(1.0, 0.0, 0.0), vec3<f32>(0.0, 1.0, 0.0), vec3<f32>(0.0, 0.0, 1.0));
#ifndef DISABLE_SKY_HOST
    if (frame.skyvisc.x < 0.5) {
        return h;
    }
    let link = instances[tagged & TIMED_INST_MASK]._pad;
    if (link == 0u || link - 1u >= arrayLength(&instances)) {
        return h;
    }
    let host = instances[link - 1u];
    if (host.model == 0xFFFFFFFFu) {
        return h;
    }
    let m = host.model * 2u;
    if (m + 1u >= arrayLength(&sky_volume_meta) || sky_volume_meta[m + 1u].w < 0.5) {
        return h;
    }
    let c0 = host.world[0].xyz;
    let c1 = host.world[1].xyz;
    let c2 = host.world[2].xyz;
    let rel = world_abs - host.world[3].xyz;
    let p = vec3<f32>(dot(rel, c0) / max(dot(c0, c0), 1e-12), dot(rel, c1) / max(dot(c1, c1), 1e-12),
                      dot(rel, c2) / max(dot(c2, c2), 1e-12));
    let lo = sky_volume_meta[m].xyz;
    let hi = sky_volume_meta[m + 1u].xyz;
    if (any(p < lo) || any(p > hi)) {
        return h;
    }
    h.ok = true;
    h.model = host.model;
    h.pos = p;
    h.rot = mat3x3<f32>(c0, c1, c2);
#endif
    return h;
}

@group(2) @binding(0) var textures: binding_array<texture_2d<f32>>;
@group(3) @binding(0) var samplers: binding_array<sampler, 8>;

// AST-012A -- GPU MIP FEEDBACK. One word per bindless texture slot, holding the FINEST mip any
// fragment asked of that slot this frame. Residency has until now been decided from CPU-side
// camera distance, which cannot tell a wall filling the screen from the same wall seen edge-on
// across a valley; this is the frame telling us what detail it actually needed.
//
// WGSL has no textureQueryLod, so the level is derived the way the hardware derives it:
// 0.5 * log2 of the larger squared UV derivative measured in TEXELS, plus the render-scale mip
// bias so the number matches what textureSampleBias really fetched.
//
// Encoded as MIPFB_CODE_BASE - level and combined with atomicMax, so 0 means "no fragment
// sampled this slot" and the whole-buffer reset can be a plain clear-to-zero. atomicMin would
// have needed the buffer refilled with a sentinel every frame instead.
@group(1) @binding(8) var<storage, read_write> mip_feedback: array<atomic<u32>>;

// Kept in step with mip_feedback.rs: HEADER_WORDS and MIP_CODE_BASE.
const MIPFB_HEADER_WORDS: u32 = 8u;
const MIPFB_CODE_BASE: u32 = 16u;


// OBJECT FRAGMENT CENSUS (REN-OBJ-003; WGR_OBJECT_COUNT_FRAGMENTS=1). The mip-feedback buffer's
// header words are spare and cleared to zero every frame, so they count fragments per
// object pass without a new binding: 0 = colour pass, 1 = colour pass cutout variant,
// 2 = depth prepass, 3 = depth prepass cutout variant. Behind a pipeline constant so the
// production shader carries no atomic; a counting run's timings are not quotable, its counts
// are -- they turn a pass's milliseconds into nanoseconds per fragment, which is the number
// that says whether the pass is paying per pixel or per triangle.
//
// REN-ATM-001 adds four more, answering "does vegetation get the same atmospheric term as
// everything else" with a number instead of a screenshot: 4 = shaded OPAQUE fragments that
// received the aerial-perspective term, 5 = shaded CUTOUT fragments that received it, 6 = the
// vegetation subset of word 5 (leaf cards: is_veg AND alpha_ref > 0), 7 = shaded fragments that
// received NO atmospheric term, whatever their family. 4 + 5 + 7 is the shaded total, so the
// words carry their own denominator. Word 7 is the one that would be non-zero if the leaf path
// were shortcutting the atmosphere the way Arma 3's is; word 6 / word 5 says how much of the
// cutout traffic is foliage. The witness is `atmo_applied()`, set by apply_fog itself.
fn census(word: u32) {
    if (count_fragments > 0.5) {
        atomicAdd(&mip_feedback[word], 1u);
    }
}

// Record the mip this fragment wanted of `slot`.
//
// `duvx`/`duvy` MUST be computed by the caller in uniform control flow and passed in --
// derivative builtins are illegal inside the group test below, and the test is the whole
// reason this costs nothing: only slots congruent to frame.renscale.z modulo frame.renscale.w
// write, so a given frame touches one group's worth of the texture table rather than all of
// it. A slot's answer is therefore up to `groups` frames old, which against a residency grace
// measured in hundreds of frames is free.
//
// renscale.w == 0 disables the whole thing (WGR_MIP_FEEDBACK=0), and slot 0 is the white
// bindless fallback, which nothing wants resident decisions about.
fn mip_feedback_note(slot: u32, duvx: vec2<f32>, duvy: vec2<f32>) {
    let groups = u32(max(frame.renscale.w, 0.0));
    if (groups == 0u || slot == 0u || (slot % groups) != u32(max(frame.renscale.z, 0.0))) {
        return;
    }
    let dims = vec2<f32>(textureDimensions(textures[slot], 0));
    let dx = duvx * dims;
    let dy = duvy * dims;
    let rho = max(dot(dx, dx), dot(dy, dy));
    // rho == 0 is a degenerate quad (a collapsed triangle, or a fragment whose UVs do not vary);
    // it wants mip 0, which is also what log2 of zero must not be allowed to produce.
    var lod = 0.0;
    if (rho > 0.0) {
        lod = 0.5 * log2(rho) + frame.renscale.x;
    }
    let level = u32(clamp(floor(lod), 0.0, f32(MIPFB_CODE_BASE) - 1.0));
    atomicMax(&mip_feedback[MIPFB_HEADER_WORDS + slot], MIPFB_CODE_BASE - level);
}

struct VsOut {
    @builtin(position) clip: vec4<f32>,
    @location(0) uv: vec2<f32>,
    @location(1) fog: f32,
    @location(2) world_pos: vec3<f32>, // camera-relative
    @location(3) normal: vec3<f32>,    // world space, outward
    @location(4) @interpolate(flat) section: u32,
    // 1 = this instance is vegetation (any canopy flag, i.e. MapType ∈ tree/bush/forest), so the
    // foliage lighting (leaf SSS + canopy AO) may apply; 0 = other cutouts (fences, grills, decals)
    // that must NOT pick up the leaf look. The alpha-test discard itself stays keyed on alpha_ref.
#ifdef NATIVE_PBR_TANGENTS
    // Preserve both integer owner proofs while reserving a slot for FrontFacing.
    @location(5) @interpolate(flat) vegetation_receivers: vec2<u32>,
#else
    @location(5) @interpolate(flat) is_veg: u32,
#endif
    // MODEL-space position + this instance's model id, for the baked sky-visibility volume.
    // Model space is the whole point: the volume is a property of the building, so the lookup
    // must happen in the building's own frame rather than the camera's — which is precisely what
    // the per-frame camera-space map could not do.
    @location(6) model_pos: vec3<f32>,
    @location(7) @interpolate(flat) model_id: u32,
    // The instance's model->world rotation, flat: the baked direction is stored in MODEL space
    // (that is what makes it reusable across every instance) so it has to be rotated to world
    // before it can steer a world-space irradiance lookup.
    @location(8) @interpolate(flat) model_rot0: vec3<f32>,
    @location(9) @interpolate(flat) model_rot1: vec3<f32>,
    @location(10) @interpolate(flat) model_rot2: vec3<f32>,
    // Second UV set (`tex1`): what Multi's mask / macro / ambient-shadow stages are authored
    // on. Equals uv when the shape carries no second set (MeshBuild copies t0 into t1).
    @location(11) uv1: vec2<f32>,
    // Crown self-occlusion factor from the vertex shader (Enfusion GeometryAO volume,
    // 1 = open sky). Smooth-interpolated like a baked vertex colour, which is what it
    // replaces. 1.0 for every section whose material names no volume.
#ifdef NATIVE_PBR_TANGENTS
    // Pack the existing three scalars only in this variant to stay within
    // the device's 16-variable baseline, including FrontFacing. Values are unchanged.
    // w = BLACK-UG A: the crater dip at this vertex (conform::crater_height_offset), for the cave test; the
    // fragment stage cannot bind the crater views here. Packed into existing lanes: no new location.
    @location(12) crown_tree_snow: vec4<f32>,
    @location(13) authored_tangent: vec3<f32>,
    @location(14) authored_binormal: vec3<f32>,
#else
    @location(13) @interpolate(flat) surface_receivers: u32,
    @location(12) crown_ao: f32,
    @location(14) tree_snow: vec3<f32>, // z = BLACK-UG A crater dip, see crown_tree_snow
#endif
};

// TREE-FALL (WgrInstance flags 4096 / 8192): a tree that broke is two instances of ONE model, each cutting it at the
// break (conform0.x, model units above the trunk base; the trunk is the model's y axis). The stump keeps the model
// BELOW the cut, the falling top keeps what is ABOVE it. A cut vertex is not discarded: it is pulled to a point
// near the axis at the cut, so the trunk ends in a splintered point and the leaves / branches on the far side
// collapse to nothing. conform1.y = amplitude and conform1.z = phase of the ragged edge (it varies round the trunk).
const INST_TREE_CUT_BELOW: u32 = 4096u;
const INST_TREE_CUT_ABOVE: u32 = 8192u;
fn tree_cut_pos(p: vec3<f32>, flags: u32, cut_y: f32, jag_amp: f32, jag_phase: f32) -> vec3<f32> {
    let f = flags & (INST_TREE_CUT_BELOW | INST_TREE_CUT_ABOVE);
    if (f == 0u) {
        return p;
    }
    let tri = abs(fract(atan2(p.z, p.x) * 0.9549 + jag_phase) * 2.0 - 1.0);
    let cut = cut_y + jag_amp * (tri * 2.0 - 1.0);
    let below = p.y < cut;
    let above = p.y > cut;
    let gone = select(below, above, f == INST_TREE_CUT_BELOW);
    if (gone) {
        return vec3<f32>(p.x * 0.12, cut, p.z * 0.12);
    }
    return p;
}

// WgrInstance::flags bits: vegetation canopy — bend cutout-section normals toward a radial crown
// normal. Bush and tree differ only in the bend + crown-Y knobs they pick (a tree's bounding-sphere
// centre sits mid-trunk, so it wants a larger lift). Mirror WgrInstanceFlags in wgpu_renderer.hpp.
const INST_CANOPY_BUSH: u32 = 1u;
const INST_CANOPY_TREE: u32 = 2u;
const INST_COHERENT_TREE_WIND: u32 = 8u;
// A merged multi-tree forest mesh (§9 Approach A): per-vertex crown centre instead of inst.center.
const INST_CANOPY_FOREST: u32 = 4u;

// GROVE-SINGLES: a grounded bush (WGR_INSTANCE_BUSH_GROUNDED: model origin at the foot, not OFP's centred box)
// takes the bush sway from 1 m lower, so its foot stays planted (veg_sway_height's VEG_BUSH_FOOT).
const INST_BUSH_GROUNDED: u32 = 1024u;
fn inst_sway_y(model_y: f32, flags: u32) -> f32 {
    return veg_sway_height(model_y - select(0.0, 1.0, (flags & INST_BUSH_GROUNDED) != 0u),
                           (flags & INST_CANOPY_BUSH) != 0u);
}

// Absolute ForestPlain bilinear ground height at world xz (the mode-1 conform plane; identical to
// the per-vertex conform below and ObjectClasses.cpp ComputeConformPlane). Used to conform a
// forest tree's crown centre to the SAME ground its vertices sit on, so a forest on a slope
// doesn't skew every radial normal.
fn forest_plane_y(inst: Instance, xz: vec2<f32>) -> f32 {
    let s = inst.conform0.x;
    let xIn = xz.x * s + inst.conform0.y;
    let zIn = xz.y * s + inst.conform0.z;
    let y00 = inst.conform1.x; let y10 = inst.conform1.y;
    let d1000 = inst.conform1.z; let d0100 = inst.conform1.w;
    let d1011 = inst.conform2.x; let d0111 = inst.conform2.y;
    let triA = xIn <= 1.0 - zIn;
    return select(y10 + d0111 - d1011 * xIn - zIn * d0111,
                  y00 + d1000 * zIn + d0100 * xIn, triA);
}

#ifdef FAR_FOREST_SI
// --- FAR-FOREST-SI impostors (gfx3d/si_impostor.rs; WGR_FAR_FOREST_SI=1) -------------------------------
// SmartImposter's parallax octahedral impostor (SamG-Coder/SmartImposter, MIT, @34d4cb1) on the raster
// path: the cull hands a far plant's instance its impostor section (cull.wgsl IMPOSTOR_LEVEL), a unit
// quad vs_si_impostor turns into a camera-facing billboard over the bounding sphere. Per pixel the
// view ray is marched through ONE of the three frames around it as a height field (impostor.rint
// marchFrame / pickFrame), the hit texel unpacked as impostor.rchit does, and lit with main.rgen's
// impostor shading (direct on the spread-shortened normal, the impostor transmission lobe and sheen,
// sky fill, AO from the baked visibility). Their shadow ray marches the plant's own impostor layer by
// layer in the frame facing the sun; here that march gives the expected transmittance (theirs is one
// stochastic decision per frame, averaged by TAA), and everything outside the plant comes from our
// cascades and the cloud shadow. Their stochastic picks are kept but screen-stable (a per-pixel hash
// without the frame index): the captures run without a temporal resolve.
//
// The section's material (gfx3d/mod.rs process_si_impostor_bakes): texture_slot = albedo atlas,
// layer_slot = (normal/height/coverage atlas, visibility atlas), layer_uv[1] = bounding sphere (c, R),
// layer_uv[2] = (frames per side, texels across, texels up, mips), layer_uv[3] = (half width, half
// height of a frame in m, square texels), layer_colour[1] / [2] = the plant's box.
const SECTION_SI_IMPOSTOR: u32 = 0x80000000u; // gfx3d/mod.rs SI_IMPOSTOR_SECTION_FLAG
const SI_SHELL: f32 = 0.12;  // impostor.rint SHELL: solid shell behind a primary ray's surface (units of R)
const SI_LAYER: f32 = 0.12;  // impostor.rint LAYER: depth between leaf layers along a shadow ray
const SI_STEPS: i32 = 40;

fn si_is_impostor(section: u32) -> bool {
    return (section_materials[section].flags & SECTION_SI_IMPOSTOR) != 0u;
}

// The bounding-sphere centre in absolute world space, conformed to the ground as the mesh's vertices
// are (vs_gpu): mode 2 shifts by SurfaceY - bcSurfaceY, mode 1 sits on the ForestPlain plane.
fn si_centre_abs(inst: Instance, cm: vec3<f32>) -> vec3<f32> {
    var c = (inst.world * vec4<f32>(cm, 1.0)).xyz;
    let mode = inst.conform2.z;
    if (mode > 1.5) {
        c.y = c.y + surface_y(c.xz) - inst.conform0.x;
    } else if (mode > 0.5) {
        c.y = forest_plane_y(inst, c.xz) + cm.y + inst.conform0.w;
    }
    return c;
}

// The impostor quad (corners +-1) as a billboard facing the camera over the bounding sphere, built in
// MODEL space with the frame basis of the view direction and carried to world by the instance rotation.
// model_pos = the model-space point under the fragment (the FS recovers the ray from it), model_id =
// the plant's seed for treeTint, hashed from the instance's position.
fn vs_si_impostor(rec: Record, inst: Instance, corner: vec3<f32>) -> VsOut {
    let sm = section_materials[rec.section];
    let cm = sm.layer_uv[1].xyz;
    // 4 % over the sphere: a perspective view sees a sphere's silhouette slightly outside its centre plane
    let rm = sm.layer_uv[1].w * 1.04;
    let world = inst.world;
    let rot = mat3x3<f32>(world[0].xyz, world[1].xyz, world[2].xyz);
    let c_rel = si_centre_abs(inst, cm) - frame.cam_pos.xyz;
    let dist = length(c_rel);
    let to_cam = select(vec3<f32>(0.0, 1.0, 0.0), -c_rel / max(dist, 1e-4), dist > 1e-4);
    let v_m = normalize(transpose(rot) * to_cam);
    let b = si_frame_basis(v_m);
    let q = corner.x * b.r + corner.y * b.u;
    let world_pos = c_rel + rot * (q * rm);
    var out: VsOut;
    out.clip = reverse_z(frame.proj * frame.view * vec4<f32>(world_pos, 1.0));
    out.uv = corner.xy;
    out.uv1 = corner.xy;
    out.fog = fog_factor(length(world_pos));
    out.world_pos = world_pos;
    out.normal = to_cam;
    out.section = rec.section;
    out.model_pos = cm + q * rm;
    let o = world[3].xyz;
    out.model_id = si_hash2(bitcast<vec2<u32>>(vec2<i32>(floor(o.xz * 2.0)))) | 1u;
    out.model_rot0 = world[0].xyz;
    out.model_rot1 = world[1].xyz;
    out.model_rot2 = world[2].xyz;
    return out;
}

// impostor.rint solid() / coverageAt(): the height + coverage texel of frame `cell` at (uv, height) s.
fn si_nd_at(m: SiCtx, smp: u32, cell: vec2<f32>, uv: vec2<f32>) -> vec2<f32> {
    if (m.bc > 0.5) {
        let dc = textureSampleLevel(textures[m.dc_slot], samplers[smp], si_atlas_uv(m, cell, uv), m.march_lod).xy;
        return vec2<f32>(dc.x * 2.0 - 1.0, dc.y);
    }
    return textureSampleLevel(textures[m.nd_slot], samplers[smp], si_atlas_uv(m, cell, uv), m.march_lod).zw;
}
fn si_solid(m: SiCtx, smp: u32, cell: vec2<f32>, s: vec3<f32>, bias: f32, thick: f32) -> bool {
    if (!si_in_frame(s.xy)) {
        return false;
    }
    let dz = si_nd_at(m, smp, cell, s.xy);
    return dz.y > 0.02 && s.z <= dz.x - bias && (thick <= 0.0 || s.z >= dz.x - thick);
}
fn si_coverage(m: SiCtx, smp: u32, cell: vec2<f32>, uv: vec2<f32>) -> f32 {
    if (!si_in_frame(uv)) {
        return 0.0;
    }
    return si_nd_at(m, smp, cell, uv).y;
}

struct SiMarch {
    hit: bool,
    t: f32,
    uv: vec2<f32>,
    cover: f32,
};

// WGR_SI_MARCH_BOUNDS (SmartImposter-WebGPU tm_march.wgsl frame_box, MIT): the box in frame space (uv, height)
// that holds everything frame `cell` has at the march's mip level, from the table si_bounds.wgsl wrote. The
// table holds decoded texel indices; the margins are added HERE: a filtered read at a position p (in texels of
// this level) blends the texels whose centres lie within a texel of it, so a covered texel t reaches reads in
// (t - 0.5, t + 1.5); a further half texel covers the sampler's fixed-point weights, the clamp inset of si_atlas_uv (up to 0.71
// texel: a position near the frame's edge is read from further in, so a texel within 2 of the edge reaches the
// edge itself) and the neighbour frame's ring. Two height levels of 255 for the decoder's rounding, and the
// primary march's solid shell below the lowest surface.
struct SiBox {
    lo: vec3<f32>,
    hi: vec3<f32>,
    any: bool,
};
fn si_frame_box(m: SiCtx, cell: vec2<f32>) -> SiBox {
    let at = vec2<i32>(2 * i32(cell.y * m.n + cell.x), i32(m.march_lod));
    let a = textureLoad(textures[m.bnd_slot], at, 0);
    let b = textureLoad(textures[m.bnd_slot], at + vec2<i32>(1, 0), 0);
    let r = m.res * exp2(-m.march_lod); // texels per frame at this level (whole: the bake keeps res a multiple)
    let l = a.xy - vec2<f32>(1.0);
    let h = a.zw + vec2<f32>(2.0);
    var out: SiBox;
    out.any = b.w > 0.5;
    let u_lo = select(l / r, vec2<f32>(0.0), l < vec2<f32>(1.0));
    let u_hi = select(h / r, vec2<f32>(1.0), h > r - vec2<f32>(1.0));
    out.lo = vec3<f32>(u_lo, (b.x - 2.0) / 255.0 * 2.0 - 1.0 - SI_SHELL);
    out.hi = vec3<f32>(u_hi, (b.y + 2.0) / 255.0 * 2.0 - 1.0);
    return out;
}
// The t interval in which a + b t lies between lo and hi (empty = near > far).
fn si_slab(a: f32, b: f32, lo: f32, hi: f32, t0: f32, t1: f32) -> vec2<f32> {
    if (abs(b) < 1e-9) {
        let x = a + b * t0;
        if (x < lo || x > hi) {
            return vec2<f32>(1e30, -1e30);
        }
        return vec2<f32>(t0, t1);
    }
    let ta = (lo - a) / b;
    let tb = (hi - a) / b;
    return vec2<f32>(min(ta, tb), max(ta, tb));
}

// impostor.rint marchFrame for a primary ray (frontOnly, not layered): only a free -> solid crossing
// counts, each crossing decided once against a threshold hashed from the plant and the texel, a shell of SI_SHELL behind the surface.
fn si_march_primary(m: SiCtx, smp: u32, cell: vec2<f32>, o: vec3<f32>, d: vec3<f32>, t0: f32, t1: f32, seed: u32) -> SiMarch {
    var res: SiMarch;
    res.hit = false;
    let l = si_frame_line(m, cell, o, d);
    let depth_span = abs(l.b.z) * (t1 - t0);
    let steps = clamp(i32(ceil(depth_span / (0.8 * SI_SHELL))), 6, SI_STEPS);
    let dt = (t1 - t0) / f32(steps);
    // The samples are t0 + dt i. With the bounds table, those that lie outside the box holding everything the
    // frame has cannot be solid and are not read: the loop runs over the samples inside it (one extra each
    // side for rounding), entering with the state the full loop has there (nothing solid seen: inside false,
    // t_prev the sample before). Every sample that is read is the same sample, so the hit is the same.
    var i_first = 0;
    var i_last = steps;
    if (m.bnd_slot != 0u) {
        let fb = si_frame_box(m, cell);
        if (!fb.any) {
            return res;
        }
        let sx = si_slab(l.a.x, l.b.x, fb.lo.x, fb.hi.x, t0, t1);
        let sy = si_slab(l.a.y, l.b.y, fb.lo.y, fb.hi.y, t0, t1);
        let sz = si_slab(l.a.z, l.b.z, fb.lo.z, fb.hi.z, t0, t1);
        let near = max(max(sx.x, sy.x), max(sz.x, t0));
        let far = min(min(sx.y, sy.y), min(sz.y, t1));
        if (!(near <= far)) {
            return res;
        }
        i_first = max(i32(floor((near - t0) / dt)) - 1, 0);
        i_last = min(i32(ceil((far - t0) / dt)) + 1, steps);
    }
    var t_prev = t0 + dt * f32(max(i_first - 1, 0));
    var inside = false;
    for (var i = i_first; i <= i_last; i++) {
        let t = t0 + dt * f32(i);
        let s = si_solid(m, smp, cell, l.a + l.b * t, 0.0, SI_SHELL);
        if (inside || i == 0) {
            inside = s;
            t_prev = t;
            continue;
        }
        if (s) {
            var lo = t_prev;
            var hi = t;
            for (var k = 0; k < 6; k++) {
                let mid = 0.5 * (lo + hi);
                if (si_solid(m, smp, cell, l.a + l.b * mid, 0.0, SI_SHELL)) {
                    hi = mid;
                } else {
                    lo = mid;
                }
            }
            let sc = l.a + l.b * hi;
            let cov = si_coverage(m, smp, cell, sc.xy);
            // impostor.rint's per-crossing threshold, hashed from the plant, the frame and the texel crossed
            let tx = vec2<u32>(clamp(sc.xy, vec2<f32>(0.0), vec2<f32>(1.0)) * m.res + cell * m.res * 4099.0);
            let thr = mix(0.03, 0.97, f32(si_hash2(tx ^ vec2<u32>(seed, seed * 7919u))) * (1.0 / 4294967296.0));
            if (cov > thr) {
                res.hit = true;
                res.t = hi;
                res.uv = sc.xy;
                res.cover = cov;
                return res;
            }
            inside = true;
        }
        t_prev = t;
    }
    return res;
}

// impostor.rint marchFrame for a shadow ray (frontOnly, layered), marched from the light's side like a
// camera ray from the sun. Theirs blocks the ray at a crossing with probability = coverage, and again at
// every SI_LAYER deeper in the crown; this returns the expected transmittance of that walk.
fn si_march_shadow(m: SiCtx, smp: u32, cell: vec2<f32>, o: vec3<f32>, d: vec3<f32>, t0: f32, t1: f32) -> f32 {
    let l = si_frame_line(m, cell, o, d);
    let depth_span = abs(l.b.z) * (t1 - t0);
    let steps = clamp(i32(ceil(depth_span / (0.8 * SI_SHELL))), 6, SI_STEPS);
    let dt = (t1 - t0) / f32(steps);
    var t_prev = t0;
    var inside = false;
    var next_layer = -1e9;
    var trans = 1.0;
    for (var i = 0; i <= steps; i++) {
        let t = t0 + dt * f32(i);
        let st = l.a + l.b * t;
        let s = si_solid(m, smp, cell, st, 0.0, 0.0);
        if (inside && s && st.z <= next_layer) {
            trans *= 1.0 - si_coverage(m, smp, cell, st.xy);
            next_layer = st.z - SI_LAYER;
            if (trans < 0.01) {
                return 0.0;
            }
            continue;
        }
        if (inside || i == 0) {
            inside = s;
            if (s && i == 0) {
                next_layer = st.z - SI_LAYER;
            }
            t_prev = t;
            continue;
        }
        if (s) {
            var lo = t_prev;
            var hi = t;
            for (var k = 0; k < 6; k++) {
                let mid = 0.5 * (lo + hi);
                if (si_solid(m, smp, cell, l.a + l.b * mid, 0.0, 0.0)) {
                    hi = mid;
                } else {
                    lo = mid;
                }
            }
            let sc = l.a + l.b * hi;
            trans *= 1.0 - si_coverage(m, smp, cell, sc.xy);
            if (trans < 0.01) {
                return 0.0;
            }
            inside = true;
            next_layer = sc.z - SI_LAYER;
        }
        t_prev = t;
    }
    return trans;
}

// Slab test of the model-space ray o + d t against the plant's box: (t0, t1), empty when t0 >= t1.
fn si_box(sm: SectionMaterial, o: vec3<f32>, d: vec3<f32>) -> vec2<f32> {
    let inv = vec3<f32>(1.0) / select(d, vec3<f32>(1e-9), abs(d) < vec3<f32>(1e-9));
    let ta = (sm.layer_colour[1].xyz - o) * inv;
    let tb = (sm.layer_colour[2].xyz - o) * inv;
    let tmn = min(ta, tb);
    let tmx = max(ta, tb);
    return vec2<f32>(max(max(tmn.x, tmn.y), tmn.z), min(min(tmx.x, tmx.y), tmx.z));
}

fn si_ctx(sm: SectionMaterial) -> SiCtx {
    var m: SiCtx;
    m.nd_slot = sm.layer_slot[0];
    m.dc_slot = sm.layer_slot[2];
    m.bc = sm.layer_uv[3].w;
    m.c = sm.layer_uv[1].xyz;
    m.r = sm.layer_uv[1].w;
    m.n = sm.layer_uv[2].x;
    m.res = sm.layer_uv[2].yz;
    m.ext = sm.layer_uv[3].xy;
    m.lod = 0.0;
    m.march_lod = 0.0;
    m.thr = 0.5;
    m.bnd_slot = u32(sm.layer_colour[3].x);
    return m;
}

// The primary hit of one impostor fragment, shared by the colour pass and both prepasses so all three
// keep exactly the same pixels. Deterministic (no screen noise): the up to three frames around the view
// (impostor.rint pickFrame's sharpened weights) are each marched, and their hit texels blended by weight --
// their TAA-averaged stochastic pick, taken as its expectation. A crossing's coverage threshold is a hash
// of the plant and the frame texel, so it is fixed on the plant, not on the screen.
struct SiHit {
    hit: bool,
    m: SiCtx,
    t: f32,             // along the fragment's camera ray, 1 = the billboard (the heaviest frame's hit)
    lod_exact: f32,
    p_m: vec3<f32>,     // model-space hit
    minv: mat3x3<f32>,  // world -> model rotation (with 1 / scale)
    albedo: vec4<f32>,  // blended atlas texels
    nd: vec4<f32>,
    vis: vec4<f32>,
    cover: f32,
};

// The three frames around v and their sharpened weights (impostor.rint pickFrame).
struct SiFrames {
    c0: vec2<f32>,
    c1: vec2<f32>,
    c2: vec2<f32>,
    w: vec3<f32>,
};
fn si_frames(n: f32, v: vec3<f32>) -> SiFrames {
    let gp = si_hemi_oct_encode(v) * (n - 1.0);
    let base = min(floor(gp), vec2<f32>(n - 2.0));
    let fr = gp - base;
    var f: SiFrames;
    if (fr.x + fr.y < 1.0) {
        f.c0 = base;
        f.c1 = base + vec2<f32>(1.0, 0.0);
        f.c2 = base + vec2<f32>(0.0, 1.0);
        f.w = vec3<f32>(1.0 - fr.x - fr.y, fr.x, fr.y);
    } else {
        f.c0 = base + vec2<f32>(1.0, 1.0);
        f.c1 = base + vec2<f32>(1.0, 0.0);
        f.c2 = base + vec2<f32>(0.0, 1.0);
        f.w = vec3<f32>(fr.x + fr.y - 1.0, 1.0 - fr.y, 1.0 - fr.x);
    }
    var w = f.w * f.w;
    w = w * w;
    f.w = w / (w.x + w.y + w.z);
    return f;
}
fn si_heaviest(f: SiFrames) -> vec2<f32> {
    if (f.w.x >= f.w.y && f.w.x >= f.w.z) {
        return f.c0;
    }
    return select(f.c2, f.c1, f.w.y >= f.w.z);
}

fn si_trace(in: VsOut, dwx: vec3<f32>, dwy: vec3<f32>) -> SiHit {
    var h: SiHit;
    h.hit = false;
    let sm = section_materials[in.section];
    var m = si_ctx(sm);
    let rot = mat3x3<f32>(in.model_rot0, in.model_rot1, in.model_rot2);
    let s2 = max(dot(in.model_rot0, in.model_rot0), 1e-12);
    h.minv = transpose(rot) * (1.0 / s2);
    // the fragment's camera ray in model space: o + d t, t = 1 at the billboard (world: cam + world_pos t)
    let d = h.minv * in.world_pos;
    let o = in.model_pos - d;
    let tb = si_box(sm, o, d);
    let t0 = max(tb.x, 1e-4);
    let t1 = tb.y;
    if (t0 >= t1) {
        return h;
    }
    // mip from the pixel's footprint at the billboard (impostor.rint: -0.75, sharper than the footprint)
    let footprint = max(length(dwx), length(dwy));
    let texel = 2.0 * m.ext.x * sqrt(s2) / m.res.x;
    h.lod_exact = log2(max(footprint / texel, 1e-6));
    m.lod = clamp(h.lod_exact + si_mip_bias, 0.0, sm.layer_uv[2].w - 1.0);
    m.march_lod = floor(m.lod + 0.5);
    let fs = si_frames(m.n, normalize(-d));
    var a = vec4<f32>(0.0);
    var nd = vec4<f32>(0.0);
    var vs = vec4<f32>(0.0);
    var wsum = 0.0;
    var best = -1.0;
    for (var k = 0; k < 3; k++) {
        var cell = fs.c0;
        var wk = fs.w.x;
        if (k == 1) {
            cell = fs.c1;
            wk = fs.w.y;
        } else if (k == 2) {
            cell = fs.c2;
            wk = fs.w.z;
        }
        if (wk < 0.02) {
            continue;
        }
        let r = si_march_primary(m, sm.sampler_idx, cell, o, d, t0, t1, in.model_id);
        if (!r.hit) {
            continue;
        }
        let auv = si_atlas_uv(m, cell, r.uv);
        a += textureSampleLevel(textures[sm.texture_slot], samplers[sm.sampler_idx], auv, m.lod) * wk;
        var ndk = textureSampleLevel(textures[m.nd_slot], samplers[sm.sampler_idx], auv, m.lod);
        var vis_k = textureSampleLevel(textures[sm.layer_slot[1]], samplers[sm.sampler_idx], auv, m.lod);
        if (m.bc > 0.5) {
            // BC5 normal (xy * 0.5 + 0.5), BC5 depth + coverage, BC3 visibility with its alpha channel first
            let dc = textureSampleLevel(textures[m.dc_slot], samplers[sm.sampler_idx], auv, m.lod).xy;
            ndk = vec4<f32>(ndk.xy * 2.0 - 1.0, dc.x * 2.0 - 1.0, dc.y);
            vis_k = vec4<f32>(vis_k.a, vis_k.rgb);
        }
        nd += vec4<f32>(si_oct_decode(ndk.xy), ndk.w) * wk;
        vs += vis_k * wk;
        wsum += wk;
        if (wk > best) {
            best = wk;
            h.t = r.t;
        }
    }
    // the pixel is covered when the frames that hit carry at least half the weight (their pick's expectation)
    if (wsum < 0.5) {
        return h;
    }
    h.hit = true;
    h.m = m;
    h.albedo = a / wsum;
    h.nd = nd / wsum;
    h.vis = vs / wsum;
    h.cover = wsum;
    h.p_m = o + d * h.t;
    return h;
}

// World-space normal of a hit (the atlas normal through the instance rotation), for the prepasses.
fn si_world_normal(in: VsOut, h: SiHit) -> vec3<f32> {
    let rot = mat3x3<f32>(in.model_rot0, in.model_rot1, in.model_rot2);
    var n = normalize(rot * h.nd.xyz);
    if (dot(n, in.world_pos) > 0.0) {
        n = -n;
    }
    return n;
}

fn si_srgb(c: vec3<f32>) -> vec3<f32> {
    let lo = c * 12.92;
    let hi = 1.055 * pow(max(c, vec3<f32>(0.0)), vec3<f32>(1.0 / 2.4)) - 0.055;
    return select(hi, lo, c <= vec3<f32>(0.0031308));
}

// main.rgen's lighting of an impostor hit (with impostor.rchit's unpacking). E = sun_diffuse x pi (their
// constant sun becomes ours); the sky fill keeps their structure -- ground to sky by the shortened normal's
// y, times their AO -- with OUR sky's radiance (frame sky SH, as shade() lights a leaf) instead of their
// constant (0.13, 0.20, 0.36) x k, which against our sky was a strong blue lift of every shaded texel.
fn si_shade(in: VsOut, h: SiHit) -> vec3<f32> {
    let sm = section_materials[in.section];
    let smp = sm.sampler_idx;
    var alb = h.albedo.rgb * h.albedo.rgb; // the atlas stores sqrt(albedo)
    let rot = mat3x3<f32>(in.model_rot0, in.model_rot1, in.model_rot2);
    var n = normalize(rot * h.nd.xyz);
    // bark is grey-brown (g/r ~ 0.78); every leaf variant has g/r > 1
    let leafiness = smoothstep(0.85, 1.0, alb.g / max(alb.r, 1e-4));
    // our near Grove leaves' grade (GROVE-LOOK2 round 5, fs_gpu_body): the same gains on the encoded colour
    if (grove_leaf_palette_on > 0.5) {
        let enc = si_srgb(alb);
        let greenness = smoothstep(0.02, 0.18, (enc.g - max(enc.r, enc.b)) / max(enc.g, 1e-4)) * leafiness;
        let gains = vec3<f32>(grove_leaf_palette_r, grove_leaf_palette_g, grove_leaf_palette_b);
        alb = srgb_to_linear(enc * mix(vec3<f32>(1.0), gains, greenness));
    }
    alb = alb * si_plant_tint(in.model_id, leafiness);
    let leaf = leafiness > 0.5;
    let v = h.vis;
    let spread = clamp(v.y, 0.2, 1.0);
    let sky_vis = clamp(v.x + (2.0 / 3.0) * (v.z - 0.5) * 3.0, 0.0, 1.0); // a + 2/3 b.y
    let ao = h.albedo.a * mix(0.7, 1.0, sky_vis);
    let trans = alb * (0.33 * 0.5) * leafiness; // albedo x species mean transmission (0.33 x tint 0.5)
    let hit_rel = in.world_pos * h.t;
    let dir = normalize(in.world_pos);
    if (dot(n, dir) > 0.0) {
        n = -n;
    }
    let ns = n * spread;
    let L = normalize(-frame.sun_dir_world.xyz);
    let ndl = dot(ns, L);
    let ndl_dir = dot(n, L);
    // the sun: this plant's own crown (its impostor marched towards the sun, from the frame facing it), then
    // everything else (our cascades, from where the sun ray leaves the plant's box) and the clouds
    var sh = 0.0;
    let cloud = cloud_sun_shadow(hit_rel.xz + frame.cam_pos.xz);
    if (ndl > 0.0 || leaf) {
        let l_m = normalize(h.minv * L);
        let s_len = length(rot * l_m);
        let so = h.p_m + l_m * ((0.05 + h.t * length(in.world_pos) * 2e-4) / s_len);
        let sb = si_box(sm, so, l_m);
        var self_t = 1.0;
        let s0 = max(sb.x, 0.0);
        if (s0 < sb.y) {
            var ms = h.m;
            ms.lod = clamp(h.lod_exact - 1.0, 0.0, sm.layer_uv[2].w - 1.0);
            ms.march_lod = floor(ms.lod + 0.5);
            let cell_s = si_heaviest(si_frames(ms.n, l_m));
            self_t = si_march_shadow(ms, smp, cell_s, so, -l_m, -sb.y, -s0);
        }
        let exit_m = max(sb.y, 0.0) * s_len;
        let csm = 1.0 - csm_occlusion_point(hit_rel + L * (exit_m + 1.0));
        sh = self_t * csm * cloud;
    }
    let E = frame.sun_diffuse.rgb * SI_PI;
    var direct = alb / SI_PI * E * max(ndl, 0.0) * sh;
    if (leaf) {
        // leaf transmission, the impostor lobe: a crown's leaves face every way
        direct += trans * 2.0 / SI_PI * E * (0.25 * (1.0 - ndl_dir)) * sh;
        // the impostor sheen (IMP_SHEEN 1.05): Fresnel of the view / sun geometry
        let V = -dir;
        let VdH = max(dot(V, normalize(L + V)), 0.0);
        let F = 0.04 + 0.96 * pow(1.0 - VdH, 5.0);
        direct += E * (1.05 * F / (8.0 * SI_PI)) * sh;
    }
    let sky_up = sky_irradiance(vec3<f32>(0.0, 1.0, 0.0));
    let ground = sky_irradiance(vec3<f32>(0.0, -1.0, 0.0));
    let amb = mix(ground, sky_up, ns.y * 0.5 + 0.5) * frame.sun_ambient.w;
    if (si_debug > 3.5) {
        // 4: the sky term alone, 5: the sun terms alone, 6: the sun visibility (white = lit)
        if (si_debug < 4.5) { return alb * amb * ao; }
        if (si_debug < 5.5) { return direct; }
        return vec3<f32>(sh);
    }
    let col = direct + alb * amb * ao;
    if (si_fog < 0.5) {
        // their forest haze only (our fog off): beta = (Rayleigh + 2e-6), towards hazeColor(dir), k-scaled
        let k = si_lum(E) / (4.6 * si_lum(vec3<f32>(1.0, 0.92, 0.80)));
        let s = max(dot(dir, L), 0.0);
        let haze = (vec3<f32>(0.47, 0.58, 0.72) * 0.95 +
            vec3<f32>(1.0, 0.85, 0.62) * (0.10 * pow(s, 4.0) + 0.25 * pow(s, 24.0))) * k;
        let T = exp(-(vec3<f32>(5.8e-6, 13.5e-6, 33.1e-6) + vec3<f32>(2.0e-6)) * length(hit_rel));
        return col * T + haze * (vec3<f32>(1.0) - T);
    }
    // our fog is our world's aerial perspective; their haze is theirs, so it does not go on twice
    return apply_fog(col, hit_rel);
}

fn si_colour(in: VsOut, front: bool, dwx: vec3<f32>, dwy: vec3<f32>) -> vec4<f32> {
    if (!front) {
        discard; // the quad carries both windings; keep the face towards the camera
    }
    let h = si_trace(in, dwx, dwy);
    if (!h.hit) {
        discard;
    }
    if (si_debug > 0.5 && si_debug < 3.5) {
        var dbg = vec3<f32>(1.0, 0.0, 1.0) * 0.5;
        if (si_debug > 2.5) { dbg = vec3<f32>(h.cover); } else if (si_debug > 1.5) { dbg = h.albedo.rgb * h.albedo.rgb; }
        return vec4<f32>(dbg, 1.0);
    }
    return vec4<f32>(si_shade(in, h), 1.0);
}
#endif

@vertex
fn vs_gpu(
    @builtin(instance_index) rec_slot: u32,
    @location(0) pos_in: vec3<f32>,
    @location(1) norm: vec3<f32>,
    @location(2) uv: vec2<f32>,
    @location(5) conform_sel: u32, // per-vertex conform selector (mode 2): 0 rigid / 1 keep / 2 on
    @location(7) uv1: vec2<f32>,   // second UV set (tex1), see VsOut
#ifdef NATIVE_PBR_TANGENTS
    @location(6) authored_tangent: vec3<f32>,
    @location(8) authored_binormal: vec3<f32>,
#endif
) -> VsOut {
    let rec = records[rec_slot];
    let inst = instances[rec.instance & TIMED_INST_MASK];
#ifdef FAR_FOREST_SI
    if (si_is_impostor(rec.section)) {
        return vs_si_impostor(rec, inst, pos_in);
    }
#endif
    let pos = tree_cut_pos(pos_in, inst.flags, inst.conform0.x, inst.conform1.y, inst.conform1.z);
    let world = inst.world;
    // GROVE-BAKED-VIS: strip the card's code from its UV (a no-op on every other vertex)
    let gbv = grove_bv_decode(uv, section_materials[rec.section].flags);
    var baked_sun = -1.0;
    var baked_ao = -1.0;
    // Absolute -> camera-relative (the per-draw path pre-offsets on the CPU; here the
    // transform is absolute, so subtract cam_pos). view has its translation zeroed.
    let world_pos_abs = world * vec4<f32>(pos, 1.0);
    var world_pos = world_pos_abs.xyz - frame.cam_pos.xyz;
    // Normals arrive already negated (MeshBuild stores -Norm); rotate to world and light
    // as-is, matching vs_main / GL33.
    let rot = mat3x3<f32>(world[0].xyz, world[1].xyz, world[2].xyz);
    var normal_ws = rot * norm;
    // Terrain conform: the shared base mesh is uploaded undeformed and conformed here per
    // instance, exactly like shader3d::vs_main. Heights are evaluated in ABSOLUTE world xz
    // (world_pos_abs.xz) and written back camera-relative. conform2.z = mode.
    let mode = inst.conform2.z;
    if (mode > 1.5) {
        // Mode 2: individual ClipLand vegetation, conformed per vertex to SurfaceY (matching
        // Object::Animate). conform_sel: 1 = ClipLandKeep (keep height above the surface),
        // 2 = ClipLandOn (pin onto it), 0 = rigid. conform0.x = bcSurfaceY.
        let sy = surface_y(world_pos_abs.xz);
        if (conform_sel == 1u) {
            // world.y_abs = SurfaceY + undeformedWorldY - bcSurfaceY; the cam.y offset cancels
            // between the two camera-relative terms. Keeps the FINE surface under
            // WGR_CONFORM_RASTER for the reason spelled out in shader3d.wgsl's twin.
            world_pos.y = sy + world_pos.y - inst.conform0.x;
        } else if (conform_sel == 2u) {
            // WLD-023(c) -- twin of shader3d::vs_main. The two paths must not disagree about
            // where a conformed decal sits; a road that reached the retained set on one world
            // and the direct path on another would otherwise z-fight differently per world.
            world_pos.y = surface_y_raster(world_pos_abs.xz, frame.cam_pos.xyz) - frame.cam_pos.y;
        }
        // Tilt the conformed vertex's normal by the terrain slope so lighting follows the
        // ground (same shear as mode 1). Rigid verts (sel 0) keep theirs.
        if (conform_sel != 0u) {
            let g = surface_grad(world_pos_abs.xz);
            normal_ws = vec3<f32>(normal_ws.x - g.x * normal_ws.y, normal_ws.y,
                                  normal_ws.z - g.y * normal_ws.y);
        }
    } else if (mode > 0.5) {
        // Mode 1: ForestPlain bilinear plane fit (ObjectClasses.cpp ComputeConformPlane).
        let s = inst.conform0.x;                     // inv_land_grid
        let xIn = world_pos_abs.x * s + inst.conform0.y;  // *invLand - xf
        let zIn = world_pos_abs.z * s + inst.conform0.z;  // *invLand - zf
        let y00 = inst.conform1.x; let y10 = inst.conform1.y;
        let d1000 = inst.conform1.z; let d0100 = inst.conform1.w;
        let d1011 = inst.conform2.x; let d0111 = inst.conform2.y;
        let triA = xIn <= 1.0 - zIn;
        let py = select(y10 + d0111 - d1011 * xIn - zIn * d0111,
                        y00 + d1000 * zIn + d0100 * xIn, triA);
        // Camera-relative conformed height: absolute plane height + the vertex's own model
        // height above surface (conform0.w = BoundingCenter().y), minus cam.y.
        world_pos.y = py - frame.cam_pos.y + pos.y + inst.conform0.w;
        // Tilt the undeformed normal by the plane gradient (inverse-transpose of the affine
        // y-shear) so lighting matches the CPU's post-deform InvalidateNormals.
        let gx = select(-d1011, d0100, triA) * s;
        let gz = select(-d0111, d1000, triA) * s;
        normal_ws = vec3<f32>(normal_ws.x - gx * normal_ws.y, normal_ws.y, normal_ws.z - gz * normal_ws.y);
    }
    // VEG-SWAY. Applied AFTER conform and deliberately so: the conform above evaluates the
    // terrain height at `world_pos_abs.xz`, so swaying first would make every plant ride the
    // ground height of wherever the wind had just pushed it — a vertical bobble that reads as
    // the tree sinking into the terrain, not as wind. A pure horizontal offset added after
    // conform cannot do that.
    //
    // Gated on the same per-instance canopy flags the canopy-normal block below uses, so only
    // vegetation moves; a fence post or a wall sharing the retained path is untouched.
    let canopy = inst.flags & (INST_CANOPY_BUSH | INST_CANOPY_TREE | INST_CANOPY_FOREST);
    // BRANCH-WIND trees: this instance's own hash (0 for every other model), see tree_instance_hash
    let tree_h = tree_instance_hash(uv1, inst.center.xz);
    if (canopy != 0u && frame.foliaged.x > 0.0) {
        // Phase seed: this plant's own ABSOLUTE world XZ. For a MERGED FOREST patch the
        // instance centre spans many trees, so every tree in the patch would share one phase
        // and the whole wood would rock as a single rigid slab. The per-tree crown centroids
        // (BuildForestCrownComponents, EngineWgpu.cpp) already exist for canopy normals and
        // index the same way, so each tree gets its own phase for free.
        //
        // conform_sel carries the crown index ONLY on forest patches; on mode-2 ClipLand
        // vegetation the same location carries the conform selector (0/1/2), so this must be
        // gated on the FOREST flag rather than on the array being present.
        var phase_xz = inst.center.xz;
        if ((inst.flags & INST_CANOPY_FOREST) != 0u) {
            let cw = world * vec4<f32>(crown_centres[conform_sel].xyz, 1.0);
            phase_xz = cw.xz;
        }
        let leaf_cutout = select(select(0.0, 1.0, section_materials[rec.section].alpha_ref > 0.0),
                          -1.0, (inst.flags & INST_COHERENT_TREE_WIND) != 0u);
        // GROVE-SWAY (tester 2026-11-18: single trees' branches "don't sway together with the trunk"): a Grove twig card
        // carries its branch's own chain in the BRANCH-WIND band and swings with it. The legacy cutout flutter on top
        // (2.5 cm, 4-6 rad/s) moved the card's needles and its baked limb off the limb wood next to it; it stays on every
        // other cutout. The near level of a single conifer IS its twig cards, so the singles showed it close up.
        let leaf = select(leaf_cutout, 0.0, leaf_cutout > 0.0 && grove_wind_band(uv1));
        world_pos = world_pos + veg_sway_offset(inst_sway_y(pos.y, inst.flags), phase_xz, leaf);
        world_pos = world_pos + branch_sway_offset(vec2<f32>(uv1.x + tree_h, uv1.y));
        // LEAF-FLUTTER: Grove near-level leaf pieces (SECTION_GROVE_LEAF, or the alpha-tested A/B of them)
        // that carry the flutter band; zero on everything else.
        if (section_is_leaf(section_materials[rec.section].alpha_ref, section_materials[rec.section].flags)) {
            world_pos = world_pos + leaf_flutter_offset(uv1, pos.y, phase_xz, leaf_flutter);
        }
        // BRANCH-WIND (Grove): every branch on its own spring about its joint; zero outside the Grove band.
        world_pos = world_pos + grove_branch_wind_with(uv1, rot, phase_xz, branch_wind, frame.foliaged, frame.foliagee);
    }
    // Spherical / canopy normals (docs/foliage-translucency-plan.md Stage 3): bend a leaf's normal
    // toward a radial "crown" normal from the object centre, so the low-poly canopy shades as a
    // rounded volume instead of splitting hard per-card — this is what lets a card facing away from
    // the sun still light (fixing foliage that stays dark in full sun). Gated to canopy instances
    // (bush/tree flag) AND cutout (leaf) sections, so a tree's solid trunk keeps its real normal.
    // Bush and tree pick different bend + crown-Y knobs (a tree's bounding-sphere centre sits mid-
    // trunk, so it wants a larger lift). Applied at all distances (a normal is smoothing, not the
    // glowy SSS fill), so it also helps distant billboards. Blended here — after conform, in the
    // same world/outward space fs_gpu expects — so no fragment-shader change.
    // (`canopy` is computed once above, by the VEG-SWAY block.)
    var ofp_crown = 1.0;
    // GROVE-LOOK2: Grove's opaque single leaves take the crown (its occlusion below) but NOT the bend:
    // bent toward the crown they lost their own light/shade per leaf and the near crown read as a pale,
    // even sheet (look2_a 2026-11-14).
    let grove_leaf = (section_materials[rec.section].flags & SECTION_GROVE_LEAF) != 0u;
    var bend_canopy = canopy != 0u && section_is_leaf(section_materials[rec.section].alpha_ref,
                                                      section_materials[rec.section].flags);
#ifdef NATIVE_AUTHORED_NORMALS
    bend_canopy = bend_canopy && (inst.flags & INST_COHERENT_TREE_WIND) == 0u;
#endif
    if (bend_canopy) {
        // Forests share the tree bend/crown-Y knobs (both shade around a mid-crown centre, unlike a
        // bush whose centre is the whole blob).
        let tree_like = (inst.flags & (INST_CANOPY_TREE | INST_CANOPY_FOREST)) != 0u;
        var bend = frame.foliageb.y;    // bush bend
        var crown_y = frame.foliageb.z; // bush crown-Y lift
        if (tree_like) {
            bend = frame.foliagec.y;    // tree bend
            crown_y = frame.foliagec.z; // tree crown-Y lift
        }
        if (bend > 0.0) {
            var crown: vec3<f32>;
            // GROVE-TWIG-FIX: w > 0 = a Grove twig-card tree, one crown per tree (EngineWgpu.cpp
            // CollapseGroveTwigCrown), w = its outer radius in model metres. 0 everywhere else.
            var twig_r = 0.0;
            // GROVE-LOOK2 round 8: the crown is an ellipsoid, vertical semi-axis = twig_aspect x radius
            // (EngineWgpu GroveCrownAspect: w = radius + 1000 x round(10 x aspect); far_normals bits 26-30)
            var twig_aspect = 1.0;
            if ((inst.flags & INST_CANOPY_FOREST) != 0u) {
                let cw_raw = crown_centres[conform_sel].w;
                let cw_code = floor(cw_raw / 1000.0);
                twig_r = cw_raw - cw_code * 1000.0;
                if (cw_code > 0.5) { twig_aspect = cw_code * 0.1; }
                // §9 Approach A: a merged forest's inst.center spans many trees, so each vertex
                // carries its own tree's crown centre (model space) in the conform word, indexing
                // crown_centres. Transform to camera-relative world; conform its Y to the same
                // mode-1 ground plane the vertices use (mode 0 skewed forests are pre-placed rigid).
                let cm = crown_centres[conform_sel].xyz;
                let cw = world * vec4<f32>(cm, 1.0);
                crown = cw.xyz - frame.cam_pos.xyz;
                if (mode > 0.5 && mode < 1.5) {
                    crown.y = forest_plane_y(inst, cw.xz) - frame.cam_pos.y + cm.y + inst.conform0.w;
                }
            } else {
                crown = inst.center.xyz - frame.cam_pos.xyz;
            }
            // GROVE-LOOK2: a Grove tree as its own instance carries its crown in far_normals (bit 31,
            // EngineWgpu.cpp): the same crown occlusion as a forest's Grove crown, for its leaves too.
            let grove_fn = section_materials[rec.section].far_normals;
            // Also a forest proxy whose mesh came without its crown table (the near level's cluster-LOD
            // mesh: twig_r 0, crown_debug red in r6_dbg 2026-11-14).
            if (twig_r <= 0.0 && (grove_fn & 0x80000000u) != 0u && (grove_fn & 0x2000u) == 0u) {
                twig_r = f32(grove_fn & 0xFFFu) * 0.1;
                twig_aspect = 1.0 + f32((grove_fn >> 26u) & 0x1Fu) * 0.125;
                let gc = world * vec4<f32>(0.0, f32((grove_fn >> 14u) & 0xFFFu) * 0.1, 0.0, 1.0);
                crown = gc.xyz - frame.cam_pos.xyz;
            }
            // the twig crown's centre is already the foliage centroid: no lift
            crown.y = crown.y + select(crown_y, 0.0, twig_r > 0.0);
            let d = world_pos - crown;
            let dl = length(d);
            if (twig_r > 0.0) {
                // ellipsoid space: y over the aspect (1 = the old ball)
                let de = vec3<f32>(d.x, d.y / twig_aspect, d.z);
                // GROVE-TWIG-FIX: the crown's own occlusion -- dark core and underside, open outer
                // shell and top -- since the cards carry no baked AO. Ambient only (the twig LODs
                // are `forestinterior`, so fs_gpu routes crown_ao to the ambient).
                let twig_rw = max(twig_r * length(world[1].xyz), 0.5);
                let twig_shell = clamp(length(de) / twig_rw, 0.0, 1.0);
                let twig_upper = clamp(de.y / twig_rw * 0.5 + 0.5, 0.0, 1.0);
                // GROVE-LOOK2: graded from the core (0.3 open at the mean leaf depth) to the shell (~0.8) and
                // the top (1). The old smoothstep(0.3, 0.95, 0.65 shell + 0.35 up) left almost every leaf
                // and card open (crown debug view r6_dbg 2026-11-14): no darker inner leaves.
                let twig_open = smoothstep(0.5, 1.0, 0.7 * twig_shell + 0.3 * twig_upper);
                let twig_occ = mix(1.0 - GROVE_TWIG_CROWN_AO, 1.0, twig_open);
                ofp_crown = min(twig_occ, 0.999);
                if (grove_baked_vis > 0.0 && gbv.v.x >= 0.0) {
                    // GROVE-BAKED-VIS: the card's own baked crown visibility in place of the analytic sun path
                    // (shell, ellipsoid / cone) and of the crown openness; packed after FOREST-INTERIOR below.
                    let to_sun = -frame.sun_dir_world.xyz;
                    let rl = length(d.xz);
                    let r_out = select(vec2<f32>(0.0), d.xz / max(rl, 1e-3), rl > 1e-3);
                    let v_sun = clamp(gbv.v.y + gbv.v.z * to_sun.y + gbv.v.w * dot(to_sun.xz, r_out), 0.0, 1.0);
                    baked_sun = pow(max(v_sun, 1e-4), grove_baked_vis);
                    baked_ao = pow(max(gbv.v.x, 1e-4), grove_baked_vis);
                } else if (grove_twig_crown_sun > 0.0 && (section_materials[rec.section].flags & SECTION_GROVE_TWIG) != 0u) {
                    // GROVE-LOOK2 round 4: the sun's path through this crown (fs_gpu reads crown_ao as that
                    // transmittance for twig cards and rebuilds the ambient openness from it).
                    let to_sun = -frame.sun_dir_world.xyz;
                    // round 7: start the path inside the shell (grove_twig_shell, faded in 25-55 m)
                    // round 8: the shell inset stands for a card's depth in a CLOSED stand -- forest trees only
                    // (INST_CANOPY_FOREST). On a lone single (MapTree) it put every card past 55 m 60 % deep into
                    // its own crown, so distant singles turned into black silhouettes (road-ways oblique, Morton).
                    let shell_k = select(0.0, grove_twig_shell, (inst.flags & INST_CANOPY_FOREST) != 0u);
                    let ds = de * (1.0 - shell_k * smoothstep(25.0, 55.0, length(world_pos)));
                    // ray-ellipsoid in the scaled space; t stays in world metres along the unit sun ray
                    let se = vec3<f32>(to_sun.x, to_sun.y / twig_aspect, to_sun.z);
                    let qa = max(dot(se, se), 1e-6);
                    let b = dot(ds, se);
                    let disc = b * b - qa * (dot(ds, ds) - twig_rw * twig_rw);
                    var path = 0.0;
                    if (disc > 0.0) {
                        let r = sqrt(disc);
                        path = (max(r - b, 0.0) - max(-r - b, 0.0)) / qa;
                    }
                    if (twig_aspect > 2.2) {
                        // a tall crown (conifer) is a CONE, not an ellipsoid: its whorls narrow upward, so the outer
                        // needles of the lower whorls see the sun past the ones above. Cone from the ellipsoid's
                        // vertical extent (+-aspect x radius) with a base 1.4 x the RMS radius; the path is the run
                        // up to where the cone's radius falls below this point's distance from the axis, over the
                        // sun's elevation (the sun here is mostly high; a low sun is capped at 4x).
                        let ch = twig_aspect * twig_rw;
                        let rb = 1.4 * twig_rw;
                        let ds_w = vec3<f32>(ds.x, ds.y * twig_aspect, ds.z);
                        let y_exit = ch - length(ds_w.xz) * (2.0 * ch) / rb;
                        path = max(y_exit - ds_w.y, 0.0) / max(to_sun.y, 0.25);
                    }
                    ofp_crown = clamp(exp(-grove_twig_crown_sun * path / twig_rw), 0.001, 0.999);
                }
            } else if (ofp_crown_ao > 0.0 && (section_materials[rec.section].far_normals & 0x2000u) == 0u) {
                // Crown radius ~ crown centre height above the plant's base (its origin; a forest
                // patch's per-tree crown height in model space).
                var crown_r = crown.y - (world[3].y - frame.cam_pos.y);
                if ((inst.flags & INST_CANOPY_FOREST) != 0u) {
                    crown_r = crown_centres[conform_sel].y + crown_y;
                }
                crown_r = max(crown_r, 1.0);
                let radial = clamp(dl / crown_r, 0.0, 1.0);
                let upper = clamp(d.y / crown_r * 0.5 + 0.5, 0.0, 1.0);
                let crown_open = smoothstep(0.2, 0.95, 0.55 * radial + 0.45 * upper);
                ofp_crown = mix(1.0 - clamp(ofp_crown_ao, 0.0, 1.0), 1.0, crown_open);
            }
            if (dl > 1e-3) {
                let grove_twig = (section_materials[rec.section].flags & SECTION_GROVE_TWIG) != 0u;
                let bend_w = select(select(bend, bend * grove_twig_bend, grove_twig), 0.0, grove_leaf);
                normal_ws = normalize(mix(normal_ws, d / dl, bend_w));
            }
            if (twig_r > 0.0) {
                normal_ws = grove_far_card_normal(normal_ws, world_pos, crown);
            }
        }
    }
    // RFG-181: Enfusion `NormalsToCamera` -- the far MLOD cross-billboards shade with normals
    // facing the viewer (RV's TreeAdvModNormals), radiating from a point FarLODDistanceOffset
    // metres behind the crown centre and FarLODHeightOffset metres up. Their authored normals
    // are the cards' own planes, so half of every billboard faced away from the sun and the
    // far forests drew near-black. world_pos is camera-relative: the camera is the origin.
    // RFG-185: EVERY crown names those offsets (class default 10 m / 0 m), not only the
    // billboards -- the "FarLOD" look. Past ~20 m a crown's card normals ease onto the same
    // radial field, so a mid-distance canopy shades as a rounded volume instead of a heap of
    // flat facets (forestHill against Workbench). The ramp is NOT measured (FAR_LOD_NORMAL_*).
    let far_normals = section_materials[rec.section].far_normals;
    if ((far_normals & 0x2000u) != 0u && (inst.flags & INST_CANOPY_FOREST) == 0u) {
        let centre = inst.center.xyz - frame.cam_pos.xyz;
        let centre_dist = length(centre);
        let away = centre / max(centre_dist, 1e-3);
        let dist = f32(far_normals & 0x1FFFu) * 0.1;
        let height = f32(bitcast<i32>(far_normals << 6u) >> 22u) * 0.1;
        let origin = centre + away * dist + vec3<f32>(0.0, height, 0.0);
        let d = world_pos - origin;
        let dl = length(d);
        if (dl > 1e-3) {
            var w = smoothstep(FAR_LOD_NORMAL_NEAR, FAR_LOD_NORMAL_FAR, centre_dist) * far_lod_normal_blend;
            if ((far_normals & 0x8000u) != 0u) { w = 1.0; }
            normal_ws = normalize(mix(normal_ws, d / dl, w));
        }
    }
    // Crown self-occlusion (Enfusion `GeometryAO*`): a radial cylinder about the
    // trunk axis in MODEL space -- the runtime form of the baked vertex colours
    // the .xob colour stream carries (alnus crown: openness fit R=0.74 against
    // byte2, dark core to open rim). `pos` is the undeformed authored vertex, so
    // the lookup is in the same frame the volume is authored in, exactly like
    // the baked-sky-visibility volume below. Gated like the bend (canopy cutout
    // sections) but independent of the authored-normals opt-out, and excluding
    // merged forests whose vertices live in patch space, not tree space.
    // Forests keep 1.0 (follow-up with the per-vertex crown table).
    var crown_ao = 1.0;
    // RFG-106: the model's own baked occlusion (xob colour byte 2, carried in UV set 2 with the
    // -7 sentinel V by the converter). Per vertex, so it is right in a merged forest's patch space
    // too, where the model-space volume below cannot be evaluated. Intensity from GeometryAO
    // when the material gives one.
    if (canopy != 0u && section_materials[rec.section].alpha_ref > 0.0 && uv1.y < -6.5 && uv1.y > -7.5) {
        // RFG-180: a negative intensity is an authored `GeometryAOIntensity 0` -- no occlusion.
        let ao_w = section_materials[rec.section].crown_ao_p0.w;
        if (ao_w >= 0.0) {
            crown_ao = clamp(mix(1.0 - select(1.0, ao_w, ao_w > 0.0), 1.0, clamp(uv1.x, 0.0, 1.0)), 0.0, 1.0);
        }
    } else if (canopy != 0u && (canopy & INST_CANOPY_FOREST) == 0u &&
        section_materials[rec.section].alpha_ref > 0.0) {
        let ao = section_materials[rec.section].crown_ao_p0;
        if (ao.w > 0.0) {
            let sh = section_materials[rec.section].crown_ao_p1;
            let r = length((pos.xz - ao.xz) / max(sh.y, 1e-3));
            let openness = smoothstep(0.0, 1.0, r);
            crown_ao = clamp(mix(1.0 - ao.w, 1.0, openness), 0.0, 1.0);
        }
    }
    if (ofp_crown < 1.0) { crown_ao = ofp_crown; }
    // FOREST-INTERIOR (EngineWgpu, `forestinterior` LODs): under a closed canopy the sky light falls
    // off toward the ground. Model y is height above the block's ground; the fragment shader applies
    // crown_ao to the ambient only for these sections, so sun through the canopy gaps keeps its strength.
    if ((section_materials[rec.section].flags & SECTION_FOREST_INTERIOR) != 0u) {
        let fi = section_materials[rec.section].crown_ao_p0.xy;
        let up = clamp(pos.y / max(fi.x, 0.1), 0.0, 1.0);
        let fi_k = mix(fi.y, 1.0, up * up * (3.0 - 2.0 * up));
        crown_ao = crown_ao * fi_k;
        // GROVE-BAKED-VIS: the stand's sky loss on the baked AO; the sun keeps its own (cascades see the neighbours)
        baked_ao = baked_ao * fi_k;
    }
    if (baked_sun >= 0.0) {
        crown_ao = grove_baked_pack(baked_sun, baked_ao);
    }
    var out: VsOut;
    out.clip = reverse_z(frame.proj * frame.view * vec4<f32>(world_pos, 1.0));
    if (weather_depth > 0.5) {
        out.clip = frame.weather_vp * vec4<f32>(world_pos + frame.cam_pos.xyz, 1.0);
        if (weather_depth > 1.5) { out.clip = frame.weather_far_vp * vec4<f32>(world_pos + frame.cam_pos.xyz, 1.0); }
    }
    out.uv = gbv.uv;
    out.uv1 = uv1;
    // BRANCH-WIND: the Grove band is bit patterns, not coordinates; the fragment shader gets the texture UV
    // as a model without a second set would (no band test there matches it either way).
    if (grove_wind_band(uv1)) {
        out.uv1 = gbv.uv;
    }
    if (uv1.y < -2.9 && uv1.y > -5.1) {
        // the tree's tint bucket rides in uv1.x's integer part (every vertex of the instance carries the
        // same one, so interpolation keeps it); the fraction stays the limb phase. An evergreen leaf
        // (SEASON-LEAVES, uv1.x >= 32) keeps its +64 so the fragment shader can leave it green.
        out.uv1.x = fract(uv1.x) + 2.0 * floor(tree_h * 16.0) + select(0.0, 64.0, uv1.x >= 32.0);
    }
    out.world_pos = world_pos;
    out.normal = normal_ws;
#ifdef NATIVE_PBR_TANGENTS
    out.authored_tangent = vec3<f32>(0.0);
    out.authored_binormal = vec3<f32>(0.0);
    let tangent_flags = section_materials[rec.section].flags;
    let tangent_admitted = (tangent_flags & (SECTION_NATIVE_PBR_NORMALS | SECTION_NATIVE_PBR_TANGENTS)) ==
        (SECTION_NATIVE_PBR_NORMALS | SECTION_NATIVE_PBR_TANGENTS) && mode == 0.0 && canopy == 0u;
    if (tangent_admitted) {
        let basis = native_pbr_authored_frame(rot, authored_tangent, authored_binormal, norm);
        if (native_pbr_valid_axis(basis[2])) {
            out.authored_tangent = basis[0];
            out.authored_binormal = basis[1];
            out.normal = basis[2];
        }
    }
#endif
    out.fog = fog_factor(length(world_pos));
    out.section = rec.section;
    // Vegetation = any canopy flag (bush/tree/forest cover the whole vegetation MapType set);
    // gates the foliage lighting in fs_gpu so non-plant cutouts don't get the leaf look.
    var is_veg = select(0u, 1u, canopy != 0u);
    if (leaf_shade > 0.5 && canopy != 0u && !(uv1.y < -2.9 && uv1.y > -5.1)) {
        // LEAF-SHADE per-tree tint bucket (1..255) in bits 8..15; is_veg stays nonzero.
        var seed_xz = inst.center.xz;
        if ((inst.flags & INST_CANOPY_FOREST) != 0u) {
            seed_xz = (world * vec4<f32>(crown_centres[conform_sel].xyz, 1.0)).xz;
        }
        let c = bitcast<vec2<u32>>(vec2<i32>(floor(seed_xz * 2.0)));
        var h = c.x * 747796405u + c.y * 2891336453u;
        h = ((h >> ((h >> 28u) + 4u)) ^ h) * 277803737u;
        h = (h >> 22u) ^ h;
        is_veg = is_veg | ((1u + (h % 255u)) << 8u);
    }
    // GROVE-SEASONS: the tree's 16-bit season seed in bits 16..31 (fs_gpu / the prepasses read it back with
    // retained_tree_seed). Only on a section with a season kind, which OP_GROVE_SEASONS (default on) sets.
    let season_flags = section_materials[rec.section].flags;
    var season_seed = 0u;
    // An instance without a canopy flag still gets a seed of its own (its instance index, which fs_gpu
    // reads back from model_id), never a shared 0: look run 2 lost every far crown at once that way.
    // Only while the season does something (summer: both lanes 0) -- the per-vertex seed (a crown-centre load
    // and a hash) cost +2-3 ms at the forest poses when it ran in July too (look run 3, 2026-11-18).
    if (grove_season_kind(season_flags) != 0u && (frame.relief.z > 0.0 || frame.relief.w != 0.0)) {
        if (canopy != 0u) {
            var sxz = inst.center.xz;
            if ((inst.flags & INST_CANOPY_FOREST) != 0u) {
                sxz = (world * vec4<f32>(crown_centres[conform_sel].xyz, 1.0)).xz;
            }
            season_seed = grove_tree_seed(sxz);
            is_veg = is_veg | (season_seed << 16u);
        } else {
            season_seed = grove_season_mix(rec.instance) & 0xffffu;
        }
    }
    // Explicit actual-owner proof; CPU admission permits rigid or Keep-only visual
    // LODs. Keep retains roof height above SurfaceY. Pinned On vertices, forest
    // planes, proxies and vegetation remain excluded in colour and both prepasses.
    let snow_conform = mode == 0.0 || (mode == 2.0 && conform_sel <= 1u);
    // Existing flat lane: bit0 snow, bit1 grounded rigid paving. No extra varyings.
    let surface_receivers = select(0u, (inst.flags >> 7u) & 3u, canopy == 0u && snow_conform);
#ifdef NATIVE_PBR_TANGENTS
    out.vegetation_receivers = vec2<u32>(is_veg, surface_receivers);
#else
    out.is_veg = is_veg;
    out.surface_receivers = surface_receivers;
#endif
    let tree_proof = select(0.0, inst.conform2.w, canopy == INST_CANOPY_TREE);
    var tree_snow_values = vec2<f32>(tree_snow_height(pos.y, inst.conform0.y, inst.conform0.z, tree_proof), inst.conform1.x);
    // Separate exact-stock owner proof, carried in existing lanes. Forest mode1
    // plane coefficients and per-vertex component selectors are never repurposed.
    if (canopy == INST_CANOPY_FOREST && inst.conform2.w == 2.0 && (mode == 0.0 || mode == 1.0)) {
        tree_snow_values = vec2<f32>(0.0, -2.0);
    }
    // Undeformed model-space position: the baked volume is a property of the AUTHORED model, so
    // the lookup must use the authored vertex, not a terrain-conformed one.
    out.model_pos = pos;
    // BLACK-UG A: one buffer load when no crater exists (crater_active), the same gate surface_y takes.
    let crater_dip = min(crater_height_offset(world_pos.xz + frame.cam_pos.xz), 0.0);
#ifdef NATIVE_PBR_TANGENTS
    out.crown_tree_snow = vec4<f32>(crown_ao, tree_snow_values, crater_dip);
#else
    out.crown_ao = crown_ao;
    out.tree_snow = vec3<f32>(tree_snow_values, crater_dip);
#endif
    out.model_id = rec.instance; // instance + LOD-TIMED-FADE tag, see retained_model
    out.model_rot0 = world[0].xyz;
    out.model_rot1 = world[1].xyz;
    out.model_rot2 = world[2].xyz;
    // SEASON-LEAVES: a leaf autumn or winter has taken collapses (w = 0, no fragments) in every pass
    // that runs vs_gpu -- colour, both prepasses, the weather depth -- the same leaf in each.
    if (canopy != 0u && season_leaf_gone(uv1, tree_h, section_materials[rec.section].alpha_ref > 0.0)) {
        out.clip = vec4<f32>(0.0);
    }
    // GROVE-SEASONS: a near-level leaf piece the season has taken, in every pass vs_gpu feeds.
    if (grove_piece_gone(uv1, season_flags, season_seed, frame.relief.z, frame.relief.w,
                         section_materials[rec.section].alpha_ref > 0.0)) {
        out.clip = vec4<f32>(0.0);
    }
    return out;
}

// Unpack one tangent-space normal from a NOHQ sample.
//
// PACKING: Arma 3's `_nohq` maps (and Arma 2's, and DayZ's) are DXT5nm — X lives in the
// ALPHA channel, Y in GREEN, R and B carry nothing usable, and Z is reconstructed as
// sqrt(1 - x^2 - y^2) because the map is a unit vector by construction (so the sign is +Z).
// This is the same decode the per-draw path (shader3d.wgsl) and the pre-MAT-048 code used;
// it is factored out here only so the further Multi layers decode identically.
//
// It matters that this is a FUNCTION and not an inline lerp of texels: two `_nohq` samples
// must be unpacked BEFORE they are blended. A weighted sum of packed texels is not the
// packing of the weighted sum — A and G are linear in x/y, but the reconstructed z is not,
// so mixing raw texels tilts the surface wrongly exactly where the mask transitions, which
// is the seam the blend exists to hide.
// (`texel`, not `sample`: WGSL reserves `sample` as an interpolation enumerant.)
fn decode_nohq_packed(texel: vec4<f32>, rg_packed: bool) -> vec3<f32> {
    // (r, g) for a compressed Enfusion `_NMO` (SECTION_NORMAL_RG), (a, g) for everything
    // else. `select` rather than a branch: both channels are already in the fetched texel,
    // so there is nothing to skip and nothing to make non-uniform.
    var xy = vec2<f32>(select(texel.a, texel.r, rg_packed), texel.g) * 2.0 - vec2<f32>(1.0);
    if (matdbg_flag(MATDBG_INVERT_NORMAL_Y)) {
        xy.y = -xy.y;
    }
    return vec3<f32>(xy, sqrt(max(0.0, 1.0 - dot(xy, xy))));
}

// The colour fragment body, shared by the two entries below. It discards (the cutout alpha
// test), which is why the hardware cannot test depth before running it -- unless the entry
// says so (REN-OBJ-004).
fn retained_is_veg(in: VsOut) -> u32 {
#ifdef NATIVE_PBR_TANGENTS
    return in.vegetation_receivers.x;
#else
    return in.is_veg;
#endif
}
// GROVE-SEASONS: the tree's season seed (vs_gpu, is_veg bits 16..31).
fn retained_tree_seed(in: VsOut) -> u32 {
    let s = retained_is_veg(in) >> 16u;
    return select(grove_season_mix(in.model_id & TIMED_INST_MASK) & 0xffffu, s, s != 0u);
}
// GROVE-SEASONS: a Grove card texel (0 keep, 1 fallen, 2 twig haze), the same answer in fs_gpu, both
// prepasses and the weather depth (same uv, sample and bias as each one's alpha test).
// `fw`: fwidth of the uv, taken by the caller in uniform control flow.
fn retained_card_season(in: VsOut, sm: SectionMaterial, rgb: vec3<f32>, uv: vec2<f32>, fw: vec2<f32>) -> u32 {
    if (sm.alpha_ref <= 0.0 || grove_season_kind(sm.flags) == 0u || !(frame.relief.z > 0.0)) {
        return 0u;
    }
    return grove_card_texel(uv, rgb, sm.flags, retained_tree_seed(in), frame.relief.z, frame.relief.w,
                            grove_season_haze(length(in.world_pos), frame.relief.z), grove_season_cells(fw));
}
// GROVE-SEASONS autumn palette, linear (sRGB in the comments). Early = the warm yellows and oranges of early-
// to mid-October; late = the russet and chestnut browns that take over late October-November and hang on as
// dry leaves. Per kind: 2 beech/hornbeam, 3 oak/chestnut, 4 yellow (birch, lime, aspen, poplar, willow,
// hazel, robinia), 5 red (maple, rowan, cherry, pear), else mixed (shrubs, generic).
fn grove_autumn_tone(kind: u32, pick: f32, late: bool) -> vec3<f32> {
    // Look run 1 (2026-11-18): the first, purer tones (blue ~0) went red under the tonemapper and read as
    // one red-orange wood; these keep some blue and more green, so October reads yellow-orange.
    if (late) {
        if (kind == 2u) { return select(vec3<f32>(0.402, 0.122, 0.030), vec3<f32>(0.287, 0.093, 0.027), pick > 0.6); } // (170,98,48) chestnut, (146,86,46) russet brown
        if (kind == 3u) { return select(vec3<f32>(0.381, 0.150, 0.037), vec3<f32>(0.246, 0.107, 0.034), pick > 0.55); } // (166,108,54) russet, (136,92,52) chestnut
        if (kind == 5u) { return select(vec3<f32>(0.371, 0.117, 0.032), vec3<f32>(0.305, 0.072, 0.025), pick > 0.6); } // (164,96,50), (150,76,44)
        if (kind == 4u) { return select(vec3<f32>(0.515, 0.223, 0.045), vec3<f32>(0.352, 0.127, 0.032), pick > 0.6); } // (190,130,60) tawny, (160,100,50)
        return select(vec3<f32>(0.381, 0.127, 0.034), vec3<f32>(0.262, 0.107, 0.037), pick > 0.6); // (166,100,52), (140,92,54)
    }
    if (kind == 2u) {
        if (pick < 0.45) { return vec3<f32>(0.823, 0.392, 0.048); } // (234,168,62) golden orange
        if (pick < 0.75) { return vec3<f32>(0.761, 0.515, 0.080); } // (226,190,80) yellow
        return vec3<f32>(0.730, 0.262, 0.037);                       // (222,140,54) copper orange
    }
    if (kind == 3u) {
        if (pick < 0.45) { return vec3<f32>(0.617, 0.352, 0.065); } // (206,160,72) golden brown
        if (pick < 0.80) { return vec3<f32>(0.701, 0.434, 0.080); } // (218,176,80) ochre gold
        return vec3<f32>(0.578, 0.305, 0.061);                       // (200,150,70)
    }
    if (kind == 4u) {
        if (pick < 0.50) { return vec3<f32>(0.807, 0.552, 0.065); } // (232,196,72) golden yellow
        if (pick < 0.80) { return vec3<f32>(0.730, 0.617, 0.117); } // (222,206,96) lemon gold
        return vec3<f32>(0.839, 0.402, 0.045);                       // (236,170,60) yellow orange
    }
    if (kind == 5u) {
        if (pick < 0.40) { return vec3<f32>(0.761, 0.156, 0.034); } // (226,110,52) red orange
        if (pick < 0.80) { return vec3<f32>(0.839, 0.305, 0.040); } // (236,150,56) orange
        return vec3<f32>(0.604, 0.068, 0.027);                       // (204,74,46) scarlet
    }
    if (pick < 0.55) { return vec3<f32>(0.791, 0.527, 0.065); }     // (230,192,72) yellow
    if (pick < 0.90) { return vec3<f32>(0.807, 0.305, 0.042); }     // (232,150,58) orange
    return vec3<f32>(0.644, 0.117, 0.032);                           // (210,96,50) red accent
}
// GROVE-SEASONS colour of a Grove leaf / card texel: `raw` is the atlas texel (leafness), `c` the albedo so
// far. Spring: pale yellow-green new leaves. Autumn: each leaf cluster (a 11 cm cell of the model) turns at
// its own point of the tree's season, to its own warm tone, leaning to its tree's part of the palette; brown
// takes over as the leaves come down. Evergreens: a little duller and darker through the winter. Twig haze:
// grey-brown wood. The texel's lightness is kept; the autumn tones skip the Grove green grade (they are no
// longer green), which is what lets a sunlit yellow crown glow against the summer-dark conifers.
fn grove_season_colour(c: vec3<f32>, raw: vec3<f32>, kind: u32, seed: u32, loss: f32, turn: f32,
                       model_pos: vec3<f32>, haze: bool) -> vec3<f32> {
    let luma_w = vec3<f32>(0.2126, 0.7152, 0.0722);
    if (haze) {
        let q = bitcast<vec3<u32>>(vec3<i32>(floor(model_pos * 4.0)));
        let v = f32(grove_season_mix(q.x ^ grove_season_mix(q.y ^ grove_season_mix(q.z ^ seed))) & 0xffu) / 255.0;
        return GROVE_TWIG_HAZE * (0.8 + 0.4 * v);
    }
    let leaf = grove_season_leafness(raw);
    let lum = dot(c, luma_w);
    if (leaf < GROVE_LEAF_TEXEL) {
        // The twig wood baked into a card: dark young shoots under a summer crown, but a bare winter crown
        // in sun is light grey fine twigs. Lifted and greyed as the leaves go (look run 5: the far bare wood
        // still read as one dark-brown mass).
        let bare = smoothstep(0.5, 1.0, loss) * select(0.0, 1.0, kind != GROVE_SEASON_EVERGREEN);
        let grey = vec3<f32>(lum) * vec3<f32>(1.04, 1.0, 0.95);
        return mix(c, mix(c, grey, 0.4) * 1.55, bare);
    }
    if (kind == GROVE_SEASON_EVERGREEN) {
        let w = smoothstep(0.5, 1.0, loss) * leaf;
        let dull = mix(c, vec3<f32>(lum) * vec3<f32>(1.02, 1.0, 0.92), 0.2) * 0.93;
        return mix(c, dull, w);
    }
    if (turn < 0.0) {
        return mix(c, c * vec3<f32>(1.20, 1.24, 0.70), -turn * leaf);
    }
    let t = grove_season_turn(turn, kind, seed);
    if (!(t > 0.0)) {
        return c;
    }
    let q = bitcast<vec3<u32>>(vec3<i32>(floor(model_pos * 9.0)));
    let h = grove_season_mix(q.x ^ grove_season_mix(q.y ^ grove_season_mix(q.z ^ (seed * 2654435761u))));
    let when = f32(h & 0xffffu) / 65536.0;
    let which = f32((h >> 16u) & 0xffu) / 255.0;
    let which2 = f32((h >> 24u) & 0xffu) / 255.0;
    let amount = smoothstep(when * 0.65, when * 0.65 + 0.35, t) * leaf;
    if (amount <= 0.0) {
        return c;
    }
    let lean = f32((seed >> 12u) & 0xfu) / 15.0;
    // brown: ~10 % of the coloured leaves in early October, a third by late October, most in November and
    // every dry leaf of the winter; oak a little browner throughout
    let tl = grove_season_loss(loss, turn, kind, seed);
    let brown_share = clamp(0.06 + 0.95 * smoothstep(0.08, 0.85, tl) + select(0.0, 0.12, kind == 3u), 0.0, 1.0);
    let late = which2 < brown_share;
    var tone = grove_autumn_tone(kind, clamp(mix(which, lean, 0.4), 0.0, 0.999), late);
    // the dry leaves an oak or beech holds through the winter are pale tan-copper, not russet
    tone = mix(tone, vec3<f32>(0.305, 0.156, 0.061), smoothstep(0.85, 1.0, loss)); // (150,110,70)
    let gain = select(1.0, 0.85, late);
    let turned = tone * (min(lum * gain, 0.30) / max(dot(tone, luma_w), 1e-4));
    return mix(c, turned, amount);
}
fn retained_surface_receivers(in: VsOut) -> u32 {
#ifdef NATIVE_PBR_TANGENTS
    return in.vegetation_receivers.y;
#else
    return in.surface_receivers;
#endif
}

fn retained_snow_receiver(in: VsOut) -> bool {
    let sm = section_materials[in.section];
    // Retained draws are opaque/cutout. Original base alpha drives their discard
    // and A2C coverage independently of the RGB-only snow material layer.
    return (retained_surface_receivers(in) & 1u) != 0u &&
        (sm.flags & (SECTION_REFLECTIVE | SECTION_NIGHT_EMITTER | SECTION_NO_OBJECT_SNOW)) == 0u &&
        dot(sm.emissive.rgb, sm.emissive.rgb) < 1e-8 && dot(in.normal, in.normal) > 1e-8;
}

fn retained_ground_receiver(in: VsOut) -> bool {
    if ((retained_surface_receivers(in) & 2u) == 0u || frame.ground_weather.x <= 0.18 || linear <= 0.5 ||
        retained_is_veg(in) != 0u) { return false; }
    let sm = section_materials[in.section];
    if ((sm.flags & (SECTION_REFLECTIVE | SECTION_NIGHT_EMITTER)) != 0u ||
        dot(sm.emissive.rgb, sm.emissive.rgb) >= 1e-8) { return false; }
    return rigid_ground_fragment(in.world_pos + frame.cam_pos.xyz, in.normal, in.world_pos);
}

fn retained_tree_snow_values(in: VsOut) -> vec2<f32> {
#ifdef NATIVE_PBR_TANGENTS
    return in.crown_tree_snow.yz;
#else
    return in.tree_snow.xy;
#endif
}
fn retained_crater_dip(in: VsOut) -> f32 {
#ifdef NATIVE_PBR_TANGENTS
    return in.crown_tree_snow.w;
#else
    return in.tree_snow.z;
#endif
}
fn retained_crown_ao(in: VsOut) -> f32 {
#ifdef NATIVE_PBR_TANGENTS
    return in.crown_tree_snow.x;
#else
    return in.crown_ao;
#endif
}
fn retained_ground_dip(in: VsOut) -> f32 {
    return retained_crater_dip(in);
}
fn retained_tree_snow_cover(in: VsOut) -> f32 {
    let sm = section_materials[in.section];
    if (sm.alpha_ref <= 0.0 || linear <= 0.5 ||
        (sm.flags & (SECTION_REFLECTIVE | SECTION_NIGHT_EMITTER)) != 0u) { return 0.0; }
    if (retained_tree_snow_values(in).y == -2.0) {
        return forest_snow_coverage(in.world_pos, forest_snow_sample_uv(in.uv, sm.sampler_idx),
            (sm.flags >> 16u) & 255u);
    }
    return tree_snow_coverage(in.world_pos, retained_tree_snow_values(in).x, retained_tree_snow_values(in).y);
}

// Raw baked sky is only a conservative FAR fallback: diffuse light through a side window
// is not rain proof. Require a real complete volume and almost fully open raw visibility;
// artistic AO strength/floor never enter this admission. Missing/pending volume stays dry.
fn retained_snow_exposure(in: VsOut) -> f32 {
    if (!retained_snow_receiver(in) || (frame.snow_surface.x <= 0.0 && frame.snow_surface.w <= 0.0)) { return 0.0; }
    if (interior_rain_coverage(in.world_pos + frame.cam_pos.xyz) >= 1.0) { return 0.0; }
    let m = retained_model(in.model_id) * 2u;
    if (m + 1u >= arrayLength(&sky_volume_meta) || sky_volume_meta[m + 1u].w < 0.5) { return 0.0; }
    let base = u32(sky_volume_meta[m].w);
    let count = SKY_VOL_X * SKY_VOL_Y * SKY_VOL_Z;
    let len = arrayLength(&sky_volume_data);
    if (base > len || count > len - min(base, len)) { return 0.0; }
    let raw = clamp(sky_vol_sample(retained_model(in.model_id), in.model_pos).w, 0.0, 1.0);
    return object_snow_baked_exposure(raw, true);
}

// The opaque Basic preview uses the authored channel scales before its existing
// legacy-BRDF approximation. AO is independent; cutout alpha is never an input.
fn native_pbr_scaled_channels(channels: vec3<f32>, scales: vec4<f32>) -> vec3<f32> {
    // Multi's mask tag must never become a Basic roughness/metalness scale.
    let channel_scales = select(scales, vec4<f32>(1.0, 1.0, 0.0, 0.0), scales.w > 0.5);
    return vec3<f32>(clamp(channels.x * channel_scales.x, 0.08, 1.0),
                     clamp(channels.y * channel_scales.y, 0.0, 1.0),
                     clamp(channels.z, 0.0, 1.0));
}

// Multi's independently opted-in contract. Saturate each authored mask channel
// before the established missing-layer removal and overpaint normalization.
fn native_pbr_mask_channels(mask: vec3<f32>, scales: vec4<f32>) -> vec3<f32> {
    if (scales.w <= 0.5) { return mask; }
    return clamp(mask * scales.xyz, vec3<f32>(0.0), vec3<f32>(1.0));
}

// Standard detail masks sharpen and bias each channel before layer composition.
fn native_pbr_detail_mask(mask: f32, detail: f32, sharpness: f32, offset: f32) -> f32 {
    return clamp((mask + offset) * (sharpness + 1.0) - sharpness + detail * sharpness, 0.0, 1.0);
}

// Successive standard blends: each later layer covers the preceding composite.
fn native_pbr_ordered_weights(mask: vec3<f32>) -> vec4<f32> {
    let remaining = vec3<f32>(1.0) - mask;
    return vec4<f32>(remaining.x * remaining.y * remaining.z,
                     mask.x * remaining.y * remaining.z,
                     mask.y * remaining.z, mask.z);
}

// RFG-188: the cutout variant is drawn double-sided (cull.rs build_gpu_pipeline, its `None` twin)
// because Reforger draws a crown's cards from both sides -- culled, half of every crown's cards
// vanished from any viewpoint and a full lime tree read as bare branches beside Reforger's. Only
// native crowns (far_normals bit 13) keep their back faces; every other cutout section (OFP and
// Arma foliage, fences, nets) rejects them here, exactly as the culled pipeline did.
fn cutout_back_face_rejected(front: bool, section: u32) -> bool {
    return !front && (section_materials[section].far_normals & 0x2000u) == 0u;
}

// FOREST-VOX hand-over: a voxel-replaced level's sections (SECTION_VOX_FADE, set by
// cull.rs set_vox_levels) dither out over [VOX_MIN_DIST, +VOX_BAND] while forest_vox/vox.wgsl
// dithers in with the complementary test on the same screen-stable per-pixel threshold, so the
// mesh and the volume cross-fade instead of swapping. Main view only: a reflection (clip plane
// set) keeps the mesh, as the cull does.
const SECTION_VOX_FADE: u32 = 1048576u;
const VOX_MIN_DIST: f32 = 250.0;
const VOX_BAND: f32 = 20.0;
const VOX_BAND_FRAC: f32 = 0.15;
fn vox_fade_dither(p: vec2<f32>) -> f32 {
    return fract(52.9829189 * fract(dot(floor(p), vec2<f32>(0.06711056, 0.00583715))));
}
fn vox_fade_rejected(section: u32, world_pos: vec3<f32>, frag: vec2<f32>) -> bool {
    if ((section_materials[section].flags & SECTION_VOX_FADE) == 0u ||
        dot(frame.clip_plane.xyz, frame.clip_plane.xyz) > 0.0) {
        return false;
    }
    // Band start: where the first replaced level (resolution in _pad_np1) is first selected at this
    // frame's LOD metric k (frame.skyvisb.w), never nearer than VOX_MIN_DIST -- cull.wgsl vox_band.
    let k = frame.skyvisb.w;
    let r_far = bitcast<f32>(section_materials[section]._pad_np1);
    let start = max(VOX_MIN_DIST, select(1e30, r_far / k, k > 0.0));
    let f = clamp((length(world_pos) - start) / max(VOX_BAND, VOX_BAND_FRAC * start), 0.0, 1.0);
    return vox_fade_dither(frag) < f;
}

// TREE-LOD-FADE (cull.wgsl classify): a `lodfade` model's LOD 0 sections carry SECTION_LOD_FADE_OUT, its
// LOD 1 sections SECTION_LOD_FADE_IN, both with LOD 1's resolution in _pad_np2. Per pixel, its distance
// against the switch distance d1 = r1 / k (k = this frame's LOD metric, frame.skyvisb.w) gives the fade f
// over d1 * (1 +- LOD_FADE_W); the same screen-door threshold keeps exactly one of the two levels, so the
// pair is never both drawn nor both missing at a pixel (opaque depth, no blend). Reflections (clip plane)
// and every other view draw one level and never reach this.
const SECTION_LOD_FADE_OUT: u32 = 2097152u; // cull.rs SECTION_LOD_FADE_OUT
const SECTION_LOD_FADE_IN: u32 = 4194304u;  // cull.rs SECTION_LOD_FADE_IN
const LOD_FADE_W: f32 = 0.15;               // mirrors cull.wgsl
fn lod_fade_rejected(section: u32, world_pos: vec3<f32>, frag: vec2<f32>, tagged: u32, model_pos: vec3<f32>) -> bool {
    let fl = section_materials[section].flags;
    let code = tagged >> 24u;
    if (code != 0u) {
        return timed_fade_rejected(fl, code, tagged & TIMED_INST_MASK, model_pos, frag);
    }
    if ((fl & (SECTION_LOD_FADE_OUT | SECTION_LOD_FADE_IN)) == 0u ||
        dot(frame.clip_plane.xyz, frame.clip_plane.xyz) > 0.0) {
        return false;
    }
    let k = frame.skyvisb.w;
    if (k <= 0.0) {
        return false;
    }
    let d1 = bitcast<f32>(section_materials[section]._pad_np2) / k;
    let f = clamp((length(world_pos) - d1 * (1.0 - LOD_FADE_W)) / max(2.0 * LOD_FADE_W * d1, 1e-3), 0.0, 1.0);
    let t = vox_fade_dither(frag);
    if ((fl & SECTION_LOD_FADE_OUT) != 0u) {
        return t < f;
    }
    return t >= f;
}

// LOD-TIMED-FADE (cull.wgsl lod_timed, WGR_LOD_TIMED_FADE=1): a tagged record is one of the two levels of
// a hand-over that started (code & 127) - 1 of 126 steps into its fade_ms ago. The incoming level keeps
// the pixels whose screen-door threshold is below the progress f, the outgoing one the rest, so the two
// never overlap nor leave a hole. A `lodfade` block's sections say their own level (FADE_OUT = LOD 0,
// FADE_IN = LOD 1); which level a pixel belongs to comes from the fade cell of its model position, the
// same 4 x 4 FADE_CELL split the cull latched (world[1].w / world[2].w payloads: cells now / before on LOD 1).
const FADE_CELL: f32 = 16.0; // mirrors cull.wgsl
const TIMED_CODE_DRAW_ALL: u32 = 128u;
fn timed_fade_rejected(fl: u32, code: u32, inst: u32, model_pos: vec3<f32>, frag: vec2<f32>) -> bool {
    if (code == TIMED_CODE_DRAW_ALL) {
        return false;
    }
    let f = f32((code & 127u) - 1u) / 126.0;
    let t = vox_fade_dither(frag);
    if ((fl & (SECTION_LOD_FADE_OUT | SECTION_LOD_FADE_IN)) != 0u) {
        // cull.wgsl timed_store: the state word is the mantissa payload of world[1].w | world[2].w << 16
        let w_st = instances[inst].world;
        let st = (bitcast<u32>(w_st[1].w) & 0xFFFFu) | ((bitcast<u32>(w_st[2].w) & 0xFFFFu) << 16u);
        let cx = u32(clamp(floor(model_pos.x / FADE_CELL) + 2.0, 0.0, 3.0));
        let cz = u32(clamp(floor(model_pos.z / FADE_CELL) + 2.0, 0.0, 3.0));
        let c = cx + 4u * cz;
        let now_lvl = (st >> c) & 1u;
        let before = (st >> (16u + c)) & 1u;
        let mine = select(0u, 1u, (fl & SECTION_LOD_FADE_IN) != 0u);
        if (now_lvl == before) {
            return mine != now_lvl;
        }
        return select((t < f), (t >= f), mine == now_lvl);
    }
    return select((t >= f), (t < f), (code & 128u) != 0u);
}

#ifdef BARK_POM
// BARK-POM (WGR_BARK_POM=1, default off; compiled out when off): parallax occlusion on the bark of the
// generated forest trees (`barkpom` LODs, SECTION_BARK_POM). The height is the bark albedo's own
// luminance (crevices are the dark texels), so no extra texture is bound. A short linear march in the
// cotangent frame (the same derivative frame the normal map uses) plus one secant refinement, fading to
// the plain UV between BARK_POM_NEAR and BARK_POM_FAR metres: beyond that the result is exact non-POM.
const BARK_POM_NEAR: f32 = 8.0;
const BARK_POM_FAR: f32 = 14.0;
// TREES-QUALITY: 0.014 -> 0.02 with the photo-scan barks (their crevices are baked dark, so the luminance height
// follows the scan's real relief): ~2.4 cm, an oak or pine ridge.
const BARK_POM_DEPTH: f32 = 0.02; // UV units (bark tiles every 1.2 m)
const BARK_POM_STEPS: i32 = 8;
fn bark_pom_h(tex: u32, smp: u32, uv: vec2<f32>, gx: vec2<f32>, gy: vec2<f32>) -> f32 {
    let c = textureSampleGrad(textures[tex], samplers[smp], uv, gx, gy).rgb;
    return clamp(dot(c, vec3<f32>(0.3, 0.59, 0.11)) * 1.6, 0.0, 1.0);
}
fn bark_pom_uv(in: VsOut) -> vec2<f32> {
    let sm = section_materials[in.section];
    let dist = length(in.world_pos);
    let k = 1.0 - smoothstep(BARK_POM_NEAR, BARK_POM_FAR, dist);
    let dwx = dpdx(in.world_pos);
    let dwy = dpdy(in.world_pos);
    let gx = dpdx(in.uv);
    let gy = dpdy(in.uv);
    if ((sm.flags & SECTION_BARK_POM) == 0u || k <= 0.0) { return in.uv; }
    var n = cross(dwx, dwy);
    let nl = length(n);
    if (nl <= 1e-12) { return in.uv; }
    n = n / nl;
    let v = normalize(-in.world_pos);
    if (dot(n, v) < 0.0) { n = -n; }
    let tr = cross(dwy, n) * gx.x + cross(n, dwx) * gy.x;
    let br = cross(dwy, n) * gx.y + cross(n, dwx) * gy.y;
    let s2 = max(dot(tr, tr), dot(br, br));
    if (s2 <= 0.0) { return in.uv; }
    let inv = inverseSqrt(s2);
    let vt = vec3<f32>(dot(v, tr * inv), dot(v, br * inv), max(dot(v, n), 0.15));
    // the march in UV per step; depth runs 0 (the top surface) to 1 (the deepest crevice)
    let delta = -vt.xy / vt.z * (BARK_POM_DEPTH * k) / f32(BARK_POM_STEPS);
    var uv = in.uv;
    var depth = 0.0;
    var prev_uv = uv;
    var prev_gap = 0.0;
    let step = 1.0 / f32(BARK_POM_STEPS);
    for (var i = 0; i < BARK_POM_STEPS; i++) {
        let surface = 1.0 - bark_pom_h(sm.texture_slot, sm.sampler_idx, uv, gx, gy);
        let gap = surface - depth;
        if (gap <= 0.0) {
            let w = prev_gap / max(prev_gap - gap, 1e-5);
            return mix(prev_uv, uv, w);
        }
        prev_uv = uv;
        prev_gap = gap;
        uv = uv + delta;
        depth = depth + step;
    }
    return uv;
}
#endif

#ifdef OBJECT_POM
// OBJECT-POM (the development guidelines 1f2, 2026-11-07; WGR_OBJECT_POM=1 or OP_COAST_ROCKS=1, compiled out otherwise): parallax
// occlusion on objects whose LOD says `objectpom` (SECTION_OBJECT_POM): the shore rocks (@OP_CoastRocks) and the
// forest floor's stones. The generalisation of the forest trees' BARK-POM: the height rides the section's own
// normal map in its unused R channel (the _nohq layout keeps x in A, y in G, z in B), written by the pack builders
// from the Megascans displacement where the download has one, else integrated from the normal map. The relief
// depth is in METRES (OBJECT_POM_DEPTH) and turned into UV per pixel from the UV-to-world scale of the surface, so a
// 1 m boulder and a 10 m shelf with the same 1K atlas get the same real relief. A linear march in the cotangent
// frame plus one secant refinement; full depth to OBJECT_POM_NEAR m, the plain UV past OBJECT_POM_FAR m.
const SECTION_OBJECT_POM: u32 = 32768u; // WGR_MODEL_SECTION_OBJECT_POM
const OBJECT_POM_NEAR: f32 = 12.0;
const OBJECT_POM_FAR: f32 = 18.0;
const OBJECT_POM_DEPTH: f32 = 0.035; // metres
const OBJECT_POM_STEPS: i32 = 10;
fn object_pom_uv(in: VsOut) -> vec2<f32> {
    let sm = section_materials[in.section];
    let dist = length(in.world_pos);
    let k = 1.0 - smoothstep(OBJECT_POM_NEAR, OBJECT_POM_FAR, dist);
    let dwx = dpdx(in.world_pos);
    let dwy = dpdy(in.world_pos);
    let gx = dpdx(in.uv);
    let gy = dpdy(in.uv);
    if ((sm.flags & SECTION_OBJECT_POM) == 0u || sm.normal_slot == 0u || k <= 0.0) { return in.uv; }
    var n = cross(dwx, dwy);
    let nl = length(n);
    if (nl <= 1e-12) { return in.uv; }
    n = n / nl;
    let v = normalize(-in.world_pos);
    if (dot(n, v) < 0.0) { n = -n; }
    let tr = cross(dwy, n) * gx.x + cross(n, dwx) * gy.x;
    let br = cross(dwy, n) * gx.y + cross(n, dwx) * gy.y;
    let s2 = max(dot(tr, tr), dot(br, br));
    if (s2 <= 0.0) { return in.uv; }
    let inv = inverseSqrt(s2);
    let vt = vec3<f32>(dot(v, tr * inv), dot(v, br * inv), max(dot(v, n), 0.15));
    // UV units per metre along the surface (pixel footprint in UV over the same in world)
    let uv_per_m = (length(gx) + length(gy)) / max(length(dwx) + length(dwy), 1e-6);
    let delta = -vt.xy / vt.z * (OBJECT_POM_DEPTH * k * uv_per_m) / f32(OBJECT_POM_STEPS);
    var uv = in.uv;
    var depth = 0.0;
    var prev_uv = uv;
    var prev_gap = 0.0;
    let step = 1.0 / f32(OBJECT_POM_STEPS);
    for (var i = 0; i < OBJECT_POM_STEPS; i++) {
        let h = textureSampleGrad(textures[sm.normal_slot], samplers[sm.sampler_idx], uv, gx, gy).r;
        let gap = (1.0 - h) - depth;
        if (gap <= 0.0) {
            let w = prev_gap / max(prev_gap - gap, 1e-5);
            return mix(prev_uv, uv, w);
        }
        prev_uv = uv;
        prev_gap = gap;
        uv = uv + delta;
        depth = depth + step;
    }
    return uv;
}

// OFP-BUILDINGS-V2: the parallax relief's own sun shadow. Without it a relief lit by a raking sun shows its height
// only through the normal map, and the parallax shift alone reads as a flat picture (owner: "does not seem to have
// parallax"). From the parallax-displaced uv, march the height field toward the sun in the same cotangent frame and
// metre depth as object_pom_uv; any texel higher than the ray occludes. Soft by the height margin, faded with the
// parallax itself.
const OBJECT_POM_SHADOW_STEPS: i32 = 8;
fn object_pom_sun_shadow(in: VsOut) -> f32 {
    let sm = section_materials[in.section];
    let dist = length(in.world_pos);
    let k = 1.0 - smoothstep(OBJECT_POM_NEAR, OBJECT_POM_FAR, dist);
    let dwx = dpdx(in.world_pos);
    let dwy = dpdy(in.world_pos);
    let gx = dpdx(in.uv);
    let gy = dpdy(in.uv);
    if ((sm.flags & SECTION_OBJECT_POM) == 0u || sm.normal_slot == 0u || k <= 0.0) { return 0.0; }
    var n = cross(dwx, dwy);
    let nl = length(n);
    if (nl <= 1e-12) { return 0.0; }
    n = n / nl;
    if (dot(n, -in.world_pos) < 0.0) { n = -n; }
    let l = -frame.sun_dir_world.xyz;
    let lz = dot(l, n);
    if (lz <= 0.02) { return 0.0; }          // the sun is behind the face: shade() already gives it none
    let tr = cross(dwy, n) * gx.x + cross(n, dwx) * gy.x;
    let br = cross(dwy, n) * gx.y + cross(n, dwx) * gy.y;
    let s2 = max(dot(tr, tr), dot(br, br));
    if (s2 <= 0.0) { return 0.0; }
    let inv = inverseSqrt(s2);
    let lt = vec3<f32>(dot(l, tr * inv), dot(l, br * inv), max(lz, 0.08));
    let uv_per_m = (length(gx) + length(gy)) / max(length(dwx) + length(dwy), 1e-6);
    let h0 = textureSampleGrad(textures[sm.normal_slot], samplers[sm.sampler_idx], in.uv, gx, gy).r;
    // uv travelled per unit of height climbed toward the sun
    let per_h = lt.xy / lt.z * (OBJECT_POM_DEPTH * uv_per_m);
    var occ = 0.0;
    for (var i = 1; i <= OBJECT_POM_SHADOW_STEPS; i++) {
        let ray_h = h0 + (1.0 - h0) * f32(i) / f32(OBJECT_POM_SHADOW_STEPS);
        let h = textureSampleGrad(textures[sm.normal_slot], samplers[sm.sampler_idx], in.uv + per_h * (ray_h - h0), gx, gy).r;
        occ = max(occ, clamp((h - ray_h) * 12.0, 0.0, 1.0));
    }
    return occ * k;
}
#endif

// OFP-BUILDINGS-V2 (WGR_MODEL_SECTION_ALIGN_DOWNSLOPE, bit 30): a catalogue roof replacement authored with its rows
// along u and its downslope along +v is laid in each face's own plane instead of the model's UVs: v runs down the
// face's world slope, u along the eave (cross(normal, downslope), so the opposite slope is not mirrored), both in
// metres / ALIGN_DOWNSLOPE_METRES from the model's origin. OFP maps one roof texture 90 degrees apart and with very
// different scales on different faces (tasky_p on the farmhouse: about 6 m per repeat along the ridge, several
// times that down the slope); this makes the tiles run along every eave at their real size. Every later sample,
// the cotangent normal frame and the parallax read these UVs, so normals and relief follow. Faces that are nearly
// flat keep the model's UVs. The section samples with wrap (EngineWgpu).
const SECTION_ALIGN_DOWNSLOPE: u32 = 1073741824u;
const ALIGN_DOWNSLOPE_METRES: f32 = 4.0; // one repeat of the roof scan (Megascans 4 x 2 m, stacked square)
fn align_downslope_uv(in: VsOut) -> vec2<f32> {
    let sm = section_materials[in.section];
    if ((sm.flags & SECTION_ALIGN_DOWNSLOPE) == 0u) { return in.uv; }
    // The face's frame comes from the interpolated vertex normal and the position from the MODEL origin, never from
    // screen derivatives: a direction that jitters by 1e-3 per pixel quad, multiplied by tens of metres, scatters the
    // texture into noise (measured: the first two versions of this function did exactly that).
    let nl = length(in.normal);
    if (nl <= 1e-6) { return in.uv; }
    var n = in.normal / nl;
    if (n.y < 0.0) { n = -n; }            // the roof's outside faces up; keeps the eave axis' sign per face
    let d_raw = n * n.y - vec3<f32>(0.0, 1.0, 0.0);
    let dl = length(d_raw);
    if (dl < 0.02) { return in.uv; }      // flat faces keep the model's UVs
    let d = d_raw / dl;                   // world downslope in the face's plane
    let e = cross(n, d);                  // along the eave
    let p = mat3x3<f32>(in.model_rot0, in.model_rot1, in.model_rot2) * in.model_pos;   // world metres from the model origin
    // per material (EngineWgpu, catalogue alignRows / alignMetres): detail_normal_strength.z = rows of tiles per
    // texture repeat (a row gap at v = 0), .w = metres per repeat; legacy sections carry 1.0 there
    let metres = select(ALIGN_DOWNSLOPE_METRES, sm.detail_normal_strength.w, sm.detail_normal_strength.w > 1.5);
    let uvm = vec2<f32>(dot(p, e), dot(p, d)) / metres;
#ifdef ROOF_ANTITILE
    // ROOF-ANTITILE (owner: "I see the texture repeat itself"): every course of tiles on the roof takes a random
    // course of the scan at a random offset along the eave. Rows stay horizontal and nothing turns, so the
    // normal map and the parallax height (sampled at the same uv) stay consistent; the only seams are the row
    // gaps, where the next course's tiles already overlap. Hex tiling (Mikkelsen 2022) would turn or blend cells
    // across the tile rows, which a roof cannot show.
    let rows = sm.detail_normal_strength.z;
    if (rows > 1.5) {
        let rf = uvm.y * rows;
        let row = floor(rf);
        let r = hex_hash(vec2<i32>(i32(row), 7919));
        let src = floor(r.x * rows);
        return vec2<f32>(uvm.x + r.y, (src + (rf - row)) / rows);
    }
#endif
    return uvm;
}

// ROOF-ANTITILE macro variation: a low-frequency brightness / warmth swing in the roof's own plane (model space),
// so a large roof shows no period and no two courses of the same scan read alike. 1.0 outside aligned sections.
fn align_macro(in: VsOut) -> vec3<f32> {
#ifdef ROOF_ANTITILE
    let sm = section_materials[in.section];
    if ((sm.flags & SECTION_ALIGN_DOWNSLOPE) == 0u) { return vec3<f32>(1.0); }
    let q = in.model_pos.xz * 0.23;
    let n1 = sin(q.x * 1.7 + sin(q.y * 1.3)) * sin(q.y * 1.1 + 0.7 * sin(q.x * 0.9));
    let n2 = sin(q.x * 3.1 + 1.9) * sin(q.y * 2.7 + 0.4);
    let v = 0.6 * n1 + 0.4 * n2;                      // -1..1, metres-scale patches
    return vec3<f32>(1.0 + 0.14 * v) * vec3<f32>(1.0 + 0.05 * n2, 1.0, 1.0 - 0.05 * n2);
#else
    return vec3<f32>(1.0);
#endif
}

fn fs_gpu_body(in: VsOut, front: bool) -> vec4<f32> {
    let dwx = dpdx(in.world_pos);
    let dwy = dpdy(in.world_pos);
#ifdef FAR_FOREST_SI
    if (si_is_impostor(in.section)) {
        return si_colour(in, front, dwx, dwy);
    }
#endif
    // BLACK-UG A: the crater dip the vertex stage read, for every cave test in this fragment.
    cave_set_ground_dip(retained_crater_dip(in));
    if (cutout_back_face_rejected(front, in.section) || vox_fade_rejected(in.section, in.world_pos, in.clip.xy) || lod_fade_rejected(in.section, in.world_pos, in.clip.xy, in.model_id, in.model_pos)) {
        discard;
    }
    census(0u); // every rasterised colour fragment; word 1 (cutout survivors) is counted after the alpha test
    // AST-012A: the raw UV derivatives, taken HERE because derivative builtins need uniform
    // control flow and everything below this point is conditional. The layer transform is
    // affine, so the transformed derivative is just this scaled by layer_uv[0].xy -- applied at
    // the call site rather than recomputed.
    let duvx = dpdx(in.uv);
    let duvy = dpdy(in.uv);
#ifdef GGX_ANY
    // GGX-ALL specular AA: the interpolated normal's screen derivatives, taken here for the same reason.
    let ggx_dn_x = dpdx(in.normal);
    let ggx_dn_y = dpdy(in.normal);
#endif
    // Keep the GPU-driven set on the same reflected-view waterline clip as terrain
    // and retained objects. Without this, below-water buildings/vehicles could be
    // reflected or write depth in front of valid above-water reflection geometry.
    let clip_len2 = dot(frame.clip_plane.xyz, frame.clip_plane.xyz);
    if (clip_len2 > 0.0 &&
        dot(frame.clip_plane.xyz, in.world_pos + frame.cam_pos.xyz) + frame.clip_plane.w < 0.0) {
        discard;
    }
    let sm = section_materials[in.section];
    // The section id is uniform across a derivative quad (one section per primitive), so the
    // bindless index stays uniform and implicit-mip sampling is legal.
    // Multi's four-layer masked blend. Each layer is authored at its own UV scale --
    // on Takistan's brick houses the brick tiles far more densely than the rock beside
    // it, and that difference is the detail the surface reads as, so the layer's own
    // transform is applied rather than the section's raw uv. The mask's RGB weights
    // layers 1-3 and whatever it leaves unpainted belongs to layer 0, which is the same
    // convention the terrain's LCA composition uses.
    //
    // mask_slot == 0 means "not a layered material" and takes layer 0 alone, which is
    // every non-Multi section and is byte-identical to the previous behaviour.
    // AST-012A: the albedo is the slot residency is decided about, so it is the one reported.
    // The mask / specular / normal / further-layer slots share the material's fate and their
    // own answer would be the same number for a fraction more atomic traffic.
    mip_feedback_note(sm.texture_slot, duvx * sm.layer_uv[0].xy, duvy * sm.layer_uv[0].xy);
    var bcr_slot = sm.texture_slot;
#ifdef NATIVE_PBR_PREVIEW
    let bcr_linear = linear > 0.5 && (sm.flags & SECTION_NATIVE_PBR_PREVIEW) != 0u &&
        (sm.flags & SECTION_NATIVE_PBR_SRGB) != 0u;
    if (bcr_linear) { bcr_slot = sm.srgb_bcr_slots.x; }
#endif
    var base = textureSampleBias(textures[bcr_slot],
                             samplers[sm.sampler_idx],
                             in.uv * sm.layer_uv[0].xy + sm.layer_uv[0].zw, frame.renscale.x);
    // GROVE-SEASONS: the atlas texel as sampled (the prepasses decide on the same bytes).
    let season_raw = base.rgb;
    let season_card = retained_card_season(in, sm, season_raw, in.uv * sm.layer_uv[0].xy + sm.layer_uv[0].zw,
                                           (abs(duvx) + abs(duvy)) * abs(sm.layer_uv[0].xy));
    // RFG-072: layer 0 worn in its own colour. Identity (1,1,1) for every material that
    // names none, so this is a no-op outside a native MatPBRMulti. See tint_albedo.
#ifdef NATIVE_PBR_PREVIEW
    if (bcr_linear) {
        base = vec4<f32>(base.rgb * sm.layer_colour[0].rgb, base.a);
    } else {
#endif
        base = vec4<f32>(tint_albedo(base.rgb, sm.layer_colour[0].rgb) * align_macro(in), base.a);
#ifdef NATIVE_PBR_PREVIEW
    }
#endif
    // BRANCH-WIND trees: each instance a little lighter or darker, yellower or bluer (its bucket from
    // vs_gpu), so a wood of one model does not read as copies. +-9 % value, a small hue lean.
    // (vs_gpu: uv1.x = phase + 2 * bucket, + 64 on an evergreen leaf)
    let tree_evergreen = in.uv1.x >= 63.5;
    let tree_u = in.uv1.x - select(0.0, 64.0, tree_evergreen);
    if (in.uv1.y < -2.9 && in.uv1.y > -5.1) {
        let k = floor(tree_u * 0.5 + 0.01);
        let v = fract(k * 0.618034) * 2.0 - 1.0;
        let hue = fract(k * 0.381966 + 0.5) * 2.0 - 1.0;
        base = vec4<f32>(base.rgb * (1.0 + 0.09 * v) * vec3<f32>(1.0 + 0.05 * hue, 1.0, 1.0 - 0.07 * hue), base.a);
    }
    // SEASON-LEAVES autumn colour (frame.relief.w, SeasonFoliage::LeafTurn; 0 in spring and summer):
    // the leaves still on a generated tree turn one by one, each at its own point of the season and
    // to its own colour -- yellow-green, yellow, orange, russet, dry brown -- picked by a hash of its
    // phase, leaning to its tree's own part of the palette (one crown yellow, the next brown), and
    // drier late in the year and through the winter (frame.relief.z, the share of leaves already
    // fallen). Muted tones (2026-11-06: the first, saturated ones turned every crown one cartoon
    // orange). The leaf keeps its texel's lightness, a little lifted, so the leaf texture still reads.
    // Colour pass only: the leaves that fall are dropped in the vertex shaders (season_leaf_gone).
    let season_turn = frame.relief.w;
    if (season_turn > 0.0 && sm.alpha_ref > 0.0 && in.uv1.y < -2.9 && in.uv1.y > -5.1 && !tree_evergreen) {
        let k = floor(tree_u * 0.5 + 0.01);
        // the phase quantised, so the leaf's fragments agree however the constant interpolates
        let leaf_id = u32(floor(fract(tree_u) * 4096.0));
        var h = leaf_id * 747796405u + u32(k) * 2891336453u + 12345u;
        h = (h ^ (h >> 16u)) * 0x7feb352du;
        h = (h ^ (h >> 15u)) * 0x846ca68bu;
        h = h ^ (h >> 16u);
        var t = u32(k) * 2654435761u + 0x9e3779b9u;
        t = (t ^ (t >> 15u)) * 0x2c1b3c6du;
        t = t ^ (t >> 12u);
        let lean = f32(t & 0xffffu) / 65536.0;
        let when = f32(h & 0xffffu) / 65536.0;
        let which = f32((h >> 16u) & 0xffffu) / 65536.0;
        let amount = smoothstep(when * 0.65, when * 0.65 + 0.35, season_turn);
        if (amount > 0.0) {
            let dry = max(season_turn - 0.75, 0.0) + 0.9 * max(frame.relief.z - 0.45, 0.0);
            let pick = clamp(mix(which, lean, 0.45) + dry, 0.0, 0.999);
            // linear-light ratios of sRGB (165,160,70), (195,165,70), (185,115,50), (140,72,38), (112,88,58)
            var tone = vec3<f32>(0.376, 0.351, 0.061);
            if (pick > 0.25) { tone = vec3<f32>(0.546, 0.376, 0.061); }
            if (pick > 0.50) { tone = vec3<f32>(0.485, 0.171, 0.032); }
            if (pick > 0.70) { tone = vec3<f32>(0.262, 0.065, 0.019); }
            if (pick > 0.85) { tone = vec3<f32>(0.162, 0.098, 0.042); }
            let luma = vec3<f32>(0.2126, 0.7152, 0.0722);
            let turned = tone * (dot(base.rgb, luma) / max(dot(tone, luma), 1e-4)) * 1.12;
            base = vec4<f32>(mix(base.rgb, turned, amount), base.a);
        }
    }
    // GROVE-SEASONS (OP_GROVE_SEASONS, default on): spring, autumn and winter colour of a Grove leaf / card texel.
    let season_kind = grove_season_kind(sm.flags);
    if (season_kind != 0u && (frame.relief.z > 0.0 || frame.relief.w != 0.0)) {
        base = vec4<f32>(grove_season_colour(base.rgb, season_raw, season_kind, retained_tree_seed(in),
                                             frame.relief.z, frame.relief.w, in.model_pos, season_card == 2u), base.a);
    }
    if (leaf_shade > 0.5 && retained_is_veg(in) != 0u && section_is_leaf(sm.alpha_ref, sm.flags)) {
        // LEAF-SHADE (see the override): the per-tree bucket from vs_gpu, same variation as above.
        let bucket = (retained_is_veg(in) >> 8u) & 255u;
        if (bucket != 0u) {
            let k = f32(bucket);
            let v = fract(k * 0.618034) * 2.0 - 1.0;
            let hue = fract(k * 0.381966 + 0.5) * 2.0 - 1.0;
            base = vec4<f32>(base.rgb * (1.0 + 0.09 * v) * vec3<f32>(1.0 + 0.05 * hue, 1.0, 1.0 - 0.07 * hue), base.a);
        }
        // Undersides: the (crown-bent) normal pointing down.
        // (a legacy zero normal is a sentinel: no underside for it, never a normalize of zero)
        let normal_len = length(in.normal);
        let normal_y = select(0.0, in.normal.y / normal_len, normal_len > 1e-6);
        let under = smoothstep(0.05, -0.55, normal_y);
        let pale = base.rgb * vec3<f32>(1.10, 1.10, 0.86) + vec3<f32>(0.012, 0.012, 0.004);
        // GROVE-LOOK2: not on Grove's single leaves -- a canopy seen from below is their undersides, and
        // lifting every one of them turned it into one pale lime sheet.
        let pale_w = select(0.65, 0.0, (sm.flags & SECTION_GROVE_LEAF) != 0u);
        base = vec4<f32>(mix(base.rgb, pale, pale_w * under), base.a);
    }
    // Enfusion vegetation colorization (EngineWgpu::ResolveMaterialCrownAo): the albedo lerps
    // toward the world colorize colour by crown_ao_p1.z, ramping in from the camera over the
    // authored distance (alpha byte, metres). Lerp 0 = every non-crown material, a no-op.
    if (sm.crown_ao_p1.z > 0.0) {
        let colorize = unpack4x8unorm(bitcast<u32>(sm.crown_ao_p1.w));
        let ramp_m = colorize.a * 255.0;
        let ramp = select(1.0, clamp(length(in.world_pos) / max(ramp_m, 1.0), 0.0, 1.0), ramp_m > 0.0);
        // RFG-183: lane z = lerp + 2 * at-camera byte (EngineWgpu::ResolveMaterialCrownAo). The
        // amount runs from ColorizeMapLerpAtCamera at the eye to ColorizeMapLerp at the distance.
        let packed_lerp = sm.crown_ao_p1.z;
        let at_byte = floor(packed_lerp * 0.5);
        let far_lerp = packed_lerp - 2.0 * at_byte;
        let amount = mix(at_byte / 255.0, far_lerp, ramp);
        var colorize_linear = false;
#ifdef NATIVE_PBR_PREVIEW
        colorize_linear = bcr_linear;
#endif
        let target_colour = select(colorize.rgb, srgb_to_linear(colorize.rgb), colorize_linear);
        base = vec4<f32>(mix(base.rgb, target_colour, amount), base.a);
    }
    // Crown self-occlusion (the model's baked occlusion, else the GeometryAO volume), applied to
    // the albedo like the baked vertex colour it is -- and AFTER the colorize lerp. Before it, a
    // ColorizeMapLerp of 0.8 replaced 80% of the occluded albedo with the flat world colour, so
    // the crowns' authored dark cores never reached the picture (RFG-106). 1.0 for every section
    // without either, a no-op everywhere else.
    // GROVE-BAKED-VIS: a baked card packs (sun, AO) into the one varying (grove_baked_pack)
    let grove_bv = grove_baked_split(retained_crown_ao(in));
    let crown_occ = grove_bv.x;
    let crown_occ_ambient = (crown_ao_ambient > 0.5 && (sm.far_normals & 0x2000u) != 0u) ||
        (ofp_crown_ao > 0.0 && (sm.far_normals & 0x2000u) == 0u) ||
        (sm.flags & SECTION_FOREST_INTERIOR) != 0u;
    base = vec4<f32>(base.rgb * select(crown_occ, 1.0, crown_occ_ambient), base.a);
#ifdef FOREST_LEAF_LOOK
    // FOREST-LEAF-LOOK (TREES-QUALITY round 2, owner: "make sure our leaves are as contrasty as the
    // reference"): the generated forest trees' leaves (`forestinterior` cutout sections) vary in albedo
    // per leaf cluster (1.1 m cells) and per leaf (0.3 m cells), +-20 %, and in hue (older leaves bluer,
    // sunlit young ones yellower). Model space, so the pattern does not swim with the camera.
    if ((sm.flags & SECTION_FOREST_INTERIOR) != 0u && section_is_leaf(sm.alpha_ref, sm.flags)) {
        let cell = floor(in.model_pos / 1.1);
        let leaf = floor(in.model_pos / 0.3);
        let h1 = fract(sin(dot(cell, vec3<f32>(12.9898, 78.233, 37.719))) * 43758.5453);
        let h2 = fract(sin(dot(leaf, vec3<f32>(39.3468, 11.135, 83.155))) * 24634.6345);
        let v = 0.8 + 0.4 * (0.6 * h1 + 0.4 * h2);
        let warm = (h1 - 0.5) * 0.16;
        base = vec4<f32>(base.rgb * v * vec3<f32>(1.0 + warm, 1.0, 1.0 - warm * 1.5), base.a);
    }
#endif
    // The final per-layer mask weights, hoisted out of the block below so the NORMAL blend
    // (MAT-048, further down) uses exactly the weights the colour blend used — one mask
    // sample, one set of weights, colours and normals agreeing per fragment by construction.
    // All zero means "layer 0 alone", which is every non-Multi section.
    var layer_w = vec3<f32>(0.0);
    var layer_base_weight = 1.0;
#ifdef NATIVE_PBR_PREVIEW
    var pbr_roughness = base.a;
#endif
    if (sm.mask_slot != 0u && matdbg_flag(MATDBG_COMPOSE_MULTI)) {
        let mask_uv = select(in.uv, in.uv1, (sm.flags & SECTION_MASK_UV1) != 0u);
        let mask = textureSampleBias(textures[sm.mask_slot], samplers[sm.sampler_idx], mask_uv, frame.renscale.x).rgb;
        // Slot 0 is the white fallback. A layer the material does not name must contribute
        // NOTHING and leave its mask weight to layer 0; sampling it blind blends white into
        // the surface, which blows the building out and drags the whole frame's
        // auto-exposure down with it.
        var lw = mask;
#ifdef NATIVE_PBR_PREVIEW
        if ((sm.flags & SECTION_NATIVE_PBR_PREVIEW) != 0u) {
            lw = native_pbr_mask_channels(lw, sm.native_pbr_scales);
            if (sm.native_pbr_scales.w > 1.5) {
                for (var i = 0u; i < 3u; i = i + 1u) {
                    let params = sm.layer_mask[i];
                    let packed = bitcast<u32>(params.x);
                    let detail_slot = packed & 0x7fffffffu;
                    let source_uv = select(in.uv, in.uv1, (packed & 0x80000000u) != 0u);
                    let detail_uv = (source_uv * sm.layer_uv[i + 1u].xy + sm.layer_uv[i + 1u].zw) * params.y;
                    let detail = textureSampleBias(textures[detail_slot], samplers[sm.sampler_idx], detail_uv, frame.renscale.x).r;
                    lw[i] = native_pbr_detail_mask(lw[i], detail, params.z, params.w);
                }
            }
        }
#endif
        if (sm.layer_slot[0] == 0u) {
            lw.x = 0.0;
        }
        if (sm.layer_slot[1] == 0u) {
            lw.y = 0.0;
        }
        if (sm.layer_slot[2] == 0u) {
            lw.z = 0.0;
        }
        // The unpainted remainder belongs to layer 0. Where the mask over-paints, the
        // layers are renormalised rather than allowed to sum past one.
        let total = lw.x + lw.y + lw.z;
        layer_base_weight = 1.0 - min(total, 1.0);
#ifdef NATIVE_PBR_PREVIEW
        if ((sm.flags & SECTION_NATIVE_PBR_PREVIEW) != 0u && sm.native_pbr_scales.w > 1.5) {
            let ordered = native_pbr_ordered_weights(lw);
            layer_base_weight = ordered.x;
            lw = ordered.yzw;
        } else {
#endif
            if (total > 1.0) { lw = lw / total; }
#ifdef NATIVE_PBR_PREVIEW
        }
#endif
        layer_w = lw;
        var blended = vec3<f32>(0.0);
#ifdef NATIVE_PBR_PREVIEW
        var blended_roughness = 0.0;
#endif
        for (var i = 0u; i < 3u; i = i + 1u) {
            if (sm.layer_slot[i] == 0u) {
                continue;
            }
            let uv_i = in.uv * sm.layer_uv[i + 1u].xy + sm.layer_uv[i + 1u].zw;
            var layer_slot = sm.layer_slot[i];
#ifdef NATIVE_PBR_PREVIEW
            if (bcr_linear) { layer_slot = sm.srgb_bcr_slots[i + 1u]; }
#endif
            let layer = textureSampleBias(textures[layer_slot], samplers[sm.sampler_idx], uv_i, frame.renscale.x);
            // RFG-072: each further layer in ITS colour (`Color_2..4`), identity when unnamed.
#ifdef NATIVE_PBR_PREVIEW
            if (bcr_linear) {
                blended = blended + layer.rgb * sm.layer_colour[i + 1u].rgb * lw[i];
            } else {
#endif
                blended = blended + tint_albedo(layer.rgb, sm.layer_colour[i + 1u].rgb) * lw[i];
#ifdef NATIVE_PBR_PREVIEW
            }
#endif
#ifdef NATIVE_PBR_PREVIEW
            blended_roughness = blended_roughness + layer.a * lw[i];
#endif
        }
#ifdef NATIVE_PBR_PREVIEW
        if ((sm.flags & SECTION_NATIVE_PBR_PREVIEW) != 0u) {
            pbr_roughness = base.a * layer_base_weight + blended_roughness;
        }
#endif
        base = vec4<f32>(base.rgb * layer_base_weight + blended, base.a);
    }
    // RFG-118: Enfusion's GlobalMCRMap in production (global_overlay.w = 3 + multiply + 2*uv1).
    // The object's own baked colour detail over the composed layers -- without it a granite
    // rock is only its tiled grey layers. Encoded space, where the layers were mixed.
    if (sm.global_overlay.w > 2.5) {
        let code = u32(sm.global_overlay.w - 3.0 + 0.5);
        let mcr_uv = select(in.uv, in.uv1, (code & 2u) != 0u);
        let mcr = textureSampleBias(textures[bitcast<u32>(sm.global_overlay.x)], samplers[sm.sampler_idx], mcr_uv,
                                    frame.renscale.x).rgb;
        var encoded = base.rgb;
#ifdef NATIVE_PBR_PREVIEW
        if (bcr_linear) { encoded = native_pbr_encode_albedo(base.rgb); }
#endif
        var applied = global_mcr_apply(encoded, mcr, sm.global_overlay.yz, (code & 1u) != 0u);
#ifdef NATIVE_PBR_PREVIEW
        if (bcr_linear) { applied = srgb_to_linear(applied); }
#endif
        base = vec4<f32>(applied, base.a);
    }
#ifdef NATIVE_PBR_PREVIEW
#ifdef NATIVE_PBR_GLOBAL_OVERLAY
    if (bcr_linear && sm.global_overlay.w > 0.5 && sm.global_overlay.w < 1.5 && sm.native_pbr_scales.w > 1.5) {
        let overlay_slot = bitcast<u32>(sm.global_overlay.x);
        let overlay = textureSampleBias(textures[overlay_slot], samplers[sm.sampler_idx], in.uv1, frame.renscale.x);
        let composed = native_pbr_global_overlay(vec4<f32>(base.rgb, pbr_roughness), overlay, sm.global_overlay.yz);
        base = vec4<f32>(composed.rgb, base.a);
        pbr_roughness = composed.a;
    }
#endif
    if (bcr_linear) { base = vec4<f32>(native_pbr_encode_albedo(base.rgb), base.a); }
#endif
    // A2C (MSAA): cutout sections (sm.alpha_ref > 0, uniform per quad) emit a sharpened coverage
    // alpha; opaque sections keep full coverage (1.0). Without A2C, the classic hard discard.
    // Cutout alpha with the mip-coverage lift; the sampled alpha itself stays what it was
    // for the blend/composition below. Uniform: sm.alpha_ref is per-section, uv per-fragment.
    var cut_a = base.a;
    if (sm.alpha_ref > 0.0) {
        let dims0 = vec2<f32>(textureDimensions(textures[sm.texture_slot]));
        cut_a = mip_alpha_boost(base.a, in.uv * sm.layer_uv[0].xy + sm.layer_uv[0].zw, dims0, cutout_mip_alpha);
        cut_a = fade_faces_alpha(cut_a, sm.crown_ao_p1.x, in.world_pos, dwx, dwy);
    }
    var out_a = base.a;
    if (a2c > 0.5) {
        if (sm.alpha_ref > 0.0) {
            out_a = a2c_coverage(cut_a, sm.alpha_ref);
            if (out_a <= 0.0) {
                discard;
            }
        } else {
            out_a = 1.0;
        }
    } else if (cut_a < sm.alpha_ref) {
        discard;
    }
    if (season_card == 1u) {
        discard; // GROVE-SEASONS: a fallen leaf of a card (retained_card_season)
    }
    if (sm.alpha_ref > 0.0) {
        census(1u); // a cutout fragment that survived the alpha test and will be shaded
    }
    // Fold RAW material x the frame sun, reproducing GL33's UploadVSMaterialConstants
    // (EngineWgpu.cpp) in-shader: sun_* = sun x material (legacy path only), light_* = raw
    // material (local lights), specular = sun_diffuse x material specular. On the sky-lit HDR
    // path shade() ignores sun_*, so the emissive/light/specular terms are what carry.
    var m: ShadeMaterial;
#ifdef OBJECT_POM
    m.relief_sun_shadow = object_pom_sun_shadow(in);
#endif
    // Retained static world materials have no per-person wetness history.
    // A shared section material must never acquire a global wet-cloth layer.
    m.wet_cloth = 0.0;
    m.native_cavity = 1.0;
    m.native_ao = 1.0;
    // RFG-185: a native crown's back-light follows its SSSBackScattering (bits 26-31 of the crown
    // word, x63; the class default 0.15 is the reference 1.0). Far atlases author 0.05.
    m.foliage_trans = 1.0;
    m.leaf_transmission = 0.0;
    if ((sm.far_normals & 0x2000u) != 0u) {
        m.foliage_trans = clamp(f32(sm.far_normals >> 26u) / 63.0 / 0.15, 0.0, 3.0);
        m.leaf_transmission = native_leaf_transmission;
    } else {
        m.leaf_transmission = ofp_leaf_transmission;
    }
#ifdef FOREST_LEAF_LOOK
    // FOREST-LEAF-LOOK: backlit leaves glow -- the per-leaf transmission term doubled and the
    // through-crown sun at 0.3 (a leaf passes ~10-20 %, a crown point sees through one or two).
    // GROVE-TWIG-FIX: not for Grove's baked twig cards (SECTION_GROVE_TWIG): they glowed as a pale sheet.
    if ((sm.flags & SECTION_FOREST_INTERIOR) != 0u && section_is_leaf(sm.alpha_ref, sm.flags) && (sm.flags & SECTION_GROVE_TWIG) == 0u) {
        m.foliage_trans = 2.0;
        m.leaf_transmission = max(m.leaf_transmission, 0.3);
        m.leaf_self_shadow = 1.0;
    }
#endif
    m.no_gi = select(0.0, 1.0, in.uv1.y < -2.9 && in.uv1.y > -5.1);
    // Imported OFP/A3 materials use the legacy emissive lane for a mixture of
    // real signal lamps and fixed-function brightness compensation. The latter
    // was baked into plant materials to survive OFP's old lighting model; in
    // HDR it becomes source radiance and makes entire forests glow at night.
    // A real fixture, however, still needs a visible emissive core. Keep that
    // core bounded to a sensible scene-linear value, while vegetation receives
    // no legacy emissive compensation at all.
    let emissive_peak = max(sm.emissive.r, max(sm.emissive.g, sm.emissive.b));
    if (retained_is_veg(in) != 0u) {
        // Legacy vegetation emissive was a fixed-function visibility boost, not
        // source radiance. Keep a small daytime residual only.
        m.emissive = sm.emissive.rgb * 0.10;
    } else {
        m.emissive = sm.emissive.rgb * min(1.0, 0.50 / max(emissive_peak, 1e-4));
    }
    // ...and NONE of it at night unless the section is a recognised fixture. The 0.10 residual
    // above still read as a glowing forest at midnight against black terrain (Takistan hour 0,
    // WGR_AUTO_EXPOSURE=0: dead trees ~150/255, canopy speckle ~60, terrain 0.2), and the
    // Arma 3 pine crown ships emissive 1.0 through the non-veg arm on its trunk-only LODs. Same
    // sun-only daylight factor as shading.wgsl and shader3d.wgsl (sun_dir_world.w).
    if ((sm.flags & SECTION_NIGHT_EMITTER) == 0u && emissive_night < 1.0) {
        // At every hour, not only at night -- see shader3d.wgsl for the 05:25 measurement.
        m.emissive = m.emissive * clamp(emissive_night, 0.0, 1.0);
    }
    if ((sm.flags & SECTION_SHINING_GLOW) != 0u) {
        // TUNNEL-GLOW: dark (the emissive_night fade) where the sun lights it, an HDR source
        // (peak ~6) at night or in a tunnel -- the Unreal reference's glowing lamp glass and red
        // signals. Daylight = sun-only daylight factor x the cave rule of the terrain holes.
        let day = clamp(frame.sun_dir_world.w, 0.0, 1.0) * cave_daylight(in.world_pos + frame.cam_pos.xyz);
        m.emissive = m.emissive * SHINING_GLOW_GAIN * (1.0 - day);
    }
    if ((sm.flags & SECTION_LIGHT_GLOW_UNDERGROUND) != 0u) {
        // Above ground cave_daylight = 1 and the emissive is exactly today's.
        let under = 1.0 - cave_daylight(in.world_pos + frame.cam_pos.xyz);
        let lamp_peak = max(m.emissive.r, max(m.emissive.g, m.emissive.b));
        if (under > 0.0 && lamp_peak > 1e-5) {
            let lamp_boost = SHINING_GLOW_GAIN * 0.5 / lamp_peak;
            m.emissive = m.emissive * mix(1.0, max(lamp_boost, 1.0), under);
        }
    }
    m.sun_ambient = frame.sun_ambient.rgb * sm.ambient.rgb;
    m.sun_diffuse = frame.sun_diffuse.rgb * sm.diffuse.rgb;
    m.light_diffuse = sm.diffuse.rgb;
    m.light_ambient = sm.ambient.rgb;
    m.specular = frame.sun_diffuse.rgb * sm.specular.rgb;
    m.local_specular = sm.specular.rgb;
    m.spec_power = sm.specular.w;
    // Per-texel specular. SMDI's G is the specular LEVEL and B is gloss -- measured, not
    // folklore: across 40 sampled SMDI textures R and A are constant 255 while G and B vary
    // (MaterialChannels.hpp). Only G is consumed. Turning B into a Blinn-Phong exponent is a
    // conversion with its own evidence requirement, the same one that keeps
    // GlossToRoughnessUnvalidated out of the translation path; the map is bound and the
    // channel is there when that question is answered.
    m.spec_mask = 1.0;
#ifdef NATIVE_LEAF_GLOSS
    // RFG-156: native leaf cards (MatPBRTreeCrown) translate with specular 0 / power 0, so a
    // Reforger crown rendered fully matte -- no sun glints, no sky sheen. Their BCR alpha is not
    // usable as roughness here (the cutout consumes it), so give native vegetation cutouts the
    // class default dielectric F0 0.04 and one fixed roughness through the same energy-
    // normalised Blinn lobe as the PBR preview. Sections with authored specular are untouched.
    if (retained_is_veg(in) != 0u && sm.alpha_ref > 0.0 && (sm.flags & SECTION_NORMAL_RG) != 0u
        && m.spec_power <= 0.0) {
#ifdef NATIVE_LEAF_GLOSS_SMOOTH
        let leaf_rough = 0.3;
#else
#ifdef NATIVE_LEAF_GLOSS_ROUGH
        let leaf_rough = 0.6;
#else
        let leaf_rough = 0.45;
#endif
#endif
        m.spec_power = clamp(2.0 / (leaf_rough * leaf_rough) - 2.0, 1.0, 256.0);
        let leaf_lobe = (m.spec_power + 8.0) / (8.0 * 3.14159265);
        m.specular = frame.sun_diffuse.rgb * 0.04 * leaf_lobe;
        m.local_specular = vec3<f32>(0.04 * leaf_lobe);
    }
#endif
#ifdef FOREST_LEAF_LOOK
    // FOREST-LEAF-LOOK: the sun reflects on the leaves (owner: "the sun visibly REFLECTS on leaves in the
    // reference"). A waxy leaf: roughness 0.38, F0 0.1, through the energy-normalised Blinn lobe of
    // NATIVE_LEAF_GLOSS; the leaf normal maps break the glints up per leaf. Sun only (shade() multiplies
    // the sun specular by the shadow), so shaded leaves stay dark and the crown gains range.
    if ((sm.flags & SECTION_FOREST_INTERIOR) != 0u && section_is_leaf(sm.alpha_ref, sm.flags) && m.spec_power <= 0.0 &&
        (sm.flags & SECTION_GROVE_TWIG) == 0u) {
        // (GROVE-LOOK2 r10: on twig cards the sheen read as a white wash from the forest edge)
        let forest_rough = 0.38;
        m.spec_power = 2.0 / (forest_rough * forest_rough) - 2.0;
        let forest_lobe = (m.spec_power + 8.0) / (8.0 * 3.14159265);
        m.specular = frame.sun_diffuse.rgb * 0.1 * forest_lobe;
        m.local_specular = vec3<f32>(0.1 * forest_lobe);
    }
#endif
    // The debug view exposes the authored map without another default-path fetch. Red is
    // SMDI G (specular level), green is SMDI B (gloss), blue marks that a map was present.
    // Materials without SMDI show their constant specular level/power and blue = 0.
    var specular_debug = vec3<f32>(
        clamp(max(sm.specular.r, max(sm.specular.g, sm.specular.b)), 0.0, 1.0),
        clamp(sm.specular.w / 128.0, 0.0, 1.0), 0.0);
    if (sm.specular_slot != 0u && (sm.flags & SECTION_NATIVE_PBR_PREVIEW) == 0u
        && !matdbg_flag(MATDBG_DISABLE_SPECULAR)) {
        let specular_texel = textureSampleBias(textures[sm.specular_slot], samplers[sm.sampler_idx], in.uv, frame.renscale.x);
        m.spec_mask = specular_texel.g;
        specular_debug = vec3<f32>(specular_texel.g, specular_texel.b, 1.0);
    }
    // Foliage lighting (leaf SSS + canopy self-occlusion AO) applies only to real VEGETATION
    // cutouts (Stage 2 MapType gate, carried per-instance via the canopy flag) — other alpha-tested
    // cutouts (fences, grills, road/footprint decals) light normally. GPU-driven set is
    // opaque/cutout, never the glass path. The alpha discard above stays keyed on alpha_ref.
    let veg_cutout = retained_is_veg(in) != 0u && section_is_leaf(sm.alpha_ref, sm.flags);
    // Debug: the baked volume as greyscale, before fog, matching the per-frame path's reach view.
    // The SHAPED value (strength + floor applied), not the raw one, because that is what the
    // lighting will actually use — a debug view of a number the renderer does not consume is how
    // you end up tuning against the wrong thing.
    // RFG-LIGHT 2: the volume this fragment reads -- its own model's, and the enclosing building's (sky_host).
    var own_sky_vis = baked_sky_visibility(retained_model(in.model_id), in.model_pos);
    var own_sky_dir = baked_sky_direction(retained_model(in.model_id), in.model_pos,
        mat3x3<f32>(in.model_rot0, in.model_rot1, in.model_rot2));
    // Sampled 0.6 m in front of the surface: the air the surface faces is what the sky reaches. A door or window
    // sits IN the shell's wall, where the volume holds the wall itself; its inner face looks into the room, its
    // outer face onto the street, and each now reads that side. (0.25 m left a street door inside the wall's
    // voxels: 25 % darker than before outdoors, village pose 2026-11-27; one voxel is ~0.5 m.)
    var host_n = in.normal * select(-1.0, 1.0, front);
    host_n = select(vec3<f32>(0.0), normalize(host_n), dot(host_n, host_n) > 1e-8);
    let sky_host_v = sky_host(in.model_id, in.world_pos + frame.cam_pos.xyz + host_n * 0.6);
    if (sky_host_v.ok) {
        own_sky_vis = min(own_sky_vis, baked_sky_visibility(sky_host_v.model, sky_host_v.pos));
        if (dot(own_sky_dir, own_sky_dir) < 1e-6) {
            own_sky_dir = baked_sky_direction(sky_host_v.model, sky_host_v.pos, sky_host_v.rot);
        }
    }
    if (frame.skyvisc.x > 0.5 && frame.skyvisc.w > 0.5) {
        return vec4<f32>(vec3<f32>(own_sky_vis), out_a);
    }
#ifdef FOREST_SNOW_COVER_DEBUG
    // Owner proof, ordinary cutout material and actual authored UV admission
    // must all survive. Alpha/A2C/discard above and the prepass remain intact.
    if (retained_tree_snow_values(in).y == -2.0 && sm.alpha_ref > 0.0 && linear > 0.5 &&
        (sm.flags & (SECTION_REFLECTIVE | SECTION_NIGHT_EMITTER)) == 0u) {
        let coat_debug = forest_snow_diagnostic_colour(
            forest_snow_sample_uv(in.uv, sm.sampler_idx), (sm.flags >> 16u) & 255u,
            retained_tree_snow_cover(in));
        if (coat_debug.w > 0.5) { return vec4<f32>(coat_debug.rgb, out_a); }
    }
#endif
    // Stage1 normal mapping. The default retained path uses a derivative frame, so the
    // frame comes from the interpolated UV0 / world-position derivatives -- the same
    // recovery the per-draw path uses, and the reason this needs no vertex-format change.
    // Decode matches it too: NOHQ stores X in A and Y in G, Z is reconstructed.
    let geometric_normal = surface_normal(in.normal, in.world_pos, dwx, dwy);
    var shading_normal = geometric_normal;
    // Hoisted out of the branch: the Visualize Normal view needs it for sections that
    // bind no normal map too, where flat (0,0,1) is the honest answer (WGSL rule 7).
    var normal_ts_dbg = vec3<f32>(0.0, 0.0, 1.0);
#ifdef NATIVE_PBR_PREVIEW
    var pbr_metal = 0.0;
    var pbr_ao = 1.0;
    var pbr_sampled = false;
    let preview_multi = (sm.flags & SECTION_NATIVE_PBR_PREVIEW) != 0u &&
        sm.mask_slot != 0u && sm.specular_slot != 0u;
    let preview_normals = preview_multi && sm.native_pbr_scales.w > 1.5 &&
        (sm.flags & SECTION_NATIVE_PBR_NORMALS) != 0u;
    let preview_layer_ao = preview_multi && sm.native_pbr_scales.w > 1.5 &&
        (sm.flags & SECTION_NATIVE_PBR_LAYER_AO) != 0u;
    var global_normal_ts = vec3<f32>(0.0, 0.0, 1.0);
#ifdef NATIVE_PBR_TANGENTS
    let use_authored_normal = preview_normals && (sm.flags & SECTION_NATIVE_PBR_TANGENTS) != 0u &&
        native_pbr_valid_axis(in.authored_tangent) && native_pbr_valid_axis(in.authored_binormal) &&
        native_pbr_valid_axis(in.normal);
#endif
#endif
    // MAT-048. Multi blends its NORMALS across the same four layers as its colours, with the
    // same mask weights. Until this, only layer 0's normal was ever bound, so on a wall whose
    // mask selects the plaster or stone layer you got that layer's colour over layer 0's
    // brick relief — the owner's "the normals do not really work".
    //
    // A layered section can bind layer normals while naming none for layer 0, so the gate is
    // "any normal at all", not "layer 0's normal".
    let has_layer_normals =
        (sm.layer_normal_slot[0] | sm.layer_normal_slot[1] | sm.layer_normal_slot[2]) != 0u;
    // GROVE-FROM-MEGAPLANTS S4: a Grove near leaf's thickness mask (`_nohq` R), read with its normal below
    var grove_leaf_thick_r = 0.0;
    if ((sm.normal_slot != 0u || has_layer_normals
#ifdef NATIVE_PBR_PREVIEW
        || preview_multi
#endif
        ) && !matdbg_flag(MATDBG_DISABLE_NORMAL)) {
        // Layer 0's normal, at LAYER 0's transform. Identity for every non-Multi material
        // (ResolveMaterialLayers writes identity before any early return), so this is the
        // previous sample for them; on a Multi surface it is the correction that puts the
        // normal on the same tiling rate as the colour it belongs to. Flat +Z when the
        // material names no layer-0 normal — the honest identity to blend the rest against.
        var normal_ts = vec3<f32>(0.0, 0.0, 1.0);
        // One flag for the whole section: layer 0's normal and the three Multi layer
        // normals come from the same material, so they are the same convention. Reforger's
        // MatPBRMulti layers are `_NMO` files exactly like its base normal.
        let normal_rg = (sm.flags & SECTION_NORMAL_RG) != 0u;
#ifdef NATIVE_PBR_PREVIEW
        if (preview_multi) {
            let uv0 = in.uv * sm.layer_uv[0].xy + sm.layer_uv[0].zw;
            let normal_sample = textureSampleBias(textures[sm.specular_slot], samplers[sm.sampler_idx], uv0, frame.renscale.x);
            if (preview_normals) {
                normal_ts = native_pbr_detail_normal(native_pbr_normal_rg(normal_sample.rg), sm.detail_normal_strength.x);
            }
            // The normal preview uses NMO_1 for detail, with the independent
            // global perturbation applied later. Its B/A material channels are
            // shared by both preview modes.
            let base_weight = select(1.0 - min(layer_w.x + layer_w.y + layer_w.z, 1.0),
                                     layer_base_weight, sm.native_pbr_scales.w > 1.5);
            pbr_metal = normal_sample.b * base_weight;
            let base_ao = select(normal_sample.a, native_pbr_layer_ao(normal_sample.a, sm.layer_colour[0].a),
                                 preview_layer_ao);
            pbr_ao = base_ao * base_weight;
            pbr_sampled = true;
        }
#endif
        if (sm.normal_slot != 0u) {
            var uv0 = select(in.uv * sm.layer_uv[0].xy + sm.layer_uv[0].zw, in.uv1,
                (sm.flags & SECTION_GLOBALNMO_UV1) != 0u);
#ifdef NATIVE_PBR_PREVIEW
            if (preview_normals) { uv0 = in.uv * sm.global_normal_uv.xy + sm.global_normal_uv.zw; }
#endif
            let normal_sample = textureSampleBias(textures[sm.normal_slot], samplers[sm.sampler_idx], uv0, frame.renscale.x);
#ifdef NATIVE_PBR_PREVIEW
            if (preview_normals) {
                global_normal_ts = native_pbr_global_normal(native_pbr_normal_rg(normal_sample.rg), sm.normal_power);
            } else {
                normal_ts = decode_nohq_packed(normal_sample, normal_rg);
            }
            if ((sm.flags & SECTION_NATIVE_PBR_PREVIEW) != 0u && !preview_multi) {
                pbr_metal = clamp(normal_sample.b, 0.0, 1.0);
                pbr_ao = clamp(normal_sample.a, 0.0, 1.0);
                pbr_sampled = true;
            }
#else
            normal_ts = decode_nohq_packed(normal_sample, normal_rg);
#endif
#ifdef NATIVE_LEAF_CAVITY
            if ((sm.flags & 16u) != 0u) {
                m.native_cavity = clamp(normal_sample.a, 0.0, 1.0);
            }
#endif
            if ((sm.flags & SECTION_GROVE_TWIG) != 0u && grove_twig_depth > 0.0) {
                m.native_cavity = 1.0 - min(grove_twig_depth, 1.0) * clamp(normal_sample.r, 0.0, 1.0);
            }
            if ((sm.flags & SECTION_GROVE_LEAF) != 0u) {
                grove_leaf_thick_r = clamp(normal_sample.r, 0.0, 1.0);
            }
        }
        // Decode each layer's normal, THEN blend — see decode_nohq_packed on why the packed texels
        // must not be mixed. The weighted sum of unit vectors is renormalised at the end.
        var n_sum = vec3<f32>(0.0);
        var n_weight = 0.0;
        for (var i = 0u; i < 3u; i = i + 1u) {
            // A layer that names no normal — a procedural stage such as
            // color(0.5,0.5,0.5,1,DT), or a slot the rvmat simply omits — keeps layer 0's
            // normal for its share of the surface. Slot 0 is the white bindless fallback,
            // which would decode to a normal leaning hard in +X.
            if (sm.layer_normal_slot[i] == 0u || layer_w[i] <= 0.0) {
                continue;
            }
            let uvn = in.uv * sm.layer_uv[i + 1u].xy + sm.layer_uv[i + 1u].zw;
            let layer_sample = textureSampleBias(textures[sm.layer_normal_slot[i]], samplers[sm.sampler_idx], uvn, frame.renscale.x);
            var layer_n = decode_nohq_packed(layer_sample, normal_rg);
#ifdef NATIVE_PBR_PREVIEW
            if (preview_normals) {
                layer_n = native_pbr_detail_normal(native_pbr_normal_rg(layer_sample.rg), sm.detail_normal_strength[i + 1u]);
            }
#endif
            n_sum = n_sum + layer_n * layer_w[i];
            n_weight = n_weight + layer_w[i];
#ifdef NATIVE_PBR_PREVIEW
            if (preview_multi) {
                pbr_metal = pbr_metal + layer_sample.b * layer_w[i];
                let layer_ao = select(layer_sample.a,
                    native_pbr_layer_ao(layer_sample.a, sm.layer_colour[i + 1u].a), preview_layer_ao);
                pbr_ao = pbr_ao + layer_ao * layer_w[i];
            }
#endif
        }
#ifdef NATIVE_PBR_PREVIEW
        if (preview_normals) {
            normal_ts = normal_ts * layer_base_weight + n_sum;
        } else {
#endif
        if (n_weight > 0.0) {
            let mixed = normal_ts * (1.0 - n_weight) + n_sum;
            // Every contributor would have to lie exactly in the tangent plane and cancel for
            // this to vanish, but normalize(0) is NaN and a NaN normal blackens the fragment.
            if (dot(mixed, mixed) > 1.0e-8) {
                normal_ts = normalize(mixed);
            }
        }
        // Enfusion `NormalPower`: the material's authored normal-map intensity.
        // Scales the tangent-space deviation and rebuilds Z, so 1.0 (every legacy
        // material and any .emat that names none) is bit-identical to no scaling,
        // while 0.0 flattens deliberately smooth crowns and 2-3x exaggerates leaf
        // relief. Applied once to the blended result, so base and Multi layer
        // normals share it (scaling commutes with the blend weights above).
        let powered_xy = clamp(normal_ts.xy * sm.normal_power, vec2<f32>(-1.0), vec2<f32>(1.0));
        normal_ts = vec3<f32>(powered_xy, sqrt(max(1.0 - dot(powered_xy, powered_xy), 1e-4)));
#ifdef NATIVE_PBR_PREVIEW
        }
#endif
        normal_ts_dbg = normal_ts;
        let duv_dx = dpdx(in.uv);
        let duv_dy = dpdy(in.uv);
        // Scale-invariant cotangent frame. Building the tangent from a raw product of
        // derivatives does not survive close range: the world-space footprint and the
        // UV footprint both shrink as the surface approaches, so their product shrinks
        // quadratically and any absolute epsilon eventually rejects a perfectly good
        // frame -- the normal map visibly vanishing as you walk up to a wall.
        //
        // Crossing the position derivatives with the geometric normal first gives a
        // frame that is perpendicular to it by construction (so no orthonormalisation
        // step, and no oblique-frame facets on coarse LODs), and normalising both axes
        // by their shared maximum makes the result depend only on the frame's shape,
        // never on its magnitude. Handedness falls out of the construction, so mirrored
        // UV islands still light correctly.
        let dp_perp_y = cross(dwy, geometric_normal);
        let dp_perp_x = cross(geometric_normal, dwx);
        let tangent_raw = dp_perp_y * duv_dx.x + dp_perp_x * duv_dy.x;
        let bitangent_raw = dp_perp_y * duv_dx.y + dp_perp_x * duv_dy.y;
        let frame_scale2 = max(dot(tangent_raw, tangent_raw), dot(bitangent_raw, bitangent_raw));
        if (frame_scale2 > 0.0) {
            let inv_scale = inverseSqrt(frame_scale2);
            let tangent = tangent_raw * inv_scale;
            let bitangent = bitangent_raw * inv_scale;
#ifdef NATIVE_PBR_PREVIEW
            if (preview_normals) {
#ifdef NATIVE_PBR_TANGENTS
                if (!use_authored_normal) {
                shading_normal = native_pbr_composed_normal(geometric_normal, tangent, bitangent,
                    global_normal_ts, normal_ts);
                }
#else
                shading_normal = native_pbr_composed_normal(geometric_normal, tangent, bitangent,
                    global_normal_ts, normal_ts);
#endif
            } else {
                shading_normal = normalize(tangent * normal_ts.x + bitangent * normal_ts.y + geometric_normal * normal_ts.z);
            }
#else
            shading_normal = normalize(tangent * normal_ts.x + bitangent * normal_ts.y + geometric_normal * normal_ts.z);
#endif
        }
#ifdef NATIVE_PBR_TANGENTS
    if (use_authored_normal) {
        let geo = select(-in.normal, in.normal, front);
        shading_normal = native_pbr_authored_composed_normal(geo, in.authored_tangent, in.authored_binormal,
                                                           global_normal_ts, normal_ts);
    }
#endif
    }

    // DZ-005 -- reflective (CalmWater) sections OVERRIDE that tangent-space result with a
    // world-space sample of the same normal map. See water_ripple_normal: the mesh uv on these
    // surfaces is either identically zero (ponds) or 360x anisotropic (rivers), so the frame
    // built above is degenerate or near-degenerate and the surface renders as glass. Nothing
    // else in the scene reaches this branch, and with WGR_WATER_RIPPLE=0 (wateranim.y == 0)
    // nothing reaches it at all, which is the A/B control.
    if ((sm.flags & SECTION_REFLECTIVE) != 0u && sm.normal_slot != 0u
        && frame.wateranim.y > 0.0 && !matdbg_flag(MATDBG_DISABLE_NORMAL)
        && !matdbg_flag(MATDBG_DISABLE_FRESNEL_ENV)) {
        let t = frame.wateranim.x;
        shading_normal = water_ripple_normal(
            sm.normal_slot, geometric_normal, in.world_pos, dwx, dwy,
            water_drift(WATER_DRIFT_DIR_A, WATER_DRIFT_SPEED_A, WATER_RIPPLE_PERIOD_A, t),
            water_drift(WATER_DRIFT_DIR_B, WATER_DRIFT_SPEED_B, WATER_RIPPLE_PERIOD_B, t),
            frame.wateranim.y);
    }
#ifdef NATIVE_PBR_PREVIEW
    // A/B only: map authored native roughness to the exponent already consumed by
    // the shared lighting/sky split. Metalness moves reflected F0 toward base colour
    // and removes its diffuse share; NMO A attenuates ambient only. No extra fetch.
    var pbr_diffuse_scale = 1.0;
    // The authored roughness, kept for the GGX lane below (-1 = this section has none).
    var pbr_rough_authored = -1.0;
    if (pbr_sampled) {
        let scaled = native_pbr_scaled_channels(vec3<f32>(pbr_roughness, pbr_metal, pbr_ao), sm.native_pbr_scales);
        let roughness = scaled.x;
        pbr_rough_authored = roughness;
        pbr_metal = scaled.y;
        m.native_ao = scaled.z;
        m.spec_power = clamp(2.0 / (roughness * roughness) - 2.0, 1.0, 256.0);
        // A dielectric reflects 4% at normal incidence, a metal its base colour. The highlight is the
        // ENERGY-NORMALISED Blinn-Phong lobe, (n + 8) / (8 pi): shade() applies a bare N.H^n, and
        // with the old F0 of 0.22 a rough surface (n near 1) took a fifth of the sunlight as a flat
        // sheen over its whole face -- Everon's shingle roofs came out cream. Normalised, a rough
        // surface keeps a faint broad sheen and a smooth one a bright tight highlight.
        let reflected_f0 = mix(vec3<f32>(0.04), base.rgb, pbr_metal);
        let lobe = (m.spec_power + 8.0) / (8.0 * 3.14159265);
        m.specular = frame.sun_diffuse.rgb * reflected_f0 * lobe;
        m.local_specular = reflected_f0 * lobe;
        m.spec_mask = 1.0;
        pbr_diffuse_scale = pow(1.0 - pbr_metal, 0.4545);
    }
#endif
#ifdef OFP_MATERIALS
    // OFP-MATERIALS (WGR_OFP_MATERIALS=1; OfpMaterial.hpp): an OFP section without an RVMAT. Its family gives the
    // roughness / metal / reflectance; a replacement's own map (SMDI lane, OFP_OWN_MAP) gives AO and roughness per
    // texel; without one, roughness and a specular cavity are derived from the albedo: its luminance against the
    // texture's local mean (a mip ~32x coarser) -- darker than its surroundings (grout, dirt, rust, cracks) is
    // rougher and occluded, brighter slightly smoother (the Materialize / Bitmap2Material approach). Vegetation
    // cutouts keep their leaf look.
    var ofp_on = false;
    var ofp_rough = 0.0;
    var ofp_metal = 0.0;
    var ofp_f0 = 0.04;
    var ofp_cavity = 1.0;
    if ((sm.ofp_pbr.y & OFP_VALID) != 0u && !veg_cutout
        && (sm.flags & (SECTION_REFLECTIVE | SECTION_GROVE_LEAF | SECTION_GROVE_TWIG)) == 0u) {
        let lanes = unpack4x8unorm(sm.ofp_pbr.x);
        ofp_rough = lanes.x;
        ofp_metal = lanes.y;
        ofp_f0 = 0.16 * lanes.z * lanes.z;
        let ao_k = f32((sm.ofp_pbr.y >> 16u) & 255u) / 255.0;
        let ofp_uv = in.uv * sm.layer_uv[0].xy + sm.layer_uv[0].zw;
        if ((sm.ofp_pbr.y & OFP_OWN_MAP) != 0u && sm.specular_slot != 0u) {
            let t = textureSampleBias(textures[sm.specular_slot], samplers[sm.sampler_idx], ofp_uv, frame.renscale.x);
            ofp_rough = clamp(t.g, 0.02, 1.0);
            if ((sm.ofp_pbr.y & OFP_ORM) != 0u) {
                ofp_metal = t.b;
            }
            ofp_cavity = mix(1.0, t.r, max(ao_k, 0.5));
            if ((sm.ofp_pbr.y & OFP_AO_IN_ALBEDO) == 0u) {
                m.native_ao = m.native_ao * t.r;
            }
        } else if (lanes.w > 0.0) {
            let luma = vec3<f32>(0.2126, 0.7152, 0.0722);
            let lum = dot(srgb_to_linear(clamp(base.rgb, vec3<f32>(0.0), vec3<f32>(1.0))), luma);
            let local_mean = textureSampleBias(textures[sm.texture_slot], samplers[sm.sampler_idx], ofp_uv,
                                               frame.renscale.x + 5.0).rgb;
            let lum_mean = dot(srgb_to_linear(local_mean), luma);
            let c = clamp(lum / max(lum_mean, 0.01), 0.0, 2.0);
            ofp_rough = clamp(ofp_rough + lanes.w * 0.35 * (1.0 - c), 0.04, 1.0);
            ofp_cavity = mix(1.0, smoothstep(0.15, 1.0, c), ao_k * lanes.w);
        }
        ofp_on = true;
    }
#endif
#ifdef GGX_ANY
    // OFP-MATERIALS alone: only the OFP sections take this path (their roughness drives the GGX lobe); with GGX_ALL
    // every retained surface does. The legacy Blinn term never sees an OFP material's roughness: its exponent also
    // raised the sky sheen's grazing ceiling (sky_specular_split) and brightened whole walls (A/B 2026-11-25).
    var ggx_here = true;
#ifndef GGX_ALL
#ifdef OFP_MATERIALS
    ggx_here = ofp_on;
#endif
#endif
    // GGX-ALL (WGR_GGX_ALL=1): every retained surface through one GGX BRDF in shade() (REFLECT class 14):
    // Filament's GGX x height-correlated Smith, Schlick, multiple-scattering energy compensation and the split-sum
    // sky term with this lobe's own DFG fit. An RVMAT surface reads SMDI as Arma does -- G the specular level,
    // B gloss: P = specularPower * B (BI wiki, HQ Normal Maps) -- and the energy-normalised level as F0 (Blinn's
    // unnormalised peak times 8 pi / (n + 8)). Roughness is widened by the normal's screen variance (Tokuyoshi &
    // Kaplanyan 2019, Filament's specularAntiAliasing: variance 0.15, threshold 0.2), and the sky specular is
    // occluded by GTAO through Lagarde's specular occlusion in shade().
    if (ggx_here && linear > 0.5 && !veg_cutout
        && (sm.flags & (SECTION_REFLECTIVE | SECTION_GROVE_LEAF | SECTION_GROVE_TWIG)) == 0u
        && !matdbg_flag(MATDBG_DISABLE_SPECULAR)) {
        var power = sm.specular.w;
        var level = max(sm.specular.r, max(sm.specular.g, sm.specular.b));
        var ggx_f0 = 0.0;
        var ggx_rough = 0.85;
        var ggx_metal = 0.0;
        var ggx_so = 1.0;
        var have = false;
#ifdef OFP_MATERIALS
        if (ofp_on) {
            ggx_rough = ofp_rough;
            ggx_metal = ofp_metal;
            ggx_f0 = ofp_f0;
            ggx_so = ofp_cavity;
            have = true;
        }
#endif
#ifdef NATIVE_PBR_PREVIEW
        // A native Reforger section (BCR alpha = roughness, NMO B = metalness) hands GGX its authored values. Without
        // this the lane fell through to the RVMAT defaults below -- uniform roughness 0.85, F0 0.04, no metal -- and
        // every Everon wall was equally matt whatever its _BCR said (GGX_ALL on = the default since 2026-11-25).
        // The AO already went to the ambient term (m.native_ao), so the sun lobe takes no second occlusion.
        if (!have && pbr_rough_authored >= 0.0) {
            ggx_rough = clamp(pbr_rough_authored, 0.05, 1.0);
            ggx_metal = pbr_metal;
            ggx_f0 = 0.04;
            have = true;
        }
#endif
        if (!have) {
            if (sm.specular_slot != 0u && (sm.flags & SECTION_NATIVE_PBR_PREVIEW) == 0u) {
                // specular_debug holds the SMDI texel (G level, B gloss) sampled above
                power = power * specular_debug.y;
                level = level * specular_debug.x;
            }
            if (power > 0.0) {
                ggx_rough = clamp(sqrt(sqrt(2.0 / (power + 2.0))), 0.05, 0.95);
                ggx_f0 = clamp(level * 8.0 * 3.14159265 / (power + 8.0), 0.0, 0.08);
            }
            // every dielectric reflects ~4 % at normal incidence: the sky term shade() replaces gave it already
            ggx_f0 = max(ggx_f0, 0.04 * m.spec_mask);
        }
        let var_k = 0.15 * (dot(ggx_dn_x, ggx_dn_x) + dot(ggx_dn_y, ggx_dn_y));
        let kernel = min(2.0 * var_k, 0.2);
        let a = clamp(ggx_rough, 0.0, 1.0);
        ggx_rough = sqrt(sqrt(clamp(a * a * a * a + kernel, 0.0, 1.0)));
        m.refl_a = vec4<f32>(ggx_rough, ggx_f0, ggx_metal, 0.0);
        m.refl_b = vec4<f32>(GGX_ALL_CLASS, 0.0, 6.0, 0.0);
        m.refl_c = vec4<f32>(1.0, 0.0, 1.0, clamp(ggx_so, 0.0, 1.0));
#ifdef OFP_DEBUG_ROUGH
        // WGR_OFP_MATERIALS_DEBUG=1: the per-texel roughness that drives the GGX lobe (black = mirror, white = rough)
        return vec4<f32>(vec3<f32>(ggx_rough), 1.0);
#endif
#ifdef OFP_DEBUG_SPEC
        // WGR_OFP_MATERIALS_DEBUG=2: the sun's GGX specular alone (D x V x F x N.L x the texel's occlusion), from that
        // roughness and F0, Reinhard-compressed; red = metal share
        let dv = normalize(-in.world_pos);
        let dl = -frame.sun_dir_world.xyz;
        let dh = normalize(dv + dl);
        let dndl = max(dot(shading_normal, dl), 0.0);
        let dndv = max(dot(shading_normal, dv), 1e-4);
        let dndh = clamp(dot(shading_normal, dh), 0.0, 1.0);
        let dr = max(ggx_rough, 0.1);
        let da2 = dr * dr * dr * dr;
        let ddd = dndh * dndh * (da2 - 1.0) + 1.0;
        let dd = da2 / (3.14159265 * ddd * ddd);
        let dvis = 0.5 / max(dndl * sqrt(dndv * dndv * (1.0 - da2) + da2) + dndv * sqrt(dndl * dndl * (1.0 - da2) + da2), 1e-5);
        let dc = 1.0 - clamp(dot(dv, dh), 0.0, 1.0);
        let df = ggx_f0 + (1.0 - ggx_f0) * dc * dc * dc * dc * dc;
        let dspec = dd * dvis * df * dndl * ggx_so;
        let dshow = dspec / (1.0 + dspec);
        return vec4<f32>(dshow + 0.5 * ggx_metal, dshow, dshow, 1.0);
#endif
    }
#endif
    // Material Debug views. Placed after the tangent frame so Visualize Normal shows the
    // normal that actually shades this fragment, and after the alpha discard so cutouts stay
    // cut out. View 0 (full material) falls straight through.
    let dbg_view = matdbg_view();
    if (dbg_view == MATDBG_VIEW_BASE_COLOR) {
        // Show exactly what shade() consumes: decode under the HDR flag so the
        // output encode round-trips to the authored values. Without this the
        // reference view double-gammas and everything reads pale.
        var base_dbg = base.rgb;
        if (linear > 0.5) {
            base_dbg = srgb_to_linear(base_dbg);
        }
        return vec4<f32>(base_dbg, out_a);
    }
    if (dbg_view == MATDBG_VIEW_NORMAL) {
        return vec4<f32>(normal_ts_dbg * 0.5 + vec3<f32>(0.5), out_a);
    }
    if (dbg_view == MATDBG_VIEW_AMBIENT_SHADOW) {
        // This is the screen-space ambient term that actually reaches shade(). It is deliberately
        // named in the UI rather than pretending the native path has an authored _AS stage.
        return vec4<f32>(vec3<f32>(gtao_ao(in.clip.xy)), out_a);
    }
    if (dbg_view == MATDBG_VIEW_SPECULAR_GLOSS) {
        return vec4<f32>(specular_debug, 1.0);
    }
    if (dbg_view == MATDBG_VIEW_UV) {
        // UV0 is red/green; UV1's U is blue. fract keeps tiled and mirrored coordinates readable.
        let uv0 = fract(in.uv);
        let uv1 = fract(in.uv1);
        return vec4<f32>(uv0.x, uv0.y, uv1.x, out_a);
    }
    // GROVE-LOOK2 round 5 (GROVE-REVIEW-FABLE step 5, palette half): Grove leaves (near level) and twig cards
    // (mid and beyond) take one leaf grade, so both levels turn darker and deeper green by the same rule and
    // the ~25 m hand-over gets no step. Per-channel gains (red and blue down more than green = more
    // saturated, less yellow), weighted by how green the texel is, so the cards' twig wood and the bark
    // are left alone. WGR_GROVE_LEAF_PALETTE="r,g,b" gains, 0 = off.
    if (grove_leaf_palette_on > 0.5 && (sm.flags & (SECTION_GROVE_TWIG | SECTION_GROVE_LEAF)) != 0u) {
        let greenness = smoothstep(0.02, 0.18, (base.g - max(base.r, base.b)) / max(base.g, 1e-4));
        let gains = vec3<f32>(grove_leaf_palette_r, grove_leaf_palette_g, grove_leaf_palette_b);
        base = vec4<f32>(base.rgb * mix(vec3<f32>(1.0), gains, greenness), base.a);
    }
#ifdef FAR_FOREST_SI
    // FAR-FOREST-SI: the leaf albedo in linear light, in our near leaves' grade (as the impostors take it);
    // base is still encoded here (shade() linearises it), so decode it the same way.
    let si_base = select(base.rgb, srgb_to_linear(base.rgb), linear > 0.5);
#endif
    // View 6 (LightingOnly): shade with a WHITE albedo, so the output is the lighting
    // multiplier this surface is handed rather than albedo x lighting. Read beside view 1
    // (BaseColorOnly) it separates the two factors of an over-bright surface, which is the
    // measurement that decides whether to go to the texture or to the light. Everything else
    // about the fragment -- normal, shadow, AO, fog, specular -- is untouched.
    if (dbg_view == MATDBG_VIEW_LIGHTING) {
        base = vec4<f32>(1.0, 1.0, 1.0, base.a);
    }
    // GROVE-LOOK2 round 4: a twig card's crown_ao is its crown's sun transmittance (vs_gpu): the direct sun
    // takes it whole, the ambient the openness rebuilt from it over the old GROVE_TWIG_CROWN_AO range.
    let twig_crown_sun = (sm.flags & SECTION_GROVE_TWIG) != 0u && grove_twig_crown_sun > 0.0;
    let twig_baked = grove_bv.y >= 0.0;
    if (twig_baked) {
        // GROVE-BAKED-VIS: the sun takes the baked visibility, the sky the baked AO (vs_gpu)
        m.native_ao = m.native_ao * grove_bv.y;
        m.grove_crown_shade = 1.0 - crown_occ;
        if (grove_baked_vis > 7.5) {
            return vec4<f32>(crown_occ, grove_bv.y, 0.0, 1.0);
        }
    } else if (twig_crown_sun) {
        m.native_ao = m.native_ao * mix(1.0 - GROVE_TWIG_CROWN_AO, 1.0, crown_occ);
        m.grove_crown_shade = 1.0 - crown_occ;
        if (grove_twig_crown_sun > 7.5) {
            return vec4<f32>(crown_occ, 0.0, 0.0, 1.0);
        }
    } else if (crown_occ_ambient) { m.native_ao = m.native_ao * crown_occ; }
    if (grove_crown_depth > 0.0 && !twig_baked && (sm.flags & (SECTION_GROVE_TWIG | SECTION_GROVE_LEAF)) != 0u &&
        (sm.far_normals & 0x80000000u) != 0u && (sm.far_normals & 0x2000u) == 0u) {
        let cd_w = smoothstep(GROVE_CROWN_DEPTH_NEAR, GROVE_CROWN_DEPTH_FAR, length(in.world_pos));
        if (cd_w > 0.0) {
            let cd_r = max(f32(sm.far_normals & 0xFFFu) * 0.1, 0.5);
            var cd_d = (in.model_pos - vec3<f32>(0.0, f32((sm.far_normals >> 14u) & 0xFFFu) * 0.1, 0.0)) / cd_r;
            cd_d.y = cd_d.y / (1.0 + f32((sm.far_normals >> 26u) & 0x1Fu) * 0.125);
            // core: dark inside ~0.4 R, open on the outer shell; underside: the lower third of the crown sees
            // ground, not sky
            let cd_core = smoothstep(0.35, 0.95, length(cd_d));
            let cd_under = smoothstep(-0.85, 0.25, cd_d.y);
            let cd_keep = 1.0 - min(grove_crown_depth, 1.0) * cd_w * (1.0 - cd_core * cd_under);
            if (grove_crown_depth > 1.5) {
                // debug view (WGR_GROVE_CROWN_DEPTH=2): green = the ambient kept, red = this section has a crown
                return vec4<f32>(1.0, cd_keep, 0.0, 1.0);
            }
            m.native_ao = m.native_ao * cd_keep;
        }
    }
    // GROVE-TWIG-FIX: Grove's dense twig crowns take back shade()'s near-field foliage ambient boost
    // (frame.foliageb.x), which lifts OFP's sparse legacy cards and flattened these into a pale sheet --
    // the reason native Enfusion crowns already run without it (EngineWgpu nativeDenseCrowns).
    // GROVE-LOOK2: the near level's dense opaque leaves too, so near and mid take the same ambient.
    if ((sm.flags & (SECTION_GROVE_TWIG | SECTION_GROVE_LEAF)) != 0u) {
        var twig_fade = 1.0;
        if (frame.foliageb.w > 0.0) {
            twig_fade = 1.0 - smoothstep(frame.foliageb.w * 0.5, frame.foliageb.w, length(in.world_pos));
        }
        var twig_dusk = 1.0;
        if (frame.foliagec.w > 0.0) { twig_dusk = clamp(frame.foliagec.w, 0.05, 1.0); }
        var twig_day = 0.0;
        if (frame.sun_dir_world.w > 0.0) { twig_day = pow(min(frame.sun_dir_world.w, 1.0), twig_dusk); }
        m.native_ao = m.native_ao / max(1.0 + (frame.foliageb.x - 1.0) * twig_fade * twig_day, 1.0);
    }
#ifdef FAR_FOREST_ANY
    // FAR-FOREST look (WGR_FAR_FOREST_CONTRAST/_HUE/_VARY=1, each compiled in by its own define, default off): the
    // Grove crowns from FF_NEAR..FF_FAR m outward, ported from SamG-Coder/SmartImposter (MIT, @34d4cb1):
    //  HUE  -- shared.glsl treeTint(): leaves x mix((0.82,1,0.70),(1.18,1.02,0.62),h1) x mix(0.78,1.18,h2), whose
    //          mean (1.0,1.01,0.66) is a yellow-green shift (blue cut by a third). Ours applies it on top of the
    //          Grove leaf palette (0.33,0.55,0.38), which tilts blue over red and darkens: FF_HUE_TINT = that mean
    //          x (1.2, 1.09, 0.91), giving back part of the palette's red and green (SmartImposter grades nothing).
    //  VARY -- the same treeTint's spread around that mean, per crown (a ~7 m world cell here: a block of Grove
    //          crowns is one instance, so there is no per-tree seed in summer).
    //  CONTRAST -- main.rgen: "sky fill is kept well below the sun so shaded crowns go properly dark", and
    //          impostor.rchit ao = a x mix(0.7, 1, skyVis): the sky light falls with the crown's own openness.
    //          Ours: the sky term x FF_SKY_FILL x mix(FF_GAP_AO, 1, crown sun transmittance), the sun x FF_SUN_GAIN.
    // Weighted by the texel's greenness (twig wood and bark keep their colour) and 0 inside FF_NEAR (near unchanged).
    if ((sm.flags & (SECTION_GROVE_TWIG | SECTION_GROVE_LEAF)) != 0u) {
        let ff_w = smoothstep(FF_NEAR, FF_FAR, length(in.world_pos));
        if (ff_w > 0.0) {
            let ff_green = ff_w * smoothstep(0.02, 0.18, (base.g - max(base.r, base.b)) / max(base.g, 1e-4));
            var ff_tint = vec3<f32>(1.0);
#ifdef FAR_FOREST_HUE
            ff_tint = ff_tint * FF_HUE_TINT;
#endif
#ifdef FAR_FOREST_VARY
            ff_tint = ff_tint * ff_crown_vary(in.world_pos.xz + frame.cam_pos.xz);
#endif
            base = vec4<f32>(base.rgb * mix(vec3<f32>(1.0), ff_tint, ff_green), base.a);
#ifdef FAR_FOREST_CONTRAST
            m.native_ao = m.native_ao * mix(1.0, FF_SKY_FILL * mix(FF_GAP_AO, 1.0, clamp(crown_occ, 0.0, 1.0)), ff_w);
            m.grove_crown_shade = 1.0 - (1.0 - m.grove_crown_shade) * mix(1.0, FF_SUN_GAIN, ff_w);
#endif
        }
    }
#endif
    // GROVE-LOOK2 (GROVE-REVIEW-FABLE steps 1/3): Grove leaves AND twig cards take one leaf light with no
    // view term (shade() grove_light 1), Grove wood the canopy's downwelling light (2). WGR_GROVE_LEAF_LOOK=0
    // sets neither flag, so the stock model stands.
    if (veg_cutout && (sm.flags & (SECTION_GROVE_TWIG | SECTION_GROVE_LEAF)) != 0u) {
        m.grove_light = 1.0;
        // GROVE-FROM-MEGAPLANTS S4: transmission tint (all Grove leaves and cards) and leaf thickness (near leaves)
        var back_tint = vec3<f32>(grove_trans_tint_r, grove_trans_tint_g, grove_trans_tint_b);
        if (grove_leaf_thickness > 0.0 && (sm.flags & SECTION_GROVE_LEAF) != 0u) {
            back_tint = back_tint * mix(1.0, 1.0 - grove_leaf_thick_r, min(grove_leaf_thickness, 1.0));
        }
        if (any(back_tint != vec3<f32>(1.0))) { m.grove_back_tint = max(back_tint, vec3<f32>(1e-4)); }
    } else if ((sm.flags & SECTION_GROVE_BARK) != 0u) {
        m.grove_light = select(2.0, 3.0, grove_bark_canopy_ao > 0.5);
    }
    // FOREST-LEAF-LOOK: the generated forest trees' leaves take the screen-space AO and contact shadows
    // (GTAO) that other vegetation cutouts skip (REN-OBJ-001), so leaves shade each other up close
    // (owner: "make sure the leaves are self-shadowing each other").
    var screen_ao_ok = !(veg_cutout && foliage_screen_ao < 0.5);
#ifdef FOREST_LEAF_LOOK
    if ((sm.flags & SECTION_FOREST_INTERIOR) != 0u && section_is_leaf(sm.alpha_ref, sm.flags)) { screen_ao_ok = true; }
#endif
#ifdef RAIN_WET_SURFACES
    // RAIN-WET (rain_wet.wgsl), as shader3d.wgsl: a wet retained object -- porous surfaces darken as they soak,
    // every surface gains the water film's gloss, tops more than walls and undersides hardly. Not foliage cards,
    // not the ground receivers (their ground has its own wetness).
    var obj_film = 0.0;
    if (frame.ground_weather.x > 0.0 && linear > 0.5 && !veg_cutout && !retained_ground_receiver(in)) {
        let obj_wet = clamp(frame.ground_weather.x, 0.0, 1.0) * rain_wet_exposure(geometric_normal)
            * rain_wet_reach(in.world_pos + frame.cam_pos.xyz + geometric_normal * 0.25);
        if (obj_wet > 0.0) {
            let por = rain_wet_porosity(sm.specular.w, max(sm.specular.r, max(sm.specular.g, sm.specular.b)));
            base = vec4<f32>(base.rgb * pow(rain_wet_darkening(por, obj_wet), 1.0 / 2.2), base.a);
            obj_film = rain_wet_film(por, obj_wet);
            m.spec_power = mix(m.spec_power, max(m.spec_power, 150.0), obj_film);
            m.specular = mix(m.specular, max(m.specular, frame.sun_diffuse.rgb * 0.5), obj_film);
            m.spec_mask = mix(m.spec_mask, max(m.spec_mask, 1.0), obj_film);
        }
    }
#endif
    let rgb = shade(
        // `geometric_normal` rides along beside the shading normal so the directional sky
        // ambient can recover how far the normal map turned this pixel; see shade()'s
        // `geo_normal` parameter. Kept in step with shader3d.wgsl's call by construction --
        // the two paths must not disagree about how a normal-mapped surface takes sky light.
#ifdef NATIVE_PBR_PREVIEW
        base.rgb * pbr_diffuse_scale, m, shading_normal, geometric_normal, in.world_pos, in.fog, dwx, dwy, linear,
#else
        base.rgb, m, shading_normal, geometric_normal, in.world_pos, in.fog, dwx, dwy, linear,
#endif
        // Per-model baked sky visibility (LIT-020 Stage 2), 1 when the model has no volume.
        own_sky_vis,
        own_sky_dir,
        foliage_shadow_ao,
        // Retained objects are never the first-person cockpit (is_cockpit = false).
        veg_cutout, false, veg_cutout, retained_is_veg(in) != 0u, false, in.clip.xy,
        screen_ao_ok,
        retained_snow_receiver(in), retained_snow_exposure(in),
        retained_tree_snow_cover(in),
        retained_ground_receiver(in),
        frame.snow_surface.x,
        vec2<f32>(far_crown_shadow_budget, far_crown_shadow_tent),
        retained_ground_dip(in),
    );
    // REN-ATM-001: read back what shade()'s apply_fog actually did to THIS fragment and bin it by
    // shader family. Placed immediately after shade() so nothing between the fog and the count can
    // change the answer, and keyed on the same `veg_cutout` / `sm.alpha_ref` the leaf lighting
    // uses, so "the vegetation path" means here exactly what it means there.
    if (atmo_applied()) {
        census(select(4u, 5u, sm.alpha_ref > 0.0));
        if (veg_cutout) {
            census(6u);
        }
    } else {
        census(7u);
    }
    // DZ-003 -- Fresnel-weighted sky reflection for materials that declared themselves
    // reflective (DayZ's CalmWater family). Every other section takes the branch
    // not-taken and is bit-identical to before -- measured: outside the pond quad, the
    // frame differs by at most 0.12/255 per channel.
    //
    // DZ-007: and only while the dev panel's "Disable Fresnel / Environment" checkbox is
    // clear. Read per fragment from the frame UBO so it takes effect on a world that is
    // already loaded -- see PushMaterialDebug in EngineWgpu.hpp.
    var out_rgb = rgb;
#ifdef FAR_FOREST_SI
    // FAR-FOREST-SI: Grove leaves and twig cards past FF_NEAR..FF_FAR m take SmartImposter's far-tree shading.
    // Inputs: the card's shading normal with a fixed spread of 0.5 (theirs is the baked |mean leaf normal|; a
    // Grove card has none), the crown's sun transmittance x the cascades x cloud shadow as their traced
    // shadow, and our ambient occlusion (native_ao: crown depth, baked crown AO) as their baked skyVis.
    if (linear > 0.5 && veg_cutout && (sm.flags & (SECTION_GROVE_TWIG | SECTION_GROVE_LEAF)) != 0u) {
        let si_w = smoothstep(FF_NEAR, FF_FAR, length(in.world_pos));
        if (si_w > 0.0) {
            let si_abs = in.world_pos + frame.cam_pos.xyz;
            let si_l = normalize(-frame.sun_dir_world.xyz);
            let si_sh = clamp(crown_occ, 0.0, 1.0) * (1.0 - csm_occlusion_point(in.world_pos + si_l)) *
                cloud_sun_shadow(si_abs.xz);
            let si_col = si_far_crown(si_base, si_abs.xz, shading_normal, 0.5, normalize(in.world_pos), si_sh,
                m.native_ao, length(in.world_pos));
            out_rgb = mix(out_rgb, apply_fog(si_col, in.world_pos), si_w);
        }
    }
#endif
    if ((sm.flags & SECTION_REFLECTIVE) != 0u && linear > 0.5
        && !matdbg_flag(MATDBG_DISABLE_FRESNEL_ENV)) {
        out_rgb = env_reflection(out_rgb, shading_normal, in.world_pos, in.fog);
    }
#ifdef RAIN_WET_SURFACES
    // RAIN-WET: the water film mirrors the surroundings (sky map, darkened toward the horizon).
    if (obj_film > 0.0 && (sm.flags & SECTION_REFLECTIVE) == 0u) {
        let wv = normalize(-in.world_pos);
        let wn = select(-geometric_normal, geometric_normal, dot(geometric_normal, wv) >= 0.0);
        let wr = reflect(-wv, normalize(mix(wn, shading_normal, 0.3)));
        let wenv = sky_env_sample(wr) * rain_wet_env_horizon(wr) * mix(0.7, 1.0, obj_film);
        let wf = rain_wet_fresnel(dot(wn, wv)) * obj_film * clamp(in.fog, 0.0, 1.0)
            * cave_daylight(in.world_pos + frame.cam_pos.xyz) * gtao_ao(in.clip.xy);
        out_rgb = mix(out_rgb, wenv, wf);
    }
#endif
    return vec4<f32>(out_rgb, out_a);
}

// The uv fs_gpu samples the BASE colour (and therefore the cutout alpha) at. Layer 0 carries its
// own transform on a Multi material, so a prepass that tested the raw uv tested a different texel
// and could keep a fragment the colour pass discards. `prepass_match` is a pipeline-override
// constant, so this branch folds at compile time and the caller's textureSample stays in uniform
// control flow.
fn prepass_base_uv(uv: vec2<f32>, layer0: vec4<f32>) -> vec2<f32> {
    if (prepass_match > 0.5) {
        return uv * layer0.xy + layer0.zw;
    }
    return uv;
}

// fs_gpu's reflected-view waterline clip, so the prepass never lays depth for a fragment the
// colour pass will clip away. Inert on a main camera (which uploads a zero plane, gfx3d/mod.rs
// ~5048) and on the planar reflection, which has no prepass — carried for symmetry, not for a
// measured defect.
fn prepass_clipped(world_pos: vec3<f32>) -> bool {
    if (prepass_match < 0.5) {
        return false;
    }
    let clip_len2 = dot(frame.clip_plane.xyz, frame.clip_plane.xyz);
    return clip_len2 > 0.0 &&
        dot(frame.clip_plane.xyz, world_pos + frame.cam_pos.xyz) + frame.clip_plane.w < 0.0;
}

// Depth+normal PREPASS fragment: no shading — writes ONLY the view-space octahedral normal
// into the Rg16Float G-buffer (depth is written by the fixed-function stage). Mirrors
// shader3d's fs_prepass, but reads the per-section cutout threshold + bindless texture from
// section_materials (the GPU-driven path is per-section, not per-instance). Cutout foliage
// applies the SAME discard as fs_gpu so prepass coverage matches the colour pass.
@fragment
fn fs_gpu(in: VsOut
    , @builtin(front_facing) front: bool
) -> @location(0) vec4<f32> {
    var pom_in = in;
    pom_in.uv = align_downslope_uv(pom_in);
#ifdef BARK_POM
    pom_in.uv = bark_pom_uv(pom_in);
#endif
#ifdef OBJECT_POM
    pom_in.uv = object_pom_uv(pom_in);
#endif
    return fs_gpu_body(pom_in, front);
}

#ifdef EARLY_DEPTH
// REN-OBJ-004: the same colour shader with the depth test FORCED before it runs. Legal only on
// a pipeline that does not write depth (the prepassed main-view colour pass): with writes on,
// a forced early test would also write the depth of fragments the body then discards. The
// census (REN-OBJ-003) measured two shaded cutout fragments per covered pixel on Everon --
// the card behind every visible card shaded and then rejected by the prepass depth. This
// entry rejects it first. Compiled only when the device has SHADER_EARLY_DEPTH_TEST (the
// EARLY_DEPTH define); WGR_OBJECT_EARLY_Z selects it (cull.rs / mod.rs).
@fragment
@early_depth_test(force)
fn fs_gpu_early(in: VsOut
    , @builtin(front_facing) front: bool
) -> @location(0) vec4<f32> {
    var pom_in = in;
    pom_in.uv = align_downslope_uv(pom_in);
#ifdef BARK_POM
    pom_in.uv = bark_pom_uv(pom_in);
#endif
#ifdef OBJECT_POM
    pom_in.uv = object_pom_uv(pom_in);
#endif
    return fs_gpu_body(pom_in, front);
}
#endif

// fs_gpu_prepass's census word, waterline clip and cutout discard (see PREPASS-ALPHA-FIRST there).
fn prepass_alpha_test(in: VsOut, dwx: vec3<f32>, dwy: vec3<f32>) {
    let season_fw = fwidth(in.uv); // GROVE-SEASONS: before any discard (uniform control flow)
    census(2u);
    if (prepass_clipped(in.world_pos)) {
        discard;
    }
    let sm = section_materials[in.section];
    if (sm.alpha_ref > 0.0) {
        let base_uv = prepass_base_uv(in.uv, sm.layer_uv[0]);
        // Same mip-coverage lift as fs_gpu, or the prepass keeps depth for texels the colour
        // pass discards (and vice versa) -- the exact mismatch prepass_match exists to prevent.
        let dims0 = vec2<f32>(textureDimensions(textures[sm.texture_slot]));
        let texel = textureSampleBias(textures[sm.texture_slot], samplers[sm.sampler_idx], base_uv, frame.renscale.x);
        let a = fade_faces_alpha(mip_alpha_boost(texel.a, base_uv, dims0, cutout_mip_alpha),
            sm.crown_ao_p1.x, in.world_pos, dwx, dwy);
        if (a < sm.alpha_ref) {
            discard;
        }
        if (retained_card_season(in, sm, texel.rgb, base_uv, season_fw * abs(sm.layer_uv[0].xy)) == 1u) {
            discard; // GROVE-SEASONS: the same fallen card leaf fs_gpu drops
        }
    }
}

@fragment
fn fs_gpu_prepass(in: VsOut, @builtin(front_facing) front: bool) -> @location(0) vec2<f32> {
    let dwx = dpdx(in.world_pos);
    let dwy = dpdy(in.world_pos);
#ifdef FAR_FOREST_SI
    if (si_is_impostor(in.section)) {
        // FAR-FOREST-SI: the colour pass's impostor hit, so both passes keep the same pixels
        let si_h = si_trace(in, dwx, dwy);
        if (!front || !si_h.hit || prepass_clipped(in.world_pos)) {
            discard;
        }
        return oct_encode(normalize((frame.view * vec4<f32>(si_world_normal(in, si_h), 0.0)).xyz));
    }
#endif
    if (cutout_back_face_rejected(front, in.section) || vox_fade_rejected(in.section, in.world_pos, in.clip.xy) || lod_fade_rejected(in.section, in.world_pos, in.clip.xy, in.model_id, in.model_pos)) {
        discard;
    }
    // PREPASS-ALPHA-FIRST (override prepass_alpha_first, WGR_PREPASS_ALPHA_FIRST): the cutout test before the
    // normal and snow work, so the many transparent card texels a crown's prepass rasterises are discarded
    // before it. Same tests, same order of discards, same output for every fragment that survives.
    if (prepass_alpha_first > 0.5) {
        prepass_alpha_test(in, dwx, dwy);
    }
    let surface_n = surface_normal(in.normal, in.world_pos, dwx, dwy);
    let snow_cover = object_snow_coverage(in.world_pos, surface_n, retained_snow_receiver(in) && linear > 0.5, retained_snow_exposure(in));
    let snow_surface_n = object_snow_normal(in.world_pos, surface_n, surface_n, dwx, dwy, snow_cover);
    if (prepass_alpha_first < 0.5) {
        prepass_alpha_test(in, dwx, dwy);
    }
    // in.normal is world space; the view matrix's translation is zeroed, so transforming the
    // direction gives view space (matches shader3d::fs_prepass).
    let n_view = (frame.view * vec4<f32>(snow_surface_n, 0.0)).xyz;
    return oct_encode(normalize(n_view));
}

// RFG-144: Enfusion `FadeFaces` (section crown_ao_p1.x, 0 = off). A leaf card turned edge-on to
// the viewer fades out below this |N.V| -- without it the edge-on cards drew as long smeared
// streaks of stretched leaf texture through every crown. The GEOMETRIC face normal from the
// position derivatives, not the vertex normal: crown cards carry bent normals pointing out of the
// crown, which say nothing about which way the card faces.
fn fade_faces_alpha(a: f32, fade: f32, world_pos: vec3<f32>, dwx: vec3<f32>, dwy: vec3<f32>) -> f32 {
    if (fade <= 0.0) {
        return a;
    }
    let n = cross(dwx, dwy);
    let len = length(n);
    if (len <= 1e-12) {
        return a;
    }
    let ndv = abs(dot(n / len, normalize(-world_pos)));
    return a * smoothstep(0.0, fade, ndv);
}

// Actual retained material alpha and authored wind; no shading/target sampling.
@fragment
fn fs_gpu_weather_depth(in: VsOut) {
    let season_fw = fwidth(in.uv);
    let sm = section_materials[in.section];
    if (sm.alpha_ref > 0.0) {
        let base_uv = prepass_base_uv(in.uv, sm.layer_uv[0]);
        let dims = vec2<f32>(textureDimensions(textures[sm.texture_slot]));
        let texel = textureSampleBias(textures[sm.texture_slot], samplers[sm.sampler_idx], base_uv, frame.renscale.x);
        let alpha = mip_alpha_boost(texel.a, base_uv, dims, cutout_mip_alpha);
        if (alpha < sm.alpha_ref) { discard; }
        if (retained_card_season(in, sm, texel.rgb, base_uv, season_fw * abs(sm.layer_uv[0].xy)) == 1u) { discard; } // GROVE-SEASONS
    }
}

// A2C prepass twin (MSAA), mirroring shader3d::fs_prepass_a2c for the GPU-driven set. Returns a
// vec4 so location(0)'s .a carries coverage for alpha-to-coverage; cutout emits the sharpened
// coverage (matching fs_gpu), opaque emits 1.0. Writes depth to exactly the covered samples so
// terrain fills the rest (no edge halo). The whole set goes through this pipeline, hence the
// per-fragment opaque/cutout split rather than a pipeline override.
@fragment
fn fs_gpu_prepass_a2c(in: VsOut, @builtin(front_facing) front: bool) -> @location(0) vec4<f32> {
    let season_fw = fwidth(in.uv);
    let dwx = dpdx(in.world_pos);
    let dwy = dpdy(in.world_pos);
#ifdef FAR_FOREST_SI
    if (si_is_impostor(in.section)) {
        let si_h = si_trace(in, dwx, dwy);
        if (!front || !si_h.hit || prepass_clipped(in.world_pos)) {
            discard;
        }
        let si_oct = oct_encode(normalize((frame.view * vec4<f32>(si_world_normal(in, si_h), 0.0)).xyz));
        return vec4<f32>(si_oct.x, si_oct.y, 0.0, 1.0);
    }
#endif
    if (cutout_back_face_rejected(front, in.section) || vox_fade_rejected(in.section, in.world_pos, in.clip.xy) || lod_fade_rejected(in.section, in.world_pos, in.clip.xy, in.model_id, in.model_pos)) {
        discard;
    }
    let surface_n = surface_normal(in.normal, in.world_pos, dwx, dwy);
    let snow_cover = object_snow_coverage(in.world_pos, surface_n, retained_snow_receiver(in) && linear > 0.5, retained_snow_exposure(in));
    let snow_surface_n = object_snow_normal(in.world_pos, surface_n, surface_n, dwx, dwy, snow_cover);
    census(2u);
    census(3u);
    if (prepass_clipped(in.world_pos)) {
        discard;
    }
    let sm = section_materials[in.section];
    var cov = 1.0;
    if (sm.alpha_ref > 0.0) {
        let base_uv = prepass_base_uv(in.uv, sm.layer_uv[0]);
        let dims0 = vec2<f32>(textureDimensions(textures[sm.texture_slot]));
        let texel = textureSampleBias(textures[sm.texture_slot], samplers[sm.sampler_idx], base_uv, frame.renscale.x);
        let alpha = fade_faces_alpha(mip_alpha_boost(texel.a, base_uv, dims0, cutout_mip_alpha),
            sm.crown_ao_p1.x, in.world_pos, dwx, dwy);
        cov = a2c_coverage(alpha, sm.alpha_ref);
        if (cov <= 0.0 || retained_card_season(in, sm, texel.rgb, base_uv, season_fw * abs(sm.layer_uv[0].xy)) == 1u) {
            discard;
        }
    }
    let n_view = (frame.view * vec4<f32>(snow_surface_n, 0.0)).xyz;
    let oct = oct_encode(normalize(n_view));
    return vec4<f32>(oct.x, oct.y, 0.0, cov);
}

// ---------------------------------------------------------------------------------
// REN-TEMP-001T: velocity twin of the retained path. Rasterises the SAME in-frustum
// set the prepass draws, but only canopy instances survive the VS (everything else
// collapses to w=0 and never reaches the rasteriser): swaying vegetation is the one
// retained content whose motion the fullscreen camera reprojection cannot know.
// The conform + sway maths below is a COPY of vs_gpu's (and the sway formula a copy
// of frame.wgsl veg_sway_offset with the frame lanes swapped for last frame's) —
// keep all three in sync; the 9-vs-17-word bake stride taught us what silent copy
// drift costs.
//
// group(2) here OVERLAYS the bindless-texture group of the colour/prepass variants:
// the device honours only 5 bind groups, and this entry point never touches the
// bindless array, so the slot is reused (same per-entry-point duplicate-binding
// pattern as temporal.wgsl).

struct GpuVelParams {
    cur_vp: mat4x4<f32>,   // UNJITTERED current view-proj
    prev_vp: mat4x4<f32>,  // previous frame's view-proj
    sway_prev: vec4<f32>,  // amp, time*speed, wind_dir.x, wind_dir.z (LAST frame)
    sway_prev2: vec4<f32>, // gust, leaf flutter, stiffness, PERF-VEG-VEL-DIST metres (0 = all)
    cam_delta: vec4<f32>,  // cam_cur - cam_prev (prev-camera-relative rebase)
    vmisc: vec4<f32>,      // x = depth-ratio tolerance for the visibility compare
};

// group(3) OVERLAYS the sampler-array slot: the velocity FS alpha-tests through
// samplerless textureLoad, so samplers are the one group this variant never needs.
@group(3) @binding(0) var<uniform> velp: GpuVelParams;
@group(3) @binding(1) var vel_scene_depth: texture_depth_2d;

fn veg_sway_prev_at(model_y: f32, phase_xz: vec2<f32>, leaf: f32) -> vec3<f32> {
    let amp = velp.sway_prev.x;
    if (amp <= 0.0) {
        return vec3<f32>(0.0, 0.0, 0.0);
    }
    let t = velp.sway_prev.y;
    let dir = vec2<f32>(velp.sway_prev.z, velp.sway_prev.w);
    let hn = clamp(max(model_y, 0.0) / 12.0, 0.0, 3.0);
    let coherent_hs = model_y / 12.0 * (1.6 / max(velp.sway_prev2.z, 0.25));
    let hs = select(pow(hn, velp.sway_prev2.z), coherent_hs, leaf < 0.0);
    // RFG-136: the coherent mode (leaf < 0, every native tree) snaps its phase to a 2 m cell
    // (frame.wgsl veg_sway_phase). This copy used the raw phase, so the motion vectors described
    // a different sway than the one drawn and DLSS smeared every native crown.
    let cell = vec2<f32>(2.0, 2.0);
    let ph_xz = select(phase_xz, floor(phase_xz / cell) * cell + cell * 0.5, leaf < 0.0);
    let ph = dot(ph_xz, vec2<f32>(0.37, 0.29));
    let gust = 1.0 + 0.65 * velp.sway_prev2.x;
    let s = sin(t * 0.9 + ph) * 0.65 + sin(t * 1.63 + ph * 1.7) * 0.35;
    var bend = dir * (amp * hs * s * gust);
    if (leaf > 0.0) {
        let f = velp.sway_prev2.y * leaf;
        let perp = vec2<f32>(-dir.y, dir.x);
        bend = bend + (dir * sin(t * 5.7 + ph * 3.1) + perp * sin(t * 4.3 + ph * 2.3)) *
                          (min(amp * hs * 0.22 * gust, 0.025) * f);
    }
    return vec3<f32>(bend.x, 0.0, bend.y);
}

struct VelVsOut {
    @builtin(position) pos: vec4<f32>,
    @location(0) cur_clip: vec4<f32>,
    @location(1) prev_clip: vec4<f32>,
    // Cutout alpha test (owner report: sway velocity bleeding onto pixels seen
    // THROUGH a hedge): uv + the section index for alpha_ref / texture_slot.
    @location(2) uv: vec2<f32>,
    @location(3) @interpolate(flat) section: u32,
    // GROVE-SEASONS: the tree's season seed (0 off a season section), for the card leaf test.
    @location(4) @interpolate(flat) season_seed: u32,
    // GROVE-SEASONS: (loss, turn) from the frame lanes, as the camera group may not be visible to this fragment stage.
    @location(5) @interpolate(flat) season: vec2<f32>,
};

@vertex
fn vs_gpu_velocity(
    @builtin(instance_index) rec_slot: u32,
    @location(0) pos_in: vec3<f32>,
    @location(2) uv: vec2<f32>,
    @location(5) conform_sel: u32,
    @location(7) uv1: vec2<f32>,
) -> VelVsOut {
    var out: VelVsOut;
    let rec = records[rec_slot];
    let inst = instances[rec.instance & TIMED_INST_MASK];
    let pos = tree_cut_pos(pos_in, inst.flags, inst.conform0.x, inst.conform1.y, inst.conform1.z);
    // GROVE-BAKED-VIS: the card's code off its UV, as vs_gpu
    out.uv = grove_bv_decode(uv, section_materials[rec.section].flags).uv;
    out.section = rec.section;
    let canopy = inst.flags & (INST_CANOPY_BUSH | INST_CANOPY_TREE | INST_CANOPY_FOREST);
    // PERF-VEG-VEL-DIST: beyond velp.sway_prev2.w metres (0 = no limit) a tree's sway moves it a small
    // fraction of a pixel per frame, so the camera reprojection is all the upscaler needs there -- the
    // twin cost ~1.9 ms redrawing every visible tree into the velocity target (inland forest bench).
    var far_tree = velp.sway_prev2.w > 0.0 && length(inst.center.xyz - frame.cam_pos.xyz) > velp.sway_prev2.w;
#ifdef FAR_FOREST_SI
    // FAR-FOREST-SI: an impostor is a still picture of the plant (exact under the camera reprojection),
    // and its unit quad is not geometry this VS can place
    far_tree = far_tree || si_is_impostor(rec.section);
#endif
    if (canopy == 0u || frame.foliaged.x <= 0.0 || far_tree) {
        // Not swaying: the fullscreen camera reprojection is already exact. Collapse.
        out.pos = vec4<f32>(0.0, 0.0, 0.0, 0.0);
        out.cur_clip = out.pos;
        out.prev_clip = out.pos;
        return out;
    }
    let world = inst.world;
    let world_pos_abs = world * vec4<f32>(pos, 1.0);
    var world_pos = world_pos_abs.xyz - frame.cam_pos.xyz;
    // Conform (copy of vs_gpu, position lanes only — normals don't matter here).
    let mode = inst.conform2.z;
    if (mode > 1.5) {
        let sy = surface_y(world_pos_abs.xz);
        if (conform_sel == 1u) {
            world_pos.y = sy + world_pos.y - inst.conform0.x;
        } else if (conform_sel == 2u) {
            world_pos.y = surface_y_raster(world_pos_abs.xz, frame.cam_pos.xyz) - frame.cam_pos.y;
        }
    } else if (mode > 0.5) {
        let s = inst.conform0.x;
        let xIn = world_pos_abs.x * s + inst.conform0.y;
        let zIn = world_pos_abs.z * s + inst.conform0.z;
        let y00 = inst.conform1.x; let y10 = inst.conform1.y;
        let d1000 = inst.conform1.z; let d0100 = inst.conform1.w;
        let d1011 = inst.conform2.x; let d0111 = inst.conform2.y;
        let triA = xIn <= 1.0 - zIn;
        let py = select(y10 + d0111 - d1011 * xIn - zIn * d0111,
                        y00 + d1000 * zIn + d0100 * xIn, triA);
        world_pos.y = py - frame.cam_pos.y + pos.y + inst.conform0.w;
    }
    // Phase seed (copy of vs_gpu): per-tree crown centroid on forest patches.
    var phase_xz = inst.center.xz;
    if ((inst.flags & INST_CANOPY_FOREST) != 0u) {
        let cw = world * vec4<f32>(crown_centres[conform_sel].xyz, 1.0);
        phase_xz = cw.xz;
    }
    let leaf_cutout = select(select(0.0, 1.0, section_materials[rec.section].alpha_ref > 0.0),
                      -1.0, (inst.flags & INST_COHERENT_TREE_WIND) != 0u);
    // GROVE-SWAY (tester 2026-11-18: single trees' branches "don't sway together with the trunk"): a Grove twig card
    // carries its branch's own chain in the BRANCH-WIND band and swings with it. The legacy cutout flutter on top
    // (2.5 cm, 4-6 rad/s) moved the card's needles and its baked limb off the limb wood next to it; it stays on every
    // other cutout. The near level of a single conifer IS its twig cards, so the singles showed it close up.
    let leaf = select(leaf_cutout, 0.0, leaf_cutout > 0.0 && grove_wind_band(uv1));
    let sway_y = inst_sway_y(pos.y, inst.flags);
    let s_cur = veg_sway_offset(sway_y, phase_xz, leaf);
    let s_prev = veg_sway_prev_at(sway_y, phase_xz, leaf);
    // BRANCH-WIND: the same per-limb swing, now and one frame ago, or DLSS smears every generated crown.
    let tree_uv1 = vec2<f32>(uv1.x + tree_instance_hash(uv1, inst.center.xz), uv1.y);
    let b_cur = branch_sway_offset(tree_uv1);
    let b_prev = branch_sway_at(tree_uv1, velp.sway_prev.x, velp.sway_prev.y,
                                vec2<f32>(velp.sway_prev.z, velp.sway_prev.w), velp.sway_prev2.x);
    // GROVE-SEASONS: the tree's seed, as vs_gpu (phase_xz is its instance or crown centre too).
    let vseason_flags = section_materials[rec.section].flags;
    if (grove_season_kind(vseason_flags) != 0u && frame.relief.z > 0.0) {
        out.season_seed = grove_tree_seed(phase_xz);
    }
    out.season = frame.relief.zw;
    // SEASON-LEAVES: the leaf vs_gpu dropped casts no motion either.
    if (season_leaf_gone(uv1, tree_instance_hash(uv1, inst.center.xz), section_materials[rec.section].alpha_ref > 0.0) ||
        grove_piece_gone(uv1, vseason_flags, out.season_seed, frame.relief.z, frame.relief.w,
                         section_materials[rec.section].alpha_ref > 0.0)) {
        out.pos = vec4<f32>(0.0, 0.0, 0.0, 0.0);
        out.cur_clip = out.pos;
        out.prev_clip = out.pos;
        return out;
    }
    // LEAF-FLUTTER: now and one frame ago (same gate as vs_gpu).
    var l_cur = vec3<f32>(0.0);
    var l_prev = vec3<f32>(0.0);
    if (section_is_leaf(section_materials[rec.section].alpha_ref, section_materials[rec.section].flags)) {
        l_cur = leaf_flutter_offset(uv1, pos.y, phase_xz, leaf_flutter);
        l_prev = leaf_flutter_at(uv1, pos.y, phase_xz, leaf_flutter, velp.sway_prev.x, velp.sway_prev.y,
                                           vec2<f32>(velp.sway_prev.z, velp.sway_prev.w), velp.sway_prev2.x);
    }
    // BRANCH-WIND (Grove): now and one frame ago.
    let vrot = mat3x3<f32>(world[0].xyz, world[1].xyz, world[2].xyz);
    let g_cur = grove_branch_wind_with(uv1, vrot, phase_xz, branch_wind, frame.foliaged, frame.foliagee);
    let g_prev = grove_branch_wind_at(uv1, vrot, phase_xz, branch_wind, velp.sway_prev.x, velp.sway_prev.y,
                                      vec2<f32>(velp.sway_prev.z, velp.sway_prev.w), velp.sway_prev2.x);
    let cur_pos = vec4<f32>(world_pos + s_cur + b_cur + l_cur + g_cur, 1.0);
    let prev_pos = vec4<f32>(world_pos + velp.cam_delta.xyz + s_prev + b_prev + l_prev + g_prev, 1.0);
    // frame.proj/view carry the jitter; reverse_z is the shared helper.
    out.pos = reverse_z(frame.proj * frame.view * cur_pos);
    out.cur_clip = velp.cur_vp * cur_pos;
    out.prev_clip = velp.prev_vp * prev_pos;
    return out;
}

@fragment
fn fs_gpu_velocity(in: VelVsOut) -> @location(0) vec2<f32> {
    let season_fw = fwidth(in.uv);
    // Cutout alpha test, samplerless (nearest texel, top mip): a transparent leaf
    // texel must NOT stamp sway velocity onto whatever is visible through the gap.
    let sm = section_materials[in.section];
    if (sm.alpha_ref > 0.0) {
        let dims = vec2<f32>(textureDimensions(textures[sm.texture_slot], 0u));
        let tuv = fract(in.uv);
        let tc = clamp(vec2<i32>(tuv * dims), vec2<i32>(0), vec2<i32>(dims) - 1);
        let texel = textureLoad(textures[sm.texture_slot], tc, 0);
        if (texel.a < sm.alpha_ref) {
            discard;
        }
        // GROVE-SEASONS: a fallen card leaf stamps no motion (its haze survivors read as fallen here: a
        // few texels of background motion, never leaf motion over a gap)
        if (grove_season_kind(sm.flags) != 0u &&
            grove_card_texel(tuv, texel.rgb, sm.flags, in.season_seed, in.season.x, in.season.y, 0.0,
                             grove_season_cells(season_fw)) == 1u) {
            discard;
        }
    }
    let frag = vec2<i32>(in.pos.xy);
    let scene_d = textureLoad(vel_scene_depth, frag, 0);
    if (in.pos.z < scene_d * (1.0 - velp.vmisc.x)) {
        discard;
    }
    let cur_ndc = in.cur_clip.xy / max(in.cur_clip.w, 1e-6);
    if (in.prev_clip.w <= 1e-6) {
        return vec2<f32>(0.0, 0.0);
    }
    let prev_ndc = in.prev_clip.xy / in.prev_clip.w;
    let d = cur_ndc - prev_ndc;
    return vec2<f32>(d.x * 0.5, d.y * -0.5);
}
