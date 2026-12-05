#import layered_fog_optics::{FogConsumer, fog_depth_fraction}
// Over-scene cloud composite (plan Phase 1). Upsamples the low-res cloud buffer produced by
// fs_cloud (sky.wgsl) — (inscatter.rgb, transmittance.a) — and outputs it PREMULTIPLIED so a
// fixed-function blend does `out = inscatter + scene*transmittance` over the lit HDR scene:
//   color: src_factor = One, dst_factor = Src (fragment.a = transmittance)
//
// The upsample is DEPTH-AWARE (bilateral). A plain bilinear stretch of the half-res buffer smears the
// cloud-vs-geometry silhouette — a sharp foreground occluder (the player's aircraft) ends up with a
// jaggy, half-res cloud edge against its full-res outline. Each full-res pixel blends a 3x3 neighbourhood
// of low-res cloud texels weighted by BOTH a Gaussian AND how well each texel's scene depth matches
// this pixel's scene depth. Across a depth discontinuity (plane vs sky behind) the mismatched texels
// are downweighted to preserve the full-res geometry silhouette. In smooth regions this also filters
// fixed ray-march jitter. Separate module (not sky.wgsl) so it keeps its own
// group(0) binding namespace.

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

@group(0) @binding(0) var cloud_lo: texture_2d<f32>;
@group(0) @binding(1) var cloud_samp: sampler;
// Full-res resolved prepass depth (reversed-Z: 0 = far/sky). Same view fs_cloud bounded its march to.
@group(0) @binding(2) var scene_depth: texture_depth_2d;

@group(0) @binding(3) var layer_fog: texture_3d<f32>;
@group(0) @binding(4) var<uniform> layer_packet: FogConsumer;
@group(0) @binding(5) var<uniform> layer_control: vec4<f32>;

struct VsOut {
    @builtin(position) clip: vec4<f32>,
    @location(0) uv: vec2<f32>,
};

@vertex
fn vs_main(@builtin(vertex_index) vi: u32) -> VsOut {
    let uv = vec2<f32>(f32((vi << 1u) & 2u), f32(vi & 2u));
    var out: VsOut;
    out.clip = vec4<f32>(uv * vec2<f32>(2.0, -2.0) + vec2<f32>(-1.0, 1.0), 0.0, 1.0);
    out.uv = uv;
    return out;
}

// The composite of one pixel against the scene depth `d_ref` (reversed-Z, 0 = sky).
fn composite_at(uv: vec2<f32>, d_ref: f32) -> vec4<f32> {
    let full = vec2<f32>(textureDimensions(scene_depth));
    let lo = vec2<f32>(textureDimensions(cloud_lo));
    let lo_i = vec2<i32>(lo) - vec2<i32>(1);

    // Centre the reconstruction kernel on the nearest low-res texel.
    let cf = uv * lo - 0.5;
    let base = floor(cf + 0.5);

    // Linearise the reference depth to ~view distance before comparing. Raw reversed-Z is hopelessly
    // non-linear: an occluder a km below the clouds has depth ~near/dist ~ 5e-5, a hair away from the
    // sky's 0, so a raw-depth test can't tell a distant object from the sky and the upsample bleeds
    // back to bilinear (jaggy edges, WORSE the farther the occluder). 1/d is proportional to distance,
    // so a RELATIVE distance difference cleanly separates surfaces at any range.
    let lin_ref = 1.0 / max(d_ref, 1e-6);

    var acc = vec4<f32>(0.0);
    var wsum = 0.0;
    var best = 0.0; // the best depth match among the taps
    // the same over the taps that were marched to geometry, not to the sky
    var acc_geo = vec4<f32>(0.0);
    var wsum_geo = 0.0;
    var best_geo = 0.0;
    var near_geo = 1e30; // the nearest of them
    // A small spatial reconstruction kernel suppresses fixed march jitter.
    // It adds no ray-march steps, temporal lag or additional render target.
    for (var k = 0; k < 9; k = k + 1) {
        let tc = base + vec2<f32>(f32(k % 3 - 1), f32(k / 3 - 1));
        let tci = clamp(vec2<i32>(tc), vec2<i32>(0), lo_i);
        let cloud = textureLoad(cloud_lo, tci, 0);
        // Depth this low-res texel represents: the full-res depth at its centre (each low-res pixel was
        // marched from one full-res depth tap). exp(-K * relative-distance-diff) rejects mismatched taps
        // at a silhouette (=> edge snaps to the full-res geometry outline) and is ~1 where depth is flat
        // (=> spatial smoothing). The small floor keeps a spatial fallback so a thin sliver whose depth
        // matches no tap can't collapse to transmittance 0 (which would punch a black hole).
        let cpx = vec2<i32>(clamp((tc + 0.5) / lo, vec2<f32>(0.0), vec2<f32>(0.9999)) * full);
        let d_lo = textureLoad(scene_depth, cpx, 0);
        let lin_lo = 1.0 / max(d_lo, 1e-6);
        let rel = abs(lin_ref - lin_lo) / max(max(lin_ref, lin_lo), 1e-6);
        let delta = tc - cf;
        let spatial = exp2(-2.0 * dot(delta, delta));
        let match_w = exp(-rel * 24.0);
        best = max(best, match_w);
        let w = spatial * max(match_w, 0.02);
        acc += cloud * w;
        wsum += w;
        if (d_lo > 0.0) {
            acc_geo += cloud * w;
            wsum_geo += w;
            best_geo = max(best_geo, match_w);
            near_geo = min(near_geo, lin_lo);
        }
    }
    var c = acc / max(wsum, 1e-6);
    // (OP, 2026-10-14) A thin sliver of GEOMETRY whose depth matches no tap -- a far wave crest
    // standing a few pixels above the horizon, a distant ridge line -- took the sky's clouds through
    // the 0.02 floor: with huge waves the clouds drew over the sea (owner: "clouds and anything else
    // will draw over huge waves"; the clouds' own march stops at the crest, the upsample did not).
    // Where nothing in the kernel was marched to this surface, it gets no cloud rather than the sky's.
    //
    // (2026-10-26, owner: "when i am in the clouds i can see a horizontal line in the middle of the
    // screen when looking in the direction of the horizon") At the grazing horizon each row of
    // ground or sea is far beyond the one below it, so no tap matched any pixel there either and a
    // band of rows lost the deck the camera stood in -- stripes three pixels apart, the low-res
    // buffer's period. So geometry is filtered from the taps marched to geometry (the sky's taps
    // carry the clouds behind it), and goes cloudless only as a sliver in front of all of them or
    // with none of them in the kernel.
    if (d_ref > 0.0) {
        if (wsum_geo > 0.0) {
            c = acc_geo / wsum_geo;
            if (lin_ref < near_geo * 0.8) {
                c = mix(vec4<f32>(0.0, 0.0, 0.0, 1.0), c, smoothstep(0.05, 0.4, best_geo));
            }
        } else {
            c = mix(vec4<f32>(0.0, 0.0, 0.0, 1.0), c, smoothstep(0.05, 0.4, best));
        }
    }
    if (layer_control.x < 0.5 || layer_packet.control.x < 0.5) { return c; }
    // The finite layers are certified below the cloud deck. The background
    // already contains their L/T; transport cloud radiance through them once.
    let fraction = fog_depth_fraction(layer_packet,uv,d_ref);
    let local = textureSampleLevel(layer_fog,cloud_samp,
        vec3<f32>(uv,clamp(sqrt(fraction) + fog_slice_dither(uv),0.0,1.0)),0.0);
    return vec4<f32>(c.rgb * local.a + local.rgb * (1.0-c.a),c.a);
}

// Single-sample targets (1x scene, planar reflection): one depth per pixel is exact.
@fragment
fn fs_main(in: VsOut) -> @location(0) vec4<f32> {
    let full = vec2<f32>(textureDimensions(scene_depth));
    let px = vec2<i32>(clamp(in.uv, vec2<f32>(0.0), vec2<f32>(0.9999)) * full);
    return composite_at(in.uv, textureLoad(scene_depth, px, 0));
}

// (OP, AA-HORIZON, 2026-11-04) MSAA scene. The composite is a full-screen draw, so it shades once
// per pixel and its one result lands on every sample. Fed the farthest-sample resolve, a pixel on
// the horizon with even one sky sample took the SKY's clouds on all of its samples -- the hill's
// samples included -- and a pixel with none took the hill's. Every edge pixel against a cloud
// collapsed to one side: MSAA 4x on, hard stairs along the horizon (owner's screenshot, Malden,
// FSR 1 + MSAA 4x). Here the pixel's samples are split by the multisampled depth itself: the sky
// samples get the sky's composite, the geometry samples the geometry's, each through
// @builtin(sample_mask), so the edge keeps MSAA's coverage gradient. Interior pixels (all sky or
// all geometry, nearly the whole screen) take the old path in one draw; only mixed pixels run
// the second (fs_edge_ms) -- the rest discard after four depth loads.
override ms_count: u32 = 4u;
@group(1) @binding(0) var scene_depth_ms: texture_depth_multisampled_2d;

struct MsOut {
    @location(0) color: vec4<f32>,
    @builtin(sample_mask) mask: u32,
};

struct MsClass {
    sky: u32,     // bit s set = sample s sees the sky (cleared reversed-Z depth)
    geo_d: f32,   // farthest geometry sample's depth (as the far-resolve takes it)
};

fn ms_class(px: vec2<i32>) -> MsClass {
    var c: MsClass;
    c.sky = 0u;
    c.geo_d = 1.0;
    for (var s = 0u; s < ms_count; s = s + 1u) {
        let d = textureLoad(scene_depth_ms, px, i32(s));
        if (d <= 0.0) {
            c.sky = c.sky | (1u << s);
        } else {
            c.geo_d = min(c.geo_d, d);
        }
    }
    return c;
}

fn ms_all() -> u32 {
    return (1u << ms_count) - 1u;
}

// PERF (review 05.11.): the far resolve (scene_depth = farthest sample per pixel) already says
// whether a pixel has ANY sky sample -- its min is 0 exactly then. Pure-geometry pixels, most of
// the screen, therefore skip the multisampled loads in both draws; only pixels with a sky sample
// (open sky and its edges) pay ms_count loads to tell all-sky from mixed.
fn far_depth(px: vec2<i32>) -> f32 {
    return textureLoad(scene_depth, px, 0);
}

@fragment
fn fs_main_ms(in: VsOut) -> MsOut {
    let px = vec2<i32>(in.clip.xy);
    var o: MsOut;
    o.mask = ms_all();
    let d_far = far_depth(px);
    if (d_far > 0.0) {
        // Every sample is geometry: exactly the single-sample path.
        o.color = composite_at(in.uv, d_far);
        return o;
    }
    let k = ms_class(px);
    if (k.sky == ms_all()) {
        o.color = composite_at(in.uv, 0.0);
        return o;
    }
    // Mixed pixel: this draw covers its sky samples only.
    o.color = composite_at(in.uv, 0.0);
    o.mask = k.sky;
    return o;
}

@fragment
fn fs_edge_ms(in: VsOut) -> MsOut {
    let px = vec2<i32>(in.clip.xy);
    if (far_depth(px) > 0.0) {
        discard;
    }
    let k = ms_class(px);
    if (k.sky == 0u || k.sky == ms_all()) {
        discard;
    }
    var o: MsOut;
    o.color = composite_at(in.uv, k.geo_d);
    o.mask = ms_all() & ~k.sky;
    return o;
}
