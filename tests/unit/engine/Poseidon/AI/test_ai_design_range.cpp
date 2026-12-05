// AI-DESIGN-RANGE: stock missions keep the 2001 AI view distance whatever is rendered. The numbers are the
// retail data's: 1985 sets no view distance (900 m default), Resistance sets 1200 m, 07HoldMalden's fog 0.48.

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <Poseidon/AI/AIDesignRange.hpp>

using namespace Poseidon::AIDesignRange;
using Catch::Approx;

TEST_CASE("AI-DESIGN-RANGE: stock mission directories", "[ai][aidesign]")
{
    CHECK(IsStockMissionDirectory("campaigns/1985/missions/07HoldMalden.Abel/"));
    CHECK(IsStockMissionDirectory("Campaigns\\Resistance\\Missions\\01Invasion.Noe\\"));
    CHECK(IsStockMissionDirectory("missions/05HeavyMetal.Eden/"));
    CHECK(IsStockMissionDirectory("Missions\\C02Battlefields.Eden"));
    CHECK(IsStockMissionDirectory("anims/Intro1.Eden/"));

    // user, mod, MP and unknown content stays as it is
    CHECK_FALSE(IsStockMissionDirectory("C:/Users/x/Documents/OpenPoseidon/missions/05HeavyMetal.Eden/"));
    CHECK_FALSE(IsStockMissionDirectory("@mymod/missions/05HeavyMetal.Eden/"));
    CHECK_FALSE(IsStockMissionDirectory("missions/SmokeTest_Moves.Eden/"));
    CHECK_FALSE(IsStockMissionDirectory("mpmissions/__cur_mp.Eden/"));
    CHECK_FALSE(IsStockMissionDirectory("campaigns/mycampaign/missions/m1.Eden/"));
    CHECK_FALSE(IsStockMissionDirectory("campaigns/1985"));
    CHECK_FALSE(IsStockMissionDirectory(""));
}

TEST_CASE("AI-DESIGN-RANGE: design view distance", "[ai][aidesign]")
{
    CHECK(DesignViewDistance(true, true, 0, 0) == 900.0f);       // 1985: no setViewDistance
    CHECK(DesignViewDistance(true, true, 0, 1200) == 1200.0f);   // Resistance init.sqs
    CHECK(DesignViewDistance(true, false, 0, 1200) == 0.0f);     // a user mission: uncapped
    CHECK(DesignViewDistance(true, false, 1500, 3000) == 1500.0f); // description.ext opt-in wins
    CHECK(DesignViewDistance(false, true, 0, 1200) == 0.0f);     // AI_DESIGN_RANGE=0

    CHECK(CapViewDistance(50000, 900) == 900.0f);
    CHECK(CapViewDistance(600, 900) == 600.0f); // a player at 600 m: the 2001 AI saw 600 m too
    CHECK(CapViewDistance(50000, 0) == 50000.0f);
}

TEST_CASE("AI-DESIGN-RANGE: tactical range is the 2001 formula", "[ai][aidesign]")
{
    // clear day: the range is the view distance -- which is why 50 km rendered meant 50 km of AI sight
    CHECK(TacticalRange(900, 0, 1, 0) == Approx(900));
    CHECK(TacticalRange(50000, 0, 1, 0) == Approx(50000));
    // dense fog is anchored at 900 m whatever the view distance: 07HoldMalden (fog 0.48) ~487 m either way
    CHECK(TacticalRange(900, 0, 1, 0.482f) == Approx(900 * (1 - 0.482f * 0.95f)).epsilon(1e-4));
    CHECK(TacticalRange(50000, 0, 1, 0.482f) == Approx(TacticalRange(900, 0, 1, 0.482f)));
    // light fog interpolates towards the view distance: at 50 km 0.2 fog left the AI ~21 km, at 900 m ~730 m
    CHECK(TacticalRange(50000, 0, 1, 0.2f) > 20000.0f);
    CHECK(TacticalRange(900, 0, 1, 0.2f) == Approx(729.0f).margin(1.0f));
    // full rain: 350 m; night: x0.75
    CHECK(TacticalRange(900, 1, 1, 0) == Approx(350));
    CHECK(TacticalRange(900, 0, 0, 0) == Approx(675));
    // never zero or negative
    CHECK(TacticalRange(0, 0, 0, 1) > 0.0f);
}

TEST_CASE("AI-DESIGN-RANGE: mission state follows selection, phase and script", "[ai][aidesign]")
{
    const bool was = Enabled();
    SetEnabled(true);

    OnMissionSelected("campaigns/resistance/missions/01Invasion.Noe/", 0);
    CHECK(StockMission());
    CHECK(AIViewDistance(50000) == 900.0f);
    OnScriptViewDistance(1200);
    CHECK(AIViewDistance(50000) == 1200.0f);
    OnMissionPhaseStart(); // the intro's setViewDistance does not carry into the mission
    CHECK(AIViewDistance(50000) == 900.0f);

    SetEnabled(false);
    CHECK(AIViewDistance(50000) == 50000.0f);
    SetEnabled(true);

    OnMissionSelected("C:/Users/x/Documents/OpenPoseidon/missions/MyBattle.Eden/", 0);
    CHECK_FALSE(StockMission());
    OnScriptViewDistance(1200);
    CHECK(AIViewDistance(50000) == 50000.0f);

    OnMissionSelected("C:/Users/x/Documents/OpenPoseidon/missions/MyBattle.Eden/", 800);
    CHECK(AIViewDistance(50000) == 800.0f);

    OnMissionSelected("", 0);
    SetEnabled(was);
}
