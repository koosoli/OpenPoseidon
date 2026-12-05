// REN-GI-011 — the voxel scene behind the probe volume (WGR_GI_VOXEL, ON by default since
// 2026-11-04; WGR_GI_VOXEL=0 turns it off). GI-LOCAL (WGR_GI_LOCAL_LIGHTS, ON by default since 2026-11-24, =0 off) adds
// local lights and emissive fixtures to its lighting pass.
//
// The probe volume (gi.rs) answers its rays from three proxies: the terrain heightfield, the
// interior-sky dome maps and the sky. None of them has a WALL in it: a lateral ray from a probe in
// a street sees sky, a ray from a probe in a barn sees sky through the barn wall, and the only
// coloured bounce is the RSM gather (which REN-GI-007 measured as nearly nothing). This module
// adds the missing proxy: the retained objects themselves, rasterised into a camera-centred
// voxel grid (64 x 24 x 64 m at 0.5 m), lit by the sun through the existing sun proxy (the RSM's
// depth is a sun shadow map over exactly this box, and its normal says which side of a wall the
// sun sees), lit indirectly by the probes' own previous answer (multiple bounces converge over
// frames), and mip-mapped so a probe ray can march it front to back. A probe's ray now stops at
// the barn wall, the house front or the tree crown it actually meets and takes the light that
// surface sends back -- coloured, shadowed, and from the right side.
//
// How it is built, and the three things that are easy to get wrong:
//
//   * VOXELISATION is the GPU-driven depth path drawn three times, once along each axis, into a
//     256-texel viewport with no depth test (a voxel is found from the fragment's world position,
//     not from its pixel); a fragment adds its albedo and a coverage count to its voxel with
//     atomics. Three axes, because a triangle seen edge-on along one axis covers no pixel there.
//     It reuses the SUN PROXY's cull output (that view's frustum contains this box: the box's
//     half-diagonal is 45 m, the RSM half-extent 48 m), so it costs no cull and it re-renders on
//     exactly the RSM's budget -- the RSM's own refresh bookkeeping (gi.rs) is what decides.
//   * The voxel ORIGIN is the RSM's: both are snapped to the probe spacing, so the voxels only
//     move when the RSM re-renders, and the origin the lighting pass reads is the one the raster
//     used (`rastered_origin`), never this frame's.
//   * LIGHT LEAKS through a wall are the classic voxel failure: a 0.5 m voxel holding a wall is
//     "sunlit" from both sides. The sunlit part is stored separately with the RSM normal of the
//     face the sun sees, and the probe march only takes it from rays arriving on that side.
//
// Bind groups: the lighting pass reads group 0 = the camera group (frame UBO, sky SH, terrain and
// cloud shadow, the probe textures) with the main camera's dynamic offset, group 1 = this module.

pub const DIMS: [u32; 3] = [128, 48, 128];
pub const VOXEL: f32 = 0.5;
pub const MIPS: u32 = 3;
/// Raster viewport: 256 texels over 64 m = 25 cm per sample, twice the voxel rate on each axis.
pub const RASTER_RES: u32 = 256;
/// Below the probe volume's floor and above its ceiling, in metres (the probes span 20 m).
const BELOW: f32 = 2.0;
const RASTER_UBO_STRIDE: u64 = 256;

pub fn enabled_by_env() -> bool {
    static ON: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    *ON.get_or_init(|| {
        // On by default since 2026-11-04 (owner, after the barn A/B); WGR_GI_VOXEL=0 turns it off.
        let on = std::env::var("WGR_GI_VOXEL").as_deref() != Ok("0");
        if on {
            eprintln!("[wgr] REN-GI-011 voxel scene: on (WGR_GI_VOXEL=0 = off), {}x{}x{} at {} m",
                DIMS[0], DIMS[1], DIMS[2], VOXEL);
        }
        on
    })
}

/// REN-GI-011 found that the probe shader read `frame.sun_dir_world` as surface -> sun. It is the
/// light's TRAVEL direction (lighting.wgsl), so the probes' ground hits never saw the sun and the
/// RSM gather took only faces turned AWAY from it -- the reason REN-GI-002's bounce measured as
/// 0.03 % of pixels. The real sun is the default since 2026-11-04 (owner preferred the darker,
/// correct barn interior); WGR_GI_SUN=0 restores the old inverted reading, except with the voxel
/// scene (whose lighting is new and always uses the real sun).
pub fn real_sun_by_env() -> bool {
    static ON: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    *ON.get_or_init(|| std::env::var("WGR_GI_SUN").as_deref() != Ok("0") || enabled_by_env())
}

/// GI-LOCAL (visual-gap audit item 5): local point/spot lights and emissive fixtures injected into
/// the voxel scene (gi_voxel.wgsl). Off by default until the owner has seen the A/B;
/// ON by default since 2026-11-24 (A/B D:\OpenPoseidonAssets\captures\gi-ssr-blur\gi-lamps-ab.jpg: no leak through
/// the farmhouse wall, no day change, ~0.2 ms at night); WGR_GI_LOCAL_LIGHTS=0 turns it off. Needs the voxel scene.
/// GAIN 30: at 1 (the sun's convention, albedo x E / pi) the bounce measured +0.1 luma on a lamp-lit night interior --
/// invisible; 30 gives +3-4 luma there (about the 1:2 bounce-to-direct ratio of the lit pools) and nothing by day.
/// Tuning: WGR_GI_LOCAL_GAIN (30), WGR_GI_LOCAL_EMISSIVE (30), WGR_GI_LOCAL_MARCH (shadow march cap,
/// metres, 24), WGR_GI_LOCAL_MAX (lights per 2 m workgroup, 32).
pub fn local_lights_by_env() -> bool {
    static ON: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    *ON.get_or_init(|| {
        let on = enabled_by_env() && !matches!(std::env::var("WGR_GI_LOCAL_LIGHTS").as_deref(), Ok("0") | Ok("off"));
        if on {
            eprintln!("[wgr] GI-LOCAL: local lights + emissive fixtures inject into the voxel scene (WGR_GI_LOCAL_LIGHTS=0 = off)");
        }
        on
    })
}

/// GI-PHYS (gi_voxel.wgsl `vox_srgb_to_linear`): the voxels send back exactly the radiance the main
/// shader draws for their surface -- linear albedo, no second 1/pi -- so lamps and fixtures need no
/// gain (WGR_GI_LOCAL_GAIN / WGR_GI_LOCAL_EMISSIVE then default to 1). WGR_GI_PHYS=0 = the old
/// convention and the x30 gains.
///
/// Measured 2026-11-28 (D:\OpenPoseidonAssets\captures\gi-next\gi-phys-ab.jpg, Everon farmhouse with a fire at
/// 23:00, DLSS Quality): the x30 stood for the second 1/pi (x3.14) and for the room's own sky occluders cutting the
/// lamp bounce (GI_SKY_SHARE, worth about x2-3 there), but it ALSO multiplied the sRGB-as-linear albedo, which for
/// OFP's dark wall textures is 2-4x too bright. Physically, the fire-lit room comes out DARKER than today (mean luma
/// 5.0 -> 3.2, -0.5 to -1.3 by day); WGR_GI_SKY_SHARE=1 alone with the legacy gain gives 5.0 -> 8.8 at night and
/// nothing by day. Left off until the owner picks.
pub fn phys_by_env() -> bool {
    static ON: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    *ON.get_or_init(|| {
        let on = std::env::var("WGR_GI_PHYS").as_deref() == Ok("1");
        eprintln!("[wgr] GI-PHYS voxel radiance: {} (WGR_GI_PHYS)", if on { "main-shader convention, lamp gain 1" } else { "legacy (gain 30)" });
        on
    })
}

fn env_f32(name: &str, default: f32) -> f32 {
    std::env::var(name).ok().and_then(|v| v.trim().parse::<f32>().ok()).filter(|v| v.is_finite()).unwrap_or(default)
}

#[repr(C)]
#[derive(Clone, Copy, bytemuck::Pod, bytemuck::Zeroable)]
struct VoxLightParams {
    origin: [f32; 4],
    dims: [f32; 4],
    rsm_vp: [f32; 16],
    rsm_inv_vp: [f32; 16],
    rsm: [f32; 4],
    knobs: [f32; 4],
    local: [f32; 4],
}

#[repr(C)]
#[derive(Clone, Copy, bytemuck::Pod, bytemuck::Zeroable)]
struct VoxRasterPass {
    light_vp: [f32; 16],
    cam_pos: [f32; 4],
    // gpu_driven_shadow.wgsl PassData's VEG-SWAY-SHADOW lanes. Zero: the GI voxels take the
    // trees at rest (the shader's sway gate is sway_d.x > 0).
    sway_d: [f32; 4],
    sway_e: [f32; 4],
}

#[repr(C)]
#[derive(Clone, Copy, bytemuck::Pod, bytemuck::Zeroable)]
struct VoxRasterParams {
    origin: [f32; 4],
    dims: [f32; 4],
}

struct Volume {
    _tex: wgpu::Texture,
    /// All mips, for the probe march.
    view: wgpu::TextureView,
    /// One storage view and one sampled view per mip (the mip chain reads k-1, writes k).
    storage: Vec<wgpu::TextureView>,
    level: Vec<wgpu::TextureView>,
}

fn make_volume(device: &wgpu::Device, label: &str, format: wgpu::TextureFormat, dims: [u32; 3], mips: u32) -> Volume {
    let tex = device.create_texture(&wgpu::TextureDescriptor {
        label: Some(label),
        size: wgpu::Extent3d { width: dims[0], height: dims[1], depth_or_array_layers: dims[2] },
        mip_level_count: mips,
        sample_count: 1,
        dimension: wgpu::TextureDimension::D3,
        format,
        usage: wgpu::TextureUsages::TEXTURE_BINDING | wgpu::TextureUsages::STORAGE_BINDING,
        view_formats: &[],
    });
    let view = tex.create_view(&wgpu::TextureViewDescriptor {
        label: Some(label),
        dimension: Some(wgpu::TextureViewDimension::D3),
        ..Default::default()
    });
    let one = |m: u32| tex.create_view(&wgpu::TextureViewDescriptor {
        label: Some(label),
        dimension: Some(wgpu::TextureViewDimension::D3),
        base_mip_level: m,
        mip_level_count: Some(1),
        ..Default::default()
    });
    let storage = (0..mips).map(one).collect();
    let level = (0..mips).map(one).collect();
    Volume { _tex: tex, view, storage, level }
}

pub struct GiVoxel {
    pub enabled: bool,
    dims: [u32; 3],
    accum: wgpu::Buffer,
    amb: Volume,
    sun: Volume,
    nrm: Volume,
    pub sampler: wgpu::Sampler,
    light_params: wgpu::Buffer,
    light_bind: wgpu::BindGroup,
    light_pipeline: wgpu::ComputePipeline,
    mip_binds: Vec<wgpu::BindGroup>,
    mip_pipeline: wgpu::ComputePipeline,
    // --- the raster (built later, when the GPU-driven layouts exist: see set_raster_pipeline)
    pub raster_layout: wgpu::BindGroupLayout,
    raster_ubo: wgpu::Buffer,
    raster_params: wgpu::Buffer,
    pub raster_bind: wgpu::BindGroup,
    pub raster_pipeline: Option<wgpu::RenderPipeline>,
    _raster_depth: wgpu::Texture,
    pub raster_depth_view: wgpu::TextureView,
    /// The origin of the grid this frame's raster (if any) uses, and the one the last completed
    /// raster used -- the one the lighting pass and the probes must read.
    pending_origin: glam::Vec3,
    rastered_origin: std::cell::Cell<Option<glam::Vec3>>,
    /// The origin this frame's shaders read: the pending one when a raster is due this frame
    /// (it lands before the lighting pass in the same encoder), else the last rastered one.
    frame_origin: Option<glam::Vec3>,
    rasters: std::cell::Cell<u32>,
}

impl GiVoxel {
    pub fn new(
        device: &wgpu::Device,
        composer: &mut naga_oil::compose::Composer,
        camera_layout: &wgpu::BindGroupLayout,
        rsm_depth_view: &wgpu::TextureView,
        rsm_normal_view: &wgpu::TextureView,
    ) -> Self {
        let enabled = enabled_by_env();
        // Off, every resource is a 1x1x1 stand-in: the probe shader's bind group still needs
        // something at the voxel bindings, and the off path must not cost 30 MB.
        let dims = if enabled { DIMS } else { [1, 1, 1] };
        let mips = if enabled { MIPS } else { 1 };
        let count = (dims[0] * dims[1] * dims[2]) as u64;
        let accum = device.create_buffer(&wgpu::BufferDescriptor {
            label: Some("wgr_gi_voxel_accum"),
            // GI-LOCAL doubles the record: four more words for the emissive sums.
            size: count * if local_lights_by_env() { 32 } else { 16 },
            usage: wgpu::BufferUsages::STORAGE | wgpu::BufferUsages::COPY_DST,
            mapped_at_creation: false,
        });
        let amb = make_volume(device, "wgr_gi_voxel_amb", wgpu::TextureFormat::Rgba16Float, dims, mips);
        let sun = make_volume(device, "wgr_gi_voxel_sun", wgpu::TextureFormat::Rgba16Float, dims, mips);
        let nrm = make_volume(device, "wgr_gi_voxel_nrm", wgpu::TextureFormat::Rgba8Snorm, dims, mips);
        let sampler = device.create_sampler(&wgpu::SamplerDescriptor {
            label: Some("wgr_gi_voxel_sampler"),
            address_mode_u: wgpu::AddressMode::ClampToEdge,
            address_mode_v: wgpu::AddressMode::ClampToEdge,
            address_mode_w: wgpu::AddressMode::ClampToEdge,
            mag_filter: wgpu::FilterMode::Linear,
            min_filter: wgpu::FilterMode::Linear,
            mipmap_filter: wgpu::MipmapFilterMode::Linear,
            ..Default::default()
        });
        let light_params = device.create_buffer(&wgpu::BufferDescriptor {
            label: Some("wgr_gi_voxel_light_params"),
            size: std::mem::size_of::<VoxLightParams>() as u64,
            usage: wgpu::BufferUsages::UNIFORM | wgpu::BufferUsages::COPY_DST,
            mapped_at_creation: false,
        });
        let cs = wgpu::ShaderStages::COMPUTE;
        let uniform = |binding| wgpu::BindGroupLayoutEntry {
            binding,
            visibility: cs,
            ty: wgpu::BindingType::Buffer { ty: wgpu::BufferBindingType::Uniform, has_dynamic_offset: false, min_binding_size: None },
            count: None,
        };
        let storage_out = |binding, format| wgpu::BindGroupLayoutEntry {
            binding,
            visibility: cs,
            ty: wgpu::BindingType::StorageTexture {
                access: wgpu::StorageTextureAccess::WriteOnly,
                format,
                view_dimension: wgpu::TextureViewDimension::D3,
            },
            count: None,
        };
        let tex2d = |binding, sample_type| wgpu::BindGroupLayoutEntry {
            binding,
            visibility: cs,
            ty: wgpu::BindingType::Texture { sample_type, view_dimension: wgpu::TextureViewDimension::D2, multisampled: false },
            count: None,
        };
        let tex3d = |binding| wgpu::BindGroupLayoutEntry {
            binding,
            visibility: cs,
            ty: wgpu::BindingType::Texture {
                sample_type: wgpu::TextureSampleType::Float { filterable: false },
                view_dimension: wgpu::TextureViewDimension::D3,
                multisampled: false,
            },
            count: None,
        };
        let light_layout = device.create_bind_group_layout(&wgpu::BindGroupLayoutDescriptor {
            label: Some("wgr_gi_voxel_light_layout"),
            entries: &[
                uniform(0),
                wgpu::BindGroupLayoutEntry {
                    binding: 1,
                    visibility: cs,
                    ty: wgpu::BindingType::Buffer { ty: wgpu::BufferBindingType::Storage { read_only: true }, has_dynamic_offset: false, min_binding_size: None },
                    count: None,
                },
                tex2d(2, wgpu::TextureSampleType::Depth),
                tex2d(3, wgpu::TextureSampleType::Float { filterable: true }),
                storage_out(4, wgpu::TextureFormat::Rgba16Float),
                storage_out(5, wgpu::TextureFormat::Rgba16Float),
                storage_out(6, wgpu::TextureFormat::Rgba8Snorm),
            ],
        });
        let light_bind = device.create_bind_group(&wgpu::BindGroupDescriptor {
            label: Some("wgr_gi_voxel_light_bind"),
            layout: &light_layout,
            entries: &[
                wgpu::BindGroupEntry { binding: 0, resource: light_params.as_entire_binding() },
                wgpu::BindGroupEntry { binding: 1, resource: accum.as_entire_binding() },
                wgpu::BindGroupEntry { binding: 2, resource: wgpu::BindingResource::TextureView(rsm_depth_view) },
                wgpu::BindGroupEntry { binding: 3, resource: wgpu::BindingResource::TextureView(rsm_normal_view) },
                wgpu::BindGroupEntry { binding: 4, resource: wgpu::BindingResource::TextureView(&amb.storage[0]) },
                wgpu::BindGroupEntry { binding: 5, resource: wgpu::BindingResource::TextureView(&sun.storage[0]) },
                wgpu::BindGroupEntry { binding: 6, resource: wgpu::BindingResource::TextureView(&nrm.storage[0]) },
            ],
        });
        let mip_layout = device.create_bind_group_layout(&wgpu::BindGroupLayoutDescriptor {
            label: Some("wgr_gi_voxel_mip_layout"),
            entries: &[
                tex3d(10),
                tex3d(11),
                tex3d(12),
                storage_out(13, wgpu::TextureFormat::Rgba16Float),
                storage_out(14, wgpu::TextureFormat::Rgba16Float),
                storage_out(15, wgpu::TextureFormat::Rgba8Snorm),
            ],
        });
        let mip_binds = (1..mips)
            .map(|m| {
                let m = m as usize;
                device.create_bind_group(&wgpu::BindGroupDescriptor {
                    label: Some("wgr_gi_voxel_mip_bind"),
                    layout: &mip_layout,
                    entries: &[
                        wgpu::BindGroupEntry { binding: 10, resource: wgpu::BindingResource::TextureView(&amb.level[m - 1]) },
                        wgpu::BindGroupEntry { binding: 11, resource: wgpu::BindingResource::TextureView(&sun.level[m - 1]) },
                        wgpu::BindGroupEntry { binding: 12, resource: wgpu::BindingResource::TextureView(&nrm.level[m - 1]) },
                        wgpu::BindGroupEntry { binding: 13, resource: wgpu::BindingResource::TextureView(&amb.storage[m]) },
                        wgpu::BindGroupEntry { binding: 14, resource: wgpu::BindingResource::TextureView(&sun.storage[m]) },
                        wgpu::BindGroupEntry { binding: 15, resource: wgpu::BindingResource::TextureView(&nrm.storage[m]) },
                    ],
                })
            })
            .collect();
        let module = crate::shaders::make_module(device, composer, "wgr_gi_voxel", include_str!("gi_voxel.wgsl"), "gfx3d/gi_voxel.wgsl");
        let light_pl = device.create_pipeline_layout(&wgpu::PipelineLayoutDescriptor {
            label: Some("wgr_gi_voxel_light"),
            bind_group_layouts: &[Some(camera_layout), Some(&light_layout)],
            immediate_size: 0,
        });
        let light_pipeline = device.create_compute_pipeline(&wgpu::ComputePipelineDescriptor {
            label: Some("wgr_gi_voxel_light"),
            layout: Some(&light_pl),
            module: &module,
            entry_point: Some("cs_vox_light"),
            compilation_options: Default::default(),
            cache: crate::pipeline_cache::get(device),
        });
        let mip_pl = device.create_pipeline_layout(&wgpu::PipelineLayoutDescriptor {
            label: Some("wgr_gi_voxel_mip"),
            bind_group_layouts: &[None, Some(&mip_layout)],
            immediate_size: 0,
        });
        let mip_pipeline = device.create_compute_pipeline(&wgpu::ComputePipelineDescriptor {
            label: Some("wgr_gi_voxel_mip"),
            layout: Some(&mip_pl),
            module: &module,
            entry_point: Some("cs_vox_mip"),
            compilation_options: Default::default(),
            cache: crate::pipeline_cache::get(device),
        });
        // The raster's group 0: the per-axis pass data (light_vp + cam_pos, the GPU-driven depth
        // VS's PassData) with a dynamic offset, the accumulation buffer and the grid's placement.
        let raster_layout = device.create_bind_group_layout(&wgpu::BindGroupLayoutDescriptor {
            label: Some("wgr_gi_voxel_raster_layout"),
            entries: &[
                wgpu::BindGroupLayoutEntry {
                    binding: 0,
                    visibility: wgpu::ShaderStages::VERTEX | wgpu::ShaderStages::FRAGMENT,
                    ty: wgpu::BindingType::Buffer {
                        ty: wgpu::BufferBindingType::Uniform,
                        has_dynamic_offset: true,
                        min_binding_size: wgpu::BufferSize::new(std::mem::size_of::<VoxRasterPass>() as u64),
                    },
                    count: None,
                },
                wgpu::BindGroupLayoutEntry {
                    binding: 1,
                    visibility: wgpu::ShaderStages::FRAGMENT,
                    ty: wgpu::BindingType::Buffer { ty: wgpu::BufferBindingType::Storage { read_only: false }, has_dynamic_offset: false, min_binding_size: None },
                    count: None,
                },
                wgpu::BindGroupLayoutEntry {
                    binding: 2,
                    visibility: wgpu::ShaderStages::FRAGMENT,
                    ty: wgpu::BindingType::Buffer { ty: wgpu::BufferBindingType::Uniform, has_dynamic_offset: false, min_binding_size: None },
                    count: None,
                },
            ],
        });
        let raster_ubo = device.create_buffer(&wgpu::BufferDescriptor {
            label: Some("wgr_gi_voxel_raster_ubo"),
            size: RASTER_UBO_STRIDE * 3,
            usage: wgpu::BufferUsages::UNIFORM | wgpu::BufferUsages::COPY_DST,
            mapped_at_creation: false,
        });
        let raster_params = device.create_buffer(&wgpu::BufferDescriptor {
            label: Some("wgr_gi_voxel_raster_params"),
            size: std::mem::size_of::<VoxRasterParams>() as u64,
            usage: wgpu::BufferUsages::UNIFORM | wgpu::BufferUsages::COPY_DST,
            mapped_at_creation: false,
        });
        let raster_bind = device.create_bind_group(&wgpu::BindGroupDescriptor {
            label: Some("wgr_gi_voxel_raster_bind"),
            layout: &raster_layout,
            entries: &[
                wgpu::BindGroupEntry {
                    binding: 0,
                    resource: wgpu::BindingResource::Buffer(wgpu::BufferBinding {
                        buffer: &raster_ubo,
                        offset: 0,
                        size: wgpu::BufferSize::new(std::mem::size_of::<VoxRasterPass>() as u64),
                    }),
                },
                wgpu::BindGroupEntry { binding: 1, resource: accum.as_entire_binding() },
                wgpu::BindGroupEntry { binding: 2, resource: raster_params.as_entire_binding() },
            ],
        });
        // A render pass needs an attachment; the raster has no output but its atomics, so a
        // depth target it never tests or writes stands in.
        let raster_res = if enabled { RASTER_RES } else { 1 };
        let raster_depth = device.create_texture(&wgpu::TextureDescriptor {
            label: Some("wgr_gi_voxel_raster_depth"),
            size: wgpu::Extent3d { width: raster_res, height: raster_res, depth_or_array_layers: 1 },
            mip_level_count: 1,
            sample_count: 1,
            dimension: wgpu::TextureDimension::D2,
            format: super::SHADOW_FORMAT,
            usage: wgpu::TextureUsages::RENDER_ATTACHMENT,
            view_formats: &[],
        });
        let raster_depth_view = raster_depth.create_view(&Default::default());
        Self {
            enabled,
            dims,
            accum,
            amb,
            sun,
            nrm,
            sampler,
            light_params,
            light_bind,
            light_pipeline,
            mip_binds,
            mip_pipeline,
            raster_layout,
            raster_ubo,
            raster_params,
            raster_bind,
            raster_pipeline: None,
            _raster_depth: raster_depth,
            raster_depth_view,
            pending_origin: glam::Vec3::ZERO,
            rastered_origin: std::cell::Cell::new(None),
            frame_origin: None,
            rasters: std::cell::Cell::new(0),
        }
    }

    /// The raster pipeline: the GPU-driven depth path's layouts behind this module's group 0.
    /// Built once those layouts exist (mod.rs, beside the sun proxy's pipeline).
    pub fn build_raster_pipeline(
        &mut self,
        device: &wgpu::Device,
        composer: &mut naga_oil::compose::Composer,
        group1_layout: &wgpu::BindGroupLayout,
        bindless_layout: &wgpu::BindGroupLayout,
        sampler_layout: &wgpu::BindGroupLayout,
        conform_layout: &wgpu::BindGroupLayout,
    ) {
        if !self.enabled {
            return;
        }
        let module = crate::shaders::make_module(
            device,
            composer,
            "wgr_gpu_driven_voxel",
            include_str!("gpu_driven_shadow.wgsl"),
            "gfx3d/gpu_driven_shadow.wgsl",
        );
        let pl = device.create_pipeline_layout(&wgpu::PipelineLayoutDescriptor {
            label: Some("wgr_gi_voxel_raster"),
            bind_group_layouts: &[
                Some(&self.raster_layout),
                Some(group1_layout),
                Some(bindless_layout),
                Some(sampler_layout),
                Some(conform_layout),
            ],
            immediate_size: 0,
        });
        self.raster_pipeline = Some(raster_pipeline(device, &module, &pl));
    }

    pub fn amb_view(&self) -> &wgpu::TextureView { &self.amb.view }
    pub fn sun_view(&self) -> &wgpu::TextureView { &self.sun.view }
    pub fn nrm_view(&self) -> &wgpu::TextureView { &self.nrm.view }

    fn extent(&self) -> glam::Vec3 {
        glam::Vec3::new(DIMS[0] as f32, DIMS[1] as f32, DIMS[2] as f32) * VOXEL
    }

    /// The grid for a sun-proxy centre (gi.rs prepare): centred on it horizontally, from BELOW
    /// under the probe volume's floor upwards. `probe_floor_y` is the probe origin's y.
    pub fn origin_for(&self, rsm_centre: glam::Vec3, probe_floor_y: f32) -> glam::Vec3 {
        let e = self.extent();
        glam::Vec3::new(rsm_centre.x - 0.5 * e.x, probe_floor_y - BELOW, rsm_centre.z - 0.5 * e.z)
    }

    /// Placement of the grid for the shader lanes: (origin xyz, voxel size), (dims, valid).
    /// `valid` is 0 until a raster has completed; the origin is the RASTERED one.
    pub fn lanes(&self) -> ([f32; 4], [f32; 4]) {
        let (o, valid) = match self.frame_origin {
            Some(o) if self.enabled => (o, 1.0),
            _ => (glam::Vec3::ZERO, 0.0),
        };
        (
            [o.x, o.y, o.z, VOXEL],
            [self.dims[0] as f32, self.dims[1] as f32, self.dims[2] as f32, valid],
        )
    }

    /// Per frame (gi.rs prepare): where this frame's raster would put the grid, and the lighting
    /// pass's parameters. The sun proxy's matrices are the ones its depth was drawn with.
    pub fn prepare(&mut self, queue: &wgpu::Queue, origin: glam::Vec3, rsm_vp: glam::Mat4, rsm_valid: bool,
                   will_raster: bool) {
        if !self.enabled {
            return;
        }
        if will_raster {
            self.pending_origin = origin;
            self.frame_origin = Some(origin);
        } else {
            self.frame_origin = self.rastered_origin.get();
        }
        let (o, d) = self.lanes();
        let params = VoxLightParams {
            origin: o,
            dims: d,
            rsm_vp: rsm_vp.to_cols_array(),
            rsm_inv_vp: rsm_vp.inverse().to_cols_array(),
            rsm: [if rsm_valid { 1.0 } else { 0.0 }, super::gi::RSM_RES as f32, env_f32("WGR_GI_VOXEL_SUN", 1.0), env_f32("WGR_GI_VOXEL_BOUNCE", 1.0)],
            // REN-GI-013: with multi-bounce on, cap the probe feedback at (1 + clamp) x max(sun,
            // zenith sky) -- above anything a lit voxel's mean irradiance reaches in a real scene.
            knobs: [env_f32("WGR_GI_VOXEL_FOLIAGE", 0.12),
                super::gi::multibounce_now().map_or(0.0, |m| 1.0 + m.1),
                if local_lights_by_env() { env_f32("WGR_GI_LOCAL_GAIN", if phys_by_env() { 1.0 } else { 30.0 }).max(1e-6) } else { 0.0 },
                env_f32("WGR_GI_LOCAL_EMISSIVE", if phys_by_env() { 1.0 } else { 30.0 })],
            local: [env_f32("WGR_GI_LOCAL_MARCH", 24.0), env_f32("WGR_GI_LOCAL_MAX", 32.0),
                if phys_by_env() { 1.0 } else { 0.0 }, 0.0],
        };
        queue.write_buffer(&self.light_params, 0, bytemuck::bytes_of(&params));
    }

    /// The three axis projections, camera-relative (the GPU-driven VS subtracts cam_pos), and the
    /// grid's placement for the raster's fragment shader. Called where the pass UBOs are written.
    pub fn write_raster_ubo(&self, queue: &wgpu::Queue, cam_pos: glam::Vec3) {
        if !self.enabled {
            return;
        }
        let bmin = self.pending_origin - cam_pos;
        let e = self.extent();
        // Rows of clip = M * p: two screen axes over [-1, 1] and a depth axis over [0, 1].
        // (axis order: screen x, screen y, depth), per projection.
        let perms: [[usize; 3]; 3] = [[2, 1, 0], [0, 2, 1], [0, 1, 2]];
        for (k, perm) in perms.iter().enumerate() {
            let mut rows = [[0.0f32; 4]; 4];
            for r in 0..3 {
                let a = perm[r];
                let (scale, bias) = if r < 2 {
                    (2.0 / e[a], -2.0 * bmin[a] / e[a] - 1.0)
                } else {
                    (1.0 / e[a], -bmin[a] / e[a])
                };
                rows[r][a] = scale;
                rows[r][3] = bias;
            }
            rows[3][3] = 1.0;
            let m = glam::Mat4::from_cols_array_2d(&rows).transpose();
            let pass = VoxRasterPass {
                light_vp: m.to_cols_array(),
                cam_pos: [cam_pos.x, cam_pos.y, cam_pos.z, 0.0],
                sway_d: [0.0; 4],
                sway_e: [0.0; 4],
            };
            queue.write_buffer(&self.raster_ubo, k as u64 * RASTER_UBO_STRIDE, bytemuck::bytes_of(&pass));
        }
        let o = self.pending_origin;
        let params = VoxRasterParams {
            origin: [o.x, o.y, o.z, VOXEL],
            dims: [DIMS[0] as f32, DIMS[1] as f32, DIMS[2] as f32, if local_lights_by_env() { 1.0 } else { 0.0 }],
        };
        queue.write_buffer(&self.raster_params, 0, bytemuck::bytes_of(&params));
    }

    /// The viewport of projection `k` (0 = along X, 1 = along Y, 2 = along Z): 25 cm samples.
    pub fn viewport(k: usize) -> (f32, f32) {
        let e = glam::Vec3::new(DIMS[0] as f32, DIMS[1] as f32, DIMS[2] as f32) * VOXEL;
        let px = RASTER_RES as f32 / e.x.max(e.z);
        match k {
            0 => (e.z * px, e.y * px),
            1 => (e.x * px, e.z * px),
            _ => (e.x * px, e.y * px),
        }
    }

    pub fn raster_offset(k: usize) -> u32 {
        (k as u64 * RASTER_UBO_STRIDE) as u32
    }

    pub fn clear_accum(&self, encoder: &mut wgpu::CommandEncoder) {
        encoder.clear_buffer(&self.accum, 0, None);
    }

    /// Called by the draw site once the three raster draws were recorded.
    pub fn mark_rastered(&self) {
        self.rastered_origin.set(Some(self.pending_origin));
        let n = self.rasters.get().wrapping_add(1);
        self.rasters.set(n);
        if n <= 3 || n % 600 == 0 {
            eprintln!("[wgr] GI voxel scene rasterised (raster {n}) at {:?}", self.pending_origin);
        }
    }

    /// Light the voxels and build their mips. Before the probe dispatch, which marches them.
    pub fn dispatch(&self, encoder: &mut wgpu::CommandEncoder, camera_bind: &wgpu::BindGroup, cam_off: u32) {
        if !self.enabled || self.frame_origin.is_none() {
            return;
        }
        let mut pass = encoder.begin_compute_pass(&wgpu::ComputePassDescriptor { label: Some("wgr_gi_voxel_light"), timestamp_writes: None });
        pass.set_pipeline(&self.light_pipeline);
        pass.set_bind_group(0, camera_bind, &[cam_off]);
        pass.set_bind_group(1, &self.light_bind, &[]);
        pass.dispatch_workgroups(self.dims[0].div_ceil(4), self.dims[1].div_ceil(4), self.dims[2].div_ceil(4));
        drop(pass);
        for (m, bind) in self.mip_binds.iter().enumerate() {
            let d = [(self.dims[0] >> (m + 1)).max(1), (self.dims[1] >> (m + 1)).max(1), (self.dims[2] >> (m + 1)).max(1)];
            let mut pass = encoder.begin_compute_pass(&wgpu::ComputePassDescriptor { label: Some("wgr_gi_voxel_mip"), timestamp_writes: None });
            pass.set_pipeline(&self.mip_pipeline);
            pass.set_bind_group(1, bind, &[]);
            pass.dispatch_workgroups(d[0].div_ceil(4), d[1].div_ceil(4), d[2].div_ceil(4));
        }
    }
}

fn raster_pipeline(device: &wgpu::Device, module: &wgpu::ShaderModule, layout: &wgpu::PipelineLayout) -> wgpu::RenderPipeline {
    let attrs = wgpu::vertex_attr_array![0 => Float32x3, 1 => Float32x3, 2 => Float32x2, 5 => Uint32];
    let vbuffers = [Some(wgpu::VertexBufferLayout {
        array_stride: super::BAKED_VERT_SIZE,
        step_mode: wgpu::VertexStepMode::Vertex,
        attributes: &attrs,
    })];
    device.create_render_pipeline(&wgpu::RenderPipelineDescriptor {
        label: Some("wgr_gi_voxel_raster"),
        layout: Some(layout),
        vertex: wgpu::VertexState {
            module,
            entry_point: Some("vs_gpu_voxel"),
            compilation_options: Default::default(),
            buffers: &vbuffers,
        },
        primitive: wgpu::PrimitiveState {
            topology: wgpu::PrimitiveTopology::TriangleList,
            front_face: wgpu::FrontFace::Cw,
            cull_mode: None,
            ..Default::default()
        },
        // Never tested, never written: the target exists because a pass needs one.
        depth_stencil: Some(wgpu::DepthStencilState {
            format: super::SHADOW_FORMAT,
            depth_write_enabled: Some(false),
            depth_compare: Some(wgpu::CompareFunction::Always),
            stencil: wgpu::StencilState::default(),
            bias: wgpu::DepthBiasState::default(),
        }),
        multisample: wgpu::MultisampleState::default(),
        fragment: Some(wgpu::FragmentState {
            module,
            entry_point: Some("fs_gpu_voxel"),
            compilation_options: Default::default(),
            targets: &[],
        }),
        multiview_mask: None,
        cache: crate::pipeline_cache::get(device),
    })
}

#[cfg(test)]
mod tests {
    #[test]
    fn axis_projections_cover_the_grid() {
        // The k-th projection must map the grid's corners onto the clip box: screen axes to
        // [-1, 1], depth to [0, 1].
        let e = glam::Vec3::new(super::DIMS[0] as f32, super::DIMS[1] as f32, super::DIMS[2] as f32) * super::VOXEL;
        let bmin = glam::Vec3::new(-30.0, -7.0, -33.0);
        let perms: [[usize; 3]; 3] = [[2, 1, 0], [0, 2, 1], [0, 1, 2]];
        for perm in perms {
            let mut rows = [[0.0f32; 4]; 4];
            for r in 0..3 {
                let a = perm[r];
                let (s, b) = if r < 2 { (2.0 / e[a], -2.0 * bmin[a] / e[a] - 1.0) } else { (1.0 / e[a], -bmin[a] / e[a]) };
                rows[r][a] = s;
                rows[r][3] = b;
            }
            rows[3][3] = 1.0;
            let m = glam::Mat4::from_cols_array_2d(&rows).transpose();
            let lo = m * bmin.extend(1.0);
            let hi = m * (bmin + e).extend(1.0);
            for v in [lo.x, lo.y] { assert!((v + 1.0).abs() < 1e-5); }
            for v in [hi.x, hi.y] { assert!((v - 1.0).abs() < 1e-5); }
            assert!(lo.z.abs() < 1e-5 && (hi.z - 1.0).abs() < 1e-5);
        }
    }

    #[test]
    fn voxel_shaders_build_on_a_real_device() {
        let Some((device, _queue)) = crate::gfx3d::cull::tests::headless() else {
            return;
        };
        let mut composer = crate::shaders::build_composer();
        let cameras = super::super::CameraGroup::new(&device);
        let conform = super::super::ConformGroup::new(&device);
        let gi = super::super::gi::GiProbes::new(&device, &mut composer, &cameras.layout, &conform.layout);
        assert!(gi.voxel.raster_pipeline.is_none());
    }
}
