#pragma once

#include <cstdint>
#include <vector>

namespace Poseidon
{

class WaterBodyRegistry;

// WASSER-ZONEN (MrDudeX, 2026-12-02) -- volumes that keep the sea out ("dry zones").
//
// The sea is one tidal plane (Landscape::GetSeaLevel) and a registered lake or river replaces it
// over an area (WaterBodies.hpp). Both are 2D: whatever lies below the plane at an (x, z) is under
// water. A closed room below the waterline -- a dock inside a sea platform, a submarine's hull, a
// caisson -- is therefore flooded to the ceiling, although the air shut in it would keep the sea
// out (a diving bell: an opening at the bottom lets water in only until the air pressure holds).
//
// A WaterZone is the 3D exception: an oriented box, and inside it the water stands at the zone's
// own level instead of the sea's. The level is authored, not simulated: it may be anywhere (a moon
// pool a little below the floor, a half flooded room, or below the box = completely dry).
//
//   - Inside a SEALED zone: water level = zone.waterLevel, waves = zone.waveScale (0 by default).
//   - Outside every zone -- beside it, above it and BELOW it -- nothing changes: a diver under the
//     box is in the sea. That is why the query takes the point's height, which GetSeaLevel() and
//     WaterBody lookups (x, z only) cannot express.
//   - An unsealed zone (a door below the waterline stands open) is ignored: the room is flooded
//     like everything else. Flooding over time is a later step; today it is on or off.
//   - Zones of one group are one space: sealing, flooding and the level act on all of them.
//   - Overlaps resolve deterministically, like the bodies: the smaller volume wins, ties by
//     lower id -- an airlock inside a hangar is the airlock.
//
// Ownership as in WaterBodies: the simulation owns the registry, rendering reads it. Queries are
// plain arithmetic, so they work headless. With no zone registered (every stock world) a lookup
// is one empty-vector check.
//
// SWITCH: POSEIDON_WATER_ZONES=1 turns the zones on. Without it LocalWaterAt returns exactly what
// the callers computed before (the body's level, else the sea), whatever is registered.

// "No water in here at all": a level below any world.
constexpr float WaterZoneDry = -1.0e9f;

struct WaterZone
{
    uint32_t id = 0;
    // Oriented box: centre, half extents along its local axes, yaw of the local x axis in the
    // world xz plane (radians; 0 = world +x). The box does not tilt: local y is world up.
    float centreX = 0.0f;
    float centreY = 0.0f;
    float centreZ = 0.0f;
    float halfX = 1.0f;
    float halfY = 1.0f;
    float halfZ = 1.0f;
    float rotation = 0.0f;
    // Absolute height of the water inside the box. WaterZoneDry (or anything below the box's
    // floor) = dry. Above the box's ceiling = the whole box is under water.
    float waterLevel = WaterZoneDry;
    // The room keeps the sea out. False = flooded (the zone is skipped).
    bool sealed = true;
    // Amplitude scale of the CPU wave predictor inside (1 = ocean). A pool indoors is flat.
    float waveScale = 0.0f;
    // Rooms that are one space (a hall, the corridor out of it, the lift hall behind): zones of the
    // same group > 0 are flooded and sealed together, and a level set for one is set for all --
    // water does not stop in a doorway. Each keeps its own level until then.
    // 0 = on its own. (Interim, owner 2026-12-03: openings with a flow between rooms come later.)
    uint32_t group = 0;

    float MinY() const { return centreY - halfY; }
    float MaxY() const { return centreY + halfY; }
    float Volume() const;
    // World -> the box's local frame (unrotated, centred); y is not needed, the box is upright.
    void ToLocal(float x, float z, float& lx, float& lz) const;
    bool Contains(float x, float y, float z) const;
    // Is there water standing in the box (the level reaches above its floor)?
    bool HasWater() const { return waterLevel > MinY(); }
};

class WaterZoneRegistry
{
  public:
    // Upper bound on registered zones. Lookups are linear; the cap keeps a script that spawns
    // zones in a loop from turning every water query into a scan of thousands of boxes.
    static constexpr int MaxZones = 64;

    // Returns the assigned id, or 0 when the registry is full or the box is degenerate. A zone
    // added to an existing group takes over that group's sealed state (not its level).
    // Ids are never reused within a generation.
    uint32_t Add(WaterZone zone);
    bool Remove(uint32_t id);
    void Clear();
    // Both act on the zone's whole group (WaterZone::group), or on the zone alone when it has none.
    bool SetSealed(uint32_t id, bool sealed);
    bool SetWaterLevel(uint32_t id, float level);
    // Puts the zone in a group (0 = none). Joining a group takes over its sealed state; the room keeps
    // its own level (a pool in one room, a dry pit in the next) until a level is set for the group.
    bool SetGroup(uint32_t id, uint32_t group);
    // Bumps on every mutation; consumers that cache per-zone resources compare it.
    uint32_t Generation() const { return _generation; }
    const std::vector<WaterZone>& Zones() const { return _zones; }
    bool Empty() const { return _zones.empty(); }
    // The sealed zone containing the point, or nullptr. Smallest volume wins, then lowest id.
    const WaterZone* Find(float x, float y, float z) const;
    const WaterZone* FindById(uint32_t id) const;

  private:
    std::vector<WaterZone> _zones;
    uint32_t _nextId = 1;
    uint32_t _generation = 0;
};

// Process-wide registry (one world at a time). Cleared by the world on map change.
WaterZoneRegistry& GetWaterZones();

// The switch (POSEIDON_WATER_ZONES=1). Read once; the override is for unit tests and the dev panel.
bool WaterZonesEnabled();
void SetWaterZonesEnabled(bool enabled);

// The water a point lives in.
struct LocalWater
{
    float level = 0.0f;     // mean surface height that applies to the point (before waves)
    float waveScale = 1.0f; // amplitude scale for the CPU wave predictor there
    uint32_t zoneId = 0;    // the dry zone that decided it, 0 = none
    uint32_t bodyId = 0;    // the lake / river that decided it, 0 = none (the sea, or a zone)
};

// The 3D water query: which mean water level applies at (x, y, z)?
//   1. a sealed dry zone containing the point  -> its level and wave scale;
//   2. else a registered lake / river over (x, z) -> its surface there and wave scale;
//   3. else the sea: `seaLevel` (the caller's GetSeaLevel() / SeaLevelAt(x, z)), wave scale 1.
// Pure arithmetic on the two registries: no Landscape, usable in unit tests.
LocalWater LocalWaterAt(const WaterZoneRegistry& zones, const WaterBodyRegistry& bodies, float x, float y, float z,
                        float seaLevel);
// The same on the process-wide registries, honouring the switch.
LocalWater LocalWaterAt(float x, float y, float z, float seaLevel);
// Is the point inside a sealed dry zone (and the switch on)? Then `level` is the zone's water
// level. For callers that only need to replace the sea where a zone is.
bool ZoneWaterAt(float x, float y, float z, float& level);
// Is the point inside any zone's box, sealed or flooded (and the switch on)? There the ground under
// a man is a building's floor, not the terrain: the sea bed lies far below the room.
bool InsideAnyWaterZone(float x, float y, float z);

} // namespace Poseidon
