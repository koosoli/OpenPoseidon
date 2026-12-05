// CLOUD-WORLEY (default ON since 2026-12-05, WGR_CLOUD_WORLEY=0 = off): a Perlin-Worley cloud shape and a "bubble" detail volume, baked
// on the CPU, with a full mip chain, in the two spare channels (B, A) of the sky's 128^3 cloud noise volume.
//
// Ported from cloud-surfing (https://github.com/Aureliengmz/cloud-surfing, index.html lines ~1190-1316: hash33,
// gnoise, worley, pfbm, wfbm, FS_SHAPE, FS_DET and the nrm / dnrm remaps of FS_STATS), a GLSL original rewritten
// here as Rust; the maths, constants and octave tables are theirs.
//
// MIT License
//
// Copyright (c) 2026 Lumaris
//
// Permission is hereby granted, free of charge, to any person obtaining a copy
// of this software and associated documentation files (the "Software"), to deal
// in the Software without restriction, including without limitation the rights
// to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
// copies of the Software, and to permit persons to whom the Software is
// furnished to do so, subject to the following conditions:
//
// The above copyright notice and this permission notice shall be included in all
// copies or substantial portions of the Software.
//
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
// IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
// FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
// AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
// LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
// OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
// SOFTWARE.
//
// Channel plan (the volume is shared with the weather map, the domain warp and the cirrus, which read R and G and
// must keep their statistics, so the new fields go in B and A):
//   R, G  unchanged: value-noise fBm (generate_cloud_noise's shape / detail), weather, warp, cirrus
//   B     the cumulus SHAPE: their Perlin-Worley (remap of Perlin fBm into Worley fBm) after their `nrm` remap
//         (Schneider: max((remap(R, dot(gba, w) - 1, 1, 0, 1) - .64) * 3.3, 0)), clamped to [0,1]
//   A     the cumulus DETAIL: three octaves of jittered "bubbles", weighted as their `dnrm` does, then sat(2 x) (their
//         `dnrm` offset -.5 would leave almost no erosion in this sky's formula)
// The remaps are applied at bake time (the volume has no room for the Worley g/b/a channels `nrm` needs).

const K0: u32 = 1_597_334_673;
const K1: u32 = 3_812_015_801;
const K2: u32 = 2_798_796_415;

/// Their hash33: three components in [-1, 1] from an integer lattice point.
fn hash33(x: i32, y: i32, z: i32) -> [f32; 3] {
    let q = [(x as u32).wrapping_mul(K0), (y as u32).wrapping_mul(K1), (z as u32).wrapping_mul(K2)];
    let s = q[0] ^ q[1] ^ q[2];
    let r = [s.wrapping_mul(K0), s.wrapping_mul(K1), s.wrapping_mul(K2)];
    let k = 1.0 / u32::MAX as f32;
    [-1.0 + 2.0 * r[0] as f32 * k, -1.0 + 2.0 * r[1] as f32 * k, -1.0 + 2.0 * r[2] as f32 * k]
}

fn dot3(a: [f32; 3], b: [f32; 3]) -> f32 {
    a[0] * b[0] + a[1] * b[1] + a[2] * b[2]
}

fn sat(x: f32) -> f32 {
    x.clamp(0.0, 1.0)
}

fn remap(v: f32, a: f32, b: f32, c: f32, d: f32) -> f32 {
    c + (v - a) / (b - a) * (d - c)
}

/// Periodic hash: the lattice point wrapped by period `f`, then offset by `sd` (their `mod(p + o, f) + sd`).
fn hash_wrapped(x: i32, y: i32, z: i32, f: i32, sd: i32) -> [f32; 3] {
    hash33(x.rem_euclid(f) + sd, y.rem_euclid(f) + sd, z.rem_euclid(f) + sd)
}

/// Their gnoise: periodic 3D gradient noise with period `f` cells.
fn gnoise(x: [f32; 3], f: i32) -> f32 {
    let p = [x[0].floor(), x[1].floor(), x[2].floor()];
    let w = [x[0] - p[0], x[1] - p[1], x[2] - p[2]];
    let u = [0, 1, 2].map(|i| w[i] * w[i] * w[i] * (w[i] * (w[i] * 6.0 - 15.0) + 10.0));
    let (px, py, pz) = (p[0] as i32, p[1] as i32, p[2] as i32);
    let corner = |dx: i32, dy: i32, dz: i32| {
        let g = hash_wrapped(px + dx, py + dy, pz + dz, f, 0);
        dot3(g, [w[0] - dx as f32, w[1] - dy as f32, w[2] - dz as f32])
    };
    let (va, vb, vc, vd) = (corner(0, 0, 0), corner(1, 0, 0), corner(0, 1, 0), corner(1, 1, 0));
    let (ve, vf, vg, vh) = (corner(0, 0, 1), corner(1, 0, 1), corner(0, 1, 1), corner(1, 1, 1));
    va + u[0] * (vb - va)
        + u[1] * (vc - va)
        + u[2] * (ve - va)
        + u[0] * u[1] * (va - vb - vc + vd)
        + u[1] * u[2] * (va - vc - ve + vg)
        + u[2] * u[0] * (va - vb - ve + vf)
        + u[0] * u[1] * u[2] * (-va + vb + vc - vd + ve - vf - vg + vh)
}

/// Their worley: 1 - (squared distance to the nearest jittered feature point), period `f`.
fn worley(uv: [f32; 3], f: i32) -> f32 {
    let id = [uv[0].floor(), uv[1].floor(), uv[2].floor()];
    let p = [uv[0] - id[0], uv[1] - id[1], uv[2] - id[2]];
    let (ix, iy, iz) = (id[0] as i32, id[1] as i32, id[2] as i32);
    let mut m = 1e4_f32;
    for x in -1..=1 {
        for y in -1..=1 {
            for z in -1..=1 {
                let h = hash_wrapped(ix + x, iy + y, iz + z, f, 0);
                let d = [
                    p[0] - (h[0] * 0.5 + 0.5 + x as f32),
                    p[1] - (h[1] * 0.5 + 0.5 + y as f32),
                    p[2] - (h[2] * 0.5 + 0.5 + z as f32),
                ];
                m = m.min(dot3(d, d));
            }
        }
    }
    1.0 - m
}

/// Their pfbm: Perlin fBm, `oct` octaves, gain 2^-0.85, base period `f`.
fn pfbm(p: [f32; 3], f: i32, oct: i32) -> f32 {
    let g = (-0.85_f32).exp2();
    let (mut a, mut n, mut f) = (1.0_f32, 0.0_f32, f);
    for _ in 0..oct {
        let ff = f as f32;
        n += a * gnoise([p[0] * ff, p[1] * ff, p[2] * ff], f);
        f *= 2;
        a *= g;
    }
    n
}

/// Their wfbm: three Worley octaves (.625, .25, .125) at f, 2f, 4f.
fn wfbm(p: [f32; 3], f: i32) -> f32 {
    let at = |k: i32| {
        let ff = (f * k) as f32;
        worley([p[0] * ff, p[1] * ff, p[2] * ff], f * k)
    };
    at(1) * 0.625 + at(2) * 0.25 + at(4) * 0.125
}

/// Their bub: a union of bubbles of random radius and presence with fully jittered centres, period `f`.
fn bub(x: [f32; 3], f: i32, sd: i32) -> f32 {
    let id = [x[0].floor(), x[1].floor(), x[2].floor()];
    let p = [x[0] - id[0], x[1] - id[1], x[2] - id[2]];
    let (ix, iy, iz) = (id[0] as i32, id[1] as i32, id[2] as i32);
    let mut m = 0.0_f32;
    for i in -1..=1 {
        for j in -1..=1 {
            for k in -1..=1 {
                // c = mod(id + oo, f) + sd, hashed as is and again offset by 91
                let (cx, cy, cz) = ((ix + i).rem_euclid(f) + sd, (iy + j).rem_euclid(f) + sd, (iz + k).rem_euclid(f) + sd);
                let h = hash33(cx, cy, cz).map(|v| v * 0.5 + 0.5);
                let h2 = hash33(cx + 91, cy + 91, cz + 91).map(|v| v * 0.5 + 0.5);
                let q = [i as f32 + h[0] - p[0], j as f32 + h[1] - p[1], k as f32 + h[2] - p[2]];
                let r = 0.42 + (1.1 - 0.42) * (h2[0] * h2[0]);
                let present = if h2[1] >= 0.22 { 1.0 } else { 0.0 };
                m = m.max(present * (0.55 + 0.45 * h2[2]) * sat(1.0 - dot3(q, q) / (r * r)));
            }
        }
    }
    m
}

/// One voxel of the two new fields at p in [0,1)^3: (shape after `nrm`, detail after `dnrm`), both clamped to [0,1].
pub(super) fn voxel(p: [f32; 3]) -> (f32, f32) {
    let (shape, dot) = voxel_raw(p);
    // their dnrm, sat((dot - .5) * 2.6), left only ~1 % of the volume above zero here (measured, see the stats test):
    // the sky's erosion term `d - (1 - d) * detail * .4` wants a detail field centred near .5, as the value noise was
    (sat(shape), sat(dot * 2.0))
}

/// `voxel` before the final clamp and before `dnrm`: (nrm of the shape, the detail's weighted octave sum).
fn voxel_raw(p: [f32; 3]) -> (f32, f32) {
    // FS_SHAPE, mode 0
    let pf = 1.0 + (pfbm(p, 4, 7) - 1.0) * 0.5;
    let pf = (pf * 2.0 - 1.0).abs();
    let g = wfbm(p, 4);
    let b = wfbm(p, 8);
    let a = wfbm(p, 16);
    let r = remap(pf, 0.0, 1.0, g, 1.0);
    // nrm (FS_STATS)
    let low = dot3([g, b, a], [0.625, 0.25, 0.125]) - 1.0;
    let shape = ((remap(r, low, 1.0, 0.0, 1.0) - 0.64) * 3.3).max(0.0);

    // FS_DET
    let sc = |s: f32, off: f32| [p[0] * s + off, p[1] * s + off, p[2] * s + off];
    let w1 = [gnoise(sc(4.0, 0.0), 4), gnoise(sc(4.0, 17.3), 4), gnoise(sc(4.0, 41.7), 4)];
    let w2 = [gnoise(sc(11.0, 0.0), 11), gnoise(sc(11.0, 7.1), 11), gnoise(sc(11.0, 29.3), 11)];
    let q = [0, 1, 2].map(|i| p[i] + w1[i] * 0.07 + w2[i] * 0.025);
    let b1 = bub([q[0] * 3.0, q[1] * 3.0, q[2] * 3.0], 3, 0);
    let b2 = bub([0, 1, 2].map(|i| q[i] * 7.0 + w1[i] * 0.6), 7, 300);
    let b3 = bub([0, 1, 2].map(|i| q[i] * 16.0 + w2[i] * 0.8), 16, 600);
    let all = (b1 + b2 * 0.53 + b3 * 0.29) / 1.82;
    let c = (b1 + b2 * 0.53) / 1.53;
    (shape, dot3([all, c, b3], [0.625, 0.25, 0.125]))
}

/// Bake the two fields for an `n`^3 volume (n a multiple of 16 so every octave tiles): (B, A) per voxel in the
/// volume's z-major, then y, then x order. Threaded over z slabs.
pub(super) fn bake_shape_detail(n: usize) -> Vec<[u8; 2]> {
    let inv = 1.0 / n as f32;
    let mut out = vec![[0u8; 2]; n * n * n];
    let threads = std::thread::available_parallelism().map_or(2, |v| v.get()).clamp(1, 16);
    let slab = n * n;
    let per = n.div_ceil(threads);
    std::thread::scope(|s| {
        for (ti, chunk) in out.chunks_mut(per * slab).enumerate() {
            s.spawn(move || {
                for (zi, plane) in chunk.chunks_mut(slab).enumerate() {
                    let z = ti * per + zi;
                    for y in 0..n {
                        for x in 0..n {
                            let p = [(x as f32 + 0.5) * inv, (y as f32 + 0.5) * inv, (z as f32 + 0.5) * inv];
                            let (sh, de) = voxel(p);
                            plane[y * n + x] = [(sh * 255.0 + 0.5) as u8, (de * 255.0 + 0.5) as u8];
                        }
                    }
                }
            });
        }
    });
    out
}

/// A full mip chain from `base` (RGBA8, n^3, z-major): level 0 is `base`, each next level a 2x2x2 box filter, down
/// to 1^3. Level k is (n >> k)^3 texels of 4 bytes.
pub(super) fn mip_chain(base: Vec<u8>, n: usize) -> Vec<Vec<u8>> {
    let mut levels = vec![base];
    let mut size = n;
    while size > 1 {
        let src = levels.last().expect("level 0");
        let half = size / 2;
        let mut dst = vec![0u8; half * half * half * 4];
        for z in 0..half {
            for y in 0..half {
                for x in 0..half {
                    for c in 0..4 {
                        let mut sum = 0u32;
                        for dz in 0..2 {
                            for dy in 0..2 {
                                for dx in 0..2 {
                                    sum += src[(((2 * z + dz) * size + 2 * y + dy) * size + 2 * x + dx) * 4 + c] as u32;
                                }
                            }
                        }
                        dst[((z * half + y) * half + x) * 4 + c] = ((sum + 4) / 8) as u8;
                    }
                }
            }
        }
        levels.push(dst);
        size = half;
    }
    levels
}

const CACHE_VERSION: u32 = 1;

/// Disk cache for the finished chain, next to the other bake caches (%LOCALAPPDATA%\OpenPoseidon\cloudnoise);
/// WGR_SKY_BAKE_CACHE=0 turns it off, as for the sky-bake cache. The file is the levels back to back, nothing else:
/// a file of the wrong length is a miss.
fn cache_path(n: usize) -> Option<std::path::PathBuf> {
    if std::env::var("WGR_SKY_BAKE_CACHE").map(|v| v == "0").unwrap_or(false) {
        return None;
    }
    let base = std::env::var_os("LOCALAPPDATA")?;
    let dir = std::path::Path::new(&base).join("OpenPoseidon").join("cloudnoise");
    std::fs::create_dir_all(&dir).ok()?;
    Some(dir.join(format!("worley-v{CACHE_VERSION}-{n}.mips")))
}

fn chain_len(n: usize) -> usize {
    let mut size = n;
    let mut total = n * n * n * 4;
    while size > 1 {
        size /= 2;
        total += size * size * size * 4;
    }
    total
}

/// The full chain (R, G from `base_rg`, B and A baked here), from the disk cache when present.
pub(super) fn cached_chain(n: usize, base_rg: impl FnOnce() -> Vec<u8>) -> Vec<Vec<u8>> {
    let path = cache_path(n);
    if let Some(p) = path.as_deref() {
        if let Ok(data) = std::fs::read(p) {
            if data.len() == chain_len(n) {
                let mut levels = Vec::new();
                let (mut off, mut size) = (0usize, n);
                loop {
                    let len = size * size * size * 4;
                    levels.push(data[off..off + len].to_vec());
                    off += len;
                    if size == 1 {
                        break;
                    }
                    size /= 2;
                }
                return levels;
            }
        }
    }
    let mut base = base_rg();
    for (px, extra) in base.chunks_exact_mut(4).zip(bake_shape_detail(n)) {
        px[2] = extra[0];
        px[3] = extra[1];
    }
    let levels = mip_chain(base, n);
    if let Some(p) = path.as_deref() {
        let mut all = Vec::with_capacity(chain_len(n));
        for l in &levels {
            all.extend_from_slice(l);
        }
        let tmp = p.with_extension(format!("tmp{}", std::process::id()));
        if std::fs::write(&tmp, &all).is_ok() && std::fs::rename(&tmp, p).is_err() {
            let _ = std::fs::remove_file(&tmp);
        }
    }
    levels
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn hash_is_in_range_and_deterministic() {
        for i in -3..40 {
            let h = hash33(i, i * 7, 3 - i);
            assert_eq!(h, hash33(i, i * 7, 3 - i));
            assert!(h.iter().all(|v| (-1.0..=1.0).contains(v)));
        }
    }

    #[test]
    fn bake_is_deterministic_in_range_and_not_flat() {
        let n = 16;
        let a = bake_shape_detail(n);
        assert_eq!(a, bake_shape_detail(n));
        let (mut ms, mut md, mut lo_s, mut hi_s) = (0.0, 0.0, 255u8, 0u8);
        for v in &a {
            ms += v[0] as f64;
            md += v[1] as f64;
            lo_s = lo_s.min(v[0]);
            hi_s = hi_s.max(v[0]);
        }
        let c = a.len() as f64 * 255.0;
        println!("cloud worley n=16: shape mean {:.3} (min {lo_s}, max {hi_s}), detail mean {:.3}", ms / c, md / c);
        assert!(hi_s > lo_s, "shape field is flat");
        assert!(md / c > 0.0, "detail field is empty");
    }

    #[test]
    fn field_statistics_at_64() {
        let n = 64;
        let inv = 1.0 / n as f32;
        let (mut sh, mut dt) = (Vec::new(), Vec::new());
        for z in 0..n {
            for y in 0..n {
                for x in 0..n {
                    let (a, b) = voxel_raw([(x as f32 + 0.5) * inv, (y as f32 + 0.5) * inv, (z as f32 + 0.5) * inv]);
                    sh.push(a.clamp(0.0, 1.0));
                    dt.push(b);
                }
            }
        }
        for (name, v) in [("shape nrm", &mut sh), ("detail dot", &mut dt)] {
            v.sort_by(|a, b| a.partial_cmp(b).unwrap());
            let m = v.iter().sum::<f32>() / v.len() as f32;
            let q = |f: f32| v[((v.len() - 1) as f32 * f) as usize];
            println!("STATS {name}: mean {m:.3} p10 {:.3} p25 {:.3} p50 {:.3} p75 {:.3} p90 {:.3} p99 {:.3}", q(0.1), q(0.25), q(0.5), q(0.75), q(0.9), q(0.99));
            // measured 2026-12-05: shape mean 0.58, detail dot mean 0.25 (x2 -> 0.5)
            let want = if name == "shape nrm" { 0.4..0.75 } else { 0.18..0.32 };
            assert!(want.contains(&m), "{name} mean {m} moved: re-tune the remap");
        }
    }

    #[test]
    fn mip_chain_has_a_full_chain_and_preserves_the_mean() {
        let n = 8;
        let base: Vec<u8> = (0..n * n * n * 4).map(|i| ((i * 37) % 251) as u8).collect();
        let mean0 = base.iter().map(|&v| v as f64).sum::<f64>() / base.len() as f64;
        let levels = mip_chain(base, n);
        assert_eq!(levels.len(), 4); // 8, 4, 2, 1
        assert_eq!(levels.iter().map(|l| l.len()).sum::<usize>(), chain_len(n));
        let last = &levels[3];
        let mean_last = last.iter().map(|&v| v as f64).sum::<f64>() / last.len() as f64;
        assert!((mean0 - mean_last).abs() < 3.0, "{mean0} vs {mean_last}");
    }
}
