// LOCAL-SHADOW-STABLE (licht-aa plan 18.11., phase 4.1): the local shadow views must not change
// owner without reason. Header-only logic from engine/WgpuRenderer/LocalShadowSlots.hpp.

#include <catch2/catch_test_macros.hpp>

#include "../../../../../engine/WgpuRenderer/LocalShadowSlots.hpp"

#include <algorithm>
#include <cmath>
#include <vector>

using namespace Poseidon::LocalShadowSlots;

namespace
{
// A row of spot lamps every 6 m along x (a tunnel); candidates sorted by distance to the camera,
// the way the snapshot ranks them.
std::vector<Candidate> TunnelFrame(float camX, int lamps)
{
    std::vector<Candidate> c;
    for (int i = 0; i < lamps; ++i)
        c.push_back({i * 6.0f, 3.0f, 0.0f, true});
    std::stable_sort(c.begin(), c.end(),
                     [&](const Candidate& a, const Candidate& b) { return std::fabs(a.x - camX) < std::fabs(b.x - camX); });
    return c;
}

int OwnerChangesOnWalk(bool stable)
{
    Settings s;
    s.wantedLights = 8;
    s.stable = stable;
    s.heroFirst = false;
    std::vector<Owner> owners;
    int changes = 0;
    for (int f = 0; f < 600; ++f)
    {
        auto c = TunnelFrame(f * 0.25f, 40);
        const Result r = Choose(c.data(), static_cast<int>(c.size()), s, owners);
        if (f > 0)
            changes += r.ownerChanges;
    }
    return changes;
}
} // namespace

TEST_CASE("Local shadow views change owner far less often on a walk through a lamp row", "[graphics][shadow]")
{
    const int oldRule = OwnerChangesOnWalk(false);
    const int stable = OwnerChangesOnWalk(true);
    INFO("old " << oldRule << ", stable " << stable);
    CHECK(stable * 5 < oldRule);
}

TEST_CASE("Local shadow views keep their slot when only the ranking changes", "[graphics][shadow]")
{
    Settings s;
    s.wantedLights = 3;
    s.heroFirst = false;
    std::vector<Owner> owners;
    std::vector<Candidate> c = {{0, 0, 0, true}, {5, 0, 0, true}, {9, 0, 0, false}, {20, 0, 0, true}};
    const Result r = Choose(c.data(), 4, s, owners);
    CHECK((r.firstView == std::vector<int>{0, 1, 2, -1}));
    CHECK(r.viewsUsed == 8); // two spots + one point cube

    std::swap(c[0], c[1]);
    std::swap(c[1], c[2]);
    const Result r2 = Choose(c.data(), 4, s, owners);
    CHECK(r2.ownerChanges == 0);
    CHECK(r2.lightsKept == 3);
}

TEST_CASE("Local shadow view 0 stays with the top-ranked spot for LIGHT-HERO", "[graphics][shadow]")
{
    Settings s;
    s.wantedLights = 3;
    std::vector<Owner> owners;
    std::vector<Candidate> c = {{0, 0, 0, true}, {5, 0, 0, true}, {20, 0, 0, true}};
    Choose(c.data(), 3, s, owners);
    std::swap(c[0], c[1]); // the lamp at 5 m is now the nearest
    const Result r = Choose(c.data(), 3, s, owners);
    CHECK(r.firstView[0] == 0);
    CHECK(r.ownerChanges == 2); // only the two that swapped
}

TEST_CASE("Local shadow views respect both budgets, lights and views", "[graphics][shadow]")
{
    Settings s;
    s.wantedLights = 8;
    s.maxViews = 8;
    std::vector<Owner> owners;
    const std::vector<Candidate> c = {{0, 0, 0, false}, {1, 0, 0, false}, {2, 0, 0, true}, {3, 0, 0, true}};
    const Result r = Choose(c.data(), 4, s, owners);
    CHECK((r.firstView == std::vector<int>{0, -1, 6, 7})); // the second cube does not fit
}

TEST_CASE("Local shadow hysteresis keeps an owner inside the band and drops it beyond", "[graphics][shadow]")
{
    Settings s;
    s.wantedLights = 1;
    s.margin = 1;
    s.heroFirst = false;
    std::vector<Owner> owners;
    const std::vector<Candidate> f1 = {{0, 0, 0, true}, {10, 0, 0, true}, {20, 0, 0, true}};
    Choose(f1.data(), 3, s, owners);

    const std::vector<Candidate> f2 = {{10, 0, 0, true}, {0, 0, 0, true}, {20, 0, 0, true}};
    const Result r2 = Choose(f2.data(), 3, s, owners);
    CHECK((r2.firstView == std::vector<int>{-1, 0, -1})); // rank 2 is inside wanted + margin: kept

    const std::vector<Candidate> f3 = {{10, 0, 0, true}, {20, 0, 0, true}, {0, 0, 0, true}};
    const Result r3 = Choose(f3.data(), 3, s, owners);
    CHECK((r3.firstView == std::vector<int>{0, -1, -1})); // rank 3 is beyond: the newcomer takes it
    CHECK(r3.lightsDropped == 1);
}

TEST_CASE("Local shadow old rule is score order from view 0", "[graphics][shadow]")
{
    Settings s;
    s.wantedLights = 2;
    s.stable = false;
    std::vector<Owner> owners;
    std::vector<Candidate> c = {{0, 0, 0, true}, {5, 0, 0, true}};
    Choose(c.data(), 2, s, owners);
    std::swap(c[0], c[1]);
    const Result r = Choose(c.data(), 2, s, owners);
    CHECK((r.firstView == std::vector<int>{0, 1}));
    CHECK(r.ownerChanges == 2);
}
