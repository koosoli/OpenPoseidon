// FAR-FOREST-SI impostor bake, step 4 (see si_bake.wgsl): SmartImposter's mip.comp.

#import si_impostor::{si_oct_encode, si_oct_decode}

// ---------------------------------------------------------------- mips (mip.comp)
@group(0) @binding(0) var src_a: texture_2d<f32>;
@group(0) @binding(1) var src_b: texture_2d<f32>;
@group(0) @binding(2) var src_c: texture_2d<f32>;
@group(0) @binding(3) var dst_a: texture_storage_2d<rgba8unorm, write>;
@group(0) @binding(4) var dst_b: texture_storage_2d<rgba16float, write>;
@group(0) @binding(5) var dst_c: texture_storage_2d<rgba8unorm, write>;

// Coverage-weighted downsample: empty texels do not drag depth, normals, albedo or visibility of
// covered texels towards zero; coverage itself is averaged.
@compute @workgroup_size(8, 8)
fn cs_mip(@builtin(global_invocation_id) gid: vec3<u32>) {
    let p = vec2<i32>(gid.xy);
    if (any(vec2<u32>(p) >= textureDimensions(dst_a))) {
        return;
    }
    var a_s = vec4<f32>(0.0);
    var c_s4 = vec4<f32>(0.0);
    var n_s = vec3<f32>(0.0);
    var h_s = 0.0;
    var c_s = 0.0;
    for (var i = 0; i < 4; i++) {
        let q = p * 2 + vec2<i32>(i & 1, i >> 1u);
        let a = textureLoad(src_a, q, 0);
        let b = textureLoad(src_b, q, 0);
        let c = textureLoad(src_c, q, 0);
        let w = b.w;
        c_s += w;
        a_s += a * w;
        c_s4 += c * w;
        n_s += si_oct_decode(b.xy) * w;
        h_s += b.z * w;
    }
    if (c_s < 1e-4) {
        textureStore(dst_a, p, vec4<f32>(0.0, 0.0, 0.0, 1.0));
        textureStore(dst_b, p, vec4<f32>(0.0, 0.0, -1.0, 0.0));
        textureStore(dst_c, p, vec4<f32>(1.0, 0.5, 0.5, 0.5));
        return;
    }
    textureStore(dst_a, p, a_s / c_s);
    textureStore(dst_b, p, vec4<f32>(si_oct_encode(normalize(n_s)), h_s / c_s, c_s * 0.25));
    // y = length of the averaged normal: averaging the children's normals shortens it further by
    // their coherence |sum w n| / sum w
    var vis = c_s4 / c_s;
    vis.y *= clamp(length(n_s) / c_s, 0.0, 1.0);
    textureStore(dst_c, p, vis);
}
