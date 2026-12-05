#include "ClusterLodBuild.hpp"

#include <MeshletLod.hpp>

#include <Poseidon/Foundation/Framework/Log.hpp>

#include <algorithm>
#include <atomic>
#include <cfloat>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <system_error>
#include <thread>
#include <unordered_map>

namespace Poseidon::render::cluster
{
namespace
{
// The weld compares SVertex bytes: every member is 4-byte floats/words, so there is no padding.
static_assert(sizeof(SVertex) == 17 * 4, "SVertex gained a member or padding: revisit the byte weld");

struct VertexKey
{
    const std::vector<SVertex>* table;
    uint32_t index;
};
struct VertexHash
{
    size_t operator()(const VertexKey& k) const
    {
        const auto* p = reinterpret_cast<const unsigned char*>(&(*k.table)[k.index]);
        uint64_t h = 1469598103934665603ull;
        for (size_t i = 0; i < sizeof(SVertex); ++i)
            h = (h ^ p[i]) * 1099511628211ull;
        return size_t(h);
    }
};
struct VertexEq
{
    bool operator()(const VertexKey& a, const VertexKey& b) const
    {
        return std::memcmp(&(*a.table)[a.index], &(*b.table)[b.index], sizeof(SVertex)) == 0;
    }
};

void SphereOf(const std::vector<SVertex>& v, const uint32_t* idx, size_t n, float out[4])
{
    float lo[3] = {FLT_MAX, FLT_MAX, FLT_MAX}, hi[3] = {-FLT_MAX, -FLT_MAX, -FLT_MAX};
    for (size_t i = 0; i < n; ++i)
    {
        const SVertex& s = v[idx[i]];
        const float p[3] = {s.pos.X(), s.pos.Y(), s.pos.Z()};
        for (int a = 0; a < 3; ++a)
        {
            lo[a] = std::min(lo[a], p[a]);
            hi[a] = std::max(hi[a], p[a]);
        }
    }
    float c[3];
    for (int a = 0; a < 3; ++a)
        c[a] = 0.5f * (lo[a] + hi[a]);
    float r2 = 0;
    for (size_t i = 0; i < n; ++i)
    {
        const SVertex& s = v[idx[i]];
        const float dx = s.pos.X() - c[0], dy = s.pos.Y() - c[1], dz = s.pos.Z() - c[2];
        r2 = std::max(r2, dx * dx + dy * dy + dz * dz);
    }
    out[0] = c[0];
    out[1] = c[1];
    out[2] = c[2];
    // A hair over the exact distance: the cull compares in f32 after a transform.
    out[3] = std::sqrt(r2) * 1.0001f + 1e-4f;
}

constexpr float kTerminal = 1.0e30f;
} // namespace

bool Build(const std::vector<SVertex>& vertices, const std::vector<uint32_t>& indices,
           const std::vector<SectionRange>& sections, const Options& options, Result& out)
{
    out = Result{};
    // 1. Weld the referenced vertices by their full bytes.
    std::unordered_map<VertexKey, uint32_t, VertexHash, VertexEq> weld;
    std::vector<uint32_t> remap(vertices.size(), ~0u);
    std::vector<uint32_t> local; // per section, indices into out.vertices
    std::vector<std::vector<uint32_t>> sectionIndices(sections.size());
    for (size_t s = 0; s < sections.size(); ++s)
    {
        const SectionRange& r = sections[s];
        if (uint64_t(r.indexBegin) + r.indexCount > indices.size() || r.indexCount % 3)
            return false;
        auto& dst = sectionIndices[s];
        dst.reserve(r.indexCount);
        for (uint32_t i = r.indexBegin; i < r.indexBegin + r.indexCount; ++i)
        {
            const uint32_t v = indices[i];
            if (v >= vertices.size())
                return false;
            if (remap[v] == ~0u)
            {
                auto [it, fresh] = weld.try_emplace(VertexKey{&vertices, v}, uint32_t(out.vertices.size()));
                if (fresh)
                    out.vertices.push_back(vertices[v]);
                remap[v] = it->second;
            }
            dst.push_back(remap[v]);
        }
        out.sourceTriangles += r.indexCount / 3;
    }

    // 2. One DAG over every simplifiable section, each its own partition.
    MeshletLod::InputMesh mesh;
    mesh.vertices.resize(out.vertices.size());
    for (size_t i = 0; i < out.vertices.size(); ++i)
    {
        const SVertex& s = out.vertices[i];
        mesh.vertices[i].position = {s.pos.X(), s.pos.Y(), s.pos.Z()};
        mesh.vertices[i].normal = {s.norm.X(), s.norm.Y(), s.norm.Z()};
        mesh.vertices[i].uv = {s.t0.u, s.t0.v};
    }
    bool any = false;
    for (size_t s = 0; s < sections.size(); ++s)
    {
        if (!sections[s].simplify || sections[s].indexCount / 3 < options.minSectionTriangles)
            continue;
        any = true;
        mesh.indices.insert(mesh.indices.end(), sectionIndices[s].begin(), sectionIndices[s].end());
        mesh.triangleKeys.insert(mesh.triangleKeys.end(), sectionIndices[s].size() / 3, uint32_t(s));
    }
    if (!any)
        return false;
    MeshletLod::ClusterLod lod;
    try
    {
        MeshletLod::Options o;
        o.maxTriangles = options.clusterTriangles;
        o.maxVertices = options.clusterTriangles;
        o.permissive = options.permissive;
        o.weld = false; // welded above by the full vertex
        o.sloppyFallback = options.foliage;
        o.thinPieces = options.foliage && options.thinFoliage;
        if (options.foliage)
            for (size_t s = 0; s < sections.size(); ++s)
                if (sections[s].wood)
                    o.solidKeys.push_back(uint32_t(s));
        lod = MeshletLod::BuildClusterLod(mesh, o);
    }
    catch (const std::exception&)
    {
        return false;
    }
    // Thinned leaves are grown copies appended after the input vertices: copy the full vertex
    // (tangent frame, UV1, wind words) and move only its position.
    for (size_t i = out.vertices.size(); i < lod.vertices.size(); ++i)
    {
        SVertex s = out.vertices[lod.sourceVertex[i]];
        const auto& p = lod.vertices[i].position;
        s.pos = Vector3P(p[0], p[1], p[2]);
        out.vertices.push_back(s);
    }
    out.groups = uint32_t(lod.groups.size());
    for (const MeshletLod::Cluster& c : lod.clusters)
    {
        Cluster k;
        k.section = lod.partitionKeys[c.partition];
        k.indexBegin = uint32_t(out.indices.size());
        k.indexCount = c.indexCount;
        // sourceVertex is the identity (weld = false): cluster indices address out.vertices.
        out.indices.insert(out.indices.end(), lod.indices.begin() + c.firstIndex,
                           lod.indices.begin() + c.firstIndex + c.indexCount);
        SphereOf(out.vertices, out.indices.data() + k.indexBegin, k.indexCount, k.sphere);
        if (c.refined < 0)
        {
            std::copy(k.sphere, k.sphere + 4, k.selfBounds);
            k.selfError = 0;
        }
        else
        {
            const auto& b = lod.groups[c.refined].simplified;
            k.selfBounds[0] = b.center[0];
            k.selfBounds[1] = b.center[1];
            k.selfBounds[2] = b.center[2];
            k.selfBounds[3] = b.radius;
            k.selfError = b.error;
        }
        const auto& p = lod.groups[c.group].simplified;
        k.parentBounds[0] = p.center[0];
        k.parentBounds[1] = p.center[1];
        k.parentBounds[2] = p.center[2];
        k.parentBounds[3] = p.radius;
        k.parentError = p.error >= FLT_MAX * 0.5f ? kTerminal : p.error;
        if (!std::isfinite(k.selfError) || k.selfError >= kTerminal)
            return false; // a non-terminal level always has a finite error
        const uint32_t tris = c.indexCount / 3;
        if (c.refined < 0)
            out.leafTriangles += tris;
        if (k.parentError >= kTerminal)
            out.coarsestTriangles += tris;
        k.level = uint32_t(std::max(lod.groups[c.group].depth, 0)) + 1u;
        out.clusters.push_back(k);
    }

    // 3. Everything else draws whole, always (self error 0, never replaced).
    for (size_t s = 0; s < sections.size(); ++s)
    {
        if (sections[s].simplify && sections[s].indexCount / 3 >= options.minSectionTriangles)
            continue;
        if (sectionIndices[s].empty())
            continue;
        Cluster k;
        k.section = uint32_t(s);
        k.indexBegin = uint32_t(out.indices.size());
        k.indexCount = uint32_t(sectionIndices[s].size());
        out.indices.insert(out.indices.end(), sectionIndices[s].begin(), sectionIndices[s].end());
        SphereOf(out.vertices, out.indices.data() + k.indexBegin, k.indexCount, k.sphere);
        std::copy(k.sphere, k.sphere + 4, k.selfBounds);
        std::copy(k.sphere, k.sphere + 4, k.parentBounds);
        k.selfError = 0;
        k.parentError = kTerminal;
        k.level = kAlwaysLevel;
        out.leafTriangles += k.indexCount / 3;
        out.coarsestTriangles += k.indexCount / 3;
        out.clusters.push_back(k);
    }
    // 4. Level bands: pseudo-clusters first, then the DAG coarsest level first. The cut is a set,
    // so the order changes nothing drawn; it lets the cull bound and skip a whole band at once.
    std::stable_sort(out.clusters.begin(), out.clusters.end(),
                     [](const Cluster& a, const Cluster& b) { return a.level > b.level; });
    return !out.clusters.empty();
}
namespace
{
namespace fs = std::filesystem;
static_assert(sizeof(Cluster) == 18 * 4, "Cluster gained a member or padding: revisit the cache format");

constexpr char kMagic[4] = {'C', 'L', 'D', 'C'};

template <class T> void Put(std::vector<uint8_t>& b, const T& v)
{
    const auto* p = reinterpret_cast<const uint8_t*>(&v);
    b.insert(b.end(), p, p + sizeof(T));
}
template <class T> void PutArray(std::vector<uint8_t>& b, const std::vector<T>& v)
{
    if (v.empty())
        return;
    const auto* p = reinterpret_cast<const uint8_t*>(v.data());
    b.insert(b.end(), p, p + v.size() * sizeof(T));
}
// A fast 128-bit content hash (two independent 64-bit lanes over 8-byte words, murmur3 finaliser).
// Not cryptographic -- the inputs are our own meshes, not an adversary's -- but SHA-256 cost 2.6 s
// of the 6.7 s a warm OFP Everon load spent on 86 hits, and a byte-wise FNV checksum over a 40 MB
// entry was most of the rest of the per-hit CPU.
inline uint64_t Mix(uint64_t k)
{
    k ^= k >> 33;
    k *= 0xff51afd7ed558ccdull;
    k ^= k >> 33;
    k *= 0xc4ceb9fe1a85ec53ull;
    k ^= k >> 33;
    return k;
}
struct Hash128
{
    uint64_t a = 0x9e3779b97f4a7c15ull, b = 0xc2b2ae3d27d4eb4full;
    uint64_t n = 0;
    void Update(const void* data, size_t size)
    {
        const auto* p = static_cast<const uint8_t*>(data);
        n += size;
        size_t i = 0;
        for (; i + 8 <= size; i += 8)
        {
            uint64_t w;
            std::memcpy(&w, p + i, 8);
            a = (a ^ Mix(w)) * 0x87c37b91114253d5ull + 0x52dce729ull;
            b = (b ^ Mix(w + 0x4cf5ad432745937full)) * 0x4cf5ad432745937full + 0x38495ab5ull;
            a = (a << 31) | (a >> 33);
        }
        if (i < size)
        {
            uint64_t w = 0;
            std::memcpy(&w, p + i, size - i);
            w ^= uint64_t(size - i) << 56;
            a = (a ^ Mix(w)) * 0x87c37b91114253d5ull;
            b = (b ^ Mix(w + 1)) * 0x4cf5ad432745937full;
        }
    }
    uint64_t Lo() const { return Mix(a ^ Mix(n)); }
    uint64_t Hi() const { return Mix(b ^ Mix(n + 0x165667b19e3779f9ull)); }
};
uint64_t Fnv(const uint8_t* p, size_t n) // entry checksum (name kept: it guards the format)
{
    Hash128 h;
    h.Update(p, n);
    return h.Lo();
}

struct Reader
{
    const std::vector<uint8_t>& b;
    size_t at = 0;
    template <class T> bool Get(T& v)
    {
        if (b.size() - at < sizeof(T))
            return false;
        std::memcpy(&v, b.data() + at, sizeof(T));
        at += sizeof(T);
        return true;
    }
    template <class T> bool GetArray(std::vector<T>& v, uint32_t n)
    {
        if ((b.size() - at) / sizeof(T) < n)
            return false;
        v.resize(n);
        if (n)
            std::memcpy(v.data(), b.data() + at, size_t(n) * sizeof(T));
        at += size_t(n) * sizeof(T);
        return true;
    }
};

bool CacheEnabled()
{
    static const bool on = [] { const char* v = std::getenv("WGR_CLUSTER_LOD_CACHE"); return !(v && v[0] == '0'); }();
    return on;
}

fs::path CacheDir()
{
    if (const char* v = std::getenv("WGR_CLUSTER_LOD_CACHE_DIR"); v && *v)
        return fs::path(v);
#ifdef _WIN32
    if (const char* v = std::getenv("LOCALAPPDATA"); v && *v)
        return fs::path(v) / "OpenPoseidon" / "cluster-lod-cache";
#else
    if (const char* v = std::getenv("XDG_CACHE_HOME"); v && *v)
        return fs::path(v) / "OpenPoseidon" / "cluster-lod-cache";
    if (const char* h = std::getenv("HOME"); h && *h)
        return fs::path(h) / ".cache" / "OpenPoseidon" / "cluster-lod-cache";
#endif
    return fs::temp_directory_path() / "OpenPoseidon" / "cluster-lod-cache";
}

// Once per run: create the directory, remove temporaries a killed run left, and keep the entries
// under the byte cap, oldest (by last write, which a hit refreshes) first.
const fs::path& PreparedDir()
{
    static fs::path dir;
    static std::once_flag once;
    std::call_once(once, [] {
        // One subdirectory per format: entries of another format can never be served, so they are
        // removed outright instead of waiting for the LRU cap (and loose files from format 1).
        const fs::path root = CacheDir();
        dir = root / ("v" + std::to_string(kCacheFormat));
        std::error_code ec;
        for (fs::directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec))
        {
            std::error_code e2;
            const std::string name = it->path().filename().string();
            if (it->path() == dir)
                continue;
            const bool formatDir = name.size() > 1 && name[0] == 'v' &&
                                   name.find_first_not_of("0123456789", 1) == std::string::npos;
            if (it->is_directory(e2) && formatDir)
                fs::remove_all(it->path(), e2);
            else if (it->is_regular_file(e2) && (it->path().extension() == ".cld" || name.find(".tmp") != std::string::npos))
                fs::remove(it->path(), e2);
        }
        ec.clear();
        fs::create_directories(dir, ec);
        uint64_t capMb = 4096;
        if (const char* v = std::getenv("WGR_CLUSTER_LOD_CACHE_MB"); v && *v)
            capMb = std::strtoull(v, nullptr, 10);
        struct Entry
        {
            fs::file_time_type t;
            uint64_t size;
            fs::path p;
        };
        std::vector<Entry> entries;
        uint64_t total = 0;
        for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec))
        {
            std::error_code e2;
            if (!it->is_regular_file(e2))
                continue;
            const fs::path p = it->path();
            if (p.extension() != ".cld")
            {
                if (p.filename().string().find(".tmp") != std::string::npos)
                    fs::remove(p, e2);
                continue;
            }
            const uint64_t size = it->file_size(e2);
            entries.push_back({it->last_write_time(e2), size, p});
            total += size;
        }
        size_t removed = 0;
        if (capMb > 0 && total > capMb * 1024ull * 1024ull)
        {
            std::sort(entries.begin(), entries.end(), [](const Entry& a, const Entry& b) { return a.t < b.t; });
            for (const Entry& e : entries)
            {
                if (total <= capMb * 1024ull * 1024ull)
                    break;
                std::error_code e2;
                if (fs::remove(e.p, e2))
                {
                    total -= e.size;
                    ++removed;
                }
            }
        }
        LOG_INFO(Graphics,
                 "CLUSTER-LOD-CACHE: {} -- {} entries, {:.0f} MB (cap {} MB, {} pruned; WGR_CLUSTER_LOD_CACHE=0 = "
                 "always build)",
                 dir.string(), entries.size() - removed, double(total) / (1024.0 * 1024.0), capMb, removed);
    });
    return dir;
}

std::string KeyOf(const std::vector<SVertex>& vertices, const std::vector<uint32_t>& indices,
                  const std::vector<SectionRange>& sections, const Options& options)
{
    Hash128 h;
    const uint32_t head[4] = {kCacheFormat, uint32_t(vertices.size()), uint32_t(indices.size()),
                              uint32_t(sections.size())};
    h.Update(head, sizeof(head));
    if (!vertices.empty())
        h.Update(vertices.data(), vertices.size() * sizeof(SVertex));
    if (!indices.empty())
        h.Update(indices.data(), indices.size() * sizeof(uint32_t));
    for (const SectionRange& r : sections)
    {
        // GROVE-TAPER: `wood` in bit 1, so every key without it is the same as before (no format change)
        const uint32_t w[3] = {r.indexBegin, r.indexCount, (r.simplify ? 1u : 0u) | (r.wood ? 2u : 0u)};
        h.Update(w, sizeof(w));
    }
    const uint32_t o[5] = {options.clusterTriangles, options.minSectionTriangles, options.permissive ? 1u : 0u,
                           options.foliage ? 1u : 0u, options.thinFoliage ? 1u : 0u};
    h.Update(o, sizeof(o));
    char hex[33];
    std::snprintf(hex, sizeof(hex), "%016llx%016llx", static_cast<unsigned long long>(h.Hi()),
                  static_cast<unsigned long long>(h.Lo()));
    return std::string(hex, 32);
}
} // namespace

std::vector<uint8_t> EncodeEntry(bool ok, const Result& r)
{
    std::vector<uint8_t> b;
    b.reserve(64 + r.vertices.size() * sizeof(SVertex) + r.indices.size() * 4 + r.clusters.size() * sizeof(Cluster));
    b.insert(b.end(), kMagic, kMagic + 4);
    Put(b, kCacheFormat);
    Put(b, uint32_t(ok ? 1 : 0));
    Put(b, uint32_t(r.vertices.size()));
    Put(b, uint32_t(r.indices.size()));
    Put(b, uint32_t(r.clusters.size()));
    Put(b, r.sourceTriangles);
    Put(b, r.leafTriangles);
    Put(b, r.coarsestTriangles);
    Put(b, r.groups);
    PutArray(b, r.vertices);
    PutArray(b, r.indices);
    PutArray(b, r.clusters);
    Put(b, Fnv(b.data(), b.size()));
    return b;
}

bool DecodeEntry(const std::vector<uint8_t>& bytes, bool& ok, Result& r)
{
    if (bytes.size() < 4 + 9 * 4 + 8 || std::memcmp(bytes.data(), kMagic, 4) != 0)
        return false;
    uint64_t stored = 0;
    std::memcpy(&stored, bytes.data() + bytes.size() - 8, 8);
    if (stored != Fnv(bytes.data(), bytes.size() - 8))
        return false;
    Reader rd{bytes, 4};
    uint32_t format = 0, okWord = 0, nv = 0, ni = 0, nc = 0;
    Result out;
    if (!rd.Get(format) || format != kCacheFormat || !rd.Get(okWord) || !rd.Get(nv) || !rd.Get(ni) ||
        !rd.Get(nc) || !rd.Get(out.sourceTriangles) || !rd.Get(out.leafTriangles) ||
        !rd.Get(out.coarsestTriangles) || !rd.Get(out.groups) || !rd.GetArray(out.vertices, nv) ||
        !rd.GetArray(out.indices, ni) || !rd.GetArray(out.clusters, nc) || rd.at != bytes.size() - 8)
        return false;
    for (const Cluster& c : out.clusters)
        if (uint64_t(c.indexBegin) + c.indexCount > out.indices.size())
            return false;
    for (uint32_t i : out.indices)
        if (i >= out.vertices.size())
            return false;
    ok = okWord != 0;
    r = std::move(out);
    return true;
}

namespace
{
std::mutex g_prefetchMutex;
std::unordered_map<std::string, std::vector<uint8_t>> g_prefetched; // key -> entry bytes, taken once
size_t g_prefetchedBytes = 0;

bool PrefetchEnabled()
{
    static const bool on = [] { const char* v = std::getenv("WGR_CLUSTER_LOD_PREFETCH"); return !(v && v[0] == '0'); }();
    return on && CacheEnabled();
}

fs::path NameKeyPath(const std::string& name)
{
    std::string low = name;
    for (char& c : low)
        if (c >= 'A' && c <= 'Z')
            c = char(c - 'A' + 'a');
    char hex[17];
    std::snprintf(hex, sizeof(hex), "%016llx",
                  static_cast<unsigned long long>(Fnv(reinterpret_cast<const uint8_t*>(low.data()), low.size())));
    return PreparedDir() / "names" / (std::string(hex) + ".key");
}

bool TakePrefetched(const std::string& key, std::vector<uint8_t>& bytes)
{
    if (!PrefetchEnabled())
        return false;
    std::lock_guard<std::mutex> lock(g_prefetchMutex);
    const auto it = g_prefetched.find(key);
    if (it == g_prefetched.end())
        return false;
    bytes = std::move(it->second);
    g_prefetchedBytes -= bytes.size();
    g_prefetched.erase(it);
    return true;
}
} // namespace

void NoteNameKey(const char* name, const std::string& key)
{
    if (!PrefetchEnabled() || !name || !*name || key.empty())
        return;
    const fs::path path = NameKeyPath(name);
    {
        std::ifstream in(path);
        std::string have;
        if (in && std::getline(in, have) && have == key)
            return;
    }
    std::error_code ec;
    fs::create_directories(path.parent_path(), ec);
    std::ofstream(path, std::ios::trunc) << key << '\n';
}

bool PrefetchNamed(const std::string& name)
{
    if (!PrefetchEnabled() || name.empty())
        return false;
    std::string key;
    {
        std::ifstream in(NameKeyPath(name));
        if (!in || !std::getline(in, key) || key.empty())
            return false;
    }
    std::ifstream f(PreparedDir() / (key + ".cld"), std::ios::binary | std::ios::ate);
    if (!f)
        return false;
    const std::streamoff size = f.tellg();
    constexpr size_t kCap = size_t(1) << 30; // never hold more than 1 GB of entries nobody took
    if (size <= 0 || size_t(size) > kCap)
        return false;
    std::vector<uint8_t> bytes(static_cast<size_t>(size));
    f.seekg(0);
    if (!f.read(reinterpret_cast<char*>(bytes.data()), std::streamsize(bytes.size())))
        return false;
    std::lock_guard<std::mutex> lock(g_prefetchMutex);
    if (g_prefetchedBytes + bytes.size() > kCap || g_prefetched.count(key))
        return false;
    g_prefetchedBytes += bytes.size();
    g_prefetched.emplace(std::move(key), std::move(bytes));
    return true;
}

void DropPrefetched()
{
    std::lock_guard<std::mutex> lock(g_prefetchMutex);
    g_prefetched.clear();
    g_prefetchedBytes = 0;
}

bool BuildCached(const std::vector<SVertex>& vertices, const std::vector<uint32_t>& indices,
                 const std::vector<SectionRange>& sections, const Options& options, Result& out,
                 CacheOutcome* outcome)
{
    CacheOutcome local;
    CacheOutcome& oc = outcome ? *outcome : local;
    oc = {};
    if (!CacheEnabled())
        return Build(vertices, indices, sections, options, out);
    using Clock = std::chrono::steady_clock;
    const auto ms = [](Clock::time_point a, Clock::time_point b)
    { return std::chrono::duration<double, std::milli>(b - a).count(); };
    const auto t0 = Clock::now();
    const std::string key = KeyOf(vertices, indices, sections, options);
    const auto t1 = Clock::now();
    oc.keyMs = ms(t0, t1);
    const fs::path& dir = PreparedDir();
    const fs::path path = dir / (key + ".cld");
    oc.key = key;
    {
        std::vector<uint8_t> bytes;
        if (TakePrefetched(key, bytes))
        {
            bool ok = false;
            if (DecodeEntry(bytes, ok, out))
            {
                std::error_code ec;
                fs::last_write_time(path, fs::file_time_type::clock::now(), ec); // LRU for the cap
                oc.hit = true;
                oc.prefetched = true;
                oc.ioMs = ms(t1, Clock::now());
                return ok;
            }
            out = Result{};
        }
    }
    {
        std::ifstream f(path, std::ios::binary | std::ios::ate);
        if (f)
        {
            const std::streamoff size = f.tellg();
            std::vector<uint8_t> bytes(size > 0 ? size_t(size) : 0);
            f.seekg(0);
            bool ok = false;
            if (!bytes.empty() && f.read(reinterpret_cast<char*>(bytes.data()), std::streamsize(bytes.size())) &&
                DecodeEntry(bytes, ok, out))
            {
                f.close();
                std::error_code ec;
                fs::last_write_time(path, fs::file_time_type::clock::now(), ec); // LRU for the cap
                oc.hit = true;
                oc.ioMs = ms(t1, Clock::now());
                return ok;
            }
            out = Result{};
        }
    }
    const bool ok = Build(vertices, indices, sections, options, out);
    const auto t2 = Clock::now();
    const std::vector<uint8_t> bytes = EncodeEntry(ok, ok ? out : Result{});
    static std::atomic<uint32_t> serial{0};
    const fs::path tmp =
        dir / (key + ".tmp" + std::to_string(std::hash<std::thread::id>{}(std::this_thread::get_id()) & 0xffffff) +
               "_" + std::to_string(serial.fetch_add(1)));
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        if (f)
            f.write(reinterpret_cast<const char*>(bytes.data()), std::streamsize(bytes.size()));
        const bool written = bool(f);
        f.close();
        std::error_code ec;
        if (written)
        {
            fs::rename(tmp, path, ec);
            oc.stored = !ec;
        }
        if (!written || ec)
            fs::remove(tmp, ec);
    }
    oc.ioMs = ms(t2, Clock::now());
    return ok;
}
} // namespace Poseidon::render::cluster
