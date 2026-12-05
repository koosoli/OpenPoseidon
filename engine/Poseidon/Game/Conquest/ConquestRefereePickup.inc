// SPDX-License-Identifier: GPL-3.0-or-later
// A helicopter told to take the soldiers below it aboard, included by ConquestReferee.cpp inside its anonymous
// namespace after ConquestRefereeOrders.inc (owner, 2026-10-28: "I told the helicopter to take in the soldiers below
// it and not take off until everyone is in the chopper; it replies copy, but where to, name the town").
//
// The helicopter sets down where it is; the side's squads on foot within reach, as many as it seats, get in; it does
// not lift off until every one of them is aboard (stragglers after a minute are put in). Then it flies where it was
// told (a town, or the HQ), or waits for the commander's next order.

constexpr float PickupReach = 300.0f;   // metres round the helicopter a squad is "below it"
constexpr float PickupPutIn = 60.0f;    // seconds before the men still outside are put in
constexpr float PickupGiveUp = 180.0f;  // seconds before it gives up waiting

Transport* HelicopterOf(AIGroup* grp)
{
    if (!grp)
        return nullptr;
    for (int v = 0; v < grp->NVehicles(); v++)
        if (Transport* t = grp->GetVehicle(v); t && dynamic_cast<Helicopter*>(t) && !t->IsDammageDestroyed())
            return t;
    return nullptr;
}

// The squad's men, alive.
std::vector<Person*> AliveMen(AIGroup* grp)
{
    std::vector<Person*> men;
    for (int id = 1; grp && id <= MAX_UNITS_PER_GROUP; id++)
        if (AIUnit* u = grp->UnitWithID(id); u && u->GetLifeState() == AIUnit::LSAlive && u->GetPerson())
            men.push_back(u->GetPerson());
    return men;
}

// The order: "" when it is under way, else why not. `dest` an objective to fly to once all are aboard (-1: none).
std::string PickupFor(Referee& r, GroupRecord& rec, int dest, float now)
{
    AIGroup* grp = rec.group;
    Transport* heli = HelicopterOf(grp);
    if (!heli)
        return "we have no helicopter";
    int seats = heli->GetMaxManCargo() - heli->GetManCargoSize();
    const Vector3 at = heli->Position();
    std::vector<std::pair<float, GroupRecord*>> near;
    for (GroupRecord& other : r.groups)
    {
        AIGroup* g = other.group;
        if (&other == &rec || other.side != rec.side || !g || !g->Leader() || HelicopterOf(g) || other.shipHeli)
            continue;
        const std::vector<Person*> men = AliveMen(g);
        bool onFoot = !men.empty();
        for (Person* p : men)
            onFoot = onFoot && p->Brain() && !p->Brain()->GetVehicleIn();
        const float d = std::hypot(g->Leader()->Position().X() - at.X(), g->Leader()->Position().Z() - at.Z());
        if (onFoot && d <= PickupReach)
            near.push_back({d, &other});
    }
    if (near.empty())
        return "there is nobody on foot below us to take";
    std::sort(near.begin(), near.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    rec.pickup.clear();
    for (const auto& [d, other] : near)
    {
        const int men = static_cast<int>(AliveMen(other->group).size());
        if (men > seats)
            continue;
        seats -= men;
        rec.pickup.push_back(other->id);
        other->lockedUntil = now + HumanLockSeconds;
        other->task = TaskKind::None;
        other->duty = other->operation = 0;
        RunWith("{_x assignAsCargo _p; [_x] orderGetIn true} forEach units _o", GameValueExt(other->group), GameValueExt(heli), RString());
    }
    if (rec.pickup.empty())
        return "the squads below are too many for our seats";
    rec.pickupDest = dest;
    rec.pickupSince = now;
    rec.lockedUntil = now + HumanLockSeconds;
    rec.task = TaskKind::None;
    rec.duty = rec.operation = 0;
    heli->LandStarted(Transport::LMLand);
    std::string names;
    for (const int id : rec.pickup)
        names += (names.empty() ? "" : ", ") + Callsign(id);
    WarLog(Name(rec.side) + " " + Callsign(rec.id) + " picks up " + names);
    return "";
}

// Every second: a helicopter waiting for its passengers stays down until all are in, then flies on.
void StepPickups(Referee& r, float now)
{
    for (GroupRecord& rec : r.groups)
    {
        if (rec.pickup.empty())
            continue;
        Transport* heli = HelicopterOf(rec.group);
        if (!heli)
        {
            rec.pickup.clear();
            continue;
        }
        bool all = true;
        int outside = 0;
        for (const int id : rec.pickup)
            for (GroupRecord& other : r.groups)
                if (other.id == id)
                    for (Person* p : AliveMen(other.group))
                        if (!p->Brain() || p->Brain()->GetVehicleIn() != heli)
                        {
                            all = false;
                            outside++;
                            // a minute on: the men still outside and near are put in (they circled it)
                            if (now - rec.pickupSince > PickupPutIn &&
                                std::hypot(p->Position().X() - heli->Position().X(), p->Position().Z() - heli->Position().Z()) < 150.0f)
                                RunWith("_o moveInCargo _p", GameValueExt(static_cast<EntityAI*>(p)), GameValueExt(heli), RString());
                        }
        if (all)
        {
            const int dest = rec.pickupDest;
            rec.pickup.clear();
            if (dest >= 0 && dest < static_cast<int>(r.war.defs.size()))
            {
                rec.task = TaskKind::Move;
                rec.objective = -1;
                OrderPoint(rec, Ground(r.war.defs[dest].x, r.war.defs[dest].y), now);
                SquadReport(r, rec, ReportIdle, "All aboard. Lifting off for " + r.war.defs[dest].name + ".", true);
            }
            else
                SquadReport(r, rec, ReportIdle, "All aboard. Where do we take them?", true);
            continue;
        }
        if (now - rec.pickupSince > PickupGiveUp)
        {
            rec.pickup.clear();
            SquadReport(r, rec, ReportStuck, std::to_string(outside) + " men did not make it aboard. Please advise.", true);
            continue;
        }
        if (heli->Position().Y() - GLandscape->SurfaceY(heli->Position().X(), heli->Position().Z()) > 3.0f)
            heli->LandStarted(Transport::LMLand); // stay down until they are in
    }
}
