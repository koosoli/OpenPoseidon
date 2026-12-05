#pragma once

// MrDudeX-Ai-Path: ways for men through buildings that touch each other (tunnel pieces, bunker systems, cellars),
// and exits that lie under the terrain.
//
// Background (KI-Wegfindung handover, 2026-11-07): a building's Paths LOD is only ever searched on its own. A man in
// one building who is sent into another leaves through an In%d exit, crosses the 3.125 m terrain grid and enters the
// other building through one of its exits -- and the grid lies on the terrain surface. Buildings whose path points meet
// (a tunnel made of pieces, a bunker with a separate corridor model) could therefore never be crossed underground, and
// an exit that lies under the terrain was walked to on the surface above it.
//
// What this adds, without changing any data format:
//  - Two buildings are LINKED where a path point of one lies within 0.5 m (3D) of a path point of the other. No new
//    named point is needed: existing addons that happen to touch get the same treatment, and nothing that does not
//    touch changes at all.
//  - An exit more than 1.5 m under the terrain cannot be reached over the terrain grid, also under a drawn opening (the
//    grid lies on the terrain there too: lauf5, the foot of a ramp). Exits on the surface are preferred; a building
//    whose exits are all below keeps them. IsBuried (start points) still lets a drawn opening count as open.
//
// Switches (environment, read once):
//  POSEIDON_AI_HOUSE_LINK=0    no linked search at all -- the CWR-CE behaviour
//  POSEIDON_AI_BURIED_EXITS=1  buried exits are chosen like any other exit again
//  POSEIDON_AI_PATHLOG_HOUSE=1 log every linked path that is built

#include <Poseidon/Foundation/Math/Math3D.hpp>

#include <vector>

namespace Poseidon
{

class IPaths;

struct HouseLinkStep
{
    const IPaths* house;
    int index;   // path point index in house
    Vector3 pos; // world position (animated)
};

namespace HouseLink
{

bool Enabled();
bool SkipBuriedExits();
bool LogPaths();

// more than 1.5 m under the terrain and not inside a drawn terrain hole
bool IsBuried(Vector3Par worldPos);

// The exit of house nearest to pos (3D, like IPaths::FindNearestExit), preferring exits on the terrain surface.
// Returns the path point index, or -1 when the house has no exits.
int FindNearestExit(const IPaths* house, Vector3Par pos, Vector3& ret);

// house has at least one exit on the terrain surface (or the buried-exit rule is switched off)
bool HasSurfaceExit(const IPaths* house);

// Shortest way from (fromHouse, fromIndex) to (toHouse, toIndex) through houses that are linked to fromHouse (at most
// 32 houses). out receives every point from start to goal; meeting points of two houses appear once. False when toHouse
// is not linked to fromHouse or no way exists.
bool Search(const IPaths* fromHouse, int fromIndex, const IPaths* toHouse, int toIndex,
            std::vector<HouseLinkStep>& out);

// Among the houses linked to start (start included): the exit on the terrain surface nearest to pos.
bool FindLinkedSurfaceExit(const IPaths* start, Vector3Par pos, const IPaths*& house, int& index, Vector3& exitPos);

} // namespace HouseLink

} // namespace Poseidon
