// MrDudeX-Ai-Path: AIUnit paths through linked buildings (tunnel pieces, bunker systems) and out of / into buildings
// whose exits all lie under the terrain. The search itself is in AI/Path/HouseLink.cpp; this file turns its result into
// the unit's operative path. Switched off with POSEIDON_AI_HOUSE_LINK=0 (the CWR-CE behaviour).

#include <Poseidon/AI/AI.hpp>
#include <Poseidon/AI/Path/HouseLink.hpp>
#include <Poseidon/Core/Global.hpp>
#include <Poseidon/World/Entities/Vehicles/House.hpp>
#include <Poseidon/World/Terrain/Landscape.hpp>
#include <Poseidon/Foundation/Framework/Log.hpp>

#include <vector>

namespace Poseidon
{

namespace
{

// Appends steps to path, the first one dropped when it is where the path already ends.
void AppendHouseSteps(Path& path, const std::vector<HouseLinkStep>& steps, float combatHeight, float minCost,
                      float& cost)
{
    for (const HouseLinkStep& s : steps)
    {
        Vector3 p = s.pos;
        p[1] += combatHeight;
        const int n = path.Size();
        if (n > 0)
        {
            const float d = p.Distance(path[n - 1]._pos);
            if (d < 0.1f)
            {
                continue;
            }
            cost += s.house->GetBType()->GetCoefInside() * d * minCost;
        }
        OperInfoResult& info = path.Append();
        info._pos = p;
        info._cost = cost;
        info._house = const_cast<Object*>(s.house->GetObject());
        info._index = s.index;
    }
}

// The path starts where the man stands, not at the house point nearest to him: the path pilot measures his distance
// from the path in X/Z and replans every frame once that exceeds twice his precision (lauf5: 1.4 m beside the ramp).
void StartAtUnit(Path& path, Vector3Val from, const HouseLinkStep& first)
{
    OperInfoResult& info = path.Append();
    info._pos = from;
    info._cost = 0;
    info._house = const_cast<Object*>(first.house->GetObject());
    info._index = first.index;
}

} // namespace

bool AIUnit::CreateLinkedHousePath(Vector3Val from, Vector3Val pos, const IPaths* fromBuilding,
                                   const IPaths* toBuilding)
{
    if (!HouseLink::Enabled() || !IsFreeSoldier() || (!fromBuilding && !toBuilding))
    {
        return false;
    }
    EntityAI* veh = GetVehicle();
    const float combatHeight = veh->GetCombatHeight();
    const float minCost = veh->GetType()->GetMinCost();

    Vector3 dummy;
    const int fromIndex = fromBuilding ? fromBuilding->FindNearestPoint(from - Vector3(0, combatHeight, 0), dummy) : -1;
    const int toIndex = !toBuilding ? -1
                        : _house    ? toBuilding->GetPos(_housePos)
                                    : toBuilding->FindNearestPoint(pos, dummy);
    if ((fromBuilding && fromIndex < 0) || (toBuilding && toIndex < 0))
    {
        return false;
    }

    // 1. from one building into another one it is linked to: the whole way inside
    std::vector<HouseLinkStep> steps;
    if (fromBuilding && toBuilding && fromBuilding != toBuilding &&
        HouseLink::Search(fromBuilding, fromIndex, toBuilding, toIndex, steps) && steps.size() >= 2)
    {
        _path.SetSearchTime(Glob.time);
        _path.Resize(0);
        float cost = 0;
        StartAtUnit(_path, from, steps.front());
        AppendHouseSteps(_path, steps, combatHeight, minCost, cost);
        if (_path.Size() < 2)
        {
            return false;
        }
        _path.SetOperIndex(1);
        _path.SetMaxIndex(_path.Size());
        _path.SetOnRoad(false);
        if (HouseLink::LogPaths())
        {
            LOG_INFO(AI, "HouseLink {}: inside {} points, {} -> {}", (const char*)GetDebugName(), _path.Size(),
                     (const char*)fromBuilding->GetObject()->GetDebugName(),
                     (const char*)toBuilding->GetObject()->GetDebugName());
        }
        return true;
    }

    // 2. a side whose building has no exit on the surface leaves / enters through a linked building that has one
    std::vector<HouseLinkStep> prefix, suffix;
    const IPaths* midFrom = fromBuilding;
    const IPaths* midTo = toBuilding;
    Vector3 midFromPos = from;
    Vector3 midToPos = pos;
    if (fromBuilding && !HouseLink::HasSurfaceExit(fromBuilding))
    {
        const IPaths* house = nullptr;
        int exit = -1;
        Vector3 exitPos;
        if (!HouseLink::FindLinkedSurfaceExit(fromBuilding, pos, house, exit, exitPos) ||
            !HouseLink::Search(fromBuilding, fromIndex, house, exit, prefix))
        {
            return false;
        }
        midFrom = house;
        midFromPos = exitPos + Vector3(0, combatHeight, 0);
    }
    if (toBuilding && !HouseLink::HasSurfaceExit(toBuilding))
    {
        const IPaths* house = nullptr;
        int exit = -1;
        Vector3 exitPos;
        if (!HouseLink::FindLinkedSurfaceExit(toBuilding, midFromPos, house, exit, exitPos) ||
            !HouseLink::Search(house, exit, toBuilding, toIndex, suffix))
        {
            return false;
        }
        midTo = house;
        midToPos = exitPos;
    }
    if (prefix.empty() && suffix.empty())
    {
        return false; // nothing buried on either side: the old search does it
    }

    _path.SetSearchTime(Glob.time);
    if (midFrom && midFrom == midTo)
    {
        // both sides come out in the same building
        const int a = prefix.empty() ? fromIndex : prefix.back().index;
        const int b = suffix.empty() ? toIndex : suffix.front().index;
        std::vector<HouseLinkStep> mid;
        if (!HouseLink::Search(midFrom, a, midTo, b, mid))
        {
            return false;
        }
        _path.Resize(0);
        float cost = 0;
        StartAtUnit(_path, from, prefix.empty() ? mid.front() : prefix.front());
        AppendHouseSteps(_path, prefix, combatHeight, minCost, cost);
        AppendHouseSteps(_path, mid, combatHeight, minCost, cost);
        AppendHouseSteps(_path, suffix, combatHeight, minCost, cost);
        if (_path.Size() < 2)
        {
            return false;
        }
        _path.SetOperIndex(1);
        _path.SetMaxIndex(_path.Size());
        _path.SetOnRoad(false);
        return true;
    }

    // over the terrain between the two exits: the old search
    const OLink<Object> savedHouse = _house;
    if (!suffix.empty())
    {
        _house = nullptr; // the target point of the old search is the exit, not the unit's house position
    }
    const bool ok = CreateNoRoadPath(midFromPos, midToPos, midFrom, midTo);
    _house = savedHouse;
    if (!ok || _path.Size() < 2)
    {
        return false;
    }

    const int maxIndex = _path.GetMaxIndex();
    const bool complete = maxIndex >= _path.Size();
    AutoArray<OperInfoResult> middle;
    middle.Resize(_path.Size());
    for (int i = 0; i < _path.Size(); i++)
    {
        middle[i] = _path[i];
    }

    _path.Resize(0);
    float cost = 0;
    if (!prefix.empty())
    {
        StartAtUnit(_path, from, prefix.front()); // without a prefix the middle already starts at the man
    }
    AppendHouseSteps(_path, prefix, combatHeight, minCost, cost);
    const int drop = prefix.empty() ? 0 : 1; // the middle starts where the prefix ends
    const int base = _path.Size();
    const float shift = cost;
    for (int i = drop; i < middle.Size(); i++)
    {
        OperInfoResult& info = _path.Append();
        info = middle[i];
        info._cost += shift;
    }
    int newMax = base + maxIndex - drop;
    if (complete && !suffix.empty())
    {
        const OperInfoResult& last = _path[_path.Size() - 1];
        if (last._house == midTo->GetObject())
        {
            cost = last._cost;
            AppendHouseSteps(_path, suffix, combatHeight, minCost, cost);
            newMax = _path.Size();
        }
    }
    if (newMax > _path.Size())
    {
        newMax = _path.Size();
    }
    _path.SetOperIndex(1);
    _path.SetMaxIndex(newMax);
    _path.SetOnRoad(false);
    if (HouseLink::LogPaths())
    {
        LOG_INFO(AI, "HouseLink {}: {} points ({} out, {} in), surface exit {} -> {}", (const char*)GetDebugName(),
                 _path.Size(), int(prefix.size()), int(suffix.size()),
                 midFrom ? (const char*)midFrom->GetObject()->GetDebugName() : "-",
                 midTo ? (const char*)midTo->GetObject()->GetDebugName() : "-");
    }
    return true;
}

} // namespace Poseidon
