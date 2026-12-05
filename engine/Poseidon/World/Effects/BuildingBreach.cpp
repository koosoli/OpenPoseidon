// SPDX-License-Identifier: GPL-3.0-or-later
#include <Poseidon/World/Effects/BuildingBreach.hpp>
#include <Poseidon/World/Effects/BreakablePillar.hpp>

#include <Poseidon/Core/Global.hpp>
#include <Poseidon/Dev/Diag/ProbeMeshes.hpp>
#include <Poseidon/Foundation/Framework/Log.hpp>
#include <Poseidon/Graphics/Core/Engine.hpp>
#include <Poseidon/Graphics/Rendering/Shape/Shape.hpp>
#include <Poseidon/Graphics/Textures/TexturePreload.hpp>
#include <Poseidon/Graphics/Textures/TextureBank.hpp>
#include <Poseidon/Graphics/Rendering/Effects/Smokes.hpp>
#include <Poseidon/World/Scene/Camera/Camera.hpp>
#include <Poseidon/World/World.hpp>
#include <Poseidon/World/Effects/FireVolumes.hpp>
#include <Poseidon/World/Effects/ImpactDebris.hpp>
#include <Poseidon/World/Effects/StructureMaterialRuntime.hpp>
#include <Poseidon/World/Physics/PhysicsBackend.hpp>
#include <Poseidon/World/Physics/PhysicsWorld.hpp>
#include <Poseidon/World/Scene/Object.hpp>
#include <Poseidon/World/Scene/Scene.hpp>
#include <Poseidon/World/Terrain/Landscape.hpp>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <array>
#include <cmath>
#include <map>
#include <unordered_map>
#include <utility>
#include <vector>

namespace Poseidon::BuildingBreach
{
namespace
{
// BREAK-MAT-1 (B7 of the audit): OP_BUILDING_BREACH=0 turns the whole system off -- marks, wear, holes, chunks.
Settings MakeSettings()
{
    Settings s;
    const char* v = std::getenv("OP_BUILDING_BREACH");
    if (v && v[0] == '0') s.enabled = false;
    return s;
}
Settings s_settings = MakeSettings();

struct Hole
{
    Vector3 centre; // model space
    Vector3 axis;   // the wall's normal there, unit
    float radius;   // the outline's smallest radius: what is open all round
};
struct BreachState
{
    Ref<LODShapeWithShadow> original; // kept alive: the scene's other houses still use it
    Ref<LODShapeWithShadow> clone;
    Ref<Object> object; // the building itself, to give its model back on a restart
    int holes = 0;
    int wearHoles = 0; // IMPACT-001: worn through by sustained fire
    std::vector<Hole> openings;
};
// Never destroyed: these hold models and scene objects, and static destruction runs after the
// engine has shut down (a crash at exit otherwise).
std::unordered_map<const Object*, BreachState>& s_breached = *new std::unordered_map<const Object*, BreachState>;

struct Chunk
{
    Physics::BodyId body;
    Vector3 half;
    LODShapeWithShadow* mesh = nullptr; // a box textured with the wall it came from
    float born = 0;
};
std::vector<Chunk>& s_chunks = *new std::vector<Chunk>;
std::vector<Ref<ObjectColored>>& s_chunkObjects = *new std::vector<Ref<ObjectColored>>;

constexpr int HoleSides = 24;
constexpr float TwoPi = 6.2831853f;

float Hash01(uint32_t seed, uint32_t salt)
{
    uint32_t h = seed * 0x9E3779B1u ^ (salt + 0x7F4A7C15u) * 0x85EBCA77u;
    h ^= h >> 15; h *= 0x2C1B3C6Du; h ^= h >> 12; h *= 0x297A2D39u; h ^= h >> 15;
    return float(h & 0xFFFFFFu) / float(0x1000000);
}

/// The ragged outline: a radius per side around the hole centre.
std::array<float, HoleSides> HoleOutline(float radius, uint32_t seed)
{
    std::array<float, HoleSides> r{};
    const float p1 = TwoPi * Hash01(seed, 1), p2 = TwoPi * Hash01(seed, 2), p3 = TwoPi * Hash01(seed, 3);
    for (int k = 0; k < HoleSides; ++k)
    {
        const float a = TwoPi * k / HoleSides;
        const float jag = 0.16f * (Hash01(seed, 100 + k) - 0.5f) * 2.0f;
        r[k] = radius * std::max(0.45f, 1.0f + 0.2f * std::sin(3.0f * a + p1) + 0.1f * std::sin(5.0f * a + p2) +
                                            0.06f * std::sin(9.0f * a + p3) + jag);
    }
    return r;
}

/// Attributes of a point in a face's plane: barycentric in the face's fan triangle holding it.
struct FacePoint
{
    Vector3 pos;
    Vector3 norm;
    float u = 0, v = 0;
    int source = 0; // the face vertex the new vertex is copied from (clip flags, tangents)
};

bool Barycentric(Vector3Par p, Vector3Par a, Vector3Par b, Vector3Par c, float& wa, float& wb, float& wc)
{
    const Vector3 v0 = b - a, v1 = c - a, v2 = p - a;
    const float d00 = v0.DotProduct(v0), d01 = v0.DotProduct(v1), d11 = v1.DotProduct(v1);
    const float d20 = v2.DotProduct(v0), d21 = v2.DotProduct(v1);
    const float den = d00 * d11 - d01 * d01;
    if (std::abs(den) < 1e-12f) return false;
    wb = (d11 * d20 - d01 * d21) / den;
    wc = (d00 * d21 - d01 * d20) / den;
    wa = 1.0f - wb - wc;
    return true;
}

FacePoint Interpolate(const Shape& lod, const Poly& face, Vector3Par p)
{
    FacePoint out;
    out.pos = p;
    const int n = face.N();
    int best = 1;
    float bwa = 1, bwb = 0, bwc = 0, worst = -1e9f;
    for (int t = 1; t + 1 < n; ++t)
    {
        float wa, wb, wc;
        if (!Barycentric(p, lod.Pos(face.GetVertex(0)), lod.Pos(face.GetVertex(t)), lod.Pos(face.GetVertex(t + 1)), wa,
                         wb, wc))
            continue;
        const float m = std::min({wa, wb, wc});
        if (m > worst) { worst = m; best = t; bwa = wa; bwb = wb; bwc = wc; }
    }
    const int ia = face.GetVertex(0), ib = face.GetVertex(best), ic = face.GetVertex(best + 1);
    out.norm = lod.Norm(ia) * bwa + lod.Norm(ib) * bwb + lod.Norm(ic) * bwc;
    out.u = lod.U(ia) * bwa + lod.U(ib) * bwb + lod.U(ic) * bwc;
    out.v = lod.V(ia) * bwa + lod.V(ib) * bwb + lod.V(ic) * bwc;
    out.source = bwa >= bwb && bwa >= bwc ? ia : (bwb >= bwc ? ib : ic);
    return out;
}

/// BREAK-MAT-1: the first face of `lod` that the line from `from` along `dir` (unit, model space) meets within
/// `maxT` m -- the visible face, not the fire-geometry component the engine reports (audit B8). `wallsOnly`
/// skips floors and roofs (|normal.y| > 0.6), as a breach cuts only walls. Faces seen edge-on are skipped.
struct FaceHit
{
    bool found = false;
    float t = 0.0f;
    Texture* texture = nullptr;
    float u = -1.0f, v = -1.0f;
    Vector3 normal{VZero};
};
FaceHit FirstFace(const Shape& lod, Vector3Par from, Vector3Par dir, float maxT, bool wallsOnly)
{
    FaceHit hit;
    float bestT = maxT;
    const Poly* bestFace = nullptr;
    for (Offset o = lod.BeginFaces(); o < lod.EndFaces(); lod.NextFace(o))
    {
        const Poly& face = lod.Face(o);
        const int n = face.N();
        if (n < 3) continue;
        const Vector3 a = lod.Pos(face.GetVertex(0));
        for (int k = 1; k + 1 < n; ++k)
        {
            const Vector3 b = lod.Pos(face.GetVertex(k)), c = lod.Pos(face.GetVertex(k + 1));
            Vector3 g = (b - a).CrossProduct(c - a);
            if (g.SquareSize() < 1e-10f) continue;
            g.Normalize();
            if (wallsOnly && std::abs(g.Y()) > 0.6f) continue; // walls only
            const float den = g.DotProduct(dir);
            if (std::abs(den) < 0.2f) continue;
            const float tt = g.DotProduct(a - from) / den;
            if (tt < 0.0f || tt > bestT) continue;
            const Vector3 p = from + dir * tt;
            float wa, wb, wc;
            if (Barycentric(p, a, b, c, wa, wb, wc) && wa >= -1e-3f && wb >= -1e-3f && wc >= -1e-3f)
            {
                bestT = tt;
                bestFace = &face;
                hit.normal = g;
            }
        }
    }
    if (!bestFace) return hit;
    hit.found = true;
    hit.t = bestT;
    hit.texture = bestFace->GetTexture();
    const FacePoint fp = Interpolate(lod, *bestFace, from + dir * bestT);
    hit.u = fp.u;
    hit.v = fp.v;
    return hit;
}

/// Appends the points as vertices of `lod`; returns their indices.
std::vector<int> AddVertices(Shape& lod, const std::vector<FacePoint>& pts)
{
    std::vector<int> sources(pts.size());
    for (size_t i = 0; i < pts.size(); ++i) sources[i] = pts[i].source;
    const int first = lod.AppendVertexCopies(sources.data(), int(sources.size()));
    std::vector<int> idx(pts.size());
    for (size_t i = 0; i < pts.size(); ++i)
    {
        const int v = first + int(i);
        lod.SetPos(v) = pts[i].pos;
        Vector3 n = pts[i].norm;
        if (n.SquareSize() > 1e-12f) n.Normalize();
        lod.SetNorm(v) = n;
        lod.SetUV(v, pts[i].u, pts[i].v);
        idx[i] = v;
    }
    return idx;
}

/// The frame every cut of one hole shares: the wall normal `g` turned to point along the shot
/// (`along`), `ax` horizontal in the wall, `ay` up it. Both skins of a wall and every face of
/// it then lay the same ragged outline in the same place (each face used its own edge as x,
/// and the far skin's frame was mirrored -- the two skins' holes did not line up).
void WallFrame(Vector3Par g, Vector3Par along, Vector3& gg, Vector3& ax, Vector3& ay)
{
    gg = g.DotProduct(along) >= 0.0f ? g : -g;
    ax = Vector3(0, 1, 0).CrossProduct(gg);
    if (ax.SquareSize() < 1e-6f) ax = Vector3(1, 0, 0); else ax.Normalize();
    ay = gg.CrossProduct(ax);
}

/// One breached face: the convex face (3 or 4 vertices) re-triangulated as a ring between its
/// edges and the hole outline, and a rim extruded into the wall. Returns false when the face
/// is not one this method can cut (the hole crosses its edge), and leaves it alone.
bool CutFace(Shape& lod, Poly& face, std::vector<Poly>& added, Vector3Par centre, const std::array<float, HoleSides>& outline,
             float rimDepth, Vector3Par along)
{
    const int n = face.N();
    if (n < 3 || n > 4) return false;
    Vector3 corner[4];
    for (int i = 0; i < n; ++i) corner[i] = lod.Pos(face.GetVertex(i));
    Vector3 g = (corner[1] - corner[0]).CrossProduct(corner[2] - corner[0]);
    if (g.SquareSize() < 1e-10f) return false;
    g.Normalize();
    // the hole centre projected onto the face
    const Vector3 q = centre - g * g.DotProduct(centre - corner[0]);
    // in-plane frame: the wall's shared one (WallFrame)
    Vector3 gg, ax, ay;
    WallFrame(g, along, gg, ax, ay);
    auto toPlane = [&](Vector3Par p) { const Vector3 d = p - q; return std::array<float, 2>{d.DotProduct(ax), d.DotProduct(ay)}; };
    std::array<std::array<float, 2>, 4> c2{};
    for (int i = 0; i < n; ++i) c2[i] = toPlane(corner[i]);
    // convex polygon, either winding: inside = same side of every edge
    float windSign = 0;
    for (int i = 0; i < n; ++i)
    {
        const auto& a = c2[i]; const auto& b = c2[(i + 1) % n];
        windSign += (b[0] - a[0]) * (b[1] + a[1]);
    }
    const float s = windSign < 0 ? 1.0f : -1.0f;
    auto inside = [&](float x, float y, float margin)
    {
        for (int i = 0; i < n; ++i)
        {
            const auto& a = c2[i]; const auto& b = c2[(i + 1) % n];
            float ex = b[0] - a[0], ey = b[1] - a[1];
            const float len = std::sqrt(ex * ex + ey * ey);
            if (len < 1e-6f) continue;
            const float side = s * (ex * (y - a[1]) - ey * (x - a[0])) / len;
            if (side < margin) return false;
        }
        return true;
    };
    // the whole hole must sit inside the face, a few centimetres off its edges
    std::array<Vector3, HoleSides> hole3;
    std::array<float, HoleSides> angle{};
    for (int k = 0; k < HoleSides; ++k)
    {
        angle[k] = TwoPi * k / HoleSides;
        const float x = std::cos(angle[k]) * outline[k], y = std::sin(angle[k]) * outline[k];
        if (!inside(x, y, 0.04f)) return false;
        hole3[k] = q + ax * x + ay * y;
    }
    if (!inside(0, 0, 0.04f)) return false;

    // the outer ring: the face's corners and, at every hole angle, the ray's exit from the face
    struct RingPoint { float a; Vector3 p; };
    std::vector<RingPoint> ring;
    for (int i = 0; i < n; ++i) ring.push_back({std::atan2(c2[i][1], c2[i][0]), corner[i]});
    for (int k = 0; k < HoleSides; ++k)
    {
        const float dx = std::cos(angle[k]), dy = std::sin(angle[k]);
        float best = 1e9f;
        for (int i = 0; i < n; ++i)
        {
            const auto& a = c2[i]; const auto& b = c2[(i + 1) % n];
            const float ex = b[0] - a[0], ey = b[1] - a[1];
            const float den = dx * ey - dy * ex;
            if (std::abs(den) < 1e-9f) continue;
            const float t = (a[0] * ey - a[1] * ex) / den;          // along the ray
            const float u = (a[0] * dy - a[1] * dx) / den;          // along the edge
            if (t > 0 && u >= -1e-4f && u <= 1.0001f) best = std::min(best, t);
        }
        if (best < 1e8f) ring.push_back({angle[k], q + ax * (dx * best) + ay * (dy * best)});
    }
    for (auto& r : ring) if (r.a < 0) r.a += TwoPi;
    std::sort(ring.begin(), ring.end(), [](const RingPoint& a, const RingPoint& b) { return a.a < b.a; });

    // vertices: hole outline, outer ring, rim (outline pushed into the wall)
    Vector3 inward = VZero; // Shape stores inward normals: into the wall, away from the viewer
    for (int i = 0; i < n; ++i) inward += lod.Norm(face.GetVertex(i));
    if (inward.SquareSize() < 1e-10f) inward = -g; else inward.Normalize();
    std::vector<FacePoint> pts;
    for (int k = 0; k < HoleSides; ++k) pts.push_back(Interpolate(lod, face, hole3[k]));
    for (const auto& r : ring) pts.push_back(Interpolate(lod, face, r.p));
    const int holeBase = 0, ringBase = HoleSides;
    const int rimBase = int(pts.size());
    for (int k = 0; k < HoleSides; ++k)
    {
        FacePoint fp = pts[k];
        fp.pos = hole3[k] + inward * rimDepth;
        // the rim's surface faces the hole's axis (stored normals point into the material)
        Vector3 out = hole3[k] - q;
        if (out.SquareSize() > 1e-10f) out.Normalize();
        fp.norm = out;
        fp.v += rimDepth * 0.5f;
        pts.push_back(fp);
        pts[k].norm = pts[k].norm; // the hole edge keeps the wall's normal
    }
    const std::vector<int> idx = AddVertices(lod, pts);

    // front = the original face's winding
    auto addTri = [&](int a, int b, int c, Vector3Par wantFront)
    {
        const Vector3 pa = lod.Pos(a), pb = lod.Pos(b), pc = lod.Pos(c);
        Vector3 cr = (pb - pa).CrossProduct(pc - pa);
        if (cr.SquareSize() < 1e-14f) return;
        if (cr.DotProduct(wantFront) < 0) std::swap(b, c);
        Poly p = face;
        p.SetN(3);
        p.Set(0, VertexIndex(a)); p.Set(1, VertexIndex(b)); p.Set(2, VertexIndex(c));
        added.push_back(p);
    };
    // the ring between the hole and the face edge, zipped by angle
    const int nr = int(ring.size());
    int h = 0, o = 0;
    auto holeAngle = [&](int k) { return angle[k % HoleSides] + (k >= HoleSides ? TwoPi : 0.0f); };
    auto ringAngle = [&](int k) { return ring[k % nr].a + (k >= nr ? TwoPi : 0.0f); };
    // start the outer ring at the first point at or after the hole's first angle (0)
    while (h < HoleSides || o < nr)
    {
        const float nextH = h < HoleSides ? holeAngle(h + 1) : 1e9f;
        const float nextO = o < nr ? ringAngle(o + 1) : 1e9f;
        const int hi = idx[holeBase + h % HoleSides], oi = idx[ringBase + o % nr];
        if (nextH <= nextO)
        {
            addTri(oi, hi, idx[holeBase + (h + 1) % HoleSides], g);
            ++h;
        }
        else
        {
            addTri(oi, hi, idx[ringBase + (o + 1) % nr], g);
            ++o;
        }
    }
    // the rim: quads from the hole edge into the wall, facing the hole's axis
    for (int k = 0; k < HoleSides; ++k)
    {
        const int a = idx[holeBase + k], b = idx[holeBase + (k + 1) % HoleSides];
        const int c = idx[rimBase + (k + 1) % HoleSides], d = idx[rimBase + k];
        Vector3 toAxis = q - (hole3[k] + hole3[(k + 1) % HoleSides]) * 0.5f;
        // the rim is seen from inside the hole: its front faces the axis, with the original
        // winding convention (g is the front of the original face)
        const float conv = g.DotProduct(-inward) >= 0 ? 1.0f : -1.0f;
        addTri(a, b, c, toAxis * conv);
        addTri(a, c, d, toAxis * conv);
    }
    // the original face itself becomes nothing: a degenerate polygon of its own vertex count,
    // so the face stream keeps its size and every later face its offset
    const int v0 = face.GetVertex(0);
    for (int i = 0; i < n; ++i) face.Set(i, VertexIndex(v0));
    return true;
}

/// Radius of the ragged outline at an angle (linear between its sides).
float OutlineAt(const std::array<float, HoleSides>& outline, float a)
{
    float f = a / TwoPi * HoleSides;
    f -= std::floor(f / HoleSides) * HoleSides;
    const int i = int(f) % HoleSides;
    const float w = f - std::floor(f);
    return outline[i] * (1 - w) + outline[(i + 1) % HoleSides] * w;
}

/// The fallback for a hole that does not fit inside one face (it spans several, or crosses
/// an edge): the face is subdivided into a triangle grid of about `cell` metres and every
/// small triangle inside the ragged outline is dropped. Returns false if nothing was inside.
bool GridCutFace(Shape& lod, Poly& face, std::vector<Poly>& added, Vector3Par centre,
                 const std::array<float, HoleSides>& outline, float cell, Vector3Par along)
{
    const int n = face.N();
    if (n < 3 || n > 4) return false;
    Vector3 corner[4];
    for (int i = 0; i < n; ++i) corner[i] = lod.Pos(face.GetVertex(i));
    Vector3 g = (corner[1] - corner[0]).CrossProduct(corner[2] - corner[0]);
    if (g.SquareSize() < 1e-10f) return false;
    g.Normalize();
    const Vector3 q = centre - g * g.DotProduct(centre - corner[0]);
    // one frame for every face of the wall (horizontal and up), so a hole spanning several
    // faces keeps one outline across their seams
    Vector3 gg, ax, ay;
    WallFrame(g, along, gg, ax, ay);
    auto inHole = [&](Vector3Par p)
    {
        const Vector3 d = p - q;
        const float r = d.Size();
        if (r < 1e-6f) return true;
        return r < OutlineAt(outline, std::atan2(d.DotProduct(ay), d.DotProduct(ax)));
    };
    std::vector<std::array<Vector3, 3>> keep;
    bool any = false;
    for (int t = 1; t + 1 < n; ++t)
    {
        const Vector3 A = corner[0], B = corner[t], C = corner[t + 1];
        const float longest = std::max({(B - A).Size(), (C - B).Size(), (A - C).Size()});
        const int m = std::clamp(int(std::ceil(longest / cell)), 1, 40);
        auto P = [&](int i, int j) { return A + (B - A) * (float(i) / m) + (C - A) * (float(j) / m); };
        for (int i = 0; i < m; ++i)
            for (int j = 0; i + j < m; ++j)
            {
                std::array<Vector3, 3> up = {P(i, j), P(i + 1, j), P(i, j + 1)};
                if (inHole((up[0] + up[1] + up[2]) / 3.0f)) any = true; else keep.push_back(up);
                if (i + j + 1 < m)
                {
                    std::array<Vector3, 3> dn = {P(i + 1, j), P(i + 1, j + 1), P(i, j + 1)};
                    if (inHole((dn[0] + dn[1] + dn[2]) / 3.0f)) any = true; else keep.push_back(dn);
                }
            }
    }
    if (!any) return false;
    if (lod.NPos() + int(keep.size()) * 3 > 60000) return false; // 16-bit vertex indices
    std::vector<FacePoint> pts;
    pts.reserve(keep.size() * 3);
    for (const auto& tri : keep)
        for (const Vector3& p : tri) pts.push_back(Interpolate(lod, face, p));
    const std::vector<int> idx = AddVertices(lod, pts);
    for (size_t k = 0; k < keep.size(); ++k)
    {
        int a = idx[k * 3], b = idx[k * 3 + 1], c = idx[k * 3 + 2];
        const Vector3 cr = (lod.Pos(b) - lod.Pos(a)).CrossProduct(lod.Pos(c) - lod.Pos(a));
        if (cr.DotProduct(g) < 0) std::swap(b, c);
        Poly p = face;
        p.SetN(3);
        p.Set(0, VertexIndex(a)); p.Set(1, VertexIndex(b)); p.Set(2, VertexIndex(c));
        added.push_back(p);
    }
    const int v0 = face.GetVertex(0);
    for (int i = 0; i < n; ++i) face.Set(i, VertexIndex(v0));
    return true;
}

/// Breaches one visual LOD. Returns the number of faces cut.
int BreachLevel(Shape& lod, Vector3Par centre, Vector3Par dirModel, float radius, uint32_t seed, Texture*& wallTexture,
                Vector3& wallNormal)
{
    const auto outline = HoleOutline(radius, seed);
    std::vector<Poly> added;
    int cut = 0;
    struct Skin { float along; Poly templ; Vector3 g, inward, point; };
    std::vector<Skin> skins;
    // faces near the hole: the blast's sphere reaches both skins of a wall
    // (owner, 2026-10-19: "a hole in the wall is invisible from the other side" -- the garage's
    // inner skin is 1.01 m behind its outer one; 0.45 + 0.6 r stopped at 0.9 m)
    const float reach = radius * 0.6f + 1.2f;
    static const bool trace = [] { const char* v = std::getenv("POSEIDON_BREACH_TRACE"); return v && v[0] == '1'; }();
    for (Offset o = lod.BeginFaces(); o < lod.EndFaces(); lod.NextFace(o))
    {
        Poly& face = lod.Face(o);
        const int n = face.N();
        if (n < 3 || n > 4) continue;
        const Vector3 a = lod.Pos(face.GetVertex(0));
        Vector3 g = (lod.Pos(face.GetVertex(1)) - a).CrossProduct(lod.Pos(face.GetVertex(2)) - a);
        if (g.SquareSize() < 1e-10f) continue;
        g.Normalize();
        // a wall, roughly facing the shot (either side): floors and roofs are left alone
        if (std::abs(g.Y()) > 0.6f || std::abs(g.DotProduct(dirModel)) < 0.25f) continue;
        // (trace: every wall face near enough -- its plane's distance from the hole centre, which
        // way it faces, its size -- to see which skins of a wall a cut reaches)
        const float planeDist = g.DotProduct(centre - a);
        if (std::abs(planeDist) > reach)
        {
            if (trace && std::abs(planeDist) < reach + 1.5f)
            {
                Vector3 mid = VZero;
                for (int i = 0; i < n; ++i) mid += lod.Pos(face.GetVertex(i));
                mid = mid * (1.0f / float(n));
                const Vector3 off = (mid - centre) - g * g.DotProduct(mid - centre);
                if (off.Size() < 4.0f)
                    LOG_INFO(World, "Breach trace: face plane {:+.2f} m facing {:+.2f}, {:.2f} m off-centre: beyond reach {:.2f}",
                             planeDist, g.DotProduct(dirModel), off.Size(), reach);
            }
            continue;
        }
        // area check: tiny faces (trim, window frames) are not walls
        Vector3 mn = a, mx = a;
        for (int i = 1; i < n; ++i)
        {
            const Vector3 p = lod.Pos(face.GetVertex(i));
            mn = Vector3(std::min(mn.X(), p.X()), std::min(mn.Y(), p.Y()), std::min(mn.Z(), p.Z()));
            mx = Vector3(std::max(mx.X(), p.X()), std::max(mx.Y(), p.Y()), std::max(mx.Z(), p.Z()));
        }
        if ((mx - mn).Size() < 0.1f) continue;
        if (lod.NPos() + 3 * HoleSides + 16 > 60000) break; // 16-bit vertex indices
        // a hole inside one big face: a clean ring and a rim; otherwise the grid fallback
        Texture* texture = face.GetTexture();
        const Poly templ = face; // before the cut turns it into a degenerate polygon
        Vector3 inwardN = VZero;
        for (int i = 0; i < n; ++i) inwardN += lod.Norm(face.GetVertex(i));
        bool cutThis = false;
        // (no rim of their own: the tunnel below runs through the whole wall)
        if ((mx - mn).Size() >= radius * 1.5f && CutFace(lod, face, added, centre, outline, 0.0f, dirModel))
            cutThis = true;
        else if (GridCutFace(lod, face, added, centre, outline, std::max(0.08f, radius / 5.0f), dirModel))
            cutThis = true;
        if (cutThis)
        {
            // where this skin crosses the hole's axis, along the shot
            Vector3 gg = g.DotProduct(dirModel) >= 0.0f ? g : -g;
            skins.push_back({gg.DotProduct(a - centre), templ, g, inwardN, a});
        }
        if (trace)
        {
            // the face's extent, in-plane distance of its centre from the hole
            Vector3 mid = VZero;
            for (int i = 0; i < n; ++i) mid += lod.Pos(face.GetVertex(i));
            mid = mid * (1.0f / float(n));
            const Vector3 off = (mid - centre) - g * g.DotProduct(mid - centre);
            LOG_INFO(World, "Breach trace: face plane {:+.2f} m facing {:+.2f} size {:.2f} m, {:.2f} m off-centre: {}",
                     planeDist, g.DotProduct(dirModel), (mx - mn).Size(), off.Size(), cutThis ? "cut" : "NOT cut");
        }
        if (cutThis)
        {
            ++cut;
            if (!wallTexture) { wallTexture = texture; wallNormal = g; }
        }
    }
    // The tunnel (owner, 2026-10-19: "those holes look 2d, they are not as deep as the real
    // wall and still not visible from the other side"): a ring of wall from the first skin the
    // round met to the last, along the same ragged outline, textured like the wall. A wall of
    // one skin gets 25 cm of depth into it.
    if (!skins.empty() && lod.NPos() + 2 * (HoleSides + 1) + 8 < 60000)
    {
        float s0 = 1e9f, s1 = -1e9f;
        const Skin* front = &skins[0];
        for (const Skin& s : skins)
        {
            if (s.along < s0) { s0 = s.along; front = &s; }
            s1 = std::max(s1, s.along);
        }
        if (s1 - s0 < 0.05f) s1 = s0 + 0.25f;
        Vector3 axis, ax, ay;
        WallFrame(front->g, dirModel, axis, ax, ay);
        // the stored-normal convention of the wall's faces (see CutFace's rim)
        Vector3 inward = front->inward;
        if (inward.SquareSize() < 1e-10f) inward = -front->g; else inward.Normalize();
        const float conv = front->g.DotProduct(-inward) >= 0 ? 1.0f : -1.0f;
        std::vector<FacePoint> pts;
        float perimeter = 0.0f;
        for (int k = 0; k <= HoleSides; ++k)
        {
            const float ang = TwoPi * float(k) / HoleSides;
            const float r = outline[size_t(k % HoleSides)];
            const Vector3 radial = ax * std::cos(ang) + ay * std::sin(ang);
            if (k > 0)
            {
                const float rp = outline[size_t(k - 1)];
                const float ap = TwoPi * float(k - 1) / HoleSides;
                perimeter += ((ax * std::cos(ang) + ay * std::sin(ang)) * r - (ax * std::cos(ap) + ay * std::sin(ap)) * rp).Size();
            }
            for (int side = 0; side < 2; ++side)
            {
                FacePoint fp;
                fp.pos = centre + axis * (side == 0 ? s0 : s1) + radial * r;
                fp.norm = radial; // stored normals point into the material: out from the axis
                fp.u = perimeter * 0.5f;
                fp.v = (side == 0 ? 0.0f : (s1 - s0)) * 0.5f;
                fp.source = front->templ.GetVertex(0);
                pts.push_back(fp);
            }
        }
        const std::vector<int> idx = AddVertices(lod, pts);
        for (int k = 0; k < HoleSides; ++k)
        {
            const int a0 = idx[size_t(2 * k)], a1 = idx[size_t(2 * k + 1)];
            const int b0 = idx[size_t(2 * k + 2)], b1 = idx[size_t(2 * k + 3)];
            const float ang = TwoPi * (float(k) + 0.5f) / HoleSides;
            const Vector3 toAxis = -(ax * std::cos(ang) + ay * std::sin(ang));
            auto tri = [&](int a, int b, int c)
            {
                const Vector3 pa = lod.Pos(a), pb = lod.Pos(b), pc = lod.Pos(c);
                Vector3 cr = (pb - pa).CrossProduct(pc - pa);
                if (cr.SquareSize() < 1e-14f) return;
                if (cr.DotProduct(toAxis * conv) < 0) std::swap(b, c);
                Poly p = front->templ;
                p.SetN(3);
                p.Set(0, VertexIndex(a)); p.Set(1, VertexIndex(b)); p.Set(2, VertexIndex(c));
                added.push_back(p);
            };
            tri(a0, b0, b1);
            tri(a0, b1, a1);
        }
    }
    for (const Poly& p : added) lod.AddFace(p);
    if (cut > 0)
    {
        lod.RecalculateAreas();
        lod.FindSections();
        lod.CalculateHints();
        lod.InvalidateNormals();
    }
    return cut;
}

// ---- BOOM-007: bullet marks -------------------------------------------------------------------
// A rifle round into masonry or plaster: a small dark puncture, round it a crater 3-8 cm across
// where the surface spalled off (paler, rough), its edge ragged, a few fine cracks and a little
// soot. Drawn as a quad on the wall (its normal = the wall's, so it is lit like the wall), from
// one procedural RGBA atlas of four different marks; the pale ring is half transparent so the
// wall's own colour shows through it (per-object tints do not reach the WGPU object path).
struct Mark
{
    Vector3 pos, aside, up, normal;
    int variant = 0;
    LODShapeWithShadow* mesh = nullptr; // its wall colour's atlas cell (meshes are never freed)
};
constexpr size_t MaxMarks = 400;
std::vector<Mark>& s_marks = *new std::vector<Mark>;
size_t s_markHead = 0;
std::vector<Ref<ObjectColored>>& s_markObjects = *new std::vector<Ref<ObjectColored>>;

// One atlas per wall colour (bucketed to 4 bits a channel): the spall is that wall's material, a
// little paler -- a grey ring on an ochre wall read as a white sticker (owner capture, 2026-10-19).
Texture* MarkTexture(const Color& wall)
{
    const auto q = [](float v) { return int(std::clamp(v, 0.0f, 1.0f) * 15.0f + 0.5f); };
    const int key = q(wall.R()) | q(wall.G()) << 4 | q(wall.B()) << 8;
    static auto& textures = *new std::unordered_map<int, Ref<Texture>>;
    if (auto found = textures.find(key); found != textures.end()) return found->second.GetRef();
    if (!GEngine || !GEngine->TextBank() || textures.size() >= 48) return nullptr;
    const float tint[3] = {float(key & 15) / 15.0f, float((key >> 4) & 15) / 15.0f, float((key >> 8) & 15) / 15.0f};
    Ref<Texture>& texture = textures[key];
    constexpr int cell = 128, side = cell * 2;
    std::vector<std::uint8_t> px(size_t(side * side * 4), 0);
    for (int v = 0; v < 4; ++v)
    {
        const uint32_t seed = 0x9e3779b9u * uint32_t(v + 1);
        // the crater's ragged outline: a few low harmonics
        float amp[5], ph[5];
        for (int i = 0; i < 5; ++i)
        {
            amp[i] = (0.05f + 0.10f * Hash01(seed, uint32_t(i))) / float(i + 1);
            ph[i] = TwoPi * Hash01(seed, uint32_t(10 + i));
        }
        const float hole = 0.14f + 0.06f * Hash01(seed, 40);
        const int cracks = 3 + int(Hash01(seed, 41) * 3.0f);
        const int ox = (v & 1) * cell, oy = (v >> 1) * cell;
        for (int y = 0; y < cell; ++y)
            for (int x = 0; x < cell; ++x)
            {
                const float u = (float(x) + 0.5f) / cell * 2.0f - 1.0f, w = (float(y) + 0.5f) / cell * 2.0f - 1.0f;
                const float r = std::sqrt(u * u + w * w);
                const float a = std::atan2(w, u);
                float edge = 0.62f;
                for (int i = 0; i < 5; ++i) edge += amp[i] * std::sin(float(i + 2) * a + ph[i]);
                // fine grain of the broken surface
                const uint32_t g = uint32_t(x * 73856093) ^ uint32_t(y * 19349663) ^ seed;
                const float grain = Hash01(g, 3);
                float rgb = 0.0f, alpha = 0.0f;
                if (r < hole * (0.85f + 0.3f * grain))
                {
                    rgb = 0.035f; alpha = 1.0f; // the puncture
                }
                else if (r < edge)
                {
                    // spalled crater: paler and rougher toward the middle, a dark rim of shadow
                    // (first capture: an opaque near-white ring read as a sticker on the wall --
                    // spall is only a little paler than the wall, rough and grainy, and the
                    // crater's lower lip is in shadow)
                    const float t = (r - hole) / std::max(edge - hole, 1e-3f);
                    const float lower = std::clamp(-w * 1.5f, 0.0f, 1.0f); // the lip below the hole
                    rgb = 0.48f + 0.16f * (1.0f - t) + 0.22f * (grain - 0.5f) - 0.18f * lower * (1.0f - t);
                    // IMPACT-004: the broken face covers the wall's paint -- it is the dish's shading that
                    // has to show, and through a third of the wall's own colour it did not
                    alpha = 0.62f + 0.25f * (1.0f - t) + 0.13f * grain;
                    if (t > 0.84f) { rgb *= 0.6f; alpha = 0.55f; }
                }
                else
                {
                    // hairline cracks and a little soot/dust beyond the edge
                    float crack = 0.0f;
                    for (int c = 0; c < cracks; ++c)
                    {
                        const float ca = TwoPi * Hash01(seed, uint32_t(50 + c));
                        float d = std::fabs(std::sin(a - ca)) * r;
                        if (std::cos(a - ca) < 0.0f) d = 1.0f;
                        const float len = 0.75f + 0.25f * Hash01(seed, uint32_t(60 + c));
                        if (r < len && d < 0.012f + 0.01f * (1.0f - r)) crack = 1.0f;
                    }
                    const float soot = std::max(0.0f, 1.0f - (r - edge) / 0.25f) * 0.25f;
                    if (crack > 0.0f) { rgb = 0.08f; alpha = 0.7f; }
                    else if (soot > 0.0f && r < 1.0f) { rgb = 0.10f; alpha = soot * (0.6f + 0.8f * grain); }
                }
                const size_t o = size_t(((oy + y) * side + ox + x) * 4);
                // the crater's pale part takes the wall's colour, lifted toward its broken-off
                // (paler, less saturated) inside; the puncture, rim shadow and soot stay dark
                for (int ch = 0; ch < 3; ++ch)
                {
                    const float pale = rgb > 0.3f ? std::min(1.0f, tint[ch] * 0.75f + 0.35f) * (rgb / 0.56f) * 0.8f : rgb;
                    px[o + size_t(ch)] = std::uint8_t(std::lround(255.0f * std::clamp(pale, 0.0f, 1.0f)));
                }
                px[o + 3] = std::uint8_t(std::lround(255.0f * std::clamp(alpha, 0.0f, 1.0f)));
            }
    }
    texture = GEngine->TextBank()->CreateDynamic(side, side, px.data(), uint32_t(px.size()), true, AlphaStats::Blend);
    return texture.GetRef();
}

/// A disc (radius 1 in x, y; facing +z) showing atlas cell `variant` of `texture`.
/// IMPACT-004 (owner, 2026-11-12: the M60 "only makes bullet holes as a texture, no small craters"):
/// the disc is flat, as it must be to lie on the wall, but its normals are a dish's -- level at the
/// puncture's floor, steep down the crater's side, level again beyond the rim. The sun then lights
/// the far side of the crater and leaves the near side dark, as it does a real hollow, and that
/// turns with the time of day; a quad with the wall's own normal was a sticker in every light.
LODShapeWithShadow* MarkMesh(Texture* texture, int variant)
{
    static auto& meshes = *new std::unordered_map<const Texture*, std::array<Ref<LODShapeWithShadow>, 4>>;
    if (!texture) return nullptr;
    Ref<LODShapeWithShadow>& mesh = meshes[texture][size_t(variant & 3)];
    if (mesh) return mesh;
    LODShapeWithShadow* lShape = new LODShapeWithShadow;
    lShape->SetAutoCenter(false);
    Shape* shape = new Shape;
    lShape->AddShape(shape, 0);
    const float u0 = 0.5f * float(variant & 1), v0 = 0.5f * float((variant >> 1) & 1);
    constexpr int Segments = 16, Rings = 6;
    // each ring's radius and how steeply the crater falls towards the middle there (the texture's
    // crater ends at about 0.62 of the disc, MarkTexture)
    static constexpr float ringRadius[Rings] = {0.10f, 0.22f, 0.42f, 0.60f, 0.68f, 1.0f};
    static constexpr float ringSlope[Rings] = {1.2f, 1.1f, 0.9f, 0.6f, 0.0f, 0.0f};
    shape->ReallocTable(1 + Rings * Segments);
    const auto put = [&](int i, float x, float y, float slope)
    {
        shape->SetPos(i) = Vector3(x, y, 0.0f);
        // out of the wall and leaning towards the middle; Shape stores inward normals
        const float len = std::sqrt(x * x + y * y);
        Vector3 n(len > 1e-5f ? x / len * slope : 0.0f, len > 1e-5f ? y / len * slope : 0.0f, -1.0f);
        n.Normalize();
        shape->SetNorm(i) = n;
        shape->SetUV(i, u0 + 0.5f * (x * 0.5f + 0.5f), v0 + 0.5f * (y * 0.5f + 0.5f));
        shape->SetClip(i, ClipAll);
    };
    put(0, 0.0f, 0.0f, 0.0f);
    for (int r = 0; r < Rings; ++r)
        for (int g = 0; g < Segments; ++g)
        {
            const float a = TwoPi * float(g) / float(Segments);
            put(1 + r * Segments + g, ringRadius[r] * std::cos(a), ringRadius[r] * std::sin(a), ringSlope[r]);
        }
    const auto add = [&](int n, const int* index)
    {
        Poly face;
        face.Init();
        face.SetN(n);
        for (int i = 0; i < n; ++i) face.Set(i, VertexIndex(index[i]));
        face.SetTexture(texture);
        // blended over the wall, never writing depth (it lies 4 mm in front of it)
        face.SetSpecial(IsAlpha | IsAlphaFog | NoZWrite | NoShadow);
        shape->AddFace(face);
    };
    for (int g = 0; g < Segments; ++g)
    {
        const int next = (g + 1) % Segments;
        const int fan[3] = {0, 1 + g, 1 + next};
        add(3, fan);
        for (int r = 0; r + 1 < Rings; ++r)
        {
            const int quad[4] = {1 + r * Segments + g, 1 + (r + 1) * Segments + g, 1 + (r + 1) * Segments + next,
                                 1 + r * Segments + next};
            add(4, quad);
        }
    }
    shape->OrSpecial(IsAlpha | IsAlphaFog | NoZWrite | NoShadow);
    shape->FindSections();
    shape->CalculateHints();
    lShape->CalculateMinMax(true);
    mesh = lShape;
    return mesh;
}

void ImpactParticle(LODShapeWithShadow* shape, float life, Vector3Par at, Vector3Par vel, float weight, float rubbing,
                    float size0, float size1, const Color& c, bool hang)
{
    AutoArray<float> size;
    size.Add(size0);
    size.Add(size1);
    AutoArray<Color> color;
    color.Add(c);
    color.Add(c);
    color.Add(Color(c.R(), c.G(), c.B(), 0.0f));
    AutoArray<float> phase;
    phase.Add(0.0f);
    GLOB_WORLD->AddCloudlet(new CParticle(shape, "", PT_Billboard, 1000.0f, life, at, vel, GRandGen.RandomValue() * 2.0f - 1.0f,
                                          weight, hang ? weight / 1.275f : 0.0f, rubbing, size, color, phase, 1000.0f,
                                          0.0f, "", ""));
}

ObjectColored* ChunkObject(int i)
{
    while (int(s_chunkObjects.size()) <= i) s_chunkObjects.push_back(new ObjectColored(Dev::ProbeBoxMesh(), -1));
    return s_chunkObjects[size_t(i)];
}

// FRACTURE-001 (owner, 2026-11-14: "wie aus einem alten Spiel" -- in the reference the wall itself
// breaks into angular pieces): a chunk is a piece of the wall, not a pebble. It is a slab: its
// front is a patch of the wall's face, an irregular polygon of five to seven corners; its back is
// the same outline drawn in and knocked about, with a ridge in the middle; and the sides between
// are the break, in the colour of what the wall is made of. The faces are flat-shaded, so every
// edge shows. The slab spans -1..1 in x and y and in z (the wall's thickness); a chunk scales it
// by its half-extents. The corners are the hull Box3D carries.
constexpr int ChunkVariants = 8;
constexpr int ChunkMaxCorners = 7;
struct ChunkOutline
{
    int corners = 0;
    Vector3 front[ChunkMaxCorners], back[ChunkMaxCorners];
    Vector3 ridge;
};
ChunkOutline ChunkShape(int variant)
{
    ChunkOutline o;
    const uint32_t seed = 0x5bd1e995u * uint32_t(variant + 1);
    o.corners = 5 + int(Hash01(seed, 1) * 2.999f);
    for (int k = 0; k < o.corners; ++k)
    {
        // unevenly round the middle, and unevenly far from it: no two edges alike
        const float a = TwoPi * (float(k) + 0.7f * (Hash01(seed, 10 + uint32_t(k)) - 0.5f)) / float(o.corners);
        const float r = 0.72f + 0.28f * Hash01(seed, 20 + uint32_t(k));
        o.front[k] = Vector3(r * std::cos(a), r * std::sin(a), 1.0f);
        // the break runs inwards through the wall, more on one corner than on the next
        const float in = 0.55f + 0.4f * Hash01(seed, 30 + uint32_t(k));
        const float b = a + 0.35f * (Hash01(seed, 40 + uint32_t(k)) - 0.5f);
        o.back[k] = Vector3(r * in * std::cos(b), r * in * std::sin(b), -0.55f - 0.45f * Hash01(seed, 50 + uint32_t(k)));
    }
    o.ridge = Vector3(0.3f * (Hash01(seed, 60) - 0.5f), 0.3f * (Hash01(seed, 61) - 0.5f), -1.0f);
    return o;
}

/// The chunk's mesh: `face` on its front, `inside` on the break.
LODShapeWithShadow* ChunkMesh(Texture* face, Texture* inside, int variant)
{
    variant = ((variant % ChunkVariants) + ChunkVariants) % ChunkVariants;
    static auto& meshes = *new std::map<std::pair<Texture*, Texture*>, std::array<Ref<LODShapeWithShadow>, ChunkVariants>>;
    Ref<LODShapeWithShadow>& slot = meshes[{face, inside}][size_t(variant)];
    if (slot) return slot;
    const ChunkOutline o = ChunkShape(variant);
    LODShapeWithShadow* lShape = new LODShapeWithShadow;
    lShape->SetAutoCenter(false);
    Shape* shape = new Shape;
    lShape->AddShape(shape, 0);
    const int n = o.corners;
    // the front as a fan, two triangles a side, the back as a fan about the ridge
    const int triangles = (n - 2) + 2 * n + n;
    shape->ReallocTable(triangles * 3);
    int next = 0;
    const auto triangle = [&](Vector3Par a, Vector3Par b, Vector3Par c, Texture* texture, int f)
    {
        Vector3 normal = (b - a).CrossProduct(c - a);
        // outward: the solid's middle is the origin
        const bool flip = normal.DotProduct(a + b + c) < 0.0f;
        if (flip) normal = -normal;
        normal.Normalize();
        const Vector3 p[3] = {a, b, c};
        const int first = next;
        for (int k = 0; k < 3; ++k)
        {
            shape->SetPos(next) = p[k];
            shape->SetNorm(next) = -normal; // Shape stores inward normals
            // the textures are flat colours: any UV inside them will do
            shape->SetUV(next, 0.1f + 0.2f * float(k), 0.1f + 0.1f * float(f % 5));
            shape->SetClip(next, ClipAll);
            ++next;
        }
        Poly poly;
        poly.Init();
        poly.SetN(3);
        poly.Set(0, VertexIndex(first));
        poly.Set(1, VertexIndex(first + (flip ? 2 : 1)));
        poly.Set(2, VertexIndex(first + (flip ? 1 : 2)));
        poly.SetTexture(texture ? texture : GScene->Preloaded(TextureWhite));
        shape->AddFace(poly);
    };
    int f = 0;
    for (int k = 1; k + 1 < n; ++k) triangle(o.front[0], o.front[k], o.front[k + 1], face, f++);
    for (int k = 0; k < n; ++k)
    {
        const int l = (k + 1) % n;
        triangle(o.front[k], o.front[l], o.back[l], inside, f++);
        triangle(o.front[k], o.back[l], o.back[k], inside, f++);
        triangle(o.back[k], o.back[l], o.ridge, inside, f++);
    }
    shape->FindSections();
    shape->CalculateHints();
    lShape->CalculateMinMax(true);
    slot = lShape;
    return lShape;
}

/// A flat-coloured texture for the chunks (procedural, cached per 1/32 step of each channel).
/// IMPACT-003 (play test r5, 2026-11-11): a chunk took a 0.1 x 0.1 patch of the wall's texture at
/// fixed UVs, and on a facade atlas that patch can be a window or a shadowed seam: a black block the
/// size of a football flew past the camera. The model's average colour is what the wall reads as.
Texture* ChunkTexture(PackedColor color)
{
    // r8: the average of a pale facade is near white and the blocks flew as white diamonds in the sun.
    // Broken masonry is mid-toned and darker than the face (as ImpactDebris::MakeBurst holds the chips).
    {
        const float cr = color.R8() / 255.0f, cg = color.G8() / 255.0f, cb = color.B8() / 255.0f;
        const float luma = 0.2126f * cr + 0.7152f * cg + 0.0722f * cb;
        const float k = luma > 1e-3f ? std::clamp(luma * 0.7f, 0.16f, 0.34f) / luma : 1.0f;
        color = PackedColor(Color(std::min(cr * k, 0.75f), std::min(cg * k, 0.75f), std::min(cb * k, 0.75f), 1.0f));
    }
    const int r = color.R8() >> 3, g = color.G8() >> 3, b = color.B8() >> 3;
    static auto& cache = *new std::unordered_map<int, Ref<Texture>>;
    Ref<Texture>& slot = cache[(r << 10) | (g << 5) | b];
    if (!slot)
    {
        char name[96];
        std::snprintf(name, sizeof(name), "#(argb,8,8,3)color(%.3f,%.3f,%.3f,1)", (r * 8 + 4) / 255.0f,
                      (g * 8 + 4) / 255.0f, (b * 8 + 4) / 255.0f);
        slot = GlobLoadTexture(name);
    }
    return slot;
}

/// FRACTURE-001: the flat colour of a chunk's front, the wall's own face: its average colour, kept
/// off white (a pale facade's average burns out in the sun) and off black.
Texture* ChunkFaceTexture(PackedColor color)
{
    const float cr = color.R8() / 255.0f, cg = color.G8() / 255.0f, cb = color.B8() / 255.0f;
    const float luma = 0.2126f * cr + 0.7152f * cg + 0.0722f * cb;
    const float k = luma > 1e-3f ? std::clamp(luma, 0.3f, 0.58f) / luma : 1.0f;
    const int r = int(std::min(cr * k, 0.85f) * 255.0f) >> 3, g = int(std::min(cg * k, 0.85f) * 255.0f) >> 3,
              b = int(std::min(cb * k, 0.85f) * 255.0f) >> 3;
    static auto& cache = *new std::unordered_map<int, Ref<Texture>>;
    Ref<Texture>& slot = cache[(r << 10) | (g << 5) | b];
    if (!slot)
    {
        char name[96];
        std::snprintf(name, sizeof(name), "#(argb,8,8,3)color(%.3f,%.3f,%.3f,1)", (r * 8 + 4) / 255.0f,
                      (g * 8 + 4) / 255.0f, (b * 8 + 4) / 255.0f);
        slot = GlobLoadTexture(name);
    }
    return slot;
}

/// How chunks leave the wall.
struct ChunkThrow
{
    /// the share that comes back out of the face the round struck; the rest goes in with the blast
    float backShare = 0.3f;
    /// m/s: the slowest and the fastest, and how far they scatter sideways
    float slow = 4.0f, fast = 14.0f, scatter = 8.0f;
    /// the pieces start as they sat in the wall (front to the face), not tumbled
    bool seated = false;
};

/// `count` chunks of up to `maxHalf` m (half-extent) out of a hole of `radius` m: pieces of the wall
/// with `color` on their front and the break's colour behind (FRACTURE-001).
void ThrowChunks(Object* building, Vector3Par worldPos, Vector3Par worldDir, float radius, PackedColor color,
                 uint32_t seed, int count, float maxHalf, const ChunkThrow& how = ChunkThrow())
{
    auto& world = Physics::EnsurePhysicsWorld();
    if (!world.Create() || count <= 0) return;
    Texture* face = ChunkFaceTexture(color);
    Texture* inside = ChunkTexture(color);
    // the house the chunks land in and bounce off
    static auto& statics = *new std::unordered_map<const Object*, Physics::BodyId>;
    if (!statics.count(building)) statics[building] = world.RegisterStatic(building->GetShape(), building->WorldTransform());
    const float now = Glob.time.toFloat();
    // the oldest go first when the budget is spent
    while (int(s_chunks.size()) + count > s_settings.maxLiveChunks && !s_chunks.empty())
    {
        world.Remove(s_chunks.front().body);
        s_chunks.erase(s_chunks.begin());
    }
    Vector3 dir = worldDir;
    if (dir.SquareSize() < 1e-6f) dir = Vector3(0, 0, 1);
    dir.Normalize();
    for (int i = 0; i < count; ++i)
    {
        const float r1 = Hash01(seed, 300 + i), r2 = Hash01(seed, 400 + i), r3 = Hash01(seed, 500 + i);
        // a power law: a few big blocks among smaller ones
        const float big = std::pow(Hash01(seed, 1400 + i), 2.0f);
        const float s = maxHalf * (0.4f + 0.6f * big);
        // a slab: as wide as it is high, give or take, and a third to a half as thick
        const Vector3 half(s * (0.75f + 0.5f * r1), s * (0.75f + 0.5f * r2), s * (0.3f + 0.25f * r3));
        const int variant = int(Hash01(seed, 1500 + i) * ChunkVariants) % ChunkVariants;
        const ChunkOutline outline = ChunkShape(variant);
        std::array<Vector3, 2 * ChunkMaxCorners + 1> pts;
        int points = 0;
        const auto scaled = [&](Vector3Par t) { return Vector3(t.X() * half.X(), t.Y() * half.Y(), t.Z() * half.Z()); };
        for (int k = 0; k < outline.corners; ++k)
        {
            pts[size_t(points++)] = scaled(outline.front[k]);
            pts[size_t(points++)] = scaled(outline.back[k]);
        }
        pts[size_t(points++)] = scaled(outline.ridge);
        Physics::ConvexPiece piece;
        piece.points = pts.data();
        piece.count = points;
        // most of the wall goes in with the blast, some spalls back towards the shooter
        const bool back = Hash01(seed, 600 + i) < how.backShare;
        const Vector3 out = back ? -dir : dir;
        Vector3 spray(Hash01(seed, 700 + i) - 0.5f, Hash01(seed, 800 + i) * 0.6f, Hash01(seed, 900 + i) - 0.5f);
        // the big blocks leave slower
        Vector3 v = out * ((how.slow + (how.fast - how.slow) * Hash01(seed, 1000 + i)) * (1.1f - 0.5f * big)) + spray * how.scatter;
        Matrix4 frame(MIdentity);
        if (how.seated)
        {
            // its front to the face it came off, turned about that as it happened to sit
            Matrix3 seat;
            seat.SetDirectionAndUp(out, std::fabs(out.Y()) > 0.95f ? Vector3(1, 0, 0) : Vector3(0, 1, 0));
            frame.SetOrientation(seat * Matrix3(MRotationZ, TwoPi * r1));
        }
        else
            frame.SetOrientation(Matrix3(MRotationX, TwoPi * r1) * Matrix3(MRotationY, TwoPi * r2));
        const Vector3 jitter(Hash01(seed, 1100 + i) - 0.5f, Hash01(seed, 1200 + i) - 0.5f, Hash01(seed, 1300 + i) - 0.5f);
        frame.SetPosition(worldPos + out * (how.seated ? half.Z() + 0.03f : 0.35f) + jitter * radius);
        Physics::ArticulatedInitialMotion motion;
        motion.linear = v;
        motion.angular = Vector3(r1 - 0.5f, r2 - 0.5f, r3 - 0.5f) * (how.seated ? 9.0f : 20.0f);
        // brick and plaster; the slab holds about half of its bounding box
        const float mass = 2000.0f * 8.0f * half.X() * half.Y() * half.Z() * 0.5f;
        const Physics::BodyId body = world.SpawnArticulatedPiece(piece, frame, std::max(mass, 0.2f), motion);
        if (!body.IsValid()) continue;
        s_chunks.push_back({body, half, ChunkMesh(face, inside, variant), now});
    }
}

// IMPACT-001: how much sustained fire each 0.35 m patch of a wall has taken (model space, so a
// building's patches stay put). Every client runs it from its own rounds, like the breaches.
struct WearKey
{
    const Object* object;
    int x, y, z;
    bool operator==(const WearKey& o) const { return object == o.object && x == o.x && y == o.y && z == o.z; }
};
struct WearHash
{
    size_t operator()(const WearKey& k) const
    {
        return std::hash<const void*>()(k.object) ^ (size_t(uint32_t(k.x) * 73856093u) ^ size_t(uint32_t(k.y) * 19349663u) ^
                                                     size_t(uint32_t(k.z) * 83492791u));
    }
};
std::unordered_map<WearKey, float, WearHash>& s_wear = *new std::unordered_map<WearKey, float, WearHash>;
int s_wornHoles = 0;

/// The face's colour as sRGB 0..1 (the texture's average when the load computed one).
void SurfaceColour(Texture* surface, float out[3])
{
    out[0] = 0.55f; out[1] = 0.52f; out[2] = 0.47f;
    if (!surface) return;
    const Color c = surface->GetColor();
    if (std::isfinite(c.R()) && c.R() + c.G() + c.B() > 0.01f)
    {
        out[0] = std::clamp(c.R(), 0.0f, 1.0f);
        out[1] = std::clamp(c.G(), 0.0f, 1.0f);
        out[2] = std::clamp(c.B(), 0.0f, 1.0f);
    }
}

const char* SurfaceName(Texture* surface)
{
    return surface ? surface->Name() : "";
}

// BREAK-MAT-1: which face a round meets, per 0.35 m patch of a model and flight octant, so machine-gun fire does
// not walk every face of the finest LOD for every round. Forgotten with the model (a breach swaps it) and on Reset.
struct FaceKey
{
    const void* shape;
    int x, y, z, d;
    bool operator==(const FaceKey& o) const { return shape == o.shape && x == o.x && y == o.y && z == o.z && d == o.d; }
};
struct FaceKeyHash
{
    size_t operator()(const FaceKey& k) const
    {
        return std::hash<const void*>()(k.shape) ^ (size_t(uint32_t(k.x) * 73856093u) ^ size_t(uint32_t(k.y) * 19349663u) ^
                                                    size_t(uint32_t(k.z) * 83492791u) ^ size_t(uint32_t(k.d) * 2654435761u));
    }
};
struct FaceCached
{
    bool found;
    Texture* texture;
    float u, v;
};
std::unordered_map<FaceKey, FaceCached, FaceKeyHash>& s_faces = *new std::unordered_map<FaceKey, FaceCached, FaceKeyHash>;

/// The material where a round meets `object` (world position, flight direction): the visible face along the
/// flight (from `back` m before the point to `ahead` m past it) through StructureMaterial's chain; `fallback`
/// (the fire geometry's texture) when no face lies on the line.
StructureMaterial::Info MaterialAt(const Object* object, Vector3Par worldPos, Vector3Par worldDir, Texture* fallback,
                                   bool wallsOnly, float back, float ahead)
{
    const LODShapeWithShadow* shape = object->GetShape();
    const Shape* lod0 = shape ? shape->Level(0) : nullptr;
    Vector3 dir = object->WorldInvTransform().Rotate(worldDir);
    if (!lod0 || dir.SquareSize() < 1e-8f) return StructureMaterial::ResolveFace(object, fallback);
    dir.Normalize();
    const Vector3 m = object->WorldInvTransform().FastTransform(worldPos);
    constexpr float cell = 0.35f;
    const FaceKey key{lod0, int(std::floor(m.X() / cell)), int(std::floor(m.Y() / cell)), int(std::floor(m.Z() / cell)),
                      (dir.X() >= 0 ? 1 : 0) | (dir.Y() >= 0 ? 2 : 0) | (dir.Z() >= 0 ? 4 : 0) | (wallsOnly ? 8 : 0)};
    FaceCached found{};
    if (auto it = s_faces.find(key); it != s_faces.end())
        found = it->second;
    else
    {
        const FaceHit hit = FirstFace(*lod0, m - dir * back, dir, back + ahead, wallsOnly);
        found = {hit.found, hit.texture, hit.u, hit.v};
        if (s_faces.size() > 16384) s_faces.clear();
        s_faces.emplace(key, found);
    }
    if (!found.found || !found.texture) return StructureMaterial::ResolveFace(object, fallback);
    return StructureMaterial::ResolveFace(object, found.texture, found.u, found.v);
}
} // namespace

int g_breachedCount = 0;
Settings& Get() { return s_settings; }

bool PassesThroughHole(const Object* building, Vector3Par bModel, Vector3Par eModel)
{
    if (g_breachedCount == 0) return false;
    const auto it = s_breached.find(building);
    if (it == s_breached.end()) return false;
    for (const Hole& h : it->second.openings)
    {
        // both ends of the stretch inside the wall lie in the tunnel: within the open radius of
        // the hole's axis and within a wall's thickness of its centre along it
        auto inTunnel = [&](Vector3Par p)
        {
            const Vector3 d = p - h.centre;
            const float along = d.DotProduct(h.axis);
            if (std::abs(along) > 1.5f) return false;
            const float open = h.radius * 0.9f;
            return (d - h.axis * along).SquareSize() < open * open;
        };
        if (inTunnel(bModel) && inTunnel(eModel))
        {
            static int s_logged = 0;
            if (s_logged < 40)
            {
                ++s_logged;
                LOG_INFO(World, "Breach: a line passes through a hole in {} (model [{:.2f},{:.2f},{:.2f}])",
                         building->GetShape() ? building->GetShape()->Name() : "?", bModel.X(), bModel.Y(), bModel.Z());
            }
            return true;
        }
    }
    return false;
}

float HoleRadius(float indirectHit)
{
    if (!std::isfinite(indirectHit) || indirectHit <= 0) return 0;
    return std::clamp(0.75f * std::cbrt(indirectHit / 150.0f), 0.3f, 2.4f);
}

float CapBlastDamage(const Object* building, float before, float after)
{
    if (!s_settings.enabled || !building || after <= before || !building->Static()) return after;
    if (building->GetDestructType() != DestructBuilding) return after;
    const auto found = s_breached.find(building);
    if (found != s_breached.end() && found->second.holes >= s_settings.maxHolesPerBuilding) return after;
    struct Blast { float time; float start; };
    static auto& blasts = *new std::unordered_map<const Object*, Blast>;
    const float now = Glob.time.toFloat();
    Blast& b = blasts[building];
    if (now - b.time > 0.5f || now < b.time) b.start = before; // a new blast
    b.time = now;
    return std::min(after, b.start + 0.12f);
}

float StructureDamageShare(const Object* building, float indirectHit, bool explosive)
{
    if (!s_settings.enabled || !explosive || indirectHit < 40.0f || !building || !building->Static() ||
        building->IsDestroyed())
        return 1.0f;
    const DestructType destruct = building->GetDestructType();
    if (destruct != DestructBuilding) return 1.0f;
    const auto found = s_breached.find(const_cast<Object*>(building));
    if (found != s_breached.end() && found->second.holes >= s_settings.maxHolesPerBuilding) return 1.0f;
    // a fifth: a house takes a few rockets (a hole each) before it comes down
    return 0.2f;
}

bool Breach(Object* building, Vector3Par worldPos, Vector3Par worldDir, float indirectHit, float indirectHitRange,
            float radiusOverride, bool* refusedByMaterial)
{
    if (refusedByMaterial) *refusedByMaterial = false;
    if (!s_settings.enabled || !building || !building->Static() || building->IsDestroyed()) return false;
    if (BreakablePillar::Any() && BreakablePillar::IsPillar(building)) return false; // BreakablePillar::Blast has it
    const DestructType destruct = building->GetDestructType();
    if (destruct != DestructBuilding && destruct != DestructNo) return false;
    LODShapeWithShadow* shape = building->GetShape();
    if (!shape || shape->DeferredVisualRendering() || shape->BoundingSphere() < 2.0f) return false;
    const bool worn = radiusOverride > 0.0f;
    const float radius = worn ? std::clamp(radiusOverride, 0.08f, 0.6f) : HoleRadius(indirectHit);
    if (radius <= 0) return false;
    if (worn && !s_breached.count(building) && int(s_breached.size()) >= 256) return false; // a battle's worth
    // BREAK-MAT-1: the wall's material decides whether it opens at all. A blast opens masonry, wood and sheet
    // metal (owner, 2026-11-30: "Explosionen duerfen Blech immer aufreissen"); a worn hole was already decided by
    // the round (ImpactOn: masonry and wood wear, metal tears only under a heavy enough round). Solid steel,
    // armour, sandbags, earth, glass and "none" keep their marks, soot and sparks (BlastImpact).
    StructureMaterial::Info material;
    const bool haveMaterial = StructureMaterial::Enabled();
    if (haveMaterial)
    {
        // the round's flight line from 1.5 m before the point, as the cut below finds its wall face
        material = MaterialAt(building, worldPos, worldDir, nullptr, true, 1.5f, 4.5f);
        const bool opens = worn ? (StructureMaterial::Fracturable(material.cls) || StructureMaterial::IsMetal(material.cls))
                                : StructureMaterial::BlastOpens(material.cls);
        if (StructureMaterial::Trace())
            LOG_INFO(World, "FRACTURE breach {} at [{:.1f},{:.1f},{:.1f}]: {} ({}{}) -> {}", shape->Name(), worldPos.X(),
                     worldPos.Y(), worldPos.Z(), StructureMaterial::ClassName(material.cls),
                     StructureMaterial::SourceName(material.source), material.sure ? "" : ", unsure",
                     opens ? (worn ? "worn hole" : "hole") : "refused");
        if (!opens)
        {
            if (refusedByMaterial) *refusedByMaterial = true;
            return false;
        }
    }
    BreachState& state = s_breached[building];
    if (!worn && state.holes >= s_settings.maxHolesPerBuilding) return false;
    if (worn && state.wearHoles >= s_settings.maxWearHolesPerBuilding) return false;

    // The building's own copy of its model, a fresh one for every hole: the renderer keeps the
    // mesh it uploaded for a model, so cutting the same copy again changed nothing on screen --
    // the second and third holes were in the model and in the collision, but not drawn (owner,
    // 2026-10-19: "only one tiny hole before the entire building collapsed")
    Ref<LODShapeWithShadow> clone = new LODShapeWithShadow(*shape);
    for (int level = 0; level < shape->NLevels(); ++level)
        if (shape->Level(level) && clone->Level(level))
            clone->Level(level)->CopyProxiesFrom(*shape->Level(level));
    {
        const LODShapeWithShadow* named = state.original ? state.original.GetRef() : shape;
        clone->SetName((RString(named->Name()) + "#breach").Data());
    }
    const Matrix4 toModel = building->WorldInvTransform();
    Vector3 centre = toModel.FastTransform(worldPos);
    Vector3 dirModel = toModel.Rotate(worldDir);
    if (dirModel.SquareSize() < 1e-8f) return false;
    dirModel.Normalize();
    const uint32_t seed = uint32_t(int32_t(std::floor(worldPos.X() * 16.0f))) * 73856093u ^
                          uint32_t(int32_t(std::floor(worldPos.Y() * 16.0f))) * 19349663u ^
                          uint32_t(int32_t(std::floor(worldPos.Z() * 16.0f))) * 83492791u;
    int cut = 0;
    Texture* wallTexture = nullptr;
    Vector3 wallNormal = dirModel;
    // The round's flight line through the model, to the first wall face it meets: the point the
    // engine reports is not always on the wall -- a rocket's explosion is pulled back along its
    // flight first (2 m before the garage wall in the owner's session, 2026-10-19: every LAW "no
    // wall face to cut" while the house took the damage and collapsed).
    if (Shape* finest = clone->Level(0))
    {
        const Vector3 from = centre - dirModel * 1.5f;
        const FaceHit wall = FirstFace(*finest, from, dirModel, 6.0f, true);
        if (wall.found) centre = from + dirModel * wall.t;
    }
    // A hit near the end of a wall lands on the corner or trim, where no wall face holds the hole
    // (three of the owner's LAW hits on 2026-10-19: "no wall face to cut"). Try again with the
    // centre moved along the wall towards the middle of the building.
    Vector3 inward(-centre.X(), 0.0f, -centre.Z());
    inward -= dirModel * inward.DotProduct(dirModel);
    inward[1] = 0.0f;
    const bool canNudge = inward.SquareSize() > 1e-4f;
    if (canNudge) inward.Normalize();
    const float nudges[] = {0.0f, 0.6f, 1.2f};
    const Vector3 hitCentre = centre;
    for (float nudge : nudges)
    {
        if (nudge > 0.0f && !canNudge) break;
        centre = hitCentre + inward * nudge;
        for (int level = 0; level < clone->NLevels(); ++level)
        {
            if (clone->Resolution(level) >= 900.0f) continue; // geometry, memory, shadow volumes...
            Shape* lod = clone->Level(level);
            if (lod) cut += BreachLevel(*lod, centre, dirModel, radius, seed, wallTexture, wallNormal);
        }
        if (cut > 0) break;
    }
    if (cut == 0)
    {
        LOG_INFO(World, "Breach: {} at [{:.1f},{:.1f},{:.1f}]: no wall face to cut", shape->Name(), worldPos.X(),
                 worldPos.Y(), worldPos.Z());
        if (!state.clone) s_breached.erase(building);
        return false;
    }
    clone->CalculateMinMax(true);
    if (!state.original)
    {
        state.original = shape;
        state.object = building;
    }
    state.clone = clone;
    // hand the building back to the renderer with its new model
    if (GEngine) GEngine->SceneObjectRemoved(building);
    building->SetShape(clone);
    if (GEngine) GEngine->SceneObjectCreated(building);
    if (worn) { ++state.wearHoles; ++s_wornHoles; }
    else ++state.holes;
    {
        const auto outline = HoleOutline(radius, seed);
        Vector3 axis = wallNormal;
        if (axis.SquareSize() < 1e-8f) axis = dirModel;
        axis.Normalize();
        state.openings.push_back({centre, axis, *std::min_element(outline.begin(), outline.end())});
    }
    g_breachedCount = int(s_breached.size());

    // the wall's colour for the chunks and the dust: the model's average texture colour
    // (the model's average texture colour when the load computed one; an unset colour reads as
    // white, which made the chunks white cubes)
    const Shape* lod0 = clone->Level(0);
    PackedColor color = lod0 ? lod0->GetColor() : PackedColor(0, 0, 0, 0);
    const int lum = color.R8() + color.G8() + color.B8();
    if (lum < 30 || lum > 600)
        color = PackedColor(Color(0.36f, 0.34f, 0.31f, 1.0f));
    // IMPACT-001: with the GPU debris drawing the fine spall, Box3D carries only the blocks a body
    // could trip over -- fewer bodies, cheaper in a fight; without it, the 2001 count of chunks.
    const bool gpuDebris = ImpactDebris::Consumed();
    if (s_settings.debris)
    {
        int count = std::clamp(int(10 + 14 * radius), 8, 30);
        float maxHalf = 0.18f;
        if (gpuDebris)
        {
            // FRACTURE-001: what a hole leaves is the wall that was in it, in pieces a hand's breadth
            // to a forearm across, not two pebbles
            count = worn ? 6 + int(Hash01(seed, 77) * 4.0f) : std::clamp(int(10 + 10 * radius), 10, 26);
            maxHalf = worn ? 0.11f : std::clamp(0.16f + 0.1f * radius, 0.16f, 0.36f);
        }
        // BREAK-MAT-1: torn sheet metal throws no masonry slabs (its sparks are the GPU burst's)
        if (!haveMaterial || !StructureMaterial::IsMetal(material.cls))
            ThrowChunks(building, worldPos, worldDir, radius, color, seed, count, maxHalf);
    }
    if (gpuDebris)
    {
        Vector3 fly = worldDir;
        if (fly.SquareSize() < 1e-8f) fly = Vector3(0, 0, 1);
        fly.Normalize();
        Vector3 wn = building->WorldTransform().Rotate(wallNormal);
        if (wn.SquareSize() < 1e-8f) wn = -fly;
        wn.Normalize();
        if (wn.DotProduct(fly) > 0.0f) wn = -wn;
        // IMPACT-002: the rubble is the wall, not the face the hole was cut from: a hole through a window
        // threw a shower of glass-coloured paper shards (first look, 2026-11-11). The model's average colour
        // (as the dust takes it); a window or metal face counts as masonry behind it.
        float srgb[3] = {color.R8() / 255.0f, color.G8() / 255.0f, color.B8() / 255.0f};
        ImpactDebris::Material debrisMaterial = ImpactDebris::ClassifySurface(SurfaceName(wallTexture));
        if (haveMaterial)
        {
            // BREAK-MAT-1: the rubble is the wall's material -- metal throws metal (sparks, no chips), no longer
            // masonry; the table's dust colour where it has one
            debrisMaterial = StructureMaterial::ToImpact(material.cls);
            if (material.hasDust)
                for (int i = 0; i < 3; ++i) srgb[i] = material.dustRgb[i];
        }
        else if (debrisMaterial == ImpactDebris::Material::Glass || debrisMaterial == ImpactDebris::Material::Metal)
            debrisMaterial = ImpactDebris::Material::Masonry;
        const Camera* camera = GScene ? GScene->GetCamera() : nullptr;
        const float distance = camera ? camera->Position().Distance(worldPos) : 0.0f;
        ImpactDebris::Round round;
        round.explosive = !worn;
        round.indirectHit = worn ? 0.0f : indirectHit;
        round.indirectHitRange = indirectHitRange;
        round.hit = worn ? 15.0f : indirectHit;
        ImpactDebris::Burst out;
        if (ImpactDebris::MakeBurst(round, debrisMaterial, worldPos, wn, fly, srgb, distance, out))
        {
            out.jitter = radius * 0.8f;
            // the hole's own rubble: thrown out of the room side as well as back at the shooter
            ImpactDebris::Report(out);
            if (!worn)
            {
                ImpactDebris::Burst inner = out;
                inner.normal = -wn;
                inner.pos = worldPos + fly * 0.3f;
                inner.pieces = std::round(out.pieces * 0.7f);
                ImpactDebris::Report(inner);
            }
        }
    }
    // DUST-001 (r8): with the GPU dust bush the smoke volume is left out -- at 6 to 12 m it washed the
    // whole view grey for a second and hid the breach it belongs to.
    if (FireVolumesEnabled() && !gpuDebris)
    {
        const float dust[4] = {std::max(0.18f, color.R8() / 255.0f * 0.7f), std::max(0.17f, color.G8() / 255.0f * 0.7f),
                               std::max(0.16f, color.B8() / 255.0f * 0.7f), 0.7f};
        // a short puff of pale masonry dust, not a smoke column
        SpawnFireVolume(worldPos - worldDir * 0.5f, 0.5f + 0.6f * radius, 0.6f, 0.8f, FireKindSmoke, dust);
    }
    LOG_INFO(World, "Breach: {} {}hole {} at [{:.1f},{:.1f},{:.1f}] radius {:.2f} m, {} faces cut, {} chunks live",
             shape->Name(), worn ? "worn " : "", worn ? state.wearHoles : state.holes, worldPos.X(), worldPos.Y(), worldPos.Z(), radius, cut, s_chunks.size());
    return true;
}

namespace
{
/// The crater left on the face: a quad of the wall's colour atlas, `r` m across.
void AddMark(Vector3Par worldPos, Vector3Par n, float r, const Color& wall, uint32_t seed)
{
    LODShapeWithShadow* markMesh = MarkMesh(MarkTexture(wall), int(Hash01(seed, 3) * 4.0f) & 3);
    if (!markMesh) return;
    Vector3 ref = std::fabs(n.Y()) < 0.9f ? Vector3(0, 1, 0) : Vector3(1, 0, 0);
    Vector3 a = ref.CrossProduct(n);
    a.Normalize();
    Vector3 b = n.CrossProduct(a);
    const float turn = TwoPi * Hash01(seed, 2);
    const Vector3 aside = (a * std::cos(turn) + b * std::sin(turn)) * r;
    const Vector3 up = (b * std::cos(turn) - a * std::sin(turn)) * r;
    Mark m{worldPos + n * 0.004f, aside, up, n, 0, markMesh};
    if (s_marks.size() < MaxMarks) s_marks.push_back(m);
    else { s_marks[s_markHead] = m; s_markHead = (s_markHead + 1) % MaxMarks; }
}

uint32_t ImpactSeed(Vector3Par p)
{
    return uint32_t(int32_t(std::floor(p.X() * 64.0f))) * 73856093u ^ uint32_t(int32_t(std::floor(p.Y() * 64.0f))) * 19349663u ^
           uint32_t(int32_t(std::floor(p.Z() * 64.0f))) * 83492791u;
}

/// Billboard dust out of the hole: `puffs` of them, bigger for a harder hit.
void DustPuffs(Vector3Par worldPos, Vector3Par n, Vector3Par bounce, const Color& wall, float puffs, float scale)
{
    static LODShapeWithShadow* puff = Shapes.New(GetShapeName("cl_basic"), false, false);
    if (!puff) return;
    // IMPACT-002: the dust of a pale facade came out as opaque white balls (first look, 2026-11-11). Masonry
    // dust is mid-toned and thin: the wall's hue at a held brightness, mostly see-through, growing as it thins.
    // IMPACT-003 (r5/r6): a blast's wall colour can come in unset (black), and the puff flew past the camera
    // as an opaque black ball: an unknown wall's dust is the mid grey-brown of masonry.
    const float luma0 = 0.2126f * wall.R() + 0.7152f * wall.G() + 0.0722f * wall.B();
    const Color base = luma0 < 0.05f ? Color(0.45f, 0.42f, 0.38f, 1.0f) : wall;
    const float luma = 0.2126f * base.R() + 0.7152f * base.G() + 0.0722f * base.B();
    const float k = std::clamp(luma, 0.3f, 0.55f) / luma;
    const Color dust(std::min(base.R() * k, 0.8f), std::min(base.G() * k, 0.8f), std::min(base.B() * k, 0.8f), 0.3f);
    const int count = std::clamp(int(std::lround(puffs)), 0, 10);
    for (int i = 0; i < count; ++i)
    {
        // a jet out of the hole first, then the drifting cloud
        const float jet = i == 0 ? 2.0f : 1.0f;
        const Vector3 vel = n * ((1.2f + 1.6f * GRandGen.RandomValue()) * jet) + bounce * 0.6f +
                            Vector3(GRandGen.RandomValue() - 0.5f, GRandGen.RandomValue() * 0.4f, GRandGen.RandomValue() - 0.5f);
        ImpactParticle(puff, (1.4f + 1.2f * GRandGen.RandomValue()) * std::sqrt(scale), worldPos + n * 0.05f, vel, 0.6f, 0.08f,
                       (0.05f + 0.04f * GRandGen.RandomValue()) * scale, (0.55f + 0.45f * GRandGen.RandomValue()) * scale, dust,
                       true);
    }
}

/// IMPACT-001: sustained fire wears through a wall. Adds `energy` to the 0.35 m patch the round hit
/// and opens a small hole once the patch has taken `threshold`. Returns how far worn the patch was
/// before this round, 0 untouched .. 1 about to open (IMPACT-004: the craters grow with it).
float WearWall(Object* object, Vector3Par worldPos, Vector3Par fly, float energy, float threshold, float holeRadius)
{
    if (!s_settings.wallWear || threshold <= 0.0f || holeRadius <= 0.0f || energy <= 0.0f) return 0.0f;
    static const bool off = [] { const char* v = std::getenv("POSEIDON_WALL_WEAR"); return v && v[0] == '0'; }();
    if (off) return 0.0f;
    if (object->GetDestructType() != DestructBuilding && object->GetDestructType() != DestructNo) return 0.0f;
    LODShapeWithShadow* shape = object->GetShape();
    if (!shape || shape->BoundingSphere() < 2.0f || object->IsDestroyed()) return 0.0f;
    if (s_wear.size() > 16384) s_wear.clear(); // a very long fight forgets its oldest scars
    const Vector3 m = object->WorldInvTransform().FastTransform(worldPos);
    constexpr float cell = 0.35f;
    const WearKey key{object, int(std::floor(m.X() / cell)), int(std::floor(m.Y() / cell)), int(std::floor(m.Z() / cell))};
    float& worn = s_wear[key];
    const float before = std::clamp(worn / threshold, 0.0f, 1.0f);
    worn += energy;
    if (worn < threshold) return before;
    worn = 0.0f;
    // The hole opens where the patch was hit, its size a little larger for the heavy rounds.
    if (Breach(object, worldPos, fly, 0.0f, 0.0f, holeRadius))
        LOG_INFO(World, "Wall wear: {} worn through at [{:.1f},{:.1f},{:.1f}] ({:.2f} m)", shape->Name(), worldPos.X(),
                 worldPos.Y(), worldPos.Z(), holeRadius);
    return before;
}
} // namespace

namespace
{
void ImpactOn(Object* object, Vector3Par worldPos, Vector3Par normal, Vector3Par dir, float hit, Texture* surface, bool pillar,
              const char* ammo);
}

void BulletImpact(Object* object, Vector3Par worldPos, Vector3Par normal, Vector3Par dir, float hit, Texture* surface,
                  const char* ammo)
{
    // FRACTURE-002: a breakable pillar takes the round itself -- it knocks a block loose -- and says
    // where on the block it struck; the dust and the chips come from there
    if (BreakablePillar::Any() && BreakablePillar::IsPillar(object))
    {
        Vector3 fly = dir;
        if (fly.SquareSize() < 1e-8f || !GScene || !GLOB_WORLD) return;
        const float speed = fly.Size();
        fly.Normalize();
        ImpactDebris::Round round;
        round.hit = hit;
        round.speed = speed > 2.0f ? speed : 0.0f;
        const ImpactDebris::Impact model = ImpactDebris::ModelImpact(round, ImpactDebris::Material::Concrete);
        Vector3 at, face;
        if (!BreakablePillar::Bullet(object, worldPos, fly, int(model.tier), hit, ammo, at, face)) return;
        ImpactOn(object, at, face, dir, hit, nullptr, true, ammo);
        return;
    }
    ImpactOn(object, worldPos, normal, dir, hit, surface, false, ammo);
}

namespace
{
void ImpactOn(Object* object, Vector3Par worldPos, Vector3Par normal, Vector3Par dir, float hit, Texture* surface, bool pillar,
              const char* ammo)
{
    if (!s_settings.enabled || !object || !object->Static() || !GScene || !GLOB_WORLD) return;
    if (!std::isfinite(worldPos.X()) || !std::isfinite(worldPos.Y()) || !std::isfinite(worldPos.Z())) return;
    Vector3 fly = dir;
    if (fly.SquareSize() < 1e-8f) return;
    const float speed = fly.Size();
    fly.Normalize();
    Vector3 n = normal;
    if (!std::isfinite(n.X()) || n.SquareSize() < 1e-6f) n = -fly;
    n.Normalize();
    if (n.DotProduct(fly) > 0.0f) n = -n; // the side the round came from
    // the face's colour: the dust and chips are made of it
    float srgb[3];
    SurfaceColour(surface, srgb);
    if (pillar)
    {
        // the pale inside of the concrete
        srgb[0] = 0.60f; srgb[1] = 0.60f; srgb[2] = 0.59f;
    }
    const Color wall(srgb[0], srgb[1], srgb[2], 1.0f);
    const uint32_t seed = ImpactSeed(worldPos);
    // IMPACT-001: what this round does to this face. `dir` is the round's velocity at the shot sites
    // (Shots.cpp passes _speed); a unit vector means "speed unknown", taken as muzzle-fresh.
    // BREAK-MAT-1: the material of the face the round meets (the visible one, not the fire geometry's texture)
    StructureMaterial::Info structure;
    const bool haveMaterial = !pillar && StructureMaterial::Enabled();
    if (haveMaterial) structure = MaterialAt(object, worldPos, fly, surface, false, 0.6f, 0.6f);
    const ImpactDebris::Material material = pillar         ? ImpactDebris::Material::Concrete
                                            : haveMaterial ? StructureMaterial::ToImpact(structure.cls)
                                                           : ImpactDebris::ClassifySurface(SurfaceName(surface));
    ImpactDebris::Round round;
    round.hit = hit;
    round.speed = speed > 2.0f ? speed : 0.0f;
    const ImpactDebris::Impact model = ImpactDebris::ModelImpact(round, material);
    // what wears a hole: masonry and wood by their thresholds (ImpactDebris); metal only when the round really
    // gets through and tears it (StructureMaterial::BulletOnMetal: 12.7 mm and up into sheet metal, 30 mm into a
    // girder), else a dent or a bullet-sized puncture shown as a mark; sandbags, earth, glass, "none" never
    float wearThreshold = model.wearThreshold, wearRadius = model.wearHoleRadius, markScale = 1.0f;
    StructureMaterial::MetalOutcome metal;
    const bool isMetal = haveMaterial && StructureMaterial::IsMetal(structure.cls);
    if (isMetal)
    {
        metal = StructureMaterial::BulletOnMetal(structure.cls, ammo, hit);
        if (metal.hit == StructureMaterial::MetalHit::Tear)
        {
            wearThreshold = model.energy * float(metal.hitsToTear) * 0.999f;
            wearRadius = metal.holeRadius;
        }
        else
            wearThreshold = 0.0f;
        markScale = metal.hit == StructureMaterial::MetalHit::Dent ? 0.7f : 1.0f;
    }
    else if (haveMaterial && !StructureMaterial::Fracturable(structure.cls))
        wearThreshold = 0.0f;
    if (haveMaterial && StructureMaterial::Trace())
        LOG_INFO(World, "FRACTURE hit {} at [{:.1f},{:.1f},{:.1f}] ammo {} hit {:.1f}: {} ({}{}){}{}", 
                 object->GetShape() ? object->GetShape()->Name() : "?", worldPos.X(), worldPos.Y(), worldPos.Z(),
                 ammo ? ammo : "?", hit, StructureMaterial::ClassName(structure.cls),
                 StructureMaterial::SourceName(structure.source), structure.sure ? "" : ", unsure",
                 isMetal ? " -> " : "", isMetal ? StructureMaterial::MetalHitName(metal.hit) : "");
    // the mark: from a pistol's 2 cm to a heavy machine gun's 10-20 cm crater
    // IMPACT-004: a patch already hit breaks up further with every round -- the crater of a later
    // hit is up to twice as wide as the first one's, until the patch is worn through
    // (a pillar's blocks fall: no wear, and no mark that would be left hanging in the air)
    const float worn = pillar ? 0.0f : WearWall(object, worldPos, fly, model.energy, wearThreshold, wearRadius);
    const float r = model.markRadius * markScale * (0.8f + 0.45f * Hash01(seed, 1)) * (1.0f + worn);
    if (material != ImpactDebris::Material::Glass && !pillar) AddMark(worldPos, n, r, wall, seed);
    const Camera* camera = GScene->GetCamera();
    // FRACTURE-001 (owner, 2026-11-14: under a machine gun "fallen Wandstuecke realistisch raus"):
    // a round that knocks lumps out of a wall knocks out a piece of the wall itself -- a slab with
    // the wall's face on it, a body that tumbles down the facade and lies at its foot. One for a
    // rifle now and then, one or two for a machine gun, two or three and larger for a heavy one.
    if (!pillar && s_settings.debris && (!haveMaterial || StructureMaterial::Fracturable(structure.cls)) &&
        model.lumps >= 1.0f && model.tier >= ImpactDebris::Tier::Rifle &&
        model.tier <= ImpactDebris::Tier::Heavy && object->GetShape() && object->GetShape()->BoundingSphere() >= 2.0f &&
        !object->IsDestroyed() &&
        (object->GetDestructType() == DestructBuilding || object->GetDestructType() == DestructNo) &&
        (!camera || camera->Position().Distance(worldPos) < 90.0f))
    {
        int pieces = 0;
        if (model.tier == ImpactDebris::Tier::Rifle)
            pieces = Hash01(seed, 91) < 0.5f ? 1 : 0;
        else if (model.tier == ImpactDebris::Tier::FullPower)
            pieces = Hash01(seed, 91) < 0.35f ? 2 : 1;
        else
            pieces = 2 + int(Hash01(seed, 91) * 1.999f);
        if (pieces > 0)
        {
            const Shape* lod0 = object->GetShape()->Level(0);
            PackedColor colour = lod0 ? lod0->GetColor() : PackedColor(0, 0, 0, 0);
            const int lum = colour.R8() + colour.G8() + colour.B8();
            if (lum < 30 || lum > 600) colour = PackedColor(wall);
            ChunkThrow how;
            how.backShare = 1.0f;
            how.slow = 1.2f;
            how.fast = 3.6f;
            how.scatter = 1.6f;
            how.seated = true;
            // `dir` is the way the blast goes in; these come back out of the face
            ThrowChunks(object, worldPos, -n, model.markRadius, colour, seed ^ 0x9e3779b9u, pieces, model.lumpSize * 2.2f, how);
        }
    }
    if (!camera) return;
    const float distance = camera->Position().Distance(worldPos);
    if (distance > 300.0f) return;
    const Vector3 bounce = fly - n * (2.0f * fly.DotProduct(n)); // off the wall
    // the chips and the dust: GPU pieces and the GPU dust bush (DUST-001) when a renderer draws them,
    // else the billboard puffs and the 2001 billboard chips
    if (ImpactDebris::Consumed())
    {
        ImpactDebris::Burst out;
        if (ImpactDebris::MakeBurst(round, material, worldPos, n, fly, srgb, distance, out))
        {
            ImpactDebris::Report(out);
            // IMPACT-004: and the lumps that come out of the crater whole
            ImpactDebris::Burst lumps;
            if (ImpactDebris::MakeLumps(round, material, distance, out, lumps)) ImpactDebris::Report(lumps);
        }
        return;
    }
    if (distance > 250.0f) return;
    DustPuffs(worldPos, n, bounce, wall, model.dustPuffs, std::sqrt(std::max(model.markRadius / 0.035f, 0.5f)));
    static LODShapeWithShadow* puff = Shapes.New(GetShapeName("cl_basic"), false, false);
    if (!puff) return;
    const Color chip(wall.R() * 0.8f, wall.G() * 0.8f, wall.B() * 0.8f, 1.0f);
    const int chips = 4 + int(GRandGen.RandomValue() * 5.0f);
    for (int i = 0; i < chips; ++i)
    {
        Vector3 out = n * (0.6f + GRandGen.RandomValue()) + bounce * 0.5f +
                      Vector3(GRandGen.RandomValue() - 0.5f, GRandGen.RandomValue() - 0.3f, GRandGen.RandomValue() - 0.5f) * 1.2f;
        out.Normalize();
        ImpactParticle(puff, 0.6f + 0.6f * GRandGen.RandomValue(), worldPos + n * 0.02f,
                       out * (3.0f + 6.0f * GRandGen.RandomValue()), 2.5f, 0.002f,
                       0.012f + 0.02f * GRandGen.RandomValue(), 0.012f, chip, false);
    }
}
} // namespace

void BlastImpact(Object* object, Vector3Par worldPos, Vector3Par dir, float indirectHit, float indirectHitRange,
                 Texture* surface)
{
    if (!s_settings.enabled || !object || !object->Static() || !GScene || !GLOB_WORLD) return;
    if (BreakablePillar::Any() && BreakablePillar::IsPillar(object)) return; // BreakablePillar::Blast has it
    if (!std::isfinite(worldPos.X()) || !std::isfinite(worldPos.Y()) || !std::isfinite(worldPos.Z())) return;
    Vector3 fly = dir;
    if (fly.SquareSize() < 1e-8f) fly = Vector3(0, -1, 0);
    fly.Normalize();
    const Vector3 n = -fly; // no face normal at the explosion: the blast faces back along the flight
    float srgb[3];
    SurfaceColour(surface, srgb);
    if (!surface)
    {
        // the model's average colour, as the breaches take it
        const LODShapeWithShadow* shape = object->GetShape();
        const Shape* lod0 = shape ? shape->Level(0) : nullptr;
        const PackedColor c = lod0 ? lod0->GetColor() : PackedColor(0, 0, 0, 0);
        const int lum = c.R8() + c.G8() + c.B8();
        if (lum >= 30 && lum <= 600)
        {
            srgb[0] = c.R8() / 255.0f;
            srgb[1] = c.G8() / 255.0f;
            srgb[2] = c.B8() / 255.0f;
        }
    }
    const Color wall(srgb[0], srgb[1], srgb[2], 1.0f);
    const uint32_t seed = ImpactSeed(worldPos);
    // BREAK-MAT-1: the material of the face the blast meets
    StructureMaterial::Info structure;
    const bool haveMaterial = StructureMaterial::Enabled();
    if (haveMaterial) structure = MaterialAt(object, worldPos, fly, surface, false, 1.0f, 1.0f);
    const ImpactDebris::Material material =
        haveMaterial ? StructureMaterial::ToImpact(structure.cls) : ImpactDebris::ClassifySurface(SurfaceName(surface));
    ImpactDebris::Round round;
    round.explosive = true;
    round.indirectHit = indirectHit;
    round.indirectHitRange = indirectHitRange;
    round.hit = indirectHit;
    const ImpactDebris::Impact model = ImpactDebris::ModelImpact(round, material);
    // owner, 2026-11-30: "Explosionen duerfen Blech immer aufreissen" -- a grenade or a 20-40 mm HE round too
    // small to breach masonry still tears sheet metal (a small torn hole, counted with the worn ones)
    if (haveMaterial && structure.cls == StructureMaterial::Class::SheetMetal)
        Breach(object, worldPos, fly, indirectHit, indirectHitRange, StructureMaterial::SmallBlastTearRadius(indirectHit));
    if (haveMaterial && StructureMaterial::Trace())
        LOG_INFO(World, "FRACTURE blast {} at [{:.1f},{:.1f},{:.1f}] indirectHit {:.0f}: {} ({}{})",
                 object->GetShape() ? object->GetShape()->Name() : "?", worldPos.X(), worldPos.Y(), worldPos.Z(),
                 indirectHit, StructureMaterial::ClassName(structure.cls), StructureMaterial::SourceName(structure.source),
                 structure.sure ? "" : ", unsure");
    // a blast a material refused to breach (Collisions.cpp) has no crater of the big-blast tier: its scorch is
    // the size of the hole it did not make
    float markRadius = model.markRadius;
    if (markRadius < 0.01f) markRadius = HoleRadius(indirectHit) * 0.8f;
    AddMark(worldPos, n, markRadius * (0.85f + 0.3f * Hash01(seed, 1)), wall, seed);
    const Camera* camera = GScene->GetCamera();
    if (!camera) return;
    const float distance = camera->Position().Distance(worldPos);
    if (ImpactDebris::Consumed())
    {
        ImpactDebris::Burst out;
        if (ImpactDebris::MakeBurst(round, material, worldPos, n, fly, srgb, distance, out)) ImpactDebris::Report(out);
        return;
    }
    if (distance < 250.0f) DustPuffs(worldPos, n, n, wall, model.dustPuffs, 2.0f);
}

int BulletMarks() { return int(s_marks.size()); }
int WornHoles() { return s_wornHoles; }

void GroundImpact(Vector3Par worldPos, Vector3Par velocity, float hit)
{
    if (!s_settings.enabled || !GLandscape || !GScene || !ImpactDebris::Consumed()) return;
    if (!std::isfinite(worldPos.X()) || !std::isfinite(worldPos.Y()) || !std::isfinite(worldPos.Z())) return;
    const Camera* camera = GScene->GetCamera();
    if (!camera) return;
    const float distance = camera->Position().Distance(worldPos);
    if (distance > 200.0f) return; // a few centimetres of earth: nothing to see beyond
    Vector3 fly = velocity;
    const float speed = fly.Size();
    if (speed < 1e-3f) return;
    fly = fly / speed;
    float dX = 0.0f, dZ = 0.0f;
    GLandscape->SurfaceY(worldPos.X(), worldPos.Z(), &dX, &dZ);
    Vector3 n(-dX, 1.0f, -dZ);
    n.Normalize();
    const SurfaceInfo& surface = GLandscape->SurfaceAt(worldPos.X(), worldPos.Z());
    const ImpactDebris::Material material = ImpactDebris::ClassifyGround(surface._class.Data(), surface._name.Data());
    // the ground's colour: earth, sand, stone (the terrain's own texture colour is not at hand here)
    float srgb[3] = {0.36f, 0.29f, 0.21f};
    if (material == ImpactDebris::Material::Sand) { srgb[0] = 0.66f; srgb[1] = 0.58f; srgb[2] = 0.43f; }
    if (material == ImpactDebris::Material::Rock) { srgb[0] = 0.47f; srgb[1] = 0.46f; srgb[2] = 0.44f; }
    ImpactDebris::Round round;
    round.hit = hit;
    round.speed = speed;
    ImpactDebris::Burst out;
    if (!ImpactDebris::MakeBurst(round, material, worldPos, n, fly, srgb, distance, out)) return;
    // earth thrown up lies where it lands and is soon part of the ground again
    out.lifeScale = material == ImpactDebris::Material::Rock ? 0.6f : 0.25f;
    ImpactDebris::Report(out);
    ImpactDebris::Burst lumps;
    if (ImpactDebris::MakeLumps(round, material, distance, out, lumps)) ImpactDebris::Report(lumps);
}

void DrawMarks()
{
    if (s_marks.empty() || !GScene || !GScene->GetCamera()) return;
    const Vector3 eye = GScene->GetCamera()->Position();
    int used = 0;
    for (const Mark& m : s_marks)
    {
        if (eye.Distance2(m.pos) > Square(150.0f)) continue;
        LODShapeWithShadow* mesh = m.mesh;
        if (!mesh) continue;
        while (int(s_markObjects.size()) <= used) s_markObjects.push_back(new ObjectColored(mesh, -1));
        ObjectColored* obj = s_markObjects[size_t(used++)];
        obj->SetShape(mesh);
        Matrix3 orientation;
        orientation.SetDirectionAside(m.aside);
        orientation.SetDirectionUp(m.up);
        // IMPACT-004: scaled alike along all three, so that the dish's normals stay a dish's
        orientation.SetDirection(m.normal * m.aside.Size());
        obj->SetOrientation(orientation);
        obj->SetPosition(m.pos);
        GScene->ObjectForDrawing(obj);
    }
}

void DrawDebris()
{
    BreakablePillar::Draw();
    DrawMarks();
    if (s_chunks.empty() || !GScene) return;
    auto* world = Physics::GetPhysicsWorld();
    if (!world || !world->IsCreated()) return;
    const float now = Glob.time.toFloat();
    int used = 0;
    for (size_t i = 0; i < s_chunks.size();)
    {
        const Chunk& c = s_chunks[i];
        Physics::BodyMotion m;
        if (now - c.born > s_settings.chunkLifeSeconds || now < c.born - 1.0f || !world->GetBodyMotion(c.body, m))
        {
            world->Remove(c.body);
            s_chunks.erase(s_chunks.begin() + long(i));
            continue;
        }
        ObjectColored* obj = ChunkObject(used++);
        obj->SetShape(c.mesh ? c.mesh : Dev::ProbeBoxMesh());
        Matrix3 orientation;
        orientation.SetDirectionAside(m.axisX * c.half.X());
        orientation.SetDirectionUp(m.axisY * c.half.Y());
        orientation.SetDirection(m.axisZ * c.half.Z());
        obj->SetOrientation(orientation);
        obj->SetPosition(m.position);
        GScene->ObjectForDrawing(obj);
        ++i;
    }
}

void Reset()
{
    BreakablePillar::Reset();
    // (owner, 2026-10-19: "when i reset the map the holes are there") -- the houses keep their
    // objects across a restart, and with them the breached models: give each its original back.
    // Only while the world still holds the building too (the reference here is not the last).
    for (auto& [building, state] : s_breached)
    {
        Object* obj = state.object.GetRef();
        if (!obj || !state.original || obj->RefCounter() <= 1) continue;
        if (GEngine) GEngine->SceneObjectRemoved(obj);
        obj->SetShape(state.original);
        if (GEngine) GEngine->SceneObjectCreated(obj);
    }
    if (auto* world = Physics::GetPhysicsWorld())
        for (const Chunk& c : s_chunks) world->Remove(c.body);
    s_chunks.clear();
    s_breached.clear();
    s_wear.clear();
    s_faces.clear();
    s_wornHoles = 0;
    s_marks.clear();
    s_markHead = 0;
    g_breachedCount = 0;
}

int LiveChunks() { return int(s_chunks.size()); }
int BreachedBuildings() { return int(s_breached.size()); }
} // namespace Poseidon::BuildingBreach
