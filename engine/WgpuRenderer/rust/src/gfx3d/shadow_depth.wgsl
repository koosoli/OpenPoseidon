// Cascade shadow depth pass, one layer per cascade. Depth-only; the alpha
// variants discard below the cutout threshold (foliage silhouettes). Skinned
// entries pose the caster from its bone palette (world pre-multiplied in);
// group(1) declarations coexist because each entry point uses only one.
// ShadowMath conventions: camera-relative positions, NDC z in [0, 1], linear
// ortho depth — forward convention (clear 1.0, LessEqual), no reversed-Z.

#import skin::{skin_pos, skin_set_block}
// Group(4) terrain heightmap + surface_y, shared with the lit mesh pass (shader3d),
// so the shadow silhouette conforms ClipLand vegetation to exactly the same ground.
#import conform::surface_y
// VEG-SWAY-SHADOW for the per-draw casters: the same whole-tree bend shader3d.wgsl vs_main gives the
// direct-path draw, so a tree's shadow moves with its crown on this path too.
#import veg_sway::{veg_sway_with, veg_sway_height}

struct PassData {
    light_vp: mat4x4<f32>,
    cam_pos: vec4<f32>, // camera world position; casters are camera-relative, so
                        // absolute world xz (for surface_y) = caster xz + cam_pos.xz
    // frame.foliaged / frame.foliagee (ShadowPassUbo sway_d/sway_e), as in gpu_driven_shadow.wgsl
    sway_d: vec4<f32>,
    sway_e: vec4<f32>,
};

struct CasterData {
    world: mat4x4<f32>,  // camera-relative
    conform0: vec4<f32>, // x = bcSurfaceY (mode 2)
    conform2: vec4<f32>, // z = mode (0 = none, 2 = per-vertex ClipLand heightmap),
                         // w = foliage kind (GCurrentFoliageKind: 0 none, 1 bush, 2 tree, 3 coherent)
};

@group(0) @binding(0) var<uniform> pass_data: PassData;
// Per-caster data as a whole-buffer read-only storage array, indexed by
// @builtin(instance_index) (fed as the draw's base_instance) — one upload per frame,
// group(1) bound once (no per-caster dynamic offset). Skinned pipelines bind the bone
// `palette` at this same group(1)/binding(0) slot instead; each entry uses only one.
@group(1) @binding(0) var<storage, read> casters: array<CasterData>;
#ifdef SKIN_PALETTE_ARRAY
// SKIN-PALETTE-ARRAY: each packed caster's palette block, parallel to `casters` (gfx3d/mod.rs shadow_skin_blocks).
@group(1) @binding(12) var<storage, read> skin_blocks: array<u32>;
#endif
@group(2) @binding(0) var tex: texture_2d<f32>;
@group(3) @binding(0) var samp: sampler;

// Baked cutout threshold: AddShadowCaster classifies casters as solid or 0.5-cutout, so
// every alpha caster uses 0.5 — it need not be per-caster and the fragment needs no
// caster data (keeping the storage array vertex-only, no flat instance varying).
override alpha_ref: f32 = 0.5;
override skin_alpha_ref: f32 = 0.5;

// Conform the camera-relative world position of a rigid caster vertex to the ground,
// mirroring vs_main's mode-2 branch (shader3d.wgsl) and Object::Animate exactly. Skinned
// casters are never terrain-conformed veg, so this is only used by the rigid entries.
fn conform_pos(c: CasterData, world_pos: vec4<f32>, conform_sel: u32) -> vec4<f32> {
    var wp = world_pos;
    if (c.conform2.z > 1.5) {
        let abs_x = wp.x + pass_data.cam_pos.x;
        let abs_z = wp.z + pass_data.cam_pos.z;
        let sy = surface_y(vec2<f32>(abs_x, abs_z));
        if (conform_sel == 1u) {
            // world.y_abs = SurfaceY + undeformedWorldY - bcSurfaceY (conform0.x); the
            // cam.y offset cancels between the two camera-relative terms.
            wp.y = sy + wp.y - c.conform0.x;
        } else if (conform_sel == 2u) {
            wp.y = sy - pass_data.cam_pos.y;
        }
    }
    return wp;
}

// The direct-path sway (shader3d.wgsl vs_main), after conform for the same reason: conform reads the
// terrain at the vertex's own xz. Phase from the ABSOLUTE object origin, model height from the
// undeformed vertex; leaf flutter only on the cutout casters, the coherent mode (kind 3) on all.
// The per-draw colour path has no BRANCH-WIND (no uv1 in its vertex layout), so neither has this.
fn sway_pos(c: CasterData, world_pos: vec4<f32>, model_y: f32, cutout: bool) -> vec4<f32> {
    let kind = c.conform2.w;
    if (kind < 0.5 || pass_data.sway_d.x <= 0.0) {
        return world_pos;
    }
    let phase_xz = c.world[3].xz + pass_data.cam_pos.xz;
    let leaf = select(select(0.0, 1.0, cutout), -1.0, kind > 2.5);
    let sway = veg_sway_with(veg_sway_height(model_y, kind < 1.5), phase_xz, leaf, pass_data.sway_d, pass_data.sway_e);
    return vec4<f32>(world_pos.xyz + sway, world_pos.w);
}

@vertex
fn vs_solid(
    @builtin(instance_index) instance: u32,
    @location(0) pos: vec3<f32>,
    @location(5) conform_sel: u32,
) -> @builtin(position) vec4<f32> {
    let c = casters[instance];
    let world_pos = sway_pos(c, conform_pos(c, c.world * vec4<f32>(pos, 1.0), conform_sel), pos.y, false);
    return pass_data.light_vp * world_pos;
}

struct VsAlphaOut {
    @builtin(position) clip: vec4<f32>,
    @location(0) uv: vec2<f32>,
};

@vertex
fn vs_alpha(
    @builtin(instance_index) instance: u32,
    @location(0) pos: vec3<f32>,
    @location(1) norm: vec3<f32>,
    @location(2) uv: vec2<f32>,
    @location(5) conform_sel: u32,
) -> VsAlphaOut {
    var out: VsAlphaOut;
    let c = casters[instance];
    let world_pos = sway_pos(c, conform_pos(c, c.world * vec4<f32>(pos, 1.0), conform_sel), pos.y, true);
    out.clip = pass_data.light_vp * world_pos;
    out.uv = uv;
    return out;
}

@fragment
fn fs_alpha(in: VsAlphaOut) {
    if (textureSample(tex, samp, in.uv).a < alpha_ref) {
        discard;
    }
}

@vertex
fn vs_skin_solid(
    @builtin(instance_index) instance: u32,
    @location(0) pos: vec3<f32>,
    @location(3) bones: vec4<u32>,
    @location(4) weights: vec4<f32>,
) -> @builtin(position) vec4<f32> {
#ifdef SKIN_PALETTE_ARRAY
    skin_set_block(skin_blocks[instance]);
#endif
    return pass_data.light_vp * skin_pos(pos, bones, weights);
}

@vertex
fn vs_skin_alpha(
    @builtin(instance_index) instance: u32,
    @location(0) pos: vec3<f32>,
    @location(1) norm: vec3<f32>,
    @location(2) uv: vec2<f32>,
    @location(3) bones: vec4<u32>,
    @location(4) weights: vec4<f32>,
) -> VsAlphaOut {
#ifdef SKIN_PALETTE_ARRAY
    skin_set_block(skin_blocks[instance]);
#endif
    var out: VsAlphaOut;
    out.clip = pass_data.light_vp * skin_pos(pos, bones, weights);
    out.uv = uv;
    return out;
}

@fragment
fn fs_skin_alpha(in: VsAlphaOut) {
    if (textureSample(tex, samp, in.uv).a < skin_alpha_ref) {
        discard;
    }
}
