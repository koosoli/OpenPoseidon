// SPDX-License-Identifier: GPL-3.0-or-later
// SHOCKWAVE: blast waves (see BlastWaves.hpp). Ported from VBS1 Remastered (GPLv3) commit 60a1b09.
#include "BlastWaves.hpp"

#include <Poseidon/Audio/IAudioSystem.hpp>
#include <Poseidon/Core/Global.hpp>
#include <Poseidon/Foundation/Framework/Log.hpp>
#include <Poseidon/Graphics/Rendering/Effects/Smokes.hpp>
#include <Poseidon/World/Effects/ImpactDebris.hpp>
#include <Poseidon/World/Scene/Scene.hpp>
#include <Poseidon/World/Terrain/Landscape.hpp>
#include <Poseidon/World/World.hpp>
#include <Random/randomGen.hpp>

#include <algorithm>
#include <cmath>
#include <cstdlib>

namespace Poseidon
{
namespace
{
constexpr float kSound = 343.0f;  // m/s
constexpr float kRhoAir = 1.225f; // kg/m^3
constexpr float kTnt = 4.184e6f;  // J/kg
constexpr size_t kMaxWaves = 16;

bool BlastLog()
{
    static const bool on = []
    {
        const char* e = std::getenv("WGR_SHOCKWAVE_LOG");
        return e && *e && *e != '0';
    }();
    return on;
}

float Rnd()
{
    return GRandGen.RandomValue();
}

bool ObserverFx()
{
    static const bool on = []
    {
        const char* e = std::getenv("WGR_BLAST_OBSERVER_FX");
        return !(e && e[0] == '0' && e[1] == 0);
    }();
    return on;
}

float Smooth(float a, float b, float x)
{
    float t = std::clamp((x - a) / (b - a), 0.0f, 1.0f);
    return t * t * (3 - 2 * t);
}
} // namespace

bool ShockwaveEnabled()
{
    static const bool on = []
    {
        const char* e = std::getenv("WGR_SHOCKWAVE");
        return !(e && e[0] == '0' && e[1] == 0); // on by default since 2026-11-28 (owner)
    }();
    return on;
}

BlastWaves& BlastWaves::Instance()
{
    static BlastWaves s;
    return s;
}

void BlastWaves::Add(Vector3Par pos, float tntKg)
{
    if (!ShockwaveEnabled() || !(tntKg >= 0.02f) || !std::isfinite(pos.X()) || !std::isfinite(pos.Y()) ||
        !std::isfinite(pos.Z()))
        return;
    Wave w;
    w.pos = pos;
    w.w = tntKg;
    const float ground = GLandscape ? GLandscape->SurfaceYAboveWater(pos.X(), pos.Z()) : pos.Y();
    const float height = std::max(0.0f, pos.Y() - ground);
    w.height = height;
    // A burst on the ground drives the whole charge into the half space above it: as twice the
    // charge in free air, less what the ground soaks up.
    const float surface = height < 2.0f * std::cbrt(tntKg) ? 1.8f : 1.0f;
    const float e = tntKg * kTnt * surface;
    w.k = 1.03f * std::pow(e / kRhoAir, 0.2f);
    // the strong-blast front slows as 0.4 R/t; at 1.25 times the speed of sound it is near enough
    // a sound wave from there on
    w.t1 = std::pow(0.4f * w.k / (1.25f * kSound), 1.0f / 0.6f);
    w.r1 = w.k * std::pow(w.t1, 0.4f);
    w.tau = w.r1 / kSound;
    // seen to where the overpressure has fallen to a few kPa (scaled distance ~35 m/kg^1/3)
    w.rVis = std::clamp(35.0f * std::cbrt(tntKg), 6.0f, 400.0f);
    // how much it shows: a grenade's faintly, a bomb's plainly
    w.amp = std::clamp(0.25f + 0.3f * std::log10(tntKg + 1.0f), 0.2f, 1.0f);
    if (_waves.size() >= kMaxWaves)
    {
        auto it = std::min_element(_waves.begin(), _waves.end(), [](const Wave& a, const Wave& b) { return a.w < b.w; });
        if (it->w > tntKg)
            return;
        _waves.erase(it);
    }
    _waves.push_back(w);
    if (BlastLog())
        LOG_INFO(World, "shockwave: {:.2f} kg TNT at ({:.0f}, {:.0f}) {:.1f} m up, sonic at {:.1f} m / {:.0f} ms, "
                        "seen to {:.0f} m, strength {:.2f}",
                 tntKg, pos.X(), pos.Z(), height, w.r1, w.t1 * 1000.0f, w.rVis, w.amp);
}

float BlastWaves::Radius(const Wave& w, float age) const
{
    if (age <= 0)
        return 0;
    if (age < w.t1)
        return w.k * std::pow(age, 0.4f);
    // a quarter faster than sound at first, settling to it
    const float t = age - w.t1;
    return w.r1 + kSound * t + 0.25f * kSound * w.tau * (1.0f - std::exp(-t / std::max(w.tau, 1e-4f)));
}

float BlastWaves::Strength(const Wave& w) const
{
    // Visible for about 0.3 s, fading from 0.12 s (owner 2026-11-28: the fork's fade by overpressure
    // radius alone hid a 0.65 kg shell's ring within 0.09 s); the radius still thins it, three
    // times further out than the fork's overpressure limit.
    const float in = std::min(1.0f, w.age / 0.008f);
    const float rFar = 3.0f * w.rVis;
    return w.amp * in * (1.0f - Smooth(0.12f, 0.3f, w.age)) * (1.0f - Smooth(0.5f * rFar, rFar, w.radius));
}

void BlastWaves::Simulate(float deltaT, Vector3Par camPos)
{
    // WGR_SHOCKWAVE_TIMESCALE (capture lever, default 1): a shell lives a few tenths of a second;
    // 0.02 stretches it over seconds so a scheduled screenshot can catch it
    static const float timeScale = []
    {
        const char* e = std::getenv("WGR_SHOCKWAVE_TIMESCALE");
        const float v = e && *e ? static_cast<float>(std::atof(e)) : 1.0f;
        return std::isfinite(v) && v > 0.0f ? std::min(v, 10.0f) : 1.0f;
    }();
    deltaT *= timeScale;
    if (!(deltaT > 0))
        return;
    for (size_t i = 0; i < _waves.size();)
    {
        Wave& w = _waves[i];
        const float prevR = w.radius;
        w.age += deltaT;
        w.radius = Radius(w, w.age);
        // the front over the ground: a ring once the sphere reaches it
        const float groundR = std::sqrt(std::max(0.0f, w.radius * w.radius - w.height * w.height));
        EmitDust(w, groundR, w.lastGround);
        w.lastGround = groundR;
        EmitCondensation(w, deltaT);
        // the observer: a front reaching the camera pulls the picture in for a moment, by the
        // scaled distance Z (m per cube root of the charge): Z ~ 14 a blow, ~40 a jolt, past ~70 nothing
        const float dist = camPos.Distance(w.pos);
        if (!w.passedCam && prevR < dist && w.radius >= dist)
        {
            w.passedCam = true;
            const float z = dist / std::cbrt(w.w);
            const float hit = std::clamp(std::pow(14.0f / std::max(z, 1.0f), 1.4f), 0.0f, 1.0f);
            if (hit >= 0.03f)
            {
                _thump = std::max(_thump, hit);
                // close in it deafens: the world dulled, recovering over seconds
                const float deaf = std::clamp((hit - 0.25f) / 0.75f, 0.0f, 1.0f);
                if (deaf > _deaf)
                {
                    _deaf = deaf;
                    _deafRecover = 2.5f + 7.0f * deaf; // seconds to hear again
                }
            }
        }
        if (w.age > 0.32f || w.radius > 3.15f * w.rVis)
            _waves.erase(_waves.begin() + static_cast<std::ptrdiff_t>(i));
        else
            ++i;
    }
    _thump *= std::exp(-deltaT / 0.15f);
    if (_thump < 0.005f)
        _thump = 0;
    if (_deaf > 0)
        _deaf = std::max(0.0f, _deaf - deltaT / std::max(_deafRecover, 0.5f));
    const float deaf = ObserverFx() ? _deaf : 0.0f;
    if (GSoundsys && (std::fabs(deaf - _deafSent) > 0.01f || (deaf == 0.0f && _deafSent != 0.0f)))
    {
        GSoundsys->SetDeafen(deaf);
        _deafSent = deaf;
    }
}

void BlastWaves::CollectRender(std::vector<float>& out, Vector3Par camPos) const
{
    out.clear();
    if (!Alive())
        return;
    struct Pick
    {
        const Wave* w;
        float s;
    };
    Pick picks[kMaxWaves];
    int n = 0;
    for (const Wave& w : _waves)
    {
        const float s = Strength(w);
        if (s >= 0.01f && n < static_cast<int>(kMaxWaves))
            picks[n++] = {&w, s};
    }
    std::sort(picks, picks + n, [](const Pick& a, const Pick& b) { return a.s > b.s; });
    n = std::min(n, kMaxDrawn);
    out.reserve(4 + 8 * n);
    out.push_back(static_cast<float>(n));
    out.push_back(ObserverFx() ? _thump : 0.0f);
    out.push_back(0.0f);
    out.push_back(0.0f);
    for (int i = 0; i < n; i++)
    {
        const Wave& w = *picks[i].w;
        const Vector3 rel = w.pos - camPos;
        out.push_back(rel.X());
        out.push_back(rel.Y());
        out.push_back(rel.Z());
        out.push_back(w.radius);
        // the shell thickens as it runs out; a few tenths of a metre at first
        out.push_back(0.25f + 0.10f * w.radius);
        out.push_back(picks[i].s);
        out.push_back(0.0f);
        out.push_back(0.0f);
    }
}


// A ring of dust thrown up where the front sweeps the ground, running out with it, through our
// debris dust (ImpactDebris: dust bushes, no pieces). Bursts are spread over the area swept so the
// ring has the same density at any frame rate; the total grows with the charge. Ported from VBS1
// Remastered (GPLv3) 60a1b09 (BlastWaves::EmitDust), its puffs replaced by our dust bushes.
void BlastWaves::EmitDust(Wave& w, float groundR, float prevGroundR)
{
    if (w.w < 0.5f || groundR <= prevGroundR || !GLandscape || !ImpactDebris::Enabled())
        return;
    const float reach = 0.7f * w.rVis;
    if (prevGroundR >= reach)
        return;
    const float r1 = std::min(groundR, reach);
    const float total = 8.0f + 40.0f * w.amp * w.amp;
    const float density = total / (3.14159265f * reach * reach);
    w.dustAcc += density * 3.14159265f * (r1 * r1 - prevGroundR * prevGroundR);
    int n = 0;
    while (w.dustAcc >= 1.0f && n < 24)
    {
        w.dustAcc -= 1.0f;
        n++;
        const float r = prevGroundR + (r1 - prevGroundR) * Rnd();
        const float a = 6.2831853f * Rnd();
        const Vector3 dir(std::sin(a), 0, std::cos(a));
        Vector3 p = w.pos + dir * r;
        const float ground = GLandscape->SurfaceY(p.X(), p.Z());
        if (GLandscape->SurfaceYAboveWater(p.X(), p.Z()) > ground + 0.05f)
            continue; // water: its spray is the water blast's
        p[1] = ground + 0.1f;
        const float k = 1.0f - r / reach; // the wind behind the front weakens
        ImpactDebris::Burst b;
        b.pos = p;
        b.normal = VUp;
        b.dir = (dir + VUp * 0.25f).Normalized();
        b.speed = (4.0f + 14.0f * w.amp) * (0.3f + 0.7f * k);
        b.spread = 0.6f;
        b.pieces = 0;
        // under 6: a blast-sized amount gets no cloud at all in the renderer (debris/clouds.rs)
        b.dust = std::min(3.0f + 4.0f * w.amp * k, 5.5f);
        // the ground's own colour, as a round's hit on it has (BuildingBreach GroundImpact), and
        // marked as ground dust so its cloud is not the pale powder of a wall hit (that drew the
        // ring as white blobs in the sun)
        const SurfaceInfo& surface = GLandscape->SurfaceAt(p.X(), p.Z());
        const ImpactDebris::Material material =
            ImpactDebris::ClassifyGround(surface._class.Data(), surface._name.Data());
        b.color[0] = 0.36f, b.color[1] = 0.29f, b.color[2] = 0.21f; // earth
        if (material == ImpactDebris::Material::Sand)
            b.color[0] = 0.66f, b.color[1] = 0.58f, b.color[2] = 0.43f;
        if (material == ImpactDebris::Material::Rock)
            b.color[0] = 0.47f, b.color[1] = 0.46f, b.color[2] = 0.44f;
        b.ground = true;
        b.jitter = 0.5f + 0.02f * r;
        b.lifeScale = 1.0f + w.amp;
        ImpactDebris::Report(b);
    }
}

// In a big blast (15 kg and up) the air behind the front cools as it expands, and in damp air the
// water in it condenses for a moment: a pale shell round the fireball for a few tenths of a second
// (the Wilson cloud). From VBS1 Remastered (GPLv3) 60a1b09, as our sprite puffs.
void BlastWaves::EmitCondensation(Wave& w, float deltaT)
{
    if (w.w < 15.0f || w.age < 0.012f || w.age > 0.3f || !GLandscape || !GScene || !GWorld)
        return;
    const float humid =
        0.3f + 0.7f * std::max({GLandscape->GetRainDensity(), GLandscape->GetFog(), 0.6f * GLandscape->GetOvercast()});
    w.condAcc += 50.0f * humid * w.amp * deltaT / 0.29f;
    static CloudletSource* source = []
    {
        auto* s = new CloudletSource(GScene->Preloaded(CloudletBasic), 1.0f); // (never destroyed)
        s->SetTimes(0.45f, 0.45f);
        s->SetFades(0.15f, 0.03f, 0.35f);
        s->SetColor(Color(0.9f, 0.9f, 0.9f, 1.0f));
        s->SetClimbRate(0.0f, -1.0f, 1.0f);
        return s;
    }();
    const float vFront = w.age < w.t1 ? 0.4f * w.radius / std::max(w.age, 1e-4f) : kSound;
    int n = 0;
    while (w.condAcc >= 1.0f && n < 20)
    {
        w.condAcc -= 1.0f;
        n++;
        Vector3 dir(Rnd() * 2 - 1, Rnd() * 1.4f - 0.2f, Rnd() * 2 - 1);
        if (dir.SquareSize() < 1e-3f)
            continue;
        dir.Normalize();
        const Vector3 p = w.pos + dir * w.radius;
        if (p.Y() < GLandscape->SurfaceYAboveWater(p.X(), p.Z()) + 0.5f)
            continue;
        source->SetSize(0.6f + 0.12f * w.radius);
        source->SetAlpha(0.3f * humid);
        source->SetSpeed(dir * (0.35f * vFront));
        if (Cloudlet* c = source->Drop(p, VZero))
            GWorld->AddCloudlet(c);
    }
}

} // namespace Poseidon
