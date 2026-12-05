// SPDX-License-Identifier: GPL-3.0-or-later
// WP-TILE-STAGES: the stage timers add up to the thread's time, nest without counting twice, and print biggest first.
#include <Poseidon/World/Terrain/EarthTileStages.hpp>

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <thread>

using namespace Poseidon::EarthTileStages;

namespace
{
void Spin(std::chrono::milliseconds ms)
{
    const auto end = std::chrono::steady_clock::now() + ms;
    while (std::chrono::steady_clock::now() < end)
        std::this_thread::yield();
}
} // namespace

TEST_CASE("Earth tile stages: a scope adds its time to its stage", "[earth][stages]")
{
    Counters counters;
    {
        Scope scope(Decode, counters);
        Spin(std::chrono::milliseconds(20));
    }
    const Snapshot s = Read(counters);
    CHECK(s.Ms(Decode) >= 19.0);
    CHECK(s.Ms(Decode) < 200.0);
    CHECK(s.calls[Decode] == 1);
    CHECK(s.ns[Fetch] == 0);
    CHECK(s.Top() == Decode);
}

TEST_CASE("Earth tile stages: nested scopes are not counted twice", "[earth][stages]")
{
    Counters counters;
    {
        Scope outer(Coast, counters);
        Spin(std::chrono::milliseconds(10));
        {
            Scope inner(Fetch, counters);
            Spin(std::chrono::milliseconds(30));
        }
        Spin(std::chrono::milliseconds(10));
    }
    const Snapshot s = Read(counters);
    CHECK(s.Ms(Fetch) >= 29.0);
    // the outer stage keeps only its own ~20 ms, never the inner 30
    CHECK(s.Ms(Coast) >= 19.0);
    CHECK(s.Ms(Coast) < s.Ms(Fetch));
    // together they are the outer scope's wall time, not more
    CHECK(s.Ms(Coast) + s.Ms(Fetch) < 120.0);
    CHECK(s.Top() == Fetch);
}

TEST_CASE("Earth tile stages: per-tile times and the delta between two reads", "[earth][stages]")
{
    Counters counters;
    Add(Encode, 4'000'000, counters);
    counters.baked = 2;
    const Snapshot before = Read(counters);
    Add(Encode, 6'000'000, counters);
    Add(CoverRead, 9'000'000, counters);
    counters.baked = 4;
    counters.covered = 3;
    const Snapshot now = Read(counters);
    CHECK(now.MsPerTile(Encode) == 2.5); // 10 ms over 4 tiles
    CHECK(now.MsPerTile(CoverRead) == 3.0); // 9 ms over 3 cover reads
    const Snapshot d = now - before;
    CHECK(d.Ms(Encode) == 6.0);
    CHECK(d.baked == 2);
    CHECK(d.MsPerTile(Encode) == 3.0);
}

TEST_CASE("Earth tile stages: the log line lists the biggest stage first and leaves out idle ones", "[earth][stages]")
{
    Counters counters;
    Add(Decode, 1'000'000, counters);
    Add(Fetch, 8'000'000, counters);
    Add(Upload, 1'000'000, counters);
    counters.baked = 1;
    counters.uploaded = 1;
    const std::string line = Read(counters).Line();
    CHECK(line.find("fetch 8 ms") == 0);
    CHECK(line.find("80%") != std::string::npos);
    CHECK(line.find("decode") != std::string::npos);
    CHECK(line.find("upload [main]") != std::string::npos);
    CHECK(line.find("coast") == std::string::npos);
    CHECK(Snapshot{}.Line().empty());
    CHECK(Snapshot{}.Top() == -1);
}
