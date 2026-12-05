// SPDX-License-Identifier: GPL-3.0-or-later
// Squads split and joined by the commander: a soldier detached from his squad becomes a squad of his own (a
// sniper on a hill, a man left to watch a road), and squads on foot can be merged into one. Included by
// ConquestReferee.cpp inside its anonymous namespace.
//
// A detached man is the commander's: the planner leaves him alone while a human commands the side. Once the
// AI commander has the side again he goes back to the squad he came from (that one gone, he fights as a squad
// of his own): the AI does not plan with one-man squads.

constexpr int MergeLimit = 12; // soldiers in one merged squad

GroupRecord* RecordOf(Referee& r, int id)
{
    for (GroupRecord& rec : r.groups)
        if (rec.id == id)
            return &rec;
    return nullptr;
}

bool AllOnFoot(AIGroup* grp)
{
    if (grp->NVehicles() > 0)
        return false;
    for (int id = 1; id <= MAX_UNITS_PER_GROUP; id++)
        if (AIUnit* unit = grp->UnitWithID(id); unit && unit->GetLifeState() == AIUnit::LSAlive && !unit->IsFreeSoldier())
            return false;
    return true;
}

// `soldier` leaves his squad as a squad of his own; `made` gets its id. "" when done, else why not.
std::string DetachFor(Referee& r, int side, Person* soldier, int* made)
{
    AIUnit* unit = soldier ? soldier->Brain() : nullptr;
    AIGroup* grp = unit ? unit->GetGroup() : nullptr;
    GroupRecord* from = nullptr;
    for (GroupRecord& rec : r.groups)
        if (grp && rec.group == grp && rec.side == side)
            from = &rec;
    if (!from)
        return "he is not in one of your squads";
    if (IsHumanPlayer(soldier))
        return "he is a player";
    if (unit == grp->Leader())
        return "he leads the squad: pick one of his men";
    if (unit->GetLifeState() != AIUnit::LSAlive)
        return "he is down";
    if (from->gunPost >= 0 || from->ferry || IsSupply(r, *from))
        return "his squad has a post of its own";
    if (!unit->IsFreeSoldier())
        return "he sits in a vehicle: get him out first";
    const int fromId = from->id, type = from->type; // r.groups grows below
    RunWith("[_o] join grpNull", GameValueExt(soldier), GameValue(), RString());
    AIGroup* own = unit->GetGroup();
    if (!own || own == grp)
        return "he could not leave his squad";
    const float now = Now();
    GroupRecord rec;
    rec.id = r.nextGroupId++;
    rec.side = side;
    rec.type = type;
    rec.group = own;
    rec.detachedFrom = fromId;
    rec.orderedAt = now;
    rec.bestAt = now;
    rec.lockedUntil = now + HumanLockSeconds;
    r.groups.push_back(rec);
    WarLog(Name(side) + " " + PlayerName(soldier) + " leaves " + Callsign(fromId) + " as " + Callsign(rec.id));
    if (made)
        *made = rec.id;
    return std::string();
}

// The squads `ids` become one: into the one with vehicles, else the biggest. The others must be on foot.
std::string MergeFor(Referee& r, int side, const std::vector<int>& ids)
{
    std::vector<int> picked;
    int men = 0, mounted = 0;
    for (GroupRecord& rec : r.groups)
    {
        AIGroup* grp = rec.group;
        if (rec.side != side || !grp || !grp->Leader() || std::find(ids.begin(), ids.end(), rec.id) == ids.end())
            continue;
        if (grp->IsAnyPlayerGroup())
            return Callsign(rec.id) + " is led by a player";
        if (rec.gunPost >= 0 || rec.ferry || IsSupply(r, rec))
            return Callsign(rec.id) + " has a post of its own";
        if (!AllOnFoot(grp) && ++mounted > 1)
            return "only one of them may have vehicles";
        picked.push_back(rec.id);
        men += grp->NUnits();
    }
    if (picked.size() < 2)
        return "select two or more of your squads";
    if (men > MergeLimit)
        return std::to_string(men) + " soldiers are too many for one squad (at most " + std::to_string(MergeLimit) + ")";
    const auto rank = [&](int id)
    {
        AIGroup* grp = RecordOf(r, id)->group;
        return (AllOnFoot(grp) ? 0 : 100) + grp->NUnits();
    };
    std::stable_sort(picked.begin(), picked.end(), [&](int a, int b) { return rank(a) > rank(b); });
    GroupRecord* into = RecordOf(r, picked.front());
    Person* leader = into->group->Leader()->GetPerson();
    for (size_t i = 1; i < picked.size(); i++)
    {
        GroupRecord* rec = RecordOf(r, picked[i]);
        if (Person* other = rec->group->Leader()->GetPerson())
            RunWith("(units group _o) join _p", GameValueExt(other), GameValueExt(leader), RString());
        rec->detachedFrom = 0; // its men are in `into` now; TrackGroups drops the empty record
        rec->merged = true;    // ... as merged, not lost
    }
    into->detachedFrom = 0; // a squad again, or a new one of the commander's
    WarLog(Name(side) + " merges " + std::to_string(picked.size() - 1) + " squad(s) into " + Callsign(into->id) + " (" +
           std::to_string(men) + " soldiers)");
    return std::string();
}

// Once a tick: with the AI commander in charge, detached men go back to their squads.
void StepDetached(Referee& r)
{
    for (size_t i = 0; i < r.groups.size(); i++)
    {
        GroupRecord& rec = r.groups[i];
        if (rec.detachedFrom == 0 || !rec.group || Human(r, rec.side))
            continue;
        const GroupRecord* from = RecordOf(r, rec.detachedFrom);
        const int side = rec.side, id = rec.id, home = rec.detachedFrom;
        if (!from || !from->group || !from->group->Leader() ||
            from->group->NUnits() + rec.group->NUnits() > MergeLimit || !MergeFor(r, side, {home, id}).empty())
        {
            if (GroupRecord* still = RecordOf(r, id))
            {
                still->detachedFrom = 0; // nowhere to go back to: a squad of its own for the planner
                still->lockedUntil = -1.0e9f;
            }
        }
    }
}

// The commander's (a client's) detach and merge orders.
bool SquadRequest(Referee& r, int side, const std::string& kind, const GameArrayType& args)
{
    if (kind == "detach" && args.Size() >= 1)
    {
        const std::string why = DetachFor(r, side, dyn_cast<Person>(GetObject(args[0])), nullptr);
        if (!why.empty())
            Radio(r, side, "Commander, he cannot be detached: " + why + ".");
        return true;
    }
    if (kind == "merge" && args.Size() >= 1 && args[0].GetType() == GameArray)
    {
        std::vector<int> ids;
        const GameArrayType& list = args[0];
        for (int i = 0; i < list.Size(); i++)
            ids.push_back(static_cast<int>(Num(list, i)));
        const std::string why = MergeFor(r, side, ids);
        if (!why.empty())
            Radio(r, side, "Commander, they cannot be merged: " + why + ".");
        return true;
    }
    return false;
}
