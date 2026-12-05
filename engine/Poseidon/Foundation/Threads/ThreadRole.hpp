#pragma once

// Thread roles and thread-ownership checks.
//
// Ported from the VBS1 Remastered fork (GPL-3.0, commit c600e3d, "thread roles with
// PO_ASSERT_MAIN / RENDER / NOT_WORKER"), adapted to sit on top of ThreadAffinity.hpp:
// the main thread is the one `CaptureMainThread()` recorded, not a second copy of it.
// The shape is the usual one (Chromium's THREAD_CHECKER / DCHECK_CALLED_ON_VALID_THREAD,
// Unreal's check(IsInGameThread())): a debug-build check at the entry of an object that
// belongs to one thread, compiled to a byte load when switched off.
//
// WHAT IT CHECKS
//   POSEIDON_ASSERT_MAIN()        world, scripts, file cache, sound scene: the main thread
//   POSEIDON_ASSERT_NOT_WORKER()  anything but a TaskPool worker (RNG, other shared state)
//   POSEIDON_ASSERT_ROLE(cond, what)  any other rule (the wgpu renderer handle uses this)
//
// WHAT A HIT DOES. Logs once per site (rule, function, file:line, thread id, thread name,
// role, and the raw return addresses as module+offset), counts every hit, and prints a
// summary at exit. It does NOT stop the game unless POSEIDON_THREAD_ASSERTS_BREAK=1: the
// owner plays the dev build, and the ThreadAffinity.hpp argument holds here too -- a crash
// in a build someone is playing is worse than a line in the log.
//
// SWITCH. POSEIDON_THREAD_ASSERTS=0 off, 1 on. Default: on in non-release builds, off in a
// release-tagged one. Off costs one byte load per check site.
//
// BEFORE CAPTURE. A binary that never ran CaptureMainThread (unit tests, tools) has no
// main thread on record; every thread then passes the main-thread check, like the fork.

#include <atomic>
#include <cstdint>

namespace Poseidon::Threads
{
enum class ThreadRole : uint8_t
{
    Unknown = 0, // not registered (std::thread, std::async, harness, ...)
    Main,        // the simulation / producer thread
    Worker,      // TaskPool (enkiTS) worker
    Render,      // the wgpu render worker (WGR_RENDER_THREAD)
    Audio,       // audio stream pump
    Net,         // network threads
};

// 0 = off, 1 = on. Set by InitThreadChecks(); before that the compiled default.
extern uint8_t g_threadChecks;

// Constant-initialised (Unknown); set by SetThreadRole on the thread itself.
extern thread_local ThreadRole t_threadRole;

// True on the captured main thread, and on every thread while nothing is captured.
bool IsMainThreadOrUncaptured();
inline bool IsWorkerThread()
{
    return t_threadRole == ThreadRole::Worker;
}
inline bool IsRenderThread()
{
    return t_threadRole == ThreadRole::Render;
}
ThreadRole CurrentRole();
const char* RoleName(ThreadRole role);

// Mark the calling thread. `name` (optional) also names it for debuggers.
void SetThreadRole(ThreadRole role, const char* name = nullptr);

// Reads POSEIDON_THREAD_ASSERTS / POSEIDON_THREAD_ASSERTS_BREAK. `releaseBuild` picks the default.
void InitThreadChecks(bool releaseBuild);

// One per check site; constant-initialised (no thread-safe-static guard on the hot path).
struct ThreadCheckSite
{
    const char* file;
    int line;
    const char* what;
    std::atomic<uint32_t> hits;
};

// Cold path: count, log the first hit of the site, maybe stop.
[[gnu::noinline, gnu::cold]] void ReportThreadViolation(ThreadCheckSite& site, const char* func);

uint32_t ThreadViolationCount();
uint32_t ThreadViolationSites();
void LogThreadCheckSummary();
} // namespace Poseidon::Threads

#define POSEIDON_ASSERT_ROLE(cond, whatText)                                                                           \
    do                                                                                                                 \
    {                                                                                                                  \
        if (::Poseidon::Threads::g_threadChecks && !(cond))                                                            \
        {                                                                                                              \
            static ::Poseidon::Threads::ThreadCheckSite poseidonThreadSite_{__FILE__, __LINE__, whatText, {0}};        \
            ::Poseidon::Threads::ReportThreadViolation(poseidonThreadSite_, __func__);                                 \
        }                                                                                                              \
    } while (0)

// World / scripts / file cache / sound scene: the main thread only.
#define POSEIDON_ASSERT_MAIN() POSEIDON_ASSERT_ROLE(::Poseidon::Threads::IsMainThreadOrUncaptured(), "main thread")
// Anything but a TaskPool worker.
#define POSEIDON_ASSERT_NOT_WORKER()                                                                                   \
    POSEIDON_ASSERT_ROLE(!::Poseidon::Threads::IsWorkerThread(), "not a TaskPool worker")
