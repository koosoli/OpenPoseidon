//! BRANCH-WIND for OpenPoseidon (`WGR_BRANCH_WIND`): every vertex of a game level carries, in the P3D's
//! second UV set, the wind chain of the branch it hangs on, so the engine can swing each branch on its own
//! phase and stiffness about its joint, as Grove's own preview does (`hierarchy_wind.wgsl`), without a
//! branch table on the GPU.
//!
//! Per vertex, up to three links of its chain from the trunk out (the trunk itself bends in the engine):
//! slot 1 = the depth-1 limb, slot 2 = the depth-2 branch, slot 3 = the depth-3 twig. Each link holds the
//! LEVER from its own pivot (first stem point) to the point where the vertex's chain leaves it: the child's
//! attachment for an ancestor link, the vertex's nearest stem point for its own link (for a leaf piece, its
//! stalk's: the leaf rides rigidly on its twig and LEAF-FLUTTER moves it on top). The engine moves a vertex by
//! the sum over its links of angle(t) x lever, perpendicular to the lever; because a child's base carries its
//! parent's lever at the attachment, wood and leaves stay joined at every joint (no table needed).
//! Links deeper than 3 ride rigidly on their depth-3 ancestor.
//!
//! Encoding (bit-exact, both floats are normal numbers, never NaN, inf or denormal):
//!   x: 31 payload bits = slot 1 (22) | twig lever (6) << 22 | twig seed (3) << 28,
//!      float bits = (p >> 30) << 31 | ((p >> 23 & 127) + 32) << 23 | (p & 0x7FFFFF)
//!   y: 29 payload bits = slot 2 (22) | tip (3) << 22 | leaf (1) << 25 | key (3) << 26,
//!      float bits = 1 << 31 | ((p >> 23 & 63) + 131) << 23 | (p & 0x7FFFFF)   (so y <= -16: the band)
//!   a full slot (22 bits) = azimuth (5) | elevation (3) << 5 | lever (7) << 8 | seed (4) << 15 | stiffness (3) << 19
//!   lever (7 bits) = round(sqrt(min(l, 16 m) / 16 m) * 127); twig lever (6 bits): sqrt over 4 m, 63 steps
//!   azimuth = atan2(z, x) in 32 steps, elevation = asin(y) in 8 bins, of the lever's direction (model space)
//!   stiffness 0..7 = (1 - flexibility) / 0.8, flexibility = clamp(stem length / (base radius * 35), 0.2, 1)
//!   tip 0..7 = the LEAF-FLUTTER tip weight of a near-level leaf piece (0 at the stalk); leaf = 1 on those
//! The band replaces LEAF-FLUTTER's [-11, -9] on the near level; the engine reads the flutter tip from either.
#[allow(unused_imports)]
use crate::detmath::DetMath as _;
use crate::tree::{Branch, Part};
use crate::mq::Vec3;

pub const LEVER_MAX: f32 = 16.0;
pub const TWIG_LEVER_MAX: f32 = 4.0;

struct Info {
    depth: usize,
    parent: Option<usize>,
    pts: Vec<Vec3>,
    /// the point on the parent's stem this branch grows from
    attach: Vec3,
    seed: u32,
    stiff: u32,
}

pub struct Table {
    info: Vec<Info>,
}

fn closest_on(pts: &[Vec3], x: Vec3) -> Vec3 {
    if pts.len() < 2 {
        return pts.first().copied().unwrap_or(Vec3::ZERO);
    }
    let (mut best, mut bd) = (pts[0], f32::MAX);
    for w in pts.windows(2) {
        let (a, ab) = (w[0], w[1] - w[0]);
        let l2 = ab.length_squared();
        let t = if l2 > 1e-12 { ((x - a).dot(ab) / l2).clamp(0., 1.) } else { 0. };
        let p = a + ab * t;
        let d = p.distance_squared(x);
        if d < bd {
            bd = d;
            best = p;
        }
    }
    best
}

fn mix(mut h: u32) -> u32 {
    h ^= h >> 16;
    h = h.wrapping_mul(0x7feb_352d);
    h ^= h >> 15;
    h = h.wrapping_mul(0x846c_a68b);
    h ^ (h >> 16)
}

impl Table {
    pub fn new(branches: &[Branch]) -> Self {
        let n = branches.len();
        let mut depth = vec![usize::MAX; n];
        for i in 0..n {
            // walk up to a known depth (parents are not guaranteed to come first)
            let mut chain = vec![i];
            while let Some(p) = branches[*chain.last().unwrap()].parent {
                if depth[p] != usize::MAX || chain.len() > n {
                    break;
                }
                chain.push(p);
            }
            for &b in chain.iter().rev() {
                depth[b] = match branches[b].parent {
                    Some(p) if depth[p] != usize::MAX => depth[p] + 1,
                    _ => 0,
                };
            }
        }
        let info = branches
            .iter()
            .enumerate()
            .map(|(i, b)| {
                let pts: Vec<Vec3> = b.points.iter().map(|p| Vec3::from_array(*p)).collect();
                let pivot = pts.first().copied().unwrap_or(Vec3::ZERO);
                let tip = pts.last().copied().unwrap_or(pivot);
                let radius = b.radii.first().copied().unwrap_or(0.01).max(1e-4);
                let flex = (pivot.distance(tip) / (radius * 35.).max(0.1)).clamp(0.2, 1.0);
                let attach = b.parent.map_or(pivot, |p| {
                    let pp: Vec<Vec3> = branches[p].points.iter().map(|q| Vec3::from_array(*q)).collect();
                    closest_on(&pp, pivot)
                });
                Info {
                    depth: depth[i],
                    parent: b.parent,
                    pts,
                    attach,
                    seed: mix(i as u32 ^ 0x9e37_79b9),
                    stiff: (((1. - flex) / 0.8) * 7.).round().clamp(0., 7.) as u32,
                }
            })
            .collect();
        Table { info }
    }

    /// The links from the trunk out (depth 1, 2, ...), ending with `b` itself.
    fn chain(&self, b: usize) -> Vec<usize> {
        let mut c = Vec::new();
        let mut at = Some(b);
        while let Some(i) = at {
            if i >= self.info.len() || self.info[i].depth == 0 || c.len() > 64 {
                break;
            }
            c.push(i);
            at = self.info[i].parent;
        }
        c.reverse();
        c
    }

    /// The encoded uv1 of a vertex on branch `b` whose anchor (itself, or its leaf's stalk) is at `q`.
    /// `tip`: the LEAF-FLUTTER tip weight of a near-level leaf piece; `key`: that piece's key (3 bits used).
    pub fn encode(&self, b: usize, q: Vec3, tip: Option<f32>, key: u32) -> [f32; 2] {
        let chain = self.chain(b);
        let k = chain.len();
        let lever = |i: usize| -> Vec3 {
            let c = &self.info[chain[i]];
            let p = if i + 1 < k { self.info[chain[i + 1]].attach } else { closest_on(&c.pts, q) };
            p - c.pts.first().copied().unwrap_or(Vec3::ZERO)
        };
        let full = |i: usize| -> u32 {
            if i >= k {
                return 0;
            }
            let c = &self.info[chain[i]];
            let d = lever(i);
            let l = d.length();
            let dir = if l > 1e-4 { d / l } else { Vec3::Y };
            let az = (((dir.z.d_atan2(dir.x) + std::f32::consts::PI) / std::f32::consts::TAU * 32.).round() as u32) & 31;
            let el = (((dir.y.clamp(-1., 1.).d_asin() + std::f32::consts::FRAC_PI_2) / std::f32::consts::PI * 8.) as u32).min(7);
            let lq = ((l.min(LEVER_MAX) / LEVER_MAX).sqrt() * 127.).round() as u32;
            az | el << 5 | lq << 8 | (c.seed & 15) << 15 | c.stiff << 19
        };
        let (tl, ts) = if k > 2 {
            let l = lever(2).length();
            (((l.min(TWIG_LEVER_MAX) / TWIG_LEVER_MAX).sqrt() * 63.).round() as u32, self.info[chain[2]].seed & 7)
        } else {
            (0, 0)
        };
        let px = full(0) | tl << 22 | ts << 28;
        let tq = tip.map_or(0, |t| (t.clamp(0., 1.) * 7.).round() as u32);
        let py = full(1) | tq << 22 | u32::from(tip.is_some()) << 25 | (key & 7) << 26;
        [encode_x(px), encode_y(py)]
    }

    /// uv1 for a level's wood (per vertex) and foliage. `pieces`: the foliage is real leaf pieces (the near
    /// level), each riding on its stalk with its LEAF-FLUTTER tip; otherwise (twig cards) per vertex.
    pub fn level_uv1(&self, wood: &Part, leaves: &Part, pieces: bool) -> (Vec<[f32; 2]>, Vec<[f32; 2]>) {
        let w = wood.v.iter().map(|v| self.encode(v.branch as usize, v.p, None, 0)).collect();
        let l = if pieces {
            let anchor = piece_anchors(leaves);
            let (v0, v1) = crate::gamelod::OPAQUE;
            leaves
                .v
                .iter()
                .enumerate()
                .map(|(i, v)| {
                    let a = &leaves.v[anchor[i]];
                    let qz = |x: f32| (x * 1000.).round() as i32 as u32;
                    let key = mix(qz(a.p.x) ^ qz(a.p.y).wrapping_mul(0x85eb_ca6b) ^ qz(a.p.z).wrapping_mul(0xc2b2_ae35));
                    let tip = ((v.uv.y - v0) / (v1 - v0)).clamp(0., 1.);
                    self.encode(v.branch as usize, a.p, Some(tip), key)
                })
                .collect()
        } else {
            leaves.v.iter().map(|v| self.encode(v.branch as usize, v.p, None, 0)).collect()
        };
        (w, l)
    }
}

/// Per foliage vertex, the vertex of its connected piece with the lowest v (the stalk), as LEAF-FLUTTER keys it.
pub fn piece_anchors(leaves: &Part) -> Vec<usize> {
    let n = leaves.v.len();
    let mut parent: Vec<usize> = (0..n).collect();
    fn root(parent: &mut [usize], mut i: usize) -> usize {
        while parent[i] != i {
            parent[i] = parent[parent[i]];
            i = parent[i];
        }
        i
    }
    for t in leaves.i.chunks_exact(3) {
        let a = root(&mut parent, t[0] as usize);
        for &j in &t[1..] {
            let b = root(&mut parent, j as usize);
            if a != b {
                parent[b] = a;
            }
        }
    }
    let mut anchor = vec![usize::MAX; n];
    for i in 0..n {
        let r = root(&mut parent, i);
        if anchor[r] == usize::MAX || leaves.v[i].uv.y < leaves.v[anchor[r]].uv.y {
            anchor[r] = i;
        }
    }
    (0..n).map(|i| anchor[root(&mut parent, i)]).collect()
}

pub fn encode_x(p: u32) -> f32 {
    f32::from_bits((p >> 30 & 1) << 31 | ((p >> 23 & 127) + 32) << 23 | (p & 0x7F_FFFF))
}
pub fn encode_y(p: u32) -> f32 {
    f32::from_bits(1 << 31 | ((p >> 23 & 63) + 131) << 23 | (p & 0x7F_FFFF))
}
pub fn decode_x(x: f32) -> u32 {
    let b = x.to_bits();
    (b >> 31) << 30 | ((b >> 23 & 255) - 32) << 23 | (b & 0x7F_FFFF)
}
pub fn decode_y(y: f32) -> u32 {
    let b = y.to_bits();
    ((b >> 23 & 255) - 131) << 23 | (b & 0x7F_FFFF)
}

/// `GROVE_BRANCH_WIND=0` writes the game levels without it (LEAF-FLUTTER's own band on the near level, as before).
pub fn enabled() -> bool {
    std::env::var("GROVE_BRANCH_WIND").as_deref() != Ok("0")
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn floats_round_trip_and_stay_normal() {
        for p in [0u32, 1, 0x7F_FFFF, 0x80_0000, 0x3FFF_FFFF, 0x7FFF_FFFF, 0x1234_5678] {
            let x = encode_x(p);
            assert!(x.is_normal(), "{p:x}");
            assert_eq!(decode_x(x), p & 0x7FFF_FFFF);
        }
        for p in [0u32, 1, 0x7F_FFFF, 0x1FFF_FFFF, 0x0ABC_DEF0] {
            let y = encode_y(p);
            assert!(y.is_normal() && y <= -16.0, "{p:x} {y}");
            assert_eq!(decode_y(y), p & 0x1FFF_FFFF);
        }
    }

    fn branch(parent: Option<usize>, a: [f32; 3], b: [f32; 3], r: f32) -> Branch {
        Branch { parent, points: vec![a, b], radii: vec![r, r * 0.5] }
    }

    #[test]
    fn a_child_base_carries_its_parents_lever() {
        // trunk, a limb from (0,5,0) along +x, a branch from (2,5,0) along +z, a twig from (2,5,1) up
        let t = Table::new(&[
            branch(None, [0., 0., 0.], [0., 10., 0.], 0.3),
            branch(Some(0), [0., 5., 0.], [4., 5., 0.], 0.1),
            branch(Some(1), [2., 5., 0.], [2., 5., 2.], 0.03),
            branch(Some(2), [2., 5., 1.], [2., 6., 1.], 0.01),
        ]);
        // a vertex on the limb at x = 2 and the branch's base: the same limb lever (slot 1)
        let on_limb = t.encode(1, Vec3::new(2., 5., 0.), None, 0);
        let branch_base = t.encode(2, Vec3::new(2., 5., 0.), None, 0);
        assert_eq!(decode_x(on_limb[0]) & 0x3F_FFFF, decode_x(branch_base[0]) & 0x3F_FFFF);
        // the branch base's own lever (slot 2) is 0
        assert_eq!(decode_y(branch_base[1]) >> 8 & 127, 0);
        // a twig vertex: three links, the twig lever in x
        let twig = t.encode(3, Vec3::new(2., 6., 1.), None, 0);
        let px = decode_x(twig[0]);
        assert_eq!(px >> 22 & 63, ((1f32 / 4.).sqrt() * 63.).round() as u32);
        assert_eq!(decode_y(twig[1]) >> 8 & 127, ((1f32 / 16.).sqrt() * 127.).round() as u32);
        // the trunk carries no link
        assert_eq!(decode_x(t.encode(0, Vec3::new(0., 3., 0.), None, 0)[0]), 0);
    }
}
