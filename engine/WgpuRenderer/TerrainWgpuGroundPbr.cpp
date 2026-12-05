// SPDX-License-Identifier: GPL-3.0-or-later
#include "TerrainWgpuGroundPbr.hpp"
#include <Poseidon/Foundation/Framework/Log.hpp>
#include <Poseidon/Foundation/Logging/Logging.hpp>
#include <Poseidon/IO/Streams/QBStream.hpp>
#include <cjson/cJSON.h>
#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <string>

namespace Poseidon
{
namespace
{
std::string LowerPath(const char* s)
{
    std::string r = s ? s : "";
    for (char& c : r)
        c = c == '/' ? '\\' : static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return r;
}

// Pack-relative and a PAA, as the material-override catalog requires of its own paths.
bool SafePaa(const std::string& p)
{
    return !p.empty() && p.front() != '\\' && p.find(':') == std::string::npos && p.find("..") == std::string::npos &&
           p.ends_with(".paa");
}

unsigned s_switchedMask = 0;

std::vector<GroundPbrSet> Parse(const std::string& text, const char* manifest);

// a mounted pack's catalog file, empty when it is not mounted or not in the pack
std::string ReadPacked(const char* manifest)
{
    std::string text;
    if (!QIFStreamB::AutoBank(manifest))
        return text;
    QIFStreamB file;
    file.AutoOpen(manifest);
    const int length = file.rest();
    if (length <= 0 || length > 65536)
        return text;
    text.assign(static_cast<size_t>(length), '\0');
    file.read(text.data(), length);
    return text;
}

std::vector<GroundPbrSet> Load()
{
    std::vector<GroundPbrSet> sets;
    constexpr const char* manifest = "op_ground_materials\\ground_pbr.json";
    std::string text;
    // WGR_GROUND_PBR_CATALOG=<file>, a DEV lever: the catalog from a file on disk instead of the pack
    // (the textures still come from the mounted pack), so candidate sets can be compared side by side
    // without rebuilding the pack
    if (const char* over = std::getenv("WGR_GROUND_PBR_CATALOG"); over != nullptr && over[0] != '\0')
    {
        std::ifstream in(over, std::ios::binary);
        text.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
        LOG_INFO(Graphics, "Ground PBR: catalog from {} ({} bytes, WGR_GROUND_PBR_CATALOG)", over, text.size());
    }
    if (text.empty())
    {
        if (!QIFStreamB::AutoBank(manifest))
        {
            LOG_WARN(Graphics, "Ground PBR: {} is not mounted (stage @OP_VisualUpgrade); the retail ground stays", manifest);
            return sets;
        }
        QIFStreamB file;
        file.AutoOpen(manifest);
        const int length = file.rest();
        if (length <= 0 || length > 65536)
        {
            // an installed pack that predates GROUND-PBR: its prefix mounts, the file is not in it
            LOG_WARN(Graphics, "Ground PBR: {} is missing or empty in the mounted pack (stage @OP_VisualUpgrade); "
                     "the retail ground stays", manifest);
            return sets;
        }
        text.assign(static_cast<size_t>(length), '\0');
        file.read(text.data(), length);
    }
    sets = Parse(text, manifest);
    // GROUND-PBR-SNOW with the owner's Megascans snow (@OP_FabSnow, compiled-only, LICENSE-FAB.md; OP_FAB_SNOW=0
    // leaves it out): that pack's catalog replaces the entries of the same name (snow, snowthin)
    if (const char* v = std::getenv("OP_FAB_SNOW"); v == nullptr || v[0] != '0')
    {
        constexpr const char* fab = "op_fab_snow\\ground_pbr.json";
        const std::string over = ReadPacked(fab);
        if (!over.empty())
            for (GroundPbrSet& o : Parse(over, fab))
            {
                const auto it = std::find_if(sets.begin(), sets.end(), [&](const GroundPbrSet& x) { return x.name == o.name; });
                LOG_INFO(Graphics, "Ground PBR: {} from {} ({})", o.name, fab, it != sets.end() ? "replaces" : "adds");
                if (it != sets.end())
                    *it = std::move(o);
                else
                    sets.push_back(std::move(o));
            }
    }
    return sets;
}

std::vector<GroundPbrSet> Parse(const std::string& text, const char* manifest)
{
    std::vector<GroundPbrSet> sets;
    cJSON* root = cJSON_Parse(text.c_str());
    if (!root)
    {
        LOG_WARN(Graphics, "Ground PBR: {} does not parse", manifest);
        return sets;
    }
    const cJSON* api = cJSON_GetObjectItemCaseSensitive(root, "api");
    cJSON* kinds = cJSON_GetObjectItemCaseSensitive(root, "kinds");
    // GROUND-PBR-ALL: the catalog is merged across packs. A later pack's ground_pbr.json (@OP_FabGround, Megascans,
    // compiled-only; WGR_FAB_GROUND=1) replaces the entry of the same name in place, or appends a new one.
    if (const char* fab = std::getenv("WGR_FAB_GROUND");
        (fab == nullptr || fab[0] == '1') && cJSON_IsObject(kinds) && std::getenv("WGR_GROUND_PBR_CATALOG") == nullptr)
    {
        constexpr const char* fabManifest = "op_fab_ground\\ground_pbr.json";
        if (QIFStreamB::AutoBank(fabManifest))
        {
            QIFStreamB file;
            file.AutoOpen(fabManifest);
            const int length = file.rest();
            std::string fabText(static_cast<size_t>(std::max(length, 0)), '\0');
            if (length > 0 && length <= 65536)
                file.read(fabText.data(), length);
            else
                fabText.clear();
            if (cJSON* fabRoot = fabText.empty() ? nullptr : cJSON_Parse(fabText.c_str()))
            {
                const cJSON* fabKinds = cJSON_GetObjectItemCaseSensitive(fabRoot, "kinds");
                const cJSON* fe;
                int merged = 0;
                cJSON_ArrayForEach(fe, fabKinds)
                {
                    if (!fe->string)
                        continue;
                    if (cJSON_GetObjectItemCaseSensitive(kinds, fe->string))
                        cJSON_ReplaceItemInObjectCaseSensitive(kinds, fe->string, cJSON_Duplicate(fe, true));
                    else
                        cJSON_AddItemToObject(kinds, fe->string, cJSON_Duplicate(fe, true));
                    ++merged;
                }
                LOG_INFO(Graphics, "Ground PBR: merged {} entries from {} (WGR_FAB_GROUND)", merged, fabManifest);
                cJSON_Delete(fabRoot);
            }
            else
                LOG_WARN(Graphics, "Ground PBR: {} is empty or does not parse", fabManifest);
        }
        else
            LOG_WARN(Graphics, "Ground PBR: WGR_FAB_GROUND=1 but {} is not mounted (@OP_FabGround)", fabManifest);
    }
    if (cJSON_IsNumber(api) && api->valuedouble == 1 && cJSON_IsObject(kinds))
    {
        const cJSON* entry;
        cJSON_ArrayForEach(entry, kinds)
        {
            const auto str = [&](const cJSON* o, const char* key)
            {
                const cJSON* v = o ? cJSON_GetObjectItemCaseSensitive(o, key) : nullptr;
                return LowerPath(cJSON_IsString(v) ? v->valuestring : "");
            };
            const auto num = [&](const cJSON* o, const char* key, float fallback)
            {
                const cJSON* v = o ? cJSON_GetObjectItemCaseSensitive(o, key) : nullptr;
                return cJSON_IsNumber(v) ? static_cast<float>(v->valuedouble) : fallback;
            };
            GroundPbrSet set;
            set.name = entry->string ? entry->string : "";
            set.kind = GroundPbr::KindFromName(set.name);
            // GROUND-PBR-ALL: an entry may name the kind it serves ("kind"), so a second set can sit before the
            // first of its kind (the cliff set before rock), and carry a switch that does NOT hide the whole kind
            // in the one-launch flip ("plainSwitch", default off)
            if (const cJSON* kn = cJSON_GetObjectItemCaseSensitive(entry, "kind"); cJSON_IsString(kn))
                set.kind = GroundPbr::KindFromName(kn->valuestring);
            if (const cJSON* ps = cJSON_GetObjectItemCaseSensitive(entry, "plainSwitch"); cJSON_IsString(ps))
            {
                const std::string var = ps->valuestring;
                // ROAD-ASPHALT2: the runway set rides the road switch (WGR_ROAD_ASPHALT2), so one switch flips the
                // rebuilt asphalt on the roads and the runway alike
                const bool known = var.starts_with("WGR_GROUND_PBR_") || var == "WGR_ROAD_ASPHALT2";
                if (!known || !GroundPbr::SwitchOn(var.c_str(), cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(entry, "defaultOn"))))
                {
                    LOG_INFO(Graphics, "Ground PBR: set {} is off ({}=1 turns it on)", set.name, var);
                    continue;
                }
            }
            // the kind's own switch (default off until the owner has seen captures)
            const cJSON* sw = cJSON_GetObjectItemCaseSensitive(entry, "switch");
            if (cJSON_IsString(sw))
            {
                if (set.kind > 0 && set.kind < 32)
                    s_switchedMask |= 1u << set.kind;
                const std::string var = sw->valuestring;
                const cJSON* def = cJSON_GetObjectItemCaseSensitive(entry, "defaultOn");
                if (!var.starts_with("WGR_GROUND_PBR_"))
                {
                    LOG_WARN(Graphics, "Ground PBR: entry '{}' names switch '{}', not WGR_GROUND_PBR_*", set.name, var);
                    continue;
                }
                // GROUND-ALLMAPS: Kolgujev's moor and peat are on with the switch, whatever the mounted pack's
                // "defaultOn" says (a 2026-11-18 run had them off: KindOf tagged the tundra, no set drew it, and
                // 82 % of the island fell to the flat far colour)
                const bool allMapsKind = GroundPbr::AllMaps() && (set.kind == 8 || set.kind == 9);
                if (!GroundPbr::SwitchOn(var.c_str(), cJSON_IsTrue(def) || allMapsKind))
                {
                    LOG_INFO(Graphics, "Ground PBR: kind {} is off ({}=1 turns it on)", set.name, var);
                    continue;
                }
            }
            const auto textures = [&](const cJSON* o, GroundPbrTextures& t)
            {
                if (!cJSON_IsObject(o))
                    return;
                t.albedo = str(o, "albedo");
                t.normal = str(o, "normal");
                t.arh = str(o, "arh");
                t.metres = num(o, "metres", 0.0f);
                t.amount = num(o, "amount", 1.0f);
                t.pomDepth = num(o, "pomDepth", 0.0f);
            };
            textures(entry, set.base);
            textures(cJSON_GetObjectItemCaseSensitive(entry, "variant"), set.variant);
            textures(cJSON_GetObjectItemCaseSensitive(entry, "variant2"), set.variant2);
            set.detailMetres = num(entry, "detailMetres", 0.0f);
            set.nearMetres = num(entry, "nearMetres", set.nearMetres);
            set.heightContrast = num(entry, "heightContrast", set.heightContrast);
            set.normalStrength = num(entry, "normalStrength", set.normalStrength);
            set.tone = num(entry, "tone", set.tone);
            set.aoStrength = num(entry, "aoStrength", set.aoStrength);
            set.farScale = num(entry, "farScale", set.farScale);
            set.macro = num(entry, "macro", set.macro);
            set.wetness = num(entry, "wetness", set.wetness);
            set.hexRotation = num(entry, "hexRotation", set.hexRotation);
            set.brightness = num(entry, "brightness", set.brightness);
            set.saturation = num(entry, "saturation", set.saturation);
            set.chroma = std::clamp(num(entry, "chroma", set.chroma), 0.0f, 1.0f);
            set.tint = std::clamp(num(entry, "tint", set.tint), -1.0f, 1.0f);
            set.farContrast = std::clamp(num(entry, "farContrast", set.farContrast), 0.5f, 3.0f);
            set.pomMetres = num(entry, "pomMetres", set.pomMetres);
            set.shoreWet = num(entry, "shoreWet", set.shoreWet);
            set.steep = num(entry, "steep", set.steep);
            set.minShare = std::clamp(num(entry, "minCornerShare", set.minShare), 0.0f, 1.0f);
            if (set.kind != 0 && !GroundPbr::KindEnabled(set.kind))
            {
                LOG_INFO(Graphics, "Ground PBR: kind {} is off (WGR_GROUND_PBR_{}=1 turns it on)", set.name,
                         set.kind == 1 ? "SAND" : set.kind == 2 ? "ROCK" : "GRAVEL");
                continue;
            }
            const auto optional = [](const GroundPbrTextures& t) { return t.albedo.empty() || t.Valid(); };
            if (set.kind == 0 || !set.base.Valid() || !optional(set.variant) || !optional(set.variant2) ||
                !(set.detailMetres == 0.0f || (set.detailMetres >= 0.02f && set.detailMetres < set.base.metres)) ||
                !(set.nearMetres >= 5.0f && set.nearMetres <= 500.0f) || !(set.farScale > 0.05f && set.farScale <= 1.0f) ||
                !(set.pomMetres >= 2.0f && set.pomMetres <= 60.0f) || !(set.shoreWet >= 0.0f && set.shoreWet <= 1.0f))
            {
                LOG_WARN(Graphics, "Ground PBR: rejected invalid entry '{}'", set.name);
                continue;
            }
            LOG_INFO(Graphics, "Ground PBR: kind {} ({}) = {} at {} m; variants '{}' '{}'", set.name, set.kind,
                     set.base.albedo, set.base.metres, set.variant.albedo, set.variant2.albedo);
            sets.push_back(std::move(set));
        }
    }
    else
        LOG_WARN(Graphics, "Ground PBR: incompatible catalog {}", manifest);
    cJSON_Delete(root);
    return sets;
}
} // namespace

bool GroundPbrTextures::Valid() const
{
    return SafePaa(albedo) && SafePaa(normal) && normal.ends_with("_nohq.paa") && SafePaa(arh) && metres >= 0.1f &&
           metres <= 100.0f && amount >= 0.0f && amount <= 1.0f && pomDepth >= 0.0f && pomDepth <= 0.5f;
}

bool GroundPbr::Enabled()
{
    static const bool on = []
    {
        // on by default since 2026-11-06 (owner); WGR_GROUND_PBR=0 turns it off
        const char* v = std::getenv("WGR_GROUND_PBR");
        return v == nullptr || v[0] != '0';
    }();
    return on;
}

bool GroundPbr::AllMaps()
{
    static const bool on = []
    {
        // Default ON since 2026-11-18 (owner: "mach auch den neuen ofp boden standart"); WGR_GROUND_ALLMAPS=0 = before.
        const char* v = std::getenv("WGR_GROUND_ALLMAPS");
        return !(v != nullptr && v[0] == '0');
    }();
    return on && Enabled();
}

bool GroundPbr::PomAll()
{
    static const bool on = []
    {
        const auto off = [](const char* name)
        {
            const char* v = std::getenv(name);
            return v != nullptr && v[0] == '0';
        };
        return !off("WGR_GROUND_POM_ALL") && !off("WGR_GROUND_POM");
    }();
    return on && Enabled();
}

bool GroundPbr::RetailArh()
{
    static const bool on = []
    {
        const char* v = std::getenv("WGR_OFP_GROUND_PBR");
        return v == nullptr || v[0] != '0';
    }();
    return on;
}

bool GroundPbr::KindEnabled(int kind)
{
    // terrain.wgsl TWK_*: 1 sand, 2 rock, 5 gravel (shaders/mod.rs defines GROUND_PBR_HARD on the same switches)
    const auto on = [](const char* name)
    {
        const char* v = std::getenv(name);
        return v != nullptr && v[0] == '1';
    };
    static const bool all = on("WGR_GROUND_PBR_HARD");
    // Sand default ON since 2026-11-10 (owner); =0 turns it off.
    static const bool sand = all || [] { const char* v = std::getenv("WGR_GROUND_PBR_SAND"); return v == nullptr || v[0] != '0'; }();
    // Rock and gravel default ON since 2026-11-07 (owner saw the sheets); =0 turns each off. Sand stays opt-in.
    const auto onByDefault = [](const char* name)
    {
        const char* v = std::getenv(name);
        return v == nullptr || v[0] != '0';
    };
    static const bool rock = all || onByDefault("WGR_GROUND_PBR_ROCK");
    static const bool gravel = all || onByDefault("WGR_GROUND_PBR_GRAVEL");
    switch (kind)
    {
    case 1: return sand;
    case 2: return rock;
    case 5: return gravel;
    default: return true;
    }
}

unsigned GroundPbr::SwitchedKindMask()
{
    Catalog();
    return s_switchedMask;
}

bool GroundPbr::SwitchedKindsHidden()
{
    const char* v = std::getenv("WGR_GROUND_PBR_SWITCHED_HIDDEN");
    return v != nullptr && v[0] == '1';
}

bool GroundPbr::SwitchOn(const char* variable, bool defaultOn)
{
    if (!Enabled())
        return false;
    const char* v = std::getenv(variable);
    if (v == nullptr || v[0] == '\0')
        return defaultOn;
    return v[0] != '0';
}

int GroundPbr::KindFromName(const std::string& name)
{
    // 8 = moor, 9 = peat (terrain kinds). 10 = snow, 11 = snowthin (GROUND-PBR-SNOW): no terrain kinds; their sets ride
    // the dynamic snow cover (terrain.wgsl snow_pbr): snow the deep cover, snowthin the thin and the pressed (tracks, paths)
    static const char* const names[] = {"", "sand", "rock", "grass", "forest", "gravel", "dirt", "field", "moor", "peat", "snow", "snowthin", "asphalt"};
    for (int k = 1; k < 13; ++k)
        if (name == names[k])
            return k;
    return 0;
}

const std::vector<GroundPbrSet>& GroundPbr::Catalog()
{
    // Read on first use: the world's terrain build, after the addon packs are mounted.
    static const std::vector<GroundPbrSet> catalog = Load();
    return catalog;
}
} // namespace Poseidon
