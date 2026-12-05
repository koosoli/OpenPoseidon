#include <Poseidon/AI/Path/CostLog.hpp>

#include <Poseidon/AI/AI.hpp>
#include <Poseidon/AI/Path/PathPlanner.hpp>
#include <Poseidon/AI/Path/PathSteer.hpp>
#include <Poseidon/Game/OperMap.hpp>
#include <Poseidon/World/Entities/Infantry/SoldierOld.hpp>
#include <Poseidon/World/Entities/Infantry/SoldierOldCommon.hpp>
#include <Poseidon/World/Entities/Infantry/SoldierPathCost.hpp>
#include <Poseidon/World/Terrain/Landscape.hpp>

#include <climits>
#include <cmath>
#include <cstdlib>
#include <string>
#include <vector>

namespace Poseidon
{
namespace
{
// The strategic cost's exposure weight (AIUnit.cpp / AISubgroup.cpp COEF_EXPOSURE).
constexpr float kCoefExposure = 4e-6f;

const char* ItemTypeName(int type)
{
    static const char* const names[] = {"Normal", "AvoidBush", "AvoidTree", "Avoid",      "Water",
                                        "SpaceRoad", "Road",    "SpaceBush", "SpaceTree", "Space", "RoadForced"};
    return type >= 0 && type < static_cast<int>(sizeof(names) / sizeof(names[0])) ? names[type] : "?";
}

int SoldierModeIndex(AIUnit& unit)
{
    int mode = static_cast<int>(unit.GetCombatMode()) - static_cast<int>(CMSafe);
    return mode < 0 ? 0 : mode > 3 ? 3 : mode;
}

// One strategic cell: the planner's cell cost (AIUnitGetFieldCost, FormationPlanned/VehiclePlanned form) and
// every factor in it.
void LogStrategicCell(AIUnit& unit, const char* what, int index, int x, int z)
{
    if (!InRange(x, z))
        return;
    EntityAI* veh = unit.GetVehicle();
    if (!veh)
        return;
    const GeographyInfo g = GLandscape->GetGeography(x, z);
    const float terrain = veh->GetCost(g);     // seconds per metre: run speed, gradient, water; 1e30 = blocked
    const float field = veh->GetFieldCost(g);  // road / forest / objects factor
    const float exposure = veh->CalculateExposure(x, z);
    const float cell = terrain * field * LandGrid * (1.0f + kCoefExposure * exposure);
    const bool soldier = dyn_cast<Soldier>(veh) != nullptr;
    const SoldierFieldCostParts parts = SoldierFieldCostBreakdown(g, soldier ? SoldierModeIndex(unit) : 0);
    const float grad = g.u.gradient < 7 ? GradientPenalty(g.u.gradient) : 1e30f;
    const bool blocked = terrain > 1e10f;
    LOG_INFO(AI,
             "A2 cost strategic {} {} #{} cell {} {} | full {} forestOuter {} road {} track {} water {} objects {} "
             "hard {} gradient {} | terrain {:.4g} s/m (grad x{:.2f}{}) field x{:.3f} (road {:.3f} forest {:.2f} "
             "objects {:.2f}) exposure {:.3g} | cell {:.4g} s = {:.1f} km/h",
             (const char*)unit.GetDebugName(), what, index, x, z, g.u.full, g.u.forestOuter, g.u.road, g.u.track,
             g.u.waterDepth, g.u.howManyObjects, g.u.howManyHardObjects, g.u.gradient, terrain, grad,
             blocked ? " BLOCKED" : "", field, parts.road, parts.forest, parts.objects, exposure, cell,
             cell > 0 && !blocked ? 3.6f * LandGrid / cell : 0.0f);
}
} // namespace

bool CostLogEnabled()
{
    static const bool on = [] {
        const char* e = std::getenv("OP_A2_COSTLOG");
        return e && *e == '1';
    }();
    return on;
}

void LogStrategicPlanCosts(AIUnit& unit, const IAIPathPlanner& planner)
{
    if (!CostLogEnabled() || !GLandscape)
        return;
    static int plans = 0;
    if (plans >= 200)
        return;
    ++plans;
    const int n = planner.GetPlanSize();
    Vector3 start, goal;
    if (n <= 0 || !planner.GetPlanPosition(0, start) || !planner.GetPlanPosition(n - 1, goal))
        return;
    LOG_INFO(AI, "A2 cost strategic {} plan: {} cells, total {:.4g}, landGrid {:.1f} m, from {:.0f} {:.0f} to {:.0f} {:.0f}",
             (const char*)unit.GetDebugName(), n, planner.GetTotalCost(), LandGrid, start.X(), start.Z(), goal.X(),
             goal.Z());
    for (int i = 0; i < n; ++i)
    {
        Vector3 pos;
        if (!planner.GetPlanPosition(i, pos))
            continue;
        LogStrategicCell(unit, "plan", i, toIntFloor(pos.X() * InvLandGrid), toIntFloor(pos.Z() * InvLandGrid));
    }
    // The straight line start->goal, cell by cell, for comparison with the plan: a cell here that the plan
    // avoided shows what made it dearer (or BLOCKED).
    const float dist = sqrtf((goal - start).SquareSizeXZ());
    const int steps = static_cast<int>(dist / (LandGrid * 0.25f)) + 1;
    int lastX = -1, lastZ = -1, k = 0;
    for (int s = 0; s <= steps; ++s)
    {
        const float t = static_cast<float>(s) / static_cast<float>(steps);
        const int x = toIntFloor((start.X() + (goal.X() - start.X()) * t) * InvLandGrid);
        const int z = toIntFloor((start.Z() + (goal.Z() - start.Z()) * t) * InvLandGrid);
        if (x == lastX && z == lastZ)
            continue;
        lastX = x, lastZ = z;
        LogStrategicCell(unit, "direct", k++, x, z);
    }
}

void LogOperativePathCosts(AIUnit& unit, const Path& path)
{
    if (!CostLogEnabled() || !GLandscape || path.Size() < 2)
        return;
    static int paths = 0;
    if (paths >= 400)
        return;
    ++paths;
    EntityAI* veh = unit.GetVehicle();
    IOperCache* cache = GLandscape->OperationalCache();
    if (!veh || !cache)
        return;
    const bool soldier = unit.IsSoldier();
    const int mask = MASK_AVOID_OBJECTS | MASK_PREFER_ROADS | MASK_USE_BUFFER;

    struct Run
    {
        int lx, lz, type;
        int items;
        float cost; // sum of item costs
    };
    std::vector<Run> runs;
    int counts[NOperItemType] = {};
    float totalCost = 0, totalLen = 0;
    int lastIx = INT_MIN, lastIz = INT_MIN;
    for (int i = 1; i < path.Size(); ++i)
    {
        const Vector3 a = path[i - 1]._pos, b = path[i]._pos;
        const float len = sqrtf((b - a).SquareSizeXZ());
        totalLen += len;
        const int steps = static_cast<int>(len / (OperItemGrid * 0.5f)) + 1;
        for (int s = 0; s <= steps; ++s)
        {
            const float t = static_cast<float>(s) / static_cast<float>(steps);
            const int ix = toIntFloor((a.X() + (b.X() - a.X()) * t) * InvOperItemGrid);
            const int iz = toIntFloor((a.Z() + (b.Z() - a.Z()) * t) * InvOperItemGrid);
            if (ix == lastIx && iz == lastIz)
                continue;
            lastIx = ix, lastIz = iz;
            const int lx = ix / OperItemRange, lz = iz / OperItemRange;
            if (!InRange(lx, lz))
                continue;
            OperField* field = cache->GetOperField(lx, lz, mask);
            if (!field)
                continue;
            const OperItem& item = field->_items[iz - lz * OperItemRange][ix - lx * OperItemRange];
            const int type = static_cast<int>(soldier ? item._typeSoldier : item._type);
            const GeographyInfo g = GLandscape->GetGeography(lx, lz);
            const float base = OperItemGrid * veh->GetCost(g);
            const float typeCost = veh->GetTypeCost(static_cast<OperItemType>(type));
            const float cost = base * typeCost;
            if (type >= 0 && type < NOperItemType)
                ++counts[type];
            if (cost < 1e10f)
                totalCost += cost;
            if (!runs.empty() && runs.back().lx == lx && runs.back().lz == lz && runs.back().type == type)
            {
                ++runs.back().items;
                runs.back().cost += cost;
            }
            else
                runs.push_back({lx, lz, type, 1, cost});
        }
    }
    std::string types;
    for (int t = 0; t < NOperItemType; ++t)
        if (counts[t])
            types += std::string(" ") + ItemTypeName(t) + "=" + std::to_string(counts[t]);
    const float pathCost = path[path.Size() - 1]._cost - path[0]._cost;
    LOG_INFO(AI,
             "A2 cost operative {} path n={} {:.0f} m, path cost {:.4g} s = {:.1f} km/h; sampled items:{} (item grid "
             "{:.2f} m, soldier {})",
             (const char*)unit.GetDebugName(), path.Size(), totalLen, pathCost,
             pathCost > 0 ? 3.6f * totalLen / pathCost : 0.0f, types, OperItemGrid, soldier ? 1 : 0);
    // Each land cell the path crosses, item types over the whole cell (OperItemRange^2 items): what the path had
    // to avoid -- a cell full of Space/SpaceTree items (bushes and rocks counted as obstacles) shows up here and
    // never on the path itself.
    {
        int lastLx = INT_MIN, lastLz = INT_MIN, cells = 0;
        for (const Run& r : runs)
        {
            if ((r.lx == lastLx && r.lz == lastLz) || cells >= 40)
                continue;
            lastLx = r.lx, lastLz = r.lz, ++cells;
            OperField* field = cache->GetOperField(r.lx, r.lz, mask);
            if (!field)
                continue;
            int cellCounts[NOperItemType] = {};
            for (int iz = 0; iz < OperItemRange; ++iz)
                for (int ix = 0; ix < OperItemRange; ++ix)
                {
                    const int t = static_cast<int>(soldier ? field->_items[iz][ix]._typeSoldier : field->_items[iz][ix]._type);
                    if (t >= 0 && t < NOperItemType)
                        ++cellCounts[t];
                }
            std::string hist;
            for (int t = 0; t < NOperItemType; ++t)
                if (cellCounts[t])
                    hist += std::string(" ") + ItemTypeName(t) + "=" + std::to_string(cellCounts[t]);
            LOG_INFO(AI, "A2 cost operative {}   cell {} {} items:{}", (const char*)unit.GetDebugName(), r.lx, r.lz,
                     hist);
        }
    }
    int shown = 0;
    for (const Run& r : runs)
    {
        if (shown++ >= 80)
        {
            LOG_INFO(AI, "A2 cost operative {}: ... {} more runs", (const char*)unit.GetDebugName(),
                     static_cast<int>(runs.size()) - 80);
            break;
        }
        const GeographyInfo g = GLandscape->GetGeography(r.lx, r.lz);
        const float perItem = r.cost / static_cast<float>(r.items);
        LOG_INFO(AI,
                 "A2 cost operative {}   cell {} {} {} x{} | type x{:.2f} base {:.3g} s/item (grad {} objects {} "
                 "road {}) -> {:.3g} s/item = {:.1f} km/h",
                 (const char*)unit.GetDebugName(), r.lx, r.lz, ItemTypeName(r.type), r.items,
                 veh->GetTypeCost(static_cast<OperItemType>(r.type)), OperItemGrid * veh->GetCost(g), g.u.gradient,
                 g.u.howManyObjects, g.u.road, perItem, perItem > 0 && perItem < 1e10f ? 3.6f * OperItemGrid / perItem : 0.0f);
    }
}

} // namespace Poseidon
