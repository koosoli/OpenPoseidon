//! TUNNEL-GRADE (owner 18.11.): the Unreal tunnel map's post-process grade, under the ground only.
//!
//! The reference tunnel gets its look from Unreal's post-process volume rather than from its
//! lights: an exposure bias of -2.5 EV, a per-channel saturation (0.59, 1, 1, 1), a colour LUT
//! (`T_LUT_Grading`, intensity 0.96: black -> (1, 9, 15), grey 128 -> (81, 149, 151), i.e. teal
//! shadows) and a vignette of 0.53. This module carries those four into the HDR tonemap resolve
//! (tonemap.wgsl, `grade` / `grade_sat`), weighted by the camera's underground factor
//! (`cam_underground`, the terrain-hole rule of EngineWgpu::SetTerrainHoles) exactly like the
//! tunnel haze -- above ground the factor is 0 and nothing changes.
//!
//! Off by default. SQF `setTunnelGrade [lut, strength, biasEV, saturation, vignette]`
//! (Engine::SetTunnelGrade) sets the runtime tunables below and hands the LUT over through
//! `wgr_set_tunnel_grade_lut`; start files can set the same tunables as environment variables
//! (plus `WGR_TUNNEL_GRADE_LUT_FILE` for the LUT, read by EngineWgpu at startup).
//!
//! | tunable                         | meaning                                   | default |
//! |---------------------------------|-------------------------------------------|---------|
//! | `WGR_TUNNEL_GRADE`              | on (1) / off (0)                          | 0       |
//! | `WGR_TUNNEL_GRADE_LUT`          | LUT strength 0..1 (needs a LUT loaded)    | 1       |
//! | `WGR_TUNNEL_GRADE_BIAS`         | exposure bias in EV (-8..8)               | 0       |
//! | `WGR_TUNNEL_GRADE_SAT_R/_G/_B`  | saturation per channel (0..4)             | 1       |
//! | `WGR_TUNNEL_GRADE_VIGNETTE`     | Unreal vignette intensity (0..2)          | 0       |
//!
//! The environment variable `WGR_TUNNEL_GRADE=0` is a hard off switch: it wins over the script.

use std::sync::Mutex;
use std::sync::atomic::{AtomicU64, Ordering};

/// Edge length of the 3D LUT (Unreal's 256x16 strip = 16 slices of 16x16).
pub const LUT_SIZE: u32 = 16;
const LUT_BYTES: usize = (LUT_SIZE * LUT_SIZE * LUT_SIZE * 4) as usize;

static LUT: Mutex<Option<Vec<u8>>> = Mutex::new(None);
static LUT_GENERATION: AtomicU64 = AtomicU64::new(0);

/// Bumped whenever the LUT is set or cleared (the tonemap re-uploads its 3D texture then).
pub fn lut_generation() -> u64 {
    LUT_GENERATION.load(Ordering::Relaxed)
}

/// The identity LUT (RGBA8, texel (r, g, b) at index (b * N + g) * N + r).
pub fn identity_lut() -> Vec<u8> {
    let n = LUT_SIZE as usize;
    let mut v = Vec::with_capacity(LUT_BYTES);
    let q = |i: usize| ((i * 255 + (n - 1) / 2) / (n - 1)) as u8;
    for b in 0..n {
        for g in 0..n {
            for r in 0..n {
                v.extend_from_slice(&[q(r), q(g), q(b), 255]);
            }
        }
    }
    v
}

/// Unreal's LUT strip (width N*N, height N, RGBA8: N slices side by side along blue, x inside a
/// slice = red, y = green) -> a 3D volume in `wgpu` order (x = red, y = green, z = blue). Only
/// N = 16 (the 256x16 strip) is accepted.
pub fn strip_to_volume(strip: &[u8], width: u32, height: u32) -> Option<Vec<u8>> {
    let n = LUT_SIZE as usize;
    if width != LUT_SIZE * LUT_SIZE
        || height != LUT_SIZE
        || strip.len() < (width * height * 4) as usize
    {
        return None;
    }
    let w = width as usize;
    let mut v = Vec::with_capacity(LUT_BYTES);
    for b in 0..n {
        for g in 0..n {
            for r in 0..n {
                let o = (g * w + b * n + r) * 4;
                v.extend_from_slice(&[strip[o], strip[o + 1], strip[o + 2], 255]);
            }
        }
    }
    Some(v)
}

/// Set (Some) or clear (None) the LUT. Returns false for a strip of the wrong size (the old LUT
/// stays then).
pub fn set_lut_strip(strip: Option<(&[u8], u32, u32)>) -> bool {
    let vol = match strip {
        Some((data, w, h)) => match strip_to_volume(data, w, h) {
            Some(v) => Some(v),
            None => return false,
        },
        None => None,
    };
    if let Ok(mut l) = LUT.lock() {
        *l = vol;
        LUT_GENERATION.fetch_add(1, Ordering::Relaxed);
        true
    } else {
        false
    }
}

/// The LUT volume to upload (identity when none is set) -- for the tonemap's 3D texture.
pub fn lut_volume() -> (Vec<u8>, bool) {
    match LUT.lock().ok().and_then(|l| l.clone()) {
        Some(v) => (v, true),
        None => (identity_lut(), false),
    }
}

fn lut_loaded() -> bool {
    LUT.lock().map(|l| l.is_some()).unwrap_or(false)
}

/// `WGR_TUNNEL_GRADE=0` in the environment switches the grade off whatever a script asks for.
fn env_kill() -> bool {
    static KILL: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    *KILL.get_or_init(|| {
        std::env::var("WGR_TUNNEL_GRADE")
            .map(|v| v.trim() == "0")
            .unwrap_or(false)
    })
}

/// The two renderer-side vec4s after the tone tail (tonemap.wgsl `grade`, `grade_sat`) for a
/// camera `underground` (0..1):
/// `grade` = (LUT strength, linear exposure multiplier, vignette intensity, 0),
/// `grade_sat` = (saturation r, g, b, 1 when the block runs).
/// All neutral -- (0, 1, 0, 0), (1, 1, 1, 0) -- when off, above ground, or killed.
pub fn grade_tail(underground: f32) -> [[f32; 4]; 2] {
    grade_tail_with(underground, lut_loaded())
}

pub(crate) fn grade_tail_with(underground: f32, has_lut: bool) -> [[f32; 4]; 2] {
    use crate::tunables::{tune, tune_flag};
    const NEUTRAL: [[f32; 4]; 2] = [[0.0, 1.0, 0.0, 0.0], [1.0, 1.0, 1.0, 0.0]];
    let u = if underground.is_finite() {
        underground.clamp(0.0, 1.0)
    } else {
        0.0
    };
    if env_kill() || !tune_flag("WGR_TUNNEL_GRADE", false) || u <= 0.02 {
        return NEUTRAL;
    }
    let f = |name: &str, d: f32, lo: f32, hi: f32| {
        let v = tune(name, d);
        if v.is_finite() { v.clamp(lo, hi) } else { d }
    };
    let strength = if has_lut {
        f("WGR_TUNNEL_GRADE_LUT", 1.0, 0.0, 1.0)
    } else {
        0.0
    };
    let bias = f("WGR_TUNNEL_GRADE_BIAS", 0.0, -8.0, 8.0);
    let vignette = f("WGR_TUNNEL_GRADE_VIGNETTE", 0.0, 0.0, 2.0);
    let sat = [
        f("WGR_TUNNEL_GRADE_SAT_R", 1.0, 0.0, 4.0),
        f("WGR_TUNNEL_GRADE_SAT_G", 1.0, 0.0, 4.0),
        f("WGR_TUNNEL_GRADE_SAT_B", 1.0, 0.0, 4.0),
    ];
    let lerp = |a: f32, b: f32| a + (b - a) * u;
    [
        [strength * u, (bias * u).exp2(), vignette * u, 0.0],
        [lerp(1.0, sat[0]), lerp(1.0, sat[1]), lerp(1.0, sat[2]), 1.0],
    ]
}

#[cfg(test)]
mod tests {
    use super::*;

    // One test touches the global tunables, so the cases run in sequence inside it.
    #[test]
    fn tunnel_grade_is_neutral_unless_switched_on_and_underground() {
        if std::env::var("WGR_TUNNEL_GRADE").is_ok() {
            return;
        }
        let neutral = [[0.0, 1.0, 0.0, 0.0], [1.0, 1.0, 1.0, 0.0]];
        assert_eq!(grade_tail_with(1.0, true), neutral, "off by default");
        crate::tunables::set("WGR_TUNNEL_GRADE", 1.0);
        crate::tunables::set("WGR_TUNNEL_GRADE_LUT", 0.96);
        crate::tunables::set("WGR_TUNNEL_GRADE_BIAS", -2.5);
        crate::tunables::set("WGR_TUNNEL_GRADE_SAT_R", 0.59);
        crate::tunables::set("WGR_TUNNEL_GRADE_VIGNETTE", 0.53);
        assert_eq!(
            grade_tail_with(0.0, true),
            neutral,
            "above ground nothing changes"
        );
        let t = grade_tail_with(1.0, true);
        assert!((t[0][0] - 0.96).abs() < 1e-6);
        assert!((t[0][1] - 2f32.powf(-2.5)).abs() < 1e-6);
        assert!((t[0][2] - 0.53).abs() < 1e-6);
        assert_eq!(&t[1], &[0.59, 1.0, 1.0, 1.0]);
        assert_eq!(
            grade_tail_with(1.0, false)[0][0],
            0.0,
            "no LUT loaded = no LUT blend"
        );
        let h = grade_tail_with(0.5, true);
        assert!(
            (h[0][1] - 2f32.powf(-1.25)).abs() < 1e-6,
            "blended by the underground factor"
        );
        for n in [
            "WGR_TUNNEL_GRADE",
            "WGR_TUNNEL_GRADE_LUT",
            "WGR_TUNNEL_GRADE_BIAS",
            "WGR_TUNNEL_GRADE_SAT_R",
            "WGR_TUNNEL_GRADE_VIGNETTE",
        ] {
            crate::tunables::set(n, f32::NAN);
        }
        assert_eq!(grade_tail_with(1.0, true), neutral);
    }

    #[test]
    fn tunnel_grade_strip_maps_unreal_slices_to_blue() {
        let (w, h) = (256u32, 16u32);
        let mut strip = vec![0u8; (w * h * 4) as usize];
        // Unreal strip pixel (x = b * 16 + r, y = g) holds (r, g, b) * 17.
        for y in 0..16usize {
            for x in 0..256usize {
                let o = (y * 256 + x) * 4;
                strip[o] = ((x % 16) * 17) as u8;
                strip[o + 1] = (y * 17) as u8;
                strip[o + 2] = ((x / 16) * 17) as u8;
                strip[o + 3] = 255;
            }
        }
        let v = strip_to_volume(&strip, w, h).expect("256x16 accepted");
        assert_eq!(
            v,
            identity_lut(),
            "an identity strip becomes the identity volume"
        );
        assert!(strip_to_volume(&strip, 1024, 32).is_none());
        assert!(strip_to_volume(&strip[..100], w, h).is_none());
    }
}
