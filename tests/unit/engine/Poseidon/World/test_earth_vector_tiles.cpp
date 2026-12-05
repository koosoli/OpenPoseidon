// SPDX-License-Identifier: GPL-3.0-or-later
// EarthVectorTiles on a real OpenFreeMap zoom-14 tile (tests/fixtures/earth, ODbL: (c) OpenStreetMap contributors,
// OpenMapTiles, OpenFreeMap): layer mapping, clipping to cells and tiles, the cell budget, and the loopback fetch.
// Run by scripts/Test-EarthVectorTiles.ps1: test.exe <fixture.pbf> [<http base> <cache>]
#include "WgpuRenderer/EarthContentSource.hpp"
#include "WgpuRenderer/EarthMvt.hpp"
#include "WgpuRenderer/EarthVectorTiles.hpp"

#include <cjson/cJSON.h>

#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <string>

using Vector = Poseidon::EarthVectorTiles;
namespace Mvt = Poseidon::EarthMvt;

#define CHECK(x)                                                                                                       \
    do                                                                                                                 \
    {                                                                                                                  \
        if (!(x))                                                                                                      \
        {                                                                                                              \
            std::fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #x);                                         \
            std::exit(1);                                                                                              \
        }                                                                                                              \
    } while (0)

namespace
{
constexpr uint32_t TX = 8667, TY = 5389; // 52.30 N 10.45 E, German farmland (FARM-FOOT)

struct Summary
{
    std::map<std::string, size_t> tags; // "highway=track" -> count
    double roadMetres = 0;
    size_t elements = 0, holes = 0;
    bool outside = false;
};
Summary Read(const std::string& json, int lat, int lon)
{
    Summary s;
    std::unique_ptr<cJSON, decltype(&cJSON_Delete)> root(cJSON_ParseWithLength(json.data(), json.size()), cJSON_Delete);
    CHECK(root);
    const cJSON* elements = cJSON_GetObjectItemCaseSensitive(root.get(), "elements");
    CHECK(cJSON_IsArray(elements));
    const double south = lat * .02, west = lon * .02, eps = 1e-6;
    const cJSON* e = nullptr;
    cJSON_ArrayForEach(e, elements)
    {
        ++s.elements;
        const cJSON* tags = cJSON_GetObjectItemCaseSensitive(e, "tags");
        const cJSON* t = nullptr;
        bool road = false;
        cJSON_ArrayForEach(t, tags)
        {
            if (std::string(t->string) == "highway" || std::string(t->string) == "natural" ||
                std::string(t->string) == "waterway" || std::string(t->string) == "landcover" ||
                std::string(t->string) == "landuse")
                ++s.tags[std::string(t->string) + "=" + t->valuestring];
            road = road || std::string(t->string) == "highway";
        }
        if (const cJSON* holes = cJSON_GetObjectItemCaseSensitive(e, "holes"))
        {
            s.holes += size_t(cJSON_GetArraySize(holes));
            const cJSON* ring = nullptr;
            cJSON_ArrayForEach(ring, holes)
            {
                const cJSON* node = nullptr;
                cJSON_ArrayForEach(node, ring)
                {
                    const double la = cJSON_GetObjectItemCaseSensitive(node, "lat")->valuedouble,
                                 lo = cJSON_GetObjectItemCaseSensitive(node, "lon")->valuedouble;
                    if (la < south - eps || la > south + .02 + eps || lo < west - eps || lo > west + .02 + eps)
                        s.outside = true;
                }
            }
        }
        const cJSON* geometry = cJSON_GetObjectItemCaseSensitive(e, "geometry");
        double plat = NAN, plon = NAN;
        const cJSON* node = nullptr;
        cJSON_ArrayForEach(node, geometry)
        {
            const double la = cJSON_GetObjectItemCaseSensitive(node, "lat")->valuedouble,
                         lo = cJSON_GetObjectItemCaseSensitive(node, "lon")->valuedouble;
            if (la < south - eps || la > south + .02 + eps || lo < west - eps || lo > west + .02 + eps)
                s.outside = true;
            if (road && std::isfinite(plat))
                s.roadMetres += std::hypot((la - plat) * 111320.0, (lo - plon) * 111320.0 * std::cos(la * 3.14159265 / 180));
            plat = la;
            plon = lo;
        }
    }
    return s;
}

// A minimal MVT encoder for synthetic tiles: one layer, one polygon feature with the given rings.
void Varint(std::vector<uint8_t>& b, uint64_t v)
{
    while (v >= 0x80)
    {
        b.push_back(uint8_t(v | 0x80));
        v >>= 7;
    }
    b.push_back(uint8_t(v));
}
void Bytes(std::vector<uint8_t>& b, uint32_t field, const std::vector<uint8_t>& data)
{
    Varint(b, (field << 3) | 2);
    Varint(b, data.size());
    b.insert(b.end(), data.begin(), data.end());
}
uint32_t Zig(int32_t v) { return uint32_t((v << 1) ^ (v >> 31)); }
std::vector<uint8_t> PolygonTile(const char* layerName, const char* cls, const std::vector<std::vector<std::pair<int, int>>>& rings)
{
    std::vector<uint8_t> geometry, packed, feature, layer, tile, value;
    int x = 0, y = 0;
    for (const auto& ring : rings)
    {
        Varint(packed, (1 << 3) | 1); // MoveTo 1
        Varint(packed, Zig(ring[0].first - x));
        Varint(packed, Zig(ring[0].second - y));
        x = ring[0].first;
        y = ring[0].second;
        Varint(packed, (uint32_t(ring.size() - 1) << 3) | 2); // LineTo n-1
        for (size_t i = 1; i < ring.size(); ++i)
        {
            Varint(packed, Zig(ring[i].first - x));
            Varint(packed, Zig(ring[i].second - y));
            x = ring[i].first;
            y = ring[i].second;
        }
        Varint(packed, (1 << 3) | 7); // ClosePath
    }
    std::vector<uint8_t> tags;
    Varint(tags, 0);
    Varint(tags, 0);
    Bytes(feature, 2, tags);
    Varint(feature, (3 << 3) | 0);
    Varint(feature, 3); // polygon
    Bytes(feature, 4, packed);
    Bytes(layer, 1, std::vector<uint8_t>(layerName, layerName + std::strlen(layerName)));
    Bytes(layer, 2, feature);
    Bytes(layer, 3, std::vector<uint8_t>{'c', 'l', 'a', 's', 's'});
    Bytes(value, 1, std::vector<uint8_t>(cls, cls + std::strlen(cls)));
    Bytes(layer, 4, value);
    Varint(layer, (5 << 3) | 0);
    Varint(layer, 4096);
    Bytes(tile, 3, layer);
    return tile;
}
} // namespace

int main(int argc, char** argv)
{
    CHECK(argc == 2 || argc == 4);
    std::ifstream input(argv[1], std::ios::binary);
    std::vector<uint8_t> packed((std::istreambuf_iterator<char>(input)), {});
    CHECK(packed.size() > 1000);
    std::vector<uint8_t> mvt;
    CHECK(Mvt::Gunzip(packed, mvt));
    const auto layers = Mvt::Decode(mvt);
    std::map<std::string, size_t> names;
    for (const auto& l : layers)
        names[l.name] = l.features.size();
    CHECK(names.count("transportation") && names.count("landcover") && names.count("building"));
    CHECK(Mvt::Decode(mvt, {"transportation"}).size() == 1);

    // the tile in degrees, and the cells it touches
    const auto nw = Mvt::ToGeo(14, TX, TY, 1, 0, 0), se = Mvt::ToGeo(14, TX, TY, 1, 1, 1);
    CHECK(Mvt::TileX(14, (nw.second + se.second) / 2) == int(TX) && Mvt::TileY(14, (nw.first + se.first) / 2) == int(TY));
    const int lat0 = int(std::floor(se.first / .02)), lat1 = int(std::floor(nw.first / .02));
    const int lon0 = int(std::floor(nw.second / .02)), lon1 = int(std::floor(se.second / .02));
    Summary total;
    size_t cells = 0;
    for (int lat = lat0; lat <= lat1; ++lat)
        for (int lon = lon0; lon <= lon1; ++lon)
        {
            bool covered = false;
            for (auto [x, y] : Vector::TilesFor(lat, lon))
                covered = covered || (x == TX && y == TY);
            CHECK(covered);
            Vector::Counts counts;
            const auto json = Vector::CellJson({{TX, TY, mvt}}, lat, lon, &counts);
            CHECK(Poseidon::EarthContentSource::ValidCell(json, "features"));
            const auto s = Read(json, lat, lon);
            CHECK(!s.outside); // clipped to the cell
            CHECK(s.elements == counts.roads + counts.waterways + counts.water + counts.forests + counts.landcover +
                                    counts.landuse);
            for (const auto& [k, v] : s.tags)
                total.tags[k] += v;
            total.roadMetres += s.roadMetres;
            total.elements += s.elements;
            total.holes += s.holes;
            ++cells;
        }
    std::printf("fixture tile %u/%u: %zu cells, %zu elements, %zu holes, %.0f m of road\n", TX, TY, cells, total.elements, total.holes,
                total.roadMetres);
    for (const auto& [k, v] : total.tags)
        std::printf("  %s %zu\n", k.c_str(), v);
    CHECK(cells == 4);
    CHECK(total.tags["highway=track"] > 10);
    CHECK(total.tags["highway=residential"] + total.tags["highway=tertiary"] + total.tags["highway=secondary"] > 5);
    CHECK(total.tags["natural=wood"] >= 1);
    CHECK(total.tags["landcover=farmland"] >= 1);
    CHECK(total.tags["natural=water"] + total.tags["waterway=stream"] + total.tags["waterway=ditch"] +
              total.tags["waterway=drain"] + total.tags["waterway=river"] >= 1);
    // A tile about 1.5 km on a side through farmland carries tens of kilometres of tracks and roads; the
    // cells together must hold every metre of the tile's own area once (no buffer, no double pieces).
    CHECK(total.roadMetres > 20000 && total.roadMetres < 400000);
    // a wood with a clearing (MVT: exterior clockwise in tile space = positive area, then the hole): the
    // clearing travels with the wood as "holes" (EarthFeatureStream plants no tree in it)
    {
        const auto synthetic = PolygonTile("landcover", "wood", {{{500, 500}, {3500, 500}, {3500, 3500}, {500, 3500}, {500, 500}},
                                                                  {{1500, 1500}, {1500, 2500}, {2500, 2500}, {2500, 1500}, {1500, 1500}}});
        const auto centreGeo = Mvt::ToGeo(14, TX, TY, 4096, 2048, 2048);
        const int lat = int(std::floor(centreGeo.first / .02)), lon = int(std::floor(centreGeo.second / .02));
        const auto json = Vector::CellJson({{TX, TY, synthetic}}, lat, lon);
        auto s = Read(json, lat, lon);
        CHECK(s.tags["natural=wood"] >= 1 && s.holes >= 1 && !s.outside);
    }
    // a cell the tile does not cover gets nothing from it
    CHECK(Read(Vector::CellJson({{TX, TY, mvt}}, lat1 + 3, lon0), lat1 + 3, lon0).elements == 0);

    if (argc == 4)
    {
        // loopback: POSEIDON_EARTH_VECTOR_URL points at the Python server, which serves the fixture for (TX, TY),
        // 503 for the southern hemisphere (an outage) and 404 for every other tile
        const std::filesystem::path cache = argv[3];
        Poseidon::EarthContentSource source({}, true, 1);
        CHECK(source.Enabled() && source.Vector());
        const int lat = lat0, lon = lon0;
        bool downloaded = false;
        CHECK(source.Ensure(cache, "features", lat, lon, {}, &downloaded) && downloaded);
        CHECK(std::filesystem::exists(cache / "vector" / "14" / (std::to_string(TX) + "_" + std::to_string(TY) + ".pbf")));
        CHECK(std::filesystem::exists(Poseidon::EarthContentSource::StreamPath(cache, "features", lat, lon)));
        CHECK(source.Ensure(cache, "features", lat, lon, {}, &downloaded) && !downloaded);
        // the cell next door reuses the cached tile: no request for (TX, TY) again (the server counts)
        CHECK(source.Ensure(cache, "features", lat0, lon1, {}, &downloaded));
        CHECK(!source.Ensure(cache, "buildings", lat, lon)); // buildings are Overture's
        // an outage: false, and no second try within the minute
        std::string json;
        CHECK(Vector::Fetch(cache, 1, 0, {}, json, &downloaded, true) && Read(json, 1, 0).elements == 0); // 404: empty
        CHECK(!source.Ensure(cache, "features", -10, 0));
        CHECK(!source.Ensure(cache, "features", -10, 0));
        std::printf("loopback fetch PASS\n");
    }
    std::printf("Earth vector tile tests PASS\n");
    return 0;
}
