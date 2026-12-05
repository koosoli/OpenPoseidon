// SPDX-License-Identifier: GPL-3.0-or-later
// WASSER-ZONEN (MrDudeX, 2026-12-02) script commands: dry zones (WaterZones.hpp) for missions and addons.
// A zone is a box that keeps the sea out: inside it the water stands at the zone's own level.
// Positions follow the script convention [x, y, heightASL] (y = north); sizes are HALF extents.
//
//   addWaterZone [centre, halfSize, dir, level, group] -> id (0 = refused: no volume, or 64 zones exist)
//       centre   [x, y, zASL]             the box's centre
//       halfSize [halfX, halfY, halfZ]    half width (along the box's right), half length (along its
//                                         front), half height
//       dir      degrees, like getDir     the direction the box's front (its y axis) points to
//       level    zASL of the water inside; left out (or not a number) = completely dry
//       group    optional, > 0: rooms that are one space (flooded, sealed and levelled together);
//                a zone joining a group takes over the group's state
//   removeWaterZone id                    -> true if it existed; removeWaterZone -1 removes all
//   id setWaterZoneLevel level            a new water level (ASL)
//   id setWaterZoneSealed bool            false = the room floods (the sea inside again), true = dry again
//   id setWaterZoneGroup group            puts the zone in a group (0 = on its own)
//   (setWaterZoneLevel and setWaterZoneSealed act on the zone's whole group)
//   waterZones                            -> [[id, centre, halfSize, dir, level, sealed, group], ...]
//   waterZonesEnabled                     -> is the engine switch on (POSEIDON_WATER_ZONES=1)?
//
// The zones belong to the mission: they are cleared with the craters when a mission starts or restarts.
// They are not saved and not sent over the network yet: a mission creates them in its init on every machine.

#include <Poseidon/Game/Commands/GameStateExtCommon.hpp>

#include <Poseidon/World/Terrain/WaterZones.hpp>

#include <cmath>

using namespace Poseidon;

namespace
{
constexpr float DegToRad = 0.017453292519943295f;

// [a, b, c] of numbers -> three finite floats
bool Triple(GameValuePar v, float& a, float& b, float& c)
{
    if (v.GetType() != GameArray)
    {
        return false;
    }
    const GameArrayType& arr = v;
    if (arr.Size() < 3 || arr[0].GetType() != GameScalar || arr[1].GetType() != GameScalar ||
        arr[2].GetType() != GameScalar)
    {
        return false;
    }
    a = static_cast<float>(arr[0]);
    b = static_cast<float>(arr[1]);
    c = static_cast<float>(arr[2]);
    return std::isfinite(a) && std::isfinite(b) && std::isfinite(c);
}

uint32_t ZoneId(GameValuePar v)
{
    const float n = static_cast<float>(v);
    return std::isfinite(n) && n >= 1.0f ? static_cast<uint32_t>(n) : 0;
}

GameValue Triple(const GameState* state, float a, float b, float c)
{
    GameValue result = state->CreateGameValue(GameArray);
    GameArrayType& arr = result;
    arr.Add(GameValue(a));
    arr.Add(GameValue(b));
    arr.Add(GameValue(c));
    return result;
}
} // namespace

GameValue WaterZoneAdd(const GameState*, GameValuePar oper1)
{
    const GameArrayType& args = oper1;
    WaterZone zone;
    float cx, cy, cz, hx, hy, hz;
    if (args.Size() < 2 || !Triple(args[0], cx, cy, cz) || !Triple(args[1], hx, hy, hz))
    {
        return GameValue(0.0f);
    }
    // script [x, y(north), z(up)] -> world x, z, y
    zone.centreX = cx;
    zone.centreZ = cy;
    zone.centreY = cz;
    zone.halfX = hx;
    zone.halfZ = hy;
    zone.halfY = hz;
    // getDir runs clockwise from north; the zone's rotation is the yaw of its right (x) axis from world +x
    const float dir = args.Size() >= 3 && args[2].GetType() == GameScalar ? static_cast<float>(args[2]) : 0.0f;
    zone.rotation = std::isfinite(dir) ? -dir * DegToRad : 0.0f;
    const float level = args.Size() >= 4 && args[3].GetType() == GameScalar ? static_cast<float>(args[3]) : WaterZoneDry;
    zone.waterLevel = std::isfinite(level) ? level : WaterZoneDry;
    const float group = args.Size() >= 5 && args[4].GetType() == GameScalar ? static_cast<float>(args[4]) : 0.0f;
    zone.group = std::isfinite(group) && group >= 1.0f ? static_cast<uint32_t>(group) : 0;
    return GameValue(static_cast<float>(GetWaterZones().Add(zone)));
}

GameValue WaterZoneRemove(const GameState*, GameValuePar oper1)
{
    const float n = static_cast<float>(oper1);
    if (n == -1.0f)
    {
        const bool any = !GetWaterZones().Empty();
        GetWaterZones().Clear();
        return GameValue(any);
    }
    return GameValue(GetWaterZones().Remove(ZoneId(oper1)));
}

GameValue WaterZoneSetLevel(const GameState*, GameValuePar oper1, GameValuePar oper2)
{
    const float level = static_cast<float>(oper2);
    GetWaterZones().SetWaterLevel(ZoneId(oper1), std::isfinite(level) ? level : WaterZoneDry);
    return NOTHING;
}

GameValue WaterZoneSetSealed(const GameState*, GameValuePar oper1, GameValuePar oper2)
{
    GetWaterZones().SetSealed(ZoneId(oper1), (bool)oper2);
    return NOTHING;
}

GameValue WaterZoneSetGroup(const GameState*, GameValuePar oper1, GameValuePar oper2)
{
    const float group = static_cast<float>(oper2);
    GetWaterZones().SetGroup(ZoneId(oper1), std::isfinite(group) && group >= 1.0f ? static_cast<uint32_t>(group) : 0);
    return NOTHING;
}

GameValue WaterZoneList(const GameState* state)
{
    GameValue result = state->CreateGameValue(GameArray);
    GameArrayType& list = result;
    for (const WaterZone& zone : GetWaterZones().Zones())
    {
        GameValue entry = state->CreateGameValue(GameArray);
        GameArrayType& e = entry;
        e.Add(GameValue(static_cast<float>(zone.id)));
        e.Add(Triple(state, zone.centreX, zone.centreZ, zone.centreY));
        e.Add(Triple(state, zone.halfX, zone.halfZ, zone.halfY));
        e.Add(GameValue(-zone.rotation / DegToRad));
        e.Add(GameValue(zone.waterLevel));
        e.Add(GameValue(zone.sealed));
        e.Add(GameValue(static_cast<float>(zone.group)));
        list.Add(entry);
    }
    return result;
}

GameValue WaterZonesEnabledCmd(const GameState*)
{
    return GameValue(WaterZonesEnabled());
}
