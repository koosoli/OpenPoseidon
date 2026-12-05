// TAAU -- temporal anti-aliasing with upscaling, the engine's own.
//
// Until now the only temporal reconstruction in this renderer was DLSS ("This project runs MSAA and no
// TAA"): with DLSS off, the temporal path produced jitter, motion vectors and a history-control mask for
// nobody. This pass uses exactly those inputs. Per OUTPUT pixel:
//   1. the current frame: a 3x3 Gaussian gather of the render-resolution samples, each placed at its
//      UNJITTERED position, so detail from the cycling sub-pixel jitter lands where it belongs;
//   2. the history: reprojected with the motion vector of the nearest surface in the 3x3 (so thin
//      foreground edges carry their own motion), read with a 5-tap Catmull-Rom (sharp, no ringing);
//   3. the history clipped to the current neighbourhood's colour box (YCoCg, mean +- sigma), which is
//      what removes ghosting on disocclusion and moving objects;
//   4. blended in a tonemapped space (c / (1 + luma * exposure)) so a few bright pixels cannot flicker
//      through, with less history where the engine says motion is unknown (sky, water: history control).
// Inputs and their conventions are the DLSS backend's (upscaler.rs / temporal.wgsl):
//   * velocity: render-res Rg16Float, UV-space motion current -> previous, unjittered (prev = uv - v);
//   * depth: reversed (larger = nearer), render res;
//   * jitter: render pixels; the raster moved by +jx in x and -jy in y (pixel rows run down);
//   * exposure: 1x1 R32Float scale, times the manual factor (params.misc.x).

struct TaauParams {
    render_size: vec2<f32>,
    output_size: vec2<f32>,
    jitter: vec2<f32>,
    // x = anti-flicker (WGR_TAAU_ANTIFLICKER, 1 = on, 0 = the 2026-11-07 resolve), y unused
    flags: vec2<f32>,
    // x = exposure scale, y = 1 when the history is usable this frame, z = history-control
    // texture present (1) or a dummy (0), w = motion stability (WGR_TAAU_STABLE, 1 = on, 0 = off)
    misc: vec4<f32>,
};

@group(0) @binding(0) var cur_color: texture_2d<f32>;
@group(0) @binding(1) var cur_depth: texture_depth_2d;
@group(0) @binding(2) var cur_velocity: texture_2d<f32>;
@group(0) @binding(3) var history_ctl: texture_2d<f32>;
@group(0) @binding(4) var exposure_tex: texture_2d<f32>;
@group(0) @binding(5) var history_in: texture_2d<f32>;
@group(0) @binding(6) var lin_samp: sampler;
@group(0) @binding(7) var out_color: texture_storage_2d<rgba16float, write>;
@group(0) @binding(8) var history_out: texture_storage_2d<rgba16float, write>;
@group(0) @binding(9) var<uniform> p: TaauParams;

fn luma(c: vec3<f32>) -> f32 {
    return dot(c, vec3<f32>(0.2126, 0.7152, 0.0722));
}
// Reversible tonemap for the blend (Karis): bright outliers weigh as much as one ordinary pixel.
fn tm(c: vec3<f32>, e: f32) -> vec3<f32> {
    return c / (1.0 + luma(c) * e);
}
fn itm(c: vec3<f32>, e: f32) -> vec3<f32> {
    return c / max(1.0 - luma(c) * e, 1e-4);
}
fn to_ycocg(c: vec3<f32>) -> vec3<f32> {
    return vec3<f32>(0.25 * c.r + 0.5 * c.g + 0.25 * c.b,
                     0.5 * c.r - 0.5 * c.b,
                     -0.25 * c.r + 0.5 * c.g - 0.25 * c.b);
}
fn from_ycocg(c: vec3<f32>) -> vec3<f32> {
    return vec3<f32>(c.x + c.y - c.z, c.x + c.z, c.x - c.y - c.z);
}
fn finite3(c: vec3<f32>) -> bool {
    // NaN fails every comparison; +-inf fails the bound.
    return all(abs(c) < vec3<f32>(65000.0));
}
// Clip a history colour toward the box centre until it is inside the box (Playdead / UE4).
fn clip_aabb(bmin: vec3<f32>, bmax: vec3<f32>, h: vec3<f32>) -> vec3<f32> {
    let centre = 0.5 * (bmax + bmin);
    let extent = 0.5 * (bmax - bmin) + vec3<f32>(1e-5);
    let v = h - centre;
    let a = abs(v / extent);
    let m = max(a.x, max(a.y, a.z));
    if (m > 1.0) {
        return centre + v / m;
    }
    return h;
}
// 5-tap Catmull-Rom from bilinear fetches (Jimenez / Karis): sharp history without the 16 taps.
fn history_catmull_rom(uv: vec2<f32>) -> vec3<f32> {
    let size = p.output_size;
    let pos = uv * size;
    let c1 = floor(pos - 0.5) + 0.5;
    let f = pos - c1;
    let w0 = f * (-0.5 + f * (1.0 - 0.5 * f));
    let w1 = 1.0 + f * f * (-2.5 + 1.5 * f);
    let w2 = f * (0.5 + f * (2.0 - 1.5 * f));
    let w3 = f * f * (-0.5 + 0.5 * f);
    let w12 = w1 + w2;
    let off12 = w2 / w12;
    let t0 = (c1 - 1.0) / size;
    let t3 = (c1 + 2.0) / size;
    let t12 = (c1 + off12) / size;
    var r = vec3<f32>(0.0);
    var w = 0.0;
    let a = w12.x * w0.y;
    r += textureSampleLevel(history_in, lin_samp, vec2<f32>(t12.x, t0.y), 0.0).rgb * a;
    let b = w0.x * w12.y;
    r += textureSampleLevel(history_in, lin_samp, vec2<f32>(t0.x, t12.y), 0.0).rgb * b;
    let c = w12.x * w12.y;
    r += textureSampleLevel(history_in, lin_samp, vec2<f32>(t12.x, t12.y), 0.0).rgb * c;
    let d = w3.x * w12.y;
    r += textureSampleLevel(history_in, lin_samp, vec2<f32>(t3.x, t12.y), 0.0).rgb * d;
    let e = w12.x * w3.y;
    r += textureSampleLevel(history_in, lin_samp, vec2<f32>(t12.x, t3.y), 0.0).rgb * e;
    w = a + b + c + d + e;
    return max(r / max(w, 1e-5), vec3<f32>(0.0));
}

@compute @workgroup_size(8, 8, 1)
fn cs_taau(@builtin(global_invocation_id) gid: vec3<u32>) {
    let out_dims = vec2<u32>(p.output_size);
    if (gid.x >= out_dims.x || gid.y >= out_dims.y) {
        return;
    }
    let opx = vec2<i32>(gid.xy);
    let e = max(textureLoad(exposure_tex, vec2<i32>(0, 0), 0).r * p.misc.x, 1e-4);
    let uv = (vec2<f32>(gid.xy) + vec2<f32>(0.5)) / p.output_size;
    // This output pixel's position in UNJITTERED render pixels.
    let q = uv * p.render_size;
    // Render pixel r's sample sits at r + 0.5 - j (the raster moved by +jx, -jy).
    let j = vec2<f32>(p.jitter.x, -p.jitter.y);
    let rmax = vec2<i32>(p.render_size) - vec2<i32>(1);
    let base = vec2<i32>(floor(q + j));

    var sum = vec3<f32>(0.0);
    var wsum = 0.0;
    var wmax = 0.0;
    var m1 = vec3<f32>(0.0);
    var m2 = vec3<f32>(0.0);
    var nearest = -1.0;
    var nearest_px = clamp(base, vec2<i32>(0), rmax);
    // History control, dilated: the LEAST reactive value of the 3x3 (AA-FLICKER, below).
    let af = p.flags.x;
    let hc_on = p.misc.z > 0.5;
    let hc_dims = vec2<i32>(textureDimensions(history_ctl)) - vec2<i32>(1);
    var hcmin = 1.0;
    for (var dy = -1; dy <= 1; dy++) {
        for (var dx = -1; dx <= 1; dx++) {
            let r = clamp(base + vec2<i32>(dx, dy), vec2<i32>(0), rmax);
            var raw = textureLoad(cur_color, r, 0).rgb;
            if (!finite3(raw)) {
                raw = vec3<f32>(0.0);
            }
            let c = tm(max(raw, vec3<f32>(0.0)), e);
            let d = vec2<f32>(r) + vec2<f32>(0.5) - j - q;
            // Gaussian fit to Blackman-Harris over one render pixel.
            let w = exp(-2.29 * dot(d, d));
            sum += c * w;
            wsum += w;
            wmax = max(wmax, w);
            let y = to_ycocg(c);
            m1 += y;
            m2 += y * y;
            if (hc_on) {
                hcmin = min(hcmin, textureLoad(history_ctl, clamp(r, vec2<i32>(0), hc_dims), 0).r);
            }
            let z = textureLoad(cur_depth, r, 0);
            if (z > nearest) {
                nearest = z;
                nearest_px = r;
            }
        }
    }
    let cur = sum / max(wsum, 1e-5);
    let mean = m1 / 9.0;
    var sigma = sqrt(max(m2 / 9.0 - mean * mean, vec3<f32>(0.0)));
    let v = textureLoad(cur_velocity, nearest_px, 0).xy;
    let speed = length(v * p.output_size);

    // AA-FLICKER (owner 2026-11-08: thin branches on the horizon and the lighthouse railing flicker with
    // temporal on). A feature thinner than a render pixel is hit by a sample of the 3x3 in only some of
    // the 8 jitter phases. In the other phases the box is pure sky with sigma ~ 0, the history (which
    // holds the feature's true, averaged coverage) is clipped back to sky, and the next hit rebuilds only
    // alpha of it: the feature blinks at the jitter period. Where the view is still -- the horizon while
    // walking moves well under a pixel a frame -- give the box a floor relative to its brightness, so the
    // averaged history survives the phases that miss, and take a slightly smaller, phase-independent
    // share of the current frame. Moving surfaces keep the strict box (no ghosting).
    let still = af * (1.0 - smoothstep(0.25, 1.5, speed));
    sigma = max(sigma, vec3<f32>(0.14, 0.07, 0.07) * mean.x * still);
    let gamma = 1.25 + 0.25 * still;
    let bmin = mean - gamma * sigma;
    let bmax = mean + gamma * sigma;

    // Motion stability. Where the history cannot be used -- off screen, disoccluded, or clipped hard
    // because the view moved -- the output is this frame's jittered samples alone, and below 100 %
    // render scale those change with the jitter every frame, which reads as film grain while walking.
    // With stability on, such pixels take the 3x3 neighbourhood mean (a softer, jitter-independent
    // estimate) in proportion to how much history was thrown away, and motion no longer pushes the
    // blend toward the raw current frame. A still view is unchanged.
    let stable = p.misc.w;
    let cur_soft = from_ycocg(mean);
    var result = mix(cur, cur_soft, 0.5 * stable);
    let prev_uv = uv - v;
    let inside = all(prev_uv > vec2<f32>(0.0)) && all(prev_uv < vec2<f32>(1.0));
    if (p.misc.y > 0.5 && inside) {
        let h = history_catmull_rom(prev_uv);
        let hraw = to_ycocg(h);
        let hy = clip_aabb(bmin, bmax, hraw);
        let hist = from_ycocg(hy);
        // How much the clip moved the history, relative to the box: 0 = kept, 1 = mostly rejected.
        let rejected = clamp(length(hraw - hy) / max(length(gamma * sigma), 1e-3), 0.0, 1.0);
        let cur_used = mix(cur, cur_soft, 0.6 * rejected * stable);
        // How much of the current frame to take: more where a render sample falls close to this output
        // pixel (it is new information), less where the nearest sample is far (upscaling gaps).
        var alpha = 0.04 + 0.10 * wmax;
        // At 100 % render scale every output pixel has exactly one sample and wmax only cycles with the
        // jitter phase (0.32..1): the phases got unequal weight, an 8-frame ripple on thin features. Take
        // a constant share there.
        let native = all(abs(p.render_size - p.output_size) < vec2<f32>(0.5));
        if (af > 0.5 && native) {
            alpha = 0.07;
        }
        // Still and the history mostly kept: a longer window over the jitter cycle.
        alpha *= 1.0 - 0.35 * still * (1.0 - rejected);
        // Fast motion: a little more current, so a turning view does not smear.
        alpha += mix(0.08, 0.02, stable) * clamp(speed / 24.0, 0.0, 1.0);
        // Where the engine knows the motion vectors are wrong (sky, clouds, water): trust history less.
        // Read at the single jittered pixel `base`, a thin silhouette against the sky took the sky's
        // value (WGR_REACTIVE_SKY) in the phases that miss it and its own in the others: the blend
        // factor itself flickered and pulled sky into the history. With anti-flicker the 3x3 minimum is
        // used -- any geometry in the neighbourhood wins over sky; open sky is unchanged.
        if (hc_on) {
            let hc_px = textureLoad(history_ctl, clamp(base, vec2<i32>(0), hc_dims), 0).r;
            let hc = mix(hc_px, hcmin, af);
            alpha = max(alpha, hc * 0.5);
        }
        alpha = clamp(alpha, 0.0, 1.0);
        result = mix(hist, cur_used, alpha);
    }
    if (!finite3(result)) {
        result = cur;
    }
    textureStore(history_out, opx, vec4<f32>(result, 1.0));
    textureStore(out_color, opx, vec4<f32>(itm(result, e), 1.0));
}
