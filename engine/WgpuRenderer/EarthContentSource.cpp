// Portions ported from SmartImposter (c) 2026 SamG-Coder, MIT; see THIRD_PARTY_NOTICES.md
#include "EarthContentSource.hpp"
#include "EarthVectorTiles.hpp"
#include <cjson/cJSON.h>
#include <curl/curl.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

namespace Poseidon
{
namespace
{
std::mutex transfers;
std::map<std::string, std::chrono::steady_clock::time_point> failures;
bool Kind(const char* kind)
{
    return kind && (std::string(kind) == "features" || std::string(kind) == "buildings");
}
bool Cancelled(const std::function<bool()>& check)
{
    return check && check();
}
size_t Receive(char* data, size_t size, size_t count, void* target)
{
    auto& bytes = *static_cast<std::string*>(target);
    if (size && count > (EarthContentSource::MaxBytes - bytes.size()) / size)
        return 0;
    try
    {
        bytes.append(data, size * count);
    }
    catch (...)
    {
        return 0;
    }
    return size * count;
}
int Progress(void* context, curl_off_t, curl_off_t, curl_off_t, curl_off_t)
{
    return Cancelled(*static_cast<const std::function<bool()>*>(context)) ? 1 : 0;
}
bool SafeUrl(const std::string& url, bool test)
{
    std::unique_ptr<CURLU, decltype(&curl_url_cleanup)> parsed(curl_url(), curl_url_cleanup);
    if (!parsed || curl_url_set(parsed.get(), CURLUPART_URL, url.c_str(), 0) != CURLUE_OK)
        return false;
    auto part = [&](CURLUPart p)
    {
        char* raw = nullptr;
        std::string result;
        if (curl_url_get(parsed.get(), p, &raw, 0) == CURLUE_OK)
            result = raw;
        curl_free(raw);
        return result;
    };
    const auto scheme = part(CURLUPART_SCHEME), host = part(CURLUPART_HOST);
    return part(CURLUPART_USER).empty() && part(CURLUPART_PASSWORD).empty() && part(CURLUPART_FRAGMENT).empty() &&
           (scheme == "https" || (test && scheme == "http" && (host == "127.0.0.1" || host == "[::1]")));
}
void Replace(std::string& text, const char* token, const std::string& value)
{
    size_t at = 0;
    while ((at = text.find(token, at)) != std::string::npos)
    {
        text.replace(at, std::string(token).size(), value);
        at += value.size();
    }
}
// Only generated streaming files participate in the 128-cell / 256-MiB budget.
// Hand-prepared cells in cache/features and cache/buildings are never evicted.
bool MakeRoom(const std::filesystem::path& root, size_t incoming)
{
    struct File
    {
        std::filesystem::path path;
        uintmax_t bytes;
        std::filesystem::file_time_type time;
    };
    std::vector<File> files;
    uintmax_t total = incoming;
    std::error_code ec;
    for (const auto* kind : {"features", "buildings"})
    {
        const auto dir = root / kind;
        if (!std::filesystem::exists(dir, ec))
            continue;
        if (std::filesystem::is_symlink(dir, ec))
            return false;
        for (const auto& entry : std::filesystem::directory_iterator(dir))
            if (!entry.is_symlink() && entry.is_regular_file())
            {
                // A completed write always renames under transfers. Any old
                // partial here is from an interrupted process, never an active writer.
                if (entry.path().extension() == ".partial")
                {
                    if (!std::filesystem::remove(entry.path(), ec))
                        return false;
                    continue;
                }
                if (entry.path().extension() != ".json")
                    continue;
                files.push_back({entry.path(), entry.file_size(), entry.last_write_time()});
                total += files.back().bytes;
            }
    }
    std::sort(files.begin(), files.end(), [](const auto& a, const auto& b) { return a.time < b.time; });
    size_t remaining = files.size();
    for (const auto& file : files)
    {
        if (remaining < 128 && total <= 256 * 1024 * 1024)
            break;
        if (std::filesystem::remove(file.path, ec))
        {
            --remaining;
            total -= file.bytes;
        }
    }
    return remaining < 128 && total <= 256 * 1024 * 1024;
}
} // namespace
EarthContentSource::EarthContentSource(std::string urlTemplate, bool loopbackTest, int vector)
    : _loopbackTest(loopbackTest), _vector(vector < 0 ? EarthVectorTiles::Enabled() : vector != 0)
{
    static std::once_flag init;
    std::call_once(init, [] { curl_global_init(CURL_GLOBAL_DEFAULT); });
    if (urlTemplate.empty())
        if (const auto* value = std::getenv("POSEIDON_EARTH_CONTENT_URL"))
            urlTemplate = value;
    if (urlTemplate.empty())
        if (const auto* roads = std::getenv("POSEIDON_EARTH_CONTENT_OVERPASS_MAIN");
            roads && *roads && std::string(roads).size() < 512 && SafeUrl(roads, loopbackTest))
            _mainRoads = roads;
    if (urlTemplate.empty() && _mainRoads.empty())
        if (const auto* overpass = std::getenv("POSEIDON_EARTH_CONTENT_OVERPASS");
            overpass && *overpass && std::string(overpass).size() < 512 && SafeUrl(overpass, loopbackTest))
            _overpass = overpass;
    if (urlTemplate.size() > 2048 || urlTemplate.find("{kind}") == std::string::npos ||
        urlTemplate.find("{lat}") == std::string::npos || urlTemplate.find("{lon}") == std::string::npos)
        return;
    auto example = urlTemplate;
    Replace(example, "{kind}", "features");
    Replace(example, "{lat}", "0");
    Replace(example, "{lon}", "0");
    if (SafeUrl(example, loopbackTest))
        _url = std::move(urlTemplate);
}
std::filesystem::path EarthContentSource::StreamPath(const std::filesystem::path& cache, const char* kind, int lat,
                                                     int lon)
{
    if (!Kind(kind))
        return {};
    return cache / "content-stream" / kind / (std::to_string(lat) + "_" + std::to_string(lon) + ".json");
}
std::string EarthContentSource::OverpassQuery(const char* kind, int lat, int lon)
{
    // The same selectors as scripts/Prepare-EarthCell.ps1 and Prepare-EarthFeatures.ps1, for one cell.
    char bounds[128];
    std::snprintf(bounds, sizeof(bounds), "(%.8f,%.8f,%.8f,%.8f)", lat * .02, lon * .02, (lat + 1) * .02,
                  (lon + 1) * .02);
    if (std::string(kind) == "buildings")
        return std::string("[out:json][timeout:25][maxsize:33554432];way[\"building\"]") + bounds +
               ";out tags geom 2000;";
    std::string query = "[out:json][timeout:25][maxsize:33554432];(";
    for (const char* selector : {"way[\"highway\"]", "way[\"waterway\"]", "way[\"natural\"~\"^(water|wood)$\"]",
                                 "way[\"landuse\"~\"^(forest|reservoir)$\"]", "node[\"traffic_sign\"]",
                                 "node[\"highway\"~\"^(stop|give_way)$\"]"})
        query += std::string(selector) + bounds + ";";
    return query + ");out tags geom 6000;";
}
bool EarthContentSource::ValidCell(const std::string& bytes, const char* kind)
{
    if (!Kind(kind) || bytes.empty() || bytes.size() > MaxBytes || bytes.find('\0') != std::string::npos)
        return false;
    const char* end = nullptr;
    std::unique_ptr<cJSON, decltype(&cJSON_Delete)> json(
        cJSON_ParseWithLengthOpts(bytes.c_str(), bytes.size() + 1, &end, 1), cJSON_Delete);
    if (!json || cJSON_GetObjectItemCaseSensitive(json.get(), "remark"))
        return false;
    const auto* elements = cJSON_GetObjectItemCaseSensitive(json.get(), "elements");
    return cJSON_IsArray(elements) && cJSON_GetArraySize(elements) <= (std::string(kind) == "buildings" ? 2000 : 6000);
}
namespace
{
// Overpass, when the player has the main public server (overpass-api.de) (after SmartImposter's roads.rs, MIT, commit
// 2b13206): it is often at capacity for a moment and says so at once, but it answers; the public mirrors are asked
// now and then -- attempts 3 and 6 of every six -- and given up on quickly, as they are often down altogether.
// A refused request no longer waits out the main server's whole retry budget before anything else is tried.
constexpr const char* OverpassMain = "https://overpass-api.de/api/interpreter";
constexpr const char* OverpassMirrors[] = {"https://overpass.private.coffee/api/interpreter",
                                           "https://overpass.kumi.systems/api/interpreter"};
constexpr int OverpassOrder[6] = {0, 0, 1, 0, 0, 2};
std::atomic<unsigned> overpassTurn{0};
} // namespace
namespace
{
// ---- overpass-main: whole zoom-10 map tiles of the main roads (SmartImposter roads.rs, MIT) ----
constexpr int MainZoom = 10;
constexpr size_t MaxTileBytes = 48 * 1024 * 1024;
constexpr const char* MainFilter = "motorway|trunk|primary|secondary|tertiary|motorway_link|trunk_link|primary_link|"
                                   "secondary_link|tertiary_link";
constexpr double Pi = 3.14159265358979323846;
int TileX(double lon)
{
    return std::clamp(int(std::floor((lon + 180.0) / 360.0 * (1 << MainZoom))), 0, (1 << MainZoom) - 1);
}
int TileY(double lat)
{
    lat = std::clamp(lat, -85.0511, 85.0511);
    const double r = lat * Pi / 180.0;
    return std::clamp(int(std::floor((1.0 - std::asinh(std::tan(r)) / Pi) / 2.0 * (1 << MainZoom))), 0,
                      (1 << MainZoom) - 1);
}
double TileLat(double y)
{
    return std::atan(std::sinh(Pi * (1.0 - 2.0 * y / (1 << MainZoom)))) * 180.0 / Pi;
}
size_t ReceiveTile(char* data, size_t size, size_t count, void* target)
{
    auto& bytes = *static_cast<std::string*>(target);
    if (size && count > (MaxTileBytes - bytes.size()) / size)
        return 0;
    try
    {
        bytes.append(data, size * count);
    }
    catch (...)
    {
        return 0;
    }
    return size * count;
}
bool ValidTile(const std::string& bytes)
{
    if (bytes.empty() || bytes.size() > MaxTileBytes || bytes.find('\0') != std::string::npos)
        return false;
    const char* end = nullptr;
    std::unique_ptr<cJSON, decltype(&cJSON_Delete)> json(
        cJSON_ParseWithLengthOpts(bytes.c_str(), bytes.size() + 1, &end, 1), cJSON_Delete);
    return json && !cJSON_GetObjectItemCaseSensitive(json.get(), "remark") &&
           cJSON_IsArray(cJSON_GetObjectItemCaseSensitive(json.get(), "elements"));
}
// Does the segment a-b touch the rectangle? (Liang-Barsky)
bool SegmentTouches(double ax, double ay, double bx, double by, double x0, double y0, double x1, double y1)
{
    double t0 = 0, t1 = 1;
    const double dx = bx - ax, dy = by - ay;
    const double p[4] = {-dx, dx, -dy, dy}, q[4] = {ax - x0, x1 - ax, ay - y0, y1 - ay};
    for (int i = 0; i < 4; ++i)
    {
        if (p[i] == 0)
        {
            if (q[i] < 0)
                return false;
            continue;
        }
        const double t = q[i] / p[i];
        if (p[i] < 0)
            t0 = (std::max)(t0, t);
        else
            t1 = (std::min)(t1, t);
        if (t0 > t1)
            return false;
    }
    return true;
}
bool WayTouches(const cJSON* element, double south, double west, double north, double east)
{
    const auto* geometry = cJSON_GetObjectItemCaseSensitive(element, "geometry");
    if (!cJSON_IsArray(geometry))
        return false;
    bool have = false;
    double pla = 0, plo = 0;
    const cJSON* point = nullptr;
    cJSON_ArrayForEach(point, geometry)
    {
        const auto* la = cJSON_GetObjectItemCaseSensitive(point, "lat");
        const auto* lo = cJSON_GetObjectItemCaseSensitive(point, "lon");
        if (!cJSON_IsNumber(la) || !cJSON_IsNumber(lo))
            continue;
        if (have ? SegmentTouches(plo, pla, lo->valuedouble, la->valuedouble, west, south, east, north)
                 : (lo->valuedouble >= west && lo->valuedouble <= east && la->valuedouble >= south &&
                    la->valuedouble <= north))
            return true;
        have = true;
        pla = la->valuedouble;
        plo = lo->valuedouble;
    }
    return false;
}
std::filesystem::path MainTilePath(const std::filesystem::path& cache, int x, int y)
{
    return cache / "content-stream" / "main-tile" /
           ("z" + std::to_string(MainZoom) + "_" + std::to_string(x) + "_" + std::to_string(y) + ".json");
}
} // namespace
std::string EarthContentSource::MainRoadsQuery(int x, int y)
{
    char query[384];
    std::snprintf(query, sizeof(query),
                  "[out:json][timeout:120];way[\"highway\"~\"^(%s)$\"](%.6f,%.6f,%.6f,%.6f);out geom qt;", MainFilter,
                  TileLat(y + 1.0), x / double(1 << MainZoom) * 360.0 - 180.0, TileLat(y),
                  (x + 1.0) / (1 << MainZoom) * 360.0 - 180.0);
    return query;
}
std::vector<std::pair<int, int>> EarthContentSource::MainRoadsTiles(int lat, int lon)
{
    // The cell's corners, a hair inside so a cell on a boundary does not pull in the next tile for nothing.
    const double eps = 1e-7, s = lat * .02 + eps, w = lon * .02 + eps, n = (lat + 1) * .02 - eps,
                 e = (lon + 1) * .02 - eps;
    std::vector<std::pair<int, int>> tiles;
    for (int y = TileY(n); y <= TileY(s); ++y) // y grows southward
        for (int x = TileX(w); x <= TileX(e); ++x)
            tiles.emplace_back(x, y);
    return tiles;
}
std::string EarthContentSource::SliceTiles(const std::vector<std::string>& tiles, int lat, int lon)
{
    const double s = lat * .02, w = lon * .02, n = (lat + 1) * .02, e = (lon + 1) * .02;
    std::string out = "{\"elements\":[";
    size_t count = 0;
    std::vector<double> seen;
    for (const auto& tile : tiles)
    {
        const char* end = nullptr;
        std::unique_ptr<cJSON, decltype(&cJSON_Delete)> json(
            cJSON_ParseWithLengthOpts(tile.c_str(), tile.size() + 1, &end, 1), cJSON_Delete);
        const auto* elements = json ? cJSON_GetObjectItemCaseSensitive(json.get(), "elements") : nullptr;
        if (!cJSON_IsArray(elements))
            continue;
        const cJSON* element = nullptr;
        cJSON_ArrayForEach(element, elements)
        {
            const auto* id = cJSON_GetObjectItemCaseSensitive(element, "id");
            if (!WayTouches(element, s, w, n, e))
                continue;
            if (cJSON_IsNumber(id))
            {
                if (std::find(seen.begin(), seen.end(), id->valuedouble) != seen.end())
                    continue; // a way crossing a tile boundary is in both tiles
                seen.push_back(id->valuedouble);
            }
            std::unique_ptr<char, decltype(&cJSON_free)> text(cJSON_PrintUnformatted(element), cJSON_free);
            if (!text)
                continue;
            const size_t length = std::char_traits<char>::length(text.get());
            if (count >= 6000 || out.size() + length + 4 > MaxBytes)
                continue; // the cell limits (ValidCell); main roads never get near them
            if (count++)
                out += ',';
            out.append(text.get(), length);
        }
    }
    return out + "]}";
}
bool EarthContentSource::EnsureMainRoads(const std::filesystem::path& cache, int lat, int lon,
                                         const std::function<bool()>& cancelled, bool* downloaded)
{
    const auto now = std::chrono::steady_clock::now();
    std::vector<std::string> tiles;
    for (const auto& [x, y] : MainRoadsTiles(lat, lon))
    {
        const auto tilePath = MainTilePath(cache, x, y);
        std::error_code ec;
        std::string bytes;
        if (std::filesystem::is_regular_file(tilePath, ec))
        {
            const auto length = std::filesystem::file_size(tilePath, ec);
            if (!ec && length > 0 && length <= MaxTileBytes)
            {
                bytes.assign(size_t(length), '\0');
                std::ifstream input(tilePath, std::ios::binary);
                if (!input.read(bytes.data(), std::streamsize(length)) || !ValidTile(bytes))
                    bytes.clear();
            }
            if (bytes.empty() && !std::filesystem::remove(tilePath, ec))
                return false;
        }
        if (bytes.empty())
        {
            const std::string key = "main:" + std::to_string(x) + "_" + std::to_string(y);
            if (auto it = failures.find(key); it != failures.end() && now - it->second < std::chrono::seconds(60))
                return false;
            auto failed = [&]
            {
                if (failures.size() >= 256)
                    failures.erase(failures.begin());
                failures[key] = now;
                return false;
            };
            std::unique_ptr<CURL, decltype(&curl_easy_cleanup)> escaper(curl_easy_init(), curl_easy_cleanup);
            const auto query = MainRoadsQuery(x, y);
            char* escaped = escaper ? curl_easy_escape(escaper.get(), query.c_str(), int(query.size())) : nullptr;
            if (!escaped)
                return false;
            const std::string data = std::string("?data=") + escaped;
            curl_free(escaped);
            const bool mirrors = _mainRoads == OverpassMain && !_loopbackTest; // the same order as Ensure
            CURLcode status = CURLE_FAILED_INIT;
            long http = 0;
            for (int attempt = 0; attempt < 3; ++attempt)
            {
                if (attempt)
                    for (int waited = 0; waited < 1000 * attempt; waited += 100)
                    {
                        if (Cancelled(cancelled))
                            return false;
                        std::this_thread::sleep_for(std::chrono::milliseconds(100));
                    }
                std::unique_ptr<CURL, decltype(&curl_easy_cleanup)> curl(curl_easy_init(), curl_easy_cleanup);
                if (!curl)
                    return false;
                bytes.clear();
                http = 0;
                const int server = mirrors ? OverpassOrder[overpassTurn.load() % 6] : 0;
                const std::string attemptUrl = (server ? std::string(OverpassMirrors[server - 1]) : _mainRoads) + data;
                curl_easy_setopt(curl.get(), CURLOPT_URL, attemptUrl.c_str());
                curl_easy_setopt(curl.get(), CURLOPT_PROTOCOLS_STR, _loopbackTest ? "https,http" : "https");
                curl_easy_setopt(curl.get(), CURLOPT_FOLLOWLOCATION, 0L);
                curl_easy_setopt(curl.get(), CURLOPT_CONNECTTIMEOUT_MS, 8000L);
                // a 40 km tile takes its time (SmartImposter: 120 s on the main server, 40 s on a mirror)
                curl_easy_setopt(curl.get(), CURLOPT_TIMEOUT_MS, server ? 45000L : 130000L);
                curl_easy_setopt(curl.get(), CURLOPT_NOSIGNAL, 1L);
                curl_easy_setopt(curl.get(), CURLOPT_USERAGENT,
                                 "OpenPoseidon-EarthContent/1 (+https://github.com/koosoli/OpenPoseidon)");
                curl_easy_setopt(curl.get(), CURLOPT_ACCEPT_ENCODING, "");
                curl_easy_setopt(curl.get(), CURLOPT_WRITEFUNCTION, ReceiveTile);
                curl_easy_setopt(curl.get(), CURLOPT_WRITEDATA, &bytes);
                curl_easy_setopt(curl.get(), CURLOPT_NOPROGRESS, 0L);
                curl_easy_setopt(curl.get(), CURLOPT_XFERINFOFUNCTION, Progress);
                curl_easy_setopt(curl.get(), CURLOPT_XFERINFODATA, &cancelled);
                status = curl_easy_perform(curl.get());
                curl_easy_getinfo(curl.get(), CURLINFO_RESPONSE_CODE, &http);
                if (Cancelled(cancelled))
                    return false;
                if (mirrors && !(status == CURLE_OK && http == 200))
                    overpassTurn.fetch_add(1);
                if (status == CURLE_OK && (http == 200 || (http >= 400 && http < 500 && http != 408 && http != 429)))
                    break;
            }
            if (status != CURLE_OK || http != 200 || !ValidTile(bytes))
                return failed();
            try
            {
                std::filesystem::create_directories(tilePath.parent_path());
                const auto temporary = tilePath.string() + ".partial";
                {
                    std::ofstream output(temporary, std::ios::binary);
                    output.write(bytes.data(), std::streamsize(bytes.size()));
                    if (!output)
                    {
                        output.close();
                        std::filesystem::remove(temporary, ec);
                        return failed();
                    }
                }
                std::filesystem::rename(temporary, tilePath);
            }
            catch (const std::filesystem::filesystem_error&)
            {
                return failed();
            }
            failures.erase(key);
            if (downloaded)
                *downloaded = true;
        }
        tiles.push_back(std::move(bytes));
    }
    const auto cell = SliceTiles(tiles, lat, lon);
    if (!ValidCell(cell, "features"))
        return false;
    const auto path = StreamPath(cache, "features", lat, lon);
    const auto temporary = path.string() + ".partial";
    std::error_code ec;
    try
    {
        std::filesystem::create_directories(path.parent_path());
        if (!MakeRoom(cache / "content-stream", cell.size()))
            return false;
        {
            std::ofstream output(temporary, std::ios::binary);
            output.write(cell.data(), std::streamsize(cell.size()));
            if (!output)
            {
                output.close();
                std::filesystem::remove(temporary, ec);
                return false;
            }
        }
        std::filesystem::rename(temporary, path);
        return true;
    }
    catch (const std::filesystem::filesystem_error&)
    {
        std::filesystem::remove(temporary, ec);
        return false;
    }
}
bool EarthContentSource::Ensure(const std::filesystem::path& cache, const char* kind, int lat, int lon,
                                const std::function<bool()>& cancelled, bool* downloaded)
{
    if (downloaded)
        *downloaded = false;
    if (!Enabled() || !Kind(kind) || lat < -4200 || lat >= 4200 || lon < -9000 || lon >= 9000 || Cancelled(cancelled))
        return false;
    // No more than two presentation workers contend here; the render thread never waits on this mutex.
    std::lock_guard lock(transfers);
    if (Cancelled(cancelled))
        return false;
    const auto path = StreamPath(cache, kind, lat, lon);
    const auto prepared = cache / kind / path.filename();
    std::error_code ec;
    if (std::filesystem::is_regular_file(prepared, ec))
        return true;
    if (std::filesystem::is_regular_file(path, ec))
    {
        const auto length = std::filesystem::file_size(path, ec);
        if (!ec && length > 0 && length <= MaxBytes)
        {
            std::string cached(size_t(length), '\0');
            std::ifstream input(path, std::ios::binary);
            if (input.read(cached.data(), std::streamsize(length)) && ValidCell(cached, kind))
            {
                std::filesystem::last_write_time(path, std::filesystem::file_time_type::clock::now(), ec);
                return true;
            }
        }
        if (!std::filesystem::remove(path, ec))
            return false;
    }
    if (!_mainRoads.empty())
        return std::string(kind) == "features" && EnsureMainRoads(cache, lat, lon, cancelled, downloaded);
    const auto now = std::chrono::steady_clock::now();
    std::string bytes;
    bool fromVector = false;
    if (_vector && std::string(kind) == "features")
    {
        const std::string key = "vector:" + std::to_string(lat) + "_" + std::to_string(lon);
        if (auto it = failures.find(key); it == failures.end() || now - it->second >= std::chrono::seconds(60))
        {
            bool fetched = false;
            if (EarthVectorTiles::Fetch(cache, lat, lon, cancelled, bytes, &fetched, _loopbackTest) &&
                ValidCell(bytes, kind))
            {
                failures.erase(key);
                fromVector = true;
            }
            else if (!Cancelled(cancelled))
            {
                if (failures.size() >= 256)
                    failures.erase(failures.begin());
                failures[key] = now;
            }
        }
        if (!fromVector && Cancelled(cancelled)) // a decoded cell is kept: the next request would only decode it again
            return false;
    }
    if (!fromVector && _url.empty() && _overpass.empty())
        return false; // the vector tiles serve only feature cells; nothing else to ask
    auto url = _url;
    std::string overpassData; // "?data=..." (the server is chosen per attempt below)
    if (!fromVector && !_overpass.empty())
    {
        std::unique_ptr<CURL, decltype(&curl_easy_cleanup)> escaper(curl_easy_init(), curl_easy_cleanup);
        const auto query = OverpassQuery(kind, lat, lon);
        char* escaped = escaper ? curl_easy_escape(escaper.get(), query.c_str(), int(query.size())) : nullptr;
        if (!escaped)
            return false;
        overpassData = std::string("?data=") + escaped;
        url = _overpass + overpassData;
        curl_free(escaped);
    }
    const bool mirrors = !overpassData.empty() && _overpass == OverpassMain && !_loopbackTest;
    Replace(url, "{kind}", kind);
    Replace(url, "{lat}", std::to_string(lat));
    Replace(url, "{lon}", std::to_string(lon));
    if (!fromVector)
        if (auto it = failures.find(url); it != failures.end() && now - it->second < std::chrono::seconds(60))
            return false;
    auto failed = [&]
    {
        if (fromVector)
            return false;
        if (failures.size() >= 256)
            failures.erase(failures.begin());
        failures[url] = now;
        return false;
    };
    // Connections and TLS handshakes fail transiently (measured 4 of 5 in a row on one machine). A building
    // cell that fails once is otherwise not asked for again until the camera moves to another cell.
    CURLcode status = CURLE_FAILED_INIT;
    long http = 0;
    for (int attempt = 0; attempt < 3 && !fromVector; ++attempt)
    {
        if (attempt)
            for (int waited = 0; waited < 1000 * attempt; waited += 100)
            {
                if (Cancelled(cancelled))
                    return false;
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            }
        std::unique_ptr<CURL, decltype(&curl_easy_cleanup)> curl(curl_easy_init(), curl_easy_cleanup);
        if (!curl)
            return false;
        bytes.clear();
        http = 0;
        const int server = mirrors ? OverpassOrder[overpassTurn.load() % 6] : 0;
        const std::string attemptUrl = server ? OverpassMirrors[server - 1] + overpassData : url;
        curl_easy_setopt(curl.get(), CURLOPT_URL, attemptUrl.c_str());
        curl_easy_setopt(curl.get(), CURLOPT_PROTOCOLS_STR, _loopbackTest ? "https,http" : "https");
        curl_easy_setopt(curl.get(), CURLOPT_FOLLOWLOCATION, 0L);
        // A pre-tiled source answers at once; Overpass evaluates a query (seconds, more under load).
        // (a mirror: given up on quickly)
        curl_easy_setopt(curl.get(), CURLOPT_CONNECTTIMEOUT_MS, _overpass.empty() ? 1000L : server ? 4000L : 5000L);
        curl_easy_setopt(curl.get(), CURLOPT_TIMEOUT_MS, _overpass.empty() ? 3000L : server ? 15000L : 30000L);
        curl_easy_setopt(curl.get(), CURLOPT_NOSIGNAL, 1L);
        curl_easy_setopt(curl.get(), CURLOPT_USERAGENT,
                         "OpenPoseidon-EarthContent/1 (+https://github.com/koosoli/OpenPoseidon)");
        curl_easy_setopt(curl.get(), CURLOPT_WRITEFUNCTION, Receive);
        curl_easy_setopt(curl.get(), CURLOPT_WRITEDATA, &bytes);
        curl_easy_setopt(curl.get(), CURLOPT_NOPROGRESS, 0L);
        curl_easy_setopt(curl.get(), CURLOPT_XFERINFOFUNCTION, Progress);
        curl_easy_setopt(curl.get(), CURLOPT_XFERINFODATA, &cancelled);
        status = curl_easy_perform(curl.get());
        curl_easy_getinfo(curl.get(), CURLINFO_RESPONSE_CODE, &http);
        if (Cancelled(cancelled))
            return false;
        if (mirrors && !(status == CURLE_OK && http == 200))
            overpassTurn.fetch_add(1); // the next attempt (this cell's or the next one's) asks the next server in turn
        if (status == CURLE_OK && (http == 200 || (http >= 400 && http < 500 && http != 408 && http != 429)))
            break; // success, or a refusal that retrying will not change
    }
    if (!fromVector && (status != CURLE_OK || http != 200 || !ValidCell(bytes, kind)))
    {
        return failed();
    }
    const auto temporary = path.string() + ".partial";
    try
    {
        std::filesystem::create_directories(path.parent_path());
        if (!MakeRoom(cache / "content-stream", bytes.size()))
            return failed();
        {
            std::ofstream output(temporary, std::ios::binary);
            output.write(bytes.data(), bytes.size());
            if (!output)
            {
                output.close();
                std::filesystem::remove(temporary, ec);
                return failed();
            }
        }
        if (!fromVector && Cancelled(cancelled))
        {
            std::filesystem::remove(temporary, ec);
            return false;
        }
        std::filesystem::rename(temporary, path);
        failures.erase(url);
        if (downloaded)
            *downloaded = true;
        return true;
    }
    catch (const std::filesystem::filesystem_error&)
    {
        std::filesystem::remove(temporary, ec);
        return failed();
    }
}
bool EarthContentSource::EnsureNeighborhood(const std::filesystem::path& cache, const char* kind, int lat, int lon,
                                            const std::function<bool()>& cancelled)
{
    if (!Enabled() || (!_mainRoads.empty() && std::string(kind) != "features"))
        return false; // overpass-main brings no buildings
    bool changed = false;
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::seconds(!_mainRoads.empty() ? 150 : !_overpass.empty() ? 60 : _vector ? 30 : 6);
    const auto bounded = [&] { return Cancelled(cancelled) || std::chrono::steady_clock::now() >= deadline; };
    constexpr int offsets[9][2] = {{0, 0}, {-1, 0}, {1, 0}, {0, -1}, {0, 1}, {-1, -1}, {-1, 1}, {1, -1}, {1, 1}};
    for (const auto& offset : offsets)
    {
        if (bounded())
            break;
        bool downloaded = false;
        Ensure(cache, kind, lat + offset[0], ((lon + offset[1] + 27000) % 18000) - 9000, bounded, &downloaded);
        changed = changed || downloaded;
        // Overpass cells take seconds each and both workers share one transfer lock; std::mutex is not fair,
        // so without a pause the features worker re-took it cell after cell and buildings never got a turn.
        if (downloaded && !_overpass.empty())
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    return changed;
}
} // namespace Poseidon
