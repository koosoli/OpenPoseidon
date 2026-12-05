#pragma once

#include <Poseidon/Core/Types.hpp>
#include <Poseidon/Graphics/Core/MeshVertex.hpp>
#include <Poseidon/Foundation/Containers/Array.hpp>

namespace Poseidon
{
class Shape;

namespace render::mesh
{

struct MeshSection
{
    int beg, end;             // fan index range [beg, end)
    int begVertex, endVertex; // referenced vertex range [begVertex, endVertex)
};

// Fan-triangulated index count over every face (N-gon -> (N-2)*3).
int CountIndices(const Shape& src);

// `out` must hold src.NVertex() entries.
void BuildVertices(const Shape& src, SVertex* out);

// Like BuildVertices but reads the UNDEFORMED positions/normals (OrigPos/OrigNorm)
// instead of the current animated ones. Used by the wgpu backend to upload one shared
// base mesh for terrain-conformed vegetation, then re-conform per instance on the GPU.
// Requires src.OriginalPosValid() (SaveOriginalPos already called).
void BuildOrigVertices(const Shape& src, SVertex* out);

// `out` must hold CountIndices(src) entries.
void BuildIndices(const Shape& src, VertexIndex* out);

void BuildSections(const Shape& src, AutoArray<MeshSection>& out);

// VCACHE-ORDER: reorders the triangles inside each section's index range of `indices` (as built by
// BuildIndices + BuildSections) for the post-transform vertex cache (Forsyth's linear-speed algorithm, 32
// entries). The same triangles and the same section ranges; only their order changes, so a depth-tested
// opaque or cutout section draws the same image with fewer vertex shader invocations. Never for blended
// sections (their order is their look). Deterministic. Returns the triangles moved.
size_t OptimizeSectionVertexCache(VertexIndex* indices, const AutoArray<MeshSection>& sections);
// True only if every actual referenced corner in this nonempty section came
// from an authored tangent frame. Unreferenced invalid vertices are irrelevant.
bool HasAuthoredSectionTangentFrame(const Shape& src, int section);

} // namespace render::mesh
} // namespace Poseidon
