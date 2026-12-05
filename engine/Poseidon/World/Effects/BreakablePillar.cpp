// SPDX-License-Identifier: GPL-3.0-or-later
#include <Poseidon/World/Effects/BreakablePillar.hpp>

#include <Poseidon/Core/Global.hpp>
#include <Poseidon/Foundation/Framework/Log.hpp>
#include <Poseidon/Graphics/Core/Engine.hpp>
#include <Poseidon/Graphics/Rendering/Shape/Shape.hpp>
#include <Poseidon/Graphics/Textures/PAADecoder.hpp>
#include <Poseidon/Graphics/Textures/TextureBank.hpp>
#include <Poseidon/Graphics/Textures/TexturePreload.hpp>
#include <Poseidon/World/Effects/ImpactDebris.hpp>
#include <Poseidon/World/Effects/PillarFracture.hpp>
#include <Poseidon/World/Model/Model.hpp>
#include <Poseidon/World/Model/ShapeAdapter.hpp>
#include <Poseidon/World/Physics/PhysicsBackend.hpp>
#include <Poseidon/World/Physics/PhysicsWorld.hpp>
#include <Poseidon/World/Scene/Camera/Camera.hpp>
#include <Poseidon/World/Scene/Object.hpp>
#include <Poseidon/World/Scene/Scene.hpp>
#include <Poseidon/World/Terrain/Landscape.hpp>
#include <Poseidon/World/World.hpp>
#include <Poseidon/World/Entities/Vehicles/Vehicle.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <map>
#include <string>
#include <cstring>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace Poseidon::BreakablePillar
{
int g_pillars = 0;

namespace
{
namespace Fracture = PillarFracture;
using Fracture::P3;

constexpr int MaxLoose = 700;      // blocks lying about, all pillars together
constexpr float LooseLife = 300.0f; // seconds
constexpr float Density = 2400.0f; // kg/m3

Vector3 V(P3 p) { return Vector3(p.x, p.y, p.z); }

/// Switches for finding faults without a rebuild between two captures (POSEIDON_PILLAR_<name>=1).
bool Switch(const char* name)
{
    const char* v = std::getenv(name);
    return v && v[0] == '1';
}

struct Triangle
{
    Vector3 p[3];
    float uv[3][2];
    Vector3 outward; // roughly: which way the solid's outside lies
    Texture* texture = nullptr;
};

/// A drawn model of loose triangles: flat-shaded, so that every edge of a block shows.
LODShapeWithShadow* MakeShape(const Triangle* triangles, size_t count)
{
    if (count == 0) return nullptr;
    LODShapeWithShadow* lShape = new LODShapeWithShadow;
    lShape->SetAutoCenter(false);
    Shape* shape = new Shape;
    lShape->AddShape(shape, 0);
    shape->ReallocTable(int(count) * 3);
    int next = 0;
    for (size_t index = 0; index < count; ++index)
    {
        const Triangle& t = triangles[index];
        Vector3 normal = (t.p[1] - t.p[0]).CrossProduct(t.p[2] - t.p[0]);
        const bool flip = normal.DotProduct(t.outward) < 0.0f;
        if (flip) normal = -normal;
        if (normal.SquareSize() < 1e-14f) normal = t.outward;
        normal.Normalize();
        const int first = next;
        for (int k = 0; k < 3; ++k)
        {
            shape->SetPos(next) = t.p[k];
            shape->SetNorm(next) = -normal; // Shape stores inward normals
            shape->SetUV(next, t.uv[k][0], t.uv[k][1]);
            shape->SetClip(next, ClipAll);
            ++next;
        }
        Poly poly;
        poly.Init();
        poly.SetN(3);
        poly.Set(0, VertexIndex(first));
        poly.Set(1, VertexIndex(first + (flip ? 2 : 1)));
        poly.Set(2, VertexIndex(first + (flip ? 1 : 2)));
        poly.SetTexture(t.texture ? t.texture : GScene->Preloaded(TextureWhite));
        shape->AddFace(poly);
    }
    // POSEIDON_PILLAR_NOCAST=1: the pieces cast no shadow (r20p: some of them are drawn unlit)
    static const bool noCast = Switch("POSEIDON_PILLAR_NOCAST");
    if (noCast) shape->OrSpecial(NoShadow);
    shape->FindSections();
    shape->CalculateHints();
    lShape->CalculateMinMax(true);
    // FRACTURE-VB (r65, 2026-11-21): a model made after the first frames drew dark grey -- r65 with
    // the band cache showed the pillar's top and bottom bands (made at the first build) in the
    // concrete's tone and its middle bands (made at a rebuild 8 s later) dark, from triangles equal
    // to the bit. A shape the bank loads gets its vertex buffer from ShapeBank::OptimizeAll or
    // OptimizeOneShape; ours is in no bank, so it was left to whatever drew it first. This is the
    // same dark storey as r20/r24 (blamed then on models over 1024 vertices) and the late-made
    // blocks of r35. So every model made here builds its buffers at once, as a loaded one does.
    // POSEIDON_PILLAR_NOVB=1: as before.
    static const bool noVb = Switch("POSEIDON_PILLAR_NOVB");
    if (!noVb) lShape->OptimizeRendering();
    return lShape;
}

/// What is drawn for one thing: one model, or several. r24: a model of more than 1024 vertices is
/// drawn without sunlight (the scene gives such a model another kind of vertex buffer) -- that was the
/// dark storey of r20, the dark block of r24 and every crater since the blocks break into fragments.
/// So no model here has more than 300 triangles; a larger thing is several models at the same place.
struct Mesh
{
    std::vector<Ref<LODShapeWithShadow>> parts;
    bool built = false;
};
Mesh MakeMesh(const std::vector<Triangle>& unsorted, size_t most = 300)
{
    Mesh mesh;
    mesh.built = true;
    // (r36b: a split block's outside drew in a flat sky-blue grey, its texture gone, while a whole
    // block's model rebuilt as late drew right. The split model is many fragments, its faces
    // alternating outside / break / outside ..., so FindSections made a section of every few
    // triangles; the whole block has a handful. The triangles go texture by texture now: two or
    // three sections per model, as a whole block has.)
    std::vector<Triangle> triangles = unsorted;
    std::stable_sort(triangles.begin(), triangles.end(),
                     [](const Triangle& a, const Triangle& b) { return a.texture < b.texture; });
    for (size_t first = 0; first < triangles.size(); first += most)
        if (LODShapeWithShadow* shape = MakeShape(triangles.data() + first, std::min(most, triangles.size() - first)))
            mesh.parts.push_back(shape);
    return mesh;
}

// The three textures every pillar shares. Never destroyed (static destruction runs after the engine
// has shut down).
struct Textures
{
    Ref<Texture> face, inside, steel;
};
Textures& Look()
{
    static Textures& t = *new Textures;
    if (!t.face && GEngine && GEngine->TextBank())
    {
        std::vector<uint8_t> px;
        // (MrDudeX, 2026-11-16, r34c: a split block's outside -- a model made after the pillar was --
        // drew in a flat sky-blue grey in the shade, the texture's own colour gone (pixels 128/130/144
        // against the face's 142/141/113), while the stony break texture on the same models drew. The
        // one difference between the two textures was the shape: 512 x 1024. Square now, as the break
        // texture is; POSEIDON_PILLAR_FACE_RECT=1 for the old one.)
        const bool rect = Switch("POSEIDON_PILLAR_FACE_RECT");
        const int fw = rect ? 512 : 1024, fh = 1024;
        Fracture::ConcreteFace(fw, fh, 1.1f, 3.6f, px);
        t.face = GEngine->TextBank()->CreateDynamic(fw, fh, px.data(), uint32_t(px.size()), true, AlphaStats::Opaque);
        Fracture::ConcreteBreak(256, px);
        t.inside = GEngine->TextBank()->CreateDynamic(256, 256, px.data(), uint32_t(px.size()), true, AlphaStats::Opaque);
    }
    // reinforcing steel: mill scale and rust
    if (!t.steel) t.steel = GlobLoadTexture("#(argb,8,8,3)color(0.230,0.135,0.090,1)");
    return t;
}

float Clamp01(float v) { return std::clamp(v, 0.004f, 0.996f); }

/// A face on the pillar's own outside: the texture runs over the whole side, foot at the bottom.
void OutsideTriangles(const Fracture::Params& p, const Fracture::Face& f, P3 origin, std::vector<Triangle>& out)
{
    Texture* texture = Look().face;
    const auto uv = [&](P3 q, float out2[2])
    {
        float u = 0.5f, v = 1.0f - q.y / p.height;
        switch (f.side)
        {
        case Fracture::SideMinusX: u = (q.z + p.halfZ) / (2.0f * p.halfZ); break;
        case Fracture::SidePlusX: u = 1.0f - (q.z + p.halfZ) / (2.0f * p.halfZ); break;
        case Fracture::SideMinusZ: u = 1.0f - (q.x + p.halfX) / (2.0f * p.halfX); break;
        case Fracture::SidePlusZ: u = (q.x + p.halfX) / (2.0f * p.halfX); break;
        default: // the top (and the foot, which nobody sees): a clean patch high on the side
            u = (q.x + p.halfX) / (2.0f * p.halfX);
            v = 0.12f + 0.2f * (q.z + p.halfZ) / (2.0f * p.halfZ);
            break;
        }
        out2[0] = Clamp01(u);
        out2[1] = Clamp01(v);
    };
    for (size_t k = 1; k + 1 < f.pts.size(); ++k)
    {
        Triangle t;
        const P3 q[3] = {f.pts[0], f.pts[k], f.pts[k + 1]};
        for (int c = 0; c < 3; ++c)
        {
            t.p[c] = V(q[c] - origin);
            uv(q[c], t.uv[c]);
        }
        t.outward = V(f.n);
        t.texture = texture;
        out.push_back(t);
    }
}

/// A break. Not a flat cut: the face is a low pyramid about a point pushed in or out by `relief` (a
/// share of the face's size), and with `fine` each side of the pyramid is broken once more. The piece
/// beyond gets the same shape from the other side (`key` and `fromLow` are the same for both), so the
/// two fit. r22: flat pale faces read as polygons, not as broken concrete.
void BreakTriangles(const Fracture::Face& f, P3 origin, uint32_t key, P3 fromLow, float relief, bool fine, float tile,
                    std::vector<Triangle>& out)
{
    const size_t n = f.pts.size();
    if (n < 3) return;
    Texture* texture = Look().inside;
    P3 mid;
    for (const P3& q : f.pts) mid = mid + q;
    mid = mid * (1.0f / float(n));
    const float size = std::sqrt(Fracture::Detail::PolygonArea(f.pts));
    const P3 u = Fracture::Normalized(Fracture::Cross(std::fabs(fromLow.y) < 0.9f ? P3{0, 1, 0} : P3{1, 0, 0}, fromLow));
    const P3 w = Fracture::Cross(fromLow, u);
    const P3 apex = mid + fromLow * ((Fracture::Hash(key, 1) - 0.5f) * relief * size) +
                    u * ((Fracture::Hash(key, 2) - 0.5f) * 0.3f * size) + w * ((Fracture::Hash(key, 3) - 0.5f) * 0.3f * size);
    // the stony texture, `tile` metres to the tile, laid somewhere of its own
    float lo[2] = {1e9f, 1e9f}, hi[2] = {-1e9f, -1e9f};
    const auto plane = [&](P3 q, float out2[2])
    {
        out2[0] = Fracture::Dot(q - mid, u) / tile;
        out2[1] = Fracture::Dot(q - mid, w) / tile;
    };
    for (const P3& q : f.pts)
    {
        float c[2];
        plane(q, c);
        for (int a = 0; a < 2; ++a)
        {
            lo[a] = std::min(lo[a], c[a]);
            hi[a] = std::max(hi[a], c[a]);
        }
    }
    float shift[2];
    for (int a = 0; a < 2; ++a)
    {
        const float span = std::min(hi[a] - lo[a], 0.98f);
        shift[a] = 0.01f + Fracture::Hash(key, 4 + uint32_t(a)) * (0.98f - span) - lo[a];
    }
    const auto add = [&](P3 a, P3 b, P3 c)
    {
        Triangle t;
        const P3 q[3] = {a, b, c};
        for (int k = 0; k < 3; ++k)
        {
            t.p[k] = V(q[k] - origin);
            float c2[2];
            plane(q[k], c2);
            t.uv[k][0] = Clamp01(c2[0] + shift[0]);
            t.uv[k][1] = Clamp01(c2[1] + shift[1]);
        }
        t.outward = V(f.n);
        t.texture = texture;
        out.push_back(t);
    };
    for (size_t k = 0; k < n; ++k)
    {
        const P3 a = f.pts[k], b = f.pts[(k + 1) % n];
        if (!fine || size < 0.12f)
        {
            add(a, b, apex);
            continue;
        }
        // the same edge has the same number on both sides: taken from where its middle lies
        const P3 em = (a + b) * 0.5f;
        const uint32_t edge = uint32_t(std::lround(em.x * 997.0f)) * 73856093u ^ uint32_t(std::lround(em.y * 997.0f)) * 19349663u ^
                              uint32_t(std::lround(em.z * 997.0f)) * 83492791u;
        const P3 knob = (a + b + apex) * (1.0f / 3.0f) + fromLow * ((Fracture::Hash(key ^ edge, 7) - 0.5f) * 0.32f * relief * size);
        add(a, b, knob);
        add(b, apex, knob);
        add(apex, a, knob);
    }
}

/// The triangles of one face of a block, about `origin`.
void BlockFace(const Fracture::Pillar& geo, int block, const Fracture::Face& f, P3 origin, std::vector<Triangle>& out)
{
    if (f.neighbour < 0)
    {
        OutsideTriangles(geo.params, f, origin, out);
        return;
    }
    const int low = std::min(block, f.neighbour), high = std::max(block, f.neighbour);
    const uint32_t key = uint32_t(low) * 7919u + uint32_t(high) * 104729u + geo.params.seed;
    BreakTriangles(f, origin, key, block == low ? f.n : f.n * -1.0f, 0.42f, true, 0.7f, out);
}

/// The triangles of one face of a fragment of `block` (Fracture::Subdivide).
void FragmentFace(const Fracture::Pillar& geo, int block, int fragment, const Fracture::Face& f, P3 origin,
                  std::vector<Triangle>& out)
{
    if (f.neighbour == -1)
    {
        OutsideTriangles(geo.params, f, origin, out);
        return;
    }
    if (f.neighbour <= -2)
    {
        // the block's own break towards the next block: the fragments share it, so it stays flat
        BreakTriangles(f, origin, uint32_t(block) * 2654435761u + uint32_t(fragment), f.n, 0.0f, false, 0.45f, out);
        return;
    }
    const int low = std::min(fragment, f.neighbour), high = std::max(fragment, f.neighbour);
    const uint32_t key = (uint32_t(block) * 40503u + uint32_t(low)) * 7919u + uint32_t(high) * 104729u + geo.params.seed;
    // (r25: a fragment's face is 10 cm; with the blocks' tile it showed two blurred stones and read as
    // a flat dark patch -- the craters looked unlit. More of the texture to the face.)
    BreakTriangles(f, origin, key, fragment == low ? f.n : f.n * -1.0f, 0.4f, false, 0.45f, out);
}

void BoxTriangles(P3 lo, P3 hi, Texture* texture, std::vector<Triangle>& out)
{
    const P3 c[8] = {{lo.x, lo.y, lo.z}, {hi.x, lo.y, lo.z}, {hi.x, lo.y, hi.z}, {lo.x, lo.y, hi.z},
                     {lo.x, hi.y, lo.z}, {hi.x, hi.y, lo.z}, {hi.x, hi.y, hi.z}, {lo.x, hi.y, hi.z}};
    static constexpr int quads[6][4] = {{0, 1, 2, 3}, {4, 5, 6, 7}, {0, 1, 5, 4}, {1, 2, 6, 5}, {2, 3, 7, 6}, {3, 0, 4, 7}};
    static constexpr float normals[6][3] = {{0, -1, 0}, {0, 1, 0}, {0, 0, -1}, {1, 0, 0}, {0, 0, 1}, {-1, 0, 0}};
    for (int q = 0; q < 6; ++q)
        for (int half = 0; half < 2; ++half)
        {
            Triangle t;
            const int idx[3] = {quads[q][0], quads[q][1 + half], quads[q][2 + half]};
            for (int k = 0; k < 3; ++k)
            {
                t.p[k] = V(c[idx[k]]);
                t.uv[k][0] = 0.2f + 0.3f * float(k);
                t.uv[k][1] = 0.3f + 0.2f * float(half);
            }
            t.outward = Vector3(normals[q][0], normals[q][1], normals[q][2]);
            t.texture = texture;
            out.push_back(t);
        }
}

/// The cage: the upright bars, and the stirrups round them every 22 cm.
Mesh CageMesh(const Fracture::Pillar& geo)
{
    const Fracture::Params& p = geo.params;
    Texture* steel = Look().steel;
    std::vector<Triangle> tris;
    const float bar = 0.011f, tie = 0.0065f;
    for (const auto& b : geo.bars)
        BoxTriangles({b[0] - bar, -0.25f, b[1] - bar}, {b[0] + bar, p.height - 0.045f, b[1] + bar}, steel, tris);
    const float rx = p.halfX - p.barInset + bar + tie, rz = p.halfZ - p.barInset + bar + tie;
    for (float y = 0.12f; y < p.height - 0.06f; y += 0.22f)
    {
        BoxTriangles({-rx - tie, y - tie, -rz - tie}, {rx + tie, y + tie, -rz + tie}, steel, tris);
        BoxTriangles({-rx - tie, y - tie, rz - tie}, {rx + tie, y + tie, rz + tie}, steel, tris);
        BoxTriangles({-rx - tie, y - tie, -rz - tie}, {-rx + tie, y + tie, rz + tie}, steel, tris);
        BoxTriangles({rx - tie, y - tie, -rz - tie}, {rx + tie, y + tie, rz + tie}, steel, tris);
    }
    return MakeMesh(tris);
}

// ---- the object the rest of the engine sees: a footing, and a box to collide with -----------------
using IrVertex = Model::Vertex;
using IrPoint = decltype(IrVertex::position);
using IrMesh = Model::Mesh;

// Clockwise from outside; Poly's (p2-p0)x(p1-p0) points INTO each solid (as Dev/Diag/CaveMesh.cpp).
constexpr int kFaces[6][4] = {{0, 1, 2, 3}, {4, 7, 6, 5}, {0, 4, 5, 1}, {1, 5, 6, 2}, {2, 6, 7, 3}, {3, 7, 4, 0}};

std::array<IrPoint, 8> Corners(IrPoint lo, IrPoint hi)
{
    return {{{lo.x, lo.y, lo.z}, {hi.x, lo.y, lo.z}, {hi.x, lo.y, hi.z}, {lo.x, lo.y, hi.z},
             {lo.x, hi.y, lo.z}, {hi.x, hi.y, lo.z}, {hi.x, hi.y, hi.z}, {lo.x, hi.y, hi.z}}};
}

void AddSolid(IrMesh& mesh, IrPoint lo, IrPoint hi, int component)
{
    const auto points = Corners(lo, hi);
    const auto firstVertex = static_cast<std::uint32_t>(mesh.vertices.size());
    Model::NamedSelection selection("component0" + std::to_string(component));
    for (const auto& point : points)
    {
        selection.vertexIndices.push_back(static_cast<std::uint32_t>(mesh.vertices.size()));
        mesh.vertices.emplace_back(point, IrPoint{0, 1, 0}, Model::Vector2{}, Model::VertexFlags::ClipAll);
        mesh.vertexMass.push_back(1200.0f); // Object::IsPassable tests mass < 10
    }
    for (const auto& face : kFaces)
    {
        Model::Quad quad(firstVertex + face[0], firstVertex + face[1], firstVertex + face[2], firstVertex + face[3]);
        quad.originalIndex = static_cast<std::uint32_t>(mesh.quads.size());
        selection.triangleIndices.push_back(quad.originalIndex);
        mesh.quads.push_back(quad);
    }
    mesh.selections.push_back(std::move(selection));
}

void AddVisual(IrMesh& mesh, IrPoint lo, IrPoint hi)
{
    const auto points = Corners(lo, hi);
    for (int f = 0; f < 6; ++f)
    {
        IrPoint centre;
        for (int c : kFaces[f])
        {
            centre.x += points[c].x * 0.25f;
            centre.y += points[c].y * 0.25f;
            centre.z += points[c].z * 0.25f;
        }
        for (int edge = 0; edge < 4; ++edge)
        {
            const IrPoint a = points[kFaces[f][edge]], b = points[kFaces[f][(edge + 1) % 4]];
            const float ax = centre.x - a.x, ay = centre.y - a.y, az = centre.z - a.z;
            const float bx = b.x - a.x, by = b.y - a.y, bz = b.z - a.z;
            IrPoint normal{ay * bz - az * by, az * bx - ax * bz, ax * by - ay * bx};
            const float length = std::sqrt(normal.x * normal.x + normal.y * normal.y + normal.z * normal.z);
            const float inverse = length > 1e-12f ? 1.0f / length : 0.0f;
            normal.x *= inverse;
            normal.y *= inverse;
            normal.z *= inverse;
            const auto base = static_cast<std::uint32_t>(mesh.vertices.size());
            mesh.vertices.emplace_back(a, normal, Model::Vector2{0, 0}, Model::VertexFlags::ClipAll);
            mesh.vertices.emplace_back(b, normal, Model::Vector2{1, 0}, Model::VertexFlags::ClipAll);
            mesh.vertices.emplace_back(centre, normal, Model::Vector2{0.5f, 1}, Model::VertexFlags::ClipAll);
            Model::Triangle triangle(base, base + 1, base + 2, 0u);
            triangle.originalIndex = static_cast<std::uint32_t>(mesh.triangles.size());
            mesh.triangles.push_back(triangle);
        }
    }
}

LODShapeWithShadow* BoxModel(const Fracture::Params& p)
{
    static int serial = 0;
    Model::Model model;
    model.sourceFormat = "MLOD";
    model.sourceVersion = 11;
    model.sourcePath = "generated\\breakable-pillar-" + std::to_string(++serial) + ".p3d";
    model.autoCenterEnabled = 0;
    IrMesh visual, geometry;
    visual.materials.emplace_back("pillar-footing", "#(argb,8,8,3)color(0.30,0.30,0.29,1,DT)");
    // what is seen of the object itself: the footing the pillar stands on
    AddVisual(visual, IrPoint{-p.halfX - 0.07f, -0.4f, -p.halfZ - 0.07f}, IrPoint{p.halfX + 0.07f, 0.025f, p.halfZ + 0.07f});
    AddSolid(geometry, IrPoint{-p.halfX, -0.4f, -p.halfZ}, IrPoint{p.halfX, p.height, p.halfZ}, 1);
    geometry.properties.emplace_back("autocenter", "0");
    geometry.properties.emplace_back("dammage", "No"); // it breaks here, block by block, not by the damage model
    geometry.properties.emplace_back("map", "rock");
    visual.properties = geometry.properties;
    model.lodLevels.emplace_back(0.0f, visual);
    model.lodLevels.emplace_back(1.0e13f, geometry);
    geometry.vertexMass.clear();
    model.lodLevels.emplace_back(6.0e15f, geometry);
    model.lodLevels.emplace_back(7.0e15f, geometry);
    model.geometryIdx = 1;
    model.geometryViewIdx = 2;
    model.geometryFireIdx = 3;
    return Model::ShapeAdapter::convertToLODShape(model);
}

// ---- the pillars ----------------------------------------------------------------------------------
/// FRACTURE-003: a block that small arms have started on: cut into fragments, some of them gone.
struct Split
{
    std::vector<Fracture::Cell> cells;
    std::vector<uint8_t> held;
    std::vector<float> damage;
    std::vector<Mesh> meshes; // each fragment's own, for when it lies on the ground
    Mesh mesh;                // what is left of the block (about the block's centre)
    int left = 0;
    float volumeLeft = 0;
    bool dirty = true;
    bool solidDirty = true; // its static body no longer matches what is left
};

struct Live
{
    Fracture::Pillar geo;
    Ref<Object> object;
    Vector3 origin;     // the foot's middle, world
    Vector3 ax, ay, az; // the pillar's axes, world, unit
    std::vector<uint8_t> held, shown;
    std::vector<float> damage;
    std::vector<Split*> split; // null: the block is whole
    // The blocks in place as static bodies of the physics world, so that what comes loose lands on
    // them and does not fall through the pillar (one body a block; a split block's is its fragments).
    std::vector<Physics::BodyId> solid;
    std::uint64_t solidWorld = 0; // the physics world's generation they were made in
    bool solidBuilt = false;
    size_t solidNext = 0; // FRACTURE-SOLID-STEP: the blocks before this one have their bodies
    std::vector<Mesh> cellMesh;
    Mesh cage;
    int inPlace = 0;
    // FRACTURE-LOD-002: every whole, unhit block in place as one model (Draw, Merged)
    // one merged model per band of blocks (MERGE-BAND), each about the middle of its own blocks
    struct Band
    {
        Mesh mesh;
        P3 about{0.0f, 0.0f, 0.0f};
    };
    std::vector<Band> merged;
    // MERGE-CACHE: every band model made, by what it holds, kept for when the same band comes back
    std::unordered_map<uint64_t, Mesh> bandCache;
    int mergeBuilds = 0, mergeHits = 0, mergeMade = 0; // since the last log line
    float mergeLogAt = 0.0f;
    bool mergedBuilt = false;
    std::vector<uint8_t> inMerged; // which blocks `merged` holds
    float mergedAt = -1.0f;

    ~Live()
    {
        for (Split* part : split) delete part;
    }
    Vector3 ToWorld(P3 q) const { return origin + ax * q.x + ay * q.y + az * q.z; }
    Vector3 DirToWorld(P3 q) const { return ax * q.x + ay * q.y + az * q.z; }
    P3 ToLocal(Vector3Par w) const
    {
        const Vector3 d = w - origin;
        return {d.DotProduct(ax), d.DotProduct(ay), d.DotProduct(az)};
    }
    P3 DirToLocal(Vector3Par d) const { return {d.DotProduct(ax), d.DotProduct(ay), d.DotProduct(az)}; }
};
std::vector<Live*>& s_pillars = *new std::vector<Live*>;

struct Loose
{
    Physics::BodyId body;
    Mesh mesh;
    float born = 0;
    float mass = 1;
    // P6: the first time it strikes something (LandingDust)
    Vector3 lastVelocity{VZero};
    float lastAt = -1.0f; // < 0: no velocity sampled yet (or a push from outside since)
    bool landed = false;
    bool quiet = false; // knocked out by small arms: no dust when it lands (owner)
};
std::vector<Loose>& s_loose = *new std::vector<Loose>;
std::vector<Ref<ObjectColored>>& s_drawn = *new std::vector<Ref<ObjectColored>>;
uint32_t s_shots = 0;

// P6: a round of small arms (pistol, rifle, 7.62 machine gun) is being taken (Bullet): what it knocks out
// raises no dust (owner: "bei Pistole/Gewehr/MG kein Staubbusch")
bool s_smallArms = false;

// ---- P6 (VFX audit, "Bruch -> Partikel"; ue-vfx-quellcode-analyse 3.3, the Chaos break-data emitter) -------
// A piece that comes loose throws off splinters and, being stone, a few short sparks: the renderer expands a
// BREAK burst (ImpactDebris::Burst::fracture) into 6-15 splinters that keep 65 % of the piece's velocity plus
// 1.5-6 m/s inside 30 degrees of it, 0.3-12 m/s in the end, and 4-6 sparks with a chance of 0.8.
// A brake on the amount, as the break-data query has it: at most one break a 10 cm cell and 40 breaks in all
// in each 1/15 s. Switches (environment):
//   POSEIDON_PILLAR_SPLINTERS=0    no break bursts
//   POSEIDON_PILLAR_BREAK_SPARKS=0 break bursts without sparks
//   POSEIDON_PILLAR_BREAK_LIMIT=0  no brake on the amount
//   POSEIDON_PILLAR_LAND_DUST=0    no dust when a piece first lands (LandingDust)
//   POSEIDON_PILLAR_HIT_IMPULSE=s  share of a round's impulse the piece it knocks loose takes along (0.5; 0 off)
float EnvFloat(const char* name, float fallback, float lo, float hi)
{
    const char* v = std::getenv(name);
    if (!v || !*v) return fallback;
    const float f = float(std::atof(v));
    return std::isfinite(f) ? std::clamp(f, lo, hi) : fallback;
}
bool EnvOn(const char* name)
{
    const char* v = std::getenv(name);
    return !(v && v[0] == '0');
}

/// The brake: true when a break at `at` may still show in this 1/15 s.
bool BreakAllowed(Vector3Par at)
{
    static const bool limit = EnvOn("POSEIDON_PILLAR_BREAK_LIMIT");
    if (!limit) return true;
    constexpr float Window = 1.0f / 15.0f, Cell = 0.10f;
    constexpr int MostPerWindow = 40;
    static float start = -1.0f;
    static int events = 0;
    static auto& cells = *new std::unordered_set<uint64_t>;
    const float now = Glob.time.toFloat();
    if (start < 0.0f || now - start >= Window || now < start)
    {
        start = now;
        events = 0;
        cells.clear();
    }
    if (events >= MostPerWindow) return false;
    const auto q = [](float v) { return uint64_t(int64_t(std::floor(v / Cell)) & 0x1fffff); };
    const uint64_t key = q(at.X()) | (q(at.Y()) << 21) | (q(at.Z()) << 42);
    if (!cells.insert(key).second) return false;
    ++events;
    return true;
}

/// The splinters and sparks of a piece of `size` m that leaves at `velocity`, from `at` out of the face `out`.
void BreakBurst(Vector3Par at, Vector3Par out, Vector3Par velocity, float size)
{
    static const bool on = EnvOn("POSEIDON_PILLAR_SPLINTERS");
    static const bool sparks = EnvOn("POSEIDON_PILLAR_BREAK_SPARKS");
    if (!on || !ImpactDebris::Consumed() || !GScene || !GScene->GetCamera()) return;
    const float distance = GScene->GetCamera()->Position().Distance(at);
    const float detail = ImpactDebris::DistanceDetail(distance);
    if (detail <= 0.0f || distance > 150.0f) return;
    if (!BreakAllowed(at)) return;
    ImpactDebris::Burst b;
    b.fracture = true;
    b.pos = at;
    b.normal = out;
    const float speed = velocity.Size();
    b.dir = speed > 1e-4f ? velocity * (1.0f / speed) : out;
    b.speed = speed;
    b.spread = 30.0f * 0.0174532925f;
    // 6 for a fragment of 8 cm .. 15 for a block of 40 cm and more; thinned with the distance, never under 3
    const float t = std::clamp((size - 0.08f) / 0.32f, 0.0f, 1.0f);
    b.pieces = std::clamp(std::round((6.0f + 9.0f * t) * std::max(detail, 0.4f)), 3.0f, 15.0f);
    // the concrete's pale inside, darker as chips are (MakeBurst)
    b.color[0] = 0.42f; b.color[1] = 0.42f; b.color[2] = 0.41f;
    b.maxPiece = std::clamp(0.06f * size, 0.008f, 0.03f);
    b.elongation = 1.4f;
    b.flatness = 0.6f;
    b.sparks = sparks ? 0.5f : 0.0f; // stone: 4-6 sparks with a chance of 0.8 (debris/mod.rs)
    b.restitution = 0.3f;
    b.jitter = std::clamp(0.4f * size, 0.02f, 0.15f);
    b.lifeScale = 1.0f;
    b.dust = 0.0f;
    b.detail = detail;
    ImpactDebris::Report(b);
}

/// A small puff of dust where a piece first strikes the ground (or the rubble) faster than 2 m/s.
void LandingDust(Vector3Par at)
{
    if (!ImpactDebris::Consumed() || !GScene || !GScene->GetCamera()) return;
    const float distance = GScene->GetCamera()->Position().Distance(at);
    const float detail = ImpactDebris::DistanceDetail(distance);
    if (detail <= 0.0f || distance > 150.0f) return;
    // at most four puffs in each 1/15 s (the renderer also merges puffs close together, clouds.rs)
    static float start = -1.0f;
    static int puffs = 0;
    const float now = Glob.time.toFloat();
    if (start < 0.0f || now - start >= 1.0f / 15.0f || now < start)
    {
        start = now;
        puffs = 0;
    }
    if (++puffs > 4) return;
    ImpactDebris::Burst b;
    b.pos = at;
    b.normal = Vector3(0, 1, 0);
    b.dir = Vector3(0, -1, 0);
    b.pieces = 0.0f; // dust alone
    b.spread = 0.8f;
    b.color[0] = 0.60f; b.color[1] = 0.60f; b.color[2] = 0.59f;
    // a wisp: half a rifle round's bush of old (2), before ImpactDebris's own 55 %
    b.dust = 1.0f;
    b.detail = detail;
    ImpactDebris::Report(b);
}

// Where a rocket last struck (Strike), for the explosion the engine reports a moment later.
const Object* s_struck = nullptr;
Vector3 s_struckAt, s_struckDir;
float s_struckTime = -100.0f;

Live* Find(const Object* object)
{
    for (Live* live : s_pillars)
        if (live->object.GetRef() == object) return live;
    return nullptr;
}

const Mesh& CellMesh(Live& live, int i)
{
    Mesh& slot = live.cellMesh[size_t(i)];
    if (!slot.built)
    {
        const Fracture::Cell& cell = live.geo.cells[size_t(i)];
        std::vector<Triangle> tris;
        for (const Fracture::Face& f : cell.faces) BlockFace(live.geo, i, f, cell.centre, tris);
        slot = MakeMesh(tris);
    }
    return slot;
}

const Mesh& FragmentMesh(Live& live, int block, int fragment)
{
    Split& part = *live.split[size_t(block)];
    Mesh& slot = part.meshes[size_t(fragment)];
    if (!slot.built)
    {
        const Fracture::Cell& cell = part.cells[size_t(fragment)];
        std::vector<Triangle> tris;
        for (const Fracture::Face& f : cell.faces) FragmentFace(live.geo, block, fragment, f, cell.centre, tris);
        slot = MakeMesh(tris);
    }
    return slot;
}

/// What is left of a split block, as one model: every face of a fragment in place that does not lie
/// against another fragment in place.
const Mesh& SplitMesh(Live& live, int block)
{
    Split& part = *live.split[size_t(block)];
    if (part.dirty)
    {
        std::vector<Triangle> tris;
        for (size_t k = 0; k < part.cells.size(); ++k)
        {
            if (!part.held[k]) continue;
            // POSEIDON_PILLAR_SPLIT_OUTSIDE=1 (diagnosis, r37: a split block draws flat sky-blue grey):
            // only the faces on the pillar's outside
            static const bool outsideOnly = Switch("POSEIDON_PILLAR_SPLIT_OUTSIDE");
            for (const Fracture::Face& f : part.cells[k].faces)
            {
                if (f.neighbour >= 0 && part.held[size_t(f.neighbour)]) continue;
                if (outsideOnly && f.neighbour != -1) continue;
                FragmentFace(live.geo, block, int(k), f, live.geo.cells[size_t(block)].centre, tris);
            }
        }
        // the renderer keeps what it uploaded for a model, so a changed block is a new model; the old
        // one is kept a while longer, so that its address is not handed to the next one at once
        static auto& retired = *new std::vector<Ref<LODShapeWithShadow>>;
        static size_t next = 0;
        for (const Ref<LODShapeWithShadow>& old : part.mesh.parts)
        {
            if (retired.size() < 512)
                retired.push_back(old);
            else
                retired[next++ % 512] = old;
        }
        part.mesh = MakeMesh(tris);
        part.dirty = false;
    }
    return part.mesh;
}

void DropSolid(Live& live);

void MakeWhole(Live& live)
{
    DropSolid(live);
    const size_t count = live.geo.cells.size();
    live.held.assign(count, 1);
    live.shown.assign(count, 0);
    live.damage.assign(count, 0.0f);
    for (Split*& part : live.split)
    {
        delete part;
        part = nullptr;
    }
    live.split.assign(count, nullptr);
    live.inPlace = int(count);
    for (size_t i = 0; i < count; ++i) live.shown[i] = live.geo.cells[i].outside ? 1 : 0;
}

/// A block is drawn when it is in place and any of it can be seen: it lies at the surface, it has
/// lost fragments, or a neighbour has gone or is no longer whole.
void Reshow(Live& live)
{
    for (size_t i = 0; i < live.geo.cells.size(); ++i)
    {
        if (!live.held[i])
        {
            live.shown[i] = 0;
            continue;
        }
        const Fracture::Cell& cell = live.geo.cells[i];
        bool seen = cell.outside || live.split[i] != nullptr;
        if (!seen)
            for (const Fracture::Face& f : cell.faces)
                if (f.neighbour >= 0 && (!live.held[size_t(f.neighbour)] || live.split[size_t(f.neighbour)]))
                {
                    seen = true;
                    break;
                }
        live.shown[i] = seen ? 1 : 0;
    }
}

float Strength(const Fracture::Cell& cell)
{
    return std::clamp(cell.volume / 0.009f, 0.5f, 2.4f) * (cell.tied ? 1.25f : 1.0f);
}
// (MrDudeX, 2026-11-16: "jeder zweite Einschlag erzeugt keinen Einschlag oder kleines Stueck" -- a rifle
// round's blow is 0.8-1.2 and a fragment needed up to 1.9: every rifle round now takes one; a pistol
// round, 0.36-0.54, one of the small ones or every second)
float FragmentStrength(const Fracture::Cell& cell) { return std::clamp(cell.volume / 0.0011f, 0.35f, 0.78f); }

// The ground the loose blocks land on. The physics world has no terrain of its own accord (r21: every
// block fell through the grass and was gone), and it holds one height field at a time -- so the field
// is the 32 m round the pillar that is being shot at, sampled from the drawn surface every 25 cm, and
// laid again when somebody else (a ragdoll, another pillar) has put theirs in its place.
const void* s_groundOwner = nullptr;
std::uint64_t s_groundSerial = 0;
void EnsureGround(const Vector3& origin, const void* owner, Physics::PhysicsWorld& world)
{
    if (s_groundOwner == owner && s_groundSerial == world.TerrainMutationSerial()) return;
    if (!GLandscape) return;
    constexpr int grid = 129;
    constexpr float spacing = 0.25f;
    const float originX = origin.X() - 0.5f * float(grid - 1) * spacing, originZ = origin.Z() - 0.5f * float(grid - 1) * spacing;
    std::vector<float> heights(size_t(grid) * size_t(grid));
    for (int z = 0; z < grid; ++z)
        for (int x = 0; x < grid; ++x)
        {
            const float y = GLandscape->SurfaceY(originX + float(x) * spacing, originZ + float(z) * spacing);
            heights[size_t(z) * grid + size_t(x)] = std::isfinite(y) ? y : origin.Y();
        }
    const bool ok = world.SetTerrain(heights.data(), grid, grid, spacing, originX, originZ);
    s_groundOwner = ok ? owner : nullptr;
    s_groundSerial = world.TerrainMutationSerial();
    static int logged = 0;
    if (logged < 8)
    {
        ++logged;
        LOG_INFO(World, "BreakablePillar: ground {}x{} at {:.2f} m round [{:.1f},{:.1f}] -> {}", grid, grid, spacing, origin.X(),
                 origin.Z(), ok ? "laid" : "REFUSED");
    }
}

Matrix4 PillarFrame(const Live& live)
{
    Matrix4 frame(MIdentity);
    Matrix3 orientation;
    orientation.SetDirectionAside(live.ax);
    orientation.SetDirectionUp(live.ay);
    orientation.SetDirection(live.az);
    frame.SetOrientation(orientation);
    frame.SetPosition(live.origin);
    return frame;
}

/// The static body of block `i`: the block itself, or what is left of its fragments.
void MakeSolid(Live& live, int i, Physics::PhysicsWorld& world)
{
    Physics::BodyId& slot = live.solid[size_t(i)];
    if (slot.IsValid()) world.Remove(slot);
    slot = Physics::BodyId{};
    if (!live.held[size_t(i)]) return;
    std::vector<std::vector<Vector3>> points;
    const auto add = [&](const Fracture::Cell& cell)
    {
        if (cell.corners.size() < 4) return;
        std::vector<Vector3> hull;
        for (const P3& q : cell.corners)
        {
            if (hull.size() >= 64) break;
            hull.push_back(V(q)); // pillar space: the body stands at the pillar's foot
        }
        points.push_back(std::move(hull));
    };
    if (Split* part = live.split[size_t(i)])
    {
        for (size_t k = 0; k < part->cells.size(); ++k)
            if (part->held[k]) add(part->cells[k]);
        part->solidDirty = false;
    }
    else
        add(live.geo.cells[size_t(i)]);
    if (points.empty()) return;
    std::vector<Physics::ConvexPiece> pieces(points.size());
    for (size_t k = 0; k < points.size(); ++k)
    {
        pieces[k].points = points[k].data();
        pieces[k].count = int(points[k].size());
    }
    slot = world.AddStaticPieces(pieces.data(), int(pieces.size()), PillarFrame(live));
}

/// Makes the static bodies of every block in place (once per physics world), and brings the ones of
/// split blocks that have lost fragments up to date. POSEIDON_PILLAR_SOLID=0: none (as before).
/// FRACTURE-SOLID-STEP (MrDudeX, 2026-11-20): a pillar's blocks become static bodies a few at a time,
/// from the frame it stands, not all at the first piece that comes loose. r53s50: the first volley into
/// fifty pillars made 20 000 bodies at once, 5 ms a pillar, and the frame stood for a third of a second.
/// Makes up to `budget` bodies (counting it down); true when this call finished the pillar's set.
bool SolidStep(Live& live, Physics::PhysicsWorld& world, int& budget)
{
    const size_t count = live.geo.cells.size();
    if (!live.solidBuilt || live.solidWorld != world.Generation() || live.solid.size() != count)
    {
        // another world (or none yet): the old ids mean nothing in it
        live.solid.assign(count, Physics::BodyId{});
        live.solidWorld = world.Generation();
        live.solidBuilt = true;
        live.solidNext = 0;
    }
    if (live.solidNext >= count) return false;
    while (live.solidNext < count && budget > 0)
    {
        MakeSolid(live, int(live.solidNext++), world);
        --budget;
    }
    if (live.solidNext < count) return false;
    int made = 0;
    for (const Physics::BodyId& body : live.solid) made += body.IsValid() ? 1 : 0;
    LOG_INFO(World, "BreakablePillar: {} of {} blocks in place are solid to the loose ones", made, live.inPlace);
    return true;
}

void EnsureSolid(Live& live, Physics::PhysicsWorld& world)
{
    static const bool off = []
    {
        const char* v = std::getenv("POSEIDON_PILLAR_SOLID");
        return v && v[0] == '0';
    }();
    if (off) return;
    const size_t count = live.geo.cells.size();
    int all = 1 << 30;
    if (SolidStep(live, world, all)) return;
    for (size_t i = 0; i < count; ++i)
    {
        if (!live.held[i])
        {
            if (live.solid[i].IsValid())
            {
                world.Remove(live.solid[i]);
                live.solid[i] = Physics::BodyId{};
            }
            continue;
        }
        if (live.split[i] && live.split[i]->solidDirty) MakeSolid(live, int(i), world);
    }
}

/// Takes the pillar's static bodies out of the physics world (it is made whole, or goes).
void DropSolid(Live& live)
{
    auto* world = Physics::GetPhysicsWorld();
    if (world && world->IsCreated() && live.solidBuilt && live.solidWorld == world->Generation())
        for (const Physics::BodyId& body : live.solid)
            if (body.IsValid()) world->Remove(body);
    live.solid.clear();
    live.solidBuilt = false;
    live.solidNext = 0;
}

void Dust(Vector3Par at, Vector3Par away, float hit);
Vector3 Outward(const Live& live, P3 centre);

/// One piece (a block or a fragment) becomes a body of its own.
void Spawn(Live& live, const Fracture::Cell& cell, const Mesh& mesh, Vector3Par velocity, Vector3Par spin)
{
    // FRACTURE-BUDGET (MrDudeX, 2026-11-20): at most so many new bodies a frame; the rest go up as
    // dust. r52s50: fifty pillars shelled at once put hundreds of pieces into Box3D in one step, and
    // the physics took 12.5 ms a tick with the frame stalled four times. A street coming down reads as
    // a cloud and a heap, not as every block. POSEIDON_PILLAR_SPAWNS=n (48 a frame by default).
    static const int budget = [] {
        const char* v = std::getenv("POSEIDON_PILLAR_SPAWNS");
        return v ? std::clamp(std::atoi(v), 1, 100000) : 48;
    }();
    static float frameTime = -1.0f;
    static int spawned = 0;
    const float now = Glob.time.toFloat();
    if (now != frameTime)
    {
        frameTime = now;
        spawned = 0;
    }
    if (++spawned > budget)
    {
        // (one puff for every fourth piece let go: the debris has budgets of its own)
        if ((spawned - budget) % 4 == 1)
        {
            Vector3 away = velocity;
            if (away.SquareSize() < 1e-6f) away = Vector3(0, 1, 0);
            Dust(live.ToWorld(cell.centre), away, 11.0f);
        }
        return;
    }
    auto& world = Physics::EnsurePhysicsWorld();
    if (!world.Create()) return;
    EnsureGround(live.origin, &live, world);
    EnsureSolid(live, world); // (the piece that is leaving is no longer "in place": its body goes here)
    while (int(s_loose.size()) >= MaxLoose)
    {
        world.Remove(s_loose.front().body);
        s_loose.erase(s_loose.begin());
    }
    std::array<Vector3, 64> pts;
    int points = 0;
    for (const P3& q : cell.corners)
    {
        if (points >= 64) break;
        pts[size_t(points++)] = V(q - cell.centre);
    }
    if (points < 4) return;
    Physics::ConvexPiece piece;
    piece.points = pts.data();
    piece.count = points;
    Matrix4 frame(MIdentity);
    Matrix3 orientation;
    orientation.SetDirectionAside(live.ax);
    orientation.SetDirectionUp(live.ay);
    orientation.SetDirection(live.az);
    frame.SetOrientation(orientation);
    frame.SetPosition(live.ToWorld(cell.centre));
    Physics::ArticulatedInitialMotion motion;
    motion.linear = velocity;
    motion.angular = spin;
    // each piece its own family: the pieces pile up on one another
    static int family = -2;
    motion.collisionFamily = family;
    if (--family < -30000) family = -2;
    const float mass = std::max(Density * cell.volume, 0.3f);
    const Physics::BodyId body = world.SpawnArticulatedPiece(piece, frame, mass, motion);
    if (!body.IsValid()) return;
    Loose loose{body, mesh, Glob.time.toFloat(), mass};
    loose.quiet = s_smallArms;
    s_loose.push_back(loose);
    // P6: what it throws off as it leaves, from its face out of the pillar
    const Vector3 out = Outward(live, cell.centre);
    const float size = std::cbrt(std::max(cell.volume, 1e-6f));
    BreakBurst(live.ToWorld(cell.centre) + out * (0.5f * size), out, velocity, size);
}

Vector3 Jitter(uint32_t seed, float size)
{
    return Vector3(Fracture::Hash(seed, 21) - 0.5f, Fracture::Hash(seed, 22) - 0.5f, Fracture::Hash(seed, 23) - 0.5f) * size;
}

/// Cuts a block into its fragments (once).
Split& SplitBlock(Live& live, int i)
{
    Split*& slot = live.split[size_t(i)];
    if (!slot)
    {
        const Fracture::Cell& block = live.geo.cells[size_t(i)];
        slot = new Split;
        // 8 to 14 cm: what a rifle round breaks off concrete; a large block gives larger fragments
        const float spacing = std::max(0.085f, std::cbrt(block.volume / 22.0f));
        slot->cells = Fracture::Subdivide(block, spacing, 28, live.geo.params.seed * 31u + uint32_t(i) * 2654435761u);
        const size_t count = slot->cells.size();
        slot->held.assign(count, 1);
        slot->damage.assign(count, 0.0f);
        slot->meshes.resize(count);
        slot->left = int(count);
        slot->volumeLeft = block.volume;
    }
    return *slot;
}

/// The block leaves the pillar: whole, or -- if it has been cut -- as what is left of its fragments.
void Release(Live& live, int i, Vector3Par velocity, Vector3Par spin)
{
    if (!live.held[size_t(i)]) return;
    live.held[size_t(i)] = 0;
    --live.inPlace;
    const Fracture::Cell& cell = live.geo.cells[size_t(i)];
    static int logged = 0;
    if (logged < 60)
    {
        ++logged;
        LOG_INFO(World, "BreakablePillar: block {} loose ({:.0f} kg{}), {} left in place", i, Density * cell.volume,
                 live.split[size_t(i)] ? ", in fragments" : "", live.inPlace);
    }
    if (Split* part = live.split[size_t(i)])
    {
        for (size_t k = 0; k < part->cells.size(); ++k)
        {
            if (!part->held[k]) continue;
            part->held[k] = 0;
            const uint32_t seed = ++s_shots * 2654435761u + uint32_t(k);
            Spawn(live, part->cells[k], FragmentMesh(live, i, int(k)), velocity + Jitter(seed, 1.2f), spin + Jitter(seed ^ 0x55u, 6.0f));
        }
        part->left = 0;
        part->volumeLeft = 0.0f;
        return;
    }
    Spawn(live, cell, CellMesh(live, i), velocity, spin);
}

/// A block breaks up as it leaves: every fragment its own way (the middle of an explosion).
void Shatter(Live& live, int i, Vector3Par velocity, float scatter)
{
    if (!live.held[size_t(i)]) return;
    SplitBlock(live, i);
    Release(live, i, velocity, Vector3(scatter, scatter * 0.5f, -scatter));
}

/// Which way a block leaves: out of the pillar, away from its axis.
Vector3 Outward(const Live& live, P3 centre)
{
    const Fracture::Params& p = live.geo.params;
    // towards the nearest side
    const float dx = p.halfX - std::fabs(centre.x), dz = p.halfZ - std::fabs(centre.z);
    P3 out{0, 0, 0};
    if (dx < dz)
        out.x = centre.x < 0.0f ? -1.0f : 1.0f;
    else
        out.z = centre.z < 0.0f ? -1.0f : 1.0f;
    return live.DirToWorld(out);
}

/// After blocks have gone: whatever is left without support falls.
void LetFall(Live& live)
{
    std::vector<uint8_t> supported;
    Fracture::Supported(live.geo, live.held, supported);
    for (size_t i = 0; i < live.held.size(); ++i)
    {
        if (!live.held[i] || supported[i]) continue;
        const uint32_t seed = ++s_shots * 2654435761u + uint32_t(i);
        const Vector3 out = Outward(live, live.geo.cells[i].centre);
        Release(live, int(i), out * (0.3f + 0.6f * Fracture::Hash(seed, 1)),
                Vector3(Fracture::Hash(seed, 2) - 0.5f, Fracture::Hash(seed, 3) - 0.5f, Fracture::Hash(seed, 4) - 0.5f) * 2.0f);
    }
    Reshow(live);
}

/// P6: the speed a piece of `volume` m3 takes along from the round that knocked it loose: a share
/// (POSEIDON_PILLAR_HIT_IMPULSE, 0.5) of the round's impulse -- the push Graze gives a loose piece,
/// 0.5 hit^1.7 N s -- at most 9 m/s.
///
/// THE MIRRORING IS ABOUT WHICH WAY THE LOOSENED PIECE FLIES, nothing else (FRACTURE-CALIBER, owner
/// 2026-11-25: documented, deliberately unchanged). The impulse starts out along the round's flight `fly`.
/// If that points INTO the pillar -- a face struck from in front, `fly . out < 0`, `out` the normal of the
/// outer face the piece sits under (Outward) -- its component along that normal is reflected at the struck
/// outer face (`fly - 2 (fly . out) out`), so the piece flies OUT of the pillar, away from the face, as
/// spall comes back out of a real hit; the part along the face is kept. A round that grazes the face or
/// leaves through it (`fly . out >= 0`) is not mirrored. Without this the piece would be driven into the
/// blocks behind it and stop dead against their static bodies. The round's own path, its damage and the
/// size of what breaks out are not touched here.
Vector3 HitImpulse(const Live& live, P3 centre, Vector3Par fly, float hit, float volume)
{
    static const float share = EnvFloat("POSEIDON_PILLAR_HIT_IMPULSE", 0.5f, 0.0f, 2.0f);
    if (share <= 0.0f || !std::isfinite(hit) || hit <= 0.0f) return VZero;
    const float mass = std::max(Density * volume, 0.3f);
    const float speed = std::min(share * 0.5f * std::pow(hit, 1.7f) / mass, 9.0f);
    const Vector3 out = Outward(live, centre);
    Vector3 dir = fly;
    const float into = dir.DotProduct(out);
    // into the pillar: mirror at the struck outer face, so the piece flies outward
    if (into < 0.0f) dir = dir - out * (2.0f * into);
    return dir * speed;
}

void Knock(Live& live, int i, Vector3Par fly, float force, uint32_t seed, float hit = 0.0f)
{
    const Fracture::Cell& cell = live.geo.cells[size_t(i)];
    const Vector3 out = Outward(live, cell.centre);
    // it tips out of the pillar and drops; the round's push goes mostly into breaking it loose
    Vector3 v = out * ((0.9f + 1.6f * Fracture::Hash(seed, 11)) * force) - fly * (0.5f * force) +
                Vector3(0, 0.4f + 1.1f * Fracture::Hash(seed, 12), 0) +
                Vector3(Fracture::Hash(seed, 13) - 0.5f, 0, Fracture::Hash(seed, 14) - 0.5f) * 0.8f +
                HitImpulse(live, cell.centre, fly, hit, cell.volume);
    const Vector3 spin = Vector3(Fracture::Hash(seed, 15) - 0.5f, Fracture::Hash(seed, 16) - 0.5f, Fracture::Hash(seed, 17) - 0.5f) *
                         (5.0f * force);
    Release(live, i, v, spin);
}

/// One fragment of a split block comes away.
void KnockFragment(Live& live, int i, int k, Vector3Par fly, float force, uint32_t seed, float hit = 0.0f)
{
    Split& part = *live.split[size_t(i)];
    if (!part.held[size_t(k)]) return;
    part.held[size_t(k)] = 0;
    --part.left;
    part.volumeLeft -= part.cells[size_t(k)].volume;
    part.dirty = true;
    part.solidDirty = true;
    const Vector3 out = Outward(live, part.cells[size_t(k)].centre);
    const Vector3 v = out * ((0.8f + 1.8f * Fracture::Hash(seed, 11)) * force) - fly * (0.7f * force) +
                      Vector3(0, 0.3f + 1.2f * Fracture::Hash(seed, 12), 0) + Jitter(seed, 1.0f) +
                      HitImpulse(live, part.cells[size_t(k)].centre, fly, hit, part.cells[size_t(k)].volume);
    Spawn(live, part.cells[size_t(k)], FragmentMesh(live, i, k), v, Jitter(seed ^ 0x77u, 14.0f * force));
}

/// What a ray meets first: a whole block, or a fragment of a split one.
struct Struck
{
    int block = -1, fragment = -1;
    float t = 0;
    P3 normal;
};
bool RayPillar(const Live& live, P3 origin, P3 dir, float maxT, Struck& out)
{
    float best = maxT;
    out.block = -1;
    for (size_t i = 0; i < live.geo.cells.size(); ++i)
    {
        if (!live.held[i]) continue;
        float t = 0.0f;
        P3 n;
        if (!Fracture::RayConvex(live.geo.cells[i], origin, dir, best, t, n)) continue;
        const Split* part = live.split[i];
        if (!part)
        {
            best = t;
            out = {int(i), -1, t, n};
            continue;
        }
        for (size_t k = 0; k < part->cells.size(); ++k)
        {
            if (!part->held[k]) continue;
            if (!Fracture::RayConvex(part->cells[k], origin, dir, best, t, n)) continue;
            best = t;
            out = {int(i), int(k), t, n};
        }
    }
    return out.block >= 0;
}

/// The dust and chips of concrete breaking at `at` (the GPU debris, when a renderer draws it).
void Dust(Vector3Par at, Vector3Par away, float hit)
{
    if (!ImpactDebris::Consumed() || !GScene || !GScene->GetCamera()) return;
    const float distance = GScene->GetCamera()->Position().Distance(at);
    if (distance > 300.0f) return;
    ImpactDebris::Round round;
    round.hit = hit;
    const float srgb[3] = {0.60f, 0.60f, 0.59f};
    Vector3 n = away;
    if (n.SquareSize() < 1e-6f) n = Vector3(0, 1, 0);
    n.Normalize();
    ImpactDebris::Burst burst;
    if (!ImpactDebris::MakeBurst(round, ImpactDebris::Material::Concrete, at, n, -n, srgb, distance, burst)) return;
    ImpactDebris::Report(burst);
    ImpactDebris::Burst lumps;
    if (ImpactDebris::MakeLumps(round, ImpactDebris::Material::Concrete, distance, burst, lumps)) ImpactDebris::Report(lumps);
}

/// Everything within `reach` of `centre` (pillar space) is thrown out, away from it; the blocks at
/// the very middle break up into their fragments; the ones just beyond are cracked.
void Carve(Live& live, P3 centre, float reach, float speed, int shatter)
{
    const uint32_t seed = ++s_shots * 2654435761u;
    bool any = false;
    int dusted = 0;
    for (size_t i = 0; i < live.geo.cells.size(); ++i)
    {
        if (!live.held[i]) continue;
        const Fracture::Cell& cell = live.geo.cells[i];
        const P3 d = cell.centre - centre;
        const float distance = Fracture::Length(d);
        if (distance > reach * 1.6f) continue;
        if (distance > reach)
        {
            // beyond the hole: cracked
            live.damage[i] += 1.2f * (1.0f - (distance - reach) / (reach * 0.6f));
            if (live.damage[i] < Strength(cell)) continue;
        }
        const float close = 1.0f - std::min(distance / reach, 1.0f);
        const Vector3 away = live.DirToWorld(Fracture::Normalized(d));
        const Vector3 v = away * (speed * (0.35f + close)) + Outward(live, cell.centre) * 1.5f + Vector3(0, 1.0f + 2.0f * close, 0);
        // (owner, 2026-11-15: less smoke -- two puffs of a machine-gun round's size, not six of a heavy one's)
        if (dusted < 2)
        {
            ++dusted;
            Dust(live.ToWorld(cell.centre), away, 11.0f);
        }
        if (shatter > 0 && close > 0.45f)
        {
            --shatter;
            Shatter(live, int(i), v, 9.0f);
        }
        else
            Release(live, int(i), v, Jitter(seed + uint32_t(i), 12.0f));
        any = true;
    }
    if (any)
        LetFall(live);
    else
        Reshow(live);
}

Live* Create(float x, float z, float azimuthDegrees)
{
    if (!GLandscape || !GScene) return nullptr;
    Live* live = new Live;
    Fracture::Params params;
    params.seed = uint32_t(std::lround(x * 10.0f)) * 73856093u ^ uint32_t(std::lround(z * 10.0f)) * 19349663u ^ 0x9e3779b9u;
    live->geo = Fracture::Build(params);
    const size_t count = live->geo.cells.size();
    Matrix3 turn(MRotationY, azimuthDegrees * 0.0174532925f);
    live->ax = turn.DirectionAside();
    live->ay = turn.DirectionUp();
    live->az = turn.Direction();
    // the foot a hand's breadth in the ground, so that no light shows under it on a slope
    live->origin = Vector3(x, GLandscape->RoadSurfaceY(x, z) - 0.05f, z);
    live->cellMesh.resize(count);
    live->cage = CageMesh(live->geo);
    MakeWhole(*live);
    // and the object the world collides with
    // POSEIDON_PILLAR_NOBOX=1: no object in the world (nothing collides with the pillar, no round strikes it)
    Ref<LODShapeWithShadow> box = Switch("POSEIDON_PILLAR_NOBOX") ? nullptr : BoxModel(params);
    if (box.GetRef())
    {
        // r23: whatever lies inside the box -- the craters small arms leave, the breaks of the blocks
        // behind -- stood in shadow, with or without the pieces casting any (NOCAST): the box itself
        // is taken for a caster. It is there to be collided with; the pieces cast the pillar's shadow.
        // POSEIDON_PILLAR_BOXSHADOW=1 lets it cast again.
        if (!Switch("POSEIDON_PILLAR_BOXSHADOW"))
        {
            box->OrSpecial(NoShadow);
            for (int level = 0; level < box->NLevels(); ++level)
                if (box->Level(level)) box->Level(level)->OrSpecial(NoShadow);
        }
        Matrix4 transform(MIdentity);
        transform.SetOrientation(turn);
        transform.SetPosition(live->origin);
        Object* object = NewObject(box, GLandscape->NewObjectID());
        if (object)
        {
            object->SetType(Primary);
            object->SetTransform(transform);
            GLandscape->AddObject(object);
            live->object = object;
        }
    }
    LOG_INFO(World, "BreakablePillar: a pillar of {} blocks at [{:.1f},{:.1f},{:.1f}], {} bars{}", count, live->origin.X(),
             live->origin.Y(), live->origin.Z(), live->geo.bars.size(), live->object.GetRef() ? "" : " (no collision object)");
    return live;
}

/// The object that draws `mesh` this frame. (MrDudeX, 2026-11-18, r39: one patch of a split block
/// still drew in a flat sky-blue grey -- the face lit as if untextured -- while another, drawn the same
/// way, came right after 97ff081 changed which models are drawn. What every bad case shared: a pooled
/// object that had drawn one model was handed another (the pool goes by draw order, and splitting a
/// block shifts the order); whole blocks drawn whole keep their slot and drew right, and so did the
/// loose pieces, which have objects of their own. The renderer keeps things per object, so each model
/// now keeps one object for good. POSEIDON_PILLAR_POOL=1: the old pool by draw order.)
struct Own
{
    Ref<LODShapeWithShadow> shape; // held, so that its address never comes back as another model's
    Ref<ObjectColored> object;
    uint32_t frame = 0;
};
std::unordered_map<const LODShapeWithShadow*, Own>& s_own = *new std::unordered_map<const LODShapeWithShadow*, Own>;

/// A model that will not be drawn again gives its object back (FRACTURE-LOD-002 rebuilds a pillar's
/// merged model whenever a block leaves it).
void Forget(const Mesh& mesh)
{
    for (const Ref<LODShapeWithShadow>& model : mesh.parts) s_own.erase(model.GetRef());
}

ObjectColored* Drawn(int i, LODShapeWithShadow* mesh)
{
    static const bool pool = Switch("POSEIDON_PILLAR_POOL");
    static uint32_t frame = 0;
    if (i == 0) ++frame;
    auto& own = s_own;
    if (!pool && mesh)
    {
        auto found = own.find(mesh);
        if (found != own.end())
        {
            // the same model twice in one frame (should not happen): the second from the pool
            if (found->second.frame != frame)
            {
                found->second.frame = frame;
                return found->second.object;
            }
        }
        else if (own.size() < 40000)
        {
            Own& slot = own[mesh];
            slot.shape = mesh;
            slot.object = new ObjectColored(mesh, -1);
            slot.frame = frame;
            return slot.object;
        }
    }
    while (int(s_drawn.size()) <= i) s_drawn.push_back(new ObjectColored(mesh, -1));
    ObjectColored* object = s_drawn[size_t(i)];
    object->SetShape(mesh);
    return object;
}

/// FRACTURE-CALIBER: the held fragment of a cut block nearest `where`, or -1.
int NearestFragment(const Split& part, P3 where)
{
    int best = -1;
    float nearest = 1e9f;
    for (size_t c = 0; c < part.cells.size(); ++c)
    {
        if (!part.held[c]) continue;
        const float d = Fracture::Length(part.cells[c].centre - where);
        if (d < nearest)
        {
            nearest = d;
            best = int(c);
        }
    }
    return best;
}

/// What is left of a cut block that has lost two thirds of itself crumbles. True if it did.
bool CrumbleIfSpent(Live& live, int i)
{
    const Split* part = live.split[size_t(i)];
    if (!part || !live.held[size_t(i)]) return false;
    if (part->left > 0 && part->volumeLeft >= 0.33f * live.geo.cells[size_t(i)].volume) return false;
    Release(live, i, Outward(live, live.geo.cells[size_t(i)].centre) * 0.6f, Vector3(1.0f, 0.5f, -1.0f));
    return true;
}

/// FRACTURE-CALIBER (owner, 2026-11-25: a larger calibre takes small AND larger pieces, from a certain
/// calibre several small ones a round): what one round of its class (Fracture::Yield) breaks out of the
/// block `i` it struck at `where` (pillar space; `from`/`dir` its ray, `fragment` the fragment the ray met,
/// -1 if the block was whole). Nothing is cut finer than SplitBlock already cuts: the small pieces are the
/// block's fragments of 8 - 14 cm, the large ones whole blocks of 20 - 50 cm.
bool ByCalibre(Live& live, const Fracture::Yield& y, int i, int fragment, P3 from, P3 dir, P3 where, Vector3Par fly,
               float hit, uint32_t seed)
{
    const Fracture::Cell& cell = live.geo.cells[size_t(i)];
    // >= 40 mm solid shot: everything within 35 to 90 cm of the strike (explosive rounds act through Blast)
    if (y.carve)
    {
        Carve(live, where + dir * 0.2f, std::clamp(0.3f + hit / 500.0f, 0.35f, 0.9f), 5.0f, 2);
        return true;
    }
    // the blocks round the one struck, nearest the strike first
    auto around = [&](bool wholeOutsideOnly) {
        std::vector<int> out;
        for (const Fracture::Face& f : cell.faces)
        {
            if (f.neighbour < 0 || !live.held[size_t(f.neighbour)]) continue;
            const Fracture::Cell& n = live.geo.cells[size_t(f.neighbour)];
            if (wholeOutsideOnly)
            {
                if (live.split[size_t(f.neighbour)]) continue;
                bool outside = false;
                for (const Fracture::Face& g : n.faces) outside = outside || g.neighbour < 0;
                if (!outside) continue;
            }
            out.push_back(f.neighbour);
        }
        std::sort(out.begin(), out.end(), [&](int a, int b) {
            return Fracture::Length(live.geo.cells[size_t(a)].centre - where) <
                   Fracture::Length(live.geo.cells[size_t(b)].centre - where);
        });
        return out;
    };
    // 20 - 30 mm: the whole block, and a splinter off each of the nearest blocks round it
    if (y.wholeBlock)
    {
        const std::vector<int> next = around(false);
        Knock(live, i, fly, 1.7f, seed, hit);
        int splinters = 0;
        for (int j : next)
        {
            if (splinters >= y.neighbourSplinters) break;
            if (!live.held[size_t(j)]) continue;
            Split& part = SplitBlock(live, j);
            const int k = NearestFragment(part, where);
            if (k < 0) continue;
            KnockFragment(live, j, k, fly, 0.9f, seed ^ uint32_t(j * 977u), hit);
            part.dirty = true;
            CrumbleIfSpent(live, j);
            ++splinters;
        }
        LetFall(live);
        return true;
    }
    // small pieces: the fragment struck, then the ones nearest it
    Split& part = SplitBlock(live, i);
    part.dirty = true;
    int k = fragment;
    if (k < 0)
    {
        // the block was whole when the ray met it: the fragment that lies where it struck
        float nearest = 1e9f;
        for (size_t c = 0; c < part.cells.size(); ++c)
        {
            if (!part.held[c]) continue;
            float t = 0.0f;
            P3 n;
            if (Fracture::RayConvex(part.cells[c], from, dir, 4.0f, t, n) && t < nearest)
            {
                nearest = t;
                k = int(c);
            }
        }
        if (k < 0) k = NearestFragment(part, where);
    }
    const int count = Fracture::SmallCount(y, [&](int n) { return Fracture::Hash(seed, 40u + uint32_t(n)); });
    int taken = 0;
    if (k >= 0 && count > 0)
    {
        KnockFragment(live, i, k, fly, y.push, seed, hit);
        ++taken;
    }
    while (taken < count)
    {
        const int c = NearestFragment(part, where);
        if (c < 0) break;
        KnockFragment(live, i, c, fly, y.push * 0.85f, seed ^ uint32_t(taken * 7919u), hit);
        ++taken;
    }
    // 12.7 / 14.5 mm, now and then: a whole block beside it with a face outside -- the large piece
    bool large = false;
    if (y.largeChance > 0.0f && Fracture::Hash(seed, 60) < y.largeChance)
    {
        const std::vector<int> next = around(true);
        if (!next.empty())
        {
            Knock(live, next.front(), fly, 1.4f, seed ^ 0x5bd1e995u, hit);
            large = true;
        }
    }
    if (CrumbleIfSpent(live, i) || large)
        LetFall(live);
    else
        Reshow(live);
    return true;
}
} // namespace

bool Spawn(float x, float z, float azimuthDegrees)
{
    if (!std::isfinite(x) || !std::isfinite(z) || !std::isfinite(azimuthDegrees) || !GLandscape || !GScene) return false;
    for (Live* live : s_pillars)
    {
        const float dx = live->origin.X() - x, dz = live->origin.Z() - z;
        if (dx * dx + dz * dz < 1.0f)
        {
            MakeWhole(*live);
            return true;
        }
    }
    // (POSEIDON_PILLAR_MAX=n, 16 by default: the stress test stands 10, 20 and 50 -- FRACTURE-STRESS)
    static const int most = [] {
        const char* v = std::getenv("POSEIDON_PILLAR_MAX");
        return v ? std::clamp(std::atoi(v), 1, 256) : 16;
    }();
    if (int(s_pillars.size()) >= most) return false;
    Live* live = Create(x, z, azimuthDegrees);
    if (!live) return false;
    s_pillars.push_back(live);
    g_pillars = int(s_pillars.size());
    return true;
}

bool IsPillar(const Object* object) { return g_pillars > 0 && object && Find(object) != nullptr; }

bool PassesThrough(const Object* object, Vector3Par bModel, Vector3Par eModel)
{
    if (g_pillars == 0) return false;
    Live* live = Find(object);
    if (!live) return false;
    const P3 b = live->ToLocal(object->PositionModelToWorld(bModel)), e = live->ToLocal(object->PositionModelToWorld(eModel));
    const P3 d = e - b;
    const float length = Fracture::Length(d);
    if (length < 1e-5f) return live->inPlace == 0;
    // a little before the box and beyond it: the ends lie on its faces
    const P3 dir = d * (1.0f / length);
    Struck struck;
    return !RayPillar(*live, b - dir * 0.02f, dir, length + 0.04f, struck);
}

bool Bullet(Object* object, Vector3Par worldPos, Vector3Par fly, int tier, float hit, const char* ammo, Vector3& at,
            Vector3& normal)
{
    Live* live = Find(object);
    if (!live) return false;
    // POSEIDON_PILLAR_REBUILD=1 (diagnosis, r35: a split block's outside draws sky-blue grey without its
    // texture's colour in the shade): every whole block's model is made anew at the first round. If
    // the whole pillar then turns blue-grey, it is the models made late, not the split ones.
    static const bool rebuild = Switch("POSEIDON_PILLAR_REBUILD");
    static bool rebuilt = false;
    if (rebuild && !rebuilt)
    {
        rebuilt = true;
        for (Mesh& m : live->cellMesh) m = Mesh{};
    }
    const P3 dir = Fracture::Normalized(live->DirToLocal(fly));
    const P3 from = live->ToLocal(worldPos) - dir * 0.4f;
    Struck struck;
    if (!RayPillar(*live, from, dir, 4.0f, struck)) return false;
    const P3 where = from + dir * struck.t;
    at = live->ToWorld(where);
    normal = live->DirToWorld(struck.normal);
    const uint32_t seed = ++s_shots * 2654435761u;
    const int i = struck.block;
    const Fracture::Cell& cell = live->geo.cells[size_t(i)];
    // The class went by the round's `hit` alone until FRACTURE-CALIBER. (r24: with the speed in it, as the
    // tiers of the dust have it, an M16's 9 came out as a machine gun and the 12.7's 13 never as heavy. In
    // this game's config: pistols under 7, BulletSingle 9, Bullet7_6 8, Bullet12_7 13.)
    // FRACTURE-CALIBER (owner, 2026-11-25): by the real calibre in mm of the ammo class instead
    // (Fracture::CalibreOf; by `hit` only for a name it cannot read). POSEIDON_PILLAR_CALIBER_MM=0: the
    // old rule and the old way of breaking pieces out, for every round.
    (void)tier;
    static const bool byCalibre = EnvOn("POSEIDON_PILLAR_CALIBER_MM");
    const Fracture::Calibre calibre =
        byCalibre ? Fracture::CalibreOf(ammo, hit) : Fracture::Calibre{0.0f, Fracture::WeaponByHit(hit), Fracture::Calibre::From::Hit};
    const int kind = byCalibre ? int(calibre.weapon) : hit < 7.0f ? 0 : hit < 9.5f ? 1 : hit < 12.0f ? 2 : 3;
    // P6: what small arms knock out lands without dust (LandingDust); from 12.7 mm up it raises a puff
    struct SmallArms
    {
        explicit SmallArms(bool on) { s_smallArms = on; }
        ~SmallArms() { s_smallArms = false; }
    } smallArms(byCalibre ? !Fracture::YieldOf(calibre.weapon).landingDust : kind <= 2);
    {
        // which class each kind of round came out as (r23: did the 12.7 count as heavy?)
        static std::vector<std::string> seen;
        std::string key = std::string(ammo ? ammo : "?") + "/" + std::to_string(hit);
        if (seen.size() < 24 && std::find(seen.begin(), seen.end(), key) == seen.end())
        {
            seen.push_back(std::move(key));
            if (byCalibre)
                LOG_INFO(World,
                         "BreakablePillar: a round of {} (hit {:.1f}, {:.2f} mm by {}) counts as class {} {} (0 pistol, 1 rifle, "
                         "2 machine gun, 3 heavy MG, 4 cannon, 5 shell)",
                         ammo ? ammo : "?", hit, calibre.mm, Fracture::CalibreSource(calibre.from), kind,
                         Fracture::WeaponName(calibre.weapon));
            else
                LOG_INFO(World,
                         "BreakablePillar: a round of {} (hit {:.1f}, mm not used: POSEIDON_PILLAR_CALIBER_MM=0) counts as class {} "
                         "(0 pistol, 1 rifle, 2 machine gun, 3 heavy)",
                         ammo ? ammo : "?", hit, kind);
        }
    }
    if (byCalibre) return ByCalibre(*live, Fracture::YieldOf(calibre.weapon), i, struck.fragment, from, dir, where, fly, hit, seed);
    // FRACTURE-003 (owner, 2026-11-14: "ein M16 oder normale Geschosse" must not take pieces as large as
    // a .50 does). What a round takes out of concrete goes by its calibre:
    //   pistol, rifle, 7.62 machine gun -- a fragment of 8 to 14 cm of the block it strikes (the block
    //     is cut into its fragments at the first such hit); a pistol needs a few rounds for one, a
    //     rifle one or two, the machine gun takes one a round and loosens the ones beside it;
    //   12.7 / 14.5 mm -- the whole block of 20 to 50 cm, and it cracks the blocks round it;
    //   cannon rounds and solid shot (hit 60 and more) -- everything within 35 to 90 cm of the strike.
    if (kind == 3 && hit >= 60.0f)
    {
        Carve(*live, where + dir * 0.2f, std::clamp(0.3f + hit / 500.0f, 0.35f, 0.9f), 5.0f, 2);
        return true;
    }
    if (kind == 3)
    {
        live->damage[size_t(i)] += 2.4f * (0.8f + 0.4f * Fracture::Hash(seed, 1));
        if (live->damage[size_t(i)] < Strength(cell)) return true;
        Knock(*live, i, fly, 1.7f, seed, hit);
        for (const Fracture::Face& f : cell.faces)
        {
            if (f.neighbour < 0 || !live->held[size_t(f.neighbour)]) continue;
            const size_t j = size_t(f.neighbour);
            live->damage[j] += 0.75f * (0.5f + Fracture::Hash(seed, 30 + uint32_t(j)));
            if (live->damage[j] >= Strength(live->geo.cells[j])) Knock(*live, int(j), fly, 1.0f, seed ^ uint32_t(j * 977u));
        }
        LetFall(*live);
        return true;
    }
    // small arms: a fragment
    Split& part = SplitBlock(*live, i);
    int k = struck.fragment;
    if (k < 0)
    {
        // the block was whole when the ray met it: the fragment that lies where it struck
        float nearest = 1e9f;
        for (size_t c = 0; c < part.cells.size(); ++c)
        {
            if (!part.held[c]) continue;
            float t = 0.0f;
            P3 n;
            if (Fracture::RayConvex(part.cells[c], from, dir, 4.0f, t, n) && t < nearest)
            {
                nearest = t;
                k = int(c);
            }
        }
        part.dirty = true;
        if (k < 0) return true;
    }
    static constexpr float blow[3] = {0.45f, 1.0f, 1.7f};
    static constexpr float push[3] = {0.6f, 0.9f, 1.2f};
    part.damage[size_t(k)] += blow[kind] * (0.8f + 0.4f * Fracture::Hash(seed, 1));
    if (part.damage[size_t(k)] >= FragmentStrength(part.cells[size_t(k)]))
    {
        const std::vector<Fracture::Face> faces = part.cells[size_t(k)].faces;
        KnockFragment(*live, i, k, fly, push[kind], seed, hit);
        if (kind == 2)
            for (const Fracture::Face& f : faces)
            {
                if (f.neighbour < 0 || !part.held[size_t(f.neighbour)]) continue;
                const size_t j = size_t(f.neighbour);
                part.damage[j] += 0.7f * Fracture::Hash(seed, 30 + uint32_t(j));
                if (part.damage[j] >= FragmentStrength(part.cells[j])) KnockFragment(*live, i, int(j), fly, 0.8f, seed ^ uint32_t(j * 977u));
            }
        // what is left of a block that has lost two thirds of itself crumbles
        if (part.left == 0 || part.volumeLeft < 0.33f * cell.volume)
        {
            Release(*live, i, Outward(*live, cell.centre) * 0.6f, Vector3(1.0f, 0.5f, -1.0f));
            LetFall(*live);
        }
    }
    Reshow(*live);
    return true;
}

void Strike(const Object* object, Vector3Par worldPos, Vector3Par dir)
{
    if (g_pillars == 0 || !Find(object)) return;
    s_struck = object;
    s_struckAt = worldPos;
    s_struckDir = dir;
    s_struckTime = Glob.time.toFloat();
}

/// FRACTURE-004 (MrDudeX, 2026-11-15: "dass man die auch wegschiessen oder stossen koennte"): a round
/// on its way from `from` to `to` that meets a piece lying loose knocks it on. The piece is a Box3D
/// body: it takes the push where it was struck, so it slides, tumbles or jumps by its own weight.
bool Graze(Vector3Par from, Vector3Par to, float hit, Vector3* stoppedAt)
{
    if (s_loose.empty() || !std::isfinite(hit) || hit <= 0.0f) return false;
    auto* world = Physics::GetPhysicsWorld();
    if (!world || !world->IsCreated()) return false;
    Vector3 at;
    const Physics::BodyId body = world->CastRay(from, to, at);
    if (!body.IsValid()) return false;
    for (Loose& l : s_loose)
    {
        if (l.body != body) continue;
        Vector3 dir = to - from;
        if (dir.SquareSize() < 1e-8f) return false;
        dir.Normalize();
        // a rifle round carries ~4 N s, a 12.7 ~40; the game's `hit` runs 5..13 for them. Several times
        // a real round's push, or a fist of concrete would not stir -- but never more than 9 m/s of it.
        const float push = std::min(0.5f * std::pow(hit, 1.7f), l.mass * 9.0f);
        world->ApplyImpulse(body, at, dir * push + Vector3(0, 0.25f * push, 0));
        l.lastAt = -1.0f; // (P6: a push, not a landing)
        // FRACTURE-006 (MrDudeX, 2026-11-19): a round stays in what it hits, unless that is too small to
        // hold it. A pistol or rifle round in any chunk the size of an egg, a machine gun's in a fist,
        // 12.7 and heavier only in a block of a few kilos -- they went on through before, as if the
        // rubble were air. POSEIDON_PILLAR_SHOOT_THROUGH=1: the old way.
        static const bool through = Switch("POSEIDON_PILLAR_SHOOT_THROUGH");
        const float holds = hit < 9.5f ? 0.15f : hit < 12.0f ? 0.6f : 5.0f;
        if (through || l.mass < holds) return false;
        Dust(at, -dir, hit);
        static int stops = 0;
        if (++stops % 10 == 1)
            LOG_INFO(World, "BreakablePillar: {} round(s) stopped in loose pieces (last {:.2f} kg, hit {:.0f})", stops,
                     l.mass, hit);
        if (stoppedAt) *stoppedAt = at;
        return true;
    }
    return false;
}

/// An explosion throws what lies loose within its reach away from it, lighter for the distance.
void BlastLoose(Vector3Par worldPos, float indirectHit, float indirectHitRange)
{
    if (s_loose.empty()) return;
    auto* world = Physics::GetPhysicsWorld();
    if (!world || !world->IsCreated()) return;
    const float range = std::clamp(indirectHitRange * 1.2f, 2.0f, 10.0f);
    const float speed = std::clamp(12.0f * std::cbrt(indirectHit / 150.0f), 4.0f, 20.0f);
    for (Loose& l : s_loose)
    {
        Physics::BodyMotion m;
        if (!world->GetBodyMotion(l.body, m)) continue;
        Vector3 d = m.position - worldPos;
        const float distance = d.Size();
        if (distance >= range) continue;
        if (distance > 1e-3f) d = d * (1.0f / distance);
        else d = Vector3(0, 1, 0);
        const float share = (1.0f - distance / range) * (1.0f - distance / range);
        // (a little under the middle: the piece goes off turning)
        world->ApplyImpulse(l.body, m.position - Vector3(0, 0.04f, 0), (d + Vector3(0, 0.35f, 0)) * (l.mass * speed * share));
        l.lastAt = -1.0f; // (P6: a push, not a landing)
    }
}

void Blast(Vector3Par worldPos, float indirectHit, float indirectHitRange, const Object* directHit)
{
    if (!std::isfinite(indirectHit) || indirectHit <= 0.0f) return;
    // (first what already lay there; what this explosion breaks out gets its speed from Carve)
    BlastLoose(worldPos, indirectHit, indirectHitRange);
    if (g_pillars == 0) return;
    // what an explosion on the pillar opens: a 23 mm shell 40 cm, a hand grenade half a metre, a LAW a metre
    const float reach = std::clamp(1.0f * std::cbrt(indirectHit / 150.0f), 0.4f, 2.6f);
    for (Live* live : s_pillars)
    {
        const Fracture::Params& p = live->geo.params;
        P3 centre = live->ToLocal(worldPos);
        // A rocket: the explosion is reported two "sizes" back along its flight and lifted off the
        // ground, so the nearest point of the pillar lay well above the strike (owner, 2026-11-15:
        // a LAW into the foot or the middle broke the top). The strike itself was noted a moment ago:
        // from there along the flight to the first block still in place -- or, where the blocks have
        // gone, into the cage as far as the rocket's nose would have come.
        const bool struck = directHit && directHit == s_struck && live->object.GetRef() == directHit &&
                            std::fabs(Glob.time.toFloat() - s_struckTime) < 1.0f;
        if (struck)
        {
            Vector3 fly = s_struckDir;
            if (fly.SquareSize() > 1e-8f) fly.Normalize();
            const P3 dir = live->DirToLocal(fly), from = live->ToLocal(s_struckAt) - dir * 0.3f;
            Struck first;
            centre = RayPillar(*live, from, dir, 2.5f, first) ? from + dir * first.t : from + dir * 0.6f;
            s_struck = nullptr;
        }
        // the point of the pillar nearest the explosion. The engine reports a rocket's or a shell's
        // explosion a metre or two back along its flight and lifted off the ground (r22, owner: "mit
        // dem LAW passiert nichts am Block"), so for the pillar that was struck that point is the strike.
        const P3 nearest{std::clamp(centre.x, -p.halfX, p.halfX), std::clamp(centre.y, 0.0f, p.height),
                         std::clamp(centre.z, -p.halfZ, p.halfZ)};
        const float gap = Fracture::Length(centre - nearest);
        float strength = 1.0f;
        if (live->object.GetRef() != directHit || !directHit)
        {
            // beside the pillar: weaker with the distance, nothing beyond 60 % of the round's own
            // radius of effect (a hand grenade's is 7 m or so: it still knocks pieces off at 3 m)
            const float range = std::clamp(indirectHitRange * 0.6f, std::max(reach * 2.5f, 1.6f), 6.0f);
            if (gap > range)
            {
                static int tooFar = 0;
                if (tooFar++ < 10)
                    LOG_INFO(World, "BreakablePillar: blast indirectHit {:.0f} at {:.2f} m: out of reach ({:.2f} m)", indirectHit, gap, range);
                continue;
            }
            strength = 1.0f - gap / range;
        }
        const float radius = std::max(reach * strength, 0.3f);
        // the hole's middle lies in the pillar, a third of its radius under the surface
        P3 inward = nearest - centre;
        const float length = Fracture::Length(inward);
        inward = length > 1e-4f ? inward * (1.0f / length) : P3{0, -1, 0};
        if (struck)
        {
            // along the rocket's flight
            Vector3 fly = s_struckDir;
            if (fly.SquareSize() > 1e-8f) fly.Normalize();
            inward = live->DirToLocal(fly);
        }
        static int logged = 0;
        if (logged < 20)
        {
            ++logged;
            LOG_INFO(World, "BreakablePillar: blast indirectHit {:.0f}, {:.2f} m off, opens {:.2f} m{}", indirectHit, gap, radius,
                     live->object.GetRef() == directHit ? " (direct hit)" : "");
        }
        Carve(*live, nearest + inward * (radius * 0.33f), radius, 3.0f + 7.0f * strength, radius > 0.7f ? 5 : 2);
    }
}

/// FRACTURE-LOD-002 (MrDudeX, 2026-11-20): the whole, unhit blocks of a pillar as one model -- only the
/// faces that show: the pillar's outside, and a break face where its neighbour is gone or drawn on its
/// own. r53: with every block its own model (420 a pillar), 10 / 20 / 50 standing pillars cost 11.5 /
/// 14.4 / 24.4 ms a frame against 9 with none -- a street of them would be unplayable. A block that is
/// hit, split or gone leaves the merged model and is drawn as before; the model is rebuilt when its set
/// changes, at most four times a second a pillar (until then the blocks that left it are drawn on their
/// own as well, and a block that has gone still shows in it for up to a quarter of a second).
/// POSEIDON_PILLAR_NOMERGE=1: block by block, as before.
bool Mergeable(const Live& live, size_t i)
{
    return live.shown[i] && live.split[i] == nullptr && live.damage[i] <= 0.0f;
}

const std::vector<Live::Band>& Merged(Live& live, float now)
{
    const size_t n = live.geo.cells.size();
    bool same = live.mergedBuilt && live.inMerged.size() == n;
    for (size_t i = 0; same && i < n; ++i) same = (live.inMerged[i] != 0) == Mergeable(live, i);
    if (same || (live.mergedBuilt && now - live.mergedAt < 0.25f && now >= live.mergedAt)) return live.merged;
    live.inMerged.assign(n, 0);
    for (size_t i = 0; i < n; ++i) live.inMerged[i] = Mergeable(live, i) ? 1 : 0;
    ++live.mergeBuilds;
    // MERGE-BAND (r59, 2026-11-20): one model of the whole pillar drew a dark grey wherever GTAO was on
    // (r58b: WGR_GTAO=0 gave it back the concrete's tone, 154 against 94), and the GTAO debug views
    // passed it by entirely -- the renderer took the pillar-sized model down another road than the
    // blocks. So the merged blocks go into bands of POSEIDON_PILLAR_MERGE_BAND metres (default 0.5;
    // 0 = the one model, as r57), each a model the size of a few blocks about its own middle.
    static const float band = []
    {
        const char* v = std::getenv("POSEIDON_PILLAR_MERGE_BAND");
        return v ? std::clamp(float(std::atof(v)), 0.0f, 10.0f) : 0.5f;
    }();
    // POSEIDON_PILLAR_MERGE_CELL=m (diagnosis r61): groups on a grid of m in all three axes instead
    // (a grid finer than a block = every block a model of its own, drawn through the merged path)
    static const float grid = []
    {
        const char* v = std::getenv("POSEIDON_PILLAR_MERGE_CELL");
        return v ? std::clamp(float(std::atof(v)), 0.0f, 10.0f) : 0.0f;
    }();
    std::map<std::array<int, 3>, std::vector<size_t>> groups;
    for (size_t i = 0; i < n; ++i)
    {
        if (!live.inMerged[i]) continue;
        const P3 c = live.geo.cells[i].centre;
        std::array<int, 3> key{0, band > 0.0f ? int(std::floor(c.y / band)) : 0, 0};
        if (grid > 0.0f) key = {int(std::floor(c.x / grid)), int(std::floor(c.y / grid)), int(std::floor(c.z / grid))};
        groups[key].push_back(i);
    }
    // MERGE-CACHE (r64, 2026-11-21): a band made anew drew dark grey (94) where the very same
    // triangles in the block's own cached model drew the concrete's tone (161; the triangles compared
    // equal to the last bit, POSEIDON_PILLAR_MERGE_REMAKE). A model the renderer meets for the first
    // time does not draw right at once, and a band thrown away and made again is always new. So a band's
    // model is made once and kept, by what it holds, and the bands drawn are taken from there; the
    // ones no longer drawn stay cached (and their objects alive) until the cache holds more than
    // POSEIDON_PILLAR_MERGE_CACHE (default 512) a pillar. POSEIDON_PILLAR_MERGE_CACHE=0: made anew each
    // time, as r57-r64.
    static const size_t cacheMost = []
    {
        const char* v = std::getenv("POSEIDON_PILLAR_MERGE_CACHE");
        return v ? size_t(std::clamp(std::atoi(v), 0, 100000)) : size_t(512);
    }();
    if (cacheMost == 0)
        for (Live::Band& old : live.merged) Forget(old.mesh);
    live.merged.clear();
    // (POSEIDON_PILLAR_MERGE_TRIS=n, diagnosis r55: the triangles a part)
    static const size_t most = []
    {
        const char* v = std::getenv("POSEIDON_PILLAR_MERGE_TRIS");
        return v ? size_t(std::clamp(std::atoi(v), 12, 300)) : size_t(300);
    }();
    static const bool allFaces = Switch("POSEIDON_PILLAR_MERGE_ALLFACES");
    size_t triangles = 0, parts = 0;
    for (const auto& [key, members] : groups)
    {
        Live::Band b;
        for (size_t i : members) b.about = b.about + live.geo.cells[i].centre;
        b.about = b.about * (1.0f / float(members.size()));
        std::vector<Triangle> tris;
        for (size_t i : members)
            for (const Fracture::Face& f : live.geo.cells[i].faces)
            {
                // a face against another merged block lies inside the pillar
                // (POSEIDON_PILLAR_MERGE_ALLFACES=1, diagnosis r55: every face, the inner ones too)
                if (!allFaces && f.neighbour >= 0 && size_t(f.neighbour) < n && live.inMerged[size_t(f.neighbour)]) continue;
                BlockFace(live.geo, int(i), f, b.about, tris);
            }
        triangles += tris.size();
        // POSEIDON_PILLAR_MERGE_CELLMESH=1 (diagnosis r62): a band of one block takes that block's
        // own model, the very shape the block-by-block road draws
        static const bool cellMesh = Switch("POSEIDON_PILLAR_MERGE_CELLMESH");
        // POSEIDON_PILLAR_MERGE_REMAKE=1 (diagnosis r63): a band of one block gets a NEW model made
        // the way CellMesh makes it (its triangles about the cell's centre, MakeMesh(tris)), and the
        // first bands log how their triangles compare with that
        static const bool remake = Switch("POSEIDON_PILLAR_MERGE_REMAKE");
        if (members.size() == 1 && (remake || cellMesh))
        {
            const int i = int(members[0]);
            std::vector<Triangle> own;
            for (const Fracture::Face& f : live.geo.cells[size_t(i)].faces) BlockFace(live.geo, i, f, live.geo.cells[size_t(i)].centre, own);
            static int compared = 0;
            if (compared < 6)
            {
                ++compared;
                float most2 = 0.0f;
                int textures = 0;
                const size_t common = std::min(own.size(), tris.size());
                for (size_t t = 0; t < common; ++t)
                {
                    for (int c = 0; c < 3; ++c)
                        most2 = std::max(most2, (own[t].p[c] - tris[t].p[c]).SquareSize());
                    textures += own[t].texture != tris[t].texture;
                }
                LOG_INFO(World, "BreakablePillar: band of block {}: {} triangles, own way {}, largest shift {} m, {} textures differ, about {} {} {} centre {} {} {}",
                         i, tris.size(), own.size(), std::sqrt(most2), textures, b.about.x, b.about.y, b.about.z,
                         live.geo.cells[size_t(i)].centre.x, live.geo.cells[size_t(i)].centre.y, live.geo.cells[size_t(i)].centre.z);
            }
            b.mesh = cellMesh ? CellMesh(live, i) : MakeMesh(own);
        }
        else if (cacheMost > 0)
        {
            uint64_t key = 1469598103934665603ull;
            const auto mix = [&key](uint64_t v)
            {
                key ^= v;
                key *= 1099511628211ull;
            };
            for (size_t i : members) mix(i);
            mix(tris.size());
            for (const Triangle& t : tris) // which faces it kept, and where it lies
                for (int c = 0; c < 3; ++c)
                {
                    uint32_t bits[3];
                    std::memcpy(bits, &t.p[c], sizeof(bits));
                    mix(bits[0]);
                    mix(bits[1]);
                    mix(bits[2]);
                }
            auto found = live.bandCache.find(key);
            if (found != live.bandCache.end())
            {
                ++live.mergeHits;
                b.mesh = found->second;
            }
            else
            {
                ++live.mergeMade;
                b.mesh = MakeMesh(tris, most);
                live.bandCache.emplace(key, b.mesh);
            }
        }
        else
            b.mesh = MakeMesh(tris, most);
        parts += b.mesh.parts.size();
        live.merged.push_back(std::move(b));
    }
    live.mergedBuilt = true;
    if (cacheMost > 0 && live.bandCache.size() > cacheMost)
    {
        // keep what is drawn now, let the rest go
        std::unordered_set<const LODShapeWithShadow*> drawn;
        for (const Live::Band& b : live.merged)
            for (const Ref<LODShapeWithShadow>& m : b.mesh.parts) drawn.insert(m.GetRef());
        for (auto it = live.bandCache.begin(); it != live.bandCache.end();)
        {
            const bool used = !it->second.parts.empty() && drawn.count(it->second.parts.front().GetRef());
            if (used)
                ++it;
            else
            {
                Forget(it->second);
                it = live.bandCache.erase(it);
            }
        }
    }
    if (now - live.mergeLogAt > 5.0f || now < live.mergeLogAt)
    {
        LOG_INFO(World, "BreakablePillar: merged models rebuilt {} times in {:.1f} s, bands {} made, {} from the cache ({} cached)",
                 live.mergeBuilds, now - live.mergeLogAt, live.mergeMade, live.mergeHits, live.bandCache.size());
        live.mergeLogAt = now;
        live.mergeBuilds = live.mergeHits = live.mergeMade = 0;
    }
    static bool told = false;
    if (!told)
    {
        told = true;
        LOG_INFO(World, "BreakablePillar: merged model {} triangles in {} bands, {} parts", triangles,
                 live.merged.size(), parts);
    }
    live.mergedAt = now;
    return live.merged;
}

/// FRACTURE-LOD-001 (MrDudeX, 2026-11-20): a pillar's parts are drawn at their one level whatever the
/// distance. Scene::LevelFromDistance2 drops a model smaller than an eighth of its detail unit (about
/// 20 m for a 20 cm block), so from 20 m on whole blocks vanished and only the bars stood (r52s10) --
/// the owner: "in gewissen Entfernungen zeigt der Betonblock keine oder teilweise fehlende Stücke";
/// the small ones went first. The engine's own sub-pixel cull still applies. POSEIDON_PILLAR_AUTOLOD=1:
/// the old way.
void Show(ObjectColored* object)
{
    static const bool autoLod = Switch("POSEIDON_PILLAR_AUTOLOD");
    if (autoLod) GScene->ObjectForDrawing(object);
    else GScene->ObjectForDrawing(object, 0, ClipAll);
}

// FRACTURE-005 (MrDudeX, 2026-11-18): soldiers and vehicles push what lies loose aside. The owner,
// 15.11.: "dass alle Stücke physikalisch zu Boden gehen und dass man die auch wegschiessen oder stoßen
// könnte" -- shooting and blasting them came with FRACTURE-004; this is the pushing. The 2001 movement
// owns where a soldier or vehicle goes and the pieces must not stop it, so nothing enters Box3D: a
// piece inside a mover's box (a hand's breadth out) is given the mover's speed away from its centre,
// and a little of its speed along, as a boot or a bumper would. POSEIDON_PILLAR_NOPUSH=1: off.
struct Pusher
{
    Matrix4 toModel;
    Vector3 lo, hi, position, speed;
};

const std::vector<Pusher>& Pushers(float now)
{
    static std::vector<Pusher>& out = *new std::vector<Pusher>;
    static float at = -1.0f;
    static const bool off = Switch("POSEIDON_PILLAR_NOPUSH");
    if (now == at) return out;
    at = now;
    out.clear();
    if (off || !GWorld || s_pillars.empty()) return out;
    for (int v = 0; v < GWorld->NVehicles(); ++v)
    {
        Vehicle* vehicle = GWorld->GetVehicle(v);
        if (!vehicle || !vehicle->GetShape()) continue;
        const Vector3 position = vehicle->Position();
        bool near = false;
        for (const Live* live : s_pillars)
            near = near || live->origin.Distance2(position) < Square(60.0f);
        if (!near) continue;
        const LODShape* shape = vehicle->GetShape();
        out.push_back({vehicle->WorldInvTransform(), shape->Min(), shape->Max(), position, vehicle->Speed()});
    }
    return out;
}

void PushAside(Loose& l, const Physics::BodyMotion& m, const std::vector<Pusher>& pushers,
               Physics::PhysicsWorld& world)
{
    constexpr float reach = 0.12f; // a piece's half size, about
    for (const Pusher& who : pushers)
    {
        const Vector3 q = who.toModel.FastTransform(m.position);
        if (q.X() < who.lo.X() - reach || q.X() > who.hi.X() + reach || q.Y() < who.lo.Y() - reach ||
            q.Y() > who.hi.Y() + reach || q.Z() < who.lo.Z() - reach || q.Z() > who.hi.Z() + reach)
            continue;
        Vector3 away(m.position.X() - who.position.X(), 0.0f, m.position.Z() - who.position.Z());
        if (away.SquareSize() < 1e-6f) away = Vector3(who.speed.X(), 0.0f, who.speed.Z());
        if (away.SquareSize() < 1e-6f) away = Vector3(1, 0, 0);
        away.Normalize();
        const Vector3 along(who.speed.X(), 0.0f, who.speed.Z());
        // out at the mover's own speed that way, and never slower than a shuffle
        const float want = std::max(along.DotProduct(away), 0.0f) + 0.6f;
        const float have = m.linearVelocity.DotProduct(away);
        Vector3 change = away * std::max(want - have, 0.0f);
        change = change + (along - Vector3(m.linearVelocity.X(), 0.0f, m.linearVelocity.Z())) * 0.25f;
        change = change + Vector3(0.0f, 0.15f * change.Size(), 0.0f);
        const float size = change.Size();
        if (size < 0.05f) continue;
        if (size > 9.0f) change = change * (9.0f / size);
        world.ApplyImpulse(l.body, m.position, change * l.mass);
        l.lastAt = -1.0f; // (P6: a push, not a landing)
        static int pushes = 0;
        if (++pushes % 50 == 1)
            LOG_INFO(World, "BreakablePillar: pushed aside {} times (last {:.1f} m/s, mover at {:.1f} m/s)", pushes,
                     size, along.Size());
        return;
    }
}

void Draw()
{
    if (!GScene) return;
    // POSEIDON_PILLAR_LIFT=1: everything drawn 4 m above where it stands (is it the place that is dark?)
    static const Vector3 lift = Switch("POSEIDON_PILLAR_LIFT") ? Vector3(0, 4.0f, 0) : Vector3(0, 0, 0);
    int used = 0;
    const Camera* camera = GScene->GetCamera();
    // FRACTURE-SOLID-STEP: 64 static bodies a frame, over all pillars, until each has its set
    static const bool solidOff = []
    {
        const char* v = std::getenv("POSEIDON_PILLAR_SOLID");
        return v && v[0] == '0';
    }();
    if (!solidOff && !s_pillars.empty())
    {
        auto& world = Physics::EnsurePhysicsWorld();
        if (world.Create())
        {
            int budget = 64;
            for (Live* live : s_pillars)
            {
                if (budget <= 0) break;
                SolidStep(*live, world, budget);
            }
        }
    }
    for (Live* live : s_pillars)
    {
        if (camera && camera->Position().Distance2(live->origin) > Square(900.0f)) continue;
        Matrix3 orientation;
        orientation.SetDirectionAside(live->ax);
        orientation.SetDirectionUp(live->ay);
        orientation.SetDirection(live->az);
        for (const Ref<LODShapeWithShadow>& model : live->cage.parts)
        {
            ObjectColored* object = Drawn(used++, model);
            object->SetOrientation(orientation);
            object->SetPosition(live->origin + lift);
            Show(object);
        }
        static const bool noMerge = Switch("POSEIDON_PILLAR_NOMERGE");
        // POSEIDON_PILLAR_MERGE_AFTER=1 (diagnosis r62): the merged models after the loose blocks
        static const bool mergeAfter = Switch("POSEIDON_PILLAR_MERGE_AFTER");
        const auto drawMerged = [&]
        {
            for (const Live::Band& b : Merged(*live, Glob.time.toFloat()))
            {
                const Vector3 about = live->ToWorld(b.about);
                for (const Ref<LODShapeWithShadow>& model : b.mesh.parts)
                {
                    ObjectColored* object = Drawn(used++, model);
                    object->SetOrientation(orientation);
                    object->SetPosition(about + lift);
                    Show(object);
                }
            }
        };
        if (!noMerge && !mergeAfter) drawMerged();
        // r21: block by block, each about its own middle (what the merged model does not hold).
        for (size_t i = 0; i < live->geo.cells.size(); ++i)
        {
            if (!live->shown[i]) continue;
            if (!noMerge && i < live->inMerged.size() && live->inMerged[i] && Mergeable(*live, i)) continue;
            const Fracture::Cell& cell = live->geo.cells[i];
            Vector3 at = live->ToWorld(cell.centre);
            const bool split = live->split[i] != nullptr;
            if (!split)
            {
                // a block that has been hit has started out of the pillar: the cracks round it open
                const float worn = std::min(live->damage[i] / Strength(cell), 1.0f);
                if (worn > 0.0f) at = at + Outward(*live, cell.centre) * (0.018f * worn) - live->ay * (0.006f * worn);
            }
            // POSEIDON_PILLAR_SPLIT_AS_WHOLE=1 (diagnosis): a split block drawn as the whole block it was
            static const bool asWhole = Switch("POSEIDON_PILLAR_SPLIT_AS_WHOLE");
            // A split block as its fragments, each a closed model of its own -- as a whole block is one,
            // and as a loose fragment is (r38: drawn as one open model of its fragments' surfaces, a split
            // block's outside came out in a flat sky-blue grey, its texture's tone gone; drawn whole, or
            // as the fragments lying loose, it is right). POSEIDON_PILLAR_SPLIT_JOINED=1: the one model.
            static const bool joined = Switch("POSEIDON_PILLAR_SPLIT_JOINED");
            if (split && !asWhole && !joined)
            {
                const Split& part = *live->split[i];
                for (size_t k = 0; k < part.cells.size(); ++k)
                {
                    if (!part.held[k]) continue;
                    const Vector3 there = live->ToWorld(part.cells[k].centre);
                    for (const Ref<LODShapeWithShadow>& model : FragmentMesh(*live, int(i), int(k)).parts)
                    {
                        ObjectColored* object = Drawn(used++, model);
                        object->SetOrientation(orientation);
                        object->SetPosition(there + lift);
                        Show(object);
                    }
                }
                continue;
            }
            const Mesh& mesh = split && !asWhole ? SplitMesh(*live, int(i)) : CellMesh(*live, int(i));
            for (const Ref<LODShapeWithShadow>& model : mesh.parts)
            {
                ObjectColored* object = Drawn(used++, model);
                object->SetOrientation(orientation);
                object->SetPosition(at + lift);
                Show(object);
            }
        }
        if (!noMerge && mergeAfter) drawMerged();
    }
    if (s_loose.empty()) return;
    auto* world = Physics::GetPhysicsWorld();
    if (!world || !world->IsCreated()) return;
    const float now = Glob.time.toFloat();
    const std::vector<Pusher>& pushers = Pushers(now);
    for (size_t i = 0; i < s_loose.size();)
    {
        Loose& l = s_loose[i];
        Physics::BodyMotion m;
        if (now - l.born > LooseLife || now < l.born - 1.0f || !world->GetBodyMotion(l.body, m))
        {
            world->Remove(l.body);
            s_loose.erase(s_loose.begin() + long(i));
            continue;
        }
        // P6: its first strike, found by its velocity changing more than gravity can change it
        static const bool landDust = EnvOn("POSEIDON_PILLAR_LAND_DUST");
        if (!l.landed)
        {
            if (l.lastAt < 0.0f || now < l.lastAt)
            {
                l.lastVelocity = m.linearVelocity;
                l.lastAt = now;
            }
            else if (now > l.lastAt)
            {
                const Vector3 expected = l.lastVelocity + Vector3(0.0f, -9.81f * (now - l.lastAt), 0.0f);
                const float before = l.lastVelocity.Size();
                if ((m.linearVelocity - expected).Size() > std::max(1.5f, 0.35f * before))
                {
                    l.landed = true;
                    if (landDust && !l.quiet && before > 2.0f) LandingDust(m.position);
                }
                else if (!m.awake)
                    l.landed = true;
                l.lastVelocity = m.linearVelocity;
                l.lastAt = now;
            }
        }
        if (!pushers.empty()) PushAside(l, m, pushers, *world);
        for (const Ref<LODShapeWithShadow>& model : l.mesh.parts)
        {
            ObjectColored* object = Drawn(used++, model);
            Matrix3 orientation;
            orientation.SetDirectionAside(m.axisX);
            orientation.SetDirectionUp(m.axisY);
            orientation.SetDirection(m.axisZ);
            object->SetOrientation(orientation);
            object->SetPosition(m.position);
            Show(object);
        }
        ++i;
    }
}

void Reset()
{
    if (auto* world = Physics::GetPhysicsWorld())
        for (const Loose& l : s_loose) world->Remove(l.body);
    s_loose.clear();
    s_groundOwner = nullptr;
    // A pillar whose object the world still holds stands whole again (a mission retry loads a save
    // and runs no init line); one whose world has gone (another island) goes with it.
    for (size_t i = 0; i < s_pillars.size();)
    {
        Live* live = s_pillars[i];
        if (live->object.GetRef() && live->object->RefCounter() > 1)
        {
            MakeWhole(*live);
            ++i;
            continue;
        }
        DropSolid(*live);
        delete live;
        s_pillars.erase(s_pillars.begin() + long(i));
    }
    g_pillars = int(s_pillars.size());
}

int Pillars() { return g_pillars; }
int BlocksInPlace()
{
    int n = 0;
    for (const Live* live : s_pillars) n += live->inPlace;
    return n;
}
int BlocksLoose() { return int(s_loose.size()); }
} // namespace Poseidon::BreakablePillar
