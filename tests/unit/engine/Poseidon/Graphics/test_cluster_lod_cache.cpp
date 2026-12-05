// CLUSTER-LOD-CACHE: a DAG answered from the disk cache must be the exact Result a fresh Build
// returns (nothing drawn may change), a damaged entry must be refused, and the second ask for the
// same mesh must be a hit.
#include <catch2/catch_test_macros.hpp>
#include <WgpuRenderer/ClusterLodBuild.hpp>

#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

using namespace Poseidon;
using namespace Poseidon::render::cluster;

namespace
{
// A gently waved n x n quad grid: enough triangles for a real DAG, all in one solid section.
void Grid(int n, std::vector<SVertex>& v, std::vector<uint32_t>& idx)
{
    v.clear();
    idx.clear();
    for (int z = 0; z <= n; ++z)
        for (int x = 0; x <= n; ++x)
        {
            SVertex s{};
            const float fx = float(x) * 0.25f, fz = float(z) * 0.25f;
            s.pos = Vector3P(fx, 0.3f * std::sin(fx * 0.7f) * std::cos(fz * 0.5f), fz);
            s.norm = Vector3P(0.0f, -1.0f, 0.0f);
            s.t0.u = float(x) / float(n);
            s.t0.v = float(z) / float(n);
            s.t1 = s.t0;
            v.push_back(s);
        }
    for (int z = 0; z < n; ++z)
        for (int x = 0; x < n; ++x)
        {
            const uint32_t a = uint32_t(z * (n + 1) + x), b = a + 1, c = a + uint32_t(n + 1), d = c + 1;
            idx.insert(idx.end(), {a, c, b, b, c, d});
        }
}

bool Same(const Result& a, const Result& b)
{
    return a.vertices.size() == b.vertices.size() && a.indices == b.indices &&
           a.clusters.size() == b.clusters.size() && a.sourceTriangles == b.sourceTriangles &&
           a.leafTriangles == b.leafTriangles && a.coarsestTriangles == b.coarsestTriangles &&
           a.groups == b.groups &&
           (a.vertices.empty() ||
            std::memcmp(a.vertices.data(), b.vertices.data(), a.vertices.size() * sizeof(SVertex)) == 0) &&
           (a.clusters.empty() ||
            std::memcmp(a.clusters.data(), b.clusters.data(), a.clusters.size() * sizeof(Cluster)) == 0);
}
} // namespace

TEST_CASE("CLUSTER-LOD cache replays the exact DAG and refuses damaged entries", "[graphics][cluster-lod]")
{
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / ("op-cluster-lod-cache-test-" + std::to_string(std::rand()));
    std::error_code ec;
    fs::remove_all(dir, ec);
#ifdef _WIN32
    _putenv_s("WGR_CLUSTER_LOD_CACHE_DIR", dir.string().c_str());
#else
    setenv("WGR_CLUSTER_LOD_CACHE_DIR", dir.string().c_str(), 1);
#endif

    std::vector<SVertex> v;
    std::vector<uint32_t> idx;
    Grid(64, v, idx); // 8192 triangles
    const std::vector<SectionRange> ranges{{0u, uint32_t(idx.size()), true}};
    const Options options;

    Result fresh;
    REQUIRE(Build(v, idx, ranges, options, fresh));
    REQUIRE(fresh.clusters.size() > 1);

    SECTION("Build itself is deterministic (a cache of it is only valid if it is)")
    {
        Result again;
        REQUIRE(Build(v, idx, ranges, options, again));
        REQUIRE(Same(fresh, again));
    }
    SECTION("encode / decode round trip, and a flipped byte is refused")
    {
        std::vector<uint8_t> bytes = EncodeEntry(true, fresh);
        Result back;
        bool ok = false;
        REQUIRE(DecodeEntry(bytes, ok, back));
        REQUIRE(ok);
        REQUIRE(Same(fresh, back));
        bytes[bytes.size() / 2] ^= 0x40;
        Result bad;
        REQUIRE_FALSE(DecodeEntry(bytes, ok, bad));
        REQUIRE_FALSE(DecodeEntry(std::vector<uint8_t>(bytes.begin(), bytes.begin() + 20), ok, bad));
    }
    SECTION("first ask builds and stores, the second is a hit with the same result")
    {
        Result first, second;
        CacheOutcome o1, o2;
        REQUIRE(BuildCached(v, idx, ranges, options, first, &o1));
        REQUIRE_FALSE(o1.hit);
        REQUIRE(o1.stored);
        REQUIRE(BuildCached(v, idx, ranges, options, second, &o2));
        REQUIRE(o2.hit);
        REQUIRE(Same(fresh, first));
        REQUIRE(Same(fresh, second));

        // a different input is a different entry
        std::vector<SVertex> moved = v;
        moved[10].pos = Vector3P(moved[10].pos.X(), moved[10].pos.Y() + 0.01f, moved[10].pos.Z());
        Result other;
        CacheOutcome o3;
        REQUIRE(BuildCached(moved, idx, ranges, options, other, &o3));
        REQUIRE_FALSE(o3.hit);
    }
    fs::remove_all(dir, ec);
}
