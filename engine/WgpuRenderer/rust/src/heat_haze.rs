//! HEAT-HAZE (WGR_HEAT_HAZE): shimmering air above fires and over hot ground near the horizon.
//!
//! Two halves, at two points in the frame:
//!  * [`HeatHaze::render_mask`] runs in the WORLD segment, after the opaque world (the god-ray
//!    slot), and writes a half-resolution two-channel mask from the world depth (see
//!    heat_haze_mask.wgsl). It has to run there: the first-person segment clears depth.
//!  * the tonemap (tonemap.wgsl, `heat_offset`) bends its HDR sample by two layers of rising
//!    noise under that mask. It reads the FINAL depth too, so a pixel the first-person weapon or
//!    a cockpit covers is never bent and never pulled into the background. The HUD is drawn after
//!    the tonemap and is untouched by construction.
//!
//! Levers (all live through triRenderTune): WGR_HEAT_HAZE (default 1; 0 = off), WGR_HEAT_HAZE_STRENGTH (overall
//! gain, 1 = default), WGR_HEAT_HAZE_FIRE (default 1) / WGR_HEAT_HAZE_BAND (default 0.045: owner
//! 2026-11-20 wants the shimmer mainly over fire, the hot-ground band 10x weaker than the old 0.45),
//! WGR_HEAT_HAZE_DEBUG=1 (shows the mask: red = fire, green = ground band).
//!
//! Idea after codevember-2026 15-mirage (MIT, Adam Chernick): two layers of 3D noise that scroll
//! upward with time bend the sample by a few thousandths of the view. See THIRD_PARTY_NOTICES.md.

use bytemuck::{Pod, Zeroable};

use crate::fire::FireSource;

pub const MAX_HEAT_SOURCES: usize = 8;
pub const MASK_FORMAT: wgpu::TextureFormat = wgpu::TextureFormat::Rgba8Unorm;

#[repr(C)]
#[derive(Clone, Copy, Pod, Zeroable)]
struct MaskUniform {
    inv_view_proj: [[f32; 4]; 4],
    cam_pos: [f32; 4],
    band: [f32; 4],
    mirage: [f32; 4],
    sources: [[f32; 4]; 2 * MAX_HEAT_SOURCES],
}

/// What the tonemap needs (tonemap.wgsl `HeatParams`).
#[repr(C)]
#[derive(Clone, Copy, Pod, Zeroable, Default)]
pub struct HeatTone {
    pub inv_view_proj: [[f32; 4]; 4],
    /// x = on (0/1), y = fire gain, z = band gain, w = time (s)
    pub params: [f32; 4],
    /// x = weapon/cockpit near limit (m), y = debug view, z = aspect (w/h), w unused
    pub extra: [f32; 4],
    /// SHOCKWAVE (shock.rs): x = on (0/1), y = thump 0..1, z = debug view,
    /// w = SUPPRESSION-FX: the player's suppression 0..1 (0 = off)
    pub shock: [f32; 4],
    /// WGR_MIRAGE: the inverse of `inv_view_proj` (camera-relative view-projection)
    pub view_proj: [[f32; 4]; 4],
    /// WGR_MIRAGE: x = strength (0 = off), y..w unused
    pub mirage: [f32; 4],
}

/// Weather and light the ground band is gated by, gathered by the caller.
#[derive(Clone, Copy, Debug, Default)]
pub struct HeatWeather {
    pub sun_y: f32,
    pub rain: f32,
    pub wetness: f32,
    pub snow: f32,
    pub cloud_cover: f32,
    pub underground: f32,
    pub underwater: bool,
}

pub fn enabled() -> bool {
    crate::tunables::tune_flag("WGR_HEAT_HAZE", true)
}

/// WGR_MIRAGE (default off): inferior mirage over hot ground, after mrdoob/codevember-2026 day 15.
pub fn mirage_enabled() -> bool {
    crate::tunables::tune_flag("WGR_MIRAGE", false)
}

/// Hot clear daylight for the mirage: smoothstep(0, 0.22, sin sun elevation) like the reference's
/// groundHeat, closed by rain, wet ground, snow, a closed cloud deck, underground, underwater.
pub fn mirage_gate(w: &HeatWeather) -> f32 {
    if w.underwater || !(w.sun_y.is_finite()) {
        return 0.0;
    }
    let heat = smoothstep(0.0, 0.22, w.sun_y);
    let dry = (1.0 - smoothstep(0.0, 0.04, w.rain.max(0.0))) * (1.0 - smoothstep(0.08, 0.30, w.wetness.max(0.0)));
    let no_snow = 1.0 - smoothstep(0.0, 0.01, w.snow.max(0.0));
    let clear = 1.0 - smoothstep(0.6, 0.95, w.cloud_cover.max(0.0));
    let open = 1.0 - smoothstep(0.0, 0.2, w.underground.max(0.0));
    let g = heat * dry * no_snow * clear * open;
    if g.is_finite() { g } else { 0.0 }
}

/// Inverse of a 4x4 matrix (cofactors, f64). Layout-agnostic: the inverse of the transpose is the
/// transpose of the inverse, so a column-major array in gives a column-major array out.
pub fn invert4(m: &[[f32; 4]; 4]) -> Option<[[f32; 4]; 4]> {
    let a: Vec<f64> = m.iter().flatten().map(|&v| v as f64).collect();
    let mut inv = [0.0f64; 16];
    inv[0] = a[5]*a[10]*a[15] - a[5]*a[11]*a[14] - a[9]*a[6]*a[15] + a[9]*a[7]*a[14] + a[13]*a[6]*a[11] - a[13]*a[7]*a[10];
    inv[4] = -a[4]*a[10]*a[15] + a[4]*a[11]*a[14] + a[8]*a[6]*a[15] - a[8]*a[7]*a[14] - a[12]*a[6]*a[11] + a[12]*a[7]*a[10];
    inv[8] = a[4]*a[9]*a[15] - a[4]*a[11]*a[13] - a[8]*a[5]*a[15] + a[8]*a[7]*a[13] + a[12]*a[5]*a[11] - a[12]*a[7]*a[9];
    inv[12] = -a[4]*a[9]*a[14] + a[4]*a[10]*a[13] + a[8]*a[5]*a[14] - a[8]*a[6]*a[13] - a[12]*a[5]*a[10] + a[12]*a[6]*a[9];
    inv[1] = -a[1]*a[10]*a[15] + a[1]*a[11]*a[14] + a[9]*a[2]*a[15] - a[9]*a[3]*a[14] - a[13]*a[2]*a[11] + a[13]*a[3]*a[10];
    inv[5] = a[0]*a[10]*a[15] - a[0]*a[11]*a[14] - a[8]*a[2]*a[15] + a[8]*a[3]*a[14] + a[12]*a[2]*a[11] - a[12]*a[3]*a[10];
    inv[9] = -a[0]*a[9]*a[15] + a[0]*a[11]*a[13] + a[8]*a[1]*a[15] - a[8]*a[3]*a[13] - a[12]*a[1]*a[11] + a[12]*a[3]*a[9];
    inv[13] = a[0]*a[9]*a[14] - a[0]*a[10]*a[13] - a[8]*a[1]*a[14] + a[8]*a[2]*a[13] + a[12]*a[1]*a[10] - a[12]*a[2]*a[9];
    inv[2] = a[1]*a[6]*a[15] - a[1]*a[7]*a[14] - a[5]*a[2]*a[15] + a[5]*a[3]*a[14] + a[13]*a[2]*a[7] - a[13]*a[3]*a[6];
    inv[6] = -a[0]*a[6]*a[15] + a[0]*a[7]*a[14] + a[4]*a[2]*a[15] - a[4]*a[3]*a[14] - a[12]*a[2]*a[7] + a[12]*a[3]*a[6];
    inv[10] = a[0]*a[5]*a[15] - a[0]*a[7]*a[13] - a[4]*a[1]*a[15] + a[4]*a[3]*a[13] + a[12]*a[1]*a[7] - a[12]*a[3]*a[5];
    inv[14] = -a[0]*a[5]*a[14] + a[0]*a[6]*a[13] + a[4]*a[1]*a[14] - a[4]*a[2]*a[13] - a[12]*a[1]*a[6] + a[12]*a[2]*a[5];
    inv[3] = -a[1]*a[6]*a[11] + a[1]*a[7]*a[10] + a[5]*a[2]*a[11] - a[5]*a[3]*a[10] - a[9]*a[2]*a[7] + a[9]*a[3]*a[6];
    inv[7] = a[0]*a[6]*a[11] - a[0]*a[7]*a[10] - a[4]*a[2]*a[11] + a[4]*a[3]*a[10] + a[8]*a[2]*a[7] - a[8]*a[3]*a[6];
    inv[11] = -a[0]*a[5]*a[11] + a[0]*a[7]*a[9] + a[4]*a[1]*a[11] - a[4]*a[3]*a[9] - a[8]*a[1]*a[7] + a[8]*a[3]*a[5];
    inv[15] = a[0]*a[5]*a[10] - a[0]*a[6]*a[9] - a[4]*a[1]*a[10] + a[4]*a[2]*a[9] + a[8]*a[1]*a[6] - a[8]*a[2]*a[5];
    let det = a[0]*inv[0] + a[1]*inv[4] + a[2]*inv[8] + a[3]*inv[12];
    if !(det.abs() > 1.0e-300) || !det.is_finite() {
        return None;
    }
    let mut out = [[0.0f32; 4]; 4];
    for i in 0..16 {
        out[i / 4][i % 4] = (inv[i] / det) as f32;
    }
    if out.iter().flatten().all(|v| v.is_finite()) { Some(out) } else { None }
}

fn smoothstep(e0: f32, e1: f32, x: f32) -> f32 {
    let t = ((x - e0) / (e1 - e0)).clamp(0.0, 1.0);
    t * t * (3.0 - 2.0 * t)
}

/// How much of the ground band hot clear daylight allows: 0 at night, in rain, on wet ground,
/// under snow, under a closed deck, underground or underwater.
pub fn band_gate(w: &HeatWeather) -> f32 {
    if w.underwater || !(w.sun_y.is_finite()) {
        return 0.0;
    }
    let day = smoothstep(0.30, 0.60, w.sun_y);
    let dry = (1.0 - smoothstep(0.0, 0.04, w.rain.max(0.0))) * (1.0 - smoothstep(0.08, 0.30, w.wetness.max(0.0)));
    let no_snow = 1.0 - smoothstep(0.0, 0.01, w.snow.max(0.0));
    let clear = 1.0 - smoothstep(0.45, 0.85, w.cloud_cover.max(0.0));
    let open = 1.0 - smoothstep(0.0, 0.2, w.underground.max(0.0));
    let g = day * dry * no_snow * clear * open;
    if g.is_finite() { g } else { 0.0 }
}

/// The fires that heat the air, nearest first, as mask-shader pairs. Smoke-only kinds
/// (smoke, smoke stack, thrown dirt) carry no flame and are skipped.
pub fn select_sources(sources: &[FireSource], cam: [f32; 3], max_distance: f32) -> Vec<[[f32; 4]; 2]> {
    let mut out: Vec<(f32, [[f32; 4]; 2])> = Vec::new();
    for s in sources {
        if !s.pos_radius.iter().chain(s.params.iter()).all(|v| v.is_finite()) {
            continue;
        }
        let kind = s.params[3].floor() as i32;
        let smoulder = s.params[3] - s.params[3].floor() > 0.1;
        let (weight, height) = match kind {
            0 => (0.7, 2.5 + 3.0 * s.pos_radius[3]),
            1 => (1.0, 4.0 + 2.5 * s.pos_radius[3]),
            2 => (1.0, 6.0 + 3.0 * s.pos_radius[3]),
            _ => continue,
        };
        let strength = s.params[0].clamp(0.0, 1.0) * weight * if smoulder { 0.35 } else { 1.0 };
        if strength <= 0.01 {
            continue;
        }
        let d = [s.pos_radius[0] - cam[0], s.pos_radius[1] - cam[1], s.pos_radius[2] - cam[2]];
        let dist = (d[0] * d[0] + d[1] * d[1] + d[2] * d[2]).sqrt();
        if dist > max_distance + height {
            continue;
        }
        let wind = [s.wind[0], s.wind[2]];
        let lean = |v: f32| if v.is_finite() { (v * 0.3).clamp(-4.0, 4.0) } else { 0.0 };
        out.push((dist, [s.pos_radius, [strength, height.min(40.0), lean(wind[0]), lean(wind[1])]]));
    }
    out.sort_by(|a, b| a.0.total_cmp(&b.0));
    out.truncate(MAX_HEAT_SOURCES);
    out.into_iter().map(|(_, p)| p).collect()
}

pub struct HeatHaze {
    pipeline: wgpu::RenderPipeline,
    layout: wgpu::BindGroupLayout,
    uniform: wgpu::Buffer,
    mask: Option<(wgpu::Texture, wgpu::TextureView, (u32, u32))>,
    /// the mask was written this frame (the tonemap bends nothing otherwise)
    pub written: bool,
    /// anything to bend this frame (sources present or the band open)
    pub live: bool,
}

impl HeatHaze {
    pub fn new(device: &wgpu::Device) -> Self {
        let shader = device.create_shader_module(wgpu::ShaderModuleDescriptor {
            label: Some("wgr_heat_haze_mask_shader"),
            source: wgpu::ShaderSource::Wgsl(include_str!("heat_haze_mask.wgsl").into()),
        });
        let layout = device.create_bind_group_layout(&wgpu::BindGroupLayoutDescriptor {
            label: Some("wgr_heat_haze_mask_layout"),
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
            label: Some("wgr_heat_haze_mask_pl"),
            bind_group_layouts: &[Some(&layout)],
            immediate_size: 0,
        });
        let pipeline = device.create_render_pipeline(&wgpu::RenderPipelineDescriptor {
            label: Some("wgr_heat_haze_mask"),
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
                targets: &[Some(wgpu::ColorTargetState {
                    format: MASK_FORMAT,
                    blend: None,
                    write_mask: wgpu::ColorWrites::ALL,
                })],
                compilation_options: Default::default(),
            }),
            multiview_mask: None,
            cache: crate::pipeline_cache::get(device),
        });
        let uniform = device.create_buffer(&wgpu::BufferDescriptor {
            label: Some("wgr_heat_haze_mask_uniform"),
            size: std::mem::size_of::<MaskUniform>() as u64,
            usage: wgpu::BufferUsages::UNIFORM | wgpu::BufferUsages::COPY_DST,
            mapped_at_creation: false,
        });
        Self { pipeline, layout, uniform, mask: None, written: false, live: false }
    }

    /// The mask view (half render resolution), once allocated.
    pub fn mask_view(&self) -> Option<&wgpu::TextureView> {
        self.mask.as_ref().map(|(_, v, _)| v)
    }

    fn ensure_mask(&mut self, device: &wgpu::Device, render: (u32, u32)) {
        let size = (render.0.div_ceil(2).max(1), render.1.div_ceil(2).max(1));
        if self.mask.as_ref().is_some_and(|m| m.2 == size) {
            return;
        }
        let tex = device.create_texture(&wgpu::TextureDescriptor {
            label: Some("wgr_heat_haze_mask"),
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

    /// Write the mask from the world depth. `sources` from [`select_sources`], `band` from
    /// [`band_gate`] times the band gain.
    #[allow(clippy::too_many_arguments)]
    pub fn render_mask(
        &mut self,
        device: &wgpu::Device,
        queue: &wgpu::Queue,
        encoder: &mut wgpu::CommandEncoder,
        depth: &wgpu::TextureView,
        render: (u32, u32),
        inv_view_proj: [[f32; 4]; 4],
        cam_pos: [f32; 4],
        sources: &[[[f32; 4]; 2]],
        band: f32,
        fire_distance: f32,
        mirage: [f32; 4],
    ) {
        self.ensure_mask(device, render);
        let Some((_, target, _)) = self.mask.as_ref() else {
            return;
        };
        let mut u = MaskUniform::zeroed();
        u.inv_view_proj = inv_view_proj;
        let n = sources.len().min(MAX_HEAT_SOURCES);
        u.cam_pos = [cam_pos[0], cam_pos[1], cam_pos[2], n as f32];
        u.band = [band.max(0.0), 60.0, 2500.0, fire_distance.max(10.0)];
        u.mirage = mirage;
        for (i, s) in sources.iter().take(n).enumerate() {
            u.sources[2 * i] = s[0];
            u.sources[2 * i + 1] = s[1];
        }
        queue.write_buffer(&self.uniform, 0, bytemuck::bytes_of(&u));
        let bind = device.create_bind_group(&wgpu::BindGroupDescriptor {
            label: Some("wgr_heat_haze_mask_bind"),
            layout: &self.layout,
            entries: &[
                wgpu::BindGroupEntry { binding: 0, resource: self.uniform.as_entire_binding() },
                wgpu::BindGroupEntry { binding: 1, resource: wgpu::BindingResource::TextureView(depth) },
            ],
        });
        let mut pass = encoder.begin_render_pass(&wgpu::RenderPassDescriptor {
            label: Some("wgr_heat_haze_mask"),
            color_attachments: &[Some(wgpu::RenderPassColorAttachment {
                view: target,
                depth_slice: None,
                resolve_target: None,
                ops: wgpu::Operations { load: wgpu::LoadOp::Clear(wgpu::Color::BLACK), store: wgpu::StoreOp::Store },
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

#[cfg(test)]
mod tests {
    use super::*;

    fn src(kind: f32, pos: [f32; 3], intensity: f32) -> FireSource {
        let mut s = FireSource::default();
        s.pos_radius = [pos[0], pos[1], pos[2], 1.0];
        s.params = [intensity, 0.5, 0.0, kind];
        s
    }

    #[test]
    fn smoke_only_kinds_carry_no_heat_and_nearest_come_first() {
        let list = [src(3.0, [0.0, 0.0, 5.0], 1.0), src(1.0, [0.0, 0.0, 50.0], 1.0), src(2.0, [0.0, 0.0, 10.0], 1.0), src(5.0, [0.0, 0.0, 1.0], 1.0)];
        let s = select_sources(&list, [0.0; 3], 300.0);
        assert_eq!(s.len(), 2);
        assert_eq!(s[0][0][2], 10.0);
        assert_eq!(s[1][0][2], 50.0);
    }

    #[test]
    fn band_closes_at_night_in_rain_with_snow() {
        let day = HeatWeather { sun_y: 0.8, ..Default::default() };
        assert!(band_gate(&day) > 0.99);
        assert_eq!(band_gate(&HeatWeather { sun_y: -0.2, ..day }), 0.0);
        assert_eq!(band_gate(&HeatWeather { rain: 0.5, ..day }), 0.0);
        assert_eq!(band_gate(&HeatWeather { snow: 0.05, ..day }), 0.0);
        assert_eq!(band_gate(&HeatWeather { underwater: true, ..day }), 0.0);
    }

    #[test]
    fn mirage_gate_needs_hot_dry_daylight() {
        let day = HeatWeather { sun_y: 0.8, ..Default::default() };
        assert!(mirage_gate(&day) > 0.99);
        assert_eq!(mirage_gate(&HeatWeather { sun_y: -0.1, ..day }), 0.0);
        assert_eq!(mirage_gate(&HeatWeather { rain: 0.5, ..day }), 0.0);
        assert_eq!(mirage_gate(&HeatWeather { underwater: true, ..day }), 0.0);
    }

    #[test]
    fn invert4_round_trips() {
        let m = [[2.0, 0.0, 0.0, 0.0], [0.0, 3.0, 0.5, 0.0], [0.0, 0.0, 1.0, -1.0], [0.0, 0.0, 0.2, 0.0]];
        let i = invert4(&m).expect("invertible");
        for r in 0..4 {
            for c in 0..4 {
                let mut v = 0.0;
                for k in 0..4 {
                    v += m[k][r] * i[c][k];
                }
                assert!((v - if r == c { 1.0 } else { 0.0 }).abs() < 1.0e-5, "{r}{c} {v}");
            }
        }
    }

    #[test]
    fn mask_shader_validates() {
        let module = naga::front::wgsl::parse_str(include_str!("heat_haze_mask.wgsl")).expect("heat_haze_mask.wgsl parse");
        naga::valid::Validator::new(naga::valid::ValidationFlags::all(), naga::valid::Capabilities::all())
            .validate(&module)
            .expect("heat_haze_mask.wgsl validate");
    }
}
