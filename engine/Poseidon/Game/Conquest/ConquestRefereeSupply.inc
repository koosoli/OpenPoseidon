// SPDX-License-Identifier: GPL-3.0-or-later
// Conquest's supply lines, included by ConquestReferee.cpp inside its anonymous namespace.
//
// A side's HQ spends the side's pool (the towns' income goes there). Every other base it holds keeps its
// own stock: deploying a squad there costs that stock, and so does gear from its arsenal. A base's stock
// barely grows by itself (SupplyTrickle a minute) and is lost when the base changes hands, so supplies
// reach the front by truck: supply squads (role "supply": a crew in an ammunition truck) load at the HQ,
// drive to the base that needs them most, unload and come back. A truck destroyed on the way loses its
// load. Every side keeps one truck for every three bases (at most three), under the AI or a human
// commander, and the trucks run by themselves.

constexpr float SupplyLoad = 300.0f;     // what one truck carries
constexpr float SupplyReserve = 150.0f;  // the HQ keeps this much for itself when loading
constexpr float SupplyMinLoad = 150.0f;  // a truck waits at the HQ for at least this much
constexpr float SupplyTrickle = 2.0f;    // a base's own supplies a minute
constexpr float SupplyArrive = 60.0f;    // metres from the post: unloaded
constexpr int MaxSupplyTrucks = 3;

bool IsSupply(const Referee& r, const GroupRecord& rec)
{
    if (rec.truckless)
        return false; // its truck is gone: the crew fights on foot
    return rec.supplyDuty ||
           (rec.type >= 0 && rec.type < static_cast<int>(r.config.squads.size()) && r.config.squads[rec.type].role == "supply");
}

// A base the commander picked for this truck (its tent's card, or a right click on the base): valid while
// the side holds it and it is not the HQ.
bool PinValid(const Referee& r, const GroupRecord& rec)
{
    const int o = rec.supplyPin;
    return o >= 0 && o < static_cast<int>(r.war.defs.size()) && r.war.states[o].owner == rec.side &&
           r.war.defs[o].kind != ObjectiveKind::HQ;
}

// The side's HQ it still holds (its first), or -1.
int HqOf(const Referee& r, int side)
{
    for (size_t o = 0; o < r.war.defs.size(); o++)
        if (r.war.defs[o].kind == ObjectiveKind::HQ && r.war.states[o].owner == side)
            return static_cast<int>(o);
    return -1;
}

// What can be spent at base `o`: the side's pool at its HQ, the base's own stock elsewhere.
float& Budget(Referee& r, int side, int o)
{
    if (o < 0 || o >= static_cast<int>(r.war.defs.size()) || r.war.defs[o].kind == ObjectiveKind::HQ)
        return r.war.pool[side];
    return r.war.states[o].stock;
}

float BudgetAt(const Referee& r, int side, int o)
{
    if (o < 0 || o >= static_cast<int>(r.war.defs.size()) || r.war.defs[o].kind == ObjectiveKind::HQ)
        return r.war.pool[side];
    return r.war.states[o].stock;
}

int SupplyType(const Referee& r)
{
    for (size_t t = 0; t < r.config.squads.size(); t++)
        if (r.config.squads[t].role == "supply")
            return static_cast<int>(t);
    return -1;
}

constexpr float SupplyWanted = 400.0f; // a base this well stocked needs no truck
constexpr int SupplyStops = 3;         // a run serves this many bases at most
constexpr float SupplyPerStop = 100.0f; // ... each getting at least this much (a 51-supply run to three bases
                                        // delivered 17 each, nothing a base could build with: 2026-10-27 soak)

// An empty supply truck of `side` waits at its HQ for a load: the AI's own production there lets it have one
// first. The AI spent its pool on squads as fast as it came in, so its trucks left with scraps and no front base
// ever had the supplies for a gun or a barracks (2026-10-27 soaks).
bool TruckWaiting(const Referee& r, int side)
{
    const int hq = HqOf(r, side);
    for (const GroupRecord& rec : r.groups)
        if (rec.side == side && rec.group && IsSupply(r, rec) && !rec.truckless && rec.supplyState == 0 && rec.supplyLoad <= 0.0f &&
            hq >= 0 && rec.group->Leader() &&
            std::hypot(rec.group->Leader()->Position().X() - r.war.defs[hq].x, rec.group->Leader()->Position().Z() - r.war.defs[hq].y) <
                r.war.defs[hq].radius + 100.0f)
            return true;
    return false;
}

bool Bound(const GroupRecord& rec, int o)
{
    return rec.supplyState == 1 && std::any_of(rec.supplyRoute.begin(), rec.supplyRoute.end(),
                                               [o](const std::pair<int, float>& s) { return s.first == o; });
}

// A run from the HQ (owner's proposal, 2026-10-27: "one supply squad should serve several villages on the same
// journey"): up to three bases short of supplies -- front bases first, none contested or already served by
// another truck -- the load shared out by how short each is (so the first stop does not take it all), the
// stops in the order of one round trip.
std::vector<std::pair<int, float>> PlanRoute(const Referee& r, int side, int hq, float load, const GroupRecord* self)
{
    struct Need
    {
        int base;
        float shortBy;
        float score;
    };
    std::vector<Need> needs;
    // The commander's say (owner, 2026-10-28: "an option so that the commander can decide if supplies should remain
    // at the HQ, and what town he wants supplies in, if any"). A truck he sends himself goes all the same (PinValid).
    const bool human = side == r.playerSide;
    if (human && r.supplyMode[side] == 1)
        return {};
    for (size_t o = 0; o < r.war.defs.size(); o++)
    {
        if (human && r.supplyMode[side] == 2 && (o >= r.supplyWant.size() || !r.supplyWant[o]))
            continue;
        const ObjectiveDef& d = r.war.defs[o];
        const ObjectiveState& st = r.war.states[o];
        if (static_cast<int>(o) == hq || d.kind == ObjectiveKind::HQ || st.owner != side || st.contested || d.island)
            continue; // (no truck reaches an island outpost)
        if (std::any_of(r.groups.begin(), r.groups.end(),
                        [&](const GroupRecord& other) { return &other != self && other.side == side && Bound(other, static_cast<int>(o)); }))
            continue;
        const float shortBy = SupplyWanted - st.stock;
        if (shortBy < 40.0f)
            continue;
        bool front = false;
        for (int n : d.neighbours)
            front |= r.war.states[n].owner != side;
        needs.push_back({static_cast<int>(o), shortBy, shortBy * (front ? 1.5f : 1.0f)});
    }
    std::sort(needs.begin(), needs.end(), [](const Need& a, const Need& b) { return a.score > b.score; });
    const size_t stops = static_cast<size_t>(std::clamp(static_cast<int>(load / SupplyPerStop), 1, SupplyStops));
    if (needs.size() > stops)
        needs.resize(stops);
    float total = 0.0f;
    for (const Need& n : needs)
        total += n.shortBy;
    std::vector<std::pair<int, float>> route;
    float x = hq >= 0 ? r.war.defs[hq].x : 0.0f, y = hq >= 0 ? r.war.defs[hq].y : 0.0f;
    while (!needs.empty())
    {
        size_t next = 0;
        for (size_t i = 1; i < needs.size(); i++)
            if (std::hypot(r.war.defs[needs[i].base].x - x, r.war.defs[needs[i].base].y - y) <
                std::hypot(r.war.defs[needs[next].base].x - x, r.war.defs[needs[next].base].y - y))
                next = i;
        const Need n = needs[next];
        needs.erase(needs.begin() + static_cast<std::ptrdiff_t>(next));
        route.emplace_back(n.base, std::round(load * n.shortBy / total));
        x = r.war.defs[n.base].x;
        y = r.war.defs[n.base].y;
    }
    // Rounding: the last stop takes what is left.
    if (!route.empty())
    {
        float shared = 0.0f;
        for (size_t i = 0; i + 1 < route.size(); i++)
            shared += route[i].second;
        route.back().second = std::max(0.0f, load - shared);
    }
    return route;
}

// The base a loaded truck should go to: the one that needs it most -- little stock, near the front --
// and that no other truck of the side is already bringing supplies to.
int NeediestBase(const Referee& r, int side, int hq, const GroupRecord* self)
{
    int best = -1;
    float bestScore = 1.0e9f;
    for (size_t o = 0; o < r.war.defs.size(); o++)
    {
        const ObjectiveDef& d = r.war.defs[o];
        if (static_cast<int>(o) == hq || d.kind == ObjectiveKind::HQ || r.war.states[o].owner != side || d.island)
            continue;
        bool taken = false;
        for (const GroupRecord& other : r.groups)
            if (&other != self && other.side == side && Bound(other, static_cast<int>(o)))
                taken = true;
        if (taken)
            continue;
        bool front = false;
        for (int n : d.neighbours)
            if (r.war.states[n].owner != side)
                front = true;
        const float far = hq >= 0 ? std::hypot(d.x - r.war.defs[hq].x, d.y - r.war.defs[hq].y) : 0.0f;
        const float score = r.war.states[o].stock + (front ? 0.0f : 200.0f) + far / 40.0f;
        if (score < bestScore)
        {
            bestScore = score;
            best = static_cast<int>(o);
        }
    }
    return best;
}

// A supply squad without its truck (destroyed, or stuck for good and left behind): the load is lost, and the
// crew joins the fight on foot rather than standing at the HQ for the rest of the war. The commander buys
// another truck (KeepSupplyTrucks counts only squads that still have one).
void LoseTruck(Referee& r, GroupRecord& rec, float now, bool abandoned)
{
    if (rec.side >= 0 && rec.side < MaxSides)
        r.truckLostAt[rec.side] = now; // the next runs go escorted (AiEscorts)
    AIGroup* grp = rec.group;
    if (abandoned && grp)
    {
        std::vector<Transport*> trucks;
        for (int v = 0; v < grp->NVehicles(); v++)
            if (Transport* t = grp->GetVehicle(v))
                trucks.push_back(t);
        for (int id = 1; id <= MAX_UNITS_PER_GROUP; id++)
            if (AIUnit* unit = grp->UnitWithID(id); unit && !unit->IsFreeSoldier())
                unit->OrderGetIn(false);
        for (Transport* t : trucks)
            grp->UnassignVehicle(t); // leaveVehicle: see TrackGroups
        grp->GetInVehicles();
    }
    const std::string load = rec.supplyLoad > 0.0f
                                 ? " with " + std::to_string(static_cast<int>(rec.supplyLoad)) + " supplies"
                                 : std::string();
    WarLog(Name(rec.side) + " supply truck " + Callsign(rec.id) + (abandoned ? " stuck for good, left behind" : " lost") +
           load + ": the crew fights on foot");
    if (!load.empty())
        Radio(r, rec.side, Callsign(rec.id) + (abandoned ? ": the truck is stuck, we leave it" : " is down") +
                               ": the supplies are lost.");
    rec.supplyLoad = 0.0f;
    rec.supplyState = 0;
    rec.supplyTarget = -1;
    rec.supplyPin = -1;
    rec.supplyDuty = false;
    rec.truckless = true;
    rec.task = TaskKind::None;
    rec.objective = -1;
    rec.lockedUntil = -1.0e9f; // SupplyMove held it for the supply line; the planner has it now
    rec.holding = false;
    rec.onFoot = true;
    r.replan[rec.side] = true;
    (void)now;
}

void SupplyMove(GroupRecord& rec, const ObjectiveDef& d, float now)
{
    rec.task = TaskKind::Move;
    rec.objective = -1;
    rec.lockedUntil = 1.0e9f; // its own orders: the planner leaves supply squads alone
    OrderPoint(rec, Ground(d.x + 12.0f, d.y - 12.0f), now);
}

// Once a tick: the trickle, and every supply squad's run (0 at the HQ, 1 loaded and on the way, 2 back).
void StepSupply(Referee& r, float dt, float now)
{
    for (size_t o = 0; o < r.war.defs.size(); o++)
        if (r.war.defs[o].kind != ObjectiveKind::HQ && r.war.states[o].owner != NoSide)
            r.war.states[o].stock += SupplyTrickle * dt / 60.0f;
    for (GroupRecord& rec : r.groups)
    {
        AIGroup* grp = rec.group;
        if (!IsSupply(r, rec) || !grp || !grp->Leader())
            continue;
        // The truck: lost (and its load with it) when it is destroyed.
        Transport* truck = nullptr;
        for (int v = 0; v < grp->NVehicles(); v++)
            if (Transport* t = grp->GetVehicle(v); t && !t->IsDammageDestroyed())
                truck = t;
        if (!truck)
        {
            LoseTruck(r, rec, now, false);
            continue;
        }
        const int hq = HqOf(r, rec.side);
        const Vector3 at = truck->Position();
        const auto near = [&](int o)
        { return o >= 0 && std::hypot(at.X() - r.war.defs[o].x, at.Z() - r.war.defs[o].y) < r.war.defs[o].radius; };
        if (rec.supplyState == 1 && PinValid(r, rec) && rec.supplyPin != rec.supplyTarget)
        {
            rec.supplyRoute = {{rec.supplyPin, rec.supplyLoad}}; // the commander sent it elsewhere: all of it there
            rec.supplyTarget = rec.supplyPin;
            SupplyMove(rec, r.war.defs[rec.supplyTarget], now);
        }
        if (rec.supplyState == 1)
        {
            // The next stop: delivered there, or skipped when lost or fought over meanwhile (its share goes on
            // to the next stop); after the last, home with whatever is left.
            const auto onward = [&](const char* why)
            {
                const std::pair<int, float> stop = rec.supplyRoute.empty() ? std::make_pair(rec.supplyTarget, 0.0f) : rec.supplyRoute.front();
                if (!rec.supplyRoute.empty())
                    rec.supplyRoute.erase(rec.supplyRoute.begin());
                if (why && stop.first >= 0)
                {
                    WarLog(Name(rec.side) + " supply truck " + Callsign(rec.id) + " skips " + r.war.defs[stop.first].name + " (" + why + ")");
                    if (!rec.supplyRoute.empty())
                        rec.supplyRoute.front().second += stop.second;
                }
                if (!rec.supplyRoute.empty() && rec.supplyLoad > 0.5f)
                {
                    rec.supplyTarget = rec.supplyRoute.front().first;
                    SupplyMove(rec, r.war.defs[rec.supplyTarget], now);
                    return;
                }
                rec.supplyRoute.clear();
                rec.supplyState = 2;
                if (hq >= 0)
                    SupplyMove(rec, r.war.defs[hq], now);
            };
            if (rec.supplyRoute.empty() && rec.supplyTarget >= 0)
                rec.supplyRoute = {{rec.supplyTarget, rec.supplyLoad}}; // a run planned before routes
            const int o = rec.supplyTarget;
            if (o < 0 || r.war.states[o].owner != rec.side)
            {
                onward("lost to the enemy");
                continue;
            }
            if (r.war.states[o].contested)
            {
                onward("fought over");
                continue;
            }
            if (std::hypot(at.X() - r.war.defs[o].x, at.Z() - r.war.defs[o].y) < SupplyArrive + 40.0f)
            {
                const float share = rec.supplyRoute.size() <= 1 ? rec.supplyLoad : std::min(rec.supplyLoad, rec.supplyRoute.front().second);
                r.war.states[o].stock += share;
                rec.supplyLoad -= share;
                WarLog(Name(rec.side) + " supply truck " + Callsign(rec.id) + " delivered " +
                       std::to_string(static_cast<int>(share)) + " to " + r.war.defs[o].name);
                Radio(r, rec.side, Callsign(rec.id) + ": " + std::to_string(static_cast<int>(share)) + " supplies delivered to " +
                                       r.war.defs[o].name + ".");
                if (rec.supplyPin == o)
                    rec.supplyPin = -1;
                onward(nullptr);
            }
            continue;
        }
        if (hq < 0)
            continue;
        if (rec.supplyState == 2 && !near(hq))
            continue; // on the way back
        rec.supplyState = 0;
        // At the HQ: load what it carries back first, else from the pool, and go where it is needed.
        if (rec.supplyLoad <= 0.0f)
        {
            const float load = std::min(SupplyLoad, r.war.pool[rec.side] - SupplyReserve);
            if (load < SupplyMinLoad)
                continue; // the HQ is short itself: wait (an AI HQ's own production waits for the truck, TruckWaiting)
            const std::vector<std::pair<int, float>> route = PinValid(r, rec) ? std::vector<std::pair<int, float>>{{rec.supplyPin, load}}
                                                                              : PlanRoute(r, rec.side, hq, load, &rec);
            if (route.empty())
                continue; // nothing to supply
            r.war.pool[rec.side] -= load;
            Ledger(r, rec.side, Cost::Trucks, -load);
            rec.supplyLoad = load;
            rec.supplyRoute = route;
            // Said on the radio: these loads were the supplies the commander lost without ordering anything.
            std::string stops;
            for (const auto& [base, amount] : route)
                stops += (stops.empty() ? "" : ", ") + r.war.defs[base].name;
            Radio(r, rec.side, "HQ: supply truck " + Callsign(rec.id) + " loads " + std::to_string(static_cast<int>(load)) +
                                   " for " + stops + ".");
        }
        else
            rec.supplyRoute = PinValid(r, rec) ? std::vector<std::pair<int, float>>{{rec.supplyPin, rec.supplyLoad}}
                                               : PlanRoute(r, rec.side, hq, rec.supplyLoad, &rec);
        if (rec.supplyRoute.empty())
            continue;
        rec.supplyTarget = rec.supplyRoute.front().first;
        rec.supplyState = 1;
        SupplyMove(rec, r.war.defs[rec.supplyTarget], now);
        std::string stops;
        for (const auto& [base, share] : rec.supplyRoute)
            stops += (stops.empty() ? "" : ", ") + r.war.defs[base].name + " " + std::to_string(static_cast<int>(share));
        WarLog(Name(rec.side) + " supply truck " + Callsign(rec.id) + " takes " +
               std::to_string(static_cast<int>(rec.supplyLoad)) + ": " + stops);
    }
}

// An AI commander's supply line: one truck for every three bases it holds beyond the HQ, at most three.
bool KeepSupplyTrucks(Referee& r, int side, float now)
{
    const int type = SupplyType(r);
    const int hq = HqOf(r, side);
    if (type < 0 || hq < 0 || r.config.squads[type].classes[side].empty())
        return false;
    int bases = 0, trucks = 0;
    for (size_t o = 0; o < r.war.defs.size(); o++)
        if (r.war.states[o].owner == side && r.war.defs[o].kind != ObjectiveKind::HQ && !r.war.defs[o].island)
            bases++;
    for (const GroupRecord& rec : r.groups)
        if (rec.side == side && IsSupply(r, rec))
            trucks++;
    const int want = std::min(MaxSupplyTrucks, (bases + 2) / 3);
    if (trucks >= want || r.war.pool[side] < r.config.squads[type].cost + SupplyReserve ||
        !SpawnEligible(r.war, side, hq, now, r.tuning))
        return false;
    if (!SpawnSquad(r, side, hq, false, type))
        return false;
    WarLog(Name(side) + " bought a supply truck at " + r.war.defs[hq].name + " (" + std::to_string(bases) + " bases to supply)");
    return true;
}

// The magazines an arsenal weapon fires: the first of each muzzle's magazines[] (an M16 with its grenade
// launcher brings both kinds; a launcher's own rockets, "this", carry its name). Empty for a weapon without
// ammunition (binoculars).
std::vector<std::string> WeaponMagazines(const std::string& weapon)
{
    std::vector<std::string> out;
    const ParamEntry* w = (Pars >> "CfgWeapons").FindEntry(weapon.c_str());
    if (!w || !w->IsClass())
        return out;
    const auto first = [&](const ParamEntry& e)
    {
        const ParamEntry* list = e.FindEntry("magazines");
        if (!list || !list->IsArray() || list->GetSize() == 0)
            return;
        const RStringB name = (*list)[0];
        // "this": the magazine named after the weapon (or muzzle) itself, as Weapons.cpp reads it.
        const std::string magazine = _stricmp(static_cast<const char*>(name), "this") == 0
                                         ? std::string(static_cast<const char*>(e.GetName()))
                                         : std::string(static_cast<const char*>(name));
        if (!magazine.empty() && std::find(out.begin(), out.end(), magazine) == out.end())
            out.push_back(magazine);
    };
    const ParamEntry* muzzles = w->FindEntry("muzzles");
    if (!muzzles || !muzzles->IsArray() || muzzles->GetSize() == 0)
    {
        first(*w);
        return out;
    }
    for (int i = 0; i < muzzles->GetSize(); i++)
    {
        const RStringB name = (*muzzles)[i];
        const ParamEntry* m = _stricmp(static_cast<const char*>(name), "this") == 0 ? w : w->FindEntry(name);
        if (m && m->IsClass())
            first(*m);
    }
    return out;
}
