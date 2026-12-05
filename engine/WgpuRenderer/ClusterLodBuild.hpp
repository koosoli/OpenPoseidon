#pragma once
// CLUSTER-LOD (WGR_CLUSTER_LOD=1): the registration-time cluster DAG of a retained model's finest
// level, for the GPU per-cluster cut in cull.wgsl (docs/handover/CLUSTER-LOD-STATIC.md).
//
// Input is the exact vertex and index data the level's pool mesh was built from, plus the
// level's registered sections (index ranges into it). Each section is its own partition, so a
// cluster never spans two materials and section borders keep every original vertex at every
// level. Sections that must not be simplified (alpha-tested, or too small to gain anything)
// become one always-drawn pseudo-cluster each, so the cut still covers the whole level.
//
// Exactness: vertices are welded by their FULL SVertex bytes (UV1, tangent frame, conform word
// included) before clustering, and the builder is told not to weld again, so a leaf cluster's
// triangles reference vertices bit-identical to the ones the original level draws.

#include <Poseidon/Graphics/Core/MeshVertex.hpp>

#include <cstdint>
#include <string>
#include <vector>

namespace Poseidon::render::cluster
{
struct SectionRange
{
    uint32_t indexBegin = 0; // into the level's index list
    uint32_t indexCount = 0;
    bool simplify = false;   // solid (variant 0) section: build a DAG; otherwise one pseudo-cluster
    // GROVE-TAPER: wood in a foliage model (Options::foliage): simplified as a surface, never thinned or
    // sloppy-simplified like the leaves (MeshletLod::Options::solidKeys). Ignored without Options::foliage.
    bool wood = false;
};

struct Cluster
{
    uint32_t section = 0;     // which SectionRange it came from
    uint32_t indexBegin = 0;  // into Result::indices
    uint32_t indexCount = 0;
    float sphere[4] = {};     // culling sphere, model space
    float selfBounds[4] = {}; // error sphere of the level the cluster belongs to
    float parentBounds[4] = {};
    float selfError = 0;      // object-space metres
    float parentError = 0;    // >= 1e30: never replaced
    // GROVE-OPAQUE level band: the DAG depth of the group the cluster was made in, + 1 (1 = the
    // original triangles); kAlwaysLevel for a pseudo-cluster. Build() orders clusters by it,
    // coarsest first, so every band is one contiguous run the cull can test, and skip, at once.
    uint32_t level = 0;
};

inline constexpr uint32_t kAlwaysLevel = 0xFFFFu;

struct Result
{
    std::vector<SVertex> vertices; // welded vertex table of the cluster mesh
    std::vector<uint32_t> indices; // every cluster's triangles, into `vertices`
    std::vector<Cluster> clusters;
    uint32_t sourceTriangles = 0;  // the level's triangles over all ranges
    uint32_t leafTriangles = 0;    // the finest cut (== sourceTriangles minus degenerate ones)
    uint32_t coarsestTriangles = 0;
    uint32_t groups = 0;
};

struct Options
{
    uint32_t clusterTriangles = 128;
    uint32_t minSectionTriangles = 256; // smaller solid sections become pseudo-clusters
    bool permissive = false;
    // GROVE-OPAQUE: opaque foliage (a tree model whose LOD 0 says `clusterfoliage=1`): groups of
    // separate leaves fall back to sloppy simplification (MeshletLod::Options::sloppyFallback).
    bool foliage = false;
    // With foliage: leaf partitions are thinned with their area kept (MeshletLod::Options::
    // thinPieces) instead of collapsing under sloppy simplification. WGR_FOLIAGE_THIN=0 turns it off.
    bool thinFoliage = true;
};

// False when nothing usable came out (malformed input, or no section could be simplified).
bool Build(const std::vector<SVertex>& vertices, const std::vector<uint32_t>& indices,
           const std::vector<SectionRange>& sections, const Options& options, Result& out);

// CLUSTER-LOD-CACHE (2026-11-17): Build() through a disk cache, so a load no longer pays for the
// DAG of every high-poly model again (OFP Everon: 86 builds, 21-26 s; Reforger Everon: 378, 25 s).
// The key is a 128-bit hash over every input byte (vertices, indices, ranges, options) and kFormat, so
// a hit is the exact Result a fresh Build would return -- nothing drawn changes. A miss builds and
// stores (atomic rename), a "nothing usable" answer included. Directory: WGR_CLUSTER_LOD_CACHE_DIR,
// else %LOCALAPPDATA%/OpenPoseidon/cluster-lod-cache; WGR_CLUSTER_LOD_CACHE=0 = always build.
// Kept under WGR_CLUSTER_LOD_CACHE_MB (default 4096): the oldest entries go first, once per run.
//
// kFormat MUST change whenever Build() -- or MeshletLod under it -- would produce different
// output for the same input, or old entries would keep being served.
inline constexpr uint32_t kCacheFormat = 2; // 2: 128-bit word hash key + checksum

struct CacheOutcome
{
    bool hit = false;    // answered from the cache
    bool stored = false; // a miss written back
    double keyMs = 0;    // hashing the input
    double ioMs = 0;     // reading or writing the entry
    bool prefetched = false; // the entry's bytes were read ahead on a worker (PrefetchNamed)
    std::string key;     // the entry's key (for NoteNameKey)
};

bool BuildCached(const std::vector<SVertex>& vertices, const std::vector<uint32_t>& indices,
                 const std::vector<SectionRange>& sections, const Options& options, Result& out,
                 CacheOutcome* outcome = nullptr);

// EARTH-LOAD-TREES: the main thread read a big tree's entry (20-40 MB) inside its registration, 50-380 ms a
// model. A registered model's key is remembered by name (<dir>/names/<fnv(name)>.key, NoteNameKey, main thread);
// PrefetchNamed (any thread) reads that entry ahead, and BuildCached takes the bytes from memory instead of the
// disk. Nothing else changes: the key is still computed from the mesh and the entry still checked. A first
// launch has no names yet. WGR_CLUSTER_LOD_PREFETCH=0 = off.
void NoteNameKey(const char* name, const std::string& key);
bool PrefetchNamed(const std::string& name);
void DropPrefetched(); // free what no BuildCached took

// For tests: serialise / parse one entry (the on-disk format, without the file).
std::vector<uint8_t> EncodeEntry(bool ok, const Result& r);
bool DecodeEntry(const std::vector<uint8_t>& bytes, bool& ok, Result& r);
} // namespace Poseidon::render::cluster
