// WGR_SI_BC: block-compressed FAR-FOREST-SI atlases. The block encoder (si_bcenc.wgsl, a WGSL port of
// SmartImposter's bcenc.comp, SamG-Coder/SmartImposter, MIT, rewritten), the block layout of the mip
// chain, and the disk cache of a species' encoded blocks (the warm-load path: no bake, no encode).

use super::si_impostor::{SiInfo, BC_CACHE_VERSION, BC_FORMATS};

/// One mip level of a BC atlas: its block grid and where its blocks start in the encoder's output
/// (rows padded to a multiple of 16 blocks = 256 bytes, copy_buffer_to_texture's row alignment).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct BcLevel {
    pub w: u32,
    pub h: u32,
    pub bx: u32,
    pub by: u32,
    pub row_blocks: u32,
    pub offset_blocks: u32,
}

#[derive(Clone, Debug)]
pub struct BcLevels {
    pub levels: Vec<BcLevel>,
    pub total_blocks: u32,
}

impl BcLevels {
    pub fn new(w: u32, h: u32, mips: u32) -> Self {
        let mut levels = Vec::new();
        let mut off = 0u32;
        for l in 0..mips {
            let (lw, lh) = ((w >> l).max(1), (h >> l).max(1));
            let (bx, by) = (lw.div_ceil(4), lh.div_ceil(4));
            let row_blocks = bx.div_ceil(16) * 16;
            levels.push(BcLevel { w: lw, h: lh, bx, by, row_blocks, offset_blocks: off });
            off += row_blocks * by;
        }
        BcLevels { levels, total_blocks: off }
    }

    pub fn of(info: &SiInfo) -> Self {
        let [w, h] = info.atlas_size();
        BcLevels::new(w, h, info.mips)
    }
}

#[repr(C)]
#[derive(Clone, Copy, bytemuck::Pod, bytemuck::Zeroable)]
struct BcParamsGpu {
    blocks: [u32; 2],
    row_blocks: u32,
    offset: u32,
}

/// The block encoder (si_bcenc.wgsl).
pub struct SiBcEncoder {
    pipeline: wgpu::ComputePipeline,
}

impl SiBcEncoder {
    pub fn new(device: &wgpu::Device, composer: &mut naga_oil::compose::Composer) -> Self {
        let module =
            crate::shaders::make_module(device, composer, "wgr_si_bcenc", include_str!("si_bcenc.wgsl"), "gfx3d/si_bcenc.wgsl");
        let pipeline = device.create_compute_pipeline(&wgpu::ComputePipelineDescriptor {
            label: Some("wgr_si_bcenc"),
            layout: None,
            module: &module,
            entry_point: Some("cs_encode"),
            compilation_options: Default::default(),
            cache: None,
        });
        SiBcEncoder { pipeline }
    }

    /// Record the encode of every level of the three source atlases (albedo Rgba8, nd Rgba16Float, vis
    /// Rgba8) into four block buffers laid out by `lv`: albedo, normal, depth + coverage, visibility.
    pub fn encode(
        &self,
        device: &wgpu::Device,
        enc: &mut wgpu::CommandEncoder,
        src: [&wgpu::Texture; 3],
        lv: &BcLevels,
    ) -> [wgpu::Buffer; 4] {
        use wgpu::util::DeviceExt;
        let size = lv.total_blocks as u64 * 16;
        let mk = |label| {
            device.create_buffer(&wgpu::BufferDescriptor {
                label: Some(label),
                size,
                usage: wgpu::BufferUsages::STORAGE | wgpu::BufferUsages::COPY_SRC,
                mapped_at_creation: false,
            })
        };
        let out = [mk("wgr_si_bc_albedo"), mk("wgr_si_bc_normal"), mk("wgr_si_bc_depth"), mk("wgr_si_bc_vis")];
        let layout = self.pipeline.get_bind_group_layout(0);
        for (l, level) in lv.levels.iter().enumerate() {
            let params = BcParamsGpu { blocks: [level.bx, level.by], row_blocks: level.row_blocks, offset: level.offset_blocks };
            let pbuf = device.create_buffer_init(&wgpu::util::BufferInitDescriptor {
                label: Some("wgr_si_bc_params"),
                contents: bytemuck::bytes_of(&params),
                usage: wgpu::BufferUsages::UNIFORM,
            });
            let view = |t: &wgpu::Texture| {
                t.create_view(&wgpu::TextureViewDescriptor { base_mip_level: l as u32, mip_level_count: Some(1), ..Default::default() })
            };
            let (va, vb, vc) = (view(src[0]), view(src[1]), view(src[2]));
            let bind = device.create_bind_group(&wgpu::BindGroupDescriptor {
                label: Some("wgr_si_bc_bind"),
                layout: &layout,
                entries: &[
                    wgpu::BindGroupEntry { binding: 0, resource: pbuf.as_entire_binding() },
                    wgpu::BindGroupEntry { binding: 1, resource: wgpu::BindingResource::TextureView(&va) },
                    wgpu::BindGroupEntry { binding: 2, resource: wgpu::BindingResource::TextureView(&vb) },
                    wgpu::BindGroupEntry { binding: 3, resource: wgpu::BindingResource::TextureView(&vc) },
                    wgpu::BindGroupEntry { binding: 4, resource: out[0].as_entire_binding() },
                    wgpu::BindGroupEntry { binding: 5, resource: out[1].as_entire_binding() },
                    wgpu::BindGroupEntry { binding: 6, resource: out[2].as_entire_binding() },
                    wgpu::BindGroupEntry { binding: 7, resource: out[3].as_entire_binding() },
                ],
            });
            let mut cp = enc.begin_compute_pass(&wgpu::ComputePassDescriptor { label: Some("wgr_si_bcenc"), timestamp_writes: None });
            cp.set_pipeline(&self.pipeline);
            cp.set_bind_group(0, &bind, &[]);
            cp.dispatch_workgroups(level.bx.div_ceil(8), level.by.div_ceil(8), 1);
        }
        out
    }
}

/// The four (empty) BC atlas textures of `lv`'s size.
pub fn bc_textures(device: &wgpu::Device, lv: &BcLevels) -> Vec<wgpu::Texture> {
    let l0 = lv.levels[0];
    ["wgr_si_bc_albedo", "wgr_si_bc_normal", "wgr_si_bc_depth", "wgr_si_bc_vis"]
        .iter()
        .zip(BC_FORMATS)
        .map(|(label, format)| {
            device.create_texture(&wgpu::TextureDescriptor {
                label: Some(label),
                size: wgpu::Extent3d { width: l0.w, height: l0.h, depth_or_array_layers: 1 },
                mip_level_count: lv.levels.len() as u32,
                sample_count: 1,
                dimension: wgpu::TextureDimension::D2,
                format,
                usage: wgpu::TextureUsages::TEXTURE_BINDING | wgpu::TextureUsages::COPY_DST,
                view_formats: &[],
            })
        })
        .collect()
}

/// Copy each level of the four block buffers into the BC textures.
pub fn copy_blocks_to_textures(enc: &mut wgpu::CommandEncoder, bufs: &[wgpu::Buffer; 4], tex: &[wgpu::Texture], lv: &BcLevels) {
    for (t, texture) in tex.iter().enumerate() {
        for (l, level) in lv.levels.iter().enumerate() {
            enc.copy_buffer_to_texture(
                wgpu::TexelCopyBufferInfo {
                    buffer: &bufs[t],
                    layout: wgpu::TexelCopyBufferLayout {
                        offset: level.offset_blocks as u64 * 16,
                        bytes_per_row: Some(level.row_blocks * 16),
                        rows_per_image: Some(level.by),
                    },
                },
                wgpu::TexelCopyTextureInfo {
                    texture,
                    mip_level: l as u32,
                    origin: wgpu::Origin3d::ZERO,
                    aspect: wgpu::TextureAspect::All,
                },
                wgpu::Extent3d { width: level.bx * 4, height: level.by * 4, depth_or_array_layers: 1 },
            );
        }
    }
}

/// Upload a cache file's tight blocks (`cache_decode`) into the BC textures.
pub fn write_blocks(queue: &wgpu::Queue, tex: &[wgpu::Texture], lv: &BcLevels, blocks: &[Vec<&[u8]>]) {
    for (t, texture) in tex.iter().enumerate() {
        for (l, level) in lv.levels.iter().enumerate() {
            queue.write_texture(
                wgpu::TexelCopyTextureInfo {
                    texture,
                    mip_level: l as u32,
                    origin: wgpu::Origin3d::ZERO,
                    aspect: wgpu::TextureAspect::All,
                },
                blocks[t][l],
                wgpu::TexelCopyBufferLayout { offset: 0, bytes_per_row: Some(level.bx * 16), rows_per_image: Some(level.by) },
                wgpu::Extent3d { width: level.bx * 4, height: level.by * 4, depth_or_array_layers: 1 },
            );
        }
    }
}

// ---------------------------------------------------------------- disk cache
// Header: magic, version, key (u64), frames, res x, res y, mips, square; then per texture per level the
// tightly packed blocks.
const CACHE_MAGIC: u32 = 0x4342_4953; // "SIBC"
const CACHE_HEADER: usize = 36;

pub fn cache_dir() -> Option<std::path::PathBuf> {
    if let Some(d) = std::env::var_os("WGR_SI_CACHE_DIR").filter(|d| !d.is_empty()) {
        return Some(d.into());
    }
    let base = std::env::var_os("LOCALAPPDATA")?;
    Some(std::path::Path::new(&base).join("OpenPoseidon").join("si-cache"))
}

pub fn cache_path(key: u64) -> Option<std::path::PathBuf> {
    Some(cache_dir()?.join(format!("{key:016x}.sibc")))
}

/// Serialise the four block buffers' readback (padded rows, layout `lv`) into the cache format.
pub fn cache_encode(key: u64, info: &SiInfo, lv: &BcLevels, padded: [&[u8]; 4]) -> Vec<u8> {
    let mut out = Vec::new();
    for v in [CACHE_MAGIC, BC_CACHE_VERSION] {
        out.extend_from_slice(&v.to_le_bytes());
    }
    out.extend_from_slice(&key.to_le_bytes());
    for v in [info.frames, info.res[0], info.res[1], info.mips, info.square] {
        out.extend_from_slice(&v.to_le_bytes());
    }
    for t in padded {
        for level in &lv.levels {
            for y in 0..level.by {
                let o = ((level.offset_blocks + y * level.row_blocks) * 16) as usize;
                out.extend_from_slice(&t[o..o + (level.bx * 16) as usize]);
            }
        }
    }
    out
}

/// The per-texture per-level tight block slices of a cache file, or None when it is not this key,
/// version and layout (a stale or truncated file is a miss, never a wrong atlas).
pub fn cache_decode<'a>(bytes: &'a [u8], key: u64, info: &SiInfo, lv: &BcLevels) -> Option<Vec<Vec<&'a [u8]>>> {
    if bytes.len() < CACHE_HEADER {
        return None;
    }
    let u32_at = |i: usize| u32::from_le_bytes(bytes[i..i + 4].try_into().unwrap());
    if u32_at(0) != CACHE_MAGIC || u32_at(4) != BC_CACHE_VERSION || u64::from_le_bytes(bytes[8..16].try_into().unwrap()) != key {
        return None;
    }
    let want = [info.frames, info.res[0], info.res[1], info.mips, info.square];
    if (0..5).any(|i| u32_at(16 + 4 * i) != want[i]) {
        return None;
    }
    let mut pos = CACHE_HEADER;
    let mut tex = Vec::new();
    for _ in 0..4 {
        let mut levels = Vec::new();
        for level in &lv.levels {
            let n = (level.bx * level.by * 16) as usize;
            levels.push(bytes.get(pos..pos + n)?);
            pos += n;
        }
        tex.push(levels);
    }
    (pos == bytes.len()).then_some(tex)
}

/// A stable 64-bit mixer for cache keys.
pub fn mix(h: u64, v: u64) -> u64 {
    let mut z = (h ^ v).wrapping_add(0x9e37_79b9_7f4a_7c15);
    z = (z ^ (z >> 30)).wrapping_mul(0xbf58_476d_1ce4_e5b9);
    z = (z ^ (z >> 27)).wrapping_mul(0x94d0_49bb_1331_11eb);
    z ^ (z >> 31)
}

// ---------------------------------------------------------------- tests
#[cfg(test)]
mod tests {
    use super::*;

    // CPU BC4 / BC1 decoders: the round-trip oracle.
    fn bc4_decode(b: &[u8]) -> [f32; 16] {
        let (e0, e1) = (b[0] as f32 / 255.0, b[1] as f32 / 255.0);
        let mut pal = [0.0f32; 8];
        pal[0] = e0;
        pal[1] = e1;
        if b[0] > b[1] {
            for k in 1..7 {
                pal[k + 1] = ((7 - k) as f32 * e0 + k as f32 * e1) / 7.0;
            }
        } else {
            for k in 1..5 {
                pal[k + 1] = ((5 - k) as f32 * e0 + k as f32 * e1) / 5.0;
            }
            pal[6] = 0.0;
            pal[7] = 1.0;
        }
        let bits = u64::from_le_bytes(b[0..8].try_into().unwrap()) >> 16;
        let mut o = [0.0; 16];
        for (i, v) in o.iter_mut().enumerate() {
            *v = pal[((bits >> (3 * i)) & 7) as usize];
        }
        o
    }
    fn bc1_decode(b: &[u8]) -> [[f32; 3]; 16] {
        let c = |p: u16| [(p >> 11) as f32 / 31.0, ((p >> 5) & 63) as f32 / 63.0, (p & 31) as f32 / 31.0];
        let (p0, p1) = (u16::from_le_bytes([b[0], b[1]]), u16::from_le_bytes([b[2], b[3]]));
        let (c0, c1) = (c(p0), c(p1));
        let mix3 = |a: [f32; 3], b: [f32; 3], wa: f32, wb: f32| [0, 1, 2].map(|i| (a[i] * wa + b[i] * wb) / (wa + wb));
        let pal = [c0, c1, mix3(c0, c1, 2.0, 1.0), mix3(c0, c1, 1.0, 2.0)];
        let idx = u32::from_le_bytes(b[4..8].try_into().unwrap());
        let mut o = [[0.0; 3]; 16];
        for (i, v) in o.iter_mut().enumerate() {
            *v = pal[((idx >> (2 * i)) & 3) as usize];
        }
        o
    }

    fn f16_bits(v: f32) -> u16 {
        // exact enough for the test's inputs: round-to-nearest f32 -> f16
        let b = v.to_bits();
        let s = ((b >> 16) & 0x8000) as u16;
        let e = ((b >> 23) & 0xff) as i32 - 127 + 15;
        let m = b & 0x7f_ffff;
        if e <= 0 {
            return s;
        }
        if e >= 31 {
            return s | 0x7bff;
        }
        let r = (m + 0x1000) >> 13;
        s | (((e as u32) << 10) + r) as u16
    }

    fn f16_val(h: u16) -> f32 {
        let (s, e, m) = ((h >> 15) & 1, ((h >> 10) & 31) as i32, (h & 1023) as f32);
        let v = if e == 0 { m / 1024.0 * 2f32.powi(-14) } else { (1.0 + m / 1024.0) * 2f32.powi(e - 15) };
        if s == 1 { -v } else { v }
    }

    fn psnr(sq_err: f64, n: usize) -> f64 {
        10.0 * (1.0 / (sq_err / n as f64).max(1e-12)).log10()
    }

    fn device() -> Option<(wgpu::Device, wgpu::Queue)> {
        let instance = wgpu::Instance::new(wgpu::InstanceDescriptor::new_without_display_handle_from_env());
        let adapter = pollster::block_on(instance.request_adapter(&wgpu::RequestAdapterOptions {
            power_preference: wgpu::PowerPreference::default(),
            compatible_surface: None,
            force_fallback_adapter: false,
            apply_limit_buckets: false,
        }))
        .ok()?;
        pollster::block_on(adapter.request_device(&wgpu::DeviceDescriptor {
            required_features: wgpu::Features::empty(),
            required_limits: adapter.limits(),
            ..Default::default()
        }))
        .ok()
    }

    #[test]
    fn levels_are_row_padded_and_cover_the_chain() {
        let lv = BcLevels::new(128, 96, 5);
        assert_eq!(lv.levels.len(), 5);
        assert_eq!((lv.levels[0].bx, lv.levels[0].by, lv.levels[0].row_blocks), (32, 24, 32));
        assert_eq!((lv.levels[4].w, lv.levels[4].h, lv.levels[4].bx, lv.levels[4].by), (8, 6, 2, 2));
        assert_eq!(lv.levels[4].row_blocks, 16);
        let last = lv.levels[4];
        assert_eq!(lv.total_blocks, last.offset_blocks + last.row_blocks * last.by);
    }

    #[test]
    fn cache_round_trips_and_rejects_a_stale_key() {
        let info = SiInfo {
            centre: [0.0; 3],
            radius: 1.0,
            bmin: [0.0; 3],
            bmax: [1.0; 3],
            frames: 4,
            square: 32,
            res: [32, 32],
            crop: [0, 0],
            mips: 3,
            ext: [1.0, 1.0],
        };
        let lv = BcLevels::of(&info);
        let buf: Vec<u8> = (0..lv.total_blocks as usize * 16).map(|i| (i * 7 % 251) as u8).collect();
        let file = cache_encode(42, &info, &lv, [&buf, &buf, &buf, &buf]);
        let dec = cache_decode(&file, 42, &info, &lv).expect("same key");
        let l1 = lv.levels[1];
        assert_eq!(dec[2][1][0..16], buf[(l1.offset_blocks * 16) as usize..(l1.offset_blocks * 16 + 16) as usize]);
        assert!(cache_decode(&file, 43, &info, &lv).is_none(), "another key");
        assert!(cache_decode(&file[..file.len() - 1], 42, &info, &lv).is_none(), "truncated");
    }

    // The encoder against a synthetic foliage-like atlas: smooth albedo with leaf-sized AO speckle, a
    // curved normal field, a depth ramp, a disc of coverage. Every channel's PSNR against the source
    // must clear its limit (albedo 30 dB, normal xy 36 dB, depth 36 dB, coverage 30 dB, visibility
    // 30 dB), over covered texels only.
    #[test]
    fn encoder_round_trip_clears_the_psnr_limits() {
        let Some((device, queue)) = device() else { return };
        if !device.features().contains(wgpu::Features::TEXTURE_COMPRESSION_BC) {
            // the encode itself needs no BC feature; the decode here is on the CPU
        }
        let (w, h) = (128u32, 128u32);
        let mut a = vec![0u8; (w * h * 4) as usize];
        let mut nd = vec![0u16; (w * h * 4) as usize];
        let mut vis = vec![0u8; (w * h * 4) as usize];
        let mut covered = vec![false; (w * h) as usize];
        let mut seed = 12345u32;
        let mut rnd = || {
            seed = seed.wrapping_mul(1664525).wrapping_add(1013904223);
            (seed >> 8) as f32 / (1u32 << 24) as f32
        };
        for y in 0..h {
            for x in 0..w {
                let i = (y * w + x) as usize;
                let (fx, fy) = (x as f32 / w as f32, y as f32 / h as f32);
                let (dx, dy) = (fx - 0.5, fy - 0.5);
                let cov = if dx * dx + dy * dy < 0.2 { 1.0 } else { 0.0 };
                covered[i] = cov > 0.0;
                if cov > 0.0 {
                    let speck = rnd() * 0.08;
                    let col = [0.25 + 0.3 * fx, 0.5 + 0.2 * fy + speck, 0.2 + 0.1 * (fx * 9.0).sin().abs()];
                    for c in 0..3 {
                        a[i * 4 + c] = (col[c].clamp(0.0, 1.0) * 255.0).round() as u8;
                    }
                    a[i * 4 + 3] = ((0.6 + 0.4 * fy + speck).clamp(0.0, 1.0) * 255.0).round() as u8;
                    nd[i * 4] = f16_bits(dx * 2.0);
                    nd[i * 4 + 1] = f16_bits(dy * 2.0);
                    nd[i * 4 + 2] = f16_bits((fx - fy) * 0.8);
                    nd[i * 4 + 3] = f16_bits(1.0);
                    let v = [0.3 + 0.5 * fy, 0.7 + 0.2 * fx, 0.5 + 0.2 * dx, 0.5 + 0.2 * dy];
                    for c in 0..4 {
                        vis[i * 4 + c] = (v[c] * 255.0).round() as u8;
                    }
                } else {
                    nd[i * 4 + 2] = f16_bits(-1.0);
                    vis[i * 4..i * 4 + 4].copy_from_slice(&[255, 128, 128, 128]);
                }
            }
        }
        let mk = |format, data: &[u8]| {
            use wgpu::util::DeviceExt;
            device.create_texture_with_data(
                &queue,
                &wgpu::TextureDescriptor {
                    label: None,
                    size: wgpu::Extent3d { width: w, height: h, depth_or_array_layers: 1 },
                    mip_level_count: 1,
                    sample_count: 1,
                    dimension: wgpu::TextureDimension::D2,
                    format,
                    usage: wgpu::TextureUsages::TEXTURE_BINDING,
                    view_formats: &[],
                },
                wgpu::util::TextureDataOrder::LayerMajor,
                data,
            )
        };
        let (ta, tn, tv) = (
            mk(wgpu::TextureFormat::Rgba8Unorm, &a),
            mk(wgpu::TextureFormat::Rgba16Float, bytemuck::cast_slice(&nd)),
            mk(wgpu::TextureFormat::Rgba8Unorm, &vis),
        );
        let mut composer = crate::shaders::build_composer();
        let encoder = SiBcEncoder::new(&device, &mut composer);
        let lv = BcLevels::new(w, h, 1);
        let mut enc = device.create_command_encoder(&Default::default());
        let out = encoder.encode(&device, &mut enc, [&ta, &tn, &tv], &lv);
        let staging: Vec<wgpu::Buffer> = out
            .iter()
            .map(|b| {
                let s = device.create_buffer(&wgpu::BufferDescriptor {
                    label: None,
                    size: b.size(),
                    usage: wgpu::BufferUsages::COPY_DST | wgpu::BufferUsages::MAP_READ,
                    mapped_at_creation: false,
                });
                enc.copy_buffer_to_buffer(b, 0, &s, 0, b.size());
                s
            })
            .collect();
        queue.submit([enc.finish()]);
        for s in &staging {
            s.slice(..).map_async(wgpu::MapMode::Read, |_| {});
        }
        device.poll(wgpu::PollType::wait_indefinitely()).unwrap();
        let blocks: Vec<Vec<u8>> = staging.iter().map(|s| s.slice(..).get_mapped_range().expect("mapped").to_vec()).collect();
        let l0 = lv.levels[0];
        let mut err = [0.0f64; 6]; // albedo rgb, ao, nx+ny, depth, coverage(all), vis
        let mut n = [0usize; 6];
        for by in 0..l0.by {
            for bx in 0..l0.bx {
                let o = ((l0.offset_blocks + by * l0.row_blocks + bx) * 16) as usize;
                let ao = bc4_decode(&blocks[0][o..o + 8]);
                let col = bc1_decode(&blocks[0][o + 8..o + 16]);
                let nx = bc4_decode(&blocks[1][o..o + 8]);
                let ny = bc4_decode(&blocks[1][o + 8..o + 16]);
                let dz = bc4_decode(&blocks[2][o..o + 8]);
                let cv = bc4_decode(&blocks[2][o + 8..o + 16]);
                let va = bc4_decode(&blocks[3][o..o + 8]);
                let vc = bc1_decode(&blocks[3][o + 8..o + 16]);
                for t in 0..16 {
                    let (x, y) = (bx * 4 + (t & 3) as u32, by * 4 + (t >> 2) as u32);
                    let i = (y * w + x) as usize;
                    let px = |c: usize| a[i * 4 + c] as f32 / 255.0;
                    let ndv = |c: usize| f16_val(nd[i * 4 + c]);
                    err[4] += ((cv[t] - ndv(3)) as f64).powi(2);
                    n[4] += 1;
                    if !covered[i] {
                        continue;
                    }
                    for c in 0..3 {
                        err[0] += ((col[t][c] - px(c)) as f64).powi(2);
                        n[0] += 1;
                    }
                    err[1] += ((ao[t] - px(3)) as f64).powi(2);
                    n[1] += 1;
                    err[2] += (((nx[t] - (ndv(0) * 0.5 + 0.5)) as f64).powi(2) + ((ny[t] - (ndv(1) * 0.5 + 0.5)) as f64).powi(2)) * 0.5;
                    n[2] += 1;
                    err[3] += ((dz[t] - (ndv(2) * 0.5 + 0.5)) as f64).powi(2);
                    n[3] += 1;
                    let v = |c: usize| vis[i * 4 + c] as f32 / 255.0;
                    err[5] += ((va[t] - v(0)) as f64).powi(2);
                    for c in 0..3 {
                        err[5] += ((vc[t][c] - v(c + 1)) as f64).powi(2);
                    }
                    n[5] += 4;
                }
            }
        }
        let names = ["albedo", "ao", "normal", "depth", "coverage", "visibility"];
        let limits = [30.0, 36.0, 36.0, 36.0, 30.0, 30.0];
        for k in 0..6 {
            let p = psnr(err[k], n[k]);
            eprintln!("[si-bc] {} PSNR {:.1} dB (limit {})", names[k], p, limits[k]);
            assert!(p >= limits[k], "{} PSNR {p:.1} dB under {}", names[k], limits[k]);
        }
    }
}
