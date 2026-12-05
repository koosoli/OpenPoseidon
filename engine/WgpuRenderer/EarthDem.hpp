// SPDX-License-Identifier: GPL-3.0-or-later
// Portions ported from SmartImposter (c) 2026 SamG-Coder, MIT (src/globe/dem.rs, etopo.rs); see THIRD_PARTY_NOTICES.md
#pragma once
// EARTH-DEM: whole world elevation from Copernicus DEM GLO-30 (1 arc-second, ~30 m, global, (c) DLR e.V. 2010-2014
// and (c) Airbus Defence and Space GmbH 2014-2018 provided under COPERNICUS by the European Union and ESA; all rights
// reserved -- free licence, attribution required) with NOAA ETOPO 2022 15" (~460 m, public domain) under the sea,
// after SmartImposter's src/globe/dem.rs and etopo.rs (github.com/SamG-Coder/SmartImposter, MIT). The switch is
// default ON since 2026-11-21; POSEIDON_EARTH_DEM=terrarium keeps everything on the Terrarium tiles.
//
// Neither source is downloaded whole. Both are cloud-optimised GeoTIFFs (GLO-30 on AWS Open Data,
// s3://copernicus-dem-30m, one 1 x 1 degree file per land cell, ~35 MB; ETOPO 2022 at NOAA NCEI, 15 x 15 degree
// files): the header of a file (its 64 KB prefix: every image's block index) and then only the blocks a query
// touches are fetched with HTTP range requests, as EarthLandCover does for WorldCover. GLO-30 blocks are 1024 x 1024
// pixels (0.28 degrees, ~2.4 MB float32 at full resolution); the file's three overviews (2, 4 and 8 arc-seconds)
// serve coarser ground with far fewer bytes. Every block is converted once into SmartImposter's compact format
// (EarthDemFormat: half metres, gradient predictor, deflate) under <dir>/glo30 and <dir>/etopo15, where <dir> is
// POSEIDON_EARTH_DEM_DIR or <POSEIDON_EARTH_CACHE>/dem.
//
// Heights are Catmull-Rom over the source grid (as SmartImposter: no creases where 30 m posts are drawn at 3-6 m)
// at the level matching the caller's sample spacing (LevelFor). Both consumers -- the elevation pyramid
// (EarthHeightCache) and the gameplay patch (EarthTerrainStream) -- read the same function, so where both draw the
// same place at the same level they agree to the interpolation (the 0.65 m z15-vs-z14 Terrarium mismatch came from
// two different source zooms).
//
// The sea: GLO-30 publishes the sea as exactly 0 m, and no file at all for a cell without land. Under GLO-30's 0 m
// the depth is ETOPO 2022's (`fill`, the same rule as the Terrarium path's zoom-10 depth: min(depth, -0.5 m), and the
// shore rule on top). In a cell GLO-30 has no file for, ETOPO decides: below 0 it is that sea; at or above 0 there is
// land GLO-30 does not publish, and the caller falls back to Terrarium (NoData).
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace Poseidon
{
class EarthDem
{
  public:
    // Source levels: 0..3 GLO-30 at 1", 2", 4", 8" (its overviews), 4 ETOPO 2022 15".
    static constexpr int Etopo = 4;
    // The process-wide instance (POSEIDON_EARTH_DEM=glo30 and a cache), or null.
    static EarthDem* Get();
    // The source level for samples `spacing` metres apart: the coarsest whose posts are no farther apart than the
    // samples; -1 where the caller's own coarse source serves (spacing over 800 m: zoom 7 and coarser at mid
    // latitudes -- a z6 tile is ~30 ETOPO blocks, the cold pyramid's biggest wait, for ground seen from 100+ km).
    static int LevelFor(double spacingMetres);
    // Metres between web-mercator texels (256 a tile) at `zoom` and `latitude`.
    static double ZoomSpacing(int zoom, double latitude);

    struct BlockData;  // one decoded block (half metres)
    struct SourceInfo; // one source file's header

    explicit EarthDem(std::filesystem::path dir);
    ~EarthDem();
    EarthDem(const EarthDem&) = delete;
    EarthDem& operator=(const EarthDem&) = delete;

    enum class Result
    {
        Ok,
        Missing, // a block the sample needs is not on disk yet: Prepare it (or fall back)
        NoData,  // neither source covers the place: fall back to Terrarium
    };
    // Gets onto disk (and into memory) every block the points need at `level` -- with the ETOPO blocks for those that
    // turn out to be GLO-30's 0 m sea -- several at a time. Without `network` only what is on disk is loaded. False
    // when some block could not be had (network failure, cancellation); Height then answers Missing there.
    bool Prepare(const std::vector<std::pair<double, double>>& points, int level, bool network,
                 const std::function<bool()>& cancelled = {});

    // Reads heights from blocks in memory or on disk, never the network. One per thread: it keeps the blocks it
    // last read, so a grid of samples takes the provider's lock only when it crosses into another block.
    class Sampler
    {
      public:
        explicit Sampler(EarthDem& dem) : _dem(dem) {}
        // The height (metres) at a place from `level`'s grid; `fill` when it is the depth under GLO-30's 0 m sea.
        // `needsSea` (optional): Missing because of ETOPO alone.
        Result Height(double latitude, double longitude, int level, float& height, bool& fill, bool* needsSea = nullptr);

      private:
        Result GloNode(int tileLatitude, int tileLongitude, int level, int row, int column, int16_t& value, bool& noTile);
        Result EtopoNode(int row, int column, int16_t& value);
        Result Glo(double latitude, double longitude, int level, float& height, bool& fill, bool* needsSea);
        Result Etopo15(double latitude, double longitude, float& height);
        const BlockData* Block(uint64_t key, Result& result);
        const SourceInfo* Source(bool etopo, int a, int b);

        EarthDem& _dem;
        struct CachedBlock
        {
            uint64_t key = ~uint64_t(0);
            std::shared_ptr<const BlockData> block;
        };
        CachedBlock _blocks[8];
        int _nextBlock = 0;
        struct CachedSource
        {
            int64_t key = INT64_MIN;
            std::shared_ptr<const SourceInfo> source;
        };
        CachedSource _sources[8];
        int _nextSource = 0;
    };

    // Totals since start (cold-fetch measurements): requests, bytes, seconds spent waiting on them, blocks converted.
    struct Stats
    {
        uint64_t requests = 0, bytes = 0, blocks = 0, diskLoads = 0;
        double seconds = 0;
    };
    Stats Totals() const;
    const std::filesystem::path& Directory() const { return _dir; }

  private:
    friend class Sampler;
    struct Job
    {
        uint64_t key;
        std::string url;
        uint64_t offset, size;
        std::filesystem::path file;
        int tileW, tileH, predictor;
        int latitude, longitude; // the compact header's
    };
    std::shared_ptr<const SourceInfo> SourceFor(bool etopo, int a, int b, bool load);
    bool EnsureSource(bool etopo, int a, int b, bool network, const std::function<bool()>& cancelled);
    std::shared_ptr<const BlockData> BlockFor(uint64_t key);
    void Insert(uint64_t key, std::shared_ptr<const BlockData> block);
    bool Run(std::vector<Job>& jobs, const std::function<bool()>& cancelled);
    bool Fetch(const std::string& url, uint64_t first, uint64_t last, std::vector<uint8_t>& bytes, long& status,
               const std::function<bool()>& cancelled);
    std::filesystem::path BlockFile(uint64_t key) const;
    // the blocks the points' 4 x 4 neighbourhoods touch at `level` (ETOPO: level Etopo), from the sources' headers
    void Collect(const std::vector<std::pair<double, double>>& points, int level, std::set<uint64_t>& keys,
                 std::set<std::pair<int, int>>& sources, bool headersKnown);

    std::filesystem::path _dir;
    mutable std::mutex _mutex;
    std::condition_variable _done;
    std::map<int64_t, std::shared_ptr<const SourceInfo>> _sources; // guarded
    std::map<int64_t, double> _sourceRetry;                         // guarded: steady seconds before which not to retry
    std::unordered_map<uint64_t, std::pair<std::shared_ptr<const BlockData>, uint64_t>> _blocks; // guarded: block, use
    size_t _resident = 0;                                            // guarded: bytes in _blocks
    uint64_t _use = 0;
    std::set<uint64_t> _inFlight;                                    // guarded
    std::set<uint64_t> _loading;                                     // guarded: blocks being read from disk
    std::atomic<uint64_t> _requests{0}, _bytes{0}, _converted{0}, _diskLoads{0}, _micros{0};
};
} // namespace Poseidon
