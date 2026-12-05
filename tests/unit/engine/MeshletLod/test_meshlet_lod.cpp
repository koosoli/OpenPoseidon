// MESHLET stage 1: the invariants the cluster-LOD builder and the auto-LOD chain promise.
#include <MeshletLod.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cfloat>
#include <cmath>
#include <cstring>
#include <map>
#include <set>
#include <sstream>

using namespace Poseidon::MeshletLod;

namespace
{
constexpr float kPi = 3.14159265358979f;
}
namespace
{
// A lat-long sphere with a real UV seam (the u=0 and u=1 columns are separate vertices at one
// position) and per-column pole vertices: a closed surface whose vertex buffer is NOT closed, the
// way every exported model is. key(position) decides each triangle's partition.
template <class KeyOf> InputMesh Sphere(int rings, int columns, KeyOf key)
{
    InputMesh m;
    auto at = [&](int r, int c) -> uint32_t { return uint32_t(r * (columns + 1) + c); };
    for (int r = 0; r <= rings; ++r)
        for (int c = 0; c <= columns; ++c)
        {
            const float theta = kPi * float(r) / float(rings);
            const float phi = 2.0f * kPi * float(c % columns) / float(columns);
            Vertex v;
            v.position = {std::sin(theta) * std::cos(phi), std::cos(theta), std::sin(theta) * std::sin(phi)};
            if (r == 0 || r == rings)
                v.position = {0.0f, r == 0 ? 1.0f : -1.0f, 0.0f};
            v.normal = v.position;
            v.uv = {float(c) / float(columns), float(r) / float(rings)};
            m.vertices.push_back(v);
        }
    auto tri = [&](uint32_t a, uint32_t b, uint32_t c)
    {
        m.indices.insert(m.indices.end(), {a, b, c});
        const auto& pa = m.vertices[a].position;
        const auto& pb = m.vertices[b].position;
        const auto& pc = m.vertices[c].position;
        m.triangleKeys.push_back(key((pa[0] + pb[0] + pc[0]) / 3, (pa[1] + pb[1] + pc[1]) / 3, (pa[2] + pb[2] + pc[2]) / 3));
    };
    for (int r = 0; r < rings; ++r)
        for (int c = 0; c < columns; ++c)
        {
            if (r != 0)
                tri(at(r, c), at(r, c + 1), at(r + 1, c));
            if (r != rings - 1)
                tri(at(r, c + 1), at(r + 1, c + 1), at(r + 1, c));
        }
    return m;
}

using P = std::array<float, 3>;

// Watertight over welded positions: every edge is shared by exactly two triangles, once in each
// direction. Any crack -- at a cluster group border, at a partition border, at a UV seam --
// leaves an edge with a count of one.
bool Watertight(const std::vector<Vertex>& vertices, const std::vector<uint32_t>& indices, std::string& why)
{
    std::map<P, uint32_t> weld;
    auto id = [&](uint32_t v) { return weld.try_emplace(vertices[v].position, uint32_t(weld.size())).first->second; };
    std::map<std::pair<uint32_t, uint32_t>, int> directed;
    for (size_t i = 0; i < indices.size(); i += 3)
        for (int e = 0; e < 3; ++e)
            ++directed[{id(indices[i + e]), id(indices[i + (e + 1) % 3])}];
    for (const auto& [edge, n] : directed)
        if (n != 1 || directed.count({edge.second, edge.first}) == 0 || directed.at({edge.second, edge.first}) != 1)
        {
            why = "edge " + std::to_string(edge.first) + "-" + std::to_string(edge.second) + " used " + std::to_string(n) +
                  " times, reverse " + std::to_string(directed.count({edge.second, edge.first}));
            return false;
        }
    return !indices.empty();
}

// Positions where two partitions meet in the source.
std::set<P> BorderPositions(const InputMesh& m)
{
    std::map<P, std::set<uint32_t>> keys;
    for (size_t t = 0; t < m.triangleKeys.size(); ++t)
        for (int k = 0; k < 3; ++k)
            keys[m.vertices[m.indices[t * 3 + k]].position].insert(m.triangleKeys[t]);
    std::set<P> border;
    for (const auto& [p, k] : keys)
        if (k.size() > 1)
            border.insert(p);
    return border;
}

// A triangle by its corner positions, rotated to start at the smallest: cluster optimisation may
// rotate a triangle's corners (winding kept), so that is the same triangle.
std::array<P, 3> TriangleKey(const P& a, const P& b, const P& c)
{
    return std::min({std::array<P, 3>{a, b, c}, std::array<P, 3>{b, c, a}, std::array<P, 3>{c, a, b}});
}

uint32_t Banded(float, float y, float z)
{
    // three partitions: a "hull" (below), a "turret" band and a cap with a second material
    if (y > 0.6f)
        return 2;
    if (y > 0.1f && z > 0)
        return 1;
    return 0;
}
} // namespace

TEST_CASE("cluster LOD of one closed partition: leaves are the source, every cut is watertight", "[meshlet]")
{
    const InputMesh m = Sphere(48, 96, [](float, float, float) { return 0u; });
    const ClusterLod lod = BuildClusterLod(m);
    REQUIRE(Validate(lod).ok);
    REQUIRE(lod.partitionKeys.size() == 1);

    size_t leaves = 0;
    for (const Cluster& c : lod.clusters)
    {
        CHECK(c.indexCount / 3 <= 64);
        CHECK(c.vertexCount <= 64);
        if (c.refined < 0)
            leaves += c.indexCount / 3;
    }
    CHECK(leaves == m.triangleKeys.size());

    size_t previous = SIZE_MAX;
    for (float threshold : {0.0f, 0.001f, 0.004f, 0.016f, 0.064f, 0.25f, 1.0f})
    {
        const std::vector<uint32_t> indices = CutIndices(lod, SelectCut(lod, threshold));
        std::string why;
        INFO("threshold " << threshold << ": " << why);
        CHECK(Watertight(lod.vertices, indices, why));
        CHECK(indices.size() / 3 <= previous);
        previous = indices.size() / 3;
    }
    CHECK(previous < m.triangleKeys.size() / 4);
}

TEST_CASE("cluster LOD without the builder's weld addresses the caller's vertices (CLUSTER-LOD)", "[meshlet]")
{
    // The renderer welds by its full vertex (UV1, tangent frame) and turns the builder's own
    // (position, normal, UV) weld off: cluster indices must then be the caller's vertex ids.
    const InputMesh m = Sphere(48, 96, Banded);
    Options o;
    o.weld = false;
    o.maxTriangles = 128;
    o.maxVertices = 128;
    const ClusterLod lod = BuildClusterLod(m, o);
    REQUIRE(Validate(lod).ok);
    REQUIRE(lod.vertices.size() == m.vertices.size());
    for (size_t i = 0; i < lod.sourceVertex.size(); ++i)
        CHECK(lod.sourceVertex[i] == i);
    size_t leaves = 0;
    for (const Cluster& c : lod.clusters)
    {
        CHECK(c.indexCount / 3 <= 128);
        if (c.refined < 0)
            leaves += c.indexCount / 3;
    }
    CHECK(leaves == m.triangleKeys.size());
    size_t previous = SIZE_MAX;
    for (float threshold : {0.0f, 0.004f, 0.064f, 1.0f})
    {
        const std::vector<uint32_t> indices = CutIndices(lod, SelectCut(lod, threshold));
        std::string why;
        INFO("threshold " << threshold << ": " << why);
        CHECK(Watertight(lod.vertices, indices, why));
        CHECK(indices.size() / 3 <= previous);
        previous = indices.size() / 3;
    }
    CHECK(previous < m.triangleKeys.size() / 2);
}

TEST_CASE("cluster LOD keeps selections apart and their borders crack free", "[meshlet]")
{
    const InputMesh m = Sphere(48, 96, Banded);
    const ClusterLod lod = BuildClusterLod(m);
    const Check check = Validate(lod);
    INFO(check.failure);
    REQUIRE(check.ok);
    REQUIRE(lod.partitionKeys.size() == 3);

    // Every cluster's triangles are its partition's triangles, judged against the SOURCE keys.
    std::map<std::array<P, 3>, uint32_t> sourceKey;
    for (size_t t = 0; t < m.triangleKeys.size(); ++t)
    {
        const auto k = TriangleKey(m.vertices[m.indices[t * 3]].position, m.vertices[m.indices[t * 3 + 1]].position,
                                   m.vertices[m.indices[t * 3 + 2]].position);
        sourceKey[k] = m.triangleKeys[t];
    }
    for (const Cluster& c : lod.clusters)
        if (c.refined < 0)
            for (uint32_t i = c.firstIndex; i < c.firstIndex + c.indexCount; i += 3)
            {
                const auto k = TriangleKey(lod.vertices[lod.indices[i]].position,
                                           lod.vertices[lod.indices[i + 1]].position,
                                           lod.vertices[lod.indices[i + 2]].position);
                REQUIRE(sourceKey.count(k));
                CHECK(lod.partitionKeys[c.partition] == sourceKey[k]);
            }

    const std::set<P> border = BorderPositions(m);
    REQUIRE(!border.empty());
    for (float threshold : {0.0f, 0.004f, 0.03f, 0.2f, 1.0f})
    {
        const std::vector<uint32_t> indices = CutIndices(lod, SelectCut(lod, threshold));
        std::string why;
        INFO("threshold " << threshold << ": " << why);
        CHECK(Watertight(lod.vertices, indices, why));
        // The partition border keeps every original vertex: an animated part's edge never moves.
        std::set<P> kept;
        for (uint32_t v : indices)
            kept.insert(lod.vertices[v].position);
        for (const P& p : border)
            CHECK(kept.count(p));
    }
}

TEST_CASE("cluster bounds contain their geometry and error never falls up the DAG", "[meshlet]")
{
    const ClusterLod lod = BuildClusterLod(Sphere(40, 80, Banded));
    for (const Cluster& c : lod.clusters)
    {
        for (uint32_t i = c.firstIndex; i < c.firstIndex + c.indexCount; ++i)
        {
            const P& p = lod.vertices[lod.indices[i]].position;
            const float d = std::sqrt((p[0] - c.bounds.center[0]) * (p[0] - c.bounds.center[0]) +
                                      (p[1] - c.bounds.center[1]) * (p[1] - c.bounds.center[1]) +
                                      (p[2] - c.bounds.center[2]) * (p[2] - c.bounds.center[2]));
            CHECK(d <= c.bounds.radius * 1.0001f + 1e-4f);
        }
        if (c.refined >= 0)
            CHECK(lod.groups[c.group].simplified.error >= lod.groups[c.refined].simplified.error);
        // a sphere patch faces outwards: its cone must not claim to be visible from inside only
        CHECK(c.coneCutoff <= 1.0f);
    }
    // Terminal groups are roots at every threshold.
    bool terminal = false;
    for (const Group& g : lod.groups)
        terminal |= g.simplified.error == FLT_MAX;
    CHECK(terminal);
}

TEST_CASE("sidecar round trip is exact and refuses a damaged file", "[meshlet]")
{
    SidecarLod s{1.5f, BuildClusterLod(Sphere(24, 48, Banded))};
    std::stringstream file;
    WriteSidecar(file, {s});
    const std::string bytes = file.str();
    std::stringstream in(bytes);
    const std::vector<SidecarLod> back = ReadSidecar(in);
    REQUIRE(back.size() == 1);
    CHECK(back[0].resolution == 1.5f);
    const ClusterLod& a = s.lod;
    const ClusterLod& b = back[0].lod;
    CHECK(b.indices == a.indices);
    CHECK(b.partitionKeys == a.partitionKeys);
    CHECK(b.sourceVertex == a.sourceVertex);
    REQUIRE(b.clusters.size() == a.clusters.size());
    REQUIRE(b.groups.size() == a.groups.size());
    CHECK(std::memcmp(b.vertices.data(), a.vertices.data(), a.vertices.size() * sizeof(Vertex)) == 0);
    for (size_t i = 0; i < a.clusters.size(); ++i)
    {
        CHECK(b.clusters[i].refined == a.clusters[i].refined);
        CHECK(b.clusters[i].bounds.radius == a.clusters[i].bounds.radius);
        CHECK(b.clusters[i].coneApex == a.clusters[i].coneApex);
    }

    std::stringstream truncated(bytes.substr(0, bytes.size() - 7));
    CHECK_THROWS(ReadSidecar(truncated));
    std::string wrong = bytes;
    wrong[0] = 'X';
    std::stringstream bad(wrong);
    CHECK_THROWS(ReadSidecar(bad));
}

TEST_CASE("automatic LOD chain reduces, keeps partitions and borders, stays closed", "[meshlet]")
{
    const InputMesh m = Sphere(64, 128, Banded);
    const std::vector<Level> chain = BuildLodChain(m, {{0.4f, 0.02f, true}, {0.1f, 0.1f, true}});
    REQUIRE(chain.size() == 2);
    const std::set<P> border = BorderPositions(m);
    size_t previous = m.triangleKeys.size();
    for (const Level& level : chain)
    {
        CHECK(level.triangleKeys.size() < previous);
        previous = level.triangleKeys.size();
        CHECK(level.indices.size() == level.triangleKeys.size() * 3);
        std::string why;
        INFO(why);
        CHECK(Watertight(m.vertices, level.indices, why));
        std::set<uint32_t> keys(level.triangleKeys.begin(), level.triangleKeys.end());
        CHECK(keys == std::set<uint32_t>{0, 1, 2});
        std::set<P> kept;
        for (uint32_t v : level.indices)
            kept.insert(m.vertices[v].position);
        for (const P& p : border)
            CHECK(kept.count(p));
    }
    CHECK(chain[0].error <= 0.02f * 1.01f);
}

TEST_CASE("permissive LOD chain collapses hard edges but keeps UV seams, borders and closure", "[meshlet]")
{
    // Hard-surface source: every face carries its own flat normal, so every vertex is a normal
    // seam, as on the Sketchfab warships. Regular simplification is stuck on such a mesh.
    InputMesh smooth = Sphere(48, 96, Banded);
    InputMesh m;
    m.triangleKeys = smooth.triangleKeys;
    for (size_t t = 0; t < smooth.triangleKeys.size(); ++t)
    {
        const P& a = smooth.vertices[smooth.indices[t * 3]].position;
        const P& b = smooth.vertices[smooth.indices[t * 3 + 1]].position;
        const P& c = smooth.vertices[smooth.indices[t * 3 + 2]].position;
        const P face{(a[0] + b[0] + c[0]) / 3, (a[1] + b[1] + c[1]) / 3, (a[2] + b[2] + c[2]) / 3};
        for (int k = 0; k < 3; ++k)
        {
            Vertex v = smooth.vertices[smooth.indices[t * 3 + k]];
            v.normal = face;
            m.indices.push_back(uint32_t(m.vertices.size()));
            m.vertices.push_back(v);
        }
    }
    LevelRequest regular{0.2f, 0.1f, true, false};
    LevelRequest permissive{0.2f, 0.1f, true, true};
    const std::vector<Level> chain = BuildLodChain(m, {regular, permissive}, Options{64, 64, 0.1f, 1.0f});
    CHECK(chain[1].triangleKeys.size() < chain[0].triangleKeys.size() * 3 / 4);
    std::string why;
    INFO(why);
    CHECK(Watertight(m.vertices, chain[1].indices, why));
    std::set<P> kept;
    for (uint32_t v : chain[1].indices)
        kept.insert(m.vertices[v].position);
    for (const P& p : BorderPositions(m))
        CHECK(kept.count(p));
    // the u=0/u=1 seam column is a UV seam: protected, so all of its positions survive
    for (int r = 1; r < 48; ++r)
        CHECK(kept.count(smooth.vertices[uint32_t(r * 97)].position));
}

TEST_CASE("malformed input is refused", "[meshlet]")
{
    InputMesh m = Sphere(8, 16, [](float, float, float) { return 0u; });
    InputMesh shortKeys = m;
    shortKeys.triangleKeys.pop_back();
    CHECK_THROWS_AS(BuildClusterLod(shortKeys), std::invalid_argument);
    InputMesh outOfRange = m;
    outOfRange.indices[4] = uint32_t(m.vertices.size());
    CHECK_THROWS_AS(BuildLodChain(outOfRange, {{0.5f, 0.1f, true}}), std::invalid_argument);
    InputMesh nan = m;
    nan.vertices[3].uv[0] = NAN;
    CHECK_THROWS_AS(BuildClusterLod(nan), std::invalid_argument);
}

TEST_CASE("thinned foliage keeps its leaf area at every cut and halves the pieces per level (GROVE-OPAQUE)",
          "[meshlet]")
{
    // 4096 separate leaf quads scattered in a crown-sized box: every edge is an open border.
    InputMesh m;
    uint32_t seed = 12345;
    auto rnd = [&]
    {
        seed = seed * 1664525u + 1013904223u;
        return float(seed >> 8) / float(1u << 24);
    };
    for (int i = 0; i < 4096; ++i)
    {
        const float x = rnd() * 6, y = rnd() * 6, z = rnd() * 6, s = 0.05f + 0.05f * rnd();
        const uint32_t b = uint32_t(m.vertices.size());
        for (int k = 0; k < 4; ++k)
        {
            Vertex v;
            v.position = {x + ((k & 1) ? s : 0.0f), y + ((k & 2) ? s : 0.0f), z};
            v.normal = {0, 0, 1};
            v.uv = {float(k & 1), float(k >> 1)};
            m.vertices.push_back(v);
        }
        for (uint32_t t : {0u, 1u, 2u, 2u, 1u, 3u})
            m.indices.push_back(b + t);
        m.triangleKeys.insert(m.triangleKeys.end(), 2, 7u);
    }
    Options o;
    o.thinPieces = true;
    o.weld = false;
    const ClusterLod lod = BuildClusterLod(m, o);
    const Check check = Validate(lod);
    INFO(check.failure);
    REQUIRE(check.ok);
    REQUIRE(lod.sourceVertex.size() == lod.vertices.size());
    REQUIRE(lod.vertices.size() > m.vertices.size()); // the grown copies
    auto area = [&](const std::vector<uint32_t>& idx)
    {
        double a = 0;
        for (size_t t = 0; t < idx.size(); t += 3)
        {
            const auto& p = lod.vertices[idx[t]].position;
            const auto& q = lod.vertices[idx[t + 1]].position;
            const auto& r = lod.vertices[idx[t + 2]].position;
            const double ux = q[0] - p[0], uy = q[1] - p[1], vx = r[0] - p[0], vy = r[1] - p[1];
            a += 0.5 * std::abs(ux * vy - uy * vx);
        }
        return a;
    };
    const auto full = CutIndices(lod, SelectCut(lod, 0));
    REQUIRE(full.size() == m.indices.size());
    const double a0 = area(full);
    size_t previous = full.size();
    for (float threshold : {0.02f, 0.05f, 0.1f, 0.3f, 1.0f})
    {
        const auto cut = CutIndices(lod, SelectCut(lod, threshold));
        INFO("threshold " << threshold << " triangles " << cut.size() / 3);
        CHECK(cut.size() <= previous);
        CHECK(std::abs(area(cut) - a0) < a0 * 0.15);
        previous = cut.size();
    }
    CHECK(previous * 8 < full.size()); // far away, a small fraction of the leaves draws
}

namespace
{
// GROVE-TAPER: `count` separate tapered stems (Solstice's add_tube: rings of `sides` vertices with a UV seam,
// closing to a point at the tip), radius 2.4 cm at the base, 0.5 cm at the last ring, scattered through a
// crown-sized box. `owner[v]` is the stem of input vertex v, `axis[s]` its base and unit direction.
struct Stems
{
    InputMesh mesh;
    std::vector<uint32_t> owner;
    std::vector<std::array<float, 6>> axis;
};
Stems StemSoup(int count, uint32_t key)
{
    Stems out;
    uint32_t seed = 777;
    auto rnd = [&]
    {
        seed = seed * 1664525u + 1013904223u;
        return float(seed >> 8) / float(1u << 24);
    };
    const int sides = 3, rings = 4;
    const float length = 0.9f, r0 = 0.024f, r1 = 0.005f;
    for (int s = 0; s < count; ++s)
    {
        const float bx = rnd() * 5, by = rnd() * 5, bz = rnd() * 5;
        const float az = rnd() * 2 * kPi;
        const float dl = std::sqrt(0.95f * 0.95f + 0.31f * 0.31f);
        const float d[3] = {std::cos(az) * 0.95f / dl, -0.31f / dl, std::sin(az) * 0.95f / dl};
        out.axis.push_back({bx, by, bz, d[0], d[1], d[2]});
        // a frame across the stem
        float n[3] = {-d[2], 0, d[0]};
        const float nl = std::sqrt(n[0] * n[0] + n[2] * n[2]);
        n[0] /= nl;
        n[2] /= nl;
        const float b[3] = {d[1] * n[2] - d[2] * n[1], d[2] * n[0] - d[0] * n[2], d[0] * n[1] - d[1] * n[0]};
        const uint32_t first = uint32_t(out.mesh.vertices.size());
        for (int i = 0; i <= rings; ++i)
        {
            const float t = float(i) / float(rings);
            const float radius = i == rings ? 0.0f : r0 + (r1 - r0) * t;
            for (int j = 0; j <= sides; ++j)
            {
                const float th = float(j) / float(sides) * 2 * kPi;
                Vertex v;
                for (int k = 0; k < 3; ++k)
                {
                    const float out3 = n[k] * std::cos(th) + b[k] * std::sin(th);
                    v.position[k] = (k == 0 ? bx : k == 1 ? by : bz) + d[k] * t * length + out3 * radius;
                    v.normal[k] = out3;
                }
                v.uv = {float(j) / float(sides), t * length};
                out.mesh.vertices.push_back(v);
                out.owner.push_back(uint32_t(s));
            }
        }
        const uint32_t row = sides + 1;
        for (uint32_t i = 0; i < uint32_t(rings); ++i)
            for (uint32_t j = 0; j < uint32_t(sides); ++j)
            {
                const uint32_t a = first + i * row + j, bb = a + 1, c = a + row + 1, dd = a + row;
                for (uint32_t x : {a, bb, c, a, c, dd})
                    out.mesh.indices.push_back(x);
                out.mesh.triangleKeys.insert(out.mesh.triangleKeys.end(), 2, key);
            }
    }
    return out;
}
} // namespace

TEST_CASE("wood among foliage is never thinned or sloppy-merged: no slab limbs (GROVE-TAPER)", "[meshlet]")
{
    // A Grove near level's bark beside its leaves: hundreds of small separate stems, the shape FindPieces takes for
    // leaves and sloppy simplification grids into slabs. Marked solid, every cut keeps each triangle on ONE stem
    // and every vertex within its stem's base radius of the stem's axis.
    const Stems stems = StemSoup(400, 5u);
    for (const bool solid : {true, false})
    {
        Options o;
        o.weld = false;
        o.thinPieces = true;
        o.sloppyFallback = true;
        o.maxTriangles = 128;
        o.maxVertices = 128;
        if (solid)
            o.solidKeys = {5u};
        const ClusterLod lod = BuildClusterLod(stems.mesh, o);
        const Check check = Validate(lod);
        INFO(check.failure);
        REQUIRE(check.ok);
        size_t crossing = 0, outside = 0, triangles = 0;
        for (float threshold : {0.002f, 0.01f, 0.03f, 0.1f, 0.3f, 1.0f})
        {
            const auto cut = CutIndices(lod, SelectCut(lod, threshold));
            for (size_t t = 0; t < cut.size(); t += 3)
            {
                ++triangles;
                const uint32_t s0 = stems.owner[lod.sourceVertex[cut[t]]];
                if (stems.owner[lod.sourceVertex[cut[t + 1]]] != s0 || stems.owner[lod.sourceVertex[cut[t + 2]]] != s0)
                    ++crossing;
                for (int k = 0; k < 3; ++k)
                {
                    const auto& p = lod.vertices[cut[t + k]].position;
                    const auto& a = stems.axis[stems.owner[lod.sourceVertex[cut[t + k]]]];
                    const float q[3] = {p[0] - a[0], p[1] - a[1], p[2] - a[2]};
                    const float along = q[0] * a[3] + q[1] * a[4] + q[2] * a[5];
                    const float r2 = q[0] * q[0] + q[1] * q[1] + q[2] * q[2] - along * along;
                    if (r2 > 0.0245f * 0.0245f || along < -0.01f || along > 0.91f)
                    {
                        if (outside == 0)
                            UNSCOPED_INFO("first off-stem corner: " << std::sqrt(std::max(r2, 0.0f)) << " m from its axis, "
                                                                   << along << " m along it");
                        ++outside;
                    }
                }
            }
        }
        INFO("solid " << solid << ": " << crossing << " stem-crossing triangles, " << outside << " corners off their stem of "
                      << triangles);
        if (solid)
        {
            CHECK(lod.vertices.size() == stems.mesh.vertices.size()); // nothing grown
            CHECK(crossing == 0);
            CHECK(outside == 0);
        }
        else
        {
            // the foliage treatment the bark had before: the failure this guards against must be reproducible
            CHECK(crossing + outside > 0);
        }
    }
}
