//! KALTSTART-001: build independent pipelines on scoped threads.
//!
//! With an empty or rejected pipeline cache the driver compiles every pipeline at start-up. On an
//! Intel Iris Xe one terrain variant takes 8-16 s, and a module that builds a dozen variants one
//! after another keeps the player waiting minutes (docs/verification/wgpu-intel-igpu-20261105.md).
//! `wgpu::Device` is `Sync` and the Vulkan pipeline cache is internally synchronised, so variants
//! that do not depend on each other can compile at the same time. The pipelines are the same
//! either way; only the wall-clock time changes.
//!
//! Switches: `WGR_<AREA>_PARALLEL_PSO=0` builds that area one after another in the old order;
//! `WGR_PARALLEL_PSO=0` does it for every area that has no switch of its own set. Default:
//! parallel. Areas: `TERRAIN`, `GRASS`, `WATER` (inside Tidewater), `RAIN_WATER`, and `INIT`
//! (far tier, river, tonemap and rain water each on their own thread in Renderer::new, beside
//! terrain and grass, like water and sky already were).
//!
//! Errors from a pipeline built on another thread go to the device's uncaptured-error handler,
//! which Renderer::new installs; wgpu 30's error scopes are per thread, so none may be open around
//! a parallel build that expects to catch them.

/// Whether `area` builds its pipelines in parallel (see the module docs for the switches).
pub(crate) fn enabled(area: &str) -> bool {
    let flag = |name: &str| std::env::var(name).ok().map(|v| v.trim() != "0");
    flag(&format!("WGR_{area}_PARALLEL_PSO"))
        .or_else(|| flag("WGR_PARALLEL_PSO"))
        .unwrap_or(true)
}

/// A pipeline that is either already built (serial) or still compiling on a scoped thread.
pub(crate) enum Pending<'s, T> {
    Done(T),
    Spawned(std::thread::ScopedJoinHandle<'s, T>),
}

impl<T> Pending<'_, T> {
    pub(crate) fn get(self) -> T {
        match self {
            Self::Done(p) => p,
            Self::Spawned(h) => h.join().unwrap_or_else(|panic| std::panic::resume_unwind(panic)),
        }
    }
}

/// Start `build` on its own named thread when `parallel`; `None` means the caller builds it
/// inline later with [`join_or`]. For modules that need only the device and a layout and are
/// joined further down a long constructor (Renderer::new), where a scope cannot reach.
pub(crate) fn spawn_detached<T: Send + 'static>(
    parallel: bool,
    name: &str,
    build: impl FnOnce() -> T + Send + 'static,
) -> Option<std::thread::JoinHandle<T>> {
    if !parallel {
        return None;
    }
    std::thread::Builder::new().name(name.into()).spawn(build).ok()
}

/// The result of a [`spawn_detached`] thread, or `inline()` when none was started (or it could
/// not be). A panic on the thread is re-raised here.
pub(crate) fn join_or<T>(handle: Option<std::thread::JoinHandle<T>>, inline: impl FnOnce() -> T) -> T {
    match handle {
        Some(h) => h.join().unwrap_or_else(|panic| std::panic::resume_unwind(panic)),
        None => inline(),
    }
}

/// A pipeline (or a set of them) the first frames do not need: built in the background once
/// [`Deferred::start`] is called, or on the spot by the first [`Deferred::get`] that asks before
/// then. `get` waits for a background build still in progress, so a frame that needs it early
/// costs what the build at start-up would have cost, and no more.
pub(crate) struct Deferred<T> {
    value: std::sync::OnceLock<T>,
    job: std::sync::Mutex<DeferredJob<T>>,
}

enum DeferredJob<T> {
    Waiting(Box<dyn FnOnce() -> T + Send>),
    Running(std::thread::JoinHandle<T>),
    Taken,
}

impl<T: Send + 'static> Deferred<T> {
    /// Already built (the deferral is switched off, or this configuration needs it at once).
    pub(crate) fn ready(value: T) -> Self {
        Self { value: value.into(), job: std::sync::Mutex::new(DeferredJob::Taken) }
    }

    /// Built later by `build`.
    pub(crate) fn later(build: impl FnOnce() -> T + Send + 'static) -> Self {
        Self { value: std::sync::OnceLock::new(), job: std::sync::Mutex::new(DeferredJob::Waiting(Box::new(build))) }
    }

    /// Start the build on its own thread, if it is still waiting. If no thread can be started,
    /// the first `get` builds it.
    pub(crate) fn start(&self, name: &str) {
        let mut job = self.job.lock().unwrap_or_else(|e| e.into_inner());
        if let DeferredJob::Waiting(_) = &*job {
            let DeferredJob::Waiting(build) = std::mem::replace(&mut *job, DeferredJob::Taken) else {
                unreachable!()
            };
            // The closure goes into an Arc'd slot so a failed spawn leaves it here to run inline.
            let slot = std::sync::Arc::new(std::sync::Mutex::new(Some(build)));
            let thread_slot = slot.clone();
            let spawned = std::thread::Builder::new().name(name.into()).spawn(move || {
                let build = thread_slot.lock().unwrap_or_else(|e| e.into_inner()).take().expect("deferred build");
                build()
            });
            *job = match spawned {
                Ok(handle) => DeferredJob::Running(handle),
                Err(_) => DeferredJob::Waiting(slot.lock().unwrap_or_else(|e| e.into_inner()).take().expect("deferred build")),
            };
        }
    }

    /// Whether it is built and `get` would not wait.
    #[allow(dead_code)]
    pub(crate) fn is_ready(&self) -> bool {
        self.value.get().is_some()
    }

    /// The value, waiting for (or doing) the build if it is not done yet.
    pub(crate) fn get(&self) -> &T {
        self.value.get_or_init(|| {
            let job = std::mem::replace(&mut *self.job.lock().unwrap_or_else(|e| e.into_inner()), DeferredJob::Taken);
            match job {
                DeferredJob::Waiting(build) => build(),
                DeferredJob::Running(handle) => {
                    handle.join().unwrap_or_else(|panic| std::panic::resume_unwind(panic))
                }
                DeferredJob::Taken => unreachable!("a deferred build is taken only by the call that fills it"),
            }
        })
    }
}

/// `pso_build!(scope, parallel, builder, args...)`: call `builder(args...)` right here (serial,
/// in the order written) or on a new thread of `scope` (parallel), returning a [`Pending`].
/// `builder` must be a reference to a `Sync` closure and every argument `Copy` (references,
/// formats, flags), because the parallel arm moves them into the thread.
macro_rules! pso_build {
    ($scope:expr, $parallel:expr, $builder:expr $(, $arg:expr)* $(,)?) => {{
        let builder = $builder;
        if $parallel {
            $crate::pso_parallel::Pending::Spawned($scope.spawn(move || builder($($arg),*)))
        } else {
            $crate::pso_parallel::Pending::Done(builder($($arg),*))
        }
    }};
}
pub(crate) use pso_build;

#[cfg(test)]
mod tests {
    use super::Deferred;
    use std::sync::atomic::{AtomicUsize, Ordering};
    use std::sync::Arc;

    #[test]
    fn deferred_builds_once_inline_or_in_the_background() {
        assert_eq!(*Deferred::ready(7).get(), 7);

        // Never started: the first get builds it on the spot, later gets reuse it.
        let runs = Arc::new(AtomicUsize::new(0));
        let r = runs.clone();
        let inline = Deferred::later(move || r.fetch_add(1, Ordering::SeqCst) + 10);
        assert!(!inline.is_ready());
        assert_eq!(*inline.get(), 10);
        assert_eq!(*inline.get(), 10);
        assert_eq!(runs.load(Ordering::SeqCst), 1);

        // Started: built on its own thread; get waits for it; a second start changes nothing.
        let r = runs.clone();
        let background = Deferred::later(move || {
            std::thread::sleep(std::time::Duration::from_millis(20));
            r.fetch_add(1, Ordering::SeqCst) + 20
        });
        background.start("deferred-test");
        background.start("deferred-test");
        assert_eq!(*background.get(), 21);
        assert!(background.is_ready());
        background.start("deferred-test");
        assert_eq!(runs.load(Ordering::SeqCst), 2);
    }

    #[test]
    fn deferred_get_from_many_threads_builds_once() {
        let runs = Arc::new(AtomicUsize::new(0));
        let r = runs.clone();
        let d = Deferred::later(move || {
            std::thread::sleep(std::time::Duration::from_millis(20));
            r.fetch_add(1, Ordering::SeqCst)
        });
        d.start("deferred-test");
        std::thread::scope(|s| {
            for _ in 0..4 {
                s.spawn(|| assert_eq!(*d.get(), 0));
            }
        });
        assert_eq!(runs.load(Ordering::SeqCst), 1);
    }
}
