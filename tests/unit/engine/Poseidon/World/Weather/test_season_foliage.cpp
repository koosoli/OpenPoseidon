// SPDX-License-Identifier: GPL-3.0-or-later
#include <Poseidon/World/Weather/SeasonFoliage.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cmath>

using namespace Poseidon::SeasonFoliage;

TEST_CASE("Season leaves: full summer crown, thinner autumn, bare-ish winter", "[season][foliage]")
{
    CHECK(LeafCover(180.0f) == 1.0f);          // end of June
    CHECK(LeafCover(15.0f) == WinterCover);    // mid January
    CHECK(LeafCover(350.0f) == WinterCover);   // mid December
    const float october = LeafCover(288.0f);   // 15 October
    const float november = LeafCover(305.0f);  // 1 November
    CHECK(october < 1.0f);
    CHECK(november < october);
    CHECK(november > WinterCover);
    const float april = LeafCover(105.0f);
    CHECK(april > WinterCover);
    CHECK(april < 1.0f);
}

TEST_CASE("Season leaves: the curve is continuous over the year and wraps", "[season][foliage]")
{
    float prev = LeafCover(0.0f);
    for (int d = 1; d < 730; ++d)
    {
        const float c = LeafCover(static_cast<float>(d) * 0.5f);
        CHECK(std::abs(c - prev) < 0.03f); // half a day never jumps more than 3 %
        prev = c;
    }
    CHECK(LeafCover(365.0f + 180.0f) == LeafCover(180.0f));
    CHECK(LeafCover(-5.0f) == WinterCover);
}

TEST_CASE("Season leaves: autumn colours the leaves that stay, spring brings them back green", "[season][foliage]")
{
    CHECK(LeafTurn(180.0f) == 0.0f);           // summer green
    CHECK(LeafTurn(250.0f) == 0.0f);           // early September
    CHECK(LeafTurn(288.0f) > 0.4f);            // mid October
    CHECK(LeafTurn(310.0f) == 1.0f);           // November
    CHECK(LeafTurn(15.0f) == 1.0f);            // the dry leaves of January
    CHECK(LeafTurn(120.0f) == 0.0f);           // the new leaves of May
    CHECK(LeafTurn(90.0f) < 1.0f);             // turning back in April
}

TEST_CASE("Season leaves: the renderer lanes are zero in summer", "[season][foliage]")
{
    const Season summer = SeasonFor(180.0f / 365.0f, nullptr);
    CHECK(summer.loss == 0.0f);
    CHECK(summer.turn == 0.0f);
    const Season january = SeasonFor(15.0f / 365.0f, nullptr);
    CHECK(january.loss == Catch::Approx(1.0f - WinterCover));
    CHECK(january.turn == 1.0f);
    // OP_TREE_SEASON
    CHECK(SeasonFor(15.0f / 365.0f, "summer").loss == 0.0f);
    CHECK(SeasonFor(15.0f / 365.0f, "off").turn == 0.0f);
    CHECK(SeasonFor(180.0f / 365.0f, "winter").loss == Catch::Approx(1.0f - WinterCover));
    CHECK(SeasonFor(180.0f / 365.0f, "autumn").loss > 0.2f);
    CHECK(SeasonFor(180.0f / 365.0f, "autumn").turn > 0.8f);
    CHECK(SeasonFor(180.0f / 365.0f, "spring").turn == 0.0f);
    CHECK(SeasonFor(180.0f / 365.0f, "0.25").loss == Catch::Approx(0.75f));
    CHECK(SeasonFor(180.0f / 365.0f, "0.25").turn == 0.0f);
    // not understood: the date decides
    CHECK(SeasonFor(180.0f / 365.0f, "banana").loss == 0.0f);
    CHECK(SeasonFor(180.0f / 365.0f, "3").loss == 0.0f);
}

// GROVE-SEASONS: the realistic year (bare Dec-Mar, bud burst mid-April, full May-Sept, colour in October,
// fall through November), latitude-shifted, and the winter snow months.
TEST_CASE("Grove seasons: the year of a central-European wood", "[season][foliage][grove]")
{
    const auto on = [](float day) { return GroveSeasonOnDay(day); };
    CHECK(on(195.0f).loss == 0.0f);         // July: full crown
    CHECK(on(195.0f).turn == 0.0f);         //       green
    CHECK(on(14.0f).loss == 1.0f);          // January: bare
    CHECK(on(348.0f).loss == 1.0f);         // December: bare
    CHECK(on(75.0f).loss == 1.0f);          // mid March: still bare
    CHECK(on(110.0f).loss > 0.6f);          // 20 April: sparse new leaves
    CHECK(on(110.0f).turn < 0.0f);          //           pale and fresh
    CHECK(on(150.0f).loss == 0.0f);         // end of May: full
    CHECK(on(257.0f).turn > 0.0f);          // mid September: first yellowing
    CHECK(on(257.0f).loss == 0.0f);         //                no leaf down yet
    CHECK(on(287.0f).turn > 0.8f);          // mid October: peak colour
    CHECK(on(287.0f).loss < 0.1f);          //              still on the trees
    CHECK(on(305.0f).loss > 0.3f);          // 1 November: falling
    CHECK(on(334.0f).loss > 0.95f);         // end of November: mostly bare
    float prevL = on(0.0f).loss, prevT = on(0.0f).turn;
    for (int d = 1; d <= 730; ++d)
    {
        const Season s = on(static_cast<float>(d) * 0.5f);
        CHECK(std::abs(s.loss - prevL) < 0.05f);
        CHECK(std::abs(s.turn - prevT) < 0.25f);
        prevL = s.loss;
        prevT = s.turn;
    }
}

TEST_CASE("Grove seasons: latitude and hemisphere", "[season][foliage][grove]")
{
    CHECK(GroveSeasonOnDay(195.0f, -45.0f).loss == 1.0f); // July in the south: winter
    CHECK(GroveSeasonOnDay(14.0f, -45.0f).loss == 0.0f);  // January in the south: summer
    CHECK(GroveSeasonOnDay(14.0f, 5.0f).loss == 0.0f);    // the tropics keep their leaves
    // further north the spring comes later
    CHECK(GroveSeasonOnDay(120.0f, 55.0f).loss > GroveSeasonOnDay(120.0f, 40.0f).loss);
    CHECK(GeoLatitudeDeg(0.0f) == GroveRefLatitude);
    CHECK(GeoLatitudeDeg(-0.6981317f) == Catch::Approx(40.0f)); // BI: negative is north
}

TEST_CASE("Grove seasons: snow lies December to February", "[season][snow]")
{
    CHECK(IsSnowMonth(12));
    CHECK(IsSnowMonth(1));
    CHECK(IsSnowMonth(2));
    CHECK_FALSE(IsSnowMonth(3));
    CHECK_FALSE(IsSnowMonth(11));
    CHECK(IsSnowMonth(7, -45.0f));
    CHECK_FALSE(IsSnowMonth(1, -45.0f));
    CHECK_FALSE(IsSnowMonth(1, 10.0f));
    CHECK(ParseSeasonDay("oct").value() == 287.0f);
    CHECK(ParseSeasonDay("100").value() == 100.0f);
    CHECK_FALSE(ParseSeasonDay("400").has_value());
}
