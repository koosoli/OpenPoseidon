#pragma once
// The mission editor screen over the stock DisplayArcadeMap:
//   top bar     mission + save state, phase Briefing / Mission / Intro / Outro, weather + time
//               (Intel), undo / redo, Open, Save (save / as / merge), Check, Preview (also
//               "from here"), Exit, more (...)
//   left        the tool rail F1-F9 (units, groups, triggers, waypoints, sync, markers, -, objects,
//               templates) and the tool's browser with search and side tabs
//   centre      the stock map with tactical symbols, dashed routes, trigger zones, layers, ruler, zoom
//   right       the mission tree and the inspector of the selection
//   status      cursor grid / position / height, selection count, mission check
// Everything acts through the stock template and dialogs, so mission.sqm does not change.
// Shown only with the Extended editor style (EditorStyle.hpp; Options > Game > Classic / Vanilla,
// POSEIDON_EDITOR); the default Classic style keeps the stock screen.
//
// Ported from the VBS1 Remastered fork (GPL-3.0-or-later): Game/Vbs1/EditorUi.hpp. See
// THIRD_PARTY_NOTICES.md.

class ControlsContainer; // global, as UIControls.hpp declares it

namespace Poseidon
{
class DisplayArcadeMap;
class CStaticMap;
class CStaticMapArcade;
struct ArcadeUnitInfo;
struct ArcadeTemplate;

namespace EditorScreen
{
//! the new screen is on (EditorStyle::Extended())
bool Enabled();
//! per frame from DisplayArcadeMap::OnDraw: lays out the map, draws the screen, handles its mouse
void DrawAndSimulate(DisplayArcadeMap* display, float alpha);

// hooks from the stock map control (CStaticMapArcade, UIMapExt.cpp); all return
// false / do nothing unless the parent is the editor with the new screen on
bool OnKeyDown(ControlsContainer* parent, unsigned key);
bool OnChar(ControlsContainer* parent, unsigned ch);
//! the cursor is over one of the screen's widgets that lie on the map
bool MapInputBlocked(ControlsContainer* parent);
//! a click on the map while the screen picks a point (join group, preview from here, ruler)
bool OnMapClick(ControlsContainer* parent, CStaticMapArcade* map, float x, float y);
//! a double click on the map: places the browser's armed item (unit, object, group, template)
bool OnMapDblClick(ControlsContainer* parent, CStaticMapArcade* map, float x, float y, bool emptySpot);
//! the screen's own map drawing: the placement ghost, the ruler, the preview start
void DrawMapOverlay(CStaticMapArcade* map);

// map layers of the editor (the game's map is not affected)
enum Layer
{
    LGrid = 1,
    LRelief = 2,
    LForest = 4,
    LRoutes = 8,
    LTriggers = 16,
    LLabels = 32,
};
bool LayerOn(const CStaticMap* map, int layer);
//! Alt+wheel over the editor's map turns the selection: the map must not zoom then
bool WheelTaken(const CStaticMap* map);

//! map labels of one frame kept clear of each other: Begin at the start of the
//! map's drawing; Place moves (x, y) down / up to a free spot (2D space fractions),
//! false when none is near - then the label is left out
void BeginMapLabels();
bool PlaceMapLabel(float& x, float& y, float w, float h);

//! the unit's symbol on the editor map (in place of its class icon); pt in pixels
void DrawUnitSymbol(CStaticMap* map, const ArcadeUnitInfo& u, float px, float py, bool friendly, bool active,
                    int groupUnits, bool leader);
// ---- the map's mouse under the screen (pure logic, unit-tested)

//! a rectangle in full-window fractions
struct ScreenRect
{
    float x = 0, y = 0, w = 0, h = 0;
    bool In(float px, float py) const { return px >= x && px <= x + w && py >= y && py <= y + h; }
};
//! the point belongs to the screen, not to the free map: outside the map's rectangle (the side
//! panels, the bars) or on one of the widgets lying on the map (layers, tabs, ruler, popups)
bool PointOverScreen(const ScreenRect* widgets, int count, const ScreenRect& map, float x, float y);

//! A press on the map control is the screen's or the map's for its whole length: decided at the
//! press and kept to its release and click. (The release can land elsewhere: a panel tab opens its
//! panel, the map shrinks, and the cursor is over the panel - not a widget on the map - when the
//! button comes up. Asking again there handed the click to the map, which cleared the selection.)
struct MapPressGate
{
    bool blocked = false;
    void Press(bool overScreen) { blocked = overScreen; }
    bool Blocked() const { return blocked; }
    //! the click ending the press: true = it was the screen's (the gate opens for the next press)
    bool TakeClick()
    {
        const bool b = blocked;
        blocked = false;
        return b;
    }
};

//! the selection is one unit or vehicle: the inspector's Settings... opens the unit window for it
bool SelectionOpensUnitWindow(ArcadeTemplate& t, int* group = nullptr, int* unit = nullptr);
} // namespace EditorScreen
} // namespace Poseidon
