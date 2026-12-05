#define_import_path skin

// Linear-blend GPU skinning shared by the lit mesh pipeline (shader3d) and the
// shadow depth pass. Both bind the bone palette at group(1)/binding(0), so the
// binding lives here once. 128 = the engine's own bone-palette cap
// (MATRIX_4_ARRAY(matrix, 128)); the palette has the per-object world
// pre-multiplied in (palette[i] = world * bone[i]).
struct Palette {
    m: array<mat4x4<f32>, 128>,
};

#ifdef SKIN_PALETTE_ARRAY
// SKIN-PALETTE-ARRAY (gfx3d/mod.rs skin_palette_array, WGR_SKIN_PALETTE_ARRAY=0 = the uniform block): every block of
// the palette buffer as one storage array, block k at k * 128. The vertex entry names its instance's block with
// skin_set_block (from the per-instance object / caster record), so draws of one mesh section with different
// palettes can share one instanced draw. Same matrices, same arithmetic as the uniform path.
@group(1) @binding(0) var<storage, read> palette_all: array<mat4x4<f32>>;
var<private> skin_base: u32 = 0u;
fn skin_set_block(block: u32) {
    skin_base = block * 128u;
}
fn skin_m(i: u32) -> mat4x4<f32> {
    return palette_all[skin_base + i];
}
#else
@group(1) @binding(0) var<uniform> palette: Palette;
fn skin_set_block(block: u32) {}
fn skin_m(i: u32) -> mat4x4<f32> {
    return palette.m[i];
}
#endif

// Up to 4 bone indices + normalised weights. Vertices with no skin weight carry
// a single weight of 1.0 on a reserved bone whose palette entry is just `world`,
// so no zero-weight fallback is needed.
fn skin_pos(pos: vec3<f32>, bones: vec4<u32>, weights: vec4<f32>) -> vec4<f32> {
    let p = vec4<f32>(pos, 1.0);
    return weights.x * (skin_m(bones.x) * p)
         + weights.y * (skin_m(bones.y) * p)
         + weights.z * (skin_m(bones.z) * p)
         + weights.w * (skin_m(bones.w) * p);
}

fn skin_normal(norm: vec3<f32>, bones: vec4<u32>, weights: vec4<f32>) -> vec3<f32> {
    let n = vec4<f32>(norm, 0.0);
    return weights.x * (skin_m(bones.x) * n).xyz
         + weights.y * (skin_m(bones.y) * n).xyz
         + weights.z * (skin_m(bones.z) * n).xyz
         + weights.w * (skin_m(bones.w) * n).xyz;
}
