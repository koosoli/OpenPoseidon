#include <Poseidon/World/Terrain/WaterZones.hpp>

#include <Poseidon/World/Terrain/WaterBodies.hpp>

#include <algorithm>
#include <cmath>
#include <cstdlib>

namespace Poseidon
{

float WaterZone::Volume() const
{
    return 8.0f * std::max(halfX, 0.0f) * std::max(halfY, 0.0f) * std::max(halfZ, 0.0f);
}

void WaterZone::ToLocal(float x, float z, float& lx, float& lz) const
{
    const float dx = x - centreX, dz = z - centreZ;
    const float c = std::cos(rotation), s = std::sin(rotation);
    lx = c * dx + s * dz;
    lz = -s * dx + c * dz;
}

bool WaterZone::Contains(float x, float y, float z) const
{
    if (halfX <= 0.0f || halfY <= 0.0f || halfZ <= 0.0f)
    {
        return false;
    }
    // Height first: it is the cheap test, and the one that tells a diver under the box from a
    // man inside it.
    if (y < MinY() || y > MaxY())
    {
        return false;
    }
    float lx, lz;
    ToLocal(x, z, lx, lz);
    return std::fabs(lx) <= halfX && std::fabs(lz) <= halfZ;
}

uint32_t WaterZoneRegistry::Add(WaterZone zone)
{
    if (static_cast<int>(_zones.size()) >= MaxZones)
    {
        return 0;
    }
    if (!(zone.halfX > 0.0f) || !(zone.halfY > 0.0f) || !(zone.halfZ > 0.0f))
    {
        return 0; // also rejects NaN extents
    }
    if (zone.group != 0)
    {
        // one space: a room added to a group is flooded or sealed with it. It keeps its own level
        // (a pool in the hall, the lift pit behind it dry) until a level is set for the group.
        for (const WaterZone& member : _zones)
        {
            if (member.group == zone.group)
            {
                zone.sealed = member.sealed;
                break;
            }
        }
    }
    zone.id = _nextId++;
    _zones.push_back(zone);
    ++_generation;
    return zone.id;
}

bool WaterZoneRegistry::Remove(uint32_t id)
{
    const auto it = std::find_if(_zones.begin(), _zones.end(), [id](const WaterZone& z) { return z.id == id; });
    if (it == _zones.end())
    {
        return false;
    }
    _zones.erase(it);
    ++_generation;
    return true;
}

void WaterZoneRegistry::Clear()
{
    if (!_zones.empty())
    {
        ++_generation;
    }
    _zones.clear();
}

bool WaterZoneRegistry::SetSealed(uint32_t id, bool sealed)
{
    const WaterZone* target = FindById(id);
    if (target == nullptr)
    {
        return false;
    }
    const uint32_t group = target->group;
    for (WaterZone& zone : _zones)
    {
        if ((zone.id == id || (group != 0 && zone.group == group)) && zone.sealed != sealed)
        {
            zone.sealed = sealed;
            ++_generation;
        }
    }
    return true;
}

bool WaterZoneRegistry::SetWaterLevel(uint32_t id, float level)
{
    const WaterZone* target = FindById(id);
    if (target == nullptr)
    {
        return false;
    }
    const uint32_t group = target->group;
    for (WaterZone& zone : _zones)
    {
        if ((zone.id == id || (group != 0 && zone.group == group)) && zone.waterLevel != level)
        {
            zone.waterLevel = level;
            ++_generation;
        }
    }
    return true;
}

bool WaterZoneRegistry::SetGroup(uint32_t id, uint32_t group)
{
    WaterZone* self = nullptr;
    const WaterZone* member = nullptr;
    for (WaterZone& zone : _zones)
    {
        if (zone.id == id)
        {
            self = &zone;
        }
        else if (group != 0 && zone.group == group && member == nullptr)
        {
            member = &zone;
        }
    }
    if (self == nullptr)
    {
        return false;
    }
    self->group = group;
    if (member != nullptr)
    {
        self->sealed = member->sealed;
    }
    ++_generation;
    return true;
}

const WaterZone* WaterZoneRegistry::Find(float x, float y, float z) const
{
    const WaterZone* best = nullptr;
    for (const WaterZone& zone : _zones)
    {
        if (!zone.sealed || !zone.Contains(x, y, z))
        {
            continue;
        }
        if (best == nullptr || zone.Volume() < best->Volume() ||
            (zone.Volume() == best->Volume() && zone.id < best->id))
        {
            best = &zone;
        }
    }
    return best;
}

const WaterZone* WaterZoneRegistry::FindById(uint32_t id) const
{
    for (const WaterZone& zone : _zones)
    {
        if (zone.id == id)
        {
            return &zone;
        }
    }
    return nullptr;
}

WaterZoneRegistry& GetWaterZones()
{
    static WaterZoneRegistry registry;
    return registry;
}

namespace
{
// -1 = not read yet, 0 = off, 1 = on
int g_waterZonesEnabled = -1;
} // namespace

bool WaterZonesEnabled()
{
    if (g_waterZonesEnabled < 0)
    {
        const char* v = std::getenv("POSEIDON_WATER_ZONES");
        g_waterZonesEnabled = (v != nullptr && v[0] == '1') ? 1 : 0;
    }
    return g_waterZonesEnabled == 1;
}

void SetWaterZonesEnabled(bool enabled)
{
    g_waterZonesEnabled = enabled ? 1 : 0;
}

LocalWater LocalWaterAt(const WaterZoneRegistry& zones, const WaterBodyRegistry& bodies, float x, float y, float z,
                        float seaLevel)
{
    LocalWater out;
    if (const WaterZone* zone = zones.Find(x, y, z))
    {
        out.level = zone->waterLevel;
        out.waveScale = zone->waveScale;
        out.zoneId = zone->id;
        return out;
    }
    if (const WaterBody* body = bodies.Find(x, z))
    {
        out.level = body->SurfaceLevelAt(x, z);
        out.waveScale = body->waveScale;
        out.bodyId = body->id;
        return out;
    }
    out.level = seaLevel;
    out.waveScale = 1.0f;
    return out;
}

LocalWater LocalWaterAt(float x, float y, float z, float seaLevel)
{
    static const WaterZoneRegistry noZones;
    return LocalWaterAt(WaterZonesEnabled() ? GetWaterZones() : noZones, GetWaterBodies(), x, y, z, seaLevel);
}

bool ZoneWaterAt(float x, float y, float z, float& level)
{
    if (!WaterZonesEnabled())
    {
        return false;
    }
    const WaterZone* zone = GetWaterZones().Find(x, y, z);
    if (zone == nullptr)
    {
        return false;
    }
    level = zone->waterLevel;
    return true;
}

bool InsideAnyWaterZone(float x, float y, float z)
{
    if (!WaterZonesEnabled())
    {
        return false;
    }
    for (const WaterZone& zone : GetWaterZones().Zones())
    {
        if (zone.Contains(x, y, z))
        {
            return true;
        }
    }
    return false;
}

} // namespace Poseidon
