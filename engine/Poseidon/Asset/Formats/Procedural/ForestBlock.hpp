// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// FOREST-TREES: a stock forest block (`les ctverec pruchozi_t1` & co., one 50 m square of trees as ONE
// model) rebuilt from generated trees.
//
// OFP draws its forests as a few hundred block placements, each a single model holding ~40 trunks and
// a handful of crown cards. The blocks are what the forest IS on Everon (6,273 placements against a few
// hundred single trees), so the forest looks like the blocks look: bare poles under flat umbrella cards.
//
// The rebuild keeps everything the game reads from the block -- Geometry (the trunks you collide with),
// Paths, View and Fire Geometry, verbatim -- and replaces only the visual LODs: one generated tree stands
// on every trunk of the Geometry LOD (a `ComponentXX` selection), turned and sized by a hash of the trunk,
// and each visual LOD of the block is the union of one visual LOD of every tree. So collisions, AI
// visibility and bullets behave exactly as with the stock block, and the trees stand where the trunks are.

#include <Poseidon/Asset/Formats/P3D/MLODWriter.hpp>

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace Poseidon::Asset::Formats::Procedural
{

/// One trunk of a forest block, from a Geometry LOD component (file space).
struct ForestTrunk
{
    float x = 0, z = 0;   ///< centre of the component's points
    float y0 = 0, y1 = 0; ///< lowest and highest point
    float radius = 0;     ///< largest horizontal distance of a point from the centre
};

/// The trunks of a Geometry LOD: one per `ComponentXX` selection with points, in selection order.
std::vector<ForestTrunk> FindForestTrunks(const MLOD::WriteLod& geometry);

/// A tree a block may grow: its model and how often it is picked.
struct ForestBlockTree
{
    const MLOD::WriteModel* model = nullptr;
    float weight = 1.0f;
    std::string label;
};

struct ForestBlockOptions
{
    /// Per visual LOD of the block, which visual LOD of every tree it takes (index among the tree's
    /// visual LODs; clamped to its last one).
    std::vector<int> treeLods = {2, 3, 4};
    /// The block's visual LOD resolutions (same length as treeLods).
    std::vector<float> resolutions = {2.0f, 6.0f, 12.0f};
    uint32_t seed = 1;
    float scaleMin = 0.85f; ///< uniform scale range of a tree (its height and crown together)
    float scaleMax = 1.15f;
    /// Extra trees between the trunks, visual only (0 = one tree per trunk). Each sits at a free spot
    /// at least `minSpacing` from every other tree, inside the trunks' bounding box.
    int extraTrees = 0;
    float minSpacing = 3.0f;
    /// Sink every tree this far below its trunk's lowest point (roots into a slope).
    float sink = 0.3f;
    /// Move every LOD so the lowest trunk base is y = 0 and switch auto-centring off (see the .cpp:
    /// what keeps the block where the stock one stood).
    bool groundToOrigin = true;
    /// Turn the whole block half round about y (x, z negated). Off: the engine's "reversed" load turns an
    /// MLOD and an ODOL alike (LODShape::Load reverses the optimized load too), so the ODOL frame the stock
    /// block comes in is already the MLOD file frame. Kept for models whose source frame differs.
    bool halfTurn = false;
    /// Gather each visual LOD's faces by (texture, material), first appearance first: one section per
    /// texture instead of one per tree and texture.
    bool groupByTexture = true;
    /// Write `facepairs=1` on the visual LODs: every cutout face has its reverse twin (generated trees),
    /// so the renderer may cull back faces in every pass, shadows included.
    bool facePairs = true;
    /// The nearest N visual LODs say `shadowcoarser=1`: the renderer's shadow views cast them from the
    /// next coarser LOD (cull.wgsl), the main view keeps them.
    int shadowCoarser = 0;
    /// Species stands: cells of this size (m, 0 = off) each prefer one species group (label up to its last
    /// '_'); a tree takes its cell's group with probability clusterCohesion, else the plain weighted pick.
    float clusterSize = 0.0f;
    float clusterCohesion = 0.7f;
    /// Forest interior (0 = off): every visual LOD says `forestinterior=<height> <floor>`. The renderer
    /// scales the AMBIENT light of the block's trees from `floor` at the ground to 1 at `height` metres up
    /// (EngineWgpu FOREST-INTERIOR): the trunks and lower crowns under a closed canopy see little sky.
    float interiorHeight = 0.0f;
    float interiorFloor = 0.35f;
    /// The nearest visual LOD says `barkpom=1` (the renderer's BARK-POM, WGR_BARK_POM=1, marches its bark).
    bool barkPom = true;
    /// The nearest visual LOD says `lodfade=1`: the renderer dithers its hand-over to the next LOD per pixel
    /// (TREE-LOD-FADE, WGR_TREE_LOD_FADE=0 off) instead of popping the whole block.
    bool lodFade = true;
    /// TREE-LOD-CELLS (metres, 0 = off): the two nearest visual LODs gather their faces by (cell, texture) instead of
    /// by texture alone, every tree in the square cell of this size its trunk stands in. The renderer
    /// (EngineWgpu TREE-LOD-CELLS) bounds each section of a `lodfade` model's LOD 0 and 1, and the main view
    /// skips the sections outside the frustum or on the side of the fade band where every pixel of them would
    /// be rejected anyway: a 50 m block then draws its dense near level only for the trees near the camera.
    float lodCells = 0.0f;
    /// FOREST-PROXY (per-tree split): the block draws no tree geometry of its own near the camera. Its first
    /// visual LOD (`proxyonly=1`, `proxyground=<sink>`) holds one MLOD proxy per tree, naming a tree VARIANT model
    /// (`<proxyPrefix>\<label>_v<k>`, returned through BuildForestBlock's `variants`), so the renderer draws every
    /// tree as its own instance with its own LOD, frustum and occlusion test (EngineWgpu EmitGpuProxies). The
    /// proxy triangle carries yaw and lean as its frame and the tree's scale as the length of its short edge.
    /// A variant is one species' tree with one of `variants` baked crown asymmetries (not a rigid transform),
    /// its visual LODs taken by treeLods at `resolutions`. The block's second visual LOD, at voxResolution
    /// (`voxsource=1`), is the union of every tree's coarsest variant LOD: what FOREST-VOX bakes and hands over to.
    bool proxyTrees = false;
    std::string proxyPrefix = "op_forest_trees";
    int variants = 3;
    float voxResolution = 8.75f;
    /// TREES-QUALITY per-tree shape (0 = off): a lean of up to leanMaxDegrees toward a hashed direction
    /// (pivot at the trunk base), and a crown up to crownAsym wider on one horizontal axis than the other
    /// and pushed by up to crownAsym x its height / 10 toward a hashed side; both grow with height, so the
    /// trunk base stays where the Geometry LOD has it.
    float leanMaxDegrees = 0.0f;
    float crownAsym = 0.0f;
};

/// A tree's own shape on top of yaw and scale (ForestBlockOptions::leanMaxDegrees / crownAsym).
struct ForestTreeShape
{
    float lean = 0.0f;    ///< radians from vertical
    float leanDir = 0.0f; ///< radians about +y, the direction the top moves to
    float stretchX = 0.0f, stretchZ = 0.0f; ///< crown widening (fraction) at the top, in the tree's frame
    float shiftX = 0.0f, shiftZ = 0.0f;     ///< crown shift (fraction of the height) at the top
};

struct ForestBlockReport
{
    int trunks = 0;
    int trees = 0;
    std::vector<std::string> picks; ///< label per tree
    std::vector<size_t> triangles;  ///< per block visual LOD
    float ground = 0;               ///< the lowest trunk base in the stock frame
};

/// The stock block with its visual LODs replaced by the trees. `stock` is the block as MLODWriter::describe
/// gives it (from either loader); its non-visual LODs (resolution >= 1e3) are copied unchanged. Throws
/// std::runtime_error when the stock model has no Geometry LOD components or no tree has visual LODs.
MLOD::WriteModel BuildForestBlock(const MLOD::WriteModel& stock, const std::vector<ForestBlockTree>& trees,
                                  const ForestBlockOptions& options, ForestBlockReport* report = nullptr,
                                  std::vector<std::pair<std::string, MLOD::WriteModel>>* variants = nullptr);

/// Stable-gather the faces of a LOD without selections by (texture, material), in the order each pair
/// first appears.
void GroupForestFacesByTexture(MLOD::WriteLod& lod);

/// GroupForestFacesByTexture with a leading key: faces are gathered by (cell[face], texture, material), cells
/// in the order they first appear. `cell` has one entry per face.
void GroupForestFacesByCellAndTexture(MLOD::WriteLod& lod, const std::vector<uint32_t>& cell);

/// GROVE-SINGLES: a stock SINGLE tree or bush (`str smrk`, `str_liskac`, `ker listnac`, `o\tree\smrk_maly` ...)
/// with its visual LODs replaced by ONE generated tree, the way BuildForestBlock rebuilds a block: every
/// non-visual LOD (Geometry with its mass and `map` type, View and Fire Geometry, Memory, LandContact ...) is
/// kept verbatim, so collisions, AI view blocking, bullets and the map symbol are the stock model's. The tree
/// stands on the trunk of the stock Geometry LOD (its lowest component; without one, the centre of the stock
/// visual LOD 0's foot), upright, sized to the stock tree. The visual LODs carry the FOREST-PROXY variant
/// properties (facepairs, barkpom/lodfade on the nearest, forestcrowns, the tree's own clusterfoliage), so the
/// renderer draws it exactly like one tree of a Grove forest block.
struct SingleTreeOptions
{
    std::vector<int> treeLods = {0, 1, 2, 3};             ///< per output visual LOD, the tree's LOD it takes
    std::vector<float> resolutions = {0.2f, 0.8f, 2.0f, 6.0f};
    float sink = 0.1f;   ///< the tree's foot this far below the trunk's lowest point (m)
    float yaw = 0.0f;    ///< radians about +y (each placement has its own yaw anyway)
    float scale = 0.0f;  ///< > 0: this uniform scale, no fit
    bool fitHeight = true; ///< scale so the tree's top meets the stock visual LOD 0's top above the trunk base
    /// Also stretch x/z so the crown spans the stock visual LOD 0's horizontal box (bushes, hedge rows), each
    /// axis clamped to [1/maxWidthRatio, maxWidthRatio] of the uniform fit.
    bool fitWidth = false;
    float maxWidthRatio = 1.6f;
    /// HEDGE ROW: 0 = one tree on the trunk; N > 0 = N copies along the stock box's long horizontal axis (each on
    /// its own yaw); -1 = as many as the span holds with overlapping crowns (2..10). Rows are fitted as one crown.
    int row = 0;
    /// SNAG: only the bark faces of every level (a dead standing tree: `pahejl*`).
    bool bare = false;
    /// with fitWidth: one horizontal factor for x and z (no sideways stretch of the cards)
    bool fitIsotropic = false;
    int shadowCoarser = 0;
    bool groupByTexture = true, facePairs = true, barkPom = true, lodFade = true, forestCrowns = true;
    /// As BuildForestBlock: y moved so the trunk base is the origin, `autocenter=0` (x/z stay in the stock's
    /// centred frame, which is where the .wrp places the model).
    bool groundToOrigin = true;
};

struct SingleTreeReport
{
    int components = 0;      ///< Geometry LOD components of the stock model
    ForestTrunk trunk;       ///< the one the tree stands on (stock frame)
    float stockMin[3] = {0, 0, 0}, stockMax[3] = {0, 0, 0}; ///< stock visual LOD 0 box (stock frame)
    float treeHeight = 0;    ///< the tree's own LOD 0 top above its foot, before scaling
    float scale = 1, scaleX = 1, scaleZ = 1;
    float ground = 0;        ///< the trunk base in the stock frame (what groundToOrigin subtracts)
    std::vector<size_t> triangles; ///< per output visual LOD
};

/// The stock model's trunk and visual box (SingleTreeReport's stock fields) without building anything.
SingleTreeReport DescribeSingleStock(const MLOD::WriteModel& stock);

/// See SingleTreeOptions. Throws std::runtime_error when the tree has no visual LODs or the stock model none.
MLOD::WriteModel BuildSingleTree(const MLOD::WriteModel& stock, const MLOD::WriteModel& tree,
                                 const SingleTreeOptions& options, SingleTreeReport* report = nullptr);

/// Append `src` to `dst`, turned by `yaw` (radians, about +y), scaled by `scale` and moved by (x, y, z).
/// Points, normals, faces (UVs and both channels kept), the second-UV flag; selections and properties
/// are not copied.
void AppendTransformedLod(MLOD::WriteLod& dst, const MLOD::WriteLod& src, float yaw, float scale, float x, float y,
                          float z, const ForestTreeShape& shape = {});

} // namespace Poseidon::Asset::Formats::Procedural
