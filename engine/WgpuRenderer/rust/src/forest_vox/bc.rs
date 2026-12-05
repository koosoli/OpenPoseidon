// FOREST-VOX-BC: the far forest voxel atlas as BC3 (WGR_VOX_BC, default on). A CPU port of the
// block encoder the FAR-FOREST-SI atlases use (gfx3d/si_bcenc.wgsl: `bc4` for the alpha, `bc1` for the
// colour; SmartImposter bcenc.comp, MIT), applied to each 4x4 block of a brick's depth slices.
// The atlas is a sliced 3D texture (TEXTURE_COMPRESSION_BC_SLICED_3D). Texels hold sRGB bytes in rgb
// (decoded by the sampler) and linear opacity in a, so the sRGB BC3 format reads the same values.
// 4 bytes a voxel become 1: a 16 MB atlas is 4 MB, the 128-brick tree atlas 64 MB -> 16 MB.

use super::{BRICK_TEXELS, BRICK_X, BRICK_Y, BRICK_Z};

/// Bytes of one encoded brick: (64/4) x (32/4) blocks per slice, 64 slices, 16 bytes a block.
pub const BRICK_BC_BYTES: usize = (BRICK_X as usize / 4) * (BRICK_Y as usize / 4) * BRICK_Z as usize * 16;
/// Row pitch of an encoded slice, bytes.
pub const BC_ROW_BYTES: u32 = BRICK_X / 4 * 16;
/// Block rows of one slice.
pub const BC_ROWS: u32 = BRICK_Y / 4;

/// WGR_VOX_BC=0 keeps the Rgba8 atlas (default on). The device must also have BC sliced 3D.
pub fn wanted(device: &wgpu::Device) -> bool {
    let on = !matches!(std::env::var("WGR_VOX_BC").as_deref().map(str::trim), Ok("0"));
    on && device.features().contains(wgpu::Features::TEXTURE_COMPRESSION_BC | wgpu::Features::TEXTURE_COMPRESSION_BC_SLICED_3D)
}

fn put_index(w: &mut [u32; 2], bit: u32, idx: u32) {
    if bit >= 32 {
        w[1] |= idx << (bit - 32);
    } else {
        w[0] |= idx << bit;
        if bit > 29 {
            w[1] |= idx >> (32 - bit);
        }
    }
}

/// BC4 / BC3-alpha block, 8-value mode: `v` in 0..=1.
fn bc4(v: &[f32; 16]) -> [u32; 2] {
    let mut mn = 1.0f32;
    let mut mx = 0.0f32;
    for &x in v {
        mn = mn.min(x);
        mx = mx.max(x);
    }
    let mut e0 = (mx.clamp(0.0, 1.0) * 255.0).round() as u32;
    let mut e1 = (mn.clamp(0.0, 1.0) * 255.0).round() as u32;
    if e0 == e1 {
        if e0 < 255 {
            e0 += 1;
        } else {
            e1 -= 1;
        }
    }
    let f0 = e0 as f32 / 255.0;
    let f1 = e1 as f32 / 255.0;
    let mut w = [e0 | (e1 << 8), 0u32];
    for (i, &x) in v.iter().enumerate() {
        let t = ((x - f1) / (f0 - f1)).clamp(0.0, 1.0) * 7.0;
        let p = t.round() as u32; // 0 = e1 .. 7 = e0
        let idx = match p {
            7 => 0,
            0 => 1,
            _ => 8 - p,
        };
        put_index(&mut w, 16 + 3 * i as u32, idx);
    }
    w
}

fn pack565(c: [f32; 3]) -> u32 {
    let q = |v: f32, m: f32| (v.clamp(0.0, 1.0) * m).round() as u32;
    (q(c[0], 31.0) << 11) | (q(c[1], 63.0) << 5) | q(c[2], 31.0)
}
fn unpack565(p: u32) -> [f32; 3] {
    [((p >> 11) & 31) as f32 / 31.0, ((p >> 5) & 63) as f32 / 63.0, (p & 31) as f32 / 31.0]
}

/// BC1 colour block in 4-colour mode (inside BC3 the endpoint order selects no mode): endpoints from
/// the principal axis (power iteration on the covariance), clamped to the extent along it and inset
/// by 1/16, then each texel to its nearest palette entry.
fn bc1(c: &[[f32; 3]; 16]) -> [u32; 2] {
    let mut mn = [1.0f32; 3];
    let mut mx = [0.0f32; 3];
    let mut mean = [0.0f32; 3];
    for t in c {
        for a in 0..3 {
            mn[a] = mn[a].min(t[a]);
            mx[a] = mx[a].max(t[a]);
            mean[a] += t[a];
        }
    }
    for m in &mut mean {
        *m /= 16.0;
    }
    let mut axis = [mx[0] - mn[0], mx[1] - mn[1], mx[2] - mn[2]];
    let (mut xx, mut xy, mut xz, mut yy, mut yz, mut zz) = (0.0f32, 0.0, 0.0, 0.0, 0.0, 0.0);
    for t in c {
        let d = [t[0] - mean[0], t[1] - mean[1], t[2] - mean[2]];
        xx += d[0] * d[0];
        xy += d[0] * d[1];
        xz += d[0] * d[2];
        yy += d[1] * d[1];
        yz += d[1] * d[2];
        zz += d[2] * d[2];
    }
    let mut v = axis;
    if v[0] * v[0] + v[1] * v[1] + v[2] * v[2] < 1e-12 {
        v = [1.0, 1.0, 1.0];
    }
    for _ in 0..4 {
        let n = [xx * v[0] + xy * v[1] + xz * v[2], xy * v[0] + yy * v[1] + yz * v[2], xz * v[0] + yz * v[1] + zz * v[2]];
        let l = (n[0] * n[0] + n[1] * n[1] + n[2] * n[2]).sqrt();
        if l < 1e-12 {
            break;
        }
        v = [n[0] / l, n[1] / l, n[2] / l];
    }
    if v[0] * v[0] + v[1] * v[1] + v[2] * v[2] > 0.5 {
        axis = v;
    }
    let (mut lo, mut hi) = (1e9f32, -1e9f32);
    for t in c {
        let s = (t[0] - mean[0]) * axis[0] + (t[1] - mean[1]) * axis[1] + (t[2] - mean[2]) * axis[2];
        lo = lo.min(s);
        hi = hi.max(s);
    }
    let (mut p_hi, mut p_lo) = (mx, mn);
    if axis[0] * axis[0] + axis[1] * axis[1] + axis[2] * axis[2] > 1e-12 {
        for a in 0..3 {
            p_hi[a] = (mean[a] + axis[a] * hi).clamp(0.0, 1.0);
            p_lo[a] = (mean[a] + axis[a] * lo).clamp(0.0, 1.0);
        }
    }
    let ea = pack565([0, 1, 2].map(|a| p_hi[a] - (p_hi[a] - p_lo[a]) / 16.0));
    let eb = pack565([0, 1, 2].map(|a| p_lo[a] + (p_hi[a] - p_lo[a]) / 16.0));
    let q0 = unpack565(ea);
    let q1 = unpack565(eb);
    let pal = [
        q0,
        q1,
        [0, 1, 2].map(|a| (2.0 * q0[a] + q1[a]) / 3.0),
        [0, 1, 2].map(|a| (q0[a] + 2.0 * q1[a]) / 3.0),
    ];
    let mut idx = 0u32;
    for (i, t) in c.iter().enumerate() {
        let (mut best, mut bd) = (0u32, 1e9f32);
        for (k, p) in pal.iter().enumerate() {
            let d = (t[0] - p[0]).powi(2) + (t[1] - p[1]).powi(2) + (t[2] - p[2]).powi(2);
            if d < bd {
                bd = d;
                best = k as u32;
            }
        }
        idx |= best << (2 * i as u32);
    }
    [ea | (eb << 16), idx]
}

/// One brick (`BRICK_TEXELS` RGBA8 words, x fastest, then y, then z) as BC3 blocks: slice by slice,
/// block rows of `BC_ROW_BYTES`, `BC_ROWS` rows per slice: the layout `write_texture` takes for a
/// 64 x 32 x 64 BC3 extent.
pub fn encode_brick(texels: &[u32]) -> Vec<u8> {
    assert_eq!(texels.len(), BRICK_TEXELS);
    let (bx_n, by_n) = (BRICK_X as usize / 4, BRICK_Y as usize / 4);
    let mut out = Vec::with_capacity(BRICK_BC_BYTES);
    for z in 0..BRICK_Z as usize {
        for by in 0..by_n {
            for bx in 0..bx_n {
                let mut col = [[0.0f32; 3]; 16];
                let mut alpha = [0.0f32; 16];
                for i in 0..16 {
                    let (x, y) = (bx * 4 + (i & 3), by * 4 + (i >> 2));
                    let t = texels[x + BRICK_X as usize * (y + BRICK_Y as usize * z)];
                    col[i] = [(t & 255) as f32 / 255.0, ((t >> 8) & 255) as f32 / 255.0, ((t >> 16) & 255) as f32 / 255.0];
                    alpha[i] = (t >> 24) as f32 / 255.0;
                }
                let a = bc4(&alpha);
                let c = bc1(&col);
                for w in [a[0], a[1], c[0], c[1]] {
                    out.extend_from_slice(&w.to_le_bytes());
                }
            }
        }
    }
    out
}

#[cfg(test)]
pub(crate) mod tests {
    use super::*;

    fn bc4_decode(b: &[u8]) -> [f32; 16] {
        let (e0, e1) = (b[0] as f32 / 255.0, b[1] as f32 / 255.0);
        assert!(b[0] > b[1], "encoder always writes the 8-value mode");
        let pal: [f32; 8] = std::array::from_fn(|i| match i {
            0 => e0,
            1 => e1,
            k => ((8 - k) as f32 * e0 + (k - 1) as f32 * e1) / 7.0,
        });
        let bits = u64::from_le_bytes([b[2], b[3], b[4], b[5], b[6], b[7], 0, 0]);
        std::array::from_fn(|i| pal[((bits >> (3 * i)) & 7) as usize])
    }

    fn bc1_decode(b: &[u8]) -> [[f32; 3]; 16] {
        let c0 = u16::from_le_bytes([b[0], b[1]]) as u32;
        let c1 = u16::from_le_bytes([b[2], b[3]]) as u32;
        let (q0, q1) = (unpack565(c0), unpack565(c1));
        // BC3 colour blocks always decode in 4-colour mode, whatever the endpoint order
        let pal = [q0, q1, [0, 1, 2].map(|a| (2.0 * q0[a] + q1[a]) / 3.0), [0, 1, 2].map(|a| (q0[a] + 2.0 * q1[a]) / 3.0)];
        let idx = u32::from_le_bytes([b[4], b[5], b[6], b[7]]);
        std::array::from_fn(|i| pal[((idx >> (2 * i)) & 3) as usize])
    }

    /// Decode an encoded brick back to RGBA8 words.
    pub fn decode_brick(bytes: &[u8]) -> Vec<u32> {
        let mut out = vec![0u32; BRICK_TEXELS];
        let (bx_n, by_n) = (BRICK_X as usize / 4, BRICK_Y as usize / 4);
        for z in 0..BRICK_Z as usize {
            for by in 0..by_n {
                for bx in 0..bx_n {
                    let o = ((z * by_n + by) * bx_n + bx) * 16;
                    let a = bc4_decode(&bytes[o..o + 8]);
                    let c = bc1_decode(&bytes[o + 8..o + 16]);
                    for i in 0..16 {
                        let (x, y) = (bx * 4 + (i & 3), by * 4 + (i >> 2));
                        let q = |v: f32| (v.clamp(0.0, 1.0) * 255.0).round() as u32;
                        out[x + BRICK_X as usize * (y + BRICK_Y as usize * z)] =
                            q(c[i][0]) | (q(c[i][1]) << 8) | (q(c[i][2]) << 16) | (q(a[i]) << 24);
                    }
                }
            }
        }
        out
    }

    /// A crown-like brick: lumps of leaf green with noise, soft opacity, empty space around.
    pub fn crown_brick() -> Vec<u32> {
        let mut s = 0x1234_5678u32;
        let mut rnd = move || {
            s ^= s << 13;
            s ^= s >> 17;
            s ^= s << 5;
            (s & 0xffff) as f32 / 65535.0
        };
        let q = |v: f32| (v.clamp(0.0, 1.0) * 255.0).round() as u32;
        let mut t = vec![0u32; BRICK_TEXELS];
        for z in 0..BRICK_Z as usize {
            for y in 0..BRICK_Y as usize {
                for x in 0..BRICK_X as usize {
                    let d = (((x as f32 - 32.0) / 26.0).powi(2) + ((y as f32 - 14.0) / 12.0).powi(2) + ((z as f32 - 32.0) / 26.0).powi(2)).sqrt();
                    let lumps = (x as f32 * 0.45).sin() * (z as f32 * 0.37).cos() * 0.25;
                    let a = ((1.0 - d + lumps) * 2.5).clamp(0.0, 1.0) * (0.85 + 0.15 * rnd());
                    let g = 0.45 + 0.2 * (y as f32 / 32.0) + 0.06 * rnd();
                    let (r, b) = (g * 0.55 + 0.04 * rnd(), g * 0.30 + 0.03 * rnd());
                    t[x + BRICK_X as usize * (y + BRICK_Y as usize * z)] = q(r) | (q(g) << 8) | (q(b) << 16) | (q(a) << 24);
                }
            }
        }
        t
    }

    pub fn psnr_channel(a: &[u32], b: &[u32], shift: u32) -> f64 {
        let mut se = 0f64;
        for (x, y) in a.iter().zip(b) {
            let d = ((x >> shift) & 255) as f64 - ((y >> shift) & 255) as f64;
            se += d * d;
        }
        10.0 * (255.0f64 * 255.0 / (se / a.len() as f64).max(1e-9)).log10()
    }

    #[test]
    fn brick_round_trip_clears_35_db_and_keeps_empty_exact() {
        let src = crown_brick();
        let enc = encode_brick(&src);
        assert_eq!(enc.len(), BRICK_BC_BYTES);
        let dec = decode_brick(&enc);
        let rgb = (0..3).map(|c| psnr_channel(&src, &dec, 8 * c)).fold(f64::MAX, f64::min);
        let alpha = psnr_channel(&src, &dec, 24);
        assert!(rgb >= 35.0, "colour PSNR {rgb:.1} dB");
        assert!(alpha >= 35.0, "opacity PSNR {alpha:.1} dB");
        // zero opacity decodes to exactly zero (the occupancy mask relies on it)
        let mut empties = 0;
        for (s, d) in src.iter().zip(&dec) {
            if (s >> 24) == 0 {
                empties += 1;
                assert_eq!(d >> 24, 0);
            }
        }
        assert!(empties > 1000);
    }
}
