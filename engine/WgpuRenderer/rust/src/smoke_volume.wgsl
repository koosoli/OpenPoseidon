// SMK-038: the volumetric smoke field, and the march that turns it into pixels.
//
// FIVE ENTRY POINTS, in the order the frame runs them:
//   cs_clear   -- zero the atomic density accumulator
//   cs_inject  -- SCATTER the frame's smoke particles into it, one workgroup per particle
//   cs_resolve -- accumulator -> a filterable r16float 3D texture
//   fs_march   -- one ray per (low-res) pixel: front-to-back integration, stopping at the
//                 scene depth, with a secondary march toward the sun per sample
//   fs_composite -- nearest-depth upsample of the march over the lit scene
//
// WHY SCATTER AND NOT GATHER. The obvious injection is per-froxel: for each of the
// 128x64x128 = 1,048,576 cells, sum the particles covering it. With the 512-2048 particles
// a burning village produces that is half a billion sphere tests per frame, and it scales
// with the PRODUCT of the two counts. Scattering costs one workgroup per particle and
// touches only the cells that particle actually covers -- a few thousand -- so it scales
// with the particles alone. The price is that the accumulator has to be an atomic buffer
// (WGSL storage textures have no atomics), hence cs_clear and cs_resolve either side of it.

struct Params {
    // xyz = world position of the grid's MIN corner, snapped to the cell size so the field
    // does not crawl as the camera moves; w = cell size in metres.
    origin_cell: vec4<f32>,
    // xyz = grid dimensions in cells; w = march steps along the view ray.
    dims_steps: vec4<f32>,
    // xyz = camera world position; w = scattering albedo.
    cam_albedo: vec4<f32>,
    // xyz = direction TOWARD the sun; w = sun-march step count.
    sun_dir_steps: vec4<f32>,
    // rgb = sun radiance; a = sun-march step length in metres.
    sun_radiance: vec4<f32>,
    // rgb = ambient radiance the smoke picks up from the sky; a = extinction scale.
    ambient_ext: vec4<f32>,
    // x = density scale, y = Henyey-Greenstein g, z = per-ray jitter amount,
    // w = self-shadow strength (0 = flat, 1 = the full sun march).
    tune: vec4<f32>,
    // xy = march target size in pixels, zw = full render target size in pixels.
    sizes: vec4<f32>,
    // Camera-relative (translation-free) inverse view-projection.
    inv_view_proj: mat4x4<f32>,
    // x = particle count this frame; yzw spare.
    counts: vec4<u32>,
};

@group(0) @binding(0) var<uniform> P: Params;
// Fixed-point density accumulator, one u32 per cell. See DENSITY_FIXED below.
@group(0) @binding(1) var<storage, read_write> accum: array<atomic<u32>>;
// The frame's particles, two vec4 each: (xyz world, w radius m) and (x optical density,
// y height above ground, z scattering albedo (< 0: the tuning's), w unused) -- the layout
// WgrSmokeShadowBlob already uses. The accumulator holds two lanes: density in the first
// cell-count words, density x albedo in the second (FIRE-002: a wreck's soot black, a smoke
// grenade's white, in one field).
@group(0) @binding(2) var<storage, read> blobs: array<vec4<f32>>;
// Rgba16Float, not the r16float the density alone would need: rgba16float is the widest
// format that is BOTH storage-writable and filterable in core WebGPU, and the march samples
// this trilinearly. R32Float is storage-writable but not filterable without an optional
// feature, and r16float is not a core storage format at all.
@group(0) @binding(3) var field_out: texture_storage_3d<rgba16float, write>;

// The accumulator is integer, so density is carried as fixed point. 1024 steps per unit of
// extinction is far finer than anything visible and leaves room for ~4 million units of
// overlap before a u32 could wrap, which a 2048-particle plume cannot reach.
const DENSITY_FIXED: f32 = 1024.0;

fn cell_index(c: vec3<i32>) -> u32 {
    let d = vec3<i32>(P.dims_steps.xyz);
    return u32(c.x) + u32(c.y) * u32(d.x) + u32(c.z) * u32(d.x) * u32(d.y);
}

@compute @workgroup_size(64)
fn cs_clear(@builtin(global_invocation_id) gid: vec3<u32>) {
    let d = vec3<u32>(P.dims_steps.xyz);
    let total = d.x * d.y * d.z;
    if (gid.x >= total * 2u) {
        return;
    }
    atomicStore(&accum[gid.x], 0u);
}

// One workgroup per particle; its 64 threads stride the particle's cell bounding box 4 at a
// time on each axis.
@compute @workgroup_size(4, 4, 4)
fn cs_inject(
    @builtin(workgroup_id) wid: vec3<u32>,
    @builtin(local_invocation_id) lid: vec3<u32>,
) {
    if (wid.x >= P.counts.x) {
        return;
    }
    let pr = blobs[wid.x * 2u];
    let dn = blobs[wid.x * 2u + 1u];
    let centre = pr.xyz;
    let radius = max(pr.w, 0.05);
    // Optical density PER METRE. The particle carries the alpha it is being drawn with,
    // which is a whole-puff opacity, not an extinction coefficient -- dividing by the radius
    // is what stops a 20 m artillery puff being twenty times as opaque as a 1 m one for the
    // same authored alpha.
    let sigma = dn.x / radius * P.tune.x;
    if (sigma <= 0.0) {
        return;
    }
    let albedo = select(P.cam_albedo.w, clamp(dn.z, 0.0, 1.0), dn.z >= 0.0);
    let dims_u = vec3<u32>(P.dims_steps.xyz);
    let total = dims_u.x * dims_u.y * dims_u.z;

    let cell = P.origin_cell.w;
    let inv_cell = 1.0 / cell;
    let dims = vec3<i32>(P.dims_steps.xyz);
    let lo = vec3<i32>(floor((centre - vec3<f32>(radius) - P.origin_cell.xyz) * inv_cell));
    let hi = vec3<i32>(ceil((centre + vec3<f32>(radius) - P.origin_cell.xyz) * inv_cell));
    let lo_c = max(lo, vec3<i32>(0, 0, 0));
    let hi_c = min(hi, dims - vec3<i32>(1, 1, 1));

    var z: i32 = lo_c.z + i32(lid.z);
    loop {
        if (z > hi_c.z) { break; }
        var y: i32 = lo_c.y + i32(lid.y);
        loop {
            if (y > hi_c.y) { break; }
            var x: i32 = lo_c.x + i32(lid.x);
            loop {
                if (x > hi_c.x) { break; }
                let world = P.origin_cell.xyz + (vec3<f32>(f32(x), f32(y), f32(z)) + 0.5) * cell;
                let t = length(world - centre) / radius;
                if (t < 1.0) {
                    // Smooth, compactly supported kernel: 1 at the centre, 0 with zero slope
                    // at the rim, so a puff does not show its own bounding sphere as an edge.
                    let f = 1.0 - t * t;
                    let w = f * f;
                    let ci = cell_index(vec3<i32>(x, y, z));
                    atomicAdd(&accum[ci], u32(sigma * w * DENSITY_FIXED));
                    atomicAdd(&accum[total + ci], u32(sigma * w * albedo * DENSITY_FIXED));
                }
                x = x + 4;
            }
            y = y + 4;
        }
        z = z + 4;
    }
}

// FIRE-GHOSTS: the smoke of fire boxes given up to new bursts (fire_ghost.wgsl cs_ghost wrote each
// as a lattice of puffs). Each frame they are written after the frame's own puffs, carried on by
// their box's drift, swelling and thinning, so cs_inject draws them like any other puff.
struct GhostParams {
    // per slot: (drift x, rise, drift z (m/s), age s), (strength 0..1, swell 1/s, 0, 0)
    slots: array<vec4<f32>, 48>,
    // x: the first puff written (the frame's own puff count), y: density scale, z: extinction,
    // w: puffs per slot
    info: vec4<f32>,
};
@group(2) @binding(0) var<uniform> GP: GhostParams;
@group(2) @binding(1) var<storage, read> ghostBase: array<vec4<f32>>;
@group(2) @binding(2) var<storage, read_write> blobsOut: array<vec4<f32>>;

@compute @workgroup_size(64)
fn cs_ghost_emit(@builtin(global_invocation_id) gid: vec3<u32>) {
    let per = u32(GP.info.w);
    let k = gid.x;
    if (k >= per * 24u) { return; }
    let slot = k / per;
    let d = GP.slots[slot * 2u];
    let e = GP.slots[slot * 2u + 1u];
    let base = ghostBase[k * 2u];
    let dn = ghostBase[k * 2u + 1u];
    let out = (u32(GP.info.x) + k) * 2u;
    if (e.x <= 0.0 || dn.x <= 0.0) {
        blobsOut[out] = vec4<f32>(0.0, 0.0, 0.0, 0.05);
        blobsOut[out + 1u] = vec4<f32>(0.0);
        return;
    }
    let age = d.w;
    let r = base.w * (1.0 + e.y * age);
    // GHOST-SCATTER (e.z, 1/s; 0: off): each puff wanders off on its own heading at e.z of its radius a second, so the
    // handed-over cloud spreads and breaks up as it thins instead of flying on as one rigid set
    let kh = k * 2654435761u;
    let wander = (vec3<f32>(f32(kh & 1023u), f32((kh >> 10u) & 1023u), f32((kh >> 20u) & 1023u)) / 1023.0 - 0.5)
        * vec3<f32>(2.0, 1.0, 2.0) * (e.z * base.w * age);
    // the extinction the lattice cell had, as cs_inject's per-puff optical density: a lattice of
    // these kernels (spacing h, radius r) sums to 0.957 r^3 / h^3 of one peak
    let dnx = dn.x * dn.y / (max(GP.info.y * GP.info.z, 1e-6) * 0.957 * r * r) * e.x;
    // SMOKE-WIND: d.xyz is how far the puffs have drifted (m), integrated on the CPU against the
    // wind as it changes (it was a fixed drift times the age)
    blobsOut[out] = vec4<f32>(base.xyz + d.xyz + wander, r);
    blobsOut[out + 1u] = vec4<f32>(dnx, 0.0, dn.z, 0.0);
}

@compute @workgroup_size(4, 4, 4)
fn cs_resolve(@builtin(global_invocation_id) gid: vec3<u32>) {
    let d = vec3<u32>(P.dims_steps.xyz);
    if (gid.x >= d.x || gid.y >= d.y || gid.z >= d.z) {
        return;
    }
    let ci = cell_index(vec3<i32>(gid));
    let v = f32(atomicLoad(&accum[ci])) / DENSITY_FIXED;
    let va = f32(atomicLoad(&accum[d.x * d.y * d.z + ci])) / DENSITY_FIXED;
    let albedo = select(P.cam_albedo.w, va / max(v, 1e-6), v > 1e-4);
    textureStore(field_out, vec3<i32>(gid), vec4<f32>(v, albedo, 0.0, 0.0));
}

// ---------------------------------------------------------------- march + composite

@group(1) @binding(0) var field: texture_3d<f32>;
@group(1) @binding(1) var field_samp: sampler;
@group(1) @binding(2) var scene_depth: texture_depth_2d;
@group(1) @binding(3) var march_result: texture_2d<f32>;

fn fullscreen(vi: u32) -> vec4<f32> {
    let x = f32((vi << 1u) & 2u) * 2.0 - 1.0;
    let y = f32(vi & 2u) * 2.0 - 1.0;
    return vec4<f32>(x, y, 0.0, 1.0);
}

@vertex
fn vs_fullscreen(@builtin(vertex_index) vi: u32) -> @builtin(position) vec4<f32> {
    return fullscreen(vi);
}

// Camera-relative world position of the surface at this NDC and reversed-Z depth.
fn unproject(ndc: vec2<f32>, depth_rev: f32) -> vec3<f32> {
    let p = P.inv_view_proj * vec4<f32>(ndc, 1.0 - depth_rev, 1.0);
    return p.xyz / p.w;
}

fn density_at(world: vec3<f32>) -> f32 {
    return field_at(world).x;
}

// x: density (faded at the walls), y: the cell's scattering albedo
fn field_at(world: vec3<f32>) -> vec2<f32> {
    let dims = P.dims_steps.xyz;
    let uvw = (world - P.origin_cell.xyz) / (dims * P.origin_cell.w);
    if (uvw.x < 0.0 || uvw.x > 1.0 || uvw.y < 0.0 || uvw.y > 1.0 || uvw.z < 0.0 || uvw.z > 1.0) {
        return vec2<f32>(0.0, P.cam_albedo.w);
    }
    // FADE OUT AT THE BOX WALLS. Without this the grid announces itself: a dense plume that
    // reaches a wall is cut off along a dead-straight line in mid-air, which is exactly what
    // the first capture showed -- two horizontal edges across the sky where the box's top and
    // far faces are. Six percent of the box on each side is enough to hide the seam and is
    // cheap (three smoothsteps, no extra taps).
    let edge = min(min(uvw.x, uvw.y), uvw.z);
    let edge2 = min(min(1.0 - uvw.x, 1.0 - uvw.y), 1.0 - uvw.z);
    let fade = smoothstep(0.0, 0.06, min(edge, edge2));
    let s = textureSampleLevel(field, field_samp, uvw, 0.0);
    return vec2<f32>(s.r * fade, s.g);
}

// Slab test against the grid box, in camera-relative space.
fn box_span(origin: vec3<f32>, dir: vec3<f32>) -> vec2<f32> {
    let dims = P.dims_steps.xyz;
    let lo = P.origin_cell.xyz - P.cam_albedo.xyz;
    let hi = lo + dims * P.origin_cell.w;
    let inv = 1.0 / dir;
    let t0 = (lo - origin) * inv;
    let t1 = (hi - origin) * inv;
    let tmin = min(t0, t1);
    let tmax = max(t0, t1);
    let near = max(max(tmin.x, tmin.y), tmin.z);
    let far = min(min(tmax.x, tmax.y), tmax.z);
    return vec2<f32>(max(near, 0.0), far);
}

// Henyey-Greenstein. Smoke forward-scatters, which is why a plume between you and the sun
// glows at its rim instead of being a uniform grey lump.
fn phase_hg(cos_t: f32, g: f32) -> f32 {
    let g2 = g * g;
    let denom = 1.0 + g2 - 2.0 * g * cos_t;
    return (1.0 - g2) / (4.0 * 3.14159265 * max(denom * sqrt(max(denom, 1e-4)), 1e-4));
}

// Transmittance from a sample toward the sun, by a short second march through the same
// field. This is the term a billboard cannot have at all: the CPU approximation SMK-035
// added guesses optical depth from a particle's AGE, because a sprite has no field to look
// through. Here there is one.
fn sun_transmittance(world_start: vec3<f32>) -> f32 {
    let steps = i32(P.sun_dir_steps.w);
    if (steps <= 0) {
        return 1.0;
    }
    let step_len = P.sun_radiance.a;
    let dir = P.sun_dir_steps.xyz;
    var tau: f32 = 0.0;
    var i: i32 = 0;
    loop {
        if (i >= steps) { break; }
        // Widening steps: near the sample the field matters most, far away a coarse read
        // is enough, and this reaches several times further for the same tap count.
        let t = step_len * (f32(i) + 0.5) * (1.0 + f32(i) * 0.5);
        tau = tau + density_at(world_start + dir * t) * step_len * (1.0 + f32(i) * 0.5);
        i = i + 1;
    }
    return exp(-tau * P.ambient_ext.a);
}

@fragment
fn fs_march(@builtin(position) frag: vec4<f32>) -> @location(0) vec4<f32> {
    let size = max(P.sizes.xy, vec2<f32>(1.0, 1.0));
    let ndc = vec2<f32>(frag.x / size.x * 2.0 - 1.0, 1.0 - frag.y / size.y * 2.0);

    // Scene depth at this low-res pixel's centre, point-sampled from the FULL-res buffer.
    let full = vec2<i32>(vec2<f32>(P.sizes.zw) * (frag.xy / size));
    let depth = textureLoad(scene_depth, full, 0);

    // The ray direction is the NEAR-plane point in camera-relative space (forward NDC z 0),
    // exactly as the god-ray march builds it. Unprojecting the FAR plane instead looks
    // equivalent and is not: this projection has an infinite far plane, so w goes to zero
    // there and the divide blows up.
    let dir = normalize(unproject(ndc, 1.0));
    // How far to march: to the first opaque surface, or to the grid's far wall for a sky
    // pixel. Stopping at the scene depth is what makes the smoke intersect the world
    // correctly with no per-sprite trick at all.
    var limit: f32 = 1.0e9;
    if (depth > 1.0e-6) {
        limit = length(unproject(ndc, depth));
    }
    let span = box_span(vec3<f32>(0.0, 0.0, 0.0), dir);
    let t_start = span.x;
    let t_end = min(span.y, limit);
    if (t_end <= t_start) {
        return vec4<f32>(0.0, 0.0, 0.0, 1.0);
    }

    let steps = i32(P.dims_steps.w);
    let dt = (t_end - t_start) / f32(steps);
    // Per-pixel jitter breaks the step planes into noise, which the upsample and the eye
    // both tolerate far better than banding.
    let jitter = fract(sin(dot(frag.xy, vec2<f32>(12.9898, 78.233))) * 43758.5453) * P.tune.z;

    let cos_t = dot(dir, P.sun_dir_steps.xyz);
    let phase = phase_hg(cos_t, P.tune.y);
    let ext = P.ambient_ext.a;
    var transmittance: f32 = 1.0;
    var inscatter = vec3<f32>(0.0, 0.0, 0.0);
    var i: i32 = 0;
    loop {
        if (i >= steps) { break; }
        let t = t_start + (f32(i) + jitter) * dt;
        let rel = dir * t;
        let world = rel + P.cam_albedo.xyz;
        let fa = field_at(world);
        let d = fa.x;
        let albedo = fa.y;
        if (d > 1.0e-4) {
            let sigma_t = d * ext;
            let sun_t = mix(1.0, sun_transmittance(world), P.tune.w);
            let lit = P.sun_radiance.rgb * (sun_t * phase) + P.ambient_ext.rgb;
            // Energy-conserving front-to-back: integrate the step analytically rather than
            // multiplying by dt, so the result does not change when the step count does.
            let step_t = exp(-sigma_t * dt);
            let integrated = (1.0 - step_t) * albedo;
            inscatter = inscatter + transmittance * integrated * lit;
            transmittance = transmittance * step_t;
            if (transmittance < 0.003) {
                break;
            }
        }
        i = i + 1;
    }
    return vec4<f32>(inscatter, transmittance);
}

@fragment
fn fs_composite(@builtin(position) frag: vec4<f32>) -> @location(0) vec4<f32> {
    return composite_at(frag.xy, textureLoad(scene_depth, vec2<i32>(frag.xy), 0));
}

// The bilateral composite of one full-res pixel against the surface depth `my_depth`.
fn composite_at(frag_xy: vec2<f32>, my_depth: f32) -> vec4<f32> {
    let low = vec2<i32>(P.sizes.xy);
    let full_size = max(P.sizes.zw, vec2<f32>(1.0, 1.0));
    let ratio = P.sizes.xy / full_size;

    // BILATERAL upsample, not a nearest-depth PICK. The pick was tried first and dithers
    // visibly on a flat wall: neighbouring low-res texels differ because the march is
    // jittered per pixel, and a hard winner-takes-all choice between them turns that noise
    // into a 2x2 checkerboard across the whole surface. Weighting the four instead averages
    // the jitter away, which is what the jitter is for, while the depth term still stops
    // smoke that marched past a foreground silhouette bleeding back over it.
    let f = frag_xy * ratio - 0.5;
    let base = floor(f);
    let frac = f - base;
    let bi = vec2<i32>(base);

    var acc = vec4<f32>(0.0, 0.0, 0.0, 0.0);
    var wsum: f32 = 0.0;
    var j: i32 = 0;
    loop {
        if (j >= 4) { break; }
        let o = vec2<i32>(j & 1, j >> 1);
        let c = clamp(bi + o, vec2<i32>(0, 0), low - vec2<i32>(1, 1));
        // Bilinear weight of this corner.
        let wx = select(1.0 - frac.x, frac.x, o.x == 1);
        let wy = select(1.0 - frac.y, frac.y, o.y == 1);
        // Depth similarity. Reversed-Z device depth is wildly non-linear, so compare the
        // RELATIVE difference -- which for this projection is proportional to the relative
        // difference in eye depth and needs no matrix.
        let cf = clamp(vec2<i32>((vec2<f32>(c) + 0.5) / ratio),
                       vec2<i32>(0, 0), vec2<i32>(full_size) - vec2<i32>(1, 1));
        let d = textureLoad(scene_depth, cf, 0);
        let rel = abs(d - my_depth) / max(max(d, my_depth), 1.0e-6);
        let w = wx * wy * exp(-rel * 24.0) + 1.0e-4;
        acc = acc + textureLoad(march_result, c, 0) * w;
        wsum = wsum + w;
        j = j + 1;
    }
    // Premultiplied: the pipeline blends src * 1 + dst * srcAlpha, so alpha carries the
    // ray's surviving transmittance and rgb the light the volume added.
    return acc / wsum;
}

// (OP, AA-SMOKE-MS, 2026-11-05) The composite is a full-screen draw over the MSAA scene: one
// shade per pixel, written to every sample, against the farthest-sample depth. Where smoke stands
// behind a silhouette (a column of smoke behind a tree or a roof) every edge pixel took the far
// side's smoke on all its samples, the near object's included, and the edge turned into stairs --
// the same failure AA-HORIZON fixed for the clouds. Here a pixel's samples are split into a near
// and a far cluster (geometric mean of the nearest and farthest depth): the main draw shades the
// far cluster (or the whole pixel when its depths agree), the edge draw the near cluster, each
// through @builtin(sample_mask). Pixels the smoke does not touch leave after the four low-res
// march loads, before any multisampled read.
override ms_count: u32 = 4u;
@group(1) @binding(4) var scene_depth_ms: texture_depth_multisampled_2d;

struct MsOut {
    @location(0) color: vec4<f32>,
    @builtin(sample_mask) mask: u32,
};

struct MsSplit {
    near: u32,      // samples of the near cluster (0 = depths agree, shade the pixel once)
    d_near: f32,    // nearest sample's depth (reversed-Z: larger = nearer)
    d_far: f32,     // farthest sample's depth (0 = sky)
};

fn ms_all() -> u32 {
    return (1u << ms_count) - 1u;
}

fn ms_split(px: vec2<i32>) -> MsSplit {
    var r: MsSplit;
    r.near = 0u;
    r.d_near = 0.0;
    r.d_far = 1.0;
    for (var s = 0u; s < ms_count; s = s + 1u) {
        let d = textureLoad(scene_depth_ms, px, i32(s));
        r.d_near = max(r.d_near, d);
        r.d_far = min(r.d_far, d);
    }
    // Depth is ~1/distance, so this compares relative distance: under 8 % apart is one surface.
    if (r.d_near <= 0.0 || (r.d_near - r.d_far) < 0.08 * r.d_near) {
        return r;
    }
    let mid = sqrt(r.d_near * max(r.d_far, 0.0));
    for (var s = 0u; s < ms_count; s = s + 1u) {
        if (textureLoad(scene_depth_ms, px, i32(s)) > mid) {
            r.near = r.near | (1u << s);
        }
    }
    return r;
}

// True when none of the four low-res march texels around this pixel carries smoke.
fn smoke_clear(frag_xy: vec2<f32>) -> bool {
    let low = vec2<i32>(P.sizes.xy);
    let full_size = max(P.sizes.zw, vec2<f32>(1.0, 1.0));
    let bi = vec2<i32>(floor(frag_xy * (P.sizes.xy / full_size) - 0.5));
    var clear = true;
    for (var j = 0; j < 4; j = j + 1) {
        let c = clamp(bi + vec2<i32>(j & 1, j >> 1), vec2<i32>(0, 0), low - vec2<i32>(1, 1));
        let m = textureLoad(march_result, c, 0);
        clear = clear && m.a > 0.999 && dot(m.rgb, vec3<f32>(1.0)) < 1.0e-5;
    }
    return clear;
}

@fragment
fn fs_composite_ms(@builtin(position) frag: vec4<f32>) -> MsOut {
    var o: MsOut;
    o.mask = ms_all();
    if (smoke_clear(frag.xy)) {
        o.color = vec4<f32>(0.0, 0.0, 0.0, 1.0);
        return o;
    }
    let px = vec2<i32>(frag.xy);
    let k = ms_split(px);
    o.color = composite_at(frag.xy, k.d_far);
    if (k.near != 0u) {
        o.mask = ms_all() & ~k.near;
    }
    return o;
}

@fragment
fn fs_composite_ms_edge(@builtin(position) frag: vec4<f32>) -> MsOut {
    if (smoke_clear(frag.xy)) {
        discard;
    }
    let k = ms_split(vec2<i32>(frag.xy));
    if (k.near == 0u) {
        discard;
    }
    var o: MsOut;
    o.color = composite_at(frag.xy, k.d_near);
    o.mask = k.near;
    return o;
}
