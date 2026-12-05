// VBS1R-THERMAL (WGR_THERMAL): the thermal imager's display, drawn over the tonemapped frame (it
// replaces the picture; the HUD comes after). Reads the heat (thermal_heat.wgsl), the HDR frame for
// the surface's material and the final depth for the first-person weapon / cockpit.
//
// After VBS1 Remastered's TI shader (GPL-3.0-or-later, 4023860): the picture is heat, not light; the
// gain puts the ground's mean at mid grey and its spread across the display with a soft shoulder over
// the hot end; local contrast at two scales, edge-preserving, the way uncooled imager cores enhance
// detail; contrast fading with range (LWIR goes through haze far better than light); the sky the
// coldest thing, even; the detector's temporal noise and fixed pattern last; white hot or black hot.

struct Params {
    inv_view_proj: mat4x4<f32>, // camera-relative, reversed-Z (the final depth)
    mode: vec4<f32>,            // x 1 white hot / 2 black hot, y ambient heat, z day 0..1, w time (s)
    extra: vec4<f32>,           // x weapon near limit (m), y exposure, z 1 = linear (sRGB) target, w 0
    size: vec4<f32>,            // heat texel size xy, output pixel size zw
};

@group(0) @binding(0) var<uniform> p: Params;
@group(0) @binding(1) var hdr_tex: texture_2d<f32>;
@group(0) @binding(2) var heat_tex: texture_2d<f32>;
@group(0) @binding(3) var samp: sampler;
@group(0) @binding(4) var depth_tex: texture_depth_2d;
@group(0) @binding(5) var exposure_tex: texture_2d<f32>;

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

fn hash12(q: vec2<f32>) -> f32 {
    var p3 = fract(vec3<f32>(q.x, q.y, q.x) * 0.1031);
    p3 += dot(p3, vec3<f32>(p3.y, p3.z, p3.x) + vec3<f32>(33.33));
    return fract((p3.x + p3.y) * p3.z);
}

fn unproject(ndc: vec3<f32>) -> vec3<f32> {
    let h = p.inv_view_proj * vec4<f32>(ndc, 1.0);
    let w = select(h.w, select(-1.0e-20, 1.0e-20, h.w >= 0.0), abs(h.w) < 1.0e-20);
    return h.xyz / w;
}

@fragment
fn fs_display(in: VsOut) -> @location(0) vec4<f32> {
    let uv = in.uv;
    let amb = p.mode.y;
    let day = clamp(p.mode.z, 0.0, 1.0);
    let black_hot = p.mode.x > 1.5;
    let hs = textureSampleLevel(heat_tex, samp, uv, 0.0);
    var h = hs.x;
    let dist_km = hs.y;
    let sky = dist_km > 9.0;

    // the surface's material, from its colour: plants (green) are cooler than bare ground, a sunlit
    // face warmer than one in shade -- light only where the sun is up, and less on hot bodies
    let auto_exp = textureLoad(exposure_tex, vec2<i32>(0, 0), 0).r;
    let hdims = vec2<i32>(textureDimensions(hdr_tex));
    let hpx = clamp(vec2<i32>(uv * vec2<f32>(hdims)), vec2<i32>(0), hdims - vec2<i32>(1));
    let rgb = max(textureLoad(hdr_tex, hpx, 0).rgb, vec3<f32>(0.0)) * p.extra.y * auto_exp;
    let lum = dot(rgb, vec3<f32>(0.2126, 0.7152, 0.0722));
    let lit = lum / (1.0 + lum);
    let green = clamp((rgb.g - 0.5 * (rgb.r + rgb.b)) / max(lum, 0.02) * 2.0, 0.0, 1.0);

    // the first-person weapon or the cockpit (the final depth holds only them): warm steel and cloth
    let ddims = vec2<i32>(textureDimensions(depth_tex));
    let dpx = clamp(vec2<i32>(uv * vec2<f32>(ddims)), vec2<i32>(0), ddims - vec2<i32>(1));
    let fd = textureLoad(depth_tex, dpx, 0);
    var near = false;
    if (fd > 0.0) {
        let ndc = vec2<f32>(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0);
        let q = unproject(vec3<f32>(ndc, 1.0 - fd));
        near = length(q) < p.extra.x;
    }
    if (near) {
        h = amb + 0.07 + 0.05 * (lit - 0.4);
    } else if (!sky) {
        let hot = smoothstep(amb + 0.12, amb + 0.30, h);
        h += (1.0 - hot) * (day * 0.05 * (lit - 0.35) - green * (0.025 * day + 0.015 * (1.0 - day))
                            + 0.012 * (lit - 0.35));
    }

    // local contrast: this texel against an edge-preserving mean at ~3 and ~10 detector cells
    let ts = p.size.xy;
    if (!sky && !near) {
        var hb = 0.0;
        var wb = 0.0;
        var hm = 0.0;
        var wm = 0.0;
        for (var i = 0; i < 8; i = i + 1) {
            let a = f32(i) * 0.7853982 + 0.39;
            let dir = vec2<f32>(cos(a), sin(a)) * ts;
            let s1 = textureSampleLevel(heat_tex, samp, uv + dir * 1.5, 0.0);
            let d1 = (s1.x - h) / 0.03;
            let w1 = select(0.0, exp(-d1 * d1), s1.y < 9.0);
            hb += s1.x * w1;
            wb += w1;
            let s2 = textureSampleLevel(heat_tex, samp, uv + vec2<f32>(-dir.y, dir.x) * 5.0, 0.0);
            let d2 = (s2.x - h) / 0.08;
            let w2 = select(0.0, exp(-d2 * d2), s2.y < 9.0);
            hm += s2.x * w2;
            wm += w2;
        }
        var detail = 0.0;
        if (wb > 0.05) {
            detail += clamp(h - hb / wb, -0.025, 0.025) * 1.3;
        }
        if (wm > 0.05) {
            detail += clamp(h - hm / wm, -0.05, 0.05) * 0.5;
        }
        h += detail;
    }

    // the gain: the ground's mean (the ambient model) at mid grey, its spread across the display
    let level = amb + 0.04 + select(0.0, 0.01, !black_hot);
    let span = mix(0.20, 0.30, day);
    var t = 0.47 + (h - level) / span;
    // a soft shoulder over the hot end: an engine, a man up close keep their gradation
    if (t > 0.7) {
        t = 0.7 + 0.3 * (1.0 - exp(-(t - 0.7) / 0.3));
    }
    t = clamp(t, 0.0, 1.0);
    // with range the picture fades towards the ground's grey (the air between is about its temperature)
    if (!near) {
        let atten = 1.0 - exp(-dist_km / 4.0);
        t = mix(t, select(0.43, 0.47, black_hot), atten * 0.8);
    }
    if (sky) {
        t = 0.015;
    }
    // the detector: temporal noise (NETD, most on the mid tones) and a faint fixed column pattern
    let px = floor(uv / max(p.size.zw, vec2<f32>(1.0e-6)));
    let frame = floor(p.mode.w * 30.0);
    let n = hash12(px + vec2<f32>(frame * 7.13, frame * 3.71));
    let fpn = (hash12(vec2<f32>(px.x, 17.0)) - 0.5) * 0.012 + (hash12(px + vec2<f32>(91.0, 37.0)) - 0.5) * 0.008;
    t = clamp(t + ((n - 0.5) * 0.035 + fpn) * (0.45 + 0.55 * smoothstep(0.0, 0.3, t)), 0.0, 1.0);
    if (black_hot) {
        t = 1.0 - t;
    }
    // the optics' fall-off towards the edge of the field
    let r = length((uv - vec2<f32>(0.5)) * vec2<f32>(2.0));
    t *= 1.0 - 0.14 * smoothstep(0.7, 1.4, r);
    var out = vec3<f32>(t);
    if (p.extra.z > 0.5) {
        // an sRGB target encodes on store: hand it linear
        out = pow(out, vec3<f32>(2.2));
    }
    return vec4<f32>(out, 1.0);
}
