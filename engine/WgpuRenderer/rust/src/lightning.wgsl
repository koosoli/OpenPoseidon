// LIGHTNING-002: the lightning channel, drawn additively into the linear HDR scene after the cloud
// composite (so it hangs in front of the sky and the deck behind it) and before bloom / exposure /
// the tonemap (so the core blooms and the glow is real light, not a sprite).
//
// One instance per channel segment, six vertices each: a quad round the segment, facing the camera,
// expanded in SCREEN space. A lightning channel is a few centimetres thick and its luminous sheath a
// few metres; at 2 km a pixel is ~2.5 m, so the physical width is sub-pixel almost everywhere. The
// quad is therefore never thinner than `min_px` (no shimmering, no gaps in the channel), and the
// core's radiance falls in proportion when it had to be widened -- the energy a pixel collects stays
// about what the physical line would have given it.
//
// Depth: tested in the fragment against the RESOLVED scene depth (reversed-Z, 0 = sky), so a hill or
// a house in front cuts the bolt off; no depth attachment, so the pass works at any MSAA count.
// Rain and haze: the channel is extinguished over its distance (Koschmieder: contrast falls to 2% at
// the visibility), and in rain its glow is wider (forward scattering off the drops).

struct Uniforms {
    vp: mat4x4<f32>,       // camera-relative world -> clip (forward z)
    ivp: mat4x4<f32>,      // its inverse (for the scene depth)
    view: vec4<f32>,       // x, y = target size (px), z = focal length (px), w = rain 0..1
    look: vec4<f32>,       // x = core gain, y = glow gain, z = min half-width (px), w = visibility (m)
};

@group(0) @binding(0) var<uniform> u: Uniforms;
@group(0) @binding(1) var scene_depth: texture_depth_2d;

struct SegIn {
    @location(0) a_w: vec4<f32>, // camera-relative a, width
    @location(1) b_b: vec4<f32>, // camera-relative b, brightness
};

struct VsOut {
    @builtin(position) clip: vec4<f32>,
    @location(0) across: f32,     // -1..1 across the quad
    @location(1) core_frac: f32,  // the core's half-width as a fraction of the quad's
    @location(2) radiance: f32,
    @location(3) rel: vec3<f32>,  // camera-relative position
};

@vertex
fn vs_main(@builtin(vertex_index) vi: u32, s: SegIn) -> VsOut {
    // 0,1,2 / 2,1,3 -> (end, side)
    var ends = array<f32, 6>(0.0, 0.0, 1.0, 1.0, 0.0, 1.0);
    var sides = array<f32, 6>(-1.0, 1.0, -1.0, -1.0, 1.0, 1.0);
    let e = ends[vi];
    let side = sides[vi];
    let pa = s.a_w.xyz;
    let pb = s.b_b.xyz;
    let p = mix(pa, pb, e);
    let ca = u.vp * vec4<f32>(pa, 1.0);
    let cb = u.vp * vec4<f32>(pb, 1.0);
    let c = select(ca, cb, e > 0.5);
    var out: VsOut;
    let w = max(c.w, 0.05);
    // screen-space direction of the segment, and its perpendicular
    let sa = ca.xy / max(ca.w, 0.05) * u.view.xy * 0.5;
    let sb = cb.xy / max(cb.w, 0.05) * u.view.xy * 0.5;
    var dir = sb - sa;
    if (dot(dir, dir) < 1e-6) {
        dir = vec2<f32>(0.0, 1.0);
    }
    let perp = normalize(vec2<f32>(-dir.y, dir.x));
    let dist = length(p);
    // physical half-widths (m): the luminous glow round the channel, and its white-hot core. Rain
    // spreads the glow (forward scattering off the drops).
    let glow_m = 4.0 * s.a_w.w * (1.0 + 2.0 * u.view.w);
    let core_m = 0.35 * s.a_w.w;
    let to_px = u.view.z / max(dist, 1.0);
    let min_px = u.look.z;
    let glow_px = max(glow_m * to_px, min_px * 3.0);
    let core_px = max(core_m * to_px, min_px * 0.5);
    // widened core: its radiance falls with the widening (energy per pixel kept), but not below a
    // floor, or a distant bolt would vanish into the glow
    let widen = clamp((core_m * to_px) / core_px, 0.12, 1.0);
    let off = perp * (side * glow_px) / (u.view.xy * 0.5) * w;
    out.clip = vec4<f32>(c.xy + off, c.z, c.w);
    out.across = side;
    out.core_frac = clamp(core_px / glow_px, 0.02, 1.0);
    out.radiance = s.b_b.w * mix(1.0, widen, 0.85);
    out.rel = p;
    return out;
}

@fragment
fn fs_main(in: VsOut) -> @location(0) vec4<f32> {
    let dist = length(in.rel);
    // the scene in front?
    let dd = vec2<f32>(textureDimensions(scene_depth));
    let px = vec2<i32>(clamp(in.clip.xy / u.view.xy * dd, vec2<f32>(0.0), dd - vec2<f32>(1.0)));
    let d = textureLoad(scene_depth, px, 0);
    if (d > 0.0) {
        let ndc = vec2<f32>(in.clip.x / u.view.x * 2.0 - 1.0, 1.0 - in.clip.y / u.view.y * 2.0);
        let wh = u.ivp * vec4<f32>(ndc, 1.0 - d, 1.0);
        let scene_dist = length(wh.xyz / wh.w);
        if (dist > scene_dist * 1.002 + 0.5) {
            discard;
        }
    }
    let x = abs(in.across);
    let c = x / max(in.core_frac, 1e-3);
    let core = exp(-c * c * 2.0);
    let glow = exp(-x * 4.0) * (1.0 - x);
    // bluish white: a return stroke's spectrum is dominated by ionised nitrogen and hydrogen lines
    let tint = vec3<f32>(0.86, 0.9, 1.0);
    let ext = exp(-3.9 * dist / max(u.look.w, 100.0));
    let rad = in.radiance * ext * (u.look.x * core + u.look.y * glow);
    return vec4<f32>(tint * rad, 0.0);
}
