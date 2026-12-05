
#include <Poseidon/World/Model/ModelCache.hpp>
#include <cctype>
#include <cstring>
#include <Poseidon/World/Model/Model.hpp>
#include <Poseidon/Asset/Formats/Common/FormatDetector.hpp>
#include <utility>
#include <Poseidon/Foundation/Types/Pointers.hpp>
#include <Poseidon/Asset/Formats/P3D/ODOLLoader.hpp>
#include <Poseidon/Asset/Formats/P3D/MLODLoader.hpp>
#include <Poseidon/Asset/Addon/VirtualPath.hpp>
#include <Poseidon/IO/FileServer.hpp>
#include <Poseidon/IO/Streams/ModelCompressedSourceBirth.hpp>
#include <Poseidon/Foundation/Framework/Log.hpp>
#include <Poseidon/World/Model/ModelDerivedCache.hpp>
#include <Poseidon/IO/Streams/QBStream.hpp>
#include <cjson/cJSON.h>
#include <cstdlib>
#include <unordered_map>
#include <unordered_set>
#include <algorithm>
#include <cctype>
#include <fstream>
#include <cstring>
#include <vector>
#include <limits>
#include <optional>
#include <cmath>
#include <cstdint>

namespace Poseidon
{
using namespace Asset::Formats;

std::string ModelCache::normalizePath(const std::string& path) const
{
    // AST-015: one canonical form, not a platform-dependent one.
    //
    // This previously chose the separator by #ifdef _WIN32, so `ca\air\x.p3d` and
    // `ca/air/x.p3d` produced two cache keys on Linux and one on Windows -- the
    // same model cached twice, or not, depending on the host. A Real Virtuality
    // virtual path is platform-independent identity, so it normalises the same way
    // everywhere.
    return Asset::VirtualPath::Parse(path).canonical();
}

namespace
{
// OP's model redirects: a stock model name -> its replacement in the visual pack
// (op_ground_materials\models.json, {"api":1,"models":[{"source":..., "model":...}]}). The first
// is the hedges (owner, 2026-10-13: OFP's krovi* hedges are a few flat cards each; the pack's
// generate_hedges.py builds denser ones). The shape keeps the stock name, so every placement,
// map symbol and cache key is unchanged; only the bytes come from the pack. OP_HEDGES=0 turns
// the redirects off. Read once the pack is mounted (an early lookup returns nothing and retries).
// The name of geometry variant k of `name`: `_op<k>` before the extension (variant 0 is `name`).
std::string VariantName(const std::string& name, int k)
{
    const size_t dot = name.find_last_of('.');
    const size_t slash = name.find_last_of("\\/");
    const size_t at = (dot != std::string::npos && (slash == std::string::npos || dot > slash)) ? dot : name.size();
    return name.substr(0, at) + "_op" + std::to_string(k) + name.substr(at);
}

// canonical stock name -> number of geometry variants (1 + the manifest's "variants"), filled with the
// redirects below
std::unordered_map<std::string, int>& VariantCounts()
{
    static std::unordered_map<std::string, int> counts;
    return counts;
}

// FOREST-MIX: a redirected forest block whose variants are forest STANDS (models.json "stand", from the Grove
// recipe's "stands"): variant k covers the share shares[k] of the world, in patches of about `cell` metres whose
// borders a low-frequency warp of `warp` metres bends, so neighbouring blocks share a stand type instead of a
// per-block salt-and-pepper pick. Default ON since 2026-11-18 (OP_GROVE_FOREST_MIX=0 off); off, variant 0 everywhere.
struct StandField
{
    float cell = 300.0f;
    float warp = 80.0f;
    uint32_t seed = 0;
    std::vector<float> cumulative; // running sum of the shares, normalised to end at 1
    std::string optin;
};
std::unordered_map<std::string, StandField>& StandFields()
{
    static std::unordered_map<std::string, StandField> fields;
    return fields;
}

// canonical variant name -> the stock source it is a variant of (as the manifest spells it)
std::unordered_map<std::string, std::string>& VariantStocks()
{
    static std::unordered_map<std::string, std::string> stocks;
    return stocks;
}

// integer lattice hash -> [0, 1); no transcendental, so every machine computes the same stand
float StandHash(int32_t i, int32_t j, uint32_t salt)
{
    uint32_t h = static_cast<uint32_t>(i) * 0x8da6b343u ^ static_cast<uint32_t>(j) * 0xd8163841u ^ salt * 0xcb1ab31fu;
    h ^= h >> 16;
    h *= 0x7feb352du;
    h ^= h >> 15;
    h *= 0x846ca68bu;
    h ^= h >> 16;
    return static_cast<float>(h >> 8) * (1.0f / 16777216.0f);
}

// smooth value noise in [0, 1) over a lattice of spacing 1
float StandValueNoise(float x, float z, uint32_t salt)
{
    const float fx = std::floor(x), fz = std::floor(z);
    const int32_t i = static_cast<int32_t>(fx), j = static_cast<int32_t>(fz);
    float tx = x - fx, tz = z - fz;
    tx = tx * tx * (3.0f - 2.0f * tx);
    tz = tz * tz * (3.0f - 2.0f * tz);
    const float a = StandHash(i, j, salt), b = StandHash(i + 1, j, salt);
    const float c = StandHash(i, j + 1, salt), d = StandHash(i + 1, j + 1, salt);
    const float lo = a + (b - a) * tx, hi = c + (d - c) * tx;
    return lo + (hi - lo) * tz;
}

// the stand index at world (x, z): the nearest jittered cell centre of the warped position (Worley), whose own
// hash picks the stand by the cumulative shares, so each stand covers about its share of the cells
int StandAt(const StandField& f, float x, float z)
{
    const float warpScale = 1.0f / (f.cell * 1.7f);
    const float wx = x + f.warp * (2.0f * StandValueNoise(x * warpScale, z * warpScale, f.seed + 11u) - 1.0f);
    const float wz = z + f.warp * (2.0f * StandValueNoise(x * warpScale, z * warpScale, f.seed + 23u) - 1.0f);
    const float gx = wx / f.cell, gz = wz / f.cell;
    const int32_t ci = static_cast<int32_t>(std::floor(gx)), cj = static_cast<int32_t>(std::floor(gz));
    float best = 1e30f;
    int32_t bi = ci, bj = cj;
    for (int32_t dj = -1; dj <= 1; ++dj)
        for (int32_t di = -1; di <= 1; ++di)
        {
            const int32_t i = ci + di, j = cj + dj;
            const float px = static_cast<float>(i) + 0.15f + 0.7f * StandHash(i, j, f.seed + 31u);
            const float pz = static_cast<float>(j) + 0.15f + 0.7f * StandHash(i, j, f.seed + 47u);
            const float d = (px - gx) * (px - gx) + (pz - gz) * (pz - gz);
            if (d < best)
            {
                best = d;
                bi = i;
                bj = j;
            }
        }
    const float u = StandHash(bi, bj, f.seed + 59u);
    for (size_t k = 0; k < f.cumulative.size(); ++k)
        if (u < f.cumulative[k])
            return static_cast<int>(k);
    return 0;
}

// canonical stock name -> its ground scatter sets (models.json "scatter"), filled with the redirects below
std::unordered_map<std::string, std::vector<ModelCache::Scatter>>& Scatters()
{
    static std::unordered_map<std::string, std::vector<ModelCache::Scatter>> scatters;
    return scatters;
}

// the scatter's view of the other world objects: forest models that are not open ground ("scatter_forest") and the
// road name fragments ("scatter_roads"), from every manifest that applied a scatter
std::unordered_set<std::string>& ScatterForest()
{
    static std::unordered_set<std::string> names;
    return names;
}
std::vector<std::string>& ScatterRoads()
{
    static std::vector<std::string> fragments;
    return fragments;
}

// An opt-in item ("optin": "<ENV>") applies only with that variable set to 1: features the owner has not accepted
// yet ship in the pack switched off (OP_TREES, 2026-11-01). OP_TREES (the procedural trees, PTREE-001) is on by
// default since 2026-11-05 (owner): unset applies, OP_TREES=0 keeps the stock/SWV trees. The forest ground
// (OP_FOREST_GROUND, OP_UNDERGROWTH, OP_FAB_FOREST) is on by default since 2026-11-06 (owner, from the stage-2
// captures: "Yes, all on"); =0 turns each off. OP_UNDERGROWTH (the procedural ferns, bushes, saplings and litter)
// is OFF by default since 2026-11-08 (owner: "cheap and lazy"): the renderer's UNDERGROWTH-RICH ring replaces it;
// OP_UNDERGROWTH=1 brings it back.
bool OptedIn(const cJSON* item)
{
    const cJSON* optin = cJSON_GetObjectItemCaseSensitive(item, "optin");
    if (!cJSON_IsString(optin))
        return true;
    return ModelCache::OptInEnabled(optin->valuestring);
}
} // namespace

bool ModelCache::OptInEnabled(const char* name)
{
    if (!name || !name[0])
        return true;
    // OP_GROVE_TREES default ON (owner, 2026-11-15: "make the grove trees the new default"); =0 opts out.
    // OP_GROVE_SINGLES default ON (owner, 2026-11-15: "i want all ofp trees replaced"): @OP_GroveSingles, the single
    // trees and bushes as Grove Studio trees; =0 opts out.
    // OP_GROVE_FOREST_MIX default ON (owner, 2026-11-18: "yes, make mixed forest default"); =0 = every block as before.
    static const char* const kDefaultOn[] = {"OP_TREES", "OP_FOREST_GROUND", "OP_FAB_FOREST", "OP_GROVE_TREES",
                                             "OP_GROVE_SINGLES", "OP_GROVE_FOREST_MIX"};
    bool defaultOn = false;
    for (const char* item : kDefaultOn)
        defaultOn = defaultOn || std::strcmp(name, item) == 0;
    // OP_FOREST_TREES (on by default since 2026-11-08) now defaults to the opposite of Grove: Grove replaces the
    // same forest blocks, and every Grove measurement and look round ran with OP_FOREST_TREES=0. With Grove off
    // (OP_GROVE_TREES=0) the forest blocks come back as before.
    if (std::strcmp(name, "OP_FOREST_TREES") == 0)
        defaultOn = !OptInEnabled("OP_GROVE_TREES");
    const char* on = std::getenv(name);
    return on ? on[0] == '1' : defaultOn;
}

bool ModelCache::RedirectsDisabled()
{
    const char* v = std::getenv("OP_HEDGES");
    return v && v[0] == '0';
}

bool ModelCache::ManifestMounted(const char* manifest)
{
    return manifest && QIFStreamB::AutoBank(manifest);
}

namespace
{

// One scatter set (see ModelCache::Scatter); false when it places nothing (no count, no present piece, opted out).
bool ParseScatterSet(const cJSON* set, ModelCache::Scatter& s)
{
    if (!cJSON_IsObject(set) || !OptedIn(set))
        return false;
    const auto number = [](const cJSON* o, const char* key, float fallback) {
        const cJSON* v = cJSON_GetObjectItemCaseSensitive(o, key);
        return cJSON_IsNumber(v) ? static_cast<float>(v->valuedouble) : fallback;
    };
    const auto range = [](const cJSON* o, const char* key, float& lo, float& hi) {
        const cJSON* v = cJSON_GetObjectItemCaseSensitive(o, key);
        if (cJSON_IsNumber(v))
            lo = hi = static_cast<float>(v->valuedouble);
        else if (cJSON_IsArray(v) && cJSON_GetArraySize(v) == 2 && cJSON_IsNumber(cJSON_GetArrayItem(v, 0)) &&
                 cJSON_IsNumber(cJSON_GetArrayItem(v, 1)))
        {
            lo = static_cast<float>(cJSON_GetArrayItem(v, 0)->valuedouble);
            hi = static_cast<float>(cJSON_GetArrayItem(v, 1)->valuedouble);
        }
    };
    const auto strings = [](const cJSON* o, const char* key) {
        std::vector<std::string> out;
        const cJSON* item;
        const cJSON* list = cJSON_GetObjectItemCaseSensitive(o, key);
        cJSON_ArrayForEach(item, list)
            if (cJSON_IsString(item))
                out.emplace_back(item->valuestring);
        return out;
    };
    s.count = static_cast<int>(number(set, "count", 0.0f));
    s.spacing = number(set, "spacing", s.spacing);
    s.margin = number(set, "margin", s.margin);
    if (const cJSON* edge = cJSON_GetObjectItemCaseSensitive(set, "edge"); cJSON_IsObject(edge))
    {
        s.edgeCount = static_cast<int>(number(edge, "count", 0.0f));
        s.edgeBand = number(edge, "band", s.edgeBand);
        s.edgeOutside = number(edge, "outside", s.edgeOutside);
    }
    if (const cJSON* road = cJSON_GetObjectItemCaseSensitive(set, "road"); cJSON_IsObject(road))
    {
        s.roadCount = static_cast<int>(number(road, "count", 0.0f));
        s.roadClear = number(road, "clear", s.roadClear);
        s.roadBand = std::max(number(road, "band", s.roadBand), s.roadClear);
    }
    if (const cJSON* name = cJSON_GetObjectItemCaseSensitive(set, "name"); cJSON_IsString(name))
        s.name = name->valuestring;
    const cJSON* piece;
    cJSON_ArrayForEach(piece, cJSON_GetObjectItemCaseSensitive(set, "pieces"))
    {
        const cJSON* m = cJSON_GetObjectItemCaseSensitive(piece, "model");
        if (!cJSON_IsString(m) || !QIFStreamB::AutoBank(m->valuestring))
            continue;
        ModelCache::ScatterPiece p;
        p.model = m->valuestring;
        p.weight = number(piece, "weight", 1.0f);
        p.edgeWeight = number(piece, "edge_weight", p.weight);
        p.sink = number(piece, "sink", 0.0f);
        p.tilt = number(piece, "tilt", 1.0f);
        range(piece, "scale", p.scaleMin, p.scaleMax);
        p.tags = strings(piece, "tags");
        if (const cJSON* cluster = cJSON_GetObjectItemCaseSensitive(piece, "cluster"); cJSON_IsObject(cluster))
        {
            float lo = 0.0f, hi = 0.0f;
            range(cluster, "count", lo, hi);
            p.clusterMin = static_cast<int>(lo);
            p.clusterMax = static_cast<int>(hi);
            range(cluster, "radius", p.clusterRadiusMin, p.clusterRadiusMax);
            p.clusterTags = strings(cluster, "tags");
        }
        s.pieces.push_back(std::move(p));
    }
    return (s.count > 0 || s.edgeCount > 0 || s.roadCount > 0) && !s.pieces.empty();
}

// One manifest's entries into `redirects` (and the variant counts). A later manifest's entry for the
// same stock model replaces an earlier one, variants included.
size_t LoadModelRedirects(const char* manifest, std::unordered_map<std::string, std::string>& redirects)
{
    QIFStreamB file;
    file.AutoOpen(manifest);
    const int length = file.rest();
    if (length <= 0 || length > 4 * 1024 * 1024)
        return 0;
    std::string text(static_cast<size_t>(length), '\0');
    file.read(text.data(), length);
    cJSON* root = cJSON_Parse(text.c_str());
    if (!root)
        return 0;
    size_t applied = 0;
    const cJSON* api = cJSON_GetObjectItemCaseSensitive(root, "api");
    const cJSON* models = cJSON_GetObjectItemCaseSensitive(root, "models");
    if (cJSON_IsNumber(api) && api->valuedouble == 1 && cJSON_IsArray(models))
    {
        // named scatter sets the entries refer to ("scatter": "<name>" or a list of names), so a pack scattering the
        // same sets on ten stock models writes them once
        const cJSON* namedSets = cJSON_GetObjectItemCaseSensitive(root, "scatter_sets");
        bool anyScatter = false;
        const cJSON* entry;
        cJSON_ArrayForEach(entry, models)
        {
            const cJSON* source = cJSON_GetObjectItemCaseSensitive(entry, "source");
            const cJSON* model = cJSON_GetObjectItemCaseSensitive(entry, "model");
            if (!OptedIn(entry))
                continue;
            // a ground scatter around the stock model (@OP_ForestGround): no model of its own, the stock one stays.
            // Two packs scattering on the same stock model (@OP_ForestGround and @OP_FabForest) add their sets up.
            const cJSON* scatter = cJSON_GetObjectItemCaseSensitive(entry, "scatter");
            if (cJSON_IsString(source) && scatter)
            {
                std::vector<const cJSON*> sets;
                const auto add = [&](const cJSON* item) {
                    if (cJSON_IsString(item))
                        item = cJSON_GetObjectItemCaseSensitive(namedSets, item->valuestring);
                    if (cJSON_IsObject(item))
                        sets.push_back(item);
                };
                if (cJSON_IsArray(scatter))
                {
                    const cJSON* item;
                    cJSON_ArrayForEach(item, scatter)
                        add(item);
                }
                else
                    add(scatter);
                for (const cJSON* set : sets)
                {
                    ModelCache::Scatter s;
                    if (!ParseScatterSet(set, s))
                        continue;
                    Scatters()[Asset::VirtualPath::Parse(source->valuestring).canonical()].push_back(std::move(s));
                    anyScatter = true;
                    ++applied;
                }
            }
            if (!cJSON_IsString(source) || !cJSON_IsString(model) || !QIFStreamB::AutoBank(model->valuestring))
                continue;
            const std::string stock = Asset::VirtualPath::Parse(source->valuestring).canonical();
            redirects[stock] = model->valuestring;
            ++applied;
            // geometry variants (owner, 2026-11-01: "slight variation so no tree is the same as another"):
            // each further model answers its own synthetic stock name, see ModelCache::VariantFor
            int count = 1;
            const cJSON* variants = cJSON_GetObjectItemCaseSensitive(entry, "variants");
            if (cJSON_IsArray(variants))
            {
                const cJSON* variant;
                cJSON_ArrayForEach(variant, variants)
                {
                    if (!cJSON_IsString(variant) || !QIFStreamB::AutoBank(variant->valuestring))
                        break; // variants are numbered in order: a missing one ends the set
                    const std::string variantKey =
                        Asset::VirtualPath::Parse(VariantName(source->valuestring, count)).canonical();
                    redirects[variantKey] = variant->valuestring;
                    VariantStocks()[variantKey] = source->valuestring;
                    ++count;
                }
            }
            StandFields().erase(stock);
            const cJSON* stand = cJSON_GetObjectItemCaseSensitive(entry, "stand");
            const cJSON* shares = stand ? cJSON_GetObjectItemCaseSensitive(stand, "shares") : nullptr;
            if (count > 1 && cJSON_IsArray(shares))
            {
                StandField f;
                const cJSON* v = cJSON_GetObjectItemCaseSensitive(stand, "cell");
                if (cJSON_IsNumber(v) && v->valuedouble > 1.0)
                    f.cell = static_cast<float>(v->valuedouble);
                v = cJSON_GetObjectItemCaseSensitive(stand, "warp");
                if (cJSON_IsNumber(v) && v->valuedouble >= 0.0)
                    f.warp = static_cast<float>(v->valuedouble);
                v = cJSON_GetObjectItemCaseSensitive(stand, "seed");
                if (cJSON_IsNumber(v))
                    f.seed = static_cast<uint32_t>(v->valuedouble);
                v = cJSON_GetObjectItemCaseSensitive(stand, "optin");
                if (cJSON_IsString(v))
                    f.optin = v->valuestring;
                // only as many stands as variants are mounted (a missing one ends the set, above)
                float sum = 0.0f;
                const cJSON* share;
                cJSON_ArrayForEach(share, shares)
                {
                    if (static_cast<int>(f.cumulative.size()) >= count || !cJSON_IsNumber(share))
                        break;
                    sum += std::max(0.0f, static_cast<float>(share->valuedouble));
                    f.cumulative.push_back(sum);
                }
                if (sum > 0.0f)
                {
                    for (float& c : f.cumulative)
                        c /= sum;
                    StandFields()[stock] = std::move(f);
                }
            }
            // a replacing entry without variants takes the earlier manifest's away
            if (count > 1)
                VariantCounts()[stock] = count;
            else
                VariantCounts().erase(stock);
        }
        if (anyScatter)
        {
            const cJSON* item;
            cJSON_ArrayForEach(item, cJSON_GetObjectItemCaseSensitive(root, "scatter_forest"))
                if (cJSON_IsString(item))
                    ScatterForest().insert(Asset::VirtualPath::Parse(item->valuestring).canonical());
            cJSON_ArrayForEach(item, cJSON_GetObjectItemCaseSensitive(root, "scatter_roads"))
            {
                if (!cJSON_IsString(item))
                    continue;
                std::string fragment = item->valuestring;
                std::transform(fragment.begin(), fragment.end(), fragment.begin(),
                               [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                if (std::find(ScatterRoads().begin(), ScatterRoads().end(), fragment) == ScatterRoads().end())
                    ScatterRoads().push_back(fragment);
            }
        }
    }
    cJSON_Delete(root);
    return applied;
}

std::unordered_map<std::string, std::string> g_redirects;
bool g_redirectsLoaded = false;

const std::string* ModelRedirect(const std::string& key)
{
    std::unordered_map<std::string, std::string>& redirects = g_redirects;
    bool& loaded = g_redirectsLoaded;
    if (!loaded)
    {
        // The visual pack's manifest, then the forest upgrade's own (@OP_ForestUpgrade, W6), then the forest
        // ground's (@OP_ForestGround: Poly Haven's CC0 rocks, stumps and deadwood on the forest squares' floor, its
        // entries opt-in with OP_FOREST_GROUND=1), then the Fab forest ground's (@OP_FabForest: Quixel Megascans,
        // compiled only, opt-in with OP_FAB_FOREST=1), then FOREST-TREES' (@OP_ForestTrees: the forest blocks
        // rebuilt from generated trees, on by default, OP_FOREST_TREES=0 off; it is LAST, so it wins over the
        // visual pack's SW Vegetation blocks for all six blocks it names. Its pack must also be in
        // ResolveDefaultContentPacks' list, or it is never mounted and the visual pack's blocks stay). Later manifests win for the stock models several name (their ground scatters add
        // up); any may be absent. The Fab trees (@OP_FabTrees: the Megaplants trees' form with our own textures,
        // compiled only, opt-in with OP_FAB_TREES=1) come after the forest upgrade, so they win for the stock
        // trees both name while they are switched on.
        // GROVE-TREES (@OP_GroveTrees, scripts/default-content/build_grove_trees.py): the same forest blocks as
        // FOREST-PROXY blocks of Grove Studio trees, on by default since 2026-11-15 (OP_GROVE_TREES=0 off); after
        // FOREST-TREES, so it wins while it is switched on. Mounted by ResolveDefaultContentPacks from assets\Mods.
        // GROVE-SINGLES (@OP_GroveSingles, scripts/default-content/build_grove_singles.py): the single trees and
        // bushes as Grove Studio trees with the stock special LODs kept, on by default (OP_GROVE_SINGLES=0 off);
        // last, so it wins over SWV, the procedural and the Fab trees for every stock model it names.
        constexpr const char* manifests[] = {"op_ground_materials\\models.json", "op_forest_upgrade\\models.json",
                                             "op_fab_trees\\models.json", "op_forest_ground\\models.json",
                                             "op_fab_forest\\models.json", "op_forest_trees\\models.json",
                                             "op_grove_trees\\models.json", "op_grove_singles\\models.json"};
        bool any = false;
        for (const char* manifest : manifests)
            any = any || QIFStreamB::AutoBank(manifest);
        if (!any)
            return nullptr;
        loaded = true;
        if (ModelCache::RedirectsDisabled())
            return nullptr;
        for (const char* manifest : manifests)
        {
            if (!QIFStreamB::AutoBank(manifest))
                continue;
            const size_t applied = LoadModelRedirects(manifest, redirects);
            LOG_INFO(Graphics, "Model redirects: {} entries applied from {}", applied, manifest);
        }
        LOG_INFO(Graphics, "Model redirects: {} stock models replaced by the visual pack (OP_HEDGES=0 to keep them)",
                 redirects.size());
    }
    const auto it = redirects.find(key);
    return it == redirects.end() ? nullptr : &it->second;
}
} // namespace

void ModelCache::ReloadRedirects()
{
    g_redirects.clear();
    g_redirectsLoaded = false;
    VariantCounts().clear();
    StandFields().clear();
    VariantStocks().clear();
    Scatters().clear();
    ScatterForest().clear();
    ScatterRoads().clear();
}

const std::vector<ModelCache::Scatter>* ModelCache::ScatterFor(const char* name)
{
    if (!name || !name[0])
        return nullptr;
    const std::string key = Asset::VirtualPath::Parse(name).canonical();
    ModelRedirect(key); // loads the manifests on first use
    const auto it = Scatters().find(key);
    return it == Scatters().end() || it->second.empty() ? nullptr : &it->second;
}

int ModelCache::ScatterRole(const char* name)
{
    if (!name || !name[0])
        return 0;
    const std::string key = Asset::VirtualPath::Parse(name).canonical();
    ModelRedirect(key); // loads the manifests on first use
    if (Scatters().empty())
        return 0;
    if (Scatters().count(key) != 0 || ScatterForest().count(key) != 0)
        return 1;
    std::string lower = key;
    std::transform(lower.begin(), lower.end(), lower.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    // (the file name only: a road fragment must not match a folder)
    const size_t slash = lower.find_last_of("\\/");
    const std::string file = slash == std::string::npos ? lower : lower.substr(slash + 1);
    for (const std::string& fragment : ScatterRoads())
        if (file.find(fragment) != std::string::npos)
            return 2;
    return 0;
}

std::string ModelCache::VariantFor(const char* name, float x, float z)
{
    if (!name || !name[0])
        return name ? name : "";
    const std::string key = Asset::VirtualPath::Parse(name).canonical();
    ModelRedirect(key); // loads the manifest (and the variant counts) on first use
    const auto& counts = VariantCounts();
    const auto it = counts.find(key);
    if (it == counts.end())
        return name;
    // FOREST-MIX: a forest block's variants are stands, picked by a world-position field (off: the plain block)
    const auto& stands = StandFields();
    if (const auto st = stands.find(key); st != stands.end())
    {
        if (!st->second.optin.empty() && !OptInEnabled(st->second.optin.c_str()))
            return name;
        const int k = std::min(StandAt(st->second, x, z), it->second - 1);
        // the stand census in the log (main thread: the world loader), every 1000 placements
        static int census[8] = {};
        static int placed = 0;
        ++census[std::clamp(k, 0, 7)];
        if (++placed % 1000 == 0)
            LOG_INFO(Graphics, "FOREST-MIX: {} forest placements by stand {} {} {} {} {} {}", placed, census[0],
                     census[1], census[2], census[3], census[4], census[5]);
        return k <= 0 ? std::string(name) : VariantName(name, k);
    }
    // a position hash, quantised to 0.5 m so float noise in a placement cannot flip the choice
    uint32_t h = static_cast<uint32_t>(static_cast<int32_t>(std::floor(x * 2.0f))) * 73856093u ^
                 static_cast<uint32_t>(static_cast<int32_t>(std::floor(z * 2.0f))) * 19349663u;
    h ^= h >> 16;
    h *= 0x7feb352du;
    h ^= h >> 15;
    const int k = static_cast<int>(h % static_cast<uint32_t>(it->second));
    return k == 0 ? std::string(name) : VariantName(name, k);
}

std::string ModelCache::StockNameOf(const char* name)
{
    if (!name || !name[0])
        return name ? name : "";
    const std::string key = Asset::VirtualPath::Parse(name).canonical();
    ModelRedirect(key); // loads the manifests on first use
    const auto it = VariantStocks().find(key);
    return it == VariantStocks().end() ? std::string(name) : it->second;
}

bool ModelCache::IsRedirected(const char* name)
{
    if (!name || !name[0])
        return false;
    return ModelRedirect(Asset::VirtualPath::Parse(name).canonical()) != nullptr;
}

std::shared_ptr<Poseidon::Model::Model> ModelCache::load(
    const std::string& filePath,
    std::shared_ptr<const ModelCompressedSourceBirth>* sourceBirth)
{
    if (sourceBirth) sourceBirth->reset();
    _stats.totalLoads++;

    std::string key = normalizePath(filePath);

    auto it = _cache.find(key);
    if (it != _cache.end())
    {
        _stats.cacheHits++;
        return it->second;
    }

    _stats.cacheMisses++;

    const std::string* redirect = ModelRedirect(key);
    auto model = loadFromFile(redirect ? *redirect : filePath, sourceBirth);
    if (!model)
    {
        _stats.loadFailures++;
        return nullptr;
    }

    _cache[key] = model;
    _stats.cachedModels = _cache.size();
    return model;
}

namespace
{

bool SameSha256(const std::string& hex, const std::array<uint8_t, 32>& raw)
{
    if (hex.size() != raw.size() * 2) return false;
    constexpr char digits[] = "0123456789abcdef";
    for (size_t i = 0; i < raw.size(); ++i)
        if (hex[i * 2] != digits[raw[i] >> 4] || hex[i * 2 + 1] != digits[raw[i] & 15])
            return false;
    return true;
}

// AST-004 -- the one seam where the derived data cache sits.
//
// Both entry points below reach the same place: source bytes in hand, a virtual
// path, and a loader that has not run. That is where a cache belongs, because it
// is the last point at which the expensive step can still be skipped and the
// first at which the key's every input is known.
//
// `contentSha` is the SHA-256 of the exact bytes handed to the parser or cache
// hit. An EMPTY sha means "the
// key cannot be completed", and the only safe response to that is to derive
// without touching the cache: a key missing an input is exactly the wrong-data
// hit this design exists to prevent.
std::shared_ptr<Poseidon::Model::Model> DeriveOrHit(const char* data, int size, const std::string& sourcePath,
                                                    const std::string& signature, const std::string& contentSha,
                                                    std::string& lastError, bool bypassCache = false)
{
    ModelDerivedCache&            cache   = ModelDerivedCache::Instance();
    const bool                    useCache = !bypassCache && cache.Enabled() && !contentSha.empty();
    Asset::Cache::DerivedAssetKey key;
    if (useCache)
    {
        key       = ModelDerivedCache::MakeKey(sourcePath, contentSha);
        auto  hit = std::make_shared<Poseidon::Model::Model>();
        if (cache.Load(key, *hit))
        {
            return hit;
        }
    }

    auto model = std::make_shared<Poseidon::Model::Model>();
    try
    {
        if (signature == "ODOL")
        {
            *model = Poseidon::Asset::Formats::ODOLLoader::loadFromBuffer(data, size, sourcePath);
        }
        else if (signature == "MLOD")
        {
            *model = Poseidon::Asset::Formats::MLODLoader::loadFromBuffer(data, size, sourcePath);
        }
        else
        {
            lastError = "unrecognised P3D signature '" + signature + "'";
            return nullptr;
        }
    }
    // Kept separate so a recognised-but-unimplemented revision is not reported as
    // a malformed file: the two call for different follow-up.
    catch (const Poseidon::Asset::Formats::P3D::UnsupportedOdolRevision& error)
    {
        lastError = error.what();
        return nullptr;
    }
    catch (const std::exception& error)
    {
        lastError = error.what();
        return nullptr;
    }
    catch (...)
    {
        lastError = "unknown exception while reading the model";
        return nullptr;
    }

    if (!model->compile() || !model->isCompiled())
    {
        lastError = "model read but failed to compile";
        return nullptr;
    }

    // Only a model that passed compile() is stored, so a cache hit is never a
    // shortcut past a validity check the cold path applies.
    if (useCache)
    {
        cache.Store(key, *model);
    }
    return model;
}

} // namespace

std::shared_ptr<Poseidon::Model::Model> ModelCache::LoadOwnedBytes(
    const char* data, size_t size, const std::string& sourcePath, std::string& error)
{
    error.clear();
    if (!data || size < 8 || size > static_cast<size_t>(std::numeric_limits<int>::max()))
    {
        error = "invalid model byte span";
        return nullptr;
    }
    return DeriveOrHit(data, static_cast<int>(size), sourcePath, std::string(data, 4), {}, error);
}

bool ModelCache::ReadSourceBytes(const std::string& name, std::vector<char>& out, std::string& resolvedPath)
{
    out.clear();
    ModelCache probe;
    const std::string key = probe.normalizePath(name);
    const std::string* redirect = ModelRedirect(key);
    resolvedPath = redirect ? *redirect : name;
    {
        std::ifstream in(resolvedPath, std::ios::binary | std::ios::ate);
        if (in)
        {
            const std::streamoff length = in.tellg();
            if (length <= 8)
                return false;
            out.resize(static_cast<size_t>(length));
            in.seekg(0);
            return bool(in.read(out.data(), length));
        }
    }
    if (!GFileServer)
        return false;
    QIFStream f;
    GFileServer->Open(f, resolvedPath.c_str());
    if (f.fail() || f.rest() < 8)
        return false;
    out.assign(f.act(), f.act() + f.rest());
    return true;
}

bool ModelCache::CaptureSourceRead(const std::string& name, std::string& resolvedPath, bool& looseFile,
                                   BankReadRequest& bankRead, uint32_t& decodedBytes)
{
    looseFile = false;
    decodedBytes = 0;
    ModelCache probe;
    const std::string key = probe.normalizePath(name);
    const std::string* redirect = ModelRedirect(key);
    resolvedPath = redirect ? *redirect : name;
    {
        std::ifstream in(resolvedPath, std::ios::binary);
        if (in)
        {
            looseFile = true;
            return true;
        }
    }
    QFBank* bank = QIFStreamB::AutoBank(resolvedPath.c_str());
    if (!bank)
        return false;
    const char* member = resolvedPath.c_str() + bank->GetPrefix().GetLength();
    std::optional<BankReadRequest> read = bank->CaptureEncodedReadRequest(member, decodedBytes);
    if (!read || (decodedBytes == 0 && read->bytes <= 8))
        return false;
    bankRead = std::move(*read);
    return true;
}

std::shared_ptr<Poseidon::Model::Model> ModelCache::LoadLooseFile(const std::string& filePath, std::string* error,
                                                                 bool* opened)
{
    std::string localError;
    std::string& lastError = error ? *error : localError;
    lastError.clear();

    std::ifstream file(filePath, std::ios::binary);
    if (!file)
    {
        if (opened)
            *opened = false;
        lastError = "cannot open file";
        return nullptr;
    }
    if (opened)
        *opened = true;

    FormatInfo info = P3DFormatDetector::DetectFormat(file);
    if (!info.isSupported)
    {
        lastError = info.errorMessage.empty() ? "unsupported format" : info.errorMessage;
        return nullptr;
    }

    // Read once, here. Both loaders' `load(path)` overloads slurped the whole file
    // themselves, so this is the same bytes by the same route -- it is hoisted so
    // the cache key can be computed from them without a second read.
    std::vector<char> bytes;
    {
        std::ifstream in(filePath, std::ios::binary | std::ios::ate);
        if (!in)
        {
            lastError = "cannot open file";
            return nullptr;
        }
        const std::streamoff length = in.tellg();
        if (length <= 0)
        {
            lastError = "empty file";
            return nullptr;
        }
        bytes.resize(static_cast<size_t>(length));
        in.seekg(0);
        if (!in.read(bytes.data(), length))
        {
            lastError = "short read";
            return nullptr;
        }
    }

    // A loose file is not a bank member, so AST-003's memo does not apply and the
    // bytes are hashed directly. Same value, no memo -- and the hash is only paid
    // when the cache is on.
    const std::string sha = ModelDerivedCache::Instance().Enabled()
                                ? ModelDerivedCache::HashBytes(bytes.data(), bytes.size())
                                : std::string();

    return DeriveOrHit(bytes.data(), static_cast<int>(bytes.size()), filePath, info.signature, sha, lastError);
}

namespace
{
ModelCache::ExternalLoader g_externalLoader = nullptr;

bool EndsWithNoCase(const std::string& s, const char* suffix)
{
    const size_t n = std::strlen(suffix);
    if (s.size() < n)
        return false;
    for (size_t i = 0; i < n; ++i)
        if (std::tolower(static_cast<unsigned char>(s[s.size() - n + i])) != suffix[i])
            return false;
    return true;
}
} // namespace

void ModelCache::SetExternalLoader(ExternalLoader loader) { g_externalLoader = loader; }
ModelCache::ExternalLoader ModelCache::GetExternalLoader() { return g_externalLoader; }

std::shared_ptr<Poseidon::Model::Model> ModelCache::loadFromFile(
    const std::string& filePath,
    std::shared_ptr<const ModelCompressedSourceBirth>* sourceBirth)
{
    // Same sequence as before the split: loose file first, PBO banks only when the loose
    // open itself fails (a loose file that fails to PARSE is a failure, not a fallback).
    bool opened = false;
    auto model = LoadLooseFile(filePath, &_lastError, &opened);
    if (!opened)
    {
        // RFG-097: a native `.xob` name is answered by the world loader's converter, not
        // by a file; the PBO route would only fail slower.
        if (g_externalLoader != nullptr && EndsWithNoCase(filePath, ".xob"))
        {
            std::string why;
            auto external = g_externalLoader(filePath, why);
            if (!external)
                _lastError = why.empty() ? "external loader declined" : why;
            return external;
        }
        // Fallback to PBO archives
        if (GFileServer)
        {
            return loadFromFileServer(filePath, sourceBirth);
        }
        _lastError = "cannot open file";
        return nullptr;
    }
    return model;
}

std::shared_ptr<Poseidon::Model::Model> ModelCache::loadFromFileServer(
    const std::string& filePath,
    std::shared_ptr<const ModelCompressedSourceBirth>* sourceBirth)
{
    // A fresh owner scope stamps the bank's actual compressed read. Returning a
    // pre-existing FileCache buffer cannot claim its earlier token for parsing.
    ModelCompressedSourceBirth::ReadScope coldRead(sourceBirth ? filePath.c_str() : nullptr);
    QIFStream f;
    GFileServer->Open(f, filePath.c_str());
    if (f.fail())
        return nullptr;

    const char* data = f.act();
    int dataSize = f.rest();
    if (dataSize < 8)
        return nullptr;

    char sig[5] = {};
    memcpy(sig, data, 4);
    std::string signature(sig);

    std::shared_ptr<const ModelCompressedSourceBirth> selectedBirth;
    if (sourceBirth && coldRead.Active() &&
        ModelCompressedSourceBirth::ReadScope::MatchesLogicalName(filePath.c_str()) &&
        signature == "ODOL" && f.GetBuffer())
        selectedBirth = f.GetBuffer()->TakeCompressedModelSourceBirthForParse();

    // FileServer selected these bytes. AutoBank/GetContentHash may instead read
    // a different mount (or return its earlier memo) for the same virtual path;
    // that hash must never key a derivation from this stream's buffer.
    const std::string sha = (ModelDerivedCache::Instance().Enabled() || selectedBirth)
        ? ModelDerivedCache::HashBytes(data, static_cast<size_t>(dataSize)) : std::string();
    if (selectedBirth && (!selectedBirth->Valid() ||
        selectedBirth->logicalName != filePath ||
        selectedBirth->decodedBytes != static_cast<uint32_t>(dataSize) ||
        !SameSha256(sha, selectedBirth->decodedSha256)))
        selectedBirth.reset();

    // A source birth means this exact owned buffer must execute the canonical
    // parser and compiler. A derived-cache hit carries no parser-executed birth.
    auto model = DeriveOrHit(data, dataSize, filePath, signature, sha, _lastError,
                             bool(selectedBirth));
    if (model && selectedBirth && sourceBirth)
    {
        *sourceBirth = std::move(selectedBirth);
        LOG_INFO(Core, "Retail cold model parser birth: source={} bytes={} scope=exact-owned-buffer",
                 filePath, dataSize);
    }
    return model;
}

bool ModelCache::isLoaded(const std::string& filePath) const
{
    std::string key = normalizePath(filePath);
    return _cache.find(key) != _cache.end();
}

std::shared_ptr<Poseidon::Model::Model> ModelCache::get(const std::string& filePath) const
{
    std::string key = normalizePath(filePath);
    auto it = _cache.find(key);
    return (it != _cache.end()) ? it->second : nullptr;
}

bool ModelCache::unload(const std::string& filePath)
{
    std::string key = normalizePath(filePath);
    auto it = _cache.find(key);
    if (it != _cache.end())
    {
        _cache.erase(it);
        _stats.cachedModels = _cache.size();
        return true;
    }
    return false;
}

void ModelCache::clear()
{
    _cache.clear();
    _stats.cachedModels = 0;
}

} // namespace Poseidon
