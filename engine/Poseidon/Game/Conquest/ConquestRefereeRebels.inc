// SPDX-License-Identifier: GPL-3.0-or-later
// The Rebels: the third side as irregulars rather than a third army (the owner's design notes, 2026-10-27).
// Included by ConquestReferee.cpp inside its anonymous namespace.
//
// They begin in the villages neither army holds, two squads of two to a village (an RPG and a rifle or a
// machine gun), and harass both armies: ambushes by the roads, rockets, and anti-tank mines laid on the roads
// round their villages at the start. They have no base, no supplies, no building, no reinforcements: a man
// lost is lost, and when the last one dies they are gone. They own no village and earn nothing, but where they
// stand they hold an army's capture back, man for man (RebelsDeny). Their number stays under either army's
// starting strength. The setup screen's choice for the third side when the Resistance does not fight as an
// army (Options::rebels); a war started from a script has none unless it asks.

constexpr int RebelsPerVillage = 4;    // two squads of two
constexpr int RebelMinesPerVillage = 2; // anti-tank mines on the roads round a village

bool RebelsOn(const Referee& r)
{
    return r.options.rebels && !r.options.resistance && r.war.sideCount == 2 && r.config.optionalLast;
}

int RebelSide()
{
    return 2; // the mission's third side (the Resistance's engine side), out of the war as an army
}

// A road point 150-400 m from (x, y), for a mine or an ambush; false when there is none. Rays out from (x, y),
// a step of 5 m, the first road each crosses (a road is a few metres wide: points scattered at random missed
// them, and the first soak laid no mine at all); `salt` picks which ray is tried first.
bool RoadNear(float x, float y, int salt, float& rx, float& ry)
{
    for (int k = 0; k < 16; k++)
    {
        const float a = static_cast<float>((k + salt) % 16) * 0.3927f + static_cast<float>(salt % 7) * 0.05f;
        for (float reach = 150.0f; reach <= 400.0f; reach += 5.0f)
        {
            const float px = x + std::cos(a) * reach, py = y + std::sin(a) * reach;
            if (GLandscape && GLandscape->SurfaceY(px, py) > 2.0f && OnRoadway(px, py))
            {
                rx = px;
                ry = py;
                return true;
            }
        }
    }
    return false;
}

AIGroup* SpawnRebelSquad(Referee& r, float x, float y, const std::vector<const char*>& classes)
{
    AICenter* center = Center(RebelSide());
    GameState* gs = GWorld->GetGameState();
    if (!center || !gs)
        return nullptr;
    Ref<AIGroup> group = new AIGroup();
    center->AddGroup(group);
    const Vector3 at = Ground(x, y);
    group->AddFirstWaypoint(at);
    Mission mis;
    mis._action = Mission::Arcade;
    center->SendMission(group, mis);
    GetNetworkManager().CreateObject(group);
    int made = 0;
    for (const char* cls : classes)
    {
        GameValue args = gs->CreateGameValue(GameArray);
        GameArrayType& a = args;
        a.Add(GameValue(RString(cls)));
        a.Add(Position(x + static_cast<float>(made) * 2.0f, y, 0.0f));
        if (EntityAI* unit = dyn_cast<EntityAI>(GetObject(A1UnitCreate(gs, GameValueExt(group.GetRef()), args))))
        {
            // Rockets, plenty of them (owner's notes: "RPGs and mines should be abundant").
            RunWith("_o setSkill 0.6; {if (_o hasWeapon _x) then {_o addMagazine _x; _o addMagazine _x}} forEach [\"LAWLauncher\", \"RPGLauncher\"]",
                    GameValueExt(unit), GameValue(), RString());
            made++;
        }
    }
    if (!made)
    {
        group->RemoveFromCenter();
        return nullptr;
    }
    RunWith("_o setBehaviour \"STEALTH\"; _o setCombatMode \"RED\"", GameValueExt(group.GetRef()), GameValue(), RString());
    return group.GetRef();
}

// ---- the forest raiders (owner, 2026-10-27: "rebel squads that camp in the forest and move from forest to forest
// to attack your supply lines, or other sabotage; small units") ----
//
// Three squads of two or three camp in the woods, more than 600 m from any town. Every five to seven minutes a
// squad moves to another wood 600-1500 m off and lays an anti-tank mine on the nearest road there. A supply truck
// of either army passing within 800 m of a camp is ambushed: the raiders run to its way ahead of it and open
// fire; two minutes later they melt back into the woods.
constexpr int RaiderSquads = 3;
constexpr int RaiderMinesMax = 12;

bool InForest(float x, float y)
{
    if (!GLandscape || GLandscape->SurfaceY(x, y) < 3.0f)
        return false;
    const int gx = static_cast<int>(x / LandGrid), gy = static_cast<int>(y / LandGrid);
    if (gx < 0 || gy < 0 || gx >= LandRange || gy >= LandRange)
        return false;
    // A forest block marks its cell forestOuter (Geography.cpp); forestInner is not set on every island.
    const GeographyInfo geo = GLandscape->GetGeography(gx, gy);
    return geo.u.forestOuter != 0 || geo.u.forestInner != 0;
}

// A wood `near`-`far` m from (x, y), more than 600 m from every town; false when none is found.
bool ForestNear(const Referee& r, float x, float y, float near, float far, int salt, float& fx, float& fy)
{
    for (int k = 0; k < 600; k++)
    {
        const float a = static_cast<float>(k * 13 + salt) * 0.61803f * 6.2832f;
        const float reach = near + static_cast<float>((k * 97 + salt * 31) % 1000) / 1000.0f * (far - near);
        const float px = x + std::cos(a) * reach, py = y + std::sin(a) * reach;
        if (!InForest(px, py))
            continue;
        bool town = false;
        for (const ObjectiveDef& d : r.war.defs)
            town |= std::hypot(d.x - px, d.y - py) < 600.0f;
        if (!town)
        {
            fx = px;
            fy = py;
            return true;
        }
    }
    return false;
}

int SpawnRaiders(Referee& r, int room, float now)
{
    r.raidersAt = now + 300.0f;
    const float size = static_cast<float>(LandRange) * LandGrid;
    int men = 0;
    for (int k = 0; k < RaiderSquads && room - men >= 3; k++)
    {
        float fx = 0.0f, fy = 0.0f;
        if (!ForestNear(r, size * 0.5f, size * 0.5f, 0.0f, size * 0.7f, k * 7 + std::rand() % 100, fx, fy))
        {
            LOG_INFO(Mission, "Conquest: no forest found for rebel raiders");
            continue;
        }
        const std::vector<const char*> squad = k % 2 ? std::vector<const char*>{"SoldierGLAW", "SoldierGB"}
                                                     : std::vector<const char*>{"SoldierGLAW", "SoldierGMG", "SoldierGB"};
        if (AIGroup* g = SpawnRebelSquad(r, fx, fy, squad))
        {
            r.raiders.push_back(g);
            men += g->NUnits();
        }
    }
    return men;
}

// Once a tick: camp, move on with a mine for the road, ambush a truck going by.
void StepRaiders(Referee& r, float now)
{
    const bool move = now >= r.raidersAt;
    if (move)
        r.raidersAt = now + 300.0f + static_cast<float>(std::rand() % 120);
    for (size_t i = 0; i < r.raiders.size(); i++)
    {
        AIGroup* g = r.raiders[i];
        if (!g || g->NUnits() == 0 || !g->Leader() || !g->MainSubgroup())
            continue;
        const Vector3 p = g->Leader()->Position();
        // A supply truck of either army within 800 m: to its way ahead of it (one ambush every two minutes).
        for (const GroupRecord& truck : r.groups)
        {
            if (now < r.raidersAmbushAt)
                break;
            AIGroup* tg = truck.group;
            if (!IsSupply(r, truck) || truck.supplyState != 1 || !tg || !tg->Leader() || truck.supplyTarget < 0)
                continue;
            const Vector3 t = tg->Leader()->Position();
            if (std::hypot(t.X() - p.X(), t.Z() - p.Z()) > 800.0f)
                continue;
            const ObjectiveDef& to = r.war.defs[truck.supplyTarget];
            const float len = std::max(1.0f, std::hypot(to.x - t.X(), to.y - t.Z()));
            const Vector3 ahead = Ground(t.X() + (to.x - t.X()) / len * 150.0f, t.Z() + (to.y - t.Z()) / len * 150.0f);
            RunWith("_o setCombatMode \"RED\"; _o setBehaviour \"COMBAT\"", GameValueExt(g), GameValue(), RString());
            g->Move(g->MainSubgroup(), ahead, Command::Undefined);
            WarLog("rebel raiders ambush " + Name(truck.side) + " supply truck " + Callsign(truck.id));
            r.raidersAmbushAt = now + 120.0f;
            break;
        }
        if (!move)
            continue;
        // On to another wood, a mine for the road there.
        float fx = 0.0f, fy = 0.0f;
        if (!ForestNear(r, p.X(), p.Z(), 600.0f, 1500.0f, static_cast<int>(i) * 11 + static_cast<int>(now), fx, fy))
            continue;
        RunWith("_o setBehaviour \"STEALTH\"; _o setCombatMode \"RED\"", GameValueExt(g), GameValue(), RString());
        g->Move(g->MainSubgroup(), Ground(fx, fy), Command::Undefined);
        if (float mx = 0.0f, my = 0.0f; r.raiderMines < RaiderMinesMax && RoadNear(fx, fy, static_cast<int>(i) + 3, mx, my) &&
                                        GetObject(RunWith("\"Mine\" createVehicle _p", GameValue(), Position(mx, my, 0.0f), RString())))
            r.raiderMines++;
    }
}

std::vector<Vector3> Onlookers(); // ConquestRefereeCivilians.inc

constexpr float RebelAppear = 1500.0f; // a village's rebels come into the world when someone is this near ...
constexpr float RebelVanish = 2200.0f; // ... and leave it, keeping their losses and their spot, beyond this

// Every two seconds: the village rebels in and out of the world. Near the camera, a player or any army squad
// they are real soldiers -- they ambush, hold a capture back, die -- and away from everyone they are a line in a
// list, which costs the frame nothing (the owner, 2026-10-27: "if the frame rate goes down, make it more efficient").
void StreamRebels(Referee& r, float now)
{
    if (now < r.rebelsStreamAt || r.rebels.empty())
        return;
    r.rebelsStreamAt = now + 2.0f;
    std::vector<Vector3> eyes = Onlookers();
    for (const GroupRecord& rec : r.groups)
        if (rec.group && rec.group->Leader())
            eyes.push_back(rec.group->Leader()->Position());
    static const std::vector<const char*> kinds[2] = {{"SoldierGLAW", "SoldierGB"}, {"SoldierGLAW", "SoldierGMG"}};
    for (RebelPost& post : r.rebels)
    {
        if (post.men <= 0)
            continue;
        AIGroup* g = post.group;
        if (g && g->NUnits() == 0)
        {
            post.men = 0; // killed to the last man
            post.group = nullptr;
            continue;
        }
        if (g && g->Leader())
        {
            post.x = g->Leader()->Position().X();
            post.y = g->Leader()->Position().Z();
            post.men = g->NUnits();
        }
        float nearest = 1.0e9f;
        for (const Vector3& e : eyes)
            nearest = std::min(nearest, std::hypot(e.X() - post.x, e.Z() - post.y));
        if (!g && nearest < RebelAppear)
        {
            std::vector<const char*> men(kinds[post.kind % 2].begin(), kinds[post.kind % 2].begin() + std::min<size_t>(post.men, 2));
            post.group = SpawnRebelSquad(r, post.x, post.y, men);
        }
        else if (g && nearest > RebelVanish)
        {
            for (int id = 1; id <= MAX_UNITS_PER_GROUP; id++)
                if (AIUnit* u = g->UnitWithID(id); u && u->GetPerson())
                    RunWith("deleteVehicle _o", GameValueExt(u->GetPerson()), GameValue(), RString());
            g->RemoveFromCenter();
            post.group = nullptr;
        }
    }
}

void SpawnRebels(Referee& r, float now)
{
    r.rebelsAt = now + 210.0f; // spawned; the first new spots after that
    if (GameState* gs = GWorld->GetGameState())
        gs->Execute("west setFriend [resistance, 0]; resistance setFriend [west, 0]; "
                    "east setFriend [resistance, 0]; resistance setFriend [east, 0]");
    // Fewer than either army fields at the start.
    const int cap = std::min(r.live[0], r.live[1]) - 1;
    std::vector<int> villages;
    for (size_t o = 0; o < r.war.defs.size(); o++)
        if (r.war.states[o].owner == NoSide && r.war.defs[o].kind != ObjectiveKind::HQ && !r.war.defs[o].island)
            villages.push_back(static_cast<int>(o));
    // Every village gets its turn in a different order each war.
    for (size_t i = villages.size(); i > 1; i--)
        std::swap(villages[i - 1], villages[static_cast<size_t>(std::rand()) % i]);
    int men = 0, mines = 0, held = 0;
    for (int o : villages)
    {
        if (men + RebelsPerVillage > cap - 3 * RaiderSquads) // room kept for the forest raiders
            break;
        const ObjectiveDef& d = r.war.defs[o];
        // Written down: the squad comes into the world when someone comes near its village (StreamRebels).
        for (int k = 0; k < 2; k++)
        {
            const float a = static_cast<float>(o * 3 + k) * 2.39996f;
            RebelPost post;
            post.village = o;
            post.kind = k;
            post.x = d.x + std::cos(a) * 60.0f;
            post.y = d.y + std::sin(a) * 60.0f;
            r.rebels.push_back(post);
            men += post.men;
        }
        held++;
        for (int m = 0; m < RebelMinesPerVillage; m++)
            // A mine is no EntityAI (CreateVehicleAt would call it a failure): made and counted here.
            if (float mx = 0.0f, my = 0.0f; RoadNear(d.x, d.y, o * 5 + m, mx, my) &&
                                             GetObject(RunWith("\"Mine\" createVehicle _p", GameValue(), Position(mx, my, 0.0f), RString())))
                mines++;
    }
    // The forest raiders: small squads camped in the woods, away from the towns (SpawnRaiders).
    const int raiders = SpawnRaiders(r, cap - men, now);
    men += raiders;
    if (men > 0)
    {
        WarLog("Rebels: " + std::to_string(men) + " fighters in " + std::to_string(held) + " villages, " + std::to_string(mines) +
               " mines on the roads; " + std::to_string(raiders) + " raiders in the forests");
        for (int s = 0; s < r.war.sideCount; s++)
            Radio(r, s, "All units, rebels reported in the villages. Watch the roads for mines.");
    }
}

// Once a tick: the rebels' war -- they come at the start, move round their villages to new ambush spots, and
// are gone when the last of them is.
void StepRebels(Referee& r, float now)
{
    if (!RebelsOn(r) || r.ended)
        return;
    if (r.rebelsAt < 0.0f)
    {
        if (now - r.warStart > 10.0f && r.live[0] > 0 && r.live[1] > 0)
            SpawnRebels(r, now);
        return;
    }
    StepRaiders(r, now);
    StreamRebels(r, now);
    if (r.rebels.empty() && r.raiders.empty())
        return;
    // Every three and a half minutes the squads take up new spots: by a road near where they are, or in the fields.
    const bool move = now >= r.rebelsAt;
    if (move)
        r.rebelsAt = now + 210.0f;
    int alive = 0;
    for (size_t i = 0; i < r.rebels.size(); i++)
    {
        RebelPost& post = r.rebels[i];
        AIGroup* g = post.group;
        if (!g || g->NUnits() == 0 || !g->Leader())
        {
            alive += g ? 0 : post.men; // out of the world: as many as it had
            continue;
        }
        alive += g->NUnits();
        if (move && g->MainSubgroup())
        {
            const Vector3 p = g->Leader()->Position();
            float x = p.X(), y = p.Z();
            if (!RoadNear(p.X(), p.Z(), static_cast<int>(i) + static_cast<int>(now), x, y))
            {
                const float a = now * 0.37f + static_cast<float>(i);
                x = p.X() + std::cos(a) * 150.0f;
                y = p.Z() + std::sin(a) * 150.0f;
            }
            g->Move(g->MainSubgroup(), Ground(x, y), Command::Undefined);
        }
    }
    for (const OLink<AIGroup>& raider : r.raiders)
        if (AIGroup* g = raider)
            alive += g->NUnits();
    if (alive == 0)
    {
        r.rebels.clear();
        r.raiders.clear();
        WarLog("the rebels are wiped out");
        for (int s = 0; s < r.war.sideCount; s++)
            Radio(r, s, "All units, the rebels are wiped out.");
    }
}

// Rebels in a capture circle hold an army's capture back, man for man: they deny a village, never take it.
void RebelsDeny(const Referee& r, std::vector<Presence>& presence)
{
    if (!RebelsOn(r) || r.rebels.empty())
        return;
    for (const RebelPost& post : r.rebels)
    {
        AIGroup* g = post.group;
        if (!g)
            continue;
        for (int id = 1; id <= MAX_UNITS_PER_GROUP; id++)
        {
            AIUnit* u = g->UnitWithID(id);
            if (!Alive(u))
                continue;
            const Vector3 p = u->Position();
            for (size_t o = 0; o < r.war.defs.size() && o < presence.size(); o++)
                if (const ObjectiveDef& d = r.war.defs[o]; std::hypot(p.X() - d.x, p.Z() - d.y) <= d.captureRadius)
                    for (int s = 0; s < r.war.sideCount; s++)
                        presence[o].strength[s] = std::max(0.0f, presence[o].strength[s] - 1.0f);
        }
    }
}
