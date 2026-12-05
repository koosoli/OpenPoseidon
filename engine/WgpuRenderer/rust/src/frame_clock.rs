//! VFX-VIDEO: the effect clock of the renderer's own simulations (fire solver, debris, mud,
//! leaf fall, fire-ghost smoke). Each of them measures its frame step with `Instant`, i.e. in
//! REAL time, so they ignore the game's time acceleration and keep running while a frame is
//! being read back for a capture. For a frame-by-frame video capture (`triCaptureFrames`) the
//! engine pins that step to a fixed number of seconds per frame -- the same game-time step it
//! pins the simulation to -- so every effect advances exactly as far between two pictures.
//!
//! Off (0) by default: then `frame_dt` returns the measured real time, bit for bit as before.

use std::sync::atomic::{AtomicU32, Ordering};
use std::time::Instant;

/// f32 bits of the pinned step; 0 = off.
static OVERRIDE_BITS: AtomicU32 = AtomicU32::new(0);

/// Pin every renderer effect clock to `dt` seconds per frame; `dt <= 0` (or not finite) = off.
pub fn set_override(dt: f32) {
    let bits = if dt.is_finite() && dt > 0.0 {
        dt.to_bits()
    } else {
        0
    };
    OVERRIDE_BITS.store(bits, Ordering::Relaxed);
}

/// The pinned step, if one is set.
pub fn override_dt() -> Option<f32> {
    match OVERRIDE_BITS.load(Ordering::Relaxed) {
        0 => None,
        bits => Some(f32::from_bits(bits)),
    }
}

/// This frame's step for an effect that keeps its own `last` stamp: the real time since
/// `last` (`first` on the first call), or the pinned step while one is set. Always updates
/// `last`, so switching the pin off resumes with a normal step rather than one spanning the
/// whole capture. The caller keeps its own clamp.
pub fn frame_dt(last: &mut Option<Instant>, first: f32) -> f32 {
    let now = Instant::now();
    let real = last.map_or(first, |l| (now - l).as_secs_f32());
    *last = Some(now);
    override_dt().unwrap_or(real)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn pinned_step_replaces_real_time_and_unpins() {
        let mut last = None;
        set_override(0.0);
        assert_eq!(frame_dt(&mut last, 0.5), 0.5);
        set_override(1.0 / 30.0);
        assert_eq!(frame_dt(&mut last, 0.5), 1.0 / 30.0);
        set_override(f32::NAN);
        assert!(override_dt().is_none());
        assert!(frame_dt(&mut last, 0.5) < 0.5);
        set_override(0.0);
    }
}
