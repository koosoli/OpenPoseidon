//! VBS1R-THERMAL (WGR_THERMAL): a thermal imager view -- white hot or black hot.
//!
//! Two halves, at the two points of the frame where heat haze has its own:
//!  * [`Thermal::render_heat`] in the WORLD segment after the opaque world writes a half-resolution
//!    heat target from the world depth and the engine's heat state (thermal_heat.wgsl);
//!  * [`Thermal::render_display`] right after the tonemap draws the imager's picture over the frame
//!    from that heat, the HDR frame's colour (material) and the final depth (weapon, cockpit)
//!    (thermal_display.wgsl). The HUD is drawn after it.
//!
//! The heat state (bodies, hot spots, ambient, day) comes from the engine (Poseidon
//! World/Scene/ThermalModel.cpp) through `wgr_set_thermal`; with the view off neither pass runs and
//! nothing is allocated: zero cost and the normal picture byte for byte.
//!
//! Levers: WGR_THERMAL (default 1; 0 = the mode never shows), WGR_THERMAL_VIEW=1|2 (live: force
//! white / black hot for the dev panel and captures), WGR_THERMAL_NEAR (weapon distance, m).
//!
//! Ported idea from VBS1 Remastered (GPL-3.0-or-later, 4023860), see THIRD_PARTY_NOTICES.md.

use bytemuck::{Pod, Zeroable};

use crate::fire::FireSource;

pub const HEADER: usize = 8;
pub const BODY: usize = 16;
pub const SPOT: usize = 8;
pub const MAX_BODIES: usize = 96;
pub const MAX_SPOTS: usize = 128;
pub const MAX_FIRES: usize = 8;
pub const MAX_FLOATS: usize = HEADER + MAX_BODIES * BODY + MAX_SPOTS * SPOT;
pub const HEAT_FORMAT: wgpu::TextureFormat = wgpu::TextureFormat::Rg16Float;

pub fn enabled() -> bool {
    crate::tunables::tune_flag("WGR_THERMAL", true)
}

/// The engine's heat state for this frame (wgr_set_thermal).
#[derive(Default, Clone)]
pub struct ThermalScene {
    pub mode: u32,
    pub ambient: f32,
    pub day: f32,
    pub overcast: f32,
    pub bodies: Vec<[f32; BODY]>,
    pub spots: Vec<[f32; SPOT]>,
}

impl ThermalScene {
    pub fn set(&mut self, d: &[f32]) {
        self.bodies.clear();
        self.spots.clear();
        if d.len() < HEADER || !d[..HEADER].iter().all(|v| v.is_finite()) {
            self.mode = 0;
            return;
        }
        self.mode = d[0].clamp(0.0, 2.0) as u32;
        self.ambient = d[1].clamp(0.0, 1.0);
        self.day = d[2].clamp(0.0, 1.0);
        self.overcast = d[5].clamp(0.0, 1.0);
        let nb = (d[3].max(0.0) as usize).min(MAX_BODIES);
        let ns = (d[4].max(0.0) as usize).min(MAX_SPOTS);
        let mut o = HEADER;
        for _ in 0..nb {
            if o + BODY > d.len() {
                break;
            }
            let mut b = [0.0; BODY];
            b.copy_from_slice(&d[o..o + BODY]);
            if b.iter().all(|v| v.is_finite()) {
                self.bodies.push(b);
            }
            o += BODY;
        }
        o = HEADER + nb * BODY;
        for _ in 0..ns {
            if o + SPOT > d.len() {
                break;
            }
            let mut s = [0.0; SPOT];
            s.copy_from_slice(&d[o..o + SPOT]);
            if s.iter().all(|v| v.is_finite()) {
                self.spots.push(s);
            }
            o += SPOT;
        }
    }

    /// The view this frame: the engine's mode, or WGR_THERMAL_VIEW's (live), 0 when WGR_THERMAL=0.
    pub fn view_mode(&self) -> u32 {
        if !enabled() {
            return 0;
        }
        let forced = crate::tunables::tune("WGR_THERMAL_VIEW", 0.0);
        if forced.is_finite() && forced >= 0.5 {
            return if forced >= 1.5 { 2 } else { 1 };
        }
        self.mode.min(2)
    }
}

#[repr(C)]
#[derive(Clone, Copy, Pod, Zeroable)]
struct HeatUniform {
    inv_view_proj: [[f32; 4]; 4],
    counts: [f32; 4],
    env: [f32; 4],
    sun: [f32; 4],
    fires: [[f32; 4]; 2 * MAX_FIRES],
}

#[repr(C)]
#[derive(Clone, Copy, Pod, Zeroable)]
struct DisplayUniform {
    inv_view_proj: [[f32; 4]; 4],
    mode: [f32; 4],
    extra: [f32; 4],
    size: [f32; 4],
}

/// Pack the bodies and spots camera-relative (the shader's space) into the storage layout.
pub fn pack_things(scene: &ThermalScene, cam: [f32; 3]) -> Vec<[f32; 4]> {
    let mut out = Vec::with_capacity(scene.bodies.len() * 4 + scene.spots.len() * 2 + 1);
    for b in &scene.bodies {
        out.push([b[0] - cam[0], b[1] - cam[1], b[2] - cam[2], b[3]]);
        out.push([b[4], b[5], b[6], b[7]]);
        out.push([b[8], b[9], b[10], b[11]]);
        out.push([b[12], b[13], b[14], b[15]]);
    }
    for s in &scene.spots {
        out.push([s[0] - cam[0], s[1] - cam[1], s[2] - cam[2], s[3]]);
        out.push([s[4], 0.0, 0.0, 0.0]);
    }
    if out.is_empty() {
        out.push([0.0; 4]);
    }
    out
}

/// The flames that heat the picture, nearest first, camera-relative.
pub fn select_fires(sources: &[FireSource], cam: [f32; 3]) -> Vec<[[f32; 4]; 2]> {
    let mut v: Vec<(f32, [[f32; 4]; 2])> = Vec::new();
    for s in sources {
        if !s.pos_radius.iter().chain(s.params.iter()).all(|x| x.is_finite()) {
            continue;
        }
        let kind = s.params[3].floor() as i32;
        if !(0..=2).contains(&kind) {
            continue; // smoke-only kinds carry no flame
        }
        let strength = s.params[0].clamp(0.0, 1.0);
        if strength <= 0.01 {
            continue;
        }
        let d = [s.pos_radius[0] - cam[0], s.pos_radius[1] - cam[1], s.pos_radius[2] - cam[2]];
        let dist = (d[0] * d[0] + d[1] * d[1] + d[2] * d[2]).sqrt();
        v.push((dist, [[d[0], d[1], d[2], s.pos_radius[3].max(0.3)], [strength, 0.0, 0.0, 0.0]]));
    }
    v.sort_by(|a, b| a.0.total_cmp(&b.0));
    v.truncate(MAX_FIRES);
    v.into_iter().map(|(_, f)| f).collect()
}

fn fullscreen_pipeline(
    device: &wgpu::Device,
    label: &str,
    src: &str,
    fs: &str,
    layout: &wgpu::BindGroupLayout,
    format: wgpu::TextureFormat,
) -> wgpu::RenderPipeline {
    let shader = device.create_shader_module(wgpu::ShaderModuleDescriptor {
        label: Some(label),
        source: wgpu::ShaderSource::Wgsl(src.into()),
    });
    let pl = device.create_pipeline_layout(&wgpu::PipelineLayoutDescriptor {
        label: Some(label),
        bind_group_layouts: &[Some(layout)],
        immediate_size: 0,
    });
    device.create_render_pipeline(&wgpu::RenderPipelineDescriptor {
        label: Some(label),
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
            entry_point: Some(fs),
            targets: &[Some(wgpu::ColorTargetState { format, blend: None, write_mask: wgpu::ColorWrites::ALL })],
            compilation_options: Default::default(),
        }),
        multiview_mask: None,
        cache: crate::pipeline_cache::get(device),
    })
}

fn entry(binding: u32, ty: wgpu::BindingType) -> wgpu::BindGroupLayoutEntry {
    wgpu::BindGroupLayoutEntry { binding, visibility: wgpu::ShaderStages::FRAGMENT, ty, count: None }
}

fn uniform_ty() -> wgpu::BindingType {
    wgpu::BindingType::Buffer { ty: wgpu::BufferBindingType::Uniform, has_dynamic_offset: false, min_binding_size: None }
}

fn tex_ty(sample_type: wgpu::TextureSampleType) -> wgpu::BindingType {
    wgpu::BindingType::Texture { sample_type, view_dimension: wgpu::TextureViewDimension::D2, multisampled: false }
}

pub struct Thermal {
    heat_pipeline: wgpu::RenderPipeline,
    heat_layout: wgpu::BindGroupLayout,
    heat_uniform: wgpu::Buffer,
    things: wgpu::Buffer,
    things_cap: usize,
    display_pipeline: wgpu::RenderPipeline,
    display_layout: wgpu::BindGroupLayout,
    display_uniform: wgpu::Buffer,
    sampler: wgpu::Sampler,
    heat: Option<(wgpu::Texture, wgpu::TextureView, (u32, u32))>,
    srgb_target: bool,
    /// the heat target was written this frame (the display draws nothing otherwise)
    pub written: bool,
}

impl Thermal {
    pub fn new(device: &wgpu::Device, target_format: wgpu::TextureFormat) -> Self {
        let heat_layout = device.create_bind_group_layout(&wgpu::BindGroupLayoutDescriptor {
            label: Some("wgr_thermal_heat_layout"),
            entries: &[
                entry(0, uniform_ty()),
                entry(1, tex_ty(wgpu::TextureSampleType::Depth)),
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
        let heat_pipeline =
            fullscreen_pipeline(device, "wgr_thermal_heat", include_str!("thermal_heat.wgsl"), "fs_heat", &heat_layout, HEAT_FORMAT);
        let display_layout = device.create_bind_group_layout(&wgpu::BindGroupLayoutDescriptor {
            label: Some("wgr_thermal_display_layout"),
            entries: &[
                entry(0, uniform_ty()),
                entry(1, tex_ty(wgpu::TextureSampleType::Float { filterable: false })),
                entry(2, tex_ty(wgpu::TextureSampleType::Float { filterable: true })),
                entry(3, wgpu::BindingType::Sampler(wgpu::SamplerBindingType::Filtering)),
                entry(4, tex_ty(wgpu::TextureSampleType::Depth)),
                entry(5, tex_ty(wgpu::TextureSampleType::Float { filterable: false })),
            ],
        });
        let display_pipeline = fullscreen_pipeline(
            device,
            "wgr_thermal_display",
            include_str!("thermal_display.wgsl"),
            "fs_display",
            &display_layout,
            target_format,
        );
        let heat_uniform = device.create_buffer(&wgpu::BufferDescriptor {
            label: Some("wgr_thermal_heat_uniform"),
            size: std::mem::size_of::<HeatUniform>() as u64,
            usage: wgpu::BufferUsages::UNIFORM | wgpu::BufferUsages::COPY_DST,
            mapped_at_creation: false,
        });
        let display_uniform = device.create_buffer(&wgpu::BufferDescriptor {
            label: Some("wgr_thermal_display_uniform"),
            size: std::mem::size_of::<DisplayUniform>() as u64,
            usage: wgpu::BufferUsages::UNIFORM | wgpu::BufferUsages::COPY_DST,
            mapped_at_creation: false,
        });
        let things_cap = 64;
        let things = Self::things_buffer(device, things_cap);
        let sampler = device.create_sampler(&wgpu::SamplerDescriptor {
            label: Some("wgr_thermal_sampler"),
            address_mode_u: wgpu::AddressMode::ClampToEdge,
            address_mode_v: wgpu::AddressMode::ClampToEdge,
            mag_filter: wgpu::FilterMode::Linear,
            min_filter: wgpu::FilterMode::Linear,
            ..Default::default()
        });
        Self {
            heat_pipeline,
            heat_layout,
            heat_uniform,
            things,
            things_cap,
            display_pipeline,
            display_layout,
            display_uniform,
            sampler,
            heat: None,
            srgb_target: target_format.is_srgb(),
            written: false,
        }
    }

    fn things_buffer(device: &wgpu::Device, cap: usize) -> wgpu::Buffer {
        device.create_buffer(&wgpu::BufferDescriptor {
            label: Some("wgr_thermal_things"),
            size: (cap * 16) as u64,
            usage: wgpu::BufferUsages::STORAGE | wgpu::BufferUsages::COPY_DST,
            mapped_at_creation: false,
        })
    }

    fn ensure_heat(&mut self, device: &wgpu::Device, render: (u32, u32)) {
        let size = (render.0.div_ceil(2).max(1), render.1.div_ceil(2).max(1));
        if self.heat.as_ref().is_some_and(|h| h.2 == size) {
            return;
        }
        let tex = device.create_texture(&wgpu::TextureDescriptor {
            label: Some("wgr_thermal_heat"),
            size: wgpu::Extent3d { width: size.0, height: size.1, depth_or_array_layers: 1 },
            mip_level_count: 1,
            sample_count: 1,
            dimension: wgpu::TextureDimension::D2,
            format: HEAT_FORMAT,
            usage: wgpu::TextureUsages::RENDER_ATTACHMENT | wgpu::TextureUsages::TEXTURE_BINDING,
            view_formats: &[],
        });
        let view = tex.create_view(&wgpu::TextureViewDescriptor::default());
        self.heat = Some((tex, view, size));
    }

    /// Write the heat target from the world depth and the engine's heat state.
    #[allow(clippy::too_many_arguments)]
    pub fn render_heat(
        &mut self,
        device: &wgpu::Device,
        queue: &wgpu::Queue,
        encoder: &mut wgpu::CommandEncoder,
        depth: &wgpu::TextureView,
        render: (u32, u32),
        inv_view_proj: [[f32; 4]; 4],
        cam_pos: [f32; 3],
        sun_dir: [f32; 3],
        scene: &ThermalScene,
        fires: &[[[f32; 4]; 2]],
    ) {
        self.ensure_heat(device, render);
        let things = pack_things(scene, cam_pos);
        if things.len() > self.things_cap {
            self.things_cap = things.len().next_power_of_two();
            self.things = Self::things_buffer(device, self.things_cap);
        }
        queue.write_buffer(&self.things, 0, bytemuck::cast_slice(&things));
        let mut u = HeatUniform::zeroed();
        u.inv_view_proj = inv_view_proj;
        let nf = fires.len().min(MAX_FIRES);
        u.counts = [scene.bodies.len() as f32, scene.spots.len() as f32, nf as f32, 0.0];
        u.env = [scene.ambient, scene.day, scene.overcast, 0.0];
        let l = (sun_dir[0] * sun_dir[0] + sun_dir[1] * sun_dir[1] + sun_dir[2] * sun_dir[2]).sqrt();
        u.sun = if l > 1e-6 && l.is_finite() { [sun_dir[0] / l, sun_dir[1] / l, sun_dir[2] / l, 0.0] } else { [0.0, 1.0, 0.0, 0.0] };
        for (i, f) in fires.iter().take(nf).enumerate() {
            u.fires[2 * i] = f[0];
            u.fires[2 * i + 1] = f[1];
        }
        queue.write_buffer(&self.heat_uniform, 0, bytemuck::bytes_of(&u));
        let Some((_, target, _)) = self.heat.as_ref() else {
            return;
        };
        let bind = device.create_bind_group(&wgpu::BindGroupDescriptor {
            label: Some("wgr_thermal_heat_bind"),
            layout: &self.heat_layout,
            entries: &[
                wgpu::BindGroupEntry { binding: 0, resource: self.heat_uniform.as_entire_binding() },
                wgpu::BindGroupEntry { binding: 1, resource: wgpu::BindingResource::TextureView(depth) },
                wgpu::BindGroupEntry { binding: 2, resource: self.things.as_entire_binding() },
            ],
        });
        let mut pass = encoder.begin_render_pass(&wgpu::RenderPassDescriptor {
            label: Some("wgr_thermal_heat"),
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
        pass.set_pipeline(&self.heat_pipeline);
        pass.set_bind_group(0, &bind, &[]);
        pass.draw(0..3, 0..1);
        drop(pass);
        self.written = true;
    }

    /// Draw the imager's picture over `dst` (the tonemapped frame).
    #[allow(clippy::too_many_arguments)]
    pub fn render_display(
        &mut self,
        device: &wgpu::Device,
        queue: &wgpu::Queue,
        encoder: &mut wgpu::CommandEncoder,
        dst: &wgpu::TextureView,
        output: (u32, u32),
        hdr: &wgpu::TextureView,
        final_depth: &wgpu::TextureView,
        exposure_scale: &wgpu::TextureView,
        inv_view_proj: [[f32; 4]; 4],
        mode: u32,
        scene: &ThermalScene,
        time: f32,
        exposure: f32,
    ) {
        if !self.written {
            return;
        }
        let Some((_, heat_view, size)) = self.heat.as_ref() else {
            return;
        };
        let u = DisplayUniform {
            inv_view_proj,
            mode: [mode as f32, scene.ambient, scene.day, if time.is_finite() { time % 4096.0 } else { 0.0 }],
            extra: [
                crate::tunables::tune_nonneg("WGR_THERMAL_NEAR", 2.0).clamp(0.0, 20.0),
                if exposure.is_finite() && exposure > 0.0 { exposure } else { 1.0 },
                if self.srgb_target { 1.0 } else { 0.0 },
                0.0,
            ],
            size: [
                1.0 / size.0.max(1) as f32,
                1.0 / size.1.max(1) as f32,
                1.0 / output.0.max(1) as f32,
                1.0 / output.1.max(1) as f32,
            ],
        };
        queue.write_buffer(&self.display_uniform, 0, bytemuck::bytes_of(&u));
        let bind = device.create_bind_group(&wgpu::BindGroupDescriptor {
            label: Some("wgr_thermal_display_bind"),
            layout: &self.display_layout,
            entries: &[
                wgpu::BindGroupEntry { binding: 0, resource: self.display_uniform.as_entire_binding() },
                wgpu::BindGroupEntry { binding: 1, resource: wgpu::BindingResource::TextureView(hdr) },
                wgpu::BindGroupEntry { binding: 2, resource: wgpu::BindingResource::TextureView(heat_view) },
                wgpu::BindGroupEntry { binding: 3, resource: wgpu::BindingResource::Sampler(&self.sampler) },
                wgpu::BindGroupEntry { binding: 4, resource: wgpu::BindingResource::TextureView(final_depth) },
                wgpu::BindGroupEntry { binding: 5, resource: wgpu::BindingResource::TextureView(exposure_scale) },
            ],
        });
        let mut pass = encoder.begin_render_pass(&wgpu::RenderPassDescriptor {
            label: Some("wgr_thermal_display"),
            color_attachments: &[Some(wgpu::RenderPassColorAttachment {
                view: dst,
                depth_slice: None,
                resolve_target: None,
                ops: wgpu::Operations { load: wgpu::LoadOp::Load, store: wgpu::StoreOp::Store },
            })],
            depth_stencil_attachment: None,
            timestamp_writes: None,
            occlusion_query_set: None,
            multiview_mask: None,
        });
        pass.set_pipeline(&self.display_pipeline);
        pass.set_bind_group(0, &bind, &[]);
        pass.draw(0..3, 0..1);
        drop(pass);
        self.written = false;
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn validate(src: &str, name: &str) {
        let module = naga::front::wgsl::parse_str(src).unwrap_or_else(|e| panic!("{name} parse: {}", e.emit_to_string(src)));
        naga::valid::Validator::new(naga::valid::ValidationFlags::all(), naga::valid::Capabilities::all())
            .validate(&module)
            .unwrap_or_else(|e| panic!("{name} validate: {e:?}"));
    }

    #[test]
    fn thermal_shaders_validate() {
        validate(include_str!("thermal_heat.wgsl"), "thermal_heat.wgsl");
        validate(include_str!("thermal_display.wgsl"), "thermal_display.wgsl");
    }

    #[test]
    fn scene_parses_header_bodies_and_spots() {
        let mut d = vec![1.0, 0.4, 1.0, 1.0, 1.0, 0.2, 0.0, 0.0];
        d.extend_from_slice(&[10.0, 2.0, 30.0, 0.8, 0.3, 0.0, 0.0, 0.0, 0.0, 0.9, 0.0, 0.0, 0.0, 0.0, 0.3, 0.0]);
        d.extend_from_slice(&[10.0, 3.6, 30.0, 0.32, 0.2, 0.0, 0.0, 0.0]);
        let mut s = ThermalScene::default();
        s.set(&d);
        assert_eq!(s.mode, 1);
        assert_eq!(s.bodies.len(), 1);
        assert_eq!(s.spots.len(), 1);
        let packed = pack_things(&s, [10.0, 0.0, 30.0]);
        assert_eq!(packed.len(), 6);
        assert_eq!(packed[0], [0.0, 2.0, 0.0, 0.8]);
        assert_eq!(packed[4], [0.0, 3.6, 0.0, 0.32]);
        s.set(&[]);
        assert_eq!(s.mode, 0);
        assert!(s.bodies.is_empty());
    }
}
