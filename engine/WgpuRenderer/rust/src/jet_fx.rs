//! JET-FX (WGR_JET_FX): the afterburner flame with its shock diamonds, the condensation cloud near
//! the speed of sound, the wing and tip-vortex vapour in a hard pull, and the contrail, on any
//! fast airplane.
//!
//! Ported from SmartImposter (MIT) `shaders/aircraft.glsl` and `src/flight.rs` (the three
//! thresholds); see THIRD_PARTY_NOTICES.md 1.11. The engine side
//! (engine/Poseidon/World/Effects/JetFx.cpp) works out Mach, g, throttle and the trail from the
//! airplane's own state and hands the renderer one record per jet every frame through
//! `wgr_set_jet_fx`. The renderer draws ONE full-screen pass (jet_fx.wgsl) over the HDR scene,
//! premultiplied, stopped at the scene depth, and only while a jet with something to show is in
//! range: idle cost is zero (no pass is recorded).
//!
//! Switches (triRenderTune): WGR_JET_FX (master), WGR_JET_FX_FLAME, WGR_JET_FX_CONE,
//! WGR_JET_FX_WING (wing sheet and tip vortices), WGR_JET_FX_TRAIL, WGR_JET_FX_LIGHT (vapour gain),
//! WGR_JET_FX_FLAME_GAIN.

use bytemuck::{Pod, Zeroable};

pub const MAX_JETS: usize = 4;
/// trail points kept per jet
pub const TRAIL_N: usize = 32;
/// floats per jet record: eight vec4 (a..h of jet_fx.wgsl `Jet`)
pub const JET_FLOATS: usize = 32;
/// floats per trail point: pos xyz, age, coverage, 3 spare
pub const POINT_FLOATS: usize = 8;
/// floats before the jets: count, 3 spare
pub const HEADER_FLOATS: usize = 4;
pub const RECORD_FLOATS: usize = JET_FLOATS + TRAIL_N * POINT_FLOATS;

/// Master switch (WGR_JET_FX), ON by default since 2026-11-30 (+0.05 ms close, jet on screen).
pub fn enabled() -> bool {
    crate::tunables::tune_flag("WGR_JET_FX", true)
}

fn sw(name: &str) -> f32 {
    if crate::tunables::tune_flag(name, true) { 1.0 } else { 0.0 }
}

#[repr(C)]
#[derive(Clone, Copy, Pod, Zeroable)]
struct JetU {
    v: [[f32; 4]; 8],
}

#[repr(C)]
#[derive(Clone, Copy, Pod, Zeroable)]
struct ParamsU {
    inv_view_proj: [[f32; 4]; 4],
    sun_dir: [f32; 4],
    sun_light: [f32; 4],
    sky_light: [f32; 4],
    info: [f32; 4],
    sw: [f32; 4],
    jets: [JetU; MAX_JETS],
}

#[repr(C)]
#[derive(Clone, Copy, Pod, Zeroable)]
struct PointU {
    pos: [f32; 4],
    cov: [f32; 4],
}

/// This frame's jets as the engine sent them.
#[derive(Clone, Debug, Default)]
pub struct JetInput {
    jets: Vec<[[f32; 4]; 8]>,
    trails: Vec<Vec<[[f32; 4]; 2]>>,
}

impl JetInput {
    /// Parse the FFI array; anything malformed or non-finite is dropped, never trusted.
    pub fn parse(values: &[f32]) -> Self {
        let mut out = JetInput::default();
        if values.len() < HEADER_FLOATS || !values[0].is_finite() {
            return out;
        }
        let n = (values[0].max(0.0) as usize).min(MAX_JETS).min((values.len() - HEADER_FLOATS) / RECORD_FLOATS);
        for i in 0..n {
            let rec = &values[HEADER_FLOATS + i * RECORD_FLOATS..HEADER_FLOATS + (i + 1) * RECORD_FLOATS];
            let (head, pts) = rec.split_at(JET_FLOATS);
            if !head.iter().all(|v| v.is_finite()) || head[3] <= 0.0 {
                continue;
            }
            let mut j = [[0.0f32; 4]; 8];
            for (k, v) in head.iter().enumerate() {
                j[k / 4][k % 4] = *v;
            }
            // the effect intensities live in [0, 1]
            j[1][3] = j[1][3].clamp(0.0, 1.0);
            j[2][3] = j[2][3].clamp(0.0, 1.0);
            j[3][3] = j[3][3].clamp(0.0, 1.0);
            let cnt = (j[6][0].max(0.0) as usize).min(TRAIL_N);
            let mut trail = Vec::with_capacity(cnt);
            for p in pts.chunks_exact(POINT_FLOATS).take(cnt) {
                if !p[..5].iter().all(|v| v.is_finite()) {
                    break;
                }
                trail.push([[p[0], p[1], p[2], p[3].max(0.0)], [p[4].clamp(0.0, 1.0), 0.0, 0.0, 0.0]]);
            }
            j[6][0] = trail.len() as f32;
            out.jets.push(j);
            out.trails.push(trail);
        }
        out
    }

    pub fn len(&self) -> usize {
        self.jets.len()
    }

    pub fn is_empty(&self) -> bool {
        self.jets.is_empty()
    }

    /// Whether any jet has anything to draw (idle cost zero otherwise).
    pub fn live(&self) -> bool {
        self.jets.iter().zip(&self.trails).any(|(j, t)| {
            j[1][3] > 0.01 || j[2][3] > 0.01 || j[3][3] > 0.01 || (j[7][0] > 0.01 && t.len() >= 2)
        })
    }
}

pub struct JetFx {
    pipeline: wgpu::RenderPipeline,
    layout: wgpu::BindGroupLayout,
    uniform: wgpu::Buffer,
    trail: wgpu::Buffer,
}

impl JetFx {
    pub fn new(device: &wgpu::Device, scene_format: wgpu::TextureFormat, scene_samples: u32) -> Self {
        let shader = device.create_shader_module(wgpu::ShaderModuleDescriptor {
            label: Some("wgr_jet_fx_shader"),
            source: wgpu::ShaderSource::Wgsl(include_str!("jet_fx.wgsl").into()),
        });
        let entry = |binding: u32, ty: wgpu::BindingType| wgpu::BindGroupLayoutEntry {
            binding,
            visibility: wgpu::ShaderStages::FRAGMENT,
            ty,
            count: None,
        };
        let layout = device.create_bind_group_layout(&wgpu::BindGroupLayoutDescriptor {
            label: Some("wgr_jet_fx_layout"),
            entries: &[
                entry(
                    0,
                    wgpu::BindingType::Buffer {
                        ty: wgpu::BufferBindingType::Uniform,
                        has_dynamic_offset: false,
                        min_binding_size: None,
                    },
                ),
                entry(
                    1,
                    wgpu::BindingType::Texture {
                        sample_type: wgpu::TextureSampleType::Depth,
                        view_dimension: wgpu::TextureViewDimension::D2,
                        multisampled: false,
                    },
                ),
                entry(
                    2,
                    wgpu::BindingType::Buffer {
                        ty: wgpu::BufferBindingType::Storage { read_only: true },
                        has_dynamic_offset: false,
                        min_binding_size: None,
                    },
                ),
            ],
        });
        let pl = device.create_pipeline_layout(&wgpu::PipelineLayoutDescriptor {
            label: Some("wgr_jet_fx_pl"),
            bind_group_layouts: &[Some(&layout)],
            immediate_size: 0,
        });
        // premultiplied over the scene: dst * T (alpha) + light (rgb); the scene's own alpha is kept
        let pipeline = device.create_render_pipeline(&wgpu::RenderPipelineDescriptor {
            label: Some("wgr_jet_fx"),
            layout: Some(&pl),
            vertex: wgpu::VertexState {
                module: &shader,
                entry_point: Some("vs_main"),
                buffers: &[],
                compilation_options: Default::default(),
            },
            primitive: wgpu::PrimitiveState::default(),
            depth_stencil: None,
            multisample: wgpu::MultisampleState { count: scene_samples.max(1), ..Default::default() },
            fragment: Some(wgpu::FragmentState {
                module: &shader,
                entry_point: Some("fs_jet"),
                targets: &[Some(wgpu::ColorTargetState {
                    format: scene_format,
                    blend: Some(wgpu::BlendState {
                        color: wgpu::BlendComponent {
                            src_factor: wgpu::BlendFactor::One,
                            dst_factor: wgpu::BlendFactor::SrcAlpha,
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
                compilation_options: Default::default(),
            }),
            multiview_mask: None,
            cache: crate::pipeline_cache::get(device),
        });
        let uniform = device.create_buffer(&wgpu::BufferDescriptor {
            label: Some("wgr_jet_fx_uniform"),
            size: std::mem::size_of::<ParamsU>() as u64,
            usage: wgpu::BufferUsages::UNIFORM | wgpu::BufferUsages::COPY_DST,
            mapped_at_creation: false,
        });
        let trail = device.create_buffer(&wgpu::BufferDescriptor {
            label: Some("wgr_jet_fx_trail"),
            size: (MAX_JETS * TRAIL_N * std::mem::size_of::<PointU>()) as u64,
            usage: wgpu::BufferUsages::STORAGE | wgpu::BufferUsages::COPY_DST,
            mapped_at_creation: false,
        });
        Self { pipeline, layout, uniform, trail }
    }

    /// The light a white vapour sends back (sun, then sky + the flame's emissive scale in w), from the
    /// sky: `sun_rgb` is the sun's scene radiance (reddened by its air mass), `ref_scale` its
    /// unreddened scale, `fade` the sun-elevation fade (0 at night).
    pub fn light(sun_rgb: [f32; 3], ref_scale: f32, fade: f32) -> ([f32; 4], [f32; 4]) {
        let gain = crate::tunables::tune_nonneg("WGR_JET_FX_LIGHT", 1.0).min(8.0);
        // SmartImposter's 0.29 (the sun's share of a white vapour) and 0.9 (the sky's)
        let f = fade.clamp(0.0, 1.0);
        let day = f.max(0.03);
        let sun = [sun_rgb[0] * 0.29 * gain * f, sun_rgb[1] * 0.29 * gain * f, sun_rgb[2] * 0.29 * gain * f];
        let sky = [
            0.13 * 0.9 * ref_scale * gain * day,
            0.20 * 0.9 * ref_scale * gain * day,
            0.36 * 0.9 * ref_scale * gain * day,
        ];
        let flame = crate::tunables::tune_nonneg("WGR_JET_FX_FLAME_GAIN", 0.35).min(8.0) * ref_scale;
        ([sun[0], sun[1], sun[2], 0.0], [sky[0], sky[1], sky[2], flame])
    }

    #[allow(clippy::too_many_arguments)]
    pub fn render(
        &self,
        device: &wgpu::Device,
        queue: &wgpu::Queue,
        encoder: &mut wgpu::CommandEncoder,
        scene: &wgpu::TextureView,
        depth: &wgpu::TextureView,
        input: &JetInput,
        inv_view_proj: [[f32; 4]; 4],
        sun_dir: [f32; 3],
        sun_light: [f32; 4],
        sky_light: [f32; 4],
    ) {
        if input.is_empty() {
            return;
        }
        let mut u = ParamsU::zeroed();
        u.inv_view_proj = inv_view_proj;
        u.sun_dir = [sun_dir[0], sun_dir[1], sun_dir[2], 0.0];
        u.sun_light = sun_light;
        u.sky_light = sky_light;
        u.info = [input.len() as f32, TRAIL_N as f32, 0.0, 0.0];
        u.sw = [sw("WGR_JET_FX_FLAME"), sw("WGR_JET_FX_CONE"), sw("WGR_JET_FX_WING"), sw("WGR_JET_FX_TRAIL")];
        let mut points = vec![PointU::zeroed(); MAX_JETS * TRAIL_N];
        for (i, (j, t)) in input.jets.iter().zip(&input.trails).enumerate() {
            u.jets[i].v = *j;
            u.jets[i].v[7][1] = (i * TRAIL_N) as f32; // first trail point
            for (k, p) in t.iter().enumerate() {
                points[i * TRAIL_N + k] = PointU { pos: p[0], cov: p[1] };
            }
        }
        queue.write_buffer(&self.uniform, 0, bytemuck::bytes_of(&u));
        queue.write_buffer(&self.trail, 0, bytemuck::cast_slice(&points));
        let bind = device.create_bind_group(&wgpu::BindGroupDescriptor {
            label: Some("wgr_jet_fx_bind"),
            layout: &self.layout,
            entries: &[
                wgpu::BindGroupEntry { binding: 0, resource: self.uniform.as_entire_binding() },
                wgpu::BindGroupEntry { binding: 1, resource: wgpu::BindingResource::TextureView(depth) },
                wgpu::BindGroupEntry { binding: 2, resource: self.trail.as_entire_binding() },
            ],
        });
        encoder.push_debug_group("wgr_jet_fx");
        {
            let mut pass = encoder.begin_render_pass(&wgpu::RenderPassDescriptor {
                label: Some("wgr_jet_fx"),
                color_attachments: &[Some(wgpu::RenderPassColorAttachment {
                    view: scene,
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
        }
        encoder.pop_debug_group();
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    // float index of each field in a record (vec4 k, component c -> 4k + c)
    const SCALE: usize = 3;
    const AB: usize = 7;
    const CONE: usize = 11;
    const WING: usize = 15;
    const TRAIL_COUNT: usize = 24;
    const CONTRAIL: usize = 28;

    fn record(ab: f32, cone: f32, wing: f32, contrail: f32, trail_pts: usize) -> Vec<f32> {
        let mut r = vec![0.0f32; RECORD_FLOATS];
        r[2] = 100.0;
        r[SCALE] = 1.0;
        r[AB] = ab;
        r[CONE] = cone;
        r[WING] = wing;
        r[CONTRAIL] = contrail;
        r[TRAIL_COUNT] = trail_pts as f32;
        for p in 0..trail_pts {
            let o = JET_FLOATS + p * POINT_FLOATS;
            r[o] = p as f32 * 10.0;
            r[o + 3] = p as f32;
            r[o + 4] = 1.0;
        }
        r
    }

    fn frame(records: &[Vec<f32>]) -> Vec<f32> {
        let mut v = vec![records.len() as f32, 0.0, 0.0, 0.0];
        for r in records {
            v.extend_from_slice(r);
        }
        v
    }

    #[test]
    fn jet_fx_shader_validates() {
        let module = naga::front::wgsl::parse_str(include_str!("jet_fx.wgsl")).expect("jet_fx.wgsl parses");
        let mut v = naga::valid::Validator::new(naga::valid::ValidationFlags::all(), naga::valid::Capabilities::all());
        v.validate(&module).expect("jet_fx.wgsl validates");
    }

    #[test]
    fn empty_and_idle_frames_are_not_live() {
        assert!(JetInput::parse(&[]).is_empty());
        assert!(JetInput::parse(&[0.0, 0.0, 0.0, 0.0]).is_empty());
        let idle = JetInput::parse(&frame(&[record(0.0, 0.0, 0.0, 0.0, 0)]));
        assert_eq!(idle.len(), 1);
        assert!(!idle.live(), "a jet with no effect records no pass");
    }

    #[test]
    fn each_effect_makes_the_frame_live() {
        assert!(JetInput::parse(&frame(&[record(0.8, 0.0, 0.0, 0.0, 0)])).live());
        assert!(JetInput::parse(&frame(&[record(0.0, 0.5, 0.0, 0.0, 0)])).live());
        assert!(JetInput::parse(&frame(&[record(0.0, 0.0, 0.5, 0.0, 0)])).live());
        assert!(JetInput::parse(&frame(&[record(0.0, 0.0, 0.0, 1.0, 5)])).live());
        // a contrail with no trail to draw is not live
        assert!(!JetInput::parse(&frame(&[record(0.0, 0.0, 0.0, 1.0, 1)])).live());
    }

    #[test]
    fn parse_drops_garbage_and_caps_counts() {
        let mut bad = record(1.0, 0.0, 0.0, 0.0, 0);
        bad[0] = f32::NAN;
        assert!(JetInput::parse(&frame(&[bad])).is_empty());
        let mut no_scale = record(1.0, 0.0, 0.0, 0.0, 0);
        no_scale[SCALE] = 0.0;
        assert!(JetInput::parse(&frame(&[no_scale])).is_empty());
        let many: Vec<Vec<f32>> = (0..9).map(|_| record(1.0, 0.0, 0.0, 0.0, 0)).collect();
        assert_eq!(JetInput::parse(&frame(&many)).len(), MAX_JETS);
        // a count that claims more records than the array holds
        let mut short = frame(&[record(1.0, 0.0, 0.0, 0.0, 0)]);
        short[0] = 3.0;
        assert_eq!(JetInput::parse(&short).len(), 1);
        // intensities clamp, a trail longer than the cap is cut
        let mut hot = record(7.0, 5.0, 9.0, 0.0, 0);
        hot[TRAIL_COUNT] = 99.0;
        let p = JetInput::parse(&frame(&[hot]));
        assert!(p.jets[0][1][3] <= 1.0 && p.jets[0][2][3] <= 1.0 && p.jets[0][3][3] <= 1.0);
        assert!(p.trails[0].len() <= TRAIL_N);
    }

    #[test]
    fn nan_trail_point_ends_the_trail_there() {
        let mut r = record(0.0, 0.0, 0.0, 1.0, 6);
        r[JET_FLOATS + 3 * POINT_FLOATS] = f32::NAN;
        let p = JetInput::parse(&frame(&[r]));
        assert_eq!(p.trails[0].len(), 3);
    }

    #[test]
    fn vapour_light_follows_the_sun() {
        let (sun, sky) = JetFx::light([1.0, 0.9, 0.8], 2.0, 1.0);
        assert!(sun[0] > 0.0 && sky[2] > sky[0] && sky[3] > 0.0);
        let (sun_n, sky_n) = JetFx::light([1.0, 0.9, 0.8], 2.0, 0.0);
        assert_eq!(sun_n[0], 0.0, "no sunlight on the vapour at night");
        assert!(sky_n[2] < sky[2] * 0.1, "and little sky light");
    }
}
