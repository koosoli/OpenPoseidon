// Thread roles and thread-ownership checks -- see ThreadRole.hpp.
// Ported from the VBS1 Remastered fork (GPL-3.0, commit c600e3d).
#include <Poseidon/Foundation/Threads/ThreadRole.hpp>

#include <Poseidon/Core/BuildInfo.hpp>
#include <Poseidon/Foundation/Framework/Log.hpp>
#include <Poseidon/Foundation/Threads/ThreadAffinity.hpp>

#include <cstdlib>
#include <cstring>
#include <mutex>
#include <thread>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <csignal>
#include <execinfo.h>
#endif

namespace Poseidon::Threads
{
// The compiled default: on in non-release builds. InitThreadChecks applies the switch.
uint8_t g_threadChecks = BuildInfo::ReleaseBuild ? 0 : 1;
thread_local ThreadRole t_threadRole = ThreadRole::Unknown;

namespace
{
std::atomic<uint32_t> g_violations{0};
std::atomic<uint32_t> g_sites{0};
bool g_break = false;

std::mutex& ReportMutex()
{
    [[clang::no_destroy]] static std::mutex m;
    return m;
}

void ThreadName(char* out, size_t n)
{
    out[0] = 0;
#ifdef _WIN32
    using GetDescFn = HRESULT(WINAPI*)(HANDLE, PWSTR*);
    static const GetDescFn fn = reinterpret_cast<GetDescFn>(
        reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "GetThreadDescription")));
    if (!fn)
        return;
    PWSTR w = nullptr;
    if (SUCCEEDED(fn(GetCurrentThread(), &w)) && w)
    {
        WideCharToMultiByte(CP_UTF8, 0, w, -1, out, static_cast<int>(n), nullptr, nullptr);
        LocalFree(w);
    }
#else
    (void)n;
#endif
}

// Raw frames as module+offset: symbolise offline against the PDB. Deliberately no dbghelp
// SymInitialize here -- the crash handler owns the process's symbol state.
void LogStack()
{
#ifdef _WIN32
    void* frames[24];
    const USHORT n = CaptureStackBackTrace(2, 24, frames, nullptr);
    for (USHORT i = 0; i < n; i++)
    {
        HMODULE mod = nullptr;
        char path[MAX_PATH] = "?";
        if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                               static_cast<LPCSTR>(frames[i]), &mod) &&
            mod)
            GetModuleFileNameA(mod, path, MAX_PATH);
        const char* base = std::strrchr(path, '\\');
        const unsigned long long off =
            reinterpret_cast<unsigned long long>(frames[i]) - reinterpret_cast<unsigned long long>(mod);
        LOG_WARN(Core, "THREAD CHECK   #{:02} {}+0x{:x}", i, base ? base + 1 : path, off);
    }
#else
    void* frames[24];
    const int n = backtrace(frames, 24);
    char** names = backtrace_symbols(frames, n);
    for (int i = 2; i < n; i++)
        LOG_WARN(Core, "THREAD CHECK   #{:02} {}", i - 2, names ? names[i] : "?");
    std::free(names);
#endif
}

int EnvInt(const char* name, int fallback)
{
    const char* e = std::getenv(name);
    return (e && *e) ? std::atoi(e) : fallback;
}
} // namespace

bool IsMainThreadOrUncaptured()
{
    return !Foundation::MainThreadCaptured() || Foundation::IsMainThread();
}

ThreadRole CurrentRole()
{
    if (Foundation::MainThreadCaptured() && Foundation::IsMainThread())
        return ThreadRole::Main;
    return t_threadRole;
}

const char* RoleName(ThreadRole role)
{
    switch (role)
    {
    case ThreadRole::Main:
        return "main";
    case ThreadRole::Worker:
        return "task-pool worker";
    case ThreadRole::Render:
        return "render worker";
    case ThreadRole::Audio:
        return "audio";
    case ThreadRole::Net:
        return "net";
    default:
        return "unknown";
    }
}

void SetThreadRole(ThreadRole role, const char* name)
{
    t_threadRole = role;
    if (name && *name)
        Foundation::SetCurrentThreadName(name);
}

void InitThreadChecks(bool releaseBuild)
{
    const int v = EnvInt("POSEIDON_THREAD_ASSERTS", releaseBuild ? 0 : 1);
    g_threadChecks = v > 0 ? 1 : 0;
    g_break = EnvInt("POSEIDON_THREAD_ASSERTS_BREAK", 0) != 0;
    LOG_INFO(Core, "Thread checks: {} (POSEIDON_THREAD_ASSERTS={}), stop on a hit: {}",
             g_threadChecks ? "on" : "off", v, g_break ? "yes" : "no (log)");
}

void ReportThreadViolation(ThreadCheckSite& site, const char* func)
{
    g_violations.fetch_add(1, std::memory_order_relaxed);
    if (site.hits.fetch_add(1, std::memory_order_relaxed) != 0)
        return; // the first hit of a site is logged, the rest counted
    g_sites.fetch_add(1, std::memory_order_relaxed);
    {
        std::lock_guard<std::mutex> lock(ReportMutex());
        char name[96];
        ThreadName(name, sizeof(name));
        const char* file = site.file ? site.file : "?";
        const char* cut = std::strstr(file, "engine");
        LOG_WARN(Core, "THREAD CHECK: '{}' violated in {} ({}:{}) on thread '{}' role {}", site.what,
                 func ? func : "?", cut ? cut : file, site.line, name, RoleName(CurrentRole()));
        LogStack();
    }
    if (g_break)
    {
        LOG_ERROR(Core, "THREAD CHECK: stopping (POSEIDON_THREAD_ASSERTS_BREAK=1)");
        spdlog::apply_all([](const std::shared_ptr<spdlog::logger>& l) { l->flush(); });
#ifdef _WIN32
        __debugbreak();
#else
        std::raise(SIGTRAP);
#endif
    }
}

uint32_t ThreadViolationCount()
{
    return g_violations.load(std::memory_order_relaxed);
}

uint32_t ThreadViolationSites()
{
    return g_sites.load(std::memory_order_relaxed);
}

void LogThreadCheckSummary()
{
    if (g_threadChecks == 0)
        return;
    LOG_INFO(Core, "Thread checks summary: {} violation(s) at {} site(s)", ThreadViolationCount(),
             ThreadViolationSites());
}
} // namespace Poseidon::Threads
