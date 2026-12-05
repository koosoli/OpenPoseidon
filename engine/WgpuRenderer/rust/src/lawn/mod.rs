// SPDX-License-Identifier: GPL-3.0-or-later
// Portions ported from SmartImposter (c) 2026 SamG-Coder, MIT; see THIRD_PARTY_NOTICES.md
// (src/lawn.rs `tile` and its constants, shaders/bake.rgen `bakeLawn`, shaders/lawn.glsl, shaders/lawnh.glsl).
//! LAWN: grass as a tiling parallax layer marched in the terrain shader, past the blade rings.
//!
//! SmartImposter's "lawn" (commits 98bba77 / efe3131): one small square of real blades is baked
//! once into views from a grid of directions -- per view and texel, how high the first blade is
//! that a ray from that direction meets, its coverage, colour, normal and AO. The views wrap (the
//! square is baked between copies of itself), so the square tiles the plane. At run time a terrain
//! pixel that grows grass is marched through that height field in the slab of one blade height
//! above the ground (terrain.wgsl `lawn_shade`, lawn.wgsl `lawn_march`), with wrap-around lookups.
//! Nothing is drawn: no instances, no triangles, one atlas. Far lawn is a coarser mip.
//!
//! What differs from the original, and why:
//! - **The bake is a CPU raster, not ray tracing** (wgpu has no stable RT). A view from f is an
//!   orthographic projection along f onto the plane of the blade tips, uv = (P.xz + f.xz / f.y *
//!   (H - P.y)) / T, and the first blade a ray down along -f meets is the HIGHEST point on that
//!   line -- so the view is a max-height z-buffer of the sheared tile, supersampled `SS` x `SS`.
//!   Exact for the height, coverage, colour and normal. SmartImposter's AO and sky visibility were
//!   traced rays; here AO is a function of the height in the slab (the ground and the blades
//!   above close it off), so it is an approximation.
//! - **The handoff is to OUR mid blade ring**: with the layer on, the mid ring ends at
//!   `WGR_LAWN_START` (floored at the near radius + 10, as mid_ring_end() is) and dissolves over
//!   the grass LOD band exactly as it always did at its end, while the layer fades in under it
//!   over the same band (grass/mod.rs `lawn_inputs`). The far ring is off. SmartImposter handed
//!   over to instances of the tile mesh within a few metres; our near and mid rings ARE the real
//!   blades.
//! - **Wind** (theirs had none): the blades' lean from OUR grass wind field (the same advected
//!   gust field the mid blades sample, grass.wgsl sample_wind_field_lanes) shears the lookup --
//!   a point at height y is looked up lean * y / H downwind, which keeps every ray straight in
//!   every view, so the march is unchanged.
//! - Where grass grows is OUR grass's rule: the geography's grass bit with the grass's edge fade
//!   and blocked cells, its density field, its slope and sea limits.
//!
//! Switch: `WGR_LAWN=1` on, anything else off (the default). Polled every frame -- the dev tools'
//! Grass tab checkbox "Lawn (far grass layer)" writes it, as POSEIDON_SHOT_SETENV does -- so the
//! layer is always compiled in (its cost while off is not measurable: terrain colour equal at four
//! Everon poses, 2026-11-20) and baked the first time it is switched on (from the disk cache when
//! there: well under a second; the blade rings stay until the atlas is resident).

pub mod bake;

pub use bake::{Atlas, LawnShape};

/// Views: azimuths round the compass x slopes (SmartImposter's numbers).
pub const AZIMUTHS: u32 = 16;
pub const SLOPES: u32 = 12;
/// cot(elevation) of the steepest and the flattest view; the ones between are geometric.
pub const SLOPE_MIN: f32 = 0.2;
pub const SLOPE_MAX: f32 = 24.0;
/// Texels per view, and how many of them on each side repeat the neighbouring copy. SmartImposter
/// has 320 / 20 (an 85 MB atlas) for a lawn seen from 4 m; this layer starts tens of metres out,
/// where even a 160 texel view (1 cm a texel on a 1.6 m tile) is read at mip 2 or coarser.
pub const RES: u32 = 160;
pub const GUTTER: u32 = 10;
/// Supersampling of the bake (per axis): coverage in steps of 1/4 (then averaged down the mips).
pub const SS: u32 = 2;

/// The layer is compiled in (shaders::shader_defs, Terrain::new). Tests always compile it.
/// WGR_LAWN_COMPILE=0 compiles it out (the terrain shader and layout exactly as without the lawn: the
/// measurement arm for its cost while off).
pub fn compiled() -> bool {
    cfg!(test) || std::env::var("WGR_LAWN_COMPILE").as_deref() != Ok("0")
}

/// The layer is compiled into the Whole World ground too (gfx3d shader3d.wgsl under EARTH_LAWN, its
/// atlas at group 4 bindings 9..13): every whole-world process. NOT in tests (the object
/// pipelines' tests run at the default texture limits); lawn::tests composes that variant instead.
pub fn earth_compiled() -> bool {
    !cfg!(test) && compiled() && std::env::var("POSEIDON_WHOLE_WORLD").as_deref() == Ok("1")
}

/// Where the layer has faded out on the Earth ground (m). WGR_LAWN_EARTH_END.
pub fn earth_end_from_env() -> f32 {
    env_f32("WGR_LAWN_EARTH_END", 1500.0, 50.0, 10000.0)
}

/// What the Whole World ground's draws bind for the layer (gfx3d ConformGroup, group 4 bindings 9..13).
#[derive(Clone)]
pub struct LawnEarthBind {
    pub params: wgpu::Buffer,
    pub views: [wgpu::TextureView; 3],
    pub sampler: wgpu::Sampler,
    /// bumps when the atlas is replaced (the bind group must be rebuilt)
    pub generation: u64,
}

/// The layer draws this frame (WGR_LAWN=1). Polled per frame, so a shot sequence can flip it.
pub fn on_now() -> bool {
    std::env::var("WGR_LAWN").is_ok_and(|v| v.trim() == "1")
}

/// The layer draws on the Whole World ground this frame: WGR_EARTH_LAWN=1 on, =0 off, unset follows WGR_LAWN
/// (EARTH-LAWN, 2026-11-29). Polled per frame, so a shot sequence can flip it; a whole-world process only.
pub fn earth_on_now() -> bool {
    if !earth_compiled() {
        return false;
    }
    match std::env::var("WGR_EARTH_LAWN") {
        Ok(v) if v.trim() == "1" => true,
        Ok(v) if v.trim() == "0" => false,
        _ => on_now(),
    }
}

/// Where the blade rings hand over to the layer (m): the mid ring ends here. WGR_LAWN_START.
pub fn start_from_env() -> f32 {
    std::env::var("WGR_LAWN_START")
        .ok()
        .and_then(|v| v.trim().parse::<f32>().ok())
        .filter(|v| v.is_finite())
        .unwrap_or(80.0)
        .clamp(10.0, 1000.0)
}

fn env_f32(name: &str, default: f32, lo: f32, hi: f32) -> f32 {
    std::env::var(name)
        .ok()
        .and_then(|v| v.trim().parse::<f32>().ok())
        .filter(|v| v.is_finite())
        .unwrap_or(default)
        .clamp(lo, hi)
}

/// What the layer needs from the grass every frame (grass/mod.rs `lawn_inputs`).
#[derive(Clone)]
pub struct LawnInputs {
    pub geography: wgpu::TextureView,
    pub geography_gen: u64,
    /// the blade ring ends here (m): the layer is fully in from here on
    pub start: f32,
    /// the blades dissolve over this many metres before `start`; the layer fades in over them
    pub band: f32,
    /// the layer has faded into the ground texture by here (m): the mid ring's original reach
    pub fade_end: f32,
    pub enabled: bool,
    /// grass wind: strength, direction (deg), gust front size (m), gust mode (native2.y)
    pub wind: [f32; 4],
    pub wind_advection: [f32; 4],
    pub wind_flutter: [f32; 4],
    /// x ignore the soft (forest) exclusions, y density, z density-noise scale, w density-noise strength
    pub grass: [f32; 4],
    /// x the grass's patchy-density switch (debug_flags.y)
    pub grass2: [f32; 4],
    /// the blades' own colour sources: procedural tint rgb, the season's dry flag (GRASS_SEASON_DRY)
    pub palette: [f32; 4],
    /// the blades' dry patches: amount (look.y), noise scale (look.z)
    pub dry: [f32; 2],
}

/// The layer's uniform. MUST match `LawnParams` in lawn.wgsl.
#[repr(C)]
#[derive(Clone, Copy, bytemuck::Pod, bytemuck::Zeroable, Default, Debug)]
pub struct LawnParams {
    /// H blade height (m), T tile edge (m), azimuths, slopes
    pub a: [f32; 4],
    /// texels per view, gutter texels, atlas levels, on (1)
    pub b: [f32; 4],
    /// steepest and flattest view slope, start (m), band (m)
    pub c: [f32; 4],
    /// fade end (m), colour gain, low end of the height patches, frame counter
    pub d: [f32; 4],
    pub wind: [f32; 4],
    pub wind_advection: [f32; 4],
    pub wind_flutter: [f32; 4],
    pub grass: [f32; 4],
    pub grass2: [f32; 4],
    /// the ground colour (linear) the blades' own colour is taken relative to; w the pull (0..1)
    pub tint: [f32; 4],
    /// the blades' procedural tint rgb (grass tint_procedural), w the season's dry flag
    pub palette: [f32; 4],
    /// x dry-patch amount, y its noise scale (the blades' look.y / look.z), z straw-fleck strength, w spare
    pub dry: [f32; 4],
}

pub struct Lawn {
    pub shape: LawnShape,
    layout: wgpu::BindGroupLayout,
    params: wgpu::Buffer,
    // the Whole World ground's own numbers (its rings differ: lawn_earth_inputs)
    earth_params: wgpu::Buffer,
    atlas_gen: u64,
    sampler: wgpu::Sampler,
    views: [wgpu::TextureView; 3],
    _textures: Vec<wgpu::Texture>,
    dummy_geo: wgpu::TextureView,
    bind: wgpu::BindGroup,
    bound_geo: u64,
    levels: u32,
    mean_albedo: [f32; 3],
    baked: bool,
    pending: Option<std::thread::JoinHandle<Atlas>>,
    bake_allowed: bool,
    frame: u32,
    logged_on: Option<bool>,
}

fn atlas_texture(device: &wgpu::Device, label: &str, w: u32, h: u32, levels: u32, format: wgpu::TextureFormat) -> wgpu::Texture {
    device.create_texture(&wgpu::TextureDescriptor {
        label: Some(label),
        size: wgpu::Extent3d { width: w, height: h, depth_or_array_layers: 1 },
        mip_level_count: levels,
        sample_count: 1,
        dimension: wgpu::TextureDimension::D2,
        format,
        usage: wgpu::TextureUsages::TEXTURE_BINDING | wgpu::TextureUsages::COPY_DST,
        view_formats: &[],
    })
}

impl Lawn {
    pub fn layout_entries() -> [wgpu::BindGroupLayoutEntry; 6] {
        let tex = |binding: u32, sample_type| wgpu::BindGroupLayoutEntry {
            binding,
            visibility: wgpu::ShaderStages::FRAGMENT,
            ty: wgpu::BindingType::Texture {
                sample_type,
                view_dimension: wgpu::TextureViewDimension::D2,
                multisampled: false,
            },
            count: None,
        };
        [
            wgpu::BindGroupLayoutEntry {
                binding: 0,
                visibility: wgpu::ShaderStages::FRAGMENT,
                ty: wgpu::BindingType::Buffer {
                    ty: wgpu::BufferBindingType::Uniform,
                    has_dynamic_offset: false,
                    min_binding_size: wgpu::BufferSize::new(std::mem::size_of::<LawnParams>() as u64),
                },
                count: None,
            },
            tex(1, wgpu::TextureSampleType::Float { filterable: true }),
            tex(2, wgpu::TextureSampleType::Float { filterable: true }),
            tex(3, wgpu::TextureSampleType::Float { filterable: true }),
            wgpu::BindGroupLayoutEntry {
                binding: 4,
                visibility: wgpu::ShaderStages::FRAGMENT,
                ty: wgpu::BindingType::Sampler(wgpu::SamplerBindingType::Filtering),
                count: None,
            },
            tex(5, wgpu::TextureSampleType::Uint),
        ]
    }

    /// Resources and a 1x1 stand-in atlas; the real bake runs on a thread (unless `bake_now`
    /// is false, as in the pipeline tests) and is uploaded by the first `prepare` after it ends.
    pub fn new(device: &wgpu::Device, queue: &wgpu::Queue, bake_now: bool) -> Self {
        let layout = device.create_bind_group_layout(&wgpu::BindGroupLayoutDescriptor {
            label: Some("wgr_lawn_layout"),
            entries: &Self::layout_entries(),
        });
        let params = device.create_buffer(&wgpu::BufferDescriptor {
            label: Some("wgr_lawn_params"),
            size: std::mem::size_of::<LawnParams>() as u64,
            usage: wgpu::BufferUsages::UNIFORM | wgpu::BufferUsages::COPY_DST,
            mapped_at_creation: false,
        });
        queue.write_buffer(&params, 0, bytemuck::bytes_of(&LawnParams::default()));
        let earth_params = device.create_buffer(&wgpu::BufferDescriptor {
            label: Some("wgr_lawn_earth_params"),
            size: std::mem::size_of::<LawnParams>() as u64,
            usage: wgpu::BufferUsages::UNIFORM | wgpu::BufferUsages::COPY_DST,
            mapped_at_creation: false,
        });
        queue.write_buffer(&earth_params, 0, bytemuck::bytes_of(&LawnParams::default()));
        let sampler = device.create_sampler(&wgpu::SamplerDescriptor {
            label: Some("wgr_lawn_sampler"),
            address_mode_u: wgpu::AddressMode::ClampToEdge,
            address_mode_v: wgpu::AddressMode::ClampToEdge,
            mag_filter: wgpu::FilterMode::Linear,
            min_filter: wgpu::FilterMode::Linear,
            mipmap_filter: wgpu::MipmapFilterMode::Linear,
            ..Default::default()
        });
        let fmt = [wgpu::TextureFormat::Rg8Unorm, wgpu::TextureFormat::Rgba8Unorm, wgpu::TextureFormat::Rgba8Unorm];
        let textures: Vec<wgpu::Texture> =
            fmt.iter().map(|f| atlas_texture(device, "wgr_lawn_atlas_stub", 1, 1, 1, *f)).collect();
        for (t, f) in textures.iter().zip(fmt) {
            let bytes = if f == wgpu::TextureFormat::Rg8Unorm { 2 } else { 4 };
            queue.write_texture(
                wgpu::TexelCopyTextureInfo { texture: t, mip_level: 0, origin: wgpu::Origin3d::ZERO, aspect: wgpu::TextureAspect::All },
                &[0u8; 4][..bytes],
                wgpu::TexelCopyBufferLayout { offset: 0, bytes_per_row: Some(bytes as u32), rows_per_image: Some(1) },
                wgpu::Extent3d { width: 1, height: 1, depth_or_array_layers: 1 },
            );
        }
        let views = [0, 1, 2].map(|i| textures[i].create_view(&wgpu::TextureViewDescriptor::default()));
        let geo = device.create_texture(&wgpu::TextureDescriptor {
            label: Some("wgr_lawn_geo_stub"),
            size: wgpu::Extent3d { width: 1, height: 1, depth_or_array_layers: 1 },
            mip_level_count: 1,
            sample_count: 1,
            dimension: wgpu::TextureDimension::D2,
            format: wgpu::TextureFormat::R32Uint,
            usage: wgpu::TextureUsages::TEXTURE_BINDING | wgpu::TextureUsages::COPY_DST,
            view_formats: &[],
        });
        queue.write_texture(
            wgpu::TexelCopyTextureInfo { texture: &geo, mip_level: 0, origin: wgpu::Origin3d::ZERO, aspect: wgpu::TextureAspect::All },
            &[0u8; 4],
            wgpu::TexelCopyBufferLayout { offset: 0, bytes_per_row: Some(4), rows_per_image: Some(1) },
            wgpu::Extent3d { width: 1, height: 1, depth_or_array_layers: 1 },
        );
        let dummy_geo = geo.create_view(&wgpu::TextureViewDescriptor::default());
        let bind = Self::make_bind(device, &layout, &params, &views, &sampler, &dummy_geo);
        let shape = LawnShape::from_env();
        // (the bake starts the first time the layer is switched on: prepare)
        let pending = None;
        Lawn {
            shape,
            layout,
            params,
            earth_params,
            atlas_gen: 1,
            sampler,
            views,
            _textures: textures,
            dummy_geo,
            bind,
            bound_geo: u64::MAX,
            levels: 1,
            mean_albedo: [0.060, 0.080, 0.028],
            baked: false,
            pending,
            bake_allowed: bake_now,
            frame: 0,
            logged_on: None,
        }
    }

    fn make_bind(
        device: &wgpu::Device,
        layout: &wgpu::BindGroupLayout,
        params: &wgpu::Buffer,
        views: &[wgpu::TextureView; 3],
        sampler: &wgpu::Sampler,
        geo: &wgpu::TextureView,
    ) -> wgpu::BindGroup {
        device.create_bind_group(&wgpu::BindGroupDescriptor {
            label: Some("wgr_lawn_bind"),
            layout,
            entries: &[
                wgpu::BindGroupEntry { binding: 0, resource: params.as_entire_binding() },
                wgpu::BindGroupEntry { binding: 1, resource: wgpu::BindingResource::TextureView(&views[0]) },
                wgpu::BindGroupEntry { binding: 2, resource: wgpu::BindingResource::TextureView(&views[1]) },
                wgpu::BindGroupEntry { binding: 3, resource: wgpu::BindingResource::TextureView(&views[2]) },
                wgpu::BindGroupEntry { binding: 4, resource: wgpu::BindingResource::Sampler(sampler) },
                wgpu::BindGroupEntry { binding: 5, resource: wgpu::BindingResource::TextureView(geo) },
            ],
        })
    }

    pub fn layout(&self) -> &wgpu::BindGroupLayout {
        &self.layout
    }

    pub fn bind(&self) -> &wgpu::BindGroup {
        &self.bind
    }

    /// A stand-in for the Whole World ground's bindings (all zero: the layer reads as off).
    pub fn earth_stub(device: &wgpu::Device) -> LawnEarthBind {
        let params = device.create_buffer(&wgpu::BufferDescriptor {
            label: Some("wgr_lawn_earth_stub"),
            size: std::mem::size_of::<LawnParams>() as u64,
            usage: wgpu::BufferUsages::UNIFORM | wgpu::BufferUsages::COPY_DST,
            mapped_at_creation: false,
        });
        let fmt = [wgpu::TextureFormat::Rg8Unorm, wgpu::TextureFormat::Rgba8Unorm, wgpu::TextureFormat::Rgba8Unorm];
        let views = fmt.map(|f| atlas_texture(device, "wgr_lawn_earth_stub", 1, 1, 1, f).create_view(&Default::default()));
        let sampler = device.create_sampler(&wgpu::SamplerDescriptor {
            label: Some("wgr_lawn_earth_stub"),
            mag_filter: wgpu::FilterMode::Linear,
            min_filter: wgpu::FilterMode::Linear,
            ..Default::default()
        });
        LawnEarthBind { params, views, sampler, generation: 0 }
    }

    /// The Whole World ground's binding of the layer (gfx3d ConformGroup).
    pub fn earth_bind(&self) -> LawnEarthBind {
        LawnEarthBind {
            params: self.earth_params.clone(),
            views: self.views.clone(),
            sampler: self.sampler.clone(),
            generation: self.atlas_gen,
        }
    }

    /// The real atlas is resident (the bake has finished and been uploaded).
    pub fn baked(&self) -> bool {
        self.baked
    }

    fn upload(&mut self, device: &wgpu::Device, queue: &wgpu::Queue, atlas: &Atlas) {
        let levels = atlas.levels.len() as u32;
        let (w, h) = (atlas.levels[0].w, atlas.levels[0].h);
        let fmt = [wgpu::TextureFormat::Rg8Unorm, wgpu::TextureFormat::Rgba8Unorm, wgpu::TextureFormat::Rgba8Unorm];
        let names = ["wgr_lawn_height_cover", "wgr_lawn_albedo_ao", "wgr_lawn_normal_spread"];
        let textures: Vec<wgpu::Texture> =
            (0..3).map(|i| atlas_texture(device, names[i], w, h, levels, fmt[i])).collect();
        for (k, l) in atlas.levels.iter().enumerate() {
            for (i, (data, bpp)) in [(&l.hc, 2u32), (&l.alb, 4), (&l.nrm, 4)].into_iter().enumerate() {
                queue.write_texture(
                    wgpu::TexelCopyTextureInfo {
                        texture: &textures[i],
                        mip_level: k as u32,
                        origin: wgpu::Origin3d::ZERO,
                        aspect: wgpu::TextureAspect::All,
                    },
                    data,
                    wgpu::TexelCopyBufferLayout { offset: 0, bytes_per_row: Some(l.w * bpp), rows_per_image: Some(l.h) },
                    wgpu::Extent3d { width: l.w, height: l.h, depth_or_array_layers: 1 },
                );
            }
        }
        self.views = [0, 1, 2].map(|i| textures[i].create_view(&wgpu::TextureViewDescriptor::default()));
        self._textures = textures;
        self.levels = levels;
        self.mean_albedo = atlas.mean_albedo;
        self.baked = true;
        self.atlas_gen += 1;
        self.bound_geo = u64::MAX; // rebind with the real atlas
    }

    /// Per frame, before the terrain draws: finish the bake if it is done, rebind on a new
    /// geography, and write this frame's numbers. Returns log lines for the renderer's log.
    pub fn prepare(&mut self, device: &wgpu::Device, queue: &wgpu::Queue, inputs: Option<&LawnInputs>,
                   earth: Option<&LawnInputs>) -> Vec<String> {
        let mut log = Vec::new();
        if (on_now() || earth_on_now()) && self.bake_allowed && !self.baked && self.pending.is_none() {
            let s = self.shape;
            self.pending = std::thread::Builder::new()
                .name("wgr-lawn-bake".into())
                .spawn(move || bake::bake_cached(&s))
                .ok();
            log.push("Wgpu lawn: switched on, baking the atlas (or reading it from the cache)".into());
        }
        if self.pending.as_ref().is_some_and(|h| h.is_finished()) {
            let t0 = std::time::Instant::now();
            match self.pending.take().map(|h| h.join()) {
                Some(Ok(atlas)) => {
                    self.upload(device, queue, &atlas);
                    log.push(format!(
                        "Wgpu lawn: atlas {}x{} ({} levels, {} views of {} texels), {} in {:.0} ms, uploaded in {:.0} ms; \
                         blades {} up to {:.2} m in a {:.2} m tile, coverage from above {:.0}%, mean colour {:?}",
                        atlas.levels[0].w, atlas.levels[0].h, atlas.levels.len(), AZIMUTHS * SLOPES, RES,
                        if atlas.from_cache { "read from the cache" } else { "baked" },
                        atlas.bake_ms, t0.elapsed().as_secs_f64() * 1000.0, atlas.blades, self.shape.height,
                        self.shape.tile, atlas.top_cover * 100.0, atlas.mean_albedo
                    ));
                }
                _ => log.push("Wgpu lawn: the bake thread failed; the layer stays off".into()),
            }
        }
        // the island ground's layer and the Whole World ground's switch apart (EARTH-LAWN: WGR_EARTH_LAWN)
        let on = on_now() && self.baked && inputs.is_some_and(|i| i.enabled);
        let on_earth = earth_on_now() && self.baked && earth.is_some_and(|i| i.enabled);
        if self.logged_on != Some(on || on_earth) {
            self.logged_on = Some(on || on_earth);
            log.push(format!("Wgpu lawn: layer {} (island {}, Earth {}; WGR_LAWN={:?}, WGR_EARTH_LAWN={:?}, baked {})",
                if on || on_earth { "ON" } else { "off" }, on, on_earth, std::env::var("WGR_LAWN").unwrap_or_default(),
                std::env::var("WGR_EARTH_LAWN").unwrap_or_default(), self.baked));
        }
        if let Some(i) = inputs {
            if i.geography_gen != self.bound_geo {
                self.bound_geo = i.geography_gen;
                self.bind = Self::make_bind(device, &self.layout, &self.params, &self.views, &self.sampler, &i.geography);
            }
        } else if self.bound_geo != u64::MAX - 1 {
            self.bound_geo = u64::MAX - 1;
            self.bind = Self::make_bind(device, &self.layout, &self.params, &self.views, &self.sampler, &self.dummy_geo);
        }
        self.frame = self.frame.wrapping_add(1);
        let p = self.params_for(inputs, on);
        queue.write_buffer(&self.params, 0, bytemuck::bytes_of(&p));
        let pe = self.params_for(earth, on_earth);
        queue.write_buffer(&self.earth_params, 0, bytemuck::bytes_of(&pe));
        log
    }

    fn params_for(&self, inputs: Option<&LawnInputs>, on: bool) -> LawnParams {
        let s = &self.shape;
        match inputs {
            Some(i) => LawnParams {
                a: [s.height, s.tile, AZIMUTHS as f32, SLOPES as f32],
                b: [RES as f32, GUTTER as f32, self.levels as f32, if on && i.enabled { 1.0 } else { 0.0 }],
                c: [SLOPE_MIN, SLOPE_MAX, i.start, i.band.max(0.5)],
                d: [i.fade_end.max(i.start + 1.0), env_f32("WGR_LAWN_GAIN", 1.7, 0.0, 4.0), s.patch_low, (self.frame % 4096) as f32],
                wind: i.wind,
                wind_advection: i.wind_advection,
                wind_flutter: i.wind_flutter,
                grass: i.grass,
                // .y the mid ring's clump speckle on the layer (lawn.wgsl lawn_clumps), WGR_LAWN_CLUMPS; .z how much of
                // the baked shading (self-shadow, AO, blade normals) the lighting takes, WGR_LAWN_SHADE
                grass2: [i.grass2[0], env_f32("WGR_LAWN_CLUMPS", 1.0, 0.0, 2.0), env_f32("WGR_LAWN_SHADE", 0.5, 0.0, 1.0), 0.0],
                tint: [self.mean_albedo[0], self.mean_albedo[1], self.mean_albedo[2], env_f32("WGR_LAWN_TINT", 1.0, 0.0, 1.0)],
                palette: i.palette,
                dry: [i.dry[0], i.dry[1], env_f32("WGR_LAWN_FLECKS", 0.6, 0.0, 1.0), 0.0],
            },
            None => LawnParams::default(),
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn params_are_a_whole_number_of_vec4s_and_match_the_shader() {
        assert_eq!(std::mem::size_of::<LawnParams>() % 16, 0);
        let src = include_str!("lawn.wgsl");
        let start = src.find("struct LawnParams {").unwrap();
        let body = &src[start..start + src[start..].find("};").unwrap()];
        assert_eq!(body.matches(": vec4<f32>").count(), std::mem::size_of::<LawnParams>() / 16);
    }

    // The terrain shader composes and validates with the layer and without it, inside and outside
    // the whole world (tests always set WHOLE_WORLD and LAWN: compose the island game's variants
    // too), and only the lawn variant binds group 4 -- the island game without WGR_LAWN keeps the
    // layout it had.
    #[test]
    fn terrain_composes_with_and_without_the_lawn() {
        use naga_oil::compose::NagaModuleDescriptor;
        for lawn in [false, true] {
            for whole_world in [false, true] {
                let mut composer = crate::shaders::build_composer();
                let mut defs = crate::shaders::shader_defs();
                if !lawn {
                    defs.remove("LAWN");
                }
                if !whole_world {
                    defs.remove("WHOLE_WORLD");
                }
                let module = composer
                    .make_naga_module(NagaModuleDescriptor {
                        source: include_str!("../terrain/terrain.wgsl"),
                        file_path: "terrain/terrain.wgsl",
                        shader_defs: defs,
                        ..Default::default()
                    })
                    .unwrap_or_else(|e| panic!("lawn={lawn} whole_world={whole_world}: {}", e.emit_to_string(&composer)));
                naga::valid::Validator::new(naga::valid::ValidationFlags::all(), naga::valid::Capabilities::all())
                    .validate(&module)
                    .unwrap_or_else(|e| panic!("lawn={lawn} whole_world={whole_world}: {e:?}"));
                let group4 = module.global_variables.iter().any(|(_, g)| g.binding.as_ref().is_some_and(|b| b.group == 4));
                assert_eq!(group4, lawn, "group 4 must exist exactly when the lawn is compiled");
                // LAWN-FOLD: terrain/mod.rs passes lawn_live exactly when the layer is compiled in
                let live = module.overrides.iter().any(|(_, o)| o.name.as_deref() == Some("lawn_live"));
                assert_eq!(live, lawn, "lawn_live exists exactly under LAWN");
            }
        }
    }

    // The Whole World ground's variant (EARTH_LAWN, never on in the pipeline tests: earth_compiled) composes
    // and validates, binds the layer at group 4 bindings 9..13 -- the ones gfx3d ConformGroup::with_lawn fills
    // -- and is absent without the define.
    #[test]
    fn whole_world_ground_composes_with_the_lawn() {
        use naga_oil::compose::{NagaModuleDescriptor, ShaderDefValue};
        for earth in [false, true] {
            let mut composer = crate::shaders::build_composer();
            let mut defs = crate::shaders::shader_defs();
            assert!(defs.contains_key("WHOLE_WORLD") && defs.contains_key("LAWN"));
            assert!(!defs.contains_key("EARTH_LAWN"), "tests must not compile the Earth lawn into the object pipelines");
            if earth {
                defs.insert("EARTH_LAWN".to_string(), ShaderDefValue::Bool(true));
            }
            let module = composer
                .make_naga_module(NagaModuleDescriptor {
                    source: crate::shaders::shader3d_source(),
                    file_path: "gfx3d/shader3d.wgsl",
                    shader_defs: defs,
                    ..Default::default()
                })
                .unwrap_or_else(|e| panic!("EARTH_LAWN={earth}: {}", e.emit_to_string(&composer)));
            naga::valid::Validator::new(naga::valid::ValidationFlags::all(), naga::valid::Capabilities::all())
                .validate(&module)
                .unwrap_or_else(|e| panic!("EARTH_LAWN={earth}: {e:?}"));
            let mut lawn: Vec<u32> = module
                .global_variables
                .iter()
                .filter_map(|(_, g)| g.binding.as_ref().filter(|b| b.group == 4 && b.binding >= 9).map(|b| b.binding))
                .collect();
            lawn.sort();
            assert_eq!(lawn, if earth { vec![9, 10, 11, 12, 13] } else { vec![] });
        }
    }

    #[test]
    fn the_shader_frame_dirs_are_the_bakes() {
        // lawn.wgsl lawn_frame_dir and bake.rs frame_dir: one formula, written twice
        let src = include_str!("lawn.wgsl");
        assert!(src.contains("let s = slopes.x * pow(slopes.y / slopes.x, cell.y / (n.y - 1.0));"));
        assert!(src.contains("let az = cell.x / n.x * 6.2831853;"));
        let f = bake::frame_dir([4.0, 0.0]);
        assert!(f.z > 0.0 && f.x.abs() < 1e-4, "azimuth 4 of 16 is +z: {f:?}");
    }

    #[test]
    fn atlas_views_tile_the_atlas_in_whole_blocks() {
        assert!(AZIMUTHS.is_multiple_of(4) && SLOPES.is_multiple_of(4) && RES > 2 * GUTTER);
        // every mip down to the last keeps a view a whole number of texels
        let levels = bake::level_count(RES);
        assert_eq!(RES % (1 << (levels - 1)), 0);
    }
}
