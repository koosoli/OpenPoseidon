// Fullscreen tonemap + colour-grade resolve: sample the linear HDR scene target,
// apply exposure and a fixed Hable filmic curve, then a small colour-grade block
// (white balance, contrast, saturation, lift, gain), optionally sRGB-encode, and
// write the swapchain. See docs/hdr-pipeline-plan.md.
//
// The Hable curve is FIXED (a chosen "film stock"); the per-time-of-day look comes
// from exposure + the grading block, which is what real engines vary. Fed no vertex
// buffer — a single oversized triangle is generated from the vertex index.
//
// `encode` gates the linear->sRGB step: 0 while the pipeline is still gamma-naive,
// 1 once shading is linear. The swapchain is a non-sRGB (Unorm) surface either way,
// so no hardware encode runs and the gamma-space 2D UI drawn after stays correct.

// Live-tunable via the ImGui Tonemap tab (plumbed through wgr_set_tonemap). Layout
// matches WgrTonemap on the C side (12 f32).
struct Params {
    exposure: f32,    // linear pre-curve multiplier (the main per-ToD lever)
    mode: f32,        // 0 = passthrough (clamp), 1 = Hable filmic
    encode: f32,      // 0 = write as-is, 1 = linear->sRGB encode
    temperature: f32, // white balance warm(+)/cool(-)
    tint: f32,        // white balance magenta(+)/green(-)
    contrast: f32,    // post-curve contrast about mid grey (1 = neutral)
    saturation: f32,  // post-curve saturation (1 = neutral)
    lift: f32,        // shadow lift / black-point raise (0 = neutral)
    gain: f32,        // post-curve overall multiply (1 = neutral)
    bloom_intensity: f32, // linear weight of the bloom pyramid added to the scene
    bloom_threshold: f32, // (used by the bloom passes; unused here)
    bloom_knee: f32,      // (used by the bloom passes; unused here)
    // NV-001. Night vision belongs HERE and not in the lighting: an image intensifier
    // amplifies the image that reached it. The legacy filter multiplied the SUN colour, which
    // at night contributes nothing at all -- and on the sky-lit path it was overwritten a few
    // lines further down in EngineWgpu, so it was computed and thrown away. That is the whole
    // of "the NV are see through / no green just darkness".
    nv_strength: f32,
    nv_gain: f32,
    nv_noise: f32,
    nv_vignette: f32,
    // Sinkhole W1b, renderer-side only (not part of WgrTonemap): x = 1 to despeckle (camera
    // underground); CAVE-LOOK: y = split-tone strength, z = extra desaturation (both 0 above
    // ground); w = TUNNEL-OPTIK A9 grain seed (frame counter, 0..255).
    cave: vec4<f32>,
    // TUNNEL-OPTIK A7/A9, renderer-side: the split-tone colours (WGR_CAVE_TONE_SHADOW_* /
    // _HIGH_*, defaults = the historical constants) and in .w the vignette / grain amounts
    // (global + cave * underground; 0 = off = today).
    tone_shadow: vec4<f32>,
    tone_high: vec4<f32>,
    // TUNNEL-GRADE (tunnel_grade.rs, SQF setTunnelGrade), renderer-side, already weighted by the
    // camera's underground factor: grade = (LUT strength, linear exposure multiplier from the EV
    // bias, Unreal vignette intensity, 0); grade_sat = (saturation r, g, b, 1 = block on).
    // Neutral (0, 1, 0, 0) / (1, 1, 1, 0) above ground and whenever it is off.
    grade: vec4<f32>,
    grade_sat: vec4<f32>,
    // TONE-AGX / LOCAL-EXPOSURE (tonemap.rs `look_tail`), renderer-side and re-read every frame so
    // POSEIDON_SHOT_SETENV can A/B them in one launch: x = curve (0 Hable, 1 AgX), y = local
    // exposure on, z = its highlight contrast, w = its shadow contrast.
    look: vec4<f32>,
};

@group(0) @binding(0) var hdr_tex: texture_2d<f32>;
@group(0) @binding(1) var hdr_samp: sampler;
@group(0) @binding(2) var<uniform> params: Params;
// Bloom pyramid mip0 (linear), bilinearly upsampled to full res and added to the
// scene before exposure. A 1x1 black texture is bound when bloom is disabled.
@group(0) @binding(3) var bloom_tex: texture_2d<f32>;
@group(0) @binding(4) var bloom_samp: sampler;
// 1x1 auto-exposure scale from the eye-adaptation module (1.0 when disabled).
@group(0) @binding(5) var exposure_tex: texture_2d<f32>;
// BOOM-006: every 4th pixel each way counts itself (slot 64 + i) and whether it left the curve
// burnt out (slot i); the auto-exposure closes the iris on that (exposure.wgsl CLIP_ALLOWED).
const SUN_MASK_TM: f32 = 1.0;
const SUN_LUM_TM: f32 = 40.0;
@group(0) @binding(6) var<storage, read_write> clip_counts: array<atomic<u32>, 128>;
// HEAT-HAZE (heat_haze.rs): the half-resolution shimmer mask written in the world segment
// (r = hot air over fires, g = the hot-ground band near the horizon), the FINAL depth (so the
// first-person weapon and a cockpit are never bent), and the bend's parameters. A 1x1 black mask
// and a 1x1 depth are bound when the effect is off, and `heat.params.x` is 0.
struct HeatParams {
    inv_view_proj: mat4x4<f32>, // camera-relative, forward infinite-far (see heat_haze_mask.wgsl)
    params: vec4<f32>,          // x = on, y = fire gain, z = band gain, w = time (s)
    extra: vec4<f32>,           // x = weapon near limit (m), y = debug view, z = aspect (w/h)
    shock: vec4<f32>,           // SHOCKWAVE: x = on, y = thump 0..1, z = debug view, w = SUPPRESSION-FX 0..1
    view_proj: mat4x4<f32>,     // WGR_MIRAGE: camera-relative view-projection (inverse of inv_view_proj)
    mirage: vec4<f32>,          // WGR_MIRAGE: x = strength (0 = off)
};
@group(0) @binding(7) var heat_mask: texture_2d<f32>;
@group(0) @binding(8) var heat_depth: texture_depth_2d;
@group(0) @binding(9) var<uniform> heat: HeatParams;
// TUNNEL-GRADE: 16^3 colour LUT built from Unreal's 256x16 strip (x = red, y = green, z = blue),
// identity until one is set; display-referred (sRGB-coded) in and out, like Unreal's.
@group(0) @binding(10) var grade_lut: texture_3d<f32>;
// LOCAL-EXPOSURE: the blurred bilateral grid (rg = sum of log2 lum, weight), filterable.
@group(0) @binding(11) var le_grid: texture_3d<f32>;
// SHOCKWAVE (shock.rs, shock_mask.wgsl): half-resolution field, rg = uv offset, b = rim brightening.
// A 1x1 zero texture is bound when no shell is alive, and `heat.shock.x` is 0.
@group(0) @binding(12) var shock_mask: texture_2d<f32>;
const GRADE_LUT_SIZE: f32 = 16.0;

// Fixed Hable / Uncharted 2 filmic curve (original constants).
const HABLE_A: f32 = 0.15;
const HABLE_B: f32 = 0.50;
const HABLE_C: f32 = 0.10;
const HABLE_D: f32 = 0.20;
const HABLE_E: f32 = 0.02;
const HABLE_F: f32 = 0.30;
const LUMA: vec3<f32> = vec3<f32>(0.2126, 0.7152, 0.0722);

// Highlight desaturation ("roll to white"). The Hable curve below is applied PER CHANNEL, so a
// bright saturated colour has its strong channels compressed onto the shoulder while its weak
// channel is still on the near-linear part -- which INCREASES saturation at exactly the luminance
// where a real film stock loses it. Measured on Stratis: authored yellow lichen on breakwater rock
// enters at scene-linear (2.84, 1.57, 0.35), leaves the curve at (0.98, 0.83, 0.41), and reads as
// a glowing orange ball instead of a blown highlight.
//
// This blends the post-curve colour toward its own PEAK CHANNEL as that peak approaches white, so
// bright saturated things go white rather than neon. Toward the peak, not toward luma, so
// brightness is preserved and only chroma is removed.
//
// Strictly bounded: nothing whose post-curve peak is below `desat_start` is touched AT ALL, so the
// whole shadow and midtone range stays bit-identical and only the top stop moves. strength 0 =
// disabled, and that is the default -- this is a look change and must be opted in.
// Driven from tonemap.rs via pipeline constants (WGR_TONEMAP_DESAT).
override desat_start: f32 = 0.75;
override desat_strength: f32 = 0.0;
// Linear-white point of the Hable curve: the post-exposure radiance that maps to display 1.0.
// Above it everything CLIPS. Uncharted's 11.2 was written for scenes whose midtones sit near
// 1-2; here a sunlit Takistan slope arrives at ~6-7 (sky-lit sun 22 x transmittance x albedo,
// x preset exposure 3.625, x the auto-exposure floor 0.25), i.e. already at 0.9 of white -- so
// a house wall at 2-3x the terrain's albedo has nowhere to go but flat white, which is the
// owner's "the sun hits a wall and totally overexposes it". Raising this lengthens the
// shoulder: midtones darken a little, highlights get a stop of room. Driven by
// WGR_TONEMAP_WHITE (tonemap.rs) so the value is settled by a capture, not a rebuild.
override linear_white: f32 = 11.2;

// TONE-AGX (visual-gap audit item 3). The display transform after exposure: 0 = the per-channel
// Hable curve above (the default and the one every time-of-day grade was tuned against), 1 = AgX.
// Per-channel Hable pushes saturated highlights (fire, sodium lamps, a sunset) toward yellow/cyan
// and then clips them flat; AgX compresses in a desaturating log space and goes to white instead.
// WGR_TONEMAP=agx|tony|hable (tonemap.rs, params.look.x); "tony" falls back to AgX (no LUT shipped).
// Mid-grey fit (tonemap.rs `agx_exposure_fit`): the scene value Hable turns into display 0.18
// is scaled onto 0.18, where AgX's curve crosses itself, so the grades keep their mid-grey.
override agx_exposure: f32 = 1.0;
// allenwp curve parameters for the AgX contrast/white (Godot's environment_storage.cpp; tonemap.rs).
override awp_contrast: f32 = 1.25;
override awp_toe_a: f32 = 1.0;
override awp_slope: f32 = 1.0;
override awp_w: f32 = 1.0;

// LOCAL-EXPOSURE (visual-gap audit item 7), WGR_LOCAL_EXPOSURE. A bilateral grid of the exposed
// log2 luminance (local_exposure.wgsl, 64 x 36 cells x 32 bins over LE_MIN..LE_MAX stops about
// mid grey) is sliced at each pixel's OWN luminance, so the "base" it returns stays on its side of
// an edge (no halo at a bright window frame). Only that base is compressed toward mid grey, with
// separate highlight and shadow contrast; detail (pixel minus base) is kept, which is the UE5 local
// exposure model. Switched by params.look.y (contrasts in look.zw); detail is kept at 1.
override le_detail: f32 = 1.0;
const LE_MIN: f32 = -8.0;
const LE_MAX: f32 = 8.0;
const LE_BINS: f32 = 32.0;

struct VsOut {
    @builtin(position) clip: vec4<f32>,
    @location(0) uv: vec2<f32>,
};

@vertex
fn vs_main(@builtin(vertex_index) vi: u32) -> VsOut {
    let uv = vec2<f32>(f32((vi << 1u) & 2u), f32(vi & 2u));
    var out: VsOut;
    out.uv = uv;
    out.clip = vec4<f32>(uv * vec2<f32>(2.0, -2.0) + vec2<f32>(-1.0, 1.0), 0.0, 1.0);
    return out;
}

fn hable_partial(x: vec3<f32>) -> vec3<f32> {
    return ((x * (HABLE_A * x + HABLE_C * HABLE_B) + HABLE_D * HABLE_E)
            / (x * (HABLE_A * x + HABLE_B) + HABLE_D * HABLE_F)) - HABLE_E / HABLE_F;
}

// allenwp tonemapping curve, as Godot ships it for AgX (servers/rendering/.../tonemap_inc.glsl,
// MIT; https://allenwp.com/blog/2025/05/29/allenwp-tonemapping-curve/). SDR: output max 1.0.
fn allenwp_curve(x: vec3<f32>) -> vec3<f32> {
    let crossover = 0.18;
    let shoulder_max = 1.0 - crossover;
    var s = x - vec3<f32>(crossover);
    let slope_s = awp_slope * s;
    s = slope_s * (vec3<f32>(1.0) + s / awp_w) / (vec3<f32>(1.0) + slope_s / shoulder_max);
    s = s + vec3<f32>(crossover);
    var t = pow(max(x, vec3<f32>(0.0)), vec3<f32>(awp_contrast));
    t = t / (t + vec3<f32>(awp_toe_a));
    return select(s, t, x < vec3<f32>(crossover));
}

// AgX after Godot 4.5's tonemap_agx (MIT; itself an approximation of EaryChow's Blender AgX,
// https://github.com/EaryChow/AgX_LUT_Gen). Rec.709 in -> Rec.2020 + AgX inset, the curve, clip,
// outset back to Rec.709. Linear in, linear display out (our sRGB encode follows as for Hable).
fn agx(color_in: vec3<f32>) -> vec3<f32> {
    let inset = mat3x3<f32>(
        vec3<f32>(0.544814746488245, 0.140416948464053, 0.0888104196149096),
        vec3<f32>(0.373787398372697, 0.754137554567394, 0.178871756420858),
        vec3<f32>(0.0813978551390581, 0.105445496968552, 0.732317823964232));
    let outset = mat3x3<f32>(
        vec3<f32>(1.96488741169489, -0.299313364904742, -0.164352742528393),
        vec3<f32>(-0.855988495690215, 1.32639796461980, -0.238183969428088),
        vec3<f32>(-0.108898916004672, -0.0270845997150571, 1.40253671195648));
    var c = inset * max(color_in * agx_exposure, vec3<f32>(0.0));
    c = allenwp_curve(c);
    c = min(c, vec3<f32>(1.0));
    // Blender's compensate_low_side is skipped (as in Godot); the negatives are clamped later.
    return max(outset * c, vec3<f32>(0.0));
}

fn display_curve(color: vec3<f32>) -> vec3<f32> {
    if (params.look.x > 0.5) {
        return agx(color);
    }
    return hable(color);
}

// LOCAL-EXPOSURE: the multiplier for one exposed scene-linear colour (see le_on above).
fn local_exposure_scale(color: vec3<f32>, uv: vec2<f32>) -> f32 {
    let ll = log2(max(dot(color, LUMA), 1.0e-6) / 0.18);
    let z = clamp((ll - LE_MIN) / (LE_MAX - LE_MIN), 0.0, 1.0);
    let w = z * ((LE_BINS - 1.0) / LE_BINS) + 0.5 / LE_BINS;
    let g = textureSampleLevel(le_grid, bloom_samp, vec3<f32>(uv, w), 0.0).rg;
    var base = ll;
    if (g.y > 1.0e-4) {
        base = g.x / g.y;
    }
    let c = select(params.look.w, params.look.z, base > 0.0);
    // detail = ll - base is kept at le_detail; the base moves to base * c.
    let out_ll = base * c + (ll - base) * le_detail;
    return exp2(clamp(out_ll - ll, -6.0, 6.0));
}

fn hable(color: vec3<f32>) -> vec3<f32> {
    let white_scale = vec3<f32>(1.0) / hable_partial(vec3<f32>(max(linear_white, 1.0)));
    return hable_partial(color) * white_scale;
}

// Cheap channel-gain white balance (linear, pre-curve). Warm boosts R / cuts B;
// tint trades green vs magenta. Gentle scale so the [-1,1] knobs stay usable.
fn white_balance(c: vec3<f32>, temp: f32, tint: f32) -> vec3<f32> {
    return vec3<f32>(c.r * (1.0 + temp * 0.2), c.g * (1.0 - tint * 0.2), c.b * (1.0 - temp * 0.2));
}

fn linear_to_srgb(c: vec3<f32>) -> vec3<f32> {
    let lo = c * 12.92;
    let hi = 1.055 * pow(max(c, vec3<f32>(0.0)), vec3<f32>(1.0 / 2.4)) - 0.055;
    return select(hi, lo, c <= vec3<f32>(0.0031308));
}

// Interleaved gradient noise (Jimenez) — ~1 LSB dither to break up 8-bit banding
// in smooth gradients (the sky especially) before the swapchain write.
fn ign(p: vec2<f32>) -> f32 {
    return fract(52.9829189 * fract(dot(p, vec2<f32>(0.06711056, 0.00583715))));
}

// HEAT-HAZE: value noise in [-1, 1] (trilinear, smooth), for the rising shimmer.
fn heat_hash(p: vec3<f32>) -> f32 {
    let q = fract(p * vec3<f32>(0.1031, 0.1030, 0.0973));
    let r = q + dot(q, q.yxz + 33.33);
    return fract((r.x + r.y) * r.z);
}

fn heat_noise(p: vec3<f32>) -> f32 {
    let i = floor(p);
    let f = fract(p);
    let u = f * f * (3.0 - 2.0 * f);
    let a = mix(mix(heat_hash(i), heat_hash(i + vec3<f32>(1.0, 0.0, 0.0)), u.x),
                mix(heat_hash(i + vec3<f32>(0.0, 1.0, 0.0)), heat_hash(i + vec3<f32>(1.0, 1.0, 0.0)), u.x), u.y);
    let b = mix(mix(heat_hash(i + vec3<f32>(0.0, 0.0, 1.0)), heat_hash(i + vec3<f32>(1.0, 0.0, 1.0)), u.x),
                mix(heat_hash(i + vec3<f32>(0.0, 1.0, 1.0)), heat_hash(i + vec3<f32>(1.0, 1.0, 1.0)), u.x), u.y);
    return mix(a, b, u.z) * 2.0 - 1.0;
}

fn heat_strength(uv: vec2<f32>) -> f32 {
    let m = textureSampleLevel(heat_mask, bloom_samp, uv, 0.0).rg;
    return m.r * heat.params.y + m.g * heat.params.z;
}

// True where the FINAL depth holds something nearer than the weapon limit: the first-person
// weapon, hands, a cockpit (all drawn after the world segment clears depth).
fn heat_near(uv: vec2<f32>) -> bool {
    let dims = vec2<i32>(textureDimensions(heat_depth));
    let px = clamp(vec2<i32>(uv * vec2<f32>(dims)), vec2<i32>(0), dims - vec2<i32>(1));
    let d = textureLoad(heat_depth, px, 0);
    if (d <= 0.0) {
        return false;
    }
    let ndc = vec3<f32>(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, 1.0 - d);
    let h = heat.inv_view_proj * vec4<f32>(ndc, 1.0);
    if (abs(h.w) < 1.0e-20) {
        return false;
    }
    return length(h.xyz / h.w) < heat.extra.x;
}

// The bent sample position. Two layers of noise climbing the screen (a broad slow wave and a fine
// fast shiver) push the sample up/down by up to ~0.01 of the view and sideways by less, scaled by
// the mask. Idea after codevember-2026 15-mirage (MIT); see THIRD_PARTY_NOTICES.md.
fn heat_uv(uv: vec2<f32>) -> vec2<f32> {
    if (heat.params.x < 0.5) {
        return uv;
    }
    let s = heat_strength(uv);
    if (s < 0.003 || heat_near(uv)) {
        return uv;
    }
    let t = heat.params.w;
    let q = vec2<f32>(uv.x * max(heat.extra.z, 0.1), uv.y);
    let wave = heat_noise(vec3<f32>(q.x * 16.0, q.y * 46.0 + t * 1.6, t * 0.25));
    let fine = heat_noise(vec3<f32>(q.x * 52.0, q.y * 150.0 + t * 3.5, 2.0 + t * 0.4));
    var off = vec2<f32>(wave * 0.004 / max(heat.extra.z, 0.1), wave * 0.007 + fine * 0.0025) * min(s, 1.5);
    let uv2 = clamp(uv + off, vec2<f32>(0.0), vec2<f32>(1.0));
    // never pull the weapon into the background, and fade the bend where the bent-to point has
    // less hot air in front of it (a foreground edge stays put)
    if (heat_near(uv2)) {
        return uv;
    }
    let k = clamp(heat_strength(uv2) / max(s, 1.0e-4), 0.0, 1.0);
    return clamp(uv + off * k, vec2<f32>(0.0), vec2<f32>(1.0));
}

// MIRAGE (WGR_MIRAGE): the inferior mirage image for this pixel -- the frame already rendered,
// mirrored about the horizon (the view ray with its elevation flipped), blended by the mask's
// blue channel. rgb = HDR colour to mix in, a = how much (0 = none). Idea after mrdoob/codevember-2026
// day 15 (MIT), without its planar-capture pass.
fn mirage_sample(uv: vec2<f32>, shimmer: vec2<f32>) -> vec4<f32> {
    if (heat.mirage.x <= 0.0) {
        return vec4<f32>(0.0);
    }
    let m = textureSampleLevel(heat_mask, bloom_samp, uv, 0.0).b;
    if (m < 0.004 || heat_near(uv)) {
        return vec4<f32>(0.0);
    }
    let ndc = vec2<f32>(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0);
    let h = heat.inv_view_proj * vec4<f32>(ndc, 0.0, 1.0);
    let hw = select(h.w, select(-1.0e-20, 1.0e-20, h.w >= 0.0), abs(h.w) < 1.0e-20);
    let ray = h.xyz / hw;
    let rl = length(ray);
    if (!(rl > 1.0e-12)) {
        return vec4<f32>(0.0);
    }
    let dir = ray / rl;
    let c = heat.view_proj * vec4<f32>(dir.x * 100.0, -dir.y * 100.0, dir.z * 100.0, 1.0);
    if (!(c.w > 1.0e-6)) {
        return vec4<f32>(0.0);
    }
    let raw = vec2<f32>(c.x / c.w * 0.5 + 0.5, 0.5 - c.y / c.w * 0.5);
    let edge = min(min(raw.x, 1.0 - raw.x), min(raw.y, 1.0 - raw.y));
    let in_frame = smoothstep(0.003, 0.025, edge);
    // off-screen the clamp falls back to the frame's nearest edge row, i.e. the sky above it
    let muv = clamp(raw + shimmer, vec2<f32>(0.001), vec2<f32>(0.999));
    if (heat_near(muv)) {
        return vec4<f32>(0.0);
    }
    let hd = vec2<i32>(textureDimensions(hdr_tex));
    let f = muv * vec2<f32>(hd) - vec2<f32>(0.5);
    let i0 = vec2<i32>(floor(f));
    let w = fract(f);
    let mx = hd - vec2<i32>(1);
    let a = textureLoad(hdr_tex, clamp(i0, vec2<i32>(0), mx), 0).rgb;
    let b = textureLoad(hdr_tex, clamp(i0 + vec2<i32>(1, 0), vec2<i32>(0), mx), 0).rgb;
    let c2 = textureLoad(hdr_tex, clamp(i0 + vec2<i32>(0, 1), vec2<i32>(0), mx), 0).rgb;
    let e = textureLoad(hdr_tex, clamp(i0 + vec2<i32>(1, 1), vec2<i32>(0), mx), 0).rgb;
    let col = mix(mix(a, b, w.x), mix(c2, e, w.x), w.y);
    return vec4<f32>(col, clamp(m * in_frame * heat.mirage.x, 0.0, 1.0));
}

// SHOCKWAVE: the blast shells' bend at this pixel (rg = uv offset, b = rim gain) - nothing on the
// first-person weapon or a cockpit (the same final-depth guard as the heat shimmer). Ported from
// VBS1 Remastered (GPLv3) commit 60a1b09.
fn shock_sample(uv: vec2<f32>) -> vec3<f32> {
    if (heat.shock.x < 0.5 || heat_near(uv)) {
        return vec3<f32>(0.0);
    }
    return textureSampleLevel(shock_mask, bloom_samp, uv, 0.0).rgb;
}

@fragment
fn fs_main(in: VsOut) -> @location(0) vec4<f32> {
    var shock = vec3<f32>(0.0);
    var base_uv = in.uv;
    if (heat.shock.x > 0.5) {
        shock = shock_sample(in.uv);
        // the thump: a front reaching the observer pulls the picture in for a moment
        base_uv = clamp(in.uv + shock.xy - (in.uv - vec2<f32>(0.5)) * heat.shock.y * 0.015, vec2<f32>(0.0), vec2<f32>(1.0));
    }
    let src_uv = heat_uv(base_uv);
    var color = textureSampleLevel(hdr_tex, hdr_samp, in.uv, 0.0).rgb;
    if (any(src_uv != in.uv)) {
        // bent: a bilinear read (the HDR binding is unfilterable), so the shimmer flows rather
        // than stepping a whole pixel at a time
        let hd = vec2<i32>(textureDimensions(hdr_tex));
        let f = src_uv * vec2<f32>(hd) - vec2<f32>(0.5);
        let i0 = vec2<i32>(floor(f));
        let w = fract(f);
        let a = textureLoad(hdr_tex, clamp(i0, vec2<i32>(0), hd - vec2<i32>(1)), 0).rgb;
        let b = textureLoad(hdr_tex, clamp(i0 + vec2<i32>(1, 0), vec2<i32>(0), hd - vec2<i32>(1)), 0).rgb;
        let c = textureLoad(hdr_tex, clamp(i0 + vec2<i32>(0, 1), vec2<i32>(0), hd - vec2<i32>(1)), 0).rgb;
        let e = textureLoad(hdr_tex, clamp(i0 + vec2<i32>(1, 1), vec2<i32>(0), hd - vec2<i32>(1)), 0).rgb;
        color = mix(mix(a, b, w.x), mix(c, e, w.x), w.y);
    }
    // MIRAGE (WGR_MIRAGE=1): the mirrored frame over far hot ground at grazing angles
    if (heat.params.x > 0.5 && heat.mirage.x > 0.0) {
        let mir = mirage_sample(base_uv, src_uv - base_uv);
        color = mix(color, mir.rgb, mir.a);
    }
    // SUPPRESSION-FX (WGR_SUPPRESSION_FX=1): rounds cracking past the player narrow the frame - the
    // edges smear outward and darken toward the middle, from a fifth of the scale up (a stray round
    // leaves the frame clean). On the finished frame only: aim and world are untouched. Idea from
    // VBS1 Remastered (GPLv3) commit 381ba48.
    let supp = clamp((heat.shock.w - 0.2) / 0.8, 0.0, 1.0);
    if (supp > 0.0) {
        let fc = in.uv - vec2<f32>(0.5);
        let r = length(fc * vec2<f32>(1.6, 1.0));
        let edge = smoothstep(0.25, 0.75, r) * supp;
        if (edge > 0.001) {
            let hd = vec2<i32>(textureDimensions(hdr_tex));
            var acc = color;
            for (var k = 1; k <= 4; k = k + 1) {
                let q = clamp(in.uv - fc * (0.012 * f32(k) * edge), vec2<f32>(0.0), vec2<f32>(1.0));
                acc += textureLoad(hdr_tex, clamp(vec2<i32>(q * vec2<f32>(hd)), vec2<i32>(0), hd - vec2<i32>(1)), 0).rgb;
            }
            color = mix(color, acc / 5.0, edge) * (1.0 - 0.55 * edge);
        }
    }
    if (heat.shock.x > 0.5) {
        color *= 1.0 + shock.z;
        if (heat.shock.z > 0.5) {
            // WGR_SHOCKWAVE_DEBUG: the shift in red over a blue-tinted frame (the tint = the pass ran)
            color = mix(color * vec3<f32>(0.8, 0.9, 1.2), vec3<f32>(4.0, 0.0, 0.0), clamp(length(shock.xy) * 150.0, 0.0, 1.0));
        }
    }

    // Sinkhole W1b: underground despeckle. A model's pinhole cracks (T-junctions at corners and
    // edges) show the sky or a sunlit surface through a dark cave wall as single bright pixels, and
    // the eye adaptation underground (WGR_CAVE_EXPOSURE_MAX) multiplies them into the owner's
    // "green flashing dots in the corners". Underground only, a pixel more than 3x as bright as the
    // brightest of its eight neighbours takes that neighbour's colour; a real highlight or an
    // opening wider than a pixel has a bright neighbour and is untouched.
    if (params.cave.x > 0.5) {
        let dims = vec2<i32>(textureDimensions(hdr_tex));
        let p = clamp(vec2<i32>(in.uv * vec2<f32>(dims)), vec2<i32>(0), dims - vec2<i32>(1));
        let w = vec3<f32>(0.2126, 0.7152, 0.0722);
        let c = textureLoad(hdr_tex, p, 0).rgb;
        var best = vec3<f32>(0.0);
        var best_l = -1.0;
        for (var dy = -1; dy <= 1; dy = dy + 1) {
            for (var dx = -1; dx <= 1; dx = dx + 1) {
                if (dx == 0 && dy == 0) { continue; }
                let q = clamp(p + vec2<i32>(dx, dy), vec2<i32>(0), dims - vec2<i32>(1));
                let n = textureLoad(hdr_tex, q, 0).rgb;
                let l = dot(n, w);
                if (l > best_l) { best_l = l; best = n; }
            }
        }
        if (dot(c, w) > 3.0 * best_l + 1e-4) {
            color = best;
        }
    }

    // Add bloom to the linear scene before exposure (bloom is scene-referred light
    // spread by the pyramid; exposure + curve then act on the sum).
    let bloom = textureSampleLevel(bloom_tex, bloom_samp, src_uv, 0.0).rgb;
    color += bloom * params.bloom_intensity;
    // SUN-EXPO: remember the scene-referred luminance (incl. bloom) for the clip counter below.
    let meter_lum = dot(color, LUMA);

    // NV-001, first half: the gain, applied to LINEAR scene light before the curve, because
    // that is what an intensifier does -- it multiplies the photons that arrived, and the
    // filmic curve then rolls the result off exactly as it does for daylight. Amplifying after
    // the curve instead would just wash a black frame to grey.
    //
    // The bloom pyramid is already summed in above, so a bright source blooms through the same
    // gain and halates the way a real tube does around a lamp. That is free here and would have
    // needed its own pass anywhere else.
    if (params.nv_strength > 0.0) {
        color *= mix(1.0, params.nv_gain, params.nv_strength);
    }

    // Scene-referred (linear): exposure (x auto-exposure scale) + white balance.
    let auto_exp = textureLoad(exposure_tex, vec2<i32>(0, 0), 0).r;
    color *= params.exposure * auto_exp;
    color = white_balance(color, params.temperature, params.tint);

    // TUNNEL-GRADE, scene-referred half (Unreal order: exposure bias, vignette, then the colour
    // correction before the filmic curve). Skipped entirely unless switched on underground.
    if (params.grade_sat.w > 0.5) {
        color *= params.grade.y;
        if (params.grade.z > 0.0) {
            // Unreal's ComputeVignetteMask: cos^4 falloff in a circle that reaches sqrt(2) at the
            // corners for any aspect (PostProcessTonemap VignetteSpace).
            let vdims = vec2<f32>(textureDimensions(hdr_tex));
            let aspect = vdims.y / max(vdims.x, 1.0);
            let vscale = sqrt(2.0) / sqrt(1.0 + aspect * aspect);
            let vpos = (in.uv * 2.0 - vec2<f32>(1.0, 1.0)) * vec2<f32>(1.0, aspect) * vscale * params.grade.z;
            let tan2 = dot(vpos, vpos);
            let cos4 = 1.0 / ((tan2 + 1.0) * (tan2 + 1.0));
            color *= cos4;
        }
        // Saturation per channel about luma (Unreal ColorSaturation.rgb; .a folded in already).
        let gluma = dot(color, LUMA);
        color = max(vec3<f32>(gluma) + (color - vec3<f32>(gluma)) * params.grade_sat.rgb, vec3<f32>(0.0));
    }

    // Fixed filmic curve (or debug passthrough).
    if (params.look.y > 0.5) {
        color *= local_exposure_scale(color, in.uv);
    }
    if (params.mode > 0.5) {
        color = display_curve(color);
    } else {
        color = clamp(color, vec3<f32>(0.0), vec3<f32>(1.0));
    }

    // Roll-to-white, BEFORE the display-referred grade block: the grade is tuned against the
    // curve's output and should keep seeing a well-formed highlight. Note the grade's saturation
    // partially undoes this by design -- re-tune the two together rather than fighting them.
    if (desat_strength > 0.0) {
        let peak = max(color.r, max(color.g, color.b));
        let w = clamp((peak - desat_start) / max(1.0 - desat_start, 1e-4), 0.0, 1.0);
        color = mix(color, vec3<f32>(peak), w * desat_strength);
    }

    // Display-referred grading: contrast about mid grey, saturation, shadow lift,
    // overall gain. lift raises darks more than brights (1 - color weight).
    color = (color - vec3<f32>(0.5)) * params.contrast + vec3<f32>(0.5);
    let luma = dot(color, LUMA);
    color = mix(vec3<f32>(luma), color, params.saturation);
    color = color + params.lift * (1.0 - color);
    color *= params.gain;

    // CAVE-LOOK: the Unreal tunnel's filmic grade -- shadows pulled to teal, lamp-lit tones kept
    // warm, everything a little desaturated. Display-referred, after the time-of-day grade, and
    // exactly zero above ground (cave.yz = 0).
    if (params.cave.y > 0.0 || params.cave.z != 0.0) {
        let l = dot(color, LUMA);
        let tone = mix(params.tone_shadow.rgb, params.tone_high.rgb, smoothstep(0.08, 0.55, l));
        color = mix(color, color * tone, clamp(params.cave.y, 0.0, 2.0));
        let l2 = dot(color, LUMA);
        // cave.z < 0 (WGR_CAVE_DESAT < 0) saturates: mix past the colour, away from grey.
        color = max(mix(color, vec3<f32>(l2), clamp(params.cave.z, -1.0, 1.0)), vec3<f32>(0.0));
    }

    // TUNNEL-OPTIK A9: a camera's vignette and film grain, display-referred after the grade.
    // Both exactly off at 0 (the default). Grain is scaled toward the darks like a sensor's.
    if (params.tone_shadow.w > 0.0) {
        let vd = distance(in.uv, vec2<f32>(0.5, 0.5)) * 1.4142;
        color *= 1.0 - clamp(params.tone_shadow.w, 0.0, 1.0) * smoothstep(0.35, 1.0, vd);
    }
    if (params.tone_high.w > 0.0) {
        let gl = clamp(dot(color, LUMA), 0.0, 1.0);
        let gn = ign(in.clip.xy + vec2<f32>(params.cave.w * 7.31, params.cave.w * 3.17)) - 0.5;
        color += vec3<f32>(gn * params.tone_high.w * (1.0 - 0.7 * gl));
    }

    // NV-001, second half: the tube. Display-referred, after the grade, because everything
    // below is what the EYE sees through the eyepiece rather than what the sensor measured.
    if (params.nv_strength > 0.0) {
        // A phosphor screen is monochrome -- it has no idea what colour arrived. Collapse to
        // luminance FIRST; tinting the original RGB instead leaves colour information that the
        // real device cannot have, and it reads as a green filter over a colour picture.
        let l = dot(color, LUMA);
        // P43 phosphor, roughly. Not pure green: a real tube's white point sits slightly warm
        // of the primary, and pure (0,1,0) looks like a colour key rather than a screen.
        let phosphor = vec3<f32>(0.18, 1.0, 0.34);
        var nv = phosphor * l;
        // Sensor grain, scaled by DARKNESS: an intensifier is noisiest where it is working
        // hardest, so a lit doorway is clean and the shadow beside it crawls. Uniform grain
        // over the whole frame is the giveaway of a fake NV filter.
        let grain = (ign(in.clip.xy + vec2<f32>(params.exposure * 977.0, 0.0)) - 0.5);
        nv += phosphor * grain * params.nv_noise * (1.0 - clamp(l, 0.0, 1.0));
        // The eyepiece. Radius from the frame centre in uv, so it follows the aspect.
        let d = distance(in.uv, vec2<f32>(0.5, 0.5)) * 1.4142;
        nv *= 1.0 - params.nv_vignette * smoothstep(0.45, 1.0, d);
        color = mix(color, max(nv, vec3<f32>(0.0)), params.nv_strength);
    }

    color = clamp(color, vec3<f32>(0.0), vec3<f32>(1.0));
    // BOOM-006: the clip count for the auto-exposure (the picture as shown, before the HUD)
    let px = vec2<u32>(in.clip.xy);
    // SUN-EXPO: the sun disc (scene luminance > SUN_LUM, see exposure.wgsl) is always burnt out,
    // and its coverage breathes with the iris it drives; it is not counted (SUN_MASK_TM is
    // rewritten to 0.0 by WGR_EXPOSURE_SUN_MASK=0).
    if ((px.x & 3u) == 0u && (px.y & 3u) == 0u && !(SUN_MASK_TM > 0.5 && meter_lum > SUN_LUM_TM)) {
        let slot = (px.x / 4u + (px.y / 4u) * 7u) % 64u;
        atomicAdd(&clip_counts[64u + slot], 1u);
        if (max(color.r, max(color.g, color.b)) >= 0.97) { atomicAdd(&clip_counts[slot], 1u); }
    }
    if (params.encode > 0.5) {
        color = linear_to_srgb(color);
    }
    // TUNNEL-GRADE, display-referred half: the colour LUT on the encoded picture, blended by its
    // strength (Unreal ColorGradingIntensity). Half-texel inset so 0 and 1 hit texel centres.
    if (params.grade.x > 0.0) {
        let lut_in = clamp(color, vec3<f32>(0.0), vec3<f32>(1.0));
        let lut_uvw = lut_in * ((GRADE_LUT_SIZE - 1.0) / GRADE_LUT_SIZE) + vec3<f32>(0.5 / GRADE_LUT_SIZE);
        let graded = textureSampleLevel(grade_lut, bloom_samp, lut_uvw, 0.0).rgb;
        color = mix(lut_in, graded, clamp(params.grade.x, 0.0, 1.0));
    }
    // Dither in display space (~1 LSB) so smooth gradients don't band on the 8-bit
    // swapchain. in.clip.xy is the framebuffer pixel coordinate.
    color += (ign(in.clip.xy) - 0.5) / 255.0;
    // WGR_HEAT_HAZE_DEBUG: the mask over the picture (red = fire column, green = ground band)
    if (heat.params.x > 0.5 && heat.extra.y > 0.5) {
        let m = textureSampleLevel(heat_mask, bloom_samp, in.uv, 0.0).rg;
        color = mix(color, vec3<f32>(m.r, m.g, 0.0), 0.6 * clamp(max(m.r, m.g) * 4.0, 0.0, 1.0));
    }
    return vec4<f32>(color, 1.0);
}

// Opt-in screenshot diagnostic entry only. Production fs_main does not use group1.
struct PostOpticsInput {
    dims: vec4<u32>, origins: array<vec4<u32>,4>,
    request: vec4<u32>, frame: vec4<u32>, source: vec4<u32>,
};
@group(1) @binding(0) var post_meter: texture_2d<f32>;
@group(1) @binding(1) var<uniform> post_probe: PostOpticsInput;
struct PostExposureParams {enabled:f32,key:f32,min_scale:f32,max_scale:f32,rate:f32,sky_weight:f32,pad1:f32,pad2:f32};
@group(1) @binding(2) var<uniform> post_ep: PostExposureParams;
@fragment
fn fs_post_optics_probe(in: VsOut) -> @location(0) vec4<f32> {
    let pixel=u32(in.clip.x); let row=u32(in.clip.y);
    if(row<16u){
        let tile=row/4u; let channel=row%4u;
        let xy=post_probe.origins[tile].xy+vec2<u32>(pixel%5u,pixel/5u);
        let uv=(vec2<f32>(xy)+vec2<f32>(0.5))/vec2<f32>(post_probe.dims.xy);
        let hdr=textureSampleLevel(hdr_tex,hdr_samp,uv,0.0).rgb;
        let bloom=textureSampleLevel(bloom_tex,bloom_samp,uv,0.0).rgb;
        let scale=textureLoad(exposure_tex,vec2<i32>(0),0).r;
        let precurve=white_balance((hdr+bloom*params.bloom_intensity)*params.exposure*scale,params.temperature,params.tint);
        if(channel==0u){return vec4<f32>(hdr,1.0);}
        if(channel==1u){return vec4<f32>(bloom,1.0);}
        if(channel==2u){return vec4<f32>(precurve,1.0);}
        if(params.mode>0.5){return vec4<f32>(display_curve(precurve),1.0);}
        return vec4<f32>(clamp(precurve,vec3<f32>(0),vec3<f32>(1)),1.0);
    }
    if(row==16u){return vec4<f32>(textureLoad(post_meter,vec2<i32>(0),0).rg,textureLoad(exposure_tex,vec2<i32>(0),0).r,linear_white);}
    if(row==17u){return vec4<f32>(params.exposure,params.mode,params.encode,params.temperature);}
    if(row==18u){return vec4<f32>(params.tint,params.contrast,params.saturation,params.lift);}
    if(row==19u){return vec4<f32>(params.gain,params.bloom_intensity,params.bloom_threshold,params.bloom_knee);}
    if(row==20u){return vec4<f32>(params.nv_strength,params.nv_gain,params.nv_noise,params.nv_vignette);}
    if(row==21u){return vec4<f32>(desat_start,desat_strength,vec2<f32>(textureDimensions(hdr_tex)));}
    if(row==22u){return vec4<f32>(post_probe.request);}
    if(row==23u){return vec4<f32>(post_probe.frame);}
    if(row==24u){return vec4<f32>(post_probe.source);}
    if(row==25u){return vec4<f32>(post_ep.enabled,post_ep.key,post_ep.min_scale,post_ep.max_scale);}
    if(row==26u){return vec4<f32>(post_ep.rate,post_ep.sky_weight,post_ep.pad1,post_ep.pad2);}
    return vec4<f32>(vec2<f32>(textureDimensions(bloom_tex)),vec2<f32>(post_probe.dims.xy));
}
