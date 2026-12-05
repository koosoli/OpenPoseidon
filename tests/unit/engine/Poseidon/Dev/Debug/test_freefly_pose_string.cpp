#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <Poseidon/Dev/Debug/FreeflyPoseString.hpp>

// The Game tab's free-fly readout (DebugOverlay.cpp BuildPositionLines) and the parser the Zeus tab's
// "Go to" and scripts/Capture-FreeflyString.ps1 mirror. Old strings must keep pasting.
using namespace Poseidon::Dev;
using Catch::Approx;

TEST_CASE("Freefly readout: the new format carries world, date, weather, type and build", "[dev][freefly]")
{
    FreeflyPoseString p;
    p.world = "Everon";
    p.worldClass = "eden";
    p.x = 5018.82;
    p.z = 12033.21;
    p.altitude = 49.45;
    p.azimuth = 254.7;
    p.elevation = -74.5;
    p.hasDate = true;
    p.year = 1985, p.month = 6, p.day = 12, p.hour = 14, p.minute = 30;
    p.hasWeather = true;
    p.overcast = 0.3, p.fog = 0.1, p.rain = 0;
    p.worldType = "native";
    p.build = "1cb4ca5";
    const std::string s = FormatFreeflyPoseString(p);
    CHECK(s == "freefly Everon(eden) [5018.82, 12033.21, 49.45] az 254.7 el -74.5 | 1985-06-12 14:30"
               " | overcast 0.30 fog 0.10 rain 0.00 | type native | 1cb4ca5");

    const auto back = ParseFreeflyPoseString(s);
    REQUIRE(back);
    CHECK(back->label == "freefly");
    CHECK(back->world == "Everon");
    CHECK(back->worldClass == "eden");
    CHECK(back->x == Approx(5018.82));
    CHECK(back->z == Approx(12033.21));
    CHECK(back->altitude == Approx(49.45));
    CHECK(back->azimuth == Approx(254.7));
    CHECK(back->elevation == Approx(-74.5));
    CHECK(back->hasDate);
    CHECK(back->year == 1985);
    CHECK(back->month == 6);
    CHECK(back->day == 12);
    CHECK(back->hour == 14);
    CHECK(back->minute == 30);
    CHECK(back->hasWeather);
    CHECK(back->overcast == Approx(0.3));
    CHECK(back->fog == Approx(0.1));
    CHECK(back->rain == Approx(0.0));
    CHECK(back->worldType == "native");
    CHECK(back->build == "1cb4ca5");
    CHECK_FALSE(back->hasGeo);
    CHECK(FormatFreeflyPoseString(*back) == s); // round trip is exact
}

TEST_CASE("Freefly readout: the old format still parses", "[dev][freefly]")
{
    const auto p = ParseFreeflyPoseString("freefly [5018.82, 12033.21, 49.45]  az 254.7  el -74.5  (active)");
    REQUIRE(p);
    CHECK(p->label == "freefly");
    CHECK(p->world.empty());
    CHECK(p->worldClass.empty());
    CHECK(p->x == Approx(5018.82));
    CHECK(p->z == Approx(12033.21));
    CHECK(p->altitude == Approx(49.45));
    CHECK(p->azimuth == Approx(254.7));
    CHECK(p->elevation == Approx(-74.5));
    CHECK(p->state == "active");
    CHECK_FALSE(p->hasDate);
    CHECK_FALSE(p->hasWeather);
    CHECK_FALSE(p->hasGeo);
    CHECK(p->build.empty());

    // The harness's own compact pose (SetEarthPreviewLocation) and the cam row parse the same way.
    const auto compact = ParseFreeflyPoseString("[6400,6400,500] az 0 el -60");
    REQUIRE(compact);
    CHECK(compact->x == Approx(6400));
    CHECK(compact->altitude == Approx(500));
    CHECK(compact->elevation == Approx(-60));
    const auto cam = ParseFreeflyPoseString("cam [2721.96, 944.30, 99.33]  az 306.9  el -5.4  (scene)");
    REQUIRE(cam);
    CHECK(cam->label == "cam");
    CHECK(cam->state == "scene");
}

TEST_CASE("Freefly readout: Earth carries latitude and longitude", "[dev][freefly]")
{
    FreeflyPoseString p;
    p.world = "Earth";
    p.worldClass = "earthpreview";
    p.x = 6400, p.z = 6400, p.altitude = 500;
    p.azimuth = 30, p.elevation = -20;
    p.hasGeo = true;
    p.latitude = 38.7223, p.longitude = -9.13934;
    p.worldType = "earth";
    p.mod = "@a3stratis;@other mod";
    p.build = "d83a1e0";
    const std::string s = FormatFreeflyPoseString(p, 1);
    CHECK(s == "freefly Earth(earthpreview) [6400.0, 6400.0, 500.0] az 30.0 el -20.0 | lat 38.722300 lon -9.139340"
               " | type earth | mod @a3stratis;@other mod | d83a1e0");
    const auto back = ParseFreeflyPoseString(s);
    REQUIRE(back);
    CHECK(back->hasGeo);
    CHECK(back->latitude == Approx(38.7223));
    CHECK(back->longitude == Approx(-9.13934));
    CHECK(back->mod == "@a3stratis;@other mod");
    CHECK(back->worldType == "earth");
    CHECK(back->build == "d83a1e0");
}

TEST_CASE("Freefly readout: digits in the world name do not shift the pose", "[dev][freefly]")
{
    const auto p = ParseFreeflyPoseString("freefly Malden 2035(mal35) [100.5, 200.25, 30] az 90 el 0 | build abc1234");
    REQUIRE(p);
    CHECK(p->world == "Malden 2035");
    CHECK(p->worldClass == "mal35");
    CHECK(p->x == Approx(100.5));
    CHECK(p->z == Approx(200.25));
    CHECK(p->altitude == Approx(30));
    CHECK(p->build == "abc1234");

    // A bare world name is both the display name and the class.
    const auto bare = ParseFreeflyPoseString("freefly eden [1, 2, 3] az 4 el 5");
    REQUIRE(bare);
    CHECK(bare->world == "eden");
    CHECK(bare->worldClass == "eden");
    CHECK(FormatFreeflyPoseString(*bare, 0) == "freefly eden [1, 2, 3] az 4.0 el 5.0");
}

TEST_CASE("Freefly readout: text without a pose is refused", "[dev][freefly]")
{
    CHECK_FALSE(ParseFreeflyPoseString("2721.96 944.30 99.33 306.9 -5.4")); // bare numbers: ParseZeusGoto's job
    CHECK_FALSE(ParseFreeflyPoseString("38.72230, -9.13934"));                // GPS: ParseZeusGps's job
    CHECK_FALSE(ParseFreeflyPoseString("freefly [1, 2] az 3 el 4"));          // two numbers in the brackets
    CHECK_FALSE(ParseFreeflyPoseString("freefly [1, 2, 3]"));                 // no heading
    CHECK_FALSE(ParseFreeflyPoseString(""));
}

// The Zeus tab's "Go to coordinates" box (DebugOverlay.cpp GoToZeusCoordinates -> ParseZeusGotoText).
TEST_CASE("Zeus go-to: new readout gives position, az and el; same map is accepted", "[dev][freefly][zeus]")
{
    const ZeusGotoText t = ParseZeusGotoText("freefly Everon(eden) [5018.82, 12033.21, 49.45] az 254.7 el -74.5 | "
                                             "1985-06-12 14:30 | overcast 0.30 fog 0.10 rain 0.00 | type native | 1cb4ca5");
    REQUIRE(t.count == 5);
    REQUIRE(t.readout);
    CHECK(t.x == Approx(5018.82));
    CHECK(t.z == Approx(12033.21));
    CHECK(t.altitude == Approx(49.45));
    CHECK(t.azimuth == Approx(254.7));
    CHECK(t.elevation == Approx(-74.5));
    CHECK(ZeusGotoWorldRefusal(t, "eden", false).empty());
    CHECK(ZeusGotoWorldRefusal(t, "Eden", false).empty()); // mission folders spell it either way
}

TEST_CASE("Zeus go-to: old readout and bare numbers still work on any map", "[dev][freefly][zeus]")
{
    const ZeusGotoText old = ParseZeusGotoText("freefly [2721.96, 944.30, 99.33]  az 306.9  el -5.4  (active)");
    REQUIRE(old.count == 5);
    CHECK(old.x == Approx(2721.96));
    CHECK(old.z == Approx(944.30));
    CHECK(old.altitude == Approx(99.33));
    CHECK(old.azimuth == Approx(306.9));
    CHECK(old.elevation == Approx(-5.4));
    CHECK(ZeusGotoWorldRefusal(old, "abel", false).empty()); // names no map: always taken

    const ZeusGotoText bare = ParseZeusGotoText("2721.96 944.30 99.33 306.9 -5.4");
    REQUIRE(bare.count == 5);
    CHECK_FALSE(bare.readout);
    CHECK(bare.z == Approx(944.30));
    CHECK(bare.elevation == Approx(-5.4));
    CHECK(ZeusGotoWorldRefusal(bare, "abel", false).empty());

    const ZeusGotoText two = ParseZeusGotoText("5060, 4100");
    CHECK(two.count == 2);
    CHECK(two.x == Approx(5060));
    CHECK(two.z == Approx(4100));
}

TEST_CASE("Zeus go-to: a readout from another map is refused with a message", "[dev][freefly][zeus]")
{
    const ZeusGotoText t = ParseZeusGotoText("freefly Everon(eden) [5018.82, 12033.21, 49.45] az 254.7 el -74.5");
    const std::string refusal = ZeusGotoWorldRefusal(t, "abel", false);
    CHECK(refusal.find("Not moved") != std::string::npos);
    CHECK(refusal.find("Everon (eden)") != std::string::npos);
    CHECK(refusal.find("abel") != std::string::npos);
    CHECK_FALSE(ZeusGotoWorldRefusal(t, "eden", true).empty()); // a map pose while Earth is loaded

    const ZeusGotoText earth = ParseZeusGotoText(
        "freefly Earth(earthpreview) [6400.0, 6400.0, 500.0] az 30.0 el -20.0 | lat 38.722300 lon -9.139340 | type earth");
    CHECK(ZeusGotoWorldRefusal(earth, "earthpreview", true).empty());
    CHECK(ZeusGotoWorldRefusal(earth, "eden", true).empty()); // on Earth the latitude/longitude is the place
    CHECK(ZeusGotoWorldRefusal(earth, "eden", false).find("Earth") != std::string::npos);
}
