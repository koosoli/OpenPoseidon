// Ground scatter (models.json "scatter"): rocks, deadwood and undergrowth around the forest squares.
//
// Owner, 2026-11-06: "exchange some of forest ground", then "fix and extend" -- the first version laid
// eight pieces evenly in every 50 m square, and from 30-80 m they barely showed. Everon places no loose
// rocks at all, and its forest floor is the inside of the forest squares, so the pieces are placed here,
// once a world's objects exist, from what the packs' manifests say (ModelCache::Scatter):
//
// * every set lays `count` anchors inside each square, `edgeCount` more in a band along each side that
//   borders open ground (a forest edge or a clearing: no forest footprint just beyond it), partly outside
//   it, and `roadCount` more along each road segment through the square, kept off the road itself;
// * pieces are picked by their interior or edge weight, blended by how close the spot is to the open side
//   or the road, so undergrowth gathers in the light at edges and paths and stays sparse under the canopy;
// * an anchor with a cluster brings satellites (its cluster tags' pieces) around it: a log with rocks and
//   branches, a rock with ferns, rather than a uniform spread;
// * each piece has its own yaw and scale, lies on the slope (or stands upright: plants), sunk a little;
// * spacing holds across owners: Everon's every square is a PAIR of models (`les ctverec pruchozi_t1` and
//   `_t2`, 4.6 m apart), which the first version scattered twice -- pieces lay on top of each other and a
//   Fab moss bank drew as an "X" of two crossed banks. A footprint whose centre lies within a third of its
//   size of one already scattered is skipped.
//
// Deterministic: every random choice hashes the owner's position (rounded to the metre) and the set's
// index, so every machine and every load places the same pieces.

#include <Poseidon/World/Terrain/GroundScatter.hpp>

#include <Poseidon/Foundation/Framework/Log.hpp>
#include <Poseidon/Graphics/Rendering/Shape/Shape.hpp>
#include <Poseidon/World/Scene/Object.hpp>
#include <Poseidon/World/Terrain/Landscape.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace Poseidon
{
namespace
{
// A model's footprint on the ground: its box in model x/z and the transform back into model space.
struct Footprint
{
    Object* object = nullptr;
    Matrix4 inverse;
    float x0 = 0, x1 = 0, z0 = 0, z1 = 0;
    Vector3 centre;
    float radius = 0;

    bool Contains(Vector3Par world, float grow = 0.0f) const
    {
        const Vector3 q = inverse.FastTransform(world);
        return q.X() >= x0 - grow && q.X() <= x1 + grow && q.Z() >= z0 - grow && q.Z() <= z1 + grow;
    }
    // distance from a road's edge (its box in model x is the road's width)
    float RoadDistance(Vector3Par world) const
    {
        const Vector3 q = inverse.FastTransform(world);
        const float dx = std::max(std::fabs(q.X() - (x0 + x1) * 0.5f) - (x1 - x0) * 0.5f, 0.0f);
        const float dz = std::max(std::max(z0 - q.Z(), q.Z() - z1), 0.0f);
        return std::sqrt(dx * dx + dz * dz);
    }
};

bool MakeFootprint(Object* object, Footprint& out)
{
    const LODShapeWithShadow* shape = object ? object->GetShape() : nullptr;
    if (!shape || shape->Max().X() <= shape->Min().X() || shape->Max().Z() <= shape->Min().Z())
        return false;
    out.object = object;
    out.inverse = object->GetInvTransform();
    out.x0 = shape->Min().X();
    out.x1 = shape->Max().X();
    out.z0 = shape->Min().Z();
    out.z1 = shape->Max().Z();
    out.centre = object->PositionModelToWorld(Vector3((out.x0 + out.x1) * 0.5f, 0.0f, (out.z0 + out.z1) * 0.5f));
    out.radius = 0.5f * std::sqrt(Square(out.x1 - out.x0) + Square(out.z1 - out.z0)) * object->Scale();
    return true;
}

// Footprints by the ground cells they touch.
class FootprintGrid
{
  public:
    explicit FootprintGrid(float cell) : _cell(cell) {}
    void Add(int index, Vector3Par centre, float radius)
    {
        const int ax = Cell(centre.X() - radius), bx = Cell(centre.X() + radius);
        const int az = Cell(centre.Z() - radius), bz = Cell(centre.Z() + radius);
        for (int x = ax; x <= bx; ++x)
            for (int z = az; z <= bz; ++z)
                _cells[Key(x, z)].push_back(index);
    }
    const std::vector<int>& At(Vector3Par p) const
    {
        static const std::vector<int> none;
        const auto it = _cells.find(Key(Cell(p.X()), Cell(p.Z())));
        return it == _cells.end() ? none : it->second;
    }
    // every footprint touching the cells within `radius` of p, once each
    std::vector<int> Near(Vector3Par p, float radius) const
    {
        std::vector<int> out;
        for (int x = Cell(p.X() - radius); x <= Cell(p.X() + radius); ++x)
            for (int z = Cell(p.Z() - radius); z <= Cell(p.Z() + radius); ++z)
                if (const auto it = _cells.find(Key(x, z)); it != _cells.end())
                    out.insert(out.end(), it->second.begin(), it->second.end());
        std::sort(out.begin(), out.end());
        out.erase(std::unique(out.begin(), out.end()), out.end());
        return out;
    }

  private:
    int Cell(float v) const { return static_cast<int>(std::floor(v / _cell)); }
    static int64_t Key(int x, int z) { return (static_cast<int64_t>(x) << 32) ^ static_cast<uint32_t>(z); }
    float _cell;
    std::unordered_map<int64_t, std::vector<int>> _cells;
};

// Points kept apart by `spacing` (one per set: the anchors of every owner).
class SpacingGrid
{
  public:
    explicit SpacingGrid(float spacing) : _spacing(std::max(spacing, 0.1f)) {}
    bool Clear(Vector3Par p) const
    {
        const int cx = Cell(p.X()), cz = Cell(p.Z());
        for (int x = cx - 1; x <= cx + 1; ++x)
            for (int z = cz - 1; z <= cz + 1; ++z)
            {
                const auto it = _cells.find(Key(x, z));
                if (it == _cells.end())
                    continue;
                for (const Vector3& q : it->second)
                    if (Square(q.X() - p.X()) + Square(q.Z() - p.Z()) < _spacing * _spacing)
                        return false;
            }
        return true;
    }
    void Add(Vector3Par p) { _cells[Key(Cell(p.X()), Cell(p.Z()))].push_back(p); }

  private:
    int Cell(float v) const { return static_cast<int>(std::floor(v / _spacing)); }
    static int64_t Key(int x, int z) { return (static_cast<int64_t>(x) << 32) ^ static_cast<uint32_t>(z); }
    float _spacing;
    std::unordered_map<int64_t, std::vector<Vector3>> _cells;
};

struct Rng
{
    uint32_t h;
    Rng(Vector3Par at, int set)
    {
        h = static_cast<uint32_t>(static_cast<int32_t>(std::floor(at.X()))) * 73856093u ^
            static_cast<uint32_t>(static_cast<int32_t>(std::floor(at.Z()))) * 19349663u ^
            static_cast<uint32_t>(set + 1) * 83492791u ^ 0x9e3779b9u;
        if (h == 0)
            h = 1;
        for (int i = 0; i < 4; ++i)
            Next();
    }
    float Next()
    {
        h ^= h << 13;
        h ^= h >> 17;
        h ^= h << 5;
        return static_cast<float>(h & 0xffffffu) / 16777216.0f;
    }
    float Range(float lo, float hi) { return lo + (hi - lo) * Next(); }
};

// A piece by weight: interior weight and edge weight blended by `edge` (0 interior .. 1 at the open side).
const ModelCache::ScatterPiece* Pick(const std::vector<ModelCache::ScatterPiece>& pieces, float edge, float roll)
{
    float total = 0.0f;
    for (const auto& p : pieces)
        total += std::max(p.weight * (1.0f - edge) + p.edgeWeight * edge, 0.0f);
    if (total <= 0.0f)
        return nullptr;
    float acc = 0.0f;
    const float pick = roll * total;
    for (const auto& p : pieces)
    {
        acc += std::max(p.weight * (1.0f - edge) + p.edgeWeight * edge, 0.0f);
        if (acc >= pick && acc > 0.0f)
            return &p;
    }
    return nullptr;
}

bool HasTag(const ModelCache::ScatterPiece& piece, const std::vector<std::string>& tags)
{
    for (const std::string& t : piece.tags)
        if (std::find(tags.begin(), tags.end(), t) != tags.end())
            return true;
    return false;
}
} // namespace

void Landscape::PlaceGroundScatter(const GroundScatterInput& input, int& newID)
{
    std::vector<Footprint> forest, roads;
    FootprintGrid forestGrid(32.0f), roadGrid(32.0f);
    for (Object* o : input.forest)
    {
        Footprint f;
        if (MakeFootprint(o, f))
        {
            forestGrid.Add(static_cast<int>(forest.size()), f.centre, f.radius);
            forest.push_back(f);
        }
    }
    for (Object* o : input.roads)
    {
        Footprint f;
        if (MakeFootprint(o, f))
        {
            roadGrid.Add(static_cast<int>(roads.size()), f.centre, f.radius);
            roads.push_back(f);
        }
    }
    const auto inForest = [&](Vector3Par p)
    {
        for (int i : forestGrid.At(p))
            if (forest[i].Contains(p))
                return true;
        return false;
    };
    const auto roadDistance = [&](Vector3Par p)
    {
        float d = 1e9f;
        for (int i : roadGrid.At(p))
            d = std::min(d, roads[i].RoadDistance(p));
        return d;
    };

    std::unordered_map<std::string, Ref<LODShapeWithShadow>> shapes;
    const auto shapeOf = [&](const std::string& model) -> LODShapeWithShadow*
    {
        auto it = shapes.find(model);
        if (it == shapes.end())
            it = shapes.emplace(model, Ref<LODShapeWithShadow>(Shapes.New(model.c_str(), false, true))).first;
        return it->second.GetRef();
    };

    int placed = 0, satellites = 0, skippedOwners = 0, onEdges = 0, byRoads = 0;
    bool logged = false;
    // places one piece; false when its spot is unusable (sea, no shape)
    const auto place = [&](const ModelCache::ScatterPiece& piece, Vector3Par at, float yaw, float scale) -> bool
    {
        float dX = 0.0f, dZ = 0.0f;
        const float ground = SurfaceY(at.X(), at.Z(), &dX, &dZ);
        if (ground < 0.5f) // (the sea and the shore line)
            return false;
        LODShapeWithShadow* shape = shapeOf(piece.model);
        if (!shape)
            return false;
        const Vector3 slope = Vector3(-dX, 1.0f, -dZ).Normalized();
        const Vector3 up = (VUp * (1.0f - piece.tilt) + slope * piece.tilt).Normalized();
        Vector3 dir(std::sin(yaw), 0.0f, std::cos(yaw));
        dir = (dir - up * (dir * up)).Normalized();
        Matrix4 transform = MIdentity;
        transform.SetDirectionAndUp(dir, up);
        transform.SetScale(scale);
        // the model's lowest point on the ground, `sink` below it (an MLOD piece loads centred on its box, so its
        // base is Min().Y() below the origin -- measured 2026-11-06)
        const Vector3 base(at.X(), ground, at.Z());
        transform.SetPosition(base - up * (piece.sink * scale) +
                              transform.Rotate(Vector3(0.0f, -shape->Min().Y(), 0.0f)));
        Object* made =
            ObjectCreateFromShape(newID, shape, piece.model.c_str(), transform, nullptr, nullptr, false, true, true);
        if (!made)
            return false;
        if (!logged)
        {
            logged = true;
            LOG_INFO(World,
                     "Ground scatter: first piece {} at {:.1f} {:.1f}: ground {:.2f}, box y {:.2f}..{:.2f}, "
                     "scale {:.2f}, origin y {:.2f}",
                     piece.model, at.X(), at.Z(), ground, shape->Min().Y(), shape->Max().Y(), scale,
                     made->Position().Y());
        }
        ++newID;
        ++placed;
        return true;
    };

    // one spacing grid per set (by its place in the owner's list and its name: Everon's two square models carry
    // the same sets)
    std::unordered_map<std::string, SpacingGrid> spacing;
    // the owners already scattered, by their centres
    FootprintGrid ownerGrid(25.0f);
    std::vector<Footprint> done;

    for (const auto& owner : input.owners)
    {
        Footprint fp;
        if (!MakeFootprint(owner.object, fp))
            continue;
        // a footprint whose centre lies inside one already scattered is its twin (Everon's _t1/_t2 pair)
        bool twin = false;
        for (int i : ownerGrid.Near(fp.centre, 1.0f))
            twin = twin || done[i].Contains(fp.centre);
        if (done.size() < 2)
            LOG_INFO(World,
                     "Ground scatter: owner {} footprint x {:.1f}..{:.1f} z {:.1f}..{:.1f}, centre {:.1f} {:.1f}{}",
                     done.size(), fp.x0, fp.x1, fp.z0, fp.z1, fp.centre.X(), fp.centre.Z(), twin ? " (twin)" : "");
        if (twin)
        {
            ++skippedOwners;
            continue;
        }
        ownerGrid.Add(static_cast<int>(done.size()), fp.centre, fp.radius);
        done.push_back(fp);

        const float w = fp.x1 - fp.x0, d = fp.z1 - fp.z0;
        for (size_t k = 0; k < owner.sets->size(); ++k)
        {
            const ModelCache::Scatter& set = (*owner.sets)[k];
            auto grid = spacing.try_emplace(std::to_string(k) + "/" + set.name, set.spacing).first;
            Rng rng(fp.centre, static_cast<int>(k));

            // one candidate spot: kept off roads, apart from the set's other anchors, its piece picked by how close
            // it is to open ground (`edge`), and its cluster laid round it
            const auto candidate = [&](Vector3Par at, float edge) -> bool
            {
                if (set.roadClear > 0.0f || set.roadBand > 0.0f)
                {
                    const float rd = roadDistance(at);
                    if (rd < set.roadClear)
                        return false;
                    if (set.roadBand > set.roadClear && rd < set.roadBand)
                        edge = std::max(edge, 1.0f - (rd - set.roadClear) / (set.roadBand - set.roadClear));
                }
                if (!grid->second.Clear(at))
                    return false;
                const ModelCache::ScatterPiece* piece = Pick(set.pieces, edge, rng.Next());
                if (!piece)
                    return false;
                const float yaw = rng.Range(0.0f, 6.2831853f);
                const float scale = rng.Range(piece->scaleMin, piece->scaleMax);
                if (!place(*piece, at, yaw, scale))
                    return false;
                grid->second.Add(at);
                // the cluster: satellites round the anchor, each its own piece, yaw and scale
                const int n =
                    piece->clusterMax > 0
                        ? piece->clusterMin + static_cast<int>(rng.Next() * (piece->clusterMax - piece->clusterMin + 1))
                        : 0;
                std::vector<const ModelCache::ScatterPiece*> pool;
                if (n > 0)
                    for (const auto& p : set.pieces)
                        if (HasTag(p, piece->clusterTags))
                            pool.push_back(&p);
                std::vector<Vector3> around;
                for (int j = 0, tries = 0; j < n && !pool.empty() && tries < n * 4; ++tries)
                {
                    const float a = rng.Range(0.0f, 6.2831853f);
                    const float r = rng.Range(piece->clusterRadiusMin, piece->clusterRadiusMax) * scale;
                    const Vector3 s(at.X() + std::cos(a) * r, 0.0f, at.Z() + std::sin(a) * r);
                    bool apart = true;
                    for (const Vector3& q : around)
                        apart = apart && Square(q.X() - s.X()) + Square(q.Z() - s.Z()) > 0.36f;
                    if (!apart || (set.roadClear > 0.0f && roadDistance(s) < set.roadClear))
                        continue;
                    // (a piece only ever met in clusters has no weight of its own: it counts once)
                    const auto satWeight = [](const ModelCache::ScatterPiece* p)
                    {
                        const float w = p->weight + p->edgeWeight;
                        return w > 0.0f ? w : 1.0f;
                    };
                    float total = 0.0f;
                    for (const auto* p : pool)
                        total += satWeight(p);
                    const float roll = rng.Next() * total;
                    const ModelCache::ScatterPiece* sat = pool.back();
                    float acc = 0.0f;
                    for (const auto* p : pool)
                        if ((acc += satWeight(p)) >= roll)
                        {
                            sat = p;
                            break;
                        }
                    if (place(*sat, s, rng.Range(0.0f, 6.2831853f), rng.Range(sat->scaleMin, sat->scaleMax)))
                    {
                        around.push_back(s);
                        ++satellites;
                        ++j;
                    }
                }
                return true;
            };

            // inside the footprint
            {
                const float x0 = fp.x0 + set.margin, x1 = fp.x1 - set.margin;
                const float z0 = fp.z0 + set.margin, z1 = fp.z1 - set.margin;
                if (x1 > x0 && z1 > z0)
                    for (int got = 0, tries = 0; got < set.count && tries < set.count * 12; ++tries)
                    {
                        const float lx = rng.Range(x0, x1), lz = rng.Range(z0, z1);
                        if (candidate(owner.object->PositionModelToWorld(Vector3(lx, 0.0f, lz)), 0.0f))
                            ++got;
                    }
            }
            // along the sides that border open ground: from `edgeBand` inside to `edgeOutside` outside
            if (set.edgeCount > 0)
                for (int side = 0; side < 4; ++side)
                {
                    const bool alongX = side >= 2; // sides 2/3 are the -z/+z ones, running along x
                    const float length = alongX ? w : d;
                    const int want = static_cast<int>(std::lround(set.edgeCount * length / 50.0f));
                    for (int got = 0, tries = 0; got < want && tries < want * 8; ++tries)
                    {
                        const float t = rng.Next();
                        const float depth = rng.Range(-set.edgeOutside, set.edgeBand); // < 0: outside the square
                        float lx, lz, px, pz;
                        if (alongX)
                        {
                            lx = fp.x0 + t * w;
                            px = lx;
                            const float sign = side == 2 ? -1.0f : 1.0f;
                            const float edgeZ = side == 2 ? fp.z0 : fp.z1;
                            lz = edgeZ - sign * depth;
                            pz = edgeZ + sign * 6.0f;
                        }
                        else
                        {
                            lz = fp.z0 + t * d;
                            pz = lz;
                            const float sign = side == 0 ? -1.0f : 1.0f;
                            const float edgeX = side == 0 ? fp.x0 : fp.x1;
                            lx = edgeX - sign * depth;
                            px = edgeX + sign * 6.0f;
                        }
                        // open ground just beyond the side here, and (outside the square) not some other forest
                        if (inForest(owner.object->PositionModelToWorld(Vector3(px, 0.0f, pz))))
                            continue;
                        const Vector3 at = owner.object->PositionModelToWorld(Vector3(lx, 0.0f, lz));
                        if (depth < 0.0f && inForest(at))
                            continue;
                        const float edge =
                            std::clamp(1.0f - std::max(depth, 0.0f) / std::max(set.edgeBand, 0.1f), 0.0f, 1.0f);
                        if (candidate(at, edge))
                        {
                            ++got;
                            ++onEdges;
                        }
                    }
                }
            // along the roads through the square, between `roadClear` and `roadBand` beyond their edge
            if (set.roadCount > 0 && set.roadBand > set.roadClear)
            {
                for (int i : roadGrid.Near(fp.centre, fp.radius))
                {
                    const Footprint& road = roads[i];
                    const float half = (road.x1 - road.x0) * 0.5f, cx = (road.x0 + road.x1) * 0.5f;
                    for (int got = 0, tries = 0; got < set.roadCount && tries < set.roadCount * 6; ++tries)
                    {
                        const float lz = rng.Range(road.z0, road.z1);
                        const float side = rng.Next() < 0.5f ? -1.0f : 1.0f;
                        const float off = half + rng.Range(set.roadClear, set.roadBand);
                        const Vector3 at = road.object->PositionModelToWorld(Vector3(cx + side * off, 0.0f, lz));
                        if (!fp.Contains(at))
                            continue;
                        if (candidate(at, 1.0f))
                        {
                            ++got;
                            ++byRoads;
                        }
                    }
                }
            }
        }
    }
    LOG_INFO(World,
             "Ground scatter: {} pieces ({} in clusters, {} at forest edges and clearings, {} by roads) on {} "
             "owners ({} twin footprints skipped), {} forest footprints, {} road segments",
             placed, satellites, onEdges, byRoads, done.size(), skippedOwners, forest.size(), roads.size());
}

} // namespace Poseidon
