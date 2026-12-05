// OpDiag: script profiler and particle cost (Claude, 24 Nov 2026; debug-tool ideas 12 and 17 of the ofp-knowledge
// list - Dec "Do them all").
//
// Script::SimulateBody reports every run of every SQS script: how many lines it executed, how many times it sat on a
// "@ condition" / "~ delay" line that was not yet true (each such look is an evaluation every frame), how long it took,
// and whether it stopped at the 100-lines-a-frame cap - a script that hits the cap frame after frame is a busy loop
// (goto back with no ~ or @). Stats are kept per script name (all its instances together) over a window that
// triScriptStats / diag_script_profile {reset:true} restart.
// World::SimulateCloudlets reports the particles' (smoke, dust, script drops) simulation time per frame for
// triDropStats. Always on in the Diag exe (a clock read per script run); nothing in other builds.

#if POSEIDON_DIAG
#include <Poseidon/Dev/Diag/OpDiag.hpp>
#include <Poseidon/Dev/Diag/OpDiagInternal.hpp>
#include <Poseidon/Dev/Harness/HarnessServer.hpp>
#include <Poseidon/Dev/Harness/HarnessProtocol.hpp>
#include <algorithm>
#include <chrono>
#include <map>
#include <string>
#include <vector>

namespace Poseidon::Dev::OpDiag
{
namespace
{
struct Acc
{
    long long runs = 0, lines = 0, capped = 0, waits = 0;
    double us = 0, maxUs = 0;
};
// heap-held: statics with destructors run at exit after the engine is gone (the static-config crash of 15 Nov)
std::map<std::string, Acc>& Stats()
{
    static auto* m = new std::map<std::string, Acc>();
    return *m;
}
double Now()
{
    using namespace std::chrono;
    return duration<double>(steady_clock::now().time_since_epoch()).count();
}
double s_windowStart = -1;
int s_cloudN = 0;
double s_cloudUs = 0, s_cloudUsAvg = 0;
} // namespace

// (integration) the profiler is armed by --diag or by the first ScriptProfile() call (triScriptStats,
// diag_script_profile); until then Script::SimulateBody does not time anything
namespace
{
bool s_armed = false;
}

bool ScriptProfilerOn()
{
    return s_armed || Enabled();
}

void OnScriptRun(const char* name, int lines, int waits, double us, bool capped)
{
    if (!ScriptProfilerOn())
        return;
    if (s_windowStart < 0)
    {
        s_windowStart = Now();
    }
    Acc& a = Stats()[name && *name ? name : "(inline)"];
    a.runs++;
    a.lines += lines;
    a.waits += waits;
    a.capped += capped ? 1 : 0;
    a.us += us;
    a.maxUs = std::max(a.maxUs, us);
}

void OnCloudletsSimulated(int n, double us)
{
    s_cloudN = n;
    s_cloudUs = us;
    s_cloudUsAvg = s_cloudUsAvg <= 0 ? us : s_cloudUsAvg * 0.95 + us * 0.05;
}

void CloudletCost(int& n, double& msLast, double& msAvg)
{
    n = s_cloudN;
    msLast = s_cloudUs / 1000.0;
    msAvg = s_cloudUsAvg / 1000.0;
}

void ScriptProfile(std::vector<ScriptStat>& out, double& windowS, bool reset)
{
    s_armed = true;
    const double now = Now();
    windowS = s_windowStart < 0 ? 0 : std::max(now - s_windowStart, 1e-3);
    out.clear();
    for (const auto& [name, a] : Stats())
    {
        ScriptStat s;
        s.name = name;
        s.runs = a.runs;
        s.linesPerS = a.lines / std::max(windowS, 1e-3);
        s.msPerS = a.us / 1000.0 / std::max(windowS, 1e-3);
        s.maxMs = a.maxUs / 1000.0;
        s.cappedFrac = a.runs > 0 ? double(a.capped) / a.runs : 0;
        s.waitsPerS = a.waits / std::max(windowS, 1e-3);
        // busy: it ran into the cap in most of its runs (a loop with no wait), or spends over 1 ms a second
        s.flag = s.cappedFrac > 0.5 && a.runs >= 5 ? "BUSY" : (s.msPerS > 1.0 ? "SLOW" : "");
        out.push_back(s);
    }
    std::sort(out.begin(), out.end(), [](const ScriptStat& x, const ScriptStat& y) { return x.msPerS > y.msPerS; });
    if (reset)
    {
        Stats().clear();
        s_windowStart = now;
    }
}

void RegisterHarnessScriptProfile(HarnessServer& hs)
{
    hs.RegisterCommand({"diag_script_profile",
                        "OpDiag: every SQS script's cost since the last reset - runs, lines/s, ms/s, worst run ms, "
                        "share of runs stopped at the 100-line cap (BUSY = a loop with no wait), @/~ waits/s",
                        {{"reset", "bool", false}}},
                       [](const std::string&, cJSON* root) -> std::string
                       {
                           std::vector<ScriptStat> st;
                           double window = 0;
                           ScriptProfile(st, window, HarnessProtocol::GetBool(root, "reset", false));
                           std::string s = "{\"ok\":true,\"window_s\":" + std::to_string(window) + ",\"scripts\":[";
                           for (size_t i = 0; i < st.size(); i++)
                           {
                               const ScriptStat& x = st[i];
                               if (i)
                                   s += ",";
                               s += "{\"name\":";
                               AppendJsonString(s, x.name.c_str());
                               s += ",\"runs\":" + std::to_string(x.runs) +
                                    ",\"lines_s\":" + std::to_string(x.linesPerS) +
                                    ",\"ms_s\":" + std::to_string(x.msPerS) + ",\"max_ms\":" + std::to_string(x.maxMs) +
                                    ",\"capped\":" + std::to_string(x.cappedFrac) +
                                    ",\"waits_s\":" + std::to_string(x.waitsPerS) + ",\"flag\":";
                               AppendJsonString(s, x.flag.c_str());
                               s += "}";
                           }
                           return s + "]}\n"; // (the harness reads replies a line at a time: without the
                                              // newline the client waited forever - 24 Nov first run)
                       });
}

} // namespace Poseidon::Dev::OpDiag
#endif // POSEIDON_DIAG
