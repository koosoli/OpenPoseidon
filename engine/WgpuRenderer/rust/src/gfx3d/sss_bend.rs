// SSS-BEND-001 — screen-space sun shadows for ground vegetation (WGR_SSS_BEND, default ON since 2026-11-08; =0 off).
// The shader (sss_bend.wgsl) says what it is and how far it follows Bend Studio's algorithm.
//
// Wiring: after GTAO's depth chain is built, one compute pass writes a full-resolution sun
// visibility mask; the camera group binds it (binding 26, `SSS_BEND` shader define) and the grass
// (all three lighting paths) and the terrain multiply it into their direct sun alongside the
// cascade shadow. Selection "per object" is by WHO READS IT: only ground vegetation and the
// ground do, which is what the reference artist's G-buffer strength channel achieves; walls,
// vehicles and trees ignore the mask. While it is on, near grass stops drawing into the cascade
// shadow map (the point of the method): `casts_into_shadow_map`.
//
// SSS-ALL (WGR_SSS_ALL=1 on; default OFF = ground-only, exactly as before): the same march also
// writes a second channel for EVERY other surface -- walls, window sills, vehicles, soldiers,
// weapons, props, trees and Grove leaves read it in shading.wgsl shade(), max()ed with the
// cascade shadow. Channel r (grass, terrain) is unchanged by it; see sss_bend.wgsl's header for
// what it takes from Godot's screen-space contact shadows. Knobs: WGR_SSS_ALL_THICKNESS (m, 0.25),
// WGR_SSS_ALL_SLOPE (slope-bias pixels, 1.5), WGR_SSS_ALL_MAX_Z (m, 30: faded out from half of it), WGR_SSS_ALL_LEAF (percent strength on vegetation: leaf cards, clutter, bushes, trunks; 35).
//
// `WGR_SSS_BEND_TOGGLE_S=<p>` flips it on the wall clock (odd <p>-second windows on) for a
// one-launch A/B; both the mask and the grass shadow casting follow the same clock.

/// The mask is one more sampled texture in the fragment stage (the 18th with SSGI on).
static TEXTURE_LIMIT_OK: std::sync::atomic::AtomicBool = std::sync::atomic::AtomicBool::new(false);

pub fn set_device_limit(max_sampled_textures_per_stage: u32) {
    let need = 17 + u32::from(super::ssgi::enabled_by_env());
    let ok = max_sampled_textures_per_stage >= need;
    TEXTURE_LIMIT_OK.store(ok, std::sync::atomic::Ordering::Relaxed);
    if wanted() {
        eprintln!("[wgr] SSS-BEND-001 screen-space sun shadows: {} reach={} m thickness={} m steps={}",
            if ok { "on" } else { "off: the device grants too few sampled textures per stage" },
            reach(), thickness(), steps());
    }
}

fn wanted() -> bool {
    static ON: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    *ON.get_or_init(|| std::env::var("WGR_SSS_BEND").as_deref() != Ok("0"))
}

pub fn enabled_by_env() -> bool {
    wanted() && TEXTURE_LIMIT_OK.load(std::sync::atomic::Ordering::Relaxed)
}

fn env_f32(name: &str, default: f32) -> f32 {
    std::env::var(name).ok().and_then(|v| v.trim().parse::<f32>().ok()).filter(|v| v.is_finite()).unwrap_or(default)
}
fn reach() -> f32 { env_f32("WGR_SSS_BEND_REACH", 0.6).clamp(0.05, 8.0) }
fn thickness() -> f32 { env_f32("WGR_SSS_BEND_THICKNESS", 0.12).clamp(0.01, 4.0) }
fn steps() -> u32 { env_f32("WGR_SSS_BEND_STEPS", 24.0).clamp(4.0, 128.0) as u32 }
fn max_z() -> f32 { env_f32("WGR_SSS_BEND_MAX_Z", 60.0).clamp(5.0, 500.0) }

/// The mask's max view z in whole metres (the shaders decode the stored receiver depth with it).
pub fn max_z_whole() -> u32 { max_z().round() as u32 }

/// SSS-ALL: every surface reads the mask, not only the ground. DEFAULT ON (owner 2026-11-26: no measurable
/// cost); WGR_SSS_ALL=0 = ground-only. Open: darker mid-distance trees / Reforger clutter in on-runs stayed with
/// the term faded out past 2 m (WGR_SSS_ALL_MAX_Z=2), so it is not the term itself (2026-11-26 sss-all sheets).
pub fn all_enabled() -> bool {
    static ON: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    enabled_by_env() && *ON.get_or_init(|| std::env::var("WGR_SSS_ALL").map_or(true, |v| v.trim() != "0"))
}
fn all_thickness() -> f32 { env_f32("WGR_SSS_ALL_THICKNESS", 0.25).clamp(0.01, 4.0) }
fn all_max_z() -> f32 { env_f32("WGR_SSS_ALL_MAX_Z", 30.0).clamp(2.0, 500.0) }
fn all_slope() -> f32 { env_f32("WGR_SSS_ALL_SLOPE", 1.5).clamp(0.0, 16.0) }
/// Strength on vegetation, percent (the cascade already shadows leaf on leaf; thin plants over-darken).
pub fn all_leaf_pct() -> u32 { env_f32("WGR_SSS_ALL_LEAF", 35.0).clamp(0.0, 100.0) as u32 }

/// On this frame: enabled, and in an ON window of the optional wall-clock toggle.
pub fn active_now() -> bool {
    if !enabled_by_env() {
        return false;
    }
    static TOGGLE: std::sync::OnceLock<Option<f64>> = std::sync::OnceLock::new();
    let toggle = *TOGGLE.get_or_init(|| {
        std::env::var("WGR_SSS_BEND_TOGGLE_S").ok().and_then(|v| v.trim().parse::<f64>().ok()).filter(|v| v.is_finite() && *v > 0.0)
    });
    let Some(p) = toggle else { return true };
    let now = std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).map(|d| d.as_secs_f64()).unwrap_or(0.0);
    let on = ((now / p).floor() as i64) % 2 == 1;
    static LAST: std::sync::atomic::AtomicI8 = std::sync::atomic::AtomicI8::new(-1);
    if LAST.swap(on as i8, std::sync::atomic::Ordering::Relaxed) != on as i8 {
        eprintln!("[wgr] SSS-BEND-001 toggle: {} at unix_ms {}", if on { "ON" } else { "OFF" }, (now * 1000.0) as u64);
    }
    on
}

/// Whether near grass draws into the cascade shadow map: not while the screen-space shadow
/// stands in for it, unless `WGR_SSS_BEND_KEEP_CASTING=1`.
pub fn grass_casts_into_shadow_map() -> bool {
    static KEEP: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    *KEEP.get_or_init(|| std::env::var("WGR_SSS_BEND_KEEP_CASTING").as_deref() == Ok("1")) || !active_now()
}

const FORMAT: wgpu::TextureFormat = wgpu::TextureFormat::Rgba8Unorm;

#[repr(C)]
#[derive(Clone, Copy, bytemuck::Pod, bytemuck::Zeroable)]
struct SssParams {
    proj: [f32; 4],
    screen: [f32; 4],
    light: [f32; 4],
    tune: [f32; 4],
    all: [f32; 4],
}

pub struct SssBend {
    pub enabled: bool,
    layout: wgpu::BindGroupLayout,
    pipeline: wgpu::ComputePipeline,
    params: wgpu::Buffer,
    target: Option<(wgpu::Texture, wgpu::TextureView, (u32, u32))>,
    dummy_view: wgpu::TextureView,
    /// Bumped whenever the texture the camera group binds changes.
    pub generation: u64,
    bind: Option<(wgpu::BindGroup, (u64, u64))>,
    /// Tests only: run the march (both channels) without the device-limit gate and the env.
    pub(crate) force_on: bool,
}

impl SssBend {
    pub fn new(device: &wgpu::Device) -> Self {
        let enabled = enabled_by_env();
        let cs = wgpu::ShaderStages::COMPUTE;
        let layout = device.create_bind_group_layout(&wgpu::BindGroupLayoutDescriptor {
            label: Some("wgr_sss_bend_layout"),
            entries: &[
                wgpu::BindGroupLayoutEntry {
                    binding: 0,
                    visibility: cs,
                    ty: wgpu::BindingType::Texture {
                        sample_type: wgpu::TextureSampleType::Float { filterable: false },
                        view_dimension: wgpu::TextureViewDimension::D2,
                        multisampled: false,
                    },
                    count: None,
                },
                wgpu::BindGroupLayoutEntry {
                    binding: 1,
                    visibility: cs,
                    ty: wgpu::BindingType::Buffer { ty: wgpu::BufferBindingType::Uniform, has_dynamic_offset: false, min_binding_size: None },
                    count: None,
                },
                wgpu::BindGroupLayoutEntry {
                    binding: 2,
                    visibility: cs,
                    ty: wgpu::BindingType::StorageTexture {
                        access: wgpu::StorageTextureAccess::WriteOnly,
                        format: FORMAT,
                        view_dimension: wgpu::TextureViewDimension::D2,
                    },
                    count: None,
                },
                // SSS-ALL: the prepass view-space normal (Rg16Float, textureLoad only).
                wgpu::BindGroupLayoutEntry {
                    binding: 3,
                    visibility: cs,
                    ty: wgpu::BindingType::Texture {
                        sample_type: wgpu::TextureSampleType::Float { filterable: false },
                        view_dimension: wgpu::TextureViewDimension::D2,
                        multisampled: false,
                    },
                    count: None,
                },
            ],
        });
        let module = device.create_shader_module(wgpu::ShaderModuleDescriptor {
            label: Some("wgr_sss_bend"),
            source: wgpu::ShaderSource::Wgsl(include_str!("sss_bend.wgsl").into()),
        });
        let pl = device.create_pipeline_layout(&wgpu::PipelineLayoutDescriptor {
            label: Some("wgr_sss_bend"),
            bind_group_layouts: &[Some(&layout)],
            immediate_size: 0,
        });
        let pipeline = device.create_compute_pipeline(&wgpu::ComputePipelineDescriptor {
            label: Some("wgr_sss_bend"),
            layout: Some(&pl),
            module: &module,
            entry_point: Some("cs_sss_bend"),
            compilation_options: Default::default(),
            cache: crate::pipeline_cache::get(device),
        });
        let params = device.create_buffer(&wgpu::BufferDescriptor {
            label: Some("wgr_sss_bend_params"),
            size: std::mem::size_of::<SssParams>() as u64,
            usage: wgpu::BufferUsages::UNIFORM | wgpu::BufferUsages::COPY_DST,
            mapped_at_creation: false,
        });
        let dummy_view = device
            .create_texture(&wgpu::TextureDescriptor {
                label: Some("wgr_sss_bend_dummy"),
                size: wgpu::Extent3d { width: 1, height: 1, depth_or_array_layers: 1 },
                mip_level_count: 1,
                sample_count: 1,
                dimension: wgpu::TextureDimension::D2,
                format: FORMAT,
                usage: wgpu::TextureUsages::TEXTURE_BINDING,
                view_formats: &[],
            })
            .create_view(&Default::default());
        Self { enabled, layout, pipeline, params, target: None, dummy_view, generation: 1, bind: None, force_on: false }
    }

    /// The texture the camera group binds (26): the mask, or a 1x1 dummy (never read: the
    /// binding only exists with the feature on, and then the mask exists once a frame ran).
    pub fn view(&self) -> &wgpu::TextureView {
        self.target.as_ref().map(|(_, v, _)| v).unwrap_or(&self.dummy_view)
    }

    /// HW-RT (rt_shadow.rs): the mask texture itself, once a size exists, for the ray-traced sun
    /// shadow that tightens it in place. None while the feature is off.
    pub(crate) fn mask_texture(&self) -> Option<&wgpu::Texture> {
        self.target.as_ref().map(|(t, _, _)| t)
    }

    /// Full scene-depth size. Before the camera group is (re)built: bumps `generation`.
    pub fn ensure(&mut self, device: &wgpu::Device, depth_size: (u32, u32)) {
        if !self.enabled || depth_size.0 == 0 || depth_size.1 == 0 {
            return;
        }
        if self.target.as_ref().map(|t| t.2) == Some(depth_size) {
            return;
        }
        let t = device.create_texture(&wgpu::TextureDescriptor {
            label: Some("wgr_sss_bend_mask"),
            size: wgpu::Extent3d { width: depth_size.0, height: depth_size.1, depth_or_array_layers: 1 },
            mip_level_count: 1,
            sample_count: 1,
            dimension: wgpu::TextureDimension::D2,
            format: FORMAT,
            // COPY_SRC: the real-device test reads the mask back.
            usage: wgpu::TextureUsages::STORAGE_BINDING | wgpu::TextureUsages::TEXTURE_BINDING | wgpu::TextureUsages::COPY_SRC,
            view_formats: &[],
        });
        let v = t.create_view(&Default::default());
        self.target = Some((t, v, depth_size));
        self.generation += 1;
        self.bind = None;
    }

    /// `depth_mips` = GTAO's linear view-Z chain (built this frame), `normal` the single-sample
    /// prepass normal of the same size (SSS-ALL); `view` the main camera's view
    /// matrix (the space the chain's positions are in); `to_sun` world, unit.
    #[allow(clippy::too_many_arguments)]
    pub fn dispatch(
        &mut self,
        device: &wgpu::Device,
        queue: &wgpu::Queue,
        encoder: &mut wgpu::CommandEncoder,
        depth_mips: &wgpu::TextureView,
        normal: &wgpu::TextureView,
        depth_gen: u64,
        proj_xx: f32,
        proj_yy: f32,
        near: f32,
        view: &[f32; 16],
        to_sun: glam::Vec3,
    ) {
        if !self.enabled {
            return;
        }
        let Some((_, out_view, dims)) = self.target.as_ref() else {
            return;
        };
        let key = (self.generation, depth_gen);
        if self.bind.as_ref().map(|(_, k)| *k) != Some(key) {
            let bind = device.create_bind_group(&wgpu::BindGroupDescriptor {
                label: Some("wgr_sss_bend_bind"),
                layout: &self.layout,
                entries: &[
                    wgpu::BindGroupEntry { binding: 0, resource: wgpu::BindingResource::TextureView(depth_mips) },
                    wgpu::BindGroupEntry { binding: 1, resource: self.params.as_entire_binding() },
                    wgpu::BindGroupEntry { binding: 2, resource: wgpu::BindingResource::TextureView(out_view) },
                    wgpu::BindGroupEntry { binding: 3, resource: wgpu::BindingResource::TextureView(normal) },
                ],
            });
            self.bind = Some((bind, key));
        }
        let l = (glam::Mat4::from_cols_array(view) * to_sun.extend(0.0)).truncate().normalize_or_zero();
        let params = SssParams {
            proj: [proj_xx, proj_yy, near, if active_now() || self.force_on { 1.0 } else { 0.0 }],
            screen: [dims.0 as f32, dims.1 as f32, 1.0 / dims.0.max(1) as f32, 1.0 / dims.1.max(1) as f32],
            light: [l.x, l.y, l.z, to_sun.y],
            tune: [reach(), thickness(), steps() as f32, max_z_whole() as f32],
            all: [if all_enabled() || self.force_on { 1.0 } else { 0.0 }, all_thickness(), all_slope(), all_max_z()],
        };
        queue.write_buffer(&self.params, 0, bytemuck::bytes_of(&params));
        let mut pass = encoder.begin_compute_pass(&wgpu::ComputePassDescriptor { label: Some("wgr_sss_bend"), timestamp_writes: None });
        pass.set_pipeline(&self.pipeline);
        pass.set_bind_group(0, &self.bind.as_ref().unwrap().0, &[]);
        pass.dispatch_workgroups(dims.0.div_ceil(8), dims.1.div_ceil(8), 1);
    }
}

#[cfg(test)]
mod tests {
    // The mask pass on a real device: shader, layout and pipeline agree.
    #[test]
    fn sss_bend_pipeline_builds_on_a_real_device() {
        let Some((device, _queue)) = crate::gfx3d::cull::tests::headless() else {
            return;
        };
        let s = super::SssBend::new(&device);
        assert_eq!(s.generation, 1);
    }

    // SSS-ALL on a real device with a known input: a flat wall 5 m away facing the camera and a
    // 0.2 m-proud strip (a sill seen face-on) right of the receiver, sun to the right. The mask
    // must shadow BOTH channels next to the strip (falsifiable: the strip is what casts), leave a
    // pixel far from it lit, never shadow the flat wall itself (no acne), and store the depth.
    #[test]
    fn sss_all_shadows_beside_a_ledge_and_not_the_flat_wall() {
        let Some((device, queue)) = crate::gfx3d::cull::tests::headless() else {
            return;
        };
        let (w, h) = (64u32, 16u32);
        let scope = device.push_error_scope(wgpu::ErrorFilter::Validation);
        let mut s = super::SssBend::new(&device);
        s.enabled = true;
        s.force_on = true;
        s.ensure(&device, (w, h));
        let tex = |label, format, bpp: u32, data: &[u8]| {
            let t = device.create_texture(&wgpu::TextureDescriptor {
                label: Some(label),
                size: wgpu::Extent3d { width: w, height: h, depth_or_array_layers: 1 },
                mip_level_count: 1,
                sample_count: 1,
                dimension: wgpu::TextureDimension::D2,
                format,
                usage: wgpu::TextureUsages::TEXTURE_BINDING | wgpu::TextureUsages::COPY_DST,
                view_formats: &[],
            });
            queue.write_texture(
                t.as_image_copy(),
                data,
                wgpu::TexelCopyBufferLayout { offset: 0, bytes_per_row: Some(w * bpp), rows_per_image: Some(h) },
                wgpu::Extent3d { width: w, height: h, depth_or_array_layers: 1 },
            );
            t.create_view(&Default::default())
        };
        let mut depth = vec![5.0f32; (w * h) as usize];
        for y in 0..h {
            for x in 30..35 {
                depth[(y * w + x) as usize] = 4.8;
            }
        }
        let depth_v = tex("depth", wgpu::TextureFormat::R32Float, 4, bytemuck::cast_slice(&depth));
        // oct code of the view-space normal (0, 0, -1), facing the camera: (1, 1), f16 1.0 = 0x3C00.
        let normal = vec![0x3C00u16; (w * h * 2) as usize];
        let normal_v = tex("normal", wgpu::TextureFormat::Rg16Float, 4, bytemuck::cast_slice(&normal));
        let mut enc = device.create_command_encoder(&Default::default());
        let to_sun = glam::Vec3::new(0.9, 0.1, -0.3).normalize();
        let ident = glam::Mat4::IDENTITY.to_cols_array();
        s.dispatch(&device, &queue, &mut enc, &depth_v, &normal_v, 1, 1.0, 4.0, 0.1, &ident, to_sun);
        let staging = device.create_buffer(&wgpu::BufferDescriptor {
            label: None,
            size: (w * 4 * h) as u64,
            usage: wgpu::BufferUsages::COPY_DST | wgpu::BufferUsages::MAP_READ,
            mapped_at_creation: false,
        });
        let (target, _, _) = s.target.as_ref().unwrap();
        enc.copy_texture_to_buffer(
            target.as_image_copy(),
            wgpu::TexelCopyBufferInfo {
                buffer: &staging,
                layout: wgpu::TexelCopyBufferLayout { offset: 0, bytes_per_row: Some(w * 4), rows_per_image: Some(h) },
            },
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
        let at = |x: u32| -> [u8; 4] {
            let i = ((h / 2 * w + x) * 4) as usize;
            [data[i], data[i + 1], data[i + 2], data[i + 3]]
        };
        // Beside the strip: shadowed in r (ground) and g (everything else).
        assert!(at(28)[0] < 128 && at(28)[1] < 128, "beside the ledge {:?}", at(28));
        // Far from it, on the same flat wall: lit, no acne.
        assert_eq!(&at(5)[..2], &[255, 255], "flat wall {:?}", at(5));
        // b = sqrt(5 / 60) as unorm8.
        assert!((at(5)[2] as i32 - (255.0 * (5.0f32 / 60.0).sqrt()).round() as i32).abs() <= 1);
        assert!(pollster::block_on(scope.pop()).is_none());
    }

    // The view_pos / view_to_px pair in the shader must be inverses, or the march samples the
    // wrong pixel: mirrored here and round-tripped.
    #[test]
    fn sss_bend_projection_round_trips() {
        let (pxx, pyy, w, h) = (1.2f32, 2.0f32, 1280.0f32, 720.0f32);
        for &(x, y, z) in &[(10.0f32, 20.0f32, 3.0f32), (640.0, 360.0, 50.0), (1279.0, 0.0, 0.5)] {
            let uv = ((x + 0.5) / w, (y + 0.5) / h);
            let ndc = (uv.0 * 2.0 - 1.0, 1.0 - uv.1 * 2.0);
            let q = (ndc.0 / pxx * z, ndc.1 / pyy * z, z);
            let n2 = (q.0 * pxx / q.2, q.1 * pyy / q.2);
            let back = ((n2.0 * 0.5 + 0.5) * w - 0.5, (0.5 - n2.1 * 0.5) * h - 0.5);
            assert!((back.0 - x).abs() < 1e-3 && (back.1 - y).abs() < 1e-3);
        }
        let src = include_str!("sss_bend.wgsl");
        assert!(src.contains("vec3<f32>(ndc.x / params.proj.x, ndc.y / params.proj.y, 1.0) * z"));
    }
}
