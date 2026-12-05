//! ROAD-LOAD: the object pipeline variants this machine has used, kept on disk so the next launch
//! compiles them at start-up instead of when a draw first needs one.
//!
//! Object pipelines are built lazily, one per (blend, depth, offset, cutout, ...) key, on two
//! background threads (PERF-PIPE-ASYNC), and a draw whose set is not built yet is not drawn. With
//! the Vulkan pipeline cache warm a compile is 10-170 ms and nobody notices. After any change to
//! `shader3d.wgsl` -- every deploy that touches a shader -- the cache misses and each compile is the
//! driver's full compile of the object shader: measured 8-23 s per variant on the owner's PC
//! (Everon pose 5258/4035, 2026-11-24), queued two at a time, 14 of them after the world opened.
//! Roads are OnSurface (`Offset::Decal`) and were among the last: 248 road and decal draws a second
//! were left out and the road appeared 20-60 s after the mission started.
//!
//! The keys do not depend on the shader source, so the list a previous build wrote is the right
//! list for this one. It is read when the object renderer is created (menu time) and every key is
//! queued as a low-priority job; a draw that needs one of them first moves it to the front
//! (`PipeWorker::promote`). Keys first seen this run are appended, so the list follows what is
//! actually drawn. The same idea as DXVK's state cache and Unreal's bundled PSO cache: record the
//! state combinations, compile them before they are needed.
//!
//! `WGR_PIPELINE_PREWARM=0` turns it off (draw-time compiles only, the old behaviour). The file sits
//! next to the pipeline cache (`WGR_PIPELINE_CACHE_DIR`, default `%LOCALAPPDATA%\OpenPoseidon`).

use super::{Offset, PipelineKey, PrepassKey};
use std::io::Write;
use std::path::{Path, PathBuf};

/// More than this many lines and the list is not extended (a runaway writer cannot grow it forever).
const MAX_KEYS: usize = 512;
const FILE_NAME: &str = "wgpu_pipeline_keys_v1.txt";

#[derive(Clone, Copy, PartialEq, Eq, Hash, Debug)]
pub(super) enum AnyKey {
    Main(PipelineKey),
    Prepass(PrepassKey),
}

pub(super) fn enabled() -> bool {
    static ON: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    *ON.get_or_init(|| std::env::var("WGR_PIPELINE_PREWARM").as_deref() != Ok("0"))
}

pub(super) fn default_path() -> Option<PathBuf> {
    crate::pipeline_cache::cache_dir().map(|d| d.join(FILE_NAME))
}

fn offset_code(o: Offset) -> u32 {
    match o {
        Offset::None => 0,
        Offset::Decal => 1,
        Offset::Shadow => 2,
        Offset::ZBias(n) => 10 + u32::from(n),
    }
}

fn offset_from(code: u32) -> Option<Offset> {
    Some(match code {
        0 => Offset::None,
        1 => Offset::Decal,
        2 => Offset::Shadow,
        11..=13 => Offset::ZBias((code - 10) as u8),
        _ => return None,
    })
}

pub(super) fn encode(k: &AnyKey) -> String {
    match k {
        AnyKey::Main(m) => format!(
            "m {} {} {} {} {} {} {}",
            m.blend,
            m.depth,
            offset_code(m.offset),
            m.alpha_ref_bits,
            u8::from(m.skinned),
            u8::from(m.double_sided),
            u8::from(m.depth_write_off)
        ),
        AnyKey::Prepass(p) => {
            format!("p {} {} {}", u8::from(p.skinned), p.alpha_ref_bits, u8::from(p.solid_blend))
        }
    }
}

/// One line back into a key; None for anything malformed or out of range (the file is a cache,
/// never trusted: a bad line is skipped, not fatal).
pub(super) fn decode(line: &str) -> Option<AnyKey> {
    let mut it = line.split_ascii_whitespace();
    let tag = it.next()?;
    let mut num = || it.next().and_then(|v| v.parse::<u32>().ok());
    let flag = |v: u32| match v {
        0 => Some(false),
        1 => Some(true),
        _ => None,
    };
    let key = match tag {
        "m" => {
            let (blend, depth, offset, alpha) = (num()?, num()?, num()?, num()?);
            let (skinned, double_sided, write_off) = (num()?, num()?, num()?);
            if blend > u32::from(u8::MAX) || depth > 2 {
                return None;
            }
            AnyKey::Main(PipelineKey {
                blend: blend as u8,
                depth: depth as u8,
                offset: offset_from(offset)?,
                alpha_ref_bits: alpha,
                skinned: flag(skinned)?,
                double_sided: flag(double_sided)?,
                depth_write_off: flag(write_off)?,
            })
        }
        "p" => {
            let (skinned, alpha, solid) = (num()?, num()?, num()?);
            AnyKey::Prepass(PrepassKey { skinned: flag(skinned)?, alpha_ref_bits: alpha, solid_blend: flag(solid)? })
        }
        _ => return None,
    };
    // Cutout thresholds are finite values in [0, 1]; anything else is not a key this renderer made.
    let alpha = match key {
        AnyKey::Main(m) => f32::from_bits(m.alpha_ref_bits),
        AnyKey::Prepass(p) => f32::from_bits(p.alpha_ref_bits),
    };
    (alpha.is_finite() && (0.0..=1.0).contains(&alpha)).then_some(key)
}

/// The recorded keys, deduplicated, in file order (the order they were first needed).
pub(super) fn load(path: &Path) -> Vec<AnyKey> {
    let Ok(text) = std::fs::read_to_string(path) else { return Vec::new() };
    let mut seen = rustc_hash::FxHashSet::default();
    text.lines().filter_map(decode).filter(|k| seen.insert(*k)).take(MAX_KEYS).collect()
}

/// The key list of one run: what was loaded, plus what this run appends.
pub(super) struct KeyLog {
    path: Option<PathBuf>,
    known: rustc_hash::FxHashSet<AnyKey>,
}

impl KeyLog {
    pub(super) fn new(path: Option<PathBuf>, loaded: &[AnyKey]) -> Self {
        Self { path, known: loaded.iter().copied().collect() }
    }

    /// Append `key` if the list does not hold it yet. Errors are ignored: the list is an
    /// optimisation, and a read-only or missing directory only means no prewarm next time.
    pub(super) fn note(&mut self, key: AnyKey) {
        if self.known.len() >= MAX_KEYS || !self.known.insert(key) {
            return;
        }
        let Some(path) = &self.path else { return };
        if let Some(dir) = path.parent() {
            let _ = std::fs::create_dir_all(dir);
        }
        if let Ok(mut f) = std::fs::OpenOptions::new().create(true).append(true).open(path) {
            let _ = writeln!(f, "{}", encode(&key));
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn main_key(offset: Offset, alpha: f32) -> AnyKey {
        AnyKey::Main(PipelineKey {
            blend: 1,
            depth: 1,
            offset,
            alpha_ref_bits: alpha.to_bits(),
            skinned: false,
            double_sided: true,
            depth_write_off: false,
        })
    }

    #[test]
    fn every_key_shape_round_trips() {
        let keys = [
            main_key(Offset::None, 0.0),
            main_key(Offset::Decal, 0.0039),
            main_key(Offset::Shadow, 1.0),
            main_key(Offset::ZBias(3), 0.5),
            AnyKey::Prepass(PrepassKey { skinned: true, alpha_ref_bits: 0.5f32.to_bits(), solid_blend: true }),
        ];
        for k in keys {
            assert_eq!(decode(&encode(&k)), Some(k), "{}", encode(&k));
        }
    }

    #[test]
    fn malformed_lines_are_skipped_not_fatal() {
        for bad in ["", "m", "m 1 1 1", "x 1 2 3", "m 1 9 0 0 0 0 0", "m 1 1 7 0 0 0 0", "p 2 0 0",
            "m 1 1 0 2143289344 0 0 0" /* NaN */, "m 1 1 0 1073741824 0 0 0" /* 2.0 */]
        {
            assert_eq!(decode(bad), None, "{bad:?}");
        }
    }

    #[test]
    fn the_list_survives_a_restart_and_does_not_repeat() {
        let dir = std::env::temp_dir().join(format!("wgr-pipeline-keys-test-{}", std::process::id()));
        let path = dir.join(FILE_NAME);
        let _ = std::fs::remove_file(&path);
        let road = main_key(Offset::Decal, 0.0);
        let tree = main_key(Offset::None, 0.5);
        let mut log = KeyLog::new(Some(path.clone()), &load(&path));
        log.note(road);
        log.note(tree);
        log.note(road);
        assert_eq!(load(&path), vec![road, tree]);
        // Next launch: both are known, nothing is written twice.
        let mut again = KeyLog::new(Some(path.clone()), &load(&path));
        again.note(tree);
        assert_eq!(std::fs::read_to_string(&path).unwrap().lines().count(), 2);
        let _ = std::fs::remove_dir_all(&dir);
    }
}
