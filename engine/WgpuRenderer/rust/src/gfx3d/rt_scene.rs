// HW-RT phase 1 (crate::rt): the acceleration structures of the scene around the camera.
//
// * One BLAS per retained MODEL (its LOD 0, the opaque sections only, read in place from the shared
//   geometry pool, which carries BLAS_INPUT while RT is active). Built lazily the first time an
//   instance of the model comes near the camera, under a per-frame build budget; kept in an LRU
//   cache under a memory budget. Skinned meshes, cutout (leaf) sections, decal LODs, canopy/forest
//   instances and terrain-conformed instances are left out (their pool vertices are not what is
//   drawn, or alpha decides their shape).
// * One BLAS for a terrain patch around the camera (a heightfield grid at the heightmap's spacing),
//   rebuilt when the camera has moved a quarter of the patch.
// * One TLAS, rebuilt every frame, of the instances nearest the camera (radius and count budgets).
//   Its space is the main camera's VIEW space -- camera-relative and rotated, exactly the space of the
//   linear-Z chain the screen passes reconstruct -- so a consumer starts rays from a reconstructed
//   view position with no matrix at all.
//
// Nothing here runs unless RT is active AND a consumer asked for the scene this frame (rt_shadow, or
// WGR_RT_SCENE=1 to build it with no consumer, for the memory/time readout).
//
// Budgets (runtime tunables, so the dev panel/SQF can move them):
//   WGR_RT_RADIUS        instance radius around the camera, m (default 90)
//   WGR_RT_MAX_INSTANCES TLAS instance cap (default 4096)
//   WGR_RT_BLAS_PER_FRAME new BLAS per frame (default 24)
//   WGR_RT_BLAS_TRIS_FRAME triangles of new BLAS per frame (default 300000)
//   WGR_RT_MEM_MB        BLAS cache budget, MB (default 384)
//   WGR_RT_TERRAIN       1 = build the terrain patch BLAS (default 1)
//   WGR_RT_TERRAIN_HALF  half size of the terrain patch, m (default 96)

use super::{Gfx3d, MeshKey};
use rustc_hash::{FxHashMap, FxHashSet};
use slotmap::{Key, KeyData};

const VERT_STRIDE: u64 = std::mem::size_of::<crate::ffi::WgrMeshVertex>() as u64;
/// Instance flags that keep an instance out (WgrInstanceFlags): canopy bush/tree/forest, private
/// main-camera page, forest proxies, grounded bushes, forest own-trees.
const EXCLUDED_FLAGS: u32 = 1 | 2 | 4 | 32 | 512 | 1024 | 2048;
/// With alpha-tested geometry (WGR_RT_ALPHA, default 1): bushes, trees and grounded bushes come in
/// (their leaves are tested against their texture in the ray query), and so do individual ClipLand
/// plants (conform mode 2: their pool pose is the undeformed model on a flat foot).
const EXCLUDED_FLAGS_ALPHA: u32 = 32 | 2048;

/// HW-RT 1.5: alpha-tested (cutout) sections enter the BLAS as NON-opaque geometry, tested in the
/// ray query's candidate loop. Runtime tunable; read when a model's BLAS is made.
pub(crate) fn alpha_mode() -> bool {
    knob("WGR_RT_ALPHA", 1.0) >= 0.5
}

fn excluded(r: &super::cull::InstanceGpu, alpha: bool) -> bool {
    let flags = if alpha { EXCLUDED_FLAGS_ALPHA } else { EXCLUDED_FLAGS };
    let conform = r.conform2[2];
    r.flags & flags != 0 || (conform != 0.0 && !(alpha && conform == 2.0))
}

/// One row of the per-geometry material table (`RtScene::geom_buffer`), indexed in a shader by
/// `instance_custom_data + geometry_index`: [first index (pool), base vertex (pool), texture slot |
/// sampler << 16 | cutout << 24, alpha_ref (f32 bits)]. The interface every RT consumer that shades
/// or alpha-tests a hit uses (the closest-hit / any-hit replacement).
pub(crate) type RtGeom = [u32; 4];
pub(crate) const RT_GEOM_CUTOUT: u32 = 1 << 24;
const BLAS_FLAGS: wgpu::AccelerationStructureFlags = wgpu::AccelerationStructureFlags::PREFER_FAST_TRACE;
const TLAS_FLAGS: wgpu::AccelerationStructureFlags = wgpu::AccelerationStructureFlags::PREFER_FAST_BUILD;

struct BlasEntry {
    blas: wgpu::Blas,
    sizes: Vec<wgpu::BlasTriangleGeometrySizeDescriptor>,
    /// (first_vertex, first_index) per geometry, in pool units, for the build.
    ranges: Vec<(u32, u32)>,
    bytes: u64,
    tris: u32,
    built: bool,
    last_used: u64,
    /// Material rows of this BLAS's geometries, in geometry order.
    geoms: Vec<RtGeom>,
    /// Where they sit in the scene's table (= the instances' custom data).
    geom_base: u32,
}

struct TerrainPatch {
    blas: wgpu::Blas,
    vbuf: wgpu::Buffer,
    ibuf: wgpu::Buffer,
    size: wgpu::BlasTriangleGeometrySizeDescriptor,
    /// World position of vertex (0, 0) (patch-local coordinates are relative to it).
    origin: [f64; 3],
    center_xz: [f32; 2],
    bytes: u64,
    tris: u32,
    built: bool,
}

/// GPU timestamps of the two RT regions (build, trace), harvested a few frames late.
struct RtTimers {
    set: wgpu::QuerySet,
    resolve: wgpu::Buffer,
    ring: Vec<(wgpu::Buffer, std::sync::Arc<std::sync::atomic::AtomicU8>)>,
    period_ns: f32,
    slot: usize,
    written: u32,
}

const TS_SLOT_FREE: u8 = 0;
const TS_SLOT_COPIED: u8 = 1;
const TS_SLOT_MAPPING: u8 = 2;
const TS_SLOT_READY: u8 = 3;

#[derive(Default, Clone, Copy)]
pub(crate) struct RtStats {
    pub blas_count: u32,
    pub blas_bytes: u64,
    pub blas_tris: u64,
    pub tlas_instances: u32,
    pub tlas_bytes: u64,
    pub terrain_bytes: u64,
    pub terrain_tris: u32,
    pub built_frame: u32,
    pub built_tris_frame: u32,
    pub evicted_total: u64,
    pub refused_models: u32,
    pub cpu_ms: f32,
    pub gpu_build_ms: f32,
    pub gpu_trace_ms: f32,
    pub scanned: u32,
    /// Near rows left out at the last scan: (excluded flags, terrain-conformed).
    pub skipped_flags: u32,
    pub skipped_conform: u32,
    /// The nearest TLAS instance: (model, view-space translation, BLAS triangles).
    pub nearest: (u32, [f32; 3], u32),
    pub candidates: u32,
    pub skinned: u32,
    pub skinned_tris: u32,
    /// CPU-posed skinned draws offered this frame (rt_posed), before the radius / cap.
    pub posed_offered: u32,
    /// Skin-bake groups seen by 4b, and how many of them 4b dropped (no mesh / count 0 / vertex mismatch).
    pub bake_groups: u32,
    pub bake_dropped: u32,
    /// Gfx3d::rt_char_diag at the last update.
    pub char_diag: [u32; 8],
}

/// A skinned mesh's BLAS, rebuilt each frame from the skin bake's output.
struct SkinBlas {
    blas: wgpu::Blas,
    size: wgpu::BlasTriangleGeometrySizeDescriptor,
    last_used: u64,
}

pub(crate) struct RtScene {
    blas: FxHashMap<u32, BlasEntry>,
    /// Skinned meshes by (mesh handle, occurrence in this frame's bake groups).
    skin_blas: FxHashMap<(u64, u32), SkinBlas>,
    /// Per-geometry material table (see RtGeom), append-only between clears; GPU copy + how much of
    /// it is uploaded; generation bumps when the buffer object changes.
    geom_table: Vec<RtGeom>,
    geom_buf: Option<wgpu::Buffer>,
    geom_uploaded: usize,
    pub(crate) geom_generation: u64,
    /// Models with no opaque LOD-0 geometry in the pool (or too big): never asked again.
    refused: FxHashSet<u32>,
    tlas: Option<wgpu::Tlas>,
    tlas_cap: u32,
    tlas_used: u32,
    tlas_bytes: u64,
    /// The TLAS holds this frame's build (a consumer may bind it).
    tlas_ready: bool,
    candidates: Vec<u32>,
    cand_pos: [f64; 3],
    cand_frame: u64,
    terrain: Option<TerrainPatch>,
    terrain_src: Option<TerrainSrc>,
    frame: u64,
    cam_pos: Vec<[f32; 4]>,
    timers: Option<RtTimers>,
    pub(crate) stats: RtStats,
    last_log: std::time::Instant,
    last_status: std::time::Instant,
    /// Generation of the TLAS object (bumps when it is recreated: bind groups must follow).
    pub(crate) tlas_generation: u64,
    /// The scene was asked for this frame (a consumer or WGR_RT_SCENE=1).
    pub(crate) wanted: bool,
}

/// A copy of the heightfield window the patch was built from: never the whole map.
struct TerrainSrc {
    heights: Vec<f32>,
    w: u32,
    h: u32,
    origin: [f32; 2],
    grid: f32,
    /// Identity of the heightmap it was cut from (data pointer + size), to notice a new upload.
    ident: (usize, usize),
}

fn knob(name: &str, default: f32) -> f32 {
    crate::rt::knob(name, default)
}

/// Acceleration-structure size on this device, from the hal (wgpu itself does not report it).
fn hal_size<A: wgpu::hal::Api>(
    device: &wgpu::Device,
    tris: &[(u32, u32)],
    instances: Option<u32>,
    flags: wgpu::AccelerationStructureFlags,
) -> Option<u64> {
    use wgpu::hal::Device as _;
    let hal = unsafe { device.as_hal::<A>() }?;
    let entries: wgpu::hal::AccelerationStructureEntries<'_, A::Buffer> = match instances {
        Some(count) => wgpu::hal::AccelerationStructureEntries::Instances(wgpu::hal::AccelerationStructureInstances {
            buffer: None,
            offset: 0,
            count,
        }),
        None => wgpu::hal::AccelerationStructureEntries::Triangles(
            tris.iter()
                .map(|&(vertex_count, index_count)| wgpu::hal::AccelerationStructureTriangles {
                    vertex_buffer: None,
                    vertex_format: wgpu::VertexFormat::Float32x3,
                    first_vertex: 0,
                    vertex_count,
                    vertex_stride: VERT_STRIDE,
                    indices: Some(wgpu::hal::AccelerationStructureTriangleIndices {
                        format: wgpu::IndexFormat::Uint32,
                        buffer: None,
                        offset: 0,
                        count: index_count,
                    }),
                    transform: None,
                    flags: wgpu::AccelerationStructureGeometryFlags::OPAQUE,
                })
                .collect(),
        ),
    };
    let sizes = unsafe {
        hal.get_acceleration_structure_build_sizes(&wgpu::hal::GetAccelerationStructureBuildSizesDescriptor {
            entries: &entries,
            flags,
        })
    };
    Some(sizes.acceleration_structure_size)
}

fn as_size(device: &wgpu::Device, tris: &[(u32, u32)], instances: Option<u32>, flags: wgpu::AccelerationStructureFlags) -> u64 {
    let got = match device.adapter_info().backend {
        #[cfg(any(windows, target_os = "linux"))]
        wgpu::Backend::Vulkan => hal_size::<wgpu::hal::api::Vulkan>(device, tris, instances, flags),
        #[cfg(windows)]
        wgpu::Backend::Dx12 => hal_size::<wgpu::hal::api::Dx12>(device, tris, instances, flags),
        _ => None,
    };
    // Fallback estimate: ~64 B per triangle / instance (NVIDIA-typical uncompacted).
    got.unwrap_or_else(|| match instances {
        Some(n) => u64::from(n) * 64 + 4096,
        None => tris.iter().map(|t| u64::from(t.1 / 3) * 64).sum::<u64>() + 4096,
    })
}

/// 3x4 row-major affine of a column-major 4x4.
fn rows3x4(m: &glam::Mat4) -> [f32; 12] {
    let c = m.to_cols_array();
    [c[0], c[4], c[8], c[12], c[1], c[5], c[9], c[13], c[2], c[6], c[10], c[14]]
}

impl RtScene {
    pub(crate) fn new() -> Self {
        let now = std::time::Instant::now();
        Self {
            blas: FxHashMap::default(),
            skin_blas: FxHashMap::default(),
            geom_table: Vec::new(),
            geom_buf: None,
            geom_uploaded: 0,
            geom_generation: 0,
            refused: FxHashSet::default(),
            tlas: None,
            tlas_cap: 0,
            tlas_used: 0,
            tlas_bytes: 0,
            tlas_ready: false,
            candidates: Vec::new(),
            cand_pos: [f64::MAX; 3],
            cand_frame: 0,
            terrain: None,
            terrain_src: None,
            frame: 0,
            cam_pos: Vec::new(),
            timers: None,
            stats: RtStats::default(),
            last_log: now,
            last_status: now,
            tlas_generation: 0,
            wanted: false,
        }
    }

    /// The camera positions (world), parallel to the camera group's cameras.
    pub(crate) fn note_camera(&mut self, index: usize, cam_pos: [f32; 4]) {
        if self.cam_pos.len() <= index {
            self.cam_pos.resize(index + 1, [0.0; 4]);
        }
        self.cam_pos[index] = cam_pos;
    }

    /// Drop every acceleration structure (no consumer any more): memory back, today's state.
    pub(crate) fn clear(&mut self) {
        if self.blas.is_empty() && self.tlas.is_none() && self.terrain.is_none() {
            return;
        }
        self.blas.clear();
        self.skin_blas.clear();
        self.geom_table.clear();
        self.geom_buf = None;
        self.geom_uploaded = 0;
        self.refused.clear();
        self.tlas = None;
        self.tlas_cap = 0;
        self.tlas_used = 0;
        self.tlas_ready = false;
        self.terrain = None;
        self.terrain_src = None;
        self.candidates.clear();
        self.cand_pos = [f64::MAX; 3];
        self.stats = RtStats::default();
        crate::rt::set_status("HW-RT active; no consumer on (WGR_RT_SHADOW=0): no acceleration structures built".into());
    }

    /// The per-geometry material table (RtGeom rows), once it has rows.
    pub(crate) fn geom_buffer(&self) -> Option<&wgpu::Buffer> {
        self.geom_buf.as_ref()
    }

    fn upload_geoms(&mut self, device: &wgpu::Device, queue: &wgpu::Queue) {
        let n = self.geom_table.len();
        if n == 0 || n == self.geom_uploaded {
            return;
        }
        let need = (n * 16) as u64;
        if self.geom_buf.as_ref().is_none_or(|b| b.size() < need) {
            let size = need.next_power_of_two().max(4096);
            self.geom_buf = Some(device.create_buffer(&wgpu::BufferDescriptor {
                label: Some("wgr_rt_geoms"),
                size,
                usage: wgpu::BufferUsages::STORAGE | wgpu::BufferUsages::COPY_DST,
                mapped_at_creation: false,
            }));
            self.geom_uploaded = 0;
            self.geom_generation += 1;
        }
        let from = self.geom_uploaded;
        queue.write_buffer(self.geom_buf.as_ref().unwrap(), (from * 16) as u64, bytemuck::cast_slice(&self.geom_table[from..n]));
        self.geom_uploaded = n;
    }

    /// The frame's TLAS, in the main camera's view space -- only once this frame built it.
    pub(crate) fn tlas(&self) -> Option<&wgpu::Tlas> {
        if self.tlas_ready { self.tlas.as_ref() } else { None }
    }

    /// Lend the terrain heightfield (called by the renderer every frame; copies only the window
    /// the patch needs, and only when the patch must move or the heightmap changed).
    pub(crate) fn note_terrain(&mut self, src: Option<(&[f32], crate::ffi::WgrTerrainParams)>, cam: [f32; 3]) {
        if !self.wanted || knob("WGR_RT_TERRAIN", 1.0) < 0.5 {
            return;
        }
        let Some((heights, p)) = src else { return };
        if p.hm_width == 0 || p.hm_height == 0 || p.terrain_grid <= 0.0 {
            return;
        }
        let ident = (heights.as_ptr() as usize, heights.len());
        // The patch must be the ground the terrain DRAWS. Inside the CDLOD level-0 band before its morph
        // starts, the drawn ground is exactly this heightmap at its own spacing with the same cell split
        // (terrain.wgsl sample_height; see the test patch_matches_the_drawn_ground). Past it the drawn
        // vertices snap toward a coarser lattice, so the patch is kept inside that radius.
        let half = knob("WGR_RT_TERRAIN_HALF", 96.0).clamp(16.0, 512.0).min(unmorphed_half(p.terrain_grid));
        let need = match (&self.terrain, &self.terrain_src) {
            (Some(t), Some(s)) => {
                s.ident != ident
                    || (t.center_xz[0] - cam[0]).abs() > half * 0.25
                    || (t.center_xz[1] - cam[2]).abs() > half * 0.25
            }
            _ => true,
        };
        if !need {
            return;
        }
        let g = p.terrain_grid;
        let (w, h) = (p.hm_width as i64, p.hm_height as i64);
        let ix0 = (((cam[0] - half - p.world_origin.x) / g).floor() as i64).clamp(0, w - 1);
        let ix1 = (((cam[0] + half - p.world_origin.x) / g).ceil() as i64).clamp(0, w - 1);
        let iz0 = (((cam[2] - half - p.world_origin.y) / g).floor() as i64).clamp(0, h - 1);
        let iz1 = (((cam[2] + half - p.world_origin.y) / g).ceil() as i64).clamp(0, h - 1);
        if ix1 <= ix0 || iz1 <= iz0 {
            return;
        }
        let (sw, sh) = ((ix1 - ix0 + 1) as u32, (iz1 - iz0 + 1) as u32);
        let mut out = Vec::with_capacity((sw * sh) as usize);
        for z in iz0..=iz1 {
            let row = (z * w) as usize;
            out.extend_from_slice(&heights[row + ix0 as usize..=row + ix1 as usize]);
        }
        self.terrain_src = Some(TerrainSrc {
            heights: out,
            w: sw,
            h: sh,
            origin: [p.world_origin.x + ix0 as f32 * g, p.world_origin.y + iz0 as f32 * g],
            grid: g,
            ident,
        });
        // Marks the patch for a rebuild at the next update.
        if let Some(t) = &mut self.terrain {
            t.built = false;
            t.center_xz = [f32::MAX, f32::MAX];
        }
    }

    fn ensure_timers(&mut self, device: &wgpu::Device, queue: &wgpu::Queue) {
        if self.timers.is_some() || !device.features().contains(wgpu::Features::TIMESTAMP_QUERY_INSIDE_ENCODERS) {
            return;
        }
        let set = device.create_query_set(&wgpu::QuerySetDescriptor { label: Some("wgr_rt_timers"), ty: wgpu::QueryType::Timestamp, count: 4 });
        let resolve = device.create_buffer(&wgpu::BufferDescriptor {
            label: Some("wgr_rt_timers_resolve"),
            size: 32,
            usage: wgpu::BufferUsages::QUERY_RESOLVE | wgpu::BufferUsages::COPY_SRC,
            mapped_at_creation: false,
        });
        let ring = (0..4)
            .map(|_| {
                (
                    device.create_buffer(&wgpu::BufferDescriptor {
                        label: Some("wgr_rt_timers_read"),
                        size: 32,
                        usage: wgpu::BufferUsages::COPY_DST | wgpu::BufferUsages::MAP_READ,
                        mapped_at_creation: false,
                    }),
                    std::sync::Arc::new(std::sync::atomic::AtomicU8::new(TS_SLOT_FREE)),
                )
            })
            .collect();
        self.timers = Some(RtTimers { set, resolve, ring, period_ns: queue.get_timestamp_period(), slot: 0, written: 0 });
    }

    /// Timestamp `index` (0 build start, 1 build end, 2 trace start, 3 trace end).
    pub(crate) fn timestamp(&mut self, encoder: &mut wgpu::CommandEncoder, index: u32) {
        if let Some(t) = &mut self.timers {
            encoder.write_timestamp(&t.set, index);
            t.written |= 1 << index;
        }
    }

    /// After the frame's last RT timestamp: resolve into a free ring slot.
    pub(crate) fn resolve_timers(&mut self, encoder: &mut wgpu::CommandEncoder) {
        let Some(t) = &mut self.timers else { return };
        if t.written != 0b1111 {
            t.written = 0;
            return;
        }
        t.written = 0;
        let n = t.ring.len();
        for k in 0..n {
            let i = (t.slot + k) % n;
            if t.ring[i].1.load(std::sync::atomic::Ordering::Acquire) == TS_SLOT_FREE {
                encoder.resolve_query_set(&t.set, 0..4, &t.resolve, 0);
                encoder.copy_buffer_to_buffer(&t.resolve, 0, &t.ring[i].0, 0, 32);
                t.ring[i].1.store(TS_SLOT_COPIED, std::sync::atomic::Ordering::Release);
                t.slot = (i + 1) % n;
                return;
            }
        }
    }

    /// Start of a frame (the previous frame is submitted): map copied slots, read ready ones.
    fn harvest_timers(&mut self) {
        let Some(t) = &mut self.timers else { return };
        for (buf, state) in &t.ring {
            match state.load(std::sync::atomic::Ordering::Acquire) {
                TS_SLOT_COPIED => {
                    state.store(TS_SLOT_MAPPING, std::sync::atomic::Ordering::Release);
                    let st = state.clone();
                    buf.slice(..).map_async(wgpu::MapMode::Read, move |r| {
                        st.store(if r.is_ok() { TS_SLOT_READY } else { TS_SLOT_FREE }, std::sync::atomic::Ordering::Release);
                    });
                }
                TS_SLOT_READY => {
                    let v: [u64; 4] = {
                        let data = buf.slice(..).get_mapped_range().expect("mapped");
                        let mut v = [0u64; 4];
                        v.copy_from_slice(bytemuck::cast_slice(&data[..32]));
                        v
                    };
                    buf.unmap();
                    state.store(TS_SLOT_FREE, std::sync::atomic::Ordering::Release);
                    let ms = |a: u64, b: u64| (b.saturating_sub(a) as f64 * f64::from(t.period_ns) * 1e-6) as f32;
                    let (b, tr) = (ms(v[0], v[1]), ms(v[2], v[3]));
                    // Light smoothing: the readout should not flicker.
                    self.stats.gpu_build_ms = if self.stats.gpu_build_ms == 0.0 { b } else { self.stats.gpu_build_ms * 0.8 + b * 0.2 };
                    self.stats.gpu_trace_ms = if self.stats.gpu_trace_ms == 0.0 { tr } else { self.stats.gpu_trace_ms * 0.8 + tr * 0.2 };
                }
                _ => {}
            }
        }
    }

    fn publish_status(&mut self, consumer: &str) {
        let now = std::time::Instant::now();
        let s = self.stats;
        let mb = |b: u64| b as f64 / 1048576.0;
        let text = format!(
            "HW-RT active (EXPERIMENTAL_RAY_QUERY). Consumer: {consumer}\n\
             BLAS: {} models, {:.1} MB, {:.0}k tris (built this frame {} / {:.0}k tris; evicted {}; refused {})\n\
             Terrain patch: {:.1} MB, {} tris\n\
             TLAS: {} instances, {:.2} MB (candidates {} of {} scanned)\n\
             AS total: {:.1} MB\n\
             Skinned (rebuilt each frame): {} meshes, {} tris\n\
             CPU {:.2} ms  |  GPU build {:.3} ms  trace {:.3} ms",
            s.blas_count,
            mb(s.blas_bytes),
            s.blas_tris as f64 / 1000.0,
            s.built_frame,
            s.built_tris_frame as f64 / 1000.0,
            s.evicted_total,
            s.refused_models,
            mb(s.terrain_bytes),
            s.terrain_tris,
            s.tlas_instances,
            mb(s.tlas_bytes),
            s.candidates,
            s.scanned,
            mb(s.blas_bytes + s.tlas_bytes + s.terrain_bytes),
            s.skinned,
            s.skinned_tris,
            s.cpu_ms,
            s.gpu_build_ms,
            s.gpu_trace_ms
        );
        if now.duration_since(self.last_status).as_millis() >= 250 {
            self.last_status = now;
            crate::rt::set_status(text.clone());
        }
        if now.duration_since(self.last_log).as_secs() >= 10 {
            self.last_log = now;
            eprintln!(
                "[wgr] HW-RT scene: blas={} {:.1}MB {}k-tris tlas={} {:.2}MB terrain={:.1}MB as_total={:.1}MB cpu={:.2}ms gpu_build={:.3}ms gpu_trace={:.3}ms skinned={} ({} tris, posed offered {}, bake groups {} dropped {}, diag [palette draws, skinned no-palette, rewritten, all, palette mesh missing, palette no skin, groups from draws, groups at upload] {:?}) refused={} skipped(flags={} conform={}) nearest=model {} at view {:.1},{:.1},{:.1} ({} tris) consumer={consumer}",
                s.blas_count,
                mb(s.blas_bytes),
                s.blas_tris / 1000,
                s.tlas_instances,
                mb(s.tlas_bytes),
                mb(s.terrain_bytes),
                mb(s.blas_bytes + s.tlas_bytes + s.terrain_bytes),
                s.cpu_ms,
                s.gpu_build_ms,
                s.gpu_trace_ms,
                s.skinned,
                s.skinned_tris,
                s.posed_offered,
                s.bake_groups,
                s.bake_dropped,
                s.char_diag,
                s.refused_models,
                s.skipped_flags,
                s.skipped_conform,
                s.nearest.0,
                s.nearest.1[0],
                s.nearest.1[1],
                s.nearest.1[2],
                s.nearest.2
            );
        }
    }
}

impl Gfx3d {
    /// HW-RT: the terrain heightfield for the patch BLAS (see RtScene::note_terrain).
    pub(crate) fn rt_note_terrain(&mut self, src: Option<(&[f32], crate::ffi::WgrTerrainParams)>, camera: usize) {
        if !crate::rt::active() || !self.rt.wanted {
            return;
        }
        let Some(c) = self.rt.cam_pos.get(camera).copied() else { return };
        self.rt.note_terrain(src, [c[0], c[1], c[2]]);
    }

    /// Build this frame's acceleration structures for `camera` (the main scene camera) into
    /// `encoder`. Returns true when a TLAS is ready to bind. `consumer` names who asked (status).
    pub(crate) fn rt_update(
        &mut self,
        device: &wgpu::Device,
        queue: &wgpu::Queue,
        encoder: &mut wgpu::CommandEncoder,
        camera: usize,
        consumer: &str,
    ) -> bool {
        self.rt.tlas_ready = false;
        if !crate::rt::active() || !self.rt.wanted {
            return false;
        }
        let t0 = std::time::Instant::now();
        let Some((_, view)) = self.cam_ssr_mats.get(camera).copied() else { return false };
        let Some(cam) = self.rt.cam_pos.get(camera).copied() else { return false };
        self.rt.frame += 1;
        let frame = self.rt.frame;
        self.rt.ensure_timers(device, queue);
        self.rt.harvest_timers();

        let view_m = glam::Mat4::from_cols_array(&view);
        let cam_d = [f64::from(cam[0]), f64::from(cam[1]), f64::from(cam[2])];
        let radius = knob("WGR_RT_RADIUS", 90.0).clamp(5.0, 2000.0);
        let max_inst = (knob("WGR_RT_MAX_INSTANCES", 4096.0) as u32).clamp(16, 1 << 20);
        let blas_per_frame = (knob("WGR_RT_BLAS_PER_FRAME", 24.0) as u32).max(1);
        let tris_per_frame = (knob("WGR_RT_BLAS_TRIS_FRAME", 300_000.0) as u32).max(1000);
        let mem_budget = (knob("WGR_RT_MEM_MB", 384.0).max(16.0) as u64) << 20;
        let alpha = alpha_mode();

        // 1. Candidate slots: rescan the static table only when the camera moved or every second.
        let rows = self.cull.instance_rows();
        let moved = {
            let d = |i: usize| cam_d[i] - self.rt.cand_pos[i];
            (d(0) * d(0) + d(1) * d(1) + d(2) * d(2)).sqrt()
        };
        if moved > 12.0 || frame.saturating_sub(self.rt.cand_frame) > 60 {
            let reach = radius + 15.0;
            let mut found: Vec<(f32, u32)> = Vec::new();
            let (mut skipped_flags, mut skipped_conform) = (0u32, 0u32);
            for (slot, r) in rows.iter().enumerate() {
                if r.model == super::cull::INVALID_MODEL {
                    continue;
                }
                let dx = r.center[0] - cam[0];
                let dy = r.center[1] - cam[1];
                let dz = r.center[2] - cam[2];
                let d2 = dx * dx + dy * dy + dz * dz;
                if excluded(r, alpha) {
                    if d2 < reach * reach {
                        if r.conform2[2] == 0.0 { skipped_flags += 1 } else { skipped_conform += 1 }
                    }
                    continue;
                }
                // Cheap reject before the model's radius is looked up.
                if d2 > (reach + 200.0) * (reach + 200.0) {
                    continue;
                }
                let rad = self.cull.model_row(r.model).map_or(0.0, |m| m.bounding_sphere * r.center[3].abs());
                let d = d2.sqrt() - rad;
                if d <= reach {
                    found.push((d, slot as u32));
                }
            }
            found.sort_by(|a, b| a.0.total_cmp(&b.0));
            found.truncate((max_inst as usize) * 2);
            self.rt.candidates = found.into_iter().map(|(_, s)| s).collect();
            self.rt.cand_pos = cam_d;
            self.rt.cand_frame = frame;
            self.rt.stats.scanned = rows.len() as u32;
            self.rt.stats.skipped_flags = skipped_flags;
            self.rt.stats.skipped_conform = skipped_conform;
        }
        self.rt.stats.candidates = self.rt.candidates.len() as u32;

        // 2. Instances + BLAS demand, nearest first.
        let mut instances: Vec<(u32, [f32; 12])> = Vec::new();
        let mut new_models: Vec<u32> = Vec::new();
        let mut new_tris = 0u32;
        let mut live_bytes: u64 = self.rt.blas.values().map(|e| e.bytes).sum();
        for &slot in &self.rt.candidates {
            if instances.len() as u32 >= max_inst {
                break;
            }
            let Some(r) = rows.get(slot as usize) else { continue };
            if r.model == super::cull::INVALID_MODEL || excluded(r, alpha) {
                continue;
            }
            let model = r.model;
            if self.rt.refused.contains(&model) {
                continue;
            }
            let rad = self.cull.model_row(model).map_or(0.0, |m| m.bounding_sphere * r.center[3].abs());
            let dx = r.center[0] - cam[0];
            let dy = r.center[1] - cam[1];
            let dz = r.center[2] - cam[2];
            if (dx * dx + dy * dy + dz * dz).sqrt() - rad > radius {
                continue;
            }
            if !self.rt.blas.contains_key(&model) {
                if new_models.len() as u32 >= blas_per_frame || new_tris >= tris_per_frame || live_bytes >= mem_budget {
                    continue;
                }
                match self.rt_make_blas(device, model) {
                    Some(mut entry) => {
                        new_tris += entry.tris;
                        live_bytes += entry.bytes;
                        entry.geom_base = self.rt.geom_table.len() as u32;
                        self.rt.geom_table.extend_from_slice(&entry.geoms);
                        self.rt.blas.insert(model, entry);
                        new_models.push(model);
                    }
                    None => {
                        self.rt.refused.insert(model);
                        continue;
                    }
                }
            }
            // Camera-relative, then the view rotation: TLAS space = the screen passes' view space.
            let mut world = glam::Mat4::from_cols_array(&r.world);
            world.w_axis.x = (f64::from(world.w_axis.x) - cam_d[0]) as f32;
            world.w_axis.y = (f64::from(world.w_axis.y) - cam_d[1]) as f32;
            world.w_axis.z = (f64::from(world.w_axis.z) - cam_d[2]) as f32;
            let xf = rows3x4(&(view_m * world));
            if instances.is_empty() {
                let tris = self.rt.blas.get(&model).map_or(0, |e| e.tris);
                self.rt.stats.nearest = (model, [xf[3], xf[7], xf[11]], tris);
            }
            instances.push((model, xf));
        }

        // 3. Memory budget: evict least-recently-used BLAS that this frame does not use.
        for (m, _) in &instances {
            if let Some(e) = self.rt.blas.get_mut(m) {
                e.last_used = frame;
            }
        }
        if live_bytes > mem_budget {
            let mut old: Vec<(u64, u32)> = self.rt.blas.iter().filter(|(_, e)| e.last_used != frame).map(|(m, e)| (e.last_used, *m)).collect();
            old.sort_unstable();
            for (_, m) in old {
                if live_bytes <= mem_budget {
                    break;
                }
                if let Some(e) = self.rt.blas.remove(&m) {
                    live_bytes = live_bytes.saturating_sub(e.bytes);
                    self.rt.stats.evicted_total += 1;
                }
            }
        }

        // 4. Terrain patch.
        let terrain_on = knob("WGR_RT_TERRAIN", 1.0) >= 0.5;
        if terrain_on {
            self.rt_make_terrain(device, queue, cam);
        } else {
            self.rt.terrain = None;
        }

        // The material rows of the new BLAS (append-only; a table grown far past the live rows is
        // dropped with the whole cache rather than compacted).
        if self.rt.geom_table.len() > (1 << 22) {
            self.rt.clear();
            return false;
        }
        self.rt.upload_geoms(device, queue);

        // 4b. Skinned meshes (soldiers): one BLAS per bake group of this frame, REBUILT every frame from
        // the skin bake's output (camera-relative world positions, drawn with an identity world), opaque.
        // WGR_RT_SKINNED=0 leaves them out; WGR_RT_SKIN_MAX caps the count.
        // (key, first vertex, first index, None = skin-bake output | Some(TLAS transform) = CPU-posed in the pool)
        let mut skins: Vec<((u64, u32), u32, u32, Option<[f32; 12]>)> = Vec::new();
        self.rt.stats.bake_dropped = 0;
        let max_skin = knob("WGR_RT_SKIN_MAX", 24.0).max(0.0) as usize;
        let skinned_on = knob("WGR_RT_SKINNED", 1.0) >= 0.5;
        if skinned_on && self.skinned_vbuf.is_some() {
            let mut seen: FxHashMap<u64, u32> = FxHashMap::default();
            for g in &self.bake_groups {
                if skins.len() >= max_skin {
                    break;
                }
                // Only what this camera draws (see BakeGroup::rt_camera).
                if g.instance_count != 1 || !rt_takes_bake_group(g.rt_camera, camera) {
                    continue;
                }
                let Some(mesh) = self.meshes.get(g.mesh) else {
                    self.rt.stats.bake_dropped += 1;
                    continue;
                };
                let count = mesh.index_count - mesh.index_count % 3;
                if count == 0 || mesh.vert_count != g.vert_count {
                    self.rt.stats.bake_dropped += 1;
                    continue;
                }
                let h = g.mesh.data().as_ffi();
                let occ = seen.entry(h).or_insert(0);
                let key = (h, *occ);
                *occ += 1;
                let fresh = self.rt.skin_blas.get(&key).is_some_and(|s| s.size.vertex_count == g.vert_count && s.size.index_count == Some(count));
                if !fresh {
                    let size = wgpu::BlasTriangleGeometrySizeDescriptor {
                        vertex_format: wgpu::VertexFormat::Float32x3,
                        vertex_count: g.vert_count,
                        index_format: Some(wgpu::IndexFormat::Uint32),
                        index_count: Some(count),
                        flags: wgpu::AccelerationStructureGeometryFlags::OPAQUE,
                    };
                    let blas = device.create_blas(
                        &wgpu::CreateBlasDescriptor {
                            label: Some("wgr_rt_skin_blas"),
                            flags: wgpu::AccelerationStructureFlags::PREFER_FAST_BUILD,
                            update_mode: wgpu::AccelerationStructureUpdateMode::Build,
                        },
                        wgpu::BlasGeometrySizeDescriptors::Triangles { descriptors: vec![size.clone()] },
                    );
                    self.rt.skin_blas.insert(key, SkinBlas { blas, size, last_used: frame });
                }
                if let Some(s) = self.rt.skin_blas.get_mut(&key) {
                    s.last_used = frame;
                }
                skins.push((key, g.out_base_vertex, mesh.alloc.ibase, None));
            }
        }
        // 4c. CPU-posed characters (the OFP soldiers: their animation poses the mesh on the CPU and the
        // draw carries no palette, so the skin bake never sees them -- the cause of skinned=0 in the
        // 2026-11-29 runs). Their posed vertices sit in the mesh's own pool range: one BLAS per mesh from
        // the pool, rebuilt every frame, placed by the draw's camera-relative world.
        if skinned_on {
            let radius2 = radius * radius;
            let mut seen: FxHashMap<u64, ()> = FxHashMap::default();
            for (mesh_id, cam_idx, w) in &self.rt_posed {
                if skins.len() >= max_skin {
                    break;
                }
                if *cam_idx as usize != camera || seen.insert(*mesh_id, ()).is_some() {
                    continue;
                }
                let world = glam::Mat4::from_cols_array(w);
                if world.w_axis.truncate().length_squared() > radius2 {
                    continue;
                }
                let mk: MeshKey = slotmap::KeyData::from_ffi(*mesh_id).into();
                let Some(mesh) = self.meshes.get(mk) else { continue };
                let count = mesh.index_count - mesh.index_count % 3;
                if count == 0 || mesh.vert_count == 0 {
                    continue;
                }
                let key = (*mesh_id, 0x8000_0000u32);
                let fresh = self.rt.skin_blas.get(&key).is_some_and(|s| s.size.vertex_count == mesh.vert_count && s.size.index_count == Some(count));
                if !fresh {
                    let size = wgpu::BlasTriangleGeometrySizeDescriptor {
                        vertex_format: wgpu::VertexFormat::Float32x3,
                        vertex_count: mesh.vert_count,
                        index_format: Some(wgpu::IndexFormat::Uint32),
                        index_count: Some(count),
                        flags: wgpu::AccelerationStructureGeometryFlags::OPAQUE,
                    };
                    let blas = device.create_blas(
                        &wgpu::CreateBlasDescriptor {
                            label: Some("wgr_rt_posed_blas"),
                            flags: wgpu::AccelerationStructureFlags::PREFER_FAST_BUILD,
                            update_mode: wgpu::AccelerationStructureUpdateMode::Build,
                        },
                        wgpu::BlasGeometrySizeDescriptors::Triangles { descriptors: vec![size.clone()] },
                    );
                    self.rt.skin_blas.insert(key, SkinBlas { blas, size, last_used: frame });
                }
                if let Some(s) = self.rt.skin_blas.get_mut(&key) {
                    s.last_used = frame;
                }
                skins.push((key, mesh.alloc.vbase, mesh.alloc.ibase, Some(rows3x4(&(view_m * world)))));
            }
        }
        self.rt.skin_blas.retain(|_, s| frame.saturating_sub(s.last_used) < 120);
        self.rt.stats.skinned = skins.len() as u32;
        self.rt.stats.posed_offered = self.rt_posed.len() as u32;
        self.rt.stats.bake_groups = self.bake_groups.len() as u32;
        self.rt.stats.char_diag = self.rt_char_diag;
        self.rt.stats.skinned_tris = skins.iter().filter_map(|(k, _, _, _)| self.rt.skin_blas.get(k)).map(|s| s.size.index_count.unwrap_or(0) / 3).sum();

        // 5. TLAS (recreated only when the cap must grow).
        let want = instances.len() as u32 + u32::from(self.rt.terrain.is_some()) + skins.len() as u32;
        if want == 0 {
            self.rt.stats.cpu_ms = t0.elapsed().as_secs_f32() * 1e3;
            self.rt_finish_stats(&instances, consumer);
            return false;
        }
        if self.rt.tlas.is_none() || self.rt.tlas_cap < want {
            let cap = want.next_power_of_two().max(256).min(max_inst.next_power_of_two().max(256) + 1);
            self.rt.tlas = Some(device.create_tlas(&wgpu::CreateTlasDescriptor {
                label: Some("wgr_rt_tlas"),
                max_instances: cap,
                flags: TLAS_FLAGS,
                update_mode: wgpu::AccelerationStructureUpdateMode::Build,
            }));
            self.rt.tlas_cap = cap;
            self.rt.tlas_used = 0;
            self.rt.tlas_bytes = as_size(device, &[], Some(cap), TLAS_FLAGS);
            self.rt.tlas_generation += 1;
        }
        {
            let rt = &mut self.rt;
            let tlas = rt.tlas.as_mut().unwrap();
            let mut n = 0usize;
            for (model, xf) in &instances {
                if let Some(e) = rt.blas.get(model) {
                    tlas[n] = Some(wgpu::TlasInstance::new(&e.blas, *xf, e.geom_base & 0x00FF_FFFF, crate::rt::MASK_OBJECTS));
                    n += 1;
                }
            }
            if let Some(t) = &rt.terrain {
                let m = glam::Mat4::from_translation(glam::Vec3::new(
                    (t.origin[0] - cam_d[0]) as f32,
                    (t.origin[1] - cam_d[1]) as f32,
                    (t.origin[2] - cam_d[2]) as f32,
                ));
                // Custom data: a sentinel, no material rows (rt_gi.wgsl CUSTOM_TERRAIN; the terrain BLAS is opaque,
                // so no candidate loop ever indexes the table with it).
                tlas[n] = Some(wgpu::TlasInstance::new(&t.blas, rows3x4(&(view_m * m)), 0x00FF_FFFF, crate::rt::MASK_TERRAIN));
                n += 1;
            }
            let view_xf = rows3x4(&view_m);
            for (key, _, _, posed) in &skins {
                if let Some(s) = rt.skin_blas.get(key) {
                    let xf = posed.unwrap_or(view_xf);
                    tlas[n] = Some(wgpu::TlasInstance::new(&s.blas, xf, 0x00FF_FFFE, crate::rt::MASK_DYNAMIC)); // rt_gi.wgsl CUSTOM_SKINNED
                    n += 1;
                }
            }
            for i in n..rt.tlas_used as usize {
                tlas[i] = None;
            }
            rt.tlas_used = n as u32;
        }

        // 6. One build call: the new BLAS (and terrain) + the TLAS.
        let vbuf = self.pool.vbuf();
        let ibuf = self.pool.ibuf();
        let mut built_tris = 0u32;
        let mut entries: Vec<wgpu::BlasBuildEntry<'_>> = Vec::new();
        for m in &new_models {
            let Some(e) = self.rt.blas.get(m) else { continue };
            let geoms: Vec<wgpu::BlasTriangleGeometry<'_>> = e
                .sizes
                .iter()
                .zip(e.ranges.iter())
                .map(|(size, &(first_vertex, first_index))| wgpu::BlasTriangleGeometry {
                    size,
                    vertex_buffer: vbuf,
                    first_vertex,
                    vertex_stride: VERT_STRIDE,
                    index_buffer: Some(ibuf),
                    first_index: Some(first_index),
                    transform_buffer: None,
                    transform_buffer_offset: None,
                })
                .collect();
            built_tris += e.tris;
            entries.push(wgpu::BlasBuildEntry { blas: &e.blas, geometry: wgpu::BlasGeometries::TriangleGeometries(geoms) });
        }
        {
            let skinned_vbuf = self.skinned_vbuf.as_ref();
            for (key, first_vertex, first_index, posed) in &skins {
                let Some(s) = self.rt.skin_blas.get(key) else { continue };
                // The skin bake's output, or (CPU-posed) the mesh's own range of the pool.
                let Some(src) = (if posed.is_some() { Some(vbuf) } else { skinned_vbuf }) else { continue };
                entries.push(wgpu::BlasBuildEntry {
                    blas: &s.blas,
                    geometry: wgpu::BlasGeometries::TriangleGeometries(vec![wgpu::BlasTriangleGeometry {
                        size: &s.size,
                        vertex_buffer: src,
                        first_vertex: *first_vertex,
                        vertex_stride: VERT_STRIDE,
                        index_buffer: Some(ibuf),
                        first_index: Some(*first_index),
                        transform_buffer: None,
                        transform_buffer_offset: None,
                    }]),
                });
            }
        }
        if let Some(t) = self.rt.terrain.as_ref().filter(|t| !t.built) {
            entries.push(wgpu::BlasBuildEntry {
                blas: &t.blas,
                geometry: wgpu::BlasGeometries::TriangleGeometries(vec![wgpu::BlasTriangleGeometry {
                    size: &t.size,
                    vertex_buffer: &t.vbuf,
                    first_vertex: 0,
                    vertex_stride: 12,
                    index_buffer: Some(&t.ibuf),
                    first_index: Some(0),
                    transform_buffer: None,
                    transform_buffer_offset: None,
                }]),
            });
        }
        if let Some(t) = &mut self.rt.timers {
            encoder.write_timestamp(&t.set, 0);
            t.written |= 1;
        }
        encoder.build_acceleration_structures(entries.iter(), std::iter::once(self.rt.tlas.as_ref().unwrap()));
        drop(entries);
        if let Some(t) = &mut self.rt.timers {
            encoder.write_timestamp(&t.set, 1);
            t.written |= 2;
        }
        for m in &new_models {
            if let Some(e) = self.rt.blas.get_mut(m) {
                e.built = true;
            }
        }
        if let Some(t) = &mut self.rt.terrain {
            t.built = true;
        }
        self.rt.tlas_ready = true;
        self.rt.stats.built_frame = new_models.len() as u32;
        self.rt.stats.built_tris_frame = built_tris;
        self.rt.stats.cpu_ms = t0.elapsed().as_secs_f32() * 1e3;
        self.rt_finish_stats(&instances, consumer);
        true
    }

    fn rt_finish_stats(&mut self, instances: &[(u32, [f32; 12])], consumer: &str) {
        let rt = &mut self.rt;
        rt.stats.blas_count = rt.blas.len() as u32;
        rt.stats.blas_bytes = rt.blas.values().map(|e| e.bytes).sum();
        rt.stats.blas_tris = rt.blas.values().map(|e| u64::from(e.tris)).sum();
        rt.stats.tlas_instances = instances.len() as u32 + u32::from(rt.terrain.is_some()) + rt.stats.skinned;
        rt.stats.tlas_bytes = if rt.tlas.is_some() { rt.tlas_bytes } else { 0 };
        rt.stats.terrain_bytes = rt.terrain.as_ref().map_or(0, |t| t.bytes);
        rt.stats.terrain_tris = rt.terrain.as_ref().map_or(0, |t| t.tris);
        rt.stats.refused_models = rt.refused.len() as u32;
        rt.publish_status(consumer);
    }

    /// The BLAS of `model`'s LOD 0 opaque sections, created (not yet built). None = nothing to trace.
    fn rt_make_blas(&self, device: &wgpu::Device, model: u32) -> Option<BlasEntry> {
        let m = self.cull.model_row(model)?;
        if m.lod_count == 0 {
            return None;
        }
        // The finest level whose triangle count fits WGR_RT_LOD_TRIS (default 20000): LOD 0 for
        // buildings, a coarser level for trees whose LOD 0 is 80k+ triangles (measured: 51 tree and
        // building BLAS at LOD 0 = 3.0 M triangles, 200 MB). The coarsest level when none fits.
        let cap = knob("WGR_RT_LOD_TRIS", 20000.0).max(100.0) as u32;
        let alpha_on = alpha_mode();
        let mut pick = None;
        for level in 0..m.lod_count.min(16) {
            let Some(l) = self.cull.lod_row(m.lod_base + level) else { break };
            if l.is_decal & 1 != 0 || l.section_count == 0 {
                continue;
            }
            let tris: u32 = (l.section_base..l.section_base + l.section_count)
                .filter_map(|row| self.gpu_section_src.get(row as usize))
                .filter(|src| src.variant == 0 || alpha_on)
                .map(|src| src.index_count / 3)
                .sum();
            pick = Some(l);
            if tris <= cap {
                break;
            }
        }
        let lod = pick?;
        let mut sizes = Vec::new();
        let mut ranges = Vec::new();
        let mut dims = Vec::new();
        let mut tris = 0u32;
        let mut geoms: Vec<RtGeom> = Vec::new();
        let alpha = alpha_mode();
        for row in lod.section_base..lod.section_base + lod.section_count {
            let Some(src) = self.gpu_section_src.get(row as usize) else { continue };
            // Solid sections always; cutout (1) and paired cutout (2) leaves only with the alpha test,
            // as non-opaque geometry the ray query tests against the section's texture.
            let cutout = src.variant != 0;
            if (cutout && !alpha) || src.index_count < 3 {
                continue;
            }
            let mat = self.cull.section_material_row(row);
            let key: MeshKey = KeyData::from_ffi(src.mesh).into();
            let Some(mesh) = self.meshes.get(key) else { continue };
            if mesh.vert_count == 0 || mesh.skin.is_some() || src.index_begin + src.index_count > mesh.index_count {
                continue;
            }
            let count = src.index_count - src.index_count % 3;
            sizes.push(wgpu::BlasTriangleGeometrySizeDescriptor {
                vertex_format: wgpu::VertexFormat::Float32x3,
                vertex_count: mesh.vert_count,
                index_format: Some(wgpu::IndexFormat::Uint32),
                index_count: Some(count),
                flags: if cutout { wgpu::AccelerationStructureGeometryFlags::empty() } else { wgpu::AccelerationStructureGeometryFlags::OPAQUE },
            });
            ranges.push((mesh.alloc.vbase, mesh.alloc.ibase + src.index_begin));
            geoms.push([
                mesh.alloc.ibase + src.index_begin,
                mesh.alloc.vbase,
                mat.map_or(0, |m| (m.texture_slot & 0xFFFF) | ((m.sampler & 0xFF) << 16)) | if cutout { RT_GEOM_CUTOUT } else { 0 },
                mat.map_or(0.0f32, |m| m.alpha_ref).to_bits(),
            ]);
            dims.push((mesh.vert_count, count));
            tris += count / 3;
        }
        if sizes.is_empty() || tris > 2_000_000 {
            return None;
        }
        let blas = device.create_blas(
            &wgpu::CreateBlasDescriptor {
                label: Some("wgr_rt_blas"),
                flags: BLAS_FLAGS,
                update_mode: wgpu::AccelerationStructureUpdateMode::Build,
            },
            wgpu::BlasGeometrySizeDescriptors::Triangles { descriptors: sizes.clone() },
        );
        let bytes = as_size(device, &dims, None, BLAS_FLAGS);
        Some(BlasEntry { blas, sizes, ranges, bytes, tris, built: false, last_used: 0, geoms, geom_base: 0 })
    }

    /// (Re)create the terrain patch BLAS from the window `note_terrain` cut, when it moved.
    fn rt_make_terrain(&mut self, device: &wgpu::Device, queue: &wgpu::Queue, cam: [f32; 4]) {
        let Some(src) = &self.rt.terrain_src else { return };
        if self.rt.terrain.as_ref().is_some_and(|t| t.built) {
            return;
        }
        let (w, h) = (src.w, src.h);
        if w < 2 || h < 2 {
            return;
        }
        let origin = [f64::from(src.origin[0]), 0.0f64, f64::from(src.origin[1])];
        // The patch is the raw heightmap at its own spacing, one fixed diagonal per cell; the drawn ground
        // is that heightmap refined (relief, rounded hills, the renderer's own cell split). On a slope the
        // two differ by decimetres, and at a grazing sun a ray leaving the foot of a wall crossed the patch
        // where the drawn ground lies lower: a hard horizontal shadow edge across the lower facade
        // (2026-11-29, village shop, sun 13 deg). The fix is the shadow query's grazing-sun clearance
        // (rt_shadow.rs terrain_tmin), not a lower patch: sinking it 0.5 m (tried 2026-11-29) also erased
        // the real low-sun shadow of gentle relief over a whole street that the cascade draws too.
        // WGR_RT_TERRAIN_SINK (m, default 0) stays as a diagnostic.
        let sink = knob("WGR_RT_TERRAIN_SINK", 0.0).clamp(0.0, 5.0);
        let mut verts: Vec<[f32; 3]> = Vec::with_capacity((w * h) as usize);
        for z in 0..h {
            for x in 0..w {
                verts.push([x as f32 * src.grid, src.heights[(z * w + x) as usize] - sink, z as f32 * src.grid]);
            }
        }
        let mut idx: Vec<u32> = Vec::with_capacity(((w - 1) * (h - 1) * 6) as usize);
        for z in 0..h - 1 {
            for x in 0..w - 1 {
                let a = z * w + x;
                let b = a + 1;
                let c = a + w;
                let d = c + 1;
                idx.extend_from_slice(&[a, c, b, b, c, d]);
            }
        }
        use wgpu::util::DeviceExt;
        let vbuf = device.create_buffer_init(&wgpu::util::BufferInitDescriptor {
            label: Some("wgr_rt_terrain_v"),
            contents: bytemuck::cast_slice(&verts),
            usage: wgpu::BufferUsages::BLAS_INPUT,
        });
        let ibuf = device.create_buffer_init(&wgpu::util::BufferInitDescriptor {
            label: Some("wgr_rt_terrain_i"),
            contents: bytemuck::cast_slice(&idx),
            usage: wgpu::BufferUsages::BLAS_INPUT,
        });
        let _ = queue;
        let size = wgpu::BlasTriangleGeometrySizeDescriptor {
            vertex_format: wgpu::VertexFormat::Float32x3,
            vertex_count: w * h,
            index_format: Some(wgpu::IndexFormat::Uint32),
            index_count: Some(idx.len() as u32),
            flags: wgpu::AccelerationStructureGeometryFlags::OPAQUE,
        };
        let blas = device.create_blas(
            &wgpu::CreateBlasDescriptor { label: Some("wgr_rt_terrain"), flags: BLAS_FLAGS, update_mode: wgpu::AccelerationStructureUpdateMode::Build },
            wgpu::BlasGeometrySizeDescriptors::Triangles { descriptors: vec![size.clone()] },
        );
        let bytes = as_size(device, &[(w * h, idx.len() as u32)], None, BLAS_FLAGS) + (verts.len() * 12 + idx.len() * 4) as u64;
        self.rt.terrain = Some(TerrainPatch {
            blas,
            vbuf,
            ibuf,
            size,
            origin,
            center_xz: [cam[0], cam[2]],
            bytes,
            tris: idx.len() as u32 / 3,
            built: false,
        });
    }
}

/// HW-RT impostor bake: one model's BLAS in a one-instance TLAS (model space, identity), its material rows.
pub(crate) struct ModelTlas {
    pub _blas: wgpu::Blas,
    pub tlas: wgpu::Tlas,
    pub geoms: wgpu::Buffer,
    pub tris: u32,
}

impl Gfx3d {
    /// Build `model`'s BLAS (the RT scene's LOD rule and alpha geometry) into a TLAS of its own and submit.
    pub(crate) fn rt_model_tlas(&self, device: &wgpu::Device, queue: &wgpu::Queue, model: u32) -> Option<ModelTlas> {
        let e = self.rt_make_blas(device, model)?;
        if e.geoms.is_empty() {
            return None;
        }
        use wgpu::util::DeviceExt;
        let geoms = device.create_buffer_init(&wgpu::util::BufferInitDescriptor {
            label: Some("wgr_si_rt_geoms"),
            contents: bytemuck::cast_slice(&e.geoms),
            usage: wgpu::BufferUsages::STORAGE,
        });
        let mut tlas = device.create_tlas(&wgpu::CreateTlasDescriptor {
            label: Some("wgr_si_rt_tlas"),
            max_instances: 1,
            flags: wgpu::AccelerationStructureFlags::PREFER_FAST_TRACE,
            update_mode: wgpu::AccelerationStructureUpdateMode::Build,
        });
        tlas[0] = Some(wgpu::TlasInstance::new(&e.blas, rows3x4(&glam::Mat4::IDENTITY), 0, 0xFF));
        let vbuf = self.pool.vbuf();
        let ibuf = self.pool.ibuf();
        let geometry: Vec<wgpu::BlasTriangleGeometry<'_>> = e
            .sizes
            .iter()
            .zip(e.ranges.iter())
            .map(|(size, &(first_vertex, first_index))| wgpu::BlasTriangleGeometry {
                size,
                vertex_buffer: vbuf,
                first_vertex,
                vertex_stride: VERT_STRIDE,
                index_buffer: Some(ibuf),
                first_index: Some(first_index),
                transform_buffer: None,
                transform_buffer_offset: None,
            })
            .collect();
        let mut enc = device.create_command_encoder(&wgpu::CommandEncoderDescriptor { label: Some("wgr_si_rt_build") });
        enc.build_acceleration_structures(
            std::iter::once(&wgpu::BlasBuildEntry { blas: &e.blas, geometry: wgpu::BlasGeometries::TriangleGeometries(geometry) }),
            std::iter::once(&tlas),
        );
        queue.submit([enc.finish()]);
        let tris = e.tris;
        Some(ModelTlas { _blas: e.blas, tlas, geoms, tris })
    }
}

/// A skin-bake group enters the RT scene only when the main camera's own colour draw planned it.
pub(crate) fn rt_takes_bake_group(group_camera: u32, main_camera: usize) -> bool {
    group_camera != super::BAKE_FROM_CASTER && group_camera as usize == main_camera
}

/// HW-RT 4c: the CPU-posed characters of a frame -- a draw of a skinned mesh WITHOUT a palette (its pose
/// is already in its vertices) -- one per (mesh, camera), in draw order.
pub(crate) fn select_posed<'a>(
    draws: impl IntoIterator<Item = &'a crate::ffi::WgrDraw3D>,
    no_palette: u32,
    is_skinned_mesh: impl Fn(u64) -> bool,
) -> Vec<(u64, u32, [f32; 16])> {
    let mut out: Vec<(u64, u32, [f32; 16])> = Vec::new();
    for d in draws {
        if d.palette_slot != no_palette || out.iter().any(|p| p.0 == d.mesh && p.1 == d.camera) {
            continue;
        }
        if is_skinned_mesh(d.mesh) {
            out.push((d.mesh, d.camera, d.world));
        }
    }
    out
}

/// Half side (m) of the largest square around the camera that the terrain draws at level 0 with no
/// morph: ranges[0] = GRID_N (32) * grid * WGR_TERRAIN_LOD_BASE (4), the morph starting at
/// (1 - WGR_TERRAIN_MORPH (0.5)) of it (TerrainCdlod.hpp CdlodMorphBand), the square's corner inside.
/// TERRAIN-SMOOTH (off by default) splits the leaf further and adds its fillet: not reproduced.
pub(crate) fn unmorphed_half(terrain_grid: f32) -> f32 {
    let env = |n: &str, d: f32| std::env::var(n).ok().and_then(|v| v.trim().parse::<f32>().ok()).filter(|v| v.is_finite()).unwrap_or(d);
    let base = env("WGR_TERRAIN_LOD_BASE", 4.0).max(0.1);
    let morph = env("WGR_TERRAIN_MORPH", 0.5).clamp(0.05, 1.0);
    let range0 = 32.0 * terrain_grid.max(0.01) * base;
    (range0 * (1.0 - morph) / std::f32::consts::SQRT_2).max(16.0)
}

/// The height of the patch BLAS at (x, z) in patch space: the triangle of rt_make_terrain's split
/// (a, c, b) / (b, c, d) that holds the point, linearly interpolated.
#[cfg(test)]
fn patch_height(h: &[f32], w: usize, grid: f32, x: f32, z: f32) -> f32 {
    let (tx, tz) = (x / grid, z / grid);
    let (ix, iz) = (tx.floor() as usize, tz.floor() as usize);
    let (fx, fz) = (tx - ix as f32, tz - iz as f32);
    let a = h[iz * w + ix];
    let b = h[iz * w + ix + 1];
    let c = h[(iz + 1) * w + ix];
    let d = h[(iz + 1) * w + ix + 1];
    if fx + fz <= 1.0 {
        a + (b - a) * fx + (c - a) * fz
    } else {
        d + (c - d) * (1.0 - fx) + (b - d) * (1.0 - fz)
    }
}

#[cfg(test)]
mod tests {
    // The drawn ground's height, ported line for line from terrain.wgsl sample_height (no mud/sand/crater
    // views, on the map): y00 = (ix, iz), y01 = (ix + 1, iz), y10 = (ix, iz + 1), y11 = (ix + 1, iz + 1).
    fn drawn_height(h: &[f32], w: usize, grid: f32, x: f32, z: f32) -> f32 {
        let (tx, tz) = (x / grid, z / grid);
        let (ix, iz) = (tx.floor() as usize, tz.floor() as usize);
        let (fx, fy) = (tx - ix as f32, tz - iz as f32);
        let y00 = h[iz * w + ix];
        let y01 = h[iz * w + ix + 1];
        let y10 = h[(iz + 1) * w + ix];
        let y11 = h[(iz + 1) * w + ix + 1];
        if fx <= 1.0 - fy {
            y00 + (y10 - y00) * fy + (y01 - y00) * fx
        } else {
            y10 + (y01 - y11) - (y10 - y11) * fx - (y01 - y11) * fy
        }
    }

    // HW-RT facade investigation (2026-11-29): the RT terrain patch IS the drawn ground near the camera --
    // same samples, same diagonal -- so a terrain shadow edge the RT draws is the drawn ground's.
    #[test]
    fn patch_matches_the_drawn_ground() {
        let (w, grid) = (9usize, 3.125f32);
        let mut s = 0x1234_5678u32;
        let mut rnd = || {
            s ^= s << 13;
            s ^= s >> 17;
            s ^= s << 5;
            (s as f32) / (u32::MAX as f32)
        };
        let h: Vec<f32> = (0..w * w).map(|_| rnd() * 12.0).collect();
        for _ in 0..2000 {
            let x = rnd() * grid * (w - 1) as f32 * 0.999;
            let z = rnd() * grid * (w - 1) as f32 * 0.999;
            let (a, b) = (super::patch_height(&h, w, grid, x, z), drawn_height(&h, w, grid, x, z));
            assert!((a - b).abs() < 1e-3, "{x} {z}: patch {a} drawn {b}");
        }
    }

    // HW-RT 4c: a skinned mesh drawn without a palette is offered once per (mesh, camera); a palette draw
    // (the skin bake's) or a static mesh is not. The game check is the scene line's "posed offered N".
    #[test]
    fn posed_characters_are_offered_once_per_mesh_and_camera() {
        let mk = |mesh: u64, slot: u32, camera: u32, x: f32| {
            let mut d: crate::ffi::WgrDraw3D = unsafe { std::mem::zeroed() };
            d.mesh = mesh;
            d.palette_slot = slot;
            d.camera = camera;
            d.world[12] = x;
            d
        };
        const NO: u32 = u32::MAX;
        let draws = [
            mk(1, NO, 0, 1.0), // a soldier's body, CPU-posed
            mk(1, NO, 0, 1.0), // its second section, same mesh: once
            mk(1, NO, 2, 1.0), // the same body in a shadow view: once per camera
            mk(2, 5, 0, 2.0),  // GPU-skinned (palette): the skin bake's, not here
            mk(3, NO, 0, 3.0), // a static mesh: not skinned
            mk(4, NO, 0, 4.0), // a second soldier
        ];
        let got = super::select_posed(draws.iter(), NO, |id| id != 3);
        let ids: Vec<(u64, u32)> = got.iter().map(|p| (p.0, p.1)).collect();
        assert_eq!(ids, vec![(1, 0), (1, 2), (4, 0)]);
        assert_eq!(got[2].2[12], 4.0, "the draw's world travels with it");
    }

    #[test]
    fn only_the_main_cameras_draws_enter_the_rt_scene() {
        assert!(super::rt_takes_bake_group(0, 0));
        assert!(!super::rt_takes_bake_group(super::super::BAKE_FROM_CASTER, 0), "a shadow caster's group");
        assert!(!super::rt_takes_bake_group(2, 0), "another camera's draw (mirror, scope)");
    }

    #[test]
    fn the_patch_stays_inside_the_unmorphed_band() {
        // Everon's 3.125 m relief grid: level 0 out to 400 m, morph from 200 m: a 141 m half side.
        assert!((super::unmorphed_half(3.125) - 200.0 / std::f32::consts::SQRT_2).abs() < 0.01);
        assert!(super::unmorphed_half(0.5) >= 16.0);
    }

    #[test]
    fn rows3x4_is_the_row_major_affine() {
        let m = glam::Mat4::from_cols_array(&[1.0, 2.0, 3.0, 0.0, 4.0, 5.0, 6.0, 0.0, 7.0, 8.0, 9.0, 0.0, 10.0, 11.0, 12.0, 1.0]);
        let r = super::rows3x4(&m);
        // Row 0 = (m00, m01, m02, tx) = x components of the columns.
        assert_eq!(&r[0..4], &[1.0, 4.0, 7.0, 10.0]);
        assert_eq!(&r[8..12], &[3.0, 6.0, 9.0, 12.0]);
        // A point through the 3x4 matches the matrix.
        let p = glam::Vec3::new(0.5, -1.0, 2.0);
        let q = m.transform_point3(p);
        let x = r[0] * p.x + r[1] * p.y + r[2] * p.z + r[3];
        assert!((x - q.x).abs() < 1e-5);
    }
}
