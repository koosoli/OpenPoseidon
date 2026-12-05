// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// PTREE-001 -- procedural trees written as MLOD models the engine loads like any authored tree.
//
// The growth model is a port of dgreenheck/ez-tree (MIT, (c) 2024 Daniel Greenheck; see
// content/default-packs/visual/third-party/ez-tree/LICENSE): a trunk grown section by section --
// each section's frame perturbed by its level's gnarliness, twisted, and bent toward a growth
// force -- with children spawned stratified along the parent and leaf cards on the last level.
// Its JSON presets load unchanged (LoadTreeParamsJson), so a tree designed in the eztree.dev
// web editor can be exported and fed straight to `PoseidonTools tree generate --params`.
//
// What this adds for a game engine (the earlier attempts are the reason; see the two notes at
// the bottom of this header):
//   * metres: the grown tree is scaled to a target height, bark tiled in metres;
//   * rotation-minimising branch frames (parallel transport) instead of per-ring Euler frames,
//     so the bark does not twist and coarser LODs that skip rings keep their shape;
//   * branch collars: a child swells where it leaves its parent and starts inside it;
//   * a developmental leaf-size gradient (younger, smaller leaves toward a shoot's tip) and an
//     optional golden-angle phyllotaxis -- ideas from HypeDriven/trees' botany, reimplemented;
//   * BRANCH-WIND in the second UV set ((phase, -3 - weight), frame.wgsl branch_sway_at): every
//     scaffold limb swings on its own phase, its weight rising along the limb; an evergreen
//     tree's leaf faces carry the phase + kEvergreenPhaseMark, so the seasons leave them alone;
//   * silhouette-fitted leaf cards: the leaf texture's alpha is enclosed by a convex polygon of
//     at most N corners instead of a quad, so the alpha-tested pixels that discard -- the cost
//     the earlier generated trees were rejected for -- are cut where the card is empty;
//   * foliage-aware cluster LODs: coarser levels do not thin leaves at random but merge
//     spatially coherent clusters (Morton order) into one larger card each, while the wood
//     drops orders, rings and sides;
//   * the gameplay LODs OFP needs: a convex trunk Geometry component with mass, a View
//     Geometry over the crown (AI cannot see through it), a Fire Geometry around the trunk, and
//     `map`, `dammage`, `autocenter` named properties on every LOD.
//
// Lessons kept from scripts/default-content/generate_trees.py (2026-11-01): +5.7 ms GPU over
// stock, mostly the many DISTANT trees whose last LOD had 2k triangles where a stock tree has
// ~80, and alpha-prepass overdraw. So the last LOD here is a few dozen cards, LOD 0 and 1 cast no
// shadow (`lodnoshadow`, the cascades draw LOD 2), and TreeReport measures the card area that
// the alpha test has to shade so variants can be compared before they reach the game.

#include <Poseidon/Asset/Formats/P3D/MLODWriter.hpp>

#include <cstdint>
#include <string>
#include <vector>

namespace Poseidon::Asset::Formats::Procedural
{

struct TreeVec3
{
    float x = 0.0f, y = 0.0f, z = 0.0f;
};

// One branch level of ez-tree's TreeOptions.branch (index 0 is the trunk).
struct TreeLevelParams
{
    float angle = 0.0f; // degrees from the parent (unused for the trunk)
    int children = 0;   // children spawned on a branch of this level
    float gnarliness = 0.0f;
    float length = 1.0f;
    float radius = 0.1f;
    int sections = 4;
    int segments = 4;
    float start = 0.0f; // where along the parent children of this level start (0..1)
    float taper = 0.7f;
    float twist = 0.0f;
};

struct TreeParams
{
    std::string name = "tree";
    uint32_t seed = 0;
    bool evergreen = false;
    int levels = 3;
    TreeLevelParams level[4];
    TreeVec3 forceDirection{0.0f, 1.0f, 0.0f};
    float forceStrength = 0.01f;

    // leaves (ez-tree TreeOptions.leaves)
    std::string leafType = "oak";
    bool leafDouble = true;  // crossed cards
    float leafAngle = 10.0f; // degrees
    int leafCount = 1;
    float leafStart = 0.0f;
    float leafSize = 2.5f;
    float leafSizeVariance = 0.7f;
    std::string barkType = "oak";

    // --- engine additions ------------------------------------------------------------------
    float targetHeight = 0.0f;    // metres; 0 keeps ez-tree units (one unit = one metre)
    float tipLeafShrink = 0.35f;  // leaves at a shoot's tip are this much smaller (0 = off)
    bool goldenAngle = false;     // children and leaves at 137.5 degree spacing instead of shuffled slots
    float collar = 0.45f;         // radius swell where a branch leaves its parent (0 = off)
    std::string mapType = "tree"; // the `map` named property: tree, small tree, bush
    // TREES-QUALITY root flare: the trunk swells toward the ground, radius x (1 + rootFlare) at the base,
    // falling off over rootFlareHeight metres, in rootFlareLobes buttress lobes. 0 = off (a straight cylinder).
    float rootFlare = 0.0f;
    float rootFlareHeight = 0.6f;
    int rootFlareLobes = 5;
};

// One visual LOD's meshing detail. Defaults are LOD 0.
struct TreeLodDetail
{
    float resolution = 1.0f;      // the LOD's resolution value (relative to TreeBuildOptions::baseResolution)
    int maxBranchLevel = 3;       // branches above this level are dropped
    float minBranchRadius = 0.0f; // metres; thinner branches are dropped (their leaves stay)
    int sectionStride = 1;        // keep every Nth ring (first and last always kept)
    float segmentFactor = 1.0f;   // radial sides multiplier, min 3
    float leafShare = 1.0f;       // fraction of cards kept, as merged clusters
    float leafCoverage = 0.85f;   // how much of a cluster's leaf area its one card restores (1 = all)
    bool leafDouble = true;       // crossed cards (when the tree has them)
    bool castShadow = true;       // false writes lodnoshadow=1
    bool individual = false;      // INDIVIDUAL LEAVES: every spray becomes a twig of separate leaves
    int cardCorners = 0;          // this LOD's card outline corners (3..16); 0 = TreeBuildOptions::cardCorners
    int trunkSides = 0;           // > 0: the trunk (level 0) has at least this many radial sides
    int trunkStride = 0;          // > 0: the trunk keeps every Nth ring (instead of sectionStride)
    int limbSides = 0;            // > 0: first-order limbs (level 1) have at least this many radial sides
    float leafKeep = 1.0f;        // LEAF-THIN: share of the individual leaves kept, enlarged to the same total area
};

// SEASON-LEAVES (veg_sway.wgsl season_leaf_gone, gpu_driven.wgsl autumn colour): the leaf faces of an
// evergreen tree (preset type "evergreen": the pines, bush_3) carry their BRANCH-WIND phase plus this
// whole number in u1, so autumn and winter neither drop nor colour them. Whole turns of the phase, so
// the wind (sin of 2 pi u) moves them exactly as before; the renderer reads u1 >= 32 as "evergreen".
inline constexpr float kEvergreenPhaseMark = 64.0f;

struct TreeBuildOptions
{
    std::string leafTexture; // as written into the faces, e.g. "procedural\\trees\\oak_leaves_ca.paa"
    std::string barkTexture;
    // The leaf texture's alpha (RGBA8, row 0 = image top) to fit the card outline to. Empty =
    // plain quads. The stem is at the image's bottom centre, as in ez-tree's leaf sheets.
    std::vector<uint8_t> leafRgba;
    int leafWidth = 0;
    int leafHeight = 0;
    int cardCorners = 8; // the fitted outline's corner count (3..16; 4 = quad)
    // Where the stem enters the sheet (card space: x 0..1 left to right, y 0..1 bottom to top)
    // and how far the card is turned in its own plane so the spray points along the shoot.
    // ez-tree's sheets: (0.5, 0), 0 degrees. Tree It's diagonal sprays: (0, 0), -45 degrees.
    float leafAnchorX = 0.5f;
    float leafAnchorY = 0.0f;
    float leafSpinDegrees = 0.0f;
    float baseResolution = 1.0f;
    std::vector<TreeLodDetail> lods; // empty = DefaultTreeLods()
    float barkTileMetres = 1.2f;     // one bark texture repeat per this many metres
    float geometryMass = 500.0f;     // kg over the Geometry LOD (XobConvert's tree class)
    // Winding/normal convention. false (default) = this engine's: normals pointing INTO the
    // surface and the winding reversed with them (XobConvert fact 6; confirmed for trees by an
    // in-game A/B on 2026-11-05 -- outward normals left the crown flat and the bark unlit).
    // true = right-hand winding with outward normals, for inspection.
    bool outwardNormals = false;
    // The leaf texture is a 2x2 atlas of the same sheet at four brightnesses (top-left
    // brightest, then top-right, bottom-left, bottom-right); a card takes a darker tile the lower
    // and deeper in the crown it hangs (older, shaded leaves). 1 = a single sheet.
    int toneTiles = 1;
    bool gameplayLods = true; // Geometry / View Geometry / Fire Geometry

    // INDIVIDUAL LEAVES (owner, 2026-11-05: "we want individual leaves"). The nearest LOD hangs
    // every spray as a twig carrying leavesPerSpray separate leaves, each a small polygon fitted
    // to the single-leaf texture's alpha (so almost nothing is discarded), folded along its midrib,
    // with normals bent toward the crown ellipsoid and its own wind weight. Coarser LODs stay
    // cluster cards (Arma 3 and Reforger use cards everywhere; the leaves are for the near range).
    // Empty lods + individualLeaves = DefaultTreeLods() with the resolutions doubled and an
    // individual-leaf LOD 0 in front.
    bool individualLeaves = false;
    int leavesPerSpray = 6;
    float leafLength = 0.12f; // metres, a mature leaf; younger leaves toward the twig tip are smaller
    std::string singleLeafTexture;
    std::vector<uint8_t> singleLeafRgba; // the single leaf, stem at the bottom centre, as the sheets
    int singleLeafWidth = 0;
    int singleLeafHeight = 0;
    int singleLeafCorners = 5;
    int singleLeafToneTiles = 1;
    float individualShare = 1.0f;  // share of the sprays (cluster-merged) that carry separate leaves
    float hybridCardShare = 0.0f;  // > 0: the leaf LOD also keeps this share of spray cards as the crown's body
    // SOLSTICE-LEAVES (owner, 2026-11-08: "porte Baeume von SamG-Coder/solstice wo jedes Blatt eine einzelne
    // Geometrie ist"): > 0 meshes every leaf as Solstice does (MIT, github.com/SamG-Coder/solstice,
    // solstice-procgen foliage/tree.rs add_leaf) -- a stalk point, two rows at 0.32 and 0.68 of the length
    // folded along the midrib, and a tip curling down: 8 vertices, 8 triangles a side. The outline is in
    // the GEOMETRY, inside the drawn blade (SolsticeLeafHalfWidth), so the alpha test discards nothing.
    // 1 broadleaf, 2 birch. 0 = the single-leaf polygon fitted to the texture's alpha.
    int leafProfile = 0;
    // LEAF-THIN (solstice-builder thin.rs, Nanite's area-preserving foliage simplification): > 0 puts this many
    // more individual-leaf LODs behind the first, at resolutions 2, 4, ..., each keeping half the leaves of the
    // one before -- chosen by a hash of each leaf, so every level's set is inside the last -- and enlarging
    // the survivors so the crown's leaf area stays the same: across the leaf first, until it is as wide as
    // it is long, then evenly. A spray whose leaves all went loses its twig; from a quarter on a Solstice
    // leaf drops to one row (4 triangles a side). The card LODs start beyond the last of them.
    int leafThinLevels = 0;
    float leafAspect = 0.5f; // the leaf's widest, as a share of its length (Solstice Leaves::width)
    // `op_licence` named property on every LOD (the development guidelines rule 1g: "fab-standard" for a tree whose form
    // comes from Fab content; PoseidonTools then refuses to export the compiled model). Empty = none.
    std::string licence;
    // TREES-QUALITY per-LOD overrides of the LODs (index = visual LOD; missing or <= 0 = keep). A forest block
    // shows a tree's LOD 2 next to the camera, so a round trunk and a full crown there need their own values.
    std::vector<int> trunkSides;
    std::vector<int> trunkStride;
    std::vector<float> leafShare;
    std::vector<float> leafCoverage;
    std::vector<int> limbSides;
    // TREES-QUALITY round 4: > 0 = only this share of a LOD's cards, the deepest by crown-depth tone, take
    // the darker tone tiles (1..3, by depth among them); the rest -- the sunlit outer shell -- take tile 0.
    // 0 = the tile is the tone itself (tone x 4), as before.
    float toneDarkShare = 0.0f;
};

struct TreeLodReport
{
    float resolution = 0.0f;
    int triangles = 0;
    int woodTriangles = 0;
    int leafCards = 0;         // one-sided cards (a crossed card counts twice)
    int individualLeaves = 0;  // separate leaves (the INDIVIDUAL LEAVES LOD)
    float leafCardArea = 0.0f; // m^2 of one-sided card polygons (the alpha-test fill per view)
    float leafQuadArea = 0.0f; // the same cards as unfitted quads, for comparison
};

struct TreeReport
{
    float height = 0.0f;
    TreeVec3 boundsMin, boundsMax;
    int branches = 0;
    int leaves = 0;
    float cardFill = 1.0f; // fitted outline area / quad area
    std::vector<TreeLodReport> lods;
};

//! The default visual LODs: full, ~40 %, ~15 %, ~6 %, a last one of a few dozen cards.
std::vector<TreeLodDetail> DefaultTreeLods();

//! Built-in presets: ez-tree's (oak/ash/aspen/pine small|medium|large, bush_1..3).
std::vector<std::string> TreePresetNames();
bool LoadTreePreset(const std::string& name, TreeParams& out, std::string& error);

//! ez-tree preset / web-editor export JSON. Unknown keys are ignored; an `engine` object may
//! carry the engine additions (targetHeight, tipLeafShrink, goldenAngle, collar, mapType).
bool LoadTreeParamsJson(const std::string& json, TreeParams& out, std::string& error);

//! Encloses the texture's alpha (>= 128) in a convex polygon of at most `corners` corners, in
//! card space: x across the card 0..1 (left to right), y up the card 0..1 (0 = the image's
//! bottom row, where the stem is). Counter-clockwise. A full quad when nothing is covered.
std::vector<TreeVec3> FitCardOutline(const std::vector<uint8_t>& rgba, int width, int height, int corners);

// FAB-TREES (owner, 2026-11-06: the Megaplants trees' form with our own textures). A skeleton that
// comes from outside instead of from growth: the wind joints of a scanned or authored tree as
// branches of tube sections, and its twig placements as sprays (cards). scripts/default-content/
// convert_fab_trees.py reads both from a Megaplants USD on the owner's machine. Everything after
// the skeleton -- metres, wood LODs, cluster cards, wind, seasons, gameplay LODs -- is this
// generator's, so such a tree costs what a grown one with the same counts costs.
struct TreeSkeletonSection
{
    TreeVec3 origin;
    TreeVec3 direction{0.0f, 1.0f, 0.0f}; // along the branch (normalised on load)
    float radius = 0.0f;                  // metres
};
struct TreeSkeletonBranch
{
    std::vector<TreeSkeletonSection> sections; // at least two, base first
    int level = 0;                             // 0 = the trunk; LODs drop levels above their maxBranchLevel
    int segments = 6;                          // radial sides at LOD 0 before the LOD's segment factor
    int parent = -1;                           // index of an EARLIER branch (parents first), -1 for the trunk
    bool continuation = false;                 // grows on out of its parent's end (no collar)
    float attach = 0.0f;                       // fraction along the parent where it starts
};
struct TreeSkeletonLeaf
{
    TreeVec3 origin;                   // where the spray's stem enters it (the card's anchor)
    TreeVec3 axis{0.0f, 1.0f, 0.0f};   // up the card: from the stem toward the spray's tip
    TreeVec3 normal{0.0f, 0.0f, 1.0f}; // the card's face (made perpendicular to axis on load)
    float size = 1.0f;                 // card edge, metres
    int branch = -1;                   // the branch it hangs on (wind phase and weight)
    float along = 1.0f;                // where along that branch, 0..1
};
struct TreeSkeletonInput
{
    std::vector<TreeSkeletonBranch> branches;
    std::vector<TreeSkeletonLeaf> leaves;
    // Horizontal stretch about the trunk's base (x and z times this, heights kept): a forest-grown tree is far
    // narrower than OFP's open-grown stock trees (Megaplants beech 0.35 wide per metre of height, the stock str buk
    // 0.92), so a crown can be widened a little toward the tree it replaces. Directions and card frames follow the
    // stretch; card sizes and radii do not.
    float spread = 1.0f;
};

//! {"branches":[{"parent":-1,"level":0,"segments":10,"continuation":false,"attach":0,
//!   "sections":[[x,y,z, dx,dy,dz, radius], ...]}, ...],
//!  "leaves":[[x,y,z, ax,ay,az, nx,ny,nz, size, branch, along], ...]}  -- metres, y up.
bool LoadTreeSkeletonJson(const std::string& json, TreeSkeletonInput& out, std::string& error);

//! Grows the tree and writes every LOD. Deterministic for a given params + options. With a
//! `skeleton` the tree is not grown: that skeleton is meshed instead (params still give the
//! target height, crossed cards, collar and map type; tip leaf shrink is not applied).
MLOD::WriteModel BuildTreeModel(const TreeParams& params, const TreeBuildOptions& options, TreeReport* report = nullptr,
                                const TreeSkeletonInput* skeleton = nullptr);

//! The first `count` values of ez-tree's RNG for `seed` (rng.js), for the fidelity test.
std::vector<float> EzTreeRngSequence(uint32_t seed, size_t count);

//! Prepares a leaf sheet for the alpha test: alpha thresholded to 0/255 (a soft alpha would
//! classify as Blend and leave the retained cutout pass, PAADecoder ClassifyAlpha) and colour
//! pushed into the clear texels so mips do not pull leaf edges toward the background.
void PrepareLeafTexture(std::vector<uint8_t>& rgba, int width, int height);

// Solstice's leaf outline (foliage/leaf.rs LeafKind::half_width): half the width at s (0 stalk .. 1 tip) as
// a share of the full width, s^a (1-s)^b scaled to 0.5 at the widest. profile 1 broadleaf, 2 birch.
float SolsticeLeafHalfWidth(int profile, float s);

} // namespace Poseidon::Asset::Formats::Procedural
