// OFP-MATERIALS: the curated table over OfpMaterial.hpp's built-in rules.
//
// op_ground_materials\ofp_materials.json (source: content/default-packs/visual/ofp-materials.json):
//
//   { "api": 1,
//     "textures": { "data\\zed_x.pac": "brick", ... },            exact texture -> family
//     "rules":    [ { "token": "barabizna", "family": "wood" } ],  substrings of the texture stem, in order
//     "families": { "brick": { "roughness": 0.85, "metal": 0, "reflectance": 0.45, "derive": 0.7,
//                              "aoStrength": 0.8 } } }             preset overrides
//
// Read once: the pack is mounted before the first world section registers. Missing or malformed, the built-in
// rules stand alone, so a source build without the content pack still classifies every surface.

#include "EngineWgpuOfpMaterial.hpp"

#include <Poseidon/Foundation/Framework/Log.hpp>
#include <Poseidon/IO/Streams/QBStream.hpp>
#include <cjson/cJSON.h>

#include <array>
#include <cstdlib>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace Poseidon
{
namespace
{
namespace OM = OfpMaterial;

struct Table
{
    std::unordered_map<std::string, OM::Family> textures;
    std::vector<std::pair<std::string, OM::Family>> rules;
    std::array<OM::Params, size_t(OM::Family::Count)> presets{};
};

std::string Key(std::string_view path)
{
    std::string key = OM::Lower(path);
    const auto start = key.find_first_not_of('/');
    key.erase(0, start == std::string::npos ? key.size() : start);
    return key;
}

const Table& GetTable()
{
    static Table table;
    static std::once_flag once;
    std::call_once(once,
                   []
                   {
                       for (int i = 0; i < int(OM::Family::Count); ++i)
                           table.presets[i] = OM::Preset(OM::Family(i));
                       constexpr const char* path = "op_ground_materials\\ofp_materials.json";
                       if (!QIFStreamB::AutoBank(path))
                       {
                           LOG_INFO(Graphics, "OFP-MATERIALS: no curated table ({}); built-in rules only", path);
                           return;
                       }
                       QIFStreamB file;
                       file.AutoOpen(path);
                       const int length = file.rest();
                       if (length <= 0 || length > (1 << 20))
                           return;
                       std::string text(static_cast<size_t>(length), '\0');
                       file.read(text.data(), length);
                       cJSON* root = cJSON_Parse(text.c_str());
                       if (!root)
                       {
                           LOG_WARN(Graphics, "OFP-MATERIALS: {} does not parse; built-in rules only", path);
                           return;
                       }
                       const auto famOf = [](const cJSON* v)
                       { return cJSON_IsString(v) ? OM::FamilyFromName(v->valuestring) : OM::Family::None; };
                       if (const cJSON* tex = cJSON_GetObjectItemCaseSensitive(root, "textures"); cJSON_IsObject(tex))
                       {
                           const cJSON* e;
                           cJSON_ArrayForEach(e, tex)
                           {
                               const OM::Family f = famOf(e);
                               if (f != OM::Family::None && e->string)
                                   table.textures[Key(e->string)] = f;
                           }
                       }
                       if (const cJSON* rules = cJSON_GetObjectItemCaseSensitive(root, "rules"); cJSON_IsArray(rules))
                       {
                           const cJSON* e;
                           cJSON_ArrayForEach(e, rules)
                           {
                               const cJSON* token = cJSON_GetObjectItemCaseSensitive(e, "token");
                               const OM::Family f = famOf(cJSON_GetObjectItemCaseSensitive(e, "family"));
                               if (cJSON_IsString(token) && *token->valuestring && f != OM::Family::None)
                                   table.rules.emplace_back(OM::Lower(token->valuestring), f);
                           }
                       }
                       if (const cJSON* fams = cJSON_GetObjectItemCaseSensitive(root, "families"); cJSON_IsObject(fams))
                       {
                           const cJSON* e;
                           cJSON_ArrayForEach(e, fams)
                           {
                               const OM::Family f = e->string ? OM::FamilyFromName(e->string) : OM::Family::None;
                               if (f == OM::Family::None)
                                   continue;
                               OM::Params& p = table.presets[size_t(f)];
                               for (auto [key, out] : {std::pair{"roughness", &p.roughness}, std::pair{"metal", &p.metal},
                                                       std::pair{"reflectance", &p.reflectance},
                                                       std::pair{"derive", &p.derive},
                                                       std::pair{"aoStrength", &p.aoStrength}})
                                   if (const cJSON* v = cJSON_GetObjectItemCaseSensitive(e, key); cJSON_IsNumber(v))
                                       *out = std::clamp(static_cast<float>(v->valuedouble), 0.0f, 1.0f);
                           }
                       }
                       cJSON_Delete(root);
                       LOG_INFO(Graphics, "OFP-MATERIALS: curated table: {} textures, {} rules", table.textures.size(),
                                table.rules.size());
                   });
    return table;
}
} // namespace

bool OfpMaterialsEnabled()
{
    static const bool on = []
    {
        // Default ON since 2026-11-25 (owner); WGR_OFP_MATERIALS=0 = off (the shader side is compiled out too).
        const char* v = std::getenv("WGR_OFP_MATERIALS");
        return !(v && v[0] == '0');
    }();
    return on;
}

OfpMaterial::Params OfpFamilyPreset(OfpMaterial::Family family)
{
    return GetTable().presets[size_t(family) < size_t(OM::Family::Count) ? size_t(family) : 0];
}

OfpMaterial::Params ResolveOfpMaterial(std::string_view texturePath, std::string_view modelPath, bool isVehicle)
{
    const Table& t = GetTable();
    const std::string key = Key(texturePath);
    OM::Family f = OM::Family::None;
    if (const auto it = t.textures.find(key); it != t.textures.end())
        f = it->second;
    if (f == OM::Family::None)
    {
        const std::string_view stem = OM::StemOf(key);
        for (const auto& [token, family] : t.rules)
            if (stem.find(token) != std::string_view::npos)
            {
                f = family;
                break;
            }
    }
    if (f == OM::Family::None)
        f = OM::Classify(texturePath, modelPath, isVehicle).family;
    return t.presets[size_t(f)];
}
} // namespace Poseidon
