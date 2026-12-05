// SPDX-License-Identifier: GPL-3.0-or-later
// Portions ported from SmartImposter (c) 2026 SamG-Coder, MIT; see THIRD_PARTY_NOTICES.md (section 1.11).
//
// EARTH-CITIES (WGR_EARTH_CITIES=1, Whole World only, default off): procedural towns on the Earth ground, after
// SmartImposter PR 12's city plan (plan.rs). Step 1, the proof: the streets drawn on the ground by the terrain
// shader from the same hash plan (gfx3d shader3d.wgsl, EARTH_CITIES), only where ESA WorldCover says there is a
// town. The engine (EarthCities.cpp) samples WorldCover round the camera into a mask and hands it here
// (wgr_earth_city_mask); this uploads it for the shader and works out the plan's lots on a thread of its own
// (the buildings of step 2 will stand on them), counting the time each stage takes (wgr_earth_city_stats).
//
// The mask (RGBA8, one texel `texel19` zoom-19 tiles from the zoom-19 corner `origin19`, row 0 north):
//   R  built-up (WorldCover class 50) here, 0 / 255
//   G  the built-up share over ~600 m round it   (the town's fabric: streets run where it is high enough)
//   B  the built-up share over ~3 km round it    (how big the town is: only a city's core zones as towers)
//   A  255 dry land, 128 water or wetland, 0 not known yet (WorldCover not fetched)
pub mod plan;

use std::sync::atomic::{AtomicU64, Ordering};
use std::sync::{Arc, Mutex};

/// The switch: WGR_EARTH_CITIES=1 in a whole-world process. Never in tests (they compose the variant themselves),
/// and read once: the shader variant is compiled with it (EARTH_CITIES), so off is the shader as it was.
pub fn compiled() -> bool {
    !cfg!(test)
        && std::env::var("POSEIDON_WHOLE_WORLD").as_deref() == Ok("1")
        && std::env::var("WGR_EARTH_CITIES").as_deref() == Ok("1")
}

/// The shader's numbers (shader3d.wgsl EarthCityParams), 32 bytes.
#[repr(C)]
#[derive(Clone, Copy, bytemuck::Pod, bytemuck::Zeroable, Default, Debug)]
pub struct EarthCityParams {
    /// origin19 x, y (whole tiles), texel19, the mask's side in texels
    pub win: [f32; 4],
    /// x: 1 when a mask is bound; y: WGR_EARTH_CITIES_DEBUG (1 = show the mask); z: street opacity; w: unused
    pub opt: [f32; 4],
}

/// The CPU copy of a mask.
#[derive(Clone, Default)]
pub struct CityMask {
    pub origin19: [f64; 2],
    pub texel19: f64,
    pub w: u32,
    pub h: u32,
    pub rgba: Vec<u8>,
}

impl CityMask {
    fn texel(&self, p19: [f64; 2]) -> Option<&[u8]> {
        let u = ((p19[0] - self.origin19[0]) / self.texel19).floor();
        let v = ((p19[1] - self.origin19[1]) / self.texel19).floor();
        if u < 0.0 || v < 0.0 || u >= self.w as f64 || v >= self.h as f64 {
            return None;
        }
        let k = (v as usize * self.w as usize + u as usize) * 4;
        Some(&self.rgba[k..k + 4])
    }
    /// What the mask says round a zoom-19 point (nearest texel).
    pub fn cover(&self, p19: [f64; 2]) -> Option<plan::Cover> {
        self.texel(p19).map(|t| plan::Cover { near: t[1] as f64 / 255.0, wide: t[2] as f64 / 255.0, land: t[3] == 255 })
    }
    /// Is a zoom-19 point built-up dry land?
    pub fn built(&self, p19: [f64; 2]) -> bool {
        self.texel(p19).is_some_and(|t| t[0] > 127 && t[3] == 255)
    }
}

// ---- the plan stage's counters (SmartImposter's CITY_NS): thread time per stage, and what it made

/// Stages: 0 the whole plan, 1 blocks (enumerate + zone), 2 lots (block_lots), 3 the upload (main thread).
pub static CITY_NS: [AtomicU64; 4] = [const { AtomicU64::new(0) }; 4];
/// Counts: 0 plans run, 1 blocks in town, 2 lots, 3 the last plan's blocks, 4 the last plan's lots, 5 zone 0..3
/// of the last plan packed 16 bits each.
pub static CITY_COUNT: [AtomicU64; 6] = [const { AtomicU64::new(0) }; 6];
struct Timer(usize, std::time::Instant);
impl Drop for Timer {
    fn drop(&mut self) {
        CITY_NS[self.0].fetch_add(self.1.elapsed().as_nanos() as u64, Ordering::Relaxed);
    }
}

/// The lots of the plan over a mask (the buildings of step 2 will be drawn from them).
pub fn plan_lots(mask: &CityMask) -> Vec<plan::Lot> {
    let _t = Timer(0, std::time::Instant::now());
    let mut lots = Vec::new();
    let (mut blocks, mut zones) = (0u64, [0u64; 4]);
    let lo = mask.origin19;
    let hi = [lo[0] + mask.w as f64 * mask.texel19, lo[1] + mask.h as f64 * mask.texel19];
    // the regions the window touches
    let (r0, r1) = (plan::Region::at(lo), plan::Region::at([hi[0] - 1e-6, hi[1] - 1e-6]));
    let mut block_ns = 0u64;
    let mut lot_ns = 0u64;
    for rx in r0.rx..=r1.rx {
        for ry in r0.ry..=r1.ry {
            let r = plan::Region::new(rx, ry);
            // the window's corners in this region's plan (the warp is under 70 m: 120 m of slack)
            let (ax, ay) = r.to_plane(lo);
            let (bx, by) = r.to_plane(hi);
            let (x0, x1) = (ax.min(bx) - 120.0, ax.max(bx) + 120.0);
            let (y0, y1) = (ay.min(by) - 120.0, ay.max(by) + 120.0);
            let (i0, i1) = ((x0 / plan::BX).floor() as i64 - 1, (x1 / plan::BX).ceil() as i64 + 1);
            let (j0, j1) = ((y0 / plan::BY).floor() as i64 - 1, (y1 / plan::BY).ceil() as i64 + 1);
            for i in i0..i1 {
                for j in j0..j1 {
                    let tb = std::time::Instant::now();
                    let (bx0, by0, w, h) = r.interior(i, j);
                    let (cx, cy) = plan::to_world(bx0 + w * 0.5, by0 + h * 0.5);
                    let c19 = r.to_z19(cx, cy);
                    // (a block belongs to the region its middle is in: none is planned twice)
                    if plan::Region::at(c19) != r {
                        block_ns += tb.elapsed().as_nanos() as u64;
                        continue;
                    }
                    let Some(cover) = mask.cover(c19) else {
                        block_ns += tb.elapsed().as_nanos() as u64;
                        continue;
                    };
                    if cover.near < plan::TOWN_LO || !cover.land {
                        block_ns += tb.elapsed().as_nanos() as u64;
                        continue;
                    }
                    let z = plan::zone(&r, i, j, cover);
                    blocks += 1;
                    zones[z as usize] += 1;
                    let tl = std::time::Instant::now();
                    block_ns += (tl - tb).as_nanos() as u64;
                    plan::block_lots(&r, i, j, z, &mut |x, y| {
                        let (wx, wy) = plan::to_world(x, y);
                        mask.built(r.to_z19(wx, wy))
                    }, &mut lots);
                    lot_ns += tl.elapsed().as_nanos() as u64;
                }
            }
        }
    }
    CITY_NS[1].fetch_add(block_ns, Ordering::Relaxed);
    CITY_NS[2].fetch_add(lot_ns, Ordering::Relaxed);
    CITY_COUNT[0].fetch_add(1, Ordering::Relaxed);
    CITY_COUNT[1].fetch_add(blocks, Ordering::Relaxed);
    CITY_COUNT[2].fetch_add(lots.len() as u64, Ordering::Relaxed);
    CITY_COUNT[3].store(blocks, Ordering::Relaxed);
    CITY_COUNT[4].store(lots.len() as u64, Ordering::Relaxed);
    CITY_COUNT[5].store(zones.iter().enumerate().fold(0u64, |a, (k, &n)| a | (n.min(0xFFFF) << (16 * k))), Ordering::Relaxed);
    lots
}

/// The counters for wgr_earth_city_stats: [plans, blocks, lots, last blocks, last lots, last zones (packed),
/// plan ms, blocks ms, lots ms, upload ms] (times summed since start).
pub fn stats() -> [f64; 10] {
    let c = |k: usize| CITY_COUNT[k].load(Ordering::Relaxed) as f64;
    let t = |k: usize| CITY_NS[k].load(Ordering::Relaxed) as f64 * 1e-6;
    [c(0), c(1), c(2), c(3), c(4), c(5), t(0), t(1), t(2), t(3)]
}

/// The town state the ground's draws bind (gfx3d ConformGroup, group 4 bindings 14 and 15), and the plan.
pub struct EarthCity {
    pub texture: wgpu::Texture,
    pub view: wgpu::TextureView,
    pub params: wgpu::Buffer,
    pub generation: u64,
    size: (u32, u32),
    /// the latest plan's lots, filled by its thread
    pub lots: Arc<Mutex<Vec<plan::Lot>>>,
    mask: Arc<CityMask>,
}

fn mask_texture(device: &wgpu::Device, w: u32, h: u32) -> wgpu::Texture {
    device.create_texture(&wgpu::TextureDescriptor {
        label: Some("wgr_earth_city_mask"),
        size: wgpu::Extent3d { width: w, height: h, depth_or_array_layers: 1 },
        mip_level_count: 1,
        sample_count: 1,
        dimension: wgpu::TextureDimension::D2,
        format: wgpu::TextureFormat::Rgba8Unorm,
        usage: wgpu::TextureUsages::TEXTURE_BINDING | wgpu::TextureUsages::COPY_DST,
        view_formats: &[],
    })
}

impl EarthCity {
    /// The 1 x 1 stand-in (opt.x = 0: the shader draws no town).
    pub fn new(device: &wgpu::Device) -> Self {
        let texture = mask_texture(device, 1, 1);
        let view = texture.create_view(&Default::default());
        let params = device.create_buffer(&wgpu::BufferDescriptor {
            label: Some("wgr_earth_city_params"),
            size: std::mem::size_of::<EarthCityParams>() as u64,
            usage: wgpu::BufferUsages::UNIFORM | wgpu::BufferUsages::COPY_DST,
            mapped_at_creation: false,
        });
        EarthCity { texture, view, params, generation: 1, size: (1, 1), lots: Default::default(), mask: Default::default() }
    }

    /// The group 4 layout entries (bindings 14, 15), for the conform group's layout.
    pub fn layout_entries() -> [wgpu::BindGroupLayoutEntry; 2] {
        [
            wgpu::BindGroupLayoutEntry {
                binding: 14,
                visibility: wgpu::ShaderStages::FRAGMENT,
                ty: wgpu::BindingType::Texture {
                    sample_type: wgpu::TextureSampleType::Float { filterable: false },
                    view_dimension: wgpu::TextureViewDimension::D2,
                    multisampled: false,
                },
                count: None,
            },
            wgpu::BindGroupLayoutEntry {
                binding: 15,
                visibility: wgpu::ShaderStages::FRAGMENT,
                ty: wgpu::BindingType::Buffer {
                    ty: wgpu::BufferBindingType::Uniform,
                    has_dynamic_offset: false,
                    min_binding_size: wgpu::BufferSize::new(std::mem::size_of::<EarthCityParams>() as u64),
                },
                count: None,
            },
        ]
    }

    pub fn bind_entries(&self) -> [wgpu::BindGroupEntry<'_>; 2] {
        [
            wgpu::BindGroupEntry { binding: 14, resource: wgpu::BindingResource::TextureView(&self.view) },
            wgpu::BindGroupEntry { binding: 15, resource: self.params.as_entire_binding() },
        ]
    }

    /// A new mask (EarthCities.cpp, main thread): upload it, and plan its lots on a thread. `w` 0 = none (off).
    pub fn set_mask(&mut self, device: &wgpu::Device, queue: &wgpu::Queue, mask: CityMask) {
        let t = std::time::Instant::now();
        let mut p = EarthCityParams::default();
        if mask.w > 0 && mask.h > 0 && mask.rgba.len() >= (mask.w * mask.h * 4) as usize {
            if self.size != (mask.w, mask.h) {
                self.texture = mask_texture(device, mask.w, mask.h);
                self.view = self.texture.create_view(&Default::default());
                self.size = (mask.w, mask.h);
                self.generation += 1;
            }
            queue.write_texture(
                wgpu::TexelCopyTextureInfo { texture: &self.texture, mip_level: 0, origin: wgpu::Origin3d::ZERO, aspect: wgpu::TextureAspect::All },
                &mask.rgba[..(mask.w * mask.h * 4) as usize],
                wgpu::TexelCopyBufferLayout { offset: 0, bytes_per_row: Some(mask.w * 4), rows_per_image: Some(mask.h) },
                wgpu::Extent3d { width: mask.w, height: mask.h, depth_or_array_layers: 1 },
            );
            let debug = std::env::var("WGR_EARTH_CITIES_DEBUG").ok().and_then(|v| v.trim().parse::<f32>().ok()).unwrap_or(0.0);
            let opacity = std::env::var("WGR_EARTH_CITIES_STREETS").ok().and_then(|v| v.trim().parse::<f32>().ok()).unwrap_or(1.0);
            p.win = [mask.origin19[0] as f32, mask.origin19[1] as f32, mask.texel19 as f32, mask.w as f32];
            p.opt = [1.0, debug, opacity.clamp(0.0, 1.0), 0.0];
            let mask = Arc::new(mask);
            self.mask = mask.clone();
            let lots = self.lots.clone();
            let _ = std::thread::Builder::new().name("wgr-earth-city-plan".into()).spawn(move || {
                let v = plan_lots(&mask);
                if let Ok(mut l) = lots.lock() {
                    *l = v;
                }
            });
        }
        queue.write_buffer(&self.params, 0, bytemuck::bytes_of(&p));
        CITY_NS[3].fetch_add(t.elapsed().as_nanos() as u64, Ordering::Relaxed);
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn town_mask() -> CityMask {
        // a 4 x 4 km town (built everywhere but a river) round Munich, the rest farmland
        let c = plan::z19(48.137, 11.575);
        let texel19 = 0.25;
        let n = 512u32;
        let origin19 = [(c[0] - 64.0).floor(), (c[1] - 64.0).floor()];
        let mut rgba = vec![0u8; (n * n * 4) as usize];
        for v in 0..n {
            for u in 0..n {
                let k = ((v * n + u) * 4) as usize;
                let (du, dv) = (u as i32 - 256, v as i32 - 256);
                let town = du.abs() < 160 && dv.abs() < 160;
                let river = (du - dv / 3).abs() < 3;
                rgba[k] = if town && !river { 255 } else { 0 };
                rgba[k + 1] = if town { 220 } else { 10 };
                rgba[k + 2] = if town { 120 } else { 20 };
                rgba[k + 3] = if river { 128 } else { 255 };
            }
        }
        CityMask { origin19, texel19, w: n, h: n, rgba }
    }

    #[test]
    fn a_town_gets_lots_and_the_fields_none() {
        let mask = town_mask();
        let lots = plan_lots(&mask);
        assert!(lots.len() > 500, "{} lots", lots.len());
        for l in &lots {
            // every lot stands on built-up land
            let r = plan::Region::at(mask.origin19);
            let (wx, wy) = plan::to_world(l.x, l.y);
            let p = r.to_z19(wx, wy);
            assert!(mask.built(p), "{l:?}");
        }
        // the same plan every time
        assert_eq!(lots, plan_lots(&mask));
    }

    #[test]
    fn the_params_are_32_bytes() {
        assert_eq!(std::mem::size_of::<EarthCityParams>(), 32);
    }

    // shader3d's town variant composes and validates (with and without the define), binds group 4 bindings 14
    // and 15 exactly when it is on, and mirrors the plan's numbers
    #[test]
    fn whole_world_ground_composes_with_the_towns() {
        use naga_oil::compose::{NagaModuleDescriptor, ShaderDefValue};
        for (whole_world, cities) in [(true, false), (true, true), (false, false)] {
            let mut composer = crate::shaders::build_composer();
            let mut defs = crate::shaders::shader_defs();
            assert!(!defs.contains_key("EARTH_CITIES"), "tests must not compile the towns into the object pipelines");
            if !whole_world {
                defs.remove("WHOLE_WORLD");
            }
            if cities {
                defs.insert("EARTH_CITIES".to_string(), ShaderDefValue::Bool(true));
            }
            let module = composer
                .make_naga_module(NagaModuleDescriptor {
                    source: crate::shaders::shader3d_source(),
                    file_path: "gfx3d/shader3d.wgsl",
                    shader_defs: defs,
                    ..Default::default()
                })
                .unwrap_or_else(|e| panic!("EARTH_CITIES={cities}: {}", e.emit_to_string(&composer)));
            naga::valid::Validator::new(naga::valid::ValidationFlags::all(), naga::valid::Capabilities::all())
                .validate(&module)
                .unwrap_or_else(|e| panic!("EARTH_CITIES={cities}: {e:?}"));
            let mut b: Vec<u32> = module
                .global_variables
                .iter()
                .filter_map(|(_, g)| g.binding.as_ref().filter(|b| b.group == 4 && b.binding >= 14).map(|b| b.binding))
                .collect();
            b.sort();
            assert_eq!(b, if cities { vec![14, 15] } else { vec![] });
        }
        let src = include_str!("../gfx3d/shader3d.wgsl");
        for needle in [
            "x = x * 0x7feb352du;",
            "x = x * 0x846ca68bu;",
            "0x9E3779B1u",
            "0x85EBCA6Bu",
            "0x27d4eb2fu",
            "const EC_BX: f32 = 128.0;",
            "const EC_BY: f32 = 104.0;",
            "const EC_REGION: f32 = 1024.0;",
            "const EC_TOWN_LO: f32 = 0.16;",
            "for (var k = 0; k < 5; k = k + 1)",
        ] {
            assert!(src.contains(needle), "shader3d.wgsl's town plan lost `{needle}` (plan.rs has it)");
        }
        assert_eq!(plan::WARP_STEPS, 5);
        assert_eq!(plan::TOWN_LO, 0.16);
    }
}
