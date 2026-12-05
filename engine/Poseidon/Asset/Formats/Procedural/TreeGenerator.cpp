// SPDX-License-Identifier: GPL-3.0-or-later
//
// PTREE-001 -- see TreeGenerator.hpp for what this is and why it looks the way it does.
//
// Growth: a port of dgreenheck/ez-tree src/lib/tree.js (MIT, (c) 2024 Daniel Greenheck), the
// same port engine/WgpuRenderer/ProceduralTrees.cpp made for the 2026-10-13 runtime test, with
// its RNG now reproduced including JavaScript's signed shifts. Everything after the skeleton --
// metres, frames, collars, wind, outlines, cluster LODs, gameplay LODs -- is this engine's.

#include <Poseidon/Asset/Formats/Procedural/TreeGenerator.hpp>

#include <algorithm>
#include <array>
#include <cjson/cJSON.h>
#include <cmath>
#include <deque>
#include <numeric>

namespace Poseidon::Asset::Formats::Procedural
{
namespace
{
namespace Fmt = Poseidon::Asset::Formats;

constexpr float Pi = 3.14159265358979f;
constexpr float Tau = 6.28318530717959f;
constexpr float GoldenAngle = 2.39996322972865f;

using V3 = TreeVec3;
V3 operator+(V3 a, V3 b)
{
    return {a.x + b.x, a.y + b.y, a.z + b.z};
}
V3 operator-(V3 a, V3 b)
{
    return {a.x - b.x, a.y - b.y, a.z - b.z};
}
V3 operator*(V3 a, float s)
{
    return {a.x * s, a.y * s, a.z * s};
}
float Dot(V3 a, V3 b)
{
    return a.x * b.x + a.y * b.y + a.z * b.z;
}
V3 Cross(V3 a, V3 b)
{
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}
float Len(V3 a)
{
    return std::sqrt(Dot(a, a));
}
V3 Norm(V3 a, V3 fallback = {0.0f, 1.0f, 0.0f})
{
    const float l = Len(a);
    return l > 1e-12f ? a * (1.0f / l) : fallback;
}
V3 Lerp(V3 a, V3 b, float t)
{
    return a + (b - a) * t;
}

// three.js Quaternion / Euler (order XYZ), as ez-tree uses them
struct Quat
{
    float x = 0, y = 0, z = 0, w = 1;
};
struct Euler
{
    float x = 0, y = 0, z = 0;
};
Quat Mul(Quat a, Quat b)
{
    return {a.x * b.w + a.w * b.x + a.y * b.z - a.z * b.y, a.y * b.w + a.w * b.y + a.z * b.x - a.x * b.z,
            a.z * b.w + a.w * b.z + a.x * b.y - a.y * b.x, a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z};
}
Quat FromEuler(Euler e)
{
    const float c1 = std::cos(e.x / 2), c2 = std::cos(e.y / 2), c3 = std::cos(e.z / 2);
    const float s1 = std::sin(e.x / 2), s2 = std::sin(e.y / 2), s3 = std::sin(e.z / 2);
    return {s1 * c2 * c3 + c1 * s2 * s3, c1 * s2 * c3 - s1 * c2 * s3, c1 * c2 * s3 + s1 * s2 * c3,
            c1 * c2 * c3 - s1 * s2 * s3};
}
Euler ToEuler(Quat q)
{
    const float m11 = 1 - 2 * (q.y * q.y + q.z * q.z), m12 = 2 * (q.x * q.y - q.w * q.z);
    const float m13 = 2 * (q.x * q.z + q.w * q.y);
    const float m22 = 1 - 2 * (q.x * q.x + q.z * q.z), m23 = 2 * (q.y * q.z - q.w * q.x);
    const float m32 = 2 * (q.y * q.z + q.w * q.x), m33 = 1 - 2 * (q.x * q.x + q.y * q.y);
    Euler e;
    e.y = std::asin(std::clamp(m13, -1.0f, 1.0f));
    if (std::fabs(m13) < 0.9999999f)
    {
        e.x = std::atan2(-m23, m33);
        e.z = std::atan2(-m12, m11);
    }
    else
    {
        e.x = std::atan2(m32, m22);
        e.z = 0;
    }
    return e;
}
Quat AxisAngle(V3 axis, float a)
{
    const float s = std::sin(a / 2);
    return {axis.x * s, axis.y * s, axis.z * s, std::cos(a / 2)};
}
V3 Rotate(V3 v, Quat q)
{
    const V3 u{q.x, q.y, q.z};
    const V3 t = Cross(u, v) * 2.0f;
    return v + t * q.w + Cross(u, t);
}
Quat Slerp(Quat a, Quat b, float t)
{
    float c = a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w;
    if (c < 0)
    {
        b = {-b.x, -b.y, -b.z, -b.w};
        c = -c;
    }
    if (c >= 1.0f)
        return a;
    const float s2 = 1 - c * c;
    if (s2 <= 1e-12f)
    {
        const float s = 1 - t;
        Quat r{s * a.x + t * b.x, s * a.y + t * b.y, s * a.z + t * b.z, s * a.w + t * b.w};
        const float l = std::sqrt(r.x * r.x + r.y * r.y + r.z * r.z + r.w * r.w);
        return {r.x / l, r.y / l, r.z / l, r.w / l};
    }
    const float s = std::sqrt(s2), h = std::atan2(s, c);
    const float ra = std::sin((1 - t) * h) / s, rb = std::sin(t * h) / s;
    return {a.x * ra + b.x * rb, a.y * ra + b.y * rb, a.z * ra + b.z * rb, a.w * ra + b.w * rb};
}

// ez-tree rng.js, including JavaScript's int32 wrap and arithmetic `>>`, so a preset's seed grows
// the tree the web editor shows.
struct Rng
{
    int32_t w, z;
    explicit Rng(uint32_t seed) : w(static_cast<int32_t>(123456789u + seed)), z(static_cast<int32_t>(987654321u - seed))
    {
    }
    float Random(float max = 1.0f, float min = 0.0f)
    {
        z = static_cast<int32_t>(static_cast<uint32_t>(36969LL * (z & 65535) + (z >> 16)));
        w = static_cast<int32_t>(static_cast<uint32_t>(18000LL * (w & 65535) + (w >> 16)));
        const uint32_t r = (static_cast<uint32_t>(z) << 16) + static_cast<uint32_t>(w & 65535);
        return (max - min) * static_cast<float>(static_cast<double>(r) / 4294967296.0) + min;
    }
};

// A stable 0..1 hash for decisions that must not consume the growth RNG (wind phases): the
// tree's shape stays the web editor's whatever is added here.
float Hash01(uint32_t x)
{
    x ^= x >> 16;
    x *= 0x7feb352du;
    x ^= x >> 15;
    x *= 0x846ca68bu;
    x ^= x >> 16;
    return static_cast<float>(x >> 8) / 16777216.0f;
}

// ---------------------------------------------------------------------------------------------
// Skeleton
// ---------------------------------------------------------------------------------------------
struct Section
{
    V3 origin;
    Euler orient;
    float radius = 0.0f;
};
struct SkelBranch
{
    std::vector<Section> sections;
    int level = 0;
    int segments = 3;
    int parent = -1;
    bool continuation = false; // a deciduous terminal branch growing out of its parent's end
    float attach = 0.0f;       // fraction along the parent where it starts
    float parentRadius = 0.0f;
    // filled after growth
    float length = 0.0f;    // metres along the sections
    float pathStart = 0.0f; // metres from the trunk along the branch path to this branch's base
    float phase = 0.0f;
};
struct SkelLeaf
{
    V3 origin;
    Euler orient;
    float size = 1.0f;
    int branch = -1;
    float along = 0.0f; // fraction along its branch (1 = the tip)
};
struct Skeleton
{
    std::vector<SkelBranch> branches;
    std::vector<SkelLeaf> leaves;
};

class Grower
{
  public:
    explicit Grower(const TreeParams& p) : _p(p), _rng(p.seed) {}

    Skeleton Grow()
    {
        Pending trunk;
        trunk.length = _p.level[0].length;
        trunk.radius = _p.level[0].radius;
        trunk.sections = _p.level[0].sections;
        trunk.segments = _p.level[0].segments;
        _queue.push_back(trunk);
        while (!_queue.empty())
        {
            const Pending b = _queue.front();
            _queue.pop_front();
            GrowBranch(b);
        }
        return std::move(_out);
    }

  private:
    struct Pending
    {
        V3 origin;
        Euler orient;
        float length = 1, radius = 0.1f;
        int level = 0, sections = 4, segments = 4;
        int parent = -1;
        bool continuation = false;
        float attach = 0.0f, parentRadius = 0.0f;
    };

    int Levels() const { return std::clamp(_p.levels, 0, 3); }

    std::vector<int> Shuffled(int count)
    {
        std::vector<int> a(static_cast<size_t>(std::max(count, 0)));
        std::iota(a.begin(), a.end(), 0);
        for (int k = count - 1; k > 0; --k)
        {
            const int r = static_cast<int>(std::floor(_rng.Random() * static_cast<float>(k + 1)));
            std::swap(a[static_cast<size_t>(k)], a[static_cast<size_t>(std::min(r, k))]);
        }
        return a;
    }

    void RecordLeaf(V3 origin, Euler orient, int branch, float along)
    {
        const float size = _p.leafSize * (1 + _rng.Random(_p.leafSizeVariance, -_p.leafSizeVariance));
        _out.leaves.push_back({origin, orient, size, branch, along});
    }

    void GrowBranch(const Pending& b)
    {
        const TreeLevelParams& lp = _p.level[b.level];
        Euler so = b.orient;
        V3 sorg = b.origin;
        const int count = std::max(b.sections, 1);
        // ez-tree divides by (levels - 1) for 'Deciduous' (capital D), which never matches its
        // 'deciduous' type string: the section length is the branch length over its count.
        const float sectionLength = b.length / static_cast<float>(count);
        SkelBranch out;
        out.level = b.level;
        out.segments = b.segments;
        out.parent = b.parent;
        out.continuation = b.continuation;
        out.attach = b.attach;
        out.parentRadius = b.parentRadius;
        for (int i = 0; i <= count; ++i)
        {
            float r = b.radius;
            const float t = static_cast<float>(i) / static_cast<float>(count);
            if (i == count && b.level == Levels())
                r = 0.001f;
            else if (!_p.evergreen)
                r *= 1 - lp.taper * t;
            else
                r *= 1 - t;
            out.sections.push_back({sorg, so, r});
            sorg = sorg + Rotate({0, sectionLength, 0}, FromEuler(so));
            const float g = std::max(1.0f, 1.0f / std::sqrt(std::max(r, 1e-6f))) * lp.gnarliness;
            so.x += _rng.Random(g, -g);
            so.z += _rng.Random(g, -g);
            Quat qs = Mul(FromEuler(so), AxisAngle({0, 1, 0}, lp.twist));
            const V3 up = Rotate({0, 1, 0}, qs), target = Norm(_p.forceDirection);
            V3 axis = Cross(up, target);
            const float sinFull = Len(axis);
            if (sinFull > 1e-6f)
            {
                axis = axis * (1.0f / sinFull);
                const float full = std::atan2(sinFull, Dot(up, target));
                const float step = _p.forceStrength / std::max(r, 1e-6f);
                qs = Mul(AxisAngle(axis, std::clamp(step, -full, full)), qs);
            }
            so = ToEuler(qs);
        }
        const int index = static_cast<int>(_out.branches.size());
        _out.branches.push_back(out);
        const std::vector<Section>& sections = _out.branches.back().sections;

        if (!_p.evergreen)
        {
            const Section last = sections.back();
            if (b.level < Levels())
            {
                Pending c;
                c.origin = last.origin;
                c.orient = last.orient;
                c.length = _p.level[b.level + 1].length;
                c.radius = last.radius;
                c.level = b.level + 1;
                // section and segment count stay the parent's: the child continues its rings
                c.sections = b.sections;
                c.segments = b.segments;
                c.parent = index;
                c.continuation = true;
                c.attach = 1.0f;
                c.parentRadius = last.radius;
                _queue.push_back(c);
            }
            else
            {
                RecordLeaf(last.origin, last.orient, index, 1.0f);
            }
        }
        if (b.level == Levels())
            Spawn(index, _p.leafCount, b.level, true);
        else if (b.level < Levels())
            Spawn(index, _p.level[b.level].children, b.level + 1, false);
    }

    // generateChildBranches / generateLeaves: the same stratified placement
    void Spawn(int parentIndex, int count, int level, bool leaves)
    {
        // copy: the queue does not touch _out, but RecordLeaf below does not either -- the copy
        // keeps this safe should that ever change
        const std::vector<Section> sections = _out.branches[static_cast<size_t>(parentIndex)].sections;
        if (count <= 0 || sections.size() < 2)
            return;
        const float radialOffset = _rng.Random();
        const float startMin = leaves ? _p.leafStart : _p.level[level].start;
        const float heightStep = (1.0f - startMin) / static_cast<float>(count);
        const std::vector<int> slots = Shuffled(count);
        const int n = static_cast<int>(sections.size());
        for (int i = 0; i < count; ++i)
        {
            const float start = startMin + (static_cast<float>(i) + _rng.Random()) * heightStep;
            const int si = std::clamp(static_cast<int>(std::floor(start * static_cast<float>(n - 1))), 0, n - 1);
            const Section& A = sections[static_cast<size_t>(si)];
            const Section& B = si == n - 1 ? A : sections[static_cast<size_t>(si) + 1];
            const float alpha =
                (start - static_cast<float>(si) / static_cast<float>(n - 1)) * static_cast<float>(n - 1);
            const V3 origin = Lerp(A.origin, B.origin, alpha);
            const Euler parent = ToEuler(Slerp(FromEuler(B.orient), FromEuler(A.orient), alpha));
            const float jitter = _rng.Random(0.5f, -0.5f);
            float radial = Tau * (radialOffset + (static_cast<float>(slots[static_cast<size_t>(i)]) + jitter) /
                                                     static_cast<float>(count));
            if (_p.goldenAngle)
                radial = Tau * radialOffset + GoldenAngle * static_cast<float>(i) + jitter * 0.35f;
            const float angle = (leaves ? _p.leafAngle : _p.level[level].angle) * (Pi / 180.0f);
            const Quat q = Mul(FromEuler(parent), Mul(AxisAngle({0, 1, 0}, radial), AxisAngle({1, 0, 0}, angle)));
            if (leaves)
            {
                RecordLeaf(origin, ToEuler(q), parentIndex, start);
                continue;
            }
            Pending c;
            c.origin = origin;
            c.orient = ToEuler(q);
            c.radius = _p.level[level].radius * ((1 - alpha) * A.radius + alpha * B.radius);
            c.length = _p.level[level].length * (_p.evergreen ? 1.0f - start : 1.0f);
            c.level = level;
            c.sections = _p.level[level].sections;
            c.segments = _p.level[level].segments;
            c.parent = parentIndex;
            c.attach = start;
            c.parentRadius = (1 - alpha) * A.radius + alpha * B.radius;
            _queue.push_back(c);
        }
    }

    const TreeParams& _p;
    Rng _rng;
    std::deque<Pending> _queue;
    Skeleton _out;
};

// Metres, branch lengths, path distances and wind phases. Returns the scale applied.
// `anchorX/Y` and `spinDegrees`: where the stem sits on the leaf sheet and how far the card is turned (TreeBuildOptions
// leafAnchor*, leafSpinDegrees), so the card tops measured for the target height are the ones MeshLeaves builds
float Finish(Skeleton& s, const TreeParams& p, float anchorX = 0.5f, float anchorY = 0.0f, float spinDegrees = 0.0f)
{
    // younger, smaller leaves toward the shoot's tip (developmental gradient), before measuring
    for (SkelLeaf& l : s.leaves)
    {
        const float t = std::clamp((l.along - 0.55f) / 0.45f, 0.0f, 1.0f);
        l.size *= 1.0f - std::clamp(p.tipLeafShrink, 0.0f, 0.9f) * t * t * (3.0f - 2.0f * t);
    }
    float top = 0.0f;
    for (const SkelBranch& b : s.branches)
        for (const Section& sec : b.sections)
            top = std::max(top, sec.origin.y + sec.radius);
    for (const SkelLeaf& l : s.leaves)
    {
        const Quat q = FromEuler(l.orient);
        for (int pass = 0; pass < 2; ++pass)
        {
            const Quat r = Mul(q, AxisAngle({0, 1, 0}, static_cast<float>(pass) * Pi / 2));
            const float sc = std::cos(spinDegrees * Pi / 180.0f), ss = std::sin(spinDegrees * Pi / 180.0f);
            for (float x : {0.0f, 1.0f})
                for (float y : {0.0f, 1.0f})
                {
                    const float cx = (x - anchorX) * l.size, cy = (y - anchorY) * l.size;
                    top = std::max(top, l.origin.y + Rotate({cx * sc - cy * ss, cx * ss + cy * sc, 0}, r).y);
                }
        }
    }
    const float scale = (p.targetHeight > 0.0f && top > 1e-4f) ? p.targetHeight / top : 1.0f;
    for (SkelBranch& b : s.branches)
    {
        for (Section& sec : b.sections)
        {
            sec.origin = sec.origin * scale;
            sec.radius *= scale;
        }
        b.parentRadius *= scale;
        b.length = 0.0f;
        for (size_t i = 1; i < b.sections.size(); ++i)
            b.length += Len(b.sections[i].origin - b.sections[i - 1].origin);
    }
    for (SkelLeaf& l : s.leaves)
    {
        l.origin = l.origin * scale;
        l.size *= scale;
    }
    // Branches are stored parents first (breadth-first growth), so one pass resolves paths.
    for (size_t i = 0; i < s.branches.size(); ++i)
    {
        SkelBranch& b = s.branches[i];
        if (b.parent < 0)
        {
            b.pathStart = 0.0f;
            b.phase = 0.0f;
            continue;
        }
        const SkelBranch& parent = s.branches[static_cast<size_t>(b.parent)];
        // The trunk does not count: a limb's weight is 0 where it leaves the trunk, so the
        // attachment never tears. The trunk's own sway is the engine's whole-tree bend.
        b.pathStart = parent.level == 0 ? 0.0f : parent.pathStart + b.attach * parent.length;
        const float h = Hash01(static_cast<uint32_t>(i) * 2654435761u ^ (p.seed * 40503u + 7u));
        if (parent.level == 0)
            b.phase = h; // a scaffold limb: its own phase
        else
            b.phase = std::fmod(parent.phase + (h - 0.5f) * 0.24f + 1.0f, 1.0f);
    }
    return scale;
}

// ---------------------------------------------------------------------------------------------
// Mesh assembly into an MLOD LOD
// ---------------------------------------------------------------------------------------------
struct LodBuilder
{
    Fmt::MLOD::WriteLod lod;
    std::vector<float> u, v, u1, v1;
    bool flip = false;

    int32_t Vertex(V3 p, V3 n, float tu, float tv, float wu, float wv)
    {
        Fmt::MLOD::WritePoint point;
        point.position = {p.x, p.y, p.z};
        lod.points.push_back(point);
        const float s = flip ? -1.0f : 1.0f;
        lod.normals.push_back({n.x * s, n.y * s, n.z * s});
        u.push_back(tu);
        v.push_back(tv);
        u1.push_back(wu);
        v1.push_back(wv);
        return static_cast<int32_t>(lod.points.size() - 1);
    }
    // a, b, c in right-hand order about the outward normal
    void Triangle(int32_t a, int32_t b, int32_t c, const std::string& texture)
    {
        if (flip)
            std::swap(b, c);
        Fmt::MLOD::WriteFace face;
        face.vertexCount = 3;
        const int32_t idx[3] = {a, b, c};
        for (int k = 0; k < 3; ++k)
        {
            const auto i = static_cast<size_t>(idx[k]);
            face.vertices[k].point = idx[k];
            face.vertices[k].normal = idx[k];
            face.vertices[k].u = u[i];
            face.vertices[k].v = v[i];
            face.vertices[k].u1 = u1[i];
            face.vertices[k].v1 = v1[i];
        }
        face.texture = texture;
        lod.faces.push_back(face);
    }
};

// BRANCH-WIND (frame.wgsl branch_wind_weight): v = -3 - weight, weight 0..2.
float WindV(float weight)
{
    return -3.0f - std::clamp(weight, 0.0f, 2.0f);
}

struct WindScale
{
    float reach = 1.0f; // the longest path from the trunk; it gets weight kMaxWeight
};
constexpr float kMaxWeight = 1.7f;
float WindWeight(const WindScale& ws, float pathMetres)
{
    return kMaxWeight * pathMetres / std::max(ws.reach, 1e-3f);
}

int MeshWood(LodBuilder& out, const Skeleton& s, const TreeParams& p, const TreeBuildOptions& o, const TreeLodDetail& d,
             const WindScale& ws)
{
    const size_t faces0 = out.lod.faces.size();
    const int stride = std::max(1, d.sectionStride);
    const float tile = std::max(o.barkTileMetres, 0.05f);
    for (const SkelBranch& b : s.branches)
    {
        if (b.level > d.maxBranchLevel || b.sections.size() < 2)
            continue;
        if (b.level > 0 && b.sections.front().radius < d.minBranchRadius)
            continue;
        // continuation branches inherit their parent's sides, so the junction stays sealed
        int segments = std::max(3, static_cast<int>(std::lround(static_cast<float>(b.segments) * d.segmentFactor)));
        const bool trunk = b.level == 0;
        if (trunk && d.trunkSides > 0)
            segments = std::max(segments, d.trunkSides);
        if (b.level == 1 && d.limbSides > 0)
            segments = std::max(segments, d.limbSides);
        const int ringStride = trunk && d.trunkStride > 0 ? d.trunkStride : stride;
        std::vector<size_t> keep;
        for (size_t i = 0; i < b.sections.size(); i += static_cast<size_t>(ringStride))
            keep.push_back(i);
        if (keep.back() != b.sections.size() - 1)
            keep.push_back(b.sections.size() - 1);
        if (keep.size() < 2)
            continue;
        // the rings to mesh; a flared trunk gets extra rings over its first metres, where the flare bends
        std::vector<Section> secs;
        for (size_t i : keep)
            secs.push_back(b.sections[i]);
        const bool flare = trunk && !b.continuation && p.rootFlare > 0.0f && p.rootFlareHeight > 0.0f;
        if (flare)
        {
            const Section s0 = secs[0], s1 = secs[1];
            const float span = Len(s1.origin - s0.origin);
            std::vector<Section> extra;
            for (const float hm : {0.12f, 0.3f, 0.6f, 1.0f, 1.6f, 2.5f, 3.6f})
            {
                const float f = hm * p.rootFlareHeight / std::max(span, 1e-3f);
                if (f >= 0.85f)
                    break;
                Section m = s0;
                m.origin = s0.origin + (s1.origin - s0.origin) * f;
                m.radius = s0.radius + (s1.radius - s0.radius) * f;
                extra.push_back(m);
            }
            secs.insert(secs.begin() + 1, extra.begin(), extra.end());
        }
        const float baseRadius = b.sections.front().radius;
        const float wraps = std::max(1.0f, std::round(Tau * baseRadius / tile));
        const bool collar = b.level > 0 && !b.continuation && p.collar > 0.0f;

        // rotation-minimising frame: the first section's own x axis, parallel-transported
        V3 normal = Rotate({1, 0, 0}, FromEuler(b.sections.front().orient));
        std::vector<std::vector<int32_t>> rings;
        float arc = 0.0f;
        V3 prevOrigin = secs.front().origin;
        const float bv0 = Hash01(static_cast<uint32_t>(b.sections.size() * 977u + static_cast<uint32_t>(b.level)) ^
                                 static_cast<uint32_t>(std::fabs(prevOrigin.x * 1000.0f)));
        const float lobePhase = bv0 * Tau;
        for (size_t k = 0; k < secs.size(); ++k)
        {
            const Section& sec = secs[k];
            arc += Len(sec.origin - prevOrigin);
            prevOrigin = sec.origin;
            const V3 a = secs[k == 0 ? 0 : k - 1].origin;
            const V3 c = secs[std::min(k + 1, secs.size() - 1)].origin;
            const V3 tangent = Norm(c - a, Rotate({0, 1, 0}, FromEuler(sec.orient)));
            normal = Norm(normal - tangent * Dot(normal, tangent), Rotate({1, 0, 0}, FromEuler(sec.orient)));
            const V3 binormal = Cross(tangent, normal);
            float radius = sec.radius;
            V3 origin = sec.origin;
            if (collar)
            {
                const float t = b.length > 1e-4f ? arc / b.length : 1.0f;
                const float swell = std::max(0.0f, 1.0f - t / 0.18f);
                radius *= 1.0f + p.collar * swell * swell;
                // the first ring starts inside the parent, so no gap opens where they meet
                if (k == 0)
                    origin = origin - tangent * std::min(b.parentRadius * 0.6f, b.length * 0.1f);
            }
            const float weight = b.level == 0 ? 0.0f : WindWeight(ws, b.pathStart + arc);
            std::vector<int32_t> ring;
            // root flare: exp falloff with height, in lobes (buttress roots); the normal leans out and down by
            // the flare's slope, so the swell is lit as a slope and not as a cylinder
            const float fall = flare ? std::exp(-arc / p.rootFlareHeight) : 0.0f;
            for (int j = 0; j <= segments; ++j)
            {
                const float ang = Tau * static_cast<float>(j % segments) / static_cast<float>(segments);
                const V3 dir = normal * std::cos(ang) + binormal * std::sin(ang);
                float r = radius;
                V3 nrm = dir;
                if (fall > 0.0f)
                {
                    const float lobe = 0.55f +
                                       0.45f * std::cos(static_cast<float>(p.rootFlareLobes) * ang + lobePhase) +
                                       0.15f * std::cos(static_cast<float>(p.rootFlareLobes * 2 + 1) * ang);
                    const float swell = p.rootFlare * fall * std::max(lobe, 0.0f);
                    r = radius * (1.0f + swell);
                    // d r / d height = -radius * swell / height: the surface tilts by that slope
                    nrm = Norm(dir + tangent * (radius * swell / p.rootFlareHeight), dir);
                }
                ring.push_back(out.Vertex(origin + dir * std::max(r, 0.0005f), nrm,
                                          static_cast<float>(j) / static_cast<float>(segments) * wraps + bv0,
                                          -(arc / tile + bv0 * 3.0f), b.phase, WindV(weight)));
            }
            rings.push_back(std::move(ring));
        }
        for (size_t k = 0; k + 1 < rings.size(); ++k)
            for (int j = 0; j < segments; ++j)
            {
                const int32_t a0 = rings[k][static_cast<size_t>(j)], a1 = rings[k][static_cast<size_t>(j) + 1];
                const int32_t b0 = rings[k + 1][static_cast<size_t>(j)], b1 = rings[k + 1][static_cast<size_t>(j) + 1];
                out.Triangle(a0, b1, b0, o.barkTexture);
                out.Triangle(a0, a1, b1, o.barkTexture);
            }
    }
    return static_cast<int>(out.lod.faces.size() - faces0);
}

float PolygonArea(const std::vector<V3>& poly)
{
    float a = 0.0f;
    for (size_t i = 0; i < poly.size(); ++i)
    {
        const V3& p = poly[i];
        const V3& q = poly[(i + 1) % poly.size()];
        a += p.x * q.y - q.x * p.y;
    }
    return 0.5f * std::fabs(a);
}

uint32_t Part1By2(uint32_t x)
{
    x &= 0x3ffu;
    x = (x | (x << 16)) & 0x030000ffu;
    x = (x | (x << 8)) & 0x0300f00fu;
    x = (x | (x << 4)) & 0x030c30c3u;
    x = (x | (x << 2)) & 0x09249249u;
    return x;
}

struct Card
{
    V3 origin;
    Euler orient;
    float size;
    float weight; // wind weight at the attachment
    float phase;
    float tone = 0.0f; // 0 = sunlit outer crown .. 1 = low and deep inside it
};

struct Crown
{
    V3 centre;
    float bottom = 0.0f, top = 1.0f, radius = 1.0f;
};

// How shaded a leaf at `p` hangs: lower in the crown and nearer its axis is darker (older
// leaves, less sky) -- generate_trees.py's TONE rows (owner, 2026-11-01: "the crown should go
// darker the further down the tree, like a real tree"), with a little noise against banding.
float ToneAt(const Crown& c, V3 p, uint32_t salt)
{
    const float h = std::clamp((p.y - c.bottom) / std::max(c.top - c.bottom, 1e-3f), 0.0f, 1.0f);
    const float dx = p.x - c.centre.x, dz = p.z - c.centre.z;
    const float r = std::clamp(std::sqrt(dx * dx + dz * dz) / std::max(c.radius, 1e-3f), 0.0f, 1.0f);
    const float dark = 0.65f * std::pow(1.0f - h, 1.3f) + 0.35f * (1.0f - r);
    return std::clamp(dark + (Hash01(salt) - 0.5f) * 0.3f, 0.0f, 1.0f);
}

// LOD leaf cards: every leaf, or spatially coherent clusters merged into one card each.
std::vector<Card> LeafCards(const Skeleton& s, const TreeLodDetail& d, const WindScale& ws, const Crown& crown)
{
    std::vector<Card> all;
    all.reserve(s.leaves.size());
    for (const SkelLeaf& l : s.leaves)
    {
        const float size = l.size;
        float weight = 0.0f, phase = 0.0f;
        if (l.branch >= 0)
        {
            const SkelBranch& b = s.branches[static_cast<size_t>(l.branch)];
            weight = b.level == 0 ? 0.0f : WindWeight(ws, b.pathStart + l.along * b.length);
            phase = b.phase;
        }
        all.push_back({l.origin, l.orient, size, weight, phase,
                       ToneAt(crown, l.origin, static_cast<uint32_t>(all.size()) * 2246822519u + 3u)});
    }
    if (d.leafShare >= 0.999f || all.size() < 2)
        return all;
    const size_t target =
        std::max<size_t>(1, static_cast<size_t>(std::lround(static_cast<float>(all.size()) * d.leafShare)));
    V3 lo{1e30f, 1e30f, 1e30f}, hi{-1e30f, -1e30f, -1e30f};
    for (const Card& c : all)
    {
        lo = {std::min(lo.x, c.origin.x), std::min(lo.y, c.origin.y), std::min(lo.z, c.origin.z)};
        hi = {std::max(hi.x, c.origin.x), std::max(hi.y, c.origin.y), std::max(hi.z, c.origin.z)};
    }
    const float extent = std::max({hi.x - lo.x, hi.y - lo.y, hi.z - lo.z, 1e-3f});
    std::vector<std::pair<uint32_t, size_t>> order;
    order.reserve(all.size());
    for (size_t i = 0; i < all.size(); ++i)
    {
        const V3 q = (all[i].origin - lo) * (1023.0f / extent);
        const uint32_t code = Part1By2(static_cast<uint32_t>(q.x)) | (Part1By2(static_cast<uint32_t>(q.y)) << 1) |
                              (Part1By2(static_cast<uint32_t>(q.z)) << 2);
        order.emplace_back(code, i);
    }
    std::sort(order.begin(), order.end());
    std::vector<Card> merged;
    merged.reserve(target);
    for (size_t g = 0; g < target; ++g)
    {
        const size_t begin = g * order.size() / target, end = (g + 1) * order.size() / target;
        if (end <= begin)
            continue;
        V3 centroid{};
        float area = 0.0f, weight = 0.0f, tone = 0.0f;
        for (size_t k = begin; k < end; ++k)
        {
            const Card& c = all[order[k].second];
            centroid = centroid + c.origin;
            area += c.size * c.size;
            weight += c.weight;
            tone += c.tone;
        }
        centroid = centroid * (1.0f / static_cast<float>(end - begin));
        size_t best = order[begin].second;
        float bestDist = 1e30f;
        for (size_t k = begin; k < end; ++k)
        {
            const float dist = Len(all[order[k].second].origin - centroid);
            if (dist < bestDist)
            {
                bestDist = dist;
                best = order[k].second;
            }
        }
        Card c = all[best];
        // the cluster's leaf area on one card, partly restored (a full restore reads as
        // balloon leaves; ez-tree's LOD notes make the same call)
        c.size = std::max(c.size, std::sqrt(std::max(d.leafCoverage, 0.05f) * area));
        c.weight = weight / static_cast<float>(end - begin);
        c.tone = tone / static_cast<float>(end - begin);
        merged.push_back(c);
    }
    return merged;
}

int MeshLeaves(LodBuilder& out, const std::vector<Card>& cards, const std::vector<V3>& outline, V3 crownCentre,
               const TreeParams& p, const TreeBuildOptions& o, const TreeLodDetail& d, TreeLodReport& rep)
{
    const size_t faces0 = out.lod.faces.size();
    const float outlineArea = PolygonArea(outline);
    const int passes = (p.leafDouble && d.leafDouble) ? 2 : 1;
    const float spinCos = std::cos(o.leafSpinDegrees * Pi / 180.0f),
                spinSin = std::sin(o.leafSpinDegrees * Pi / 180.0f);
    const bool atlas = o.toneTiles == 4;
    const float tileScale = atlas ? 0.5f : 1.0f;
    // toneDarkShare: the tone above which a card is among the deepest share (a quantile of this LOD's cards)
    float darkFrom = 2.0f;
    if (atlas && o.toneDarkShare > 0.0f && !cards.empty())
    {
        std::vector<float> tones;
        tones.reserve(cards.size());
        for (const Card& c : cards)
            tones.push_back(c.tone);
        const size_t k = std::min(tones.size() - 1, static_cast<size_t>(
                                                         static_cast<float>(tones.size()) * (1.0f - o.toneDarkShare)));
        std::nth_element(tones.begin(), tones.begin() + static_cast<std::ptrdiff_t>(k), tones.end());
        darkFrom = tones[k];
    }
    for (const Card& c : cards)
    {
        const Quat q = FromEuler(c.orient);
        // tiles in order of darkness: (0,0) (1,0) (0,1) (1,1)
        int tile = atlas ? std::clamp(static_cast<int>(c.tone * 4.0f), 0, 3) : 0;
        if (darkFrom <= 1.0f)
            tile = c.tone < darkFrom
                       ? 0
                       : 1 + std::clamp(static_cast<int>((c.tone - darkFrom) / std::max(1.0f - darkFrom, 1e-3f) * 3.0f),
                                        0, 2);
        const float tileX = static_cast<float>(tile % 2), tileY = static_cast<float>(tile / 2);
        for (int pass = 0; pass < passes; ++pass)
        {
            const Quat r = Mul(q, AxisAngle({0, 1, 0}, static_cast<float>(pass) * Pi / 2));
            const V3 n = Rotate({0, 0, 1}, r);
            const float W = c.size, L = c.size;
            rep.leafCards += 1;
            rep.leafCardArea += outlineArea * W * L;
            rep.leafQuadArea += W * L;
            for (int side = 0; side < 2; ++side)
            {
                const V3 faceN = n * (side == 0 ? 1.0f : -1.0f);
                std::vector<int32_t> ring;
                ring.reserve(outline.size());
                for (const V3& corner : outline)
                {
                    const float cx = (corner.x - o.leafAnchorX) * W, cy = (corner.y - o.leafAnchorY) * L;
                    const V3 local{cx * spinCos - cy * spinSin, cx * spinSin + cy * spinCos, 0.0f};
                    const V3 pos = Rotate(local, r) + c.origin;
                    // ez-tree's rounded normal (the card's own fan) blended with the crown's
                    // outward direction: the canopy shades as a volume, not as flat cards
                    const V3 rounded = Norm(faceN + (pos - c.origin) * (1.0f / std::max(c.size, 1e-3f)));
                    const V3 crown = Norm(pos - crownCentre, faceN);
                    const V3 nn = Norm(rounded * 0.5f + crown * 0.5f, faceN);
                    ring.push_back(out.Vertex(
                        pos, nn, (tileX + corner.x) * tileScale, (tileY + 1.0f - corner.y) * tileScale, c.phase,
                        WindV(c.weight + 0.25f * std::clamp(local.y / std::max(L, 1e-3f), 0.0f, 1.0f))));
                }
                // the outline is counter-clockwise about +z: a fan faces +z, its reverse -z
                for (size_t k = 1; k + 1 < ring.size(); ++k)
                {
                    if (side == 0)
                        out.Triangle(ring[0], ring[k], ring[k + 1], o.leafTexture);
                    else
                        out.Triangle(ring[0], ring[k + 1], ring[k], o.leafTexture);
                }
            }
        }
    }
    return static_cast<int>(out.lod.faces.size() - faces0);
}

// INDIVIDUAL LEAVES. Every spray (card) becomes a short twig along the card's own axis carrying
// `leavesPerSpray` leaves, alternating left and right, the youngest (smallest) at the tip. Each leaf
// is the single-leaf outline (fitted to its texture's alpha, so the alpha test discards almost
// nothing), folded down along the midrib, rolled a little at random, and shaded with its normal
// bent 70 % toward the crown ellipsoid (Reforger/Arma 3 practice: the crown reads as a volume,
// the leaf keeps some of its own facing). Wind: the spray's limb phase with a small per-leaf jitter
// and a weight rising toward the leaf tip, so leaves work on their own on top of the limb.
int MeshIndividualLeaves(LodBuilder& out, const std::vector<Card>& cards, const std::vector<V3>& outline,
                         const Crown& crown, const TreeBuildOptions& o, TreeLodReport& rep, float keep = 1.0f)
{
    const size_t faces0 = out.lod.faces.size();
    const int perSpray = std::clamp(o.leavesPerSpray, 1, 24);
    // LEAF-THIN (solstice-builder thin.rs): which leaves a thinned level keeps depends only on the leaf (its
    // salt), so each level's set lies inside the finer one's; the survivors grow to the whole set's area.
    keep = std::clamp(keep, 0.01f, 1.0f);
    const auto kept = [&](uint32_t leafSalt) { return keep >= 1.0f || Hash01(leafSalt ^ 0x5bd1e995u) < keep; };
    const auto leafLength = [&](uint32_t leafSalt, int k)
    {
        const float t = (static_cast<float>(k) + 0.7f) / static_cast<float>(perSpray);
        return o.leafLength * (0.8f + 0.4f * Hash01(leafSalt ^ 0x02e5be93u)) * (1.0f - 0.35f * t);
    };
    float growth = 1.0f;
    std::vector<uint8_t> sprayKeeps(cards.size(), 1);
    if (keep < 1.0f)
    {
        double all = 0.0, survivors = 0.0;
        uint32_t s = 0x9e3779b9u;
        for (size_t ci = 0; ci < cards.size(); ++ci)
        {
            sprayKeeps[ci] = 0;
            for (int k = 0; k < perSpray; ++k)
            {
                s = s * 1664525u + 1013904223u;
                const double a = static_cast<double>(leafLength(s, k)) * leafLength(s, k);
                all += a;
                if (kept(s))
                {
                    survivors += a;
                    sprayKeeps[ci] = 1;
                }
            }
        }
        growth = survivors > 0.0 ? static_cast<float>(all / survivors) : 1.0f;
    }
    // across first, until as wide as long, then evenly (thin.rs enlargement)
    const float aspect = o.leafProfile > 0 ? std::clamp(o.leafAspect, 0.1f, 1.0f) : 0.6f;
    const float widen = std::min(growth, std::max(1.0f / aspect, 1.0f));
    const float evenly = std::sqrt(growth / widen);
    const float growAlong = evenly, growAcross = widen * evenly;
    const bool oneRow = keep < 0.3f;
    const bool atlas = o.singleLeafToneTiles == 4;
    const float tileScale = atlas ? 0.5f : 1.0f;
    const float rx = std::max(crown.radius, 0.5f);
    const float ry = std::max((crown.top - crown.bottom) * 0.5f, 0.5f);
    const V3 ellipsoidCentre{crown.centre.x, (crown.top + crown.bottom) * 0.5f, crown.centre.z};
    uint32_t salt = 0x9e3779b9u;
    for (size_t ci = 0; ci < cards.size(); ++ci)
    {
        const Card& c = cards[ci];
        const Quat q = FromEuler(c.orient);
        const V3 axis = Rotate({0, 1, 0}, q), across = Rotate({1, 0, 0}, q), face = Rotate({0, 0, 1}, q);
        const float twig = c.size * 0.85f;
        // the twig: a thin two-sided ribbon in the bark texture (gone with its last leaf on a thinned level)
        if (!o.barkTexture.empty() && sprayKeeps[ci])
        {
            const float w = std::clamp(c.size * 0.006f, 0.002f, 0.01f);
            const V3 p0 = c.origin - across * w, p1 = c.origin + across * w;
            const V3 p2 = c.origin + axis * twig + across * (w * 0.4f),
                     p3 = c.origin + axis * twig - across * (w * 0.4f);
            for (int side = 0; side < 2; ++side)
            {
                const V3 n = face * (side == 0 ? 1.0f : -1.0f);
                const int32_t a = out.Vertex(p0, n, 0.0f, 0.0f, c.phase, WindV(c.weight));
                const int32_t b = out.Vertex(p1, n, 0.1f, 0.0f, c.phase, WindV(c.weight));
                const int32_t d = out.Vertex(p2, n, 0.1f, -twig, c.phase, WindV(c.weight + 0.2f));
                const int32_t e = out.Vertex(p3, n, 0.0f, -twig, c.phase, WindV(c.weight + 0.2f));
                if (side == 0)
                {
                    out.Triangle(a, b, d, o.barkTexture);
                    out.Triangle(a, d, e, o.barkTexture);
                }
                else
                {
                    out.Triangle(a, d, b, o.barkTexture);
                    out.Triangle(a, e, d, o.barkTexture);
                }
            }
        }
        for (int k = 0; k < perSpray; ++k)
        {
            salt = salt * 1664525u + 1013904223u;
            if (!kept(salt))
                continue;
            const float h0 = Hash01(salt), h1 = Hash01(salt ^ 0x68bc21ebu), h2 = Hash01(salt ^ 0x02e5be93u);
            const float t = (static_cast<float>(k) + 0.7f) / static_cast<float>(perSpray);
            const float sideSign = (k % 2 == 0) ? 1.0f : -1.0f;
            const V3 base = c.origin + axis * (twig * t);
            // leaf direction: out to its side and forward along the twig
            const V3 dir = Norm(axis * 0.6f + across * (0.85f * sideSign) + face * ((h0 - 0.5f) * 0.4f));
            V3 width = Norm(Cross(face, dir), across);
            // roll about the leaf's own axis, +-25 degrees
            const float roll = (h1 - 0.5f) * 0.87f;
            const V3 nrm0 = Norm(Cross(width, dir), face);
            width = Norm(width * std::cos(roll) + nrm0 * std::sin(roll), width);
            V3 leafN = Norm(Cross(width, dir), face);
            if (Dot(leafN, face) < 0.0f)
            {
                width = width * -1.0f;
                leafN = leafN * -1.0f;
            }
            const float L = leafLength(salt, k) * growAlong;
            const float phase = std::fmod(c.phase + (h0 - 0.5f) * 0.06f + 1.0f, 1.0f);
            // per-leaf colour: its own tone tile around the spray's crown-depth tone (SpeedTree-style
            // leaf-to-leaf variation; the tiles differ in hue as well as value, TreeCommand LeafTexture)
            const int leafTile = atlas ? std::clamp(static_cast<int>((c.tone + (h2 - 0.5f) * 0.5f) * 4.0f), 0, 3) : 0;
            const float leafTileX = static_cast<float>(leafTile % 2), leafTileY = static_cast<float>(leafTile / 2);
            rep.individualLeaves += 1;
            if (o.leafProfile > 0)
            {
                // SOLSTICE-LEAVES: stalk, two folded rows, tip (solstice-procgen foliage/tree.rs add_leaf).
                // u runs across the tile inside the drawn blade (0.45 of the tile at the widest against the
                // texture's 0.48), v along it; every vertex keeps the spray's wind and its own phase.
                const float curlK = o.leafProfile == 2 ? 0.12f : 0.18f, foldK = 0.25f;
                const float widthM = L * std::clamp(o.leafAspect, 0.1f, 1.0f) * (growAcross / growAlong);
                // a thinned level from a quarter on: one row near the widest (stalk, three, tip: 4 triangles)
                const float rows[2] = {oneRow ? 0.45f : 0.32f, 0.68f};
                const int rowCount = oneRow ? 1 : 2;
                struct LeafPoint
                {
                    V3 pos;
                    float across; // -1 left edge, 0 midrib, 1 right edge
                    float s;
                    float half;   // share of the full width
                };
                LeafPoint pts[8];
                const auto curl = [&](float s) { return leafN * (-s * s * L * curlK); };
                pts[0] = {base, 0.0f, 0.0f, 0.0f};
                for (int r = 0; r < rowCount; ++r)
                {
                    const float s = rows[r], half = SolsticeLeafHalfWidth(o.leafProfile, s);
                    const V3 centre = base + dir * (s * L) + curl(s);
                    const float hw = half * widthM;
                    pts[1 + r * 3] = {centre - width * hw, -1.0f, s, half};
                    pts[2 + r * 3] = {centre - leafN * (hw * foldK), 0.0f, s, half};
                    pts[3 + r * 3] = {centre + width * hw, 1.0f, s, half};
                }
                const int tipIndex = 1 + 3 * rowCount, pointCount = tipIndex + 1;
                pts[tipIndex] = {base + dir * L + curl(1.0f), 0.0f, 1.0f, 0.0f};
                // counter-clockwise seen from the face (leafN)
                static constexpr int twoRows[8][3] = {{0, 2, 1}, {0, 3, 2}, {1, 2, 5}, {1, 5, 4},
                                                      {2, 3, 6}, {2, 6, 5}, {4, 5, 7}, {5, 6, 7}};
                static constexpr int oneRowTris[4][3] = {{0, 2, 1}, {0, 3, 2}, {1, 2, 4}, {2, 3, 4}};
                const int(*tris)[3] = oneRow ? oneRowTris : twoRows;
                const int triCount = oneRow ? 4 : 8;
                for (int side = 0; side < 2; ++side)
                {
                    int32_t idx[8];
                    for (int m = 0; m < pointCount; ++m)
                    {
                        const LeafPoint& lp = pts[m];
                        const V3 e{(lp.pos.x - ellipsoidCentre.x) / (rx * rx), (lp.pos.y - ellipsoidCentre.y) / (ry * ry),
                                   (lp.pos.z - ellipsoidCentre.z) / (rx * rx)};
                        const V3 own = Norm(leafN + width * (-lp.across * 0.35f), leafN) * (side == 0 ? 1.0f : -1.0f);
                        const V3 nn = Norm(Norm(e, own) * 0.7f + own * 0.3f, own);
                        const float u = 0.5f + lp.across * lp.half * 0.9f;
                        idx[m] = out.Vertex(lp.pos, nn, (leafTileX + u) * tileScale, (leafTileY + 1.0f - lp.s) * tileScale,
                                            phase, WindV(c.weight + 0.2f * t + 0.15f * lp.s));
                    }
                    for (int ti = 0; ti < triCount; ++ti)
                    {
                        const int* tr = tris[ti];
                        // LodBuilder's winding follows the fitted-outline path below: side 0 as listed
                        if (side == 0)
                            out.Triangle(idx[tr[0]], idx[tr[1]], idx[tr[2]], o.singleLeafTexture);
                        else
                            out.Triangle(idx[tr[0]], idx[tr[2]], idx[tr[1]], o.singleLeafTexture);
                    }
                }
                continue;
            }
            for (int side = 0; side < 2; ++side)
            {
                std::vector<int32_t> ring;
                ring.reserve(outline.size());
                for (const V3& corner : outline)
                {
                    const float x = (corner.x - 0.5f) * L * (growAcross / growAlong), y = corner.y * L;
                    // folded down along the midrib
                    const float fold = -std::fabs(x) * 0.45f;
                    const V3 pos = base + width * x + dir * y + leafN * fold;
                    const V3 e{(pos.x - ellipsoidCentre.x) / (rx * rx), (pos.y - ellipsoidCentre.y) / (ry * ry),
                               (pos.z - ellipsoidCentre.z) / (rx * rx)};
                    const V3 own = leafN * (side == 0 ? 1.0f : -1.0f);
                    const V3 nn = Norm(Norm(e, own) * 0.7f + own * 0.3f, own);
                    ring.push_back(out.Vertex(pos, nn, (leafTileX + corner.x) * tileScale,
                                              (leafTileY + 1.0f - corner.y) * tileScale, phase,
                                              WindV(c.weight + 0.2f * t + 0.15f * corner.y)));
                }
                for (size_t m = 1; m + 1 < ring.size(); ++m)
                {
                    if (side == 0)
                        out.Triangle(ring[0], ring[m], ring[m + 1], o.singleLeafTexture);
                    else
                        out.Triangle(ring[0], ring[m + 1], ring[m], o.singleLeafTexture);
                }
            }
        }
    }
    return static_cast<int>(out.lod.faces.size() - faces0);
}
// A convex prism (an n-gon between two heights) as one Geometry-style component. The engine's
// convex components want the right-hand normal of every written face to point INTO the solid
// (XobCollisionGeometry.cpp EnginePlaneOf); point normals point out from its centroid.
void ConvexPrism(Fmt::MLOD::WriteLod& lod, V3 centre, float radiusX, float radiusZ, float y0, float y1, int sides,
                 const std::string& component)
{
    const auto base = static_cast<int32_t>(lod.points.size());
    const V3 mid{centre.x, (y0 + y1) * 0.5f, centre.z};
    for (int ring = 0; ring < 2; ++ring)
        for (int i = 0; i < sides; ++i)
        {
            const float a = Tau * static_cast<float>(i) / static_cast<float>(sides);
            const V3 pos{centre.x + std::cos(a) * radiusX, ring == 0 ? y0 : y1, centre.z + std::sin(a) * radiusZ};
            Fmt::MLOD::WritePoint pt;
            pt.position = {pos.x, pos.y, pos.z};
            lod.points.push_back(pt);
            const V3 n = Norm(pos - mid);
            lod.normals.push_back({n.x, n.y, n.z});
        }
    const auto firstFace = static_cast<int32_t>(lod.faces.size());
    auto tri = [&](int32_t a, int32_t b, int32_t c)
    {
        // orient so the right-hand normal points toward the centroid
        const auto P = [&](int32_t i)
        {
            const auto& w = lod.points[static_cast<size_t>(i)].position;
            return V3{w.x, w.y, w.z};
        };
        const V3 nrm = Cross(P(b) - P(a), P(c) - P(a));
        if (Dot(nrm, mid - P(a)) < 0.0f)
            std::swap(b, c);
        Fmt::MLOD::WriteFace f;
        f.vertexCount = 3;
        const int32_t idx[3] = {a, b, c};
        for (int k = 0; k < 3; ++k)
        {
            f.vertices[k].point = idx[k];
            f.vertices[k].normal = idx[k];
        }
        lod.faces.push_back(f);
    };
    for (int i = 0; i < sides; ++i)
    {
        const int32_t a = base + i, b = base + (i + 1) % sides, c = base + sides + i,
                      e = base + sides + (i + 1) % sides;
        tri(a, b, e);
        tri(a, e, c);
    }
    for (int i = 1; i + 1 < sides; ++i)
    {
        tri(base, base + i, base + i + 1);
        tri(base + sides, base + sides + i, base + sides + i + 1);
    }
    Fmt::MLOD::WriteNamedSelection sel;
    sel.name = component;
    for (int i = 0; i < 2 * sides; ++i)
        sel.points.push_back(base + i);
    for (auto f = firstFace; f < static_cast<int32_t>(lod.faces.size()); ++f)
        sel.faces.push_back(f);
    lod.selections.push_back(std::move(sel));
}

float ReadNumber(const cJSON* obj, const char* key, float fallback)
{
    const cJSON* item = obj ? cJSON_GetObjectItemCaseSensitive(obj, key) : nullptr;
    return cJSON_IsNumber(item) ? static_cast<float>(item->valuedouble) : fallback;
}
bool ReadBool(const cJSON* obj, const char* key, bool fallback)
{
    const cJSON* item = obj ? cJSON_GetObjectItemCaseSensitive(obj, key) : nullptr;
    return cJSON_IsBool(item) ? cJSON_IsTrue(item) : fallback;
}
std::string ReadString(const cJSON* obj, const char* key, const std::string& fallback)
{
    const cJSON* item = obj ? cJSON_GetObjectItemCaseSensitive(obj, key) : nullptr;
    return cJSON_IsString(item) && item->valuestring ? std::string(item->valuestring) : fallback;
}
// ez-tree stores per-level values as {"0": .., "1": ..}
float ReadLevel(const cJSON* branch, const char* key, int level, float fallback)
{
    const cJSON* obj = branch ? cJSON_GetObjectItemCaseSensitive(branch, key) : nullptr;
    const std::string k = std::to_string(level);
    return ReadNumber(obj, k.c_str(), fallback);
}

// One section per texture. The MLOD loader marks every face of a .paa texture alpha-ordered
// (Shape::LoadTagged), and an alpha-ordered shape keeps the file's face order: FindShapeSections
// opens a new section at every change of texture, and each is its own indirect draw per
// view. The near LOD meshes its single leaves spray by spray, twig and leaves together, so
// tree_str_dub's LOD 1 came out as 3,169 sections of about 30 faces (2026-11-06; a forest at
// baum_nah drew 14,054 colour draws against 99 for the stock trees). Gathering the faces by
// (texture, material, flags) -- in the order each first appears, so the wood stays in front,
// and each group in its own face order -- leaves one section per texture. Only for a LOD
// without named selections, whose face indices would move with it.
void GroupFacesByTexture(Fmt::MLOD::WriteLod& lod)
{
    if (!lod.selections.empty() || lod.faces.size() < 2)
        return;
    struct Key
    {
        const std::string* texture;
        const std::string* material;
        uint32_t flags;
        bool operator==(const Fmt::MLOD::WriteFace& f) const
        {
            return *texture == f.texture && *material == f.material && flags == f.flags;
        }
    };
    std::vector<Key> keys;
    std::vector<uint32_t> group(lod.faces.size());
    for (size_t i = 0; i < lod.faces.size(); ++i)
    {
        const Fmt::MLOD::WriteFace& f = lod.faces[i];
        size_t k = 0;
        while (k < keys.size() && !(keys[k] == f))
            ++k;
        if (k == keys.size())
            keys.push_back({&f.texture, &f.material, f.flags});
        group[i] = static_cast<uint32_t>(k);
    }
    if (keys.size() < 2)
        return;
    std::vector<uint32_t> order(lod.faces.size());
    std::iota(order.begin(), order.end(), 0u);
    std::stable_sort(order.begin(), order.end(), [&](uint32_t a, uint32_t b) { return group[a] < group[b]; });
    std::vector<Fmt::MLOD::WriteFace> sorted;
    sorted.reserve(lod.faces.size());
    for (const uint32_t i : order)
        sorted.push_back(std::move(lod.faces[i]));
    lod.faces = std::move(sorted);
}

// FAB-TREES: the rotation that takes +y to `dir` along the shortest arc -- a section's frame, whose
// local y MeshWood reads as the branch direction and whose local x seeds the transported normal.
Quat ShortestArcFromY(V3 dir)
{
    const V3 d = Norm(dir);
    const float c = d.y; // dot((0,1,0), d)
    if (c < -0.9999f)
        return AxisAngle({1, 0, 0}, Pi);
    const V3 axis = Cross({0, 1, 0}, d);
    const float s = std::sqrt((1.0f + c) * 2.0f);
    return {axis.x / s, axis.y / s, axis.z / s, s * 0.5f};
}

// The rotation whose local x, y, z land on the given orthonormal columns (three.js
// setFromRotationMatrix, the inverse of ToEuler's matrix).
Quat FromBasis(V3 x, V3 y, V3 z)
{
    const float m11 = x.x, m12 = y.x, m13 = z.x;
    const float m21 = x.y, m22 = y.y, m23 = z.y;
    const float m31 = x.z, m32 = y.z, m33 = z.z;
    const float trace = m11 + m22 + m33;
    Quat q;
    if (trace > 0)
    {
        const float s = 0.5f / std::sqrt(trace + 1.0f);
        q = {(m32 - m23) * s, (m13 - m31) * s, (m21 - m12) * s, 0.25f / s};
    }
    else if (m11 > m22 && m11 > m33)
    {
        const float s = 2.0f * std::sqrt(1.0f + m11 - m22 - m33);
        q = {0.25f * s, (m12 + m21) / s, (m13 + m31) / s, (m32 - m23) / s};
    }
    else if (m22 > m33)
    {
        const float s = 2.0f * std::sqrt(1.0f + m22 - m11 - m33);
        q = {(m12 + m21) / s, 0.25f * s, (m23 + m32) / s, (m13 - m31) / s};
    }
    else
    {
        const float s = 2.0f * std::sqrt(1.0f + m33 - m11 - m22);
        q = {(m13 + m31) / s, (m23 + m32) / s, 0.25f * s, (m21 - m12) / s};
    }
    return q;
}

V3 ToV3(const TreeVec3& v)
{
    return {v.x, v.y, v.z};
}

// An outside skeleton (TreeSkeletonInput) as the grower's own: section frames from directions, card
// frames from axis + normal, the parent radius at each attachment. Branches that are malformed
// (fewer than two sections, a parent that is not earlier) are dropped with their leaves re-hung on
// no branch, so a converter's slip cannot crash the build.
Skeleton FromInput(const TreeSkeletonInput& in)
{
    Skeleton s;
    const float k = std::clamp(in.spread, 0.25f, 4.0f);
    V3 base{};
    if (!in.branches.empty() && !in.branches.front().sections.empty())
        base = ToV3(in.branches.front().sections.front().origin);
    // positions stretch about the trunk's foot; a direction d stretches as a position does, a face normal by the
    // inverse (so it stays perpendicular to the stretched surface)
    const auto at = [&](const TreeVec3& p)
    { return V3{base.x + (p.x - base.x) * k, p.y, base.z + (p.z - base.z) * k}; };
    const auto along = [&](const TreeVec3& d) { return Norm(V3{d.x * k, d.y, d.z * k}, ToV3(d)); };
    const auto facing = [&](const TreeVec3& n) { return Norm(V3{n.x / k, n.y, n.z / k}, ToV3(n)); };
    std::vector<int> remap(in.branches.size(), -1);
    for (size_t i = 0; i < in.branches.size(); ++i)
    {
        const TreeSkeletonBranch& src = in.branches[i];
        if (src.sections.size() < 2)
            continue;
        int parent = -1;
        if (src.parent >= 0)
        {
            if (static_cast<size_t>(src.parent) >= i || remap[static_cast<size_t>(src.parent)] < 0)
                continue;
            parent = remap[static_cast<size_t>(src.parent)];
        }
        else if (!s.branches.empty())
            continue; // one trunk
        SkelBranch b;
        b.level = parent < 0 ? 0 : std::clamp(src.level, 1, 3);
        b.segments = std::clamp(src.segments, 3, 32);
        b.parent = parent;
        b.continuation = src.continuation;
        b.attach = std::clamp(src.attach, 0.0f, 1.0f);
        for (const TreeSkeletonSection& sec : src.sections)
            b.sections.push_back(
                {at(sec.origin), ToEuler(ShortestArcFromY(along(sec.direction))), std::max(sec.radius, 0.0005f)});
        if (parent >= 0)
        {
            const SkelBranch& p = s.branches[static_cast<size_t>(parent)];
            const size_t k =
                std::min(p.sections.size() - 1,
                         static_cast<size_t>(std::lround(b.attach * static_cast<float>(p.sections.size() - 1))));
            b.parentRadius = p.sections[k].radius;
        }
        remap[i] = static_cast<int>(s.branches.size());
        s.branches.push_back(std::move(b));
    }
    for (const TreeSkeletonLeaf& l : in.leaves)
    {
        const V3 y = along(l.axis);
        V3 z = facing(l.normal);
        z = Norm(z - y * Dot(z, y), Norm(Cross({1, 0, 0}, y), {0, 0, 1}));
        const V3 x = Cross(y, z);
        SkelLeaf leaf;
        leaf.origin = at(l.origin);
        leaf.orient = ToEuler(FromBasis(x, y, z));
        leaf.size = std::max(l.size, 0.01f);
        leaf.branch =
            (l.branch >= 0 && static_cast<size_t>(l.branch) < remap.size()) ? remap[static_cast<size_t>(l.branch)] : -1;
        leaf.along = std::clamp(l.along, 0.0f, 1.0f);
        s.leaves.push_back(leaf);
    }
    return s;
}

float ArrayNumber(const cJSON* arr, int i)
{
    const cJSON* item = cJSON_GetArrayItem(arr, i);
    return cJSON_IsNumber(item) ? static_cast<float>(item->valuedouble) : 0.0f;
}
} // namespace

bool LoadTreeSkeletonJson(const std::string& json, TreeSkeletonInput& out, std::string& error)
{
    cJSON* root = cJSON_Parse(json.c_str());
    if (!root)
    {
        error = "not JSON";
        return false;
    }
    out = {};
    const cJSON* branches = cJSON_GetObjectItemCaseSensitive(root, "branches");
    const cJSON* leaves = cJSON_GetObjectItemCaseSensitive(root, "leaves");
    if (!cJSON_IsArray(branches) || cJSON_GetArraySize(branches) == 0)
    {
        cJSON_Delete(root);
        error = "no \"branches\" array";
        return false;
    }
    const cJSON* item;
    cJSON_ArrayForEach(item, branches)
    {
        TreeSkeletonBranch b;
        b.parent = static_cast<int>(ReadNumber(item, "parent", -1.0f));
        b.level = static_cast<int>(ReadNumber(item, "level", b.parent < 0 ? 0.0f : 1.0f));
        b.segments = static_cast<int>(ReadNumber(item, "segments", 6.0f));
        b.continuation = ReadBool(item, "continuation", false);
        b.attach = ReadNumber(item, "attach", 0.0f);
        const cJSON* sections = cJSON_GetObjectItemCaseSensitive(item, "sections");
        const cJSON* sec;
        cJSON_ArrayForEach(sec, sections)
        {
            if (!cJSON_IsArray(sec) || cJSON_GetArraySize(sec) < 7)
                continue;
            b.sections.push_back({{ArrayNumber(sec, 0), ArrayNumber(sec, 1), ArrayNumber(sec, 2)},
                                  {ArrayNumber(sec, 3), ArrayNumber(sec, 4), ArrayNumber(sec, 5)},
                                  ArrayNumber(sec, 6)});
        }
        out.branches.push_back(std::move(b));
    }
    cJSON_ArrayForEach(item, leaves)
    {
        if (!cJSON_IsArray(item) || cJSON_GetArraySize(item) < 12)
            continue;
        TreeSkeletonLeaf l;
        l.origin = {ArrayNumber(item, 0), ArrayNumber(item, 1), ArrayNumber(item, 2)};
        l.axis = {ArrayNumber(item, 3), ArrayNumber(item, 4), ArrayNumber(item, 5)};
        l.normal = {ArrayNumber(item, 6), ArrayNumber(item, 7), ArrayNumber(item, 8)};
        l.size = ArrayNumber(item, 9);
        l.branch = static_cast<int>(ArrayNumber(item, 10));
        l.along = ArrayNumber(item, 11);
        out.leaves.push_back(l);
    }
    cJSON_Delete(root);
    if (out.branches.front().sections.size() < 2)
    {
        error = "the trunk (branch 0) needs at least two sections";
        return false;
    }
    return true;
}

// ---------------------------------------------------------------------------------------------

std::vector<TreeLodDetail> DefaultTreeLods()
{
    // Budgeted against the tree players see today (SW Vegetation's `str dub`: 2390 / 1122 / 693 /
    // 16 / 8 faces at resolutions 1 / 4 / 8 / 16 / 32). The first defaults here (every leaf as a
    // crossed card at LOD 0, ~46k triangles, resolutions 1..16) measured +5.9 ms GPU over it for a
    // 100-tree grid on 2026-11-05 -- alpha-test fill first, then shadow triangles. So: single
    // cards, LOD 0 already cluster-merged, and SWV's resolution spacing.
    std::vector<TreeLodDetail> lods(5);
    auto set = [&](size_t i, float res, int maxLevel, float minRadius, int stride, float segments, float share,
                   float coverage, bool shadow)
    {
        TreeLodDetail& d = lods[i];
        d.resolution = res;
        d.maxBranchLevel = maxLevel;
        d.minBranchRadius = minRadius;
        d.sectionStride = stride;
        d.segmentFactor = segments;
        d.leafShare = share;
        d.leafCoverage = coverage;
        d.leafDouble = false;
        d.castShadow = shadow;
    };
    // LOD 0 and 1 cast no shadow (`lodnoshadow`): the cascades take LOD 2, the same crown at a
    // fraction of the fill
    set(0, 1.0f, 3, 0.012f, 1, 0.8f, 0.55f, 0.8f, false);
    set(1, 4.0f, 3, 0.03f, 2, 0.6f, 0.22f, 0.8f, false);
    set(2, 8.0f, 2, 0.06f, 3, 0.5f, 0.08f, 0.75f, true);
    set(3, 16.0f, 1, 0.12f, 4, 0.4f, 0.03f, 0.7f, true);
    // the last LOD carries the distance (the 2026-11-01 lesson): trunk and a few dozen cards
    set(4, 32.0f, 0, 0.0f, 6, 0.4f, 0.012f, 0.65f, true);
    // The far LODs pay in triangles more than in fill (2026-11-06, Everon from the air: 12,000
    // generated trees, nearly all on their last LOD, drew 3.1M triangles against 0.8M for the stock
    // trees and +1.6 ms of alpha test). So their cards are quads: a fitted 6-corner card is 8
    // triangles over its two faces, a quad 4, and the picture is the same -- the quad still covers
    // every texel of the sheet, it only lets the alpha test discard a little more. The last LOD of
    // an oak goes 286 -> 158 triangles, the one before it 838 -> 522. (Halving their card share as
    // well took the oak to 94, but fewer, larger cards turn edge-on and the crown reads thin.)
    lods[3].cardCorners = 4;
    lods[4].cardCorners = 4;
    return lods;
}
bool LoadTreeParamsJson(const std::string& json, TreeParams& out, std::string& error)
{
    cJSON* root = cJSON_Parse(json.c_str());
    if (!root || !cJSON_IsObject(root))
    {
        if (root)
            cJSON_Delete(root);
        error = "not a JSON object";
        return false;
    }
    TreeParams p = out;
    p.seed = static_cast<uint32_t>(ReadNumber(root, "seed", static_cast<float>(p.seed)));
    p.evergreen = ReadString(root, "type", p.evergreen ? "evergreen" : "deciduous") == "evergreen";
    const cJSON* bark = cJSON_GetObjectItemCaseSensitive(root, "bark");
    p.barkType = ReadString(bark, "type", p.barkType);
    const cJSON* branch = cJSON_GetObjectItemCaseSensitive(root, "branch");
    p.levels = std::clamp(static_cast<int>(ReadNumber(branch, "levels", static_cast<float>(p.levels))), 0, 3);
    for (int i = 0; i < 4; ++i)
    {
        TreeLevelParams& l = p.level[i];
        l.angle = ReadLevel(branch, "angle", i, l.angle);
        l.children = static_cast<int>(ReadLevel(branch, "children", i, static_cast<float>(l.children)));
        l.gnarliness = ReadLevel(branch, "gnarliness", i, l.gnarliness);
        l.length = ReadLevel(branch, "length", i, l.length);
        l.radius = ReadLevel(branch, "radius", i, l.radius);
        l.sections = std::max(1, static_cast<int>(ReadLevel(branch, "sections", i, static_cast<float>(l.sections))));
        l.segments = std::max(3, static_cast<int>(ReadLevel(branch, "segments", i, static_cast<float>(l.segments))));
        l.start = ReadLevel(branch, "start", i, l.start);
        l.taper = ReadLevel(branch, "taper", i, l.taper);
        l.twist = ReadLevel(branch, "twist", i, l.twist);
    }
    const cJSON* force = branch ? cJSON_GetObjectItemCaseSensitive(branch, "force") : nullptr;
    const cJSON* dir = force ? cJSON_GetObjectItemCaseSensitive(force, "direction") : nullptr;
    p.forceDirection = {ReadNumber(dir, "x", p.forceDirection.x), ReadNumber(dir, "y", p.forceDirection.y),
                        ReadNumber(dir, "z", p.forceDirection.z)};
    p.forceStrength = ReadNumber(force, "strength", p.forceStrength);
    const cJSON* leaves = cJSON_GetObjectItemCaseSensitive(root, "leaves");
    p.leafType = ReadString(leaves, "type", p.leafType);
    p.leafDouble = ReadString(leaves, "billboard", p.leafDouble ? "double" : "single") == "double";
    p.leafAngle = ReadNumber(leaves, "angle", p.leafAngle);
    p.leafCount = std::max(0, static_cast<int>(ReadNumber(leaves, "count", static_cast<float>(p.leafCount))));
    p.leafStart = ReadNumber(leaves, "start", p.leafStart);
    p.leafSize = ReadNumber(leaves, "size", p.leafSize);
    p.leafSizeVariance = ReadNumber(leaves, "sizeVariance", p.leafSizeVariance);
    const cJSON* engine = cJSON_GetObjectItemCaseSensitive(root, "engine");
    p.name = ReadString(engine, "name", p.name);
    p.targetHeight = ReadNumber(engine, "targetHeight", p.targetHeight);
    p.tipLeafShrink = ReadNumber(engine, "tipLeafShrink", p.tipLeafShrink);
    p.goldenAngle = ReadBool(engine, "goldenAngle", p.goldenAngle);
    p.collar = ReadNumber(engine, "collar", p.collar);
    p.mapType = ReadString(engine, "mapType", p.mapType);
    p.rootFlare = ReadNumber(engine, "rootFlare", p.rootFlare);
    p.rootFlareHeight = ReadNumber(engine, "rootFlareHeight", p.rootFlareHeight);
    p.rootFlareLobes = static_cast<int>(ReadNumber(engine, "rootFlareLobes", static_cast<float>(p.rootFlareLobes)));
    cJSON_Delete(root);
    out = std::move(p);
    return true;
}

std::vector<TreeVec3> FitCardOutline(const std::vector<uint8_t>& rgba, int width, int height, int corners)
{
    const std::vector<V3> quad{{0, 0, 0}, {1, 0, 0}, {1, 1, 0}, {0, 1, 0}};
    corners = std::clamp(corners, 3, 16);
    if (width <= 0 || height <= 0 || rgba.size() < static_cast<size_t>(width) * static_cast<size_t>(height) * 4u ||
        corners == 4)
        return quad;
    // Every covered texel's corners, in card space (y up from the bottom row).
    std::vector<std::pair<float, float>> pts;
    for (int r = 0; r < height; ++r)
    {
        int first = -1, last = -1;
        for (int c = 0; c < width; ++c)
            if (rgba[(static_cast<size_t>(r) * static_cast<size_t>(width) + static_cast<size_t>(c)) * 4u + 3u] >= 128)
            {
                if (first < 0)
                    first = c;
                last = c;
            }
        if (first < 0)
            continue;
        const float y0 = 1.0f - static_cast<float>(r + 1) / static_cast<float>(height);
        const float y1 = 1.0f - static_cast<float>(r) / static_cast<float>(height);
        const float x0 = static_cast<float>(first) / static_cast<float>(width);
        const float x1 = static_cast<float>(last + 1) / static_cast<float>(width);
        pts.push_back({x0, y0});
        pts.push_back({x0, y1});
        pts.push_back({x1, y0});
        pts.push_back({x1, y1});
    }
    if (pts.size() < 3)
        return quad;
    // Andrew's monotone chain: the convex hull, counter-clockwise
    std::sort(pts.begin(), pts.end());
    pts.erase(std::unique(pts.begin(), pts.end()), pts.end());
    auto cross = [](std::pair<float, float> o, std::pair<float, float> a, std::pair<float, float> b)
    { return (a.first - o.first) * (b.second - o.second) - (a.second - o.second) * (b.first - o.first); };
    std::vector<std::pair<float, float>> hull(2 * pts.size());
    size_t k = 0;
    for (size_t i = 0; i < pts.size(); ++i)
    {
        while (k >= 2 && cross(hull[k - 2], hull[k - 1], pts[i]) <= 0)
            --k;
        hull[k++] = pts[i];
    }
    for (size_t i = pts.size() - 1, t = k + 1; i > 0; --i)
    {
        while (k >= t && cross(hull[k - 2], hull[k - 1], pts[i - 1]) <= 0)
            --k;
        hull[k++] = pts[i - 1];
    }
    hull.resize(k - 1);
    std::vector<V3> poly;
    for (const auto& h : hull)
        poly.push_back({h.first, h.second, 0.0f});
    // Reduce to `corners` by removing, each time, the edge whose removal adds the least area:
    // its two neighbours are extended until they meet. The result still encloses the hull, so
    // no covered texel is ever cut off (a card must not clip its own leaves).
    while (static_cast<int>(poly.size()) > corners)
    {
        const size_t n = poly.size();
        float bestArea = 1e30f;
        size_t bestEdge = n;
        V3 bestPoint{};
        for (size_t e = 0; e < n; ++e)
        {
            const V3 a0 = poly[(e + n - 1) % n], a1 = poly[e];       // edge before
            const V3 b0 = poly[(e + 1) % n], b1 = poly[(e + 2) % n]; // edge after
            const V3 da = a1 - a0, db = b1 - b0;
            const float denom = da.x * db.y - da.y * db.x;
            if (std::fabs(denom) < 1e-9f)
                continue;
            const float t = ((b0.x - a0.x) * db.y - (b0.y - a0.y) * db.x) / denom;
            if (t < 1.0f)
                continue; // the neighbours diverge: they never meet beyond this edge
            const V3 x = a0 + da * t;
            // the triangle a1, x, b0 is what removing edge (a1, b0) adds
            const float added = 0.5f * std::fabs((x.x - a1.x) * (b0.y - a1.y) - (x.y - a1.y) * (b0.x - a1.x));
            // only inside the card: clamping a corner back in would cut covered texels off
            constexpr float eps = 1e-4f;
            if (added < bestArea && x.x >= -eps && x.x <= 1 + eps && x.y >= -eps && x.y <= 1 + eps)
            {
                bestArea = added;
                bestEdge = e;
                bestPoint = x;
            }
        }
        if (bestEdge == n)
            return quad;
        std::vector<V3> next;
        for (size_t i = 0; i < n; ++i)
        {
            if (i == bestEdge)
                next.push_back(bestPoint);
            else if (i == (bestEdge + 1) % n)
                continue;
            else
                next.push_back(poly[i]);
        }
        poly = std::move(next);
    }
    // Clamp the epsilon above back onto the card edge.
    for (V3& v : poly)
    {
        v.x = std::clamp(v.x, 0.0f, 1.0f);
        v.y = std::clamp(v.y, 0.0f, 1.0f);
    }
    return poly;
}

std::vector<float> EzTreeRngSequence(uint32_t seed, size_t count)
{
    Rng rng(seed);
    std::vector<float> out(count);
    for (float& v : out)
        v = rng.Random();
    return out;
}

float SolsticeLeafHalfWidth(int profile, float s)
{
    // s^a (1 - s)^b peaks at a / (a + b) (solstice-procgen foliage/leaf.rs, MIT)
    const float a = profile == 2 ? 0.45f : 0.6f, b = profile == 2 ? 1.2f : 0.9f;
    const float peak = a / (a + b);
    const float top = std::pow(peak, a) * std::pow(1.0f - peak, b);
    const float x = std::clamp(s, 0.0f, 1.0f);
    return 0.5f * std::pow(x, a) * std::pow(1.0f - x, b) / top;
}

void PrepareLeafTexture(std::vector<uint8_t>& rgba, int width, int height)
{
    if (width <= 0 || height <= 0 || rgba.size() < static_cast<size_t>(width) * static_cast<size_t>(height) * 4u)
        return;
    const size_t n = static_cast<size_t>(width) * static_cast<size_t>(height);
    std::vector<uint8_t> covered(n);
    for (size_t i = 0; i < n; ++i)
    {
        covered[i] = rgba[i * 4 + 3] >= 128 ? 1 : 0;
        rgba[i * 4 + 3] = covered[i] ? 255 : 0;
    }
    // Push colour outward a texel ring at a time (up to 16 rings, then the mean): the clear
    // texels take their covered neighbours' colour, so mips blend toward leaf, not background.
    std::array<double, 3> sum{};
    size_t count = 0;
    for (size_t i = 0; i < n; ++i)
        if (covered[i])
        {
            for (int c = 0; c < 3; ++c)
                sum[static_cast<size_t>(c)] += rgba[i * 4 + static_cast<size_t>(c)];
            ++count;
        }
    for (int pass = 0; pass < 16; ++pass)
    {
        std::vector<uint8_t> next = covered;
        bool changed = false;
        for (int y = 0; y < height; ++y)
            for (int x = 0; x < width; ++x)
            {
                const size_t i = static_cast<size_t>(y) * static_cast<size_t>(width) + static_cast<size_t>(x);
                if (covered[i])
                    continue;
                int acc[3] = {0, 0, 0}, m = 0;
                for (int dy = -1; dy <= 1; ++dy)
                    for (int dx = -1; dx <= 1; ++dx)
                    {
                        const int xx = x + dx, yy = y + dy;
                        if (xx < 0 || yy < 0 || xx >= width || yy >= height)
                            continue;
                        const size_t j = static_cast<size_t>(yy) * static_cast<size_t>(width) + static_cast<size_t>(xx);
                        if (!covered[j])
                            continue;
                        for (int c = 0; c < 3; ++c)
                            acc[c] += rgba[j * 4 + static_cast<size_t>(c)];
                        ++m;
                    }
                if (m == 0)
                    continue;
                for (int c = 0; c < 3; ++c)
                    rgba[i * 4 + static_cast<size_t>(c)] = static_cast<uint8_t>(acc[c] / m);
                next[i] = 1;
                changed = true;
            }
        covered.swap(next);
        if (!changed)
            break;
    }
    if (count == 0)
        return;
    for (size_t i = 0; i < n; ++i)
        if (!covered[i])
            for (int c = 0; c < 3; ++c)
                rgba[i * 4 + static_cast<size_t>(c)] =
                    static_cast<uint8_t>(sum[static_cast<size_t>(c)] / static_cast<double>(count));
}

MLOD::WriteModel BuildTreeModel(const TreeParams& params, const TreeBuildOptions& options, TreeReport* report,
                                const TreeSkeletonInput* external)
{
    Skeleton skeleton;
    if (external)
    {
        // an outside tree is not grown: its sprays already have their sizes (no tip shrink)
        TreeParams outside = params;
        outside.tipLeafShrink = 0.0f;
        skeleton = FromInput(*external);
        Finish(skeleton, outside, options.leafAnchorX, options.leafAnchorY, options.leafSpinDegrees);
    }
    else
    {
        Grower grower(params);
        skeleton = grower.Grow();
        Finish(skeleton, params, options.leafAnchorX, options.leafAnchorY, options.leafSpinDegrees);
    }

    WindScale ws;
    ws.reach = 0.0f;
    for (const SkelBranch& b : skeleton.branches)
        if (b.level > 0)
            ws.reach = std::max(ws.reach, b.pathStart + b.length);
    ws.reach = std::max(ws.reach, 0.5f);

    V3 crownCentre{};
    for (const SkelLeaf& l : skeleton.leaves)
        crownCentre = crownCentre + l.origin;
    if (!skeleton.leaves.empty())
        crownCentre = crownCentre * (1.0f / static_cast<float>(skeleton.leaves.size()));
    Crown crown;
    crown.centre = crownCentre;
    crown.bottom = 1e30f;
    crown.top = -1e30f;
    crown.radius = 0.0f;
    for (const SkelLeaf& l : skeleton.leaves)
    {
        crown.bottom = std::min(crown.bottom, l.origin.y);
        crown.top = std::max(crown.top, l.origin.y);
        crown.radius = std::max(crown.radius, std::hypot(l.origin.x - crownCentre.x, l.origin.z - crownCentre.z));
    }
    if (skeleton.leaves.empty())
        crown = Crown{};

    const std::vector<V3> outline = FitCardOutline(options.leafRgba, options.leafWidth, options.leafHeight,
                                                   options.leafRgba.empty() ? 4 : options.cardCorners);
    std::vector<TreeLodDetail> lods = options.lods.empty() ? DefaultTreeLods() : options.lods;
    for (size_t i = 0; i < lods.size(); ++i)
    {
        if (i < options.trunkSides.size() && options.trunkSides[i] > 0)
            lods[i].trunkSides = options.trunkSides[i];
        if (i < options.trunkStride.size() && options.trunkStride[i] > 0)
            lods[i].trunkStride = options.trunkStride[i];
        if (i < options.leafShare.size() && options.leafShare[i] > 0.0f)
            lods[i].leafShare = options.leafShare[i];
        if (i < options.leafCoverage.size() && options.leafCoverage[i] > 0.0f)
            lods[i].leafCoverage = options.leafCoverage[i];
        if (i < options.limbSides.size() && options.limbSides[i] > 0)
            lods[i].limbSides = options.limbSides[i];
    }
    const bool individual = options.individualLeaves && !options.singleLeafTexture.empty();
    if (individual && options.lods.empty())
    {
        // the individual-leaf level in front; every card level moves one step further out
        for (TreeLodDetail& d : lods)
            d.resolution *= 2.0f;
        TreeLodDetail leaves = lods.front();
        leaves.resolution = 1.0f;
        leaves.individual = true;
        leaves.castShadow = false;
        lods.insert(lods.begin(), leaves);
        if (options.leafThinLevels > 0)
        {
            // LEAF-THIN: [leaves 1, thinned 2, 4, ...] then the card levels beyond the last; each thinned level
            // takes the wood of the card level it stands in for
            std::vector<TreeLodDetail> chain{lods.front()};
            float res = 1.0f;
            const int levels = std::min(options.leafThinLevels, 4);
            for (int i = 1; i <= levels; ++i)
            {
                TreeLodDetail t = lods[std::min<size_t>(static_cast<size_t>(i), lods.size() - 1)];
                res *= 2.0f;
                t.resolution = res;
                t.individual = true;
                t.leafKeep = std::pow(0.5f, static_cast<float>(i));
                t.castShadow = false;
                chain.push_back(t);
            }
            for (size_t j = 1; j < lods.size(); ++j)
                if (lods[j].resolution > res)
                    chain.push_back(lods[j]);
            lods = std::move(chain);
        }
    }
    const std::vector<V3> singleOutline =
        individual ? FitCardOutline(options.singleLeafRgba, options.singleLeafWidth, options.singleLeafHeight,
                                    options.singleLeafRgba.empty() ? 4 : options.singleLeafCorners)
                   : std::vector<V3>{};

    TreeReport rep;
    rep.branches = static_cast<int>(skeleton.branches.size());
    rep.leaves = static_cast<int>(skeleton.leaves.size());
    rep.cardFill = PolygonArea(outline);

    std::vector<Fmt::MLOD::WriteProperty> props{{"map", params.mapType}, {"autocenter", "0"}};
    if (params.mapType != "bush")
        props.push_back({"dammage", "tree"});
    if (!options.licence.empty())
        props.push_back({"op_licence", options.licence});

    MLOD::WriteModel model;
    V3 lo{1e30f, 1e30f, 1e30f}, hi{-1e30f, -1e30f, -1e30f};
    for (const TreeLodDetail& d : lods)
    {
        LodBuilder b;
        b.flip = !options.outwardNormals;
        TreeLodReport lr;
        lr.resolution = options.baseResolution * d.resolution;
        lr.woodTriangles = MeshWood(b, skeleton, params, options, d, ws);
        const std::vector<Card> cards = LeafCards(skeleton, d, ws, crown);
        // a far LOD may cut its cards with fewer corners: triangles, not fill, are its cost
        const std::vector<V3> lodOutline =
            (d.cardCorners > 0 && !options.leafRgba.empty() && d.cardCorners != options.cardCorners)
                ? FitCardOutline(options.leafRgba, options.leafWidth, options.leafHeight, d.cardCorners)
                : outline;
        if (d.individual && individual)
        {
            TreeLodDetail sprays = d;
            sprays.leafShare = std::clamp(options.individualShare, 0.01f, 1.0f);
            sprays.leafCoverage = 1.0f;
            MeshIndividualLeaves(b, LeafCards(skeleton, sprays, ws, crown), singleOutline, crown, options, lr,
                                 d.leafKeep);
            if (options.hybridCardShare > 0.0f)
            {
                TreeLodDetail body = d;
                body.leafShare = std::clamp(options.hybridCardShare, 0.01f, 1.0f);
                MeshLeaves(b, LeafCards(skeleton, body, ws, crown), lodOutline, crownCentre, params, options, body, lr);
            }
        }
        else
            MeshLeaves(b, cards, lodOutline, crownCentre, params, options, d, lr);
        // SEASON-LEAVES: an evergreen crown keeps its needles through autumn and winter -- an evergreen
        // preset, or any tree wearing ez-tree's pine needles (a stone pine grown on a broadleaf frame).
        // Leaf faces are told from bark by their texture, so only when the two are named apart.
        const bool evergreenLeaves = params.evergreen || params.leafType == "pine";
        if (evergreenLeaves && !options.leafTexture.empty() && options.leafTexture != options.barkTexture)
            for (Fmt::MLOD::WriteFace& f : b.lod.faces)
                if (f.texture == options.leafTexture ||
                    (!options.singleLeafTexture.empty() && f.texture == options.singleLeafTexture))
                    for (int k = 0; k < f.vertexCount; ++k)
                        f.vertices[k].u1 += kEvergreenPhaseMark;
        GroupFacesByTexture(b.lod);
        lr.triangles = static_cast<int>(b.lod.faces.size());
        b.lod.resolution = lr.resolution;
        b.lod.secondUVChannel = true;
        b.lod.properties = props;
        if (!d.castShadow)
            b.lod.properties.push_back({"lodnoshadow", "1"});
        // bounds of LOD 0 (the merged cards of coarser LODs may reach a little further)
        for (const auto& pt : b.lod.points)
        {
            if (!model.lods.empty())
                break;
            lo = {std::min(lo.x, pt.position.x), std::min(lo.y, pt.position.y), std::min(lo.z, pt.position.z)};
            hi = {std::max(hi.x, pt.position.x), std::max(hi.y, pt.position.y), std::max(hi.z, pt.position.z)};
        }
        rep.lods.push_back(lr);
        model.lods.push_back(std::move(b.lod));
    }
    rep.boundsMin = lo;
    rep.boundsMax = hi;
    rep.height = hi.y;

    if (options.gameplayLods && !skeleton.branches.empty())
    {
        const SkelBranch& trunk = skeleton.branches.front();
        const V3 base = trunk.sections.front().origin;
        const float trunkRadius = std::max(trunk.sections.front().radius * 1.1f, 0.12f);
        // where the crown starts: the lowest child of the trunk
        float crownBase = hi.y * 0.35f;
        for (const SkelBranch& b : skeleton.branches)
            if (b.level == 1 && !b.continuation)
                crownBase = std::min(crownBase, b.sections.front().origin.y);
        crownBase = std::max(crownBase, std::min(2.0f, hi.y * 0.5f));
        const bool bush = params.mapType == "bush";

        Fmt::MLOD::WriteLod geometry;
        geometry.resolution = 1.0e13f;
        if (bush)
            ConvexPrism(geometry, {(lo.x + hi.x) * 0.5f, 0, (lo.z + hi.z) * 0.5f}, (hi.x - lo.x) * 0.3f,
                        (hi.z - lo.z) * 0.3f, std::max(lo.y, 0.0f), hi.y * 0.8f, 8, "Component01");
        else
            ConvexPrism(geometry, base, trunkRadius, trunkRadius, base.y - 0.3f, crownBase, 8, "Component01");
        geometry.mass.assign(geometry.points.size(), options.geometryMass / static_cast<float>(geometry.points.size()));
        geometry.properties = props;
        geometry.properties.push_back({"canocclude", "0"});
        model.lods.push_back(std::move(geometry));

        // View Geometry: AI does not see through a crown (it did not through the stock ones)
        Fmt::MLOD::WriteLod view;
        view.resolution = 6.0e15f;
        ConvexPrism(view, crownCentre, (hi.x - lo.x) * 0.3f, (hi.z - lo.z) * 0.3f,
                    bush ? std::max(lo.y, 0.0f) : crownBase + 0.5f, hi.y - 0.5f, 8, "Component01");
        model.lods.push_back(std::move(view));

        // Fire Geometry: the trunk stops bullets, the leaves do not
        Fmt::MLOD::WriteLod fire;
        fire.resolution = 7.0e15f;
        if (bush)
            ConvexPrism(fire, base, 0.1f, 0.1f, 0.0f, std::max(0.4f, hi.y * 0.3f), 6, "Component01");
        else
            ConvexPrism(fire, base, trunkRadius * 1.1f, trunkRadius * 1.1f, base.y - 0.3f,
                        crownBase + (hi.y - crownBase) * 0.5f, 8, "Component01");
        model.lods.push_back(std::move(fire));
    }
    if (report)
        *report = std::move(rep);
    return model;
}

} // namespace Poseidon::Asset::Formats::Procedural
