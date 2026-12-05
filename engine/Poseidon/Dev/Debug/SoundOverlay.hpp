#pragma once

// Sound overlay (Open Malprave, Amnesia plan sprint 0 / G2, 13 Nov 2026): what is sounding, where, and how loud,
// drawn over the game. Dec cannot hear; this is how scares and sound work are judged.
//
//   - every 3D sound is a ring at its place in the world (an arrow at the edge of the screen when it is behind or
//     off screen) labelled with its file name, metres and level;
//   - a list at the top left: every sound, loudest first, with a level bar (2D sounds - music, speech, the
//     interface - are only in the list);
//   - the level is what the mixer really put out for that sound in its last block (after its volume, the distance
//     and the master volume), in dB below full scale;
//   - a sound stays up for 1.5 s after it stops (real time), so one shot or one step can be read.
//
// Ctrl+F8 shows / hides it (any build, no --dev needed); script verb triSoundOverlay 0/1.
// Drawn from DebugOverlay::Render on ImGui's background layer, so harness screenshots show it.

namespace Poseidon::Dev::SoundOverlay
{
void SetEnabled(bool on);
bool IsEnabled();
void Toggle();
//! once per frame, inside the ImGui frame (DebugOverlay::Render, before ImGui::Render)
void Draw();
} // namespace Poseidon::Dev::SoundOverlay
