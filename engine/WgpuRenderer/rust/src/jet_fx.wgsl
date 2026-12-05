// JET-FX (WGR_JET_FX): what a fast jet does to the air round it, as thin volumes integrated
// along the view ray -- the afterburner flame with its shock diamonds, the condensation cloud
// near the speed of sound, the vapour over the wings and in the tip vortices in a hard pull, and
// the contrail high up.
//
// Ported from SmartImposter (MIT) shaders/aircraft.glsl (craftVolumes, tubeDepth, contrailDepth),
// see THIRD_PARTY_NOTICES.md 1.11. Tubes (flame, vortex cores, trail) are Gaussian in section and
// integrated EXACTLY (tubeDepth), so there is no march for them; the two clouds march in the
// aircraft's own frame (x right, y up, z AFT, metres of a 15 m fighter: `scale` stretches the
// frame to the airframe at hand).
//
// One full-screen pass, premultiplied over the HDR scene (dst * T + add), stopped at the scene
// depth. Recorded only while a jet that has anything to show is in range.

struct Jet {
    a: vec4<f32>, // xyz = aircraft centre, camera-relative (m), w = scale (airframe length / 15 m)
    b: vec4<f32>, // xyz = right, w = afterburner 0..1
    c: vec4<f32>, // xyz = up, w = vapour cone 0..1
    d: vec4<f32>, // xyz = forward (nose), w = wing vapour 0..1
    e: vec4<f32>, // xyz = unit velocity, w = speed (m/s)
    f: vec4<f32>, // x = nozzle aft of the centre (m), y = nozzle height (m), z = throttle 0..1, w = clock (s)
    g: vec4<f32>, // x = trail point count, y = wing half span (m), zw = unused
    h: vec4<f32>, // x = contrail optical gain (0 = none), y = first trail point index
};

struct Params {
    inv_view_proj: mat4x4<f32>, // camera-relative, forward infinite-far
    sun_dir: vec4<f32>,         // xyz = unit direction to the sun
    sun_light: vec4<f32>,       // rgb = light a white vapour sends back from the sun
    sky_light: vec4<f32>,       // rgb = ... from the sky; w = flame gain (emissive scale)
    info: vec4<f32>,            // x = jet count, y = trail points per jet, zw unused
    // effect switches: x = flame, y = cone, z = wing + vortices, w = contrail (0 or 1)
    sw: vec4<f32>,
    jets: array<Jet, 4>,
};

struct TrailPoint {
    pos: vec4<f32>, // xyz camera-relative, w = age (s)
    cov: vec4<f32>, // x = coverage 0..1
};

@group(0) @binding(0) var<uniform> p: Params;
@group(0) @binding(1) var depth_tex: texture_depth_2d;
@group(0) @binding(2) var<storage, read> trail: array<TrailPoint>;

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

// Same convention as tunnel_haze.wgsl: near plane = ndc.z 0, a stored reversed depth d sits at 1 - d.
fn unproject(ndc: vec3<f32>) -> vec3<f32> {
    let h = p.inv_view_proj * vec4<f32>(ndc, 1.0);
    let w = select(h.w, select(-1.0e-20, 1.0e-20, h.w >= 0.0), abs(h.w) < 1.0e-20);
    return h.xyz / w;
}

fn erf_a(x: f32) -> f32 {
    let a = abs(x);
    if (a < 0.5) {
        return 1.1283792 * x * (1.0 - x * x * (0.33333333 - 0.1 * x * x));
    }
    let t = 1.0 / (1.0 + 0.3275911 * a);
    let y = 1.0 - (((((1.061405429 * t - 1.453152027) * t) + 1.421413741) * t - 0.284496736) * t + 0.254829592) * t * exp(-a * a);
    return select(y, -y, x < 0.0);
}

// The integral of exp(-d^2 / R^2) along ro + rd t, t in [0, tmax], d the distance to the axis a..b:
// the depth of a tube of Gaussian section, over the stretch of the ray abreast of it.
fn tube_depth(ro: vec3<f32>, rd: vec3<f32>, tmax: f32, a: vec3<f32>, b: vec3<f32>, r: f32) -> f32 {
    let ab = b - a;
    let len = length(ab);
    if (len < 1.0e-4) {
        return 0.0;
    }
    let u = ab / len;
    let c = dot(rd, u);
    let s2 = max(1.0 - c * c, 1.0e-8);
    let w = ro - a;
    let wr = dot(w, rd);
    let wu = dot(w, u);
    let t0 = (c * wu - wr) / s2; // where the ray passes closest to the axis
    let off = w + rd * t0 - u * (wu + c * t0);
    let d2 = dot(off, off) / (r * r);
    if (d2 > 16.0) {
        return 0.0;
    }
    var ta = 0.0;
    var tb = tmax;
    if (abs(c) > 1.0e-5) {
        let t1 = -wu / c;
        let t2 = (len - wu) / c;
        ta = max(ta, min(t1, t2));
        tb = min(tb, max(t1, t2));
    } else if (wu < 0.0 || wu > len) {
        return 0.0;
    }
    if (tb <= ta) {
        return 0.0;
    }
    let k = sqrt(s2) / r;
    return exp(-d2) * 0.8862269 / k * (erf_a((tb - t0) * k) - erf_a((ta - t0) * k));
}

// the slab lo <= o + d t <= hi: narrows (t0, t1)
fn slab_clip(o: f32, d: f32, lo: f32, hi: f32, t0: ptr<function, f32>, t1: ptr<function, f32>) {
    if (abs(d) < 1.0e-6) {
        if (o < lo || o > hi) {
            *t1 = -1.0;
        }
        return;
    }
    let a = (lo - o) / d;
    let b = (hi - o) / d;
    *t0 = max(*t0, min(a, b));
    *t1 = min(*t1, max(a, b));
}

fn hash3(q: vec3<f32>) -> f32 {
    var x = fract(q * 0.3183099 + vec3<f32>(0.1, 0.2, 0.3));
    x = x * 17.0;
    return fract(x.x * x.y * x.z * (x.x + x.y + x.z));
}

// value noise 0..1 (SI's gradient noise stand-in)
fn vnoise(x: vec3<f32>) -> f32 {
    let i = floor(x);
    let f = fract(x);
    let u = f * f * (3.0 - 2.0 * f);
    let n000 = hash3(i);
    let n100 = hash3(i + vec3<f32>(1.0, 0.0, 0.0));
    let n010 = hash3(i + vec3<f32>(0.0, 1.0, 0.0));
    let n110 = hash3(i + vec3<f32>(1.0, 1.0, 0.0));
    let n001 = hash3(i + vec3<f32>(0.0, 0.0, 1.0));
    let n101 = hash3(i + vec3<f32>(1.0, 0.0, 1.0));
    let n011 = hash3(i + vec3<f32>(0.0, 1.0, 1.0));
    let n111 = hash3(i + vec3<f32>(1.0, 1.0, 1.0));
    return mix(mix(mix(n000, n100, u.x), mix(n010, n110, u.x), u.y),
               mix(mix(n001, n101, u.x), mix(n011, n111, u.x), u.y), u.z);
}

// accumulate: add (rgb) and T (what of the scene behind still shows)
struct Acc {
    add: vec3<f32>,
    t: f32,
};

fn volumes_for(j: u32, org: vec3<f32>, dir: vec3<f32>, tmax_w: f32, jitter: f32, acc: ptr<function, Acc>) {
    let jet = p.jets[j];
    let s = max(jet.a.w, 0.05);
    let rgt = jet.b.xyz;
    let up = jet.c.xyz;
    let fwd = jet.d.xyz;
    let ctr = jet.a.xyz;
    // ray in the aircraft's frame, in units of its 15 m fighter (x right, y up, z aft)
    let rel = org - ctr;
    let ro = vec3<f32>(dot(rel, rgt), dot(rel, up), -dot(rel, fwd)) / s;
    let rd = vec3<f32>(dot(dir, rgt), dot(dir, up), -dot(dir, fwd));
    let tmax = tmax_w / s;
    // (all of it lies within 80 m of a 15 m fighter)
    let bq = dot(ro, rd);
    let cq = dot(ro, ro) - 6400.0;
    let in_rng = !(cq > 0.0 && (bq > 0.0 || bq * bq < cq));
    let vel_dir = jet.e.xyz;
    let flow = normalize(vec3<f32>(dot(-vel_dir, rgt), dot(-vel_dir, up), -dot(-vel_dir, fwd)));
    let tm = jet.f.w;
    let lc_sun = p.sun_light.xyz;
    let lc_sky = p.sky_light.xyz;
    let lc = lc_sun + lc_sky;
    let sun_m = vec3<f32>(dot(p.sun_dir.xyz, rgt), dot(p.sun_dir.xyz, up), -dot(p.sun_dir.xyz, fwd));
    var add = vec3<f32>(0.0);
    var T = 1.0;

    let cone = select(0.0, jet.c.w * p.sw.y, in_rng);
    let wing = select(0.0, jet.d.w * p.sw.z, in_rng);
    if (cone > 0.01) {
        // a thin ragged veil in the shape of a cone, open at the front, widening aft, ending sharply at the shock
        let Z0 = -1.6;
        let Z1 = 2.7;
        var t0 = 0.0;
        var t1 = tmax;
        slab_clip(ro.z, rd.z, Z0, Z1 + 0.25, &t0, &t1);
        slab_clip(ro.x, rd.x, -4.2, 4.2, &t0, &t1);
        slab_clip(ro.y, rd.y, -4.0, 4.4, &t0, &t1);
        if (t1 > t0) {
            let n = 28;
            let ds = (t1 - t0) / f32(n);
            let flick = 0.75 + 0.25 * sin(tm * 31.0) * sin(tm * 12.7 + 1.3);
            for (var i = 0; i < n; i = i + 1) {
                let pp = ro + rd * (t0 + (f32(i) + jitter) * ds);
                let q = pp.xy - vec2<f32>(0.0, 0.2);
                let z = pp.z - Z0;
                let r = length(q);
                let rc = 0.55 + 0.62 * z;
                let w = 0.10 + 0.07 * z;
                let shell = exp(-(r - rc) * (r - rc) / (w * w));
                let np = vec3<f32>(atan2(q.y, q.x) * 2.2, r * 1.5, pp.z * 0.9 - tm * 26.0);
                let n1 = vnoise(np);
                let n2 = vnoise(np * 3.1 + 7.0);
                let wisp = smoothstep(0.30, 0.72, 0.65 * n1 + 0.35 * n2);
                let back = Z1 - Z0 + 0.55 * (n1 - 0.5) + 0.2 * (n2 - 0.5);
                let along = smoothstep(0.0, 2.2, z) * (1.0 - smoothstep(back - 0.18, back, z));
                let top = 0.55 + 0.45 * smoothstep(-0.6, 0.8, q.y / max(r, 0.2));
                let clear = smoothstep(0.85, 1.5, r) * smoothstep(0.12, 0.5, abs(q.y - 0.04) + 0.25 * step(4.8, abs(pp.x)));
                let dens = cone * flick * shell * wisp * along * top * clear;
                let a = 1.0 - exp(-dens * 0.9 * ds);
                let to_sun = smoothstep(-0.5, 0.8, dot(normalize(vec3<f32>(q, -0.4 * r)), sun_m));
                var colr = lc_sun * (0.15 + 1.05 * to_sun) + lc_sky * (1.9 - 1.1 * to_sun);
                let edge = abs(r - rc) / w;
                let fringe = 0.5 + 0.5 * cos(6.2831853 * (0.55 * edge + 0.25 * n2 + vec3<f32>(0.0, 0.33, 0.67)));
                colr = colr * mix(vec3<f32>(1.0), 0.35 + 1.3 * fringe, 0.85 * smoothstep(0.3, 1.2, edge));
                add += T * colr * a;
                T *= 1.0 - a;
            }
        }
    }
    if (wing > 0.01) {
        // the sheet of mist on the upper surface, in streaks along the flow, torn at its edges
        var t0 = 0.0;
        var t1 = tmax;
        slab_clip(ro.y, rd.y, 0.02, 1.0, &t0, &t1);
        slab_clip(ro.x, rd.x, -4.7, 4.7, &t0, &t1);
        slab_clip(ro.z, rd.z, -2.6, 2.9, &t0, &t1);
        if (t1 > t0) {
            let n = 16;
            let ds = (t1 - t0) / f32(n);
            for (var i = 0; i < n; i = i + 1) {
                let pp = ro + rd * (t0 + (f32(i) + jitter) * ds);
                let ax = abs(pp.x);
                let le = -2.71 + 0.839 * ax;
                let plan = smoothstep(le + 0.1, le + 0.9, pp.z) * smoothstep(2.6, 1.6, pp.z) * smoothstep(0.8, 1.4, ax) * smoothstep(4.7, 4.2, ax);
                let thick = 0.10 + 0.22 * wing * smoothstep(le, 2.3, pp.z);
                let np = vec3<f32>(pp.x * 4.5, pp.y * 6.0, pp.z * 0.7 - tm * 30.0);
                let streak = smoothstep(0.42, 0.80, 0.6 * vnoise(np) + 0.4 * vnoise(np * 2.7 + 3.0));
                let dens = wing * plan * exp(-max(pp.y - 0.06, 0.0) / thick) * streak;
                let a = 1.0 - exp(-dens * 0.38 * ds);
                add += T * lc * a;
                T *= 1.0 - a;
            }
        }
        // the vortex cores: from the wing tips, and from the strakes over the wings
        var od = 0.0;
        for (var k = 0; k < 2; k = k + 1) {
            let sg = select(-1.0, 1.0, k == 1);
            let tip = vec3<f32>(sg * 4.75, 0.04, 2.1);
            od += tube_depth(ro, rd, tmax, tip, tip + flow * 8.0, 0.045) * 1.6;
            od += tube_depth(ro, rd, tmax, tip + flow * 8.0, tip + flow * 28.0, 0.08) * 0.5;
            od += tube_depth(ro, rd, tmax, tip + flow * 28.0, tip + flow * 60.0, 0.16) * 0.12;
            od += tube_depth(ro, rd, tmax, vec3<f32>(sg * 1.0, 0.35, -2.6), vec3<f32>(sg * 1.75, 0.95, 2.8), 0.2) * 0.5;
        }
        let a = 1.0 - exp(-od * 1.3 * wing);
        add += T * lc * a;
        T *= 1.0 - a;
    }

    // the afterburner: ten stretches of flame along the jet, every other one a shock diamond
    let ab = select(0.0, jet.b.w * p.sw.x, in_rng);
    if (ab > 0.01) {
        let noz = vec3<f32>(0.0, jet.f.y / s, jet.f.x / s);
        let axis = normalize(vec3<f32>(0.0, 0.0, 1.0) + 0.25 * flow);
        let len = 2.5 + 6.5 * ab;
        var sum = vec3<f32>(0.0);
        var od = 0.0;
        for (var k = 0; k < 10; k = k + 1) {
            let sk = (f32(k) + 0.5) / 10.0;
            var o = tube_depth(ro, rd, tmax, noz + axis * (len * f32(k) / 10.0), noz + axis * (len * f32(k + 1) / 10.0), mix(0.30, 0.10, sk));
            o *= pow(1.0 - sk, 1.3) * select(0.4, 1.0, (k & 1) == 0);
            sum += o * mix(vec3<f32>(1.0, 0.36, 0.08), vec3<f32>(0.95, 0.70, 0.62), pow(1.0 - sk, 3.0));
            od += o;
        }
        if (od > 1.0e-4) {
            add += T * sum / od * (1.0 - exp(-0.9 * od)) * (0.5 + 2.0 * ab) * p.sky_light.w;
            // the glow is emitted, the scene behind it is thinned a little
            T *= exp(-0.25 * od);
        }
    }

    // the condensation trail behind the engine: world frame, spread about a metre a second
    if (p.sw.w > 0.5 && jet.h.x > 0.01) {
        let n0 = u32(jet.h.y);
        let cnt = u32(jet.g.x);
        var tod = 0.0;
        for (var i = 0u; i + 1u < cnt; i = i + 1u) {
            let pa = trail[n0 + i];
            let pb = trail[n0 + i + 1u];
            let cv = 0.5 * (pa.cov.x + pb.cov.x);
            if (cv <= 0.002) {
                continue;
            }
            let age = 0.5 * (pa.pos.w + pb.pos.w);
            let rr = 1.0 + 0.9 * age;
            tod += cv * 0.75 / pow(rr, 1.3) * smoothstep(95.0, 55.0, age)
                * tube_depth(org, dir, tmax_w, pa.pos.xyz, pb.pos.xyz, rr);
        }
        let a = 1.0 - exp(-tod * jet.h.x);
        add += T * lc * a;
        T *= 1.0 - a;
    }

    (*acc).add += (*acc).t * add;
    (*acc).t *= T;
}

@fragment
fn fs_jet(in: VsOut) -> @location(0) vec4<f32> {
    let dims = vec2<i32>(textureDimensions(depth_tex));
    let px = clamp(vec2<i32>(in.clip.xy), vec2<i32>(0), dims - vec2<i32>(1));
    let ndc_xy = vec2<f32>(in.uv.x * 2.0 - 1.0, 1.0 - in.uv.y * 2.0);
    let d = textureLoad(depth_tex, px, 0);
    let near_p = unproject(vec3<f32>(ndc_xy, 0.0));
    let near_len = length(near_p);
    if (!(near_len > 1.0e-12) || !(near_len < 1.0e30)) {
        return vec4<f32>(0.0, 0.0, 0.0, 1.0);
    }
    let dir = near_p / near_len;
    var tmax = 1.0e6;
    if (d > 0.0) {
        tmax = length(unproject(vec3<f32>(ndc_xy, 1.0 - d)));
    }
    // a per-pixel dither in [0,1) so the marches do not band
    let jitter = fract(52.9829189 * fract(dot(in.clip.xy, vec2<f32>(0.06711056, 0.00583715))));
    var acc: Acc;
    acc.add = vec3<f32>(0.0);
    acc.t = 1.0;
    let n = u32(min(p.info.x, 4.0));
    for (var j = 0u; j < n; j = j + 1u) {
        volumes_for(j, vec3<f32>(0.0), dir, tmax, jitter, &acc);
    }
    // NaN / Inf never reach the frame
    let ok = all(abs(acc.add) < vec3<f32>(1.0e6)) && acc.t >= 0.0 && acc.t <= 1.0;
    if (!ok) {
        return vec4<f32>(0.0, 0.0, 0.0, 1.0);
    }
    return vec4<f32>(acc.add, acc.t);
}
