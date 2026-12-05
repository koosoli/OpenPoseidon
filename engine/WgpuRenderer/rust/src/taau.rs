// TAAU: the engine's own temporal anti-aliasing + upscaler (taau.wgsl).
//
// A `TemporalUpscaler` like DLSS, slotted after it in the chain: it runs when the temporal path is on and
// DLSS is not (Options > Upscaler "TAA"), from the same inputs DLSS gets (colour, depth, motion vectors,
// history control, exposure, jitter). At render scale 100 % it is plain TAA; below it reconstructs the
// output resolution from the jittered frames. WGR_TAAU=0 takes it out of the chain (FSR 1 / bilinear then
// handle a sub-100 % frame, as before).

use crate::upscaler::{TemporalUpscaler, UpscaleContext, UpscaleOutcome, UpscalerCaps, ID_TAAU};

const HISTORY_FORMAT: wgpu::TextureFormat = wgpu::TextureFormat::Rgba16Float;

/// WGR_TAAU_STABLE=0 turns the motion stabilisation off (for an A/B). On by default.
fn taau_stable() -> bool {
    static ON: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    *ON.get_or_init(|| std::env::var("WGR_TAAU_STABLE").map(|v| v.trim() != "0").unwrap_or(true))
}

/// WGR_TAAU_ANTIFLICKER=0 restores the 2026-11-07 resolve (for an A/B). On by default: a brightness-
/// relative box floor and a smaller, phase-independent blend where the view is still, and the history
/// control read as the 3x3 minimum (AA-FLICKER in taau.wgsl).
pub fn taau_antiflicker() -> bool {
    static ON: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    *ON.get_or_init(|| std::env::var("WGR_TAAU_ANTIFLICKER").map(|v| v.trim() != "0").unwrap_or(true))
}

pub fn taau_enabled() -> bool {
    static ON: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    *ON.get_or_init(|| std::env::var("WGR_TAAU").map(|v| v.trim() != "0").unwrap_or(true))
}

#[repr(C)]
#[derive(Clone, Copy, bytemuck::Pod, bytemuck::Zeroable)]
struct TaauParams {
    render_size: [f32; 2],
    output_size: [f32; 2],
    jitter: [f32; 2],
    // x = anti-flicker on (1) / off (0), y unused
    flags: [f32; 2],
    misc: [f32; 4],
}

struct Gpu {
    pipeline: wgpu::ComputePipeline,
    layout: wgpu::BindGroupLayout,
    sampler: wgpu::Sampler,
    params: wgpu::Buffer,
    dummy_hc: wgpu::TextureView,
}

pub struct TaauUpscaler {
    gpu: Option<Gpu>,
    // ping-pong history at output resolution, tonemapped space
    history: Vec<(wgpu::Texture, wgpu::TextureView)>,
    history_size: (u32, u32),
    read: usize,
    valid: bool,
    logged: bool,
}

impl TaauUpscaler {
    pub fn new() -> Self {
        TaauUpscaler { gpu: None, history: Vec::new(), history_size: (0, 0), read: 0, valid: false, logged: false }
    }

    fn build(device: &wgpu::Device) -> Gpu {
        let module = device.create_shader_module(wgpu::ShaderModuleDescriptor {
            label: Some("wgr_taau"),
            source: wgpu::ShaderSource::Wgsl(include_str!("taau.wgsl").into()),
        });
        let tex = |binding: u32, sample_type: wgpu::TextureSampleType| wgpu::BindGroupLayoutEntry {
            binding,
            visibility: wgpu::ShaderStages::COMPUTE,
            ty: wgpu::BindingType::Texture {
                sample_type,
                view_dimension: wgpu::TextureViewDimension::D2,
                multisampled: false,
            },
            count: None,
        };
        let storage = |binding: u32| wgpu::BindGroupLayoutEntry {
            binding,
            visibility: wgpu::ShaderStages::COMPUTE,
            ty: wgpu::BindingType::StorageTexture {
                access: wgpu::StorageTextureAccess::WriteOnly,
                format: HISTORY_FORMAT,
                view_dimension: wgpu::TextureViewDimension::D2,
            },
            count: None,
        };
        let layout = device.create_bind_group_layout(&wgpu::BindGroupLayoutDescriptor {
            label: Some("wgr_taau_layout"),
            entries: &[
                tex(0, wgpu::TextureSampleType::Float { filterable: false }),
                tex(1, wgpu::TextureSampleType::Depth),
                tex(2, wgpu::TextureSampleType::Float { filterable: false }),
                tex(3, wgpu::TextureSampleType::Float { filterable: false }),
                tex(4, wgpu::TextureSampleType::Float { filterable: false }),
                tex(5, wgpu::TextureSampleType::Float { filterable: true }),
                wgpu::BindGroupLayoutEntry {
                    binding: 6,
                    visibility: wgpu::ShaderStages::COMPUTE,
                    ty: wgpu::BindingType::Sampler(wgpu::SamplerBindingType::Filtering),
                    count: None,
                },
                storage(7),
                storage(8),
                wgpu::BindGroupLayoutEntry {
                    binding: 9,
                    visibility: wgpu::ShaderStages::COMPUTE,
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
            label: Some("wgr_taau_pipeline_layout"),
            bind_group_layouts: &[Some(&layout)],
            immediate_size: 0,
        });
        let pipeline = device.create_compute_pipeline(&wgpu::ComputePipelineDescriptor {
            label: Some("wgr_taau_pipeline"),
            layout: Some(&pl),
            module: &module,
            entry_point: Some("cs_taau"),
            compilation_options: Default::default(),
            cache: crate::pipeline_cache::get(device),
        });
        let sampler = device.create_sampler(&wgpu::SamplerDescriptor {
            label: Some("wgr_taau_linear"),
            address_mode_u: wgpu::AddressMode::ClampToEdge,
            address_mode_v: wgpu::AddressMode::ClampToEdge,
            mag_filter: wgpu::FilterMode::Linear,
            min_filter: wgpu::FilterMode::Linear,
            ..Default::default()
        });
        let params = device.create_buffer(&wgpu::BufferDescriptor {
            label: Some("wgr_taau_params"),
            size: std::mem::size_of::<TaauParams>() as u64,
            usage: wgpu::BufferUsages::UNIFORM | wgpu::BufferUsages::COPY_DST,
            mapped_at_creation: false,
        });
        let dummy = device.create_texture(&wgpu::TextureDescriptor {
            label: Some("wgr_taau_dummy_hc"),
            size: wgpu::Extent3d { width: 1, height: 1, depth_or_array_layers: 1 },
            mip_level_count: 1,
            sample_count: 1,
            dimension: wgpu::TextureDimension::D2,
            format: wgpu::TextureFormat::R8Unorm,
            usage: wgpu::TextureUsages::TEXTURE_BINDING,
            view_formats: &[],
        });
        let dummy_hc = dummy.create_view(&wgpu::TextureViewDescriptor::default());
        Gpu { pipeline, layout, sampler, params, dummy_hc }
    }

    fn ensure_history(&mut self, device: &wgpu::Device, size: (u32, u32)) {
        if self.history_size == size && self.history.len() == 2 {
            return;
        }
        self.history = (0..2)
            .map(|i| {
                let t = device.create_texture(&wgpu::TextureDescriptor {
                    label: Some(if i == 0 { "wgr_taau_history_a" } else { "wgr_taau_history_b" }),
                    size: wgpu::Extent3d { width: size.0, height: size.1, depth_or_array_layers: 1 },
                    mip_level_count: 1,
                    sample_count: 1,
                    dimension: wgpu::TextureDimension::D2,
                    format: HISTORY_FORMAT,
                    usage: wgpu::TextureUsages::TEXTURE_BINDING | wgpu::TextureUsages::STORAGE_BINDING,
                    view_formats: &[],
                });
                let v = t.create_view(&wgpu::TextureViewDescriptor::default());
                (t, v)
            })
            .collect();
        self.history_size = size;
        self.read = 0;
        self.valid = false;
    }
}

impl TemporalUpscaler for TaauUpscaler {
    fn label(&self) -> &'static str {
        "TAAU"
    }

    fn caps(&self) -> UpscalerCaps {
        UpscalerCaps {
            info_id: ID_TAAU,
            // It reconstructs from history: jitter, motion vectors and depth are required, and the
            // renderer must roll back temporal defaults it switched on for it if it ever stops.
            needs_temporal_inputs: true,
            // No sharpening of its own: the renderer's RCAS pass may follow.
            wants_external_sharpen: true,
        }
    }

    fn evaluate(&mut self, ctx: &mut UpscaleContext) -> UpscaleOutcome {
        // FSR picked (Options > Upscaler FSR, or Auto without DLSS) keeps FSR: the temporal path can be on
        // without DLSS for other reasons, and TAAU, ahead of FSR in the chain, took every such frame.
        if !taau_enabled() || !ctx.settings.temporal_enabled || ctx.settings.fsr_on {
            self.valid = false;
            return UpscaleOutcome::Skip;
        }
        // Render above output (SSAA) stays with the bilinear downsample.
        if ctx.render.0 > ctx.output.0 || ctx.render.1 > ctx.output.1 || ctx.render.0 == 0 || ctx.render.1 == 0 {
            self.valid = false;
            return UpscaleOutcome::Skip;
        }
        let (Some(depth), Some(velocity), Some(exposure)) =
            (ctx.depth.as_ref(), ctx.velocity.as_ref(), ctx.exposure.as_ref())
        else {
            self.valid = false;
            return UpscaleOutcome::Skip;
        };
        if self.gpu.is_none() {
            self.gpu = Some(Self::build(ctx.device));
        }
        self.ensure_history(ctx.device, ctx.output);
        if ctx.reset {
            self.valid = false;
        }
        let gpu = self.gpu.as_ref().expect("built above");
        let hc_view = ctx.history_control.as_ref().map(|(_, v)| v.clone());
        let params = TaauParams {
            render_size: [ctx.render.0 as f32, ctx.render.1 as f32],
            output_size: [ctx.output.0 as f32, ctx.output.1 as f32],
            jitter: ctx.jitter_px,
            flags: [if taau_antiflicker() { 1.0 } else { 0.0 }, 0.0],
            misc: [
                ctx.settings.exposure_scale.max(1e-4),
                if self.valid { 1.0 } else { 0.0 },
                if hc_view.is_some() { 1.0 } else { 0.0 },
                if taau_stable() { 1.0 } else { 0.0 },
            ],
        };
        ctx.queue.write_buffer(&gpu.params, 0, bytemuck::bytes_of(&params));
        let read = &self.history[self.read].1;
        let write = &self.history[1 - self.read].1;
        let bind = ctx.device.create_bind_group(&wgpu::BindGroupDescriptor {
            label: Some("wgr_taau_bind"),
            layout: &gpu.layout,
            entries: &[
                wgpu::BindGroupEntry { binding: 0, resource: wgpu::BindingResource::TextureView(&ctx.color_view) },
                wgpu::BindGroupEntry { binding: 1, resource: wgpu::BindingResource::TextureView(&depth.1) },
                wgpu::BindGroupEntry { binding: 2, resource: wgpu::BindingResource::TextureView(&velocity.1) },
                wgpu::BindGroupEntry {
                    binding: 3,
                    resource: wgpu::BindingResource::TextureView(hc_view.as_ref().unwrap_or(&gpu.dummy_hc)),
                },
                wgpu::BindGroupEntry { binding: 4, resource: wgpu::BindingResource::TextureView(&exposure.1) },
                wgpu::BindGroupEntry { binding: 5, resource: wgpu::BindingResource::TextureView(read) },
                wgpu::BindGroupEntry { binding: 6, resource: wgpu::BindingResource::Sampler(&gpu.sampler) },
                wgpu::BindGroupEntry { binding: 7, resource: wgpu::BindingResource::TextureView(&ctx.output_view) },
                wgpu::BindGroupEntry { binding: 8, resource: wgpu::BindingResource::TextureView(write) },
                wgpu::BindGroupEntry { binding: 9, resource: gpu.params.as_entire_binding() },
            ],
        });
        {
            let mut pass = ctx.encoder.begin_compute_pass(&wgpu::ComputePassDescriptor {
                label: Some("wgr_taau"),
                timestamp_writes: None,
            });
            pass.set_pipeline(&gpu.pipeline);
            pass.set_bind_group(0, &bind, &[]);
            pass.dispatch_workgroups(ctx.output.0.div_ceil(8), ctx.output.1.div_ceil(8), 1);
        }
        self.read = 1 - self.read;
        self.valid = true;
        if !self.logged {
            self.logged = true;
            ctx.notes.push(format!(
                "TAAU active: {}x{} -> {}x{} (engine temporal AA + upscaling)",
                ctx.render.0, ctx.render.1, ctx.output.0, ctx.output.1
            ));
        }
        UpscaleOutcome::Done { quality: -1 }
    }
}

#[cfg(test)]
mod tests {
    #[test]
    fn taau_shader_validates() {
        let module = naga::front::wgsl::parse_str(include_str!("taau.wgsl")).expect("taau.wgsl parses");
        let mut v = naga::valid::Validator::new(naga::valid::ValidationFlags::all(), naga::valid::Capabilities::all());
        v.validate(&module).expect("taau.wgsl validates");
    }

    #[test]
    fn fsr1_shader_with_rcas_denoise_validates() {
        let module = naga::front::wgsl::parse_str(include_str!("fsr1.wgsl")).expect("fsr1.wgsl parses");
        let mut v = naga::valid::Validator::new(naga::valid::ValidationFlags::all(), naga::valid::Capabilities::all());
        v.validate(&module).expect("fsr1.wgsl validates");
    }

    #[test]
    fn params_match_the_shader_layout() {
        // vec2 render, vec2 output, vec2 jitter, vec2 flags, vec4 misc = 48 bytes
        assert_eq!(std::mem::size_of::<super::TaauParams>(), 48);
    }
}
