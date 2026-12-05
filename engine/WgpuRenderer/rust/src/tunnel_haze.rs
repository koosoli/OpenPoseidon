//! TUNNEL-HAZE: underground haze with closed-form lamp veils (see tunnel_haze.wgsl).
//!
//! Runs only with the camera underground (`cam_underground`, the terrain-hole rule of the C++
//! side) and composites into the linear HDR scene before bloom and exposure, so the veils bloom
//! and drive the eye like every other light. `WGR_TUNNEL_HAZE=0` turns it off; the medium and
//! the veil strength have their own `WGR_TUNNEL_HAZE_*` overrides.

use bytemuck::{Pod, Zeroable};

use crate::ffi::WgrLight;

pub const MAX_HAZE_LIGHTS: usize = 16;

#[derive(Clone, Copy, Debug)]
pub struct HazeSettings {
    pub enabled: bool,
    /// Extinction coefficient, 1/m (already times the strength). 0.1 leaves ~5 % of the light after 30 m.
    pub sigma: f32,
    /// Ambient in-scatter colour (linear radiance): the multiply-scattered haze glow. Teal-grey.
    pub ambient: [f32; 3],
    /// Multiplier on the single-scatter lamp veil.
    pub veil_gain: f32,
    /// Farthest distance the medium is integrated over, metres.
    pub max_distance: f32,
    /// Cap on one lamp's veil strength (linear colour x core^2, per channel); 0 = no cap.
    /// 12.11.: the two red signal spots (~1000 cd) tinted the whole hall red.
    pub veil_clamp: f32,
}

fn env_f32(name: &str, default: f32) -> f32 {
    // TUNNEL-OPTIK A1: a runtime tunable (tunables.rs), negative falls back to the default.
    crate::tunables::tune_nonneg(name, default)
}

/// Read every frame (TUNNEL-OPTIK A1), so `triRenderTune` changes the haze live.
pub fn settings_from_env() -> HazeSettings {
    let tint = env_f32("WGR_TUNNEL_HAZE_AMBIENT", 1.0);
    // TUNNEL-HAZE-OPTION (owner 12.11.): one strength for players (SQF setTunnelHaze, dev panel,
    // radio): 0 = off, 1 = the defaults below, up to 3. It scales the density; the colour is
    // radiance per unit density, so a thinner haze is also a fainter one.
    let strength = env_f32("WGR_TUNNEL_HAZE_STRENGTH", 1.0).min(3.0);
    HazeSettings {
        // 11.11.: OFF by default. With it on, every underground frame went 97 % black, also with the
        // veil at 0 and the distance at 1 m (TunnelOptik, Gesamt 5b0cdae), so the cause is not the
        // medium's maths. Cause (found from source, 11.11.): the shader unprojected its ray at the
        // forward matrix's ndc.z = 1, the point at infinity (h.w == 0) -> NaN ray -> NaN veil for
        // every pixel with a lamp in range; fixed in tunnel_haze.wgsl. Still opt-in
        // (WGR_TUNNEL_HAZE=1 / setTunnelHaze / triRenderTune); the owner chooses the strength.
        enabled: crate::tunables::tune_flag("WGR_TUNNEL_HAZE", false) && strength > 0.0,
        // Defaults = the look measured against the Fab shots on 12.11. (TunnelOptik rounds 11/12:
        // sigma 0.1, teal 0.0015/0.004/0.005 x 6, veil 1 capped at 0.3).
        sigma: (env_f32("WGR_TUNNEL_HAZE_SIGMA", 0.1) * strength).min(1.0),
        ambient: [
            env_f32("WGR_TUNNEL_HAZE_COLOR_R", 0.009) * tint,
            env_f32("WGR_TUNNEL_HAZE_COLOR_G", 0.024) * tint,
            env_f32("WGR_TUNNEL_HAZE_COLOR_B", 0.030) * tint,
        ],
        veil_gain: env_f32("WGR_TUNNEL_HAZE_VEIL", 1.0).min(50.0),
        max_distance: env_f32("WGR_TUNNEL_HAZE_DISTANCE", 80.0).clamp(1.0, 2000.0),
        veil_clamp: env_f32("WGR_TUNNEL_HAZE_VEIL_CLAMP", 0.3),
    }
}

#[repr(C)]
#[derive(Clone, Copy, Pod, Zeroable)]
struct HazeUniform {
    inv_view_proj: [[f32; 4]; 4],
    cam_pos: [f32; 4],
    haze: [f32; 4],
    tune: [f32; 4],
}

#[repr(C)]
#[derive(Clone, Copy, Pod, Zeroable, Debug, PartialEq)]
pub struct HazeLight {
    pub pos: [f32; 4],
    pub col: [f32; 4],
    pub axis: [f32; 4],
    /// LAMP-CORE: x = the emitter's radius as a fraction of the core (1 = today's flat core), yzw 0.
    pub src: [f32; 4],
}

/// LAMP-CORE: the emitter's radius as a fraction q of the core, from the fraction of dir.w
/// (EngineWgpu light upload; lighting.wgsl light_flat_ratio). An integer dir.w gives exactly 1.
pub fn light_flat_ratio(dir_w: f32) -> f32 {
    let a = dir_w.abs();
    1.0 - 2.0 * (a - a.floor())
}

fn srgb_to_linear(c: f32) -> f32 {
    if c <= 0.04045 {
        c / 12.92
    } else {
        ((c + 0.055) / 1.055).powf(2.4)
    }
}

/// The frame's lights as haze sources: decoded to linear, with their reach (TUNNEL-LIGHT
/// encoding: a point's multiplier in dir.x, a spot's in the length of its axis), sorted by how
/// much light they can put into the camera's neighbourhood, at most MAX_HAZE_LIGHTS.
pub fn select_lights(lights: &[WgrLight], cam: [f32; 3], max_distance: f32) -> Vec<HazeLight> {
    let mut out: Vec<(f32, HazeLight)> = Vec::new();
    for l in lights {
        if !l.pos.iter().chain(l.diffuse.iter()).chain(l.dir.iter()).all(|v| v.is_finite()) {
            continue;
        }
        let core = l.pos[3];
        if !(core > 0.0 && core < 10_000.0) {
            continue;
        }
        let col = [srgb_to_linear(l.diffuse[0].max(0.0)), srgb_to_linear(l.diffuse[1].max(0.0)), srgb_to_linear(l.diffuse[2].max(0.0))];
        let energy = col[0].max(col[1]).max(col[2]);
        if energy <= 0.0 {
            continue;
        }
        let spot = l.dir[3] > 0.5;
        let axis_len = (l.dir[0] * l.dir[0] + l.dir[1] * l.dir[1] + l.dir[2] * l.dir[2]).sqrt();
        let mult = if spot {
            if axis_len > 1.01 { axis_len } else { 10.0 }
        } else if l.dir[0] > 0.0 {
            l.dir[0]
        } else {
            10.0
        };
        let reach = core * mult;
        let dx = l.pos[0] - cam[0];
        let dy = l.pos[1] - cam[1];
        let dz = l.pos[2] - cam[2];
        let dist = (dx * dx + dy * dy + dz * dz).sqrt();
        if dist > max_distance + reach {
            continue;
        }
        let axis = if spot && axis_len > 1e-6 {
            let c2 = l.diffuse[3].clamp(0.0, 0.9999);
            [l.dir[0] / axis_len, l.dir[1] / axis_len, l.dir[2] / axis_len, if c2 > 0.0 { c2 } else { 0.9568 }]
        } else {
            [0.0, 0.0, 0.0, 0.0]
        };
        let score = energy * core * core / dist.max(core).powi(2);
        let src = [light_flat_ratio(l.dir[3]).clamp(1e-3, 1.0), 0.0, 0.0, 0.0];
        out.push((score, HazeLight { pos: [l.pos[0], l.pos[1], l.pos[2], core], col: [col[0], col[1], col[2], reach], axis, src }));
    }
    out.sort_by(|a, b| b.0.total_cmp(&a.0));
    out.into_iter().take(MAX_HAZE_LIGHTS).map(|(_, l)| l).collect()
}

pub struct TunnelHaze {
    pipeline: wgpu::RenderPipeline,
    layout: wgpu::BindGroupLayout,
    params_buf: wgpu::Buffer,
    lights_buf: wgpu::Buffer,
    pub settings: HazeSettings,
}

impl TunnelHaze {
    pub fn new(device: &wgpu::Device, scene_format: wgpu::TextureFormat, scene_samples: u32) -> Self {
        let shader = device.create_shader_module(wgpu::ShaderModuleDescriptor {
            label: Some("wgr_tunnel_haze_shader"),
            source: wgpu::ShaderSource::Wgsl(include_str!("tunnel_haze.wgsl").into()),
        });
        let layout = device.create_bind_group_layout(&wgpu::BindGroupLayoutDescriptor {
            label: Some("wgr_tunnel_haze_layout"),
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
                wgpu::BindGroupLayoutEntry {
                    binding: 2,
                    visibility: wgpu::ShaderStages::FRAGMENT,
                    ty: wgpu::BindingType::Buffer {
                        ty: wgpu::BufferBindingType::Storage { read_only: true },
                        has_dynamic_offset: false,
                        min_binding_size: None,
                    },
                    count: None,
                },
            ],
        });
        let pl = device.create_pipeline_layout(&wgpu::PipelineLayoutDescriptor {
            label: Some("wgr_tunnel_haze_pipeline_layout"),
            bind_group_layouts: &[Some(&layout)],
            immediate_size: 0,
        });
        // Premultiplied over the scene: dst * transmittance (alpha) + in-scatter (rgb). The
        // scene's own alpha is left as it is.
        let pipeline = device.create_render_pipeline(&wgpu::RenderPipelineDescriptor {
            label: Some("wgr_tunnel_haze_pipeline"),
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
                entry_point: Some("fs_haze"),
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
        let params_buf = device.create_buffer(&wgpu::BufferDescriptor {
            label: Some("wgr_tunnel_haze_params"),
            size: std::mem::size_of::<HazeUniform>() as u64,
            usage: wgpu::BufferUsages::UNIFORM | wgpu::BufferUsages::COPY_DST,
            mapped_at_creation: false,
        });
        let lights_buf = device.create_buffer(&wgpu::BufferDescriptor {
            label: Some("wgr_tunnel_haze_lights"),
            size: (MAX_HAZE_LIGHTS * std::mem::size_of::<HazeLight>()) as u64,
            usage: wgpu::BufferUsages::STORAGE | wgpu::BufferUsages::COPY_DST,
            mapped_at_creation: false,
        });
        Self { pipeline, layout, params_buf, lights_buf, settings: settings_from_env() }
    }

    /// Whether the pass has anything to do this frame.
    pub fn active(&self, underground: f32) -> bool {
        let s = settings_from_env();
        s.enabled && underground > 0.02 && s.sigma > 0.0
    }

    #[allow(clippy::too_many_arguments)]
    pub fn render(
        &self,
        device: &wgpu::Device,
        queue: &wgpu::Queue,
        encoder: &mut wgpu::CommandEncoder,
        scene: &wgpu::TextureView,
        depth: &wgpu::TextureView,
        inv_view_proj: [[f32; 4]; 4],
        cam_pos: [f32; 4],
        underground: f32,
        lights: &[WgrLight],
    ) {
        if !self.active(underground) {
            return;
        }
        let s = settings_from_env();
        let chosen = select_lights(lights, [cam_pos[0], cam_pos[1], cam_pos[2]], s.max_distance);
        if !chosen.is_empty() {
            queue.write_buffer(&self.lights_buf, 0, bytemuck::cast_slice(&chosen));
        }
        let uniform = HazeUniform {
            inv_view_proj,
            cam_pos: [cam_pos[0], cam_pos[1], cam_pos[2], underground.clamp(0.0, 1.0)],
            haze: [s.ambient[0], s.ambient[1], s.ambient[2], s.sigma],
            tune: [s.veil_gain, s.max_distance, chosen.len() as f32, s.veil_clamp],
        };
        queue.write_buffer(&self.params_buf, 0, bytemuck::bytes_of(&uniform));
        let bind = device.create_bind_group(&wgpu::BindGroupDescriptor {
            label: Some("wgr_tunnel_haze_bind"),
            layout: &self.layout,
            entries: &[
                wgpu::BindGroupEntry { binding: 0, resource: self.params_buf.as_entire_binding() },
                wgpu::BindGroupEntry { binding: 1, resource: wgpu::BindingResource::TextureView(depth) },
                wgpu::BindGroupEntry { binding: 2, resource: self.lights_buf.as_entire_binding() },
            ],
        });
        encoder.push_debug_group("wgr_tunnel_haze");
        {
            let mut pass = encoder.begin_render_pass(&wgpu::RenderPassDescriptor {
                label: Some("wgr_tunnel_haze"),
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

    fn light(pos: [f32; 4], diffuse: [f32; 4], dir: [f32; 4]) -> WgrLight {
        let mut l: WgrLight = bytemuck::Zeroable::zeroed();
        l.pos = pos;
        l.diffuse = diffuse;
        l.dir = dir;
        l
    }

    #[test]
    fn tunnel_haze_shader_validates() {
        let module = naga::front::wgsl::parse_str(include_str!("tunnel_haze.wgsl")).expect("tunnel_haze.wgsl parses");
        let mut v = naga::valid::Validator::new(naga::valid::ValidationFlags::all(), naga::valid::Capabilities::all());
        v.validate(&module).expect("tunnel_haze.wgsl validates");
    }

    // ---- CPU replica of tunnel_haze.wgsl (11.11. black-tunnel bug) ----------------------------

    /// The scene camera exactly as EngineWgpu hands it over: FORWARD infinite-far projection
    /// (z_view = near -> ndc.z 0, inf -> 1, row-vector _33 = 1, _43 = -near), view with its
    /// translation zeroed, inverted separately in f64 like lib.rs's haze_frame.
    fn scene_ivp(near: f64, yaw: f64, pitch: f64) -> glam::Mat4 {
        let (fx, fy) = (1.2f64, 1.2 * 16.0 / 9.0);
        let proj = glam::DMat4::from_cols(
            glam::DVec4::new(fx, 0.0, 0.0, 0.0),
            glam::DVec4::new(0.0, fy, 0.0, 0.0),
            glam::DVec4::new(0.0, 0.0, 1.0, 1.0),
            glam::DVec4::new(0.0, 0.0, -near, 0.0),
        );
        let view = glam::DMat4::from_rotation_x(pitch) * glam::DMat4::from_rotation_y(yaw);
        (view.inverse() * proj.inverse()).as_mat4()
    }

    /// Stored (reversed) depth of a point `dist` metres down the view axis, as reverse_z() writes it.
    fn stored_depth(near: f32, dist: f32) -> f32 {
        1.0 - (dist - near) / dist
    }

    fn unproject(ivp: glam::Mat4, ndc: glam::Vec3) -> glam::Vec3 {
        let h = ivp * ndc.extend(1.0);
        let w = if h.w.abs() < 1.0e-20 {
            if h.w >= 0.0 { 1.0e-20 } else { -1.0e-20 }
        } else {
            h.w
        };
        h.truncate() / w
    }

    fn finite3(v: glam::Vec3) -> bool {
        v.abs().cmple(glam::Vec3::splat(3.0e38)).all()
    }

    /// fs_haze, line by line. Returns (rgb in-scatter, transmittance).
    fn fs_haze_cpu(ivp: glam::Mat4, cam: [f32; 4], s: &HazeSettings, lamps: &[HazeLight], ndc: [f32; 2], d: f32) -> [f32; 4] {
        use glam::Vec3;
        let near_p = unproject(ivp, Vec3::new(ndc[0], ndc[1], 0.0));
        let near_len = near_p.length();
        if !finite3(near_p) || !(near_len > 1.0e-12) {
            return [0.0, 0.0, 0.0, 1.0];
        }
        let dir = near_p / near_len;
        let mut t_max = s.max_distance.max(0.0);
        if d > 0.0 {
            let hit_len = unproject(ivp, Vec3::new(ndc[0], ndc[1], 1.0 - d)).length();
            if hit_len >= 0.0 {
                t_max = hit_len.min(t_max);
            }
        }
        let u = cam[3].clamp(0.0, 1.0);
        let sigma = s.sigma.max(0.0) * u;
        if sigma <= 0.0 {
            return [0.0, 0.0, 0.0, 1.0];
        }
        let trans = (-sigma * t_max).exp();
        let mut light = Vec3::from(s.ambient) * u * (1.0 - trans);
        let mut veil = Vec3::ZERO;
        for l in lamps {
            let lp = Vec3::new(l.pos[0] - cam[0], l.pos[1] - cam[1], l.pos[2] - cam[2]);
            let t0 = lp.dot(dir);
            let core = l.pos[3].max(0.05);
            let h2 = (lp.dot(lp) - t0 * t0).max(0.0);
            let r_src = (core * l.src[0]).max(0.01);
            let h = h2.max(0.25 * r_src * r_src).sqrt();
            let reach = l.col[3].max(core);
            if h >= reach {
                continue;
            }
            let integral = (((t_max - t0) / h).atan() + (t0 / h).atan()) / h;
            if integral <= 0.0 {
                continue;
            }
            let tc = t0.clamp(0.0, t_max);
            let x2 = (h / reach) * (h / reach);
            let win = (1.0 - x2 * x2).clamp(0.0, 1.0);
            let mut cone = 1.0;
            if l.axis[3] > 0.0 {
                let q = dir * tc - lp;
                let ql = q.length();
                if ql > 1e-4 {
                    let c = (q / ql).dot(Vec3::new(l.axis[0], l.axis[1], l.axis[2]));
                    let c2 = if c > 0.0 { c * c } else { 0.0 };
                    let sm = ((c2 - l.axis[3]) / (1.0 - l.axis[3]).max(1e-4)).clamp(0.0, 1.0);
                    cone = sm * sm * (3.0 - 2.0 * sm);
                }
            }
            let mut intensity = Vec3::new(l.col[0], l.col[1], l.col[2]) * core * core;
            if s.veil_clamp > 0.0 {
                intensity = intensity.min(Vec3::splat(s.veil_clamp));
            }
            veil += intensity * (integral * (-sigma * tc).exp() * win * win * cone);
        }
        light += veil * (sigma * 0.079_577_47 * s.veil_gain.max(0.0));
        if !finite3(light) || !(0.0..=1.0).contains(&trans) {
            return [0.0, 0.0, 0.0, 1.0];
        }
        [light.x, light.y, light.z, trans]
    }

    fn settings(sigma: f32, veil: f32, dist: f32) -> HazeSettings {
        HazeSettings { enabled: true, sigma, ambient: [0.0025, 0.004, 0.0045], veil_gain: veil, max_distance: dist, veil_clamp: 0.0 }
    }

    #[test]
    fn tunnel_haze_old_near_plane_was_the_point_at_infinity() {
        // The bug, pinned: the scene matrix's ndc.z = 1 is infinity, h.w is exactly 0 there, so the
        // shader's old `normalize(unproject(ndc, 1.0))` was NaN for EVERY pixel.
        let ivp = scene_ivp(0.1, 0.3, -0.1);
        let h = ivp * glam::Vec4::new(0.25, -0.4, 1.0, 1.0);
        assert_eq!(h.w, 0.0, "ndc.z = 1 of the forward infinite projection is at infinity");
        let raw = h.truncate() / h.w;
        assert!(!raw.normalize().is_finite(), "old ray direction is not finite");
        // ...and one lamp is enough to make the veil NaN, which veil_gain 0 cannot cancel.
        assert!((f32::NAN * 0.0).is_nan());
    }

    #[test]
    fn tunnel_haze_ray_and_depth_follow_the_forward_matrix() {
        let near = 0.1f32;
        let ivp = scene_ivp(near as f64, 0.0, 0.0);
        // Centre pixel, a wall 12 m ahead: the fixed unproject recovers 12 m from 1 - d.
        let d = stored_depth(near, 12.0);
        let hit = unproject(ivp, glam::Vec3::new(0.0, 0.0, 1.0 - d));
        assert!((hit.length() - 12.0).abs() < 0.05, "hit {hit:?}");
        let dir = unproject(ivp, glam::Vec3::new(0.0, 0.0, 0.0)).normalize();
        assert!((dir - hit.normalize()).length() < 1e-4, "near point and hit lie on one ray");
        // Transmittance follows the wall distance, not the 80 m cap.
        let s = settings(0.035, 3.0, 80.0);
        let out = fs_haze_cpu(ivp, [0.0, 0.0, 0.0, 1.0], &s, &[], [0.0, 0.0], d);
        assert!((out[3] - (-0.035f32 * 12.0).exp()).abs() < 1e-3, "{out:?}");
    }

    #[test]
    fn tunnel_haze_is_finite_and_near_identity_for_the_measured_arms() {
        // The 11.11. arms that all went black: veil 0, sigma 0.001, distance 1, colour 0, with
        // lamps in range. Every pixel must stay finite and keep what the medium lets through.
        let near = 0.1f32;
        let cam = [10.0, -5.0, 3.0, 1.0];
        let lamps = [
            HazeLight { pos: [10.0, -3.0, 9.0, 1.5], col: [3.0, 2.0, 1.0, 9.0], axis: [0.0; 4], src: [1.0, 0.0, 0.0, 0.0] },
            // a lamp at the eye, a spot along it
            HazeLight { pos: [10.0, -5.0, 3.0, 0.5], col: [1.0, 1.0, 1.0, 5.0], axis: [0.0, -1.0, 0.0, 0.5], src: [1.0, 0.0, 0.0, 0.0] },
            HazeLight { pos: [10.0, -5.0, 33.0, 0.0], col: [1e4, 1e4, 1e4, 1e3], axis: [0.0, 0.0, -1.0, 0.9999], src: [1.0, 0.0, 0.0, 0.0] },
        ];
        let mut arms = vec![settings(0.035, 0.0, 80.0), settings(0.001, 3.0, 80.0), settings(0.035, 3.0, 1.0)];
        let mut c0 = settings(0.035, 3.0, 80.0);
        c0.ambient = [0.0; 3];
        arms.push(c0);
        for (yaw, pitch) in [(0.0, 0.0), (1.3, 0.7), (-2.0, -1.4), (0.0, 1.5707)] {
            let ivp = scene_ivp(near as f64, yaw, pitch);
            for s in &arms {
                for ndc in [[0.0, 0.0], [-1.0, 1.0], [1.0, -1.0], [0.999, 0.0], [0.0, -0.999]] {
                    for d in [0.0, 1e-7, stored_depth(near, 3.0), 0.5, 0.999_999, 1.0] {
                        let o = fs_haze_cpu(ivp, cam, s, &lamps, ndc, d);
                        assert!(o.iter().all(|v| v.is_finite()), "non-finite {o:?} for {s:?} ndc {ndc:?} d {d}");
                        assert!((0.0..=1.0).contains(&o[3]));
                        // Never darker than the medium allows over its full length (0.97 at 1 m).
                        let floor = (-s.sigma * s.max_distance).exp() - 1e-4;
                        assert!(o[3] >= floor, "transmittance {o:?} for {s:?} d {d}");
                    }
                }
            }
        }
    }

    #[test]
    fn tunnel_haze_degenerate_camera_leaves_the_scene_alone() {
        let s = settings(0.035, 3.0, 80.0);
        for ivp in [glam::Mat4::ZERO, glam::Mat4::from_cols_array(&[f32::NAN; 16])] {
            let o = fs_haze_cpu(ivp, [0.0, 0.0, 0.0, 1.0], &s, &[], [0.3, 0.2], 0.5);
            assert_eq!(o, [0.0, 0.0, 0.0, 1.0]);
        }
    }

    #[test]
    fn strength_scales_density_and_zero_switches_off() {
        // TUNNEL-HAZE-OPTION: setTunnelHaze sets WGR_TUNNEL_HAZE and _STRENGTH (Engine.hpp).
        // Only this test touches these knobs, so the shared registry is safe here.
        crate::tunables::set("WGR_TUNNEL_HAZE", 1.0);
        crate::tunables::set("WGR_TUNNEL_HAZE_SIGMA", f32::NAN);
        crate::tunables::set("WGR_TUNNEL_HAZE_STRENGTH", 1.0);
        let full = settings_from_env();
        crate::tunables::set("WGR_TUNNEL_HAZE_STRENGTH", 0.3);
        let light = settings_from_env();
        crate::tunables::set("WGR_TUNNEL_HAZE_STRENGTH", 0.0);
        let off = settings_from_env();
        crate::tunables::set("WGR_TUNNEL_HAZE_STRENGTH", 9.0);
        let max = settings_from_env();
        for n in ["WGR_TUNNEL_HAZE", "WGR_TUNNEL_HAZE_STRENGTH"] {
            crate::tunables::set(n, f32::NAN);
        }
        if std::env::var("WGR_TUNNEL_HAZE_SIGMA").is_err() {
            assert!((full.sigma - 0.1).abs() < 1e-6, "1 = the 12.11. look");
        }
        assert!(full.enabled && light.enabled);
        assert!((light.sigma - 0.3 * full.sigma).abs() < 1e-6);
        assert!(!off.enabled, "strength 0 is no haze");
        assert!((max.sigma - (3.0 * full.sigma).min(1.0)).abs() < 1e-6, "capped at 3");
        assert_eq!(light.ambient, full.ambient, "the colour is per unit density");
    }

    #[test]
    fn haze_light_layout_is_64_bytes() {
        assert_eq!(std::mem::size_of::<HazeLight>(), 64);
        assert_eq!(std::mem::size_of::<HazeUniform>(), 112);
    }

    #[test]
    fn select_lights_reads_the_tunnel_light_reach_encoding() {
        // point with its own multiplier 4 (dir.x), spot with multiplier 3 in its axis length
        let p = light([10.0, 0.0, 0.0, 1.5], [1.0, 0.5, 0.2, 0.0], [4.0, 0.0, 0.0, 0.0]);
        let s = light([0.0, 0.0, 5.0, 2.0], [1.0, 0.0, 0.0, 0.5], [0.0, -3.0, 0.0, 1.0]);
        let far = light([5000.0, 0.0, 0.0, 1.0], [1.0, 1.0, 1.0, 0.0], [0.0, 0.0, 0.0, 0.0]);
        let out = select_lights(&[p, s, far], [0.0, 0.0, 0.0], 80.0);
        assert_eq!(out.len(), 2, "the light 5 km away is dropped");
        let point = out.iter().find(|l| l.axis[3] == 0.0).unwrap();
        assert!((point.col[3] - 6.0).abs() < 1e-4);
        let spot = out.iter().find(|l| l.axis[3] > 0.0).unwrap();
        assert!((spot.col[3] - 6.0).abs() < 1e-4);
        assert!((spot.axis[1] + 1.0).abs() < 1e-5, "axis normalised");
        assert!((spot.axis[3] - 0.5).abs() < 1e-6, "cone cos^2 from diffuse.w");
    }

    #[test]
    fn select_lights_carries_the_lamp_core_source_ratio() {
        // LAMP-CORE: an integer dir.w is q = 1 (today); a fraction f away from zero is q = 1 - 2f.
        let plain = light([1.0, 0.0, 0.0, 1.4], [1.0, 1.0, 1.0, 0.0], [5.0, 0.0, 0.0, 0.0]);
        let small = light([2.0, 0.0, 0.0, 1.4], [1.0, 1.0, 1.0, 0.0], [5.0, 0.0, 0.0, 0.5 * (1.0 - 0.1 / 1.4)]);
        let shadowed = light([3.0, 0.0, 0.0, 1.4], [1.0, 1.0, 1.0, 0.0], [5.0, 0.0, 0.0, -7.0 - 0.25]);
        let out = select_lights(&[plain, small, shadowed], [0.0, 0.0, 0.0], 80.0);
        let by_x = |x: f32| out.iter().find(|l| l.pos[0] == x).unwrap().src[0];
        assert_eq!(by_x(1.0), 1.0, "no radius: exactly 1");
        assert!((by_x(2.0) * 1.4 - 0.1).abs() < 1e-5, "0.1 m source on a 1.4 m core");
        assert!((by_x(3.0) - 0.5).abs() < 1e-6, "negative (shadowed point) kind decodes too");
    }

    #[test]
    fn select_lights_keeps_at_most_max() {
        let many: Vec<WgrLight> =
            (0..40).map(|i| light([i as f32, 0.0, 0.0, 1.0], [1.0, 1.0, 1.0, 0.0], [0.0, 0.0, 0.0, 0.0])).collect();
        assert_eq!(select_lights(&many, [0.0, 0.0, 0.0], 80.0).len(), MAX_HAZE_LIGHTS);
    }
}
