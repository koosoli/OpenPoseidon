// SPDX-License-Identifier: GPL-3.0-or-later
#include "EarthOcean.hpp"

#include <Poseidon/Foundation/Framework/Log.hpp>

#include <curl/curl.h>

#include <chrono>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <memory>

namespace Poseidon
{
namespace
{
// NOAA NCEI's OPeNDAP server, ETOPO 2022 60" surface elevation (public domain), every fifth sample from the third:
// the cell centres of a 5' grid. ~37 MB, under the server's 50 MB per-request limit.
constexpr const char* SourceUrl =
    "https://www.ngdc.noaa.gov/thredds/dodsC/global/ETOPO2022/60s/60s_surface_elev_netcdf/"
    "ETOPO_2022_v1_60s_N90W180_surface.nc.dods?z%5B2:5:10799%5D%5B2:5:21599%5D";

size_t Receive(char* data, size_t size, size_t count, void* destination)
{
    auto& out = *static_cast<std::ofstream*>(destination);
    out.write(data, std::streamsize(size * count));
    return out ? size * count : 0;
}

int Progress(void* stop, curl_off_t, curl_off_t, curl_off_t, curl_off_t)
{
    return static_cast<const std::atomic<bool>*>(stop)->load() ? 1 : 0;
}
} // namespace

bool EarthOcean::Switch()
{
    // POSEIDON_EARTH_COAST, when set, wins: triSetEnv may only set POSEIDON_EARTH_* names, so that is the A/B lane
    if (const char* v = std::getenv("POSEIDON_EARTH_COAST"); v && *v)
        return v[0] == '1';
    // on by default since 2026-11-21 (owner, after the A/B); WGR_EARTH_COAST=0 turns it off
    const char* v = std::getenv("WGR_EARTH_COAST");
    return !(v && v[0] == '0');
}

namespace
{
std::atomic<EarthOcean*> g_instance{nullptr};
}

EarthOcean* EarthOcean::Get()
{
    static std::unique_ptr<EarthOcean> instance = []() -> std::unique_ptr<EarthOcean>
    {
        const char* cache = std::getenv("POSEIDON_EARTH_CACHE");
        if (!cache || !*cache)
            return nullptr;
        return std::make_unique<EarthOcean>(std::filesystem::u8path(cache));
    }();
    g_instance = instance.get();
    return instance.get();
}

const EarthOcean* EarthOcean::Peek()
{
    const EarthOcean* o = g_instance.load();
    return o && o->Ready() ? o : nullptr;
}

EarthOcean::EarthOcean(std::filesystem::path cache) : _dir(std::move(cache) / "ocean")
{
    _thread = std::thread([this] { Load(); });
}

EarthOcean::~EarthOcean()
{
    _stop = true;
    if (_thread.joinable())
        _thread.join();
}

void EarthOcean::Load()
{
    const auto started = std::chrono::steady_clock::now();
    std::error_code ec;
    // POSEIDON_EARTH_OCEAN_FILE: a copy elsewhere (the same NCEI response).
    std::filesystem::path path = _dir / FileName;
    if (const char* v = std::getenv("POSEIDON_EARTH_OCEAN_FILE"); v && *v)
        path = std::filesystem::u8path(v);
    if (!std::filesystem::exists(path, ec))
    {
        // Once, into the cache: written to .part and renamed, so a cut download never becomes the file.
        std::filesystem::create_directories(path.parent_path(), ec);
        const auto part = path.string() + ".part";
        bool ok = false;
        for (int attempt = 0; attempt < 4 && !ok && !_stop; ++attempt)
        {
            std::ofstream out(part, std::ios::binary | std::ios::trunc);
            CURL* curl = curl_easy_init();
            if (!curl)
                break;
            curl_easy_setopt(curl, CURLOPT_URL, SourceUrl);
            curl_easy_setopt(curl, CURLOPT_USERAGENT, "OpenPoseidon-Earth/1");
            curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
            curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 10L);
            curl_easy_setopt(curl, CURLOPT_TIMEOUT, 600L);
            curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
            curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, Receive);
            curl_easy_setopt(curl, CURLOPT_WRITEDATA, &out);
            curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
            curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, Progress);
            curl_easy_setopt(curl, CURLOPT_XFERINFODATA, &_stop);
            const CURLcode result = curl_easy_perform(curl);
            long status = 0;
            curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
            curl_easy_cleanup(curl);
            out.close();
            ok = result == CURLE_OK && status == 200;
            if (!ok)
                LOG_WARN(Graphics, "Earth ocean: ETOPO 2022 download failed ({}, HTTP {}), attempt {}",
                         curl_easy_strerror(result), status, attempt + 1);
        }
        if (ok)
            std::filesystem::rename(part, path, ec);
        if (!ok || ec)
        {
            std::filesystem::remove(part, ec);
            _failed = true;
            LOG_WARN(Graphics, "Earth ocean: no ETOPO grid at {}; the coast falls back to the elevation pyramid alone",
                     path.string());
            return;
        }
    }
    std::vector<uint8_t> bytes;
    {
        std::ifstream input(path, std::ios::binary);
        bytes.assign(std::istreambuf_iterator<char>(input), {});
    }
    std::vector<float> elevation;
    if (!ParseDods(bytes, size_t(Width) * Height, elevation) || !Build(elevation))
    {
        _failed = true;
        LOG_WARN(Graphics, "Earth ocean: {} is not the expected 4320 x 2160 ETOPO grid", path.string());
        return;
    }
    size_t ocean = 0;
    for (const uint8_t o : _ocean)
        ocean += o;
    _ready = true;
    LOG_INFO(Graphics, "Earth ocean: ETOPO 2022 5' grid ready in {:.2f} s ({:.1f}% of cells ocean), from {}",
             std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count(),
             100.0 * double(ocean) / double(_ocean.size()), path.string());
}
} // namespace Poseidon
