// The infantry field-cost factors (SoldierPathCost.hpp), which Soldier::GetFieldCost multiplies and the
// OP_A2_COSTLOG diagnostics report one by one. No world, no soldier: the factors are a pure function of the
// geography cell and the combat mode.
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <Poseidon/AI/Path/ArmaPathOptions.hpp>
#include <Poseidon/World/Entities/Infantry/SoldierPathCost.hpp>

#include <cstdlib>

using Catch::Approx;
using Poseidon::GeographyInfo;
using Poseidon::SoldierFieldCostBreakdown;

namespace
{
GeographyInfo Cell(bool road, bool track, bool forest, int objects)
{
    GeographyInfo g{};
    g.packed = 0;
    g.u.road = road ? 1 : 0;
    g.u.track = track ? 1 : 0;
    g.u.forestOuter = forest ? 1 : 0;
    g.u.howManyObjects = static_cast<unsigned>(objects);
    return g;
}

// Soldier::GetFieldCost as it was written before the factors moved into SoldierPathCost.hpp (2026-11-23),
// with its own literals: the breakdown must give exactly this for every cell and mode.
float OriginalFieldCost(const GeographyInfo& info, int modeIndex)
{
    static const float ObjPenalty[4][4] = {
        {1.0f, 1.05f, 1.2f, 1.5f}, {1.0f, 0.7f, 0.8f, 1.2f}, {1.2f, 0.8f, 0.5f, 1.2f}, {1.2f, 0.8f, 0.5f, 1.2f}};
    static const float RoadPenalty[4] = {1.0f / 1.5f, 1.0f / 1.2f, 1.5f, 1.5f};
    static const float ForestPenalty[4] = {1.5f, 1.2f, 0.7f, 0.5f};
    float cost = 1;
    if (info.u.road || info.u.track)
        cost *= RoadPenalty[modeIndex];
    if (info.u.forestOuter)
        cost *= ForestPenalty[modeIndex];
    else
        cost *= ObjPenalty[modeIndex][info.u.howManyObjects];
    return cost;
}
} // namespace

TEST_CASE("Soldier field cost: the breakdown is exactly the old GetFieldCost", "[ai][path][cost]")
{
    for (int mode = 0; mode < 4; ++mode)
        for (int road = 0; road < 2; ++road)
            for (int track = 0; track < 2; ++track)
                for (int forest = 0; forest < 2; ++forest)
                    for (int objects = 0; objects < 4; ++objects)
                    {
                        const GeographyInfo g = Cell(road, track, forest, objects);
                        INFO("mode " << mode << " road " << road << " track " << track << " forest " << forest
                                     << " objects " << objects);
                        REQUIRE(SoldierFieldCostBreakdown(g, mode).Total() == OriginalFieldCost(g, mode));
                    }
}

TEST_CASE("Soldier field cost: each factor, in safe mode", "[ai][path][cost]")
{
    // An empty open cell costs nothing extra.
    CHECK(SoldierFieldCostBreakdown(Cell(false, false, false, 0), 0).Total() == 1.0f);
    // A road is two thirds of the time in safe mode (and careless, which saturates to safe).
    CHECK(SoldierFieldCostBreakdown(Cell(true, false, false, 0), 0).road == Approx(1.0f / 1.5f));
    // The most crowded cell (geography howManyObjects 3) is half as dear again.
    const auto crowded = SoldierFieldCostBreakdown(Cell(false, false, false, 3), 0);
    CHECK(crowded.objects == Approx(1.5f));
    CHECK(crowded.forest == 1.0f);
    // A forest cell takes the forest factor INSTEAD of the object factor.
    const auto forest = SoldierFieldCostBreakdown(Cell(false, false, true, 3), 0);
    CHECK(forest.forest == Approx(1.5f));
    CHECK(forest.objects == 1.0f);
}

TEST_CASE("Soldier field cost: the combat mode index saturates", "[ai][path][cost]")
{
    const GeographyInfo g = Cell(false, false, false, 3);
    // CARELESS is below SAFE: GetCombatMode() - CMSafe is negative and counts as safe.
    CHECK(SoldierFieldCostBreakdown(g, -1).Total() == SoldierFieldCostBreakdown(g, 0).Total());
    CHECK(SoldierFieldCostBreakdown(g, 9).Total() == SoldierFieldCostBreakdown(g, 3).Total());
    // Aware: the crowded cell costs 1.2.
    CHECK(SoldierFieldCostBreakdown(g, 1).objects == Approx(1.2f));
}

// ---- OP_A2_FOREST_OUTER / OP_A2_BUSH_COST (ArmaPathOptions.hpp): both off by default ----

TEST_CASE("OP_A2_FOREST_OUTER off: an OPRW cell is translated as before and the forest bit dropped", "[aipath][arma3]")
{
    const GeographyInfo off = Poseidon::ArmaPath::TranslateOprwGeography(1, true, true, false, 2, 1, 3, false);
    CHECK(off.u.forestOuter == 0);
    CHECK(off.u.forestInner == 0);
    CHECK(off.u.full == 1);
    CHECK(off.u.waterDepth == 1);
    CHECK(off.u.howManyObjects == 2);
    CHECK(off.u.howManyHardObjects == 1);
    CHECK(off.u.gradient == 3);
    // off, the cell's object factor applies (aware, 2 objects), as before
    CHECK(SoldierFieldCostBreakdown(off, 1).objects == Approx(0.8f));
    CHECK(SoldierFieldCostBreakdown(off, 1).forest == Approx(1.0f));
}

TEST_CASE("OP_A2_FOREST_OUTER on: the forest bit becomes forestOuter and nothing else changes", "[aipath][arma3]")
{
    const GeographyInfo off = Poseidon::ArmaPath::TranslateOprwGeography(1, true, true, true, 2, 1, 3, false);
    const GeographyInfo on = Poseidon::ArmaPath::TranslateOprwGeography(1, true, true, true, 2, 1, 3, true);
    CHECK(on.u.forestOuter == 1);
    GeographyInfo onWithoutForest = on;
    onWithoutForest.u.forestOuter = 0;
    CHECK(onWithoutForest.packed == off.packed);
    // a forest cell costs the forest factor instead of the object factor (aware: 1.2)
    CHECK(SoldierFieldCostBreakdown(on, 1).forest == Approx(1.2f));
    CHECK(SoldierFieldCostBreakdown(on, 1).objects == Approx(1.0f));
    // a cell without the forest bit is untouched by the switch
    const GeographyInfo open = Poseidon::ArmaPath::TranslateOprwGeography(0, false, false, false, 1, 0, 2, true);
    CHECK(open.u.forestOuter == 0);
    CHECK(open.packed == Poseidon::ArmaPath::TranslateOprwGeography(0, false, false, false, 1, 0, 2, false).packed);
}

TEST_CASE("OP_A2_BUSH_COST: a CWA world keeps 2 whatever the variable says", "[aipath][arma3]")
{
    using Poseidon::ArmaPath::SoldierBushTypeCost;
    for (const float setting : {1.0f, 1.2f, 1.5f, 2.0f})
        CHECK(SoldierBushTypeCost(setting, false) == Approx(2.0f));
}

TEST_CASE("OP_A2_BUSH_COST: an OPRW world takes the factor from 1 to 2", "[aipath][arma3]")
{
    using Poseidon::ArmaPath::ParseBushCost;
    using Poseidon::ArmaPath::SoldierBushTypeCost;
    CHECK(SoldierBushTypeCost(ParseBushCost("1"), true) == Approx(1.0f));
    CHECK(SoldierBushTypeCost(ParseBushCost("1.2"), true) == Approx(1.2f));
    CHECK(SoldierBushTypeCost(ParseBushCost("1,2"), true) == Approx(1.2f)); // a decimal comma
    CHECK(SoldierBushTypeCost(ParseBushCost("2"), true) == Approx(2.0f));
    CHECK(SoldierBushTypeCost(ParseBushCost(" 1.5 "), true) == Approx(1.5f));
    // no variable: the default 2 on every world
    CHECK(SoldierBushTypeCost(ParseBushCost(nullptr), true) == Approx(2.0f));
}

TEST_CASE("OP_A2_BUSH_COST: an invalid value falls back to 2", "[aipath][arma3]")
{
    using Poseidon::ArmaPath::ParseBushCost;
    using Poseidon::ArmaPath::SoldierBushTypeCost;
    using Poseidon::ArmaPath::TryParseBushCost;
    for (const char* bad : {"", "0", "0.5", "2.5", "3", "-1", "abc", "1.2x", "on", "nan", "inf"})
    {
        INFO(bad);
        float f = 0.0f;
        CHECK_FALSE(TryParseBushCost(bad, f));
        CHECK(ParseBushCost(bad) == Approx(2.0f));
        CHECK(SoldierBushTypeCost(ParseBushCost(bad), true) == Approx(2.0f));
    }
    // an out-of-range factor handed in directly is not taken either
    CHECK(SoldierBushTypeCost(0.5f, true) == Approx(2.0f));
    CHECK(SoldierBushTypeCost(3.0f, true) == Approx(2.0f));
}

TEST_CASE("OP_A2_BUSH_COST follows the world that is loaded", "[aipath][arma3]")
{
    using namespace Poseidon::ArmaPath;
    const bool before = CurrentWorldIsOprw();
    SetCurrentWorldIsOprw(true);
    CHECK(SoldierBushTypeCost(1.2f, CurrentWorldIsOprw()) == Approx(1.2f));
    SetCurrentWorldIsOprw(false);
    CHECK(SoldierBushTypeCost(1.2f, CurrentWorldIsOprw()) == Approx(2.0f));
    SetCurrentWorldIsOprw(before);
}

TEST_CASE("The AI-path switches are off unless set", "[aipath][arma3]")
{
    // The process environment of the test run sets neither (the CI step and ctest do not).
    if (!std::getenv("OP_A2_FOREST_OUTER"))
        CHECK_FALSE(Poseidon::ArmaPath::ForestOuterEnabled());
    if (!std::getenv("OP_A2_BUSH_COST"))
        CHECK(Poseidon::ArmaPath::BushCostSetting() == Approx(2.0f));
    CHECK_FALSE(Poseidon::ArmaPath::EnvOn("OP_A2_SURELY_UNSET_SWITCH"));
}
