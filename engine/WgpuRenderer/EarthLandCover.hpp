// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Whole world land cover: ESA WorldCover 2021 (10 m, CC-BY 4.0, (c) ESA WorldCover project / Contains modified
// Copernicus Sentinel data (2021) processed by ESA WorldCover consortium), read straight from the cloud-optimised
// GeoTIFFs ESA publishes on AWS (s3://esa-worldcover, 3 x 3 degree files, one per land cell; open sea has none).
// Only the 1024 x 1024 blocks a query touches are fetched, with HTTP range requests, and kept on disk under
// <cache>/landcover -- a 3-degree file is ~20 MB, a block ~100-500 KB. What the class is for: forest from the
// map rather than from the imagery's colour (EarthCanopyTrees), and land from water at sea level, where the
// elevation cannot tell them apart (EarthTerrainStream::WithSeaDepth).
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <tuple>
#include <vector>

namespace Poseidon
{
class EarthLandCover
{
  public:
    // WorldCover's classes
    enum Class : uint8_t
    {
        Unknown = 0,
        Trees = 10,
        Shrubland = 20,
        Grassland = 30,
        Cropland = 40,
        BuiltUp = 50,
        Bare = 60,
        Snow = 70,
        Water = 80,
        Wetland = 90,
        Mangroves = 95,
        Moss = 100,
    };
    // The process-wide instance over POSEIDON_EARTH_CACHE, or null (no cache, or POSEIDON_EARTH_LANDCOVER=0).
    static EarthLandCover* Get();

    explicit EarthLandCover(std::filesystem::path cache);
    ~EarthLandCover();
    EarthLandCover(const EarthLandCover&) = delete;
    EarthLandCover& operator=(const EarthLandCover&) = delete;
    // The class at a place; Unknown when the data could not be had (network), Water over open sea. May wait for the
    // network (never while holding the lock Peek takes).
    Class At(double latitude, double longitude, const std::function<bool()>& cancelled = {});
    // The same from what is on disk, never waiting: Unknown when it is not there yet, and then fetched in the
    // background for the next time (the terrain stream: its patches must not wait on a slow network).
    Class Peek(double latitude, double longitude);
    // Peek for many places under one lock (a grid for a main-thread pass): out[i] for points[i] (latitude, longitude).
    void PeekMany(const std::vector<std::pair<double, double>>& points, std::vector<Class>& out);
    // EARTH-COVER (the elevation pyramid's cover tiles, EarthHeightCache): the classes on a grid, out[j * lons.size() + i]
    // at (lats[j], lons[i]), read from overview `level` of the cloud-optimised files (0 = the 10 m map, each level
    // halves it, 6 = ~600 m; clamped to the file's coarsest), from disk only. False when a block is not on disk yet:
    // it is fetched in the background and its samples are Unknown. Places outside WorldCover's span are Unknown and do
    // not count as missing.
    bool PeekGrid(const std::vector<double>& lats, const std::vector<double>& lons, int level, std::vector<Class>& out);

  private:
    // one image of the file: the full map (0) or one of its overviews (1.., each half the last)
    struct Level
    {
        int width = 0, height = 0, tileW = 0, tileH = 0, across = 0;
        double step = 0; // degrees a pixel
        std::vector<uint64_t> offsets, sizes;
    };
    struct File
    {
        bool present = false; // the header is cached
        bool none = false;    // there is no file for this cell: no land in it
        double west = 0, north = 0; // degrees: the top-left corner
        std::vector<Level> levels;
    };
    using Block = std::vector<uint8_t>;
    File& Open(int lat0, int lon0);
    bool Load(File& file, int lat0, int lon0, int level, int tile);
    Class Cached(int lat0, int lon0, double latitude, double longitude, bool& missing, int level = 0);
    bool Prefetch(int lat0, int lon0, double latitude, double longitude, const std::function<bool()>& cancelled, int level = 0);
    void Queue(double latitude, double longitude, int level); // under _mutex: a background fetch
    bool Fetch(const std::string& url, uint64_t first, uint64_t last, std::vector<uint8_t>& bytes, long& status,
               const std::function<bool()>& cancelled);
    void Run();

    std::filesystem::path _dir;
    std::mutex _mutex;
    std::map<std::pair<int, int>, File> _files;
    std::map<std::tuple<int, int, int>, std::pair<Block, uint64_t>> _blocks;        // (lat0, lon0, level << 24 | tile) -> pixels, last use
    std::map<std::pair<int, int>, std::chrono::steady_clock::time_point> _retryAt; // a cell whose fetch failed
    std::map<std::tuple<int, int, int>, std::tuple<double, double, int>> _wanted;  // Peek's misses, for the worker
    uint64_t _use = 0;
    std::condition_variable _wake;
    std::atomic<bool> _stop{false};
    std::thread _worker;
};
} // namespace Poseidon
