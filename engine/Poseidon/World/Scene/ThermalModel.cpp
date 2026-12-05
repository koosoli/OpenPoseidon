// SPDX-License-Identifier: GPL-3.0-or-later
// VBS1R-THERMAL: the heat model (see ThermalModel.hpp). Ported from VBS1 Remastered
// (Object::ThermalAmbient / ThermalRelax, Transport / Man::ThermalSignature, Man / Tank::ThermalSpots;
// commits 0c9ed90, 6213e76, 4023860), GPL-3.0-or-later like this project.
#include <Poseidon/World/Scene/ThermalModel.hpp>

#include <Poseidon/Core/Global.hpp>
#include <Poseidon/World/World.hpp>
#include <Poseidon/World/Scene/Scene.hpp>
#include <Poseidon/World/Terrain/Landscape.hpp>
#include <Poseidon/Graphics/Rendering/Lighting/Lights.hpp>
#include <Poseidon/World/Entities/Infantry/SoldierOld.hpp>
#include <Poseidon/World/Entities/Vehicles/Transport.hpp>
#include <Poseidon/World/Entities/Vehicles/Ground/Tank.hpp>
#include <Poseidon/World/Entities/Vehicles/Ground/Car.hpp>
#include <Poseidon/World/Entities/Vehicles/Air/Helicopter.hpp>
#include <Poseidon/World/Entities/Vehicles/Air/Airplane.hpp>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <unordered_map>

namespace Poseidon::Thermal
{
namespace
{
std::atomic<int> s_mode{0};

float EnvValue(const char* name, float fallback)
{
    const char* v = std::getenv(name);
    if (v == nullptr || v[0] == '\0')
        return fallback;
    const float f = static_cast<float>(std::atof(v));
    return std::isfinite(f) ? f : fallback;
}

float Sat(float v) { return std::clamp(v, 0.0f, 1.0f); }

// per entity: the cached temperatures (VBS1R kept them as mutable members; a side table keeps the
// entity headers untouched). Entries not looked at for a while are dropped.
struct Cache
{
    float hull = -1.0f, hullTime = 0.0f;
    float barrel = 0.0f, barrelTime = -1.0f, barrelShotT = 0.0f;
    float track = -1.0f, trackTime = 0.0f;
    float seen = 0.0f;
};
std::unordered_map<const Object*, Cache> s_cache;
float s_pruneTime = 0.0f;

struct Body
{
    float d2;
    float rec[BodyFloats];
};
struct Spot
{
    float d2;
    float rec[SpotFloats];
};

void AddSpot(std::vector<Spot>& spots, Vector3Par eye, Vector3Par w, float radius, float heat)
{
    if (heat <= 0.005f || !(radius > 0.0f) || !std::isfinite(w.X() + w.Y() + w.Z()))
        return;
    Spot s{};
    s.d2 = (w - eye).SquareSize();
    s.rec[0] = w.X(), s.rec[1] = w.Y(), s.rec[2] = w.Z(), s.rec[3] = radius;
    s.rec[4] = std::min(heat, 1.5f);
    spots.push_back(s);
}

// each shot warms the barrel (+0.05, to 0.7), it cools over ~90 s (VBS1R Man::ThermalSpots)
float BarrelHeat(const EntityAI* ai, Cache& c, float now)
{
    if (!ai)
        return 0.0f;
    const float shotT = now - (Glob.time - ai->GetLastShotTime());
    if (c.barrelTime < 0.0f)
        c.barrelShotT = shotT; // the first look: what was fired before is not known
    else if (now > c.barrelTime)
        c.barrel *= std::exp(-(now - c.barrelTime) / 90.0f);
    c.barrelTime = now;
    if (shotT > c.barrelShotT + 1e-3f)
    {
        c.barrelShotT = shotT;
        c.barrel = std::min(c.barrel + 0.05f, 0.7f);
    }
    return c.barrel;
}
} // namespace

bool Enabled()
{
    static const bool on = EnvValue("WGR_THERMAL", 1.0f) > 0.5f;
    return on;
}

int ViewMode()
{
    if (!Enabled())
        return 0;
    static const int forced = std::clamp(static_cast<int>(EnvValue("WGR_THERMAL_VIEW", 0.0f)), 0, 2);
    return forced > 0 ? forced : s_mode.load(std::memory_order_relaxed);
}

void SetViewMode(int mode) { s_mode.store(std::clamp(mode, 0, 2), std::memory_order_relaxed); }

float DayFactor()
{
    float night = 1.0f;
    if (GScene && GScene->MainLight())
        night = GScene->MainLight()->NightEffect();
    return 1.0f - Sat(night);
}

float Ambient() { return 0.36f + 0.10f * DayFactor(); }

float Relax(float& value, float& lastTime, float target, float tau)
{
    const float now = Glob.time.toFloat();
    if (lastTime <= 0.0f || value < 0.0f)
    {
        value = target;
        lastTime = now;
        return value;
    }
    const float dt = std::max(now - lastTime, 0.0f);
    lastTime = now;
    value += (target - value) * (1.0f - std::exp(-dt / std::max(tau, 1e-3f)));
    return value;
}

void Collect(std::vector<float>& out, float eyeX, float eyeY, float eyeZ)
{
    out.clear();
    const int mode = ViewMode();
    if (mode == 0 || !GWorld)
        return;
    const Vector3 eye(eyeX, eyeY, eyeZ);
    const float now = Glob.time.toFloat();
    const float amb = Ambient();
    static std::vector<Body> bodies;
    static std::vector<Spot> spots;
    bodies.clear();
    spots.clear();

    auto consider = [&](Entity* e) {
        if (!e || !e->GetShape())
            return;
        const LODShape* shape = e->GetShape();
        const Matrix4& m = e->RenderTransform();
        const Vector3 pos = m.Position();
        const float radius = std::max(0.5f, shape->BoundingSphere());
        const float d2 = (pos - eye).SquareSize();
        if (!(d2 < Square(2500.0f + radius)))
            return;
        Cache& c = s_cache[e];
        c.seen = now;
        const bool dead = e->IsDammageDestroyed();
        const Vector3 mn = shape->Min(), mx = shape->Max();
        const float len = std::max(mx.Z() - mn.Z(), 0.5f), hgt = std::max(mx.Y() - mn.Y(), 0.5f);
        float heat = amb + 0.04f;
        float kind = 2.0f; // 0 man, 1 vehicle, 2 other
        const EntityAI* ai = dynamic_cast<const EntityAI*>(e);
        if (const Man* man = dynamic_cast<const Man*>(e))
        {
            kind = 0.0f;
            // body heat; a corpse cools towards ambient over ~15 minutes (VBS1R Man::ThermalSignature)
            heat = Relax(c.hull, c.hullTime, dead ? amb + 0.06f : 0.80f, dead ? 900.0f : 30.0f);
            if (!dead)
            {
                // the face (the eyes' point): skin, warmer than the uniform
                const Vector3 face = man->PositionModelToWorld(man->GetPilotPosition(CamInternal));
                AddSpot(spots, eye, face, 0.32f, 0.2f);
                const float barrel = BarrelHeat(ai, c, now);
                if (barrel > 0.02f && ai->SelectedWeapon() >= 0)
                    AddSpot(spots, eye, face + man->GetWeaponDirection(ai->SelectedWeapon()) * 0.55f - VUp * 0.08f,
                            0.30f, barrel);
            }
        }
        else if (const Transport* veh = dynamic_cast<const Transport*>(e))
        {
            kind = 1.0f;
            // a running engine heats the hull over a minute, it cools for ~5 min after shutdown; a wreck
            // burns hot, then cools slowly (VBS1R Transport::ThermalSignature)
            float target, tau;
            if (dead)
            {
                target = amb + 0.10f, tau = 1200.0f;
                if (c.hull < 0.0f)
                    c.hull = 0.95f, c.hullTime = now;
            }
            else if (!veh->EngineIsOn())
                target = amb + 0.08f, tau = 300.0f;
            else
                target = 0.80f, tau = 60.0f;
            if (c.hull < 0.0f)
                c.hull = veh->EngineIsOn() ? 0.80f : amb + 0.08f, c.hullTime = now;
            const float hull = Relax(c.hull, c.hullTime, target, tau);
            heat = hull;
            if (!dead)
            {
                // how hot the engine runs (0 cold .. 1 running)
                const float eng = Sat((hull - amb - 0.05f) / std::max(0.80f - amb - 0.05f, 0.1f));
                const bool tracked = dynamic_cast<const Tank*>(e) != nullptr;
                const bool car = dynamic_cast<const Car*>(e) != nullptr;
                const bool heli = dynamic_cast<const Helicopter*>(e) != nullptr;
                const bool plane = dynamic_cast<const Airplane*>(e) != nullptr;
                // the hull itself is only warm: the heat is in its parts (VBS1R Tank::ThermalSignature)
                const float over = hull - amb;
                heat = amb + std::min(over, 0.1f) + std::max(over - 0.1f, 0.0f) * 0.45f;
                const float cy = mn.Y() + hgt * 0.5f;
                if (tracked)
                {
                    // the engine deck over the rear hull, the exhaust at the rear plate
                    AddSpot(spots, eye, m.FastTransform(Vector3(0, cy, mn.Z() + len * 0.17f)), len * 0.24f, 0.30f * eng);
                    AddSpot(spots, eye, m.FastTransform(Vector3(0, mn.Y() + hgt * 0.38f, mn.Z() + len * 0.02f)),
                            len * 0.11f, 0.55f * eng);
                }
                else if (car)
                {
                    // a front engine: the bonnet and the grille; the exhaust under the rear
                    AddSpot(spots, eye, m.FastTransform(Vector3(0, cy, mx.Z() - len * 0.15f)), len * 0.20f, 0.35f * eng);
                    AddSpot(spots, eye, m.FastTransform(Vector3(0, mn.Y() + hgt * 0.15f, mn.Z() + len * 0.03f)),
                            len * 0.08f, 0.45f * eng);
                }
                else if (heli)
                {
                    // the turbines on the roof, their exhausts behind them
                    AddSpot(spots, eye, m.FastTransform(Vector3(0, mx.Y() - hgt * 0.30f, (mn.Z() + mx.Z()) * 0.5f)),
                            len * 0.12f, 0.40f * eng);
                    AddSpot(spots, eye, m.FastTransform(Vector3(0, mx.Y() - hgt * 0.32f, (mn.Z() + mx.Z()) * 0.5f - len * 0.12f)),
                            len * 0.08f, 0.60f * eng);
                }
                else if (plane)
                {
                    AddSpot(spots, eye, m.FastTransform(Vector3(0, cy, mn.Z() + len * 0.03f)), len * 0.10f, 0.70f * eng);
                }
                // the running gear: warm from driving, low along both sides
                if (tracked || car)
                {
                    const float speed = e->ObjectSpeed().Size();
                    const float tr = Relax(c.track, c.trackTime, Sat(speed / 12.0f), speed > 1.0f ? 60.0f : 400.0f);
                    AddSpot(spots, eye, m.FastTransform(Vector3(0, mn.Y() + hgt * 0.12f, (mn.Z() + mx.Z()) * 0.5f)),
                            len * 0.5f, 0.22f * tr);
                }
                // the barrel, hot from the breech end out after firing
                const float barrel = BarrelHeat(ai, c, now);
                if (barrel > 0.02f)
                    AddSpot(spots, eye, m.FastTransform(Vector3(0, mx.Y() - hgt * 0.25f, mx.Z() - len * 0.1f)),
                            std::max(len * 0.25f, 1.0f), 0.6f * barrel);
            }
        }
        else if (ai)
        {
            // static weapons and the like: steel at the ground's warmth, plus a barrel
            const float barrel = BarrelHeat(ai, c, now);
            if (barrel > 0.02f)
                AddSpot(spots, eye, m.FastTransform(Vector3(0, mx.Y() - hgt * 0.2f, mx.Z() * 0.6f)), 0.4f, barrel);
        }
        else
            return;
        Body b{};
        b.d2 = d2;
        const Vector3 ctr = m.FastTransform((mn + mx) * 0.5f);
        // a man's box is drawn in a little: the model's box carries the weapon and the stance's reach
        const float shrink = kind == 0.0f ? 0.8f : 0.95f;
        // and a body is no wider than a man: the model box's reach (arms, weapon) made a 2 m hot disc on the
        // ground round each soldier seen from above (capture 2026-11-29)
        const float wideX = (mx.X() - mn.X()) * 0.5f * shrink, wideZ = (mx.Z() - mn.Z()) * 0.5f * shrink;
        const Vector3 ax = m.DirectionAside() * (kind == 0.0f ? std::min(wideX, 0.30f) : wideX);
        const Vector3 ay = m.DirectionUp() * ((mx.Y() - mn.Y()) * 0.5f * (kind == 0.0f ? 0.97f : shrink));
        const Vector3 az = m.Direction() * (kind == 0.0f ? std::min(wideZ, 0.30f) : wideZ);
        const float r[BodyFloats] = {ctr.X(), ctr.Y(), ctr.Z(), std::min(heat, 1.2f), ax.X(), ax.Y(), ax.Z(), kind,
                                     ay.X(),  ay.Y(),  ay.Z(),  0.0f, az.X(), az.Y(), az.Z(), 0.0f};
        std::copy(std::begin(r), std::end(r), b.rec);
        if (std::all_of(std::begin(b.rec), std::end(b.rec), [](float v) { return std::isfinite(v); }))
            bodies.push_back(b);
    };
    for (int i = 0; i < GWorld->NVehicles(); ++i)
        consider(GWorld->GetVehicle(i));
    for (int i = 0; i < GWorld->NAnimals(); ++i)
        consider(GWorld->GetAnimal(i));

    if (now - s_pruneTime > 5.0f || now < s_pruneTime)
    {
        s_pruneTime = now;
        for (auto it = s_cache.begin(); it != s_cache.end();)
            it = now - it->second.seen > 5.0f || now < it->second.seen ? s_cache.erase(it) : std::next(it);
    }

    auto nearer = [](const auto& a, const auto& b) { return a.d2 < b.d2; };
    std::sort(bodies.begin(), bodies.end(), nearer);
    std::sort(spots.begin(), spots.end(), nearer);
    const int nb = std::min<int>(static_cast<int>(bodies.size()), MaxBodies);
    const int ns = std::min<int>(static_cast<int>(spots.size()), MaxSpots);
    float overcast = 0.0f;
    if (GLandscape)
        overcast = Sat(GLandscape->GetOvercast());
    out.reserve(HeaderFloats + nb * BodyFloats + ns * SpotFloats);
    const float header[HeaderFloats] = {float(mode), amb, DayFactor(), float(nb), float(ns), overcast, 0.0f, 0.0f};
    out.insert(out.end(), std::begin(header), std::end(header));
    for (int i = 0; i < nb; ++i)
        out.insert(out.end(), std::begin(bodies[i].rec), std::end(bodies[i].rec));
    for (int i = 0; i < ns; ++i)
        out.insert(out.end(), std::begin(spots[i].rec), std::end(spots[i].rec));
}
} // namespace Poseidon::Thermal
