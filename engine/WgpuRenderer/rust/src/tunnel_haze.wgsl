// TUNNEL-HAZE (owner 2026-11-09: the Fab tunnel should look like its Unreal reference shots --
// a warm veil around every lamp, the far end of a corridor lost in haze, the darks lifted by it).
//
// One full-screen pass with the camera underground. Analytic, no froxels, no march:
//  * a homogeneous medium of extinction sigma between the eye and the first surface (depth
//    buffer), which dims what is behind it (blend dst * transmittance) and adds a faint ambient
//    in-scatter `haze * (1 - T)`;
//  * single scattering of the N nearest lamps, in closed form. For a point light of intensity I
//    (irradiance I/d^2) and a view ray x(t) = t*dir, with t0 the ray parameter closest to the
//    light and h the distance there, the in-scattered radiance is
//        sigma/(4 pi) * I * Int_0^T dt / (h^2 + (t - t0)^2)
//      = sigma/(4 pi) * I / h * (atan((T - t0)/h) + atan(t0/h)),
//    taken with the extinction at t0 (exp(-sigma * clamp(t0, 0, T))). A spot is weighted by its
//    cone at the closest point, every light by Unreal's window over its own reach.
// Lamps behind a wall leak only where the ray passes close to them in front of the wall; the
// depth clamp at T removes everything behind the first surface.

struct Params {
    inv_view_proj: mat4x4<f32>, // camera-relative (translation-free)
    cam_pos: vec4<f32>,         // xyz absolute camera position, w = underground factor (0..1)
    haze: vec4<f32>,            // rgb ambient in-scatter colour (linear), w = extinction sigma (1/m)
    tune: vec4<f32>,            // x veil gain, y max distance (m), z light count, w veil cap per lamp (0 = none)
};

struct HazeLight {
    pos: vec4<f32>,  // xyz absolute, w = core radius (start attenuation)
    col: vec4<f32>,  // rgb linear colour, w = reach (m)
    axis: vec4<f32>, // xyz beam axis (unit), w = cos^2 of the outer half-angle; 0 = point light
    src: vec4<f32>,  // LAMP-CORE: x = emitter radius / core (1 = today's flat core), yzw unused
};

@group(0) @binding(0) var<uniform> p: Params;
@group(0) @binding(1) var depth_tex: texture_depth_2d;
@group(0) @binding(2) var<storage, read> lamps: array<HazeLight>;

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

const INV_4PI: f32 = 0.07957747;

// `inv_view_proj` inverts the FORWARD infinite-far projection (EngineWgpu.cpp: z_view = near ->
// ndc.z 0, z_view = inf -> ndc.z 1; the vertex shaders' reverse_z() flips it for the depth
// buffer). So the near plane is ndc.z = 0, a stored (reversed) depth d unprojects at 1 - d, and
// ndc.z = 1 is the point at infinity, where h.w is EXACTLY 0.
//
// 11.11. black-tunnel bug: this pass unprojected its "near" point at ndc.z = 1 (h.w == 0, so
// xyz / 0 = inf and normalize(inf) = NaN for every pixel) and the depth at d instead of 1 - d.
// With one lamp in range the NaN ray made the veil NaN, and NaN * veil_gain(0) is still NaN,
// so the blend wrote NaN over the whole frame whatever the medium's settings.
// The w guard keeps a degenerate camera finite (the caller additionally sanitises the result).
fn unproject(ndc: vec3<f32>) -> vec3<f32> {
    let h = p.inv_view_proj * vec4<f32>(ndc, 1.0);
    let w = select(h.w, select(-1.0e-20, 1.0e-20, h.w >= 0.0), abs(h.w) < 1.0e-20);
    return h.xyz / w;
}

fn finite3(v: vec3<f32>) -> bool {
    // NaN fails every comparison; Inf fails the bound.
    return all(abs(v) <= vec3<f32>(3.0e38));
}

@fragment
fn fs_haze(in: VsOut) -> @location(0) vec4<f32> {
    let dims = vec2<i32>(textureDimensions(depth_tex));
    let px = clamp(vec2<i32>(in.clip.xy), vec2<i32>(0), dims - vec2<i32>(1));
    let ndc_xy = vec2<f32>(in.uv.x * 2.0 - 1.0, 1.0 - in.uv.y * 2.0);
    // Stored depth is reversed Z: 1 at the near plane, 0 for sky / nothing drawn. The matrix is
    // forward (see unproject), so the near plane is ndc.z = 0 and a depth d sits at 1 - d.
    let near_p = unproject(vec3<f32>(ndc_xy, 0.0));
    let near_len = length(near_p);
    if (!finite3(near_p) || !(near_len > 1.0e-12)) {
        return vec4<f32>(0.0, 0.0, 0.0, 1.0); // degenerate camera: leave the scene untouched
    }
    let dir = near_p / near_len;
    let d = textureLoad(depth_tex, px, 0);
    var t_max = max(p.tune.y, 0.0);
    if (d > 0.0) {
        let hit_len = length(unproject(vec3<f32>(ndc_xy, 1.0 - d)));
        // NaN compares false, so a broken hit keeps the max distance instead of poisoning min().
        if (hit_len >= 0.0) {
            t_max = min(hit_len, t_max);
        }
    }
    let u = clamp(p.cam_pos.w, 0.0, 1.0);
    let sigma = max(p.haze.w, 0.0) * u;
    if (sigma <= 0.0) {
        return vec4<f32>(0.0, 0.0, 0.0, 1.0);
    }
    let trans = exp(-sigma * t_max);
    var light = p.haze.rgb * u * (1.0 - trans);

    let n = u32(clamp(p.tune.z, 0.0, 32.0));
    var veil = vec3<f32>(0.0);
    for (var i = 0u; i < n; i = i + 1u) {
        let l = lamps[i];
        let lp = l.pos.xyz - p.cam_pos.xyz; // light, camera-relative
        let t0 = dot(lp, dir);
        let core = max(l.pos.w, 0.05);
        let h2 = max(dot(lp, lp) - t0 * t0, 0.0);
        // Inside the bulb the integrand is flat (the engine's own flat core), so the closest
        // approach is never taken nearer than half the core: no singularity at the lamp.
        // LAMP-CORE: half the EMITTER's radius (src.x * core; src.x = 1 is the old guard), so the
        // veil of a small-source lamp concentrates near it like its pool does. The intensity
        // below stays col * core^2.
        let r_src = max(core * l.src.x, 0.01);
        let h = sqrt(max(h2, 0.25 * r_src * r_src));
        let reach = max(l.col.w, core);
        if (h >= reach) {
            continue;
        }
        let integral = (atan((t_max - t0) / h) + atan(t0 / h)) / h;
        if (integral <= 0.0) {
            continue;
        }
        let tc = clamp(t0, 0.0, t_max);
        // Unreal's window over the lamp's reach, at the closest approach.
        let x = h / reach;
        let x2 = x * x;
        let win = clamp(1.0 - x2 * x2, 0.0, 1.0);
        var cone = 1.0;
        if (l.axis.w > 0.0) {
            let q = dir * tc - lp; // light -> closest point
            let ql = length(q);
            if (ql > 1e-4) {
                let c = dot(q / ql, l.axis.xyz);
                let c2 = select(0.0, c * c, c > 0.0);
                let s = clamp((c2 - l.axis.w) / max(1.0 - l.axis.w, 1e-4), 0.0, 1.0);
                cone = s * s * (3.0 - 2.0 * s);
            }
        }
        var intensity = l.col.rgb * core * core;
        if (p.tune.w > 0.0) {
            intensity = min(intensity, vec3<f32>(p.tune.w)); // WGR_TUNNEL_HAZE_VEIL_CLAMP
        }
        veil = veil + intensity * (integral * exp(-sigma * tc) * win * win * cone);
    }
    light = light + veil * (sigma * INV_4PI * max(p.tune.x, 0.0));
    // Premultiplied: dst * transmittance + in-scatter (blend One / SrcAlpha). A NaN or Inf here
    // would be multiplied into the scene by the blend and wipe it, so anything non-finite leaves
    // the pixel exactly as it was.
    if (!finite3(light) || !(trans >= 0.0 && trans <= 1.0)) {
        return vec4<f32>(0.0, 0.0, 0.0, 1.0);
    }
    return vec4<f32>(light, trans);
}
