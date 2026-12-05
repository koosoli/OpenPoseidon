#pragma once

// The `_VERIFY` convention for parallel lanes.
//
// Ported as a convention from the VBS1 Remastered fork (GPL-3.0; c600e3d, 64ee384, 19f46bd,
// 9d98d93), where every work lane moved onto the job pool has a verify mode that recomputes
// the frame's result serially, in the same frame, and counts the items that differ. The fork
// reports 0 mismatches over 363k AI checks, 270k shadow comparisons, 2.2M smoke items and 63M
// ray answers. Ours had the idea in one place (POSEIDON_OBJCOLL_CELL_CULL=verify); the render
// overlap oracle hashes frames, not state, which is how REN-THR-012 got through.
//
// THE RULE FOR A NEW LANE. One switch, read with ReadLaneMode:
//   <LANE>=0       the old serial code, unchanged -- the rollback
//   <LANE>=1       the parallel path (the default only once it is shown bit-exact)
//   <LANE>=verify  the parallel path, then the serial path on a snapshot of the same input;
//                  compare item by item, keep the SERIAL result, Record() the counts
// A lane is not finished until a verify run over a real scene reports 0 mismatches, and that
// count goes in the commit message beside the timing.
//
//   static const LaneMode mode = ReadLaneMode("POSEIDON_FOO_LANE", LaneMode::Off);
//   static LaneVerifyStats stats("foo");
//   if (mode == LaneMode::Verify) { ...both...; stats.Record(items, mismatches); }

#include <atomic>
#include <cstdint>

namespace Poseidon::Lanes
{
enum class LaneMode : uint8_t
{
    Off = 0,
    On = 1,
    Verify = 2,
};

// "0"/"off" -> Off, "1"/"on" -> On, "verify"/"2" -> Verify; null, empty or anything else ->
// `fallback`. Pure, so it is unit-tested directly.
LaneMode ParseLaneMode(const char* value, LaneMode fallback);

// ParseLaneMode(getenv(envName)), logged once with the lane's name.
LaneMode ReadLaneMode(const char* envName, LaneMode fallback);

// Counts of one lane's verify runs. Thread-safe; the first five mismatching runs are logged
// as warnings, and a summary every 600 runs.
class LaneVerifyStats
{
  public:
    explicit LaneVerifyStats(const char* lane) : _lane(lane) {}

    // One verified run: `items` compared, `mismatches` of them differed.
    void Record(uint64_t items, uint64_t mismatches);

    uint64_t Runs() const { return _runs.load(std::memory_order_relaxed); }
    uint64_t Items() const { return _items.load(std::memory_order_relaxed); }
    uint64_t Mismatches() const { return _mismatches.load(std::memory_order_relaxed); }
    uint64_t MismatchRuns() const { return _badRuns.load(std::memory_order_relaxed); }

  private:
    const char* _lane;
    std::atomic<uint64_t> _runs{0};
    std::atomic<uint64_t> _items{0};
    std::atomic<uint64_t> _mismatches{0};
    std::atomic<uint64_t> _badRuns{0};
};
} // namespace Poseidon::Lanes
