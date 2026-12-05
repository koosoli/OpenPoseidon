//! SHOCKWAVE (WGR_SHOCKWAVE, default ON since 2026-11-28; =0 off): the shell of
//! compressed air an explosion drives out, bending the picture as it passes.
//!
//! Ported from VBS1 Remastered (GPLv3) commit 60a1b09 (`BlastWaves` and EngineGL33's shock pass);
//! see THIRD_PARTY_NOTICES.md. The engine side (engine/Poseidon/World/Effects/BlastWaves.cpp)
//! runs each front out with the strong-blast law and hands this module the live shells every
//! frame through `wgr_set_shock_waves`. Two halves, like HEAT-HAZE:
//!  * [`Shock::render_mask`] runs in the WORLD segment (the god-ray slot, next to the heat-haze
//!    mask) and writes a half-resolution offset field from the world depth (shock_mask.wgsl);
//!  * the tonemap adds that offset to its sample position and brightens the rim a touch
//!    (tonemap.wgsl, `shock_uv`), and applies the observer's "thump" (a brief radial pull).
//!
//! Cost: nothing at all while no shell is alive (no pass is recorded and the tonemap's branch is
//! uniform-off); while one is, one half-resolution full-screen pass with at most 8 shells.
//! Levers (triRenderTune): WGR_SHOCKWAVE (0/1), WGR_SHOCKWAVE_STRENGTH (gain, 1 = the fork's),
//! WGR_SHOCKWAVE_DEBUG=1 (paints the shift red over a blue-tinted frame).

use bytemuck::{Pod, Zeroable};

pub const MAX_WAVES: usize = 8;
/// floats per wave in the FFI array: centre xyz (camera-relative, m), radius, shell, strength, 2 spare
pub const WAVE_FLOATS: usize = 8;
/// floats before the waves: count, thump (0..1), player suppression (0..1), 1 spare
pub const HEADER_FLOATS: usize = 4;
pub const MASK_FORMAT: wgpu::TextureFormat = wgpu::TextureFormat::Rgba16Float;

/// On by default since 2026-11-28 (owner); WGR_SHOCKWAVE=0 turns it off.
pub fn enabled() -> bool {
    crate::tunables::tune_flag("WGR_SHOCKWAVE", true)
}

#[repr(C)]
#[derive(Clone, Copy, Pod, Zeroable)]
struct MaskUniform {
    inv_view_proj: [[f32; 4]; 4],
    view_proj: [[f32; 4]; 4],
    info: [f32; 4],
    waves: [[f32; 4]; 2 * MAX_WAVES],
}

/// This frame's shells as the engine sent them.
#[derive(Clone, Debug, Default)]
pub struct ShockInput {
    pub waves: Vec<[[f32; 4]; 2]>,
    pub thump: f32,
    /// SUPPRESSION-FX: the player's suppression 0..1 (header slot 2), 0 with the switch off
    pub suppression: f32,
}

impl ShockInput {
    /// Parse the FFI array; anything malformed or non-finite is dropped, never trusted.
    pub fn parse(values: &[f32]) -> Self {
        let mut out = ShockInput::default();
        if values.len() < HEADER_FLOATS {
            return out;
        }
        let n = (values[0].max(0.0) as usize).min(MAX_WAVES).min((values.len() - HEADER_FLOATS) / WAVE_FLOATS);
        out.thump = if values[1].is_finite() { values[1].clamp(0.0, 1.0) } else { 0.0 };
        out.suppression = if values[2].is_finite() { values[2].clamp(0.0, 1.0) } else { 0.0 };
        for i in 0..n {
            let w = &values[HEADER_FLOATS + i * WAVE_FLOATS..HEADER_FLOATS + (i + 1) * WAVE_FLOATS];
            if !w.iter().all(|v| v.is_finite()) || w[3] <= 0.0 || w[5] <= 0.0 {
                continue;
            }
            out.waves.push([[w[0], w[1], w[2], w[3]], [w[4].max(0.05), w[5].min(1.0), 0.0, 0.0]]);
        }
        out
    }

    pub fn live(&self) -> bool {
        !self.waves.is_empty() || self.thump > 0.01
    }
}

pub struct Shock {
    pipeline: wgpu::RenderPipeline,
    layout: wgpu::BindGroupLayout,
    uniform: wgpu::Buffer,
    mask: Option<(wgpu::Texture, wgpu::TextureView, (u32, u32))>,
    /// the engine's shells for this frame
    pub input: ShockInput,
    /// the mask was written this frame (the tonemap bends nothing otherwise)
    pub written: bool,
    /// the warp of the opaque scene (shock_warp.wgsl), built for the HDR target's format and
    /// sample count on first use
    warp: Option<Warp>,
}

struct Warp {
    key: (wgpu::TextureFormat, u32),
    pipeline: wgpu::RenderPipeline,
    layout: wgpu::BindGroupLayout,
    sampler: wgpu::Sampler,
    uniform: wgpu::Buffer,
    snapshot: Option<(wgpu::Texture, wgpu::TextureView, (u32, u32))>,
}

impl Shock {
    pub fn new(device: &wgpu::Device) -> Self {
        let shader = device.create_shader_module(wgpu::ShaderModuleDescriptor {
            label: Some("wgr_shock_mask_shader"),
            source: wgpu::ShaderSource::Wgsl(include_str!("shock_mask.wgsl").into()),
        });
        let layout = device.create_bind_group_layout(&wgpu::BindGroupLayoutDescriptor {
            label: Some("wgr_shock_mask_layout"),
            entries: &[
                wgpu::BindGroupLayoutEntry {
                    binding: 0,
                    visibility: wgpu::ShaderStages::FRAGMENT,
                    ty: wgpu::BindingType::Buffer {
                        ty: wgpu::BufferBindingType::Uniform,
                        has_dynamic_offset: false,
                        min_binding_size: None,
                    },
                    count: None,
                },
                wgpu::BindGroupLayoutEntry {
                    binding: 1,
                    visibility: wgpu::ShaderStages::FRAGMENT,
                    ty: wgpu::BindingType::Texture {
                        sample_type: wgpu::TextureSampleType::Depth,
                        view_dimension: wgpu::TextureViewDimension::D2,
                        multisampled: false,
                    },
                    count: None,
                },
            ],
        });
        let pl = device.create_pipeline_layout(&wgpu::PipelineLayoutDescriptor {
            label: Some("wgr_shock_mask_pl"),
            bind_group_layouts: &[Some(&layout)],
            immediate_size: 0,
        });
        let pipeline = device.create_render_pipeline(&wgpu::RenderPipelineDescriptor {
            label: Some("wgr_shock_mask"),
            layout: Some(&pl),
            vertex: wgpu::VertexState {
                module: &shader,
                entry_point: Some("vs_main"),
                buffers: &[],
                compilation_options: Default::default(),
            },
            primitive: wgpu::PrimitiveState::default(),
            depth_stencil: None,
            multisample: wgpu::MultisampleState::default(),
            fragment: Some(wgpu::FragmentState {
                module: &shader,
                entry_point: Some("fs_mask"),
                targets: &[Some(wgpu::ColorTargetState { format: MASK_FORMAT, blend: None, write_mask: wgpu::ColorWrites::ALL })],
                compilation_options: Default::default(),
            }),
            multiview_mask: None,
            cache: crate::pipeline_cache::get(device),
        });
        let uniform = device.create_buffer(&wgpu::BufferDescriptor {
            label: Some("wgr_shock_mask_uniform"),
            size: std::mem::size_of::<MaskUniform>() as u64,
            usage: wgpu::BufferUsages::UNIFORM | wgpu::BufferUsages::COPY_DST,
            mapped_at_creation: false,
        });
        Self { pipeline, layout, uniform, mask: None, input: ShockInput::default(), written: false, warp: None }
    }

    pub fn mask_view(&self) -> Option<&wgpu::TextureView> {
        self.mask.as_ref().map(|(_, v, _)| v)
    }

    fn ensure_mask(&mut self, device: &wgpu::Device, render: (u32, u32)) {
        let size = (render.0.div_ceil(2).max(1), render.1.div_ceil(2).max(1));
        if self.mask.as_ref().is_some_and(|m| m.2 == size) {
            return;
        }
        let tex = device.create_texture(&wgpu::TextureDescriptor {
            label: Some("wgr_shock_mask"),
            size: wgpu::Extent3d { width: size.0, height: size.1, depth_or_array_layers: 1 },
            mip_level_count: 1,
            sample_count: 1,
            dimension: wgpu::TextureDimension::D2,
            format: MASK_FORMAT,
            usage: wgpu::TextureUsages::RENDER_ATTACHMENT | wgpu::TextureUsages::TEXTURE_BINDING,
            view_formats: &[],
        });
        let view = tex.create_view(&wgpu::TextureViewDescriptor::default());
        self.mask = Some((tex, view, size));
    }

    /// Write the offset field from the world depth. Records nothing when no shell is alive.
    #[allow(clippy::too_many_arguments)]
    pub fn render_mask(
        &mut self,
        device: &wgpu::Device,
        queue: &wgpu::Queue,
        encoder: &mut wgpu::CommandEncoder,
        depth: &wgpu::TextureView,
        render: (u32, u32),
        inv_view_proj: [[f32; 4]; 4],
        gain: f32,
    ) {
        if self.input.waves.is_empty() {
            return;
        }
        let Some(view_proj) = invert4(inv_view_proj) else {
            return;
        };
        self.ensure_mask(device, render);
        let Some((_, target, _)) = self.mask.as_ref() else {
            return;
        };
        let mut u = MaskUniform::zeroed();
        u.inv_view_proj = inv_view_proj;
        u.view_proj = view_proj;
        let n = self.input.waves.len().min(MAX_WAVES);
        u.info = [n as f32, 0.0, gain, 0.0];
        for (i, w) in self.input.waves.iter().take(n).enumerate() {
            u.waves[2 * i] = w[0];
            u.waves[2 * i + 1] = w[1];
        }
        queue.write_buffer(&self.uniform, 0, bytemuck::bytes_of(&u));
        let bind = device.create_bind_group(&wgpu::BindGroupDescriptor {
            label: Some("wgr_shock_mask_bind"),
            layout: &self.layout,
            entries: &[
                wgpu::BindGroupEntry { binding: 0, resource: self.uniform.as_entire_binding() },
                wgpu::BindGroupEntry { binding: 1, resource: wgpu::BindingResource::TextureView(depth) },
            ],
        });
        let mut pass = encoder.begin_render_pass(&wgpu::RenderPassDescriptor {
            label: Some("wgr_shock_mask"),
            color_attachments: &[Some(wgpu::RenderPassColorAttachment {
                view: target,
                depth_slice: None,
                resolve_target: None,
                ops: wgpu::Operations { load: wgpu::LoadOp::Clear(wgpu::Color::TRANSPARENT), store: wgpu::StoreOp::Store },
            })],
            depth_stencil_attachment: None,
            timestamp_writes: None,
            occlusion_query_set: None,
            multiview_mask: None,
        });
        pass.set_pipeline(&self.pipeline);
        pass.set_bind_group(0, &bind, &[]);
        pass.draw(0..3, 0..1);
        drop(pass);
        self.written = true;
    }
}

impl Shock {
    fn ensure_warp(&mut self, device: &wgpu::Device, format: wgpu::TextureFormat, samples: u32) {
        if self.warp.as_ref().is_some_and(|w| w.key == (format, samples)) {
            return;
        }
        let shader = device.create_shader_module(wgpu::ShaderModuleDescriptor {
            label: Some("wgr_shock_warp_shader"),
            source: wgpu::ShaderSource::Wgsl(include_str!("shock_warp.wgsl").into()),
        });
        let tex = |binding: u32| wgpu::BindGroupLayoutEntry {
            binding,
            visibility: wgpu::ShaderStages::FRAGMENT,
            ty: wgpu::BindingType::Texture {
                sample_type: wgpu::TextureSampleType::Float { filterable: true },
                view_dimension: wgpu::TextureViewDimension::D2,
                multisampled: false,
            },
            count: None,
        };
        let layout = device.create_bind_group_layout(&wgpu::BindGroupLayoutDescriptor {
            label: Some("wgr_shock_warp_layout"),
            entries: &[
                tex(0),
                tex(1),
                wgpu::BindGroupLayoutEntry {
                    binding: 2,
                    visibility: wgpu::ShaderStages::FRAGMENT,
                    ty: wgpu::BindingType::Sampler(wgpu::SamplerBindingType::Filtering),
                    count: None,
                },
                wgpu::BindGroupLayoutEntry {
                    binding: 3,
                    visibility: wgpu::ShaderStages::FRAGMENT,
                    ty: wgpu::BindingType::Buffer {
                        ty: wgpu::BufferBindingType::Uniform,
                        has_dynamic_offset: false,
                        min_binding_size: None,
                    },
                    count: None,
                },
            ],
        });
        let pl = device.create_pipeline_layout(&wgpu::PipelineLayoutDescriptor {
            label: Some("wgr_shock_warp_pl"),
            bind_group_layouts: &[Some(&layout)],
            immediate_size: 0,
        });
        let pipeline = device.create_render_pipeline(&wgpu::RenderPipelineDescriptor {
            label: Some("wgr_shock_warp"),
            layout: Some(&pl),
            vertex: wgpu::VertexState {
                module: &shader,
                entry_point: Some("vs_main"),
                buffers: &[],
                compilation_options: Default::default(),
            },
            primitive: wgpu::PrimitiveState::default(),
            depth_stencil: None,
            multisample: wgpu::MultisampleState { count: samples, ..Default::default() },
            fragment: Some(wgpu::FragmentState {
                module: &shader,
                entry_point: Some("fs_warp"),
                targets: &[Some(wgpu::ColorTargetState { format, blend: None, write_mask: wgpu::ColorWrites::ALL })],
                compilation_options: Default::default(),
            }),
            multiview_mask: None,
            cache: crate::pipeline_cache::get(device),
        });
        let sampler = device.create_sampler(&wgpu::SamplerDescriptor {
            label: Some("wgr_shock_warp_sampler"),
            address_mode_u: wgpu::AddressMode::ClampToEdge,
            address_mode_v: wgpu::AddressMode::ClampToEdge,
            mag_filter: wgpu::FilterMode::Linear,
            min_filter: wgpu::FilterMode::Linear,
            ..Default::default()
        });
        let uniform = device.create_buffer(&wgpu::BufferDescriptor {
            label: Some("wgr_shock_warp_uniform"),
            size: 16,
            usage: wgpu::BufferUsages::UNIFORM | wgpu::BufferUsages::COPY_DST,
            mapped_at_creation: false,
        });
        self.warp = Some(Warp { key: (format, samples), pipeline, layout, sampler, uniform, snapshot: None });
    }

    /// Bend the opaque scene in `hdr` (whose colour target view is `target`) by this frame's
    /// field. Call right after [`Shock::render_mask`], before the smoke and the transparents.
    /// Records nothing unless the field was written this frame.
    #[allow(clippy::too_many_arguments)]
    pub fn warp_scene(
        &mut self,
        device: &wgpu::Device,
        queue: &wgpu::Queue,
        encoder: &mut wgpu::CommandEncoder,
        hdr: &wgpu::Texture,
        target: &wgpu::TextureView,
        size: (u32, u32),
        debug: bool,
    ) {
        if !self.written {
            return;
        }
        let Some(mask) = self.mask.as_ref().map(|m| m.1.clone()) else {
            return;
        };
        let (format, samples) = (hdr.format(), hdr.sample_count());
        self.ensure_warp(device, format, samples);
        let Some(w) = self.warp.as_mut() else {
            return;
        };
        if !w.snapshot.as_ref().is_some_and(|s| s.2 == size) {
            let tex = device.create_texture(&wgpu::TextureDescriptor {
                label: Some("wgr_shock_scene_snapshot"),
                size: wgpu::Extent3d { width: size.0.max(1), height: size.1.max(1), depth_or_array_layers: 1 },
                mip_level_count: 1,
                sample_count: 1,
                dimension: wgpu::TextureDimension::D2,
                format,
                usage: wgpu::TextureUsages::RENDER_ATTACHMENT
                    | wgpu::TextureUsages::TEXTURE_BINDING
                    | wgpu::TextureUsages::COPY_DST,
                view_formats: &[],
            });
            let view = tex.create_view(&wgpu::TextureViewDescriptor::default());
            w.snapshot = Some((tex, view, size));
        }
        let Some((snap_tex, snap_view, _)) = w.snapshot.as_ref() else {
            return;
        };
        // freeze the opaque scene: MSAA resolves into the snapshot, a single-sample target copies
        if samples > 1 {
            let pass = encoder.begin_render_pass(&wgpu::RenderPassDescriptor {
                label: Some("wgr_shock_scene_resolve"),
                color_attachments: &[Some(wgpu::RenderPassColorAttachment {
                    view: target,
                    depth_slice: None,
                    resolve_target: Some(snap_view),
                    ops: wgpu::Operations { load: wgpu::LoadOp::Load, store: wgpu::StoreOp::Store },
                })],
                depth_stencil_attachment: None,
                timestamp_writes: None,
                occlusion_query_set: None,
                multiview_mask: None,
            });
            drop(pass);
        } else {
            encoder.copy_texture_to_texture(
                wgpu::TexelCopyTextureInfo {
                    texture: hdr,
                    mip_level: 0,
                    origin: wgpu::Origin3d::ZERO,
                    aspect: wgpu::TextureAspect::All,
                },
                wgpu::TexelCopyTextureInfo {
                    texture: snap_tex,
                    mip_level: 0,
                    origin: wgpu::Origin3d::ZERO,
                    aspect: wgpu::TextureAspect::All,
                },
                wgpu::Extent3d { width: size.0.max(1), height: size.1.max(1), depth_or_array_layers: 1 },
            );
        }
        let params: [f32; 4] = [if debug { 1.0 } else { 0.0 }, 0.0, 0.0, 0.0];
        queue.write_buffer(&w.uniform, 0, bytemuck::bytes_of(&params));
        let bind = device.create_bind_group(&wgpu::BindGroupDescriptor {
            label: Some("wgr_shock_warp_bind"),
            layout: &w.layout,
            entries: &[
                wgpu::BindGroupEntry { binding: 0, resource: wgpu::BindingResource::TextureView(&mask) },
                wgpu::BindGroupEntry { binding: 1, resource: wgpu::BindingResource::TextureView(snap_view) },
                wgpu::BindGroupEntry { binding: 2, resource: wgpu::BindingResource::Sampler(&w.sampler) },
                wgpu::BindGroupEntry { binding: 3, resource: w.uniform.as_entire_binding() },
            ],
        });
        let mut pass = encoder.begin_render_pass(&wgpu::RenderPassDescriptor {
            label: Some("wgr_shock_warp"),
            color_attachments: &[Some(wgpu::RenderPassColorAttachment {
                view: target,
                depth_slice: None,
                resolve_target: None,
                ops: wgpu::Operations { load: wgpu::LoadOp::Load, store: wgpu::StoreOp::Store },
            })],
            depth_stencil_attachment: None,
            timestamp_writes: None,
            occlusion_query_set: None,
            multiview_mask: None,
        });
        pass.set_pipeline(&w.pipeline);
        pass.set_bind_group(0, &bind, &[]);
        pass.draw(0..3, 0..1);
    }
}

/// Column-major 4x4 inverse (glam would do; this keeps the module free of a math dependency).
fn invert4(m: [[f32; 4]; 4]) -> Option<[[f32; 4]; 4]> {
    let a: [f32; 16] = [
        m[0][0], m[0][1], m[0][2], m[0][3], m[1][0], m[1][1], m[1][2], m[1][3], m[2][0], m[2][1], m[2][2], m[2][3],
        m[3][0], m[3][1], m[3][2], m[3][3],
    ];
    let mut inv = [0.0f32; 16];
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
    if !det.is_finite() || det.abs() < 1.0e-30 {
        return None;
    }
    let k = 1.0 / det;
    let mut out = [[0.0f32; 4]; 4];
    for c in 0..4 {
        for r in 0..4 {
            out[c][r] = inv[c * 4 + r] * k;
        }
    }
    Some(out)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn parse_drops_bad_waves_and_caps_the_count() {
        let mut v = vec![10.0, 0.5, 0.0, 0.0];
        for i in 0..10 {
            v.extend_from_slice(&[i as f32, 0.0, 20.0, 5.0, 0.7, 0.8, 0.0, 0.0]);
        }
        v[HEADER_FLOATS + 2] = f32::NAN; // the first wave is bad
        let s = ShockInput::parse(&v);
        assert_eq!(s.waves.len(), 7); // 8 read (the cap), one dropped
        assert!((s.thump - 0.5).abs() < 1e-6);
        assert!(s.live());
        assert!(!ShockInput::parse(&[0.0, 0.0, 0.0, 0.0]).live());
        assert!(!ShockInput::parse(&[]).live());
    }

    #[test]
    fn inverse_round_trips() {
        let m = [[1.2, 0.0, 0.0, 0.0], [0.0, 2.1, 0.0, 0.0], [0.0, 0.0, 0.0, 1.0], [0.0, 0.0, 0.3, 0.0]];
        let i = invert4(m).expect("invertible");
        let ii = invert4(i).expect("invertible");
        for c in 0..4 {
            for r in 0..4 {
                assert!((ii[c][r] - m[c][r]).abs() < 1e-4);
            }
        }
    }

    #[test]
    fn warp_shader_validates() {
        let module = naga::front::wgsl::parse_str(include_str!("shock_warp.wgsl")).expect("shock_warp.wgsl parse");
        naga::valid::Validator::new(naga::valid::ValidationFlags::all(), naga::valid::Capabilities::all())
            .validate(&module)
            .expect("shock_warp.wgsl validate");
    }

    #[test]
    fn mask_shader_validates() {
        let module = naga::front::wgsl::parse_str(include_str!("shock_mask.wgsl")).expect("shock_mask.wgsl parse");
        naga::valid::Validator::new(naga::valid::ValidationFlags::all(), naga::valid::Capabilities::all())
            .validate(&module)
            .expect("shock_mask.wgsl validate");
    }
}
