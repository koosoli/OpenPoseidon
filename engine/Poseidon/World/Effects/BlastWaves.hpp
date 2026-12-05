// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <Poseidon/Foundation/Math/Math3D.hpp>

#include <vector>

namespace Poseidon
{
// SHOCKWAVE (WGR_SHOCKWAVE, on by default since 2026-11-28; =0 off): the blast wave of
// an explosion - the shell of compressed air that runs out from it - bending the picture as it
// passes. Ported from VBS1 Remastered (GPLv3) commit 60a1b09 (BlastWaves.hpp/.cpp).
//
// Each explosion adds one, sized by its charge in kg of TNT. The front's radius follows the
// strong-blast law (Sedov-Taylor: R ~ (E/rho)^(1/5) t^(2/5)) for the first milliseconds and then
// runs on at a little over the speed of sound; it shows out to where the overpressure has fallen
// to a few kPa (a grenade's ~10 m, a shell's ~50 m). The renderer bends the image through each
// live shell (rust/src/shock.rs + shock_mask.wgsl) and, when a front reaches the camera, pulls
// the picture in for a moment (the "thump"). The view jolt is BOOM-SHAKE's (CameraShake), not
// ported again. Also from the fork: a ring of dust raised where the front sweeps the ground (through
// our debris dust, ImpactDebris), a brief pale condensation shell round big blasts in damp air (the
// Wilson cloud), and the observer deafened close in (IAudioSystem::SetDeafen). WGR_BLAST_OBSERVER_FX=0
// turns the observer's thump and deafening off (the world effects stay).
//
// Levers: WGR_SHOCKWAVE (0/1), WGR_SHOCKWAVE_STRENGTH (visual gain, renderer side),
// WGR_SHOCKWAVE_LOG=1 (one line per wave), WGR_SHOCKWAVE_TIMESCALE=<k> (capture lever: 0.02 makes a
// shell last seconds so a scheduled screenshot catches it).
bool ShockwaveEnabled();

class BlastWaves
{
  public:
    static BlastWaves& Instance();

    //! An explosion of the stock `size` (Explosion::_exSize: 0.25 grenade .. 1 shell .. 2+ bombs) at `pos`.
    void AddExplosion(Vector3Par pos, float size) { Add(pos, ChargeFromSize(size)); }
    void Add(Vector3Par pos, float tntKg);
    //! Advance the fronts by game time; `camPos` is the observer for the thump.
    void Simulate(float deltaT, Vector3Par camPos);
    //! The live shells for the renderer, strongest first: per wave 8 floats (centre relative to
    //! `camPos` xyz, radius, shell thickness, strength 0..1, 0, 0) after a 4-float header (count,
    //! thump, 0, 0). Empty when nothing is alive.
    void CollectRender(std::vector<float>& out, Vector3Par camPos) const;
    bool Alive() const { return !_waves.empty() || _thump > 0.01f; }

    //! The charge of a stock explosion from its size S: 3 S^3 kg (a tank shell's S 1 is 3 kg).
    static float ChargeFromSize(float s) { return 3.0f * s * s * s; }

    static constexpr int kMaxDrawn = 8;

  private:
    struct Wave
    {
        Vector3 pos;
        float w = 0;          // kg TNT
        float age = 0;        // s
        float k = 0;          // Sedov: R = k t^0.4
        float t1 = 0, r1 = 0; // where it slows to near the speed of sound
        float tau = 0;
        float rVis = 0;       // m, where it fades from sight
        float amp = 0;        // visual strength
        float radius = 0;
        float height = 0;     // m above the ground
        float lastGround = 0; // ground ring radius at the last step
        float dustAcc = 0, condAcc = 0;
        bool passedCam = false;
    };
    std::vector<Wave> _waves;
    float _thump = 0;
    float _deaf = 0, _deafRecover = 1, _deafSent = 0;

    float Radius(const Wave& w, float age) const;
    float Strength(const Wave& w) const;
    void EmitDust(Wave& w, float groundR, float prevGroundR);
    void EmitCondensation(Wave& w, float deltaT);
};

} // namespace Poseidon
