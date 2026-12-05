#pragma once
// Interface icons of the mission editor screen, drawn as vector primitives (EditorTheme's
// anti-aliased lines, discs and polygons) in pixels of the current 2D space.
//
// The VBS1 Remastered fork draws these from PAA masks in its own data (vbs1r\ui\icons\*.paa), which
// this project does not ship; the names and the call shape are the fork's (Game/Vbs1/UiIcons.hpp),
// the drawings are ours. Units, vehicles and objects in lists use the tactical symbols
// (TacticalSymbols) instead of the fork's silhouettes.

#include <Poseidon/Graphics/Rendering/ColorsFloat.hpp>

namespace Poseidon::EditorIcons
{
//! a square icon centred at (cx, cy), px = its visible size; false when there is no such icon
bool Draw(const char* name, float cx, float cy, float px, PackedColor c);
//! the category icon of a CfgVehicles class: cat_armor / cat_car / cat_truck / cat_heli / cat_plane /
//! cat_boat / cat_static / cat_logic / cat_objects / cat_support / cat_infantry
const char* CategoryOf(const char* cls);
} // namespace Poseidon::EditorIcons
