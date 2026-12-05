#pragma once

// OFP-MATERIALS (WGR_OFP_MATERIALS=1): a physical material for every 2001 OFP/CWA surface.
//
// OFP content has no RVMAT. Its sections reach the retained shader with an albedo and, where an
// enhancement pack ships one, a `_nohq` normal -- and nothing in the lanes an Arma RVMAT fills
// with SMDI (specular level / gloss) or AS (ambient shadow). This header fills those lanes:
//
//   1. A replacement texture that names its own PBR map (materials.json `arh` / `orm`) binds it in the
//      SMDI lane (EngineWgpu.cpp) and the shader reads AO / roughness (/ metal) per texel.
//   2. Every other retail texture gets a FAMILY (glass, metal, painted metal, wood, plaster/concrete,
//      brick, roof tiles, fabric, rubber, foliage, bark, stone, asphalt) from its name, its model's name
//      and the curated table (content/default-packs/visual/ofp-materials.json, shipped in
//      op_ground_materials.pbo as ofp_materials.json). A family is a roughness, metalness, reflectance
//      and how strongly the shader derives per-texel roughness and cavity from the albedo itself.
//
// Pure functions of names: no engine types, unit-tested on their own
// (tests/unit/engine/WgpuRenderer/test_ofp_material.cpp).
//
// The per-texel derivation in the shader follows the usual "PBR maps from a diffuse photo" approach
// (Materialize, MIT, github.com/BoundingBoxSoftware/Materialize; pbr_batch, github.com/alexmmx/pbr_batch;
// Bitmap2Material's luminance-based roughness): luminance against the texture's local mean is a cavity
// signal; darker-than-local texels (grout, dirt, rust, cracks) are rougher and occluded, brighter ones
// slightly smoother. Reflectance follows Filament's dielectric parameterisation, f0 = 0.16 r^2
// (r = 0.5 -> F0 0.04).

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <initializer_list>
#include <string>
#include <string_view>

namespace Poseidon::OfpMaterial
{

enum class Family : uint8_t
{
    None = 0,
    Generic,
    Glass,
    Metal,
    PaintedMetal,
    Wood,
    Plaster, // concrete, plaster, render
    Brick,
    RoofTile,
    Fabric,
    Rubber,
    Foliage,
    Bark,
    Stone,
    Asphalt,
    Count
};

struct Params
{
    float roughness = 0.75f;   // perceptual (GGX alpha = r^2)
    float metal = 0.0f;
    float reflectance = 0.5f;  // Filament: f0 = 0.16 r^2
    float derive = 0.5f;       // 0..1: per-texel roughness from the albedo's local contrast
    float aoStrength = 0.5f;   // 0..1: cavity (derived or mapped AO) applied to the specular
    Family family = Family::None;
};

inline const char* FamilyName(Family f)
{
    switch (f)
    {
    case Family::Generic: return "generic";
    case Family::Glass: return "glass";
    case Family::Metal: return "metal";
    case Family::PaintedMetal: return "painted_metal";
    case Family::Wood: return "wood";
    case Family::Plaster: return "plaster";
    case Family::Brick: return "brick";
    case Family::RoofTile: return "roof_tile";
    case Family::Fabric: return "fabric";
    case Family::Rubber: return "rubber";
    case Family::Foliage: return "foliage";
    case Family::Bark: return "bark";
    case Family::Stone: return "stone";
    case Family::Asphalt: return "asphalt";
    default: return "none";
    }
}

inline Family FamilyFromName(std::string_view name)
{
    for (int i = 1; i < int(Family::Count); ++i)
        if (name == FamilyName(Family(i)))
            return Family(i);
    if (name == "concrete")
        return Family::Plaster;
    return Family::None;
}

// The presets. Roughness / reflectance values are the common measured ranges for these materials
// (Filament material guide, Lagarde's Frostbite PBR course charts); metal is kept below 1 for OFP's
// sheet metal because its albedo bakes rust, paint and dirt into one map.
inline Params Preset(Family f)
{
    Params p;
    p.family = f;
    switch (f)
    {
    case Family::None: p = Params{}; break;
    case Family::Generic: p.roughness = 0.75f; p.reflectance = 0.5f; p.derive = 0.5f; p.aoStrength = 0.5f; break;
    case Family::Glass: p.roughness = 0.06f; p.reflectance = 0.5f; p.derive = 0.1f; p.aoStrength = 0.0f; break;
    case Family::Metal: p.roughness = 0.45f; p.metal = 0.7f; p.reflectance = 0.5f; p.derive = 0.8f; p.aoStrength = 0.6f; break;
    case Family::PaintedMetal: p.roughness = 0.5f; p.reflectance = 0.5f; p.derive = 0.5f; p.aoStrength = 0.5f; break;
    case Family::Wood: p.roughness = 0.75f; p.reflectance = 0.45f; p.derive = 0.6f; p.aoStrength = 0.6f; break;
    case Family::Plaster: p.roughness = 0.85f; p.reflectance = 0.45f; p.derive = 0.5f; p.aoStrength = 0.6f; break;
    case Family::Brick: p.roughness = 0.85f; p.reflectance = 0.45f; p.derive = 0.7f; p.aoStrength = 0.8f; break;
    case Family::RoofTile: p.roughness = 0.7f; p.reflectance = 0.5f; p.derive = 0.6f; p.aoStrength = 0.7f; break;
    case Family::Fabric: p.roughness = 0.95f; p.reflectance = 0.35f; p.derive = 0.3f; p.aoStrength = 0.4f; break;
    case Family::Rubber: p.roughness = 0.85f; p.reflectance = 0.4f; p.derive = 0.3f; p.aoStrength = 0.4f; break;
    case Family::Foliage: p.roughness = 0.6f; p.reflectance = 0.5f; p.derive = 0.4f; p.aoStrength = 0.5f; break;
    case Family::Bark: p.roughness = 0.9f; p.reflectance = 0.4f; p.derive = 0.6f; p.aoStrength = 0.7f; break;
    case Family::Stone: p.roughness = 0.8f; p.reflectance = 0.45f; p.derive = 0.7f; p.aoStrength = 0.7f; break;
    case Family::Asphalt: p.roughness = 0.85f; p.reflectance = 0.5f; p.derive = 0.5f; p.aoStrength = 0.5f; break;
    case Family::Count: break;
    }
    return p;
}

inline std::string Lower(std::string_view s)
{
    std::string out(s);
    for (char& c : out)
        c = c == '\\' ? '/' : static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

inline std::string_view StemOf(std::string_view path)
{
    if (const auto slash = path.find_last_of('/'); slash != std::string_view::npos)
        path.remove_prefix(slash + 1);
    if (const auto dot = path.find_last_of('.'); dot != std::string_view::npos)
        path = path.substr(0, dot);
    return path;
}

inline bool HasAny(std::string_view s, std::initializer_list<std::string_view> tokens)
{
    for (auto t : tokens)
        if (s.find(t) != std::string_view::npos)
            return true;
    return false;
}

// The family a texture's file name says it is. OFP's data is Czech-authored: sklo/okno = glass/window,
// plech = sheet metal, zelezo = iron, rez = rust, drevo/prkna = wood/planks, omitka = plaster,
// beton = concrete, cihly = bricks, strecha/tasky = roof/tiles, latka/plachta = cloth/tarp, guma/pneu =
// rubber/tyre, list/jehlici = leaves/needles, kura/kmen = bark/trunk, kamen/skala = stone/rock,
// asfalt/silnice = asphalt/road, zed/stena = wall, dum = house. Order matters: the specific part first.
inline Family FamilyFromTexture(std::string_view textureStem)
{
    const std::string_view s = textureStem;
    if (s.empty())
        return Family::None;
    // Not okno / okna (window): on OFP houses that is the whole facade atlas with its windows painted in, and the
    // panes themselves are WGR_WINDOW_GLASS's per-texel job. A texture named for its glass is glass.
    if (HasAny(s, {"sklo", "skla", "glass"}))
        return Family::Glass;
    if (HasAny(s, {"guma", "pneu", "tyre", "tire", "kolo", "kola", "rubber"}))
        return Family::Rubber;
    if (HasAny(s, {"kura", "kmen", "bark", "trunk"}))
        return Family::Bark;
    if (HasAny(s, {"list", "jehl", "krovi", "bush", "leaf", "leaves", "trava", "grass", "smrk", "jedl", "borov",
                   "briz", "javor", "strom", "hedge"}))
        return Family::Foliage;
    if (HasAny(s, {"latk", "plachta", "plachty", "tarp", "vlajk", "flag", "zaves", "koberec", "matrac", "stan_",
                   "cloth", "fabric", "vojak", "uniform"}))
        return Family::Fabric;
    if (HasAny(s, {"strech", "taska", "tasky", "krytin", "roof", "sindel", "eternit"}))
        return Family::RoofTile;
    if (HasAny(s, {"cihl", "cihel", "brick", "zdivo"}))
        return Family::Brick;
    if (HasAny(s, {"plech", "zelez", "kov", "metal", "rez", "trubk", "roura", "hlavn", "sud", "nadrz", "kontejner",
                   "zabradl", "anten", "stozar", "cistern", "iron", "steel", "rust", "pipe"}))
        return Family::Metal;
    if (HasAny(s, {"drev", "prkn", "tram", "wood", "plank", "lavick", "plot", "dvere", "stodol", "srub", "bedn",
                   "fence", "door", "crate"}))
        return Family::Wood;
    if (HasAny(s, {"asfalt", "silnic", "asphalt", "road"}))
        return Family::Asphalt;
    if (HasAny(s, {"kamen", "skal", "rock", "stone", "dlazb", "zula", "mramor", "pomnik", "chodnik"}))
        return Family::Stone;
    if (HasAny(s, {"omit", "beton", "concrete", "panel", "zed", "stena", "fasad", "blok", "cement", "plaster",
                   "wall", "dum", "domek", "domy", "mesto", "kostel", "kaple", "hospoda", "garaz", "strop", "podlah"}))
        return Family::Plaster;
    return Family::None;
}

// The fallback a model's own path gives (a texture named after a part code, `dum01_side`, still lives on a
// house): buildings are rendered walls, vehicles painted metal, everything else generic.
inline Family FamilyFromModel(std::string_view modelPath, bool isVehicle)
{
    if (isVehicle)
        return Family::PaintedMetal;
    const std::string m = Lower(modelPath);
    const std::string_view stem = StemOf(m);
    if (HasAny(stem, {"dum", "domek", "domy", "budov", "house", "kostel", "kaple", "hospoda", "mesto", "garaz",
                      "stodol", "panelak", "blok", "hangar", "hruz"}))
        return Family::Plaster;
    if (HasAny(stem, {"strom", "smrk", "borov", "dub", "buk", "briz", "krovi", "tree", "bush"}))
        return Family::Foliage;
    return Family::Generic;
}

inline Params Classify(std::string_view texturePath, std::string_view modelPath, bool isVehicle)
{
    const std::string t = Lower(texturePath);
    Family f = FamilyFromTexture(StemOf(t));
    // A vehicle's "panel" / "stena" (side) is its painted body, not a rendered wall.
    if (isVehicle && (f == Family::Plaster || f == Family::Stone))
        f = Family::None;
    if (f == Family::None)
        f = FamilyFromModel(modelPath, isVehicle);
    return Preset(f);
}

// GPU packing (WgrModelMaterial::ofp_pbr, gpu_driven.wgsl OFP_* constants).
// word 0: pack4x8unorm(roughness, metal, reflectance, derive)
// word 1: bits 0-7 family, bit 8 the SMDI lane holds OUR map (R = AO, G = roughness), bit 9 that map is
//         glTF ORM (B = metal) rather than ARH (B/A = height), bit 10 the albedo has the AO multiplied in
//         already (the map's AO then occludes the specular only), bits 16-23 aoStrength, bit 31 valid.
constexpr uint32_t kFlagOwnMap = 1u << 8;
constexpr uint32_t kFlagOrm = 1u << 9;
constexpr uint32_t kFlagAoInAlbedo = 1u << 10;
constexpr uint32_t kFlagValid = 1u << 31;

inline uint32_t Unorm8(float v)
{
    return uint32_t(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f));
}

inline std::array<uint32_t, 2> Pack(const Params& p, uint32_t flags)
{
    if (p.family == Family::None)
        return {0u, 0u};
    const uint32_t w0 = Unorm8(p.roughness) | (Unorm8(p.metal) << 8) | (Unorm8(p.reflectance) << 16) |
                        (Unorm8(p.derive) << 24);
    const uint32_t w1 = uint32_t(p.family) | (flags & 0x700u) | (Unorm8(p.aoStrength) << 16) | kFlagValid;
    return {w0, w1};
}

} // namespace Poseidon::OfpMaterial
