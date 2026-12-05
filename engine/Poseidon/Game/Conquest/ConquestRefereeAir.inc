// SPDX-License-Identifier: GPL-3.0-or-later
// Conquest's air support, included by ConquestReferee.cpp inside its anonymous namespace: the side's attack
// plane, flown in by an AI pilot, drops a stick of bombs on the point the commander called. See
// CONQUEST-PLAN.md (status 2026-10-26).

// Air cover (owner, 2026-11-02: "add the possibility to have an a10 secure a certain place for 3 minutes with its board
// gun, so it flies around (with sometimes barrelroles for good measure) and will engage enemies that are in a certain
// radius. it should also fly relativly low"): the same plane, cost and rearming as the air strike, but it holds over
// the point instead of bombing it -- low, its gun only, turning on every enemy the side knows of within CoverRadius,
// orbiting the point when there is none, now and then rolling right round -- for CoverTime, then leaves.
constexpr float CoverTime = 180.0f;   // seconds over the point
constexpr float CoverRadius = 450.0f; // it engages enemies this near the point
constexpr float CoverOrbit = 650.0f;  // with none, it circles the point this far out
constexpr float CoverHeight = 70.0f;  // metres it flies at
constexpr float CoverCeiling = 110.0f; // and no higher, its gun runs too (planeCeiling)

EntityAI* KnownEnemyNear(const Referee& r, int side, float x, float y, float reach); // ConquestRefereeOrders.inc

bool AirStrikeFor(Referee& r, int side, float x, float y, std::string* reason, bool cover)
{
    const auto refuse = [&](const std::string& why)
    {
        if (reason)
            *reason = why;
        return false;
    };
    if (!r.active || !r.started || side == NoSide)
        return refuse("no war");
    if (r.config.airBombs <= 0 || r.config.airPlane[side].empty())
        return refuse("this war has no air support");
    const float now = Now();
    if (now < r.lastAir[side] + r.config.airCooldown)
        return refuse("the plane is rearming");
    if (const float wait = SupportWait(r, now); wait > 0.0f)
        return refuse("support is ready " + std::to_string(static_cast<int>(wait)) + " s from now");
    for (const Strike& s : r.strikes)
        if (s.side == side && !s.paradrop)
            return refuse("a plane is already on its way");
    if (r.war.pool[side] < r.config.airCost)
        return refuse("not enough supplies");
    AICenter* center = GWorld->GetCenter(r.config.engineSide[side]);
    GameState* gs = GWorld->GetGameState();
    if (!center || !gs || center->NGroups() >= MaxGroups)
        return refuse("no pilot available");
    // It comes in over the side's own ground: from its nearest objective, through the target.
    float fx = x, fy = y - 1.0f, best = 1.0e9f;
    for (size_t o = 0; o < r.war.defs.size(); o++)
        if (r.war.states[o].owner == side)
            if (const float d = std::hypot(r.war.defs[o].x - x, r.war.defs[o].y - y); d < best && d > 50.0f)
            {
                best = d;
                fx = r.war.defs[o].x;
                fy = r.war.defs[o].y;
            }
    const float len = std::max(1.0f, std::hypot(x - fx, y - fy));
    const float dx = (x - fx) / len, dy = (y - fy) / len;
    const float size = static_cast<float>(LandRange) * LandGrid;
    const float sx = std::clamp(x - dx * 3000.0f, 50.0f, size - 50.0f), sy = std::clamp(y - dy * 3000.0f, 50.0f, size - 50.0f);
    EntityAI* made = CreateVehicleAt(RString(r.config.airPlane[side].c_str()), sx, sy);
    Transport* plane = dyn_cast<Transport>(made);
    if (!plane)
    {
        if (made)
            DeleteVehicle(made);
        return refuse("no " + r.config.airPlane[side] + " in this game's vehicles");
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
        DeleteVehicle(plane);
        return refuse("no pilot available");
    }
    group->AddVehicle(plane);
    // Airborne at 150 m, heading for the target at speed: the AI pilot flies it from there.
    char code[400];
    const float heading = std::atan2(dx, dy) * 57.29578f;
    // Air cover: low, fighting (free to fire) instead of flying through careless and holding its fire
    std::snprintf(code, sizeof(code),
                  "_t moveInDriver _o; _o setPos [%.1f, %.1f, 150]; _o setDir %.1f; _o setVelocity [%.1f, %.1f, 0]; "
                  "_o flyInHeight %.0f; _o planeCeiling %.0f; (group _t) setBehaviour \"%s\"; (group _t) setCombatMode \"%s\"",
                  sx, sy, heading, dx * 90.0f, dy * 90.0f, cover ? CoverHeight : 120.0f, cover ? CoverCeiling : 0.0f,
                  cover ? "COMBAT" : "CARELESS", cover ? "RED" : "BLUE");
    if (cover)
    {
        // its gun only: every weapon that fires no bullets taken off it (the A-10's Mavericks), if it has a gun at all
        std::vector<const WeaponType*> drop;
        bool gun = false;
        for (int i = 0; i < plane->NMagazineSlots(); i++)
        {
            const MagazineSlot& slot = plane->GetMagazineSlot(i);
            const MagazineType* mt = slot._magazine ? slot._magazine->_type : nullptr;
            const bool bullets = mt && slot._mode >= 0 && slot._mode < mt->_modes.Size() && mt->_modes[slot._mode]->_ammo &&
                                 mt->_modes[slot._mode]->_ammo->_simulation == AmmoShotBullet;
            gun |= bullets;
            if (!bullets && slot._weapon && std::find(drop.begin(), drop.end(), slot._weapon) == drop.end())
                drop.push_back(slot._weapon);
        }
        if (gun)
            for (const WeaponType* w : drop)
                plane->RemoveWeapon(w);
    }
    GameVarSpace space;
    gs->BeginContext(&space);
    gs->VarSetLocal("_o", GameValueExt(static_cast<EntityAI*>(plane)), true, true);
    gs->VarSetLocal("_t", GameValueExt(pilot), true, true);
    gs->EvaluateMultiple(code);
    gs->EndContext();
    Strike strike;
    strike.side = side;
    strike.plane = plane;
    strike.group = group.GetRef();
    strike.x = x;
    strike.y = y;
    strike.startedAt = now;
    strike.exit = Ground(std::clamp(x + dx * 4000.0f, 50.0f, size - 50.0f), std::clamp(y + dy * 4000.0f, 50.0f, size - 50.0f));
    strike.cover = cover;
    if (group->MainSubgroup())
        group->Move(group->MainSubgroup(), cover ? Ground(x, y) : Ground(x + dx * 600.0f, y + dy * 600.0f), Command::Undefined);
    r.strikes.push_back(strike);
    r.war.pool[side] -= r.config.airCost;
    Ledger(r, side, Cost::Support, -r.config.airCost);
    r.lastAir[side] = now;
    char where[64];
    std::snprintf(where, sizeof(where), "%.0f, %.0f", x, y);
    WarLog(Name(side) + (cover ? " air cover over " : " air strike on ") + where + " (" + r.config.airPlane[side] + ")");
    Radio(r, side, cover ? "Air cover inbound: guns only, three minutes over the point. On station in about forty seconds."
                         : "Air support inbound, " + std::to_string(r.config.airBombs) + " bombs. Time on target about forty seconds.");
    return true;
}

// Air cover over its point, every frame until its time is up: the nearest enemy the side knows of within CoverRadius is
// its target, else the next leg of an orbit round the point; now and then, nothing to shoot, a barrel roll.
void StepCover(Referee& r, Strike& s, float now)
{
    Transport* plane = s.plane;
    const Person* pilot = plane ? plane->Driver() : nullptr;
    AIGroup* grp = s.group;
    if (!plane || !pilot || !grp)
        return;
    const float d = std::hypot(plane->Position().X() - s.x, plane->Position().Z() - s.y);
    if (s.coverUntil <= 0.0f)
    {
        if (d > CoverOrbit + 300.0f)
            return; // still on its way
        s.coverUntil = now + CoverTime;
        s.nextRoll = now + 25.0f;
        Radio(r, s.side, "Air cover on station. Three minutes.");
        WarLog(Name(s.side) + " air cover on station");
    }
    if (now >= s.coverUntil)
    {
        Radio(r, s.side, "Air cover off station, returning to base.");
        WarLog(Name(s.side) + " air cover ends");
        s.dropped = true; // it leaves, and goes after a while as a strike's plane does
        s.droppedAt = now;
        RunWith("(group _o) setCombatMode \"BLUE\"; (group _o) setBehaviour \"CARELESS\"; _o planeCeiling 0; _o flyInHeight 150",
                GameValueExt(static_cast<EntityAI*>(plane)), GameValue());
        if (grp->MainSubgroup())
            grp->Move(grp->MainSubgroup(), s.exit, Command::Undefined);
        return;
    }
    // on a strafing pass the trigger held: its target in a narrow cone ahead and in range, the gun fires (the AI fires only
    // on a near perfect aim: 16 rounds in half a minute over a column of tanks)
    if (EntityAI* target = s.engaged; target && !target->IsDammageDestroyed())
    {
        const Vector3 to = target->Position() - plane->Position();
        const float dist = to.Size();
        if (dist > 80.0f && dist < 1200.0f && plane->Direction().DotProduct(to) > 0.995f * dist)
            for (int i = 0; i < plane->NMagazineSlots(); i++)
            {
                const MagazineSlot& slot = plane->GetMagazineSlot(i);
                const MagazineType* mt = slot._magazine ? slot._magazine->_type : nullptr;
                if (mt && slot._magazine->_ammo > 0 && slot._mode >= 0 && slot._mode < mt->_modes.Size() &&
                    mt->_modes[slot._mode]->_ammo && mt->_modes[slot._mode]->_ammo->_simulation == AmmoShotBullet)
                {
                    plane->ForceFire(i);
                    break;
                }
            }
    }
    if (now < s.nextOrder)
        return;
    // its target kept while it lives and stays near the point (told again, the AI's attack run starts over: a target
    // given every 4 s, it fired 4 rounds in half a minute); else the nearest enemy the side knows of near the point
    EntityAI* enemy = s.engaged;
    if (!enemy || enemy->IsDammageDestroyed() || std::hypot(enemy->Position().X() - s.x, enemy->Position().Z() - s.y) > CoverRadius * 1.3f)
        enemy = KnownEnemyNear(r, s.side, s.x, s.y, CoverRadius);
    if (enemy)
    {
        s.nextOrder = now + 4.0f;
        if (enemy != s.engaged)
        {
            // on to it with the gun: the group knows it, the pilot targets it and fires
            s.engaged = enemy;
            WarLog(Name(s.side) + " air cover engaging " + std::string(enemy->GetType()->GetName()));
            RunWith("(group _o) reveal _p; (driver _o) doTarget _p; (driver _o) doFire _p", GameValueExt(static_cast<EntityAI*>(plane)),
                    GameValueExt(enemy));
        }
        return;
    }
    s.engaged = nullptr;
    // nothing to shoot: the next leg of the orbit, a sixth of the circle every 6 s
    s.nextOrder = now + 6.0f;
    s.orbit = (s.orbit + 1) % 6;
    const float a = static_cast<float>(s.orbit) * (2.0f * 3.14159265f / 6.0f);
    const float size = static_cast<float>(LandRange) * LandGrid;
    const float ox = std::clamp(s.x + std::sin(a) * CoverOrbit, 50.0f, size - 50.0f);
    const float oy = std::clamp(s.y + std::cos(a) * CoverOrbit, 50.0f, size - 50.0f);
    if (grp->MainSubgroup())
        grp->Move(grp->MainSubgroup(), Ground(ox, oy), Command::Undefined);
    // and now and then, high enough to come out of it, right round once
    const float height = plane->Position().Y() - Ground(plane->Position().X(), plane->Position().Z()).Y();
    if (now >= s.nextRoll && height > 55.0f)
    {
        s.nextRoll = now + 35.0f + static_cast<float>(s.orbit) * 4.0f;
        RunWith("_o planeRoll 1", GameValueExt(static_cast<EntityAI*>(plane)), GameValue());
        WarLog(Name(s.side) + " air cover rolls");
    }
}

// The bombs: released over the target, each aimed at its own point of the stick.
void DropBombs(Referee& r, Strike& s)
{
    Transport* plane = s.plane;
    const AmmoType* ammo = dynamic_cast<const AmmoType*>(VehicleTypes.New(RString(r.config.airAmmo.c_str())));
    if (!ammo)
        ammo = dynamic_cast<const AmmoType*>(VehicleTypes.New(RString(r.config.barrageAmmo.c_str())));
    if (!plane || !ammo)
        return;
    const Vector3 from = plane->Position() - Vector3(0.0f, 4.0f, 0.0f);
    Vector3 track = plane->Speed();
    track[1] = 0.0f;
    if (track.SquareSize() < 1.0f)
        track = Vector3(s.x - from.X(), 0.0f, s.y - from.Z());
    track.Normalize();
    for (int i = 0; i < r.config.airBombs; i++)
    {
        const float along = (static_cast<float>(i) - 0.5f * static_cast<float>(r.config.airBombs - 1)) * r.config.airSpread;
        Vector3 aim = Ground(s.x + track.X() * along, s.y + track.Z() * along);
        const float speed = 120.0f;
        const float t = aim.Distance(from) / speed;
        aim[1] += 0.5f * 9.81f * t * t; // what gravity takes on the way down
        const Vector3 v = (aim - from).Normalized() * speed;
        Shot* shot = NewShot(plane, ammo, nullptr); // the plane's own bombs: hits are its (and its side's)
        if (!shot)
            continue;
        shot->SetOrient(v.Normalized(), VUp);
        shot->SetSpeed(v);
        shot->SetPosition(from + track * (static_cast<float>(i) * 1.5f));
        GWorld->AddFastVehicle(shot);
        if (GWorld->GetMode() == GModeNetware)
            GetNetworkManager().CreateVehicle(shot, VLTFast, "", -1);
    }
    s.dropped = true;
    s.droppedAt = Now();
    WarLog(Name(s.side) + " air strike: bombs away");
    Radio(r, s.side, "Bombs away.");
    if (AIGroup* grp = s.group; grp && grp->MainSubgroup())
        grp->Move(grp->MainSubgroup(), s.exit, Command::Undefined);
}

bool PeopleUse(const EntityAI* vehicle); // ConquestRefereeMove.inc

void ClearStrike(Strike& s)
{
    if (PeopleUse(s.plane)) // a person took it over or stands by it: it stays (tester, 2026-10-31)
        return;
    if (AIGroup* grp = s.group)
    {
        for (int id = 1; id <= MAX_UNITS_PER_GROUP; id++)
            if (AIUnit* unit = grp->UnitWithID(id); unit && unit->GetPerson())
                DeleteVehicle(unit->GetPerson());
    }
    if (Transport* plane = s.plane)
        DeleteVehicle(plane);
}

// Every frame: release over the target, then fly off and vanish.
void StepStrikes(Referee& r, float now)
{
    for (size_t i = 0; i < r.strikes.size();)
    {
        Strike& s = r.strikes[i];
        Transport* plane = s.plane;
        // Only a plane that is still flying, with a living pilot, can drop: shot down (or its pilot
        // killed) before the target, the strike does not happen and the supplies are gone.
        const Person* pilot = plane ? plane->Driver() : nullptr;
        const bool flying = plane && !plane->IsDammageDestroyed() && pilot && !pilot->IsDammageDestroyed();
        if (!flying && (!s.dropped || !plane))
        {
            if (!s.dropped)
            {
                Radio(r, s.side, s.paradrop ? "Paradrop lost: the helicopter is down."
                                 : s.cover    ? "Air cover lost: the plane is down."
                                              : "Air support lost: the plane is down.");
                WarLog(Name(s.side) + (s.paradrop ? " paradrop lost: the helicopter was shot down before the drop zone"
                                                  : " air strike lost: the plane was shot down before the target"));
            }
            r.strikes.erase(r.strikes.begin() + static_cast<std::ptrdiff_t>(i));
            continue;
        }
        if (s.cover && !s.dropped)
        {
            // turned back if it never gets there (as a strike that cannot find its target)
            if (s.coverUntil <= 0.0f && now - s.startedAt > 120.0f)
            {
                Radio(r, s.side, "Air cover could not reach the point and turns back.");
                s.dropped = true;
                s.droppedAt = now;
                if (AIGroup* grp = s.group; grp && grp->MainSubgroup())
                    grp->Move(grp->MainSubgroup(), s.exit, Command::Undefined);
            }
            else
                StepCover(r, s, now);
        }
        else if (!s.dropped)
        {
            const float d = std::hypot(plane->Position().X() - s.x, plane->Position().Z() - s.y);
            // Over the target, or as close as this pass gets (the distance grows again within 400 m).
            if (d < 140.0f || (s.closest < 400.0f && d > s.closest + 20.0f))
                s.paradrop ? DropSquad(r, s) : DropBombs(r, s);
            else if (now - s.startedAt > (s.paradrop ? 400.0f : 120.0f)) // a helicopter takes off from the HQ first
            {
                Radio(r, s.side, s.paradrop ? "The paradrop could not find the drop zone and turns back."
                                            : "Air support could not find the target and turns back.");
                s.dropped = true;
                s.droppedAt = now;
            }
            s.closest = std::min(s.closest, d);
        }
        else if (now - s.droppedAt > 45.0f)
        {
            ClearStrike(s);
            r.strikes.erase(r.strikes.begin() + static_cast<std::ptrdiff_t>(i));
            continue;
        }
        i++;
    }
}

void ApplyAlliance(Referee& r);
