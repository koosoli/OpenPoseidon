//! MOSS (WGR_MOSS): moss fibres and a moss tint on stone, rocks, stumps and trunk bases in shaded,
//! damp places. See moss.wgsl for the habitat and the three passes.
//!
//! Runs in the world segment after the opaque world (the god-ray / tunnel-haze slot), above water,
//! at 1x MSAA only (the scatter reads the scene colour and the depth single-sampled; at MSAA it
//! says so once and stays off).
//!
//! Levers (live through triRenderTune): WGR_MOSS (default 1; 0 = off), WGR_MOSS_DENSITY (habitat gain, 1),
//! WGR_MOSS_TINT (tint strength, 1), WGR_MOSS_RANGE (fibre range, m, 2), WGR_MOSS_TINT_RANGE
//! (m, 160), WGR_MOSS_HEIGHT (fibre height, m, 0.012), WGR_MOSS_CELL (tuft spacing, m, 0.011).
//!
//! After codevember-2026 05-moss (MIT, Adam Chernick); see THIRD_PARTY_NOTICES.md.

use bytemuck::{Pod, Zeroable};

pub const MAX_EXCLUSIONS: usize = 32;
pub const MAX_TUFTS: u32 = 65536;
const TUFT_BYTES: u64 = 48;

#[repr(C)]
#[derive(Clone, Copy, Pod, Zeroable)]
struct MossUniform {
    inv_view_proj: [[f32; 4]; 4],
    view_proj: [[f32; 4]; 4],
    cam_pos: [f32; 4],
    terrain: [f32; 4],
    dims: [f32; 4],
    look: [f32; 4],
    fibre: [f32; 4],
    /// x0, z0, cell (m), size (texels); size 0 = no grid yet (no moss)
    grid: [f32; 4],
    exclusions: [[f32; 4]; MAX_EXCLUSIONS],
}

pub fn enabled() -> bool {
    crate::tunables::tune_flag("WGR_MOSS", true)
}

/// Column-major 4x4 inverse (cofactor expansion). None when singular.
pub fn invert(m: [[f32; 4]; 4]) -> Option<[[f32; 4]; 4]> {
    let a: [f64; 16] = std::array::from_fn(|i| m[i / 4][i % 4] as f64);
    let mut inv = [0f64; 16];
    inv[0] = a[5] * a[10] * a[15] - a[5] * a[11] * a[14] - a[9] * a[6] * a[15] + a[9] * a[7] * a[14] + a[13] * a[6] * a[11] - a[13] * a[7] * a[10];
    inv[4] = -a[4] * a[10] * a[15] + a[4] * a[11] * a[14] + a[8] * a[6] * a[15] - a[8] * a[7] * a[14] - a[12] * a[6] * a[11] + a[12] * a[7] * a[10];
    inv[8] = a[4] * a[9] * a[15] - a[4] * a[11] * a[13] - a[8] * a[5] * a[15] + a[8] * a[7] * a[13] + a[12] * a[5] * a[11] - a[12] * a[7] * a[9];
    inv[12] = -a[4] * a[9] * a[14] + a[4] * a[10] * a[13] + a[8] * a[5] * a[14] - a[8] * a[6] * a[13] - a[12] * a[5] * a[10] + a[12] * a[6] * a[9];
    inv[1] = -a[1] * a[10] * a[15] + a[1] * a[11] * a[14] + a[9] * a[2] * a[15] - a[9] * a[3] * a[14] - a[13] * a[2] * a[11] + a[13] * a[3] * a[10];
    inv[5] = a[0] * a[10] * a[15] - a[0] * a[11] * a[14] - a[8] * a[2] * a[15] + a[8] * a[3] * a[14] + a[12] * a[2] * a[11] - a[12] * a[3] * a[10];
    inv[9] = -a[0] * a[9] * a[15] + a[0] * a[11] * a[13] + a[8] * a[1] * a[15] - a[8] * a[3] * a[13] - a[12] * a[1] * a[11] + a[12] * a[3] * a[9];
    inv[13] = a[0] * a[9] * a[14] - a[0] * a[10] * a[13] - a[8] * a[1] * a[14] + a[8] * a[2] * a[13] + a[12] * a[1] * a[10] - a[12] * a[2] * a[9];
    inv[2] = a[1] * a[6] * a[15] - a[1] * a[7] * a[14] - a[5] * a[2] * a[15] + a[5] * a[3] * a[14] + a[13] * a[2] * a[7] - a[13] * a[3] * a[6];
    inv[6] = -a[0] * a[6] * a[15] + a[0] * a[7] * a[14] + a[4] * a[2] * a[15] - a[4] * a[3] * a[14] - a[12] * a[2] * a[7] + a[12] * a[3] * a[6];
    inv[10] = a[0] * a[5] * a[15] - a[0] * a[7] * a[13] - a[4] * a[1] * a[15] + a[4] * a[3] * a[13] + a[12] * a[1] * a[7] - a[12] * a[3] * a[5];
    inv[14] = -a[0] * a[5] * a[14] + a[0] * a[6] * a[13] + a[4] * a[1] * a[14] - a[4] * a[2] * a[13] - a[12] * a[1] * a[6] + a[12] * a[2] * a[5];
    inv[3] = -a[1] * a[6] * a[11] + a[1] * a[7] * a[10] + a[5] * a[2] * a[11] - a[5] * a[3] * a[10] - a[9] * a[2] * a[7] + a[9] * a[3] * a[6];
    inv[7] = a[0] * a[6] * a[11] - a[0] * a[7] * a[10] - a[4] * a[2] * a[11] + a[4] * a[3] * a[10] + a[8] * a[2] * a[7] - a[8] * a[3] * a[6];
    inv[11] = -a[0] * a[5] * a[11] + a[0] * a[7] * a[9] + a[4] * a[1] * a[11] - a[4] * a[3] * a[9] - a[8] * a[1] * a[7] + a[8] * a[3] * a[5];
    inv[15] = a[0] * a[5] * a[10] - a[0] * a[6] * a[9] - a[4] * a[1] * a[10] + a[4] * a[2] * a[9] + a[8] * a[1] * a[6] - a[8] * a[2] * a[5];
    let det = a[0] * inv[0] + a[1] * inv[4] + a[2] * inv[8] + a[3] * inv[12];
    if !(det.abs() > 1e-30) || !det.is_finite() {
        return None;
    }
    let out: [[f32; 4]; 4] = std::array::from_fn(|c| std::array::from_fn(|r| (inv[c * 4 + r] / det) as f32));
    out.iter().flatten().all(|v| v.is_finite()).then_some(out)
}

fn mul(m: &[[f32; 4]; 4], v: [f32; 4]) -> [f32; 4] {
    std::array::from_fn(|r| (0..4).map(|c| m[c][r] * v[c]).sum())
}

/// Metres per pixel at 1 m, from the camera-relative inverse projection (near plane = ndc.z 0).
fn metres_per_pixel(ivp: &[[f32; 4]; 4], height: u32) -> f32 {
    let un = |y: f32| {
        let h = mul(ivp, [0.0, y, 0.0, 1.0]);
        [h[0] / h[3], h[1] / h[3], h[2] / h[3]]
    };
    let a = un(0.0);
    let b = un(2.0 / height.max(1) as f32);
    let d = ((a[0] - b[0]).powi(2) + (a[1] - b[1]).powi(2) + (a[2] - b[2]).powi(2)).sqrt();
    let n = (a[0] * a[0] + a[1] * a[1] + a[2] * a[2]).sqrt();
    if n > 1e-9 && d.is_finite() { d / n } else { 0.0015 }
}

/// What the habitat needs from the terrain: world origin, grid, heightmap size, and the views.
pub struct MossTerrain {
    pub origin: [f32; 2],
    pub grid: f32,
    pub hm_size: (u32, u32),
    pub present: bool,
}

pub struct Moss {
    tint_layout: wgpu::BindGroupLayout,
    emit_layout: wgpu::BindGroupLayout,
    fibre_u_layout: wgpu::BindGroupLayout,
    fibre_t_layout: wgpu::BindGroupLayout,
    tint: wgpu::RenderPipeline,
    emit: wgpu::ComputePipeline,
    fibre: wgpu::RenderPipeline,
    uniform: wgpu::Buffer,
    tufts: wgpu::Buffer,
    args: wgpu::Buffer,
    exclusions: Vec<[f32; 4]>,
    grid: [f32; 4],
    grid_tex: Option<(wgpu::Texture, wgpu::TextureView, u32)>,
    grid_dummy: wgpu::TextureView,
}

impl Moss {
    pub fn new(device: &wgpu::Device, hdr_format: wgpu::TextureFormat, depth_format: wgpu::TextureFormat) -> Self {
        let shader = device.create_shader_module(wgpu::ShaderModuleDescriptor {
            label: Some("wgr_moss_shader"),
            source: wgpu::ShaderSource::Wgsl(include_str!("moss.wgsl").into()),
        });
        let tex = |binding: u32, vis: wgpu::ShaderStages, depth: bool| wgpu::BindGroupLayoutEntry {
            binding,
            visibility: vis,
            ty: wgpu::BindingType::Texture {
                sample_type: if depth { wgpu::TextureSampleType::Depth } else { wgpu::TextureSampleType::Float { filterable: false } },
                view_dimension: wgpu::TextureViewDimension::D2,
                multisampled: false,
            },
            count: None,
        };
        let uni = |binding: u32, vis: wgpu::ShaderStages| wgpu::BindGroupLayoutEntry {
            binding,
            visibility: vis,
            ty: wgpu::BindingType::Buffer { ty: wgpu::BufferBindingType::Uniform, has_dynamic_offset: false, min_binding_size: None },
            count: None,
        };
        let sto = |binding: u32, vis: wgpu::ShaderStages, read_only: bool| wgpu::BindGroupLayoutEntry {
            binding,
            visibility: vis,
            ty: wgpu::BindingType::Buffer { ty: wgpu::BufferBindingType::Storage { read_only }, has_dynamic_offset: false, min_binding_size: None },
            count: None,
        };
        let f = wgpu::ShaderStages::FRAGMENT;
        let c = wgpu::ShaderStages::COMPUTE;
        let v = wgpu::ShaderStages::VERTEX;
        let tint_layout = device.create_bind_group_layout(&wgpu::BindGroupLayoutDescriptor {
            label: Some("wgr_moss_tint_layout"),
            entries: &[uni(0, f), tex(1, f, true), tex(2, f, false), tex(3, f, false), tex(7, f, false)],
        });
        let emit_layout = device.create_bind_group_layout(&wgpu::BindGroupLayoutDescriptor {
            label: Some("wgr_moss_emit_layout"),
            entries: &[uni(0, c), tex(1, c, true), tex(2, c, false), tex(3, c, false), tex(4, c, false), sto(5, c, false), sto(6, c, false), tex(7, c, false)],
        });
        let fibre_u_layout = device.create_bind_group_layout(&wgpu::BindGroupLayoutDescriptor {
            label: Some("wgr_moss_fibre_u_layout"),
            entries: &[uni(0, v)],
        });
        let fibre_t_layout = device.create_bind_group_layout(&wgpu::BindGroupLayoutDescriptor {
            label: Some("wgr_moss_fibre_t_layout"),
            entries: &[sto(0, v, true)],
        });
        let pl = |label: &str, groups: &[Option<&wgpu::BindGroupLayout>]| {
            device.create_pipeline_layout(&wgpu::PipelineLayoutDescriptor { label: Some(label), bind_group_layouts: groups, immediate_size: 0 })
        };
        let tint_pl = pl("wgr_moss_tint_pl", &[Some(&tint_layout)]);
        let emit_pl = pl("wgr_moss_emit_pl", &[Some(&emit_layout)]);
        let fibre_pl = pl("wgr_moss_fibre_pl", &[Some(&fibre_u_layout), Some(&fibre_t_layout)]);
        let tint = device.create_render_pipeline(&wgpu::RenderPipelineDescriptor {
            label: Some("wgr_moss_tint"),
            layout: Some(&tint_pl),
            vertex: wgpu::VertexState { module: &shader, entry_point: Some("vs_full"), buffers: &[], compilation_options: Default::default() },
            primitive: wgpu::PrimitiveState::default(),
            depth_stencil: None,
            multisample: wgpu::MultisampleState::default(),
            fragment: Some(wgpu::FragmentState {
                module: &shader,
                entry_point: Some("fs_tint"),
                targets: &[Some(wgpu::ColorTargetState {
                    format: hdr_format,
                    // dst * src: the shader returns a multiplier
                    blend: Some(wgpu::BlendState {
                        color: wgpu::BlendComponent { src_factor: wgpu::BlendFactor::Dst, dst_factor: wgpu::BlendFactor::Zero, operation: wgpu::BlendOperation::Add },
                        alpha: wgpu::BlendComponent { src_factor: wgpu::BlendFactor::Zero, dst_factor: wgpu::BlendFactor::One, operation: wgpu::BlendOperation::Add },
                    }),
                    write_mask: wgpu::ColorWrites::ALL,
                })],
                compilation_options: Default::default(),
            }),
            multiview_mask: None,
            cache: crate::pipeline_cache::get(device),
        });
        let max_tufts = [("MAX_TUFTS", MAX_TUFTS as f64)];
        let emit = device.create_compute_pipeline(&wgpu::ComputePipelineDescriptor {
            label: Some("wgr_moss_emit"),
            layout: Some(&emit_pl),
            module: &shader,
            entry_point: Some("cs_emit"),
            compilation_options: wgpu::PipelineCompilationOptions { constants: &max_tufts, ..Default::default() },
            cache: crate::pipeline_cache::get(device),
        });
        let fibre = device.create_render_pipeline(&wgpu::RenderPipelineDescriptor {
            label: Some("wgr_moss_fibre"),
            layout: Some(&fibre_pl),
            vertex: wgpu::VertexState { module: &shader, entry_point: Some("vs_fibre"), buffers: &[], compilation_options: Default::default() },
            primitive: wgpu::PrimitiveState { cull_mode: None, ..Default::default() },
            depth_stencil: Some(wgpu::DepthStencilState {
                format: depth_format,
                depth_write_enabled: Some(true),
                // reversed Z
                depth_compare: Some(wgpu::CompareFunction::GreaterEqual),
                stencil: wgpu::StencilState::default(),
                bias: wgpu::DepthBiasState::default(),
            }),
            multisample: wgpu::MultisampleState::default(),
            fragment: Some(wgpu::FragmentState {
                module: &shader,
                entry_point: Some("fs_fibre"),
                targets: &[Some(wgpu::ColorTargetState { format: hdr_format, blend: None, write_mask: wgpu::ColorWrites::ALL })],
                compilation_options: Default::default(),
            }),
            multiview_mask: None,
            cache: crate::pipeline_cache::get(device),
        });
        let uniform = device.create_buffer(&wgpu::BufferDescriptor {
            label: Some("wgr_moss_uniform"),
            size: std::mem::size_of::<MossUniform>() as u64,
            usage: wgpu::BufferUsages::UNIFORM | wgpu::BufferUsages::COPY_DST,
            mapped_at_creation: false,
        });
        let tufts = device.create_buffer(&wgpu::BufferDescriptor {
            label: Some("wgr_moss_tufts"),
            size: MAX_TUFTS as u64 * TUFT_BYTES,
            usage: wgpu::BufferUsages::STORAGE,
            mapped_at_creation: false,
        });
        let args = device.create_buffer(&wgpu::BufferDescriptor {
            label: Some("wgr_moss_args"),
            size: 16,
            usage: wgpu::BufferUsages::STORAGE | wgpu::BufferUsages::INDIRECT | wgpu::BufferUsages::COPY_DST,
            mapped_at_creation: false,
        });
        let grid_dummy = device
            .create_texture(&wgpu::TextureDescriptor {
                label: Some("wgr_moss_grid_dummy"),
                size: wgpu::Extent3d { width: 1, height: 1, depth_or_array_layers: 1 },
                mip_level_count: 1,
                sample_count: 1,
                dimension: wgpu::TextureDimension::D2,
                format: wgpu::TextureFormat::R8Unorm,
                usage: wgpu::TextureUsages::TEXTURE_BINDING,
                view_formats: &[],
            })
            .create_view(&wgpu::TextureViewDescriptor::default());
        Self { tint_layout, emit_layout, fibre_u_layout, fibre_t_layout, tint, emit, fibre, uniform, tufts, args, exclusions: Vec::new(),
            grid: [0.0; 4], grid_tex: None, grid_dummy }
    }

    /// The engine's habitat grid (EngineWgpu.cpp MossClassOf): 1 where a moss-bearing object stands.
    pub fn set_grid(&mut self, device: &wgpu::Device, queue: &wgpu::Queue, origin: [f32; 4], cells: &[u8]) {
        let n = origin[3] as u32;
        if n == 0 || cells.len() != (n * n) as usize {
            return;
        }
        if !self.grid_tex.as_ref().is_some_and(|g| g.2 == n) {
            let t = device.create_texture(&wgpu::TextureDescriptor {
                label: Some("wgr_moss_grid"),
                size: wgpu::Extent3d { width: n, height: n, depth_or_array_layers: 1 },
                mip_level_count: 1,
                sample_count: 1,
                dimension: wgpu::TextureDimension::D2,
                format: wgpu::TextureFormat::R8Unorm,
                usage: wgpu::TextureUsages::TEXTURE_BINDING | wgpu::TextureUsages::COPY_DST,
                view_formats: &[],
            });
            let v = t.create_view(&wgpu::TextureViewDescriptor::default());
            self.grid_tex = Some((t, v, n));
        }
        if let Some((t, _, _)) = self.grid_tex.as_ref() {
            // 0/1 bytes -> R8Unorm 0/255
            let bytes: Vec<u8> = cells.iter().map(|&b| if b != 0 { 255 } else { 0 }).collect();
            queue.write_texture(
                wgpu::TexelCopyTextureInfo { texture: t, mip_level: 0, origin: wgpu::Origin3d::ZERO, aspect: wgpu::TextureAspect::All },
                &bytes,
                wgpu::TexelCopyBufferLayout { offset: 0, bytes_per_row: Some(n), rows_per_image: Some(n) },
                wgpu::Extent3d { width: n, height: n, depth_or_array_layers: 1 },
            );
            self.grid = origin;
        }
    }

    /// This frame's moving things (vehicles, soldiers, animals): (x, y, z, radius) each.
    pub fn set_exclusions(&mut self, xyzr: &[f32]) {
        self.exclusions.clear();
        for s in xyzr.chunks_exact(4).take(MAX_EXCLUSIONS) {
            if s.iter().all(|v| v.is_finite()) && s[3] > 0.0 {
                self.exclusions.push([s[0], s[1], s[2], s[3]]);
            }
        }
    }

    /// Tint the scene and scatter + draw the fibres. `scene` is the 1x HDR target (its texture for
    /// the scatter to read the root light from), `depth_sample` the depth aspect, `depth_attach`
    /// the full depth target view the fibres test and write.
    #[allow(clippy::too_many_arguments)]
    pub fn render(
        &mut self,
        device: &wgpu::Device,
        queue: &wgpu::Queue,
        encoder: &mut wgpu::CommandEncoder,
        scene_view: &wgpu::TextureView,
        scene_read: &wgpu::TextureView,
        depth_sample: &wgpu::TextureView,
        depth_attach: &wgpu::TextureView,
        heightmap: &wgpu::TextureView,
        canopy: &wgpu::TextureView,
        terrain: &MossTerrain,
        render: (u32, u32),
        inv_view_proj: [[f32; 4]; 4],
        cam_pos: [f32; 4],
        time: f32,
    ) -> bool {
        let Some(view_proj) = invert(inv_view_proj) else {
            return false;
        };
        let t = |n: &str, d: f32| crate::tunables::tune_nonneg(n, d);
        let mut u = MossUniform::zeroed();
        u.inv_view_proj = inv_view_proj;
        u.view_proj = view_proj;
        let ne = self.exclusions.len().min(MAX_EXCLUSIONS);
        u.cam_pos = [cam_pos[0], cam_pos[1], cam_pos[2], ne as f32];
        for (i, e) in self.exclusions.iter().take(ne).enumerate() {
            u.exclusions[i] = *e;
        }
        u.terrain = [terrain.origin[0], terrain.origin[1], terrain.grid.max(1e-3), if !terrain.present { 0.0 } else if crate::tunables::tune_flag("WGR_MOSS_DEBUG", false) { 2.0 } else { 1.0 }];
        u.dims = [render.0 as f32, render.1 as f32, terrain.hm_size.0.max(1) as f32, terrain.hm_size.1.max(1) as f32];
        u.look = [
            t("WGR_MOSS_DENSITY", 1.0).min(4.0),
            t("WGR_MOSS_RANGE", 2.0).clamp(0.0, 6.0),
            t("WGR_MOSS_TINT_RANGE", 60.0).clamp(1.0, 60.0),
            if time.is_finite() { time % 4096.0 } else { 0.0 },
        ];
        u.fibre = [
            t("WGR_MOSS_CELL", 0.011).clamp(0.004, 0.1),
            t("WGR_MOSS_HEIGHT", 0.012).clamp(0.001, 0.1),
            metres_per_pixel(&inv_view_proj, render.1),
            t("WGR_MOSS_TINT", 1.0).min(1.5),
        ];
        u.grid = self.grid;
        queue.write_buffer(&self.uniform, 0, bytemuck::bytes_of(&u));
        let grid_view = self.grid_tex.as_ref().map_or(&self.grid_dummy, |g| &g.1);

        fn tex(b: u32, v: &wgpu::TextureView) -> wgpu::BindGroupEntry<'_> {
            wgpu::BindGroupEntry { binding: b, resource: wgpu::BindingResource::TextureView(v) }
        }
        let emit_bind = device.create_bind_group(&wgpu::BindGroupDescriptor {
            label: Some("wgr_moss_emit_bind"),
            layout: &self.emit_layout,
            entries: &[
                wgpu::BindGroupEntry { binding: 0, resource: self.uniform.as_entire_binding() },
                tex(1, depth_sample),
                tex(2, heightmap),
                tex(3, canopy),
                tex(4, scene_read),
                wgpu::BindGroupEntry { binding: 5, resource: self.tufts.as_entire_binding() },
                wgpu::BindGroupEntry { binding: 6, resource: self.args.as_entire_binding() },
                tex(7, grid_view),
            ],
        });
        let tint_bind = device.create_bind_group(&wgpu::BindGroupDescriptor {
            label: Some("wgr_moss_tint_bind"),
            layout: &self.tint_layout,
            entries: &[
                wgpu::BindGroupEntry { binding: 0, resource: self.uniform.as_entire_binding() },
                tex(1, depth_sample),
                tex(2, heightmap),
                tex(3, canopy),
                tex(7, grid_view),
            ],
        });
        let fibre_u = device.create_bind_group(&wgpu::BindGroupDescriptor {
            label: Some("wgr_moss_fibre_u"),
            layout: &self.fibre_u_layout,
            entries: &[wgpu::BindGroupEntry { binding: 0, resource: self.uniform.as_entire_binding() }],
        });
        let fibre_t = device.create_bind_group(&wgpu::BindGroupDescriptor {
            label: Some("wgr_moss_fibre_t"),
            layout: &self.fibre_t_layout,
            entries: &[wgpu::BindGroupEntry { binding: 0, resource: self.tufts.as_entire_binding() }],
        });

        // 1. scatter (reads the untinted scene)
        encoder.clear_buffer(&self.args, 0, None);
        {
            let mut pass = encoder.begin_compute_pass(&wgpu::ComputePassDescriptor { label: Some("wgr_moss_emit"), timestamp_writes: None });
            pass.set_pipeline(&self.emit);
            pass.set_bind_group(0, &emit_bind, &[]);
            pass.dispatch_workgroups(render.0.div_ceil(8), render.1.div_ceil(8), 1);
        }
        // 2. tint
        {
            let mut pass = encoder.begin_render_pass(&wgpu::RenderPassDescriptor {
                label: Some("wgr_moss_tint"),
                color_attachments: &[Some(wgpu::RenderPassColorAttachment {
                    view: scene_view,
                    depth_slice: None,
                    resolve_target: None,
                    ops: wgpu::Operations { load: wgpu::LoadOp::Load, store: wgpu::StoreOp::Store },
                })],
                depth_stencil_attachment: None,
                timestamp_writes: None,
                occlusion_query_set: None,
                multiview_mask: None,
            });
            pass.set_pipeline(&self.tint);
            pass.set_bind_group(0, &tint_bind, &[]);
            pass.draw(0..3, 0..1);
        }
        // 3. fibres
        {
            let mut pass = encoder.begin_render_pass(&wgpu::RenderPassDescriptor {
                label: Some("wgr_moss_fibres"),
                color_attachments: &[Some(wgpu::RenderPassColorAttachment {
                    view: scene_view,
                    depth_slice: None,
                    resolve_target: None,
                    ops: wgpu::Operations { load: wgpu::LoadOp::Load, store: wgpu::StoreOp::Store },
                })],
                depth_stencil_attachment: Some(wgpu::RenderPassDepthStencilAttachment {
                    view: depth_attach,
                    depth_ops: Some(wgpu::Operations { load: wgpu::LoadOp::Load, store: wgpu::StoreOp::Store }),
                    stencil_ops: Some(wgpu::Operations { load: wgpu::LoadOp::Load, store: wgpu::StoreOp::Store }),
                }),
                timestamp_writes: None,
                occlusion_query_set: None,
                multiview_mask: None,
            });
            pass.set_pipeline(&self.fibre);
            pass.set_bind_group(0, &fibre_u, &[]);
            pass.set_bind_group(1, &fibre_t, &[]);
            pass.draw_indirect(&self.args, 0);
        }
        true
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn moss_wgsl_validates() {
        let module = naga::front::wgsl::parse_str(include_str!("moss.wgsl")).expect("moss.wgsl parse");
        naga::valid::Validator::new(naga::valid::ValidationFlags::all(), naga::valid::Capabilities::all())
            .validate(&module)
            .expect("moss.wgsl validate");
    }

    #[test]
    fn invert_round_trips() {
        let m = [[2.0, 0.0, 0.0, 0.0], [0.0, 3.0, 0.0, 0.0], [0.0, 0.0, 0.5, 1.0], [1.0, 2.0, 0.1, 0.0]];
        let i = invert(m).expect("invertible");
        let p = [0.3, -0.7, 0.2, 1.0];
        let q = mul(&i, mul(&m, p));
        for k in 0..4 {
            assert!((q[k] - p[k]).abs() < 1e-4, "{q:?}");
        }
        assert!(invert([[0.0; 4]; 4]).is_none());
    }
}
