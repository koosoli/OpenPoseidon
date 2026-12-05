#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <Poseidon/Dev/Debug/ZeusAirSpawn.hpp>

#include <cstring>
#include <limits>

// ZEUS-AIR: the numbers behind the Zeus tab's "Spawn in the air as pilot" (DebugOverlay.cpp SpawnZeusAirAsPilot).
using namespace Poseidon::Dev;
using Catch::Approx;

TEST_CASE("Zeus air spawn: defaults put the jet 500 m above the cursor at 250 m/s", "[dev][zeus]")
{
    ZeusAirSpawnRequest r;
    r.groundX = 4000;
    r.groundY = 120;
    r.groundZ = 9000;
    r.camDirX = 0;
    r.camDirZ = 1;
    const ZeusAirSpawnPlan p = PlanZeusAirSpawn(r);
    CHECK(p.x == Approx(4000));
    CHECK(p.z == Approx(9000));
    CHECK(p.y == Approx(620)); // 500 m above the ground, not above sea level
    CHECK(p.speed == Approx(250));
    CHECK(p.headingDeg == Approx(0));
    CHECK(p.velX == Approx(0).margin(1e-4));
    CHECK(p.velZ == Approx(250));
}

TEST_CASE("Zeus air spawn: heading follows the camera, as a compass reads it", "[dev][zeus]")
{
    ZeusAirSpawnRequest r;
    r.camDirX = 1; // east
    r.camDirZ = 0;
    CHECK(PlanZeusAirSpawn(r).headingDeg == Approx(90));
    r.camDirX = 0; // south
    r.camDirZ = -1;
    CHECK(PlanZeusAirSpawn(r).headingDeg == Approx(180));
    r.camDirX = -0.3f; // west, a camera pitched down keeps a short horizontal forward
    r.camDirZ = 0;
    const ZeusAirSpawnPlan p = PlanZeusAirSpawn(r);
    CHECK(p.headingDeg == Approx(270));
    CHECK(p.dirX == Approx(-1)); // normalised
    CHECK(p.velX == Approx(-250));
}

TEST_CASE("Zeus air spawn: a camera looking straight down heads where its up points", "[dev][zeus]")
{
    ZeusAirSpawnRequest r;
    r.camDirX = 0;
    r.camDirZ = 0;
    r.camUpX = 0.7071f;
    r.camUpZ = 0.7071f;
    CHECK(PlanZeusAirSpawn(r).headingDeg == Approx(45));
    r.camUpX = 0;
    r.camUpZ = 0;
    CHECK(PlanZeusAirSpawn(r).headingDeg == Approx(0)); // nothing at all: north
}

TEST_CASE("Zeus air spawn: speed is capped at the aircraft's maxSpeed, altitude and speed are clamped", "[dev][zeus]")
{
    ZeusAirSpawnRequest r;
    r.maxSpeedMs = 1470.0f / 3.6f; // the F-16C: 250 m/s is under its top speed
    CHECK(PlanZeusAirSpawn(r).speed == Approx(250));
    r.maxSpeedMs = 200.0f; // the A-10
    CHECK(PlanZeusAirSpawn(r).speed == Approx(200));
    r.maxSpeedMs = 0; // unknown: no cap
    r.speed = 5000;
    CHECK(PlanZeusAirSpawn(r).speed == Approx(kZeusAirMaxSpeed));
    r.speed = std::numeric_limits<float>::quiet_NaN();
    CHECK(PlanZeusAirSpawn(r).speed == Approx(kZeusAirDefaultSpeed));

    r.groundY = 10;
    r.altitude = 1;
    CHECK(PlanZeusAirSpawn(r).y == Approx(10 + kZeusAirMinAltitude));
    r.altitude = 1e6f;
    CHECK(PlanZeusAirSpawn(r).y == Approx(10 + kZeusAirMaxAltitude));
    r.altitude = 1500;
    CHECK(PlanZeusAirSpawn(r).y == Approx(1510));
}

TEST_CASE("Zeus air spawn: OP_F16 falls back to the retail A10 without @OP_Jet", "[dev][zeus]")
{
    CHECK(std::strcmp(ZeusAirClassOrFallback("OP_F16", true, "A10"), "OP_F16") == 0);
    CHECK(std::strcmp(ZeusAirClassOrFallback("OP_F16", false, "A10"), "A10") == 0);
    CHECK(std::strcmp(ZeusAirClassOrFallback("OP_F16", false, nullptr), "OP_F16") == 0);
}
