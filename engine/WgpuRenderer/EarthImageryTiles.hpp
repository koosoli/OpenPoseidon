// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <Poseidon/World/Terrain/EarthProviders.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <mutex>
#include <set>
#include <thread>
#include <tuple>
#include <vector>

namespace Poseidon
{
// The two cancellation signals a tile fetch has to tell apart.
//
// Passing "the camera moved" as a hard stop is the defect fixed on 2026-10-31. EarthTileCache bumps its view
// version when the camera moves more than 5% of its height -- at low altitude every ~1 m -- and that signal
// reached curl's progress callback, so every transfer under way was aborted: its bytes discarded, no .part file
// written, nothing cached. The same tile was then downloaded from scratch on the next plan, where it could be
// aborted again, and in a vehicle (a version bump every ~50 ms against ~75 ms a tile) it could never finish.
// Commit 792096661 had already drawn the same conclusion for the window-atlas path a week earlier: "a patch
// under way now finishes unless the ORIGIN changes (an epoch, not the generation)".
struct FetchSignals
{
    std::function<bool()> stop;      // hard: shutting down; abort a transfer under way
    std::function<bool()> supersede; // soft: this plan is stale; begin no more tiles, let the begun ones finish

    // Only a hard stop may kill a transfer that is already running.
    bool AbortTransfer() const { return stop && stop(); }
    // A superseded plan stops new tiles instead.
    bool StartMore() const { return !AbortTransfer() && !(supersede && supersede()); }
    // What a superseded plan may do to a transfer that is ALREADY RUNNING, given how much of it has
    // arrived. Nothing yet -- a connect or TLS handshake still in progress -- is cheap to abandon, and
    // abandoning it stops one stuck connection from holding the next view up for curl's whole 15 s
    // timeout. Bytes already on the wire are bytes already spent, and a tile is keyed by z/x/y, so it
    // is just as valid for the view that superseded it: let that one finish and reach the disk cache.
    bool AbortInFlight(long long bytesReceived) const
    {
        if (AbortTransfer())
            return true;
        return bytesReceived == 0 && supersede && supersede();
    }
    // Of `total` tiles, how many were never begun once `dispensed` jobs had been handed out. The index
    // dispenser overshoots by up to one job per worker, so it is clamped.
    static std::size_t Unstarted(std::size_t dispensed, std::size_t total)
    {
        return total - std::min(dispensed, total);
    }
};

// One libcurl share (connection cache, TLS sessions, DNS) for every Earth download: imagery and
// elevation reuse warm connections instead of a TCP connect + TLS handshake per tile. A CURLSH*.
void* EarthDownloadShare();
// Streams web-mercator imagery tiles from a configured provider (EarthProviders) into a bounded disk
// cache and reprojects them to latitude/longitude images the Earth surface atlas blends like any
// prepared regional source. Worker-thread only; never called from the render thread.
class EarthImageryTiles
{
  public:
    struct Mosaic
    {
        std::vector<uint8_t> pixels; // RGBA, row 0 = north; alpha 0 where a tile is missing
        int width = 0, height = 0;
        double south = 0, west = 0, north = 0, east = 0;
        int zoom = 0;
        unsigned tiles = 0, downloads = 0, failures = 0;
    };

    // `label` names this instance in the counter log -- several exist at once (the tile pyramid, the
    // window atlas, night lights, elevation) and they all stream the same provider, so without it the
    // log cannot be attributed. Defaults to the provider's cache name.
    EarthImageryTiles(std::filesystem::path cache, EarthProviders::Source source, std::string label = {});
    bool Enabled() const { return _source.Enabled(); }
    const EarthProviders::Source& Source() const { return _source; }

    // Bounds in degrees; `metresPerPixel` is the wanted ground resolution. The zoom is the finest that
    // keeps the tile count within `maxTiles` and the provider's max zoom; output is at most maxSize².
    bool Build(double south, double west, double north, double east, double metresPerPixel, int maxSize,
               unsigned maxTiles, Mosaic& out, const FetchSignals& signals = {}, bool network = true);
    // The tiles Build would use for these bounds, fetched (disk, then network) into memory and the disk
    // cache without composing anything: getting ground ready before it is asked for. Returns how many
    // were downloaded.
    unsigned Prefetch(double south, double west, double north, double east, double metresPerPixel, unsigned maxTiles,
                      const FetchSignals& signals = {});

    // A 4096x2048 equirectangular world image from zoom-3 tiles, written once as JPEG -- only when every
    // tile arrived (a partial one would bake black holes into the globe for good). Returns the path, or
    // empty when the provider could not supply all of it this time.
    std::filesystem::path Overview();

    // Single tiles, for the tile pyramid (EarthTileCache): fetch several (disk, then the network when asked) into
    // memory, then take one out -- its decoded RGBA, which leaves this cache's memory with it.
    // `drain` is called on the CALLING thread between that thread's own jobs, so the caller can publish each tile
    // as it lands instead of waiting for the slowest tile of the batch. It must not re-enter this object's Fetch.
    void FetchTiles(const std::vector<std::tuple<int, int, int>>& keys, const FetchSignals& signals, bool network,
                    const std::function<void()>& drain = {});
    bool TakeTile(int z, int x, int y, std::vector<uint8_t>& rgba, int& size);
    // The same, with the hash (EarthBc::Hash) and length of the exact file bytes it was decoded from.
    bool TakeTile(int z, int x, int y, std::vector<uint8_t>& rgba, int& size, uint64_t& sourceHash, uint64_t& sourceLength);
    // The bytes a fetch of (z, x, y) would decode from disk right now -- the provider's file, else the fallback's,
    // exactly the choice Fetch makes -- hashed. False when neither is on disk. EarthTileCache's BC cache checks an
    // entry against it, so a cached slot is only ever used for the very bytes it was encoded from.
    bool DiskSource(int z, int x, int y, uint64_t& hash, uint64_t& length) const;
    // The provider has no imagery there (an ocean placeholder, an error page): not asked again.
    bool Failed(int z, int x, int y);

    // A download queue that outlives plans (the tile pyramid's, EarthTileCache; POSEIDON_EARTH_FETCH_QUEUE=0 for the
    // per-plan FetchTiles instead). FetchTiles starts a pool per plan and joins it, so a plan superseded every few
    // metres of flight began about one tile before its pool was torn down and every worker waited on the slowest
    // transfer: in fast flight (2026-11-20, 300 m/s over Lisbon) 12,736 planned tiles never began. Here
    // ParallelDownloads() threads take the wanted tiles in order for as long as the queue lives. Want replaces the
    // list (priority order, best first): a transfer under way keeps running while its tile is still wanted, and when
    // it is no longer wanted it is dropped only if no byte has arrived yet (FetchSignals::AbortInFlight), so nothing
    // already on the wire is thrown away. `arrived` is called from a pool thread after each tile lands (or fails for
    // good), never with this object's lock held; it must be cheap and must not call back into Want.
    void Want(std::vector<std::tuple<int, int, int>> keys, std::function<void()> arrived);
    // Stops the queue's threads (a transfer under way is aborted). Idempotent; the destructor calls it too.
    void StopQueue();
    struct QueueState
    {
        size_t wanted = 0, inFlight = 0, started = 0, abandoned = 0;
    };
    QueueState Queue();
    ~EarthImageryTiles();
    EarthImageryTiles(const EarthImageryTiles&) = delete;
    EarthImageryTiles& operator=(const EarthImageryTiles&) = delete;

    static int ChooseZoom(double latitude, double metresPerPixel, int maxZoom);
    // Tiles downloaded so far (all time): a cheap "has anything new arrived" for progressive publishing.
    uint64_t Arrivals() const { return _arrivals.load(); }
    // How the download pool is spending itself. `aborted` should stay near zero in motion: it counts transfers
    // killed mid-flight, which is wasted bandwidth AND a tile that never reached the disk cache.
    struct Counters
    {
        uint64_t arrivals = 0;  // tiles downloaded
        uint64_t aborted = 0;   // killed AFTER bytes arrived: bandwidth spent and thrown away
        uint64_t dropped = 0;   // abandoned before any byte: nothing wasted
        uint64_t unstarted = 0; // tiles never begun because the plan was superseded
    };
    Counters Snapshot() const { return {_arrivals.load(), _aborted.load(), _dropped.load(), _unstarted.load()}; }
    // No second source (elevation tiles: EarthHeightCache uses this class for Terrarium, which has none).
    void NoFallback() { _fallbackDir.clear(); }

  private:
    struct Tile
    {
        std::vector<uint8_t> rgba;
        int size = 0;
        uint64_t use = 0;
        uint64_t sourceHash = 0, sourceLength = 0; // of the file bytes it was decoded from
    };
    const Tile* Find(int z, int x, int y);
    // The file a fetch reads (z, x, y) from: the provider's when it is on disk, else the fallback's. `length` 0: none.
    std::filesystem::path DiskPath(int z, int x, int y, uintmax_t& length) const;
    // The zoom and tile range Build covers these bounds with, and its keys, nearest the centre first (the
    // download pool takes them in that order, so the ground under the camera arrives first).
    bool Cover(double& south, double west, double& north, double east, double metresPerPixel, unsigned maxTiles,
               int& zoom, int& x0, int& x1, int& y0, int& y1, std::vector<std::tuple<int, int, int>>& keys) const;
    void Fetch(const std::vector<std::tuple<int, int, int>>& keys, unsigned& downloads, const FetchSignals& signals,
               bool network, const std::function<void()>& drain = {});
    // One tile: disk, then (network) the provider, then the fallback. Shared by Fetch and the queue.
    struct Job
    {
        bool ok = false, permanent = false;
        Tile tile;
        bool placeholder = false; // the provider has no imagery here: not a failure of the network
    };
    Job FetchOne(const std::tuple<int, int, int>& key, const FetchSignals& signals, bool network);
    // A finished job into the memory cache (or the failed set). Takes _mutex. Returns true when it was a success.
    bool Record(const std::tuple<int, int, int>& key, Job& job, bool network, std::atomic<unsigned>& failedInRow,
                unsigned& downloads);
    void TrimResident(); // _mutex held
    void QueueWorker();
    bool NextQueued(std::tuple<int, int, int>& key); // _mutex held
    // Both signals reach curl's progress callback, which applies FetchSignals::AbortInFlight: a hard stop
    // kills the transfer outright, a superseded plan only drops one that has not received anything yet.
    bool Download(const std::string& url, std::vector<uint8_t>& bytes, const FetchSignals& signals, bool& permanent);
    int Perform(const std::string& url, std::vector<uint8_t>& bytes, const FetchSignals& signals, long& status);
    std::filesystem::path TilePath(int z, int x, int y) const;
    // The disk cache kept under its budget (POSEIDON_EARTH_IMAGERY_CACHE_MB, default 2048): the tiles least
    // recently used go first (a tile read from disk is touched).
    void TrimDisk();

    std::filesystem::path _dir;
    EarthProviders::Source _source;
    // A second keyless source for a tile the provider would not give (EOX Sentinel-2 cloudless 2016, CC-BY 4.0,
    // to zoom 15): 2026-10-24 Esri reset every connection from this machine, and no new ground came at all.
    // POSEIDON_EARTH_IMAGERY_FALLBACK=0 turns it off. Its tiles are cached under their own directory.
    EarthProviders::Source _fallback;
    std::filesystem::path _fallbackDir;
    std::atomic<uint64_t> _fallbackTiles{0};
    // The provider's failures in a row; past 6 it is skipped for a minute (its retries cost each tile seconds).
    std::atomic<int> _primaryFailures{0};
    std::atomic<int64_t> _primarySkipUntil{0}; // steady_clock ticks
    std::mutex _mutex;
    std::map<std::tuple<int, int, int>, Tile> _tiles;
    std::set<std::tuple<int, int, int>> _failed;
    uint64_t _use = 0;
    std::atomic<uint64_t> _arrivals{0};
    std::string _label;                  // which instance this is, for the counter log
    std::atomic<uint64_t> _aborted{0};   // transfers killed after bytes arrived
    std::atomic<uint64_t> _dropped{0};   // transfers abandoned before any byte arrived
    std::atomic<uint64_t> _unstarted{0}; // tiles never begun because the plan was superseded
    std::atomic<uint64_t> _trimmedAt{0}; // _arrivals at the last TrimDisk
    std::atomic<uint64_t> _loggedAt{0};  // _arrivals at the last counter log

    // the queue (Want); guarded by _mutex
    std::vector<std::thread> _queueThreads;
    std::condition_variable _queueWake;
    std::atomic<bool> _queueStop{false};
    std::vector<std::tuple<int, int, int>> _want;
    std::set<std::tuple<int, int, int>> _wantSet, _inFlight;
    std::map<std::tuple<int, int, int>, std::chrono::steady_clock::time_point> _retryAt; // transient failures
    std::chrono::steady_clock::time_point _queuePausedUntil{};
    std::function<void()> _arrived;
    std::atomic<unsigned> _queueFailedInRow{0};
    size_t _queueStarted = 0, _queueAbandoned = 0;
};
} // namespace Poseidon
