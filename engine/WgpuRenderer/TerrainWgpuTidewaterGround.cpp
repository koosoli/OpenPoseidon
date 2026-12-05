// SPDX-License-Identifier: GPL-3.0-or-later
#include "TerrainWgpuTidewaterGround.hpp"
#include "TextureWgpu.hpp"
#include "TerrainWgpuGroundPbr.hpp"
#include <Poseidon/Foundation/Logging/Logging.hpp>
#include <Poseidon/IO/Streams/QBStream.hpp>
#include <Poseidon/World/Terrain/Landscape.hpp>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <set>
#include <thread>
#include <vector>

namespace Poseidon
{
namespace
{
std::vector<uint8_t> ReadSource(const char* path)
{
    std::vector<uint8_t> bytes;
    QIFStreamB file;
    file.AutoOpen(path);
    if (file.fail() || file.rest() <= 0)
        return bytes;
    bytes.resize(static_cast<size_t>(file.rest()));
    file.read(bytes.data(), static_cast<int>(bytes.size()));
    return bytes;
}

bool Contains(const char* s, const char* sub)
{
    std::string a = s ? s : "", b = sub;
    std::transform(a.begin(), a.end(), a.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    return a.find(b) != std::string::npos;
}

DecodedImage DecodeLayer(const Texture* layer)
{
    const auto* t = static_cast<const TextureWgpu*>(layer);
    const char* source = t ? t->SourceName() : nullptr;
    if (!source)
        return {};
    const auto bytes = ReadSource(source);
    if (bytes.empty())
        return {};
    return DecodePAABuffer(bytes.data(), bytes.size(), !Contains(source, ".pac"));
}

// the corner surfaces of a layer: a pure image is its own code, a transition its four 2-letter corners
std::vector<std::string> Corners(const std::string& base)
{
    if (base.size() == 8)
        return {base.substr(0, 2), base.substr(2, 2), base.substr(4, 2), base.substr(6, 2)};
    return {base};
}

float Smooth(float a, float b, float x)
{
    const float t = std::clamp((x - a) / (b - a), 0.0f, 1.0f);
    return t * t * (3 - 2 * t);
}

// periodic value noise over the image (it tiles like the layer it is baked into), 0..1
float Hash(int x, int y, int seed)
{
    uint32_t h = uint32_t(x) * 374761393u + uint32_t(y) * 668265263u + uint32_t(seed) * 2246822519u;
    h = (h ^ (h >> 13)) * 1274126177u;
    return float((h ^ (h >> 16)) & 0xffffff) / float(0xffffff);
}
float ValueNoise(float u, float v, int period, int seed)
{
    const float x = u * period, y = v * period;
    const int ix = int(std::floor(x)), iy = int(std::floor(y));
    const float fx = x - ix, fy = y - iy;
    const float sx = fx * fx * (3 - 2 * fx), sy = fy * fy * (3 - 2 * fy);
    auto at = [&](int i, int j) { return Hash(((i % period) + period) % period, ((j % period) + period) % period, seed); };
    const float a = at(ix, iy), b = at(ix + 1, iy), c = at(ix, iy + 1), d = at(ix + 1, iy + 1);
    return a + (b - a) * sx + (c - a) * sy + (a - b - c + d) * sx * sy;
}
float Fbm(float u, float v, int period, int seed)
{
    return ValueNoise(u, v, period, seed) * 0.55f + ValueNoise(u, v, period * 2, seed + 7) * 0.3f +
           ValueNoise(u, v, period * 4, seed + 13) * 0.15f;
}

using Rgb = std::array<float, 3>;
Rgb Mix(const Rgb& a, const Rgb& b, float t) { return {a[0] + (b[0] - a[0]) * t, a[1] + (b[1] - a[1]) * t, a[2] + (b[2] - a[2]) * t}; }
float Lum(const Rgb& c) { return 0.2126f * c[0] + 0.7152f * c[1] + 0.0722f * c[2]; }
} // namespace

// WGR_TW_GROUND: unset = Tidewater's sand on every sand layer (owner, 2026-10-13: "replace all sand
// with that texture"), 1 = the bare field soil as well (the former opt-in), 0 = off.
static int GroundMode()
{
    static const int mode = []
    {
        const char* v = std::getenv("WGR_TW_GROUND");
        return !v || !*v ? 2 : v[0] == '0' ? 0 : 1;
    }();
    return mode;
}

bool TidewaterGround::Enabled()
{
    return GroundMode() != 0;
}

std::string TidewaterGround::BaseName(const char* path)
{
    std::string s = path ? path : "";
    const size_t slash = s.find_last_of("\\/");
    if (slash != std::string::npos)
        s = s.substr(slash + 1);
    const size_t dot = s.find('.');
    if (dot != std::string::npos)
        s = s.substr(0, dot);
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    return s;
}

bool TidewaterGround::Applies(const std::string& base)
{
    if (base == "pol")
        return GroundMode() == 1;
    for (const std::string& c : Corners(base))
        if (c == "ps")
            return true;
    return false;
}

int TidewaterGround::KindOf(const std::string& code)
{
    // CfgSurfaces (retail CONFIG.BIN): Sand ps, SandAbel pi; Grass tn, GrassAbel tt, GrassHigh tv;
    // Forest pl; Field pol; Rock s??????? (st, ss, and Kolgujev's sh), of which Everon's sz (gravel /
    // shingle) and sp (sandy soil) look nothing like rock and get their own kinds
    if (code == "ps" || code == "pi")
        return 1;
    if (code == "tn" || code == "tt" || code == "tv")
        return 3;
    if (code == "pl")
        return 4;
    // Malden's forest floor (abel\pb: 78 % of the cells under its forest blocks, census 2026-11-06).
    // Only with GROUND-PBR, which gives the forest kind its photographed floor: before it, pb kept
    // OFP's own image and a default run must not change.
    if (code == "pb")
        return GroundPbr::Enabled() ? 4 : 0;
    // GROUND-PBR grass / dirt (2026-11-07, census): Malden's p4 is scrubby grass (1 % of its land),
    // Everon's zbh the trodden village ground (0.2 %, half of it beside houses and roads). Both kept
    // OFP's own image before; they join a kind only while that kind's photographed set is switched
    // on, so a default run does not change. Keep the defaults in step with ground-pbr.json.
    if (code == "p4")
        return GroundPbr::SwitchOn("WGR_GROUND_PBR_GRASS", true) ? 3 : 0;
    if (code == "zbh")
        return GroundPbr::SwitchOn("WGR_GROUND_PBR_DIRT", false) ? 6 : (GroundPbr::SwitchOn("WGR_GROUND_PBR_FIELD", true) ? 7 : 0);
    // GROUND-PBR-ALL (2026-11-08, census): Kolgujev's land is tundra: j9 48 %, t9 19 %, u2 15 % (moor, 82 %),
    // l4 7.7 % grey scree (rock), k5 7.5 % and h5 1.7 % dark peat / bog earth. All kept OFP's own image
    // before; each joins its kind only while that kind's photographed set is switched on.
    // GROUND-ALLMAPS (WGR_GROUND_ALLMAPS=1): the catalog has carried moor and peat "defaultOn" since 0fd222e69,
    // but these codes still defaulted off here, so a default run left all of Kolgujev on OFP's own images. Under
    // the switch the default follows the catalog (on), and e2 (0.7 %, ochre dry grass) joins the moor.
    const bool allMaps = GroundPbr::AllMaps();
    if (code == "j9" || code == "t9" || code == "u2" || (allMaps && code == "e2"))
        return GroundPbr::SwitchOn("WGR_GROUND_PBR_MOOR", allMaps) ? 8 : 0;
    if (code == "k5" || code == "h5")
        return GroundPbr::SwitchOn("WGR_GROUND_PBR_PEAT", allMaps) ? 9 : 0;
    // l4, the grey scree: rock before; under GROUND-ALLMAPS the moor (its rock set read as grey flecks across the
    // tundra from 50 m, A/B 2026-11-18)
    if (code == "l4")
        return GroundPbr::SwitchOn("WGR_GROUND_PBR_MOOR", allMaps) ? (allMaps ? 8 : 2) : 0;
    // GROUND-ALLMAPS, Nogova (Resistance's island, AddOns\Noe.pbo + O.pbo; census 2026-11-18 of noe.wrp's land):
    // t1 45 % lush grass, b1 19 % olive meadow, trava2/3 5.4 % grass, blita2/3 0.8 % (green, wet meadow) -> grass;
    // j1 6.8 % needle litter (64 % of its cells lie under forest blocks) -> forest floor; pt 11 % tan trodden
    // soil and pole1/2 0.4 % fields -> the field soil set (as Everon's sp); l1 / lom2 grey rock and the quarry
    // -> rock. s2 (8.3 %) and ps (2.3 %) already were rock and sand. None of these codes occurs on Everon,
    // Malden, Kolgujev or Desert Island.
    if (allMaps)
    {
        if (code == "t1" || code == "b1" || code == "trava2" || code == "trava3" || code == "blita2" || code == "blita3")
            return GroundPbr::SwitchOn("WGR_GROUND_PBR_GRASS", true) ? 3 : 0;
        if (code == "j1")
            return 4;
        if (code == "pt" || code == "pole1" || code == "pole2")
            return GroundPbr::SwitchOn("WGR_GROUND_PBR_FIELD", true) ? 7 : 0;
        if (code == "l1" || code == "lom2")
            return 2;
    }
    // GROUND-POM-ALL (census 2026-11-19, scripts/ground/ground_code_census.py): the last codes no kind took whose
    // look a photographed set carries -- Malden's mt (0.08 % of its land, dark trodden soil) -> the field soil;
    // Kolgujev's ta tb tc td (0.17 %, the tundra's dry-grass and bare-earth variants) and te (grey scree in grass,
    // as l4) -> the moor, m3 (0.05 %, green moss) -> grass. None of them occurs on another island's land. What is
    // left (concrete, runways, pads, village ground, snow, Nogova's park) keeps its own image and marches a relief
    // derived from it (Relief below).
    if (GroundPbr::PomAll())
    {
        if (code == "mt")
            return GroundPbr::SwitchOn("WGR_GROUND_PBR_FIELD", true) ? 7 : 0;
        if (code == "ta" || code == "tb" || code == "tc" || code == "td" || code == "te")
            return GroundPbr::SwitchOn("WGR_GROUND_PBR_MOOR", allMaps) ? 8 : 0;
        if (code == "m3")
            return GroundPbr::SwitchOn("WGR_GROUND_PBR_GRASS", true) ? 3 : 0;
    }
    // Runway tiles (eden rwn rwr rwb rw1 rw2 rw3 rw5 rwe, pure 3-letter images): the road asphalt set, kind 12
    if (code.size() == 3 && code[0] == 'r' && code[1] == 'w')
        return 12;
    if (code == "sz")
        return 5;
    if (code == "sp") // sandy soil: the field soil set (owner 2026-11-09), unless the dirt set is switched on
        return GroundPbr::SwitchOn("WGR_GROUND_PBR_DIRT", false) ? 6 : (GroundPbr::SwitchOn("WGR_GROUND_PBR_FIELD", true) ? 7 : 6);
    if (code == "pol")
        return 7;
    if (code.size() == 2 && code[0] == 's')
        return 2;
    return 0;
}

TidewaterGround::Plan TidewaterGround::PlanFor(const std::string& base)
{
    Plan plan;
    const std::vector<std::string> corners = Corners(base);
    std::map<std::string, int> count;
    for (const std::string& c : corners)
        ++count[c];
    plan.pure = count.size() == 1;
    int best = 0;
    for (const auto& [code, n] : count)
    {
        const int kind = KindOf(code);
        if (kind == 0)
            continue;
        const int score = n + (kind == 1 ? 100 : 0); // sand first: its bake also recolours
        if (score > best)
        {
            best = score;
            plan.kindA = kind;
            plan.codeA = code;
        }
    }
    if (plan.kindA == 0)
        return plan;
    best = 0;
    for (const auto& [code, n] : count)
    {
        if (KindOf(code) == plan.kindA)
            continue;
        if (n > best)
        {
            best = n;
            plan.kindB = KindOf(code);
            plan.codeB = code;
        }
    }
    return plan;
}

std::array<float, 3> TidewaterGround::AnchorLinear(const std::string& code) const
{
    const auto it = _means.find(code);
    if (code.empty() || it == _means.end())
        return {0, 0, 0};
    const auto lin = [](float v) { return v <= 0.04045f ? v / 12.92f : std::pow((v + 0.055f) / 1.055f, 2.4f); };
    // GROUND-PBR-ALL: Kolgujev's moor and peat (kinds 8, 9, only while their switch is on) sit darker than the
    // retail image's lit mean (owner: darker olive-brown tundra, not pale): the colour anchor, and with it the
    // far ground and the photo's chroma pull, are scaled down by a fifth
    const float k = KindOf(code) >= 8 ? 0.8f : 1.0f;
    return {lin(it->second[0]) * k, lin(it->second[1]) * k, lin(it->second[2]) * k};
}

void TidewaterGround::Prepare(const Landscape& land)
{
    const std::string world = land.GetName() ? land.GetName() : "";
    if (world == _world && !_means.empty())
        return;
    _world = world;
    _means.clear();
    const auto measure = [&](const std::string& base, const DecodedImage& image)
    {
        if (!image.valid())
            return;
        double sum[3] = {};
        const size_t n = size_t(image.width) * image.height;
        for (size_t p = 0; p < n; ++p)
            for (int c = 0; c < 3; ++c)
                sum[c] += image.rgba[p * 4 + c];
        _means[base] = {float(sum[0] / n / 255.0), float(sum[1] / n / 255.0), float(sum[2] / n / 255.0)};
    };
    // corner surfaces the transitions name, and the folder they live in
    std::map<std::string, std::string> cornerDirs;
    for (int i = 0; i < land.GetNTextures(); ++i)
    {
        Texture* t = land.GetTexture(i);
        if (!t)
            continue;
        const char* source = static_cast<const TextureWgpu*>(t)->SourceName();
        const std::string base = BaseName(source);
        if (base.size() == 8 && source)
        {
            const std::string path = source;
            const size_t slash = path.find_last_of("\\/");
            const std::string dir = slash == std::string::npos ? std::string() : path.substr(0, slash + 1);
            for (const std::string& c : Corners(base))
                cornerDirs.emplace(c, dir);
        }
        // the pure surfaces only ("ps", "sz", "pol", ...); GROUND-ALLMAPS: Nogova's pure images have longer names
        // (trava2, blita2, pole2), and an unmeasured code has no colour anchor (black far ground, chroma to black)
        const bool pure = GroundPbr::AllMaps() ? base.size() != 8 : base.size() <= 3;
        if (!pure || _means.count(base))
            continue;
        measure(base, DecodeLayer(t));
    }
    // A world need not place a pure surface on any cell (Eden never lays plain "ps": its beaches are
    // all transitions), yet the pure image ships beside the transitions; read it from there.
    for (const auto& [code, dir] : cornerDirs)
    {
        if (_means.count(code))
            continue;
        for (const char* ext : {".paa", ".pac"})
        {
            const std::string path = dir + code + ext;
            const auto bytes = ReadSource(path.c_str());
            if (bytes.empty())
                continue;
            measure(code, DecodePAABuffer(bytes.data(), bytes.size(), std::strcmp(ext, ".pac") != 0));
            break;
        }
    }
    LOG_INFO(Graphics, "Tidewater ground: {} pure OFP surfaces measured on '{}' (sand {}, field {})", _means.size(), world,
             _means.count("ps") ? "yes" : "no", _means.count("pol") ? "yes" : "no");
}

bool TidewaterGround::Recolour(const std::string& base, DecodedImage& image) const
{
    if (!Enabled() || !image.valid())
        return false;
    const Plan plan = PlanFor(base);
    if (plan.kindA != 0 && !Applies(base))
    {
        // every kind but the recoloured sand: OFP's colour stays (the shader replaces it by its
        // share); only the first kind's share, in alpha
        const std::vector<std::string> corners = Corners(base);
        const std::set<std::string> codes(corners.begin(), corners.end());
        // each code's mean and kind, once per layer: KindOf reads environment switches (getenv takes the CRT's
        // global lock), and per pixel on 16 threads that stalled Nogova's world load for minutes (GROUND-ALLMAPS)
        std::vector<std::pair<Rgb, bool>> known;
        for (const std::string& code : codes)
            if (const auto it = _means.find(code); it != _means.end())
                known.emplace_back(it->second, KindOf(code) == plan.kindA);
        const size_t n = size_t(image.width) * image.height;
        for (size_t p = 0; p < n; ++p)
        {
            uint8_t* px = &image.rgba[p * 4];
            float total = 0, mine = 0;
            for (const auto& [m, isMine] : known)
            {
                float d = 0;
                for (int k = 0; k < 3; ++k)
                    d += (px[k] / 255.0f - m[k]) * (px[k] / 255.0f - m[k]);
                const float l = std::exp(-d / (2 * 0.06f * 0.06f));
                total += l;
                if (isMine)
                    mine += l;
            }
            const float share = codes.size() > 1 ? (total > 1e-6f ? mine / total : 0.0f) : 1.0f;
            px[3] = uint8_t(std::clamp(share * 255.0f + 0.5f, 0.0f, 255.0f));
        }
        return true;
    }
    if (!Applies(base))
        return false;
    const bool field = base == "pol";
    const std::vector<std::string> corners = Corners(base);
    std::set<std::string> codes(corners.begin(), corners.end());
    const auto mean = [&](const std::string& code) -> const Rgb*
    {
        const auto it = _means.find(code);
        return it == _means.end() ? nullptr : &it->second;
    };
    const Rgb* own = mean(field ? "pol" : "ps");
    if (!own)
        return false;
    const float ownLum = std::max(Lum(*own), 0.02f);
    // Terrain.js: sand = mix(pale, paler, macro); drifts of warmer, coarser sand; soil = trodden bare
    // earth with sandy and dark humus patches. sRGB 0..1, as Tidewater's S() constants.
    const Rgb sandA{0.83f, 0.75f, 0.6f}, sandB{0.9f, 0.84f, 0.72f}, sandDrift{0.84f, 0.72f, 0.55f};
    const Rgb soilA{0.40f, 0.33f, 0.23f}, soilSandy{0.60f, 0.52f, 0.38f}, soilDark{0.17f, 0.13f, 0.08f};
    const int w = image.width, h = image.height;
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x)
        {
            uint8_t* px = &image.rgba[(size_t(y) * w + x) * 4];
            const Rgb c{px[0] / 255.0f, px[1] / 255.0f, px[2] / 255.0f};
            // this pixel's share of the recoloured surface: 1 on a pure layer; on a transition, the
            // corner surfaces' likelihoods by colour distance to their pure images
            float share = 1;
            if (!field && codes.size() > 1)
            {
                float total = 0, mine = 0;
                for (const std::string& code : codes)
                {
                    const Rgb* m = mean(code);
                    if (!m)
                        continue;
                    const float d = (c[0] - (*m)[0]) * (c[0] - (*m)[0]) + (c[1] - (*m)[1]) * (c[1] - (*m)[1]) +
                                    (c[2] - (*m)[2]) * (c[2] - (*m)[2]);
                    const float l = std::exp(-d / (2 * 0.06f * 0.06f));
                    total += l;
                    if (code == "ps")
                        mine += l;
                }
                share = total > 1e-6f ? mine / total : 0.0f;
            }
            // the sand share rides in alpha: the terrain shader builds Tidewater's sand per pixel
            // from it (tw_beach_sand, TWS_FLAG). OFP's ground layers are opaque, so nothing read it.
            if (!field)
                px[3] = uint8_t(std::clamp(share * 255.0f + 0.5f, 0.0f, 255.0f));
            if (share <= 0.002f)
                continue;
            const float u = (x + 0.5f) / w, v = (y + 0.5f) / h;
            const float m1 = Fbm(u, v, 4, field ? 31 : 11), m2 = Fbm(u + 0.37f, v + 0.61f, 3, field ? 47 : 23);
            Rgb tw;
            if (field)
            {
                tw = Mix(soilA, soilSandy, Smooth(0.45f, 0.72f, m1) * 0.55f);
                tw = Mix(tw, soilDark, Smooth(0.6f, 0.85f, m2) * 0.4f);
            }
            else
            {
                tw = Mix(sandA, sandB, Smooth(0.3f, 0.72f, m1));
                tw = Mix(tw, sandDrift, Smooth(0.55f, 0.8f, m2) * 0.45f);
            }
            // keep OFP's own detail (grain, furrows, footprints of the old image) as a luminance ratio
            const float ratio = std::clamp(Lum(c) / ownLum, 0.72f, 1.28f);
            const Rgb out = Mix(c, Rgb{tw[0] * ratio, tw[1] * ratio, tw[2] * ratio}, share);
            for (int k = 0; k < 3; ++k)
                px[k] = uint8_t(std::clamp(out[k] * 255.0f + 0.5f, 0.0f, 255.0f));
        }
    return true;
}

Ref<Texture> TidewaterGround::Bake(Texture* layer, AbstractTextBank* bank) const
{
    if (!layer || !bank || !Enabled())
        return nullptr;
    const std::string base = BaseName(static_cast<const TextureWgpu*>(layer)->SourceName());
    const Plan plan = PlanFor(base);
    // a pure layer's own image is opaque: its alpha already says "all of the first kind"
    if (plan.kindA == 0 || (plan.pure && !Applies(base)))
        return nullptr;
    DecodedImage image;
    if (!Cached(base, image))
    {
        image = DecodeLayer(layer);
        if (!Recolour(base, image))
            return nullptr;
    }
    return bank->CreateDynamic(image.width, image.height, image.rgba.data(), uint32_t(image.rgba.size()), true);
}

bool TidewaterGround::HasOwnPart(const std::string& base)
{
    if (base.empty())
        return false;
    const Plan plan = PlanFor(base);
    if (plan.kindA != 0 && plan.kindB != 0)
        return false; // a third, kind-less corner: too small a share to carry its own relief
    for (const std::string& c : Corners(base))
        if (KindOf(c) == 0)
            return true;
    return false;
}

DecodedImage TidewaterGround::Relief(const std::string& base, const Texture* layer) const
{
    DecodedImage out;
    if (!HasOwnPart(base))
        return out;
    const DecodedImage src = DecodeLayer(layer);
    if (!src.valid())
        return out;
    const int w = src.width, h = src.height;
    const size_t n = size_t(w) * h;
    // where the image is OFP's own: all of it on a layer without a kind, else the part the first kind's share
    // (the recoloured layer's alpha) leaves -- the photographed set covers the rest and marches its own relief
    std::vector<float> own(n, 1.0f);
    if (PlanFor(base).kindA != 0)
    {
        DecodedImage rec;
        if (!Cached(base, rec) || rec.width != w || rec.height != h)
            return out;
        for (size_t p = 0; p < n; ++p)
            own[p] = 1.0f - rec.rgba[p * 4 + 3] / 255.0f;
    }
    // luminance, high-passed against a wide box blur (wrapping: the layer tiles), so the image's broad shading
    // does not become a slope; then a 3x3 smoothing, so DXT blocks do not become steps
    std::vector<float> lum(n);
    for (size_t p = 0; p < n; ++p)
    {
        const uint8_t* px = &src.rgba[p * 4];
        lum[p] = (0.2126f * px[0] + 0.7152f * px[1] + 0.0722f * px[2]) / 255.0f;
    }
    const auto blur = [&](const std::vector<float>& in, int r)
    {
        std::vector<float> tmp(n), res(n);
        const float k = 1.0f / float(2 * r + 1);
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x)
            {
                float sum = 0;
                for (int d = -r; d <= r; ++d)
                    sum += in[size_t(y) * w + size_t(((x + d) % w + w) % w)];
                tmp[size_t(y) * w + x] = sum * k;
            }
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x)
            {
                float sum = 0;
                for (int d = -r; d <= r; ++d)
                    sum += tmp[size_t(((y + d) % h + h) % h) * w + x];
                res[size_t(y) * w + x] = sum * k;
            }
        return res;
    };
    const std::vector<float> broad = blur(lum, std::max(2, w / 16));
    for (size_t p = 0; p < n; ++p)
        lum[p] -= broad[p];
    const std::vector<float> hp = blur(lum, 1);
    // contrast: +-2.5 standard deviations of the owned part fill the relief (a floor keeps flat snow flat)
    double sum2 = 0, wsum = 0;
    for (size_t p = 0; p < n; ++p)
    {
        sum2 += double(hp[p]) * hp[p] * own[p];
        wsum += own[p];
    }
    if (wsum < 1.0)
        return out;
    const float scale = 1.0f / std::max(2.5f * float(std::sqrt(sum2 / wsum)), 0.03f);
    std::vector<float> ht(n);
    for (size_t p = 0; p < n; ++p)
        ht[p] = 0.5f + (std::clamp(0.5f + 0.5f * hp[p] * scale, 0.0f, 1.0f) - 0.5f) * own[p];
    out.width = w;
    out.height = h;
    out.rgba.resize(n * 4);
    const auto at = [&](int x, int y) { return ht[size_t((y % h + h) % h) * w + size_t((x % w + w) % w)]; };
    const auto byte = [](float v) { return uint8_t(std::clamp(v * 255.0f + 0.5f, 0.0f, 255.0f)); };
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x)
        {
            uint8_t* px = &out.rgba[(size_t(y) * w + x) * 4];
            // R / G: 0.5 + the height's change per texel along u (world +x) and v (world +z, the image rows)
            px[0] = byte(0.5f + 0.5f * (at(x + 1, y) - at(x - 1, y)));
            px[1] = byte(0.5f + 0.5f * (at(x, y + 1) - at(x, y - 1)));
            px[2] = byte(at(x, y));
            px[3] = byte(at(x, y));
        }
    return out;
}

bool TidewaterGround::Cached(const std::string& base, DecodedImage& image) const
{
    const auto it = _cache.find(base);
    if (it == _cache.end() || !it->second.valid())
        return false;
    image = it->second;
    return true;
}

void TidewaterGround::Precompute(const Landscape& land)
{
    const std::string world = land.GetName() ? land.GetName() : "";
    if (world == _cacheWorld)
        return;
    _cacheWorld = world;
    _cache.clear();
    if (!Enabled())
        return;
    Prepare(land);
    struct Job
    {
        std::string base;
        std::vector<uint8_t> bytes;
        bool pac = false;
        DecodedImage image;
        bool ok = false;
    };
    std::vector<Job> jobs;
    std::set<std::string> seen;
    for (int i = 0; i < land.GetNTextures(); ++i)
    {
        const Texture* t = land.GetTexture(i);
        const char* source = t ? static_cast<const TextureWgpu*>(t)->SourceName() : nullptr;
        if (!source)
            continue;
        const std::string base = BaseName(source);
        if (!seen.insert(base).second)
            continue;
        const Plan plan = PlanFor(base);
        if (plan.kindA == 0 && !Applies(base))
            continue;
        Job job;
        job.base = base;
        job.bytes = ReadSource(source); // file access stays on this thread
        job.pac = Contains(source, ".pac");
        if (!job.bytes.empty())
            jobs.push_back(std::move(job));
    }
    const unsigned threads = std::clamp(std::thread::hardware_concurrency(), 1u, 16u);
    std::vector<std::thread> pool;
    for (unsigned w = 0; w < threads; ++w)
        pool.emplace_back([&, w]
        {
            for (size_t j = w; j < jobs.size(); j += threads)
            {
                Job& job = jobs[j];
                job.image = DecodePAABuffer(job.bytes.data(), job.bytes.size(), !job.pac);
                job.ok = Recolour(job.base, job.image);
            }
        });
    for (std::thread& t : pool)
        t.join();
    for (Job& job : jobs)
        if (job.ok)
            _cache.emplace(job.base, std::move(job.image));
    LOG_INFO(Graphics, "Tidewater ground: {} layers decoded and recoloured on {} threads", _cache.size(), threads);
}
} // namespace Poseidon
