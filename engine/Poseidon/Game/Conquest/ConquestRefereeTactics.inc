// SPDX-License-Identifier: GPL-3.0-or-later
// How the AI's squads fight on the way to and at their objective: formations by phase, armour in support of
// the infantry, helicopters kept off a defended town (owner, 2026-10-27: "use established military strategies:
// how units are supported by tanks and helicopters, the formations of soldiers -- as real and interesting as
// possible"). Included by ConquestReferee.cpp inside its anonymous namespace.
//
// - Movement to contact: far out a squad on foot moves in a staggered column, aware (quick, and on the roads);
//   within 900 m it opens into a wedge; within 350 m it goes in in line, in combat. Holding a town: line.
// - Armour supports, it does not lead into a town: a tank squad attacking stops in overwatch 450 m short of it,
//   on its own approach, and covers the town until friendly infantry is within 400 m of it; then it goes in with
//   them. (Tanks alone in streets are lost to rockets; from the edge their guns reach the town.)
// - Gunships stand off 700 m from the town and fire from there, unless the side knows of enemy armour in it:
//   then they go for it.
// - An air assault squad lands short of a town where enemies are known (600 m, on its approach), not on it, and
//   walks in; the mortars and the plane (AiBarrage) work on the town meanwhile.
// Squads the commander or a player leads are left alone; so are supply squads, crews at a gun, ferries.

enum class Formation
{
    Unset,
    Column,
    Wedge,
    Line
};

const char* FormationScript(Formation f)
{
    switch (f)
    {
        case Formation::Column: return "_o setFormation \"STAG COLUMN\"; _o setBehaviour \"AWARE\"";
        case Formation::Wedge: return "_o setFormation \"WEDGE\"; _o setBehaviour \"AWARE\"";
        case Formation::Line: return "_o setFormation \"LINE\"; _o setBehaviour \"COMBAT\"";
        default: return nullptr;
    }
}

// Friendly infantry (squads on foot or dismounted, not crews) within `reach` of (x, y): men.
int InfantryNear(const Referee& r, int side, float x, float y, float reach)
{
    int men = 0;
    for (const GroupRecord& g : r.groups)
    {
        AIGroup* gg = g.group;
        if (g.side != side || !gg || !gg->Leader() || IsSupply(r, g) || g.ferry)
            continue;
        if (g.type >= 0 && g.type < static_cast<int>(r.config.squads.size()) && r.config.squads[g.type].mounted)
            continue; // a crew
        if (std::hypot(gg->Leader()->Position().X() - x, gg->Leader()->Position().Z() - y) < reach)
            men += gg->NUnits();
    }
    return men;
}

bool ArmourKnownAt(int side, const ObjectiveDef& d)
{
    for (const Contact& c : KnownEnemies(side))
        if (c.vehicle && c.age <= 120.0f && std::hypot(c.x - d.x, c.y - d.y) < d.radius + 200.0f)
            return true;
    return false;
}

// A point `back` metres from objective `d` towards (x, y): on the squad's own approach, and on dry land -- over the
// sea off a coastal town it is brought in towards the town until it is ashore (an air assault set its men down in the
// ocean, owner 2026-10-28).
Vector3 ShortOf(const ObjectiveDef& d, float x, float y, float back)
{
    const float len = std::max(1.0f, std::hypot(x - d.x, y - d.y));
    for (float b = back; b > 0.0f; b -= 25.0f)
    {
        const float px = d.x + (x - d.x) / len * b, py = d.y + (y - d.y) / len * b;
        if (!GLandscape || GLandscape->SurfaceY(px, py) > 1.0f)
            return Ground(px, py);
    }
    return Ground(d.x, d.y);
}

void StepTactics(Referee& r, float now)
{
    for (GroupRecord& rec : r.groups)
    {
        AIGroup* grp = rec.group;
        // Every 8 s for a squad, staggered by its id.
        if (!grp || !grp->Leader() || !grp->MainSubgroup() || static_cast<int>(now) % 8 != rec.id % 8 || rec.tacticsAt == static_cast<int>(now))
            continue;
        rec.tacticsAt = static_cast<int>(now);
        if (rec.objective != rec.tacticsObjective) // a new task: no overwatch or stand-off left over from the last
        {
            rec.overwatch = rec.standoff = false;
            rec.overwatchSince = 0.0f;
            rec.tacticsObjective = rec.objective;
        }
        if (PlayerLeads(grp) || IsSupply(r, rec) || rec.ferry || rec.gunPost >= 0 || rec.taxi || rec.duty != 0 ||
            (Human(r, rec.side) && now < rec.lockedUntil) || rec.objective < 0 || rec.objective >= static_cast<int>(r.war.defs.size()) ||
            (rec.task != TaskKind::Attack && rec.task != TaskKind::Defend))
        {
            rec.overwatch = rec.standoff = false;
            continue;
        }
        const ObjectiveDef& d = r.war.defs[rec.objective];
        const Vector3 at = grp->Leader()->Position();
        const float dist = std::hypot(at.X() - d.x, at.Z() - d.y);
        const std::string role = rec.type >= 0 && rec.type < static_cast<int>(r.config.squads.size()) ? r.config.squads[rec.type].role : "foot";
        // Armour: overwatch short of the town until infantry is close to it.
        if (role == "armour" && rec.task == TaskKind::Attack)
        {
            // In with the infantry, or alone after two minutes with none coming: armour that waited for infantry
            // which never came sat outside the town for the rest of the war.
            const bool infantryIn = InfantryNear(r, rec.side, d.x, d.y, d.radius + 400.0f) >= 4 ||
                                    (rec.overwatch && now - rec.overwatchSince > 120.0f);
            if (!infantryIn && dist < 900.0f && !rec.overwatch && rec.overwatchSince >= 0.0f) // (-1: it went in already)
            {
                rec.overwatch = true;
                rec.overwatchSince = now;
                rec.destination = ShortOf(d, at.X(), at.Z(), 450.0f);
                MoveGroup(rec, rec.destination);
                rec.orderedAt = now;
                WarLog(Name(rec.side) + " group " + std::to_string(rec.id) + " in overwatch of " + d.name);
            }
            else if (infantryIn && rec.overwatch)
            {
                rec.overwatch = false;
                rec.overwatchSince = -1.0f; // in: not back out to overwatch for this town
                Order(rec, d, now);         // in with the infantry, or alone
            }
            continue;
        }
        // Gunships: stand off unless there is armour to kill.
        if (role == "gunship" && rec.task == TaskKind::Attack)
        {
            const bool armour = ArmourKnownAt(rec.side, d);
            if (!armour && dist < 1500.0f && !rec.standoff)
            {
                rec.standoff = true;
                rec.destination = ShortOf(d, at.X(), at.Z(), 700.0f);
                MoveGroup(rec, rec.destination);
                rec.orderedAt = now;
            }
            else if (armour && rec.standoff)
            {
                rec.standoff = false;
                Order(rec, d, now);
            }
            continue;
        }
        // An air assault still aboard: its landing zone short of a defended town.
        if (role == "air" && rec.task == TaskKind::Attack && !rec.standoff && !rec.parkedHeli && dist < 2500.0f && dist > 900.0f)
        {
            bool defended = false;
            for (const Contact& c : KnownEnemies(rec.side))
                defended |= c.age <= 180.0f && std::hypot(c.x - d.x, c.y - d.y) < d.radius + 150.0f;
            if (defended)
            {
                rec.standoff = true; // lands there (Dismount at 300 m of its destination), then walks in
                rec.destination = ShortOf(d, at.X(), at.Z(), 600.0f);
                MoveGroup(rec, rec.destination);
                rec.orderedAt = now;
                WarLog(Name(rec.side) + " group " + std::to_string(rec.id) + " lands short of " + d.name + ": it is defended");
            }
        }
        // Formations by phase, for squads that fight on foot.
        if (role == "armour" || role == "gunship")
            continue;
        const Formation want = rec.task == TaskKind::Defend ? (dist < d.radius + 100.0f ? Formation::Line : Formation::Wedge)
                               : dist > 900.0f             ? Formation::Column
                               : dist > 350.0f             ? Formation::Wedge
                                                           : Formation::Line;
        if (static_cast<int>(want) != rec.formation)
        {
            rec.formation = static_cast<int>(want);
            RunWith(FormationScript(want), GameValueExt(grp), GameValue(), RString());
        }
    }
}
