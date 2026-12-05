// SPDX-License-Identifier: GPL-3.0-or-later
// Warships (owner, 2026-10-27: "naval assets that can shoot barrages of artillery to villages close to the
// coastline and a bit further in; both sides need them; destroyable, maybe with air assets"; "can the warship be
// commanded?" -- yes). Included by ConquestReferee.cpp inside its anonymous namespace, after the air strike and
// the supply line (AirStrikeFor, HqOf).
//
// A side whose HQ is on the coast has one warship, put at the start in deep water off the HQ, broadside on to it: our
// own 168 m battleship (OP_Battleship, @OP_Battleship, generate_battleship.py) when its pack is installed, else the
// game's BigShip -- a hull the size of an armoured car, which the owner could not find from the command view. Its guns
// fire a heavy barrage -- twelve rounds, 45 m apart -- on a point within 3 km of the ship: the coastal villages
// and some way inland. They have their own reload and price. The commander can sail the ship to another stretch
// of open water. Firing gives the ship away: the enemy's plane comes for it. Sunk, it is gone; a new one can be
// ordered after ten minutes, for a lot of supplies. The AI commander does all of that by itself.
//
// The battleship's turrets are seen to do it (owner, 2026-10-28: "make sure the canons can rotate and fire"): they
// train on the point and elevate for the range (Ship::BatteryAim, ShipBattery.cpp), then fire turret by turret, three
// guns at a time, and each round comes down where it was aimed once its time of flight is up. BigShip has no such
// turrets: its rounds simply arrive twelve seconds after the order, as before.
//
// Which warship (owner, 2026-10-28: "make sure that choice is selectable in command view what ship he wants to construct
// at the beginning ... every faction can only have one, once it is destroyed and he has the resources he can build a new
// one"; "the first one he can build at the beginning ... if it is destroyed construction for a new one will take a long
// time"): the commander picks one of the warships installed (WarshipKinds) in the command view and pays for it. The
// first is on station at once; a new one, after a sinking, is built for NavalBuildTime first. An AI commander orders
// its side's (config <SIDE>warship) at the start and again after a sinking.

constexpr const char* NavalFallback = "BigShip";
// The warships a commander can choose from, those installed: his nation's own (the Iowa-class New Jersey for WEST, the
// Kirov-class cruiser for EAST: Sketchfab, CC-BY, @OP_Battleship) or our own generated battleship under his flag. They
// differ only in looks (owner, 2026-10-28: "make sure the soviet have a counterpart, the game needs to remain
// balanced"): one price, one build time, one armour (two bombs sink any of them), one barrage.
constexpr const char* NavalKindsWest[] = {"OP_NewJersey", "OP_Battleship"};
constexpr const char* NavalKindsEast[] = {"OP_Kirov", "OP_Battleship"};
constexpr const char* NavalKindsOther[] = {"OP_Battleship"};
constexpr float NavalRange = 3000.0f;   // metres from the ship
// Free: the side's own ship (owner, 2026-10-28: "resources I have should not cost anything to use"); the reload paces it.
constexpr float NavalCost = 0.0f;
constexpr float NavalCooldown = 240.0f; // seconds between barrages
constexpr int NavalShells = 12;
constexpr float NavalSpread = 45.0f;
constexpr float NavalRebuildCost = 1200.0f; // a warship's price, the first one's as well
constexpr float NavalBuildTime = 600.0f;     // seconds to build a new one after the first
constexpr float NavalSpeed = 6.0f;         // metres a second under way
constexpr float NavalTurn = 0.1f;          // radians a second at the helm (a turning circle of 60 m at full speed)
constexpr float NavalTrainWait = 30.0f;    // seconds the turrets may take to train before the guns fire regardless
constexpr float NavalSalvoGap = 1.6f;      // seconds between one turret's salvo and the next's

bool VehicleClassExists(const std::string& cls)
{
    const ParamEntry* vehicles = Pars.FindEntry("CfgVehicles");
    return !cls.empty() && vehicles && vehicles->FindEntry(cls.c_str());
}

// The side's warships installed, as base classes (BigShip when none of ours is).
std::vector<std::string> WarshipKinds(const Referee& r, int side)
{
    std::vector<std::string> out;
    const TargetSide engine = r.config.engineSide[side];
    const auto add = [&](const auto& list)
    {
        for (const char* k : list)
            if (VehicleClassExists(k))
                out.push_back(k);
    };
    if (engine == TWest)
        add(NavalKindsWest);
    else if (engine == TEast)
        add(NavalKindsEast);
    else
        add(NavalKindsOther);
    if (out.empty())
        out.push_back(NavalFallback);
    return out;
}

// What the player calls it: the class's displayName.
std::string WarshipName(const std::string& cls)
{
    const ParamEntry* vehicles = Pars.FindEntry("CfgVehicles");
    const ParamEntry* c = vehicles ? vehicles->FindEntry(cls.c_str()) : nullptr;
    const ParamEntry* name = c && c->IsClass() ? c->FindEntry("displayName") : nullptr;
    return name ? std::string(static_cast<const char*>(RStringB(*name))) : cls;
}

// The side's own version of a warship: it flies the side's flag when nobody is aboard (<class>_US for WEST, _SU for
// EAST: their class side), else the base class.
std::string NavalClass(const Referee& r, int side, const std::string& base)
{
    const TargetSide engine = r.config.engineSide[side];
    const std::string own = base + (engine == TWest ? "_US" : engine == TEast ? "_SU" : "");
    return VehicleClassExists(own) ? own : base;
}

// The side's default (an AI commander's choice): config <SIDE>warship when it is installed, else the first one.
int DefaultWarship(const Referee& r, int side)
{
    const std::vector<std::string> kinds = WarshipKinds(r, side);
    for (size_t i = 0; i < kinds.size(); i++)
        if (kinds[i] == r.config.warship[side])
            return static_cast<int>(i);
    return 0;
}

// The warship a side starts with: one of the Sketchfab ships (OP_NewJersey, OP_Kirov) when installed, else the
// configured one.
int StartingWarship(const Referee& r, int side)
{
    const std::vector<std::string> kinds = WarshipKinds(r, side);
    for (size_t i = 0; i < kinds.size(); i++)
        if (kinds[i].rfind("OP_Battleship", 0) != 0)
            return static_cast<int>(i);
    return DefaultWarship(r, side);
}

// Half the hull's length and beam (the class's opHalfLength / opHalfBeam), a little water to spare round it, and the
// depth she needs: her draft (opDraft) and 3 m under the keel. 6 m was everyone's: the New Jersey, drawing 9 m, sat on
// the bottom off Morton and showed her red boot topping above the sea.
void NavalHullOf(const std::string& cls, float& halfLength, float& halfBeam, float& depth)
{
    const ParamEntry* vehicles = Pars.FindEntry("CfgVehicles");
    const ParamEntry* c = vehicles ? vehicles->FindEntry(cls.c_str()) : nullptr;
    const ParamEntry* l = c && c->IsClass() ? c->FindEntry("opHalfLength") : nullptr;
    const ParamEntry* b = c && c->IsClass() ? c->FindEntry("opHalfBeam") : nullptr;
    halfLength = (l ? static_cast<float>(*l) : 12.0f) + 6.0f;
    halfBeam = (b ? static_cast<float>(*b) : 4.0f) + 4.0f;
    const ParamEntry* d = c && c->IsClass() ? c->FindEntry("opDraft") : nullptr;
    depth = std::max(6.0f, (d ? static_cast<float>(*d) : 4.3f) + 3.0f);
}

// The ship's turrets, when it has a battery (the battleship).
Ship* Battery(EntityAI* ship)
{
    Ship* s = ship ? const_cast<Ship*>(ship->AsShip()) : nullptr;
    return s && s->Type()->BatteryTurrets() > 0 ? s : nullptr;
}

// Deep enough for her (NavyState::depth), or for her station NavalStationDepth while one is in reach (the storm test's
// waves grew tall and steep over the shoals off Morton and swamped her)
float NavalDepth = 0.0f; // (a station search's own minimum, on top of hers)
constexpr float NavalStationDepth = 20.0f;

bool DeepWater(const NavyState& n, float x, float y)
{
    // beyond the map's edge is the open sea (owner, 2026-10-28: "no way there over open water, which makes no
    // sense": a shallow bank running to the edge cut the island's whole east and north off)
    const float size = static_cast<float>(LandRange) * LandGrid;
    if (x < 0.0f || y < 0.0f || x > size || y > size)
        return true;
    return GLandscape && GLandscape->SurfaceY(x, y) < -std::max(n.depth, NavalDepth);
}

// The whole hull, lying along the heading (radians from north) at (x, y), is over deep water: a 168 m ship centred on
// the first deep water off the coast had its bow on the beach.
bool ShipFits(const NavyState& n, float x, float y, float heading)
{
    const float halfLength = n.halfLength, halfBeam = n.halfBeam;
    const float fx = std::sin(heading), fy = std::cos(heading);
    for (float along = -halfLength; along <= halfLength + 0.5f; along += halfLength / 4.0f)
        for (const float across : {-halfBeam, 0.0f, halfBeam})
            if (!DeepWater(n, x + fx * along + fy * across, y + fy * along - fx * across))
                return false;
    return true;
}

// Room to turn round: deep water all the way round the ship's length (her station). One that only just fitted her,
// broadside on, ran her ends into the shallows the moment she was ordered to sail.
bool ShipCanTurn(const NavyState& n, float x, float y)
{
    const float halfLength = n.halfLength;
    if (!DeepWater(n, x, y))
        return false;
    for (const float r : {halfLength * 0.5f, halfLength + 20.0f})
        for (int k = 0; k < 16; k++)
            if (!DeepWater(n, x + std::sin(k * 0.3926991f) * r, y + std::cos(k * 0.3926991f) * r))
                return false;
    return true;
}

// Deep water off the side's HQ where the ship can lie broadside on to it and turn round: the nearest, along 48
// bearings, 300 m to 5 km out. False for an inland HQ. heading: the ship's (radians from north).
bool NavalStationAt(const Referee& r, int side, float& sx, float& sy, float& heading);

bool NavalStation(const Referee& r, int side, float& sx, float& sy, float& heading)
{
    // out of the shoals' steep seas when there is such water in reach, else as close as she can lie
    for (const float depth : {NavalStationDepth, 0.0f})
    {
        NavalDepth = depth;
        const bool found = NavalStationAt(r, side, sx, sy, heading);
        NavalDepth = 0.0f;
        if (found)
            return true;
    }
    return false;
}

bool NavalStationAt(const Referee& r, int side, float& sx, float& sy, float& heading)
{
    const int hq = HqOf(r, side);
    if (hq < 0)
        return false;
    const ObjectiveDef& d = r.war.defs[hq];
    float best = 1.0e9f;
    for (int k = 0; k < 48; k++)
    {
        const float a = static_cast<float>(k) * 6.2831853f / 48.0f;
        for (float reach = 300.0f; reach <= 5000.0f && reach < best; reach += 100.0f)
        {
            const float x = d.x + std::cos(a) * reach, y = d.y + std::sin(a) * reach;
            const float broadside = std::atan2(d.x - x, d.y - y) + 1.5707963f;
            if (ShipCanTurn(r.navy[side], x, y))
            {
                best = reach;
                sx = x;
                sy = y;
                heading = broadside;
                break;
            }
        }
    }
    return best < 1.0e9f;
}

bool PlaceNavy(Referee& r, int side)
{
    NavyState& n = r.navy[side];
    const std::vector<std::string> kinds = WarshipKinds(r, side);
    if (n.kind < 0 || n.kind >= static_cast<int>(kinds.size()))
        n.kind = DefaultWarship(r, side);
    const std::string cls = NavalClass(r, side, kinds[n.kind]);
    NavalHullOf(cls, n.halfLength, n.halfBeam, n.depth);
    float x = 0.0f, y = 0.0f, heading = 0.0f;
    if (!NavalStation(r, side, x, y, heading))
    {
        n.none = true;
        return false;
    }
    EntityAI* ship = CreateVehicleAt(RString(cls.c_str()), x, y);
    if (!ship)
    {
        n.none = true;
        return false;
    }
    const ObjectiveDef& d = r.war.defs[HqOf(r, side)];
    RunWith("_o setDir _p", GameValueExt(ship), GameValue(heading * 57.29578f), RString());
    n.ship = ship;
    n.none = false;
    n.built = true;
    n.readyAt = -1.0f;
    n.moving = false;
    n.lostAt = -1.0e9f;
    n.firedAt = -1.0e9f;
    n.salvoLeft = 0;
    // its helicopter, once the hull has settled to its draft (it is made with its keel on the water)
    n.heliAt = Battery(ship) && ship->GetShape() && ship->GetShape()->MemoryPointExists("op_helipad") ? Now() + 12.0f : -1.0f;
    WarLog(Name(side) + " warship on station off " + d.name + " (" + cls + ")");
    return true;
}

float NavalClock(const Referee& r, int side, bool rebuild, float now)
{
    const NavyState& n = r.navy[side];
    return std::max(0.0f, rebuild ? (n.readyAt > 0.0f ? n.readyAt - now : 0.0f) : n.lastShot + NavalCooldown - now);
}

// Friendly squads within 300 m of a barrage's target hear it is coming: one call naming them all (one per squad
// filled the radio with six lines when the guns fired near the HQ).
void DangerClose(Referee& r, int side, float x, float y, const char* what)
{
    std::string who;
    int n = 0;
    for (const GroupRecord& rec : r.groups)
        if (rec.side == side && rec.group && rec.group->Leader() &&
            std::hypot(rec.group->Leader()->Position().X() - x, rec.group->Leader()->Position().Z() - y) < 300.0f)
            who += (n++ ? ", " : "") + Callsign(rec.id);
    if (n > 0)
        Radio(r, side, who + ", danger close: " + what + " on your position, take cover.");
}

// One round of the barrage on (x, y), coming down at `at` somewhere in the spread.
PendingShell NavalRound(NavyState& n, float at, float x, float y)
{
    const auto random = [&]()
    {
        n.seed = n.seed * 1664525u + 1013904223u;
        return static_cast<float>(n.seed >> 8) / static_cast<float>(1u << 24);
    };
    const float a = random() * 6.2831853f, d = std::sqrt(random()) * NavalSpread;
    return {at + random() * 0.5f, x + std::cos(a) * d, y + std::sin(a) * d};
}

// The battleship's barrage, turret by turret once the guns are on the target (or have had their time to train):
// each round comes down when its time of flight is up. Falls back to the plain timed barrage if no turret can bear.
void StepSalvo(Referee& r, int side, Ship* battery, float now)
{
    NavyState& n = r.navy[side];
    if (n.salvoLeft <= 0 || now < n.nextSalvo)
        return;
    if (!battery->BatteryTrained() && now - n.aimSince < NavalTrainWait)
        return;
    Vector3 muzzles[ShipType::MaxBatteryGuns];
    float flight = 0.0f;
    const int fired = battery->BatterySalvo(muzzles, flight);
    if (fired == 0)
    {
        if (now - n.aimSince < NavalTrainWait)
            return;
        for (int i = 0; i < n.salvoLeft; i++) // nothing can bear: the rounds come as they used to
            r.shells.push_back(NavalRound(n, now + 12.0f + static_cast<float>(i) * 0.8f, n.aimX, n.aimY));
        n.salvoLeft = 0;
        battery->BatteryStand();
        return;
    }
    if (n.salvoLeft == NavalShells)
        Radio(r, side, "Shot, over. Splash in " + std::to_string(static_cast<int>(flight + 0.5f)) + " seconds.");
    // (a shell is dropped 90 m over the ground and lands about 0.6 s after: FireShells)
    const int rounds = std::min(fired, n.salvoLeft);
    for (int i = 0; i < rounds; i++)
        r.shells.push_back(NavalRound(n, now + std::max(flight - 0.6f, 0.5f), n.aimX, n.aimY));
    n.salvoLeft -= rounds;
    n.nextSalvo = now + NavalSalvoGap;
    n.lastShot = n.firedAt = now;
    if (n.salvoLeft == 0)
        battery->BatteryStand();
}

// The side's naval barrage on (x, y). False with the reason when it cannot fire.
bool NavalFor(Referee& r, int side, float x, float y, std::string* reason)
{
    const auto refuse = [&](const std::string& why)
    {
        if (reason)
            *reason = why;
        return false;
    };
    if (side < 0 || side >= r.war.sideCount)
        return refuse("no war");
    NavyState& n = r.navy[side];
    EntityAI* ship = n.ship;
    if (!ship || ship->IsDammageDestroyed())
        return refuse("there is no warship");
    const float now = Now();
    if (now < n.lastShot + NavalCooldown)
        return refuse("the naval guns are reloading");
    if (const float wait = SupportWait(r, now); wait > 0.0f)
        return refuse("support is ready " + std::to_string(static_cast<int>(wait)) + " s from now");
    if (r.war.pool[side] < NavalCost)
        return refuse("not enough supplies");
    if (std::hypot(ship->Position().X() - x, ship->Position().Z() - y) > NavalRange)
        return refuse("out of the naval guns' reach (3 km from the ship)");
    r.war.pool[side] -= NavalCost;
    Ledger(r, side, Cost::Support, -NavalCost);
    n.lastShot = n.firedAt = now;
    n.seed = static_cast<unsigned>(now * 1000.0f) ^ 0x7F4A7C15u;
    char where[64];
    std::snprintf(where, sizeof(where), "%.0f, %.0f", x, y);
    WarLog(Name(side) + " naval barrage on " + where);
    DangerClose(r, side, x, y, "naval gunfire");
    if (Ship* battery = Battery(ship))
    {
        // the turrets train on it; StepNavy fires them
        battery->BatteryAim(Ground(x, y));
        n.salvoLeft = NavalShells;
        n.aimX = x;
        n.aimY = y;
        n.aimSince = now;
        n.nextSalvo = now;
        Radio(r, side, "Naval guns training on the target, " + std::to_string(NavalShells) + " rounds.");
        return true;
    }
    for (int i = 0; i < NavalShells; i++)
        r.shells.push_back(NavalRound(n, now + 12.0f + static_cast<float>(i) * 0.8f, x, y));
    Radio(r, side, "Naval guns firing, " + std::to_string(NavalShells) + " rounds. Splash in twelve seconds.");
    return true;
}

// The commander's order: the ship sails to (x, y), open water within 8 km.
// A way over the water from (ax, ay) to (bx, by) (owner, 2026-10-28: "make sure it avoids land and does not get
// stuck"): straight when that is clear, else round the land by one or two turning points off the line, the shortest
// found. `fits` says whether the ship fits at a point on a heading; the legs are checked every `step` metres.
// The water round where a ship set out that counts as hers: her length and a half, at least 300 m.
float ShipGrace(const NavyState& n)
{
    return std::max(300.0f, n.halfLength * 3.0f);
}

bool ClearLeg(float ax, float ay, float bx, float by, float step, const std::function<bool(float, float, float)>& fits)
{
    const float len = std::hypot(bx - ax, by - ay), heading = std::atan2(bx - ax, by - ay);
    for (float t = 0.0f; t < len; t += step)
        if (!fits(ax + (bx - ax) * t / std::max(len, 1.0f), ay + (by - ay) * t / std::max(len, 1.0f), heading))
            return false;
    return fits(bx, by, heading);
}

// The long way round, on a grid of cells (A*), when no leg with one or two turns gets there: half round an island's
// coast. A step between cells counts when the hull fits at the next cell and half way to it, headed along the step;
// the cell path is then pulled straight wherever a leg clears.
bool GridWaterRoute(float ax, float ay, float bx, float by, float step, const std::function<bool(float, float, float)>& fits,
                    std::vector<Vector3>& out)
{
    // the map and 2 km of sea round it: a ship may go round outside the edge
    const float margin = 2000.0f;
    const float size = static_cast<float>(LandRange) * LandGrid + 2.0f * margin;
    const float cell = std::max(step * 1.5f, size / 320.0f); // (a boat's 60 m: through a harbour mouth)
    const int n = std::max(2, static_cast<int>(size / cell));
    const auto index = [&](float x, float y)
    {
        return std::clamp(static_cast<int>((y + margin) / cell), 0, n - 1) * n + std::clamp(static_cast<int>((x + margin) / cell), 0, n - 1);
    };
    const auto cx = [&](int i) { return (static_cast<float>(i % n) + 0.5f) * cell - margin; };
    const auto cy = [&](int i) { return (static_cast<float>(i / n) + 0.5f) * cell - margin; };
    const int start = index(ax, ay), goal = index(bx, by);
    static const int dx[8] = {1, -1, 0, 0, 1, 1, -1, -1}, dy[8] = {0, 0, 1, -1, 1, -1, 1, -1};
    static const int cls[8] = {1, 1, 0, 0, 2, 3, 3, 2}; // heading classes: north-south, east-west, the two diagonals
    static const float headings[4] = {0.0f, 1.5707963f, 0.7853982f, 2.3561945f};
    std::vector<float> cost(static_cast<size_t>(n) * n, 1.0e30f);
    std::vector<int> from(static_cast<size_t>(n) * n, -1);
    std::vector<signed char> ok(static_cast<size_t>(n) * n * 4, -1); // per cell and heading class: the hull fits there
    const auto fitsAt = [&](int c, int k)
    {
        signed char& o = ok[static_cast<size_t>(c) * 4 + k];
        if (o < 0)
            o = fits(cx(c), cy(c), headings[k]) ? 1 : 0;
        return o == 1;
    };
    using Node = std::pair<float, int>; // estimate, cell
    std::vector<Node> open;
    const auto later = [](const Node& a, const Node& b) { return a.first > b.first; };
    cost[start] = 0.0f;
    open.push_back({std::hypot(bx - cx(start), by - cy(start)), start}); // (the cell's centre, as the stale check measures)
    bool found = false;
    while (!open.empty())
    {
        std::pop_heap(open.begin(), open.end(), later);
        const Node top = open.back();
        open.pop_back();
        const int c = top.second;
        // there, or next to it: the last few tens of metres are sailed straight (a goal in a pocket of deep water
        // was reached to 64 m and refused, 2026-10-28 probe)
        if (c == goal || std::hypot(bx - cx(c), by - cy(c)) < cell * 1.5f)
        {
            if (c != goal)
                from[goal] = c;
            found = true;
            break;
        }
        if (top.first > cost[c] + std::hypot(bx - cx(c), by - cy(c)) + 0.5f)
            continue; // a stale entry
        for (int k = 0; k < 8; k++)
        {
            const int x = c % n + dx[k], y = c / n + dy[k];
            if (x < 0 || y < 0 || x >= n || y >= n)
                continue;
            const int m = y * n + x;
            const float g = cost[c] + cell * (k >= 4 ? 1.4142136f : 1.0f);
            if (g >= cost[m])
                continue;
            if (m != goal && !fitsAt(m, cls[k]))
                continue;
            if (!fits((cx(c) + cx(m)) * 0.5f, (cy(c) + cy(m)) * 0.5f, headings[cls[k]]))
                continue;
            cost[m] = g;
            from[m] = c;
            open.push_back({g + std::hypot(bx - cx(m), by - cy(m)), m});
            std::push_heap(open.begin(), open.end(), later);
        }
    }
    if (!found)
    {
        // where the search got closest to the goal: what blocks the way (the war log)
        int nearest = start;
        float nearestD = 1.0e9f;
        int reached = 0;
        for (int c = 0; c < n * n; c++)
            if (cost[c] < 1.0e29f)
            {
                reached++;
                if (const float d = std::hypot(bx - cx(c), by - cy(c)); d < nearestD)
                {
                    nearestD = d;
                    nearest = c;
                }
            }
        LOG_INFO(Mission, "Conquest: water route search: {} cells reached, closest {:.0f} m from the goal at {:.0f} {:.0f}", reached,
                 nearestD, cx(nearest), cy(nearest));
        return false;
    }
    std::vector<Vector3> cells;
    for (int c = from[goal]; c >= 0 && c != start; c = from[c])
        cells.push_back(Vector3(cx(c), 0.0f, cy(c)));
    std::reverse(cells.begin(), cells.end());
    cells.push_back(Vector3(bx, 0.0f, by));
    out.clear();
    float px = ax, py = ay;
    for (size_t i = 0; i < cells.size();)
    {
        size_t far = i;
        for (size_t j = cells.size(); j-- > i + 1;)
            if (ClearLeg(px, py, cells[j].X(), cells[j].Z(), step, fits))
            {
                far = j;
                break;
            }
        out.push_back(cells[far]);
        px = cells[far].X();
        py = cells[far].Z();
        i = far + 1;
    }
    return true;
}

bool WaterRoute(float ax, float ay, float bx, float by, float step, const std::function<bool(float, float, float)>& fitsAnywhere,
                std::vector<Vector3>& out, float grace = -1.0f)
{
    out.clear();
    // Where she floats now is never in her way: a boat that drifted into water a little shallower than it is sent
    // through, or a ship stopped by the shallows, had no way anywhere at all. A big ship's is her length and more
    // (`grace`): her station has room to turn, but at the grid's first points, 90 m off, a 228 m hull touched a shallow
    // somewhere on every heading and the search never left its first cell (2026-10-28 probe).
    if (grace < 0.0f)
        grace = step * 2.0f;
    const auto fits = [&](float x, float y, float h) { return std::hypot(x - ax, y - ay) < grace || fitsAnywhere(x, y, h); };
    if (ClearLeg(ax, ay, bx, by, step, fits))
    {
        out.push_back(Vector3(bx, 0.0f, by));
        return true;
    }
    const float len = std::max(1.0f, std::hypot(bx - ax, by - ay));
    const float px = -(by - ay) / len, py = (bx - ax) / len; // across the line
    static const float offsets[] = {250.0f, -250.0f, 500.0f, -500.0f, 800.0f, -800.0f, 1200.0f, -1200.0f, 1800.0f, -1800.0f, 2500.0f, -2500.0f};
    float best = 1.0e9f;
    for (const float frac : {0.5f, 0.3f, 0.7f})
        for (const float off : offsets)
        {
            const float cx = ax + (bx - ax) * frac + px * off, cy = ay + (by - ay) * frac + py * off;
            const float total = std::hypot(cx - ax, cy - ay) + std::hypot(bx - cx, by - cy);
            if (total < best && ClearLeg(ax, ay, cx, cy, step, fits) && ClearLeg(cx, cy, bx, by, step, fits))
            {
                best = total;
                out.assign({Vector3(cx, 0.0f, cy), Vector3(bx, 0.0f, by)});
            }
        }
    if (!out.empty())
        return true;
    // Two turning points, on the same side: round a headland.
    for (const float off : offsets)
    {
        const float c1x = ax + (bx - ax) * 0.25f + px * off, c1y = ay + (by - ay) * 0.25f + py * off;
        const float c2x = ax + (bx - ax) * 0.75f + px * off, c2y = ay + (by - ay) * 0.75f + py * off;
        if (ClearLeg(ax, ay, c1x, c1y, step, fits) && ClearLeg(c1x, c1y, c2x, c2y, step, fits) && ClearLeg(c2x, c2y, bx, by, step, fits))
        {
            out.assign({Vector3(c1x, 0.0f, c1y), Vector3(c2x, 0.0f, c2y), Vector3(bx, 0.0f, by)});
            return true;
        }
    }
    return GridWaterRoute(ax, ay, bx, by, step, fits, out);
}

// The nearest point to (x, y) within `reach` where she floats on any of four headings: an order given on the shallows
// or the shore goes to the deep water off it.
bool ShipWaterNear(const NavyState& n, float x, float y, float reach, float& ox, float& oy)
{
    for (float radius = 0.0f; radius <= reach; radius += 100.0f)
    {
        const int steps = radius <= 0.0f ? 1 : std::max(8, static_cast<int>(radius / 60.0f));
        for (int k = 0; k < steps; k++)
        {
            const float a = 6.2831853f * static_cast<float>(k) / static_cast<float>(steps);
            const float px = x + std::sin(a) * radius, py = y + std::cos(a) * radius;
            for (const float h : {0.0f, 0.785f, 1.571f, 2.356f})
                if (ShipFits(n, px, py, h))
                {
                    ox = px;
                    oy = py;
                    return true;
                }
        }
    }
    return false;
}

bool SailFor(Referee& r, int side, float x, float y, std::string* reason)
{
    NavyState& n = r.navy[side];
    EntityAI* ship = n.ship;
    if (!ship || ship->IsDammageDestroyed())
    {
        if (reason)
            *reason = "there is no warship";
        return false;
    }
    const Vector3 at = ship->Position();
    // (a point on the shallows or the shore: the deep water nearest it, within 1.5 km)
    if (float wx = x, wy = y; ShipFits(n, x, y, std::atan2(x - at.X(), y - at.Z())) || ShipWaterNear(n, x, y, 1500.0f, wx, wy))
    {
        x = wx;
        y = wy;
    }
    else
    {
        if (reason)
            *reason = "there is no water deep enough for her within 1.5 km of it";
        return false;
    }
    if (!WaterRoute(at.X(), at.Z(), x, y, 60.0f, [&n](float px, float py, float h) { return ShipFits(n, px, py, h); }, n.route,
                    ShipGrace(n)))
    {
        WarLog(Name(side) + " warship: no water route from " + std::to_string(static_cast<int>(at.X())) + " " +
               std::to_string(static_cast<int>(at.Z())) + " to " + std::to_string(static_cast<int>(x)) + " " +
               std::to_string(static_cast<int>(y)) + " (hull " + std::to_string(static_cast<int>(n.halfLength * 2.0f)) + " m, " +
               std::to_string(static_cast<int>(n.depth)) + " m deep)");
        if (reason)
            *reason = "no way there over open water";
        return false;
    }
    n.toX = x;
    n.toY = y;
    n.routeX = at.X();
    n.routeY = at.Z();
    n.moving = true;
    n.sailAt = Now();
    Radio(r, side, n.route.size() > 1 ? "Warship under way, round the land." : "Warship under way.");
    return true;
}

// The side's warship of this kind (WarshipKinds; -1: the one it had, else its default): the first is on station at once,
// a new one after a sinking is built for NavalBuildTime first. One at a time.
bool RebuildNavyFor(Referee& r, int side, std::string* reason, int kind = -1)
{
    NavyState& n = r.navy[side];
    const EntityAI* ship = n.ship;
    const float now = Now();
    const auto refuse = [&](const char* why)
    {
        if (reason)
            *reason = why;
        return false;
    };
    const std::vector<std::string> kinds = WarshipKinds(r, side);
    if (kind < 0 || kind >= static_cast<int>(kinds.size()))
        kind = n.kind >= 0 && n.kind < static_cast<int>(kinds.size()) ? n.kind : DefaultWarship(r, side);
    if (n.none)
        return refuse("this side has no coast for a warship");
    if (ship && !ship->IsDammageDestroyed())
        return refuse("the warship is still afloat");
    if (n.readyAt > 0.0f)
        return refuse("a new warship is already being built");
    if (r.war.pool[side] < NavalRebuildCost)
        return refuse("not enough supplies");
    const int before = n.kind;
    n.kind = kind;
    if (!n.built)
    {
        if (!PlaceNavy(r, side))
        {
            n.kind = before;
            return refuse("no deep water off the HQ");
        }
        r.war.pool[side] -= NavalRebuildCost;
        Radio(r, side, "All units, our " + WarshipName(kinds[kind]) + " is on station.");
        return true;
    }
    r.war.pool[side] -= NavalRebuildCost;
    Ledger(r, side, Cost::Support, -NavalRebuildCost);
    n.readyAt = now + NavalBuildTime;
    WarLog(Name(side) + " orders a new warship (" + kinds[kind] + ")");
    Radio(r, side, "A new " + WarshipName(kinds[kind]) + " is being built. She will be on station in " +
                       std::to_string(static_cast<int>(NavalBuildTime / 60.0f)) + " minutes.");
    return true;
}

void CrewDeckHelicopter(Referee& r, int side, EntityAI* heli); // ConquestRefereeShipHeli.inc

// `heli` set down on `ship`'s helipad, facing forward, and carried by the deck (Ship::CarryRiders) until it lifts off.
bool PutOnHelipad(EntityAI* ship, EntityAI* heli)
{
    Ship* hull = ship ? const_cast<Ship*>(ship->AsShip()) : nullptr;
    if (!hull || !heli || !ship->GetShape() || !ship->GetShape()->MemoryPointExists("op_helipad"))
        return false;
    const Vector3 pad = ship->PositionModelToWorld(ship->GetShape()->MemoryPoint("op_helipad"));
    Matrix4 on = heli->Transform();
    Matrix3 orient;
    orient.SetUpAndDirection(ship->DirectionUp(), ship->Direction());
    on.SetOrientation(orient);
    // on the deck as it lies now (the hull heaves and trims; the pad point alone put a skid 0.8 m into it, and the two
    // pushed each other about), a hand's breadth clear of it
    Object* deck = nullptr;
    float deckY = GLandscape->RoadSurfaceY(pad + VUp * 3.0f, nullptr, nullptr, nullptr, &deck);
    if (deck != ship)
        deckY = pad.Y();
    const float base = heli->GetShape() ? heli->GetShape()->Min().Y() : 0.0f;
    on.SetPosition(Vector3(pad.X(), deckY - base + 0.15f, pad.Z()));
    heli->MoveNetAware(on);
    heli->SetSpeed(ship->Speed());
    // a crew home from a flight, or waiting for its first: lashed with them in it until it is sent off (an AI pilot
    // starts the engine at once, and a helicopter idling on a moving deck slid off it into the sea)
    heli->EngineOff();
    hull->Park(heli, true); // lashed to the deck until a pilot takes it (one aboard: carried as a rider)
    return true;
}

// The side's helicopter on the battleship's helipad (owner, 2026-10-28: "carry a helicopter in the back"), with a
// crew of its own that the commander orders as a squad (ConquestRefereeShipHeli.inc).
void PlaceDeckHelicopter(Referee& r, int side)
{
    NavyState& n = r.navy[side];
    n.heliAt = -1.0f;
    EntityAI* ship = n.ship;
    if (!ship || ship->IsDammageDestroyed() || !VehicleClassExists(r.config.warshipHeli[side]))
        return;
    const Vector3 pad = ship->PositionModelToWorld(ship->GetShape()->MemoryPoint("op_helipad"));
    EntityAI* heli = CreateVehicleAt(RString(r.config.warshipHeli[side].c_str()), pad.X(), pad.Z());
    if (!heli)
        return;
    if (!PutOnHelipad(ship, heli))
    {
        DeleteVehicle(heli);
        return;
    }
    n.heli = heli;
    const float deckY = heli->Position().Y();
    char where[96];
    std::snprintf(where, sizeof(where), "%.1f m over the waterline", deckY - GLandscape->GetSeaLevel());
    WarLog(Name(side) + " " + r.config.warshipHeli[side] + " on the warship's helipad, " + where);
    CrewDeckHelicopter(r, side, heli);
}

// Once a tick: the ships put out at the start, sail, sink.
void StepNavy(Referee& r, float dt, float now)
{
    if (!r.options.navy)
        return;
    if (!r.navyPlaced)
    {
        if (now - r.warStart < 3.0f)
            return;
        r.navyPlaced = true;
        // a side with no coast has no navy; every other starts with its warship on station, free (owner, 2026-10-28:
        // "just give everyone a battle ship at startup ... one of the new ones"): the New Jersey or the Kirov when
        // the pack has them (StartingWarship); a new one after a sinking is ordered and built
        for (int s = 0; s < r.war.sideCount; s++)
        {
            float x = 0.0f, y = 0.0f, h = 0.0f;
            NavyState& n = r.navy[s];
            NavalHullOf(NavalClass(r, s, WarshipKinds(r, s)[StartingWarship(r, s)]), n.halfLength, n.halfBeam, n.depth);
            n.none = !NavalStation(r, s, x, y, h);
            if (n.none)
                continue;
            n.kind = StartingWarship(r, s);
            if (PlaceNavy(r, s))
            {
                WarLog(Name(s) + " starts with its warship");
                Radio(r, s, "All units, our " + WarshipName(WarshipKinds(r, s)[n.kind]) + " is on station.");
            }
            else
                n.kind = -1;
        }
    }
    for (int s = 0; s < r.war.sideCount; s++)
    {
        NavyState& n = r.navy[s];
        if (n.readyAt > 0.0f && now >= n.readyAt && PlaceNavy(r, s))
            Radio(r, s, "All units, our new " + WarshipName(WarshipKinds(r, s)[n.kind]) + " is on station.");
        EntityAI* ship = n.ship;
        if (!ship)
            continue;
        if (ship->IsDammageDestroyed())
        {
            n.salvoLeft = 0;
            if (n.lostAt < 0.0f)
            {
                n.lostAt = now;
                n.moving = false;
                WarLog(Name(s) + " warship sunk");
                for (int o = 0; o < r.war.sideCount; o++)
                    Radio(r, o, o == s ? "All units, our warship is sunk." : "All units, the enemy warship is sunk.");
            }
            continue;
        }
        if (Ship* battery = Battery(ship))
            StepSalvo(r, s, battery, now);
        if (n.heliAt > 0.0f && now >= n.heliAt)
            PlaceDeckHelicopter(r, s);
        // a player at the helm sails her himself
        if (const Transport* t = dyn_cast<const Transport>(ship); t && t->Driver())
            n.moving = false;
    }
}

// Every frame: a ship under way steams along her route (SailFor) -- moved once a second, the 168 m hull jumped along
// (owner, 2026-10-28: "its movement is very choppy").
void SailNavies(Referee& r, float now)
{
    for (int s = 0; s < r.war.sideCount && r.options.navy; s++)
    {
        NavyState& n = r.navy[s];
        EntityAI* ship = n.ship;
        if (!ship || ship->IsDammageDestroyed() || !n.moving)
            continue;
        // a man at her helm steers her himself (TakeWarship): the AI never takes it
        if (const Transport* helm = dyn_cast<const Transport>(ship); helm && helm->Driver())
        {
            n.moving = false;
            n.route.clear();
            continue;
        }
        const float dt = std::clamp(now - n.sailAt, 0.0f, 0.25f);
        n.sailAt = now;
        if (dt <= 0.0f)
            continue;
        const Vector3 p = ship->Position();
        if (n.route.empty())
            n.route.push_back(Vector3(n.toX, 0.0f, n.toY));
        const bool last = n.route.size() == 1;
        const float dx = n.route.front().X() - p.X(), dy = n.route.front().Z() - p.Z(), dist = std::hypot(dx, dy);
        if (dist < (last ? 40.0f : 150.0f))
        {
            n.route.erase(n.route.begin());
            if (n.route.empty())
            {
                n.moving = false;
                Radio(r, s, "Warship on station.");
            }
            continue;
        }
        // She turns at the helm's rate and steams along her heading, slowly while the mark is well off the bow and
        // close (else she would circle it). Moved, not set down with setPos: setPos stands a ship's keel on the
        // water, and the 168 m hull, lifted out of the sea by its draft every tick, would ride high all the way.
        const float heading = std::atan2(ship->Direction().X(), ship->Direction().Z());
        const float turn = std::remainder(std::atan2(dx, dy) - heading, 6.2831853f);
        const float newHeading = heading + std::clamp(turn, -NavalTurn * dt, NavalTurn * dt);
        const float speed = std::abs(turn) > 1.5f && dist < 200.0f ? NavalSpeed * 0.3f : NavalSpeed;
        const float step = std::min(dist, speed * dt);
        const float nx = p.X() + std::sin(newHeading) * step, ny = p.Z() + std::cos(newHeading) * step;
        // (leaving her station, the water round it is hers: WaterRoute's grace)
        if (std::hypot(nx - n.routeX, ny - n.routeY) > ShipGrace(n) && !ShipFits(n, nx, ny, newHeading))
        {
            // Shallows ahead after all: a new way from here (once in a while: not a search every frame), else stop
            // where she floats.
            const bool again = now - n.rerouteAt < 3.0f;
            n.rerouteAt = now;
            n.routeX = p.X();
            n.routeY = p.Z();
            if (again || !WaterRoute(p.X(), p.Z(), n.toX, n.toY, 60.0f, [&n](float px, float py, float h) { return ShipFits(n, px, py, h); }, n.route,
                    ShipGrace(n)))
            {
                n.moving = false;
                n.route.clear();
                Radio(r, s, "Warship stopped: shallow water ahead.");
            }
            continue;
        }
        Matrix4 to = ship->Transform();
        Matrix3 orient;
        orient.SetUpAndDirection(ship->DirectionUp(), Vector3(std::sin(newHeading), 0.0f, std::cos(newHeading)));
        to.SetOrientation(orient);
        to.SetPosition(Vector3(nx, p.Y(), ny));
        if (Ship* hull = const_cast<Ship*>(ship->AsShip()))
            hull->MoveCarrying(to); // the men and the helicopter on deck go with her
        else
            ship->MoveNetAware(to);
    }
}

// The AI commander's warship: a new one when it can afford it, the plane on an enemy ship that gave itself away,
// the guns on a crowd of the enemy within their reach (one of its own bases' attackers first), never near its men.
void AiNaval(Referee& r, int side, float now)
{
    if (!r.options.navy || !r.navyPlaced)
        return;
    NavyState& n = r.navy[side];
    const EntityAI* own = n.ship;
    if ((!own || own->IsDammageDestroyed()) && !n.none && n.readyAt < 0.0f && r.war.pool[side] >= NavalRebuildCost + 300.0f &&
        RebuildNavyFor(r, side, nullptr))
        WarLog(Name(side) + " commander orders a new warship");
    std::string why;
    for (int s = 0; s < r.war.sideCount; s++)
        if (const EntityAI* enemy = r.navy[s].ship;
            s != side && enemy && !enemy->IsDammageDestroyed() && now - r.navy[s].firedAt < 300.0f &&
            AirStrikeFor(r, side, enemy->Position().X(), enemy->Position().Z(), &why))
        {
            WarLog(Name(side) + " commander sends the plane against the enemy warship");
            return;
        }
    own = n.ship;
    if (!own || own->IsDammageDestroyed() || now < n.lastShot + NavalCooldown)
        return;
    const std::vector<Contact> enemies = KnownEnemies(side);
    float best = 0.0f, bx = 0.0f, by = 0.0f;
    for (const Contact& c : enemies)
    {
        if (c.age > 60.0f || std::hypot(c.x - own->Position().X(), c.y - own->Position().Z()) > NavalRange)
            continue;
        float score = 0.0f;
        for (const Contact& e : enemies)
            score += e.age <= 60.0f && std::hypot(e.x - c.x, e.y - c.y) < 80.0f ? (e.vehicle ? 2.0f : 1.0f) : 0.0f;
        for (size_t o = 0; o < r.war.defs.size(); o++)
            if (r.war.states[o].owner == side && std::hypot(r.war.defs[o].x - c.x, r.war.defs[o].y - c.y) < r.war.defs[o].radius + 200.0f)
                score *= 1.5f;
        bool close = false;
        for (const GroupRecord& rec : r.groups)
            close |= rec.side == side && rec.group && rec.group->Leader() &&
                     std::hypot(rec.group->Leader()->Position().X() - c.x, rec.group->Leader()->Position().Z() - c.y) < 150.0f;
        if (!close && score > best)
        {
            best = score;
            bx = c.x;
            by = c.y;
        }
    }
    if (best >= 3.0f && NavalFor(r, side, bx, by, &why))
        WarLog(Name(side) + " commander calls the naval guns");
}

bool NavyAttackFor(Referee& r, int side, float x, float y, std::string* reason); // ConquestRefereeNavyOrders.inc

// The commander's (a client's) naval orders: "naval" [x, y], "attack" [x, y], "sail" [x, y], "navy" [kind].
bool NavalRequest(Referee& r, int side, const std::string& kind, const GameArrayType& args)
{
    std::string why;
    if (kind == "naval" && args.Size() >= 2)
    {
        if (!NavalFor(r, side, Num(args, 0), Num(args, 1), &why))
            Radio(r, side, "Commander, the warship cannot fire: " + why + ".");
        return true;
    }
    if (kind == "attack" && args.Size() >= 2)
    {
        if (!NavyAttackFor(r, side, Num(args, 0), Num(args, 1), &why))
            Radio(r, side, "Commander, the warship cannot attack there: " + why + ".");
        return true;
    }
    if (kind == "sail" && args.Size() >= 2)
    {
        if (!SailFor(r, side, Num(args, 0), Num(args, 1), &why))
            Radio(r, side, "Commander, the warship cannot go there: " + why + ".");
        return true;
    }
    if (kind == "navy")
    {
        if (!RebuildNavyFor(r, side, &why, args.Size() >= 1 ? static_cast<int>(Num(args, 0)) : -1))
            Radio(r, side, "Commander, no new warship: " + why + ".");
        return true;
    }
    return false;
}
