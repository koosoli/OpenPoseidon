// SPDX-License-Identifier: GPL-3.0-or-later
// Portions ported from SmartImposter (c) 2026 SamG-Coder, MIT; see THIRD_PARTY_NOTICES.md
// (src/lawn.rs `tile`, shaders/bake.rgen `bakeLawn`, shaders/tri.rchit's lawn-blade colours).
//! The lawn's one-time bake: the blade tile, and its views as a CPU max-height raster.
//!
//! A view from direction f (towards the viewer) is laid out on the plane of the blade tips: texel
//! (u, v) is the line through the point (u, v) x T of that plane along f, and stores where the
//! FIRST blade on that line is, as a height above the ground (0 ground .. 1 tips), with the blade's
//! colour, normal and coverage there. Every point P on that line projects to the same texel,
//!     uv = (P.xz + f.xz / f.y * (H - P.y)) / T,
//! so the view is an orthographic projection of the tile along f, and the first blade a ray coming
//! down the line meets is the highest one on it: a max-height z-buffer. SmartImposter traces rays
//! for this; rasterising gives the same answer exactly, with wgpu's lack of ray tracing beside the
//! point. The tile is rasterised with its copies around it, so the gutter texels on each side of a
//! view hold the neighbouring copy and the views wrap.

use super::{AZIMUTHS, GUTTER, RES, SLOPES, SLOPE_MAX, SLOPE_MIN, SS};
use glam::Vec3;

/// The grass the tile is made of. From the environment once (`from_env`); the defaults stand for
/// the engine's meadow (mid blades are 0.29..0.71 x 1.4 m x their species' height).
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct LawnShape {
    /// no blade tip is above this (m). WGR_LAWN_HEIGHT.
    pub height: f32,
    /// edge of the square that is baked and repeated (m): four blade heights (SmartImposter)
    pub tile: f32,
    /// blades in the tile. WGR_LAWN_BLADES.
    pub blades: usize,
    /// 0 a mown lawn .. 1 a meadow: blades of every length, arching, seed stalks
    pub wild: f32,
    /// segments per blade (long blades arch: more of them)
    pub segments: usize,
    /// the height patches stand between this part of the height and all of it (lawnh.glsl)
    pub patch_low: f32,
    /// share of blades gone to straw (SmartImposter: 6 %; the engine's meadow has straw tips and seed heads
    /// all through it, OUR default 30 %). WGR_LAWN_STRAW.
    pub straw: f32,
}

impl LawnShape {
    pub fn new(height: f32, blades: usize) -> Self {
        let height = height.clamp(0.02, 0.8);
        let wild = ((height - 0.08) / 0.12).clamp(0.0, 1.0);
        LawnShape {
            height,
            tile: (4.0 * height).clamp(0.42, 1.6),
            blades: blades.clamp(16, 40_000),
            wild,
            segments: if wild > 0.3 { 6 } else { 4 },
            patch_low: 0.55,
            straw: 0.3,
        }
    }

    pub fn from_env() -> Self {
        let h = super::env_f32("WGR_LAWN_HEIGHT", 0.6, 0.02, 0.8);
        let n = std::env::var("WGR_LAWN_BLADES").ok().and_then(|v| v.trim().parse::<usize>().ok()).unwrap_or(2300);
        let mut s = Self::new(h, n);
        s.straw = super::env_f32("WGR_LAWN_STRAW", 0.3, 0.0, 1.0);
        s
    }

    /// How many copies of the tile the flattest view's rays cross on each side.
    pub fn copies(&self) -> i32 {
        (self.height * SLOPE_MAX / self.tile + 0.05).ceil() as i32
    }
}

/// One blade-tile mesh: positions (bases at y = 0), normals, uv (x across, y root 0 .. tip 1,
/// + 2 on a seed stalk), and per blade its two random numbers (the shade it takes).
pub struct Tile {
    pub positions: Vec<Vec3>,
    pub normals: Vec<Vec3>,
    pub uvs: Vec<[f32; 2]>,
    pub indices: Vec<u32>,
    /// per triangle: its blade
    pub tri_blade: Vec<u32>,
    /// per blade: (h1, h2)
    pub blade_rand: Vec<[f32; 2]>,
}

struct Rng(u64);
impl Rng {
    fn f(&mut self) -> f32 {
        self.0 ^= self.0 << 13;
        self.0 ^= self.0 >> 7;
        self.0 ^= self.0 << 17;
        (self.0 >> 40) as f32 / (1u64 << 24) as f32
    }
}

// (SmartImposter's pcg, for the blade's shade: shaders/shared.glsl)
fn pcg(v: u32) -> u32 {
    let state = v.wrapping_mul(747_796_405).wrapping_add(2_891_336_453);
    let word = ((state >> ((state >> 28) + 4)) ^ state).wrapping_mul(277_803_737);
    (word >> 22) ^ word
}

/// One square (`tile`) of blades: curved, tapering ribbons in clumps, leaning every way; unmown
/// grass also has straight stalks with a seed head. A port of SmartImposter's lawn::tile.
pub fn tile(shape: &LawnShape) -> Tile {
    let t_edge = shape.tile;
    let mut rng = Rng(0x9E37_79B9_7F4A_7C15);
    let (height, wild) = (shape.height, shape.wild);
    // (blades grow with the grass: 2.4-3.6 mm wide in a lawn, 6-9 mm in tall grass)
    let grown = (height / 0.045).sqrt().min(2.6);
    let n = shape.blades;
    // (a clump: where it stands and its shade of green, which its blades share)
    let clumps: Vec<[f32; 3]> = (0..(n / 28).max(1)).map(|_| [rng.f() * t_edge, rng.f() * t_edge, rng.f()]).collect();
    // taller and shorter patches a hand across, wrapping round the tile
    let patches = |x: f32, z: f32| {
        let (u, v) = (x / t_edge * std::f32::consts::TAU, z / t_edge * std::f32::consts::TAU);
        0.5 + 0.25 * ((2.0 * u + 1.3).sin() * (3.0 * v + 0.4).cos() + (3.0 * u - 2.0 * v + 2.1).sin())
    };
    let seg = shape.segments;
    let mut m = Tile {
        positions: Vec::new(),
        normals: Vec::new(),
        uvs: Vec::new(),
        indices: Vec::new(),
        tri_blade: Vec::new(),
        blade_rand: Vec::new(),
    };
    for blade in 0..n {
        let (bx, bz, shade) = if rng.f() < 0.7 {
            let c = clumps[(rng.f() * clumps.len() as f32) as usize % clumps.len()];
            let (r, a) = (0.018 * grown * rng.f().sqrt(), rng.f() * std::f32::consts::TAU);
            ((c[0] + r * a.cos()).rem_euclid(t_edge), (c[1] + r * a.sin()).rem_euclid(t_edge), c[2] + 0.3 * (rng.f() - 0.5))
        } else {
            (rng.f() * t_edge, rng.f() * t_edge, rng.f())
        };
        let (r_len, r_bend) = (rng.f(), rng.f() * rng.f());
        let stalk = rng.f() < 0.022 * wild;
        let mut length = height
            * ((0.5 + 0.5 * r_len.powf(0.6)) * (1.0 - wild) + (0.32 + 0.68 * r_len.powf(0.8)) * wild)
            * (0.78 + 0.22 * patches(bx, bz));
        let mut bend = (0.12 + 0.8 * r_bend + wild * (0.1 + 0.45 * r_len)).min(0.95);
        let az = rng.f() * std::f32::consts::TAU;
        let lean = Vec3::new(az.cos(), 0.0, az.sin());
        let twist = (rng.f() - 0.5) * 1.2;
        let mut width = (0.0024 + 0.0012 * rng.f()) * grown;
        if stalk {
            length = height * (0.62 + 0.38 * r_len);
            bend = 0.04 + 0.5 * r_bend;
            width *= 0.4;
        }
        // the blade's random number (SmartImposter: a 6-bit leaf id through pcg)
        let leaf = (shade.clamp(0.0, 0.999) * 64.0) as u32 & 63;
        let lr = pcg(leaf.wrapping_mul(7919).wrapping_add(91).wrapping_add(blade as u32 * 64));
        m.blade_rand.push([(lr & 0xFFFF) as f32 / 65535.0, (lr >> 16) as f32 / 65535.0]);
        let first = m.positions.len() as u32;
        for s in 0..=seg {
            let t = s as f32 / seg as f32;
            let centre = Vec3::new(bx, 0.0, bz) + lean * (length * bend * t * t) + Vec3::Y * (length * t * (1.0 - 0.3 * bend * t));
            let along = (lean * (2.0 * bend * t) + Vec3::Y * (1.0 - 0.6 * bend * t)).normalize();
            let a = az + std::f32::consts::FRAC_PI_2 + twist * t;
            let across = Vec3::new(a.cos(), 0.0, a.sin());
            let across = (across - along * across.dot(along)).normalize();
            let half = if stalk {
                0.5 * width * (1.0 + 2.2 * (std::f32::consts::PI * ((t - 0.72) / 0.28).clamp(0.0, 1.0)).sin())
            } else {
                0.5 * width * (1.0 - 0.8 * t.powf(1.6))
            };
            let mut face = across.cross(along).normalize();
            if face.y < 0.0 {
                face = -face;
            }
            for side in [-1.0f32, 1.0] {
                m.positions.push(centre + across * (half * side));
                // normals lean up (a blade is lit from above whichever way it faces), and the two
                // edges fold apart a little (the blade's V section)
                m.normals.push((face * 0.6 + Vec3::Y * 0.4 + across * (0.3 * side)).normalize());
                m.uvs.push([0.5 + 0.5 * side, t + if stalk { 2.0 } else { 0.0 }]);
            }
        }
        for s in 0..seg as u32 {
            let k = first + 2 * s;
            m.indices.extend_from_slice(&[k, k + 1, k + 2, k + 1, k + 3, k + 2]);
            m.tri_blade.extend_from_slice(&[blade as u32; 2]);
        }
    }
    m
}

/// A blade's colour where it is hit (SmartImposter tri.rchit, the lawn tile's blades): darker and
/// bluer at the root, lighter and yellower at the tip, every blade its own shade, a few straw.
fn blade_albedo(uv: [f32; 2], rand: [f32; 2], straw_share: f32) -> Vec3 {
    let stalk = uv[1] > 1.5;
    let t = if stalk { uv[1] - 2.0 } else { uv[1] }.clamp(0.0, 1.0);
    let (h1, h2) = (rand[0], rand[1]);
    let ss = |e0: f32, e1: f32, x: f32| {
        let k = ((x - e0) / (e1 - e0)).clamp(0.0, 1.0);
        k * k * (3.0 - 2.0 * k)
    };
    let mut green = Vec3::new(0.026, 0.050, 0.012).lerp(Vec3::new(0.070, 0.118, 0.028), ss(0.0, 0.85, t));
    green *= Vec3::new(1.10, 1.0, 0.72).lerp(Vec3::new(0.90, 1.0, 1.10), h1) * (0.78 + 0.42 * h2);
    let straw = Vec3::new(0.16, 0.13, 0.06) * (0.7 + 0.4 * h1);
    let mut albedo = green.lerp(straw, if h2 >= 1.0 - straw_share { 1.0 } else { 0.0 } * ss(0.2, 0.7, t));
    albedo *= 0.86 + 0.14 * (uv[0] * 2.0 - 1.0).abs(); // the midrib
    if stalk {
        albedo = green
            .lerp(straw, ss(0.25, 0.7, t))
            .lerp(Vec3::new(0.125, 0.105, 0.055) * (0.75 + 0.4 * h1), ss(0.68, 0.76, t));
    }
    albedo
}

/// Ambient occlusion at a height h (0 ground .. 1 tips) in the slab. SmartImposter traces it
/// (blades around, the ground closing the lower half); here it is the expected openness of a
/// point that far down a uniform layer: the ground hides half the sphere at the root and the
/// blades above close in, the tips see most of the sky.
pub fn slab_ao(h: f32) -> f32 {
    0.22 + 0.68 * h.clamp(0.0, 1.0).powf(0.7)
}

/// Direction of view `cell` = (azimuth index, slope index), from the lawn towards the viewer
/// (SmartImposter shared.glsl lawnFrameDir; lawn.wgsl lawn_frame_dir is the same).
pub fn frame_dir(cell: [f32; 2]) -> Vec3 {
    let az = cell[0] / AZIMUTHS as f32 * std::f32::consts::TAU;
    let s = SLOPE_MIN * (SLOPE_MAX / SLOPE_MIN).powf(cell[1] / (SLOPES - 1) as f32);
    Vec3::new(s * az.cos(), 1.0, s * az.sin()).normalize()
}

/// Octahedral encoding about +Y, in 0..1 (lawn.wgsl lawn_oct_decode).
pub fn oct_encode(n: Vec3) -> [f32; 2] {
    let l1 = n.x.abs() + n.y.abs() + n.z.abs();
    let (mut px, mut pz) = (n.x / l1, n.z / l1);
    if n.y < 0.0 {
        let (ax, az) = (px.abs(), pz.abs());
        px = (1.0 - az) * if px >= 0.0 { 1.0 } else { -1.0 };
        pz = (1.0 - ax) * if pz >= 0.0 { 1.0 } else { -1.0 };
    }
    [px * 0.5 + 0.5, pz * 0.5 + 0.5]
}

pub fn oct_decode(e: [f32; 2]) -> Vec3 {
    let (px, pz) = (e[0] * 2.0 - 1.0, e[1] * 2.0 - 1.0);
    let y = 1.0 - px.abs() - pz.abs();
    let (mut x, mut z) = (px, pz);
    if y < 0.0 {
        x = (1.0 - pz.abs()) * if px >= 0.0 { 1.0 } else { -1.0 };
        z = (1.0 - px.abs()) * if pz >= 0.0 { 1.0 } else { -1.0 };
    }
    Vec3::new(x, y, z).normalize()
}

/// Per-texel sums, weighted by coverage, so a mip is the sum of its four and the mean is the
/// sum over the weight (the colour of what is there, not of what is there and the holes).
#[derive(Clone, Copy, Default)]
struct Acc {
    cov: f32,
    h: f32,
    alb: [f32; 3],
    ao: f32,
    n: [f32; 3],
}

impl Acc {
    fn add(&mut self, o: &Acc) {
        self.cov += o.cov;
        self.h += o.h;
        self.ao += o.ao;
        for k in 0..3 {
            self.alb[k] += o.alb[k];
            self.n[k] += o.n[k];
        }
    }
}

/// Levels of a view of `res` texels: halving while it stays a whole number of texels.
pub fn level_count(res: u32) -> usize {
    let mut n = 1;
    let mut r = res;
    while r % 2 == 0 && r > 4 {
        r /= 2;
        n += 1;
    }
    n
}

pub struct AtlasLevel {
    pub w: u32,
    pub h: u32,
    /// rg8: height (0..1 of the blade height), coverage
    pub hc: Vec<u8>,
    /// rgba8: sqrt(albedo) rgb, ambient occlusion
    pub alb: Vec<u8>,
    /// rgba8: octahedral normal xy, normal spread (|mean normal|), 1
    pub nrm: Vec<u8>,
}

pub struct Atlas {
    pub levels: Vec<AtlasLevel>,
    pub bake_ms: f64,
    pub blades: usize,
    /// coverage of the steepest view (how much of the ground the blades hide from above)
    pub top_cover: f32,
    /// the blades' mean colour (linear) over every view's covered texels: what the ground colour replaces
    pub mean_albedo: [f32; 3],
    /// read from the disk cache (bake_cached), not baked this run
    pub from_cache: bool,
}

/// Rasterise one view at `res` texels (gutter `gut`, `ss` x `ss` samples a texel) into per-texel
/// sums, `res * res` of them, row major (v = z).
fn bake_view(m: &Tile, shape: &LawnShape, f: Vec3, res: u32, gut: u32, ss: u32) -> Vec<Acc> {
    let (hgt, t_edge) = (shape.height, shape.tile);
    let sh = (f.x / f.y, f.z / f.y);
    let n = (res * ss) as i32;
    let tile_px = ((res - 2 * gut) * ss) as f32;
    let gut_px = (gut * ss) as f32;
    // projected vertices (copy 0): pixel x, pixel y, height 0..1
    let proj: Vec<[f32; 3]> = m
        .positions
        .iter()
        .map(|p| {
            let u = (p.x + sh.0 * (hgt - p.y)) / t_edge;
            let v = (p.z + sh.1 * (hgt - p.y)) / t_edge;
            [u * tile_px + gut_px, v * tile_px + gut_px, p.y / hgt]
        })
        .collect();
    let samples = (n * n) as usize;
    let mut zbuf = vec![f32::NEG_INFINITY; samples];
    let mut tri_of = vec![u32::MAX; samples];
    let mut bary = vec![[0.0f32; 2]; samples];
    for (t, tri) in m.indices.chunks_exact(3).enumerate() {
        let (a, b, c) = (proj[tri[0] as usize], proj[tri[1] as usize], proj[tri[2] as usize]);
        let area = (b[0] - a[0]) * (c[1] - a[1]) - (b[1] - a[1]) * (c[0] - a[0]);
        if area.abs() < 1e-9 {
            continue;
        }
        let inv = 1.0 / area;
        let (minx, maxx) = (a[0].min(b[0]).min(c[0]), a[0].max(b[0]).max(c[0]));
        let (miny, maxy) = (a[1].min(b[1]).min(c[1]), a[1].max(b[1]).max(c[1]));
        // the copies of this triangle that land in the view
        let kx0 = ((-maxx) / tile_px).ceil() as i32;
        let kx1 = ((n as f32 - minx) / tile_px).floor() as i32;
        let ky0 = ((-maxy) / tile_px).ceil() as i32;
        let ky1 = ((n as f32 - miny) / tile_px).floor() as i32;
        for ky in ky0..=ky1 {
            for kx in kx0..=kx1 {
                let (ox, oy) = (kx as f32 * tile_px, ky as f32 * tile_px);
                let x0 = ((minx + ox - 0.5).ceil() as i32).max(0);
                let x1 = ((maxx + ox - 0.5).floor() as i32).min(n - 1);
                let y0 = ((miny + oy - 0.5).ceil() as i32).max(0);
                let y1 = ((maxy + oy - 0.5).floor() as i32).min(n - 1);
                if x0 > x1 || y0 > y1 {
                    continue;
                }
                let (ax, ay) = (a[0] + ox, a[1] + oy);
                let (bx, by) = (b[0] + ox, b[1] + oy);
                let (cx, cy) = (c[0] + ox, c[1] + oy);
                for y in y0..=y1 {
                    let py = y as f32 + 0.5;
                    for x in x0..=x1 {
                        let px = x as f32 + 0.5;
                        // barycentrics of b and c
                        let w1 = ((px - ax) * (cy - ay) - (py - ay) * (cx - ax)) * inv;
                        let w2 = ((bx - ax) * (py - ay) - (by - ay) * (px - ax)) * inv;
                        let w0 = 1.0 - w1 - w2;
                        if w0 < 0.0 || w1 < 0.0 || w2 < 0.0 {
                            continue;
                        }
                        let z = w0 * a[2] + w1 * b[2] + w2 * c[2];
                        let i = (y * n + x) as usize;
                        if z > zbuf[i] {
                            zbuf[i] = z;
                            tri_of[i] = t as u32;
                            bary[i] = [w1, w2];
                        }
                    }
                }
            }
        }
    }
    let r = res as usize;
    let ssu = ss as usize;
    let inv_s = 1.0 / (ss * ss) as f32;
    let mut out = vec![Acc::default(); r * r];
    for ty in 0..r {
        for tx in 0..r {
            let mut acc = Acc::default();
            for sy in 0..ssu {
                for sx in 0..ssu {
                    let i = (ty * ssu + sy) * n as usize + tx * ssu + sx;
                    let t = tri_of[i];
                    if t == u32::MAX {
                        continue;
                    }
                    let tri = &m.indices[t as usize * 3..t as usize * 3 + 3];
                    let [w1, w2] = bary[i];
                    let w0 = 1.0 - w1 - w2;
                    let (i0, i1, i2) = (tri[0] as usize, tri[1] as usize, tri[2] as usize);
                    let mut nrm = (m.normals[i0] * w0 + m.normals[i1] * w1 + m.normals[i2] * w2).normalize_or_zero();
                    if nrm.dot(f) < 0.0 {
                        nrm = -nrm;
                    }
                    let uv = [
                        m.uvs[i0][0] * w0 + m.uvs[i1][0] * w1 + m.uvs[i2][0] * w2,
                        m.uvs[i0][1] * w0 + m.uvs[i1][1] * w1 + m.uvs[i2][1] * w2,
                    ];
                    let alb = blade_albedo(uv, m.blade_rand[m.tri_blade[t as usize] as usize], shape.straw);
                    let h = zbuf[i].clamp(0.0, 1.0);
                    acc.cov += inv_s;
                    acc.h += h * inv_s;
                    acc.ao += slab_ao(h) * inv_s;
                    for k in 0..3 {
                        acc.alb[k] += alb[k] * inv_s;
                        acc.n[k] += nrm[k] * inv_s;
                    }
                }
            }
            out[ty * r + tx] = acc;
        }
    }
    out
}

fn quantize(a: &Acc, hc: &mut [u8], alb: &mut [u8], nrm: &mut [u8]) {
    let q = |v: f32| (v.clamp(0.0, 1.0) * 255.0 + 0.5) as u8;
    if a.cov <= 1e-6 {
        hc.copy_from_slice(&[0, 0]);
        // (no blade on the line: the colour of a blade's root, deep in the slab, so a look-up that
        // filters into a hole -- the shader's "deep" base of the blades -- is not black)
        alb.copy_from_slice(&[44, 60, 30, 77]);
        nrm.copy_from_slice(&[128, 128, 255, 255]);
        return;
    }
    let w = 1.0 / a.cov;
    hc.copy_from_slice(&[q(a.h * w), q(a.cov)]);
    alb.copy_from_slice(&[q((a.alb[0] * w).sqrt()), q((a.alb[1] * w).sqrt()), q((a.alb[2] * w).sqrt()), q(a.ao * w)]);
    let nv = Vec3::new(a.n[0], a.n[1], a.n[2]) * w;
    let e = oct_encode(nv.normalize_or(Vec3::Y));
    nrm.copy_from_slice(&[q(e[0]), q(e[1]), q(nv.length()), 255]);
}

/// The whole atlas: AZIMUTHS x SLOPES views of RES texels, all levels.
pub fn bake(shape: &LawnShape) -> Atlas {
    bake_with(shape, RES, GUTTER, SS)
}

pub fn bake_with(shape: &LawnShape, res: u32, gut: u32, ss: u32) -> Atlas {
    let t0 = std::time::Instant::now();
    let m = tile(shape);
    let levels = level_count(res);
    let views = (AZIMUTHS * SLOPES) as usize;
    let next = std::sync::atomic::AtomicUsize::new(0);
    let threads = std::thread::available_parallelism().map(|n| n.get()).unwrap_or(4).clamp(1, 16);
    // per view, per level: the view's texel sums
    let mut per_view: Vec<Option<Vec<Vec<Acc>>>> = (0..views).map(|_| None).collect();
    std::thread::scope(|s| {
        let handles: Vec<_> = (0..threads)
            .map(|_| {
                let (m, next) = (&m, &next);
                s.spawn(move || {
                    let mut done = Vec::new();
                    loop {
                        let v = next.fetch_add(1, std::sync::atomic::Ordering::Relaxed);
                        if v >= views {
                            break;
                        }
                        let cell = [(v as u32 % AZIMUTHS) as f32, (v as u32 / AZIMUTHS) as f32];
                        let l0 = bake_view(m, shape, frame_dir(cell), res, gut, ss);
                        let mut chain = vec![l0];
                        let mut r = res as usize;
                        for _ in 1..levels {
                            let prev = chain.last().unwrap();
                            let h = r / 2;
                            let mut next_l = vec![Acc::default(); h * h];
                            for y in 0..h {
                                for x in 0..h {
                                    let mut a = Acc::default();
                                    for (dx, dy) in [(0, 0), (1, 0), (0, 1), (1, 1)] {
                                        a.add(&prev[(2 * y + dy) * r + 2 * x + dx]);
                                    }
                                    for v in [&mut a.cov, &mut a.h, &mut a.ao] {
                                        *v *= 0.25;
                                    }
                                    for k in 0..3 {
                                        a.alb[k] *= 0.25;
                                        a.n[k] *= 0.25;
                                    }
                                    next_l[y * h + x] = a;
                                }
                            }
                            chain.push(next_l);
                            r = h;
                        }
                        done.push((v, chain));
                    }
                    done
                })
            })
            .collect();
        for h in handles {
            for (v, chain) in h.join().expect("lawn bake worker") {
                per_view[v] = Some(chain);
            }
        }
    });
    let mut out = Vec::with_capacity(levels);
    for k in 0..levels {
        let vr = (res >> k) as usize;
        let (w, h) = (AZIMUTHS as usize * vr, SLOPES as usize * vr);
        let mut l = AtlasLevel { w: w as u32, h: h as u32, hc: vec![0; w * h * 2], alb: vec![0; w * h * 4], nrm: vec![0; w * h * 4] };
        for (v, chain) in per_view.iter().enumerate() {
            let texels = &chain.as_ref().expect("every view baked")[k];
            let (cx, cy) = (v % AZIMUTHS as usize, v / AZIMUTHS as usize);
            for y in 0..vr {
                for x in 0..vr {
                    let i = (cy * vr + y) * w + cx * vr + x;
                    quantize(&texels[y * vr + x], &mut l.hc[i * 2..i * 2 + 2], &mut l.alb[i * 4..i * 4 + 4],
                             &mut l.nrm[i * 4..i * 4 + 4]);
                }
            }
        }
        out.push(l);
    }
    let top = &per_view[0].as_ref().unwrap()[0];
    let inner: Vec<&Acc> = (gut as usize..(res - gut) as usize)
        .flat_map(|y| (gut as usize..(res - gut) as usize).map(move |x| (y, x)))
        .map(|(y, x)| &top[y * res as usize + x])
        .collect();
    let top_cover = inner.iter().map(|a| a.cov).sum::<f32>() / inner.len().max(1) as f32;
    let mut sum = [0.0f64; 4];
    for chain in per_view.iter().flatten() {
        for a in chain.last().unwrap() {
            for k in 0..3 {
                sum[k] += a.alb[k] as f64;
            }
            sum[3] += a.cov as f64;
        }
    }
    let w = 1.0 / sum[3].max(1e-9);
    let mean_albedo = [(sum[0] * w) as f32, (sum[1] * w) as f32, (sum[2] * w) as f32];
    Atlas { levels: out, bake_ms: t0.elapsed().as_secs_f64() * 1000.0, blades: shape.blades, top_cover, mean_albedo, from_cache: false }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn small() -> LawnShape {
        LawnShape::new(0.6, 400)
    }

    #[test]
    fn the_tile_is_blades_under_the_lawn_height() {
        for h in [0.045, 0.22, 0.6] {
            let s = LawnShape::new(h, 2000);
            let m = tile(&s);
            assert_eq!(m.indices.len() % 3, 0);
            assert_eq!(m.tri_blade.len(), m.indices.len() / 3);
            assert_eq!(m.blade_rand.len(), s.blades);
            let lo = m.positions.iter().fold(Vec3::splat(f32::MAX), |a, p| a.min(*p));
            let hi = m.positions.iter().fold(Vec3::splat(f32::MIN), |a, p| a.max(*p));
            assert!(lo.y >= -1e-4 && hi.y <= s.height + 1e-4, "{h}: {} .. {}", lo.y, hi.y);
            // blades lean over the tile's edge (the bake puts copies around it), but not far
            assert!(lo.x > -s.height && hi.x < s.tile + s.height);
            // the flattest view's rays end inside the copies the bake puts around the tile
            assert!(s.copies() as f32 * s.tile >= s.height * SLOPE_MAX);
        }
    }

    #[test]
    fn frame_dirs_span_the_slopes_and_round_trip_the_normal_encoding() {
        let steep = frame_dir([0.0, 0.0]);
        let flat = frame_dir([0.0, (SLOPES - 1) as f32]);
        assert!((steep.x / steep.y - SLOPE_MIN).abs() < 1e-4);
        assert!((flat.x / flat.y - SLOPE_MAX).abs() < 1e-2);
        for n in [Vec3::Y, Vec3::new(0.3, 0.2, -0.9), Vec3::new(-0.5, -0.7, 0.2), Vec3::new(0.0, -1.0, 0.0)] {
            let n = n.normalize();
            let d = oct_decode(oct_encode(n));
            assert!(d.dot(n) > 0.9999, "{n:?} -> {d:?}");
        }
    }

    #[test]
    fn views_wrap_their_gutters_hold_the_neighbouring_copy() {
        let s = small();
        let (res, gut, ss) = (40u32, 4u32, 2u32);
        let tile_t = (res - 2 * gut) as usize;
        for cell in [[0.0, 0.0], [3.0, 6.0], [11.0, (SLOPES - 1) as f32]] {
            let v = bake_view(&tile(&s), &s, frame_dir(cell), res, gut, ss);
            let r = res as usize;
            // texel x in the left gutter is the same line as x + tile in the tile (one copy over)
            let mut worst = 0.0f32;
            for y in gut as usize..(res - gut) as usize {
                for x in 0..gut as usize {
                    let (a, b) = (&v[y * r + x], &v[y * r + x + tile_t]);
                    worst = worst.max((a.cov - b.cov).abs()).max((a.h - b.h).abs());
                }
            }
            assert!(worst < 1e-4, "view {cell:?}: the gutter differs from the copy by {worst}");
        }
    }

    #[test]
    fn flat_views_see_more_blade_than_steep_ones_and_heights_stay_in_the_slab() {
        let s = small();
        let m = tile(&s);
        let cover = |cell: [f32; 2]| {
            let v = bake_view(&m, &s, frame_dir(cell), 32, 2, 2);
            assert!(v.iter().all(|a| a.cov >= 0.0 && a.cov <= 1.0 + 1e-5 && a.h <= a.cov + 1e-5));
            v.iter().map(|a| a.cov).sum::<f32>() / v.len() as f32
        };
        let steep = cover([0.0, 0.0]);
        let flat = cover([0.0, (SLOPES - 1) as f32]);
        assert!(steep > 0.05 && steep < 0.95, "from above {steep}");
        // a ray across the whole slab sideways meets a blade nearly always
        assert!(flat > 0.8 && flat > 2.0 * steep, "flat {flat} vs steep {steep}");
    }

    #[test]
    fn every_level_is_the_mean_of_the_one_below() {
        let s = small();
        let a = bake_with(&s, 40, 4, 2);
        assert_eq!(a.levels.len(), level_count(40));
        for k in 1..a.levels.len() {
            let (lo, hi) = (&a.levels[k - 1], &a.levels[k]);
            assert_eq!((hi.w * 2, hi.h * 2), (lo.w, lo.h));
            let mean = |l: &AtlasLevel| l.hc.chunks(2).map(|c| c[1] as f32).sum::<f32>() / (l.w * l.h) as f32;
            assert!((mean(lo) - mean(hi)).abs() < 1.5, "level {k}: coverage {} vs {}", mean(lo), mean(hi));
        }
        assert_eq!(a.levels[0].w, AZIMUTHS * 40);
        assert_eq!(a.levels[0].h, SLOPES * 40);
        assert!(a.top_cover > 0.05 && a.top_cover < 0.95);
    }

    #[test]
    fn ao_closes_towards_the_ground() {
        assert!(slab_ao(0.0) < slab_ao(0.5) && slab_ao(0.5) < slab_ao(1.0) && slab_ao(1.0) <= 0.9 + 1e-6);
    }
}

/// The cache key: everything the atlas depends on.
fn cache_key(shape: &LawnShape, res: u32, gut: u32, ss: u32) -> u64 {
    let mut h: u64 = 0xcbf2_9ce4_8422_2325;
    let mut eat = |v: u64| {
        h ^= v;
        h = h.wrapping_mul(0x0100_0000_01b3);
    };
    eat(3); // format / bake version
    for v in [shape.height, shape.tile, shape.wild, shape.patch_low, shape.straw, SLOPE_MIN, SLOPE_MAX] {
        eat(v.to_bits() as u64);
    }
    for v in [shape.blades as u64, shape.segments as u64, res as u64, gut as u64, ss as u64, AZIMUTHS as u64, SLOPES as u64] {
        eat(v);
    }
    h
}

fn cache_dir() -> Option<std::path::PathBuf> {
    if let Ok(d) = std::env::var("WGR_LAWN_CACHE_DIR") {
        return Some(std::path::PathBuf::from(d));
    }
    std::env::var("LOCALAPPDATA").ok().map(|d| std::path::Path::new(&d).join("OpenPoseidon").join("lawn-cache"))
}

fn write_cache(path: &std::path::Path, a: &Atlas) -> std::io::Result<()> {
    use std::io::Write;
    let mut raw: Vec<u8> = Vec::new();
    raw.extend_from_slice(&(a.levels.len() as u32).to_le_bytes());
    raw.extend_from_slice(&a.top_cover.to_le_bytes());
    for v in a.mean_albedo {
        raw.extend_from_slice(&v.to_le_bytes());
    }
    for l in &a.levels {
        raw.extend_from_slice(&l.w.to_le_bytes());
        raw.extend_from_slice(&l.h.to_le_bytes());
        raw.extend_from_slice(&l.hc);
        raw.extend_from_slice(&l.alb);
        raw.extend_from_slice(&l.nrm);
    }
    std::fs::create_dir_all(path.parent().unwrap())?;
    let tmp = path.with_extension("tmp");
    let mut z = flate2::write::ZlibEncoder::new(std::fs::File::create(&tmp)?, flate2::Compression::fast());
    z.write_all(&raw)?;
    z.finish()?;
    std::fs::rename(&tmp, path)
}

fn read_cache(path: &std::path::Path, blades: usize) -> Option<Atlas> {
    use std::io::Read;
    let mut raw = Vec::new();
    flate2::read::ZlibDecoder::new(std::fs::File::open(path).ok()?).read_to_end(&mut raw).ok()?;
    let mut at = 0usize;
    let word = |raw: &[u8], at: &mut usize| -> Option<u32> {
        let v = u32::from_le_bytes(raw.get(*at..*at + 4)?.try_into().ok()?);
        *at += 4;
        Some(v)
    };
    let take = |raw: &[u8], at: &mut usize, len: usize| -> Option<Vec<u8>> {
        let v = raw.get(*at..*at + len)?.to_vec();
        *at += len;
        Some(v)
    };
    let n = word(&raw, &mut at)? as usize;
    let top_cover = f32::from_bits(word(&raw, &mut at)?);
    let mean_albedo = [
        f32::from_bits(word(&raw, &mut at)?),
        f32::from_bits(word(&raw, &mut at)?),
        f32::from_bits(word(&raw, &mut at)?),
    ];
    let mut levels = Vec::with_capacity(n);
    for _ in 0..n {
        let (w, h) = (word(&raw, &mut at)?, word(&raw, &mut at)?);
        let px = (w * h) as usize;
        let hc = take(&raw, &mut at, px * 2)?;
        let alb = take(&raw, &mut at, px * 4)?;
        let nrm = take(&raw, &mut at, px * 4)?;
        levels.push(AtlasLevel { w, h, hc, alb, nrm });
    }
    (at == raw.len() && n > 0).then_some(Atlas { levels, bake_ms: 0.0, blades, top_cover, mean_albedo, from_cache: true })
}

/// `bake`, through a disk cache (WGR_LAWN_CACHE_DIR, else %LOCALAPPDATA%/OpenPoseidon/lawn-cache) keyed on
/// everything the atlas depends on: the bake is seconds of every core, once per shape.
pub fn bake_cached(shape: &LawnShape) -> Atlas {
    let t0 = std::time::Instant::now();
    let path = cache_dir().map(|d| d.join(format!("lawn-{:016x}.z", cache_key(shape, RES, GUTTER, SS))));
    if let Some(mut a) = path.as_deref().and_then(|p| read_cache(p, shape.blades)) {
        a.bake_ms = t0.elapsed().as_secs_f64() * 1000.0;
        return a;
    }
    let a = bake(shape);
    if let Some(p) = path {
        let _ = write_cache(&p, &a);
    }
    a
}

#[cfg(test)]
mod cache_tests {
    use super::*;

    #[test]
    fn the_cache_round_trips_and_its_key_follows_the_shape() {
        let s = LawnShape::new(0.6, 300);
        let a = bake_with(&s, 40, 4, 1);
        let dir = std::env::temp_dir().join(format!("wgr-lawn-cache-test-{}", std::process::id()));
        let p = dir.join("t.z");
        write_cache(&p, &a).unwrap();
        let b = read_cache(&p, s.blades).expect("cache reads back");
        assert_eq!(a.levels.len(), b.levels.len());
        for (x, y) in a.levels.iter().zip(&b.levels) {
            assert!(x.hc == y.hc && x.alb == y.alb && x.nrm == y.nrm && x.w == y.w);
        }
        assert_eq!(a.mean_albedo, b.mean_albedo);
        let _ = std::fs::remove_dir_all(&dir);
        let mut t = s;
        t.straw = 0.5;
        assert_ne!(cache_key(&s, 40, 4, 1), cache_key(&t, 40, 4, 1));
    }
}
