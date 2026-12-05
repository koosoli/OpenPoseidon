//! (OP) Whole World terrain sun shadow: the elevation pyramid's mountains shade the Earth ground.
//!
//! Two cascades around the camera (512 x 512 each: 16 m texels over 8 km, 128 m over 65 km) hold, per texel, the
//! height a point there must be above to see the sun (`earth_shadow.wgsl`). A new map is computed into the back
//! texture a few rows a frame when the sun or the camera has moved enough, and only a finished one is shown: the
//! front texture and its placement (`shader_params`) go to shader3d's conform group (bindings 6, 7).
//!
//! EARTH-CANOPY-SHADOW (`WGR_EARTH_CANOPY_SHADOW` = canopy height in metres, default off; `WGR_EARTH_CANOPY_ASPECT` =
//! crown height over width in percent, default 150): the march also counts the crowns of WorldCover's tree share that
//! the sun ray crosses near the ground, as an optical depth in the map's second channel (earth_shadow.wgsl). Off: the
//! second channel is 0 and shader3d's result is the terrain shadow alone, as before.

pub const N: u32 = 512;
/// x: the height a point must be above to see the sun; y: EARTH-CANOPY-SHADOW's optical depth of crowns (0 when off)
pub const MAP_FORMAT: wgpu::TextureFormat = wgpu::TextureFormat::Rg32Float;
const TEXELS: [f32; 2] = [16.0, 128.0];
const ROWS_PER_FRAME: u32 = 32;

#[repr(C)]
#[derive(Clone, Copy, bytemuck::Pod, bytemuck::Zeroable)]
struct Params {
    origin: [f32; 4],
    sun: [f32; 4],
    c0: [f32; 4],
    c1: [f32; 4],
    rows: [u32; 4],
    canopy: [f32; 4],
}

/// EARTH-CANOPY-SHADOW: (canopy height in metres, crown aspect) from WGR_EARTH_CANOPY_SHADOW / WGR_EARTH_CANOPY_ASPECT.
/// Unset, unparsable or 0 height = off (0.0). Height 5..60 m; aspect percent 25..400, default 150.
pub(crate) fn canopy_from(height: Option<&str>, aspect: Option<&str>) -> (f32, f32) {
    let h = height.and_then(|v| v.trim().parse::<f32>().ok()).filter(|v| v.is_finite() && *v > 0.0).map_or(0.0, |v| v.clamp(5.0, 60.0));
    let a = aspect.and_then(|v| v.trim().parse::<f32>().ok()).filter(|v| v.is_finite() && *v > 0.0).map_or(150.0, |v| v.clamp(25.0, 400.0));
    (h, a * 0.01)
}
fn canopy_from_env() -> (f32, f32) {
    canopy_from(std::env::var("WGR_EARTH_CANOPY_SHADOW").ok().as_deref(), std::env::var("WGR_EARTH_CANOPY_ASPECT").ok().as_deref())
}

/// What the producer gives each frame (wgr_earth_shadow_input).
#[derive(Clone, Copy, PartialEq)]
pub struct Input {
    pub cam: [f32; 2],
    pub lat0: f32, // radians
    pub lon0: f32,
}

struct Job {
    params: Params,
    next_row: u32,
}

pub struct EarthShadow {
    pipeline: wgpu::ComputePipeline,
    layout: wgpu::BindGroupLayout,
    params_buf: wgpu::Buffer,
    views: [wgpu::TextureView; 2],
    front: usize,
    /// the front map's placement for shader3d: c0, c1, (tan sun elevation, valid, 0, 0)
    shown: [[f32; 4]; 3],
    /// bumps when the front texture changes (the conform group rebinds)
    pub generation: u64,
    job: Option<Job>,
    input: Option<Input>,
    bound: Option<(wgpu::BindGroup, [u64; 3], usize)>,
    /// EARTH-CANOPY-SHADOW: (canopy height m, 0 = off; crown aspect), read once at creation
    canopy: (f32, f32),
    /// bound at binding 4 while no cover atlas is (all zero: no trees)
    cover_dummy: wgpu::TextureView,
    /// the shown map counted crowns (its second channel is worth reading)
    shown_canopy: bool,
}

impl EarthShadow {
    pub fn new(device: &wgpu::Device) -> Self {
        let module = device.create_shader_module(wgpu::ShaderModuleDescriptor {
            label: Some("wgr_earth_shadow"),
            source: wgpu::ShaderSource::Wgsl(include_str!("earth_shadow.wgsl").into()),
        });
        let tex = |binding, sample_type| wgpu::BindGroupLayoutEntry {
            binding,
            visibility: wgpu::ShaderStages::COMPUTE,
            ty: wgpu::BindingType::Texture { sample_type, view_dimension: wgpu::TextureViewDimension::D2, multisampled: false },
            count: None,
        };
        let layout = device.create_bind_group_layout(&wgpu::BindGroupLayoutDescriptor {
            label: Some("wgr_earth_shadow"),
            entries: &[
                wgpu::BindGroupLayoutEntry {
                    binding: 0,
                    visibility: wgpu::ShaderStages::COMPUTE,
                    ty: wgpu::BindingType::Buffer {
                        ty: wgpu::BufferBindingType::Uniform,
                        has_dynamic_offset: false,
                        min_binding_size: wgpu::BufferSize::new(std::mem::size_of::<Params>() as u64),
                    },
                    count: None,
                },
                tex(1, wgpu::TextureSampleType::Float { filterable: false }),
                tex(2, wgpu::TextureSampleType::Float { filterable: false }),
                wgpu::BindGroupLayoutEntry {
                    binding: 3,
                    visibility: wgpu::ShaderStages::COMPUTE,
                    ty: wgpu::BindingType::StorageTexture {
                        access: wgpu::StorageTextureAccess::WriteOnly,
                        format: MAP_FORMAT,
                        view_dimension: wgpu::TextureViewDimension::D2,
                    },
                    count: None,
                },
                tex(4, wgpu::TextureSampleType::Float { filterable: false }),
            ],
        });
        let pl = device.create_pipeline_layout(&wgpu::PipelineLayoutDescriptor {
            label: Some("wgr_earth_shadow"),
            bind_group_layouts: &[Some(&layout)],
            immediate_size: 0,
        });
        let pipeline = device.create_compute_pipeline(&wgpu::ComputePipelineDescriptor {
            label: Some("wgr_earth_shadow"),
            layout: Some(&pl),
            module: &module,
            entry_point: Some("cs_earth_shadow"),
            compilation_options: Default::default(),
            cache: None,
        });
        let params_buf = device.create_buffer(&wgpu::BufferDescriptor {
            label: Some("wgr_earth_shadow_params"),
            size: std::mem::size_of::<Params>() as u64,
            usage: wgpu::BufferUsages::UNIFORM | wgpu::BufferUsages::COPY_DST,
            mapped_at_creation: false,
        });
        let make = |label| {
            device
                .create_texture(&wgpu::TextureDescriptor {
                    label: Some(label),
                    size: wgpu::Extent3d { width: 2 * N, height: N, depth_or_array_layers: 1 },
                    mip_level_count: 1,
                    sample_count: 1,
                    dimension: wgpu::TextureDimension::D2,
                    format: MAP_FORMAT,
                    usage: wgpu::TextureUsages::STORAGE_BINDING | wgpu::TextureUsages::TEXTURE_BINDING,
                    view_formats: &[],
                })
                .create_view(&wgpu::TextureViewDescriptor::default())
        };
        Self {
            pipeline,
            layout,
            params_buf,
            views: [make("wgr_earth_shadow_a"), make("wgr_earth_shadow_b")],
            front: 0,
            shown: [[0.0; 4]; 3],
            generation: 1,
            job: None,
            input: None,
            bound: None,
            canopy: canopy_from_env(),
            shown_canopy: false,
            cover_dummy: device
                .create_texture(&wgpu::TextureDescriptor {
                    label: Some("wgr_earth_shadow_cover_dummy"),
                    size: wgpu::Extent3d { width: 1, height: 1, depth_or_array_layers: 1 },
                    mip_level_count: 1,
                    sample_count: 1,
                    dimension: wgpu::TextureDimension::D2,
                    format: wgpu::TextureFormat::Rgba8Unorm,
                    usage: wgpu::TextureUsages::TEXTURE_BINDING,
                    view_formats: &[],
                })
                .create_view(&wgpu::TextureViewDescriptor::default()),
        }
    }

    pub fn set_input(&mut self, input: Option<Input>) {
        self.input = input;
    }

    /// The map shader3d reads and its placement (c0, c1, (tan sun elevation, valid, crowns counted, 0)).
    pub fn front(&self) -> (&wgpu::TextureView, [[f32; 4]; 3]) {
        let valid = self.input.is_some() && self.shown[2][1] > 0.5;
        let mut shown = self.shown;
        shown[2][1] = if valid { 1.0 } else { 0.0 };
        // z and w hold the sun's direction for sun_azimuth_moved; the shader reads z as EARTH-CANOPY-SHADOW's flag
        shown[2][2] = if self.shown_canopy { 1.0 } else { 0.0 };
        shown[2][3] = 0.0;
        (&self.views[self.front], shown)
    }

    /// Per frame: start a new map when the shown one is stale, and record the next rows of the one under way.
    /// `heights`: the pyramid's atlas and lookup (ids and views); `cover`: its WorldCover atlas (id and view), read
    /// only with EARTH-CANOPY-SHADOW on; `to_sun`: unit world direction to the sun.
    pub fn update(&mut self, device: &wgpu::Device, queue: &wgpu::Queue, encoder: &mut wgpu::CommandEncoder,
                  heights: Option<([u64; 2], &wgpu::TextureView, &wgpu::TextureView)>,
                  cover: Option<(u64, &wgpu::TextureView)>, to_sun: glam::Vec3) {
        let (Some(input), Some((h_ids, atlas, lookup))) = (self.input, heights) else {
            return;
        };
        let cover = if self.canopy.0 > 0.0 { cover } else { None };
        let ids = [h_ids[0], h_ids[1], cover.map_or(0, |c| c.0)];
        let horizontal = (to_sun.x * to_sun.x + to_sun.z * to_sun.z).sqrt();
        let tan_e = if horizontal > 1e-4 { to_sun.y / horizontal } else { 1000.0 };
        if self.job.is_none() {
            let stale = self.shown[2][1] < 0.5
                || (self.shown[2][0] - tan_e).abs() > 0.004 // ~0.25 degrees of sun elevation
                || {
                    let half = TEXELS[0] * N as f32 * 0.5;
                    let centre = [self.shown[0][0] + half, self.shown[0][1] + half];
                    (input.cam[0] - centre[0]).abs() > half * 0.25 || (input.cam[1] - centre[1]).abs() > half * 0.25
                }
                || self.sun_azimuth_moved(to_sun);
            if stale {
                let cascade = |texel: f32| {
                    let span = texel * N as f32;
                    [((input.cam[0] - span * 0.5) / texel).floor() * texel, ((input.cam[1] - span * 0.5) / texel).floor() * texel,
                     texel, N as f32]
                };
                self.job = Some(Job {
                    params: Params {
                        origin: [input.lat0.sin(), input.lat0.cos(), input.lon0, 0.0],
                        sun: [to_sun.x, to_sun.y, to_sun.z, tan_e],
                        c0: cascade(TEXELS[0]),
                        c1: cascade(TEXELS[1]),
                        rows: [0, 0, 0, 0],
                        canopy: [self.canopy.0, self.canopy.1, if cover.is_some() { 1.0 } else { 0.0 }, 0.0],
                    },
                    next_row: 0,
                });
            }
        }
        let back = 1 - self.front;
        let Some(job) = self.job.as_mut() else { return };
        if self.bound.as_ref().is_none_or(|(_, b_ids, b_back)| *b_ids != ids || *b_back != back) {
            let bind = device.create_bind_group(&wgpu::BindGroupDescriptor {
                label: Some("wgr_earth_shadow"),
                layout: &self.layout,
                entries: &[
                    wgpu::BindGroupEntry { binding: 0, resource: self.params_buf.as_entire_binding() },
                    wgpu::BindGroupEntry { binding: 1, resource: wgpu::BindingResource::TextureView(atlas) },
                    wgpu::BindGroupEntry { binding: 2, resource: wgpu::BindingResource::TextureView(lookup) },
                    wgpu::BindGroupEntry { binding: 3, resource: wgpu::BindingResource::TextureView(&self.views[back]) },
                    wgpu::BindGroupEntry {
                        binding: 4,
                        resource: wgpu::BindingResource::TextureView(cover.map_or(&self.cover_dummy, |c| c.1)),
                    },
                ],
            });
            self.bound = Some((bind, ids, back));
        }
        // a job started before the cover atlas existed keeps reading the dummy's zeros through its flag; the next map
        // (a camera or sun move) takes the cover
        if job.params.canopy[2] > 0.5 && cover.is_none() {
            job.params.canopy[2] = 0.0;
        }
        let rows = ROWS_PER_FRAME.min(N - job.next_row);
        job.params.rows = [job.next_row, rows, 0, 0];
        queue.write_buffer(&self.params_buf, 0, bytemuck::bytes_of(&job.params));
        {
            let mut pass = encoder.begin_compute_pass(&wgpu::ComputePassDescriptor { label: Some("wgr_earth_shadow"), timestamp_writes: None });
            pass.set_pipeline(&self.pipeline);
            pass.set_bind_group(0, &self.bound.as_ref().unwrap().0, &[]);
            pass.dispatch_workgroups((2 * N).div_ceil(8), rows.div_ceil(8), 1);
        }
        job.next_row += rows;
        if job.next_row >= N {
            let done = self.job.take().unwrap();
            self.front = back;
            self.shown = [done.params.c0, done.params.c1, [done.params.sun[3], 1.0, done.params.sun[0], done.params.sun[2]]];
            self.shown_canopy = done.params.canopy[0] > 0.0 && done.params.canopy[2] > 0.5;
            self.generation += 1;
        }
    }

    // Has the sun swung round (azimuth) by more than ~0.5 degrees since the shown map?
    fn sun_azimuth_moved(&self, to_sun: glam::Vec3) -> bool {
        let a = glam::Vec2::new(self.shown[2][2], self.shown[2][3]);
        let b = glam::Vec2::new(to_sun.x, to_sun.z);
        if a.length_squared() < 1e-8 || b.length_squared() < 1e-8 {
            return a.length_squared() >= 1e-8 || b.length_squared() >= 1e-8;
        }
        a.normalize().dot(b.normalize()) < 0.99996
    }
}

#[cfg(test)]
mod tests {
    #[test]
    fn earth_shadow_shader_validates() {
        let module = naga::front::wgsl::parse_str(include_str!("earth_shadow.wgsl")).expect("earth_shadow.wgsl parses");
        naga::valid::Validator::new(naga::valid::ValidationFlags::all(), naga::valid::Capabilities::all())
            .validate(&module)
            .expect("earth_shadow.wgsl validates");
    }

    const WGSL: &str = include_str!("earth_shadow.wgsl");
    const SHADER3D: &str = include_str!("shader3d.wgsl");

    #[test]
    fn canopy_switch_parses() {
        assert_eq!(super::canopy_from(None, None), (0.0, 1.5), "unset = off");
        assert_eq!(super::canopy_from(Some("0"), None).0, 0.0);
        assert_eq!(super::canopy_from(Some("x"), None).0, 0.0);
        assert_eq!(super::canopy_from(Some(" 20 "), Some("200")), (20.0, 2.0));
        assert_eq!(super::canopy_from(Some("1"), Some("5")), (5.0, 0.25));
        assert_eq!(super::canopy_from(Some("900"), Some("9000")), (60.0, 4.0));
    }

    /// The CPU mirror of earth_shadow.wgsl canopy_depth.
    fn canopy_depth(share: f64, run: f64, tan_e: f64, aspect: f64, height: f64) -> f64 {
        let index = -(1.0 - share.clamp(0.0, 0.95)).ln();
        index * (tan_e * tan_e + aspect * aspect).sqrt() / height * run
    }

    #[test]
    fn canopy_depth_mirror_matches_the_shader() {
        assert!(WGSL.contains("let index = -log(1.0 - clamp(share, 0.0, 0.95));"));
        assert!(WGSL.contains("return index * sqrt(tan_e * tan_e + aspect * aspect) / height * run;"));
    }

    #[test]
    fn canopy_march_agrees_with_the_canopy_model() {
        // A sun ray leaving flat ground under a uniform stand crosses the whole layer in height / tan_e metres; marched
        // in the map's steps (from 2 texels out, each max(texel, 6 % of the distance)), its optical depth must be the
        // canopy model's crown crossings (shaders/canopy_go.wgsl go_crossings) for the part of the layer it marches.
        for &(share, aspect, height, texel) in &[(0.5, 1.5, 20.0, 16.0), (0.8, 2.0, 25.0, 16.0), (0.2, 1.0, 15.0, 128.0)] {
            for &elev_deg in &[5.0f64, 15.0, 30.0, 60.0] {
                let tan_e = elev_deg.to_radians().tan();
                let index: f64 = -(1.0f64 - share).ln();
                let mut t = 2.0 * texel;
                let mut tau = 0.0;
                for _ in 0..112 {
                    let step = (texel as f64).max(t * 0.06);
                    if t * tan_e < height {
                        tau += canopy_depth(share, step, tan_e, aspect, height);
                    }
                    t += step;
                }
                // the part of the layer between where the march starts and where the ray leaves it, by the model
                let layer_from = (2.0 * texel * tan_e).min(height);
                let expected = index * (1.0 + (aspect / tan_e).powi(2)).sqrt() * (height - layer_from) / height;
                // the march takes whole steps: the last one overshoots the layer's top by up to a step's run
                let last_step = (texel as f64).max(height / tan_e * 0.06);
                let slack = canopy_depth(share, last_step, tan_e, aspect, height);
                assert!(tau + 1e-9 >= expected && tau <= expected + slack + 1e-9,
                        "share {share} aspect {aspect} elev {elev_deg}: marched {tau}, model {expected} (+{slack})");
            }
        }
    }

    #[test]
    fn canopy_is_off_by_default_and_wired() {
        // off: the map's second channel stays 0 and shader3d never reads it (info.z is the flag)
        assert!(WGSL.contains("let canopy_on = canopy_h > 0.5 && P.canopy.z > 0.5 && P.sun.y > 0.0;"));
        assert!(WGSL.contains("vec4<f32>(threshold, min(tau, 16.0), 0.0, 1.0)"));
        assert!(SHADER3D.contains("if (k1_w > 0.0 && earth_shadow_place.info.z > 0.5) {"));
        assert!(SHADER3D.contains("earth_shadow_place.info.y < 0.5 || earth_shadow_place.info.z < 0.5"));
        // by min(): not twice under the WW-CANOPY-SHADE stand-in
        assert!(SHADER3D.contains("sun_occlusion = min(sun_occlusion, mix(1.0, earth_canopy_lit(world), k1_w));"));
        // the terrain test is untouched: the march only runs on while the canopy still can be met
        assert!(WGSL.contains("if (t > 60000.0 || (9000.0 - t * tan_e < threshold && done_canopy)) { break; }"));
        assert!(WGSL.contains("let done_canopy = !canopy_on ||"));
    }
}
