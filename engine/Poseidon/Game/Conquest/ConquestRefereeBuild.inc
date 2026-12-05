// SPDX-License-Identifier: GPL-3.0-or-later
// Conquest's production, included by ConquestReferee.cpp inside its anonymous namespace (owner, 2026-10-27:
// "a cool down period ... like a loading clock on the item icon", "a build mode system").
//
// Squads and a base's structures are built, not bought: an order joins its base's queue, and only the first
// in each base's queue is worked on. The price is paid a little at a time as the clock runs (Command &
// Conquer's way); when the base runs short of supplies -- or the side of men -- the clock stops, and it goes
// on by itself when there is enough again. A squad deploys when its clock is full and the base is quiet; a
// structure, once built, waits for the commander to click where it stands inside the base (the AI places its
// own). What a base can build depends on what stands there: soldiers need a barracks tent, vehicles a motor
// pool, aircraft a helipad. Every HQ starts with all three; any other base builds its own.

struct StructureDef
{
    const char* id;
    const char* name;
    const char* cls; // the CfgVehicles class put up
    float cost;
    float seconds;
    const char* unlocks;
    bool defence; // a defensive work: several to a base, nothing to unlock
};

constexpr StructureDef StructureDefs[] = {
    {"barracks", "Barracks tent", "Camp", 300.0f, 45.0f, "soldiers: rifle, recon, motorised, mechanised and air assault squads", false},
    {"motorpool", "Motor pool", "Shed", 500.0f, 60.0f, "vehicles: motorised and mechanised squads, tanks", false},
    {"helipad", "Helipad", "HeliH", 400.0f, 50.0f, "aircraft: air assault squads and gunships", false},
    {"sandbags", "Sandbag position", "Fortress1", 80.0f, 15.0f, "cover for the base's defenders (a defence)", true},
    {"mgnest", "MG nest", "M2StaticMG", 200.0f, 25.0f, "a machine gun a soldier of the base mans (a defence)", true},
    {"aid", "Aid station", "Camp", 250.0f, 40.0f, "treatment: soldiers near it heal, paid from the base's supplies", false},
};
constexpr int StructureCount = static_cast<int>(sizeof(StructureDefs) / sizeof(StructureDefs[0]));
constexpr int Barracks = 0, MotorPool = 1, Helipad = 2, Sandbags = 3, MgNest = 4, AidStation = 5;
constexpr int DefencesPerBase = 4; // of each kind
constexpr int BuildQueueMax = 5;           // orders a base holds, its clock's one included
constexpr float BuildSecondsPerSupply = 0.12f; // a rifle squad (160) 19 s, a tank (650) 78 s, a gunship (750) 90 s

// The structures squad type `def` needs at the base it is built at, as bits of StructureDefs.
unsigned Needs(const SquadDef& def)
{
    const std::string& role = def.role;
    if (role == "foot" || role == "recon")
        return 1u << Barracks;
    if (role == "motorised" || role == "mechanised")
        return (1u << Barracks) | (1u << MotorPool);
    if (role == "armour")
        return 1u << MotorPool;
    if (role == "air")
        return (1u << Barracks) | (1u << Helipad);
    if (role == "gunship")
        return 1u << Helipad;
    return 0; // supply trucks: loaded at the HQ
}

bool HasStructure(const Referee& r, int base, int kind)
{
    return std::any_of(r.structures.begin(), r.structures.end(),
                       [&](const Structure& s)
                       {
                           const EntityAI* o = s.object;
                           return s.base == base && s.kind == kind && o && !o->IsDammageDestroyed();
                       });
}

// "" when base `o` has what squad type `type` needs, else what it lacks ("a Barracks tent").
std::string MissingFor(const Referee& r, int o, int type)
{
    if (type < 0 || type >= static_cast<int>(r.config.squads.size()))
        return std::string();
    const unsigned needs = Needs(r.config.squads[type]);
    std::string missing;
    for (int k = 0; k < StructureCount; k++)
        if ((needs & (1u << k)) && !HasStructure(r, o, k))
            missing += (missing.empty() ? "a " : " and a ") + std::string(StructureDefs[k].name);
    return missing;
}

float BuildSeconds(const Referee& r, const Build& b)
{
    if (b.structure)
        return StructureDefs[b.type].seconds;
    return std::max(8.0f, r.config.squads[b.type].cost * BuildSecondsPerSupply);
}

float BuildCost(const Referee& r, const Build& b)
{
    return b.structure ? StructureDefs[b.type].cost : r.config.squads[b.type].cost;
}

// Put a structure of `kind` up at (x, y) for base `o`, turned to `heading` (degrees, 0 north; < 0: as created).
bool PutStructure(Referee& r, int o, int kind, float x, float y, float heading = -1.0f)
{
    EntityAI* object = CreateVehicleAt(RString(StructureDefs[kind].cls), x, y);
    if (!object)
    {
        LOG_WARN(Mission, "Conquest: the structure class {} could not be created", StructureDefs[kind].cls);
        return false;
    }
    if (heading >= 0.0f)
        RunWith("_o setDir _p", GameValueExt(object), GameValue(heading), RString());
    r.structures.push_back({o, kind, object});
    return true;
}

std::string PlacementRefusal(const Referee& r, int o, float x, float y);

// Where the danger comes from at base `o`, for `side`: towards the nearest enemy it knows of within a kilometre,
// else the nearest objective it does not hold. A unit vector; (0, 0) when there is nothing to face.
std::pair<float, float> ThreatDirection(const Referee& r, int side, int o)
{
    const ObjectiveDef& d = r.war.defs[o];
    float best = 1000.0f, tx = 0.0f, ty = 0.0f;
    for (const Contact& c : KnownEnemies(side))
        if (const float dist = std::hypot(c.x - d.x, c.y - d.y); c.age <= 180.0f && dist > 1.0f && dist < best)
        {
            best = dist;
            tx = (c.x - d.x) / dist;
            ty = (c.y - d.y) / dist;
        }
    if (tx == 0.0f && ty == 0.0f)
    {
        best = 1.0e9f;
        for (size_t i = 0; i < r.war.defs.size(); i++)
            if (const float dist = std::hypot(r.war.defs[i].x - d.x, r.war.defs[i].y - d.y);
                r.war.states[i].owner != side && dist > 1.0f && dist < best)
            {
                best = dist;
                tx = (r.war.defs[i].x - d.x) / dist;
                ty = (r.war.defs[i].y - d.y) / dist;
            }
    }
    return {tx, ty};
}

// The AI's place for a structure, under the commander's placement rules (PlacementRefusal): a defence on the
// side the danger comes from, facing it, just outside the command post; anything else behind the base. The
// ground decides which of the candidate spots will do, so no two bases come out alike. False when none will.
bool PlaceStructureAuto(Referee& r, int side, int o, int kind)
{
    const ObjectiveDef& d = r.war.defs[o];
    const auto [tx, ty] = ThreatDirection(r, side, o);
    const bool defence = StructureDefs[kind].defence;
    const float facing = (tx != 0.0f || ty != 0.0f) ? std::atan2(ty, tx) : 0.0f;
    const float centre = defence ? facing : facing + 3.14159265f;
    const float heading = (tx != 0.0f || ty != 0.0f) ? std::fmod(std::atan2(tx, ty) * 57.29578f + 360.0f, 360.0f) : -1.0f;
    const float rings[] = {0.45f, 0.65f, 0.85f, 0.3f};
    for (const float ring : rings)
    {
        const float reach = std::max(d.captureRadius + 12.0f, d.radius * ring);
        for (int k = 0; k < 13; k++)
        {
            // 0, +15, -15, +30, -30 ... degrees round the chosen side
            const float off = static_cast<float>((k + 1) / 2) * 0.2618f * (k % 2 ? 1.0f : -1.0f);
            const float x = d.x + std::cos(centre + off) * reach, y = d.y + std::sin(centre + off) * reach;
            if (PlacementRefusal(r, o, x, y).empty())
                return PutStructure(r, o, kind, x, y, defence ? heading : -1.0f);
        }
    }
    return false;
}

// A road (or a building's floor) under (x, y): the ground there is a roadway, whose surface is not the
// terrain's own (Landscape::RoadSurfaceY scans the roadway objects) -- or a runway, which is the terrain's own
// texture: "rw*" (Everon's rwb.paa, rwr, rwn), and the Airfield's runway is the HQ's whole middle.
bool OnRoadway(float x, float y)
{
    Texture* land = nullptr;
    Texture* road = nullptr;
    GLandscape->SurfaceY(x, y, nullptr, nullptr, &land);
    GLandscape->RoadSurfaceY(x, y, nullptr, nullptr, &road);
    if (road != land)
        return true;
    if (!land)
        return false;
    const std::string name = static_cast<const char*>(land->GetName());
    const size_t slash = name.find_last_of("\\/");
    const std::string file = slash == std::string::npos ? name : name.substr(slash + 1);
    return file.size() > 2 && (file[0] == 'r' || file[0] == 'R') && (file[1] == 'w' || file[1] == 'W');
}

// Why nothing may be built at base `o` now ("" when it may): no building in a fight (owner's proposal, 2026-10-27).
// The base's own quiet test -- contested, enemies near, under fire, just captured -- the same one deploying
// a squad there uses, so there is no flickering second definition.
std::string BaseBusyFighting(const Referee& r, int side, int o)
{
    std::string why;
    if (!SpawnEligible(r.war, side, o, Now(), r.tuning, &why))
        return r.war.defs[o].name + ": " + why;
    return std::string();
}

// Where a structure may stand for base `o`: inside the base, the base quiet, on dry, level ground off roads and
// out of buildings, clear of other structures and vehicles. "" when it may, else why not.
std::string PlacementRefusal(const Referee& r, int o, float x, float y)
{
    const ObjectiveDef& d = r.war.defs[o];
    if (std::hypot(x - d.x, y - d.y) > d.radius + 40.0f)
        return "outside " + d.name + ": build inside the base";
    if (const int owner = r.war.states[o].owner; owner != NoSide)
        if (std::string fighting = BaseBusyFighting(r, owner, o); !fighting.empty())
            return "not while " + fighting;
    if (!GLandscape)
        return std::string();
    // Its whole footprint off the road: a road kept free keeps the base's traffic moving (a deliberate
    // roadblock is another matter, for later).
    const float foot[5][2] = {{0.0f, 0.0f}, {6.0f, 6.0f}, {-6.0f, 6.0f}, {6.0f, -6.0f}, {-6.0f, -6.0f}};
    for (const auto& f : foot)
        if (OnRoadway(x + f[0], y + f[1]))
            return "on a road or in a building";
    const float h = GLandscape->SurfaceY(x, y);
    const float sx = GLandscape->SurfaceY(x + 6.0f, y) - GLandscape->SurfaceY(x - 6.0f, y);
    const float sy = GLandscape->SurfaceY(x, y + 6.0f) - GLandscape->SurfaceY(x, y - 6.0f);
    if (h < 2.0f)
        return "in the water";
    if (std::max(std::abs(sx), std::abs(sy)) > 0.2f * 12.0f)
        return "too steep here";
    for (const Structure& s : r.structures)
        if (const EntityAI* other = s.object; other && std::hypot(other->Position().X() - x, other->Position().Z() - y) < 14.0f)
            return "another structure stands here";
    for (const UnitRecord& u : r.units)
        if (const EntityAI* v = u.unit; u.vehicle && v && !v->IsDammageDestroyed() &&
                                        std::hypot(v->Position().X() - x, v->Position().Z() - y) < 10.0f)
            return "a vehicle stands here";
    return std::string();
}

// "" when `side` may queue this at base `o` (supplies and men are not asked: the clock waits for them).
std::string QueueRefusal(const Referee& r, int side, int o, int type, bool structure)
{
    if (!r.active || side == NoSide || o < 0 || o >= static_cast<int>(r.war.defs.size()))
        return "no such base";
    if (r.war.states[o].owner != side)
        return "not our base";
    if (structure)
    {
        if (type < 0 || type >= StructureCount)
            return "no such structure";
        if (std::string fighting = BaseBusyFighting(r, side, o); !fighting.empty())
            return "no building while " + fighting;
        if (StructureDefs[type].defence)
        {
            int count = 0;
            for (const Structure& st : r.structures)
                if (const EntityAI* obj = st.object; st.base == o && st.kind == type && obj && !obj->IsDammageDestroyed())
                    count++;
            for (const Build& b : r.builds)
                if (b.side == side && b.base == o && b.structure && b.type == type)
                    count++;
            if (count >= DefencesPerBase)
                return std::to_string(DefencesPerBase) + " of these at " + r.war.defs[o].name + " already";
        }
        else
        {
            if (HasStructure(r, o, type))
                return std::string(StructureDefs[type].name) + " already stands at " + r.war.defs[o].name;
            for (const Build& b : r.builds)
                if (b.side == side && b.base == o && b.structure && b.type == type)
                    return std::string(StructureDefs[type].name) + " is already being built here";
        }
    }
    else
    {
        if (type < 0 || type >= static_cast<int>(r.config.squads.size()))
            return "no such squad";
        const SquadDef& def = r.config.squads[type];
        if (Heavy(def) && r.war.defs[o].kind != ObjectiveKind::HQ && r.war.defs[o].kind != ObjectiveKind::Airfield)
            return "tanks and aircraft deploy at the HQ (or an airfield)";
        if (def.role == "supply" && r.war.defs[o].kind != ObjectiveKind::HQ)
            return "supply trucks are loaded at the HQ: build them there";
        if (const std::string missing = MissingFor(r, o, type); !missing.empty())
            return "needs " + missing + " at " + r.war.defs[o].name;
    }
    int queued = 0;
    for (const Build& b : r.builds)
        if (b.side == side && b.base == o)
            queued++;
    if (queued >= BuildQueueMax)
        return "the queue here is full (" + std::to_string(BuildQueueMax) + ")";
    return std::string();
}

std::string QueueBuild(Referee& r, int side, int o, int type, bool structure, bool human, bool soldier = false)
{
    std::string why = QueueRefusal(r, side, o, type, structure);
    if (!why.empty())
        return why;
    Build b;
    b.side = side;
    b.base = o;
    b.type = type;
    b.structure = structure;
    b.human = human;
    b.soldier = soldier;
    r.builds.push_back(b);
    const std::string what = structure ? std::string(StructureDefs[type].name) : r.config.squads[type].name;
    const bool an = std::string("AEIOU").find(what.front()) != std::string::npos || what.rfind("MG", 0) == 0;
    WarLog(Name(side) + " builds " + (an ? "an " : "a ") + what + " at " + r.war.defs[o].name + (human ? " (commander)" : ""));
    return std::string();
}

// Cancel the last queued order of this kind at base `o`; what it had paid goes back to the base.
bool CancelBuild(Referee& r, int side, int o, int type, bool structure)
{
    for (size_t i = r.builds.size(); i-- > 0;)
    {
        const Build& b = r.builds[i];
        if (b.side != side || b.base != o || b.type != type || b.structure != structure)
            continue;
        Budget(r, side, o) += b.paid;
        LedgerIfPool(r, side, Budget(r, side, o), Cost::Production, b.paid);
        WarLog(Name(side) + " cancelled a " + (structure ? std::string(StructureDefs[type].name) : r.config.squads[type].name) +
               " at " + r.war.defs[o].name + " (" + std::to_string(static_cast<int>(b.paid)) + " back)");
        r.builds.erase(r.builds.begin() + static_cast<std::ptrdiff_t>(i));
        return true;
    }
    return false;
}

// Is build `i` the first of its base's queue (the one the clock works on)?
bool BuildActive(const Referee& r, size_t i)
{
    // A finished structure waiting for its place does not hold up the next job (Command & Conquer's way).
    for (size_t j = 0; j < i; j++)
        if (r.builds[j].side == r.builds[i].side && r.builds[j].base == r.builds[i].base && !r.builds[j].placing)
            return false;
    return true;
}

int SpawnSquad(Referee& r, int side, int base, bool free, int type = 0, const Vector3* dropAt = nullptr);
bool TruckWaiting(const Referee& r, int side); // ConquestRefereeSupply.inc
constexpr float TruckFirst = 300.0f;           // an AI HQ keeps this much while its truck waits for a load

// Once a tick: every base's first order runs its clock.
void StepBuilds(Referee& r, float dt, float now)
{
    for (size_t i = 0; i < r.builds.size();)
    {
        Build& b = r.builds[i];
        const ObjectiveDef& d = r.war.defs[b.base];
        if (r.war.states[b.base].owner != b.side)
        {
            const std::string what = b.structure ? std::string(StructureDefs[b.type].name) : r.config.squads[b.type].name;
            Radio(r, b.side, "The " + what + " at " + d.name + " is lost with the base.");
            r.builds.erase(r.builds.begin() + static_cast<std::ptrdiff_t>(i));
            continue;
        }
        // A built structure the AI puts up itself (its own, or the commander's once the AI has the side; a
        // soldier's always waits for him). Charged for, it is not dropped when no place will do: it waits,
        // looks again every 10 s while the base is quiet, and after a minute of failures its supplies go back
        // to the base. (Before 2026-10-27 the order was removed whether or not the structure went up.)
        if (b.placing && b.structure && (!b.human || (!Human(r, b.side) && !b.soldier)))
        {
            if (now >= b.retryAt && BaseBusyFighting(r, b.side, b.base).empty())
            {
                if (PlaceStructureAuto(r, b.side, b.base, b.type))
                {
                    WarLog(Name(b.side) + " " + StructureDefs[b.type].name + " stands at " + d.name);
                    r.builds.erase(r.builds.begin() + static_cast<std::ptrdiff_t>(i));
                    continue;
                }
                if (++b.tries >= 6)
                {
                    Budget(r, b.side, b.base) += b.paid;
                    LedgerIfPool(r, b.side, Budget(r, b.side, b.base), Cost::Refund, b.paid);
                    WarLog(Name(b.side) + " " + StructureDefs[b.type].name + " at " + d.name + ": no place for it, " +
                           std::to_string(static_cast<int>(b.paid)) + " supplies back");
                    Radio(r, b.side, std::string("HQ: no room for the ") + StructureDefs[b.type].name + " at " + d.name +
                                         "; its supplies are back.");
                    r.builds.erase(r.builds.begin() + static_cast<std::ptrdiff_t>(i));
                    continue;
                }
                b.retryAt = now + 10.0f;
                b.why = "no place for it yet: looking again";
            }
            i++;
            continue;
        }
        if (!BuildActive(r, i) || b.placing)
        {
            i++;
            continue;
        }
        // A base in a fight builds nothing: the clock stops and nothing is spent; it goes on when the base is
        // quiet. A squad whose structure was destroyed waits for a new one.
        if (std::string fighting = BaseBusyFighting(r, b.side, b.base); !fighting.empty())
        {
            b.paused = true;
            b.why = "paused: " + fighting;
            i++;
            continue;
        }
        if (!b.structure)
            if (const std::string missing = MissingFor(r, b.base, b.type); !missing.empty())
            {
                b.paused = true;
                b.why = "needs " + missing + " (destroyed)";
                i++;
                continue;
            }
        const float cost = BuildCost(r, b);
        if (b.paid < cost)
        {
            // The clock: the price a little at a time; short of supplies (or men, for a squad), it waits.
            const float want = std::min(cost * dt / BuildSeconds(r, b), cost - b.paid);
            const int men = b.structure ? 0 : static_cast<int>(r.config.squads[b.type].classes[b.side].size());
            float& budget = Budget(r, b.side, b.base);
            if (!b.structure && r.live[b.side] + men > r.config.cap)
            {
                b.paused = true;
                b.why = "the side has all the men it may field";
            }
            else if (!b.human && d.kind == ObjectiveKind::HQ && budget - want < TruckFirst && TruckWaiting(r, b.side))
            {
                b.paused = true;
                b.why = "supplies go to the trucks first";
            }
            else if (budget < want)
            {
                b.paused = true;
                b.why = d.kind == ObjectiveKind::HQ ? "waiting for supplies" : "waiting for supplies at " + d.name;
            }
            else
            {
                budget -= want;
                LedgerIfPool(r, b.side, budget, Cost::Production, -want);
                b.paid += want;
                b.paused = false;
                b.why.clear();
            }
            i++;
            continue;
        }
        if (b.structure)
        {
            // Built: the AI puts it up itself; the commander's waits for his click (PlaceStructure), a soldier's
            // for the soldier, whoever commands.
            b.placing = true;
            b.paused = false;
            b.why.clear();
            if (b.human && (Human(r, b.side) || b.soldier))
                Radio(r, b.side, std::string(StructureDefs[b.type].name) + " ready at " + d.name + ": choose where it stands.");
            continue; // the AI's is put up above, on this tick
        }
        std::string why;
        if (!SpawnEligible(r.war, b.side, b.base, now, r.tuning, &why))
        {
            b.paused = true;
            b.why = "ready, waiting: " + why;
            i++;
            continue;
        }
        const Build done = b;
        r.builds.erase(r.builds.begin() + static_cast<std::ptrdiff_t>(i));
        const int id = SpawnSquad(r, done.side, done.base, true, done.type);
        if (!id)
            continue;
        r.bought[done.side]++;
        if (done.human)
            for (GroupRecord& rec : r.groups)
                if (rec.id == id)
                {
                    // A squad the commander built waits where it deployed for his orders, like a factory's
                    // output -- for two minutes; then, still without an order, the AI puts it to work.
                    rec.task = TaskKind::None;
                    rec.objective = -1;
                    rec.lockedUntil = now + BoughtWaitSeconds;
                }
        WarLog(Name(done.side) + " " + r.config.squads[done.type].name + " ready at " + d.name + ": " + Callsign(id));
        if (done.human)
            Radio(r, done.side, Callsign(id) + ", " + r.config.squads[done.type].name + ", ready at " + d.name + ".");
    }
}

// The commander's click for a built structure. "" when it stands, else why not.
std::string PlaceBuilt(Referee& r, int side, int o, int kind, float x, float y)
{
    for (size_t i = 0; i < r.builds.size(); i++)
    {
        Build& b = r.builds[i];
        if (b.side != side || b.base != o || !b.structure || b.type != kind || !b.placing)
            continue;
        if (const std::string why = PlacementRefusal(r, o, x, y); !why.empty())
            return why;
        if (!PutStructure(r, o, kind, x, y))
            return "it could not be put up";
        WarLog(Name(side) + " " + StructureDefs[kind].name + " stands at " + r.war.defs[o].name + " (commander)");
        r.builds.erase(r.builds.begin() + static_cast<std::ptrdiff_t>(i));
        return std::string();
    }
    return "nothing is ready to stand here";
}

// The war begins: every HQ has its barracks, motor pool and helipad.
void BuildHqStructures(Referee& r)
{
    for (size_t o = 0; o < r.war.defs.size(); o++)
        if (r.war.defs[o].kind == ObjectiveKind::HQ && r.war.states[o].owner != NoSide)
            for (int k = 0; k < StructureCount; k++)
                if (!StructureDefs[k].defence && !HasStructure(r, static_cast<int>(o), k) &&
                    !PlaceStructureAuto(r, r.war.states[o].owner, static_cast<int>(o), k))
                {
                    // No spot passes the rules (a cramped HQ): the vehicle park, as before, rather than none.
                    const Vector3 at = ParkingSlot(r, r.war.states[o].owner, static_cast<int>(o), true);
                    PutStructure(r, static_cast<int>(o), k, at.X(), at.Z());
                }
}

// Is anything of `side` in production at base `o`?
bool BaseBusy(const Referee& r, int side, int o)
{
    return std::any_of(r.builds.begin(), r.builds.end(), [&](const Build& b) { return b.side == side && b.base == o; });
}

// An AI commander's structures (owner, 2026-10-28: "make sure the AI knows how to build buildings, so that it
// builds what it needs to spawn new tanks, soldiers or helicopters"). The HQ gets back what it lost -- barracks
// first, then motor pool, helipad, aid station -- queued with half the price in hand (the clock waits for the
// rest): without them it can buy no soldiers, tanks or helicopters at all. An airfield it holds gets a helipad
// and a motor pool, so aircraft and tanks deploy there too. A front base gets a barracks, then an aid station,
// then (rich) a motor pool for motorised and mechanised squads; and a front base the enemy is seen near digs
// in: an MG nest, then sandbags (two of each), each paid from the base's own supplies with a reserve kept. HQ
// says on the radio why it builds what it builds.
constexpr float AiDefenceReserve = 50.0f;  // supplies a base keeps for its squads after paying for a defence
constexpr int AiDefencesEach = 2;          // MG nests, and sandbag positions, an AI digs in at one base

int Standing(const Referee& r, int o, int kind)
{
    int n = 0;
    for (const Structure& st : r.structures)
        if (const EntityAI* obj = st.object; st.base == o && st.kind == kind && obj && !obj->IsDammageDestroyed())
            n++;
    for (const Build& b : r.builds)
        if (b.base == o && b.structure && b.type == kind)
            n++;
    return n;
}

void AiBuildStructures(Referee& r, int side)
{
    const std::vector<Contact> enemies = KnownEnemies(side);
    const auto queue = [&](int base, int kind, const std::string& why)
    {
        if (!QueueBuild(r, side, base, kind, true, false).empty())
            return false;
        Radio(r, side, "HQ: building " + std::string(kind == AidStation || kind == MgNest ? "an " : "a ") + StructureDefs[kind].name +
                           " at " + r.war.defs[base].name + ", " + why + ".");
        return true;
    };
    for (size_t o = 0; o < r.war.defs.size(); o++)
    {
        const int base = static_cast<int>(o);
        const ObjectiveDef& d = r.war.defs[o];
        if (r.war.states[o].owner != side)
            continue;
        const float budget = BudgetAt(r, side, base);
        if (d.kind == ObjectiveKind::HQ)
        {
            static const int order[] = {Barracks, MotorPool, Helipad, AidStation};
            static const char* why[] = {"we cannot raise soldiers without it", "we cannot field tanks or trucks without it",
                                        "we cannot fly helicopters without it", "the old one was destroyed"};
            for (int i = 0; i < 4; i++)
            {
                const int k = order[i];
                if (!HasStructure(r, base, k) && Standing(r, base, k) == 0 && budget >= 0.5f * StructureDefs[k].cost)
                {
                    queue(base, k, why[i]);
                    break;
                }
            }
            continue;
        }
        if (d.kind == ObjectiveKind::Airfield && !BaseBusy(r, side, base))
        {
            // Aircraft and tanks deploy at an airfield too: once it has the hangars for them.
            if (!HasStructure(r, base, Helipad) && Standing(r, base, Helipad) == 0 && budget >= 0.5f * StructureDefs[Helipad].cost)
            {
                queue(base, Helipad, "so helicopters can deploy from the airfield");
                continue;
            }
            if (!HasStructure(r, base, MotorPool) && Standing(r, base, MotorPool) == 0 && budget >= 0.5f * StructureDefs[MotorPool].cost)
            {
                queue(base, MotorPool, "so tanks can deploy from the airfield");
                continue;
            }
        }
        bool front = false, facesEnemy = false;
        for (int n : d.neighbours)
        {
            const int owner = r.war.states[n].owner;
            front |= owner != side;
            facesEnemy |= owner != side && owner != NoSide && !Allied(r.war, owner, side);
        }
        if (!front)
            continue;
        // A barracks first, so the front can raise soldiers where they are needed (owner, 2026-10-31: "barracks are more
        // important" than a gunner's nest); the defences come after it.
        if (!HasStructure(r, base, Barracks))
        {
            if (budget >= StructureDefs[Barracks].cost && !BaseBusy(r, side, base))
                queue(base, Barracks, "so the front can raise soldiers");
            continue;
        }
        // Then a village facing the enemy's own town digs in, enemy seen or not (owner, 2026-10-31: "smartly: a village
        // near the front might need a gunner's nest more than the main base far from the front").
        if (facesEnemy && Standing(r, base, MgNest) == 0 && budget >= 0.5f * StructureDefs[MgNest].cost)
        {
            queue(base, MgNest, "it faces the enemy");
            continue;
        }
        // Seen near the base in the last two minutes: the enemy is coming, more nests and sandbags (after the barracks:
        // the owner's order of 2026-10-31 over the 2026-10-27 soak's guns-first).
        int seen = 0;
        for (const Contact& c : enemies)
            if (c.age <= 120.0f && std::hypot(c.x - d.x, c.y - d.y) <= d.radius + 500.0f)
                seen++;
        if (seen > 0)
        {
            // Queued with half its price in hand: the clock waits for the rest, which the next truck brings.
            if (Standing(r, base, MgNest) < AiDefencesEach && budget >= 0.5f * StructureDefs[MgNest].cost)
            {
                queue(base, MgNest, "enemy seen nearby");
                continue;
            }
            if (Standing(r, base, Sandbags) < AiDefencesEach && budget >= StructureDefs[Sandbags].cost)
            {
                queue(base, Sandbags, "enemy seen nearby");
                continue;
            }
        }
        if (Standing(r, base, AidStation) == 0 && budget >= StructureDefs[AidStation].cost + 2.0f * AiDefenceReserve)
        {
            queue(base, AidStation, "for the wounded at the front");
            continue;
        }
        if (Standing(r, base, MotorPool) == 0 && Standing(r, base, AidStation) > 0 && !BaseBusy(r, side, base) &&
            budget >= StructureDefs[MotorPool].cost + 2.0f * AiDefenceReserve)
            queue(base, MotorPool, "so the front can raise motorised and mechanised squads");
    }
}

// For the LLM commander's report: what one of `side`'s bases holds, has standing and builds.
std::string BaseReport(const Referee& r, int side, int o)
{
    if (r.war.states[o].owner != side)
        return std::string();
    std::string out = ". Supplies here " + std::to_string(static_cast<int>(BudgetAt(r, side, o)));
    std::string stands;
    for (const Structure& st : r.structures)
        if (const EntityAI* obj = st.object; st.base == o && obj && !obj->IsDammageDestroyed())
            stands += (stands.empty() ? "" : ", ") + std::string(StructureDefs[st.kind].name);
    out += ". Standing: " + (stands.empty() ? std::string("nothing") : stands);
    std::string building;
    for (const Build& b : r.builds)
        if (b.side == side && b.base == o)
            building += (building.empty() ? "" : ", ") + (b.structure ? std::string(StructureDefs[b.type].name) : r.config.squads[b.type].name) +
                        (b.placing ? " (ready)" : b.paused ? " (" + b.why + ")" : "");
    if (!building.empty())
        out += ". Building: " + building;
    return out;
}

// The production queues and the structures in a saved game.
LSError SerializeBuilds(ParamArchive& ar, std::vector<Build>& builds, std::vector<Structure>& structures)
{
    int count = static_cast<int>(builds.size());
    PARAM_CHECK(ar.Serialize("builds", count, 1, 0))
    builds.resize(static_cast<size_t>(std::max(count, 0)));
    for (size_t i = 0; i < builds.size(); i++)
    {
        ParamArchive sub;
        if (!ar.OpenSubclass(RStringB(("build" + std::to_string(i)).c_str()), sub))
            continue;
        Build& b = builds[i];
        RString why(b.why.c_str());
        PARAM_CHECK(sub.Serialize("side", b.side, 1, NoSide))
        PARAM_CHECK(sub.Serialize("base", b.base, 1, -1))
        PARAM_CHECK(sub.Serialize("type", b.type, 1, -1))
        PARAM_CHECK(sub.Serialize("structure", b.structure, 1, false))
        PARAM_CHECK(sub.Serialize("human", b.human, 1, false))
        PARAM_CHECK(sub.Serialize("paid", b.paid, 1, 0.0f))
        PARAM_CHECK(sub.Serialize("paused", b.paused, 1, false))
        PARAM_CHECK(sub.Serialize("placing", b.placing, 1, false))
        PARAM_CHECK(sub.Serialize("why", why, 1, RString()))
        b.why = static_cast<const char*>(why);
        ar.CloseSubclass(sub);
    }
    count = static_cast<int>(structures.size());
    PARAM_CHECK(ar.Serialize("structures", count, 1, 0))
    structures.resize(static_cast<size_t>(std::max(count, 0)));
    for (size_t i = 0; i < structures.size(); i++)
    {
        ParamArchive sub;
        if (!ar.OpenSubclass(RStringB(("structure" + std::to_string(i)).c_str()), sub))
            continue;
        Structure& st = structures[i];
        PARAM_CHECK(sub.Serialize("base", st.base, 1, -1))
        PARAM_CHECK(sub.Serialize("kind", st.kind, 1, -1))
        PARAM_CHECK(sub.SerializeRef("object", st.object, 1))
        ar.CloseSubclass(sub);
    }
    return LSOK;
}

// ---- defences: an MG nest is manned by a soldier of the base ----
//
// An MG nest (a static machine gun) is a position, not a soldier more: when one stands at a base, a soldier of
// a friendly squad there leaves his squad to man it, as a gun crew of one that the planner leaves alone. A nest
// no squad can spare a man for waits, and asks again every 30 s. Its gun destroyed or the base lost, the crew
// is released and fights on foot like any small squad.

bool Manned(const Referee& r, size_t post)
{
    for (const GroupRecord& rec : r.groups)
        if (rec.gunPost == static_cast<int>(post) && rec.group && rec.group->NUnits() > 0)
            return true;
    return false;
}

// A soldier of a friendly squad near the nest leaves it to man the gun: his new one-man group is the crew.
bool CrewGun(Referee& r, size_t post, int side, float now, std::vector<GroupRecord>& born)
{
    Structure& st = r.structures[post];
    Transport* gun = dyn_cast<Transport>(st.object.GetLink());
    if (!gun)
        return false;
    GroupRecord* donor = nullptr;
    float best = 400.0f;
    for (GroupRecord& rec : r.groups)
    {
        AIGroup* grp = rec.group;
        if (rec.side != side || !grp || !grp->Leader() || grp->IsAnyPlayerGroup() || rec.ferry || rec.gunPost >= 0 ||
            IsSupply(r, rec) || grp->NUnits() < 4)
            continue;
        const float d = std::hypot(grp->Leader()->Position().X() - gun->Position().X(), grp->Leader()->Position().Z() - gun->Position().Z());
        if (d < best)
        {
            best = d;
            donor = &rec;
        }
    }
    if (!donor)
        return false;
    AIGroup* grp = donor->group;
    AIUnit* man = nullptr;
    for (int id = MAX_UNITS_PER_GROUP; id >= 1 && !man; id--)
        if (AIUnit* unit = grp->UnitWithID(id); unit && unit != grp->Leader() && unit->GetLifeState() == AIUnit::LSAlive &&
                                               unit->IsFreeSoldier() && unit->GetPerson() && !IsHumanPlayer(unit->GetPerson()))
            man = unit;
    if (!man)
        return false;
    RunWith("[_o] join grpNull", GameValueExt(man->GetPerson()), GameValue(), RString());
    AIGroup* own = man->GetGroup();
    if (!own || own == grp || !own->MainSubgroup())
        return false;
    own->AddVehicle(gun);
    man->AssignAsGunner(gun);
    man->OrderGetIn(true);
    own->GetInVehicles();
    GroupRecord crew;
    crew.id = r.nextGroupId++;
    crew.side = side;
    crew.type = donor->type;
    crew.group = own;
    crew.gunPost = static_cast<int>(post);
    crew.task = TaskKind::Defend;
    crew.objective = st.base;
    crew.lockedUntil = 1.0e9f; // its post: the planner leaves it alone
    crew.orderedAt = now;
    crew.bestAt = now;
    born.push_back(crew);
    WarLog(Name(side) + " " + Callsign(donor->id) + " sends a man to the MG nest at " + r.war.defs[st.base].name);
    return true;
}

// Once a tick: unmanned nests ask for a crew.
void StepDefences(Referee& r, float now)
{
    std::vector<GroupRecord> born;
    for (size_t i = 0; i < r.structures.size(); i++)
    {
        Structure& st = r.structures[i];
        const EntityAI* obj = st.object;
        if (st.kind != MgNest || !obj || obj->IsDammageDestroyed() || now < st.nextCrewTry || Manned(r, i))
            continue;
        const int owner = r.war.states[st.base].owner;
        if (owner == NoSide)
            continue;
        st.nextCrewTry = now + 30.0f;
        CrewGun(r, i, owner, now, born);
    }
    for (GroupRecord& rec : born)
        r.groups.push_back(std::move(rec));
}

// A gun crew: back into the gun when he got out; released when the gun or the base is gone.
void TrackGunCrew(Referee& r, GroupRecord& rec, float now)
{
    AIGroup* grp = rec.group;
    const Structure* st = rec.gunPost < static_cast<int>(r.structures.size()) ? &r.structures[rec.gunPost] : nullptr;
    Transport* gun = st ? dyn_cast<Transport>(st->object.GetLink()) : nullptr;
    if (!gun || gun->IsDammageDestroyed() || r.war.states[st->base].owner != rec.side)
    {
        if (gun)
            grp->UnassignVehicle(gun);
        rec.gunPost = -1;
        rec.task = TaskKind::None;
        rec.objective = -1;
        rec.lockedUntil = -1.0e9f;
        r.replan[rec.side] = true;
        return;
    }
    if (now - rec.orderedAt > 30.0f && grp->Leader() && grp->Leader()->IsFreeSoldier())
    {
        grp->Leader()->AssignAsGunner(gun);
        grp->Leader()->OrderGetIn(true);
        grp->GetInVehicles();
        rec.orderedAt = now;
    }
}

// ---- building by the soldiers at a base ----
//
// The commander lets soldiers build at a base of his (its card's switch); under the AI commander every base
// allows it. A soldier at its command post opens the build panel there: the same structures, prices, clocks
// and checks as the commander's, paid from the base's own supplies. Built, his structure goes up in front of
// him -- no camera: he sees nothing of the enemy his eyes would not.

// A soldier builds at the base's command tent, which stands on its post (PlacePosts): standing somewhere in the
// town is not enough (owner's design notes, 2026-10-27).
constexpr float CommandTentReach = 12.0f;

bool LocalBuildAllowed(const Referee& r, int side, int o)
{
    if (o < 0 || o >= static_cast<int>(r.war.defs.size()) || r.war.states[o].owner != side)
        return false;
    if (!Human(r, side))
        return true;
    return o < static_cast<int>(r.localBuild.size()) && r.localBuild[o];
}

void SetLocalBuild(Referee& r, int o, bool on)
{
    if (o < 0 || o >= static_cast<int>(r.war.defs.size()))
        return;
    r.localBuild.resize(r.war.defs.size(), 0);
    r.localBuild[o] = on ? 1 : 0;
}

// Why `who` may not build at base `o` ("" when he may): not his side's, not allowed, or not at its post.
std::string SoldierRefusal(const Referee& r, const Person* who, int side, int o)
{
    if (!who || who->IsDammageDestroyed() || o < 0 || o >= static_cast<int>(r.war.defs.size()))
        return "no soldier at a base";
    const ObjectiveDef& d = r.war.defs[o];
    if (std::hypot(who->Position().X() - d.x, who->Position().Z() - d.y) > CommandTentReach)
        return "go to " + d.name + "'s command tent to build there";
    if (!LocalBuildAllowed(r, side, o))
        return "your commander has not allowed building at " + d.name;
    return std::string();
}

std::string SoldierQueue(Referee& r, const Person* who, int side, int o, int kind)
{
    if (std::string why = SoldierRefusal(r, who, side, o); !why.empty())
        return why;
    return QueueBuild(r, side, o, kind, true, true, true);
}

// The soldier's built structure goes up 10 m in front of him.
std::string SoldierPlace(Referee& r, const Person* who, int side, int o, int kind)
{
    if (std::string why = SoldierRefusal(r, who, side, o); !why.empty())
        return why;
    const Vector3 dir = who->Direction();
    const float len = std::max(0.01f, std::hypot(dir.X(), dir.Z()));
    return PlaceBuilt(r, side, o, kind, who->Position().X() + dir.X() / len * 10.0f, who->Position().Z() + dir.Z() / len * 10.0f);
}

// The snapshot's production part: the player's side's queues, what stands, and where soldiers may build.
void FillBuildSnapshot(const Referee& r, Snapshot& s)
{
    s.queuedPurchases = 0;
    s.builds.clear();
    for (size_t i = 0; i < r.builds.size(); i++)
    {
        const Build& b = r.builds[i];
        if (b.side != r.playerSide)
            continue;
        s.queuedPurchases++;
        BuildInfo info;
        info.base = b.base;
        info.type = b.type;
        info.structure = b.structure;
        info.active = BuildActive(r, i);
        info.progress = BuildCost(r, b) > 0.0f ? std::min(1.0f, b.paid / BuildCost(r, b)) : 1.0f;
        info.paused = b.paused;
        info.placing = b.placing;
        info.soldier = b.soldier;
        info.why = b.why;
        s.builds.push_back(info);
    }
    s.structures.clear();
    for (const Structure& st : r.structures)
        if (const EntityAI* o = st.object; o && !o->IsDammageDestroyed())
            s.structures.push_back({st.base, st.kind, o->Position().X(), o->Position().Z()});
    s.localBuild.assign(r.war.defs.size(), 0);
    for (size_t o = 0; o < r.war.defs.size(); o++)
        s.localBuild[o] = LocalBuildAllowed(r, r.playerSide, static_cast<int>(o)) ? 1 : 0;
}

// ---- the aid station: soldiers near it heal ----
//
// Wounded soldiers of the base's owner within 30 m of its aid station heal, a little every second, each
// treatment paid from the base's supplies (no supplies, no treatment). The squads' own medics treat in the
// field as before; the aid station is where a worn-down squad gets back on its feet.
constexpr float AidReach = 30.0f;
constexpr float AidHealPerSecond = 0.03f; // of a soldier's damage (0..1)
constexpr float AidCostPerSecond = 1.0f;  // supplies, per soldier treated

void StepAid(Referee& r, float dt)
{
    for (const Structure& st : r.structures)
    {
        const EntityAI* aid = st.object;
        const int side = r.war.states[st.base].owner;
        if (st.kind != AidStation || !aid || aid->IsDammageDestroyed() || side == NoSide)
            continue;
        float& budget = Budget(r, side, st.base);
        for (const GroupRecord& rec : r.groups)
        {
            AIGroup* grp = rec.group;
            if (rec.side != side || !grp)
                continue;
            for (int id = 1; id <= MAX_UNITS_PER_GROUP; id++)
            {
                AIUnit* unit = grp->UnitWithID(id);
                Person* man = unit ? unit->GetPerson() : nullptr;
                if (!man || unit->GetLifeState() != AIUnit::LSAlive || !unit->IsFreeSoldier() ||
                    std::hypot(man->Position().X() - aid->Position().X(), man->Position().Z() - aid->Position().Z()) > AidReach)
                    continue;
                const float cost = AidCostPerSecond * dt;
                if (budget < cost)
                    return;
                const GameValue healed = RunWith("if (getDammage _o > 0.02) then {_o setDammage ((getDammage _o) - _p); true} else {false}",
                                                 GameValueExt(man), GameValue(AidHealPerSecond * dt), RString());
                if (healed.GetType() == GameBool && static_cast<bool>(healed))
                {
                    budget -= cost;
                    LedgerIfPool(r, side, budget, Cost::Aid, -cost);
                }
            }
        }
    }
}
