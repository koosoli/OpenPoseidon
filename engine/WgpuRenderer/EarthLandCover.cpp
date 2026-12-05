// SPDX-License-Identifier: GPL-3.0-or-later
#include "EarthLandCover.hpp"
#include <Poseidon/World/Terrain/EarthTileStages.hpp>
#include "EarthImageryTiles.hpp" // EarthDownloadShare

#include <Poseidon/Foundation/Framework/Log.hpp>
#include <curl/curl.h>
#include <stb_image.h> // stbi_zlib_decode_buffer (implemented in Poseidon, Graphics/Textures/Image.cpp)

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <set>

namespace Poseidon
{
namespace
{
constexpr size_t MaxBlocks = 48; // decoded 1 MB blocks kept in memory
constexpr uint64_t HeaderBytes = 64 * 1024;

size_t Receive(char* data, size_t size, size_t count, void* destination)
{
    auto& bytes = *static_cast<std::vector<uint8_t>*>(destination);
    const size_t n = size * count;
    if (bytes.size() + n > 8u * 1024 * 1024)
        return 0;
    bytes.insert(bytes.end(), data, data + n);
    return n;
}
int Progress(void* cancelled, curl_off_t, curl_off_t, curl_off_t, curl_off_t)
{
    const auto& f = *static_cast<const std::function<bool()>*>(cancelled);
    return f && f() ? 1 : 0;
}
bool ReadFile(const std::filesystem::path& path, std::vector<uint8_t>& bytes)
{
    std::ifstream input(path, std::ios::binary);
    if (!input)
        return false;
    bytes.assign(std::istreambuf_iterator<char>(input), {});
    return !bytes.empty();
}
void WriteFile(const std::filesystem::path& path, const std::vector<uint8_t>& bytes)
{
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    const auto temporary = path.string() + ".part";
    {
        std::ofstream output(temporary, std::ios::binary | std::ios::trunc);
        output.write(reinterpret_cast<const char*>(bytes.data()), std::streamsize(bytes.size()));
    }
    std::filesystem::rename(temporary, path, ec);
    if (ec)
        std::filesystem::remove(temporary, ec);
}
std::string CellName(int lat0, int lon0)
{
    char name[96];
    std::snprintf(name, sizeof(name), "ESA_WorldCover_10m_2021_v200_%c%02d%c%03d_Map", lat0 < 0 ? 'S' : 'N', std::abs(lat0),
                  lon0 < 0 ? 'W' : 'E', std::abs(lon0));
    return name;
}

// The first IFD of a classic little-endian TIFF: what a tiled 8-bit deflate WorldCover file needs. False when the
// header bytes do not hold it all (the caller fetches more) or the file is not that layout.
struct Tiff
{
    int width = 0, height = 0, tileW = 0, tileH = 0, compression = 0, bits = 0, predictor = 1;
    double scale = 0, west = 0, north = 0;
    std::vector<uint64_t> offsets, sizes;
    // EARTH-COVER: the overviews that follow the full map in the cloud-optimised file (its next IFDs: 18000, 9000 ...
    // 562 pixels for a WorldCover cell), each the same tiled 8-bit deflate layout; their scale is the map's times
    // its width over theirs
    struct Overview
    {
        int width = 0, height = 0, tileW = 0, tileH = 0;
        std::vector<uint64_t> offsets, sizes;
    };
    std::vector<Overview> overviews;
};
bool ParseIfd(const std::vector<uint8_t>& b, uint64_t ifd, Tiff& t, uint64_t& next);
bool ParseTiff(const std::vector<uint8_t>& b, Tiff& t)
{
    if (b.size() < 8 || b[0] != 'I' || b[1] != 'I' || b[2] != 42 || b[3] != 0)
        return false;
    uint64_t next = 0;
    if (!ParseIfd(b, uint64_t(b[4] | b[5] << 8 | b[6] << 16 | uint32_t(b[7]) << 24), t, next))
        return false;
    // the overviews, as far as the header bytes hold them (a missing one only means the coarse reads use a finer one)
    for (int k = 0; k < 12 && next != 0 && next < b.size(); ++k)
    {
        Tiff o;
        uint64_t after = 0;
        if (!ParseIfd(b, next, o, after) || o.width <= 0 || o.width >= (t.overviews.empty() ? t.width : t.overviews.back().width) ||
            o.bits != 8 || o.compression != 8 || o.predictor != 1)
            break;
        t.overviews.push_back({o.width, o.height, o.tileW, o.tileH, std::move(o.offsets), std::move(o.sizes)});
        next = after;
    }
    return t.width > 0 && t.tileW > 0 && t.tileH > 0 && t.bits == 8 && t.compression == 8 && t.predictor == 1 && t.scale > 0 &&
           !t.offsets.empty() && t.offsets.size() == t.sizes.size();
}
bool ParseIfd(const std::vector<uint8_t>& b, uint64_t ifd, Tiff& t, uint64_t& next)
{
    const auto u16 = [&](uint64_t o) { return o + 2 <= b.size() ? uint32_t(b[o] | b[o + 1] << 8) : 0u; };
    const auto u32 = [&](uint64_t o) { return o + 4 <= b.size() ? uint32_t(b[o] | b[o + 1] << 8 | b[o + 2] << 16 | uint32_t(b[o + 3]) << 24) : 0u; };
    const auto f64 = [&](uint64_t o)
    {
        double d = 0;
        if (o + 8 <= b.size())
            std::memcpy(&d, &b[o], 8);
        return d;
    };
    next = 0;
    if (ifd + 2 > b.size())
        return false;
    const uint32_t count = u16(ifd);
    if (ifd + 2 + uint64_t(count) * 12 > b.size())
        return false;
    if (ifd + 2 + uint64_t(count) * 12 + 4 <= b.size())
        next = u32(ifd + 2 + uint64_t(count) * 12);
    for (uint32_t i = 0; i < count; ++i)
    {
        const uint64_t e = ifd + 2 + uint64_t(i) * 12;
        const uint32_t tag = u16(e), type = u16(e + 2), n = u32(e + 4);
        const uint32_t size = type == 3 ? 2 : type == 4 ? 4 : type == 12 ? 8 : 1;
        const uint64_t at = uint64_t(n) * size <= 4 ? e + 8 : u32(e + 8);
        if (at + uint64_t(n) * size > b.size())
            return false;
        const auto value = [&](uint32_t k) -> uint64_t { return type == 3 ? u16(at + k * 2) : u32(at + k * 4); };
        switch (tag)
        {
        case 256: t.width = int(value(0)); break;
        case 257: t.height = int(value(0)); break;
        case 258: t.bits = int(value(0)); break;
        case 259: t.compression = int(value(0)); break;
        case 317: t.predictor = int(value(0)); break;
        case 322: t.tileW = int(value(0)); break;
        case 323: t.tileH = int(value(0)); break;
        case 324: t.offsets.resize(n); for (uint32_t k = 0; k < n; ++k) t.offsets[k] = value(k); break;
        case 325: t.sizes.resize(n); for (uint32_t k = 0; k < n; ++k) t.sizes[k] = value(k); break;
        case 33550: t.scale = f64(at); break;
        case 33922: t.west = f64(at + 24); t.north = f64(at + 32); break;
        default: break;
        }
    }
    return t.width > 0 && t.tileW > 0 && t.tileH > 0 && !t.offsets.empty() && t.offsets.size() == t.sizes.size();
}
std::string BlockFile(int level, int tile)
{
    return level == 0 ? std::to_string(tile) + ".z" : "o" + std::to_string(level) + "_" + std::to_string(tile) + ".z";
}
} // namespace

EarthLandCover* EarthLandCover::Get()
{
    static std::unique_ptr<EarthLandCover> instance = []() -> std::unique_ptr<EarthLandCover>
    {
        const char* off = std::getenv("POSEIDON_EARTH_LANDCOVER");
        const char* cache = std::getenv("POSEIDON_EARTH_CACHE");
        if ((off && off[0] == '0') || !cache || !*cache)
            return nullptr;
        return std::make_unique<EarthLandCover>(std::filesystem::u8path(cache));
    }();
    return instance.get();
}

EarthLandCover::EarthLandCover(std::filesystem::path cache) : _dir(std::move(cache) / "landcover") {}

bool EarthLandCover::Fetch(const std::string& url, uint64_t first, uint64_t last, std::vector<uint8_t>& bytes, long& status,
                           const std::function<bool()>& cancelled)
{
    EarthTileStages::Scope scope(EarthTileStages::CoverNet); // WP-TILE-STAGES (the background thread's, mostly)
    for (int attempt = 0; attempt < 3; ++attempt)
    {
        bytes.clear();
        status = 0;
        CURL* curl = curl_easy_init();
        if (!curl)
            return false;
        const std::string range = std::to_string(first) + "-" + std::to_string(last);
        curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
        curl_easy_setopt(curl, CURLOPT_RANGE, range.c_str());
        curl_easy_setopt(curl, CURLOPT_USERAGENT, "OpenPoseidon-Earth/1");
        curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 5L);
        curl_easy_setopt(curl, CURLOPT_TIMEOUT, 30L);
        curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
        if (void* share = EarthDownloadShare())
            curl_easy_setopt(curl, CURLOPT_SHARE, static_cast<CURLSH*>(share));
        curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, Receive);
        curl_easy_setopt(curl, CURLOPT_WRITEDATA, &bytes);
        curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
        curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, Progress);
        curl_easy_setopt(curl, CURLOPT_XFERINFODATA, &cancelled);
        const CURLcode result = curl_easy_perform(curl);
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
        curl_easy_cleanup(curl);
        if (result == CURLE_OK && (status == 206 || status == 200))
            return true;
        if (status == 403 || status == 404 || (cancelled && cancelled()))
            return false;
    }
    return false;
}

// Disk only (under _mutex): what is cached. The network goes through Prefetch, outside the lock.
EarthLandCover::File& EarthLandCover::Open(int lat0, int lon0)
{
    File& file = _files[{lat0, lon0}];
    if (file.present || file.none)
        return file;
    const std::string name = CellName(lat0, lon0);
    std::error_code ec;
    if (std::filesystem::exists(_dir / (name + ".none"), ec))
    {
        file.none = true; // no land in this cell
        return file;
    }
    std::vector<uint8_t> header;
    Tiff tiff;
    if (!ReadFile(_dir / (name + ".header"), header) || !ParseTiff(header, tiff))
        return file; // not cached yet
    file.present = true;
    file.west = tiff.west;
    file.north = tiff.north;
    Level full;
    full.width = tiff.width;
    full.height = tiff.height;
    full.tileW = tiff.tileW;
    full.tileH = tiff.tileH;
    full.across = (tiff.width + tiff.tileW - 1) / tiff.tileW;
    full.step = tiff.scale;
    full.offsets = std::move(tiff.offsets);
    full.sizes = std::move(tiff.sizes);
    file.levels.push_back(std::move(full));
    for (auto& o : tiff.overviews)
    {
        Level l;
        l.width = o.width;
        l.height = o.height;
        l.tileW = o.tileW;
        l.tileH = o.tileH;
        l.across = (o.width + o.tileW - 1) / o.tileW;
        l.step = tiff.scale * double(tiff.width) / double(o.width);
        l.offsets = std::move(o.offsets);
        l.sizes = std::move(o.sizes);
        file.levels.push_back(std::move(l));
    }
    return file;
}

bool EarthLandCover::Load(File& file, int lat0, int lon0, int level, int tile)
{
    const Level& l = file.levels[size_t(level)];
    if (tile < 0 || size_t(tile) >= l.offsets.size() || l.sizes[size_t(tile)] == 0)
        return false;
    std::vector<uint8_t> packed;
    if (!ReadFile(_dir / CellName(lat0, lon0) / BlockFile(level, tile), packed) || packed.size() != l.sizes[size_t(tile)])
        return false;
    Block block(size_t(l.tileW) * l.tileH);
    const int n = stbi_zlib_decode_buffer(reinterpret_cast<char*>(block.data()), int(block.size()),
                                          reinterpret_cast<const char*>(packed.data()), int(packed.size()));
    if (n != int(block.size()))
        return false;
    if (_blocks.size() >= MaxBlocks)
        _blocks.erase(std::min_element(_blocks.begin(), _blocks.end(),
                                       [](const auto& a, const auto& b) { return a.second.second < b.second.second; }));
    _blocks[{lat0, lon0, level << 24 | tile}] = {std::move(block), ++_use};
    return true;
}

// The header and the block holding (latitude, longitude) onto disk, from the network, with no lock held. False when
// the network failed; the cell is then left alone for 30 s.
bool EarthLandCover::Prefetch(int lat0, int lon0, double latitude, double longitude, const std::function<bool()>& cancelled, int level)
{
    const auto key = std::make_pair(lat0, lon0);
    {
        std::lock_guard lock(_mutex);
        if (auto it = _retryAt.find(key); it != _retryAt.end() && std::chrono::steady_clock::now() < it->second)
            return false;
    }
    const auto failed = [&]
    {
        std::lock_guard lock(_mutex);
        _retryAt[key] = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        return false;
    };
    const std::string name = CellName(lat0, lon0);
    const std::string url = "https://esa-worldcover.s3.eu-central-1.amazonaws.com/v200/2021/map/" + name + ".tif";
    std::error_code ec;
    if (std::filesystem::exists(_dir / (name + ".none"), ec))
        return true;
    std::vector<uint8_t> header;
    Tiff tiff;
    if (!ReadFile(_dir / (name + ".header"), header) || !ParseTiff(header, tiff))
    {
        long status = 0;
        if (!Fetch(url, 0, HeaderBytes - 1, header, status, cancelled))
        {
            if (status == 403 || status == 404) // no file: no land in this cell (S3 answers 403 for a missing key)
            {
                WriteFile(_dir / (name + ".none"), {uint8_t('0')});
                return true;
            }
            return failed();
        }
        if (!ParseTiff(header, tiff))
        {
            LOG_WARN(Graphics, "Earth land cover: {} is not the expected tiled 8-bit deflate GeoTIFF", name);
            return failed();
        }
        WriteFile(_dir / (name + ".header"), header);
    }
    // the image this level reads (the full map, or an overview; the coarsest there is when asked for more)
    level = std::clamp(level, 0, int(tiff.overviews.size()));
    const Tiff::Overview* o = level ? &tiff.overviews[size_t(level - 1)] : nullptr;
    const int width = o ? o->width : tiff.width;
    const int height = o ? o->height : tiff.height;
    const int tileW = o ? o->tileW : tiff.tileW;
    const int tileH = o ? o->tileH : tiff.tileH;
    const auto& offsets = o ? o->offsets : tiff.offsets;
    const auto& sizes = o ? o->sizes : tiff.sizes;
    const double step = tiff.scale * double(tiff.width) / double(width);
    const int across = (width + tileW - 1) / tileW;
    const int px = std::clamp(int((longitude - tiff.west) / step), 0, width - 1);
    const int py = std::clamp(int((tiff.north - latitude) / step), 0, height - 1);
    const size_t tile = size_t(py / tileH) * size_t(across) + size_t(px / tileW);
    if (tile >= offsets.size() || sizes[tile] == 0)
        return true;
    const auto path = _dir / name / BlockFile(level, int(tile));
    if (const auto size = std::filesystem::file_size(path, ec); !ec && size == sizes[tile])
        return true;
    std::vector<uint8_t> packed;
    long status = 0;
    if (!Fetch(url, offsets[tile], offsets[tile] + sizes[tile] - 1, packed, status, cancelled) || packed.size() != sizes[tile])
        return failed();
    WriteFile(path, packed);
    return true;
}

// Under _mutex: the class from what is cached, or Unknown with `missing` set when it is not on disk yet.
EarthLandCover::Class EarthLandCover::Cached(int lat0, int lon0, double latitude, double longitude, bool& missing, int level)
{
    missing = false;
    File& file = Open(lat0, lon0);
    if (file.none)
        return Water; // no file: sea (a cell with no land)
    if (!file.present)
    {
        missing = true;
        return Unknown;
    }
    level = std::clamp(level, 0, int(file.levels.size()) - 1);
    const Level& l = file.levels[size_t(level)];
    const int px = std::clamp(int((longitude - file.west) / l.step), 0, l.width - 1);
    const int py = std::clamp(int((file.north - latitude) / l.step), 0, l.height - 1);
    const int tile = (py / l.tileH) * l.across + px / l.tileW;
    const auto key = std::make_tuple(lat0, lon0, level << 24 | tile);
    auto it = _blocks.find(key);
    if (it == _blocks.end())
    {
        if (!Load(file, lat0, lon0, level, tile))
        {
            missing = true;
            return Unknown;
        }
        it = _blocks.find(key);
    }
    it->second.second = ++_use;
    const uint8_t c = it->second.first[size_t(py % l.tileH) * l.tileW + px % l.tileW];
    return c == 0 ? Water : Class(c); // 0 is no-data: outside the land mask, i.e. the sea
}

namespace
{
bool Normalise(double latitude, double& longitude, int& lat0, int& lon0)
{
    if (!std::isfinite(latitude) || !std::isfinite(longitude) || latitude >= 84.0 || latitude < -60.0)
        return false; // WorldCover spans 84 N .. 60 S
    longitude = std::fmod(longitude + 540.0, 360.0) - 180.0;
    lat0 = int(std::floor(latitude / 3.0)) * 3;
    lon0 = int(std::floor(longitude / 3.0)) * 3;
    return true;
}
} // namespace

EarthLandCover::Class EarthLandCover::At(double latitude, double longitude, const std::function<bool()>& cancelled)
{
    int lat0, lon0;
    if (!Normalise(latitude, longitude, lat0, lon0))
        return Unknown;
    bool missing = false;
    {
        std::lock_guard lock(_mutex);
        const Class c = Cached(lat0, lon0, latitude, longitude, missing);
        if (!missing)
            return c;
    }
    if (!Prefetch(lat0, lon0, latitude, longitude, cancelled))
        return Unknown;
    std::lock_guard lock(_mutex);
    return Cached(lat0, lon0, latitude, longitude, missing);
}

EarthLandCover::Class EarthLandCover::Peek(double latitude, double longitude)
{
    int lat0, lon0;
    if (!Normalise(latitude, longitude, lat0, lon0))
        return Unknown;
    std::lock_guard lock(_mutex);
    bool missing = false;
    const Class c = Cached(lat0, lon0, latitude, longitude, missing);
    if (missing && _wanted.size() < 256)
    {
        Queue(latitude, longitude, 0);
        if (!_worker.joinable())
            _worker = std::thread([this] { Run(); });
        _wake.notify_one();
    }
    return c;
}

// fetched in the background; keyed to ~1 km at the full map (a patch queues a handful and not one per sample), twice
// that a level coarser
void EarthLandCover::Queue(double latitude, double longitude, int level)
{
    const double per = 100.0 / double(1 << std::clamp(level, 0, 10));
    _wanted[{int(std::floor(latitude * per)), int(std::floor(longitude * per)), level}] = {latitude, longitude, level};
}

bool EarthLandCover::PeekGrid(const std::vector<double>& lats, const std::vector<double>& lons, int level, std::vector<Class>& out)
{
    out.assign(lats.size() * lons.size(), Unknown);
    std::vector<double> wrapped(lons.size());
    std::vector<int> lon0s(lons.size());
    for (size_t i = 0; i < lons.size(); ++i)
    {
        wrapped[i] = std::fmod(lons[i] + 540.0, 360.0) - 180.0;
        lon0s[i] = int(std::floor(wrapped[i] / 3.0)) * 3;
    }
    bool complete = true, queued = false;
    std::set<std::tuple<int, int, int>> missingBlocks;
    for (size_t j = 0; j < lats.size(); ++j)
    {
        const double latitude = lats[j];
        if (!std::isfinite(latitude) || latitude >= 84.0 || latitude < -60.0)
            continue; // outside WorldCover: Unknown, nothing to wait for
        // the lock a row at a time: the main thread's PeekMany never waits for a whole grid
        std::lock_guard lock(_mutex);
        // the last cell and block read: most neighbouring samples share them (no map lookups)
        int cellLat = 1 << 30, cellLon = 1 << 30, blockKey = -1;
        File* file = nullptr;
        const Level* l = nullptr;
        const Block* block = nullptr;
        const int lat0 = int(std::floor(latitude / 3.0)) * 3;
        for (size_t i = 0; i < lons.size(); ++i)
        {
            const double longitude = wrapped[i];
            const int lon0 = lon0s[i];
            if (lat0 != cellLat || lon0 != cellLon)
            {
                cellLat = lat0;
                cellLon = lon0;
                file = &Open(lat0, lon0);
                l = file->present ? &file->levels[size_t(std::clamp(level, 0, int(file->levels.size()) - 1))] : nullptr;
                block = nullptr;
                blockKey = -1;
            }
            Class& c = out[j * lons.size() + i];
            if (file->none)
            {
                c = Water;
                continue;
            }
            if (!l)
            {
                complete = false;
                if (missingBlocks.insert({lat0, lon0, -1}).second && _wanted.size() < 256)
                    Queue(latitude, longitude, level), queued = true;
                continue;
            }
            const int px = std::clamp(int((longitude - file->west) / l->step), 0, l->width - 1);
            const int py = std::clamp(int((file->north - latitude) / l->step), 0, l->height - 1);
            const int tile = (py / l->tileH) * l->across + px / l->tileW;
            if (tile != blockKey)
            {
                blockKey = tile;
                block = nullptr;
                const int lv = int(l - file->levels.data());
                const auto key = std::make_tuple(lat0, lon0, lv << 24 | tile);
                auto it = _blocks.find(key);
                if (it == _blocks.end() && !missingBlocks.count(key))
                {
                    EarthTileStages::Scope scope(EarthTileStages::CoverBlocks); // WP-TILE-STAGES: the block off disk, inflated
                    if (Load(*file, lat0, lon0, lv, tile))
                        it = _blocks.find(key);
                }
                if (it != _blocks.end())
                {
                    it->second.second = ++_use;
                    block = &it->second.first;
                }
                else if (missingBlocks.insert(key).second && _wanted.size() < 256 &&
                         !(size_t(tile) < l->sizes.size() && l->sizes[size_t(tile)] == 0))
                    Queue(latitude, longitude, lv), queued = true;
            }
            if (!block)
            {
                // an empty block (size 0) is the sea; a block not on disk is missing
                if (size_t(tile) < l->sizes.size() && l->sizes[size_t(tile)] == 0)
                    c = Water;
                else
                    complete = false;
                continue;
            }
            const uint8_t v = (*block)[size_t(py % l->tileH) * l->tileW + px % l->tileW];
            c = v == 0 ? Water : Class(v);
        }
    }
    if (queued)
    {
        std::lock_guard lock(_mutex);
        if (!_worker.joinable())
            _worker = std::thread([this] { Run(); });
        _wake.notify_one();
    }
    return complete;
}

void EarthLandCover::PeekMany(const std::vector<std::pair<double, double>>& points, std::vector<Class>& out)
{
    out.assign(points.size(), Unknown);
    std::lock_guard lock(_mutex);
    bool queued = false;
    for (size_t i = 0; i < points.size(); ++i)
    {
        double latitude = points[i].first, longitude = points[i].second;
        int lat0, lon0;
        if (!Normalise(latitude, longitude, lat0, lon0))
            continue;
        bool missing = false;
        out[i] = Cached(lat0, lon0, latitude, longitude, missing);
        if (missing && _wanted.size() < 256)
        {
            Queue(latitude, longitude, 0);
            queued = true;
        }
    }
    if (queued)
    {
        if (!_worker.joinable())
            _worker = std::thread([this] { Run(); });
        _wake.notify_one();
    }
}

void EarthLandCover::Run()
{
    for (;;)
    {
        std::tuple<double, double, int> point;
        {
            std::unique_lock lock(_mutex);
            _wake.wait(lock, [&] { return _stop.load() || !_wanted.empty(); });
            if (_stop)
                return;
            point = _wanted.begin()->second;
            _wanted.erase(_wanted.begin());
        }
        int lat0, lon0;
        double longitude = std::get<1>(point);
        if (Normalise(std::get<0>(point), longitude, lat0, lon0))
            Prefetch(lat0, lon0, std::get<0>(point), longitude, [this] { return _stop.load(); }, std::get<2>(point));
    }
}

EarthLandCover::~EarthLandCover()
{
    {
        std::lock_guard lock(_mutex);
        _stop = true;
    }
    _wake.notify_all();
    if (_worker.joinable())
        _worker.join();
}
} // namespace Poseidon
