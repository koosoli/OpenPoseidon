// AI-DESIGN-RANGE: see AIDesignRange.hpp for what and why.

#include <Poseidon/AI/AIDesignRange.hpp>

#include <Poseidon/Foundation/Framework/Log.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdlib>
#include <string>

namespace Poseidon::AIDesignRange
{
namespace
{
std::string Normalise(std::string_view dir)
{
    std::string s(dir);
    for (char& c : s)
    {
        if (c == '\\')
            c = '/';
        else if (c >= 'A' && c <= 'Z')
            c = static_cast<char>(c - 'A' + 'a');
    }
    while (s.starts_with("./"))
        s.erase(0, 2);
    while (s.starts_with("/"))
        s.erase(0, 1);
    return s;
}

// The retail campaign PBOs (Campaigns\1985.pbo, Campaigns\resistance.pbo) and single-mission PBOs
// (Missions\*.pbo) of ARMA: Cold War Assault, as GetMissionDirectory() names them.
constexpr std::array<std::string_view, 2> kStockCampaigns{"campaigns/1985/", "campaigns/resistance/"};
constexpr std::array<std::string_view, 18> kStockSingleMissions{
    "01takethecar.abel", "02infantry.abel",   "03bomberman.cain",   "04helitrain.abel",  "05heavymetal.eden",
    "06ninjas.eden",     "07shadowkiller.abel", "08lonewolf.cain",  "09sniperteam.cain", "10commander.abel",
    "11cleansweepii.eden", "a01revenge.abel", "a02vulcan.abel",     "b01helitrain2.cain", "b02hmmwv.abel",
    "b03chinook.eden",   "c01convoy.eden",    "c02battlefields.eden"};

std::atomic<bool>& EnabledRef()
{
    static std::atomic<bool> on{[] { const char* v = std::getenv("AI_DESIGN_RANGE"); return !(v && v[0] == '0'); }()};
    return on;
}

// Simulation-thread state (mission selection, InitGeneral and scripts all run there).
bool gStock = false;
float gRequested = 0.0f;
float gScriptVD = 0.0f;
} // namespace

bool IsStockMissionDirectory(std::string_view missionDir)
{
    const std::string s = Normalise(missionDir);
    for (std::string_view c : kStockCampaigns)
        if (s.starts_with(c) && s.size() > c.size())
            return true;
    // menu cutscenes from the base anims/ bank (a mod's own anims/ sits under its root, not here)
    if (s.starts_with("anims/") && s.size() > 6)
        return true;
    constexpr std::string_view kMissions = "missions/";
    if (!s.starts_with(kMissions))
        return false;
    std::string_view name(s);
    name.remove_prefix(kMissions.size());
    if (const size_t slash = name.find('/'); slash != std::string_view::npos)
    {
        if (slash + 1 != name.size())
            return false; // a deeper path is not a mission directory
        name = name.substr(0, slash);
    }
    return std::find(kStockSingleMissions.begin(), kStockSingleMissions.end(), name) != kStockSingleMissions.end();
}

float DesignViewDistance(bool enabled, bool stock, float requested, float scriptVD)
{
    if (!enabled)
        return 0.0f;
    if (requested > 0.0f)
        return requested;
    if (!stock)
        return 0.0f;
    return scriptVD > 0.0f ? scriptVD : kOriginalViewDistance;
}

float TacticalRange(float viewDistance, float rainDensity, float sunDiffuseR, float fog)
{
    // Landscape::Simulate, 2001, unchanged
    float rainVisibility = (1 - rainDensity) * viewDistance + 350 * rainDensity;
    float nightVisibility = std::clamp(sunDiffuseR * 4, 0.75f, 1.0f);
    float fogVisibility = 1.0f - fog * 0.95f;

    float noFogVisibility = rainVisibility * nightVisibility;
    float defaultFogDistance = std::min(900.0f, noFogVisibility) * fogVisibility;
    float currentFogDistance = noFogVisibility * fogVisibility;

    float tacRange = defaultFogDistance;
    const float defFogThold = 0.6f;
    if (fogVisibility > defFogThold)
    {
        float iFactor = (fogVisibility - defFogThold) * (1.0f / (1.0f - defFogThold));
        tacRange = iFactor * currentFogDistance + (1 - iFactor) * defaultFogDistance;
    }
    return std::clamp(tacRange, 0.1f, 1e6f);
}

bool Enabled() { return EnabledRef().load(std::memory_order_relaxed); }
void SetEnabled(bool on) { EnabledRef().store(on, std::memory_order_relaxed); }

void OnMissionSelected(std::string_view missionDir, float requested)
{
    gStock = IsStockMissionDirectory(missionDir);
    gRequested = requested > 0.0f ? requested : 0.0f;
    gScriptVD = 0.0f;
    if (gStock || gRequested > 0.0f)
        LOG_INFO(AI, "AI-DESIGN-RANGE: '{}' {} -> AI view distance {} m{}", std::string(missionDir),
                 gStock ? "stock" : "requested", gRequested > 0.0f ? gRequested : kOriginalViewDistance,
                 Enabled() ? "" : " (off: AI_DESIGN_RANGE=0)");
}

void OnMissionPhaseStart() { gScriptVD = 0.0f; }

void OnScriptViewDistance(float vd)
{
    gScriptVD = vd > 0.0f ? vd : 0.0f;
    if (gStock && gRequested <= 0.0f)
        LOG_INFO(AI, "AI-DESIGN-RANGE: mission setViewDistance {} -> AI view distance {} m", vd, Current());
}

bool StockMission() { return gStock; }

float Current() { return DesignViewDistance(Enabled(), gStock, gRequested, gScriptVD); }

float AIViewDistance(float renderedVD) { return CapViewDistance(renderedVD, Current()); }

} // namespace Poseidon::AIDesignRange
