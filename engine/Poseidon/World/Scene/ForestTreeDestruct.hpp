// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// FOREST-DESTRUCT: the trees inside a forest block fall one by one, as single trees do.
//
// A forest block (`les ctverec pruchozi_t1` & co.) is ONE object whose Geometry LOD holds one convex
// component per trunk. Since FOREST-PROXY / Grove every visual tree of the block stands on one of those
// trunks (ForestBlock.cpp: one tree per `ComponentXX`, no extra trees), and the renderer draws each as its
// own instance. So "tree i" of a block is Geometry component i:
//
// - damage: ForestPlain::DoDammage spreads a hit over the trunks with the stock Object::DoDammage falloff
//   (direct hits to the nearest trunk, explosions to every trunk in reach); a trunk at total damage 1 falls.
//   Static-object damage already reaches every machine (Object::LocalDammage -> AskForDammage relay), and
//   the per-tree result depends only on the message (no random numbers), so every client fells the same
//   trees the same way. The server keeps the static damage messages for late joiners.
// - collision: a fallen trunk's Geometry and Fire Geometry components stop nothing any more
//   (Object::_partsRemoved + ComponentRemoved in ObjectIntersect.cpp), like a stock fallen tree.
// - look: the tree's proxy instance turns about its trunk base over FallSeconds (Engine::
//   SceneObjectPartTreeChanged -> EngineWgpu re-poses that one child; nothing else is uploaded).
// - save: ForestPlain::Serialize writes the damage and fall state of a damaged block.
//
// Cost while nothing is destroyed: one bit test per forest-block intersection; no memory but the
// ForestPlain::_trees pointer. OP_FOREST_DESTRUCT=0 turns it off.

#include <cstdint>
#include <vector>

#include <Poseidon/Foundation/Math/Math3D.hpp>
#include <Poseidon/World/Scene/TreeFallMath.hpp>

namespace Poseidon
{
class ForestPlain;
class LODShape;
class Object;
class EntityAI;

namespace ForestDestruct
{
struct ShapeTrees;
}

/// TREE-FALL: one felled tree's plan and body (TreeFallMath). Present only for a tree that is down.
struct ForestTreeBody
{
    TreeFallMath::PlanBytes bytes;
    TreeFallMath::Params params;
    TreeFallMath::Body body;
    float height = 0.0f; ///< the tree's height used for the plan (trunk component height); 0 = no body
    float acc = 0.0f;    ///< time not yet integrated (the body steps by TreeFallMath::FixedStep)
};

struct ForestTreeState
{
    const ForestDestruct::ShapeTrees* trees = nullptr; ///< the block shape's trunk table (TreesOf)
    std::vector<float> damage;   ///< per tree, 0..1 (falls at 1)
    std::vector<uint8_t> phase;  ///< 0 standing, 1..255 falling, 255 down
    std::vector<uint8_t> yaw;    ///< fall direction in the block's model xz, 256 steps
    int falling = 0;             ///< trees with 0 < phase < 255
    std::vector<ForestTreeBody> bodies; ///< TREE-FALL: per tree, filled when it falls (empty with OP_TREE_FALL=0)
};

namespace ForestDestruct
{
/// OP_FOREST_DESTRUCT (default on; 0 = forest blocks take no damage, as before)
bool Enabled();
/// TREE-FALL (OP_TREE_FALL, default on; 0 = the stock turn of FOREST-DESTRUCT: the whole tree about its base).
bool TreeFallEnabled();
/// Seconds a tree takes from upright to the ground.
constexpr float FallSeconds = 2.6f;
/// Angle (radians) a fallen tree ends at: not quite flat, its crown rests on the ground.
constexpr float FallAngle = 1.48f;

/// One trunk of a block shape (Geometry component), model space.
struct Trunk
{
    float x, z, y0, y1, r;
};
/// The trunks of a forest shape and which Fire/View Geometry components belong to which trunk. Null when
/// the shape is no per-tree forest (fewer than 8 trunk-sized Geometry components).
struct ShapeTrees
{
    std::vector<Trunk> trunks;
    int geomLevel = -1;
    int fireLevel = -1;
    int viewLevel = -1;
    std::vector<int16_t> fireTree; ///< Fire Geometry component -> tree, -1 = not a trunk
    std::vector<int16_t> viewTree; ///< View Geometry component -> tree, -1 = not a trunk
};
const ShapeTrees* TreesOf(LODShape* shape);

/// The nearest standing-or-not trunk to model xz within `reach` m, -1 = none.
int NearestTrunk(const ShapeTrees& st, float x, float z, float reach);

/// A vehicle of `vehMass` kg ran into a static object at the model-space contact point with squared
/// speed `dSpeed`: when `obj` takes part damage (a forest block), the struck trunk takes the stock
/// tree-collision damage as if it weighed TreeMass(), and true is returned (the caller then treats the
/// contact as a tree's: soft). False = not a forest block, the caller's stock path applies.
bool VehicleContact(Object* obj, EntityAI* vehicle, Vector3Par contactModel, float vehMass, float dSpeed);
/// The mass a vehicle meets in one forest tree (OP_FOREST_TREE_MASS, default 3000 kg).
float TreeMass();

/// Blocks with falling trees are advanced here (World::SimulateVehicles).
void Simulate(float deltaT);
void StartFalling(ForestPlain* block);
void Forget(ForestPlain* block);

/// Counters for the test harness / log (trees felled this mission, blocks currently animating).
struct Stats
{
    int felled = 0;
    int fallingBlocks = 0;
    int damagedBlocks = 0;
    double simMicros = 0.0; ///< time spent in Simulate while trees were falling
    int simFrames = 0;      ///< Simulate calls that had falling trees
};
Stats GetStats();
void CountFelled();
void CountDamagedBlock(int delta);
} // namespace ForestDestruct
} // namespace Poseidon
