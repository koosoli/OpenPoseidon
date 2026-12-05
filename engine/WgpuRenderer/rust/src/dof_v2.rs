// DOF-GAMEPLAY — the depth-of-field chain for playing. See dof_v2.wgsl for what each pass does
// and why; this file is plumbing: five pipelines, four small targets, one focus buffer.
//
// Cost model (what keeps it inside a gameplay budget): every pass except the composite runs at
// HALF resolution or smaller, the gather is skipped wholesale on tiles with nothing blurred
// within reach, and the focus is a single-thread compute with nine taps. The composite is one
// full-resolution read of colour + depth + one tile texel when nothing is blurred.

use bytemuck::{Pod, Zeroable};
use wgpu::util::DeviceExt;

use crate::dof::DofSettings;

/// Mirrors `Params` in dof_v2.wgsl.
#[repr(C)]
#[derive(Copy, Clone, Pod, Zeroable)]
struct Params {
    a: [f32; 4],
    coc: [f32; 4],
    b: [f32; 4],
    f: [f32; 4],
    g: [f32; 4],
}

const TILE_TARGET_PX: u32 = 32; // a tile is 16 half-res = 32 target pixels
const HALF_FORMAT: wgpu::TextureFormat = wgpu::TextureFormat::Rgba16Float;

struct Targets {
    size: (u32, u32),
    half: wgpu::TextureView,
    far: wgpu::TextureView,
    near: wgpu::TextureView,
    tiles_storage: wgpu::TextureView,
    tiles: wgpu::TextureView,
    tile_count: (u32, u32),
}

pub struct DofV2 {
    focus_pipe: wgpu::ComputePipeline,
    prefilter_pipe: wgpu::RenderPipeline,
    tiles_pipe: wgpu::ComputePipeline,
    gather_pipe: wgpu::RenderPipeline,
    composite_pipe: wgpu::RenderPipeline,
    focus_layout: wgpu::BindGroupLayout,
    prefilter_layout: wgpu::BindGroupLayout,
    tiles_layout: wgpu::BindGroupLayout,
    gather_layout: wgpu::BindGroupLayout,
    composite_layout: wgpu::BindGroupLayout,
    sampler: wgpu::Sampler,
    params: wgpu::Buffer,
    focus: wgpu::Buffer,
    targets: Option<Targets>,
    last_run: Option<std::time::Instant>,
    // The focus state only advances while autofocus runs; coming back to it (third person ->
    // first person) must start from what is under the crosshair now, not from minutes ago.
    last_autofocus: bool,
}

fn tex_entry(binding: u32, vis: wgpu::ShaderStages, depth: bool) -> wgpu::BindGroupLayoutEntry {
    wgpu::BindGroupLayoutEntry {
        binding,
        visibility: vis,
        ty: wgpu::BindingType::Texture {
            sample_type: if depth {
                wgpu::TextureSampleType::Depth
            } else {
                wgpu::TextureSampleType::Float { filterable: true }
            },
            view_dimension: wgpu::TextureViewDimension::D2,
            multisampled: false,
        },
        count: None,
    }
}

fn uniform_entry(binding: u32, vis: wgpu::ShaderStages) -> wgpu::BindGroupLayoutEntry {
    wgpu::BindGroupLayoutEntry {
        binding,
        visibility: vis,
        ty: wgpu::BindingType::Buffer {
            ty: wgpu::BufferBindingType::Uniform,
            has_dynamic_offset: false,
            min_binding_size: None,
        },
        count: None,
    }
}

fn storage_entry(binding: u32, vis: wgpu::ShaderStages, read_only: bool) -> wgpu::BindGroupLayoutEntry {
    wgpu::BindGroupLayoutEntry {
        binding,
        visibility: vis,
        ty: wgpu::BindingType::Buffer {
            ty: wgpu::BufferBindingType::Storage { read_only },
            has_dynamic_offset: false,
            min_binding_size: None,
        },
        count: None,
    }
}

fn tv(binding: u32, v: &wgpu::TextureView) -> wgpu::BindGroupEntry<'_> {
    wgpu::BindGroupEntry {
        binding,
        resource: wgpu::BindingResource::TextureView(v),
    }
}

fn sampler_entry(binding: u32) -> wgpu::BindGroupLayoutEntry {
    wgpu::BindGroupLayoutEntry {
        binding,
        visibility: wgpu::ShaderStages::FRAGMENT,
        ty: wgpu::BindingType::Sampler(wgpu::SamplerBindingType::Filtering),
        count: None,
    }
}

impl DofV2 {
    pub fn new(device: &wgpu::Device, format: wgpu::TextureFormat) -> Self {
        let shader = device.create_shader_module(wgpu::ShaderModuleDescriptor {
            label: Some("wgr_dof_v2_shader"),
            source: wgpu::ShaderSource::Wgsl(include_str!("dof_v2.wgsl").into()),
        });
        let cs = wgpu::ShaderStages::COMPUTE;
        let fs = wgpu::ShaderStages::FRAGMENT;
        let mk_layout = |label: &str, entries: &[wgpu::BindGroupLayoutEntry]| {
            device.create_bind_group_layout(&wgpu::BindGroupLayoutDescriptor {
                label: Some(label),
                entries,
            })
        };
        let focus_layout = mk_layout(
            "wgr_dof_v2_focus_layout",
            &[uniform_entry(0, cs), tex_entry(1, cs, true), storage_entry(2, cs, false)],
        );
        let prefilter_layout = mk_layout(
            "wgr_dof_v2_prefilter_layout",
            &[
                uniform_entry(0, fs),
                tex_entry(1, fs, true),
                storage_entry(3, fs, true),
                tex_entry(4, fs, false),
                sampler_entry(5),
            ],
        );
        let tiles_layout = mk_layout(
            "wgr_dof_v2_tiles_layout",
            &[
                tex_entry(6, cs, false),
                wgpu::BindGroupLayoutEntry {
                    binding: 7,
                    visibility: cs,
                    ty: wgpu::BindingType::StorageTexture {
                        access: wgpu::StorageTextureAccess::WriteOnly,
                        format: HALF_FORMAT,
                        view_dimension: wgpu::TextureViewDimension::D2,
                    },
                    count: None,
                },
            ],
        );
        let gather_layout = mk_layout(
            "wgr_dof_v2_gather_layout",
            &[uniform_entry(0, fs), sampler_entry(5), tex_entry(6, fs, false), tex_entry(8, fs, false)],
        );
        let composite_layout = mk_layout(
            "wgr_dof_v2_composite_layout",
            &[
                uniform_entry(0, fs),
                tex_entry(1, fs, true),
                storage_entry(3, fs, true),
                tex_entry(4, fs, false),
                sampler_entry(5),
                tex_entry(8, fs, false),
                tex_entry(9, fs, false),
                tex_entry(10, fs, false),
            ],
        );
        let pl = |label: &str, l: &wgpu::BindGroupLayout| {
            device.create_pipeline_layout(&wgpu::PipelineLayoutDescriptor {
                label: Some(label),
                bind_group_layouts: &[Some(l)],
                immediate_size: 0,
            })
        };
        let compute = |label: &str, l: &wgpu::BindGroupLayout, entry: &str| {
            device.create_compute_pipeline(&wgpu::ComputePipelineDescriptor {
                label: Some(label),
                layout: Some(&pl(label, l)),
                module: &shader,
                entry_point: Some(entry),
                compilation_options: Default::default(),
                cache: crate::pipeline_cache::get(device),
            })
        };
        let render = |label: &str, l: &wgpu::BindGroupLayout, entry: &str, formats: &[wgpu::TextureFormat]| {
            let targets: Vec<Option<wgpu::ColorTargetState>> = formats
                .iter()
                .map(|f| {
                    Some(wgpu::ColorTargetState {
                        format: *f,
                        blend: None,
                        write_mask: wgpu::ColorWrites::ALL,
                    })
                })
                .collect();
            device.create_render_pipeline(&wgpu::RenderPipelineDescriptor {
                label: Some(label),
                layout: Some(&pl(label, l)),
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
                    entry_point: Some(entry),
                    targets: &targets,
                    compilation_options: Default::default(),
                }),
                multiview_mask: None,
                cache: crate::pipeline_cache::get(device),
            })
        };
        let focus_pipe = compute("wgr_dof_v2_focus", &focus_layout, "cs_focus");
        let tiles_pipe = compute("wgr_dof_v2_tiles", &tiles_layout, "cs_tiles");
        let prefilter_pipe = render("wgr_dof_v2_prefilter", &prefilter_layout, "fs_prefilter", &[HALF_FORMAT]);
        let gather_pipe = render("wgr_dof_v2_gather", &gather_layout, "fs_gather", &[HALF_FORMAT, HALF_FORMAT]);
        let composite_pipe = render("wgr_dof_v2_composite", &composite_layout, "fs_composite", &[format]);

        let sampler = device.create_sampler(&wgpu::SamplerDescriptor {
            label: Some("wgr_dof_v2_sampler"),
            address_mode_u: wgpu::AddressMode::ClampToEdge,
            address_mode_v: wgpu::AddressMode::ClampToEdge,
            address_mode_w: wgpu::AddressMode::ClampToEdge,
            mag_filter: wgpu::FilterMode::Linear,
            min_filter: wgpu::FilterMode::Linear,
            ..Default::default()
        });
        let params = device.create_buffer_init(&wgpu::util::BufferInitDescriptor {
            label: Some("wgr_dof_v2_params"),
            contents: bytemuck::bytes_of(&Params::zeroed()),
            usage: wgpu::BufferUsages::UNIFORM | wgpu::BufferUsages::COPY_DST,
        });
        // valid = 0: the first run snaps to whatever it sees.
        let focus = device.create_buffer_init(&wgpu::util::BufferInitDescriptor {
            label: Some("wgr_dof_v2_focus_state"),
            contents: bytemuck::cast_slice(&[0.01f32, 0.01, 0.0, 0.0]),
            usage: wgpu::BufferUsages::STORAGE | wgpu::BufferUsages::COPY_DST,
        });
        Self {
            focus_pipe,
            prefilter_pipe,
            tiles_pipe,
            gather_pipe,
            composite_pipe,
            focus_layout,
            prefilter_layout,
            tiles_layout,
            gather_layout,
            composite_layout,
            sampler,
            params,
            focus,
            targets: None,
            last_run: None,
            last_autofocus: false,
        }
    }

    fn ensure_targets(&mut self, device: &wgpu::Device, w: u32, h: u32) {
        if self.targets.as_ref().is_some_and(|t| t.size == (w, h)) {
            return;
        }
        let hw = w.div_ceil(2).max(1);
        let hh = h.div_ceil(2).max(1);
        let mk = |label: &str, tw: u32, th: u32, usage: wgpu::TextureUsages| {
            device
                .create_texture(&wgpu::TextureDescriptor {
                    label: Some(label),
                    size: wgpu::Extent3d {
                        width: tw,
                        height: th,
                        depth_or_array_layers: 1,
                    },
                    mip_level_count: 1,
                    sample_count: 1,
                    dimension: wgpu::TextureDimension::D2,
                    format: HALF_FORMAT,
                    usage,
                    view_formats: &[],
                })
        };
        let rt = wgpu::TextureUsages::RENDER_ATTACHMENT | wgpu::TextureUsages::TEXTURE_BINDING;
        let half = mk("wgr_dof_v2_half", hw, hh, rt);
        let far = mk("wgr_dof_v2_far", hw, hh, rt);
        let near = mk("wgr_dof_v2_near", hw, hh, rt);
        let tc = (w.div_ceil(TILE_TARGET_PX).max(1), h.div_ceil(TILE_TARGET_PX).max(1));
        let tiles = mk(
            "wgr_dof_v2_tiles",
            tc.0,
            tc.1,
            wgpu::TextureUsages::STORAGE_BINDING | wgpu::TextureUsages::TEXTURE_BINDING,
        );
        let v = |t: &wgpu::Texture| t.create_view(&wgpu::TextureViewDescriptor::default());
        self.targets = Some(Targets {
            size: (w, h),
            half: v(&half),
            far: v(&far),
            near: v(&near),
            tiles_storage: v(&tiles),
            tiles: v(&tiles),
            tile_count: tc,
        });
    }

    /// Records the whole chain. `source` is the HDR colour at `size` (render resolution before
    /// the upscaler, output resolution after it); `depth` is the single-sample render-resolution
    /// depth, read by uv so the two resolutions need not match.
    #[allow(clippy::too_many_arguments)]
    pub fn render(
        &mut self,
        device: &wgpu::Device,
        queue: &wgpu::Queue,
        encoder: &mut wgpu::CommandEncoder,
        settings: &DofSettings,
        source: &wgpu::TextureView,
        size: (u32, u32),
        depth: &wgpu::TextureView,
        destination: &wgpu::TextureView,
    ) {
        let (w, h) = (size.0.max(1), size.1.max(1));
        self.ensure_targets(device, w, h);
        let now = std::time::Instant::now();
        let dt = self
            .last_run
            .map(|t| now.duration_since(t).as_secs_f32())
            .unwrap_or(0.0)
            .clamp(0.0, 0.1);
        // A gap of more than a quarter second (pass was off, a menu, a load) snaps the focus
        // instead of pulling it from wherever it was left.
        let gap = self.last_run.is_none_or(|t| now.duration_since(t).as_secs_f32() > 0.25)
            || (settings.autofocus && !self.last_autofocus);
        self.last_run = Some(now);
        self.last_autofocus = settings.autofocus;
        let s = (h as f32) / 1080.0;
        let blend = |rate: f32| 1.0 - (-rate.max(0.0) * dt).exp();
        let p = Params {
            a: [settings.focus_distance.max(0.05), settings.near_plane.max(1e-3), w as f32, settings.debug_view],
            coc: [
                settings.near_k.max(0.0) * s,
                settings.far_k.max(0.0) * s,
                (settings.near_max.max(0.0) * s).min(32.0),
                (settings.far_max.max(0.0) * s).min(32.0),
            ],
            b: [
                settings.sharp_diopters.max(0.0),
                if settings.autofocus { 1.0 } else { 0.0 },
                settings.min_focus.max(0.0),
                settings.sample_count.clamp(4.0, 48.0),
            ],
            f: [settings.focus_uv[0], settings.focus_uv[1], blend(settings.rate_in), blend(settings.rate_out)],
            g: [if settings.snap || gap { 1.0 } else { 0.0 }, h as f32, 0.0, 0.0],
        };
        queue.write_buffer(&self.params, 0, bytemuck::bytes_of(&p));
        let t = self.targets.as_ref().expect("targets");

        let bind = |layout: &wgpu::BindGroupLayout, label: &str, entries: &[wgpu::BindGroupEntry]| {
            device.create_bind_group(&wgpu::BindGroupDescriptor {
                label: Some(label),
                layout,
                entries,
            })
        };
        let params_e = || wgpu::BindGroupEntry {
            binding: 0,
            resource: self.params.as_entire_binding(),
        };
        let samp_e = || wgpu::BindGroupEntry {
            binding: 5,
            resource: wgpu::BindingResource::Sampler(&self.sampler),
        };

        encoder.push_debug_group("wgr_dof_v2");
        if settings.autofocus {
            let bg = bind(
                &self.focus_layout,
                "wgr_dof_v2_focus_bind",
                &[
                    params_e(),
                    tv(1, depth),
                    wgpu::BindGroupEntry {
                        binding: 2,
                        resource: self.focus.as_entire_binding(),
                    },
                ],
            );
            let mut pass = encoder.begin_compute_pass(&wgpu::ComputePassDescriptor {
                label: Some("wgr_dof_v2_focus"),
                timestamp_writes: None,
            });
            pass.set_pipeline(&self.focus_pipe);
            pass.set_bind_group(0, &bg, &[]);
            pass.dispatch_workgroups(1, 1, 1);
        }
        let focus_ro = || wgpu::BindGroupEntry {
            binding: 3,
            resource: self.focus.as_entire_binding(),
        };
        let fullscreen = |encoder: &mut wgpu::CommandEncoder,
                          label: &str,
                          pipe: &wgpu::RenderPipeline,
                          bg: &wgpu::BindGroup,
                          targets: &[&wgpu::TextureView]| {
            let atts: Vec<Option<wgpu::RenderPassColorAttachment>> = targets
                .iter()
                .map(|v| {
                    Some(wgpu::RenderPassColorAttachment {
                        view: v,
                        depth_slice: None,
                        resolve_target: None,
                        ops: wgpu::Operations {
                            load: wgpu::LoadOp::Clear(wgpu::Color::TRANSPARENT),
                            store: wgpu::StoreOp::Store,
                        },
                    })
                })
                .collect();
            let mut pass = encoder.begin_render_pass(&wgpu::RenderPassDescriptor {
                label: Some(label),
                color_attachments: &atts,
                depth_stencil_attachment: None,
                timestamp_writes: None,
                occlusion_query_set: None,
                multiview_mask: None,
            });
            pass.set_pipeline(pipe);
            pass.set_bind_group(0, bg, &[]);
            pass.draw(0..3, 0..1);
        };

        let bg = bind(
            &self.prefilter_layout,
            "wgr_dof_v2_prefilter_bind",
            &[params_e(), tv(1, depth), focus_ro(), tv(4, source), samp_e()],
        );
        fullscreen(encoder, "wgr_dof_v2_prefilter", &self.prefilter_pipe, &bg, &[&t.half]);

        let bg = bind(
            &self.tiles_layout,
            "wgr_dof_v2_tiles_bind",
            &[tv(6, &t.half), tv(7, &t.tiles_storage)],
        );
        {
            let mut pass = encoder.begin_compute_pass(&wgpu::ComputePassDescriptor {
                label: Some("wgr_dof_v2_tiles"),
                timestamp_writes: None,
            });
            pass.set_pipeline(&self.tiles_pipe);
            pass.set_bind_group(0, &bg, &[]);
            pass.dispatch_workgroups(t.tile_count.0, t.tile_count.1, 1);
        }

        let bg = bind(
            &self.gather_layout,
            "wgr_dof_v2_gather_bind",
            &[params_e(), samp_e(), tv(6, &t.half), tv(8, &t.tiles)],
        );
        fullscreen(encoder, "wgr_dof_v2_gather", &self.gather_pipe, &bg, &[&t.far, &t.near]);

        let bg = bind(
            &self.composite_layout,
            "wgr_dof_v2_composite_bind",
            &[
                params_e(),
                tv(1, depth),
                focus_ro(),
                tv(4, source),
                samp_e(),
                tv(8, &t.tiles),
                tv(9, &t.far),
                tv(10, &t.near),
            ],
        );
        fullscreen(encoder, "wgr_dof_v2_composite", &self.composite_pipe, &bg, &[destination]);
        encoder.pop_debug_group();
    }
}

#[cfg(test)]
mod tests {
    #[test]
    fn dof_v2_wgsl_validates() {
        let src = include_str!("dof_v2.wgsl");
        let module = naga::front::wgsl::parse_str(src).expect("dof_v2.wgsl parses");
        let mut v = naga::valid::Validator::new(naga::valid::ValidationFlags::all(), naga::valid::Capabilities::all());
        v.validate(&module).expect("dof_v2.wgsl validates");
    }
}
