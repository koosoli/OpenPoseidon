#define_import_path terrain_smooth

// TERRAIN-SMOOTH (docs/handover/TERRAIN-SMOOTH.md): hides the 50 m land-grid facets of the OFP
// islands in the DRAWN ground only. Physics, AI, object placement and collision keep
// Landscape::SurfaceY; the visual surface is that surface plus a bounded offset:
//
//   drawn = SurfaceY + w * (shape + micro),   |shape| < TS_SHAPE_MAX, |micro| <= TS_MICRO_GEO
//
// shape: the land-grid triangles (the 50 m facets the retail subdivision leaves flat on coasts,
//        forests and around houses) box-filtered, so every crease becomes a C1 fillet. The
//        filter radius shrinks where a crease is sharp so the fillet stays inside the bound
//        (r ~ 1/deviation), and a soft clip guarantees it.
// micro: world-fixed fBm (domain-warped value noise). Its three long octaves are geometry
//        (within TS_MICRO_GEO); the short ones only bend the shading normal (ts_micro with
//        normal = true), faded by the pixel footprint, so they cost the gameplay nothing.
//
// Callers (terrain.wgsl vs_terrain, conform.wgsl bare_surface_y, grass.wgsl sample_height) load
// the 4x4 land-grid heights around the point with their OWN heightmap binding and call ts_offset;
// everything after the 16 loads is arithmetic in here, so the three surfaces agree exactly.
//
// The constants are rewritten from the environment when the shared composer is built
// (shaders/mod.rs terrain_smooth_source). The text below is the OFF build: TS_ENABLED false folds
// every function to 0 and the feature compiles out of the default shaders.
const TS_ENABLED: bool = false;
// WGR_TERRAIN_SMOOTH_REGION=x0,z0,x1,z1 (the test strip; the default is the whole map).
const TS_REGION: vec4<f32> = vec4<f32>(-1.0e9, -1.0e9, 1.0e9, 1.0e9);
// Metres over which the region edge fades the offset in.
const TS_REGION_FADE: f32 = 120.0;
// WGR_TERRAIN_SMOOTH_MAX: the bound on the shape offset (m).
const TS_SHAPE_MAX: f32 = 0.3;
// WGR_TERRAIN_SMOOTH_MICRO: the geometric micro-relief amplitude (m). Shape + micro is the
// whole deviation from SurfaceY.
const TS_MICRO_GEO: f32 = 0.0;
// WGR_TERRAIN_SMOOTH_NORMAL: gain on the normal-only micro-relief (0 = off).
const TS_MICRO_NORMAL: f32 = 1.0;
// The largest fillet radius (m); capped at half a land cell so the 4x4 patch always covers it.
const TS_RADIUS: f32 = 24.0;

// 0 outside the region, when the build has the feature off, or when the runtime switch
// (WGR_TERRAIN_SMOOTH_HIDDEN, delivered as `runtime`) hides it.
fn ts_weight(world_xz: vec2<f32>, runtime: f32) -> f32 {
    if (!TS_ENABLED || runtime <= 0.0) {
        return 0.0;
    }
    let d = min(min(world_xz.x - TS_REGION.x, TS_REGION.z - world_xz.x),
                min(world_xz.y - TS_REGION.y, TS_REGION.w - world_xz.y));
    return min(runtime, 1.0) * smoothstep(0.0, TS_REGION_FADE, d);
}

// Heightmap texels per land cell (8 on the stock islands: 50 m cells over a 6.25 m heightmap).
fn ts_coarse_step(land_grid: f32, terrain_grid: f32) -> i32 {
    return max(i32(round(land_grid / max(terrain_grid, 1.0e-3))), 1);
}

// The land-grid surface inside the 4x4 patch. `u` is in land cells relative to the centre
// cell's origin, in [-1, 2]. Same anti-diagonal split as Landscape::SurfaceY.
fn ts_lin(p: ptr<function, array<f32, 16>>, u: vec2<f32>) -> f32 {
    let c = clamp(floor(u), vec2<f32>(-1.0), vec2<f32>(1.0));
    let f = u - c;
    let i = (i32(c.y) + 1) * 4 + i32(c.x) + 1;
    let a = (*p)[i];
    let b = (*p)[i + 1];
    let c10 = (*p)[i + 4];
    let d = (*p)[i + 5];
    if (f.x <= 1.0 - f.y) {
        return a + (c10 - a) * f.y + (b - a) * f.x;
    }
    return c10 + (b - d) - (c10 - d) * f.x - (b - d) * f.y;
}

// Box average of the land-grid surface over a square of half-width `r` (land cells), 4x4
// midpoint taps. Each tap leaves a kink of a quarter of the crease, so a crease reads as a
// four-segment arc rather than a corner.
fn ts_box(p: ptr<function, array<f32, 16>>, f: vec2<f32>, r: f32) -> f32 {
    var s = 0.0;
    for (var j = 0; j < 4; j++) {
        for (var i = 0; i < 4; i++) {
            let o = (vec2<f32>(f32(i), f32(j)) * 0.5 - vec2<f32>(0.75)) * r;
            s += ts_lin(p, f + o);
        }
    }
    return s * (1.0 / 16.0);
}

// t for |t| << 1, saturating at +-1: the guarantee that the bound holds.
fn ts_softclip(t: f32) -> f32 {
    let t2 = t * t;
    return t * inverseSqrt(sqrt(1.0 + t2 * t2));
}

fn ts_hash(c: vec2<i32>, salt: u32) -> f32 {
    var h = (bitcast<u32>(c.x) * 0x8da6b343u) ^ (bitcast<u32>(c.y) * 0xd8163841u) ^ salt;
    h = (h ^ (h >> 16u)) * 0x7feb352du;
    h = (h ^ (h >> 15u)) * 0x846ca68bu;
    h = h ^ (h >> 16u);
    return f32(h >> 8u) * (1.0 / 16777216.0);
}

// Value noise in [-1, 1] with its analytic gradient: (value, d/dx, d/dz).
fn ts_vnoise(x: vec2<f32>, salt: u32) -> vec3<f32> {
    let i = floor(x);
    let f = x - i;
    let u = f * f * f * (f * (f * 6.0 - 15.0) + 10.0);
    let du = 30.0 * f * f * (f * (f - 2.0) + 1.0);
    let c = vec2<i32>(i);
    let a = ts_hash(c, salt);
    let b = ts_hash(c + vec2<i32>(1, 0), salt);
    let e = ts_hash(c + vec2<i32>(0, 1), salt);
    let d = ts_hash(c + vec2<i32>(1, 1), salt);
    let k1 = b - a;
    let k2 = e - a;
    let k4 = a - b - e + d;
    let v = a + k1 * u.x + k2 * u.y + k4 * u.x * u.y;
    return vec3<f32>(v * 2.0 - 1.0, 2.0 * du * vec2<f32>(k1 + k4 * u.y, k2 + k4 * u.x));
}

// Micro-relief as (height, d/dx, d/dz). Octaves 32, 16, 8 m are geometry (sum of amplitudes =
// TS_MICRO_GEO); with `normal` the 4, 2, 1, 0.5 m octaves are added for the shading normal
// only, each faded out once the pixel footprint (m) reaches a quarter of its wavelength. The
// domain warp breaks the lattice into irregular hummocks; its Jacobian is ignored in the
// gradient (a few percent of slope, never visible).
fn ts_micro(world_xz: vec2<f32>, footprint: f32, normal: bool) -> vec3<f32> {
    let warp = vec2<f32>(ts_vnoise(world_xz * 0.03, 0x51ed27u).x, ts_vnoise(world_xz * 0.03, 0x2c9277u).x) * 7.0;
    var q = world_xz + warp;
    var out = vec3<f32>(0.0);
    var lambda = 32.0;
    let octaves = select(3u, 7u, normal);
    for (var k = 0u; k < octaves; k++) {
        // geometry: 4/7, 2/7, 1/7 of TS_MICRO_GEO, so the sum never exceeds it. Shading: the same
        // slope (~0.06) from every octave, amp = 3 % of the wavelength, at least the geometry's own.
        var amp = select(0.0, TS_MICRO_GEO * exp2(-f32(k)) * (4.0 / 7.0), k < 3u);
        if (normal) {
            amp = max(amp, TS_MICRO_NORMAL * 0.03 * lambda);
        }
        let fade = 1.0 - smoothstep(0.25 * lambda, 0.5 * lambda, footprint);
        let n = ts_vnoise(q / lambda, 0x9e3779b9u * (k + 1u));
        out += amp * fade * vec3<f32>(n.x, n.yz / lambda);
        // rotate the next octave's lattice so no grid direction survives the sum
        q = vec2<f32>(0.8 * q.x - 0.6 * q.y, 0.6 * q.x + 0.8 * q.y) + vec2<f32>(17.31, -9.73);
        lambda *= 0.5;
    }
    return out;
}

// The drawn-surface offset (m) at a point, given the 4x4 land-grid heights around the land cell
// that holds it (`p[row * 4 + col]`, rows z-1..z+2, cols x-1..x+2), the position inside that
// cell `f` in [0,1)^2 and the land cell size `cg` (m). The caller multiplies by ts_weight.
// The fillet alone (no micro-relief), in metres.
fn ts_shape(p: ptr<function, array<f32, 16>>, f: vec2<f32>, cg: f32) -> f32 {
    let base = ts_lin(p, f);
    let rmax = min(TS_RADIUS, 0.48 * cg) / cg;
    var d = ts_box(p, f, rmax) - base;
    // The fillet's deviation grows with its radius; where a crease is sharp, shrink the radius
    // so the fillet lands inside the bound instead of being clipped flat (a clipped fillet keeps
    // the corner). Continuous: at s = 1 both arms are the same filter.
    let s = abs(d) / (0.8 * TS_SHAPE_MAX);
    if (s > 1.0) {
        d = ts_box(p, f, max(rmax / s, 0.02)) - base;
    }
    return TS_SHAPE_MAX * ts_softclip(d / TS_SHAPE_MAX);
}

// The fillet's height gradient (d/dx, d/dz), central differences 0.5 m wide, all from the same
// patch (+-0.5 m stays inside it: the box reaches 0.48 of a cell past the centre cell). The
// terrain vertex shader hands it to the fragment's broad normal, which by itself only sees
// SurfaceY's facets one heightmap texel wide.
fn ts_shape_gradient(p_in: array<f32, 16>, f: vec2<f32>, cg: f32) -> vec2<f32> {
    var p = p_in;
    let e = 0.5 / cg;
    let gx = ts_shape(&p, f + vec2<f32>(e, 0.0), cg) - ts_shape(&p, f - vec2<f32>(e, 0.0), cg);
    let gz = ts_shape(&p, f + vec2<f32>(0.0, e), cg) - ts_shape(&p, f - vec2<f32>(0.0, e), cg);
    return vec2<f32>(gx, gz); // the two samples are 1 m apart
}

fn ts_offset(p_in: array<f32, 16>, f: vec2<f32>, cg: f32, world_xz: vec2<f32>) -> f32 {
    var p = p_in;
    let shape = ts_shape(&p, f, cg);
    if (TS_MICRO_GEO <= 0.0) {
        return shape;
    }
    // Micro-relief stays off cliffs: faded between 35 and 50 degrees of land-grid slope.
    let e = 0.1;
    let gx = (ts_lin(&p, f + vec2<f32>(e, 0.0)) - ts_lin(&p, f - vec2<f32>(e, 0.0))) / (2.0 * e * cg);
    let gz = (ts_lin(&p, f + vec2<f32>(0.0, e)) - ts_lin(&p, f - vec2<f32>(0.0, e))) / (2.0 * e * cg);
    let steep = 1.0 - smoothstep(0.7, 1.2, length(vec2<f32>(gx, gz)));
    let micro = clamp(ts_micro(world_xz, 0.0, false).x, -TS_MICRO_GEO, TS_MICRO_GEO) * steep;
    return shape + micro;
}

// The shading-normal part (height gradient d/dx, d/dz) of the whole micro-relief at a pixel of
// footprint `footprint` m. `flatness` is the broad normal's y: the relief fades on cliffs exactly
// as the geometric part does. The caller multiplies by ts_weight.
fn ts_micro_gradient(world_xz: vec2<f32>, footprint: f32, flatness: f32) -> vec2<f32> {
    if (!TS_ENABLED) {
        return vec2<f32>(0.0);
    }
    // cos 50 deg .. cos 35 deg, matching ts_offset's slope fade
    return ts_micro(world_xz, footprint, true).yz * smoothstep(0.64, 0.82, flatness);
}
