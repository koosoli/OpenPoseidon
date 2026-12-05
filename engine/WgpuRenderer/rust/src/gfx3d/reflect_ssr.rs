//! REFLECT-001 phase E: screen-space reflections for classified object surfaces (paint, chrome,
//! glass, lamps) in the per-draw object pass.
//!
//! Phase D reflects a prefiltered SKY: nothing standing in the world -- trees, houses, the next
//! car, the ground a door is parked on -- can appear in a bonnet that way. Vehicles are drawn
//! INSIDE the opaque pass, so unlike water (which draws after an opaque snapshot) they cannot
//! read this frame's lit image. The standard answer, and the one used here:
//!
//! * the ray is marched against THIS frame's geometry -- GTAO's linear view-Z chain
//!   (gtao_depth_mips.rs, mip 0), built from the depth prepass before the colour pass;
//! * the colour at the hit is read from the PREVIOUS frame's lit HDR image (`prev_color`, a
//!   copy taken at the end of every frame), reprojected through the previous camera.
//!
//! Both inputs belong to the main scene camera only; the shader gates on `frame.gtao.x`, which
//! is 1 exactly for that camera on frames GTAO ran (the planar reflection camera, the weapon
//! segment and cockpit views keep the phase-D environment).
//!
//! Off unless WGR_REFLECT / WGR_REFLECT_DEBUG / WGR_WINDOW_GLASS (sky::env_prefilter::enabled): no copy, no
//! march, params.misc.x = 0.

#[repr(C)]
#[derive(Clone, Copy, bytemuck::Pod, bytemuck::Zeroable)]
pub(crate) struct SsrParams {
    /// Previous frame's clip space from THIS frame's camera-relative position:
    /// prev_proj * prev_view * translate(cur_cam - prev_cam). Column-major.
    pub reproj: [f32; 16],
    /// x = enabled (1/0), y = width, z = height, w = max march distance (m).
    pub misc: [f32; 4],
    /// x = share of the normal map's tilt the reflected direction keeps (WGR_REFLECT_NMAP,
    /// default 0.35, for an in-game A/B without a rebuild); y = highest mip of `prev_color`
    /// (the blur a rough lobe may ask for); z = how many `glass` entries are live; w = 1 while
    /// this frame's FIRE-VEIL is written (fire_march.wgsl fs_fire_veil; see `mark_veil`).
    pub tune: [f32; 4],
    /// REFLECT R.5/R.6: x = the finest pyramid level of the panes' march (0 = full resolution),
    /// y = the step budget for the quality level (0 = no march), z = pixels per trace texel along
    /// each axis (R.6, 1). Its own lane: tune.z / tune.w carry window glass and FIRE-VEIL.
    pub march: [f32; 4],
    /// R.6b: x = panes march (WGR_REFLECT_SSR_GLASS, default 1), y/z = pane distance (m) where
    /// its hits start to fade / where panes stop marching (WGR_REFLECT_SSR_GLASS_NEAR / _FAR,
    /// 25 / 50), w = opaque surfaces read the trace pass' hits (WGR_REFLECT_SSR_GATHER).
    pub pane: [f32; 4],
    /// REFLECT TJS (sky::env_prefilter::tjs_mask): x = the WGR_REFLECT_TJS bit mask, y = the
    /// specular anti-aliasing threshold (max added alpha^2), z = its variance scale, w unused.
    pub tjs: [f32; 4],
    /// WGR_WINDOW_GLASS: broken building panes nearest the camera, (world x, y, z, radius); the
    /// glass shader cuts the pane texels inside them out (shader3d.wgsl, building_glass_broken).
    pub glass: [[f32; 4]; GLASS_BREAKS_MAX],
    /// REFLECT-VOL (reflect_volume.rs shader_lanes): the voxel scene's ABSOLUTE corner + voxel
    /// size, its counts + valid, and (on, indirect gain, sun gain, debug view).
    pub vol: [[f32; 4]; 3],
}
/// Must match WGR_WINDOW_GLASS_BREAKS_MAX (wgpu_renderer.hpp) and the shader's array length.
pub(crate) const GLASS_BREAKS_MAX: usize = 64;
const _: () = assert!(std::mem::size_of::<SsrParams>() == 144 + 16 * GLASS_BREAKS_MAX + 48);
/// TJS bit 4: Tokuyoshi & Kaplanyan's kernel as Filament ships it -- alpha^2 grows by
/// 2 * scale * (|dN/dx|^2 + |dN/dy|^2), at most the threshold.
const TJS_SPEC_AA_THRESHOLD: f32 = 0.18;
const TJS_SPEC_AA_VARIANCE: f32 = 0.15;

fn env_f32(name: &str, default: f32) -> f32 {
    std::env::var(name).ok().and_then(|v| v.trim().parse::<f32>().ok()).filter(|v| v.is_finite()).unwrap_or(default)
}

/// WGR_REFLECT_SSR=0 keeps phase D only (A/B of the screen-space part).
pub(crate) fn ssr_enabled_by_env() -> bool {
    ssr_switch()
}

fn ssr_switch() -> bool {
    static ON: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    *ON.get_or_init(|| env_f32("WGR_REFLECT_SSR", 1.0) != 0.0)
}

/// R.6b measurement switches, each 1 unless set to 0: the trace pass, the panes' own march and
/// the opaque surfaces' read of the trace. Off, a part costs nothing, so an A/B run says what it
/// costs; the shipped look needs all three.
fn part_switch(name: &str) -> bool {
    env_f32(name, 1.0) != 0.0
}

fn glass_params() -> [f32; 4] {
    static V: std::sync::OnceLock<[f32; 4]> = std::sync::OnceLock::new();
    *V.get_or_init(|| {
        let near = env_f32("WGR_REFLECT_SSR_GLASS_NEAR", 25.0).max(0.0);
        let far = env_f32("WGR_REFLECT_SSR_GLASS_FAR", 50.0).max(near + 0.5);
        [
            if part_switch("WGR_REFLECT_SSR_GLASS") { 1.0 } else { 0.0 },
            near,
            far,
            if part_switch("WGR_REFLECT_SSR_GATHER") { 1.0 } else { 0.0 },
        ]
    })
}

fn trace_switch() -> bool {
    static ON: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    *ON.get_or_init(|| part_switch("WGR_REFLECT_SSR_TRACE"))
}

fn normal_map_share() -> f32 {
    static V: std::sync::OnceLock<f32> = std::sync::OnceLock::new();
    *V.get_or_init(|| env_f32("WGR_REFLECT_NMAP", 0.35).clamp(0.0, 1.0))
}

pub(crate) const SSR_MAX_DISTANCE: f32 = 80.0;

/// Per quality level: the trace pass' resolution (pixels per trace texel along each axis, 1 =
/// every pixel, 2 = one pixel of each 2x2 block) and the march's iteration budget; budget 0 = no
/// screen-space march.
///
/// R.5 marched every reflective fragment inside the colour pass (budgets 96 / 160 / 256, all at
/// full resolution). R.6 (owner, 2026-11-02: "very high" must run well; measured 38 FPS against
/// 120 with reflections off at his 2560x1080 / MSAA 8x / 125 %) marches once per pixel in a pass
/// of its own (reflect_ssr_trace.wgsl). R.6 traced Medium and High once per 2x2 block; the
/// colour pass blended the block back by depth, but a person's edge came out in steps (debug
/// view 7, 31934db). Measured uncapped (R.6c, a10374c, 2560x1080 / MSAA 8x / 125 %, 21
/// Peugeots): the whole reflection costs 2.2 ms at Very high against 7.4 ms in R.5d, and the
/// trace pass about 1 ms of that at every pixel and 256 steps -- so every level traces every
/// pixel now and the levels differ in reach (budget) only. The march still resolves its hits on
/// the full-resolution chain (R.5c: a half-resolution chain printed stripes on the ground).
pub(crate) fn ssr_level_params(level: u32) -> (u32, u32) {
    match level {
        0 | 1 => (1, 0),
        2 => (1, 96),
        3 => (1, 160),
        _ => (1, 256),
    }
}

/// R.6: the farthest view depth (m) the trace pass marches from. Beyond it a car is a few dozen
/// pixels wide and the prefiltered environment carries its reflection; the far terrain, which
/// is most of the screen at a low camera, costs nothing.
pub(crate) const SSR_TRACE_MAX_Z: f32 = 500.0;

/// Whether this level marches the screen at all (and so needs the previous frame's colour).
pub(crate) fn ssr_level_marches(level: u32) -> bool {
    ssr_level_params(level).1 > 0
}
/// E.3: `prev_color` carries a box-filtered mip chain so a rough lobe reads the world blurred
/// by its own width -- a clear coat sharp, the paint underneath soft, as in the reference
/// renders -- instead of the full-resolution image at every roughness.
pub(crate) const PREV_MIPS_MAX: u32 = 6;

fn mip_count(width: u32, height: u32) -> u32 {
    (32 - width.max(height).max(1).leading_zeros()).min(PREV_MIPS_MAX)
}

struct MipLevel {
    target: wgpu::TextureView,
    bind: wgpu::BindGroup,
}

pub(crate) struct ReflectSsr {
    tex: Option<wgpu::Texture>,
    view: Option<wgpu::TextureView>,
    mips: u32,
    levels: Vec<MipLevel>,
    down_pipeline: wgpu::RenderPipeline,
    down_layout: wgpu::BindGroupLayout,
    down_sampler: wgpu::Sampler,
    size: (u32, u32),
    /// The copy target holds a real frame (false after create/resize until the first copy).
    valid: bool,
    /// REN-GI-012: a frame was copied since the target was (re)made. Unlike `valid` it does not
    /// follow the reflection level, which the screen-space GI does not depend on.
    copied: bool,
    /// Bumped whenever `view` changes, so the group-1 binds know to rebuild.
    pub(crate) generation: u64,
    pub(crate) dummy_color: wgpu::TextureView,
    pub(crate) dummy_depth: wgpu::TextureView,
    pub(crate) sampler: wgpu::Sampler,
    pub(crate) params: wgpu::Buffer,
    /// WGR_WINDOW_GLASS: this frame's broken panes (set from the engine, written with the params).
    glass: Vec<[f32; 4]>,
    /// FIRE-VEIL: half-resolution (radiance, transmittance) and smoke distance of the fire
    /// volumes, written by the fire march and read by the blended object draws (group 1, 9/10).
    pub(crate) veil: Option<(wgpu::Texture, wgpu::TextureView, wgpu::Texture, wgpu::TextureView)>,
    veil_size: (u32, u32),
    dummy_veil: wgpu::TextureView,
    dummy_veil_at: wgpu::TextureView,
    // R.6: the once-per-pixel trace pass (reflect_ssr_trace.wgsl) and its hit target.
    trace_pipeline: wgpu::ComputePipeline,
    trace_layout: wgpu::BindGroupLayout,
    trace_params: wgpu::Buffer,
    trace_tex: Option<wgpu::Texture>,
    trace_view: Option<wgpu::TextureView>,
    /// (width, height, scale) the hit target was made for.
    trace_dims: (u32, u32, u32),
    dummy_trace: wgpu::TextureView,
    /// The trace bind and what it was built from: (generation, depth generation).
    trace_bind: Option<(wgpu::BindGroup, (u64, u64))>,
    /// This frame's march switch and reprojection, as `upload` worked them out.
    on: bool,
    reproj: [f32; 16],
    /// REFLECT-VOL: the lanes `upload` writes (set_volume_lanes keeps them current).
    vol: [[f32; 4]; 3],
}

#[repr(C)]
#[derive(Clone, Copy, bytemuck::Pod, bytemuck::Zeroable)]
struct TraceParams {
    proj: [f32; 16],
    reproj: [f32; 16],
    misc: [f32; 4],
    tune: [f32; 4],
}
const _: () = assert!(std::mem::size_of::<TraceParams>() == 160);

impl ReflectSsr {
    pub(crate) fn new(device: &wgpu::Device, composer: &mut naga_oil::compose::Composer) -> Self {
        let one = |label: &str, format: wgpu::TextureFormat| {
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
        let sampler = device.create_sampler(&wgpu::SamplerDescriptor {
            label: Some("wgr_reflect_ssr_sampler"),
            address_mode_u: wgpu::AddressMode::ClampToEdge,
            address_mode_v: wgpu::AddressMode::ClampToEdge,
            address_mode_w: wgpu::AddressMode::ClampToEdge,
            mag_filter: wgpu::FilterMode::Linear,
            min_filter: wgpu::FilterMode::Linear,
            mipmap_filter: wgpu::MipmapFilterMode::Linear,
            ..Default::default()
        });
        let down_sampler = device.create_sampler(&wgpu::SamplerDescriptor {
            label: Some("wgr_reflect_ssr_down_sampler"),
            address_mode_u: wgpu::AddressMode::ClampToEdge,
            address_mode_v: wgpu::AddressMode::ClampToEdge,
            mag_filter: wgpu::FilterMode::Linear,
            min_filter: wgpu::FilterMode::Linear,
            ..Default::default()
        });
        let down_layout = device.create_bind_group_layout(&wgpu::BindGroupLayoutDescriptor {
            label: Some("wgr_reflect_ssr_down_layout"),
            entries: &[
                wgpu::BindGroupLayoutEntry {
                    binding: 0,
                    visibility: wgpu::ShaderStages::FRAGMENT,
                    ty: wgpu::BindingType::Texture {
                        sample_type: wgpu::TextureSampleType::Float { filterable: true },
                        view_dimension: wgpu::TextureViewDimension::D2,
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
            ],
        });
        let module = device.create_shader_module(wgpu::ShaderModuleDescriptor {
            label: Some("wgr_reflect_ssr_down"),
            source: wgpu::ShaderSource::Wgsl(DOWN_WGSL.into()),
        });
        let down_pl = device.create_pipeline_layout(&wgpu::PipelineLayoutDescriptor {
            label: Some("wgr_reflect_ssr_down"),
            bind_group_layouts: &[Some(&down_layout)],
            immediate_size: 0,
        });
        let down_pipeline = device.create_render_pipeline(&wgpu::RenderPipelineDescriptor {
            label: Some("wgr_reflect_ssr_down"),
            layout: Some(&down_pl),
            vertex: wgpu::VertexState {
                module: &module,
                entry_point: Some("vs_main"),
                buffers: &[],
                compilation_options: Default::default(),
            },
            primitive: wgpu::PrimitiveState::default(),
            depth_stencil: None,
            multisample: wgpu::MultisampleState::default(),
            fragment: Some(wgpu::FragmentState {
                module: &module,
                entry_point: Some("fs_down"),
                targets: &[Some(wgpu::ColorTargetState {
                    format: HDR_FORMAT,
                    blend: None,
                    write_mask: wgpu::ColorWrites::ALL,
                })],
                compilation_options: Default::default(),
            }),
            multiview_mask: None,
            cache: crate::pipeline_cache::get(&device),
        });
        let params = device.create_buffer(&wgpu::BufferDescriptor {
            label: Some("wgr_reflect_ssr_params"),
            size: std::mem::size_of::<SsrParams>() as u64,
            usage: wgpu::BufferUsages::UNIFORM | wgpu::BufferUsages::COPY_DST,
            mapped_at_creation: false,
        });
        let trace_layout = device.create_bind_group_layout(&wgpu::BindGroupLayoutDescriptor {
            label: Some("wgr_reflect_ssr_trace_layout"),
            entries: &[
                wgpu::BindGroupLayoutEntry {
                    binding: 0,
                    visibility: wgpu::ShaderStages::COMPUTE,
                    ty: wgpu::BindingType::Texture {
                        sample_type: wgpu::TextureSampleType::Float { filterable: false },
                        view_dimension: wgpu::TextureViewDimension::D2,
                        multisampled: false,
                    },
                    count: None,
                },
                wgpu::BindGroupLayoutEntry {
                    binding: 1,
                    visibility: wgpu::ShaderStages::COMPUTE,
                    ty: wgpu::BindingType::Texture {
                        sample_type: wgpu::TextureSampleType::Float { filterable: false },
                        view_dimension: wgpu::TextureViewDimension::D2,
                        multisampled: false,
                    },
                    count: None,
                },
                wgpu::BindGroupLayoutEntry {
                    binding: 2,
                    visibility: wgpu::ShaderStages::COMPUTE,
                    ty: wgpu::BindingType::Buffer {
                        ty: wgpu::BufferBindingType::Uniform,
                        has_dynamic_offset: false,
                        min_binding_size: wgpu::BufferSize::new(std::mem::size_of::<TraceParams>() as u64),
                    },
                    count: None,
                },
                wgpu::BindGroupLayoutEntry {
                    binding: 3,
                    visibility: wgpu::ShaderStages::COMPUTE,
                    ty: wgpu::BindingType::StorageTexture {
                        access: wgpu::StorageTextureAccess::WriteOnly,
                        format: TRACE_FORMAT,
                        view_dimension: wgpu::TextureViewDimension::D2,
                    },
                    count: None,
                },
            ],
        });
        let trace_module = crate::shaders::make_module(
            device,
            composer,
            "wgr_reflect_ssr_trace",
            include_str!("reflect_ssr_trace.wgsl"),
            "gfx3d/reflect_ssr_trace.wgsl",
        );
        let trace_pl = device.create_pipeline_layout(&wgpu::PipelineLayoutDescriptor {
            label: Some("wgr_reflect_ssr_trace"),
            bind_group_layouts: &[Some(&trace_layout)],
            immediate_size: 0,
        });
        let trace_pipeline = device.create_compute_pipeline(&wgpu::ComputePipelineDescriptor {
            label: Some("wgr_reflect_ssr_trace"),
            layout: Some(&trace_pl),
            module: &trace_module,
            entry_point: Some("cs_trace"),
            compilation_options: Default::default(),
            cache: crate::pipeline_cache::get(&device),
        });
        let trace_params = device.create_buffer(&wgpu::BufferDescriptor {
            label: Some("wgr_reflect_ssr_trace_params"),
            size: std::mem::size_of::<TraceParams>() as u64,
            usage: wgpu::BufferUsages::UNIFORM | wgpu::BufferUsages::COPY_DST,
            mapped_at_creation: false,
        });
        Self {
            tex: None,
            view: None,
            mips: 1,
            levels: Vec::new(),
            down_pipeline,
            down_layout,
            down_sampler,
            size: (0, 0),
            valid: false,
            copied: false,
            generation: 0,
            dummy_color: one("wgr_reflect_ssr_dummy_color", HDR_FORMAT),
            dummy_depth: one("wgr_reflect_ssr_dummy_depth", wgpu::TextureFormat::R32Float),
            sampler,
            params,
            glass: Vec::new(),
            veil: None,
            veil_size: (0, 0),
            dummy_veil: one("wgr_fire_veil_dummy", crate::fire::VEIL_FORMAT),
            dummy_veil_at: one("wgr_fire_veil_at_dummy", crate::fire::VEIL_AT_FORMAT),
            trace_pipeline,
            trace_layout,
            trace_params,
            trace_tex: None,
            trace_view: None,
            trace_dims: (0, 0, 0),
            dummy_trace: one("wgr_reflect_ssr_dummy_trace", TRACE_FORMAT),
            trace_bind: None,
            on: false,
            reproj: [0.0; 16],
            vol: [[0.0; 4]; 3],
        }
    }

    /// FIRE-VEIL: (re)size the veil to half of `render` (rounded up). Bumps `generation` when the
    /// textures change, so the group-1 binds pick them up.
    pub(crate) fn ensure_veil(&mut self, device: &wgpu::Device, render: (u32, u32)) {
        let size = (render.0.div_ceil(2).max(1), render.1.div_ceil(2).max(1));
        if self.veil.is_some() && self.veil_size == size {
            return;
        }
        let make = |label: &str, format: wgpu::TextureFormat| {
            let tex = device.create_texture(&wgpu::TextureDescriptor {
                label: Some(label),
                size: wgpu::Extent3d { width: size.0, height: size.1, depth_or_array_layers: 1 },
                mip_level_count: 1,
                sample_count: 1,
                dimension: wgpu::TextureDimension::D2,
                format,
                usage: wgpu::TextureUsages::RENDER_ATTACHMENT | wgpu::TextureUsages::TEXTURE_BINDING,
                view_formats: &[],
            });
            let view = tex.create_view(&wgpu::TextureViewDescriptor::default());
            (tex, view)
        };
        let (vt, vv) = make("wgr_fire_veil", crate::fire::VEIL_FORMAT);
        let (at, av) = make("wgr_fire_veil_at", crate::fire::VEIL_AT_FORMAT);
        self.veil = Some((vt, vv, at, av));
        self.veil_size = size;
        self.generation += 1;
    }

    /// The veil's two views for the fire march to write, once `ensure_veil` made them.
    pub(crate) fn veil_targets(&self) -> Option<(&wgpu::TextureView, &wgpu::TextureView)> {
        self.veil.as_ref().map(|(_, v, _, a)| (v, a))
    }

    /// The veil views to bind (1x1 dummies before `ensure_veil`).
    pub(crate) fn veil_views(&self) -> (&wgpu::TextureView, &wgpu::TextureView) {
        self.veil.as_ref().map_or((&self.dummy_veil, &self.dummy_veil_at), |(_, v, _, a)| (v, a))
    }

    /// FIRE-VEIL: the fire march wrote the veil this frame (`upload` cleared the flag; this queue
    /// write lands after it and before the frame's commands run).
    pub(crate) fn mark_veil(&self, queue: &wgpu::Queue) {
        queue.write_buffer(&self.params, std::mem::offset_of!(SsrParams, tune) as u64 + 12, bytemuck::bytes_of(&1.0f32));
    }

    /// WGR_WINDOW_GLASS: (x, y, z, radius) quadruples; anything past GLASS_BREAKS_MAX is dropped.
    pub(crate) fn set_glass_breaks(&mut self, xyzr: &[f32]) {
        self.glass.clear();
        self.glass.extend(xyzr.chunks_exact(4).take(GLASS_BREAKS_MAX).map(|c| [c[0], c[1], c[2], c[3]]));
    }

    /// R.6: the hit target the object shader reads (group 1 binding 9), or the 1x1 dummy.
    pub(crate) fn trace_view(&self) -> &wgpu::TextureView {
        self.trace_view.as_ref().unwrap_or(&self.dummy_trace)
    }

    /// R.6: (re)allocate the hit target for the scene depth size at this level's trace
    /// resolution. Call before the group-1 binds are (re)built: a new target bumps `generation`.
    pub(crate) fn ensure_trace(&mut self, device: &wgpu::Device, depth_size: (u32, u32)) {
        let (scale, budget) = ssr_level_params(crate::sky::env_prefilter::level());
        if budget == 0 || depth_size.0 == 0 || depth_size.1 == 0 {
            return;
        }
        let dims = (depth_size.0.div_ceil(scale), depth_size.1.div_ceil(scale), scale);
        if self.trace_tex.is_some() && self.trace_dims == dims {
            return;
        }
        let tex = device.create_texture(&wgpu::TextureDescriptor {
            label: Some("wgr_reflect_ssr_trace"),
            size: wgpu::Extent3d { width: dims.0, height: dims.1, depth_or_array_layers: 1 },
            mip_level_count: 1,
            sample_count: 1,
            dimension: wgpu::TextureDimension::D2,
            format: TRACE_FORMAT,
            usage: wgpu::TextureUsages::TEXTURE_BINDING | wgpu::TextureUsages::STORAGE_BINDING,
            view_formats: &[],
        });
        self.trace_view = Some(tex.create_view(&wgpu::TextureViewDescriptor::default()));
        self.trace_tex = Some(tex);
        self.trace_dims = dims;
        self.trace_bind = None;
        self.generation += 1;
    }

    /// R.6: march once per trace texel, after the depth prepass, GTAO's view-Z chain (built to
    /// level 6 while the march runs) and the normal resolve, before the colour pass reads the
    /// hits. `proj`/`view` are the main camera's (the one the prepass rasterised). No-op while
    /// the march is off this frame -- the object shader then reads nothing (ssr.misc.x = 0).
    #[allow(clippy::too_many_arguments)]
    pub(crate) fn dispatch_trace(
        &mut self,
        device: &wgpu::Device,
        queue: &wgpu::Queue,
        encoder: &mut wgpu::CommandEncoder,
        depth_mips: &wgpu::TextureView,
        normal: &wgpu::TextureView,
        depth_gen: u64,
        proj: &[f32; 16],
        view: &[f32; 16],
    ) {
        if !self.on || !trace_switch() {
            return;
        }
        let Some(target) = self.trace_view.clone() else {
            return;
        };
        let (scale, budget) = ssr_level_params(crate::sky::env_prefilter::level());
        if budget == 0 || scale != self.trace_dims.2 {
            return;
        }
        let key = (self.generation, depth_gen);
        if self.trace_bind.as_ref().map(|(_, k)| *k) != Some(key) {
            let bind = device.create_bind_group(&wgpu::BindGroupDescriptor {
                label: Some("wgr_reflect_ssr_trace_bind"),
                layout: &self.trace_layout,
                entries: &[
                    wgpu::BindGroupEntry { binding: 0, resource: wgpu::BindingResource::TextureView(depth_mips) },
                    wgpu::BindGroupEntry { binding: 1, resource: wgpu::BindingResource::TextureView(normal) },
                    wgpu::BindGroupEntry { binding: 2, resource: self.trace_params.as_entire_binding() },
                    wgpu::BindGroupEntry { binding: 3, resource: wgpu::BindingResource::TextureView(&target) },
                ],
            });
            self.trace_bind = Some((bind, key));
        }
        let params = TraceParams {
            proj: *proj,
            reproj: view_reprojection(&self.reproj, view),
            misc: [1.0, self.size.0 as f32, self.size.1 as f32, SSR_MAX_DISTANCE],
            tune: [scale as f32, SSR_TRACE_MAX_Z, 0.0, budget as f32],
        };
        queue.write_buffer(&self.trace_params, 0, bytemuck::bytes_of(&params));
        let Some((bind, _)) = self.trace_bind.as_ref() else {
            return;
        };
        let mut pass = encoder.begin_compute_pass(&wgpu::ComputePassDescriptor {
            label: Some("wgr_reflect_ssr_trace"),
            timestamp_writes: None,
        });
        pass.set_pipeline(&self.trace_pipeline);
        pass.set_bind_group(0, bind, &[]);
        pass.dispatch_workgroups(self.trace_dims.0.div_ceil(8), self.trace_dims.1.div_ceil(8), 1);
    }

    /// REN-GI-012: last frame's lit image is in the copy target.
    /// How many mips `prev_color` carries (SSR-ALL picks the hit's blur from them).
    pub(crate) fn prev_mips(&self) -> u32 {
        self.mips
    }

    pub(crate) fn prev_ready(&self) -> bool {
        self.tex.is_some() && self.copied
    }

    /// The previous-frame colour to bind, or the 1x1 dummy.
    pub(crate) fn color_view(&self) -> &wgpu::TextureView {
        self.view.as_ref().unwrap_or(&self.dummy_color)
    }

    /// (Re)allocate the copy target for the HDR scene size. Invalidates its contents.
    pub(crate) fn ensure(&mut self, device: &wgpu::Device, width: u32, height: u32) {
        let size = (width.max(1), height.max(1));
        if self.tex.is_some() && self.size == size {
            return;
        }
        let mips = mip_count(size.0, size.1);
        let tex = device.create_texture(&wgpu::TextureDescriptor {
            label: Some("wgr_reflect_ssr_prev_color"),
            size: wgpu::Extent3d { width: size.0, height: size.1, depth_or_array_layers: 1 },
            mip_level_count: mips,
            sample_count: 1,
            dimension: wgpu::TextureDimension::D2,
            format: HDR_FORMAT,
            usage: wgpu::TextureUsages::TEXTURE_BINDING
                | wgpu::TextureUsages::COPY_DST
                | wgpu::TextureUsages::RENDER_ATTACHMENT,
            view_formats: &[],
        });
        let mip_view = |level: u32| {
            tex.create_view(&wgpu::TextureViewDescriptor {
                label: Some("wgr_reflect_ssr_prev_mip"),
                base_mip_level: level,
                mip_level_count: Some(1),
                ..Default::default()
            })
        };
        self.levels = (1..mips)
            .map(|level| {
                let src = mip_view(level - 1);
                let bind = device.create_bind_group(&wgpu::BindGroupDescriptor {
                    label: Some("wgr_reflect_ssr_down_bind"),
                    layout: &self.down_layout,
                    entries: &[
                        wgpu::BindGroupEntry { binding: 0, resource: wgpu::BindingResource::TextureView(&src) },
                        wgpu::BindGroupEntry { binding: 1, resource: wgpu::BindingResource::Sampler(&self.down_sampler) },
                    ],
                });
                MipLevel { target: mip_view(level), bind }
            })
            .collect();
        self.mips = mips;
        self.view = Some(tex.create_view(&wgpu::TextureViewDescriptor::default()));
        self.tex = Some(tex);
        self.size = size;
        self.valid = false;
        self.copied = false;
        self.generation += 1;
    }

    /// Keep this frame's lit HDR image for the next frame's reflections. `src` must be the
    /// single-sample HDR scene (the target itself at 1x, the resolve under MSAA) at `size`.
    pub(crate) fn copy_from(&mut self, encoder: &mut wgpu::CommandEncoder, src: &wgpu::Texture) {
        let Some(dst) = self.tex.as_ref() else {
            return;
        };
        if (src.width(), src.height()) != self.size || src.sample_count() != 1 || src.format() != HDR_FORMAT {
            self.valid = false;
            return;
        }
        encoder.copy_texture_to_texture(
            src.as_image_copy(),
            dst.as_image_copy(),
            wgpu::Extent3d { width: self.size.0, height: self.size.1, depth_or_array_layers: 1 },
        );
        // Each level from the one above: the destination texel centre sits on the corner of
        // four source texels, so one bilinear tap is their box average.
        for level in &self.levels {
            let mut pass = encoder.begin_render_pass(&wgpu::RenderPassDescriptor {
                label: Some("wgr_reflect_ssr_down"),
                color_attachments: &[Some(wgpu::RenderPassColorAttachment {
                    view: &level.target,
                    depth_slice: None,
                    resolve_target: None,
                    ops: wgpu::Operations { load: wgpu::LoadOp::Clear(wgpu::Color::BLACK), store: wgpu::StoreOp::Store },
                })],
                depth_stencil_attachment: None,
                timestamp_writes: None,
                occlusion_query_set: None,
                multiview_mask: None,
            });
            pass.set_pipeline(&self.down_pipeline);
            pass.set_bind_group(0, &level.bind, &[]);
            pass.draw(0..3, 0..1);
        }
        self.valid = true;
        self.copied = true;
    }

    /// Write this frame's parameters. `reproj` is None while the camera history is invalid
    /// (first frame, resize, teleport) -- the march is then off for the frame.
    pub(crate) fn upload(&mut self, queue: &wgpu::Queue, reproj: Option<[f32; 16]>) {
        let level = crate::sky::env_prefilter::level();
        let (scale, budget) = ssr_level_params(level);
        // R.5: while the level has no march the previous-colour copy is not taken, so what
        // the target holds goes stale; it must not be read when the march comes back on.
        if budget == 0 {
            self.valid = false;
        }
        // R.6: the opaque surfaces read the trace pass' hits, so the march is only "on" where that
        // target exists at this level's resolution (ensure_trace runs in prepare, before this
        // frame's binds).
        let on = budget > 0
            && ssr_switch()
            && self.valid
            && reproj.is_some()
            && self.trace_tex.is_some()
            && self.trace_dims.2 == scale;
        self.on = on;
        self.reproj = reproj.unwrap_or([0.0; 16]);
        let params = SsrParams {
            reproj: reproj.unwrap_or([0.0; 16]),
            misc: [
                if on { 1.0 } else { 0.0 },
                self.size.0 as f32,
                self.size.1 as f32,
                SSR_MAX_DISTANCE,
            ],
            tune: [normal_map_share(), self.mips.saturating_sub(1) as f32, self.glass.len() as f32, 0.0],
            glass: {
                let mut glass = [[0.0; 4]; GLASS_BREAKS_MAX];
                glass[..self.glass.len()].copy_from_slice(&self.glass);
                glass
            },
            march: [0.0, budget as f32, scale as f32, 0.0],
            pane: glass_params(),
            tjs: [
                crate::sky::env_prefilter::tjs_mask() as f32,
                TJS_SPEC_AA_THRESHOLD,
                TJS_SPEC_AA_VARIANCE,
                0.0,
            ],
            vol: self.vol,
        };
        queue.write_buffer(&self.params, 0, bytemuck::bytes_of(&params));
    }

    /// Whether the screen-space march runs this frame (what `upload` decided).
    pub(crate) fn march_on(&self) -> bool {
        self.on
    }

    /// REFLECT-VOL: the voxel scene's placement for this frame, written over the lanes `upload`
    /// may already have written (the grid moves when the sun proxy re-renders, and the panes must
    /// look it up where the lighting pass put it).
    pub(crate) fn set_volume_lanes(&mut self, queue: &wgpu::Queue, vol: [[f32; 4]; 3]) {
        self.vol = vol;
        queue.write_buffer(&self.params, std::mem::offset_of!(SsrParams, vol) as u64, bytemuck::cast_slice(&vol));
    }
}

const HDR_FORMAT: wgpu::TextureFormat = wgpu::TextureFormat::Rgba16Float;
/// R.6 hit target: (uv, lobe scale + confidence) as two unorm16 pairs, 8 bytes a texel.
const TRACE_FORMAT: wgpu::TextureFormat = wgpu::TextureFormat::Rg32Uint;

/// R.6: the trace pass marches in VIEW space (the prepass normals' space); the reprojection
/// `upload` keeps takes camera-relative WORLD points. reproj * inverse(view) bridges them (the
/// view's translation is zero -- geometry is camera-relative). Inverted in f64 as the frame
/// UBO's inverse is.
fn view_reprojection(reproj: &[f32; 16], view: &[f32; 16]) -> [f32; 16] {
    let inv_view = glam::DMat4::from_cols_array(&view.map(f64::from)).inverse();
    let r = glam::DMat4::from_cols_array(&reproj.map(f64::from));
    (r * inv_view).as_mat4().to_cols_array()
}

const DOWN_WGSL: &str = r#"
@group(0) @binding(0) var src: texture_2d<f32>;
@group(0) @binding(1) var samp: sampler;

struct VsOut {
    @builtin(position) pos: vec4<f32>,
    @location(0) uv: vec2<f32>,
};

@vertex
fn vs_main(@builtin(vertex_index) i: u32) -> VsOut {
    let xy = vec2<f32>(f32((i << 1u) & 2u), f32(i & 2u));
    var o: VsOut;
    o.pos = vec4<f32>(xy * 2.0 - vec2<f32>(1.0), 0.0, 1.0);
    o.uv = vec2<f32>(xy.x, 1.0 - xy.y);
    return o;
}

@fragment
fn fs_down(in: VsOut) -> @location(0) vec4<f32> {
    return vec4<f32>(textureSampleLevel(src, samp, in.uv, 0.0).rgb, 1.0);
}
"#;

/// prev_proj * prev_view * translate(cur_cam - prev_cam): a point given relative to THIS
/// frame's camera, into the previous frame's clip space. Views are camera-relative with their
/// translation zeroed, so the camera's own travel is the translation.
pub(crate) fn reprojection(
    prev_view: &[f32; 16],
    prev_proj: &[f32; 16],
    cur_cam: [f32; 3],
    prev_cam: [f32; 3],
) -> [f32; 16] {
    let t = glam::Mat4::from_translation(glam::Vec3::new(
        cur_cam[0] - prev_cam[0],
        cur_cam[1] - prev_cam[1],
        cur_cam[2] - prev_cam[2],
    ));
    (glam::Mat4::from_cols_array(prev_proj) * glam::Mat4::from_cols_array(prev_view) * t).to_cols_array()
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn reprojection_moves_a_point_with_the_camera() {
        // Identity view/proj, camera moved +2 m in x: a point 1 m ahead of the CURRENT camera
        // was 3 m from the previous one along x.
        let id = glam::Mat4::IDENTITY.to_cols_array();
        let m = glam::Mat4::from_cols_array(&reprojection(&id, &id, [2.0, 0.0, 0.0], [0.0, 0.0, 0.0]));
        let p = m * glam::Vec4::new(1.0, 0.0, 0.0, 1.0);
        assert!((p.x - 3.0).abs() < 1e-6 && p.w == 1.0);
    }

    #[test]
    fn downsample_shader_validates_and_mips_are_capped() {
        let module = naga::front::wgsl::parse_str(DOWN_WGSL).expect("parse");
        naga::valid::Validator::new(naga::valid::ValidationFlags::all(), naga::valid::Capabilities::all())
            .validate(&module)
            .expect("validate");
        assert_eq!(mip_count(1600, 900), PREV_MIPS_MAX);
        assert_eq!(mip_count(1, 1), 1);
        assert_eq!(mip_count(8, 4), 4);
    }

    #[test]
    fn object_shader_declares_the_ssr_bindings_and_gate() {
        let src = include_str!("shader3d.wgsl");
        for b in [
            "@group(1) @binding(5) var ssr_prev_color: texture_2d<f32>;",
            "@group(1) @binding(6) var ssr_depth: texture_2d<f32>;",
            "@group(1) @binding(7) var ssr_samp: sampler;",
            "@group(1) @binding(8) var<uniform> ssr: SsrParams;",
        ] {
            assert!(src.contains(b), "missing {b}");
        }
        // Main scene camera only (GTAO's per-camera gate), and only with the switch on.
        assert!(src.contains("if (ssr.misc.x < 0.5 || frame.gtao.x < 0.5"));
        // R.6: opaque surfaces read the trace pass' hits; only panes march in the colour pass.
        assert!(src.contains("@group(1) @binding(11) var ssr_trace: texture_2d<u32>;"));
        assert!(src.contains("if (!pane_inside) {\n                let ssr_hit = reflect_ssr("));
        assert!(src.contains("if (dist >= ssr.pane.z) {"));
        assert!(src.contains("ssr_g = reflect_ssr_gather(in.clip.xy, frag_z, dv, rough, coat_rough);"));
    }

    #[test]
    fn levels_trace_every_pixel_and_differ_in_reach_only() {
        assert_eq!(ssr_level_params(0).1, 0);
        assert_eq!(ssr_level_params(1).1, 0);
        assert_eq!(ssr_level_params(2), (1, 96));
        assert_eq!(ssr_level_params(3), (1, 160));
        assert_eq!(ssr_level_params(4), (1, 256));
        // R.6f: every level steps as finely as Very high (Medium's 1.25/96 step printed stripes
        // at a person's edge); a smaller budget only reaches less far, and fades as it runs out.
        let march = include_str!("../shaders/ssr_march.wgsl");
        assert!(march.contains(&format!("const SSR_STRIDE_STEPS: f32 = {}.0;", ssr_level_params(4).1)));
        assert!(march.contains("let stride_u = max(bsize * inv_len, 1.25 / SSR_STRIDE_STEPS);"));
        assert!(march.contains("* (1.0 - smoothstep(0.7 * b_end, b_end, i_hit));"));
        // The trace marches on level 0 of the chain whatever its own resolution (R.5c).
        assert!(include_str!("reflect_ssr_trace.wgsl")
            .contains("let prm = SsrMarchIn(params.proj, params.reproj, params.misc, params.tune"));
    }

    #[test]
    fn view_reprojection_matches_the_world_one() {
        // A view that turns the camera 90 degrees about y: the same point, given in view space,
        // must land where the world-space reprojection puts it given in world space.
        let view = glam::Mat4::from_rotation_y(std::f32::consts::FRAC_PI_2);
        let reproj = glam::Mat4::from_cols_array(&reprojection(
            &glam::Mat4::IDENTITY.to_cols_array(),
            &glam::Mat4::IDENTITY.to_cols_array(),
            [1.0, 0.0, 0.0],
            [0.0, 0.0, 0.0],
        ));
        let rv = glam::Mat4::from_cols_array(&view_reprojection(&reproj.to_cols_array(), &view.to_cols_array()));
        let world = glam::Vec4::new(0.3, -0.2, 4.0, 1.0);
        let a = reproj * world;
        let b = rv * (view * world);
        assert!((a - b).length() < 1e-5, "{a:?} vs {b:?}");
    }

    #[test]
    fn prepass_mark_survives_rg16float_and_every_consumer_undoes_it() {
        // gbuffer.wgsl oct_mark / oct_unmark, through f16 storage (Rg16Float).
        // Round to f16's 11-bit significand (normal range: everything here is >= 2^-14).
        let f16 = |v: f32| {
            if v == 0.0 || v.abs() < 6.2e-5 {
                return (v / 6.0e-8).round() * 6.0e-8;
            }
            let step = 2.0_f32.powi(v.abs().log2().floor() as i32 - 10);
            (v / step).round() * step
        };
        for x in [-1.0_f32, -0.73, -0.2, -0.0004, 0.0, 0.0004, 0.31, 0.999, 1.0] {
            let sign = if x >= 0.0 { 1.0 } else { -1.0 };
            let marked = f16(sign * (1.25 + 0.75 * x.abs()));
            assert!(marked.abs() > 1.125, "{x} must read as marked");
            let back = marked.signum() * ((marked.abs() - 1.25) / 0.75).min(1.0);
            assert!((back - x).abs() < 0.0015, "{x} -> {back}");
            assert!(f16(x).abs() <= 1.0 + 1e-6, "an unmarked code stays in [-1, 1]");
        }
        for (name, src) in [
            ("gtao.wgsl", include_str!("gtao.wgsl")),
            ("gtao_blur.wgsl", include_str!("gtao_blur.wgsl")),
        ] {
            assert!(src.contains("if (abs(e.x) > 1.125) {"), "{name} must undo the reflection mark");
        }
        assert!(include_str!("reflect_ssr_trace.wgsl").contains("oct_marked(code)"));
        let s3 = include_str!("shader3d.wgsl");
        assert!(s3.contains("return prepass_normal_code(normalize(n_view), materials[in.instance]);"));
        // The prepass pipelines set no `linear` constant (build_prepass_pipeline), so the mark
        // must not depend on it.
        let f = &s3[s3.find("fn prepass_normal_code").unwrap()..];
        let body = &f[..f.find("\n}\n").unwrap()];
        assert!(!body.contains("linear"), "the prepass mark must not read the colour-pass `linear` constant");
    }

    #[test]
    fn hit_lobe_scale_round_trips_through_its_unorm_encoding() {
        // reflect_ssr_trace.wgsl packs log2(1 + px) / 16, shader3d.wgsl unpacks exp2(v * 16) - 1.
        for px in [0.0_f32, 0.5, 3.0, 40.0, 900.0, 20000.0, 65535.0] {
            let v = ((1.0 + px).log2() / 16.0).clamp(0.0, 1.0);
            let q = (v * 65535.0).round() / 65535.0;
            let back = (q * 16.0).exp2() - 1.0;
            assert!((back - px).abs() <= 0.002 * px.max(1.0), "{px} -> {back}");
        }
        assert!(include_str!("shader3d.wgsl").contains("let lobe = exp2(sw.x * 16.0) - 1.0;"));
        assert!(include_str!("reflect_ssr_trace.wgsl").contains("log2(1.0 + clamp(hit.z, 0.0, 65535.0)) / 16.0"));
    }
}
