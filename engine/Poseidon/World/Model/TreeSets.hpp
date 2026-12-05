#pragma once

// The tree versions the dev panel's Foliage tab switches between (owner, 2026-11-08: "make trees
// exchangeable with all our different versions of trees we made").
//
// Every version is a set of models.json opt-ins that ModelCache resolves ONCE, the first time a model
// is loaded (ModelRedirect): the redirect table, the model cache and the GPU registrations are all
// keyed on the stock name, so a live switch would have to tear down every placed forest block and
// tree. The choice is therefore persisted (graphics.cfg "treeSet") and seeded into the environment at
// boot (GameApplication SeedRendererEnvFromGraphicsConfig), i.e. it APPLIES ON THE NEXT GAME START.
//
// Header-only and free of engine state so the mapping can be unit-tested.

namespace Poseidon::TreeSets
{
enum Set : int
{
    kPackDefault = -1, ///< leave every variable alone: ModelCache's own defaults (kDefaultOn)
    kStock = 0,        ///< OP_HEDGES=0: no pack model redirects at all (also hedges and the forest-floor scatter)
    kSwv = 1,          ///< the visual pack's SW Vegetation trees and forest blocks only
    kProcedural = 2,   ///< + the forest upgrade's own trees for the stock tree models (OP_TREES)
    kForestBlocks = 3, ///< + the forest blocks rebuilt from generated trees (OP_FOREST_TREES)
    kFab = 4,          ///< + the Fab (Megaplants-form) trees for the stock trees (OP_FAB_TREES)
    kGrove = 5,        ///< + the forest blocks as Grove Studio trees (OP_GROVE_TREES, the default since 2026-11-15)
    kCount = 6
};

/// The manifest a set needs mounted to mean anything (nullptr = always available).
inline const char* RequiredManifest(int set)
{
    switch (set)
    {
    case kSwv: return "op_ground_materials\\models.json";
    case kProcedural: return "op_forest_upgrade\\models.json";
    case kForestBlocks: return "op_forest_trees\\models.json";
    case kFab: return "op_fab_trees\\models.json";
    case kGrove: return "op_grove_trees\\models.json";
    default: return nullptr;
    }
}

inline const char* Label(int set)
{
    switch (set)
    {
    case kStock: return "Stock OFP (no pack models)";
    case kSwv: return "SW Vegetation (visual pack only)";
    case kProcedural: return "SWV + procedural trees (OP_TREES)";
    case kForestBlocks: return "SWV + procedural + generated forest blocks (OP_FOREST_TREES)";
    case kFab: return "SWV + procedural + Fab Megaplants trees (OP_FAB_TREES)";
    case kGrove: return "SWV + procedural + Grove Studio forest (OP_GROVE_TREES, default)";
    default: return "Pack defaults (no override)";
    }
}

struct EnvPin
{
    const char* name;
    const char* value;
};

/// The environment a set pins. Returns the number of pins written to `out` (at most 4); 0 for
/// kPackDefault and unknown values.
inline int EnvFor(int set, EnvPin out[4])
{
    switch (set)
    {
    case kStock:
        out[0] = {"OP_HEDGES", "0"};
        return 1;
    // Grove is on by default (ModelCache kDefaultOn), so every other set pins it off explicitly.
    case kSwv:
        out[0] = {"OP_TREES", "0"};
        out[1] = {"OP_FOREST_TREES", "0"};
        out[2] = {"OP_FAB_TREES", "0"};
        out[3] = {"OP_GROVE_TREES", "0"};
        return 4;
    case kProcedural:
        out[0] = {"OP_TREES", "1"};
        out[1] = {"OP_FOREST_TREES", "0"};
        out[2] = {"OP_FAB_TREES", "0"};
        out[3] = {"OP_GROVE_TREES", "0"};
        return 4;
    case kForestBlocks:
        out[0] = {"OP_TREES", "1"};
        out[1] = {"OP_FOREST_TREES", "1"};
        out[2] = {"OP_FAB_TREES", "0"};
        out[3] = {"OP_GROVE_TREES", "0"};
        return 4;
    case kFab:
        out[0] = {"OP_TREES", "1"};
        out[1] = {"OP_FOREST_TREES", "0"};
        out[2] = {"OP_FAB_TREES", "1"};
        out[3] = {"OP_GROVE_TREES", "0"};
        return 4;
    case kGrove:
        out[0] = {"OP_TREES", "1"};
        out[1] = {"OP_FOREST_TREES", "0"};
        out[2] = {"OP_FAB_TREES", "0"};
        out[3] = {"OP_GROVE_TREES", "1"};
        return 4;
    default: return 0;
    }
}

/// Which set a process is running with, from the resolved opt-ins (ModelCache::OptInEnabled) and
/// whether OP_HEDGES=0 turned every redirect off. Fab wins over Grove and the forest blocks for display,
/// and Grove over the forest blocks (its manifest loads last, so it wins for the blocks both name): a
/// mixed state is not one of the panel's choices.
inline int FromFlags(bool redirectsOff, bool trees, bool forestTrees, bool fabTrees, bool groveTrees = false)
{
    if (redirectsOff)
        return kStock;
    if (fabTrees)
        return kFab;
    if (groveTrees)
        return kGrove;
    if (forestTrees)
        return kForestBlocks;
    return trees ? kProcedural : kSwv;
}
} // namespace Poseidon::TreeSets
