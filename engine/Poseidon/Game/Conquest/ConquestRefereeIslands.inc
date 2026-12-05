// SPDX-License-Identifier: GPL-3.0-or-later
// Conquest's island outposts, included by ConquestReferee.cpp inside its anonymous namespace (owner, 2026-10-28:
// "since we have naval assets now, make villages on the smaller islands that can be taken, no civilians there").
//
// Every offshore island big enough to stand on that no objective already sits on gets an outpost: a command post
// worth a little income and war score, taken like any town, but reached only over the water -- by an air assault
// squad, a paradrop, or a squad on foot that a helicopter taxi flies over. Nothing is built or deployed there,
// supply trucks do not go, and nobody lives there (no civilians, no rebels). Found from the terrain at the start of
// the war, the same on every machine, so a multiplayer client has the same objectives as the server.

constexpr float IslandCell = 50.0f;     // metres per cell of the land mask
constexpr int IslandMinCells = 16;      // 0.04 km^2: room for a post and a squad
constexpr int IslandMaxOutposts = 6;
constexpr float IslandClear = 400.0f;   // an island with an objective this near already has one
constexpr float IslandHqClear = 1500.0f; // nor one this near an HQ: an islet off a base is the base's own water, and
                                         // helicopters sent to it from the HQ came down among its troops (2026-10-28)
constexpr float IslandOutpostValue = 4.0f;

// The outposts, appended to the war's objectives (before the war starts: the states are sized from them).
void AddIslandOutposts(Referee& r)
{
    if (!GLandscape || r.war.defs.empty())
        return;
    const float size = static_cast<float>(LandRange) * LandGrid;
    const int n = std::max(1, static_cast<int>(size / IslandCell));
    std::vector<unsigned char> land(static_cast<size_t>(n) * static_cast<size_t>(n), 0);
    for (int y = 0; y < n; y++)
        for (int x = 0; x < n; x++)
            land[static_cast<size_t>(y) * n + x] =
                GLandscape->SurfaceY((static_cast<float>(x) + 0.5f) * IslandCell, (static_cast<float>(y) + 0.5f) * IslandCell) > 1.0f;
    const std::vector<IslandSpot> islands = FindIslands(land, n, IslandMinCells);
    const size_t towns = r.war.defs.size();
    int added = 0;
    std::string names;
    for (const IslandSpot& spot : islands)
    {
        if (added >= IslandMaxOutposts)
            break;
        const float x = (static_cast<float>(spot.x) + 0.5f) * IslandCell, y = (static_cast<float>(spot.y) + 0.5f) * IslandCell;
        int nearest = -1;
        float best = 1.0e9f;
        for (size_t o = 0; o < r.war.defs.size(); o++)
            if (const float d = std::hypot(r.war.defs[o].x - x, r.war.defs[o].y - y); d < best)
            {
                best = d;
                nearest = static_cast<int>(o);
            }
        if (best < IslandClear || nearest < 0)
            continue; // a town (or an outpost) is there already
        bool nearHq = false;
        for (size_t o = 0; o < towns; o++)
            nearHq |= r.war.defs[o].kind == ObjectiveKind::HQ && std::hypot(r.war.defs[o].x - x, r.war.defs[o].y - y) < IslandHqClear;
        if (nearHq)
            continue;
        ObjectiveDef d;
        d.island = true;
        d.x = x;
        d.y = y;
        d.radius = 90.0f;
        d.captureRadius = 30.0f;
        d.value = IslandOutpostValue;
        d.kind = ObjectiveKind::Town;
        // Named for the town it lies off: "Isle off Morton", a second one off the same town by its size.
        d.name = "Isle off " + r.war.defs[nearest < static_cast<int>(towns) ? nearest : 0].name;
        for (const ObjectiveDef& other : r.war.defs)
            if (other.name == d.name)
                d.name += " (" + std::to_string(spot.cells * static_cast<int>(IslandCell * IslandCell) / 10000) + " ha)";
        const int me = static_cast<int>(r.war.defs.size());
        // Its front: the two nearest objectives on the mainland (the capture rules need a neighbour).
        std::vector<std::pair<float, int>> near;
        for (size_t o = 0; o < towns; o++)
            near.push_back({std::hypot(r.war.defs[o].x - x, r.war.defs[o].y - y), static_cast<int>(o)});
        std::sort(near.begin(), near.end());
        for (size_t k = 0; k < near.size() && k < 2; k++)
        {
            d.neighbours.push_back(near[k].second);
            r.war.defs[near[k].second].neighbours.push_back(me);
        }
        r.war.defs.push_back(d);
        names += (names.empty() ? "" : ", ") + d.name + " (" + std::to_string(static_cast<int>(x)) + " " + std::to_string(static_cast<int>(y)) + ")";
        added++;
    }
    if (added > 0)
        LOG_INFO(Mission, "Conquest: {} island outposts: {}", added, names);
}

// The landing zone a helicopter taxi uses for an island outpost: beside its post.
bool IslandZone(const Referee& r, int objective, float& lx, float& ly)
{
    if (objective < 0 || objective >= static_cast<int>(r.war.defs.size()) || !r.war.defs[objective].island)
        return false;
    lx = r.war.defs[objective].x + 30.0f;
    ly = r.war.defs[objective].y + 30.0f;
    return true;
}

// The island outpost a squad at (x, y) stands on, -1 for the mainland.
int IslandUnder(const Referee& r, float x, float y)
{
    for (size_t o = 0; o < r.war.defs.size(); o++)
        if (const ObjectiveDef& d = r.war.defs[o]; d.island && std::hypot(d.x - x, d.y - y) < d.radius + 400.0f)
            return static_cast<int>(o);
    return -1;
}
