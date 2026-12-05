//! EARTH-WEATHER-MAP (SI-DEEP-AUDIT WP7): the globe's weather as one equirectangular map of the whole
//! Earth, RGBA8 (low cloud cover, low cloud type, mid cover, high cover), built once on the CPU and
//! read by sky.wgsl's earth_planet_cloud with a single texture lookup. Off by default
//! (`WGR_EARTH_WEATHER_MAP=1`); without it the planet's clouds are the procedural field and three
//! latitude bands, as before.
//!
//! Ported from SmartImposter's `src/globe/weather.rs` (MIT, SamG-Coder; THIRD_PARTY_NOTICES 1.11):
//! the climate of cloud cover (ITCZ, clear subtropical highs and deserts, marine stratocumulus off the
//! subtropical west coasts, trade cumulus, storm tracks, polar stratus), extratropical cyclones as
//! commas of cloud (anticlockwise in the north, clockwise in the south) with their cold fronts, dry
//! slots, cloud heads and cirrus shields, the background wound round the lows, convective clusters
//! along the ITCZ and four tropical cyclones. Changes from the original: the land comes from a
//! bundled half-degree mask (`earth_land_half_degree.bin`, below) instead of an ETOPO grid, the map
//! is 2048 x 1024 with a box-filtered mip chain (the globe is seen from orbit), and the cache lives
//! in the renderer's cache folder.
//!
//! `earth_land_half_degree.bin`: 720 x 360 cells of 0.5 degrees, row 0 at 90 N, column 0 at 180 W,
//! one bit per cell (LSB first), set where at least half the cell is land. Reduced from Todd
//! Karin's global-land-mask 1.0.0 (MIT; itself from NOAA's GLOBE 1 km elevation data, public domain).

use glam::DVec3;
use std::f64::consts::{PI, TAU};

pub const W: usize = 2048;
pub const H: usize = 1024;
const MAGIC: &[u8; 8] = b"OPWX\0\x01\x08\x00";
const R_KM: f64 = 6371.0;
const GW: usize = 720;
const GH: usize = 360;
static LAND_BITS: &[u8; GW * GH / 8] = include_bytes!("earth_land_half_degree.bin");

/// `WGR_EARTH_WEATHER_MAP=1` (shaders/mod.rs defines EARTH_WEATHER_MAP from the same test).
pub fn enabled() -> bool {
    std::env::var("WGR_EARTH_WEATHER_MAP").ok().is_some_and(|v| v.trim() == "1")
}

fn hash(x: i32, y: i32, z: i32, seed: u32) -> f32 {
    let mut h = (x as u32).wrapping_mul(0x8da6b343)
        ^ (y as u32).wrapping_mul(0xd8163841)
        ^ (z as u32).wrapping_mul(0xcb1ab31f)
        ^ seed.wrapping_mul(0x9e3779b9);
    h ^= h >> 16;
    h = h.wrapping_mul(0x7feb352d);
    h ^= h >> 15;
    h = h.wrapping_mul(0x846ca68b);
    ((h ^ (h >> 16)) >> 8) as f32 / (1u32 << 24) as f32
}

/// Value noise, 0..1.
fn vnoise(p: DVec3, seed: u32) -> f32 {
    let f = p.floor();
    let (x, y, z) = (f.x as i32, f.y as i32, f.z as i32);
    let t = p - f;
    let u = t * t * (DVec3::splat(3.0) - 2.0 * t);
    let (ux, uy, uz) = (u.x as f32, u.y as f32, u.z as f32);
    let l = |a: f32, b: f32, t: f32| a + (b - a) * t;
    let h = |dx: i32, dy: i32, dz: i32| hash(x + dx, y + dy, z + dz, seed);
    l(
        l(l(h(0, 0, 0), h(1, 0, 0), ux), l(h(0, 1, 0), h(1, 1, 0), ux), uy),
        l(l(h(0, 0, 1), h(1, 0, 1), ux), l(h(0, 1, 1), h(1, 1, 1), ux), uy),
        uz,
    )
}

/// Fractal value noise, 0..1 (mean 0.5).
fn fbm(p: DVec3, octaves: u32, seed: u32) -> f32 {
    let (mut s, mut a, mut n, mut q) = (0.0, 1.0, 0.0, p);
    for o in 0..octaves {
        s += a * vnoise(q, seed + o * 7);
        n += a;
        a *= 0.5;
        q = q * 2.03 + DVec3::splat(11.7);
    }
    s / n
}

fn smooth(e0: f32, e1: f32, x: f32) -> f32 {
    let t = ((x - e0) / (e1 - e0)).clamp(0.0, 1.0);
    t * t * (3.0 - 2.0 * t)
}

fn mix(a: f32, b: f32, t: f32) -> f32 {
    a + (b - a) * t
}

/// Land fraction on the half-degree grid.
struct Grid {
    v: Vec<f32>,
}

impl Grid {
    fn land() -> Grid {
        let v = (0..GW * GH).map(|i| if LAND_BITS[i / 8] >> (i % 8) & 1 == 1 { 1.0 } else { 0.0 }).collect();
        Grid { v }
    }

    fn sample(&self, lat: f64, lon: f64) -> f32 {
        let fx = (lon + 180.0).rem_euclid(360.0) * 2.0 - 0.5;
        let fy = ((90.0 - lat) * 2.0 - 0.5).clamp(0.0, GH as f64 - 1.0);
        let (x0, y0) = (fx.floor(), fy.floor());
        let (tx, ty) = ((fx - x0) as f32, (fy - y0) as f32);
        let at = |x: i64, y: i64| self.v[(y.clamp(0, GH as i64 - 1) as usize) * GW + x.rem_euclid(GW as i64) as usize];
        let (x0, y0) = (x0 as i64, y0 as i64);
        mix(mix(at(x0, y0), at(x0 + 1, y0), tx), mix(at(x0, y0 + 1), at(x0 + 1, y0 + 1), tx), ty)
    }

    /// Box blur of `r` cells (in latitude; widened in longitude towards the poles), twice.
    fn blurred(&self, r: usize) -> Grid {
        let mut v = self.v.clone();
        for _ in 0..2 {
            let mut t = vec![0f32; GW * GH];
            for y in 0..GH {
                let lat = 90.0 - (y as f64 + 0.5) * 0.5;
                let rx = ((r as f64 / lat.to_radians().cos().max(0.1)) as usize).min(GW / 4);
                let row = &v[y * GW..(y + 1) * GW];
                let mut sum: f32 = (0..=2 * rx).map(|k| row[(k + GW - rx) % GW]).sum();
                for x in 0..GW {
                    t[y * GW + x] = sum / (2 * rx + 1) as f32;
                    sum += row[(x + rx + 1) % GW] - row[(x + GW - rx) % GW];
                }
            }
            for x in 0..GW {
                for y in 0..GH {
                    let (y0, y1) = (y.saturating_sub(r), (y + r).min(GH - 1));
                    v[y * GW + x] = (y0..=y1).map(|k| t[k * GW + x]).sum::<f32>() / (y1 - y0 + 1) as f32;
                }
            }
        }
        Grid { v }
    }
}

/// An extratropical cyclone: centre, local east and north, radius (km), strength (0..1), hemisphere,
/// how tightly its frontal band winds and where it starts, and the size of its cloud head.
struct Low {
    c: DVec3,
    east: DVec3,
    north: DVec3,
    r: f64,
    s: f32,
    south: bool,
    seed: u32,
    wind: f64,
    start: f64,
    head: f32,
}

/// The unit vector at a latitude/longitude, Earth axes (x to 0 E, z to the north pole).
fn at(lat: f64, lon: f64) -> DVec3 {
    let (la, lo) = (lat.to_radians(), lon.to_radians());
    DVec3::new(la.cos() * lo.cos(), la.cos() * lo.sin(), la.sin())
}

fn frame(c: DVec3) -> (DVec3, DVec3) {
    let east = DVec3::Z.cross(c).normalize_or(DVec3::X);
    (east, c.cross(east))
}

/// The lows of the two storm tracks: one every ~40 degrees of longitude, each at its own stage.
fn lows() -> Vec<Low> {
    let mut v = Vec::new();
    for (south, n, lat0) in [(false, 9, 50.0), (true, 10, -53.0)] {
        for k in 0..n {
            let h = |i: i32| hash(k, i, south as i32, 77) as f64;
            let lon = -180.0 + 360.0 * (k as f64 + 0.5 + 0.6 * (h(0) - 0.5)) / n as f64;
            let lat: f64 = lat0 + 16.0 * (h(1) - 0.5);
            let c = at(lat, lon);
            let (east, north) = frame(c);
            let age = h(4);
            v.push(Low {
                c,
                east,
                north,
                r: 800.0 + 800.0 * h(2),
                s: 0.55 + 0.45 * h(3) as f32,
                south,
                seed: 100 + k as u32 * 3 + south as u32 * 50,
                wind: 1.4 + 1.1 * age,
                start: (35.0 + 60.0 * h(5)).to_radians(),
                head: (0.45 + 1.0 * age) as f32,
            });
        }
    }
    v
}

/// Tropical cyclones: (lat, lon, radius km), over the warm oceans, far from each other.
const CYCLONES: [(f64, f64, f64); 4] =
    [(17.5, 136.0, 380.0), (15.0, -118.0, 300.0), (24.0, -49.0, 340.0), (-16.5, 78.0, 330.0)];

fn rotate(v: DVec3, axis: DVec3, ang: f64) -> DVec3 {
    let (s, c) = ang.sin_cos();
    v * c + axis.cross(v) * s + axis * axis.dot(v) * (1.0 - c)
}

struct World {
    near: Grid,
    far: Grid,
    lows: Vec<Low>,
}

fn world() -> World {
    let land = Grid::land();
    // (~60 km: coastlines change the weather gradually; ~500 km: continental interiors)
    World { near: land.blurred(1), far: land.blurred(6), lows: lows() }
}

/// The weather at the unit direction `u` (Earth axes): low cover, low type (0 stratus, 0.5 cumulus,
/// 1 cumulonimbus), mid cover, high cover.
fn weather(u: DVec3, w: &World) -> [f32; 4] {
    let lat = u.z.clamp(-1.0, 1.0).asin().to_degrees();
    let lon = u.y.atan2(u.x).to_degrees();
    let a = lat.abs() as f32;
    let p = u * R_KM;
    let land = w.near.sample(lat, lon);
    let inland = smooth(0.5, 0.9, w.far.sample(lat, lon));
    // climate bands
    let itcz = (-((lat as f32 - 6.0) / 7.0).powi(2)).exp();
    let subtrop = smooth(10.0, 18.0, a) * (1.0 - smooth(30.0, 40.0, a));
    let storm = smooth(35.0, 45.0, a) * (1.0 - smooth(65.0, 75.0, a));
    let polar = smooth(62.0, 72.0, a);
    // marine stratocumulus: subtropical ocean with land 2-12 degrees to the east (west coasts)
    let mut deck = 0.0;
    if land < 0.9 && a > 8.0 && a < 38.0 {
        let step = 2.0 / lat.to_radians().cos().max(0.2);
        let mut l = 0f32;
        for i in 1..=6 {
            l = l.max(w.near.sample(lat, lon + step * i as f64) * (1.12 - 0.15 * i as f32));
        }
        deck = (1.0 - land)
            * smooth(0.0, 1.0, l)
            * (0.75 + 0.5 * vnoise(p / 300.0 + DVec3::splat(4.0), 5))
            * smooth(8.0, 16.0, a)
            * (1.0 - smooth(30.0, 38.0, a));
    }
    // the subtropics are clear where the air sinks dry; the trade-wind oceans have fair-weather cumulus
    let dry = inland.max(deck).min(1.0);
    let trade = subtrop * (1.0 - dry);

    // extratropical cyclones
    let (mut front, mut head, mut slot, mut post, mut ci) = (0f32, 0f32, 0f32, 0f32, 0f32);
    let mut uw = u; // the background is sampled here: wound round the lows
    for l in &w.lows {
        let dist = u.dot(l.c).clamp(-1.0, 1.0).acos() * R_KM;
        if dist > 2.6 * l.r {
            continue;
        }
        let d = u - l.c;
        let (mut x, mut y) = (d.dot(l.east) * R_KM, d.dot(l.north) * R_KM);
        if l.south {
            y = -y; // (mirrored: the same comma turns clockwise in the south)
        }
        // ragged, not drawn with compasses: bent over ~650 km and frayed over ~180 km
        x += 340.0 * (fbm(p / 650.0 + DVec3::splat(3.0), 3, l.seed) as f64 - 0.5)
            + 110.0 * (fbm(p / 180.0 + DVec3::splat(5.0), 3, l.seed + 2) as f64 - 0.5);
        y += 340.0 * (fbm(p / 650.0 + DVec3::splat(9.0), 3, l.seed + 1) as f64 - 0.5)
            + 110.0 * (fbm(p / 180.0 + DVec3::splat(7.0), 3, l.seed + 3) as f64 - 0.5);
        let r = (x * x + y * y).sqrt().max(1.0);
        let rr = (r / l.r) as f32;
        // the frontal band: a log spiral from 0.3 R north-east of the centre to 2 R south-west;
        // s: the angle past the band (+ ahead, - behind)
        let s = y.atan2(x) - (l.start - l.wind * (r / (0.3 * l.r)).ln());
        let s = ((s + PI).rem_euclid(TAU) - PI) as f32;
        let width =
            mix(480.0, 150.0, (rr / 2.0).min(1.0)) / r.max(150.0) as f32 * if s > 0.0 { 1.35 } else { 0.75 };
        let env = smooth(0.1, 0.3, rr) * (1.0 - smooth(1.7, 2.4, rr));
        let tex = fbm(p / 260.0 + DVec3::splat(13.0), 4, l.seed + 5);
        let broken = mix(
            1.0,
            smooth(0.38, 0.6, fbm(p / 420.0 + DVec3::splat(17.0), 3, l.seed + 6)),
            smooth(0.9, 1.9, rr),
        );
        front = front.max(l.s * (-(s / width).powi(2)).exp() * env * (0.55 + 0.9 * tex) * broken);
        // the cloud head on the poleward, western side: larger the older the low
        let hs = l.head as f64;
        let (hx, hy) =
            (((x + 0.25 * l.r) / (0.5 * l.r * hs)) as f32, ((y - 0.3 * l.r) / (0.42 * l.r * hs)) as f32);
        head = head.max(l.s * (-(hx * hx + hy * hy)).exp() * (0.6 + 0.8 * tex));
        // the dry slot behind the front, the cumulus fields further back, the cirrus shield ahead
        slot = slot.max(
            l.s * (-((s + 0.9) / 0.45).powi(2)).exp() * smooth(0.2, 0.45, rr) * (1.0 - smooth(1.0, 1.5, rr)),
        );
        post = post.max(
            l.s * smooth(-2.9, -2.3, s)
                * (1.0 - smooth(-1.6, -1.2, s))
                * smooth(0.5, 0.8, rr)
                * (1.0 - smooth(1.6, 2.2, rr)),
        );
        ci = ci.max(l.s * (-((s - 0.7) / 0.55).powi(2)).exp() * env);
        // wind the background round the low: more the nearer its centre
        let turn = 1.5 * l.s as f64 * (-(dist / (0.8 * l.r)).powf(1.3)).exp();
        uw = rotate(uw, l.c, if l.south { turn } else { -turn });
    }
    let q = DVec3::new(uw.x, uw.y, uw.z * 1.7) * (R_KM / 900.0);
    let sys = ((fbm(q, 7, 17) - 0.5) * 2.4 + 0.5).clamp(0.0, 1.0);
    let clus = fbm(p / 420.0 + DVec3::splat(31.0), 4, 23);
    let (cl, anvil) = (smooth(0.52, 0.7, clus), smooth(0.46, 0.68, clus));
    let jet = smooth(0.56, 0.72, fbm(DVec3::new(uw.x, uw.y, uw.z * 4.5) * (R_KM / 800.0) + DVec3::splat(41.0), 4, 29));
    let field = fbm(DVec3::new(uw.x, uw.y, uw.z * 1.4) * (R_KM / 330.0) + DVec3::splat(23.0), 5, 37);
    let grain = fbm(uw * (R_KM / 45.0) + DVec3::splat(57.0), 3, 59);
    // tropical cyclones
    let (mut tc, mut cdo) = (0f32, 0f32);
    for (la, lo, rad) in CYCLONES {
        let c = at(la, lo);
        let dist = u.dot(c).clamp(-1.0, 1.0).acos() * R_KM;
        if dist > 2.2 * rad {
            continue;
        }
        let (east, north) = frame(c);
        let d = u - c;
        let (x, mut y) = (d.dot(east) * R_KM, d.dot(north) * R_KM);
        if la < 0.0 {
            y = -y;
        }
        let r = (x * x + y * y).sqrt().max(1.0);
        let th = y.atan2(x) + 0.5 * (fbm(p / 160.0, 3, 61) as f64 - 0.5);
        let k = (r / rad) as f32;
        let arms = (0.5 + 0.5 * (2.0 * (th + 2.3 * (r / 40.0).ln())).cos() as f32).powf(1.6)
            * (-(k / 0.8).powi(2)).exp()
            * smooth(0.25, 0.45, k);
        let core = (-(k / 0.34).powi(2)).exp();
        let eye = smooth(0.035, 0.08, k);
        tc = tc.max(eye * core.max(arms));
        cdo = cdo.max(eye * core);
    }

    let mut c = 0.14 + 0.2 * polar + 0.5 * deck - 0.4 * subtrop * dry + 0.02 * trade + 0.1 * storm;
    c += (sys - 0.5) * (0.55 + 0.3 * storm) * (1.0 - 0.9 * trade);
    c += storm * 0.5 * (smooth(0.45, 0.7, field) - 0.35) * (0.5 + sys);
    c += 0.85 * front + 0.65 * head + post * (0.1 + 0.45 * smooth(0.4, 0.65, field) + 0.25 * (grain - 0.5))
        - 0.6 * slot;
    c += (grain - 0.5) * 0.45 * smooth(0.22, 0.45, c);
    c += itcz * (0.08 + 0.55 * cl);
    let c = c.max(tc).clamp(0.0, 1.0);
    let ty = (0.5 + 0.45 * itcz * cl - 0.5 * deck - 0.35 * polar - 0.25 * front - 0.2 * head)
        .max(cdo)
        .clamp(0.0, 1.0);
    let mid = (0.8 * front + 0.7 * head + 0.35 * itcz * cl + 0.8 * tc).clamp(0.0, 1.0);
    let high = ((0.06
        + 0.65 * ci
        + 0.3 * front
        + 0.5 * itcz * anvil
        + 0.2 * storm * smooth(0.55, 0.8, sys)
        + 0.5 * jet * storm.max(0.25 * polar))
        * (1.0 - 0.7 * subtrop))
        .max((tc * 1.3).min(1.0) * smooth(0.0, 0.3, cdo + 0.1))
        .clamp(0.0, 1.0);
    [c, ty, mid, high]
}

/// The map at `w` x `h`, RGBA8, row 0 at 90 N, column 0 at 180 W.
fn build(w: usize, h: usize) -> Vec<u8> {
    let wd = world();
    let mut out = vec![0u8; w * h * 4];
    let threads = std::thread::available_parallelism().map(|v| v.get()).unwrap_or(4);
    let rows = h.div_ceil(threads).max(1);
    std::thread::scope(|s| {
        for (k, chunk) in out.chunks_mut(rows * w * 4).enumerate() {
            let wd = &wd;
            s.spawn(move || {
                for (i, px) in chunk.chunks_mut(4).enumerate() {
                    let (x, y) = (i % w, k * rows + i / w);
                    let lat = 90.0 - (y as f64 + 0.5) * 180.0 / h as f64;
                    let lon = -180.0 + (x as f64 + 0.5) * 360.0 / w as f64;
                    let v = weather(at(lat, lon), wd);
                    for c in 0..4 {
                        px[c] = (v[c].clamp(0.0, 1.0) * 255.0 + 0.5) as u8;
                    }
                }
            });
        }
    });
    out
}

/// 2x2 box down-sample of an RGBA8 image.
fn half(src: &[u8], w: usize, h: usize) -> Vec<u8> {
    let (w2, h2) = ((w / 2).max(1), (h / 2).max(1));
    let mut out = vec![0u8; w2 * h2 * 4];
    for y in 0..h2 {
        for x in 0..w2 {
            for c in 0..4 {
                let px = |xx: usize, yy: usize| src[((yy.min(h - 1)) * w + xx.min(w - 1)) * 4 + c] as u32;
                let s = px(2 * x, 2 * y) + px(2 * x + 1, 2 * y) + px(2 * x, 2 * y + 1) + px(2 * x + 1, 2 * y + 1);
                out[(y * w2 + x) * 4 + c] = ((s + 2) / 4) as u8;
            }
        }
    }
    out
}

/// The map and its mip chain (level 0 first).
pub struct WeatherMap {
    pub width: u32,
    pub height: u32,
    pub levels: Vec<Vec<u8>>,
    pub source: &'static str,
}

fn mips(base: Vec<u8>) -> Vec<Vec<u8>> {
    let mut levels = vec![base];
    let (mut w, mut h) = (W, H);
    while w > 1 || h > 1 {
        let next = half(levels.last().unwrap(), w, h);
        w = (w / 2).max(1);
        h = (h / 2).max(1);
        levels.push(next);
    }
    levels
}

/// The map from the renderer's cache, or built (~1-3 s on a desktop CPU) and cached.
pub fn load_or_build() -> WeatherMap {
    let n = W * H * 4;
    let path = crate::pipeline_cache::cache_dir().map(|d| d.join("earth_weather_map_v1.bin"));
    if let Some(p) = path.as_deref() {
        if let Ok(b) = std::fs::read(p) {
            if b.len() == 8 + n && &b[..8] == MAGIC {
                return WeatherMap { width: W as u32, height: H as u32, levels: mips(b[8..].to_vec()), source: "cache" };
            }
        }
    }
    let base = build(W, H);
    if let Some(p) = path.as_deref() {
        if let Some(dir) = p.parent() {
            let _ = std::fs::create_dir_all(dir);
        }
        let mut file = Vec::with_capacity(8 + n);
        file.extend_from_slice(MAGIC);
        file.extend_from_slice(&base);
        let _ = std::fs::write(p, file);
    }
    WeatherMap { width: W as u32, height: H as u32, levels: mips(base), source: "built" }
}

/// A 1x1 clear stand-in for when the switch is off (the binding stays in the layout either way).
pub fn stand_in() -> WeatherMap {
    WeatherMap { width: 1, height: 1, levels: vec![vec![0, 128, 0, 0]], source: "off" }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn land_mask_knows_the_continents() {
        let g = Grid::land();
        for (name, lat, lon) in [("Berlin", 52.5, 13.4), ("Sahara", 23.0, 10.0), ("Antarctica", -80.0, 0.0), ("Greenland", 72.0, -40.0)] {
            assert!(g.sample(lat, lon) > 0.5, "{name} should be land");
        }
        for (name, lat, lon) in [("North Atlantic", 30.0, -40.0), ("Pacific", 0.0, -150.0), ("Indian Ocean", -20.0, 80.0)] {
            assert!(g.sample(lat, lon) < 0.5, "{name} should be sea");
        }
        let share = g.v.iter().sum::<f32>() / g.v.len() as f32;
        assert!((0.25..0.40).contains(&share), "land share {share}");
    }

    #[test]
    fn deterministic() {
        assert_eq!(build(64, 32), build(64, 32));
        let w = world();
        let u = at(48.0, -30.0);
        assert_eq!(weather(u, &w), weather(u, &w));
    }

    /// The zonal mean of cover: the subtropical highs clearer than the storm tracks and the ITCZ.
    #[test]
    fn subtropics_clearer_than_storm_tracks() {
        let w = world();
        let band = |lat0: f64, lat1: f64| {
            let (mut s, mut n) = (0.0f64, 0.0f64);
            for i in 0..12 {
                let lat = lat0 + (lat1 - lat0) * (i as f64 + 0.5) / 12.0;
                for j in 0..180 {
                    let v = weather(at(lat, -180.0 + 2.0 * j as f64 + 1.0), &w);
                    s += v[0].max(v[2]) as f64;
                    n += 1.0;
                }
            }
            s / n
        };
        let (sub_n, sub_s) = (band(18.0, 30.0), band(-30.0, -18.0));
        let (storm_n, storm_s) = (band(45.0, 60.0), band(-60.0, -45.0));
        let itcz = band(0.0, 10.0);
        assert!(sub_n + 0.1 < storm_n && sub_s + 0.1 < storm_s, "subtropics {sub_n:.2}/{sub_s:.2}, storm tracks {storm_n:.2}/{storm_s:.2}");
        assert!(sub_n < itcz && sub_s < itcz, "subtropics {sub_n:.2}/{sub_s:.2}, ITCZ {itcz:.2}");
    }

    /// Each low's front trails equatorward of its centre (the comma winds anticlockwise in the
    /// north, clockwise in the south).
    #[test]
    fn fronts_trail_equatorward_in_both_hemispheres() {
        for one in lows() {
            let w = World { near: Grid { v: vec![0.0; GW * GH] }, far: Grid { v: vec![0.0; GW * GH] }, lows: vec![one] };
            let l = &w.lows[0];
            let mut north = 0.0;
            for k in 0..360 {
                let th = (k as f64).to_radians();
                let u = (l.c + (l.east * th.cos() + l.north * th.sin()) * (1.3 * l.r / R_KM)).normalize();
                north += weather(u, &w)[2] as f64 * th.sin(); // mid cover: the front and the head
            }
            assert!(if l.south { north > 0.1 } else { north < -0.1 }, "south {} north-weighted cover {north:.2}", l.south);
        }
    }

    /// Marine stratocumulus off the subtropical west coasts: off California and Peru the low cloud is
    /// stratus (low type below 0.5) and thicker than in the open subtropical ocean further west.
    #[test]
    fn stratocumulus_decks_off_west_coasts() {
        let w = world();
        let mean = |lat: f64, lon: f64| {
            let (mut c, mut t) = (0.0f32, 0.0f32);
            for i in 0..5 {
                for j in 0..5 {
                    let v = weather(at(lat + i as f64 - 2.0, lon + j as f64 - 2.0), &w);
                    c += v[0];
                    t += v[1];
                }
            }
            (c / 25.0, t / 25.0)
        };
        for (name, coast, open) in [("California", (27.0, -124.0), (22.0, -150.0)), ("Peru", (-18.0, -80.0), (-20.0, -115.0))] {
            let (cc, ct) = mean(coast.0, coast.1);
            let (oc, _) = mean(open.0, open.1);
            assert!(ct < 0.5 && cc > oc, "{name}: deck cover {cc:.2} type {ct:.2}, open ocean {oc:.2}");
        }
    }

    #[test]
    fn rotation_keeps_the_axis() {
        let a = at(40.0, 10.0);
        assert!((rotate(a, a, 1.0) - a).length() < 1e-12);
        assert!((rotate(at(41.0, 10.0), a, 0.3).dot(a) - at(41.0, 10.0).dot(a)).abs() < 1e-12);
    }

    #[test]
    fn mip_chain_ends_at_one_texel() {
        let levels = mips(vec![200u8; W * H * 4]);
        assert_eq!(levels.len(), 12);
        assert_eq!(levels.last().unwrap(), &vec![200u8; 4]);
    }

    /// A preview of the full map as a PPM (low+mid cover white, high cover blue-grey), and how long the
    /// build takes: `WGR_WEATHER_PREVIEW=/tmp/wx.ppm cargo test --release weather_map_preview -- --ignored`.
    #[test]
    #[ignore]
    fn weather_map_preview() {
        let t = std::time::Instant::now();
        let map = build(W, H);
        eprintln!("weather map {W}x{H} built in {:.2} s", t.elapsed().as_secs_f32());
        if let Some(path) = std::env::var_os("WGR_WEATHER_PREVIEW") {
            let land = Grid::land();
            let mut ppm = format!("P6 {W} {H} 255\n").into_bytes();
            for (i, px) in map.chunks(4).enumerate() {
                let (x, y) = (i % W, i / W);
                let l = land.sample(90.0 - (y as f64 + 0.5) * 180.0 / H as f64, -180.0 + (x as f64 + 0.5) * 360.0 / W as f64);
                let base = if l > 0.5 { [70.0, 90.0, 50.0] } else { [15.0, 35.0, 70.0] };
                let deck = px[0].max(px[2]) as f32 / 255.0;
                let hi = px[3] as f32 / 255.0 * 0.5;
                for c in 0..3 {
                    let v = base[c] * (1.0 - deck) + 240.0 * deck;
                    ppm.push((v * (1.0 - hi) + [200.0, 210.0, 230.0][c] * hi) as u8);
                }
            }
            std::fs::write(path, ppm).unwrap();
        }
    }
}
