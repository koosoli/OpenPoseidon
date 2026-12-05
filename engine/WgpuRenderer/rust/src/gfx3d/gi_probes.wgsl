// REN-GI-001/002 — the irradiance probe volume (design notes).
//
// A world-anchored grid of probes around the camera (32 x 8 x 32, `spacing` metres apart),
// each holding an AMBIENT CUBE: irradiance/pi for the six axis directions. Every frame one
// eighth of the probes are re-integrated; the rays are answered by the scene proxies the
// renderer already owns, not by a ray tracer:
//
//   * the terrain heightfield (group 1, the conform bind group's `hm`): a ground hit is
//     radiance = ground albedo x (sun x sun visibility x cos + sky irradiance);
//   * the interior sky-visibility dome maps (frame.skyvis_*): an upward ray that the dome
//     says is roofed hits a wall/roof of neutral albedo, lit by the sky from the open side;
//   * otherwise the ray sees the sky: SH-9 sky radiance in that direction;
//
// and, stage 2 (REN-GI-002), the SUN PROXY: a reflective shadow map rendered from the sun over
// the same box (depth + albedo + normal of every sunlit surface, walls and trees included). Each
// probe gathers the first sun bounce from a disc of its texels -- the coloured light a sunlit
// wall or a bright field throws into the shade next to it.
//
// Direct sun at the shaded pixel is NOT here (the cascade shadow maps do that per pixel); this
// is the indirect + sky term, which shade() blends over its analytic sky-dome ambient. The
// integration accumulates with hysteresis into a storage buffer and mirrors the result into a
// sampled 3D texture (six y-slabs of 8 probes: slab k = axis k) for the fragment shaders.
#import frame::{frame, sky_sh, sky_irradiance, terrain_sun_shadow, cloud_sun_shadow, interior_sky_reach_dir, interior_sky_reach, sky_vis_ao}

struct HmParams {
    origin: vec2<f32>,
    terrain_grid: f32,
    enabled: f32,
    hm_width: u32,
    hm_height: u32,
    cdlod_base: f32,
    cdlod_ratio: f32,
    cdlod_morph: f32,
    cdlod_mode: f32,
};
@group(1) @binding(0) var hm: texture_2d<f32>;
@group(1) @binding(1) var<uniform> hm_params: HmParams;

struct GiParams {
    origin: vec4<f32>,        // xyz = world position of probe (0,0,0); w = spacing (m)
    dims: vec4<f32>,          // x,y,z = probe counts; w = this frame's batch index (0..7)
    knobs: vec4<f32>,         // x = hysteresis, y = ground gain, z = wall albedo, w = rays
    ground: vec4<f32>,        // rgb = ground albedo, w = ray length (m)
    reset: vec4<f32>,         // x = 1 when the volume moved this frame (history invalid)
                              // y = REN-GI-010 indoor sky occlusion, 0..1 (0 = pre-fix exactly)
    rsm_vp: mat4x4<f32>,      // ABSOLUTE world -> sun proxy clip (ortho)
    rsm_inv_vp: mat4x4<f32>,  // sun proxy clip -> absolute world
    rsm: vec4<f32>,           // x = gather radius (m), y = samples, z = gain, w = valid (0/1)
    rsm_meta: vec4<f32>,      // x = texel size (m), y = resolution, z = RSM iso ablation,
                              // w = BASIS: 0 ambient cube, 1 first-order SH (REN-GI-008)
    // REN-GI-011 (gi_voxel.rs): the voxel scene's placement, valid once rasterised.
    vox_origin: vec4<f32>,    // xyz = absolute world of voxel (0,0,0)'s corner, w = voxel size
    vox_dims: vec4<f32>,      // xyz = voxel counts, w = 1 when the grid holds a raster
    vox_misc: vec4<f32>,      // x = sign taking frame.sun_dir_world to surface -> sun: 1 is
                              // the shipped (inverted) reading, -1 the real sun (WGR_GI_SUN=1)
};
@group(2) @binding(0) var<uniform> gi: GiParams;
// Fifteen vec4 per probe: 0..8 the radiance store (six ambient-cube faces +X -X +Y -Y +Z -Z,
// or nine second-order SH coefficients -- see the basis lane; .a of entry 0 = 1 once written),
// 9..14 the distance moments (mean r, mean r^2) for the visibility test.
@group(2) @binding(1) var<storage, read_write> state: array<vec4<f32>>;
@group(2) @binding(2) var probes_out: texture_storage_3d<rgba16float, write>;
// REN-GI-003: per-face distance moments (mean r, mean r^2) of what each probe's rays hit.
// The shading uses them for a Chebyshev visibility test between probe and pixel, which is
// what stops a lit outdoor probe bleeding through a wall into a room.
@group(2) @binding(6) var dist_out: texture_storage_3d<rgba16float, write>;
// The sun proxy (REN-GI-002): depth (forward-Z, 0..1), albedo (a = 1 where something was
// drawn), normal packed n * 0.5 + 0.5.
@group(2) @binding(3) var rsm_depth: texture_depth_2d;
@group(2) @binding(4) var rsm_albedo: texture_2d<f32>;
@group(2) @binding(5) var rsm_normal: texture_2d<f32>;

const PI: f32 = 3.14159265359;
const BATCHES: u32 = 8u;

// REN-GI-011: the probes' sun direction. frame.sun_dir_world is the light's TRAVEL direction;
// this shader took it as surface -> sun from REN-GI-001 on, so ground hits never saw the sun and
// the sun-proxy gather only took faces turned away from it. vox_misc.x = -1 is the real sun.
fn gi_to_sun() -> vec3<f32> {
    return normalize(frame.sun_dir_world.xyz) * gi.vox_misc.x;
}

#ifdef GI_VOXEL
// The voxel scene (gi_voxel.rs / gi_voxel.wgsl): radiance from indirect light + opacity, the
// direct-sun radiance, and the normal of the side the sun lights.
@group(2) @binding(7) var vox_amb: texture_3d<f32>;
@group(2) @binding(8) var vox_sun: texture_3d<f32>;
@group(2) @binding(9) var vox_nrm: texture_3d<f32>;
@group(2) @binding(10) var vox_samp: sampler;

struct VoxHit {
    l: vec3<f32>, // radiance gathered along the ray (already weighted by what it passed)
    a: f32,       // opacity met
    t: f32,       // opacity-weighted distance (divide by a)
    ld: vec3<f32>, // GI-SKY-SHARE: the part of l the voxels hold from DIRECT light (sun, lamps)
};

// Front to back through the voxel scene from p along d, to t_max: the finest level for the first
// 6 m, then one and two levels coarser, each stepped at 0.7 of its voxel. The sun part is only
// taken from the side the sun lights (a wall's shaded face sends back no sun through itself).
fn vox_march(p: vec3<f32>, d: vec3<f32>, t_max: f32) -> VoxHit {
    var h: VoxHit;
    h.l = vec3<f32>(0.0);
    h.a = 0.0;
    h.t = 0.0;
    h.ld = vec3<f32>(0.0);
    if (gi.vox_dims.w < 0.5) {
        return h;
    }
    let size = gi.vox_origin.w;
    let o = gi.vox_origin.xyz;
    let ext = gi.vox_dims.xyz * size;
    let dd = select(d, vec3<f32>(1e-6), abs(d) < vec3<f32>(1e-6));
    let inv = 1.0 / dd;
    let t0 = (o - p) * inv;
    let t1 = (o + ext - p) * inv;
    let t_in = max(max(min(t0.x, t1.x), min(t0.y, t1.y)), min(t0.z, t1.z));
    let t_out = min(min(max(t0.x, t1.x), max(t0.y, t1.y)), max(t0.z, t1.z));
    var t = max(t_in, 0.35 * size);
    let t_end = min(t_out, t_max);
    for (var s = 0; s < 64; s++) {
        if (t >= t_end || h.a > 0.97) {
            break;
        }
        var lod = 0.0;
        var step = 0.7 * size;
        if (t > 6.0) {
            lod = 1.0;
            step = 1.4 * size;
        }
        if (t > 18.0) {
            lod = 2.0;
            step = 2.8 * size;
        }
        let uvw = (p + d * t - o) / ext;
        let am = textureSampleLevel(vox_amb, vox_samp, uvw, lod);
        if (am.a > 0.003) {
            let sl = textureSampleLevel(vox_sun, vox_samp, uvw, lod).rgb;
            let nm = textureSampleLevel(vox_nrm, vox_samp, uvw, lod).xyz;
            let ln = length(nm);
            var facing = 1.0;
            if (ln > 0.05) {
                facing = smoothstep(-0.15, 0.25, dot(-d, nm / ln));
            }
            // Opacity is per voxel of this level; a step of 0.7 voxel crosses 0.7 of it.
            let a_step = 1.0 - pow(1.0 - min(am.a, 0.999), 0.7);
            let w = (1.0 - h.a) * a_step;
            h.l += w * (am.rgb + sl * facing);
            h.ld += w * (sl * facing);
            h.t += w * t;
            h.a += w;
        }
        t += step;
    }
    return h;
}

// Sun visibility at a point from the sun proxy used as a shadow map (objects only: the terrain
// and cloud proxies are applied by the caller). 1 where the proxy is invalid.
fn rsm_sun_vis(q: vec3<f32>) -> f32 {
    if (gi.rsm.w < 0.5 || gi.vox_dims.w < 0.5) {
        return 1.0;
    }
    let clip = gi.rsm_vp * vec4<f32>(q, 1.0);
    let uv = vec2<f32>(clip.x * 0.5 + 0.5, -clip.y * 0.5 + 0.5);
    if (any(uv <= vec2<f32>(0.0)) || any(uv >= vec2<f32>(1.0))) {
        return 1.0;
    }
    let res = gi.rsm_meta.y;
    let tc = vec2<i32>(clamp(uv * res, vec2<f32>(0.0), vec2<f32>(res - 1.0)));
    let dz = textureLoad(rsm_depth, tc, 0);
    let ndc = vec2<f32>((f32(tc.x) + 0.5) / res * 2.0 - 1.0, 1.0 - (f32(tc.y) + 0.5) / res * 2.0);
    let wq = gi.rsm_inv_vp * vec4<f32>(ndc, dz, 1.0);
    let ahead = dot(wq.xyz / wq.w - q, gi_to_sun());
    return 1.0 - smoothstep(0.3, 0.8, ahead);
}
#endif

fn hm_load(ix: i32, iz: i32) -> f32 {
    let cx = clamp(ix, 0, i32(hm_params.hm_width) - 1);
    let cz = clamp(iz, 0, i32(hm_params.hm_height) - 1);
    return textureLoad(hm, vec2<i32>(cx, cz), 0).x;
}

fn ground_height(world_xz: vec2<f32>) -> f32 {
    let t = (world_xz - hm_params.origin) / hm_params.terrain_grid;
    let base = floor(t);
    let ix = i32(base.x);
    let iz = i32(base.y);
    let f = t - base;
    let y00 = hm_load(ix, iz);
    let y01 = hm_load(ix + 1, iz);
    let y10 = hm_load(ix, iz + 1);
    let y11 = hm_load(ix + 1, iz + 1);
    return mix(mix(y00, y01, f.x), mix(y10, y11, f.x), f.y);
}

fn ground_normal(world_xz: vec2<f32>) -> vec3<f32> {
    let e = hm_params.terrain_grid;
    let hx = ground_height(world_xz + vec2<f32>(e, 0.0)) - ground_height(world_xz - vec2<f32>(e, 0.0));
    let hz = ground_height(world_xz + vec2<f32>(0.0, e)) - ground_height(world_xz - vec2<f32>(0.0, e));
    return normalize(vec3<f32>(-hx, 2.0 * e, -hz));
}

// SH-9 sky RADIANCE in direction d (the plain basis; sky_irradiance is the cosine-convolved
// version of the same coefficients).
fn sky_radiance(d: vec3<f32>) -> vec3<f32> {
    let x = d.x;
    let y = d.y;
    let z = d.z;
    var r = sky_sh.c[0].rgb * 0.282095;
    r += sky_sh.c[1].rgb * (0.488603 * y);
    r += sky_sh.c[2].rgb * (0.488603 * z);
    r += sky_sh.c[3].rgb * (0.488603 * x);
    r += sky_sh.c[4].rgb * (1.092548 * x * y);
    r += sky_sh.c[5].rgb * (1.092548 * y * z);
    r += sky_sh.c[6].rgb * (0.315392 * (3.0 * z * z - 1.0));
    r += sky_sh.c[7].rgb * (1.092548 * x * z);
    r += sky_sh.c[8].rgb * (0.546274 * (x * x - y * y));
    return max(r, vec3<f32>(0.0));
}

// Sun visibility at a world point from the two long-range proxies (terrain ceiling mask and
// cloud transmittance); the cascade maps are per-pixel work and too short-ranged to matter here.
fn sun_visibility(p: vec3<f32>) -> f32 {
    return (1.0 - terrain_sun_shadow(p.xz, p.y)) * cloud_sun_shadow(p.xz);
}

fn hash11(n: f32) -> f32 {
    return fract(sin(n * 12.9898) * 43758.5453);
}

// Fibonacci-sphere direction i of K, rotated about Y by `rot` so consecutive updates of a
// probe see different directions and the hysteresis averages them.
fn fib_dir(i: u32, k: u32, rot: f32) -> vec3<f32> {
    let fi = f32(i) + 0.5;
    let y = 1.0 - 2.0 * fi / f32(k);
    let r = sqrt(max(0.0, 1.0 - y * y));
    let phi = fi * 2.399963 + rot;
    return vec3<f32>(r * cos(phi), y, r * sin(phi));
}

// REN-GI-013 multi-bounce (WGR_GI_MULTIBOUNCE=1, reset.z = bounce gain, 0 = off; reset.w = clamp).
//
// The heightfield and dome-roof hits above are lit by the sun and the sky only: the light the
// room or the forest itself throws onto that floor or roof never comes back to the probe. Here
// the hit reads the probes' PREVIOUS answer (this volume's state, irradiance/pi in the stored
// basis) and sends back albedo x gain x whatever that answer holds beyond the sky term the hit
// already had. Each frame adds one more bounce; with gain x albedo < 1 the series converges
// (gi_multibounce_converges_on_a_closed_white_box), and the clamp caps it regardless.
//
// LEAKS: a hit near the gathering probe (within two spacings) reads THAT probe -- the same side
// of any wall the ray started on. Only farther hits read the probe nearest the hit, and those
// rays have already crossed the voxel scene, which hides whatever lies behind a wall.
fn gi_state_irr(idx: u32, n: vec3<f32>) -> vec3<f32> {
    let base = idx * 15u;
    if (state[base].a < 0.5) {
        return vec3<f32>(0.0);
    }
    if (gi.rsm_meta.w > 1.5) {
        let band0 = state[base].rgb * 0.2820948;
        let band1 = (state[base + 1u].rgb * n.y + state[base + 2u].rgb * n.z + state[base + 3u].rgb * n.x)
            * (0.6666667 * 0.4886025);
        let band2 = (state[base + 4u].rgb * (1.0925484 * n.x * n.y)
                   + state[base + 5u].rgb * (1.0925484 * n.y * n.z)
                   + state[base + 6u].rgb * (0.3153916 * (3.0 * n.z * n.z - 1.0))
                   + state[base + 7u].rgb * (1.0925484 * n.x * n.z)
                   + state[base + 8u].rgb * (0.5462742 * (n.x * n.x - n.y * n.y))) * 0.25;
        return max(band0 + band1 + band2, vec3<f32>(0.0));
    }
    if (gi.rsm_meta.w > 0.5) {
        let e = state[base].rgb * 0.2820948
            + (state[base + 1u].rgb * n.y + state[base + 2u].rgb * n.z + state[base + 3u].rgb * n.x) * 0.3257350;
        return max(e, vec3<f32>(0.0));
    }
    let n2 = n * n;
    let fx = select(0u, 1u, n.x < 0.0);
    let fy = select(2u, 3u, n.y < 0.0);
    let fz = select(4u, 5u, n.z < 0.0);
    return max(state[base + fx].rgb * n2.x + state[base + fy].rgb * n2.y + state[base + fz].rgb * n2.z,
               vec3<f32>(0.0));
}

// The bounce a hit at q (normal n, albedo alb) adds, given `first` = the indirect irradiance/pi
// the hit was already lit with. `own` is the gathering probe's index, p its position.
fn gi_multibounce(q: vec3<f32>, n: vec3<f32>, alb: vec3<f32>, first: vec3<f32>, p: vec3<f32>, own: u32) -> vec3<f32> {
    if (gi.reset.z <= 0.0 || gi.reset.x > 0.5) {
        return vec3<f32>(0.0);
    }
    let spacing = gi.origin.w;
    var idx = own;
    if (length(q - p) > 2.0 * spacing) {
        let hi = gi.dims.xyz - vec3<f32>(1.0);
        let c = clamp(round((q + n * 0.5 * spacing - gi.origin.xyz) / spacing - vec3<f32>(0.5)), vec3<f32>(0.0), hi);
        idx = u32(c.x) + u32(gi.dims.x) * (u32(c.y) + u32(gi.dims.y) * u32(c.z));
    }
    let extra = max(gi_state_irr(idx, n) - first, vec3<f32>(0.0));
    // The clamp is relative to the light the scene has: the sun's or the zenith sky's, whichever
    // is larger, so it scales from noon to dusk without a per-hour constant.
    let s = frame.sun_diffuse.rgb;
    let k = sky_irradiance(vec3<f32>(0.0, 1.0, 0.0));
    let lim = gi.reset.w * max(max(max(s.r, s.g), s.b), max(max(k.r, k.g), k.b));
    return min(alb * gi.reset.z * extra, vec3<f32>(lim));
}

// Radiance arriving at probe p from direction d (sky and the two occluder proxies), and the
// distance to what it hit (a large value when it saw the sky).
//
// `probe_sky` is REN-GI-010: how much of the sky THIS PROBE can see at all, already resolved by
// the caller (once per probe, not once per ray — the dome lookup is 45 depth taps). See the
// step-3 note below for why a probe indoors needs it.
fn ray_radiance(p: vec3<f32>, d: vec3<f32>, probe_sky: f32, own: u32) -> vec4<f32> {
    let ray_len = gi.ground.w;
    // 1. Terrain: exponentially spaced march against the heightfield.
    if (hm_params.enabled > 0.5 && d.y < 0.95) {
        var t_prev = 0.0;
        for (var s = 1; s <= 12; s++) {
            let t = ray_len * pow(f32(s) / 12.0, 2.0);
            let q = p + d * t;
            let h = ground_height(q.xz);
            if (q.y < h) {
                let tm = 0.5 * (t_prev + t);
                let qm = p + d * tm;
                let hm_mid = ground_height(qm.xz);
                var hit = q;
                if (qm.y < hm_mid) {
                    hit = qm;
                }
                let n = ground_normal(hit.xz);
                let sun = gi_to_sun();
                var sun_l = frame.sun_diffuse.rgb * sun_visibility(hit) * max(dot(n, sun), 0.0) * gi.knobs.y;
#ifdef GI_VOXEL
                // REN-GI-011: the houses and trees standing between this ground and the sun.
                sun_l *= rsm_sun_vis(hit + n * 0.1);
#endif
                let sky_l = sky_irradiance(n) * sky_vis_ao(hit.xz);
                let mb = gi_multibounce(hit, n, gi.ground.rgb, sky_l, p, own);
                return vec4<f32>(gi.ground.rgb * (sun_l + sky_l) + mb, length(hit - p));
            }
            t_prev = t;
        }
    }
    // 2. Roof / wall from the dome maps: pick the sampled direction nearest to d.
    if (frame.skyvis.x > 0.5 && d.y > 0.1) {
        var best = 0;
        var best_dot = -1.0;
        for (var i = 0; i < 5; i++) {
            let dd = dot(d, frame.skyvis_dir[i].xyz);
            if (dd > best_dot) {
                best_dot = dd;
                best = i;
            }
        }
        let reach = interior_sky_reach_dir(p, d, best);
        if (reach < 0.5) {
            // A roof or canopy: the dome map gives no distance, so charge it half the ray
            // length -- near enough for the visibility test, and never zero (which would read
            // as "this probe is inside something solid").
            let roof_first = sky_irradiance(-d) * 0.5;
            // REN-GI-013: the roof's underside also takes the room's own light -- the probe's
            // irradiance looking back down (-d) at the point the ray left from.
            let mb = gi_multibounce(p, -d, vec3<f32>(gi.knobs.z), roof_first, p, own);
            return vec4<f32>(vec3<f32>(gi.knobs.z) * roof_first + mb, ray_len * 0.5);
        }
    }
    // 3. Sky: nothing in the way, so the distance is "far" for the visibility test.
    //
    // REN-GI-010 — but only as much sky as this PROBE can see. The two occluders above are the
    // heightfield and the dome maps, and the dome branch is gated on `d.y > 0.1`: NOTHING in
    // this function ever tested a lateral or downward ray against a WALL. So a probe standing in
    // a room took FULL sky radiance from every horizontal direction — more than half the sphere —
    // and came out nearly as bright as one on the lawn outside. Shading then blends that over the
    // analytic ambient at `weight` (1.0 by default), so the per-pixel interior AO it replaced
    // survives only at `interior_mix` (0.25): the room's ambient went from x0.32 to x0.83 and the
    // interior read as bright as the field. That is the "indoors is as bright as outdoors" report.
    //
    // The dome reach AT THE PROBE is the fix that needs no new structure: it is exactly "is this
    // point under a roof", which is the same question a lateral ray inside a sealed room should
    // answer no to. It is not a wall test — a probe beside a wall in the open is untouched (its
    // reach is 1), which is the conservative direction. Outdoors reach is 1 and this line is the
    // pre-fix expression bit for bit; `reset.y` = 0 (dev panel "Indoor sky occlusion" at 0)
    // restores the old look exactly on any scene.
    return vec4<f32>(sky_radiance(d) * probe_sky, ray_len * 4.0);
}

// Blend one face into the state buffer and mirror it into the sampled texture's slab. The
// state holds 12 vec4 per probe: 0..5 radiance, 6..11 the distance moments.
fn store_face(base: u32, f: u32, cur: vec3<f32>, alpha: f32, px: u32, py: u32, pz: u32, ny: u32) {
    let old = state[base + f].rgb;
    let v = mix(old, cur, alpha);
    state[base + f] = vec4<f32>(v, 1.0);
    textureStore(probes_out, vec3<i32>(i32(px), i32(py + f * ny), i32(pz)), vec4<f32>(v, 1.0));
}

fn store_moments(base: u32, f: u32, mean: f32, mean2: f32, alpha: f32,
                 px: u32, py: u32, pz: u32, ny: u32) {
    let old = state[base + 9u + f].xy;
    let v = mix(old, vec2<f32>(mean, mean2), alpha);
    state[base + 9u + f] = vec4<f32>(v.x, v.y, 0.0, 1.0);
    textureStore(dist_out, vec3<i32>(i32(px), i32(py + f * ny), i32(pz)),
                 vec4<f32>(v.x, v.y, 0.0, 1.0));
}

// Vogel disc sample i of n, rotated by `rot`; unit radius.
fn vogel(i: u32, n: u32, rot: f32) -> vec2<f32> {
    let r = sqrt((f32(i) + 0.5) / f32(n));
    let a = f32(i) * 2.399963 + rot;
    return vec2<f32>(r * cos(a), r * sin(a));
}

@compute @workgroup_size(64)
fn cs_gi_probes(@builtin(global_invocation_id) gid: vec3<u32>) {
    let nx = u32(gi.dims.x);
    let ny = u32(gi.dims.y);
    let nz = u32(gi.dims.z);
    let total = nx * ny * nz;
    let per_batch = (total + BATCHES - 1u) / BATCHES;
    let batch = u32(gi.dims.w);
    let idx = batch * per_batch + gid.x;
    if (gid.x >= per_batch || idx >= total) {
        return;
    }
    let px = idx % nx;
    let py = (idx / nx) % ny;
    let pz = idx / (nx * ny);
    let spacing = gi.origin.w;
    let p = gi.origin.xyz + (vec3<f32>(f32(px), f32(py), f32(pz)) + vec3<f32>(0.5, 0.5, 0.5)) * spacing;

    let k = max(u32(gi.knobs.w), 8u);
    let rot = hash11(f32(idx) + 17.0 * gi.dims.w) * 6.2831853;
    // REN-GI-010: how much sky this probe sees, resolved ONCE. Per ray it would be 45 depth taps
    // x `rays` per probe update, which is the difference between a rounding error and a pass.
    // `interior_sky_reach` already returns 1 when the interior-sky feature is off, so the knob
    // and that gate agree without a second condition here.
    let probe_sky = mix(1.0, interior_sky_reach(p), clamp(gi.reset.y, 0.0, 1.0));
    var e0 = vec3<f32>(0.0);
    var e1 = vec3<f32>(0.0);
    var e2 = vec3<f32>(0.0);
    var e3 = vec3<f32>(0.0);
    var e4 = vec3<f32>(0.0);
    var e5 = vec3<f32>(0.0);
    // REN-GI-003: per-face distance moments, weighted by the same cosine. Plain scalars rather
    // than an array of vectors: naga's backend refuses a local array of vectors here.
    var r0 = 0.0; var r1 = 0.0; var r2 = 0.0; var r3 = 0.0; var r4 = 0.0; var r5 = 0.0;
    var q0 = 0.0; var q1 = 0.0; var q2 = 0.0; var q3 = 0.0; var q4 = 0.0; var q5 = 0.0;
    var c0 = 0.0; var c1 = 0.0; var c2 = 0.0; var c3 = 0.0; var c4 = 0.0; var c5 = 0.0;
    // REN-GI-008: first-order SH of the same radiance field, accumulated alongside the cube so
    // one dispatch can feed either basis. Four coefficients (L0 and the three L1) x RGB, as
    // twelve plain scalars -- a local array of vectors is the naga trap this file already
    // documents. L1 is indexed y, z, x to match the usual Y1-1 / Y10 / Y11 order.
    var s0r = 0.0; var s0g = 0.0; var s0b = 0.0;
    var syr = 0.0; var syg = 0.0; var syb = 0.0;
    var szr = 0.0; var szg = 0.0; var szb = 0.0;
    var sxr = 0.0; var sxg = 0.0; var sxb = 0.0;
    // REN-GI-009: the five second-order coefficients. SH-1 alone was measured worse than the
    // cube (REN-GI-008): one linear lobe cannot hold a sky-dominated field and a directional
    // bounce at once. Scalars again, for the same naga reason.
    var axyr = 0.0; var axyg = 0.0; var axyb = 0.0;   // Y2-2  xy
    var ayzr = 0.0; var ayzg = 0.0; var ayzb = 0.0;   // Y2-1  yz
    var azzr = 0.0; var azzg = 0.0; var azzb = 0.0;   // Y20   3z^2-1
    var axzr = 0.0; var axzg = 0.0; var axzb = 0.0;   // Y21   xz
    var axxr = 0.0; var axxg = 0.0; var axxb = 0.0;   // Y22   x^2-y^2
    let w = 4.0 * PI / f32(k);
    for (var i = 0u; i < k; i++) {
        let d = fib_dir(i, k, rot);
        var ray = ray_radiance(p, d, probe_sky, idx);
#ifdef GI_VOXEL
        // REN-GI-011: whatever the voxel scene holds in front of the far answer replaces it, in
        // proportion to how much of the ray it stops.
        let vh = vox_march(p, d, min(ray.w, 40.0));
        ray = vec4<f32>(vh.l + (1.0 - vh.a) * ray.rgb, mix(ray.w, vh.t / max(vh.a, 1e-4), vh.a));
#endif
        let l = ray.rgb * w;
        let dist = ray.w;
        let dsq = dist * dist;
        let wx0 = max(d.x, 0.0);
        let wx1 = max(-d.x, 0.0);
        let wy0 = max(d.y, 0.0);
        let wy1 = max(-d.y, 0.0);
        let wz0 = max(d.z, 0.0);
        let wz1 = max(-d.z, 0.0);
        e0 += l * wx0;
        e1 += l * wx1;
        e2 += l * wy0;
        e3 += l * wy1;
        e4 += l * wz0;
        e5 += l * wz1;
        r0 += dist * wx0;
        r1 += dist * wx1;
        r2 += dist * wy0;
        r3 += dist * wy1;
        r4 += dist * wz0;
        r5 += dist * wz1;
        q0 += dsq * wx0;
        q1 += dsq * wx1;
        q2 += dsq * wy0;
        q3 += dsq * wy1;
        q4 += dsq * wz0;
        q5 += dsq * wz1;
        c0 += wx0;
        c1 += wx1;
        c2 += wy0;
        c3 += wy1;
        c4 += wz0;
        c5 += wz1;
        // SH projection of the same sample: L_i += L(d) * Y_i(d) * dOmega, dOmega already in l.
        let y0 = 0.2820948;
        let y1 = 0.4886025;
        s0r += l.r * y0; s0g += l.g * y0; s0b += l.b * y0;
        syr += l.r * y1 * d.y; syg += l.g * y1 * d.y; syb += l.b * y1 * d.y;
        szr += l.r * y1 * d.z; szg += l.g * y1 * d.z; szb += l.b * y1 * d.z;
        sxr += l.r * y1 * d.x; sxg += l.g * y1 * d.x; sxb += l.b * y1 * d.x;
        let b_xy = 1.0925484 * d.x * d.y;
        let b_yz = 1.0925484 * d.y * d.z;
        let b_zz = 0.3153916 * (3.0 * d.z * d.z - 1.0);
        let b_xz = 1.0925484 * d.x * d.z;
        let b_xx = 0.5462742 * (d.x * d.x - d.y * d.y);
        axyr += l.r * b_xy; axyg += l.g * b_xy; axyb += l.b * b_xy;
        ayzr += l.r * b_yz; ayzg += l.g * b_yz; ayzb += l.b * b_yz;
        azzr += l.r * b_zz; azzg += l.g * b_zz; azzb += l.b * b_zz;
        axzr += l.r * b_xz; axzg += l.g * b_xz; axzb += l.b * b_xz;
        axxr += l.r * b_xx; axxg += l.g * b_xx; axxb += l.b * b_xx;
    }

    // REN-GI-002: the first sun bounce from the sun proxy. Each sample is a sunlit surface
    // element of area A = pi r^2 / n around the probe's projection; its radiance toward the
    // probe is albedo * sun * cos(theta_sun) / pi, and it subtends A cos(theta_q) / d^2.
    var gather_rsm = gi.rsm.w > 0.5;
#ifdef GI_VOXEL
    // REN-GI-011: the voxel scene carries the sun bounce (lit from the same proxy), so the
    // gather would count every sunlit surface twice.
    gather_rsm = gather_rsm && gi.vox_dims.w < 0.5;
#endif
    if (gather_rsm) {
        let clip = gi.rsm_vp * vec4<f32>(p, 1.0);
        let uv = vec2<f32>(clip.x * 0.5 + 0.5, -clip.y * 0.5 + 0.5);
        if (uv.x > 0.0 && uv.x < 1.0 && uv.y > 0.0 && uv.y < 1.0) {
            let res = gi.rsm_meta.y;
            let texel_m = max(gi.rsm_meta.x, 1e-3);
            let radius_px = gi.rsm.x / texel_m;
            let n = max(u32(gi.rsm.y), 4u);
            let area = PI * gi.rsm.x * gi.rsm.x / f32(n);
            let sun = gi_to_sun();
            let sun_col = frame.sun_diffuse.rgb * gi.rsm.z;
            let rot2 = hash11(f32(idx) * 0.37 + 5.0 * gi.dims.w) * 6.2831853;
            for (var s = 0u; s < n; s++) {
                let o = vogel(s, n, rot2) * radius_px;
                let tc = vec2<i32>(clamp(uv * res + o, vec2<f32>(0.0), vec2<f32>(res - 1.0)));
                let alb = textureLoad(rsm_albedo, tc, 0);
                if (alb.a < 0.5) {
                    continue;
                }
                let depth = textureLoad(rsm_depth, tc, 0);
                let ndc = vec2<f32>((f32(tc.x) + 0.5) / res * 2.0 - 1.0, 1.0 - (f32(tc.y) + 0.5) / res * 2.0);
                let wq = gi.rsm_inv_vp * vec4<f32>(ndc, depth, 1.0);
                let q = wq.xyz / wq.w;
                let nq = normalize(textureLoad(rsm_normal, tc, 0).xyz * 2.0 - 1.0);
                let dv = p - q;
                let d2 = max(dot(dv, dv), 0.25);
                let d = sqrt(d2);
                let dir = dv / d;
                let cos_q = max(dot(nq, dir), 0.0);
                let cos_sun = max(dot(nq, sun), 0.0);
                if (cos_q <= 0.0 || cos_sun <= 0.0) {
                    continue;
                }
                // radiance * solid angle (the receiver cosine is applied per face below)
                let l = alb.rgb * sun_col * cos_sun / PI * (area * cos_q / d2);
                // Radiance only: the moments describe the GEOMETRY the rays met, and a
                // gathered bounce is not a ray hit.
                let back = -dir; // direction from the probe toward the sample
                // Same sample into the SH accumulators. This is the whole point of REN-GI-008:
                // an arrival that is partly horizontal keeps its horizontal part here, where a
                // six-face cube folds it onto whichever face dominates (REN-GI-007).
                let ry0 = 0.2820948;
                let ry1 = 0.4886025;
                s0r += l.r * ry0; s0g += l.g * ry0; s0b += l.b * ry0;
                syr += l.r * ry1 * back.y; syg += l.g * ry1 * back.y; syb += l.b * ry1 * back.y;
                szr += l.r * ry1 * back.z; szg += l.g * ry1 * back.z; szb += l.b * ry1 * back.z;
                sxr += l.r * ry1 * back.x; sxg += l.g * ry1 * back.x; sxb += l.b * ry1 * back.x;
                let r_xy = 1.0925484 * back.x * back.y;
                let r_yz = 1.0925484 * back.y * back.z;
                let r_zz = 0.3153916 * (3.0 * back.z * back.z - 1.0);
                let r_xz = 1.0925484 * back.x * back.z;
                let r_xx = 0.5462742 * (back.x * back.x - back.y * back.y);
                axyr += l.r * r_xy; axyg += l.g * r_xy; axyb += l.b * r_xy;
                ayzr += l.r * r_yz; ayzg += l.g * r_yz; ayzb += l.b * r_yz;
                azzr += l.r * r_zz; azzg += l.g * r_zz; azzb += l.b * r_zz;
                axzr += l.r * r_xz; axzg += l.g * r_xz; axzb += l.b * r_xz;
                axxr += l.r * r_xx; axxg += l.g * r_xx; axxb += l.b * r_xx;
                if (gi.rsm_meta.z > 0.5) {
                    // REN-GI-007 ablation: same energy, spread over every face. If a shaded
                    // wall lifts under this and not under the directional store, the bounce
                    // is present and simply lands in a face a vertical normal cannot read.
                    let f = l * (1.0 / 3.0);
                    e0 += f; e1 += f; e2 += f; e3 += f; e4 += f; e5 += f;
                } else {
                    e0 += l * max(back.x, 0.0);
                    e1 += l * max(-back.x, 0.0);
                    e2 += l * max(back.y, 0.0);
                    e3 += l * max(-back.y, 0.0);
                    e4 += l * max(back.z, 0.0);
                    e5 += l * max(-back.z, 0.0);
                }
            }
        }
    }

    let base = idx * 15u;
    let had = state[base].a;
    var alpha = clamp(gi.knobs.x, 0.05, 1.0);
    if (had < 0.5 || gi.reset.x > 0.5) {
        alpha = 1.0;
    }
    if (gi.rsm_meta.w > 1.5) {
        // REN-GI-009: nine coefficients, slabs 0..8, in the order L00, L1-1, L10, L11,
        // L2-2, L2-1, L20, L21, L22.
        store_face(base, 0u, vec3<f32>(s0r, s0g, s0b), alpha, px, py, pz, ny);
        store_face(base, 1u, vec3<f32>(syr, syg, syb), alpha, px, py, pz, ny);
        store_face(base, 2u, vec3<f32>(szr, szg, szb), alpha, px, py, pz, ny);
        store_face(base, 3u, vec3<f32>(sxr, sxg, sxb), alpha, px, py, pz, ny);
        store_face(base, 4u, vec3<f32>(axyr, axyg, axyb), alpha, px, py, pz, ny);
        store_face(base, 5u, vec3<f32>(ayzr, ayzg, ayzb), alpha, px, py, pz, ny);
        store_face(base, 6u, vec3<f32>(azzr, azzg, azzb), alpha, px, py, pz, ny);
        store_face(base, 7u, vec3<f32>(axzr, axzg, axzb), alpha, px, py, pz, ny);
        store_face(base, 8u, vec3<f32>(axxr, axxg, axxb), alpha, px, py, pz, ny);
    } else if (gi.rsm_meta.w > 0.5) {
        // REN-GI-008: slabs 0..3 carry L0 and the three L1 coefficients; 4 and 5 are cleared so
        // a stale cube left in them cannot be read by mistake. The layout, the texture and the
        // bind group are unchanged -- only what the first four slabs MEAN.
        store_face(base, 0u, vec3<f32>(s0r, s0g, s0b), alpha, px, py, pz, ny);
        store_face(base, 1u, vec3<f32>(syr, syg, syb), alpha, px, py, pz, ny);
        store_face(base, 2u, vec3<f32>(szr, szg, szb), alpha, px, py, pz, ny);
        store_face(base, 3u, vec3<f32>(sxr, sxg, sxb), alpha, px, py, pz, ny);
        store_face(base, 4u, vec3<f32>(0.0), 1.0, px, py, pz, ny);
        store_face(base, 5u, vec3<f32>(0.0), 1.0, px, py, pz, ny);
    } else {
        store_face(base, 0u, e0 / PI, alpha, px, py, pz, ny);
        store_face(base, 1u, e1 / PI, alpha, px, py, pz, ny);
        store_face(base, 2u, e2 / PI, alpha, px, py, pz, ny);
        store_face(base, 3u, e3 / PI, alpha, px, py, pz, ny);
        store_face(base, 4u, e4 / PI, alpha, px, py, pz, ny);
        store_face(base, 5u, e5 / PI, alpha, px, py, pz, ny);
    }
    store_moments(base, 0u, r0 / max(c0, 1e-4), q0 / max(c0, 1e-4), alpha, px, py, pz, ny);
    store_moments(base, 1u, r1 / max(c1, 1e-4), q1 / max(c1, 1e-4), alpha, px, py, pz, ny);
    store_moments(base, 2u, r2 / max(c2, 1e-4), q2 / max(c2, 1e-4), alpha, px, py, pz, ny);
    store_moments(base, 3u, r3 / max(c3, 1e-4), q3 / max(c3, 1e-4), alpha, px, py, pz, ny);
    store_moments(base, 4u, r4 / max(c4, 1e-4), q4 / max(c4, 1e-4), alpha, px, py, pz, ny);
    store_moments(base, 5u, r5 / max(c5, 1e-4), q5 / max(c5, 1e-4), alpha, px, py, pz, ny);
}

// ---------------------------------------------------------------------------------------------
// GI-PAR (WGR_GI_PROBE_PAR, on by default, =0 = cs_gi_probes above): the same update, ONE
// WORKGROUP PER PROBE with its rays spread over the 32 lanes. cs_gi_probes runs one probe per
// thread, so a batch is 1024 threads -- 16 workgroups on a GPU with 46 SMs, each thread marching
// 24 rays (12 terrain steps and up to 64 voxel steps a ray) one after another: the pass is pure
// latency. Here a batch is 1024 workgroups and a lane traces ray lane, lane + 32, ...; the RSM
// samples are spread the same way. The sums are reduced through workgroup memory and lane 0
// stores exactly what cs_gi_probes stores. Same rays, same directions, same formulas: only the
// order of the float additions differs. This is the DDGI update layout (Majercik et al. 2019,
// "Dynamic Diffuse Global Illumination with Ray-Traced Irradiance Fields", JCGT 8(2); NVIDIA
// RTXGI-DDGI and Flax Engine's DDGI dispatch one thread group per probe the same way).
const PAR_LANES: u32 = 32u;
// 18 ambient-cube + 27 SH-2 + 18 distance-moment sums (mean r, mean r^2, cosine weight) a probe,
// and GI-SKY-SHARE's two luminance sums (direct-light part, everything).
const PAR_VALUES: u32 = 65u;
var<workgroup> par_red: array<f32, 2080>;
const PAR_LUMA: vec3<f32> = vec3<f32>(0.2126, 0.7152, 0.0722);

@compute @workgroup_size(32)
fn cs_gi_probes_par(@builtin(workgroup_id) wid: vec3<u32>, @builtin(local_invocation_index) lane: u32) {
    let nx = u32(gi.dims.x);
    let ny = u32(gi.dims.y);
    let nz = u32(gi.dims.z);
    let total = nx * ny * nz;
    let per_batch = (total + BATCHES - 1u) / BATCHES;
    let batch = u32(gi.dims.w);
    let idx = batch * per_batch + wid.x;
    // Workgroup-uniform: every lane of a workgroup is the same probe.
    if (wid.x >= per_batch || idx >= total) {
        return;
    }
    let px = idx % nx;
    let py = (idx / nx) % ny;
    let pz = idx / (nx * ny);
    let spacing = gi.origin.w;
    let p = gi.origin.xyz + (vec3<f32>(f32(px), f32(py), f32(pz)) + vec3<f32>(0.5, 0.5, 0.5)) * spacing;

    let k = max(u32(gi.knobs.w), 8u);
    let rot = hash11(f32(idx) + 17.0 * gi.dims.w) * 6.2831853;
    let probe_sky = mix(1.0, interior_sky_reach(p), clamp(gi.reset.y, 0.0, 1.0));
    var e0 = vec3<f32>(0.0);
    var e1 = vec3<f32>(0.0);
    var e2 = vec3<f32>(0.0);
    var e3 = vec3<f32>(0.0);
    var e4 = vec3<f32>(0.0);
    var e5 = vec3<f32>(0.0);
    var r0 = 0.0; var r1 = 0.0; var r2 = 0.0; var r3 = 0.0; var r4 = 0.0; var r5 = 0.0;
    var q0 = 0.0; var q1 = 0.0; var q2 = 0.0; var q3 = 0.0; var q4 = 0.0; var q5 = 0.0;
    var c0 = 0.0; var c1 = 0.0; var c2 = 0.0; var c3 = 0.0; var c4 = 0.0; var c5 = 0.0;
    var s0 = vec3<f32>(0.0);
    var sy = vec3<f32>(0.0);
    var sz = vec3<f32>(0.0);
    var sx = vec3<f32>(0.0);
    var axy = vec3<f32>(0.0);
    var ayz = vec3<f32>(0.0);
    var azz = vec3<f32>(0.0);
    var axz = vec3<f32>(0.0);
    var axx = vec3<f32>(0.0);
    // GI-SKY-SHARE: how much of what this probe receives is light a surface sends back from a
    // DIRECT source -- a lamp, a fire, the sun on a wall or a floor -- against everything else
    // (the sky, and surfaces lit only by sky and earlier bounces). shade() lets the room's sky
    // occluders (baked interior sky volume, interior AO) act on the second part only: they say how
    // much SKY reaches a point, and a lamp's bounce inside the room is not sky.
    var lum_dir = 0.0;
    var lum_all = 0.0;
    let w = 4.0 * PI / f32(k);
    for (var i = lane; i < k; i += PAR_LANES) {
        let d = fib_dir(i, k, rot);
        var ray = ray_radiance(p, d, probe_sky, idx);
#ifdef GI_VOXEL
        let vh = vox_march(p, d, min(ray.w, 40.0));
        ray = vec4<f32>(vh.l + (1.0 - vh.a) * ray.rgb, mix(ray.w, vh.t / max(vh.a, 1e-4), vh.a));
        lum_dir += dot(vh.ld, PAR_LUMA) * w;
#endif
        lum_all += dot(ray.rgb, PAR_LUMA) * w;
        let l = ray.rgb * w;
        let dist = ray.w;
        let dsq = dist * dist;
        let wx0 = max(d.x, 0.0);
        let wx1 = max(-d.x, 0.0);
        let wy0 = max(d.y, 0.0);
        let wy1 = max(-d.y, 0.0);
        let wz0 = max(d.z, 0.0);
        let wz1 = max(-d.z, 0.0);
        e0 += l * wx0;
        e1 += l * wx1;
        e2 += l * wy0;
        e3 += l * wy1;
        e4 += l * wz0;
        e5 += l * wz1;
        r0 += dist * wx0; r1 += dist * wx1; r2 += dist * wy0; r3 += dist * wy1; r4 += dist * wz0; r5 += dist * wz1;
        q0 += dsq * wx0; q1 += dsq * wx1; q2 += dsq * wy0; q3 += dsq * wy1; q4 += dsq * wz0; q5 += dsq * wz1;
        c0 += wx0; c1 += wx1; c2 += wy0; c3 += wy1; c4 += wz0; c5 += wz1;
        s0 += l * 0.2820948;
        sy += l * (0.4886025 * d.y);
        sz += l * (0.4886025 * d.z);
        sx += l * (0.4886025 * d.x);
        axy += l * (1.0925484 * d.x * d.y);
        ayz += l * (1.0925484 * d.y * d.z);
        azz += l * (0.3153916 * (3.0 * d.z * d.z - 1.0));
        axz += l * (1.0925484 * d.x * d.z);
        axx += l * (0.5462742 * (d.x * d.x - d.y * d.y));
    }

    // REN-GI-002 sun-proxy gather, its samples over the lanes (see cs_gi_probes).
    var gather_rsm = gi.rsm.w > 0.5;
#ifdef GI_VOXEL
    gather_rsm = gather_rsm && gi.vox_dims.w < 0.5;
#endif
    if (gather_rsm) {
        let clip = gi.rsm_vp * vec4<f32>(p, 1.0);
        let uv = vec2<f32>(clip.x * 0.5 + 0.5, -clip.y * 0.5 + 0.5);
        if (uv.x > 0.0 && uv.x < 1.0 && uv.y > 0.0 && uv.y < 1.0) {
            let res = gi.rsm_meta.y;
            let texel_m = max(gi.rsm_meta.x, 1e-3);
            let radius_px = gi.rsm.x / texel_m;
            let n = max(u32(gi.rsm.y), 4u);
            let area = PI * gi.rsm.x * gi.rsm.x / f32(n);
            let sun = gi_to_sun();
            let sun_col = frame.sun_diffuse.rgb * gi.rsm.z;
            let rot2 = hash11(f32(idx) * 0.37 + 5.0 * gi.dims.w) * 6.2831853;
            for (var s = lane; s < n; s += PAR_LANES) {
                let o = vogel(s, n, rot2) * radius_px;
                let tc = vec2<i32>(clamp(uv * res + o, vec2<f32>(0.0), vec2<f32>(res - 1.0)));
                let alb = textureLoad(rsm_albedo, tc, 0);
                if (alb.a < 0.5) {
                    continue;
                }
                let depth = textureLoad(rsm_depth, tc, 0);
                let ndc = vec2<f32>((f32(tc.x) + 0.5) / res * 2.0 - 1.0, 1.0 - (f32(tc.y) + 0.5) / res * 2.0);
                let wq = gi.rsm_inv_vp * vec4<f32>(ndc, depth, 1.0);
                let q = wq.xyz / wq.w;
                let nq = normalize(textureLoad(rsm_normal, tc, 0).xyz * 2.0 - 1.0);
                let dv = p - q;
                let d2 = max(dot(dv, dv), 0.25);
                let dl = sqrt(d2);
                let dir = dv / dl;
                let cos_q = max(dot(nq, dir), 0.0);
                let cos_sun = max(dot(nq, sun), 0.0);
                if (cos_q <= 0.0 || cos_sun <= 0.0) {
                    continue;
                }
                let l = alb.rgb * sun_col * cos_sun / PI * (area * cos_q / d2);
                let back = -dir;
                lum_all += dot(l, PAR_LUMA);
                lum_dir += dot(l, PAR_LUMA);
                s0 += l * 0.2820948;
                sy += l * (0.4886025 * back.y);
                sz += l * (0.4886025 * back.z);
                sx += l * (0.4886025 * back.x);
                axy += l * (1.0925484 * back.x * back.y);
                ayz += l * (1.0925484 * back.y * back.z);
                azz += l * (0.3153916 * (3.0 * back.z * back.z - 1.0));
                axz += l * (1.0925484 * back.x * back.z);
                axx += l * (0.5462742 * (back.x * back.x - back.y * back.y));
                if (gi.rsm_meta.z > 0.5) {
                    let f = l * (1.0 / 3.0);
                    e0 += f; e1 += f; e2 += f; e3 += f; e4 += f; e5 += f;
                } else {
                    e0 += l * max(back.x, 0.0);
                    e1 += l * max(-back.x, 0.0);
                    e2 += l * max(back.y, 0.0);
                    e3 += l * max(-back.y, 0.0);
                    e4 += l * max(back.z, 0.0);
                    e5 += l * max(-back.z, 0.0);
                }
            }
        }
    }

    // Reduce: every lane writes its 63 partial sums (value-major, lane-minor), then lanes sum a
    // value each over the 32 lanes, into that value's lane-0 slot.
    let L = PAR_LANES;
    par_red[0u * L + lane] = e0.r; par_red[1u * L + lane] = e0.g; par_red[2u * L + lane] = e0.b;
    par_red[3u * L + lane] = e1.r; par_red[4u * L + lane] = e1.g; par_red[5u * L + lane] = e1.b;
    par_red[6u * L + lane] = e2.r; par_red[7u * L + lane] = e2.g; par_red[8u * L + lane] = e2.b;
    par_red[9u * L + lane] = e3.r; par_red[10u * L + lane] = e3.g; par_red[11u * L + lane] = e3.b;
    par_red[12u * L + lane] = e4.r; par_red[13u * L + lane] = e4.g; par_red[14u * L + lane] = e4.b;
    par_red[15u * L + lane] = e5.r; par_red[16u * L + lane] = e5.g; par_red[17u * L + lane] = e5.b;
    par_red[18u * L + lane] = s0.r; par_red[19u * L + lane] = s0.g; par_red[20u * L + lane] = s0.b;
    par_red[21u * L + lane] = sy.r; par_red[22u * L + lane] = sy.g; par_red[23u * L + lane] = sy.b;
    par_red[24u * L + lane] = sz.r; par_red[25u * L + lane] = sz.g; par_red[26u * L + lane] = sz.b;
    par_red[27u * L + lane] = sx.r; par_red[28u * L + lane] = sx.g; par_red[29u * L + lane] = sx.b;
    par_red[30u * L + lane] = axy.r; par_red[31u * L + lane] = axy.g; par_red[32u * L + lane] = axy.b;
    par_red[33u * L + lane] = ayz.r; par_red[34u * L + lane] = ayz.g; par_red[35u * L + lane] = ayz.b;
    par_red[36u * L + lane] = azz.r; par_red[37u * L + lane] = azz.g; par_red[38u * L + lane] = azz.b;
    par_red[39u * L + lane] = axz.r; par_red[40u * L + lane] = axz.g; par_red[41u * L + lane] = axz.b;
    par_red[42u * L + lane] = axx.r; par_red[43u * L + lane] = axx.g; par_red[44u * L + lane] = axx.b;
    par_red[45u * L + lane] = r0; par_red[46u * L + lane] = r1; par_red[47u * L + lane] = r2;
    par_red[48u * L + lane] = r3; par_red[49u * L + lane] = r4; par_red[50u * L + lane] = r5;
    par_red[51u * L + lane] = q0; par_red[52u * L + lane] = q1; par_red[53u * L + lane] = q2;
    par_red[54u * L + lane] = q3; par_red[55u * L + lane] = q4; par_red[56u * L + lane] = q5;
    par_red[57u * L + lane] = c0; par_red[58u * L + lane] = c1; par_red[59u * L + lane] = c2;
    par_red[60u * L + lane] = c3; par_red[61u * L + lane] = c4; par_red[62u * L + lane] = c5;
    par_red[63u * L + lane] = lum_dir; par_red[64u * L + lane] = lum_all;
    workgroupBarrier();
    for (var v = lane; v < PAR_VALUES; v += L) {
        var acc = 0.0;
        for (var j = 0u; j < L; j++) {
            acc += par_red[v * L + j];
        }
        par_red[v * L] = acc;
    }
    workgroupBarrier();
    if (lane != 0u) {
        return;
    }
    let base = idx * 15u;
    let had = state[base].a;
    // GI-SKY-SHARE rides in state[base + 1].a (store_face overwrites it with 1, so read it first)
    // and in the alpha of radiance slab 0 of the sampled texture (always 1 before; no reader).
    let share_prev = select(1.0, state[base + 1u].a, had > 0.5);
    var alpha = clamp(gi.knobs.x, 0.05, 1.0);
    if (had < 0.5 || gi.reset.x > 0.5) {
        alpha = 1.0;
    }
    if (gi.rsm_meta.w > 1.5) {
        for (var f = 0u; f < 9u; f++) {
            let o = (18u + 3u * f) * L;
            store_face(base, f, vec3<f32>(par_red[o], par_red[o + L], par_red[o + 2u * L]), alpha, px, py, pz, ny);
        }
    } else if (gi.rsm_meta.w > 0.5) {
        for (var f = 0u; f < 4u; f++) {
            let o = (18u + 3u * f) * L;
            store_face(base, f, vec3<f32>(par_red[o], par_red[o + L], par_red[o + 2u * L]), alpha, px, py, pz, ny);
        }
        store_face(base, 4u, vec3<f32>(0.0), 1.0, px, py, pz, ny);
        store_face(base, 5u, vec3<f32>(0.0), 1.0, px, py, pz, ny);
    } else {
        for (var f = 0u; f < 6u; f++) {
            let o = 3u * f * L;
            store_face(base, f, vec3<f32>(par_red[o], par_red[o + L], par_red[o + 2u * L]) / PI, alpha, px, py, pz, ny);
        }
    }
    for (var f = 0u; f < 6u; f++) {
        let c = max(par_red[(57u + f) * L], 1e-4);
        store_moments(base, f, par_red[(45u + f) * L] / c, par_red[(51u + f) * L] / c, alpha, px, py, pz, ny);
    }
    // A probe that receives nothing (a dark night sky, no lamp) counts as all sky: the occluders
    // then act on it exactly as before GI-SKY-SHARE.
    let lum_tot = par_red[64u * L];
    let share_now = select(1.0, clamp(1.0 - par_red[63u * L] / lum_tot, 0.0, 1.0), lum_tot > 1e-5);
    let share = clamp(mix(share_prev, share_now, alpha), 0.0, 1.0);
    let s1 = state[base + 1u];
    state[base + 1u] = vec4<f32>(s1.rgb, share);
    textureStore(probes_out, vec3<i32>(i32(px), i32(py), i32(pz)), vec4<f32>(state[base].rgb, share));
}
