// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Whole world elevation as a tile pyramid on the GPU (docs/earth-elevation-pyramid.md): the Terrarium tiles the drawn
// ground needs, with the patch builder's rules baked in -- the sea's depth from zoom 10 under the open sea's 0 m fill
// (EarthTerrainStream::WithSeaDepth), the WorldCover shore near sea level, the OFP islands -- in an RGBA8 atlas of
// 256 x 256 slots, Terrarium-encoded (exact; read with textureLoad in the vertex stage), and a lookup texture like
// the imagery's (EarthTileCache): per zoom a 16 x 16 window round the camera, slot or empty. Which tiles are wanted
// comes from the node selection (Want); a node falls back to the nearest resident ancestor.
#include "EarthImageryTiles.hpp"
#include "include/wgpu_renderer.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <thread>
#include <tuple>
#include <vector>

namespace Poseidon
{
class EarthHeightCache
{
  public:
    // Atlas and lookup layout, shared with shader3d.wgsl (EH_* constants).
    static constexpr int AtlasSize = 4096, Tile = 256, SlotsPerRow = AtlasSize / Tile, Slots = SlotsPerRow * SlotsPerRow;
    static constexpr int Levels = 16, MaxZoom = 15, Window = 16, LookupWidth = Window, LookupRowsPerLevel = Window + 1;
    // EARTH-COVER (WorldCover in every tile, after SmartImposter's per-tile cover fractions): a second atlas with the
    // same slots, CoverTile x CoverTile texels a slot in two halves side by side -- left (trees, grass/shrub/moss,
    // cropland, built-up), right (bare, snow and ice, water, wetland) -- each byte the class's share of the texel
    // (0..255), all zero where unknown. Read by shader3d earth_cover through the same lookup. Zoom MinCoverZoom on;
    // coarser tiles carry none.
    static constexpr int CoverTile = 64, CoverWidth = SlotsPerRow * CoverTile * 2, CoverHeight = SlotsPerRow * CoverTile;
    static constexpr int MinCoverZoom = 6;
    using Key = std::tuple<int, int, int>; // z, x, y

    explicit EarthHeightCache(WgrRenderer* renderer, const std::filesystem::path& cache);
    ~EarthHeightCache();
    EarthHeightCache(const EarthHeightCache&) = delete;
    EarthHeightCache& operator=(const EarthHeightCache&) = delete;

    bool Ready() const { return _atlas != 0 && _lookup != 0; }
    WgrTexture Atlas() const { return _atlas; }
    WgrTexture Lookup() const { return _lookup; }
    WgrTexture Cover() const { return _cover; }

    // Main thread: the camera (degrees, for the lookup windows) and the data tiles the drawn nodes want (their
    // ancestors are added). The worker fetches what is missing, coarse first, and within a zoom nearest the lead
    // point (where the camera will be shortly, EarthMotionLead; the camera itself when still) first.
    void Want(double latitude, double longitude, const std::vector<Key>& tiles, double leadLatitude, double leadLongitude);
    // Main thread, every frame: finished tiles into the atlas (a budget per frame) and the lookup table.
    void Install();
    // Is this tile in the atlas (installed)? Main thread.
    bool Resident(const Key& key) const { return _installed.count(key) != 0; }
    // The heights under tile (z, x, y) from it or its nearest installed ancestor: false when none is. Main thread.
    bool HeightRange(int z, int x, int y, float& lo, float& hi) const;

    static void WindowOrigin(int level, double latitude, double longitude, int& ox, int& oy);

  private:
    struct Op
    {
        int slot = -1;
        Key key{};
        std::vector<uint8_t> rgba; // Tile x Tile Terrarium-encoded
        float lo = 0, hi = 0;      // its lowest and highest height
        std::vector<uint8_t> cover; // EARTH-COVER: the slot's cover tile (2 CoverTile x CoverTile RGBA8); with an empty
                                    // rgba a cover-only update of an installed tile
    };
    // EARTH-COVER: the tile's cover fractions from what is on disk (missing blocks are fetched in the background):
    // false while some are missing (out is then all zero)
    bool CoverFractions(const Key& key, std::vector<uint8_t>& out);
    void LogStages(const char* what); // WP-TILE-STAGES
    void Run();
    bool Bake(const Key& key, std::vector<uint8_t>& rgba, float& lo, float& hi);
    // EARTH-COAST: the shoreline field into the alpha of a baked tile (see the .cpp).
    void CoastField(const Key& key, const std::vector<float>& h, const std::vector<uint8_t>& water, std::vector<uint8_t>& rgba);
    bool Heights(const Key& key, std::vector<float>& heights, bool network); // decoded source heights, Tile x Tile
    // EARTH-DEM: the source heights and where each texel came from (SourceKind), from EarthDem when it serves this
    // zoom (POSEIDON_EARTH_DEM=glo30), Terrarium where it does not. Heights() is this without the kinds.
    enum SourceKind : uint8_t
    {
        FromDem = 0,     // GLO-30 / ETOPO land or sea floor as published
        FromDemSea = 1,  // the depth under GLO-30's 0 m sea (the shore rule treats it as the sea's fill)
        FromTerrarium = 2,
    };
    bool Source(const Key& key, std::vector<float>& heights, std::vector<uint8_t>& kinds, bool network);
    bool Terrarium(const Key& key, std::vector<float>& heights, bool network);
    void PrefetchDem(const Key* keys, size_t count); // the blocks of many tiles, several at a time

    WgrRenderer* _renderer = nullptr;
    WgrTexture _atlas = 0, _lookup = 0, _cover = 0;
    std::unique_ptr<EarthImageryTiles> _tiles;
    bool _terrainRgb = false;

    std::thread _thread;
    std::atomic<bool> _stop{false};
    std::mutex _mutex;
    std::condition_variable _wake;
    std::set<Key> _wanted;     // guarded by _mutex
    uint64_t _wantedVersion = 0;
    double _lead[2] = {0, 0};  // guarded by _mutex: latitude, longitude the fetches are ordered by
    std::deque<Op> _ops;       // guarded by _mutex

    // worker
    std::map<Key, int> _slotOf;
    std::vector<Key> _slotKey;
    std::vector<uint64_t> _slotUse;
    uint64_t _useClock = 0;
    std::map<Key, std::vector<float>> _decoded; // small: zoom-10 tiles for the sea's depth
    std::set<Key> _failed;
    std::map<Key, std::vector<uint8_t>> _waterFlags; // WP-WATER-GATES: baked tiles' ground facts (worker only)
    std::map<Key, std::vector<uint8_t>> _seaMasks; // EARTH-COAST: baked tiles' sea, for their neighbours' aprons
    std::set<Key> _coverPending;                     // EARTH-COVER: installed tiles whose cover waits for blocks
    std::chrono::steady_clock::time_point _coverRetry{};
    std::atomic<int64_t> _coverMicros{0};            // EARTH-COVER measurements: the worker's time on cover tiles
    std::atomic<int> _coverTiles{0}, _coverWaiting{0};

    // main
    std::map<Key, int> _installed;
    std::map<Key, std::pair<float, float>> _ranges; // installed tiles' lowest and highest heights
    double _latitude = 0, _longitude = 0;
    int _origins[Levels][2] = {};
    bool _lookupDirty = true;
    // EARTH-DEM measurements: when every wanted tile was first resident (cold-fetch time to complete ground)
    std::chrono::steady_clock::time_point _born = std::chrono::steady_clock::now();
    bool _completeLogged = false;
    uint64_t _stagesLogged = 0; // tiles made when the stages were last logged
};
} // namespace Poseidon
