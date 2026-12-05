// SPDX-License-Identifier: GPL-3.0-or-later
//
// FLOOR-3D (2026-11-06): small 3D pieces on the forest floor near the camera.
//
// Owner: the forest floor should look 3D, like a photo-scanned ground patch -- twigs, moss clumps,
// stones and soil standing out of it. The parallax on the photographed floor (terrain.wgsl gp_pom,
// WGR_GROUND_POM) gives it relief a few centimetres deep; this gives it real geometry on top: twig
// bundles, moss and litter mounds, pebble clusters, hugging the ground.
//
// The world-object scatter (GroundScatter.cpp, models.json scatter_sets) places rocks and deadwood
// per 50 m forest square, a few dozen each: dense small debris that way would be millions of world
// objects. These pieces are instead a ring around the camera, built exactly as the native clutter
// meshes are (TerrainWgpuNativeClutterMeshes.cpp, RFG-153): the packs' own LOD models through the
// ShapeBank, drawn by the GPU-driven object path as render-only instances (their textures, normal
// maps, LODs and shadows), in 4 m cells built once and torn down when they leave the ring.
// Visual only: no collision, no simulation, nothing on the network.
//
// Where: land cells whose geography says forest (forestInner / forestOuter, the forest squares'
// footprint), not a road or a track, no hard objects to speak of, dry. Density is patchy (6 m value
// noise), so pieces gather in drifts rather than lying evenly. Each piece has its own range (small
// pebbles end sooner than a twig bundle), and the last 3 m of a range thins out by hash, rebuilt as
// the camera moves, so nothing pops at a fixed circle.
//
// What: every mounted pack may ship `<prefix>\floor_clutter.json` (op_forest_ground: CC0 / generated,
// op_fab_forest: the Fab pack), {"api":1, "optin":"OP_FOREST_GROUND", "pieces":[{"model", "weight",
// "scale":[lo,hi], "sink" (m, at scale 1), "tilt" (0 upright .. 1 on the slope), "range" (m)}]}. A
// pack whose optin variable is "0" is skipped, as its scatter is.
//
// WGR_FLOOR_CLUTTER=1 turns it on (off until the owner has seen it); WGR_FLOOR_CLUTTER_RADIUS=<m>
// (default 22), WGR_FLOOR_CLUTTER_SPACING=<m> candidate grid (default 0.8),
// WGR_FLOOR_CLUTTER_DENSITY=<0..2> the share of candidates that grow a piece (default 0.7).
//
// UNDERGROWTH-RICH (2026-11-07, owner: "other plants for the forest ground ... as busy as the references ...
// without adding too much cost"): a second ring, same machinery, out to 80 m, from
// `op_forest_ground\undergrowth_rich.json` -- bracken, low ferns, bilberry, holly, beech and spruce saplings,
// brambles, wood sorrel, celandine, anemone, foxglove, grasses and sedges, mushrooms, leaf drifts
// (generate_undergrowth_rich.py). Each piece adds "patch" (m: its species grows in clumps of value noise salted by
// "group"), "inner" / "edge" / "outside" weight multipliers (under the canopy = forestInner, at an edge =
// forestOuter, on open ground within 7 m of the forest = the transition at edges and clearings), and its "range"
// (small herbs end at 25-35 m, bracken and saplings run to 80 m on their card levels). Density follows the light:
// a 30 m noise of canopy gaps, more at edges. Spots where no species is at home stay bare.
// On by default since 2026-11-08, OP_UNDERGROWTH_RICH=0 turns it off; WGR_UNDERGROWTH_RICH_RADIUS (50),
// _SPACING (0.75 m), _DENSITY (1.0). Shading: the instances go through the object path (shading.wgsl), whose
// ambient takes canopy_sky_ao like the floor (terrain.wgsl) and the grass, so they darken under the canopy too.

#include "TerrainWgpu.hpp"

#include "EngineWgpu.hpp"

#include <Poseidon/AI/Path/AITypes.hpp>
#include <Poseidon/Foundation/Logging/Logging.hpp>
#include <Poseidon/Graphics/Rendering/Shape/Shape.hpp>
#include <Poseidon/IO/Streams/QBStream.hpp>
#include <Poseidon/World/Terrain/Landscape.hpp>
#include <cjson/cJSON.h>

#include <algorithm>
#include <cctype>
#include <map>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <string>

namespace Poseidon
{
namespace
{
constexpr float kCell = 4.0f;
constexpr float kFade = 3.0f; // the thinning band at the end of each piece's range
constexpr uint32_t kIdBase = 0x50000000u;

float EnvFloat(const char* name, float fallback)
{
    const char* v = std::getenv(name);
    if (v == nullptr || *v == '\0')
        return fallback;
    const float f = std::strtof(v, nullptr);
    return std::isfinite(f) ? f : fallback;
}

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
    const float t = std::clamp((x - a) / std::max(b - a, 1e-4f), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

// smooth value noise on a `size` metre lattice, 0..1
float Patch(float x, float z, float size)
{
    const float fx = x / size, fz = z / size;
    const int ix = static_cast<int>(std::floor(fx)), iz = static_cast<int>(std::floor(fz));
    const float tx = fx - ix, tz = fz - iz;
    const float ux = tx * tx * (3.0f - 2.0f * tx), uz = tz * tz * (3.0f - 2.0f * tz);
    const auto h = [&](int a, int b) { return Hash01(ix + a, iz + b, 0u, 0x51u); };
    const float a = h(0, 0) + (h(1, 0) - h(0, 0)) * ux;
    const float b = h(0, 1) + (h(1, 1) - h(0, 1)) * ux;
    return a + (b - a) * uz;
}

bool OptedOut(const char* var)
{
    if (var == nullptr || *var == '\0')
        return false;
    const char* v = std::getenv(var);
    return v != nullptr && v[0] == '0';
}

// smooth value noise with its own lattice salt (one per species group: their patches do not line up)
float PatchSalted(float x, float z, float size, uint32_t salt)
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

uint32_t NameHash(const char* s)
{
    uint32_t h = 2166136261u;
    for (; s && *s; ++s)
        h = (h ^ static_cast<uint8_t>(*s)) * 16777619u;
    return h;
}
} // namespace

void TerrainWgpu::ResetFloorRing(FloorRing& ring, bool forgetModels)
{
    for (auto& entry : ring.cells)
        for (uint32_t id : entry.second.ids)
        {
            _engine.SceneClutterObjectRemoved(id);
            ring.freeIds.push_back(id);
        }
    ring.cells.clear();
    if (forgetModels)
    {
        for (FloorPiece& p : ring.pieces)
        {
            p.shape = nullptr;
            p.failed = false;
        }
        ++ring.shapeEpoch;
    }
}

void TerrainWgpu::ResetFloorClutter(bool forgetModels)
{
    ResetFloorRing(_floorRing, forgetModels);
    ResetFloorRing(_richRing, forgetModels);
}

void TerrainWgpu::UpdateFloorClutter(const Landscape& land, const Vector3& camera)
{
    static const bool floorOn = []
    {
        // on by default since 2026-11-06 (owner); WGR_FLOOR_CLUTTER=0 turns it off
        const char* v = std::getenv("WGR_FLOOR_CLUTTER");
        return v == nullptr || v[0] != '0';
    }();
    // UNDERGROWTH-RICH: on by default since 2026-11-08 (owner; it replaces the procedural OP_UNDERGROWTH ferns, now
    // off by default); OP_UNDERGROWTH_RICH=0 turns it off
    static const bool richOn = !OptedOut("OP_UNDERGROWTH_RICH");
    if (floorOn)
    {
        if (!_floorRing.loaded)
        {
            _floorRing.name = "Floor clutter";
            _floorRing.idBase = 0x50000000u;
            _floorRing.radius = std::clamp(EnvFloat("WGR_FLOOR_CLUTTER_RADIUS", 22.0f), 4.0f, 60.0f);
            _floorRing.spacing = std::clamp(EnvFloat("WGR_FLOOR_CLUTTER_SPACING", 0.8f), 0.3f, 4.0f);
            _floorRing.density = std::clamp(EnvFloat("WGR_FLOOR_CLUTTER_DENSITY", 0.7f), 0.0f, 2.0f);
        }
        UpdateFloorRing(_floorRing, land, camera);
    }
    if (richOn)
    {
        if (!_richRing.loaded)
        {
            _richRing.name = "Undergrowth rich";
            _richRing.rich = true;
            _richRing.idBase = 0x58000000u;
            _richRing.radius = std::clamp(EnvFloat("WGR_UNDERGROWTH_RICH_RADIUS", 50.0f), 8.0f, 120.0f);
            _richRing.spacing = std::clamp(EnvFloat("WGR_UNDERGROWTH_RICH_SPACING", 0.6f), 0.4f, 4.0f);
            _richRing.density = std::clamp(EnvFloat("WGR_UNDERGROWTH_RICH_DENSITY", 1.0f), 0.0f, 3.0f);
        }
        UpdateFloorRing(_richRing, land, camera);
    }
}

void TerrainWgpu::UpdateFloorRing(FloorRing& ring, const Landscape& land, const Vector3& camera)
{
    const float radius = ring.radius, spacing = ring.spacing, density = ring.density;
    if (!ring.loaded)
    {
        ring.loaded = true;
        static const char* const floorManifests[] = {"op_forest_ground\\floor_clutter.json",
                                                     "op_fab_forest\\floor_clutter.json"};
        static const char* const richManifests[] = {"op_forest_ground\\undergrowth_rich.json"};
        const auto load = [&](const char* manifest)
        {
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
                LOG_WARN(Graphics, "{}: {} does not parse", ring.name, manifest);
                return;
            }
            const cJSON* api = cJSON_GetObjectItemCaseSensitive(root, "api");
            const cJSON* optin = cJSON_GetObjectItemCaseSensitive(root, "optin");
            const cJSON* pieces = cJSON_GetObjectItemCaseSensitive(root, "pieces");
            // the rich ring's switch is opt-in (checked by the caller); the floor packs' are opt-out
            const bool out = !ring.rich && OptedOut(cJSON_IsString(optin) ? optin->valuestring : nullptr);
            size_t added = 0;
            if (cJSON_IsNumber(api) && api->valuedouble == 1 && cJSON_IsArray(pieces) && !out)
            {
                const cJSON* e;
                cJSON_ArrayForEach(e, pieces)
                {
                    const auto num = [&](const char* key, float fallback)
                    {
                        const cJSON* v = cJSON_GetObjectItemCaseSensitive(e, key);
                        return cJSON_IsNumber(v) ? static_cast<float>(v->valuedouble) : fallback;
                    };
                    const cJSON* model = cJSON_GetObjectItemCaseSensitive(e, "model");
                    if (!cJSON_IsString(model) || std::string(model->valuestring).find("..") != std::string::npos)
                        continue;
                    FloorPiece p;
                    p.model = model->valuestring;
                    p.weight = std::max(num("weight", 1.0f), 0.0f);
                    const cJSON* scale = cJSON_GetObjectItemCaseSensitive(e, "scale");
                    if (cJSON_IsArray(scale) && cJSON_GetArraySize(scale) == 2)
                    {
                        p.scaleMin = static_cast<float>(cJSON_GetArrayItem(scale, 0)->valuedouble);
                        p.scaleMax = static_cast<float>(cJSON_GetArrayItem(scale, 1)->valuedouble);
                    }
                    p.sink = num("sink", 0.0f);
                    p.tilt = std::clamp(num("tilt", 1.0f), 0.0f, 1.0f);
                    p.range = std::clamp(num("range", radius), kFade + 1.0f, radius);
                    p.patch = std::max(num("patch", 0.0f), 0.0f);
                    p.inner = std::max(num("inner", 1.0f), 0.0f);
                    p.edge = std::max(num("edge", 1.0f), 0.0f);
                    p.outside = std::max(num("outside", 0.0f), 0.0f);
                    p.perM2 = std::max(num("perm2", 0.0f), 0.0f);
                    p.clear = std::clamp(num("clear", 0.0f), 0.0f, 3.0f);
                    p.thin = std::clamp(num("thin", 0.0f), 0.0f, 1.0f);
                    const cJSON* group = cJSON_GetObjectItemCaseSensitive(e, "group");
                    p.group = NameHash(cJSON_IsString(group) ? group->valuestring : p.model.c_str());
                    if (p.weight <= 0.0f || !(p.scaleMin > 0.0f) || p.scaleMax < p.scaleMin)
                        continue;
                    if (!(p.perM2 > 0.0f))
                        ring.weightTotal += p.weight;
                    ring.ranges.push_back(p.range);
                    ring.pieces.push_back(std::move(p));
                    ++added;
                }
            }
            LOG_INFO(Graphics, "{}: {}: {}", ring.name, manifest,
                     out ? std::string("opted out") : std::to_string(added) + " pieces");
            cJSON_Delete(root);
        };
        if (ring.rich)
            for (const char* m : richManifests)
                load(m);
        else
            for (const char* m : floorManifests)
                load(m);
        ring.dead.clear();
        for (size_t i = 0; i < ring.pieces.size(); ++i)
        {
            const FloorPiece& p = ring.pieces[i];
            if (!(p.perM2 > 0.0f))
                continue;
            auto it = std::find_if(ring.dead.begin(), ring.dead.end(), [&](const FloorRing::DeadLayer& l)
                                   { return l.pieces.empty() || ring.pieces[l.pieces[0]].group == p.group; });
            if (it == ring.dead.end())
            {
                ring.dead.emplace_back();
                it = ring.dead.end() - 1;
            }
            it->perM2 = p.perM2;
            it->weightSum += p.weight;
            it->pieces.push_back(i);
        }
        ring.placedPerPiece.assign(ring.pieces.size(), 0u);
        if (ring.rich)
            ring.ranges.push_back(35.0f); // the cover's 35 m step
        std::sort(ring.ranges.begin(), ring.ranges.end());
        ring.ranges.erase(std::unique(ring.ranges.begin(), ring.ranges.end()), ring.ranges.end());
        LOG_INFO(Graphics, "{}: {} pieces, radius {:.0f} m, spacing {:.2f} m, density {:.2f}", ring.name,
                 ring.pieces.size(), radius, spacing, density);
    }
    if (ring.pieces.empty() || !std::isfinite(camera.X()) || !std::isfinite(camera.Z()))
        return;
    // high above the ground (a plane, a freefly overview) the ring is pointless
    const float camX = camera.X(), camZ = camera.Z();
    if (camera.Y() - land.SurfaceY(camX, camZ) > std::max(radius, 30.0f))
    {
        if (!ring.cells.empty())
            ResetFloorRing(ring, false);
        return;
    }

    // one model per frame at most, as the native ring does (a cold model is milliseconds)
    bool loadedThisFrame = false;
    const auto shapeOf = [&](FloorPiece& p) -> LODShapeWithShadow*
    {
        if (p.failed)
            return nullptr;
        if (p.shape)
            return p.shape.GetRef();
        if (loadedThisFrame)
            return nullptr;
        loadedThisFrame = true;
        p.shape = Shapes.New(RStringB(p.model.c_str()), false, true);
        if (!p.shape)
        {
            p.failed = true;
            LOG_WARN(Graphics, "{}: '{}' did not load", ring.name, p.model);
            return nullptr;
        }
        ++ring.shapeEpoch;
        if (p.clear > 0.0f)
        {
            // the lying axis: principal axis of the first level's vertices in XZ, its extent, and the half-width
            if (const Shape* s = p.shape->NLevels() > 0 ? p.shape->LevelOpaque(0) : nullptr; s && s->NVertex() > 1)
            {
                const int n = s->NVertex();
                double mx = 0.0, mz = 0.0;
                for (int v = 0; v < n; ++v)
                    mx += s->Pos(v).X(), mz += s->Pos(v).Z();
                mx /= n, mz /= n;
                double sxx = 0.0, sxz = 0.0, szz = 0.0;
                for (int v = 0; v < n; ++v)
                {
                    const double dx = s->Pos(v).X() - mx, dz = s->Pos(v).Z() - mz;
                    sxx += dx * dx, sxz += dx * dz, szz += dz * dz;
                }
                const double ang = 0.5 * std::atan2(2.0 * sxz, sxx - szz);
                const float ux = static_cast<float>(std::cos(ang)), uz = static_cast<float>(std::sin(ang));
                float lo = 1e9f, hi = -1e9f, wide = 0.0f;
                for (int v = 0; v < n; ++v)
                {
                    const float dx = s->Pos(v).X() - static_cast<float>(mx), dz = s->Pos(v).Z() - static_cast<float>(mz);
                    const float along = dx * ux + dz * uz;
                    lo = std::min(lo, along), hi = std::max(hi, along);
                    wide = std::max(wide, std::abs(-dx * uz + dz * ux));
                }
                p.capA[0] = static_cast<float>(mx) + ux * lo, p.capA[1] = static_cast<float>(mz) + uz * lo;
                p.capB[0] = static_cast<float>(mx) + ux * hi, p.capB[1] = static_cast<float>(mz) + uz * hi;
                p.capR = std::min(wide, 0.8f);
            }
        }
        return p.shape.GetRef();
    };

    const int landRange = land.GetLandRange();
    const float landGrid = land.GetLandGrid();
    const float seaLevel = land.GetSeaLevel();
    // 0: not forest floor; 1: inside the forest (under the canopy); 2: at its edge (forestOuter: lighter);
    // 3: open ground (not a road, dry)
    const auto groundKind = [&](float x, float z) -> int
    {
        const int gx = static_cast<int>(std::floor(x / landGrid));
        const int gz = static_cast<int>(std::floor(z / landGrid));
        if (gx < 0 || gz < 0 || gx >= landRange || gz >= landRange)
            return 0;
        const GeographyInfo g = land.GetGeography(gx, gz);
        if (g.u.road || g.u.track || g.u.waterDepth != 0 || g.u.howManyHardObjects >= 2)
            return 0;
        if (g.u.forestInner)
            return 1;
        if (!g.u.forestOuter)
            return 3;
        // ROUND 9: OFP worlds never set forestInner (Geography.cpp marks every forest square forestOuter), so every
        // forest cell read as "edge" and the interior thinning never ran. A forest cell whose eight neighbours are all
        // forest is inner; the outer ring of a stand stays the edge belt.
        for (int nz = -1; nz <= 1; ++nz)
            for (int nx = -1; nx <= 1; ++nx)
            {
                const int ax = gx + nx, az = gz + nz;
                if ((nx == 0 && nz == 0) || ax < 0 || az < 0 || ax >= landRange || az >= landRange)
                    continue;
                const GeographyInfo n = land.GetGeography(ax, az);
                if (!n.u.forestOuter && !n.u.forestInner)
                    return 2;
            }
        return 1;
    };
    const auto forestFloor = [&](float x, float z)
    {
        const int k = groundKind(x, z);
        return k == 1 || k == 2;
    };

    // UNDERGROWTH-RICH: the weight of each piece at a spot -- its species patch, and where it grows
    std::vector<float> weights(ring.pieces.size());
    const auto richWeights = [&](float x, float z, float d, float edgeMix, bool outside) -> float
    {
        float total = 0.0f;
        for (size_t i = 0; i < ring.pieces.size(); ++i)
        {
            const FloorPiece& p = ring.pieces[i];
            float w = p.perM2 > 0.0f ? 0.0f : p.weight;
            if (p.patch > 0.0f)
            {
                // clumps: a species fills its patches and is rare between them; two octaves so a patch has a
                // ragged rim, not a blob
                const float n = 0.7f * PatchSalted(x, z, p.patch, p.group) +
                                0.3f * PatchSalted(x, z, p.patch * 0.35f, p.group ^ 0x9e3779b9u);
                w *= 0.4f + 2.0f * Smoothstep(0.42f, 0.72f, n);
            }
            w *= outside ? p.outside : p.inner * (1.0f - edgeMix) + p.edge * edgeMix;
            weights[i] = w;
            total += w;
        }
        return total;
    };

    const auto buildCell = [&](int cx, int cz, ClutterMeshCell& cell)
    {
        for (uint32_t id : cell.ids)
        {
            _engine.SceneClutterObjectRemoved(id);
            ring.freeIds.push_back(id);
        }
        cell.ids.clear();
        cell.partial = false;
        cell.builtX = camX;
        cell.builtZ = camZ;
        cell.shapeEpoch = ring.shapeEpoch;
        const int perSide = std::max(1, static_cast<int>(std::lround(kCell / spacing)));
        const uint32_t salt = ring.rich ? 0x7700u : 0u;
        // UNDERGROWTH-RICH (owner 2026-11-07: plants at the forest edge, only some inside): how deep this cell is in
        // the forest, from the share of ring probes (6, 12, 18 m, eight directions) that are inner forest again.
        // 0 at the edge (and in a clearing), 1 well inside; the cover below falls to ~0.3x of the edge's with it.
        float deep = 0.0f;
        if (ring.rich)
        {
            const float mx = (cx + 0.5f) * kCell, mz = (cz + 0.5f) * kCell;
            int inner = 0, total = 0;
            for (int r = 1; r <= 3; ++r)
                for (int a = 0; a < 8; ++a)
                {
                    const float ang = a * 0.785398f;
                    inner += groundKind(mx + std::cos(ang) * 6.0f * r, mz + std::sin(ang) * 6.0f * r) == 1 ? 1 : 0;
                    ++total;
                }
            deep = Smoothstep(0.45f, 1.0f, static_cast<float>(inner) / static_cast<float>(total));
        }
        // the rich ring places a whole cell whatever the camera's distance (no per-candidate range gate), so a cell
        // only has to be rebuilt when its centre crosses the 35 m thinning line (see the rebuild test below)
        const float cellD = std::hypot((cx + 0.5f) * kCell - camX, (cz + 0.5f) * kCell - camZ);
        // DEBUG (round 8): the first rich cells near the camera log where their candidates went
        const bool logCell = ring.rich && cellD < 12.0f && (ring.cellLogs < 4 || ring.logTick % 150 == 0);
        int kinds[4] = {0, 0, 0, 0}, deadCount = 0, plantCount = 0, noShape = 0, cleared = 0;
        float deadLift = 0.0f;
        // DEADWOOD: its own placement, independent of the plants and their cover: each layer puts one piece per
        // `perM2` m^2 of forest floor (kinds 1 and 2), whatever grows there. Deterministic per candidate, so the
        // clearance pass below can ask the same question of the neighbouring cells.
        const auto deadAt = [&](int ccx2, int ccz2, uint32_t k, float x, float z) -> FloorPiece*
        {
            if (!ring.rich || ring.dead.empty())
                return nullptr;
            int dk = -1;
            for (size_t g = 0; g < ring.dead.size(); ++g)
            {
                const FloorRing::DeadLayer& layer = ring.dead[g];
                if (Hash01(ccx2, ccz2, k, 101u + static_cast<uint32_t>(g)) >= layer.perM2 * spacing * spacing)
                    continue;
                if (dk < 0)
                    dk = groundKind(x, z);
                if (dk != 1 && dk != 2)
                    return nullptr;
                const float roll = Hash01(ccx2, ccz2, k, 131u + static_cast<uint32_t>(g)) * layer.weightSum;
                float acc = 0.0f;
                for (size_t pi : layer.pieces)
                    if ((acc += ring.pieces[pi].weight) >= roll)
                        return &ring.pieces[pi];
            }
            return nullptr;
        };
        // ROUND 11 (owner: branches and logs lie on visible litter between the plant clumps): the lying axes of the
        // deadwood with a `clear` distance in this cell and the three cells round it (a 12 m log reaches that far),
        // as world XZ segments; a plant candidate within `clear` of one stays bare
        struct Cap
        {
            float ax, az, bx, bz, r;
        };
        std::vector<Cap> caps;
        bool anyClear = false;
        for (const FloorRing::DeadLayer& layer : ring.dead)
            for (size_t pi : layer.pieces)
                anyClear = anyClear || ring.pieces[pi].clear > 0.0f;
        if (anyClear)
            for (int ncz = cz - 3; ncz <= cz + 3; ++ncz)
                for (int ncx = cx - 3; ncx <= cx + 3; ++ncx)
                    for (int j = 0; j < perSide; ++j)
                        for (int i = 0; i < perSide; ++i)
                        {
                            const uint32_t k = static_cast<uint32_t>(j * perSide + i);
                            const float x = (ncx + (i + Hash01(ncx, ncz, k, 11u + salt)) / perSide) * kCell;
                            const float z = (ncz + (j + Hash01(ncx, ncz, k, 23u + salt)) / perSide) * kCell;
                            FloorPiece* dp = deadAt(ncx, ncz, k, x, z);
                            if (dp == nullptr || !(dp->clear > 0.0f))
                                continue;
                            if (shapeOf(*dp) == nullptr)
                            {
                                if (!dp->failed)
                                    cell.partial = true;
                                continue;
                            }
                            const float scale =
                                dp->scaleMin + (dp->scaleMax - dp->scaleMin) * Hash01(ncx, ncz, k, 67u + salt);
                            const float yaw = Hash01(ncx, ncz, k, 79u + salt) * 6.2831853f;
                            Matrix4 m = MIdentity;
                            m.SetDirectionAndUp(Vector3(std::sin(yaw), 0.0f, std::cos(yaw)), VUp);
                            m.SetScale(scale);
                            m.SetPosition(Vector3(x, 0.0f, z));
                            const Vector3 a(VFastTransform, m, Vector3(dp->capA[0], 0.0f, dp->capA[1]));
                            const Vector3 b(VFastTransform, m, Vector3(dp->capB[0], 0.0f, dp->capB[1]));
                            caps.push_back({a.X(), a.Z(), b.X(), b.Z(), dp->capR * scale + dp->clear});
                        }
        const auto inClearance = [&](float x, float z)
        {
            for (const Cap& c : caps)
            {
                const float ex = c.bx - c.ax, ez = c.bz - c.az;
                const float len2 = ex * ex + ez * ez;
                const float t = len2 > 1e-6f ? std::clamp(((x - c.ax) * ex + (z - c.az) * ez) / len2, 0.0f, 1.0f) : 0.0f;
                const float px = c.ax + ex * t - x, pz = c.az + ez * t - z;
                if (px * px + pz * pz < c.r * c.r)
                    return true;
            }
            return false;
        };
        for (int j = 0; j < perSide; ++j)
            for (int i = 0; i < perSide; ++i)
            {
                const uint32_t k = static_cast<uint32_t>(j * perSide + i);
                const float x = (cx + (i + Hash01(cx, cz, k, 11u + salt)) / perSide) * kCell;
                const float z = (cz + (j + Hash01(cx, cz, k, 23u + salt)) / perSide) * kCell;
                const float d = std::hypot(x - camX, z - camZ);
                if (!ring.rich && d > radius)
                    continue;
                if (logCell)
                    ++kinds[groundKind(x, z)];
                FloorPiece* piece = &ring.pieces.back();
                FloorPiece* const dead = deadAt(cx, cz, k, x, z);
                const bool deadPlaced = dead != nullptr;
                if (deadPlaced)
                    piece = dead;
                if (!ring.rich)
                {
                    // drifts: twice the mean density in the patches, a fifth of it between them
                    const float p = density * (0.2f + 1.8f * Smoothstep(0.3f, 0.75f, Patch(x, z, 6.0f)));
                    if (Hash01(cx, cz, k, 41u) >= p)
                        continue;
                    float acc = 0.0f;
                    const float roll = Hash01(cx, cz, k, 53u) * ring.weightTotal;
                    for (FloorPiece& fp : ring.pieces)
                        if ((acc += fp.weight) >= roll)
                        {
                            piece = &fp;
                            break;
                        }
                }
                else if (!deadPlaced)
                {
                    const int kind = groundKind(x, z);
                    if (kind == 0)
                        continue;
                    bool outside = false;
                    if (kind == 3)
                    {
                        // open ground: only a band just beyond the forest (the transition at an edge or a
                        // clearing), and only the pieces that grow there
                        bool byForest = false;
                        for (int s = 0; s < 4 && !byForest; ++s)
                        {
                            const float ox = (s == 0 ? 15.0f : s == 1 ? -15.0f : 0.0f);
                            const float oz = (s == 2 ? 15.0f : s == 3 ? -15.0f : 0.0f);
                            const int nk = groundKind(x + ox, z + oz);
                            byForest = nk == 1 || nk == 2;
                        }
                        if (!byForest)
                            continue;
                        outside = true;
                    }
                    // light: denser in the canopy's gaps (30 m noise) and at the edge, thinner in the deep shade
                    const float light = Smoothstep(0.25f, 0.8f, PatchSalted(x, z, 30.0f, 0x1167u));
                    const float edgeMix = kind == 2 ? 1.0f : 0.0f;
                    // (owner, 2026-11-07: "packed with different plants"): most of the floor covered where light allows,
                    // a little lighter beyond 35 m where only the tall species remain
                    // (owner: dense at the edge, sparse inside) deep shade keeps ~0.4x of the cover, light gaps ~0.64x
                    const float interior = 1.0f - 0.6f * deep * (1.0f - 0.4f * light);  // gaps keep more of it
                    const float cover = density * (outside ? 0.9f : (0.6f + 0.35f * light + 0.3f * edgeMix) * interior) *
                                        (cellD > 35.0f ? 0.8f : 1.0f);
                    if (Hash01(cx, cz, k, 41u + salt) >= std::min(cover, 0.92f))
                        continue;
                    const float total = richWeights(x, z, d, edgeMix, outside);
                    // the patches: where no species is at home, the floor stays bare
                    if (total < 0.35f * ring.weightTotal / static_cast<float>(ring.pieces.size()) &&
                        Hash01(cx, cz, k, 47u + salt) < 0.25f)
                        continue;
                    if (total <= 0.0f)
                        continue;
                    float acc = 0.0f;
                    const float roll = Hash01(cx, cz, k, 53u + salt) * total;
                    for (size_t n = 0; n < ring.pieces.size(); ++n)
                        if ((acc += weights[n]) >= roll && weights[n] > 0.0f)
                        {
                            piece = &ring.pieces[n];
                            break;
                        }
                    // ROUND 11: the fern carpet thins deep inside (`thin`), and nothing grows on the deadwood's litter
                    if (piece->thin > 0.0f && Hash01(cx, cz, k, 151u + salt) < piece->thin * deep)
                        continue;
                    if (!caps.empty() && inClearance(x, z))
                    {
                        ++cleared;
                        continue;
                    }
                }
                // its range, thinned over the last kFade metres (rebuilt as the camera moves)
                // (round 12, cost) the rich ring honours it too, fading over its last 6 m; its cells are rebuilt when
                // they move 2 m through a range's band (see the rebuild test below)
                if (!ring.rich &&
                    (d > piece->range || Hash01(cx, cz, k, 37u) < Smoothstep(piece->range - kFade, piece->range, d)))
                    continue;
                if (ring.rich && (d > piece->range ||
                                  Hash01(cx, cz, k, 37u + salt) < Smoothstep(piece->range - 6.0f, piece->range, d)))
                    continue;
                if (!ring.rich && !forestFloor(x, z))
                    continue;
                LODShapeWithShadow* shape = shapeOf(*piece);
                if (shape == nullptr)
                {
                    if (!piece->failed)
                        cell.partial = true;
                    noShape += logCell ? 1 : 0;
                    continue;
                }
                float dX = 0.0f, dZ = 0.0f;
                const float y = land.SurfaceY(x, z, &dX, &dZ);
                if (y <= seaLevel + 0.5f)
                    continue;
                // its own scale and yaw (the rich ring varies the tint per instance through map=bush)
                float scale = piece->scaleMin + (piece->scaleMax - piece->scaleMin) * Hash01(cx, cz, k, 67u + salt);
                const float yaw = Hash01(cx, cz, k, 79u + salt) * 6.2831853f;
                // on the slope (as GroundScatter places its pieces): up between world up and the normal
                const Vector3 slope = Vector3(-dX, 1.0f, -dZ).Normalized();
                const Vector3 up = (VUp * (1.0f - piece->tilt) + slope * piece->tilt).Normalized();
                Vector3 dir(std::sin(yaw), 0.0f, std::cos(yaw));
                dir = (dir - up * (dir * up)).Normalized();
                Matrix4 transform = MIdentity;
                transform.SetDirectionAndUp(dir, up);
                transform.SetScale(scale);
                transform.SetPosition(Vector3(x, y, z) - up * (piece->sink * scale) +
                                      transform.Rotate(Vector3(0.0f, -shape->Min().Y(), 0.0f)));
                uint32_t id;
                if (!ring.freeIds.empty())
                {
                    id = ring.freeIds.back();
                    ring.freeIds.pop_back();
                }
                else
                    id = ring.idBase + ring.nextId++;
                // (round 12, cost) a piece lower than 0.8 m (except a log) is drawn by the main camera only: no shadow
                // cascades, no GI voxels or sun proxy, no interior-sky maps -- it casts nothing those would show
                const bool small = ring.rich && piece->clear < 1.0f &&
                                   (shape->Max().Y() - shape->Min().Y()) * scale < 0.8f;
                if (_engine.SceneClutterObjectCreated(id, shape, transform,
                                                      small ? static_cast<uint32_t>(WGR_INSTANCE_MAIN_CAMERA_ONLY) : 0u))
                {
                    cell.ids.push_back(id);
                    if (ring.rich && !ring.placedPerPiece.empty())
                        ++ring.placedPerPiece[static_cast<size_t>(piece - ring.pieces.data())];
                    if (logCell && piece->perM2 > 0.0f)
                    {
                        ++deadCount;
                        // the piece's lowest point over the ground (on flat ground: -sink x scale)
                        deadLift += transform.Position().Y() + shape->Min().Y() * scale - y;
                    }
                    else if (logCell)
                        ++plantCount;
                }
                else
                    ring.freeIds.push_back(id);
            }
        if (logCell && !cell.partial)
        {
            ++ring.cellLogs;
            LOG_INFO(Graphics,
                     "{}: cell {},{} at {:.0f} m (deep {:.2f}): ground kinds 0/1/2/3 = {}/{}/{}/{}, placed {} plants + {} deadwood "
                     "(mean bottom {:+.3f} m over the ground), {} without a shape yet, {} plants cleared round {} deadwood axes",
                     ring.name, cx, cz, cellD, deep, kinds[0], kinds[1], kinds[2], kinds[3], plantCount, deadCount,
                     deadCount ? deadLift / deadCount : 0.0f, noShape, cleared, caps.size());
        }
    };

    const int ccx = static_cast<int>(std::floor(camX / kCell));
    const int ccz = static_cast<int>(std::floor(camZ / kCell));
    const int reach = static_cast<int>(std::ceil(radius / kCell)) + 1;
    const float halfDiag = kCell * 0.7072f;
    for (auto it = ring.cells.begin(); it != ring.cells.end();)
    {
        const int cx = static_cast<int>(it->first >> 32);
        const int cz = static_cast<int>(static_cast<int32_t>(it->first & 0xffffffffu));
        if (std::hypot((cx + 0.5f) * kCell - camX, (cz + 0.5f) * kCell - camZ) - halfDiag > radius)
        {
            for (uint32_t id : it->second.ids)
            {
                _engine.SceneClutterObjectRemoved(id);
                ring.freeIds.push_back(id);
            }
            it = ring.cells.erase(it);
        }
        else
            ++it;
    }
    // a cell that straddles the thinning band of some piece's range follows the camera; the others stay
    const auto inBand = [&](float d)
    {
        for (float r : ring.ranges)
            if (d + halfDiag > r - (ring.rich ? 8.0f : kFade) && d - halfDiag < r)
                return true;
        return false;
    };
    // ROUND 8 (deadwood invisible): the cells used to be visited row by row from the far -z corner, and for the rich
    // ring nearly every cell (its ranges 22-80 m tile the whole ring) sat in some range's band and was rebuilt each
    // time the camera moved a metre. On a drifting camera at a few fps the 16-cell budget went to those rebuilds in
    // the first rows, and the cells round the camera were never built: the interior stations of round 7 stood on
    // bare ground (no plant, no deadwood), 519 of ~1350 cells existed. Now: nearest cells first, and the rich ring
    // (which never gates a candidate by its piece's range) rebuilds a cell only when it crosses the 35 m line.
    if (ring.orderReach != reach)
    {
        ring.orderReach = reach;
        ring.order.clear();
        for (int dz = -reach; dz <= reach; ++dz)
            for (int dx = -reach; dx <= reach; ++dx)
                ring.order.emplace_back(dx, dz);
        std::stable_sort(ring.order.begin(), ring.order.end(), [](const auto& a, const auto& b)
                         { return a.first * a.first + a.second * a.second < b.first * b.first + b.second * b.second; });
    }
    const int budget = ring.rich ? 16 : 12;
    int built = 0;
    for (const auto& [dx, dz] : ring.order)
        {
            if (built >= budget)
                break;
            const int cx = ccx + dx, cz = ccz + dz;
            const float d = std::hypot((cx + 0.5f) * kCell - camX, (cz + 0.5f) * kCell - camZ);
            if (d - halfDiag > radius)
                continue;
            const int64_t key = (static_cast<int64_t>(cx) << 32) | static_cast<uint32_t>(cz);
            auto found = ring.cells.find(key);
            if (found == ring.cells.end())
            {
                ClutterMeshCell cell;
                buildCell(cx, cz, cell);
                ring.cells.emplace(key, std::move(cell));
                ++built;
                continue;
            }
            ClutterMeshCell& cell = found->second;
            bool follow;
            if (ring.rich)
            {
                const float builtD = std::hypot((cx + 0.5f) * kCell - cell.builtX, (cz + 0.5f) * kCell - cell.builtZ);
                follow = (builtD > 35.0f) != (d > 35.0f) || (std::abs(builtD - d) > 2.0f && inBand(d));
            }
            else
                follow = std::hypot(cell.builtX - camX, cell.builtZ - camZ) > 1.0f && inBand(d);
            if (follow || (cell.partial && cell.shapeEpoch != ring.shapeEpoch))
            {
                buildCell(cx, cz, cell);
                ++built;
            }
        }
    if (++ring.logTick % 600 == 0)
    {
        size_t instances = 0;
        for (const auto& entry : ring.cells)
            instances += entry.second.ids.size();
        LOG_INFO(Graphics, "{}: {} cells, {} instances", ring.name, ring.cells.size(), instances);
        if (ring.rich && ring.logTick % 1200 == 0)
        {
            // histogram: instances placed so far per piece group (deadwood layers carry their perM2)
            std::map<std::string, std::pair<uint32_t, float>> byName;
            for (size_t i = 0; i < ring.pieces.size(); ++i)
            {
                std::string n = ring.pieces[i].model;
                const size_t cut = n.find_last_of("\\");
                n = n.substr(cut == std::string::npos ? 0 : cut + 1);
                while (!n.empty() && (std::isdigit(static_cast<unsigned char>(n.back())) || n.back() == '_' || n.back() == '.'))
                    n.pop_back();
                byName[n].first += ring.placedPerPiece[i];
                byName[n].second = ring.pieces[i].perM2;
            }
            std::string line;
            for (const auto& e : byName)
                line += e.first + "=" + std::to_string(e.second.first) + (e.second.second > 0.0f ? "*" : "") + " ";
            LOG_INFO(Graphics, "{}: placed per piece type (* = own density layer): {}", ring.name, line);
        }
    }
}

} // namespace Poseidon
