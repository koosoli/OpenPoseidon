#pragma once

// MLOD -> ODOL v7 export (PoseidonTools `model convert`), shared with its round-trip test.
//
// Two rules make an exported ODOL draw like the MLOD it came from:
//   1. Read the MLOD the way the GAME reads it. An all-SP3X MLOD goes through the legacy
//      LODShape loader (ShapeDraw.cpp, LOAD-005 / AST-018), a P3DM one through ModelCache and
//      ShapeAdapter. Converting an SP3X file through the adapter compiled a shape the game never
//      builds from that file.
//   2. Refuse what ODOL v7 cannot hold instead of writing it truncated: indices are 16-bit
//      (signed on the engine's own reader), so a LOD holds at most 32767 vertices and a named
//      selection can name faces up to index 32767.

#include <string>
#include <vector>

namespace Poseidon
{
class LODShape;
class LODShapeWithShadow;

// The largest vertex / point / selected-face index ODOL v7 can carry.
constexpr int OdolV7MaxIndex = 32767;

// One line per LOD that does not fit ODOL v7 ("LOD 3 (roadway): 41210 vertices, at most 32767 ...").
// Empty when the shape can be written.
std::vector<std::string> CheckOdolV7Limits(const LODShape& shape);

// Load an MLOD for export along the game's own route (rule 1 above). Null and `error` set on failure.
LODShapeWithShadow* LoadMlodLikeGame(const std::string& path, std::string* error);

// Readable name of a LOD resolution ("1.000", "geometry", "roadway", ...).
std::string OdolLodName(float resolution);
} // namespace Poseidon
