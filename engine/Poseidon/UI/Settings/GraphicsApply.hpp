#pragma once

// GraphicsConfig → live engine bridge.
//
// The Settings/ layer is allowed to know about engine globals
// (GScene + GEngine) here because this module is the boundary
// between "config value" and "running renderer".  Two callers:
//
//   - GameApplication::LoadAndApplyGraphicsConfig at boot.
//   - GraphicsPage's row handlers on every live row change.
//
// Tier→engine-value mappings live in this TU so both callers see the
// same translation table; changing a mapping touches one place.

#include <string>

#include <Poseidon/UI/Settings/GraphicsConfig.hpp>

namespace Poseidon
{
// File version of the DLSS runtime actually in play, e.g. "310.7.0" — read from the
// loaded nvngx_dlss.dll module (or the copy beside the exe before NGX loads it).
// Empty when no runtime is present (non-NVIDIA box, GPL build without the snippet).
// Cached after the first call.
std::string DlssRuntimeVersionString();
} // namespace Poseidon

// Push every cfg field into the live engine state.  Idempotent — safe
// to call repeatedly, e.g. after every row change.  Reads GScene +
// GEngine + writes to gUserFpsCap (the FPS-cap global defined in
// engine/Poseidon/Core/Game/GameLoop.cpp).

namespace Poseidon
{
float TerrainGridForTier(GraphicsConfig::Tier tier);

// UMBAU-E1 (2026-11-13): what the Shadow Quality row costs at the renderer, once
// POSEIDON_SHADOW_TIERS=1 gives the row a meaning beyond on/off. Only the two fields that
// drive cost: the cascade reach, as a share of the shipped shadow distance
// (Engine::ShadowMapTuning::shadowDistance), and the per-cascade depth-map size.
//
// High and Ultra are the shipped look (1.0, 2048): the Options row's highest label is High, so
// a player who touched the row must still be able to reach today's picture. Medium halves the
// reach, Low quarters it and halves the map. The shorter reach is what saves CPU (fewer casters
// collected and drawn); the map size saves GPU fill and memory only.
//
// The numbers are starting values and NOT measured: no frame time and no picture stands behind
// them yet. Off never reaches the tuning (the scene switches shadows off), so it maps to the
// shipped values like every other unknown tier.
struct ShadowTierCost
{
    float distanceScale;
    int resolution;
};
constexpr ShadowTierCost ShadowCostForTier(GraphicsConfig::Tier tier)
{
    switch (tier)
    {
        case GraphicsConfig::TierLow:
            return {0.25f, 1024};
        case GraphicsConfig::TierMedium:
            return {0.5f, 2048};
        default:
            return {1.0f, 2048};
    }
}

void ApplyGraphicsConfigToEngine(const GraphicsConfig& cfg);

} // namespace Poseidon
