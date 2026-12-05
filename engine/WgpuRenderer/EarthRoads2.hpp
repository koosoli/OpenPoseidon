#pragma once
// EARTH-ROADS2 (WGR_EARTH_ROADS2=1, off by default): the OSM roads as cross-sectioned ribbons -- carriageway width by
// class and lanes, kerbs and sidewalks in towns, mitred joints, the edges blended into the satellite ground -- shaded
// procedurally in shader3d.wgsl (earth_road2: asphalt, lane paint, paving, kerb stone), after SmartImposter's street
// shading (globe.rchit cityGround, MIT; see THIRD_PARTY_NOTICES.md). Also the lane graph EarthTraffic drives on.
//
// Armed when WGR_EARTH_ROADS2 or WGR_EARTH_TRAFFIC is set at all (any value): the feature worker then builds this
// beside the old ribbons, and the switches choose per frame (so a harness can A/B them in one launch with triSetEnv).
// Unset: nothing is built and nothing changes.
#include "EarthBuildingStream.hpp"
#include <cstdint>
#include <functional>
#include <vector>

namespace Poseidon::EarthRoads2
{
enum Class : uint8_t
{
    Motorway,
    Trunk,
    Primary,
    Secondary,
    Tertiary,
    Unclassified,
    Residential,
    Service,
    Footway, // paved footway, cycleway, pedestrian street: paving
    Track,   // unpaved track, path, bridleway, dirt road
    ClassCount
};
constexpr bool CarClass(Class c) { return c <= Service; }

// One OSM way as the feature parser hands it over (local metres of the patch frame)
struct Pending
{
    std::vector<double> x, z;
    std::vector<uint64_t> keys; // the node's quantised lat/lon: shared nodes are the junctions
    Class cls = Residential;
    float halfWidth = 2.75f;
    uint8_t lanes = 2;
    int8_t oneway = 0;              // 1 along the way, -1 against it
    uint8_t kerb[2] = {0, 0};       // left, right: 0 none, 1 kerb only (sidewalk mapped separately), 2 sidewalk
    float walk = 2.0f;              // sidewalk width
};

// A way the cars drive on: its centre line (x, y, z with the carriageway height), arc length at each point
struct TrafficWay
{
    std::vector<float> x, y, z, s;
    float halfWidth = 3.0f;
    uint8_t lanes = 2;
    int8_t oneway = 0;
    Class cls = Residential;
    uint64_t startKey = 0, endKey = 0;
};

struct Output
{
    std::vector<WgrMeshVertex> vertices;
    std::vector<uint32_t> indices;
    size_t ways = 0;
    std::vector<TrafficWay> traffic;
    bool built = false;
};

constexpr size_t MaxTriangles = 400000;

bool Armed();         // WGR_EARTH_ROADS2 or WGR_EARTH_TRAFFIC set at all
bool On();            // WGR_EARTH_ROADS2=1 now (read per call)
uint64_t NodeKey(double latitude, double longitude);
// Classify a highway way from its tags (tag("key") returns "" when absent). False: not drawn by ROADS2.
bool Classify(const std::function<const char*(const char*)>& tag, Pending& out);
void Build(const std::vector<Pending>& ways, const EarthBuildingStream::Ground& ground, Output& out,
           const std::function<bool()>& cancelled = {});
} // namespace Poseidon::EarthRoads2
