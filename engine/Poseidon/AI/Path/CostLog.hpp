#pragma once

// OP_A2_COSTLOG=1 -- AI path cost diagnostics. Off by default; nothing here changes a path, a cost or a speed.
//
// Written for the Arma 3 medic of R1 Showcase_Infantry (Stratis) who went 110 m north before turning west and
// walked where Arma 3 runs. Three kinds of line, all in the log as "A2 cost ...":
//   A2 cost strategic  -- every land cell of a strategic plan, and of the straight line start->goal for
//                         comparison: geography bits, the cost factors (terrain/gradient, road, forest, objects),
//                         exposure, and the cell cost the planner used.
//   A2 cost operative  -- the operative path sampled item by item (runs of equal cell+item type merged): the item
//                         type (OITSpaceBush ...), its type factor, the base cost, and the implied speed.
//   A2 cost speed      -- every change of a soldier's chosen move and which stage capped the speed
//                         (SoldierOldAI.cpp, AIPilot).
// Plus one "A2 cost geography" summary of the world's geography bits after an OPRW (Arma) world loads.

namespace Poseidon
{
class AIUnit;
class IAIPathPlanner;
class Path;

bool CostLogEnabled();

void LogStrategicPlanCosts(AIUnit& unit, const IAIPathPlanner& planner);
void LogOperativePathCosts(AIUnit& unit, const Path& path);
} // namespace Poseidon
