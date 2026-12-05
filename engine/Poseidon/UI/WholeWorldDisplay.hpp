// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
class ControlsContainer;
class Display;
#include <string>
namespace Poseidon
{
inline constexpr int WholeWorldMenuId = 62100;
// Main-menu "Whole world": pick a place and the imagery/elevation providers, then restart the engine
// in whole-world (Earth streaming) mode there.
Display* CreateWholeWorldDisplay(ControlsContainer* parent);
// From inside whole-world mode (the mission editor's world map): restart the engine in the editor with the
// mission area moved to latitude/longitude, keeping this process's providers and settings. The caller saves
// the mission to WholeWorldEditorMission() first. False with `error` when the restart could not start.
bool RelaunchWholeWorldEditor(double latitude, double longitude, std::string& error);
std::string WholeWorldEditorMission();
// "Start in the jet (in the air)": the F-16C (OP_F16, the @OP_Jet pack) when the config has it, else the A10.
std::string WholeWorldJetClass();
// The start mission the menu writes (earth-preview.abel/mission.sqm): the soldier at the chosen place (jetClass
// empty), or the player as the pilot of jetClass placed flying there.
std::string WholeWorldMissionSqm(const std::string& jetClass);
// jet_start.sqs, run from the start mission's init.sqs with the jet start: the plane up to 1500 m above the
// ground, level, at `speed` m/s.
std::string WholeWorldJetStartSqs(double speed);
} // namespace Poseidon
