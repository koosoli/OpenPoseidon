//! CULL-CELLS (`WGR_CULL_CELLS=1`, polled per frame, default off): a coarse pre-cull for the GPU object cull.
//!
//! The object cull (cull.wgsl COUNT and SCATTER, once each per view) costs 1.8-2.3 ms at every OFP pose
//! because every view reads every one of the ~350 k retained instance rows twice, whatever it draws
//! (docs/handover/OFP-PERF.md). This keeps one axis-aligned box per CELL of `CELL_SLOTS` consecutive
//! instance slots; a view whose frustum, receiver planes or view distance exclude a cell's box skips the
//! cell's instances without reading them (cull.wgsl `cell_skips`).
//!
//! **Exact by construction.** The box holds every live slot's frustum sphere: radius
//! `max(|largest bounding sphere its model ever had| * |scale|, |cull_radius|)` around `center`, plus a
//! margin far above f32 rounding (`MARGIN_ABS` + `MARGIN_REL` x the coordinate magnitude). If the box is
//! outside a plane, every sphere is, and classify() rejects each instance at its frustum test; if the box's
//! nearest point is beyond the view distance, so is every instance's near-clamped distance
//! (`max(d - radius, 0) <= dist`), and classify() rejects it at its distance test. Both tests come before
//! anything classify writes or counts, so a skipped instance changes nothing: same survivors, LODs, records,
//! triangles and accounting. The per-model radius is a running maximum, so a model whose sphere later shrinks
//! keeps a looser (still correct) box; one that grows forces a full rebuild.
//!
//! Cells the CPU cannot bound are tagged ALWAYS and never skipped: the dynamic tail (rewritten every frame),
//! a slot whose model id is outside the model table, and any non-finite row. A cell of removed slots only
//! (`model == INVALID_MODEL`, which classify rejects first) is tagged EMPTY.
//!
//! Layout: texel 2c = (centre.xyz, tag), 2c + 1 = (half extent.xyz, 0); `ROW_CELLS` cells per texture row.
//! Kept in lockstep with CELL_SHIFT / CULL_CELLS in cull.wgsl.

use super::cull::{InstanceGpu, ModelGpu, INVALID_MODEL};

pub(crate) const CELL_SHIFT: u32 = 4;
pub(crate) const CELL_SLOTS: usize = 1 << CELL_SHIFT;
/// cull.wgsl CULL_CELLS: debug_flags bit 7.
pub(crate) const CULL_CELLS: u32 = 128;
const ROW_CELLS: usize = 1024;
const ROW_TEXELS: usize = ROW_CELLS * 2;
pub(crate) const TAG_TEST: f32 = 0.0;
pub(crate) const TAG_ALWAYS: f32 = 1.0;
pub(crate) const TAG_EMPTY: f32 = 2.0;
const MARGIN_ABS: f32 = 0.25;
const MARGIN_REL: f32 = 4.0e-6;
const ALWAYS: [[f32; 4]; 2] = [[0.0, 0.0, 0.0, TAG_ALWAYS], [0.0; 4]];
const EMPTY: [[f32; 4]; 2] = [[0.0, 0.0, 0.0, TAG_EMPTY], [0.0; 4]];

pub(crate) fn enabled() -> bool {
    std::env::var("WGR_CULL_CELLS").map(|v| v.trim() != "0").unwrap_or(true) // default ON since 2026-11-19 (exact, verified 1.26 G skipped tests); =0 off
}

/// cull.wgsl CULL_CELLS_VERIFY (debug_flags bit 8): COUNT also classifies every skipped instance (diagnostic cost).
pub(crate) const CULL_CELLS_VERIFY: u32 = 256;

pub(crate) fn verify() -> bool {
    std::env::var("WGR_CULL_CELLS_VERIFY").map(|v| v.trim() == "1").unwrap_or(false)
}

/// WGR_CULL_CELLS_VERIFY: one line per ~2 s with the running totals over every view: instances skipped by their cell
/// in COUNT, and how many of them classify() would have kept (the identity check; anything but 0 is a bug).
pub(crate) fn report_verify(stats: &super::cull::CullStats) {
    use std::sync::atomic::{AtomicU64, Ordering::Relaxed};
    static FRAMES: AtomicU64 = AtomicU64::new(0);
    static SKIPPED: AtomicU64 = AtomicU64::new(0);
    static VIOL: AtomicU64 = AtomicU64::new(0);
    static MAIN: AtomicU64 = AtomicU64::new(0);
    static COLOR: AtomicU64 = AtomicU64::new(0);
    static SHADOW: AtomicU64 = AtomicU64::new(0);
    let s: u64 = stats.views.iter().map(|v| v.cell_skipped as u64).sum();
    if s == 0 {
        return;
    }
    let v: u64 = stats.views.iter().map(|v| v.cell_violations as u64).sum();
    let sh: u64 = (0..super::cull::STATS_MAX_CASCADES).map(|c| stats.views[super::cull::STATS_VIEW_SHADOW0 + c].cell_skipped as u64).sum();
    let n = FRAMES.fetch_add(1, Relaxed) + 1;
    SKIPPED.fetch_add(s, Relaxed);
    VIOL.fetch_add(v, Relaxed);
    MAIN.fetch_add(stats.views[super::cull::STATS_VIEW_MAIN].cell_skipped as u64, Relaxed);
    COLOR.fetch_add(stats.views[super::cull::STATS_VIEW_COLOR].cell_skipped as u64, Relaxed);
    SHADOW.fetch_add(sh, Relaxed);
    if v != 0 || n % 120 == 0 {
        eprintln!("[wgr] CULL-CELLS verify: {n} frames, {} instance tests skipped (main {}, colour {}, cascades {}), {} of them kept by classify{}",
                  SKIPPED.load(Relaxed), MAIN.load(Relaxed), COLOR.load(Relaxed), SHADOW.load(Relaxed), VIOL.load(Relaxed),
                  if VIOL.load(Relaxed) == 0 { "" } else { " -- NOT EXACT" });
    }
}

/// The conservative box of one cell's static rows. `rmax[m]` = the largest |bounding_sphere| model `m` has
/// had; `models` = the model table length (an id at or past it reads an unknown GPU row -> ALWAYS).
pub(crate) fn cell_box(rows: &[InstanceGpu], rmax: &[f32], models: usize) -> [[f32; 4]; 2] {
    let mut lo = [f32::INFINITY; 3];
    let mut hi = [f32::NEG_INFINITY; 3];
    let mut any = false;
    for r in rows {
        if r.model == INVALID_MODEL {
            continue;
        }
        let m = r.model as usize;
        if m >= models || m >= rmax.len() {
            return ALWAYS;
        }
        let model_r = rmax[m] * r.center[3].abs();
        let cull_r = if r.cull_radius != 0 { f32::from_bits(r.cull_radius).abs() } else { 0.0 };
        let rad = model_r.max(cull_r);
        if !rad.is_finite() || !cull_r.is_finite() || !model_r.is_finite() || !r.center[..3].iter().all(|v| v.is_finite()) {
            return ALWAYS;
        }
        for k in 0..3 {
            lo[k] = lo[k].min(r.center[k] - rad);
            hi[k] = hi[k].max(r.center[k] + rad);
        }
        any = true;
    }
    if !any {
        return EMPTY;
    }
    let mut c = [0.0f32; 4];
    let mut e = [0.0f32; 4];
    for k in 0..3 {
        c[k] = 0.5 * (lo[k] + hi[k]);
        let mag = lo[k].abs().max(hi[k].abs());
        e[k] = 0.5 * (hi[k] - lo[k]) + MARGIN_ABS + MARGIN_REL * mag;
    }
    c[3] = TAG_TEST;
    if !c.iter().chain(e.iter()).all(|v| v.is_finite()) {
        return ALWAYS;
    }
    [c, e]
}

/// CPU mirror of cull.wgsl `cell_skips` (tests): true when the cell can hold no survivor of this view.
#[cfg(test)]
pub(crate) fn cell_skips(b: [[f32; 4]; 2], p: &super::cull::CullParamsGpu) -> bool {
    if b[0][3] == TAG_ALWAYS {
        return false;
    }
    if b[0][3] == TAG_EMPTY {
        return true;
    }
    let rel = [b[0][0] - p.cam_pos[0], b[0][1] - p.cam_pos[1], b[0][2] - p.cam_pos[2]];
    let e = [b[1][0], b[1][1], b[1][2]];
    let gap: Vec<f32> = (0..3).map(|k| (rel[k].abs() - e[k]).max(0.0)).collect();
    if gap.iter().map(|g| g * g).sum::<f32>() > p.objects_z2 {
        return true;
    }
    if (p.debug_flags & 1) != 0 {
        return false;
    }
    let outside = |q: [f32; 4]| q[0] * rel[0] + q[1] * rel[1] + q[2] * rel[2]
        + q[0].abs() * e[0] + q[1].abs() * e[1] + q[2].abs() * e[2] + q[3] < 0.0;
    if p.frustum.iter().any(|q| outside(*q)) {
        return true;
    }
    (p.debug_flags & super::cull::CULL_VIEW_RECEIVER) != 0 && p.view_proj.iter().any(|q| outside(*q))
}

fn make_texture(device: &wgpu::Device, rows: u32) -> (wgpu::Texture, wgpu::TextureView) {
    let texture = device.create_texture(&wgpu::TextureDescriptor {
        label: Some("wgr_cull_cells"),
        size: wgpu::Extent3d { width: ROW_TEXELS as u32, height: rows.max(1), depth_or_array_layers: 1 },
        mip_level_count: 1,
        sample_count: 1,
        dimension: wgpu::TextureDimension::D2,
        format: wgpu::TextureFormat::Rgba32Float,
        usage: wgpu::TextureUsages::TEXTURE_BINDING | wgpu::TextureUsages::COPY_DST,
        view_formats: &[],
    });
    let view = texture.create_view(&wgpu::TextureViewDescriptor::default());
    (texture, view)
}

/// The per-cell boxes, their CPU mirror and the texture every cull bind group carries at binding 14.
pub(crate) struct CellBounds {
    /// Two texels per cell, padded to whole texture rows.
    texels: Vec<[f32; 4]>,
    /// Running maximum of each model's |bounding_sphere|.
    rmax: Vec<f32>,
    /// Cells tagged ALWAYS because a slot named a model past the table (rebuilt when the table grows).
    unknown_cells: usize,
    /// The boxes describe the current rows (false while off: switching on rebuilds every cell).
    valid: bool,
    static_len: usize,
    total: usize,
    texture: wgpu::Texture,
    view: wgpu::TextureView,
    rows: u32,
    max_rows: u32,
    logged: bool,
}

impl CellBounds {
    pub(crate) fn new(device: &wgpu::Device) -> Self {
        let (texture, view) = make_texture(device, 1);
        Self {
            texels: Vec::new(),
            rmax: Vec::new(),
            unknown_cells: 0,
            valid: false,
            static_len: 0,
            total: 0,
            texture,
            view,
            rows: 1,
            max_rows: device.limits().max_texture_dimension_2d,
            logged: false,
        }
    }

    pub(crate) fn view(&self) -> &wgpu::TextureView {
        &self.view
    }

    /// Bring the boxes up to this frame's rows. `statics` = the static slots, `total` = statics + dynamic
    /// tail, `dirty` = the static slot runs changed since the last prepare (InstanceTable::take_dirty),
    /// `models_dirty` = the model table was written this frame. Returns (texture recreated -> rebuild every
    /// cull bind group, the debug_flags bit to set on every view: CULL_CELLS or 0).
    #[allow(clippy::too_many_arguments)]
    pub(crate) fn prepare(&mut self, device: &wgpu::Device, queue: &wgpu::Queue, on: bool,
                          statics: &[InstanceGpu], total: usize, dirty: &[(u32, u32)],
                          models: &[ModelGpu], models_dirty: bool) -> (bool, u32) {
        if !on || total == 0 {
            self.valid = false;
            return (false, 0);
        }
        let t0 = std::time::Instant::now();
        let mut full = !self.valid;
        if models_dirty || self.rmax.len() != models.len() || full {
            let old_len = self.rmax.len();
            if models.len() < old_len {
                // a slot may now name a row past the table: rebuild (rmax keeps its history)
                full = true;
            } else if models.len() > old_len {
                // slots that named these ids were tagged ALWAYS; bound them now
                full |= self.unknown_cells > 0;
                self.rmax.resize(models.len(), 0.0);
            }
            for (i, m) in models.iter().enumerate() {
                let r = m.bounding_sphere.abs();
                let r = if r.is_finite() { r } else { f32::INFINITY };
                if r > self.rmax[i] {
                    // a slot bounded with the old radius may now poke out of its box
                    full |= i < old_len;
                    self.rmax[i] = r;
                }
            }
        }
        let cells = total.div_ceil(CELL_SLOTS);
        let rows_needed = cells.div_ceil(ROW_CELLS).max(1);
        if rows_needed > self.max_rows as usize {
            self.valid = false;
            return (false, 0);
        }
        let mut recreated = false;
        if rows_needed > self.rows as usize {
            let rows = (rows_needed as u32).max(self.rows * 2).min(self.max_rows);
            let (texture, view) = make_texture(device, rows);
            self.texture = texture;
            self.view = view;
            self.rows = rows;
            recreated = true;
        }
        self.texels.resize(rows_needed * ROW_TEXELS, ALWAYS[0]);
        let static_len = statics.len();
        let mut lo = usize::MAX;
        let mut hi = 0usize;
        let mark = |c: usize, lo: &mut usize, hi: &mut usize| {
            *lo = (*lo).min(c);
            *hi = (*hi).max(c + 1);
        };
        if full {
            mark(0, &mut lo, &mut hi);
            mark(cells.saturating_sub(1), &mut lo, &mut hi);
        } else {
            for &(a, b) in dirty {
                let (a, b) = (a as usize >> CELL_SHIFT, b as usize >> CELL_SHIFT);
                mark(a, &mut lo, &mut hi);
                mark(b, &mut lo, &mut hi);
            }
            if static_len != self.static_len || total != self.total {
                let from = static_len.min(self.static_len) >> CELL_SHIFT;
                mark(from.min(cells.saturating_sub(1)), &mut lo, &mut hi);
                mark(cells.saturating_sub(1), &mut lo, &mut hi);
            }
        }
        // Recompute the cells in [lo, hi): a dirty run list is sparse, but whole-range recompute of a few
        // thousand cells is cheap next to the instance upload that made them dirty.
        let hi = hi.min(cells);
        if lo < hi {
            for c in lo..hi {
                let start = c * CELL_SLOTS;
                let end = (start + CELL_SLOTS).min(total);
                let b = if end > static_len { ALWAYS } else { cell_box(&statics[start..end], &self.rmax, models.len()) };
                self.texels[2 * c] = b[0];
                self.texels[2 * c + 1] = b[1];
            }
            // ALWAYS cells inside the static region = a slot with an unknown model or a non-finite row
            self.unknown_cells = (0..cells.min(static_len / CELL_SLOTS))
                .filter(|&c| self.texels[2 * c][3] == TAG_ALWAYS)
                .count();
        }
        // Cells past this frame's rows: never read (idx >= instance_count), keep them neutral.
        for t in self.texels[cells * 2..].chunks_mut(2) {
            t[0] = ALWAYS[0];
            t[1] = ALWAYS[1];
        }
        let (up_lo, up_hi) = if recreated { (0, rows_needed) } else if lo < hi { (lo / ROW_CELLS, hi.div_ceil(ROW_CELLS)) } else { (0, 0) };
        if up_hi > up_lo {
            let data = &self.texels[up_lo * ROW_TEXELS..up_hi * ROW_TEXELS];
            crate::upload_stats::add(crate::upload_stats::Kind::Tables, std::mem::size_of_val(data));
            queue.write_texture(
                wgpu::TexelCopyTextureInfo {
                    texture: &self.texture,
                    mip_level: 0,
                    origin: wgpu::Origin3d { x: 0, y: up_lo as u32, z: 0 },
                    aspect: wgpu::TextureAspect::All,
                },
                bytemuck::cast_slice(data),
                wgpu::TexelCopyBufferLayout {
                    offset: 0,
                    bytes_per_row: Some((ROW_TEXELS * 16) as u32),
                    rows_per_image: Some((up_hi - up_lo) as u32),
                },
                wgpu::Extent3d { width: ROW_TEXELS as u32, height: (up_hi - up_lo) as u32, depth_or_array_layers: 1 },
            );
        }
        self.static_len = static_len;
        self.total = total;
        self.valid = true;
        if full && !self.logged && static_len > 1000 {
            self.logged = true;
            let mut tested = 0usize;
            let mut empty = 0usize;
            let mut diag: Vec<f32> = Vec::new();
            for c in 0..cells {
                let b = self.texels[2 * c];
                if b[3] == TAG_TEST {
                    tested += 1;
                    let e = self.texels[2 * c + 1];
                    diag.push((e[0] * e[0] + e[1] * e[1] + e[2] * e[2]).sqrt());
                } else if b[3] == TAG_EMPTY {
                    empty += 1;
                }
            }
            diag.sort_by(f32::total_cmp);
            let q = |f: f64| diag.get(((diag.len() as f64 - 1.0) * f).round() as usize).copied().unwrap_or(0.0);
            eprintln!("[wgr] CULL-CELLS: {cells} cells of {CELL_SLOTS} slots ({static_len} static + {} dynamic): {tested} boxed, \
                       {empty} empty, {} always ({} unknown model); half-diagonal m p10 {:.0} p50 {:.0} p90 {:.0} max {:.0}; \
                       rebuilt in {:.2} ms",
                      total - static_len, cells - tested - empty, self.unknown_cells, q(0.1), q(0.5), q(0.9), q(1.0),
                      t0.elapsed().as_secs_f64() * 1e3);
        }
        (recreated, CULL_CELLS | if verify() { CULL_CELLS_VERIFY } else { 0 })
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use super::super::cull::{CullParamsGpu, InstanceGpu};
    use bytemuck::Zeroable;

    fn inst(model: u32, c: [f32; 3], scale: f32) -> InstanceGpu {
        let mut i = InstanceGpu::zeroed();
        i.model = model;
        i.center = [c[0], c[1], c[2], scale];
        i
    }

    #[test]
    fn box_holds_every_sphere_and_tags_the_unknowable() {
        let rmax = [2.0f32, 5.0];
        let rows = [inst(0, [100.0, 10.0, 200.0], 1.5), inst(1, [130.0, 12.0, 190.0], 1.0), inst(INVALID_MODEL, [9e9, 0.0, 0.0], 1.0)];
        let b = cell_box(&rows, &rmax, 2);
        assert_eq!(b[0][3], TAG_TEST);
        for (r, rad) in [(&rows[0], 3.0f32), (&rows[1], 5.0)] {
            for k in 0..3 {
                assert!(r.center[k] - rad >= b[0][k] - b[1][k]);
                assert!(r.center[k] + rad <= b[0][k] + b[1][k]);
            }
        }
        assert_eq!(cell_box(&[inst(2, [0.0; 3], 1.0)], &rmax, 2)[0][3], TAG_ALWAYS);
        assert_eq!(cell_box(&[inst(0, [f32::NAN, 0.0, 0.0], 1.0)], &rmax, 2)[0][3], TAG_ALWAYS);
        assert_eq!(cell_box(&[inst(INVALID_MODEL, [0.0; 3], 1.0)], &rmax, 2)[0][3], TAG_EMPTY);
        let mut conform = inst(0, [0.0; 3], 1.0);
        conform.cull_radius = 40.0f32.to_bits();
        let b = cell_box(&[conform], &rmax, 2);
        assert!(b[1][0] >= 40.0);
    }

    /// A skipped cell must hold only instances classify's frustum/distance tests reject. Random cells against
    /// random perspective views: every instance of a skipped cell is outside a plane or beyond the distance.
    #[test]
    #[allow(deprecated)]
    fn a_skipped_cell_holds_no_survivor() {
        use glam::{Mat4, Vec3};
        let mut seed = 0x1234_5678u32;
        let mut rnd = || {
            seed ^= seed << 13;
            seed ^= seed >> 17;
            seed ^= seed << 5;
            seed as f32 / u32::MAX as f32
        };
        let rmax = [1.0f32, 4.0, 12.0];
        let mut skipped_cells = 0;
        for _view in 0..64 {
            let cam = Vec3::new(rnd() * 12000.0, rnd() * 300.0, rnd() * 12000.0);
            let dir = Vec3::new(rnd() - 0.5, (rnd() - 0.5) * 0.4, rnd() - 0.5).normalize();
            let view = Mat4::look_at_rh(Vec3::ZERO, dir, Vec3::Y);
            let proj = Mat4::perspective_rh(1.0, 16.0 / 9.0, 0.5, 4000.0);
            let mut p = CullParamsGpu::zeroed();
            p.frustum = super::super::cull::frustum_planes(proj * view);
            p.cam_pos = [cam.x, cam.y, cam.z, 0.0];
            p.objects_z2 = 1500.0 * 1500.0;
            for _cell in 0..64 {
                let base = cam + Vec3::new(rnd() - 0.5, (rnd() - 0.5) * 0.1, rnd() - 0.5) * 6000.0;
                let rows: Vec<InstanceGpu> = (0..CELL_SLOTS)
                    .map(|_| inst((rnd() * 2.99) as u32, (base + Vec3::new(rnd(), rnd(), rnd()) * 60.0).into(), 0.5 + rnd()))
                    .collect();
                let b = cell_box(&rows, &rmax, rmax.len());
                if !cell_skips(b, &p) {
                    continue;
                }
                skipped_cells += 1;
                for r in &rows {
                    let radius = rmax[r.model as usize] * r.center[3];
                    let rel = Vec3::new(r.center[0] - cam.x, r.center[1] - cam.y, r.center[2] - cam.z);
                    let mut d2 = rel.length_squared();
                    if radius * radius > d2 * 0.0625 {
                        let dn = (d2.sqrt() - radius).max(0.0);
                        d2 = dn * dn;
                    }
                    let outside = p.frustum.iter().any(|q| q[0] * rel.x + q[1] * rel.y + q[2] * rel.z + q[3] < -radius);
                    assert!(d2 > p.objects_z2 || outside, "a skipped cell held a survivor");
                }
            }
        }
        assert!(skipped_cells > 100, "the test never exercised a skip ({skipped_cells})");
    }
}
