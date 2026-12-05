// FROXEL-FOG (visual-gap audit item 2, WGR_FROXEL_FOG): one view-aligned froxel volume of lit
// participating medium, in the shape of Godot 4's volumetric fog (volumetric_fog.glsl /
// volumetric_fog_process.glsl, MIT) and Wronski 2014 (AC4) / Hillaire 2015 (Frostbite):
//
//   cs_inject    per froxel: density (ground mist + the god rays' aerosol haze), in-scattered sun
//                through cloud, terrain and the cascade shadow map, sky ambient (SH), and every
//                selected local light through the existing local shadow atlas. Temporally
//                reprojected and blended with the previous frame (slice jitter hides the 64 slices).
//   cs_integrate per screen column, front to back, Frostbite's energy-conserving segment integral.
//   fs_apply     scene = scene * T + S at each pixel's distance (blend One / SrcAlpha).
//
// What it replaces and what it leaves (no double counting):
//   * the god-ray march now STARTS where this volume ends (godrays.wgsl tune2.y), so sun shafts
//     inside FROXEL_LENGTH come from here (with mist extinction) and beyond it from the march,
//     composited first so the near volume attenuates them;
//   * the aerosol haze term is in-scatter only, as the god rays were: the engine's distance fog
//     and aerial-perspective froxel keep the bulk extinction of the air;
//   * the ground mist is the new medium: it scatters and absorbs. Layered ASL fog (off by
//     default) is a separate, authored medium and is left alone.
//
// The occlusion helpers are copies of godrays.wgsl's (same structs, same conventions), and the
// local-light evaluation is layered_fog.wgsl's fog_local_incident with the same light encoding.

struct Froxel {
    inv_view_proj: mat4x4<f32>, // camera-relative, forward NDC (z = 1 - stored reversed depth)
    prev_view_proj: mat4x4<f32>, // previous frame, camera-relative to prev_cam
    cam_pos: vec4<f32>,   // xyz absolute camera, w = frame index
    prev_cam: vec4<f32>,  // xyz previous camera, w = history valid (0/1)
    sun: vec4<f32>,       // xyz toward the sun, w = elevation fade
    sun_color: vec4<f32>, // rgb scene-linear sun radiance (x open air), w = haze intensity
    medium: vec4<f32>,    // x haze sigma at sea level, y aerosol scale height, z mist sigma, w mist height
    medium2: vec4<f32>,   // x mist albedo, y mist HG g, z haze HG g, w ambient gain
    volume: vec4<f32>,    // x length (m), y W, z H, w D
    cloud_map: vec4<f32>, // CLD-020 map: xy min corner, z 1/span, w strength
    ctl: vec4<f32>,       // x local lights, y cloud influence, z local gain, w temporal blend
    terrain: vec4<f32>,   // heightmap origin xy, grid (m), enabled
    terrain_size: vec4<f32>, // heightmap width, height
};

struct TerrainShadow {
    origin: vec2<f32>,
    inv_span: vec2<f32>,
    half_texel: vec2<f32>,
    enabled: f32,
    pad: f32,
};

struct Csm {
    vp: array<mat4x4<f32>, 4>,
    splits: vec4<f32>,
    radius: vec4<f32>,
    ctl: vec4<f32>,
    ctlb: vec4<f32>,
    forward: vec4<f32>,
    sun: vec4<f32>,
    local_vp: array<mat4x4<f32>, 24>,
    local_ctl: vec4<f32>,
};

struct LocalLight { pos: vec4<f32>, diffuse: vec4<f32>, ambient: vec4<f32>, dir: vec4<f32>, };
struct SkySh { c: array<vec4<f32>, 18>, };

@group(0) @binding(0) var<uniform> fx: Froxel;
@group(0) @binding(1) var cloud_shadow_tex: texture_2d<f32>;
@group(0) @binding(2) var lin_samp: sampler;
@group(0) @binding(3) var shadow_mask: texture_2d<f32>;
@group(0) @binding(4) var<uniform> shadow_map: TerrainShadow;
@group(0) @binding(5) var csm_tex: texture_depth_2d_array;
@group(0) @binding(6) var csm_cmp: sampler_comparison;
@group(0) @binding(7) var<uniform> csm: Csm;
@group(0) @binding(8) var heightmap: texture_2d<f32>;
@group(0) @binding(9) var<storage, read> lights: array<LocalLight>;
@group(0) @binding(10) var<storage, read> sky_sh: SkySh;
@group(0) @binding(11) var light_prev: texture_3d<f32>;
@group(0) @binding(12) var light_out: texture_storage_3d<rgba16float, write>;

const PI4: f32 = 12.566370614;

fn hg_phase(cos_t: f32, g: f32) -> f32 {
    let g2 = g * g;
    let denom = 1.0 + g2 - 2.0 * g * cos_t;
    return (1.0 - g2) / (PI4 * pow(max(denom, 1.0e-4), 1.5));
}

fn ign(p: vec2<f32>) -> f32 {
    return fract(52.9829189 * fract(dot(p, vec2<f32>(0.06711056, 0.00583715))));
}

fn srgb_to_linear(c: vec3<f32>) -> vec3<f32> {
    let lo = c / 12.92;
    let hi = pow((max(c, vec3<f32>(0.0)) + 0.055) / 1.055, vec3<f32>(2.4));
    return select(hi, lo, c <= vec3<f32>(0.04045));
}

// The froxel slice distribution: distance along the ray t = L * w^2 (Godot's detail spread 2),
// w in [0, 1]; a texel z covers w in [z / D, (z + 1) / D].
fn slice_distance(w: f32) -> f32 {
    return fx.volume.x * w * w;
}

fn view_ray(uv: vec2<f32>) -> vec3<f32> {
    let ndc = vec2<f32>(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0);
    let h = fx.inv_view_proj * vec4<f32>(ndc, 0.0, 1.0);
    return normalize(h.xyz / h.w);
}

fn terrain_occlusion(world_xz: vec2<f32>, world_y: f32) -> f32 {
    if (shadow_map.enabled < 0.5) {
        return 0.0;
    }
    let uv = (world_xz - shadow_map.origin) * shadow_map.inv_span + shadow_map.half_texel;
    if (uv.x < 0.0 || uv.x > 1.0 || uv.y < 0.0 || uv.y > 1.0) {
        return 0.0;
    }
    let sm = textureSampleLevel(shadow_mask, lin_samp, uv, 0.0);
    let lit = smoothstep(sm.r - sm.g, sm.r + sm.g + 1.0e-3, world_y);
    return clamp(sm.b * (1.0 - lit), 0.0, 1.0);
}

fn csm_occlusion(pos: vec3<f32>) -> f32 {
    let n = i32(csm.ctl.x);
    if (n <= 0) {
        return 0.0;
    }
    let omni_n = i32(csm.ctl.y);
    let eye_depth = dot(pos, csm.forward.xyz);
    let dist3d = length(pos);
    var ci = n;
    for (var i = 0; i < 4; i++) {
        if (i >= n) {
            break;
        }
        let metric = select(eye_depth, dist3d, i < omni_n);
        if (metric <= csm.splits[i]) {
            ci = i;
            break;
        }
    }
    if (ci >= n) {
        return 0.0;
    }
    let cp = csm.vp[ci] * vec4<f32>(pos, 1.0);
    let sc = cp.xyz / cp.w;
    let suv = vec2<f32>(sc.x * 0.5 + 0.5, 0.5 - sc.y * 0.5);
    if (suv.x <= 0.0 || suv.x >= 1.0 || suv.y <= 0.0 || suv.y >= 1.0 || sc.z <= 0.0 || sc.z >= 1.0) {
        return 0.0;
    }
    let bias = csm.ctl.w * f32(ci + 1) * f32(ci + 1);
    let lit = textureSampleCompareLevel(csm_tex, csm_cmp, suv, ci, sc.z - bias);
    let fade = clamp((csm.splits[n - 1] - eye_depth) / max(csm.ctl.z, 0.001), 0.0, 1.0);
    return (1.0 - lit) * fade;
}

const CLOUD_MAP_EDGE_FADE: f32 = 0.85;

fn cloud_visibility(world: vec3<f32>, sun: vec3<f32>) -> f32 {
    let strength = clamp(fx.cloud_map.w, 0.0, 1.0);
    let influence = clamp(fx.ctl.y, 0.0, 1.0);
    let drop = world.y / max(sun.y, 0.05);
    let ground_xz = world.xz - sun.xz * drop;
    let uv = (ground_xz - fx.cloud_map.xy) * fx.cloud_map.z;
    if (uv.x < 0.0 || uv.x > 1.0 || uv.y < 0.0 || uv.y > 1.0) {
        return 1.0;
    }
    let texel = textureSampleLevel(cloud_shadow_tex, lin_samp, uv, 0.0);
    var vis = 1.0;
    if (strength > 0.001 && influence > 0.001) {
        var transmit = clamp(texel.r, 0.0, 1.0);
        if (strength > 0.25) {
            transmit = clamp(1.0 - (1.0 - transmit) / strength, 0.0, 1.0);
        }
        vis = mix(1.0, transmit, influence);
    }
    // smoke (.g) is its own occluder, as in the god rays
    vis = vis * clamp(texel.g, 0.0, 1.0);
    let edge = max(abs(uv.x - 0.5), abs(uv.y - 0.5)) * 2.0;
    let keep = 1.0 - smoothstep(CLOUD_MAP_EDGE_FADE, 1.0, edge);
    return mix(1.0, vis, keep);
}

// Ground height under a world xz (bilinear over the heightmap); sea level off the map.
fn ground_height(xz: vec2<f32>) -> f32 {
    if (fx.terrain.w < 0.5 || fx.terrain.z <= 0.0) {
        return 0.0;
    }
    let size = vec2<i32>(fx.terrain_size.xy);
    let cell = (xz - fx.terrain.xy) / fx.terrain.z;
    if (any(cell < vec2<f32>(0.0)) || any(cell >= vec2<f32>(size - vec2<i32>(1)))) {
        return 0.0;
    }
    let ij = vec2<i32>(floor(cell));
    let q = fract(cell);
    let a = textureLoad(heightmap, ij, 0).r;
    let b = textureLoad(heightmap, ij + vec2<i32>(1, 0), 0).r;
    let c = textureLoad(heightmap, ij + vec2<i32>(0, 1), 0).r;
    let d = textureLoad(heightmap, ij + vec2<i32>(1, 1), 0).r;
    return mix(mix(a, b, q.x), mix(c, d, q.x), q.y);
}

// Sky ambient for the scattered direction: the upper-hemisphere SH convolved with HG (zonal
// scaling by g^l), as layered_fog_optics.wgsl fog_sky_ambient.
fn sky_ambient(ray: vec3<f32>, g: f32) -> vec3<f32> {
    let gg = clamp(g, -0.95, 0.95);
    let x = ray.x;
    let y = ray.y;
    let z = ray.z;
    let l0 = sky_sh.c[9].rgb * 0.282095;
    let l1 = (sky_sh.c[10].rgb * y + sky_sh.c[11].rgb * z + sky_sh.c[12].rgb * x) * 0.488603;
    let l2 = sky_sh.c[13].rgb * (1.092548 * x * y) + sky_sh.c[14].rgb * (1.092548 * y * z)
        + sky_sh.c[15].rgb * (0.315392 * (3.0 * z * z - 1.0)) + sky_sh.c[16].rgb * (1.092548 * x * z)
        + sky_sh.c[17].rgb * (0.546274 * (x * x - y * y));
    return max(l0 + gg * l1 + gg * gg * l2, vec3<f32>(0.0));
}

// Local shadow atlas lookup, layered_fog.wgsl fog_local_visibility.
fn local_visibility(rel: vec3<f32>, slot: i32) -> f32 {
    if (slot < 0 || slot >= 24 || !(csm.local_ctl.x > f32(slot)) || !(csm.local_ctl.z > 0.0)) { return 1.0; }
    let clip = csm.local_vp[slot] * vec4<f32>(rel, 1.0);
    if (!(clip.w > 0.0) || !all(abs(clip) < vec4<f32>(1e30))) { return 1.0; }
    let ndc = clip.xyz / clip.w;
    if (any(abs(ndc.xy) > vec2<f32>(1.0)) || ndc.z < 0.0 || ndc.z > 1.0) { return 1.0; }
    let layer = i32(csm.local_ctl.w);
    if (layer < 0 || layer >= i32(textureNumLayers(csm_tex))) { return 1.0; }
    let texel = min(csm.local_ctl.z, 0.125);
    var cell = vec2<f32>(f32(slot % 8), f32(slot / 8)) * 0.125;
    var tile = 0.125;
    if (fract(csm.local_ctl.w) > 0.1) {
        tile = floor(1.0 / (6.0 * texel) + 1e-3) * texel;
        if (slot == 0) {
            cell = vec2<f32>(0.0);
            tile = 3.0 * tile;
        } else {
            let c = slot - 1;
            var cx = 0;
            var cy = 0;
            if (c < 9) { cx = 3 + c % 3; cy = c / 3; } else { cx = (c - 9) % 6; cy = 3 + (c - 9) / 6; }
            cell = vec2<f32>(f32(cx), f32(cy)) * tile;
        }
    }
    let uv_tile = ndc.xy * vec2<f32>(0.5, -0.5) + 0.5;
    let uv = clamp(cell + uv_tile * tile, cell + texel * 0.5, cell + vec2<f32>(tile - texel * 0.5));
    let visible = textureSampleCompareLevel(csm_tex, csm_cmp, uv, layer, ndc.z - 0.0004);
    return mix(1.0, visible, clamp(csm.local_ctl.y, 0.0, 1.0));
}

fn local_cube_face(from_light: vec3<f32>) -> i32 {
    let a = abs(from_light);
    if (a.x >= a.y && a.x >= a.z) { return select(1, 0, from_light.x > 0.0); }
    if (a.y >= a.z) { return select(3, 2, from_light.y > 0.0); }
    return select(5, 4, from_light.z > 0.0);
}

// In-scattered radiance per unit scattering coefficient from every selected local light; the same
// decoding as layered_fog.wgsl fog_local_incident (TUNNEL-LIGHT reach, spot cone, LAMP-CORE flat
// core, Unreal window), minus its fog-to-light transmission (the froxel medium is thin).
fn local_incident(p: vec3<f32>, rel: vec3<f32>, ray: vec3<f32>, g: f32) -> vec3<f32> {
    var source = vec3<f32>(0.0);
    let n = min(u32(fx.ctl.x), 16u);
    for (var i = 0u; i < n; i = i + 1u) {
        let light = lights[i];
        let to_light = light.pos.xyz - p;
        let distance2 = dot(to_light, to_light);
        let core2 = light.pos.w * light.pos.w;
        let axis_len = length(light.dir.xyz);
        let reach_multiplier = select(select(10.0, light.dir.x, light.dir.x > 0.0), select(10.0, axis_len, axis_len > 1.01), light.dir.w > 0.5);
        let end2 = core2 * reach_multiplier * reach_multiplier;
        if (distance2 >= end2 || distance2 <= 1e-8 || core2 <= 0.0) { continue; }
        let direction = to_light * inverseSqrt(distance2);
        var cone = 1.0;
        var slot = -1;
        if (light.dir.w > 0.5) {
            let inside = -dot(direction, light.dir.xyz / max(axis_len, 1e-6));
            if (inside <= 0.0) { continue; }
            let cosine2 = inside * inside;
            let outer2 = select(0.95677279, light.diffuse.w, light.diffuse.w > 0.0);
            if (cosine2 < outer2) { continue; }
            let outer = acos(sqrt(clamp(outer2, 0.0, 1.0)));
            let angle = acos(clamp(inside, 0.0, 1.0));
            let t = clamp((outer - angle) / max(outer, 1e-4), 0.0, 1.0);
            let shape = abs(light.ambient.w);
            cone = pow(t * t * (3.0 - 2.0 * t), select(1.0, shape, shape > 0.0));
            if (light.dir.w > 1.5) { slot = i32(light.dir.w) - 2; }
        } else if (light.dir.w < -0.5) {
            slot = i32(-light.dir.w) - 1 + local_cube_face(-to_light);
        }
        if (cone <= 0.0) { continue; }
        let d_frac = sqrt(distance2 / end2);
        var fade = 1.0 - smoothstep(0.85, 1.0, d_frac);
        if (light.ambient.w < 0.0) {
            let x2 = clamp(d_frac, 0.0, 1.0) * clamp(d_frac, 0.0, 1.0);
            let w = clamp(1.0 - x2 * x2, 0.0, 1.0);
            fade = w * w;
        }
        let flat_q = 1.0 - 2.0 * fract(abs(light.dir.w));
        let attenuation = min(1.0 / (flat_q * flat_q), core2 / max(distance2, 1e-8)) * fade;
        let visible = local_visibility(rel, slot);
        if (visible <= 0.0) { continue; }
        source += srgb_to_linear(light.diffuse.rgb) * attenuation * cone * visible * hg_phase(dot(ray, direction), g);
    }
    return source;
}

@compute @workgroup_size(8, 8, 1)
fn cs_inject(@builtin(global_invocation_id) id: vec3<u32>) {
    let dims = vec3<u32>(u32(fx.volume.y), u32(fx.volume.z), u32(fx.volume.w));
    if (id.x >= dims.x || id.y >= dims.y || id.z >= dims.z) {
        return;
    }
    let uv = (vec2<f32>(id.xy) + vec2<f32>(0.5)) / vec2<f32>(dims.xy);
    let ray = view_ray(uv);
    // Temporal slice jitter (golden-ratio sequence, offset per column so the noise is fine-grained);
    // the history blend below integrates it.
    let jitter = fract(fx.cam_pos.w * 0.618034 + ign(vec2<f32>(id.xy) + vec2<f32>(f32(id.z) * 7.0, 0.0)));
    let w = (f32(id.z) + jitter) / f32(dims.z);
    let t = slice_distance(w);
    let rel = ray * t;
    let world = fx.cam_pos.xyz + rel;

    let ground = ground_height(world.xz);
    let agl = max(world.y - ground, 0.0);
    let mist = fx.medium.z * exp(-agl / max(fx.medium.w, 1.0));
    let haze = fx.medium.x * exp(-max(world.y, 0.0) / max(fx.medium.y, 1.0));
    let mist_s = mist * clamp(fx.medium2.x, 0.0, 1.0);

    var scatter = vec3<f32>(0.0);
    let horizon = clamp(fx.sun.w, 0.0, 1.0);
    if (horizon > 0.001) {
        let sun = normalize(fx.sun.xyz);
        let vis = cloud_visibility(world, sun)
            * clamp(1.0 - max(terrain_occlusion(world.xz, world.y), csm_occlusion(rel)), 0.0, 1.0);
        if (vis > 0.0) {
            let c = dot(ray, sun);
            let phase = haze * hg_phase(c, fx.medium2.z) * fx.sun_color.w + mist_s * hg_phase(c, fx.medium2.y);
            scatter += fx.sun_color.rgb * (vis * horizon * phase);
        }
    }
    scatter += sky_ambient(ray, fx.medium2.y) * (mist_s * fx.medium2.w);
    if (fx.ctl.x > 0.5 && (mist_s + haze) > 0.0) {
        scatter += local_incident(world, rel, ray, fx.medium2.y) * ((mist_s + haze) * fx.ctl.z);
    }
    var cur = vec4<f32>(max(scatter, vec3<f32>(0.0)), mist);

    // Reproject into the previous frame's volume and blend (Godot's temporal reprojection).
    if (fx.prev_cam.w > 0.5) {
        let prev_rel = world - fx.prev_cam.xyz;
        let clip = fx.prev_view_proj * vec4<f32>(prev_rel, 1.0);
        if (clip.w > 1.0e-4) {
            let ndc = clip.xy / clip.w;
            let puv = vec2<f32>(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5);
            let pw = sqrt(length(prev_rel) / max(fx.volume.x, 1.0));
            if (all(puv >= vec2<f32>(0.0)) && all(puv <= vec2<f32>(1.0)) && pw <= 1.0) {
                let prev = textureSampleLevel(light_prev, lin_samp, vec3<f32>(puv, pw), 0.0);
                cur = mix(cur, prev, clamp(fx.ctl.w, 0.0, 0.98));
            }
        }
    }
    textureStore(light_out, vec3<i32>(id), cur);
}

@group(0) @binding(13) var light_in: texture_3d<f32>;
@group(0) @binding(14) var integrated_out: texture_storage_3d<rgba16float, write>;

// Front-to-back per column: rgb = in-scatter accumulated to the FAR edge of slice z, a = the
// transmittance to there. Frostbite's segment integral (S - S * T_seg) / sigma keeps it energy-bound
// at any slice thickness.
@compute @workgroup_size(8, 8, 1)
fn cs_integrate(@builtin(global_invocation_id) id: vec3<u32>) {
    let dims = vec3<u32>(u32(fx.volume.y), u32(fx.volume.z), u32(fx.volume.w));
    if (id.x >= dims.x || id.y >= dims.y) {
        return;
    }
    var accum = vec3<f32>(0.0);
    var transmit = 1.0;
    var t0 = 0.0;
    for (var z = 0u; z < dims.z; z = z + 1u) {
        let t1 = slice_distance(f32(z + 1u) / f32(dims.z));
        let dt = t1 - t0;
        let v = textureLoad(light_in, vec3<i32>(vec2<i32>(id.xy), i32(z)), 0);
        let sigma = max(v.a, 1.0e-7);
        let seg = exp(-sigma * dt);
        // haze has no extinction (sigma ~ 0): the limit of (1 - seg) / sigma is dt
        let integral = select(v.rgb * (1.0 - seg) / sigma, v.rgb * dt, v.a < 1.0e-6);
        accum = accum + transmit * integral;
        transmit = transmit * seg;
        textureStore(integrated_out, vec3<i32>(vec2<i32>(id.xy), i32(z)), vec4<f32>(accum, transmit));
        t0 = t1;
    }
}

@group(0) @binding(15) var scene_depth: texture_depth_2d;
@group(0) @binding(16) var integrated: texture_3d<f32>;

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

// Output (S, T) for the blend dst = dst * T + S.
@fragment
fn fs_apply(in: VsOut) -> @location(0) vec4<f32> {
    let full = vec2<f32>(textureDimensions(scene_depth));
    let texel = vec2<i32>(clamp(in.uv * full, vec2<f32>(0.0), full - vec2<f32>(1.0)));
    let depth = textureLoad(scene_depth, texel, 0);
    let len = max(fx.volume.x, 1.0);
    var t = len;
    if (depth > 1.0e-6) {
        let ndc = vec2<f32>(in.uv.x * 2.0 - 1.0, 1.0 - in.uv.y * 2.0);
        let hit = fx.inv_view_proj * vec4<f32>(ndc, 1.0 - depth, 1.0);
        t = min(length(hit.xyz / hit.w), len);
    }
    let d = fx.volume.w;
    let edge = sqrt(t / len) * d; // in slices; the value at edge k lives in texel k - 1
    let coord = clamp((edge - 0.5) / d, 0.5 / d, 1.0 - 0.5 / d);
    let v = textureSampleLevel(integrated, lin_samp, vec3<f32>(in.uv, coord), 0.0);
    // Inside the first slice, scale toward "no medium yet".
    let f = clamp(edge, 0.0, 1.0);
    return vec4<f32>(v.rgb * f, mix(1.0, v.a, f));
}
