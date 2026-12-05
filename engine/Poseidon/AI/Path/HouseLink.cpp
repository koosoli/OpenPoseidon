#include <Poseidon/AI/Path/HouseLink.hpp>

#include <Poseidon/Core/Global.hpp>
#include <Poseidon/World/Entities/Vehicles/House.hpp>
#include <Poseidon/World/Terrain/Landscape.hpp>
#include <Poseidon/Foundation/Framework/Log.hpp>

#include <cfloat>
#include <cstdlib>
#include <functional>
#include <queue>
#include <utility>

namespace Poseidon
{
namespace HouseLink
{

namespace
{

constexpr float LinkDist = 0.5f;    // two path points this close (3D) join their houses
constexpr float BuriedDepth = 1.5f; // an exit this far under the terrain is not reached over the terrain grid
constexpr int MaxHouses = 32;

bool EnvFlag(const char* name, bool def)
{
    const char* e = std::getenv(name);
    if (!e || !*e)
    {
        return def;
    }
    return *e != '0';
}

bool ValidPoint(const IPaths* house, int index)
{
    const Object* obj = house->GetObject();
    const Shape* level = obj && obj->GetShape() ? obj->GetShape()->PathsLevel() : nullptr;
    return level && index >= 0 && index < level->NPoints() && level->PointToVertex(index) >= 0;
}

struct Cluster
{
    std::vector<const IPaths*> houses;
    std::vector<int> offset;  // first node of each house
    std::vector<Vector3> pos; // per node
    std::vector<char> valid;  // per node
    struct Link
    {
        int a, b; // nodes
    };
    std::vector<Link> links;

    int IndexOf(const IPaths* h) const
    {
        for (size_t i = 0; i < houses.size(); i++)
        {
            if (houses[i] == h)
            {
                return int(i);
            }
        }
        return -1;
    }
    int Node(int house, int point) const { return offset[house] + point; }
    int AddHouse(const IPaths* h)
    {
        houses.push_back(h);
        offset.push_back(int(pos.size()));
        const int n = h->NPoints();
        for (int p = 0; p < n; p++)
        {
            const bool ok = ValidPoint(h, p);
            valid.push_back(ok ? 1 : 0);
            pos.push_back(ok ? h->GetPosition(p) : VZero);
        }
        return int(houses.size()) - 1;
    }
    int NPointsOf(int house) const
    {
        const int end = house + 1 < int(offset.size()) ? offset[house + 1] : int(pos.size());
        return end - offset[house];
    }
};

const IPaths* PathsOf(const Object* obj)
{
    if (!obj || !obj->GetShape() || obj->GetShape()->FindPaths() < 0)
    {
        return nullptr;
    }
    return obj->GetIPaths();
}

// Breadth-first over houses whose path points meet, starting at start.
void BuildCluster(const IPaths* start, Cluster& c)
{
    c.AddHouse(start);
    for (size_t qi = 0; qi < c.houses.size(); qi++)
    {
        const IPaths* h = c.houses[qi];
        const Object* ho = h->GetObject();
        const float hr = ho->GetShape()->BoundingSphere();
        int xMin, xMax, zMin, zMax;
        ObjRadiusRectangle(xMin, xMax, zMin, zMax, ho->Position(), ho->Position(), hr + 50.0f);
        for (int x = xMin; x <= xMax; x++)
        {
            for (int z = zMin; z <= zMax; z++)
            {
                const ObjectList& list = GLandscape->GetObjects(z, x);
                for (int i = 0; i < list.Size(); i++)
                {
                    const Object* o = list[i];
                    if (o == ho)
                    {
                        continue;
                    }
                    const IPaths* other = PathsOf(o);
                    if (!other)
                    {
                        continue;
                    }
                    const float or_ = o->GetShape()->BoundingSphere();
                    if (o->Position().Distance2(ho->Position()) > Square(hr + or_ + LinkDist))
                    {
                        continue;
                    }
                    int oi = c.IndexOf(other);
                    if (oi >= 0 && oi <= int(qi))
                    {
                        continue; // links between these two were recorded when the other one was expanded
                    }
                    // the meeting points, if any
                    const int hn = c.NPointsOf(int(qi));
                    const int on = other->NPoints();
                    std::vector<std::pair<int, int>> meet;
                    for (int op = 0; op < on; op++)
                    {
                        if (!ValidPoint(other, op))
                        {
                            continue;
                        }
                        const Vector3 opos = other->GetPosition(op);
                        for (int hp = 0; hp < hn; hp++)
                        {
                            const int node = c.Node(int(qi), hp);
                            if (c.valid[node] && c.pos[node].Distance2(opos) <= Square(LinkDist))
                            {
                                meet.emplace_back(hp, op);
                            }
                        }
                    }
                    if (meet.empty())
                    {
                        continue;
                    }
                    if (oi < 0)
                    {
                        if (int(c.houses.size()) >= MaxHouses)
                        {
                            continue;
                        }
                        oi = c.AddHouse(other);
                    }
                    for (const auto& m : meet)
                    {
                        c.links.push_back({c.Node(int(qi), m.first), c.Node(oi, m.second)});
                    }
                }
            }
        }
    }
}

} // namespace

bool Enabled()
{
    static const bool on = EnvFlag("POSEIDON_AI_HOUSE_LINK", true);
    return on;
}

bool SkipBuriedExits()
{
    static const bool on = !EnvFlag("POSEIDON_AI_BURIED_EXITS", false);
    return on;
}

bool LogPaths()
{
    static const bool on = EnvFlag("POSEIDON_AI_PATHLOG_HOUSE", false);
    return on;
}

bool IsBuried(Vector3Par p)
{
    if (!GLandscape)
    {
        return false;
    }
    if (p.Y() >= GLandscape->SurfaceY(p.X(), p.Z()) - BuriedDepth)
    {
        return false;
    }
    return !GLandscape->InDrawnTerrainHole(p.X(), p.Z());
}

namespace
{

// An exit the terrain grid cannot reach: the grid lies on the terrain surface, also over a drawn opening, so an exit at
// the bottom of an opening (the foot of a ramp, a cellar floor) is as far below it as one under solid ground. Exits on
// the surface win over these; when a house and everything linked to it has none, the old choice stands.
bool BelowGrid(Vector3Par p)
{
    return GLandscape && p.Y() < GLandscape->SurfaceY(p.X(), p.Z()) - BuriedDepth;
}

} // namespace

int FindNearestExit(const IPaths* house, Vector3Par pos, Vector3& ret)
{
    if (!SkipBuriedExits())
    {
        return house->FindNearestExit(pos, ret);
    }
    int best = -1, bestAny = -1;
    float bestD2 = FLT_MAX, bestAnyD2 = FLT_MAX;
    Vector3 bestPos = VZero, bestAnyPos = VZero;
    for (int i = 0; i < house->NExits(); i++)
    {
        const int index = house->GetExit(i);
        if (!ValidPoint(house, index))
        {
            continue;
        }
        const Vector3 p = house->GetPosition(index);
        const float d2 = p.Distance2(pos);
        if (d2 < bestAnyD2)
        {
            bestAnyD2 = d2;
            bestAny = index;
            bestAnyPos = p;
        }
        if (d2 < bestD2 && !BelowGrid(p))
        {
            bestD2 = d2;
            best = index;
            bestPos = p;
        }
    }
    if (best >= 0)
    {
        ret = bestPos;
        return best;
    }
    if (bestAny >= 0)
    {
        ret = bestAnyPos;
        return bestAny;
    }
    return house->FindNearestExit(pos, ret); // no valid exit: whatever the old lookup says
}

bool HasSurfaceExit(const IPaths* house)
{
    if (!SkipBuriedExits())
    {
        return true;
    }
    for (int i = 0; i < house->NExits(); i++)
    {
        const int index = house->GetExit(i);
        if (ValidPoint(house, index) && !BelowGrid(house->GetPosition(index)))
        {
            return true;
        }
    }
    return false;
}

namespace
{

bool SearchCluster(const Cluster& c, int startNode, int goalNode, std::vector<HouseLinkStep>& out)
{
    const int n = int(c.pos.size());
    std::vector<float> dist(n, FLT_MAX);
    std::vector<int> prev(n, -1);
    // adjacency of the links
    std::vector<std::vector<int>> linkAdj(n);
    for (const auto& l : c.links)
    {
        linkAdj[l.a].push_back(l.b);
        linkAdj[l.b].push_back(l.a);
    }
    using Item = std::pair<float, int>;
    std::priority_queue<Item, std::vector<Item>, std::greater<Item>> open;
    dist[startNode] = 0;
    open.push({0.0f, startNode});
    while (!open.empty())
    {
        const Item cur = open.top();
        open.pop();
        const int node = cur.second;
        if (cur.first > dist[node])
        {
            continue;
        }
        if (node == goalNode)
        {
            break;
        }
        // which house
        int h = int(c.houses.size()) - 1;
        while (h > 0 && c.offset[h] > node)
        {
            h--;
        }
        const int point = node - c.offset[h];
        const IPaths* house = c.houses[h];
        auto relax = [&](int next, float cost)
        {
            if (next < 0 || next >= n || !c.valid[next])
            {
                return;
            }
            const float d = dist[node] + cost;
            if (d < dist[next])
            {
                dist[next] = d;
                prev[next] = node;
                open.push({d, next});
            }
        };
        for (int i = 0; i < house->NConnections(point); i++)
        {
            const int other = house->GetConnection(point, i);
            if (other < 0 || other >= c.NPointsOf(h))
            {
                continue;
            }
            const int next = c.Node(h, other);
            relax(next, c.pos[node].Distance(c.pos[next]));
        }
        for (int next : linkAdj[node])
        {
            relax(next, c.pos[node].Distance(c.pos[next]));
        }
    }
    if (dist[goalNode] == FLT_MAX)
    {
        return false;
    }
    std::vector<int> nodes;
    for (int node = goalNode; node >= 0; node = prev[node])
    {
        nodes.push_back(node);
    }
    out.clear();
    for (auto it = nodes.rbegin(); it != nodes.rend(); ++it)
    {
        const int node = *it;
        int h = int(c.houses.size()) - 1;
        while (h > 0 && c.offset[h] > node)
        {
            h--;
        }
        if (!out.empty() && out.back().pos.Distance2(c.pos[node]) < Square(0.1f))
        {
            out.back() = {c.houses[h], node - c.offset[h], c.pos[node]}; // meeting point: keep the house walked into
            continue;
        }
        out.push_back({c.houses[h], node - c.offset[h], c.pos[node]});
    }
    return out.size() >= 1;
}

} // namespace

bool Search(const IPaths* fromHouse, int fromIndex, const IPaths* toHouse, int toIndex, std::vector<HouseLinkStep>& out)
{
    if (!fromHouse || !toHouse || !ValidPoint(fromHouse, fromIndex) || !ValidPoint(toHouse, toIndex) ||
        fromIndex >= fromHouse->NPoints() || toIndex >= toHouse->NPoints())
    {
        return false;
    }
    Cluster c;
    BuildCluster(fromHouse, c);
    const int th = c.IndexOf(toHouse);
    if (th < 0)
    {
        return false;
    }
    return SearchCluster(c, c.Node(0, fromIndex), c.Node(th, toIndex), out);
}

bool FindLinkedSurfaceExit(const IPaths* start, Vector3Par pos, const IPaths*& house, int& index, Vector3& exitPos)
{
    if (!start)
    {
        return false;
    }
    Cluster c;
    BuildCluster(start, c);
    float bestD2 = FLT_MAX;
    bool found = false;
    for (size_t h = 0; h < c.houses.size(); h++)
    {
        const IPaths* hp = c.houses[h];
        for (int i = 0; i < hp->NExits(); i++)
        {
            const int e = hp->GetExit(i);
            if (e < 0 || e >= c.NPointsOf(int(h)) || !c.valid[c.Node(int(h), e)])
            {
                continue;
            }
            const Vector3& p = c.pos[c.Node(int(h), e)];
            if (BelowGrid(p))
            {
                continue;
            }
            const float d2 = p.Distance2(pos);
            if (d2 < bestD2)
            {
                bestD2 = d2;
                house = hp;
                index = e;
                exitPos = p;
                found = true;
            }
        }
    }
    return found;
}

} // namespace HouseLink
} // namespace Poseidon
