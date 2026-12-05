// SPDX-License-Identifier: GPL-3.0-or-later
// Attacks from a direction, flanks, and attacks timed on another (owner, 2026-10-28: "in voice I can give commands
// like attack from the north village X, or you flank village X from the sides as soon as the attack from the north
// starts"). Included by ConquestReferee.cpp inside its anonymous namespace, after the orders (OrderRecords).
//
// The squads first move to a staging point on the named side of the town (a flank: either side of the main
// attack's line, alternately), then go in. Told to wait for the attack, a squad holds at its staging point until
// another squad of the side is in the town or its fight has begun, and reports when it goes. Every step is reported
// to the commander (ConquestRefereeReports.inc).

constexpr float ApproachStandOff = 300.0f;  // metres outside a town's radius the staging point lies
constexpr float ApproachArrive = 90.0f;     // at the staging point within this
constexpr float ApproachGiveUp = 360.0f;    // seconds to get there before it goes in from where it is
constexpr float ApproachWaitLong = 600.0f;  // waiting this long for the attack, it asks the commander

const char* CompassName(float bearing)
{
    static const char* names[] = {"north", "north-east", "east", "south-east", "south", "south-west", "west", "north-west"};
    const int i = static_cast<int>(std::lround(std::fmod(bearing + 360.0f, 360.0f) / 45.0f)) % 8;
    return names[i];
}

// The commander's attack from a side. `bearing`: degrees the attack comes FROM (0 north, 90 east), below 0 for the
// squads' own side of the town; `flank`: the squads go round to either side of that line; `wait`: they hold at their
// staging points until another squad's attack has begun. "" when given, else why not.
std::string ApproachFor(Referee& r, int side, const std::vector<int>& ids, float x, float y, float bearing, bool flank, bool wait)
{
    int target = -1;
    for (size_t o = 0; o < r.war.defs.size(); o++)
        if (std::hypot(r.war.defs[o].x - x, r.war.defs[o].y - y) <= r.war.defs[o].radius * 1.2f)
            target = static_cast<int>(o);
    if (target < 0)
        return "there is no town there to attack";
    const ObjectiveDef& d = r.war.defs[target];
    std::vector<GroupRecord*> squads;
    float sx = 0.0f, sy = 0.0f;
    for (GroupRecord& rec : r.groups)
        if (rec.side == side && rec.group && rec.group->Leader() && std::find(ids.begin(), ids.end(), rec.id) != ids.end() &&
            !IsBoat(r, rec) && !rec.shipHeli && !rec.dropPending)
        {
            squads.push_back(&rec);
            sx += rec.group->Leader()->Position().X();
            sy += rec.group->Leader()->Position().Z();
        }
    if (squads.empty())
        return "none of those squads can attack a town";
    if (bearing < 0.0f) // from where they are
    {
        sx /= static_cast<float>(squads.size());
        sy /= static_cast<float>(squads.size());
        bearing = std::atan2(sx - d.x, sy - d.y) * 57.29578f;
    }
    const float now = Now();
    int k = 0;
    for (GroupRecord* rec : squads)
    {
        // A flank: a quarter turn either side of the line, alternately; else on the line itself.
        const float b = flank ? bearing + ((k++ % 2 == 0) ? 90.0f : -90.0f) : bearing;
        const float rad = b / 57.29578f;
        const float reach = d.radius + ApproachStandOff;
        rec->approach = 1;
        rec->approachObj = target;
        rec->approachWait = wait;
        rec->approachBearing = b;
        rec->approachSince = now;
        rec->stageX = d.x + std::sin(rad) * reach;
        rec->stageY = d.y + std::cos(rad) * reach;
        rec->lockedUntil = now + HumanLockSeconds;
        rec->duty = rec->operation = 0;
        rec->task = TaskKind::Move;
        rec->objective = -1;
        rec->selected = false;
        OrderPoint(*rec, Ground(rec->stageX, rec->stageY), now);
        SquadReport(r, *rec, ReportUnable,
                    std::string("Copy. Moving round to the ") + CompassName(b) + " of " + d.name +
                        (wait ? ", then we wait for the attack to start." : ", then we go in."),
                    true);
    }
    WarLog("commander: " + std::to_string(squads.size()) + " squad(s) to attack " + d.name + " from the " + CompassName(bearing) +
           (flank ? ", on the flanks" : "") + (wait ? ", when the attack starts" : ""));
    return "";
}

// Every tick: squads on their way round, waiting, going in.
void StepApproach(Referee& r, float now)
{
    for (GroupRecord& rec : r.groups)
    {
        AIGroup* grp = rec.group;
        if (rec.approach == 0 || !grp || !grp->Leader())
            continue;
        if (rec.approachObj < 0 || rec.approachObj >= static_cast<int>(r.war.defs.size()) || rec.task == TaskKind::Attack ||
            rec.task == TaskKind::Defend)
        {
            rec.approach = 0; // another order since
            continue;
        }
        const ObjectiveDef& d = r.war.defs[rec.approachObj];
        const Vector3 p = grp->Leader()->Position();
        const auto goIn = [&](const std::string& why)
        {
            rec.approach = 0;
            rec.task = r.war.states[rec.approachObj].owner == rec.side ? TaskKind::Defend : TaskKind::Attack;
            rec.objective = rec.approachObj;
            rec.lockedUntil = now + HumanLockSeconds;
            Order(rec, d, now);
            SquadReport(r, rec, ReportUnable, why, true);
        };
        if (rec.approach == 1)
        {
            const bool there = std::hypot(p.X() - rec.stageX, p.Z() - rec.stageY) < ApproachArrive;
            if (!there && now - rec.approachSince < ApproachGiveUp)
                continue;
            if (!there)
            {
                goIn("We could not get round to the " + std::string(CompassName(rec.approachBearing)) + " of " + d.name +
                     ". Going in from here.");
                continue;
            }
            if (!rec.approachWait)
            {
                goIn("In position " + std::string(CompassName(rec.approachBearing)) + " of " + d.name + ". Going in.");
                continue;
            }
            rec.approach = 2;
            rec.approachSince = now;
            SquadReport(r, rec, ReportUnable, "In position " + std::string(CompassName(rec.approachBearing)) + " of " + d.name +
                                                   ". Waiting for the attack to start.",
                        true);
            continue;
        }
        // Waiting: the attack has begun when another squad of the side is in the town, or its fight is on.
        bool begun = r.war.states[rec.approachObj].contested;
        for (const GroupRecord& other : r.groups)
            if (&other != &rec && other.side == rec.side && other.approach != 2 && other.group && other.group->Leader() &&
                (other.objective == rec.approachObj || other.approach == 1) &&
                std::hypot(other.group->Leader()->Position().X() - d.x, other.group->Leader()->Position().Z() - d.y) < d.radius + 200.0f)
                begun = true;
        if (begun)
            goIn("The attack on " + d.name + " has started. Going in from the " + CompassName(rec.approachBearing) + ".");
        else if (now - rec.approachSince > ApproachWaitLong && rec.approachSince > 0.0f)
        {
            rec.approachSince = -1.0f; // asked once
            SquadReport(r, rec, ReportUnable, "Still waiting " + std::string(CompassName(rec.approachBearing)) + " of " + d.name +
                                                   " and no attack has started. Please advise.",
                        true);
        }
    }
}
