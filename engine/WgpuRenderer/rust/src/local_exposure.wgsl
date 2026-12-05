// LOCAL-EXPOSURE (visual-gap audit item 7): the bilateral grid the tonemap slices.
//
// A bilateral grid (Chen, Paris & Durand, SIGGRAPH 2007, "Real-time edge-aware image processing
// with the bilateral grid"; the structure UE5's local exposure is built on) of the EXPOSED log2
// luminance relative to mid grey. 64 x 36 spatial cells, each with 32 bins over -8..+8 stops.
// Every bin stores (sum of log2 lum, weight); after the 3x3x3 blur the tonemap reads it trilinearly
// at (uv, the pixel's own log lum) and divides, which gives a smooth "base" luminance that does not
// leak across an edge of more than about a stop -- the reason a bright sky does not throw a halo
// onto the dark tree line in front of it.
//
// Exposure fusion (Mertens et al. 2007; Wronski 2022) was the other candidate. It needs a Laplacian
// pyramid of three or more exposures (~10 passes at full and half resolution), which is several
// times this cost, and its halos are controlled only by pyramid depth. The grid is two tiny passes.

struct Tone {
    exposure: f32,
    mode: f32,
    encode: f32,
    temperature: f32,
};

const GRID_X: u32 = 64u;
const GRID_Y: u32 = 36u;
const BINS: u32 = 32u;
const LE_MIN: f32 = -8.0;
const LE_MAX: f32 = 8.0;
// fixed-point scale for the workgroup log-luminance sums
const FIX: f32 = 256.0;

@group(0) @binding(0) var hdr_tex: texture_2d<f32>;
@group(0) @binding(1) var exposure_tex: texture_2d<f32>;
@group(0) @binding(2) var<uniform> tone: Tone;
@group(0) @binding(3) var grid_out: texture_storage_3d<rgba16float, write>;

var<workgroup> bin_sum: array<atomic<i32>, 32>;
var<workgroup> bin_w: array<atomic<u32>, 32>;

// One workgroup per spatial cell; its 64 threads stride over the cell's pixels (every pixel up to
// ~2x2 samples per thread at 720p, a 2-pixel stride above 1440p so 4K costs the same as 1080p).
@compute @workgroup_size(8, 8, 1)
fn cs_build(@builtin(workgroup_id) wg: vec3<u32>, @builtin(local_invocation_id) lid: vec3<u32>,
            @builtin(local_invocation_index) li: u32) {
    if (li < BINS) {
        atomicStore(&bin_sum[li], 0);
        atomicStore(&bin_w[li], 0u);
    }
    workgroupBarrier();
    let dims = vec2<u32>(textureDimensions(hdr_tex));
    let x0 = wg.x * dims.x / GRID_X;
    let x1 = (wg.x + 1u) * dims.x / GRID_X;
    let y0 = wg.y * dims.y / GRID_Y;
    let y1 = (wg.y + 1u) * dims.y / GRID_Y;
    let stride = select(1u, 2u, dims.y > 1440u);
    let scale = max(tone.exposure * textureLoad(exposure_tex, vec2<i32>(0, 0), 0).r, 1.0e-8);
    var y = y0 + lid.y * stride;
    loop {
        if (y >= y1) { break; }
        var x = x0 + lid.x * stride;
        loop {
            if (x >= x1) { break; }
            let c = textureLoad(hdr_tex, vec2<i32>(i32(x), i32(y)), 0).rgb * scale;
            let l = dot(max(c, vec3<f32>(0.0)), vec3<f32>(0.2126, 0.7152, 0.0722));
            let ll = clamp(log2(max(l, 1.0e-6) / 0.18), LE_MIN, LE_MAX);
            let b = min(u32((ll - LE_MIN) / (LE_MAX - LE_MIN) * f32(BINS)), BINS - 1u);
            atomicAdd(&bin_sum[b], i32(round(ll * FIX)));
            atomicAdd(&bin_w[b], 1u);
            x = x + 8u * stride;
        }
        y = y + 8u * stride;
    }
    workgroupBarrier();
    if (li < BINS) {
        // normalise by the cell's sample count so a weight is a fraction in [0, 1]
        let sx = (x1 - x0 + stride - 1u) / stride;
        let sy = (y1 - y0 + stride - 1u) / stride;
        let n = max(f32(sx * sy), 1.0);
        let w = f32(atomicLoad(&bin_w[li]));
        let s = f32(atomicLoad(&bin_sum[li])) / FIX;
        textureStore(grid_out, vec3<i32>(i32(wg.x), i32(wg.y), i32(li)), vec4<f32>(s / n, w / n, 0.0, 0.0));
    }
}

@group(0) @binding(4) var grid_in: texture_3d<f32>;

// 3x3x3 binomial blur in homogeneous coordinates (sum, weight blurred alike, divided at the slice).
// Spatially this is ~1.5 cells (~30 px at 720p); in luminance +-1 bin = +-0.5 stop.
@compute @workgroup_size(4, 4, 4)
fn cs_blur(@builtin(global_invocation_id) id: vec3<u32>) {
    if (id.x >= GRID_X || id.y >= GRID_Y || id.z >= BINS) { return; }
    var acc = vec2<f32>(0.0);
    for (var dz = -1; dz <= 1; dz = dz + 1) {
        for (var dy = -1; dy <= 1; dy = dy + 1) {
            for (var dx = -1; dx <= 1; dx = dx + 1) {
                let p = vec3<i32>(id) + vec3<i32>(dx, dy, dz);
                if (any(p < vec3<i32>(0)) || p.x >= i32(GRID_X) || p.y >= i32(GRID_Y) || p.z >= i32(BINS)) {
                    continue;
                }
                let k = f32((2 - abs(dx)) * (2 - abs(dy)) * (2 - abs(dz)));
                acc = acc + textureLoad(grid_in, p, 0).rg * k;
            }
        }
    }
    textureStore(grid_out, vec3<i32>(id), vec4<f32>(acc / 64.0, 0.0, 0.0));
}
