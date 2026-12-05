
#include <Poseidon/Core/Application.hpp>
#include <Poseidon/Graphics/Rendering/Shape/Shape.hpp>
// #include <Poseidon/Graphics/Core/Engine.hpp>
#include <Poseidon/World/Terrain/Landscape.hpp>
#include <Poseidon/World/Entities/Vehicles/Plane.hpp>
#include <Poseidon/Foundation/Math/PolyClip.hpp>
#include <utility>
#include <vector>
#include <cmath>
#include <Poseidon/Foundation/Common/FltOpts.hpp>
#include <Poseidon/Foundation/Containers/Array.hpp>
#include <Poseidon/Foundation/Containers/StaticArray.hpp>
#include <Poseidon/Foundation/Containers/StreamArray.hpp>
#include <Poseidon/Foundation/Framework/Log.hpp>
#include <Poseidon/Foundation/Math/Math3D.hpp>
#include <Poseidon/Foundation/Math/Math3DP.hpp>
#include <Poseidon/Foundation/Math/MathDefs.hpp>

namespace Poseidon
{

/*
\patch_internal 1.17 Date 08/14/2001 by Ondra
- Fixed: selection were kept for shadows and roadsplits,
but they got corrupted. This caused Assert in debug build,
othewise it should be harmless.
*/

void Shape::SurfaceSplit(const Landscape* land, const Matrix4& toWorld, float y, float useOrigY)
{
    // Cut every face along the terrain's cells and triangle diagonals (in world space), then
    // fit all vertices to the landscape.
    SplitFacesToGrid(toWorld, TerrainGrid);

    Matrix4 fromWorld(MInverseGeneral, toWorld);
    for (int i = 0; i < NPos(); i++)
    {
        Vector3& pos = SetPos(i);
        Vector3 wPos(VFastTransform, toWorld, pos);
        float oy = y + pos.Y() * useOrigY;
        // Malprave terrainHole6: down in a terrain hole the surface is the hole's roadway under the object
        wPos[1] = land->DecalSurfaceY(wPos[0], wPos[2], toWorld.Position().Y()) + oy;
        pos.SetFastTransform(fromWorld, wPos);
    }

    // unmark all splitting hints
    for (int ii = 0; ii < NVertex(); ii++)
    {
        SetClip(ii, Clip(ii) & ~ClipLandMask);
    }
}

// ROAD-LOAD: the face cutting half of SurfaceSplit, on its own. `toWorld` places the shape in the
// space whose x/z grid lines of spacing `grid` (and the cell diagonals) every face is cut along;
// with the identity it subdivides a model in its own space. Vertex positions are not moved and the
// ClipLand hints are kept -- new vertices inherit the hints both ends of their edge share
// (Interpolate) -- so a ClipLandOn road stays ClipLandOn, now with a vertex at least every `grid`.
void Shape::SplitFacesToGrid(const Matrix4& toWorld, float grid)
{
    // selection must be ingored: otherwise they would be invalidated
    _sel.Clear();
    const float invGrid = 1.0f / grid;

    // ROAD-LOAD (owner, Everon 5108/4001, b470bf4: a black triangle across the road). Interpolate /
    // AddVertex grow only position, normal, uv and clip. Every other per-vertex table this shape
    // carries stayed at the old vertex count, so a new vertex read the tangent frame (and the second
    // uv set) past the end of its array -- garbage, drawn as a black triangle where it came out NaN.
    // Tables that covered every vertex before the cut cover every vertex after it: tangent, binormal
    // and uv1 interpolated across the source face, the rest copied from its first vertex.
    const int firstNew = NPos();
    const bool hadTangent = _tangent.Size() == firstNew && firstNew > 0;
    const bool hadBinormal = _binormal.Size() == firstNew && firstNew > 0;
    const bool hadTex1 = _tex1.Size() == firstNew && firstNew > 0;
    const bool hadAuthored = _authoredTangentVertices.Size() == firstNew && firstNew > 0;
    const bool hadV2p = _vertexToPoint.Size() == firstNew && firstNew > 0;
    std::vector<unsigned char> adopted;
    auto adopt = [&](const Poly& fragment, const Poly& src)
    {
        const int n = NPos();
        if (n <= firstNew)
        {
            return;
        }
        if (hadTangent) _tangent.Resize(n);
        if (hadBinormal) _binormal.Resize(n);
        if (hadTex1) _tex1.Resize(n);
        if (hadAuthored) _authoredTangentVertices.Resize(n);
        if (hadV2p) _vertexToPoint.Resize(n);
        adopted.resize(static_cast<size_t>(n - firstNew), 0);
        const int s0 = src.GetVertex(0);
        const int s1 = src.N() > 1 ? src.GetVertex(1) : s0;
        const int s2 = src.N() > 2 ? src.GetVertex(2) : s0;
        for (int k = 0; k < fragment.N(); ++k)
        {
            const int v = fragment.GetVertex(k);
            if (v < firstNew || adopted[v - firstNew])
            {
                continue;
            }
            adopted[v - firstNew] = 1;
            // Barycentric weights of the new vertex in the source face's first triangle, in the x/z
            // plane the cut runs in; a face standing on edge there falls back to its first vertex.
            float w0 = 1.0f, w1 = 0.0f, w2 = 0.0f;
            {
                const Vector3 a = _pos[s0], b = _pos[s1], c = _pos[s2], q = _pos[v];
                const float d = (b.X() - a.X()) * (c.Z() - a.Z()) - (c.X() - a.X()) * (b.Z() - a.Z());
                if (std::fabs(d) > 1e-8f)
                {
                    w1 = ((q.X() - a.X()) * (c.Z() - a.Z()) - (c.X() - a.X()) * (q.Z() - a.Z())) / d;
                    w2 = ((b.X() - a.X()) * (q.Z() - a.Z()) - (q.X() - a.X()) * (b.Z() - a.Z())) / d;
                    w0 = 1.0f - w1 - w2;
                }
            }
            auto blend3 = [&](const Vector3& a, const Vector3& b, const Vector3& c)
            {
                Vector3 r = a * w0 + b * w1 + c * w2;
                const float len = r.Size();
                return len > 1e-6f ? r * (1.0f / len) : a;
            };
            if (hadTangent) _tangent[v] = blend3(_tangent[s0], _tangent[s1], _tangent[s2]);
            if (hadBinormal) _binormal[v] = blend3(_binormal[s0], _binormal[s1], _binormal[s2]);
            if (hadTex1)
            {
                UVPair uv;
                uv.u = _tex1[s0].u * w0 + _tex1[s1].u * w1 + _tex1[s2].u * w2;
                uv.v = _tex1[s0].v * w0 + _tex1[s1].v * w1 + _tex1[s2].v * w2;
                _tex1[v] = uv;
            }
            if (hadAuthored) _authoredTangentVertices[v] = _authoredTangentVertices[s0];
            if (hadV2p) _vertexToPoint[v] = _vertexToPoint[s0];
        }
    };

    FaceArray splitFaces(_face.Size() * 3 + 16, false);

    // MAT-042: carry the section table across the split.
    //
    // The split rewrites the face stream, so the old section offsets die with it.
    // Callers used to recover by calling FindSections() afterwards, and that is
    // lossy in two ways: it rebuilds sections from per-face PolyProperties, which
    // carry a texture pointer and the special flags but NOT the authored RVMAT
    // (surfMat lives only on ShapeSection), and it MERGES any two sections that
    // agree on texture+special+material -- which on Arma 2 content is most of
    // them, because those models leave the section texture null and describe the
    // whole surface in the RVMAT. The result was a materialless, textureless
    // section drawn with the no-texture default albedo.
    //
    // Faces are visited here in increasing offset order and sections are
    // contiguous, increasing, non-overlapping ranges over that same stream, so
    // each source section's fragments come out contiguous and in order. Remapping
    // beg/end is therefore exact, and it preserves properties, material AND
    // surfMat rather than re-deriving a strict subset of them.
    const bool remapSections = _face._sections.Size() > 0;
    AutoArray<ShapeSection> newSections;
    int srcSection = 0;    // source section owning the face being split
    int openSection = -1;  // source section whose output range is currently open
    Offset sectionBeg = splitFaces.End();

    // Close the open output range. A source section that produced no fragments
    // (fully clipped away) is dropped rather than emitted empty, which keeps the
    // table contiguous -- Shape::Draw asserts the last section ends at EndFaces().
    auto closeSection = [&]()
    {
        if (openSection < 0)
        {
            return;
        }
        const Offset sectionEnd = splitFaces.End();
        if (sectionEnd > sectionBeg)
        {
            ShapeSection& dst = newSections.Append();
            static_cast<ShapeSectionInfo&>(dst) = _face._sections[openSection];
            dst.beg = sectionBeg;
            dst.end = sectionEnd;
        }
        openSection = -1;
    };

    // determine range of landscape squares polygon is in
    Vector3 sNo(1, 0, 0);
    Vector3 uNo(0, 0, 1);
    Vector3 cNo(+H_SQRT2 / 2, 0, +H_SQRT2 / 2);

    Poly zTemp1, zTemp2;
    Poly xTemp1, xTemp2;
    Poly splitA, splitB;
    for (Offset i = BeginFaces(), e = EndFaces(); i < e; NextFace(i))
    {
        Poly source = Face(i);

        if (source.N() <= 0)
        {
            LOG_DEBUG(Graphics, "Invalid source?");
            continue;
        }

        if (remapSections)
        {
            // The last section owns any trailing face an incomplete table missed.
            while (srcSection + 1 < _face._sections.Size() && i >= _face._sections[srcSection].end)
            {
                srcSection++;
            }
            if (srcSection != openSection)
            {
                closeSection();
                openSection = srcSection;
                sectionBeg = splitFaces.End();
            }
        }

        Vector3 pos(VFastTransform, toWorld, Pos(source.GetVertex(0)));
        float xFMin = pos.X(), xFMax = xFMin;
        float zFMin = pos.Z(), zFMax = zFMin;
        for (int vi = 1; vi < source.N(); vi++)
        {
            Vector3 pos(VFastTransform, toWorld, Pos(source.GetVertex(vi)));
            xFMin = floatMin(xFMin, pos.X());
            xFMax = floatMax(xFMax, pos.X());
            zFMin = floatMin(zFMin, pos.Z());
            zFMax = floatMax(zFMax, pos.Z());
        }

        int xMin = toIntFloor(xFMin * invGrid);
        int zMin = toIntFloor(zFMin * invGrid);
        int xMax = toIntFloor(xFMax * invGrid);
        int zMax = toIntFloor(zFMax * invGrid);

        Poly* zRest = &source;
        Poly* zSplit = &zTemp1;
        Poly* zFree = &zTemp2;
        for (int z = zMin; z <= zMax; z++)
        {
            float zT = z * grid;
            if (z < zMax)
            {
                float zB = (z + 1) * grid;
                Vector3 ptB = Vector3(0, 0, zB);
                Plane bottom(-uNo, ptB);
                // cut a part from zRest and use it for x-splitting
                zRest->Split(toWorld, *this, *zSplit, *zFree, bottom.Normal(), bottom.D());
                zSplit->CopyProperties(*zRest);
                zFree->CopyProperties(*zRest);
                swap(zFree, zRest);
            }
            else
            {
                swap(zRest, zSplit); // use whole zRest
            }
            Poly* xRest = zSplit; // zSplit will be destroyed during x splitting
            Poly* xSplit = &xTemp1;
            Poly* xFree = &xTemp2;
            for (int x = xMin; x <= xMax; x++)
            {
                // four clipping planes
                float xR = (x + 1) * grid;
                Vector3 ptRT = Vector3(xR, 0, zT);
                if (x < xMax)
                {
                    // left and right side clipping
                    Plane right(-sNo, ptRT);
                    xRest->Split(toWorld, *this, *xSplit, *xFree, right.Normal(), right.D());
                    xSplit->CopyProperties(*xRest);
                    xFree->CopyProperties(*xRest);
                    swap(xFree, xRest);
                }
                else
                {
                    swap(xSplit, xRest);
                }

                // split 'xSplit' to two part (by A/B triangles)
                Plane cutA(-cNo, ptRT);
                xSplit->Split(toWorld, *this, splitA, splitB, cutA.Normal(), cutA.D());

                if (splitA.N() >= 3)
                {
                    splitA.CopyProperties(*xSplit);
                    splitFaces.Add(splitA);
                    adopt(splitA, Face(i));
                }

                if (splitB.N() >= 3)
                {
                    splitB.CopyProperties(*xSplit);
                    splitFaces.Add(splitB);
                    adopt(splitB, Face(i));
                }
            }
        }
    }

    closeSection();

    _face = splitFaces;              // copy to compact array
    _face.GetData().UnlinkStorage(); // unlink from static storage
    // After the assignment above the table is splitFaces' (empty) one, so the
    // remapped sections have to be installed here rather than before it.
    if (remapSections)
    {
        _face.SetSections(newSections.Data(), newSections.Size());
    }
}
} // namespace Poseidon
