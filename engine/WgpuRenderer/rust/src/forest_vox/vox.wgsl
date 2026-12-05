// FOREST-VOX — the far forest as a voxel volume instead of its coarse mesh LOD.
//
// OFP's forest blocks (les*.p3d) are ~300-800 crown-card triangles at LOD 0 and a 12-face
// textured BOX from LOD 1 on. Past the LOD 0 switch (100 m to ~1.7 km, governor-dependent) a
// forest is therefore a field of flat boxes: no silhouette against the sky, the same tone on the
// sun and the shade side, and the grid of block edges that reads from the air.
//
// Here each forest model carries a 64x32x64 brick baked at load from its LOD 0 (alpha-tested
// leaf coverage, mean albedo; EngineWgpu BakeForestVoxBrick). cull.wgsl gives the main view's
// coarse levels to vox_select instead of the mesh; this draws each such instance as its
// bounding box and ray-marches the brick: the crown silhouette, gaps between crowns, the
// crowns' own shadow on each other (a march toward the sun) and their sky occlusion (a march
// up). Shadow cascades, reflections and the sky/GI views keep the mesh, so cast shadows and
// everything else that is not the main camera are unchanged.

#import frame::{frame, reverse_z, apply_fog, sky_irradiance, cloud_sun_shadow}
#import shadow::csm_occlusion_point

struct Instance {
    world: mat4x4<f32>,
    center: vec4<f32>,
    model: u32,
    flags: u32,
    cull_radius: u32,
    _pad: u32,
    conform0: vec4<f32>,
    conform1: vec4<f32>,
    conform2: vec4<f32>,
};

struct VoxModel {
    slot: u32,
    flags: u32,
    _p0: u32,
    _p1: u32,
    bmin: vec4<f32>,
    bmax: vec4<f32>,
};

@group(1) @binding(0) var<storage, read> instances: array<Instance>;
@group(1) @binding(1) var<storage, read> vox_models: array<VoxModel>;
@group(1) @binding(2) var<storage, read> vox_out: array<u32>;
@group(1) @binding(3) var bricks: texture_3d<f32>;
@group(1) @binding(4) var brick_sampler: sampler;
// Coarse occupancy, OCC_WORDS u32 per brick slot (forest_vox/mod.rs occupancy_mask).
@group(1) @binding(5) var<storage, read> vox_occ: array<u32>;
// GROVE-SEASONS: per slot, one byte per voxel = the share of its area that is DECIDUOUS leaf (Grove season
// kinds 1-6, green texels; EngineWgpu BakeForestVoxBrick). Only bricks with bmin.w = 1 have one.
@group(1) @binding(6) var<storage, read> vox_season: array<u32>;

// Mirrors BRICK_* / MAX_BRICKS in forest_vox/mod.rs and the C++ baker.
const BRICK: vec3<f32> = vec3<f32>(64.0, 32.0, 64.0);
const MAX_BRICKS: f32 = 32.0;
// Atlas columns along x (forest_vox/mod.rs: 1, or TREE_COLS with WGR_FOREST_VOX_TREES=1). Slot s
// sits in column s % cols, row s / cols.
override vox_cols: f32 = 1.0;
const MAX_STEPS: i32 = 160;
// Mirrors COARSE_* / OCC_WORDS in forest_vox/mod.rs: one bit per 4x4x4-voxel cell.
const COARSE: vec3<f32> = vec3<f32>(16.0, 8.0, 16.0);
const OCC_WORDS: u32 = 64u;
// WGR_FOREST_VOX_SKIP: 1 = skip the march steps that fall in clear coarse cells, 0 = visit every
// step (default since 2026-11-05: measured faster on the owner's 3090 Ti, see skip_from_env).
override vox_skip: f32 = 0.0;
// Strength of the in-brick self-shadow and sky occlusion (optical depth multiplier).
override vox_shade: f32 = 4.0;
// Albedo gain matching the volume's tone to the mesh forest it hands over to (the mesh's dark
// gaps between shaded cards are sub-voxel and would otherwise average out bright).
override vox_albedo: f32 = 0.6;

struct VsOut {
    @builtin(position) clip: vec4<f32>,
    @location(0) world_rel: vec3<f32>,
    @location(1) @interpolate(flat) inst: u32,
    @location(2) @interpolate(flat) face_n: vec3<f32>,
};

// Mode-1 conform (ForestPlain): the absolute ground plane under a forest block, identical to
// gpu_driven.wgsl forest_plane_y. The block's vertices sit at plane(xz) + model y + conform0.w.
fn plane_y(inst: Instance, xz: vec2<f32>) -> f32 {
    let s = inst.conform0.x;
    let xIn = xz.x * s + inst.conform0.y;
    let zIn = xz.y * s + inst.conform0.z;
    let y00 = inst.conform1.x; let y10 = inst.conform1.y;
    let d1000 = inst.conform1.z; let d0100 = inst.conform1.w;
    let d1011 = inst.conform2.x; let d0111 = inst.conform2.y;
    let triA = xIn <= 1.0 - zIn;
    return select(y10 + d0111 - d1011 * xIn - zIn * d0111,
                  y00 + d1000 * zIn + d0100 * xIn, triA);
}

fn plane_grad(inst: Instance, xz: vec2<f32>) -> vec2<f32> {
    let s = inst.conform0.x;
    let xIn = xz.x * s + inst.conform0.y;
    let zIn = xz.y * s + inst.conform0.z;
    let triA = xIn <= 1.0 - zIn;
    let gx = select(-inst.conform2.x, inst.conform1.w, triA) * s;
    let gz = select(-inst.conform2.y, inst.conform1.z, triA) * s;
    return vec2<f32>(gx, gz);
}

fn is_plane(inst: Instance) -> bool {
    return inst.conform2.z > 0.5 && inst.conform2.z < 1.5;
}

fn rot3(inst: Instance) -> mat3x3<f32> {
    return mat3x3<f32>(inst.world[0].xyz, inst.world[1].xyz, inst.world[2].xyz);
}

fn inv3(m: mat3x3<f32>) -> mat3x3<f32> {
    let a = m[0]; let b = m[1]; let c = m[2];
    let r0 = cross(b, c); let r1 = cross(c, a); let r2 = cross(a, b);
    let det = dot(a, r0);
    let inv_det = select(0.0, 1.0 / det, abs(det) > 1e-12);
    return transpose(mat3x3<f32>(r0, r1, r2)) * inv_det;
}

// Model-space point -> ABSOLUTE world point, with the forest's ground conform.
fn model_to_world(inst: Instance, m: vec3<f32>) -> vec3<f32> {
    var w = (inst.world * vec4<f32>(m, 1.0)).xyz;
    if (is_plane(inst)) {
        w.y = plane_y(inst, w.xz) + m.y + inst.conform0.w;
    }
    return w;
}

// Unit box, 36 vertices, outward faces, with the face normal of each vertex's triangle.
fn box_vertex(vi: u32) -> vec3<f32> {
    var idx = array<u32, 36>(
        0u, 2u, 1u, 0u, 3u, 2u, 4u, 5u, 6u, 4u, 6u, 7u,
        0u, 1u, 5u, 0u, 5u, 4u, 1u, 2u, 6u, 1u, 6u, 5u,
        2u, 3u, 7u, 2u, 7u, 6u, 3u, 0u, 4u, 3u, 4u, 7u);
    var pos = array<vec3<f32>, 8>(
        vec3<f32>(0.0, 0.0, 0.0), vec3<f32>(1.0, 0.0, 0.0),
        vec3<f32>(1.0, 0.0, 1.0), vec3<f32>(0.0, 0.0, 1.0),
        vec3<f32>(0.0, 1.0, 0.0), vec3<f32>(1.0, 1.0, 0.0),
        vec3<f32>(1.0, 1.0, 1.0), vec3<f32>(0.0, 1.0, 1.0));
    return pos[idx[vi]];
}

fn box_face_normal(vi: u32) -> vec3<f32> {
    // Faces in box_vertex order: bottom, top, -z, +x, +z, -x (two triangles each).
    var n = array<vec3<f32>, 6>(
        vec3<f32>(0.0, -1.0, 0.0), vec3<f32>(0.0, 1.0, 0.0), vec3<f32>(0.0, 0.0, -1.0),
        vec3<f32>(1.0, 0.0, 0.0), vec3<f32>(0.0, 0.0, 1.0), vec3<f32>(-1.0, 0.0, 0.0));
    return n[vi / 6u];
}

@vertex
fn vs_vox(@builtin(vertex_index) vi: u32, @builtin(instance_index) ii: u32) -> VsOut {
    var o: VsOut;
    o.clip = vec4<f32>(0.0, 0.0, -1.0, 1.0);
    o.world_rel = vec3<f32>(0.0);
    o.inst = 0u;
    o.face_n = vec3<f32>(0.0, 1.0, 0.0);
    if (ii >= arrayLength(&vox_out)) {
        return o;
    }
    let idx = vox_out[ii];
    let inst = instances[idx];
    let vm = vox_models[inst.model];
    let c = box_vertex(vi);
    // Half a metre of slack: the conform plane is two triangles, so a face spanned between the
    // four conformed corners can cut a little into the volume it must enclose.
    let pad = vec3<f32>(0.0, 0.5, 0.0);
    let m = mix(vm.bmin.xyz - pad, vm.bmax.xyz + pad, c);
    let w = model_to_world(inst, m);
    let rel = w - frame.cam_pos.xyz;
    o.clip = reverse_z(frame.proj * frame.view * vec4<f32>(rel, 1.0));
    o.world_rel = rel;
    o.inst = idx;
    o.face_n = normalize(rot3(inst) * box_face_normal(vi));
    return o;
}

fn brick_uvw(vm: VoxModel, m: vec3<f32>) -> vec3<f32> {
    return (m - vm.bmin.xyz) / max(vm.bmax.xyz - vm.bmin.xyz, vec3<f32>(1e-3));
}

fn inside(uvw: vec3<f32>) -> bool {
    return all(uvw >= vec3<f32>(0.0)) && all(uvw <= vec3<f32>(1.0));
}

fn brick_sample(vm: VoxModel, uvw: vec3<f32>) -> vec4<f32> {
    // Bricks are stacked along z; keep the z coordinate half a voxel inside this brick so the
    // linear filter never reads the neighbour's edge.
    // The same along x once bricks also sit side by side; with one column this clamp equals the
    // sampler's clamp-to-edge, so the original atlas samples exactly as before.
    let cols = max(u32(vox_cols), 1u);
    let x = clamp(uvw.x, 0.5 / BRICK.x, 1.0 - 0.5 / BRICK.x);
    let z = clamp(uvw.z, 0.5 / BRICK.z, 1.0 - 0.5 / BRICK.z);
    let col = f32(vm.slot % cols);
    let row = f32(vm.slot / cols);
    let t = vec3<f32>((col + x) / f32(cols), uvw.y, (row + z) / MAX_BRICKS);
    return textureSampleLevel(bricks, brick_sampler, t, 0.0);
}

// GROVE-SEASONS: the deciduous leaf share of the voxel at `uvw` (nearest; 0 off a season brick).
fn vox_decid(vm: VoxModel, uvw: vec3<f32>) -> f32 {
    if (vm.bmin.w < 0.5 || !(frame.relief.z > 0.0 || frame.relief.w != 0.0)) {
        return 0.0;
    }
    let c = clamp(vec3<i32>(uvw * BRICK), vec3<i32>(0), vec3<i32>(BRICK) - 1);
    let i = u32(c.x) + u32(BRICK.x) * (u32(c.y) + u32(BRICK.y) * u32(c.z));
    let w = vox_season[vm.slot * (u32(BRICK.x * BRICK.y * BRICK.z) / 4u) + (i >> 2u)];
    // never exactly 0 on a season brick, so vox_season_albedo also reaches its wood-only voxels
    return max(f32((w >> (8u * (i & 3u))) & 255u) / 255.0, 0.001);
}
// The share of a deciduous voxel's leaf area the season left (leaves + the fine-twig haze of a bare crown,
// the far-distance haze of veg_sway grove_season_haze, and the few dry leaves beech and oak hold).
fn vox_season_keep(loss: f32) -> f32 {
    let haze = 0.28 * smoothstep(0.5, 1.0, loss);
    let gone = min(loss, 0.96);
    return 1.0 - gone * (1.0 - haze);
}
// Opacity of a voxel whose deciduous part keeps `keep` of its area: a = 1 - exp(-k A e / V), so
// 1 - (1 - a)^(1 - d (1 - keep)).
fn vox_season_alpha(a: f32, d: f32) -> f32 {
    if (d <= 0.0 || !(frame.relief.z > 0.0)) {
        return a;
    }
    // 0.8 of the cards' thinning. The march stops at a fixed accumulated opacity, so a thinned crown becomes a
    // dithered partial cover rather than a fainter solid: the full share made bare crowns vanish (look run 2),
    // half kept a January wood a dense dark mass from the air (look run 8).
    let f = 1.0 - 0.8 * d * (1.0 - vox_season_keep(frame.relief.z));
    return 1.0 - pow(max(1.0 - a, 1e-4), f);
}
// The colour of the deciduous part, as the Grove cards turn (gpu_driven grove_season_colour, averaged over a
// mixed wood): warm yellow-orange in early-mid October, browner as the leaves come down, grey-brown twig
// haze once they are down; pale yellow-green new leaves in spring.
fn vox_season_albedo(albedo: vec3<f32>, d: f32) -> vec3<f32> {
    if (d <= 0.0) {
        return albedo;
    }
    let loss = frame.relief.z;
    let turn = frame.relief.w;
    let luma_w = vec3<f32>(0.2126, 0.7152, 0.0722);
    let lum = dot(albedo, luma_w);
    var leaf = albedo;
    if (turn < 0.0) {
        leaf = mix(albedo, albedo * vec3<f32>(1.20, 1.24, 0.70), -turn);
    } else if (turn > 0.0) {
        let brown = clamp(0.06 + 0.95 * smoothstep(0.08, 0.85, loss), 0.0, 1.0);
        let warm = mix(vec3<f32>(0.78, 0.45, 0.06), vec3<f32>(0.36, 0.13, 0.034), brown);
        let gain = mix(1.0, 0.85, brown);
        let turned = warm * (min(lum * gain, 0.30) / max(dot(warm, luma_w), 1e-4));
        leaf = mix(albedo, turned, smoothstep(0.0, 1.0, turn));
    }
    let haze = 0.28 * smoothstep(0.5, 1.0, loss) * min(loss, 0.96);
    let leaves = 1.0 - min(loss, 0.96);
    // Light grey-brown: a bare crown seen from a distance in daylight is a pale veil of fine twigs.
    let twig = vec3<f32>(0.30, 0.26, 0.22);
    let dec = (leaf * leaves + twig * haze) / max(leaves + haze, 1e-4);
    var out = mix(albedo, dec, d);
    // The rest of a bare deciduous voxel is its baked wood (brown, not green: conifer needles are left alone),
    // dark under a summer crown; lift it toward the same twig grey once the leaves are down.
    let bare = smoothstep(0.5, 1.0, loss);
    let green = smoothstep(0.0, 0.12, (albedo.g - max(albedo.r, albedo.b)) / max(albedo.g, 1e-4));
    out = mix(out, twig, bare * (1.0 - d) * (1.0 - green) * 0.7);
    return out;
}

fn brick_alpha(vm: VoxModel, m: vec3<f32>) -> f32 {
    let uvw = brick_uvw(vm, m);
    if (!inside(uvw)) {
        return 0.0;
    }
    return vox_season_alpha(brick_sample(vm, uvw).a, vox_decid(vm, uvw));
}

// Optical depth of a stored per-voxel opacity over `len` model metres (the brick stores the
// opacity across one voxel edge `e`).
fn optical(a: f32, len: f32, e: f32) -> f32 {
    return -log(max(1.0 - min(a, 0.995), 1e-4)) * (len / e);
}

fn cell_occupied(vm: VoxModel, c: vec3<u32>) -> bool {
    let bit = c.x + 16u * (c.y + 8u * c.z);
    let word = vox_occ[vm.slot * OCC_WORDS + (bit >> 5u)];
    return (word & (1u << (bit & 31u))) != 0u;
}

// Empty-space skipping. Returns how many whole march steps (of length dt along the ray) can be
// skipped from parameter t because they all fall in the same clear coarse cell, or 0 when the
// sample at t has to be taken. The steps stay on the unskipped march's grid -- t = dt *
// (jitter + k) -- and only samples that would read exactly zero are dropped (the mask is grown by
// the filter footprint), so the image is the unskipped one up to float rounding.
fn clear_steps(vm: VoxModel, m0: vec3<f32>, dm: vec3<f32>, t: f32, dt: f32) -> i32 {
    if (vox_skip < 0.5) {
        return 0;
    }
    let size = max(vm.bmax.xyz - vm.bmin.xyz, vec3<f32>(1e-3));
    let uvw = brick_uvw(vm, m0 + dm * t);
    if (!inside(uvw)) {
        return 0;
    }
    let u = uvw * COARSE;
    let c = min(vec3<u32>(u), vec3<u32>(15u, 7u, 15u));
    if (cell_occupied(vm, c)) {
        return 0;
    }
    // Ray parameter from t to where it leaves cell c, per axis, in cell units.
    let d = dm / size * COARSE;
    let cf = vec3<f32>(c);
    let to_wall = select(cf - u, cf + vec3<f32>(1.0) - u, d > vec3<f32>(0.0));
    let tc = select(vec3<f32>(1e9), to_wall / d, abs(d) > vec3<f32>(1e-6));
    let t_cell = max(min(min(tc.x, tc.y), tc.z), 0.0);
    // floor: never jump past a step that lies outside this cell. Landing on a step still inside
    // the cell just repeats the test with a shorter remainder.
    return max(i32(floor(t_cell / dt)), 1);
}

// The hand-over band, mirrored from cull.wgsl / gpu_driven.wgsl: the mesh sections discard where
// vox_fade_dither(pixel) < f(distance), this volume where it is >= f, so every pixel of the band
// shows exactly one of the two (the same screen-stable threshold on both sides).
const VOX_MIN_DIST: f32 = 250.0;
const VOX_BAND: f32 = 20.0;
const VOX_BAND_FRAC: f32 = 0.15;
fn vox_fade_dither(p: vec2<f32>) -> f32 {
    return fract(52.9829189 * fract(dot(floor(p), vec2<f32>(0.06711056, 0.00583715))));
}
// WGR_FOREST_VOX_MATERIAL: 1 = the sun term carries the model's mean section diffuse and the sky
// term its mean ambient (VoxModel._p0/_p1, baked by EngineWgpu BakeForestVoxBrick); 0 = neither.
override vox_material: f32 = 1.0;
// WGR_FOREST_VOX_DEBUG=1: tint the volume magenta, so a capture shows exactly where it draws.
override vox_debug: f32 = 0.0;
// FOREST-VOX-TURBID (forest_vox/mod.rs, WGR_FOREST_VOX_TURBID=0 = off): light the canopy as a leaf
// medium. Seen from afar a forest is a cloud of leaves, not a surface: most of the leaf area a view
// ray meets lies inside the crowns, shadowed by the leaves above and toward the sun. The opaque
// shading below lit ONE point at the 50 % coverage depth as a Lambert dome (normal leaned up), so a
// noon canopy took nearly the full sun -- 2.4x the mesh forest's linear luminance at the hand-over
// (2026-11-08, relief/coast150: mesh luma 87, volume 130, meadow 140-148) -- and vox_albedo 0.6 was
// a partial fudge for that. Here the pixel is the single-scattering integral along the ray:
//   sum_i T_i (1 - exp(-tau_i)) * albedo_i * (sun * p(beta)/4 * T_sun,i + sky/2 * T_sky,i)
// with T_sun/T_sky marched through the brick from each sample. p is the bi-Lambertian leaf phase
// function for a spherical leaf-angle distribution (Ross 1981), normalised to 4 pi; the /4 and /2
// are the medium's single-scatter factors against the Lambert convention of the mesh's terms
// (albedo * sun * cos, albedo * sky irradiance). For a uniform slab this is the Lommel-Seeliger law,
// mu0 / (mu0 + mu): the view dependence (dark against the sun, the hot spot with it) falls out.
override vox_turbid: f32 = 1.0;
// Transmitted share of a leaf's scattering (t / (r + t)); green leaves ~0.3-0.45.
override vox_leaf_t: f32 = 0.35;
// Composite samples along the view ray (the march step, 0.75 voxel each) and their exit opacity.
const TURBID_SAMPLES: i32 = 8;
const TURBID_T_END: f32 = 0.08;

// Leaf-cloud phase function, normalised so its mean over the sphere is 1. beta = scattering angle
// between the sun's propagation direction and the direction toward the viewer (pi = backscatter).
fn leaf_phase(cos_beta: f32) -> f32 {
    let c = clamp(cos_beta, -1.0, 1.0);
    let b = acos(c);
    let reflect = (8.0 / (3.0 * 3.14159265)) * (sin(b) - b * c);
    let transmit = (8.0 * vox_leaf_t / 3.14159265) * c;
    return max(reflect + transmit, 0.0);
}

// FAR-FOREST-TINT (WGR_FAR_FOREST_TINT, default 0 = off): Reforger's far-crown colorize. Every Reforger
// crown material (MatPBRTreeCrown, game data) sets EnableColorization with one shared world-space noise
// map (ColorizeMapLerp 0.8, ColorizeMapBrightness 0.5, blended in past ColorizeMapLerpDistance 50-75 m),
// so a far forest reads as patches of lighter yellow-green and darker blue-green crowns instead of one
// even carpet. Ours: two octaves of value noise in world XZ (a ~90 m patch field and a ~22 m crown-group
// field), applied as a brightness and warm/cool split around the baked albedo. Strength = this override.
override vox_tint: f32 = 0.0;
// WGR_FAR_FOREST_TINT_GAIN: the patch field's mean brightness (Reforger ColorizeMapBrightness 0.5 lerped 0.8
// pulls far crowns toward a darker colour); 1 = the baked albedo's mean, only with vox_tint > 0.
override vox_tint_gain: f32 = 1.0;

fn tint_hash(p: vec2<f32>) -> f32 {
    return fract(sin(dot(p, vec2<f32>(127.1, 311.7))) * 43758.5453);
}

fn tint_noise(p: vec2<f32>) -> f32 {
    let i = floor(p);
    let f = fract(p);
    let u = f * f * (3.0 - 2.0 * f);
    let a = tint_hash(i);
    let b = tint_hash(i + vec2<f32>(1.0, 0.0));
    let c = tint_hash(i + vec2<f32>(0.0, 1.0));
    let d = tint_hash(i + vec2<f32>(1.0, 1.0));
    return mix(mix(a, b, u.x), mix(c, d, u.x), u.y);
}

fn far_canopy_tint(albedo: vec3<f32>, xz: vec2<f32>) -> vec3<f32> {
    if (vox_tint <= 0.0) {
        return albedo;
    }
    let v = 0.62 * tint_noise(xz / 90.0) + 0.38 * tint_noise(xz / 22.0 + vec2<f32>(37.0, 11.0));
    let s = clamp((v - 0.5) * 2.2, -1.0, 1.0);
    let warm = vec3<f32>(1.10, 1.04, 0.80);
    let cool = vec3<f32>(0.90, 0.97, 1.12);
    let hue = mix(cool, warm, s * 0.5 + 0.5);
    let gain = 1.0 + 0.28 * s;
    return albedo * mix(vec3<f32>(1.0), hue * gain * vox_tint_gain, clamp(vox_tint, 0.0, 1.0));
}

#ifdef FAR_FOREST_SI
// FAR-FOREST-SI (WGR_FAR_FOREST_SI=1, default off): SmartImposter's far-tree shading, ported 1:1 from
// SamG-Coder/SmartImposter (MIT, @34d4cb1) -- main.rgen (direct, leaf transmission, impostor sheen, sky fill,
// forest haze), impostor.rchit (shortened normal, sky-visibility AO, transmission colour), shared.glsl treeTint.
// Their maths and constants; only the inputs are ours. Units: their sun E = (1, 0.92, 0.8) x 4.6 lights
// alb / pi x E; ours lights alb x sun_diffuse, so E = sun_diffuse x pi and every constant radiance of theirs
// (sky fill, ground, haze colour) is scaled by k = lum(E) / lum(their E = 4.6 x (1, 0.92, 0.8)).
const SI_PI: f32 = 3.14159265;
fn si_lum(c: vec3<f32>) -> f32 { return dot(c, vec3<f32>(0.2126, 0.7152, 0.0722)); }
fn si_pcg(v: u32) -> u32 {
    let state = v * 747796405u + 2891336453u;
    let word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
    return (word >> 22u) ^ word;
}
// shared.glsl treeTint(seed, leafiness = 1). Seed: a ~7 m world cell (theirs is the plant's own seed; our far
// crowns come as forest-block instances and voxels, with no per-tree id).
fn si_tree_tint(xz: vec2<f32>) -> vec3<f32> {
    let c = bitcast<vec2<u32>>(vec2<i32>(floor(xz / 7.0)));
    let s = si_pcg((c.x * 7919u) ^ si_pcg(c.y + 0x51ed27u));
    let h1 = f32(s & 0xFFFFu) / 65535.0;
    let h2 = f32(s >> 16u) / 65535.0;
    return mix(vec3<f32>(0.82, 1.0, 0.70), vec3<f32>(1.18, 1.02, 0.62), h1) * mix(0.78, 1.18, h2);
}
// alb: leaf albedo (linear); n: unit normal; spread: |mean leaf normal| (impostor.rchit clamps it to >= 0.2);
// dir: view ray (camera -> point); sh: sun visibility (their traced shadow); sky_vis: impostor.rchit skyVis;
// t: hit distance (m). Returns the hazed radiance in our units (our own fog still goes on top).
fn si_far_crown(alb_in: vec3<f32>, xz: vec2<f32>, n: vec3<f32>, spread: f32, dir: vec3<f32>, sh: f32,
                sky_vis: f32, t: f32) -> vec3<f32> {
    let E = frame.sun_diffuse.rgb * SI_PI;
    let k = si_lum(E) / (4.6 * si_lum(vec3<f32>(1.0, 0.92, 0.80)));
    let L = normalize(-frame.sun_dir_world.xyz);
    let alb = alb_in * si_tree_tint(xz);
    let ns = n * clamp(spread, 0.2, 1.0); // impostor.rchit: pl.n = n * spread
    let ndl = dot(ns, L);
    let ndl_dir = dot(n, L);
    var direct = alb / SI_PI * E * max(ndl, 0.0) * sh;
    // leaf transmission, impostor lobe; trans = alb x species trans (renderer.rs 0.33 x translucency_tint 0.5)
    let trans = alb * (0.33 * 0.5);
    direct += trans * 2.0 / SI_PI * E * (0.25 * (1.0 - ndl_dir)) * sh;
    // impostor sheen (IMP_SHEEN 1.05): Fresnel of the view / sun geometry
    let V = -dir;
    let VdH = max(dot(V, normalize(L + V)), 0.0);
    let F = 0.04 + 0.96 * pow(1.0 - VdH, 5.0);
    direct += E * (1.05 * F / (8.0 * SI_PI)) * sh;
    // sky fill kept well below the sun; impostor AO = a x mix(0.7, 1, skyVis) (a: baked AO, 1 here)
    let sky_up = vec3<f32>(0.13, 0.20, 0.36) * k;
    let ground = vec3<f32>(0.05, 0.06, 0.035) * k;
    let amb = mix(ground, sky_up, ns.y * 0.5 + 0.5);
    let ao = mix(0.7, 1.0, clamp(sky_vis, 0.0, 1.0));
    let col = direct + alb * amb * ao;
    // forest haze: beta = (Rayleigh + 2e-6) x strength 1, toward hazeColor(dir)
    let s = max(dot(dir, L), 0.0);
    let haze = (vec3<f32>(0.47, 0.58, 0.72) * 0.95 +
        vec3<f32>(1.0, 0.85, 0.62) * (0.10 * pow(s, 4.0) + 0.25 * pow(s, 24.0))) * k;
    let T = exp(-(vec3<f32>(5.8e-6, 13.5e-6, 33.1e-6) + vec3<f32>(2.0e-6)) * t);
    return col * T + haze * (vec3<f32>(1.0) - T);
}
#endif
#ifdef FAR_FOREST_ANY
// FAR-FOREST look (WGR_FAR_FOREST_CONTRAST/_HUE/_VARY=1, default off), ported from SamG-Coder/SmartImposter (MIT,
// @34d4cb1); the same constants as gpu_driven.wgsl's mesh crowns, which this volume takes over from.
// CONTRAST: main.rgen keeps the sky fill "well below the sun so shaded crowns go properly dark" -- the sky term
// x FF_SKY_FILL, the sun x FF_SUN_GAIN. HUE / VARY: shared.glsl treeTint()'s mean and its per-crown spread.
const FF_HUE_TINT: vec3<f32> = vec3<f32>(1.2, 1.1, 0.6);
const FF_SKY_FILL: f32 = 0.6;
const FF_SUN_GAIN: f32 = 1.6;
fn ff_mix(x: u32) -> u32 {
    var h = x * 747796405u + 2891336453u;
    h = ((h >> ((h >> 28u) + 4u)) ^ h) * 277803737u;
    return (h >> 22u) ^ h;
}
fn ff_crown_vary(xz: vec2<f32>) -> vec3<f32> {
    let c = bitcast<vec2<u32>>(vec2<i32>(floor(xz / 7.0)));
    let s = ff_mix(c.x * 7919u ^ ff_mix(c.y + 0x51ed27u));
    let h1 = f32(s & 0xffffu) / 65535.0;
    let h2 = f32(s >> 16u) / 65535.0;
    let t = mix(vec3<f32>(0.82, 1.0, 0.70), vec3<f32>(1.18, 1.02, 0.62), h1) * mix(0.78, 1.18, h2);
    return t / (vec3<f32>(1.0, 1.01, 0.66) * 0.98);
}
#endif

fn ign(p: vec2<f32>) -> f32 {
    return fract(52.9829189 * fract(dot(p, vec2<f32>(0.06711056, 0.00583715))));
}

struct FsOut {
    @location(0) colour: vec4<f32>,
    @builtin(frag_depth) depth: f32,
};

// The written depth (the march's hit) is never nearer than the box face being rasterised, so with
// reversed-Z it is <= the interpolated depth: the conservative early test may reject a box face
// already hidden by nearer geometry or a nearer block's canopy before the march runs at all.
// Without SHADER_EARLY_DEPTH_TEST (no EARLY_DEPTH define) the late test alone decides, as before.
@fragment
#ifdef EARLY_DEPTH
@early_depth_test(less_equal)
#endif
fn fs_vox(in: VsOut) -> FsOut {
    let frag = in.clip;
    let inst = instances[in.inst];
    let vm = vox_models[inst.model];
    let dir = normalize(in.world_rel);
    // Only the entry faces march: the box is drawn without culling (its winding through the
    // instance transform is not guaranteed), and an exit face has nothing in front of it that
    // the entry face did not already cover.
    if (dot(in.face_n, dir) > 0.0) {
        discard;
    }
    let rot = rot3(inst);
    let inv = inv3(rot);
    let t_abs = inst.world[3].xyz;
    let p0_abs = in.world_rel + frame.cam_pos.xyz;
    // Entry point and direction in MODEL space (the conform's y shear linearised at the entry).
    var m0 = inv * (p0_abs - t_abs);
    var dm = inv * dir;
    if (is_plane(inst)) {
        m0.y = p0_abs.y - plane_y(inst, p0_abs.xz) - inst.conform0.w;
        let g = plane_grad(inst, p0_abs.xz);
        dm.y = dir.y - dot(g, dir.xz);
    }
    let size = vm.bmax.xyz - vm.bmin.xyz;
    let e = min(min(size.x / BRICK.x, size.y / BRICK.y), size.z / BRICK.z);
    // Exit of the model box along the ray (slab test from the entry point).
    let lo = (vm.bmin.xyz - vec3<f32>(0.0, 0.5, 0.0) - m0) / dm;
    let hi = (vm.bmax.xyz + vec3<f32>(0.0, 0.5, 0.0) - m0) / dm;
    let tfar = max(lo, hi);
    let t_exit = max(min(min(tfar.x, tfar.y), tfar.z), 0.0);
    let dm_len = max(length(dm), 1e-4);
    let dt = 0.75 * e / dm_len;
    // Dithered surface threshold: the crown edge is a soft iso-line of accumulated coverage,
    // and the temporal upscaler resolves the dither into it.
    let thr = 0.5 + (ign(frag.xy) - 0.5) * 0.15;
    let jitter = ign(frag.yx + vec2<f32>(17.0, 31.0));
    var t = dt * jitter;
    var opacity = 0.0;
    var hit = false;
    var t_first = -1.0;
    // `steps` counts march steps, skipped or sampled, so MAX_STEPS ends the march at the same
    // ray length with or without skipping.
    var steps = 0;
    loop {
        t = dt * (jitter + f32(steps));
        if (t > t_exit || steps >= MAX_STEPS) { break; }
        let skip = clear_steps(vm, m0, dm, t, dt);
        if (skip > 0) {
            steps += skip;
            continue;
        }
        let a = brick_alpha(vm, m0 + dm * t);
        if (a > 0.0) {
            if (t_first < 0.0) { t_first = t; }
            let before = opacity;
            opacity = 1.0 - (1.0 - opacity) * exp(-optical(a, 0.75 * e, e));
            if (opacity >= thr) {
                // Back up to where the coverage crossed the threshold inside this step: the crown
                // surface lands between samples instead of on the step grid.
                t -= dt * (1.0 - clamp((thr - before) / max(opacity - before, 1e-4), 0.0, 1.0));
                hit = true;
                break;
            }
        }
        steps++;
    }
    if (!hit) {
        discard;
    }
    let mh = m0 + dm * t;
    let uvw = brick_uvw(vm, mh);
    let turbid = vox_turbid > 0.5;
    let season_d = vox_decid(vm, uvw); // GROVE-SEASONS
    let albedo = vox_season_albedo(brick_sample(vm, uvw).rgb, season_d) * select(vox_albedo, 1.0, turbid);

    // Normal: the coverage gradient over one voxel, leaned toward up (a crown's light reads as a
    // dome, not as the noise of its leaf cards).
    let ex = vec3<f32>(2.0 * e, 0.0, 0.0);
    let ey = vec3<f32>(0.0, 2.0 * e, 0.0);
    let ez = vec3<f32>(0.0, 0.0, 2.0 * e);
    var n_model = vec3<f32>(0.0, 1.0, 0.0);
    if (!turbid) {
        let grad = vec3<f32>(
            brick_alpha(vm, mh + ex) - brick_alpha(vm, mh - ex),
            brick_alpha(vm, mh + ey) - brick_alpha(vm, mh - ey),
            brick_alpha(vm, mh + ez) - brick_alpha(vm, mh - ez));
        if (dot(grad, grad) > 1e-6) {
            n_model = -normalize(grad);
        }
    }
    let n = normalize(normalize(rot * n_model) + vec3<f32>(0.0, 1.0, 0.0));

    // Sun: march toward it through the brick -- the crowns shade each other and their own lower
    // half, which a box never could.
    let l_world = normalize(-frame.sun_dir_world.xyz);
    let l_model = normalize(inv * l_world);
    var tau_sun = 0.0;
    for (var i = 1; i <= select(5, 0, turbid); i++) {
        let len = 2.0 * e;
        tau_sun += optical(brick_alpha(vm, mh + l_model * (len * f32(i))), len, e);
    }
    var tau_sky = 0.0;
    for (var i = 1; i <= select(3, 0, turbid); i++) {
        let len = 3.0 * e;
        tau_sky += optical(brick_alpha(vm, mh + vec3<f32>(0.0, len * f32(i), 0.0)), len, e);
    }
    // Self-shadow through the crowns, with a little leaf transmission left over; sky light falls
    // off with the canopy above (a crown's lower half and the gaps between crowns read dark,
    // as the mesh forest's shadowed cards do).
    let sun_vis = mix(0.04, 1.0, exp(-tau_sun * vox_shade));
    let sky_vis = mix(0.18, 1.0, exp(-tau_sky * vox_shade));

    let hit_abs = model_to_world(inst, mh);
    let hit_rel = hit_abs - frame.cam_pos.xyz;
    // The cascades carry everything outside this brick: hills, neighbouring blocks, buildings.
    // Sampled a couple of metres toward the sun so the block's own caster (its mesh LOD is still
    // in the shadow views) does not shadow the canopy surface it stands in for.
    let csm = 1.0 - csm_occlusion_point(hit_rel + l_world * (2.0 * e + 1.0));
    let wrap = max((dot(n, l_world) + 0.35) / 1.35, 0.0);
    // Hand-over band: keep this pixel only where the mesh's dither (gpu_driven.wgsl
    // vox_fade_rejected) dropped it.
    let k = frame.skyvisb.w;
    let r_far = bitcast<f32>(vm.flags);
    let band_start = max(VOX_MIN_DIST, select(1e30, r_far / k, k > 0.0 && vm.flags != 0u));
    let fade = clamp((length(hit_rel) - band_start) / max(VOX_BAND, VOX_BAND_FRAC * band_start), 0.0, 1.0);
    if (vox_fade_dither(frag.xy) >= fade) {
        discard;
    }
    // Section material: the mesh's folded diffuse scales its sun, its ambient the sky (0 = unbaked
    // brick, treated as 1). sun_ambient.w is the skyAmbient knob the mesh's sky term carries too.
    var mat_d = 1.0;
    var mat_a = 1.0;
    if (vox_material > 0.5) {
        mat_d = select(1.0, bitcast<f32>(vm._p0), vm._p0 != 0u);
        mat_a = select(1.0, bitcast<f32>(vm._p1), vm._p1 != 0u);
    }
    var ff_sun = 1.0;
    var ff_sky = 1.0;
#ifdef FAR_FOREST_CONTRAST
    ff_sun = FF_SUN_GAIN;
    ff_sky = FF_SKY_FILL;
#endif
    let direct = frame.sun_diffuse.rgb * wrap * sun_vis * csm * cloud_sun_shadow(hit_abs.xz) * mat_d * ff_sun;
    let ambient = sky_irradiance(n) * sky_vis * frame.sun_ambient.w * mat_a * ff_sky;
    var lit = albedo * (ambient + direct);
    if (turbid) {
        // Composite from the first leaf sample the march met, on its step grid, until the ray is
        // nearly opaque (TURBID_T_END) or leaves the box. Each sample's own sun and sky
        // transmittance comes from the brick; what lies outside it (hills, other blocks) from the
        // cascades at the hit, as before. The baked albedo is the leaf albedo here (no vox_albedo).
        // The light paths (not the view coverage) carry vox_shade: the brick is baked from the
        // coarse far LOD, whose few big cards hold a crown's silhouette coverage but only a
        // fraction of its leaf area, so the light inside a crown sees vox_shade x the stored
        // optical depth (measured 2026-11-08: x1 darkened the noon canopy only ~20 % linear and
        // left the sky term brighter than the old shading at 17:00).
        var tr = 1.0;
        var wsum = 0.0;
        var c_sun = vec3<f32>(0.0);
        var c_sky = vec3<f32>(0.0);
        let t0 = select(t, t_first, t_first >= 0.0);
        let sun_len = 2.5 * e;
        let sky_len = 4.0 * e;
        for (var i = 0; i < TURBID_SAMPLES; i++) {
            let ti = t0 + dt * f32(i);
            if (ti > t_exit) { break; }
            let mp = m0 + dm * ti;
            let uvw_i = brick_uvw(vm, mp);
            if (!inside(uvw_i)) { continue; }
            let s0 = brick_sample(vm, uvw_i);
            // GROVE-SEASONS: the season's thinned, recoloured deciduous leaves (as brick_alpha)
            let sd = vox_decid(vm, uvw_i);
            let s = vec4<f32>(vox_season_albedo(s0.rgb, sd), vox_season_alpha(s0.a, sd));
            if (s.a <= 0.0) { continue; }
            let ext = exp(-optical(s.a, 0.75 * e, e));
            let w = tr * (1.0 - ext);
            tr = tr * ext;
            var tau_s = 0.0;
            for (var j = 1; j <= 3; j++) {
                tau_s += optical(brick_alpha(vm, mp + l_model * (sun_len * f32(j))), sun_len, e);
            }
            let tau_y = optical(brick_alpha(vm, mp + vec3<f32>(0.0, sky_len, 0.0)), sky_len, e) +
                optical(brick_alpha(vm, mp + vec3<f32>(0.0, 2.0 * sky_len, 0.0)), sky_len, e);
            c_sun += w * s.rgb * exp(-tau_s * vox_shade);
            c_sky += w * s.rgb * exp(-tau_y * vox_shade);
            wsum += w;
            if (tr < TURBID_T_END) { break; }
        }
        if (wsum > 1e-4) {
            c_sun = c_sun / wsum;
            c_sky = c_sky / wsum;
        } else {
            let a0 = vox_season_albedo(brick_sample(vm, uvw).rgb, season_d);
            c_sun = a0;
            c_sky = a0;
        }
        let phase = leaf_phase(dot(l_world, dir));
        let sun_term = frame.sun_diffuse.rgb * (0.25 * phase) * csm * cloud_sun_shadow(hit_abs.xz) * mat_d * ff_sun;
        let sky_term = sky_irradiance(vec3<f32>(0.0, 1.0, 0.0)) * 0.5 * frame.sun_ambient.w * mat_a * ff_sky;
        lit = c_sun * sun_term + c_sky * sky_term;
    }
    lit = far_canopy_tint(lit, hit_abs.xz);
#ifdef FAR_FOREST_ANY
    {
        var ff_tint = vec3<f32>(1.0);
#ifdef FAR_FOREST_HUE
        ff_tint = ff_tint * FF_HUE_TINT;
#endif
#ifdef FAR_FOREST_VARY
        ff_tint = ff_tint * ff_crown_vary(hit_abs.xz);
#endif
        // The whole volume is canopy (the bake holds the leaf cards' colour), so no greenness weight: a lit
        // teal crown is exactly what this must reach, and g - max(r, b) is ~0 there.
        lit = lit * ff_tint;
    }
#endif

#ifdef FAR_FOREST_SI
    // FAR-FOREST-SI: the volume takes SmartImposter's far-tree shading at its hit. Inputs: the baked brick albedo
    // (the leaf cards' mean colour, without vox_albedo), the coverage-gradient normal with |gradient| as the
    // spread (theirs: the baked |mean leaf normal|), the brick's sun transmittance x cascades x cloud shadow as
    // their traced shadow, and the brick's sky transmittance as their baked skyVis.
    {
        let si_g = vec3<f32>(
            brick_alpha(vm, mh + ex) - brick_alpha(vm, mh - ex),
            brick_alpha(vm, mh + ey) - brick_alpha(vm, mh - ey),
            brick_alpha(vm, mh + ez) - brick_alpha(vm, mh - ez));
        var si_n = vec3<f32>(0.0, 1.0, 0.0);
        if (dot(si_g, si_g) > 1e-6) { si_n = normalize(rot * -normalize(si_g)); }
        var si_tau_s = 0.0;
        var si_tau_y = 0.0;
        for (var i = 1; i <= 3; i++) {
            si_tau_s += optical(brick_alpha(vm, mh + l_model * (2.5 * e * f32(i))), 2.5 * e, e);
            si_tau_y += optical(brick_alpha(vm, mh + vec3<f32>(0.0, 4.0 * e * f32(i), 0.0)), 4.0 * e, e);
        }
        let si_sh = exp(-si_tau_s * vox_shade) * csm * cloud_sun_shadow(hit_abs.xz);
        // x vox_albedo (0.6): the brick holds the cards' mean colour without the dark sub-voxel gaps between them,
        // which SmartImposter's per-texel atlas keeps; the stock path applies the same gain for that reason.
        lit = si_far_crown(vox_season_albedo(brick_sample(vm, uvw).rgb, season_d) * vox_albedo, hit_abs.xz, si_n,
            clamp(length(si_g), 0.2, 1.0), dir, si_sh, exp(-si_tau_y * vox_shade), length(hit_rel));
    }
#endif
    var o: FsOut;
    o.colour = vec4<f32>(apply_fog(lit, hit_rel), 1.0);
    if (vox_debug > 0.5) {
        o.colour = vec4<f32>(o.colour.rgb * 0.3 + vec3<f32>(0.6, 0.0, 0.6), 1.0);
    }
    let clip = reverse_z(frame.proj * frame.view * vec4<f32>(hit_rel, 1.0));
    o.depth = clamp(clip.z / clip.w, 0.0, 1.0);
    return o;
}
