//! FROXEL-FOG (visual-gap audit item 2): one froxel volume of lit mist and haze, sun-lit through
//! cloud, terrain and the cascade shadow map and lit by the local lights through their shadow
//! atlas. Default OFF; `WGR_FROXEL_FOG=1[,<mist density 1/m>[,<mist height m>[,<length m>[,<local gain>]]]]`.
//!
//! References (the development guidelines 1h): Godot 4 `volumetric_fog.glsl` / `volumetric_fog_process.glsl` (MIT,
//! the structure: inject with temporal reprojection, integrate, apply; the squared slice spread);
//! Hillaire 2015 "Physically based and unified volumetric rendering in Frostbite" (the energy-
//! conserving segment integral); Wronski 2014 "Volumetric fog" (AC4, the froxel idea). The god-ray
//! march (godrays.rs) and layered fog's light decoding are reused here; see froxel_fog.wgsl for the
//! split with the existing fog paths.

use crate::ffi::{WgrCameraShadow, WgrLight, WgrSky};
use crate::terrain::{TerrainConformParams, TerrainShadowMap};

pub const SLICES: u32 = 64;
const TILE: u32 = 8;
const MAX_LIGHTS: usize = 16;

#[derive(Clone, Copy, Debug, PartialEq)]
pub struct FroxelSettings {
    pub enabled: bool,
    /// Ground-mist extinction at the ground (1/m) in average weather; scaled by the aerosol load.
    pub mist_density: f32,
    /// Mist scale height above the terrain (m).
    pub mist_height: f32,
    /// Volume length along the ray (m). The god-ray march covers what lies beyond.
    pub length: f32,
    /// Multiplier on the local lights' in-scatter.
    pub local_gain: f32,
}

impl Default for FroxelSettings {
    fn default() -> Self {
        Self { enabled: false, mist_density: 0.0015, mist_height: 30.0, length: 160.0, local_gain: 1.0 }
    }
}

pub fn settings_from(value: Option<&str>) -> FroxelSettings {
    let mut s = FroxelSettings::default();
    let Some(v) = value else {
        return s;
    };
    let f: Vec<f32> = v.split(',').filter_map(|p| p.trim().parse::<f32>().ok()).collect();
    s.enabled = f.first().is_some_and(|v| *v != 0.0);
    if let Some(v) = f.get(1) {
        s.mist_density = v.clamp(0.0, 0.05);
    }
    if let Some(v) = f.get(2) {
        s.mist_height = v.clamp(1.0, 2000.0);
    }
    if let Some(v) = f.get(3) {
        s.length = v.clamp(20.0, 1000.0);
    }
    if let Some(v) = f.get(4) {
        s.local_gain = v.clamp(0.0, 20.0);
    }
    s
}

/// Mirrors `Froxel` in froxel_fog.wgsl.
#[repr(C)]
#[derive(Clone, Copy, bytemuck::Pod, bytemuck::Zeroable)]
struct Uniform {
    inv_view_proj: [[f32; 4]; 4],
    prev_view_proj: [[f32; 4]; 4],
    cam_pos: [f32; 4],
    prev_cam: [f32; 4],
    sun: [f32; 4],
    sun_color: [f32; 4],
    medium: [f32; 4],
    medium2: [f32; 4],
    volume: [f32; 4],
    cloud_map: [f32; 4],
    ctl: [f32; 4],
    terrain: [f32; 4],
    terrain_size: [f32; 4],
}

/// Everything one frame of the volume reads. All of it is owned elsewhere.
pub struct FroxelInputs<'a> {
    pub inv_view_proj: [[f32; 4]; 4],
    pub cam_pos: [f32; 4],
    pub csm: &'a WgrCameraShadow,
    pub terrain_shadow: &'a TerrainShadowMap,
    pub conform: &'a TerrainConformParams,
    pub sky: &'a WgrSky,
    pub godrays: crate::godrays::GodRaySettings,
    pub open_air: f32,
    pub cloud_map: [f32; 4],
    pub depth: &'a wgpu::TextureView,
    pub cloud: &'a wgpu::TextureView,
    pub terrain_mask: &'a wgpu::TextureView,
    pub csm_view: &'a wgpu::TextureView,
    pub heightmap: &'a wgpu::TextureView,
    pub sky_sh: &'a wgpu::Buffer,
    pub width: u32,
    pub height: u32,
}

struct Volume {
    dims: (u32, u32),
    light: [(wgpu::Texture, wgpu::TextureView); 2],
    integrated: (wgpu::Texture, wgpu::TextureView),
}

pub struct FroxelFog {
    pub settings: FroxelSettings,
    inject: wgpu::ComputePipeline,
    integrate: wgpu::ComputePipeline,
    apply: wgpu::RenderPipeline,
    inject_layout: wgpu::BindGroupLayout,
    integrate_layout: wgpu::BindGroupLayout,
    apply_layout: wgpu::BindGroupLayout,
    uniform: wgpu::Buffer,
    terrain_buf: wgpu::Buffer,
    csm_buf: wgpu::Buffer,
    lights_buf: wgpu::Buffer,
    light_count: u32,
    linear: wgpu::Sampler,
    compare: wgpu::Sampler,
    volume: Option<Volume>,
    frame: u32,
    // the previous frame's camera-relative view-projection and camera, for reprojection
    prev: Option<([[f32; 4]; 4], [f32; 3])>,
}

fn entry(binding: u32, visibility: wgpu::ShaderStages, ty: wgpu::BindingType) -> wgpu::BindGroupLayoutEntry {
    wgpu::BindGroupLayoutEntry { binding, visibility, ty, count: None }
}

fn uniform_ty() -> wgpu::BindingType {
    wgpu::BindingType::Buffer { ty: wgpu::BufferBindingType::Uniform, has_dynamic_offset: false, min_binding_size: None }
}

fn tex_ty(dim: wgpu::TextureViewDimension, sample_type: wgpu::TextureSampleType) -> wgpu::BindingType {
    wgpu::BindingType::Texture { sample_type, view_dimension: dim, multisampled: false }
}

fn storage3d() -> wgpu::BindingType {
    wgpu::BindingType::StorageTexture {
        access: wgpu::StorageTextureAccess::WriteOnly,
        format: wgpu::TextureFormat::Rgba16Float,
        view_dimension: wgpu::TextureViewDimension::D3,
    }
}

fn mat4_inverse(m: [[f32; 4]; 4]) -> [[f32; 4]; 4] {
    let d = glam::DMat4::from_cols_array_2d(&m.map(|c| c.map(f64::from))).inverse();
    d.as_mat4().to_cols_array_2d()
}

impl FroxelFog {
    pub fn new(device: &wgpu::Device, scene_format: wgpu::TextureFormat, scene_samples: u32, settings: FroxelSettings) -> Self {
        let module = device.create_shader_module(wgpu::ShaderModuleDescriptor {
            label: Some("wgr_froxel_fog"),
            source: wgpu::ShaderSource::Wgsl(include_str!("froxel_fog.wgsl").into()),
        });
        let c = wgpu::ShaderStages::COMPUTE;
        let f = wgpu::ShaderStages::FRAGMENT;
        let d2 = wgpu::TextureViewDimension::D2;
        let d3 = wgpu::TextureViewDimension::D3;
        let filt = wgpu::TextureSampleType::Float { filterable: true };
        let unfilt = wgpu::TextureSampleType::Float { filterable: false };
        let ro = |b| entry(b, c, wgpu::BindingType::Buffer {
            ty: wgpu::BufferBindingType::Storage { read_only: true },
            has_dynamic_offset: false,
            min_binding_size: None,
        });
        let inject_layout = device.create_bind_group_layout(&wgpu::BindGroupLayoutDescriptor {
            label: Some("wgr_froxel_inject_layout"),
            entries: &[
                entry(0, c, uniform_ty()),
                entry(1, c, tex_ty(d2, filt)),
                entry(2, c, wgpu::BindingType::Sampler(wgpu::SamplerBindingType::Filtering)),
                entry(3, c, tex_ty(d2, filt)),
                entry(4, c, uniform_ty()),
                entry(5, c, tex_ty(wgpu::TextureViewDimension::D2Array, wgpu::TextureSampleType::Depth)),
                entry(6, c, wgpu::BindingType::Sampler(wgpu::SamplerBindingType::Comparison)),
                entry(7, c, uniform_ty()),
                entry(8, c, tex_ty(d2, unfilt)),
                ro(9),
                ro(10),
                entry(11, c, tex_ty(d3, filt)),
                entry(12, c, storage3d()),
            ],
        });
        let integrate_layout = device.create_bind_group_layout(&wgpu::BindGroupLayoutDescriptor {
            label: Some("wgr_froxel_integrate_layout"),
            entries: &[entry(0, c, uniform_ty()), entry(13, c, tex_ty(d3, unfilt)), entry(14, c, storage3d())],
        });
        let apply_layout = device.create_bind_group_layout(&wgpu::BindGroupLayoutDescriptor {
            label: Some("wgr_froxel_apply_layout"),
            entries: &[
                entry(0, f, uniform_ty()),
                entry(2, f, wgpu::BindingType::Sampler(wgpu::SamplerBindingType::Filtering)),
                entry(15, f, tex_ty(d2, wgpu::TextureSampleType::Depth)),
                entry(16, f, tex_ty(d3, filt)),
            ],
        });
        let compute = |label: &str, layout: &wgpu::BindGroupLayout, entry_point: &str| {
            let pl = device.create_pipeline_layout(&wgpu::PipelineLayoutDescriptor {
                label: Some(label),
                bind_group_layouts: &[Some(layout)],
                immediate_size: 0,
            });
            device.create_compute_pipeline(&wgpu::ComputePipelineDescriptor {
                label: Some(label),
                layout: Some(&pl),
                module: &module,
                entry_point: Some(entry_point),
                compilation_options: Default::default(),
                cache: None,
            })
        };
        let inject = compute("wgr_froxel_inject", &inject_layout, "cs_inject");
        let integrate = compute("wgr_froxel_integrate", &integrate_layout, "cs_integrate");
        let apply_pl = device.create_pipeline_layout(&wgpu::PipelineLayoutDescriptor {
            label: Some("wgr_froxel_apply"),
            bind_group_layouts: &[Some(&apply_layout)],
            immediate_size: 0,
        });
        let apply = device.create_render_pipeline(&wgpu::RenderPipelineDescriptor {
            label: Some("wgr_froxel_apply"),
            layout: Some(&apply_pl),
            vertex: wgpu::VertexState {
                module: &module,
                entry_point: Some("vs_main"),
                buffers: &[],
                compilation_options: Default::default(),
            },
            primitive: wgpu::PrimitiveState::default(),
            depth_stencil: None,
            multisample: wgpu::MultisampleState { count: scene_samples, ..Default::default() },
            fragment: Some(wgpu::FragmentState {
                module: &module,
                entry_point: Some("fs_apply"),
                targets: &[Some(wgpu::ColorTargetState {
                    format: scene_format,
                    // dst = dst * T + S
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
            cache: None,
        });
        let buf = |label: &str, size: usize, usage: wgpu::BufferUsages| {
            device.create_buffer(&wgpu::BufferDescriptor {
                label: Some(label),
                size: size as u64,
                usage: usage | wgpu::BufferUsages::COPY_DST,
                mapped_at_creation: false,
            })
        };
        let uniform = buf("wgr_froxel_uniform", std::mem::size_of::<Uniform>(), wgpu::BufferUsages::UNIFORM);
        let terrain_buf = buf("wgr_froxel_terrain_shadow", std::mem::size_of::<TerrainShadowMap>(), wgpu::BufferUsages::UNIFORM);
        let csm_buf = buf("wgr_froxel_csm", std::mem::size_of::<WgrCameraShadow>(), wgpu::BufferUsages::UNIFORM);
        let lights_buf = buf("wgr_froxel_lights", MAX_LIGHTS * std::mem::size_of::<WgrLight>(), wgpu::BufferUsages::STORAGE);
        let linear = device.create_sampler(&wgpu::SamplerDescriptor {
            label: Some("wgr_froxel_linear"),
            address_mode_u: wgpu::AddressMode::ClampToEdge,
            address_mode_v: wgpu::AddressMode::ClampToEdge,
            address_mode_w: wgpu::AddressMode::ClampToEdge,
            mag_filter: wgpu::FilterMode::Linear,
            min_filter: wgpu::FilterMode::Linear,
            ..Default::default()
        });
        let compare = device.create_sampler(&wgpu::SamplerDescriptor {
            label: Some("wgr_froxel_compare"),
            compare: Some(wgpu::CompareFunction::LessEqual),
            mag_filter: wgpu::FilterMode::Linear,
            min_filter: wgpu::FilterMode::Linear,
            ..Default::default()
        });
        if settings.enabled {
            eprintln!("[wgr] froxel fog: {:?} (WGR_FROXEL_FOG)", settings);
        }
        Self {
            settings,
            inject,
            integrate,
            apply,
            inject_layout,
            integrate_layout,
            apply_layout,
            uniform,
            terrain_buf,
            csm_buf,
            lights_buf,
            light_count: 0,
            linear,
            compare,
            volume: None,
            frame: 0,
            prev: None,
        }
    }

    /// Re-read WGR_FROXEL_FOG (POSEIDON_SHOT_SETENV can flip it between shots of one launch).
    pub fn refresh(&mut self) {
        let s = settings_from(std::env::var("WGR_FROXEL_FOG").ok().as_deref());
        if s != self.settings {
            eprintln!("[wgr] froxel fog: {:?} (WGR_FROXEL_FOG)", s);
            self.settings = s;
            self.prev = None;
        }
    }

    /// The march start the god rays should use this frame (0 while off).
    pub fn length(&self) -> f32 {
        if self.settings.enabled { self.settings.length } else { 0.0 }
    }

    /// Same light packet and selection as the layered fog (layered_fog::local_lights).
    pub fn upload_local_lights(&mut self, queue: &wgpu::Queue, lights: &[WgrLight], cam_pos: [f32; 4]) {
        self.refresh();
        if !self.settings.enabled {
            self.light_count = 0;
            return;
        }
        let count = if cam_pos[3].is_finite() { cam_pos[3].clamp(0.0, 256.0) as usize } else { 0 };
        let mut selected = crate::layered_fog::local_lights(&lights[..lights.len().min(count)], cam_pos, self.settings.length);
        selected.truncate(MAX_LIGHTS);
        self.light_count = selected.len() as u32;
        if !selected.is_empty() {
            queue.write_buffer(&self.lights_buf, 0, bytemuck::cast_slice(&selected));
        }
    }

    /// Forget the history (camera cut, world switch).
    pub fn reset_history(&mut self) {
        self.prev = None;
    }

    fn ensure_volume(&mut self, device: &wgpu::Device, width: u32, height: u32) {
        let dims = (width.div_ceil(TILE).max(1), height.div_ceil(TILE).max(1));
        if self.volume.as_ref().is_some_and(|v| v.dims == dims) {
            return;
        }
        let make = |label: &str| {
            let t = device.create_texture(&wgpu::TextureDescriptor {
                label: Some(label),
                size: wgpu::Extent3d { width: dims.0, height: dims.1, depth_or_array_layers: SLICES },
                mip_level_count: 1,
                sample_count: 1,
                dimension: wgpu::TextureDimension::D3,
                format: wgpu::TextureFormat::Rgba16Float,
                usage: wgpu::TextureUsages::STORAGE_BINDING | wgpu::TextureUsages::TEXTURE_BINDING,
                view_formats: &[],
            });
            let v = t.create_view(&Default::default());
            (t, v)
        };
        self.volume = Some(Volume {
            dims,
            light: [make("wgr_froxel_light_a"), make("wgr_froxel_light_b")],
            integrated: make("wgr_froxel_integrated"),
        });
        self.prev = None;
    }

    /// Inject, integrate and apply into `scene` (the HDR target the god rays composite into,
    /// with the god rays already added so this volume's transmittance dims them correctly).
    pub fn render(
        &mut self,
        device: &wgpu::Device,
        queue: &wgpu::Queue,
        encoder: &mut wgpu::CommandEncoder,
        scene: &wgpu::TextureView,
        input: &FroxelInputs<'_>,
    ) {
        if !self.settings.enabled || input.width == 0 || input.height == 0 || input.open_air <= 0.001 {
            self.prev = None;
            return;
        }
        if !input.inv_view_proj.iter().flatten().chain(input.cam_pos.iter()).all(|v| v.is_finite()) {
            return;
        }
        self.ensure_volume(device, input.width, input.height);
        let Some(vol) = self.volume.as_ref() else {
            return;
        };
        let (w, h) = vol.dims;
        let sky = input.sky;
        let gs = input.godrays;
        let haze_on = gs.enabled && sky.control[0] != 0.0;
        let (haze_sigma, haze_height) = crate::godrays::aerosol_sigma(sky, gs.density_multiplier());
        let load = crate::godrays::aerosol_load(sky);
        let radiance = crate::godrays::sun_radiance(sky);
        let horizon = crate::godrays::sun_elevation_fade(sky.sun_dir[1]);
        // mist follows the weather: thin on a dry day, ~3x the base in fog
        let mist = self.settings.mist_density * (0.35 + 2.0 * load) * input.open_air;
        let cur = (input.inv_view_proj, [input.cam_pos[0], input.cam_pos[1], input.cam_pos[2]]);
        let (prev_vp, prev_cam, valid) = match self.prev {
            Some((vp, cam)) => (vp, cam, 1.0),
            None => ([[0.0; 4]; 4], cur.1, 0.0),
        };
        let a = self.settings.length;
        let u = Uniform {
            inv_view_proj: input.inv_view_proj,
            prev_view_proj: prev_vp,
            cam_pos: [cur.1[0], cur.1[1], cur.1[2], (self.frame % 1024) as f32],
            prev_cam: [prev_cam[0], prev_cam[1], prev_cam[2], valid],
            sun: [sky.sun_dir[0], sky.sun_dir[1], sky.sun_dir[2], horizon],
            sun_color: [
                radiance[0] * input.open_air,
                radiance[1] * input.open_air,
                radiance[2] * input.open_air,
                if haze_on { gs.intensity } else { 0.0 },
            ],
            medium: [if haze_on { haze_sigma } else { 0.0 }, haze_height, mist, self.settings.mist_height],
            medium2: [0.9, 0.35, gs.g, 1.0],
            volume: [a, w as f32, h as f32, SLICES as f32],
            cloud_map: input.cloud_map,
            ctl: [self.light_count as f32, gs.cloud_influence, self.settings.local_gain, 0.85],
            terrain: [input.conform.origin.x, input.conform.origin.y, input.conform.terrain_grid, input.conform.enabled],
            terrain_size: [input.conform.hm_width as f32, input.conform.hm_height as f32, 0.0, 0.0],
        };
        queue.write_buffer(&self.uniform, 0, bytemuck::bytes_of(&u));
        queue.write_buffer(&self.terrain_buf, 0, bytemuck::bytes_of(input.terrain_shadow));
        queue.write_buffer(&self.csm_buf, 0, bytemuck::bytes_of(input.csm));
        // camera-relative view-projection of THIS frame, for the next frame's reprojection
        self.prev = Some((mat4_inverse(input.inv_view_proj), cur.1));
        let ping = (self.frame & 1) as usize;
        self.frame = self.frame.wrapping_add(1);
        let (hist, out) = (&vol.light[1 - ping].1, &vol.light[ping].1);
        fn tv(b: u32, v: &wgpu::TextureView) -> wgpu::BindGroupEntry<'_> {
            wgpu::BindGroupEntry { binding: b, resource: wgpu::BindingResource::TextureView(v) }
        }
        fn bb(b: u32, v: &wgpu::Buffer) -> wgpu::BindGroupEntry<'_> {
            wgpu::BindGroupEntry { binding: b, resource: v.as_entire_binding() }
        }
        let inject_bind = device.create_bind_group(&wgpu::BindGroupDescriptor {
            label: Some("wgr_froxel_inject"),
            layout: &self.inject_layout,
            entries: &[
                bb(0, &self.uniform),
                tv(1, input.cloud),
                wgpu::BindGroupEntry { binding: 2, resource: wgpu::BindingResource::Sampler(&self.linear) },
                tv(3, input.terrain_mask),
                bb(4, &self.terrain_buf),
                tv(5, input.csm_view),
                wgpu::BindGroupEntry { binding: 6, resource: wgpu::BindingResource::Sampler(&self.compare) },
                bb(7, &self.csm_buf),
                tv(8, input.heightmap),
                bb(9, &self.lights_buf),
                bb(10, input.sky_sh),
                tv(11, hist),
                tv(12, out),
            ],
        });
        let integrate_bind = device.create_bind_group(&wgpu::BindGroupDescriptor {
            label: Some("wgr_froxel_integrate"),
            layout: &self.integrate_layout,
            entries: &[bb(0, &self.uniform), tv(13, out), tv(14, &vol.integrated.1)],
        });
        let apply_bind = device.create_bind_group(&wgpu::BindGroupDescriptor {
            label: Some("wgr_froxel_apply"),
            layout: &self.apply_layout,
            entries: &[
                bb(0, &self.uniform),
                wgpu::BindGroupEntry { binding: 2, resource: wgpu::BindingResource::Sampler(&self.linear) },
                tv(15, input.depth),
                tv(16, &vol.integrated.1),
            ],
        });
        encoder.push_debug_group("wgr_froxel_fog");
        {
            let mut pass = encoder.begin_compute_pass(&wgpu::ComputePassDescriptor { label: Some("wgr_froxel_fog"), timestamp_writes: None });
            pass.set_pipeline(&self.inject);
            pass.set_bind_group(0, &inject_bind, &[]);
            pass.dispatch_workgroups(w.div_ceil(8), h.div_ceil(8), SLICES);
            pass.set_pipeline(&self.integrate);
            pass.set_bind_group(0, &integrate_bind, &[]);
            pass.dispatch_workgroups(w.div_ceil(8), h.div_ceil(8), 1);
        }
        {
            let mut pass = encoder.begin_render_pass(&wgpu::RenderPassDescriptor {
                label: Some("wgr_froxel_apply"),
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
            pass.set_pipeline(&self.apply);
            pass.set_bind_group(0, &apply_bind, &[]);
            pass.draw(0..3, 0..1);
        }
        encoder.pop_debug_group();
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn froxel_fog_wgsl_validates() {
        let src = include_str!("froxel_fog.wgsl");
        let module = naga::front::wgsl::parse_str(src).unwrap_or_else(|e| panic!("froxel_fog.wgsl: {e}"));
        naga::valid::Validator::new(naga::valid::ValidationFlags::all(), naga::valid::Capabilities::all())
            .validate(&module)
            .unwrap_or_else(|e| panic!("froxel_fog.wgsl: {e:?}"));
    }

    #[test]
    fn uniform_is_two_mat4_and_eleven_vec4() {
        assert_eq!(std::mem::size_of::<Uniform>(), 2 * 64 + 11 * 16);
    }

    #[test]
    fn settings_default_off_and_parse() {
        assert!(!settings_from(None).enabled);
        assert!(!settings_from(Some("0")).enabled);
        let s = settings_from(Some("1,0.003,20,200,2"));
        assert!(s.enabled && s.mist_density == 0.003 && s.mist_height == 20.0 && s.length == 200.0 && s.local_gain == 2.0);
    }

    #[test]
    fn inverse_round_trips() {
        let m = glam::Mat4::perspective_rh(1.0, 1.7, 0.1, 100.0).to_cols_array_2d();
        let back = mat4_inverse(mat4_inverse(m));
        for (a, b) in m.iter().flatten().zip(back.iter().flatten()) {
            assert!((a - b).abs() < 1e-3);
        }
    }
}
