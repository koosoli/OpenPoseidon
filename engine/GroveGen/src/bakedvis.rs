//! GROVE-BAKED-VIS (design notes section 11): every foliage card or spray plate of the
//! mid, far and very far levels gets its crown self-visibility baked from the tree's own leaves, so OpenPoseidon can
//! draw a dark crown core and a lit rim without the analytic crown terms (WGR_GROVE_TWIG_CROWN_SUN / _SHELL /
//! WGR_GROVE_CROWN_DEPTH).
//!
//! How. The near level's real leaves (and its wood) are binned into a leaf-area density grid (0.4 m cells, blurred
//! once). From a few points on each card, rays in 96 directions march through that grid; the light left along a
//! ray is exp(-k x optical depth) (Beer-Lambert, leaves of random orientation project half their area: G = 0.5;
//! closed wood a quarter). Over the upper half of the sphere the visibility is fitted as
//!
//!   V(L) = a + b_up L.y + b_out (L . r)
//!
//! with r the horizontal unit vector from the crown's axis to the card: no other term survives the yaw a forest
//! block turns each tree by, and these two carry the top-lit / side-lit structure. AO is the cosine-weighted mean
//! visibility of the sky hemisphere.
//!
//! Where it goes. No spare vertex channel survives the game path (uv1 is the branch-wind chain, the tangent
//! slots are filled only from a tangent sidecar the forest block does not keep), so the four numbers ride in the
//! INTEGER part of the card's texture UV: u += 2 (code_u + 1) + 1, v += 2 (code_v + 1) + 1, code = two 4-bit
//! fields. The offset is an integer, so any pass that samples the encoded UV with a repeating sampler reads the
//! same texel; vs_gpu, the velocity and the cascade vertex shaders strip it (u >= 2.5 on a Grove twig section).
//! code_u = AO x 15 << 4 | a x 15, code_v = (b_up + 1) x 7.5 << 4 | (b_out + 1) x 7.5. The atlas UVs are in
//! [0, 1], the encoded ones below 515, where an f32 keeps 2^-14 (an eighth of a 2048 atlas texel).
//!
//! Off by default (`--baked-vis`): without it nothing here runs and the export is byte-identical.

use crate::detmath::DetMath as _;
use crate::gamelod::Ladder;
use crate::mq::Vec3;
use crate::tree::Part;
use serde_json::{json, Value};

const CELL: f32 = 0.4;
const DIRS: usize = 96;
/// Rays start this far from the sample point: the card's own spray is drawn by its own texture.
const START: f32 = 0.35;

fn env_f32(key: &str, default: f32) -> f32 {
    std::env::var(key).ok().and_then(|v| v.trim().parse::<f32>().ok()).filter(|v| v.is_finite()).unwrap_or(default)
}

struct Grid {
    min: Vec3,
    n: [usize; 3],
    d: Vec<f32>,
}

impl Grid {
    fn new(near: &[&Part], wood: &[&Part]) -> Option<Grid> {
        let mut lo = Vec3::splat(f32::MAX);
        let mut hi = Vec3::splat(f32::MIN);
        for p in near.iter().chain(wood) {
            for v in &p.v {
                lo = lo.min(v.p);
                hi = hi.max(v.p);
            }
        }
        if !(lo.x < hi.x) {
            return None;
        }
        let min = lo - Vec3::splat(2.0 * CELL);
        let ext = hi - lo + Vec3::splat(4.0 * CELL);
        let n = [
            ((ext.x / CELL).ceil() as usize).clamp(1, 512),
            ((ext.y / CELL).ceil() as usize).clamp(1, 512),
            ((ext.z / CELL).ceil() as usize).clamp(1, 512),
        ];
        let mut g = Grid { min, n, d: vec![0.0; n[0] * n[1] * n[2]] };
        let vol = CELL * CELL * CELL;
        // projected area per unit volume: leaves G = 0.5 of one side, closed wood S / 4
        for (parts, w) in [(near, 0.5f32), (wood, 0.25f32)] {
            for p in parts.iter() {
                for t in p.i.chunks_exact(3) {
                    let [a, b, c] = [p.v[t[0] as usize].p, p.v[t[1] as usize].p, p.v[t[2] as usize].p];
                    let area = 0.5 * (b - a).cross(c - a).length();
                    if let Some(k) = g.cell((a + b + c) / 3.0) {
                        g.d[k] += w * area / vol;
                    }
                }
            }
        }
        g.blur();
        Some(g)
    }
    fn cell(&self, p: Vec3) -> Option<usize> {
        let q = (p - self.min) / CELL;
        if q.x < 0.0 || q.y < 0.0 || q.z < 0.0 {
            return None;
        }
        let (x, y, z) = (q.x as usize, q.y as usize, q.z as usize);
        (x < self.n[0] && y < self.n[1] && z < self.n[2]).then(|| (z * self.n[1] + y) * self.n[0] + x)
    }
    /// One separable [1 2 1] / 4 pass per axis: leaves are not where their triangle's centroid lands.
    fn blur(&mut self) {
        let [nx, ny, nz] = self.n;
        let stride = [1, nx, nx * ny];
        let len = [nx, ny, nz];
        for axis in 0..3 {
            let src = self.d.clone();
            for z in 0..nz {
                for y in 0..ny {
                    for x in 0..nx {
                        let i = (z * ny + y) * nx + x;
                        let c = [x, y, z][axis];
                        let s = stride[axis];
                        let l = if c > 0 { src[i - s] } else { 0.0 };
                        let r = if c + 1 < len[axis] { src[i + s] } else { 0.0 };
                        self.d[i] = 0.25 * l + 0.5 * src[i] + 0.25 * r;
                    }
                }
            }
        }
    }
    /// Optical depth from `p` along `dir` (unit) until the ray leaves the grid.
    fn depth(&self, p: Vec3, dir: Vec3) -> f32 {
        let step = 0.5 * CELL;
        let mut t = START;
        let mut tau = 0.0;
        let max_t = ((self.n[0] + self.n[1] + self.n[2]) as f32) * CELL;
        while t < max_t {
            let q = p + dir * t;
            match self.cell(q) {
                Some(k) => tau += self.d[k] * step,
                None => {
                    let r = (q - self.min) / CELL;
                    if r.x < 0.0 || r.y < 0.0 || r.z < 0.0 || r.x >= self.n[0] as f32 || r.y >= self.n[1] as f32 ||
                        r.z >= self.n[2] as f32
                    {
                        break;
                    }
                }
            }
            t += step;
        }
        tau
    }
}

/// Fibonacci sphere, deterministic.
fn directions() -> Vec<Vec3> {
    let golden = std::f32::consts::PI * (3.0 - 5.0f32.sqrt());
    (0..DIRS)
        .map(|i| {
            let y = 1.0 - 2.0 * (i as f32 + 0.5) / DIRS as f32;
            let r = (1.0 - y * y).max(0.0).sqrt();
            let (s, c) = (golden * i as f32).d_sin_cos();
            Vec3::new(r * c, y, r * s)
        })
        .collect()
}

/// Least squares a + bu y + bo o over the rows (y, o, v); solved by Cramer on the 3 x 3 normal equations.
fn fit(rows: &[(f32, f32, f32)]) -> (f32, f32, f32) {
    let mut m = [[0.0f64; 3]; 3];
    let mut r = [0.0f64; 3];
    for &(y, o, v) in rows {
        let b = [1.0, y as f64, o as f64];
        for i in 0..3 {
            for j in 0..3 {
                m[i][j] += b[i] * b[j];
            }
            r[i] += b[i] * v as f64;
        }
    }
    let det = |m: &[[f64; 3]; 3]| {
        m[0][0] * (m[1][1] * m[2][2] - m[1][2] * m[2][1]) - m[0][1] * (m[1][0] * m[2][2] - m[1][2] * m[2][0]) +
            m[0][2] * (m[1][0] * m[2][1] - m[1][1] * m[2][0])
    };
    let d = det(&m);
    if d.abs() < 1e-9 {
        let mean = rows.iter().map(|x| x.2 as f64).sum::<f64>() / rows.len().max(1) as f64;
        return (mean as f32, 0.0, 0.0);
    }
    let mut out = [0.0f32; 3];
    for (k, o) in out.iter_mut().enumerate() {
        let mut mk = m;
        for i in 0..3 {
            mk[i][k] = r[i];
        }
        *o = (det(&mk) / d) as f32;
    }
    (out[0], out[1], out[2])
}

/// Connected components of a part's triangles (shared vertex indices): one per card or plate.
fn components(p: &Part) -> Vec<Vec<u32>> {
    let mut parent: Vec<u32> = (0..p.v.len() as u32).collect();
    fn find(parent: &mut [u32], mut x: u32) -> u32 {
        while parent[x as usize] != x {
            parent[x as usize] = parent[parent[x as usize] as usize];
            x = parent[x as usize];
        }
        x
    }
    for t in p.i.chunks_exact(3) {
        let a = find(&mut parent, t[0]);
        for &o in &t[1..] {
            let b = find(&mut parent, o);
            if a != b {
                parent[b as usize] = a;
            }
        }
    }
    let mut groups: std::collections::BTreeMap<u32, Vec<u32>> = Default::default();
    let mut used = vec![false; p.v.len()];
    for &i in &p.i {
        used[i as usize] = true;
    }
    for i in 0..p.v.len() as u32 {
        if used[i as usize] {
            let r = find(&mut parent, i);
            groups.entry(r).or_default().push(i);
        }
    }
    groups.into_values().collect()
}

fn enc(code: u32) -> f32 {
    2.0 * (code + 1) as f32 + 1.0
}

/// Bakes and encodes levels 1.. of `ladder`; returns a report (per level: cards, mean / p10 / p90 of AO and of the
/// overhead sun V(up)).
pub fn bake(ladder: &mut Ladder, k: f32) -> Value {
    let k = env_f32("GROVE_BAKED_VIS_K", k).max(0.0);
    let Some(near) = ladder.levels.first() else { return json!(null) };
    let Some(grid) = Grid::new(&[&near.leaves], &[&near.bark]) else { return json!(null) };
    let dirs = directions();
    let mut report = Vec::new();
    for level in ladder.levels.iter_mut().skip(1) {
        let leaves = &mut level.leaves;
        if leaves.v.is_empty() {
            continue;
        }
        let (mut ax, mut az) = (0.0f64, 0.0f64);
        for v in &leaves.v {
            ax += v.p.x as f64;
            az += v.p.z as f64;
        }
        let axis = Vec3::new((ax / leaves.v.len() as f64) as f32, 0.0, (az / leaves.v.len() as f64) as f32);
        let mut aos = Vec::new();
        let mut tops = Vec::new();
        for comp in components(leaves) {
            let c = comp.iter().map(|&i| leaves.v[i as usize].p).fold(Vec3::ZERO, |s, p| s + p) / comp.len() as f32;
            let rh = Vec3::new(c.x - axis.x, 0.0, c.z - axis.z);
            let rl = rh.length();
            let r = if rl > 1e-3 { rh / rl } else { Vec3::X };
            // the centre and four corners half way in
            let mut pts = vec![c];
            let step = (comp.len() / 4).max(1);
            for &i in comp.iter().step_by(step).take(4) {
                pts.push(c.lerp(leaves.v[i as usize].p, 0.5));
            }
            let vis: Vec<f32> = dirs
                .iter()
                .map(|&d| pts.iter().map(|&p| (-k * grid.depth(p, d)).d_exp()).sum::<f32>() / pts.len() as f32)
                .collect();
            let rows: Vec<(f32, f32, f32)> = dirs
                .iter()
                .zip(&vis)
                .filter(|(d, _)| d.y > -0.2)
                .map(|(d, &v)| (d.y, d.x * r.x + d.z * r.z, v))
                .collect();
            let (a, bu, bo) = fit(&rows);
            let (mut sw, mut sv) = (0.0f32, 0.0f32);
            for (d, &v) in dirs.iter().zip(&vis) {
                if d.y > 0.0 {
                    sw += d.y;
                    sv += d.y * v;
                }
            }
            let ao = if sw > 0.0 { sv / sw } else { 1.0 };
            let q15 = |x: f32| (x.clamp(0.0, 1.0) * 15.0).round() as u32;
            let qs = |x: f32| ((x.clamp(-1.0, 1.0) + 1.0) * 7.5).round() as u32;
            let code_u = q15(ao) << 4 | q15(a);
            let code_v = qs(bu) << 4 | qs(bo);
            for &i in &comp {
                let v = &mut leaves.v[i as usize];
                v.uv.x += enc(code_u);
                v.uv.y += enc(code_v);
            }
            aos.push(ao);
            tops.push((a + bu).clamp(0.0, 1.0));
        }
        let stat = |x: &mut Vec<f32>| {
            x.sort_by(|a, b| a.total_cmp(b));
            let at = |q: f32| x.get(((x.len() as f32 - 1.0) * q).round() as usize).copied().unwrap_or(0.0);
            json!({"mean": x.iter().sum::<f32>() / x.len().max(1) as f32, "p10": at(0.1), "p90": at(0.9)})
        };
        report.push(json!({"level": level.rung.name, "cards": aos.len(), "ao": stat(&mut aos), "sunTop": stat(&mut tops)}));
    }
    json!({"k": k, "cell": CELL, "dirs": DIRS, "grid": grid.n, "levels": report})
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn the_uv_code_round_trips_and_keeps_the_texel() {
        for code in [0u32, 1, 17, 128, 255] {
            for uv in [0.0f32, 0.25, 0.5, 0.999, 1.0] {
                let e = uv + enc(code);
                // the decode vs_gpu does
                let c = ((e - 0.5) * 0.5).floor();
                assert_eq!(c as u32, code + 1);
                let back = e - 2.0 * c - 1.0;
                assert!((back - uv).abs() < 1.0 / 8192.0, "{code} {uv} {back}");
                assert_eq!(e.fract() == uv.fract() || (uv == 1.0 && e.fract() == 0.0) || (e.fract() - uv).abs() < 1e-4, true);
            }
        }
    }

    #[test]
    fn the_fit_recovers_a_linear_field() {
        let rows: Vec<_> = directions()
            .iter()
            .filter(|d| d.y > -0.2)
            .map(|d| (d.y, d.x, 0.4 + 0.3 * d.y - 0.2 * d.x))
            .collect();
        let (a, bu, bo) = fit(&rows);
        assert!((a - 0.4).abs() < 1e-4 && (bu - 0.3).abs() < 1e-4 && (bo + 0.2).abs() < 1e-4);
    }
}
