// COAST-ROCKS (2026-11-07): rocks in the sea and on the beaches.
//
// Owner: "add some rocks into the ocean and beach". Everon and Malden place no loose rock on their shores at all:
// the sand runs into the sea as a smooth sheet. This lays Poly Haven's CC0 shore-rock scans (@OP_CoastRocks,
// scripts/default-content/build_coast_rocks.py) along the coast once a world's objects exist, as world objects
// with their own LODs, normal maps and collision boxes, exactly as the forest ground scatter does
// (GroundScatter.cpp) -- but placed by the terrain, not by an owner model:
//
// * zones by the ground's height over the sea datum (0) and its slope. OFP's tide (Landscape::Simulate) lifts the
//   sea from the datum by up to maxTide = 5 m with the sun and the moon (~2-3 m at noon), so the intertidal band
//   is 0..~4 m: the first look, with the zones round the datum, had every rock under the noon water.
//     sea      -3.0 .. +0.5 m   below the low-water line: boulders in the shallows at low tide, the odd reef
//     surf     +0.5 .. +3.0 m   the intertidal band: boulders and stone beds the swash runs over
//     beach    +3.0 .. +5.5 m   above the usual high water: half-buried boulders and stone beds on sand and shingle
//     outcrop  -2.0 .. +7.0 m   on a steep shore (slope over 0.3) or rock / shingle ground: outcrops and shelves
// * rocky stretches: a 90 m noise keeps about half the coast clean sand (more of it rocky where the ground
//   itself is rock or shingle), and a 14 m noise gathers the rocks into groups rather than an even spread;
// * an anchor brings `cluster` satellites (smaller boulders, stone beds) round it;
// * spacing: no two pieces closer than ~0.7 of their combined radii;
// * a piece sits on the LOWEST ground under its footprint and sinks a share of its height (more on the beach:
//   half-buried), its up between world up and the slope (`tilt`), with its own yaw and scale.
//
// Deterministic: every choice hashes the candidate's grid cell, so every machine and every load places the same
// rocks. Not on roads, not on cells with hard objects (piers, houses).
//
// On by default (owner, 2026-11-08): OP_COAST_ROCKS=0 turns it off (the pack's manifest names the variable);
// OP_COAST_ROCKS_DENSITY=<0..3> scales the anchors (default 1).

#include <Poseidon/World/Terrain/Landscape.hpp>

#include <Poseidon/AI/Path/AITypes.hpp>
#include <Poseidon/Foundation/Framework/Log.hpp>
#include <Poseidon/Graphics/Rendering/Shape/Shape.hpp>
#include <Poseidon/Graphics/Textures/TextureBank.hpp>
#include <Poseidon/IO/Streams/QBStream.hpp>
#include <Poseidon/World/Scene/Object.hpp>
#include <cjson/cJSON.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <unordered_map>
#include <vector>

namespace Poseidon
{
namespace
{
enum Zone : unsigned
{
    kSea = 1,
    kSurf = 2,
    kBeach = 4,
    kOutcrop = 8,
    kSatellite = 16,
};

struct CoastPiece
{
    std::string model;
    unsigned zones = 0;
    float weight = 1.0f;
    float scaleMin = 1.0f, scaleMax = 1.0f;
    float sinkMin = 0.1f, sinkMax = 0.2f; // share of the piece's height
    float tilt = 0.5f;
    int clusterMin = 0, clusterMax = 0;
    Ref<LODShapeWithShadow> shape;
    float radius = 1.0f; // footprint half-diagonal at scale 1
    float height = 1.0f;
};

uint32_t Hash(uint32_t x)
{
    x ^= x >> 16;
    x *= 0x7feb352du;
    x ^= x >> 15;
    x *= 0x846ca68bu;
    x ^= x >> 16;
    return x;
}

float Hash01(int cx, int cz, uint32_t k, uint32_t salt)
{
    const uint32_t h = Hash(static_cast<uint32_t>(cx) * 0x8da6b343u ^ static_cast<uint32_t>(cz) * 0xd8163841u ^
                            k * 0xcb1ab31fu ^ salt);
    return static_cast<float>(h >> 8) * (1.0f / 16777216.0f);
}

float Smoothstep(float a, float b, float x)
{
    const float t = std::clamp((x - a) / (b - a), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

// smooth value noise on a `size` metre lattice, 0..1
float Patch(float x, float z, float size, uint32_t salt)
{
    const float fx = x / size, fz = z / size;
    const int ix = static_cast<int>(std::floor(fx)), iz = static_cast<int>(std::floor(fz));
    const float tx = fx - ix, tz = fz - iz;
    const float ux = tx * tx * (3.0f - 2.0f * tx), uz = tz * tz * (3.0f - 2.0f * tz);
    const auto h = [&](int a, int b) { return Hash01(ix + a, iz + b, 0u, salt); };
    const float a = h(0, 0) + (h(1, 0) - h(0, 0)) * ux;
    const float b = h(0, 1) + (h(1, 1) - h(0, 1)) * ux;
    return a + (b - a) * uz;
}

// the ground surface code (CfgSurfaces' two letters) at a texture: 1 sand, 2 rock, 3 shingle, 0 anything else; a
// transition (8 letters, four corners) counts by its majority
int KindOf(const Texture* texture)
{
    if (texture == nullptr)
        return 0;
    std::string s = texture->GetName().Data() ? texture->GetName().Data() : "";
    const size_t slash = s.find_last_of("\\/");
    if (slash != std::string::npos)
        s = s.substr(slash + 1);
    const size_t dot = s.find('.');
    if (dot != std::string::npos)
        s = s.substr(0, dot);
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    const auto code = [](const std::string& c)
    {
        if (c == "ps" || c == "pi")
            return 1;
        if (c == "sz")
            return 3;
        if (c.size() == 2 && c[0] == 's' && c != "sp")
            return 2;
        return 0;
    };
    if (s.size() != 8)
        return code(s);
    int votes[4] = {0, 0, 0, 0};
    for (int i = 0; i < 4; ++i)
        ++votes[code(s.substr(i * 2, 2))];
    int best = 0;
    for (int k = 1; k < 4; ++k)
        if (votes[k] > votes[best] || (best == 0 && votes[k] >= 2))
            best = k;
    return votes[best] >= 2 ? best : 0;
}

class Spacing
{
  public:
    bool Clear(float x, float z, float r) const
    {
        const int cx = Cell(x), cz = Cell(z);
        for (int dz = -2; dz <= 2; ++dz)
            for (int dx = -2; dx <= 2; ++dx)
            {
                const auto it = _cells.find(Key(cx + dx, cz + dz));
                if (it == _cells.end())
                    continue;
                for (const auto& q : it->second)
                    if (std::hypot(q[0] - x, q[1] - z) < 0.7f * (q[2] + r))
                        return false;
            }
        return true;
    }
    void Add(float x, float z, float r) { _cells[Key(Cell(x), Cell(z))].push_back({x, z, r}); }

  private:
    static int Cell(float v) { return static_cast<int>(std::floor(v / 8.0f)); }
    static int64_t Key(int x, int z) { return (static_cast<int64_t>(x) << 32) ^ static_cast<uint32_t>(z); }
    std::unordered_map<int64_t, std::vector<std::array<float, 3>>> _cells;
};

unsigned ZonesOf(const cJSON* zones)
{
    unsigned out = 0;
    const cJSON* z;
    cJSON_ArrayForEach(z, zones)
    {
        if (!cJSON_IsString(z))
            continue;
        const std::string s = z->valuestring;
        out |= s == "sea" ? kSea : s == "surf" ? kSurf : s == "beach" ? kBeach : s == "outcrop" ? kOutcrop
             : s == "satellite"                                                   ? kSatellite
                                                                                  : 0u;
    }
    return out;
}

bool Range(const cJSON* item, const char* key, float& lo, float& hi)
{
    const cJSON* v = cJSON_GetObjectItemCaseSensitive(item, key);
    if (!cJSON_IsArray(v) || cJSON_GetArraySize(v) != 2)
        return false;
    lo = static_cast<float>(cJSON_GetArrayItem(v, 0)->valuedouble);
    hi = static_cast<float>(cJSON_GetArrayItem(v, 1)->valuedouble);
    return true;
}
} // namespace

void Landscape::PlaceCoastRocks(int& newID)
{
    static const char* manifest = "op_coast_rocks\\coast_rocks.json";
    if (!QIFStreamB::AutoBank(manifest))
        return;
    QIFStreamB file;
    file.AutoOpen(manifest);
    const int length = file.rest();
    if (length <= 0 || length > 262144)
        return;
    std::string text(static_cast<size_t>(length), '\0');
    file.read(text.data(), length);
    cJSON* root = cJSON_Parse(text.c_str());
    if (!root)
    {
        LOG_WARN(World, "Coast rocks: {} does not parse", manifest);
        return;
    }
    const cJSON* optin = cJSON_GetObjectItemCaseSensitive(root, "optin");
    const char* var = cJSON_IsString(optin) ? optin->valuestring : "OP_COAST_ROCKS";
    const char* on = std::getenv(var);
    if (on != nullptr && on[0] == '0')
    {
        LOG_INFO(World, "Coast rocks: off ({}=0)", var);
        cJSON_Delete(root);
        return;
    }
    std::vector<CoastPiece> pieces;
    const cJSON* list = cJSON_GetObjectItemCaseSensitive(root, "pieces");
    const cJSON* e;
    cJSON_ArrayForEach(e, list)
    {
        const cJSON* model = cJSON_GetObjectItemCaseSensitive(e, "model");
        if (!cJSON_IsString(model) || std::string(model->valuestring).find("..") != std::string::npos)
            continue;
        CoastPiece p;
        p.model = model->valuestring;
        p.zones = ZonesOf(cJSON_GetObjectItemCaseSensitive(e, "zones"));
        const cJSON* w = cJSON_GetObjectItemCaseSensitive(e, "weight");
        p.weight = cJSON_IsNumber(w) ? static_cast<float>(w->valuedouble) : 1.0f;
        const cJSON* t = cJSON_GetObjectItemCaseSensitive(e, "tilt");
        p.tilt = cJSON_IsNumber(t) ? std::clamp(static_cast<float>(t->valuedouble), 0.0f, 1.0f) : 0.5f;
        Range(e, "scale", p.scaleMin, p.scaleMax);
        Range(e, "sink", p.sinkMin, p.sinkMax);
        float cMin = 0, cMax = 0;
        if (Range(e, "cluster", cMin, cMax))
        {
            p.clusterMin = static_cast<int>(cMin);
            p.clusterMax = static_cast<int>(cMax);
        }
        if (p.zones == 0 || p.weight <= 0.0f || !(p.scaleMin > 0.0f) || p.scaleMax < p.scaleMin)
            continue;
        p.shape = Ref<LODShapeWithShadow>(Shapes.New(p.model.c_str(), false, true));
        if (!p.shape || p.shape->Max().Y() <= p.shape->Min().Y())
        {
            LOG_WARN(World, "Coast rocks: '{}' did not load", p.model);
            continue;
        }
        p.radius = 0.5f * std::hypot(p.shape->Max().X() - p.shape->Min().X(), p.shape->Max().Z() - p.shape->Min().Z());
        p.height = p.shape->Max().Y() - p.shape->Min().Y();
        pieces.push_back(std::move(p));
    }
    cJSON_Delete(root);
    if (pieces.empty())
        return;
    const float density = std::clamp(
        [] {
            const char* v = std::getenv("OP_COAST_ROCKS_DENSITY");
            return v && *v ? static_cast<float>(std::atof(v)) : 1.0f;
        }(),
        0.0f, 3.0f);

    const auto pick = [&](unsigned zone, float roll) -> CoastPiece*
    {
        float total = 0.0f;
        for (CoastPiece& p : pieces)
            if (p.zones & zone)
                total += p.weight;
        if (total <= 0.0f)
            return nullptr;
        float acc = 0.0f;
        CoastPiece* last = nullptr;
        for (CoastPiece& p : pieces)
            if (p.zones & zone)
            {
                last = &p;
                if ((acc += p.weight) >= roll * total)
                    return &p;
            }
        return last;
    };

    const int landRange = GetLandRange();
    const float landGrid = GetLandGrid();
    const auto blocked = [&](float x, float z)
    {
        const int gx = static_cast<int>(std::floor(x / landGrid)), gz = static_cast<int>(std::floor(z / landGrid));
        if (gx < 0 || gz < 0 || gx >= landRange || gz >= landRange)
            return true;
        const GeographyInfo g = GetGeography(gx, gz);
        return g.u.road || g.u.track || g.u.howManyHardObjects > 0;
    };

    Spacing spacing;
    int anchors = 0, satellites = 0;
    int perZone[4] = {0, 0, 0, 0};
    // places one piece at (x, z); false when the spot is unusable
    const auto place = [&](CoastPiece& p, float x, float z, float scale, float yaw, float sinkShare, bool check) -> bool
    {
        const float r = p.radius * scale;
        if (check && !spacing.Clear(x, z, r))
            return false;
        float dX = 0.0f, dZ = 0.0f;
        const float centre = SurfaceY(x, z, &dX, &dZ);
        // the ground under the footprint: its mean, but no higher than the centre (a piece follows the slope by its
        // tilt; the first look laid outcrops on the LOWEST ground under them and buried them on every slope)
        float sum = 0.0f;
        for (int i = 0; i < 6; ++i)
        {
            const float a = i * 1.0471976f + yaw;
            sum += SurfaceY(x + std::cos(a) * r * 0.5f, z + std::sin(a) * r * 0.5f);
        }
        const float ground = std::min(centre, (sum + centre) / 7.0f);
        const Vector3 slope = Vector3(-dX, 1.0f, -dZ).Normalized();
        const Vector3 up = (VUp * (1.0f - p.tilt) + slope * p.tilt).Normalized();
        Vector3 dir(std::sin(yaw), 0.0f, std::cos(yaw));
        dir = (dir - up * (dir * up)).Normalized();
        Matrix4 transform = MIdentity;
        transform.SetDirectionAndUp(dir, up);
        transform.SetScale(scale);
        transform.SetPosition(Vector3(x, ground, z) - up * (sinkShare * p.height * scale) +
                              transform.Rotate(Vector3(0.0f, -p.shape->Min().Y(), 0.0f)));
        Object* made = ObjectCreateFromShape(newID, p.shape.GetRef(), p.model.c_str(), transform, nullptr, nullptr, false, true,
                                             true);
        if (made == nullptr)
            return false;
        ++newID;
        spacing.Add(x, z, r);
        return true;
    };

    constexpr float kStep = 5.0f;
    const int perSide = std::max(1, static_cast<int>(std::lround(landGrid / kStep)));
    for (int gz = 0; gz < landRange; ++gz)
        for (int gx = 0; gx < landRange; ++gx)
        {
            // a land cell entirely out of the coast band has nothing to lay
            float lo = 1e9f, hi = -1e9f;
            for (int k = 0; k < 9; ++k)
            {
                const float y = SurfaceY((gx + 0.5f * (k % 3)) * landGrid, (gz + 0.5f * (k / 3)) * landGrid);
                lo = std::min(lo, y);
                hi = std::max(hi, y);
            }
            if (hi < -3.5f || lo > 8.0f)
                continue;
            for (int j = 0; j < perSide; ++j)
                for (int i = 0; i < perSide; ++i)
                {
                    const int cx = gx * perSide + i, cz = gz * perSide + j;
                    const float x = (cx + Hash01(cx, cz, 0u, 11u)) * kStep;
                    const float z = (cz + Hash01(cx, cz, 0u, 23u)) * kStep;
                    float dX = 0.0f, dZ = 0.0f;
                    Texture* texture = nullptr;
                    const float h = SurfaceY(x, z, &dX, &dZ, &texture);
                    if (h < -3.0f || h > 7.0f)
                        continue;
                    const float slope = std::hypot(dX, dZ);
                    const int kind = KindOf(texture);
                    unsigned zone = 0;
                    if ((slope > 0.3f || kind == 2 || kind == 3) && h > -2.0f)
                        zone = kOutcrop;
                    else if (h < 0.5f)
                        zone = kSea;
                    else if (h < 3.0f)
                        zone = kSurf;
                    else if (h < 5.5f && (kind == 1 || kind == 3))
                        zone = kBeach;
                    if (zone == 0)
                        continue;
                    // rocky stretches of coast (rock and shingle ground always), groups within them
                    const float stretch = std::max(Smoothstep(0.42f, 0.62f, Patch(x, z, 90.0f, 0x31u)),
                                                   kind == 2 || kind == 3 ? 0.8f : 0.0f);
                    const float group = 0.25f + 1.5f * Smoothstep(0.35f, 0.8f, Patch(x, z, 14.0f, 0x57u));
                    const float base = zone == kOutcrop ? 0.05f : zone == kSea ? 0.03f : zone == kSurf ? 0.04f : 0.02f;
                    if (Hash01(cx, cz, 1u, 41u) >= base * stretch * group * density)
                        continue;
                    if (blocked(x, z))
                        continue;
                    CoastPiece* p = pick(zone, Hash01(cx, cz, 2u, 53u));
                    if (p == nullptr)
                        continue;
                    const float scale = p->scaleMin + (p->scaleMax - p->scaleMin) * Hash01(cx, cz, 3u, 67u);
                    const float yaw = Hash01(cx, cz, 4u, 79u) * 6.2831853f;
                    // half-buried on the beach, a little deeper than in the water
                    float sink = p->sinkMin + (p->sinkMax - p->sinkMin) * Hash01(cx, cz, 5u, 83u);
                    if (zone == kBeach)
                        sink = std::min(sink + 0.15f, 0.65f);
                    if (!place(*p, x, z, scale, yaw, sink, true))
                        continue;
                    ++anchors;
                    const int zi = zone == kSea ? 0 : zone == kSurf ? 1 : zone == kBeach ? 2 : 3;
                    // a few spots per zone, to aim a capture at
                    if (perZone[zi]++ % 60 == 0)
                        LOG_INFO(World, "Coast rocks: {} at {:.1f} {:.1f}, ground {:.2f}, '{}' x{:.2f}",
                                 zi == 0 ? "sea" : zi == 1 ? "surf" : zi == 2 ? "beach" : "outcrop", x, z, h, p->model,
                                 scale);
                    // satellites round it
                    const int n = p->clusterMax > 0
                                      ? p->clusterMin + static_cast<int>(Hash01(cx, cz, 6u, 89u) *
                                                                         (p->clusterMax - p->clusterMin + 1))
                                      : 0;
                    for (int s = 0; s < n; ++s)
                    {
                        CoastPiece* q = pick(kSatellite, Hash01(cx, cz, 10u + s, 97u));
                        if (q == nullptr)
                            break;
                        const float qs = q->scaleMin + (q->scaleMax - q->scaleMin) * Hash01(cx, cz, 10u + s, 101u);
                        const float a = Hash01(cx, cz, 10u + s, 103u) * 6.2831853f;
                        const float d = p->radius * scale * (0.7f + 0.8f * Hash01(cx, cz, 10u + s, 107u)) +
                                        q->radius * qs;
                        const float sx = x + std::cos(a) * d, sz = z + std::sin(a) * d;
                        const float sh = SurfaceY(sx, sz);
                        if (sh < -3.0f || sh > 7.0f || blocked(sx, sz))
                            continue;
                        float ssink = q->sinkMin + (q->sinkMax - q->sinkMin) * Hash01(cx, cz, 10u + s, 109u);
                        if (sh > 3.0f)
                            ssink = std::min(ssink + 0.15f, 0.65f);
                        if (place(*q, sx, sz, qs, Hash01(cx, cz, 10u + s, 113u) * 6.2831853f, ssink, true))
                            ++satellites;
                    }
                }
        }
    LOG_INFO(World,
             "Coast rocks (COAST-ROCKS): {} anchors (sea {}, surf {}, beach {}, outcrop {}) and {} satellites from {} "
             "pieces, density {:.2f}",
             anchors, perZone[0], perZone[1], perZone[2], perZone[3], satellites, pieces.size(), density);
}

} // namespace Poseidon
