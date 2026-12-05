#define_import_path si_impostor

// FAR-FOREST-SI impostors (WGR_FAR_FOREST_SI=1): the frame maths and the height-field march of
// SmartImposter's parallax octahedral impostors, ported 1:1 from SamG-Coder/SmartImposter (MIT,
// @34d4cb1) -- shared.glsl (octahedral maps, frameBasis, frameDir, pcg, treeTint) and impostor.rint
// (atlasUV, solid, coverageAt, marchFrame, pickFrame). ONE copy: the bake (gfx3d/si_bake.wgsl) writes
// the atlases with these functions and the colour pass and prepass (gpu_driven.wgsl) read them back
// with the same ones. A writer and a reader that disagree draw a mirrored or rotated tree, not an error.
//
// Conventions (theirs), all in MODEL space, y up:
//   * frame (i, j) of an N x N grid looks along -f, f = si_frame_dir((i, j), N) on the upper
//     hemisphere (hemi-octahedral map), f pointing from the tree towards the viewer;
//   * its screen axes are si_frame_basis(f): r (right, always horizontal) and u (up);
//   * a frame shows the square [-R, R]^2 around the bounding-sphere centre c, cropped about its
//     centre to `res` texels (across, up) of `square`; ext = R * res / square is half its size in m;
//   * in-frame uv = (dot(q, r), dot(q, u)) / (2 ext) + 0.5 for q = p - c, texel row index growing
//     with uv.y (= up); the height is dot(q, f) / R in [-1, 1], 1 = nearest the viewer.
// Atlases (one bindless slot each):
//   albedo rgba8:   sqrt(albedo).rgb, ambient occlusion
//   normal rgba16f: oct normal (full sphere, y pole), height along the frame, coverage
//   vis    rgba8:   sky seen (a), |mean normal| (spread), b.y * 0.5 + 0.5, b.z * 0.5 + 0.5
//                   (directional visibility V(L) = a + b . L)

// ---------------------------------------------------------------- hashing (shared.glsl)
fn si_pcg(v: u32) -> u32 {
    let state = v * 747796405u + 2891336453u;
    let word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
    return (word >> 22u) ^ word;
}
fn si_hash2(v: vec2<u32>) -> u32 {
    return si_pcg(v.x ^ si_pcg(v.y + 0x9e3779b9u));
}
// rnd(inout uint s): advances the state and returns [0, 1)
struct SiRnd {
    s: u32,
    x: f32,
};
fn si_rnd(s: u32) -> SiRnd {
    var r: SiRnd;
    r.s = si_pcg(s);
    r.x = f32(r.s) * (1.0 / 4294967296.0);
    return r;
}

// ---------------------------------------------------------------- octahedral maps (shared.glsl)
fn si_sign_nz(v: f32) -> f32 {
    return select(-1.0, 1.0, v >= 0.0);
}
// Full-sphere octahedral encoding with Y as the pole axis. Result in [-1,1]^2.
fn si_oct_encode(n_in: vec3<f32>) -> vec2<f32> {
    let n = n_in / (abs(n_in.x) + abs(n_in.y) + abs(n_in.z));
    var p = vec2<f32>(n.x, n.z);
    if (n.y < 0.0) {
        p = (vec2<f32>(1.0) - abs(vec2<f32>(p.y, p.x))) * vec2<f32>(si_sign_nz(p.x), si_sign_nz(p.y));
    }
    return p;
}
fn si_oct_decode(e: vec2<f32>) -> vec3<f32> {
    var v = vec3<f32>(e.x, 1.0 - abs(e.x) - abs(e.y), e.y);
    if (v.y < 0.0) {
        let p = (vec2<f32>(1.0) - abs(vec2<f32>(v.z, v.x))) * vec2<f32>(si_sign_nz(v.x), si_sign_nz(v.z));
        v.x = p.x;
        v.z = p.y;
    }
    return normalize(v);
}
// Hemi-octahedral mapping of the upper hemisphere (Y up) to [0,1]^2: edges = horizon, centre = up.
fn si_hemi_oct_encode(d_in: vec3<f32>) -> vec2<f32> {
    var d = d_in;
    d.y = max(d.y, 0.0);
    d = d / (abs(d.x) + d.y + abs(d.z));
    return vec2<f32>(d.x + d.z, d.x - d.z) * 0.5 + vec2<f32>(0.5);
}
fn si_hemi_oct_decode(uv: vec2<f32>) -> vec3<f32> {
    let o = uv * 2.0 - vec2<f32>(1.0);
    let p = vec2<f32>(o.x + o.y, o.x - o.y) * 0.5;
    return normalize(vec3<f32>(p.x, 1.0 - abs(p.x) - abs(p.y), p.y));
}
// Orthographic camera basis of a frame; f points from the tree towards the viewer.
struct SiBasis {
    r: vec3<f32>,
    u: vec3<f32>,
};
fn si_frame_basis(f: vec3<f32>) -> SiBasis {
    let up = select(vec3<f32>(0.0, 1.0, 0.0), vec3<f32>(0.0, 0.0, -1.0), abs(f.y) > 0.999);
    var b: SiBasis;
    b.r = normalize(cross(up, f));
    b.u = cross(f, b.r);
    return b;
}
// Direction of frame `cell` in an N x N hemi-octahedral grid (frames at grid vertices).
fn si_frame_dir(cell: vec2<f32>, n: f32) -> vec3<f32> {
    return si_hemi_oct_decode(cell / (n - 1.0));
}

// ---------------------------------------------------------------- materials (shared.glsl)
fn si_plant_tint(seed: u32, leafiness: f32) -> vec3<f32> {
    if (seed == 0u) {
        return vec3<f32>(1.0);
    }
    let s = si_pcg(seed * 7919u);
    let h1 = f32(s & 0xFFFFu) / 65535.0;
    let h2 = f32(s >> 16u) / 65535.0;
    let leaf_t = mix(vec3<f32>(0.82, 1.0, 0.70), vec3<f32>(1.18, 1.02, 0.62), h1) * mix(0.78, 1.18, h2);
    return mix(vec3<f32>(1.0), leaf_t, leafiness);
}

// ---------------------------------------------------------------- the march (impostor.rint)
struct SiCtx {
    nd_slot: u32,     // normal/height/coverage atlas (bindless); with BC, the normal atlas (xy)
    dc_slot: u32,     // BC only: the depth + coverage atlas (xy)
    bc: f32,          // 1 = the BC3/BC5 atlases (WGR_SI_BC)
    c: vec3<f32>,     // bounding-sphere centre (model space)
    r: f32,           // its radius
    n: f32,           // frames per side
    res: vec2<f32>,   // texels per frame (across, up)
    ext: vec2<f32>,   // half the frame's width and height (m)
    lod: f32,
    march_lod: f32,
    thr: f32,         // coverage threshold of a surface crossing
    bnd_slot: u32,    // WGR_SI_MARCH_BOUNDS: bindless slot of the per-frame bounds table (si_bounds.wgsl), 0 = none
};

fn si_atlas_uv(m: SiCtx, cell: vec2<f32>, uv: vec2<f32>) -> vec2<f32> {
    let pad = exp2(m.lod) * 0.5 / m.res;
    return (cell + clamp(uv, pad, vec2<f32>(1.0) - pad)) / m.n;
}

fn si_in_frame(uv: vec2<f32>) -> bool {
    return all(uv >= vec2<f32>(0.0)) && all(uv <= vec2<f32>(1.0));
}

// One of the three hemi-octahedral frames around direction v (from the tree towards the viewer),
// chosen with probability = its sharpened barycentric weight (the nearest view dominates, blending
// only near view boundaries). impostor.rint pickFrame.
fn si_pick_frame(n: f32, v: vec3<f32>, xi: f32) -> vec2<f32> {
    let gp = si_hemi_oct_encode(v) * (n - 1.0);
    let base = min(floor(gp), vec2<f32>(n - 2.0));
    let fr = gp - base;
    var c0: vec2<f32>;
    var c1: vec2<f32>;
    var c2: vec2<f32>;
    var w: vec3<f32>;
    if (fr.x + fr.y < 1.0) {
        c0 = base;
        c1 = base + vec2<f32>(1.0, 0.0);
        c2 = base + vec2<f32>(0.0, 1.0);
        w = vec3<f32>(1.0 - fr.x - fr.y, fr.x, fr.y);
    } else {
        c0 = base + vec2<f32>(1.0, 1.0);
        c1 = base + vec2<f32>(1.0, 0.0);
        c2 = base + vec2<f32>(0.0, 1.0);
        w = vec3<f32>(fr.x + fr.y - 1.0, 1.0 - fr.y, 1.0 - fr.x);
    }
    w = w * w;
    w = w * w;
    w = w / (w.x + w.y + w.z);
    if (xi < w.x) {
        return c0;
    }
    if (xi < w.x + w.y) {
        return c1;
    }
    return c2;
}

// The frame-space line of a model-space ray o + d t: S(t) = a + b t (uv in [0,1], height in [-1,1]).
struct SiLine {
    a: vec3<f32>,
    b: vec3<f32>,
};
fn si_frame_line(m: SiCtx, cell: vec2<f32>, o: vec3<f32>, d: vec3<f32>) -> SiLine {
    let f = si_frame_dir(cell, m.n);
    let fb = si_frame_basis(f);
    let s = vec2<f32>(0.5) / m.ext;
    let q0 = o - m.c;
    var l: SiLine;
    l.a = vec3<f32>(dot(q0, fb.r) * s.x + 0.5, dot(q0, fb.u) * s.y + 0.5, dot(q0, f) / m.r);
    l.b = vec3<f32>(dot(d, fb.r) * s.x, dot(d, fb.u) * s.y, dot(d, f) / m.r);
    return l;
}
