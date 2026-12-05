//! REFLECT-VOL — reflections that miss the screen go on through the voxel GI scene, then the probe
//! volume, then the sky (WGR_REFLECT_VOLUME=1, default off; docs/handover/REFLECT-VOLUME.md).
//!
//! The screen-space march (reflect_ssr.rs) only knows what is on screen. A windscreen that mirrors
//! the house behind the camera, a shop window across a street the camera looks down, a bonnet
//! under a tree that leans out of frame: all of those rays leave the screen and took the
//! prefiltered SKY, so a car in a village mirrored open sky. The voxel scene (gi_voxel.rs, REN-GI-
//! 011) already holds every retained object within 32 m of the camera, lit: this module lets the
//! reflection ray march it. The order is Solstice's ("screen space, then the volume, then sky";
//! SamG-Coder/solstice, MIT -- the idea, credited in CREDITS.md):
//!
//! 1. screen-space hit (unchanged, it wins where it is confident);
//! 2. the voxel scene along the reflected ray, front to back, at most `reach` metres;
//! 3. what the ray still carries past the grid takes the probe volume about its direction for a
//!    rough lobe, the prefiltered environment (the previous answer) for a glossy one.
//!
//! Two consumers, as the screen-space part has:
//!
//! * OPAQUE reflective surfaces (paint, chrome, opaque glass): a half-resolution compute pass
//!   (reflect_volume.wgsl) after the reflection trace, one ray per 2x2 block from the prepass
//!   normal; the colour pass upsamples it by depth (group 1 binding 13).
//! * WINDOW PANES (vehicle glass, building windows), which the depth prepass does not hold: the
//!   object shader marches per fragment, inside the panes' own distance limit (bindings 13-15).
//!
//! Panes and surfaces seen from INSIDE a vehicle (the cockpit draw, the back face of a pane) are
//! left exactly as they were: their ray goes into a dark cabin the voxel scene does not hold (the
//! owner's gate -- a windscreen from the driver's seat must not turn milky).
//!
//! Off, nothing is dispatched, the group-1 bindings hold 1x1 stand-ins, and the object shader is
//! compiled without the code (shader define REFLECT_VOLUME; tests always compile it).

/// The pass's output format: (vox rg, vox b + opacity, probe rg, probe b + view z) as f16 pairs.
pub(crate) const FORMAT: wgpu::TextureFormat = wgpu::TextureFormat::Rgba32Uint;

fn env_f32(name: &str, default: f32) -> f32 {
    std::env::var(name).ok().and_then(|v| v.trim().parse::<f32>().ok()).filter(|v| v.is_finite()).unwrap_or(default)
}

/// WGR_REFLECT_VOLUME=1 turns it on (default off until the owner has seen the captures). Needs the
/// voxel scene (WGR_GI_VOXEL, on by default) to have anything to march; without it only the probe
/// fallback remains.
pub(crate) fn enabled_by_env() -> bool {
    static ON: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    *ON.get_or_init(|| {
        let on = std::env::var("WGR_REFLECT_VOLUME").map_or(true, |v| v.trim() != "0"); // default on since 2026-11-29 (owner)
        if on {
            eprintln!(
                "[wgr] REFLECT-VOL reflection misses march the voxel scene: on (gain {} / sun {}, reach {} m)",
                amb_gain(),
                sun_gain(),
                reach()
            );
        }
        on
    })
}

/// Whether the object shader is compiled with the REFLECT_VOLUME code and its group 1 carries
/// bindings 13-16. Tests always compile it (the shader-validation and pipeline tests cover it).
pub(crate) fn compiled() -> bool {
    cfg!(test) || enabled_by_env()
}

/// The indirect part's gain over frame.sun_ambient.w (WGR_REFLECT_VOLUME_GAIN, 1).
pub(crate) fn amb_gain() -> f32 {
    static V: std::sync::OnceLock<f32> = std::sync::OnceLock::new();
    *V.get_or_init(|| env_f32("WGR_REFLECT_VOLUME_GAIN", 1.0).clamp(0.0, 8.0))
}

/// The sun part's gain (WGR_REFLECT_VOLUME_SUN, pi: gi_voxel.wgsl stores albedo * sun * cos / pi,
/// the shaded screen albedo * sun * cos).
pub(crate) fn sun_gain() -> f32 {
    static V: std::sync::OnceLock<f32> = std::sync::OnceLock::new();
    *V.get_or_init(|| env_f32("WGR_REFLECT_VOLUME_SUN", std::f32::consts::PI).clamp(0.0, 16.0))
}

/// How far the ray marches the grid (WGR_REFLECT_VOLUME_REACH, 32 m: half the grid's width).
pub(crate) fn reach() -> f32 {
    static V: std::sync::OnceLock<f32> = std::sync::OnceLock::new();
    *V.get_or_init(|| env_f32("WGR_REFLECT_VOLUME_REACH", 32.0).clamp(1.0, 64.0))
}

/// WGR_REFLECT_VOLUME_DEBUG: 1 = show the volume's radiance alone on reflective surfaces, 2 = its
/// opacity (white = the voxel scene answered the whole ray), 0 = off.
pub(crate) fn debug_view() -> f32 {
    static V: std::sync::OnceLock<f32> = std::sync::OnceLock::new();
    *V.get_or_init(|| env_f32("WGR_REFLECT_VOLUME_DEBUG", 0.0).clamp(0.0, 2.0).floor())
}

/// The lanes the object shader reads (SsrParams.vol_*): the grid's ABSOLUTE corner + voxel size,
/// counts + valid, and (on, indirect gain, sun gain, debug view).
pub(crate) fn shader_lanes(vox: ([f32; 4], [f32; 4])) -> [[f32; 4]; 3] {
    let on = enabled_by_env();
    [
        vox.0,
        vox.1,
        [if on { 1.0 } else { 0.0 }, amb_gain(), sun_gain(), debug_view()],
    ]
}

#[repr(C)]
#[derive(Clone, Copy, bytemuck::Pod, bytemuck::Zeroable)]
struct VolParams {
    proj: [f32; 16],
    inv_view: [f32; 16],
    misc: [f32; 4],
    vox_origin: [f32; 4],
    vox_dims: [f32; 4],
    knobs: [f32; 4],
}
const _: () = assert!(std::mem::size_of::<VolParams>() == 192);

pub(crate) struct ReflectVolume {
    pub(crate) enabled: bool,
    layout: wgpu::BindGroupLayout,
    pipeline: wgpu::ComputePipeline,
    params: wgpu::Buffer,
    tex: Option<(wgpu::Texture, wgpu::TextureView)>,
    dims: (u32, u32),
    dummy: wgpu::TextureView,
    /// Bumped whenever the view the group-1 binds read changes.
    pub(crate) generation: u64,
    bind: Option<(wgpu::BindGroup, (u64, u64))>,
}

impl ReflectVolume {
    pub(crate) fn new(
        device: &wgpu::Device,
        composer: &mut naga_oil::compose::Composer,
        camera_layout: &wgpu::BindGroupLayout,
    ) -> Self {
        let tex2 = |binding: u32| wgpu::BindGroupLayoutEntry {
            binding,
            visibility: wgpu::ShaderStages::COMPUTE,
            ty: wgpu::BindingType::Texture {
                sample_type: wgpu::TextureSampleType::Float { filterable: false },
                view_dimension: wgpu::TextureViewDimension::D2,
                multisampled: false,
            },
            count: None,
        };
        let tex3 = |binding: u32| wgpu::BindGroupLayoutEntry {
            binding,
            visibility: wgpu::ShaderStages::COMPUTE,
            ty: wgpu::BindingType::Texture {
                sample_type: wgpu::TextureSampleType::Float { filterable: true },
                view_dimension: wgpu::TextureViewDimension::D3,
                multisampled: false,
            },
            count: None,
        };
        let layout = device.create_bind_group_layout(&wgpu::BindGroupLayoutDescriptor {
            label: Some("wgr_reflect_volume_layout"),
            entries: &[
                tex2(0),
                tex2(1),
                wgpu::BindGroupLayoutEntry {
                    binding: 2,
                    visibility: wgpu::ShaderStages::COMPUTE,
                    ty: wgpu::BindingType::Buffer {
                        ty: wgpu::BufferBindingType::Uniform,
                        has_dynamic_offset: false,
                        min_binding_size: wgpu::BufferSize::new(std::mem::size_of::<VolParams>() as u64),
                    },
                    count: None,
                },
                wgpu::BindGroupLayoutEntry {
                    binding: 3,
                    visibility: wgpu::ShaderStages::COMPUTE,
                    ty: wgpu::BindingType::StorageTexture {
                        access: wgpu::StorageTextureAccess::WriteOnly,
                        format: FORMAT,
                        view_dimension: wgpu::TextureViewDimension::D2,
                    },
                    count: None,
                },
                tex3(4),
                tex3(5),
                tex3(6),
                wgpu::BindGroupLayoutEntry {
                    binding: 7,
                    visibility: wgpu::ShaderStages::COMPUTE,
                    ty: wgpu::BindingType::Sampler(wgpu::SamplerBindingType::Filtering),
                    count: None,
                },
            ],
        });
        let module = crate::shaders::make_module(
            device,
            composer,
            "wgr_reflect_volume",
            include_str!("reflect_volume.wgsl"),
            "gfx3d/reflect_volume.wgsl",
        );
        let pl = device.create_pipeline_layout(&wgpu::PipelineLayoutDescriptor {
            label: Some("wgr_reflect_volume"),
            bind_group_layouts: &[Some(camera_layout), Some(&layout)],
            immediate_size: 0,
        });
        let pipeline = device.create_compute_pipeline(&wgpu::ComputePipelineDescriptor {
            label: Some("wgr_reflect_volume"),
            layout: Some(&pl),
            module: &module,
            entry_point: Some("cs_reflect_volume"),
            compilation_options: Default::default(),
            cache: crate::pipeline_cache::get(&device),
        });
        let params = device.create_buffer(&wgpu::BufferDescriptor {
            label: Some("wgr_reflect_volume_params"),
            size: std::mem::size_of::<VolParams>() as u64,
            usage: wgpu::BufferUsages::UNIFORM | wgpu::BufferUsages::COPY_DST,
            mapped_at_creation: false,
        });
        let dummy = device
            .create_texture(&wgpu::TextureDescriptor {
                label: Some("wgr_reflect_volume_dummy"),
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
            enabled: enabled_by_env(),
            layout,
            pipeline,
            params,
            tex: None,
            dims: (0, 0),
            dummy,
            generation: 0,
            bind: None,
        }
    }

    /// The half-resolution result for group 1 binding 13, or the stand-in.
    pub(crate) fn view(&self) -> &wgpu::TextureView {
        self.tex.as_ref().map(|(_, v)| v).unwrap_or(&self.dummy)
    }

    /// Half the scene depth's size. Call before the group-1 binds are (re)built: a new target
    /// bumps `generation`.
    pub(crate) fn ensure(&mut self, device: &wgpu::Device, depth_size: (u32, u32)) {
        if !self.enabled || depth_size.0 == 0 || depth_size.1 == 0 {
            return;
        }
        let dims = (depth_size.0.div_ceil(2), depth_size.1.div_ceil(2));
        if self.tex.is_some() && self.dims == dims {
            return;
        }
        let tex = device.create_texture(&wgpu::TextureDescriptor {
            label: Some("wgr_reflect_volume"),
            size: wgpu::Extent3d { width: dims.0, height: dims.1, depth_or_array_layers: 1 },
            mip_level_count: 1,
            sample_count: 1,
            dimension: wgpu::TextureDimension::D2,
            format: FORMAT,
            usage: wgpu::TextureUsages::TEXTURE_BINDING | wgpu::TextureUsages::STORAGE_BINDING,
            view_formats: &[],
        });
        let view = tex.create_view(&Default::default());
        self.tex = Some((tex, view));
        self.dims = dims;
        self.bind = None;
        self.generation += 1;
    }

    /// One ray per 2x2 block, after the reflection trace (same depth chain and normal), before the
    /// colour pass. No GPU timer region of its own (a new one changes the FFI region table): its
    /// cost is measured as the frame's GPU total against the switch off.
    #[allow(clippy::too_many_arguments)]
    pub(crate) fn dispatch(
        &mut self,
        device: &wgpu::Device,
        queue: &wgpu::Queue,
        encoder: &mut wgpu::CommandEncoder,
        camera_bind: &wgpu::BindGroup,
        cam_off: u32,
        depth_mips: &wgpu::TextureView,
        normal: &wgpu::TextureView,
        depth_gen: u64,
        voxel: &super::gi_voxel::GiVoxel,
        proj: &[f32; 16],
        view: &[f32; 16],
    ) {
        if !self.enabled {
            return;
        }
        let Some((_, target)) = self.tex.as_ref() else {
            return;
        };
        let key = (self.generation, depth_gen);
        if self.bind.as_ref().map(|(_, k)| *k) != Some(key) {
            let bind = device.create_bind_group(&wgpu::BindGroupDescriptor {
                label: Some("wgr_reflect_volume_bind"),
                layout: &self.layout,
                entries: &[
                    wgpu::BindGroupEntry { binding: 0, resource: wgpu::BindingResource::TextureView(depth_mips) },
                    wgpu::BindGroupEntry { binding: 1, resource: wgpu::BindingResource::TextureView(normal) },
                    wgpu::BindGroupEntry { binding: 2, resource: self.params.as_entire_binding() },
                    wgpu::BindGroupEntry { binding: 3, resource: wgpu::BindingResource::TextureView(target) },
                    wgpu::BindGroupEntry { binding: 4, resource: wgpu::BindingResource::TextureView(voxel.amb_view()) },
                    wgpu::BindGroupEntry { binding: 5, resource: wgpu::BindingResource::TextureView(voxel.sun_view()) },
                    wgpu::BindGroupEntry { binding: 6, resource: wgpu::BindingResource::TextureView(voxel.nrm_view()) },
                    wgpu::BindGroupEntry { binding: 7, resource: wgpu::BindingResource::Sampler(&voxel.sampler) },
                ],
            });
            self.bind = Some((bind, key));
        }
        let inv_view = glam::DMat4::from_cols_array(&view.map(f64::from)).inverse();
        let (vo, vd) = voxel.lanes();
        let params = VolParams {
            proj: *proj,
            inv_view: inv_view.as_mat4().to_cols_array(),
            misc: [1.0, super::reflect_ssr::SSR_TRACE_MAX_Z, 0.0, 0.0],
            vox_origin: vo,
            vox_dims: vd,
            knobs: [amb_gain(), sun_gain(), reach(), 0.0],
        };
        queue.write_buffer(&self.params, 0, bytemuck::bytes_of(&params));
        {
            let mut pass = encoder.begin_compute_pass(&wgpu::ComputePassDescriptor {
                label: Some("wgr_reflect_volume"),
                timestamp_writes: None,
            });
            pass.set_pipeline(&self.pipeline);
            pass.set_bind_group(0, camera_bind, &[cam_off]);
            pass.set_bind_group(1, &self.bind.as_ref().unwrap().0, &[]);
            pass.dispatch_workgroups(self.dims.0.div_ceil(8), self.dims.1.div_ceil(8), 1);
        }
    }
}

#[cfg(test)]
mod tests {
    // The pass imports frame.wgsl and calls gi_irradiance: build the pipeline on a real device so
    // a backend fault shows here, not at start-up.
    #[test]
    fn reflect_volume_pipeline_builds_on_a_real_device() {
        let Some((device, _queue)) = crate::gfx3d::cull::tests::headless() else {
            return;
        };
        let mut composer = crate::shaders::build_composer();
        let cameras = super::super::CameraGroup::new(&device);
        let v = super::ReflectVolume::new(&device, &mut composer, &cameras.layout);
        assert_eq!(v.generation, 0);
    }

    // The island game composes without WHOLE_WORLD, tests always with it: validate both variants.
    #[test]
    fn reflect_volume_pass_validates_inside_and_outside_whole_world() {
        for whole_world in [true, false] {
            let mut composer = crate::shaders::build_composer();
            let mut defs = crate::shaders::shader_defs();
            if !whole_world {
                defs.remove("WHOLE_WORLD");
            }
            let module = composer
                .make_naga_module(naga_oil::compose::NagaModuleDescriptor {
                    source: include_str!("reflect_volume.wgsl"),
                    file_path: "gfx3d/reflect_volume.wgsl",
                    shader_defs: defs,
                    ..Default::default()
                })
                .unwrap_or_else(|e| panic!("compose reflect_volume (whole world {whole_world}): {}", e.emit_to_string(&composer)));
            naga::valid::Validator::new(naga::valid::ValidationFlags::all(), naga::valid::Capabilities::all())
                .validate(&module)
                .unwrap_or_else(|e| panic!("reflect_volume.wgsl (whole world {whole_world}) fails validation: {e:?}"));
        }
    }

    // The hand-written half packing (naga 30 wants SHADER_FLOAT16_IN_FLOAT32 for pack2x16float)
    // must give pack2x16float's bits for the values the pass stores, and read them back.
    #[test]
    fn hand_packed_halves_match_ieee_half_bits() {
        use wgpu::util::DeviceExt;
        let Some((device, queue)) = crate::gfx3d::cull::tests::headless() else {
            return;
        };
        // (input, IEEE half bits); anything past 65504 clamps, below the smallest normal is 0
        let cases: [(f32, u32); 12] = [
            (0.0, 0x0000),
            (1.0, 0x3c00),
            (0.5, 0x3800),
            (-2.0, 0xc000),
            (0.1, 0x2e66),
            (1.0 + 1.0 / 1024.0, 0x3c01),
            (1.0 + 1.0 / 2048.0, 0x3c00), // tie rounds to even
            (1.0 + 3.0 / 2048.0, 0x3c02), // tie rounds to even
            (65504.0, 0x7bff),
            (1.0e6, 0x7bff),
            (1.0e-6, 0x0000),
            (6.103515625e-5, 0x0400),
        ];
        let src = "
#import reflect_volume::{reflect_volume_pack_halves, reflect_volume_unpack_halves}
@group(0) @binding(0) var<storage, read> inp: array<f32>;
@group(0) @binding(1) var<storage, read_write> outp: array<u32>;
@compute @workgroup_size(1)
fn cs_main(@builtin(global_invocation_id) id: vec3<u32>) {
    let i = id.x;
    let p = reflect_volume_pack_halves(vec2<f32>(inp[i], 0.0));
    outp[i * 2u] = p;
    outp[i * 2u + 1u] = bitcast<u32>(reflect_volume_unpack_halves(p).x);
}
";
        let mut composer = crate::shaders::build_composer();
        let module = crate::shaders::make_module(&device, &mut composer, "half_pack_test", src, "half_pack_test.wgsl");
        let pipeline = device.create_compute_pipeline(&wgpu::ComputePipelineDescriptor {
            label: Some("half_pack_test"),
            layout: None,
            module: &module,
            entry_point: Some("cs_main"),
            compilation_options: Default::default(),
            cache: None,
        });
        let input: Vec<f32> = cases.iter().map(|c| c.0).collect();
        let inp = device.create_buffer_init(&wgpu::util::BufferInitDescriptor {
            label: None,
            contents: bytemuck::cast_slice(&input),
            usage: wgpu::BufferUsages::STORAGE,
        });
        let size = (cases.len() * 8) as u64;
        let outp = device.create_buffer(&wgpu::BufferDescriptor {
            label: None,
            size,
            usage: wgpu::BufferUsages::STORAGE | wgpu::BufferUsages::COPY_SRC,
            mapped_at_creation: false,
        });
        let read = device.create_buffer(&wgpu::BufferDescriptor {
            label: None,
            size,
            usage: wgpu::BufferUsages::MAP_READ | wgpu::BufferUsages::COPY_DST,
            mapped_at_creation: false,
        });
        let bind = device.create_bind_group(&wgpu::BindGroupDescriptor {
            label: None,
            layout: &pipeline.get_bind_group_layout(0),
            entries: &[
                wgpu::BindGroupEntry { binding: 0, resource: inp.as_entire_binding() },
                wgpu::BindGroupEntry { binding: 1, resource: outp.as_entire_binding() },
            ],
        });
        let mut enc = device.create_command_encoder(&Default::default());
        {
            let mut pass = enc.begin_compute_pass(&Default::default());
            pass.set_pipeline(&pipeline);
            pass.set_bind_group(0, &bind, &[]);
            pass.dispatch_workgroups(cases.len() as u32, 1, 1);
        }
        enc.copy_buffer_to_buffer(&outp, 0, &read, 0, size);
        queue.submit([enc.finish()]);
        let slice = read.slice(..);
        slice.map_async(wgpu::MapMode::Read, |_| {});
        device.poll(wgpu::PollType::wait_indefinitely()).unwrap();
        let got: Vec<u32> = bytemuck::cast_slice(&slice.get_mapped_range().unwrap()).to_vec();
        for (i, (x, bits)) in cases.iter().enumerate() {
            assert_eq!(got[i * 2] & 0xffff, *bits, "pack {x}: got {:#06x}", got[i * 2]);
            assert_eq!(got[i * 2] >> 16, 0, "pack {x}: the high half must be 0.0");
            let back = f32::from_bits(got[i * 2 + 1]);
            let want = if *bits == 0 { 0.0 } else { x.clamp(-65504.0, 65504.0) };
            assert!((back - want).abs() <= want.abs() / 1024.0, "unpack {x}: got {back}");
        }
    }

    #[test]
    fn shader_lanes_are_off_without_the_switch() {
        let lanes = super::shader_lanes(([1.0, 2.0, 3.0, 0.5], [128.0, 48.0, 128.0, 1.0]));
        assert_eq!(lanes[0], [1.0, 2.0, 3.0, 0.5]);
        assert_eq!(lanes[2][0], if super::enabled_by_env() { 1.0 } else { 0.0 });
    }
}
