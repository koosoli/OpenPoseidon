// SPDX-License-Identifier: GPL-3.0-or-later
// SI-REFRESH (WP3): the horizon trees' size distribution and the steep "water" rule, as SmartImposter's later forest.rs
// and tiles.rs have them.
#include <WgpuRenderer/EarthSiRefresh.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstdint>
#include <vector>

using namespace Poseidon::EarthSiRefresh;

TEST_CASE("horizon tree sizes vary by stand age, build and the odd overtopper, around a mean of one", "[graphics][earth]")
{
    std::vector<double> s;
    uint64_t seed = 12345;
    const auto r = [&] {
        seed = seed * 6364136223846793005ull + 1442695040888963407ull;
        return double(seed >> 11) / 9007199254740992.0;
    };
    int over = 0;
    for (int i = 0; i < 20000; ++i)
    {
        const double v = TreeScale(Stand(r() * 5000, r() * 5000), r(), r(), r());
        s.push_back(v);
        over += v > 1.45;
    }
    std::sort(s.begin(), s.end());
    double mean = 0;
    for (double v : s)
        mean += v;
    mean /= double(s.size());
    CHECK(mean > 0.9);
    CHECK(mean < 1.12);
    CHECK(s.front() > 0.4);
    CHECK(s.back() < 2.2);
    CHECK(s[s.size() * 9 / 10] / s[s.size() / 10] > 1.5); // not one size
    CHECK(over > 20);                            // a share of tall ones
    // a stand's age is smooth: two trees ten metres apart share it, two a kilometre apart need not
    CHECK(std::abs(Stand(100, 100) - Stand(110, 100)) < 0.2);
}

TEST_CASE("one tree in twenty overtops, by a third", "[graphics][earth]")
{
    CHECK(TreeScale(0.5, 0.5, 0.5, 0.01) / TreeScale(0.5, 0.5, 0.5, 0.5) > 1.29);
    CHECK(TreeScale(0.5, 0.5, 0.5, 0.01) / TreeScale(0.5, 0.5, 0.5, 0.5) < 1.31);
}

TEST_CASE("water on ground steeper than 1 in 3 is not water", "[graphics][earth]")
{
    CHECK(SteepGround(7.0f, 20.0f));    // 7 m over 20 m
    CHECK_FALSE(SteepGround(5.0f, 20.0f));
    CHECK(SteepGround(-9.0f, 20.0f));   // downhill counts too
    CHECK_FALSE(SteepGround(0.0f, 20.0f));
}
