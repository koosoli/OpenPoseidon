// SPDX-License-Identifier: GPL-3.0-or-later
#include "JetFx.hpp"

#include <Poseidon/Core/Global.hpp>
#include <Poseidon/World/Entities/Vehicles/Air/Airplane.hpp>
#include <Poseidon/World/Scene/Scene.hpp>
#include <Poseidon/Foundation/Framework/Log.hpp>
#include <Poseidon/World/World.hpp>

#include <cstdlib>
#include <cstring>
#include <unordered_map>

namespace Poseidon::JetFx
{
namespace
{
constexpr bool kDefaultOn = true; // keep in step with jet_fx.rs enabled()
constexpr int kMaxJets = 4;
constexpr int kTrailN = 32;
constexpr int kJetFloats = 32;
constexpr int kPointFloats = 8;
constexpr float kRange = 8000.0f;     // m: beyond it a jet is a dot
constexpr float kPropMinAlt = 5000.0f; // m: below it no propeller plane can leave a trail (the air is too warm)
constexpr float kDepositEvery = 1.5f; // s between trail points

bool EnvFlag(const char* name, bool def)
{
    const char* e = std::getenv(name);
    if (!e || !*e)
        return def;
    return *e != '0';
}

struct Point
{
    float x, y, z;
    float t;   // game time deposited
    float cov; // contrail strength then
};

struct State
{
    float seen = 0;
    float lastTime = -1;
    float vx = 0, vy = 0, vz = 0;
    float g = 1.0f;
    float lastDeposit = -1e9f;
    std::vector<Point> trail; // newest first
};

std::unordered_map<const void*, State> s_state;
float s_lastLog = -10.0f;

struct Pick
{
    const Airplane* plane;
    float d2;
};
} // namespace

bool Enabled()
{
    // The renderer's WGR_JET_FX decides what is drawn (and can be flipped live with triRenderTune); the engine
    // only gathers the jets when the variable exists at all (any value, "0" included: a capture starts with it off
    // and switches it on from the script) or the effect is on by default.
    static const bool gather = kDefaultOn || std::getenv("WGR_JET_FX") != nullptr;
    return gather;
}

void Collect(std::vector<float>& out, float camX, float camY, float camZ)
{
    out.clear();
    if (!GWorld || !Enabled())
        return;
    const float now = Glob.time.toFloat();
    const bool force = EnvFlag("WGR_JET_FX_FORCE", false);
    static const bool logOn = EnvFlag("WGR_JET_FX_LOG", false);
    std::vector<Pick> picks;
    for (int i = 0; i < GWorld->NVehicles(); ++i)
    {
        const Airplane* plane = dynamic_cast<const Airplane*>(GWorld->GetVehicle(i));
        if (!plane || !plane->GetShape() || plane->IsDammageDestroyed())
            continue;
        const Matrix4& m = plane->RenderTransform();
        // a propeller plane is worth a slot only at contrail height with its engine running (jets always are)
        if (!IsJet(plane->JetFxMaxSpeed()) && (!plane->EngineIsOn() || m.Position().Y() < kPropMinAlt))
            continue;
        const float dx = m.Position().X() - camX, dy = m.Position().Y() - camY, dz = m.Position().Z() - camZ;
        const float d2 = dx * dx + dy * dy + dz * dz;
        if (d2 < kRange * kRange)
            picks.push_back({plane, d2});
    }
    std::sort(picks.begin(), picks.end(), [](const Pick& a, const Pick& b) { return a.d2 < b.d2; });
    if (picks.size() > static_cast<size_t>(kMaxJets))
        picks.resize(kMaxJets);

    // drop the state of airplanes that are gone
    for (auto it = s_state.begin(); it != s_state.end();)
        it = (now - it->second.seen > 5.0f || now < it->second.seen) ? s_state.erase(it) : std::next(it);
    if (picks.empty())
        return;

    out.assign(4, 0.0f);
    int written = 0;
    for (const Pick& pk : picks)
    {
        const Airplane* plane = pk.plane;
        const LODShape* shape = plane->GetShape();
        const Matrix4& m = plane->RenderTransform();
        const Vector3 mn = shape->Min(), mx = shape->Max();
        const float len = std::max(mx.Z() - mn.Z(), 4.0f);
        const float scale = len / 15.0f;
        const Vector3 ctr = m.FastTransform((mn + mx) * 0.5f);
        const Vector3 vel = plane->ObjectSpeed();
        const float speed = vel.Size();
        const float alt = m.Position().Y();
        State& st = s_state[plane];
        st.seen = now;
        // the load factor: smoothed along the aircraft's up axis
        const float dt = now - st.lastTime;
        if (st.lastTime >= 0.0f && dt > 0.004f && dt < 0.5f)
        {
            const Vector3 acc((vel.X() - st.vx) / dt, (vel.Y() - st.vy) / dt, (vel.Z() - st.vz) / dt);
            const float n = LoadFactor(acc.DotProduct(m.DirectionUp()));
            const float k = 1.0f - std::exp(-dt / 0.3f);
            st.g += (n - st.g) * k;
        }
        if (dt > 0.004f || st.lastTime < 0.0f)
        {
            st.lastTime = now;
            st.vx = vel.X(), st.vy = vel.Y(), st.vz = vel.Z();
        }
        const float maxSpeed = plane->JetFxMaxSpeed();
        // every aircraft with a running engine makes a contrail up high; the burner, cone and vortices are fast jets' only
        const bool jet = IsJet(maxSpeed);
        const float throttle = plane->JetFxThrust();
        const float mach = speed / SpeedOfSound(alt);
        float ab = jet ? Afterburner(throttle, plane->EngineIsOn(), HasBurner(maxSpeed)) : 0.0f;
        float cone = jet ? VapourCone(mach, alt) : 0.0f;
        float wing = jet ? WingVapour(mach, st.g, alt) : 0.0f;
        float contrail = plane->EngineIsOn() ? Contrail(alt, throttle, jet ? Propulsion::Jet : Propulsion::Prop) : 0.0f;
        if (force)
            ab = cone = wing = jet ? 1.0f : 0.0f, contrail = jet ? 1.0f : kPropContrailStrength;
        if (logOn && now - s_lastLog > 2.0f)
        {
            s_lastLog = now;
            LOG_INFO(World, "jetfx: {} {} max {:.0f} mach {:.2f} g {:.1f} alt {:.0f} thr {:.2f} -> ab {:.2f} cone {:.2f} wing {:.2f} contrail {:.2f}",
                     (const char*)plane->GetType()->GetName(), jet ? "jet" : "prop", maxSpeed, mach, st.g, alt, throttle, ab, cone, wing, contrail);
        }
        // the camera inside the airframe (the cockpit): no cloud or flame round the eye
        const Vector3 toCam(camX - ctr.X(), camY - ctr.Y(), camZ - ctr.Z());
        if (toCam.SquareSize() < Square(len * 0.45f))
            ab = cone = wing = 0.0f;

        // the trail: a point every kDepositEvery s at the nozzle, newest first, coverage = strength then
        const Vector3 noz = m.FastTransform(Vector3(0.0f, (mn.Y() + mx.Y()) * 0.5f, mn.Z()));
        if (now - st.lastDeposit > kDepositEvery || now < st.lastDeposit)
        {
            st.lastDeposit = now;
            st.trail.insert(st.trail.begin(), Point{noz.X(), noz.Y(), noz.Z(), now, contrail});
            if (st.trail.size() > static_cast<size_t>(kTrailN - 1))
                st.trail.resize(kTrailN - 1);
        }
        bool anyCover = contrail > 0.002f;
        for (const Point& p : st.trail)
            anyCover = anyCover || p.cov > 0.002f;

        const size_t base = out.size();
        out.resize(base + kJetFloats + kTrailN * kPointFloats, 0.0f);
        float* r = out.data() + base;
        const Vector3 right = m.DirectionAside(), up = m.DirectionUp(), fwd = m.Direction();
        const float inv = speed > 1.0f ? 1.0f / speed : 0.0f;
        const bool moving = speed > 1.0f;
        const float rec[kJetFloats] = {
            ctr.X() - camX, ctr.Y() - camY, ctr.Z() - camZ, scale,
            right.X(), right.Y(), right.Z(), ab,
            up.X(), up.Y(), up.Z(), cone,
            fwd.X(), fwd.Y(), fwd.Z(), wing,
            moving ? vel.X() * inv : fwd.X(), moving ? vel.Y() * inv : fwd.Y(), moving ? vel.Z() * inv : fwd.Z(), speed,
            len * 0.5f, 0.0f, throttle, std::fmod(now, 1000.0f),
            0.0f /* trail count, set below */, (mx.X() - mn.X()) * 0.5f, 0.0f, 0.0f,
            anyCover ? 1.0f : 0.0f, 0.0f, 0.0f, 0.0f};
        std::memcpy(r, rec, sizeof rec);
        int n = 0;
        if (anyCover)
        {
            auto put = [&](float x, float y, float z, float age, float cov)
            {
                float* p = r + kJetFloats + n * kPointFloats;
                p[0] = x - camX, p[1] = y - camY, p[2] = z - camZ, p[3] = age, p[4] = cov;
                ++n;
            };
            put(noz.X(), noz.Y(), noz.Z(), 0.0f, contrail);
            for (const Point& p : st.trail)
                if (n < kTrailN)
                    put(p.x, p.y, p.z, now - p.t, p.cov);
        }
        r[24] = static_cast<float>(n);
        ++written;
    }
    out[0] = static_cast<float>(written);
}
} // namespace Poseidon::JetFx
