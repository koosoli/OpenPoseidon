// SPDX-License-Identifier: GPL-3.0-or-later
// Portions ported from FableFlight (c) 2026 Rolandjg, MIT; see THIRD_PARTY_NOTICES.md
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "EarthLiveWeather.hpp"
#include <Poseidon/World/Weather/PrecipitationPhase.hpp>
#include "EarthCredits.hpp"

#ifndef POSEIDON_EARTH_STANDALONE_TEST
#include <Poseidon/Foundation/Framework/Log.hpp>
#endif
#include <cjson/cJSON.h>
#include <curl/curl.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <sstream>
#include <vector>

namespace Poseidon
{
namespace
{
constexpr double Pi = 3.14159265358979323846;

void Note(bool warning, const std::string& text)
{
#ifdef POSEIDON_EARTH_STANDALONE_TEST
    std::fprintf(stderr, "%s %s\n", warning ? "[WARN]" : "[INFO]", text.c_str());
#else
    if (warning)
        LOG_WARN(World, "{}", text);
    else
        LOG_INFO(World, "{}", text);
#endif
}

std::optional<double> Number(const cJSON* object, const char* key)
{
    const cJSON* v = object ? cJSON_GetObjectItemCaseSensitive(object, key) : nullptr;
    if (cJSON_IsNumber(v) && std::isfinite(v->valuedouble))
        return v->valuedouble;
    return std::nullopt;
}
std::string Text(const cJSON* object, const char* key)
{
    const cJSON* v = object ? cJSON_GetObjectItemCaseSensitive(object, key) : nullptr;
    return cJSON_IsString(v) && v->valuestring ? std::string(v->valuestring) : std::string();
}

// OFP's sky: overcast is the sky cover, and OFP only lets it rain above 0.67, so a raining report lifts it there.
float Overcast(float low, float high, float rain, float storms)
{
    float overcast = std::max(low, 0.7f * high);
    if (rain > 0)
        overcast = std::max(overcast, 0.70f + 0.25f * rain);
    if (storms > 0)
        overcast = std::max(overcast, 0.80f + 0.2f * storms);
    return std::clamp(overcast, 0.0f, 1.0f);
}

// The precipitation in a METAR weather group ("-RA", "+TSRA", "SHSN", "DZ") as a rain density.
float RainFor(const std::string& wx)
{
    float rain = 0;
    std::istringstream groups(wx);
    std::string g;
    while (groups >> g)
    {
        float intensity = 0.6f;
        if (!g.empty() && g[0] == '-')
            intensity = 0.3f;
        else if (!g.empty() && g[0] == '+')
            intensity = 1.0f;
        if (g.find("VC") != std::string::npos)
            continue; // in the vicinity, not here
        if (g.find("RA") != std::string::npos || g.find("SN") != std::string::npos ||
            g.find("GR") != std::string::npos || g.find("GS") != std::string::npos || g.find("PL") != std::string::npos)
            rain = std::max(rain, intensity);
        else if (g.find("DZ") != std::string::npos || g.find("SG") != std::string::npos)
            rain = std::max(rain, intensity * 0.5f);
        else if (g.find("TS") != std::string::npos)
            rain = std::max(rain, 0.4f);
    }
    return rain;
}
} // namespace

namespace
{
std::atomic<bool>& LiveWeatherOn()
{
    static std::atomic<bool> on = []
    {
        const char* v = std::getenv("POSEIDON_EARTH_LIVE_WEATHER");
        return v && *v && std::strcmp(v, "0") != 0;
    }();
    return on;
}
} // namespace

bool EarthLiveWeather::Enabled()
{
    return LiveWeatherOn().load(std::memory_order_relaxed);
}

void EarthLiveWeather::SetEnabled(bool on)
{
    LiveWeatherOn().store(on, std::memory_order_relaxed);
    if (!on)
        PrecipitationPhase::LiveShareRef().store(-1.0f, std::memory_order_relaxed); // the date decides again
    Note(false, on ? "Earth live weather: on" : "Earth live weather: off");
}

std::optional<double> EarthLiveWeather::StatuteMiles(const std::string& text)
{
    std::string s = text;
    while (!s.empty() && (s.back() == '+' || s.back() == ' '))
        s.pop_back();
    std::istringstream parts(s);
    std::string part;
    double sum = 0;
    bool any = false;
    while (parts >> part)
    {
        const auto slash = part.find('/');
        char* end = nullptr;
        if (slash == std::string::npos)
        {
            const double v = std::strtod(part.c_str(), &end);
            if (end == part.c_str() || *end)
                return std::nullopt;
            sum += v;
        }
        else
        {
            const std::string a = part.substr(0, slash), b = part.substr(slash + 1);
            const double x = std::strtod(a.c_str(), &end);
            if (end == a.c_str() || *end)
                return std::nullopt;
            const double y = std::strtod(b.c_str(), &end);
            if (end == b.c_str() || *end || y == 0)
                return std::nullopt;
            sum += x / y;
        }
        any = true;
    }
    if (!any)
        return std::nullopt;
    return sum;
}

float EarthLiveWeather::FogFor(double visibilityKm, bool foggyWeather)
{
    float fog = 0;
    if (visibilityKm >= 0)
    {
        // 20 km and more clear, 100 m fully fogged, logarithmic between (OFP fog is a view distance)
        const double metres = std::clamp(visibilityKm * 1000.0, 50.0, 1.0e6);
        fog = float(std::clamp(std::log10(20000.0 / metres) / std::log10(200.0), 0.0, 1.0));
    }
    if (foggyWeather)
        fog = std::max(fog, 0.15f);
    return fog;
}

double EarthLiveWeather::DistanceKm(double lat0, double lon0, double lat1, double lon1)
{
    const double r = Pi / 180.0, dlat = (lat1 - lat0) * r, dlon = (lon1 - lon0) * r;
    const double a = std::sin(dlat / 2) * std::sin(dlat / 2) +
                     std::cos(lat0 * r) * std::cos(lat1 * r) * std::sin(dlon / 2) * std::sin(dlon / 2);
    return 2 * 6371.0088 * std::asin(std::min(1.0, std::sqrt(a)));
}

std::optional<EarthLiveWeather::Report> EarthLiveWeather::FromMetar(const cJSON* m)
{
    Report r;
    r.station = Text(m, "icaoId");
    if (r.station.empty() || r.station.size() > 8)
        return std::nullopt;
    r.raw = Text(m, "rawOb").substr(0, 256);
    const double elevation = Number(m, "elev").value_or(0.0);
    constexpr double Knot = 1.94384;
    r.windSpeed = float(Number(m, "wspd").value_or(0.0) / Knot);
    if (const auto from = Number(m, "wdir"))
        r.windFromDegrees = float(*from);
    if (const auto gust = Number(m, "wgst"))
        r.gustSpeed = float(*gust / Knot);
    // visibility in statute miles: 6, "6+", "1/2", "1 1/2"; "+" is "at least", as clear as the sky goes
    std::optional<double> miles;
    const cJSON* visib = cJSON_GetObjectItemCaseSensitive(m, "visib");
    if (cJSON_IsNumber(visib))
        miles = visib->valuedouble;
    else if (cJSON_IsString(visib) && visib->valuestring)
    {
        const std::string s = visib->valuestring;
        if (s.find('+') == std::string::npos)
            miles = StatuteMiles(s);
    }
    std::vector<std::string> tokens;
    {
        std::istringstream in(r.raw);
        std::string t;
        while (in >> t)
            tokens.push_back(t);
    }
    const auto has = [&](const char* t) { return std::find(tokens.begin(), tokens.end(), t) != tokens.end(); };
    const bool cavok = has("CAVOK");
    if (miles && !cavok && *miles < 6.0)
        r.visibilityKm = float(*miles * 1.609344);
    const std::string wx = Text(m, "wxString");
    // the cloud layers: (cover, base in m above sea level)
    std::vector<std::pair<float, float>> layers;
    const cJSON* c = nullptr;
    cJSON_ArrayForEach(c, cJSON_GetObjectItemCaseSensitive(m, "clouds"))
    {
        const std::string cover = Text(c, "cover");
        const auto base = Number(c, "base");
        float k = -1;
        if (cover == "FEW")
            k = 0.2f;
        else if (cover == "SCT")
            k = 0.45f;
        else if (cover == "BKN")
            k = 0.75f;
        else if (cover == "OVC" || cover == "OVX" || cover == "VV")
            k = 1.0f;
        if (k >= 0 && base)
            layers.push_back({k, float(*base / 3.28084 + elevation)});
    }
    std::sort(layers.begin(), layers.end(), [](const auto& a, const auto& b) { return a.second < b.second; });
    bool cb = false, tcu = false;
    for (const auto& t : tokens)
    {
        cb = cb || (t.size() > 2 && t.compare(t.size() - 2, 2, "CB") == 0);
        tcu = tcu || (t.size() > 3 && t.compare(t.size() - 3, 3, "TCU") == 0);
    }
    const float storms = wx.find("TS") != std::string::npos ? 0.75f : cb ? 0.45f : tcu ? 0.2f : 0.0f;
    float low = 0, high = 0;
    if (!layers.empty())
    {
        const float base = layers.front().second;
        for (const auto& l : layers)
            (l.second < base + 1000.0f ? low : high) = std::max(l.second < base + 1000.0f ? low : high, l.first);
    }
    const bool foggy = wx.find("FG") != std::string::npos || wx.find("BR") != std::string::npos ||
                       wx.find("HZ") != std::string::npos || wx.find("FU") != std::string::npos ||
                       wx.find("DU") != std::string::npos || wx.find("SA") != std::string::npos;
    r.rain = RainFor(wx);
    {
        // WINTER-SNOW: the phase. "RASN"/"SNRA" and ice pellets are a mix; SN/SG snow; RA/DZ rain; a
        // dry report says it through its temperature.
        const bool sn = wx.find("SN") != std::string::npos || wx.find("SG") != std::string::npos;
        const bool ra = wx.find("RA") != std::string::npos || wx.find("DZ") != std::string::npos;
        const bool pl = wx.find("PL") != std::string::npos || wx.find("GS") != std::string::npos;
        if ((sn && ra) || pl)
            r.snowShare = 0.5f;
        else if (sn)
            r.snowShare = 1.0f;
        else if (ra)
            r.snowShare = 0.0f;
        else if (const auto t = Number(m, "temp"))
            r.snowShare = PrecipitationPhase::SnowShareFromTemperature(float(*t));
    }
    r.overcast = cavok ? 0.0f : Overcast(low, high, r.rain, storms);
    r.fog = FogFor(r.visibilityKm, foggy);
    return r;
}

std::optional<EarthLiveWeather::Report> EarthLiveWeather::FromOpenMeteo(const cJSON* j)
{
    const cJSON* c = j ? cJSON_GetObjectItemCaseSensitive(j, "current") : nullptr;
    if (!cJSON_IsObject(c))
        return std::nullopt;
    const auto wind = Number(c, "wind_speed_10m");
    if (!wind)
        return std::nullopt;
    Report r;
    r.station = "Open-Meteo";
    r.windSpeed = float(*wind);
    if (const auto from = Number(c, "wind_direction_10m"))
        r.windFromDegrees = float(*from);
    r.gustSpeed = float(Number(c, "wind_gusts_10m").value_or(0.0));
    const int code = int(Number(c, "weather_code").value_or(0.0));
    const float low = float(Number(c, "cloud_cover_low").value_or(0.0) / 100.0),
                mid = float(Number(c, "cloud_cover_mid").value_or(0.0) / 100.0);
    const float storms = code >= 95 && code <= 99 ? 0.75f : code >= 80 && code <= 82 ? 0.2f : 0.0f;
    // WMO weather codes: 51-57 drizzle, 61-67 rain, 71-77 snow, 80-82 showers, 85-86 snow showers, 95-99 storms
    float rain = 0;
    if (code >= 51 && code <= 57)
        rain = code <= 53 ? 0.15f : 0.3f;
    else if (code >= 61 && code <= 67)
        rain = code == 61 || code == 66 ? 0.3f : code == 63 ? 0.6f : 1.0f;
    else if (code >= 71 && code <= 77)
        rain = code == 71 ? 0.3f : code == 73 ? 0.6f : 0.8f;
    else if (code >= 80 && code <= 82)
        rain = code == 80 ? 0.4f : code == 81 ? 0.7f : 1.0f;
    else if (code == 85 || code == 86)
        rain = 0.6f;
    else if (code >= 95)
        rain = 1.0f;
    r.rain = rain;
    // WINTER-SNOW: WMO 71-77 and 85-86 are snow, 66-67 freezing rain (water); otherwise the temperature.
    if ((code >= 71 && code <= 77) || code == 85 || code == 86)
        r.snowShare = 1.0f;
    else if (code >= 51 && code <= 67)
        r.snowShare = 0.0f;
    else if (const auto t = Number(c, "temperature_2m"))
        r.snowShare = PrecipitationPhase::SnowShareFromTemperature(float(*t));
    if (const auto visibility = Number(c, "visibility"))
        r.visibilityKm = *visibility >= 9500.0 ? -1.0f : float(*visibility / 1000.0);
    r.overcast = Overcast(low > 0.05f ? low : mid * 0.6f, mid, rain, storms);
    r.fog = FogFor(r.visibilityKm, code == 45 || code == 48);
    return r;
}

namespace
{
size_t Receive(char* data, size_t size, size_t count, void* destination)
{
    auto& bytes = *static_cast<std::string*>(destination);
    const size_t n = size * count;
    if (bytes.size() + n > 4u * 1024 * 1024)
        return 0;
    bytes.append(data, n);
    return n;
}
int Progress(void* stop, curl_off_t, curl_off_t, curl_off_t, curl_off_t)
{
    return *static_cast<const bool*>(stop) ? 1 : 0;
}
// One GET, three tries. JSON or nothing.
std::unique_ptr<cJSON, decltype(&cJSON_Delete)> GetJson(const std::string& url, const bool& stop)
{
    for (int attempt = 0; attempt < 3 && !stop; ++attempt)
    {
        std::string bytes;
        long status = 0;
        std::unique_ptr<CURL, decltype(&curl_easy_cleanup)> curl(curl_easy_init(), curl_easy_cleanup);
        if (!curl)
            break;
        curl_easy_setopt(curl.get(), CURLOPT_URL, url.c_str());
        curl_easy_setopt(curl.get(), CURLOPT_PROTOCOLS_STR, "https");
        curl_easy_setopt(curl.get(), CURLOPT_FOLLOWLOCATION, 0L);
        curl_easy_setopt(curl.get(), CURLOPT_CONNECTTIMEOUT_MS, 5000L);
        curl_easy_setopt(curl.get(), CURLOPT_TIMEOUT_MS, 15000L);
        curl_easy_setopt(curl.get(), CURLOPT_NOSIGNAL, 1L);
        curl_easy_setopt(curl.get(), CURLOPT_USERAGENT,
                         "OpenPoseidon-EarthWeather/1 (+https://github.com/koosoli/OpenPoseidon)");
        curl_easy_setopt(curl.get(), CURLOPT_WRITEFUNCTION, Receive);
        curl_easy_setopt(curl.get(), CURLOPT_WRITEDATA, &bytes);
        curl_easy_setopt(curl.get(), CURLOPT_NOPROGRESS, 0L);
        curl_easy_setopt(curl.get(), CURLOPT_XFERINFOFUNCTION, Progress);
        curl_easy_setopt(curl.get(), CURLOPT_XFERINFODATA, const_cast<bool*>(&stop));
        const CURLcode result = curl_easy_perform(curl.get());
        curl_easy_getinfo(curl.get(), CURLINFO_RESPONSE_CODE, &status);
        if (result == CURLE_OK && status == 200)
            return {cJSON_ParseWithLength(bytes.data(), bytes.size()), cJSON_Delete};
        if (result == CURLE_OK && status == 204)
            return {cJSON_Parse("[]"), cJSON_Delete}; // aviationweather.gov: no reports in the box
        if (result == CURLE_OK && status >= 400 && status < 500 && status != 408 && status != 429)
            break;
        std::this_thread::sleep_for(std::chrono::milliseconds(500 * (attempt + 1)));
    }
    return {nullptr, cJSON_Delete};
}
} // namespace

EarthLiveWeather& EarthLiveWeather::Instance()
{
    static EarthLiveWeather instance;
    return instance;
}

EarthLiveWeather::~EarthLiveWeather()
{
    {
        std::lock_guard lock(_mutex);
        _stop = true;
    }
    _wake.notify_all();
    if (_worker.joinable())
        _worker.join();
}

std::optional<EarthLiveWeather::Report> EarthLiveWeather::Poll(double latitude, double longitude)
{
    std::lock_guard lock(_mutex);
    if (std::isfinite(latitude) && std::isfinite(longitude))
    {
        _wantLat = latitude;
        _wantLon = longitude;
        _haveWant = true;
        if (!_started)
        {
            _started = true;
            _worker = std::thread(&EarthLiveWeather::Run, this);
        }
    }
    auto ready = std::move(_ready);
    _ready.reset();
    return ready;
}

void EarthLiveWeather::Run()
{
    bool have = false, warned = false;
    double lastLat = 0, lastLon = 0;
    auto last = std::chrono::steady_clock::now();
    for (;;)
    {
        double lat, lon;
        {
            std::unique_lock lock(_mutex);
            _wake.wait_for(lock, std::chrono::seconds(1), [&] { return _stop; });
            if (_stop)
                return;
            if (!_haveWant)
                continue;
            lat = _wantLat;
            lon = _wantLon;
        }
        if (!Enabled())
        {
            have = false; // switched off at runtime: no requests; switched on again: a report at once
            continue;
        }
        const double age = std::chrono::duration<double>(std::chrono::steady_clock::now() - last).count();
        if (have && age < RefreshSeconds && DistanceKm(lat, lon, lastLat, lastLon) < MoveKilometres)
            continue;
        std::optional<Report> report;
        // the nearest METAR within 60 km
        const double dlat = StationKilometres / 111.0, dlon = dlat / std::max(0.2, std::cos(lat * Pi / 180.0));
        char url[512];
        std::snprintf(url, sizeof(url), "https://aviationweather.gov/api/data/metar?bbox=%.3f,%.3f,%.3f,%.3f&format=json",
                      lat - dlat, lon - dlon, lat + dlat, lon + dlon);
        bool reached = false;
        if (auto json = GetJson(url, _stop); json && cJSON_IsArray(json.get()))
        {
            reached = true;
            double best = StationKilometres;
            const cJSON* m = nullptr;
            const cJSON* nearest = nullptr;
            cJSON_ArrayForEach(m, json.get())
            {
                const auto mlat = Number(m, "lat"), mlon = Number(m, "lon");
                if (!mlat || !mlon)
                    continue;
                const double d = DistanceKm(lat, lon, *mlat, *mlon);
                if (d < best)
                {
                    best = d;
                    nearest = m;
                }
            }
            if (nearest)
                report = FromMetar(nearest);
        }
        if (!report)
        {
            std::snprintf(url, sizeof(url),
                          "https://api.open-meteo.com/v1/forecast?latitude=%.3f&longitude=%.3f&current=temperature_2m,"
                          "dew_point_2m,cloud_cover_low,cloud_cover_mid,wind_speed_10m,wind_direction_10m,wind_gusts_10m,"
                          "visibility,weather_code&wind_speed_unit=ms",
                          lat, lon);
            if (auto json = GetJson(url, _stop))
            {
                reached = true;
                report = FromOpenMeteo(json.get());
            }
        }
        if (_stop)
            return;
        if (report)
        {
            char line[512];
            std::snprintf(line, sizeof(line),
                          "Earth live weather at %.3f,%.3f: %s overcast %.2f fog %.2f rain %.2f wind %.1f m/s from %s "
                          "gusts %.1f m/s visibility %s%s%s",
                          lat, lon, report->station.c_str(), report->overcast, report->fog, report->rain,
                          report->windSpeed,
                          report->windFromDegrees ? std::to_string(int(*report->windFromDegrees)).c_str() : "variable",
                          report->gustSpeed,
                          report->visibilityKm < 0 ? "unlimited" : (std::to_string(report->visibilityKm) + " km").c_str(),
                          report->raw.empty() ? "" : " | ", report->raw.c_str());
            Note(false, line);
            EarthStreaming::Credits().Set("3 weather", report->station == "Open-Meteo"
                                                           ? "Weather data by Open-Meteo.com (CC-BY 4.0)"
                                                           : "Weather: METAR " + report->station + ", aviationweather.gov");
            if (report->station == "Open-Meteo")
                Note(false, "Earth live weather: Weather data by Open-Meteo.com (CC-BY 4.0)");
            have = true;
            warned = false;
            lastLat = lat;
            lastLon = lon;
            last = std::chrono::steady_clock::now();
            std::lock_guard lock(_mutex);
            _ready = std::move(report);
        }
        else
        {
            if (!warned)
                Note(true, reached ? "Earth live weather: no usable report here; the weather stays as it is"
                                   : "Earth live weather: offline; the weather stays as it is (tried again each minute)");
            warned = true;
            // try again in a minute, not every second
            have = true;
            lastLat = lat;
            lastLon = lon;
            last = std::chrono::steady_clock::now() - std::chrono::duration_cast<std::chrono::steady_clock::duration>(
                                                          std::chrono::duration<double>(RefreshSeconds - 60.0));
        }
    }
}
} // namespace Poseidon
