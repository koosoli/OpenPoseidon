// SPDX-License-Identifier: GPL-3.0-or-later
// PACK-MATERIAL-EXTRAS: the pure part of the legacy material-override catalogue. The base catalogue is
// op_ground_materials\materials.json; any other mounted pack may add entries on top of it with
// <its own pbo prefix>\materials-extra.json (same schema). Header-only so a unit test can exercise the merge.
#pragma once

#include <algorithm>
#include <cctype>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace Poseidon::MaterialOverride
{
// File a pack ships (inside its own pbo prefix) to contribute entries; same schema as materials.json.
inline constexpr const char* kExtraManifestName = "materials-extra.json";

struct Material
{
    std::string albedo;
    std::string normal;
    std::string sourceArchive;
    std::string detailNormal;
    float detailNormalMetres = 0.0f;
    // OFP-BUILDINGS-V2: the normal map carries a parallax height in R ("pom": true); the GPU-driven object path then
    // marches it (OBJECT-POM) on every section that draws this texture, not only on `objectpom` LODs.
    bool pom = false;
    // OFP-BUILDINGS-V2 roofs: "align": "downslope" -- the replacement is authored with its rows along u and its
    // downslope along +v; the GPU-driven shader lays it in each face's plane (v down the world slope, in metres)
    // instead of the model's UVs, whatever their rotation and scale (gpu_driven.wgsl align_downslope_uv), and the
    // section samples with wrap.
    bool alignDownslope = false;
    float alignRows = 0.0f;   // tile rows per texture repeat, a row gap at v = 0 (ROOF-ANTITILE); 0 = no shuffle
    float alignMetres = 0.0f; // metres per texture repeat; 0 = the shader's 4 m
    // OFP-MATERIALS: the replacement's own PBR map, bound in the SMDI lane (EngineWgpu.cpp). `arh` = R AO,
    // G roughness, B/A height (the ground-pbr.json layout); `orm` = glTF R AO, G roughness, B metal. Without a
    // field the `<normal stem>_arh.paa` sibling is looked for (TextureBankWgpu::LegacyPbr).
    std::string pbr;
    bool pbrOrm = false;
    bool aoInAlbedo = true; // the albedo already has the AO multiplied in (the bakers do)
    std::string family;     // optional: the OfpMaterial family name of this replacement
    float roughness = -1.0f, metal = -1.0f, reflectance = -1.0f; // < 0: the family preset
    bool pbrProbed = false;
};

using Catalogue = std::unordered_map<std::string, Material>;

// Merge one extra file's entries into the catalogue. An extra entry replaces a base (or earlier extra) entry with
// the same `source` key. Returns how many existing entries were replaced. Duplicates inside one `extra` list:
// the later one wins (it is a later override of the same file's own earlier line).
inline size_t MergeExtra(Catalogue& base, std::vector<std::pair<std::string, Material>> extra)
{
    size_t replaced = 0;
    for (auto& [source, material] : extra)
    {
        const auto it = base.find(source);
        if (it != base.end())
        {
            it->second = std::move(material);
            ++replaced;
        }
        else
            base.emplace(source, std::move(material));
    }
    return replaced;
}

// Deterministic order for several packs' extra files: case-insensitive by prefix, so mount order (which depends on
// directory enumeration) never decides which pack wins. The later prefix overrides the earlier.
inline void SortPrefixes(std::vector<std::string>& prefixes)
{
    const auto key = [](const std::string& s)
    {
        std::string k = s;
        for (char& c : k)
            c = c == '/' ? '\\' : static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        return k;
    };
    std::stable_sort(prefixes.begin(), prefixes.end(),
                     [&](const std::string& a, const std::string& b) { return key(a) < key(b); });
}
} // namespace Poseidon::MaterialOverride
