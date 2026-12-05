use slotmap::{Key, KeyData, SlotMap};
use std::sync::{Arc, Mutex, OnceLock, atomic::{AtomicU64, Ordering}};

use crate::ffi::WgrSampler2D;
use crate::log::{LogSink, log_level};

// Experimental first-consumer work shift; eager group creation remains default
// until matched normal-renderer performance is accepted. Read once per process.
fn lazy_texture_bind_groups_enabled() -> bool {
    static ENABLED: OnceLock<bool> = OnceLock::new();
    *ENABLED.get_or_init(|| std::env::var("WGR_LAZY_TEXTURE_BIND_GROUPS").is_ok_and(|v| v == "1"))
}

slotmap::new_key_type! {
    struct TextureKey;
}

#[derive(Clone, Copy, PartialEq, Eq)]
pub enum TextureFormat {
    Rgba8,
    Bc1,
    Bc2,
    Bc3,
    // RFG-047 -- the DXGI-era block formats Enfusion content is authored in. All three
    // ride the SAME wgpu feature bit as BC1-BC3 (TEXTURE_COMPRESSION_BC), so an adapter
    // that can take a DXT texture can take these; `bc_supported` already gates them.
    Bc4,
    Bc5,
    Bc7,
}

impl TextureFormat {
    pub fn from_i32(v: i32) -> Option<Self> {
        match v {
            0 => Some(TextureFormat::Rgba8),
            1 => Some(TextureFormat::Bc1),
            2 => Some(TextureFormat::Bc2),
            3 => Some(TextureFormat::Bc3),
            4 => Some(TextureFormat::Bc4),
            5 => Some(TextureFormat::Bc5),
            6 => Some(TextureFormat::Bc7),
            _ => None,
        }
    }

    pub(crate) fn wgpu_format(self) -> wgpu::TextureFormat {
        match self {
            TextureFormat::Rgba8 => wgpu::TextureFormat::Rgba8Unorm,
            TextureFormat::Bc1 => wgpu::TextureFormat::Bc1RgbaUnorm,
            TextureFormat::Bc2 => wgpu::TextureFormat::Bc2RgbaUnorm,
            TextureFormat::Bc3 => wgpu::TextureFormat::Bc3RgbaUnorm,
            // Unorm, not UnormSrgb, and not Snorm: the C++ side hands these over for
            // Enfusion albedos (already treated as unorm by every other path here) and
            // for _NMO normal maps, whose x/y are stored 0..1 and unpacked in the
            // shader. Bc5RgUnorm samples as (r, g, 0, 1) -- there is no alpha to read,
            // which is exactly why decode_nohq needs the RG flag for these.
            TextureFormat::Bc4 => wgpu::TextureFormat::Bc4RUnorm,
            TextureFormat::Bc5 => wgpu::TextureFormat::Bc5RgUnorm,
            TextureFormat::Bc7 => wgpu::TextureFormat::Bc7RgbaUnorm,
        }
    }

    pub(crate) fn is_block_compressed(self) -> bool {
        !matches!(self, TextureFormat::Rgba8)
    }

    pub(crate) fn bytes_per_row(self, width: u32) -> u32 {
        match self {
            TextureFormat::Rgba8 => width * 4,
            TextureFormat::Bc1 | TextureFormat::Bc4 => width.div_ceil(4) * 8,
            TextureFormat::Bc2 | TextureFormat::Bc3 | TextureFormat::Bc5 | TextureFormat::Bc7 => {
                width.div_ceil(4) * 16
            }
        }
    }

    pub(crate) fn rows(self, height: u32) -> u32 {
        if self.is_block_compressed() {
            height.div_ceil(4)
        } else {
            height
        }
    }

    pub(crate) fn expected_len(self, width: u32, height: u32) -> u32 {
        self.bytes_per_row(width) * self.rows(height)
    }
}

pub struct TextureData<'a> {
    pub width: u32,
    pub height: u32,
    pub format: TextureFormat,
    /// Mip levels present in `bytes`, tightly packed coarsest-last; level i is
    /// (max(1, width>>i), max(1, height>>i)).
    pub mip_count: u32,
    /// Generate the rest of the chain from level 0 with a box filter (RGBA8,
    /// mip_count 1 only).
    pub gen_mips: bool,
    pub bytes: &'a [u8],
}

pub struct Texture2D {
    texture: wgpu::Texture,
    pub view: wgpu::TextureView,
    // Single-texture group used by the shadow-depth pass (per-caster alpha cutout).
    bind_group: OnceLock<wgpu::BindGroup>,
    // Dense index into the bindless object-texture array (0 = white fallback). Read
    // per-instance by the lit-mesh + prepass fragment shaders. Assigned by
    // SharedTextures on create, freed on destroy.
    pub slot: u32,
    // Exact payload size of every allocated mip level. Driver alignment and
    // metadata are deliberately excluded: WebGPU does not expose them, so this
    // is the portable lower bound used by residency diagnostics.
    resident_bytes: u64,
    // FAR-FOREST-SI disk cache: a hash of what the upload held (dims and sampled bytes), 0 = unknown.
    pub content: u64,
}

/// A cheap content hash of an upload: dims, mips and every 16th 8-byte word of the payload.
fn upload_content_hash(tex: &TextureData) -> u64 {
    let mut h = 0xcbf2_9ce4_8422_2325u64 ^ (u64::from(tex.width) << 32 | u64::from(tex.height));
    h = (h ^ u64::from(tex.mip_count)).wrapping_mul(0x100_0000_01b3);
    h = (h ^ tex.bytes.len() as u64).wrapping_mul(0x100_0000_01b3);
    for c in tex.bytes.chunks_exact(8).step_by(16) {
        h = (h.rotate_left(5) ^ u64::from_le_bytes(c.try_into().unwrap())).wrapping_mul(0x51_7cc1_b727_220a_95);
    }
    h | 1
}

// Handle 0 is reserved for the white fallback; slotmap versions start at 1, so a
// real key never encodes to 0.
struct TextureRegistry {
    map: SlotMap<TextureKey, Texture2D>,
    // Textures that arrived through the ingress (handles carry INGRESS_HANDLE_BIT).
    ingress: std::collections::HashMap<u64, Texture2D>,
    bc_supported: bool,
}

/// Handles issued by the [`TextureIngress`] carry this bit; slotmap handles never do
/// (their version half would have to pass 2^31).
pub const INGRESS_HANDLE_BIT: u64 = 1 << 63;

impl TextureRegistry {
    fn new(bc_supported: bool) -> Self {
        TextureRegistry {
            map: SlotMap::with_key(),
            ingress: std::collections::HashMap::new(),
            bc_supported,
        }
    }

    fn get(&self, handle: u64) -> Option<&Texture2D> {
        if handle == 0 {
            return None;
        }
        if handle & INGRESS_HANDLE_BIT != 0 {
            return self.ingress.get(&handle);
        }
        self.map.get(KeyData::from_ffi(handle).into())
    }

    fn destroy(&mut self, handle: u64) -> bool {
        let removed = if handle & INGRESS_HANDLE_BIT != 0 {
            self.ingress.remove(&handle)
        } else if handle != 0 {
            self.map.remove(KeyData::from_ffi(handle).into())
        } else {
            None
        };
        match removed {
            Some(t) => {
                recycle_put(t.texture, t.resident_bytes);
                true
            }
            None => false,
        }
    }

    fn create(
        &mut self,
        device: &wgpu::Device,
        queue: &wgpu::Queue,
        layout: &wgpu::BindGroupLayout,
        tex: &TextureData,
        slot: u32,
    ) -> u64 {
        match build_texture(device, queue, layout, self.bc_supported, tex, slot) {
            Some(texture) => self.map.insert(texture).data().as_ffi(),
            None => 0,
        }
    }
}

// Large textures that are replaced whole and often (the whole world's surface atlases: a 4096^2 and
// a 2048^2 RGBA8 chain per install, every second or two in fast flight) are kept on destroy and
// handed to the next create of the same size, format and mip count, instead of allocating new
// memory each time: fresh dedicated allocations of that size made the next queue submit pay tens of
// milliseconds on the render thread (Lisbon flight, POSEIDON_EARTH_TILES=0: worst stall after an
// install p90 88-170 ms without this and the banded uploads below, 68-74 ms with them). Reuse is
// safe because queue writes execute after all work already submitted, which is the only work that
// can still read the old image. WGR_TEXTURE_RECYCLE=0 turns it off.
const RECYCLE_MIN_BYTES: u64 = 16 << 20;
const RECYCLE_MAX: usize = 4;
type RecycleKey = (u32, u32, wgpu::TextureFormat, u32);
static RECYCLE: Mutex<Vec<(RecycleKey, wgpu::Texture)>> = Mutex::new(Vec::new());

fn recycle_on() -> bool {
    static ON: OnceLock<bool> = OnceLock::new();
    *ON.get_or_init(|| std::env::var("WGR_TEXTURE_RECYCLE").map(|v| v.trim() != "0").unwrap_or(true))
}

fn recycle_put(texture: wgpu::Texture, bytes: u64) {
    if bytes < RECYCLE_MIN_BYTES || !recycle_on() {
        return;
    }
    let size = texture.size();
    let key = (size.width, size.height, texture.format(), texture.mip_level_count());
    if let Ok(mut pool) = RECYCLE.lock() {
        if pool.len() >= RECYCLE_MAX {
            pool.remove(0);
        }
        pool.push((key, texture));
    }
}

fn recycle_take(width: u32, height: u32, format: wgpu::TextureFormat, mips: u32) -> Option<wgpu::Texture> {
    if !recycle_on() {
        return None;
    }
    let key = (width, height, format, mips);
    let mut pool = RECYCLE.lock().ok()?;
    let i = pool.iter().position(|(k, _)| *k == key)?;
    Some(pool.remove(i).1)
}

/// One image to a GPU texture (mips written, view made, the shadow pass's group per the
/// lazy-bind lever). Pure device/queue work, so the ingress may call it off the render thread.
fn build_texture(
    device: &wgpu::Device,
    queue: &wgpu::Queue,
    layout: &wgpu::BindGroupLayout,
    bc_supported: bool,
    tex: &TextureData,
    slot: u32,
) -> Option<Texture2D> {
        let TextureData {
            width,
            height,
            format,
            mip_count,
            gen_mips,
            bytes,
        } = *tex;
        if width == 0 || height == 0 {
            return None;
        }
        if format.is_block_compressed() && !bc_supported {
            return None;
        }
        let mip_count = mip_count.clamp(1, mip_chain_len(width, height));
        let total: u32 = (0..mip_count)
            .map(|i| format.expected_len((width >> i).max(1), (height >> i).max(1)))
            .sum();
        if (bytes.len() as u32) < total {
            return None;
        }
        let gen_mips = gen_mips && format == TextureFormat::Rgba8 && mip_count == 1;
        let mip_level_count = if gen_mips {
            mip_chain_len(width, height)
        } else {
            mip_count
        };

        let recycled = recycle_take(width, height, format.wgpu_format(), mip_level_count);
        let texture = if let Some(texture) = recycled { texture } else { device.create_texture(&wgpu::TextureDescriptor {
            label: Some("wgr_texture"),
            size: wgpu::Extent3d {
                width,
                height,
                depth_or_array_layers: 1,
            },
            mip_level_count,
            sample_count: 1,
            dimension: wgpu::TextureDimension::D2,
            format: format.wgpu_format(),
            usage: wgpu::TextureUsages::TEXTURE_BINDING | wgpu::TextureUsages::COPY_DST,
            // An optional color-role view shares these exact BC7 blocks. Normal,
            // masks and all legacy consumers keep the default UNORM view.
            view_formats: if format == TextureFormat::Bc7 {
                &[wgpu::TextureFormat::Bc7RgbaUnormSrgb]
            } else { &[] },
        }) };

        if gen_mips {
            write_rgba8_mip_chain(queue, &texture, 0, width, height, mip_level_count, bytes);
        } else {
            let mut off = 0usize;
            for mip in 0..mip_count {
                let (mw, mh) = ((width >> mip).max(1), (height >> mip).max(1));
                let len = format.expected_len(mw, mh) as usize;
                write_mip(queue, &texture, mip, mw, mh, format, &bytes[off..off + len]);
                off += len;
            }
        }

        let view = texture.create_view(&wgpu::TextureViewDescriptor::default());
        let bind_group = OnceLock::new();
        if !lazy_texture_bind_groups_enabled() {
            // Original eager order: texture -> mip writes -> view -> group -> registry.
            let group = device.create_bind_group(&wgpu::BindGroupDescriptor {
                label: Some("wgr_texture_bind"),
                layout,
                entries: &[wgpu::BindGroupEntry {
                    binding: 0,
                    resource: wgpu::BindingResource::TextureView(&view),
                }],
            });
            let _ = bind_group.set(group); // brand-new cell cannot already be initialised
        }
        Some(Texture2D {
            texture,
            view,
            // Opt-in lazy mode makes the immutable image's group on first use;
            // default mode already filled the cell above, in the original order.
            bind_group,
            slot,
            resident_bytes: (0..mip_level_count)
                .map(|i| format.expected_len((width >> i).max(1), (height >> i).max(1)) as u64)
                .sum(),
            content: upload_content_hash(tex),
        })
}

impl TextureRegistry {
    /// A rectangle of one mip level (EarthTileCache: a tile into the tile atlas). `x`, `y`, `w`, `h` in texels,
    /// block-aligned for a block-compressed format; `data` tightly packed rows (blocks for BC*).
    fn update_region(&mut self, queue: &wgpu::Queue, handle: u64, mip: u32, x: u32, y: u32, w: u32, h: u32, data: &[u8]) -> bool {
        let Some(t) = (if handle == 0 { None } else { self.get(handle) }) else { return false };
        let fmt = t.texture.format();
        let (bw, bh) = fmt.block_dimensions();
        let Some(block) = fmt.block_copy_size(None) else { return false };
        if mip >= t.texture.mip_level_count() || w == 0 || h == 0 || x % bw != 0 || y % bh != 0 || w % bw != 0 || h % bh != 0 {
            return false;
        }
        let size = t.texture.size().mip_level_size(mip, wgpu::TextureDimension::D2);
        if x + w > size.width || y + h > size.height {
            return false;
        }
        let bytes_per_row = (w / bw) * block;
        let rows = h / bh;
        if (data.len() as u64) < u64::from(bytes_per_row) * u64::from(rows) {
            return false;
        }
        crate::upload_stats::add(crate::upload_stats::Kind::Texture, data.len());
        queue.write_texture(
            wgpu::TexelCopyTextureInfo { texture: &t.texture, mip_level: mip, origin: wgpu::Origin3d { x, y, z: 0 }, aspect: wgpu::TextureAspect::All },
            data,
            wgpu::TexelCopyBufferLayout { offset: 0, bytes_per_row: Some(bytes_per_row), rows_per_image: Some(rows) },
            wgpu::Extent3d { width: w, height: h, depth_or_array_layers: 1 },
        );
        true
    }

    fn update_rgba(&mut self, queue: &wgpu::Queue, handle: u64, data: &[u8]) -> bool {
        if handle == 0 {
            return false;
        }
        if let Some(t) = self.get(handle) {
            let size = t.texture.size();
            if (data.len() as u32) >= size.width * size.height * 4 {
                write_pixels(
                    queue,
                    &t.texture,
                    size.width,
                    size.height,
                    TextureFormat::Rgba8,
                    data,
                );
                return true;
            }
        }
        false
    }
}

/// Texture creation that does not wait for the render thread (FLY-001).
///
/// Every object texture used to be created through `&mut Renderer`, so the producer had to
/// open the renderer window first -- i.e. wait for the render thread to finish the frame in
/// flight, swapchain acquire included. Flying over Everon that was ~45 ms per new model. wgpu's
/// device and queue are thread-safe, so the GPU texture itself can be made here, on the
/// producer, while the render thread draws; only the registry insert and the bindless slot
/// binding wait for [`SharedTextures::drain_ingress`], which the renderer runs at the start of
/// each frame and before any call that resolves a texture handle.
///
/// Slots: a texture's bindless slot is LEASED (REN-RES-001). Leases normally come from
/// `slot_acquire` under the window; the ingress hands out leases from a pool the drain keeps
/// topped up, so the lease is real from the start and survives evict/re-upload as before.
pub struct TextureIngress {
    device: wgpu::Device,
    queue: wgpu::Queue,
    layout: wgpu::BindGroupLayout,
    bc_supported: bool,
    max_dim: u32,
    next: AtomicU64,
    pending: Mutex<Vec<(u64, u32, Texture2D)>>,
    slot_pool: Mutex<Vec<u32>>,
}

/// Leases the drain keeps ready for the ingress. A model's install takes a handful; the pool
/// refills every frame.
const INGRESS_SLOT_POOL: usize = 64;

impl TextureIngress {
    /// A leased slot for a new logical texture, or 0 when the pool is empty (the texture then
    /// takes a per-upload slot at the drain, exactly as `create` does without a lease).
    pub fn slot_acquire(&self) -> u32 {
        self.slot_pool.lock().map(|mut pool| pool.pop().unwrap_or(0)).unwrap_or(0)
    }

    /// Make the GPU texture now; it joins the registry at the next drain. 0 = refused (the
    /// caller falls back to the ordinary path, which reports the reason).
    pub fn create(&self, tex: &TextureData, lease: u32) -> u64 {
        if tex.width > self.max_dim || tex.height > self.max_dim {
            return 0;
        }
        let Some(texture) = build_texture(&self.device, &self.queue, &self.layout, self.bc_supported, tex, lease)
        else {
            return 0;
        };
        let handle = INGRESS_HANDLE_BIT | self.next.fetch_add(1, Ordering::Relaxed);
        match self.pending.lock() {
            Ok(mut pending) => {
                pending.push((handle, lease, texture));
                handle
            }
            Err(_) => 0,
        }
    }
}

pub struct SharedTextures {
    registry: TextureRegistry,
    // Single-texture layout (binding_array of 1), used by the shadow-depth pass.
    pub texture_layout: wgpu::BindGroupLayout,
    pub sampler_layout: wgpu::BindGroupLayout,
    // Bindless object textures (docs/bindless-textures-plan.md): one
    // binding_array<texture_2d> covering every live object texture, bound ONCE for the
    // whole lit-mesh + prepass, indexed per-instance by a dense slot (see Texture2D::slot).
    // Rebuilt lazily by ensure_bindless when a texture is created/destroyed.
    pub bindless_layout: wgpu::BindGroupLayout,
    bindless_bind: wgpu::BindGroup,
    // slot -> view (slot 0 = white fallback / holes). `bindless_free` recycles slots
    // freed by destroy so the array stays dense. A destroyed texture's slot is NOT
    // recycled within the frame that destroyed it: material buffers and encoded draws
    // may still carry the slot index, and a same-frame create reusing it would make
    // them sample the wrong texture instead of the white fallback. Destroy therefore
    // parks the slot in `bindless_retired`; `frame_submitted()` (the same lifetime
    // boundary GeometryPool uses) moves it to the free list.
    bindless_slots: Vec<Option<wgpu::TextureView>>,
    bindless_free: Vec<u32>,
    bindless_retired: Vec<u32>,
    retired_payload: Arc<AtomicU64>,
    retiring_this_submission: u64,
    bindless_dirty: bool,
    // LEASED slots (REN-RES-001). A lease belongs to a logical texture -- one C++
    // `TextureWgpu`, i.e. one texture NAME -- not to a single GPU upload of it. While a
    // slot is leased it is never recycled: destroying the upload points the slot at the
    // white fallback but leaves the index reserved, so a later re-upload of the SAME
    // texture reclaims the SAME index and every model that baked that integer into its
    // material keeps working, with no re-registration and no shader indirection.
    //
    // This is the whole of the fix: `wgr_model_register` resolves a handle to a slot ONCE
    // and stores the integer permanently (gfx3d/mod.rs -> SectionMaterialGpu.texture_slot),
    // and cull.rs's material table is append-only. Before this, eviction did two silent
    // wrongs -- the model fell to white forever, AND the freed slot went to the next
    // upload, so the model could come back wearing a stranger's texture.
    //
    // Bounded, not leaky: a lease is held for the lifetime of the texture object, so the
    // high-water mark is the number of distinct texture NAMES ever loaded, not the number
    // of evict/re-upload CYCLES. Measured worst case in the corpus is DayZ Chernarus at
    // 3,552 distinct object textures against an `object_cap` of 8,192 (lib.rs).
    bindless_leased: std::collections::HashSet<u32>,
    // FAR-FOREST-SI disk cache: bindless slot -> content hash of the texture last put there.
    slot_content: std::collections::HashMap<u32, u64>,
    // Original logical slot -> optional color-role slot. One descriptor, no
    // additional pixels; leased entries survive eviction and refresh on upload.
    srgb_aliases: std::collections::HashMap<u32, u32>,
    object_cap: u32,
    partially_bound: bool,
    // Bindless sampler layout + the 8-variant array bind (frame-constant), for the
    // lit-mesh + prepass object path. The single-sampler `sampler_binds` below stay for
    // the shadow-depth pass.
    pub sampler_array_layout: wgpu::BindGroupLayout,
    sampler_array_bind: wgpu::BindGroup,
    #[allow(dead_code)] // kept alive: the sampler bind groups reference these
    samplers: [wgpu::Sampler; 8],
    sampler_binds: [wgpu::BindGroup; 8],
    #[allow(dead_code)] // kept alive: white_bind references its view
    white_tex: wgpu::Texture,
    white_view: wgpu::TextureView,
    white_bind: wgpu::BindGroup,
    // HW-RT (gfx3d/rt_shadow.rs): a COMPUTE-visible twin of the bindless texture array + the 8
    // samplers, for the ray-query alpha test. Created on first request only (never without RT),
    // rebuilt when the bindless array was; the fragment layout above is untouched.
    rt_compute: Option<(wgpu::BindGroupLayout, wgpu::BindGroup, u64)>,
    bindless_generation: u64,
}

// The 1x1 texel behind bindless slot 0 -- the fallback every unresolved texture samples.
//
// Default is opaque WHITE and nothing about that changes here. The problem with white is
// purely diagnostic: albedo 1.0 under a sunlit frame is brighter than any real surface
// (measured on the Stratis corpus: of 4,273 authored Arma 3 textures only 35 average
// >= 250 on all three channels, and every one of them is a UI/map icon, a `_ca` overlay,
// a `_dt` detail map or the sun sprite -- not one building albedo, and not one of the 298
// `*_mlod_co` placeholders, which average ~100-150). So a pure-white surface in a daylight
// capture cannot be an authored texture; it is this texel. But nothing SAYS so, and a
// blown-out white object reads exactly like an over-bright light, which is how the same
// defect has been reported twice: "bright orbs almost as bright as the sun" and "building
// textures look wrong".
//
// WGR_TEXTURE_FALLBACK_RGBA=R,G,B[,A] (0-255) repaints it, and the shorthand
// WGR_TEXTURE_FALLBACK_DEBUG=1 makes it magenta. One capture with that set separates
// "this surface has no texture" from "this surface is genuinely bright" without a build,
// a shader change or a guess.
//
// Deliberately NOT the default: the white fallback is load-bearing for anything that
// multiplies against it (an untextured section tinted by a material colour still wants
// 1.0), so changing it silently would alter shipped pixels.
// ANNOUNCE IT. A capture with zero magenta pixels has two readings — "nothing sampled slot 0"
// and "the lever never fired" — and without a line in the log there is no way to tell them apart.
// That is the same trap that made `WGR_ALPHA_BLOCK_SCAN=0` a worthless A/B on a game with no BC2
// textures: a null that could not have been anything else, read as exoneration. A diagnostic whose
// inactivity is indistinguishable from a clean result is worse than none, so this says which it is.
//
// AND IT MUST REACH THE LOG, not stderr. `eprintln!` here was the same as saying nothing: the
// capture launcher deliberately never redirects stderr (redirecting kills the renderer with os
// error 232, and capture-arms.ps1 records that as a trap), so a line written there is
// unrecoverable. That is exactly how one magenta A/B came back with zero magenta pixels and no
// way to tell "nothing sampled slot 0" from "the lever never fired". It now goes through
// `LogSink` — the same C++ callback every other Rust-side gate announcement uses, appearing in
// the game log prefixed `wgpu:` — with `eprintln!` kept for a console-attached run.
fn announce_fallback_texel(log: &LogSink, texel: [u8; 4]) {
    let default = texel == [0xFF, 0xFF, 0xFF, 0xFF];
    let line = if default {
        "wgpu texture fallback texel: default opaque white at bindless slot 0 \
         (WGR_TEXTURE_FALLBACK_DEBUG=1 recolours it magenta)"
            .to_string()
    } else {
        format!(
            "wgpu texture fallback texel: DEBUG rgba({},{},{},{}) IS ACTIVE -- every tinted \
             surface in this capture is sampling bindless slot 0, i.e. an UNRESOLVED texture, \
             not shading",
            texel[0], texel[1], texel[2], texel[3]
        )
    };
    eprintln!("[wgr] {line}");
    // WARN when the lever is on: a capture whose pixels are deliberately falsified must be
    // impossible to mistake for a production one when the log is read back months later.
    log.log(
        if default {
            log_level::INFO
        } else {
            log_level::WARN
        },
        &line,
    );
}

fn fallback_texel(log: &LogSink) -> [u8; 4] {
    let texel = fallback_texel_inner();
    announce_fallback_texel(log, texel);
    texel
}

fn fallback_texel_inner() -> [u8; 4] {
    if let Ok(raw) = std::env::var("WGR_TEXTURE_FALLBACK_RGBA") {
        let parts: Vec<u8> = raw
            .split(',')
            .filter_map(|p| p.trim().parse::<u8>().ok())
            .collect();
        if parts.len() >= 3 {
            let alpha = parts.get(3).copied().unwrap_or(0xFF);
            return [parts[0], parts[1], parts[2], alpha];
        }
    }
    if std::env::var("WGR_TEXTURE_FALLBACK_DEBUG")
        .map(|v| v != "0")
        .unwrap_or(false)
    {
        return [0xFF, 0x00, 0xFF, 0xFF]; // magenta: never authored, unmistakable
    }
    [0xFF, 0xFF, 0xFF, 0xFF]
}

// Build the bindless object-texture bind group from the current slot views, padding
// holes / the tail with the white fallback. With PARTIALLY_BOUND we bind only up to the
// high-water slot; otherwise the whole declared array must be bound.
fn build_bindless_bind(
    device: &wgpu::Device,
    layout: &wgpu::BindGroupLayout,
    slots: &[Option<wgpu::TextureView>],
    white_view: &wgpu::TextureView,
    object_cap: u32,
    partially_bound: bool,
) -> wgpu::BindGroup {
    let len = if partially_bound {
        slots.len().max(1)
    } else {
        object_cap as usize
    };
    let refs: Vec<&wgpu::TextureView> = (0..len)
        .map(|i| slots.get(i).and_then(|o| o.as_ref()).unwrap_or(white_view))
        .collect();
    device.create_bind_group(&wgpu::BindGroupDescriptor {
        label: Some("wgr_bindless_texture_bind"),
        layout,
        entries: &[wgpu::BindGroupEntry {
            binding: 0,
            resource: wgpu::BindingResource::TextureViewArray(&refs),
        }],
    })
}

impl SharedTextures {
    pub fn new(
        device: &wgpu::Device,
        queue: &wgpu::Queue,
        bc_supported: bool,
        object_cap: u32,
        partially_bound: bool,
        // Only used to announce the slot-0 texel (see `announce_fallback_texel`). Taken by
        // reference and not stored: `LogSink` holds a raw C++ pointer and is neither Send nor
        // Sync, and this type is built once on the renderer's own thread.
        log: &LogSink,
    ) -> Self {
        let texture_layout = device.create_bind_group_layout(&wgpu::BindGroupLayoutDescriptor {
            label: Some("wgr_texture_layout"),
            entries: &[wgpu::BindGroupLayoutEntry {
                binding: 0,
                visibility: wgpu::ShaderStages::FRAGMENT,
                ty: wgpu::BindingType::Texture {
                    sample_type: wgpu::TextureSampleType::Float { filterable: true },
                    view_dimension: wgpu::TextureViewDimension::D2,
                    multisampled: false,
                },
                count: None,
            }],
        });

        // Bindless object-texture layout: a fragment-visible binding_array sized to the
        // object-texture cap. Same element type as texture_layout; only `count` differs.
        let object_cap = object_cap.max(1);
        let bindless_layout = device.create_bind_group_layout(&wgpu::BindGroupLayoutDescriptor {
            label: Some("wgr_bindless_texture_layout"),
            entries: &[wgpu::BindGroupLayoutEntry {
                binding: 0,
                visibility: wgpu::ShaderStages::FRAGMENT,
                ty: wgpu::BindingType::Texture {
                    sample_type: wgpu::TextureSampleType::Float { filterable: true },
                    view_dimension: wgpu::TextureViewDimension::D2,
                    multisampled: false,
                },
                count: Some(std::num::NonZeroU32::new(object_cap).unwrap()),
            }],
        });

        let sampler_layout = device.create_bind_group_layout(&wgpu::BindGroupLayoutDescriptor {
            label: Some("wgr_sampler_layout"),
            entries: &[wgpu::BindGroupLayoutEntry {
                binding: 0,
                visibility: wgpu::ShaderStages::FRAGMENT,
                ty: wgpu::BindingType::Sampler(wgpu::SamplerBindingType::Filtering),
                count: None,
            }],
        });

        // Bindless sampler layout: the 8 fixed sampler variants as a binding_array,
        // bound ONCE for the lit-mesh + prepass and indexed per-instance (sampler arrays
        // ride the same TEXTURE_BINDING_ARRAY feature; DX12/Vulkan/Metal).
        let sampler_array_layout =
            device.create_bind_group_layout(&wgpu::BindGroupLayoutDescriptor {
                label: Some("wgr_sampler_array_layout"),
                entries: &[wgpu::BindGroupLayoutEntry {
                    binding: 0,
                    visibility: wgpu::ShaderStages::FRAGMENT,
                    ty: wgpu::BindingType::Sampler(wgpu::SamplerBindingType::Filtering),
                    count: Some(std::num::NonZeroU32::new(8).unwrap()),
                }],
            });

        let samplers: [wgpu::Sampler; 8] = std::array::from_fn(|i| {
            let i = i as u32;
            let point = i & WgrSampler2D::POINT != 0;
            let wrap = |clamp: bool| {
                if clamp {
                    wgpu::AddressMode::ClampToEdge
                } else {
                    wgpu::AddressMode::Repeat
                }
            };
            let filter = if point {
                wgpu::FilterMode::Nearest
            } else {
                wgpu::FilterMode::Linear
            };
            device.create_sampler(&wgpu::SamplerDescriptor {
                label: Some("wgr_sampler"),
                address_mode_u: wrap(i & WgrSampler2D::CLAMP_U != 0),
                address_mode_v: wrap(i & WgrSampler2D::CLAMP_V != 0),
                address_mode_w: wgpu::AddressMode::ClampToEdge,
                mag_filter: filter,
                min_filter: filter,
                // Textures now carry mip chains; trilinear + 16x anisotropy
                // matches GL33's non-point samplers (EngineGL33_State.cpp).
                mipmap_filter: if point {
                    wgpu::MipmapFilterMode::Nearest
                } else {
                    wgpu::MipmapFilterMode::Linear
                },
                anisotropy_clamp: if point { 1 } else { 16 },
                ..Default::default()
            })
        });
        let sampler_binds: [wgpu::BindGroup; 8] = std::array::from_fn(|i| {
            device.create_bind_group(&wgpu::BindGroupDescriptor {
                label: Some("wgr_sampler_bind"),
                layout: &sampler_layout,
                entries: &[wgpu::BindGroupEntry {
                    binding: 0,
                    resource: wgpu::BindingResource::Sampler(&samplers[i]),
                }],
            })
        });
        // All 8 variants in one bind group for the bindless object path.
        let sampler_refs: Vec<&wgpu::Sampler> = samplers.iter().collect();
        let sampler_array_bind = device.create_bind_group(&wgpu::BindGroupDescriptor {
            label: Some("wgr_sampler_array_bind"),
            layout: &sampler_array_layout,
            entries: &[wgpu::BindGroupEntry {
                binding: 0,
                resource: wgpu::BindingResource::SamplerArray(&sampler_refs),
            }],
        });

        let white_tex = device.create_texture(&wgpu::TextureDescriptor {
            label: Some("wgr_white"),
            size: wgpu::Extent3d {
                width: 1,
                height: 1,
                depth_or_array_layers: 1,
            },
            mip_level_count: 1,
            sample_count: 1,
            dimension: wgpu::TextureDimension::D2,
            format: wgpu::TextureFormat::Rgba8Unorm,
            usage: wgpu::TextureUsages::TEXTURE_BINDING | wgpu::TextureUsages::COPY_DST,
            view_formats: &[],
        });
        write_pixels(
            queue,
            &white_tex,
            1,
            1,
            TextureFormat::Rgba8,
            &fallback_texel(log),
        );
        let white_view = white_tex.create_view(&wgpu::TextureViewDescriptor::default());
        let white_bind = device.create_bind_group(&wgpu::BindGroupDescriptor {
            label: Some("wgr_white_bind"),
            layout: &texture_layout,
            entries: &[wgpu::BindGroupEntry {
                binding: 0,
                resource: wgpu::BindingResource::TextureView(&white_view),
            }],
        });

        // Slot 0 = the white fallback, so a draw with a missing/zero texture samples
        // white (matching texture_bind's fallback). Real textures take slots >= 1.
        let bindless_slots = vec![Some(white_view.clone())];
        let bindless_bind = build_bindless_bind(
            device,
            &bindless_layout,
            &bindless_slots,
            &white_view,
            object_cap,
            partially_bound,
        );

        SharedTextures {
            registry: TextureRegistry::new(bc_supported),
            texture_layout,
            sampler_layout,
            bindless_layout,
            bindless_bind,
            bindless_slots,
            bindless_free: Vec::new(),
            bindless_retired: Vec::new(),
            retired_payload: Arc::new(AtomicU64::new(0)),
            retiring_this_submission: 0,
            bindless_dirty: false,
            bindless_leased: std::collections::HashSet::new(),
            slot_content: std::collections::HashMap::new(),
            srgb_aliases: std::collections::HashMap::new(),
            object_cap,
            partially_bound,
            sampler_array_layout,
            sampler_array_bind,
            samplers,
            sampler_binds,
            white_tex,
            white_view,
            white_bind,
            rt_compute: None,
            bindless_generation: 1,
        }
    }

    /// HW-RT: the compute-visible bindless textures (binding 0, `object_cap` entries) and samplers
    /// (binding 1, 8 entries) in one group, plus a generation that bumps whenever the array changed.
    pub(crate) fn rt_compute_bind(&mut self, device: &wgpu::Device) -> (&wgpu::BindGroupLayout, &wgpu::BindGroup, u64) {
        let fresh = self.rt_compute.as_ref().map(|c| c.2) == Some(self.bindless_generation);
        if !fresh {
            let layout = match self.rt_compute.take() {
                Some((l, _, _)) => l,
                None => device.create_bind_group_layout(&wgpu::BindGroupLayoutDescriptor {
                    label: Some("wgr_rt_bindless_layout"),
                    entries: &[
                        wgpu::BindGroupLayoutEntry {
                            binding: 0,
                            visibility: wgpu::ShaderStages::COMPUTE,
                            ty: wgpu::BindingType::Texture {
                                sample_type: wgpu::TextureSampleType::Float { filterable: true },
                                view_dimension: wgpu::TextureViewDimension::D2,
                                multisampled: false,
                            },
                            count: Some(std::num::NonZeroU32::new(self.object_cap.max(1)).unwrap()),
                        },
                        wgpu::BindGroupLayoutEntry {
                            binding: 1,
                            visibility: wgpu::ShaderStages::COMPUTE,
                            ty: wgpu::BindingType::Sampler(wgpu::SamplerBindingType::Filtering),
                            count: Some(std::num::NonZeroU32::new(8).unwrap()),
                        },
                    ],
                }),
            };
            let len = if self.partially_bound { self.bindless_slots.len().max(1) } else { self.object_cap.max(1) as usize };
            let refs: Vec<&wgpu::TextureView> =
                (0..len).map(|i| self.bindless_slots.get(i).and_then(|o| o.as_ref()).unwrap_or(&self.white_view)).collect();
            let samplers: Vec<&wgpu::Sampler> = self.samplers.iter().collect();
            let bind = device.create_bind_group(&wgpu::BindGroupDescriptor {
                label: Some("wgr_rt_bindless_bind"),
                layout: &layout,
                entries: &[
                    wgpu::BindGroupEntry { binding: 0, resource: wgpu::BindingResource::TextureViewArray(&refs) },
                    wgpu::BindGroupEntry { binding: 1, resource: wgpu::BindingResource::SamplerArray(&samplers) },
                ],
            });
            self.rt_compute = Some((layout, bind, self.bindless_generation));
        }
        let c = self.rt_compute.as_ref().unwrap();
        (&c.0, &c.1, c.2)
    }

    // Texture bind group for `handle`, falling back to the 1x1 white texture.
    pub fn texture_bind(&self, device: &wgpu::Device, handle: u64) -> &wgpu::BindGroup {
        self.registry.get(handle).map_or(&self.white_bind, |t| {
            t.bind_group.get_or_init(|| device.create_bind_group(&wgpu::BindGroupDescriptor {
                label: Some("wgr_texture_bind"),
                layout: &self.texture_layout,
                entries: &[wgpu::BindGroupEntry {
                    binding: 0,
                    resource: wgpu::BindingResource::TextureView(&t.view),
                }],
            }))
        })
    }

    // Texture view for `handle`, falling back to the 1x1 white texture.
    pub fn texture_view(&self, handle: u64) -> &wgpu::TextureView {
        self.registry
            .get(handle)
            .map_or(&self.white_view, |t| &t.view)
    }

    /// Whether `handle` names a live image (0 and destroyed handles do not): `texture_view`
    /// answers both with the white texel, and a caller binding a set must be able to tell.
    pub fn is_live(&self, handle: u64) -> bool {
        self.registry.get(handle).is_some()
    }

    pub fn white_view(&self) -> &wgpu::TextureView {
        &self.white_view
    }

    // Sampler bind group for a `point<<2 | clampV<<1 | clampU` index.
    /// The producer-side creator sharing this registry's layout and limits (see [`TextureIngress`]).
    pub fn new_ingress(&self, device: &wgpu::Device, queue: &wgpu::Queue) -> TextureIngress {
        TextureIngress {
            device: device.clone(),
            queue: queue.clone(),
            layout: self.texture_layout.clone(),
            bc_supported: self.registry.bc_supported,
            max_dim: device.limits().max_texture_dimension_2d,
            next: AtomicU64::new(1),
            pending: Mutex::new(Vec::new()),
            slot_pool: Mutex::new(Vec::new()),
        }
    }

    /// Bring the ingress's textures into the registry and bind their slots, then refill its
    /// lease pool. Render thread (or the producer holding the window) only.
    pub fn drain_ingress(&mut self, ingress: &TextureIngress) -> Vec<u32> {
        let mut bound = Vec::new();
        let arrived = match ingress.pending.lock() {
            Ok(mut pending) if !pending.is_empty() => std::mem::take(&mut *pending),
            _ => Vec::new(),
        };
        for (handle, lease, mut texture) in arrived {
            if lease != 0 && self.bindless_leased.contains(&lease) {
                texture.slot = lease;
                self.bindless_slots[lease as usize] = Some(texture.view.clone());
                if let Some(&alias) = self.srgb_aliases.get(&lease) {
                    self.bindless_slots[alias as usize] = Self::srgb_view(&texture);
                }
                self.bindless_dirty = true;
            } else if let Some(slot) = self.alloc_slot() {
                texture.slot = slot;
                self.bindless_slots[slot as usize] = Some(texture.view.clone());
                self.bindless_dirty = true;
            } else {
                texture.slot = 0;
            }
            if texture.slot != 0 {
                bound.push(texture.slot);
                self.slot_content.insert(texture.slot, texture.content);
            }
            self.registry.ingress.insert(handle, texture);
        }
        if let Ok(mut pool) = ingress.slot_pool.lock() {
            while pool.len() < INGRESS_SLOT_POOL {
                let Some(slot) = self.alloc_slot() else { break };
                self.bindless_leased.insert(slot);
                pool.push(slot);
            }
        }
        bound
    }

    pub fn sampler_bind(&self, index: usize) -> &wgpu::BindGroup {
        self.sampler_binds
            .get(index)
            .unwrap_or(&self.sampler_binds[0])
    }

    pub fn create(&mut self, device: &wgpu::Device, queue: &wgpu::Queue, tex: &TextureData) -> u64 {
        // A size the device cannot hold is a refusal, not a validation error: the caller keeps
        // its fallback (the native satellite map asks for 12,800^2 and drops to 3,200^2).
        let max_dim = device.limits().max_texture_dimension_2d;
        if tex.width > max_dim || tex.height > max_dim {
            return 0;
        }
        // Reserve a bindless slot up front (recycled free slot, else grow); None = the
        // array is at cap, so the texture still loads but samples via slot 0 (white).
        let slot = self.alloc_slot();
        let slot_idx = slot.unwrap_or(0);
        let handle = self
            .registry
            .create(device, queue, &self.texture_layout, tex, slot_idx);
        if handle == 0 {
            // Creation failed (bad data / unsupported format): return the slot.
            if let Some(s) = slot {
                self.bindless_free.push(s);
            }
            return 0;
        }
        if slot.is_some() {
            if let Some(t) = self.registry.get(handle) {
                self.bindless_slots[slot_idx as usize] = Some(t.view.clone());
                self.bindless_dirty = true;
                self.slot_content.insert(slot_idx, t.content);
            }
        }
        handle
    }

    /// Reserve a bindless slot for one logical texture, held across evict/re-upload
    /// cycles. Returns 0 when the array is at cap, which is not an error: the caller
    /// falls back to `create` and gets today's per-upload slot behaviour.
    ///
    /// The caller owns the lease and MUST return it with `slot_release` when the logical
    /// texture dies -- not when an upload of it is destroyed.
    pub fn slot_acquire(&mut self) -> u32 {
        match self.alloc_slot() {
            Some(slot) => {
                self.bindless_leased.insert(slot);
                slot
            }
            None => 0,
        }
    }

    /// Return a lease. The slot goes back to the free list and may be handed to an
    /// unrelated texture, so this is only safe once no registered model can still be
    /// baked against it -- i.e. at the death of the logical texture, not its eviction.
    pub fn slot_release(&mut self, slot: u32) -> bool {
        if slot == 0 || !self.bindless_leased.remove(&slot) {
            return false;
        }
        if let Some(entry) = self.bindless_slots.get_mut(slot as usize)
            && entry.is_some()
        {
            *entry = None;
            self.bindless_dirty = true;
        }
        if let Some(alias) = self.srgb_aliases.remove(&slot) {
            self.bindless_slots[alias as usize] = None;
            self.bindless_retired.push(alias);
            self.bindless_dirty = true;
        }
        self.bindless_free.push(slot);
        true
    }

    /// Upload into an already-leased slot, so this texture takes the index its previous
    /// upload had. A zero or unknown `lease` degrades to `create` rather than failing:
    /// an out-of-slots renderer must still load textures.
    pub fn create_in_slot(
        &mut self,
        device: &wgpu::Device,
        queue: &wgpu::Queue,
        tex: &TextureData,
        lease: u32,
    ) -> u64 {
        if lease == 0 || !self.bindless_leased.contains(&lease) {
            return self.create(device, queue, tex);
        }
        let handle = self
            .registry
            .create(device, queue, &self.texture_layout, tex, lease);
        // On failure the lease is deliberately NOT released: it still belongs to the
        // caller's texture, which may retry. Any previous valid image stays bound.
        if handle != 0
            && let Some(t) = self.registry.get(handle)
        {
            self.bindless_slots[lease as usize] = Some(t.view.clone());
            self.bindless_dirty = true;
            self.slot_content.insert(lease, t.content);
            if let Some(&alias) = self.srgb_aliases.get(&lease) {
                self.bindless_slots[alias as usize] = Self::srgb_view(t);
            }
        }
        handle
    }

    pub fn update_rgba(&mut self, queue: &wgpu::Queue, handle: u64, data: &[u8]) -> bool {
        self.registry.update_rgba(queue, handle, data)
    }

    #[allow(clippy::too_many_arguments)]
    pub fn update_region(&mut self, queue: &wgpu::Queue, handle: u64, mip: u32, x: u32, y: u32, w: u32, h: u32, data: &[u8]) -> bool {
        self.registry.update_region(queue, handle, mip, x, y, w, h, data)
    }

    pub fn destroy(&mut self, handle: u64) -> bool {
        let mut existed = false;
        if let Some(t) = self.registry.get(handle) {
            existed = true;
            self.retiring_this_submission += t.resident_bytes;
            self.retired_payload.fetch_add(t.resident_bytes, Ordering::Relaxed);
            let slot = t.slot;
            // A newer image may already occupy the same lease (upload-before-retire).
            // Only the image currently bound to the slot may clear it.
            if slot != 0 && (slot as usize) < self.bindless_slots.len()
                && self.bindless_slots[slot as usize].as_ref() == Some(&t.view) {
                self.bindless_slots[slot as usize] = None;
                self.bindless_dirty = true;
                if let Some(&alias) = self.srgb_aliases.get(&slot) {
                    self.bindless_slots[alias as usize] = None;
                    if !self.bindless_leased.contains(&slot) {
                        self.srgb_aliases.remove(&slot);
                        self.bindless_retired.push(alias);
                    }
                }
                // TWO rules apply here and they compose (REN-RES-001 + the submit-boundary
                // retire). A LEASED slot survives its upload entirely: it stays reserved,
                // now sampling the white fallback, so the re-upload reclaims this exact
                // index and no model ever learns a new number. An UNLEASED slot may be
                // reused -- but not before the frame's queue submit, because material
                // buffers and already-encoded draws still carry the index this frame.
                if !self.bindless_leased.contains(&slot) {
                    self.bindless_retired.push(slot);
                }
            }
        }
        let removed = self.registry.destroy(handle);
        debug_assert_eq!(removed, existed);
        removed
    }

    // Called immediately after the frame's queue submit — the point at which no
    // encoded work can still reference a slot freed by destroy this frame. Slots
    // parked by destroy become reusable here (mirrors GeometryPool::frame_submitted).
    pub fn frame_submitted(&mut self, queue: &wgpu::Queue) {
        self.bindless_free.append(&mut self.bindless_retired);
        let bytes = std::mem::take(&mut self.retiring_this_submission);
        if bytes != 0 {
            let retired = self.retired_payload.clone();
            queue.on_submitted_work_done(move || {
                retired.fetch_sub(bytes, Ordering::Relaxed);
            });
        }
    }

    pub fn retired_payload_bytes(&self) -> u64 {
        self.retired_payload.load(Ordering::Relaxed)
    }

    // Dense bindless slot for `handle` (0 = white fallback for missing/zero handles).
    // Packed per-instance into the material array so the fragment shader can index the
    // bindless texture array.
    pub fn texture_slot(&self, handle: u64) -> u32 {
        self.registry.get(handle).map_or(0, |t| t.slot)
    }

    fn srgb_view(t: &Texture2D) -> Option<wgpu::TextureView> {
        (t.texture.format() == wgpu::TextureFormat::Bc7RgbaUnorm).then(|| {
            t.texture.create_view(&wgpu::TextureViewDescriptor {
                label: Some("wgr_native_bcr_srgb"),
                format: Some(wgpu::TextureFormat::Bc7RgbaUnormSrgb),
                ..Default::default()
            })
        })
    }

    /// Explicit color-role alias for admitted native BCRs. Original slots remain
    /// unchanged for normal/data consumers, feedback and legacy materials.
    /// Cap exhaustion/unsupported/stale handles decline the complete preview.
    pub fn srgb_slot(&mut self, handle: u64) -> Option<u32> {
        let t = self.registry.get(handle)?;
        let source = t.slot;
        if source == 0 || self.bindless_slots.get(source as usize)?.as_ref() != Some(&t.view) {
            return None;
        }
        if t.texture.format() != wgpu::TextureFormat::Bc7RgbaUnorm { return None; }
        if let Some(&alias) = self.srgb_aliases.get(&source) { return Some(alias); }
        let view = Self::srgb_view(t)?;
        let alias = self.alloc_slot()?;
        self.bindless_slots[alias as usize] = Some(view);
        self.srgb_aliases.insert(source, alias);
        self.bindless_dirty = true;
        Some(alias)
    }

    // The bindless object-texture bind group (valid after ensure_bindless this frame).
    pub fn bindless_bind(&self) -> &wgpu::BindGroup {
        &self.bindless_bind
    }

    // The 8-variant bindless sampler bind group (frame-constant).
    pub fn sampler_array_bind(&self) -> &wgpu::BindGroup {
        &self.sampler_array_bind
    }

    // Rebuild the bindless bind group if any texture was created/destroyed since the
    // last call. Cheap no-op on frames with no texture churn (the common case).
    pub fn ensure_bindless(&mut self, device: &wgpu::Device) {
        if !self.bindless_dirty {
            return;
        }
        self.bindless_bind = build_bindless_bind(
            device,
            &self.bindless_layout,
            &self.bindless_slots,
            &self.white_view,
            self.object_cap,
            self.partially_bound,
        );
        self.bindless_dirty = false;
        self.bindless_generation += 1;
    }

    /// Declared size of the bindless object-texture array — the number of distinct slots any
    /// shader can index, and therefore the width the AST-012A mip-feedback buffer needs.
    pub fn object_cap(&self) -> u32 {
        self.object_cap
    }

    /// Portable authored object-texture payload and live texture count.
    /// The renderer's 1x1 fallback is not authored content and is excluded.
    pub fn residency(&self) -> (u64, u32) {
        let bytes = self
            .registry
            .map
            .values()
            .chain(self.registry.ingress.values())
            .map(|texture| texture.resident_bytes)
            .sum();
        (bytes, (self.registry.map.len() + self.registry.ingress.len()) as u32)
    }

    /// FAR-FOREST-SI: put a view the RENDERER owns (an impostor atlas) into the bindless array and
    /// return its slot, 0 when the array is full. Leased, so it is never recycled; impostors live
    /// for the session.
    pub fn adopt_view(&mut self, view: wgpu::TextureView) -> u32 {
        let Some(slot) = self.alloc_slot() else {
            return 0;
        };
        self.bindless_leased.insert(slot);
        self.bindless_slots[slot as usize] = Some(view);
        self.bindless_dirty = true;
        slot
    }

    /// FAR-FOREST-SI: whether bindless `slot` holds a real texture rather than the white fallback
    /// (an evicted or still-streaming upload leaves its leased slot empty). A bake reading an empty
    /// slot would freeze white into its atlas for the session.
    /// FAR-FOREST-SI disk cache: the content hash of the texture in bindless `slot`, 0 if unknown.
    pub fn slot_content(&self, slot: u32) -> u64 {
        self.slot_content.get(&slot).copied().unwrap_or(0)
    }

    pub fn slot_bound(&self, slot: u32) -> bool {
        self.bindless_slots.get(slot as usize).is_some_and(|v| v.is_some())
    }

    fn alloc_slot(&mut self) -> Option<u32> {
        if let Some(s) = self.bindless_free.pop() {
            return Some(s);
        }
        let next = self.bindless_slots.len() as u32;
        if next >= self.object_cap {
            return None;
        }
        self.bindless_slots.push(None);
        Some(next)
    }
}

fn write_pixels(
    queue: &wgpu::Queue,
    texture: &wgpu::Texture,
    width: u32,
    height: u32,
    format: TextureFormat,
    data: &[u8],
) {
    write_mip(queue, texture, 0, width, height, format, data);
}

fn write_mip(
    queue: &wgpu::Queue,
    texture: &wgpu::Texture,
    mip_level: u32,
    width: u32,
    height: u32,
    format: TextureFormat,
    data: &[u8],
) {
    crate::upload_stats::add(crate::upload_stats::Kind::Texture, data.len());
    // A big level goes up in bands of rows. Each write_texture stages through a buffer of its
    // own size, and one the size of a whole 4096^2 level (64 MB) is a fresh dedicated
    // allocation every time, which the next queue submit pays for. Bands of a few MB come out of
    // the allocator's reused blocks. WGR_UPLOAD_CHUNK_MB=0 writes whole levels again.
    let block_h = if format.is_block_compressed() { 4 } else { 1 };
    let bpr = format.bytes_per_row(width) as usize;
    let block_rows = format.rows(height);
    let chunk = upload_chunk_bytes();
    if chunk > 0 && data.len() > chunk && block_rows > 1 && bpr > 0 {
        let band = (chunk / bpr).max(1) as u32;
        let mut row = 0;
        while row < block_rows {
            let n = band.min(block_rows - row);
            let start = row as usize * bpr;
            queue.write_texture(
                wgpu::TexelCopyTextureInfo {
                    texture,
                    mip_level,
                    origin: wgpu::Origin3d { x: 0, y: row * block_h, z: 0 },
                    aspect: wgpu::TextureAspect::All,
                },
                &data[start..start + n as usize * bpr],
                wgpu::TexelCopyBufferLayout {
                    offset: 0,
                    bytes_per_row: Some(bpr as u32),
                    rows_per_image: Some(n),
                },
                wgpu::Extent3d { width, height: n * block_h, depth_or_array_layers: 1 },
            );
            row += n;
        }
        return;
    }
    queue.write_texture(
        wgpu::TexelCopyTextureInfo {
            texture,
            mip_level,
            origin: wgpu::Origin3d::ZERO,
            aspect: wgpu::TextureAspect::All,
        },
        data,
        wgpu::TexelCopyBufferLayout {
            offset: 0,
            bytes_per_row: Some(format.bytes_per_row(width)),
            rows_per_image: Some(format.rows(height)),
        },
        wgpu::Extent3d {
            // RFG-049a: a block-compressed copy extent must be a multiple of the block
            // size. The tail of a mip chain is not: a 1024 texture ends 2x2 and 1x1, and
            // wgpu refuses those with "Copy height is not a multiple of block height" --
            // one validation error per mip, after which the device is poisoned and every
            // later frame fails `get_current_texture`. The picture is a black window and
            // the auto-screenshot still reports success, so the mip tail looks like a
            // renderer crash rather than an alignment rule.
            //
            // Rounded UP rather than skipped: the level exists in the file, the physical
            // size of a 2x2 BC7 level is one 4x4 block, and that block is what the file
            // holds. Skipping would leave the texture with fewer mips than it declared.
            width: if format.is_block_compressed() { width.max(4) } else { width },
            height: if format.is_block_compressed() { height.max(4) } else { height },
            depth_or_array_layers: 1,
        },
    );
}

fn upload_chunk_bytes() -> usize {
    static CHUNK: OnceLock<usize> = OnceLock::new();
    *CHUNK.get_or_init(|| {
        std::env::var("WGR_UPLOAD_CHUNK_MB").ok().and_then(|v| v.trim().parse::<usize>().ok()).unwrap_or(4) << 20
    })
}

// Number of mip levels for a w x h texture (down to 1x1).
pub(crate) fn mip_chain_len(w: u32, h: u32) -> u32 {
    32 - w.max(h).max(1).leading_zeros()
}

// Upload an RGBA8 image and its box-filtered mip chain into one array layer.
pub(crate) fn write_rgba8_mip_chain(
    queue: &wgpu::Queue,
    texture: &wgpu::Texture,
    layer: u32,
    width: u32,
    height: u32,
    mip_level_count: u32,
    base: &[u8],
) {
    let mut level = base.to_vec();
    let (mut lw, mut lh) = (width, height);
    for mip in 0..mip_level_count {
        crate::upload_stats::add(crate::upload_stats::Kind::Texture, level.len());
        queue.write_texture(
            wgpu::TexelCopyTextureInfo {
                texture,
                mip_level: mip,
                origin: wgpu::Origin3d {
                    x: 0,
                    y: 0,
                    z: layer,
                },
                aspect: wgpu::TextureAspect::All,
            },
            &level,
            wgpu::TexelCopyBufferLayout {
                offset: 0,
                bytes_per_row: Some(lw * 4),
                rows_per_image: Some(lh),
            },
            wgpu::Extent3d {
                width: lw,
                height: lh,
                depth_or_array_layers: 1,
            },
        );
        if mip + 1 < mip_level_count {
            // GPU mip extents round down, including odd-sized source images.
            // Rounding up overran the allocated mip (e.g. 1230 -> 615 -> 307).
            let (nw, nh) = ((lw / 2).max(1), (lh / 2).max(1));
            level = downsample_rgba8(&level, lw, lh, nw, nh);
            lw = nw;
            lh = nh;
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn odd_sized_rgba_mips_fit_gpu_texture_extents() {
        let Some((device, queue)) = crate::gfx3d::cull::tests::headless() else {
            eprintln!("SKIP odd-sized mip validation: no headless GPU");
            return;
        };
        let scope = device.push_error_scope(wgpu::ErrorFilter::Validation);
        for (width, height) in [(1230, 1278), (5, 7), (1, 7)] {
            let levels = mip_chain_len(width, height);
            let texture = device.create_texture(&wgpu::TextureDescriptor {
                label: Some("odd_sized_menu_picture"),
                size: wgpu::Extent3d { width, height, depth_or_array_layers: 1 },
                mip_level_count: levels,
                sample_count: 1,
                dimension: wgpu::TextureDimension::D2,
                format: wgpu::TextureFormat::Rgba8Unorm,
                usage: wgpu::TextureUsages::COPY_DST | wgpu::TextureUsages::TEXTURE_BINDING,
                view_formats: &[],
            });
            let pixels = vec![255; (width * height * 4) as usize];
            write_rgba8_mip_chain(&queue, &texture, 0, width, height, levels, &pixels);
        }
        assert!(pollster::block_on(scope.pop()).is_none());
    }

    #[test]
    fn mutation_results_distinguish_success_from_refused_texture_operations() {
        let Some((device, queue)) = bindless_headless() else { return; };
        let mut textures = shared(&device, &queue);
        assert!(!textures.update_rgba(&queue, 0, &[1, 2, 3, 4]));
        assert!(!textures.destroy(0));
        assert!(!textures.slot_release(0));
        let lease = textures.slot_acquire();
        assert_ne!(lease, 0);
        let first = textures.create_in_slot(&device, &queue, &data(&[1, 2, 3, 4]), lease);
        assert_ne!(first, 0);
        assert!(!textures.update_rgba(&queue, first, &[1, 2, 3]));
        assert!(textures.update_rgba(&queue, first, &[4, 3, 2, 1]));
        let replacement = textures.create_in_slot(
            &device, &queue, &data(&[5, 6, 7, 8]), lease);
        assert_ne!(replacement, 0);
        assert!(textures.destroy(first), "old handle exists despite replacement");
        assert!(!textures.destroy(first), "stale handle is not a mutation");
        assert!(textures.slot_release(lease));
        assert!(!textures.slot_release(lease));
        assert!(textures.destroy(replacement));
    }

    // A 1x1 RGBA8 upload, so a slot's identity is readable as a colour.
    fn texel(rgba: [u8; 4]) -> Vec<u8> {
        rgba.to_vec()
    }

    fn data(bytes: &[u8]) -> TextureData<'_> {
        TextureData {
            width: 1,
            height: 1,
            format: TextureFormat::Rgba8,
            mip_count: 1,
            gen_mips: false,
            bytes,
        }
    }

    // Headless device WITH the bindless features SharedTextures needs. Returns None (test
    // skips) when there is no adapter or the adapter cannot do binding arrays -- the same
    // convention as gfx3d::cull::tests::headless.
    fn bindless_headless() -> Option<(wgpu::Device, wgpu::Queue)> {
        bindless_headless_bc(false)
    }

    fn bindless_headless_bc(bc: bool) -> Option<(wgpu::Device, wgpu::Queue)> {
        let instance =
            wgpu::Instance::new(wgpu::InstanceDescriptor::new_without_display_handle_from_env());
        let adapter = pollster::block_on(instance.request_adapter(&wgpu::RequestAdapterOptions {
            power_preference: wgpu::PowerPreference::default(),
            compatible_surface: None,
            force_fallback_adapter: false,
            apply_limit_buckets: false,
        }))
        .ok()?;
        let needed = wgpu::Features::TEXTURE_BINDING_ARRAY
            | wgpu::Features::SAMPLED_TEXTURE_AND_STORAGE_BUFFER_ARRAY_NON_UNIFORM_INDEXING
            | if bc { wgpu::Features::TEXTURE_COMPRESSION_BC } else { wgpu::Features::empty() };
        if !adapter.features().contains(needed) {
            return None;
        }
        // The binding-array limit defaults to 0, so it must be asked for explicitly or the
        // bindless layout fails validation -- the same request lib.rs makes at startup.
        let mut limits = wgpu::Limits::default();
        limits.max_binding_array_elements_per_shader_stage = SLOTS + 8;
        // SharedTextures also builds an 8-sampler binding array.
        limits.max_binding_array_sampler_elements_per_shader_stage = 8;
        let have = adapter.limits();
        if have.max_binding_array_elements_per_shader_stage
            < limits.max_binding_array_elements_per_shader_stage
            || have.max_binding_array_sampler_elements_per_shader_stage
                < limits.max_binding_array_sampler_elements_per_shader_stage
        {
            return None;
        }
        pollster::block_on(adapter.request_device(&wgpu::DeviceDescriptor {
            required_features: needed,
            required_limits: limits,
            ..Default::default()
        }))
        .ok()
    }

    // Small enough to keep the probe cheap, large enough that slot reuse is observable.
    const SLOTS: u32 = 64;

    fn shared(device: &wgpu::Device, queue: &wgpu::Queue) -> SharedTextures {
        SharedTextures::new(device, queue, false, SLOTS, false, &LogSink::none())
    }

    // Render one pixel by sampling the REAL bindless bind group at `slot`, exactly as the
    // lit-mesh fragment shader does. This is the point of the test: asserting on
    // `texture_slot()` alone would only prove this module's own bookkeeping, not that the
    // GPU sees the right texels behind that index.
    fn sample_slot(device: &wgpu::Device, queue: &wgpu::Queue, shared: &SharedTextures, slot: u32) -> [u8; 4] {
        sample_binding(device, queue, shared, slot, None)
    }

    fn sample_binding(
        device: &wgpu::Device,
        queue: &wgpu::Queue,
        shared: &SharedTextures,
        slot: u32,
        single_handle: Option<u64>,
    ) -> [u8; 4] {
        sample_binding_with_filter(device, queue, shared, slot, single_handle, false)
    }

    fn sample_binding_with_filter(device: &wgpu::Device, queue: &wgpu::Queue,
        shared: &SharedTextures, slot: u32, single_handle: Option<u64>, filtered: bool) -> [u8; 4] {
        let shader = device.create_shader_module(wgpu::ShaderModuleDescriptor {
            label: Some("bindless_probe"),
            source: wgpu::ShaderSource::Wgsl(
                {
                    let source = r#"
enable wgpu_binding_array;
@group(0) @binding(0) var textures: binding_array<texture_2d<f32>>;
// vec4 so the uniform block is exactly 16 bytes; only .x is meaningful.
struct Which { slot: vec4<u32> };
@group(1) @binding(0) var<uniform> which: Which;

@vertex
fn vs(@builtin(vertex_index) i: u32) -> @builtin(position) vec4<f32> {
    // One full-viewport triangle; the target is 1x1 so any covering triangle works.
    var p = array<vec2<f32>, 3>(
        vec2<f32>(-1.0, -1.0), vec2<f32>(3.0, -1.0), vec2<f32>(-1.0, 3.0));
    return vec4<f32>(p[i], 0.0, 1.0);
}

@fragment
fn fs() -> @location(0) vec4<f32> {
    return textureLoad(textures[which.slot.x], vec2<i32>(0, 0), 0);
}
"#;
                    if single_handle.is_some() {
                        source.replace("binding_array<texture_2d<f32>>", "texture_2d<f32>")
                            .replace("textures[which.slot.x]", "textures").into()
                    } else if filtered {
                        source.replace("// vec4 so", "@group(2) @binding(0) var samplers: binding_array<sampler>;\n// vec4 so")
                            .replace("textureLoad(textures[which.slot.x], vec2<i32>(0, 0), 0)",
                                     "textureSampleLevel(textures[which.slot.x], samplers[0], vec2<f32>(0.5), 0.0)").into()
                    } else { source.into() }
                },
            ),
        });

        let which_layout = device.create_bind_group_layout(&wgpu::BindGroupLayoutDescriptor {
            label: None,
            entries: &[wgpu::BindGroupLayoutEntry {
                binding: 0,
                visibility: wgpu::ShaderStages::FRAGMENT,
                ty: wgpu::BindingType::Buffer {
                    ty: wgpu::BufferBindingType::Uniform,
                    has_dynamic_offset: false,
                    min_binding_size: None,
                },
                count: None,
            }],
        });
        let which_buf = device.create_buffer(&wgpu::BufferDescriptor {
            label: None,
            size: 16,
            usage: wgpu::BufferUsages::UNIFORM | wgpu::BufferUsages::COPY_DST,
            mapped_at_creation: false,
        });
        queue.write_buffer(&which_buf, 0, bytemuck::cast_slice(&[slot, 0u32, 0, 0]));
        let which_bind = device.create_bind_group(&wgpu::BindGroupDescriptor {
            label: None,
            layout: &which_layout,
            entries: &[wgpu::BindGroupEntry {
                binding: 0,
                resource: which_buf.as_entire_binding(),
            }],
        });

        let pipeline_layout = device.create_pipeline_layout(&wgpu::PipelineLayoutDescriptor {
            label: None,
            bind_group_layouts: &if filtered {
                vec![Some(&shared.bindless_layout), Some(&which_layout), Some(&shared.sampler_array_layout)]
            } else { vec![Some(if single_handle.is_some() { &shared.texture_layout } else { &shared.bindless_layout }), Some(&which_layout)] },
            immediate_size: 0,
        });
        let pipeline = device.create_render_pipeline(&wgpu::RenderPipelineDescriptor {
            label: None,
            layout: Some(&pipeline_layout),
            vertex: wgpu::VertexState {
                module: &shader,
                entry_point: Some("vs"),
                compilation_options: Default::default(),
                buffers: &[],
            },
            fragment: Some(wgpu::FragmentState {
                module: &shader,
                entry_point: Some("fs"),
                compilation_options: Default::default(),
                targets: &[Some(wgpu::TextureFormat::Rgba8Unorm.into())],
            }),
            primitive: Default::default(),
            depth_stencil: None,
            multisample: Default::default(),
            multiview_mask: None,
            cache: crate::pipeline_cache::get(&device),
        });

        let target = device.create_texture(&wgpu::TextureDescriptor {
            label: None,
            size: wgpu::Extent3d {
                width: 1,
                height: 1,
                depth_or_array_layers: 1,
            },
            mip_level_count: 1,
            sample_count: 1,
            dimension: wgpu::TextureDimension::D2,
            format: wgpu::TextureFormat::Rgba8Unorm,
            usage: wgpu::TextureUsages::RENDER_ATTACHMENT | wgpu::TextureUsages::COPY_SRC,
            view_formats: &[],
        });
        let target_view = target.create_view(&wgpu::TextureViewDescriptor::default());
        // 256 is the minimum bytes_per_row for a texture->buffer copy.
        let readback = device.create_buffer(&wgpu::BufferDescriptor {
            label: None,
            size: 256,
            usage: wgpu::BufferUsages::COPY_DST | wgpu::BufferUsages::MAP_READ,
            mapped_at_creation: false,
        });

        let mut enc =
            device.create_command_encoder(&wgpu::CommandEncoderDescriptor { label: None });
        {
            let mut pass = enc.begin_render_pass(&wgpu::RenderPassDescriptor {
                label: None,
                color_attachments: &[Some(wgpu::RenderPassColorAttachment {
                    view: &target_view,
                    depth_slice: None,
                    resolve_target: None,
                    ops: wgpu::Operations {
                        load: wgpu::LoadOp::Clear(wgpu::Color::BLACK),
                        store: wgpu::StoreOp::Store,
                    },
                })],
                depth_stencil_attachment: None,
                timestamp_writes: None,
                occlusion_query_set: None,
                multiview_mask: None,
            });
            pass.set_pipeline(&pipeline);
            pass.set_bind_group(0, single_handle.map_or_else(|| shared.bindless_bind(), |h| shared.texture_bind(device, h)), &[]);
            pass.set_bind_group(1, &which_bind, &[]);
            if filtered { pass.set_bind_group(2, shared.sampler_array_bind(), &[]); }
            pass.draw(0..3, 0..1);
        }
        enc.copy_texture_to_buffer(
            wgpu::TexelCopyTextureInfo {
                texture: &target,
                mip_level: 0,
                origin: wgpu::Origin3d::ZERO,
                aspect: wgpu::TextureAspect::All,
            },
            wgpu::TexelCopyBufferInfo {
                buffer: &readback,
                layout: wgpu::TexelCopyBufferLayout {
                    offset: 0,
                    bytes_per_row: Some(256),
                    rows_per_image: Some(1),
                },
            },
            wgpu::Extent3d {
                width: 1,
                height: 1,
                depth_or_array_layers: 1,
            },
        );
        queue.submit(std::iter::once(enc.finish()));

        let slice = readback.slice(..);
        let (tx, rx) = std::sync::mpsc::channel();
        slice.map_async(wgpu::MapMode::Read, move |r| {
            let _ = tx.send(r);
        });
        device.poll(wgpu::PollType::wait_indefinitely()).unwrap();
        rx.recv().unwrap().unwrap();
        let mapped = slice.get_mapped_range().expect("wgpu: mapped range of a mapped buffer");
        [mapped[0], mapped[1], mapped[2], mapped[3]]
    }

    #[test]
    fn default_eager_single_texture_group_samples_replacement_and_reuses_first_binding() {
        single_texture_group_samples_replacement(false);
    }

    #[test]
    fn lazy_single_texture_group_samples_replacement_and_reuses_first_binding() {
        single_texture_group_samples_replacement(true);
    }

    fn single_texture_group_samples_replacement(lazy: bool) {
        if lazy_texture_bind_groups_enabled() != lazy {
            eprintln!("SKIP single_texture_group: requested lazy={lazy} differs from cached WGR_LAZY_TEXTURE_BIND_GROUPS; use a fresh process");
            return;
        }
        let Some((device, queue)) = bindless_headless() else {
            eprintln!("SKIP single_texture_group lazy={lazy}: no adapter/device with required bindless capabilities");
            return;
        };
        let mut shared = shared(&device, &queue);
        let lease = shared.slot_acquire();
        let red = texel([255, 0, 0, 255]);
        let green = texel([0, 255, 0, 255]);
        let old = shared.create_in_slot(&device, &queue, &data(&red), lease);
        assert_ne!(old, 0);
        assert_eq!(shared.registry.get(old).unwrap().bind_group.get().is_none(), lazy);
        assert_eq!(sample_binding(&device, &queue, &shared, 0, Some(old)), [255, 0, 0, 255]);
        assert!(shared.registry.get(old).unwrap().bind_group.get().is_some());
        assert!(std::ptr::eq(shared.texture_bind(&device, old), shared.texture_bind(&device, old)));
        let replacement = shared.create_in_slot(&device, &queue, &data(&green), lease);
        assert_ne!(replacement, 0);
        assert_eq!(shared.texture_slot(replacement), lease);
        assert_eq!(shared.registry.get(replacement).unwrap().bind_group.get().is_none(), lazy);
        assert_eq!(sample_binding(&device, &queue, &shared, 0, Some(replacement)), [0, 255, 0, 255]);
        assert!(!std::ptr::eq(shared.texture_bind(&device, old), shared.texture_bind(&device, replacement)));
        // Old per-image direct group must still sample its own image; a lease
        // replacement only changes the bindless route, not old handle identity.
        assert_eq!(sample_binding(&device, &queue, &shared, 0, Some(old)), [255, 0, 0, 255]);
        shared.destroy(old);
        assert_eq!(sample_binding(&device, &queue, &shared, 0, Some(old)), [255, 255, 255, 255]);
        assert_eq!(sample_binding(&device, &queue, &shared, 0, Some(replacement)), [0, 255, 0, 255]);
        shared.destroy(replacement);
        assert!(std::ptr::eq(shared.texture_bind(&device, replacement), &shared.white_bind));
        assert_eq!(sample_binding(&device, &queue, &shared, 0, Some(replacement)), [255, 255, 255, 255]);
    }

    // THE invariant REN-RES-001 exists for: a model bakes a slot index once, the texture is
    // evicted and re-uploaded, and the model must still sample ITS OWN texture.
    //
    // The "model" here is `baked` -- the integer wgr_model_register would have stored. It is
    // captured BEFORE the eviction and never refreshed, which is precisely the situation
    // cull.rs's append-only material table leaves a registered model in.
    #[test]
    fn leased_slot_replacement_survives_old_handle_retirement() {
        let Some((device, queue)) = bindless_headless() else { return; };
        let mut shared = shared(&device, &queue);
        let red = texel([255, 0, 0, 255]);
        let green = texel([0, 255, 0, 255]);
        let lease = shared.slot_acquire();
        let old = shared.create_in_slot(&device, &queue, &data(&red), lease);
        let replacement = shared.create_in_slot(&device, &queue, &data(&green), lease);
        assert_ne!(old, 0);
        assert_ne!(replacement, 0);
        shared.ensure_bindless(&device);
        assert_eq!(sample_slot(&device, &queue, &shared, lease), [0, 255, 0, 255]);
        // Upload first, retire second: the old handle must not erase its replacement.
        shared.destroy(old);
        assert!(shared.retired_payload_bytes() > 0);
        shared.ensure_bindless(&device);
        assert_eq!(sample_slot(&device, &queue, &shared, lease), [0, 255, 0, 255]);
        shared.frame_submitted(&queue);
        device.poll(wgpu::PollType::wait_indefinitely()).unwrap();
        assert_eq!(shared.retired_payload_bytes(), 0);
        shared.destroy(old); // a stale duplicate retire must also be harmless
        shared.destroy(replacement);
        shared.ensure_bindless(&device);
        assert_eq!(sample_slot(&device, &queue, &shared, lease), [255, 255, 255, 255]);
    }

    #[test]
    fn leased_slot_survives_evict_and_reupload() {
        let Some((device, queue)) = bindless_headless() else {
            return;
        };
        let mut shared = shared(&device, &queue);

        let red = texel([0xFF, 0x00, 0x00, 0xFF]);
        let lease = shared.slot_acquire();
        assert_ne!(lease, 0, "a fresh 64-slot array must have a lease to give");
        let handle = shared.create_in_slot(&device, &queue, &data(&red), lease);
        assert_ne!(handle, 0);

        // What a model registered NOW would bake, permanently.
        let baked = shared.texture_slot(handle);
        assert_eq!(baked, lease);
        shared.ensure_bindless(&device);
        assert_eq!(
            sample_slot(&device, &queue, &shared, baked),
            [0xFF, 0x00, 0x00, 0xFF],
            "the baked slot must show the texture before eviction (guards a vacuous test)"
        );

        // Evict. The model is untouched and still holds `baked`.
        shared.destroy(handle);
        shared.ensure_bindless(&device);
        assert_eq!(
            sample_slot(&device, &queue, &shared, baked),
            [0xFF, 0xFF, 0xFF, 0xFF],
            "an evicted texture's slot must fall back to white, not to stale texels"
        );

        // Re-upload the same logical texture into its lease.
        let handle2 = shared.create_in_slot(&device, &queue, &data(&red), lease);
        assert_ne!(handle2, 0);
        assert_ne!(handle2, handle, "a re-upload is a NEW handle");
        assert_eq!(
            shared.texture_slot(handle2),
            baked,
            "...but it must reclaim the SAME slot the model baked"
        );
        shared.ensure_bindless(&device);
        assert_eq!(
            sample_slot(&device, &queue, &shared, baked),
            [0xFF, 0x00, 0x00, 0xFF],
            "the model must sample its own texture again after re-upload"
        );
    }

    // The other half, and the one that was silently WRONG rather than merely white: a
    // texture uploaded while another is evicted must never inherit the evicted one's slot.
    // Before REN-RES-001 `destroy` pushed the slot onto a LIFO free list that the next
    // upload popped first, so this was not a rare race -- it was the guaranteed outcome.
    #[test]
    fn evicted_slot_is_never_inherited_by_another_texture() {
        let Some((device, queue)) = bindless_headless() else {
            return;
        };
        let mut shared = shared(&device, &queue);

        let red = texel([0xFF, 0x00, 0x00, 0xFF]);
        let green = texel([0x00, 0xFF, 0x00, 0xFF]);

        let lease = shared.slot_acquire();
        let a = shared.create_in_slot(&device, &queue, &data(&red), lease);
        let baked = shared.texture_slot(a);
        shared.destroy(a); // evicted; the model still holds `baked`

        // An unrelated texture arrives in between -- the next upload, which is exactly the
        // one that used to be handed the recycled slot.
        let b = shared.create(&device, &queue, &data(&green));
        assert_ne!(b, 0);
        assert_ne!(
            shared.texture_slot(b),
            baked,
            "an unrelated upload must not be handed a leased slot"
        );

        shared.ensure_bindless(&device);
        assert_eq!(
            sample_slot(&device, &queue, &shared, baked),
            [0xFF, 0xFF, 0xFF, 0xFF],
            "the model's slot must be white, NOT the stranger's green"
        );
        assert_eq!(
            sample_slot(&device, &queue, &shared, shared.texture_slot(b)),
            [0x00, 0xFF, 0x00, 0xFF],
            "and the stranger must still be sampleable at its own slot"
        );

        // The re-upload still lands correctly with a stranger in the array.
        let a2 = shared.create_in_slot(&device, &queue, &data(&red), lease);
        assert_eq!(shared.texture_slot(a2), baked);
        shared.ensure_bindless(&device);
        assert_eq!(
            sample_slot(&device, &queue, &shared, baked),
            [0xFF, 0x00, 0x00, 0xFF]
        );
    }

    // Nothing changes for a texture that never takes a lease: slots are still recycled, so
    // the array stays as dense as it was. This is the "invisible except under memory
    // pressure" half of the requirement.
    //
    // "Recycled" means AT THE SUBMIT BOUNDARY, not immediately: an unleased slot is
    // parked in bindless_retired until frame_submitted(), because material buffers and
    // already-encoded draws of THIS frame still carry the index. The two rules compose
    // -- lease decides WHETHER a slot ever returns, the retire decides WHEN -- so this
    // test drives the frame boundary the renderer drives after every queue submit.
    #[test]
    fn unleased_slots_are_still_recycled() {
        let Some((device, queue)) = bindless_headless() else {
            return;
        };
        let mut shared = shared(&device, &queue);
        let red = texel([0xFF, 0x00, 0x00, 0xFF]);

        let a = shared.create(&device, &queue, &data(&red));
        let slot_a = shared.texture_slot(a);
        assert_ne!(slot_a, 0);
        shared.destroy(a);
        // The within-frame half of the rule has its own test
        // (destroyed_slot_is_not_reused_until_frame_submitted); here we only drive the
        // boundary and assert the slot does come back afterwards.
        shared.frame_submitted(&queue);
        let b = shared.create(&device, &queue, &data(&red));
        assert_eq!(
            shared.texture_slot(b),
            slot_a,
            "after the submit boundary an unleased slot is recycled, exactly as before"
        );
    }

    // A released lease rejoins the free list, so slot space is bounded by live texture
    // NAMES rather than leaking one slot per evict/re-upload cycle.
    #[test]
    fn released_lease_returns_to_the_pool() {
        let Some((device, queue)) = bindless_headless() else {
            return;
        };
        let mut shared = shared(&device, &queue);
        let red = texel([0xFF, 0x00, 0x00, 0xFF]);

        let lease = shared.slot_acquire();
        let a = shared.create_in_slot(&device, &queue, &data(&red), lease);
        shared.destroy(a);
        shared.slot_release(lease);

        let b = shared.create(&device, &queue, &data(&red));
        assert_eq!(
            shared.texture_slot(b),
            lease,
            "a released lease must be reusable"
        );
        // Double release must not corrupt the free list.
        shared.slot_release(lease);
        shared.slot_release(lease);
        let c = shared.create(&device, &queue, &data(&red));
        assert_ne!(shared.texture_slot(c), shared.texture_slot(b));
    }

    // Cap exhaustion must degrade, not fail: `create_in_slot` with no lease is `create`.
    #[test]
    fn zero_lease_degrades_to_plain_create() {
        let Some((device, queue)) = bindless_headless() else {
            return;
        };
        let mut shared = shared(&device, &queue);
        let red = texel([0xFF, 0x00, 0x00, 0xFF]);

        let handle = shared.create_in_slot(&device, &queue, &data(&red), 0);
        assert_ne!(handle, 0, "a zero lease must still upload the texture");
        let slot = shared.texture_slot(handle);
        assert_ne!(slot, 0);
        shared.ensure_bindless(&device);
        assert_eq!(
            sample_slot(&device, &queue, &shared, slot),
            [0xFF, 0x00, 0x00, 0xFF]
        );
        // And an unknown (never-leased) index behaves the same way rather than writing
        // into someone else's slot.
        let other = shared.create_in_slot(&device, &queue, &data(&red), 61);
        assert_ne!(other, 0);
        assert_ne!(shared.texture_slot(other), 61);
    }

    // Independently constructed BC7 mode 6 solid block, even RGBA endpoints.
    fn bc7_solid(rgba: [u8; 4]) -> Vec<u8> {
        let mut out = vec![0u8;16]; let mut bit = 0;
        let mut write = |value:u32, count:usize| {
            for i in 0..count { out[bit/8] |= (((value>>i)&1) as u8) << (bit%8); bit+=1; }
        };
        write(64,7);
        for c in rgba { assert_eq!(c&1,0); write((c/2) as u32,7); write((c/2) as u32,7); }
        write(0,1); write(0,1); write(0,3);
        for _ in 1..16 { write(0,4); }
        out
    }
    fn bc7_data(bytes:&[u8], width:u32) -> TextureData<'_> {
        TextureData { width,height:4,format:TextureFormat::Bc7,mip_count:1,gen_mips:false,bytes }
    }

    #[test]
    fn native_srgb_alias_filters_before_decode_and_keeps_alpha_linear() {
        let Some((device,queue))=bindless_headless_bc(true) else { return; };
        let mut st=SharedTextures::new(&device,&queue,true,SLOTS,false,&LogSink::none());
        let mut bytes=bc7_solid([0,0,0,64]); bytes.extend(bc7_solid([254,254,254,192]));
        let h=st.create(&device,&queue,&bc7_data(&bytes,8)); let linear=st.texture_slot(h);
        let before=st.residency(); let alias=st.srgb_slot(h).unwrap();
        assert_eq!(before,st.residency(),"view aliases must not allocate pixels or registry handles");
        assert_eq!(st.srgb_slot(h),Some(alias)); assert_ne!(alias,linear);
        st.ensure_bindless(&device);
        let raw=sample_binding_with_filter(&device,&queue,&st,linear,None,true);
        let corrected=sample_binding_with_filter(&device,&queue,&st,alias,None,true);
        // Mean of decoded endpoints ~.495; decode(mean encoded endpoints) ~.212.
        // Raw output is encoded values; the corrected sample is already linear.
        assert!((corrected[0] as i32-126).abs()<=2, "{corrected:?}");
        let decoded_after_filter=((raw[0] as f32/255.0+0.055)/1.055).powf(2.4);
        assert!((corrected[0] as f32/255.0-decoded_after_filter).abs()>0.25);
        assert!((corrected[3] as i32-128).abs()<=1);
        assert_eq!(corrected[3],raw[3],"roughness alpha has no sRGB transfer");
        let middle=bc7_solid([128,128,128,200]);
        let h2=st.create(&device,&queue,&bc7_data(&middle,4)); let a2=st.srgb_slot(h2).unwrap();
        st.ensure_bindless(&device);
        assert_eq!(sample_slot(&device,&queue,&st,st.texture_slot(h2)),[128,128,128,200]);
        let c=sample_slot(&device,&queue,&st,a2);
        assert!((c[0] as i32-55).abs()<=1); assert_eq!(c[3],200);
    }

    #[test]
    fn native_srgb_alias_lease_upload_eviction_generation_and_cap() {
        let Some((device,queue))=bindless_headless_bc(true) else { return; };
        let mut st=SharedTextures::new(&device,&queue,true,SLOTS,false,&LogSink::none());
        let bytes=bc7_solid([128,128,128,200]); let lease=st.slot_acquire();
        let first=st.create_in_slot(&device,&queue,&bc7_data(&bytes,4),lease);
        let alias=st.srgb_slot(first).unwrap();
        // Invalid replacement must leave both views unchanged.
        let bad=TextureData {width:0,..bc7_data(&bytes,4)};
        assert_eq!(st.create_in_slot(&device,&queue,&bad,lease),0);
        assert_eq!(st.srgb_slot(first),Some(alias));
        let replacement_bytes=bc7_solid([96,96,96,100]);
        let replacement=st.create_in_slot(&device,&queue,&bc7_data(&replacement_bytes,4),lease);
        assert_eq!(st.srgb_slot(replacement),Some(alias));
        assert!(st.destroy(first)); assert!(!st.destroy(first));
        st.ensure_bindless(&device);
        let c=sample_slot(&device,&queue,&st,alias); assert!((c[0] as i32-30).abs()<=1); assert_eq!(c[3],100);
        assert!(st.destroy(replacement)); assert_eq!(st.srgb_slot(replacement),None);
        st.ensure_bindless(&device); assert_eq!(sample_slot(&device,&queue,&st,alias),[255;4]);
        let reuploaded=st.create_in_slot(&device,&queue,&bc7_data(&bytes,4),lease);
        assert_eq!(st.srgb_slot(reuploaded),Some(alias));
        assert!(st.slot_release(lease));
        assert!(!st.bindless_free.contains(&alias),"alias retirement waits for submission");
        assert!(st.bindless_retired.contains(&alias));
        let rgba=st.create(&device,&queue,&data(&[20,40,60,255]));
        assert_eq!(st.srgb_slot(rgba),None);
        assert_eq!(st.srgb_slot(reuploaded),None,"released generation cannot borrow another occupant");
        st.frame_submitted(&queue); assert!(st.bindless_free.contains(&alias));
        assert!(st.destroy(reuploaded));
        let mut cap=SharedTextures::new(&device,&queue,true,2,false,&LogSink::none());
        let h=cap.create(&device,&queue,&bc7_data(&bytes,4));
        assert_ne!(h,0); assert_eq!(cap.srgb_slot(h),None);
        assert_eq!(cap.bindless_slots.len(),2); assert_eq!(cap.residency(),(16,1));
        let mut unleased=SharedTextures::new(&device,&queue,true,SLOTS,false,&LogSink::none());
        let h=unleased.create(&device,&queue,&bc7_data(&bytes,4));let a=unleased.srgb_slot(h).unwrap();
        assert!(unleased.destroy(h)); assert!(unleased.srgb_aliases.is_empty());
        assert!(unleased.bindless_retired.contains(&a));
    }

}

// 2x2 box-filter downsample of an RGBA8 image to (nw, nh).
fn downsample_rgba8(src: &[u8], sw: u32, sh: u32, nw: u32, nh: u32) -> Vec<u8> {
    let mut out = vec![0u8; (nw * nh * 4) as usize];
    for y in 0..nh {
        let y0 = (y * 2).min(sh - 1);
        let y1 = (y * 2 + 1).min(sh - 1);
        for x in 0..nw {
            let x0 = (x * 2).min(sw - 1);
            let x1 = (x * 2 + 1).min(sw - 1);
            let p = |px: u32, py: u32, c: usize| src[((py * sw + px) * 4) as usize + c] as u32;
            let o = ((y * nw + x) * 4) as usize;
            for c in 0..4 {
                out[o + c] =
                    ((p(x0, y0, c) + p(x1, y0, c) + p(x0, y1, c) + p(x1, y1, c) + 2) / 4) as u8;
            }
        }
    }
    out
}

#[cfg(test)]
mod slot_lease_tests {
    use super::*;

    fn shared(device: &wgpu::Device, queue: &wgpu::Queue) -> SharedTextures {
        SharedTextures::new(
            device,
            queue,
            false,
            64,
            false,
            &crate::log::LogSink::none(),
        )
    }

    // The bindless layout needs TEXTURE_BINDING_ARRAY, which the default headless
    // device does not enable; request it explicitly (skip when unsupported).
    fn headless_bindless() -> Option<(wgpu::Device, wgpu::Queue)> {
        let instance =
            wgpu::Instance::new(wgpu::InstanceDescriptor::new_without_display_handle_from_env());
        let adapter = pollster::block_on(instance.request_adapter(&wgpu::RequestAdapterOptions {
            power_preference: wgpu::PowerPreference::default(),
            compatible_surface: None,
            force_fallback_adapter: false,
            apply_limit_buckets: false,
        }))
        .ok()?;
        if !adapter
            .features()
            .contains(wgpu::Features::TEXTURE_BINDING_ARRAY)
        {
            return None;
        }
        let mut limits = wgpu::Limits::default();
        limits.max_binding_array_elements_per_shader_stage = 64;
        limits.max_binding_array_sampler_elements_per_shader_stage = 8;
        let desc = wgpu::DeviceDescriptor {
            required_features: wgpu::Features::TEXTURE_BINDING_ARRAY,
            required_limits: limits,
            ..Default::default()
        };
        pollster::block_on(adapter.request_device(&desc)).ok()
    }

    fn tex_1x1() -> [u8; 4] {
        [255, 0, 0, 255]
    }

    // A destroyed texture's bindless slot must NOT be handed to a create within the
    // same frame: material buffers and already-encoded draws still carry the slot
    // index, and reuse would make them sample the new (wrong) texture instead of the
    // white fallback. Only frame_submitted() makes the slot reusable.
    #[test]
    fn destroyed_slot_is_not_reused_until_frame_submitted() {
        let Some((device, queue)) = headless_bindless() else {
            return;
        };
        let mut st = shared(&device, &queue);
        let bytes = tex_1x1();
        let data = TextureData {
            width: 1,
            height: 1,
            format: TextureFormat::Rgba8,
            mip_count: 1,
            gen_mips: false,
            bytes: &bytes,
        };
        let a = st.create(&device, &queue, &data);
        assert_ne!(a, 0);
        let slot_a = st.texture_slot(a);
        assert_ne!(slot_a, 0, "a real texture gets a non-fallback slot");

        st.destroy(a);
        let b = st.create(&device, &queue, &data);
        assert_ne!(b, 0);
        let slot_b = st.texture_slot(b);
        assert_ne!(
            slot_b, slot_a,
            "same-frame create must not reuse the destroyed slot"
        );

        st.frame_submitted(&queue);
        let c = st.create(&device, &queue, &data);
        assert_ne!(c, 0);
        assert_eq!(
            st.texture_slot(c),
            slot_a,
            "after the submit boundary the retired slot is recycled"
        );
    }

    // The registry handle itself stays generation-safe: a destroyed handle resolves
    // to the fallback slot 0, never to whatever texture reused the storage.
    #[test]
    fn destroyed_handle_resolves_to_fallback() {
        let Some((device, queue)) = headless_bindless() else {
            return;
        };
        let mut st = shared(&device, &queue);
        let bytes = tex_1x1();
        let data = TextureData {
            width: 1,
            height: 1,
            format: TextureFormat::Rgba8,
            mip_count: 1,
            gen_mips: false,
            bytes: &bytes,
        };
        let a = st.create(&device, &queue, &data);
        st.destroy(a);
        st.frame_submitted(&queue);
        let b = st.create(&device, &queue, &data);
        assert_ne!(
            a, b,
            "slotmap keys are versioned; the handle is not reissued"
        );
        assert_eq!(st.texture_slot(a), 0, "stale handle falls back to white");
        assert_ne!(st.texture_slot(b), 0);
    }
}
