// SMK-038: a camera-anchored volumetric smoke field, as an alternative to the 2001
// billboards rather than a replacement for them. See smoke_volume.wgsl for the five passes
// and why injection scatters instead of gathering.
//
// WHAT THIS BUYS THAT SMK-037 CANNOT. Soft particles fix the EDGE of a billboard. They do
// not give it an interior, a silhouette that survives the camera moving, or light marched
// through an actual density field -- a sprite has no field to march. Every sprite in a
// plume is also the same round texture at the same screen-space roll, so a column reads as
// repeated identical puffs however well its edges are feathered. A froxel grid has none of
// those problems by construction, and it pays for them with a fixed per-frame cost that
// does not care how many particles there are.
//
// EVERYTHING IS OFF UNLESS ASKED. `record` returns immediately when the mode is Legacy, and
// nothing here allocates until the first frame that actually runs.

/// Grid dimensions in cells. 128 x 64 x 128 at the default 1 m cell is a 128 m box, 64 m
/// tall, centred on the camera -- which covers the plume the player is standing in and not
/// the one across the valley. The cell size is a lever, so trading resolution for reach is
/// one slider; the DIMENSIONS are fixed because they size the accumulator and the texture.
pub const GRID_W: u32 = 128;
pub const GRID_H: u32 = 64;
pub const GRID_D: u32 = 128;
const CELL_COUNT: u32 = GRID_W * GRID_H * GRID_D;

/// Rgba16Float: the widest format that is both storage-writable and FILTERABLE in core
/// WebGPU. The march samples the field trilinearly, so filterable is not optional, which
/// rules out R32Float; r16float is not a core storage format at all.
const FIELD_FORMAT: wgpu::TextureFormat = wgpu::TextureFormat::Rgba16Float;
const MARCH_FORMAT: wgpu::TextureFormat = wgpu::TextureFormat::Rgba16Float;

/// Particle cap. The ground-shadow path caps at 512 because its cost is per shadow texel
/// TIMES per blob; injection is per blob only, so it can afford four times as many, which
/// is what a burning village actually produces.
pub const MAX_BLOBS: usize = 2048;
/// FIRE-GHOSTS: slots for the smoke of fire boxes given up to new bursts, and puffs per slot (a
/// 6 x 8 x 6 lattice over the box, fire_ghost.wgsl).
pub const GHOST_SLOTS: usize = 24;
pub const GHOST_PUFFS: usize = 288;

/// FIRE-GHOSTS: one box's smoke handed over to the field (`FireSystem::take_ghosts`).
#[derive(Clone, Copy, Debug)]
pub struct GhostRequest {
    pub slot: usize,
    /// how the box drifted (m/s): the wind's share and the rise
    pub drift: [f32; 3],
    /// the box's fade when it was given up, and the seconds its smoke had left
    pub strength: f32,
    pub life: f32,
    /// its world bounds then
    pub lo: [f32; 3],
    pub hi: [f32; 3],
}

#[derive(Clone, Copy, Default)]
struct Ghost {
    active: bool,
    age: f32,
    req: Option<GhostRequest>,
    /// SMOKE-WIND: how far its puffs have drifted (m), and how fast they drift now. The drift was
    /// the box's at hand-over times the age, so a ghost kept the wind of that moment for good.
    offset: [f32; 3],
    vel: [f32; 3],
}

/// How much a ghost's puffs swell per second (they spread as they thin).
const GHOST_SWELL: f32 = 0.015;
/// GHOST-SCATTER: how fast (radii per second) each puff of a ghost wanders off on its own heading.
const GHOST_WANDER: f32 = 0.08;

#[repr(C)]
#[derive(Clone, Copy, bytemuck::Pod, bytemuck::Zeroable)]
struct GhostParams {
    slots: [[f32; 4]; 2 * GHOST_SLOTS],
    info: [f32; 4],
}

/// One smoke particle, byte-identical to `WgrSmokeShadowBlob` / `sky::SmokeShadowBlob` so
/// the C++ side can fill one array and hand it to either consumer.
#[repr(C)]
#[derive(Clone, Copy, Default, bytemuck::Pod, bytemuck::Zeroable)]
pub struct SmokeBlob {
    /// xyz world position, w radius in metres.
    pub pos_radius: [f32; 4],
    /// x optical density, y height above ground, zw unused.
    pub density: [f32; 4],
}

/// The live tuning the dev panel edits, mirroring `WgrSmokeVolumeParams`.
#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct Tuning {
    /// 0 = legacy billboards only (this module does nothing), 1 = volumetric, 2 = both
    /// (a debug view: the billboards are left drawing so the two can be compared in one
    /// frame; it double-counts the smoke and is not a shipping setting).
    pub mode: u32,
    pub cell_size: f32,
    pub march_steps: u32,
    pub sun_steps: u32,
    pub sun_step_len: f32,
    pub density: f32,
    pub extinction: f32,
    pub albedo: f32,
    pub anisotropy: f32,
    pub self_shadow: f32,
    pub jitter: f32,
    /// 1 = march at render resolution, 2 = half (the standard cost control).
    pub scale: u32,
}

impl Default for Tuning {
    fn default() -> Self {
        Tuning {
            mode: 0,
            cell_size: 1.0,
            march_steps: 48,
            sun_steps: 4,
            sun_step_len: 1.5,
            density: 0.3,
            extinction: 1.0,
            albedo: 0.9,
            anisotropy: 0.35,
            self_shadow: 1.0,
            jitter: 1.0,
            scale: 2,
        }
    }
}

#[repr(C)]
#[derive(Clone, Copy, Default, bytemuck::Pod, bytemuck::Zeroable)]
struct GpuParams {
    origin_cell: [f32; 4],
    dims_steps: [f32; 4],
    cam_albedo: [f32; 4],
    sun_dir_steps: [f32; 4],
    sun_radiance: [f32; 4],
    ambient_ext: [f32; 4],
    tune: [f32; 4],
    sizes: [f32; 4],
    inv_view_proj: [f32; 16],
    counts: [u32; 4],
}

pub struct SmokeVolume {
    params_buf: wgpu::Buffer,
    accum_buf: wgpu::Buffer,
    blob_buf: wgpu::Buffer,
    // Owns the 3D texture; only the view is ever bound.
    _field: wgpu::Texture,
    field_view: wgpu::TextureView,
    field_sampler: wgpu::Sampler,

    compute_bind: wgpu::BindGroup,
    clear_pipeline: wgpu::ComputePipeline,
    inject_pipeline: wgpu::ComputePipeline,
    resolve_pipeline: wgpu::ComputePipeline,

    // Two group-1 layouts, because the two entry points read DIFFERENT things and the march
    // must not have its own render target bound: fs_march uses the field, its sampler and the
    // scene depth; fs_composite uses the scene depth and the march result.
    march_g1: wgpu::BindGroupLayout,
    comp_g1: wgpu::BindGroupLayout,
    march_g0_bind: wgpu::BindGroup,
    march_pipeline: wgpu::RenderPipeline,
    composite_pipeline: wgpu::RenderPipeline,
    /// AA-SMOKE-MS: the MSAA composite split per sample (main + edge draw, group 1 adds the
    /// multisampled scene depth at binding 4). None at 1x or with WGR_SMOKE_COMPOSITE_MS=0.
    composite_ms: Option<(wgpu::BindGroupLayout, wgpu::RenderPipeline, wgpu::RenderPipeline)>,

    /// Half-res (or full-res) march target, resized with the render target.
    march_target: Option<(wgpu::Texture, wgpu::TextureView)>,
    march_size: (u32, u32),

    pub tuning: Tuning,
    blob_count: u32,
    /// Set once a frame has actually recorded the passes, so the dev panel can tell
    /// "switched on but nothing reached it" from "switched on and marching".
    pub frames_marched: u64,
    pub last_blob_count: u32,
    /// FIRE-FROXEL: the field's min corner (world) as the last record placed it, and the
    /// puffs' world bounds this frame
    last_origin: [f32; 3],
    blob_bounds: Option<([f32; 3], [f32; 3])>,
    /// FIRE-GHOSTS (see `GhostRequest`)
    ghost_base: wgpu::Buffer,
    ghost_params: wgpu::Buffer,
    ghost_bind: wgpu::BindGroup,
    ghost_pipeline: wgpu::ComputePipeline,
    ghosts: [Ghost; GHOST_SLOTS],
    last_record: Option<std::time::Instant>,
    /// SMOKE-WIND: the weather's wind now (m/s, world), for the ghosts' drift
    wind: Option<[f32; 3]>,
}

impl SmokeVolume {
    /// `sample_count` is the SCENE target's MSAA count. The march renders to its own 1x
    /// target, but the composite blends straight into the scene, so that pipeline has to
    /// match or wgpu rejects the set_pipeline outright.
    pub fn new(
        device: &wgpu::Device,
        color_format: wgpu::TextureFormat,
        sample_count: u32,
    ) -> Self {
        let shader = device.create_shader_module(wgpu::ShaderModuleDescriptor {
            label: Some("wgr_smoke_volume_shader"),
            source: wgpu::ShaderSource::Wgsl(include_str!("smoke_volume.wgsl").into()),
        });

        let params_buf = device.create_buffer(&wgpu::BufferDescriptor {
            label: Some("wgr_smoke_volume_params"),
            size: std::mem::size_of::<GpuParams>() as u64,
            usage: wgpu::BufferUsages::UNIFORM | wgpu::BufferUsages::COPY_DST,
            mapped_at_creation: false,
        });
        let accum_buf = device.create_buffer(&wgpu::BufferDescriptor {
            label: Some("wgr_smoke_volume_accum"),
            // FIRE-002: two lanes per cell, the density and the density-weighted albedo
            size: (CELL_COUNT as u64) * 8,
            usage: wgpu::BufferUsages::STORAGE,
            mapped_at_creation: false,
        });
        let blob_buf = device.create_buffer(&wgpu::BufferDescriptor {
            label: Some("wgr_smoke_volume_blobs"),
            // FIRE-GHOSTS: the ghosts' puffs are written after the frame's own
            size: ((MAX_BLOBS + GHOST_SLOTS * GHOST_PUFFS) * std::mem::size_of::<SmokeBlob>()) as u64,
            usage: wgpu::BufferUsages::STORAGE | wgpu::BufferUsages::COPY_DST,
            mapped_at_creation: false,
        });

        let field = device.create_texture(&wgpu::TextureDescriptor {
            label: Some("wgr_smoke_volume_field"),
            size: wgpu::Extent3d {
                width: GRID_W,
                height: GRID_H,
                depth_or_array_layers: GRID_D,
            },
            mip_level_count: 1,
            sample_count: 1,
            dimension: wgpu::TextureDimension::D3,
            format: FIELD_FORMAT,
            usage: wgpu::TextureUsages::STORAGE_BINDING | wgpu::TextureUsages::TEXTURE_BINDING,
            view_formats: &[],
        });
        let field_view = field.create_view(&wgpu::TextureViewDescriptor {
            label: Some("wgr_smoke_volume_field_view"),
            dimension: Some(wgpu::TextureViewDimension::D3),
            ..Default::default()
        });
        let field_sampler = device.create_sampler(&wgpu::SamplerDescriptor {
            label: Some("wgr_smoke_volume_sampler"),
            address_mode_u: wgpu::AddressMode::ClampToEdge,
            address_mode_v: wgpu::AddressMode::ClampToEdge,
            address_mode_w: wgpu::AddressMode::ClampToEdge,
            mag_filter: wgpu::FilterMode::Linear,
            min_filter: wgpu::FilterMode::Linear,
            mipmap_filter: wgpu::MipmapFilterMode::Nearest,
            ..Default::default()
        });

        // --- compute set: params + accumulator + blobs + the field as a storage image.
        let compute_layout = device.create_bind_group_layout(&wgpu::BindGroupLayoutDescriptor {
            label: Some("wgr_smoke_volume_compute_layout"),
            entries: &[
                wgpu::BindGroupLayoutEntry {
                    binding: 0,
                    visibility: wgpu::ShaderStages::COMPUTE,
                    ty: wgpu::BindingType::Buffer {
                        ty: wgpu::BufferBindingType::Uniform,
                        has_dynamic_offset: false,
                        min_binding_size: None,
                    },
                    count: None,
                },
                wgpu::BindGroupLayoutEntry {
                    binding: 1,
                    visibility: wgpu::ShaderStages::COMPUTE,
                    ty: wgpu::BindingType::Buffer {
                        ty: wgpu::BufferBindingType::Storage { read_only: false },
                        has_dynamic_offset: false,
                        min_binding_size: None,
                    },
                    count: None,
                },
                wgpu::BindGroupLayoutEntry {
                    binding: 2,
                    visibility: wgpu::ShaderStages::COMPUTE,
                    ty: wgpu::BindingType::Buffer {
                        ty: wgpu::BufferBindingType::Storage { read_only: true },
                        has_dynamic_offset: false,
                        min_binding_size: None,
                    },
                    count: None,
                },
                wgpu::BindGroupLayoutEntry {
                    binding: 3,
                    visibility: wgpu::ShaderStages::COMPUTE,
                    ty: wgpu::BindingType::StorageTexture {
                        access: wgpu::StorageTextureAccess::WriteOnly,
                        format: FIELD_FORMAT,
                        view_dimension: wgpu::TextureViewDimension::D3,
                    },
                    count: None,
                },
            ],
        });
        let compute_bind = device.create_bind_group(&wgpu::BindGroupDescriptor {
            label: Some("wgr_smoke_volume_compute_bind"),
            layout: &compute_layout,
            entries: &[
                wgpu::BindGroupEntry {
                    binding: 0,
                    resource: params_buf.as_entire_binding(),
                },
                wgpu::BindGroupEntry {
                    binding: 1,
                    resource: accum_buf.as_entire_binding(),
                },
                wgpu::BindGroupEntry {
                    binding: 2,
                    resource: blob_buf.as_entire_binding(),
                },
                wgpu::BindGroupEntry {
                    binding: 3,
                    resource: wgpu::BindingResource::TextureView(&field_view),
                },
            ],
        });
        let compute_pipeline_layout =
            device.create_pipeline_layout(&wgpu::PipelineLayoutDescriptor {
                label: Some("wgr_smoke_volume_compute_pl"),
                bind_group_layouts: &[Some(&compute_layout)],
                immediate_size: 0,
            });
        let make_compute = |entry: &str, label: &str| {
            device.create_compute_pipeline(&wgpu::ComputePipelineDescriptor {
                label: Some(label),
                layout: Some(&compute_pipeline_layout),
                module: &shader,
                entry_point: Some(entry),
                compilation_options: Default::default(),
                cache: crate::pipeline_cache::get(&device),
            })
        };
        // FIRE-GHOSTS: group 2 alone (the frame's puff buffer is written here, read-only in group 0)
        let ghost_base = device.create_buffer(&wgpu::BufferDescriptor {
            label: Some("wgr_smoke_volume_ghost_base"),
            size: (GHOST_SLOTS * GHOST_PUFFS * std::mem::size_of::<SmokeBlob>()) as u64,
            usage: wgpu::BufferUsages::STORAGE,
            mapped_at_creation: false,
        });
        let ghost_params = device.create_buffer(&wgpu::BufferDescriptor {
            label: Some("wgr_smoke_volume_ghost_params"),
            size: std::mem::size_of::<GhostParams>() as u64,
            usage: wgpu::BufferUsages::UNIFORM | wgpu::BufferUsages::COPY_DST,
            mapped_at_creation: false,
        });
        let storage = |binding: u32, read_only: bool| wgpu::BindGroupLayoutEntry {
            binding,
            visibility: wgpu::ShaderStages::COMPUTE,
            ty: wgpu::BindingType::Buffer { ty: wgpu::BufferBindingType::Storage { read_only }, has_dynamic_offset: false, min_binding_size: None },
            count: None,
        };
        let ghost_layout = device.create_bind_group_layout(&wgpu::BindGroupLayoutDescriptor {
            label: Some("wgr_smoke_volume_ghost_layout"),
            entries: &[
                wgpu::BindGroupLayoutEntry {
                    binding: 0,
                    visibility: wgpu::ShaderStages::COMPUTE,
                    ty: wgpu::BindingType::Buffer { ty: wgpu::BufferBindingType::Uniform, has_dynamic_offset: false, min_binding_size: None },
                    count: None,
                },
                storage(1, true),
                storage(2, false),
            ],
        });
        let ghost_bind = device.create_bind_group(&wgpu::BindGroupDescriptor {
            label: Some("wgr_smoke_volume_ghost_bind"),
            layout: &ghost_layout,
            entries: &[
                wgpu::BindGroupEntry { binding: 0, resource: ghost_params.as_entire_binding() },
                wgpu::BindGroupEntry { binding: 1, resource: ghost_base.as_entire_binding() },
                wgpu::BindGroupEntry { binding: 2, resource: blob_buf.as_entire_binding() },
            ],
        });
        let ghost_pl = device.create_pipeline_layout(&wgpu::PipelineLayoutDescriptor {
            label: Some("wgr_smoke_volume_ghost_pl"),
            bind_group_layouts: &[None, None, Some(&ghost_layout)],
            immediate_size: 0,
        });
        let ghost_pipeline = device.create_compute_pipeline(&wgpu::ComputePipelineDescriptor {
            label: Some("wgr_smoke_volume_ghost_emit"),
            layout: Some(&ghost_pl),
            module: &shader,
            entry_point: Some("cs_ghost_emit"),
            compilation_options: Default::default(),
            cache: crate::pipeline_cache::get(&device),
        });
        let clear_pipeline = make_compute("cs_clear", "wgr_smoke_volume_clear");
        let inject_pipeline = make_compute("cs_inject", "wgr_smoke_volume_inject");
        let resolve_pipeline = make_compute("cs_resolve", "wgr_smoke_volume_resolve");

        // --- render set: group 0 is the same params buffer (fragment-visible), group 1 the
        // field, the scene depth and the march result.
        let march_g0 = device.create_bind_group_layout(&wgpu::BindGroupLayoutDescriptor {
            label: Some("wgr_smoke_volume_march_g0"),
            entries: &[wgpu::BindGroupLayoutEntry {
                binding: 0,
                visibility: wgpu::ShaderStages::FRAGMENT,
                ty: wgpu::BindingType::Buffer {
                    ty: wgpu::BufferBindingType::Uniform,
                    has_dynamic_offset: false,
                    min_binding_size: None,
                },
                count: None,
            }],
        });
        let depth_entry = |binding: u32| wgpu::BindGroupLayoutEntry {
            binding,
            visibility: wgpu::ShaderStages::FRAGMENT,
            ty: wgpu::BindingType::Texture {
                sample_type: wgpu::TextureSampleType::Depth,
                view_dimension: wgpu::TextureViewDimension::D2,
                multisampled: false,
            },
            count: None,
        };
        // fs_march reads the field, its filtering sampler and the scene depth. It does NOT
        // read the march result -- that is this pass's own colour attachment, and a texture
        // cannot be a writable attachment and a sampled binding at the same time. Hence two
        // group-1 layouts rather than one: WGSL prunes the globals an entry point does not
        // use, so each pipeline layout only has to satisfy what its own entry point reads.
        let march_g1 = device.create_bind_group_layout(&wgpu::BindGroupLayoutDescriptor {
            label: Some("wgr_smoke_volume_march_g1"),
            entries: &[
                wgpu::BindGroupLayoutEntry {
                    binding: 0,
                    visibility: wgpu::ShaderStages::FRAGMENT,
                    ty: wgpu::BindingType::Texture {
                        sample_type: wgpu::TextureSampleType::Float { filterable: true },
                        view_dimension: wgpu::TextureViewDimension::D3,
                        multisampled: false,
                    },
                    count: None,
                },
                wgpu::BindGroupLayoutEntry {
                    binding: 1,
                    visibility: wgpu::ShaderStages::FRAGMENT,
                    ty: wgpu::BindingType::Sampler(wgpu::SamplerBindingType::Filtering),
                    count: None,
                },
                depth_entry(2),
            ],
        });
        // fs_composite reads the scene depth (for the nearest-depth pick) and the march result.
        let comp_g1 = device.create_bind_group_layout(&wgpu::BindGroupLayoutDescriptor {
            label: Some("wgr_smoke_volume_comp_g1"),
            entries: &[
                depth_entry(2),
                wgpu::BindGroupLayoutEntry {
                    binding: 3,
                    visibility: wgpu::ShaderStages::FRAGMENT,
                    ty: wgpu::BindingType::Texture {
                        sample_type: wgpu::TextureSampleType::Float { filterable: false },
                        view_dimension: wgpu::TextureViewDimension::D2,
                        multisampled: false,
                    },
                    count: None,
                },
            ],
        });
        let march_g0_bind = device.create_bind_group(&wgpu::BindGroupDescriptor {
            label: Some("wgr_smoke_volume_march_g0_bind"),
            layout: &march_g0,
            entries: &[wgpu::BindGroupEntry {
                binding: 0,
                resource: params_buf.as_entire_binding(),
            }],
        });
        let march_pl = device.create_pipeline_layout(&wgpu::PipelineLayoutDescriptor {
            label: Some("wgr_smoke_volume_march_pl"),
            bind_group_layouts: &[Some(&march_g0), Some(&march_g1)],
            immediate_size: 0,
        });
        let comp_pl = device.create_pipeline_layout(&wgpu::PipelineLayoutDescriptor {
            label: Some("wgr_smoke_volume_comp_pl"),
            bind_group_layouts: &[Some(&march_g0), Some(&comp_g1)],
            immediate_size: 0,
        });
        let make_render = |entry: &str,
                           label: &str,
                           format: wgpu::TextureFormat,
                           blend: Option<wgpu::BlendState>,
                           pl: &wgpu::PipelineLayout,
                           samples: u32,
                           constants: &[(&str, f64)]| {
            device.create_render_pipeline(&wgpu::RenderPipelineDescriptor {
                label: Some(label),
                layout: Some(pl),
                vertex: wgpu::VertexState {
                    module: &shader,
                    entry_point: Some("vs_fullscreen"),
                    compilation_options: Default::default(),
                    buffers: &[],
                },
                primitive: wgpu::PrimitiveState {
                    topology: wgpu::PrimitiveTopology::TriangleList,
                    cull_mode: None,
                    ..Default::default()
                },
                depth_stencil: None,
                multisample: wgpu::MultisampleState {
                    count: samples,
                    ..Default::default()
                },
                fragment: Some(wgpu::FragmentState {
                    module: &shader,
                    entry_point: Some(entry),
                    compilation_options: wgpu::PipelineCompilationOptions { constants, ..Default::default() },
                    targets: &[Some(wgpu::ColorTargetState {
                        format,
                        blend,
                        write_mask: wgpu::ColorWrites::ALL,
                    })],
                }),
                multiview_mask: None,
                cache: crate::pipeline_cache::get(&device),
            })
        };
        let march_pipeline =
            make_render("fs_march", "wgr_smoke_volume_march", MARCH_FORMAT, None, &march_pl, 1, &[]);
        // dst = dst * transmittance + inscatter. The march writes premultiplied light in rgb
        // and the ray's surviving transmittance in alpha, so the volume both ADDS its own
        // scattering and DIMS what is behind it in one blend.
        let premul = wgpu::BlendState {
            color: wgpu::BlendComponent {
                src_factor: wgpu::BlendFactor::One,
                dst_factor: wgpu::BlendFactor::SrcAlpha,
                operation: wgpu::BlendOperation::Add,
            },
            alpha: wgpu::BlendComponent {
                src_factor: wgpu::BlendFactor::One,
                dst_factor: wgpu::BlendFactor::SrcAlpha,
                operation: wgpu::BlendOperation::Add,
            },
        };
        let composite_pipeline = make_render(
            "fs_composite",
            "wgr_smoke_volume_composite",
            color_format,
            Some(premul),
            &comp_pl,
            sample_count,
            &[],
        );
        let composite_ms = (sample_count > 1 && smoke_composite_ms_enabled()).then(|| {
            let layout = device.create_bind_group_layout(&wgpu::BindGroupLayoutDescriptor {
                label: Some("wgr_smoke_volume_comp_g1_ms"),
                entries: &[
                    depth_entry(2),
                    wgpu::BindGroupLayoutEntry {
                        binding: 3,
                        visibility: wgpu::ShaderStages::FRAGMENT,
                        ty: wgpu::BindingType::Texture {
                            sample_type: wgpu::TextureSampleType::Float { filterable: false },
                            view_dimension: wgpu::TextureViewDimension::D2,
                            multisampled: false,
                        },
                        count: None,
                    },
                    wgpu::BindGroupLayoutEntry {
                        binding: 4,
                        visibility: wgpu::ShaderStages::FRAGMENT,
                        ty: wgpu::BindingType::Texture {
                            sample_type: wgpu::TextureSampleType::Depth,
                            view_dimension: wgpu::TextureViewDimension::D2,
                            multisampled: true,
                        },
                        count: None,
                    },
                ],
            });
            let pl = device.create_pipeline_layout(&wgpu::PipelineLayoutDescriptor {
                label: Some("wgr_smoke_volume_comp_ms_pl"),
                bind_group_layouts: &[Some(&march_g0), Some(&layout)],
                immediate_size: 0,
            });
            let constants = [("ms_count", f64::from(sample_count))];
            let main = make_render("fs_composite_ms", "wgr_smoke_volume_composite_ms", color_format,
                                   Some(premul), &pl, sample_count, &constants);
            let edge = make_render("fs_composite_ms_edge", "wgr_smoke_volume_composite_ms_edge", color_format,
                                   Some(premul), &pl, sample_count, &constants);
            (layout, main, edge)
        });

        SmokeVolume {
            params_buf,
            accum_buf,
            blob_buf,
            _field: field,
            field_view,
            field_sampler,
            compute_bind,
            clear_pipeline,
            inject_pipeline,
            resolve_pipeline,
            march_g1,
            comp_g1,
            march_g0_bind,
            march_pipeline,
            composite_pipeline,
            composite_ms,
            march_target: None,
            march_size: (0, 0),
            tuning: Tuning::default(),
            blob_count: 0,
            frames_marched: 0,
            last_blob_count: 0,
            last_origin: [0.0; 3],
            blob_bounds: None,
            ghost_base,
            ghost_params,
            ghost_bind,
            ghost_pipeline,
            ghosts: [Ghost::default(); GHOST_SLOTS],
            wind: None,
            last_record: None,
        }
    }

    pub fn active(&self) -> bool {
        self.tuning.mode != 0
    }

    /// True when the legacy billboards should be suppressed: the volumetric path owns the
    /// smoke. Mode 2 ("both") deliberately keeps them, which is the whole point of it.
    pub fn suppresses_billboards(&self) -> bool {
        self.tuning.mode == 1
    }

    /// FIRE-FROXEL: puffs to draw this frame.
    pub fn has_puffs(&self) -> bool {
        self.active() && (self.blob_count > 0 || self.ghosts.iter().any(|g| g.active))
    }

    /// FIRE-GHOSTS: where the fire writes a given-up box's puffs (fire_ghost.wgsl), while this
    /// field is drawn at all.
    pub fn ghost_sink(&self) -> Option<&wgpu::Buffer> {
        self.active().then_some(&self.ghost_base)
    }

    /// FIRE-GHOSTS: the fire wrote slot `r.slot` this frame; carry it from the next.
    pub fn start_ghost(&mut self, r: GhostRequest) {
        if let Some(g) = self.ghosts.get_mut(r.slot) {
            *g = Ghost { active: true, age: 0.0, req: Some(r), offset: [0.0; 3], vel: r.drift };
        }
    }

    /// SMOKE-WIND: the current wind (m/s, world).
    pub fn set_wind(&mut self, wind: [f32; 3]) {
        if wind.iter().all(|v| v.is_finite()) {
            self.wind = Some(wind);
        }
    }

    /// The puffs' and the ghosts' world bounds this frame.
    fn puff_bounds(&self) -> Option<([f32; 3], [f32; 3])> {
        let mut out = if self.blob_count > 0 { self.blob_bounds } else { None };
        for g in self.ghosts.iter().filter(|g| g.active) {
            let Some(r) = g.req else { continue };
            let grow = (r.hi[0] - r.lo[0]).max(r.hi[2] - r.lo[2]) * GHOST_SWELL * g.age;
            let (mut lo, mut hi) = out.unwrap_or(([f32::MAX; 3], [f32::MIN; 3]));
            for k in 0..3 {
                lo[k] = lo[k].min(r.lo[k] + g.offset[k] - grow);
                hi[k] = hi[k].max(r.hi[k] + g.offset[k] + grow);
            }
            out = Some((lo, hi));
        }
        out
    }

    /// FIRE-FROXEL: the field as the fire's froxel grid reads it (after `record` built it).
    pub fn froxel_input(&self) -> Option<crate::fire::SmokeInput> {
        if !self.active() {
            return None;
        }
        Some(crate::fire::SmokeInput {
            view: self.field_view.clone(),
            origin: self.last_origin,
            cell: self.tuning.cell_size,
            dims: [GRID_W, GRID_H, GRID_D],
            extinction: self.tuning.extinction,
            albedo: self.tuning.albedo,
            sun_steps: self.tuning.sun_steps as f32,
            sun_step_len: self.tuning.sun_step_len,
            self_shadow: self.tuning.self_shadow,
            anisotropy: self.tuning.anisotropy,
            bounds: self.puff_bounds(),
        })
    }

    pub fn set_tuning(&mut self, t: &Tuning) {
        self.tuning = *t;
        self.tuning.cell_size = self.tuning.cell_size.clamp(0.1, 8.0);
        self.tuning.march_steps = self.tuning.march_steps.clamp(4, 256);
        self.tuning.sun_steps = self.tuning.sun_steps.min(16);
        self.tuning.sun_step_len = self.tuning.sun_step_len.clamp(0.1, 32.0);
        self.tuning.scale = self.tuning.scale.clamp(1, 4);
    }

    /// This frame's particles. Truncated at MAX_BLOBS; the count the dev panel shows is the
    /// number ACCEPTED, so a clipped plume is visible rather than silent.
    pub fn set_blobs(&mut self, queue: &wgpu::Queue, blobs: &[SmokeBlob]) {
        let n = blobs.len().min(MAX_BLOBS);
        self.blob_count = n as u32;
        self.last_blob_count = n as u32;
        if n > 0 {
            queue.write_buffer(&self.blob_buf, 0, bytemuck::cast_slice(&blobs[..n]));
        }
        self.blob_bounds = blobs[..n].iter().fold(None, |acc: Option<([f32; 3], [f32; 3])>, b| {
            let r = b.pos_radius[3].max(0.05);
            let (mut lo, mut hi) = acc.unwrap_or(([f32::MAX; 3], [f32::MIN; 3]));
            for k in 0..3 {
                lo[k] = lo[k].min(b.pos_radius[k] - r);
                hi[k] = hi[k].max(b.pos_radius[k] + r);
            }
            Some((lo, hi))
        });
    }

    fn ensure_march_target(&mut self, device: &wgpu::Device, w: u32, h: u32) {
        if self.march_target.is_some() && self.march_size == (w, h) {
            return;
        }
        let tex = device.create_texture(&wgpu::TextureDescriptor {
            label: Some("wgr_smoke_volume_march_target"),
            size: wgpu::Extent3d {
                width: w,
                height: h,
                depth_or_array_layers: 1,
            },
            mip_level_count: 1,
            sample_count: 1,
            dimension: wgpu::TextureDimension::D2,
            format: MARCH_FORMAT,
            usage: wgpu::TextureUsages::RENDER_ATTACHMENT | wgpu::TextureUsages::TEXTURE_BINDING,
            view_formats: &[],
        });
        let view = tex.create_view(&wgpu::TextureViewDescriptor::default());
        self.march_target = Some((tex, view));
        self.march_size = (w, h);
    }

    /// Record the whole thing: clear, inject, resolve, march, composite.
    ///
    /// `depth` is a SINGLE-SAMPLE scene depth view not attached to any pass at this point in
    /// the frame (`Gfx3d::water_depth_view` after `ensure_far_depth_resolve`) -- the same one
    /// the god rays and the cloud march read, and for the same reason.
    #[allow(clippy::too_many_arguments)]
    pub fn record(
        &mut self,
        device: &wgpu::Device,
        queue: &wgpu::Queue,
        encoder: &mut wgpu::CommandEncoder,
        scene: &wgpu::TextureView,
        depth: &wgpu::TextureView,
        // AA-SMOKE-MS: the multisampled scene depth (DepthOnly view) under MSAA, else None.
        depth_ms: Option<&wgpu::TextureView>,
        render_size: (u32, u32),
        cam_pos: [f32; 3],
        inv_view_proj: [f32; 16],
        sun_dir: [f32; 3],
        sun_radiance: [f32; 3],
        ambient: [f32; 3],
        // FIRE-FROXEL: false builds the field only; the fire's froxel grid draws it
        draw: bool,
    ) {
        if !self.active() || render_size.0 == 0 || render_size.1 == 0 {
            return;
        }
        let scale = self.tuning.scale.max(1);
        let mw = (render_size.0 / scale).max(1);
        let mh = (render_size.1 / scale).max(1);
        self.ensure_march_target(device, mw, mh);

        // SNAP the grid origin to the cell size. Without this the field slides continuously
        // under the camera and every trilinear sample crawls, which reads as the whole plume
        // shimmering when you walk -- the classic camera-anchored-volume artefact.
        let cell = self.tuning.cell_size;
        let half = [
            GRID_W as f32 * cell * 0.5,
            GRID_H as f32 * cell * 0.5,
            GRID_D as f32 * cell * 0.5,
        ];
        let origin = [
            ((cam_pos[0] - half[0]) / cell).floor() * cell,
            ((cam_pos[1] - half[1]) / cell).floor() * cell,
            ((cam_pos[2] - half[2]) / cell).floor() * cell,
        ];

        let p = GpuParams {
            origin_cell: [origin[0], origin[1], origin[2], cell],
            dims_steps: [
                GRID_W as f32,
                GRID_H as f32,
                GRID_D as f32,
                self.tuning.march_steps as f32,
            ],
            cam_albedo: [cam_pos[0], cam_pos[1], cam_pos[2], self.tuning.albedo],
            sun_dir_steps: [
                sun_dir[0],
                sun_dir[1],
                sun_dir[2],
                self.tuning.sun_steps as f32,
            ],
            sun_radiance: [
                sun_radiance[0],
                sun_radiance[1],
                sun_radiance[2],
                self.tuning.sun_step_len,
            ],
            ambient_ext: [ambient[0], ambient[1], ambient[2], self.tuning.extinction],
            tune: [
                self.tuning.density,
                self.tuning.anisotropy,
                self.tuning.jitter,
                self.tuning.self_shadow,
            ],
            sizes: [
                mw as f32,
                mh as f32,
                render_size.0 as f32,
                render_size.1 as f32,
            ],
            inv_view_proj,
            counts: [self.blob_count, 0, 0, 0],
        };
        queue.write_buffer(&self.params_buf, 0, bytemuck::bytes_of(&p));
        self.last_origin = origin;

        // FIRE-GHOSTS: age the handed-over boxes' smoke; it thins to nothing over the time it had
        // VFX-VIDEO: real time, or the capture's pinned game-time step (frame_clock.rs)
        let dt = crate::frame_clock::frame_dt(&mut self.last_record, 0.0).min(0.25);
        let mut gp = GhostParams { slots: [[0.0; 4]; 2 * GHOST_SLOTS], info: [0.0; 4] };
        let mut ghosts_on = false;
        for (s, g) in self.ghosts.iter_mut().enumerate() {
            let Some(r) = g.req.filter(|_| g.active) else { continue };
            g.age += dt;
            if g.age >= r.life {
                g.active = false;
                continue;
            }
            // SMOKE-WIND: the puffs ride the wind there is now (the box's own 0.8 share of it)
            if let Some(w) = self.wind {
                let k = crate::fire::wind_blend(dt);
                g.vel[0] += (w[0] * 0.8 - g.vel[0]) * k;
                g.vel[2] += (w[2] * 0.8 - g.vel[2]) * k;
            }
            for k in 0..3 {
                g.offset[k] += g.vel[k] * dt;
            }
            let u = ((g.age - 0.4 * r.life) / (0.6 * r.life)).clamp(0.0, 1.0);
            let strength = r.strength * (1.0 - u * u * (3.0 - 2.0 * u));
            // xyz: the drift so far (m), no longer drift x age
            gp.slots[2 * s] = [g.offset[0], g.offset[1], g.offset[2], g.age];
            gp.slots[2 * s + 1] = [strength, GHOST_SWELL, if crate::fire::ghost_scatter() { GHOST_WANDER } else { 0.0 }, 0.0];
            ghosts_on = true;
        }
        let blob_total = if ghosts_on {
            gp.info = [self.blob_count as f32, self.tuning.density, self.tuning.extinction, GHOST_PUFFS as f32];
            queue.write_buffer(&self.ghost_params, 0, bytemuck::bytes_of(&gp));
            let total = self.blob_count + (GHOST_SLOTS * GHOST_PUFFS) as u32;
            // cs_inject stops at counts.x: the ghosts' puffs follow the frame's own
            let mut with_ghosts = p;
            with_ghosts.counts[0] = total;
            queue.write_buffer(&self.params_buf, 0, bytemuck::bytes_of(&with_ghosts));
            total
        } else {
            self.blob_count
        };

        encoder.push_debug_group("wgr_smoke_volume");
        {
            let mut pass = encoder.begin_compute_pass(&wgpu::ComputePassDescriptor {
                label: Some("wgr_smoke_volume_build"),
                timestamp_writes: None,
            });
            pass.set_bind_group(0, &self.compute_bind, &[]);
            pass.set_pipeline(&self.clear_pipeline);
            pass.dispatch_workgroups((CELL_COUNT * 2).div_ceil(64), 1, 1);
            if ghosts_on {
                pass.set_bind_group(2, &self.ghost_bind, &[]);
                pass.set_pipeline(&self.ghost_pipeline);
                pass.dispatch_workgroups((GHOST_SLOTS * GHOST_PUFFS).div_ceil(64) as u32, 1, 1);
            }
            if blob_total > 0 {
                pass.set_pipeline(&self.inject_pipeline);
                // One workgroup per particle -- see the shader header for why this is not a
                // per-froxel gather.
                pass.dispatch_workgroups(blob_total, 1, 1);
            }
            pass.set_pipeline(&self.resolve_pipeline);
            pass.dispatch_workgroups(GRID_W.div_ceil(4), GRID_H.div_ceil(4), GRID_D.div_ceil(4));
        }

        let Some((_, march_view)) = self.march_target.as_ref().filter(|_| draw) else {
            encoder.pop_debug_group();
            return;
        };
        let march_bind = device.create_bind_group(&wgpu::BindGroupDescriptor {
            label: Some("wgr_smoke_volume_march_g1_bind"),
            layout: &self.march_g1,
            entries: &[
                wgpu::BindGroupEntry {
                    binding: 0,
                    resource: wgpu::BindingResource::TextureView(&self.field_view),
                },
                wgpu::BindGroupEntry {
                    binding: 1,
                    resource: wgpu::BindingResource::Sampler(&self.field_sampler),
                },
                wgpu::BindGroupEntry {
                    binding: 2,
                    resource: wgpu::BindingResource::TextureView(depth),
                },
            ],
        });
        let comp_bind = device.create_bind_group(&wgpu::BindGroupDescriptor {
            label: Some("wgr_smoke_volume_comp_g1_bind"),
            layout: &self.comp_g1,
            entries: &[
                wgpu::BindGroupEntry {
                    binding: 2,
                    resource: wgpu::BindingResource::TextureView(depth),
                },
                wgpu::BindGroupEntry {
                    binding: 3,
                    resource: wgpu::BindingResource::TextureView(march_view),
                },
            ],
        });
        {
            let mut pass = encoder.begin_render_pass(&wgpu::RenderPassDescriptor {
                label: Some("wgr_smoke_volume_march"),
                color_attachments: &[Some(wgpu::RenderPassColorAttachment {
                    view: march_view,
                    depth_slice: None,
                    resolve_target: None,
                    ops: wgpu::Operations {
                        load: wgpu::LoadOp::Clear(wgpu::Color::TRANSPARENT),
                        store: wgpu::StoreOp::Store,
                    },
                })],
                depth_stencil_attachment: None,
                timestamp_writes: None,
                occlusion_query_set: None,
                multiview_mask: None,
            });
            pass.set_pipeline(&self.march_pipeline);
            pass.set_bind_group(0, &self.march_g0_bind, &[]);
            pass.set_bind_group(1, &march_bind, &[]);
            pass.draw(0..3, 0..1);
        }
        let comp_ms = match (self.composite_ms.as_ref(), depth_ms) {
            (Some((layout, main, edge)), Some(ms_view)) => Some((
                device.create_bind_group(&wgpu::BindGroupDescriptor {
                    label: Some("wgr_smoke_volume_comp_g1_ms_bind"),
                    layout,
                    entries: &[
                        wgpu::BindGroupEntry { binding: 2, resource: wgpu::BindingResource::TextureView(depth) },
                        wgpu::BindGroupEntry { binding: 3, resource: wgpu::BindingResource::TextureView(march_view) },
                        wgpu::BindGroupEntry { binding: 4, resource: wgpu::BindingResource::TextureView(ms_view) },
                    ],
                }),
                main,
                edge,
            )),
            _ => None,
        };
        {
            let mut pass = encoder.begin_render_pass(&wgpu::RenderPassDescriptor {
                label: Some("wgr_smoke_volume_composite"),
                color_attachments: &[Some(wgpu::RenderPassColorAttachment {
                    view: scene,
                    depth_slice: None,
                    resolve_target: None,
                    ops: wgpu::Operations {
                        load: wgpu::LoadOp::Load,
                        store: wgpu::StoreOp::Store,
                    },
                })],
                depth_stencil_attachment: None,
                timestamp_writes: None,
                occlusion_query_set: None,
                multiview_mask: None,
            });
            pass.set_bind_group(0, &self.march_g0_bind, &[]);
            if let Some((bind, main, edge)) = comp_ms.as_ref() {
                pass.set_bind_group(1, bind, &[]);
                pass.set_pipeline(main);
                pass.draw(0..3, 0..1);
                pass.set_pipeline(edge);
                pass.draw(0..3, 0..1);
            } else {
                pass.set_pipeline(&self.composite_pipeline);
                pass.set_bind_group(1, &comp_bind, &[]);
                pass.draw(0..3, 0..1);
            }
        }
        encoder.pop_debug_group();
        self.frames_marched += 1;
    }
}

/// WGR_SMOKE_COMPOSITE_MS=0 restores the single-draw MSAA smoke composite and fire/smoke froxel
/// apply (A/B; read once at pipeline creation). Default on, except where the driver cannot
/// compile it (crate::sample_mask_ms_default).
pub(crate) fn smoke_composite_ms_enabled() -> bool {
    std::env::var("WGR_SMOKE_COMPOSITE_MS").map(|v| v != "0").unwrap_or_else(|_| crate::sample_mask_ms_default())
}

#[cfg(test)]
mod ms_composite_tests {
    // AA-SMOKE-MS: the per-sample entry points must validate and reach SPIR-V for every MSAA level.
    #[test]
    fn smoke_composite_ms_entry_points_reach_spirv() {
        let module = naga::front::wgsl::parse_str(include_str!("smoke_volume.wgsl")).expect("parse");
        let info = naga::valid::Validator::new(naga::valid::ValidationFlags::all(), naga::valid::Capabilities::all())
            .validate(&module).expect("validate");
        for samples in [2.0, 4.0, 8.0] {
            for entry in ["fs_composite_ms", "fs_composite_ms_edge", "fs_composite"] {
                let mut constants = naga::back::PipelineConstants::default();
                constants.insert("ms_count".to_string(), samples);
                let (pm, pi) = naga::back::pipeline_constants::process_overrides(
                    &module, &info, Some((naga::ShaderStage::Fragment, entry)), &constants)
                    .unwrap_or_else(|e| panic!("{entry} x{samples}: overrides: {e}"));
                let mut opts = naga::back::spv::Options::default();
                opts.lang_version = (1, 3);
                let po = naga::back::spv::PipelineOptions { shader_stage: naga::ShaderStage::Fragment, entry_point: entry.to_string() };
                naga::back::spv::write_vec(&pm, &pi, &opts, Some(&po))
                    .unwrap_or_else(|e| panic!("{entry} x{samples}: spv: {e}"));
            }
        }
    }
}
