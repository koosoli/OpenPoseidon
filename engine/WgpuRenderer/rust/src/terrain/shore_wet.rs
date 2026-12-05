//! TW-WATER W3b — Tidewater's wet sand on OP's terrain (bind group 3 of the terrain pipelines).
//!
//! In Tidewater mode the coast's wetness comes from the shore simulation's wet channel, and the
//! foam the draining water strands on the sand is drawn from its residue channel (Tidewater
//! App.js `terrain.wetness` → `terrainWetness(xz, h)`; plan §6 W3: "terrain wetness in this mode
//! comes only from the ShoreSim wet channel"). Outside the simulated regions Tidewater's own
//! fallback, a static damp band, applies. With Current OP (or the shore simulation off) the
//! group is a placeholder with `on = 0` and terrain.wgsl keeps OP's coast wet band unchanged.

/// `TwWet` in terrain.wgsl.
#[repr(C)]
#[derive(Clone, Copy, Debug, bytemuck::Pod, bytemuck::Zeroable)]
pub struct TwWetParams {
    /// per shore-simulation region: min xz (world), size (m), weight (0 = unused)
    pub regions: [[f32; 4]; 2],
    /// x = on, y = sea level (both Tidewater's shore simulation), z = PERF-TERRAIN-DEEP-SEA depth below
    /// w at which the sea floor is hidden (0 = off), w = that sea level
    pub p: [f32; 4],
    /// (OP) RAIN-FLOW: the rain water window (min x, min z, size m, weight), see rain_flow.rs
    pub rain: [f32; 4],
    /// GROUND-GLOSS live test (dev panel): x = gain on the derived ground gloss (0 = the build default),
    /// y = roughness override for that ground (0 = its albedo class); zw spare
    pub gloss: [f32; 4],
}

/// The dev panel's live ground-gloss test (wgr_set_ground_gloss): gain, roughness. 0 = build default.
static GLOSS_GAIN: std::sync::atomic::AtomicU32 = std::sync::atomic::AtomicU32::new(0);
static GLOSS_ROUGH: std::sync::atomic::AtomicU32 = std::sync::atomic::AtomicU32::new(0);
static GLOSS_DEBUG: std::sync::atomic::AtomicU32 = std::sync::atomic::AtomicU32::new(0);
static GLOSS_WET: std::sync::atomic::AtomicU32 = std::sync::atomic::AtomicU32::new(0);
pub fn set_ground_gloss(gain: f32, rough: f32, debug: f32, wet_rough: f32) {
    let ok = |v: f32, hi: f32| if v.is_finite() { v.clamp(0.0, hi) } else { 0.0 };
    GLOSS_GAIN.store(ok(gain, 1000.0).to_bits(), std::sync::atomic::Ordering::Relaxed);
    GLOSS_ROUGH.store(ok(rough, 1.0).to_bits(), std::sync::atomic::Ordering::Relaxed);
    GLOSS_DEBUG.store(ok(debug, 1.0).to_bits(), std::sync::atomic::Ordering::Relaxed);
    GLOSS_WET.store(ok(wet_rough, 1.0).to_bits(), std::sync::atomic::Ordering::Relaxed);
}
/// WGR_GROUND_GLOSS_LIVE="gain,roughness,debug,wet_roughness" fills any value the dev panel leaves at 0 (for capture runs).
fn ground_gloss_env() -> [f32; 4] {
    static ENV: std::sync::OnceLock<[f32; 4]> = std::sync::OnceLock::new();
    *ENV.get_or_init(|| {
        let mut out = [0.0; 4];
        if let Ok(v) = std::env::var("WGR_GROUND_GLOSS_LIVE") {
            for (i, part) in v.split(',').take(4).enumerate() {
                out[i] = part.trim().parse::<f32>().ok().filter(|x| x.is_finite() && *x >= 0.0).unwrap_or(0.0);
            }
        }
        out
    })
}
fn ground_gloss_lane() -> [f32; 4] {
    let env = ground_gloss_env();
    let live = |a: &std::sync::atomic::AtomicU32, e: f32| {
        let v = f32::from_bits(a.load(std::sync::atomic::Ordering::Relaxed));
        if v > 0.0 { v } else { e }
    };
    [live(&GLOSS_GAIN, env[0]), live(&GLOSS_ROUGH, env[1]), live(&GLOSS_DEBUG, env[2]), live(&GLOSS_WET, env[3])]
}

pub struct ShoreWet {
    layout: wgpu::BindGroupLayout,
    ubo: wgpu::Buffer,
    bind: wgpu::BindGroup,
    dummy_state: wgpu::TextureView,
    dummy_lace: wgpu::TextureView,
    /// RAIN-FLOW's water texture (binding 3): always bound, it never reallocates
    rain: wgpu::TextureView,
    /// the rain lane of the last params written (kept when Tidewater's lanes change)
    rain_lane: [f32; 4],
    /// PERF-TERRAIN-DEEP-SEA: p.zw of the last params written (kept when Tidewater's lanes change)
    deep_lane: [f32; 2],
    /// generation of the views in `bind` (0 = the placeholders)
    generation: u64,
}

fn dummy(device: &wgpu::Device, label: &str, format: wgpu::TextureFormat, array: bool) -> wgpu::TextureView {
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
        .create_view(&wgpu::TextureViewDescriptor {
            dimension: Some(if array { wgpu::TextureViewDimension::D2Array } else { wgpu::TextureViewDimension::D2 }),
            ..Default::default()
        })
}

impl ShoreWet {
    pub fn new(device: &wgpu::Device, queue: &wgpu::Queue, rain: wgpu::TextureView) -> Self {
        let f = wgpu::ShaderStages::FRAGMENT;
        let tex = |binding, dim| wgpu::BindGroupLayoutEntry {
            binding,
            visibility: f,
            ty: wgpu::BindingType::Texture {
                sample_type: wgpu::TextureSampleType::Float { filterable: true },
                view_dimension: dim,
                multisampled: false,
            },
            count: None,
        };
        let layout = device.create_bind_group_layout(&wgpu::BindGroupLayoutDescriptor {
            label: Some("wgr_terrain_tw_wet_layout"),
            entries: &[
                wgpu::BindGroupLayoutEntry {
                    binding: 0,
                    visibility: f,
                    ty: wgpu::BindingType::Buffer {
                        ty: wgpu::BufferBindingType::Uniform,
                        has_dynamic_offset: false,
                        min_binding_size: None,
                    },
                    count: None,
                },
                tex(1, wgpu::TextureViewDimension::D2Array),
                tex(2, wgpu::TextureViewDimension::D2),
                tex(3, wgpu::TextureViewDimension::D2),
            ],
        });
        let ubo = device.create_buffer(&wgpu::BufferDescriptor {
            label: Some("wgr_terrain_tw_wet"),
            size: std::mem::size_of::<TwWetParams>() as u64,
            usage: wgpu::BufferUsages::UNIFORM | wgpu::BufferUsages::COPY_DST,
            mapped_at_creation: false,
        });
        queue.write_buffer(&ubo, 0, bytemuck::bytes_of(&<TwWetParams as bytemuck::Zeroable>::zeroed()));
        let dummy_state = dummy(device, "wgr_terrain_tw_wet_state_dummy", wgpu::TextureFormat::Rgba16Float, true);
        let dummy_lace = dummy(device, "wgr_terrain_tw_wet_lace_dummy", wgpu::TextureFormat::Rgba8Unorm, false);
        let bind = Self::make_bind(device, &layout, &ubo, &dummy_state, &dummy_lace, &rain);
        Self { layout, ubo, bind, dummy_state, dummy_lace, rain, rain_lane: [0.0; 4], deep_lane: [0.0; 2], generation: 0 }
    }

    fn make_bind(
        device: &wgpu::Device,
        layout: &wgpu::BindGroupLayout,
        ubo: &wgpu::Buffer,
        state: &wgpu::TextureView,
        lace: &wgpu::TextureView,
        rain: &wgpu::TextureView,
    ) -> wgpu::BindGroup {
        device.create_bind_group(&wgpu::BindGroupDescriptor {
            label: Some("wgr_terrain_tw_wet"),
            layout,
            entries: &[
                wgpu::BindGroupEntry { binding: 0, resource: ubo.as_entire_binding() },
                wgpu::BindGroupEntry { binding: 1, resource: wgpu::BindingResource::TextureView(state) },
                wgpu::BindGroupEntry { binding: 2, resource: wgpu::BindingResource::TextureView(lace) },
                wgpu::BindGroupEntry { binding: 3, resource: wgpu::BindingResource::TextureView(rain) },
            ],
        })
    }

    pub fn layout(&self) -> &wgpu::BindGroupLayout {
        &self.layout
    }

    pub fn bind(&self) -> &wgpu::BindGroup {
        &self.bind
    }

    /// Per frame: PERF-TERRAIN-DEEP-SEA's (depth, sea level), or None to shade the whole sea floor.
    /// Written only when it changes.
    pub fn set_deep_sea(&mut self, queue: &wgpu::Queue, cut: Option<(f32, f32)>) {
        let lane = match cut {
            Some((depth, sea)) if depth.is_finite() && depth > 0.0 && sea.is_finite() => [depth, sea],
            _ => [0.0; 2],
        };
        if lane != self.deep_lane {
            self.deep_lane = lane;
            let offset = std::mem::offset_of!(TwWetParams, p) + 2 * std::mem::size_of::<f32>();
            queue.write_buffer(&self.ubo, offset as u64, bytemuck::bytes_of(&lane));
        }
    }

    /// Per frame: RAIN-FLOW's window (rain_flow.rs `window`), written into its own lane.
    pub fn set_rain(&mut self, queue: &wgpu::Queue, lane: [f32; 4]) {
        self.rain_lane = lane;
        queue.write_buffer(&self.ubo, std::mem::offset_of!(TwWetParams, rain) as u64, bytemuck::bytes_of(&lane));
        // the dev panel's live ground-gloss lane rides the same per-frame call
        let gloss = ground_gloss_lane();
        queue.write_buffer(&self.ubo, std::mem::offset_of!(TwWetParams, gloss) as u64, bytemuck::bytes_of(&gloss));
    }

    /// Per frame: Tidewater's wetness inputs, or None for OP's own coast wet band.
    pub fn set(
        &mut self,
        device: &wgpu::Device,
        queue: &wgpu::Queue,
        wet: Option<(&wgpu::TextureView, &wgpu::TextureView, u64, TwWetParams)>,
    ) {
        match wet {
            Some((state, lace, generation, mut params)) => {
                if self.generation != generation {
                    self.bind = Self::make_bind(device, &self.layout, &self.ubo, state, lace, &self.rain);
                    self.generation = generation;
                }
                params.rain = self.rain_lane;
                params.gloss = ground_gloss_lane();
                params.p[2] = self.deep_lane[0];
                params.p[3] = self.deep_lane[1];
                queue.write_buffer(&self.ubo, 0, bytemuck::bytes_of(&params));
            }
            None => {
                if self.generation != 0 {
                    self.bind = Self::make_bind(device, &self.layout, &self.ubo, &self.dummy_state, &self.dummy_lace, &self.rain);
                    self.generation = 0;
                    let mut params = <TwWetParams as bytemuck::Zeroable>::zeroed();
                    params.rain = self.rain_lane;
                params.gloss = ground_gloss_lane();
                    params.p[2] = self.deep_lane[0];
                    params.p[3] = self.deep_lane[1];
                    queue.write_buffer(&self.ubo, 0, bytemuck::bytes_of(&params));
                }
            }
        }
    }
}

#[cfg(test)]
mod tests {
    #[test]
    fn params_match_the_wgsl_struct() {
        assert_eq!(std::mem::size_of::<super::TwWetParams>(), 64);
    }
}
