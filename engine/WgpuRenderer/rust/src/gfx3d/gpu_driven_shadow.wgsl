// GPU-driven cascade shadow depth pass (docs/gpu-culling-and-depth-plan.md §6, multi-view).
// The retained scene casts into a cascade's depth map straight from the cull compute's output:
// multi_draw_indexed_indirect over that cascade's out_args, one sub-draw per surviving
// (section, instance), first_instance = the record slot. The VS recovers the instance transform
// (absolute world -> camera-relative in-shader, then light_vp) and conforms terrain vegetation
// per vertex exactly like the colour path's vs_gpu, so the shadow silhouette matches the object.
// Depth-only, forward-Z (light_vp already yields NDC z in [0,1]; no reversed-Z). One pipeline
// serves both opaque variants: cutout foliage discards below the per-section alpha_ref, solids
// (alpha_ref = 0) never do.

// Group(4) terrain heightmap + surface_y/surface_grad, shared with shader3d / shadow_depth /
// gpu_driven, so the GPU shadow silhouette conforms ClipLand vegetation to the same ground.
// naga 30 / wgpu 30: binding_array needs its enable extension (before any #import or declaration).
enable wgpu_binding_array;

#import conform::{surface_y}
#import veg_sway::{veg_sway_with, veg_sway_height, branch_sway_with, tree_instance_hash, season_leaf_gone, leaf_flutter_with, grove_branch_wind_with, grove_wind_band}
#import gbuffer::{mip_alpha_boost}
#import veg_sway::{grove_season_kind, grove_tree_seed, grove_piece_gone, grove_card_texel, grove_season_cells, grove_season_mix}
// LEAF-FLUTTER: the same strength as vs_gpu (cull.rs leaf_flutter()), so a leaf's shadow flutters with it.
override leaf_flutter: f32 = 1.0;
// BRANCH-WIND: the same strength as vs_gpu (cull.rs branch_wind()), so a branch's shadow swings with it.
override branch_wind: f32 = 1.0;
// WGR_SHADOW_MIP_ALPHA (SmartImposter-WebGPU RESULTS-near exp. 21, MIT: a fixed alpha cutoff thins the far
// forest, 2.1 levels of tone; a coverage-preserving threshold 0.2-0.4): the colour pass lifts a cutout's alpha
// with the mip level (gbuffer.wgsl mip_alpha_boost, cutout_mip_alpha), the shadow pass did not, so a far crown
// cast a thinner shadow than it covers. The same lift, at the shadow map's own footprint. 0 = off (the old test).
override shadow_mip_alpha: f32 = 0.0;

// group(0): this cascade's light view-projection + the camera world position the casters are
// relative to (absolute world xz for surface_y = camera-relative xz + cam_pos.xz). Matches
// ShadowPassUbo (mod.rs), bound with a per-cascade dynamic offset.
struct PassData {
    light_vp: mat4x4<f32>,
    // w: SEASON-LEAVES leaf loss (frame.relief.z for the cascades; 0 = the summer crown)
    cam_pos: vec4<f32>,
    // VEG-SWAY-SHADOW: frame.foliaged / frame.foliagee (ShadowPassUbo), so the casters sway exactly
    // as vs_gpu sways the trees they belong to.
    sway_d: vec4<f32>,
    sway_e: vec4<f32>,
};

// Mirrors gpu_driven.wgsl's instance flags.
const INST_CANOPY_BUSH: u32 = 1u;
const INST_CANOPY_TREE: u32 = 2u;
const INST_CANOPY_FOREST: u32 = 4u;
const INST_COHERENT_TREE_WIND: u32 = 8u;

// GROVE-SINGLES: a grounded bush (WGR_INSTANCE_BUSH_GROUNDED: model origin at the foot, not OFP's centred box)
// takes the bush sway from 1 m lower, so its foot stays planted (veg_sway_height's VEG_BUSH_FOOT).
const INST_BUSH_GROUNDED: u32 = 1024u;
fn inst_sway_y(model_y: f32, flags: u32) -> f32 {
    return veg_sway_height(model_y - select(0.0, 1.0, (flags & INST_BUSH_GROUNDED) != 0u),
                           (flags & INST_CANOPY_BUSH) != 0u);
}

// Mirrors InstanceGpu / RecordGpu / SectionMaterialGpu (cull.rs) — identical to gpu_driven.wgsl.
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
    instance: u32,
    section: u32,
};
struct SectionMaterial {
    emissive: vec4<f32>,
    ambient: vec4<f32>,
    diffuse: vec4<f32>,
    specular: vec4<f32>,
    texture_slot: u32,
    sampler_idx: u32,
    alpha_ref: f32,
    // The shadow pass needs only the cutout alpha, but the layout must match
    // SectionMaterialGpu exactly or every field after this one reads the wrong bytes.
    specular_slot: u32,
    normal_slot: u32,
    // Multi's blend mask (0 = not layered) and its three further layer colours.
    mask_slot: u32,
    layer_slot: array<u32, 3>,
    // Explicit, because WGSL would insert this padding itself to 16-align layer_uv while
    // Rust would not, and the silent 12-byte disagreement corrupts every later field.
    // Per-section flags (DZ-003 reflective bit). Named, not padding, so this mirror of
    // SectionMaterialGpu keeps matching gpu_driven.wgsl field for field; the shadow pass
    // has no use for it.
    flags: u32,
    // MAT-048: the further layers' own normal maps. The shadow pass never shades, so it has
    // no use for them either -- they are here so this mirror stays field-for-field.
    layer_normal_slot: array<u32, 3>,
    _pad_layer0: u32,
    _pad_layer1: u32,
    _pad_layer2: u32,
    // Per layer, layer 0 at index 0: (scale_u, scale_v, offset_u, offset_v).
    layer_uv: array<vec4<f32>, 4>,
    // RFG-072: per layer, layer 0 at index 0: the LINEAR colour multiplier on the layer's
    // tile (Enfusion `Color_N`); identity for every other material.
    layer_colour: array<vec4<f32>, 4>,
    // NormalPower + pads: the shadow pass never shades, present only so this mirror
    // stays field-for-field with SectionMaterialGpu (272 bytes, 16 stride).
    normal_power: f32,
    // RFG-181: Enfusion NormalsToCamera (bit 15 on, 0-14 distance dm, 16-31 height dm i16).
    far_normals: u32,
    _pad_np1: u32,
    _pad_np2: u32,
    // Crown AO lanes: the shadow pass never shades, present only so this mirror
    // stays field-for-field with SectionMaterialGpu (304 bytes, 16 stride).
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

@group(0) @binding(0) var<uniform> pass_data: PassData;
@group(1) @binding(0) var<storage, read> instances: array<Instance>;
@group(1) @binding(1) var<storage, read> records: array<Record>;
@group(1) @binding(2) var<storage, read> section_materials: array<SectionMaterial>;
// Per-tree crown centres of merged forest patches (gpu_driven.wgsl): each tree's own sway phase.
@group(1) @binding(3) var<storage, read> crown_centres: array<vec4<f32>>;
@group(2) @binding(0) var textures: binding_array<texture_2d<f32>>;
@group(3) @binding(0) var samplers: binding_array<sampler, 8>;

// GROVE-BAKED-VIS (gpu_driven.wgsl grove_bv_decode): a baked Grove twig card (WGR_MODEL_SECTION_GROVE_TWIG = 4096)
// carries its crown visibility in its UV's integer part; the depth, RSM and voxel passes sample the plain UV.
fn grove_bv_uv(uv: vec2<f32>, flags: u32) -> vec2<f32> {
    if (uv.x > 2.5 && (flags & 4096u) != 0u) {
        return uv - 2.0 * floor((uv - vec2<f32>(0.5)) * 0.5) - vec2<f32>(1.0);
    }
    return uv;
}

struct VsOut {
    @builtin(position) clip: vec4<f32>,
    @location(0) uv: vec2<f32>,
    @location(1) @interpolate(flat) section: u32,
    // GROVE-SEASONS: the tree's season seed (vs_gpu's), for the card leaf test; 0 off a season section.
    @location(2) @interpolate(flat) season_seed: u32,
    // GROVE-SEASONS: (loss, turn sign) for fs_gpu_shadow -- pass_data is visible to the vertex stage only.
    @location(3) @interpolate(flat) season: vec2<f32>,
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

@vertex
fn vs_gpu_shadow(
    @builtin(instance_index) rec_slot: u32,
    @location(0) pos_in: vec3<f32>,
    @location(2) uv: vec2<f32>,
    @location(5) conform_sel: u32, // per-vertex conform selector (mode 2): 0 rigid / 1 keep / 2 on
    @location(7) uv1: vec2<f32>,   // second UV set: BRANCH-WIND on generated trees
) -> VsOut {
    let rec = records[rec_slot];
    let inst = instances[rec.instance];
    let pos = tree_cut_pos(pos_in, inst.flags, inst.conform0.x, inst.conform1.y, inst.conform1.z);
    let world = inst.world;
    // Absolute -> camera-relative (light_vp is relative to pass_data.cam_pos). Conform runs in
    // the same camera-relative space + absolute world xz, mirroring gpu_driven::vs_gpu exactly,
    // so the depth silhouette matches the shaded object. Normals are irrelevant for depth.
    let world_pos_abs = world * vec4<f32>(pos, 1.0);
    var world_pos = world_pos_abs.xyz - pass_data.cam_pos.xyz;
    let mode = inst.conform2.z;
    if (mode > 1.5) {
        // Mode 2: individual ClipLand vegetation, conformed per vertex to SurfaceY.
        let sy = surface_y(world_pos_abs.xz);
        if (conform_sel == 1u) {
            world_pos.y = sy + world_pos.y - inst.conform0.x;
        } else if (conform_sel == 2u) {
            world_pos.y = sy - pass_data.cam_pos.y;
        }
    } else if (mode > 0.5) {
        // Mode 1: ForestPlain bilinear plane fit (ObjectClasses.cpp ComputeConformPlane).
        let s = inst.conform0.x;
        let xIn = world_pos_abs.x * s + inst.conform0.y;
        let zIn = world_pos_abs.z * s + inst.conform0.z;
        let y00 = inst.conform1.x; let y10 = inst.conform1.y;
        let d1000 = inst.conform1.z; let d0100 = inst.conform1.w;
        let d1011 = inst.conform2.x; let d0111 = inst.conform2.y;
        let triA = xIn <= 1.0 - zIn;
        let py = select(y10 + d0111 - d1011 * xIn - zIn * d0111,
                        y00 + d1000 * zIn + d0100 * xIn, triA);
        world_pos.y = py - pass_data.cam_pos.y + pos.y + inst.conform0.w;
    }
    // VEG-SWAY-SHADOW: the same sway as vs_gpu (after conform, same gates, same phase), so the
    // shadow on the ground moves with the crown that casts it.
    let canopy = inst.flags & (INST_CANOPY_BUSH | INST_CANOPY_TREE | INST_CANOPY_FOREST);
    if (canopy != 0u && pass_data.sway_d.x > 0.0) {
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
        let tree_h = tree_instance_hash(uv1, inst.center.xz);
        world_pos = world_pos + veg_sway_with(inst_sway_y(pos.y, inst.flags),
                                              phase_xz, leaf, pass_data.sway_d, pass_data.sway_e);
        world_pos = world_pos + branch_sway_with(vec2<f32>(uv1.x + tree_h, uv1.y), pass_data.sway_d, pass_data.sway_e);
        // LEAF-FLUTTER (vs_gpu): Grove near leaf pieces carrying the band; the same gate as vs_gpu
        // (alpha cutout, or WGR_MODEL_SECTION_GROVE_LEAF = 16777216).
        if (section_materials[rec.section].alpha_ref > 0.0 || (section_materials[rec.section].flags & 16777216u) != 0u) {
            world_pos = world_pos + leaf_flutter_with(uv1, pos.y, phase_xz, leaf_flutter, pass_data.sway_d, pass_data.sway_e);
        }
        world_pos = world_pos + grove_branch_wind_with(uv1, mat3x3<f32>(world[0].xyz, world[1].xyz, world[2].xyz),
                                                       phase_xz, branch_wind, pass_data.sway_d, pass_data.sway_e);
    }
    var out: VsOut;
    out.clip = pass_data.light_vp * vec4<f32>(world_pos, 1.0);
    // SEASON-LEAVES: the leaf vs_gpu dropped casts no shadow (outside the sway gate, as there).
    if (canopy != 0u && season_leaf_gone(uv1, tree_instance_hash(uv1, inst.center.xz),
                                         section_materials[rec.section].alpha_ref > 0.0, abs(pass_data.cam_pos.w))) {
        out.clip = vec4<f32>(0.0);
    }
    // GROVE-SEASONS: the fallen leaf pieces cast no shadow; the card leaves are tested in fs_gpu_shadow.
    let season_flags = section_materials[rec.section].flags;
    if (grove_season_kind(season_flags) != 0u && pass_data.cam_pos.w != 0.0) {
        var sxz = inst.center.xz;
        if ((inst.flags & INST_CANOPY_FOREST) != 0u) {
            sxz = (world * vec4<f32>(crown_centres[conform_sel].xyz, 1.0)).xz;
        }
        out.season_seed = select(grove_season_mix(rec.instance) & 0xffffu, grove_tree_seed(sxz), canopy != 0u);
        out.season = vec2<f32>(abs(pass_data.cam_pos.w), select(0.0, -1.0, pass_data.cam_pos.w < 0.0));
        if (grove_piece_gone(uv1, season_flags, out.season_seed, abs(pass_data.cam_pos.w), select(0.0, -1.0, pass_data.cam_pos.w < 0.0),
                             section_materials[rec.section].alpha_ref > 0.0)) {
            out.clip = vec4<f32>(0.0);
        }
    }
    out.uv = grove_bv_uv(uv, section_materials[rec.section].flags);
    out.section = rec.section;
    return out;
}

@fragment
fn fs_gpu_shadow(in: VsOut) {
    let season_fw = fwidth(in.uv);
    // Cutout foliage: discard below the per-section threshold (solids carry alpha_ref = 0 and
    // never sample/discard). The section id is flat across the primitive, so the bindless index
    // is uniform for the quad.
    let sm = section_materials[in.section];
    if (sm.alpha_ref > 0.0) {
        let texel = textureSample(textures[sm.texture_slot], samplers[sm.sampler_idx], in.uv);
        let dims0 = vec2<f32>(textureDimensions(textures[sm.texture_slot]));
        if (mip_alpha_boost(texel.a, in.uv, dims0, shadow_mip_alpha) < sm.alpha_ref) {
            discard;
        }
        // GROVE-SEASONS: a fallen card leaf casts no shadow (the twig haze a middle share: the sun's view
        // has no camera distance)
        if (grove_season_kind(sm.flags) != 0u &&
            grove_card_texel(in.uv, texel.rgb, sm.flags, in.season_seed, in.season.x, in.season.y, 0.12,
                             grove_season_cells(season_fw)) == 1u) {
            discard;
        }
    }
}

// REN-GI-002: the SUN PROXY (a reflective shadow map). Same records, same conform, same alpha
// test as the depth pass above; additionally writes the surface's albedo (texture x material
// diffuse) and its world normal, so the probe integrator can gather the first sun bounce with
// colour from every sunlit surface the sun sees -- walls and trees included, which the
// top-down dome maps never could.
struct RsmVsOut {
    @builtin(position) clip: vec4<f32>,
    @location(0) uv: vec2<f32>,
    @location(1) @interpolate(flat) section: u32,
    @location(2) normal: vec3<f32>,
};

struct RsmOut {
    @location(0) albedo: vec4<f32>,
    @location(1) normal: vec4<f32>,
};

@vertex
fn vs_gpu_rsm(
    @builtin(instance_index) rec_slot: u32,
    @location(0) pos_in: vec3<f32>,
    @location(1) nrm: vec3<f32>,
    @location(2) uv: vec2<f32>,
    @location(5) conform_sel: u32,
) -> RsmVsOut {
    let rec = records[rec_slot];
    let inst = instances[rec.instance];
    let pos = tree_cut_pos(pos_in, inst.flags, inst.conform0.x, inst.conform1.y, inst.conform1.z);
    let world = inst.world;
    let world_pos_abs = world * vec4<f32>(pos, 1.0);
    var world_pos = world_pos_abs.xyz - pass_data.cam_pos.xyz;
    let mode = inst.conform2.z;
    if (mode > 1.5) {
        let sy = surface_y(world_pos_abs.xz);
        if (conform_sel == 1u) {
            world_pos.y = sy + world_pos.y - inst.conform0.x;
        } else if (conform_sel == 2u) {
            world_pos.y = sy - pass_data.cam_pos.y;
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
        world_pos.y = py - pass_data.cam_pos.y + pos.y + inst.conform0.w;
    }
    var out: RsmVsOut;
    out.clip = pass_data.light_vp * vec4<f32>(world_pos, 1.0);
    out.uv = grove_bv_uv(uv, section_materials[rec.section].flags);
    out.section = rec.section;
    out.normal = normalize((world * vec4<f32>(nrm, 0.0)).xyz);
    return out;
}

@fragment
fn fs_gpu_rsm(in: RsmVsOut, @builtin(front_facing) front: bool) -> RsmOut {
    let sm = section_materials[in.section];
    let tex = textureSample(textures[sm.texture_slot], samplers[sm.sampler_idx], in.uv);
    if (sm.alpha_ref > 0.0 && tex.a < sm.alpha_ref) {
        discard;
    }
    var n = normalize(in.normal);
    if (!front) {
        n = -n;
    }
    var out: RsmOut;
    out.albedo = vec4<f32>(tex.rgb * sm.diffuse.rgb, 1.0);
    out.normal = vec4<f32>(n * 0.5 + 0.5, 1.0);
    return out;
}

// REN-GI-011 (gi_voxel.rs): the VOXEL SCENE. Same records, conform and alpha test again, drawn
// along each axis in turn over the voxel grid with no depth test; every fragment adds its albedo
// and a coverage count to the voxel holding it. The voxel comes from the fragment's world
// position, not its pixel, so the three projections land in the same grid. Group 0 is the voxel
// pass's own: this projection's PassData (dynamic offset), the accumulation, the grid placement.
struct VoxRaster {
    origin: vec4<f32>, // xyz = absolute world of voxel (0,0,0)'s corner, w = voxel size
    dims: vec4<f32>,   // xyz = voxel counts
};
@group(0) @binding(1) var<storage, read_write> vox_accum: array<atomic<u32>>;
@group(0) @binding(2) var<uniform> vox_raster: VoxRaster;

struct VoxVsOut {
    @builtin(position) clip: vec4<f32>,
    @location(0) uv: vec2<f32>,
    @location(1) @interpolate(flat) section: u32,
    @location(2) world_rel: vec3<f32>,
};

@vertex
fn vs_gpu_voxel(
    @builtin(instance_index) rec_slot: u32,
    @location(0) pos_in: vec3<f32>,
    @location(2) uv: vec2<f32>,
    @location(5) conform_sel: u32,
) -> VoxVsOut {
    let rec = records[rec_slot];
    let inst = instances[rec.instance];
    let pos = tree_cut_pos(pos_in, inst.flags, inst.conform0.x, inst.conform1.y, inst.conform1.z);
    let world = inst.world;
    let world_pos_abs = world * vec4<f32>(pos, 1.0);
    var world_pos = world_pos_abs.xyz - pass_data.cam_pos.xyz;
    let mode = inst.conform2.z;
    if (mode > 1.5) {
        let sy = surface_y(world_pos_abs.xz);
        if (conform_sel == 1u) {
            world_pos.y = sy + world_pos.y - inst.conform0.x;
        } else if (conform_sel == 2u) {
            world_pos.y = sy - pass_data.cam_pos.y;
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
        world_pos.y = py - pass_data.cam_pos.y + pos.y + inst.conform0.w;
    }
    var out: VoxVsOut;
    out.clip = pass_data.light_vp * vec4<f32>(world_pos, 1.0);
    out.uv = grove_bv_uv(uv, section_materials[rec.section].flags);
    out.section = rec.section;
    out.world_rel = world_pos;
    return out;
}

@fragment
fn fs_gpu_voxel(in: VoxVsOut) {
    let sm = section_materials[in.section];
    let tex = textureSample(textures[sm.texture_slot], samplers[sm.sampler_idx], in.uv);
    if (sm.alpha_ref > 0.0 && tex.a < sm.alpha_ref) {
        discard;
    }
    let c = (in.world_rel + pass_data.cam_pos.xyz - vox_raster.origin.xyz) / vox_raster.origin.w;
    let dims = vec3<i32>(vox_raster.dims.xyz);
    let v = vec3<i32>(floor(c));
    if (any(v < vec3<i32>(0)) || any(v >= dims)) {
        return;
    }
    // GI-LOCAL (WGR_GI_LOCAL_LIGHTS=1): dims.w = 1 makes a voxel 8 words, the last four the
    // emissive of recognised light fixtures (gpu_driven.wgsl's SECTION_NIGHT_EMITTER, capped at
    // 0.5 peak as there, and SECTION_SHINING_GLOW's x12 lamp glass), x64 fixed point. The day
    // fade is the lighting pass's: this raster only re-runs on the sun proxy's budget.
    let local_on = vox_raster.dims.w > 0.5;
    let idx = u32(v.x + dims.x * (v.y + dims.y * v.z)) * select(4u, 8u, local_on);
    let q = vec3<u32>(clamp(tex.rgb * sm.diffuse.rgb, vec3<f32>(0.0), vec3<f32>(1.0)) * 255.0 + vec3<f32>(0.5));
    atomicAdd(&vox_accum[idx], q.x);
    atomicAdd(&vox_accum[idx + 1u], q.y);
    atomicAdd(&vox_accum[idx + 2u], q.z);
    atomicAdd(&vox_accum[idx + 3u], select(1u, 65536u, sm.alpha_ref > 0.0));
    if (local_on && (sm.flags & (2u | 65536u)) != 0u) {
        let peak = max(sm.emissive.r, max(sm.emissive.g, sm.emissive.b));
        var e = sm.emissive.rgb * min(1.0, 0.5 / max(peak, 1e-4));
        if ((sm.flags & 65536u) != 0u) {
            e = sm.emissive.rgb * 12.0;
        }
        let qe = vec3<u32>(clamp(e, vec3<f32>(0.0), vec3<f32>(16.0)) * 64.0 + vec3<f32>(0.5));
        atomicAdd(&vox_accum[idx + 4u], qe.x);
        atomicAdd(&vox_accum[idx + 5u], qe.y);
        atomicAdd(&vox_accum[idx + 6u], qe.z);
    }
}
