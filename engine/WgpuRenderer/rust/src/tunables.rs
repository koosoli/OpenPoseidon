//! TUNNEL-OPTIK A1: runtime tunables -- named f32 knobs that can be changed while the game runs.
//!
//! A knob is read with [`tune`]`(name, default)`: the value last set through
//! `wgr_set_tunable` (SQF `triRenderTune [name, value]`) wins; otherwise the environment
//! variable of the same name, parsed once; otherwise `default`. Setting NaN forgets the runtime
//! value, so the knob falls back to its environment/default again.
//!
//! The point is one game launch that sweeps many looks: every `WGR_CAVE_*` /
//! `WGR_TUNNEL_HAZE_*` reader that used to cache its env var forever now asks here every frame.
//! A lookup is a mutex and a hash probe; a frame does a few dozen, which is noise.

use std::collections::HashMap;
use std::sync::atomic::{AtomicU64, Ordering};
use std::sync::{Mutex, OnceLock};

struct Registry {
    /// Runtime values (set through the C ABI).
    set: HashMap<String, f32>,
    /// Environment values, parsed once per name (None = absent or unparseable).
    env: HashMap<String, Option<f32>>,
}

fn registry() -> &'static Mutex<Registry> {
    static R: OnceLock<Mutex<Registry>> = OnceLock::new();
    R.get_or_init(|| Mutex::new(Registry { set: HashMap::new(), env: HashMap::new() }))
}

static GENERATION: AtomicU64 = AtomicU64::new(0);

/// Bumped on every set/reset, so a caller can cache derived state and rebuild it only when a
/// knob actually changed.
pub fn generation() -> u64 {
    GENERATION.load(Ordering::Relaxed)
}

fn parse_env(name: &str) -> Option<f32> {
    std::env::var(name).ok().and_then(|v| v.trim().parse::<f32>().ok()).filter(|v| v.is_finite())
}

/// The value of knob `name`: runtime set value, else env var `name` (parsed once), else `default`.
pub fn tune(name: &str, default: f32) -> f32 {
    let Ok(mut r) = registry().lock() else {
        return default;
    };
    if let Some(v) = r.set.get(name) {
        return *v;
    }
    if let Some(v) = r.env.get(name) {
        return v.unwrap_or(default);
    }
    let v = parse_env(name);
    r.env.insert(name.to_owned(), v);
    v.unwrap_or(default)
}

/// Like [`tune`], but a value that is negative falls back to `default` (the old env readers'
/// rule for knobs that only make sense >= 0).
pub fn tune_nonneg(name: &str, default: f32) -> f32 {
    let v = tune(name, default);
    if v >= 0.0 { v } else { default }
}

/// A boolean knob: 0 = off, anything else = on. Env strings other than a number keep the
/// historical "not '0' means on" reading.
pub fn tune_flag(name: &str, default: bool) -> bool {
    if let Ok(r) = registry().lock() {
        if let Some(v) = r.set.get(name) {
            return *v != 0.0;
        }
    }
    match std::env::var(name) {
        Ok(v) => v.trim() != "0",
        Err(_) => default,
    }
}

/// Set knob `name` to `value`; NaN (or any non-finite value) resets it to env/default.
/// Returns true when the stored state changed.
pub fn set(name: &str, value: f32) -> bool {
    let name = name.trim();
    if name.is_empty() {
        return false;
    }
    let Ok(mut r) = registry().lock() else {
        return false;
    };
    let changed = if value.is_finite() {
        r.set.insert(name.to_owned(), value) != Some(value)
    } else {
        r.set.remove(name).is_some()
    };
    if changed {
        GENERATION.fetch_add(1, Ordering::Relaxed);
    }
    changed
}

/// The runtime value of `name`, if one is set (not the env/default fallback).
#[allow(dead_code)]
pub fn get_set(name: &str) -> Option<f32> {
    registry().lock().ok().and_then(|r| r.set.get(name).copied())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn tunable_falls_back_to_default_then_takes_the_set_value_then_resets() {
        let n = "WGR_TEST_TUNABLE_A1_UNIQUE";
        assert_eq!(tune(n, 0.25), 0.25);
        let g0 = generation();
        assert!(set(n, 3.5));
        assert!(generation() > g0);
        assert_eq!(tune(n, 0.25), 3.5);
        assert!(!set(n, 3.5), "same value is not a change");
        assert!(set(n, f32::NAN));
        assert_eq!(tune(n, 0.25), 0.25);
        assert_eq!(get_set(n), None);
    }

    #[test]
    fn tunable_nonneg_and_flag() {
        let n = "WGR_TEST_TUNABLE_A1_NONNEG";
        set(n, -1.0);
        assert_eq!(tune_nonneg(n, 2.0), 2.0);
        set(n, 0.0);
        assert!(!tune_flag(n, true));
        set(n, 1.0);
        assert!(tune_flag(n, false));
        set(n, f32::NAN);
        assert!(tune_flag(n, true));
        assert!(!set("  ", 1.0), "empty name refused");
    }
}
