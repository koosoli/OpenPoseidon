// FAR-FOREST-SI impostors (WGR_FAR_FOREST_SI=1, default off): SmartImposter's far-forest impostor
// pipeline (SamG-Coder/SmartImposter, MIT, @34d4cb1) on the GPU-driven path.
//
// What is theirs, ported: the hemi-octahedral grid of orthographic frames per plant (bake.rgen), the
// three atlases -- albedo rgba8 (sqrt albedo, AO), normal/depth rgba16f (octahedral object-space
// normal, height along the frame, coverage), visibility rgba8 (sky seen, |mean normal| spread, the
// directional self-visibility fit) --, the frame cropped to what the plant covers (renderer.rs
// frame_res), the coverage-weighted mips (mip.comp), and the reader: one stochastically picked frame
// marched as a height field (impostor.rint), unpacked and lit as impostor.rchit + main.rgen do
// (gpu_driven.wgsl si_imp_*).
//
// What differs, and why: their bake traces rays against the plant's BLAS; here the first-hit frame
// is rasterised (ss x ss samples per texel) and the AO / visibility rays march a voxelised leaf-area
// grid of the same plant (si_bake.wgsl). Their shadows are traced through the TLAS; here the plant's
// own crown is marched layer by layer in the frame facing the sun and everything else comes from our
// cascades. Their atlases are BC-compressed and streamed from a disk cache; these are baked at load
// and kept whole.
//
// This module owns the bake. Which models get one and where it draws is gfx3d/mod.rs
// (process_si_impostor_bakes) and cull.wgsl (IMPOSTOR_LEVEL).

use std::num::NonZeroU64;

pub const ALBEDO_FORMAT: wgpu::TextureFormat = wgpu::TextureFormat::Rgba8Unorm;
pub const ND_FORMAT: wgpu::TextureFormat = wgpu::TextureFormat::Rgba16Float;
pub const VIS_FORMAT: wgpu::TextureFormat = wgpu::TextureFormat::Rgba8Unorm;
const SCRATCH_FORMAT: wgpu::TextureFormat = wgpu::TextureFormat::Rgba16Float;
const DEPTH_FORMAT: wgpu::TextureFormat = wgpu::TextureFormat::Depth32Float;
/// Voxels along the longest side of the plant's box (the AO / visibility grid).
const VOXELS: f32 = 96.0;
/// Side of the splat passes' raster, in fragments (4-5 per voxel).
const SPLAT_PX: u32 = 448;

/// WGR_SI_BC: BC3 / BC5 atlases (bcenc port, si_bcenc.wgsl) instead of Rgba8 / Rgba16Float. The four
/// textures: albedo BC3, normal BC5, depth + coverage BC5, visibility BC3.
pub const BC_FORMATS: [wgpu::TextureFormat; 4] = [
    wgpu::TextureFormat::Bc3RgbaUnorm,
    wgpu::TextureFormat::Bc5RgUnorm,
    wgpu::TextureFormat::Bc5RgUnorm,
    wgpu::TextureFormat::Bc3RgbaUnorm,
];
/// Bumped when the encoder or the atlas layout changes: it is part of every disk-cache key.
pub const BC_CACHE_VERSION: u32 = 1;
const BC_DEFAULT_ON: bool = true;

/// WGR_SI_BC=1 / 0 (default BC_DEFAULT_ON), and the adapter must have TEXTURE_COMPRESSION_BC.
pub fn bc_wanted(device: &wgpu::Device) -> bool {
    let on = match std::env::var("WGR_SI_BC").as_deref().map(str::trim) {
        Ok("1") => true,
        Ok("0") => false,
        _ => BC_DEFAULT_ON,
    };
    on && device.features().contains(wgpu::Features::TEXTURE_COMPRESSION_BC)
}

/// WGR_FAR_FOREST_SI=1: the one switch (shader define FAR_FOREST_SI, the bake, the cull routing).
pub fn enabled_from_env() -> bool {
    std::env::var("WGR_FAR_FOREST_SI").as_deref().map(str::trim) == Ok("1")
}

fn env_f32(name: &str, default: f32) -> f32 {
    std::env::var(name).ok().and_then(|v| v.trim().parse().ok()).filter(|v: &f32| v.is_finite()).unwrap_or(default)
}

/// The bake's knobs. Their defaults are SmartImposter's (main.rs ImpostorSettings: ss 3, ao_rays 6,
/// ao_range 1.5, vis_rays 12) except the grid (theirs 12) and the texel size and cap (theirs 5.5 cm
/// and 448 px, BC-compressed and streamed): 8 x 8 frames of at most 112 px (25 cm texels) keep a species under
/// ~11 MB uncompressed, and the pixel rule (cull.wgsl) only switches a tree once its sphere is under
/// the frame's texels on screen, so the atlas is never magnified.
#[derive(Clone, Copy, Debug)]
pub struct SiSettings {
    pub frames: u32,
    /// metres per texel of the square frame (WGR_SI_TEXEL)
    pub texel: f32,
    /// the square frame's texels at most (WGR_SI_RES)
    pub max_res: u32,
    pub ss: u32,
    pub ao_rays: u32,
    pub ao_range: f32,
    pub vis_rays: u32,
    /// atlas budget, bytes (WGR_SI_MB, default 768); species past it keep their mesh
    pub budget_bytes: u64,
    /// bakes per frame (WGR_SI_PER_FRAME, default 2)
    pub per_frame: u32,
}

impl SiSettings {
    pub fn from_env() -> Self {
        SiSettings {
            frames: (env_f32("WGR_SI_FRAMES", 8.0) as u32).clamp(4, 16),
            texel: env_f32("WGR_SI_TEXEL", 0.25).max(0.02),
            max_res: (env_f32("WGR_SI_RES", 112.0) as u32).clamp(32, 512),
            ss: (env_f32("WGR_SI_SS", 3.0) as u32).clamp(1, 4),
            ao_rays: (env_f32("WGR_SI_AO_RAYS", 6.0) as u32).min(64),
            ao_range: env_f32("WGR_SI_AO_RANGE", 1.5).max(0.0),
            vis_rays: (env_f32("WGR_SI_VIS_RAYS", 12.0) as u32).min(128),
            budget_bytes: (env_f32("WGR_SI_MB", 768.0).max(0.0) as u64) << 20,
            per_frame: (env_f32("WGR_SI_PER_FRAME", 2.0) as u32).max(1),
        }
    }

    /// renderer.rs res_for, without their small-plant lod_scale: the square frame of a sphere of
    /// `radius`, a multiple of 16 in [32, max_res].
    pub fn square_for(&self, radius: f32) -> u32 {
        let r = (2.0 * radius / self.texel).round() as u32;
        (r.div_ceil(16) * 16).clamp(32, self.max_res.max(32))
    }
}

/// renderer.rs atlas_mips without the BC-block rule: levels down to 8-texel frames.
pub fn atlas_mips(res: u32) -> u32 {
    let mut m = 1;
    while (res >> m) >= 8 && (res >> m) % 2 == 0 {
        m += 1;
    }
    m.min(5)
}

/// renderer.rs frame_res: the square frame cropped about its centre to what the plant can cover in
/// any view (`across`: its horizontal reach from the sphere's centre, `up`: its reach at all, both in
/// texels), keeping one texel of the coarsest level empty around it, a whole number of coarsest
/// texels, and a centred crop (the texels that remain are the square bake's).
pub fn frame_res(square: u32, mips: u32, across: f32, up: f32) -> ([u32; 2], [u32; 2]) {
    let step = 1u32 << (mips - 1);
    let margin = (1u32 << (mips - 1)) as f32 + 1.0;
    let side = |reach: f32| {
        let want = (2.0 * (reach + margin)).ceil() as u32;
        let mut s = (want.div_ceil(step).max(2) * step).min(square);
        if (square - s) % (2 * step) != 0 {
            s += step;
        }
        s.min(square)
    };
    let res = [side(across), side(up)];
    (res, [(square - res[0]) / 2, (square - res[1]) / 2])
}

/// Where a baked plant's impostor sits and how its atlas is laid out (the reader's ImpostorInfo).
#[derive(Clone, Copy, Debug)]
pub struct SiInfo {
    pub centre: [f32; 3],
    pub radius: f32,
    pub bmin: [f32; 3],
    pub bmax: [f32; 3],
    pub frames: u32,
    pub square: u32,
    pub res: [u32; 2],
    pub crop: [u32; 2],
    pub mips: u32,
    /// half the frame's width and height (m)
    pub ext: [f32; 2],
}

impl SiInfo {
    pub fn layout(settings: &SiSettings, aabb_min: [f32; 3], aabb_max: [f32; 3], reach_xz: f32) -> SiInfo {
        let pad = 0.05;
        let lo = [aabb_min[0] - pad, aabb_min[1] - pad, aabb_min[2] - pad];
        let hi = [aabb_max[0] + pad, aabb_max[1] + pad, aabb_max[2] + pad];
        let centre = [(lo[0] + hi[0]) * 0.5, (lo[1] + hi[1]) * 0.5, (lo[2] + hi[2]) * 0.5];
        let d = [hi[0] - lo[0], hi[1] - lo[1], hi[2] - lo[2]];
        let radius = ((d[0] * d[0] + d[1] * d[1] + d[2] * d[2]).sqrt() * 0.5).max(0.05);
        let square = settings.square_for(radius);
        let mips = atlas_mips(square);
        let texels = square as f32 / (2.0 * radius);
        let across = (reach_xz + pad).min(radius);
        let (res, crop) = frame_res(square, mips, across * texels, radius * texels);
        let ext = [radius * res[0] as f32 / square as f32, radius * res[1] as f32 / square as f32];
        SiInfo { centre, radius, bmin: lo, bmax: hi, frames: settings.frames, square, res, crop, mips, ext }
    }

    pub fn atlas_size(&self) -> [u32; 2] {
        [self.frames * self.res[0], self.frames * self.res[1]]
    }

    /// The four BC atlases with their mips (blocks of 16 bytes, rows unpadded).
    pub fn bytes_bc(&self) -> u64 {
        let [w, h] = self.atlas_size();
        super::si_bc::BcLevels::new(w, h, self.mips).levels.iter().map(|l| u64::from(l.bx) * u64::from(l.by) * 16 * 4).sum()
    }

    /// The three atlases with their mips.
    pub fn bytes(&self) -> u64 {
        let [w, h] = self.atlas_size();
        let mut total = 0u64;
        for level in 0..self.mips {
            total += ((w >> level).max(1) as u64) * ((h >> level).max(1) as u64) * (4 + 8 + 4);
        }
        total
    }
}

/// One drawn range of the plant's LOD out of the shared pool, with its material.
#[derive(Clone, Copy, Debug)]
pub struct BakeRange {
    pub first_index: u32,
    pub index_count: u32,
    pub base_vertex: i32,
    pub texture_slot: u32,
    pub sampler: u32,
    pub alpha_ref: f32,
    pub flags: u32,
    pub uv0: [f32; 4],
    pub colour0: [f32; 4],
}

#[repr(C)]
#[derive(Clone, Copy, bytemuck::Pod, bytemuck::Zeroable)]
struct BakeSectionGpu {
    texture_slot: u32,
    sampler: u32,
    alpha_ref: f32,
    flags: u32,
    uv0: [f32; 4],
    colour0: [f32; 4],
}

#[repr(C)]
#[derive(Clone, Copy, bytemuck::Pod, bytemuck::Zeroable)]
struct BakePassGpu {
    cell_n: [f32; 4],
    crop: [f32; 4],
    centre_radius: [f32; 4],
    box_min: [f32; 4],
    box_max: [f32; 4],
    dims: [u32; 4],
}

#[repr(C)]
#[derive(Clone, Copy, bytemuck::Pod, bytemuck::Zeroable)]
struct ResolveParamsGpu {
    centre_radius: [f32; 4],
    grid_ss: [u32; 4],
    res_crop: [u32; 4],
    rays: [f32; 4],
    box_min: [f32; 4],
    box_max: [f32; 4],
    dims: [u32; 4],
}

/// HW-RT impostor bake (WGR_SI_RT=1, default off; only on an RT adapter): the plant's own BLAS in a
/// one-instance TLAS (rt_scene.rs rt_model_tlas) and what the any-hit test reads.
pub(crate) struct SiRt<'a> {
    pub tlas: &'a wgpu::Tlas,
    pub geoms: &'a wgpu::Buffer,
    pub pool_v: &'a wgpu::Buffer,
    pub pool_i: &'a wgpu::Buffer,
    pub tex_layout: &'a wgpu::BindGroupLayout,
    pub tex_bind: &'a wgpu::BindGroup,
}

/// si_resolve.wgsl for the SI_RT variant: the ray-query and binding-array directives first.
pub(crate) fn si_resolve_rt_source() -> String {
    format!("enable wgpu_ray_query;\nenable wgpu_binding_array;\n{}", include_str!("si_resolve.wgsl"))
}

/// WGR_SI_RT=1: the bake traces its AO / visibility rays (read once).
pub(crate) fn rt_bake_wanted() -> bool {
    static ON: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    *ON.get_or_init(|| std::env::var("WGR_SI_RT").map_or(false, |v| v.trim() == "1")) && crate::rt::active()
}

/// A baked plant: the three atlases, or with WGR_SI_BC the four BC ones (albedo, normal, depth +
/// coverage, visibility), kept alive here; the bindless array holds their views.
pub struct SiAtlas {
    pub textures: Vec<wgpu::Texture>,
    pub views: Vec<wgpu::TextureView>,
    pub info: SiInfo,
    pub bc: bool,
    /// BC bake with a disk cache wanted: the encoded blocks copied to MAP_READ buffers (padded rows).
    pub readback: Option<[wgpu::Buffer; 4]>,
}

pub struct SiBaker {
    settings: SiSettings,
    bake_layout: wgpu::BindGroupLayout,
    frame_pipeline: wgpu::RenderPipeline,
    splat_pipeline: wgpu::RenderPipeline,
    resolve_pipeline: wgpu::ComputePipeline,
    mip_pipeline: wgpu::ComputePipeline,
    pass_buf: wgpu::Buffer,
    pass_stride: u64,
    /// HW-RT: the SI_RT resolve and its group-0 layout, made on the first RT bake.
    rt_resolve: std::sync::OnceLock<(wgpu::ComputePipeline, wgpu::BindGroupLayout)>,
    /// WGR_SI_BC: the block encoder (None = uncompressed atlases).
    bc: Option<super::si_bc::SiBcEncoder>,
    /// WGR_SI_MARCH_BOUNDS: the per-frame march bounds pass (BC atlases only).
    bounds: Option<super::si_bounds::SiBounds>,
}

impl SiBaker {
    pub fn new(
        device: &wgpu::Device,
        composer: &mut naga_oil::compose::Composer,
        bindless_layout: &wgpu::BindGroupLayout,
        sampler_layout: &wgpu::BindGroupLayout,
        vertex_stride: u64,
        settings: SiSettings,
    ) -> Self {
        let bake = crate::shaders::make_module(device, composer, "wgr_si_bake", include_str!("si_bake.wgsl"), "gfx3d/si_bake.wgsl");
        let resolve =
            crate::shaders::make_module(device, composer, "wgr_si_resolve", include_str!("si_resolve.wgsl"), "gfx3d/si_resolve.wgsl");
        let mip = crate::shaders::make_module(device, composer, "wgr_si_mip", include_str!("si_mip.wgsl"), "gfx3d/si_mip.wgsl");
        let bake_layout = device.create_bind_group_layout(&wgpu::BindGroupLayoutDescriptor {
            label: Some("wgr_si_bake_layout"),
            entries: &[
                wgpu::BindGroupLayoutEntry {
                    binding: 0,
                    visibility: wgpu::ShaderStages::VERTEX_FRAGMENT,
                    ty: wgpu::BindingType::Buffer {
                        ty: wgpu::BufferBindingType::Uniform,
                        has_dynamic_offset: true,
                        min_binding_size: NonZeroU64::new(std::mem::size_of::<BakePassGpu>() as u64),
                    },
                    count: None,
                },
                wgpu::BindGroupLayoutEntry {
                    binding: 1,
                    visibility: wgpu::ShaderStages::VERTEX_FRAGMENT,
                    ty: wgpu::BindingType::Buffer {
                        ty: wgpu::BufferBindingType::Storage { read_only: true },
                        has_dynamic_offset: false,
                        min_binding_size: None,
                    },
                    count: None,
                },
                wgpu::BindGroupLayoutEntry {
                    binding: 2,
                    visibility: wgpu::ShaderStages::FRAGMENT,
                    ty: wgpu::BindingType::Buffer {
                        ty: wgpu::BufferBindingType::Storage { read_only: false },
                        has_dynamic_offset: false,
                        min_binding_size: None,
                    },
                    count: None,
                },
            ],
        });
        let layout = device.create_pipeline_layout(&wgpu::PipelineLayoutDescriptor {
            label: Some("wgr_si_bake_pipeline_layout"),
            bind_group_layouts: &[Some(&bake_layout), Some(bindless_layout), Some(sampler_layout)],
            immediate_size: 0,
        });
        let attrs = wgpu::vertex_attr_array![0 => Float32x3, 1 => Float32x3, 2 => Float32x2];
        let constants = [("cutout_mip_alpha", super::cutout_mip_alpha() as f64)];
        let vertex = wgpu::VertexState {
            module: &bake,
            entry_point: Some("vs_bake"),
            compilation_options: wgpu::PipelineCompilationOptions { constants: &constants, ..Default::default() },
            buffers: &[Some(wgpu::VertexBufferLayout {
                array_stride: vertex_stride,
                step_mode: wgpu::VertexStepMode::Vertex,
                attributes: &attrs,
            })],
        };
        let target = |format| Some(wgpu::ColorTargetState { format, blend: None, write_mask: wgpu::ColorWrites::ALL });
        let frame_pipeline = device.create_render_pipeline(&wgpu::RenderPipelineDescriptor {
            label: Some("wgr_si_bake_frame"),
            layout: Some(&layout),
            vertex: vertex.clone(),
            // two-sided: leaf cards are, and a frame sees whichever face is towards it
            primitive: wgpu::PrimitiveState { cull_mode: None, ..Default::default() },
            depth_stencil: Some(wgpu::DepthStencilState {
                format: DEPTH_FORMAT,
                depth_write_enabled: Some(true),
                depth_compare: Some(wgpu::CompareFunction::Less),
                stencil: Default::default(),
                bias: Default::default(),
            }),
            multisample: Default::default(),
            fragment: Some(wgpu::FragmentState {
                module: &bake,
                entry_point: Some("fs_frame"),
                compilation_options: wgpu::PipelineCompilationOptions { constants: &constants, ..Default::default() },
                targets: &[target(SCRATCH_FORMAT), target(SCRATCH_FORMAT)],
            }),
            multiview_mask: None,
            cache: None,
        });
        let splat_pipeline = device.create_render_pipeline(&wgpu::RenderPipelineDescriptor {
            label: Some("wgr_si_bake_splat"),
            layout: Some(&layout),
            vertex,
            primitive: wgpu::PrimitiveState { cull_mode: None, ..Default::default() },
            depth_stencil: Some(wgpu::DepthStencilState {
                format: DEPTH_FORMAT,
                depth_write_enabled: Some(false),
                depth_compare: Some(wgpu::CompareFunction::Always),
                stencil: Default::default(),
                bias: Default::default(),
            }),
            multisample: Default::default(),
            fragment: Some(wgpu::FragmentState {
                module: &bake,
                entry_point: Some("fs_splat"),
                compilation_options: wgpu::PipelineCompilationOptions { constants: &constants, ..Default::default() },
                targets: &[],
            }),
            multiview_mask: None,
            cache: None,
        });
        let compute = |module: &wgpu::ShaderModule, entry: &str| {
            device.create_compute_pipeline(&wgpu::ComputePipelineDescriptor {
                label: Some(entry),
                layout: None,
                module,
                entry_point: Some(entry),
                compilation_options: Default::default(),
                cache: None,
            })
        };
        let resolve_pipeline = compute(&resolve, "cs_resolve");
        let mip_pipeline = compute(&mip, "cs_mip");
        let align = device.limits().min_uniform_buffer_offset_alignment.max(1) as u64;
        let pass_stride = (std::mem::size_of::<BakePassGpu>() as u64).div_ceil(align) * align;
        let pass_buf = device.create_buffer(&wgpu::BufferDescriptor {
            label: Some("wgr_si_bake_passes"),
            size: pass_stride * (settings.frames * settings.frames + 3) as u64,
            usage: wgpu::BufferUsages::UNIFORM | wgpu::BufferUsages::COPY_DST,
            mapped_at_creation: false,
        });
        SiBaker {
            settings,
            bake_layout,
            frame_pipeline,
            splat_pipeline,
            resolve_pipeline,
            mip_pipeline,
            pass_buf,
            pass_stride,
            rt_resolve: std::sync::OnceLock::new(),
            bc: bc_wanted(device).then(|| super::si_bc::SiBcEncoder::new(device, composer)),
            bounds: (bc_wanted(device) && super::si_bounds::wanted()).then(|| super::si_bounds::SiBounds::new(device, composer)),
        }
    }

    /// WGR_SI_MARCH_BOUNDS: the bounds table of a baked atlas, None when the switch is off or the atlas is not BC.
    pub fn bounds_view(&self, device: &wgpu::Device, queue: &wgpu::Queue, atlas: &SiAtlas) -> Option<wgpu::TextureView> {
        self.bounds.as_ref()?.build(device, queue, atlas)
    }

    /// The SI_RT resolve (si_resolve.wgsl), made on the first RT bake: an explicit layout (the bindless
    /// array has no implicit one) and the ray-query composer.
    fn rt_resolve(&self, device: &wgpu::Device, tex_layout: &wgpu::BindGroupLayout) -> &(wgpu::ComputePipeline, wgpu::BindGroupLayout) {
        self.rt_resolve.get_or_init(|| {
            let cs = wgpu::ShaderStages::COMPUTE;
            let tex = |binding| wgpu::BindGroupLayoutEntry {
                binding,
                visibility: cs,
                ty: wgpu::BindingType::Texture {
                    sample_type: wgpu::TextureSampleType::Float { filterable: false },
                    view_dimension: wgpu::TextureViewDimension::D2,
                    multisampled: false,
                },
                count: None,
            };
            let storage = |binding| wgpu::BindGroupLayoutEntry {
                binding,
                visibility: cs,
                ty: wgpu::BindingType::Buffer { ty: wgpu::BufferBindingType::Storage { read_only: true }, has_dynamic_offset: false, min_binding_size: None },
                count: None,
            };
            let out = |binding, format| wgpu::BindGroupLayoutEntry {
                binding,
                visibility: cs,
                ty: wgpu::BindingType::StorageTexture { access: wgpu::StorageTextureAccess::WriteOnly, format, view_dimension: wgpu::TextureViewDimension::D2 },
                count: None,
            };
            let layout = device.create_bind_group_layout(&wgpu::BindGroupLayoutDescriptor {
                label: Some("wgr_si_resolve_rt_layout"),
                entries: &[
                    wgpu::BindGroupLayoutEntry {
                        binding: 0,
                        visibility: cs,
                        ty: wgpu::BindingType::Buffer { ty: wgpu::BufferBindingType::Uniform, has_dynamic_offset: false, min_binding_size: None },
                        count: None,
                    },
                    tex(1),
                    tex(2),
                    storage(3),
                    out(4, ALBEDO_FORMAT),
                    out(5, ND_FORMAT),
                    out(6, VIS_FORMAT),
                    wgpu::BindGroupLayoutEntry { binding: 7, visibility: cs, ty: wgpu::BindingType::AccelerationStructure { vertex_return: false }, count: None },
                    storage(8),
                    storage(9),
                    storage(10),
                    storage(11),
                    storage(12),
                ],
            });
            let mut composer = crate::shaders::build_composer();
            composer.capabilities |= naga::valid::Capabilities::RAY_QUERY;
            let module = crate::shaders::compose_entry_with(&mut composer, "wgr_si_resolve_rt", &si_resolve_rt_source(), "gfx3d/si_resolve_rt.wgsl", &["SI_RT"]);
            let module = device.create_shader_module(wgpu::ShaderModuleDescriptor {
                label: Some("wgr_si_resolve_rt"),
                source: wgpu::ShaderSource::Naga(std::borrow::Cow::Owned(module)),
            });
            let pl = device.create_pipeline_layout(&wgpu::PipelineLayoutDescriptor {
                label: Some("wgr_si_resolve_rt"),
                bind_group_layouts: &[Some(&layout), Some(tex_layout)],
                immediate_size: 0,
            });
            let pipeline = device.create_compute_pipeline(&wgpu::ComputePipelineDescriptor {
                label: Some("wgr_si_resolve_rt"),
                layout: Some(&pl),
                module: &module,
                entry_point: Some("cs_resolve"),
                compilation_options: Default::default(),
                cache: None,
            });
            (pipeline, layout)
        })
    }

    pub fn settings(&self) -> &SiSettings {
        &self.settings
    }

    /// WGR_SI_BC is on (the adapter has BC and the switch is set).
    pub fn bc_on(&self) -> bool {
        self.bc.is_some()
    }

    /// Atlas bytes of `info` in the format this baker produces.
    pub fn bytes_of(&self, info: &SiInfo) -> u64 {
        if self.bc.is_some() { info.bytes_bc() } else { info.bytes() }
    }

    /// Warm load: the four BC atlases of a cached species straight from its blocks, no bake, no encode.
    pub fn from_cache(&self, device: &wgpu::Device, queue: &wgpu::Queue, info: SiInfo, key: u64, file: &[u8]) -> Option<SiAtlas> {
        self.bc.as_ref()?;
        let lv = super::si_bc::BcLevels::of(&info);
        let blocks = super::si_bc::cache_decode(file, key, &info, &lv)?;
        let textures = super::si_bc::bc_textures(device, &lv);
        super::si_bc::write_blocks(queue, &textures, &lv, &blocks);
        let views = textures.iter().map(|t| t.create_view(&Default::default())).collect();
        Some(SiAtlas { textures, views, info, bc: true, readback: None })
    }

    /// Bake one plant from `ranges` (its finest resident LOD out of the shared pool). Records and
    /// submits its own command buffer.
    #[allow(clippy::too_many_arguments)]
    pub fn bake(
        &self,
        device: &wgpu::Device,
        queue: &wgpu::Queue,
        bindless: &wgpu::BindGroup,
        samplers: &wgpu::BindGroup,
        vbuf: &wgpu::Buffer,
        ibuf: &wgpu::Buffer,
        ranges: &[BakeRange],
        info: SiInfo,
        rt_in: Option<&SiRt<'_>>,
        want_readback: bool,
    ) -> SiAtlas {
        use wgpu::util::DeviceExt;
        let n = info.frames;
        let [aw, ah] = info.atlas_size();
        // the scratch atlas within the portable 8192-texel limit
        let ss = self.settings.ss.min((8192 / aw.max(ah).max(1)).max(1));
        let (sw, sh) = (aw * ss, ah * ss);

        // the voxel grid over the plant's box
        let ext = [info.bmax[0] - info.bmin[0], info.bmax[1] - info.bmin[1], info.bmax[2] - info.bmin[2]];
        let edge = ext[0].max(ext[1]).max(ext[2]) / VOXELS;
        let dims = [
            ((ext[0] / edge).ceil() as u32).max(1),
            ((ext[1] / edge).ceil() as u32).max(1),
            ((ext[2] / edge).ceil() as u32).max(1),
        ];
        let box_min = [info.bmin[0], info.bmin[1], info.bmin[2], edge];
        let box_hi = [
            info.bmin[0] + dims[0] as f32 * edge,
            info.bmin[1] + dims[1] as f32 * edge,
            info.bmin[2] + dims[2] as f32 * edge,
        ];
        let voxels = device.create_buffer(&wgpu::BufferDescriptor {
            label: Some("wgr_si_bake_voxels"),
            size: (dims[0] * dims[1] * dims[2]) as u64 * 4,
            usage: wgpu::BufferUsages::STORAGE,
            mapped_at_creation: false,
        });

        // per-pass uniforms: n * n frames, then the three splat axes
        let crop_lo = [
            -1.0 + 2.0 * info.crop[0] as f32 / info.square as f32,
            -1.0 + 2.0 * info.crop[1] as f32 / info.square as f32,
        ];
        let crop = [
            crop_lo[0],
            crop_lo[1],
            crop_lo[0] + 2.0 * info.res[0] as f32 / info.square as f32,
            crop_lo[1] + 2.0 * info.res[1] as f32 / info.square as f32,
        ];
        let mut bytes = vec![0u8; self.pass_buf.size() as usize];
        let mut put = |slot: u32, p: BakePassGpu| {
            let off = (slot as u64 * self.pass_stride) as usize;
            bytes[off..off + std::mem::size_of::<BakePassGpu>()].copy_from_slice(bytemuck::bytes_of(&p));
        };
        let base = BakePassGpu {
            cell_n: [0.0, 0.0, n as f32, 0.0],
            crop,
            centre_radius: [info.centre[0], info.centre[1], info.centre[2], info.radius],
            box_min,
            box_max: [box_hi[0], box_hi[1], box_hi[2], 0.0],
            dims: [dims[0], dims[1], dims[2], 0],
        };
        for j in 0..n {
            for i in 0..n {
                put(j * n + i, BakePassGpu { cell_n: [i as f32, j as f32, n as f32, 0.0], ..base });
            }
        }
        let box_ext = [box_hi[0] - box_min[0], box_hi[1] - box_min[1], box_hi[2] - box_min[2]];
        for k in 0..3u32 {
            // the two screen axes of the splat along k (si_bake.wgsl vs_bake)
            let (a, b) = match k {
                0 => (box_ext[1], box_ext[2]),
                1 => (box_ext[0], box_ext[2]),
                _ => (box_ext[0], box_ext[1]),
            };
            let area = (a / SPLAT_PX as f32) * (b / SPLAT_PX as f32);
            put(n * n + k, BakePassGpu {
                cell_n: [0.0, 0.0, n as f32, 1.0 + k as f32],
                box_max: [box_hi[0], box_hi[1], box_hi[2], area],
                ..base
            });
        }
        queue.write_buffer(&self.pass_buf, 0, &bytes);

        let sections: Vec<BakeSectionGpu> = ranges
            .iter()
            .map(|r| BakeSectionGpu {
                texture_slot: r.texture_slot,
                sampler: r.sampler,
                alpha_ref: r.alpha_ref,
                flags: r.flags,
                uv0: r.uv0,
                colour0: r.colour0,
            })
            .collect();
        let section_buf = device.create_buffer_init(&wgpu::util::BufferInitDescriptor {
            label: Some("wgr_si_bake_sections"),
            contents: bytemuck::cast_slice(&sections),
            usage: wgpu::BufferUsages::STORAGE,
        });
        let bind = device.create_bind_group(&wgpu::BindGroupDescriptor {
            label: Some("wgr_si_bake_bind"),
            layout: &self.bake_layout,
            entries: &[
                wgpu::BindGroupEntry {
                    binding: 0,
                    resource: wgpu::BindingResource::Buffer(wgpu::BufferBinding {
                        buffer: &self.pass_buf,
                        offset: 0,
                        size: NonZeroU64::new(std::mem::size_of::<BakePassGpu>() as u64),
                    }),
                },
                wgpu::BindGroupEntry { binding: 1, resource: section_buf.as_entire_binding() },
                wgpu::BindGroupEntry { binding: 2, resource: voxels.as_entire_binding() },
            ],
        });

        let texture = |label: &str, format, w: u32, h: u32, mips: u32, usage| {
            device.create_texture(&wgpu::TextureDescriptor {
                label: Some(label),
                size: wgpu::Extent3d { width: w, height: h, depth_or_array_layers: 1 },
                mip_level_count: mips,
                sample_count: 1,
                dimension: wgpu::TextureDimension::D2,
                format,
                usage,
                view_formats: &[],
            })
        };
        let rt = wgpu::TextureUsages::RENDER_ATTACHMENT | wgpu::TextureUsages::TEXTURE_BINDING;
        let scratch_a = texture("wgr_si_scratch_albedo", SCRATCH_FORMAT, sw, sh, 1, rt);
        let scratch_n = texture("wgr_si_scratch_normal", SCRATCH_FORMAT, sw, sh, 1, rt);
        let depth = texture("wgr_si_scratch_depth", DEPTH_FORMAT, sw, sh, 1, wgpu::TextureUsages::RENDER_ATTACHMENT);
        let splat_depth = texture("wgr_si_splat_depth", DEPTH_FORMAT, SPLAT_PX, SPLAT_PX, 1, wgpu::TextureUsages::RENDER_ATTACHMENT);
        let atlas_usage =
            wgpu::TextureUsages::STORAGE_BINDING | wgpu::TextureUsages::TEXTURE_BINDING | wgpu::TextureUsages::COPY_SRC;
        let atlases = [
            texture("wgr_si_albedo", ALBEDO_FORMAT, aw, ah, info.mips, atlas_usage),
            texture("wgr_si_nd", ND_FORMAT, aw, ah, info.mips, atlas_usage),
            texture("wgr_si_vis", VIS_FORMAT, aw, ah, info.mips, atlas_usage),
        ];
        let sa_view = scratch_a.create_view(&Default::default());
        let sn_view = scratch_n.create_view(&Default::default());
        let depth_view = depth.create_view(&Default::default());
        let splat_view = splat_depth.create_view(&Default::default());
        let level = |t: &wgpu::Texture, l: u32| {
            t.create_view(&wgpu::TextureViewDescriptor { base_mip_level: l, mip_level_count: Some(1), ..Default::default() })
        };

        let mut enc = device.create_command_encoder(&wgpu::CommandEncoderDescriptor { label: Some("wgr_si_bake") });
        let draw_ranges = |rp: &mut wgpu::RenderPass<'_>| {
            for (k, r) in ranges.iter().enumerate() {
                if r.index_count > 0 {
                    rp.draw_indexed(r.first_index..r.first_index + r.index_count, r.base_vertex, k as u32..k as u32 + 1);
                }
            }
        };
        {
            let clear = wgpu::Operations { load: wgpu::LoadOp::Clear(wgpu::Color::TRANSPARENT), store: wgpu::StoreOp::Store };
            let mut rp = enc.begin_render_pass(&wgpu::RenderPassDescriptor {
                label: Some("wgr_si_bake_frames"),
                color_attachments: &[
                    Some(wgpu::RenderPassColorAttachment { view: &sa_view, depth_slice: None, resolve_target: None, ops: clear }),
                    Some(wgpu::RenderPassColorAttachment { view: &sn_view, depth_slice: None, resolve_target: None, ops: clear }),
                ],
                depth_stencil_attachment: Some(wgpu::RenderPassDepthStencilAttachment {
                    view: &depth_view,
                    depth_ops: Some(wgpu::Operations { load: wgpu::LoadOp::Clear(1.0), store: wgpu::StoreOp::Discard }),
                    stencil_ops: None,
                }),
                timestamp_writes: None,
                occlusion_query_set: None,
                multiview_mask: None,
            });
            rp.set_pipeline(&self.frame_pipeline);
            rp.set_bind_group(1, bindless, &[]);
            rp.set_bind_group(2, samplers, &[]);
            rp.set_vertex_buffer(0, vbuf.slice(..));
            rp.set_index_buffer(ibuf.slice(..), wgpu::IndexFormat::Uint32);
            let (fw, fh) = (info.res[0] * ss, info.res[1] * ss);
            for j in 0..n {
                for i in 0..n {
                    rp.set_viewport((i * fw) as f32, (j * fh) as f32, fw as f32, fh as f32, 0.0, 1.0);
                    rp.set_bind_group(0, &bind, &[((j * n + i) as u64 * self.pass_stride) as u32]);
                    draw_ranges(&mut rp);
                }
            }
        }
        {
            let mut rp = enc.begin_render_pass(&wgpu::RenderPassDescriptor {
                label: Some("wgr_si_bake_splat"),
                color_attachments: &[],
                depth_stencil_attachment: Some(wgpu::RenderPassDepthStencilAttachment {
                    view: &splat_view,
                    depth_ops: Some(wgpu::Operations { load: wgpu::LoadOp::Clear(1.0), store: wgpu::StoreOp::Discard }),
                    stencil_ops: None,
                }),
                timestamp_writes: None,
                occlusion_query_set: None,
                multiview_mask: None,
            });
            rp.set_pipeline(&self.splat_pipeline);
            rp.set_bind_group(1, bindless, &[]);
            rp.set_bind_group(2, samplers, &[]);
            rp.set_vertex_buffer(0, vbuf.slice(..));
            rp.set_index_buffer(ibuf.slice(..), wgpu::IndexFormat::Uint32);
            for k in 0..3u32 {
                rp.set_bind_group(0, &bind, &[((n * n + k) as u64 * self.pass_stride) as u32]);
                draw_ranges(&mut rp);
            }
        }
        // HW-RT: the pool windows' split words (the pool can outgrow one storage binding), and more rays: a
        // traced ray answers 0 or 1 where the voxel march answered a transmittance (WGR_SI_RT_RAYS, x4).
        let align = u64::from(device.limits().min_storage_buffer_offset_alignment.max(4));
        let lim = (u64::from(device.limits().max_storage_buffer_binding_size) / align) * align;
        let split = |b: &wgpu::Buffer| if b.size() > lim { (lim / 4) as u32 } else { u32::MAX };
        let ray_mul = if rt_in.is_some() {
            std::env::var("WGR_SI_RT_RAYS").ok().and_then(|v| v.trim().parse::<f32>().ok()).filter(|v| v.is_finite()).unwrap_or(4.0).clamp(1.0, 16.0)
        } else {
            1.0
        };
        let params = ResolveParamsGpu {
            centre_radius: [info.centre[0], info.centre[1], info.centre[2], info.radius],
            grid_ss: [n, ss, info.square, info.mips],
            res_crop: [info.res[0], info.res[1], info.crop[0], info.crop[1]],
            rays: [(self.settings.ao_rays as f32 * ray_mul).round(), self.settings.ao_range, (self.settings.vis_rays as f32 * ray_mul).round(), 0.0],
            box_min,
            box_max: [box_hi[0], box_hi[1], box_hi[2], if let Some(r) = rt_in { f32::from_bits(split(r.pool_i)) } else { 0.0 }],
            dims: [dims[0], dims[1], dims[2], if let Some(r) = rt_in { split(r.pool_v) } else { 0 }],
        };
        let params_buf = device.create_buffer_init(&wgpu::util::BufferInitDescriptor {
            label: Some("wgr_si_resolve_params"),
            contents: bytemuck::bytes_of(&params),
            usage: wgpu::BufferUsages::UNIFORM,
        });
        let views0 = [level(&atlases[0], 0), level(&atlases[1], 0), level(&atlases[2], 0)];
        if let Some(r) = rt_in {
            // HW-RT: the same resolve with traced rays (the voxel grid stays bound, unused).
            fn window_at(b: &wgpu::Buffer, w: u32, lim: u64) -> wgpu::BindingResource<'_> {
                let size = b.size();
                let (off, len) = if w == 0 { (0, size.min(lim)) } else if size > lim { (lim, (size - lim).min(lim)) } else { (0, size.min(256)) };
                wgpu::BindingResource::Buffer(wgpu::BufferBinding { buffer: b, offset: off, size: NonZeroU64::new(len) })
            }
            let (pipeline, layout) = self.rt_resolve(device, r.tex_layout);
            let bind = device.create_bind_group(&wgpu::BindGroupDescriptor {
                label: Some("wgr_si_resolve_rt_bind"),
                layout,
                entries: &[
                    wgpu::BindGroupEntry { binding: 0, resource: params_buf.as_entire_binding() },
                    wgpu::BindGroupEntry { binding: 1, resource: wgpu::BindingResource::TextureView(&sa_view) },
                    wgpu::BindGroupEntry { binding: 2, resource: wgpu::BindingResource::TextureView(&sn_view) },
                    wgpu::BindGroupEntry { binding: 3, resource: voxels.as_entire_binding() },
                    wgpu::BindGroupEntry { binding: 4, resource: wgpu::BindingResource::TextureView(&views0[0]) },
                    wgpu::BindGroupEntry { binding: 5, resource: wgpu::BindingResource::TextureView(&views0[1]) },
                    wgpu::BindGroupEntry { binding: 6, resource: wgpu::BindingResource::TextureView(&views0[2]) },
                    wgpu::BindGroupEntry { binding: 7, resource: r.tlas.as_binding() },
                    wgpu::BindGroupEntry { binding: 8, resource: r.geoms.as_entire_binding() },
                    wgpu::BindGroupEntry { binding: 9, resource: window_at(r.pool_v, 0, lim) },
                    wgpu::BindGroupEntry { binding: 10, resource: window_at(r.pool_i, 0, lim) },
                    wgpu::BindGroupEntry { binding: 11, resource: window_at(r.pool_v, 1, lim) },
                    wgpu::BindGroupEntry { binding: 12, resource: window_at(r.pool_i, 1, lim) },
                ],
            });
            let mut cp = enc.begin_compute_pass(&wgpu::ComputePassDescriptor { label: Some("wgr_si_resolve_rt"), timestamp_writes: None });
            cp.set_pipeline(pipeline);
            cp.set_bind_group(0, &bind, &[]);
            cp.set_bind_group(1, r.tex_bind, &[]);
            cp.dispatch_workgroups(aw.div_ceil(8), ah.div_ceil(8), 1);
        } else {
            let bind = device.create_bind_group(&wgpu::BindGroupDescriptor {
                label: Some("wgr_si_resolve_bind"),
                layout: &self.resolve_pipeline.get_bind_group_layout(0),
                entries: &[
                    wgpu::BindGroupEntry { binding: 0, resource: params_buf.as_entire_binding() },
                    wgpu::BindGroupEntry { binding: 1, resource: wgpu::BindingResource::TextureView(&sa_view) },
                    wgpu::BindGroupEntry { binding: 2, resource: wgpu::BindingResource::TextureView(&sn_view) },
                    wgpu::BindGroupEntry { binding: 3, resource: voxels.as_entire_binding() },
                    wgpu::BindGroupEntry { binding: 4, resource: wgpu::BindingResource::TextureView(&views0[0]) },
                    wgpu::BindGroupEntry { binding: 5, resource: wgpu::BindingResource::TextureView(&views0[1]) },
                    wgpu::BindGroupEntry { binding: 6, resource: wgpu::BindingResource::TextureView(&views0[2]) },
                ],
            });
            let mut cp = enc.begin_compute_pass(&wgpu::ComputePassDescriptor { label: Some("wgr_si_resolve"), timestamp_writes: None });
            cp.set_pipeline(&self.resolve_pipeline);
            cp.set_bind_group(0, &bind, &[]);
            cp.dispatch_workgroups(aw.div_ceil(8), ah.div_ceil(8), 1);
        }
        for l in 1..info.mips {
            let src = [level(&atlases[0], l - 1), level(&atlases[1], l - 1), level(&atlases[2], l - 1)];
            let dst = [level(&atlases[0], l), level(&atlases[1], l), level(&atlases[2], l)];
            let bind = device.create_bind_group(&wgpu::BindGroupDescriptor {
                label: Some("wgr_si_mip_bind"),
                layout: &self.mip_pipeline.get_bind_group_layout(0),
                entries: &[
                    wgpu::BindGroupEntry { binding: 0, resource: wgpu::BindingResource::TextureView(&src[0]) },
                    wgpu::BindGroupEntry { binding: 1, resource: wgpu::BindingResource::TextureView(&src[1]) },
                    wgpu::BindGroupEntry { binding: 2, resource: wgpu::BindingResource::TextureView(&src[2]) },
                    wgpu::BindGroupEntry { binding: 3, resource: wgpu::BindingResource::TextureView(&dst[0]) },
                    wgpu::BindGroupEntry { binding: 4, resource: wgpu::BindingResource::TextureView(&dst[1]) },
                    wgpu::BindGroupEntry { binding: 5, resource: wgpu::BindingResource::TextureView(&dst[2]) },
                ],
            });
            let mut cp = enc.begin_compute_pass(&wgpu::ComputePassDescriptor { label: Some("wgr_si_mip"), timestamp_writes: None });
            cp.set_pipeline(&self.mip_pipeline);
            cp.set_bind_group(0, &bind, &[]);
            cp.dispatch_workgroups((aw >> l).max(1).div_ceil(8), (ah >> l).max(1).div_ceil(8), 1);
        }
        if let Some(bc) = &self.bc {
            // WGR_SI_BC: encode every level of the baked atlases, copy the blocks into the BC textures
            // and drop the uncompressed ones (they live only until this submit completes).
            let lv = super::si_bc::BcLevels::of(&info);
            let blocks = bc.encode(device, &mut enc, [&atlases[0], &atlases[1], &atlases[2]], &lv);
            let textures = super::si_bc::bc_textures(device, &lv);
            super::si_bc::copy_blocks_to_textures(&mut enc, &blocks, &textures, &lv);
            let readback = want_readback.then(|| {
                let mut mk = |b: &wgpu::Buffer| {
                    let s = device.create_buffer(&wgpu::BufferDescriptor {
                        label: Some("wgr_si_bc_readback"),
                        size: b.size(),
                        usage: wgpu::BufferUsages::COPY_DST | wgpu::BufferUsages::MAP_READ,
                        mapped_at_creation: false,
                    });
                    enc.copy_buffer_to_buffer(b, 0, &s, 0, b.size());
                    s
                };
                [mk(&blocks[0]), mk(&blocks[1]), mk(&blocks[2]), mk(&blocks[3])]
            });
            queue.submit([enc.finish()]);
            let views = textures.iter().map(|t| t.create_view(&Default::default())).collect();
            return SiAtlas { textures, views, info, bc: true, readback };
        }
        queue.submit([enc.finish()]);
        let views = atlases.iter().map(|t| t.create_view(&Default::default())).collect();
        SiAtlas { textures: atlases.into(), views, info, bc: false, readback: None }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    // HW-RT: the SI_RT resolve composes and validates with ray queries; the plain one never mentions them.
    #[test]
    fn si_resolve_rt_variant_composes_and_validates() {
        let mut composer = crate::shaders::build_composer();
        composer.capabilities |= naga::valid::Capabilities::RAY_QUERY;
        let module = crate::shaders::compose_entry_with(&mut composer, "t", &si_resolve_rt_source(), "gfx3d/si_resolve_rt.wgsl", &["SI_RT"]);
        let mut v = naga::valid::Validator::new(naga::valid::ValidationFlags::all(), naga::valid::Capabilities::all());
        v.validate(&module).expect("si_resolve SI_RT validates");
        let mut plain = crate::shaders::build_composer();
        let m2 = crate::shaders::compose_entry_with(&mut plain, "t2", include_str!("si_resolve.wgsl"), "gfx3d/si_resolve.wgsl", &[]);
        assert!(!format!("{:?}", m2.global_variables).contains("si_tlas"));
    }

    fn settings() -> SiSettings {
        SiSettings {
            frames: 4,
            texel: 0.1,
            max_res: 32,
            ss: 2,
            ao_rays: 4,
            ao_range: 1.5,
            vis_rays: 8,
            budget_bytes: 64 << 20,
            per_frame: 1,
        }
    }

    #[test]
    fn frame_res_crops_about_the_centre_in_whole_coarsest_texels() {
        let mips = atlas_mips(128);
        assert_eq!(mips, 5, "128, 64, 32, 16, 8");
        // a tall narrow tree: a quarter of the square across, all of it up
        let (res, crop) = frame_res(128, mips, 16.0, 64.0);
        assert_eq!(res[1], 128);
        assert!(res[0] < 128 && res[0] >= 2 * (16 + 17), "across {res:?}");
        assert_eq!(res[0] % 16, 0, "whole coarsest texels");
        assert_eq!(crop[0] * 2 + res[0], 128, "centred");
        assert_eq!(crop[0] % 16, 0, "the crop starts on a coarsest texel");
        let s = SiSettings::from_env();
        assert_eq!(s.square_for(13.0) % 16, 0);
        assert!(s.square_for(1000.0) <= s.max_res && s.square_for(0.01) >= 32);
    }

    #[test]
    fn layout_holds_the_plant_and_its_bytes() {
        let i = SiInfo::layout(&SiSettings::from_env(), [-4.0, 0.0, -4.0], [4.0, 24.0, 4.0], 4.0);
        assert!(i.radius > 12.0 && i.radius < 14.0);
        assert!(i.res[0] < i.res[1], "a tree is narrower than tall: {:?}", i.res);
        assert!(i.ext[0] >= 4.0 && i.ext[1] >= i.radius * 0.99, "the frame holds the plant: {:?}", i.ext);
        assert!(i.bytes() < 16 << 20, "{} bytes per species", i.bytes());
    }

    // A bindless pair like the renderer's (one texture, eight samplers), for the device tests.
    fn bindless(
        device: &wgpu::Device,
        view: &wgpu::TextureView,
    ) -> (wgpu::BindGroupLayout, wgpu::BindGroupLayout, wgpu::BindGroup, wgpu::BindGroup) {
        let tl = device.create_bind_group_layout(&wgpu::BindGroupLayoutDescriptor {
            label: None,
            entries: &[wgpu::BindGroupLayoutEntry {
                binding: 0,
                visibility: wgpu::ShaderStages::VERTEX_FRAGMENT,
                ty: wgpu::BindingType::Texture {
                    sample_type: wgpu::TextureSampleType::Float { filterable: true },
                    view_dimension: wgpu::TextureViewDimension::D2,
                    multisampled: false,
                },
                count: std::num::NonZeroU32::new(1),
            }],
        });
        let sl = device.create_bind_group_layout(&wgpu::BindGroupLayoutDescriptor {
            label: None,
            entries: &[wgpu::BindGroupLayoutEntry {
                binding: 0,
                visibility: wgpu::ShaderStages::VERTEX_FRAGMENT,
                ty: wgpu::BindingType::Sampler(wgpu::SamplerBindingType::Filtering),
                count: std::num::NonZeroU32::new(8),
            }],
        });
        let sampler = device.create_sampler(&wgpu::SamplerDescriptor {
            mag_filter: wgpu::FilterMode::Linear,
            min_filter: wgpu::FilterMode::Linear,
            mipmap_filter: wgpu::MipmapFilterMode::Linear,
            ..Default::default()
        });
        let samplers: Vec<&wgpu::Sampler> = (0..8).map(|_| &sampler).collect();
        let tb = device.create_bind_group(&wgpu::BindGroupDescriptor {
            label: None,
            layout: &tl,
            entries: &[wgpu::BindGroupEntry { binding: 0, resource: wgpu::BindingResource::TextureViewArray(&[view]) }],
        });
        let sb = device.create_bind_group(&wgpu::BindGroupDescriptor {
            label: None,
            layout: &sl,
            entries: &[wgpu::BindGroupEntry { binding: 0, resource: wgpu::BindingResource::SamplerArray(&samplers) }],
        });
        (tl, sl, tb, sb)
    }

    fn read_texture(device: &wgpu::Device, queue: &wgpu::Queue, t: &wgpu::Texture, bpp: u32) -> (Vec<u8>, u32) {
        let (w, h) = (t.width(), t.height());
        let row = (w * bpp).div_ceil(wgpu::COPY_BYTES_PER_ROW_ALIGNMENT) * wgpu::COPY_BYTES_PER_ROW_ALIGNMENT;
        let buf = device.create_buffer(&wgpu::BufferDescriptor {
            label: None,
            size: (row * h) as u64,
            usage: wgpu::BufferUsages::COPY_DST | wgpu::BufferUsages::MAP_READ,
            mapped_at_creation: false,
        });
        let mut enc = device.create_command_encoder(&Default::default());
        enc.copy_texture_to_buffer(
            t.as_image_copy(),
            wgpu::TexelCopyBufferInfo {
                buffer: &buf,
                layout: wgpu::TexelCopyBufferLayout { offset: 0, bytes_per_row: Some(row), rows_per_image: Some(h) },
            },
            wgpu::Extent3d { width: w, height: h, depth_or_array_layers: 1 },
        );
        queue.submit([enc.finish()]);
        let slice = buf.slice(..);
        let (tx, rx) = std::sync::mpsc::channel();
        slice.map_async(wgpu::MapMode::Read, move |r| {
            let _ = tx.send(r);
        });
        device.poll(wgpu::PollType::wait_indefinitely()).unwrap();
        rx.recv().unwrap().unwrap();
        let bytes = slice.get_mapped_range().expect("mapped").to_vec();
        (bytes, row)
    }

    fn f16_at(b: &[u8], i: usize) -> f32 {
        let h = u16::from_le_bytes([b[i], b[i + 1]]) as u32;
        let (s, e, m) = ((h >> 15) & 1, (h >> 10) & 31, h & 1023);
        let v = if e == 0 { m as f32 / 1024.0 * 2f32.powi(-14) } else { (1.0 + m as f32 / 1024.0) * 2f32.powi(e as i32 - 15) };
        if s == 1 { -v } else { v }
    }

    // The whole bake on a real device, read back: a green leaf disc on a two-sided card facing +z.
    // The frame looking from +z and the one from -z hold the disc at their centre; the frame from +x
    // sees the card edge-on and stays (nearly) empty. That pins the grid convention (which cell holds
    // which direction), the frame basis and crop, the material read and the bindless sample.
    #[test]
    fn bake_puts_each_view_in_its_cell() {
        let Some((device, queue)) = crate::gfx3d::gi::tests::headless_five_groups() else {
            return;
        };
        use wgpu::util::DeviceExt;
        let mut texels = vec![0u8; 16 * 16 * 4];
        for y in 0..16 {
            for x in 0..16 {
                let (dx, dy) = (x as f32 - 7.5, y as f32 - 7.5);
                let i = (y * 16 + x) * 4;
                texels[i..i + 4].copy_from_slice(&[40, 200, 60, if dx * dx + dy * dy < 49.0 { 255 } else { 0 }]);
            }
        }
        let leaf = device.create_texture_with_data(
            &queue,
            &wgpu::TextureDescriptor {
                label: None,
                size: wgpu::Extent3d { width: 16, height: 16, depth_or_array_layers: 1 },
                mip_level_count: 1,
                sample_count: 1,
                dimension: wgpu::TextureDimension::D2,
                format: wgpu::TextureFormat::Rgba8Unorm,
                usage: wgpu::TextureUsages::TEXTURE_BINDING,
                view_formats: &[],
            },
            Default::default(),
            &texels,
        );
        let leaf_view = leaf.create_view(&Default::default());
        let (tl, sl, tb, sb) = bindless(&device, &leaf_view);
        // a 2 x 2 m card in the xy plane standing on the origin
        let v = |x: f32, y: f32, u: f32, w: f32| crate::ffi::WgrMeshVertex {
            pos: glam::Vec3::new(x, y, 0.0),
            norm: glam::Vec3::new(0.0, 0.0, 1.0),
            uv: glam::Vec2::new(u, w),
            conform: 0,
            tangent: glam::Vec3::ZERO,
            binormal: glam::Vec3::ZERO,
            uv1: glam::Vec2::new(u, w),
        };
        let verts = [v(-1.0, 0.0, 0.0, 1.0), v(1.0, 0.0, 1.0, 1.0), v(1.0, 2.0, 1.0, 0.0), v(-1.0, 2.0, 0.0, 0.0)];
        let indices: [u32; 6] = [0, 1, 2, 0, 2, 3];
        let vbuf = device.create_buffer_init(&wgpu::util::BufferInitDescriptor {
            label: None,
            contents: bytemuck::cast_slice(&verts),
            usage: wgpu::BufferUsages::VERTEX,
        });
        let ibuf = device.create_buffer_init(&wgpu::util::BufferInitDescriptor {
            label: None,
            contents: bytemuck::cast_slice(&indices),
            usage: wgpu::BufferUsages::INDEX,
        });
        let s = settings();
        let mut composer = crate::shaders::build_composer();
        let baker = SiBaker::new(&device, &mut composer, &tl, &sl, super::super::BAKED_VERT_SIZE, s);
        let info = SiInfo::layout(&s, [-1.0, 0.0, -0.01], [1.0, 2.0, 0.01], 1.0);
        let range = BakeRange {
            first_index: 0,
            index_count: 6,
            base_vertex: 0,
            texture_slot: 0,
            sampler: 0,
            alpha_ref: 0.5,
            flags: 0,
            uv0: [1.0, 1.0, 0.0, 0.0],
            colour0: [1.0; 4],
        };
        let atlas = baker.bake(&device, &queue, &tb, &sb, &vbuf, &ibuf, &[range], info, None, false);
        let (px, row) = read_texture(&device, &queue, &atlas.textures[0], 4);
        let (nd, nrow) = read_texture(&device, &queue, &atlas.textures[1], 8);
        let [rx, ry] = info.res;
        let cover = |cx: u32, cy: u32, x: u32, y: u32| f16_at(&nd, ((cy * ry + y) * nrow + (cx * rx + x) * 8 + 6) as usize);
        let albedo = |cx: u32, cy: u32, x: u32, y: u32| {
            let i = ((cy * ry + y) * row + (cx * rx + x) * 4) as usize;
            [px[i], px[i + 1], px[i + 2], px[i + 3]]
        };
        let covered = |cx: u32, cy: u32| {
            (0..ry).flat_map(|y| (0..rx).map(move |x| (x, y))).filter(|&(x, y)| cover(cx, cy, x, y) > 0.0).count()
        };
        let n = s.frames - 1;
        // si_hemi_oct_encode: +z -> (1, 0) -> cell (N-1, 0); -z -> (0, 1) -> cell (0, N-1); +x -> (N-1, N-1)
        for (name, cx, cy) in [("+z", n, 0), ("-z", 0, n)] {
            let c = albedo(cx, cy, rx / 2, ry / 2);
            assert!(cover(cx, cy, rx / 2, ry / 2) > 0.9, "{name} frame: the card's centre is not covered");
            // sqrt(linear green): high green, low red / blue
            assert!(c[1] > 180 && c[0] < 110 && c[2] < 120, "{name} frame: centre is not the leaf green: {c:?}");
            assert!(covered(cx, cy) > (rx * ry / 10) as usize, "{name} frame: too little of the disc baked ({})", covered(cx, cy));
        }
        assert!(covered(n, n) <= (rx * ry / 20) as usize, "+x sees the card edge-on, yet {} texels are covered", covered(n, n));
    }

    // Every entry point carrying the impostor branch through naga's BACKEND on a real device (naga's
    // validator passing is not this: "Expression [n] is not cached" and its kin surface at pipeline
    // creation, which otherwise means at renderer start-up in the owner's game).
    #[test]
    fn si_branches_survive_the_naga_backend() {
        // the adapter's own limits: the colour shader binds more fragment textures than the defaults
        let instance = wgpu::Instance::new(wgpu::InstanceDescriptor::new_without_display_handle_from_env());
        let Ok(adapter) = pollster::block_on(instance.request_adapter(&wgpu::RequestAdapterOptions {
            power_preference: wgpu::PowerPreference::default(),
            compatible_surface: None,
            force_fallback_adapter: false,
            apply_limit_buckets: false,
        })) else {
            return;
        };
        let features = wgpu::Features::TEXTURE_BINDING_ARRAY
            | wgpu::Features::SAMPLED_TEXTURE_AND_STORAGE_BUFFER_ARRAY_NON_UNIFORM_INDEXING
            | wgpu::Features::PARTIALLY_BOUND_BINDING_ARRAY;
        if !adapter.features().contains(features) {
            return;
        }
        let Ok((device, _queue)) = pollster::block_on(adapter.request_device(&wgpu::DeviceDescriptor {
            required_features: features,
            required_limits: adapter.limits(),
            ..Default::default()
        })) else {
            return;
        };
        let scope = device.push_error_scope(wgpu::ErrorFilter::Validation);
        let mut composer = crate::shaders::build_composer();
        let attrs = wgpu::vertex_attr_array![0 => Float32x3, 1 => Float32x3, 2 => Float32x2, 5 => Uint32, 7 => Float32x2];
        let vbuffers = [Some(wgpu::VertexBufferLayout {
            array_stride: super::super::BAKED_VERT_SIZE,
            step_mode: wgpu::VertexStepMode::Vertex,
            attributes: &attrs,
        })];
        let module = crate::shaders::make_module(
            &device,
            &mut composer,
            "si_driven_test",
            include_str!("gpu_driven.wgsl"),
            "gfx3d/gpu_driven.wgsl",
        );
        for (fs, format) in [
            ("fs_gpu", wgpu::TextureFormat::Rgba16Float),
            ("fs_gpu_prepass", wgpu::TextureFormat::Rg16Float),
            ("fs_gpu_prepass_a2c", wgpu::TextureFormat::Rgba16Float),
        ] {
            let _ = device.create_render_pipeline(&wgpu::RenderPipelineDescriptor {
                label: Some(fs),
                layout: None,
                vertex: wgpu::VertexState {
                    module: &module,
                    entry_point: Some("vs_gpu"),
                    compilation_options: Default::default(),
                    buffers: &vbuffers,
                },
                primitive: Default::default(),
                depth_stencil: Some(wgpu::DepthStencilState {
                    format: wgpu::TextureFormat::Depth32Float,
                    depth_write_enabled: Some(true),
                    depth_compare: Some(wgpu::CompareFunction::GreaterEqual),
                    stencil: Default::default(),
                    bias: Default::default(),
                }),
                multisample: Default::default(),
                fragment: Some(wgpu::FragmentState {
                    module: &module,
                    entry_point: Some(fs),
                    compilation_options: Default::default(),
                    targets: &[Some(wgpu::ColorTargetState { format, blend: None, write_mask: wgpu::ColorWrites::ALL })],
                }),
                multiview_mask: None,
                cache: None,
            });
        }
        let err = pollster::block_on(scope.pop());
        assert!(err.is_none(), "an impostor entry point failed in the backend: {err:?}");
    }
}
