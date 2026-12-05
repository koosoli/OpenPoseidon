//! FOREST-VOX — far forest as a ray-marched voxel volume (WGR_FOREST_VOX=1, default off).
//!
//! The C++ side bakes one 64x32x64 RGBA8 brick per forest model from its LOD 0 (leaf coverage
//! through the alpha-tested textures, mean albedo) and hands it over with the first coarse level
//! it replaces (`wgr_forest_vox_set`). From then on the main-view cull gives every instance of
//! that model that would draw a coarse level to `vox_select` (cull.wgsl) instead of the mesh,
//! and `vox.wgsl` draws each as its bounding box, marching the brick: real crown silhouettes,
//! gaps, self-shadow toward the sun and sky occlusion, at ~1 m resolution, where the mesh had a
//! 12-face textured box. Every other view keeps the mesh (shadows, reflections, sky/GI).
//!
//! Inert unless the env var is set at renderer creation: no atlas, no pipelines, no per-frame
//! work, and no LOD row is ever flagged, so the cull is bit-for-bit the shipped one.

pub mod bc;

use std::collections::HashMap;

pub const BRICK_X: u32 = 64;
pub const BRICK_Y: u32 = 32;
pub const BRICK_Z: u32 = 64;
/// Brick rows of the atlas (stacked along z: 32 x 64 = 2,048, the portable 3D-texture limit).
pub const MAX_BRICKS: u32 = 32;
/// Atlas columns (side by side along x). One column -- the original 32-slot atlas, 16 MB -- unless
/// single trees and bushes are opted in (`WGR_FOREST_VOX_TREES=1`), which have many more models
/// than Everon's three forest blocks: then four columns, 128 slots, 64 MB.
pub const TREE_COLS: u32 = 4;

/// `WGR_FOREST_VOX_TREES=1`: single trees and bushes get bricks too (the C++ gate reads the same
/// variable). Off by default.
pub fn trees_from_env() -> bool {
    matches!(std::env::var("WGR_FOREST_VOX_TREES").ok().as_deref(), Some("1"))
}
pub const BRICK_TEXELS: usize = (BRICK_X * BRICK_Y * BRICK_Z) as usize;
/// Empty-space skipping: each brick also carries a coarse occupancy mask, one bit per 4x4x4-voxel
/// cell (16x8x16 cells = 2,048 bits = 64 words). A cell's bit is set when any voxel the linear
/// filter can read from inside that cell (the cell grown by one voxel on every side) has nonzero
/// opacity, so a march sample in a clear cell is known to read exactly 0 and can be skipped.
pub const CELL: u32 = 4;
pub const COARSE_X: u32 = BRICK_X / CELL;
pub const COARSE_Y: u32 = BRICK_Y / CELL;
pub const COARSE_Z: u32 = BRICK_Z / CELL;
pub const OCC_WORDS: usize = ((COARSE_X * COARSE_Y * COARSE_Z) / 32) as usize;
/// Initial visible-list capacity in instances (one u32 each). The list grows to the retained
/// instance count before any frame could exceed it (`prepare`), so an instance the main cull hands
/// to the volume always has a slot -- nothing can drop out of both.
const OUT_CAP: u64 = 65_536;
/// Box proxy: 12 triangles.
const BOX_VERTS: u32 = 36;

#[repr(C)]
#[derive(Clone, Copy, Debug, Default, bytemuck::Pod, bytemuck::Zeroable)]
pub struct VoxModelGpu {
    pub slot: u32,
    pub flags: u32,
    pub _p0: u32,
    pub _p1: u32,
    pub bmin: [f32; 4],
    pub bmax: [f32; 4],
}

const NO_BRICK: VoxModelGpu = VoxModelGpu { slot: u32::MAX, flags: 0, _p0: 0, _p1: 0, bmin: [0.0; 4], bmax: [0.0; 4] };

/// FAR-FOREST-TINT: `WGR_FAR_FOREST_TINT` = strength 0..1 of the world-noise crown colorize on the far
/// forest volume (vox.wgsl far_canopy_tint). 0 = off; unset = 0.8 (on by default since 2026-11-15, gain 0.8).
pub fn far_forest_tint_from_env() -> f64 {
    std::env::var("WGR_FAR_FOREST_TINT")
        .ok()
        .and_then(|v| v.trim().parse::<f64>().ok())
        .filter(|v| v.is_finite())
        .map(|v| v.clamp(0.0, 1.0))
        .unwrap_or(0.8)
}

/// GROVE-SEASONS: on unless OP_GROVE_SEASONS=0 / WGR_GROVE_SEASONS=0 (the same switch as SeasonFoliage.hpp
/// GroveSeasonsEnabled). Only then is the per-voxel deciduous share buffer allocated at full size.
pub fn grove_seasons_from_env() -> bool {
    for name in ["OP_GROVE_SEASONS", "WGR_GROVE_SEASONS"] {
        if let Ok(v) = std::env::var(name) {
            let v = v.trim();
            if !v.is_empty() {
                return !v.starts_with('0');
            }
        }
    }
    true // default ON since 2026-11-18; OP_GROVE_SEASONS=0 = off
}

/// u32 words of one brick's season share (one byte per voxel).
pub const SEASON_WORDS: usize = BRICK_TEXELS / 4;

pub fn enabled_from_env() -> bool {
    // On by default since FOREST-VOX-DEFAULT; WGR_FOREST_VOX=0 turns it off.
    !matches!(std::env::var("WGR_FOREST_VOX").ok().as_deref().map(str::trim), Some("0"))
}

/// `WGR_FOREST_VOX_SKIP=1` turns the empty-space skipping on. Off by default since 2026-11-05: on
/// the owner's 3090 Ti (MSAA 4x, FSR 1 67 %, LOD fixed at 0.05, 4 alternating runs each) the march
/// WITHOUT it was faster in all four forest views at 2560x1080 and 5120x1440 (fps +1.2..+4.3 %,
/// colour sub-pass up to -1.2 ms; scripts/forest-vox, run skip-d624c97). The early depth test and
/// the shorter shading taps of FOREST-VOX-DEFAULT left too few steps for the extra occupancy reads
/// to pay off. The image is the same either way.
fn skip_from_env() -> bool {
    matches!(std::env::var("WGR_FOREST_VOX_SKIP").ok().as_deref().map(str::trim), Some("1"))
}

/// VOX-SORT (`WGR_FOREST_VOX_SORT=0` off, polled per frame, default ON): the visible blocks draw front to back
/// (vox_sort.wgsl, a counting sort over vox_select's distance buckets) instead of in the selection atomics'
/// arbitrary order, so a block behind a nearer block's canopy is rejected by the early depth test before its march.
/// Same pixels by construction: the volume writes depth without blending, so the nearest hit wins in any order.
pub fn sort_from_env() -> bool {
    !matches!(std::env::var("WGR_FOREST_VOX_SORT").ok().as_deref().map(str::trim), Some("0"))
}

/// VOX-SORT: distance buckets (cull.wgsl VOX_SORT_BUCKETS, vox_sort.wgsl BUCKETS) and the bucket buffer's words:
/// counts, cursors, the switch word, the total.
const SORT_BUCKETS: u64 = 1024;
const SORT_WORDS: u64 = 2 * SORT_BUCKETS + 4;

/// The coarse occupancy mask of one brick (see `CELL`). Bit `cx + COARSE_X * (cy + COARSE_Y * cz)`
/// is set when any voxel in `[CELL*c - 1, CELL*c + CELL]` on every axis has an opacity byte > 0.
/// That range is exactly what a linear-filtered sample at any point of the cell can touch: the
/// filter reads voxels `floor(u*N - 0.5)` and the next one.
pub fn occupancy_mask(texels: &[u32]) -> [u32; OCC_WORDS] {
    let mut mask = [0u32; OCC_WORDS];
    if texels.len() != BRICK_TEXELS {
        return mask;
    }
    let (nx, ny, nz) = (BRICK_X as i32, BRICK_Y as i32, BRICK_Z as i32);
    let solid = |x: i32, y: i32, z: i32| -> bool {
        let i = (x + nx * (y + ny * z)) as usize;
        (texels[i] >> 24) != 0
    };
    let c = CELL as i32;
    for cz in 0..COARSE_Z as i32 {
        for cy in 0..COARSE_Y as i32 {
            'cell: for cx in 0..COARSE_X as i32 {
                for z in (c * cz - 1).max(0)..=(c * cz + c).min(nz - 1) {
                    for y in (c * cy - 1).max(0)..=(c * cy + c).min(ny - 1) {
                        for x in (c * cx - 1).max(0)..=(c * cx + c).min(nx - 1) {
                            if solid(x, y, z) {
                                let bit = (cx + COARSE_X as i32 * (cy + COARSE_Y as i32 * cz)) as usize;
                                mask[bit / 32] |= 1u32 << (bit % 32);
                                continue 'cell;
                            }
                        }
                    }
                }
            }
        }
    }
    mask
}

pub struct ForestVox {
    atlas: wgpu::Texture,
    /// FOREST-VOX-BC: the atlas is Bc3RgbaUnormSrgb and bricks are encoded on upload (bc.rs).
    bc: bool,
    /// Resident bytes of the atlas.
    pub atlas_bytes: u64,
    atlas_view: wgpu::TextureView,
    sampler: wgpu::Sampler,
    table: Vec<VoxModelGpu>,
    table_buf: Option<wgpu::Buffer>,
    table_cap: u64,
    table_dirty: bool,
    slot_of: HashMap<String, u32>,
    next_slot: u32,
    /// Atlas columns (1 or TREE_COLS) and the slot capacity `MAX_BRICKS * cols`.
    cols: u32,
    max_slots: u32,
    out_buf: wgpu::Buffer,
    out_cap: u64,
    args_buf: wgpu::Buffer,
    /// `OCC_WORDS` u32 per brick slot (`occupancy_mask`), read by `fs_vox` to skip clear cells.
    occ_buf: wgpu::Buffer,
    /// GROVE-SEASONS: per slot, SEASON_WORDS words of deciduous leaf share (vox.wgsl vox_season);
    /// 16 bytes when the season is off.
    season_buf: wgpu::Buffer,
    select_pipeline: wgpu::ComputePipeline,
    select_layout: wgpu::BindGroupLayout,
    draw_pipeline: wgpu::RenderPipeline,
    draw_layout: wgpu::BindGroupLayout,
    select_bind: Option<wgpu::BindGroup>,
    draw_bind: Option<wgpu::BindGroup>,
    instance_count: u32,
    logged: bool,
    /// VOX-SORT: the unsorted list and its keys (vox_select's output while sorting), the bucket words, the
    /// scatter's indirect args, the two passes and their bind group.
    sort_tmp_buf: wgpu::Buffer,
    sort_key_buf: wgpu::Buffer,
    sort_bucket_buf: wgpu::Buffer,
    sort_args_buf: wgpu::Buffer,
    sort_prefix_pipeline: wgpu::ComputePipeline,
    sort_scatter_pipeline: wgpu::ComputePipeline,
    sort_layout: wgpu::BindGroupLayout,
    sort_bind: Option<wgpu::BindGroup>,
    /// the scatter's group: binding 4 is a stand-in there, the args being its INDIRECT buffer
    sort_scatter_bind: Option<wgpu::BindGroup>,
    sort_dummy_buf: wgpu::Buffer,
    sort_on: bool,
}

impl ForestVox {
    pub fn new(
        device: &wgpu::Device,
        camera_layout: &wgpu::BindGroupLayout,
        color_format: wgpu::TextureFormat,
        sample_count: u32,
        composer: &mut naga_oil::compose::Composer,
    ) -> Self {
        let cols = if trees_from_env() { TREE_COLS } else { 1 };
        Self::with_cols(device, camera_layout, color_format, sample_count, composer, cols)
    }

    /// `new` with an explicit atlas column count (1 or TREE_COLS), for tests that must not depend
    /// on the process environment.
    pub fn with_cols(
        device: &wgpu::Device,
        camera_layout: &wgpu::BindGroupLayout,
        color_format: wgpu::TextureFormat,
        sample_count: u32,
        composer: &mut naga_oil::compose::Composer,
        cols: u32,
    ) -> Self {
        let cols = cols.clamp(1, TREE_COLS);
        let max_slots = MAX_BRICKS * cols;
        let bc = bc::wanted(device);
        let atlas = device.create_texture(&wgpu::TextureDescriptor {
            label: Some("wgr_forest_vox_bricks"),
            size: wgpu::Extent3d { width: BRICK_X * cols, height: BRICK_Y, depth_or_array_layers: BRICK_Z * MAX_BRICKS },
            mip_level_count: 1,
            sample_count: 1,
            dimension: wgpu::TextureDimension::D3,
            // sRGB albedo in rgb (decoded to linear by the sampler), linear opacity in a.
            format: if bc { wgpu::TextureFormat::Bc3RgbaUnormSrgb } else { wgpu::TextureFormat::Rgba8UnormSrgb },
            usage: wgpu::TextureUsages::TEXTURE_BINDING | wgpu::TextureUsages::COPY_DST,
            view_formats: &[],
        });
        let atlas_view = atlas.create_view(&wgpu::TextureViewDescriptor::default());
        let sampler = device.create_sampler(&wgpu::SamplerDescriptor {
            label: Some("wgr_forest_vox_sampler"),
            address_mode_u: wgpu::AddressMode::ClampToEdge,
            address_mode_v: wgpu::AddressMode::ClampToEdge,
            address_mode_w: wgpu::AddressMode::ClampToEdge,
            mag_filter: wgpu::FilterMode::Linear,
            min_filter: wgpu::FilterMode::Linear,
            mipmap_filter: wgpu::MipmapFilterMode::Nearest,
            ..Default::default()
        });
        let out_buf = device.create_buffer(&wgpu::BufferDescriptor {
            label: Some("wgr_forest_vox_out"),
            size: OUT_CAP * 4,
            usage: wgpu::BufferUsages::STORAGE,
            mapped_at_creation: false,
        });
        let sort_list = |label: &'static str, words: u64| {
            device.create_buffer(&wgpu::BufferDescriptor {
                label: Some(label),
                size: words * 4,
                usage: wgpu::BufferUsages::STORAGE,
                mapped_at_creation: false,
            })
        };
        let sort_tmp_buf = sort_list("wgr_forest_vox_sort_tmp", OUT_CAP);
        let sort_key_buf = sort_list("wgr_forest_vox_sort_key", OUT_CAP);
        // zero-initialised: counts start at 0 and the switch word off until prepare writes it
        let sort_bucket_buf = device.create_buffer(&wgpu::BufferDescriptor {
            label: Some("wgr_forest_vox_sort_bucket"),
            size: SORT_WORDS * 4,
            usage: wgpu::BufferUsages::STORAGE | wgpu::BufferUsages::COPY_DST,
            mapped_at_creation: false,
        });
        let sort_args_buf = device.create_buffer(&wgpu::BufferDescriptor {
            label: Some("wgr_forest_vox_sort_args"),
            size: 16,
            usage: wgpu::BufferUsages::STORAGE | wgpu::BufferUsages::INDIRECT,
            mapped_at_creation: false,
        });
        let sort_dummy_buf = sort_list("wgr_forest_vox_sort_dummy", 4);
        let sort_module = device.create_shader_module(wgpu::ShaderModuleDescriptor {
            label: Some("wgr_forest_vox_sort"),
            source: wgpu::ShaderSource::Wgsl(std::borrow::Cow::Borrowed(include_str!("vox_sort.wgsl"))),
        });
        let sort_entry = |binding: u32, read_only: bool| wgpu::BindGroupLayoutEntry {
            binding,
            visibility: wgpu::ShaderStages::COMPUTE,
            ty: wgpu::BindingType::Buffer {
                ty: wgpu::BufferBindingType::Storage { read_only },
                has_dynamic_offset: false,
                min_binding_size: None,
            },
            count: None,
        };
        let sort_layout = device.create_bind_group_layout(&wgpu::BindGroupLayoutDescriptor {
            label: Some("wgr_forest_vox_sort_layout"),
            entries: &[sort_entry(0, false), sort_entry(1, true), sort_entry(2, true), sort_entry(3, false), sort_entry(4, false)],
        });
        let sort_pipeline_layout = device.create_pipeline_layout(&wgpu::PipelineLayoutDescriptor {
            label: Some("wgr_forest_vox_sort_pipeline_layout"),
            bind_group_layouts: &[Some(&sort_layout)],
            immediate_size: 0,
        });
        let sort_pipe = |entry: &'static str| {
            device.create_compute_pipeline(&wgpu::ComputePipelineDescriptor {
                label: Some(entry),
                layout: Some(&sort_pipeline_layout),
                module: &sort_module,
                entry_point: Some(entry),
                compilation_options: Default::default(),
                cache: None,
            })
        };
        let sort_prefix_pipeline = sort_pipe("vs_prefix");
        let sort_scatter_pipeline = sort_pipe("vs_scatter");
        let args_buf = device.create_buffer(&wgpu::BufferDescriptor {
            label: Some("wgr_forest_vox_args"),
            size: 16,
            usage: wgpu::BufferUsages::STORAGE | wgpu::BufferUsages::INDIRECT | wgpu::BufferUsages::COPY_DST,
            mapped_at_creation: false,
        });
        // Zero-initialised, so a slot that never received a mask reads as all clear -- but a
        // slot is only ever referenced after set_brick wrote its brick AND its mask.
        let occ_buf = device.create_buffer(&wgpu::BufferDescriptor {
            label: Some("wgr_forest_vox_occupancy"),
            size: u64::from(max_slots) * (OCC_WORDS as u64) * 4,
            usage: wgpu::BufferUsages::STORAGE | wgpu::BufferUsages::COPY_DST,
            mapped_at_creation: false,
        });

        let season_buf = device.create_buffer(&wgpu::BufferDescriptor {
            label: Some("wgr_forest_vox_season"),
            size: if grove_seasons_from_env() { u64::from(max_slots) * (SEASON_WORDS as u64) * 4 } else { 16 },
            usage: wgpu::BufferUsages::STORAGE | wgpu::BufferUsages::COPY_DST,
            mapped_at_creation: false,
        });

        // The selection compute IS the object cull's classify (same module text, same rules), so
        // the voxel set is exactly the complement of what the main cull now rejects.
        let select_module = device.create_shader_module(wgpu::ShaderModuleDescriptor {
            label: Some("wgr_forest_vox_select"),
            source: wgpu::ShaderSource::Wgsl(crate::gfx3d::cull::si_scale_source(
                std::borrow::Cow::Borrowed(include_str!("../gfx3d/cull.wgsl")), crate::gfx3d::cull::si_cull_kept())),
        });
        let select_pipeline = device.create_compute_pipeline(&wgpu::ComputePipelineDescriptor {
            label: Some("wgr_forest_vox_select"),
            layout: None,
            module: &select_module,
            entry_point: Some("vox_select"),
            compilation_options: Default::default(),
            cache: None,
        });
        let select_layout = select_pipeline.get_bind_group_layout(0);

        let storage = |binding: u32, stages: wgpu::ShaderStages| wgpu::BindGroupLayoutEntry {
            binding,
            visibility: stages,
            ty: wgpu::BindingType::Buffer {
                ty: wgpu::BufferBindingType::Storage { read_only: true },
                has_dynamic_offset: false,
                min_binding_size: None,
            },
            count: None,
        };
        let vf = wgpu::ShaderStages::VERTEX | wgpu::ShaderStages::FRAGMENT;
        let draw_layout = device.create_bind_group_layout(&wgpu::BindGroupLayoutDescriptor {
            label: Some("wgr_forest_vox_layout"),
            entries: &[
                storage(0, vf),
                storage(1, vf),
                storage(2, wgpu::ShaderStages::VERTEX),
                wgpu::BindGroupLayoutEntry {
                    binding: 3,
                    visibility: wgpu::ShaderStages::FRAGMENT,
                    ty: wgpu::BindingType::Texture {
                        sample_type: wgpu::TextureSampleType::Float { filterable: true },
                        view_dimension: wgpu::TextureViewDimension::D3,
                        multisampled: false,
                    },
                    count: None,
                },
                wgpu::BindGroupLayoutEntry {
                    binding: 4,
                    visibility: wgpu::ShaderStages::FRAGMENT,
                    ty: wgpu::BindingType::Sampler(wgpu::SamplerBindingType::Filtering),
                    count: None,
                },
                storage(5, wgpu::ShaderStages::FRAGMENT),
                storage(6, wgpu::ShaderStages::FRAGMENT),
            ],
        });
        let shader = crate::shaders::make_module(
            device,
            composer,
            "wgr_forest_vox_shader",
            include_str!("vox.wgsl"),
            "forest_vox/vox.wgsl",
        );
        // WGR_FOREST_VOX_SHADE: optical-depth scale of the in-brick self-shadow / sky occlusion.
        let shade: f64 = std::env::var("WGR_FOREST_VOX_SHADE")
            .ok()
            .and_then(|v| v.trim().parse::<f64>().ok())
            .filter(|v| v.is_finite() && *v >= 0.0)
            .unwrap_or(4.0);
        // WGR_FOREST_VOX_ALBEDO: albedo gain (tone match to the mesh forest).
        let albedo: f64 = std::env::var("WGR_FOREST_VOX_ALBEDO")
            .ok()
            .and_then(|v| v.trim().parse::<f64>().ok())
            .filter(|v| v.is_finite() && *v > 0.0)
            .unwrap_or(0.6);
        let skip: f64 = if skip_from_env() { 1.0 } else { 0.0 };
        // FOREST-VOX-TURBID (default on; WGR_FOREST_VOX_TURBID=0 = the opaque-dome shading before it):
        // the canopy is lit as the leaf medium it is -- single scattering composited along the view
        // ray, each sample shadowed toward the sun and the sky through the brick, a leaf-cloud phase
        // function -- instead of as one opaque Lambert surface at the hit with an albedo fudge.
        let turbid: f64 = if std::env::var("WGR_FOREST_VOX_TURBID").is_ok_and(|v| v.trim() == "0") { 0.0 } else { 1.0 };
        // WGR_FOREST_VOX_LEAF_T: the leaves' transmitted share of their scattering (forward lobe).
        let leaf_t: f64 = std::env::var("WGR_FOREST_VOX_LEAF_T")
            .ok()
            .and_then(|v| v.trim().parse::<f64>().ok())
            .filter(|v| v.is_finite() && (0.0..=0.5).contains(v))
            .unwrap_or(0.35);
        // WGR_FOREST_VOX_MATERIAL=0: light the volume without the mesh's section material factors.
        let material: f64 = if std::env::var("WGR_FOREST_VOX_MATERIAL").is_ok_and(|v| v.trim() == "0") { 0.0 } else { 1.0 };
        let pipeline_layout = device.create_pipeline_layout(&wgpu::PipelineLayoutDescriptor {
            label: Some("wgr_forest_vox_pipeline_layout"),
            bind_group_layouts: &[Some(camera_layout), Some(&draw_layout)],
            immediate_size: 0,
        });
        let draw_pipeline = device.create_render_pipeline(&wgpu::RenderPipelineDescriptor {
            label: Some("wgr_forest_vox_draw"),
            layout: Some(&pipeline_layout),
            vertex: wgpu::VertexState {
                module: &shader,
                entry_point: Some("vs_vox"),
                compilation_options: Default::default(),
                buffers: &[],
            },
            primitive: wgpu::PrimitiveState {
                topology: wgpu::PrimitiveTopology::TriangleList,
                // The shader discards exit faces itself (see fs_vox).
                cull_mode: None,
                ..Default::default()
            },
            depth_stencil: Some(wgpu::DepthStencilState {
                format: crate::gfx3d::depth_format(device),
                depth_write_enabled: Some(true),
                depth_compare: Some(wgpu::CompareFunction::GreaterEqual), // reversed-Z
                stencil: wgpu::StencilState::default(),
                bias: wgpu::DepthBiasState::default(),
            }),
            multisample: wgpu::MultisampleState { count: sample_count, ..Default::default() },
            fragment: Some(wgpu::FragmentState {
                module: &shader,
                entry_point: Some("fs_vox"),
                compilation_options: wgpu::PipelineCompilationOptions {
                    constants: &[
                        ("vox_shade", shade),
                        ("vox_albedo", albedo),
                        ("vox_skip", skip),
                        ("vox_cols", f64::from(cols)),
                        ("vox_material", material),
                        ("vox_turbid", turbid),
                        ("vox_leaf_t", leaf_t),
                        ("vox_tint", far_forest_tint_from_env()),
                        ("vox_tint_gain", std::env::var("WGR_FAR_FOREST_TINT_GAIN").ok()
                            .and_then(|v| v.trim().parse::<f64>().ok()).filter(|v| v.is_finite() && *v > 0.0)
                            .map(|v| v.min(2.0)).unwrap_or(0.8)),
                        ("vox_debug", if std::env::var("WGR_FOREST_VOX_DEBUG").is_ok_and(|v| v.trim() == "1") { 1.0 } else { 0.0 }),
                    ],
                    ..Default::default()
                },
                targets: &[Some(wgpu::ColorTargetState {
                    format: color_format,
                    blend: None,
                    write_mask: wgpu::ColorWrites::ALL,
                })],
            }),
            multiview_mask: None,
            cache: crate::pipeline_cache::get(device),
        });
        let atlas_bytes = u64::from(BRICK_X * cols) * u64::from(BRICK_Y) * u64::from(BRICK_Z * MAX_BRICKS) * if bc { 1 } else { 4 };
        Self {
            atlas,
            bc,
            atlas_bytes,
            atlas_view,
            sampler,
            table: Vec::new(),
            table_buf: None,
            table_cap: 0,
            table_dirty: false,
            slot_of: HashMap::new(),
            next_slot: 0,
            cols,
            max_slots,
            out_buf,
            out_cap: OUT_CAP,
            args_buf,
            occ_buf,
            season_buf,
            select_pipeline,
            select_layout,
            draw_pipeline,
            draw_layout,
            select_bind: None,
            draw_bind: None,
            instance_count: 0,
            logged: false,
            sort_tmp_buf,
            sort_key_buf,
            sort_bucket_buf,
            sort_args_buf,
            sort_prefix_pipeline,
            sort_scatter_pipeline,
            sort_layout,
            sort_bind: None,
            sort_scatter_bind: None,
            sort_dummy_buf,
            sort_on: false,
        }
    }

    /// Store a model's brick. `bounds` = model-space min xyz, max xyz. Returns the brick slot,
    /// or None when the input is malformed or the atlas is full (the model keeps its mesh).
    pub fn set_brick(
        &mut self,
        queue: &wgpu::Queue,
        model: u32,
        bounds: &[f32],
        texels: &[u32],
        name: &str,
    ) -> Option<u32> {
        // 6 floats = the box; 8 = the box plus the mean section diffuse and ambient (vox.wgsl
        // vox_material). The older 6-float form keeps both at 1.
        // GROVE-SEASONS: a brick may carry SEASON_WORDS more words, its voxels' deciduous leaf share.
        if (bounds.len() != 6 && bounds.len() != 8)
            || (texels.len() != BRICK_TEXELS && texels.len() != BRICK_TEXELS + SEASON_WORDS)
            || model == u32::MAX
        {
            return None;
        }
        let season = &texels[BRICK_TEXELS..];
        let texels = &texels[..BRICK_TEXELS];
        if !bounds.iter().all(|v| v.is_finite()) || (0..3).any(|i| bounds[i + 3] <= bounds[i]) {
            return None;
        }
        // A model re-registered under the same name (world reload, eviction) reuses its slot.
        let slot = match self.slot_of.get(name) {
            Some(&s) => s,
            None => {
                if self.next_slot >= self.max_slots {
                    return None;
                }
                let s = self.next_slot;
                self.next_slot += 1;
                self.slot_of.insert(name.to_owned(), s);
                s
            }
        };
        let origin = wgpu::Origin3d { x: (slot % self.cols) * BRICK_X, y: 0, z: (slot / self.cols) * BRICK_Z };
        let extent = wgpu::Extent3d { width: BRICK_X, height: BRICK_Y, depth_or_array_layers: BRICK_Z };
        let dst = wgpu::TexelCopyTextureInfo { texture: &self.atlas, mip_level: 0, origin, aspect: wgpu::TextureAspect::All };
        if self.bc {
            // FOREST-VOX-BC: 4x4 blocks of each depth slice, 1 byte a voxel instead of 4
            let blocks = bc::encode_brick(texels);
            queue.write_texture(
                dst,
                &blocks,
                wgpu::TexelCopyBufferLayout { offset: 0, bytes_per_row: Some(bc::BC_ROW_BYTES), rows_per_image: Some(bc::BC_ROWS) },
                extent,
            );
        } else {
            queue.write_texture(
                dst,
                bytemuck::cast_slice(texels),
                wgpu::TexelCopyBufferLayout { offset: 0, bytes_per_row: Some(BRICK_X * 4), rows_per_image: Some(BRICK_Y) },
                extent,
            );
        }
        let mask = occupancy_mask(texels);
        queue.write_buffer(&self.occ_buf, u64::from(slot) * (OCC_WORDS as u64) * 4, bytemuck::cast_slice(&mask));
        let season_at = u64::from(slot) * (SEASON_WORDS as u64) * 4;
        let has_season = season.len() == SEASON_WORDS && season_at + (SEASON_WORDS as u64) * 4 <= self.season_buf.size();
        if has_season {
            queue.write_buffer(&self.season_buf, season_at, bytemuck::cast_slice(season));
        }
        let id = model as usize;
        if self.table.len() <= id {
            self.table.resize(id + 1, NO_BRICK);
        }
        self.table[id] = VoxModelGpu {
            slot,
            flags: 0,
            _p0: bounds.get(6).filter(|v| v.is_finite() && **v > 0.0).map_or(0, |v| v.to_bits()),
            _p1: bounds.get(7).filter(|v| v.is_finite() && **v > 0.0).map_or(0, |v| v.to_bits()),
            // bmin.w = 1: this brick has a GROVE-SEASONS deciduous share (vox.wgsl vox_season_on)
            bmin: [bounds[0], bounds[1], bounds[2], if has_season { 1.0 } else { 0.0 }],
            bmax: [bounds[3], bounds[4], bounds[5], 0.0],
        };
        self.table_dirty = true;
        Some(slot)
    }

    /// The LOD resolution at which this model's voxel-replaced levels begin (VoxModel.flags, as f32
    /// bits): the hand-over band starts at max(VOX_MIN_DIST, r / k) metres (vox.wgsl vox_band).
    pub fn set_band_resolution(&mut self, _queue: &wgpu::Queue, model: u32, r_far: f32) {
        if let Some(row) = self.table.get_mut(model as usize) {
            if row.slot != u32::MAX && r_far.is_finite() && r_far > 0.0 {
                row.flags = r_far.to_bits();
                self.table_dirty = true;
            }
        }
    }

    pub fn has_bricks(&self) -> bool {
        self.next_slot > 0 && !self.table.is_empty()
    }

    /// Per frame, before the dispatch: reset the indirect count, upload the table if it moved,
    /// and rebuild both bind groups over the cull's CURRENT buffers (they can be reallocated
    /// whenever the instance or table arrays grow, so they are not cached across frames).
    pub fn prepare(
        &mut self,
        device: &wgpu::Device,
        queue: &wgpu::Queue,
        inputs: Option<(&wgpu::Buffer, &wgpu::Buffer, &wgpu::Buffer, &wgpu::Buffer, u32)>,
    ) -> Option<String> {
        self.select_bind = None;
        self.draw_bind = None;
        self.sort_bind = None;
        self.sort_scatter_bind = None;
        self.instance_count = 0;
        if !self.has_bricks() {
            return None;
        }
        let (params, instances, models, lods, count) = inputs?;
        if count == 0 {
            return None;
        }
        // Every swept instance can be a voxel instance at most once, so a list as long as the
        // sweep never overflows (vox_select's bounds check is then a guard, never a cut).
        let mut grew_line = None;
        if u64::from(count) > self.out_cap {
            let cap = u64::from(count).next_power_of_two();
            self.out_buf = device.create_buffer(&wgpu::BufferDescriptor {
                label: Some("wgr_forest_vox_out"),
                size: cap * 4,
                usage: wgpu::BufferUsages::STORAGE,
                mapped_at_creation: false,
            });
            grew_line = Some(format!("FOREST-VOX visible list grown to {} instances ({} swept)", cap, count));
            self.out_cap = cap;
            for (buf, label) in [(&mut self.sort_tmp_buf, "wgr_forest_vox_sort_tmp"), (&mut self.sort_key_buf, "wgr_forest_vox_sort_key")] {
                *buf = device.create_buffer(&wgpu::BufferDescriptor {
                    label: Some(label),
                    size: cap * 4,
                    usage: wgpu::BufferUsages::STORAGE,
                    mapped_at_creation: false,
                });
            }
        }
        let bytes = (self.table.len() * std::mem::size_of::<VoxModelGpu>()) as u64;
        if self.table_buf.is_none() || self.table_cap < bytes {
            let cap = bytes.next_power_of_two().max(1024);
            self.table_buf = Some(device.create_buffer(&wgpu::BufferDescriptor {
                label: Some("wgr_forest_vox_models"),
                size: cap,
                usage: wgpu::BufferUsages::STORAGE | wgpu::BufferUsages::COPY_DST,
                mapped_at_creation: false,
            }));
            self.table_cap = cap;
            self.table_dirty = true;
        }
        let table_buf = self.table_buf.as_ref()?;
        if self.table_dirty {
            queue.write_buffer(table_buf, 0, bytemuck::cast_slice(&self.table));
            self.table_dirty = false;
        }
        queue.write_buffer(&self.args_buf, 0, bytemuck::cast_slice(&[BOX_VERTS, 0u32, 0, 0]));
        // VOX-SORT: the switch word vox_select reads; while sorting it files into the unsorted list
        self.sort_on = sort_from_env();
        queue.write_buffer(&self.sort_bucket_buf, 2 * SORT_BUCKETS * 4, bytemuck::cast_slice(&[u32::from(self.sort_on)]));
        let select_list = if self.sort_on { &self.sort_tmp_buf } else { &self.out_buf };
        self.select_bind = Some(device.create_bind_group(&wgpu::BindGroupDescriptor {
            label: Some("wgr_forest_vox_select_bind"),
            layout: &self.select_layout,
            entries: &[
                wgpu::BindGroupEntry { binding: 0, resource: params.as_entire_binding() },
                wgpu::BindGroupEntry { binding: 1, resource: instances.as_entire_binding() },
                wgpu::BindGroupEntry { binding: 2, resource: models.as_entire_binding() },
                wgpu::BindGroupEntry { binding: 3, resource: lods.as_entire_binding() },
                wgpu::BindGroupEntry { binding: 10, resource: table_buf.as_entire_binding() },
                wgpu::BindGroupEntry { binding: 11, resource: select_list.as_entire_binding() },
                wgpu::BindGroupEntry { binding: 12, resource: self.args_buf.as_entire_binding() },
                wgpu::BindGroupEntry { binding: 15, resource: self.sort_key_buf.as_entire_binding() },
                wgpu::BindGroupEntry { binding: 16, resource: self.sort_bucket_buf.as_entire_binding() },
            ],
        }));
        if self.sort_on {
            let group = |args: &wgpu::Buffer| {
                device.create_bind_group(&wgpu::BindGroupDescriptor {
                    label: Some("wgr_forest_vox_sort_bind"),
                    layout: &self.sort_layout,
                    entries: &[
                        wgpu::BindGroupEntry { binding: 0, resource: self.sort_bucket_buf.as_entire_binding() },
                        wgpu::BindGroupEntry { binding: 1, resource: self.sort_tmp_buf.as_entire_binding() },
                        wgpu::BindGroupEntry { binding: 2, resource: self.sort_key_buf.as_entire_binding() },
                        wgpu::BindGroupEntry { binding: 3, resource: self.out_buf.as_entire_binding() },
                        wgpu::BindGroupEntry { binding: 4, resource: args.as_entire_binding() },
                    ],
                })
            };
            self.sort_bind = Some(group(&self.sort_args_buf));
            self.sort_scatter_bind = Some(group(&self.sort_dummy_buf));
        }
        self.draw_bind = Some(device.create_bind_group(&wgpu::BindGroupDescriptor {
            label: Some("wgr_forest_vox_draw_bind"),
            layout: &self.draw_layout,
            entries: &[
                wgpu::BindGroupEntry { binding: 0, resource: instances.as_entire_binding() },
                wgpu::BindGroupEntry { binding: 1, resource: table_buf.as_entire_binding() },
                wgpu::BindGroupEntry { binding: 2, resource: self.out_buf.as_entire_binding() },
                wgpu::BindGroupEntry { binding: 3, resource: wgpu::BindingResource::TextureView(&self.atlas_view) },
                wgpu::BindGroupEntry { binding: 4, resource: wgpu::BindingResource::Sampler(&self.sampler) },
                wgpu::BindGroupEntry { binding: 5, resource: self.occ_buf.as_entire_binding() },
                wgpu::BindGroupEntry { binding: 6, resource: self.season_buf.as_entire_binding() },
            ],
        }));
        self.instance_count = count;
        if grew_line.is_some() {
            return grew_line;
        }
        if !self.logged {
            self.logged = true;
            return Some(format!(
                "FOREST-VOX live: {} brick(s), {} model row(s), {} instances swept; atlas {} ({:.1} MB, {} slots)",
                self.next_slot,
                self.table.len(),
                count,
                if self.bc { "BC3" } else { "Rgba8" },
                self.atlas_bytes as f64 / 1048576.0,
                self.max_slots
            ));
        }
        None
    }

    pub fn dispatch(&self, encoder: &mut wgpu::CommandEncoder) {
        let Some(bind) = &self.select_bind else { return };
        if self.instance_count == 0 {
            return;
        }
        let mut pass = encoder.begin_compute_pass(&wgpu::ComputePassDescriptor {
            label: Some("wgr_forest_vox_select"),
            timestamp_writes: None,
        });
        pass.set_pipeline(&self.select_pipeline);
        pass.set_bind_group(0, bind, &[]);
        pass.dispatch_workgroups(self.instance_count.div_ceil(64), 1, 1);
        drop(pass);
        // VOX-SORT: front to back into the draw's list (separate passes: the scatter's indirect args are the
        // prefix pass's storage output)
        let (Some(sort), Some(scatter)) = (&self.sort_bind, &self.sort_scatter_bind) else { return };
        {
            let mut pass = encoder.begin_compute_pass(&wgpu::ComputePassDescriptor {
                label: Some("wgr_forest_vox_sort_prefix"),
                timestamp_writes: None,
            });
            pass.set_pipeline(&self.sort_prefix_pipeline);
            pass.set_bind_group(0, sort, &[]);
            pass.dispatch_workgroups(1, 1, 1);
        }
        let mut pass = encoder.begin_compute_pass(&wgpu::ComputePassDescriptor {
            label: Some("wgr_forest_vox_sort_scatter"),
            timestamp_writes: None,
        });
        pass.set_pipeline(&self.sort_scatter_pipeline);
        pass.set_bind_group(0, scatter, &[]);
        pass.dispatch_workgroups_indirect(&self.sort_args_buf, 0);
    }

    pub fn draw(&self, pass: &mut wgpu::RenderPass<'_>, camera_bind: &wgpu::BindGroup, camera_offset: u32) {
        let Some(bind) = &self.draw_bind else { return };
        pass.set_pipeline(&self.draw_pipeline);
        pass.set_bind_group(0, camera_bind, &[camera_offset]);
        pass.set_bind_group(1, bind, &[]);
        pass.draw_indirect(&self.args_buf, 0);
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn vox_shader_and_cull_select_validate() {
        // The draw shader composes against the real frame module; the select entry is the
        // cull module's own text.
        let mut composer = crate::shaders::build_composer();
        let module = composer
            .make_naga_module(naga_oil::compose::NagaModuleDescriptor {
                source: include_str!("vox.wgsl"),
                file_path: "forest_vox/vox.wgsl",
                shader_defs: crate::shaders::shader_defs(),
                ..Default::default()
            })
            .map_err(|e| e.emit_to_string(&composer))
            .expect("vox.wgsl composes");
        let mut v = naga::valid::Validator::new(naga::valid::ValidationFlags::all(), naga::valid::Capabilities::all());
        v.validate(&module).expect("vox.wgsl validates");
        // The EARLY_DEPTH entry attribute (composed only on SHADER_EARLY_DEPTH_TEST devices, where a
        // rejected attribute would take the renderer down at start-up): the same conservative form
        // with a frag_depth output must parse and validate.
        let src = include_str!("vox.wgsl");
        assert!(src.contains("#ifdef EARLY_DEPTH
@early_depth_test(less_equal)
#endif
fn fs_vox"));
        let probe = naga::front::wgsl::parse_str(
            "struct O { @location(0) c: vec4<f32>, @builtin(frag_depth) d: f32 };
             @fragment @early_depth_test(less_equal) fn f(@builtin(position) p: vec4<f32>) -> O {
             var o: O; o.c = vec4<f32>(1.0); o.d = p.z * 0.5; return o; }",
        )
        .expect("conservative early depth parses");
        assert!(probe.entry_points[0].early_depth_test.is_some());
        naga::valid::Validator::new(naga::valid::ValidationFlags::all(), naga::valid::Capabilities::all())
            .validate(&probe)
            .expect("conservative early depth validates");
        let cull = naga::front::wgsl::parse_str(include_str!("../gfx3d/cull.wgsl")).expect("cull.wgsl parses");
        assert!(cull.entry_points.iter().any(|e| e.name == "vox_select"));
        let mut v = naga::valid::Validator::new(naga::valid::ValidationFlags::all(), naga::valid::Capabilities::all());
        v.validate(&cull).expect("cull.wgsl validates with vox_select");
        let sort = naga::front::wgsl::parse_str(include_str!("vox_sort.wgsl")).expect("vox_sort.wgsl parses");
        naga::valid::Validator::new(naga::valid::ValidationFlags::all(), naga::valid::Capabilities::all())
            .validate(&sort)
            .expect("vox_sort.wgsl validates");
        // the two sides of the bucket count agree
        assert!(include_str!("../gfx3d/cull.wgsl").contains(&format!("const VOX_SORT_BUCKETS: u32 = {SORT_BUCKETS}u;")));
        assert!(include_str!("vox_sort.wgsl").contains(&format!("const BUCKETS: u32 = {SORT_BUCKETS}u;")));
    }

    // A validated module is not a valid pipeline (an interface mismatch only shows at pipeline
    // creation, which takes the renderer down at start-up): build both on a real device.
    #[test]
    fn vox_pipelines_build_and_a_brick_lands() {
        let instance = wgpu::Instance::new(wgpu::InstanceDescriptor::new_without_display_handle_from_env());
        let Ok(adapter) = pollster::block_on(instance.request_adapter(&wgpu::RequestAdapterOptions {
            power_preference: wgpu::PowerPreference::default(),
            compatible_surface: None,
            force_fallback_adapter: false,
            apply_limit_buckets: false,
        })) else {
            return;
        };
        let Ok((device, queue)) = pollster::block_on(adapter.request_device(&wgpu::DeviceDescriptor {
            // The camera group alone carries 16 sampled textures; the game asks for the adapter's limits.
            required_limits: adapter.limits(),
            // FOREST-VOX-BC where the adapter has it (the atlas is then BC3, a quarter of the bytes)
            required_features: adapter.features()
                & (wgpu::Features::TEXTURE_COMPRESSION_BC | wgpu::Features::TEXTURE_COMPRESSION_BC_SLICED_3D),
            ..Default::default()
        })) else {
            return;
        };
        // The camera group's 16 sampled textures plus the brick atlas: a software adapter
        // (lavapipe/llvmpipe on a headless box) stops at 16 and cannot build the draw pipeline at
        // all, which says nothing about this code. The GPUs the game runs on allow far more.
        let sampled = device.limits().max_sampled_textures_per_shader_stage;
        if sampled < 17 {
            eprintln!("skipped: the adapter allows only {sampled} sampled textures per stage");
            return;
        }
        let camera_layout = crate::gfx3d::camera_layout_for_tests(&device);
        let mut composer = crate::shaders::build_composer();
        let mut vox = ForestVox::new(&device, &camera_layout, crate::HDR_FORMAT, 1, &mut composer);
        assert!(!vox.has_bricks());
        let rgba_bytes = u64::from(BRICK_X) * u64::from(BRICK_Y) * u64::from(BRICK_Z * MAX_BRICKS) * 4;
        assert_eq!(vox.atlas_bytes, if bc::wanted(&device) { rgba_bytes / 4 } else { rgba_bytes });
        let texels = vec![0x80406020u32; BRICK_TEXELS];
        assert_eq!(vox.set_brick(&queue, 3, &[-25.0, 0.0, -25.0, 25.0, 20.0, 25.0], &texels, "les"), Some(0));
        // Same name reuses its slot; malformed bounds are refused.
        assert_eq!(vox.set_brick(&queue, 7, &[-25.0, 0.0, -25.0, 25.0, 20.0, 25.0], &texels, "les"), Some(0));
        assert_eq!(vox.set_brick(&queue, 8, &[1.0, 0.0, 0.0, 0.0, 1.0, 1.0], &texels, "x"), None);
        assert!(vox.has_bricks());
        // WGR_FOREST_VOX_TREES's atlas: four columns, 128 slots; slot 5 lands in column 1, row 1,
        // and the 129th distinct model is refused (it keeps its mesh).
        let mut trees = ForestVox::with_cols(&device, &camera_layout, crate::HDR_FORMAT, 1, &mut composer, TREE_COLS);
        for i in 0..MAX_BRICKS * TREE_COLS {
            let name = format!("tree{i}");
            assert_eq!(trees.set_brick(&queue, i, &[-5.0, 0.0, -5.0, 5.0, 15.0, 5.0], &texels, &name), Some(i));
        }
        assert_eq!(trees.set_brick(&queue, 999, &[-5.0, 0.0, -5.0, 5.0, 15.0, 5.0], &texels, "one_too_many"), None);
        device.poll(wgpu::PollType::wait_indefinitely()).unwrap();
    }

    // VOX-SORT: the counting sort on a real device -- every entry once, keys non-decreasing, counts left at zero.
    #[test]
    fn vox_sort_orders_by_bucket() {
        use wgpu::util::DeviceExt;
        let instance = wgpu::Instance::new(wgpu::InstanceDescriptor::new_without_display_handle_from_env());
        let Ok(adapter) = pollster::block_on(instance.request_adapter(&wgpu::RequestAdapterOptions {
            power_preference: wgpu::PowerPreference::default(),
            compatible_surface: None,
            force_fallback_adapter: false,
            apply_limit_buckets: false,
        })) else {
            return;
        };
        let Ok((device, queue)) = pollster::block_on(adapter.request_device(&wgpu::DeviceDescriptor::default())) else {
            return;
        };
        let n = 5_000usize;
        let mut s = 0x9e37_79b9u32;
        let keys: Vec<u32> = (0..n)
            .map(|_| {
                s ^= s << 13;
                s ^= s >> 17;
                s ^= s << 5;
                if s % 7 == 0 { 3 } else { s % SORT_BUCKETS as u32 } // a crowded bucket too
            })
            .collect();
        let idx: Vec<u32> = (0..n as u32).map(|i| i * 3 + 1).collect();
        let mut words = vec![0u32; SORT_WORDS as usize];
        for &k in &keys {
            words[k as usize] += 1;
        }
        words[2 * SORT_BUCKETS as usize] = 1;
        let storage = wgpu::BufferUsages::STORAGE | wgpu::BufferUsages::COPY_SRC;
        let init = |c: &[u32], usage| {
            device.create_buffer_init(&wgpu::util::BufferInitDescriptor { label: None, contents: bytemuck::cast_slice(c), usage })
        };
        let bucket = init(&words, storage);
        let tmp = init(&idx, storage);
        let key = init(&keys, storage);
        let sorted = init(&vec![u32::MAX; n], storage);
        let args = init(&[0u32; 4], storage | wgpu::BufferUsages::INDIRECT);
        let module = device.create_shader_module(wgpu::ShaderModuleDescriptor {
            label: None,
            source: wgpu::ShaderSource::Wgsl(std::borrow::Cow::Borrowed(include_str!("vox_sort.wgsl"))),
        });
        let entry = |binding: u32, read_only: bool| wgpu::BindGroupLayoutEntry {
            binding,
            visibility: wgpu::ShaderStages::COMPUTE,
            ty: wgpu::BindingType::Buffer {
                ty: wgpu::BufferBindingType::Storage { read_only },
                has_dynamic_offset: false,
                min_binding_size: None,
            },
            count: None,
        };
        let bgl = device.create_bind_group_layout(&wgpu::BindGroupLayoutDescriptor {
            label: None,
            entries: &[entry(0, false), entry(1, true), entry(2, true), entry(3, false), entry(4, false)],
        });
        let pl = device.create_pipeline_layout(&wgpu::PipelineLayoutDescriptor {
            label: None,
            bind_group_layouts: &[Some(&bgl)],
            immediate_size: 0,
        });
        let pipe = |e: &str| {
            device.create_compute_pipeline(&wgpu::ComputePipelineDescriptor {
                label: None,
                layout: Some(&pl),
                module: &module,
                entry_point: Some(e),
                compilation_options: Default::default(),
                cache: None,
            })
        };
        let (prefix, scatter) = (pipe("vs_prefix"), pipe("vs_scatter"));
        let bind = |_p: &wgpu::ComputePipeline, a: &wgpu::Buffer| {
            device.create_bind_group(&wgpu::BindGroupDescriptor {
                label: None,
                layout: &bgl,
                entries: &[
                    wgpu::BindGroupEntry { binding: 0, resource: bucket.as_entire_binding() },
                    wgpu::BindGroupEntry { binding: 1, resource: tmp.as_entire_binding() },
                    wgpu::BindGroupEntry { binding: 2, resource: key.as_entire_binding() },
                    wgpu::BindGroupEntry { binding: 3, resource: sorted.as_entire_binding() },
                    wgpu::BindGroupEntry { binding: 4, resource: a.as_entire_binding() },
                ],
            })
        };
        let dummy = init(&[0u32; 4], storage);
        let (bp, bs) = (bind(&prefix, &args), bind(&scatter, &dummy));
        let mut enc = device.create_command_encoder(&Default::default());
        {
            let mut pass = enc.begin_compute_pass(&Default::default());
            pass.set_pipeline(&prefix);
            pass.set_bind_group(0, &bp, &[]);
            pass.dispatch_workgroups(1, 1, 1);
        }
        {
            let mut pass = enc.begin_compute_pass(&Default::default());
            pass.set_pipeline(&scatter);
            pass.set_bind_group(0, &bs, &[]);
            pass.dispatch_workgroups_indirect(&args, 0);
        }
        let read = |b: &wgpu::Buffer, enc: &mut wgpu::CommandEncoder| {
            let r = device.create_buffer(&wgpu::BufferDescriptor {
                label: None,
                size: b.size(),
                usage: wgpu::BufferUsages::COPY_DST | wgpu::BufferUsages::MAP_READ,
                mapped_at_creation: false,
            });
            enc.copy_buffer_to_buffer(b, 0, &r, 0, b.size());
            r
        };
        let (rs, rb) = (read(&sorted, &mut enc), read(&bucket, &mut enc));
        queue.submit([enc.finish()]);
        let get = |r: &wgpu::Buffer| -> Vec<u32> {
            r.slice(..).map_async(wgpu::MapMode::Read, |_| {});
            device.poll(wgpu::PollType::wait_indefinitely()).unwrap();
            bytemuck::cast_slice(&r.slice(..).get_mapped_range().unwrap()).to_vec()
        };
        let out = get(&rs);
        let b = get(&rb);
        assert_eq!(b[2 * SORT_BUCKETS as usize + 1], n as u32, "total");
        assert!(b[..SORT_BUCKETS as usize].iter().all(|c| *c == 0), "counts zeroed for the next frame");
        let key_of: std::collections::HashMap<u32, u32> = idx.iter().copied().zip(keys.iter().copied()).collect();
        let mut seen = std::collections::HashSet::new();
        let mut last = 0;
        for v in &out {
            let k = *key_of.get(v).expect("every slot written with an input entry");
            assert!(k >= last, "front to back");
            last = k;
            assert!(seen.insert(*v), "each entry once");
        }
        assert_eq!(seen.len(), n);
    }

    fn cell_bit(mask: &[u32; OCC_WORDS], cx: u32, cy: u32, cz: u32) -> bool {
        let bit = (cx + COARSE_X * (cy + COARSE_Y * cz)) as usize;
        mask[bit / 32] & (1 << (bit % 32)) != 0
    }

    #[test]
    fn occupancy_mask_covers_the_filter_footprint() {
        assert_eq!(OCC_WORDS, 64);
        let mut texels = vec![0x00ff_ffffu32; BRICK_TEXELS]; // colour but zero opacity
        assert!(occupancy_mask(&texels).iter().all(|w| *w == 0), "zero opacity is clear");
        let at = |x: u32, y: u32, z: u32| (x + BRICK_X * (y + BRICK_Y * z)) as usize;
        // x = 10 sits inside cell 2 (voxels 8..11) and is not read from cell 3 (11..16 starts at 11):
        // only cell 2 on x. x = 12 is the first voxel of cell 3 and the "+1" of cell 2: both.
        texels[at(10, 5, 40)] = 0x0100_0000;
        texels[at(12, 5, 40)] = 0x0100_0000;
        let m = occupancy_mask(&texels);
        // y = 5: cell 1 (4..7) owns it; cell 0 reads up to voxel 4; cell 2 reads from 7. -> only 1.
        // z = 40: first voxel of cell 10 and the "+1" of cell 9. -> 9 and 10.
        for cz in 0..COARSE_Z {
            for cy in 0..COARSE_Y {
                for cx in 0..COARSE_X {
                    let want = (cx == 2 || cx == 3) && cy == 1 && (cz == 9 || cz == 10);
                    assert_eq!(cell_bit(&m, cx, cy, cz), want, "cell {cx},{cy},{cz}");
                }
            }
        }
        // Brute force over a pseudo-random sparse brick: every cell bit equals "some voxel in the
        // grown cell is solid", and every solid voxel's own cell is set.
        let mut s = 0x1234_5678u32;
        let mut texels = vec![0u32; BRICK_TEXELS];
        for v in texels.iter_mut() {
            s ^= s << 13;
            s ^= s >> 17;
            s ^= s << 5;
            if s % 97 == 0 {
                *v = 0x2000_0000;
            }
        }
        let m = occupancy_mask(&texels);
        for cz in 0..COARSE_Z as i32 {
            for cy in 0..COARSE_Y as i32 {
                for cx in 0..COARSE_X as i32 {
                    let mut any = false;
                    for z in 0..BRICK_Z as i32 {
                        for y in 0..BRICK_Y as i32 {
                            for x in 0..BRICK_X as i32 {
                                let inside = |p: i32, c: i32| p >= 4 * c - 1 && p <= 4 * c + 4;
                                if inside(x, cx) && inside(y, cy) && inside(z, cz) {
                                    any |= texels[at(x as u32, y as u32, z as u32)] >> 24 != 0;
                                }
                            }
                        }
                    }
                    assert_eq!(cell_bit(&m, cx as u32, cy as u32, cz as u32), any);
                }
            }
        }
        assert!(occupancy_mask(&[0u32; 4]).iter().all(|w| *w == 0), "wrong size is clear, not a panic");
    }

    #[test]
    fn gpu_struct_is_48_bytes() {
        assert_eq!(std::mem::size_of::<VoxModelGpu>(), 48);
        assert_eq!(BRICK_TEXELS, 64 * 32 * 64);
    }
}
