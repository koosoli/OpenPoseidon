// SPDX-License-Identifier: GPL-3.0-or-later
// Standing orders the commander gives a squad (owner, 2026-10-27: "commands like seek and destroy, or escort,
// and others that might be useful"). Included by ConquestReferee.cpp inside its anonymous namespace.
//
// - Seek and destroy: round a point, the squad goes for the nearest enemy the side knows of within 400 m of
//   it, fire at will; with none known it sweeps the area, a new spot within 250 m every time.
// - Patrol: a loop of four points 150 m round the point, walked again and again, aware.
// - Escort: it follows a friendly squad (a truck, a tank, a squad on foot), 30 m behind its leader.
// Each is a move order the commander gave (TaskKind::Move, locked like his others); any other order of his
// ends it. The step below gives the squad its next point; TrackGroups drives it there as for any move.

enum Duty
{
    DutyNone = 0,
    DutySeek = 1,
    DutyPatrol = 2,
    DutyEscort = 3,
};

const char* DutyName(int duty)
{
    switch (duty)
    {
        case DutySeek: return "Seek and destroy";
        case DutyPatrol: return "Patrol";
        case DutyEscort: return "Escort";
        default: return "";
    }
}

// The squads `ids` take duty `duty` round (x, y), or escort squad `of`. "" when done, else why not.
std::string GiveDuty(Referee& r, int side, const std::vector<int>& ids, int duty, float x, float y, int of)
{
    const GroupRecord* escorted = nullptr;
    for (const GroupRecord& g : r.groups)
        if (g.id == of && g.side == side && g.group && g.group->Leader())
            escorted = &g;
    if (duty == DutyEscort && !escorted)
        return "click a squad or vehicle of ours to escort";
    const float now = Now();
    int n = 0;
    for (GroupRecord& rec : r.groups)
    {
        AIGroup* grp = rec.group;
        if (rec.side != side || !grp || !grp->Leader() || std::find(ids.begin(), ids.end(), rec.id) == ids.end() ||
            rec.id == of || rec.ferry || rec.gunPost >= 0 || rec.taxi || PlayerLeads(grp))
            continue;
        rec.duty = duty;
        rec.operation = 0;
        rec.dutyOf = of;
        rec.dutyX = x;
        rec.dutyY = y;
        rec.dutyStep = 0;
        rec.task = TaskKind::Move;
        rec.objective = -1;
        rec.engageName.clear();
        rec.lockedUntil = now + HumanLockSeconds;
        rec.orderedAt = -1.0e9f; // its first point at once
        rec.dutyAt = -1.0e9f;
        RunWith(duty == DutyPatrol ? "_o setCombatMode \"YELLOW\"; _o setBehaviour \"AWARE\""
                                   : "_o setCombatMode \"RED\"; _o setBehaviour \"COMBAT\"",
                GameValueExt(grp), GameValue(), RString());
        n++;
    }
    if (!n)
        return "none of those squads can take it";
    const std::string what = duty == DutyEscort ? std::string("escort ") + Callsign(of) : DutyName(duty);
    WarLog("commander: " + std::to_string(n) + " squad(s) on " + what);
    for (const GroupRecord& rec : r.groups)
        if (rec.id == ids.front())
            VoiceConfirm(rec, duty == DutySeek, duty == DutySeek     ? "seeking and destroying"
                                                : duty == DutyPatrol ? "on patrol"
                                                                     : "escorting " + Callsign(of));
    r.replan[side] = true;
    return std::string();
}

// Once a tick: each squad on duty gets its next point.
void StepDuties(Referee& r, float now)
{
    for (GroupRecord& rec : r.groups)
    {
        AIGroup* grp = rec.group;
        if (rec.duty == DutyNone || !grp || !grp->Leader())
            continue;
        if (rec.task != TaskKind::Move || now >= rec.lockedUntil)
        {
            rec.duty = DutyNone; // another order replaced it, or it ran out
            continue;
        }
        const Vector3 at = grp->Leader()->Position();
        Vector3 go = rec.destination;
        bool order = false;
        if (rec.duty == DutySeek && now - rec.dutyAt > 15.0f)
        {
            rec.dutyAt = now;
            float best = 400.0f;
            bool found = false;
            for (const Contact& c : KnownEnemies(rec.side))
                if (const float d = std::hypot(c.x - rec.dutyX, c.y - rec.dutyY); c.age <= 90.0f && d < best)
                {
                    best = d;
                    go = Ground(c.x, c.y);
                    found = true;
                }
            if (!found && std::hypot(at.X() - go.X(), at.Z() - go.Z()) < 40.0f + 200.0f * (rec.dutyStep == 0))
            {
                // Nobody known here: sweep -- the next spot within 250 m of the point.
                const float a = static_cast<float>(++rec.dutyStep) * 2.39996f + static_cast<float>(rec.id);
                const float reach = 80.0f + static_cast<float>((rec.dutyStep * 53) % 170);
                go = Ground(rec.dutyX + std::cos(a) * reach, rec.dutyY + std::sin(a) * reach);
            }
            order = std::hypot(go.X() - rec.destination.X(), go.Z() - rec.destination.Z()) > 20.0f;
        }
        else if (rec.duty == DutyPatrol)
        {
            const float a = static_cast<float>(rec.dutyStep % 4) * 1.5708f;
            const Vector3 point = Ground(rec.dutyX + std::cos(a) * 150.0f, rec.dutyY + std::sin(a) * 150.0f);
            if (std::hypot(at.X() - point.X(), at.Z() - point.Z()) < 40.0f || now - rec.dutyAt > 120.0f)
            {
                rec.dutyStep++;
                rec.dutyAt = now;
                const float b = static_cast<float>(rec.dutyStep % 4) * 1.5708f;
                go = Ground(rec.dutyX + std::cos(b) * 150.0f, rec.dutyY + std::sin(b) * 150.0f);
                order = true;
            }
            else if (rec.dutyStep == 0 && rec.dutyAt < 0.0f)
            {
                rec.dutyAt = now;
                go = point;
                order = true;
            }
        }
        else if (rec.duty == DutyEscort && now - rec.dutyAt > 10.0f)
        {
            rec.dutyAt = now;
            const GroupRecord* escorted = nullptr;
            for (const GroupRecord& g : r.groups)
                if (g.id == rec.dutyOf && g.group && g.group->Leader())
                    escorted = &g;
            // The AI's convoy escort ends with the run: the truck back at the HQ (or gone), the planner has the squad.
            if (rec.dutyAi && (!escorted || (IsSupply(r, *escorted) && escorted->supplyState != 1)))
            {
                rec.duty = DutyNone;
                rec.dutyAi = false;
                rec.task = TaskKind::None;
                rec.lockedUntil = -1.0e9f;
                r.replan[rec.side] = true;
                continue;
            }
            if (!escorted)
            {
                rec.duty = DutyNone; // the squad it escorted is gone: it holds where it is
                OrderPoint(rec, at, now);
                continue;
            }
            const Vector3 lead = escorted->group->Leader()->Position();
            const Vector3 dir = escorted->group->Leader()->Direction();
            const float len = std::max(0.01f, std::hypot(dir.X(), dir.Z()));
            go = Ground(lead.X() - dir.X() / len * 30.0f, lead.Z() - dir.Z() / len * 30.0f);
            order = std::hypot(go.X() - rec.destination.X(), go.Z() - rec.destination.Z()) > 25.0f;
        }
        if (order)
            OrderPoint(rec, go, now);
    }
}

// The commander's (a client's) duty order: [ids, duty, x, y, of].
bool DutyRequest(Referee& r, int side, const std::string& kind, const GameArrayType& args)
{
    if (kind != "duty" || args.Size() < 5 || args[0].GetType() != GameArray)
        return false;
    std::vector<int> ids;
    const GameArrayType& list = args[0];
    for (int i = 0; i < list.Size(); i++)
        ids.push_back(static_cast<int>(Num(list, i)));
    if (const std::string why = GiveDuty(r, side, ids, static_cast<int>(Num(args, 1)), Num(args, 2), Num(args, 3),
                                         static_cast<int>(Num(args, 4)));
        !why.empty())
        Radio(r, side, "Commander, not possible: " + why + ".");
    return true;
}

// The AI commander protects its supply line (owner, 2026-10-27: "protecting supply lines and so on"): a truck on
// a run into danger -- a stop facing the enemy, an enemy seen within 400 m of its way, or a truck of the side lost
// in the last quarter of an hour -- gets a squad as escort, the nearest free one within 1.5 km (no task, or
// holding a quiet place), two escorts at most at a time. The escort ends with the run (StepDuties).
float DistanceToSegment(float px, float py, float ax, float ay, float bx, float by)
{
    const float dx = bx - ax, dy = by - ay;
    const float len2 = dx * dx + dy * dy;
    const float t = len2 > 0.0f ? std::clamp(((px - ax) * dx + (py - ay) * dy) / len2, 0.0f, 1.0f) : 0.0f;
    return std::hypot(px - (ax + t * dx), py - (ay + t * dy));
}

void AiEscorts(Referee& r, int side, float now)
{
    int escorts = 0;
    for (const GroupRecord& g : r.groups)
        escorts += g.side == side && g.duty == DutyEscort && g.dutyAi ? 1 : 0;
    if (escorts >= 2)
        return;
    const std::vector<Contact> enemies = KnownEnemies(side);
    for (const GroupRecord& truck : r.groups)
    {
        AIGroup* tg = truck.group;
        if (truck.side != side || !IsSupply(r, truck) || truck.supplyState != 1 || !tg || !tg->Leader() || truck.supplyTarget < 0)
            continue;
        if (std::any_of(r.groups.begin(), r.groups.end(), [&](const GroupRecord& g) { return g.duty == DutyEscort && g.dutyOf == truck.id; }))
            continue;
        const Vector3 at = tg->Leader()->Position();
        const ObjectiveDef& to = r.war.defs[truck.supplyTarget];
        bool danger = now - r.truckLostAt[side] < 900.0f;
        for (const auto& [base, share] : truck.supplyRoute)
            for (int n : r.war.defs[base].neighbours)
                danger |= r.war.states[n].owner != side && r.war.states[n].owner != NoSide;
        for (const Contact& c : enemies)
            danger |= c.age <= 120.0f && DistanceToSegment(c.x, c.y, at.X(), at.Z(), to.x, to.y) < 400.0f;
        if (!danger)
            continue;
        GroupRecord* best = nullptr;
        float bestDist = 1500.0f;
        for (GroupRecord& g : r.groups)
        {
            AIGroup* gg = g.group;
            if (g.side != side || !gg || !gg->Leader() || IsSupply(r, g) || g.ferry || g.gunPost >= 0 || g.taxi || g.detachedFrom ||
                g.duty != DutyNone || PlayerLeads(gg) || now < g.lockedUntil || gg->NUnits() < 3 ||
                (g.task != TaskKind::None && g.task != TaskKind::Defend))
                continue;
            if (g.task == TaskKind::Defend && g.objective >= 0 && (r.war.states[g.objective].contested || Fighting(g, now)))
                continue; // holding a place under attack: it stays
            const float d = std::hypot(gg->Leader()->Position().X() - at.X(), gg->Leader()->Position().Z() - at.Z());
            if (d < bestDist)
            {
                bestDist = d;
                best = &g;
            }
        }
        if (!best)
            continue;
        best->duty = DutyEscort;
        best->dutyAi = true;
        best->dutyOf = truck.id;
        best->dutyAt = -1.0e9f;
        best->task = TaskKind::Move;
        best->objective = -1;
        best->lockedUntil = now + 1200.0f; // the planner leaves it to the run (ended in StepDuties)
        best->orderedAt = -1.0e9f;
        WarLog(Name(side) + " " + Callsign(best->id) + " escorts supply truck " + Callsign(truck.id) + " to " + to.name);
        if (++escorts >= 2)
            return;
    }
}
