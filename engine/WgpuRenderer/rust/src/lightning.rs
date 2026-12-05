// LIGHTNING-002: the renderer's half of the storm (the engine side is
// engine/Poseidon/World/Weather/Lightning*.cpp, which owns every decision about WHEN and WHERE).
//
// Per frame the engine sends one packet (wgr_set_lightning): two lights and the visible channel.
// This module turns it into three things, each behind its own lever:
//   * the channel, drawn into the HDR scene (lightning.wgsl)            WGR_LIGHTNING_BOLT=0
//   * a light INSIDE the cloud deck (two Sky UBO lanes, sky.wgsl)       WGR_LIGHTNING_CLOUD=0
//   * a flash light on the ground and objects (one extra scene light)    WGR_LIGHTNING_GROUND=0
// and it holds the auto-exposure while a flash is alive (the eye does not adapt to a 0.3 s flash, and
// an iris that closed on it would darken the frame for a second after every stroke):
//                                                                          WGR_LIGHTNING_EXPOSURE_HOLD=0
// The packet is drawn once and forgotten; the exposure hold lingers HOLD_LINGER after the last one.
// Look knobs: WGR_LIGHTNING_CORE / _GLOW (channel radiance), WGR_LIGHTNING_CLOUD_GAIN,
// WGR_LIGHTNING_GROUND_GAIN.

use wgpu::util::DeviceExt;

pub const HEADER_FLOATS: usize = 12;
pub const SEGMENT_FLOATS: usize = 8;
pub const MAX_SEGMENTS: usize = 4096;
const HOLD_LINGER: f32 = 0.6;

fn env_f32(name: &str) -> Option<f32> {
    std::env::var(name).ok().and_then(|v| v.trim().parse::<f32>().ok())
}
fn lever(name: &str) -> bool {
    std::env::var(name).map(|v| v.trim() != "0").unwrap_or(true)
}
fn cached(cell: &'static std::sync::OnceLock<f32>, name: &str, def: f32) -> f32 {
    *cell.get_or_init(|| env_f32(name).unwrap_or(def))
}
fn cached_on(cell: &'static std::sync::OnceLock<bool>, name: &str) -> bool {
    *cell.get_or_init(|| lever(name))
}

fn bolt_on() -> bool {
    static V: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    cached_on(&V, "WGR_LIGHTNING_BOLT")
}
fn cloud_on() -> bool {
    static V: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    cached_on(&V, "WGR_LIGHTNING_CLOUD")
}
fn ground_on() -> bool {
    static V: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    cached_on(&V, "WGR_LIGHTNING_GROUND")
}
fn hold_on() -> bool {
    static V: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    cached_on(&V, "WGR_LIGHTNING_EXPOSURE_HOLD")
}
/// Channel core radiance at brightness 1 (linear HDR; ~1 is sunlit white before exposure).
fn core_gain() -> f32 {
    static V: std::sync::OnceLock<f32> = std::sync::OnceLock::new();
    cached(&V, "WGR_LIGHTNING_CORE", 60.0)
}
fn glow_gain() -> f32 {
    static V: std::sync::OnceLock<f32> = std::sync::OnceLock::new();
    cached(&V, "WGR_LIGHTNING_GLOW", 3.0)
}
/// The cloud light's strength, on the scale of the sun's light on the deck.
pub fn cloud_gain() -> f32 {
    static V: std::sync::OnceLock<f32> = std::sync::OnceLock::new();
    cached(&V, "WGR_LIGHTNING_CLOUD_GAIN", 1.5)
}
/// The ground light's irradiance inside its core, on the scale of the sun's diffuse (~1).
fn ground_gain() -> f32 {
    static V: std::sync::OnceLock<f32> = std::sync::OnceLock::new();
    cached(&V, "WGR_LIGHTNING_GROUND_GAIN", 1.5)
}

#[repr(C)]
#[derive(Clone, Copy, bytemuck::Pod, bytemuck::Zeroable)]
struct Uniforms {
    vp: [[f32; 4]; 4],
    ivp: [[f32; 4]; 4],
    view: [f32; 4],
    look: [f32; 4],
}

pub struct Lightning {
    pipeline: wgpu::RenderPipeline,
    layout: wgpu::BindGroupLayout,
    ubo: wgpu::Buffer,
    vbuf: Option<(wgpu::Buffer, usize)>,
    bind: Option<(wgpu::TextureView, wgpu::BindGroup)>,
    header: [f32; HEADER_FLOATS],
    segs: Vec<f32>,
    fresh: bool,
    pending: Option<Vec<f32>>,
    last_hold: Option<std::time::Instant>,
}

impl Lightning {
    pub fn new(device: &wgpu::Device, color_format: wgpu::TextureFormat, sample_count: u32) -> Self {
        let shader = device.create_shader_module(wgpu::ShaderModuleDescriptor {
            label: Some("wgr_lightning_shader"),
            source: wgpu::ShaderSource::Wgsl(include_str!("lightning.wgsl").into()),
        });
        let layout = device.create_bind_group_layout(&wgpu::BindGroupLayoutDescriptor {
            label: Some("wgr_lightning_layout"),
            entries: &[
                wgpu::BindGroupLayoutEntry {
                    binding: 0,
                    visibility: wgpu::ShaderStages::VERTEX_FRAGMENT,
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
            label: Some("wgr_lightning_pipeline_layout"),
            bind_group_layouts: &[Some(&layout)],
            immediate_size: 0,
        });
        let attrs = [
            wgpu::VertexAttribute { format: wgpu::VertexFormat::Float32x4, offset: 0, shader_location: 0 },
            wgpu::VertexAttribute { format: wgpu::VertexFormat::Float32x4, offset: 16, shader_location: 1 },
        ];
        let pipeline = device.create_render_pipeline(&wgpu::RenderPipelineDescriptor {
            label: Some("wgr_lightning_pipeline"),
            layout: Some(&pl),
            vertex: wgpu::VertexState {
                module: &shader,
                entry_point: Some("vs_main"),
                compilation_options: Default::default(),
                buffers: &[Some(wgpu::VertexBufferLayout {
                    array_stride: 32,
                    step_mode: wgpu::VertexStepMode::Instance,
                    attributes: &attrs,
                })],
            },
            primitive: wgpu::PrimitiveState {
                topology: wgpu::PrimitiveTopology::TriangleList,
                cull_mode: None,
                ..Default::default()
            },
            depth_stencil: None,
            multisample: wgpu::MultisampleState { count: sample_count.max(1), ..Default::default() },
            fragment: Some(wgpu::FragmentState {
                module: &shader,
                entry_point: Some("fs_main"),
                compilation_options: Default::default(),
                targets: &[Some(wgpu::ColorTargetState {
                    format: color_format,
                    blend: Some(wgpu::BlendState {
                        color: wgpu::BlendComponent {
                            src_factor: wgpu::BlendFactor::One,
                            dst_factor: wgpu::BlendFactor::One,
                            operation: wgpu::BlendOperation::Add,
                        },
                        alpha: wgpu::BlendComponent {
                            src_factor: wgpu::BlendFactor::Zero,
                            dst_factor: wgpu::BlendFactor::One,
                            operation: wgpu::BlendOperation::Add,
                        },
                    }),
                    write_mask: wgpu::ColorWrites::ALL,
                })],
            }),
            multiview_mask: None,
            cache: crate::pipeline_cache::get(device),
        });
        let ubo = device.create_buffer_init(&wgpu::util::BufferInitDescriptor {
            label: Some("wgr_lightning_ubo"),
            contents: bytemuck::bytes_of(&<Uniforms as bytemuck::Zeroable>::zeroed()),
            usage: wgpu::BufferUsages::UNIFORM | wgpu::BufferUsages::COPY_DST,
        });
        Lightning {
            pipeline,
            layout,
            ubo,
            vbuf: None,
            bind: None,
            header: [0.0; HEADER_FLOATS],
            segs: Vec::new(),
            fresh: false,
            pending: None,
            last_hold: None,
        }
    }

    /// wgr_set_lightning: this frame's packet (see the header). Takes effect at the next
    /// `begin_frame`, i.e. for the frame about to be rendered.
    pub fn set(&mut self, data: &[f32]) {
        if data.len() < HEADER_FLOATS {
            return;
        }
        if data[9] > 0.5 {
            self.last_hold = Some(std::time::Instant::now());
        }
        self.pending = Some(data.to_vec());
    }

    /// Frame start: the packet sent for this frame becomes the state every pass reads; with none,
    /// nothing is drawn and no light is shed (a packet is drawn once, then forgotten).
    pub fn begin_frame(&mut self) {
        match self.pending.take() {
            Some(data) => {
                self.header.copy_from_slice(&data[..HEADER_FLOATS]);
                let n = ((data.len() - HEADER_FLOATS) / SEGMENT_FLOATS).min(MAX_SEGMENTS);
                self.segs.clear();
                self.segs.extend_from_slice(&data[HEADER_FLOATS..HEADER_FLOATS + n * SEGMENT_FLOATS]);
                self.fresh = true;
            }
            None => {
                self.fresh = false;
                self.segs.clear();
            }
        }
    }

    /// The exposure must not adapt this frame (a flash is alive or has just ended).
    pub fn hold_exposure(&self) -> bool {
        hold_on() && self.last_hold.is_some_and(|t| t.elapsed().as_secs_f32() < HOLD_LINGER)
    }

    /// The light inside the cloud deck, as the Sky UBO's two flash lanes:
    /// flash0 = (world x, y, z, power x gain), flash1 = (spread m, on, 0, 0).
    pub fn sky_lanes(&self) -> [[f32; 4]; 2] {
        let h = &self.header;
        if !self.fresh || !cloud_on() || h[3] <= 1e-4 {
            return [[0.0; 4]; 2];
        }
        [[h[0], h[1], h[2], h[3] * cloud_gain()], [h[8].max(50.0), 1.0, 0.0, 0.0]]
    }

    /// The flash light on the ground as a renderer point light (empty when off).
    pub fn scene_lights(&self) -> Vec<crate::ffi::WgrLight> {
        let h = &self.header;
        if !self.fresh || !ground_on() || h[7] <= 1e-4 {
            return Vec::new();
        }
        // the lamps' colours are gamma-encoded (lighting.wgsl decodes them)
        let encode = |x: f32| if x <= 0.0031308 { x * 12.92 } else { 1.055 * x.powf(1.0 / 2.4) - 0.055 };
        let k = h[7] * ground_gain();
        let lin = [0.86 * k, 0.9 * k, 1.0 * k];
        let core = h[11].max(50.0);
        vec![crate::ffi::WgrLight {
            pos: [h[4], h[5], h[6], core],
            diffuse: [encode(lin[0]), encode(lin[1]), encode(lin[2]), 0.0],
            // a little of it as the fill a flash gives every face (the sky lit up all round)
            ambient: [encode(lin[0] * 0.25), encode(lin[1] * 0.25), encode(lin[2] * 0.25), 0.0],
            // a point light reaching 12 cores out (lighting.wgsl LGT-014): ~14 km for a CG
            dir: [12.0, 0.0, 0.0, 0.0],
        }]
    }

    /// Anything to draw this frame?
    pub fn wants_draw(&self) -> bool {
        self.fresh && bolt_on() && !self.segs.is_empty()
    }

    /// Draw the channel into `target` (the HDR scene, MSAA as the renderer's). `depth` is the
    /// resolved single-sample scene depth; `ivp` the sky's camera-relative inverse view-projection
    /// (forward z); `cam` the absolute camera.
    #[allow(clippy::too_many_arguments)]
    pub fn draw(
        &mut self,
        device: &wgpu::Device,
        queue: &wgpu::Queue,
        encoder: &mut wgpu::CommandEncoder,
        target: &wgpu::TextureView,
        depth: &wgpu::TextureView,
        target_size: (u32, u32),
        ivp: [[f32; 4]; 4],
        cam: [f32; 3],
    ) {
        if !self.wants_draw() || target_size.0 == 0 || target_size.1 == 0 {
            return;
        }
        let inv = glam::DMat4::from_cols_array_2d(&ivp.map(|c| c.map(f64::from)));
        let vp = inv.inverse();
        if !vp.is_finite() {
            return;
        }
        // the focal length in pixels, from two unprojected directions (centre, top edge)
        let unproject = |x: f64, y: f64| {
            let v = inv * glam::DVec4::new(x, y, 0.5, 1.0);
            (v.truncate() / v.w).normalize_or_zero()
        };
        let c = unproject(0.0, 0.0);
        let t = unproject(0.0, 1.0);
        let tan_half = c.cross(t).length() / c.dot(t).max(1e-6);
        let focal = (target_size.1 as f64 * 0.5 / tan_half.max(1e-4)) as f32;
        // rebase the segments on the camera (absolute world coordinates lose millimetres at 12 km in
        // f32 on the GPU; on the CPU we subtract first)
        let n = self.segs.len() / SEGMENT_FLOATS;
        let mut inst: Vec<f32> = Vec::with_capacity(n * SEGMENT_FLOATS);
        for s in self.segs.chunks_exact(SEGMENT_FLOATS) {
            inst.extend_from_slice(&[s[0] - cam[0], s[1] - cam[1], s[2] - cam[2], s[3]]);
            inst.extend_from_slice(&[s[4] - cam[0], s[5] - cam[1], s[6] - cam[2], s[7]]);
        }
        let bytes = bytemuck::cast_slice::<f32, u8>(&inst);
        if self.vbuf.as_ref().is_none_or(|(_, cap)| *cap < bytes.len()) {
            let cap = bytes.len().next_power_of_two().max(4096);
            let buf = device.create_buffer(&wgpu::BufferDescriptor {
                label: Some("wgr_lightning_segments"),
                size: cap as u64,
                usage: wgpu::BufferUsages::VERTEX | wgpu::BufferUsages::COPY_DST,
                mapped_at_creation: false,
            });
            self.vbuf = Some((buf, cap));
        }
        let Some((vbuf, _)) = self.vbuf.as_ref() else { return };
        queue.write_buffer(vbuf, 0, bytes);
        let rain = self.header[10].clamp(0.0, 1.0);
        // visibility through the rain: ~30 km dry air under a deck, ~4 km in a downpour
        let vis = 30000.0 * (1.0 - rain) + 4000.0 * rain;
        let u = Uniforms {
            vp: vp.as_mat4().to_cols_array_2d(),
            ivp,
            view: [target_size.0 as f32, target_size.1 as f32, focal, rain],
            look: [core_gain(), glow_gain(), 0.75, vis],
        };
        queue.write_buffer(&self.ubo, 0, bytemuck::bytes_of(&u));
        if self.bind.as_ref().is_none_or(|(v, _)| v != depth) {
            let bg = device.create_bind_group(&wgpu::BindGroupDescriptor {
                label: Some("wgr_lightning_bind"),
                layout: &self.layout,
                entries: &[
                    wgpu::BindGroupEntry { binding: 0, resource: self.ubo.as_entire_binding() },
                    wgpu::BindGroupEntry { binding: 1, resource: wgpu::BindingResource::TextureView(depth) },
                ],
            });
            self.bind = Some((depth.clone(), bg));
        }
        let Some((_, bind)) = self.bind.as_ref() else { return };
        encoder.push_debug_group("wgr_lightning");
        {
            let mut pass = encoder.begin_render_pass(&wgpu::RenderPassDescriptor {
                label: Some("wgr_lightning"),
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
            pass.set_pipeline(&self.pipeline);
            pass.set_bind_group(0, bind, &[]);
            pass.set_vertex_buffer(0, vbuf.slice(..bytes.len() as u64));
            pass.draw(0..6, 0..n as u32);
        }
        encoder.pop_debug_group();
    }

}

#[cfg(test)]
mod tests {
    #[test]
    fn lightning_wgsl_validates() {
        let src = include_str!("lightning.wgsl");
        let module = naga::front::wgsl::parse_str(src).expect("lightning.wgsl parses");
        let mut v = naga::valid::Validator::new(naga::valid::ValidationFlags::all(), naga::valid::Capabilities::all());
        v.validate(&module).expect("lightning.wgsl validates");
    }
}
