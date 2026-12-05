#pragma once
// Offline meshlet + cluster-LOD builder and automatic LOD-chain generator (MESHLET stage 1).
//
// Build-time only: nothing here runs in the game, and no renderer consumes its output yet. It
// sits on the pinned meshoptimizer subset in thirdparty/meshoptimizer-clod (MIT, see PIN.json).
// The sidecar it writes is documented in docs/assets/meshlet-clod-sidecar.md.
//
// Poseidon animates a model by transforming the vertices of a named selection (turrets, doors,
// wheels), and a section boundary is a material/texture change. A cluster that straddled either
// would tear apart the moment the part moved, or need two materials. So the caller tags every
// triangle with a PARTITION KEY (material plus the exact set of selections it belongs to), each
// partition is clustered and simplified on its own, and every vertex whose position is shared by
// another partition is locked: partition borders keep their original edges at every level, so
// adjacent partitions never crack against each other and an animated part never welds to the hull.
// UV/normal seams inside a partition are kept by meshoptimizer's own seam handling (vertices at one
// position with different attributes). Open borders of the original mesh may slide along
// themselves when simplified (no neighbour can crack against them).
//
// Only visual LODs belong here. Collision, fire, view, path, memory, shadow and other special LODs
// must be passed through untouched by the exporter: their topology is gameplay, not appearance.

#include <array>
#include <cstdint>
#include <iosfwd>
#include <string>
#include <vector>

namespace Poseidon::MeshletLod
{
struct Vertex
{
    std::array<float, 3> position{};
    std::array<float, 3> normal{};
    std::array<float, 2> uv{};
};

struct InputMesh
{
    std::vector<Vertex> vertices;
    std::vector<uint32_t> indices;      // three per triangle
    std::vector<uint32_t> triangleKeys; // one per triangle: material + selection signature
};

struct Options
{
    uint32_t maxTriangles = 64; // the ~64-triangle cluster of the plan
    uint32_t maxVertices = 64;
    float normalWeight = 0.5f; // attribute weights of the attribute-aware simplifier
    float uvWeight = 0.5f;
    // Cluster LOD only: collapse across normal-only discontinuities, UV seams protected (as
    // LevelRequest::permissive for the LOD chain).
    bool permissive = false;
    // Weld exact (position, normal, UV) duplicates first. A caller whose real vertex carries
    // more than these three attributes (the renderer's SVertex: UV1, tangent frame) welds by
    // its own full vertex and turns this off, so two vertices that differ only in an attribute
    // this builder cannot see are never merged. Cluster indices then address input vertices
    // directly (sourceVertex is the identity).
    bool weld = true;
    // Cluster LOD only: a group regular simplification cannot reduce (separate pieces such as
    // leaves, whose every edge is an open border) falls back to meshoptimizer's sloppy
    // simplification, which merges nearby pieces into a coarser connected surface (its error is
    // doubled, so it is drawn only further away). GROVE-OPAQUE foliage; off for authored models,
    // whose material/UV layout sloppy simplification ignores.
    bool sloppyFallback = false;
    // Cluster LOD only (GROVE-OPAQUE foliage): a partition made of many separate small pieces
    // (leaves) is not simplified at all. Each DAG level keeps about half the pieces of a group,
    // chosen by where they are, and grows every survivor about its centre so the group's total
    // area stays the same (Solstice thin.rs, MIT; Nanite's area-preserving foliage). The grown
    // copies are NEW vertices appended to ClusterLod::vertices (sourceVertex names the vertex
    // each was copied from), so a caller with a richer vertex must append copies too.
    bool thinPieces = false;
    // GROVE-TAPER (2026-11-18): partition keys that are WOOD among foliage (a Grove tree's bark next to its
    // leaves). Neither thinned nor sloppy-simplified: thinning grows every surviving stem about its centre
    // and sloppy simplification snaps a thin tube to a grid, both of which drew a tree's limbs as pale flat
    // slabs, wide and square-cut at the outer end (owner report 2026-11-18, Everon spruce at 2-3 m). These
    // partitions simplify as a surface, with the permissive pass (UV seams may collapse) as their fallback.
    std::vector<uint32_t> solidKeys;
};

struct Bounds
{
    std::array<float, 3> center{};
    float radius = 0;
    float error = 0; // object-space simplification error (metres in P3D space)
};

struct Cluster
{
    uint32_t partition = 0;
    uint32_t group = 0;
    int32_t refined = -1; // the group that was simplified into this cluster; -1 = original triangles
    Bounds bounds;        // culling sphere of the cluster's own triangles
    std::array<float, 3> coneAxis{};
    float coneCutoff = 1; // cos(angle); >= 1 means the cluster cannot be normal-cone culled
    std::array<float, 3> coneApex{};
    uint32_t firstIndex = 0;
    uint32_t indexCount = 0;
    uint32_t vertexCount = 0;
};

struct Group
{
    uint32_t partition = 0;
    int32_t depth = 0;
    Bounds simplified; // error of the clusters that replace this group; FLT_MAX for terminal groups
    uint32_t firstCluster = 0;
    uint32_t clusterCount = 0;
};

struct ClusterLod
{
    std::vector<Vertex> vertices;  // deduplicated copy of the input vertices
    std::vector<uint32_t> sourceVertex; // vertices[i] came from InputMesh::vertices[sourceVertex[i]]
    std::vector<uint32_t> indices; // cluster index payload, into vertices
    std::vector<uint32_t> partitionKeys;
    std::vector<Group> groups;     // groups of one partition are contiguous, in emission order
    std::vector<Cluster> clusters; // clusters of one group are contiguous
};

// Throws std::invalid_argument on malformed input (index out of range, key count mismatch,
// non-finite numbers). Degenerate triangles are dropped before clustering.
ClusterLod BuildClusterLod(const InputMesh& mesh, const Options& options = {});

// Clusters to draw for an object-space error threshold: a cluster is drawn when its group's
// simplified error is over the threshold and the group it was simplified from (if any) is at or
// under it. This is the DAG cut the hierarchy guarantees to be crack free.
std::vector<uint32_t> SelectCut(const ClusterLod& lod, float threshold);
// The index list (into lod.vertices) of a cut.
std::vector<uint32_t> CutIndices(const ClusterLod& lod, const std::vector<uint32_t>& cut);

// ---- automatic LOD chain -------------------------------------------------------------------
struct LevelRequest
{
    float ratio = 0.5f;      // target fraction of the source triangles, per partition
    float maxError = 0.05f;  // absolute error cap in metres: the level stops reducing there
    bool prune = true;       // drop disconnected pieces smaller than the error (rails, vents)
    // Collapse across NORMAL-only discontinuities (hard edges) as well; UV seams and partition
    // borders stay protected. Hard-surface game models are seams almost everywhere, and regular
    // simplification can then only slide along them.
    bool permissive = false;
};
struct Level
{
    std::vector<uint32_t> indices;      // into InputMesh::vertices (never re-quantized)
    std::vector<uint32_t> triangleKeys; // one per triangle, as in the input
    float error = 0;                    // largest per-partition error reached
};
std::vector<Level> BuildLodChain(const InputMesh& mesh, const std::vector<LevelRequest>& levels,
                                 const Options& options = {});

// ---- sidecar ---------------------------------------------------------------------------
struct SidecarLod
{
    float resolution = 0; // the P3D LOD resolution this hierarchy was built from
    ClusterLod lod;
};
constexpr uint32_t SidecarVersion = 1;
void WriteSidecar(std::ostream& out, const std::vector<SidecarLod>& lods);
// Throws std::runtime_error on a bad magic/version or a truncated/inconsistent file.
std::vector<SidecarLod> ReadSidecar(std::istream& in);

// ---- validation helpers (used by the tests and by the CLI's --check) ---------------------
struct Check
{
    bool ok = true;
    std::string failure;
};
// Every cluster's triangles share one partition, its sphere contains its vertices, group error
// never decreases from a group to the groups simplified from it, every cluster index is in range.
Check Validate(const ClusterLod& lod);
} // namespace Poseidon::MeshletLod
