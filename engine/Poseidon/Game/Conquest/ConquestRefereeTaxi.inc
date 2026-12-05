// SPDX-License-Identifier: GPL-3.0-or-later
// A helicopter for a long way on foot (owner, 2026-10-27: "if they have long distances, they can ask for a
// helicopter to bring them to where they want to go, landing in a safe zone"). Included by ConquestReferee.cpp
// inside its anonymous namespace, after ConquestRefereeMove.inc (the ferry it ends as).
//
// A squad on foot, far from where it is going and not in a fight, asks HQ. An HQ with a helipad standing and
// the supplies sends a transport helicopter (the side's air assault type) with a pilot: it lands by the squad,
// the squad boards, it flies to a safe landing zone -- the town the squad is going to when that is the side's
// and quiet, else a base of the side near it, else a stand-off point short of it with no enemy known near --
// and lands, the squad gets out and goes on, and the helicopter flies home as a ferry (TrackFerry stands it
// down). A pilot shot down, or a squad that does not get in, ends the trip and the squad walks.

constexpr float TaxiDistance = 2500.0f; // a squad this far from where it is going asks for a helicopter
constexpr float TaxiCost = 0.0f;        // free: the side's own helicopter (owner, 2026-10-28: "taxi rides should not cost anything")
constexpr int TaxiPerSide = 2;          // helicopters on taxi duty at once
constexpr float TaxiAskAgain = 300.0f;  // a squad that was refused (or set down) asks again after this

// An open, level spot near (x, y) for a helicopter to set down on, within `reach`: dry ground in a map cell with no
// forest, no hard obstacles and a gentle slope (owner, 2026-10-28: "helicopter pick-ups sometimes get stuck, so they
// should make a rendezvous where the helicopter can land"). False when there is none.
bool OpenLanding(float x, float y, float reach, float& lx, float& ly)
{
    if (!GLandscape)
        return false;
    for (float ring = 0.0f; ring <= reach; ring += 40.0f)
    {
        const int steps = ring < 1.0f ? 1 : std::max(8, static_cast<int>(ring / 30.0f));
        for (int k = 0; k < steps; k++)
        {
            const float a = static_cast<float>(k) * 6.2831853f / static_cast<float>(steps);
            const float px = x + std::cos(a) * ring, py = y + std::sin(a) * ring;
            const int gx = static_cast<int>(px / LandGrid), gy = static_cast<int>(py / LandGrid);
            if (gx < 0 || gy < 0 || gx >= LandRange || gy >= LandRange || GLandscape->SurfaceY(px, py) < 1.0f)
                continue;
            const GeographyInfo geo = GLandscape->GetGeography(gx, gy);
            if (geo.u.waterDepth == 0 && !geo.u.full && !geo.u.forestInner && !geo.u.forestOuter && geo.u.howManyHardObjects == 0 &&
                geo.u.gradient <= 1)
            {
                lx = px;
                ly = py;
                return true;
            }
        }
    }
    return false;
}

// Where `side` may set a squad down for (tx, ty): no enemy it knows of within 500 m.
bool SafeZone(int side, float x, float y)
{
    for (const Contact& c : KnownEnemies(side))
        if (c.age <= 180.0f && std::hypot(c.x - x, c.y - y) < 500.0f)
            return false;
    return true;
}

// The landing zone for a squad going to (tx, ty) from (sx, sy). False when none is safe.
bool LandingZone(const Referee& r, int side, float sx, float sy, float tx, float ty, float& lx, float& ly)
{
    float best = 1.0e9f;
    for (size_t o = 0; o < r.war.defs.size(); o++)
    {
        const ObjectiveDef& d = r.war.defs[o];
        const float dist = std::hypot(d.x - tx, d.y - ty);
        if (r.war.states[o].owner != side || r.war.states[o].contested || dist > 2000.0f || dist >= best ||
            !SafeZone(side, d.x, d.y))
            continue;
        best = dist;
        lx = d.x + 40.0f; // beside the post, not on the tent
        ly = d.y + 40.0f;
    }
    // A stand-off point 700 m short of the target, on the squad's side of it.
    const float len = std::max(1.0f, std::hypot(sx - tx, sy - ty));
    const float px = tx + (sx - tx) / len * 700.0f, py = ty + (sy - ty) / len * 700.0f;
    if (best > 900.0f && GLandscape && GLandscape->SurfaceY(px, py) > 3.0f && SafeZone(side, px, py))
    {
        lx = px;
        ly = py;
        return true;
    }
    return best < 1.0e9f;
}

std::string HelicopterClass(const Referee& r, int side, RString* pilot)
{
    for (const SquadDef& d : r.config.squads)
        if (d.role == "air" && !d.vehicles[side].empty() && !d.classes[side].empty())
        {
            if (pilot)
                *pilot = d.classes[side].front();
            return static_cast<const char*>(d.vehicles[side].front());
        }
    return std::string();
}

Transport* TaxiHelicopter(const GroupRecord& pilot)
{
    AIGroup* grp = pilot.group;
    if (!grp)
        return nullptr;
    for (int v = 0; v < grp->NVehicles(); v++)
        if (Transport* t = grp->GetVehicle(v); t && !t->IsDammageDestroyed())
            return t;
    return nullptr;
}

// The trip ends (done, or it could not be done): the squad goes on by itself, the helicopter home.
void EndTaxi(Referee& r, GroupRecord& pilot, GroupRecord* squad, float now, const std::string& why)
{
    if (squad)
    {
        RunWith("{unassignVehicle _x} forEach units _o", GameValueExt(squad->group.GetLink()), GameValue(), RString());
        squad->taxi = 0;
        squad->taxiAt = now; // not again at once
        squad->orderedAt = -1.0e9f; // TrackGroups orders it on again
        squad->bestAt = now;
        WarLog(Name(squad->side) + " " + Callsign(squad->id) + " helicopter trip: " + why);
    }
    pilot.taxiFor = 0;
    const int hq = HqOf(r, pilot.side);
    pilot.destination = hq >= 0 ? ParkingSlot(r, pilot.side, hq, true) : pilot.destination;
    pilot.landing = false;
    pilot.orderedAt = now;
    pilot.bestAt = now;
    if (AIGroup* grp = pilot.group; grp && grp->MainSubgroup())
        grp->Move(grp->MainSubgroup(), pilot.destination, Command::Undefined);
}

// Once a tick, for a squad that might ask: send a helicopter when it should have one.
// `asked`: the player, leading this squad, asked HQ for it (tester, 2026-10-31: "as squad leader I should be able
// to ask HQ for support, for a boat to an island"): no wait since the last, any distance, in a fight or not.
void AskTaxi(Referee& r, GroupRecord& rec, float now, std::vector<GroupRecord>& born, bool asked = false)
{
    AIGroup* grp = rec.group;
    if (rec.taxi || (!asked && now - rec.taxiAt < TaxiAskAgain) || !grp || !grp->Leader() || (PlayerLeads(grp) && !asked) ||
        rec.shipHeli || IsSupply(r, rec) || rec.gunPost >= 0 || rec.ferry || rec.detachedFrom || (!asked && Fighting(rec, now)))
        return;
    // A squad with vehicles of its own drives -- unless it is on an island, where only an aircraft or a boat gets
    // it anywhere: its trucks are left behind and it asks for a helicopter (a squad stuck on an island with a truck
    // drove to the shore, got in and out and tried to swim, owner 2026-10-28).
    const bool onIsland = IslandUnder(r, grp->Leader()->Position().X(), grp->Leader()->Position().Z()) >= 0;
    bool lift = false;
    for (int v = 0; v < grp->NVehicles(); v++)
        if (const Transport* t = grp->GetVehicle(v); t && (dynamic_cast<const Helicopter*>(t) || t->AsShip()))
            lift = true;
    if (!asked && grp->NVehicles() > 0 && (!onIsland || lift))
        return; // (asked for: it flies whatever the squad has)
    float tx = 0.0f, ty = 0.0f;
    if (rec.task == TaskKind::Move)
    {
        tx = rec.destination.X();
        ty = rec.destination.Z();
    }
    else if (rec.task != TaskKind::None && rec.objective >= 0)
    {
        tx = r.war.defs[rec.objective].x;
        ty = r.war.defs[rec.objective].y;
    }
    else
        return;
    const Vector3 at = grp->Leader()->Position();
    // An island outpost, to it or off it: over the water whatever the distance (ConquestRefereeIslands.inc). A squad
    // that took one and had no helicopter of its own stood there for the rest of the war.
    const bool island = rec.task != TaskKind::Move && rec.objective >= 0 && r.war.defs[rec.objective].island;
    const int on = IslandUnder(r, at.X(), at.Z());
    const bool offIsland = on >= 0 && on != rec.objective;
    if (std::hypot(at.X() - tx, at.Z() - ty) < (asked ? 300.0f : island || offIsland ? 250.0f : TaxiDistance))
        return;
    rec.taxiAt = now; // asked: whatever the answer, not again for a while
    const int hq = HqOf(r, rec.side);
    int busy = 0;
    for (const GroupRecord& g : r.groups)
        busy += g.side == rec.side && g.taxiFor ? 1 : 0;
    RString pilotClass;
    const std::string heliClass = HelicopterClass(r, rec.side, &pilotClass);
    float lx = 0.0f, ly = 0.0f;
    if (hq < 0 || !HasStructure(r, hq, Helipad) || busy >= TaxiPerSide || r.war.pool[rec.side] < TaxiCost || heliClass.empty() ||
        static_cast<int>(grp->NUnits()) > 8 ||
        !(island ? IslandZone(r, rec.objective, lx, ly) : LandingZone(r, rec.side, at.X(), at.Z(), tx, ty, lx, ly)))
        return;
    // Off an island: what it drove there is left behind.
    while (onIsland && grp->NVehicles() > 0)
        grp->UnassignVehicle(grp->GetVehicle(0));
    // The helicopter and its pilot, at the HQ's helipad.
    AICenter* center = Center(rec.side);
    GameState* gs = GWorld->GetGameState();
    if (!center || !gs)
        return;
    Vector3 pad = ParkingSlot(r, rec.side, hq, true);
    for (const Structure& st : r.structures)
        if (const EntityAI* o = st.object; st.base == hq && st.kind == Helipad && o && !o->IsDammageDestroyed())
            pad = o->Position();
    EntityAI* heliObject = CreateVehicleAt(RString(heliClass.c_str()), pad.X(), pad.Z());
    Transport* heli = dyn_cast<Transport>(heliObject);
    if (!heli)
        return;
    Ref<AIGroup> group = new AIGroup();
    center->AddGroup(group);
    group->AddFirstWaypoint(pad);
    Mission mis;
    mis._action = Mission::Arcade;
    center->SendMission(group, mis);
    GetNetworkManager().CreateObject(group);
    GameValue args = gs->CreateGameValue(GameArray);
    GameArrayType& a = args;
    a.Add(GameValue(pilotClass));
    a.Add(Position(pad.X() + 8.0f, pad.Z() + 8.0f, 0.0f));
    AIUnit* brain = nullptr;
    if (Person* man = dyn_cast<Person>(GetObject(A1UnitCreate(gs, GameValueExt(group.GetRef()), args))))
        brain = man->Brain();
    if (!brain)
    {
        group->RemoveFromCenter();
        RunWith("deleteVehicle _o", GameValueExt(heliObject), GameValue(), RString());
        return;
    }
    for (EntityAI* e : {static_cast<EntityAI*>(brain->GetPerson()), heliObject})
    {
        UnitRecord u;
        u.unit = e;
        u.side = rec.side;
        u.vehicle = e == heliObject;
        r.units.push_back(u);
    }
    group->AddVehicle(heli);
    brain->AssignAsDriver(heli);
    // Seated at once, as the paradrop's pilot is: told to get in, he stood beside it and never did (2026-11-04 probe).
    RunWith("_o moveInDriver _p", GameValueExt(brain->GetPerson()), GameValueExt(heliObject), RString());
    group->GetInVehicles();
    r.war.pool[rec.side] -= TaxiCost;
    Ledger(r, rec.side, Cost::Taxi, -TaxiCost);
    GroupRecord pilot;
    pilot.id = r.nextGroupId++;
    pilot.side = rec.side;
    pilot.type = -1; // no squad's price comes back when it is stood down
    pilot.group = group.GetRef();
    pilot.ferry = true;
    pilot.taxiFor = rec.id;
    pilot.taxiStage = 1;
    pilot.taxiX = lx;
    pilot.taxiY = ly;
    pilot.task = TaskKind::Move;
    pilot.lockedUntil = 1.0e9f;
    pilot.destination = Ground(at.X(), at.Z());
    pilot.orderedAt = -1.0e9f;
    pilot.bestAt = now;
    // The pick-up: an open spot near the squad (where it stands, if none), the rendezvous the squad walks to and the
    // helicopter lands on; it set down by the squad wherever that was, among trees and houses, and stuck.
    float rx = at.X(), ry = at.Z();
    OpenLanding(at.X(), at.Z(), 400.0f, rx, ry);
    pilot.stageX = rx;
    pilot.stageY = ry;
    rec.taxi = pilot.id;
    if (grp->MainSubgroup())
        grp->Move(grp->MainSubgroup(), Ground(rx, ry), Command::Undefined);
    born.push_back(pilot);
    const std::string lz = [&]
    {
        for (const ObjectiveDef& d : r.war.defs)
            if (std::hypot(d.x - lx, d.y - ly) < d.radius + 100.0f)
                return d.name;
        return std::string("a landing zone short of the target");
    }();
    WarLog(Name(rec.side) + " " + Callsign(rec.id) + " asks for a helicopter: one flies out to take it to " + lz);
    Radio(r, rec.side, Callsign(rec.id) + " requests air transport. HQ: a helicopter is on its way, landing zone " + lz + ".");
}

// The taxi helicopter's trip, a step at a time (its pilot's record).
void TrackTaxi(Referee& r, GroupRecord& pilot, float now)
{
    GroupRecord* squad = nullptr;
    for (GroupRecord& g : r.groups)
        if (g.id == pilot.taxiFor)
            squad = &g;
    Transport* heli = TaxiHelicopter(pilot);
    AIGroup* grp = pilot.group;
    if (!heli || !grp || !grp->MainSubgroup())
    {
        if (squad)
        {
            squad->taxi = 0;
            squad->taxiAt = now;
            squad->orderedAt = -1.0e9f;
        }
        pilot.taxiFor = 0; // shot down: the squad walks
        return;
    }
    AIGroup* men = squad ? static_cast<AIGroup*>(squad->group) : nullptr;
    if (!men || !men->Leader() || men->NUnits() == 0)
    {
        EndTaxi(r, pilot, nullptr, now, "");
        return;
    }
    // The pilot gets in before the helicopter is sent anywhere: the move to the rendezvous, ordered while he still stood
    // on the pad, sent him there on foot -- he walked away from his helicopter, it never flew, and the squad waited for
    // it for the rest of the war (2026-11-04 probe: the pilot 11 m from it, then 38 m, the helicopter empty). With no
    // pilot aboard after 90 s, the trip is off and the squad walks.
    if (!heli->Driver())
    {
        if (now - pilot.bestAt > 90.0f)
        {
            EndTaxi(r, pilot, squad, now, "its pilot never got into the helicopter; it walks");
            return;
        }
        if (now - pilot.orderedAt > 10.0f)
        {
            if (AIUnit* p = grp->Leader(); p && p->GetLifeState() == AIUnit::LSAlive && p->GetPerson())
                RunWith("_o moveInDriver _p", GameValueExt(p->GetPerson()), GameValueExt(heli), RString());
            pilot.orderedAt = now;
        }
        return;
    }
    const Vector3 at = heli->Position();
    const float above = at.Y() - GLandscape->SurfaceYAboveWater(at.X(), at.Z());
    if (heli->Speed().Size() >= 1.0f)
        pilot.bestAt = now;
    const bool down = above < 8.0f && now - pilot.bestAt > 3.0f;
    int aboard = 0, alive = 0;
    for (int id = 1; id <= MAX_UNITS_PER_GROUP; id++)
        if (AIUnit* u = men->UnitWithID(id); u && u->GetLifeState() == AIUnit::LSAlive)
        {
            alive++;
            aboard += u->GetVehicleIn() == heli ? 1 : 0;
        }
    const auto fly = [&](const Vector3& to)
    {
        if (now - pilot.orderedAt > 20.0f && !grp->MainSubgroup()->HasCommand())
        {
            grp->Move(grp->MainSubgroup(), to, Command::Undefined);
            pilot.orderedAt = now;
        }
    };
    switch (pilot.taxiStage)
    {
        case 1: // to the rendezvous
        {
            const Vector3 pick = pilot.stageX != 0.0f || pilot.stageY != 0.0f ? Vector3(pilot.stageX, 0.0f, pilot.stageY)
                                                                              : men->Leader()->Position();
            pilot.destination = Ground(pick.X(), pick.Z());
            if (std::hypot(at.X() - pick.X(), at.Z() - pick.Z()) < 80.0f) // over the rendezvous, not 200 m off it
            {
                heli->LandStarted(Transport::LMGetIn);
                pilot.taxiStage = 2;
                pilot.orderedAt = now;
            }
            else
                fly(pilot.destination);
            if (Fighting(*squad, now))
                EndTaxi(r, pilot, squad, now, "called off, the squad is in a fight");
            break;
        }
        case 2: // down by the squad: it boards
            if (down && aboard == 0 && now - pilot.orderedAt > 5.0f)
                RunWith("{_x assignAsCargo _p; [_x] orderGetIn true} forEach units _o", GameValueExt(men), GameValueExt(heli), RString());
            if (aboard >= alive && alive > 0)
            {
                pilot.taxiStage = 3;
                pilot.orderedAt = -1.0e9f;
                pilot.destination = Ground(pilot.taxiX, pilot.taxiY);
                WarLog(Name(pilot.side) + " " + Callsign(squad->id) + " aboard, flying to the landing zone");
            }
            else if (now - pilot.orderedAt > 150.0f)
                EndTaxi(r, pilot, squad, now, "the squad did not get in; it walks");
            break;
        case 3: // to the landing zone
            if (std::hypot(at.X() - pilot.taxiX, at.Z() - pilot.taxiY) < 200.0f)
            {
                heli->LandStarted(Transport::LMGetOut);
                pilot.taxiStage = 4;
                pilot.orderedAt = now;
            }
            else
                fly(pilot.destination);
            break;
        case 4: // down at the landing zone: out, and on
            if (down)
                RunWith("{unassignVehicle _x; [_x] orderGetIn false} forEach units _o", GameValueExt(men), GameValue(), RString());
            if ((down && aboard == 0) || now - pilot.orderedAt > 120.0f)
                EndTaxi(r, pilot, squad, now, "set down at the landing zone");
            break;
        default:
            EndTaxi(r, pilot, squad, now, "");
    }
}

// Once a tick: squads that should ask, ask.
void StepTaxis(Referee& r, float now)
{
    std::vector<GroupRecord> born;
    for (GroupRecord& rec : r.groups)
        AskTaxi(r, rec, now, born);
    for (GroupRecord& rec : born)
        r.groups.push_back(std::move(rec));
}
