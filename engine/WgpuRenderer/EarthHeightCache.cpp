// SPDX-License-Identifier: GPL-3.0-or-later
#include "EarthHeightCache.hpp"
#include "RendererOwnerCheck.hpp" // thread-role check on direct wgr_* calls
#include "EarthCoordinates.hpp"
#include "EarthDem.hpp"
#include "EarthIslands.hpp"
#include "EarthLandCover.hpp"
#include "EarthMotionLead.hpp"
#include "EarthOcean.hpp"
#include "EarthParallel.hpp"
#include "EarthSiRefresh.hpp"
#include "EarthWaterGates.hpp"

#include <Poseidon/World/Terrain/EarthProviders.hpp>
#include <Poseidon/World/Terrain/EarthTileStages.hpp>
#include <Poseidon/Foundation/Framework/Log.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace Poseidon
{
using EarthTileStages::Scope;
namespace
{
constexpr double Pi = 3.14159265358979323846;
constexpr double MaxLatitude = 85.0511287798066;
constexpr int BathymetryZoom = 10;             // EarthTerrainStream: Terrarium's sea depths end here
constexpr float ShoreBand = 1.0f, PolderDepth = -12.0f; // EarthTerrainStream::WithSeaDepth

// WP-WATER-GATES: which gates are on: steep by default; desert and reservoir off (the A/B at Grimsel, Lake Mead and Death
// Valley, 2026-11-30, showed no false water fixed and no lake lost, so they have not earned a default). POSEIDON_EARTH_STEEP_WATER / _DESERT_WATER / _RESERVOIR_WATER override each.
EarthWaterGates::Switches WaterGateSwitches()
{
    static const EarthWaterGates::Switches use = EarthWaterGates::Switches::FromEnvironment({true, false, false});
    return use;
}

void Mercator(double latitude, double longitude, double& mx, double& my)
{
    const double lat = std::clamp(latitude, -MaxLatitude, MaxLatitude) * Pi / 180.0;
    double lon = std::fmod(longitude + 180.0, 360.0);
    if (lon < 0)
        lon += 360.0;
    mx = lon / 360.0;
    my = std::clamp((1.0 - std::asinh(std::tan(lat)) / Pi) * 0.5, 0.0, 1.0 - 1e-12);
}
double TexelLatitude(int z, int y, double py) // py: texel row + 0.5
{
    const double my = (y + py / EarthHeightCache::Tile) / double(1 << z);
    return std::atan(std::sinh(Pi * (1.0 - 2.0 * my))) * 180.0 / Pi;
}
double TexelLongitude(int z, int x, double px)
{
    return (x + px / EarthHeightCache::Tile) / double(1 << z) * 360.0 - 180.0;
}
void Encode(float h, uint8_t* p)
{
    const double v = std::clamp(double(h) + 32768.0, 0.0, 65535.996);
    const int whole = int(std::floor(v));
    p[0] = uint8_t(whole >> 8);
    p[1] = uint8_t(whole & 255);
    p[2] = uint8_t(std::clamp(int(std::lround((v - whole) * 256.0)), 0, 255));
    p[3] = 255;
}
} // namespace

EarthHeightCache::EarthHeightCache(WgrRenderer* renderer, const std::filesystem::path& cache) : _renderer(renderer)
{
    const auto source = EarthProviders::Load(cache).Elevation();
    _terrainRgb = source.terrainRgb;
    _tiles = std::make_unique<EarthImageryTiles>(cache, source, "elevation");
    _tiles->NoFallback();
    if (!_tiles->Enabled())
    {
        _tiles.reset();
        return;
    }
    const std::vector<uint8_t> blank(size_t(AtlasSize) * AtlasSize * 4, 0);
    _atlas = wgr_texture_create(WGR_OWNED(_renderer), AtlasSize, AtlasSize, WGR_TEXTURE_RGBA8, 1, 0, blank.data(), uint32_t(blank.size()));
    const std::vector<uint8_t> lookup(size_t(LookupWidth) * Levels * LookupRowsPerLevel * 4, 0);
    _lookup = wgr_texture_create(WGR_OWNED(_renderer), LookupWidth, Levels * LookupRowsPerLevel, WGR_TEXTURE_RGBA8, 1, 0, lookup.data(),
                                 uint32_t(lookup.size()));
    if (!_atlas || !_lookup)
    {
        LOG_WARN(Graphics, "Earth heights: atlas allocation failed");
        return;
    }
    // EARTH-COVER: the cover atlas beside it (8 MB; POSEIDON_EARTH_COVER=0 leaves it out)
    if (const char* off = std::getenv("POSEIDON_EARTH_COVER"); !(off && off[0] == '0') && EarthLandCover::Get())
    {
        const std::vector<uint8_t> none(size_t(CoverWidth) * CoverHeight * 4, 0);
        _cover = wgr_texture_create(WGR_OWNED(_renderer), CoverWidth, CoverHeight, WGR_TEXTURE_RGBA8, 1, 0, none.data(),
                                    uint32_t(none.size()));
    }
    _slotKey.assign(Slots, Key{-1, 0, 0});
    _slotUse.assign(Slots, 0);
    _thread = std::thread([this] { Run(); });
    LOG_INFO(Graphics, "Earth heights: {} slots in a {}x{} atlas (Terrarium-encoded), zoom 0..{}", Slots, AtlasSize, AtlasSize, MaxZoom);
}

EarthHeightCache::~EarthHeightCache()
{
    _stop = true;
    _wake.notify_all();
    if (_thread.joinable())
        _thread.join();
    if (_renderer)
    {
        if (_atlas)
            wgr_texture_destroy(WGR_OWNED(_renderer), _atlas);
        if (_lookup)
            wgr_texture_destroy(WGR_OWNED(_renderer), _lookup);
        if (_cover)
            wgr_texture_destroy(WGR_OWNED(_renderer), _cover);
    }
}

// EARTH-COVER: WorldCover's classes counted over each texel of the cover tile -- 4 x 4 samples a texel, read from the
// overview whose pixel is about a quarter of the texel (the full 10 m map from zoom 14 on, the ~600 m one for zoom 8 and
// coarser), so a far tile costs a block or two and not the hundreds of the full map. After SmartImposter's dem.rs
// cover reads (PR #18: far tiles read coarser cover). False while a block is not on disk yet.
bool EarthHeightCache::CoverFractions(const Key& key, std::vector<uint8_t>& out)
{
    constexpr int N = CoverTile, S = 4;
    const auto [z, x, y] = key;
    out.assign(size_t(N) * 2 * N * 4, 0);
    EarthLandCover* cover = EarthLandCover::Get();
    if (!cover || z < MinCoverZoom)
        return true;
    // samples a degree of longitude along the tile, and the overview with about one pixel a sample (each level halves
    // the 1/12000-degree map)
    const double perDegree = double(N * S) * double(1 << z) / 360.0;
    const int level = std::clamp(int(std::floor(std::log2(12000.0 / perDegree))), 0, 6);
    std::vector<double> lats(size_t(N) * S), lons(size_t(N) * S);
    for (int k = 0; k < N * S; ++k)
    {
        const double my = (y + (k + 0.5) / double(N * S)) / double(1 << z);
        lats[size_t(k)] = std::atan(std::sinh(Pi * (1.0 - 2.0 * my))) * 180.0 / Pi;
        lons[size_t(k)] = (x + (k + 0.5) / double(N * S)) / double(1 << z) * 360.0 - 180.0;
    }
    std::vector<EarthLandCover::Class> classes;
    bool read;
    {
        Scope scope(EarthTileStages::CoverRead);
        read = cover->PeekGrid(lats, lons, level, classes);
    }
    if (!read)
    {
        std::fill(out.begin(), out.end(), uint8_t(0));
        return false;
    }
    // WP-WATER-GATES: WorldCover's water by what the heights say (steep ground, desert shadow, a flat full reservoir)
    if (const auto flags = _waterFlags.find(key); flags != _waterFlags.end())
    {
        Scope scope(EarthTileStages::CoverGate);
        const auto use = WaterGateSwitches();
        const int side = N * S;
        const double cellMetres = 40075016.68557849 * std::cos(TexelLatitude(z, y, Tile * 0.5) * Pi / 180.0) / double(1 << z) / double(Tile);
        std::vector<uint8_t> cls(classes.size()), verdict;
        for (size_t q = 0; q < classes.size(); ++q)
            cls[q] = classes[q] == EarthLandCover::Water   ? uint8_t(EarthWaterGates::Water)
                     : classes[q] == EarthLandCover::Bare ? uint8_t(EarthWaterGates::Bare)
                                                          : uint8_t(EarthWaterGates::Other);
        EarthWaterGates::Gate(cls, flags->second, side, cellMetres, use, verdict);
        size_t count[4] = {};
        for (size_t q = 0; q < classes.size(); ++q)
            if (verdict[q] != EarthWaterGates::Keep)
            {
                classes[q] = verdict[q] == EarthWaterGates::ToWater ? EarthLandCover::Water : EarthLandCover::Bare;
                ++count[verdict[q]];
            }
        if (count[1] + count[2] + count[3])
            LOG_INFO(Graphics, "Earth water gates: tile z{} {} {}: {} texels re-read (steep {}, desert {}, reservoir {})", z, x, y,
                     count[1] + count[2] + count[3], count[1], count[3], count[2]);
    }
    Scope counting(EarthTileStages::CoverCount);
    const size_t row = size_t(N) * S;
    for (int j = 0; j < N; ++j)
        for (int i = 0; i < N; ++i)
        {
            int count[8] = {};
            int known = 0;
            for (int b = 0; b < S; ++b)
                for (int a = 0; a < S; ++a)
                {
                    int channel = -1;
                    switch (classes[(size_t(j) * S + b) * row + size_t(i) * S + a])
                    {
                    case EarthLandCover::Trees:
                    case EarthLandCover::Mangroves: channel = 0; break;
                    case EarthLandCover::Shrubland:
                    case EarthLandCover::Grassland:
                    case EarthLandCover::Moss: channel = 1; break;
                    case EarthLandCover::Cropland: channel = 2; break;
                    case EarthLandCover::BuiltUp: channel = 3; break;
                    case EarthLandCover::Bare: channel = 4; break;
                    case EarthLandCover::Snow: channel = 5; break;
                    case EarthLandCover::Water: channel = 6; break;
                    case EarthLandCover::Wetland: channel = 7; break;
                    default: break;
                    }
                    if (channel >= 0)
                        ++count[channel], ++known;
                }
            if (!known)
                continue;
            for (int c = 0; c < 8; ++c)
            {
                const size_t at = (size_t(j) * N * 2 + size_t(i) + (c >= 4 ? N : 0)) * 4 + size_t(c & 3);
                out[at] = uint8_t(std::lround(255.0 * count[c] / known));
            }
        }
    return true;
}

void EarthHeightCache::WindowOrigin(int level, double latitude, double longitude, int& ox, int& oy)
{
    const int n = 1 << level;
    if (n <= Window)
    {
        ox = oy = 0;
        return;
    }
    double mx, my;
    Mercator(latitude, longitude, mx, my);
    const int tx = int(std::floor(mx * n)), ty = int(std::floor(my * n));
    ox = ((tx - Window / 2) % n + n) % n;
    oy = std::clamp(ty - Window / 2, 0, n - Window);
}

void EarthHeightCache::Want(double latitude, double longitude, const std::vector<Key>& tiles, double leadLatitude,
                            double leadLongitude)
{
    if (!Ready())
        return;
    _latitude = latitude;
    _longitude = longitude;
    std::set<Key> all;
    for (auto [z, x, y] : tiles)
        for (z = std::min(z, MaxZoom); z >= 0; --z, x >>= 1, y >>= 1)
            if (!all.insert({z, x, y}).second)
                break; // its ancestors are in already
    size_t absent = 0;
    Key firstAbsent{-1, 0, 0};
    for (const auto& k : all)
        if (!_installed.count(k) && absent++ == 0)
            firstAbsent = k;
    if (!_completeLogged && all.size() > 32 && absent == 0)
    {
        _completeLogged = true;
        const EarthDem* dem = EarthDem::Get();
        const auto totals = dem ? dem->Totals() : EarthDem::Stats{};
        char detail[128] = "";
        if (dem)
            std::snprintf(detail, sizeof(detail), " (%llu requests, %.1f MB, %llu blocks converted)",
                          (unsigned long long)totals.requests, double(totals.bytes) / 1048576.0, (unsigned long long)totals.blocks);
        LOG_INFO(Graphics, "Earth heights: every wanted tile resident ({} tiles) {:.1f} s after start; source {}{}", all.size(),
                 std::chrono::duration<double>(std::chrono::steady_clock::now() - _born).count(), dem ? "GLO-30+ETOPO" : "Terrarium",
                 detail);
        LogStages("when every wanted tile was resident");
    }
    static auto lastLog = std::chrono::steady_clock::now();
    if (std::chrono::steady_clock::now() - lastLog > std::chrono::seconds(5))
    {
        lastLog = std::chrono::steady_clock::now();
        LOG_INFO(Graphics, "Earth heights: {} tiles wanted ({} asked by nodes), {} in the atlas of {}, {} wanted not in it (first z{} {} {})",
                 all.size(), tiles.size(), _installed.size(), Slots, absent, std::get<0>(firstAbsent), std::get<1>(firstAbsent),
                 std::get<2>(firstAbsent));
        if (_cover)
            LOG_INFO(Graphics, "Earth cover: {} tile reads, {:.1f} ms a read on the worker, {} waiting for blocks", _coverTiles.load(),
                     _coverTiles ? double(_coverMicros.load()) / 1000.0 / _coverTiles.load() : 0.0, _coverWaiting.load());
        if (const auto stages = EarthTileStages::Read(); stages.baked != _stagesLogged)
        {
            _stagesLogged = stages.baked;
            LogStages("so far");
        }
    }
    std::lock_guard lock(_mutex);
    if (std::isfinite(leadLatitude) && std::isfinite(leadLongitude))
    {
        _lead[0] = leadLatitude;
        _lead[1] = leadLongitude;
    }
    else
    {
        _lead[0] = latitude;
        _lead[1] = longitude;
    }
    if (all == _wanted)
        return;
    _wanted = std::move(all);
    ++_wantedVersion;
    _wake.notify_all();
}

// WP-TILE-STAGES: where the tiles' time went (every stage's thread time, summed over the tiles made so far).
void EarthHeightCache::LogStages(const char* what)
{
    const auto stages = EarthTileStages::Read();
    if (!stages.baked && !stages.covered && !stages.uploaded)
        return;
    LOG_INFO(Graphics, "Earth tile stages ({}): {} heights, {} cover reads, {} uploads; total {:.0f} ms: {}", what, stages.baked,
             stages.covered, stages.uploaded, double(stages.totalNs()) / 1.0e6, stages.Line());
}

bool EarthHeightCache::Heights(const Key& key, std::vector<float>& heights, bool network)
{
    std::vector<uint8_t> kinds;
    return Source(key, heights, kinds, network);
}

// EARTH-DEM: the texel centres' heights from the level EarthTerrainStream::Ground reads for the same spacing (the
// tile's centre latitude), so the pyramid and the gameplay patch agree where they meet.
bool EarthHeightCache::Source(const Key& key, std::vector<float>& heights, std::vector<uint8_t>& kinds, bool network)
{
    const auto [z, x, y] = key;
    EarthDem* dem = EarthDem::Get();
    const int level = dem ? EarthDem::LevelFor(EarthDem::ZoomSpacing(z, TexelLatitude(z, y, Tile * 0.5))) : -1;
    if (level < 0)
    {
        kinds.assign(size_t(Tile) * Tile, FromTerrarium);
        return Terrarium(key, heights, network);
    }
    const auto cancelled = [this] { return _stop.load(); };
    std::vector<double> lat(Tile), lon(Tile);
    for (int i = 0; i < Tile; ++i)
    {
        lat[size_t(i)] = TexelLatitude(z, y, i + 0.5);
        lon[size_t(i)] = TexelLongitude(z, x, i + 0.5);
    }
    {
        // every 8th texel and the last: the 4 x 4 neighbourhoods of these reach every block the tile's texels do
        std::vector<int> steps;
        for (int i = 0; i < Tile; i += 8)
            steps.push_back(i);
        steps.push_back(Tile - 1);
        std::vector<std::pair<double, double>> probe;
        for (const int j : steps)
            for (const int i : steps)
                probe.push_back({lat[size_t(j)], lon[size_t(i)]});
        Scope scope(EarthTileStages::Fetch);
        dem->Prepare(probe, level, network, cancelled);
    }
    heights.assign(size_t(Tile) * Tile, 0.0f);
    kinds.assign(size_t(Tile) * Tile, FromDem);
    std::vector<size_t> missing;
    std::atomic<bool> terrarium{false};
    const auto sample = [&](EarthDem::Sampler& sampler, size_t k)
    {
        float h;
        bool fill;
        switch (sampler.Height(lat[k / Tile], lon[k % Tile], level, h, fill))
        {
        case EarthDem::Result::Ok:
            heights[k] = h;
            kinds[k] = fill ? FromDemSea : FromDem;
            return true;
        case EarthDem::Result::NoData:
            kinds[k] = FromTerrarium;
            terrarium = true;
            return true;
        default: return false;
        }
    };
    {
        // a band of rows per core (EarthParallel), each with its own sampler: 16 taps a texel on one thread made the
        // warm pyramid twice Terrarium's time
        std::mutex missingMutex;
        Scope scope(EarthTileStages::Decode);
        EarthParallel::Rows(
            Tile,
            [&](int j)
            {
                EarthDem::Sampler sampler(*dem);
                std::vector<size_t> rowMissing;
                for (int i = 0; i < Tile; ++i)
                    if (!sample(sampler, size_t(j) * Tile + i))
                        rowMissing.push_back(size_t(j) * Tile + i);
                if (!rowMissing.empty())
                {
                    std::lock_guard lock(missingMutex);
                    missing.insert(missing.end(), rowMissing.begin(), rowMissing.end());
                }
            },
            {}, 64);
    }
    if (!missing.empty())
    {
        // a block the probe did not reach (the sea's depth under a small patch of 0 m): those texels exactly
        std::vector<std::pair<double, double>> points;
        for (const size_t k : missing)
            points.push_back({lat[k / Tile], lon[k % Tile]});
        {
            Scope scope(EarthTileStages::Fetch);
            dem->Prepare(points, level, network, cancelled);
        }
        Scope scope(EarthTileStages::Decode);
        EarthDem::Sampler sampler(*dem);
        for (const size_t k : missing)
            if (!sample(sampler, k))
                return false; // not on disk (network false) or the network failed: try again later
    }
    if (!terrarium)
        return true;
    std::vector<float> t;
    if (!Terrarium(key, t, network))
        return false;
    for (size_t k = 0; k < heights.size(); ++k)
        if (kinds[k] == FromTerrarium)
            heights[k] = t[k];
    return true;
}

void EarthHeightCache::PrefetchDem(const Key* keys, size_t count)
{
    EarthDem* dem = EarthDem::Get();
    if (!dem || count < 2)
        return;
    std::vector<std::pair<double, double>> points[EarthDem::Etopo + 1];
    for (size_t n = 0; n < count; ++n)
    {
        const auto [z, x, y] = keys[n];
        const int level = EarthDem::LevelFor(EarthDem::ZoomSpacing(z, TexelLatitude(z, y, Tile * 0.5)));
        if (level < 0)
            continue;
        for (int j = 0; j <= Tile; j += Tile / 8)
            for (int i = 0; i <= Tile; i += Tile / 8)
                points[level].push_back({TexelLatitude(z, y, std::min(j, Tile - 1) + 0.5), TexelLongitude(z, x, std::min(i, Tile - 1) + 0.5)});
    }
    Scope scope(EarthTileStages::Fetch);
    for (int level = 0; level <= EarthDem::Etopo; ++level)
        dem->Prepare(points[level], level, true, [this] { return _stop.load(); });
}

bool EarthHeightCache::Terrarium(const Key& key, std::vector<float>& heights, bool network)
{
    const auto [z, x, y] = key;
    // Elevation was never part of the 2026-10-31 abort defect: it has only ever passed shutdown here.
    {
        Scope scope(EarthTileStages::Fetch);
        _tiles->FetchTiles({key}, FetchSignals{[this] { return _stop.load(); }, {}}, network);
    }
    Scope scope(EarthTileStages::Decode);
    std::vector<uint8_t> rgba;
    int size = 0;
    if (!_tiles->TakeTile(z, x, y, rgba, size) || size <= 0)
        return false;
    heights.resize(size_t(Tile) * Tile);
    for (int j = 0; j < Tile; ++j)
        for (int i = 0; i < Tile; ++i)
        {
            const uint8_t* p = &rgba[(size_t(j * size / Tile) * size + size_t(i * size / Tile)) * 4];
            heights[size_t(j) * Tile + i] = _terrainRgb ? -10000.0f + 0.1f * float(p[0] * 65536 + p[1] * 256 + p[2])
                                                        : Earth::Terrarium(p[0], p[1], p[2]);
        }
    return true;
}

// One tile as the ground is drawn: the source heights with the patch builder's rules (EarthTerrainStream::WithSeaDepth,
// EarthIslands::Height), Terrarium-encoded.
bool EarthHeightCache::Bake(const Key& key, std::vector<uint8_t>& rgba, float& lo, float& hi)
{
    const auto [z, x, y] = key;
    std::vector<float> h;
    std::vector<uint8_t> kinds;
    if (!Source(key, h, kinds, true))
        return false;
    // the sea's depth under the open sea's 0 m fill, from zoom 10 (Terrarium texels; EarthDem brings its own depth)
    std::vector<uint8_t> fill(h.size(), 0);
    if (z > BathymetryZoom)
    {
        bool any = false;
        for (size_t i = 0; i < h.size(); ++i)
        {
            fill[i] = kinds[i] == FromTerrarium && h[i] == 0.0f;
            any = any || fill[i];
        }
        if (any)
        {
            Scope scope(EarthTileStages::Depth);
            const int shift = z - BathymetryZoom;
            const Key parent{BathymetryZoom, x >> shift, y >> shift};
            auto it = _decoded.find(parent);
            if (it == _decoded.end())
            {
                std::vector<float> ph;
                if (Terrarium(parent, ph, true))
                {
                    if (_decoded.size() >= 16)
                        _decoded.erase(_decoded.begin());
                    it = _decoded.emplace(parent, std::move(ph)).first;
                }
            }
            const double scale = 1.0 / double(1 << shift);
            for (int j = 0; j < Tile; ++j)
                for (int i = 0; i < Tile; ++i)
                {
                    const size_t k = size_t(j) * Tile + i;
                    if (!fill[k])
                        continue;
                    if (it == _decoded.end())
                    {
                        h[k] = -200.0f; // no depth anywhere: deep enough for every keel (as WithSeaDepth)
                        continue;
                    }
                    // this texel's centre in the zoom-10 tile, bilinear (clamped at its edge)
                    const double px = ((x & ((1 << shift) - 1)) * Tile + i + 0.5) * scale - 0.5;
                    const double py = ((y & ((1 << shift) - 1)) * Tile + j + 0.5) * scale - 0.5;
                    const int ix = std::clamp(int(std::floor(px)), 0, Tile - 2), iy = std::clamp(int(std::floor(py)), 0, Tile - 2);
                    const float fx = float(std::clamp(px - ix, 0.0, 1.0)), fy = float(std::clamp(py - iy, 0.0, 1.0));
                    const auto& p = it->second;
                    const auto at = [&](int a, int b) { return p[size_t(b) * Tile + a]; };
                    const float d = (at(ix, iy) * (1 - fx) + at(ix + 1, iy) * fx) * (1 - fy) +
                                    (at(ix, iy + 1) * (1 - fx) + at(ix + 1, iy + 1) * fx) * fy;
                    h[k] = std::min(d, -0.5f);
                }
        }
    }
    // the shore: near sea level, WorldCover's land stays a metre above the sea (zoom 11 on: the ground near the camera)
    std::vector<uint8_t> water(h.size(), 0); // EARTH-COAST: WorldCover's water near sea level (CoastField's sea)
    if (z > BathymetryZoom)
        if (EarthLandCover* cover = EarthLandCover::Get())
        {
            std::vector<size_t> index;
            std::vector<std::pair<double, double>> points;
            for (int j = 0; j < Tile; ++j)
                for (int i = 0; i < Tile; ++i)
                {
                    const size_t k = size_t(j) * Tile + i;
                    const bool sea = fill[k] || kinds[k] == FromDemSea; // the sea's fill, its depth already in h
                    const float source = sea ? 0.0f : h[k];
                    if (!sea && (source > ShoreBand || source < PolderDepth))
                        continue;
                    index.push_back(k);
                    points.push_back({TexelLatitude(z, y, j + 0.5), TexelLongitude(z, x, i + 0.5)});
                }
            if (!points.empty())
            {
                Scope scope(EarthTileStages::Shore);
                std::vector<EarthLandCover::Class> classes;
                cover->PeekMany(points, classes);
                for (size_t n = 0; n < index.size(); ++n)
                {
                    if (classes[n] != EarthLandCover::Unknown && classes[n] != EarthLandCover::Water)
                        h[index[n]] = std::max(fill[index[n]] || kinds[index[n]] == FromDemSea ? 0.0f : h[index[n]], ShoreBand);
                    else if (classes[n] == EarthLandCover::Water)
                        water[index[n]] = 1; // mapped water at sea level, whatever its (SRTM) height says
                }
            }
        }
    // the OFP islands, where their grids reach
    {
        Scope scope(EarthTileStages::Islands);
        const double n = double(1 << z);
        const double west = x / n * 360.0 - 180.0, east = (x + 1) / n * 360.0 - 180.0;
        const double north = TexelLatitude(z, y, 0.0), south = TexelLatitude(z, y, Tile);
        for (const auto& island : EarthIslands::All())
        {
            const double half = island.cells * island.cellSize * 0.5 / 111320.0;
            const double halfLon = half / std::max(0.05, std::cos(island.latitude * Pi / 180.0));
            if (island.latitude + half < south || island.latitude - half > north || island.longitude + halfLon < west ||
                island.longitude - halfLon > east)
                continue;
            for (int j = 0; j < Tile; ++j)
            {
                const double lat = TexelLatitude(z, y, j + 0.5);
                for (int i = 0; i < Tile; ++i)
                    h[size_t(j) * Tile + i] = EarthIslands::Height(lat, TexelLongitude(z, x, i + 0.5), h[size_t(j) * Tile + i]);
            }
        }
    }
    rgba.resize(size_t(Tile) * Tile * 4);
    {
        Scope scope(EarthTileStages::Encode);
        for (size_t k = 0; k < h.size(); ++k)
            Encode(h[k], &rgba[k * 4]);
    }
    // WP-WATER-GATES: this tile's ground facts for the cover read (CoverFractions); only where a texel is fine enough
    // for ten metres of slope to mean something
    if (const auto use = WaterGateSwitches(); use.Any())
    {
        const double cellMetres = 40075016.68557849 * std::cos(TexelLatitude(z, y, Tile * 0.5) * Pi / 180.0) / double(1 << z) / double(Tile);
        if (z >= MinCoverZoom && cellMetres <= 40.0)
        {
            Scope scope(EarthTileStages::Facts);
            std::vector<uint8_t> dem(h.size()), flags;
            for (size_t k = 0; k < h.size(); ++k)
                dem[k] = kinds[k] == FromDem;
            EarthWaterGates::TerrainFlags(h, dem, Tile, cellMetres, flags);
            if (_waterFlags.size() >= 384 && !_waterFlags.count(key))
                _waterFlags.erase(_waterFlags.begin());
            _waterFlags[key] = std::move(flags);
        }
    }
    {
        Scope scope(EarthTileStages::Coast);
        CoastField(key, h, water, rgba);
    }
    const auto [mn, mx] = std::minmax_element(h.begin(), h.end());
    lo = *mn;
    hi = *mx;
    return true;
}

// EARTH-COAST: the shoreline field in the atlas's alpha (Encode leaves it free), after SmartImposter's tiles.rs
// water_field (github.com/SamG-Coder/SmartImposter, MIT): the signed distance, in texels, from each texel to the edge
// of the sea (+ land, - sea; byte = 128 + 8 x texels, so +-16 texels), exact Euclidean between texel centres less half
// a texel, so the zero line runs between land and sea texels and bilinear filtering draws it as a smooth curve.
// shader3d.wgsl's earth_coast reads it per pixel for the shallows, the foam line, the wet strip and the beach.
//
// The sea is the ground as drawn below 0 m -- after WithSeaDepth's fill, WorldCover's shore and the islands, so the
// field's coast is the drawn coast -- and, once the ETOPO grid is loaded (EarthOcean), within 3 of its 5' cells of the
// ocean, so a depression inland (Death Valley, the Qattara) is not sea. An apron of 16 texels from the four
// neighbouring tiles (from the disk cache only: never a download for it) makes the field agree across tile edges;
// where a neighbour is not on disk its side repeats this tile's edge. Coast-free tiles skip the transform.
void EarthHeightCache::CoastField(const Key& key, const std::vector<float>& h, const std::vector<uint8_t>& water,
                                  std::vector<uint8_t>& rgba)
{
    constexpr int Apron = 16, W = Tile + 2 * Apron;
    constexpr float Scale = 8.0f;
    const auto [z, x, y] = key;
    const EarthOcean* ocean = EarthOcean::Peek();
    const int n = 1 << z;
    // Land is ground above the sea: from zoom 11 on (where WorldCover's land was raised to 1 m and its water marked)
    // half a metre above it, so the SRTM-era heights' flat 0..0.5 m patches in the sea west of Helgoland were no longer
    // "land" with a foam line round them. Coarser tiles, without the shore rule, keep 0 m.
    const float landAbove = z > BathymetryZoom ? 0.5f : 0.0f;
    const auto seaAt = [&](float height, int tileX, int tileY, double px, double py) {
        if (!(height < landAbove))
            return false;
        if (!ocean)
            return true;
        return ocean->CoastCells(TexelLatitude(z, tileY, py), TexelLongitude(z, tileX, px)) < 3.0f;
    };
    static const bool steepWater = [] {
        const char* v = std::getenv("POSEIDON_EARTH_STEEP_WATER");
        return !(v && v[0] == '0');
    }();
    const double cellMetres = 40075016.68557849 * std::cos(TexelLatitude(z, y, Tile * 0.5) * 3.14159265358979323846 / 180.0) /
                              double(n) / double(Tile);
    const int steepK = std::clamp(int(std::lround(10.0 / std::max(cellMetres, 0.01))), 1, Apron);
    std::vector<uint8_t> sea(size_t(W) * W, 0);
    bool anySea = false, anyLand = false;
    for (int j = 0; j < Tile; ++j)
        for (int i = 0; i < Tile; ++i)
        {
            // below the sea, or WorldCover's water near sea level: the SRTM-era heights put parts of the sea a little
            // above 0 m (Helgoland's harbour, the shelf round it), and the field drew a shore through open water there
            const size_t k = size_t(j) * Tile + i;
            // SI-REFRESH (tiles.rs water_field, PR #19): ground rising more than 1 in 3 over ten metres is not water,
            // whatever the map says (a mountain's shadow mapped as water). POSEIDON_EARTH_STEEP_WATER=0 turns it off.
            bool wet = water[k] != 0;
            if (wet && steepWater && h[k] > 0.5f)
            {
                const auto at = [&](int a, int b) { return h[size_t(std::clamp(b, 0, Tile - 1)) * Tile + size_t(std::clamp(a, 0, Tile - 1))]; };
                const float run = 2.0f * float(steepK) * float(cellMetres);
                wet = !(EarthSiRefresh::SteepGround(at(i + steepK, j) - at(i - steepK, j), run) ||
                        EarthSiRefresh::SteepGround(at(i, j + steepK) - at(i, j - steepK), run));
            }
            const bool s = seaAt(wet ? std::min(h[k], -0.01f) : h[k], x, y, i + 0.5, j + 0.5);
            sea[size_t(j + Apron) * W + i + Apron] = s;
            anySea = anySea || s;
            anyLand = anyLand || !s;
        }
    // this tile's sea for its neighbours' aprons (worker; the last 512 tiles, ~32 MB)
    {
        std::vector<uint8_t> own(size_t(Tile) * Tile);
        for (int j = 0; j < Tile; ++j)
            std::memcpy(&own[size_t(j) * Tile], &sea[size_t(j + Apron) * W + Apron], Tile);
        if (_seaMasks.size() >= 512 && !_seaMasks.count(key))
            _seaMasks.erase(_seaMasks.begin());
        _seaMasks[key] = std::move(own);
    }
    // All land and nowhere low: no shore within the field's reach, saturated (the shader reads that as "farther
    // than the field reaches"). Low land without sea may still have one across an edge: the apron decides.
    if (!anySea && *std::min_element(h.begin(), h.end()) > 20.0f)
    {
        for (size_t k = 0; k < h.size(); ++k)
            rgba[k * 4 + 3] = 255;
        return;
    }
    // the apron: this tile's edge repeated (corners too), then each neighbour's facing strip where that neighbour has
    // been baked (its sea exactly as drawn). Raw Terrarium heights there were wrong: low land reads 0 m at zoom 11+,
    // which WithSeaDepth fills as sea but WorldCover then keeps as land, and the field drew a foam line along the edge.
    for (int j = 0; j < W; ++j)
        for (int i = 0; i < W; ++i)
        {
            const int ci = std::clamp(i, Apron, Apron + Tile - 1), cj = std::clamp(j, Apron, Apron + Tile - 1);
            sea[size_t(j) * W + i] = sea[size_t(cj) * W + ci];
        }
    {
        const int sides[4][2] = {{-1, 0}, {1, 0}, {0, -1}, {0, 1}};
        for (const auto& side : sides)
        {
            const int nx = ((x + side[0]) % n + n) % n, ny = y + side[1];
            if (ny < 0 || ny >= n)
                continue;
            const auto it = _seaMasks.find({z, nx, ny});
            if (it == _seaMasks.end())
                continue;
            const auto& nm = it->second;
            for (int j = 0; j < W; ++j)
                for (int i = 0; i < W; ++i)
                {
                    // this texel of the padded grid in the neighbour's own texels
                    const int ti = i - Apron - side[0] * Tile, tj = j - Apron - side[1] * Tile;
                    if (ti < 0 || ti >= Tile || tj < 0 || tj >= Tile)
                        continue;
                    sea[size_t(j) * W + i] = nm[size_t(tj) * Tile + ti];
                }
        }
    }
    bool padSea = false, padLand = false;
    for (const uint8_t s : sea)
    {
        padSea = padSea || s;
        padLand = padLand || !s;
    }
    if (!padLand || !padSea)
    {
        for (size_t k = 0; k < h.size(); ++k)
            rgba[k * 4 + 3] = padSea ? 0 : 255;
        return;
    }
    const auto sd = EarthOcean::SignedDistance(sea, W, W, false);
    for (int j = 0; j < Tile; ++j)
        for (int i = 0; i < Tile; ++i)
            rgba[(size_t(j) * Tile + i) * 4 + 3] =
                uint8_t(std::clamp(int(std::lround(128.0f + sd[size_t(j + Apron) * W + i + Apron] * Scale)), 0, 255));
}

void EarthHeightCache::Run()
{
    uint64_t seen = 0;
    while (!_stop)
    {
        std::set<Key> wanted;
        double lead[2];
        {
            std::unique_lock lock(_mutex);
            _wake.wait_for(lock, std::chrono::milliseconds(500), [&] { return _stop.load() || _wantedVersion != seen; });
            if (_stop)
                return;
            seen = _wantedVersion;
            wanted = _wanted;
            lead[0] = _lead[0];
            lead[1] = _lead[1];
        }
        ++_useClock;
        for (const auto& key : wanted)
            if (auto it = _slotOf.find(key); it != _slotOf.end())
                _slotUse[size_t(it->second)] = _useClock;
        // missing tiles, coarse first (a parent is in before its children are asked for)
        std::vector<Key> missing;
        for (const auto& key : wanted)
            if (!_slotOf.count(key) && !_failed.count(key))
                missing.push_back(key);
        // Within a zoom, nearest the lead point first (prefetch along the motion, EarthMotionLead; the camera when
        // still). Only when every missing tile has a slot to go to: with the atlas full the order decides which of the
        // finest wishes wait, and that is left exactly as it was (set order), so the lead never changes what is drawn.
        size_t room = 0;
        for (int s = 0; s < Slots; ++s)
            room += !wanted.count(_slotKey[size_t(s)]);
        if (missing.size() <= room && EarthMotionLead::Enabled())
        {
            double mx, my;
            Mercator(lead[0], lead[1], mx, my);
            const auto distance = [&](const Key& k) {
                const double n = double(1 << std::get<0>(k));
                const double dx = std::fmod(std::get<1>(k) + 0.5 - mx * n + 1.5 * n, n) - 0.5 * n;
                return std::hypot(dx, std::get<2>(k) + 0.5 - my * n);
            };
            std::stable_sort(missing.begin(), missing.end(), [&](const Key& a, const Key& b) {
                if (std::get<0>(a) != std::get<0>(b))
                    return std::get<0>(a) < std::get<0>(b);
                return distance(a) < distance(b);
            });
        }
        else
            std::stable_sort(missing.begin(), missing.end(), [](const Key& a, const Key& b) { return std::get<0>(a) < std::get<0>(b); });
        int prefetched = -1;
        for (size_t m = 0; m < missing.size(); ++m)
        {
            const Key& key = missing[m];
            {
                std::lock_guard lock(_mutex);
                if (_stop || _wantedVersion != seen)
                    break; // re-plan with the newer wish list
            }
            if (std::get<0>(key) != prefetched)
            {
                // EARTH-DEM: every missing tile of this zoom at once, so their blocks come several at a time
                // instead of one tile's after another's (each tile still prepares exactly what it needs in Source)
                prefetched = std::get<0>(key);
                size_t end = m;
                while (end < missing.size() && std::get<0>(missing[end]) == prefetched)
                    ++end;
                PrefetchDem(missing.data() + m, end - m);
            }
            Op op;
            if (!Bake(key, op.rgba, op.lo, op.hi))
            {
                if (_tiles->Failed(std::get<0>(key), std::get<1>(key), std::get<2>(key)))
                    _failed.insert(key);
                continue;
            }
            EarthTileStages::Global().baked.fetch_add(1, std::memory_order_relaxed);
            if (_cover)
            {
                // the slot's cover with its heights (all zero until its blocks are on disk: a reused slot never shows
                // the last tile's cover), the rest as a cover-only update when they are
                const auto start = std::chrono::steady_clock::now();
                if (!CoverFractions(key, op.cover))
                    _coverPending.insert(key);
                _coverMicros += std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - start).count();
                ++_coverTiles;
                EarthTileStages::Global().covered.fetch_add(1, std::memory_order_relaxed);
            }
            int slot = -1;
            for (int s = 0; s < Slots && slot < 0; ++s)
                if (std::get<0>(_slotKey[size_t(s)]) < 0)
                    slot = s;
            if (slot < 0)
            {
                uint64_t oldest = ~uint64_t(0);
                for (int s = 0; s < Slots; ++s)
                    if (!wanted.count(_slotKey[size_t(s)]) && _slotUse[size_t(s)] < oldest)
                        oldest = _slotUse[size_t(s)], slot = s;
                if (slot < 0)
                    break; // every slot is wanted: the finest wishes wait
                _slotOf.erase(_slotKey[size_t(slot)]);
                Op evict;
                evict.slot = slot;
                evict.key = _slotKey[size_t(slot)];
                std::lock_guard lock(_mutex);
                _ops.push_back(std::move(evict)); // empty rgba: an eviction
            }
            op.slot = slot;
            op.key = key;
            _slotKey[size_t(slot)] = key;
            _slotUse[size_t(slot)] = _useClock;
            _slotOf[key] = slot;
            std::lock_guard lock(_mutex);
            _ops.push_back(std::move(op));
        }
        // EARTH-COVER: the tiles whose cover waited for blocks, again from disk (twice a second at most, finest last)
        if (_cover && !_coverPending.empty() && std::chrono::steady_clock::now() >= _coverRetry)
        {
            _coverRetry = std::chrono::steady_clock::now() + std::chrono::milliseconds(400);
            int done = 0;
            for (auto it = _coverPending.begin(); it != _coverPending.end() && done < 24 && !_stop;)
            {
                const auto slot = _slotOf.find(*it);
                if (slot == _slotOf.end())
                {
                    it = _coverPending.erase(it); // evicted meanwhile
                    continue;
                }
                Op op;
                const auto start = std::chrono::steady_clock::now();
                const bool complete = CoverFractions(*it, op.cover);
                _coverMicros += std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - start).count();
                ++_coverTiles;
                EarthTileStages::Global().covered.fetch_add(1, std::memory_order_relaxed);
                ++done;
                if (!complete)
                {
                    ++it;
                    continue;
                }
                op.slot = slot->second;
                op.key = *it;
                {
                    std::lock_guard lock(_mutex);
                    _ops.push_back(std::move(op));
                }
                it = _coverPending.erase(it);
            }
        }
        _coverWaiting = int(_coverPending.size());
    }
}

bool EarthHeightCache::HeightRange(int z, int x, int y, float& lo, float& hi) const
{
    if (z > MaxZoom)
    {
        x >>= (z - MaxZoom);
        y >>= (z - MaxZoom);
        z = MaxZoom;
    }
    for (; z >= 0; --z, x >>= 1, y >>= 1)
        if (const auto it = _ranges.find({z, x, y}); it != _ranges.end())
        {
            lo = it->second.first;
            hi = it->second.second;
            return true;
        }
    return false;
}

void EarthHeightCache::Install()
{
    if (!Ready())
        return;
    constexpr int Budget = 6; // 256 KB a slot
    int uploaded = 0;
    {
        std::unique_lock lock(_mutex);
        while (!_ops.empty() && uploaded < Budget)
        {
            Op op = std::move(_ops.front());
            _ops.pop_front();
            lock.unlock();
            const auto putCover = [&] {
                Scope scope(EarthTileStages::Upload);
                const uint32_t cx = uint32_t(op.slot % SlotsPerRow) * CoverTile * 2, cy = uint32_t(op.slot / SlotsPerRow) * CoverTile;
                wgr_texture_update_region(WGR_OWNED(_renderer), _cover, 0, cx, cy, CoverTile * 2, CoverTile, op.cover.data(),
                                          uint32_t(op.cover.size()));
            };
            if (op.rgba.empty() && !op.cover.empty())
            {
                // EARTH-COVER: a cover-only update, if the tile still holds its slot
                if (auto it = _installed.find(op.key); it != _installed.end() && it->second == op.slot && _cover)
                    putCover();
                lock.lock();
                continue;
            }
            if (op.rgba.empty())
            {
                if (auto it = _installed.find(op.key); it != _installed.end() && it->second == op.slot)
                {
                    _installed.erase(it);
                    _ranges.erase(op.key);
                }
            }
            else
            {
                const uint32_t sx = uint32_t(op.slot % SlotsPerRow) * Tile, sy = uint32_t(op.slot / SlotsPerRow) * Tile;
                {
                    Scope scope(EarthTileStages::Upload);
                    wgr_texture_update_region(WGR_OWNED(_renderer), _atlas, 0, sx, sy, Tile, Tile, op.rgba.data(), uint32_t(op.rgba.size()));
                }
                EarthTileStages::Global().uploaded.fetch_add(1, std::memory_order_relaxed);
                if (_cover && !op.cover.empty())
                    putCover();
                _installed[op.key] = op.slot;
                _ranges[op.key] = {op.lo, op.hi};
                ++uploaded;
            }
            _lookupDirty = true;
            lock.lock();
        }
    }
    int origins[Levels][2];
    for (int level = 0; level < Levels; ++level)
        WindowOrigin(level, _latitude, _longitude, origins[level][0], origins[level][1]);
    if (std::memcmp(origins, _origins, sizeof(origins)) != 0)
    {
        std::memcpy(_origins, origins, sizeof(origins));
        _lookupDirty = true;
    }
    if (!_lookupDirty)
        return;
    _lookupDirty = false;
    std::vector<uint8_t> table(size_t(LookupWidth) * Levels * LookupRowsPerLevel * 4, 0);
    const auto put = [&](int x, int row, uint32_t value)
    {
        uint8_t* p = &table[(size_t(row) * LookupWidth + x) * 4];
        p[0] = uint8_t(value & 255);
        p[1] = uint8_t((value >> 8) & 255);
        p[2] = uint8_t((value >> 16) & 255);
        p[3] = 255;
    };
    for (int level = 0; level < Levels; ++level)
    {
        put(0, level * LookupRowsPerLevel, uint32_t(_origins[level][0]));
        put(1, level * LookupRowsPerLevel, uint32_t(_origins[level][1]));
    }
    for (const auto& [key, slot] : _installed)
    {
        const auto [z, x, y] = key;
        const int n = 1 << z;
        const int dx = ((x - _origins[z][0]) % n + n) % n, dy = y - _origins[z][1];
        if (dx < Window && dy >= 0 && dy < Window)
            put(dx, z * LookupRowsPerLevel + 1 + dy, uint32_t(slot));
    }
    wgr_texture_update(WGR_OWNED(_renderer), _lookup, table.data(), uint32_t(table.size()));
}
} // namespace Poseidon
