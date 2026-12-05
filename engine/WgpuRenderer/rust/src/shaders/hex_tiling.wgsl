#define_import_path hex_tiling

// Hex-tiling (Mikkelsen 2022, "Practical Real-Time Hex-Tiling", JCGT 11(2)): the lattice and the
// per-cell transform, without any texture -- the caller samples its own bindings. Shared by the island
// terrain's GROUND-PBR (terrain.wgsl gp_hex) and the Whole World ground materials (shader3d.wgsl,
// FABLEFLIGHT WP2), so there is one implementation. Moved out of terrain.wgsl unchanged (2026-11-16).

// integer hash of a hex cell -> two values in 0..1 (PCG; exact for any cell, no sin() precision)
fn hex_hash(p: vec2<i32>) -> vec2<f32> {
    var h = bitcast<u32>(p.x) * 1597334677u ^ bitcast<u32>(p.y) * 3812015801u;
    h = h * 747796405u + 2891336453u;
    h = ((h >> ((h >> 28u) + 4u)) ^ h) * 277803737u;
    h = (h >> 22u) ^ h;
    let g = h * 1664525u + 1013904223u;
    return vec2<f32>(f32(h & 0xffffu), f32(g >> 16u)) / 65535.0;
}

fn hex_rot(p: vec2<f32>, a: f32) -> vec2<f32> {
    let c = cos(a);
    let s = sin(a);
    return vec2<f32>(c * p.x - s * p.y, s * p.x + c * p.y);
}

// The three hex cells round texture coordinate `st` (TriangleGrid: the skewed lattice of equilateral
// triangles whose vertices are the hex centres) and their barycentric weights.
struct HexCells {
    va: vec2<i32>,
    vb: vec2<i32>,
    vc: vec2<i32>,
    w: vec3<f32>,
};
fn hex_cells(st: vec2<f32>) -> HexCells {
    let sk = st * 3.4641016;
    let skewed = vec2<f32>(sk.x, -0.57735027 * sk.x + 1.15470054 * sk.y);
    let base = floor(skewed);
    let f = skewed - base;
    let z = 1.0 - f.x - f.y;
    let s = select(0.0, 1.0, z <= 0.0);
    let s2 = 2.0 * s - 1.0;
    var o: HexCells;
    o.w = vec3<f32>(-z * s2, s - f.y * s2, s - f.x * s2);
    let bi = vec2<i32>(base);
    let si = i32(s);
    o.va = bi + vec2<i32>(si, si);
    o.vb = bi + vec2<i32>(si, 1 - si);
    o.vc = bi + vec2<i32>(1 - si, si);
    return o;
}

// One cell's own random offset and rotation about its centre (Mikkelsen's MakeCenST / LoadRot2x2, the
// angle from the hash): xy = the cell's texture coordinate, z = its rotation (to turn gradients and
// normals). The offset is wrapped (fract) so the coordinate stays small where f32 has its precision.
fn hex_cell_uv(st: vec2<f32>, v: vec2<i32>, rot: f32) -> vec3<f32> {
    let cen = vec2<f32>(f32(v.x), 0.5 * f32(v.x) + 0.8660254 * f32(v.y)) / 3.4641016;
    let r = hex_hash(v);
    let a = (r.y * 2.0 - 1.0) * 3.14159265 * rot;
    let uv = hex_rot(st - cen, a) + fract(cen + r);
    return vec3<f32>(uv, a);
}
