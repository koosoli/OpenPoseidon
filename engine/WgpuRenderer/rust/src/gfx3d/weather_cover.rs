//! Dedicated physical vertical depth. No artistic AO extent, kernel or publication reuse.
use super::{sky_vis, weather_cover_policy as policy};

pub const CULL_VIEW: usize = sky_vis::DIRECTION_COUNT + 1; // GI owns index5
/// The texel is 2 * extent / BASE_RESOLUTION (0.625 m near, 1.5625 m far), as before PERF-EARTH-SNOW.
pub const BASE_RESOLUTION: u32 = 2048;
/// PERF-EARTH-SNOW: the map's centre steps on a grid of ANCHOR_TEXELS texels (40 m near, 100 m far) instead of
/// following the camera texel by texel, and the map is ANCHOR_TEXELS wider, so the camera's EXTENT always lies
/// inside it on the same texel grid. A map that has not moved and whose geometry has not changed is then the
/// same image, and `Map::decide_reuse` publishes it again instead of drawing it: the two maps were 1.2-2.0 ms of
/// every snowed-in Earth frame (RTX 3070, 720p), drawn whenever any snowline reached the ground.
pub const ANCHOR_TEXELS: u32 = 64;
pub const RESOLUTION: u32 = BASE_RESOLUTION + ANCHOR_TEXELS;
/// Vertical anchor step (m): the box is ANCHOR_HEIGHT taller, so camera +- HEIGHT stays inside it.
pub const ANCHOR_HEIGHT: f32 = 32.0;
pub const EXTENT: f32 = 640.0;
pub const FAR_EXTENT: f32 = 1600.0;
/// Half extent of the near map when only fog asks for it: fog kept out from under a roof
/// 250 m away is still visible, at 600 m it is not, and the smaller box culls in a fraction
/// of the geometry (see `prepare`).
pub const FOG_EXTENT: f32 = 256.0;
pub const FAR_CULL_VIEW: usize = CULL_VIEW + 1;
pub const HEIGHT: f32 = 1024.0;
pub const BIAS_METRES: f32 = 0.08;
/// Half height of the drawn box (HEIGHT plus the vertical anchor slack).
pub const DRAWN_HEIGHT: f32 = HEIGHT + 0.5 * ANCHOR_HEIGHT;
/// A reused map is redrawn at least every this many frames (WGR_WEATHER_COVER_MAX_AGE): what the change log does
/// not see (texture streaming, skinned poses, sway) is then never older than this.
pub const DEFAULT_MAX_AGE: u64 = 60;

/// WGR_WEATHER_COVER_REUSE=0: draw both maps every frame, as before (read every frame: the A/B switch).
pub fn reuse_enabled() -> bool {
    std::env::var("WGR_WEATHER_COVER_REUSE").map(|v| v.trim() != "0").unwrap_or(true)
}
fn max_age() -> u64 {
    static V: std::sync::OnceLock<u64> = std::sync::OnceLock::new();
    *V.get_or_init(|| std::env::var("WGR_WEATHER_COVER_MAX_AGE").ok().and_then(|v| v.trim().parse().ok())
        .unwrap_or(DEFAULT_MAX_AGE).max(1))
}

/// A fresh centre for the map: the camera rounded to half an anchor step (32 texels: a whole number of texels;
/// vertically a whole number of metres), so it starts at most a quarter step from the camera.
pub fn anchor(camera: glam::Vec3, extent: f32) -> glam::Vec3 {
    let half = 0.5 * ANCHOR_TEXELS as f32 * 2.0 * extent / BASE_RESOLUTION as f32;
    let round = |v: f32, q: f32| (v / q).round() * q;
    glam::Vec3::new(round(camera.x, half), round(camera.y, 0.5 * ANCHOR_HEIGHT), round(camera.z, half))
}
/// The centre stays while the camera is within half a step of it (the drawn map's slack): a camera parked on a
/// cell boundary, or wobbling by float noise, keeps one map instead of flipping between two every frame.
pub fn anchor_keeps(camera: glam::Vec3, anchor: glam::Vec3, extent: f32) -> bool {
    let half = 0.5 * ANCHOR_TEXELS as f32 * 2.0 * extent / BASE_RESOLUTION as f32;
    let d = (camera - anchor).abs();
    d.x <= half && d.z <= half && d.y <= 0.5 * ANCHOR_HEIGHT
}
/// Half the drawn map's side for a guaranteed `extent` round the camera.
pub fn drawn_extent(extent: f32) -> f32 {
    extent * RESOLUTION as f32 / BASE_RESOLUTION as f32
}

/// What a drawn map holds: reused only while every field is unchanged.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct Drawn {
    pub view_proj: [f32; 16],
    pub image: u64,
    pub dynamic: u64,
    pub retained: bool,
    /// The drawn box (absolute): min xyz, max xyz.
    pub bounds: [f32; 6],
}
impl Drawn {
    /// Whether a retained change (centre, radius; None = anything) can reach this map.
    pub fn reached_by(&self, change: Option<(glam::Vec3, f32)>) -> bool {
        let Some((c, r)) = change else { return true; };
        if !(c.is_finite() && r.is_finite()) { return true; }
        let b = self.bounds;
        c.x + r >= b[0] && c.y + r >= b[1] && c.z + r >= b[2] && c.x - r <= b[3] && c.y - r <= b[4] && c.z - r <= b[5]
    }
}

/// One direct (non-retained) source of the maps, as content: mesh, range, cutout, flags, skinned or not (not
/// the per-frame palette slot), the orientation and the ABSOLUTE placement (camera-relative translation + camera).
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct DirectKey {
    pub ids: [u64; 2],
    pub range: [u32; 5],
    pub rot: [u32; 12],
    pub conform: [u32; 12],
    pub pos: [f64; 3],
}
pub fn direct_keys(direct: &[(crate::ffi::WgrDraw3D, u32)], camera: [f32; 3], out: &mut Vec<DirectKey>) {
    out.clear();
    for (d, _) in direct {
        let m = &d.world;
        let mut rot = [0u32; 12];
        for (r, v) in rot.iter_mut().zip(&m[..12]) { *r = v.to_bits(); }
        let mut conform = [0u32; 12];
        for (k, v) in [d.conform0, d.conform1, d.conform2].iter().flatten().enumerate() { conform[k] = v.to_bits(); }
        out.push(DirectKey {
            ids: [d.mesh, d.texture_id],
            range: [d.index_begin, d.index_count, d.alpha_ref.to_bits(), d.flags,
                    u32::from(d.palette_slot != crate::ffi::NO_PALETTE)],
            rot, conform,
            pos: std::array::from_fn(|k| m[12 + k] as f64 + camera[k] as f64),
        });
    }
}
/// None when `now` shows what `then` showed (placement to a centimetre: the camera-relative float and the camera
/// do not add up bit for bit as the camera moves); else what differs first (the diagnostic line).
pub fn direct_change(then: &[DirectKey], now: &[DirectKey]) -> Option<&'static str> {
    if then.len() != now.len() { return Some("count"); }
    for (a, b) in then.iter().zip(now) {
        if a.ids != b.ids { return Some("mesh/texture"); }
        if a.range != b.range { return Some("range/flags"); }
        if a.rot != b.rot { return Some("orientation"); }
        if a.conform != b.conform { return Some("conform"); }
        if (0..3).any(|k| (a.pos[k] - b.pos[k]).abs() > 0.01) { return Some("position"); }
    }
    None
}

fn cascade_enabled(master: Option<&str>, far: bool, override_value: Option<&str>) -> bool {
    master != Some("0") && (!far || override_value.is_none() || override_value == Some("1"))
}

fn physical_view(camera: glam::Vec3) -> sky_vis::SkyVisView {
    physical_view_extent(camera, EXTENT)
}
/// Tallest thing that can stand on the highest terrain and take snowline snow: a church tower
/// or a mast. A snowline whose band starts above `world max + this` can reach no surface.
pub const SNOWLINE_OBJECT_MARGIN: f32 = 80.0;

/// The snow input the cover maps should react to. Snowline snow (snow[1] height, snow[2] band,
/// snow[3] depth) counts only if its band reaches below the world's highest terrain plus
/// SNOWLINE_OBJECT_MARGIN. Everon in August carries a 645 m snowline over terrain that never
/// passes ~400 m, and that alone kept both cover maps drawing every frame: 4.2 ms of a 29.6 ms
/// Durras frame for snow that cannot exist. A deposit (snow[0]) always counts; an unknown world
/// height (NaN) changes nothing.
pub fn snow_for_cover(snow: [f32; 4], world_max: f32) -> [f32; 4] {
    if snow[0] > 0.0 || !world_max.is_finite() || !snow.iter().all(|v| v.is_finite()) {
        return snow;
    }
    if snow[1] >= 0.0 && snow[1] - snow[2].max(0.0) > world_max + SNOWLINE_OBJECT_MARGIN {
        return [snow[0], -1.0, 0.0, 0.0];
    }
    snow
}

fn far_for_fog() -> bool {
    static ON: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    *ON.get_or_init(|| std::env::var("WGR_WEATHER_COVER_FAR_FOG").as_deref() == Ok("1"))
}

fn physical_view_extent(camera: glam::Vec3, extent: f32) -> sky_vis::SkyVisView {
    anchored_view(anchor(camera, extent), extent)
}
fn anchored_view(centre: glam::Vec3, extent: f32) -> sky_vis::SkyVisView {
    let settings = sky_vis::SkyVisSettings {
        extent: drawn_extent(extent),
        height: DRAWN_HEIGHT,
        resolution: RESOLUTION,
        kernel: 0.0,
        bias: BIAS_METRES,
        ..Default::default()
    };
    sky_vis::build_view_for(centre, glam::Vec3::Y, &settings)
}

pub struct Map {
    pub far: bool,
    pub extent: f32,
    pub target: Option<(wgpu::Texture, wgpu::TextureView)>,
    pub dummy: wgpu::TextureView,
    pub generation: u64,
    pub frame: u64,
    pub view: Option<sky_vis::SkyVisView>,
    pub identity: policy::Identity,
    pub publication: std::cell::Cell<policy::Publication>,
    pub queue: Option<wgpu::Queue>,
    pub ready_offsets: Vec<u64>,
    pub camera_offset: u32,
    pub direct: Vec<(crate::ffi::WgrDraw3D, u32)>,
    pub direct_complete: bool,
    pub trace: bool,
    pub trace_rows: std::cell::Cell<u32>,
    pub trace_view: std::cell::Cell<Option<[f32;16]>>,
    last_why: Option<(bool, bool, bool, bool, bool)>,
    /// PERF-EARTH-SNOW: the image the target holds (None: nothing trustworthy).
    pub drawn: std::cell::Cell<Option<Drawn>>,
    /// The map this frame asks for (set by `decide_reuse`); stored as `drawn` once it is drawn.
    pub wanted: Option<Drawn>,
    /// This frame republishes `drawn` instead of culling and drawing.
    pub reuse: bool,
    /// A retained change reached `drawn` since it was drawn.
    dirty: bool,
    pub bounds: [f32; 6],
    reuse_stats: (Option<std::time::Instant>, [u64; 6], Option<&'static str>),
    /// The map's centre while the camera stays near it (anchor_keeps), and the extent it was set for.
    anchor: Option<(glam::Vec3, f32)>,
    /// The direct sources the last drawn map showed, and this frame's.
    drawn_direct: Vec<DirectKey>,
    pub frame_direct: Vec<DirectKey>,
}

fn texture(
    device: &wgpu::Device,
    resolution: u32,
    label: &'static str,
) -> (wgpu::Texture, wgpu::TextureView) {
    let texture = device.create_texture(&wgpu::TextureDescriptor {
        label: Some(label),
        size: wgpu::Extent3d {
            width: resolution,
            height: resolution,
            depth_or_array_layers: 1,
        },
        mip_level_count: 1,
        sample_count: 1,
        dimension: wgpu::TextureDimension::D2,
        format: wgpu::TextureFormat::Depth32Float,
        usage: wgpu::TextureUsages::RENDER_ATTACHMENT | wgpu::TextureUsages::TEXTURE_BINDING,
        view_formats: &[],
    });
    let view = texture.create_view(&Default::default());
    (texture, view)
}

impl Map {
    pub fn new(device: &wgpu::Device) -> Self {
        Self::new_cascade(device, false)
    }
    pub fn new_cascade(device: &wgpu::Device, far: bool) -> Self {
        if far {
            let on = cascade_enabled(std::env::var("WGR_WEATHER_COVER").ok().as_deref(), true,
                std::env::var("WGR_WEATHER_COVER_FAR").ok().as_deref());
            eprintln!("[wgr] weather cover far cascade: enabled={} default-on WGR_WEATHER_COVER_FAR=0 disables resolution={} extent={} depthBytes={} scope=registered-retained-and-current-direct",
                on, RESOLUTION, FAR_EXTENT, RESOLUTION as u64 * RESOLUTION as u64 * 4);
        }
        let (_, dummy) = texture(device, 1, "wgr_weather_cover_dummy");
        Self {
            far,
            extent: if far { FAR_EXTENT } else { EXTENT },
            target: None,
            dummy,
            generation: 0,
            frame: 0,
            view: None,
            identity: policy::Identity {
                frame: 0,
                instance_epoch: 0,
                image: 0,
            },
            publication: Default::default(),
            queue: None,
            ready_offsets: Vec::new(),
            camera_offset: 0,
            direct: Vec::new(),
            direct_complete: false,
            trace: std::env::var("WGR_WEATHER_COVER_TRACE").as_deref() == Ok("1"),
            trace_rows: std::cell::Cell::new(0),
            trace_view: std::cell::Cell::new(None),
            last_why: None,
            drawn: std::cell::Cell::new(None),
            wanted: None,
            reuse: false,
            dirty: false,
            bounds: [0.0; 6],
            reuse_stats: (None, [0; 6], None),
            anchor: None,
            drawn_direct: Vec::new(),
            frame_direct: Vec::new(),
        }
    }
    pub fn prepare(
        &mut self,
        device: &wgpu::Device,
        queue: &wgpu::Queue,
        camera: glam::Vec3,
        epoch: u64,
        snow: [f32; 4],
        ground: [f32; 4],
        retained: bool,
        layer_fog: bool,
    ) {
        self.frame = self.frame.wrapping_add(1);
        self.reuse = false;
        self.wanted = None;
        self.ready_offsets.clear();
        self.direct.clear();
        self.direct_complete = true;
        let enabled = cascade_enabled(std::env::var("WGR_WEATHER_COVER").ok().as_deref(), self.far,
            std::env::var("WGR_WEATHER_COVER_FAR").ok().as_deref());
        // Fog alone only needs the NEAR map: it keeps fog out from under roofs and bridges
        // around the camera, and fog inside a house 800 m away is not something anyone sees.
        // The far cascade (1600 m) was drawn for it anyway -- ~2.2 ms of a 29.6 ms Durras frame
        // in dry weather with any landscape fog at all. Rain, wetness and snow keep both.
        // WGR_WEATHER_COVER_FAR_FOG=1 restores the far map for fog.
        let fog_wants_this = layer_fog && (!self.far || far_for_fog());
        // Why the map is (not) drawn, on stderr once per change: "4 ms of weather cover in dry
        // weather" is otherwise a question with no answer in the log.
        let why = (enabled, snow[0] > 0.0, snow[1] >= 0.0 && snow[2] > 0.0 && snow[3] > 0.0, ground[0] > 0.03,
            layer_fog);
        if self.last_why != Some(why) {
            self.last_why = Some(why);
            eprintln!("[wgr] weather cover {}: enabled={} snow={:?} ground={:?} layerFog={} -> {}",
                if self.far { "far" } else { "near" }, enabled, snow, ground, layer_fog,
                if policy::active(enabled, snow, ground) { "ON (snow/wetness)" }
                else if enabled && fog_wants_this { "ON (fog only)" } else { "off" });
        }
        if !(policy::active(enabled, snow, ground) || (enabled && fog_wants_this)) || !camera.is_finite() {
            if self.target.take().is_some() {
                self.generation = self.generation.wrapping_add(1);
            }
            self.view = None;
            self.anchor = None;
            self.drawn.set(None);
            self.publication.get_mut().abort();
            return;
        }
        if self.target.is_none() {
            self.target = Some(texture(device, RESOLUTION, "wgr_physical_weather_cover"));
            self.generation = self.generation.wrapping_add(1);
        }
        let fog_only = !policy::active(enabled, snow, ground);
        let extent = if fog_only && !self.far && !far_for_fog() { FOG_EXTENT.min(self.extent) } else { self.extent };
        let centre = match self.anchor {
            Some((a, e)) if e == extent && anchor_keeps(camera, a, extent) => a,
            _ => anchor(camera, extent),
        };
        self.anchor = Some((centre, extent));
        self.view = Some(anchored_view(centre, extent));
        {
            let (c, e) = (centre, drawn_extent(extent));
            self.bounds = [c.x - e, c.y - DRAWN_HEIGHT, c.z - e, c.x + e, c.y + DRAWN_HEIGHT, c.z + e];
        }
        self.identity = policy::Identity {
            frame: self.frame,
            instance_epoch: epoch,
            image: self.generation,
        };
        self.publication.get_mut().plan(self.identity, retained);
        self.queue = Some(queue.clone());
    }
    pub fn params(&self, ready: bool) -> [f32; 4] {
        [
            if ready { 1.0 } else { 0.0 },
            BIAS_METRES / (2.0 * DRAWN_HEIGHT),
            1.5 / RESOLUTION as f32,
            if self.view.is_some() { 1.0 } else { 0.0 },
        ]
    }
    pub fn trace_changed(&self) -> bool {
        let matrix = self.view.map(|v|v.view_proj.to_cols_array());
        let changed = self.trace_view.get() != matrix;
        if changed { self.trace_view.set(matrix); }
        self.trace && self.view.is_some() && (changed || self.trace_rows.get() < 32)
    }
    /// This frame's retained changes (centre, radius; None = anything), drained once by the renderer.
    pub fn mark_changes(&mut self, changes: &[Option<(glam::Vec3, f32)>]) {
        if let Some(d) = self.drawn.get() {
            if !self.dirty && changes.iter().any(|&c| d.reached_by(c)) { self.dirty = true; }
        }
    }
    /// After the frame's direct sources are known: republish the drawn image when nothing it shows can have
    /// changed, else draw it again (the drawn image is then `wanted`).
    pub fn decide_reuse(&mut self, dynamic: u64, retained: bool) {
        let Some(view) = self.view else { self.reuse = false; self.wanted = None; return; };
        let wanted = Drawn { view_proj: view.view_proj.to_cols_array(), image: self.generation, dynamic,
            retained, bounds: self.bounds };
        let direct = direct_change(&self.drawn_direct, &self.frame_direct);
        let why = reuse_verdict(reuse_enabled() && self.direct_complete, self.drawn.get(), &wanted, self.dirty,
            direct.is_none(), self.frame, self.far, max_age());
        if why == 3 { self.reuse_stats.2 = Some(direct.unwrap_or("dynamic")); }
        self.reuse = why == 0;
        self.wanted = Some(wanted);
        if !self.reuse {
            self.dirty = false;
            std::mem::swap(&mut self.drawn_direct, &mut self.frame_direct);
        }
        let now = std::time::Instant::now();
        let t0 = *self.reuse_stats.0.get_or_insert(now);
        self.reuse_stats.1[why] += 1;
        if now.duration_since(t0).as_secs_f32() >= 10.0 {
            let s = std::mem::take(&mut self.reuse_stats.1);
            eprintln!("[wgr] weather cover {} 10s: reused={} drawn: moved={} retained={} direct={} (last: {}) aged={} off/new={}",
                if self.far { "far" } else { "near" }, s[0], s[1], s[2], s[3], self.reuse_stats.2.take().unwrap_or("-"), s[4], s[5]);
            self.reuse_stats.0 = Some(now);
        }
    }
    pub fn invalidate(&self, camera: Option<&wgpu::Buffer>) {
        self.drawn.set(None);
        let mut p = self.publication.get();
        p.abort();
        self.publication.set(p);
        if let (Some(queue), Some(buffer)) = (&self.queue, camera) {
            for &offset in &self.ready_offsets {
                queue.write_buffer(buffer, offset, bytemuck::cast_slice(&self.params(false)));
            }
        }
    }
}

/// 0 = republish the drawn image; else why it is drawn again: 1 the view or image moved, 2 a retained change
/// reached it, 3 the direct or dynamic sources changed, 4 its age is up, 5 reuse off, sources incomplete or
/// nothing drawn yet.
pub fn reuse_verdict(allowed: bool, drawn: Option<Drawn>, wanted: &Drawn, dirty: bool, direct_same: bool,
                     frame: u64, far: bool, max_age: u64) -> usize {
    let Some(d) = drawn.filter(|_| allowed) else { return 5; };
    let max_age = max_age.max(1);
    if d.view_proj != wanted.view_proj || d.image != wanted.image || d.retained != wanted.retained { 1 }
    else if dirty { 2 }
    else if !direct_same || d.dynamic != wanted.dynamic { 3 }
    else if (frame + if far { max_age / 2 } else { 0 }) % max_age == 0 { 4 }
    else { 0 }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn snowline_above_every_surface_does_not_request_cover_maps() {
        let everon = [0.0, 644.88, 25.0, 0.06];
        assert_eq!(snow_for_cover(everon, 380.0), [0.0, -1.0, 0.0, 0.0]);
        assert!(!policy::active(true, snow_for_cover(everon, 380.0), [0.0; 4]));
        // Reachable by terrain, or by a tower within the margin: unchanged.
        assert_eq!(snow_for_cover(everon, 640.0), everon);
        assert_eq!(snow_for_cover(everon, 560.0), everon);
        // A deposit always counts; unknown height changes nothing.
        assert_eq!(snow_for_cover([0.2, 644.88, 25.0, 0.06], 10.0), [0.2, 644.88, 25.0, 0.06]);
        assert_eq!(snow_for_cover(everon, f32::NAN), everon);
    }
    #[test]
    fn anchored_map_keeps_the_camera_extent_on_the_old_texel_grid() {
        for &(extent, step) in &[(EXTENT, 40.0_f32), (FAR_EXTENT, 100.0), (FOG_EXTENT, 16.0)] {
            let texel = 2.0 * extent / BASE_RESOLUTION as f32;
            assert_eq!(ANCHOR_TEXELS as f32 * texel, step);
            assert_eq!(drawn_extent(extent), extent + 0.5 * step);
            for &cam in &[glam::Vec3::new(5025.0, 144.5, 3725.0), glam::Vec3::new(-12000.3, 1450.0, 9400.7),
                          glam::Vec3::new(6400.0, 260.0, 6400.0), glam::Vec3::new(19.99, -3.0, -0.01)] {
                let a = anchor(cam, extent);
                let d = (a - cam).abs();
                assert!(d.x <= 0.25 * step + 1e-3 && d.z <= 0.25 * step + 1e-3 && d.y <= 0.25 * ANCHOR_HEIGHT, "{cam} {a}");
                // the worst kept centre: half a step off in x and z, half the vertical step in y
                let a = a + glam::Vec3::new(0.25 * step, 0.25 * ANCHOR_HEIGHT, -0.25 * step);
                let cam = cam + (a - cam) - glam::Vec3::new(0.5 * step, 0.5 * ANCHOR_HEIGHT, -0.5 * step);
                assert!(anchor_keeps(cam, a, extent));
                // the drawn edge sits on the camera-snapped map's texel grid: same texels in world space
                let edge = (a.x - drawn_extent(extent)) / texel;
                assert!((edge - edge.round()).abs() < 1e-3, "{edge}");
                // and every point within EXTENT (and HEIGHT) of the camera projects inside the drawn map
                let view = anchored_view(a, extent);
                for corner in [glam::Vec3::new(extent, HEIGHT - 1.0, extent), glam::Vec3::new(-extent, -(HEIGHT - 1.0), -extent),
                               glam::Vec3::new(extent, -(HEIGHT - 1.0), -extent)] {
                    let c = view.view_proj * (cam + corner * 0.999).extend(1.0);
                    assert!(c.x.abs() <= 1.0 && c.y.abs() <= 1.0 && c.z >= 0.0 && c.z <= 1.0, "{cam} {corner} {c}");
                }
            }
            // a camera near its map's centre keeps it (the reusable case), even parked on a rounding boundary
            let c0 = glam::Vec3::new(6400.0 + 0.25 * step, 300.0, 6400.0);
            let a0 = anchor(c0, extent);
            for wobble in [-1e-3_f32, 0.0, 1e-3, 0.2 * step, -0.2 * step] {
                let c = c0 + glam::Vec3::new(wobble, 0.4, -wobble);
                assert!(anchor_keeps(c, a0, extent), "{wobble}");
                assert_eq!(anchored_view(a0, extent).view_proj, anchored_view(a0, extent).view_proj);
            }
            assert!(!anchor_keeps(c0 + glam::Vec3::new(-0.3 * step, 0.0, 0.0), a0, extent));
            assert!(!anchor_keeps(c0 + glam::Vec3::new(0.0, -0.6 * ANCHOR_HEIGHT, 0.0), a0, extent));
        }
    }
    #[test]
    fn reuse_only_while_the_drawn_image_is_exactly_the_wanted_one() {
        let d = Drawn { view_proj: [1.0; 16], image: 3, dynamic: 9, retained: true,
                        bounds: [0.0, -10.0, 0.0, 100.0, 10.0, 100.0] };
        let v = |w: &Drawn, dirty: bool, frame: u64| reuse_verdict(true, Some(d), w, dirty, true, frame, false, 60);
        assert_eq!(v(&d, false, 1), 0);
        assert_eq!(reuse_verdict(false, Some(d), &d, false, true, 1, false, 60), 5, "lever off or sources incomplete");
        assert_eq!(reuse_verdict(true, None, &d, false, true, 1, false, 60), 5, "nothing drawn yet");
        assert_eq!(reuse_verdict(true, Some(d), &d, false, false, 1, false, 60), 3, "direct sources changed");
        assert_eq!(v(&Drawn { view_proj: [2.0; 16], ..d }, false, 1), 1);
        assert_eq!(v(&Drawn { image: 4, ..d }, false, 1), 1);
        assert_eq!(v(&Drawn { retained: false, ..d }, false, 1), 1);
        assert_eq!(v(&d, true, 1), 2);
        assert_eq!(v(&Drawn { dynamic: 8, ..d }, false, 1), 3);
        assert_eq!(v(&d, false, 60), 4, "redrawn every max_age frames");
        // the far map's forced redraw falls half a period later
        assert_eq!(reuse_verdict(true, Some(d), &d, false, true, 60, true, 60), 0);
        assert_eq!(reuse_verdict(true, Some(d), &d, false, true, 30, true, 60), 4);
        // retained changes: inside, touching by radius, outside, and "anything"
        assert!(d.reached_by(Some((glam::Vec3::new(50.0, 0.0, 50.0), 1.0))));
        assert!(d.reached_by(Some((glam::Vec3::new(-5.0, 0.0, 50.0), 6.0))));
        assert!(!d.reached_by(Some((glam::Vec3::new(-5.0, 0.0, 50.0), 4.0))));
        assert!(!d.reached_by(Some((glam::Vec3::new(50.0, 30.0, 50.0), 4.0))));
        assert!(d.reached_by(None));
        assert!(d.reached_by(Some((glam::Vec3::new(f32::NAN, 0.0, 0.0), 1.0))));
    }
    #[test]
    fn direct_sources_compare_absolute_placement_not_camera_or_slot() {
        let mut a: crate::ffi::WgrDraw3D = unsafe { std::mem::zeroed() };
        a.mesh = 5; a.index_count = 30; a.world[0] = 1.0; a.world[5] = 1.0; a.world[10] = 1.0; a.world[15] = 1.0;
        a.world[12] = 10.0; a.world[14] = -4.0;
        let mut b = a; b.world[12] = 9.0; b.world[14] = -3.0; // the same object seen from 1 m further on
        let keys = |list: &[(crate::ffi::WgrDraw3D, u32)], cam: [f32; 3]| { let mut v = Vec::new(); direct_keys(list, cam, &mut v); v };
        let h = keys(&[(a, 3)], [100.0, 0.0, 200.0]);
        assert_eq!(direct_change(&h, &keys(&[(b, 8)], [101.0, 0.0, 199.0])), None);
        // float noise in the camera-relative translation is not a change
        let mut n = a; n.world[12] = 10.000_001;
        assert_eq!(direct_change(&h, &keys(&[(n, 3)], [100.0, 0.0, 200.0])), None);
        assert_eq!(direct_change(&h, &keys(&[(b, 3)], [100.0, 0.0, 200.0])), Some("position"), "moved object");
        let mut c = a; c.index_count = 31;
        assert_eq!(direct_change(&h, &keys(&[(c, 3)], [100.0, 0.0, 200.0])), Some("range/flags"));
        let mut skinned = a; skinned.palette_slot = 4;
        let mut skinned2 = a; skinned2.palette_slot = 9;
        assert_eq!(direct_change(&keys(&[(skinned, 3)], [0.0; 3]), &keys(&[(skinned2, 3)], [0.0; 3])), None,
                   "the frame's palette slot is not content");
        assert_eq!(direct_change(&h, &keys(&[(a, 3), (a, 4)], [100.0, 0.0, 200.0])), Some("count"));
    }
    #[test]
    fn weather_cover_far_defaults_on_and_obeys_exact_override_and_master_off() {
        assert!(cascade_enabled(None,true,None));
        for value in [Some("0"),Some("true"),Some("2"),Some("")] {
            assert!(!cascade_enabled(None,true,value));
            assert!(cascade_enabled(None,false,value));
        }
        assert!(cascade_enabled(None,true,Some("1")));
        assert!(!cascade_enabled(Some("0"),true,Some("1")));
        assert!(!cascade_enabled(Some("0"),true,None));
        assert!(!cascade_enabled(Some("0"),false,None));
        assert_eq!(FAR_CULL_VIEW,CULL_VIEW+1);
        assert_eq!(BASE_RESOLUTION as u64*BASE_RESOLUTION as u64*4,16777216);
        assert_eq!(RESOLUTION, 2112);
    }
    #[test]
    fn weather_cover_far_view_covers_audited_eden_rear_rows_without_changing_near_precision() {
        let camera = glam::Vec3::new(5025.0,144.54546,3725.0);
        let near = physical_view(camera);
        let far = physical_view_extent(camera,FAR_EXTENT);
        for point in [glam::Vec3::new(5027.1,105.0,4427.1),
            glam::Vec3::new(5025.0,120.0,4475.0)] {
            let n = near.view_proj * point.extend(1.0);
            let f = far.view_proj * point.extend(1.0);
            assert!(n.y.abs() > 1.0, "actual rear rows must be outside near proof");
            assert!(f.x.abs() < 1.0 && f.y.abs() < 1.0 && f.z > 0.0 && f.z < 1.0);
            let relative = far.view_proj * glam::Mat4::from_translation(camera)
                * (point-camera).extend(1.0);
            assert!((relative-f).abs().max_element() < 2e-5);
            let below = far.view_proj * (point-glam::Vec3::Y*0.2).extend(1.0);
            assert!(below.z-f.z > BIAS_METRES/(2.0*HEIGHT));
        }
        assert_eq!(2.0*drawn_extent(EXTENT)/RESOLUTION as f32,0.625);
        assert_eq!(2.0*drawn_extent(FAR_EXTENT)/RESOLUTION as f32,1.5625);
        let outside = far.view_proj * (camera+glam::Vec3::X*1800.0).extend(1.0);
        assert!(outside.x > 1.0, "far cascade remains a bounded source footprint");
    }
    #[test]
    fn weather_cover_actual_view_covers_distant_world_roofs_and_matches_relative_cull() {
        let camera = glam::Vec3::new(12000.3, 712.5, 9400.7);
        let view = physical_view(camera);
        for distance in [200.0, 500.0] {
            let point = camera + glam::Vec3::new(distance, 12.0, -distance);
            let absolute = view.view_proj * point.extend(1.0);
            let relative = view.view_proj
                * glam::Mat4::from_translation(camera)
                * (point - camera).extend(1.0);
            assert!((absolute - relative).abs().max_element() < 2e-5);
            assert!(
                absolute.x.abs() < 1.0
                    && absolute.y.abs() < 1.0
                    && absolute.z > 0.0
                    && absolute.z < 1.0
            );
            let covered = view.view_proj * (point - glam::Vec3::Y * 0.2).extend(1.0);
            assert!(
                covered.z - absolute.z > BIAS_METRES / (2.0 * HEIGHT),
                "20cm below roof must exceed actual 8cm comparison bias"
            );
        }
    }
}

// Original vertex programs preserve current wind, conform and pose. Only clip-space
// projection is specialised; no private fragment storage or public C ABI is added.
pub fn depth_pipeline(
    device: &wgpu::Device,
    shader: &wgpu::ShaderModule,
    layout: &wgpu::PipelineLayout,
    buffers: &[Option<wgpu::VertexBufferLayout<'_>>],
    vs: &'static str,
    fs: &'static str,
    alpha: f32,
    far: bool,
) -> wgpu::RenderPipeline {
    let constants = [
        ("weather_depth", if far {2.0} else {1.0}),
        ("alpha_ref", alpha as f64),
        ("depth_bias", 0.0),
        ("cutout_mip_alpha", super::cutout_mip_alpha() as f64),
    ];
    // GPU entry has no alpha_ref/depth_bias overrides; direct and retained use
    // distinct option lists, otherwise wgpu rejects unknown constants.
    let retained_constants = [
        ("weather_depth", if far {2.0} else {1.0}),
        ("cutout_mip_alpha", super::cutout_mip_alpha() as f64),
    ];
    let values = if vs == "vs_gpu" {
        &retained_constants[..]
    } else {
        &constants[..]
    };
    device.create_render_pipeline(&wgpu::RenderPipelineDescriptor {
        label: Some("wgr_physical_weather_depth"),
        layout: Some(layout),
        vertex: wgpu::VertexState {
            module: shader,
            entry_point: Some(vs),
            buffers,
            compilation_options: wgpu::PipelineCompilationOptions {
                constants: values,
                ..Default::default()
            },
        },
        primitive: wgpu::PrimitiveState {
            front_face: wgpu::FrontFace::Cw,
            cull_mode: None,
            ..Default::default()
        }, // an external roof can be single-sided
        depth_stencil: Some(wgpu::DepthStencilState {
            format: wgpu::TextureFormat::Depth32Float,
            depth_write_enabled: Some(true),
            depth_compare: Some(wgpu::CompareFunction::LessEqual),
            stencil: Default::default(),
            bias: Default::default(),
        }),
        multisample: Default::default(),
        fragment: Some(wgpu::FragmentState {
            module: shader,
            entry_point: Some(fs),
            targets: &[],
            compilation_options: wgpu::PipelineCompilationOptions {
                constants: values,
                ..Default::default()
            },
        }),
        multiview_mask: None,
        cache: crate::pipeline_cache::get(&device),
    })
}

pub fn retained_pipeline(
    device: &wgpu::Device,
    composer: &mut naga_oil::compose::Composer,
    camera: &wgpu::BindGroupLayout,
    instances: &wgpu::BindGroupLayout,
    textures: &wgpu::BindGroupLayout,
    samplers: &wgpu::BindGroupLayout,
    conform: &wgpu::BindGroupLayout,
    far: bool,
) -> wgpu::RenderPipeline {
    let module = crate::shaders::make_module(
        device,
        composer,
        "weather_retained_depth",
        include_str!("gpu_driven.wgsl"),
        "gfx3d/gpu_driven.wgsl",
    );
    let layout = device.create_pipeline_layout(&wgpu::PipelineLayoutDescriptor {
        label: Some("wgr_weather_retained_layout"),
        bind_group_layouts: &[
            Some(camera),
            Some(instances),
            Some(textures),
            Some(samplers),
            Some(conform),
        ],
        immediate_size: 0,
    });
    let mut attributes = vec![
        wgpu::VertexAttribute { format: wgpu::VertexFormat::Float32x3, offset: 0, shader_location: 0 },
        wgpu::VertexAttribute { format: wgpu::VertexFormat::Float32x3, offset: 12, shader_location: 1 },
        wgpu::VertexAttribute { format: wgpu::VertexFormat::Float32x2, offset: 24, shader_location: 2 },
        wgpu::VertexAttribute { format: wgpu::VertexFormat::Uint32, offset: 32, shader_location: 5 },
        wgpu::VertexAttribute { format: wgpu::VertexFormat::Float32x2, offset: 60, shader_location: 7 },
    ];
    if crate::shaders::shader_defs().contains_key("NATIVE_PBR_TANGENTS") {
        attributes.extend([
            wgpu::VertexAttribute { format: wgpu::VertexFormat::Float32x3, offset: 36, shader_location: 6 },
            wgpu::VertexAttribute { format: wgpu::VertexFormat::Float32x3, offset: 48, shader_location: 8 },
        ]);
    }
    depth_pipeline(
        device,
        &module,
        &layout,
        &[Some(wgpu::VertexBufferLayout {
            array_stride: super::BAKED_VERT_SIZE,
            step_mode: wgpu::VertexStepMode::Vertex,
            attributes: &attributes,
        })],
        "vs_gpu",
        "fs_gpu_weather_depth",
        0.0,
        far,
    )
}
