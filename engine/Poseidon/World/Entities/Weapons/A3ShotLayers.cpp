// SPDX-License-Identifier: GPL-3.0-or-later
//
// Arma 3 shot layers: reads a3ShotLayers[] back and plays one round as its layers.
// Clean-room: the behaviour follows what the Arma 3 config states (sound sets, shaders,
// range and volume curves, volume expressions over the land); no Arma code is used.

#include <Poseidon/World/Entities/Weapons/A3ShotLayers.hpp>

#include <Poseidon/Audio/SoundScene.hpp>
#include <Poseidon/Core/Global.hpp>
#include <Poseidon/Foundation/Framework/Log.hpp>
#include <Poseidon/IO/ParamFileExt.hpp>
#include <Poseidon/World/Effects/ImpactDebris.hpp>
#include <Poseidon/World/Entities/Vehicles/House.hpp>
#include <Poseidon/World/Entities/Weapons/Weapons.hpp>
#include <Poseidon/World/Scene/Camera/Camera.hpp>
#include <Poseidon/World/Scene/Object.hpp>
#include <Poseidon/World/Scene/Scene.hpp>
#include <Poseidon/World/Terrain/Landscape.hpp>
#include <Poseidon/World/World.hpp>
#include <Random/randomGen.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <string>

namespace Poseidon
{
namespace
{
float CurveAt(const std::vector<std::pair<float, float>>& c, float d)
{
    if (c.empty())
        return 1.0f;
    if (d <= c.front().first)
        return c.front().second;
    for (size_t i = 1; i < c.size(); i++)
        if (d <= c[i].first)
        {
            const float span = c[i].first - c[i - 1].first;
            const float t = span > 0.0f ? (d - c[i - 1].first) / span : 1.0f;
            return c[i - 1].second + (c[i].second - c[i - 1].second) * t;
        }
    return c.back().second;
}

bool IsTreeShape(const Object* obj)
{
    const LODShapeWithShadow* shape = obj ? obj->GetShape() : nullptr;
    if (!shape)
        return false;
    std::string n = (const char*)shape->GetName();
    for (char& c : n)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return n.find("\\tree") != std::string::npos || n.find("\\str_") != std::string::npos ||
           n.find("\\les") != std::string::npos || n.find("\\t_") != std::string::npos;
}

// The land around a point as Arma 3's sound expressions name it (trees, forest, meadows,
// houses, sea, interior), 0..1 each -- the same reading selectBestPlaces uses
// (GameStateExtA2World.cpp). A gun in a burst stays put: the last answer is kept for 2 s
// within 15 m. Interior: the gun stands inside a building's box (shrunk a tenth, below its top).
void LandAround(Vector3Par pos, float env[6])
{
    static Vector3 lastPos(1e9f, 0, 1e9f);
    static float lastTime = -1e9f;
    static float last[6] = {0, 0, 1, 0, 0, 0};
    const float now = Glob.time.toFloat();
    if (lastPos.Distance2(pos) < 15.0f * 15.0f && now - lastTime >= 0.0f && now - lastTime < 2.0f)
    {
        std::copy(last, last + 6, env);
        return;
    }
    float trees = 0, forest = 0, houses = 0, sea = 0, interior = 0;
    if (GLandscape)
    {
        sea = GLandscape->SurfaceY(pos.X(), pos.Z()) < 0.0f ? 1.0f : 0.0f;
        int nTrees = 0, nForest = 0, nHouses = 0;
        int xMin, xMax, zMin, zMax;
        ObjRadiusRectangle(xMin, xMax, zMin, zMax, pos, pos, 50.0f);
        for (int x = xMin; x <= xMax; x++)
            for (int z = zMin; z <= zMax; z++)
            {
                const ObjectList& list = GLandscape->GetObjects(z, x);
                for (int i = 0; i < list.Size(); i++)
                {
                    Object* obj = list[i];
                    if (!obj)
                        continue;
                    Vector3 d = obj->Position() - pos;
                    d[1] = 0;
                    const float d2 = d.SquareSize();
                    if (d2 > 50.0f * 50.0f)
                        continue;
                    if (IsTreeShape(obj))
                    {
                        nForest++;
                        if (d2 < 15.0f * 15.0f)
                            nTrees++;
                    }
                    else if (d2 < 25.0f * 25.0f && dyn_cast<Building>(obj) && obj->GetRadius() > 2.0f)
                    {
                        nHouses++;
                        // inside it: within its box, shrunk by a tenth so a yard or a fence around it
                        // does not count, and below its top
                        if (interior == 0.0f && d2 < 15.0f * 15.0f)
                            if (const LODShapeWithShadow* shape = obj->GetShape())
                            {
                                const Vector3 local(VFastTransform, obj->WorldInvTransform(), pos);
                                const Vector3 lo = shape->Min(), hi = shape->Max();
                                const float mx = 0.1f * (hi.X() - lo.X()), mz = 0.1f * (hi.Z() - lo.Z());
                                if (local.X() > lo.X() + mx && local.X() < hi.X() - mx && local.Z() > lo.Z() + mz &&
                                    local.Z() < hi.Z() - mz && local.Y() > lo.Y() - 0.5f && local.Y() < hi.Y() - 1.0f)
                                    interior = 1.0f;
                            }
                    }
                }
            }
        trees = std::min(1.0f, nTrees / 4.0f);
        forest = std::min(1.0f, nForest / 40.0f);
        houses = std::min(1.0f, nHouses / 3.0f);
    }
    const float meadows = (1.0f - trees) * (1.0f - forest) * (1.0f - houses) * (1.0f - sea);
    const float out[6] = {trees, forest, meadows, houses, sea, interior};
    std::copy(out, out + 6, last);
    std::copy(out, out + 6, env);
    lastPos = pos;
    lastTime = now;
}

} // namespace

bool A3SoundLog()
{
    static const bool on = [] {
        const char* e = std::getenv("OP_A3_SOUNDLOG");
        return e && *e == '1';
    }();
    return on;
}

std::shared_ptr<const A3ShotLayers> ParseA3ShotLayers(const ParamEntry& a)
{
    if (!a.IsArray())
        return nullptr;
    auto out = std::make_shared<A3ShotLayers>();
    const int n = a.GetSize();
    int i = 0;
    auto num = [&](float fallback) {
        if (i >= n)
            return fallback;
        const IParamArrayValue& v = a[i++];
        return v.IsTextValue() ? fallback : v.GetFloat();
    };
    auto count = [&](int max) { return std::clamp(static_cast<int>(num(0.0f)), 0, max); };
    while (i < n && out->layers.size() < 16)
    {
        A3ShotLayer l;
        l.kind = static_cast<int>(num(0.0f));
        l.range = std::max(1.0f, num(100.0f));
        l.vol = num(1.0f);
        const int samples = count(8);
        for (int s = 0; s < samples && i < n; s++)
        {
            const IParamArrayValue& v = a[i++];
            if (v.IsTextValue())
                l.samples.push_back(RString((const char*)v.GetValue()));
        }
        const int nr = count(64);
        for (int k = 0; k < nr; k++)
        {
            const float x = num(0.0f);
            l.rangeCurve.emplace_back(x, num(1.0f));
        }
        const int nv = count(64);
        for (int k = 0; k < nv; k++)
        {
            const float x = num(0.0f);
            l.volumeCurve.emplace_back(x, num(1.0f));
        }
        for (float& e : l.env)
            e = num(0.0f);
        if (!l.samples.empty())
            out->layers.push_back(std::move(l));
    }
    if (out->layers.empty())
        return nullptr;
    return out;
}

void PlayA3ShotLayers(const A3ShotLayers& set, Vector3Par pos, Vector3Par speed)
{
    if (!GSoundScene || !GLOB_SCENE || !GLOB_SCENE->GetCamera())
        return;
    const float d = std::max(0.5f, GLOB_SCENE->GetCamera()->Position().Distance(pos));
    float env[6];
    bool envRead = false;
    struct Pick
    {
        const A3ShotLayer* layer;
        float gain;
    };
    Pick shots[16];
    int nShots = 0;
    Pick tails[2] = {{nullptr, 0.0f}, {nullptr, 0.0f}};
    for (const A3ShotLayer& l : set.layers)
    {
        if (d > l.range || nShots >= 16)
            continue;
        float gain = l.vol;
        if (l.kind == 1)
        {
            if (!envRead)
            {
                LandAround(pos, env);
                envRead = true;
            }
            for (int k = 0; k < 6; k++)
                gain += l.env[k] * env[k];
        }
        gain *= CurveAt(l.rangeCurve, d) * CurveAt(l.volumeCurve, d);
        if (gain < 0.01f)
            continue;
        if (l.kind == 0)
            shots[nShots++] = {&l, gain};
        else if (gain > tails[0].gain)
            tails[1] = tails[0], tails[0] = {&l, gain};
        else if (gain > tails[1].gain)
            tails[1] = {&l, gain};
    }
    const float rndFreq = GRandGen.RandomValue() * 0.06f + 0.97f;
    auto play = [&](const Pick& p) {
        if (!p.layer)
            return;
        const A3ShotLayer& l = *p.layer;
        const int s = std::min(static_cast<int>(GRandGen.RandomValue() * l.samples.size()),
                               static_cast<int>(l.samples.size()) - 1);
        // The engine hears a 3D sound at full strength up to 30 m * sqrt(volume) and fades it
        // as 1/distance past that (DX8Reference.hpp): this volume puts the layer at `gain` here.
        const float ref = p.gain * d;
        const float vol = (ref / 30.0f) * (ref / 30.0f);
        IWave* wave = GSoundScene->OpenAndPlayOnce(l.samples[s], pos, speed, vol, rndFreq);
        if (!wave)
            return;
        GSoundScene->SimulateSpeedOfSound(wave);
        GSoundScene->AddSound(wave);
        if (A3SoundLog())
            LOG_INFO(Audio, "A3SHOT layer {} d={:.0f} gain={:.3f} vol={:.4f}", (const char*)l.samples[s], d, p.gain,
                     vol);
    };
    for (int k = 0; k < nShots; k++)
        play(shots[k]);
    play(tails[0]);
    play(tails[1]);
}

const RandomSound* A3HitSoundsFor(const AmmoType& type, const Object* directHit, Vector3Par pos)
{
    if (directHit)
    {
        if (type._a3HitWood.Size() > 0 && !dyn_cast<const EntityAI>(directHit) && IsTreeShape(directHit))
            return &type._a3HitWood;
        return nullptr;
    }
    if (type._a3HitGroundHard.Size() == 0 || !GLandscape)
        return nullptr;
    const SurfaceInfo& surface = GLandscape->SurfaceAt(pos.X(), pos.Z());
    if (ImpactDebris::ClassifyGround(surface._class.Data(), surface._name.Data()) == ImpactDebris::Material::Rock)
        return &type._a3HitGroundHard;
    return nullptr;
}

} // namespace Poseidon
