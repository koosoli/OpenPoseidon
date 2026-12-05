#include "WgpuRenderer/EarthContentSource.hpp"
#include <cassert>
#include <cstdlib>
#include <chrono>
#include <fstream>
#include <iostream>
using Source = Poseidon::EarthContentSource;
int main(int argc, char** argv)
{
    assert(argc == 3);
    const std::string base = argv[1];
    const std::filesystem::path cache = argv[2];
    const auto url = base + "/{kind}/{lat}_{lon}.json";
    assert(!Source(url).Enabled()); // Production never enables plain HTTP.
    assert(!Source("https://user:password@example.test/{kind}/{lat}/{lon}").Enabled());
    assert(!Source("file:///tmp/{kind}/{lat}/{lon}", true).Enabled());
    assert(!Source("https://example.test/{kind}/missing-coordinates").Enabled());
    assert(Source("https://example.test/{kind}/{lat}/{lon}").Enabled());
    assert(Source::ValidCell("{\"elements\":[]}", "features"));
    assert(!Source::ValidCell("{\"elements\":[]} trailing", "features"));
    assert(!Source::ValidCell("{\"elements\":[],\"remark\":\"truncated\"}", "features"));
    assert(!Source::ValidCell("[]", "features"));
    assert(!Source::ValidCell(std::string(Source::MaxBytes + 1, ' '), "features"));
    assert(!Source::ValidCell("{\"elements\":[]}", "../escape"));
    // overpass-main: the query, the tiles of a cell, the cut of a tile into a cell.
    {
        const auto query = Source::MainRoadsQuery(548, 338); // Berlin: zoom-10 tile 548/338
        assert(query.find("[out:json][timeout:120];way[\"highway\"~\"^(motorway|trunk|primary|secondary|tertiary|") == 0);
        assert(query.find("motorway_link|trunk_link|primary_link|secondary_link|tertiary_link)$\"]") != std::string::npos);
        assert(query.find("out geom qt;") != std::string::npos);
        assert(query.find("building") == std::string::npos && query.find("residential") == std::string::npos);
        // the box is south,west,north,east: west 548 / 1024 * 360 - 180 = 12.65625
        assert(query.find(",12.656250,") != std::string::npos);
        // 52.0..52.02 N: 12.8..12.82 E is inside tile 548; 12.98..13.0 too; 13.0..13.02 straddles 13.0078 (548 | 549)
        const auto inside = Source::MainRoadsTiles(2600, 640);
        assert(inside.size() == 1 && inside[0] == std::make_pair(548, 338));
        const auto edge = Source::MainRoadsTiles(2600, 649);
        assert(edge.size() == 1 && edge[0] == std::make_pair(548, 338));
        const auto straddle = Source::MainRoadsTiles(2600, 650);
        assert(straddle.size() == 2 && straddle[0] == std::make_pair(548, 338) && straddle[1] == std::make_pair(549, 338));
        // a tile with two ways (one crossing the cell with no node inside it, one far away) and a duplicate
        const std::string tile =
            "{\"elements\":[{\"type\":\"way\",\"id\":7,\"tags\":{\"highway\":\"primary\"},\"geometry\":"
            "[{\"lat\":51.9,\"lon\":13.01},{\"lat\":52.1,\"lon\":13.01}]},"
            "{\"type\":\"way\",\"id\":8,\"tags\":{\"highway\":\"trunk\"},\"geometry\":"
            "[{\"lat\":52.5,\"lon\":13.5},{\"lat\":52.6,\"lon\":13.5}]}]}";
        const auto cut = Source::SliceTiles({tile, tile}, 2600, 650);
        assert(Source::ValidCell(cut, "features"));
        assert(cut.find("\"id\":7") != std::string::npos && cut.find("\"id\":8") == std::string::npos);
        assert(cut.find("\"id\":7") == cut.rfind("\"id\":7")); // the second copy of the tile adds nothing
        assert(Source::SliceTiles({tile}, 2700, 650) == "{\"elements\":[]}");
    }
    {
#ifdef _WIN32
        _putenv_s("POSEIDON_EARTH_CONTENT_OVERPASS_MAIN", "https://overpass-api.de/api/interpreter");
#else
        setenv("POSEIDON_EARTH_CONTENT_OVERPASS_MAIN", "https://overpass-api.de/api/interpreter", 1);
#endif
        Source roads({}, false, 0);
        assert(roads.Enabled() && roads.MainRoads() && !roads.Overpass());
        const auto empty = std::filesystem::temp_directory_path() / "op-main-roads-nobuildings";
        assert(!roads.EnsureNeighborhood(empty, "buildings", 0, 0, {})); // no buildings from Overpass in this mode
        assert(!std::filesystem::exists(empty));
#ifdef _WIN32
        _putenv_s("POSEIDON_EARTH_CONTENT_OVERPASS_MAIN", "");
#else
        unsetenv("POSEIDON_EARTH_CONTENT_OVERPASS_MAIN");
#endif
        assert(!Source({}, false, 0).MainRoads());
    }
    Source source(url, true);
    assert(source.Enabled());
    assert(!source.Ensure(cache, "features", 0, 0, [] { return true; }));
    bool downloaded = false;
    assert(source.Ensure(cache, "features", 0, 0, {}, &downloaded) && downloaded);
    const auto file = Source::StreamPath(cache, "features", 0, 0);
    assert(std::filesystem::exists(file));
    assert(source.Ensure(cache, "features", 0, 0, {}, &downloaded) && !downloaded); // No repeat request.
    {
        std::ofstream out(file);
        out << "corrupt";
    }
    assert(source.Ensure(cache, "features", 0, 0, {}, &downloaded) && downloaded); // Repair generated cache.
    for (int lon : {1, 2, 3, 5})
    {
        assert(!source.Ensure(cache, "features", 0, lon));
        assert(!source.Ensure(cache, "features", 0, lon)); // One-minute failure cooldown.
        assert(!std::filesystem::exists(Source::StreamPath(cache, "features", 0, lon)));
    }
    const auto begin = std::chrono::steady_clock::now();
    assert(!source.Ensure(cache, "features", 0, 4,
                          [&] { return std::chrono::steady_clock::now() - begin > std::chrono::milliseconds(150); }));
    assert(std::chrono::steady_clock::now() - begin < std::chrono::seconds(2));
    // Prepared files take priority and never enter streaming eviction.
    std::filesystem::create_directories(cache / "features");
    {
        std::ofstream out(cache / "features/0_7.json");
        out << "{\"elements\":[]}";
    }
    assert(source.Ensure(cache, "features", 0, 7));
    const auto dir = file.parent_path();
    for (int i = 100; i < 229; ++i)
    {
        std::ofstream out(dir / ("0_" + std::to_string(i) + ".json"));
        out << "{\"elements\":[]}";
    }
    {
        std::ofstream out(dir / "interrupted.json.partial");
        out << "unfinished";
    }
    assert(source.Ensure(cache, "features", 0, 6));
    size_t count = 0;
    for (const auto& entry : std::filesystem::directory_iterator(dir))
    {
        assert(entry.path().extension() != ".partial");
        if (entry.path().extension() == ".json")
            ++count;
    }
    assert(count <= 128 && std::filesystem::exists(cache / "features/0_7.json"));
    // Disk errors must also back off: this path deliberately cannot be a directory.
    const auto blocked = cache / "blocked";
    {
        std::ofstream out(blocked);
        out << "file";
    }
    assert(!source.Ensure(blocked, "buildings", 0, 8));
    assert(!source.Ensure(blocked, "buildings", 0, 8));
    std::cout << "Earth content limits, repair, cancellation, eviction and cooldown PASS\n";
}
