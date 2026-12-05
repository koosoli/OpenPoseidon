#include "MeshletLod.hpp"

#include <clusterlod.h>
#include <meshoptimizer.h>

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstring>
#include <istream>
#include <map>
#include <ostream>
#include <stdexcept>
#include <unordered_map>

namespace Poseidon::MeshletLod
{
namespace
{
// Bitwise position key: the same rule meshoptimizer's own position remap uses (exact equality).
struct PositionKey
{
    uint32_t x, y, z;
    bool operator==(const PositionKey&) const = default;
};
struct PositionHash
{
    size_t operator()(const PositionKey& k) const
    {
        return (size_t(k.x) * 73856093u) ^ (size_t(k.y) * 19349663u) ^ (size_t(k.z) * 83492791u);
    }
};
PositionKey KeyOf(const std::array<float, 3>& p)
{
    PositionKey k;
    std::memcpy(&k.x, &p[0], 4);
    std::memcpy(&k.y, &p[1], 4);
    std::memcpy(&k.z, &p[2], 4);
    // +0 and -0 are one position
    if (p[0] == 0)
        k.x = 0;
    if (p[1] == 0)
        k.y = 0;
    if (p[2] == 0)
        k.z = 0;
    return k;
}

bool Finite(const Vertex& v)
{
    for (float f : v.position)
        if (!std::isfinite(f))
            return false;
    for (float f : v.normal)
        if (!std::isfinite(f))
            return false;
    for (float f : v.uv)
        if (!std::isfinite(f))
            return false;
    return true;
}

void Require(const InputMesh& mesh)
{
    if (mesh.indices.size() % 3)
        throw std::invalid_argument("index count is not a multiple of 3");
    if (mesh.triangleKeys.size() != mesh.indices.size() / 3)
        throw std::invalid_argument("one partition key per triangle is required");
    for (uint32_t i : mesh.indices)
        if (i >= mesh.vertices.size())
            throw std::invalid_argument("index out of range");
    for (const Vertex& v : mesh.vertices)
        if (!Finite(v))
            throw std::invalid_argument("non-finite vertex");
}

bool Degenerate(const InputMesh& mesh, size_t t)
{
    const uint32_t a = mesh.indices[t * 3], b = mesh.indices[t * 3 + 1], c = mesh.indices[t * 3 + 2];
    const auto& pa = mesh.vertices[a].position;
    const auto& pb = mesh.vertices[b].position;
    const auto& pc = mesh.vertices[c].position;
    if (KeyOf(pa) == KeyOf(pb) || KeyOf(pb) == KeyOf(pc) || KeyOf(pa) == KeyOf(pc))
        return true;
    const float ux = pb[0] - pa[0], uy = pb[1] - pa[1], uz = pb[2] - pa[2];
    const float vx = pc[0] - pa[0], vy = pc[1] - pa[1], vz = pc[2] - pa[2];
    const float cx = uy * vz - uz * vy, cy = uz * vx - ux * vz, cz = ux * vy - uy * vx;
    return cx * cx + cy * cy + cz * cz == 0;
}

// One partition's triangles over a compact local vertex buffer.
struct Partition
{
    uint32_t key = 0;
    std::vector<uint32_t> global; // local vertex -> input vertex
    std::vector<uint32_t> indices;
    std::vector<uint32_t> sourceTriangles;
    std::vector<unsigned char> locks;
};

// Splits the mesh by key and locks every vertex whose position another partition also uses.
std::vector<Partition> SplitPartitions(const InputMesh& mesh)
{
    std::unordered_map<PositionKey, uint32_t, PositionHash> owner; // position -> first key, or ~0 when shared
    std::map<uint32_t, size_t> byKey;
    std::vector<Partition> parts;
    for (size_t t = 0; t < mesh.triangleKeys.size(); ++t)
    {
        if (Degenerate(mesh, t))
            continue;
        const uint32_t key = mesh.triangleKeys[t];
        auto [it, inserted] = byKey.try_emplace(key, parts.size());
        if (inserted)
            parts.push_back(Partition{key});
        parts[it->second].sourceTriangles.push_back(uint32_t(t));
        for (int k = 0; k < 3; ++k)
        {
            auto [o, fresh] = owner.try_emplace(KeyOf(mesh.vertices[mesh.indices[t * 3 + k]].position), key);
            if (!fresh && o->second != key)
                o->second = ~0u;
        }
    }
    // Partitions in key order: deterministic output whatever the triangle order.
    std::sort(parts.begin(), parts.end(), [](const Partition& a, const Partition& b) { return a.key < b.key; });
    for (Partition& p : parts)
    {
        std::unordered_map<uint32_t, uint32_t> local;
        for (uint32_t t : p.sourceTriangles)
            for (int k = 0; k < 3; ++k)
            {
                const uint32_t g = mesh.indices[t * 3 + k];
                auto [it, fresh] = local.try_emplace(g, uint32_t(p.global.size()));
                if (fresh)
                {
                    p.global.push_back(g);
                    p.locks.push_back(owner[KeyOf(mesh.vertices[g].position)] == ~0u ? meshopt_SimplifyVertex_Lock : 0);
                }
                p.indices.push_back(it->second);
            }
    }
    return parts;
}

struct Streams
{
    std::vector<float> positions;  // 3 per vertex
    std::vector<float> attributes; // normal xyz, uv
};
Streams StreamsOf(const InputMesh& mesh, const Partition& p)
{
    Streams s;
    s.positions.reserve(p.global.size() * 3);
    s.attributes.reserve(p.global.size() * 5);
    for (uint32_t g : p.global)
    {
        const Vertex& v = mesh.vertices[g];
        s.positions.insert(s.positions.end(), v.position.begin(), v.position.end());
        s.attributes.insert(s.attributes.end(), v.normal.begin(), v.normal.end());
        s.attributes.insert(s.attributes.end(), v.uv.begin(), v.uv.end());
    }
    return s;
}

Bounds ToBounds(const clodBounds& b)
{
    return Bounds{{b.center[0], b.center[1], b.center[2]}, b.radius, b.error};
}

// Exact duplicates (same position, normal and UV) become one vertex; anything else is kept, so a
// UV or normal seam stays a seam. source[i] is the first input vertex of welded vertex i.
InputMesh Weld(const InputMesh& input, std::vector<uint32_t>& source)
{
    InputMesh mesh;
    mesh.triangleKeys = input.triangleKeys;
    std::vector<uint32_t> remap(input.vertices.size());
    const size_t unique = meshopt_generateVertexRemap(remap.data(), input.indices.data(), input.indices.size(),
                                                      input.vertices.data(), input.vertices.size(), sizeof(Vertex));
    mesh.vertices.resize(unique);
    source.assign(unique, ~0u);
    for (size_t i = 0; i < input.vertices.size(); ++i)
        if (remap[i] != ~0u && source[remap[i]] == ~0u)
        {
            source[remap[i]] = uint32_t(i);
            mesh.vertices[remap[i]] = input.vertices[i];
        }
    mesh.indices.resize(input.indices.size());
    meshopt_remapIndexBuffer(mesh.indices.data(), input.indices.data(), input.indices.size(), remap.data());
    return mesh;
}
} // namespace

namespace
{
// ---- area-keeping piece thinning (Options::thinPieces) ------------------------------------
using Vec3 = std::array<float, 3>;
struct Piece
{
    std::vector<uint32_t> idx; // three per triangle, into ClusterLod::vertices
    Vec3 centre{};
    uint32_t vertexCount = 0;
};
struct PieceCluster
{
    std::vector<Piece> pieces;
    int32_t refined = -1; // absolute group id
    Bounds lod;           // the producing group's simplified bounds; own sphere, error 0, at level 0
};

float Dist(const Vec3& a, const Vec3& b)
{
    const float x = a[0] - b[0], y = a[1] - b[1], z = a[2] - b[2];
    return std::sqrt(x * x + y * y + z * z);
}

double PieceArea(const std::vector<Vertex>& v, const Piece& p)
{
    double area = 0;
    for (size_t t = 0; t < p.idx.size(); t += 3)
    {
        const Vec3 &a = v[p.idx[t]].position, &b = v[p.idx[t + 1]].position, &c = v[p.idx[t + 2]].position;
        const double ux = b[0] - a[0], uy = b[1] - a[1], uz = b[2] - a[2];
        const double vx = c[0] - a[0], vy = c[1] - a[1], vz = c[2] - a[2];
        const double cx = uy * vz - uz * vy, cy = uz * vx - ux * vz, cz = ux * vy - uy * vx;
        area += 0.5 * std::sqrt(cx * cx + cy * cy + cz * cz);
    }
    return area;
}

void Finish(const std::vector<Vertex>& v, Piece& p)
{
    std::vector<uint32_t> u = p.idx;
    std::sort(u.begin(), u.end());
    u.erase(std::unique(u.begin(), u.end()), u.end());
    p.vertexCount = uint32_t(u.size());
    Vec3 c{};
    for (uint32_t i : u)
        for (int k = 0; k < 3; ++k)
            c[k] += v[i].position[k];
    for (int k = 0; k < 3; ++k)
        c[k] /= float(u.size());
    p.centre = c;
}

// Which pieces survive depends only on where they are, so a piece kept at one level is kept
// however the pieces are grouped, and its centre does not move when it grows.
uint64_t PlacementHash(const Vec3& p)
{
    uint64_t h = 0x9e3779b97f4a7c15ull;
    for (float f : p)
    {
        h ^= uint64_t(int64_t(std::llround(double(f) * 1000.0))) + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2);
        h ^= h >> 31;
        h *= 0xbf58476d1ce4e5b9ull;
        h ^= h >> 27;
    }
    return h;
}

uint64_t Morton(const Vec3& p, const Vec3& lo, const Vec3& extent)
{
    auto spread = [](uint64_t x)
    {
        x &= 0x1fffff;
        x = (x | x << 32) & 0x1f00000000ffffull;
        x = (x | x << 16) & 0x1f0000ff0000ffull;
        x = (x | x << 8) & 0x100f00f00f00f00full;
        x = (x | x << 4) & 0x10c30c30c30c30c3ull;
        x = (x | x << 2) & 0x1249249249249249ull;
        return x;
    };
    uint64_t m = 0;
    for (int k = 0; k < 3; ++k)
    {
        const float t = extent[k] > 0 ? (p[k] - lo[k]) / extent[k] : 0;
        m |= spread(uint64_t(std::clamp(t, 0.0f, 1.0f) * 2097151.0f)) << k;
    }
    return m;
}

// A sphere enclosing spheres (bounding-box centre; the radius always encloses). Error: the largest.
Bounds Enclose(const std::vector<Bounds>& spheres)
{
    Vec3 lo{FLT_MAX, FLT_MAX, FLT_MAX}, hi{-FLT_MAX, -FLT_MAX, -FLT_MAX};
    float error = 0;
    for (const Bounds& s : spheres)
    {
        for (int k = 0; k < 3; ++k)
        {
            lo[k] = std::min(lo[k], s.center[k] - s.radius);
            hi[k] = std::max(hi[k], s.center[k] + s.radius);
        }
        error = std::max(error, s.error);
    }
    Bounds b;
    for (int k = 0; k < 3; ++k)
        b.center[k] = 0.5f * (lo[k] + hi[k]);
    for (const Bounds& s : spheres)
        b.radius = std::max(b.radius, Dist(b.center, s.center) + s.radius);
    b.radius = b.radius * 1.0001f + 1e-5f;
    b.error = error;
    return b;
}

Bounds SphereOfPieces(const std::vector<Vertex>& v, const std::vector<Piece>& pieces)
{
    std::vector<Bounds> points;
    for (const Piece& p : pieces)
        for (uint32_t i : p.idx)
            points.push_back(Bounds{v[i].position, 0, 0});
    return Enclose(points);
}

// Pieces in spatial order, packed whole into clusters within the size limits; a piece over the
// limits is split into chunks of its own.
std::vector<PieceCluster> Pack(const std::vector<Vertex>& v, std::vector<Piece> pieces, const Options& o,
                               const Vec3& lo, const Vec3& extent)
{
    std::sort(pieces.begin(), pieces.end(), [&](const Piece& a, const Piece& b)
              { return Morton(a.centre, lo, extent) < Morton(b.centre, lo, extent); });
    std::vector<PieceCluster> out;
    PieceCluster cur;
    uint32_t tris = 0, verts = 0;
    auto flush = [&]
    {
        if (!cur.pieces.empty())
            out.push_back(std::move(cur));
        cur = PieceCluster{};
        tris = verts = 0;
    };
    const uint32_t chunk = std::max<uint32_t>(1, std::min(o.maxTriangles, o.maxVertices / 3));
    for (Piece& p : pieces)
    {
        const uint32_t pt = uint32_t(p.idx.size() / 3);
        if (pt > o.maxTriangles || p.vertexCount > o.maxVertices)
        {
            flush();
            for (uint32_t t = 0; t < pt; t += chunk)
            {
                Piece part;
                part.idx.assign(p.idx.begin() + t * 3, p.idx.begin() + std::min(pt, t + chunk) * 3);
                Finish(v, part);
                part.centre = p.centre; // the piece grows about its own centre
                cur.pieces.push_back(std::move(part));
                flush();
            }
            continue;
        }
        if (tris + pt > o.maxTriangles || verts + p.vertexCount > o.maxVertices)
            flush();
        tris += pt;
        verts += p.vertexCount;
        cur.pieces.push_back(std::move(p));
    }
    flush();
    return out;
}

// Separate pieces of one partition: connected components by shared position. Empty when the
// partition is not foliage-like (few pieces, large connected ones, or welded to another partition).
std::vector<Piece> FindPieces(const InputMesh& mesh, const Partition& part)
{
    std::vector<uint32_t> parent(part.global.size());
    for (size_t i = 0; i < parent.size(); ++i)
        parent[i] = uint32_t(i);
    auto root = [&](uint32_t x)
    {
        while (parent[x] != x)
            x = parent[x] = parent[parent[x]];
        return x;
    };
    std::unordered_map<PositionKey, uint32_t, PositionHash> first;
    for (size_t l = 0; l < part.global.size(); ++l)
    {
        if (part.locks[l])
            return {}; // a piece welded to another partition must keep its outline
        auto [it, fresh] = first.try_emplace(KeyOf(mesh.vertices[part.global[l]].position), uint32_t(l));
        if (!fresh)
            parent[root(uint32_t(l))] = root(it->second);
    }
    for (size_t t = 0; t < part.indices.size(); t += 3)
    {
        const uint32_t a = root(part.indices[t]);
        parent[root(part.indices[t + 1])] = a;
        parent[root(part.indices[t + 2])] = root(a);
    }
    std::unordered_map<uint32_t, uint32_t> pieceOf;
    std::vector<Piece> pieces;
    for (size_t t = 0; t < part.indices.size(); t += 3)
    {
        auto [it, fresh] = pieceOf.try_emplace(root(part.indices[t]), uint32_t(pieces.size()));
        if (fresh)
            pieces.emplace_back();
        for (int k = 0; k < 3; ++k)
            pieces[it->second].idx.push_back(part.global[part.indices[t + k]]);
    }
    const size_t tris = part.indices.size() / 3;
    if (pieces.size() < 32 || tris > pieces.size() * 32)
        return {};
    for (Piece& p : pieces)
        Finish(mesh.vertices, p);
    return pieces;
}

void EmitPieceCluster(ClusterLod& out, uint32_t partition, uint32_t group, const PieceCluster& pc)
{
    Cluster cl;
    cl.partition = partition;
    cl.group = group;
    cl.refined = pc.refined;
    cl.firstIndex = uint32_t(out.indices.size());
    uint32_t verts = 0;
    for (const Piece& p : pc.pieces)
    {
        out.indices.insert(out.indices.end(), p.idx.begin(), p.idx.end());
        verts += p.vertexCount;
    }
    cl.indexCount = uint32_t(out.indices.size()) - cl.firstIndex;
    cl.vertexCount = verts;
    const meshopt_Bounds b = meshopt_computeClusterBounds(out.indices.data() + cl.firstIndex, cl.indexCount,
                                                          out.vertices[0].position.data(), out.vertices.size(),
                                                          sizeof(Vertex));
    cl.bounds = Bounds{{b.center[0], b.center[1], b.center[2]}, b.radius, pc.lod.error};
    cl.coneAxis = {b.cone_axis[0], b.cone_axis[1], b.cone_axis[2]};
    cl.coneCutoff = b.cone_cutoff;
    cl.coneApex = {b.cone_apex[0], b.cone_apex[1], b.cone_apex[2]};
    out.clusters.push_back(cl);
}

uint32_t EmitPieceGroup(ClusterLod& out, uint32_t partition, int depth, const Bounds& simplified,
                        const PieceCluster* members, size_t count)
{
    const uint32_t id = uint32_t(out.groups.size());
    Group g;
    g.partition = partition;
    g.depth = depth;
    g.simplified = simplified;
    g.firstCluster = uint32_t(out.clusters.size());
    g.clusterCount = uint32_t(count);
    out.groups.push_back(g);
    for (size_t i = 0; i < count; ++i)
        EmitPieceCluster(out, partition, id, members[i]);
    return id;
}

// The DAG of a foliage partition: per level, groups of nearby clusters keep about half their
// pieces, grown so the group's leaf area stays; the error is the largest vertex displacement.
// Pieces never share an edge, so nothing can crack between groups.
void BuildPieceDag(ClusterLod& out, uint32_t partition, std::vector<Piece> pieces, const Options& o)
{
    Vec3 lo{FLT_MAX, FLT_MAX, FLT_MAX}, hi{-FLT_MAX, -FLT_MAX, -FLT_MAX};
    for (const Piece& p : pieces)
        for (int k = 0; k < 3; ++k)
        {
            lo[k] = std::min(lo[k], p.centre[k]);
            hi[k] = std::max(hi[k], p.centre[k]);
        }
    const Vec3 extent{hi[0] - lo[0], hi[1] - lo[1], hi[2] - lo[2]};
    std::vector<PieceCluster> level = Pack(out.vertices, std::move(pieces), o, lo, extent);
    for (PieceCluster& c : level)
        c.lod = SphereOfPieces(out.vertices, c.pieces);
    constexpr size_t kGroup = 8; // clusters per group: half the pieces refill about four
    for (int depth = 0;; ++depth)
    {
        std::sort(level.begin(), level.end(), [&](const PieceCluster& a, const PieceCluster& b)
                  { return Morton(a.lod.center, lo, extent) < Morton(b.lod.center, lo, extent); });
        const bool last = level.size() <= 1 || depth >= 24;
        std::vector<PieceCluster> next;
        for (size_t g = 0; g < level.size(); g += kGroup)
        {
            const size_t count = std::min(kGroup, level.size() - g);
            const PieceCluster* members = level.data() + g;
            std::vector<const Piece*> all;
            size_t tris = 0;
            for (size_t i = 0; i < count; ++i)
                for (const Piece& p : members[i].pieces)
                {
                    all.push_back(&p);
                    tris += p.idx.size() / 3;
                }
            if (last || all.size() < 2)
            {
                Bounds terminal{members[0].lod.center, 0, FLT_MAX};
                EmitPieceGroup(out, partition, depth, terminal, members, count);
                continue;
            }
            std::vector<std::pair<uint64_t, size_t>> order;
            for (size_t i = 0; i < all.size(); ++i)
                order.emplace_back(PlacementHash(all[i]->centre), i);
            std::sort(order.begin(), order.end());
            std::vector<size_t> kept;
            size_t keptTris = 0;
            double totalArea = 0, keptArea = 0;
            for (const Piece* p : all)
                totalArea += PieceArea(out.vertices, *p);
            for (const auto& [hash, i] : order)
            {
                if (keptTris * 2 >= tris)
                    break;
                kept.push_back(i);
                keptTris += all[i]->idx.size() / 3;
                keptArea += PieceArea(out.vertices, *all[i]);
            }
            const float scale = keptArea > 0 ? float(std::sqrt(totalArea / keptArea)) : 1.0f;
            float error = 0;
            std::vector<Piece> grown;
            for (size_t i : kept)
            {
                const Piece& p = *all[i];
                Piece q;
                std::unordered_map<uint32_t, uint32_t> moved;
                for (uint32_t vi : p.idx)
                {
                    auto [it, fresh] = moved.try_emplace(vi, uint32_t(out.vertices.size()));
                    if (fresh)
                    {
                        Vertex nv = out.vertices[vi];
                        for (int k = 0; k < 3; ++k)
                            nv.position[k] = p.centre[k] + (nv.position[k] - p.centre[k]) * scale;
                        error = std::max(error, Dist(nv.position, out.vertices[vi].position));
                        const uint32_t src = out.sourceVertex[vi];
                        out.vertices.push_back(nv);
                        out.sourceVertex.push_back(src);
                    }
                    q.idx.push_back(it->second);
                }
                q.centre = p.centre;
                q.vertexCount = p.vertexCount;
                grown.push_back(std::move(q));
            }
            std::vector<Bounds> spheres;
            for (size_t i = 0; i < count; ++i)
                spheres.push_back(members[i].lod);
            spheres.push_back(SphereOfPieces(out.vertices, grown));
            spheres.back().error = error;
            // The members' errors and the thinning's: a coarser level is never finer than its parts.
            const Bounds simplified = Enclose(spheres);
            const uint32_t id = EmitPieceGroup(out, partition, depth, simplified, members, count);
            for (PieceCluster& c : Pack(out.vertices, std::move(grown), o, lo, extent))
            {
                c.refined = int32_t(id);
                c.lod = simplified;
                next.push_back(std::move(c));
            }
        }
        if (next.empty())
            break;
        level = std::move(next);
    }
}
} // namespace

ClusterLod BuildClusterLod(const InputMesh& input, const Options& options)
{
    Require(input);
    if (options.maxTriangles < 4 || options.maxTriangles > 256 || options.maxVertices < 3 || options.maxVertices > 256)
        throw std::invalid_argument("cluster size out of range");

    std::vector<uint32_t> source;
    InputMesh unwelded;
    if (!options.weld)
    {
        unwelded = input;
        source.resize(input.vertices.size());
        for (size_t i = 0; i < source.size(); ++i)
            source[i] = uint32_t(i);
    }
    const InputMesh mesh = options.weld ? Weld(input, source) : std::move(unwelded);

    ClusterLod out;
    out.vertices = mesh.vertices;
    out.sourceVertex = source;

    clodConfig config = clodDefaultConfig(options.maxTriangles);
    config.max_vertices = options.maxVertices;
    // Seam-preserving simplification unless the caller asks for permissive (UV seams protected).
    // Sloppy simplification ignores topology and is never used for authored material/UV layouts.
    config.simplify_permissive = options.permissive;
    config.simplify_fallback_permissive = false;
    config.simplify_fallback_sloppy = options.sloppyFallback;
    config.optimize_bounds = true;

    const float weights[5] = {options.normalWeight, options.normalWeight, options.normalWeight, options.uvWeight,
                              options.uvWeight};
    for (Partition& part : SplitPartitions(mesh))
    {
        const uint32_t partition = uint32_t(out.partitionKeys.size());
        out.partitionKeys.push_back(part.key);
        const bool solid =
            std::find(options.solidKeys.begin(), options.solidKeys.end(), part.key) != options.solidKeys.end();
        if (options.thinPieces && !solid)
        {
            std::vector<Piece> pieces = FindPieces(mesh, part);
            if (!pieces.empty())
            {
                BuildPieceDag(out, partition, std::move(pieces), options);
                continue;
            }
        }
        const Streams s = StreamsOf(mesh, part);
        clodMesh cm{};
        cm.indices = part.indices.data();
        cm.index_count = part.indices.size();
        cm.vertex_count = part.global.size();
        cm.vertex_positions = s.positions.data();
        cm.vertex_positions_stride = sizeof(float) * 3;
        cm.vertex_attributes = s.attributes.data();
        cm.vertex_attributes_stride = sizeof(float) * 5;
        cm.vertex_lock = part.locks.data();
        cm.attribute_weights = weights;
        cm.attribute_count = 5;
        cm.attribute_protect_mask = options.permissive ? (1u << 3) | (1u << 4) : 0; // the UV pair
        const uint32_t groupBase = uint32_t(out.groups.size());
        clodConfig partConfig = config;
        if (solid)
        {
            partConfig.simplify_fallback_sloppy = false;
            partConfig.simplify_fallback_permissive = options.sloppyFallback;
        }
        clodBuild(partConfig, cm,
                  [&](clodGroup group, const clodCluster* clusters, size_t count) -> int
                  {
                      const uint32_t id = uint32_t(out.groups.size());
                      Group g;
                      g.partition = partition;
                      g.depth = group.depth;
                      g.simplified = ToBounds(group.simplified);
                      g.firstCluster = uint32_t(out.clusters.size());
                      g.clusterCount = uint32_t(count);
                      out.groups.push_back(g);
                      for (size_t i = 0; i < count; ++i)
                      {
                          const clodCluster& c = clusters[i];
                          Cluster cl;
                          cl.partition = partition;
                          cl.group = id;
                          cl.refined = c.refined < 0 ? -1 : int32_t(groupBase) + c.refined;
                          cl.firstIndex = uint32_t(out.indices.size());
                          cl.indexCount = uint32_t(c.index_count);
                          cl.vertexCount = uint32_t(c.vertex_count);
                          for (size_t k = 0; k < c.index_count; ++k)
                              out.indices.push_back(part.global[c.indices[k]]);
                          // Own bounds and normal cone of the cluster's triangles; clodCluster::bounds
                          // is the culling sphere too, but carries no cone.
                          const meshopt_Bounds b =
                              meshopt_computeClusterBounds(c.indices, c.index_count, s.positions.data(),
                                                           part.global.size(), sizeof(float) * 3);
                          cl.bounds = Bounds{{b.center[0], b.center[1], b.center[2]}, b.radius, c.bounds.error};
                          cl.coneAxis = {b.cone_axis[0], b.cone_axis[1], b.cone_axis[2]};
                          cl.coneCutoff = b.cone_cutoff;
                          cl.coneApex = {b.cone_apex[0], b.cone_apex[1], b.cone_apex[2]};
                          out.clusters.push_back(cl);
                      }
                      return int(id - groupBase);
                  });
    }
    return out;
}

std::vector<uint32_t> SelectCut(const ClusterLod& lod, float threshold)
{
    std::vector<uint32_t> cut;
    for (uint32_t i = 0; i < lod.clusters.size(); ++i)
    {
        const Cluster& c = lod.clusters[i];
        if (lod.groups[c.group].simplified.error > threshold &&
            (c.refined < 0 || lod.groups[c.refined].simplified.error <= threshold))
            cut.push_back(i);
    }
    return cut;
}

std::vector<uint32_t> CutIndices(const ClusterLod& lod, const std::vector<uint32_t>& cut)
{
    std::vector<uint32_t> indices;
    for (uint32_t i : cut)
    {
        const Cluster& c = lod.clusters[i];
        indices.insert(indices.end(), lod.indices.begin() + c.firstIndex, lod.indices.begin() + c.firstIndex + c.indexCount);
    }
    return indices;
}

std::vector<Level> BuildLodChain(const InputMesh& input, const std::vector<LevelRequest>& levels, const Options& options)
{
    Require(input);
    std::vector<uint32_t> source;
    const InputMesh mesh = Weld(input, source);
    const std::vector<Partition> parts = SplitPartitions(mesh);
    std::vector<Streams> streams;
    for (const Partition& p : parts)
        streams.push_back(StreamsOf(mesh, p));
    const float weights[5] = {options.normalWeight, options.normalWeight, options.normalWeight, options.uvWeight,
                              options.uvWeight};
    // Per partition: vertices on a UV seam (same position, different UV) for permissive levels.
    std::vector<std::vector<unsigned char>> protectedLocks;
    for (const Partition& p : parts)
    {
        std::unordered_map<PositionKey, std::array<float, 2>, PositionHash> firstUv;
        std::unordered_map<PositionKey, bool, PositionHash> seam;
        for (uint32_t g : p.global)
        {
            const Vertex& v = mesh.vertices[g];
            auto [it, fresh] = firstUv.try_emplace(KeyOf(v.position), v.uv);
            if (!fresh && it->second != v.uv)
                seam[KeyOf(v.position)] = true;
        }
        std::vector<unsigned char> locks = p.locks;
        for (size_t i = 0; i < p.global.size(); ++i)
            if (seam.count(KeyOf(mesh.vertices[p.global[i]].position)))
                locks[i] |= meshopt_SimplifyVertex_Protect;
        protectedLocks.push_back(std::move(locks));
    }
    std::vector<Level> out;
    for (const LevelRequest& request : levels)
    {
        if (!(request.ratio > 0 && request.ratio <= 1) || !(request.maxError >= 0))
            throw std::invalid_argument("bad level request");
        Level level;
        for (size_t pi = 0; pi < parts.size(); ++pi)
        {
            const Partition& p = parts[pi];
            const Streams& s = streams[pi];
            // Every level is simplified from the source, not from the previous level: errors do
            // not compound, and each level's error is what the request capped.
            const size_t target = std::max<size_t>(3, size_t(double(p.indices.size() / 3) * request.ratio) * 3);
            std::vector<uint32_t> result(p.indices.size());
            float error = 0;
            const unsigned flags = meshopt_SimplifyErrorAbsolute | (request.prune ? meshopt_SimplifyPrune : 0) |
                                   (request.permissive ? meshopt_SimplifyPermissive : 0);
            const size_t n = meshopt_simplifyWithAttributes(
                result.data(), p.indices.data(), p.indices.size(), s.positions.data(), p.global.size(),
                sizeof(float) * 3, s.attributes.data(), sizeof(float) * 5, weights, 5,
                (request.permissive ? protectedLocks[pi] : p.locks).data(), target,
                request.maxError, flags, &error);
            level.error = std::max(level.error, error);
            for (size_t k = 0; k < n; ++k)
                level.indices.push_back(source[p.global[result[k]]]);
            level.triangleKeys.insert(level.triangleKeys.end(), n / 3, p.key);
        }
        out.push_back(std::move(level));
    }
    return out;
}

// ---- sidecar -------------------------------------------------------------------------------
namespace
{
constexpr char Magic[4] = {'O', 'P', 'C', 'L'};
constexpr char Revision[] = "9e1f07b159d3cb777f1c67ed31fc11fd117986f4"; // thirdparty/meshoptimizer-clod/PIN.json

template <class T> void Put(std::ostream& out, T v)
{
    static_assert(sizeof(T) == 4);
    out.write(reinterpret_cast<const char*>(&v), 4); // little-endian hosts only (x64)
}
template <class T> T Get(std::istream& in)
{
    T v{};
    in.read(reinterpret_cast<char*>(&v), 4);
    if (!in)
        throw std::runtime_error("meshlet sidecar truncated");
    return v;
}
void PutBounds(std::ostream& out, const Bounds& b)
{
    for (float f : b.center)
        Put(out, f);
    Put(out, b.radius);
    Put(out, b.error);
}
Bounds GetBounds(std::istream& in)
{
    Bounds b;
    for (float& f : b.center)
        f = Get<float>(in);
    b.radius = Get<float>(in);
    b.error = Get<float>(in);
    return b;
}
uint32_t Count(std::istream& in, uint32_t limit)
{
    const uint32_t n = Get<uint32_t>(in);
    if (n > limit)
        throw std::runtime_error("meshlet sidecar count out of range");
    return n;
}
} // namespace

void WriteSidecar(std::ostream& out, const std::vector<SidecarLod>& lods)
{
    out.write(Magic, 4);
    Put(out, SidecarVersion);
    Put(out, uint32_t(lods.size()));
    Put(out, uint32_t(0)); // flags, reserved
    char revision[40] = {};
    std::memcpy(revision, Revision, std::min(sizeof(revision), sizeof(Revision) - 1));
    out.write(revision, sizeof(revision));
    for (const SidecarLod& s : lods)
    {
        const ClusterLod& l = s.lod;
        Put(out, s.resolution);
        Put(out, uint32_t(l.vertices.size()));
        Put(out, uint32_t(l.indices.size()));
        Put(out, uint32_t(l.partitionKeys.size()));
        Put(out, uint32_t(l.groups.size()));
        Put(out, uint32_t(l.clusters.size()));
        for (size_t i = 0; i < l.vertices.size(); ++i)
        {
            const Vertex& v = l.vertices[i];
            for (float f : v.position)
                Put(out, f);
            for (float f : v.normal)
                Put(out, f);
            for (float f : v.uv)
                Put(out, f);
            Put(out, l.sourceVertex[i]);
        }
        for (uint32_t i : l.indices)
            Put(out, i);
        for (uint32_t k : l.partitionKeys)
            Put(out, k);
        for (const Group& g : l.groups)
        {
            Put(out, g.partition);
            Put(out, g.depth);
            PutBounds(out, g.simplified);
            Put(out, g.firstCluster);
            Put(out, g.clusterCount);
        }
        for (const Cluster& c : l.clusters)
        {
            Put(out, c.partition);
            Put(out, c.group);
            Put(out, c.refined);
            PutBounds(out, c.bounds);
            for (float f : c.coneAxis)
                Put(out, f);
            Put(out, c.coneCutoff);
            for (float f : c.coneApex)
                Put(out, f);
            Put(out, c.firstIndex);
            Put(out, c.indexCount);
            Put(out, c.vertexCount);
        }
    }
}

std::vector<SidecarLod> ReadSidecar(std::istream& in)
{
    char magic[4] = {};
    in.read(magic, 4);
    if (!in || std::memcmp(magic, Magic, 4) != 0)
        throw std::runtime_error("not a meshlet sidecar");
    if (Get<uint32_t>(in) != SidecarVersion)
        throw std::runtime_error("unsupported meshlet sidecar version");
    const uint32_t lodCount = Count(in, 64);
    Get<uint32_t>(in);
    char revision[40];
    in.read(revision, sizeof(revision));
    if (!in)
        throw std::runtime_error("meshlet sidecar truncated");
    std::vector<SidecarLod> lods(lodCount);
    constexpr uint32_t Limit = 64u << 20;
    for (SidecarLod& s : lods)
    {
        ClusterLod& l = s.lod;
        s.resolution = Get<float>(in);
        l.vertices.resize(Count(in, Limit));
        l.sourceVertex.resize(l.vertices.size());
        l.indices.resize(Count(in, Limit));
        l.partitionKeys.resize(Count(in, Limit));
        l.groups.resize(Count(in, Limit));
        l.clusters.resize(Count(in, Limit));
        for (size_t i = 0; i < l.vertices.size(); ++i)
        {
            Vertex& v = l.vertices[i];
            for (float& f : v.position)
                f = Get<float>(in);
            for (float& f : v.normal)
                f = Get<float>(in);
            for (float& f : v.uv)
                f = Get<float>(in);
            l.sourceVertex[i] = Get<uint32_t>(in);
        }
        for (uint32_t& i : l.indices)
            i = Get<uint32_t>(in);
        for (uint32_t& k : l.partitionKeys)
            k = Get<uint32_t>(in);
        for (Group& g : l.groups)
        {
            g.partition = Get<uint32_t>(in);
            g.depth = Get<int32_t>(in);
            g.simplified = GetBounds(in);
            g.firstCluster = Get<uint32_t>(in);
            g.clusterCount = Get<uint32_t>(in);
        }
        for (Cluster& c : l.clusters)
        {
            c.partition = Get<uint32_t>(in);
            c.group = Get<uint32_t>(in);
            c.refined = Get<int32_t>(in);
            c.bounds = GetBounds(in);
            for (float& f : c.coneAxis)
                f = Get<float>(in);
            c.coneCutoff = Get<float>(in);
            for (float& f : c.coneApex)
                f = Get<float>(in);
            c.firstIndex = Get<uint32_t>(in);
            c.indexCount = Get<uint32_t>(in);
            c.vertexCount = Get<uint32_t>(in);
        }
        const Check check = Validate(l);
        if (!check.ok)
            throw std::runtime_error("meshlet sidecar inconsistent: " + check.failure);
    }
    return lods;
}

Check Validate(const ClusterLod& lod)
{
    auto fail = [](std::string why) { return Check{false, std::move(why)}; };
    if (lod.sourceVertex.size() != lod.vertices.size())
        return fail("source vertex table size");
    uint32_t expected = 0;
    for (uint32_t gi = 0; gi < lod.groups.size(); ++gi)
    {
        const Group& g = lod.groups[gi];
        if (g.partition >= lod.partitionKeys.size())
            return fail("group partition out of range");
        if (g.firstCluster != expected || g.clusterCount == 0 || g.firstCluster + g.clusterCount > lod.clusters.size())
            return fail("group cluster range");
        expected += g.clusterCount;
    }
    if (expected != lod.clusters.size())
        return fail("clusters outside every group");
    for (uint32_t ci = 0; ci < lod.clusters.size(); ++ci)
    {
        const Cluster& c = lod.clusters[ci];
        if (c.group >= lod.groups.size() || lod.groups[c.group].partition != c.partition)
            return fail("cluster " + std::to_string(ci) + " crosses a partition");
        if (c.refined >= 0)
        {
            if (uint32_t(c.refined) >= c.group)
                return fail("refined group is not older than its replacement");
            const Group& from = lod.groups[c.refined];
            if (from.partition != c.partition)
                return fail("simplification crossed a partition");
            // Monotonic error up the DAG: a group's replacement is never more exact than it.
            if (lod.groups[c.group].simplified.error < from.simplified.error)
                return fail("error decreases from group " + std::to_string(c.refined) + " to " + std::to_string(c.group));
        }
        if (c.indexCount == 0 || c.indexCount % 3 || uint64_t(c.firstIndex) + c.indexCount > lod.indices.size())
            return fail("cluster index range");
        const float slack = c.bounds.radius * 1e-4f + 1e-4f;
        for (uint32_t k = c.firstIndex; k < c.firstIndex + c.indexCount; ++k)
        {
            const uint32_t v = lod.indices[k];
            if (v >= lod.vertices.size())
                return fail("cluster index out of range");
            const auto& p = lod.vertices[v].position;
            const float dx = p[0] - c.bounds.center[0], dy = p[1] - c.bounds.center[1], dz = p[2] - c.bounds.center[2];
            if (std::sqrt(dx * dx + dy * dy + dz * dz) > c.bounds.radius + slack)
                return fail("cluster " + std::to_string(ci) + " bounds miss a vertex");
        }
    }
    return {};
}
} // namespace Poseidon::MeshletLod
