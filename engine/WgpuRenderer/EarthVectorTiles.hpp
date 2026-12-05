// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Whole World roads, waterways, lakes, forests and land use from OpenFreeMap's keyless vector tiles
// (OpenMapTiles schema, zoom 14, a CDN: no query server, no key). POSEIDON_EARTH_CONTENT_VECTOR=1 (or
// `content = openfreemap` in providers.cfg, which the Whole World menu turns into that switch).
//
// Each 0.02-degree feature cell (EarthBuildingStream::Cell) is written as the same Overpass-shaped JSON the
// Overpass and prepared sources give (`{"elements":[{"type":"way","tags":{...},"geometry":[...]}]}`), so
// EarthFeatureStream's road ribbons, river ribbons, lake surfaces, forests and the planner's road map read it
// unchanged. Features are clipped to the cell (and to their own tile, without the tile's buffer), so cells and
// tiles never share a piece and nothing is drawn twice.
//
// The layer and attribute mapping follows FableFlight's (sources.rs, MIT, (c) 2026 Rolandjg); no code is
// copied from it. Credit while on: "(c) OpenStreetMap contributors, OpenMapTiles, OpenFreeMap" (ODbL).
// Tiles are cached for ever under <cache>/vector/14/<x>_<y>.pbf; OpenFreeMap is donation-run, so at most four
// transfers at once, three tries, and a cell that failed is not asked for again for a minute (EarthContentSource).
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace Poseidon
{
class EarthVectorTiles
{
  public:
    static constexpr int Zoom = 14;
    static constexpr const char* Attribution = "(c) OpenStreetMap contributors, OpenMapTiles, OpenFreeMap";
    static bool Enabled(); // POSEIDON_EARTH_CONTENT_VECTOR=1
    struct Tile
    {
        uint32_t x = 0, y = 0;
        std::vector<uint8_t> mvt; // decoded (not gzip'd) MVT bytes
    };
    struct Counts
    {
        size_t roads = 0, waterways = 0, water = 0, forests = 0, landcover = 0, landuse = 0, dropped = 0;
    };
    // The zoom-14 tiles covering feature cell (lat, lon), each 0.02 degrees.
    static std::vector<std::pair<uint32_t, uint32_t>> TilesFor(int lat, int lon);
    // The feature cell's JSON from the tiles that cover it (pure; the unit tests call it on a fixture tile).
    static std::string CellJson(const std::vector<Tile>& tiles, int lat, int lon, Counts* counts = nullptr);
    // The cell's JSON, its tiles from disk or from the network (loopbackTest: plain http to 127.0.0.1 allowed,
    // POSEIDON_EARTH_VECTOR_URL as the {z}/{x}/{y} template). False on a network failure; `downloaded` when any
    // tile came over the network.
    static bool Fetch(const std::filesystem::path& cache, int lat, int lon, const std::function<bool()>& cancelled,
                      std::string& json, bool* downloaded, bool loopbackTest = false);
};
} // namespace Poseidon
