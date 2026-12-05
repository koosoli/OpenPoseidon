// AI-SIGHT: see AISight.hpp for what and why.

#include <Poseidon/AI/AISight.hpp>

#include <Poseidon/Core/Global.hpp>
#include <Poseidon/Foundation/Framework/Log.hpp>
#include <Poseidon/Graphics/Rendering/Lighting/Lights.hpp>
#include <Poseidon/Graphics/Textures/TextureBank.hpp>
#include <Poseidon/Graphics/Rendering/Shape/Shape.hpp>
#include <Poseidon/World/Entities/Infantry/SoldierOld.hpp>
#include <Poseidon/World/Scene/Scene.hpp>
#include <Poseidon/World/Terrain/Landscape.hpp>
#include <Poseidon/World/Weather/SnowField.hpp>

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <array>
#include <string>
#include <unordered_map>
#include <vector>

namespace Poseidon::AISight
{
namespace
{
bool EnvFlag(const char* name)
{
    const char* v = std::getenv(name);
    return v != nullptr && v[0] != '\0' && v[0] != '0';
}

float EnvFloat(const char* name, float def, float lo, float hi)
{
    const char* v = std::getenv(name);
    if (v == nullptr || v[0] == '\0')
        return def;
    const float f = std::strtof(v, nullptr);
    return std::isfinite(f) ? std::clamp(f, lo, hi) : def;
}

float Smoothstep(float e0, float e1, float x)
{
    const float t = std::clamp((x - e0) / (e1 - e0), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

uint64_t NowNs()
{
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
            .count());
}

bool ContainsNoCase(const char* hay, const char* needle)
{
    if (hay == nullptr)
        return false;
    const size_t n = std::strlen(needle);
    for (const char* h = hay; *h != '\0'; ++h)
    {
        size_t i = 0;
        while (i < n && h[i] != '\0' && std::tolower(static_cast<unsigned char>(h[i])) == needle[i])
            ++i;
        if (i == n)
            return true;
    }
    return false;
}

bool EqualsNoCase(const char* a, const char* b)
{
    for (; *a != '\0' && *b != '\0'; ++a, ++b)
        if (std::tolower(static_cast<unsigned char>(*a)) != std::tolower(static_cast<unsigned char>(*b)))
            return false;
    return *a == *b;
}

// ---------------------------------------------------------------------------------------------
// The renderer's grass map, on the CPU. Mirrors TerrainWgpu.cpp (grass-capable terrain layers:
// CfgSurfaces class Grass/GrassAbel/GrassHigh on any quadrant, or a grassy texture name; every
// layer when nothing classifies) and grass.wgsl grass_edge_presence (bilinear cell weights,
// blocked by water/road/track/hard objects/forest, smoothstep(0.30, 0.95)). The edge-wander
// noise and the blade hashes are left out: the AI needs coverage, not blades, and the blade grid
// is snapped to the camera. Arma/Enfusion authored clutter masks are not mirrored (OFP worlds
// have none).
// ---------------------------------------------------------------------------------------------
constexpr uint32_t kGeoGrassBlocked = 0x00000c7bu; // waterDepth|road|track|hardObjects|forestInner|forestOuter

class GameField final : public Field
{
public:
    void Refresh()
    {
        const Landscape* land = GLandscape;
        _land = land;
        if (land == nullptr)
            return;
        const int layers = land->GetNTextures();
        if (land == _builtFor && layers == static_cast<int>(_grassLayer.size()))
            return;
        _builtFor = land;
        _grassLayer.assign(static_cast<size_t>(layers), 0);
        int resolvedLayers = 0;
        bool any = false;
        for (int i = 0; i < layers; ++i)
        {
            bool grass = false;
            if (const SurfaceInfo* const* q = land->GetTextureQuadrants(i))
            {
                for (int k = 0; k < 4; ++k)
                {
                    const SurfaceInfo* s = q[k];
                    if (s == nullptr || s->_class.GetLength() == 0)
                        continue;
                    ++resolvedLayers;
                    const char* cls = s->_class.Data();
                    grass |= EqualsNoCase(cls, "Grass") || EqualsNoCase(cls, "GrassAbel") ||
                             EqualsNoCase(cls, "GrassHigh");
                }
            }
            if (const Texture* t = land->GetTexture(i))
            {
                const char* n = t->Name();
                grass |= ContainsNoCase(n, "grass") || ContainsNoCase(n, "trava") || ContainsNoCase(n, "louka") ||
                         ContainsNoCase(n, "meadow") || ContainsNoCase(n, "pasture");
            }
            _grassLayer[static_cast<size_t>(i)] = grass ? 1 : 0;
            any |= grass;
        }
        if (!any && (resolvedLayers == 0 || layers == 1) && layers > 0)
            std::fill(_grassLayer.begin(), _grassLayer.end(), 1);
        LOG_INFO(AI, "AI-SIGHT: grass map {} of {} terrain layers grass-capable",
                 std::count(_grassLayer.begin(), _grassLayer.end(), 1), layers);
    }

    float GroundY(float x, float z) const override { return _land ? _land->SurfaceY(x, z) : 0.0f; }

    float GrassCover(float x, float z) const override
    {
        if (_land == nullptr)
            return 0.0f;
        const float invGrid = _land->GetInvLandGrid();
        const int ox = static_cast<int>(std::floor(x * invGrid)), oz = static_cast<int>(std::floor(z * invGrid));
        if (Blocked(ox, oz))
            return 0.0f;
        const float gx = x * invGrid - 0.5f, gz = z * invGrid - 0.5f;
        const int cx = static_cast<int>(std::floor(gx)), cz = static_cast<int>(std::floor(gz));
        const float fx = gx - cx, fz = gz - cz;
        const float w00 = Weight(cx, cz), w10 = Weight(cx + 1, cz), w01 = Weight(cx, cz + 1),
                    w11 = Weight(cx + 1, cz + 1);
        const float sum = w00 + w10 + w01 + w11;
        float presence;
        if (sum >= 3.999f)
            presence = 1.0f;
        else if (sum <= 0.001f)
            return 0.0f;
        else
        {
            const float b = (w00 + (w10 - w00) * fx) + ((w01 + (w11 - w01) * fx) - (w00 + (w10 - w00) * fx)) * fz;
            presence = Smoothstep(0.30f, 0.95f, b);
        }
        // The near ring keeps a blade where hash < presence^2 (grass.wgsl cs_place).
        return presence * presence;
    }

    float SnowDepth(float x, float z) const override
    {
        const SnowField& snow = GSnow();
        const float surface = snow.SurfaceDepthAt(x, z);
        if (surface <= 0.0f)
            return 0.0f;
        // terrain.wgsl snow_drift: the drawn cover is 90-100 % of the CPU depth.
        const float drift = 0.90f + 0.05f * std::sin(x * 0.37f + z * 0.81f) + 0.05f * std::sin(x * 1.73f - z * 0.79f);
        return std::max(0.0f, surface - snow.BaseDepthAt(x, z) * (1.0f - drift));
    }

    float MaxSnowDepth() const override
    {
        const SnowField& snow = GSnow();
        if (!snow.CoverActive())
            return 0.0f;
        return std::max(snow.enabled ? snow.Depth() : 0.0f, snow.EffSnowlineEnabled() ? snow.snowlineDepth : 0.0f);
    }

private:
    bool Blocked(int x, int z) const
    {
        const int n = _land->GetLandRange();
        if (x < 0 || z < 0 || x >= n || z >= n)
            return true;
        return (_land->GetGeography(x, z).packed & kGeoGrassBlocked) != 0;
    }
    float Weight(int x, int z) const
    {
        const int n = _land->GetLandRange();
        x = std::clamp(x, 0, n - 1);
        z = std::clamp(z, 0, n - 1);
        if (Blocked(x, z))
            return 0.0f;
        const int layer = _land->GetTexture(z, x);
        return layer >= 0 && layer < static_cast<int>(_grassLayer.size()) && _grassLayer[static_cast<size_t>(layer)]
                   ? 1.0f
                   : 0.0f;
    }

public:
    // TREE-CROWNS: the 2001 View Geometry of a single tree is often a trunk and a small box, while the crown the
    // renderer draws (Grove Singles: dense spruce, pine, low-branched broadleaf, big bushes) hides a man completely.
    // Each single tree / bush near the line is a vertical ellipsoid inscribed in its model's box (a tree's crown from a
    // quarter of its height, a conifer's from a tenth, a bush's from the ground), with an extinction per metre by kind.
    // Pure function of the world's objects and their model names: the same on every machine.
    struct Crown
    {
        Vector3 c;
        float rh, rv, k;
    };
    void PrepareCrowns(Vector3Par a, Vector3Par b)
    {
        _crowns.clear();
        if (_land == nullptr)
            return;
        const float grid = _land->GetLandGrid();
        const int n = _land->GetLandRange();
        const Vector3 d = b - a;
        const float len = d.Size();
        const int steps = std::max(1, static_cast<int>(len / (grid * 0.5f)));
        int lastX = -9999, lastZ = -9999;
        _cells.clear();
        for (int i = 0; i <= steps; ++i)
        {
            const Vector3 q = a + d * (static_cast<float>(i) / steps);
            const int cx = static_cast<int>(std::floor(q.X() / grid)), cz = static_cast<int>(std::floor(q.Z() / grid));
            if (cx == lastX && cz == lastZ)
                continue;
            lastX = cx;
            lastZ = cz;
            for (int ox = -1; ox <= 1; ++ox)
                for (int oz = -1; oz <= 1; ++oz)
                {
                    const int x = cx + ox, z = cz + oz;
                    if (x < 0 || z < 0 || x >= n || z >= n)
                        continue;
                    const int key = z * n + x;
                    if (std::find(_cells.begin(), _cells.end(), key) != _cells.end())
                        continue;
                    _cells.push_back(key);
                    const ObjectList& list = _land->GetObjects(z, x);
                    for (int j = 0; j < list.Size(); ++j)
                        Consider(list[j], a, d, len);
                }
        }
    }
    float CrownDepth(Vector3Par a, Vector3Par b) const override
    {
        float tau = 0.0f;
        const Vector3 d = b - a;
        for (const Crown& cr : _crowns)
        {
            // segment vs ellipsoid: scale y so the crown is a sphere of radius rh
            const float sy = cr.rh / cr.rv;
            const Vector3 o((a.X() - cr.c.X()), (a.Y() - cr.c.Y()) * sy, (a.Z() - cr.c.Z()));
            const Vector3 v(d.X(), d.Y() * sy, d.Z());
            const float A = v * v, B = 2.0f * (o * v), C = o * o - cr.rh * cr.rh;
            const float disc = B * B - 4 * A * C;
            if (A <= 1e-6f || disc <= 0.0f)
                continue;
            const float sq = std::sqrt(disc);
            const float t0 = std::max((-B - sq) / (2 * A), 0.0f), t1 = std::min((-B + sq) / (2 * A), 1.0f);
            if (t1 > t0)
                tau += cr.k * (t1 - t0) * d.Size();
        }
        return tau;
    }

private:
    // 0 not a single tree/bush, else extinction per metre
    float KindOf(const LODShape* shape)
    {
        auto it = _kind.find(shape);
        if (it != _kind.end())
            return it->second;
        float k = 0.0f;
        if (const char* raw = shape->Name())
        {
            std::string nm(raw);
            for (char& ch : nm)
                ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
            const size_t slash = nm.find_last_of("\\/");
            const std::string base = slash == std::string::npos ? nm : nm.substr(slash + 1);
            auto has = [&](const char* s) { return base.find(s) != std::string::npos; };
            const bool forest = base.rfind("les", 0) == 0; // forest blocks: their own solid View Geometry
            if (!forest)
            {
                if (has("smrk") || has("jedl") || has("borov") || has("jehl") || has("pine") || has("spruce"))
                    k = kConifer;
                else if ((has("ker") || has("bush")) && !has("krovi") && !has("hedge")) // hedges: long rows, solid VG already
                    k = kBush;
                else if (has("strom") || base.rfind("str ", 0) == 0 || has("dub") || has("buk") || has("briz") ||
                         has("lip") || has("javor") || has("oak") || has("beech") || has("birch"))
                    k = kBroadleaf;
            }
        }
        _kind.emplace(shape, k);
        if (k > 0.0f)
        {
            const auto e = VisibleExtent(shape);
            _extent.emplace(shape, e);
            LOG_INFO(AI, "AI-SIGHT crown: {} k {:.1f}/m, model box {:.1f} x {:.1f} m h {:.1f}, drawn (LOD0) {:.1f} x {:.1f} m h {:.1f}",
                     shape->Name() ? shape->Name() : "?", k, shape->Max().X() - shape->Min().X(),
                     shape->Max().Z() - shape->Min().Z(), shape->Max().Y() - shape->Min().Y(), e[1].X() - e[0].X(),
                     e[1].Z() - e[0].Z(), e[1].Y() - e[0].Y());
        }
        return k;
    }
    void Consider(Object* obj, Vector3Par a, Vector3Par d, float len)
    {
        if (obj == nullptr || obj->GetShape() == nullptr)
            return;
        // cheap reject: bounding sphere vs the segment, in plan
        const Vector3 p = obj->Position();
        const float r = obj->GetRadius();
        const float dx = d.X(), dz = d.Z(), l2 = dx * dx + dz * dz;
        float t = l2 > 1e-6f ? ((p.X() - a.X()) * dx + (p.Z() - a.Z()) * dz) / l2 : 0.0f;
        t = std::clamp(t, 0.0f, 1.0f);
        const float ex = a.X() + dx * t - p.X(), ez = a.Z() + dz * t - p.Z();
        if (ex * ex + ez * ez > r * r)
            return;
        const LODShape* shape = obj->GetShape();
        const float k = KindOf(shape);
        if (k <= 0.0f)
            return;
        // the drawn size: LOD0's vertices (the LODShape box also holds memory points, geometry and shadow LODs)
        const auto ext = _extent.find(shape);
        const Vector3 mn = ext != _extent.end() ? ext->second[0] : shape->Min();
        const Vector3 mx = ext != _extent.end() ? ext->second[1] : shape->Max();
        const Vector3 lo = obj->PositionModelToWorld(mn), hi = obj->PositionModelToWorld(mx);
        const float bottom = std::min(lo.Y(), hi.Y()), top = std::max(lo.Y(), hi.Y());
        const float height = top - bottom;
        if (height < 0.5f)
            return;
        // plan radius: the model box is axis-aligned in model space; 0.85 of its half side is the crown
        const Vector3 lo2 = obj->PositionModelToWorld(Vector3(mn.X(), mn.Y(), mx.Z()));
        const float halfSide = 0.5f * std::max(Vector3(lo.X() - lo2.X(), 0, lo.Z() - lo2.Z()).Size(),
                                               Vector3(hi.X() - lo2.X(), 0, hi.Z() - lo2.Z()).Size());
        const bool bush = k == kBush;
        const float from = bush ? 0.0f : k == kConifer ? 0.10f : 0.25f;
        // a bush's top fronds are sparse: the dense body ends at 80 % of its height and is narrower than its box
        // (2026-11-19 capture: a crouched man's head shows over "ker pichlavej" at 70 m, 0.8 of his open-field pixels)
        const float to = bush ? 0.80f : 1.0f;
        Crown cr;
        cr.rh = std::max((bush ? 0.70f : 0.85f) * halfSide, 0.3f);
        cr.rv = std::max(0.5f * height * (to - from), 0.3f);
        const Vector3 mid = (lo + hi) * 0.5f;
        cr.c = Vector3(mid.X(), bottom + height * from + cr.rv, mid.Z());
        cr.k = k;
        (void)len;
        _crowns.push_back(cr);
    }
    static constexpr float kConifer = 1.2f, kBush = 1.0f, kBroadleaf = 0.7f; // extinction per metre of crown
    std::vector<Crown> _crowns;
    std::vector<int> _cells;
    std::unordered_map<const LODShape*, float> _kind;
    std::unordered_map<const LODShape*, std::array<Vector3, 2>> _extent;

    // LOD0 vertex extent, 5th-95th percentile in plan (a few stray cards do not make the bush) and up to the 90th
    // percentile in height (the sparse tips); the model box when LOD0 is not resident.
    static std::array<Vector3, 2> VisibleExtent(const LODShape* shape)
    {
        std::array<Vector3, 2> r = {shape->Min(), shape->Max()};
        const Shape* lod0 = shape->NLevels() > 0 ? shape->LevelOpaque(0) : nullptr;
        const int n = lod0 ? lod0->NPos() : 0;
        if (n < 8)
            return r;
        std::vector<float> xs(n), ys(n), zs(n);
        for (int i = 0; i < n; ++i)
        {
            const Vector3 q = lod0->Pos(i);
            xs[i] = q.X();
            ys[i] = q.Y();
            zs[i] = q.Z();
        }
        auto pct = [](std::vector<float>& v, float f)
        {
            const size_t i = std::min(v.size() - 1, static_cast<size_t>(f * (v.size() - 1)));
            std::nth_element(v.begin(), v.begin() + static_cast<std::ptrdiff_t>(i), v.end());
            return v[i];
        };
        r[0] = Vector3(pct(xs, 0.05f), pct(ys, 0.0f), pct(zs, 0.05f));
        r[1] = Vector3(pct(xs, 0.95f), pct(ys, 0.90f), pct(zs, 0.95f));
        return r;
    }

    const Landscape* _land = nullptr;
    const Landscape* _builtFor = nullptr;
    std::vector<uint8_t> _grassLayer;
};

GameField& TheField()
{
    static GameField field;
    field.Refresh();
    return field;
}

Stats gStats;
} // namespace

// Default ON since 2026-11-19 (owner: "mach das neue verhalten standard, aber in dev tools umschaltbar"):
// AI_FOLIAGE_VIS=0 / AI_SIGHT_ENV=0 turn them off at start; the dev panel (AI tab) flips them at runtime.
namespace
{
std::atomic<bool>& FoliageRef()
{
    static std::atomic<bool> on{[] { const char* v = std::getenv("AI_FOLIAGE_VIS"); return !(v && v[0] == '0'); }()};
    return on;
}
std::atomic<bool>& EnvRef()
{
    static std::atomic<bool> on{[] { const char* v = std::getenv("AI_SIGHT_ENV"); return !(v && v[0] == '0'); }()};
    return on;
}
} // namespace

bool FoliageEnabled() { return FoliageRef().load(std::memory_order_relaxed); }
bool EnvEnabled() { return EnvRef().load(std::memory_order_relaxed); }
void SetFoliageEnabled(bool on) { FoliageRef().store(on, std::memory_order_relaxed); }
void SetEnvEnabled(bool on) { EnvRef().store(on, std::memory_order_relaxed); }

float FireMemorySeconds()
{
    static const float s = EnvFloat("AI_FOLIAGE_FIRE_MEMORY", 6.0f, 0.0f, 30.0f);
    return FoliageEnabled() ? s : 30.0f; // runtime switch (dev panel)
}

const Params& GetParams()
{
    static const Params p = []
    {
        Params r;
        r.grassHeight = EnvFloat("AI_FOLIAGE_GRASS_H", r.grassHeight, 0.0f, 3.0f);
        r.grassK = EnvFloat("AI_FOLIAGE_GRASS_K", r.grassK, 0.0f, 10.0f);
        return r;
    }();
    return p;
}

Stats& GetStats()
{
    return gStats;
}

// March the low parts of the line: from the target back towards the eye, and from the eye out,
// each until the line has been clear of the grass/snow layer for three samples in a row. The
// middle of a long line is high above the ground and costs nothing; terrain itself is already
// the 2001 sensor's job (CheckUnderLand). Steps start at 0.25 m at each end and grow by 15 %
// to at most 4 m, so a prone man is resolved finely where it matters.
float LineTransmittance(const Field& field, const Params& p, Vector3Par eye, Vector3Par point, int* samples)
{
    const Vector3 delta = point - eye;
    const float d = delta.Size();
    if (!(d > 0.1f) || !std::isfinite(d))
        return 1.0f;
    const Vector3 dir = delta * (1.0f / d);
    const float maxSnow = field.MaxSnowDepth();
    const float layerTop = std::max(p.grassHeight, maxSnow);
    float tau = 0.0f;
    if (p.crowns && d > p.eyeClear + p.targetClear)
    {
        tau = field.CrownDepth(eye + dir * p.eyeClear, point - dir * p.targetClear);
        if (tau > 7.0f)
            return 0.0f;
    }
    if (layerTop <= 0.0f || (p.grassK <= 0.0f && maxSnow <= 0.0f))
        return std::exp(-tau);
    int n = 0;

    auto sampleAt = [&](float s, float step) -> float // returns height above ground
    {
        const Vector3 q = eye + dir * s;
        const float h = q.Y() - field.GroundY(q.X(), q.Z());
        ++n;
        if (h < layerTop)
        {
            float k = 0.0f;
            if (h < p.grassHeight && p.grassK > 0.0f)
                k += p.grassK * field.GrassCover(q.X(), q.Z());
            if (maxSnow > 0.0f && h < maxSnow && h < field.SnowDepth(q.X(), q.Z()))
                k += p.snowK;
            tau += k * step;
        }
        return h;
    };

    const float clearAbove = layerTop + 0.3f;
    // backwards from the target
    float s = d - p.targetClear;
    float step = 0.25f;
    int high = 0;
    float backStop = p.eyeClear;
    while (s > p.eyeClear)
    {
        const float st = std::min(step, s - p.eyeClear);
        const float h = sampleAt(s - st * 0.5f, st);
        s -= st;
        if (tau > 7.0f)
            break;
        high = h > clearAbove ? high + 1 : 0;
        if (high >= 3 && d - s > 2.0f)
            break;
        step = std::min(step * 1.15f, 4.0f);
    }
    backStop = s;
    // forwards from the eye (a prone observer looks through his own grass)
    if (tau <= 7.0f)
    {
        s = p.eyeClear;
        step = 0.25f;
        high = 0;
        while (s < backStop)
        {
            const float st = std::min(step, backStop - s);
            const float h = sampleAt(s + st * 0.5f, st);
            s += st;
            if (tau > 7.0f)
                break;
            high = h > clearAbove ? high + 1 : 0;
            if (high >= 3)
                break;
            step = std::min(step * 1.15f, 4.0f);
        }
    }
    if (samples)
        *samples += n;
    return tau > 7.0f ? 0.0f : std::exp(-tau);
}

namespace
{
// Six lines from the eye to the target's silhouette, top first (fractions of feet -> head top).
constexpr int kBodyLines = 6;
constexpr float kFractions[kBodyLines] = {0.95f, 0.80f, 0.65f, 0.50f, 0.35f, 0.20f};

float BodyHeight(Vector3Par feet, float headY)
{
    return std::max(headY + 0.1f - feet.Y(), 0.15f); // the eye point is ~10 cm under the top of the head
}
} // namespace

float BodyExposure(const Field& field, const Params& p, Vector3Par eye, Vector3Par feet, float headY, int* samples)
{
    const float height = BodyHeight(feet, headY);
    float sum = 0.0f;
    for (int i = 0; i < kBodyLines; ++i)
    {
        const Vector3 point(feet.X(), feet.Y() + height * kFractions[i], feet.Z());
        sum += LineTransmittance(field, p, eye, point, samples);
        // The upper half of him in the clear: he shows, whatever hides his legs.
        if (i == 2 && sum > 2.94f)
            return 1.0f;
    }
    // Mean over the lines -> how much of him the eye can pick out. Fitted 2026-11-19 to the rendered share of the target
    // in the AI-eye captures (relative to the same man prone in the open): prone in 0.15 m snow 3 of 6 lines clear,
    // rendered 0.40 -> 0.69; in 0.3 m snow 1 of 6 (his head), rendered 0.03 -> 0; standing in grass 4 of 6, rendered
    // 0.51 -> 1. The first version doubled the mean ("half of him is enough"), which left a man showing only his head
    // above 0.3 m of snow a third visible -- and shot at (5 shots, damage 0.96, reveal case).
    return Smoothstep(0.2f, 0.6f, sum * (1.0f / kBodyLines));
}

float GrassCoverAt(float x, float z)
{
    return TheField().GrassCover(x, z);
}

float SnowDepthAt(float x, float z)
{
    return TheField().SnowDepth(x, z);
}

namespace
{
// Under his head, at the terrain -- or, on a floor or a bridge (far above the terrain, where the samples would find
// no grass), 1.9 m under his eye. The body is centred on the HEAD, not Position(): a prone man's origin is ~1 m
// behind his head, and the head is what pokes out of the grass.
Vector3 FeetOf(const GameField& field, const Man* man)
{
    const Vector3 head = man->CameraPosition();
    const float ground = field.GroundY(head.X(), head.Z());
    return Vector3(head.X(), std::max(ground, head.Y() - 1.9f), head.Z());
}
} // namespace

int FoliageLines(const Object* sensor, const EntityAI* target, float* transmittance, float* height, int* samples)
{
    const Man* man = dyn_cast<const Man>(target);
    if (sensor == nullptr || man == nullptr || GLandscape == nullptr)
        return 0;
    GameField& field = TheField();
    const Params& p = GetParams();
    const Vector3 feet = FeetOf(field, man);
    const float h = BodyHeight(feet, man->CameraPosition().Y());
    field.PrepareCrowns(sensor->CameraPosition(), Vector3(feet.X(), feet.Y() + h * 0.5f, feet.Z()));
    for (int i = 0; i < kBodyLines; ++i)
    {
        samples[i] = 0;
        height[i] = h * kFractions[i];
        transmittance[i] = LineTransmittance(field, p, sensor->CameraPosition(),
                                             Vector3(feet.X(), feet.Y() + height[i], feet.Z()), &samples[i]);
    }
    return kBodyLines;
}

// TREE-CROWNS for a vehicle target (the owner's BMP case): grass and snow do not hide a vehicle, tree and bush crowns
// do. Three lines (hull centre, a metre above, 0.7 m below); the most visible one counts -- any part of a vehicle in
// the clear gives it away. The 2001 View Geometry (hedges, buildings) is the sensor's own test, applied before this.
static float VehicleCrownFactor(Vector3Par eye, const EntityAI* target)
{
    GameField& field = TheField();
    Params p = GetParams();
    p.grassK = 0.0f;
    p.snowK = 0.0f;
    const Vector3 aim = target->AimingPosition();
    field.PrepareCrowns(eye, aim);
    float best = 0.0f;
    for (float dy : {0.0f, 1.0f, -0.7f})
    {
        best = std::max(best, LineTransmittance(field, p, eye, aim + Vector3(0, dy, 0)));
        if (best > 0.99f)
            break;
    }
    return best;
}

float FoliageFactor(const Object* sensor, const EntityAI* target, bool evenWhenOff)
{
    if ((!FoliageEnabled() && !evenWhenOff) || sensor == nullptr || target == nullptr)
        return 1.0f;
    const Man* man = dyn_cast<const Man>(target);
    if (GLandscape == nullptr)
        return 1.0f;
    if (man == nullptr)
        return VehicleCrownFactor(sensor->CameraPosition(), target);
    const uint64_t t0 = NowNs();
    GameField& field = TheField();
    const Params& p = GetParams();
    const Vector3 head = man->CameraPosition();
    const Vector3 feet = FeetOf(field, man);
    field.PrepareCrowns(sensor->CameraPosition(), Vector3(feet.X(), (feet.Y() + head.Y()) * 0.5f, feet.Z()));
    int samples = 0;
    const float f = BodyExposure(field, p, sensor->CameraPosition(), feet, head.Y(), &samples);
    gStats.foliageCalls++;
    gStats.foliageSamples += static_cast<uint64_t>(samples);
    gStats.foliageHidden += f < 0.25f ? 1 : 0;
    gStats.foliageNs += NowNs() - t0;
    return f;
}

// WGPU layered fog layer 0 (Engine.hpp defaults): 0-35 m above the local ground, extinction
// 0.008 /m at weather fog 1, scaled linearly by the (snow-adjusted) weather fog. Patch and valley
// noise average out and are not mirrored; layer 1 (70-100 m) is above ground play.
float LayeredFogTransmittance(float weatherFog, float distance, float eyeAboveGround, float targetAboveGround)
{
    constexpr float kTop = 35.0f, kExt = 0.008f;
    if (!(weatherFog > 0.0f) || !(distance > 0.0f))
        return 1.0f;
    const float lo = std::min(eyeAboveGround, targetAboveGround), hi = std::max(eyeAboveGround, targetAboveGround);
    float inside;
    if (hi <= kTop)
        inside = 1.0f;
    else if (lo >= kTop)
        inside = 0.0f;
    else
        inside = (kTop - std::max(lo, 0.0f)) / std::max(hi - std::max(lo, 0.0f), 1e-3f);
    return std::exp(-kExt * std::min(weatherFog, 1.0f) * distance * inside);
}

// Landscape::Simulate: fogVisibility = 1 - 0.95 fog, and dense fog is tied to the 900 m default view distance. A
// contrast threshold of 5 % (Koschmieder, 3 / range) is the extinction that range means; only the difference the
// snowfall adds is applied, so the authored fog (already in the tactical fog table) is not counted twice.
float SnowfallTransmittance(float authoredFog, float renderFog, float distance)
{
    if (!(renderFog > authoredFog) || !(distance > 0.0f))
        return 1.0f;
    const auto range = [](float fog) { return std::max(900.0f * (1.0f - 0.95f * std::clamp(fog, 0.0f, 1.0f)), 10.0f); };
    const float extra = 3.0f / range(renderFog) - 3.0f / range(authoredFog);
    return std::exp(-std::max(extra, 0.0f) * distance);
}

float ExtraFogTransmittance(Vector3Par eye, Vector3Par aim)
{
    if (GLandscape == nullptr)
        return 1.0f;
    const float authored = GLandscape->GetFog();
    const float fog = GSnow().RenderFog(authored);
    const float dist = eye.Distance(aim);
    return LayeredFogTransmittance(fog, dist, eye.Y() - GLandscape->SurfaceY(eye.X(), eye.Z()),
                                   aim.Y() - GLandscape->SurfaceY(aim.X(), aim.Z())) *
           SnowfallTransmittance(authored, fog, dist);
}

// Light level in lux-like units. Day ~1e4, civil twilight ~3-10, full moon 0.25, quarter moon
// ~0.03, clear starlight 0.002, overcast moonless 0.0003.
float SkyLux(float nightEffect, float moonLightAmount, float overcast)
{
    const float day = 1.0f - std::clamp(nightEffect, 0.0f, 1.0f);
    const float cloud = std::clamp(overcast, 0.0f, 1.0f);
    const float sun = 10000.0f * day * day * day * (1.0f - 0.7f * cloud);
    const float moon = 0.25f * std::max(moonLightAmount, 0.0f) * (1.0f - 0.85f * cloud);
    const float stars = 0.002f * (1.0f - 0.85f * cloud);
    return sun + moon + stars;
}

// One "intensity 1" of a local light (inside its start attenuation) is taken as 5 lux, a
// street lamp's pool; it falls off with the inverse square beyond the core and is windowed
// to zero at its reach, as the shader does.
float TargetLux(Vector3Par pos)
{
    const LightSun* sun = GScene ? GScene->MainLight() : nullptr;
    if (sun == nullptr)
        return 10000.0f;
    const float overcast = GLandscape ? GLandscape->GetOvercast() : 0.0f;
    float lux = SkyLux(sun->NightEffect(), sun->MoonLightAmount(), overcast);
    if (lux > 50.0f)
        return lux;
    const uint64_t t0 = NowNs();
    for (int i = 0; i < GScene->NLights(); ++i)
    {
        const Light* light = GScene->GetLight(i);
        if (light == nullptr || !light->IsOn())
            continue;
        LightDescription desc;
        light->GetDescription(desc);
        if (desc.type == LTDirectional)
            continue;
        const float sa = std::max(desc.startAtten, 0.1f);
        const float reach = sa * std::max(desc.endAttenScale, 1.0f);
        const Vector3 rel = pos - desc.pos;
        const float r2 = rel.SquareSize();
        if (r2 >= reach * reach)
            continue;
        const float r = std::sqrt(r2);
        if (desc.type == LTSpotLight && r > 0.01f)
        {
            const float cosA = (rel * (1.0f / r)) * desc.dir;
            if (cosA < std::cos(desc.phi * 0.5f))
                continue;
        }
        const float core = sa / std::max(r, sa);
        const float w = 1.0f - Square(r / reach);
        lux += 5.0f * std::max(desc.diffuse.Brightness(), 0.0f) * core * core * w * w;
    }
    gStats.lightCalls++;
    gStats.lightNs += NowNs() - t0;
    return lux;
}

// Fitted to field figures for spotting a still man by eye: ~200 m under a full moon, ~80 m at a
// quarter, ~25 m by starlight, ~10 m overcast and moonless (R ~ lux^0.43). Image intensifiers
// (NVG, vehicle night sights) multiply the light ~1000x and top out at ~350 m.
float SightRange(float lux, bool nightVision)
{
    const float e = std::max(lux, 1e-5f) * (nightVision ? 1000.0f : 1.0f);
    float r = 200.0f * std::pow(e / 0.25f, 0.43f);
    if (nightVision)
        r = std::min(r, 350.0f);
    return std::clamp(r, 3.0f, 1e5f);
}

float DarknessFactor(float lux, float distance, bool nightVision)
{
    const float r = SightRange(lux, nightVision);
    const float q = distance / r;
    // Contrast at the light level: day 1, full moon 0.5, starlight 0.25.
    const float e = std::max(lux, 1e-5f) * (nightVision ? 1000.0f : 1.0f);
    const float contrast = std::clamp(0.5f + 0.17f * std::log10(e / 0.25f), 0.25f, 1.0f);
    return contrast / (1.0f + q * q * q * q);
}

float EnvSightFactor(const Object* sensor, const EntityAI* target, bool nightVision)
{
    if (sensor == nullptr || target == nullptr || GLandscape == nullptr || GScene == nullptr)
        return 1.0f;
    const Vector3 eye = sensor->CameraPosition();
    const Vector3 aim = target->AimingPosition();
    const float dist2 = eye.Distance2(aim);
    const float dist = std::sqrt(dist2);
    // the 2001 distance fog (rain and night shorten it too) -- the same table CalcVisibility reads
    float f = 1.0f - GScene->TacticalFog8(dist2) * (1.0f / 255);
    if (f <= 0.0f)
        return 0.0f;
    f *= ExtraFogTransmittance(eye, aim);
    const LightSun* sun = GScene->MainLight();
    if (sun != nullptr && sun->NightEffect() > 0.0f)
        f *= DarknessFactor(TargetLux(aim), dist, nightVision);
    return f;
}

Breakdown Explain(const EntityAI* sensor, const EntityAI* target, bool nightVision)
{
    Breakdown b;
    if (sensor == nullptr || target == nullptr || GLandscape == nullptr || GScene == nullptr)
        return b;
    b.nightVision = nightVision;
    b.foliageApplied = FoliageEnabled();
    b.envApplied = EnvEnabled();
    const Vector3 eye = sensor->CameraPosition();
    const Vector3 aim = target->AimingPosition();
    b.dist = eye.Distance(aim);
    b.maxRange = MaxSightRange(target);
    b.landView = GLandscape->Visible(sensor, target);
    b.stance = target->VisibleSize();
    if (const Man* man = dyn_cast<const Man>(target))
    {
        GameField& field = TheField();
        const Params& p = GetParams();
        const Vector3 head = man->CameraPosition();
        const Vector3 feet = FeetOf(field, man);
        field.PrepareCrowns(eye, Vector3(feet.X(), (feet.Y() + head.Y()) * 0.5f, feet.Z()));
        Params grassOnly = p, snowOnly = p, treesOnly = p;
        grassOnly.snowK = 0.0f;
        grassOnly.crowns = false;
        snowOnly.grassK = 0.0f;
        snowOnly.crowns = false;
        treesOnly.grassK = 0.0f;
        treesOnly.snowK = 0.0f;
        b.trees = BodyExposure(field, treesOnly, eye, feet, head.Y());
        b.grass = BodyExposure(field, grassOnly, eye, feet, head.Y());
        b.snow = BodyExposure(field, snowOnly, eye, feet, head.Y());
        b.foliage = BodyExposure(field, p, eye, feet, head.Y());
    }
    else
    {
        b.trees = b.foliage = VehicleCrownFactor(eye, target);
    }
    b.tacticalFog = 1.0f - GScene->TacticalFog8(eye.Distance2(aim)) * (1.0f / 255);
    const float authored = GLandscape->GetFog();
    const float fog = GSnow().RenderFog(authored);
    b.layeredFog = LayeredFogTransmittance(fog, b.dist, eye.Y() - GLandscape->SurfaceY(eye.X(), eye.Z()),
                                           aim.Y() - GLandscape->SurfaceY(aim.X(), aim.Z()));
    b.snowfall = SnowfallTransmittance(authored, fog, b.dist);
    b.lux = TargetLux(aim);
    const LightSun* sun = GScene->MainLight();
    b.darkness = sun != nullptr && sun->NightEffect() > 0.0f ? DarknessFactor(b.lux, b.dist, nightVision) : 1.0f;
    b.seenNow = b.landView * (b.foliageApplied && b.landView > 0.02f ? b.foliage : 1.0f);
    if (b.envApplied && b.dist > b.maxRange)
        b.seenNow = 0.0f;
    if (b.envApplied && b.seenNow > 0.02f)
        b.seenNow *= std::max(b.tacticalFog, 0.0f) * b.layeredFog * b.snowfall * b.darkness;
    return b;
}

RaySample SampleSightRay(const Object* sensor, Vector3Par eye, Vector3Par eyeDir, Vector3Par point, bool nightVision,
                         bool preview)
{
    RaySample r;
    if (GLandscape == nullptr || GScene == nullptr)
        return r;
    const float dist = eye.Distance(point);
    if ((preview || EnvEnabled()) && dist > MaxSightRange(nullptr))
    {
        r.view = 0; // beyond the farthest a man can be picked out (the fan looks for a man)
        r.total = 0;
        return r;
    }
    const float cosA = eyeDir.CosAngle(point - eye);
    r.cone = cosA > 0.96592582629f ? 1.0f : cosA > 0.7f ? 0.5f : (cosA > -0.17f && dist < 150.0f) ? 0.15f : 0.0f;
    // the 2001 sensor: terrain and every object's View Geometry (buildings, trees, hedges) on the line
    r.view = GLandscape->Visible(eye, point, 0.3f, sensor, nullptr);
    if ((preview || FoliageEnabled()) && r.view > 0.02f)
    {
        GameField& field = TheField();
        field.PrepareCrowns(eye, point);
        r.foliage = LineTransmittance(field, GetParams(), eye, point);
    }
    r.fog = std::max(1.0f - GScene->TacticalFog8(eye.Distance2(point)) * (1.0f / 255), 0.0f);
    if (preview || EnvEnabled())
    {
        r.fog *= ExtraFogTransmittance(eye, point);
        const LightSun* sun = GScene->MainLight();
        if (sun != nullptr && sun->NightEffect() > 0.0f)
            r.light = DarknessFactor(TargetLux(point), dist, nightVision);
    }
    else if (const LightSun* sun = GScene->MainLight())
    {
        // the 2001 night terms, one value for the whole map: accuracy (1 - night) x spotability (lights off ~0.1)
        const float night = std::clamp(sun->NightEffect(), 0.0f, 1.0f);
        r.light = (1.0f - night) * (1.0f - 0.9f * night);
    }
    r.total = r.view * r.foliage * r.fog * r.light * r.cone;
    return r;
}

float UnguidedShellRange(float initSpeed, const char* ammoName)
{
    float cap = std::max(initSpeed, 0.0f) * 2.0f;
    if (ammoName != nullptr && (ContainsNoCase(ammoName, "73") || ContainsNoCase(ammoName, "grom")))
        cap = std::min(cap, 1200.0f); // BMP-1 2A28 Grom: effective ~800 m, at most ~1300 m
    return cap;
}

float ShellAimSigma(float distance)
{
    return 0.0021f * std::max(distance, 0.0f) / 800.0f;
}

float MaxSightRange(const EntityAI* target)
{
    float cap = 1200.0f; // a man (also nullptr: the dev fan looks for a man)
    if (target != nullptr && dyn_cast<const Man>(target) == nullptr)
        cap = target->Airborne() ? 5000.0f : 2500.0f;
    if (GScene != nullptr)
        cap = std::min(cap, GScene->GetTacticalVisibility());
    return cap;
}

void ReportStats(float nowSec)
{
    static float next = 0.0f;
    if (nowSec + 1.0f < next - 30.0f)
        next = 0.0f; // the game clock restarted with a mission
    if (nowSec < next)
        return;
    next = nowSec + 10.0f;
    if (gStats.foliageCalls == 0 && gStats.lightCalls == 0)
        return;
    LOG_INFO(AI,
             "AI-SIGHT cost: foliage {} calls, {:.2f} us/call, {:.1f} samples/call, {} hidden; lights {} calls, "
             "{:.2f} us/call",
             gStats.foliageCalls,
             gStats.foliageCalls ? gStats.foliageNs * 1e-3 / gStats.foliageCalls : 0.0,
             gStats.foliageCalls ? double(gStats.foliageSamples) / gStats.foliageCalls : 0.0, gStats.foliageHidden,
             gStats.lightCalls, gStats.lightCalls ? gStats.lightNs * 1e-3 / gStats.lightCalls : 0.0);
    gStats = Stats{};
}

} // namespace Poseidon::AISight
