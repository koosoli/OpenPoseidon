// SPDX-License-Identifier: GPL-3.0-or-later
// GROUND-WHITE: the two rules that keep a paged ground bind from sampling the white pad (layer 0).
//
// The defect (2026-11-21, fast flight over Stratis under texture-memory pressure): the texture LRU
// evicted the ground's surface images (the terrain binds once per page window and marks no
// per-frame use, so a bound surface looked idle), and the next window rebind then DEFERRED every
// non-resident image -- surfaces and normals included, not just the satellite/mask pages the
// deferral was written for. A deferred image binds as layer 0, so the whole window came out with
// surfaces 0 and legacy 0 and the near ground drew white until the background decode rebound it.
#pragma once

#include <cstdint>
#include <cstdlib>

namespace TerrainGroundFallback
{
// WGR_GROUND_WHITE_FIX=0 restores the old behaviour, so both arms of an A/B come from one binary.
inline bool Enabled()
{
    static const bool on = []
    {
        const char* v = std::getenv("WGR_GROUND_WHITE_FIX");
        return !(v && v[0] == '0');
    }();
    return on;
}

// May this image wait for a background decode (and bind as layer 0 meanwhile)? Only a terrain page:
// its material keeps a resident fallback image in the meantime. A surface or normal has none.
inline bool MayDeferUpload(bool terrainPage, bool deferEnabled, bool gpuResident)
{
    return terrainPage && deferEnabled && !gpuResident;
}

// An authored (satellite + mask + surfaces) material never keeps layer 0 for its colour while it
// has any resident image: the satellite and its legacy cell image stand in for each other. The
// legacy-only path reads `satellite` as a generated far map with its own flag, so it is untouched.
// Returns true when the material still samples the white pad.
inline bool ResolveWhiteFallback(uint32_t& legacy, uint32_t& satellite, bool authoredStack)
{
    if (authoredStack)
    {
        if (legacy == 0)
            legacy = satellite;
        if (satellite == 0)
            satellite = legacy;
    }
    return legacy == 0 || (authoredStack && satellite == 0);
}
} // namespace TerrainGroundFallback
