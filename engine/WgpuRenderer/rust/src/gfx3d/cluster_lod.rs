//! CLUSTER-LOD: per-cluster LOD for static, high-poly, opaque retained models
//! (docs/handover/CLUSTER-LOD-STATIC.md).
//!
//! The engine builds a cluster DAG of a model's finest registered level at registration
//! (engine/MeshletLod over meshoptimizer's clusterlod) and registers every cluster as one more
//! ordinary section of the model: same material row, same geometry pool, same instanced indirect
//! draws. Nothing in the LOD table references those sections. This table holds what the cull needs
//! to choose among them -- per cluster a culling sphere and the two error spheres of the DAG cut --
//! in a texture (`cull.wgsl` binding 13), because every cull layout already holds the 8 storage
//! buffers the baseline adapter allows.
//!
//! Default OFF since 2026-11-17 (was on 11-08..11-17; it cost 14-25 s of world load for ~0 net GPU);
//! default ON again since 2026-11-18 (Grove forests 3x GPU without it); WGR_CLUSTER_LOD=0 turns it off;
//! WGR_CLUSTER_LOD_PX sets the error budget in pixels of the render target (default 1).

use crate::ffi::WgrModelCluster;

/// Texels per texture row; mirrors CLUSTER_TEX_W in cull.wgsl.
pub const CLUSTER_TEX_WIDTH: u32 = 1024;
/// Texels per cluster (sphere, self sphere, parent sphere, errors); the header takes one more.
pub const TEXELS_PER_CLUSTER: usize = 4;
/// An error at or above this is "never replaced" (a terminal group of the DAG).
pub const TERMINAL_ERROR: f32 = 1.0e30;

pub fn enabled() -> bool {
    static ON: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    *ON.get_or_init(|| std::env::var("WGR_CLUSTER_LOD").as_deref() != Ok("0"))
}

/// Whether the cut is taken THIS frame. WGR_CLUSTER_LOD is read once at start for building the
/// DAGs (enabled()), and polled here once per frame for the cut, so a capture can flip it with
/// POSEIDON_SHOT_SETENV and photograph on/off at the same pose in one launch (the development guidelines 1e2).
/// Flipped off, the image is exactly the switch-off image: no view takes the cut.
pub fn cut_active() -> bool {
    std::env::var("WGR_CLUSTER_LOD").as_deref() != Ok("0")
}

/// The error budget in render-target pixels (WGR_CLUSTER_LOD_PX, default 1, clamped 0.05..8).
pub fn budget_px() -> f32 {
    static PX: std::sync::OnceLock<f32> = std::sync::OnceLock::new();
    *PX.get_or_init(|| {
        std::env::var("WGR_CLUSTER_LOD_PX").ok().and_then(|v| v.parse::<f32>().ok())
            .filter(|v| v.is_finite()).unwrap_or(1.0).clamp(0.05, 8.0)
    })
}

/// GROVE-OPAQUE: the factor a sun-shadow view multiplies the main view's `cluster_px_scale` by, so it
/// takes the cut too, measured from the main camera (a shadow view's `cam_pos` is the eye) with a
/// budget of WGR_CLUSTER_LOD_SHADOW_PX pixels (default 4, clamped 0.25..32; 0 = off: LOD 0 whole, as
/// before -- which a tree whose only near level is a DAG cannot afford). Only foliage DAGs (header bit,
/// model_texels) take it unless WGR_CLUSTER_LOD_SHADOW_ALL=1 (shadow_all). Polled per frame
/// (POSEIDON_SHOT_SETENV can flip it). Solstice bounds a shadow view's error by what the camera sees
/// of it the same way (its PassView::seen_from), with the distance to the shadow's line; the eye
/// distance used here ignores how far the shadow falls from its caster.
pub fn shadow_factor() -> f32 {
    let px = std::env::var("WGR_CLUSTER_LOD_SHADOW_PX").ok().and_then(|v| v.parse::<f32>().ok()).unwrap_or(4.0);
    if !px.is_finite() || px <= 0.0 {
        return 0.0;
    }
    budget_px() / px.clamp(0.25, 32.0)
}

/// GROVE-CASCADE: sun cascade c's pixel budget is WGR_CLUSTER_LOD_SHADOW_PX times this to the power c
/// (default 3, about the texel growth from one cascade to the next; 1 = every cascade alike).
pub fn shadow_cascade_step() -> f32 {
    static V: std::sync::OnceLock<f32> = std::sync::OnceLock::new();
    *V.get_or_init(|| {
        let s = std::env::var("WGR_CLUSTER_LOD_SHADOW_STEP").ok().and_then(|v| v.parse::<f32>().ok()).unwrap_or(3.0);
        if s.is_finite() { s.clamp(1.0, 16.0) } else { 3.0 }
    })
}

/// GROVE-OPAQUE: every DAG, not only foliage ones, takes the cut in sun-shadow views.
pub fn shadow_all() -> bool {
    std::env::var("WGR_CLUSTER_LOD_SHADOW_ALL").as_deref() == Ok("1")
}

/// `cluster_px_scale` for a perspective projection: projected pixels of one metre at distance
/// one metre, over the budget. `proj_yy` = proj[1][1] (cot of half the vertical FOV).
pub fn px_scale(proj_yy: f32, height_px: f32) -> f32 {
    if !enabled() || !cut_active() || !proj_yy.is_finite() || proj_yy <= 0.0 || height_px <= 0.0 {
        return 0.0;
    }
    proj_yy * 0.5 * height_px / budget_px()
}

/// The texels of one model's DAG: a header (first global section, cluster count) and four texels
/// per cluster. `section_base` is the global index of the model's section 0. Clusters naming a
/// section outside the model, or with non-finite data, refuse the whole DAG (None).
pub fn model_texels(section_base: u32, model_sections: u32, clusters: &[WgrModelCluster]) -> Option<Vec<[f32; 4]>> {
    if clusters.is_empty() {
        return None;
    }
    // The cut walks clusters as ONE contiguous run of global sections, in cluster order.
    let first = clusters[0].section;
    for (i, c) in clusters.iter().enumerate() {
        if c.section != first + i as u32 || c.section >= model_sections {
            return None;
        }
        let finite = c.sphere.iter().chain(&c.self_bounds).chain(&c.parent_bounds).all(|v| v.is_finite())
            && c.self_error.is_finite() && !c.parent_error.is_nan();
        if !finite || c.sphere[3] < 0.0 || c.self_bounds[3] < 0.0 || c.parent_bounds[3] < 0.0 {
            return None;
        }
    }
    let bands = level_bands(clusters);
    let mut texels = Vec::with_capacity(1 + clusters.len() * TEXELS_PER_CLUSTER + bands.len() * TEXELS_PER_BAND);
    texels.push([
        f32::from_bits(section_base + first),
        f32::from_bits(clusters.len() as u32),
        f32::from_bits(bands.len() as u32),
        // GROVE-OPAQUE: bit 0 = a foliage DAG (its clusters' flags bit 0), which sun-shadow views cut
        // by default (shadow_factor); other DAGs keep LOD 0 whole there unless WGR_CLUSTER_LOD_SHADOW_ALL=1.
        f32::from_bits(u32::from(clusters.iter().any(|c| c.flags & 1 != 0))),
    ]);
    for c in clusters {
        texels.push(c.sphere);
        texels.push(c.self_bounds);
        texels.push(c.parent_bounds);
        texels.push([c.self_error, c.parent_error.min(TERMINAL_ERROR), 0.0, 0.0]);
    }
    let closed = band_closes(clusters, &bands);
    for (b, &close) in bands.iter().zip(&closed) {
        let count = b.count | (u32::from(close && root_test()) << 31);
        texels.push([f32::from_bits(b.first), f32::from_bits(count), b.max_parent_error, b.min_self_error]);
        texels.push(b.sphere);
    }
    if !bands.is_empty() {
        for c in chunks(clusters) {
            texels.push([c.max_parent_error, c.min_self_error, 0.0, 0.0]);
            texels.push(c.error_sphere);
            texels.push(c.cull_sphere);
        }
    }
    Some(texels)
}

/// Clusters per chunk (GROVE-CULL): the stride of cull.wgsl's cooperative walk, so one chunk is one
/// iteration of the workgroup's loop and its test is uniform across the workgroup.
pub const CHUNK_CLUSTERS: usize = 64;
/// Texels per chunk: (max parent error, min self error, -, -), a sphere holding every self and parent
/// error sphere of the chunk, and one holding every culling sphere.
pub const TEXELS_PER_CHUNK: usize = 3;

/// The bounds of 64 consecutive clusters (index / 64), written after the level bands of a DAG that has
/// bands. cull.wgsl skips a whole chunk when its bound proves cluster_admit rejects every cluster of it:
/// the band's cut test, plus the frustum (and in the colour view the Hi-Z) on the culling sphere.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct Chunk {
    pub max_parent_error: f32,
    pub min_self_error: f32,
    pub error_sphere: [f32; 4],
    pub cull_sphere: [f32; 4],
}

pub fn chunks(clusters: &[WgrModelCluster]) -> Vec<Chunk> {
    clusters
        .chunks(CHUNK_CLUSTERS)
        .map(|run| {
            let err: Vec<[f32; 4]> = run.iter().flat_map(|c| [c.self_bounds, c.parent_bounds]).collect();
            let cull: Vec<[f32; 4]> = run.iter().map(|c| c.sphere).collect();
            Chunk {
                max_parent_error: run.iter().map(|c| c.parent_error.min(TERMINAL_ERROR)).fold(0.0, f32::max),
                min_self_error: run.iter().map(|c| c.self_error).fold(f32::MAX, f32::min),
                error_sphere: enclose(&err),
                cull_sphere: enclose(&cull),
            }
        })
        .collect()
}

/// Texels per level band (GROVE-OPAQUE): (first cluster, count, max parent error, min self error) and
/// a model-space sphere holding every self and parent error sphere of the band.
pub const TEXELS_PER_BAND: usize = 2;

/// One contiguous run of clusters of one DAG level (WgrModelCluster::_pad[0], set by
/// ClusterLodBuild, which orders clusters by it). cull.wgsl walk_span skips a whole band when even
/// its bound says no cluster of it can be on the cut: every parent error fine enough from the
/// band sphere's nearest point (a finer level), or every self error too coarse from its farthest
/// (a coarser one). Exact: it only skips clusters cluster_admit would reject.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct Band {
    pub first: u32,
    pub count: u32,
    pub max_parent_error: f32,
    pub min_self_error: f32,
    pub sphere: [f32; 4],
}

fn enclose(spheres: &[[f32; 4]]) -> [f32; 4] {
    let mut lo = [f32::MAX; 3];
    let mut hi = [f32::MIN; 3];
    for s in spheres {
        for a in 0..3 {
            lo[a] = lo[a].min(s[a] - s[3]);
            hi[a] = hi[a].max(s[a] + s[3]);
        }
    }
    let c = [0.5 * (lo[0] + hi[0]), 0.5 * (lo[1] + hi[1]), 0.5 * (lo[2] + hi[2])];
    let r = spheres
        .iter()
        .map(|s| ((s[0] - c[0]).powi(2) + (s[1] - c[1]).powi(2) + (s[2] - c[2]).powi(2)).sqrt() + s[3])
        .fold(0.0f32, f32::max);
    [c[0], c[1], c[2], r * 1.0001 + 1.0e-4]
}

/// GROVE-INVISIBLE 3 (WGR_CLUSTER_ROOT_TEST=1, default OFF: exact but no measurable gain, 4 reps): cull.wgsl cluster_band_range may stop at a band
/// whose bound proves every parent error is under budget ("finer replaced") when that band CLOSES the walk:
/// every cluster of every later (finer) band has a finite parent error no larger than the band's max and a
/// parent sphere inside the band's sphere. Its projected parent error is then at most the band bound's (a
/// smaller error over a nearer-or-equal surface distance), so cluster_admit rejects it too and the walk would
/// find nothing there. Checked here per DAG, so it does not rest on how the DAG was built.
pub fn root_test() -> bool {
    static V: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    *V.get_or_init(|| std::env::var("WGR_CLUSTER_ROOT_TEST").map(|v| v.trim() == "1").unwrap_or(false))
}

pub fn band_closes(clusters: &[WgrModelCluster], bands: &[Band]) -> Vec<bool> {
    bands
        .iter()
        .enumerate()
        .map(|(i, b)| {
            let s = b.sphere;
            b.max_parent_error < TERMINAL_ERROR && bands[i + 1..].iter().all(|later| {
                clusters[later.first as usize..(later.first + later.count) as usize].iter().all(|c| {
                    let p = c.parent_bounds;
                    let d = ((p[0] - s[0]).powi(2) + (p[1] - s[1]).powi(2) + (p[2] - s[2]).powi(2)).sqrt();
                    c.parent_error < TERMINAL_ERROR && c.parent_error <= b.max_parent_error && d + p[3] <= s[3]
                })
            })
        })
        .collect()
}

/// The level bands of a DAG, or none when any cluster carries no level (an older engine).
pub fn level_bands(clusters: &[WgrModelCluster]) -> Vec<Band> {
    if clusters.iter().any(|c| c._pad[0] == 0) {
        return Vec::new();
    }
    let mut bands = Vec::new();
    let mut start = 0usize;
    while start < clusters.len() {
        let level = clusters[start]._pad[0];
        let mut end = start + 1;
        while end < clusters.len() && clusters[end]._pad[0] == level {
            end += 1;
        }
        let run = &clusters[start..end];
        let spheres: Vec<[f32; 4]> = run.iter().flat_map(|c| [c.self_bounds, c.parent_bounds]).collect();
        bands.push(Band {
            first: start as u32,
            count: (end - start) as u32,
            max_parent_error: run.iter().map(|c| c.parent_error.min(TERMINAL_ERROR)).fold(0.0, f32::max),
            min_self_error: run.iter().map(|c| c.self_error).fold(f32::MAX, f32::min),
            sphere: enclose(&spheres),
        });
        start = end;
    }
    bands
}

pub struct ClusterLodTable {
    texels: Vec<[f32; 4]>,
    dirty: Option<(usize, usize)>,
    texture: wgpu::Texture,
    view: wgpu::TextureView,
    rows: u32,
    max_rows: u32,
    pub models: u32,
    pub clusters: u64,
    refused_logged: bool,
}

fn make_texture(device: &wgpu::Device, rows: u32) -> (wgpu::Texture, wgpu::TextureView) {
    let texture = device.create_texture(&wgpu::TextureDescriptor {
        label: Some("wgr_cluster_lod_meta"),
        size: wgpu::Extent3d { width: CLUSTER_TEX_WIDTH, height: rows.max(1), depth_or_array_layers: 1 },
        mip_level_count: 1,
        sample_count: 1,
        dimension: wgpu::TextureDimension::D2,
        // Uint, not Float: the header texel carries u32 section indices as raw bits, which as f32
        // are denormals -- and a float texture load may flush denormals to zero on some drivers.
        // The shader bitcasts the sphere/error texels back to f32 (exact).
        format: wgpu::TextureFormat::Rgba32Uint,
        usage: wgpu::TextureUsages::TEXTURE_BINDING | wgpu::TextureUsages::COPY_DST,
        view_formats: &[],
    });
    let view = texture.create_view(&wgpu::TextureViewDescriptor::default());
    (texture, view)
}

impl ClusterLodTable {
    pub fn new(device: &wgpu::Device) -> Self {
        let (texture, view) = make_texture(device, 1);
        Self {
            texels: Vec::new(),
            dirty: None,
            texture,
            view,
            rows: 1,
            max_rows: device.limits().max_texture_dimension_2d,
            models: 0,
            clusters: 0,
            refused_logged: false,
        }
    }

    pub fn view(&self) -> &wgpu::TextureView {
        &self.view
    }

    /// Append one model's DAG; returns the ModelGpu::_pad value (header texel + 1), or None when
    /// it does not fit the texture (the model then keeps its ordinary LOD 0).
    pub fn add(&mut self, texels: Vec<[f32; 4]>) -> Option<u32> {
        let base = self.texels.len();
        let end = base + texels.len();
        let rows_needed = end.div_ceil(CLUSTER_TEX_WIDTH as usize) as u64;
        if rows_needed > self.max_rows as u64 || end as u64 >= u32::MAX as u64 {
            if !self.refused_logged {
                self.refused_logged = true;
                eprintln!("[wgr] CLUSTER-LOD table full ({} texels); further models keep their LOD 0", base);
            }
            return None;
        }
        self.clusters += u64::from(texels[0][1].to_bits());
        self.models += 1;
        self.texels.extend(texels);
        self.dirty = Some(match self.dirty {
            Some((lo, hi)) => (lo.min(base), hi.max(end)),
            None => (base, end),
        });
        Some(base as u32 + 1)
    }

    /// Upload what changed. True when the texture was recreated (every cull bind must rebuild).
    pub fn prepare(&mut self, device: &wgpu::Device, queue: &wgpu::Queue) -> bool {
        let Some((lo, hi)) = self.dirty.take() else { return false };
        let rows_needed = (self.texels.len().div_ceil(CLUSTER_TEX_WIDTH as usize) as u32).max(1);
        let mut recreated = false;
        let (lo, hi) = if rows_needed > self.rows {
            // Grow geometrically so a streaming world does not rebuild the binds per model.
            let rows = rows_needed.max(self.rows * 2).min(self.max_rows);
            let (texture, view) = make_texture(device, rows);
            self.texture = texture;
            self.view = view;
            self.rows = rows;
            recreated = true;
            (0, self.texels.len())
        } else {
            (lo, hi)
        };
        // Whole rows from the first dirty row to the last; the tail of the last row is padded.
        let w = CLUSTER_TEX_WIDTH as usize;
        let row_lo = lo / w;
        let row_hi = hi.div_ceil(w);
        if row_hi <= row_lo {
            return recreated;
        }
        let mut data = vec![[0.0f32; 4]; (row_hi - row_lo) * w];
        let src_end = (row_hi * w).min(self.texels.len());
        if src_end > row_lo * w {
            data[..src_end - row_lo * w].copy_from_slice(&self.texels[row_lo * w..src_end]);
        }
        queue.write_texture(
            wgpu::TexelCopyTextureInfo {
                texture: &self.texture,
                mip_level: 0,
                origin: wgpu::Origin3d { x: 0, y: row_lo as u32, z: 0 },
                aspect: wgpu::TextureAspect::All,
            },
            bytemuck::cast_slice(&data),
            wgpu::TexelCopyBufferLayout {
                offset: 0,
                bytes_per_row: Some(CLUSTER_TEX_WIDTH * 16),
                rows_per_image: Some((row_hi - row_lo) as u32),
            },
            wgpu::Extent3d { width: CLUSTER_TEX_WIDTH, height: (row_hi - row_lo) as u32, depth_or_array_layers: 1 },
        );
        recreated
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn cluster(section: u32) -> WgrModelCluster {
        WgrModelCluster {
            section,
            flags: 0,
            _pad: [0; 2],
            sphere: [1.0, 2.0, 3.0, 0.5],
            self_bounds: [1.0, 2.0, 3.0, 0.6],
            parent_bounds: [1.0, 2.0, 3.0, 0.9],
            self_error: 0.0,
            parent_error: 0.01,
            _pad1: [0.0; 2],
        }
    }

    #[test]
    fn texels_are_header_then_four_per_cluster() {
        let t = model_texels(100, 10, &[cluster(4), cluster(5)]).unwrap();
        assert_eq!(t.len(), 1 + 2 * TEXELS_PER_CLUSTER);
        assert_eq!(t[0][0].to_bits(), 104);
        assert_eq!(t[0][1].to_bits(), 2);
        assert_eq!(t[1], [1.0, 2.0, 3.0, 0.5]);
        assert_eq!(t[4], [0.0, 0.01, 0.0, 0.0]);
    }

    #[test]
    fn non_contiguous_or_foreign_sections_refuse_the_dag() {
        assert!(model_texels(0, 10, &[cluster(4), cluster(6)]).is_none());
        assert!(model_texels(0, 5, &[cluster(4), cluster(5)]).is_none());
        let mut bad = cluster(0);
        bad.sphere[0] = f32::NAN;
        assert!(model_texels(0, 5, &[bad]).is_none());
        assert!(model_texels(0, 5, &[]).is_none());
    }

    #[test]
    fn a_band_closes_only_over_smaller_contained_finite_parents() {
        let mut cs: Vec<WgrModelCluster> = (0..4).map(|i| cluster(i)).collect();
        for (i, c) in cs.iter_mut().enumerate() {
            c._pad[0] = if i < 2 { 2 } else { 1 };
            c.parent_error = if i < 2 { 0.5 } else { 0.2 };
            c.parent_bounds = if i < 2 { [0.0, 0.0, 0.0, 4.0] } else { [1.0, 0.0, 0.0, 1.0] };
        }
        assert_eq!(band_closes(&cs, &level_bands(&cs)), vec![true, true], "the last band closes trivially");
        cs[3].parent_error = 0.6;
        assert_eq!(band_closes(&cs, &level_bands(&cs))[0], false, "a larger later error");
        cs[3].parent_error = 0.2;
        cs[3].parent_bounds = [3.5, 0.0, 0.0, 1.0];
        assert_eq!(band_closes(&cs, &level_bands(&cs))[0], false, "a later sphere outside");
        cs[3].parent_bounds = [1.0, 0.0, 0.0, 1.0];
        cs[2].parent_error = f32::MAX;
        assert_eq!(band_closes(&cs, &level_bands(&cs)), vec![false, false], "a terminal cluster never closes");
    }

    #[test]
    fn level_bands_bound_every_cluster_of_their_run() {
        let mut cs: Vec<WgrModelCluster> = (0..5).map(|i| cluster(i)).collect();
        for (i, c) in cs.iter_mut().enumerate() {
            c._pad[0] = if i < 2 { 3 } else { 1 };
            c.self_error = 0.1 * i as f32;
            c.parent_error = 0.2 + 0.1 * i as f32;
            c.parent_bounds = [i as f32, 0.0, 0.0, 0.5];
        }
        let bands = level_bands(&cs);
        assert_eq!(bands.len(), 2);
        assert_eq!((bands[0].first, bands[0].count, bands[1].first, bands[1].count), (0, 2, 2, 3));
        assert!((bands[1].max_parent_error - 0.6).abs() < 1e-6);
        assert!((bands[1].min_self_error - 0.2).abs() < 1e-6);
        for (b, run) in [(bands[0], &cs[0..2]), (bands[1], &cs[2..5])] {
            for c in run {
                for s in [c.self_bounds, c.parent_bounds] {
                    let d = ((s[0] - b.sphere[0]).powi(2) + (s[1] - b.sphere[1]).powi(2) + (s[2] - b.sphere[2]).powi(2)).sqrt();
                    assert!(d + s[3] <= b.sphere[3]);
                }
            }
        }
        let t = model_texels(0, 5, &cs).unwrap();
        assert_eq!(t.len(), 1 + 5 * TEXELS_PER_CLUSTER + 2 * TEXELS_PER_BAND + TEXELS_PER_CHUNK);
        assert_eq!(t[0][2].to_bits(), 2);
        // a cluster without a level (an older engine) turns the bands off
        cs[3]._pad[0] = 0;
        assert!(level_bands(&cs).is_empty());
    }

    #[test]
    fn terminal_errors_are_clamped_finite() {
        let mut c = cluster(0);
        c.parent_error = f32::INFINITY;
        let t = model_texels(0, 1, &[c]).unwrap();
        assert_eq!(t[4][1], TERMINAL_ERROR);
    }

    #[test]
    fn chunks_bound_every_cluster_of_their_64() {
        let cs: Vec<WgrModelCluster> = (0..130u32)
            .map(|i| {
                let mut c = cluster(i);
                c._pad[0] = 1 + i / 100;
                c.sphere = [i as f32, 0.0, 0.0, 0.5];
                c.self_bounds = [i as f32, 1.0, 0.0, 0.25];
                c.parent_bounds = [i as f32, -1.0, 0.0, 2.0];
                c.self_error = 0.1 + i as f32 * 0.01;
                c.parent_error = 0.5 + i as f32 * 0.01;
                c
            })
            .collect();
        let ch = chunks(&cs);
        assert_eq!(ch.len(), 3);
        let t = model_texels(0, 130, &cs).unwrap();
        let bands = level_bands(&cs).len();
        assert_eq!(t.len(), 1 + 130 * TEXELS_PER_CLUSTER + bands * TEXELS_PER_BAND + 3 * TEXELS_PER_CHUNK);
        for (k, c) in ch.iter().enumerate() {
            let run = &cs[k * CHUNK_CLUSTERS..((k + 1) * CHUNK_CLUSTERS).min(cs.len())];
            let inside = |big: [f32; 4], s: [f32; 4]| {
                ((big[0] - s[0]).powi(2) + (big[1] - s[1]).powi(2) + (big[2] - s[2]).powi(2)).sqrt() + s[3] <= big[3]
            };
            for x in run {
                assert!(inside(c.cull_sphere, x.sphere));
                assert!(inside(c.error_sphere, x.self_bounds) && inside(c.error_sphere, x.parent_bounds));
                assert!(c.min_self_error <= x.self_error && c.max_parent_error >= x.parent_error);
            }
        }
    }
}
