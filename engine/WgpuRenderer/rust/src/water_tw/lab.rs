//! (OP, WATER-LAB) ports from rahulbhola877/ocean-water-lab (MIT, see THIRD_PARTY_NOTICES.md):
//! the CPU half of `tw_lab.wgsl` -- the rogue wave group steered across the sea (demo/src/main.js
//! `spawnRogue` / `stepRogue`) and the bioluminescence glow (`bioGlow`). The lanes ride at the end
//! of `TwSurface` (`tw.lab`).
//!
//! Switches (read once):
//! * `WGR_TW_ROGUE` -- `0` off, `1` on (default: [`ROGUE_DEFAULT_ON`]). Groups come only in a
//!   strong wind (`WGR_TW_ROGUE_MIN_WIND`, m/s, default 11), on average every
//!   `WGR_TW_ROGUE_EVERY` s (default 150, +-30 %). A group is aimed at the sea 150 m ahead of the
//!   camera, starts 650 m up-sea of it and focuses there: its height rises from 0.3 to 1 x the peak
//!   and falls again, the crests inside it running at twice the group speed. The peak is 2.2 x the
//!   drawn significant height (a freak wave: H > 2 Hs), at most 16 m, or `WGR_TW_ROGUE_HEIGHT` m.
//!   For captures: `WGR_TW_ROGUE_PEAK_AT=<t>` sends the first group at once so that it focuses
//!   on its aim point t s after the first frame.
//! * `WGR_TW_BIOLUM` -- `0` off, a number = the glow gain (default: [`BIOLUM_DEFAULT_GAIN`] when
//!   [`BIOLUM_DEFAULT_ON`], else off): at full night fully churned water emits this radiance
//!   (scene units, like a lamp glass), in the plankton's blue-green.

const GRAVITY: f32 = 9.81;
/// metres up-sea of the aim point a group starts (the kit's 650)
const APPROACH: f32 = 650.0;
/// how far past the aim point the group runs before it is retired (the kit's 700)
const RUN_OUT: f32 = 700.0;
/// the focusing width (m): the group is at its peak within this of the aim point (the kit's 380)
const FOCUS: f32 = 380.0;
/// metres ahead of the camera (horizontally) the group is aimed at
const AIM_AHEAD: f32 = 150.0;

pub const ROGUE_DEFAULT_ON: bool = true; // owner 2026-11-17: "yes for rogue waves" (bioluminescence stays off)
/// the highest group the drawn sea's height can call for (m, crest to trough)
const ROGUE_MAX: f32 = 16.0;
pub const BIOLUM_DEFAULT_ON: bool = false;
/// scene radiance of fully churned water at full night (a dim lamp glass is ~0.5)
pub const BIOLUM_DEFAULT_GAIN: f32 = 0.25;
/// Noctiluca's blue-green, unit luminance
const BIOLUM_COLOUR: [f32; 3] = [0.10, 0.62, 1.0];

fn env_f32(name: &str) -> Option<f32> {
    std::env::var(name).ok().and_then(|v| v.trim().parse::<f32>().ok())
}

#[derive(Clone, Copy, Debug)]
struct RogueCfg {
    on: bool,
    min_wind: f32,
    every: f32,
    height: Option<f32>,
    peak_at: Option<f32>,
}

fn rogue_cfg() -> RogueCfg {
    static V: std::sync::OnceLock<RogueCfg> = std::sync::OnceLock::new();
    *V.get_or_init(|| RogueCfg {
        on: match std::env::var("WGR_TW_ROGUE") {
            Ok(v) => v.trim() != "0",
            Err(_) => ROGUE_DEFAULT_ON,
        },
        min_wind: env_f32("WGR_TW_ROGUE_MIN_WIND").unwrap_or(11.0).max(0.0),
        every: env_f32("WGR_TW_ROGUE_EVERY").unwrap_or(150.0).max(5.0),
        height: env_f32("WGR_TW_ROGUE_HEIGHT").filter(|h| *h > 0.0),
        peak_at: env_f32("WGR_TW_ROGUE_PEAK_AT").filter(|t| *t >= 0.0),
    })
}

/// the glow gain (0 = off)
pub fn biolum_gain() -> f32 {
    static V: std::sync::OnceLock<f32> = std::sync::OnceLock::new();
    *V.get_or_init(|| match std::env::var("WGR_TW_BIOLUM") {
        Ok(v) if v.trim() == "0" => 0.0,
        Ok(v) => v.trim().parse::<f32>().ok().filter(|g| *g > 0.0).unwrap_or(BIOLUM_DEFAULT_GAIN).min(50.0),
        Err(_) => if BIOLUM_DEFAULT_ON { BIOLUM_DEFAULT_GAIN } else { 0.0 },
    })
}

/// The wind sea's peak wavenumber (rad/m): JONSWAP's fetch-limited peak, never below the fully
/// developed (Pierson-Moskowitz) one.
pub fn peak_wavenumber(wind: f32, fetch_km: f32) -> f32 {
    let u = wind.max(1.0);
    let f = (fetch_km.max(1.0)) * 1000.0;
    let w_jonswap = 22.0 * (GRAVITY * GRAVITY / (u * f)).cbrt();
    let w_pm = 0.877 * GRAVITY / u;
    let w = w_jonswap.max(w_pm);
    // wavelengths 60-300 m
    (w * w / GRAVITY).clamp(std::f32::consts::TAU / 300.0, std::f32::consts::TAU / 60.0)
}

#[derive(Clone, Copy, Debug, Default)]
struct Group {
    t0: f32,
    origin: [f32; 2],
    dir: [f32; 2],
    k: f32,
    len: f32,
    peak: f32,
}

impl Group {
    fn cg(&self) -> f32 {
        let w = (GRAVITY * self.k).sqrt();
        w / (2.0 * self.k)
    }
}

/// The sea the frame draws, for spawning a group.
#[derive(Clone, Copy, Debug)]
pub struct SeaNow {
    pub time: f32,
    pub wind: f32,
    pub wind_dir: [f32; 2],
    pub fetch_km: f32,
    /// drawn significant height (m), 4 sqrt(var) x amplitude
    pub hs: f32,
}

#[derive(Default)]
pub struct Lab {
    start: Option<f32>,
    next: Option<f32>,
    group: Option<Group>,
    night: f32,
    rng: u32,
    first_sent: bool,
    /// for the periodic log line: the current group's height (m) and distance to its aim (m)
    pub diag: Option<(f32, f32)>,
}

impl Lab {
    pub fn set_night(&mut self, night: f32) {
        self.night = night.clamp(0.0, 1.0);
    }

    fn rand(&mut self) -> f32 {
        // xorshift, seeded on first use
        if self.rng == 0 {
            self.rng = 0x9E37_79B9;
        }
        let mut x = self.rng;
        x ^= x << 13;
        x ^= x >> 17;
        x ^= x << 5;
        self.rng = x;
        (x >> 8) as f32 / (1u32 << 24) as f32
    }

    /// Send a group at the sea `AIM_AHEAD` m ahead of the camera, starting `approach` m up-sea of
    /// that aim point (it focuses there), `peak` m high at its focus.
    fn spawn(&mut self, sea: SeaNow, cam: [f32; 3], fwd: [f32; 3], approach: f32, peak: f32) {
        let k = peak_wavenumber(sea.wind, sea.fetch_km);
        let fl = (fwd[0] * fwd[0] + fwd[2] * fwd[2]).sqrt();
        let ahead = if fl > 1e-3 { [fwd[0] / fl, fwd[2] / fl] } else { sea.wind_dir };
        let aim = [cam[0] + ahead[0] * AIM_AHEAD, cam[2] + ahead[1] * AIM_AHEAD];
        let dir = sea.wind_dir;
        let mut g = Group { t0: sea.time, origin: [aim[0] - dir[0] * APPROACH, aim[1] - dir[1] * APPROACH], dir, k, len: std::f32::consts::TAU / k * 1.1, peak: peak.clamp(0.5, 30.0) };
        // the envelope is measured from APPROACH m up-sea; a shorter approach starts it part-way
        g.t0 = sea.time - (APPROACH - approach.clamp(0.0, APPROACH)) / g.cg();
        self.group = Some(g);
        self.next = None;
    }

    /// The group's lanes at `time` (None once it has run out, and then it is retired).
    fn step(&mut self, time: f32) -> Option<([f32; 4], [f32; 4], f32)> {
        let g = self.group?;
        let cg = g.cg();
        let w = (GRAVITY * g.k).sqrt();
        let t = time - g.t0;
        let s = cg * t;
        let away = s - APPROACH;
        if away > RUN_OUT {
            self.group = None;
            return None;
        }
        let h = g.peak * (0.3 + 0.7 * (-(away * away) / (FOCUS * FOCUS)).exp());
        let c = [g.origin[0] + g.dir[0] * s, g.origin[1] + g.dir[1] * s];
        // crests run at the phase speed, twice the group's: relative to the envelope's centre the
        // carrier's phase is k s - w t = -0.5 w t
        let phase = (-0.5 * w * t).rem_euclid(std::f32::consts::TAU);
        Some(([c[0], c[1], g.dir[0], g.dir[1]], [h, g.k, phase, g.len], away))
    }

    /// `cam` world position, `fwd` camera forward. Returns the three `tw.lab` lanes.
    pub fn lanes(&mut self, sea: SeaNow, cam: [f32; 3], fwd: [f32; 3]) -> [[f32; 4]; 3] {
        let mut out = [[0.0f32; 4]; 3];
        let g = biolum_gain() * self.night;
        out[2] = [BIOLUM_COLOUR[0] * g, BIOLUM_COLOUR[1] * g, BIOLUM_COLOUR[2] * g, sea.time];
        self.diag = None;
        let cfg = rogue_cfg();
        if !cfg.on {
            return out;
        }
        if self.start.is_some_and(|s| sea.time < s) {
            // the water clock was reset (new mission): start over
            *self = Lab { night: self.night, ..Default::default() };
        }
        let start = *self.start.get_or_insert(sea.time);
        // (the drawn sea's height is not known until the spectrum exists: no group before that)
        if self.group.is_none() && (cfg.height.is_some() || sea.hs > 0.05) {
            // a freak wave is over twice the significant height; capped, a 30 m wall reads as a mountain
            let peak = cfg.height.unwrap_or((2.2 * sea.hs).min(ROGUE_MAX));
            if let (Some(t), false) = (cfg.peak_at, self.first_sent) {
                // captures: the first group at once, focusing t s after the first frame
                let k = peak_wavenumber(sea.wind, sea.fetch_km);
                let cg = (GRAVITY / k).sqrt() * 0.5;
                self.spawn(sea, cam, fwd, cg * (t - (sea.time - start)), peak);
                self.first_sent = true;
            } else {
                let next = match self.next {
                    Some(n) => n,
                    None => {
                        let n = sea.time + cfg.every * (0.7 + 0.6 * self.rand());
                        self.next = Some(n);
                        n
                    }
                };
                if sea.wind >= cfg.min_wind && sea.time >= next {
                    self.spawn(sea, cam, fwd, APPROACH, peak);
                }
            }
        }
        if let Some((a, b, away)) = self.step(sea.time) {
            out[0] = a;
            out[1] = b;
            self.diag = Some((b[0], away));
        }
        out
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn peak_wavenumber_is_a_storm_wavelength() {
        // 20 m/s over 120 km: ~110 m waves (JONSWAP), never longer than the fully developed sea
        let l = std::f32::consts::TAU / peak_wavenumber(20.0, 120.0);
        assert!((80.0..160.0).contains(&l), "{l}");
        let l_light = std::f32::consts::TAU / peak_wavenumber(5.0, 120.0);
        assert!(l_light <= 61.0, "{l_light}");
    }

    #[test]
    fn a_group_focuses_on_its_aim_point_and_retires() {
        let mut lab = Lab::default();
        let sea = SeaNow { time: 10.0, wind: 20.0, wind_dir: [1.0, 0.0], fetch_km: 120.0, hs: 4.0 };
        // camera at the origin looking along +z: the aim point is (0, 150)
        lab.spawn(sea, [0.0, 5.0, 0.0], [0.0, 0.0, 1.0], 200.0, 8.8);
        let mut best = (0.0f32, [0.0f32; 2]);
        let mut t = 10.0;
        let mut ran_out = false;
        while t < 400.0 {
            match lab.step(t) {
                Some((a, b, _)) => {
                    if b[0] > best.0 {
                        best = (b[0], [a[0], a[1]]);
                    }
                }
                None => {
                    ran_out = true;
                    break;
                }
            }
            t += 0.25;
        }
        assert!(ran_out, "the group never retired");
        assert!((best.0 - 8.8).abs() < 0.05, "{best:?}");
        // at its peak the group's centre is at the aim point
        assert!((best.1[0] - 0.0).abs() < 3.0 && (best.1[1] - 150.0).abs() < 3.0, "{best:?}");
        // with a 200 m approach it focuses 200 / cg s after the spawn
        let k = peak_wavenumber(20.0, 120.0);
        let cg = (GRAVITY / k).sqrt() * 0.5;
        let mut lab2 = Lab::default();
        lab2.spawn(sea, [0.0, 5.0, 0.0], [0.0, 0.0, 1.0], 200.0, 8.8);
        let (_, b, away) = lab2.step(10.0 + 200.0 / cg).unwrap();
        assert!(away.abs() < 0.5 && (b[0] - 8.8).abs() < 0.01, "{away} {b:?}");
    }
}
