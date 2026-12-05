// REN-GI-012 — screen-space GI over the probe/voxel volume (WGR_SSGI, ON by default since 2026-11-04;
// WGR_SSGI=0 turns it off).
//
// The probe volume is 2.5 m apart: it can say "this street is lit by the house fronts" but not
// "this half metre of wall is lit by the sunlit cart beside it", nor "this corner under the eaves
// is darker than the wall a metre out". That near field is exactly what the screen already holds:
// this frame's depth and normals (GTAO's linear view-Z chain and the prepass normal) and last
// frame's lit image (the REFLECT-001 copy, `prev_color`). Per half-resolution pixel a few
// cosine-distributed rays march the depth chain with the reflection march (ssr_march: the same
// hierarchical walk, a smaller budget, a short reach); a hit takes the radiance last frame's image
// had there, a miss takes the probe volume's irradiance at the pixel -- which since REN-GI-011 is
// lit by the voxel scene -- so the screen term only REPLACES what it can see and the volume fills
// in the rest. A temporal resolve (reprojected history, depth-checked) accumulates it, and shade()
// reads the result in place of the probe irradiance (frame.wgsl ssgi_irradiance).
//
// Order inside the frame: after GTAO (its chain and resolved normal) and the reflection trace,
// before the colour pass. The resolve writes a twin that is copied into the texture the camera
// group binds, because the trace binds the camera group (for the probe fallback) and wgpu forbids
// one texture being sampled and storage-written in the same dispatch.

/// SSGI's result is the 17th sampled texture of the fragment stage, so it only runs where the device
/// grants more than WebGPU's default 16. Assumed granted (every desktop adapter offers far more), so the
/// shader prewarm -- which starts before the adapter exists -- composes the variant actually used;
/// lib.rs corrects it from the requested limits before the renderer builds anything. Tests run on the
/// default 16 and start without it.
static TEXTURE_LIMIT_OK: std::sync::atomic::AtomicBool = std::sync::atomic::AtomicBool::new(!cfg!(test));

pub fn set_device_limit(max_sampled_textures_per_stage: u32) {
    let ok = max_sampled_textures_per_stage >= 17;
    TEXTURE_LIMIT_OK.store(ok, std::sync::atomic::Ordering::Relaxed);
    if wanted() {
        eprintln!("[wgr] REN-GI-012 screen-space GI: {} (WGR_SSGI=0 = off), rays={} reach={} m",
            if ok { "on" } else { "off: the device grants only 16 sampled textures per stage" }, rays(), reach());
    }
}

/// On by default since 2026-11-04 (owner, after the barn A/B); WGR_SSGI=0 turns it off.
fn wanted() -> bool {
    static ON: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    *ON.get_or_init(|| std::env::var("WGR_SSGI").as_deref() != Ok("0"))
}

pub fn enabled_by_env() -> bool {
    wanted() && TEXTURE_LIMIT_OK.load(std::sync::atomic::Ordering::Relaxed)
}

fn env_f32(name: &str, default: f32) -> f32 {
    std::env::var(name).ok().and_then(|v| v.trim().parse::<f32>().ok()).filter(|v| v.is_finite()).unwrap_or(default)
}

fn rays() -> u32 {
    env_f32("WGR_SSGI_RAYS", 2.0).clamp(1.0, 8.0) as u32
}

fn reach() -> f32 {
    env_f32("WGR_SSGI_REACH", 6.0).clamp(0.5, 50.0)
}

const FORMAT: wgpu::TextureFormat = wgpu::TextureFormat::Rgba16Float;
/// Farthest view depth traced (m): beyond it the probe volume alone carries the indirect light.
const MAX_Z: f32 = 150.0;

#[repr(C)]
#[derive(Clone, Copy, bytemuck::Pod, bytemuck::Zeroable)]
struct SsgiParams {
    proj: [f32; 16],
    reproj: [f32; 16],
    inv_view: [f32; 16],
    misc: [f32; 4],
    tune: [f32; 4],
    blend: [f32; 4],
    hist: [f32; 4],
}

struct Targets {
    _raw: wgpu::Texture,
    raw_view: wgpu::TextureView,
    accum: wgpu::Texture,
    accum_view: wgpu::TextureView,
    out: wgpu::Texture,
    out_view: wgpu::TextureView,
    dims: (u32, u32),
}

/// What the HW-RT GI trace (rt_gi.rs) needs of this frame's SSGI state to write the raw target.
pub struct RtTraceFrame<'a> {
    pub raw: &'a wgpu::TextureView,
    pub raw_gen: u64,
    pub dims: (u32, u32),
    pub frame: u32,
    pub reproj_view: [f32; 16],
    pub inv_view: [f32; 16],
    pub sampler: &'a wgpu::Sampler,
    pub prev_mip: f32,
}

pub struct Ssgi {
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
    resolve_bind: Option<(wgpu::BindGroup, u64)>,
    history_valid: bool,
    reproj: Option<[f32; 16]>,
    frame: u32,
}

impl Ssgi {
    pub fn new(device: &wgpu::Device, composer: &mut naga_oil::compose::Composer, camera_layout: &wgpu::BindGroupLayout) -> Self {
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
        let out = |binding| wgpu::BindGroupLayoutEntry {
            binding,
            visibility: cs,
            ty: wgpu::BindingType::StorageTexture {
                access: wgpu::StorageTextureAccess::WriteOnly,
                format: FORMAT,
                view_dimension: wgpu::TextureViewDimension::D2,
            },
            count: None,
        };
        let trace_layout = device.create_bind_group_layout(&wgpu::BindGroupLayoutDescriptor {
            label: Some("wgr_ssgi_trace_layout"),
            entries: &[tex(0, false), tex(1, false), tex(2, true), samp(3), ubo(4), out(5)],
        });
        let resolve_layout = device.create_bind_group_layout(&wgpu::BindGroupLayoutDescriptor {
            label: Some("wgr_ssgi_resolve_layout"),
            entries: &[tex(10, false), tex(11, true), samp(12), ubo(13), out(14)],
        });
        let module = crate::shaders::make_module(device, composer, "wgr_ssgi", include_str!("ssgi.wgsl"), "gfx3d/ssgi.wgsl");
        let trace_pl = device.create_pipeline_layout(&wgpu::PipelineLayoutDescriptor {
            label: Some("wgr_ssgi_trace"),
            bind_group_layouts: &[Some(camera_layout), Some(&trace_layout)],
            immediate_size: 0,
        });
        let trace_pipeline = device.create_compute_pipeline(&wgpu::ComputePipelineDescriptor {
            label: Some("wgr_ssgi_trace"),
            layout: Some(&trace_pl),
            module: &module,
            entry_point: Some("cs_ssgi_trace"),
            compilation_options: Default::default(),
            cache: crate::pipeline_cache::get(device),
        });
        let resolve_pl = device.create_pipeline_layout(&wgpu::PipelineLayoutDescriptor {
            label: Some("wgr_ssgi_resolve"),
            bind_group_layouts: &[None, Some(&resolve_layout)],
            immediate_size: 0,
        });
        let resolve_pipeline = device.create_compute_pipeline(&wgpu::ComputePipelineDescriptor {
            label: Some("wgr_ssgi_resolve"),
            layout: Some(&resolve_pl),
            module: &module,
            entry_point: Some("cs_ssgi_resolve"),
            compilation_options: Default::default(),
            cache: crate::pipeline_cache::get(device),
        });
        let params = device.create_buffer(&wgpu::BufferDescriptor {
            label: Some("wgr_ssgi_params"),
            size: std::mem::size_of::<SsgiParams>() as u64,
            usage: wgpu::BufferUsages::UNIFORM | wgpu::BufferUsages::COPY_DST,
            mapped_at_creation: false,
        });
        let sampler = device.create_sampler(&wgpu::SamplerDescriptor {
            label: Some("wgr_ssgi_sampler"),
            address_mode_u: wgpu::AddressMode::ClampToEdge,
            address_mode_v: wgpu::AddressMode::ClampToEdge,
            mag_filter: wgpu::FilterMode::Linear,
            min_filter: wgpu::FilterMode::Linear,
            mipmap_filter: wgpu::MipmapFilterMode::Linear,
            ..Default::default()
        });
        let dummy_view = device
            .create_texture(&wgpu::TextureDescriptor {
                label: Some("wgr_ssgi_dummy"),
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

    /// The texture shade() reads (camera group binding 25): the resolved result, or a 1x1 dummy
    /// whose zero alpha reads as "no screen-space GI here".
    pub fn view(&self) -> &wgpu::TextureView {
        self.targets.as_ref().map(|t| &t.out_view).unwrap_or(&self.dummy_view)
    }

    /// Half the scene depth's size. Before the camera group is (re)built: bumps `generation`.
    pub fn ensure(&mut self, device: &wgpu::Device, depth_size: (u32, u32)) {
        if !self.enabled || depth_size.0 == 0 || depth_size.1 == 0 {
            return;
        }
        let dims = (depth_size.0.div_ceil(2), depth_size.1.div_ceil(2));
        if self.targets.as_ref().map(|t| t.dims) == Some(dims) {
            return;
        }
        let make = |label: &str, usage: wgpu::TextureUsages| {
            let t = device.create_texture(&wgpu::TextureDescriptor {
                label: Some(label),
                size: wgpu::Extent3d { width: dims.0, height: dims.1, depth_or_array_layers: 1 },
                mip_level_count: 1,
                sample_count: 1,
                dimension: wgpu::TextureDimension::D2,
                format: FORMAT,
                usage,
                view_formats: &[],
            });
            let v = t.create_view(&Default::default());
            (t, v)
        };
        use wgpu::TextureUsages as U;
        let (raw, raw_view) = make("wgr_ssgi_raw", U::STORAGE_BINDING | U::TEXTURE_BINDING);
        let (accum, accum_view) = make("wgr_ssgi_accum", U::STORAGE_BINDING | U::COPY_SRC);
        let (out, out_view) = make("wgr_ssgi_out", U::TEXTURE_BINDING | U::COPY_DST);
        self.targets = Some(Targets { _raw: raw, raw_view, accum, accum_view, out, out_view, dims });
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

    /// Trace + resolve + copy. `prev_color` is last frame's lit image (`prev_ok` once it holds
    /// one); `proj`/`view` the main camera's, the one the prepass rasterised.
    #[allow(clippy::too_many_arguments)]
    pub fn dispatch(
        &mut self,
        device: &wgpu::Device,
        queue: &wgpu::Queue,
        encoder: &mut wgpu::CommandEncoder,
        camera_bind: &wgpu::BindGroup,
        cam_off: u32,
        depth_mips: &wgpu::TextureView,
        normal: &wgpu::TextureView,
        depth_gen: u64,
        prev_color: &wgpu::TextureView,
        prev_gen: u64,
        prev_ok: bool,
        proj: &[f32; 16],
        view: &[f32; 16],
        full: (u32, u32),
        timers: &crate::gpu_timers::GpuTimers,
        rt_trace: Option<&mut dyn FnMut(&mut wgpu::CommandEncoder, RtTraceFrame<'_>)>,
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
                label: Some("wgr_ssgi_trace_bind"),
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
        if self.resolve_bind.as_ref().map(|(_, k)| *k) != Some(self.generation) {
            let bind = device.create_bind_group(&wgpu::BindGroupDescriptor {
                label: Some("wgr_ssgi_resolve_bind"),
                layout: &self.resolve_layout,
                entries: &[
                    wgpu::BindGroupEntry { binding: 10, resource: wgpu::BindingResource::TextureView(&t.raw_view) },
                    wgpu::BindGroupEntry { binding: 11, resource: wgpu::BindingResource::TextureView(&t.out_view) },
                    wgpu::BindGroupEntry { binding: 12, resource: wgpu::BindingResource::Sampler(&self.sampler) },
                    wgpu::BindGroupEntry { binding: 13, resource: self.params.as_entire_binding() },
                    wgpu::BindGroupEntry { binding: 14, resource: wgpu::BindingResource::TextureView(&t.accum_view) },
                ],
            });
            self.resolve_bind = Some((bind, self.generation));
        }
        let inv_view = glam::DMat4::from_cols_array(&view.map(f64::from)).inverse();
        let r = glam::DMat4::from_cols_array(&reproj.map(f64::from));
        let params = SsgiParams {
            proj: *proj,
            // View space -> the previous frame's clip (reproj takes camera-relative world).
            reproj: (r * inv_view).as_mat4().to_cols_array(),
            inv_view: inv_view.as_mat4().to_cols_array(),
            misc: [1.0, full.0 as f32, full.1 as f32, reach()],
            tune: [rays() as f32, MAX_Z, (self.frame % 64) as f32, env_f32("WGR_SSGI_STEPS", 24.0).clamp(4.0, 256.0)],
            blend: [
                if rt_trace.is_some() { crate::gfx3d::rt_gi::blend() } else { env_f32("WGR_SSGI_ALPHA", 0.12).clamp(0.02, 1.0) },
                env_f32("WGR_SSGI_LOD", 1.5),
                if prev_ok { 1.0 } else { 0.0 },
                0.0,
            ],
            hist: [if self.history_valid { 1.0 } else { 0.0 }, if rt_trace.is_some() { 1.0 } else { 0.0 }, 0.0, 0.0],
        };
        queue.write_buffer(&self.params, 0, bytemuck::bytes_of(&params));
        timers.begin(encoder, crate::gpu_timers::Region::Ssgi);
        if let Some(rt) = rt_trace {
            // HW-RT phase 2 (rt_gi.rs, WGR_RT_GI=1): rays against the TLAS write the same raw texel.
            rt(
                encoder,
                RtTraceFrame {
                    raw: &t.raw_view,
                    raw_gen: self.generation,
                    dims: t.dims,
                    frame: self.frame,
                    reproj_view: params.reproj,
                    inv_view: params.inv_view,
                    sampler: &self.sampler,
                    prev_mip: params.blend[1],
                },
            );
        } else {
            let mut pass = encoder.begin_compute_pass(&wgpu::ComputePassDescriptor { label: Some("wgr_ssgi_trace"), timestamp_writes: None });
            pass.set_pipeline(&self.trace_pipeline);
            pass.set_bind_group(0, camera_bind, &[cam_off]);
            pass.set_bind_group(1, &self.trace_bind.as_ref().unwrap().0, &[]);
            pass.dispatch_workgroups(t.dims.0.div_ceil(8), t.dims.1.div_ceil(8), 1);
        }
        {
            let mut pass = encoder.begin_compute_pass(&wgpu::ComputePassDescriptor { label: Some("wgr_ssgi_resolve"), timestamp_writes: None });
            pass.set_pipeline(&self.resolve_pipeline);
            pass.set_bind_group(1, &self.resolve_bind.as_ref().unwrap().0, &[]);
            pass.dispatch_workgroups(t.dims.0.div_ceil(8), t.dims.1.div_ceil(8), 1);
        }
        encoder.copy_texture_to_texture(
            t.accum.as_image_copy(),
            t.out.as_image_copy(),
            wgpu::Extent3d { width: t.dims.0, height: t.dims.1, depth_or_array_layers: 1 },
        );
        timers.end(encoder, crate::gpu_timers::Region::Ssgi);
        self.history_valid = true;
        self.frame = self.frame.wrapping_add(1);
    }
}

#[cfg(test)]
mod tests {
    // The trace imports frame.wgsl and calls gi_irradiance and the reflection march: build the
    // pipelines on a real device so a backend fault shows here, not at a deploy.
    #[test]
    fn ssgi_pipelines_build_on_a_real_device() {
        let Some((device, _queue)) = crate::gfx3d::cull::tests::headless() else {
            return;
        };
        let mut composer = crate::shaders::build_composer();
        let cameras = super::super::CameraGroup::new(&device);
        let s = super::Ssgi::new(&device, &mut composer, &cameras.layout);
        assert_eq!(s.generation, 1);
    }
}
