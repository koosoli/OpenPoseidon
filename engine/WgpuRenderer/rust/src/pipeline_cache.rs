//! LOAD-004: a Vulkan pipeline cache kept on disk between launches.
//!
//! The renderer spent ~14 s building pipelines on EVERY launch of the owner's PC (gfx3d 5.2 s for
//! about a dozen pipelines, terrain 3.7 s, grass 3.3 s, measured 2026-10-24 with build 1c9e098),
//! the second launch of a build exactly as slow as the first. The SPIR-V wgpu hands the driver is
//! identical from run to run (`shader_cpu_timing`), and the CPU part of a pipeline (compose,
//! validate, SPIR-V) is a few ms -- the time is the driver's compile, and the driver's own
//! implicit disk cache evidently does not serve it there. A `wgpu::PipelineCache` seeded from the
//! last run's data lets vkCreate*Pipelines reuse the compiled code.
//!
//! One cache, for the one device the renderer creates. [`get`] answers only for that device, so
//! a test that opens a second device in the same process builds without a cache rather than with
//! one that belongs to another device. The data is written after start-up and when the renderer
//! is dropped, via a temporary file and a rename, so a crash mid-write cannot leave a torn file;
//! the driver validates what it is given and an outdated or foreign blob is ignored (`fallback`).
//!
//! `WGR_PIPELINE_CACHE=0` turns it off; `WGR_PIPELINE_CACHE_DIR` overrides the directory
//! (default `%LOCALAPPDATA%\OpenPoseidon`, elsewhere `$XDG_CACHE_HOME` / `~/.cache`).

//!
//! ALLOC-16MB (2026-11-17): the cache is bounded and its save cannot abort the process.
//! The driver never evicts, so every dev build with changed shaders added its pipelines to
//! the blob and nothing left it: 225 MB on 2026-10-31, 1.14 GB by 2026-11-17, all of it
//! resident in the driver for the whole run. And `PipelineCache::get_data` (wgpu-core 30,
//! device/global.rs `pipeline_cache_get_data`) prepends its header with `Vec::splice(..0)` on
//! the exact-size Vec the driver filled, which reallocates to TWICE the blob while the first
//! copy is alive: a 2.28 GB single allocation at exit on top of 1.14 GB -- the
//! "memory allocation of 22xxxxxxxx bytes failed" abort that ended a third of the capture
//! runs whenever the machine's commit charge was near its limit. So:
//!   * a blob on disk over `WGR_PIPELINE_CACHE_MAX_MB` (default 512, 0 = no cap) is not
//!     loaded; the run starts an empty cache and its save replaces the file with only the
//!     pipelines this build uses (one slower launch, then warm again);
//!   * a save is skipped when no pipeline was built since the last one, and (Windows) when the
//!     available commit cannot take ~3x the blob plus a margin: a skipped save costs a slower
//!     next launch, an abort costs the run;
//!   * temporary files a killed run left behind (`<key>.tmp<pid>`, up to 2 GB each) are
//!     removed at start-up once they are an hour old.

use std::path::{Path, PathBuf};
use std::sync::OnceLock;
use std::sync::atomic::{AtomicU64, AtomicUsize, Ordering};

struct Installed {
    device: wgpu::Device,
    cache: wgpu::PipelineCache,
    path: PathBuf,
    loaded_bytes: usize,
}

static INSTALLED: OnceLock<Installed> = OnceLock::new();
/// Pipelines built against the cache so far ([`get`] calls); a save with no new ones is skipped.
static BUILDS: AtomicU64 = AtomicU64::new(0);
/// `BUILDS` at the last save that read the cache back.
static SAVED_AT: AtomicU64 = AtomicU64::new(u64::MAX);
/// Size of the blob as last seen (loaded or saved), for the commit check before the next save.
static LAST_BYTES: AtomicUsize = AtomicUsize::new(0);

const MB: u64 = 1024 * 1024;
const STALE_TEMP_SECONDS: u64 = 3600;

/// The largest blob loaded from disk, in bytes; None = no cap.
fn max_bytes() -> Option<u64> {
    let mb = std::env::var("WGR_PIPELINE_CACHE_MAX_MB")
        .ok()
        .and_then(|v| v.trim().parse::<u64>().ok())
        .unwrap_or(512);
    (mb > 0).then(|| mb * MB)
}

/// Bytes a `get_data` of a `blob`-byte cache needs at its peak: the driver's exact-size copy,
/// wgpu's reallocation to twice that while it is alive, and a margin for everything else.
fn save_peak_bytes(blob: u64) -> u64 {
    3 * blob + 256 * MB
}

/// Commit the process can still take (Windows: `ullAvailPageFile`); None where unknown.
#[cfg(windows)]
fn available_commit() -> Option<u64> {
    #[repr(C)]
    struct MemoryStatusEx {
        length: u32,
        memory_load: u32,
        total_phys: u64,
        avail_phys: u64,
        total_page_file: u64,
        avail_page_file: u64,
        total_virtual: u64,
        avail_virtual: u64,
        avail_extended_virtual: u64,
    }
    #[link(name = "kernel32")]
    unsafe extern "system" {
        fn GlobalMemoryStatusEx(buffer: *mut MemoryStatusEx) -> i32;
    }
    // SAFETY: a zeroed MEMORYSTATUSEX with its length set is what the call expects.
    let mut status: MemoryStatusEx = unsafe { std::mem::zeroed() };
    status.length = size_of::<MemoryStatusEx>() as u32;
    (unsafe { GlobalMemoryStatusEx(&mut status) } != 0).then_some(status.avail_page_file)
}

#[cfg(not(windows))]
fn available_commit() -> Option<u64> {
    None
}

/// Remove `<stem>.tmp<pid>` files older than an hour: a run killed between write and rename
/// leaves one (2026-11-17: 69 of them, 37 GB on C:). Returns (files, bytes) removed.
fn remove_stale_temps(dir: &Path, stem: &str) -> (usize, u64) {
    let prefix = format!("{stem}.tmp");
    let mut removed = (0, 0);
    let Ok(entries) = std::fs::read_dir(dir) else { return removed };
    for entry in entries.flatten() {
        let name = entry.file_name();
        let Some(name) = name.to_str() else { continue };
        let Some(pid) = name.strip_prefix(&prefix) else { continue };
        if pid.is_empty() || !pid.bytes().all(|b| b.is_ascii_digit()) {
            continue;
        }
        let Ok(meta) = entry.metadata() else { continue };
        let old = meta
            .modified()
            .ok()
            .and_then(|m| m.elapsed().ok())
            .is_some_and(|age| age.as_secs() >= STALE_TEMP_SECONDS);
        if meta.is_file() && old && std::fs::remove_file(entry.path()).is_ok() {
            removed.0 += 1;
            removed.1 += meta.len();
        }
    }
    removed
}

pub fn enabled() -> bool {
    std::env::var("WGR_PIPELINE_CACHE").as_deref() != Ok("0")
}

/// The feature to request at device creation, if the adapter has it and the cache is on.
pub fn feature(adapter: &wgpu::Adapter) -> wgpu::Features {
    if enabled() {
        adapter.features() & wgpu::Features::PIPELINE_CACHE
    } else {
        wgpu::Features::empty()
    }
}

pub(crate) fn cache_dir() -> Option<PathBuf> {
    if let Some(d) = std::env::var_os("WGR_PIPELINE_CACHE_DIR") {
        return Some(PathBuf::from(d));
    }
    if let Some(d) = std::env::var_os("LOCALAPPDATA") {
        return Some(PathBuf::from(d).join("OpenPoseidon"));
    }
    if let Some(d) = std::env::var_os("XDG_CACHE_HOME") {
        return Some(PathBuf::from(d).join("openposeidon"));
    }
    std::env::var_os("HOME").map(|h| PathBuf::from(h).join(".cache").join("openposeidon"))
}

/// Create the cache for `device` from the last run's data. Returns a log line, or None when the
/// cache is off, unsupported or already installed.
pub fn install(device: &wgpu::Device, adapter_info: &wgpu::AdapterInfo) -> Option<String> {
    if !enabled() || !device.features().contains(wgpu::Features::PIPELINE_CACHE) || INSTALLED.get().is_some() {
        return None;
    }
    let key = wgpu::util::pipeline_cache_key(adapter_info)?;
    let dir = cache_dir()?;
    let path = dir.join(format!("{key}.bin"));
    let (stale_files, stale_bytes) = remove_stale_temps(&dir, &key);
    let on_disk = std::fs::metadata(&path).map_or(0, |m| m.len());
    let over_cap = max_bytes().is_some_and(|cap| on_disk > cap);
    let data = if over_cap { None } else { std::fs::read(&path).ok() };
    let loaded_bytes = data.as_ref().map_or(0, |d| d.len());
    LAST_BYTES.store(loaded_bytes, Ordering::Relaxed);
    // SAFETY: the data is only ever bytes this module wrote from `PipelineCache::get_data` (or
    // nothing); wgpu and the driver validate the header (vendor, device, driver version, wgpu
    // version) and with `fallback: true` an unusable blob yields an empty cache instead.
    let cache = unsafe {
        device.create_pipeline_cache(&wgpu::PipelineCacheDescriptor {
            label: Some("wgr_pipeline_cache"),
            data: data.as_deref(),
            fallback: true,
        })
    };
    let mut line = format!(
        "wgpu pipeline cache: {} ({} KB loaded) (WGR_PIPELINE_CACHE=0 turns it off)",
        path.display(),
        loaded_bytes / 1024
    );
    if over_cap {
        line += &format!(
            "; the {} MB on disk is over WGR_PIPELINE_CACHE_MAX_MB={}, starting empty (this launch rebuilds its pipelines)",
            on_disk / MB,
            max_bytes().unwrap_or(0) / MB
        );
    }
    if stale_files > 0 {
        line += &format!("; removed {stale_files} stale temporary files ({} MB)", stale_bytes / MB);
    }
    let _ = INSTALLED.set(Installed { device: device.clone(), cache, path, loaded_bytes });
    Some(line)
}

/// The cache for pipelines built on `device`; None for any other device or when not installed.
pub fn get(device: &wgpu::Device) -> Option<&'static wgpu::PipelineCache> {
    match INSTALLED.get() {
        Some(i) if i.device == *device => {
            BUILDS.fetch_add(1, Ordering::Relaxed);
            Some(&i.cache)
        }
        _ => None,
    }
}

/// One save at a time: the start-up save runs on its own thread (`save_in_background`) and the
/// renderer's Drop save may arrive while it is still writing.
static SAVE_LOCK: std::sync::Mutex<()> = std::sync::Mutex::new(());
/// Lines of a background save, for the renderer to log (LogSink is not Send).
static BACKGROUND_LINES: std::sync::Mutex<Vec<String>> = std::sync::Mutex::new(Vec::new());
static BACKGROUND: std::sync::Mutex<Option<std::thread::JoinHandle<()>>> = std::sync::Mutex::new(None);

/// PERF-PIPELINE-SAVE-ASYNC (2026-11-28): the start-up save ran on the thread creating the renderer
/// and cost ~1.8 s of every OFP launch before the world load began (`get_data` reads the driver's
/// whole blob back -- 176 MB on the owner's PC -- and it was then written out unchanged). It now
/// runs on a thread of its own; nothing reads the file until the next launch, and the Drop save
/// waits for it (`SAVE_LOCK`). `WGR_PIPELINE_CACHE_SAVE_ASYNC=0` = the old synchronous save.
/// Returns the log line when it saved synchronously.
pub fn save_in_background() -> Option<String> {
    static ASYNC: OnceLock<bool> = OnceLock::new();
    let on = *ASYNC.get_or_init(|| std::env::var("WGR_PIPELINE_CACHE_SAVE_ASYNC").map_or(true, |v| v.trim() != "0"));
    if !on || INSTALLED.get().is_none() {
        return save();
    }
    let spawned = std::thread::Builder::new().name("wgr-pipeline-save".into()).spawn(|| {
        if let Some(line) = save() {
            if let Ok(mut lines) = BACKGROUND_LINES.lock() {
                lines.push(line);
            }
        }
    });
    match spawned {
        Ok(handle) => {
            if let Ok(mut slot) = BACKGROUND.lock() {
                *slot = Some(handle);
            }
            None
        }
        Err(_) => save(),
    }
}

/// PIPE-WARM-SAVE (2026-12-04): save once the loading screen's pipeline wait has finished, so what
/// it compiled survives a launch that never reaches the renderer's Drop (a crash, a kill, the load
/// canary's Stop-Process). Without it every killed launch after a shader change compiled the same
/// ~40 s of object pipelines again. Same thread and lock as the start-up save.
pub fn save_after_warm() {
    if let Some(line) = save_in_background() {
        if let Ok(mut lines) = BACKGROUND_LINES.lock() {
            lines.push(line);
        }
    }
}

/// What background saves have to say (logged by the renderer once per frame).
pub fn take_background_lines() -> Vec<String> {
    BACKGROUND_LINES.lock().map(|mut l| std::mem::take(&mut *l)).unwrap_or_default()
}

/// Wait for a background save still running (renderer teardown, before the device goes).
pub fn join_background() {
    let handle = BACKGROUND.lock().ok().and_then(|mut slot| slot.take());
    if let Some(h) = handle {
        let _ = h.join();
    }
}

/// Write the cache's current data to disk. Returns a log line describing what happened.
pub fn save() -> Option<String> {
    let _one_at_a_time = SAVE_LOCK.lock().unwrap_or_else(|e| e.into_inner());
    let i = INSTALLED.get()?;
    let builds = BUILDS.load(Ordering::Relaxed);
    if SAVED_AT.load(Ordering::Relaxed) == builds {
        return None;
    }
    let blob = LAST_BYTES.load(Ordering::Relaxed) as u64;
    if let Some(free) = available_commit() {
        let need = save_peak_bytes(blob);
        if free < need {
            return Some(format!(
                "wgpu pipeline cache: save skipped, {} MB of commit available and reading back a {} MB blob \
                 needs ~{} MB (the next launch compiles what this one added)",
                free / MB,
                blob / MB,
                need / MB
            ));
        }
    }
    let data = i.cache.get_data()?;
    SAVED_AT.store(builds, Ordering::Relaxed);
    LAST_BYTES.store(data.len(), Ordering::Relaxed);
    if data.is_empty() {
        return None;
    }
    let dir = i.path.parent()?;
    if let Err(e) = std::fs::create_dir_all(dir) {
        return Some(format!("wgpu pipeline cache: cannot create {}: {e}", dir.display()));
    }
    let tmp = i.path.with_extension(format!("tmp{}", std::process::id()));
    let result = std::fs::write(&tmp, &data).and_then(|_| std::fs::rename(&tmp, &i.path));
    Some(match result {
        Ok(()) => format!(
            "wgpu pipeline cache saved: {} KB (was {} KB at start)",
            data.len() / 1024,
            i.loaded_bytes / 1024
        ),
        Err(e) => {
            let _ = std::fs::remove_file(&tmp);
            format!("wgpu pipeline cache: write {} failed: {e}", i.path.display())
        }
    })
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn save_peak_covers_wgpu_doubling() {
        // The driver's copy (N) and wgpu-core's splice reallocation (2N) are alive together.
        assert!(save_peak_bytes(1_141_180_416) >= 3 * 1_141_180_416);
        assert_eq!(save_peak_bytes(0), 256 * MB);
    }

    #[test]
    fn stale_temps_only_match_the_key_and_a_pid() {
        let dir = std::env::temp_dir().join(format!("wgr_pc_test_{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&dir);
        std::fs::create_dir_all(&dir).unwrap();
        let names = ["k.tmp123", "k.tmp", "k.tmpx1", "k.bin", "other.tmp55"];
        for name in names {
            std::fs::write(dir.join(name), b"x").unwrap();
        }
        // Fresh files are kept: a concurrent run may be between its write and its rename.
        assert_eq!(remove_stale_temps(&dir, "k"), (0, 0));
        let old = std::time::SystemTime::now() - std::time::Duration::from_secs(STALE_TEMP_SECONDS + 60);
        for name in names {
            std::fs::File::options().write(true).open(dir.join(name)).unwrap().set_modified(old).unwrap();
        }
        assert_eq!(remove_stale_temps(&dir, "k"), (1, 1));
        assert!(!dir.join("k.tmp123").exists());
        for kept in ["k.tmp", "k.tmpx1", "k.bin", "other.tmp55"] {
            assert!(dir.join(kept).exists(), "{kept}");
        }
        let _ = std::fs::remove_dir_all(&dir);
    }
}
