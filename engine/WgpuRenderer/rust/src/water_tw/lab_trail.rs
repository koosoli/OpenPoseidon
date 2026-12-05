//! (OP, WATER-LAB) the long-lived wake: after ocean-water-lab's second foam channel (kit/glsl/
//! foam_sim.frag `g`, "wake foam, lives longer"; MIT, see THIRD_PARTY_NOTICES.md).
//!
//! The wake simulation (wake.rs) draws a boat's wake in a 205 m window that follows the boat, so its
//! track ends ~100 m astern. A real wake stays visible for minutes as a lane of churned, bubbly,
//! glassy water (the turbulence damps the ripples) that slowly widens. Here every wake boat stamps
//! its track into a world-aligned, toroidally addressed texture (512^2 texels, 2 m: 1 km): per
//! texel the water clock when the track passed, the 1 km tile it was stamped in (a texel 1 km away
//! is a different place), the distance from the track outside the hull's half beam, and the
//! amount (from the speed). There is no per-frame decay pass: the water material ages each stamp
//! itself (`labTrail` in tw_lab.wgsl), widening and fading it, so only the few texels a boat
//! passes are written each frame.
//!
//! `WGR_TW_WAKE_TRAIL` -- `0` off, `1` on (default [`DEFAULT_ON`]); `WGR_TW_WAKE_TRAIL_LIFE=<s>`
//! the fade time (default 60 s; stamps older than 5x are gone).

use super::wake::{WakeBoat, SLOTS};

pub const N: u32 = 512;
pub const TEXEL: f32 = 2.0;
pub const DEFAULT_ON: bool = true;
/// the lane widens by this x sqrt(age) m on each side
pub const SPREAD: f32 = 0.55;
const MIN_SPEED: f32 = 1.5;
pub const FORMAT: wgpu::TextureFormat = wgpu::TextureFormat::Rgba32Float;

pub fn enabled() -> bool {
    static V: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    *V.get_or_init(|| match std::env::var("WGR_TW_WAKE_TRAIL") {
        Ok(v) => v.trim() != "0",
        Err(_) => DEFAULT_ON,
    })
}

pub fn life() -> f32 {
    static V: std::sync::OnceLock<f32> = std::sync::OnceLock::new();
    *V.get_or_init(|| std::env::var("WGR_TW_WAKE_TRAIL_LIFE").ok().and_then(|v| v.trim().parse::<f32>().ok()).unwrap_or(60.0).clamp(5.0, 600.0))
}

/// the tile id a world point is in (1 km tiles), exact in f32
pub fn tile_of(x: f32, z: f32) -> f32 {
    let span = N as f32 * TEXEL;
    let tx = ((x / span).floor() as i32 + 512).clamp(0, 1023);
    let tz = ((z / span).floor() as i32 + 512).clamp(0, 1023);
    (tx * 1024 + tz + 1) as f32
}

fn seg_dist(p: [f32; 2], a: [f32; 2], b: [f32; 2]) -> (f32, f32) {
    let ab = [b[0] - a[0], b[1] - a[1]];
    let ap = [p[0] - a[0], p[1] - a[1]];
    let l2 = ab[0] * ab[0] + ab[1] * ab[1];
    let u = if l2 > 1e-8 { ((ap[0] * ab[0] + ap[1] * ab[1]) / l2).clamp(0.0, 1.0) } else { 0.0 };
    let d = [ap[0] - ab[0] * u, ap[1] - ab[1] * u];
    ((d[0] * d[0] + d[1] * d[1]).sqrt(), u)
}

#[derive(Clone, Copy, Debug)]
struct Last {
    id: u32,
    pos: [f32; 2],
    time: f32,
}

pub struct Trail {
    tex: wgpu::Texture,
    view: wgpu::TextureView,
    cpu: Vec<[f32; 4]>,
    last: [Option<Last>; SLOTS],
    /// water clock of the newest stamp (None: nothing stamped yet)
    newest: Option<f32>,
    clock: Option<f32>,
    cleared: bool,
}

impl Trail {
    pub fn new(device: &wgpu::Device) -> Self {
        let tex = device.create_texture(&wgpu::TextureDescriptor {
            label: Some("tw_wake_trail"),
            size: wgpu::Extent3d { width: N, height: N, depth_or_array_layers: 1 },
            mip_level_count: 1,
            sample_count: 1,
            dimension: wgpu::TextureDimension::D2,
            format: FORMAT,
            usage: wgpu::TextureUsages::TEXTURE_BINDING | wgpu::TextureUsages::COPY_DST,
            view_formats: &[],
        });
        let view = tex.create_view(&Default::default());
        Self { tex, view, cpu: vec![[0.0; 4]; (N * N) as usize], last: [None; SLOTS], newest: None, clock: None, cleared: true }
    }

    pub fn view(&self) -> &wgpu::TextureView {
        &self.view
    }

    /// The shader's lane: active (1/0), fade time (s), spread (m / sqrt s), texel (m).
    pub fn lane(&self, time: f32) -> [f32; 4] {
        let active = enabled() && self.newest.is_some_and(|t| time - t < 5.0 * life() && time >= t - 1.0);
        [if active { 1.0 } else { 0.0 }, life(), SPREAD, TEXEL]
    }

    fn clear(&mut self, queue: &wgpu::Queue) {
        if self.cleared {
            return;
        }
        self.cpu.iter_mut().for_each(|t| *t = [0.0; 4]);
        self.upload(queue, 0, 0, N, N);
        self.cleared = true;
        self.newest = None;
        self.last = [None; SLOTS];
    }

    fn upload(&self, queue: &wgpu::Queue, x0: u32, z0: u32, w: u32, h: u32) {
        if w == 0 || h == 0 {
            return;
        }
        let mut data = Vec::with_capacity((w * h) as usize * 16);
        for z in z0..z0 + h {
            let row = &self.cpu[(z * N + x0) as usize..(z * N + x0 + w) as usize];
            data.extend_from_slice(bytemuck::cast_slice(row));
        }
        queue.write_texture(
            wgpu::TexelCopyTextureInfo { texture: &self.tex, mip_level: 0, origin: wgpu::Origin3d { x: x0, y: z0, z: 0 }, aspect: wgpu::TextureAspect::All },
            &data,
            wgpu::TexelCopyBufferLayout { offset: 0, bytes_per_row: Some(w * 16), rows_per_image: Some(h) },
            wgpu::Extent3d { width: w, height: h, depth_or_array_layers: 1 },
        );
    }

    /// Stamp the segment a boat ran since the last frame. Returns the texel rect touched (in
    /// unwrapped texel coordinates).
    fn stamp(&mut self, a: [f32; 2], b: [f32; 2], ta: f32, tb: f32, half_beam: f32, amount: f32) -> ([i32; 2], [i32; 2]) {
        let r = half_beam + SPREAD * (5.0 * life()).sqrt() + 2.0 * TEXEL;
        let lo = [((a[0].min(b[0]) - r) / TEXEL).floor() as i32, ((a[1].min(b[1]) - r) / TEXEL).floor() as i32];
        let hi = [((a[0].max(b[0]) + r) / TEXEL).ceil() as i32, ((a[1].max(b[1]) + r) / TEXEL).ceil() as i32];
        let n = N as i32;
        for iz in lo[1]..hi[1] {
            for ix in lo[0]..hi[0] {
                let c = [(ix as f32 + 0.5) * TEXEL, (iz as f32 + 0.5) * TEXEL];
                let (d, u) = seg_dist(c, a, b);
                if d > r {
                    continue;
                }
                let dn = d - half_beam;
                let t = ta + (tb - ta) * u;
                let tile = tile_of(c[0], c[1]);
                let k = (ix.rem_euclid(n) + iz.rem_euclid(n) * n) as usize;
                let old = self.cpu[k];
                // the newest pass wins; within one pass (stamps less than 2 s apart) the nearest track
                let same_pass = old[1] == tile && (t - old[0]).abs() < 2.0;
                if !same_pass || dn < old[2] {
                    self.cpu[k] = [t, tile, dn, amount];
                }
            }
        }
        (lo, hi)
    }

    pub fn update(&mut self, queue: &wgpu::Queue, boats: [Option<WakeBoat>; SLOTS], time: f32) {
        if !enabled() {
            return;
        }
        if self.clock.is_some_and(|c| time < c - 0.5) {
            // the water clock went back (a new mission): old stamps would come back to life
            self.clear(queue);
        }
        self.clock = Some(time);
        for (s, b) in boats.iter().enumerate() {
            let Some(b) = b else {
                self.last[s] = None;
                continue;
            };
            let speed = (b.vel[0] * b.vel[0] + b.vel[1] * b.vel[1]).sqrt();
            let prev = self.last[s].filter(|l| l.id == b.id);
            self.last[s] = Some(Last { id: b.id, pos: b.pos, time });
            let Some(prev) = prev else { continue };
            let step = ((b.pos[0] - prev.pos[0]).powi(2) + (b.pos[1] - prev.pos[1]).powi(2)).sqrt();
            // teleports and standing boats leave no track
            if speed < MIN_SPEED || step > 60.0 || time <= prev.time {
                continue;
            }
            // the stamp runs to the stern, not the boat's centre
            let stern = |p: [f32; 2]| [p[0] - b.fwd[0] * b.half_len * 0.8, p[1] - b.fwd[1] * b.half_len * 0.8];
            let amount = ((speed - MIN_SPEED) / 8.0).clamp(0.15, 1.0);
            let (lo, hi) = self.stamp(stern(prev.pos), stern(b.pos), prev.time, time, b.half_beam, amount);
            self.cleared = false;
            self.newest = Some(time);
            // upload the touched rect, split where it wraps
            let n = N as i32;
            let w = (hi[0] - lo[0]).min(n);
            let h = (hi[1] - lo[1]).min(n);
            let x0 = lo[0].rem_euclid(n);
            let z0 = lo[1].rem_euclid(n);
            let xs = [(x0, (n - x0).min(w)), (0, (w - (n - x0)).max(0))];
            let zs = [(z0, (n - z0).min(h)), (0, (h - (n - z0)).max(0))];
            for &(zx, zh) in &zs {
                for &(xx, xw) in &xs {
                    self.upload(queue, xx as u32, zx as u32, xw.max(0) as u32, zh.max(0) as u32);
                }
            }
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn tiles_are_exact_and_distinct() {
        assert_eq!(tile_of(10.0, 10.0), tile_of(1000.0, 1000.0));
        assert_ne!(tile_of(10.0, 10.0), tile_of(1030.0, 10.0));
        assert_ne!(tile_of(10.0, 10.0), tile_of(10.0, 1030.0));
        // a fresh texture (all zero) never matches a real tile
        assert!(tile_of(-1e6, -1e6) > 0.0);
        let t = tile_of(12_800.0, -400.0);
        assert_eq!(t, t.round());
    }

    #[test]
    fn segment_distance() {
        let (d, u) = seg_dist([5.0, 3.0], [0.0, 0.0], [10.0, 0.0]);
        assert!((d - 3.0).abs() < 1e-5 && (u - 0.5).abs() < 1e-5);
        let (d, u) = seg_dist([-4.0, 3.0], [0.0, 0.0], [10.0, 0.0]);
        assert!((d - 5.0).abs() < 1e-5 && u == 0.0);
    }
}
