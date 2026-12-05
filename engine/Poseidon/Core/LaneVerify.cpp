// The `_VERIFY` convention for parallel lanes -- see LaneVerify.hpp.
#include <Poseidon/Core/LaneVerify.hpp>

#include <Poseidon/Foundation/Framework/Log.hpp>

#include <cctype>
#include <cstdlib>
#include <string>

namespace Poseidon::Lanes
{
LaneMode ParseLaneMode(const char* value, LaneMode fallback)
{
    if (!value || !*value)
        return fallback;
    std::string v;
    for (const char* c = value; *c; ++c)
        v.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(*c))));
    if (v == "0" || v == "off")
        return LaneMode::Off;
    if (v == "1" || v == "on")
        return LaneMode::On;
    if (v == "2" || v == "verify")
        return LaneMode::Verify;
    return fallback;
}

LaneMode ReadLaneMode(const char* envName, LaneMode fallback)
{
    const char* raw = envName ? std::getenv(envName) : nullptr;
    const LaneMode mode = ParseLaneMode(raw, fallback);
    static const char* const kNames[] = {"off (serial)", "on (parallel)", "verify (parallel + serial compare)"};
    LOG_INFO(Core, "Lane {}: {}{}", envName ? envName : "?", kNames[static_cast<int>(mode)],
             raw && *raw ? "" : " (default)");
    return mode;
}

void LaneVerifyStats::Record(uint64_t items, uint64_t mismatches)
{
    const uint64_t run = _runs.fetch_add(1, std::memory_order_relaxed) + 1;
    _items.fetch_add(items, std::memory_order_relaxed);
    const uint64_t totalBad = _mismatches.fetch_add(mismatches, std::memory_order_relaxed) + mismatches;
    if (mismatches != 0)
    {
        const uint64_t badRuns = _badRuns.fetch_add(1, std::memory_order_relaxed) + 1;
        if (badRuns <= 5)
            LOG_WARN(Core, "Lane {} VERIFY MISMATCH: {} of {} items differ (run {}); the serial result is kept",
                     _lane, mismatches, items, run);
    }
    if (run % 600 == 0)
        LOG_INFO(Core, "Lane {} verify: {} runs, {} items, {} mismatches", _lane, run, Items(), totalBad);
}
} // namespace Poseidon::Lanes
