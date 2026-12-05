#pragma once

// AI-DESIGN-RANGE: the stock missions were balanced for the 2001 view distance; the AI's eyes keep it.
//
// In 2001 the AI's sight was the view distance. `ENGINE_CONFIG.tacticalZ` IS the view distance, and it
// is what every AI range is built from: the tactical fog (Landscape::Simulate -> Scene::_tacticalFog),
// the "no farther than this" test in CalcVisibility, and the IR scanner range of armour
// (EntityAIType::GetIRScanRange: clamp(tacticalZ x irScanToEyeFactor, irScanRangeMin, irScanRangeMax),
// for CfgVehicles Tank and every APC clamp(VD, 500, 4000)). The player's default was 900 m; 1985 never
// changes it, Resistance sets 1200 m in nearly every init.sqs, and the authored fog scales from there.
//
// This fork draws 50 km by default, so the same formulas hand a BMP an IR scanner of 4000 m on a clear
// day (it killed the owner's tank and jeep from 1386 m in a stock mission) and a man-spotting range
// limited only by AI_SIGHT_ENV's 1200 / 2500 m caps.
//
// For STOCK content the AI view distance is therefore the one the 2001 engine would have used -- the
// mission's own setViewDistance since this mission phase started, else 900 m -- whatever the player
// renders. Any other mission is untouched unless its description.ext asks for it:
//     aiDesignViewDistance = 900;
// AI_DESIGN_RANGE=0 turns it off; the dev panel (AI tab) flips it at runtime.
//
// Everything here is a function of the mission identity, its scripts and the weather, never of the
// player's graphics settings, so every machine computes the same range.

#include <string_view>

namespace Poseidon::AIDesignRange
{

/// The 2001 default view distance (Flashpoint.cfg viewDistance, and what MP still forces).
inline constexpr float kOriginalViewDistance = 900.0f;

/// Pure: is this mission directory one of the retail campaigns / single missions / menu cutscenes?
/// `missionDir` as GetMissionDirectory() returns it ("campaigns/1985/missions/07HoldMalden.Abel/",
/// "missions/05HeavyMetal.Eden/", "anims/..."); case and slash direction do not matter.
[[nodiscard]] bool IsStockMissionDirectory(std::string_view missionDir);

/// Pure: the AI design view distance, 0 = no cap.
///   requested  -- description.ext aiDesignViewDistance (<= 0: none); wins whenever present;
///   stock      -- IsStockMissionDirectory;
///   scriptVD   -- the last setViewDistance this mission phase ran (<= 0: none).
[[nodiscard]] float DesignViewDistance(bool enabled, bool stock, float requested, float scriptVD);

/// Pure: the view distance the AI uses, given the rendered one and a design value (0 = uncapped).
[[nodiscard]] inline float CapViewDistance(float renderedVD, float design)
{
    return design > 0.0f && design < renderedVD ? design : renderedVD;
}

/// Pure: the 2001 tactical visibility (Landscape::Simulate) for a view distance, rain density 0..1,
/// main-light diffuse red (night) and authored fog 0..1. Dense fog is anchored at 900 m whatever
/// the view distance; clear air scales with it.
[[nodiscard]] float TacticalRange(float viewDistance, float rainDensity, float sunDiffuseR, float fog);

// --- game state -------------------------------------------------------------------------------

[[nodiscard]] bool Enabled();
void SetEnabled(bool on);

/// SetMission: the mission identity and its description.ext request (<= 0: none).
void OnMissionSelected(std::string_view missionDir, float requested);
/// World::InitGeneral: a new mission phase (intro / mission / outro) starts at the default again.
void OnMissionPhaseStart();
/// The setViewDistance script command.
void OnScriptViewDistance(float vd);

[[nodiscard]] bool StockMission();
/// The current design view distance, 0 = none (off, or not stock and not requested).
[[nodiscard]] float Current();
/// The AI's view distance for the rendered `tacticalZ`.
[[nodiscard]] float AIViewDistance(float renderedVD);

} // namespace Poseidon::AIDesignRange
