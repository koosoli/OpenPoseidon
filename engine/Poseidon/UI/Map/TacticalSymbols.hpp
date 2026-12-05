#pragma once
// Tactical map symbols for the mission editor, in the spirit of APP-6 / NATO: a frame by
// affiliation (friend rectangle, hostile diamond, neutral square, unknown quatrefoil) filled with
// the side's colour, a function glyph inside (infantry X, armour oval, mechanised X and oval, recon
// slash, anti-tank ^, artillery dot, air defence dome, rotary / fixed wing, wheels, supply bar,
// medic cross, engineer, signal...) and the echelon above (team, squad, section, platoon).
// Everything is drawn as vector primitives (2D polygons on the white texture) in pixels, so the
// symbols are sharp at any zoom; a dark outline keeps them readable on the light map. The role
// comes from the unit's CfgVehicles class (its ancestry and name) and is cached per class.
//
// Ported from the VBS1 Remastered fork (GPL-3.0-or-later): Game/Vbs1/TacticalSymbols.{hpp,cpp}.
// The fork draws through its own UiShapes helpers; the line, disc and ring primitives here are
// ours, on GEngine->DrawPoly. See THIRD_PARTY_NOTICES.md.

#include <Poseidon/Graphics/Core/Engine.hpp>

namespace Poseidon::TacticalSymbols
{
enum class Affil : unsigned char
{
    Friend,
    Hostile,
    Neutral,
    Unknown,
    None // objects, animals, logic: no frame
};

enum class Role : unsigned char
{
    Infantry,
    HQ, // officer: infantry with a staff
    Recon,
    Sniper,
    AntiTank,
    AirDefence,
    Mortar,
    Artillery,
    Missile,
    Armor,
    Mech,
    ReconVeh,
    Wheeled,
    Supply,
    Medic,
    Engineer,
    Signal,
    Helicopter,
    Plane,
    Boat,
    StaticMG,
    Civilian,
    Animal,
    Object,
    Logic,
};

enum class Echelon : unsigned char
{
    None,
    Team,    // fire team / crew
    Squad,   // one dot
    Section, // two dots
    Platoon  // three dots
};

struct Style
{
    PackedColor fill;
    float alpha = 1.0f;
    bool selected = false; // orange outline
    bool hq = false;       // staff below the frame (group leader)
    Echelon echelon = Echelon::None;
    float azimuth = -1000.0f; // radians; < -100: no heading tick
};

//! the editor draws symbols and trigger zones (Ctrl+M toggles back to the stock icons)
bool Enabled();
void SetEnabled(bool on);

//! the role of a CfgVehicles class (cached)
Role Classify(const char* className);
//! the echelon a group of n units shows
Echelon EchelonFor(int units);

//! fill colour of a side (TargetSide values)
PackedColor SideColor(int side);

//! draws a symbol centred at (cx, cy), frame height h, in pixels of the 2D space, clipped to
//! `clip`; returns the half width of the frame
float Draw(float cx, float cy, float h, Affil a, Role r, const Style& st, const Rect2DPixel& clip);

// vector primitives in pixels (also used for the trigger zones)
void Line(float x0, float y0, float x1, float y1, float width, PackedColor c, const Rect2DPixel& clip);
void Disc(float cx, float cy, float r, PackedColor c, const Rect2DPixel& clip);
void FillConvex(const float* x, const float* y, int n, PackedColor c, const Rect2DPixel& clip);
void EllipseRing(float cx, float cy, float rx, float ry, float w, PackedColor c, const Rect2DPixel& clip, int seg = 24);
void DashedLine(float x0, float y0, float x1, float y1, float w, float dash, float gap, PackedColor c,
                const Rect2DPixel& clip);
} // namespace Poseidon::TacticalSymbols
