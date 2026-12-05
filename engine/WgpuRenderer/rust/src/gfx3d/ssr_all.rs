// SSR-ALL (visual-gap audit item 6, WGR_SSR_ALL=1, default OFF until the owner has seen the A/B):
// screen-space reflections on every surface REFLECT-001 does not classify -- walls, window
// frames, rock, metal sheds, polished floors -- which until now reflected only the SH sky.
//
// Reference: AMD FidelityFX SSSR (MIT, https://github.com/GPUOpen-Effects/FidelityFX-SSSR) --
// stochastic GGX-VNDF rays (Heitz 2018), a hierarchical depth traversal, then a temporal and
// spatial denoise. Chosen over parallax-corrected cubemap probes (Lagarde & Zanuttini 2012) and
// Godot's ReflectionProbe because those need capture placement and re-capture budgets this world
// does not have, while every input SSSR needs already exists here: the nearest-depth pyramid and
// its hierarchical march (REFLECT-001's ssr_march over GTAO's chain), the prepass normal, and the
// previous frame's lit image (`prev_color`).
//
// Pipeline, after GTAO and before the colour pass (the SSGI slot, and the same inputs):
//   trace   (half resolution, one ray per pixel on a 2x2 pattern over four frames)
//   resolve (full resolution: depth-aware 4x4 upsample + neighbourhood clamp + history)
//   copy    accum -> out (the camera group's binding 27) and its z -> the next frame's history z.
//
// Consumption (frame.wgsl ssr_all_radiance, shading.wgsl): shade() feeds the result into the
// EXISTING sky-specular split as the reflected radiance in place of the SH sky, weighted by the
// confidence and by the material's gloss (the lane the split already takes -- the one the
// material work, feat/ofp-materials WGR_GGX_ALL, drives). Where the ray missed, the fallback is
// the probe volume's irradiance in the mirror direction (REN-GI-001's local probes: an interior
// stops reflecting open sky), then the SH sky as before. The BRDF is not changed.
//
// Knobs: WGR_SSR_ALL_ALPHA (trace lobe, GGX alpha, 0.12), WGR_SSR_ALL_REACH (m, 40),
// WGR_SSR_ALL_MAX_Z (farthest traced view z, m, 120), WGR_SSR_ALL_STEPS (march budget, 64),
// WGR_SSR_ALL_ALPHA_T (temporal new-sample weight, 0.15), WGR_SSR_ALL_GLOSS (gloss at which SSR
// reaches full weight, 0.55, see frame.wgsl), WGR_SSR_ALL_PROBE (share of the probe fallback, 1).

static TEXTURE_LIMIT_OK: std::sync::atomic::AtomicBool = std::sync::atomic::AtomicBool::new(!cfg!(test));

/// Binding 27 is one more sampled fragment texture in the camera group (after SSGI's 25 and
/// SSS-BEND's 26): only where the device grants it.
pub fn set_device_limit(max_sampled_textures_per_stage: u32) {
    let ok = max_sampled_textures_per_stage >= 19;
    TEXTURE_LIMIT_OK.store(ok, std::sync::atomic::Ordering::Relaxed);
    if wanted() {
        eprintln!("[wgr] SSR-ALL stochastic screen-space reflections on every surface: {} (WGR_SSR_ALL=1)",
            if ok { "on" } else { "off: the device grants too few sampled textures per stage" });
    }
}

fn wanted() -> bool {
    static ON: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    *ON.get_or_init(|| matches!(std::env::var("WGR_SSR_ALL").as_deref(), Ok("1") | Ok("on")))
}

pub fn enabled_by_env() -> bool {
    wanted() && TEXTURE_LIMIT_OK.load(std::sync::atomic::Ordering::Relaxed)
}

fn env_f32(name: &str, default: f32) -> f32 {
    std::env::var(name).ok().and_then(|v| v.trim().parse::<f32>().ok()).filter(|v| v.is_finite()).unwrap_or(default)
}

/// (gloss at full SSR weight, probe fallback share) for frame.wgsl, via the shader defs.
pub fn consumer_knobs() -> (f32, f32) {
    (env_f32("WGR_SSR_ALL_GLOSS", 0.55).clamp(0.05, 1.0), env_f32("WGR_SSR_ALL_PROBE", 1.0).clamp(0.0, 1.0))
}

const FORMAT: wgpu::TextureFormat = wgpu::TextureFormat::Rgba16Float;
const ZFORMAT: wgpu::TextureFormat = wgpu::TextureFormat::R32Float;

#[repr(C)]
#[derive(Clone, Copy, bytemuck::Pod, bytemuck::Zeroable)]
struct SsrAllParams {
    proj: [f32; 16],
    reproj: [f32; 16],
    misc: [f32; 4],
    tune: [f32; 4],
    blend: [f32; 4],
    extra: [f32; 4],
}

struct Targets {
    _raw: wgpu::Texture,
    raw_view: wgpu::TextureView,
    accum: wgpu::Texture,
    accum_view: wgpu::TextureView,
    out: wgpu::Texture,
    out_view: wgpu::TextureView,
    zacc: wgpu::Texture,
    zacc_view: wgpu::TextureView,
    zhist: wgpu::Texture,
    zhist_view: wgpu::TextureView,
    full: (u32, u32),
    half: (u32, u32),
}

pub struct SsrAll {
    pub enabled: bool,
    trace_layout: wgpu::BindGroupLayout,
    resolve_layout: wgpu::BindGroupLayout,
    trace_pipeline: wgpu::ComputePipeline,
    resolve_pipeline: wgpu::ComputePipeline,
    params: wgpu::Buffer,
    sampler: wgpu::Sampler,
    targets: Option<Targets>,
    dummy_view: wgpu::TextureView,
    /// Bumped whenever the target the camera group binds changes.
    pub generation: u64,
    trace_bind: Option<(wgpu::BindGroup, (u64, u64, u64))>,
    resolve_bind: Option<(wgpu::BindGroup, (u64, u64))>,
    history_valid: bool,
    reproj: Option<[f32; 16]>,
    frame: u32,
}

impl SsrAll {
    pub fn new(device: &wgpu::Device, composer: &mut naga_oil::compose::Composer) -> Self {
        let enabled = enabled_by_env();
        let cs = wgpu::ShaderStages::COMPUTE;
        let tex = |binding, filterable| wgpu::BindGroupLayoutEntry {
            binding,
            visibility: cs,
            ty: wgpu::BindingType::Texture {
                sample_type: wgpu::TextureSampleType::Float { filterable },
                view_dimension: wgpu::TextureViewDimension::D2,
                multisampled: false,
            },
            count: None,
        };
        let samp = |binding| wgpu::BindGroupLayoutEntry {
            binding,
            visibility: cs,
            ty: wgpu::BindingType::Sampler(wgpu::SamplerBindingType::Filtering),
            count: None,
        };
        let ubo = |binding| wgpu::BindGroupLayoutEntry {
            binding,
            visibility: cs,
            ty: wgpu::BindingType::Buffer { ty: wgpu::BufferBindingType::Uniform, has_dynamic_offset: false, min_binding_size: None },
            count: None,
        };
        let out = |binding, format| wgpu::BindGroupLayoutEntry {
            binding,
            visibility: cs,
            ty: wgpu::BindingType::StorageTexture {
                access: wgpu::StorageTextureAccess::WriteOnly,
                format,
                view_dimension: wgpu::TextureViewDimension::D2,
            },
            count: None,
        };
        let trace_layout = device.create_bind_group_layout(&wgpu::BindGroupLayoutDescriptor {
            label: Some("wgr_ssr_all_trace_layout"),
            entries: &[tex(0, false), tex(1, false), tex(2, true), samp(3), ubo(4), out(5, FORMAT)],
        });
        let resolve_layout = device.create_bind_group_layout(&wgpu::BindGroupLayoutDescriptor {
            label: Some("wgr_ssr_all_resolve_layout"),
            entries: &[
                tex(10, false),
                tex(11, true),
                samp(12),
                ubo(13),
                out(14, FORMAT),
                tex(15, false),
                tex(16, false),
                out(17, ZFORMAT),
                tex(18, false),
            ],
        });
        let module = crate::shaders::make_module(device, composer, "wgr_ssr_all", include_str!("ssr_all.wgsl"), "gfx3d/ssr_all.wgsl");
        let mk = |label: &'static str, layout: &wgpu::BindGroupLayout, entry: &'static str| {
            let pl = device.create_pipeline_layout(&wgpu::PipelineLayoutDescriptor {
                label: Some(label),
                bind_group_layouts: &[Some(layout)],
                immediate_size: 0,
            });
            device.create_compute_pipeline(&wgpu::ComputePipelineDescriptor {
                label: Some(label),
                layout: Some(&pl),
                module: &module,
                entry_point: Some(entry),
                compilation_options: Default::default(),
                cache: crate::pipeline_cache::get(device),
            })
        };
        let trace_pipeline = mk("wgr_ssr_all_trace", &trace_layout, "cs_ssr_all_trace");
        let resolve_pipeline = mk("wgr_ssr_all_resolve", &resolve_layout, "cs_ssr_all_resolve");
        let params = device.create_buffer(&wgpu::BufferDescriptor {
            label: Some("wgr_ssr_all_params"),
            size: std::mem::size_of::<SsrAllParams>() as u64,
            usage: wgpu::BufferUsages::UNIFORM | wgpu::BufferUsages::COPY_DST,
            mapped_at_creation: false,
        });
        let sampler = device.create_sampler(&wgpu::SamplerDescriptor {
            label: Some("wgr_ssr_all_sampler"),
            address_mode_u: wgpu::AddressMode::ClampToEdge,
            address_mode_v: wgpu::AddressMode::ClampToEdge,
            mag_filter: wgpu::FilterMode::Linear,
            min_filter: wgpu::FilterMode::Linear,
            mipmap_filter: wgpu::MipmapFilterMode::Linear,
            ..Default::default()
        });
        let dummy_view = device
            .create_texture(&wgpu::TextureDescriptor {
                label: Some("wgr_ssr_all_dummy"),
                size: wgpu::Extent3d { width: 1, height: 1, depth_or_array_layers: 1 },
                mip_level_count: 1,
                sample_count: 1,
                dimension: wgpu::TextureDimension::D2,
                format: FORMAT,
                usage: wgpu::TextureUsages::TEXTURE_BINDING,
                view_formats: &[],
            })
            .create_view(&Default::default());
        Self {
            enabled,
            trace_layout,
            resolve_layout,
            trace_pipeline,
            resolve_pipeline,
            params,
            sampler,
            targets: None,
            dummy_view,
            generation: 1,
            trace_bind: None,
            resolve_bind: None,
            history_valid: false,
            reproj: None,
            frame: 0,
        }
    }

    /// The texture shade() reads (camera group binding 27), or a 1x1 dummy (zero confidence).
    pub fn view(&self) -> &wgpu::TextureView {
        self.targets.as_ref().map(|t| &t.out_view).unwrap_or(&self.dummy_view)
    }

    pub fn ensure(&mut self, device: &wgpu::Device, depth_size: (u32, u32)) {
        if !self.enabled || depth_size.0 == 0 || depth_size.1 == 0 {
            return;
        }
        if self.targets.as_ref().map(|t| t.full) == Some(depth_size) {
            return;
        }
        let half = (depth_size.0.div_ceil(2), depth_size.1.div_ceil(2));
        let make = |label: &str, dims: (u32, u32), format, usage: wgpu::TextureUsages| {
            let t = device.create_texture(&wgpu::TextureDescriptor {
                label: Some(label),
                size: wgpu::Extent3d { width: dims.0, height: dims.1, depth_or_array_layers: 1 },
                mip_level_count: 1,
                sample_count: 1,
                dimension: wgpu::TextureDimension::D2,
                format,
                usage,
                view_formats: &[],
            });
            let v = t.create_view(&Default::default());
            (t, v)
        };
        use wgpu::TextureUsages as U;
        let full = depth_size;
        let (raw, raw_view) = make("wgr_ssr_all_raw", half, FORMAT, U::STORAGE_BINDING | U::TEXTURE_BINDING);
        let (accum, accum_view) = make("wgr_ssr_all_accum", full, FORMAT, U::STORAGE_BINDING | U::COPY_SRC);
        let (out, out_view) = make("wgr_ssr_all_out", full, FORMAT, U::TEXTURE_BINDING | U::COPY_DST);
        let (zacc, zacc_view) = make("wgr_ssr_all_zacc", full, ZFORMAT, U::STORAGE_BINDING | U::COPY_SRC);
        let (zhist, zhist_view) = make("wgr_ssr_all_zhist", full, ZFORMAT, U::TEXTURE_BINDING | U::COPY_DST);
        self.targets = Some(Targets {
            _raw: raw, raw_view, accum, accum_view, out, out_view, zacc, zacc_view, zhist, zhist_view, full, half,
        });
        self.generation += 1;
        self.trace_bind = None;
        self.resolve_bind = None;
        self.history_valid = false;
    }

    pub fn set_reprojection(&mut self, reproj: Option<[f32; 16]>) {
        self.reproj = reproj;
        if reproj.is_none() {
            self.history_valid = false;
        }
    }

    /// Trace + resolve + copies. Inputs as for Ssgi::dispatch.
    #[allow(clippy::too_many_arguments)]
    pub fn dispatch(
        &mut self,
        device: &wgpu::Device,
        queue: &wgpu::Queue,
        encoder: &mut wgpu::CommandEncoder,
        depth_mips: &wgpu::TextureView,
        normal: &wgpu::TextureView,
        depth_gen: u64,
        prev_color: &wgpu::TextureView,
        prev_gen: u64,
        prev_ok: bool,
        prev_mips: u32,
        proj: &[f32; 16],
        view: &[f32; 16],
    ) {
        if !self.enabled {
            return;
        }
        let Some(t) = self.targets.as_ref() else {
            return;
        };
        let Some(reproj) = self.reproj else {
            self.history_valid = false;
            return;
        };
        let key = (self.generation, depth_gen, prev_gen);
        if self.trace_bind.as_ref().map(|(_, k)| *k) != Some(key) {
            let bind = device.create_bind_group(&wgpu::BindGroupDescriptor {
                label: Some("wgr_ssr_all_trace_bind"),
                layout: &self.trace_layout,
                entries: &[
                    wgpu::BindGroupEntry { binding: 0, resource: wgpu::BindingResource::TextureView(depth_mips) },
                    wgpu::BindGroupEntry { binding: 1, resource: wgpu::BindingResource::TextureView(normal) },
                    wgpu::BindGroupEntry { binding: 2, resource: wgpu::BindingResource::TextureView(prev_color) },
                    wgpu::BindGroupEntry { binding: 3, resource: wgpu::BindingResource::Sampler(&self.sampler) },
                    wgpu::BindGroupEntry { binding: 4, resource: self.params.as_entire_binding() },
                    wgpu::BindGroupEntry { binding: 5, resource: wgpu::BindingResource::TextureView(&t.raw_view) },
                ],
            });
            self.trace_bind = Some((bind, key));
        }
        let rkey = (self.generation, depth_gen);
        if self.resolve_bind.as_ref().map(|(_, k)| *k) != Some(rkey) {
            let bind = device.create_bind_group(&wgpu::BindGroupDescriptor {
                label: Some("wgr_ssr_all_resolve_bind"),
                layout: &self.resolve_layout,
                entries: &[
                    wgpu::BindGroupEntry { binding: 10, resource: wgpu::BindingResource::TextureView(&t.raw_view) },
                    wgpu::BindGroupEntry { binding: 11, resource: wgpu::BindingResource::TextureView(&t.out_view) },
                    wgpu::BindGroupEntry { binding: 12, resource: wgpu::BindingResource::Sampler(&self.sampler) },
                    wgpu::BindGroupEntry { binding: 13, resource: self.params.as_entire_binding() },
                    wgpu::BindGroupEntry { binding: 14, resource: wgpu::BindingResource::TextureView(&t.accum_view) },
                    wgpu::BindGroupEntry { binding: 15, resource: wgpu::BindingResource::TextureView(depth_mips) },
                    wgpu::BindGroupEntry { binding: 16, resource: wgpu::BindingResource::TextureView(&t.zhist_view) },
                    wgpu::BindGroupEntry { binding: 17, resource: wgpu::BindingResource::TextureView(&t.zacc_view) },
                    wgpu::BindGroupEntry { binding: 18, resource: wgpu::BindingResource::TextureView(normal) },
                ],
            });
            self.resolve_bind = Some((bind, rkey));
        }
        let inv_view = glam::DMat4::from_cols_array(&view.map(f64::from)).inverse();
        let r = glam::DMat4::from_cols_array(&reproj.map(f64::from));
        let max_z = env_f32("WGR_SSR_ALL_MAX_Z", 120.0).clamp(5.0, 1000.0);
        let params = SsrAllParams {
            proj: *proj,
            reproj: (r * inv_view).as_mat4().to_cols_array(),
            misc: [1.0, t.full.0 as f32, t.full.1 as f32, env_f32("WGR_SSR_ALL_REACH", 40.0).clamp(1.0, 200.0)],
            tune: [
                env_f32("WGR_SSR_ALL_ALPHA", 0.12).clamp(0.002, 1.0),
                max_z,
                (self.frame % 64) as f32,
                env_f32("WGR_SSR_ALL_STEPS", 64.0).clamp(8.0, 256.0),
            ],
            blend: [
                env_f32("WGR_SSR_ALL_ALPHA_T", 0.15).clamp(0.02, 1.0),
                // The sky-ambient knob is divided out in shade() (frame.wgsl), which has it.
                1.0,
                if prev_ok { 1.0 } else { 0.0 },
                if self.history_valid { 1.0 } else { 0.0 },
            ],
            extra: [prev_mips.saturating_sub(1) as f32, 0.7, 0.0, 0.0],
        };
        queue.write_buffer(&self.params, 0, bytemuck::bytes_of(&params));
        {
            let mut pass = encoder.begin_compute_pass(&wgpu::ComputePassDescriptor { label: Some("wgr_ssr_all_trace"), timestamp_writes: None });
            pass.set_pipeline(&self.trace_pipeline);
            pass.set_bind_group(0, &self.trace_bind.as_ref().unwrap().0, &[]);
            pass.dispatch_workgroups(t.half.0.div_ceil(8), t.half.1.div_ceil(8), 1);
        }
        {
            let mut pass = encoder.begin_compute_pass(&wgpu::ComputePassDescriptor { label: Some("wgr_ssr_all_resolve"), timestamp_writes: None });
            pass.set_pipeline(&self.resolve_pipeline);
            pass.set_bind_group(0, &self.resolve_bind.as_ref().unwrap().0, &[]);
            pass.dispatch_workgroups(t.full.0.div_ceil(8), t.full.1.div_ceil(8), 1);
        }
        let ext = wgpu::Extent3d { width: t.full.0, height: t.full.1, depth_or_array_layers: 1 };
        encoder.copy_texture_to_texture(t.accum.as_image_copy(), t.out.as_image_copy(), ext);
        encoder.copy_texture_to_texture(t.zacc.as_image_copy(), t.zhist.as_image_copy(), ext);
        self.history_valid = true;
        self.frame = self.frame.wrapping_add(1);
    }
}

#[cfg(test)]
mod tests {
    #[test]
    fn ssr_all_pipelines_build_on_a_real_device() {
        let Some((device, _queue)) = crate::gfx3d::cull::tests::headless() else {
            return;
        };
        let mut composer = crate::shaders::build_composer();
        let s = super::SsrAll::new(&device, &mut composer);
        assert_eq!(s.generation, 1);
    }
}
