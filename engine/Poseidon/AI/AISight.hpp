#pragma once

// AI-SIGHT: what the AI can see through what the renderer draws but the 2001 sensor model
// never knew about, and how far it can see in fog and darkness.
//
// The 2001 sensor (`Landscape::Visible`) ray-casts the View Geometry of world objects and the
// terrain. Everything below is invisible to it:
//   * the grass rings (tall grass, meadow tufts) -- renderer-only, not world objects;
//   * lying snow (0.15-0.5 m) -- a terrain displacement, not geometry;
//   * the WGPU layered ground fog and the snowfall fog boost;
//   * how dark the target actually is: moon phase, overcast, and the street lamp or fire
//     he is standing under.
//
// Two separate switches, both OFF by default until the owner has seen the result:
//   AI_FOLIAGE_VIS=1  grass and snow attenuate the eye->target line; the "fire at where he was"
//                     memory shrinks from 30 s to AI_FOLIAGE_FIRE_MEMORY (6 s); a stance change
//                     marks the sensor cell dirty.
//   AI_SIGHT_ENV=1    layered ground fog on the sight line, and darkness as an illuminance at
//                     the target (sky + moon + local lights) mapped to a sight range.
//
// Everything here is a pure function of simulation state (terrain, surface classes,
// geography, the CPU snow field, the sun/moon ephemeris, scene lights), never of the camera
// or a graphics option, so the server's answer is the answer.

#include <cstdint>

#include <Poseidon/Foundation/Math/Math3D.hpp>

namespace Poseidon
{
class Object;
class EntityAI;

namespace AISight
{

[[nodiscard]] bool FoliageEnabled();
[[nodiscard]] bool EnvEnabled();
/// Dev panel (AI tab): flip the two switches at runtime.
void SetFoliageEnabled(bool on);
void SetEnvEnabled(bool on);

/// Seconds an AI keeps firing at a target it no longer sees (30 in 2001).
[[nodiscard]] float FireMemorySeconds();

/// The sampled world. Virtual so the unit tests can supply a flat synthetic field.
struct Field
{
    virtual ~Field() = default;
    virtual float GroundY(float x, float z) const = 0;
    /// 0..1, how much of a full meadow grows here (renderer's grass_edge_presence squared).
    virtual float GrassCover(float x, float z) const = 0;
    /// Height of lying snow above the terrain, metres.
    virtual float SnowDepth(float x, float z) const = 0;
    /// Upper bound of SnowDepth anywhere (0 = no snow at all, skip the lookups).
    virtual float MaxSnowDepth() const = 0;
    /// Optical depth (extinction x path length) of single-tree and bush crowns on the segment a -> b. 0 by default.
    virtual float CrownDepth(Vector3Par a, Vector3Par b) const
    {
        (void)a;
        (void)b;
        return 0.0f;
    }
};

struct Params
{
    float grassHeight = 0.65f; ///< m, effective top of the grass layer (AI_FOLIAGE_GRASS_H)
    float grassK = 0.45f;      ///< extinction per metre in a full meadow (AI_FOLIAGE_GRASS_K)
    float snowK = 40.0f;       ///< per metre: lying snow is opaque
    float eyeClear = 1.0f;     ///< m in front of the eye the observer has parted / looks over
    float targetClear = 0.5f;  ///< m around the target point (his own body flattens it)
    bool crowns = true;        ///< include tree/bush crowns (Field::CrownDepth)
};
[[nodiscard]] const Params& GetParams();

/// Transmittance 0..1 of the line `eye -> point` through grass and snow.
[[nodiscard]] float LineTransmittance(const Field& field, const Params& p, Vector3Par eye, Vector3Par point,
                                      int* samples = nullptr);

/// The visible share of a man standing at ground `footY` with the top of his head at `headY`,
/// mapped to a multiplier on view visibility: 1 when at least half his height shows.
[[nodiscard]] float BodyExposure(const Field& field, const Params& p, Vector3Par eye, Vector3Par feet, float headY,
                                 int* samples = nullptr);

/// Game entry: multiplier for the sensor matrix (`SensorList::UpdateCell`). 1 for vehicles,
/// aircraft, and when AI_FOLIAGE_VIS is off.
[[nodiscard]] float FoliageFactor(const Object* sensor, const EntityAI* target, bool evenWhenOff = false);

/// Harness diagnostics: the transmittance of each of the body sample lines FoliageFactor uses, the heights they
/// aim at (above the feet) and the samples marched. Returns the number of lines (<= 8).
int FoliageLines(const Object* sensor, const EntityAI* target, float* transmittance, float* height, int* samples);

/// The game's grass cover (0..1) and drawn snow depth at a point -- the harness probe uses these.
[[nodiscard]] float GrassCoverAt(float x, float z);
[[nodiscard]] float SnowDepthAt(float x, float z);

/// Transmittance of the WGPU ground fog layer along the line, for the snow-adjusted fog value.
[[nodiscard]] float LayeredFogTransmittance(float weatherFog, float distance, float eyeAboveGround,
                                            float targetAboveGround);

/// AI_SIGHT_ENV: the visual range the 2001 tactical fog would have at the snowfall-boosted fog, as an extra
/// extinction on top of the authored fog (falling snow raises only the RENDER fog, to 0.15..0.60, so without this
/// the player looks into a white-out and the AI looks through it). 1 when nothing is falling.
[[nodiscard]] float SnowfallTransmittance(float authoredFog, float renderFog, float distance);

/// Layered ground fog x snowfall for the line, as CalcVisibility and the "seen now" clock apply it.
[[nodiscard]] float ExtraFogTransmittance(Vector3Par eye, Vector3Par aim);

/// Illuminance-like light level at a point, lux: sky (sun twilight, moon, stars, overcast) and
/// local lights. `skyOnly` skips the scene lights (unit tests).
[[nodiscard]] float SkyLux(float nightEffect, float moonLightAmount, float overcast);
[[nodiscard]] float TargetLux(Vector3Par pos);

/// Range at which a still man is at the threshold of being picked out, for a light level.
[[nodiscard]] float SightRange(float lux, bool nightVision);
/// Darkness multiplier on spotting and recognition at `distance` for that light level.
[[nodiscard]] float DarknessFactor(float lux, float distance, bool nightVision);

/// AI_SIGHT_ENV: how much of the 2001 view-geometry visibility survives the dark, the distance fog and the
/// ground fog layer on this line (1 by day in clear air). The sensor matrix uses it ONLY to decide whether the
/// cell counts as "seen now" -- the clock behind the fire memory -- so an AI that knows of a man does not keep
/// shooting at him across a moonless field or into thick fog. Spotting itself already applies the same terms in
/// TrackTargets/CalcVisibility; they are not applied twice.
[[nodiscard]] float EnvSightFactor(const Object* sensor, const EntityAI* target, bool nightVision);

/// Dev panel (AI tab, "What this AI sees"): every factor on one eye -> target line, computed on demand, whether or
/// not the switches are on (`foliageApplied` / `envApplied` say whether the game uses them). Read-only.
struct Breakdown
{
    float dist = 0;
    float maxRange = 0;     ///< MaxSightRange for this target
    float landView = 1;     ///< 2001 view geometry + terrain (Landscape::Visible)
    float grass = 1;        ///< body exposure through grass alone
    float snow = 1;         ///< body exposure through lying snow alone
    float trees = 1;        ///< body exposure through single-tree / bush crowns alone
    float foliage = 1;      ///< both together (what AI_FOLIAGE_VIS multiplies the cell by)
    float tacticalFog = 1;  ///< 2001 distance fog (authored fog, rain, night)
    float layeredFog = 1;   ///< WGPU ground fog layer
    float snowfall = 1;     ///< falling-snow white-out
    float lux = 1e4f;       ///< light at the target
    float darkness = 1;     ///< DarknessFactor for that light (NVG counted)
    float stance = 1;       ///< target VisibleSize (stance and size)
    bool nightVision = false, foliageApplied = false, envApplied = false;
    float seenNow = 0;      ///< what the "seen now" clock tests: landView x applied foliage x applied env terms
};
[[nodiscard]] Breakdown Explain(const EntityAI* sensor, const EntityAI* target, bool nightVision);

/// Dev panel field-of-view fan: one point of a sight ray -- would a man at `point` be seen from `eye`? Each factor is
/// what the game applies with the switches as they are (`preview` = apply the AI-SIGHT terms even when off). `cone`
/// is the 2001 eye sensitivity for that bearing (1 within 15 deg, 0.5 within 45 deg, 0.15 peripheral to ~100 deg
/// inside 150 m, else 0). Read-only.
struct RaySample
{
    float view = 1, foliage = 1, fog = 1, light = 1, cone = 1, total = 1;
};
RaySample SampleSightRay(const Object* sensor, Vector3Par eye, Vector3Par eyeDir, Vector3Par point, bool nightVision,
                         bool preview);

/// AI_SIGHT_ENV: the farthest an eye picks out this target in clear daylight, whatever the view distance is set to
/// (the 2001 tactical range IS the view distance -- 50 km on a clear day in this fork): a man 1200 m, a ground
/// vehicle 2500 m, an aircraft 5000 m; never beyond the tactical range (fog, rain, night). Radar/IR is separate.
[[nodiscard]] float MaxSightRange(const EntityAI* target);

/// AI-RANGE: the farthest an AI crew opens fire with an unguided shell: 2 s of flight at its muzzle speed, and for
/// guns with a known service range (by ammo class name) never beyond it -- the 73 mm 2A28 Grom of the BMP-1: 1200 m
/// (its CWA config: CfgAmmo Shell maxRange 4000 m, magazine initSpeed 700 m/s, so 2 s alone allowed 1400 m).
[[nodiscard]] float UnguidedShellRange(float initSpeed, const char* ammoName = nullptr);
/// AI-RANGE: one standard deviation of an AI gunner's aiming error with an unguided shell at this range, radians
/// (vertical: range estimation; horizontal is half). Fitted so a tank-sized target is hit about half the time at
/// 800 m and a fifth of the time at 1300 m.
[[nodiscard]] float ShellAimSigma(float distance);

/// Cost counters (simulation thread only).
struct Stats
{
    uint64_t foliageCalls = 0, foliageNs = 0, foliageSamples = 0, foliageHidden = 0;
    uint64_t lightCalls = 0, lightNs = 0;
};
Stats& GetStats();
/// Logs and resets the counters every `periodSec` of game time.
void ReportStats(float nowSec);

} // namespace AISight
} // namespace Poseidon
