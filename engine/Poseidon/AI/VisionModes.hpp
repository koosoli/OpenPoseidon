// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Player vision-mode switch for vehicle optics: N cycles normal -> night vision -> thermal white hot
// -> thermal black hot -> normal, over the modes the vehicle has. Client-side view only.
//
// What a vehicle has: an Arma 2/3 class declares visionMode[] = {"Normal","NVG","Ti"} and
// thermalMode[] = {0,1} (0 white hot, 1 black hot) on the vehicle or on any of its turrets; an OFP
// class has night vision when `nightVision = 1` and no thermal imager unless the config says so.

namespace Poseidon
{
class ParamEntry;

namespace VisionModes
{
enum class Step
{
    Normal = 0,
    NightVision = 1,
    ThermalWhite = 2,
    ThermalBlack = 3
};

struct Capability
{
    bool nv = false;
    bool whiteHot = false;
    bool blackHot = false;
    bool Thermal() const { return whiteHot || blackHot; }
    // something to switch to
    bool Any() const { return nv || Thermal(); }
};

// `legacyNightVision` is the OFP `nightVision` flag of the vehicle type
Capability ParseConfig(const ParamEntry& vehicleClass, bool legacyNightVision);
// the mode after `current` that the vehicle has (wraps through Normal); Normal when it has none
Step Next(const Capability& cap, Step current);
// the mode `current` if the vehicle has it, else Normal
Step Clamp(const Capability& cap, Step current);
// A2 currentVisionMode: 0 normal, 1 night vision, 2 thermal
int A2Mode(Step s);
const char* Name(Step s);

// the player's current mode (one player per client)
Step Current();
void Set(Step s);
// N pressed in a vehicle that has modes: advance, return the new mode
Step Cycle(const Capability& cap);
// Apply the current mode to the view for this frame. `cap` is the player's vehicle's capability, or
// null on foot: leaving the vehicle resets to normal. Returns whether night vision is wanted.
bool Tick(const Capability* cap);
} // namespace VisionModes
} // namespace Poseidon
