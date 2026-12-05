// SPDX-License-Identifier: GPL-3.0-or-later
//
// PTREE-001: procedural trees for the engine.
//
//   PoseidonTools tree presets
//   PoseidonTools tree generate --preset oak_medium -o out\procedural\trees
//       --leaf-texture content\default-packs\visual\third-party\ez-tree\leaves\oak.png
//       --bark-texture content\default-packs\visual\tree-bark\bark.png
//
// Writes <name>.p3d (MLOD: five visual LODs, Geometry, View and Fire Geometry), the leaf sheet as
// a DXT5 cutout <name>_leaves_ca.paa and the bark as DXT1 <name>_bark_co.paa, the faces naming
// them under --prefix (the path the game resolves, e.g. procedural\trees). Every written model
// is read back with MLODLoader before the command reports success.

#include "TreeCommand.hpp"

#include <Poseidon/Asset/Formats/P3D/MLODLoader.hpp>
#include <Poseidon/Asset/Formats/P3D/MLODWriter.hpp>
#include <Poseidon/Asset/Formats/P3D/ODOLLoader.hpp>
#include <Poseidon/Asset/Formats/Procedural/ForestBlock.hpp>
#include <Poseidon/Asset/Formats/Procedural/TreeGenerator.hpp>
#include <Poseidon/Graphics/Rendering/Shape/Shape.hpp>
#include <Poseidon/Graphics/Textures/Image.hpp>
#include <Poseidon/Graphics/Textures/PAAEncoder.hpp>
#include <Poseidon/Graphics/Textures/PixelFormat.hpp>

#include <cjson/cJSON.h>

#include <stb_image_resize2.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <functional>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

namespace PoseidonTools
{
namespace
{
namespace Fmt = Poseidon::Asset::Formats;
namespace Tree = Poseidon::Asset::Formats::Procedural;

struct GenerateArgs
{
    std::string preset;
    std::string paramsFile;
    std::string name;
    std::string output;
    std::string prefix = "procedural\\trees";
    std::string leafTexture;
    std::string barkTexture;
    std::string reportFile;
    std::string barkNormal;
    std::string leafNormal;
    std::string manifest;
    std::string source;
    std::string optin;
    int64_t seed = -1;
    float height = 0.0f;
    float width = 0.0f;
    int corners = 6;
    int textureSize = 1024;
    std::vector<float> leafAnchor;
    float leafSpin = 0.0f;
    int variants = 1;
    float baseResolution = 1.0f;
    bool outwardNormals = false;
    bool individualLeaves = false;
    std::string leafShape;
    int leavesPerSpray = 6;
    float leafLength = 0.12f;
    float individualShare = 1.0f;
    float hybridCardShare = 0.0f;
    int leafCorners = 5;
    std::string leafProfile; // SOLSTICE-LEAVES: "", auto, broadleaf, birch
    float leafWidth = 0.5f;
    int leafThin = 0; // LEAF-THIN levels
    bool toneAtlas = true;
    float leafGain = 0.62f;
    float leafSaturation = 0.8f;
    float toneDarkest = 0.0f; // TREES-QUALITY round 3: the deepest tone tile's brightness (0 = 1/.82/.66/.52)
    bool gameplayLods = true;
    bool goldenAngle = false;
    std::vector<std::string> skeletons; // FAB-TREES: one outside skeleton per variant instead of growth
    std::string licence;                // op_licence on every LOD (rule 1g: fab-standard)
    float spread = 1.0f;                // outside skeleton: horizontal stretch toward the stock crown's width
    // TREES-QUALITY
    std::vector<int> trunkSides, trunkStride;   // per visual LOD (0 = keep the default)
    std::vector<float> leafShare, leafCoverage; // per visual LOD (0 = keep the default)
    float rootFlare = -1.0f, rootFlareHeight = -1.0f;
    int rootFlareLobes = -1;
    float barkTile = 0.0f;
    std::vector<int> limbSides;
    float toneDarkShare = 0.0f;
};

int ListPresets()
{
    for (const std::string& name : Tree::TreePresetNames())
    {
        Tree::TreeParams p;
        std::string error;
        if (Tree::LoadTreePreset(name, p, error))
            std::cout << std::left << std::setw(14) << name << " " << (p.evergreen ? "evergreen" : "deciduous")
                      << "  levels " << p.levels << "  leaves " << p.leafType << "  map " << p.mapType << "  "
                      << p.targetHeight << " m\n";
    }
    return 0;
}

bool ReadTextFile(const std::string& path, std::string& out)
{
    std::ifstream in(path, std::ios::binary);
    if (!in)
        return false;
    std::ostringstream ss;
    ss << in.rdbuf();
    out = ss.str();
    return true;
}

int PowerOfTwo(int v, int maxEdge)
{
    int p = 4;
    while (p * 2 <= maxEdge && p * 2 <= v + v / 2)
        p *= 2;
    return p;
}

// Decoded as RGBA8 and resized to power-of-two edges (at most maxEdge): a block-compressed
// texture whose edges are not multiples of 4 is a wgpu validation error at upload (a 1254 px
// bark image blanked the whole frame on the first in-game test, 2026-11-05).
bool LoadRgba(const std::string& path, int maxEdge, std::vector<uint8_t>& rgba, int& w, int& h)
{
    const Poseidon::Image img = Poseidon::Image::FromFile(path);
    if (!img.valid())
        return false;
    const Poseidon::Image converted = img.ToRGBA();
    if (!converted.valid())
        return false;
    const int sw = converted.width(), sh = converted.height();
    w = PowerOfTwo(sw, maxEdge);
    h = PowerOfTwo(sh, maxEdge);
    if (w == sw && h == sh)
    {
        rgba = converted.data();
        return true;
    }
    rgba.assign(static_cast<size_t>(w) * static_cast<size_t>(h) * 4u, 0);
    return stbir_resize_uint8_linear(converted.data().data(), sw, sh, sw * 4, rgba.data(), w, h, w * 4, STBIR_RGBA) !=
           nullptr;
}

// The leaf texture: the sheet graded toward the landscape (photo leaf sheets read lime next to
// OFP's meadows -- generate_trees.py's first capture, and again on 2026-11-05) and, as a 2x2
// atlas, at four brightnesses for the crown's depth (TreeBuildOptions::toneTiles).
std::vector<uint8_t> LeafTexture(const std::vector<uint8_t>& sheet, int w, int h, bool atlas, float gain,
                                 float saturation, float darkest = 0.0f)
{
    // darkest > 0: the four tiles step geometrically from 1 to `darkest` (round 3: the reference's shaded
    // leaves sit ~2.3 stops under its sunlit ones; the crown-depth tone puts the deep cards on those tiles)
    float kTone[4] = {1.0f, 0.82f, 0.66f, 0.52f};
    if (darkest > 0.0f)
        for (int i = 1; i < 4; ++i)
            kTone[i] = std::pow(std::clamp(darkest, 0.05f, 1.0f), static_cast<float>(i) / 3.0f);
    // and a slight hue per tile (warmer, cooler, olive), so neighbouring leaves differ in colour as
    // well as value -- SpeedTree-style leaf-to-leaf variation
    constexpr float kTint[4][3] = {
        {1.0f, 1.0f, 1.0f}, {1.05f, 1.0f, 0.88f}, {0.94f, 1.0f, 1.04f}, {1.04f, 0.98f, 0.86f}};
    auto grade = [&](const uint8_t* src, uint8_t* dst, float tone, const float* tint)
    {
        const float r = src[0], g = src[1], b = src[2];
        const float lum = 0.2126f * r + 0.7152f * g + 0.0722f * b;
        const float k = gain * tone;
        dst[0] = static_cast<uint8_t>(std::clamp((lum + (r - lum) * saturation) * k * tint[0], 0.0f, 255.0f));
        dst[1] = static_cast<uint8_t>(std::clamp((lum + (g - lum) * saturation) * k * tint[1], 0.0f, 255.0f));
        dst[2] = static_cast<uint8_t>(std::clamp((lum + (b - lum) * saturation) * k * tint[2], 0.0f, 255.0f));
        dst[3] = src[3];
    };
    std::vector<uint8_t> out(sheet.size());
    if (!atlas)
    {
        for (size_t i = 0; i + 3 < sheet.size(); i += 4)
            grade(&sheet[i], &out[i], 1.0f, kTint[0]);
        return out;
    }
    const int tw = w / 2, th = h / 2;
    std::vector<uint8_t> half(static_cast<size_t>(tw) * static_cast<size_t>(th) * 4u);
    stbir_resize_uint8_linear(sheet.data(), w, h, w * 4, half.data(), tw, th, tw * 4, STBIR_RGBA);
    for (int tile = 0; tile < 4; ++tile)
    {
        const int ox = (tile % 2) * tw, oy = (tile / 2) * th;
        for (int y = 0; y < th; ++y)
            for (int x = 0; x < tw; ++x)
                grade(&half[(static_cast<size_t>(y) * static_cast<size_t>(tw) + static_cast<size_t>(x)) * 4u],
                      &out[(static_cast<size_t>(oy + y) * static_cast<size_t>(w) + static_cast<size_t>(ox + x)) * 4u],
                      kTone[tile], kTint[tile]);
    }
    return out;
}

// INDIVIDUAL LEAVES: one leaf drawn procedurally (no photo needed, no licence question), stem at
// the bottom centre like the sheets: the blade's outline per shape (oak lobed, ash lanceolate,
// aspen round, birch toothed ovate), a lighter midrib and paired lateral veins, a gentle tone
// change from base to tip, and a short petiole. Alpha is the shape itself, so the fitted polygon
// and the cutout agree and the alpha test discards almost nothing.
std::vector<uint8_t> DrawLeaf(const std::string& shape, int size)
{
    std::vector<uint8_t> px(static_cast<size_t>(size) * static_cast<size_t>(size) * 4u, 0);
    const float pi = 3.14159265f;
    std::function<float(float)> halfWidth = [&](float v) -> float
    {
        // v: 0 at the blade base .. 1 at the tip
        if (v <= 0.0f || v >= 1.0f)
            return 0.0f;
        if (shape == "ash")
            return 0.20f * std::pow(std::sin(pi * v), 0.8f);
        if (shape == "aspen")
            return 0.47f * std::pow(std::sin(pi * std::pow(v, 0.7f)), 0.7f);
        if (shape == "birch")
            return (0.40f * std::pow(std::sin(pi * std::pow(v, 0.75f)), 0.85f)) * (1.0f + 0.05f * std::sin(v * 60.0f));
        // oak: obovate with five rounded lobes a side
        const float body = 0.30f * std::pow(std::sin(pi * std::pow(v, 1.15f)), 0.9f);
        const float lobes = 0.5f + 0.5f * std::cos(v * 2.0f * pi * 5.0f);
        return body * (0.62f + 0.48f * lobes * std::min(1.0f, v * 3.0f));
    };
    // SOLSTICE-LEAVES: the blade of Solstice's leaf mesh (foliage/leaf.rs half_width, MIT), filling the tile
    // from stalk to tip at 0.48 of its width at the widest; the mesh sits inside it at 0.45, so the
    // alpha test cuts nothing and the outline is the geometry's. Veins as below, no petiole (the mesh
    // starts at the stalk point).
    const int solstice = shape == "solstice-birch" ? 2 : (shape.rfind("solstice", 0) == 0 ? 1 : 0);
    if (solstice != 0)
        halfWidth = [solstice](float v) -> float
        { return v <= 0.0f || v >= 1.0f ? 0.0f : 0.96f * Tree::SolsticeLeafHalfWidth(solstice, v); };
    const float bladeStart = solstice != 0 ? 0.0f : 0.09f;
    const float bladeEnd = solstice != 0 ? 1.0f : 0.98f;
    for (int y = 0; y < size; ++y)
        for (int x = 0; x < size; ++x)
        {
            const float u = (static_cast<float>(x) + 0.5f) / static_cast<float>(size) - 0.5f;  // -0.5..0.5
            const float vt = 1.0f - (static_cast<float>(y) + 0.5f) / static_cast<float>(size); // 0 bottom .. 1 top
            const float v = (vt - bladeStart) / (bladeEnd - bladeStart);
            const float w = halfWidth(v);
            const bool blade = std::fabs(u) <= w;
            const bool petiole = solstice == 0 && vt < bladeStart + 0.01f && vt > 0.0f && std::fabs(u) < 0.012f;
            if (!blade && !petiole)
                continue;
            uint8_t* p = &px[(static_cast<size_t>(y) * static_cast<size_t>(size) + static_cast<size_t>(x)) * 4u];
            float r = 64.0f, g = 96.0f, b = 28.0f;
            // a little lighter toward the margin and the tip
            const float edge = w > 0.0f ? std::fabs(u) / w : 0.0f;
            const float lift = 1.0f + 0.10f * edge + 0.08f * v;
            r *= lift;
            g *= lift;
            b *= lift;
            // midrib and lateral veins (running out and forward from the midrib)
            const float au = std::fabs(u);
            const bool midrib = au < 0.010f + 0.006f * (1.0f - v);
            const float veinPhase = (v - au * 1.3f) * (shape == "ash" ? 7.0f : 9.0f);
            const bool vein = std::fabs(veinPhase - std::round(veinPhase)) < 0.06f && au > 0.012f && edge < 0.92f;
            if (midrib || petiole)
            {
                r += 34.0f;
                g += 30.0f;
                b += 10.0f;
            }
            else if (vein)
            {
                r += 12.0f;
                g += 14.0f;
                b += 4.0f;
            }
            // cheap per-texel grain
            const uint32_t hsh = static_cast<uint32_t>(x) * 73856093u ^ static_cast<uint32_t>(y) * 19349663u;
            const float grain = static_cast<float>((hsh >> 8) & 15u) - 7.5f;
            p[0] = static_cast<uint8_t>(std::clamp(r + grain * 0.6f, 0.0f, 255.0f));
            p[1] = static_cast<uint8_t>(std::clamp(g + grain, 0.0f, 255.0f));
            p[2] = static_cast<uint8_t>(std::clamp(b + grain * 0.4f, 0.0f, 255.0f));
            p[3] = 255;
        }
    return px;
}

std::string TexturePath(const std::string& prefix, const std::string& file)
{
    return prefix.empty() ? file : prefix + "\\" + file;
}

// `<texture>_nohq.paa`, the engine's normal map beside a texture (it reads G = y, B = z, A = x,
// R = 0). From an RGB tangent-space normal image, or flat. The forest-upgrade pack's builder
// insists every texture a model names has one.
bool WriteNohq(const std::string& path, const std::string& normalImage, int maxEdge)
{
    std::vector<uint8_t> rgba;
    int w = 64, h = 64;
    if (!normalImage.empty())
    {
        if (!LoadRgba(normalImage, maxEdge, rgba, w, h))
            return false;
        for (size_t i = 0; i + 3 < rgba.size(); i += 4)
        {
            const uint8_t x = rgba[i], y = rgba[i + 1], z = rgba[i + 2];
            rgba[i] = 0;
            rgba[i + 1] = y;
            rgba[i + 2] = z;
            rgba[i + 3] = x;
        }
    }
    else
    {
        rgba.assign(static_cast<size_t>(w) * static_cast<size_t>(h) * 4u, 0);
        for (size_t i = 0; i < rgba.size(); i += 4)
        {
            rgba[i + 1] = 128;
            rgba[i + 2] = 255;
            rgba[i + 3] = 128;
        }
    }
    return Poseidon::PAAEncoder::WritePAA(path, Poseidon::Image::FromRGBA(w, h, std::move(rgba)),
                                          Poseidon::PixelFormat::DXT5);
}

// The leaf sheet's own normal map (the development guidelines 1f: a source's normals ship) as `_nohq`, laid out like the
// leaf texture: the sheet's size, and with the tone atlas the 2x2 tiles of a half-size copy.
bool WriteLeafNohq(const std::string& path, const std::string& normalImage, int w, int h, bool atlas)
{
    std::vector<uint8_t> src;
    int sw = 0, sh = 0;
    if (!LoadRgba(normalImage, std::max(w, h), src, sw, sh))
        return false;
    std::vector<uint8_t> full(static_cast<size_t>(w) * static_cast<size_t>(h) * 4u);
    if (atlas)
    {
        const int tw = w / 2, th = h / 2;
        std::vector<uint8_t> half(static_cast<size_t>(tw) * static_cast<size_t>(th) * 4u);
        stbir_resize_uint8_linear(src.data(), sw, sh, sw * 4, half.data(), tw, th, tw * 4, STBIR_RGBA);
        for (int tile = 0; tile < 4; ++tile)
            for (int y = 0; y < th; ++y)
                std::memcpy(&full[(static_cast<size_t>((tile / 2) * th + y) * static_cast<size_t>(w) +
                                   static_cast<size_t>((tile % 2) * tw)) * 4u],
                            &half[static_cast<size_t>(y) * static_cast<size_t>(tw) * 4u], static_cast<size_t>(tw) * 4u);
    }
    else
        stbir_resize_uint8_linear(src.data(), sw, sh, sw * 4, full.data(), w, h, w * 4, STBIR_RGBA);
    for (size_t i = 0; i + 3 < full.size(); i += 4)
    {
        const uint8_t x = full[i], y = full[i + 1], z = full[i + 2];
        full[i] = 0;
        full[i + 1] = y;
        full[i + 2] = z;
        full[i + 3] = x;
    }
    return Poseidon::PAAEncoder::WritePAA(path, Poseidon::Image::FromRGBA(w, h, std::move(full)),
                                          Poseidon::PixelFormat::DXT5);
}

// A leaf's `_nohq` from its own drawing: the lighter midrib and veins read as raised, so the
// relief follows the leaf exactly (Sobel of luminance, only where the leaf is). Engine layout:
// G = y, B = z, A = x, R = 0.
bool WriteNohqFromLuminance(const std::string& path, const std::vector<uint8_t>& rgba, int w, int h, float strength)
{
    std::vector<float> lum(static_cast<size_t>(w) * static_cast<size_t>(h), 0.0f);
    for (size_t i = 0; i < lum.size(); ++i)
        lum[i] = rgba[i * 4 + 3] >= 128
                     ? (0.2126f * rgba[i * 4] + 0.7152f * rgba[i * 4 + 1] + 0.0722f * rgba[i * 4 + 2]) / 255.0f
                     : 0.0f;
    auto at = [&](int x, int y)
    {
        x = std::clamp(x, 0, w - 1);
        y = std::clamp(y, 0, h - 1);
        return lum[static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x)];
    };
    std::vector<uint8_t> out(static_cast<size_t>(w) * static_cast<size_t>(h) * 4u, 0);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x)
        {
            const float dx = (at(x + 1, y) - at(x - 1, y)) * strength;
            const float dy = (at(x, y + 1) - at(x, y - 1)) * strength;
            const float inv = 1.0f / std::sqrt(dx * dx + dy * dy + 1.0f);
            uint8_t* p = &out[(static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x)) * 4u];
            p[0] = 0;
            p[1] = static_cast<uint8_t>(std::clamp((0.5f + 0.5f * dy * inv) * 255.0f, 0.0f, 255.0f));
            p[2] = static_cast<uint8_t>(std::clamp((0.5f + 0.5f * inv) * 255.0f, 0.0f, 255.0f));
            p[3] = static_cast<uint8_t>(std::clamp((0.5f - 0.5f * dx * inv) * 255.0f, 0.0f, 255.0f));
        }
    return Poseidon::PAAEncoder::WritePAA(path, Poseidon::Image::FromRGBA(w, h, std::move(out)),
                                          Poseidon::PixelFormat::DXT5);
}

// --width (MrDudeX, 2026-11-05: the generated trees take the stock trees' crown width, not only their
// height). The growth is ez-tree's; what sets the crown's spread against its height is how long the limbs
// are against the trunk. So every branch level's length is scaled by one factor, and the leaves, bark and
// wind are grown with it -- nothing is stretched. The grown tree is rescaled to its target height on every
// try, so the width is not monotonic in the factor (a bush without a trunk keeps its proportions whatever
// its limbs): a log grid over x0.35..x3 picks the closest, a finer grid around it refines. The factor and
// the width reached are printed; a preset that cannot reach the width gets the closest it has.
static bool FitCrownWidth(Tree::TreeParams& params, float width)
{
    Tree::TreeBuildOptions probe;
    probe.lods = {Tree::DefaultTreeLods().front()};
    probe.gameplayLods = false;
    const auto widthFor = [&](float f) {
        Tree::TreeParams t = params;
        for (int l = 1; l < 4; ++l)
            t.level[l].length *= f;
        Tree::TreeReport r;
        Tree::BuildTreeModel(t, probe, &r);
        return std::max(r.boundsMax.x - r.boundsMin.x, r.boundsMax.z - r.boundsMin.z);
    };
    const float start = widthFor(1.0f);
    float best = 1.0f, bestW = start;
    const auto tryF = [&](float f) {
        const float w = widthFor(f);
        if (std::fabs(w - width) < std::fabs(bestW - width))
        {
            best = f;
            bestW = w;
        }
    };
    constexpr float kMin = 0.35f, kMax = 3.0f;
    constexpr int kGrid = 16;
    for (int i = 0; i <= kGrid; ++i)
        tryF(kMin * std::pow(kMax / kMin, static_cast<float>(i) / kGrid));
    const float step = std::pow(kMax / kMin, 1.0f / kGrid);
    const float around = best;
    for (int i = -4; i <= 4; ++i)
        tryF(std::clamp(around * std::pow(step, static_cast<float>(i) / 4.0f), kMin, kMax));
    for (int l = 1; l < 4; ++l)
        params.level[l].length *= best;
    std::cout << "width: limbs x" << std::fixed << std::setprecision(2) << best << ", crown " << std::setprecision(1)
              << start << " -> " << bestW << " m (asked " << width << " m)\n";
    return true;
}

// ModelCache's redirect manifest ({"api":1,"models":[{"source","model","variants","optin"}]}):
// the entry for `source` is replaced (case-insensitive), every other entry is kept.
bool UpdateManifest(const std::string& path, const std::string& source, const std::string& model,
                    const std::vector<std::string>& variants, const std::string& optin, std::string& error)
{
    std::string text;
    cJSON* root = ReadTextFile(path, text) ? cJSON_Parse(text.c_str()) : nullptr;
    if (!root)
    {
        root = cJSON_CreateObject();
        cJSON_AddNumberToObject(root, "api", 1);
    }
    cJSON* models = cJSON_GetObjectItemCaseSensitive(root, "models");
    if (!cJSON_IsArray(models))
    {
        cJSON_DeleteItemFromObjectCaseSensitive(root, "models");
        models = cJSON_AddArrayToObject(root, "models");
    }
    auto lower = [](std::string s)
    {
        std::transform(s.begin(), s.end(), s.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        return s;
    };
    for (int i = cJSON_GetArraySize(models) - 1; i >= 0; --i)
    {
        const cJSON* s = cJSON_GetObjectItemCaseSensitive(cJSON_GetArrayItem(models, i), "source");
        if (cJSON_IsString(s) && lower(s->valuestring) == lower(source))
            cJSON_DeleteItemFromArray(models, i);
    }
    cJSON* entry = cJSON_CreateObject();
    cJSON_AddStringToObject(entry, "source", source.c_str());
    cJSON_AddStringToObject(entry, "model", model.c_str());
    cJSON* list = cJSON_AddArrayToObject(entry, "variants");
    for (const std::string& v : variants)
        cJSON_AddItemToArray(list, cJSON_CreateString(v.c_str()));
    if (!optin.empty())
        cJSON_AddStringToObject(entry, "optin", optin.c_str());
    cJSON_AddItemToArray(models, entry);
    char* printed = cJSON_Print(root);
    cJSON_Delete(root);
    if (!printed)
    {
        error = "cannot print the manifest";
        return false;
    }
    std::ofstream out(path, std::ios::binary);
    out << printed << "\n";
    cJSON_free(printed);
    if (!out)
    {
        error = "cannot write " + path;
        return false;
    }
    return true;
}

void WriteReport(std::ostream& os, const std::string& name, const Tree::TreeParams& p, const Tree::TreeReport& r)
{
    os << std::fixed << std::setprecision(3);
    os << "{\"name\":\"" << name << "\",\"seed\":" << p.seed << ",\"height\":" << r.height
       << ",\"branches\":" << r.branches << ",\"leaves\":" << r.leaves << ",\"cardFill\":" << r.cardFill
       << ",\"lods\":[";
    for (size_t i = 0; i < r.lods.size(); ++i)
    {
        const Tree::TreeLodReport& l = r.lods[i];
        os << (i ? "," : "") << "{\"resolution\":" << l.resolution << ",\"triangles\":" << l.triangles
           << ",\"woodTriangles\":" << l.woodTriangles << ",\"leafCards\":" << l.leafCards
           << ",\"leafCardArea\":" << l.leafCardArea << ",\"leafQuadArea\":" << l.leafQuadArea << "}";
    }
    os << "]}";
}

int Generate(const GenerateArgs& a)
{
    Tree::TreeParams params;
    std::string error;
    if (!a.paramsFile.empty())
    {
        std::string json;
        if (!ReadTextFile(a.paramsFile, json))
        {
            std::cerr << "tree generate: cannot read " << a.paramsFile << "\n";
            return 1;
        }
        params.name = std::filesystem::path(a.paramsFile).stem().string();
        params.targetHeight = 14.0f;
        if (!Tree::LoadTreeParamsJson(json, params, error))
        {
            std::cerr << "tree generate: " << a.paramsFile << ": " << error << "\n";
            return 1;
        }
    }
    else if (!Tree::LoadTreePreset(a.preset.empty() ? "oak_medium" : a.preset, params, error))
    {
        std::cerr << "tree generate: " << error << " (see `tree presets`)\n";
        return 1;
    }
    if (a.seed >= 0)
        params.seed = static_cast<uint32_t>(a.seed);
    if (a.height > 0.0f)
        params.targetHeight = a.height;
    if (a.goldenAngle)
        params.goldenAngle = true;
    if (a.rootFlare >= 0.0f)
        params.rootFlare = a.rootFlare;
    if (a.rootFlareHeight > 0.0f)
        params.rootFlareHeight = a.rootFlareHeight;
    if (a.rootFlareLobes > 0)
        params.rootFlareLobes = a.rootFlareLobes;
    if (a.width > 0.0f && !a.skeletons.empty())
    {
        std::cerr << "tree generate: --width fits a grown crown; an outside skeleton keeps its own (--height only)\n";
        return 1;
    }
    if (a.width > 0.0f && !FitCrownWidth(params, a.width))
        return 1;
    std::vector<Tree::TreeSkeletonInput> skeletons;
    for (const std::string& file : a.skeletons)
    {
        std::string json;
        Tree::TreeSkeletonInput in;
        if (!ReadTextFile(file, json) || !Tree::LoadTreeSkeletonJson(json, in, error))
        {
            std::cerr << "tree generate: skeleton " << file << ": " << (error.empty() ? "cannot read" : error) << "\n";
            return 1;
        }
        in.spread = a.spread;
        skeletons.push_back(std::move(in));
    }
    const std::string name = a.name.empty() ? params.name : a.name;

    std::error_code ec;
    std::filesystem::create_directories(a.output, ec);
    const std::filesystem::path outDir(a.output);

    Tree::TreeBuildOptions options;
    options.cardCorners = a.corners;
    if (a.leafAnchor.size() == 2)
    {
        options.leafAnchorX = a.leafAnchor[0];
        options.leafAnchorY = a.leafAnchor[1];
    }
    options.leafSpinDegrees = a.leafSpin;
    options.baseResolution = a.baseResolution;
    options.outwardNormals = a.outwardNormals;
    options.gameplayLods = a.gameplayLods;
    options.licence = a.licence;
    options.trunkSides = a.trunkSides;
    options.trunkStride = a.trunkStride;
    options.leafShare = a.leafShare;
    options.leafCoverage = a.leafCoverage;
    options.limbSides = a.limbSides;
    options.toneDarkShare = a.toneDarkShare;
    if (a.barkTile > 0.0f)
        options.barkTileMetres = a.barkTile;
    if (!a.leafTexture.empty())
    {
        if (!LoadRgba(a.leafTexture, a.textureSize, options.leafRgba, options.leafWidth, options.leafHeight))
        {
            std::cerr << "tree generate: cannot decode leaf texture " << a.leafTexture << "\n";
            return 1;
        }
        std::vector<uint8_t> sheet = options.leafRgba; // the outline is fitted to the single sheet
        std::vector<uint8_t> texture =
            LeafTexture(sheet, options.leafWidth, options.leafHeight, a.toneAtlas, a.leafGain, a.leafSaturation,
                        a.toneDarkest);
        options.toneTiles = a.toneAtlas ? 4 : 1;
        Tree::PrepareLeafTexture(texture, options.leafWidth, options.leafHeight);
        const std::string file = name + "_leaves_ca.paa";
        const Poseidon::Image img =
            Poseidon::Image::FromRGBA(options.leafWidth, options.leafHeight, std::move(texture));
        if (!Poseidon::PAAEncoder::WritePAA((outDir / file).string(), img, Poseidon::PixelFormat::DXT5))
        {
            std::cerr << "tree generate: cannot write " << (outDir / file).string() << "\n";
            return 1;
        }
        options.leafTexture = TexturePath(a.prefix, file);
        const bool nohqOk =
            a.leafNormal.empty()
                ? WriteNohq((outDir / (name + "_leaves_ca_nohq.paa")).string(), {}, a.textureSize)
                : WriteLeafNohq((outDir / (name + "_leaves_ca_nohq.paa")).string(), a.leafNormal, options.leafWidth,
                                options.leafHeight, a.toneAtlas);
        if (!nohqOk)
        {
            std::cerr << "tree generate: cannot write the leaf normal map\n";
            return 1;
        }
    }
    if (!a.barkTexture.empty())
    {
        std::vector<uint8_t> rgba;
        int w = 0, h = 0;
        const std::string file = name + "_bark_co.paa";
        if (!LoadRgba(a.barkTexture, a.textureSize, rgba, w, h) ||
            !Poseidon::PAAEncoder::WritePAA((outDir / file).string(), Poseidon::Image::FromRGBA(w, h, std::move(rgba)),
                                            Poseidon::PixelFormat::DXT1))
        {
            std::cerr << "tree generate: cannot convert bark texture " << a.barkTexture << "\n";
            return 1;
        }
        options.barkTexture = TexturePath(a.prefix, file);
        if (!WriteNohq((outDir / (name + "_bark_co_nohq.paa")).string(), a.barkNormal, a.textureSize))
        {
            std::cerr << "tree generate: cannot write the bark normal map\n";
            return 1;
        }
    }

    if (a.individualLeaves)
    {
        std::string shape = a.leafShape.empty() ? params.leafType : a.leafShape;
        // SOLSTICE-LEAVES: auto = birch's narrow leaf for a birch, the broadleaf for every other tree
        int profile = 0;
        if (a.leafProfile == "broadleaf")
            profile = 1;
        else if (a.leafProfile == "birch" || (a.leafProfile == "auto" && shape == "birch"))
            profile = 2;
        else if (a.leafProfile == "auto")
            profile = 1;
        else if (!a.leafProfile.empty() && a.leafProfile != "none")
        {
            std::cerr << "tree generate: --leaf-profile wants none, auto, broadleaf or birch\n";
            return 1;
        }
        if (profile != 0)
            shape = profile == 2 ? "solstice-birch" : "solstice-broadleaf";
        options.leafProfile = profile;
        options.leafAspect = a.leafWidth;
        options.leafThinLevels = a.leafThin;
        const int size = 512;
        std::vector<uint8_t> leaf = DrawLeaf(shape, size);
        options.individualLeaves = true;
        options.leavesPerSpray = a.leavesPerSpray;
        options.leafLength = a.leafLength;
        options.individualShare = a.individualShare;
        options.hybridCardShare = a.hybridCardShare;
        options.singleLeafCorners = a.leafCorners;
        options.singleLeafRgba = leaf;
        options.singleLeafWidth = size;
        options.singleLeafHeight = size;
        // the texture: graded and toned like the sheets (the drawn greens read lime in game, 2026-11-05)
        std::vector<uint8_t> tex = LeafTexture(leaf, size, size, a.toneAtlas, a.leafGain * 1.1f, a.leafSaturation);
        options.singleLeafToneTiles = a.toneAtlas ? 4 : 1;
        Tree::PrepareLeafTexture(tex, size, size);
        const std::string file = name + "_leaf_ca.paa";
        std::vector<uint8_t> relief = tex; // before the PAA write takes `tex`
        if (!Poseidon::PAAEncoder::WritePAA((outDir / file).string(),
                                            Poseidon::Image::FromRGBA(size, size, std::move(tex)),
                                            Poseidon::PixelFormat::DXT5) ||
            !WriteNohqFromLuminance((outDir / (name + "_leaf_ca_nohq.paa")).string(), relief, size, size, 6.0f))
        {
            std::cerr << "tree generate: cannot write the single-leaf texture\n";
            return 1;
        }
        options.singleLeafTexture = TexturePath(a.prefix, file);
    }

    std::ostringstream report;
    report << "[";
    std::vector<std::string> written;
    const int variantCount = skeletons.empty() ? std::max(1, a.variants) : static_cast<int>(skeletons.size());
    for (int v = 0; v < variantCount; ++v)
    {
        Tree::TreeParams variant = params;
        variant.seed = params.seed + static_cast<uint32_t>(v) * 7919u;
        const std::string file = name + (v ? "_v" + std::to_string(v) : std::string()) + ".p3d";
        const std::string path = (outDir / file).string();
        Tree::TreeReport r;
        const Fmt::MLOD::WriteModel model = Tree::BuildTreeModel(
            variant, options, &r, skeletons.empty() ? nullptr : &skeletons[static_cast<size_t>(v)]);
        try
        {
            Fmt::MLODWriter::write(model, path);
            const Poseidon::Model::Model loaded = Fmt::MLODLoader::load(path);
            if (loaded.lodLevels.size() != model.lods.size())
                throw std::runtime_error("LOD count changed on reload");
        }
        catch (const std::exception& e)
        {
            std::cerr << "tree generate: " << path << ": " << e.what() << "\n";
            return 1;
        }
        std::cout << file << ": " << std::fixed << std::setprecision(1) << r.height << " m, " << r.branches
                  << " branches, " << r.leaves << " leaves, card fill " << std::setprecision(2) << r.cardFill << "\n";
        for (const Tree::TreeLodReport& l : r.lods)
            std::cout << "  LOD " << std::setw(5) << std::setprecision(1) << l.resolution << ": " << std::setw(6)
                      << l.triangles << " tris (" << l.woodTriangles << " wood), " << l.leafCards << " cards, "
                      << l.individualLeaves << " leaves, " << std::setprecision(1) << l.leafCardArea
                      << " m2 alpha-tested (quads " << l.leafQuadArea << " m2)\n";
        written.push_back(TexturePath(a.prefix, file));
        if (v)
            report << ",";
        WriteReport(report, file, variant, r);
    }
    report << "]";
    if (!a.manifest.empty())
    {
        if (a.source.empty())
        {
            std::cerr << "tree generate: --manifest needs --source (the stock model this tree replaces)\n";
            return 1;
        }
        const std::vector<std::string> variants(written.begin() + 1, written.end());
        if (!UpdateManifest(a.manifest, a.source, written.front(), variants, a.optin, error))
        {
            std::cerr << "tree generate: " << error << "\n";
            return 1;
        }
        std::cout << "redirect " << a.source << " -> " << written.front() << " (+" << variants.size() << " variants"
                  << (a.optin.empty() ? "" : ", opt-in " + a.optin) << ") in " << a.manifest << "\n";
    }
    if (!a.reportFile.empty())
    {
        std::ofstream out(a.reportFile, std::ios::binary);
        out << report.str() << "\n";
    }
    return 0;
}

// FOREST-TREES: `tree forest-block` -- a stock forest block with its visual LODs rebuilt from generated
// trees (ForestBlock.hpp). The stock block may be ODOL (the retail Data3D) or MLOD.
struct ForestBlockArgs
{
    std::string stock;
    std::string output;
    std::vector<std::string> trees; // path[=weight]
    std::vector<int> treeLods = {2, 3, 4};
    std::vector<float> resolutions = {2.0f, 6.0f, 12.0f};
    uint32_t seed = 1;
    float scaleMin = 0.85f, scaleMax = 1.15f;
    int extraTrees = 0;
    float minSpacing = 3.0f;
    float sink = 0.3f;
    int shadowCoarser = 0; // the nearest N block LODs cast from the next coarser one
    float lodCells = 0.0f; // TREE-LOD-CELLS cell size (m), 0 = off
    bool proxyTrees = false; // FOREST-PROXY: one proxy per tree + variant models next to the output
    std::string proxyPrefix = "op_forest_trees";
    int variants = 3;
    float voxResolution = 8.75f;
    float clusterSize = 0.0f, clusterCohesion = 0.7f;
    float interiorHeight = 0.0f, interiorFloor = 0.35f;
    float leanMax = 0.0f, crownAsym = 0.0f;
    bool groupByTexture = true, facePairs = true;
    std::string manifest, source, optin;
    std::string modelPath; // the name the manifest gives the written block (prefix\file)
};

Poseidon::Model::Model LoadAnyP3D(const std::string& path)
{
    std::ifstream f(path, std::ios::binary);
    char magic[4] = {};
    f.read(magic, 4);
    if (std::string(magic, 4) == "ODOL")
        return Fmt::ODOLLoader::load(path);
    return Fmt::MLODLoader::load(path);
}

int ForestBlock(const ForestBlockArgs& a)
{
    try
    {
        const Fmt::MLOD::WriteModel stock = Fmt::MLODWriter::describe(LoadAnyP3D(a.stock));
        std::vector<Fmt::MLOD::WriteModel> models;
        models.reserve(a.trees.size());
        std::vector<Tree::ForestBlockTree> trees;
        for (const std::string& spec : a.trees)
        {
            const size_t eq = spec.rfind('=');
            const std::string path = eq == std::string::npos ? spec : spec.substr(0, eq);
            const float weight = eq == std::string::npos ? 1.0f : std::stof(spec.substr(eq + 1));
            models.push_back(Fmt::MLODWriter::describe(Fmt::MLODLoader::load(path)));
            trees.push_back({nullptr, weight, std::filesystem::path(path).stem().string()});
        }
        for (size_t i = 0; i < trees.size(); ++i)
            trees[i].model = &models[i];
        Tree::ForestBlockOptions options;
        options.treeLods = a.treeLods;
        options.resolutions = a.resolutions;
        options.seed = a.seed;
        options.scaleMin = a.scaleMin;
        options.scaleMax = a.scaleMax;
        options.extraTrees = a.extraTrees;
        options.minSpacing = a.minSpacing;
        options.sink = a.sink;
        options.shadowCoarser = a.shadowCoarser;
        options.lodCells = a.lodCells;
        options.proxyTrees = a.proxyTrees;
        options.proxyPrefix = a.proxyPrefix;
        options.variants = a.variants;
        options.voxResolution = a.voxResolution;
        options.leanMaxDegrees = a.leanMax;
        options.crownAsym = a.crownAsym;
        options.clusterSize = a.clusterSize;
        options.clusterCohesion = a.clusterCohesion;
        options.interiorHeight = a.interiorHeight;
        options.interiorFloor = a.interiorFloor;
        options.groupByTexture = a.groupByTexture;
        options.facePairs = a.facePairs;
        Tree::ForestBlockReport report;
        std::vector<std::pair<std::string, Fmt::MLOD::WriteModel>> variants;
        const Fmt::MLOD::WriteModel block = Tree::BuildForestBlock(stock, trees, options, &report, &variants);
        Fmt::MLODWriter::write(block, a.output);
        // FOREST-PROXY: the tree variants the block's proxies name, beside it (every block of a pack writes the
        // same file for the same name: the variants depend only on the species and the variant index)
        for (const auto& [name, model] : variants)
            Fmt::MLODWriter::write(model, (std::filesystem::path(a.output).parent_path() / (name + ".p3d")).string());
        if (!variants.empty())
            std::cout << "  " << variants.size() << " tree variants written\n";
        const Poseidon::Model::Model loaded = Fmt::MLODLoader::load(a.output);
        if (loaded.lodLevels.size() != block.lods.size())
            throw std::runtime_error("LOD count changed on reload");
        std::cout << std::filesystem::path(a.output).filename().string() << ": " << report.trunks << " trunks, "
                  << report.trees << " trees, ground " << report.ground << ";";
        for (size_t i = 0; i < report.triangles.size(); ++i)
            std::cout << " LOD " << block.lods[i].resolution << " " << report.triangles[i] << " tris;";
        std::cout << "\n";
        std::map<std::string, int> counts;
        for (const auto& p : report.picks)
            ++counts[p];
        for (const auto& [name, n] : counts)
            std::cout << "  " << name << " x" << n << "\n";
        // The engine's view of both files: the Geometry LOD's box must be the same, or the trees would
        // stand off their trunks (the MLOD and ODOL loaders place a model differently if a convention
        // was missed: centring, the MLOD half turn).
        for (const std::string& path : {a.stock, a.output})
        {
            auto* shape = new LODShapeWithShadow(path.c_str(), false);
            const bool loaded = shape->NLevels() > 0;
            if (!loaded || !shape->GeometryLevel())
                std::cout << "  engine: cannot load " << path << " (or no Geometry LOD)\n";
            if (loaded && shape->GeometryLevel())
            {
                const Shape* g = shape->GeometryLevel();
                std::cout << "  engine geometry box " << std::filesystem::path(path).filename().string() << ": ("
                          << g->Min().X() << ", " << g->Min().Y() << ", " << g->Min().Z() << ") .. (" << g->Max().X()
                          << ", " << g->Max().Y() << ", " << g->Max().Z() << ") centre ("
                          << shape->BoundingCenter().X() << ", " << shape->BoundingCenter().Y() << ", "
                          << shape->BoundingCenter().Z() << ")\n";
            }
            delete shape;
        }
        if (!a.manifest.empty())
        {
            std::string error;
            if (a.source.empty() || a.modelPath.empty() ||
                !UpdateManifest(a.manifest, a.source, a.modelPath, {}, a.optin, error))
            {
                std::cerr << "tree forest-block: manifest: " << (error.empty() ? "needs --source and --model" : error)
                          << "\n";
                return 1;
            }
        }
    }
    catch (const std::exception& e)
    {
        std::cerr << "tree forest-block: " << e.what() << "\n";
        return 1;
    }
    return 0;
}

// GROVE-SINGLES: `tree single` -- a stock single tree or bush with its visual LODs replaced by one generated
// tree, its Geometry / View / Fire Geometry and other special LODs kept (ForestBlock.hpp BuildSingleTree).
struct SingleArgs
{
    std::string stock, tree, output;
    std::vector<int> treeLods = {0, 1, 2, 3};
    std::vector<float> resolutions = {0.2f, 0.8f, 2.0f, 6.0f};
    float sink = 0.1f, yaw = 0.0f, scale = 0.0f, maxWidthRatio = 1.6f;
    bool fitWidth = false, noFit = false, info = false, bare = false, fitIso = false;
    std::string row;
    int shadowCoarser = 0;
};

void PrintEngineBox(const std::string& path)
{
    auto* shape = new LODShapeWithShadow(path.c_str(), false);
    if (shape->NLevels() > 0)
    {
        const Shape* g = shape->GeometryLevel();
        std::cout << "  engine " << std::filesystem::path(path).filename().string() << ": box (" << shape->Min().X()
                  << ", " << shape->Min().Y() << ", " << shape->Min().Z() << ") .. (" << shape->Max().X() << ", "
                  << shape->Max().Y() << ", " << shape->Max().Z() << ") centre (" << shape->BoundingCenter().X() << ", "
                  << shape->BoundingCenter().Y() << ", " << shape->BoundingCenter().Z() << ") mass " << shape->Mass()
                  << " map " << static_cast<int>(shape->GetMapType());
        if (g)
            std::cout << " geometry (" << g->Min().X() << ", " << g->Min().Y() << ", " << g->Min().Z() << ") .. ("
                      << g->Max().X() << ", " << g->Max().Y() << ", " << g->Max().Z() << ")";
        std::cout << "\n";
    }
    else
        std::cout << "  engine: cannot load " << path << "\n";
    delete shape;
}

int SingleTree(const SingleArgs& a)
{
    try
    {
        const Fmt::MLOD::WriteModel stock = Fmt::MLODWriter::describe(LoadAnyP3D(a.stock));
        if (a.info || a.tree.empty())
        {
            const Tree::SingleTreeReport r = Tree::DescribeSingleStock(stock);
            std::cout << std::fixed << std::setprecision(3) << "{\"components\":" << r.components << ",\"trunk\":["
                      << r.trunk.x << "," << r.trunk.y0 << "," << r.trunk.z << "],\"trunkRadius\":" << r.trunk.radius
                      << ",\"ground\":" << r.ground << ",\"min\":[" << r.stockMin[0] << "," << r.stockMin[1] << ","
                      << r.stockMin[2] << "],\"max\":[" << r.stockMax[0] << "," << r.stockMax[1] << "," << r.stockMax[2]
                      << "],\"height\":" << (r.stockMax[1] - r.ground) << ",\"lods\":[";
            for (size_t i = 0; i < stock.lods.size(); ++i)
                std::cout << (i ? "," : "") << stock.lods[i].resolution;
            std::cout << "]}\n";
            return 0;
        }
        const Fmt::MLOD::WriteModel tree = Fmt::MLODWriter::describe(Fmt::MLODLoader::load(a.tree));
        Tree::SingleTreeOptions options;
        options.treeLods = a.treeLods;
        options.resolutions = a.resolutions;
        options.sink = a.sink;
        options.yaw = a.yaw * 0.0174533f;
        options.scale = a.scale;
        options.fitHeight = !a.noFit;
        options.fitWidth = a.fitWidth;
        options.maxWidthRatio = a.maxWidthRatio;
        options.shadowCoarser = a.shadowCoarser;
        options.row = a.row.empty() ? 0 : a.row == "auto" ? -1 : std::stoi(a.row);
        options.bare = a.bare;
        options.fitIsotropic = a.fitIso;
        Tree::SingleTreeReport r;
        Fmt::MLOD::WriteModel model = Tree::BuildSingleTree(stock, tree, options, &r);
        // COL-001: an ODOL's mass does not come through MLODWriter::describe (no per-point #Mass#), and a Geometry
        // LOD without mass is PASSABLE (Object::IsPassable: Mass() < 10) -- a tree you drive through. The stock
        // model's total, as the engine loads it, goes back on the Geometry LOD, spread evenly over its points.
        {
            auto* shape = new LODShapeWithShadow(a.stock.c_str(), false);
            const float stockMass = shape->NLevels() > 0 ? shape->Mass() : 0.0f;
            delete shape;
            for (auto& lod : model.lods)
                if (std::fabs(lod.resolution - 1e13f) < 1e11f && lod.mass.empty() && !lod.points.empty() &&
                    stockMass > 0.0f)
                    lod.mass.assign(lod.points.size(), stockMass / static_cast<float>(lod.points.size()));
        }
        Fmt::MLODWriter::write(model, a.output);
        const Poseidon::Model::Model loaded = Fmt::MLODLoader::load(a.output);
        if (loaded.lodLevels.size() != model.lods.size())
            throw std::runtime_error("LOD count changed on reload");
        std::cout << std::filesystem::path(a.output).filename().string() << ": stock h "
                  << std::setprecision(2) << std::fixed << (r.stockMax[1] - r.ground) << " m, tree h " << r.treeHeight
                  << " m, scale " << r.scale << " (x " << r.scaleX << ", z " << r.scaleZ << "), " << r.components
                  << " components;";
        for (size_t i = 0; i < r.triangles.size(); ++i)
            std::cout << " LOD " << model.lods[i].resolution << " " << r.triangles[i] << " tris;";
        std::cout << "\n";
        PrintEngineBox(a.stock);
        // the written special LODs (the engine's LODShape cannot open a loose MLOD outside a bank here)
        for (const auto& lod : model.lods)
        {
            if (lod.resolution < 1000.0f)
                continue;
            float lo[3] = {1e9f, 1e9f, 1e9f}, hi[3] = {-1e9f, -1e9f, -1e9f};
            for (const auto& p : lod.points)
            {
                const float v[3] = {p.position.x, p.position.y, p.position.z};
                for (int k = 0; k < 3; ++k)
                {
                    lo[k] = std::min(lo[k], v[k]);
                    hi[k] = std::max(hi[k], v[k]);
                }
            }
            float mass = 0.0f;
            for (float m : lod.mass)
                mass += m;
            std::cout << "  out LOD " << std::scientific << std::setprecision(0) << lod.resolution << std::fixed
                      << std::setprecision(2) << ": " << lod.points.size() << " points, y " << lo[1] << " .. " << hi[1]
                      << ", mass " << mass;
            for (const auto& prop : lod.properties)
                std::cout << " " << prop.name << "=" << prop.value;
            std::cout << "\n";
        }
    }
    catch (const std::exception& e)
    {
        std::cerr << "tree single: " << e.what() << "\n";
        return 1;
    }
    return 0;
}
} // namespace

void TreeCommand::Setup(CLI::App& app)
{
    auto* tree = app.add_subcommand("tree", "Procedural trees (ez-tree growth) as MLOD models");
    tree->require_subcommand(1);
    tree->add_subcommand("presets", "List the built-in tree presets")->callback([]() { std::exit(ListPresets()); });

    static GenerateArgs args;
    auto* gen = tree->add_subcommand("generate", "Grow a tree and write it as an MLOD .p3d with its textures");
    gen->add_option("--preset", args.preset, "Built-in preset (default oak_medium)");
    gen->add_option("--params", args.paramsFile, "ez-tree JSON (preset or eztree.dev export)")
        ->check(CLI::ExistingFile);
    gen->add_option("-o,--output", args.output, "Output directory")->required();
    gen->add_option("--name", args.name, "Output base name (default: the preset's)");
    gen->add_option("--prefix", args.prefix, "Texture path prefix as the game resolves it");
    gen->add_option("--leaf-texture", args.leafTexture, "Leaf sheet PNG (alpha = leaf), stem at the bottom")
        ->check(CLI::ExistingFile);
    gen->add_option("--bark-texture", args.barkTexture, "Bark image")->check(CLI::ExistingFile);
    gen->add_option("--bark-normal", args.barkNormal, "Bark tangent-space normal image (RGB) for the _nohq map")
        ->check(CLI::ExistingFile);
    gen->add_option("--leaf-normal", args.leafNormal,
                    "The leaf sheet's tangent-space normal image (RGB, DirectX layout) for its _nohq map")
        ->check(CLI::ExistingFile);
    gen->add_option("--manifest", args.manifest, "Add a ModelCache redirect to this models.json");
    gen->add_option("--source", args.source, "The stock model the redirect replaces, e.g. data3d\\str buk.p3d");
    gen->add_option("--optin", args.optin, "Env variable the redirect waits for (e.g. OP_TREES)");
    gen->add_option("--seed", args.seed, "Override the preset's seed");
    gen->add_option("--height", args.height, "Tree height in metres (default: the preset's)");
    gen->add_option("--width", args.width,
                    "Crown width in metres (LOD 0, widest horizontal extent): every limb level's length is scaled "
                    "until the grown tree has it (e.g. the stock tree's). Thins the crown when it widens a lot: the "
                    "same leaves sit on longer limbs");
    gen->add_option("--corners", args.corners, "Leaf card outline corners, 3..16 (4 = plain quads)");
    gen->add_option("--leaf-anchor", args.leafAnchor,
                    "Where the stem enters the sheet: x y in 0..1 from bottom-left (default 0.5 0)")
        ->expected(2);
    gen->add_option("--leaf-spin", args.leafSpin, "Turn the card in its plane, degrees (Tree It diagonal sprays: -45)");
    gen->add_option("--texture-size", args.textureSize, "Largest texture edge (power of two, default 1024)");
    gen->add_option("--variants", args.variants, "Write N variants (<name>_vK.p3d, seed + K*7919)");
    gen->add_option("--base-resolution", args.baseResolution, "LOD 0 resolution value");
    gen->add_option("--report", args.reportFile, "Write a JSON report (triangles, cards, alpha-tested area per LOD)");
    gen->add_flag("--individual-leaves", args.individualLeaves,
                  "Nearest LOD: every spray as a twig of separate leaves (procedural leaf texture)");
    gen->add_option("--leaf-shape", args.leafShape, "oak, ash, aspen or birch (default: the preset's leaf type)");
    gen->add_option("--leaves-per-spray", args.leavesPerSpray, "Separate leaves per spray (default 6)");
    gen->add_option("--leaf-length", args.leafLength, "Mature leaf length in metres (default 0.12)");
    gen->add_option("--leaf-sprays", args.individualShare,
                    "Share of the sprays that carry separate leaves (default 1)");
    gen->add_option("--hybrid-cards", args.hybridCardShare,
                    "Leaf LOD also keeps this share of spray cards as the crown body (default 0)");
    gen->add_option("--leaf-corners", args.leafCorners, "Corners of one leaf's polygon, 3..16 (default 5; 4 = quad)");
    gen->add_option("--leaf-profile", args.leafProfile,
                    "Solstice leaf mesh (stalk, two folded rows, curled tip; 8 triangles a side): none, auto, "
                    "broadleaf or birch (default none = the polygon fitted to the drawn leaf)");
    gen->add_option("--leaf-width", args.leafWidth, "Solstice leaf: widest as a share of its length (default 0.5)");
    gen->add_option("--leaf-thin", args.leafThin,
                    "Individual-leaf LODs behind the first (Solstice/Nanite foliage thinning): each keeps half the "
                    "leaves, enlarged to the same area; the card LODs start beyond them (default 0, max 4)");
    gen->add_flag("--outward-normals", args.outwardNormals, "Outward normals, right-hand winding (inspection only)");
    gen->add_flag("--tone-atlas,!--no-tone-atlas", args.toneAtlas,
                  "2x2 leaf atlas, darker tiles low and deep in the crown");
    gen->add_option("--leaf-gain", args.leafGain, "Leaf colour gain (default 0.62)");
    gen->add_option("--leaf-saturation", args.leafSaturation, "Leaf colour saturation (default 0.8)");
    gen->add_option("--leaf-tone-darkest", args.toneDarkest,
                    "Tone atlas: brightness of the deepest-crown tile (geometric steps; 0 = 1/.82/.66/.52)");
    gen->add_flag("--gameplay-lods,!--no-gameplay-lods", args.gameplayLods, "Geometry / View / Fire Geometry LODs");
    gen->add_flag("--golden-angle", args.goldenAngle, "Golden-angle phyllotaxis for children and leaves");
    gen->add_option("--trunk-sides", args.trunkSides, "Per visual LOD: the trunk's least radial sides (0 = default)");
    gen->add_option("--trunk-stride", args.trunkStride, "Per visual LOD: the trunk keeps every Nth ring (0 = default)");
    gen->add_option("--lod-leaf-share", args.leafShare, "Per visual LOD: share of leaf cards kept (0 = default)");
    gen->add_option("--lod-leaf-coverage", args.leafCoverage,
                    "Per visual LOD: leaf area a merged card restores (0 = default)");
    gen->add_option("--root-flare", args.rootFlare, "Trunk base swell: radius x (1 + this) at the ground (0 = off)");
    gen->add_option("--root-flare-height", args.rootFlareHeight, "Root flare falloff height, metres (default 0.6)");
    gen->add_option("--root-flare-lobes", args.rootFlareLobes, "Root flare buttress lobes (default 5)");
    gen->add_option("--limb-sides", args.limbSides, "Per visual LOD: first-order limbs' least radial sides (0 = default)");
    gen->add_option("--leaf-tone-dark-share", args.toneDarkShare,
                    "Only this share of the cards (the deepest in the crown) take the darker tone tiles (0 = all by tone)");
    gen->add_option("--bark-tile", args.barkTile, "One bark texture repeat per this many metres (default 1.2)");
    gen->add_option("--skeleton", args.skeletons,
                    "FAB-TREES: mesh this outside skeleton JSON instead of growing (one per variant; "
                    "convert_fab_trees.py writes them). The preset still gives crossed cards, collar, map type")
        ->check(CLI::ExistingFile);
    gen->add_option("--spread", args.spread,
                    "Outside skeleton: stretch x and z by this (heights kept), toward the replaced tree's width");
    gen->add_option("--licence", args.licence,
                    "op_licence named property on every LOD (the development guidelines 1g: fab-standard; the tools then refuse "
                    "to export the compiled model)");
    gen->callback([]() { std::exit(Generate(args)); });

    static ForestBlockArgs block;
    auto* fb = tree->add_subcommand("forest-block",
                                    "Rebuild a stock forest block's visual LODs from generated trees, one per trunk "
                                    "(keeps its Geometry, Paths, View and Fire Geometry LODs)");
    fb->add_option("--stock", block.stock, "The stock block (ODOL or MLOD)")->required()->check(CLI::ExistingFile);
    fb->add_option("-o,--output", block.output, "The block to write (MLOD)")->required();
    fb->add_option("--tree", block.trees, "A generated tree MLOD, optionally path=weight (repeat)")->required();
    fb->add_option("--tree-lods", block.treeLods, "Per block visual LOD, the tree LOD index it takes (default 2 3 4)");
    fb->add_option("--resolutions", block.resolutions, "The block's visual LOD resolutions (default 2 6 12)");
    fb->add_option("--seed", block.seed, "Seed of the per-trunk choices");
    fb->add_option("--scale-min", block.scaleMin, "Smallest tree scale (default 0.85)");
    fb->add_option("--scale-max", block.scaleMax, "Largest tree scale (default 1.15)");
    fb->add_option("--lean-max", block.leanMax, "Per-tree lean up to this many degrees (default 0)");
    fb->add_option("--crown-asym", block.crownAsym, "Per-tree crown asymmetry, fraction (default 0)");
    fb->add_option("--extra-trees", block.extraTrees, "Visual-only trees between the trunks (default 0)");
    fb->add_option("--min-spacing", block.minSpacing, "Smallest distance of an extra tree from any other (m)");
    fb->add_option("--sink", block.sink, "Sink every tree below its trunk's lowest point (m, default 0.3)");
    fb->add_option("--shadow-coarser", block.shadowCoarser,
                   "The nearest N block LODs say `shadowcoarser`: shadow views cast from the next coarser LOD");
    fb->add_option("--lod-cells", block.lodCells,
                   "Gather the nearest LOD's faces by (cell of this size in metres, texture) so the renderer can "
                   "skip the far cells of the dense level (0 = off)");
    fb->add_flag("--proxy-trees", block.proxyTrees,
                 "FOREST-PROXY: one proxy per tree (the renderer draws each tree as its own instance), the tree "
                 "variants written beside the output");
    fb->add_option("--proxy-prefix", block.proxyPrefix, "The pack prefix the proxies name (op_forest_trees)");
    fb->add_option("--variants", block.variants, "Crown-asymmetry variants per species (3)");
    fb->add_option("--vox-resolution", block.voxResolution,
                   "The block's coarse LOD (the trees' union FOREST-VOX bakes and hands over to), default 8.75");
    fb->add_option("--cluster", block.clusterSize, "Species stands: cell size in metres (0 = off)");
    fb->add_option("--cluster-cohesion", block.clusterCohesion, "Odds a tree takes its stand's species (0.7)");
    fb->add_option("--interior", block.interiorHeight,
                   "Forest interior: the trees' ambient rises from --interior-floor at the ground to 1 this high (m)");
    fb->add_option("--interior-floor", block.interiorFloor, "Forest interior ambient at the ground (0.35)");
    fb->add_flag("--group-faces,!--no-group-faces", block.groupByTexture, "One section per texture (default on)");
    fb->add_flag("--face-pairs,!--no-face-pairs", block.facePairs,
                 "Write `facepairs` (every cutout face has its reverse twin; default on)");
    fb->add_option("--manifest", block.manifest, "Add a ModelCache redirect to this models.json");
    fb->add_option("--source", block.source, "The stock model the redirect replaces");
    fb->add_option("--model", block.modelPath, "The written block's name as the game resolves it (prefix\\file)");
    fb->add_option("--optin", block.optin, "Env variable the redirect waits for (e.g. OP_FOREST_TREES)");
    fb->callback([]() { std::exit(ForestBlock(block)); });

    static SingleArgs single;
    auto* st = tree->add_subcommand("single",
                                    "Replace a stock single tree's or bush's visual LODs with one generated tree "
                                    "(keeps its Geometry, View and Fire Geometry and every other special LOD)");
    st->add_option("--stock", single.stock, "The stock model (ODOL or MLOD)")->required()->check(CLI::ExistingFile);
    st->add_option("--tree", single.tree, "The generated tree (MLOD); without it, print the stock's trunk and box");
    st->add_option("-o,--output", single.output, "The model to write (MLOD)");
    st->add_option("--tree-lods", single.treeLods, "Per visual LOD, the tree LOD index it takes (default 0 1 2 3)");
    st->add_option("--resolutions", single.resolutions, "The visual LOD resolutions (default 0.2 0.8 2 6)");
    st->add_option("--sink", single.sink, "The tree's foot below the trunk's lowest point (m, default 0.1)");
    st->add_option("--yaw", single.yaw, "Turn the tree about +y (degrees)");
    st->add_option("--scale", single.scale, "Uniform scale instead of the height fit");
    st->add_flag("--no-fit", single.noFit, "Keep the tree's own size (no height fit)");
    st->add_flag("--fit-width", single.fitWidth, "Also stretch x/z to the stock visual box (bushes, hedges)");
    st->add_option("--max-width-ratio", single.maxWidthRatio, "Largest --fit-width stretch per axis (default 1.6)");
    st->add_option("--shadow-coarser", single.shadowCoarser, "The nearest N LODs cast from the next coarser one");
    st->add_option("--row", single.row, "Hedge row: N copies along the stock's long axis, or auto");
    st->add_flag("--bare", single.bare, "Snag: keep only the bark faces");
    st->add_flag("--fit-iso", single.fitIso, "With --fit-width: one horizontal factor for x and z");
    st->add_flag("--info", single.info, "Print the stock model's trunk, box and LODs as JSON and exit");
    st->callback([]() { std::exit(SingleTree(single)); });
}

} // namespace PoseidonTools
