// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// BREAK-MAT-1: the engine's side of StructureMaterial.hpp -- the tables from the content pack, the addon config,
// a cache per texture, the log. StructureMaterial.cpp.
//
// Switches (environment):
//   OP_BUILDING_MATERIALS=0  the material decides nothing: the 2001 file-name guess for the chips, every material
//                            breached and worn like masonry (the behaviour before BREAK-MAT-1)
//   OP_FRACTURE_TRACE=1      one log line per hit: texture, class, source, what the round did
//   OP_BUILDING_BREACH=0     BuildingBreach as a whole off (marks, wear, holes, chunks) -- BuildingBreach.cpp

#include <Poseidon/World/Effects/ImpactDebris.hpp>
#include <Poseidon/World/Effects/StructureMaterial.hpp>

namespace Poseidon
{
class Object;
class Texture;

namespace StructureMaterial
{
/// OP_BUILDING_MATERIALS (default on).
bool Enabled();
/// OP_FRACTURE_TRACE=1.
bool Trace();
/// The tables (Oli's, MrDudeX's, CfgOpMaterials), read on first use. Missing pack: empty tables, the rules stand.
const Tables& Loaded();
/// The material of `object`'s face with `texture` (the visible face at the hit; may be null), `u`/`v` the UV
/// there (<0 unknown). Cached per (texture, model, class); each new texture is logged once as
/// `STRUCTMAT <texture> -> <class> (<source>[, unsure])`.
Info ResolveFace(const Object* object, Texture* texture, float u = -1.0f, float v = -1.0f);
/// The impact model's material for a class (the chips, sparks and dust of ImpactDebris).
ImpactDebris::Material ToImpact(Class c);
} // namespace StructureMaterial
} // namespace Poseidon
