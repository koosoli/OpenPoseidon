#pragma once
// The mission editor's unit window: one window instead of the stock "Insert unit" dialog. The stock
// dialog (DisplayArcadeUnit, RscDisplayArcadeUnit) is still what is loaded and what saves: its
// controls stay (hidden, or placed into the window's panels for the text fields) and the window
// reads and sets them, so every stock attribute of mission.sqm is kept exactly as before. The
// class list, the read-only weapons / magazines of the class, the ready-made behaviours (init
// snippets) and the init editor are the window's own.
//
// Ported from the VBS1 Remastered fork (GPL-3.0-or-later): UI/Map/UnitWindow.{hpp,cpp}. See
// THIRD_PARTY_NOTICES.md.

class ControlsContainer;
class Control;

namespace Poseidon
{
class DisplayArcadeUnit;

namespace UnitWindow
{
constexpr int kIdc = 9400;
//! the new window is on (EditorStyle::Extended())
bool Enabled();
//! the window's control for the stock unit dialog; the caller adds it to the display's foreground
//! controls after the stock dialog has loaded
Control* Create(DisplayArcadeUnit* display);
//! keys and text of the dialog (true = taken)
bool OnKeyDown(Control* window, unsigned nChar);
bool OnKeyUp(Control* window, unsigned nChar);
bool OnChar(Control* window, unsigned nChar);
} // namespace UnitWindow
} // namespace Poseidon
