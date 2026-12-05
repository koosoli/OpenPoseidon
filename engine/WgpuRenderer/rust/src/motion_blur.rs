// MOTION-BLUR (visual-gap audit item 9): camera and object motion blur from the velocity buffer
// DLSS / TAAU already need (temporal.rs). Default OFF until the owner has seen the A/B.
//
//   WGR_MOTION_BLUR=<strength>   shutter angle as a fraction of the frame (0.5 = film's 180
//                                degrees); unset or 0 = off. "1"/"on" alone means 0.5.
//   WGR_MOTION_BLUR_SAMPLES      samples per side of the pixel (default 6, Bevy's loop runs 2n)
//   WGR_MOTION_BLUR_MAX_PX       cap on the exposure vector at output resolution (default 48)
//   WGR_MOTION_BLUR_NEAR         metres within which pixels stay sharp and are never sampled --
//                                the first-person weapon (default 1.2; 0 disables the exclusion)
//
// Runs at OUTPUT resolution after the upscaler and the gameplay DOF, before bloom, exposure and
// the tonemap: DLSS must see the unblurred jittered frame (a blur ahead of it would be carried
// along the motion vectors as a trail, the same reason DOF moved after it), and motion blur goes
// after DOF as in UE's and Bevy's chains. Needs the temporal path's velocity, so it runs only when
// an upscaler produced `hdr_upscaled` this frame. Reference and changes: motion_blur.wgsl.

#[repr(C)]
#[derive(Clone, Copy, bytemuck::Pod, bytemuck::Zeroable)]
struct MbParams {
    a: [f32; 4],
    b: [f32; 4],
}

fn env_f32(name: &str, default: f32) -> f32 {
    std::env::var(name).ok().and_then(|v| v.trim().parse::<f32>().ok()).filter(|v| v.is_finite()).unwrap_or(default)
}

/// The strength (shutter angle) from WGR_MOTION_BLUR, or None when off.
pub fn strength_by_env() -> Option<f32> {
    static V: std::sync::OnceLock<Option<f32>> = std::sync::OnceLock::new();
    *V.get_or_init(|| {
        let raw = std::env::var("WGR_MOTION_BLUR").ok()?;
        let t = raw.trim();
        let s = match t {
            "on" | "ON" => 0.5,
            _ => t.parse::<f32>().ok().filter(|v| v.is_finite())?,
        };
        // "1" reads as the switch, not a 360-degree shutter: the owner types WGR_X=1 for "on".
        let s = if t == "1" { 0.5 } else { s };
        if s <= 0.0 {
            return None;
        }
        let s = s.min(2.0);
        eprintln!("[wgr] MOTION-BLUR: on, shutter {s:.2} (WGR_MOTION_BLUR), samples {} per side, weapon kept sharp within {} m",
            env_f32("WGR_MOTION_BLUR_SAMPLES", 6.0), env_f32("WGR_MOTION_BLUR_NEAR", 1.2));
        Some(s)
    })
}

pub struct MotionBlur {
    pipeline: wgpu::RenderPipeline,
    layout: wgpu::BindGroupLayout,
    sampler: wgpu::Sampler,
    params: wgpu::Buffer,
    copy: Option<(wgpu::Texture, wgpu::TextureView, (u32, u32))>,
    frame: u32,
}

impl MotionBlur {
    pub fn new(device: &wgpu::Device, format: wgpu::TextureFormat) -> Self {
        let shader = device.create_shader_module(wgpu::ShaderModuleDescriptor {
            label: Some("wgr_motion_blur_shader"),
            source: wgpu::ShaderSource::Wgsl(include_str!("motion_blur.wgsl").into()),
        });
        let fs = wgpu::ShaderStages::FRAGMENT;
        let tex = |binding, sample_type| wgpu::BindGroupLayoutEntry {
            binding,
            visibility: fs,
            ty: wgpu::BindingType::Texture { sample_type, view_dimension: wgpu::TextureViewDimension::D2, multisampled: false },
            count: None,
        };
        let layout = device.create_bind_group_layout(&wgpu::BindGroupLayoutDescriptor {
            label: Some("wgr_motion_blur_layout"),
            entries: &[
                tex(0, wgpu::TextureSampleType::Float { filterable: true }),
                wgpu::BindGroupLayoutEntry {
                    binding: 1,
                    visibility: fs,
                    ty: wgpu::BindingType::Sampler(wgpu::SamplerBindingType::Filtering),
                    count: None,
                },
                tex(2, wgpu::TextureSampleType::Float { filterable: false }),
                tex(3, wgpu::TextureSampleType::Depth),
                wgpu::BindGroupLayoutEntry {
                    binding: 4,
                    visibility: fs,
                    ty: wgpu::BindingType::Buffer { ty: wgpu::BufferBindingType::Uniform, has_dynamic_offset: false, min_binding_size: None },
                    count: None,
                },
            ],
        });
        let pl = device.create_pipeline_layout(&wgpu::PipelineLayoutDescriptor {
            label: Some("wgr_motion_blur"),
            bind_group_layouts: &[Some(&layout)],
            immediate_size: 0,
        });
        let pipeline = device.create_render_pipeline(&wgpu::RenderPipelineDescriptor {
            label: Some("wgr_motion_blur"),
            layout: Some(&pl),
            vertex: wgpu::VertexState { module: &shader, entry_point: Some("vs_mb"), buffers: &[], compilation_options: Default::default() },
            primitive: wgpu::PrimitiveState::default(),
            depth_stencil: None,
            multisample: wgpu::MultisampleState::default(),
            fragment: Some(wgpu::FragmentState {
                module: &shader,
                entry_point: Some("fs_mb"),
                targets: &[Some(wgpu::ColorTargetState { format, blend: None, write_mask: wgpu::ColorWrites::ALL })],
                compilation_options: Default::default(),
            }),
            multiview_mask: None,
            cache: crate::pipeline_cache::get(device),
        });
        let sampler = device.create_sampler(&wgpu::SamplerDescriptor {
            label: Some("wgr_motion_blur_sampler"),
            address_mode_u: wgpu::AddressMode::ClampToEdge,
            address_mode_v: wgpu::AddressMode::ClampToEdge,
            mag_filter: wgpu::FilterMode::Linear,
            min_filter: wgpu::FilterMode::Linear,
            ..Default::default()
        });
        let params = device.create_buffer(&wgpu::BufferDescriptor {
            label: Some("wgr_motion_blur_params"),
            size: std::mem::size_of::<MbParams>() as u64,
            usage: wgpu::BufferUsages::UNIFORM | wgpu::BufferUsages::COPY_DST,
            mapped_at_creation: false,
        });
        Self { pipeline, layout, sampler, params, copy: None, frame: 0 }
    }

    /// The stored (reversed-Z) depth of a point `dist` metres ahead under `proj` (column-major):
    /// pixels with a larger depth are nearer than that. 2.0 (never) when the exclusion is off.
    fn near_depth(proj: &[f32; 16], dist: f32) -> f32 {
        if dist <= 0.0 {
            return 2.0;
        }
        let z = -dist;
        let cz = proj[10] * z + proj[14];
        let cw = proj[11] * z + proj[15];
        if cw.abs() < 1e-9 {
            return 2.0;
        }
        let d = cz / cw;
        // The engine's projection is reversed (near = 1); a forward one would give near = 0.
        if proj[14] > 0.0 { d } else { 1.0 - d }
    }

    /// Copy `target` aside and blur it back into `target`. `velocity` and `depth` are the render-
    /// resolution temporal inputs; `proj` the main camera's (unjittered is fine: only its depth
    /// mapping is used).
    #[allow(clippy::too_many_arguments)]
    pub fn render(
        &mut self,
        device: &wgpu::Device,
        queue: &wgpu::Queue,
        encoder: &mut wgpu::CommandEncoder,
        strength: f32,
        target_tex: &wgpu::Texture,
        target_view: &wgpu::TextureView,
        velocity: &wgpu::TextureView,
        depth: &wgpu::TextureView,
        proj: &[f32; 16],
    ) {
        let size = (target_tex.width(), target_tex.height());
        if self.copy.as_ref().map(|c| c.2) != Some(size) {
            let t = device.create_texture(&wgpu::TextureDescriptor {
                label: Some("wgr_motion_blur_copy"),
                size: wgpu::Extent3d { width: size.0, height: size.1, depth_or_array_layers: 1 },
                mip_level_count: 1,
                sample_count: 1,
                dimension: wgpu::TextureDimension::D2,
                format: target_tex.format(),
                usage: wgpu::TextureUsages::TEXTURE_BINDING | wgpu::TextureUsages::COPY_DST,
                view_formats: &[],
            });
            let v = t.create_view(&Default::default());
            self.copy = Some((t, v, size));
        }
        let (copy_tex, copy_view, _) = self.copy.as_ref().unwrap();
        encoder.copy_texture_to_texture(
            target_tex.as_image_copy(),
            copy_tex.as_image_copy(),
            wgpu::Extent3d { width: size.0, height: size.1, depth_or_array_layers: 1 },
        );
        let p = MbParams {
            a: [
                strength,
                env_f32("WGR_MOTION_BLUR_SAMPLES", 6.0).clamp(1.0, 32.0),
                (self.frame % 64) as f32,
                env_f32("WGR_MOTION_BLUR_MAX_PX", 48.0).clamp(1.0, 512.0),
            ],
            b: [Self::near_depth(proj, env_f32("WGR_MOTION_BLUR_NEAR", 1.2)), size.0 as f32, size.1 as f32, 0.0],
        };
        queue.write_buffer(&self.params, 0, bytemuck::bytes_of(&p));
        let bind = device.create_bind_group(&wgpu::BindGroupDescriptor {
            label: Some("wgr_motion_blur_bind"),
            layout: &self.layout,
            entries: &[
                wgpu::BindGroupEntry { binding: 0, resource: wgpu::BindingResource::TextureView(copy_view) },
                wgpu::BindGroupEntry { binding: 1, resource: wgpu::BindingResource::Sampler(&self.sampler) },
                wgpu::BindGroupEntry { binding: 2, resource: wgpu::BindingResource::TextureView(velocity) },
                wgpu::BindGroupEntry { binding: 3, resource: wgpu::BindingResource::TextureView(depth) },
                wgpu::BindGroupEntry { binding: 4, resource: self.params.as_entire_binding() },
            ],
        });
        let mut pass = encoder.begin_render_pass(&wgpu::RenderPassDescriptor {
            label: Some("wgr_motion_blur"),
            color_attachments: &[Some(wgpu::RenderPassColorAttachment {
                view: target_view,
                depth_slice: None,
                resolve_target: None,
                ops: wgpu::Operations { load: wgpu::LoadOp::Load, store: wgpu::StoreOp::Store },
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
        self.frame = self.frame.wrapping_add(1);
    }
}

#[cfg(test)]
mod tests {
    #[test]
    fn motion_blur_shader_validates() {
        let module = naga::front::wgsl::parse_str(include_str!("motion_blur.wgsl")).expect("motion_blur.wgsl parses");
        let mut v = naga::valid::Validator::new(naga::valid::ValidationFlags::all(), naga::valid::Capabilities::all());
        v.validate(&module).expect("motion_blur.wgsl validates");
    }

    #[test]
    fn near_depth_is_reversed_and_monotone() {
        // Infinite reversed-Z, near 0.1: d = near / dist.
        let n = 0.1f32;
        let mut p = [0.0f32; 16];
        p[0] = 1.0;
        p[5] = 1.0;
        p[10] = 0.0;
        p[11] = -1.0;
        p[14] = n;
        let d1 = super::MotionBlur::near_depth(&p, 1.0);
        let d2 = super::MotionBlur::near_depth(&p, 2.0);
        assert!((d1 - 0.1).abs() < 1e-6, "{d1}");
        assert!(d1 > d2);
        assert_eq!(super::MotionBlur::near_depth(&p, 0.0), 2.0);
    }
}
