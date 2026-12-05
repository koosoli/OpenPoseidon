// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// WP-TILE-STAGES: where the Earth's pyramid tiles spend their time. After SmartImposter's tiles.rs (STAGE_NS, lap;
// github.com/SamG-Coder/SmartImposter, MIT): one thread-time counter per stage, summed over every tile, printed
// with the load log and shown in the dev panel's Earth tab.
//
// A stage is timed with a Scope. Scopes nest (a tile's bake calls the fetch, which calls the decode): each scope
// adds its OWN time to its stage and hands its total to the scope around it, so the stages add up to the thread's
// time and nothing is counted twice. Stages run on the pyramid's worker except Upload (the main thread) and CoverNet
// (WorldCover's own download thread); Line() marks those two.
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <string>

namespace Poseidon::EarthTileStages
{
enum Stage : int
{
    Fetch,      // the network and the disk cache: elevation tiles, GLO-30 blocks (the worker waiting for them)
    Decode,     // PNG / block bytes to heights, the DEM sampled per texel
    Depth,      // the sea's depth under the open sea's 0 m fill (zoom 11 on)
    Shore,      // WorldCover read per texel near sea level (the shore rule)
    Islands,    // the OFP islands' heights
    Encode,     // heights into the atlas's Terrarium texels
    Facts,      // the tile's ground facts for the water gates
    Coast,      // the shoreline distance field
    CoverBlocks,// WorldCover blocks off disk: read and inflated (inside the cover reads)
    CoverRead,  // the cover grid walked, sample by sample (blocks excluded)
    CoverGate,  // the water gates over the cover grid
    CoverCount, // the grid counted into the cover tile's fractions
    Upload,     // main thread: the tile into the atlas
    CoverNet,   // background thread: WorldCover's files and blocks off the network (nobody waits on it; tiles read it later)
    Count
};

inline constexpr const char* Name(int stage)
{
    constexpr const char* names[Count] = {"fetch",       "decode",     "depth",      "shore",       "islands",
                                          "encode",      "facts",      "coast",      "coverBlocks", "coverRead",
                                          "coverGate",   "coverCount", "upload",     "coverNet"};
    return stage >= 0 && stage < Count ? names[stage] : "?";
}

struct Snapshot
{
    std::array<uint64_t, Count> ns{};
    std::array<uint64_t, Count> calls{};
    uint64_t baked = 0;       // tiles whose heights were made
    uint64_t covered = 0;     // cover tiles read (retries of a waiting tile count again)
    uint64_t uploaded = 0;    // tiles put into the atlas
    uint64_t totalNs() const
    {
        uint64_t sum = 0;
        for (const uint64_t v : ns)
            sum += v;
        return sum;
    }
    double Ms(int stage) const { return double(ns[size_t(stage)]) / 1.0e6; }
    // The tiles a stage's calls are per: heights for the bake's stages, cover reads for the cover's, uploads for Upload.
    uint64_t Tiles(int stage) const
    {
        if ((stage >= CoverBlocks && stage <= CoverCount) || stage == CoverNet)
            return covered;
        return stage == Upload ? uploaded : baked;
    }
    double MsPerTile(int stage) const
    {
        const uint64_t tiles = Tiles(stage);
        return tiles ? Ms(stage) / double(tiles) : 0.0;
    }
    Snapshot operator-(const Snapshot& before) const
    {
        Snapshot d;
        for (int s = 0; s < Count; ++s)
        {
            d.ns[size_t(s)] = ns[size_t(s)] - before.ns[size_t(s)];
            d.calls[size_t(s)] = calls[size_t(s)] - before.calls[size_t(s)];
        }
        d.baked = baked - before.baked;
        d.covered = covered - before.covered;
        d.uploaded = uploaded - before.uploaded;
        return d;
    }
    // The stage that took the most, or -1 when nothing was timed.
    int Top() const
    {
        int top = -1;
        for (int s = 0; s < Count; ++s)
            if (ns[size_t(s)] && (top < 0 || ns[size_t(s)] > ns[size_t(top)]))
                top = s;
        return top;
    }
    // "fetch 812 ms (3.4/tile) 41%, decode ..." for the log, biggest first; stages that took no time are left out.
    std::string Line() const
    {
        const uint64_t total = totalNs();
        std::string out;
        std::array<bool, Count> done{};
        for (int n = 0; n < Count; ++n)
        {
            int best = -1;
            for (int s = 0; s < Count; ++s)
                if (!done[size_t(s)] && (best < 0 || ns[size_t(s)] > ns[size_t(best)]))
                    best = s;
            if (best < 0 || !ns[size_t(best)])
                break;
            done[size_t(best)] = true;
            char part[112];
            std::snprintf(part, sizeof(part), "%s%s%s %.0f ms (%.2f/tile, %.0f%%)", out.empty() ? "" : ", ", Name(best),
                          best == Upload ? " [main]" : best == CoverNet ? " [bg]" : "", Ms(best), MsPerTile(best),
                          100.0 * double(ns[size_t(best)]) / double(total));
            out += part;
        }
        return out;
    }
};

// The process-wide counters (one pyramid per process).
struct Counters
{
    std::array<std::atomic<uint64_t>, Count> ns{};
    std::array<std::atomic<uint64_t>, Count> calls{};
    std::atomic<uint64_t> baked{0}, covered{0}, uploaded{0};
};
inline Counters& Global()
{
    static Counters counters;
    return counters;
}
inline void Add(int stage, uint64_t ns, Counters& to = Global())
{
    to.ns[size_t(stage)].fetch_add(ns, std::memory_order_relaxed);
    to.calls[size_t(stage)].fetch_add(1, std::memory_order_relaxed);
}
inline Snapshot Read(const Counters& from = Global())
{
    Snapshot s;
    for (int i = 0; i < Count; ++i)
    {
        s.ns[size_t(i)] = from.ns[size_t(i)].load(std::memory_order_relaxed);
        s.calls[size_t(i)] = from.calls[size_t(i)].load(std::memory_order_relaxed);
    }
    s.baked = from.baked.load(std::memory_order_relaxed);
    s.covered = from.covered.load(std::memory_order_relaxed);
    s.uploaded = from.uploaded.load(std::memory_order_relaxed);
    return s;
}

// Times its own scope into `stage`, less what scopes inside it took (they are counted in their own stages).
class Scope
{
  public:
    explicit Scope(int stage, Counters& to = Global()) : _stage(stage), _to(to), _parent(Current()), _start(Clock::now())
    {
        Current() = this;
    }
    ~Scope()
    {
        const uint64_t total = uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - _start).count());
        Current() = _parent;
        if (_parent)
            _parent->_children += total;
        Add(_stage, total > _children ? total - _children : 0, _to);
    }
    Scope(const Scope&) = delete;
    Scope& operator=(const Scope&) = delete;

  private:
    using Clock = std::chrono::steady_clock;
    static Scope*& Current()
    {
        thread_local Scope* current = nullptr;
        return current;
    }
    int _stage;
    Counters& _to;
    Scope* _parent;
    Clock::time_point _start;
    uint64_t _children = 0;
};
} // namespace Poseidon::EarthTileStages
