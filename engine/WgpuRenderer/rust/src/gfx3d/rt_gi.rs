// HW-RT phase 2: ray-traced diffuse GI (rt_gi.wgsl says what is traced and how a hit is lit).
//
// Switch: WGR_RT_GI=1 at launch on an RT adapter, default off. It takes the place of the screen-space
// GI TRACE only: same half-resolution target, same temporal + spatial resolve (ssgi.rs), same
// consumer in shade() -- so with the switch unset this file creates nothing, no shader changes and
// the frame is the SSGI frame bit for bit. Needs the screen-space GI plumbing (WGR_SSGI, on by
// default) and the RT scene (rt_scene.rs, built when any RT consumer asks for it).
//
// WGR_RT_GI_LEN    ray length (m, default 30): past it a ray takes the sky (upward) or the SSGI miss.
// WGR_RT_GI_RAYS   rays per half-resolution texel and frame (default 1 = 1 spp).
// WGR_RT_GI_MAX_Z  farthest view z traced (m, default 120): past it the probe volume alone.
// WGR_RT_GI_ALPHA  the resolve's new-sample weight in RT mode (default 0.08: 1 spp wants more history).
// WGR_RT_GI_TOGGLE_S=<p>  one-launch A/B: RT in the odd <p>-second windows of the wall clock, SSGI in
//                  the even ones (each flip logged with its unix time).

use crate::rt::knob;

#[repr(C)]
#[derive(Clone, Copy, bytemuck::Pod, bytemuck::Zeroable)]
struct RtGiParams {
    proj: [f32; 16],
    reproj: [f32; 16],
    inv_view: [f32; 16],
    misc: [f32; 4],
    tune: [f32; 4],
    sun: [f32; 4],
    up: [f32; 4],
    split: [u32; 4],
    alb: [f32; 4],
}

/// Asked for at launch (the scene and the module are only made when this is true and RT is active).
pub(crate) fn wanted() -> bool {
    static ON: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    // Default on since 2026-11-29, except where the driver cannot compile the trace (crate::rt_gi_default).
    *ON.get_or_init(|| std::env::var("WGR_RT_GI").map_or_else(|_| crate::rt_gi_default(), |v| v.trim() != "0")) && crate::rt::active()
}

/// This frame traces with rays (else the SSGI march runs, as without the switch).
pub(crate) fn on_this_frame() -> bool {
    if !wanted() || knob("WGR_RT_GI", 1.0) < 0.5 {
        return false;
    }
    static P: std::sync::OnceLock<Option<f64>> = std::sync::OnceLock::new();
    let Some(p) = *P.get_or_init(|| {
        std::env::var("WGR_RT_GI_TOGGLE_S").ok().and_then(|v| v.trim().parse::<f64>().ok()).filter(|v| v.is_finite() && *v > 0.0)
    }) else {
        return true;
    };
    let now = std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).map(|d| d.as_secs_f64()).unwrap_or(0.0);
    let on = ((now / p).floor() as i64) % 2 == 1;
    static LAST: std::sync::atomic::AtomicI8 = std::sync::atomic::AtomicI8::new(-1);
    if LAST.swap(on as i8, std::sync::atomic::Ordering::Relaxed) != on as i8 {
        eprintln!("[wgr] HW-RT GI toggle: {} at unix_ms {}", if on { "ON" } else { "OFF" }, (now * 1000.0) as u64);
    }
    on
}

/// The resolve's new-sample weight while RT traces.
pub(crate) fn blend() -> f32 {
    knob("WGR_RT_GI_ALPHA", 0.08).clamp(0.02, 1.0)
}

/// What the trace reads besides the SSGI inputs: the frame's RT scene.
pub(crate) struct RtGiScene<'a> {
    pub tlas: &'a wgpu::Tlas,
    pub tlas_gen: u64,
    pub geoms: &'a wgpu::Buffer,
    pub geoms_gen: u64,
    pub pool_v: &'a wgpu::Buffer,
    pub pool_i: &'a wgpu::Buffer,
    pub pool_gen: u64,
    pub tex_bind: &'a wgpu::BindGroup,
    pub to_sun_world: glam::Vec3,
}

pub(crate) struct RtGi {
    layout: wgpu::BindGroupLayout,
    pipeline: wgpu::ComputePipeline,
    params: wgpu::Buffer,
    bind: Option<(wgpu::BindGroup, [u64; 7])>,
}

impl RtGi {
    /// Only with RT active (the module needs the ray-query feature to compile).
    pub(crate) fn new(device: &wgpu::Device, camera_layout: &wgpu::BindGroupLayout, tex_layout: &wgpu::BindGroupLayout) -> Self {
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
        let storage = |binding| wgpu::BindGroupLayoutEntry {
            binding,
            visibility: cs,
            ty: wgpu::BindingType::Buffer { ty: wgpu::BufferBindingType::Storage { read_only: true }, has_dynamic_offset: false, min_binding_size: None },
            count: None,
        };
        let layout = device.create_bind_group_layout(&wgpu::BindGroupLayoutDescriptor {
            label: Some("wgr_rt_gi_layout"),
            entries: &[
                tex(0, false),
                tex(1, false),
                tex(2, true),
                wgpu::BindGroupLayoutEntry { binding: 3, visibility: cs, ty: wgpu::BindingType::Sampler(wgpu::SamplerBindingType::Filtering), count: None },
                wgpu::BindGroupLayoutEntry {
                    binding: 4,
                    visibility: cs,
                    ty: wgpu::BindingType::Buffer { ty: wgpu::BufferBindingType::Uniform, has_dynamic_offset: false, min_binding_size: None },
                    count: None,
                },
                wgpu::BindGroupLayoutEntry {
                    binding: 5,
                    visibility: cs,
                    ty: wgpu::BindingType::StorageTexture {
                        access: wgpu::StorageTextureAccess::WriteOnly,
                        format: wgpu::TextureFormat::Rgba16Float,
                        view_dimension: wgpu::TextureViewDimension::D2,
                    },
                    count: None,
                },
                wgpu::BindGroupLayoutEntry { binding: 6, visibility: cs, ty: wgpu::BindingType::AccelerationStructure { vertex_return: false }, count: None },
                storage(7),
                storage(8),
                storage(9),
                storage(10),
                storage(11),
            ],
        });
        let module = compose_module();
        let module = device.create_shader_module(wgpu::ShaderModuleDescriptor {
            label: Some("wgr_rt_gi"),
            source: wgpu::ShaderSource::Naga(std::borrow::Cow::Owned(module)),
        });
        let pl = device.create_pipeline_layout(&wgpu::PipelineLayoutDescriptor {
            label: Some("wgr_rt_gi"),
            bind_group_layouts: &[Some(camera_layout), Some(&layout), Some(tex_layout)],
            immediate_size: 0,
        });
        let pipeline = device.create_compute_pipeline(&wgpu::ComputePipelineDescriptor {
            label: Some("wgr_rt_gi"),
            layout: Some(&pl),
            module: &module,
            entry_point: Some("cs_rt_gi_trace"),
            compilation_options: Default::default(),
            cache: crate::pipeline_cache::get(device),
        });
        let params = device.create_buffer(&wgpu::BufferDescriptor {
            label: Some("wgr_rt_gi_params"),
            size: std::mem::size_of::<RtGiParams>() as u64,
            usage: wgpu::BufferUsages::UNIFORM | wgpu::BufferUsages::COPY_DST,
            mapped_at_creation: false,
        });
        eprintln!(
            "[wgr] HW-RT GI: on (WGR_RT_GI=1): rays={} len={} m max_z={} m alpha={}",
            knob("WGR_RT_GI_RAYS", 1.0),
            knob("WGR_RT_GI_LEN", 30.0),
            knob("WGR_RT_GI_MAX_Z", 120.0),
            blend()
        );
        Self { layout, pipeline, params, bind: None }
    }

    /// Record the trace into `raw` (SSGI's raw target). `frame` = SSGI's frame index (the 2x2 walk),
    /// `reproj_view` = view space -> the previous frame's clip, as the SSGI trace gets it.
    #[allow(clippy::too_many_arguments)]
    pub(crate) fn trace(
        &mut self,
        device: &wgpu::Device,
        queue: &wgpu::Queue,
        encoder: &mut wgpu::CommandEncoder,
        camera_bind: &wgpu::BindGroup,
        cam_off: u32,
        scene: &RtGiScene<'_>,
        depth_mips: &wgpu::TextureView,
        normal: &wgpu::TextureView,
        depth_gen: u64,
        prev_color: &wgpu::TextureView,
        prev_gen: u64,
        prev_ok: bool,
        sampler: &wgpu::Sampler,
        raw: &wgpu::TextureView,
        raw_gen: u64,
        dims: (u32, u32),
        proj: &[f32; 16],
        reproj_view: [f32; 16],
        inv_view: [f32; 16],
        view: &[f32; 16],
        full: (u32, u32),
        frame: u32,
        prev_mip: f32,
    ) {
        let align = u64::from(device.limits().min_storage_buffer_offset_alignment.max(4));
        let lim = (u64::from(device.limits().max_storage_buffer_binding_size) / align) * align;
        fn window_at(b: &wgpu::Buffer, w: u32, lim: u64) -> wgpu::BindingResource<'_> {
            let size = b.size();
            let (off, len) = if w == 0 { (0, size.min(lim)) } else if size > lim { (lim, (size - lim).min(lim)) } else { (0, size.min(256)) };
            wgpu::BindingResource::Buffer(wgpu::BufferBinding { buffer: b, offset: off, size: std::num::NonZeroU64::new(len) })
        }
        let split = |b: &wgpu::Buffer| if b.size() > lim { (lim / 4) as u32 } else { u32::MAX };
        let key = [raw_gen, depth_gen, prev_gen, scene.tlas_gen, scene.geoms_gen, scene.pool_gen, dims.0 as u64 | (dims.1 as u64) << 32];
        if self.bind.as_ref().map(|(_, k)| *k) != Some(key) {
            let bind = device.create_bind_group(&wgpu::BindGroupDescriptor {
                label: Some("wgr_rt_gi_bind"),
                layout: &self.layout,
                entries: &[
                    wgpu::BindGroupEntry { binding: 0, resource: wgpu::BindingResource::TextureView(depth_mips) },
                    wgpu::BindGroupEntry { binding: 1, resource: wgpu::BindingResource::TextureView(normal) },
                    wgpu::BindGroupEntry { binding: 2, resource: wgpu::BindingResource::TextureView(prev_color) },
                    wgpu::BindGroupEntry { binding: 3, resource: wgpu::BindingResource::Sampler(sampler) },
                    wgpu::BindGroupEntry { binding: 4, resource: self.params.as_entire_binding() },
                    wgpu::BindGroupEntry { binding: 5, resource: wgpu::BindingResource::TextureView(raw) },
                    wgpu::BindGroupEntry { binding: 6, resource: scene.tlas.as_binding() },
                    wgpu::BindGroupEntry { binding: 7, resource: scene.geoms.as_entire_binding() },
                    wgpu::BindGroupEntry { binding: 8, resource: window_at(scene.pool_v, 0, lim) },
                    wgpu::BindGroupEntry { binding: 9, resource: window_at(scene.pool_i, 0, lim) },
                    wgpu::BindGroupEntry { binding: 10, resource: window_at(scene.pool_v, 1, lim) },
                    wgpu::BindGroupEntry { binding: 11, resource: window_at(scene.pool_i, 1, lim) },
                ],
            });
            self.bind = Some((bind, key));
        }
        let vm = glam::Mat4::from_cols_array(view);
        let l = (vm * scene.to_sun_world.extend(0.0)).truncate().normalize_or_zero();
        let up = (vm * glam::Vec4::new(0.0, 1.0, 0.0, 0.0)).truncate().normalize_or_zero();
        let ta = [
            knob("WGR_RT_GI_TERRAIN_R", 0.16) as f32,
            knob("WGR_RT_GI_TERRAIN_G", 0.17) as f32,
            knob("WGR_RT_GI_TERRAIN_B", 0.11) as f32,
        ];
        let params = RtGiParams {
            proj: *proj,
            reproj: reproj_view,
            inv_view,
            misc: [1.0, full.0 as f32, full.1 as f32, knob("WGR_RT_GI_LEN", 30.0).clamp(1.0, 500.0) as f32],
            tune: [
                knob("WGR_RT_GI_RAYS", 1.0).clamp(1.0, 8.0).round() as f32,
                knob("WGR_RT_GI_MAX_Z", 120.0).clamp(1.0, 2000.0) as f32,
                (frame % 64) as f32,
                knob("WGR_RT_ALPHA_DIST", 40.0).clamp(0.0, 500.0) as f32,
            ],
            sun: [l.x, l.y, l.z, scene.to_sun_world.y],
            up: [up.x, up.y, up.z, if prev_ok { 1.0 } else { 0.0 }],
            split: [split(scene.pool_v), split(scene.pool_i), knob("WGR_RT_ALPHA_STEPS", 8.0).clamp(1.0, 64.0) as u32, 0],
            alb: [ta[0], ta[1], ta[2], prev_mip],
        };
        queue.write_buffer(&self.params, 0, bytemuck::bytes_of(&params));
        let mut pass = encoder.begin_compute_pass(&wgpu::ComputePassDescriptor { label: Some("wgr_rt_gi"), timestamp_writes: None });
        pass.set_pipeline(&self.pipeline);
        pass.set_bind_group(0, camera_bind, &[cam_off]);
        pass.set_bind_group(1, &self.bind.as_ref().unwrap().0, &[]);
        pass.set_bind_group(2, scene.tex_bind, &[]);
        pass.dispatch_workgroups(dims.0.div_ceil(8), dims.1.div_ceil(8), 1);
    }
}

/// rt_gi.wgsl composed against the shared modules (frame.wgsl's probe and sky lookups), with the
/// ray-query capability the standard composer does not grant (RT-less builds never compose this).
pub(crate) fn compose_module() -> naga::Module {
    let mut composer = crate::shaders::build_composer();
    composer.capabilities |= naga::valid::Capabilities::RAY_QUERY;
    crate::shaders::compose_entry(&mut composer, "wgr_rt_gi", include_str!("rt_gi.wgsl"), "gfx3d/rt_gi.wgsl")
}

#[cfg(test)]
mod tests {
    // The trace composes with frame.wgsl and validates with ray queries on the CPU; the RT-less
    // shaders never mention it.
    #[test]
    fn rt_gi_wgsl_composes_and_validates() {
        let module = super::compose_module();
        let mut v = naga::valid::Validator::new(naga::valid::ValidationFlags::all(), naga::valid::Capabilities::all());
        v.validate(&module).expect("rt_gi.wgsl validates");
    }

    #[test]
    fn ssgi_shader_has_no_ray_query() {
        assert!(!include_str!("ssgi.wgsl").contains("ray_query"));
        assert!(!include_str!("../shaders/frame.wgsl").contains("rayQuery"));
    }
}
