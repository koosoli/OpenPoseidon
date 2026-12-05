// SPDX-License-Identifier: GPL-3.0-or-later
#include <Poseidon/UI/WholeWorldDisplay.hpp>
#include <Poseidon/UI/Controls/UIControls.hpp>
#include <Poseidon/UI/Controls/UIControlsWidgets.hpp>
#include <Poseidon/IO/ParamFileExt.hpp>
#include <Poseidon/Core/Application.hpp>
#include <Poseidon/Core/Global.hpp>
#include <Poseidon/Graphics/Core/Engine.hpp>
#include <Poseidon/Core/resincl.hpp>
#include <Poseidon/Foundation/Common/GamePaths.hpp>
#include <Poseidon/Foundation/Platform/AppConfig.hpp>
#include <Poseidon/Foundation/Framework/Log.hpp>
#include <Poseidon/World/Terrain/EarthProviders.hpp>
#include <Poseidon/World/Terrain/EarthFrame.hpp>
#include <Poseidon/World/Terrain/EarthPlannerMap.hpp>
#include <Poseidon/Graphics/Textures/TextureBank.hpp>
#include <atomic>
#include <functional>
#include <future>
#include <memory>
#include <SDL3/SDL.h>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>
#ifdef _WIN32
#include <windows.h>
#undef DrawText
#endif

namespace Poseidon
{
namespace
{
constexpr int ListId = 62101, LatId = 62102, LonId = 62103, AltId = 62104, ImageryId = 62105, ElevationId = 62106,
              KeyId = 62107, StatusId = 62108, EnterId = 62109, BackId = 62110, PanelId = 62111, ContentId = 62117, StartId = 62118, DayCycleId = 62119;

constexpr int PlanId = 62120, LiveWeatherId = 62121;

// "Start in the jet (in the air)": off by default, kept in its own file beside providers.cfg so the option stays
// apart from the providers' settings. The player starts as the pilot of the F-16C (OP_F16, the @OP_Jet pack; the
// retail A-10 when the pack is missing), level at JetHeight above the ground and at speed, on the free-flight
// camera's heading (30 deg).
constexpr int JetId = 62122;

// The Ground button (providers.cfg "ground"): materials | tint | photo.
constexpr int GroundId = 62123;
constexpr const char* JetClass = "OP_F16";
constexpr const char* JetFallbackClass = "A10";
constexpr double JetHeight = 1500.0;
constexpr double JetSpeed = 250.0, JetFallbackSpeed = 190.0; // the A-10's top speed is ~200 m/s
std::filesystem::path JetSetting(const std::filesystem::path& cache)
{
    return cache / "whole-world-jet.cfg";
}
bool LoadJet(const std::filesystem::path& cache)
{
    std::ifstream file(JetSetting(cache));
    std::string value;
    return file >> value && value == "1";
}
void SaveJet(const std::filesystem::path& cache, bool on)
{
    std::error_code ec;
    std::filesystem::create_directories(cache, ec);
    std::ofstream(JetSetting(cache), std::ios::trunc) << (on ? "1" : "0") << "\n";
}

struct Place
{
    const char* name;
    double latitude, longitude, altitude;
};
constexpr double MoonAltitude = 384400000.0;
constexpr Place Places[] = {
    {"Swiss Alps, Jungfrau", 46.537, 7.962, 4500},
    {"Luxembourg City (prepared imagery)", 49.611, 6.130, 2000},
    {"Grand Canyon, USA", 36.100, -112.110, 4000},
    {"Mount Everest, Himalaya", 27.988, 86.925, 9500},
    {"Manhattan, New York", 40.758, -73.985, 1500},
    {"Sognefjord, Norway", 61.150, 6.700, 3000},
    {"Big Island, Hawaii", 19.600, -155.500, 12000},
    // 600 m: the menu refuses Go below 500 m (the island's hill is 45 m; free flight starts over it).
    {"Desert Island (OFP), Bay of Biscay", 45.3809, -7.7453, 600},
    {"Earth from orbit", 30.000, 10.000, 18000000},
    // The moon's distance as the altitude: whole-world mode starts in orbit and free flight moves to the
    // moon's surface (POSEIDON_EARTH_START_MOON, WorldSetup.cpp).
    {"The Moon (surface)", 0.0, 0.0, MoonAltitude},
};

std::string Utf8(const std::filesystem::path& path)
{
    const auto text = path.u8string();
    return std::string(text.begin(), text.end());
}

std::filesystem::path WorldStreamCache()
{
    // Same folder the Launch-WholeWorld.ps1 script and the prepared caches use.
    if (const char* local = std::getenv("LOCALAPPDATA"); local && *local)
        return std::filesystem::u8path(local) / "OpenPoseidon" / "world-stream";
    return std::filesystem::path(Foundation::GamePaths::Instance().CacheDir()) / "world-stream";
}

class WholeWorldButton : public CButton
{
  public:
    WholeWorldButton(ControlsContainer* parent, int id, const ParamEntry& cls) : CButton(parent, id, cls)
    {
        _color1 = GetPackedColor(cls >> "colorBackground");
        _color2 = GetPackedColor(cls >> "colorActive");
        _color3 = _color1;
        _color4 = _color2;
        _color5 = _color1;
    }
};

// The Whole World screens build their controls in code (the remaster's resource set has no class for them).
class WholeWorldScreen : public Display
{
  protected:
    ParamFile _resources;
    using Display::Display;

    void AddControl(const char* base, const char* name, int id, const char* text, float x, float y, float w, float h)
    {
        const ParamEntry* inherited = Res.FindEntry(base);
        if (!inherited || !inherited->IsClass())
            return;
        ParamClass* cls = _resources.AddClass(name);
        cls->Add("idc", id);
        cls->Add("text", RString(text));
        cls->Add("x", x);
        cls->Add("y", y);
        cls->Add("w", w);
        cls->Add("h", h);
        const bool multiLine = id == StatusId;
        cls->Add("sizeEx", multiLine ? 0.025f : 0.032f);
        if (const ParamEntry* inheritedSize = inherited->FindEntry("size"))
            cls->Add("size", static_cast<float>(*inheritedSize) * 1.6f);
        cls->Add("rowHeight", 0.033f);
        const auto color = [&](const char* key, float r, float g, float b, float a)
        {
            ParamEntry* values = cls->AddArray(key);
            for (float value : {r, g, b, a})
                values->AddValue(value);
        };
        color("colorText", 0.94f, 0.95f, 0.97f, 1.0f);
        color("colorSelect", 1.0f, 1.0f, 1.0f, 1.0f);
        color("colorActive", 0.24f, 0.38f, 0.49f, 1.0f);
        const bool button = std::string(base) == "RscButton", edit = std::string(base) == "RscEdit";
        color("colorBackground", button ? 0.12f : 0.04f, button ? 0.19f : 0.05f, button ? 0.25f : 0.065f,
              id == PanelId ? 0.94f : (button || edit ? 1.0f : 0.0f));
        if (multiLine)
        {
            cls->Add("style", ST_MULTI);
            cls->Add("lineSpacing", 1.0f);
        }
        cls->SetBase(inherited->GetClassInterface());
        LoadControl(*cls);
    }
    std::string Text(int id)
    {
        if (auto* edit = dynamic_cast<CEdit*>(GetCtrl(id)))
            return edit->GetText().Data();
        return {};
    }
    void SetEdit(int id, const std::string& text)
    {
        if (auto* edit = dynamic_cast<CEdit*>(GetCtrl(id)))
            edit->SetText(text.c_str());
    }
    void SetLabel(int id, const std::string& text)
    {
        if (auto* button = dynamic_cast<CButton*>(GetCtrl(id)))
            button->SetText(text.c_str());
        else if (auto* label = dynamic_cast<CStatic*>(GetCtrl(id)))
            label->SetText(text.c_str());
    }
    void Status(const std::string& text) { SetLabel(StatusId, text); }
    static std::string Number(double value, int decimals)
    {
        char buffer[64];
        std::snprintf(buffer, sizeof(buffer), "%.*f", decimals, value);
        return buffer;
    }
    Control* OnCreateCtrl(int type, int idc, const ParamEntry& cls) override
    {
        if (type == CT_BUTTON)
            return new WholeWorldButton(this, idc, cls);
        return Display::OnCreateCtrl(type, idc, cls);
    }
};

class WholeWorldDisplay : public WholeWorldScreen
{
    EarthProviders::Config _config;
    int _imagery = 0, _elevation = 0, _selected = -1;
    bool _onFoot = false; // start as the soldier on the ground instead of the free-flight camera
    bool _moon = false;   // this launch goes on to the moon's surface (free flight)
    bool _dayCycle = false; // test aid: one day per minute
    bool _editor = false; // open the mission editor (Plan mission) instead of playing
    bool _jet = false;    // start as the pilot of a jet in the air (persisted, whole-world-jet.cfg)

    const EarthProviders::Preset& Imagery() const { return EarthProviders::ImageryPresets()[_imagery]; }
    const EarthProviders::Preset& Elevation() const { return EarthProviders::ElevationPresets()[_elevation]; }
    void ShowProviders()
    {
        SetLabel(ImageryId, std::string("Imagery: ") + Imagery().label);
        SetLabel(ElevationId, std::string("Elevation: ") + Elevation().label);
        const bool osm = _config.contentId == "overpass", vector = _config.contentId == "openfreemap",
                   mainRoads = _config.contentId == "overpass-main";
        SetLabel(ContentId, osm       ? "3D buildings, roads: OpenStreetMap (Overpass)"
                            : mainRoads ? "Main roads only: OpenStreetMap (Overpass)"
                            : vector  ? "3D buildings, roads: OpenFreeMap tiles"
                                      : "3D buildings, roads: off");
        const std::string ground = EarthProviders::NormalGround(_config.groundId);
        SetLabel(GroundId, ground == "photo" ? "Ground: satellite photo" : ground == "tint" ? "Ground: materials + photo tint"
                                                                                             : "Ground: materials (photo above 100 m)");
        SetLabel(StartId, _onFoot ? "Start: on foot (soldier)" : "Start: free flight camera");
        SetLabel(DayCycleId, _dayCycle ? "Day cycle: 24 h per minute (test)" : "Day cycle: real time");
        SetLabel(JetId, _jet ? "Start in the jet (in the air): on" : "Start in the jet (in the air): off");
        SetLabel(LiveWeatherId, _config.liveWeather ? "Live weather: ON (real weather here)" : "Live weather: off (mission weather)");
        std::string note = "Imagery: ";
        note += Imagery().attribution;
        note += ". Elevation: ";
        note += Elevation().attribution;
        note += ".";
        if (Imagery().needsKey || Elevation().needsKey)
            note += " Enter your own API key; it is stored in providers.cfg in your local app data.";
        if (std::string(Imagery().id) == "esri")
            note += " Check Esri's terms of use for your purpose.";
        if (_config.contentId == "overpass")
            note += " All buildings and roads: OpenStreetMap contributors (ODbL), fetched cell by cell from the Overpass"
                    " API and cached (about a minute per cell); a busy public server can be slow -- set content_url to"
                    " your own.";
        if (_config.contentId == "overpass-main")
            note += " Main roads (motorway to tertiary): OpenStreetMap contributors (ODbL), one Overpass request per"
                    " ~40 km tile, cached; buildings: Overture Maps Foundation. Light on the server, no minor roads.";
        if (_config.contentId == "openfreemap")
            note += " Roads/water/forests: (c) OpenStreetMap contributors, OpenMapTiles, OpenFreeMap (ODbL), keyless"
                    " vector tiles cached for ever; buildings: Overture Maps Foundation.";
        if (ground == "photo")
            note += " Ground: the satellite photograph itself, every zoom downloaded (the old look; more data, softer close up).";
        else if (ground == "tint")
            note += " Ground: calibrated materials by land cover, tinted by the satellite photo's colour; imagery is downloaded.";
        else
            note += " Ground: calibrated materials by land cover, no satellite photo (near imagery is not downloaded).";
        if (_config.liveWeather)
            note += " Live weather: nearest METAR (aviationweather.gov) within 60 km, else Open-Meteo.com (CC-BY 4.0).";
        if (std::string(Imagery().id) == "custom" && _config.imageryUrl.empty())
            note += " Custom needs imagery_url in providers.cfg ({z}/{x}/{y}, {q}, {key}).";
        Status(note);
    }
    void Pick(int index)
    {
        if (index < 0 || index >= int(std::size(Places)))
            return;
        _selected = index;
        SetEdit(LatId, Number(Places[index].latitude, 4));
        SetEdit(LonId, Number(Places[index].longitude, 4));
        SetEdit(AltId, Number(Places[index].altitude, 0));
    }

    void Enter()
    {
        const auto parse = [&](int id, double& value)
        {
            const std::string text = Text(id);
            char* end = nullptr;
            value = std::strtod(text.c_str(), &end);
            return !text.empty() && end && *end == 0 && std::isfinite(value);
        };
        double lat = 0, lon = 0, alt = 0;
        const bool moon = parse(AltId, alt) && alt >= 300000000.0 && alt <= 450000000.0;
        if (!parse(LatId, lat) || !parse(LonId, lon) || !parse(AltId, alt) || std::abs(lat) > 84 ||
            std::abs(lon) > 180 || alt < 500 || (alt > 30000000 && !moon))
        {
            Status("Latitude must be within +-84, longitude within +-180, altitude 500 m to 30,000 km (or 384400000 for the moon).");
            return;
        }
        const std::string key = Text(KeyId);
        if ((Imagery().needsKey || Elevation().needsKey) && key.empty())
        {
            Status("The selected provider needs an API key.");
            return;
        }
        const auto cache = WorldStreamCache();
        _config.imageryId = Imagery().id;
        _config.elevationId = Elevation().id;
        if (Imagery().needsKey || !key.empty())
            _config.imageryKey = key;
        if (Elevation().needsKey)
            _config.elevationKey = key;
        if (!EarthProviders::Save(cache, _config))
        {
            Status("Cannot write providers.cfg to " + Utf8(cache));
            return;
        }
        std::string error;
        _moon = moon;
        if (!Launch(cache, lat, lon, moon ? 20000000.0 : alt, error))
            Status(error);
        _moon = false;
    }

    bool ParsePlace(double& lat, double& lon)
    {
        const auto parse = [&](int id, double& value)
        {
            const std::string text = Text(id);
            char* end = nullptr;
            value = std::strtod(text.c_str(), &end);
            return !text.empty() && end && *end == 0 && std::isfinite(value);
        };
        return parse(LatId, lat) && parse(LonId, lon) && std::abs(lat) <= 84 && std::abs(lon) <= 180;
    }
    // Plan mission: the same whole-world restart, but the start mission opens in OFP's mission editor
    // (units, waypoints, triggers, Preview), whose map shows the provider's satellite image there.
    void OpenPlanner()
    {
        _editor = true;
        Enter();
        _editor = false;
    }

    // The engine starts whole-world mode at boot (the terrain renderer is built for it), so like Local maps
    // this restarts the engine: a fresh process with the Earth environment, waiting for this one to close.
    bool Launch(const std::filesystem::path& cache, double lat, double lon, double alt, std::string& error)
    {
#ifdef _WIN32
        std::error_code ec;
        // The jet start: not in the editor, nor from orbit or for the moon (free flight goes there).
        const bool jet = _jet && !_editor && !_moon && alt <= 1000000;
        const auto fixture = cache / "fixture";
        const auto mission = fixture / "earth-preview.abel";
        const auto world = fixture / "earth-preview.wrp";
        std::filesystem::create_directories(mission, ec);
        {
            // An authored empty RVW4 container: no retail world, models or placements (as the launch script).
            std::vector<uint8_t> data(12 + 256 * 256 * 4 + 512 * 32 + 128, 0);
            std::memcpy(data.data(), "4WVR", 4);
            const uint32_t size = 256;
            std::memcpy(&data[4], &size, 4);
            std::memcpy(&data[8], &size, 4);
            const int16_t low = -100;
            for (size_t i = 0; i < 256 * 256; ++i)
            {
                std::memcpy(&data[12 + 2 * i], &low, 2);
                data[12 + 256 * 256 * 2 + 2 * i] = 1;
            }
            std::memcpy(&data[12 + 256 * 256 * 4], "landtext\\mo.pac", 15);
            std::memcpy(&data[12 + 256 * 256 * 4 + 32], "o\\pt.paa", 8);
            std::ofstream file(world, std::ios::binary | std::ios::trunc);
            file.write(reinterpret_cast<const char*>(data.data()), std::streamsize(data.size()));
            std::ofstream sqm(mission / "mission.sqm", std::ios::trunc);
            sqm << WholeWorldMissionSqm(jet ? WholeWorldJetClass() : std::string());
            const auto initScript = mission / "init.sqs";
            {
                // The Desert Island ICBM site (assets/earth/icbm, engine content): its scripts go into the
                // mission, and it sets itself up only when the player starts near the island.
                wchar_t modulePath[32768]{};
                bool icbm = false;
                if (GetModuleFileNameW(nullptr, modulePath, 32768))
                {
                    const auto source = std::filesystem::path(modulePath).parent_path() / "assets" / "earth" / "icbm";
                    for (const auto& entry : std::filesystem::directory_iterator(source, ec))
                        if (entry.path().extension() == ".sqs")
                            icbm |= std::filesystem::copy_file(entry.path(), mission / entry.path().filename(),
                                                               std::filesystem::copy_options::overwrite_existing, ec);
                }
                std::ofstream init(initScript, std::ios::trunc);
                init << "; OpenPoseidon whole world\n";
                if (icbm)
                    init << "[] exec \"icbm_init.sqs\"\n";
                // The jet start: the mission places the plane "FLY" (engine running, gear up); once it exists it goes
                // up to JetHeight above the ground, level, at JetSpeed along its heading.
                if (jet)
                {
                    std::ofstream(mission / "jet_start.sqs", std::ios::trunc)
                        << WholeWorldJetStartSqs(WholeWorldJetClass() == JetClass ? JetSpeed : JetFallbackSpeed);
                    init << "[] exec \"jet_start.sqs\"\n";
                }
                // Test aid: a whole day in one minute (0.02 h every 0.05 s), to judge sunrise, noon, sunset
                // and night lighting from one spot. Broken cloud too, so the decks' lighting can be judged.
                if (_dayCycle)
                    init << "; one day per minute (Day cycle test option)\n"
                            "0 setOvercast 0.55\n"
                            "#loop\n~0.05\nskipTime 0.02\ngoto \"loop\"\n";
            }
            if (!file || !sqm)
            {
                error = "Cannot write the whole-world start files to " + Utf8(fixture);
                return false;
            }
        }
        wchar_t exePath[32768]{};
        if (!GetModuleFileNameW(nullptr, exePath, 32768))
        {
            error = "Cannot locate the engine executable.";
            return false;
        }
        const std::string executable = Utf8(std::filesystem::path(exePath));
        const bool orbit = alt > 1000000;
        std::vector<std::string> args = {executable,
                                         "--render=wgpu",
                                         "--wait-for-parent",
                                         std::to_string(GetCurrentProcessId()),
                                         "--test-mission",
                                         Utf8(mission),
                                         "--test-world",
                                         Utf8(world),
                                         "--test-world-hour",
                                         "12",
                                         "--vd",
                                         "20000",
                                         "--log-file",
                                         Utf8((cache / "earth-preview.log"))};
        if (GEngine)
        {
            const WindowMode mode = GEngine->GetCurrentWindowMode();
            args.insert(args.end(), {"--display-mode", mode == WindowMode::Windowed ? "windowed" :
                                     mode == WindowMode::Borderless ? "borderless" : "exclusive",
                                     "--width", std::to_string(GEngine->Width()),
                                     "--height", std::to_string(GEngine->Height())});
        }
        // On foot the mission's soldier stands at map [6400,6400] -- the chosen place -- and is set down on the
        // streamed ground as it arrives (Man::Simulate); the near ground follows him as he moves.
        if (_editor)
            args.push_back("--test-editor");
        else if ((!_onFoot && !jet) || _moon)
            args.insert(args.end(), {"--test-world-freefly", "6400", "6400", Number(alt, 0), "30", orbit ? "-89.9" : "-20"});
        if (Foundation::AppConfig::Instance().DevMode())
            args.push_back("--dev"); // the Earth panel (Go to a place, clearance) lives in the dev panel
        std::vector<const char*> argv;
        for (const auto& arg : args)
            argv.push_back(arg.c_str());
        argv.push_back(nullptr);

        SDL_Environment* environment = SDL_CreateEnvironment(true);
        const SDL_PropertiesID properties = SDL_CreateProperties();
        const std::string cacheText = Utf8(cache), latText = Number(lat, 6), lonText = Number(lon, 6);
        const auto nasa = cache / "blue-marble-june-5400.jpg";
        const bool prepared = std::filesystem::exists(cache / "surface" / "lux-ortho-2023.jpg", ec) ||
                              std::filesystem::exists(cache / "surface" / "lux-context-2023.jpg", ec);
        bool configured = environment && properties;
        const auto set = [&](const char* name, const std::string& value)
        { configured = configured && SDL_SetEnvironmentVariable(environment, name, value.c_str(), true); };
        set("POSEIDON_WHOLE_WORLD", "1");
        set("POSEIDON_EARTH_LATITUDE", latText);
        set("POSEIDON_EARTH_LONGITUDE", lonText);
        set("POSEIDON_EARTH_CACHE", cacheText);
        set("POSEIDON_EARTH_IMAGERY", std::filesystem::exists(nasa, ec) ? Utf8(nasa) : std::string());
        set("POSEIDON_EARTH_SURFACE", prepared ? "1" : "0");
        set("POSEIDON_EARTH_START_MOON", _moon ? "1" : "0");
        const bool osm = _config.contentId == "overpass", vector = _config.contentId == "openfreemap",
                   mainRoads = _config.contentId == "overpass-main";
        set("POSEIDON_EARTH_CONTENT_OVERPASS", osm ? _config.contentUrl : std::string());
        set("POSEIDON_EARTH_CONTENT_OVERPASS_MAIN", mainRoads ? _config.contentUrl : std::string());
        set("POSEIDON_EARTH_CONTENT_VECTOR", vector ? "1" : "0");
        // overpass-main: roads from Overpass, buildings (Overture) as with OpenFreeMap; none from Overpass itself
        set("POSEIDON_EARTH_BUILDINGS", osm || vector || mainRoads ? "1" : "0");
        set("POSEIDON_EARTH_FEATURES", osm || vector || mainRoads ? "1" : "0");
        set("POSEIDON_EARTH_LIVE_WEATHER", _config.liveWeather ? "1" : "0");
        // (WGR_GRASS is no longer forced to 0 here: the menu entry predates the Earth grass (2026-10-11,
        // TerrainWgpu::UploadEarthGrass), and the switch left every menu launch of the Whole World without a blade.
        // The player's own WGR_GRASS is inherited.)
        set("WGR_TERRAIN_RESOURCE_REUSE", "1");
        configured = configured && SDL_SetPointerProperty(properties, SDL_PROP_PROCESS_CREATE_ARGS_POINTER, argv.data()) &&
                     SDL_SetPointerProperty(properties, SDL_PROP_PROCESS_CREATE_ENVIRONMENT_POINTER, environment);
        SDL_Process* process = configured ? SDL_CreateProcessWithProperties(properties) : nullptr;
        if (!process)
            error = std::string("Cannot start whole-world mode: ") + SDL_GetError();
        if (properties)
            SDL_DestroyProperties(properties);
        if (environment)
            SDL_DestroyEnvironment(environment);
        if (!process)
            return false;
        SDL_DestroyProcess(process);
        Application::Instance().m_validateQuit = true;
        Application::Instance().m_closeRequest = true;
        return true;
#else
        (void)cache, (void)lat, (void)lon, (void)alt;
        error = "Whole-world restart is currently available on Windows.";
        return false;
#endif
    }

  public:
    explicit WholeWorldDisplay(ControlsContainer* parent) : WholeWorldScreen(parent)
    {
        _idd = WholeWorldMenuId;
        _config = EarthProviders::Load(WorldStreamCache());
        _jet = LoadJet(WorldStreamCache());
        for (int i = 0; i < int(EarthProviders::ImageryPresets().size()); ++i)
            if (_config.imageryId == EarthProviders::ImageryPresets()[i].id)
                _imagery = i;
        for (int i = 0; i < int(EarthProviders::ElevationPresets().size()); ++i)
            if (_config.elevationId == EarthProviders::ElevationPresets()[i].id)
                _elevation = i;
        AddControl("RscText", "Panel", PanelId, "", 0.04f, 0.10f, 0.92f, 0.80f);
        AddControl("RscText", "Title", 62112, "WHOLE WORLD", 0.06f, 0.12f, 0.50f, 0.05f);
        AddControl("RscButton", "Jet", JetId, "", 0.52f, 0.12f, 0.42f, 0.05f);
        AddControl("RscListBox", "Places", ListId, "", 0.06f, 0.19f, 0.42f, 0.38f);
        AddControl("RscButton", "LiveWeather", LiveWeatherId, "", 0.06f, 0.58f, 0.42f, 0.05f);
        AddControl("RscText", "LatLabel", 62113, "Latitude", 0.52f, 0.19f, 0.16f, 0.05f);
        AddControl("RscEdit", "Lat", LatId, "", 0.70f, 0.19f, 0.24f, 0.05f);
        AddControl("RscText", "LonLabel", 62114, "Longitude", 0.52f, 0.25f, 0.16f, 0.05f);
        AddControl("RscEdit", "Lon", LonId, "", 0.70f, 0.25f, 0.24f, 0.05f);
        AddControl("RscText", "AltLabel", 62115, "Altitude (m)", 0.52f, 0.31f, 0.16f, 0.05f);
        AddControl("RscEdit", "Alt", AltId, "", 0.70f, 0.31f, 0.24f, 0.05f);
        AddControl("RscButton", "Imagery", ImageryId, "", 0.52f, 0.39f, 0.42f, 0.05f);
        AddControl("RscButton", "Elevation", ElevationId, "", 0.52f, 0.45f, 0.42f, 0.05f);
        AddControl("RscText", "KeyLabel", 62116, "API key", 0.52f, 0.52f, 0.16f, 0.05f);
        AddControl("RscEdit", "Key", KeyId, "", 0.70f, 0.52f, 0.24f, 0.05f);
        AddControl("RscButton", "Content", ContentId, "", 0.52f, 0.58f, 0.42f, 0.05f);
        AddControl("RscButton", "Ground", GroundId, "", 0.06f, 0.52f, 0.42f, 0.05f);
        AddControl("RscButton", "Start", StartId, "", 0.52f, 0.64f, 0.42f, 0.05f);
        AddControl("RscButton", "DayCycle", DayCycleId, "", 0.06f, 0.64f, 0.42f, 0.05f);
        AddControl("RscText", "Status", StatusId, "", 0.06f, 0.70f, 0.88f, 0.11f);
        AddControl("RscButton", "Enter", EnterId, "Enter whole world", 0.06f, 0.82f, 0.32f, 0.05f);
        AddControl("RscButton", "Plan", PlanId, "Mission editor", 0.40f, 0.82f, 0.32f, 0.05f);
        AddControl("RscButton", "Back", BackId, "Back", 0.74f, 0.82f, 0.20f, 0.05f);
        if (auto* list = dynamic_cast<CListBox*>(GetCtrl(ListId)))
        {
            for (const auto& place : Places)
                list->AddString(place.name);
            list->SetCurSel(0);
        }
        SetEdit(KeyId, !_config.imageryKey.empty() ? _config.imageryKey : _config.elevationKey);
        Pick(0);
        ShowProviders();
    }
    void OnButtonClicked(int idc) override
    {
        if (idc == PlanId)
            OpenPlanner();
        else if (idc == BackId)
            Exit(2);
        else if (idc == EnterId)
            Enter();
        else if (idc == ImageryId)
        {
            _imagery = (_imagery + 1) % int(EarthProviders::ImageryPresets().size());
            ShowProviders();
        }
        else if (idc == JetId)
        {
            _jet = !_jet;
            SaveJet(WorldStreamCache(), _jet);
            ShowProviders();
        }
        else if (idc == LiveWeatherId)
        {
            _config.liveWeather = !_config.liveWeather;
            // persists at once (providers.cfg), not only when the player enters the world
            auto saved = EarthProviders::Load(WorldStreamCache());
            saved.liveWeather = _config.liveWeather;
            if (!EarthProviders::Save(WorldStreamCache(), saved))
                LOG_WARN(UI, "Whole World: cannot write providers.cfg for the live weather choice");
            ShowProviders();
        }
        else if (idc == GroundId)
        {
            _config.groundId = EarthProviders::NextGround(_config.groundId);
            // persists at once (providers.cfg), like the live weather choice
            auto saved = EarthProviders::Load(WorldStreamCache());
            saved.groundId = _config.groundId;
            if (!EarthProviders::Save(WorldStreamCache(), saved))
                LOG_WARN(UI, "Whole World: cannot write providers.cfg for the ground choice");
            ShowProviders();
        }
        else if (idc == DayCycleId)
        {
            _dayCycle = !_dayCycle;
            ShowProviders();
        }
        else if (idc == StartId)
        {
            _onFoot = !_onFoot;
            ShowProviders();
        }
        else if (idc == ContentId)
        {
            // off -> OpenFreeMap vector tiles (keyless CDN) -> Overpass main roads (one request per ~40 km tile)
            // -> Overpass everything (shared server, cell by cell) -> off
            _config.contentId = EarthProviders::NextContent(_config.contentId);
            ShowProviders();
        }
        else if (idc == ElevationId)
        {
            _elevation = (_elevation + 1) % int(EarthProviders::ElevationPresets().size());
            ShowProviders();
        }
        else
            Display::OnButtonClicked(idc);
    }
    void OnSimulate(EntityAI* vehicle) override
    {
        if (auto* list = dynamic_cast<CListBox*>(GetCtrl(ListId)); list && list->GetCurSel() != _selected)
            Pick(list->GetCurSel());
        Display::OnSimulate(vehicle);
    }
};
} // namespace

std::string WholeWorldJetClass()
{
    const ParamEntry* jet = (Pars >> "CfgVehicles").FindEntry(JetClass);
    return jet && jet->IsClass() ? JetClass : JetFallbackClass;
}

std::string WholeWorldMissionSqm(const std::string& jetClass)
{
    std::ostringstream sqm;
    const bool jet = !jetClass.empty();
    // The full layout OFP's editor writes: the editor's loader (the Mission editor button opens this
    // file in it) refuses a mission without its empty Waypoints/Sensors/Markers classes, and reads the
    // weather as startWeather/forecastWeather. Starts at overcast 0.3.
    const char* intel = "  class Intel {startWeather=0.3;forecastWeather=0.3;startFog=0;forecastFog=0;"
                        "year=1985;month=6;day=21;hour=12;minute=0;};\n";
    const char* empty = "  class Vehicles {items=0;};\n  class Markers {items=0;};\n  class Sensors {items=0;};\n";
    // (the F-16 comes from the @OP_Jet pack: the mission names its addon)
    const std::string addOns = jetClass == JetClass ? "  addOns[]={\"op_jet\"};\n" : "  addOns[]={};\n";
    sqm << "version=11;\nclass Mission\n{\n" << addOns << "  addOnsAuto[]={};\n  randomSeed=42;\n" << intel
        << "  class Groups\n  {\n    items=1;\n    class Item0\n    {\n      side=\"WEST\";\n"
           "      class Vehicles\n      {\n        items=1;\n        class Item0\n        {\n"
           "          position[]={6400,0,6400};\n          id=0;\n          side=\"WEST\";\n"
        // The jet start: the player is the pilot of a plane placed "FLY" (AICenter: engine running, gear up).
        << (jet ? std::string("          azimut=30;\n          special=\"FLY\";\n          vehicle=\"") + jetClass + "\";\n"
                : std::string("          vehicle=\"SoldierWB\";\n"))
        << "          player=\"PLAYER COMMANDER\";\n          leader=1;\n"
           "          skill=0.6;\n        };\n      };\n"
           "      class Waypoints {items=0;};\n      class Sensors {items=0;};\n    };\n  };\n"
        << empty << "};\n";
    for (const char* section : {"Intro", "OutroWin", "OutroLoose"})
        sqm << "class " << section << "\n{\n  addOns[]={};\n  addOnsAuto[]={};\n  randomSeed=1;\n" << intel
            << "  class Groups {items=0;};\n" << empty << "};\n";
    return sqm.str();
}

std::string WholeWorldJetStartSqs(double speed)
{
    // Once the plane exists: up to JetHeight above the ground, level, at `speed` (m/s) along its own heading
    // (setVelocity is world x east, y north, z up). setPos refuses until the streamed Earth ground under the plane
    // is resident (a few seconds after the start), so it is tried again every 0.2 s for up to 60 s; meanwhile the
    // plane flies at the "FLY" placement's height.
    char text[512];
    std::snprintf(text, sizeof(text),
                  "; OpenPoseidon whole world: Start in the jet (in the air)\n"
                  "_j = vehicle player\n_n = 0\n#lift\n~0.2\n_n = _n + 1\n_p = getPos _j\n_d = getDir _j\n"
                  "_j setPos [_p select 0, _p select 1, %.0f]\n"
                  "_j setVelocity [%.2f * sin _d, %.2f * cos _d, 0]\n"
                  "? (getPos _j select 2) < %.0f and _n < 300 : goto \"lift\"\n",
                  JetHeight, speed, speed, JetHeight * 0.9);
    return text;
}

Display* CreateWholeWorldDisplay(ControlsContainer* parent)
{
    return new WholeWorldDisplay(parent);
}

std::string WholeWorldEditorMission()
{
    const char* cache = std::getenv("POSEIDON_EARTH_CACHE");
    const auto base = cache && *cache ? std::filesystem::u8path(cache) : WorldStreamCache();
    return Utf8(base / "fixture" / "earth-preview.abel" / "mission.sqm");
}

bool RelaunchWholeWorldEditor(double latitude, double longitude, std::string& error)
{
#ifdef _WIN32
    const char* cacheText = std::getenv("POSEIDON_EARTH_CACHE");
    const auto cache = cacheText && *cacheText ? std::filesystem::u8path(cacheText) : WorldStreamCache();
    const auto fixture = cache / "fixture";
    wchar_t exePath[32768]{};
    if (!GetModuleFileNameW(nullptr, exePath, 32768))
    {
        error = "Cannot locate the engine executable.";
        return false;
    }
    char lat[64], lon[64];
    std::snprintf(lat, sizeof(lat), "%.6f", latitude);
    std::snprintf(lon, sizeof(lon), "%.6f", longitude);
    std::vector<std::string> args = {Utf8(std::filesystem::path(exePath)), "--render=wgpu", "--wait-for-parent",
                                     std::to_string(GetCurrentProcessId()), "--test-mission",
                                     Utf8(fixture / "earth-preview.abel"), "--test-world",
                                     Utf8(fixture / "earth-preview.wrp"), "--test-world-hour", "12", "--vd", "20000",
                                     "--log-file", Utf8(cache / "earth-preview.log"), "--test-editor"};
    if (GEngine)
    {
        const WindowMode mode = GEngine->GetCurrentWindowMode();
        args.insert(args.end(), {"--display-mode", mode == WindowMode::Windowed ? "windowed" :
                                 mode == WindowMode::Borderless ? "borderless" : "exclusive",
                                 "--width", std::to_string(GEngine->Width()), "--height", std::to_string(GEngine->Height())});
    }
    if (Foundation::AppConfig::Instance().DevMode())
        args.push_back("--dev");
    std::vector<const char*> argv;
    for (const auto& arg : args)
        argv.push_back(arg.c_str());
    argv.push_back(nullptr);
    // Everything else (providers, content, cache) carries over from this whole-world process.
    SDL_Environment* environment = SDL_CreateEnvironment(true);
    const SDL_PropertiesID properties = SDL_CreateProperties();
    bool configured = environment && properties &&
                      SDL_SetEnvironmentVariable(environment, "POSEIDON_EARTH_LATITUDE", lat, true) &&
                      SDL_SetEnvironmentVariable(environment, "POSEIDON_EARTH_LONGITUDE", lon, true);
    configured = configured && SDL_SetPointerProperty(properties, SDL_PROP_PROCESS_CREATE_ARGS_POINTER, argv.data()) &&
                 SDL_SetPointerProperty(properties, SDL_PROP_PROCESS_CREATE_ENVIRONMENT_POINTER, environment);
    SDL_Process* process = configured ? SDL_CreateProcessWithProperties(properties) : nullptr;
    if (!process)
        error = std::string("Cannot restart whole-world mode: ") + SDL_GetError();
    if (properties)
        SDL_DestroyProperties(properties);
    if (environment)
        SDL_DestroyEnvironment(environment);
    if (!process)
        return false;
    SDL_DestroyProcess(process);
    Application::Instance().m_validateQuit = true;
    Application::Instance().m_closeRequest = true;
    return true;
#else
    (void)latitude, (void)longitude;
    error = "Whole-world restart is currently available on Windows.";
    return false;
#endif
}
} // namespace Poseidon
