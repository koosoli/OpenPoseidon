// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Mapbox Vector Tile (MVT 2.1) reading shared by the Whole World content sources: Overture's building tiles
// (EarthOverture) and OpenFreeMap's OpenMapTiles-schema tiles (EarthVectorTiles). A protobuf field reader, the
// geometry command decoder, gzip, and Web Mercator tile <-> geographic conversion. No allocation beyond the
// decoded result; every read is bounds-checked (the bytes come from the network).
#include <cstdint>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace Poseidon::EarthMvt
{
struct Reader
{
    const uint8_t* p;
    const uint8_t* end;
    bool ok = true;
    uint64_t Varint();
    bool More() const { return ok && p < end; }
    // a protobuf field: its number and wire type, and for length-delimited the bytes
    bool Field(uint32_t& number, uint32_t& wire, Reader& sub, uint64_t& value);
};
inline int64_t Zigzag(uint64_t v) { return int64_t(v >> 1) ^ -int64_t(v & 1); }

// gzip (or bare) to bytes; bytes that are not gzip are copied as they are.
bool Gunzip(const std::vector<uint8_t>& in, std::vector<uint8_t>& out);

using Ring = std::vector<std::pair<int64_t, int64_t>>; // tile units, y down
struct Feature
{
    uint64_t id = 0;
    uint32_t type = 0; // 1 point, 2 line string, 3 polygon
    std::map<std::string, std::string> attributes; // every value as text (numbers printed with %g / %lld)
    std::vector<Ring> parts; // MoveTo starts a part: line strings, or polygon rings (exterior positive area)
};
struct Layer
{
    std::string name;
    double extent = 4096;
    std::vector<Feature> features;
};
// The named layers of one decoded (not gzip'd) tile; every layer when `wanted` is empty.
std::vector<Layer> Decode(const std::vector<uint8_t>& mvt, const std::vector<std::string>& wanted = {});

// Shoelace sum of a ring in tile units (positive: exterior ring, as MVT 2.1 winds them with y down).
double SignedArea(const Ring& ring);

// Tile (x, y) at zoom z, point (px, py) in [0, extent]: latitude, longitude in degrees.
std::pair<double, double> ToGeo(int z, uint32_t x, uint32_t y, double extent, double px, double py);
int TileX(int z, double longitude);
int TileY(int z, double latitude);
} // namespace Poseidon::EarthMvt
