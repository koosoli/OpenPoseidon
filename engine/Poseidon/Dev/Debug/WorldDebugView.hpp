#pragma once

// The "World" tab of the dev panel (Ctrl+` with --dev): what the game sees, drawn over the world - after Amnesia's
// debug toolbar (Dec, 15 Nov 2026: "Amnesia has a good example showing the mesh of the map, ai paths, geometry";
// "CWA Remastered already has a debug menu ... make sure this all ties in with that").  The views stay on with the
// panel closed, as Amnesia's ticks do.

namespace Poseidon::Dev::WorldDebug
{
void DrawTab(); // the tab's settings (DebugOverlay's main window)
void Draw();    // the views, on ImGui's background layer (DebugOverlay::Render, every frame)
bool AnyOn();
// (tests: triWorldView) bits: 1 geometry, 2 fire, 4 view, 8 walkable, 16 memory, 32 paths, 64 unit info, 128 speed,
// 256 platforms, 512 static objects too; range in metres (<= 0 as it is)
void SetViews(int bits, float range);
} // namespace Poseidon::Dev::WorldDebug
