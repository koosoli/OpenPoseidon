// SPDX-License-Identifier: GPL-3.0-or-later
// The rule that Earth imagery downloads live by: only a hard stop may kill a transfer that is already
// running. A superseded plan -- the camera moved, so these tiles are no longer the ones we want most --
// stops NEW tiles being begun and lets the begun ones finish and reach the disk cache.
//
// Until 2026-10-31 EarthTileCache passed its view version straight into curl's progress callback. The view
// version changes when the camera moves more than 5% of its height, which at low altitude is every ~1 m, so
// transfers were aborted mid-flight, their bytes discarded and nothing written to the disk cache; the same
// tile was then fetched from scratch on the next plan. Commit 792096661 had already established the rule for
// the window-atlas path ("a patch under way now finishes unless the ORIGIN changes") and the tile pyramid,
// which became the default ground the next day, did not inherit it.
#include <WgpuRenderer/EarthImageryTiles.hpp>

#include <catch2/catch_test_macros.hpp>

using Poseidon::FetchSignals;

TEST_CASE("a superseded plan does not abort a transfer under way", "[graphics][earth]")
{
    bool stop = false, supersede = false;
    const FetchSignals signals{[&] { return stop; }, [&] { return supersede; }};

    SECTION("nothing set: download freely")
    {
        CHECK_FALSE(signals.AbortTransfer());
        CHECK(signals.StartMore());
    }
    SECTION("superseded: finish what is running, begin nothing new")
    {
        supersede = true;
        CHECK_FALSE(signals.AbortTransfer()); // the regression this pins down
        CHECK_FALSE(signals.StartMore());
    }
    SECTION("stopping: give up at once")
    {
        stop = true;
        CHECK(signals.AbortTransfer());
        CHECK_FALSE(signals.StartMore());
    }
    SECTION("stopping wins over a stale plan")
    {
        stop = supersede = true;
        CHECK(signals.AbortTransfer());
        CHECK_FALSE(signals.StartMore());
    }
}

TEST_CASE("absent callbacks never cancel anything", "[graphics][earth]")
{
    // Build() and Prefetch() pass one signal and leave the other empty.
    const FetchSignals none{};
    CHECK_FALSE(none.AbortTransfer());
    CHECK(none.StartMore());

    const FetchSignals stopOnly{[] { return true; }, {}};
    CHECK(stopOnly.AbortTransfer());
    CHECK_FALSE(stopOnly.StartMore());

    const FetchSignals supersedeOnly{{}, [] { return true; }};
    CHECK_FALSE(supersedeOnly.AbortTransfer());
    CHECK_FALSE(supersedeOnly.StartMore());
}

TEST_CASE("tiles never begun are counted without underflowing", "[graphics][earth]")
{
    // The index dispenser is a fetch_add per worker, so it overshoots the job count by up to one per worker.
    CHECK(FetchSignals::Unstarted(0, 40) == 40u);
    CHECK(FetchSignals::Unstarted(12, 40) == 28u);
    CHECK(FetchSignals::Unstarted(40, 40) == 0u);
    CHECK(FetchSignals::Unstarted(46, 40) == 0u); // six workers past the end, not a huge unsigned number
    CHECK(FetchSignals::Unstarted(0, 0) == 0u);
}

TEST_CASE("a superseded plan drops a transfer only before its first byte", "[graphics][earth]")
{
    bool stop = false, supersede = false;
    const FetchSignals signals{[&] { return stop; }, [&] { return supersede; }};

    SECTION("nothing set: never abort, whatever has arrived")
    {
        CHECK_FALSE(signals.AbortInFlight(0));
        CHECK_FALSE(signals.AbortInFlight(4096));
    }
    SECTION("superseded: drop a transfer that has nothing yet, keep one with bytes on the wire")
    {
        supersede = true;
        // A connect or TLS handshake still in progress is cheap to abandon, and abandoning it stops a
        // stuck connection holding the next view up for curl's whole timeout.
        CHECK(signals.AbortInFlight(0));
        // Bytes already spent, and the tile is keyed by z/x/y: finish it and cache it.
        CHECK_FALSE(signals.AbortInFlight(1));
        CHECK_FALSE(signals.AbortInFlight(4096));
    }
    SECTION("stopping: abort regardless of progress")
    {
        stop = true;
        CHECK(signals.AbortInFlight(0));
        CHECK(signals.AbortInFlight(4096));
    }
    SECTION("no supersede callback: a running transfer is never dropped")
    {
        const FetchSignals stopOnly{[&] { return stop; }, {}};
        CHECK_FALSE(stopOnly.AbortInFlight(0));
        CHECK_FALSE(stopOnly.AbortInFlight(4096));
    }
}
