// HW-RT phase 1 consumer: ray-traced sun shadows for near surfaces (rt_shadow.wgsl says what it
// computes). Switch: WGR_RT_SHADOW=1 (runtime tunable: env, SQF triRenderTune, dev panel "Ray
// Tracing" tab); default OFF until the owner has seen the A/B.
//
// It needs: RT active (crate::rt), the screen-space sun mask it tightens (SSS-BEND-001, default
// on; with WGR_SSS_BEND=0 there is no consumer of the mask and this pass does not run), and GTAO's
// linear-Z chain + the prepass normal of the same frame (it runs right after the SSS march).
//
// Fallback: with the switch off, with RT unavailable, or on GL33, nothing here is created or
// dispatched -- the mask, every shader and every pipeline are exactly today's.
//
// Knobs (runtime tunables): WGR_RT_SHADOW_FADE_Z (m, 45: fade-out view depth, capped by the mask's
// own max z), WGR_RT_SHADOW_LEN (m, 80: ray length), WGR_RT_SHADOW_CONE (deg, 0.53: the sun's
// angular DIAMETER; 0 = hard), WGR_RT_SHADOW_BIAS (m, 0.02) + WGR_RT_SHADOW_BIAS_Z (m per m of
// depth, 0.0015), WGR_RT_SHADOW_TERRAIN (1 = the terrain patch also shadows non-ground surfaces;
// default 0: the cascade already does, and the patch is a coarser surface than the drawn ground),
// WGR_RT_SHADOW_TERRAIN_TMIN (m, 0.75).

const FORMAT: wgpu::TextureFormat = wgpu::TextureFormat::Rgba8Unorm;

#[repr(C)]
#[derive(Clone, Copy, bytemuck::Pod, bytemuck::Zeroable)]
struct RtShadowParams {
    proj: [f32; 4],
    screen: [f32; 4],
    light: [f32; 4],
    tune: [f32; 4],
    tune2: [f32; 4],
    split: [u32; 4],
    auth: [f32; 4],
}

/// The authoritative receivers are compiled in: RT active and WGR_RT_SHADOW=1 in the environment at
/// launch (shader defines are fixed for the session; the panel tick alone gives the additive mode).
pub(crate) fn authoritative_compiled() -> bool {
    crate::rt::active() && std::env::var("WGR_RT_SHADOW").map_or(true, |v| v.trim() != "0") // default on since 2026-11-29 (owner)
}

/// The consumer's switch, read every frame (a runtime tunable).
/// WGR_RT_SHADOW_TOGGLE_S=<p>: a one-launch A/B -- the trace runs only in odd <p>-second windows of the
/// wall clock (the scene stays built), each flip logged with its unix time to match the screenshots.
fn toggle_on() -> bool {
    static P: std::sync::OnceLock<Option<f64>> = std::sync::OnceLock::new();
    let Some(p) = *P.get_or_init(|| {
        std::env::var("WGR_RT_SHADOW_TOGGLE_S").ok().and_then(|v| v.trim().parse::<f64>().ok()).filter(|v| v.is_finite() && *v > 0.0)
    }) else {
        return true;
    };
    let now = std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).map(|d| d.as_secs_f64()).unwrap_or(0.0);
    let on = ((now / p).floor() as i64) % 2 == 1;
    static LAST: std::sync::atomic::AtomicI8 = std::sync::atomic::AtomicI8::new(-1);
    if LAST.swap(on as i8, std::sync::atomic::Ordering::Relaxed) != on as i8 {
        eprintln!("[wgr] HW-RT shadow toggle: {} at unix_ms {}", if on { "ON" } else { "OFF" }, (now * 1000.0) as u64);
    }
    on
}

/// The terrain query's t_min: WGR_RT_SHADOW_TERRAIN_TMIN (0.75 m), optionally raised to the distance
/// along the ray at which it climbs WGR_RT_TERRAIN_ERR (m, default 0 = off) above its start.
/// Off by default: at a 13 deg sun a 0.6 m clearance (2.7 m along the ray) lit a whole street the
/// cascade -- and RT without it -- shadow (2026-11-29 retest); the village-shop facade edge it was
/// meant to remove is a real grazing-sun terrain shadow that the cascade draws too, lower and softer.
fn terrain_tmin(sun_sin_elev: f32) -> f32 {
    let base = crate::rt::knob("WGR_RT_SHADOW_TERRAIN_TMIN", 0.75).clamp(0.0, 50.0);
    let err = crate::rt::knob("WGR_RT_TERRAIN_ERR", 0.0).clamp(0.0, 10.0);
    if err <= 0.0 {
        return base;
    }
    base.max(err / sun_sin_elev.max(0.05)).min(12.0)
}

pub(crate) fn wanted() -> bool {
    crate::rt::active() && crate::rt::knob("WGR_RT_SHADOW", 1.0) >= 0.5
}

pub(crate) struct RtShadow {
    layout: wgpu::BindGroupLayout,
    pipeline: wgpu::ComputePipeline,
    params: wgpu::Buffer,
    scratch: Option<(wgpu::Texture, wgpu::TextureView, (u32, u32))>,
    out_view: Option<(wgpu::TextureView, u64)>,
    bind: Option<(wgpu::BindGroup, (u64, u64, u64, u64, u64, u64))>,
    frame: u32,
}

impl RtShadow {
    /// Only ever called with RT active (the shader needs the ray-query feature to even compile).
    pub(crate) fn new(device: &wgpu::Device, tex_layout: &wgpu::BindGroupLayout) -> Self {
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
        let layout = device.create_bind_group_layout(&wgpu::BindGroupLayoutDescriptor {
            label: Some("wgr_rt_shadow_layout"),
            entries: &[
                tex(0),
                tex(1),
                tex(2),
                wgpu::BindGroupLayoutEntry {
                    binding: 3,
                    visibility: cs,
                    ty: wgpu::BindingType::StorageTexture {
                        access: wgpu::StorageTextureAccess::WriteOnly,
                        format: FORMAT,
                        view_dimension: wgpu::TextureViewDimension::D2,
                    },
                    count: None,
                },
                wgpu::BindGroupLayoutEntry {
                    binding: 4,
                    visibility: cs,
                    ty: wgpu::BindingType::AccelerationStructure { vertex_return: false },
                    count: None,
                },
                wgpu::BindGroupLayoutEntry {
                    binding: 5,
                    visibility: cs,
                    ty: wgpu::BindingType::Buffer { ty: wgpu::BufferBindingType::Uniform, has_dynamic_offset: false, min_binding_size: None },
                    count: None,
                },
                storage(6),
                storage(7),
                storage(8),
                storage(9),
                storage(10),
            ],
        });
        let module = device.create_shader_module(wgpu::ShaderModuleDescriptor {
            label: Some("wgr_rt_shadow"),
            source: wgpu::ShaderSource::Wgsl(include_str!("rt_shadow.wgsl").into()),
        });
        let pl = device.create_pipeline_layout(&wgpu::PipelineLayoutDescriptor {
            label: Some("wgr_rt_shadow"),
            bind_group_layouts: &[Some(&layout), Some(tex_layout)],
            immediate_size: 0,
        });
        let pipeline = device.create_compute_pipeline(&wgpu::ComputePipelineDescriptor {
            label: Some("wgr_rt_shadow"),
            layout: Some(&pl),
            module: &module,
            entry_point: Some("cs_rt_shadow"),
            compilation_options: Default::default(),
            cache: crate::pipeline_cache::get(device),
        });
        let params = device.create_buffer(&wgpu::BufferDescriptor {
            label: Some("wgr_rt_shadow_params"),
            size: std::mem::size_of::<RtShadowParams>() as u64,
            usage: wgpu::BufferUsages::UNIFORM | wgpu::BufferUsages::COPY_DST,
            mapped_at_creation: false,
        });
        Self { layout, pipeline, params, scratch: None, out_view: None, bind: None, frame: 0 }
    }

    /// Tighten `mask` (the SSS mask, written this frame) with the ray-traced answer. `mask_gen` = the
    /// SSS generation (bumps when the mask texture is recreated), `tlas_gen` = the TLAS object's.
    #[allow(clippy::too_many_arguments)]
    pub(crate) fn dispatch(
        &mut self,
        device: &wgpu::Device,
        queue: &wgpu::Queue,
        encoder: &mut wgpu::CommandEncoder,
        mask: &wgpu::Texture,
        mask_gen: u64,
        depth_mips: &wgpu::TextureView,
        normal: &wgpu::TextureView,
        depth_gen: u64,
        tlas: &wgpu::Tlas,
        tlas_gen: u64,
        geoms: &wgpu::Buffer,
        geoms_gen: u64,
        pool_v: &wgpu::Buffer,
        pool_i: &wgpu::Buffer,
        pool_gen: u64,
        tex_bind: &wgpu::BindGroup,
        proj_xx: f32,
        proj_yy: f32,
        near: f32,
        view: &[f32; 16],
        to_sun: glam::Vec3,
        mask_max_z: f32,
    ) {
        let dims = (mask.width(), mask.height());
        if dims.0 == 0 || dims.1 == 0 {
            return;
        }
        if self.scratch.as_ref().map(|s| s.2) != Some(dims) {
            let t = device.create_texture(&wgpu::TextureDescriptor {
                label: Some("wgr_rt_shadow_prev"),
                size: wgpu::Extent3d { width: dims.0, height: dims.1, depth_or_array_layers: 1 },
                mip_level_count: 1,
                sample_count: 1,
                dimension: wgpu::TextureDimension::D2,
                format: FORMAT,
                usage: wgpu::TextureUsages::COPY_DST | wgpu::TextureUsages::TEXTURE_BINDING,
                view_formats: &[],
            });
            let v = t.create_view(&Default::default());
            self.scratch = Some((t, v, dims));
            self.bind = None;
        }
        if self.out_view.as_ref().map(|o| o.1) != Some(mask_gen) {
            self.out_view = Some((mask.create_view(&Default::default()), mask_gen));
            self.bind = None;
        }
        let (scratch_tex, scratch_view, _) = self.scratch.as_ref().unwrap();
        // The screen-space answer, as read-only input (rgba8unorm is not a read-write storage format).
        encoder.copy_texture_to_texture(
            mask.as_image_copy(),
            scratch_tex.as_image_copy(),
            wgpu::Extent3d { width: dims.0, height: dims.1, depth_or_array_layers: 1 },
        );
        let key = (mask_gen, depth_gen, tlas_gen, dims.0 as u64 | (dims.1 as u64) << 32, geoms_gen, pool_gen);
        // A storage binding may not exceed the device limit (2 GiB on the 3070) and the pool can
        // be larger: two windows per buffer, the second from `lim` (offset-aligned) on.
        let align = u64::from(device.limits().min_storage_buffer_offset_alignment.max(4));
        let lim = (u64::from(device.limits().max_storage_buffer_binding_size) / align) * align;
        fn window_at(b: &wgpu::Buffer, w: u32, lim: u64) -> wgpu::BindingResource<'_> {
            let size = b.size();
            let (off, len) = if w == 0 { (0, size.min(lim)) } else if size > lim { (lim, (size - lim).min(lim)) } else { (0, size.min(256)) };
            wgpu::BindingResource::Buffer(wgpu::BufferBinding { buffer: b, offset: off, size: std::num::NonZeroU64::new(len) })
        }
        let window = |b, w| window_at(b, w, lim);
        let split = |b: &wgpu::Buffer| if b.size() > lim { (lim / 4) as u32 } else { u32::MAX };
        // z = tan(half the terrain rays' cone) as bits: a terrain edge is a ridge tens of metres away, and the
        // drawn ground has no detail finer than its grid, so its shadow gets a wider cone than the sun's
        // 0.53 deg disc (WGR_RT_TERRAIN_CONE, deg, default 1.5) -- the soft edge the cascade's mask has.
        let ter_cone = crate::rt::knob("WGR_RT_TERRAIN_CONE", 1.5).clamp(0.0, 10.0);
        let split_words = [split(pool_v), split(pool_i), (ter_cone.to_radians() * 0.5).tan().to_bits(), 0];
        if self.bind.as_ref().map(|(_, k)| *k) != Some(key) {
            let out = &self.out_view.as_ref().unwrap().0;
            let bind = device.create_bind_group(&wgpu::BindGroupDescriptor {
                label: Some("wgr_rt_shadow_bind"),
                layout: &self.layout,
                entries: &[
                    wgpu::BindGroupEntry { binding: 0, resource: wgpu::BindingResource::TextureView(depth_mips) },
                    wgpu::BindGroupEntry { binding: 1, resource: wgpu::BindingResource::TextureView(normal) },
                    wgpu::BindGroupEntry { binding: 2, resource: wgpu::BindingResource::TextureView(scratch_view) },
                    wgpu::BindGroupEntry { binding: 3, resource: wgpu::BindingResource::TextureView(out) },
                    wgpu::BindGroupEntry { binding: 4, resource: tlas.as_binding() },
                    wgpu::BindGroupEntry { binding: 5, resource: self.params.as_entire_binding() },
                    wgpu::BindGroupEntry { binding: 6, resource: geoms.as_entire_binding() },
                    wgpu::BindGroupEntry { binding: 7, resource: window(pool_v, 0) },
                    wgpu::BindGroupEntry { binding: 8, resource: window(pool_i, 0) },
                    wgpu::BindGroupEntry { binding: 9, resource: window(pool_v, 1) },
                    wgpu::BindGroupEntry { binding: 10, resource: window(pool_i, 1) },
                ],
            });
            self.bind = Some((bind, key));
        }
        self.frame = self.frame.wrapping_add(1);
        let knob = crate::rt::knob;
        // WGR_RT_SHADOW_DEBUG_ROT (deg, 0 = off): turn the RAY's sun about world up by this much. A
        // diagnostic only: the traced shadows then fall where the cascade casts none, so the
        // picture shows whether the TLAS lines up with the drawn world.
        let rot = knob("WGR_RT_SHADOW_DEBUG_ROT", 0.0);
        let to_sun = if rot != 0.0 { glam::Quat::from_rotation_y(rot.to_radians()) * to_sun } else { to_sun };
        let l = (glam::Mat4::from_cols_array(view) * to_sun.extend(0.0)).truncate().normalize_or_zero();
        let cone_deg = knob("WGR_RT_SHADOW_CONE", 0.53).clamp(0.0, 10.0);
        let params = RtShadowParams {
            proj: [proj_xx, proj_yy, near, mask_max_z.max(1.0)],
            screen: [dims.0 as f32, dims.1 as f32, 1.0 / dims.0 as f32, 1.0 / dims.1 as f32],
            light: [l.x, l.y, l.z, to_sun.y],
            tune: [
                if authoritative_compiled() {
                    knob("WGR_RT_SHADOW_NEAR", 40.0).clamp(2.0, mask_max_z.max(2.0))
                } else {
                    knob("WGR_RT_SHADOW_FADE_Z", 45.0).clamp(2.0, mask_max_z.max(2.0))
                },
                knob("WGR_RT_SHADOW_LEN", 80.0).clamp(1.0, 2000.0),
                (cone_deg.to_radians() * 0.5).tan(),
                (self.frame % 64) as f32,
            ],
            tune2: [
                knob("WGR_RT_SHADOW_BIAS", 0.02).clamp(0.0, 1.0),
                knob("WGR_RT_SHADOW_BIAS_Z", 0.0015).clamp(0.0, 0.1),
                // A terrain hit nearer than the patch's height error over the sun's slope is the patch's own
                // misfit, not a hill: at a 13 deg sun 0.6 m of error reaches 2.7 m along the ray.
                terrain_tmin(to_sun.y),
                // Authoritative: the cascade no longer carries the hills' shadow onto near objects, so the
                // terrain patch must (default on there, off in the additive mode).
                if knob("WGR_RT_SHADOW_TERRAIN", if authoritative_compiled() { 1.0 } else { 0.0 }) >= 0.5 { 1.0 } else { 0.0 },
            ],
            split: split_words,
            // x = authority range (m, 0 = additive only), y = alpha-test range (m), z = max transparent
            // candidates before a ray counts as blocked, w = 1: characters cast traced shadows (else the cascade's).
            auth: [
                if authoritative_compiled() { knob("WGR_RT_SHADOW_NEAR", 40.0).clamp(2.0, mask_max_z.max(2.0)) } else { 0.0 },
                knob("WGR_RT_ALPHA_DIST", 40.0).clamp(0.0, 500.0),
                knob("WGR_RT_ALPHA_STEPS", 8.0).clamp(1.0, 64.0),
                // w = 1: characters cast traced shadows (WGR_RT_CHAR_SHADOW=1); default 0 = their shadow stays
                // the cascade's (they only hand their pixels back to it, rt_shadow.wgsl).
                if knob("WGR_RT_CHAR_SHADOW", 0.0) >= 0.5 { 1.0 } else { 0.0 },
            ],
        };
        queue.write_buffer(&self.params, 0, bytemuck::bytes_of(&params));
        let mut pass = encoder.begin_compute_pass(&wgpu::ComputePassDescriptor { label: Some("wgr_rt_shadow"), timestamp_writes: None });
        pass.set_pipeline(&self.pipeline);
        pass.set_bind_group(0, &self.bind.as_ref().unwrap().0, &[]);
        pass.set_bind_group(1, tex_bind, &[]);
        pass.dispatch_workgroups(dims.0.div_ceil(8), dims.1.div_ceil(8), 1);
    }
}

impl super::Gfx3d {
    /// After the SSS march (same encoder, same chain): build the RT scene if anything wants it, then
    /// tighten the mask with the ray-traced answer when WGR_RT_SHADOW=1. With RT inactive this is two
    /// atomic loads and a return.
    #[allow(clippy::too_many_arguments)]
    pub(crate) fn rt_after_sss(
        &mut self,
        device: &wgpu::Device,
        queue: &wgpu::Queue,
        encoder: &mut wgpu::CommandEncoder,
        camera: usize,
        depth_mips: &wgpu::TextureView,
        normal: &wgpu::TextureView,
        proj_xx: f32,
        proj_yy: f32,
        near: f32,
        view: &[f32; 16],
        textures: &mut crate::textures::SharedTextures,
    ) {
        if !crate::rt::active() {
            return;
        }
        let shadow = wanted();
        let gi = super::rt_gi::wanted();
        let scene_only = crate::rt::knob("WGR_RT_SCENE", 0.0) >= 0.5;
        self.rt.wanted = shadow || gi || scene_only;
        if !self.rt.wanted {
            self.rt.clear();
            return;
        }
        let consumer = match (shadow, gi) {
            (true, true) => "sun shadow (WGR_RT_SHADOW=1) + diffuse GI (WGR_RT_GI=1)",
            (true, false) => "sun shadow (WGR_RT_SHADOW=1)",
            (false, true) => "diffuse GI (WGR_RT_GI=1)",
            _ => "none (WGR_RT_SCENE=1, scene only)",
        };
        if !self.rt_update(device, queue, encoder, camera, consumer) {
            return;
        }
        self.rt.timestamp(encoder, 2);
        if shadow && toggle_on() {
            let (tex_layout, tex_bind, _) = textures.rt_compute_bind(device);
            if let (Some(mask), Some(tlas), Some(geoms)) = (self.sss_bend.mask_texture(), self.rt.tlas(), self.rt.geom_buffer()) {
                let s = self.rt_shadow.get_or_insert_with(|| RtShadow::new(device, tex_layout));
                s.dispatch(
                    device,
                    queue,
                    encoder,
                    mask,
                    self.sss_bend.generation,
                    depth_mips,
                    normal,
                    self.depth_gen,
                    tlas,
                    self.rt.tlas_generation,
                    geoms,
                    self.rt.geom_generation,
                    self.pool.vbuf(),
                    self.pool.ibuf(),
                    self.pool.generation(),
                    tex_bind,
                    proj_xx,
                    proj_yy,
                    near,
                    view,
                    self.sun_dir,
                    super::sss_bend::max_z_whole() as f32,
                );
            }
        }
        self.rt.timestamp(encoder, 3);
        self.rt.resolve_timers(encoder);
    }
}

#[cfg(test)]
mod tests {
    // The WGSL parses and validates with ray queries (naga), and the RT-free shaders never mention
    // them: RT must not leak into any module that RT-less adapters compile.
    #[test]
    fn rt_shadow_wgsl_validates() {
        let src = include_str!("rt_shadow.wgsl");
        let module = naga::front::wgsl::parse_str(src).expect("rt_shadow.wgsl parses");
        let mut v = naga::valid::Validator::new(naga::valid::ValidationFlags::all(), naga::valid::Capabilities::all());
        v.validate(&module).expect("rt_shadow.wgsl validates");
    }

    // Default: the old fixed 0.75 m at every sun height (the grazing-sun clearance is opt-in).
    #[test]
    fn terrain_tmin_defaults_to_the_fixed_start() {
        assert_eq!(super::terrain_tmin(13f32.to_radians().sin()), 0.75);
        assert_eq!(super::terrain_tmin(1.0), 0.75);
        assert_eq!(super::terrain_tmin(0.0), 0.75);
    }

    #[test]
    fn sss_mask_shader_has_no_ray_query() {
        assert!(!include_str!("sss_bend.wgsl").contains("ray_query"));
    }

    /// A device WITH ray queries, built the way lib.rs asks for one; None on an adapter without them.
    pub(crate) fn rt_device() -> Option<(wgpu::Device, wgpu::Queue)> {
        let instance = wgpu::Instance::new(wgpu::InstanceDescriptor::new_without_display_handle_from_env());
        let adapter = pollster::block_on(instance.request_adapter(&wgpu::RequestAdapterOptions {
            power_preference: wgpu::PowerPreference::HighPerformance,
            compatible_surface: None,
            force_fallback_adapter: false,
            apply_limit_buckets: false,
        }))
        .ok()?;
        let (features, _) = crate::rt::device_request(&adapter);
        if features.is_empty() {
            return None;
        }
        let limits = crate::rt::limits(wgpu::Limits::default(), &adapter, features);
        pollster::block_on(adapter.request_device(&wgpu::DeviceDescriptor {
            required_features: features
                | (adapter.features()
                    & (wgpu::Features::TEXTURE_BINDING_ARRAY
                        | wgpu::Features::SAMPLED_TEXTURE_AND_STORAGE_BUFFER_ARRAY_NON_UNIFORM_INDEXING)),
            required_limits: wgpu::Limits {
                max_binding_array_elements_per_shader_stage: 64,
                max_binding_array_sampler_elements_per_shader_stage: 8,
                ..limits
            },
            experimental_features: crate::rt::experimental_token(features),
            ..Default::default()
        }))
        .ok()
    }

    // On a real device WITH ray queries: a quad between a wall and the sun shadows the wall behind
    // it (both channels, falsifiable: a pixel whose ray misses the quad stays lit), a pixel past the
    // fade keeps the screen-space mask EXACTLY, and the receiver depth is stored in .b.
    // Skips on an adapter without RT -- the RT-less path creates none of this.
    #[test]
    fn rt_shadow_on_a_real_device() {
        let Some((device, queue)) = rt_device() else {
            eprintln!("rt_shadow_on_a_real_device: adapter has no ray query, skipped");
            return;
        };
        crate::tunables::set("WGR_RT_SHADOW_CONE", 0.0);
        let scope = device.push_error_scope(wgpu::ErrorFilter::Validation);
        let (w, h) = (64u32, 64u32);
        let tex = |label, format, bpp: u32, data: &[u8], usage: wgpu::TextureUsages| {
            let t = device.create_texture(&wgpu::TextureDescriptor {
                label: Some(label),
                size: wgpu::Extent3d { width: w, height: h, depth_or_array_layers: 1 },
                mip_level_count: 1,
                sample_count: 1,
                dimension: wgpu::TextureDimension::D2,
                format,
                usage: usage | wgpu::TextureUsages::COPY_DST,
                view_formats: &[],
            });
            queue.write_texture(
                t.as_image_copy(),
                data,
                wgpu::TexelCopyBufferLayout { offset: 0, bytes_per_row: Some(w * bpp), rows_per_image: Some(h) },
                wgpu::Extent3d { width: w, height: h, depth_or_array_layers: 1 },
            );
            t
        };
        // Wall at view z = 5; the last column is far (100 m), past the fade.
        let mut depth = vec![5.0f32; (w * h) as usize];
        for y in 0..h {
            depth[(y * w + w - 1) as usize] = 100.0;
        }
        let tb = wgpu::TextureUsages::TEXTURE_BINDING;
        let depth_v = tex("depth", wgpu::TextureFormat::R32Float, 4, bytemuck::cast_slice(&depth), tb).create_view(&Default::default());
        let normal = vec![0x3C00u16; (w * h * 2) as usize]; // oct (1, 1) = view normal (0, 0, -1)
        let normal_v = tex("normal", wgpu::TextureFormat::Rg16Float, 4, bytemuck::cast_slice(&normal), tb).create_view(&Default::default());
        let prev = vec![[255u8, 255, 128, 255]; (w * h) as usize];
        let mask = tex(
            "mask",
            wgpu::TextureFormat::Rgba8Unorm,
            4,
            bytemuck::cast_slice(&prev),
            tb | wgpu::TextureUsages::STORAGE_BINDING | wgpu::TextureUsages::COPY_SRC,
        );
        // Three quads at view z = 3, y in [0.2, 0.6], in ONE vertex buffer laid out like the geometry
        // pool (WgrMeshVertex, 17 words, uv at word 6): A opaque at x [0.5, 1.0]; B cutout at x
        // [-2.0, -1.5] whose texture is fully transparent (the ray must pass); C cutout at x
        // [3.0, 3.5] whose texture is opaque (the ray must stop). Each geometry is one BLAS geometry.
        use wgpu::util::DeviceExt;
        let quad = |x0: f32, x1: f32| [[x0, 0.2f32], [x1, 0.2], [x0, 0.6], [x1, 0.6]];
        let mut words: Vec<f32> = Vec::new();
        for q in [quad(0.5, 1.0), quad(-2.0, -1.5), quad(3.0, 3.5)] {
            for p in q {
                let mut v = [0.0f32; 17];
                v[0] = p[0];
                v[1] = p[1];
                v[2] = 3.0;
                v[6] = 0.5;
                v[7] = 0.5;
                words.extend_from_slice(&v);
            }
        }
        let idx: [u32; 18] = [0, 1, 2, 2, 1, 3, 4, 5, 6, 6, 5, 7, 8, 9, 10, 10, 9, 11];
        let vb = device.create_buffer_init(&wgpu::util::BufferInitDescriptor {
            label: None,
            contents: bytemuck::cast_slice(&words),
            usage: wgpu::BufferUsages::BLAS_INPUT | wgpu::BufferUsages::STORAGE,
        });
        let ib = device.create_buffer_init(&wgpu::util::BufferInitDescriptor {
            label: None,
            contents: bytemuck::cast_slice(&idx),
            usage: wgpu::BufferUsages::BLAS_INPUT | wgpu::BufferUsages::STORAGE,
        });
        let size = |opaque: bool| wgpu::BlasTriangleGeometrySizeDescriptor {
            vertex_format: wgpu::VertexFormat::Float32x3,
            vertex_count: 12,
            index_format: Some(wgpu::IndexFormat::Uint32),
            index_count: Some(6),
            flags: if opaque { wgpu::AccelerationStructureGeometryFlags::OPAQUE } else { wgpu::AccelerationStructureGeometryFlags::empty() },
        };
        let sizes = [size(true), size(false), size(false)];
        let blas = device.create_blas(
            &wgpu::CreateBlasDescriptor { label: None, flags: wgpu::AccelerationStructureFlags::PREFER_FAST_TRACE, update_mode: wgpu::AccelerationStructureUpdateMode::Build },
            wgpu::BlasGeometrySizeDescriptors::Triangles { descriptors: sizes.to_vec() },
        );
        let mut tlas = device.create_tlas(&wgpu::CreateTlasDescriptor {
            label: None,
            max_instances: 4,
            flags: wgpu::AccelerationStructureFlags::PREFER_FAST_BUILD,
            update_mode: wgpu::AccelerationStructureUpdateMode::Build,
        });
        tlas[0] = Some(wgpu::TlasInstance::new(&blas, [1.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0], 0, crate::rt::MASK_OBJECTS));
        // The material table, as rt_scene.rs writes it: texture slot 0 = transparent, 1 = opaque.
        let cut = super::super::rt_scene::RT_GEOM_CUTOUT;
        let half = 0.5f32.to_bits();
        let geoms: [[u32; 4]; 3] = [[0, 0, 0, 0], [6, 0, cut, half], [12, 0, 1 | cut, half]];
        let geom_buf = device.create_buffer_init(&wgpu::util::BufferInitDescriptor { label: None, contents: bytemuck::cast_slice(&geoms), usage: wgpu::BufferUsages::STORAGE });
        let mut enc = device.create_command_encoder(&Default::default());
        let entry = wgpu::BlasBuildEntry {
            blas: &blas,
            geometry: wgpu::BlasGeometries::TriangleGeometries(
                (0..3u32)
                    .map(|g| wgpu::BlasTriangleGeometry {
                        size: &sizes[g as usize],
                        vertex_buffer: &vb,
                        first_vertex: 0,
                        vertex_stride: 68,
                        index_buffer: Some(&ib),
                        first_index: Some(g * 6),
                        transform_buffer: None,
                        transform_buffer_offset: None,
                    })
                    .collect(),
            ),
        };
        enc.build_acceleration_structures(std::iter::once(&entry), std::iter::once(&tlas));
        // Two 1x1 textures (alpha 0, alpha 255) and 8 samplers, compute-visible, as SharedTextures::rt_compute_bind.
        let texel = |a: u8| {
            let t = device.create_texture_with_data(
                &queue,
                &wgpu::TextureDescriptor {
                    label: None,
                    size: wgpu::Extent3d { width: 1, height: 1, depth_or_array_layers: 1 },
                    mip_level_count: 1,
                    sample_count: 1,
                    dimension: wgpu::TextureDimension::D2,
                    format: wgpu::TextureFormat::Rgba8Unorm,
                    usage: wgpu::TextureUsages::TEXTURE_BINDING,
                    view_formats: &[],
                },
                wgpu::util::TextureDataOrder::LayerMajor,
                &[255, 255, 255, a],
            );
            t.create_view(&Default::default())
        };
        let views = [texel(0), texel(255)];
        let sampler = device.create_sampler(&Default::default());
        let tex_layout = device.create_bind_group_layout(&wgpu::BindGroupLayoutDescriptor {
            label: None,
            entries: &[
                wgpu::BindGroupLayoutEntry {
                    binding: 0,
                    visibility: wgpu::ShaderStages::COMPUTE,
                    ty: wgpu::BindingType::Texture {
                        sample_type: wgpu::TextureSampleType::Float { filterable: true },
                        view_dimension: wgpu::TextureViewDimension::D2,
                        multisampled: false,
                    },
                    count: Some(std::num::NonZeroU32::new(2).unwrap()),
                },
                wgpu::BindGroupLayoutEntry {
                    binding: 1,
                    visibility: wgpu::ShaderStages::COMPUTE,
                    ty: wgpu::BindingType::Sampler(wgpu::SamplerBindingType::Filtering),
                    count: Some(std::num::NonZeroU32::new(8).unwrap()),
                },
            ],
        });
        let view_refs: Vec<&wgpu::TextureView> = views.iter().collect();
        let sampler_refs: Vec<&wgpu::Sampler> = (0..8).map(|_| &sampler).collect();
        let tex_bind = device.create_bind_group(&wgpu::BindGroupDescriptor {
            label: None,
            layout: &tex_layout,
            entries: &[
                wgpu::BindGroupEntry { binding: 0, resource: wgpu::BindingResource::TextureViewArray(&view_refs) },
                wgpu::BindGroupEntry { binding: 1, resource: wgpu::BindingResource::SamplerArray(&sampler_refs) },
            ],
        });
        let mut s = super::RtShadow::new(&device, &tex_layout);
        // Sun up and toward the camera, view = identity.
        let to_sun = glam::Vec3::new(0.3, 0.2, -0.9).normalize();
        let ident = glam::Mat4::IDENTITY.to_cols_array();
        s.dispatch(
            &device, &queue, &mut enc, &mask, 1, &depth_v, &normal_v, 1, &tlas, 1, &geom_buf, 1, &vb, &ib, 1, &tex_bind, 1.0, 1.0, 0.1,
            &ident, to_sun, 60.0,
        );
        let staging = device.create_buffer(&wgpu::BufferDescriptor {
            label: None,
            size: (w * 4 * h) as u64,
            usage: wgpu::BufferUsages::COPY_DST | wgpu::BufferUsages::MAP_READ,
            mapped_at_creation: false,
        });
        enc.copy_texture_to_buffer(
            mask.as_image_copy(),
            wgpu::TexelCopyBufferInfo { buffer: &staging, layout: wgpu::TexelCopyBufferLayout { offset: 0, bytes_per_row: Some(w * 4), rows_per_image: Some(h) } },
            wgpu::Extent3d { width: w, height: h, depth_or_array_layers: 1 },
        );
        queue.submit(Some(enc.finish()));
        let slice = staging.slice(..);
        let (tx, rx) = std::sync::mpsc::channel();
        slice.map_async(wgpu::MapMode::Read, move |r| {
            let _ = tx.send(r);
        });
        device.poll(wgpu::PollType::wait_indefinitely()).unwrap();
        rx.recv().unwrap().unwrap();
        let data = slice.get_mapped_range().expect("mapped").to_vec();
        let at = |x: u32, y: u32| -> [u8; 4] {
            let i = ((y * w + x) * 4) as usize;
            [data[i], data[i + 1], data[i + 2], data[i + 3]]
        };
        crate::tunables::set("WGR_RT_SHADOW_CONE", f32::NAN);
        // Centre: view (0.08, -0.08, 5) -> the ray meets z = 3 at (0.75, 0.36): inside the quad.
        assert_eq!(&at(32, 32)[..2], &[0, 0], "centre should be shadowed {:?}", at(32, 32));
        assert_eq!(at(32, 32)[2], (255.0 * (5.0f32 / 60.0).sqrt()).round() as u8);
        // Cutout B, transparent texture: the any-hit test lets the ray through (would be 0 without it).
        assert_eq!(&at(16, 32)[..2], &[255, 255], "transparent cutout should not shadow {:?}", at(16, 32));
        // Cutout C, opaque texture: the candidate is confirmed.
        assert_eq!(&at(48, 32)[..2], &[0, 0], "opaque cutout should shadow {:?}", at(48, 32));
        // Left edge: the ray passes far left of the quad.
        assert_eq!(&at(1, 32)[..2], &[255, 255], "left edge should be lit {:?}", at(1, 32));
        // Past the fade: the screen-space mask untouched, byte for byte.
        assert_eq!(at(w - 1, 32), [255, 255, 128, 255]);
        assert!(pollster::block_on(scope.pop()).is_none());
        eprintln!("rt_shadow_on_a_real_device: RAN on {}", device.adapter_info().name);
    }
}
