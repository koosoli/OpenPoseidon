// SPDX-License-Identifier: GPL-3.0-or-later
// Civilians in the villages (the owner's design notes, 2026-10-27). Included by ConquestReferee.cpp inside its
// anonymous namespace.
//
// Four families live in each town -- one or two people, every other family with its car parked at home --
// and stroll about it. What sends them away is danger, never the flag: a village where the armies fight (its
// capture contested, a man hit there, a squad of either side in a firefight within 250 m) is left, by car when
// the family has one, else on foot, for the nearest village neither army holds that is quiet itself. With no
// such village within 4 km they shelter in the fields outside, away from the fighting, instead of driving
// back and forth. Three minutes after their home is quiet again they go back. A village that merely changed
// hands stays home to its people.
//
// A civilian killed costs the side that killed him supplies at once (Options::civilianPenalty, on by default):
// shot, run over, or blown up by its vehicle, whoever was the killer the game names. A mine laid by the rebels
// costs nobody (they have no supplies), nor a death the game names no killer for.

constexpr int CivilianFamiliesPerVillage = 4; // owner, 2026-10-27: "add more civilians, I do not see any"
constexpr int CivilianCap = 72;          // people on the whole island, for the frame rate
constexpr float CivilianPenalty = 100.0f; // supplies a side pays for each civilian its forces kill
constexpr float CivilianDangerReach = 250.0f;

bool CiviliansOn(const Referee& r)
{
    return r.options.civilians;
}

// Fighting at or near village `o`, as its people would know it: shots, hits, a contested capture.
bool VillageInDanger(const Referee& r, int o, float now)
{
    const ObjectiveDef& d = r.war.defs[o];
    const ObjectiveState& st = r.war.states[o];
    if (st.contested || now - st.lastHitAt < 90.0f)
        return true;
    for (const GroupRecord& rec : r.groups)
        if (AIGroup* g = rec.group; g && g->Leader() && Fighting(rec, now) &&
                                    std::hypot(g->Leader()->Position().X() - d.x, g->Leader()->Position().Z() - d.y) <
                                        d.radius + CivilianDangerReach)
            return true;
    return false;
}

// Where the family at (x, y) may go: the nearest village neither army holds, quiet, not `from`, within 4 km.
int RefugeFor(const Referee& r, int from, float x, float y, float now)
{
    int best = -1;
    float bestDist = 4000.0f;
    for (size_t o = 0; o < r.war.defs.size(); o++)
    {
        const int v = static_cast<int>(o);
        const float dist = std::hypot(r.war.defs[o].x - x, r.war.defs[o].y - y);
        if (v == from || r.war.states[o].owner != NoSide || r.war.defs[o].kind == ObjectiveKind::HQ || dist >= bestDist ||
            VillageInDanger(r, v, now))
            continue;
        best = v;
        bestDist = dist;
    }
    return best;
}

AICenter* CivilianCenter()
{
    AICenter* center = GWorld->GetCenter(TCivilian);
    if (!center && (center = GWorld->CreateCenter(TCivilian)) != nullptr)
        GetNetworkManager().CreateObject(center);
    return center;
}

// The island's families, written down at the start of the war; they are put into the world only near the
// camera or a player (StreamCivilians), so a war on a whole island does not simulate every town's people.
void SpawnCivilians(Referee& r, float now)
{
    r.civiliansAt = now;
    std::vector<int> villages;
    // Every town, the HQs' too (the player starts in one and saw nobody); not an airfield.
    for (size_t o = 0; o < r.war.defs.size(); o++)
        if (r.war.defs[o].kind != ObjectiveKind::Airfield && r.war.defs[o].name.find("Airfield") == std::string::npos &&
            !r.war.defs[o].island) // nobody lives on the island outposts
            villages.push_back(static_cast<int>(o));
    for (size_t i = villages.size(); i > 1; i--)
        std::swap(villages[i - 1], villages[static_cast<size_t>(std::rand()) % i]);
    int men = 0, carsMade = 0;
    for (int o : villages)
        for (int f = 0; f < CivilianFamiliesPerVillage && men < CivilianCap; f++)
        {
            const ObjectiveDef& d = r.war.defs[o];
            const float a = static_cast<float>(o * 5 + f) * 2.39996f;
            Civil c;
            c.home = c.at = o;
            c.x = d.x + std::cos(a) * (35.0f + 25.0f * static_cast<float>(f));
            c.y = d.y + std::sin(a) * (35.0f + 25.0f * static_cast<float>(f));
            c.size = 1 + std::rand() % 2;
            c.people[0] = std::rand() % 5;
            c.people[1] = std::rand() % 5;
            c.carType = f % 2 == 0 ? std::rand() % 7 : -1;
            c.next = now + 20.0f + static_cast<float>(std::rand() % 60);
            men += c.size;
            carsMade += c.carType >= 0 ? 1 : 0;
            r.civilians.push_back(c);
        }
    WarLog("civilians: " + std::to_string(men) + " people in " + std::to_string(r.civilians.size()) + " families, " +
           std::to_string(carsMade) + " cars (in the world near the camera and the players)");
}

// A family into the world, at home: its people, and its car parked by the house.
void Materialize(Civil& c, float now)
{
    static const char* people[] = {"Civilian", "Civilian2", "Civilian3", "Civilian", "Fisher"};
    static const char* cars[] = {"Skoda", "SkodaBlue", "SkodaRed", "SkodaGreen", "Rapid", "RapidY", "Tractor"};
    AICenter* center = CivilianCenter();
    GameState* gs = GWorld->GetGameState();
    if (!center || !gs)
        return;
    Ref<AIGroup> group = new AIGroup();
    center->AddGroup(group);
    group->AddFirstWaypoint(Ground(c.x, c.y));
    Mission mis;
    mis._action = Mission::Arcade;
    center->SendMission(group, mis);
    GetNetworkManager().CreateObject(group);
    for (int k = 0; k < c.size; k++)
    {
        GameValue args = gs->CreateGameValue(GameArray);
        GameArrayType& arr = args;
        arr.Add(GameValue(RString(people[c.people[k] % 5])));
        arr.Add(Position(c.x + static_cast<float>(k) * 1.5f, c.y, 0.0f));
        if (EntityAI* man = dyn_cast<EntityAI>(GetObject(A1UnitCreate(gs, GameValueExt(group.GetRef()), args))))
            // The penalty: the game names the killer to the "killed" event.
            RunWith("_o addEventHandler [\"killed\", {conquestCivilianKilled _this}]; _o setBehaviour \"CARELESS\"",
                    GameValueExt(man), GameValue(), RString());
    }
    if (group->NUnits() == 0)
    {
        group->RemoveFromCenter();
        return;
    }
    c.group = group.GetRef();
    c.next = c.stroll = now + 2.0f + static_cast<float>(std::rand() % 5); // out and about at once
    if (c.carType >= 0)
    {
        const Vector3 spot = Ground(c.x + 8.0f, c.y + 6.0f);
        if (EntityAI* car = CreateVehicleAt(RString(cars[c.carType % 7]), spot.X(), spot.Z()))
            c.car = dyn_cast<Transport>(car);
    }
}

// A family at home far from everyone out of the world again: its people and its car, until someone comes near.
void Dematerialize(Civil& c)
{
    AIGroup* g = c.group;
    if (g)
    {
        for (int id = 1; id <= MAX_UNITS_PER_GROUP; id++)
            if (AIUnit* u = g->UnitWithID(id); u && u->GetPerson())
                RunWith("deleteVehicle _o", GameValueExt(u->GetPerson()), GameValue(), RString());
        if (Transport* car = c.car; car && !car->IsDammageDestroyed())
            RunWith("deleteVehicle _o", GameValueExt(car), GameValue(), RString());
        g->RemoveFromCenter();
    }
    c.group = nullptr;
    c.car = nullptr;
}

// Where someone looks from: the camera, the local player, every player in multiplayer.
std::vector<Vector3> Onlookers()
{
    std::vector<Vector3> out;
    if (GScene && GScene->GetCamera())
        out.push_back(GScene->GetCamera()->Position());
    if (Person* me = GWorld ? GWorld->GetRealPlayer() : nullptr)
        out.push_back(me->Position());
    if (GWorld && GWorld->GetMode() == GModeNetware)
    {
        AUTO_STATIC_ARRAY(OLink<Person>, players, 128);
        GWorld->ScanPlayers(players);
        for (int i = 0; i < players.Size(); i++)
            if (Person* p = players[i])
                out.push_back(p->Position());
    }
    return out;
}

constexpr float CivilianAppear = 1200.0f; // a family comes into the world when someone is this near its home ...
constexpr float CivilianVanish = 1800.0f; // ... and leaves it, at home, when nobody is within this

// Every two seconds: families in and out of the world by distance. Only a family at home leaves it -- one fleeing,
// sheltering or on a visit stays until it is home again; one whose people are all dead is gone for good.
void StreamCivilians(Referee& r, float now)
{
    if (now < r.civiliansStreamAt)
        return;
    r.civiliansStreamAt = now + 2.0f;
    const std::vector<Vector3> eyes = Onlookers();
    for (Civil& c : r.civilians)
    {
        if (c.size <= 0)
            continue;
        float nearest = 1.0e9f;
        for (const Vector3& e : eyes)
            nearest = std::min(nearest, std::hypot(e.X() - c.x, e.Z() - c.y));
        AIGroup* g = c.group;
        if (!g)
        {
            if (nearest < CivilianAppear && c.state == 0)
                Materialize(c, now);
        }
        else if (g->NUnits() == 0)
        {
            c.size = 0; // killed: the family is no more
            c.group = nullptr;
        }
        else if (nearest > CivilianVanish && c.state == 0)
            Dematerialize(c);
    }
}

// The family drives (when its car is there and whole) or walks to (x, y).
void CivilianGo(Civil& c, float x, float y, bool drive)
{
    AIGroup* g = c.group;
    if (!g || !g->MainSubgroup() || !g->Leader())
        return;
    Transport* car = c.car;
    if (drive && car && !car->IsDammageDestroyed() && car->IsAbleToMove() &&
        std::hypot(car->Position().X() - g->Leader()->Position().X(), car->Position().Z() - g->Leader()->Position().Z()) < 150.0f)
    {
        g->AddVehicle(car);
        g->AssignVehicles();
        g->GetInVehicles();
    }
    g->Move(g->MainSubgroup(), Ground(x, y), Command::Undefined);
}

// A walk of 20 to 60 m round (x, y) every 15 to 30 s, for a family that waits somewhere: nobody stands still
// for minutes (owner, 2026-10-27: "make them all walk, it looks more alive").
void Wander(Civil& c, float x, float y, float now)
{
    if (now < c.stroll)
        return;
    const float a = static_cast<float>(std::rand() % 628) * 0.01f, reach = 20.0f + static_cast<float>(std::rand() % 40);
    CivilianGo(c, x + std::cos(a) * reach, y + std::sin(a) * reach, false);
    c.stroll = now + 15.0f + static_cast<float>(std::rand() % 15);
}

void StepCivilians(Referee& r, float now)
{
    if (!CiviliansOn(r) || r.ended)
        return;
    if (r.civiliansAt < 0.0f)
    {
        if (now - r.warStart > 5.0f)
            SpawnCivilians(r, now);
        return;
    }
    StreamCivilians(r, now);
    // Each town's danger once a tick, not once a family.
    std::vector<signed char> danger(r.war.defs.size(), -1);
    const auto inDanger = [&](int o)
    {
        if (danger[o] < 0)
            danger[o] = VillageInDanger(r, o, now) ? 1 : 0;
        return danger[o] == 1;
    };
    for (Civil& c : r.civilians)
    {
        AIGroup* g = c.group;
        if (!g || !g->Leader() || g->NUnits() == 0)
            continue;
        const Vector3 p = g->Leader()->Position();
        const int place = c.at >= 0 ? c.at : c.home;
        const ObjectiveDef& here = r.war.defs[place];
        const bool atRisk = c.at >= 0 && inDanger(c.at);
        if (atRisk && c.state != 1)
        {
            // Away from the fighting: to a quiet village neither army holds, else into the fields.
            const int refuge = RefugeFor(r, c.at, p.X(), p.Z(), now);
            if (refuge >= 0)
            {
                CivilianGo(c, r.war.defs[refuge].x + 20.0f, r.war.defs[refuge].y - 20.0f, true);
                c.state = 1;
                if (c.at == c.home)
                    WarLog("civilians flee " + here.name + " for " + r.war.defs[refuge].name);
                c.at = refuge;
            }
            else
            {
                const float a = static_cast<float>(c.home) * 1.7f + now * 0.01f;
                CivilianGo(c, here.x + std::cos(a) * (here.radius + 250.0f), here.y + std::sin(a) * (here.radius + 250.0f), false);
                c.state = 2;
                c.at = -1; // outside the village
            }
            c.next = now + 180.0f;
            continue;
        }
        switch (c.state)
        {
            case 0: // at home: village life (owner, 2026-10-27: "not just stand around: walk round the village, talk
                    // to each other, maybe drive a car")
                if (now >= c.next)
                {
                    const int roll = std::rand() % 10;
                    Civil* other = nullptr; // a neighbour at home, to meet
                    if (roll < 3)
                        for (Civil& o : r.civilians)
                            if (&o != &c && o.state == 0 && o.at == c.at && o.group && o.group->Leader() && (!other || std::rand() % 2))
                                other = &o;
                    Transport* car = c.car;
                    int visit = -1;
                    if (roll == 9 && car && !car->IsDammageDestroyed())
                    {
                        float best = 2500.0f;
                        for (size_t v = 0; v < r.war.defs.size(); v++)
                            if (const float dd = std::hypot(r.war.defs[v].x - here.x, r.war.defs[v].y - here.y);
                                static_cast<int>(v) != c.home && dd < best && r.war.defs[v].kind != ObjectiveKind::Airfield &&
                                !VillageInDanger(r, static_cast<int>(v), now))
                            {
                                best = dd;
                                visit = static_cast<int>(v);
                            }
                    }
                    if (other)
                    {
                        // Over to the neighbours for a talk: beside their leader, the two facing each other.
                        const Vector3 q = other->group->Leader()->Position();
                        CivilianGo(c, q.X() + 2.0f, q.Z() + 1.5f, false);
                        if (Person* a = g->Leader()->GetPerson())
                            if (Person* b = other->group->Leader()->GetPerson())
                            {
                                RunWith("_o doWatch _p", GameValueExt(a), GameValueExt(b), RString());
                                RunWith("_o doWatch _p", GameValueExt(b), GameValueExt(a), RString());
                            }
                        c.next = now + 20.0f + static_cast<float>(std::rand() % 25); // a short talk, then on
                        other->next = std::max(other->next, c.next);
                    }
                    else if (visit >= 0)
                    {
                        // A drive to a quiet town nearby, a few minutes there, and home.
                        CivilianGo(c, r.war.defs[visit].x + 25.0f, r.war.defs[visit].y + 15.0f, true);
                        c.state = 4;
                        c.at = visit;
                        c.next = now + 600.0f;
                    }
                    else
                    {
                        const float a = now * 0.37f + static_cast<float>(c.home * 3 + std::rand() % 7);
                        const float reach = 30.0f + static_cast<float>(std::rand() % 90);
                        CivilianGo(c, here.x + std::cos(a) * reach, here.y + std::sin(a) * reach, false);
                        c.next = now + 10.0f + static_cast<float>(std::rand() % 15); // on to the next spot before long
                    }
                }
                break;
            case 4: // driving to a town for a visit
                if (std::hypot(p.X() - here.x, p.Z() - here.y) < 90.0f || now >= c.next)
                {
                    RunWith("{unassignVehicle _x; [_x] orderGetIn false} forEach units _o", GameValueExt(g), GameValue(), RString());
                    c.state = 5;
                    c.next = now + 120.0f + static_cast<float>(std::rand() % 120);
                }
                break;
            case 5: // visiting: a walk round, then home
                Wander(c, here.x, here.y, now);
                if (now >= c.next)
                {
                    CivilianGo(c, r.war.defs[c.home].x, r.war.defs[c.home].y, true);
                    c.state = 3;
                    c.at = c.home;
                }
                break;
            case 1: // on the way to a refuge
                if (std::hypot(p.X() - here.x, p.Z() - here.y) < 90.0f)
                {
                    RunWith("{unassignVehicle _x; [_x] orderGetIn false} forEach units _o", GameValueExt(g), GameValue(), RString());
                    c.state = 2;
                    c.next = now + 180.0f;
                }
                break;
            case 2: // sheltering: home once it has been quiet a while; walking about where it waits
                Wander(c, c.at >= 0 ? here.x : p.X(), c.at >= 0 ? here.y : p.Z(), now); // in the refuge, or the field
                if (VillageInDanger(r, c.home, now))
                    c.next = now + 180.0f;
                else if (now >= c.next)
                {
                    CivilianGo(c, r.war.defs[c.home].x, r.war.defs[c.home].y, true);
                    c.state = 3;
                    c.at = c.home;
                }
                break;
            case 3: // going home
                if (std::hypot(p.X() - r.war.defs[c.home].x, p.Z() - r.war.defs[c.home].y) < 70.0f)
                {
                    RunWith("{unassignVehicle _x; [_x] orderGetIn false} forEach units _o", GameValueExt(g), GameValue(), RString());
                    c.state = 0;
                    c.next = now + 60.0f;
                }
                break;
        }
    }
}

// A civilian killed (the "killed" event): the killer's side pays.
void CivilianKilledBy(Referee& r, EntityAI* killer)
{
    if (!r.active || !r.options.civilianPenalty || !killer)
        return;
    AIUnit* unit = killer->CommanderUnit();
    Person* who = unit ? unit->GetPerson() : dyn_cast<Person>(killer);
    const int side = who ? SideOfUnit(r, who) : NoSide;
    if (side == NoSide || side >= r.war.sideCount)
        return; // a rebel, a mine, or nobody the game names
    Ledger(r, side, Cost::Penalty, -std::min(CivilianPenalty, r.war.pool[side]));
    r.war.pool[side] = std::max(0.0f, r.war.pool[side] - CivilianPenalty);
    r.civilianPenaltyAt[side] = Now(); // the top bar's red penalty beside the supplies (ConquestView)
    r.civiliansKilled[side]++;
    // Where: the town nearest the killer, for the radio.
    std::string where;
    float best = 1500.0f;
    for (const ObjectiveDef& d : r.war.defs)
        if (const float dd = std::hypot(d.x - killer->Position().X(), d.y - killer->Position().Z()); dd < best)
        {
            best = dd;
            where = " near " + d.name;
        }
    WarLog(Name(side) + " killed a civilian" + where + ": " + std::to_string(static_cast<int>(CivilianPenalty)) + " supplies paid");
    Radio(r, side, "Commander, our forces killed a civilian" + where + ". " + std::to_string(static_cast<int>(CivilianPenalty)) +
                       " supplies paid in compensation. Check your fire.");
}
