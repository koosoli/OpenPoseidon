// SPDX-License-Identifier: GPL-3.0-or-later
// Conquest's paradrop, included by ConquestReferee.cpp inside its anonymous namespace after the air strike
// (ConquestRefereeAir.inc), whose flight it shares (owner, 2026-10-28: "once in a while one can parachute a squad to
// a location one chooses, for a cooldown period and a resource price, but one has a first use right in the
// beginning of the game").
//
// The side's transport helicopter (its air assault squad's) flies a rifle squad in from its own ground; over the
// point the men jump with parachutes and land as a squad of the side's, holding the point. Each side starts with
// two drops ready, one squad each (owner, 2026-10-28: "two separate drops that they have in the beginning, one squad
// each"), not held back by the war's opening support delay; a drop used comes back after a cooldown, two at most.

constexpr int ParadropSquads = 1;      // rifle squads in one drop
constexpr int ParadropMaxCharges = 2;  // drops ready at once: both at the start
constexpr float ParadropCost = 350.0f;
constexpr float ParadropCooldown = 480.0f;
constexpr float ParadropHeight = 220.0f; // metres the helicopter flies the squad in at

// The squad that jumps: the war's rifle squad (its first "foot" squad).
int ParadropSquadType(const Referee& r)
{
    for (size_t t = 0; t < r.config.squads.size(); t++)
        if (r.config.squads[t].role == "foot")
            return static_cast<int>(t);
    return r.config.squads.empty() ? -1 : 0;
}

// The helicopter that carries it: the side's air assault squad's.
std::string ParadropAircraft(const Referee& r, int side)
{
    for (const SquadDef& d : r.config.squads)
        if (d.role == "air" && !d.vehicles[side].empty())
            return static_cast<const char*>(d.vehicles[side][0]);
    return {};
}

// 0 while a drop is ready, else the seconds until the next is.
float ParadropWait(const Referee& r, int side, float now)
{
    return r.dropCharges[side] > 0 ? 0.0f : std::max(0.0f, r.dropRecharge[side] - now);
}

// A used drop comes back after the cooldown, one at a time, up to two.
void StepParadrop(Referee& r, float now)
{
    for (int side = 0; side < r.war.sideCount; side++)
        if (r.dropCharges[side] < ParadropMaxCharges && r.dropRecharge[side] > 0.0f && now >= r.dropRecharge[side])
        {
            r.dropCharges[side]++;
            r.dropRecharge[side] = r.dropCharges[side] < ParadropMaxCharges ? now + ParadropCooldown : 0.0f;
            if (Human(r, side))
                Radio(r, side, "Commander, a paradrop is ready again.");
        }
    // A dropped squad all on the ground (or after two minutes): it holds the drop zone -- the commander's order for a
    // human side, the planner's next task for the AI's.
    for (GroupRecord& rec : r.groups)
    {
        AIGroup* grp = rec.group;
        if (!rec.dropPending || !grp)
            continue;
        bool down = true;
        for (int id = 1; id <= MAX_UNITS_PER_GROUP && down; id++)
            if (AIUnit* unit = grp->UnitWithID(id); unit && unit->GetLifeState() == AIUnit::LSAlive)
                down = unit->GetVehicleIn() == nullptr;
        if (!down && now - rec.dropSince < 120.0f)
            continue;
        rec.dropPending = false;
        rec.lockedUntil = Human(r, rec.side) ? now + HumanLockSeconds : 0.0f;
        rec.task = TaskKind::Move;
        OrderPoint(rec, Ground(rec.dropX, rec.dropY), now);
        r.replan[rec.side] = true;
        WarLog(Name(rec.side) + " paradrop: " + Callsign(rec.id) + " on the ground, " + std::to_string(grp->NUnits()) + " men");
    }
}

bool ParadropInbound(const Referee& r, int side)
{
    return std::any_of(r.strikes.begin(), r.strikes.end(), [side](const Strike& s) { return s.side == side && s.paradrop; });
}

bool ParadropFor(Referee& r, int side, float x, float y, std::string* reason)
{
    const auto refuse = [&](const std::string& why)
    {
        if (reason)
            *reason = why;
        return false;
    };
    if (!r.active || !r.started || side == NoSide)
        return refuse("no war");
    const float now = Now();
    const std::string aircraft = ParadropAircraft(r, side);
    if (aircraft.empty() || ParadropSquadType(r) < 0)
        return refuse("this war has no paradrop");
    if (const float wait = ParadropWait(r, side, now); wait > 0.0f)
        return refuse("the next drop is ready in " + std::to_string(static_cast<int>(wait)) + " s");
    if (r.war.pool[side] < ParadropCost)
        return refuse("not enough supplies");
    if (r.live[side] + 8 * ParadropSquads > r.config.cap)
        return refuse("the side has all the men it may have");
    if (GLandscape && GLandscape->SurfaceY(x, y) < 0.5f)
        return refuse("that is water");
    AICenter* center = GWorld->GetCenter(r.config.engineSide[side]);
    GameState* gs = GWorld->GetGameState();
    if (!center || !gs || center->NGroups() >= MaxGroups - 1)
        return refuse("no crew available");
    // It takes off from the HQ's helipad, as the helicopter taxi does: a helicopter put into the air with its engine
    // off falls, and the first drops were "shot down" two seconds after they were called (2026-10-28 test).
    const int hq = HqOf(r, side);
    Vector3 pad = hq >= 0 ? ParkingSlot(r, side, hq, true) : Ground(x, y - 2500.0f);
    for (const Structure& st : r.structures)
        if (const EntityAI* o = st.object; st.base == hq && st.kind == Helipad && o && !o->IsDammageDestroyed())
            pad = o->Position();
    // A second drop called while the first helicopter still stands on the pad takes off beside it, not on top of it:
    // two Mi17s on one spot blew each other up and both drops were "shot down" (owner, 2026-10-28: "i tried on the
    // soviet side, and do not see any parachute soldiers").
    float sx = pad.X(), sy = pad.Z();
    const auto clear = [&](float px, float py)
    {
        for (const Strike& st : r.strikes)
            if (const EntityAI* other = st.plane; other && !other->IsDammageDestroyed() &&
                                                  std::hypot(other->Position().X() - px, other->Position().Z() - py) < 30.0f)
                return false;
        return GLandscape == nullptr || GLandscape->SurfaceY(px, py) > 0.5f;
    };
    for (int k = 0; k < 24 && !clear(sx, sy); k++)
    {
        const float a = 6.2831853f * static_cast<float>(k % 8) / 8.0f, radius = 35.0f * static_cast<float>(1 + k / 8);
        sx = pad.X() + std::sin(a) * radius;
        sy = pad.Z() + std::cos(a) * radius;
    }
    const float len = std::max(1.0f, std::hypot(x - sx, y - sy));
    const float dx = (x - sx) / len, dy = (y - sy) / len;
    const float size = static_cast<float>(LandRange) * LandGrid;
    EntityAI* made = CreateVehicleAt(RString(aircraft.c_str()), sx, sy);
    Transport* heli = dyn_cast<Transport>(made);
    if (!heli)
    {
        if (made)
            DeleteVehicle(made);
        return refuse("no " + aircraft + " in this game's vehicles");
    }
    Ref<AIGroup> group = new AIGroup();
    center->AddGroup(group);
    group->AddFirstWaypoint(Ground(sx, sy));
    Mission mis;
    mis._action = Mission::Arcade;
    center->SendMission(group, mis);
    GetNetworkManager().CreateObject(group);
    GameValue pos = gs->CreateGameValue(GameArray);
    static_cast<GameArrayType&>(pos).Add(GameValue(sx));
    static_cast<GameArrayType&>(pos).Add(GameValue(sy));
    GameValue args = gs->CreateGameValue(GameArray);
    static_cast<GameArrayType&>(args).Add(GameValue(RString(r.config.airPilot[side].c_str())));
    static_cast<GameArrayType&>(args).Add(pos);
    EntityAI* pilot = dyn_cast<EntityAI>(GetObject(A1UnitCreate(gs, GameValueExt(group.GetRef()), args)));
    if (!pilot)
    {
        group->RemoveFromCenter();
        DeleteVehicle(heli);
        return refuse("no pilot available");
    }
    group->AddVehicle(heli);
    char code[400];
    const float heading = std::atan2(dx, dy) * 57.29578f;
    std::snprintf(code, sizeof(code),
                  "_t moveInDriver _o; _o setDir %.1f; _o flyInHeight %.0f; (group _t) setBehaviour \"CARELESS\"; "
                  "(group _t) setCombatMode \"BLUE\"",
                  heading, ParadropHeight);
    GameVarSpace space;
    gs->BeginContext(&space);
    gs->VarSetLocal("_o", GameValueExt(static_cast<EntityAI*>(heli)), true, true);
    gs->VarSetLocal("_t", GameValueExt(pilot), true, true);
    gs->EvaluateMultiple(code);
    gs->EndContext();
    Strike drop;
    drop.side = side;
    drop.paradrop = true;
    drop.plane = heli;
    drop.group = group.GetRef();
    drop.x = x;
    drop.y = y;
    drop.startedAt = now;
    drop.exit = Ground(std::clamp(x + dx * 3500.0f, 50.0f, size - 50.0f), std::clamp(y + dy * 3500.0f, 50.0f, size - 50.0f));
    if (group->MainSubgroup())
        group->Move(group->MainSubgroup(), Ground(x + dx * 500.0f, y + dy * 500.0f), Command::Undefined);
    r.strikes.push_back(drop);
    r.war.pool[side] -= ParadropCost;
    Ledger(r, side, Cost::Support, -ParadropCost);
    r.lastDrop[side] = now;
    r.dropCharges[side]--;
    if (r.dropRecharge[side] <= 0.0f)
        r.dropRecharge[side] = now + ParadropCooldown; // the next one back
    char where[64];
    std::snprintf(where, sizeof(where), "%.0f, %.0f", x, y);
    WarLog(Name(side) + " paradrop on " + where + " (" + aircraft + ")");
    Radio(r, side, "Paradrop inbound: a rifle squad by air. Green light in about a minute.");
    return true;
}

// Over the point: the squad is made aboard and jumps, each man under his own parachute, spaced along the track.
void DropSquad(Referee& r, Strike& s)
{
    s.dropped = true;
    s.droppedAt = Now();
    Transport* heli = s.plane;
    const int type = ParadropSquadType(r);
    const int base = HqOf(r, s.side);
    if (!heli || type < 0 || base < 0)
        return;
    static const char* chutes[] = {"ParachuteWest", "ParachuteEast", "ParachuteG"};
    const int engine = r.config.engineSide[s.side] == TWest ? 0 : r.config.engineSide[s.side] == TEast ? 1 : 2;
    // Across the track: the squads land side by side, 80 m apart, and each holds its own half of the drop zone.
    const Vector3 v = heli->Speed();
    const float len = std::max(0.1f, std::hypot(v.X(), v.Z()));
    const float ax = -v.Z() / len, ay = v.X() / len;
    std::string who;
    for (int k = 0; k < ParadropSquads; k++)
    {
        const float off = (static_cast<float>(k) - 0.5f * static_cast<float>(ParadropSquads - 1)) * 80.0f;
        const Vector3 at = Ground(heli->Position().X() + ax * off, heli->Position().Z() + ay * off);
        const int id = SpawnSquad(r, s.side, base, true, type, &at);
        GroupRecord* rec = nullptr;
        for (GroupRecord& g : r.groups)
            if (g.id == id)
                rec = &g;
        if (!rec || !rec->group)
            continue;
        // Each man under his own canopy: a stick behind the helicopter, 15 m apart and staggered either side, 25 m below
        // it and never lower than 150 m over the ground. 6 m under it and spaced by its speed, the first man was in its
        // rotor and the men of a slow pass on top of each other: some died (owner, 2026-10-28).
        char code[768];
        std::snprintf(code, sizeof(code),
                      "_h = getPos _p; _d = getDir _p; _sx = sin _d; _sy = cos _d; _z = ((_h select 2) - 25) max 150; _i = 0; "
                      "{_c = _t createVehicle [_h select 0, _h select 1, 0]; _b = 20 + 15 * _i; _l = (_i mod 2) * 12 - 6; "
                      "_c setPos [(_h select 0) - _sx * _b + _sy * _l + %.1f, (_h select 1) - _sy * _b - _sx * _l + %.1f, _z]; "
                      "_x moveInDriver _c; if (vehicle _x == _x) then {_x setPos [(_h select 0) + 4 * _i + %.1f, (_h select 1) + %.1f, 0]}; "
                      "_i = _i + 1} forEach units _o",
                      ax * off, ay * off, ax * off, ay * off);
        RunWith(code, GameValueExt(rec->group.GetLink()), GameValueExt(static_cast<EntityAI*>(heli)), RString(chutes[engine]));
        // No order while the men hang under their canopies: told to move, an AI soldier steps out of his "vehicle",
        // the parachute, and falls (owner, 2026-10-28: "they detached from the soldiers"). Landed, the squad holds the
        // drop zone (StepParadrop). Locked meanwhile, so the planner leaves it alone too.
        rec->task = TaskKind::None;
        rec->objective = -1;
        rec->lockedUntil = Now() + 120.0f;
        rec->dropPending = true;
        rec->dropX = s.x + ax * off * 0.5f;
        rec->dropY = s.y + ay * off * 0.5f;
        rec->dropSince = Now();
        who += (who.empty() ? "" : " and ") + Callsign(id);
    }
    if (who.empty())
    {
        Radio(r, s.side, "The paradrop could not be made: no men to drop.");
        return;
    }
    r.replan[s.side] = true;
    WarLog(Name(s.side) + " paradrop: " + who + " jump over " + std::to_string(static_cast<int>(s.x)) + ", " +
           std::to_string(static_cast<int>(s.y)));
    Radio(r, s.side, "Green light. " + who + (ParadropSquads > 1 ? " are" : " is") + " on the ground soon: they hold the drop zone.");
    if (AIGroup* grp = s.group; grp && grp->MainSubgroup())
        grp->Move(grp->MainSubgroup(), s.exit, Command::Undefined);
}

// The AI commander drops its squads on the town its attack is pressing hardest (most squads on it), 300 m short on
// its own side. Its first drop goes in at the start, as soon as its attack is under way (owner, 2026-10-28: "both
// AIs should use them up in the beginning"); later ones when the cooldown allows and it can spare the supplies.
void AiParadrop(Referee& r, int side, float now)
{
    // The opening: both drops in the first minutes, with no supplies held back for them.
    const bool opening = now - r.warStart < 300.0f;
    if (ParadropWait(r, side, now) > 0.0f || r.war.pool[side] < ParadropCost + (opening ? 0.0f : 300.0f) ||
        now - r.warStart < 30.0f || now < r.nextAiDrop[side])
        return;
    r.nextAiDrop[side] = now + (opening ? 40.0f : 60.0f);
    std::vector<int> pressing(r.war.defs.size(), 0);
    for (const GroupRecord& rec : r.groups)
        if (rec.side == side && rec.task == TaskKind::Attack && rec.objective >= 0 &&
            rec.objective < static_cast<int>(pressing.size()))
            pressing[rec.objective]++;
    const int target = static_cast<int>(std::max_element(pressing.begin(), pressing.end()) - pressing.begin());
    if (pressing.empty() || pressing[target] == 0)
        return;
    const ObjectiveDef& d = r.war.defs[target];
    float fx = d.x, fy = d.y - 1.0f, best = 1.0e9f;
    for (size_t o = 0; o < r.war.defs.size(); o++)
        if (r.war.states[o].owner == side)
            if (const float dd = std::hypot(r.war.defs[o].x - d.x, r.war.defs[o].y - d.y); dd < best)
            {
                best = dd;
                fx = r.war.defs[o].x;
                fy = r.war.defs[o].y;
            }
    const float len = std::max(1.0f, std::hypot(fx - d.x, fy - d.y));
    ParadropFor(r, side, d.x + (fx - d.x) / len * 300.0f, d.y + (fy - d.y) / len * 300.0f, nullptr);
}

bool ParadropRequest(Referee& r, int side, const std::string& kind, const GameArrayType& args)
{
    if (kind != "paradrop" || args.Size() < 2)
        return false;
    std::string why;
    if (!ParadropFor(r, side, Num(args, 0), Num(args, 1), &why))
        Radio(r, side, "Commander, no paradrop: " + why + ".");
    return true;
}
