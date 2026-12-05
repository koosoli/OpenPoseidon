// SPDX-License-Identifier: GPL-3.0-or-later
// Portions ported from SmartImposter (c) 2026 SamG-Coder, MIT (src/globe/dem.rs, etopo.rs); see THIRD_PARTY_NOTICES.md
#include "EarthDem.hpp"
#include "EarthDemFormat.hpp"
#include "EarthImageryTiles.hpp" // EarthDownloadShare

#include <Poseidon/Foundation/Framework/Log.hpp>
#include <Poseidon/World/Terrain/EarthCredits.hpp>
#include <curl/curl.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <future>
#include <iterator>
#include <thread>

namespace Poseidon
{
struct EarthDem::BlockData
{
    int width = 0, height = 0;
    std::vector<int16_t> q; // half metres, row-major from the block's top-left
};
struct EarthDem::SourceInfo
{
    bool none = false; // no file for this cell (GLO-30: no land in it)
    EarthDemFormat::Tiff tiff;
};

namespace
{
using namespace EarthDemFormat;
constexpr double Pi = 3.14159265358979323846;
constexpr uint64_t HeaderBytes = 64 * 1024, LongHeaderBytes = 1024 * 1024;
constexpr size_t ResidentBytes = size_t(192) * 1024 * 1024;
constexpr int Workers = 6;
constexpr int EtopoPosts = 240;  // per degree
constexpr int EtopoFile = 3600;  // posts per file side (15 degrees)
constexpr const char* GloBucket = "https://copernicus-dem-30m.s3.amazonaws.com/";
constexpr const char* EtopoBase = "https://www.ngdc.noaa.gov/mgg/global/relief/ETOPO2022/data/15s/15s_surface_elev_gtif/";

// keys: bit 63 ETOPO, bits 56..59 level, 44..55 first source index, 32..43 second, 0..31 block
uint64_t GloKey(int level, int lat, int lon, int block)
{
    return uint64_t(level) << 56 | uint64_t(lat + 90) << 44 | uint64_t(lon + 180) << 32 | uint32_t(block);
}
uint64_t EtopoKey(int row, int column, int block)
{
    return uint64_t(1) << 63 | uint64_t(EarthDem::Etopo) << 56 | uint64_t(row) << 44 | uint64_t(column) << 32 | uint32_t(block);
}
int64_t SourceKey(bool etopo, int a, int b) { return (etopo ? int64_t(1) << 40 : 0) | int64_t(a + 128) << 16 | int64_t(b + 256); }

std::string GloName(int lat, int lon)
{
    char name[96];
    std::snprintf(name, sizeof(name), "Copernicus_DSM_COG_10_%c%02d_00_%c%03d_00_DEM", lat < 0 ? 'S' : 'N', std::abs(lat),
                  lon < 0 ? 'W' : 'E', std::abs(lon));
    return name;
}
std::string EtopoName(int row, int column)
{
    const int north = 90 - 15 * row, west = -180 + 15 * column;
    char name[96];
    std::snprintf(name, sizeof(name), "ETOPO_2022_v1_15s_%c%02d%c%03d_surface", north < 0 ? 'S' : 'N', std::abs(north),
                  west < 0 ? 'W' : 'E', std::abs(west));
    return name;
}
double WrapLongitude(double longitude)
{
    double l = std::fmod(longitude + 180.0, 360.0);
    if (l < 0)
        l += 360.0;
    return l - 180.0;
}
double Now()
{
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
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
    const auto temporary = path.string() + ".part" + std::to_string(std::hash<std::thread::id>{}(std::this_thread::get_id()) % 100000);
    {
        std::ofstream output(temporary, std::ios::binary | std::ios::trunc);
        output.write(reinterpret_cast<const char*>(bytes.data()), std::streamsize(bytes.size()));
        if (!output)
        {
            output.close();
            std::filesystem::remove(temporary, ec);
            return;
        }
    }
    std::filesystem::rename(temporary, path, ec);
    if (ec)
        std::filesystem::remove(temporary, ec);
}
size_t Receive(char* data, size_t size, size_t count, void* destination)
{
    auto& bytes = *static_cast<std::vector<uint8_t>*>(destination);
    const size_t n = size * count;
    if (bytes.size() + n > 16u * 1024 * 1024)
        return 0;
    bytes.insert(bytes.end(), data, data + n);
    return n;
}
int Progress(void* cancelled, curl_off_t, curl_off_t, curl_off_t, curl_off_t)
{
    const auto& f = *static_cast<const std::function<bool()>*>(cancelled);
    return f && f() ? 1 : 0;
}
} // namespace

EarthDem* EarthDem::Get()
{
    static std::unique_ptr<EarthDem> instance = []() -> std::unique_ptr<EarthDem>
    {
        const char* which = std::getenv("POSEIDON_EARTH_DEM");
        // default since 2026-11-21 (owner): GLO-30; POSEIDON_EARTH_DEM=terrarium keeps the old Terrarium-only ground
        if (which && std::string(which) == "terrarium")
            return nullptr;
        std::filesystem::path dir;
        if (const char* d = std::getenv("POSEIDON_EARTH_DEM_DIR"); d && *d)
            dir = std::filesystem::u8path(d);
        else if (const char* c = std::getenv("POSEIDON_EARTH_CACHE"); c && *c)
            dir = std::filesystem::u8path(c) / "dem";
        else
            return nullptr;
        LOG_INFO(Graphics, "Earth DEM: Copernicus GLO-30 + ETOPO 2022 15\" (range reads, compact blocks in {})", dir.string());
        EarthStreaming::Credits().Set("4 elevation", "Elevation: Copernicus DEM GLO-30 (c) DLR e.V. 2010-2014, (c) Airbus 2014-2018, "
                                                      "provided under COPERNICUS by the EU and ESA; ETOPO 2022 NOAA NCEI");
        return std::make_unique<EarthDem>(dir);
    }();
    return instance.get();
}

int EarthDem::LevelFor(double spacing)
{
    constexpr double Post = 30.87; // one arc-second of latitude
    if (!(spacing > 0) || spacing > 800.0)
        return -1; // coarser: Terrarium's own coarse zooms (ETOPO1-era sea, SRTM land), a few tiles where ETOPO 15" is dozens of blocks
    if (spacing >= 8 * Post * 1.5) // past the 8" overview: ETOPO 15" (463 m)
        return Etopo;
    int level = 0;
    while (level < 3 && Post * double(2 << level) <= spacing)
        ++level;
    return level;
}

double EarthDem::ZoomSpacing(int zoom, double latitude)
{
    return 156543.03392804097 * std::cos(std::clamp(latitude, -85.0, 85.0) * Pi / 180.0) / double(1 << zoom);
}

EarthDem::EarthDem(std::filesystem::path dir) : _dir(std::move(dir))
{
    std::error_code ec;
    std::filesystem::create_directories(_dir / "glo30", ec);
    std::filesystem::create_directories(_dir / "etopo15", ec);
}

EarthDem::~EarthDem() = default;

EarthDem::Stats EarthDem::Totals() const
{
    Stats s;
    s.requests = _requests.load();
    s.bytes = _bytes.load();
    s.blocks = _converted.load();
    s.diskLoads = _diskLoads.load();
    s.seconds = double(_micros.load()) * 1e-6;
    return s;
}

std::filesystem::path EarthDem::BlockFile(uint64_t key) const
{
    const int a = int((key >> 44) & 0xfff), b = int((key >> 32) & 0xfff), block = int(key & 0xffffffffu);
    if (key >> 63)
        return _dir / "etopo15" / EtopoName(a, b) / (std::to_string(block) + ".dem");
    const int level = int((key >> 56) & 0xf);
    return _dir / "glo30" / GloName(a - 90, b - 180) / ("L" + std::to_string(level) + "-" + std::to_string(block) + ".dem");
}

bool EarthDem::Fetch(const std::string& url, uint64_t first, uint64_t last, std::vector<uint8_t>& bytes, long& status,
                     const std::function<bool()>& cancelled)
{
    for (int attempt = 0; attempt < 4; ++attempt)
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
        curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 10L);
        curl_easy_setopt(curl, CURLOPT_TIMEOUT, 90L);
        curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
        if (void* share = EarthDownloadShare())
            curl_easy_setopt(curl, CURLOPT_SHARE, static_cast<CURLSH*>(share));
        curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, Receive);
        curl_easy_setopt(curl, CURLOPT_WRITEDATA, &bytes);
        curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
        curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, Progress);
        curl_easy_setopt(curl, CURLOPT_XFERINFODATA, &cancelled);
        const auto start = std::chrono::steady_clock::now();
        const CURLcode result = curl_easy_perform(curl);
        _micros += uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - start).count());
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
        curl_easy_cleanup(curl);
        ++_requests;
        _bytes += bytes.size();
        if (result == CURLE_OK && (status == 206 || status == 200))
            return true;
        if (status == 403 || status == 404 || (cancelled && cancelled()))
            return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(200 * (attempt + 1)));
    }
    return false;
}

std::shared_ptr<const EarthDem::SourceInfo> EarthDem::SourceFor(bool etopo, int a, int b, bool load)
{
    const int64_t key = SourceKey(etopo, a, b);
    {
        std::lock_guard lock(_mutex);
        if (auto it = _sources.find(key); it != _sources.end())
            return it->second;
    }
    if (!load)
        return nullptr;
    const auto folder = _dir / (etopo ? "etopo15" : "glo30");
    const std::string name = etopo ? EtopoName(a, b) : GloName(a, b);
    auto info = std::make_shared<SourceInfo>();
    std::error_code ec;
    std::vector<uint8_t> header;
    if (std::filesystem::exists(folder / (name + ".none"), ec))
        info->none = true;
    else if (!ReadFile(folder / (name + ".header"), header) ||
             ParseTiff(header.data(), header.size(), info->tiff) != Parse::Ok)
        return nullptr;
    std::lock_guard lock(_mutex);
    return _sources.emplace(key, std::move(info)).first->second;
}

bool EarthDem::EnsureSource(bool etopo, int a, int b, bool network, const std::function<bool()>& cancelled)
{
    if (SourceFor(etopo, a, b, true))
        return true;
    if (!network)
        return false;
    const int64_t key = SourceKey(etopo, a, b);
    {
        std::lock_guard lock(_mutex);
        if (auto it = _sourceRetry.find(key); it != _sourceRetry.end() && Now() < it->second)
            return false;
    }
    const auto folder = _dir / (etopo ? "etopo15" : "glo30");
    const std::string name = etopo ? EtopoName(a, b) : GloName(a, b);
    const std::string url = etopo ? EtopoBase + name + ".tif" : GloBucket + name + "/" + name + ".tif";
    const auto failed = [&](double seconds)
    {
        std::lock_guard lock(_mutex);
        _sourceRetry[key] = Now() + seconds;
        return false;
    };
    std::vector<uint8_t> header;
    long status = 0;
    auto info = std::make_shared<SourceInfo>();
    if (!Fetch(url, 0, HeaderBytes - 1, header, status, cancelled))
    {
        if (status == 403 || status == 404) // S3 answers 403 for a key that does not exist: no land in the cell
        {
            WriteFile(folder / (name + ".none"), {uint8_t('0')});
            info->none = true;
            std::lock_guard lock(_mutex);
            _sources.emplace(key, std::move(info));
            return true;
        }
        if (!(cancelled && cancelled()))
            LOG_WARN(Graphics, "Earth DEM: header of {} not fetched (HTTP {})", name, status);
        return failed(20.0);
    }
    Parse parse = ParseTiff(header.data(), header.size(), info->tiff);
    if (parse == Parse::NeedMore && Fetch(url, 0, LongHeaderBytes - 1, header, status, cancelled))
        parse = ParseTiff(header.data(), header.size(), info->tiff);
    if (parse != Parse::Ok)
    {
        LOG_WARN(Graphics, "Earth DEM: {} is not the expected tiled float32 GeoTIFF", name);
        return failed(600.0);
    }
    WriteFile(folder / (name + ".header"), header);
    std::lock_guard lock(_mutex);
    _sources.emplace(key, std::move(info));
    return true;
}

void EarthDem::Insert(uint64_t key, std::shared_ptr<const BlockData> block)
{
    std::lock_guard lock(_mutex);
    auto& slot = _blocks[key];
    if (slot.first)
        _resident -= slot.first->q.size() * 2;
    _resident += block->q.size() * 2;
    slot = {std::move(block), ++_use};
    while (_resident > ResidentBytes && _blocks.size() > 1)
    {
        auto oldest = _blocks.end();
        for (auto it = _blocks.begin(); it != _blocks.end(); ++it)
            if (it->first != key && (oldest == _blocks.end() || it->second.second < oldest->second.second))
                oldest = it;
        if (oldest == _blocks.end())
            break;
        _resident -= oldest->second.first->q.size() * 2;
        _blocks.erase(oldest); // a Sampler still holding it keeps it alive
    }
}

std::shared_ptr<const EarthDem::BlockData> EarthDem::BlockFor(uint64_t key)
{
    {
        // one disk load per block: samplers on other threads wanting it meanwhile wait for that one
        std::unique_lock lock(_mutex);
        for (;;)
        {
            if (auto it = _blocks.find(key); it != _blocks.end())
            {
                it->second.second = ++_use;
                return it->second.first;
            }
            if (!_loading.count(key))
                break;
            _done.wait_for(lock, std::chrono::milliseconds(50));
        }
        _loading.insert(key);
    }
    const auto finish = [&](std::shared_ptr<const BlockData> block)
    {
        if (block)
            Insert(key, block);
        {
            std::lock_guard lock(_mutex);
            _loading.erase(key);
        }
        _done.notify_all();
        return block;
    };
    std::vector<uint8_t> bytes;
    if (!ReadFile(BlockFile(key), bytes))
        return finish(nullptr);
    auto block = std::make_shared<BlockData>();
    if (!Decode(bytes.data(), bytes.size(), block->q, block->width, block->height))
        return finish(nullptr);
    ++_diskLoads;
    return finish(block);
}

// Each worker takes the next job: one range request, decoded, converted, written, kept.
bool EarthDem::Run(std::vector<Job>& jobs, const std::function<bool()>& cancelled)
{
    std::atomic<size_t> next{0};
    std::atomic<bool> ok{true};
    const auto worker = [&]
    {
        for (size_t i; (i = next.fetch_add(1)) < jobs.size();)
        {
            if (cancelled && cancelled())
            {
                ok = false;
                return;
            }
            const Job& job = jobs[i];
            std::vector<uint8_t> packed;
            long status = 0;
            if (!Fetch(job.url, job.offset, job.offset + job.size - 1, packed, status, cancelled) || packed.size() != job.size)
            {
                if (!(cancelled && cancelled()))
                    LOG_WARN(Graphics, "Earth DEM: block {} of {} not fetched (HTTP {}, {} of {} bytes)", job.key & 0xffffffffu,
                             job.url, status, packed.size(), job.size);
                ok = false;
                continue;
            }
            std::vector<float> values;
            if (!DecodeFloatBlock(packed.data(), packed.size(), job.tileW, job.tileH, job.predictor, values))
            {
                LOG_WARN(Graphics, "Earth DEM: a block of {} did not decode", job.url);
                ok = false;
                continue;
            }
            auto block = std::make_shared<BlockData>();
            block->width = job.tileW;
            block->height = job.tileH;
            block->q.resize(values.size());
            for (size_t k = 0; k < values.size(); ++k)
            {
                const float v = values[k];
                block->q[k] = (!std::isfinite(v) || v < -12000.0f || v > 9000.0f) ? NoData : ToHalfMetres(v);
            }
            WriteFile(job.file, Encode(block->q, block->width, block->height, job.latitude, job.longitude));
            ++_converted;
            Insert(job.key, std::move(block));
        }
    };
    std::vector<std::future<void>> pool;
    for (size_t w = 1; w < std::min<size_t>(Workers, jobs.size()); ++w)
        pool.push_back(std::async(std::launch::async, worker));
    worker();
    for (auto& f : pool)
        f.get();
    return ok;
}

void EarthDem::Collect(const std::vector<std::pair<double, double>>& points, int level, std::set<uint64_t>& keys,
                       std::set<std::pair<int, int>>& sources, bool headersKnown)
{
    std::shared_ptr<const SourceInfo> last;
    std::pair<int, int> lastKey{INT32_MIN, 0};
    const auto add = [&](int a, int b, int row, int column)
    {
        sources.insert({a, b});
        if (!headersKnown)
            return;
        if (lastKey != std::make_pair(a, b))
        {
            lastKey = {a, b};
            last = SourceFor(level == Etopo, a, b, true);
        }
        if (!last || last->none)
            return;
        const size_t image = level == Etopo ? 0 : size_t(level);
        if (image >= last->tiff.images.size())
            return;
        const auto& img = last->tiff.images[image];
        row = std::clamp(row, 0, img.height - 1);
        column = std::clamp(column, 0, img.width - 1);
        const int block = (row / img.tileH) * img.Across() + column / img.tileW;
        keys.insert(level == Etopo ? EtopoKey(a, b, block) : GloKey(level, a, b, block));
    };
    for (const auto& [latitude, lon] : points)
    {
        const double longitude = WrapLongitude(lon);
        if (level == Etopo)
        {
            const double fy = (90.0 - latitude) * EtopoPosts - 0.5, fx = (longitude + 180.0) * EtopoPosts - 0.5;
            const int r0 = int(std::floor(fy)), c0 = int(std::floor(fx));
            for (const int r : {r0 - 1, r0 + 2})
                for (const int c : {c0 - 1, c0 + 2})
                {
                    const int rr = std::clamp(r, 0, 180 * EtopoPosts - 1);
                    const int cc = ((c % (360 * EtopoPosts)) + 360 * EtopoPosts) % (360 * EtopoPosts);
                    add(rr / EtopoFile, cc / EtopoFile, rr % EtopoFile, cc % EtopoFile);
                }
            continue;
        }
        const int f = 1 << level, rows = 3600 / f;
        const double fy = (90.0 + 0.5 / 3600.0 - latitude) * 3600.0 / f - 0.5;
        const int r0 = int(std::floor(fy));
        for (const int r : {r0 - 1, r0 + 2})
        {
            const int rr = std::clamp(r, 0, 180 * rows - 1);
            const int tileLat = 89 - rr / rows;
            const int w = Glo30Columns(tileLat), cols = w / f;
            const double fx = (longitude + 180.0 + 0.5 / w) * w / f - 0.5;
            const int c0 = int(std::floor(fx));
            for (const int c : {c0 - 1, c0 + 2})
            {
                const int cc = ((c % (360 * cols)) + 360 * cols) % (360 * cols);
                add(tileLat, cc / cols - 180, rr % rows, cc % cols);
            }
        }
    }
}

bool EarthDem::Prepare(const std::vector<std::pair<double, double>>& points, int level, bool network,
                       const std::function<bool()>& cancelled)
{
    if (points.empty() || level < 0 || level > Etopo)
        return true;
    const bool etopo = level == Etopo;
    std::set<uint64_t> keys;
    std::set<std::pair<int, int>> sources;
    Collect(points, level, keys, sources, false);
    bool ok = true;
    {
        // the headers, several at a time
        std::vector<std::pair<int, int>> list(sources.begin(), sources.end());
        std::atomic<size_t> next{0};
        std::atomic<bool> all{true};
        const auto worker = [&]
        {
            for (size_t i; (i = next.fetch_add(1)) < list.size();)
                if (!EnsureSource(etopo, list[i].first, list[i].second, network, cancelled))
                    all = false;
        };
        std::vector<std::future<void>> pool;
        for (size_t w = 1; w < std::min<size_t>(Workers, list.size()); ++w)
            pool.push_back(std::async(std::launch::async, worker));
        worker();
        for (auto& f : pool)
            f.get();
        ok = all;
    }
    sources.clear();
    Collect(points, level, keys, sources, true);
    // the blocks: in memory, on disk, being fetched by another caller, or fetched here
    std::vector<Job> jobs;
    std::vector<uint64_t> waiting;
    for (const uint64_t key : keys)
    {
        {
            std::lock_guard lock(_mutex);
            if (_blocks.count(key))
                continue;
        }
        std::error_code ec;
        if (std::filesystem::file_size(BlockFile(key), ec) > 24 && !ec)
            continue;
        if (!network)
        {
            ok = false;
            continue;
        }
        const int a = int((key >> 44) & 0xfff), b = int((key >> 32) & 0xfff), block = int(key & 0xffffffffu);
        const int sa = etopo ? a : a - 90, sb = etopo ? b : b - 180;
        const auto source = SourceFor(etopo, sa, sb, false);
        if (!source || source->none)
            continue;
        const auto& img = source->tiff.images[etopo ? 0 : size_t(level)];
        if (size_t(block) >= img.offsets.size() || img.sizes[size_t(block)] == 0)
            continue;
        {
            std::lock_guard lock(_mutex);
            if (!_inFlight.insert(key).second)
            {
                waiting.push_back(key);
                continue;
            }
        }
        const std::string name = etopo ? EtopoName(sa, sb) : GloName(sa, sb);
        Job job;
        job.key = key;
        job.url = etopo ? EtopoBase + name + ".tif" : GloBucket + name + "/" + name + ".tif";
        job.offset = img.offsets[size_t(block)];
        job.size = img.sizes[size_t(block)];
        job.file = BlockFile(key);
        job.tileW = img.tileW;
        job.tileH = img.tileH;
        job.predictor = img.predictor;
        job.latitude = etopo ? 90 - 15 * sa : sa;
        job.longitude = etopo ? -180 + 15 * sb : sb;
        jobs.push_back(std::move(job));
    }
    if (!jobs.empty())
    {
        const auto start = std::chrono::steady_clock::now();
        const uint64_t bytes = _bytes.load();
        ok = Run(jobs, cancelled) && ok;
        {
            std::lock_guard lock(_mutex);
            for (const auto& job : jobs)
                _inFlight.erase(job.key);
        }
        _done.notify_all();
        LOG_INFO(Graphics, "Earth DEM: {} {} blocks at level {} ({:.1f} MB) in {:.2f} s", jobs.size(), etopo ? "ETOPO" : "GLO-30",
                 level, double(_bytes.load() - bytes) / 1048576.0,
                 std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count());
    }
    if (!waiting.empty())
    {
        std::unique_lock lock(_mutex);
        for (const uint64_t key : waiting)
            while (_inFlight.count(key) && !(cancelled && cancelled()))
                _done.wait_for(lock, std::chrono::milliseconds(250));
    }
    if (!etopo)
    {
        // the depth under GLO-30's sea: ETOPO for the points that need it
        Sampler sampler(*this);
        std::vector<std::pair<double, double>> sea;
        for (const auto& [latitude, longitude] : points)
        {
            float h;
            bool fill, needsSea = false;
            if (sampler.Height(latitude, longitude, level, h, fill, &needsSea) == Result::Missing && needsSea)
                sea.push_back({latitude, longitude});
        }
        if (!sea.empty())
            ok = Prepare(sea, Etopo, network, cancelled) && ok;
    }
    return ok;
}

// ---- Sampler ----

const EarthDem::SourceInfo* EarthDem::Sampler::Source(bool etopo, int a, int b)
{
    const int64_t key = SourceKey(etopo, a, b);
    for (const auto& c : _sources)
        if (c.key == key)
            return c.source.get();
    auto source = _dem.SourceFor(etopo, a, b, true);
    if (!source)
        return nullptr;
    auto& slot = _sources[_nextSource];
    _nextSource = (_nextSource + 1) % 8;
    slot.key = key;
    slot.source = std::move(source);
    return slot.source.get();
}

const EarthDem::BlockData* EarthDem::Sampler::Block(uint64_t key, Result& result)
{
    for (const auto& c : _blocks)
        if (c.key == key)
            return c.block.get();
    auto block = _dem.BlockFor(key);
    if (!block)
    {
        result = Result::Missing;
        return nullptr;
    }
    auto& slot = _blocks[_nextBlock];
    _nextBlock = (_nextBlock + 1) % 8;
    slot.key = key;
    slot.block = std::move(block);
    return slot.block.get();
}

EarthDem::Result EarthDem::Sampler::GloNode(int tileLat, int tileLon, int level, int row, int column, int16_t& value, bool& noTile)
{
    noTile = false;
    const SourceInfo* source = Source(false, tileLat, tileLon);
    if (!source)
        return Result::Missing;
    if (source->none)
    {
        noTile = true;
        value = 0;
        return Result::Ok;
    }
    if (size_t(level) >= source->tiff.images.size())
        return Result::NoData;
    const auto& img = source->tiff.images[size_t(level)];
    row = std::clamp(row, 0, img.height - 1);
    column = std::clamp(column, 0, img.width - 1);
    Result result = Result::Ok;
    const BlockData* block = Block(GloKey(level, tileLat, tileLon, (row / img.tileH) * img.Across() + column / img.tileW), result);
    if (!block)
        return result;
    value = block->q[size_t(row % img.tileH) * block->width + column % img.tileW];
    return value == NoData ? Result::NoData : Result::Ok;
}

EarthDem::Result EarthDem::Sampler::EtopoNode(int row, int column, int16_t& value)
{
    const SourceInfo* source = Source(true, row / EtopoFile, column / EtopoFile);
    if (!source)
        return Result::Missing;
    if (source->none || source->tiff.images.empty())
        return Result::NoData;
    const auto& img = source->tiff.images[0];
    const int j = std::clamp(row % EtopoFile, 0, img.height - 1), i = std::clamp(column % EtopoFile, 0, img.width - 1);
    Result result = Result::Ok;
    const BlockData* block = Block(EtopoKey(row / EtopoFile, column / EtopoFile, (j / img.tileH) * img.Across() + i / img.tileW), result);
    if (!block)
        return result;
    value = block->q[size_t(j % img.tileH) * block->width + i % img.tileW];
    return value == NoData ? Result::NoData : Result::Ok;
}

EarthDem::Result EarthDem::Sampler::Etopo15(double latitude, double longitude, float& height)
{
    longitude = WrapLongitude(longitude);
    const double fy = (90.0 - latitude) * EtopoPosts - 0.5, fx = (longitude + 180.0) * EtopoPosts - 0.5;
    const double y0 = std::floor(fy), x0 = std::floor(fx);
    const float ty = float(fy - y0), tx = float(fx - x0);
    float rows[4];
    for (int dy = -1; dy <= 2; ++dy)
    {
        const int r = std::clamp(int(y0) + dy, 0, 180 * EtopoPosts - 1);
        float p[4];
        for (int dx = -1; dx <= 2; ++dx)
        {
            const int c = ((int(x0) + dx) % (360 * EtopoPosts) + 360 * EtopoPosts) % (360 * EtopoPosts);
            int16_t v;
            const Result result = EtopoNode(r, c, v);
            if (result != Result::Ok)
                return result;
            p[dx + 1] = FromHalfMetres(v);
        }
        rows[dy + 1] = CatmullRom(p[0], p[1], p[2], p[3], tx);
    }
    height = CatmullRom(rows[0], rows[1], rows[2], rows[3], ty);
    return Result::Ok;
}

EarthDem::Result EarthDem::Sampler::Glo(double latitude, double longitude, int level, float& height, bool& fill, bool* needsSea)
{
    longitude = WrapLongitude(longitude);
    const int f = 1 << level, rows = 3600 / f;
    const double fy = (90.0 + 0.5 / 3600.0 - latitude) * 3600.0 / f - 0.5;
    const double y0 = std::floor(fy);
    const float ty = float(fy - y0);
    float line[4];
    int noTiles = 0;
    bool innerZero = true;
    for (int dy = -1; dy <= 2; ++dy)
    {
        // each row at its own tile's column spacing, so tiles of different widths (above 50 degrees) join
        const int r = std::clamp(int(y0) + dy, 0, 180 * rows - 1);
        const int tileLat = 89 - r / rows;
        const int w = Glo30Columns(tileLat), cols = w / f;
        const double fx = (longitude + 180.0 + 0.5 / w) * w / f - 0.5;
        const double x0 = std::floor(fx);
        const float tx = float(fx - x0);
        float p[4];
        int16_t v[4];
        const int first = ((int(x0) - 1) % (360 * cols) + 360 * cols) % (360 * cols);
        bool done = false;
        if (first % cols + 3 < cols)
        {
            // the usual case: the row's four posts in one tile and one block, one lookup
            const SourceInfo* source = Source(false, tileLat, first / cols - 180);
            if (!source)
                return Result::Missing;
            if (!source->none && size_t(level) < source->tiff.images.size())
            {
                const auto& img = source->tiff.images[size_t(level)];
                const int row = std::min(r % rows, img.height - 1), i0 = first % cols;
                if (i0 / img.tileW == (i0 + 3) / img.tileW && i0 + 3 < img.width)
                {
                    Result result = Result::Ok;
                    const BlockData* block =
                        Block(GloKey(level, tileLat, first / cols - 180, (row / img.tileH) * img.Across() + i0 / img.tileW), result);
                    if (!block)
                        return result;
                    const int16_t* at = &block->q[size_t(row % img.tileH) * block->width + i0 % img.tileW];
                    for (int k = 0; k < 4; ++k)
                        if ((v[k] = at[k]) == NoData)
                            return Result::NoData;
                    done = true;
                }
            }
        }
        if (!done)
            for (int dx = -1; dx <= 2; ++dx)
            {
                const int c = ((int(x0) + dx) % (360 * cols) + 360 * cols) % (360 * cols);
                bool noTile = false;
                const Result result = GloNode(tileLat, c / cols - 180, level, r % rows, c % cols, v[dx + 1], noTile);
                if (result != Result::Ok)
                    return result;
                noTiles += noTile;
            }
        for (int dx = -1; dx <= 2; ++dx)
        {
            if ((dy == 0 || dy == 1) && (dx == 0 || dx == 1) && v[dx + 1] != 0)
                innerZero = false;
            p[dx + 1] = FromHalfMetres(v[dx + 1]);
        }
        line[dy + 1] = CatmullRom(p[0], p[1], p[2], p[3], tx);
    }
    fill = false;
    if (!innerZero)
    {
        height = CatmullRom(line[0], line[1], line[2], line[3], ty);
        return Result::Ok;
    }
    // GLO-30's sea (0 m), or a cell it publishes no file for: ETOPO 2022's depth
    float depth;
    const Result sea = Etopo15(latitude, longitude, depth);
    if (sea != Result::Ok)
    {
        if (needsSea)
            *needsSea = sea == Result::Missing;
        return sea;
    }
    if (noTiles == 16 && depth >= 0.0f)
        return Result::NoData; // land GLO-30 does not publish: the caller's own source
    height = std::min(depth, -0.5f);
    fill = true;
    return Result::Ok;
}

EarthDem::Result EarthDem::Sampler::Height(double latitude, double longitude, int level, float& height, bool& fill, bool* needsSea)
{
    fill = false;
    if (needsSea)
        *needsSea = false;
    if (!std::isfinite(latitude) || !std::isfinite(longitude) || std::abs(latitude) > 90.0 || level < 0 || level > Etopo)
        return Result::NoData;
    if (level == Etopo)
        return Etopo15(latitude, longitude, height);
    return Glo(latitude, longitude, level, height, fill, needsSea);
}
} // namespace Poseidon
