// SPDX-License-Identifier: GPL-3.0-or-later
//
// SNOW-ELEMENTS (2026-11-07): snow-covered rocks and shrubs on open ground, and drifts against objects, near the
// camera while snow lies.
//
// Owner: "add some better snow textures and elements for our snow system". The photographed snow ground
// (GROUND-PBR-SNOW, terrain.wgsl snow_pbr) is the floor; these are the things standing in it:
//   * rocks and low shrubs scattered over open ground (not the forest, not a road), in patches; the object snow
//     (gpu_driven.wgsl / shader3d.wgsl object snow) covers their tops as it covers everything else;
//   * a snow drift heaped on the lee side of each of them, and along the lee walls of buildings, churches,
//     towers and walls (the retail models' "class" property), where the wind drops what it carries.
// Built as the forest floor's FLOOR-3D ring is (TerrainWgpuFloorClutter.cpp): the pack's own models through the
// ShapeBank, drawn by the GPU-driven object path as render-only instances, in 8 m cells built once and torn down
// when they leave the ring or the snow goes. Visual only: no collision, no simulation, nothing on the network.
//
// What: op_coast_rocks\snow_clutter.json (@OP_CoastRocks, build_coast_rocks.py), {"api":1, "pieces":[{"model",
// "weight", "scale":[lo,hi], "sink", "tilt", "drift" (0..1 chance of a lee drift)}], "drifts":[{"model", "length"
// (m, at scale 1)}]}. Shrubs may name another pack's model (the forest ground's procedural bushes).
//
// WGR_SNOW_ELEMENTS=1 turns it on (off until the owner has seen it); WGR_SNOW_ELEMENTS_RADIUS=<m> (default 70),
// WGR_SNOW_ELEMENTS_DENSITY=<0..3> (default 1).

#include "TerrainWgpu.hpp"

#include "EngineWgpu.hpp"

#include <Poseidon/AI/Path/AITypes.hpp>
#include <Poseidon/Foundation/Logging/Logging.hpp>
#include <Poseidon/Graphics/Rendering/Shape/Shape.hpp>
#include <Poseidon/IO/Streams/QBStream.hpp>
#include <Poseidon/World/Scene/Object.hpp>
#include <Poseidon/World/Terrain/Landscape.hpp>
#include <cjson/cJSON.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <string>

namespace Poseidon
{
namespace
{
constexpr float kCell = 8.0f;
constexpr uint32_t kIdBase = 0x58000000u;
// the wind the drifts lie in (from the north-west); fixed, so a drift stays where it formed
const Vector3 kDownwind = Vector3(0.6f, 0.0f, -0.8f);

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

float Patch(float x, float z, float size)
{
    const float fx = x / size, fz = z / size;
    const int ix = static_cast<int>(std::floor(fx)), iz = static_cast<int>(std::floor(fz));
    const float tx = fx - ix, tz = fz - iz;
    const float ux = tx * tx * (3.0f - 2.0f * tx), uz = tz * tz * (3.0f - 2.0f * tz);
    const auto h = [&](int a, int b) { return Hash01(ix + a, iz + b, 0u, 0x73u); };
    const float a = h(0, 0) + (h(1, 0) - h(0, 0)) * ux;
    const float b = h(0, 1) + (h(1, 1) - h(0, 1)) * ux;
    return a + (b - a) * uz;
}

// a retail model that gathers a drift along its lee wall: a building, a church, a tower, a wall
bool GathersDrift(const Object* o)
{
    if (o == nullptr || o->GetType() != Primary)
        return false;
    const LODShapeWithShadow* shape = o->GetShape();
    if (shape == nullptr)
        return false;
    std::string cls = shape->PropertyValue("class").Data() ? shape->PropertyValue("class").Data() : "";
    std::transform(cls.begin(), cls.end(), cls.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    return cls == "house" || cls == "church" || cls == "building" || cls == "tower" || cls == "wall" || cls == "fence";
}
} // namespace

void TerrainWgpu::ResetSnowClutter(bool forgetModels)
{
    for (auto& entry : _snowElemCells)
        for (uint32_t id : entry.second.ids)
        {
            _engine.SceneClutterObjectRemoved(id);
            _snowElemFreeIds.push_back(id);
        }
    _snowElemCells.clear();
    if (forgetModels)
    {
        for (FloorPiece& p : _snowElemPieces)
        {
            p.shape = nullptr;
            p.failed = false;
        }
        for (FloorPiece& p : _snowElemDrifts)
        {
            p.shape = nullptr;
            p.failed = false;
        }
        ++_snowElemShapeEpoch;
    }
}

void TerrainWgpu::UpdateSnowClutter(const Landscape& land, const Vector3& camera)
{
    static const bool enabled = []
    {
        const char* v = std::getenv("WGR_SNOW_ELEMENTS");
        return v != nullptr && v[0] == '1';
    }();
    if (!enabled)
        return;
    static const float radius = std::clamp(EnvFloat("WGR_SNOW_ELEMENTS_RADIUS", 70.0f), 10.0f, 200.0f);
    static const float density = std::clamp(EnvFloat("WGR_SNOW_ELEMENTS_DENSITY", 1.0f), 0.0f, 3.0f);

    if (!_snowElemLoaded)
    {
        _snowElemLoaded = true;
        // the CC0 pieces and drifts, and the owner's Megascans snow rocks and bank (@OP_FabSnow, OP_FAB_SNOW=0 off)
        const char* fabOff = std::getenv("OP_FAB_SNOW");
        static const char* const manifests[] = {"op_coast_rocks\\snow_clutter.json", "op_fab_snow\\snow_clutter.json"};
        for (const char* manifest : manifests)
        if (QIFStreamB::AutoBank(manifest) && !(manifest[3] == 'f' && fabOff != nullptr && fabOff[0] == '0'))
        {
            QIFStreamB file;
            file.AutoOpen(manifest);
            const int length = file.rest();
            std::string text(static_cast<size_t>(std::max(length, 0)), '\0');
            if (length > 0 && length < 262144)
                file.read(text.data(), length);
            if (cJSON* root = cJSON_Parse(text.c_str()))
            {
                const auto load = [&](const char* key, std::vector<FloorPiece>& out, float* total)
                {
                    const cJSON* e;
                    cJSON_ArrayForEach(e, cJSON_GetObjectItemCaseSensitive(root, key))
                    {
                        const auto num = [&](const char* k, float fallback)
                        {
                            const cJSON* v = cJSON_GetObjectItemCaseSensitive(e, k);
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
                        p.tilt = std::clamp(num("tilt", 0.5f), 0.0f, 1.0f);
                        // (range carries the lee-drift chance for a piece, the length for a drift)
                        p.range = num(key[0] == 'd' ? "length" : "drift", key[0] == 'd' ? 3.0f : 0.0f);
                        if (p.weight <= 0.0f || !(p.scaleMin > 0.0f) || p.scaleMax < p.scaleMin)
                            continue;
                        if (total)
                            *total += p.weight;
                        out.push_back(std::move(p));
                    }
                };
                load("pieces", _snowElemPieces, &_snowElemWeightTotal);
                load("drifts", _snowElemDrifts, nullptr);
                cJSON_Delete(root);
            }
        }
        LOG_INFO(Graphics, "Snow elements: {} pieces, {} drifts, radius {:.0f} m, density {:.2f}",
                 _snowElemPieces.size(), _snowElemDrifts.size(), radius, density);
    }
    if (_snowElemPieces.empty() || !std::isfinite(camera.X()) || !std::isfinite(camera.Z()))
        return;
    const float camX = camera.X(), camZ = camera.Z();
    // only while snow lies, and not high above the ground
    if (!_snowWasEnabled || camera.Y() - land.SurfaceY(camX, camZ) > radius)
    {
        if (!_snowElemCells.empty())
            ResetSnowClutter();
        return;
    }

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
            LOG_WARN(Graphics, "Snow elements: '{}' did not load", p.model);
            return nullptr;
        }
        ++_snowElemShapeEpoch;
        return p.shape.GetRef();
    };

    const int landRange = land.GetLandRange();
    const float landGrid = land.GetLandGrid();
    const float seaLevel = land.GetSeaLevel();
    const auto openGround = [&](float x, float z)
    {
        const int gx = static_cast<int>(std::floor(x / landGrid));
        const int gz = static_cast<int>(std::floor(z / landGrid));
        if (gx < 0 || gz < 0 || gx >= landRange || gz >= landRange)
            return false;
        const GeographyInfo g = land.GetGeography(gx, gz);
        return !g.u.forestInner && !g.u.road && !g.u.track && g.u.waterDepth == 0 && g.u.howManyHardObjects < 2;
    };

    const auto add = [&](ClutterMeshCell& cell, LODShapeWithShadow* shape, Vector3Par at, Vector3Par dirIn,
                         Vector3Par up, float scale, float sink)
    {
        Vector3 dir = (dirIn - up * (dirIn * up)).Normalized();
        Matrix4 transform = MIdentity;
        transform.SetDirectionAndUp(dir, up);
        transform.SetScale(scale);
        transform.SetPosition(at - up * (sink * scale) + transform.Rotate(Vector3(0.0f, -shape->Min().Y(), 0.0f)));
        uint32_t id;
        if (!_snowElemFreeIds.empty())
        {
            id = _snowElemFreeIds.back();
            _snowElemFreeIds.pop_back();
        }
        else
            id = kIdBase + _snowElemNextId++;
        if (_engine.SceneClutterObjectCreated(id, shape, transform))
            cell.ids.push_back(id);
        else
            _snowElemFreeIds.push_back(id);
    };
    // a drift `length` metres long on the ground at (x, z), its long axis along `along`
    const auto drift = [&](ClutterMeshCell& cell, float x, float z, Vector3Par along, float length, uint32_t k,
                           int cx, int cz) -> bool
    {
        if (_snowElemDrifts.empty())
            return false;
        FloorPiece& d = _snowElemDrifts[static_cast<size_t>(Hash01(cx, cz, k, 131u) * _snowElemDrifts.size()) %
                                        _snowElemDrifts.size()];
        LODShapeWithShadow* shape = shapeOf(d);
        if (shape == nullptr)
        {
            if (!d.failed)
                cell.partial = true;
            return false;
        }
        float dX = 0.0f, dZ = 0.0f;
        const float y = land.SurfaceY(x, z, &dX, &dZ);
        if (y <= seaLevel + 0.5f)
            return false;
        const float scale = std::clamp(length / std::max(d.range, 0.5f), 0.4f, 3.0f) *
                            (d.scaleMin + (d.scaleMax - d.scaleMin) * Hash01(cx, cz, k, 137u));
        const Vector3 up = (VUp * 0.3f + Vector3(-dX, 1.0f, -dZ).Normalized() * 0.7f).Normalized();
        add(cell, shape, Vector3(x, y, z), along, up, scale, d.sink);
        return true;
    };

    const auto buildCell = [&](int cx, int cz, ClutterMeshCell& cell)
    {
        for (uint32_t id : cell.ids)
        {
            _engine.SceneClutterObjectRemoved(id);
            _snowElemFreeIds.push_back(id);
        }
        cell.ids.clear();
        cell.partial = false;
        cell.builtX = camX;
        cell.builtZ = camZ;
        cell.shapeEpoch = _snowElemShapeEpoch;
        // rocks and shrubs on open ground, in patches, each with its lee drift
        constexpr int perSide = 2;
        for (int j = 0; j < perSide; ++j)
            for (int i = 0; i < perSide; ++i)
            {
                const uint32_t k = static_cast<uint32_t>(j * perSide + i);
                const float x = (cx + (i + Hash01(cx, cz, k, 11u)) / perSide) * kCell;
                const float z = (cz + (j + Hash01(cx, cz, k, 23u)) / perSide) * kCell;
                const float p = density * 0.35f * Smoothstep(0.35f, 0.75f, Patch(x, z, 40.0f));
                if (Hash01(cx, cz, k, 41u) >= p || !openGround(x, z))
                    continue;
                float acc = 0.0f;
                const float roll = Hash01(cx, cz, k, 53u) * _snowElemWeightTotal;
                FloorPiece* piece = &_snowElemPieces.back();
                for (FloorPiece& fp : _snowElemPieces)
                    if ((acc += fp.weight) >= roll)
                    {
                        piece = &fp;
                        break;
                    }
                LODShapeWithShadow* shape = shapeOf(*piece);
                if (shape == nullptr)
                {
                    if (!piece->failed)
                        cell.partial = true;
                    continue;
                }
                float dX = 0.0f, dZ = 0.0f;
                const float y = land.SurfaceY(x, z, &dX, &dZ);
                if (y <= seaLevel + 0.5f)
                    continue;
                const float scale = piece->scaleMin + (piece->scaleMax - piece->scaleMin) * Hash01(cx, cz, k, 67u);
                const float yaw = Hash01(cx, cz, k, 79u) * 6.2831853f;
                const Vector3 slope = Vector3(-dX, 1.0f, -dZ).Normalized();
                const Vector3 up = (VUp * (1.0f - piece->tilt) + slope * piece->tilt).Normalized();
                add(cell, shape, Vector3(x, y, z), Vector3(std::sin(yaw), 0.0f, std::cos(yaw)), up, scale, piece->sink);
                if (Hash01(cx, cz, k, 97u) < piece->range)
                {
                    // the lee drift: just downwind of the piece, its long axis across the wind
                    const float size = std::max(shape->Max().X() - shape->Min().X(), shape->Max().Z() - shape->Min().Z()) * scale;
                    const Vector3 across(-kDownwind.Z(), 0.0f, kDownwind.X());
                    drift(cell, x + kDownwind.X() * size * 0.75f, z + kDownwind.Z() * size * 0.75f, across,
                          size * 1.3f, k + 100u, cx, cz);
                }
            }
        // drifts along the lee walls of buildings and walls whose position lies in this cell
        const int gx = static_cast<int>(std::floor((cx + 0.5f) * kCell / landGrid));
        const int gz = static_cast<int>(std::floor((cz + 0.5f) * kCell / landGrid));
        if (gx < 0 || gz < 0 || gx >= landRange || gz >= landRange)
            return;
        const ObjectList& objects = land.GetObjects(gz, gx);
        for (int o = 0; o < objects.Size(); ++o)
        {
            const Object* obj = objects[o];
            if (obj == nullptr)
                continue;
            const Vector3 pos = obj->Position();
            if (static_cast<int>(std::floor(pos.X() / kCell)) != cx || static_cast<int>(std::floor(pos.Z() / kCell)) != cz)
                continue;
            if (!GathersDrift(obj))
                continue;
            const LODShapeWithShadow* shape = obj->GetShape();
            const Vector3 lo = shape->Min(), hi = shape->Max();
            if (hi.Y() - lo.Y() < 1.0f)
                continue;
            // the model's four faces in world space: the one facing downwind gathers the drift
            const Vector3 ax = obj->DirectionModelToWorld(Vector3(1.0f, 0.0f, 0.0f));
            const Vector3 az = obj->DirectionModelToWorld(Vector3(0.0f, 0.0f, 1.0f));
            struct Face
            {
                Vector3 normal, along;
                float offset, length;
            };
            const Face faces[4] = {{ax, az, hi.X(), hi.Z() - lo.Z()},
                                   {-ax, az, -lo.X(), hi.Z() - lo.Z()},
                                   {az, ax, hi.Z(), hi.X() - lo.X()},
                                   {-az, ax, -lo.Z(), hi.X() - lo.X()}};
            const Vector3 centre = obj->PositionModelToWorld(Vector3((lo.X() + hi.X()) * 0.5f, 0.0f, (lo.Z() + hi.Z()) * 0.5f));
            for (int f = 0; f < 4; ++f)
            {
                Vector3 n = faces[f].normal;
                n[1] = 0.0f;
                if (n.SquareSize() < 1e-4f)
                    continue;
                n.Normalize();
                if (n * kDownwind < 0.45f || faces[f].length > 60.0f)
                    continue;
                const float halfAcross = f < 2 ? (hi.X() - lo.X()) * 0.5f : (hi.Z() - lo.Z()) * 0.5f;
                const int count = std::clamp(static_cast<int>(faces[f].length / 3.0f), 1, 8);
                Vector3 along = faces[f].along;
                along[1] = 0.0f;
                along.Normalize();
                for (int s = 0; s < count; ++s)
                {
                    const float t = ((s + 0.5f) / count - 0.5f) * faces[f].length * 0.9f;
                    const float out = std::abs(halfAcross) + 0.6f + 0.4f * Hash01(cx, cz, 200u + o * 8 + s, 151u);
                    const Vector3 at = centre + n * out + along * t;
                    if (!openGround(at.X(), at.Z()) && Hash01(cx, cz, 200u + o * 8 + s, 157u) < 0.5f)
                        continue;
                    drift(cell, at.X(), at.Z(), along, faces[f].length / count * 1.25f, 300u + o * 8 + s, cx, cz);
                }
            }
        }
    };

    const int ccx = static_cast<int>(std::floor(camX / kCell));
    const int ccz = static_cast<int>(std::floor(camZ / kCell));
    const int reach = static_cast<int>(std::ceil(radius / kCell)) + 1;
    const float halfDiag = kCell * 0.7072f;
    for (auto it = _snowElemCells.begin(); it != _snowElemCells.end();)
    {
        const int cx = static_cast<int>(it->first >> 32);
        const int cz = static_cast<int>(static_cast<int32_t>(it->first & 0xffffffffu));
        if (std::hypot((cx + 0.5f) * kCell - camX, (cz + 0.5f) * kCell - camZ) - halfDiag > radius)
        {
            for (uint32_t id : it->second.ids)
            {
                _engine.SceneClutterObjectRemoved(id);
                _snowElemFreeIds.push_back(id);
            }
            it = _snowElemCells.erase(it);
        }
        else
            ++it;
    }
    int built = 0;
    for (int dz = -reach; dz <= reach && built < 10; ++dz)
        for (int dx = -reach; dx <= reach && built < 10; ++dx)
        {
            const int cx = ccx + dx, cz = ccz + dz;
            if (std::hypot((cx + 0.5f) * kCell - camX, (cz + 0.5f) * kCell - camZ) - halfDiag > radius)
                continue;
            const int64_t key = (static_cast<int64_t>(cx) << 32) | static_cast<uint32_t>(cz);
            auto found = _snowElemCells.find(key);
            if (found == _snowElemCells.end())
            {
                ClutterMeshCell cell;
                buildCell(cx, cz, cell);
                _snowElemCells.emplace(key, std::move(cell));
                ++built;
                continue;
            }
            if (found->second.partial && found->second.shapeEpoch != _snowElemShapeEpoch)
            {
                buildCell(cx, cz, found->second);
                ++built;
            }
        }
    if (++_snowElemLogTick % 600 == 0)
    {
        size_t instances = 0;
        for (const auto& entry : _snowElemCells)
            instances += entry.second.ids.size();
        LOG_INFO(Graphics, "Snow elements: {} cells, {} instances", _snowElemCells.size(), instances);
    }
}

} // namespace Poseidon
