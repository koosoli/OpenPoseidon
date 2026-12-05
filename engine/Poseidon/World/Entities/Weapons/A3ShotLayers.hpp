#pragma once

// Arma 3 shot layers (a3ShotLayers[] of a generated weapon class, Arma3WeaponSounds.cpp):
// Arma 3 plays a shot as several sounds at once -- the mechanism, close shots, a mid and a
// distant shot, each faded in and out over distance by its own curve, and tails shaped by
// the land around the gun (trees, forest, meadows, houses, interior). CWA plays one file.

#include <Poseidon/Foundation/Math/Math3D.hpp>
#include <Poseidon/Foundation/Strings/RString.hpp>

#include <memory>
#include <utility>
#include <vector>

namespace Poseidon
{
class ParamEntry;

struct A3ShotLayer
{
    int kind = 0;        // 0 shot, 1 shaped by the land around the gun
    float range = 100;   // metres; not heard past it
    float vol = 1;       // amplitude at full curves
    std::vector<RString> samples;
    std::vector<std::pair<float, float>> rangeCurve;  // metres -> gain (empty: 1)
    std::vector<std::pair<float, float>> volumeCurve; // metres -> gain (empty: 1)
    float env[6] = {0, 0, 0, 0, 0, 0};                 // trees, forest, meadows, houses, sea, interior
};

struct A3ShotLayers
{
    std::vector<A3ShotLayer> layers;
};

// Reads the flat array: per layer kind, range, vol, nSamples, "file"..., nRange, (d, g)...,
// nVolume, (d, g)..., six environment coefficients. Null when it holds no playable layer.
std::shared_ptr<const A3ShotLayers> ParseA3ShotLayers(const ParamEntry& array);

// Plays the layers of one round fired at `pos` as heard from the camera: each layer at the
// gain its curves give at that distance (the volume is chosen so the engine's own distance
// model lands there), tails weighted by the land at the gun, at most two tails.
void PlayA3ShotLayers(const A3ShotLayers& layers, Vector3Par pos, Vector3Par speed);

class AmmoType;
class Object;
class RandomSound;
// Arma 3: where a round lands, the list of the surface Arma 3 names and CWA has none for -- the
// hard ground (stone, gravel: ImpactDebris::ClassifyGround says Rock) and wood (a tree). Null:
// the CWA list the caller chose (hitGround, hitBuilding, hitMan, hitArmor).
const RandomSound* A3HitSoundsFor(const AmmoType& type, const Object* directHit, Vector3Par pos);

// OP_A3_SOUNDLOG=1: a log line for every Arma 3 weapon sound played (layers, fly-by, crack,
// reload, empty click), for tests without ears
bool A3SoundLog();

} // namespace Poseidon
