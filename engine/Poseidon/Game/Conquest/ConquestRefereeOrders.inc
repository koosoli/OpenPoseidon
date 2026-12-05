// SPDX-License-Identifier: GPL-3.0-or-later
// The commander's contextual orders for selected squads (the command bar: engage a target, hold fire, stop,
// board, get out / land and unload, land, to base, supply runs, fight). Included by ConquestReferee.cpp inside
// its anonymous namespace.

// The player asks HQ for mortars (or the plane) on an objective by name: fired at the densest group of
// enemies the side knows of there, else at the objective's post. HQ's answer either way.
std::string SupportRequestFor(Referee& r, int side, const std::string& objective, bool air)
{
    int found = -1;
    for (size_t o = 0; o < r.war.defs.size(); o++)
        if (_stricmp(r.war.defs[o].name.c_str(), objective.c_str()) == 0)
            found = static_cast<int>(o);
    if (found < 0)
        return "HQ: no objective called " + objective + ".";
    const ObjectiveDef& d = r.war.defs[found];
    float x = d.x, y = d.y, best = 0.0f;
    const std::vector<Contact> enemies = KnownEnemies(side);
    for (const Contact& c : enemies)
    {
        if (c.age > 90.0f || std::hypot(c.x - d.x, c.y - d.y) > d.radius + 150.0f)
            continue;
        float score = 0.0f;
        for (const Contact& e : enemies)
            if (e.age <= 90.0f && std::hypot(e.x - c.x, e.y - c.y) <= 60.0f)
                score += e.vehicle ? 2.0f : 1.0f;
        if (score > best)
        {
            best = score;
            x = c.x;
            y = c.y;
        }
    }
    std::string why;
    const bool fired = air ? AirStrikeFor(r, side, x, y, &why) : BarrageFor(r, side, x, y, &why);
    WarLog(Name(side) + " HQ: the player asked for " + (air ? "an air strike" : "mortars") + " on " + d.name +
           (fired ? "" : " -- refused: " + why));
    if (!fired)
        return "HQ: negative, " + why + ".";
    return air ? "HQ: air support inbound to " + d.name + ", about forty seconds."
               : "HQ: mortars firing on " + d.name + (best > 0.0f ? ", on the enemy we have seen there." : ".");
}

// The building or vehicle nearest (x, y), within 30 m, that is not the side's own; nullptr if none.
EntityAI* TargetNear(const Referee& r, int side, float x, float y)
{
    GameState* gs = GWorld->GetGameState();
    if (!gs)
        return nullptr;
    GameValue pos = gs->CreateGameValue(GameArray);
    static_cast<GameArrayType&>(pos).Add(GameValue(x));
    static_cast<GameArrayType&>(pos).Add(GameValue(y));
    const GameValue near = RunWith("_o nearObjects 30", pos, GameValue());
    if (near.GetType() != GameArray)
        return nullptr;
    const GameArrayType& list = near;
    EntityAI* best = nullptr;
    float bestDist = 1.0e9f;
    for (int i = 0; i < list.Size(); i++)
    {
        EntityAI* e = dyn_cast<EntityAI>(GetObject(list[i]));
        if (!e || dynamic_cast<Person*>(e) || e->IsDammageDestroyed() || dynamic_cast<Shot*>(e))
            continue;
        if (!dynamic_cast<Building*>(e) && !dynamic_cast<Transport*>(e))
            continue; // houses and vehicles: not trees, flags or crates
        if (e->GetTargetSide() == r.config.engineSide[side])
            continue;
        bool post = false; // the war's own furniture: command post tents, flags, arsenal boxes
        for (const Post& p : r.posts)
            if (e == p.tent.GetLink() || e == p.flag.GetLink() || e == p.arsenal.GetLink())
                post = true;
        if (post)
            continue;
        const float d = std::hypot(e->Position().X() - x, e->Position().Z() - y);
        if (d < bestDist)
        {
            bestDist = d;
            best = e;
        }
    }
    return best;
}

// The enemy `side` knows of nearest (x, y), within `reach`: a man or vehicle, alive (its target database).
EntityAI* KnownEnemyNear(const Referee& r, int side, float x, float y, float reach)
{
    AICenter* center = GWorld ? GWorld->GetCenter(r.config.engineSide[side]) : nullptr;
    if (!center)
        return nullptr;
    EntityAI* best = nullptr;
    float bestDist = reach;
    for (int t = 0; t < center->NTargets(); t++)
    {
        const AITargetInfo& info = center->GetTarget(t);
        EntityAI* e = info._idExact;
        if (!e || info._destroyed || info._vanished || !center->IsEnemy(info._side) || e->IsDammageDestroyed() ||
            Glob.time - info._time > 90.0f)
            continue;
        if (const float d = std::hypot(info._pos.X() - x, info._pos.Z() - y); d < bestDist)
        {
            bestDist = d;
            best = e;
        }
    }
    return best;
}

std::string EngageFor(Referee& r, int side, const std::vector<int>& ids, float x, float y)
{
    EntityAI* target = TargetNear(r, side, x, y);
    // A house clicked with enemies the side knows of in and around it: the enemies first (owner, 2026-10-27);
    // the house itself only when nobody is there.
    if (!target || !dynamic_cast<Transport*>(target))
        if (EntityAI* enemy = KnownEnemyNear(r, side, x, y, 60.0f))
            target = enemy;
    // Engage on a town the side does not hold: the town is the target, not the house nearest the click. Tanks
    // told to engage another village shelled one house and stayed where they were (owner, 2026-10-27). A
    // vehicle there is still a target of its own.
    for (size_t o = 0; o < r.war.defs.size(); o++)
    {
        const ObjectiveDef& d = r.war.defs[o];
        if (r.war.states[o].owner == side || std::hypot(d.x - x, d.y - y) > d.radius * 1.2f ||
            (target && dynamic_cast<Transport*>(target)))
            continue;
        if (!OrderGroupsFor(r, side, ids, d.x, d.y))
            return std::string();
        for (const GroupRecord& rec : r.groups)
            if (rec.side == side && rec.group && std::find(ids.begin(), ids.end(), rec.id) != ids.end())
                RunWith("_o setCombatMode \"RED\"; _o setBehaviour \"COMBAT\"", GameValueExt(rec.group.GetLink()), GameValue());
        return d.name;
    }
    if (!target)
        return std::string();
    const float now = Now();
    int n = 0;
    for (GroupRecord& rec : r.groups)
    {
        AIGroup* grp = rec.group;
        if (rec.side != side || !grp || !grp->Leader() || !grp->MainSubgroup() ||
            std::find(ids.begin(), ids.end(), rec.id) == ids.end())
            continue;
        if (grp->Leader()->GetPerson() && grp->Leader()->GetPerson() != GWorld->GetRealPlayer() &&
            IsHumanPlayer(grp->Leader()->GetPerson()))
            continue; // a player's squad: he decides
        RunWith("_o setCombatMode \"RED\"; _o setBehaviour \"COMBAT\"", GameValueExt(grp), GameValue());
        grp->AddTarget(target, 1.0f, 1.0f, 0.0f); // they know it is there and what it is
        grp->Attack(grp->MainSubgroup(), target, Command::Undefined);
        rec.engageName = static_cast<const char*>(target->GetDisplayName());
        rec.duty = rec.operation = 0;
        rec.task = TaskKind::None; // no objective: the attack is the order; afterwards they wait
        rec.objective = -1;
        rec.holding = true;
        rec.destination = target->Position();
        rec.orderedAt = now;
        rec.lockedUntil = now + HumanLockSeconds;
        n++;
    }
    if (!n)
        return std::string();
    const std::string what = static_cast<const char*>(target->GetDisplayName());
    WarLog("commander: " + std::to_string(n) + " squad(s) engage " + (what.empty() ? std::string("a target") : what));
    for (const GroupRecord& rec : r.groups)
        if (rec.id == ids.front())
            VoiceConfirm(rec, true);
    return what.empty() ? std::string("the target") : what;
}

int CommandSquadsFor(Referee& r, int side, const std::vector<int>& ids, SquadCommand command)
{
    int n = 0;
    const float now = Now();
    for (GroupRecord& rec : r.groups)
    {
        AIGroup* grp = rec.group;
        if (rec.side != side || !grp || !grp->Leader() || std::find(ids.begin(), ids.end(), rec.id) == ids.end())
            continue;
        if (command != SquadCommand::Engage && command != SquadCommand::HoldFire)
        {
            rec.duty = rec.operation = 0; // a new order ends a standing one (ConquestRefereeDuties.inc), an operation
            rec.approach = 0;             // ... an attack from a side (ConquestRefereeApproach.inc)
        }
        if (grp->Leader()->GetPerson() && grp->Leader()->GetPerson() != GWorld->GetRealPlayer() &&
            IsHumanPlayer(grp->Leader()->GetPerson()))
            continue; // a player's squad: he decides
        Transport* heli = nullptr;
        for (int v = 0; v < grp->NVehicles(); v++)
            if (Transport* t = grp->GetVehicle(v); t && dynamic_cast<Helicopter*>(t) && !t->IsDammageDestroyed())
                heli = t;
        switch (command)
        {
            case SquadCommand::Engage:
                RunWith("_o setCombatMode \"RED\"; _o setBehaviour \"COMBAT\"", GameValueExt(grp), GameValue());
                break;
            case SquadCommand::HoldFire:
                RunWith("_o setCombatMode \"GREEN\"; _o setBehaviour \"AWARE\"", GameValueExt(grp), GameValue());
                break;
            case SquadCommand::Stop:
                rec.task = TaskKind::None;
                rec.objective = -1;
                rec.holding = false; // TrackGroups tells it to stand where it is
                rec.lockedUntil = now + HumanLockSeconds;
                break;
            case SquadCommand::Board:
                for (int id = 1; id <= MAX_UNITS_PER_GROUP; id++)
                    if (AIUnit* unit = grp->UnitWithID(id); unit && unit->IsFreeSoldier())
                        unit->OrderGetIn(true);
                grp->GetInVehicles();
                rec.landing = false;
                break;
            case SquadCommand::GetOut:
                Dismount(rec, heli);
                break;
            case SquadCommand::Land:
                if (heli)
                    heli->LandStarted(Transport::LMLand);
                break;
            case SquadCommand::SupplyRuns:
                if (IsSupply(r, rec) || grp->NVehicles() == 0 || heli)
                    continue; // needs a ground vehicle of its own
                rec.supplyDuty = true;
                rec.supplyState = 2; // first back to the HQ to load
                rec.supplyLoad = 0.0f;
                if (const int hq = HqOf(r, side); hq >= 0)
                    SupplyMove(rec, r.war.defs[hq], now);
                break;
            case SquadCommand::Fight:
                if (!rec.supplyDuty)
                    continue;
                rec.supplyDuty = false;
                if (rec.supplyLoad > 0.0f)
                    r.war.pool[side] += rec.supplyLoad; // what it carried goes back to the HQ's books
                rec.supplyLoad = 0.0f;
                rec.task = TaskKind::None;
                rec.lockedUntil = now; // the planner gives it a task
                break;
            case SquadCommand::ToBase:
            {
                if (rec.shipHeli) // the warship's helicopter: home to the ship (ConquestRefereeShipHeli.inc)
                {
                    ShipHeliHome(r, rec, now);
                    break;
                }
                int best = -1;
                float bestDist = 1.0e9f;
                for (size_t o = 0; o < r.war.defs.size(); o++)
                    if (r.war.states[o].owner == side)
                        if (const float d = Dist(grp->Leader()->Position(), r.war.defs[o]); d < bestDist)
                        {
                            bestDist = d;
                            best = static_cast<int>(o);
                        }
                if (best < 0)
                    continue;
                rec.task = TaskKind::Defend;
                rec.objective = best;
                rec.lockedUntil = now + HumanLockSeconds;
                Order(rec, r.war.defs[best], now);
                break;
            }
        }
        n++;
        WarLog("commander: " + Callsign(rec.id) + " " + SquadCommandName(command));
    }
    if (n)
        for (const GroupRecord& rec : r.groups)
            if (rec.id == ids.front())
                VoiceConfirm(rec, command == SquadCommand::Engage, SquadCommandName(command));
    return n;
}

// An AI commander's mortars and plane: on a cluster of known enemies at an objective it is attacking or
// that is threatened, never near its own men. Called before its purchases, so support gets the supplies first.
// Used with some sense (owner, 2026-10-27: "use air support smartly"): an enemy attacking one of its own bases
// comes first, then the enemy at the town it is attacking; armour gets the plane rather than mortars; a target
// too close to its own men gives way to the next best rather than to none.
void AiBarrage(Referee& r, int side, float now)
{
    if (SupportWait(r, now) > 0.0f)
        return;
    const bool mortars = r.config.barrageShells > 0 && now >= r.lastBarrage[side] + r.config.barrageCooldown &&
                         r.war.pool[side] >= r.config.barrageCost;
    const bool plane = r.config.airBombs > 0 && now >= r.lastAir[side] + r.config.airCooldown &&
                       r.war.pool[side] >= r.config.airCost &&
                       std::none_of(r.strikes.begin(), r.strikes.end(), [side](const Strike& s) { return s.side == side; });
    if (!mortars && !plane)
        return;
    std::vector<int> wanted(r.war.defs.size(), 0); // 2: the LLM named it, 1: attacked or threatened
    for (const GroupRecord& rec : r.groups)
        if (rec.side == side && rec.objective >= 0 && rec.objective < static_cast<int>(wanted.size()))
            wanted[rec.objective] = std::max(wanted[rec.objective], 1);
    if (r.llmBarrage[side] >= 0 && r.llmBarrage[side] < static_cast<int>(wanted.size()))
        wanted[r.llmBarrage[side]] = 2;
    const std::vector<Contact> enemies = KnownEnemies(side);
    struct Aim
    {
        float score, x, y;
        int objective;
        bool armour;
    };
    std::vector<Aim> aims;
    for (const Contact& c : enemies)
    {
        // Stale, or in the air: `height` is above sea level, so the ground's is taken off (it was not, and on
        // Everon nearly every enemy stood over 15 m up: the AI never called its mortars or plane).
        if (c.age > 60.0f || c.height - Ground(c.x, c.y).Y() > 15.0f)
            continue;
        int objective = -1;
        for (size_t o = 0; o < r.war.defs.size(); o++)
            if (wanted[o] && std::hypot(c.x - r.war.defs[o].x, c.y - r.war.defs[o].y) <= r.war.defs[o].radius + 300.0f)
                objective = static_cast<int>(o);
        if (objective < 0)
            continue;
        float score = 0.0f;
        bool armour = false;
        for (const Contact& e : enemies)
            if (e.age <= 60.0f && std::hypot(e.x - c.x, e.y - c.y) <= 80.0f)
            {
                score += e.vehicle ? 2.0f : 1.0f;
                armour |= e.vehicle;
            }
        // Two known enemies together are worth a barrage (a vehicle counts twice).
        if (score < 2.0f)
            continue;
        if (wanted[objective] == 2)
            score += 1.0f;
        if (r.war.states[objective].owner == side)
            score *= 1.5f; // the enemy at one of its own bases: first
        aims.push_back({score, c.x, c.y, objective, armour});
    }
    std::stable_sort(aims.begin(), aims.end(), [](const Aim& a, const Aim& b) { return a.score > b.score; });
    // Never on its own men: none within 90 m of the point (the mortars land within 40 m with an observer near).
    AICenter* center = GWorld->GetCenter(r.config.engineSide[side]);
    const auto dangerClose = [&](float x, float y)
    {
        for (int g = 0; center && g < center->NGroups(); g++)
            if (AIGroup* grp = center->GetGroup(g))
                for (int id = 1; id <= MAX_UNITS_PER_GROUP; id++)
                    if (AIUnit* unit = grp->UnitWithID(id); Alive(unit) && std::hypot(unit->Position().X() - x, unit->Position().Z() - y) < 90.0f)
                        return true;
        return false;
    };
    const auto aim = std::find_if(aims.begin(), aims.end(), [&](const Aim& a) { return !dangerClose(a.x, a.y); });
    if (aim == aims.end())
        return;
    const float bx = aim->x, by = aim->y, bestScore = aim->score;
    const int bestObjective = aim->objective;
    std::string why;
    // Armour: the plane's bombs, when it is ready; mortar rounds do little to a tank.
    if (aim->armour && plane && AirStrikeFor(r, side, bx, by, &why))
    {
        WarLog(Name(side) + " commander calls the plane on the armour at " + r.war.defs[bestObjective].name);
        return;
    }
    if (mortars && BarrageFor(r, side, bx, by, &why))
    {
        WarLog(Name(side) + " commander calls mortars on the enemy at " + r.war.defs[bestObjective].name);
        if (r.llmBarrage[side] == bestObjective)
            r.llmBarrage[side] = -1;
    }
    // The plane for what the mortars cannot reach or while they reload: worth it on armour or a crowd.
    else if (plane && bestScore >= 3.0f && AirStrikeFor(r, side, bx, by, &why))
    {
        WarLog(Name(side) + " commander calls an air strike on the enemy at " + r.war.defs[bestObjective].name);
        if (r.llmBarrage[side] == bestObjective)
            r.llmBarrage[side] = -1;
    }
}
