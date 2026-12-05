#pragma once
// The mission editor's windows in the unit window's look (UnitWindow.cpp): waypoint, trigger, group,
// marker and intel. Each is a control added over the stock dialog after it loads; the stock controls
// stay the truth for every attribute of mission.sqm (combos, toolboxes and sliders are read and set
// while hidden, the text fields are placed into the window's panels), so the file format and the
// dialogs' own logic do not change. POSEIDON_OLD_EDDLG=1 brings every stock dialog back,
// POSEIDON_OLD_EDDLG=waypoint,trigger,... only those; the Classic editor style (the default,
// EditorStyle.hpp) all of them.
//
// Ported from the VBS1 Remastered fork (GPL-3.0-or-later): UI/Map/EditorWindows.hpp.

class ControlsContainer;
class Control;

namespace Poseidon
{
namespace EditorWindows
{
enum Kind
{
    KWaypoint,
    KTrigger,
    KGroup,
    KMarker,
    KStrike, // the fork's strikes: not in this game (kept so the numbering matches)
    KIntel,
};
constexpr int kIdc = 9410;
bool Enabled(Kind k);
//! the window over a stock dialog (added to its foreground controls)
Control* Create(ControlsContainer* display, Kind k);
} // namespace EditorWindows
} // namespace Poseidon
