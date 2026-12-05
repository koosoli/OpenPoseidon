#pragma once

// The infantry field-cost factors (Soldier::GetFieldCost), as a pure function of the geography cell and the
// combat mode, so the AI-path diagnostics (OP_A2_COSTLOG) can report each factor and a unit test can pin them
// without a world. Soldier::GetFieldCost multiplies exactly these; nothing here changes what it returns.
//
// Factors, all multiplicative on the strategic cost (AIUnitGetFieldCost, AISubgroup::GetFieldCost: GetCost *
// GetFieldCost * LandGrid):
//   road     -- road or track cell: faster in safe/aware, slower in combat/stealth
//   forest   -- forestOuter cell (replaces the object factor)
//   objects  -- otherwise, by geography howManyObjects (0..3) and combat mode
// The combat mode index is GetCombatMode() - CMSafe saturated to 0..3, so CARELESS counts as SAFE.

#include <Poseidon/AI/Path/AITypes.hpp>

namespace Poseidon
{

inline constexpr float SoldierObjPenalty[4][4] = {
    {1.0f, 1.05f, 1.2f, 1.5f}, // safe
    {1.0f, 0.7f, 0.8f, 1.2f},  // aware
    {1.2f, 0.8f, 0.5f, 1.2f},  // combat
    {1.2f, 0.8f, 0.5f, 1.2f}   // stealth
};

inline constexpr float SoldierRoadPenalty[4] = {1.0f / 1.5f, 1.0f / 1.2f, 1.5f, 1.5f};

inline constexpr float SoldierForestPenalty[4] = {1.5f, 1.2f, 0.7f, 0.5f};

struct SoldierFieldCostParts
{
    float road = 1.0f;
    float forest = 1.0f;
    float objects = 1.0f;
    // Same order of multiplication as the original: 1 * road, then * forest or * objects (the other is 1).
    float Total() const { return road * forest * objects; }
};

inline SoldierFieldCostParts SoldierFieldCostBreakdown(const GeographyInfo& info, int modeIndex)
{
    if (modeIndex < 0)
        modeIndex = 0;
    if (modeIndex > 3)
        modeIndex = 3;
    SoldierFieldCostParts parts;
    if (info.u.road || info.u.track)
        parts.road = SoldierRoadPenalty[modeIndex];
    if (info.u.forestOuter)
        parts.forest = SoldierForestPenalty[modeIndex];
    else
    {
        int nObj = static_cast<int>(info.u.howManyObjects);
        if (nObj > 3)
            nObj = 3;
        parts.objects = SoldierObjPenalty[modeIndex][nObj];
    }
    return parts;
}

} // namespace Poseidon
