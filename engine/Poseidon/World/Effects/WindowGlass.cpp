// SPDX-License-Identifier: GPL-3.0-or-later
// WGR_WINDOW_GLASS: breakable building window panes. See WindowGlass.hpp.
#include <Poseidon/World/Effects/WindowGlass.hpp>

#include <Poseidon/Audio/SoundScene.hpp>
#include <Poseidon/Core/Global.hpp>
#include <Poseidon/Foundation/Framework/Log.hpp>
#include <Poseidon/Graphics/Rendering/Effects/Smokes.hpp>
#include <Poseidon/Graphics/Rendering/Shape/Shape.hpp>
#include <Poseidon/Graphics/Textures/PAADecoder.hpp>
#include <Poseidon/Graphics/Textures/TextureBank.hpp>
#include <Poseidon/Graphics/Textures/WindowGlassRule.hpp>
#include <Poseidon/IO/FileServer.hpp>
#include <Poseidon/IO/ParamFileExt.hpp>
#include <Poseidon/IO/Streams/QBStream.hpp>
#include <Poseidon/IO/Streams/QStream.hpp>
#include <Poseidon/World/Entities/Vehicles/House.hpp>
#include <Poseidon/World/Scene/Object.hpp>
#include <Poseidon/World/Terrain/Landscape.hpp>
#include <Poseidon/World/World.hpp>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace Poseidon::WindowGlass
{
namespace
{
// A round takes out about one pane (the cafe's are ~0.9 x 1.8 m): what is left of a tall pane
// beyond the sphere stays in the frame as a shard, which is what a shot-out window looks like.
constexpr float BulletBreakRadius = 0.6f;
constexpr size_t MaxBreaksPerBuilding = 32;
constexpr size_t MaxBreaks = 512;
// The pane is usually a few centimetres behind the wall's outer face, inside the fire geometry's
// box: the round's segment, cut at its first solid contact, is carried on this far for the glass.
constexpr float PastSolid = 0.5f;

struct AlphaPlane
{
    int w = 0, h = 0;
    std::vector<uint8_t> a;
    bool pane = false; //!< WindowGlassRule::PaneTexture
};

struct PaneTri
{
    Vector3 a, b, c;
    float ua, va, ub, vb, uc, vc;
    const AlphaPlane* alpha;
};

struct ShapePanes
{
    const Shape* lod = nullptr;
    int faces = 0;
    std::vector<PaneTri> tris;
};

struct Entry
{
    std::vector<Break> breaks;
};

std::mutex g_mutex;
std::unordered_map<std::string, std::unique_ptr<AlphaPlane>> g_alpha; // by texture name
std::unordered_map<const LODShape*, ShapePanes> g_panes;
std::unordered_map<const Object*, Entry> g_breaks;
size_t g_breakCount = 0;
int g_brokenPanes = 0;

// Positional, not GRandGen's sequential stream: that stream is part of the simulation hash, and
// only the clients that see the pane draw from here (RFG-158's PlayBreakSound says the same).
uint32_t Hash(uint32_t x)
{
    x ^= x >> 16;
    x *= 0x7feb352du;
    x ^= x >> 15;
    x *= 0x846ca68bu;
    x ^= x >> 16;
    return x;
}
uint32_t Seed(Vector3Par p)
{
    return Hash(uint32_t(int(std::floor(p.X() * 16.0f))) ^ Hash(uint32_t(int(std::floor(p.Y() * 16.0f))) * 3u) ^
           Hash(uint32_t(int(std::floor(p.Z() * 16.0f))) * 7u));
}
float Unit(uint32_t& state)
{
    state = Hash(state + 0x9e3779b9u);
    return float(state & 0xffffffu) / float(0x1000000);
}

std::string Lower(const char* s)
{
    std::string out(s ? s : "");
    for (char& c : out)
        c = c == '\\' ? '/' : static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

std::string_view StemOf(std::string_view path)
{
    if (const auto slash = path.find_last_of('/'); slash != std::string_view::npos)
        path.remove_prefix(slash + 1);
    if (const auto dot = path.find_last_of('.'); dot != std::string_view::npos)
        path = path.substr(0, dot);
    return path;
}

// The texture's top mip alpha, decoded once (only Blend textures: a DXT1 frame never is), and
// whether the shared rule calls it a pane. The same histogram the renderer's classifier reads.
const AlphaPlane* AlphaOf(Texture* texture)
{
    if (!texture || !texture->Name())
        return nullptr;
    const std::string name = texture->Name();
    if (auto it = g_alpha.find(name); it != g_alpha.end())
        return it->second->pane ? it->second.get() : nullptr;
    auto plane = std::make_unique<AlphaPlane>();
    if (texture->GetAlphaClass() == AlphaStats::Blend)
    {
        QIFStream in;
        GFileServer->Open(in, name.c_str());
        const int size = in.fail() ? 0 : in.rest();
        if (size > 0)
        {
            std::vector<char> data(static_cast<size_t>(size));
            in.read(data.data(), size);
            const bool isPaa = !name.empty() && (name.back() == 'a' || name.back() == 'A');
            const DecodedImage img = DecodePAABuffer(data.data(), data.size(), isPaa);
            if (img.valid())
            {
                plane->w = img.width;
                plane->h = img.height;
                plane->a.resize(size_t(img.width) * size_t(img.height));
                for (size_t i = 0; i < plane->a.size(); ++i)
                    plane->a[i] = img.rgba[i * 4 + 3];
                const AlphaStats stats = ClassifyAlphaSamples(plane->a.data(), plane->a.size(), 1);
                const std::string lower = Lower(name.c_str());
                plane->pane = WindowGlassRule::PaneTexture(StemOf(lower), stats.kind == AlphaStats::Blend, stats.aMin,
                                                          float(stats.pctClear), float(stats.pctOpaque));
            }
        }
    }
    if (!plane->pane)
        plane->a.clear();
    else
        LOG_INFO(World, "WindowGlass: pane texture {} ({}x{})", name, plane->w, plane->h);
    const AlphaPlane* result = plane->pane ? plane.get() : nullptr;
    g_alpha.emplace(name, std::move(plane));
    return result;
}

float AlphaAt(const AlphaPlane& plane, float u, float v)
{
    u -= std::floor(u);
    v -= std::floor(v);
    const int x = std::clamp(int(u * float(plane.w)), 0, plane.w - 1);
    const int y = std::clamp(int(v * float(plane.h)), 0, plane.h - 1);
    return float(plane.a[size_t(y) * size_t(plane.w) + size_t(x)]) / 255.0f;
}

// The pane triangles of the finest visual LOD, model space, once per shape.
const ShapePanes* PanesOf(LODShape* shape)
{
    if (!shape || shape->NLevels() <= 0)
        return nullptr;
    Shape* lod = shape->Level(0);
    if (!lod)
        return nullptr;
    auto it = g_panes.find(shape);
    if (it != g_panes.end() && it->second.lod == lod && it->second.faces == lod->NFaces())
        return it->second.tris.empty() ? nullptr : &it->second;
    ShapePanes panes;
    panes.lod = lod;
    panes.faces = lod->NFaces();
    for (Offset o = lod->BeginFaces(); o < lod->EndFaces(); lod->NextFace(o))
    {
        const Poly& face = lod->Face(o);
        if (face.N() < 3)
            continue;
        const AlphaPlane* alpha = AlphaOf(face.GetTexture());
        if (!alpha)
            continue;
        const int i0 = face.GetVertex(0);
        for (int k = 1; k + 1 < face.N(); ++k)
        {
            const int i1 = face.GetVertex(k), i2 = face.GetVertex(k + 1);
            panes.tris.push_back({lod->Pos(i0), lod->Pos(i1), lod->Pos(i2), lod->U(i0), lod->V(i0), lod->U(i1),
                                  lod->V(i1), lod->U(i2), lod->V(i2), alpha});
        }
    }
    auto& stored = g_panes[shape] = std::move(panes);
    return stored.tris.empty() ? nullptr : &stored;
}

bool IsBuilding(const Object& obj)
{
    return obj.Static() && !obj.IsDestroyed() && obj.GetShape() &&
           (dyn_cast<const Building>(&obj) || obj.GetType() == Primary);
}

void AddBreak(const Object* obj, const Break& b)
{
    Entry& entry = g_breaks[obj];
    if (entry.breaks.size() >= MaxBreaksPerBuilding || g_breakCount >= MaxBreaks)
        return;
    entry.breaks.push_back(b);
    ++g_breakCount;
}

void PlayShatter(Vector3Par pos, float volume)
{
    if (!GSoundScene)
        return;
    uint32_t state = Seed(pos);
    // The game's own glass sound (Sound.pbo objects\glass.wss), which no 2001 config uses. Resolved like a
    // config sound (sound\ prefix, .wss): the bare "objects\glass" was never found, so panes broke silently.
    static const RString glassSound = GetSoundName("objects\\glass");
    IWave* sound = GSoundScene->OpenAndPlayOnce(glassSound, pos, VZero, volume, 0.9f + 0.2f * Unit(state));
    if (sound)
    {
        GSoundScene->SimulateSpeedOfSound(sound);
        GSoundScene->AddSound(sound);
    }
}

// Shards: small pale flakes, thrown along the round (or out of the blast) and falling, glinting
// as they turn (the billboard's colour curve), gone in a second or two.
void ThrowShards(Vector3Par pos, Vector3Par push, int count)
{
    static LODShapeWithShadow* puff = Shapes.New(GetShapeName("cl_basic"), false, false);
    if (!puff || !GLOB_WORLD)
        return;
    uint32_t state = Seed(pos) ^ 0x51ed270bu;
    for (int i = 0; i < count; ++i)
    {
        const Vector3 jitter(Unit(state) - 0.5f, Unit(state) - 0.3f, Unit(state) - 0.5f);
        const Vector3 vel = push * (0.6f + 0.8f * Unit(state)) + jitter * 3.0f;
        const float size = 0.015f + 0.035f * Unit(state);
        const float tone = 0.75f + 0.25f * Unit(state);
        AutoArray<float> sizes;
        sizes.Add(size);
        sizes.Add(size);
        AutoArray<Color> colors;
        colors.Add(Color(0.80f * tone, 0.88f * tone, 0.92f * tone, 0.9f));
        colors.Add(Color(0.95f, 0.97f, 1.0f, 0.75f));
        colors.Add(Color(0.70f * tone, 0.78f * tone, 0.82f * tone, 0.0f));
        AutoArray<float> phase;
        phase.Add(0.0f);
        GLOB_WORLD->AddCloudlet(new CParticle(puff, "", PT_Billboard, 1000.0f, 1.0f + 1.2f * Unit(state), pos, vel,
                                              Unit(state) * 2.0f - 1.0f, 2.5f, 0.0f, 0.05f, sizes, colors, phase,
                                              1000.0f, 0.0f, "", ""));
    }
}

template <typename Fn> void ForBuildingsNear(Vector3Par a, Vector3Par b, float radius, Fn&& fn)
{
    if (!GLandscape)
        return;
    int xMin, xMax, zMin, zMax;
    ObjRadiusRectangle(xMin, xMax, zMin, zMax, a, b, radius);
    for (int x = xMin; x <= xMax; ++x)
        for (int z = zMin; z <= zMax; ++z)
        {
            const ObjectList& list = GLandscape->GetObjects(z, x);
            for (int i = 0; i < list.Size(); ++i)
                if (Object* obj = list[i]; obj && IsBuilding(*obj))
                    fn(*obj);
        }
}
} // namespace

bool Enabled()
{
    static const bool on = []
    {
        // On by default since 2026-11-04 (owner: the cafe's windows should break); WGR_WINDOW_GLASS=0 = off.
        const char* v = std::getenv("WGR_WINDOW_GLASS");
        return !(v && *v && std::atoi(v) == 0);
    }();
    return on;
}

namespace
{
WindowGlassRule::V3 V(Vector3Par p) { return {p.X(), p.Y(), p.Z()}; }
} // namespace

bool SegmentTriangle(Vector3Par p, Vector3Par q, Vector3Par a, Vector3Par b, Vector3Par c, float& t, float& u, float& v)
{
    return WindowGlassRule::SegmentTriangle(V(p), V(q), V(a), V(b), V(c), t, u, v);
}

bool InsideBreak(const std::vector<Break>& breaks, Vector3Par point, float margin)
{
    for (const Break& b : breaks)
        if (WindowGlassRule::InsideSphere(V(point), {b.x, b.y, b.z}, b.radius, margin))
            return true;
    return false;
}

int BreakAlongSegment(Vector3Par from, Vector3Par to, const AmmoType* type)
{
    (void)type;
    if (!Enabled())
        return 0;
    const Vector3 seg = to - from;
    const float len = seg.Size();
    if (len < 1e-4f)
        return 0;
    const Vector3 end = to + seg * (PastSolid / len);
    std::lock_guard<std::mutex> lock(g_mutex);
    Object* best = nullptr;
    float bestT = 2.0f;
    Vector3 bestHit;
    ForBuildingsNear(from, end, 0.0f,
                     [&](Object& obj)
                     {
                         LODShape* shape = obj.GetShape();
                         // Bounding sphere first: almost every building near a round is not on its path.
                         const Vector3 c = obj.Position();
                         const Vector3 d = end - from;
                         const float tc = std::clamp((c - from).DotProduct(d) / std::max(d.SquareSize(), 1e-6f), 0.0f, 1.0f);
                         const float r = shape->BoundingSphere();
                         if ((from + d * tc - c).SquareSize() > r * r)
                             return;
                         const ShapePanes* panes = PanesOf(shape);
                         if (!panes)
                             return;
                         // WGR_WINDOW_GLASS_TRACE=1: every round that passes a building with panes.
                         static const bool trace = []
                         {
                             const char* v = std::getenv("WGR_WINDOW_GLASS_TRACE");
                             return v && *v == '1';
                         }();
                         static int traced = 0;
                         if (trace && traced++ < 200)
                             LOG_INFO(World, "WindowGlass trace: {} round [{:.2f} {:.2f} {:.2f}] -> [{:.2f} {:.2f} {:.2f}]",
                                      static_cast<const char*>(obj.GetDebugName()), from.X(), from.Y(), from.Z(),
                                      end.X(), end.Y(), end.Z());
                         const Matrix4 inv = obj.Transform().InverseScaled();
                         const Vector3 p = inv.FastTransform(from);
                         const Vector3 q = inv.FastTransform(end);
                         const auto known = g_breaks.find(&obj);
                         for (const PaneTri& tri : panes->tris)
                         {
                             float t, u, v;
                             if (!SegmentTriangle(p, q, tri.a, tri.b, tri.c, t, u, v) || t >= bestT)
                                 continue;
                             const float w = 1.0f - u - v;
                             const float tu = tri.ua * w + tri.ub * u + tri.uc * v;
                             const float tv = tri.va * w + tri.vb * u + tri.vc * v;
                             if (WindowGlassRule::TexelGlassWeight(AlphaAt(*tri.alpha, tu, tv)) < 0.5f)
                                 continue; // the wall or the frame of a facade that carries its panes
                             const Vector3 hit = obj.Transform().FastTransform(tri.a + (tri.b - tri.a) * u + (tri.c - tri.a) * v);
                             if (known != g_breaks.end() && InsideBreak(known->second.breaks, hit, 0.85f))
                                 continue; // already gone: the round flies through the hole
                             bestT = t;
                             best = &obj;
                             bestHit = hit;
                         }
                     });
    if (!best)
        return 0;
    AddBreak(best, {bestHit.X(), bestHit.Y(), bestHit.Z(), BulletBreakRadius});
    ++g_brokenPanes;
    PlayShatter(bestHit, 1.0f);
    ThrowShards(bestHit, seg * (12.0f / len), 18);
    static int logged = 0;
    if (logged++ < 64)
        LOG_INFO(World, "WindowGlass: round broke a pane of {} at [{:.2f}, {:.2f}, {:.2f}]",
                 static_cast<const char*>(best->GetDebugName()), bestHit.X(), bestHit.Y(), bestHit.Z());
    return 1;
}

int BreakInRadius(Vector3Par centre, float radius, const AmmoType* type)
{
    (void)type;
    if (!Enabled() || radius <= 0.0f)
        return 0;
    std::lock_guard<std::mutex> lock(g_mutex);
    int buildings = 0;
    int bursts = 0;
    ForBuildingsNear(centre, centre, radius,
                     [&](Object& obj)
                     {
                         const float r = obj.GetShape()->BoundingSphere();
                         if ((obj.Position() - centre).SquareSize() > (r + radius) * (r + radius))
                             return;
                         const ShapePanes* panes = PanesOf(obj.GetShape());
                         if (!panes)
                             return;
                         // Does the blast reach any of its glass?
                         bool reached = false;
                         for (const PaneTri& tri : panes->tris)
                         {
                             const Vector3 mid = obj.Transform().FastTransform((tri.a + tri.b + tri.c) * (1.0f / 3.0f));
                             if ((mid - centre).SquareSize() < radius * radius)
                             {
                                 if (!reached && bursts < 6)
                                 {
                                     const Vector3 out = mid - centre;
                                     const float d = std::max(out.Size(), 0.1f);
                                     ThrowShards(mid, out * (8.0f / d), 12);
                                     ++bursts;
                                 }
                                 reached = true;
                                 break;
                             }
                         }
                         if (!reached)
                             return;
                         auto known = g_breaks.find(&obj);
                         if (known != g_breaks.end())
                             for (const Break& b : known->second.breaks)
                                 if (b.radius >= radius && (Vector3(b.x, b.y, b.z) - centre).SquareSize() < 0.01f)
                                     return; // this blast's sphere is already there
                         AddBreak(&obj, {centre.X(), centre.Y(), centre.Z(), radius});
                         ++buildings;
                         ++g_brokenPanes;
                     });
    if (buildings > 0)
    {
        PlayShatter(centre, 1.0f);
        LOG_INFO(World, "WindowGlass: blast r {:.1f} m at [{:.1f}, {:.1f}, {:.1f}] broke glass of {} building(s)", radius,
                 centre.X(), centre.Y(), centre.Z(), buildings);
    }
    return buildings;
}

void Collect(std::vector<float>& out, Vector3Par camera, size_t maxCount)
{
    out.clear();
    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_breakCount == 0)
        return;
    std::vector<std::pair<float, const Break*>> all;
    all.reserve(g_breakCount);
    for (const auto& [obj, entry] : g_breaks)
        for (const Break& b : entry.breaks)
        {
            const float dx = b.x - camera.X(), dy = b.y - camera.Y(), dz = b.z - camera.Z();
            all.emplace_back(std::max(0.0f, std::sqrt(dx * dx + dy * dy + dz * dz) - b.radius), &b);
        }
    const size_t n = std::min(maxCount, all.size());
    std::partial_sort(all.begin(), all.begin() + n, all.end(),
                      [](const auto& l, const auto& r) { return l.first < r.first; });
    for (size_t i = 0; i < n; ++i)
    {
        const Break& b = *all[i].second;
        out.insert(out.end(), {b.x, b.y, b.z, b.radius});
    }
}

void Reset()
{
    std::lock_guard<std::mutex> lock(g_mutex);
    g_breaks.clear();
    g_panes.clear();
    g_breakCount = 0;
    g_brokenPanes = 0;
}

int BrokenPanes()
{
    std::lock_guard<std::mutex> lock(g_mutex);
    return g_brokenPanes;
}

} // namespace Poseidon::WindowGlass
