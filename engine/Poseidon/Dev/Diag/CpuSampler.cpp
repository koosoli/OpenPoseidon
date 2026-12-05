// CPU sampler (Open Malprave, 16 Nov 2026) - see CpuSampler.hpp.
#include <Poseidon/Dev/Diag/CpuSampler.hpp>

#if defined(_WIN32) && defined(_M_X64)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <dbghelp.h>
#include <timeapi.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>
#include <unordered_map>
#include <map>
#include <unordered_set>
#include <vector>

#pragma comment(lib, "winmm.lib")

namespace Poseidon
{
namespace Dev
{
namespace CpuSampler
{
namespace
{
constexpr int MaxDepth = 64;
std::atomic<bool> GRunning{false};

struct Sample
{
    int depth;
    DWORD64 pc[MaxDepth];
};

// the stack of a stopped thread from its context - no allocation (it may hold the heap's lock). `n` counts as it goes:
// a walk stopped by a fault (SafeWalk) keeps what it had
void Walk(CONTEXT ctx, DWORD64* out, int* n)
{
    while (*n < MaxDepth && ctx.Rip)
    {
        out[(*n)++] = ctx.Rip;
        DWORD64 imageBase = 0;
        PRUNTIME_FUNCTION fe = RtlLookupFunctionEntry(ctx.Rip, &imageBase, nullptr);
        if (!fe)
        {
            // a leaf: the return address is on top of the stack
            if (!ctx.Rsp)
                break;
            ctx.Rip = *reinterpret_cast<DWORD64*>(ctx.Rsp);
            ctx.Rsp += 8;
        }
        else
        {
            PVOID handlerData = nullptr;
            DWORD64 establisher = 0;
            RtlVirtualUnwind(UNW_FLAG_NHANDLER, imageBase, ctx.Rip, fe, &ctx, &handlerData, &establisher, nullptr);
        }
    }
}

// (a thread stopped in a prologue or in a driver's code can give an unwind that reads where nothing is - the game
// went down with it: the fault caught, the frames so far kept)
int SafeWalk(const CONTEXT* ctx, DWORD64* out)
{
    int n = 0;
    __try
    {
        Walk(*ctx, out, &n);
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
    }
    return n;
}

void Report(const std::vector<Sample>& samples, const std::string& path, double seconds)
{
    HANDLE proc = GetCurrentProcess();
    SymSetOptions(SymGetOptions() | SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS);
    SymInitialize(proc, nullptr, TRUE); // (once more is harmless: the crash handler's may have come first)
    // each address to the start of its function, and the function's name
    std::unordered_map<DWORD64, DWORD64> funcOf;
    std::unordered_map<DWORD64, std::string> nameOf;
    alignas(SYMBOL_INFO) char buf[sizeof(SYMBOL_INFO) + 512];
    auto func = [&](DWORD64 pc) {
        auto it = funcOf.find(pc);
        if (it != funcOf.end())
            return it->second;
        SYMBOL_INFO* sym = reinterpret_cast<SYMBOL_INFO*>(buf);
        std::memset(buf, 0, sizeof(buf));
        sym->SizeOfStruct = sizeof(SYMBOL_INFO);
        sym->MaxNameLen = 500;
        DWORD64 disp = 0;
        DWORD64 start = pc;
        std::string name;
        if (SymFromAddr(proc, pc, &disp, sym))
        {
            start = sym->Address;
            name = sym->Name;
        }
        else
        {
            char hex[32];
            std::snprintf(hex, sizeof(hex), "?%llx", static_cast<unsigned long long>(pc));
            name = hex;
        }
        funcOf[pc] = start;
        nameOf.emplace(start, name);
        return start;
    };
    std::unordered_map<DWORD64, int> self, total;
    std::unordered_map<DWORD64, std::unordered_map<DWORD64, int>> callers; // (of the hottest: who called them)
    // (and the whole way down to them: up to 6 callers, a function calling itself counted once)
    std::unordered_map<DWORD64, std::map<std::vector<DWORD64>, int>> chains;
    for (const Sample& s : samples)
    {
        if (s.depth <= 0)
            continue;
        self[func(s.pc[0])]++;
        {
            std::vector<DWORD64> chain;
            for (int i = 1; i < s.depth && chain.size() < 6; i++)
            {
                const DWORD64 c = func(s.pc[i]);
                if (chain.empty() ? c != func(s.pc[0]) : c != chain.back())
                    chain.push_back(c);
            }
            chains[func(s.pc[0])][chain]++;
        }
        std::unordered_set<DWORD64> seen;
        for (int i = 0; i < s.depth; i++)
        {
            const DWORD64 f = func(s.pc[i]);
            if (seen.insert(f).second)
                total[f]++;
            if (i == 0 && s.depth > 1)
                callers[f][func(s.pc[1])]++; // (who called the leaf: the self time's callers)
        }
    }
    auto sorted = [](const std::unordered_map<DWORD64, int>& m) {
        std::vector<std::pair<DWORD64, int>> v(m.begin(), m.end());
        std::sort(v.begin(), v.end(), [](auto& a, auto& b) { return a.second > b.second; });
        return v;
    };
    FILE* f = std::fopen(path.c_str(), "w");
    if (!f)
        return;
    const double n = samples.empty() ? 1.0 : static_cast<double>(samples.size());
    std::fprintf(f, "CPU samples of the main thread: %zu over %.1f s (about %.0f a second)\n\n", samples.size(), seconds,
                 samples.size() / std::max(seconds, 0.001));
    std::fprintf(f, "== self (the time in the function itself)\n");
    int k = 0;
    for (auto& [fn, c] : sorted(self))
    {
        if (k++ >= 70)
            break;
        std::fprintf(f, "%6.2f%%  %s\n", 100.0 * c / n, nameOf[fn].c_str());
    }
    std::fprintf(f, "\n== total (the function and what it called)\n");
    k = 0;
    for (auto& [fn, c] : sorted(total))
    {
        if (k++ >= 120)
            break;
        std::fprintf(f, "%6.2f%%  %s\n", 100.0 * c / n, nameOf[fn].c_str());
    }
    std::fprintf(f, "\n== the 25 hottest by self, and who called them\n");
    k = 0;
    for (auto& [fn, c] : sorted(self))
    {
        if (k++ >= 25)
            break;
        std::fprintf(f, "%6.2f%%  %s\n", 100.0 * c / n, nameOf[fn].c_str());
        int j = 0;
        for (auto& [caller, cc] : sorted(callers[fn]))
        {
            if (j++ >= 4)
                break;
            std::fprintf(f, "            %5.1f%% from %s\n", 100.0 * cc / c, nameOf[caller].c_str());
        }
    }
    // the whole way to the 12 hottest: which callers further up the time comes through
    std::fprintf(f, "\n== the 12 hottest by self, the ways to them (up to 6 callers, nearest first)\n");
    k = 0;
    for (auto& [fn, c] : sorted(self))
    {
        if (k++ >= 12)
            break;
        std::fprintf(f, "%6.2f%%  %s\n", 100.0 * c / n, nameOf[fn].c_str());
        std::vector<std::pair<const std::vector<DWORD64>*, int>> ways;
        for (auto& [chain, cc] : chains[fn])
            ways.push_back({&chain, cc});
        std::sort(ways.begin(), ways.end(), [](auto& a, auto& b) { return a.second > b.second; });
        for (size_t j = 0; j < ways.size() && j < 5; j++)
        {
            std::string line;
            for (DWORD64 c2 : *ways[j].first)
                line += (line.empty() ? "" : " < ") + nameOf[c2];
            std::fprintf(f, "            %5.1f%%  < %s\n", 100.0 * ways[j].second / c, line.c_str());
        }
    }
    std::fclose(f);
}
} // namespace

bool Start(double seconds, const char* outPath)
{
    if (GRunning.exchange(true))
        return false;
    HANDLE target = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, GetCurrentThreadId());
    if (!target)
    {
        GRunning = false;
        return false;
    }
    const std::string path = outPath ? outPath : "cpu-sample.txt";
    std::thread([target, seconds, path]() {
        timeBeginPeriod(1);
        std::vector<Sample> samples;
        samples.reserve(static_cast<size_t>(seconds * 1200) + 16);
        const auto until = std::chrono::steady_clock::now() + std::chrono::duration<double>(seconds);
        Sample s;
        while (std::chrono::steady_clock::now() < until && samples.size() < samples.capacity())
        {
            if (SuspendThread(target) != static_cast<DWORD>(-1))
            {
                CONTEXT ctx = {};
                ctx.ContextFlags = CONTEXT_FULL;
                s.depth = GetThreadContext(target, &ctx) ? SafeWalk(&ctx, s.pc) : 0;
                ResumeThread(target);
                samples.push_back(s); // (after it runs again: no allocation here anyway - reserved)
            }
            Sleep(1);
        }
        timeEndPeriod(1);
        CloseHandle(target);
        Report(samples, path, seconds);
        GRunning = false;
    }).detach();
    return true;
}

bool Running()
{
    return GRunning;
}
} // namespace CpuSampler
} // namespace Dev
} // namespace Poseidon

#else
namespace Poseidon
{
namespace Dev
{
namespace CpuSampler
{
bool Start(double, const char*)
{
    return false;
}
bool Running()
{
    return false;
}
} // namespace CpuSampler
} // namespace Dev
} // namespace Poseidon
#endif
