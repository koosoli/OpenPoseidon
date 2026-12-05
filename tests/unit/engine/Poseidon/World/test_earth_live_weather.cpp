// SPDX-License-Identifier: GPL-3.0-or-later
// Portions ported from FableFlight (c) 2026 Rolandjg, MIT; see THIRD_PARTY_NOTICES.md
// EarthLiveWeather's report parsing on recorded METARs (aviationweather.gov JSON) and an Open-Meteo answer.
// The three METARs are FableFlight's livewx.rs test cases (clear CAVOK, thunderstorm with rain, fog).
// Run by scripts/Test-EarthLiveWeather.ps1.
#include "Poseidon/World/Terrain/EarthLiveWeather.hpp"
#include "Poseidon/World/Terrain/EarthProviders.hpp"

#include <cjson/cJSON.h>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>

using Weather = Poseidon::EarthLiveWeather;

#define CHECK(x)                                                                                                       \
    do                                                                                                                 \
    {                                                                                                                  \
        if (!(x))                                                                                                      \
        {                                                                                                              \
            std::fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #x);                                         \
            std::exit(1);                                                                                              \
        }                                                                                                              \
    } while (0)

namespace
{
std::unique_ptr<cJSON, decltype(&cJSON_Delete)> Json(const char* text)
{
    return {cJSON_Parse(text), cJSON_Delete};
}
bool Near(double a, double b, double e = 1e-3)
{
    return std::abs(a - b) < e;
}
} // namespace

int main()
{
    // visibility words
    CHECK(Near(*Weather::StatuteMiles("6+"), 6));
    CHECK(Near(*Weather::StatuteMiles("1/2"), .5));
    CHECK(Near(*Weather::StatuteMiles("1 1/2"), 1.5));
    CHECK(!Weather::StatuteMiles("M1/4X"));
    CHECK(Weather::FogFor(-1, false) == 0);
    CHECK(Weather::FogFor(25, false) == 0);
    CHECK(Near(Weather::FogFor(0.1, false), 1));
    CHECK(Weather::FogFor(2, false) > .3f && Weather::FogFor(2, false) < .55f);
    CHECK(Weather::FogFor(30, true) >= .15f);
    CHECK(Near(Weather::DistanceKm(51.47, -0.4543, 50.9, 4.48), 347.0, 5.0)); // EGLL to EBBR

    // 1. clear: CAVOK, 10 kt from 190
    {
        const auto j = Json(R"({"icaoId":"EBBR","rawOb":"METAR EBBR 151720Z 19010KT CAVOK 10/09 Q0999","elev":56,
            "wdir":190,"wspd":10,"visib":"6+","clouds":[]})");
        const auto r = Weather::FromMetar(j.get());
        CHECK(r && r->station == "EBBR");
        CHECK(r->overcast == 0 && r->fog == 0 && r->rain == 0);
        CHECK(Near(r->windSpeed, 10 / 1.94384));
        CHECK(r->windFromDegrees && Near(*r->windFromDegrees, 190));
        CHECK(r->visibilityKm < 0);
    }
    // 2. overcast with rain and a thunderstorm: -TSRA, FEW012 BKN025CB OVC080, gusts 28 kt
    {
        const auto j = Json(R"({"icaoId":"EGLL","rawOb":"METAR EGLL 151720Z 24015G28KT 9999 -TSRA FEW012 BKN025CB OVC080 12/10 Q1002",
            "elev":25,"wdir":240,"wspd":15,"wgst":28,"visib":"6+","wxString":"-TSRA",
            "clouds":[{"cover":"FEW","base":1200},{"cover":"BKN","base":2500},{"cover":"OVC","base":8000}]})");
        const auto r = Weather::FromMetar(j.get());
        CHECK(r && r->station == "EGLL");
        CHECK(r->overcast >= .9f); // storm cloud, and OFP rains only above 0.67
        CHECK(Near(r->rain, .3f));
        CHECK(Near(r->gustSpeed, 28 / 1.94384));
        CHECK(r->fog == 0);
    }
    // 3. fog: 300 m, FG, vertical visibility 100 ft, variable wind
    {
        const auto j = Json(R"({"icaoId":"LFPG","rawOb":"METAR LFPG 150600Z VRB02KT 0300 FG VV001 05/05 Q1020",
            "wdir":"VRB","wspd":2,"visib":0.25,"wxString":"FG","clouds":[{"cover":"OVX","base":100}]})");
        const auto r = Weather::FromMetar(j.get());
        CHECK(r && !r->windFromDegrees);
        CHECK(r->fog > .7f);
        CHECK(Near(r->visibilityKm, .25 * 1.609344));
        CHECK(r->overcast == 1 && r->rain == 0);
    }
    // 4. Open-Meteo: overcast with drizzle (53), 19 km visibility
    {
        const auto j = Json(R"({"elevation":37.0,"current":{"temperature_2m":10.0,"dew_point_2m":8.0,"cloud_cover_low":100,
            "cloud_cover_mid":40,"wind_speed_10m":6.6,"wind_direction_10m":203,"wind_gusts_10m":13.1,
            "visibility":19420.0,"weather_code":53}})");
        const auto r = Weather::FromOpenMeteo(j.get());
        CHECK(r && r->station == "Open-Meteo");
        CHECK(r->overcast >= .7f && r->rain > 0);
        CHECK(r->windFromDegrees && Near(*r->windFromDegrees, 203));
        CHECK(Near(r->windSpeed, 6.6));
        CHECK(r->fog == 0);
    }
    CHECK(!Weather::FromOpenMeteo(Json("{}").get()));
    CHECK(!Weather::FromMetar(Json(R"({"rawOb":"no station"})").get()));
    // Live weather is off unless the player chose it (owner, 2026-11-21): no file, and a version-3 file whose
    // "live_weather = 1" was only that version's default, both start with the mission's weather.
    {
        namespace fs = std::filesystem;
        const fs::path dir = fs::temp_directory_path() / "op-earth-live-weather-cfg";
        std::error_code ec;
        fs::remove_all(dir, ec);
        fs::create_directories(dir, ec);
        CHECK(!Poseidon::EarthProviders::Load(dir).liveWeather);
        std::ofstream(Poseidon::EarthProviders::ConfigPath(dir)) << "version = 3\nlive_weather = 1\n";
        CHECK(!Poseidon::EarthProviders::Load(dir).liveWeather);
        auto c = Poseidon::EarthProviders::Load(dir);
        c.liveWeather = true;
        CHECK(Poseidon::EarthProviders::Save(dir, c));
        CHECK(Poseidon::EarthProviders::Load(dir).liveWeather);
        c.liveWeather = false;
        CHECK(Poseidon::EarthProviders::Save(dir, c));
        CHECK(!Poseidon::EarthProviders::Load(dir).liveWeather);
        fs::remove_all(dir, ec);
    }
    {
        // ground: default materials (no file, an old file without the key), round trip, the menu cycle
        namespace fs = std::filesystem;
        namespace P = Poseidon::EarthProviders;
        const fs::path dir = fs::temp_directory_path() / "op-earth-ground-cfg";
        std::error_code ec;
        fs::remove_all(dir, ec);
        fs::create_directories(dir, ec);
        CHECK(P::Load(dir).groundId == "materials");
        std::ofstream(P::ConfigPath(dir)) << "version = 4\nimagery = esri\n";
        CHECK(P::Load(dir).groundId == "materials");
        CHECK(P::GroundIsMaterial("materials") && P::GroundTint("materials") == 0.0f);
        CHECK(P::GroundIsMaterial("tint") && P::GroundTint("tint") == 0.5f);
        CHECK(!P::GroundIsMaterial("photo") && P::GroundTint("photo") == 0.0f);
        CHECK(P::NextGround("materials") == "tint" && P::NextGround("tint") == "photo" &&
              P::NextGround("photo") == "materials" && P::NextGround("junk") == "tint");
        for (const char* id : {"tint", "photo", "materials"})
        {
            auto c = P::Load(dir);
            c.groundId = id;
            CHECK(P::Save(dir, c));
            CHECK(P::Load(dir).groundId == id);
        }
        std::ofstream(P::ConfigPath(dir)) << "version = 5\nground = bogus\n";
        CHECK(P::Load(dir).groundId == "materials");
        fs::remove_all(dir, ec);
    }
    {
        // content = overpass-main: the menu cycle, the config round trip, and an old file that never heard of it
        namespace fs = std::filesystem;
        namespace P = Poseidon::EarthProviders;
        CHECK(P::NextContent("none") == "openfreemap");
        CHECK(P::NextContent("openfreemap") == "overpass-main");
        CHECK(P::NextContent("overpass-main") == "overpass");
        CHECK(P::NextContent("overpass") == "none");
        CHECK(P::NextContent("hand-edited") == "none");
        CHECK(P::Config().contentId == "openfreemap"); // the default stays
        const auto dir = fs::temp_directory_path() / "op-providers-main-roads";
        std::error_code ec;
        fs::remove_all(dir, ec);
        fs::create_directories(dir, ec);
        CHECK(P::Load(dir).contentId == "openfreemap");
        auto c = P::Load(dir);
        c.contentId = "overpass-main";
        CHECK(P::Save(dir, c));
        CHECK(P::Load(dir).contentId == "overpass-main");
        std::ofstream(P::ConfigPath(dir), std::ios::trunc) << "version = 4\nimagery = esri\ncontent = overpass\n";
        CHECK(P::Load(dir).contentId == "overpass");
        std::ofstream(P::ConfigPath(dir), std::ios::trunc) << "version = 2\ncontent = none\n";
        CHECK(P::Load(dir).contentId == "openfreemap"); // pre-3 files keep their migration
        fs::remove_all(dir, ec);
    }
    Weather::SetEnabled(true);
    CHECK(Weather::Enabled());
    Weather::SetEnabled(false);
    CHECK(!Weather::Enabled());
    std::printf("Earth live weather parsing PASS\n");
    return 0;
}
