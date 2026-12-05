// The HDR tonemap resolve pass: a fullscreen triangle that samples the offscreen
// HDR scene target and writes the swapchain (exposure -> curve -> optional sRGB
// encode). See docs/hdr-pipeline-plan.md. The pipeline is only constructed when the
// HDR path is enabled; GL33 and the LDR-direct wgpu path never touch it.

use wgpu::util::DeviceExt;

use crate::ffi::WgrTonemap;

pub struct Tonemap {
    pipeline: wgpu::RenderPipeline,
    layout: wgpu::BindGroupLayout,
    sampler: wgpu::Sampler,
    bloom_sampler: wgpu::Sampler,
    params_buf: wgpu::Buffer,
    // Rebuilt whenever the HDR source view is (re)created (allocation / resize).
    bind: Option<wgpu::BindGroup>,
    probe: Option<crate::post_optics_probe::Gpu>,
    probe_source: Option<wgpu::TextureView>,
    probe_scale: Option<wgpu::TextureView>,
    probe_epoch: u64,
    // BOOM-006: bound at 6 when there is no auto-exposure to count clipping for
    clip_dummy: wgpu::Buffer,
    // HEAT-HAZE: the bend's uniform (binding 9), the mask + final depth bound at 7/8 (1x1 dummies
    // while the effect is off), and the group-0 sources so a heat view change can rebuild it.
    heat_buf: wgpu::Buffer,
    heat_dummy_mask: wgpu::TextureView,
    heat_dummy_depth: wgpu::TextureView,
    heat_views: Option<(wgpu::TextureView, wgpu::TextureView)>,
    // SHOCKWAVE: this frame's offset field (None = the 1x1 zero dummy)
    shock_dummy: wgpu::TextureView,
    shock_view: Option<wgpu::TextureView>,
    sources: Option<(wgpu::TextureView, wgpu::TextureView, wgpu::TextureView, Option<wgpu::Buffer>)>,
    // TUNNEL-GRADE: the 16^3 colour LUT (tunnel_grade.rs), identity until a script sets one, and
    // the LUT generation last uploaded (u64::MAX = nothing uploaded yet).
    grade_lut: wgpu::Texture,
    grade_lut_view: wgpu::TextureView,
    grade_lut_gen: std::sync::atomic::AtomicU64,
    // LOCAL-EXPOSURE (WGR_LOCAL_EXPOSURE): the bilateral grid (built into `le_raw`, blurred into
    // `le_grid`, which binding 11 samples) and its two compute passes. None of it runs while off.
    le_build: wgpu::ComputePipeline,
    le_blur: wgpu::ComputePipeline,
    le_raw: wgpu::TextureView,
    le_grid: wgpu::TextureView,
}

/// TONE-AGX: which display transform follows exposure (`WGR_TONEMAP=agx|tony|hable`).
#[derive(Clone, Copy, Debug, PartialEq)]
pub enum ToneOp {
    Hable,
    Agx,
}

/// `WGR_TONEMAP` keeps its old numeric meaning (0 = passthrough, 1 = the curve, read on the C++
/// side); a name picks the curve. "tony" (Tony McMapface) needs its 48^3 LUT asset, which is not
/// shipped, so it falls back to AgX with a log line.
pub fn tone_op_from(value: Option<&str>) -> ToneOp {
    match value.map(|v| v.trim().to_ascii_lowercase()) {
        Some(v) if v == "agx" => ToneOp::Agx,
        Some(v) if v == "tony" || v == "tony-mcmapface" => {
            eprintln!("[wgr] tonemap: WGR_TONEMAP=tony needs the Tony McMapface LUT (not shipped); using AgX");
            ToneOp::Agx
        }
        _ => ToneOp::Hable,
    }
}

const HABLE: [f64; 6] = [0.15, 0.50, 0.10, 0.20, 0.02, 0.30];

fn hable_partial(x: f64) -> f64 {
    let [a, b, c, d, e, f] = HABLE;
    ((x * (a * x + c * b) + d * e) / (x * (a * x + b) + d * f)) - e / f
}

/// The scene value the Hable curve (at `linear_white`) maps to display 0.18.
fn hable_mid_grey_input(linear_white: f64) -> f64 {
    let white = hable_partial(linear_white.max(1.0));
    let (mut lo, mut hi) = (1.0e-4, 100.0);
    for _ in 0..80 {
        let m = 0.5 * (lo + hi);
        if hable_partial(m) / white < 0.18 {
            lo = m;
        } else {
            hi = m;
        }
    }
    0.5 * (lo + hi)
}

/// Mid-grey fit: AgX's allenwp curve passes through (0.18, 0.18) and the inset/outset matrices
/// keep grey grey (their rows sum to 1), so scaling the scene by 0.18 / x0 puts what Hable shows
/// as display mid grey at the same display value under AgX. Every grade downstream keeps its anchor.
pub fn agx_exposure_fit(linear_white: f64) -> f64 {
    0.18 / hable_mid_grey_input(linear_white)
}

/// Godot's AgX defaults (contrast 1.25, white 16.29 = Blender's) and its parameter derivation
/// (servers/rendering/storage/environment_storage.cpp, MIT): contrast, toe_a, slope, w.
pub fn awp_params(contrast: f64, white: f64) -> [f64; 4] {
    let x = 0.18f64;
    let shoulder_max = 1.0 - x;
    let toe_a = ((1.0 / x) - 1.0) * x.powf(contrast);
    let denom = x.powf(contrast) + toe_a;
    let slope = (contrast * x.powf(contrast - 1.0) * toe_a) / (denom * denom);
    let hi = white.max(2.0) - x;
    let w = hi * hi / shoulder_max * slope;
    [contrast, toe_a, slope, w]
}

/// `WGR_LOCAL_EXPOSURE=<on>[,<highlight contrast>[,<shadow contrast>[,<detail>]]]`, default off.
/// Contrast 1 = no change; 0.8 = the base layer keeps 80 % of its distance from mid grey.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct LocalExposureCfg {
    pub on: bool,
    pub highlight: f32,
    pub shadow: f32,
    pub detail: f32,
}

pub fn local_exposure_from(value: Option<&str>) -> LocalExposureCfg {
    let mut c = LocalExposureCfg { on: false, highlight: 0.8, shadow: 0.8, detail: 1.0 };
    if let Some(v) = value {
        let f: Vec<f32> = v.split(',').filter_map(|p| p.trim().parse::<f32>().ok()).collect();
        c.on = f.first().is_some_and(|v| *v != 0.0);
        if let Some(v) = f.get(1) {
            c.highlight = v.clamp(0.2, 1.5);
        }
        if let Some(v) = f.get(2) {
            c.shadow = v.clamp(0.2, 1.5);
        }
        if let Some(v) = f.get(3) {
            c.detail = v.clamp(0.5, 2.0);
        }
    }
    c
}

pub const LE_GRID: (u32, u32, u32) = (64, 36, 32);

/// WGR_LOCAL_EXPOSURE as the process environment holds it NOW (POSEIDON_SHOT_SETENV can flip it
/// between shots of one launch).
pub fn live_local_exposure() -> LocalExposureCfg {
    local_exposure_from(std::env::var("WGR_LOCAL_EXPOSURE").ok().as_deref())
}

/// The `look` vec4 of tonemap.wgsl Params: curve, local exposure on, highlight / shadow contrast.
/// Read from the environment every frame (two getenv calls), so one launch can A/B both.
pub fn look_tail() -> [f32; 4] {
    let op = match std::env::var("WGR_TONEMAP").ok().map(|v| v.trim().to_ascii_lowercase()) {
        Some(v) if v == "agx" || v == "tony" || v == "tony-mcmapface" => 1.0,
        _ => 0.0,
    };
    let le = live_local_exposure();
    [op, if le.on { 1.0 } else { 0.0 }, le.highlight, le.shadow]
}

impl Tonemap {
    pub fn new(device: &wgpu::Device, swapchain_format: wgpu::TextureFormat) -> Self {
        let shader = device.create_shader_module(wgpu::ShaderModuleDescriptor {
            label: Some("wgr_tonemap_shader"),
            source: wgpu::ShaderSource::Wgsl(crate::exposure::sun_mask_source(include_str!("tonemap.wgsl"), "const SUN_MASK_TM: f32 = 1.0;").into()),
        });

        let layout = device.create_bind_group_layout(&wgpu::BindGroupLayoutDescriptor {
            label: Some("wgr_tonemap_layout"),
            entries: &[
                wgpu::BindGroupLayoutEntry {
                    binding: 0,
                    visibility: wgpu::ShaderStages::FRAGMENT,
                    ty: wgpu::BindingType::Texture {
                        sample_type: wgpu::TextureSampleType::Float { filterable: false },
                        view_dimension: wgpu::TextureViewDimension::D2,
                        multisampled: false,
                    },
                    count: None,
                },
                wgpu::BindGroupLayoutEntry {
                    binding: 1,
                    visibility: wgpu::ShaderStages::FRAGMENT,
                    ty: wgpu::BindingType::Sampler(wgpu::SamplerBindingType::NonFiltering),
                    count: None,
                },
                wgpu::BindGroupLayoutEntry {
                    binding: 2,
                    visibility: wgpu::ShaderStages::FRAGMENT,
                    ty: wgpu::BindingType::Buffer {
                        ty: wgpu::BufferBindingType::Uniform,
                        has_dynamic_offset: false,
                        min_binding_size: None,
                    },
                    count: None,
                },
                // Bloom pyramid mip0 + a linear sampler for the bilinear upscale.
                wgpu::BindGroupLayoutEntry {
                    binding: 3,
                    visibility: wgpu::ShaderStages::FRAGMENT,
                    ty: wgpu::BindingType::Texture {
                        sample_type: wgpu::TextureSampleType::Float { filterable: true },
                        view_dimension: wgpu::TextureViewDimension::D2,
                        multisampled: false,
                    },
                    count: None,
                },
                wgpu::BindGroupLayoutEntry {
                    binding: 4,
                    visibility: wgpu::ShaderStages::FRAGMENT,
                    ty: wgpu::BindingType::Sampler(wgpu::SamplerBindingType::Filtering),
                    count: None,
                },
                // 1x1 auto-exposure scale (textureLoad, unfilterable R32Float).
                wgpu::BindGroupLayoutEntry {
                    binding: 5,
                    visibility: wgpu::ShaderStages::FRAGMENT,
                    ty: wgpu::BindingType::Texture {
                        sample_type: wgpu::TextureSampleType::Float { filterable: false },
                        view_dimension: wgpu::TextureViewDimension::D2,
                        multisampled: false,
                    },
                    count: None,
                },
                // BOOM-006: the clip counters the auto-exposure reads (exposure::CLIP_SLOTS x 2)
                wgpu::BindGroupLayoutEntry {
                    binding: 6,
                    visibility: wgpu::ShaderStages::FRAGMENT,
                    ty: wgpu::BindingType::Buffer {
                        ty: wgpu::BufferBindingType::Storage { read_only: false },
                        has_dynamic_offset: false,
                        min_binding_size: None,
                    },
                    count: None,
                },
                // HEAT-HAZE: shimmer mask (filterable, read with the bloom sampler), final depth,
                // and the bend's parameters.
                wgpu::BindGroupLayoutEntry {
                    binding: 7,
                    visibility: wgpu::ShaderStages::FRAGMENT,
                    ty: wgpu::BindingType::Texture {
                        sample_type: wgpu::TextureSampleType::Float { filterable: true },
                        view_dimension: wgpu::TextureViewDimension::D2,
                        multisampled: false,
                    },
                    count: None,
                },
                wgpu::BindGroupLayoutEntry {
                    binding: 8,
                    visibility: wgpu::ShaderStages::FRAGMENT,
                    ty: wgpu::BindingType::Texture {
                        sample_type: wgpu::TextureSampleType::Depth,
                        view_dimension: wgpu::TextureViewDimension::D2,
                        multisampled: false,
                    },
                    count: None,
                },
                wgpu::BindGroupLayoutEntry {
                    binding: 9,
                    visibility: wgpu::ShaderStages::FRAGMENT,
                    ty: wgpu::BindingType::Buffer {
                        ty: wgpu::BufferBindingType::Uniform,
                        has_dynamic_offset: false,
                        min_binding_size: None,
                    },
                    count: None,
                },
                // TUNNEL-GRADE: the 16^3 colour LUT, sampled trilinearly with the bloom sampler
                // (binding 10: 7..9 are HEAT-HAZE's).
                wgpu::BindGroupLayoutEntry {
                    binding: 10,
                    visibility: wgpu::ShaderStages::FRAGMENT,
                    ty: wgpu::BindingType::Texture {
                        sample_type: wgpu::TextureSampleType::Float { filterable: true },
                        view_dimension: wgpu::TextureViewDimension::D3,
                        multisampled: false,
                    },
                    count: None,
                },
                // LOCAL-EXPOSURE: the blurred bilateral grid (bloom sampler, trilinear).
                wgpu::BindGroupLayoutEntry {
                    binding: 11,
                    visibility: wgpu::ShaderStages::FRAGMENT,
                    ty: wgpu::BindingType::Texture {
                        sample_type: wgpu::TextureSampleType::Float { filterable: true },
                        view_dimension: wgpu::TextureViewDimension::D3,
                        multisampled: false,
                    },
                    count: None,
                },
                // SHOCKWAVE: the blast-shell offset field (filterable, read with the bloom sampler)
                wgpu::BindGroupLayoutEntry {
                    binding: 12,
                    visibility: wgpu::ShaderStages::FRAGMENT,
                    ty: wgpu::BindingType::Texture {
                        sample_type: wgpu::TextureSampleType::Float { filterable: true },
                        view_dimension: wgpu::TextureViewDimension::D2,
                        multisampled: false,
                    },
                    count: None,
                },
            ],
        });

        let pipeline_layout = device.create_pipeline_layout(&wgpu::PipelineLayoutDescriptor {
            label: Some("wgr_tonemap_pipeline_layout"),
            bind_group_layouts: &[Some(&layout)],
            immediate_size: 0,
        });

        // Highlight roll-to-white knobs (see tonemap.wgsl). Pushed as pipeline constants so the
        // shader keeps a no-op default and the feature costs one compare when disabled.
        //   WGR_TONEMAP_DESAT="<strength>"           -> start 0.75
        //   WGR_TONEMAP_DESAT="<start>,<strength>"
        // Absent or unparseable = off, i.e. byte-identical output to today.
        let (desat_start, desat_strength) = match std::env::var("WGR_TONEMAP_DESAT") {
            Ok(v) => {
                let mut it = v.split(',').filter_map(|p| p.trim().parse::<f64>().ok());
                match (it.next(), it.next()) {
                    (Some(a), Some(b)) => (a, b),
                    (Some(a), None) => (0.75, a),
                    _ => (0.75, 0.0),
                }
            }
            Err(_) => (0.75, 0.0),
        };
        // Hable linear-white point (see `linear_white` in tonemap.wgsl). WGR_TONEMAP_WHITE=<w>.
        let linear_white = std::env::var("WGR_TONEMAP_WHITE")
            .ok()
            .and_then(|v| v.trim().parse::<f64>().ok())
            .filter(|w| *w >= 1.0)
            .unwrap_or(11.2);
        let op = tone_op_from(std::env::var("WGR_TONEMAP").ok().as_deref());
        let le = local_exposure_from(std::env::var("WGR_LOCAL_EXPOSURE").ok().as_deref());
        let awp = awp_params(1.25, 16.29);
        let agx_exposure = agx_exposure_fit(linear_white);
        if op != ToneOp::Hable || le.on {
            eprintln!(
                "[wgr] tonemap: op={:?} agx_exposure={:.4} (mid-grey fit at white {}) local_exposure={:?}",
                op, agx_exposure, linear_white, le
            );
        }
        let constants = [
            ("desat_start", desat_start.clamp(0.0, 0.99)),
            ("desat_strength", desat_strength.clamp(0.0, 1.0)),
            ("linear_white", linear_white),
            ("agx_exposure", agx_exposure),
            ("awp_contrast", awp[0]),
            ("awp_toe_a", awp[1]),
            ("awp_slope", awp[2]),
            ("awp_w", awp[3]),
            ("le_detail", le.detail as f64),
        ];

        let pipeline = device.create_render_pipeline(&wgpu::RenderPipelineDescriptor {
            label: Some("wgr_tonemap_pipeline"),
            layout: Some(&pipeline_layout),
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
                entry_point: Some("fs_main"),
                targets: &[Some(wgpu::ColorTargetState {
                    format: swapchain_format,
                    blend: None,
                    write_mask: wgpu::ColorWrites::ALL,
                })],
                compilation_options: wgpu::PipelineCompilationOptions {
                    constants: &constants,
                    ..Default::default()
                },
            }),
            multiview_mask: None,
            cache: crate::pipeline_cache::get(&device),
        });

        // 1:1 point sample of the HDR target (same resolution as the swapchain).
        let sampler = device.create_sampler(&wgpu::SamplerDescriptor {
            label: Some("wgr_tonemap_sampler"),
            mag_filter: wgpu::FilterMode::Nearest,
            min_filter: wgpu::FilterMode::Nearest,
            ..Default::default()
        });
        // Bilinear for upsampling the half-res bloom pyramid.
        let bloom_sampler = device.create_sampler(&wgpu::SamplerDescriptor {
            label: Some("wgr_tonemap_bloom_sampler"),
            address_mode_u: wgpu::AddressMode::ClampToEdge,
            address_mode_v: wgpu::AddressMode::ClampToEdge,
            mag_filter: wgpu::FilterMode::Linear,
            min_filter: wgpu::FilterMode::Linear,
            ..Default::default()
        });

        // WgrTonemap followed by three renderer-side vec4s (`cave`, `tone_shadow`, `tone_high`
        // in tonemap.wgsl) and TUNNEL-GRADE's two (`grade`, `grade_sat`).
        let mut init = bytemuck::bytes_of(&WgrTonemap::default()).to_vec();
        init.extend_from_slice(bytemuck::cast_slice(&tone_tail(0.0, 0.0)));
        init.extend_from_slice(bytemuck::cast_slice(&crate::tunnel_grade::grade_tail_with(0.0, false)));
        init.extend_from_slice(bytemuck::cast_slice(&[look_tail()]));
        let params_buf = device.create_buffer_init(&wgpu::util::BufferInitDescriptor {
            label: Some("wgr_tonemap_params"),
            contents: &init,
            usage: wgpu::BufferUsages::UNIFORM | wgpu::BufferUsages::COPY_DST,
        });

        let probe = crate::post_optics_probe::enabled()
            .then(|| crate::post_optics_probe::Gpu::new(device, &shader, &layout, &constants));
        let clip_dummy = device.create_buffer(&wgpu::BufferDescriptor {
            label: Some("wgr_tonemap_clip_dummy"),
            size: (2 * crate::exposure::CLIP_SLOTS * 4) as u64,
            usage: wgpu::BufferUsages::STORAGE,
            mapped_at_creation: false,
        });
        let heat_buf = device.create_buffer_init(&wgpu::util::BufferInitDescriptor {
            label: Some("wgr_tonemap_heat"),
            contents: bytemuck::bytes_of(&crate::heat_haze::HeatTone::default()),
            usage: wgpu::BufferUsages::UNIFORM | wgpu::BufferUsages::COPY_DST,
        });
        let tiny = |label: &str, format: wgpu::TextureFormat| {
            device
                .create_texture(&wgpu::TextureDescriptor {
                    label: Some(label),
                    size: wgpu::Extent3d { width: 1, height: 1, depth_or_array_layers: 1 },
                    mip_level_count: 1,
                    sample_count: 1,
                    dimension: wgpu::TextureDimension::D2,
                    format,
                    usage: wgpu::TextureUsages::TEXTURE_BINDING,
                    view_formats: &[],
                })
                .create_view(&wgpu::TextureViewDescriptor::default())
        };
        let heat_dummy_mask = tiny("wgr_tonemap_heat_dummy_mask", crate::heat_haze::MASK_FORMAT);
        let heat_dummy_depth = tiny("wgr_tonemap_heat_dummy_depth", wgpu::TextureFormat::Depth32Float);
        let shock_dummy = tiny("wgr_tonemap_shock_dummy", crate::shock::MASK_FORMAT);
        let n = crate::tunnel_grade::LUT_SIZE;
        let grade_lut = device.create_texture(&wgpu::TextureDescriptor {
            label: Some("wgr_tunnel_grade_lut"),
            size: wgpu::Extent3d { width: n, height: n, depth_or_array_layers: n },
            mip_level_count: 1,
            sample_count: 1,
            dimension: wgpu::TextureDimension::D3,
            // The LUT's values are display (sRGB-coded) numbers and are interpolated as such,
            // like Unreal does -- so a plain Unorm format, not Srgb.
            format: wgpu::TextureFormat::Rgba8Unorm,
            usage: wgpu::TextureUsages::TEXTURE_BINDING | wgpu::TextureUsages::COPY_DST,
            view_formats: &[],
        });
        let grade_lut_view = grade_lut.create_view(&wgpu::TextureViewDescriptor::default());
        let grid = |label: &str| {
            device
                .create_texture(&wgpu::TextureDescriptor {
                    label: Some(label),
                    size: wgpu::Extent3d { width: LE_GRID.0, height: LE_GRID.1, depth_or_array_layers: LE_GRID.2 },
                    mip_level_count: 1,
                    sample_count: 1,
                    dimension: wgpu::TextureDimension::D3,
                    format: wgpu::TextureFormat::Rgba16Float,
                    usage: wgpu::TextureUsages::STORAGE_BINDING | wgpu::TextureUsages::TEXTURE_BINDING,
                    view_formats: &[],
                })
                .create_view(&wgpu::TextureViewDescriptor::default())
        };
        let le_raw = grid("wgr_local_exposure_raw");
        let le_grid = grid("wgr_local_exposure_grid");
        let le_shader = device.create_shader_module(wgpu::ShaderModuleDescriptor {
            label: Some("wgr_local_exposure_shader"),
            source: wgpu::ShaderSource::Wgsl(include_str!("local_exposure.wgsl").into()),
        });
        // Explicit layouts: the 1x1 exposure scale is R32Float, which a derived (filterable) layout
        // would refuse.
        let cs = wgpu::ShaderStages::COMPUTE;
        let tex = |binding: u32, dim: wgpu::TextureViewDimension| wgpu::BindGroupLayoutEntry {
            binding,
            visibility: cs,
            ty: wgpu::BindingType::Texture {
                sample_type: wgpu::TextureSampleType::Float { filterable: false },
                view_dimension: dim,
                multisampled: false,
            },
            count: None,
        };
        let store = wgpu::BindGroupLayoutEntry {
            binding: 3,
            visibility: cs,
            ty: wgpu::BindingType::StorageTexture {
                access: wgpu::StorageTextureAccess::WriteOnly,
                format: wgpu::TextureFormat::Rgba16Float,
                view_dimension: wgpu::TextureViewDimension::D3,
            },
            count: None,
        };
        let le_build_layout = device.create_bind_group_layout(&wgpu::BindGroupLayoutDescriptor {
            label: Some("wgr_local_exposure_build_layout"),
            entries: &[
                tex(0, wgpu::TextureViewDimension::D2),
                tex(1, wgpu::TextureViewDimension::D2),
                wgpu::BindGroupLayoutEntry {
                    binding: 2,
                    visibility: cs,
                    ty: wgpu::BindingType::Buffer {
                        ty: wgpu::BufferBindingType::Uniform,
                        has_dynamic_offset: false,
                        min_binding_size: None,
                    },
                    count: None,
                },
                store,
            ],
        });
        let le_blur_layout = device.create_bind_group_layout(&wgpu::BindGroupLayoutDescriptor {
            label: Some("wgr_local_exposure_blur_layout"),
            entries: &[store, tex(4, wgpu::TextureViewDimension::D3)],
        });
        let compute = |entry: &str, bgl: &wgpu::BindGroupLayout| {
            let pl = device.create_pipeline_layout(&wgpu::PipelineLayoutDescriptor {
                label: Some(entry),
                bind_group_layouts: &[Some(bgl)],
                immediate_size: 0,
            });
            device.create_compute_pipeline(&wgpu::ComputePipelineDescriptor {
                label: Some(entry),
                layout: Some(&pl),
                module: &le_shader,
                entry_point: Some(entry),
                compilation_options: Default::default(),
                cache: None,
            })
        };
        let le_build = compute("cs_build", &le_build_layout);
        let le_blur = compute("cs_blur", &le_blur_layout);
        Self {
            le_build,
            le_blur,
            le_raw,
            le_grid,
            heat_buf,
            heat_dummy_mask,
            heat_dummy_depth,
            heat_views: None,
            shock_dummy,
            shock_view: None,
            sources: None,
            grade_lut,
            grade_lut_view,
            grade_lut_gen: std::sync::atomic::AtomicU64::new(u64::MAX),
            clip_dummy,
            pipeline,
            layout,
            sampler,
            bloom_sampler,
            params_buf,
            bind: None,
            probe,
            probe_source: None,
            probe_scale: None,
            probe_epoch: 0,
        }
    }

    // Point the resolve at a (re)created HDR target view + the bloom pyramid mip0.
    // Called from ensure_hdr after the HDR target and bloom pyramid are (re)built.
    pub fn set_source(
        &mut self,
        device: &wgpu::Device,
        hdr_view: &wgpu::TextureView,
        bloom_view: &wgpu::TextureView,
        exposure_view: &wgpu::TextureView,
        clip_counts: Option<&wgpu::Buffer>,
    ) {
        if self.probe.is_some() {
            self.probe_source = Some(hdr_view.clone());
            self.probe_scale = Some(exposure_view.clone());
            self.probe_epoch = self.probe_epoch.checked_add(1).unwrap_or(u64::MAX);
        }
        self.sources = Some((hdr_view.clone(), bloom_view.clone(), exposure_view.clone(), clip_counts.cloned()));
        self.rebuild(device);
    }

    /// HEAT-HAZE: bind this frame's shimmer mask and final depth (None = the 1x1 dummies) and
    /// upload the bend's parameters. Rebuilds the bind group only when a view changed.
    pub fn set_heat(
        &mut self,
        device: &wgpu::Device,
        queue: &wgpu::Queue,
        views: Option<(&wgpu::TextureView, &wgpu::TextureView)>,
        tone: &crate::heat_haze::HeatTone,
    ) {
        queue.write_buffer(&self.heat_buf, 0, bytemuck::bytes_of(tone));
        let want = views.map(|(m, d)| (m.clone(), d.clone()));
        if want != self.heat_views {
            self.heat_views = want;
            self.rebuild(device);
        }
    }

    /// SHOCKWAVE: bind this frame's offset field (None = the zero dummy). Rebuilds only on a change.
    pub fn set_shock(&mut self, device: &wgpu::Device, view: Option<&wgpu::TextureView>) {
        let want = view.cloned();
        if want != self.shock_view {
            self.shock_view = want;
            self.rebuild(device);
        }
    }

    fn rebuild(&mut self, device: &wgpu::Device) {
        let Some((hdr_view, bloom_view, exposure_view, clip_counts)) = self.sources.as_ref() else {
            return;
        };
        let (heat_mask, heat_depth) = match self.heat_views.as_ref() {
            Some((m, d)) => (m, d),
            None => (&self.heat_dummy_mask, &self.heat_dummy_depth),
        };
        self.bind = Some(device.create_bind_group(&wgpu::BindGroupDescriptor {
            label: Some("wgr_tonemap_bind"),
            layout: &self.layout,
            entries: &[
                wgpu::BindGroupEntry { binding: 0, resource: wgpu::BindingResource::TextureView(hdr_view) },
                wgpu::BindGroupEntry { binding: 1, resource: wgpu::BindingResource::Sampler(&self.sampler) },
                wgpu::BindGroupEntry { binding: 2, resource: self.params_buf.as_entire_binding() },
                wgpu::BindGroupEntry { binding: 3, resource: wgpu::BindingResource::TextureView(bloom_view) },
                wgpu::BindGroupEntry { binding: 4, resource: wgpu::BindingResource::Sampler(&self.bloom_sampler) },
                wgpu::BindGroupEntry { binding: 5, resource: wgpu::BindingResource::TextureView(exposure_view) },
                wgpu::BindGroupEntry {
                    binding: 6,
                    resource: clip_counts.as_ref().unwrap_or(&self.clip_dummy).as_entire_binding(),
                },
                wgpu::BindGroupEntry { binding: 7, resource: wgpu::BindingResource::TextureView(heat_mask) },
                wgpu::BindGroupEntry { binding: 8, resource: wgpu::BindingResource::TextureView(heat_depth) },
                wgpu::BindGroupEntry { binding: 9, resource: self.heat_buf.as_entire_binding() },
                wgpu::BindGroupEntry { binding: 10, resource: wgpu::BindingResource::TextureView(&self.grade_lut_view) },
                wgpu::BindGroupEntry { binding: 11, resource: wgpu::BindingResource::TextureView(&self.le_grid) },
                wgpu::BindGroupEntry {
                    binding: 12,
                    resource: wgpu::BindingResource::TextureView(self.shock_view.as_ref().unwrap_or(&self.shock_dummy)),
                },
            ],
        }));
    }

    pub fn probe(
        &self,
        device: &wgpu::Device,
        encoder: &mut wgpu::CommandEncoder,
        exposure: &crate::exposure::Exposure,
        state: &mut crate::post_optics_probe::State,
        size: (u32, u32),
    ) -> Result<(), &'static str> {
        if state.attempted {
            return Err("duplicate tone resolve");
        }
        state.attempted = true;
        if !state.valid {
            return Err("overlapping/exhausted request");
        }
        let cameras = state.cameras.ok_or("invalid main cameras")?;
        if self.probe_epoch == u64::MAX {
            return Err("source serial exhausted");
        }
        let (source, meter) = exposure
            .probe_source_meter()
            .ok_or("missing current meter")?;
        if self.probe_source.as_ref() != Some(source)
            || self.probe_scale.as_ref() != Some(exposure.scale_view())
        {
            return Err("stale exposure/tone source");
        }
        let input = crate::post_optics_probe::input(
            size,
            state.request,
            state.frame,
            self.probe_epoch,
            std::env::var("WGR_SCREENSHOT_POST_OPTICS_TILES")
                .ok()
                .as_deref(),
        )?;
        state.pending = Some(self.probe.as_ref().ok_or("probe disabled")?.encode(
            device,
            encoder,
            self.bind.as_ref().ok_or("missing tone bind")?,
            meter,
            exposure.probe_params(),
            input,
            cameras,
        ));
        Ok(())
    }

    pub fn upload_params(&self, queue: &wgpu::Queue, params: &WgrTonemap, underground: f32) {
        queue.write_buffer(&self.params_buf, 0, bytemuck::bytes_of(params));
        // Sinkhole W1b: despeckle with the camera underground at all (WGR_CAVE_DESPECKLE=0 off).
        static DESPECKLE: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
        let on = *DESPECKLE.get_or_init(|| std::env::var("WGR_CAVE_DESPECKLE").map(|v| v != "0").unwrap_or(true));
        // CAVE-LOOK: y = split-tone grade strength (teal shadows, warm lights), z = extra
        // desaturation, both scaled by how far underground the camera is.
        let look = crate::cave_look();
        let u = if look.on { underground.clamp(0.0, 1.0) } else { 0.0 };
        // TUNNEL-OPTIK A9: a frame counter for the grain's seed.
        static FRAME: std::sync::atomic::AtomicU32 = std::sync::atomic::AtomicU32::new(0);
        let seed = (FRAME.fetch_add(1, std::sync::atomic::Ordering::Relaxed) % 256) as f32;
        let mut tail = tone_tail(underground, seed);
        tail[0] = [if on && underground > 0.05 { 1.0 } else { 0.0 }, look.grade * u, look.desat * u, seed];
        // TUNNEL-GRADE: neutral (and the shader skips the block) unless switched on underground.
        let grade = crate::tunnel_grade::grade_tail(underground);
        let mut all = [[0.0f32; 4]; 6];
        all[..3].copy_from_slice(&tail);
        all[3..5].copy_from_slice(&grade);
        all[5] = look_tail();
        queue.write_buffer(&self.params_buf, std::mem::size_of::<WgrTonemap>() as u64, bytemuck::cast_slice(&all));
        self.sync_grade_lut(queue);
    }

    /// TUNNEL-GRADE: upload the LUT volume when it changed (and the identity on the first frame).
    fn sync_grade_lut(&self, queue: &wgpu::Queue) {
        use std::sync::atomic::Ordering;
        let lut_gen = crate::tunnel_grade::lut_generation();
        if self.grade_lut_gen.load(Ordering::Relaxed) == lut_gen {
            return;
        }
        self.grade_lut_gen.store(lut_gen, Ordering::Relaxed);
        let (data, _) = crate::tunnel_grade::lut_volume();
        let n = crate::tunnel_grade::LUT_SIZE;
        queue.write_texture(
            wgpu::TexelCopyTextureInfo {
                texture: &self.grade_lut,
                mip_level: 0,
                origin: wgpu::Origin3d::ZERO,
                aspect: wgpu::TextureAspect::All,
            },
            &data,
            wgpu::TexelCopyBufferLayout { offset: 0, bytes_per_row: Some(n * 4), rows_per_image: Some(n) },
            wgpu::Extent3d { width: n, height: n, depth_or_array_layers: n },
        );
    }

    /// LOCAL-EXPOSURE: build and blur the bilateral grid from the current HDR source. Must run
    /// after the exposure pass (it reads this frame's scale) and before the resolve. No-op off.
    pub fn render_local_exposure(&self, device: &wgpu::Device, encoder: &mut wgpu::CommandEncoder) {
        if !live_local_exposure().on {
            return;
        }
        let Some((hdr_view, _, exposure_view, _)) = self.sources.as_ref() else {
            return;
        };
        let build = device.create_bind_group(&wgpu::BindGroupDescriptor {
            label: Some("wgr_local_exposure_build"),
            layout: &self.le_build.get_bind_group_layout(0),
            entries: &[
                wgpu::BindGroupEntry { binding: 0, resource: wgpu::BindingResource::TextureView(hdr_view) },
                wgpu::BindGroupEntry { binding: 1, resource: wgpu::BindingResource::TextureView(exposure_view) },
                wgpu::BindGroupEntry {
                    binding: 2,
                    resource: wgpu::BindingResource::Buffer(wgpu::BufferBinding {
                        buffer: &self.params_buf,
                        offset: 0,
                        size: wgpu::BufferSize::new(16),
                    }),
                },
                wgpu::BindGroupEntry { binding: 3, resource: wgpu::BindingResource::TextureView(&self.le_raw) },
            ],
        });
        let blur = device.create_bind_group(&wgpu::BindGroupDescriptor {
            label: Some("wgr_local_exposure_blur"),
            layout: &self.le_blur.get_bind_group_layout(0),
            entries: &[
                wgpu::BindGroupEntry { binding: 3, resource: wgpu::BindingResource::TextureView(&self.le_grid) },
                wgpu::BindGroupEntry { binding: 4, resource: wgpu::BindingResource::TextureView(&self.le_raw) },
            ],
        });
        encoder.push_debug_group("wgr_local_exposure");
        {
            let mut pass = encoder.begin_compute_pass(&wgpu::ComputePassDescriptor {
                label: Some("wgr_local_exposure"),
                timestamp_writes: None,
            });
            pass.set_pipeline(&self.le_build);
            pass.set_bind_group(0, &build, &[]);
            pass.dispatch_workgroups(LE_GRID.0, LE_GRID.1, 1);
            pass.set_pipeline(&self.le_blur);
            pass.set_bind_group(0, &blur, &[]);
            pass.dispatch_workgroups(LE_GRID.0.div_ceil(4), LE_GRID.1.div_ceil(4), LE_GRID.2.div_ceil(4));
        }
        encoder.pop_debug_group();
    }

    // Draw the fullscreen resolve into an already-begun render pass targeting the
    // swapchain. No-op until a source view has been set.
    pub fn render(&self, pass: &mut wgpu::RenderPass<'_>) {
        let Some(bind) = self.bind.as_ref() else {
            return;
        };
        pass.set_pipeline(&self.pipeline);
        pass.set_bind_group(0, bind, &[]);
        pass.draw(0..3, 0..1);
    }
}

/// TUNNEL-OPTIK A7/A9: the renderer-side tail after WgrTonemap: `cave` (filled by the caller),
/// `tone_shadow` (rgb split-tone shadow colour, w vignette), `tone_high` (rgb highlight colour,
/// w grain). Defaults reproduce the historical constants and leave vignette and grain at 0.
pub(crate) fn tone_tail(underground: f32, seed: f32) -> [[f32; 4]; 3] {
    use crate::tunables::tune;
    let u = if underground.is_finite() { underground.clamp(0.0, 1.0) } else { 0.0 };
    let c = |name: &str, d: f32| {
        let v = tune(name, d);
        if v.is_finite() { v.clamp(0.0, 4.0) } else { d }
    };
    let amount = |global: &str, cave: &str, max: f32| {
        let g = tune(global, 0.0);
        let k = tune(cave, 0.0);
        let g = if g.is_finite() { g.max(0.0) } else { 0.0 };
        let k = if k.is_finite() { k.max(0.0) } else { 0.0 };
        (g + k * u).min(max)
    };
    [
        [0.0, 0.0, 0.0, seed],
        [
            c("WGR_CAVE_TONE_SHADOW_R", 0.80),
            c("WGR_CAVE_TONE_SHADOW_G", 0.98),
            c("WGR_CAVE_TONE_SHADOW_B", 1.06),
            amount("WGR_VIGNETTE", "WGR_CAVE_VIGNETTE", 1.0),
        ],
        [
            c("WGR_CAVE_TONE_HIGH_R", 1.08),
            c("WGR_CAVE_TONE_HIGH_G", 0.98),
            c("WGR_CAVE_TONE_HIGH_B", 0.84),
            amount("WGR_GRAIN", "WGR_CAVE_GRAIN", 0.5),
        ],
    ]
}

#[cfg(test)]
mod tone_op_tests {
    use super::*;

    #[test]
    fn names_pick_the_curve_and_numbers_keep_hable() {
        assert_eq!(tone_op_from(None), ToneOp::Hable);
        assert_eq!(tone_op_from(Some("1")), ToneOp::Hable);
        assert_eq!(tone_op_from(Some("hable")), ToneOp::Hable);
        assert_eq!(tone_op_from(Some(" AgX ")), ToneOp::Agx);
        assert_eq!(tone_op_from(Some("tony")), ToneOp::Agx);
    }

    #[test]
    fn agx_fit_puts_hable_mid_grey_on_0_18() {
        let w = 11.2;
        let x0 = hable_mid_grey_input(w);
        let white = hable_partial(w);
        assert!((hable_partial(x0) / white - 0.18).abs() < 1e-6);
        let k = agx_exposure_fit(w);
        assert!((k * x0 - 0.18).abs() < 1e-9);
        assert!(k > 0.2 && k < 0.5, "{k}");
    }

    #[test]
    fn awp_toe_crosses_mid_grey_and_is_continuous_in_slope() {
        let [c, a, slope, _w] = awp_params(1.25, 16.29);
        let x = 0.18f64;
        let toe = x.powf(c) / (x.powf(c) + a);
        assert!((toe - 0.18).abs() < 1e-9);
        let h = 1e-6;
        let toe2 = (x + h).powf(c) / ((x + h).powf(c) + a);
        assert!(((toe2 - toe) / h - slope).abs() < 1e-3);
    }

    #[test]
    fn local_exposure_parses_and_defaults_off() {
        assert!(!local_exposure_from(None).on);
        let c = local_exposure_from(Some("1,0.7,0.9"));
        assert!(c.on && (c.highlight - 0.7).abs() < 1e-6 && (c.shadow - 0.9).abs() < 1e-6);
    }

    #[test]
    fn tonemap_and_local_exposure_wgsl_validate() {
        for (src, what) in [(include_str!("tonemap.wgsl"), "tonemap"), (include_str!("local_exposure.wgsl"), "local_exposure")] {
            let module = naga::front::wgsl::parse_str(src).unwrap_or_else(|e| panic!("{what}: {}", e));
            naga::valid::Validator::new(naga::valid::ValidationFlags::all(), naga::valid::Capabilities::all())
                .validate(&module)
                .unwrap_or_else(|e| panic!("{what}: {e:?}"));
        }
    }
}

#[cfg(test)]
mod tone_tail_tests {
    #[test]
    fn tone_tail_defaults_are_todays_constants_and_no_vignette_or_grain() {
        if ["WGR_VIGNETTE", "WGR_CAVE_VIGNETTE", "WGR_GRAIN", "WGR_CAVE_GRAIN"].iter().any(|n| std::env::var(n).is_ok()) {
            return;
        }
        let t = super::tone_tail(1.0, 0.0);
        assert_eq!(&t[1][..3], &[0.80, 0.98, 1.06]);
        assert_eq!(&t[2][..3], &[1.08, 0.98, 0.84]);
        assert_eq!(t[1][3], 0.0);
        assert_eq!(t[2][3], 0.0);
        let src = include_str!("tonemap.wgsl");
        assert!(src.contains("tone_shadow: vec4<f32>,") && src.contains("tone_high: vec4<f32>,"));
    }
}
