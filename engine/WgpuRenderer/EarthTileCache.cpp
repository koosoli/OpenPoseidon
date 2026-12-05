// SPDX-License-Identifier: GPL-3.0-or-later
#include "EarthTileCache.hpp"
#include "RendererOwnerCheck.hpp" // thread-role check on direct wgr_* calls
#include "EarthIslands.hpp"

#include <atomic>
#include <Poseidon/World/Terrain/EarthProviders.hpp>
#include <Poseidon/Foundation/Framework/Log.hpp>
#include <stb_image.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <set>
#include <string>

static_assert(Poseidon::EarthTileCache::SlotTexels == Poseidon::EarthBc::SlotTexels &&
                  Poseidon::EarthTileCache::Border == Poseidon::EarthBc::Border &&
                  Poseidon::EarthTileCache::TileTexels == Poseidon::EarthBc::TileTexels &&
                  Poseidon::EarthTileCache::Mips == Poseidon::EarthBc::Mips,
              "the slot layout is EarthBc's");

namespace Poseidon
{
namespace
{
constexpr double Pi = 3.14159265358979323846;
constexpr double MaxLatitude = 85.0511287798066;
// The two web-mercator coordinates of a place, in [0, 1) (x from -180 degrees east, y from the north).
void Mercator(double latitude, double longitude, double& mx, double& my)
{
    const double lat = std::clamp(latitude, -MaxLatitude, MaxLatitude) * Pi / 180.0;
    double lon = std::fmod(longitude + 180.0, 360.0);
    if (lon < 0)
        lon += 360.0;
    mx = lon / 360.0;
    my = std::clamp((1.0 - std::asinh(std::tan(lat)) / Pi) * 0.5, 0.0, 1.0 - 1e-12);
}
// Metres one texel of a 256-texel tile of zoom `level` spans at `latitude`.
double TexelMetres(int level, double latitude)
{
    return 156543.03392 * std::cos(std::clamp(latitude, -MaxLatitude, MaxLatitude) * Pi / 180.0) / double(1 << level);
}
} // namespace

bool EarthTileCache::FetchQueue()
{
    // On by default (2026-11-20). Read every pass, so triSetEnv "POSEIDON_EARTH_FETCH_QUEUE=0" A/Bs it in one launch.
    const char* v = std::getenv("POSEIDON_EARTH_FETCH_QUEUE");
    return !(v && v[0] == '0');
}

namespace
{
// The Whole World menu's Ground choice (providers.cfg), set when the tile cache is built; the environment overrides.
std::atomic<bool> gConfigMaterialGround{true};
std::atomic<float> gConfigMaterialTint{0.0f};
// WW-GROUND-AUTO: the camera's height above the ground at the last View (the render thread reads it every frame)
std::atomic<float> gCameraAboveGround{0.0f};
float EnvMetres(const char* name, float fallback)
{
    const char* v = std::getenv(name);
    const float f = v && *v ? float(std::atof(v)) : fallback;
    return std::isfinite(f) && f >= 0.0f ? f : fallback;
}
} // namespace

void EarthTileCache::SetGroundChoice(const std::string& groundId)
{
    gConfigMaterialGround = EarthProviders::GroundIsMaterial(groundId);
    gConfigMaterialTint = EarthProviders::GroundTint(groundId);
}

bool EarthTileCache::MaterialGround()
{
    const char* v = std::getenv("WGR_EARTH_MATERIAL_GROUND");
    return v && *v ? v[0] != '0' : gConfigMaterialGround.load();
}

float EarthTileCache::MaterialTint()
{
    const char* v = std::getenv("WGR_EARTH_MATERIAL_TINT");
    return v && *v ? std::clamp(float(std::atof(v)), 0.0f, 1.0f) : gConfigMaterialTint.load();
}

bool EarthTileCache::GroundAuto()
{
    if (!MaterialGround())
        return false; // the photograph everywhere already
    const char* v = std::getenv("WGR_EARTH_GROUND_AUTO");
    return !(v && *v) || v[0] != '0';
}

float EarthTileCache::AutoLow()
{
    return EnvMetres("WGR_EARTH_GROUND_AUTO_LOW", 50.0f);
}

float EarthTileCache::AutoHigh()
{
    return std::max(EnvMetres("WGR_EARTH_GROUND_AUTO_HIGH", 100.0f), AutoLow() + 1.0f);
}

float EarthTileCache::PhotoShare()
{
    if (!GroundAuto())
        return 0.0f;
    const float lo = AutoLow(), hi = AutoHigh();
    const float t = std::clamp((gCameraAboveGround.load() - lo) / (hi - lo), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

bool EarthTileCache::Enabled()
{
    // On by default since 2026-10-24 (close-up A/B over Lisbon: equal or sharper at 15-700 m, no BC1 blocking;
    // Desert Island unchanged). POSEIDON_EARTH_TILES=0: the window atlases.
    static const bool on = [] {
        const char* v = std::getenv("POSEIDON_EARTH_TILES");
        return !(v && v[0] == '0');
    }();
    return on;
}

EarthTileCache::EarthTileCache(WgrRenderer* renderer, const std::filesystem::path& cache) : _renderer(renderer)
{
    const auto providers = EarthProviders::Load(cache);
    SetGroundChoice(providers.groundId);
    _tiles = std::make_unique<EarthImageryTiles>(cache, providers.Imagery(), "tile pyramid");
    if (!_tiles->Enabled())
    {
        LOG_INFO(Graphics, "Earth tiles: no imagery provider configured; the window atlases stay in use");
        _tiles.reset();
        return;
    }
    size_t bytes = 0;
    for (int m = 0; m < Mips; ++m)
        bytes += size_t(AtlasSize >> m) * size_t(AtlasSize >> m) / 2; // BC1: 8 bytes per 4x4 block
    const std::vector<uint8_t> zeros(bytes, 0);
    _atlas = wgr_texture_create(WGR_OWNED(_renderer), AtlasSize, AtlasSize, WGR_TEXTURE_BC1, Mips, 0, zeros.data(), uint32_t(zeros.size()));
    const std::vector<uint8_t> lookup(size_t(LookupWidth) * LookupRows * 4, 0);
    _lookup = wgr_texture_create(WGR_OWNED(_renderer), LookupWidth, LookupRows, WGR_TEXTURE_RGBA8, 1, 0, lookup.data(),
                                 uint32_t(lookup.size()));
    if (!_atlas || !_lookup)
    {
        LOG_WARN(Graphics, "Earth tiles: atlas allocation failed; the window atlases stay in use");
        return;
    }
    // Night lights: NASA's Black Marble 2016 (VIIRS, public domain) through GIBS, zoom 3 only (~20 km a texel,
    // what a city's glow is from orbit). POSEIDON_EARTH_NIGHT_LIGHTS=0: none.
    if (const char* v = std::getenv("POSEIDON_EARTH_NIGHT_LIGHTS"); !(v && v[0] == '0'))
    {
        EarthProviders::Source night;
        night.id = "blackmarble";
        night.url = "https://gibs.earthdata.nasa.gov/wmts/epsg3857/best/VIIRS_Black_Marble/default/2016-01-01/"
                    "GoogleMapsCompatible_Level8/{z}/{y}/{x}.png";
        night.attribution = "NASA Earth Observatory / GIBS: Black Marble 2016";
        night.maxZoom = 8;
        _night = std::make_unique<EarthImageryTiles>(cache, night, "night lights");
    }
    for (int i = 0; i < NightTiles; ++i)
        _fineQueued[i][0] = _fineQueued[i][1] = _fineInstalled[i][0] = _fineInstalled[i][1] = -1;
    // Encoded slots on disk (EarthBcCache.hpp): a later session skips the decode and the encode of every tile whose
    // source bytes are unchanged. POSEIDON_EARTH_BC_CACHE=0: off.
    if (EarthBc::DiskCache::Enabled())
        if (const auto root = EarthBc::DiskCache::DefaultRoot(); !root.empty())
        {
            const auto& imagery = _tiles->Source();
            const uint64_t cap = EarthBc::DiskCache::DefaultCap();
            _bc = std::make_unique<EarthBc::DiskCache>(root, imagery.id + "|" + imagery.url, cap);
            if (_night)
                _nightBc = std::make_unique<EarthBc::DiskCache>(root, _night->Source().id + "|" + _night->Source().url, cap);
            LOG_INFO(Graphics, "Earth tiles: BC1 slot cache {} (cap {} MB)", _bc->Directory().string(), cap >> 20);
        }
    _slotKey.assign(Slots, Key{-1, 0, 0});
    _slotUse.assign(Slots, 0);
    _thread = std::thread([this] { Run(); });
    LOG_INFO(Graphics, "Earth tiles: {} slots in a {}x{} BC1 atlas ({} MB), zoom 0..{}", Slots, AtlasSize, AtlasSize,
             bytes / (1024 * 1024), MaxZoom);
}

EarthTileCache::~EarthTileCache()
{
    _stop = true;
    _wake.notify_all();
    if (_thread.joinable())
        _thread.join();
    if (_tiles)
        _tiles->StopQueue(); // its arrival callback reaches _mutex and _wake: stop it while they are alive
    if (_renderer)
    {
        if (_atlas)
            wgr_texture_destroy(WGR_OWNED(_renderer), _atlas);
        if (_lookup)
            wgr_texture_destroy(WGR_OWNED(_renderer), _lookup);
    }
}

void EarthTileCache::View(double latitude, double longitude, double heightAboveGround, double pixelAngle, bool lead,
                          double leadLatitude, double leadLongitude)
{
    if (!std::isfinite(latitude) || !std::isfinite(longitude))
        return;
    if (!std::isfinite(leadLatitude) || !std::isfinite(leadLongitude))
        lead = false;
    if (std::isfinite(heightAboveGround))
        gCameraAboveGround = float(heightAboveGround);
    _lastLatitude = latitude;
    _lastLongitude = longitude;
    if (_firstView == std::chrono::steady_clock::time_point{})
        _firstView = std::chrono::steady_clock::now();
    ProbeView(latitude, longitude, std::max(heightAboveGround, 1.0), std::clamp(pixelAngle, 1e-5, 0.01));
    std::lock_guard lock(_mutex);
    // Re-plan when the camera has moved by a few metres or changed height noticeably: the plan is cheap,
    // but the worker should not spin.
    const double moved = std::hypot((latitude - _view.latitude) * 111000.0,
                                    (longitude - _view.longitude) * 111000.0 * std::cos(latitude * Pi / 180.0));
    const double h = std::max(heightAboveGround, 1.0);
    if (moved < 0.05 * std::max(_view.height, 20.0) && std::abs(h - _view.height) < 0.1 * _view.height && _view.version)
        return;
    _view.latitude = latitude;
    _view.longitude = longitude;
    _view.height = h;
    _view.pixelAngle = std::clamp(pixelAngle, 1e-5, 0.01);
    _view.lead = lead;
    _view.leadLatitude = leadLatitude;
    _view.leadLongitude = leadLongitude;
    ++_view.version;
    _wake.notify_all();
}

void EarthTileCache::WindowOrigin(int level, double latitude, double longitude, int& ox, int& oy)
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

// The tiles the view needs, coarse first: every tile of zoom 0..3 (85, the globe from anywhere), then per
// level the tiles near enough for one of their texels to span no more than a pixel -- the screen-space
// error rule -- within the level's 16x16 lookup window. The per-level radius is ~3 tiles at the ground and
// shrinks with height, so each level's set lies inside its parent's.
std::vector<EarthTileCache::Key> EarthTileCache::Plan(const ViewState& v)
{
    std::vector<Key> keys;
    double mx, my;
    Mercator(v.latitude, v.longitude, mx, my);
    // EARTH-MATERIAL-GROUND round 4: with the pure material ground nothing below the globe's coarse levels shows the
    // photograph, so none of it is downloaded (the cold start's imagery downloads were most of its time)
    const int maxZoom = PhotoWanted() ? MaxZoom : PhotoFreeMaxZoom;
    // WW-GROUND-AUTO: below AutoLow nothing shows the photograph, but it must be there the moment the camera climbs:
    // the plan is the one for AutoLow's height (the levels the blend's first metres read), not the ground's finest
    ViewState planView = v;
    if (GroundAuto() && MaterialTint() <= 0.0f)
        planView.height = std::max(planView.height, double(AutoLow()));
    const ViewState& vp = planView;
    for (int level = 0; level <= maxZoom; ++level)
    {
        const int n = 1 << level;
        if (level <= 3)
        {
            for (int y = 0; y < n; ++y)
                for (int x = 0; x < n; ++x)
                    keys.emplace_back(level, x, y);
            continue;
        }
        const double texel = TexelMetres(level, v.latitude);
        const double reach = texel / v.pixelAngle; // distance at which a texel spans one pixel
        if (reach <= vp.height)
            break; // and every finer level too
        const double radiusTiles = std::sqrt(reach * reach - vp.height * vp.height) / (texel * TileTexels) + 0.75;
        int ox, oy;
        WindowOrigin(level, v.latitude, v.longitude, ox, oy);
        const double cx = mx * n, cy = my * n;
        std::vector<std::pair<double, Key>> level_keys;
        for (int dy = 0; dy < Window; ++dy)
            for (int dx = 0; dx < Window; ++dx)
            {
                const int x = (ox + dx) % n, y = oy + dy;
                if (y >= n)
                    continue;
                // distance from the camera to the tile's centre, in tiles (x wraps)
                double ddx = std::fmod(x + 0.5 - cx + 1.5 * n, double(n)) - 0.5 * n;
                const double ddy = y + 0.5 - cy;
                const double d = std::hypot(ddx, ddy);
                if (d <= radiusTiles)
                    level_keys.push_back({d, Key{level, x, y}});
            }
        std::sort(level_keys.begin(), level_keys.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
        for (const auto& k : level_keys)
            keys.push_back(k.second);
    }
    if (keys.size() > size_t(TileSlots - 32))
        keys.resize(TileSlots - 32); // finest last: they are the ones dropped
    // Prefetch along the motion (EarthMotionLead): within each level, nearest the lead point first. After the cut
    // above, which is by distance from the camera, so the lead changes the order of the fetches and nothing else.
    if (v.lead)
    {
        double lx, ly;
        Mercator(v.leadLatitude, v.leadLongitude, lx, ly);
        for (size_t begin = 0; begin < keys.size();)
        {
            const int level = std::get<0>(keys[begin]);
            size_t end = begin;
            while (end < keys.size() && std::get<0>(keys[end]) == level)
                ++end;
            const int n = 1 << level;
            const double cx = lx * n, cy = ly * n;
            const auto distance = [&](const Key& k) {
                const double ddx = std::fmod(std::get<1>(k) + 0.5 - cx + 1.5 * n, double(n)) - 0.5 * n;
                return std::hypot(ddx, std::get<2>(k) + 0.5 - cy);
            };
            std::stable_sort(keys.begin() + std::ptrdiff_t(begin), keys.begin() + std::ptrdiff_t(end),
                             [&](const Key& a, const Key& b) { return distance(a) < distance(b); });
            begin = end;
        }
    }
    return keys;
}

namespace
{
// The geographic bounds of tile (z, x, y), degrees.
void TileBounds(int z, int x, int y, double& south, double& west, double& north, double& east)
{
    const double n = double(1 << z);
    west = x / n * 360.0 - 180.0;
    east = (x + 1) / n * 360.0 - 180.0;
    north = std::atan(std::sinh(Pi * (1.0 - 2.0 * y / n))) * 180.0 / Pi;
    south = std::atan(std::sinh(Pi * (1.0 - 2.0 * (y + 1) / n))) * 180.0 / Pi;
}
} // namespace

bool EarthTileCache::OverIsland(int z, int x, int y) const
{
    double s, w, n, e;
    TileBounds(z, x, y, s, w, n, e);
    for (const auto& island : _islands)
        if (s < island.north && n > island.south && w < island.east && e > island.west)
            return true;
    return false;
}

void EarthTileCache::ApplyIslands(int z, int x, int y, std::vector<uint8_t>& rgba, int size) const
{
    const double scale = double(1 << z);
    for (const auto& island : _islands)
    {
        double s, w, n, e;
        TileBounds(z, x, y, s, w, n, e);
        if (!(s < island.north && n > island.south && w < island.east && e > island.west))
            continue;
        const double metresPerDegree = 111320.0;
        for (int py = 0; py < size; ++py)
        {
            const double my = (y + (py + 0.5) / size) / scale;
            const double lat = std::atan(std::sinh(Pi * (1.0 - 2.0 * my))) * 180.0 / Pi;
            const double v = (island.north - lat) / (island.north - island.south);
            if (v < 0 || v >= 1)
                continue;
            const double cosLat = std::cos(lat * Pi / 180.0);
            for (int px = 0; px < size; ++px)
            {
                const double lon = (x + (px + 0.5) / size) / scale * 360.0 - 180.0;
                const double u = (lon - island.west) / (island.east - island.west);
                if (u < 0 || u >= 1)
                    continue;
                // feathered over 100 m at the image's edge (which is open water)
                const double edge = std::min({(lon - island.west) * cosLat, (island.east - lon) * cosLat, lat - island.south,
                                              island.north - lat}) * metresPerDegree;
                const double blend = std::clamp(edge / 100.0, 0.0, 1.0);
                const int ix = std::min(int(u * island.width), island.width - 1), iy = std::min(int(v * island.height), island.height - 1);
                const uint8_t* src = &island.rgba[(size_t(iy) * island.width + ix) * 4];
                uint8_t* dst = &rgba[(size_t(py) * size + px) * 4];
                for (int c = 0; c < 3; ++c)
                    dst[c] = uint8_t(std::lround(dst[c] + (src[c] - dst[c]) * blend));
                dst[3] = 255;
            }
        }
    }
}

void EarthTileCache::EncodeSlot(const std::vector<uint8_t>& tile, int size, Op& op)
{
    const auto start = std::chrono::steady_clock::now();
    EarthBc::EncodeSlot(tile, size, op.mips);
    _encodeMicros += uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - start).count());
    ++_encoded;
}

bool EarthTileCache::FromDisk(EarthImageryTiles& source, EarthBc::DiskCache* cache, int z, int x, int y, Op& op)
{
    uint64_t hash = 0, length = 0;
    if (!cache || !cache->Has(z, x, y) || !source.DiskSource(z, x, y, hash, length) || !cache->Load(z, x, y, hash, length, op.mips))
        return false;
    ++_bcHits;
    return true;
}

bool EarthTileCache::TakeAndEncode(EarthImageryTiles& source, EarthBc::DiskCache* cache, int z, int x, int y, Op& op)
{
    std::vector<uint8_t> tile;
    int size = 0;
    uint64_t hash = 0, length = 0;
    if (!source.TakeTile(z, x, y, tile, size, hash, length))
        return false;
    EncodeSlot(tile, size, op);
    if (cache && length > 0 && cache->Store(z, x, y, hash, length, op.mips))
        ++_bcStores;
    return true;
}

bool EarthTileCache::LoadNight()
{
    if (!_night)
        return true;
    std::vector<std::tuple<int, int, int>> missing;
    constexpr int n = 1 << NightLevel;
    for (int i = 0; i < NightTiles; ++i)
        if (!_nightLoaded[i] && !_night->Failed(NightLevel, i % n, i / n))
            missing.emplace_back(NightLevel, i % n, i / n);
    if (missing.empty())
        return true;
    const size_t asked = missing.size();
    unsigned loaded = 0;
    const auto queue = [&](int x, int y, Op& op)
    {
        op.slot = NightBase + y * n + x;
        op.key = Key{-2, x, y}; // not a pyramid tile: no lookup entry
        _nightLoaded[y * n + x] = true;
        ++loaded;
        std::lock_guard lock(_mutex);
        _ops.push_back(std::move(op));
    };
    // the BC cache first; only the rest are fetched and encoded
    std::vector<std::tuple<int, int, int>> fetch;
    for (const auto& [z, x, y] : missing)
    {
        Op op;
        if (FromDisk(*_night, _nightBc.get(), z, x, y, op))
            queue(x, y, op);
        else
            fetch.emplace_back(z, x, y);
    }
    if (!fetch.empty())
        _night->FetchTiles(fetch, FetchSignals{[this] { return _stop.load(); }, {}}, true);
    for (const auto& [z, x, y] : fetch)
    {
        Op op;
        if (TakeAndEncode(*_night, _nightBc.get(), z, x, y, op))
            queue(x, y, op);
    }
    LOG_INFO(Graphics, "Earth tiles: {} of {} night-light tiles loaded", loaded, asked);
    return loaded == asked;
}

bool EarthTileCache::LoadNightFine(double latitude, double longitude)
{
    if (!_night)
        return true;
    constexpr int n = 1 << NightFineLevel, w = 8;
    double mx, my;
    Mercator(latitude, longitude, mx, my);
    const int cx = int(std::floor(mx * n)), cy = int(std::floor(my * n));
    const int y0 = std::clamp(cy - w / 2, 0, n - w);
    std::vector<std::tuple<int, int, int>> missing;
    for (int dy = 0; dy < w; ++dy)
        for (int dx = -w / 2; dx < w / 2; ++dx)
        {
            const int x = ((cx + dx) % n + n) % n, y = y0 + dy;
            const int s = (y % w) * w + x % w;
            if ((_fineQueued[s][0] != x || _fineQueued[s][1] != y) && !_night->Failed(NightFineLevel, x, y))
                missing.emplace_back(NightFineLevel, x, y);
        }
    if (missing.empty())
        return true;
    size_t loaded = 0;
    const auto queue = [&](int x, int y, Op& op)
    {
        const int s = (y % w) * w + x % w;
        op.slot = NightFineBase + s;
        op.key = Key{-3, x, y};
        _fineQueued[s][0] = x;
        _fineQueued[s][1] = y;
        ++loaded;
        std::lock_guard lock(_mutex);
        _ops.push_back(std::move(op));
    };
    std::vector<std::tuple<int, int, int>> fetch;
    for (const auto& [z, x, y] : missing)
    {
        Op op;
        if (FromDisk(*_night, _nightBc.get(), z, x, y, op))
            queue(x, y, op);
        else
            fetch.emplace_back(z, x, y);
    }
    if (!fetch.empty())
        _night->FetchTiles(fetch, FetchSignals{[this] { return _stop.load(); }, {}}, true);
    for (const auto& [z, x, y] : fetch)
    {
        Op op;
        if (TakeAndEncode(*_night, _nightBc.get(), z, x, y, op))
            queue(x, y, op);
    }
    return loaded == missing.size();
}

void EarthTileCache::Run()
{
    for (const auto& island : EarthIslands::All())
    {
        int w = 0, h = 0, channels = 0;
        const auto path = island.image.u8string();
        stbi_uc* pixels = stbi_load(reinterpret_cast<const char*>(path.c_str()), &w, &h, &channels, 4);
        if (!pixels)
            continue;
        IslandImage image;
        image.rgba.assign(pixels, pixels + size_t(w) * h * 4);
        stbi_image_free(pixels);
        image.width = w;
        image.height = h;
        image.south = island.south;
        image.west = island.west;
        image.north = island.north;
        image.east = island.east;
        // the sea's colour: the image's top-left corner, which is open water
        std::memcpy(image.sea, image.rgba.data(), 4);
        _islands.push_back(std::move(image));
    }
    if (_bc)
        if (const uint64_t removed = _bc->Trim())
            LOG_INFO(Graphics, "Earth tiles: BC1 slot cache trimmed by {} MB (least recently used)", removed >> 20);
    uint64_t planned = 0;
    std::vector<Key> plan;
    std::vector<Key> queued; // what the download queue was last given
    bool queuing = false;
    std::set<Key> wanted;
    bool night = false, fine = false;
    bool photo = PhotoWanted(); // (a flip of the material ground's switches replans at once)
    auto photoFlipAt = std::chrono::steady_clock::now();
    uint64_t photoFlipArrivals = 0;
    bool photoFlipOpen = false;
    auto nightRetry = std::chrono::steady_clock::now(), fineRetry = nightRetry;
    int fineTile[2] = {-1, -1};
    auto statsAt = std::chrono::steady_clock::now();
    unsigned statsEncoded = 0, statsHits = 0;
    while (!_stop)
    {
        // What the BC cache saves, in the log every 10 s while anything changes.
        if (std::chrono::steady_clock::now() - statsAt > std::chrono::seconds(10) &&
            (_encoded.load() != statsEncoded || _bcHits.load() != statsHits))
        {
            statsAt = std::chrono::steady_clock::now();
            statsEncoded = _encoded.load();
            statsHits = _bcHits.load();
            LOG_INFO(Graphics, "Earth tiles: EncodeSlot {:.0f} ms over {} slots ({:.2f} ms each); BC1 cache {} hits, {} stored",
                     _encodeMicros.load() / 1000.0, statsEncoded, statsEncoded ? _encodeMicros.load() / 1000.0 / statsEncoded : 0.0,
                     statsHits, _bcStores.load());
        }
        // After the first plan's coarse tiles (the globe), and again every half minute while any are missing.
        if (!night && planned && std::chrono::steady_clock::now() >= nightRetry)
        {
            night = LoadNight();
            nightRetry = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        }
        // The zoom-6 window: when the camera's tile changes, else retried while some are missing.
        if (planned)
        {
            ViewState v;
            {
                std::lock_guard lock(_mutex);
                v = _view;
            }
            double mx, my;
            Mercator(v.latitude, v.longitude, mx, my);
            const int at[2] = {int(mx * (1 << NightFineLevel)), int(my * (1 << NightFineLevel))};
            const bool moved = at[0] != fineTile[0] || at[1] != fineTile[1];
            if (moved || (!fine && std::chrono::steady_clock::now() >= fineRetry))
            {
                fineTile[0] = at[0];
                fineTile[1] = at[1];
                fine = LoadNightFine(v.latitude, v.longitude);
                fineRetry = std::chrono::steady_clock::now() + std::chrono::seconds(30);
            }
        }
        ViewState view;
        {
            std::unique_lock lock(_mutex);
            _wake.wait_for(lock, std::chrono::milliseconds(250),
                           [&] { return _stop.load() || _view.version != planned || _landed; });
            if (_stop)
                return;
            _landed = false;
            view = _view;
        }
        if (!view.version)
            continue;
        const bool replanned = view.version != planned;
        planned = view.version;
        const bool photoNow = PhotoWanted();
        const bool photoFlipped = photoNow != photo;
        photo = photoNow;
        if (photoFlipped)
        {
            photoFlipAt = std::chrono::steady_clock::now();
            photoFlipArrivals = _tiles->Snapshot().arrivals;
            photoFlipOpen = true;
        }
        if (replanned || plan.empty() || photoFlipped)
        {
            plan = Plan(view);
            wanted = std::set<Key>(plan.begin(), plan.end());
            ++_useClock;
            for (const auto& key : plan)
                if (auto it = _slotOf.find(key); it != _slotOf.end())
                    _slotUse[size_t(it->second)] = _useClock;
        }
        // Two signals, and the difference is the whole point (FetchSignals): shutting down must abort a
        // transfer under way, the camera having moved must not. The view version changes every ~1 m of
        // movement at low altitude, and aborting on it threw every tile in flight away uncached, to be
        // downloaded from scratch on the next plan -- in a vehicle, forever.
        const auto stopping = [this] { return _stop.load(); };
        const auto superseded = [&] {
            std::lock_guard lock(_mutex);
            return _stop.load() || _view.version != planned;
        };
        // Level by level, coarse first, so a parent is in the atlas before its children are asked for.
        bool full = false;
        // A free slot, else the least recently wanted one that is not wanted now (its eviction queued). -1: none.
        const auto claimSlot = [&]() -> int
        {
            int slot = -1;
            for (int s = 0; s < TileSlots && slot < 0; ++s)
                if (std::get<0>(_slotKey[size_t(s)]) < 0)
                    slot = s;
            if (slot < 0)
            {
                uint64_t oldest = ~uint64_t(0);
                for (int s = 0; s < TileSlots; ++s)
                    if (!wanted.count(_slotKey[size_t(s)]) && _slotUse[size_t(s)] < oldest)
                        oldest = _slotUse[size_t(s)], slot = s;
                if (slot < 0)
                {
                    full = true;
                    return -1;
                }
                Op evict;
                evict.evict = true;
                evict.slot = slot;
                evict.key = _slotKey[size_t(slot)];
                _slotOf.erase(evict.key);
                std::lock_guard lock(_mutex);
                _ops.push_back(std::move(evict));
            }
            return slot;
        };
        const auto commit = [&](const Key& key, int slot, Op& op)
        {
            op.slot = slot;
            op.key = key;
            _slotKey[size_t(slot)] = key;
            _slotUse[size_t(slot)] = _useClock;
            _slotOf[key] = slot;
            std::lock_guard lock(_mutex);
            _ops.push_back(std::move(op));
        };
        // One ready tile into its slot. Called as tiles land (the drain callback below) and once more after
        // the level's fetch returns, so the slowest tile of a level no longer holds back the ones already in.
        const auto installReady = [&](const Key& key)
        {
            if (_slotOf.count(key))
                return; // already placed by an earlier drain or the BC cache
            const auto [z, x, y] = key;
            Op op;
            if (!OverIsland(z, x, y))
            {
                std::vector<uint8_t> tile;
                int size = 0;
                uint64_t hash = 0, length = 0;
                if (!_tiles->TakeTile(z, x, y, tile, size, hash, length))
                    return; // not here yet: the shader keeps showing the nearest loaded ancestor meanwhile
                const int slot = claimSlot();
                if (slot < 0)
                    return;
                EncodeSlot(tile, size, op);
                if (_bc && length > 0 && _bc->Store(z, x, y, hash, length, op.mips))
                {
                    ++_bcStores;
                    _bcAbsent.erase(key);
                }
                commit(key, slot, op);
                return;
            }
            // Islands are drawn into their tiles (ApplyIslands), so these never go through the BC cache.
            std::vector<uint8_t> tile;
            int size = 0;
            if (!_tiles->TakeTile(z, x, y, tile, size))
            {
                if (!_tiles->Failed(z, x, y))
                    return;
                // no provider tile over the island's sea: the island image over the sea's colour
                size = TileTexels;
                tile.assign(size_t(size) * size * 4, 0);
                for (size_t i = 0; i < tile.size(); i += 4)
                    std::memcpy(&tile[i], _islands.front().sea, 4);
            }
            ApplyIslands(z, x, y, tile, size);
            const int slot = claimSlot();
            if (slot < 0)
                return;
            EncodeSlot(tile, size, op);
            commit(key, slot, op);
        };
        // The download queue (EarthImageryTiles::Want): one pass places what is ready -- the BC cache's slots, then
        // the tiles that have landed -- and hands the rest of the plan, in plan order (coarse first, each level nearest
        // the lead point), to downloads that keep running across plans. Nothing here waits on the network, so a plan
        // superseded every few metres no longer tears the pool down.
        const bool queue = FetchQueue();
        if (queue)
        {
            for (size_t i = 0; i < plan.size() && !full; ++i)
            {
                const Key& key = plan[i];
                const auto [kz, kx, ky] = key;
                if (_slotOf.count(key))
                    continue;
                if (_bc && !_bcAbsent.count(key) && !OverIsland(kz, kx, ky))
                {
                    if (!_bc->Has(kz, kx, ky))
                        _bcAbsent.insert(key);
                    else if (Op op; FromDisk(*_tiles, _bc.get(), kz, kx, ky, op))
                    {
                        if (const int slot = claimSlot(); slot >= 0)
                            commit(key, slot, op);
                        continue;
                    }
                }
                installReady(key);
            }
            std::vector<std::tuple<int, int, int>> missing;
            for (const auto& key : plan)
            {
                const auto [kz, kx, ky] = key;
                if (!_slotOf.count(key) && !_tiles->Failed(kz, kx, ky))
                    missing.push_back(key);
            }
            if (missing != queued || !queuing)
            {
                queued = missing;
                queuing = true;
                _tiles->Want(std::move(missing), [this] {
                    {
                        std::lock_guard lock(_mutex);
                        _landed = true;
                    }
                    _wake.notify_all();
                });
            }
        }
        else if (queuing)
        {
            _tiles->Want({}, {}); // back to FetchTiles (POSEIDON_EARTH_FETCH_QUEUE=0 at run time): the queue idles
            queued.clear();
            queuing = false;
        }
        for (size_t begin = 0; !queue && begin < plan.size() && !full && !superseded();)
        {
            const int level = std::get<0>(plan[begin]);
            size_t end = begin;
            while (end < plan.size() && std::get<0>(plan[end]) == level)
                ++end;
            // The level's tiles already encoded on disk (EarthBcCache.hpp), straight into their slots: no fetch, no
            // decode, no encode. Only for the very source bytes a fetch would decode now, so nothing drawn changes.
            if (_bc)
                for (size_t i = begin; i < end && !full; ++i)
                {
                    const Key& key = plan[i];
                    const auto [kz, kx, ky] = key;
                    if (_slotOf.count(key) || _bcAbsent.count(key) || OverIsland(kz, kx, ky))
                        continue;
                    if (!_bc->Has(kz, kx, ky))
                    {
                        _bcAbsent.insert(key);
                        continue;
                    }
                    Op op;
                    if (!FromDisk(*_tiles, _bc.get(), kz, kx, ky, op))
                        continue;
                    if (const int slot = claimSlot(); slot >= 0)
                        commit(key, slot, op);
                }
            std::vector<std::tuple<int, int, int>> missing;
            for (size_t i = begin; i < end; ++i)
            {
                const auto [kz, kx, ky] = plan[i];
                if (!_slotOf.count(plan[i]) && (!_tiles->Failed(kz, kx, ky) || OverIsland(kz, kx, ky)))
                    missing.push_back(plan[i]);
            }
            // Runs on this thread between its own downloads, so each tile is bordered, BC1-encoded and
            // queued for the atlas the moment it lands. A tile that takes seconds (a retried handshake) now
            // delays only itself.
            const auto drainLevel = [&]
            {
                for (const auto& key : missing)
                {
                    if (full)
                        return;
                    installReady(key);
                }
            };
            if (!missing.empty())
                _tiles->FetchTiles(missing, FetchSignals{stopping, superseded}, true, drainLevel);
            drainLevel(); // whatever the pool finished after this thread's last pass
            begin = end;
        }
        // Every tile of the plan placed (or known to be missing at the provider): the main thread logs the load time
        // once the queue has drained into the atlas.
        if (!full && !superseded() &&
            std::all_of(plan.begin(), plan.end(), [&](const Key& k) {
                const auto [kz, kx, ky] = k;
                return _slotOf.count(k) || (_tiles->Failed(kz, kx, ky) && !OverIsland(kz, kx, ky));
            }))
        {
            _planDone = planned;
            // (the photograph switched on or off: how long its plan took to load, and its downloads -- a cold start's
            // imagery cost, measured inside one launch)
            if (photoFlipOpen)
            {
                photoFlipOpen = false;
                LOG_INFO(Graphics, "Earth tiles: plan loaded {:.2f} s after the photograph was {} ({} tiles, {} downloads)",
                         std::chrono::duration<double>(std::chrono::steady_clock::now() - photoFlipAt).count(),
                         photo ? "wanted" : "dropped", plan.size(), _tiles->Snapshot().arrivals - photoFlipArrivals);
            }
        }
    }
}

void EarthTileCache::Install()
{
    if (!Ready())
        return;
    // Finished tiles into the atlas: a BC1 slot is ~50 KB over its 3 levels, a budget of 24 a frame.
    constexpr int Budget = 24;
    int uploaded = 0;
    size_t queued = 0;
    {
        std::unique_lock lock(_mutex);
        while (!_ops.empty() && uploaded < Budget)
        {
            Op op = std::move(_ops.front());
            _ops.pop_front();
            lock.unlock();
            if (op.evict)
            {
                if (auto it = _installed.find(op.key); it != _installed.end() && it->second == op.slot)
                {
                    _installed.erase(it);
                    _installedAt.erase(op.key);
                }
            }
            else
            {
                const int sx = op.slot % SlotsPerRow, sy = op.slot / SlotsPerRow;
                for (int m = 0; m < Mips; ++m)
                {
                    const uint32_t s = uint32_t(SlotTexels >> m);
                    wgr_texture_update_region(WGR_OWNED(_renderer), _atlas, uint32_t(m), uint32_t(sx) * s, uint32_t(sy) * s, s, s,
                                              op.mips[m].data(), uint32_t(op.mips[m].size()));
                }
                if (std::get<0>(op.key) >= 0)
                {
                    _installed[op.key] = op.slot;
                    if (!_probeTag.empty())
                        _installedAt[op.key] = std::chrono::steady_clock::now();
                }
                else if (std::get<0>(op.key) == -3)
                {
                    _fineInstalled[op.slot - NightFineBase][0] = std::get<1>(op.key);
                    _fineInstalled[op.slot - NightFineBase][1] = std::get<2>(op.key);
                }
                ++uploaded;
            }
            _lookupDirty = true;
            lock.lock();
        }
        queued = _ops.size();
    }
    // The lookup table: each level's window round the camera and the slots of the tiles in it.
    int origins[Levels][2];
    for (int level = 0; level < Levels; ++level)
        WindowOrigin(level, _lastLatitude, _lastLongitude, origins[level][0], origins[level][1]);
    if (std::memcmp(origins, _origins, sizeof(origins)) != 0)
    {
        std::memcpy(_origins, origins, sizeof(origins));
        _lookupDirty = true;
    }
    if (_lookupDirty)
    {
        _lookupDirty = false;
        std::vector<uint8_t> table(size_t(LookupWidth) * LookupRows * 4, 0);
        const auto put = [&](int x, int row, uint32_t value, uint8_t alpha) {
            uint8_t* p = &table[(size_t(row) * LookupWidth + x) * 4];
            p[0] = uint8_t(value & 255);
            p[1] = uint8_t((value >> 8) & 255);
            p[2] = uint8_t((value >> 16) & 255);
            p[3] = alpha;
        };
        for (int level = 0; level < Levels; ++level)
        {
            put(0, level * LookupRowsPerLevel, uint32_t(_origins[level][0]), 255);
            put(1, level * LookupRowsPerLevel, uint32_t(_origins[level][1]), 255);
        }
        for (const auto& [key, slot] : _installed)
        {
            const auto [z, x, y] = key;
            if (z >= Levels)
                continue;
            const int n = 1 << z;
            const int dx = ((x - _origins[z][0]) % n + n) % n, dy = y - _origins[z][1];
            if (dx < Window && dy >= 0 && dy < Window)
                put(dx, z * LookupRowsPerLevel + 1 + dy, uint32_t(slot), 255);
        }
        for (int i = 0; i < NightTiles; ++i)
            if (_fineInstalled[i][0] >= 0)
            {
                uint8_t* p = &table[(size_t(NightFineRow + i / LookupWidth) * LookupWidth + i % LookupWidth) * 4];
                p[0] = uint8_t(_fineInstalled[i][0]);
                p[1] = uint8_t(_fineInstalled[i][1]);
                p[3] = 255;
            }
        wgr_texture_update(WGR_OWNED(_renderer), _lookup, table.data(), uint32_t(table.size()));
    }
    _stats.resident = unsigned(_installed.size());
    _stats.uploadedThisFrame = unsigned(uploaded);
    _stats.queued = unsigned(queued);
    // The first view's imagery load time: from the first View() until its whole plan is in the atlas.
    if (!_loadLogged && queued == 0 && _planDone.load() != 0 && _firstView != std::chrono::steady_clock::time_point{})
    {
        _loadLogged = true;
        LOG_INFO(Graphics,
                 "Earth tiles: first view loaded in {:.2f} s ({} tiles resident; EncodeSlot {:.0f} ms over {} slots, BC1 cache {} hits, {} stored; "
                 "{} downloads; photograph {})",
                 std::chrono::duration<double>(std::chrono::steady_clock::now() - _firstView).count(), _installed.size(),
                 _encodeMicros.load() / 1000.0, _encoded.load(), _bcHits.load(), _bcStores.load(),
                 _tiles ? _tiles->Snapshot().arrivals : 0, PhotoWanted() ? "wanted" : "not wanted (material ground, zoom 0..5 only)");
    }
    ProbeInstall();
}

// POSEIDON_EARTH_TILE_PROBE=<tag> (a measurement, off by default): every 0.25 s a probe is dropped at the point under
// the camera, and its delay is how long after that moment the tile the plan wants there at the finest level arrived
// in the atlas (negative: it was there before the camera). Fast flight with the motion lead should pull it down.
// Changing the tag (triSetEnv) closes the previous tag's tally, so one run can A/B several legs.
void EarthTileCache::ProbeView(double latitude, double longitude, double height, double pixelAngle)
{
    const char* v = std::getenv("POSEIDON_EARTH_TILE_PROBE");
    const std::string tag = v ? v : "";
    if (tag != _probeTag)
    {
        if (!_probeTag.empty())
            ProbeReport(true);
        _probeTag = tag;
        _probeArrivals = _tiles ? _tiles->Snapshot().arrivals : 0;
        _probeBegan = std::chrono::steady_clock::now();
        _probes.clear();
        _probeDelays.clear();
        _installedAt.clear();
        const auto now = std::chrono::steady_clock::now();
        for (const auto& entry : _installed)
            _installedAt[entry.first] = now - std::chrono::hours(1); // resident before the tally: long ready
        _probeLast = _probeLog = now;
    }
    if (_probeTag.empty() || !_tiles)
        return;
    const auto now = std::chrono::steady_clock::now();
    if (now - _probeLast < std::chrono::milliseconds(250))
        return;
    _probeLast = now;
    // only while moving: a camera standing still would bury the flight's probes under ready ones
    const double moved = std::hypot((latitude - _probeAt[0]) * 111000.0,
                                    (longitude - _probeAt[1]) * 111000.0 * std::cos(latitude * Pi / 180.0));
    if (moved < 20.0)
        return;
    _probeAt[0] = latitude;
    _probeAt[1] = longitude;
    // the finest level Plan wants under the camera: the last whose texel still spans a pixel at this height
    const int top = std::min(MaxZoom, _tiles->Source().maxZoom);
    int level = 3;
    for (int l = 4; l <= top; ++l)
        if (TexelMetres(l, latitude) / pixelAngle > height)
            level = l;
        else
            break;
    // the finest level and the five coarser ones: in fast flight the finest may never arrive at all, and the
    // levels just above it are where the order of the fetches shows
    for (int l = std::max(4, level - 5); l <= level; ++l)
        _probes.push_back({latitude, longitude, l, now});
}

void EarthTileCache::ProbeInstall()
{
    if (_probeTag.empty())
        return;
    const auto now = std::chrono::steady_clock::now();
    for (size_t i = 0; i < _probes.size();)
    {
        const Probe& p = _probes[i];
        double mx, my;
        Mercator(p.latitude, p.longitude, mx, my);
        const int n = 1 << p.level;
        const Key key{p.level, std::min(int(mx * n), n - 1), std::min(int(my * n), n - 1)};
        const auto it = _installedAt.find(key);
        double delay = 0;
        if (it != _installedAt.end())
            delay = std::max(std::chrono::duration<double>(it->second - p.at).count(), -10.0);
        else if (now - p.at > std::chrono::seconds(30))
            delay = 30.0; // censored: never arrived
        else
        {
            ++i;
            continue;
        }
        _probeDelays[p.level].push_back(delay);
        _probes[i] = _probes.back();
        _probes.pop_back();
    }
    if (now - _probeLog > std::chrono::seconds(5))
    {
        _probeLog = now;
        ProbeReport(false);
    }
}

void EarthTileCache::ProbeReport(bool final)
{
    // per level, finest first: how many probes, how many sharp on arrival, and the median / p75 lateness (30 s:
    // never arrived)
    std::string text;
    for (auto it = _probeDelays.rbegin(); it != _probeDelays.rend(); ++it)
    {
        std::vector<double> d = it->second;
        if (d.empty())
            continue;
        std::sort(d.begin(), d.end());
        const auto at = [&](double q) { return d[std::min(d.size() - 1, size_t(q * double(d.size() - 1) + 0.5))]; };
        const size_t ready = size_t(std::count_if(d.begin(), d.end(), [](double x) { return x <= 0.0; }));
        char part[160];
        std::snprintf(part, sizeof(part), " | z%d n=%zu sharp=%.0f%% median=%.2f p75=%.2f", it->first, d.size(),
                      100.0 * double(ready) / double(d.size()), at(0.5), at(0.75));
        text += part;
    }
    // and how many tiles the pool downloaded meanwhile: the queue's A/B (POSEIDON_EARTH_FETCH_QUEUE) is about this
    const uint64_t downloads = _tiles ? _tiles->Snapshot().arrivals - _probeArrivals : 0;
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - _probeBegan).count();
    if (!text.empty())
        LOG_INFO(Graphics, "Earth tile probe [{}]{}:{} | pending {} | downloads {} in {:.1f} s ({:.1f}/s, queue {})", _probeTag,
                 final ? " FINAL" : "", text, _probes.size(), downloads, seconds, seconds > 0 ? double(downloads) / seconds : 0.0,
                 FetchQueue() ? "on" : "off");
}
} // namespace Poseidon
