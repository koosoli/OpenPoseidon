#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <Poseidon/World/Terrain/WaterBodies.hpp>
#include <Poseidon/World/Terrain/WaterZones.hpp>

using namespace Poseidon;

namespace
{
// A room: centre, half extents, water level inside.
WaterZone Room(float cx, float cy, float cz, float hx, float hy, float hz, float level = WaterZoneDry)
{
    WaterZone z;
    z.centreX = cx;
    z.centreY = cy;
    z.centreZ = cz;
    z.halfX = hx;
    z.halfY = hy;
    z.halfZ = hz;
    z.waterLevel = level;
    return z;
}

WaterBody Lake(float cx, float cz, float rx, float rz, float level)
{
    WaterBody b;
    b.kind = WaterBodyKind::Lake;
    b.centreX = cx;
    b.centreZ = cz;
    b.radiusX = rx;
    b.radiusZ = rz;
    b.level = level;
    return b;
}

constexpr float Sea = 0.0f;
} // namespace

TEST_CASE("A dry zone replaces the sea inside its box only", "[World][Terrain][Water][Zones]")
{
    WaterZoneRegistry zones;
    WaterBodyRegistry bodies;
    // A dock: floor at -5 m, ceiling at +5 m, 20 x 30 m, pool level 5.5 m under the sea.
    const uint32_t dock = zones.Add(Room(1000.0f, 0.0f, 2000.0f, 10.0f, 5.0f, 15.0f, -5.5f));
    REQUIRE(dock != 0);

    // Inside, 4 m under the waterline: the room's level, flat water.
    const LocalWater inside = LocalWaterAt(zones, bodies, 1000.0f, -4.0f, 2000.0f, Sea);
    REQUIRE(inside.zoneId == dock);
    REQUIRE(inside.level == Catch::Approx(-5.5f));
    REQUIRE(inside.waveScale == Catch::Approx(0.0f));
    // ... so a man standing there is above the water, not under it.
    REQUIRE(-4.0f > inside.level);

    // Beside the box at the same height: the sea.
    const LocalWater beside = LocalWaterAt(zones, bodies, 1011.0f, -4.0f, 2000.0f, Sea);
    REQUIRE(beside.zoneId == 0);
    REQUIRE(beside.level == Catch::Approx(Sea));
    REQUIRE(beside.waveScale == Catch::Approx(1.0f));
}

TEST_CASE("A diver below the zone and a gull above it are in the sea's world", "[World][Terrain][Water][Zones]")
{
    WaterZoneRegistry zones;
    WaterBodyRegistry bodies;
    zones.Add(Room(0.0f, 0.0f, 0.0f, 10.0f, 5.0f, 10.0f, -5.5f));
    // Under the floor (-5 m): same x/z, but outside the box -> sea level, i.e. under water.
    const LocalWater under = LocalWaterAt(zones, bodies, 0.0f, -12.0f, 0.0f, Sea);
    REQUIRE(under.zoneId == 0);
    REQUIRE(under.level == Catch::Approx(Sea));
    REQUIRE(-12.0f < under.level);
    // Over the ceiling (+5 m).
    const LocalWater over = LocalWaterAt(zones, bodies, 0.0f, 8.0f, 0.0f, Sea);
    REQUIRE(over.zoneId == 0);
    REQUIRE(over.level == Catch::Approx(Sea));
    // The faces themselves belong to the box.
    REQUIRE(LocalWaterAt(zones, bodies, 0.0f, -5.0f, 0.0f, Sea).zoneId != 0);
    REQUIRE(LocalWaterAt(zones, bodies, 10.0f, 5.0f, -10.0f, Sea).zoneId != 0);
}

TEST_CASE("The moon pool hands over to the sea without a gap", "[World][Terrain][Water][Zones]")
{
    // A swimmer going down the pool leaves the box through its floor. Just above the floor the
    // zone says "water at -5.5", just below it the sea says "water at 0": under water both times.
    WaterZoneRegistry zones;
    WaterBodyRegistry bodies;
    zones.Add(Room(0.0f, -2.0f, 0.0f, 10.0f, 4.0f, 10.0f, -5.5f)); // box from -6 to +2
    const float justInside = -5.9f;
    const float justOutside = -6.1f;
    REQUIRE(justInside < LocalWaterAt(zones, bodies, 0.0f, justInside, 0.0f, Sea).level);
    REQUIRE(justOutside < LocalWaterAt(zones, bodies, 0.0f, justOutside, 0.0f, Sea).level);
}

TEST_CASE("An unsealed zone floods: it is skipped", "[World][Terrain][Water][Zones]")
{
    WaterZoneRegistry zones;
    WaterBodyRegistry bodies;
    const uint32_t id = zones.Add(Room(0.0f, 0.0f, 0.0f, 10.0f, 5.0f, 10.0f));
    REQUIRE(LocalWaterAt(zones, bodies, 0.0f, -3.0f, 0.0f, Sea).level == Catch::Approx(WaterZoneDry));
    const uint32_t before = zones.Generation();
    REQUIRE(zones.SetSealed(id, false));
    REQUIRE(zones.Generation() != before);
    const LocalWater flooded = LocalWaterAt(zones, bodies, 0.0f, -3.0f, 0.0f, Sea);
    REQUIRE(flooded.zoneId == 0);
    REQUIRE(flooded.level == Catch::Approx(Sea));
    // Closing the door again makes it dry again; setting the same state twice changes nothing.
    REQUIRE(zones.SetSealed(id, true));
    const uint32_t sealedGen = zones.Generation();
    REQUIRE(zones.SetSealed(id, true));
    REQUIRE(zones.Generation() == sealedGen);
    REQUIRE(LocalWaterAt(zones, bodies, 0.0f, -3.0f, 0.0f, Sea).zoneId == id);
    REQUIRE_FALSE(zones.SetSealed(9999, false));
}

TEST_CASE("The water level in a zone is free", "[World][Terrain][Water][Zones]")
{
    WaterZoneRegistry zones;
    WaterBodyRegistry bodies;
    const uint32_t id = zones.Add(Room(0.0f, 0.0f, 0.0f, 10.0f, 5.0f, 10.0f));
    REQUIRE_FALSE(zones.FindById(id)->HasWater());
    // Half flooded, physically "wrong", and still what the query returns.
    REQUIRE(zones.SetWaterLevel(id, -1.0f));
    REQUIRE(zones.FindById(id)->HasWater());
    REQUIRE(LocalWaterAt(zones, bodies, 3.0f, -4.0f, 3.0f, Sea).level == Catch::Approx(-1.0f));
    // Higher than the sea outside.
    REQUIRE(zones.SetWaterLevel(id, 3.0f));
    REQUIRE(LocalWaterAt(zones, bodies, 3.0f, -4.0f, 3.0f, Sea).level == Catch::Approx(3.0f));
}

TEST_CASE("Nested zones resolve to the smaller one, deterministically", "[World][Terrain][Water][Zones]")
{
    WaterZoneRegistry zones;
    WaterBodyRegistry bodies;
    const uint32_t hangar = zones.Add(Room(0.0f, 0.0f, 0.0f, 50.0f, 10.0f, 50.0f, -8.0f));
    const uint32_t airlock = zones.Add(Room(20.0f, -5.0f, 20.0f, 3.0f, 2.0f, 3.0f, -6.0f));
    REQUIRE(LocalWaterAt(zones, bodies, 20.0f, -5.0f, 20.0f, Sea).zoneId == airlock);
    REQUIRE(LocalWaterAt(zones, bodies, 20.0f, -5.0f, 20.0f, Sea).level == Catch::Approx(-6.0f));
    REQUIRE(LocalWaterAt(zones, bodies, -20.0f, -5.0f, 0.0f, Sea).zoneId == hangar);
    // The flooded airlock gives its volume back to the hangar around it.
    REQUIRE(zones.SetSealed(airlock, false));
    REQUIRE(LocalWaterAt(zones, bodies, 20.0f, -5.0f, 20.0f, Sea).zoneId == hangar);

    // Equal volumes: the lower id wins, whichever order they were registered in.
    WaterZoneRegistry tie;
    const uint32_t first = tie.Add(Room(0.0f, 0.0f, 0.0f, 5.0f, 5.0f, 5.0f, -1.0f));
    const uint32_t second = tie.Add(Room(1.0f, 0.0f, 0.0f, 5.0f, 5.0f, 5.0f, -2.0f));
    REQUIRE(first < second);
    REQUIRE(tie.Find(0.5f, 0.0f, 0.0f)->id == first);
}

TEST_CASE("A rotated zone is tested in its own frame", "[World][Terrain][Water][Zones]")
{
    WaterZoneRegistry zones;
    // 40 m long, 4 m wide, turned 90 degrees: long along world z.
    WaterZone corridor = Room(0.0f, 0.0f, 0.0f, 20.0f, 2.0f, 2.0f);
    corridor.rotation = 1.57079633f;
    zones.Add(corridor);
    REQUIRE(zones.Find(0.0f, 0.0f, 18.0f) != nullptr);
    REQUIRE(zones.Find(18.0f, 0.0f, 0.0f) == nullptr);
    REQUIRE(zones.Find(1.5f, 0.0f, -19.0f) != nullptr);
    REQUIRE(zones.Find(2.5f, 0.0f, 0.0f) == nullptr);
}

TEST_CASE("Zones outrank lakes, lakes outrank the sea", "[World][Terrain][Water][Zones]")
{
    WaterZoneRegistry zones;
    WaterBodyRegistry bodies;
    const uint32_t lake = bodies.Add(Lake(0.0f, 0.0f, 100.0f, 100.0f, 45.0f));
    const uint32_t bunker = zones.Add(Room(0.0f, 40.0f, 0.0f, 5.0f, 3.0f, 5.0f)); // on the lake bed
    const LocalWater inBunker = LocalWaterAt(zones, bodies, 0.0f, 40.0f, 0.0f, Sea);
    REQUIRE(inBunker.zoneId == bunker);
    REQUIRE(inBunker.bodyId == 0);
    REQUIRE(inBunker.level == Catch::Approx(WaterZoneDry));
    const LocalWater inLake = LocalWaterAt(zones, bodies, 30.0f, 40.0f, 0.0f, Sea);
    REQUIRE(inLake.zoneId == 0);
    REQUIRE(inLake.bodyId == lake);
    REQUIRE(inLake.level == Catch::Approx(45.0f));
    REQUIRE(inLake.waveScale == Catch::Approx(0.08f));
    REQUIRE(LocalWaterAt(zones, bodies, 500.0f, 40.0f, 0.0f, Sea).level == Catch::Approx(Sea));
}

TEST_CASE("Without zones the query is the old lookup", "[World][Terrain][Water][Zones]")
{
    // The contract every converted call site relies on: no zone -> exactly the value the site
    // computed before (the body's level and wave scale, else the caller's sea level).
    WaterZoneRegistry zones;
    WaterBodyRegistry bodies;
    bodies.Add(Lake(0.0f, 0.0f, 50.0f, 50.0f, 12.0f));
    for (const float y : {-200.0f, -4.0f, 0.0f, 11.9f, 300.0f})
    {
        const LocalWater sea = LocalWaterAt(zones, bodies, 900.0f, y, 900.0f, 0.37f);
        REQUIRE(sea.level == 0.37f);
        REQUIRE(sea.waveScale == 1.0f);
        const LocalWater lake = LocalWaterAt(zones, bodies, 10.0f, y, 10.0f, 0.37f);
        REQUIRE(lake.level == 12.0f);
        REQUIRE(lake.waveScale == 0.08f);
    }
}

TEST_CASE("The switch turns the process-wide zones off", "[World][Terrain][Water][Zones]")
{
    WaterZoneRegistry& zones = GetWaterZones();
    zones.Clear();
    const uint32_t id = zones.Add(Room(7000.0f, 0.0f, 7000.0f, 10.0f, 5.0f, 10.0f, -5.5f));
    SetWaterZonesEnabled(false);
    REQUIRE(LocalWaterAt(7000.0f, -3.0f, 7000.0f, Sea).zoneId == 0);
    REQUIRE(LocalWaterAt(7000.0f, -3.0f, 7000.0f, Sea).level == Catch::Approx(Sea));
    float level = 123.0f;
    REQUIRE_FALSE(ZoneWaterAt(7000.0f, -3.0f, 7000.0f, level));
    REQUIRE(level == 123.0f); // untouched when there is no zone to answer
    SetWaterZonesEnabled(true);
    REQUIRE(LocalWaterAt(7000.0f, -3.0f, 7000.0f, Sea).zoneId == id);
    REQUIRE(LocalWaterAt(7000.0f, -3.0f, 7000.0f, Sea).level == Catch::Approx(-5.5f));
    REQUIRE(ZoneWaterAt(7000.0f, -3.0f, 7000.0f, level));
    REQUIRE(level == Catch::Approx(-5.5f));
    // under the box: the sea again
    REQUIRE_FALSE(ZoneWaterAt(7000.0f, -9.0f, 7000.0f, level));
    SetWaterZonesEnabled(false);
    zones.Clear();
}

TEST_CASE("The registry is bounded and rejects boxes without volume", "[World][Terrain][Water][Zones]")
{
    WaterZoneRegistry zones;
    REQUIRE(zones.Add(Room(0.0f, 0.0f, 0.0f, 0.0f, 5.0f, 5.0f)) == 0);
    REQUIRE(zones.Add(Room(0.0f, 0.0f, 0.0f, 5.0f, -1.0f, 5.0f)) == 0);
    REQUIRE(zones.Empty());
    REQUIRE(zones.Generation() == 0);
    for (int i = 0; i < WaterZoneRegistry::MaxZones; i++)
    {
        REQUIRE(zones.Add(Room(100.0f * i, 0.0f, 0.0f, 5.0f, 5.0f, 5.0f)) != 0);
    }
    REQUIRE(zones.Add(Room(-500.0f, 0.0f, 0.0f, 5.0f, 5.0f, 5.0f)) == 0);
    // Removing frees a slot; ids are not reused.
    const uint32_t last = zones.Zones().back().id;
    REQUIRE(zones.Remove(last));
    const uint32_t fresh = zones.Add(Room(-500.0f, 0.0f, 0.0f, 5.0f, 5.0f, 5.0f));
    REQUIRE(fresh > last);
    REQUIRE_FALSE(zones.Remove(last));
    zones.Clear();
    REQUIRE(zones.Find(0.0f, 0.0f, 0.0f) == nullptr);
}

TEST_CASE("Zones of one group flood, seal and level together", "[World][Terrain][Water][Zones]")
{
    // the Deep Sea Dock: a hall with a pool, the corridor out of it, the lift hall behind
    WaterZoneRegistry zones;
    WaterZone hall = Room(0.0f, -7.0f, 0.0f, 9.0f, 10.0f, 9.0f, -5.75f);
    hall.group = 1;
    WaterZone corridor = Room(0.0f, -2.5f, 15.0f, 3.0f, 1.7f, 5.0f); // dry by itself
    corridor.group = 1;
    WaterZone loner = Room(100.0f, -2.5f, 0.0f, 3.0f, 3.0f, 3.0f);
    const uint32_t h = zones.Add(hall);
    const uint32_t c = zones.Add(corridor);
    const uint32_t l = zones.Add(loner);
    // joining the group did not give the dry corridor the pool's water
    REQUIRE(zones.FindById(c)->waterLevel == WaterZoneDry);
    // flooding the hall floods the corridor too, the other room stays dry
    REQUIRE(zones.SetSealed(h, false));
    REQUIRE_FALSE(zones.FindById(c)->sealed);
    REQUIRE(zones.FindById(l)->sealed);
    REQUIRE(zones.Find(0.0f, -2.5f, 15.0f) == nullptr); // the corridor is the sea now
    // sealing it from the corridor's side closes the hall as well
    REQUIRE(zones.SetSealed(c, true));
    REQUIRE(zones.FindById(h)->sealed);
    // one level for the whole space
    REQUIRE(zones.SetWaterLevel(c, -3.0f));
    REQUIRE(zones.FindById(h)->waterLevel == Catch::Approx(-3.0f));
    REQUIRE(zones.FindById(l)->waterLevel == WaterZoneDry);
    // a zone put into the group later takes over its sealed state, not its level; leaving it, it acts alone
    REQUIRE(zones.SetSealed(h, false));
    REQUIRE(zones.SetGroup(l, 1));
    REQUIRE_FALSE(zones.FindById(l)->sealed);
    REQUIRE(zones.FindById(l)->waterLevel == WaterZoneDry);
    REQUIRE(zones.SetSealed(h, true));
    REQUIRE(zones.SetGroup(l, 0));
    REQUIRE(zones.SetWaterLevel(l, WaterZoneDry));
    REQUIRE(zones.FindById(h)->waterLevel == Catch::Approx(-3.0f));
    REQUIRE_FALSE(zones.SetGroup(999, 1));
}

TEST_CASE("InsideAnyWaterZone sees flooded rooms too", "[World][Terrain][Water][Zones]")
{
    WaterZoneRegistry& zones = GetWaterZones();
    zones.Clear();
    const uint32_t id = zones.Add(Room(8000.0f, 0.0f, 8000.0f, 5.0f, 5.0f, 5.0f));
    SetWaterZonesEnabled(true);
    REQUIRE(InsideAnyWaterZone(8000.0f, 0.0f, 8000.0f));
    zones.SetSealed(id, false);
    REQUIRE(InsideAnyWaterZone(8000.0f, 0.0f, 8000.0f)); // a flooded room still has its floor
    REQUIRE_FALSE(InsideAnyWaterZone(8000.0f, -6.0f, 8000.0f));
    SetWaterZonesEnabled(false);
    REQUIRE_FALSE(InsideAnyWaterZone(8000.0f, 0.0f, 8000.0f));
    zones.Clear();
}
