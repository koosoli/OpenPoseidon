// Procedural OSM-style <world>.ways road implementation.
//
// Ported to OpenPoseidon from svamp3717 (Simon)'s CWR-CE branch
// feature/osm-style-road-ways-isolated (3da1ecaa8, 3a0c58078, 720e00098), GPL-3.0-or-later
// like the rest of this tree. OpenPoseidon changes: the wgpu stock-road route (ClipLandOn
// vertices, IsOnSurface routing, flat GPU-convention normals; see WayVertexStyle and
// Landscape::DrawRoadWays). Format and behaviour otherwise unchanged; docs/road-ways.md.
//
// Keep sidecar loading, donor P3D material interpretation, visual ribbons,
// shared-way intersections and height refresh separate from the original
// object/P3D Roads.cpp implementation. Deliberately shares RoadNet and
// RoadLink data types with the legacy road system; no duplicate AI graph.
//
#include <Poseidon/Core/Application.hpp>
#include <Poseidon/World/Terrain/Landscape.hpp>
#include <Poseidon/World/Terrain/Roads.hpp>
#include <Poseidon/Graphics/Rendering/Shape/Shape.hpp>
#include <Poseidon/Graphics/Rendering/Lighting/Material.hpp>
#include <Poseidon/Graphics/Textures/TextureBank.hpp>
#include <Poseidon/IO/Streams/QBStream.hpp>
#include <Poseidon/Foundation/Common/FltOpts.hpp>
#include <Poseidon/Foundation/Framework/Log.hpp>
#include <Poseidon/Foundation/Math/MathOpt.hpp>
#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <cmath>
#include <limits>
#include <memory>
#include <sstream>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace Poseidon
{
using namespace Foundation;

RoadLink::RoadLink(Vector3Par from, Vector3Par to, float width, Texture* texture)
    : _locks(0), _nCon(2), _wayHalfWidth(width * 0.5f), _wayTexture(texture)
{
    _pos[0] = from;
    _pos[1] = to;
    for (int i = 0; i < NCon; ++i)
        _con[i] = nullptr;
}

void RoadLink::UpdateWayHeights(Landscape* land)
{
    if (!IsWay())
        return;
    for (int i = 0; i < _nCon; ++i)
        _pos[i][1] = land->SurfaceY(_pos[i].X(), _pos[i].Z()) + RoadWaySurfaceOffset;
}

// Project in the horizontal plane: generated ways follow terrain rather than
// a model's roadway LOD. This is also used by the collision surface query.
static float WayDistance2XZ(float x, float z, Vector3Par from, Vector3Par to)
{
    const float dx = to.X() - from.X();
    const float dz = to.Z() - from.Z();
    const float len2 = dx * dx + dz * dz;
    if (len2 <= 1e-8f)
        return std::numeric_limits<float>::max();
    const float t = std::clamp(((x - from.X()) * dx + (z - from.Z()) * dz) / len2, 0.0f, 1.0f);
    const float ox = x - from.X() - t * dx;
    const float oz = z - from.Z() - t * dz;
    return ox * ox + oz * oz;
}

bool RoadLink::IsWayInside(Vector3Val pos, float size) const
{
    return WayDistance2XZ(pos.X(), pos.Z(), _pos[0], _pos[1]) <=
        Square(_wayHalfWidth + floatMax(size, 0));
}

Vector3 RoadNet::WayLitNormal(Vector3Par terrainNormal, bool donorNormalDown)
{
    Vector3 normal = terrainNormal;
    // The native stock CWA o\\road visual LOD normals point *downward*.
    // The terrain geometric normal is used solely to follow the slope;
    // its lighting hemisphere must agree with the original road P3D.
    if (donorNormalDown)
        normal *= -1.f;
    return normal;
}

int RoadNet::WayFaceFlags(int donorFlags, bool donorProvided, bool blendTexture)
{
    if (donorProvided)
    {
        // P3D face flags are a *material*, not just visibility hints.
        // In particular, 0x00024102 is OnSurface|IsAlpha|ClampU|
        // IsAlphaOrdered. The previous procedural mesh replaced that with
        // NoClamp|NoZWrite, causing transparent road texels to be rendered
        // with different sampling, lighting and compositing.
        //
        // Keep original UV clamp, alpha and surface draw-order flags.
        // Only strip flags that could hide the road, render it as water,
        // or let it render straight through terrain geometry.
        // Procedural ribbons follow the terrain at centimeter clearance
        // rather than occupying a rigid donor P3D surface. Prevent their
        // translucent texels from writing depth and clipping subsequent
        // terrain/decal fragments. Keep donor UV and alpha ordering intact.
        return (donorFlags & ~(IsHidden | IsHiddenProxy | IsWater | IsShadow | NoZBuf)) | NoZWrite;
    }
    // Existing .ways entries with a direct .paa/.pac texture have no
    // donor geometry to obtain flags from. Preserve their previous fallback.
    return NoClamp | NoZWrite | (blendTexture ? IsAlpha : 0);
}

int RoadNet::WaySurfaceRouting(int faceFlags, bool gpuConform)
{
    if (!gpuConform)
        return faceFlags; // GL33: the original port's flags, bit for bit
    // wgpu: the stock-road contract (RoadType, WLD-026). The ribbon already sits on the ground,
    // so it is IsOnSurface ("confirmed on surface"), never OnSurface (a request to be split per
    // terrain triangle, which denies the vertex buffer and sends the draw down the 2D path).
    return (faceFlags & ~OnSurface) | IsOnSurface | NoShadow | NoZWrite;
}

int RoadNet::WayDrawSpec(int shapeSpecial, bool gpuConform)
{
    if (!gpuConform)
        return IsOnSurface;
    return (shapeSpecial & ~OnSurface) | IsOnSurface | NoShadow | NoZWrite;
}

void RoadNet::WayVertexStyle(bool gpuConform, Vector3Par terrainNormal, bool donorNormalDown, bool hasDonorClip,
                             ClipFlags donorClip, Vector3& normal, ClipFlags& clip)
{
    clip = hasDonorClip ? donorClip : ClipAll;
    if (!gpuConform)
    {
        normal = WayLitNormal(terrainNormal, donorNormalDown);
        return;
    }
    // wgpu pins ClipLandOn vertices to the rasterised terrain and tilts their normal by the
    // terrain gradient in the vertex shader. The GPU mesh builder negates Shape::Norm(), and
    // every stock CWA road LOD stores (0,-1,0), which reaches the shader as +Y before the tilt.
    // Hand it exactly that: a pre-tilted normal would be tilted twice.
    normal = Vector3(0, -1, 0);
    clip = (clip & ~ClipLandMask) | ClipLandOn;
}

// After a ribbon is built: the conform selector is baked from OrigClip at the first upload,
// so snapshot the undeformed mesh now (what RoadType does for stock road LODs).
static void FinishWayMesh(Shape& mesh)
{
    mesh.CalculateMinMax();
    mesh.FindSections(true);
    if (GGpuTerrainConform)
    {
        mesh.CalculateHints();
        mesh.SaveOriginalPos();
    }
}

// Renderer front faces are clockwise (RenderPassDescriptor::FrontFaceMode::CW).
// This is deliberately the SAME winding used by the originally visible road
// ribbons. PolyVertices::GetNormal uses the opposite cross-product order;
// that geometric helper is not a test of GPU front-face visibility. Vertex
// lighting normals are explicitly upward-facing when ribbons are built.
void RoadNet::AddWayQuad(Shape& mesh, Poly& face, int previousRow, int nextRow)
{
    face.SetN(3);
    face.Set(0, previousRow);
    face.Set(1, nextRow);
    face.Set(2, previousRow + 1);
    mesh.AddFace(face);
    face.Set(0, previousRow + 1);
    face.Set(1, nextRow);
    face.Set(2, nextRow + 1);
    mesh.AddFace(face);
}


// OSM-like text sidecar: 'node ID X Z' and
// 'way ID WIDTH TEXTURE NODE_ID NODE_ID [...]'.
// References can appear before or after their node declarations.
bool ReadRoadWayDefinitions(const std::string& data,
                            std::unordered_map<long long, Vector3>& nodes,
                            std::vector<RoadWayDefinition>& ways)
{
    std::istringstream file(data);
    std::string line;
    size_t lineCount = 0;
    while (std::getline(file, line))
    {
        if (++lineCount > 200000 || line.size() > 8192)
            return false;
        const size_t comment = line.find('#');
        if (comment != std::string::npos)
            line.resize(comment);
        std::istringstream row(line);
        std::string type;
        if (!(row >> type))
            continue;
        if (type == "node")
        {
            long long id;
            float x, z;
            std::string extra;
            if (!(row >> id >> x >> z) || (row >> extra) ||
                !std::isfinite(x) || !std::isfinite(z))
                return false;
            if (nodes.size() >= 100000 || !nodes.emplace(id, Vector3(x, 0, z)).second)
                return false;
        }
        else if (type == "way")
        {
            long long id, nodeId;
            RoadWayDefinition way;
            if (!(row >> id >> way.width >> way.texture) ||
                !std::isfinite(way.width) || way.width < 0.5f || way.width > 50.f)
                return false;
            while (row >> nodeId)
            {
                if (way.nodes.size() >= 4096)
                    return false;
                way.nodes.push_back(nodeId);
            }
            if (!row.eof() || way.nodes.size() < 2 || ways.size() >= 10000)
                return false;
            ways.push_back(std::move(way));
        }
        else
            return false; // reject typos, never silently drop road definitions
    }
    return true;
}

namespace
{
// Do not take the *first* face of a P3D model. Roads may start with an
// underside or a shoulder/edge face, with a different (often dark) texture.
// GetAreaTop measures the projected, upward-facing area, so the dominant
// driveable face determines the surface appearance.
struct RoadDonorAppearance
{
    Texture* texture = nullptr;
    int special = 0;
    bool hasUV = false;
    float uX = 0, uZ = 0, uC = 0;
    float vX = 0, vZ = 0, vC = 0;
    float xMin = 0, xMax = 0, zMin = 0;
    // Native CWA road P3Ds deliberately carry downward (-Y) visual vertex
    // normals, despite being drawn from above. They also encode material,
    // fog and surface hints in per-vertex ClipFlags. Generating +Y/ClipAll
    // discarded both parts of the donor's lighting information.
    bool hasVertexStyle = false;
    bool normalDown = false;
    ClipFlags vertexFlags = ClipAll;
};

// Recover the source P3D face's *actual* UV projection. Blindly mapping U
// to [0..1] and V to distance/width sampled the wrong part of road textures
// whose donor meshes tile, mirror or offset their UV coordinates.
void ReadDonorUV(RoadDonorAppearance& out, const Shape& shape, const Poly& poly)
{
    if (!out.texture || poly.N() < 3)
        return;
    // ShapeAdapter and native MLOD loading have already translated source
    // ODOL point flags into their runtime ClipFlags. Never reinterpret the
    // raw 0x13f ODOL point mask here; copy the decoded value from the donor.
    float sourceNormalY = 0.f;
    for (int k = 0; k < poly.N(); ++k)
        sourceNormalY += shape.Norm(poly.GetVertex(k)).Y();
    if (std::fabs(sourceNormalY) > 0.001f)
    {
        out.hasVertexStyle = true;
        out.normalDown = sourceNormalY < 0.f;
        out.vertexFlags = shape.Clip(poly.GetVertex(0));
    }
    out.xMin = 1e10f;
    out.xMax = -1e10f;
    out.zMin = 1e10f;
    for (int k = 0; k < poly.N(); ++k)
    {
        const Vector3 p = shape.Pos(poly.GetVertex(k));
        out.xMin = floatMin(out.xMin, p.X());
        out.xMax = floatMax(out.xMax, p.X());
        out.zMin = floatMin(out.zMin, p.Z());
    }
    if (out.xMax - out.xMin < 0.001f)
        return;

    const int i0 = poly.GetVertex(0);
    const Vector3 p0 = shape.Pos(i0);
    const float u0 = out.texture->UToLogical(shape.U(i0));
    const float v0 = out.texture->VToLogical(shape.V(i0));
    for (int k = 2; k < poly.N(); ++k)
    {
        const int i1 = poly.GetVertex(k - 1), i2 = poly.GetVertex(k);
        const Vector3 p1 = shape.Pos(i1), p2 = shape.Pos(i2);
        const float dx1 = p1.X() - p0.X(), dz1 = p1.Z() - p0.Z();
        const float dx2 = p2.X() - p0.X(), dz2 = p2.Z() - p0.Z();
        const float determinant = dx1 * dz2 - dx2 * dz1;
        if (std::fabs(determinant) < 1e-5f)
            continue;

        const float du1 = out.texture->UToLogical(shape.U(i1)) - u0;
        const float du2 = out.texture->UToLogical(shape.U(i2)) - u0;
        const float dv1 = out.texture->VToLogical(shape.V(i1)) - v0;
        const float dv2 = out.texture->VToLogical(shape.V(i2)) - v0;
        out.uX = (du1 * dz2 - du2 * dz1) / determinant;
        out.uZ = (dx1 * du2 - dx2 * du1) / determinant;
        out.vX = (dv1 * dz2 - dv2 * dz1) / determinant;
        out.vZ = (dx1 * dv2 - dx2 * dv1) / determinant;
        out.uC = u0 - out.uX * p0.X() - out.uZ * p0.Z();
        out.vC = v0 - out.vX * p0.X() - out.vZ * p0.Z();
        out.hasUV = std::isfinite(out.uX) && std::isfinite(out.uZ) &&
            std::isfinite(out.vX) && std::isfinite(out.vZ) &&
            std::isfinite(out.uC) && std::isfinite(out.vC);
        if (out.hasUV)
            return;
    }
}

RoadDonorAppearance FindDonorTopFace(Shape* shape)
{
    RoadDonorAppearance result;
    if (!shape)
        return result;

    // Choose by the TOTAL upward-facing area for each material. Selecting
    // one largest face could pick a huge shoulder polygon over six smaller
    // asphalt panels and then incorrectly stretch shoulder colour across
    // the full road.
    struct Candidate
    {
        Texture* texture;
        float area;
        float largestFace;
        Offset representative;
    };
    std::vector<Candidate> candidates;
    Offset selected = shape->EndFaces();
    for (Offset face = shape->BeginFaces(); face < shape->EndFaces(); shape->NextFace(face))
    {
        const Poly& polygon = shape->Face(face);
        Texture* texture = polygon.GetTexture();
        if (!texture)
            continue;
        const float topArea = polygon.GetAreaTop(*shape);
        if (topArea <= 0.001f)
            continue;
        auto it = std::find_if(candidates.begin(), candidates.end(),
            [texture](const Candidate& c) { return c.texture == texture; });
        if (it == candidates.end())
        {
            candidates.push_back({texture, topArea, topArea, face});
        }
        else
        {
            it->area += topArea;
            if (topArea > it->largestFace)
            {
                it->largestFace = topArea;
                it->representative = face;
            }
        }
    }
    float bestScore = 0.f;
    for (const Candidate& c : candidates)
    {
        const Poly& polygon = shape->Face(c.representative);
        const bool alpha = c.texture->GetAlphaClass() == AlphaStats::Blend ||
            (polygon.Special() & IsAlpha) != 0;
        const float score = c.area * (alpha ? 0.5f : 1.f);
        if (score > bestScore)
        {
            bestScore = score;
            selected = c.representative;
            result.texture = c.texture;
            result.special = polygon.Special() | shape->Special();
        }
    }

    // Older P3Ds sometimes reverse the winding of their visible top faces.
    // Pick the largest horizontal face regardless of winding, not the first
    // textured face (which might still be an underside/kerb).
    if (!result.texture)
    {
        float largestXZArea = 0.f;
        for (Offset face = shape->BeginFaces(); face < shape->EndFaces(); shape->NextFace(face))
        {
            const Poly& polygon = shape->Face(face);
            if (!polygon.GetTexture() || polygon.N() < 3)
                continue;
            const Vector3 origin = shape->Pos(polygon.GetVertex(0));
            float area = 0.f;
            for (int k = 2; k < polygon.N(); ++k)
            {
                const Vector3 a = shape->Pos(polygon.GetVertex(k - 1)) - origin;
                const Vector3 b = shape->Pos(polygon.GetVertex(k)) - origin;
                area += std::fabs(a.X() * b.Z() - a.Z() * b.X()) * 0.5f;
            }
            if (area > largestXZArea)
            {
                largestXZArea = area;
                selected = face;
                result.texture = polygon.GetTexture();
                result.special = polygon.Special() | shape->Special();
            }
        }
    }
    if (selected != shape->EndFaces())
    {
        ReadDonorUV(result, *shape, shape->Face(selected));
        // The representative face may cover only the middle asphalt.
        // Map its UV projection across the complete donor road width,
        // leaving shoulders/markings to their own narrower bands.
        if (result.hasUV)
        {
            float minX = 1e10f, maxX = -1e10f;
            for (Offset face = shape->BeginFaces(); face < shape->EndFaces(); shape->NextFace(face))
            {
                const Poly& poly = shape->Face(face);
                if (!poly.GetTexture() || poly.GetAreaTop(*shape) <= 0.001f)
                    continue;
                for (int k = 0; k < poly.N(); ++k)
                {
                    const float x = shape->Pos(poly.GetVertex(k)).X();
                    minX = floatMin(minX, x);
                    maxX = floatMax(maxX, x);
                }
            }
            if (maxX > minX + 0.01f)
            {
                result.xMin = minX;
                result.xMax = maxX;
            }
        }
    }
    return result;
}

struct RoadDonorBand
{
    RoadDonorAppearance appearance;
    float start = 0, end = 1; // [0..1] across the donor's full roadway
    Ref<Texture> keepAlive; // donor ShapeBank cache is weak; keep overlay faces alive
};

// The original donor often consists of asphalt + separate shoulder / verge
// faces, each with its own texture. Preserve those bands. They are projected
// from P3D local X to the requested way width, without placing a P3D object.
std::vector<RoadDonorBand> FindDonorBands(Shape* shape, Texture* baseTexture)
{
    std::vector<RoadDonorBand> bands;
    if (!shape)
        return bands;
    float minX = 1e10f, maxX = -1e10f;
    for (Offset face = shape->BeginFaces(); face < shape->EndFaces(); shape->NextFace(face))
    {
        const Poly& poly = shape->Face(face);
        if (!poly.GetTexture() || poly.GetAreaTop(*shape) <= 0.001f)
            continue;
        for (int k = 0; k < poly.N(); ++k)
        {
            const float x = shape->Pos(poly.GetVertex(k)).X();
            minX = floatMin(minX, x);
            maxX = floatMax(maxX, x);
        }
    }
    const float fullWidth = maxX - minX;
    if (fullWidth <= 0.01f)
        return bands;

    for (Offset face = shape->BeginFaces(); face < shape->EndFaces(); shape->NextFace(face))
    {
        const Poly& poly = shape->Face(face);
        if (!poly.GetTexture() || poly.GetAreaTop(*shape) <= 0.01f)
            continue;
        // A donor may have several coplanar faces using the SAME texture.
        // Layering that texture again makes alpha-composited asphalt darker
        // (or washed out), even though the original P3D draws it once.
        if (poly.GetTexture() == baseTexture)
            continue;
        RoadDonorAppearance appearance;
        appearance.texture = poly.GetTexture();
        appearance.special = poly.Special() | shape->Special();
        ReadDonorUV(appearance, *shape, poly);
        if (!appearance.hasUV)
            continue;
        float start = std::clamp((appearance.xMin - minX) / fullWidth, 0.f, 1.f);
        float end = std::clamp((appearance.xMax - minX) / fullWidth, 0.f, 1.f);
        if (end - start < 0.02f)
            continue;
        // The main asphalt already covers the base ribbon. Don't add full
        // width opaque faces above it; do retain narrow shoulders and
        // translucent full-width painted markings.
        const bool alpha = appearance.texture->GetAlphaClass() == AlphaStats::Blend ||
            (appearance.special & IsAlpha) != 0;
        if (!alpha && end - start > 0.85f)
            continue;
        if (!alpha && appearance.texture == baseTexture && end - start > 0.70f)
            continue;
        bool duplicate = false;
        for (const RoadDonorBand& b : bands)
            if (b.appearance.texture == appearance.texture &&
                std::fabs(b.start - start) < 0.01f &&
                std::fabs(b.end - end) < 0.01f)
            {
                duplicate = true;
                break;
            }
        if (!duplicate && bands.size() < 12)
            bands.push_back({appearance, start, end, appearance.texture});
    }
    // Wider layers first, narrow markings last.
    std::sort(bands.begin(), bands.end(), [](const RoadDonorBand& a, const RoadDonorBand& b)
    { return a.end - a.start > b.end - b.start; });
    return bands;
}

// Worldgen's existing texture-only .ways files name the original CWA road
// skins directly. Borrow the corresponding stock P3D's *rendering style*
// (decoded vertex hints, normal orientation, optional UV) without requiring
// Worldgen to regenerate or rewrite the sidecar. This does not place a P3D
// object or change the texture/roadway collision asset the way requested.
const char* StockDonorForRoadTexture(const std::string& path)
{
    std::string key = path;
    for (char& c : key)
    {
        if (c == '/') c = '\\';
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    if (key == "o\\road\\sil_new.paa" || key == "o\\road\\sil_new.pac")
        return "o\\road\\sil25.p3d";
    if (key == "o\\road\\ces_hned.paa" || key == "o\\road\\ces_hned.pac")
        return "o\\road\\ces25.p3d";
    if (key == "o\\road\\asf_new.paa" || key == "o\\road\\asf_new.pac")
        return "o\\road\\asf25.p3d";
    return nullptr;
}

bool IsDonorName(const std::string& name)
{
    if (name.compare(0, 6, "donor=") == 0)
        return true;
    if (name.size() < 4)
        return false;
    const std::string suffix = name.substr(name.size() - 4);
    return suffix == ".p3d" || suffix == ".P3D";
}

Vector3 WayPerpendicular(Vector3Par from, Vector3Par to)
{
    const float dx = to.X() - from.X();
    const float dz = to.Z() - from.Z();
    const float length = std::sqrt(dx * dx + dz * dz);
    if (length <= 1e-4f)
        return VZero;
    return Vector3(-dz / length, 0, dx / length);
}
// Append one donor surface band as a separate textured ribbon. Every band
// follows terrain, so shoulder materials need no road P3D geometry.
void AppendDonorBandMeshes(std::vector<std::unique_ptr<Shape>>& meshes, Landscape* land,
                           const std::vector<Vector3>& points,
                           const std::vector<float>& uvDistance, float wayWidth,
                           const RoadDonorBand& band)
{
    Texture* texture = band.appearance.texture;
    if (!texture || points.size() < 2)
        return;
    const float stripWidth = wayWidth * (band.end - band.start);
    const int across = std::clamp(static_cast<int>(std::ceil(stripWidth / 1.5f)), 2, 24);
    const int rowSize = across + 1;
    const size_t maxRows = static_cast<size_t>(16000 / rowSize);
    for (size_t first = 0; first + 1 < points.size(); )
    {
        const size_t last = std::min(first + maxRows, points.size());
        const int rows = static_cast<int>(last - first);
        auto mesh = std::make_unique<Shape>();
        mesh->Reserve(rows * rowSize);
        mesh->ReserveFaces((rows - 1) * across * 2);
        mesh->RegisterTexture(texture, 1.f);
        Poly poly;
        poly.Init();
        poly.SetTexture(texture);
        poly.SetSpecial(RoadNet::WaySurfaceRouting(
            RoadNet::WayFaceFlags(band.appearance.special, true, texture->GetAlphaClass() == AlphaStats::Blend),
            GGpuTerrainConform));
        for (size_t i = first; i < last; ++i)
        {
            const Vector3 before = i == 0 ? WayPerpendicular(points[0], points[1])
                : WayPerpendicular(points[i - 1], points[i]);
            const Vector3 after = i + 1 == points.size() ? before
                : WayPerpendicular(points[i], points[i + 1]);
            Vector3 perp = before + after;
            const float norm = std::sqrt(perp.SquareSizeXZ());
            if (norm > 1e-4f)
                perp *= 1.f / norm;
            else
                perp = after;
            const float dot = std::fabs(perp.X() * after.X() + perp.Z() * after.Z());
            const float halfWidth = wayWidth * 0.5f / floatMax(dot, 0.4f);
            for (int k = 0; k <= across; ++k)
            {
                const float t = static_cast<float>(k) / across;
                const float u = band.start + (band.end - band.start) * t;
                Vector3 pos = points[i] + perp * (halfWidth * (1.f - 2.f * u));
                float dx = 0.f, dz = 0.f;
                pos[1] = land->SurfaceY(pos.X(), pos.Z(), &dx, &dz) +
                    RoadWaySurfaceOffset + 0.006f;
                Vector3 terrainNormal(-dx, 1, -dz);
                terrainNormal.Normalize();
                Vector3 normal;
                ClipFlags clip;
                RoadNet::WayVertexStyle(GGpuTerrainConform, terrainNormal,
                                        band.appearance.hasVertexStyle && band.appearance.normalDown,
                                        band.appearance.hasVertexStyle, band.appearance.vertexFlags, normal, clip);
                const float donorX = band.appearance.xMin +
                    (band.appearance.xMax - band.appearance.xMin) * t;
                const float donorZ = band.appearance.zMin + uvDistance[i];
                const float uu = band.appearance.uC + band.appearance.uX * donorX +
                    band.appearance.uZ * donorZ;
                const float vv = band.appearance.vC + band.appearance.vX * donorX +
                    band.appearance.vZ * donorZ;
                mesh->AddVertexFast(pos, normal, clip, texture->UToPhysical(uu), texture->VToPhysical(vv));
            }
            if (i > first)
                for (int k = 0; k < across; ++k)
                {
                    const int prev = static_cast<int>(i - first - 1) * rowSize + k;
                    const int next = static_cast<int>(i - first) * rowSize + k;
                    RoadNet::AddWayQuad(*mesh, poly, prev, next);
                }
        }
        FinishWayMesh(*mesh);
        meshes.push_back(std::move(mesh));
        first = last - 1;
    }
}
} // namespace

namespace
{
bool ReadBankFile(const std::string& path, std::string& out)
{
    if (!QIFStreamB::FileExist(path.c_str()))
        return false;
    QIFStreamB file;
    file.AutoOpen(path.c_str());
    if (file.fail())
        return false;
    const int byteCount = file.rest();
    if (byteCount <= 0 || byteCount > 64 * 1024 * 1024)
        return false;
    out.assign(static_cast<size_t>(byteCount), '\0');
    file.read(out.data(), byteCount);
    return !file.fail();
}

// A3-ROADS: the road shapefile an Arma world names (Landscape::ArmaRoadsShape, from its terrain
// layers' data folder) as way records. POSEIDON_ARMA_ROADS_SHP=<a roads.shp> names another one
// (loose or in a bank); OP_A3_ROADS=0 turns the whole route off.
bool LoadArmaRoadShapefile(Landscape* land, std::unordered_map<long long, Vector3>& nodes,
                           std::vector<RoadWayDefinition>& ways, std::string& path)
{
    static const bool enabled = [] {
        const char* e = std::getenv("OP_A3_ROADS");
        return !(e && e[0] == '0');
    }();
    if (!enabled)
        return false;
    std::string shp;
    if (const char* e = std::getenv("POSEIDON_ARMA_ROADS_SHP"); e && *e)
        shp = e;
    else
        shp = land->ArmaRoadsShape();
    if (shp.empty())
        return false;
    std::string base = shp;
    if (base.size() > 4 && (base.compare(base.size() - 4, 4, ".shp") == 0 || base.compare(base.size() - 4, 4, ".SHP") == 0))
        base.resize(base.size() - 4);
    const size_t slash = base.find_last_of("\\/");
    const std::string dir = slash == std::string::npos ? std::string() : base.substr(0, slash + 1);
    std::string shpData, dbfData, libData;
    const auto readLoose = [](const std::string& name, std::string& out)
    {
        std::ifstream loose(name, std::ios::binary);
        if (!loose)
            return false;
        std::ostringstream buffer;
        buffer << loose.rdbuf();
        out = buffer.str();
        return !out.empty();
    };
    const auto read = [&](const std::string& name, std::string& out)
    { return ReadBankFile(name, out) || readLoose(name, out); };
    if (!read(base + ".shp", shpData))
        return false; // this world has no road shapefile: nothing to do, and nothing to say
    if (!read(base + ".dbf", dbfData) || !(read(dir + "RoadsLib.cfg", libData) || read(dir + "roadslib.cfg", libData)))
    {
        LOG_WARN(World, "A3 roads: {}.shp found but its .dbf or the RoadsLib.cfg beside it is missing", base);
        return false;
    }
    ArmaRoadShapeStats stats;
    const float worldSize = land->GetLandRange() * land->GetLandGrid();
    if (!ReadArmaRoadShapefile(shpData, dbfData, libData, worldSize, nodes, ways, stats))
    {
        LOG_WARN(World, "A3 roads: {}.shp could not be read ({} records, {} skipped)", base, stats.records,
                 stats.skipped);
        return false;
    }
    LOG_INFO(World,
             "A3 roads: {} records of {}.shp -> {} ways, {} nodes ({} skipped, {} points off the map; false origin "
             "{} / {} m; OP_A3_ROADS=0 = off)",
             stats.records, base, stats.ways, stats.nodes, stats.skipped, stats.pointsOutside, stats.originX,
             stats.originZ);
    path = base + ".shp";
    return true;
}
} // namespace

void RoadNet::LoadWays(Landscape* land)
{
    _waySegments.clear();
    _wayMapSegments.clear();
    _wayMeshes.clear();
    _wayMaterials.clear();
    _wayBatches.clear();
    const char* name = land->GetName();
    if (!name || !*name)
        return;
    std::string path(name);
    const size_t dot = path.find_last_of('.');
    if (dot != std::string::npos &&
        (path.substr(dot) == ".wrp" || path.substr(dot) == ".WRP"))
        path.resize(dot);
    path += ".ways";
    std::string contents;
    // OpenPoseidon authoring/test aid: POSEIDON_ROAD_WAYS_FILE=<loose file> stands in for the
    // world's own sidecar, so a .ways file can be iterated on (or proven) without packing it into
    // a bank or writing into the game folder. Unset (the default): the original lookup only.
    const char* overridePath = std::getenv("POSEIDON_ROAD_WAYS_FILE");
    if (overridePath && *overridePath)
    {
        std::ifstream loose(overridePath, std::ios::binary);
        if (!loose)
        {
            LOG_WARN(World, "POSEIDON_ROAD_WAYS_FILE '{}' cannot be read; using {}", overridePath, path);
        }
        else
        {
            std::ostringstream buffer;
            buffer << loose.rdbuf();
            contents = buffer.str();
            if (contents.empty() || contents.size() > 8 * 1024 * 1024)
            {
                LOG_WARN(World, "Invalid road way file size: {}", overridePath);
                return;
            }
            LOG_INFO(World, "Road ways for {} from POSEIDON_ROAD_WAYS_FILE {}", name, overridePath);
            path = overridePath;
        }
    }
    std::unordered_map<long long, Vector3> nodes;
    std::vector<RoadWayDefinition> ways;
    // A3-ROADS: no sidecar, but an Arma world names a Terrain Builder road shapefile (RoadWaysArma.cpp).
    bool fromShapefile = false;
    if (contents.empty() && !QIFStreamB::FileExist(path.c_str()))
    {
        if (!LoadArmaRoadShapefile(land, nodes, ways, path))
            return; // maps without sidecars keep their P3D roads unchanged
        fromShapefile = true;
    }
    if (contents.empty() && !fromShapefile)
    {

        QIFStreamB file;
        file.AutoOpen(path.c_str());
        if (file.fail())
            return;
        const int byteCount = file.rest();
        if (byteCount <= 0 || byteCount > 8 * 1024 * 1024)
        {
            LOG_WARN(World, "Invalid road way file size: {}", path);
            return;
        }
        contents.assign(static_cast<size_t>(byteCount), '\0');
        file.read(contents.data(), byteCount);
        if (file.fail())
        {
            LOG_WARN(World, "Unable to read road ways: {}", path);
            return;
        }
    }

    if (!fromShapefile && !ReadRoadWayDefinitions(contents, nodes, ways))
    {
        LOG_WARN(World, "Invalid road way definitions: {}", path);
        return;
    }

    // Generate textured terrain-following ribbons and short road links. The
    // latter join the original P3D links using RoadNet::Connect's endpoint logic.
    // Emit only one diagnostic per source; maps can contain thousands of ways.
    std::unordered_set<std::string> reportedMaterials;
    std::vector<std::string> meshMaterials; // A3-ROADS: per ribbon mesh, the RoadsLib RVMAT ("" = none)
    // Retain donor P3Ds just for this load pass. The ShapeBank uses weak
    // references, so thousands of ways sharing a stock style would otherwise
    // reload the same model repeatedly.
    std::unordered_map<std::string, Ref<LODShapeWithShadow>> donorCache;
    auto findDonor = [&donorCache](const std::string& name) -> LODShapeWithShadow*
    {
        auto it = donorCache.find(name);
        if (it != donorCache.end())
            return it->second.GetRef();
        Ref<LODShapeWithShadow> loaded = Shapes.New(name.c_str(), false, true);
        LODShapeWithShadow* ptr = loaded.GetRef();
        donorCache.emplace(name, loaded);
        return ptr;
    };
    for (const RoadWayDefinition& way : ways)
    {
        std::vector<Vector3> points;
        bool valid = true;
        for (long long nodeId : way.nodes)
        {
            auto it = nodes.find(nodeId);
            if (it == nodes.end())
            {
                valid = false;
                break;
            }
            if (points.empty())
            {
                points.push_back(it->second);
                continue;
            }
            Vector3 from = points.back(); // copy: appending below can reallocate points
            Vector3Val to = it->second;
            const float dx = to.X() - from.X(), dz = to.Z() - from.Z();
            const float length = std::sqrt(dx * dx + dz * dz);
            if (!std::isfinite(length) || length > 100000.f ||
                from.X() < 0.f || from.Z() < 0.f ||
                to.X() < 0.f || to.Z() < 0.f ||
                from.X() >= land->GetLandRange() * land->GetLandGrid() ||
                from.Z() >= land->GetLandRange() * land->GetLandGrid() ||
                to.X() >= land->GetLandRange() * land->GetLandGrid() ||
                to.Z() >= land->GetLandRange() * land->GetLandGrid())
            {
                valid = false;
                break;
            }
            if (length < 0.01f)
                continue;
            // Four-metre terrain cells and sharp hills need finer than the old
            // 8-metre ribbon sections or terrain triangles poke through.
            const float stepLength = floatMin(2.0f, land->GetTerrainGrid() * 0.25f);
            const int steps = std::max(1, static_cast<int>(std::ceil(length / stepLength)));
            if (steps > 8192 || points.size() + static_cast<size_t>(steps) > 16000)
            {
                valid = false;
                break;
            }
            for (int i = 1; i <= steps; ++i)
            {
                const float t = static_cast<float>(i) / steps;
                points.emplace_back(from.X() + dx * t, 0, from.Z() + dz * t);
            }
        }
        if (!valid || points.size() < 2)
        {
            LOG_WARN(World, "Skipping way with missing nodes or excessive length in {}", path);
            continue;
        }

        Ref<Texture> texture;
        Ref<Texture> surfaceTexture;
        RoadDonorAppearance visual;
        std::vector<RoadDonorBand> bands;
        int donorSpecial = 0;
        bool hasDonorRenderStyle = false;
        if (IsDonorName(way.texture))
        {
            const std::string donorPath = way.texture.compare(0, 6, "donor=") == 0
                ? way.texture.substr(6) : way.texture;
            LODShapeWithShadow* donor = findDonor(donorPath);
            if (donor)
            {
                // The top visual face supplies the exact road appearance.
                // The donor roadway LOD supplies ground contact properties.
                if (donor->NLevels() > 0)
                {
                    visual = FindDonorTopFace(donor->LevelOpaque(0));
                    texture = visual.texture;
                    donorSpecial = visual.special;
                    hasDonorRenderStyle = visual.hasVertexStyle;
                    bands = FindDonorBands(donor->LevelOpaque(0), texture);
                }
                surfaceTexture = FindDonorTopFace(donor->RoadwayLevel()).texture;
            }
            if (!surfaceTexture)
                surfaceTexture = texture;
            if (!texture)
                texture = surfaceTexture;
        }
        else
        {
            texture = GlobLoadTexture(way.texture.c_str());
            surfaceTexture = texture;
            // Existing texture-only WRP/PBOs get the stock surface lighting
            // style automatically, but the explicit texture remains the
            // rendered and wheel-contact texture.
            const char* stockPath = StockDonorForRoadTexture(way.texture);
            if (stockPath && texture)
            {
                LODShapeWithShadow* donor = findDonor(stockPath);
                if (donor && donor->NLevels() > 0)
                {
                    RoadDonorAppearance stock = FindDonorTopFace(donor->LevelOpaque(0));
                    // Only reuse UVs/materials when the P3D actually uses
                    // this exact skin; avoid incorrect projections if a mod
                    // has replaced the stock donor with different artwork.
                    if (stock.texture == texture && stock.hasVertexStyle)
                    {
                        visual = stock;
                        donorSpecial = stock.special;
                        hasDonorRenderStyle = true;
                    }
                }
            }
        }
        if (!texture || !surfaceTexture)
        {
            LOG_WARN(World, "Skipping road way with missing donor/texture: {}", way.texture);
            continue;
        }
        if (reportedMaterials.insert(way.texture).second)
        {
            if (!IsDonorName(way.texture) && StockDonorForRoadTexture(way.texture) &&
                !hasDonorRenderStyle)
                LOG_WARN(World,
                         "Stock road skin '{}' could not inherit donor vertex lighting. Verify o\\road P3D assets are mounted and the donor uses the specified texture.",
                         way.texture);
            LOG_INFO(World,
                     "Generated road material '{}': visual='{}', contact='{}', donorUV={}, overlayBands={}, vertexStyle={}, normalDown={}, vertexClip=0x{:08x}, donorFlags=0x{:08x}, wayFlags=0x{:08x}",
                     way.texture, texture->Name(), surfaceTexture->Name(), visual.hasUV, bands.size(),
                     visual.hasVertexStyle, visual.normalDown, static_cast<unsigned>(visual.vertexFlags),
                     donorSpecial, WayFaceFlags(donorSpecial, hasDonorRenderStyle,
                                                texture->GetAlphaClass() == AlphaStats::Blend));
        }

        // Keep original unsampled edges for the 2D map.
        for (size_t i = 1; i < way.nodes.size(); ++i)
        {
            const Vector3 from = nodes.at(way.nodes[i - 1]);
            const Vector3 to = nodes.at(way.nodes[i]);
            if ((to - from).SquareSizeXZ() > 0.0001f)
                _wayMapSegments.push_back({from, to, way.width});
        }

        // Tessellate across road width as well as along the centerline.
        // Two edge-only vertices made the middle of a road cut into hills,
        // even when both edges were draped onto the ground.
        const int across = std::clamp(static_cast<int>(std::ceil(way.width / 1.5f)), 2, 40);
        const int rowSize = across + 1;
        // Chunk before reaching the legacy 16-bit vertex-index limit.
        const size_t maxRows = static_cast<size_t>(16000 / rowSize);
        std::vector<float> uvDistance(points.size(), 0.f);
        for (size_t i = 1; i < points.size(); ++i)
        {
            const float dx = points[i].X() - points[i - 1].X();
            const float dz = points[i].Z() - points[i - 1].Z();
            uvDistance[i] = uvDistance[i - 1] + std::sqrt(dx * dx + dz * dz);
        }
        for (size_t first = 0; first + 1 < points.size(); )
        {
            const size_t last = std::min(first + maxRows, points.size()); // exclusive
            const int rows = static_cast<int>(last - first);
            auto mesh = std::make_unique<Shape>();
            mesh->Reserve(rows * rowSize);
            mesh->ReserveFaces((rows - 1) * across * 2);
            mesh->RegisterTexture(texture, 1.0f);

            Poly poly;
            poly.Init();
            poly.SetTexture(texture);
            // Road P3Ds frequently use alpha-blended top textures: dirt,
            // asphalt and shoulders are intentionally blended over terrain.
            // The original ribbon was forced opaque, exposing dark texels
            // instead of their alpha-composited colour.
            // Preserve original donor sampling, transparency and ordering.
            // The generic fallback is only for texture-only .ways entries.
            poly.SetSpecial(WaySurfaceRouting(
                WayFaceFlags(donorSpecial, hasDonorRenderStyle, texture->GetAlphaClass() == AlphaStats::Blend),
                GGpuTerrainConform));
            for (size_t i = first; i < last; ++i)
            {
                const Vector3 before = i == 0 ? WayPerpendicular(points[0], points[1])
                    : WayPerpendicular(points[i - 1], points[i]);
                const Vector3 after = i + 1 == points.size() ? before
                    : WayPerpendicular(points[i], points[i + 1]);
                Vector3 perp = before + after;
                const float norm = std::sqrt(perp.SquareSizeXZ());
                if (norm < 1e-4f)
                    perp = after;
                else
                    perp *= 1.0f / norm;
                const float dot = std::fabs(perp.X() * after.X() + perp.Z() * after.Z());
                const float halfWidth = way.width * 0.5f / floatMax(dot, 0.4f);
                for (int k = 0; k <= across; ++k)
                {
                    const float u = static_cast<float>(k) / across;
                    Vector3 pos = points[i] + perp * (halfWidth * (1.f - 2.f * u));
                    float dx = 0.f, dz = 0.f;
                    pos[1] = land->SurfaceY(pos.X(), pos.Z(), &dx, &dz) + RoadWaySurfaceOffset;
                    Vector3 terrainNormal(-dx, 1, -dz);
                    terrainNormal.Normalize();
                    Vector3 normal;
                    ClipFlags clip;
                    WayVertexStyle(GGpuTerrainConform, terrainNormal, visual.hasVertexStyle && visual.normalDown,
                                   visual.hasVertexStyle, visual.vertexFlags, normal, clip);
                    float uu = u, vv = uvDistance[i] / way.width;
                    if (visual.hasUV)
                    {
                        // Stretch the donor's top-surface cross-section over the
                        // user-selected width, while repeating the donor's
                        // longitudinal UV slope in physical metres.
                        const float donorX = visual.xMin + (visual.xMax - visual.xMin) * u;
                        const float donorZ = visual.zMin + uvDistance[i];
                        uu = visual.uC + visual.uX * donorX + visual.uZ * donorZ;
                        vv = visual.vC + visual.vX * donorX + visual.vZ * donorZ;
                    }
                    mesh->AddVertexFast(pos, normal, clip, texture->UToPhysical(uu), texture->VToPhysical(vv));
                }

                if (i > first)
                    for (int k = 0; k < across; ++k)
                    {
                        const int prev = static_cast<int>(i - first - 1) * rowSize + k;
                        const int next = static_cast<int>(i - first) * rowSize + k;
                        AddWayQuad(*mesh, poly, prev, next);
                    }
            }
            FinishWayMesh(*mesh);
            _wayMeshes.push_back(std::move(mesh));
            meshMaterials.resize(_wayMeshes.size());
            meshMaterials.back() = way.material;
            first = last - 1; // overlap one row for continuous sections
        }

        for (const RoadDonorBand& band : bands)
            AppendDonorBandMeshes(_wayMeshes, land, points, uvDistance, way.width, band);

        for (size_t i = 1; i < points.size(); ++i)
        {
            Vector3 from = points[i-1], to = points[i];
            from[1] = land->SurfaceY(from.X(), from.Z()) + RoadWaySurfaceOffset;
            to[1] = land->SurfaceY(to.X(), to.Z()) + RoadWaySurfaceOffset;
            RoadWaySegment segment{from, to, way.width, texture, surfaceTexture};
            _waySegments.push_back(segment);
            SelectRoadList((from.X() + to.X()) * 0.5f, (from.Z() + to.Z()) * 0.5f)
                .Add(new RoadLink(from, to, way.width, surfaceTexture));
        }
    }
    // Shape::FindSections leaves the surface material unset on generated
    // meshes. Real P3Ds attach the material from CfgTextureToMaterial in
    // ShapeSection::SerializeBin. Apply the identical mapping explicitly.
    // Keep strong references: the material cache can clear on editor preview.
    std::unordered_set<TexMaterial*> retained;
    meshMaterials.resize(_wayMeshes.size());
    for (size_t m = 0; m < _wayMeshes.size(); ++m)
    {
        auto& mesh = _wayMeshes[m];
        // A3-ROADS: the road type names its own RVMAT (normal map, specular); CfgTextureToMaterial has
        // no entry for an Arma 3 road texture.
        Ref<TexMaterial> named;
        static const bool roadRvmat = [] {
            const char* e = std::getenv("OP_A3_ROAD_RVMAT");
            return !(e && e[0] == '0');
        }();
        if (roadRvmat && !meshMaterials[m].empty())
            named = GTexMaterialBank.New(meshMaterials[m].c_str());
        for (int i = 0; i < mesh->NSections(); ++i)
        {
            ShapeSection& section = mesh->GetSection(i);
            TexMaterial* material =
                named ? named.GetRef() : GTexMaterialBank.TextureToMaterial(section.properties.GetTexture());
            section.surfMat = material;
            if (material && retained.insert(material).second)
                _wayMaterials.emplace_back(material);
        }
    }

    LOG_INFO(World, "Road ways: {} ways, {} nodes -> {} segments, {} ribbon meshes from {}", ways.size(), nodes.size(),
             _waySegments.size(), _wayMeshes.size(), path);
    BuildWayBatches();
}

// PERF-ROAD-BATCH: see Roads.hpp. Altis: 1,450 ribbon meshes, 1,141 of them drawn every frame at Kavala, ~2.9 us
// of main thread each. A merged mesh holds its members' vertices and faces in member order, so its triangles
// rasterise and blend in the same order as the members drawn one after another.
void RoadNet::BuildWayBatches()
{
    _wayBatches.clear();
    static const bool enabled = []
    {
        const char* v = std::getenv("WGR_ROAD_BATCH");
        return !(v && v[0] == '0');
    }();
    const auto single = [](const Shape& mesh) -> const ShapeSection*
    { return mesh.NSections() == 1 ? &mesh.GetSection(0) : nullptr; };
    const auto compatible = [&](const Shape& a, const Shape& b)
    {
        const ShapeSection* sa = single(a);
        const ShapeSection* sb = single(b);
        return sa && sb && static_cast<const ShapeSectionInfo&>(*sa) == *sb && a.Special() == b.Special() &&
               a.HasBlendSections() == b.HasBlendSections();
    };
    constexpr int MaxMergedVertices = 16000; // the ribbons' own chunk limit (LoadWays)
    size_t merged = 0, batched = 0;
    for (size_t i = 0; i < _wayMeshes.size();)
    {
        size_t j = i + 1;
        int vertices = _wayMeshes[i]->NVertex();
        while (enabled && j < _wayMeshes.size() && compatible(*_wayMeshes[i], *_wayMeshes[j]) &&
               vertices + _wayMeshes[j]->NVertex() <= MaxMergedVertices)
            vertices += _wayMeshes[j++]->NVertex();
        RoadWayBatch batch;
        batch.first = static_cast<uint32_t>(i);
        batch.count = static_cast<uint32_t>(j - i);
        if (batch.count > 1)
        {
            const Shape& head = *_wayMeshes[i];
            Texture* texture = head.GetSection(0).properties.GetTexture();
            auto mesh = std::make_unique<Shape>();
            mesh->Reserve(vertices);
            int faces = 0;
            for (size_t k = i; k < j; ++k)
                faces += _wayMeshes[k]->NFaces();
            mesh->ReserveFaces(faces);
            if (texture)
                mesh->RegisterTexture(texture, 1.0f);
            for (size_t k = i; k < j; ++k)
            {
                const Shape& member = *_wayMeshes[k];
                const int base = mesh->NVertex();
                for (int v = 0; v < member.NVertex(); ++v)
                    mesh->AddVertexFast(member.Pos(v), member.Norm(v), member.Clip(v), member.U(v), member.V(v));
                for (Offset o = member.BeginFaces(); o < member.EndFaces(); member.NextFace(o))
                {
                    Poly face = member.Faces()[o];
                    for (int n = 0; n < face.N(); ++n)
                        face.Set(n, face.GetVertex(n) + base);
                    mesh->AddFace(face);
                }
            }
            FinishWayMesh(*mesh);
            if (mesh->NSections() == 1 && mesh->Special() == head.Special() &&
                mesh->HasBlendSections() == head.HasBlendSections())
            {
                mesh->GetSection(0).surfMat = head.GetSection(0).surfMat;
                mesh->GetSection(0).material = head.GetSection(0).material;
                batch.merged = std::move(mesh);
                merged += batch.count;
                ++batched;
            }
            else
            {
                // not one section after all: keep the members (one batch each, as before)
                for (size_t k = i; k < j; ++k)
                    _wayBatches.push_back({static_cast<uint32_t>(k), 1u, nullptr});
                i = j;
                continue;
            }
        }
        _wayBatches.push_back(std::move(batch));
        i = j;
    }
    LOG_INFO(World, "Road ways batches (PERF-ROAD-BATCH{}): {} meshes -> {} batches, {} meshes in {} merged",
             enabled ? "" : " off", _wayMeshes.size(), _wayBatches.size(), merged, batched);
}

bool RoadNet::WaySurface(float x, float z, float tolerance, Texture** texture) const
{
    if (_waySegments.empty())
        return false;
    const int xx = toIntFloor(x * InvLandGrid);
    const int zz = toIntFloor(z * InvLandGrid);
    for (int zi = zz - 1; zi <= zz + 1; ++zi)
        for (int xi = xx - 1; xi <= xx + 1; ++xi)
        {
            if (!InRange(xi, zi))
                continue;
            const RoadList& roads = _roads(xi, zi);
            for (int i = 0; i < roads.Size(); ++i)
            {
                const RoadLink* link = roads[i];
                if (!link->IsWay())
                    continue;
                if (link->IsInside(Vector3(x, 0, z), tolerance))
                {
                    if (texture)
                        *texture = link->WayTexture();
                    return true;
                }
            }
        }
    return false;
}


// At a shared OSM node more than two road edges may meet. Legacy connection
// slots hold one neighbour per endpoint, so add extra slots for each additional
// branch without inserting junction P3D models.
void RoadNet::ConnectWayJunctions()
{
    if (_waySegments.empty())
        return;
    for (int x = 0; x < LandRange; ++x)
        for (int z = 0; z < LandRange; ++z)
        {
            const RoadList& list = _roads(x, z);
            for (int i = 0; i < list.Size(); ++i)
            {
                RoadLink* link = list[i];
                if (!link->IsWay())
                    continue;
                for (int end = 0; end < 2; ++end)
                {
                    const Vector3 p = link->PosConnections()[end];
                    for (int xx = x - 1; xx <= x + 1; ++xx)
                        for (int zz = z - 1; zz <= z + 1; ++zz)
                        {
                            if (!InRange(xx, zz))
                                continue;
                            const RoadList& near = _roads(xx, zz);
                            for (int j = 0; j < near.Size(); ++j)
                            {
                                RoadLink* other = near[j];
                                if (other == link || !other->IsWay())
                                    continue;
                                bool sameNode = false;
                                for (int k = 0; k < 2; ++k)
                                    if ((p - other->PosConnections()[k]).SquareSizeXZ() < 0.01f * 0.01f)
                                        sameNode = true;
                                if (!sameNode)
                                    continue;
                                bool aToB = false, bToA = false;
                                for (int k = 0; k < link->NConnections(); ++k)
                                    aToB |= link->Connections()[k] == other;
                                for (int k = 0; k < other->NConnections(); ++k)
                                    bToA |= other->Connections()[k] == link;
                                if ((!aToB && link->NConnections() >= link->MaxConnections()) ||
                                    (!bToA && other->NConnections() >= other->MaxConnections()))
                                    continue;
                                if (!aToB)
                                    link->AddConnection(p, other);
                                if (!bToA)
                                    other->AddConnection(p, link);
                            }
                        }
                }
            }
        }
}


void RoadNet::SampleWayRoute(const RoadPathArray& route, std::vector<Vector3>& goals, float spacing)
{
    goals.clear();
    if (route.Size() == 0)
        return;

    // Fine 2 m road links make excellent route geometry, but thousands of
    // them are too many strategic waypoints. Keep a goal approximately every
    // 18 m AND every sharp bend/junction, preserving corners for the driver.
    float totalLength = 0.f;
    for (int i = 1; i < route.Size(); ++i)
        totalLength += (route[i] - route[i - 1]).SizeXZ();
    const float step = floatMax(floatMax(spacing, 2.f), totalLength / 1200.f);

    goals.reserve(std::min(route.Size(), 1250));
    goals.push_back(route[0]);
    float sinceGoal = 0.f;
    for (int i = 1; i + 1 < route.Size(); ++i)
    {
        const Vector3 before = route[i] - route[i - 1];
        const Vector3 after = route[i + 1] - route[i];
        const float bLen = before.SizeXZ();
        const float aLen = after.SizeXZ();
        sinceGoal += bLen;
        const bool corner = bLen > 0.1f && aLen > 0.1f &&
            before.X() * after.X() + before.Z() * after.Z() < 0.7071f * bLen * aLen;
        if ((sinceGoal >= step || corner) &&
            (route[i] - goals.back()).SquareSizeXZ() > Square(3.f))
        {
            goals.push_back(route[i]);
            sinceGoal = 0.f;
        }
    }
    const Vector3 destination = route[route.Size() - 1];
    if (goals.size() > 1 &&
        (destination - goals.back()).SquareSizeXZ() < Square(2.f))
        goals.back() = destination;
    else
        goals.push_back(destination);
}


bool RoadNet::GetNearestWayPoint(Vector3Par pos, float maxDistance, Vector3& nearest) const
{
    if (_waySegments.empty() || maxDistance <= 0.f)
        return false;
    const int xx = toIntFloor(pos.X() * InvLandGrid);
    const int zz = toIntFloor(pos.Z() * InvLandGrid);
    const int cellRadius = std::max(1, static_cast<int>(std::ceil(maxDistance * InvLandGrid)) + 1);
    float bestDist2 = Square(maxDistance);
    bool found = false;
    for (int z = zz - cellRadius; z <= zz + cellRadius; ++z)
        for (int x = xx - cellRadius; x <= xx + cellRadius; ++x)
        {
            if (!InRange(x, z))
                continue;
            const RoadList& roads = _roads(x, z);
            for (int i = 0; i < roads.Size(); ++i)
            {
                const RoadLink* link = roads[i];
                if (!link->IsWay())
                    continue;
                const Vector3& from = link->PosConnections()[0];
                const Vector3& to = link->PosConnections()[1];
                const float dx = to.X() - from.X(), dz = to.Z() - from.Z();
                const float len2 = dx * dx + dz * dz;
                if (len2 < 1e-6f)
                    continue;
                const float t = std::clamp(((pos.X() - from.X()) * dx +
                    (pos.Z() - from.Z()) * dz) / len2, 0.f, 1.f);
                const Vector3 p = from + (to - from) * t;
                const float dist2 = (p - pos).SquareSizeXZ();
                if (dist2 < bestDist2)
                {
                    bestDist2 = dist2;
                    nearest = p;
                    found = true;
                }
            }
        }
    return found;
}


void RoadNet::RefreshWayHeights(Landscape* land)
{
    if (!land || _waySegments.empty())
        return;

    // The editor can modify terrain while units are present. Rebuilding
    // RoadNet here destroys RoadLink objects that AI still uses. Update only
    // vertical coordinates and normals: the X/Z road graph stays intact.
    for (auto& mesh : _wayMeshes)
    {
        for (int i = 0; i < mesh->NPos(); ++i)
        {
            Vector3& p = mesh->SetPos(i);
            float dX = 0, dZ = 0;
            p[1] = land->SurfaceY(p.X(), p.Z(), &dX, &dZ) + RoadWaySurfaceOffset;
            if (GGpuTerrainConform)
                continue; // the vertex shader re-pins and re-tilts; keep the flat GPU normal
            Vector3 n(-dX, 1, -dZ);
            n.Normalize();
            // Preserve the selected donor P3D's -Y lighting hemisphere
            // through terrain resampling/editor preview. Previously this
            // refresh silently replaced every donor normal with +Y.
            const bool donorNormalDown = mesh->Norm(i).Y() < 0.f;
            mesh->SetNorm(i) = WayLitNormal(n, donorNormalDown);
        }
        mesh->CalculateMinMax();
        mesh->InvalidateBuffer();
    }
    BuildWayBatches(); // the merged copies follow the new heights

    for (RoadWaySegment& seg : _waySegments)
    {
        seg.from[1] = land->SurfaceY(seg.from.X(), seg.from.Z()) + RoadWaySurfaceOffset;
        seg.to[1] = land->SurfaceY(seg.to.X(), seg.to.Z()) + RoadWaySurfaceOffset;
    }

    // Existing RoadLinks store positions by value, including extra branch
    // junction slots. Keep every pointer stable while updating heights.
    for (int x = 0; x < LandRange; ++x)
        for (int z = 0; z < LandRange; ++z)
        {
            RoadList& list = _roads(x, z);
            for (int i = 0; i < list.Size(); ++i)
            {
                RoadLink* link = list[i];
                if (!link->IsWay())
                    continue;
                // Link endpoints, including added intersection slots.
                link->UpdateWayHeights(land);
            }
        }
}

bool RoadNet::IsBuiltFor(const Landscape* land) const
{
    const char* name = land ? land->GetName() : nullptr;
    return land && _builtForLandscape == land && _builtForName == (name ? name : "");
}


} // namespace Poseidon
