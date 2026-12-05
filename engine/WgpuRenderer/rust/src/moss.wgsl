// MOSS (WGR_MOSS): moss on stone, ruins, rocks, stumps and trunk bases in shaded damp places.
//
// Three passes in the world segment, after the opaque world and before the transparents
// (moss.rs). All three read the same habitat, evaluated from the scene depth -- never from the
// sun or a shadow, so the moss does not come and go with the time of day: it has been there a
// long time, and it stays as it is.
//   cs_emit   -- within ~2 m of the eye, scatter tufts of short fibres onto moss-covered surfaces.
//                Roots are fixed to WORLD cells (a hashed point per cell, dropped onto the
//                surface), and a cell is claimed only by the one pixel its point projects into,
//                so every tuft is emitted exactly once and the same tuft every frame: no
//                flicker, nothing swims as the camera moves.
//   fs_tint   -- everywhere moss grows, a multiplicative moss-green over the surface, so moss
//                reads from afar where no fibre can be seen; it is also the bed under the fibres.
//   vs_fibre / fs_fibre -- the tufts. Each fibre is lit by the light that reached its root (the
//                scene colour there, before the tint) times the same tint, so where the fibres
//                fade out at ~1.2-2 m they leave exactly the flat tint behind.
//
// Habitat: below ~1 m above the ground (where it is damp), on faces turned north or sloping up,
// wetter and denser inside forests (the canopy cover map), in patches; never on flat ground
// (terrain, roads, floors), never on whatever moves (vehicles, soldiers, animals: the
// exclusion spheres).
//
// After codevember-2026 05-moss (MIT, Adam Chernick): fibres never thinner than a pixel, that
// settle toward one colour with distance; near-black among the stems, deep green body,
// yellow-green tips; the R2-sequence cell hash. See THIRD_PARTY_NOTICES.md.

struct MossParams {
    inv_view_proj: mat4x4<f32>, // camera-relative, forward infinite-far (ndc.z 0 = near)
    view_proj: mat4x4<f32>,     // camera-relative, the inverse of the above
    cam_pos: vec4<f32>,         // xyz absolute camera position, w = exclusion count
    terrain: vec4<f32>,         // xy world origin, z terrain grid (m), w = 1 with a heightmap
    dims: vec4<f32>,            // xy render size (px), zw heightmap size (texels)
    look: vec4<f32>,            // x density gain, y fibre range (m), z tint range (m), w time (s)
    fibre: vec4<f32>,           // x cell size (m), y fibre height (m), z metres per pixel at 1 m, w tint strength
    grid: vec4<f32>,            // the engine's habitat grid: x0, z0, cell (m), size (texels); size 0 = none yet
    exclusions: array<vec4<f32>, 32>,
};

struct Tuft {
    root: vec4<f32>,   // xyz absolute root, w = height scale (0..1, the distance fade)
    up: vec4<f32>,     // xyz growth direction (unit), w = seed
    light: vec4<f32>,  // rgb = the light at the root times the tint, w = coverage
};

@group(0) @binding(0) var<uniform> p: MossParams;
@group(0) @binding(1) var depth_tex: texture_depth_2d;
@group(0) @binding(2) var heightmap: texture_2d<f32>;
@group(0) @binding(3) var canopy: texture_2d<f32>;
// The engine's per-object verdict around the camera (EngineWgpu.cpp MossClassOf): 1 on the footprint of
// a tree trunk, a forest block, a rock, a stone wall or a ruin; 0 under every building, metal, painted or
// glass object and everywhere else. No grid yet = no moss.
@group(0) @binding(7) var moss_grid: texture_2d<f32>;

fn grid_allows(world: vec3<f32>) -> bool {
    let n = i32(p.grid.w);
    if (n <= 0) {
        return false;
    }
    let c = vec2<i32>(floor((world.xz - p.grid.xy) / p.grid.z));
    if (any(c < vec2<i32>(0)) || any(c >= vec2<i32>(n))) {
        return false;
    }
    return textureLoad(moss_grid, c, 0).r > 0.5;
}

// ---------- shared helpers ----------

fn unproject(ndc: vec3<f32>) -> vec3<f32> {
    let h = p.inv_view_proj * vec4<f32>(ndc, 1.0);
    let w = select(h.w, select(-1.0e-20, 1.0e-20, h.w >= 0.0), abs(h.w) < 1.0e-20);
    return h.xyz / w;
}

// Camera-relative position of the surface at pixel `px` (0 = sky).
fn surface_at(px: vec2<i32>) -> vec4<f32> {
    let dims = vec2<i32>(textureDimensions(depth_tex));
    let q = clamp(px, vec2<i32>(0), dims - vec2<i32>(1));
    let d = textureLoad(depth_tex, q, 0);
    if (d <= 0.0) {
        return vec4<f32>(0.0);
    }
    let uv = (vec2<f32>(q) + vec2<f32>(0.5)) / vec2<f32>(dims);
    let ndc = vec3<f32>(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, 1.0 - d);
    return vec4<f32>(unproject(ndc), 1.0);
}

// Geometric normal from the depth, the flatter of each pair of neighbours (so an edge does not
// bend it), turned to face the eye.
fn normal_at(px: vec2<i32>, c: vec3<f32>) -> vec3<f32> {
    let xl = surface_at(px - vec2<i32>(1, 0));
    let xr = surface_at(px + vec2<i32>(1, 0));
    let yu = surface_at(px - vec2<i32>(0, 1));
    let yd = surface_at(px + vec2<i32>(0, 1));
    var dx = xr.xyz - c;
    if (xr.w < 0.5 || (xl.w > 0.5 && length(c - xl.xyz) < length(dx))) {
        dx = c - xl.xyz;
    }
    var dy = yd.xyz - c;
    if (yd.w < 0.5 || (yu.w > 0.5 && length(c - yu.xyz) < length(dy))) {
        dy = c - yu.xyz;
    }
    var n = cross(dy, dx);
    let l = length(n);
    if (!(l > 1.0e-12)) {
        return -normalize(c);
    }
    n = n / l;
    return select(n, -n, dot(n, c) > 0.0);
}

// True where the surface around a pixel is locally flat (a wall, a rock face, a trunk), false on
// foliage, litter cards and silhouettes, where neighbouring depths jump about: the second
// difference must stay small against the first in both directions.
fn solid_at(px: vec2<i32>, c: vec3<f32>) -> bool {
    let xl = surface_at(px - vec2<i32>(2, 0));
    let xr = surface_at(px + vec2<i32>(2, 0));
    let yu = surface_at(px - vec2<i32>(0, 2));
    let yd = surface_at(px + vec2<i32>(0, 2));
    if (xl.w < 0.5 || xr.w < 0.5 || yu.w < 0.5 || yd.w < 0.5) {
        return false;
    }
    let ax = xr.xyz - c;
    let bx = xl.xyz - c;
    let ay = yd.xyz - c;
    let by = yu.xyz - c;
    let kx = length(ax + bx) / max(length(ax) + length(bx), 1.0e-6);
    let ky = length(ay + by) / max(length(ay) + length(by), 1.0e-6);
    return max(kx, ky) < 0.25;
}

fn hm_load(ix: i32, iz: i32) -> f32 {
    let w = i32(p.dims.z);
    let h = i32(p.dims.w);
    return textureLoad(heightmap, vec2<i32>(clamp(ix, 0, w - 1), clamp(iz, 0, h - 1)), 0).x;
}

// The terrain's own triangle interpolation (grass.wgsl sample_height_linear).
fn ground_y(xz: vec2<f32>) -> f32 {
    let coord = (xz - p.terrain.xy) / p.terrain.z;
    let cell = floor(coord);
    let f = coord - cell;
    let ix = i32(cell.x);
    let iz = i32(cell.y);
    let y00 = hm_load(ix, iz);
    let y01 = hm_load(ix + 1, iz);
    let y10 = hm_load(ix, iz + 1);
    let y11 = hm_load(ix + 1, iz + 1);
    if (f.x <= 1.0 - f.y) {
        return y00 + (y10 - y00) * f.y + (y01 - y00) * f.x;
    }
    return y10 + (y01 - y11) - (y10 - y11) * f.x - (y01 - y11) * f.y;
}

// Canopy cover 0..1 (the alpha of the terrain sky-visibility mask: how much sky the crowns hide).
fn forest_at(xz: vec2<f32>) -> f32 {
    let span = p.dims.zw * p.terrain.z;
    let uv = (xz - p.terrain.xy) / span;
    if (uv.x < 0.0 || uv.y < 0.0 || uv.x > 1.0 || uv.y > 1.0) {
        return 0.0;
    }
    let cd = vec2<i32>(textureDimensions(canopy));
    let t = clamp(vec2<i32>(uv * vec2<f32>(cd)), vec2<i32>(0), cd - vec2<i32>(1));
    return clamp(textureLoad(canopy, t, 0).a, 0.0, 1.0);
}

fn hash_u(n: u32) -> u32 {
    var x = n;
    x = x ^ (x >> 16u);
    x = x * 0x7feb352du;
    x = x ^ (x >> 15u);
    x = x * 0x846ca68bu;
    x = x ^ (x >> 16u);
    return x;
}

// Four random numbers for a world cell. As codevember's moss: the cell is first spread along
// Martin Roberts' R2 sequence so neighbours land far apart, then scrambled (here by an integer
// hash, which stays exact at any world coordinate).
fn cell_hash(c: vec3<i32>) -> vec4<f32> {
    let q = vec3<f32>(vec3<i32>(c.x % 1021, c.y % 1021, c.z % 1021));
    let a = fract(q.x * 0.7548776662 + q.y * 0.569840291 + q.z * 0.4236067977);
    let hx = u32(c.x) * 73856093u;
    let hy = u32(c.y) * 19349663u;
    let hz = u32(c.z) * 83492791u;
    let s = hash_u(hx ^ hy ^ hz ^ u32(a * 65535.0));
    let t = hash_u(s + 0x9e3779b9u);
    return vec4<f32>(f32(s & 0xffffu), f32(s >> 16u), f32(t & 0xffffu), f32(t >> 16u)) / 65535.0;
}

fn vhash(p3: vec3<f32>) -> f32 {
    let q = fract(p3 * vec3<f32>(0.1031, 0.1030, 0.0973));
    let r = q + dot(q, q.yxz + 33.33);
    return fract((r.x + r.y) * r.z);
}

fn vnoise(x: vec3<f32>) -> f32 {
    let i = floor(x);
    let f = fract(x);
    let u = f * f * (3.0 - 2.0 * f);
    let a = mix(mix(vhash(i), vhash(i + vec3<f32>(1.0, 0.0, 0.0)), u.x),
                mix(vhash(i + vec3<f32>(0.0, 1.0, 0.0)), vhash(i + vec3<f32>(1.0, 1.0, 0.0)), u.x), u.y);
    let b = mix(mix(vhash(i + vec3<f32>(0.0, 0.0, 1.0)), vhash(i + vec3<f32>(1.0, 0.0, 1.0)), u.x),
                mix(vhash(i + vec3<f32>(0.0, 1.0, 1.0)), vhash(i + vec3<f32>(1.0, 1.0, 1.0)), u.x), u.y);
    return mix(a, b, u.z);
}

// How much moss a surface point carries, 0..1. Static: position and orientation only.
fn habitat(world: vec3<f32>, n: vec3<f32>) -> f32 {
    if (p.terrain.w < 0.5 || !grid_allows(world)) {
        return 0.0;
    }
    let h = world.y - ground_y(world.xz);
    if (h < -0.25 || h > 2.6 || n.y < -0.3) {
        return 0.0;
    }
    // Flat on the ground is terrain, road, a floor or a decal: never.
    if (n.y > 0.93) {
        return 0.0;
    }
    // A local, mostly horizontal frame for the noise, so the patches are not stretched on walls.
    let wobble = vnoise(world * vec3<f32>(1.1, 1.1, 1.1) + vec3<f32>(17.0, 3.0, 41.0));
    // Walls, rocks, trunks: from the foot up to a damp line that wanders between ~0.4 and ~1.1 m.
    let vertical = 1.0 - smoothstep(0.45, 0.85, abs(n.y));
    let line = 0.35 + 0.75 * wobble;
    let base = 1.0 - smoothstep(line * 0.55, line, h);
    // north (+z) faces stay in shade; others carry it only near the foot
    let north = smoothstep(-0.45, 0.7, n.z);
    let g_side = vertical * base * mix(0.38, 1.0, north);
    // Faces sloping up (rock flanks and tops, a stump's crown) hold water and grow it higher up.
    // (and stand clear of the ground: a leaf card or litter lying on the floor is not a rock top)
    let g_up = smoothstep(0.35, 0.6, n.y) * (1.0 - smoothstep(1.4, 2.5, h)) * mix(0.6, 1.0, north) * smoothstep(0.08, 0.2, h);
    let g = max(g_side, g_up);
    if (g <= 0.0) {
        return 0.0;
    }
    // Inside a forest it is wetter and darker: more, and denser.
    let damp = mix(0.25, 1.0, smoothstep(0.05, 0.45, forest_at(world.xz)));
    // Patches: broad pockets and a finer edge, as the codevember habitat's "pocket" noise.
    let pocket = vnoise(world * 2.3) * 0.62 + vnoise(world * 7.9 + vec3<f32>(5.0, 9.0, 1.0)) * 0.38;
    var cover = smoothstep(0.52, 0.66, pocket * 0.55 + g * damp * 0.62 * p.look.x);
    if (cover <= 0.0) {
        return 0.0;
    }
    // Nothing that moves.
    let ne = u32(clamp(p.cam_pos.w, 0.0, 32.0));
    for (var i = 0u; i < ne; i = i + 1u) {
        let e = p.exclusions[i];
        let dd = length(world - e.xyz);
        cover = cover * smoothstep(e.w, e.w + 0.25, dd);
    }
    return cover;
}

// The multiplicative moss colour for a coverage (also what the fibres are tinted by).
const MOSS_MULT: vec3<f32> = vec3<f32>(0.36, 0.50, 0.20);
fn tint_for(cover: f32, world: vec3<f32>) -> vec3<f32> {
    let hue = vnoise(world * 3.1 + vec3<f32>(2.0, 7.0, 3.0));
    let moss = MOSS_MULT * mix(vec3<f32>(0.85, 0.9, 1.0), vec3<f32>(1.15, 1.08, 0.75), hue);
    return mix(vec3<f32>(1.0), moss, clamp(cover * p.fibre.w, 0.0, 1.0));
}

// ---------- the tint ----------

struct VsOut {
    @builtin(position) clip: vec4<f32>,
    @location(0) uv: vec2<f32>,
};

@vertex
fn vs_full(@builtin(vertex_index) vi: u32) -> VsOut {
    let uv = vec2<f32>(f32((vi << 1u) & 2u), f32(vi & 2u));
    var out: VsOut;
    out.uv = uv;
    out.clip = vec4<f32>(uv * vec2<f32>(2.0, -2.0) + vec2<f32>(-1.0, 1.0), 0.0, 1.0);
    return out;
}

// Blended as dst * src: returns the multiplier (white = untouched).
@fragment
fn fs_tint(in: VsOut) -> @location(0) vec4<f32> {
    let px = vec2<i32>(in.clip.xy);
    let c = surface_at(px);
    if (c.w < 0.5) {
        return vec4<f32>(1.0);
    }
    let dist = length(c.xyz);
    if (dist > p.look.z) {
        return vec4<f32>(1.0);
    }
    let world = c.xyz + p.cam_pos.xyz;
    if (!solid_at(px, c.xyz)) {
        return vec4<f32>(1.0);
    }
    let n = normal_at(px, c.xyz);
    let cover = habitat(world, n) * (1.0 - smoothstep(p.look.z * 0.6, p.look.z, dist));
    if (cover <= 0.0) {
        return vec4<f32>(1.0);
    }
    // WGR_MOSS_DEBUG: coverage as magenta (terrain.w = 2)
    if (p.terrain.w > 1.5) {
        return vec4<f32>(mix(vec3<f32>(1.0), vec3<f32>(1.0, 0.0, 1.0), clamp(cover * 2.0, 0.0, 1.0)), 1.0);
    }
    return vec4<f32>(tint_for(cover, world), 1.0);
}

// ---------- the scatter ----------

@group(0) @binding(4) var scene: texture_2d<f32>;
@group(0) @binding(5) var<storage, read_write> tufts: array<Tuft>;
// draw-indirect arguments: vertex count, instance count (the tuft count), first vertex, first instance
@group(0) @binding(6) var<storage, read_write> args: array<atomic<u32>, 4>;

const TUFT_VERTS: u32 = 45u; // 5 fibres x 3 triangles
override MAX_TUFTS: u32 = 65536u;

fn to_pixel(rel: vec3<f32>) -> vec3<f32> {
    let c = p.view_proj * vec4<f32>(rel, 1.0);
    if (c.w <= 1.0e-6) {
        return vec3<f32>(-1.0, -1.0, 0.0);
    }
    let ndc = c.xy / c.w;
    return vec3<f32>((ndc.x * 0.5 + 0.5) * p.dims.x, (0.5 - ndc.y * 0.5) * p.dims.y, 1.0);
}

@compute @workgroup_size(8, 8, 1)
fn cs_emit(@builtin(global_invocation_id) gid: vec3<u32>) {
    if (gid.x == 0u && gid.y == 0u) {
        atomicStore(&args[0], TUFT_VERTS);
    }
    if (f32(gid.x) >= p.dims.x || f32(gid.y) >= p.dims.y) {
        return;
    }
    let px = vec2<i32>(gid.xy);
    let c = surface_at(px);
    if (c.w < 0.5) {
        return;
    }
    let dist = length(c.xyz);
    let range = p.look.y;
    if (dist > range || dist < 0.05) {
        return;
    }
    let world = c.xyz + p.cam_pos.xyz;
    if (!solid_at(px, c.xyz)) {
        return;
    }
    let n = normal_at(px, c.xyz);
    let cover = habitat(world, n);
    if (cover < 0.04) {
        return;
    }
    let s = p.fibre.x;
    let dir = c.xyz / dist;
    // The cells this pixel's ray crosses near the surface: a cell's point can only project into
    // this pixel if it lies on (about) this ray, and is only accepted within half a cell of the
    // surface.
    var last = vec3<i32>(2147483647);
    for (var k = -2; k <= 2; k = k + 1) {
        let probe = world + dir * (f32(k) * 0.5 * s);
        let cell = vec3<i32>(floor(probe / s));
        if (all(cell == last)) {
            continue;
        }
        last = cell;
        let r = cell_hash(cell);
        let hpt = (vec3<f32>(cell) + vec3<f32>(0.15) + r.xyz * 0.7) * s;
        let off = dot(n, hpt - world);
        if (abs(off) > 0.5 * s) {
            continue;
        }
        let pix = to_pixel(hpt - p.cam_pos.xyz);
        if (pix.z < 0.5 || any(vec2<i32>(floor(pix.xy)) != px)) {
            continue;
        }
        // thinner where the moss is thin: a cell grows a tuft by its own fixed chance
        if (r.w > cover) {
            continue;
        }
        let root = hpt - n * off;
        let fade = 1.0 - smoothstep(range * 0.6, range, length(root - p.cam_pos.xyz));
        if (fade <= 0.0) {
            continue;
        }
        let idx = atomicAdd(&args[1], 1u);
        if (idx >= MAX_TUFTS) {
            return;
        }
        let lit = textureLoad(scene, px, 0).rgb * tint_for(cover, world);
        // growth leans a little upward and a little at random
        let rnd = vec3<f32>(fract(r.x * 7.13), fract(r.y * 5.71), fract(r.z * 3.37)) - vec3<f32>(0.5);
        let up = normalize(n + rnd * 0.45 + vec3<f32>(0.0, 0.3, 0.0));
        tufts[idx] = Tuft(vec4<f32>(root, fade), vec4<f32>(up, r.w * 997.0 + r.x), vec4<f32>(max(lit, vec3<f32>(0.0)), cover));
    }
}

// ---------- the fibres ----------

@group(1) @binding(0) var<storage, read> tufts_r: array<Tuft>;

struct FibreOut {
    @builtin(position) clip: vec4<f32>,
    @location(0) colour: vec3<f32>,
};

@vertex
fn vs_fibre(@builtin(vertex_index) vi: u32, @builtin(instance_index) ii: u32) -> FibreOut {
    var out: FibreOut;
    let t = tufts_r[ii];
    let fibre = vi / 9u;
    let corner = vi % 9u;
    let seed = t.up.w + f32(fibre) * 1.618;
    let r1 = fract(sin(seed * 12.9898) * 43758.5453);
    let r2 = fract(sin(seed * 78.233) * 24634.6345);
    let r3 = fract(sin(seed * 39.425) * 11734.217);
    let up = t.up.xyz;
    let a = normalize(cross(up, vec3<f32>(0.31, 0.27, 0.91)));
    let b = cross(up, a);
    let ang = r1 * 6.2831853;
    let toward = a * cos(ang) + b * sin(ang);
    let beside = b * cos(ang) - a * sin(ang);
    // spread the fibres of a tuft over ~0.4 of a cell
    let spread = p.fibre.x * 0.42;
    let base = t.root.xyz + (toward * (r2 - 0.5) + beside * (r3 - 0.5)) * spread * 2.0;
    let rel = base - p.cam_pos.xyz;
    let dist = length(rel);
    let tall = p.fibre.y * mix(0.55, 1.25, r2) * t.root.w * mix(0.7, 1.0, t.light.w);
    // never thinner than a pixel can hold (codevember: or far fibres break into flecks)
    let wide = max(p.fibre.y * 0.11, dist * p.fibre.z * 1.1);
    // the three triangles: root pair, mid pair, tip
    var y = 0.0;
    var x = 0.0;
    switch corner {
        case 0u: { y = 0.0; x = -1.0; }
        case 1u: { y = 0.0; x = 1.0; }
        case 2u: { y = 0.55; x = -0.8; }
        case 3u: { y = 0.0; x = 1.0; }
        case 4u: { y = 0.55; x = 0.8; }
        case 5u: { y = 0.55; x = -0.8; }
        case 6u: { y = 0.55; x = -0.8; }
        case 7u: { y = 0.55; x = 0.8; }
        default: { y = 1.0; x = 0.0; }
    }
    // a slow sway, rooted (amplitude ~ 4 mm at the tip, as codevember's)
    let sway = sin(p.look.w * 1.3 + base.x * 3.0 + base.z * 2.3) * 0.004 * y * y;
    let lean = (r3 - 0.3) * 0.6;
    // face the camera across the fibre so it never goes edge-on
    let view = normalize(rel);
    var across = normalize(cross(up, view));
    if (!(length(cross(up, view)) > 1.0e-4)) {
        across = beside;
    }
    let pos = base + up * (tall * y) + toward * (lean * tall * y * y + sway) + across * (x * wide * 0.5);
    out.clip = p.view_proj * vec4<f32>(pos - p.cam_pos.xyz, 1.0);
    // near-black among the stems, the light's own colour through the body, a yellow-green tip,
    // settling to the flat tint with distance so far fibres do not flicker against each other
    let settled = smoothstep(0.5, 1.6, dist);
    let stem = mix(0.22, 0.7, settled);
    let tip = mix(vec3<f32>(1.25, 1.3, 0.8), vec3<f32>(1.0), settled);
    let shade = mix(vec3<f32>(stem), vec3<f32>(1.0), smoothstep(0.0, 0.5, y));
    out.colour = t.light.rgb * mix(shade, tip, smoothstep(0.6, 1.0, y) * (1.0 - settled)) * mix(0.8, 1.15, r1);
    return out;
}

@fragment
fn fs_fibre(in: FibreOut) -> @location(0) vec4<f32> {
    return vec4<f32>(in.colour, 1.0);
}
