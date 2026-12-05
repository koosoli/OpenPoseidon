// FAR-FOREST-SI march bounds (WGR_SI_MARCH_BOUNDS): where each baked frame has anything at each mip level.
// SmartImposter-WebGPU (SamG-Coder, MIT, @a7097fd) tm_march.rs `frame_bounds`, done on the GPU from the baked
// depth + coverage atlas instead of on the CPU from the file. One workgroup per (frame, level); the result is a
// Rgba16Float texture, two texels per frame (column 2 x (frame_y x frames + frame_x)), one row per level:
//   texel 0 = (u min, v min, u max, v max) in whole texels of that level, relative to the frame (-1 .. res),
//   texel 1 = (height min, height max) as 0..255 levels of the BC5 height, w = 1 when the frame has anything.
// Integers only (exact in half floats): the reader (gpu_driven.wgsl si_frame_box) adds the margins, so what
// the table says is exactly what was decoded here and the safety margin sits in one place.

struct Params {
    frames: u32,
    res_x: u32,
    res_y: u32,
    mips: u32,
};
@group(0) @binding(0) var<uniform> p: Params;
@group(0) @binding(1) var dc: texture_2d<f32>; // BC5: x = height * 0.5 + 0.5, y = coverage
@group(0) @binding(2) var out_b: texture_storage_2d<rgba16float, write>;

// 0..3 = min x, min y, max x, max y (each +1 so that the ring texel -1 is representable), 4..5 = height min, max
var<workgroup> acc: array<atomic<u32>, 6>;

// A texel counts when a read could find coverage over the march's 0.02 there: the filter blends four texels
// and cannot exceed the largest, so a texel under 0.01 (half the test's threshold, for the decoder's rounding)
// cannot make a read solid.
const COVER_MIN: f32 = 0.01;

@compute @workgroup_size(64)
fn cs_bounds(@builtin(workgroup_id) wg: vec3<u32>, @builtin(local_invocation_index) li: u32) {
    let level = i32(wg.z);
    let fi = i32(wg.x % p.frames);
    let fj = i32(wg.x / p.frames);
    let rx = i32(p.res_x >> u32(level));
    let ry = i32(p.res_y >> u32(level));
    let x0 = fi * rx;
    let y0 = fj * ry;
    let size = vec2<i32>(textureDimensions(dc, level));
    if (li == 0u) {
        atomicStore(&acc[0], 0xFFFFFFFFu);
        atomicStore(&acc[1], 0xFFFFFFFFu);
        atomicStore(&acc[2], 0u);
        atomicStore(&acc[3], 0u);
        atomicStore(&acc[4], 255u);
        atomicStore(&acc[5], 0u);
    }
    workgroupBarrier();
    // the frame and the ring of texels round it that its edge reads touch
    let xa = max(x0 - 1, 0);
    let xb = min(x0 + rx + 1, size.x);
    let ya = max(y0 - 1, 0);
    let yb = min(y0 + ry + 1, size.y);
    let w = xb - xa;
    let n = u32(max(w, 0) * max(yb - ya, 0));
    for (var i = li; i < n; i += 64u) {
        let x = xa + i32(i) % w;
        let y = ya + i32(i) / w;
        if (textureLoad(dc, vec2<i32>(x, y), level).y > COVER_MIN) {
            atomicMin(&acc[0], u32(x - x0 + 1));
            atomicMin(&acc[1], u32(y - y0 + 1));
            atomicMax(&acc[2], u32(x - x0 + 1));
            atomicMax(&acc[3], u32(y - y0 + 1));
            // a filtered read that finds coverage blends four texels that all lie in the 3 x 3 round a covered
            // one, so its height lies within the heights of that neighbourhood (clamped like the sampler)
            for (var dy = -1; dy <= 1; dy++) {
                for (var dx = -1; dx <= 1; dx++) {
                    let q = clamp(vec2<i32>(x + dx, y + dy), vec2<i32>(0), size - vec2<i32>(1));
                    let hq = u32(textureLoad(dc, q, level).x * 255.0 + 0.5);
                    atomicMin(&acc[4], hq);
                    atomicMax(&acc[5], hq);
                }
            }
        }
    }
    workgroupBarrier();
    if (li == 0u) {
        let any = atomicLoad(&acc[0]) != 0xFFFFFFFFu;
        let at = vec2<i32>(2 * i32(wg.x), level);
        if (any) {
            textureStore(out_b, at, vec4<f32>(
                f32(atomicLoad(&acc[0])) - 1.0, f32(atomicLoad(&acc[1])) - 1.0,
                f32(atomicLoad(&acc[2])) - 1.0, f32(atomicLoad(&acc[3])) - 1.0));
            textureStore(out_b, at + vec2<i32>(1, 0),
                vec4<f32>(f32(atomicLoad(&acc[4])), f32(atomicLoad(&acc[5])), 0.0, 1.0));
        } else {
            textureStore(out_b, at, vec4<f32>(0.0));
            textureStore(out_b, at + vec2<i32>(1, 0), vec4<f32>(0.0));
        }
    }
}
