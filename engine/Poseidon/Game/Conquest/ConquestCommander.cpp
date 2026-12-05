// SPDX-License-Identifier: GPL-3.0-or-later
#include <Poseidon/Game/Conquest/ConquestCommander.hpp>

#include <algorithm>
#include <cmath>
#include <limits>

namespace Poseidon::Conquest
{
namespace
{
float Distance(float ax, float ay, float bx, float by)
{
    return std::hypot(ax - bx, ay - by);
}

bool Owns(const War& war, int side, int objective)
{
    return objective >= 0 && objective < static_cast<int>(war.states.size()) && war.states[objective].owner == side;
}

float Known(const SideView& view, int objective)
{
    return objective >= 0 && objective < static_cast<int>(view.knownEnemy.size()) ? view.knownEnemy[objective] : 0.0f;
}

// Own objective in trouble: enemies known nearby, contested, or someone else's bar on it. (A bar of ours still
// filling after a capture is not trouble: counting it kept the whole assault in every town it took.)
bool Threatened(const SideView& view, int objective)
{
    const ObjectiveState& s = view.war->states[objective];
    return Known(view, objective) > 0.0f || s.contested || s.holder != view.side;
}

// On the front line proper: a neighbour is held by an enemy (not neutral, not ours or an ally's). A town taken
// there keeps a garrison; one with only neutral or own neighbours does not (owner, 2026-10-27: "if it is not
// next to the front line they should all move to the next base; if it is the last base before an enemy base,
// they leave some there to secure and the rest move on").
bool FacesEnemy(const SideView& view, int objective)
{
    for (int n : view.war->defs[objective].neighbours)
        if (const int owner = view.war->states[n].owner; owner != NoSide && owner != view.side && !Allied(*view.war, owner, view.side))
            return true;
    return false;
}

// Own objective with no non-own neighbour: nothing can reach it without passing another first.
bool Rear(const SideView& view, int objective)
{
    for (int n : view.war->defs[objective].neighbours)
        if (!Owns(*view.war, view.side, n))
            return false;
    return true;
}
} // namespace

const char* TaskName(TaskKind task)
{
    switch (task)
    {
        case TaskKind::Attack: return "attack";
        case TaskKind::Defend: return "defend";
        case TaskKind::Move: return "move";
        case TaskKind::None: break;
    }
    return "none";
}

std::vector<std::pair<int, float>> RankTargets(const SideView& view)
{
    std::vector<std::pair<int, float>> out;
    const War& war = *view.war;
    for (int i = 0; i < static_cast<int>(war.defs.size()); i++)
    {
        if (!CanAttack(war, view.side, i))
            continue;
        float nearestOwn = std::numeric_limits<float>::max();
        for (int j = 0; j < static_cast<int>(war.defs.size()); j++)
            if (Owns(war, view.side, j))
                nearestOwn = std::min(nearestOwn, Distance(war.defs[i].x, war.defs[i].y, war.defs[j].x, war.defs[j].y));
        const ObjectiveState& s = war.states[i];
        float score = 20.0f + 2.0f * war.defs[i].value - 2.0f * Known(view, i) - nearestOwn / 250.0f;
        if (s.holder == view.side)
            score += 20.0f * s.level; // finish what was started
        if (s.owner == NoSide)
            score += 5.0f; // a neutral objective needs no draining
        // The front first (tester, 2026-10-31: "a ton of squads sent to capture an empty town far from the front
        // line, one squad to Montignac on the front against the Soviets"; "the war was nearly over and there were
        // no big clashes"): the enemy's own towns, then the empty ones on his doorstep, before villages behind.
        if (s.owner != NoSide && s.owner != view.side && !Allied(war, s.owner, view.side))
            score += 8.0f;
        else if (FacesEnemy(view, i))
            score += 6.0f;
        if (i < static_cast<int>(view.priority.size()))
            score += 12.0f * view.priority[i]; // a weight of 3 outranks any ordinary difference
        out.emplace_back(i, score);
    }
    std::stable_sort(out.begin(), out.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
    return out;
}

std::vector<Intent> PlanStandard(const SideView& view, const CommanderTuning& tuning)
{
    std::vector<Intent> intents;
    if (!view.war || view.side == NoSide)
        return intents;
    const War& war = *view.war;
    const int count = static_cast<int>(war.defs.size());

    struct Slot
    {
        const GroupView* group;
        TaskKind task;
        int objective;
    };
    std::vector<Slot> slots;
    slots.reserve(view.groups.size());
    for (const GroupView& g : view.groups)
        slots.push_back({&g, g.task, g.objective});

    const auto assign = [&](Slot& slot, TaskKind task, int objective, const char* why)
    {
        if (slot.task == task && slot.objective == objective)
            return;
        slot.task = task;
        slot.objective = objective;
        Intent intent;
        intent.kind = Intent::Kind::Assign;
        intent.group = slot.group->id;
        intent.objective = objective;
        intent.task = task;
        intent.why = why;
        intents.push_back(intent);
    };

    // 1. Tasks that no longer make sense.
    for (Slot& slot : slots)
    {
        if (slot.group->locked)
            continue;
        if (slot.group->stalled || (slot.group->airborne && slot.task == TaskKind::Defend))
        {
            slot.task = TaskKind::None;
            slot.objective = -1;
            continue;
        }
        if (slot.group->airborne && slot.task == TaskKind::Attack && Owns(war, view.side, slot.objective))
        {
            slot.task = TaskKind::None; // taken: a helicopter does not stay to hold it
            slot.objective = -1;
            continue;
        }
        if (slot.task == TaskKind::Attack && Owns(war, view.side, slot.objective))
        {
            // Taken: it holds the town until 1b decides who stays (a garrison only facing the enemy).
            slot.task = TaskKind::Defend;
        }
        else if (slot.task == TaskKind::Attack && !CanAttack(war, view.side, slot.objective))
        {
            slot.task = TaskKind::None;
            slot.objective = -1;
        }
        else if (slot.task == TaskKind::Defend && !Owns(war, view.side, slot.objective))
        {
            slot.task = TaskKind::None;
            slot.objective = -1;
        }
    }

    std::vector<float> force(count, 0.0f);
    for (const Slot& slot : slots)
        if (slot.task != TaskKind::None && slot.objective >= 0)
            force[slot.objective] += static_cast<float>(slot.group->men);

    // 1c. A hold that cannot be held: a town (not the HQ) where the enemy seen outnumbers its defenders three to
    // one, and at least six of them, is given up -- its squads fall back to the nearest base of ours not under
    // threat, on foot or in their vehicles, the way they came, rather than fight to the last man (the owner's
    // design notes, 2026-10-27). It is not reinforced (step 2) either; it is retaken later as a target. Squads
    // under the human commander's orders are his to pull out (HQ asks him on the radio).
    std::vector<char> givenUp(count, 0);
    for (int i = 0; i < count; i++)
    {
        if (!Owns(war, view.side, i) || war.defs[i].kind == ObjectiveKind::HQ || force[i] <= 0.0f ||
            Known(view, i) < 6.0f || Known(view, i) < 3.0f * force[i])
            continue;
        int fallback = -1;
        float best = std::numeric_limits<float>::max();
        for (int j = 0; j < count; j++)
            if (j != i && Owns(war, view.side, j) && !Threatened(view, j))
                if (const float d = Distance(war.defs[i].x, war.defs[i].y, war.defs[j].x, war.defs[j].y); d < best)
                {
                    best = d;
                    fallback = j;
                }
        if (fallback < 0)
            continue; // nowhere to go: they hold
        givenUp[i] = 1;
        for (Slot& slot : slots)
            if (slot.task == TaskKind::Defend && slot.objective == i && !slot.group->locked)
            {
                force[i] -= static_cast<float>(slot.group->men);
                assign(slot, TaskKind::Defend, fallback, "withdrawing: outnumbered");
                force[fallback] += static_cast<float>(slot.group->men);
            }
    }

    const auto depleted = [&](const GroupView& g) { return !g.crew && g.men <= tuning.depletedMen; };
    const auto nearestFree = [&](int objective, bool defend) -> Slot*
    {
        Slot* best = nullptr;
        float bestDist = std::numeric_limits<float>::max();
        for (Slot& slot : slots)
        {
            if (slot.task != TaskKind::None || slot.group->locked)
                continue;
            if (defend ? slot.group->airborne : depleted(*slot.group))
                continue; // worn-out squads only defend; helicopters never do
            if (slot.group->avoid == objective)
                continue; // it stalled on the way there lately
            if (war.defs[objective].island && !slot.group->flies)
                continue; // no way over the water
            const float d = Distance(slot.group->x, slot.group->y, war.defs[objective].x, war.defs[objective].y);
            if (d < bestDist)
            {
                bestDist = d;
                best = &slot;
            }
        }
        return best;
    };
    const auto fill = [&](int objective, TaskKind task, float need, const char* why)
    {
        while (force[objective] < need)
        {
            Slot* slot = nearestFree(objective, task == TaskKind::Defend);
            if (!slot)
                return;
            assign(*slot, task, objective, why);
            force[objective] += static_cast<float>(slot->group->men);
        }
    };

    // 1b. A quiet objective needs one garrison, not the whole assault that took it: keep the
    // first defenders up to garrisonMen and free the rest for the next target. A rear objective (every
    // neighbour ours) needs none: nothing reaches it without passing another first, and squads left
    // guarding the far side of their own ground were most of an army standing about (owner, 2026-10-26).
    for (int i = 0; i < count; i++)
    {
        if (!Owns(war, view.side, i) || Threatened(view, i))
            continue;
        // An island outpost keeps none either: nothing reaches it but over the water, and the squad that took one
        // stayed there for good, its helicopter parked beside it (owner, 2026-10-28: "they need to move on after").
        const float garrison = FacesEnemy(view, i) && !war.defs[i].island ? tuning.garrisonMen : 0.0f;
        float kept = 0.0f;
        // The smallest squads stay: the garrison is a couple of men, the strong squads go on attacking.
        std::vector<Slot*> here;
        for (Slot& slot : slots)
            if (slot.task == TaskKind::Defend && slot.objective == i)
                here.push_back(&slot);
        std::stable_sort(here.begin(), here.end(), [](const Slot* a, const Slot* b) { return a->group->men < b->group->men; });
        for (Slot* hereSlot : here)
        {
            Slot& slot = *hereSlot;
            if (slot.group->locked)
            {
                kept += static_cast<float>(slot.group->men);
                continue;
            }
            if (kept < garrison)
            {
                kept += static_cast<float>(slot.group->men);
                continue;
            }
            slot.task = TaskKind::None;
            slot.objective = -1;
            force[i] -= static_cast<float>(slot.group->men);
        }
    }

    // The ones 1b kept at a town they took: now told to hold it.
    for (Slot& slot : slots)
        if (slot.task == TaskKind::Defend && slot.group->task == TaskKind::Attack && slot.objective == slot.group->objective)
        {
            slot.task = TaskKind::Attack; // assign() skips a slot whose task it already holds
            assign(slot, TaskKind::Defend, slot.objective, "taken, holding it");
        }

    // 2. Defend what is threatened, most valuable first -- sparingly: the attack comes first. The HQ in full
    // strength; a town only when enemies are actually seen at it, with a couple of men and one per enemy.
    std::vector<int> threatened;
    for (int i = 0; i < count; i++)
        if (Owns(war, view.side, i) && !givenUp[i] && Threatened(view, i) && (war.defs[i].kind == ObjectiveKind::HQ || Known(view, i) > 0.0f))
            threatened.push_back(i);
    std::stable_sort(threatened.begin(), threatened.end(),
                     [&](int a, int b) { return war.defs[a].value > war.defs[b].value; });
    for (int i : threatened)
        fill(i, TaskKind::Defend,
             war.defs[i].kind == ObjectiveKind::HQ ? std::max(tuning.defendMinMen, tuning.forceRatio * Known(view, i))
                                                   : tuning.defendMinMen + Known(view, i),
             "under threat");

    // 3. Attack the best target on the front, then the second best.
    const auto targets = RankTargets(view);
    const int primary = targets.empty() ? -1 : targets[0].first;
    const int secondary = targets.size() < 2 ? -1 : targets[1].first;
    const auto attackNeed = [&](int objective)
    { return std::max(tuning.attackMinMen, tuning.forceRatio * Known(view, objective) + 4.0f); };
    if (primary >= 0)
    {
        fill(primary, TaskKind::Attack, attackNeed(primary), "main effort");
        // Not enough: rear garrisons have nothing to guard against.
        if (force[primary] < attackNeed(primary))
            for (Slot& slot : slots)
            {
                if (force[primary] >= attackNeed(primary))
                    break;
                if (slot.task != TaskKind::Defend || depleted(*slot.group) || slot.group->locked)
                    continue;
                if (!Rear(view, slot.objective) || Threatened(view, slot.objective))
                    continue;
                force[slot.objective] -= static_cast<float>(slot.group->men);
                assign(slot, TaskKind::Attack, primary, "rear garrison to the main effort");
                force[primary] += static_cast<float>(slot.group->men);
            }
    }
    if (secondary >= 0)
        fill(secondary, TaskKind::Attack, attackNeed(secondary), "second effort");

    // 4. Whoever is left: fit groups spread over the best targets on the front -- each to the
    // one whose force falls furthest short of its need -- so squads work apart instead of
    // marching in one column to one town. Worn-out ones hold the nearest base.
    const size_t spread = std::min<size_t>(targets.size(), 3);
    for (Slot& slot : slots)
    {
        if (slot.task != TaskKind::None || slot.group->locked)
            continue;
        if (spread > 0 && (!depleted(*slot.group) || slot.group->airborne))
        {
            int best = targets[0].first;
            float bestShare = std::numeric_limits<float>::max();
            for (size_t t = 0; t < spread; t++)
            {
                const int o = targets[t].first;
                if (o == slot.group->avoid && spread > 1)
                    continue; // it stalled on the way there lately
                if (war.defs[o].island && !slot.group->flies)
                    continue; // no way over the water: another target
                const float share = force[o] / attackNeed(o);
                if (share < bestShare)
                {
                    bestShare = share;
                    best = o;
                }
            }
            if (!war.defs[best].island || slot.group->flies) // else every target is over the water: it holds a base
            {
                assign(slot, TaskKind::Attack, best, best == primary ? "reinforcing the main effort" : "widening the front");
                force[best] += static_cast<float>(slot.group->men);
                continue;
            }
        }
        int nearest = -1;
        float bestDist = std::numeric_limits<float>::max();
        for (int i = 0; i < count; i++)
        {
            if (!Owns(war, view.side, i) || (war.defs[i].island && !slot.group->flies))
                continue;
            const float d = Distance(slot.group->x, slot.group->y, war.defs[i].x, war.defs[i].y);
            if (d < bestDist)
            {
                bestDist = d;
                nearest = i;
            }
        }
        if (nearest >= 0 && !slot.group->airborne)
            assign(slot, TaskKind::Defend, nearest, "regrouping");
    }

    // 5. Reinforcements at the eligible base nearest the main effort.
    float pool = view.pool;
    int live = view.live;
    for (int buy = 0; buy < tuning.maxBuysPerPlan; buy++)
    {
        if (pool < view.squadCost || live + view.squadSize > view.cap)
            break;
        int base = -1;
        float bestDist = std::numeric_limits<float>::max();
        for (int i = 0; i < count; i++)
        {
            if (i >= static_cast<int>(view.canSpawn.size()) || !view.canSpawn[i])
                continue;
            const float d = primary >= 0 ? Distance(war.defs[i].x, war.defs[i].y, war.defs[primary].x, war.defs[primary].y)
                                         : static_cast<float>(i);
            if (d < bestDist)
            {
                bestDist = d;
                base = i;
            }
        }
        if (base < 0)
            break;
        Intent intent;
        intent.kind = Intent::Kind::BuySquad;
        intent.objective = base;
        intent.why = primary >= 0 ? "reinforcements for the front" : "reinforcements";
        intents.push_back(intent);
        pool -= view.squadCost;
        live += view.squadSize;
    }
    return intents;
}
} // namespace Poseidon::Conquest
