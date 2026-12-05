// SPDX-License-Identifier: GPL-3.0-or-later
// Operations: the commander's planned attack in phases (the owner's design notes, 2026-10-27, item 7: "recon,
// prepare, attack, consolidate ... choose an objective, assign units"). Included by ConquestReferee.cpp inside its
// anonymous namespace, after ConquestRefereeOrders.inc (Order, BarrageFor).
//
// The commander picks squads and a town. Recon: a recon squad among them goes to an observation point 450 m short
// of the town and watches it (45 s there, four minutes at most); the rest gather at an assembly point 750 m short,
// on their own approach. Prepare: once they are gathered (five minutes at most) the mortars fire on the enemy known
// in the town, and the attack waits 20 s for them. Attack: every squad goes in together (tanks keep to overwatch
// until the infantry is in, ConquestRefereeTactics.inc). Consolidate: the town taken, the smallest squad holds it
// and the rest stand by in it for the commander's next order. HQ says each phase on the radio. Any other order to
// a squad takes it out of the operation; an operation with no squad left is over.

struct OperationPlan
{
    int id = 0;
    int side = NoSide;
    int target = -1;
    std::string name;
    int phase = 0; // 0 recon, 1 prepare, 2 attack, 3 done
    float phaseAt = 0.0f;
    float ax = 0.0f, ay = 0.0f; // the assembly point
    bool fired = false;         // the preparation fire is called
};

std::vector<OperationPlan>& Operations()
{
    static std::vector<OperationPlan> ops; // an operation whose squads are gone (a new war) ends by itself
    return ops;
}

bool InOperation(const GroupRecord& rec, int op)
{
    return rec.operation == op && rec.group && rec.group->Leader();
}

std::string RoleOf(const Referee& r, const GroupRecord& rec)
{
    return rec.type >= 0 && rec.type < static_cast<int>(r.config.squads.size()) ? r.config.squads[rec.type].role : std::string();
}

// The commander's operation: squads `ids` against town `target`. "" when it starts, else why not.
std::string StartOperation(Referee& r, int side, const std::vector<int>& ids, int target)
{
    if (target < 0 || target >= static_cast<int>(r.war.defs.size()) || r.war.states[target].owner == side)
        return "pick a town the enemy (or nobody) holds";
    static const char* names[] = {"Hammer", "Anvil", "Thunder", "Iron Fist", "Spearhead", "Nightfall", "Red Dawn", "Overlord"};
    OperationPlan op;
    static int nextId = 0;
    op.id = ++nextId;
    op.side = side;
    op.target = target;
    op.name = names[std::rand() % 8];
    op.phaseAt = Now();
    const ObjectiveDef& d = r.war.defs[target];
    float sx = 0.0f, sy = 0.0f;
    int n = 0;
    for (GroupRecord& rec : r.groups)
        if (rec.side == side && rec.group && rec.group->Leader() && std::find(ids.begin(), ids.end(), rec.id) != ids.end() &&
            !IsSupply(r, rec) && !rec.ferry && rec.gunPost < 0 && !PlayerLeads(rec.group))
        {
            sx += rec.group->Leader()->Position().X();
            sy += rec.group->Leader()->Position().Z();
            n++;
        }
    if (!n)
        return "none of those squads can take part";
    const Vector3 assembly = ShortOf(d, sx / static_cast<float>(n), sy / static_cast<float>(n), 750.0f);
    op.ax = assembly.X();
    op.ay = assembly.Z();
    const float now = Now();
    bool recon = false;
    for (GroupRecord& rec : r.groups)
        if (rec.side == side && rec.group && rec.group->Leader() && std::find(ids.begin(), ids.end(), rec.id) != ids.end() &&
            !IsSupply(r, rec) && !rec.ferry && rec.gunPost < 0 && !PlayerLeads(rec.group))
        {
            rec.operation = op.id;
            rec.duty = 0;
            rec.task = TaskKind::Move;
            rec.objective = -1;
            rec.lockedUntil = now + 3600.0f;
            const bool scout = !recon && RoleOf(r, rec) == "recon";
            recon |= scout;
            const Vector3 to = scout ? ShortOf(d, rec.group->Leader()->Position().X(), rec.group->Leader()->Position().Z(), 450.0f)
                                     : Ground(op.ax + static_cast<float>((rec.id * 37) % 60) - 30.0f, op.ay + static_cast<float>((rec.id * 53) % 60) - 30.0f);
            rec.operationScout = scout;
            OrderPoint(rec, to, now);
        }
    if (!recon)
        op.phase = 1; // nobody to scout: straight to the assembly
    Operations().push_back(op);
    WarLog("commander: operation " + op.name + " against " + d.name + " (" + std::to_string(n) + " squads)");
    Radio(r, side, "All units in operation " + op.name + ": " + (recon ? "recon of " + d.name + ", the rest assemble short of it."
                                                                       : "assemble short of " + d.name + "."));
    return std::string();
}

void StepOperations(Referee& r, float now)
{
    std::vector<OperationPlan>& ops = Operations();
    for (size_t i = 0; i < ops.size();)
    {
        OperationPlan& op = ops[i];
        const ObjectiveDef& d = r.war.defs[op.target];
        std::vector<GroupRecord*> squads;
        for (GroupRecord& rec : r.groups)
            if (InOperation(rec, op.id))
                squads.push_back(&rec);
        if (squads.empty() || op.phase == 3)
        {
            ops.erase(ops.begin() + static_cast<std::ptrdiff_t>(i));
            continue;
        }
        i++;
        const float since = now - op.phaseAt;
        if (op.phase == 0) // recon
        {
            bool watching = false;
            for (GroupRecord* rec : squads)
                if (rec->operationScout &&
                    std::hypot(rec->group->Leader()->Position().X() - rec->destination.X(), rec->group->Leader()->Position().Z() - rec->destination.Z()) < 100.0f)
                    watching = true;
            if ((watching && since > 45.0f) || since > 240.0f)
            {
                op.phase = 1;
                op.phaseAt = now;
                int seen = 0;
                for (const Contact& c : KnownEnemies(op.side))
                    seen += c.age <= 120.0f && std::hypot(c.x - d.x, c.y - d.y) < d.radius + 150.0f ? 1 : 0;
                Radio(r, op.side, "Operation " + op.name + ": recon reports " + std::to_string(seen) + " enemy at " + d.name + ". Assemble.");
                for (GroupRecord* rec : squads)
                    if (rec->operationScout)
                        OrderPoint(*rec, Ground(op.ax, op.ay), now);
            }
        }
        else if (op.phase == 1) // prepare: gather, then the mortars
        {
            int gathered = 0;
            for (GroupRecord* rec : squads)
                gathered += std::hypot(rec->group->Leader()->Position().X() - op.ax, rec->group->Leader()->Position().Z() - op.ay) < 180.0f ? 1 : 0;
            const bool ready = gathered * 4 >= static_cast<int>(squads.size()) * 3 || since > 300.0f;
            if (ready && !op.fired)
            {
                op.fired = true;
                op.phaseAt = now; // the 20 s for the shells start now
                float best = 0.0f, bx = d.x, by = d.y;
                const std::vector<Contact> enemies = KnownEnemies(op.side);
                for (const Contact& c : enemies)
                {
                    if (c.age > 120.0f || std::hypot(c.x - d.x, c.y - d.y) > d.radius + 150.0f)
                        continue;
                    float score = 0.0f;
                    for (const Contact& e : enemies)
                        score += e.age <= 120.0f && std::hypot(e.x - c.x, e.y - c.y) < 60.0f ? 1.0f : 0.0f;
                    if (score > best)
                    {
                        best = score;
                        bx = c.x;
                        by = c.y;
                    }
                }
                std::string why;
                const bool shells = best > 0.0f && BarrageFor(r, op.side, bx, by, &why);
                Radio(r, op.side, "Operation " + op.name + ": in position. " + (shells ? "Preparation fire on " + d.name + "." : "Stand by."));
            }
            else if (op.fired && now - op.phaseAt > 20.0f)
            {
                op.phase = 2;
                op.phaseAt = now;
                Radio(r, op.side, "All units in operation " + op.name + ": attack " + d.name + "!");
                for (GroupRecord* rec : squads)
                {
                    rec->task = TaskKind::Attack;
                    rec->objective = op.target;
                    rec->lockedUntil = now + 3600.0f;
                    Order(*rec, d, now);
                }
            }
        }
        else if (op.phase == 2) // the attack, until the town is ours
        {
            if (r.war.states[op.target].owner == op.side)
            {
                op.phase = 3;
                GroupRecord* hold = squads.front();
                for (GroupRecord* rec : squads)
                    if (rec->group->NUnits() < hold->group->NUnits())
                        hold = rec;
                for (GroupRecord* rec : squads)
                {
                    rec->operation = 0;
                    rec->task = TaskKind::Defend;
                    rec->objective = op.target;
                    rec->lockedUntil = now + HumanLockSeconds;
                }
                Radio(r, op.side, "Operation " + op.name + " complete: " + d.name + " is ours. " + Callsign(hold->id) +
                                      " holds it; the others await your orders.");
                WarLog("commander: operation " + op.name + " complete");
            }
        }
    }
}

// The commander's (a client's) operation order: [ids, x, y], the town under (x, y).
std::string OperationAt(Referee& r, int side, const std::vector<int>& ids, float x, float y)
{
    for (size_t o = 0; o < r.war.defs.size(); o++)
        if (std::hypot(r.war.defs[o].x - x, r.war.defs[o].y - y) <= r.war.defs[o].radius * 1.2f)
            return StartOperation(r, side, ids, static_cast<int>(o));
    return "click a town";
}

bool OperationRequest(Referee& r, int side, const std::string& kind, const GameArrayType& args)
{
    if (kind != "operation" || args.Size() < 3 || args[0].GetType() != GameArray)
        return false;
    std::vector<int> ids;
    const GameArrayType& list = args[0];
    for (int i = 0; i < list.Size(); i++)
        ids.push_back(static_cast<int>(Num(list, i)));
    if (const std::string why = OperationAt(r, side, ids, Num(args, 1), Num(args, 2)); !why.empty())
        Radio(r, side, "Commander, no operation: " + why + ".");
    return true;
}
