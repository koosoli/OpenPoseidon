// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// What an Arma world's own CfgWorlds class says about its terrain, carried into the CWA world
// class the engine actually reads (ARMA-WORLD-CFG).
//
// Every Arma world (Arma 1/2/3 through --arma1/2/3, and any OPRW world opened through the map
// browser or --test-world) used to run on a CWA class that only borrowed its worldName: the
// rest -- the map's place names, the map grid, the airfield (ILS approach, taxiways, the
// secondary airstrips), the start date and weather -- came from Everon (Eden) or from the
// mission's own island. Stratis showed Everon's towns on its map, and AI aircraft flew to an
// approach 4.8 km north of Stratis's edge. The data was in the world's config all along.
//
// OP_ARMA_WORLD_CFG=0 restores the old behaviour.

#include <Poseidon/IO/ParamFile/ParamFile.hpp>

namespace Poseidon::Arma1Compat
{

struct WorldConfigApplied
{
    int names = 0;        // place names copied for the map
    int namesSkipped = 0; // nameless or non-label locations (flat areas, strongpoints, ...)
    bool grid = false;
    bool ils = false;
    int secondaryAirports = 0;
    bool startTime = false;
    int envSounds = 0; // EnvSounds slots whose sound the mounted archives carry
};

bool WorldConfigEnabled();
// OP_ARMA_ENV_SOUNDS=0: an Arma 1/2 world keeps CWA's ambient loops instead of its own.
bool EnvSoundsEnabled();

// Copy `src` (an Arma CfgWorlds class) into `dst` (the CWA class the engine reads). Entries
// are written to `dst` itself, never to the class it inherits from. `envSounds` also copies the
// world's EnvSounds loops whose files resolve (Arma 1/2; Arma 3 has its own sound sets).
WorldConfigApplied ApplyArmaWorldEntries(ParamClass& dst, const ParamEntry& src, bool envSounds);

// A modern (OPRW) world loaded in place of the mission's island (--test-world, the map
// browser's local maps): its config.bin lies beside the .wrp in the same archive. Noted at
// load, applied to the mission's world class before the world reads its config.
void NoteSubstitutedWorldFile(const char* wrpPath);
void ApplySubstitutedWorldConfig(const char* worldClass);

} // namespace Poseidon::Arma1Compat
