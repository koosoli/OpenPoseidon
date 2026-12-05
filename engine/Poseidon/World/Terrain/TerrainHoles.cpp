// Malprave terrainHole1 (Claude for Dec, 2 Oct 2026): object-cut terrain holes, Torque3D style.
// A building model marks the ground it removes with memory LOD points: selection "terrain_hole" or "terrain_hole1" ..
// "terrain_hole8", each the corners of one convex footprint (model X/Z; heights are ignored). The object must also have
// a roadway LOD (the floor / stairs that replace the ground). Every "where is the ground" query asks here, so the
// standing height, ground collision and (in later patches) drawing, rays and the AI map all use the same holes.
// Models without such a selection are unaffected; nothing changes for existing content.

// terrainHole8: "terrain_hole_hidden" / "terrain_hole_hidden1" .. "terrain_hole_hidden8": a hole for everything except
// drawing (standing, collision, rays, sight, AI, camera, sound) - the terrain is still drawn over it, so a cave's
// closed roof shows the normal ground from above; only the openings use the drawn "terrain_hole" selections.
// terrainHole7: InTerrainHoleRoom (cellar reverb).
// terrainHole6: DecalSurfaceY, TrackSurfaceY (ground decals and tracks down in a hole).
// terrainHole5: InTerrainHoleBelow, LeavesTerrainHoleUnderground, CutsTerrainHole (explosions, men, formations).
// terrainHole4: CameraFloorY lets the camera below the terrain inside a hole (World, camera effects, free camera).

// terrainHole3: a registry of the hole-cutting objects found so far (point queries no longer scan the object grid),
// and a floor under every hole: the lowest point of the object's roadway, so nothing falls through a gap in a floor.

#include <Poseidon/World/Terrain/Landscape.hpp>
#include <Poseidon/World/Terrain/WaterZones.hpp>
#include <Poseidon/Graphics/Rendering/Shape/Shape.hpp>
#include <Poseidon/Foundation/Framework/Log.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include <Poseidon/World/Weather/SnowField.hpp>

namespace Poseidon
{
namespace
{
struct ShapeHolePoly
{
    int n = 0;
    float x[16], z[16]; // model XZ, convex, counter-clockwise
    float floorY = 0;   // terrainHole3: lowest roadway point of the model (model Y)
    float ceilingY = 1e20f;
    bool draw = true;   // terrainHole8: false for terrain_hole_hidden*: the terrain is still drawn there
};

struct ShapeHoles
{
    std::string name; // the cache is keyed by pointer; the name catches a reused address
    std::vector<ShapeHolePoly> polys;
};

std::mutex GHoleMutex;
std::unordered_map<const LODShape*, ShapeHoles> GHoleCache;
// terrainHole2: number of models seen so far that cut holes. While it is 0 the ray / line-of-sight checks skip the
// hole lookup entirely. Models are found by any gather: ground collision of a unit near them, or the terrain draw
// (every model within 400 m of the camera).
std::atomic<int> GHoleShapeCount{0};
// terrainHole3: objects whose model cuts holes (weak links: a deleted object drops out by itself)
std::vector<OLink<Object>> GHoleObjects;

void RegisterHoleObject(const Object* obj)
{
    for (const OLink<Object>& o : GHoleObjects)
    {
        if (o == obj)
        {
            return;
        }
    }
    OLink<Object> link;
    link = const_cast<Object*>(obj);
    GHoleObjects.push_back(link);
}

float Cross2(float ox, float oz, float ax, float az, float bx, float bz)
{
    return (ax - ox) * (bz - oz) - (az - oz) * (bx - ox);
}

// convex hull (Andrew's monotone chain), counter-clockwise in the X/Z plane, at most 16 points
bool HullXZ(std::vector<std::pair<float, float>> pts, ShapeHolePoly& poly)
{
    std::sort(pts.begin(), pts.end());
    pts.erase(std::unique(pts.begin(), pts.end(),
                          [](const std::pair<float, float>& a, const std::pair<float, float>& b)
                          { return std::fabs(a.first - b.first) < 1e-4f && std::fabs(a.second - b.second) < 1e-4f; }),
              pts.end());
    if (pts.size() < 3)
    {
        return false;
    }
    std::vector<std::pair<float, float>> h(pts.size() * 2);
    size_t k = 0;
    for (size_t i = 0; i < pts.size(); i++)
    {
        while (k >= 2 && Cross2(h[k - 2].first, h[k - 2].second, h[k - 1].first, h[k - 1].second, pts[i].first,
                                pts[i].second) <= 0)
        {
            k--;
        }
        h[k++] = pts[i];
    }
    for (size_t i = pts.size() - 1, t = k + 1; i > 0; i--)
    {
        while (k >= t && Cross2(h[k - 2].first, h[k - 2].second, h[k - 1].first, h[k - 1].second, pts[i - 1].first,
                                pts[i - 1].second) <= 0)
        {
            k--;
        }
        h[k++] = pts[i - 1];
    }
    h.resize(k - 1);
    if (h.size() < 3 || h.size() > 16)
    {
        return false;
    }
    poly.n = (int)h.size();
    for (int i = 0; i < poly.n; i++)
    {
        poly.x[i] = h[i].first;
        poly.z[i] = h[i].second;
    }
    return true;
}

// call with GHoleMutex held
const std::vector<ShapeHolePoly>& ShapeHolesOf(const LODShape* shape)
{
    const char* shapeName = shape->Name() ? shape->Name() : "";
    auto it = GHoleCache.find(shape);
    if (it != GHoleCache.end() && it->second.name == shapeName)
    {
        return it->second.polys;
    }
    ShapeHoles& holes = GHoleCache[shape];
    holes.name = shapeName;
    holes.polys.clear();
    float floorY = 0;
    if (const Shape* roadway = shape->RoadwayLevel())
    {
        floorY = 1e10f;
        for (int i = 0; i < roadway->NPos(); i++)
        {
            floorY = std::min(floorY, roadway->Pos(i).Y());
        }
        if (floorY > 1e9f)
        {
            floorY = 0;
        }
    }
    const Shape* mem = shape->MemoryLevel();
    if (mem)
    {
        // Explicit opt-in; existing footprint point heights remain ignored.
        float ceilingY = 1e20f;
        const int ceilingSelection = mem->FindNamedSel("terrain_hole_ceiling");
        if (ceilingSelection >= 0)
        {
            const auto& selection = mem->NamedSel(ceilingSelection);
            if (selection.Size() != 1 || !std::isfinite(mem->Pos(selection[0]).Y()) ||
                mem->Pos(selection[0]).Y() <= floorY)
                return holes.polys;
            ceilingY = mem->Pos(selection[0]).Y();
        }
        for (int k = 0; k <= 17; k++)
        {
            // terrainHole8: k 0-8 = drawn holes, 9-17 = hidden ones (terrain_hole_hidden, terrain_hole_hidden1 .. 8)
            const bool hidden = k > 8;
            const int s = hidden ? k - 9 : k;
            const char* base = hidden ? "terrain_hole_hidden" : "terrain_hole";
            char name[32];
            if (s == 0)
            {
                snprintf(name, sizeof(name), "%s", base);
            }
            else
            {
                snprintf(name, sizeof(name), "%s%d", base, s);
            }
            int si = mem->FindNamedSel(name);
            if (si < 0)
            {
                continue;
            }
            const NamedSelection& sel = mem->NamedSel(si);
            std::vector<std::pair<float, float>> pts;
            for (int i = 0; i < sel.Size(); i++)
            {
                Vector3Val p = mem->Pos(sel[i]);
                pts.emplace_back(p.X(), p.Z());
            }
            ShapeHolePoly poly;
            poly.floorY = floorY;
            poly.ceilingY = ceilingY;
            poly.draw = !hidden;
            if (HullXZ(pts, poly))
            {
                holes.polys.push_back(poly);
            }
            else
            {
                LOG_WARN(Physics, "terrainHole: {} selection {} needs 3-16 points around a non-empty area", shapeName,
                         name);
            }
        }
    }
    if (!holes.polys.empty())
    {
        GHoleShapeCount.fetch_add(1, std::memory_order_relaxed);
        LOG_INFO(Physics, "terrainHole: {} cuts {} hole(s) in the terrain", shapeName, (int)holes.polys.size());
    }
    return holes.polys;
}
// world X/Z footprint (counter-clockwise), bounding box and floor height of one hole of an object.
// Returns false for a degenerate footprint, which the caller must drop: see the note on the area check below.
bool MakeHoleArea(const Object* obj, const ShapeHolePoly& poly, Landscape::TerrainHoleArea& area)
{
    area.n = poly.n;
    area.draw = poly.draw;
    float cx = 0, cz = 0;
    for (int v = 0; v < poly.n; v++)
    {
        Vector3 w = obj->PositionModelToWorld(Vector3(poly.x[v], 0, poly.z[v]));
        area.x[v] = w.X();
        area.z[v] = w.Z();
        cx += poly.x[v];
        cz += poly.z[v];
    }
    float signedArea = 0;
    for (int v = 0; v < poly.n; v++)
    {
        int u = (v + 1) % poly.n;
        // Subtract an anchor first: world-coordinate products lose centimetre
        // footprints to cancellation many kilometres from the origin.
        signedArea += (area.x[v]-area.x[0])*(area.z[u]-area.z[0]) -
                      (area.x[u]-area.x[0])*(area.z[v]-area.z[0]);
    }
    // Sinkhole W1 (owner report: "the island surface goes black and all objects appear floating" while a mission
    // loads, switches or exits): an object whose transform is momentarily collapsed -- zero scale, not yet placed,
    // being torn down -- maps every hole point to one spot. Each edge test of a zero-length edge reads 0 >= 0, so
    // the hole contained EVERY point: the whole terrain was discarded by the draw and given no ground by the
    // gameplay queries. A real hole is at least a few square decimetres; anything smaller (or not finite) is no hole.
    if (!std::isfinite(signedArea) || std::fabs(signedArea) * 0.5f < 0.01f)
    {
        area.n = 0;
        return false;
    }
    if (signedArea < 0)
    {
        // a mirrored transform turned it clockwise
        std::reverse(area.x, area.x + poly.n);
        std::reverse(area.z, area.z + poly.n);
    }
    area.minX = *std::min_element(area.x, area.x + poly.n);
    area.maxX = *std::max_element(area.x, area.x + poly.n);
    area.minZ = *std::min_element(area.z, area.z + poly.n);
    area.maxZ = *std::max_element(area.z, area.z + poly.n);
    area.floorY = obj->PositionModelToWorld(Vector3(cx / poly.n, poly.floorY, cz / poly.n)).Y();
    area.ceilingY = 1e20f;
    if (poly.ceilingY < 1e19f)
    {
        // Ceiling metadata is world-horizontal. Refuse pitched/sheared instances,
        // rather than cutting the wrong half of a mountain.
        if (std::abs(obj->DirectionAside().Y()) > 1e-4f || std::abs(obj->Direction().Y()) > 1e-4f)
            return false;
        area.ceilingY = obj->PositionModelToWorld(Vector3(cx/poly.n,poly.ceilingY,cz/poly.n)).Y();
        if (!std::isfinite(area.ceilingY) || area.ceilingY <= area.floorY) return false;
    }
    return true;
}
} // namespace

int Landscape::GatherTerrainHoles(Vector3Par pos, float radius, TerrainHoleArea* out, int maxOut) const
{
    int xMin, xMax, zMin, zMax;
    ObjRadiusRectangle(xMin, xMax, zMin, zMax, pos, pos, radius);
    int n = 0;
    std::lock_guard<std::mutex> lock(GHoleMutex);
    for (int z = zMin; z <= zMax; z++)
    {
        for (int x = xMin; x <= xMax; x++)
        {
            const ObjectList& list = _objects(x, z);
            if (list.Null())
            {
                continue;
            }
            // PERF (2026-10-14): every soldier asks this every tick (GroundCollision), and the
            // walk below loaded the shape of every object in a 75-125 m square just to find
            // that it has no roadway. Only roadway objects can hold a hole, and each cell
            // already mirrors exactly those (ObjectListFull::GetRoadwayObject, which soldier
            // ground contact relies on too). So ask the mirror, with the walk's own filters,
            // whether this cell can contribute anything; only a cell that can is walked, and
            // walked exactly as before, so hole order and RegisterHoleObject are unchanged.
            // A stock world has no hole objects and now skips every cell.
            bool mayHoldHole = false;
            const ObjectListFull* full = list.GetList();
            for (int i = 0; i < full->GetRoadwayObjectCount() && !mayHoldHole; i++)
            {
                const Object* obj = full->GetRoadwayObject(i);
                const LODShape* shape = obj ? obj->GetShape() : nullptr;
                if (!shape || shape->FindRoadwayLevel() < 0 || shape->FindMemoryLevel() < 0)
                {
                    continue;
                }
                const float r = shape->BoundingSphere() + radius;
                if ((obj->Position() - pos).SquareSizeXZ() > r * r)
                {
                    continue;
                }
                mayHoldHole = !ShapeHolesOf(shape).empty();
            }
            if (!mayHoldHole)
            {
                continue;
            }
            for (int i = 0; i < list.Size(); i++)
            {
                const Object* obj = list[i];
                if (!obj)
                {
                    continue;
                }
                const LODShape* shape = obj->GetShape();
                if (!shape || shape->FindRoadwayLevel() < 0 || shape->FindMemoryLevel() < 0)
                {
                    continue; // a hole needs a floor
                }
                float r = shape->BoundingSphere() + radius;
                if ((obj->Position() - pos).SquareSizeXZ() > r * r)
                {
                    continue;
                }
                const std::vector<ShapeHolePoly>& polys = ShapeHolesOf(shape);
                if (!polys.empty())
                {
                    RegisterHoleObject(obj);
                }
                for (const ShapeHolePoly& poly : polys)
                {
                    if (n >= maxOut)
                    {
                        return n;
                    }
                    if (MakeHoleArea(obj, poly, out[n]))
                    {
                        n++;
                    }
                }
            }
        }
    }
    return n;
}

int Landscape::TerrainHoleIndex(const TerrainHoleArea* holes, int n, float x, float z, float y)
{
    for (int h = 0; h < n; h++)
    {
        const TerrainHoleArea& a = holes[h];
        if (a.n < 3 || a.n > 16 || !std::isfinite(x) || !std::isfinite(z) || !std::isfinite(y) ||
            !std::isfinite(a.ceilingY) || y > a.ceilingY || x < a.minX || x > a.maxX || z < a.minZ || z > a.maxZ)
        {
            continue;
        }
        // A hidden hole (terrain_hole_hidden*) keeps the terrain drawn: it is a cave under a closed roof. Its ceiling
        // is one flat height per hole, so where the ground sinks below that height the drawn grass had no ground --
        // men fell through it and bullets passed (OP Fab tunnel on a slope, 2026-11-15). On or above the drawn
        // terrain (25 cm margin for feet in the ground) a hidden hole is no hole; under the roof nothing changes.
        if (!a.draw && y > -1e19f && Poseidon::GLandscape && y > Poseidon::GLandscape->SurfaceY(x, z) - 0.25f)
        {
            continue;
        }
        bool inside = true;
        for (int v = 0; v < a.n && inside; v++)
        {
            int u = (v + 1) % a.n;
            if (Cross2(a.x[v], a.z[v], a.x[u], a.z[u], x, z) < 0)
            {
                inside = false;
            }
        }
        if (inside)
        {
            return h;
        }
    }
    return -1;
}

bool Landscape::InTerrainHoles(const TerrainHoleArea* holes, int n, float x, float z)
{
    return TerrainHoleIndex(holes, n, x, z) >= 0;
}

bool Landscape::InTerrainHole(float x, float z, float* floorY, float y) const
{
    if (GHoleShapeCount.load(std::memory_order_relaxed) == 0)
    {
        return false; // terrainHole2: no hole-cutting model seen yet
    }
    // terrainHole3: only the registered hole-cutting objects are checked (no object-grid scan, no size limit)
    std::lock_guard<std::mutex> lock(GHoleMutex);
    for (size_t i = 0; i < GHoleObjects.size();)
    {
        const Object* obj = GHoleObjects[i];
        if (!obj)
        {
            GHoleObjects.erase(GHoleObjects.begin() + i); // deleted
            continue;
        }
        i++;
        const LODShape* shape = obj->GetShape();
        if (!shape)
        {
            continue;
        }
        float r = shape->BoundingSphere();
        float dx = obj->Position().X() - x, dz = obj->Position().Z() - z;
        if (dx * dx + dz * dz > r * r)
        {
            continue;
        }
        for (const ShapeHolePoly& poly : ShapeHolesOf(shape))
        {
            TerrainHoleArea area;
            if (!MakeHoleArea(obj, poly, area)) continue;
            if (TerrainHoleIndex(&area, 1, x, z, y) == 0)
            {
                if (floorY)
                {
                    *floorY = area.floorY;
                }
                return true;
            }
        }
    }
    return false;
}

int Landscape::TerrainHoleDrawEdges(Vector3Par camPos, float radius, float* edges, int maxEdges) const
{
    // terrainHole2: the holes nearest the camera, as edge lines for the terrain pixel shaders
    // (terrainHole3: gathers up to 128 before keeping the nearest, was the first 32 found)
    static thread_local TerrainHoleArea holes[128];
    int n = GatherTerrainHoles(camPos, radius, holes, 128);
    if (n <= 0)
    {
        return 0;
    }
    int order[128];
    float dist2[128];
    for (int h = 0; h < n; h++)
    {
        order[h] = h;
        float dx = 0.5f * (holes[h].minX + holes[h].maxX) - camPos.X();
        float dz = 0.5f * (holes[h].minZ + holes[h].maxZ) - camPos.Z();
        dist2[h] = dx * dx + dz * dz;
    }
    std::sort(order, order + n, [&](int a, int b) { return dist2[a] < dist2[b]; });
    int nEdges = 0;
    for (int k = 0; k < n; k++)
    {
        const TerrainHoleArea& a = holes[order[k]];
        if (!a.draw)
        {
            continue; // terrainHole8: hidden hole, the terrain stays drawn
        }
        const bool bounded = a.ceilingY < 1e19f;
        if (nEdges + a.n + (bounded ? 1 : 0) > maxEdges)
        {
            continue; // a smaller, further hole may still fit
        }
        if (bounded)
        {
            float* header = edges + nEdges++ * 4;
            header[0] = header[1] = 0;
            header[2] = a.ceilingY;
            header[3] = 2; // metadata, not an edge; followed by ordinary 0/1 edges
        }
        for (int v = 0; v < a.n; v++)
        {
            int u = (v + 1) % a.n;
            float ex = a.x[u] - a.x[v], ez = a.z[u] - a.z[v];
            float len = std::sqrt(ex * ex + ez * ez);
            if (len < 1e-6f)
            {
                len = 1e-6f;
            }
            // inside (counter-clockwise) when cross(edge, p - a) >= 0: -ez * x + ex * z + (ez * ax - ex * az) >= 0
            float* e = edges + nEdges * 4;
            e[0] = -ez / len;
            e[1] = ex / len;
            e[2] = (ez * a.x[v] - ex * a.z[v]) / len;
            e[3] = v == a.n - 1 ? 1.0f : 0.0f;
            nEdges++;
        }
    }
    return nEdges;
}

// terrainHole4: the camera may go under the terrain inside a hole (a cellar, a stairwell)
float Landscape::CameraFloorY(Vector3& pos, const Vector3* focus, bool aboveWater) const
{
    // WASSER-ZONEN (MrDudeX, 2026-12-02): a camera inside a sealed dry zone (a room below the waterline) is
    // held above the zone's water, not above the sea over the room -- else it could not be in the room at all.
    auto groundAtY = [&](float x, float y, float z)
    {
        if (!aboveWater)
        {
            return SurfaceY(x, z, nullptr, nullptr, nullptr);
        }
        float zoneLevel;
        if (ZoneWaterAt(x, y, z, zoneLevel))
        {
            return std::max(SurfaceY(x, z, nullptr, nullptr, nullptr), zoneLevel);
        }
        return SurfaceYAboveWater(x, z);
    };
    auto groundAt = [&](float x, float z) { return groundAtY(x, pos.Y(), z); };
    const float groundY = groundAt(pos.X(), pos.Z());
    // WINTER-SNOW: a camera is held above the snow lying on the ground, not above the bare terrain under it.
    // The cover is drawn as a raised surface (0.15-0.2 m from the winter rule, more as snow builds up); a
    // camera held only 5-10 cm over the terrain sat INSIDE it and saw its walls from below -- a flat slab
    // across the view at grass height. Tracks and bodies press snow out, and the floor follows (a prone
    // soldier's carved head corridor keeps his view). OP_SNOW_CAMERA_FLOOR=0 restores the bare floor (A/B).
    static const bool snowFloor = [] {
        const char* v = std::getenv("OP_SNOW_CAMERA_FLOOR");
        return v == nullptr || v[0] != '0';
    }();
    const float snowY = snowFloor ? GSnow().SurfaceDepthAt(pos.X(), pos.Z()) : 0.0f;
    if (pos.Y() >= groundY + 0.5f + snowY || GHoleShapeCount.load(std::memory_order_relaxed) == 0)
    {
        return groundY + snowY; // above the ground, or no hole anywhere
    }
    float floorY;
    if (InTerrainHole(pos.X(), pos.Z(), &floorY, pos.Y()))
    {
        return std::min(groundY, floorY);
    }
    // outside every hole: a camera following something in a hole is pulled back into the hole, toward its focus
    if (!focus || pos.Y() >= groundY || focus->Y() >= groundAtY(focus->X(), focus->Y(), focus->Z()) ||
        !InTerrainHole(focus->X(), focus->Z(), &floorY, focus->Y()))
    {
        return groundY + snowY;
    }
    const Vector3 f = *focus;
    const Vector3 dir = pos - f;
    float tIn = 0, tOut = 1;
    for (int i = 0; i < 12; i++)
    {
        const float t = 0.5f * (tIn + tOut);
        const Vector3 p = f + dir * t;
        if (InTerrainHole(p.X(), p.Z(), nullptr, p.Y()))
        {
            tIn = t;
        }
        else
        {
            tOut = t;
        }
    }
    pos = f + dir * tIn;
    float posFloorY = floorY;
    InTerrainHole(pos.X(), pos.Z(), &posFloorY, pos.Y()); // the hole the camera ended up in (the focus's, or one on the way)
    return std::min(groundAt(pos.X(), pos.Z()), posFloorY);
}

// terrainHole5: helpers for explosions, men and formations around cellars
bool Landscape::InTerrainHoleBelow(Vector3Par p, float depth) const
{
    if (GHoleShapeCount.load(std::memory_order_relaxed) == 0)
    {
        return false;
    }
    // the height test first: it is a terrain lookup, the hole test takes the registry lock (called per man per frame)
    return p.Y() < SurfaceY(p.X(), p.Z()) - depth && InTerrainHole(p.X(), p.Z(), nullptr, p.Y());
}

bool Landscape::LeavesTerrainHoleUnderground(Vector3Par from, Vector3Par to) const
{
    if (GHoleShapeCount.load(std::memory_order_relaxed) == 0)
    {
        return false;
    }
    if (std::fabs(from.X() - to.X()) + std::fabs(from.Z() - to.Z()) < 1e-5f)
    {
        return false; // no sideways movement
    }
    return InTerrainHoleBelow(from, 0.5f) && !InTerrainHole(to.X(), to.Z(), nullptr, to.Y()) && to.Y() < SurfaceY(to.X(), to.Z()) - 0.3f;
}

bool Landscape::SinksIntoHiddenTerrainHole(Vector3Par from, Vector3Par to) const
{
    if (GHoleShapeCount.load(std::memory_order_relaxed) == 0 || !(to.Y() < from.Y()))
    {
        return false;
    }
    // from: on or above the drawn ground (a contact a few cm under it included), and not already in a hole
    if (from.Y() < SurfaceY(from.X(), from.Z()) - 0.05f || InTerrainHole(from.X(), from.Z(), nullptr, from.Y()))
    {
        return false;
    }
    return InTerrainHole(to.X(), to.Z(), nullptr, to.Y()) && !InDrawnTerrainHole(to.X(), to.Z());
}

bool Landscape::InDrawnTerrainHole(float x, float z) const
{
    if (GHoleShapeCount.load(std::memory_order_relaxed) == 0)
    {
        return false;
    }
    std::lock_guard<std::mutex> lock(GHoleMutex);
    for (const Object* obj : GHoleObjects)
    {
        const LODShape* shape = obj ? obj->GetShape() : nullptr;
        if (!shape)
        {
            continue;
        }
        const float r = shape->BoundingSphere();
        const float dx = obj->Position().X() - x, dz = obj->Position().Z() - z;
        if (dx * dx + dz * dz > r * r)
        {
            continue;
        }
        for (const ShapeHolePoly& poly : ShapeHolesOf(shape))
        {
            TerrainHoleArea area;
            if (poly.draw && MakeHoleArea(obj, poly, area) && TerrainHoleIndex(&area, 1, x, z) == 0)
            {
                return true;
            }
        }
    }
    return false;
}

Vector3 Landscape::SurfacePlacementProbe(Vector3Par pos) const
{
    if (GHoleShapeCount.load(std::memory_order_relaxed) == 0 || !std::isfinite(pos.X()) || !std::isfinite(pos.Z()))
    {
        return pos;
    }
    // 0.1 m under the terrain: above a hidden hole's terrain-following ceiling (its gap is more), still inside every
    // drawn opening (no ceiling there, or one under the terrain only where it is bounded), and outside holes the
    // search finds the same ground (nothing under the terrain is ground there)
    Vector3 probe = pos;
    probe[1] = std::max(pos.Y(), SurfaceY(pos.X(), pos.Z()) - 0.1f);
    return probe;
}

bool Landscape::CutsTerrainHole(const Object* obj)
{
    if (!obj || GHoleShapeCount.load(std::memory_order_relaxed) == 0)
    {
        return false;
    }
    const LODShape* shape = obj->GetShape();
    if (!shape || shape->FindRoadwayLevel() < 0 || shape->FindMemoryLevel() < 0)
    {
        return false;
    }
    std::lock_guard<std::mutex> lock(GHoleMutex);
    return !ShapeHolesOf(shape).empty();
}

// TERRAIN-SMOOTH (docs/handover/TERRAIN-SMOOTH.md): the wgpu terrain DRAWS SurfaceY plus a bounded fillet of the
// land-grid creases (engine/WgpuRenderer/rust/src/shaders/terrain_smooth.wgsl ts_shape). Ground decals -- roads
// (SurfaceSplit -> FitToLandscape), tracks, footprints, blob shadows -- must lie on the DRAWN ground or a concave
// fillet buries them (the hillside road that went missing in r1). This is a line-for-line port of the shader's shape
// term; physics never calls it (DecalSurfaceY is visual only). The geometric micro-relief
// (WGR_TERRAIN_SMOOTH_MICRO, default 0) is not ported: with it on, decals miss by at most that amount.
namespace
{
struct TerrainSmoothCfg
{
    bool on = false;
    float region[4] = {-1e9f, -1e9f, 1e9f, 1e9f};
    float shapeMax = 0.3f;
};

const TerrainSmoothCfg& SmoothCfg()
{
    static const TerrainSmoothCfg cfg = []
    {
        TerrainSmoothCfg c;
        const char* v = std::getenv("WGR_TERRAIN_SMOOTH");
        c.on = v != nullptr && v[0] != '\0' && std::strcmp(v, "0") != 0; // default OFF since TERRAIN-HIRES, as smooth.rs
        if (const char* r = std::getenv("WGR_TERRAIN_SMOOTH_REGION"))
        {
            float a, b, cc, d;
            if (std::sscanf(r, "%f,%f,%f,%f", &a, &b, &cc, &d) == 4)
            {
                c.region[0] = std::min(a, cc); c.region[1] = std::min(b, d);
                c.region[2] = std::max(a, cc); c.region[3] = std::max(b, d);
            }
        }
        if (const char* m = std::getenv("WGR_TERRAIN_SMOOTH_MAX"))
            c.shapeMax = std::clamp(float(std::atof(m)), 0.0f, 20.0f);
        return c;
    }();
    return cfg;
}

// WGR_TERRAIN_SMOOTH_HIDDEN is polled (one-launch before/after), at most every 100 ms like smooth.rs runtime_weight.
bool SmoothHidden()
{
    using Clock = std::chrono::steady_clock;
    static std::atomic<int64_t> lastNs{INT64_MIN / 2};
    static std::atomic<bool> hidden{false};
    const int64_t now = Clock::now().time_since_epoch().count();
    if (now - lastNs.load(std::memory_order_relaxed) > 100'000'000)
    {
        const char* v = std::getenv("WGR_TERRAIN_SMOOTH_HIDDEN");
        hidden.store(v != nullptr && v[0] != '\0' && std::strcmp(v, "0") != 0, std::memory_order_relaxed);
        lastNs.store(now, std::memory_order_relaxed);
    }
    return hidden.load(std::memory_order_relaxed);
}

float SmoothLin(const float* p, float u, float v)
{
    const float cx = std::clamp(std::floor(u), -1.0f, 1.0f), cz = std::clamp(std::floor(v), -1.0f, 1.0f);
    const float fx = u - cx, fz = v - cz;
    const int i = (int(cz) + 1) * 4 + int(cx) + 1;
    const float a = p[i], b = p[i + 1], c = p[i + 4], d = p[i + 5];
    if (fx <= 1.0f - fz)
        return a + (c - a) * fz + (b - a) * fx;
    return c + (b - d) - (c - d) * fx - (b - d) * fz;
}

float SmoothBox(const float* p, float fx, float fz, float r)
{
    float s = 0.0f;
    for (int j = 0; j < 4; ++j)
        for (int i = 0; i < 4; ++i)
            s += SmoothLin(p, fx + (i * 0.5f - 0.75f) * r, fz + (j * 0.5f - 0.75f) * r);
    return s * (1.0f / 16.0f);
}
} // namespace

float Landscape::DrawnGroundOffset(float x, float z) const
{
    const TerrainSmoothCfg& cfg = SmoothCfg();
    if (!cfg.on || !GGpuTerrainConform || cfg.shapeMax <= 0.0f || SmoothHidden())
        return 0.0f;
    const float edge = std::min(std::min(x - cfg.region[0], cfg.region[2] - x), std::min(z - cfg.region[1], cfg.region[3] - z));
    const float t01 = std::clamp(edge / 120.0f, 0.0f, 1.0f);
    const float w = t01 * t01 * (3.0f - 2.0f * t01);
    if (w <= 0.0f || _terrainGrid <= 0.0f)
        return 0.0f;
    if (_landGrid / _terrainGrid < 1.5f)
        return 0.0f; // a native heightmap has no land-grid facets (terrain/smooth.rs world_weight)
    const int step = std::max(int(std::lround(_landGrid / std::max(_terrainGrid, 1e-3f))), 1);
    const float cg = _terrainGrid * float(step);
    const float tx = x / cg, tz = z / cg;
    const float bx = std::floor(tx), bz = std::floor(tz);
    const int range = GetTerrainRange();
    float p[16];
    for (int j = 0; j < 4; ++j)
        for (int i = 0; i < 4; ++i)
        {
            const int ix = std::clamp((int(bx) + i - 1) * step, 0, range - 1);
            const int iz = std::clamp((int(bz) + j - 1) * step, 0, range - 1);
            p[j * 4 + i] = GetHeight(iz, ix);
        }
    const float fx = tx - bx, fz = tz - bz;
    const float base = SmoothLin(p, fx, fz);
    const float rmax = std::min(24.0f, 0.48f * cg) / cg;
    float d = SmoothBox(p, fx, fz, rmax) - base;
    const float s = std::abs(d) / (0.8f * cfg.shapeMax);
    if (s > 1.0f)
        d = SmoothBox(p, fx, fz, std::max(rmax / s, 0.02f)) - base;
    const float t = d / cfg.shapeMax, t2 = t * t;
    return w * cfg.shapeMax * t / std::sqrt(std::sqrt(1.0f + t2 * t2));
}

// terrainHole6: ground decals in holes (footprints, tracks, craters, shadows used to be fitted to the terrain above)
float Landscape::DecalSurfaceY(float x, float z, float refY) const
{
    const float terrainY = SurfaceY(x, z) + DrawnGroundOffset(x, z);
    // 5 cm, not more: on the top steps of a stairwell (just under the terrain) a decal must sit on the step, not float
    // at the terrain height over it; a vertex on a roof at the terrain height finds that roof as its roadway anyway
    if (refY >= terrainY - 0.05f || GHoleShapeCount.load(std::memory_order_relaxed) == 0 || !InTerrainHole(x, z, nullptr, refY))
    {
        return terrainY; // the stock fit (on and above the ground, and everywhere outside holes)
    }
    return RoadSurfaceY(Vector3(x, refY + 0.5f, z));
}

float Landscape::TrackSurfaceY(Vector3Par p) const
{
    if (InTerrainHoleBelow(p, 0.3f))
    {
        return RoadSurfaceY(p + VUp * 0.5f);
    }
    return RoadSurfaceY(p.X(), p.Z());
}

// terrainHole7: the room of a hole (the cellar reverb); unlike "under the terrain" this also holds on a slope, where a
// cellar roof can stand above the ground on the downhill side (job ug8e: the listener 1.9 m over the floor was level
// with the terrain there)
bool Landscape::InTerrainHoleRoom(Vector3Par p) const
{
    if (GHoleShapeCount.load(std::memory_order_relaxed) == 0)
    {
        return false;
    }
    std::lock_guard<std::mutex> lock(GHoleMutex);
    for (size_t i = 0; i < GHoleObjects.size(); i++)
    {
        const Object* obj = GHoleObjects[i];
        if (!obj)
        {
            continue; // InTerrainHole prunes the dead links
        }
        const LODShape* shape = obj->GetShape();
        if (!shape)
        {
            continue;
        }
        float r = shape->BoundingSphere();
        float dx = obj->Position().X() - p.X(), dz = obj->Position().Z() - p.Z();
        if (dx * dx + dz * dz > r * r)
        {
            continue;
        }
        for (const ShapeHolePoly& poly : ShapeHolesOf(shape))
        {
            TerrainHoleArea area;
            if (!MakeHoleArea(obj, poly, area)) continue;
            if (TerrainHoleIndex(&area, 1, p.X(), p.Z(), p.Y()) != 0)
            {
                continue;
            }
            const float topY = obj->PositionModelToWorld(Vector3(0, shape->Max().Y(), 0)).Y();
            if (p.Y() >= area.floorY - 0.5f && p.Y() <= topY)
            {
                return true;
            }
        }
    }
    return false;
}

} // namespace Poseidon
