//! WGR_SI_MARCH_BOUNDS: skip the impostor march's samples outside the box that holds everything a frame has.
//!
//! SmartImposter-WebGPU (SamG-Coder, MIT, a7097fd) `RESULTS-march.md` m05 / m17 and `tm_march.rs frame_bounds`:
//! 0.00 picture change against the unskipped march, depth reads -15 to -17 %, steps -21 to -24 %. Theirs decodes
//! the BC5 file on the CPU; ours bakes on the GPU, so `si_bounds.wgsl` reduces the baked depth + coverage atlas
//! per (frame, level) and the colour pass (gpu_driven.wgsl `si_frame_box`, `si_march_primary`) reads the table
//! through the bindless array (slot in the section's `layer_colour[3].x`, 0 = none = the full march).
//!
//! Exactness: the march's samples are unchanged, only samples that cannot be solid are not read (a sample is
//! solid only where a filtered read finds coverage over 0.02, and a filtered read is a blend of four texels, so
//! it needs a texel the table marks). The loop's state on entering is what the full loop has there. The tests
//! below mirror the table, the margins and the loop on the CPU against the full march.

use std::num::NonZeroU64;

use super::si_impostor::SiAtlas;

/// WGR_SI_MARCH_BOUNDS=1 (default off: the baked atlases are read back on the GPU only, so the bit-exactness
/// argument above has not been run against a picture on this machine).
pub fn wanted() -> bool {
    std::env::var("WGR_SI_MARCH_BOUNDS").is_ok_and(|v| v.trim() == "1")
}

#[repr(C)]
#[derive(Clone, Copy, bytemuck::Pod, bytemuck::Zeroable)]
struct ParamsGpu {
    frames: u32,
    res_x: u32,
    res_y: u32,
    mips: u32,
}

pub struct SiBounds {
    pipeline: wgpu::ComputePipeline,
    layout: wgpu::BindGroupLayout,
}

impl SiBounds {
    pub fn new(device: &wgpu::Device, composer: &mut naga_oil::compose::Composer) -> Self {
        let module =
            crate::shaders::make_module(device, composer, "wgr_si_bounds", include_str!("si_bounds.wgsl"), "gfx3d/si_bounds.wgsl");
        let layout = device.create_bind_group_layout(&wgpu::BindGroupLayoutDescriptor {
            label: Some("wgr_si_bounds_layout"),
            entries: &[
                wgpu::BindGroupLayoutEntry {
                    binding: 0,
                    visibility: wgpu::ShaderStages::COMPUTE,
                    ty: wgpu::BindingType::Buffer {
                        ty: wgpu::BufferBindingType::Uniform,
                        has_dynamic_offset: false,
                        min_binding_size: NonZeroU64::new(std::mem::size_of::<ParamsGpu>() as u64),
                    },
                    count: None,
                },
                wgpu::BindGroupLayoutEntry {
                    binding: 1,
                    visibility: wgpu::ShaderStages::COMPUTE,
                    ty: wgpu::BindingType::Texture {
                        sample_type: wgpu::TextureSampleType::Float { filterable: true },
                        view_dimension: wgpu::TextureViewDimension::D2,
                        multisampled: false,
                    },
                    count: None,
                },
                wgpu::BindGroupLayoutEntry {
                    binding: 2,
                    visibility: wgpu::ShaderStages::COMPUTE,
                    ty: wgpu::BindingType::StorageTexture {
                        access: wgpu::StorageTextureAccess::WriteOnly,
                        format: wgpu::TextureFormat::Rgba16Float,
                        view_dimension: wgpu::TextureViewDimension::D2,
                    },
                    count: None,
                },
            ],
        });
        let pl = device.create_pipeline_layout(&wgpu::PipelineLayoutDescriptor {
            label: Some("wgr_si_bounds_pl"),
            bind_group_layouts: &[Some(&layout)],
            immediate_size: 0,
        });
        let pipeline = device.create_compute_pipeline(&wgpu::ComputePipelineDescriptor {
            label: Some("wgr_si_bounds"),
            layout: Some(&pl),
            module: &module,
            entry_point: Some("cs_bounds"),
            compilation_options: Default::default(),
            cache: None,
        });
        SiBounds { pipeline, layout }
    }

    /// The bounds table of a BC atlas (None for the uncompressed atlases, which keep the full march). Submits its own
    /// pass: the atlas's blocks were submitted before it (the bake) or written to the queue (the cache), so the
    /// queue's order is the dependency.
    pub fn build(&self, device: &wgpu::Device, queue: &wgpu::Queue, atlas: &SiAtlas) -> Option<wgpu::TextureView> {
        if !atlas.bc || atlas.views.len() < 3 {
            return None;
        }
        let info = &atlas.info;
        let (frames, mips) = (info.frames, info.mips);
        let table = device.create_texture(&wgpu::TextureDescriptor {
            label: Some("wgr_si_bounds"),
            size: wgpu::Extent3d { width: 2 * frames * frames, height: mips, depth_or_array_layers: 1 },
            mip_level_count: 1,
            sample_count: 1,
            dimension: wgpu::TextureDimension::D2,
            format: wgpu::TextureFormat::Rgba16Float,
            usage: wgpu::TextureUsages::STORAGE_BINDING | wgpu::TextureUsages::TEXTURE_BINDING,
            view_formats: &[],
        });
        let view = table.create_view(&Default::default());
        let params = ParamsGpu { frames, res_x: info.res[0], res_y: info.res[1], mips };
        let ub = device.create_buffer(&wgpu::BufferDescriptor {
            label: Some("wgr_si_bounds_params"),
            size: std::mem::size_of::<ParamsGpu>() as u64,
            usage: wgpu::BufferUsages::UNIFORM | wgpu::BufferUsages::COPY_DST,
            mapped_at_creation: false,
        });
        queue.write_buffer(&ub, 0, bytemuck::bytes_of(&params));
        let bind = device.create_bind_group(&wgpu::BindGroupDescriptor {
            label: Some("wgr_si_bounds_bind"),
            layout: &self.layout,
            entries: &[
                wgpu::BindGroupEntry { binding: 0, resource: ub.as_entire_binding() },
                wgpu::BindGroupEntry { binding: 1, resource: wgpu::BindingResource::TextureView(&atlas.views[2]) },
                wgpu::BindGroupEntry { binding: 2, resource: wgpu::BindingResource::TextureView(&view) },
            ],
        });
        let mut enc = device.create_command_encoder(&wgpu::CommandEncoderDescriptor { label: Some("wgr_si_bounds") });
        {
            let mut cp = enc.begin_compute_pass(&wgpu::ComputePassDescriptor { label: Some("wgr_si_bounds"), timestamp_writes: None });
            cp.set_pipeline(&self.pipeline);
            cp.set_bind_group(0, &bind, &[]);
            cp.dispatch_workgroups(frames * frames, 1, mips);
        }
        queue.submit([enc.finish()]);
        Some(view)
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    const SHELL: f32 = 0.12;

    /// One frame at one level: rx x ry texels of coverage and height (0..255 levels), clamp-to-edge reads.
    struct Field {
        rx: i32,
        ry: i32,
        cover: Vec<f32>,
        height: Vec<u8>,
    }

    struct Lcg(u64);
    impl Lcg {
        fn next(&mut self) -> f32 {
            self.0 = self.0.wrapping_mul(6364136223846793005).wrapping_add(1442695040888963407);
            ((self.0 >> 40) as f32) / 16777216.0
        }
    }

    impl Field {
        fn random(rng: &mut Lcg) -> Field {
            let (rx, ry) = (16 + (rng.next() * 40.0) as i32, 16 + (rng.next() * 40.0) as i32);
            let mut cover = vec![0.0; (rx * ry) as usize];
            let mut height = vec![0u8; (rx * ry) as usize];
            // a few blobs of foliage with a smooth height, and uncovered texels holding arbitrary heights
            let blobs = 1 + (rng.next() * 4.0) as i32;
            for _ in 0..blobs {
                let (cx, cy, r) = (rng.next() * rx as f32, rng.next() * ry as f32, 2.0 + rng.next() * 9.0);
                let (h0, h1) = (rng.next() * 255.0, rng.next() * 255.0);
                for y in 0..ry {
                    for x in 0..rx {
                        let d = ((x as f32 - cx).powi(2) + (y as f32 - cy).powi(2)).sqrt();
                        if d < r {
                            let k = (y * rx + x) as usize;
                            cover[k] = (1.0 - d / r).max(0.0).min(1.0) * 0.9 + 0.1 * rng.next();
                            height[k] = (h0 + (h1 - h0) * d / r) as u8;
                        }
                    }
                }
            }
            for k in 0..cover.len() {
                if cover[k] == 0.0 {
                    height[k] = (rng.next() * 255.0) as u8; // garbage under no coverage: the bounds must not trust it
                } else if rng.next() < 0.05 {
                    cover[k] = 0.011 * rng.next(); // faint texels around the 0.01 mark
                }
            }
            Field { rx, ry, cover, height }
        }
        fn texel(&self, x: i32, y: i32) -> (f32, f32) {
            let (x, y) = (x.clamp(0, self.rx - 1), y.clamp(0, self.ry - 1));
            let k = (y * self.rx + x) as usize;
            (self.height[k] as f32 / 255.0 * 2.0 - 1.0, self.cover[k])
        }
        /// si_nd_at: the bilinear read at uv (clamped to the inset si_atlas_uv uses), 1 level, lod 0..=0.5 inset
        fn read(&self, uv: [f32; 2], inset_texels: f32) -> (f32, f32) {
            let p = |u: f32, r: i32| u.clamp(inset_texels / r as f32, 1.0 - inset_texels / r as f32) * r as f32 - 0.5;
            let (px, py) = (p(uv[0], self.rx), p(uv[1], self.ry));
            let (x0, y0) = (px.floor(), py.floor());
            let (fx, fy) = (px - x0, py - y0);
            let mut out = (0.0, 0.0);
            for (dx, dy, w) in [(0, 0, (1.0 - fx) * (1.0 - fy)), (1, 0, fx * (1.0 - fy)), (0, 1, (1.0 - fx) * fy), (1, 1, fx * fy)] {
                let t = self.texel(x0 as i32 + dx, y0 as i32 + dy);
                out.0 += t.0 * w;
                out.1 += t.1 * w;
            }
            out
        }
        fn solid(&self, s: [f32; 3], inset: f32) -> bool {
            if s[0] < 0.0 || s[0] > 1.0 || s[1] < 0.0 || s[1] > 1.0 {
                return false;
            }
            let (h, c) = self.read([s[0], s[1]], inset);
            c > 0.02 && s[2] <= h && s[2] >= h - SHELL
        }
        /// si_bounds.wgsl for this frame: (min x, min y, max x, max y, height min, height max) or None.
        fn table(&self) -> Option<[f32; 6]> {
            let (mut lo, mut hi) = ([i32::MAX; 2], [i32::MIN; 2]);
            let (mut zlo, mut zhi) = (255u32, 0u32);
            let mut any = false;
            for y in -1..=self.ry {
                for x in -1..=self.rx {
                    // the shader's ring is the atlas's: with one frame the ring is clamped reads of the edge
                    if x < 0 || y < 0 || x >= self.rx || y >= self.ry {
                        continue;
                    }
                    if self.texel(x, y).1 > 0.01 {
                        any = true;
                        lo = [lo[0].min(x), lo[1].min(y)];
                        hi = [hi[0].max(x), hi[1].max(y)];
                        for dy in -1..=1 {
                            for dx in -1..=1 {
                                let q = (self.height[((y + dy).clamp(0, self.ry - 1) * self.rx + (x + dx).clamp(0, self.rx - 1)) as usize]) as u32;
                                zlo = zlo.min(q);
                                zhi = zhi.max(q);
                            }
                        }
                    }
                }
            }
            any.then_some([lo[0] as f32, lo[1] as f32, hi[0] as f32, hi[1] as f32, zlo as f32, zhi as f32])
        }
    }

    /// gpu_driven.wgsl si_frame_box
    fn frame_box(t: [f32; 6], r: [f32; 2]) -> ([f32; 3], [f32; 3]) {
        let l = [t[0] - 1.0, t[1] - 1.0];
        let h = [t[2] + 2.0, t[3] + 2.0];
        let u_lo = |k: usize| if l[k] < 1.0 { 0.0 } else { l[k] / r[k] };
        let u_hi = |k: usize| if h[k] > r[k] - 1.0 { 1.0 } else { h[k] / r[k] };
        ([u_lo(0), u_lo(1), (t[4] - 2.0) / 255.0 * 2.0 - 1.0 - SHELL], [u_hi(0), u_hi(1), (t[5] + 2.0) / 255.0 * 2.0 - 1.0])
    }

    fn slab(a: f32, b: f32, lo: f32, hi: f32, t0: f32, t1: f32) -> [f32; 2] {
        if b.abs() < 1e-9 {
            let x = a + b * t0;
            return if x < lo || x > hi { [1e30, -1e30] } else { [t0, t1] };
        }
        let (ta, tb) = ((lo - a) / b, (hi - a) / b);
        [ta.min(tb), ta.max(tb)]
    }

    /// si_march_primary's loop; `bounds` = the skip. Returns the hit position (frame space) before the coverage test.
    fn march(f: &Field, a: [f32; 3], b: [f32; 3], t0: f32, t1: f32, bounds: Option<([f32; 3], [f32; 3])>, inset: f32, reads: &mut u32) -> Option<f32> {
        let span = b[2].abs() * (t1 - t0);
        let steps = ((span / (0.8 * SHELL)).ceil() as i32).clamp(6, 40);
        let dt = (t1 - t0) / steps as f32;
        let (mut i_first, mut i_last) = (0, steps);
        if let Some((lo, hi)) = bounds {
            let mut near = t0;
            let mut far = t1;
            for k in 0..3 {
                let s = slab(a[k], b[k], lo[k], hi[k], t0, t1);
                near = near.max(s[0]);
                far = far.min(s[1]);
            }
            if !(near <= far) {
                return None;
            }
            i_first = (((near - t0) / dt).floor() as i32 - 1).max(0);
            i_last = (((far - t0) / dt).ceil() as i32 + 1).min(steps);
        }
        let at = |t: f32| [a[0] + b[0] * t, a[1] + b[1] * t, a[2] + b[2] * t];
        let mut t_prev = t0 + dt * (i_first - 1).max(0) as f32;
        let mut inside = false;
        for i in i_first..=i_last {
            let t = t0 + dt * i as f32;
            *reads += 1;
            let s = f.solid(at(t), inset);
            if inside || i == 0 {
                inside = s;
                t_prev = t;
                continue;
            }
            if s {
                let (mut lo, mut hi) = (t_prev, t);
                for _ in 0..6 {
                    let mid = 0.5 * (lo + hi);
                    if f.solid(at(mid), inset) {
                        hi = mid;
                    } else {
                        lo = mid;
                    }
                }
                let sc = at(hi);
                if f.read([sc[0], sc[1]], inset).1 > 0.5 {
                    return Some(hi);
                }
                inside = true;
            }
            t_prev = t;
        }
        None
    }

    // The skip returns the full march's hit, bit for bit, on random fields and rays (rays that start outside, inside,
    // along an axis and across the frame's edge), with the clamp inset anywhere in the sampler's 0.35..0.71 texels.
    #[test]
    fn skipping_samples_outside_the_bounds_keeps_every_hit() {
        let mut rng = Lcg(0x5EED);
        let (mut hits, mut skipped, mut total) = (0, 0u32, 0u32);
        for _ in 0..900 {
            let f = Field::random(&mut rng);
            let table = f.table();
            let r = [f.rx as f32, f.ry as f32];
            for _ in 0..400 {
                let inset = 0.35 + 0.36 * rng.next();
                let a = [rng.next() * 1.6 - 0.3, rng.next() * 1.6 - 0.3, rng.next() * 2.4 - 1.2];
                let mut b = [rng.next() * 1.6 - 0.8, rng.next() * 1.6 - 0.8, rng.next() * 3.0 - 1.5];
                if rng.next() < 0.1 {
                    b[0] = 0.0;
                }
                if rng.next() < 0.1 {
                    b[2] = 0.0;
                }
                let (t0, t1) = (0.0, 0.5 + rng.next());
                let (mut full_reads, mut skip_reads) = (0, 0);
                let full = march(&f, a, b, t0, t1, None, inset, &mut full_reads);
                let skip = match table {
                    Some(t) => march(&f, a, b, t0, t1, Some(frame_box(t, r)), inset, &mut skip_reads),
                    None => {
                        skip_reads = 0;
                        None
                    }
                };
                assert_eq!(full.map(f32::to_bits), skip.map(f32::to_bits), "skip changed a hit");
                hits += full.is_some() as u32;
                total += full_reads;
                skipped += full_reads.saturating_sub(skip_reads);
            }
        }
        assert!(hits > 1000, "the fields must give the test hits to compare, got {hits}");
        assert!(skipped * 10 > total, "the skip must skip something: {skipped} of {total}");
    }

    #[test]
    fn the_bounds_compute_shader_validates() {
        let mut composer = crate::shaders::build_composer();
        let module = crate::shaders::compose_entry_with(&mut composer, "t", include_str!("si_bounds.wgsl"), "gfx3d/si_bounds.wgsl", &[]);
        let mut v = naga::valid::Validator::new(naga::valid::ValidationFlags::all(), naga::valid::Capabilities::all());
        v.validate(&module).expect("si_bounds validates");
    }
}
