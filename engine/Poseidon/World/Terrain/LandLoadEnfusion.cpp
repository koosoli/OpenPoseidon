// SPDX-License-Identifier: GPL-3.0-or-later
//
// RFG-005 — loading an Enfusion (Arma Reforger) world NATIVELY, straight out of the
// installed game's `.pak` archives, with no conversion step and no file written.
//
// Everything this needs was already in the engine library: `PakArchive` opens the
// container, `ReadTerrainDescriptor` and `ReadTerrainTile` decode the terrain. What
// was missing was a caller — every one of those readers was reachable only from the
// asset CLI, so the engine could describe a Reforger world in perfect detail and not
// draw a pixel of it. This file is the caller.
//
// WHAT IT DOES NOT DO, stated up front so the gap is not mistaken for a bug:
//   * no objects. Placements live in the `.ent` EBIN world and name PREFABS, which
//     resolve through a `.et` inheritance chain that today lives in the tool
//     (`XobCommand::ResolvePrefabModel`). Terrain first.
//   * no surface materials. The per-cell assignment is the `.ttile` TMAT chunk and
//     its palette the `.terr` MATS list; the decoder for the former is in the tool
//     as well. Until it moves, the ground draws in the renderer's fallback, which is
//     white — the milestone the earlier records named as the right first one.
//
// Resampling: Everon is 6401 x 6401 samples at 2 m. The engine's terrain grid is a
// power of two, so the Enfusion grid is point-sampled into it. That is a reduction
// and it is deliberate — 2048 x 2048 over 12.8 km is 6.25 m a cell, the same figure
// the converting exporter produces, so the two routes are comparable.

#include <Poseidon/Foundation/Platform/EnvOnce.hpp>
#include <Poseidon/Dev/Diag/StreamingDiag.hpp> // RFG-097/099: the nativeStreaming lever
#include <Poseidon/World/Terrain/Landscape.hpp>

#include <Poseidon/Asset/Formats/Enfusion/EbinWorld.hpp>
#include <Poseidon/Asset/Formats/Enfusion/EnfusionMount.hpp>
#include <Poseidon/Asset/Formats/Enfusion/PrefabResolve.hpp>
#include <Poseidon/Asset/Formats/Enfusion/ResourceDatabase.hpp>
#include <Poseidon/Foundation/Platform/AppConfig.hpp>
#include <Poseidon/Asset/Formats/Enfusion/XobConvert.hpp>
#include <Poseidon/World/Model/ModelCache.hpp> // RFG-097 external loader
#include <Poseidon/World/Model/ShapeAdapter.hpp>
#include <Poseidon/Asset/Formats/Enfusion/XobModel.hpp>
#include <Poseidon/Asset/Formats/P3D/MLODLoader.hpp>
#include <Poseidon/Asset/Formats/P3D/MLODWriter.hpp>
#include <Poseidon/Graphics/Rendering/Shape/Shape.hpp>
#include <Poseidon/Asset/Formats/Enfusion/PakArchive.hpp>
#include <Poseidon/Asset/Formats/Enfusion/TerrainMaterials.hpp>
#include <Poseidon/Asset/Formats/Enfusion/TerrainTile.hpp>
#include <Poseidon/Asset/Formats/Material/EmatSource.hpp>
#include <Poseidon/Asset/Formats/Material/EmatMaterialAdapter.hpp>
#include <Poseidon/Core/ProgressSystem.hpp>
#include <Poseidon/Core/TaskPool.hpp>
#include <Poseidon/World/Terrain/ObjectStreamPrepare.hpp>
#include <Poseidon/Graphics/Core/Engine.hpp>
#include <Poseidon/Graphics/Textures/EddsReader.hpp>
#include <array>
#include <atomic>
#include <optional>
#include <unordered_set>
#include <chrono>
#include <functional>
#include <Poseidon/Graphics/Textures/EnfusionTextureName.hpp> // RFG-070 `enft|` layer tint
#include <Poseidon/Graphics/Textures/Image.hpp>
#include <Poseidon/Graphics/Textures/PAADecoder.hpp>
#include <Poseidon/Graphics/Textures/PreparedTextures.hpp> // ROAD-PHASES: store stats around the road batch
#include <Poseidon/Graphics/Textures/TextureBank.hpp>
#include <Poseidon/Foundation/Framework/Log.hpp>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cmath>
#include <fstream>
#include <unordered_map>
#include <iterator>
#include <filesystem>
#include <future>
#include <limits>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace
{
using Poseidon::Asset::Formats::Enfusion::EnfusionMount;
using Poseidon::Asset::Formats::Enfusion::ReadTerrainDescriptor;
using Poseidon::Asset::Formats::Enfusion::ReadTerrainTile;
using Poseidon::Asset::Formats::Enfusion::TerrainDescriptor;
using Poseidon::Asset::Formats::Enfusion::TerrainTile;
using Poseidon::Asset::Formats::Enfusion::FourCC;
using Poseidon::Asset::Formats::Enfusion::IffChunk;
using Poseidon::Asset::Formats::Enfusion::IffFile;
using Poseidon::Asset::Formats::Enfusion::ReadIff;
namespace Tmat = Poseidon::Asset::Formats::Enfusion::Tmat;

std::string LowerCopy(std::string s)
{
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

/// Which world to load out of the archives. `POSEIDON_REFORGER_WORLD` overrides it;
/// the default is Everon, whose internal name is Eden.
std::string selectedNativeWorld;
const char* WantedWorld() { return selectedNativeWorld.c_str(); }

// RFG-008: one palette entry's `.emat` resolved to an uploadable ground texture.
//
// The chain, and why each link is what it is:
//   * `.emat` is TEXT and ParseEmat takes bytes, so the archive's bytes go straight
//     in. The engine's own `.emat` loaders go through QIFStreamB, which is exactly
//     the layer that cannot see inside a `.pak`.
//   * 18% of Reforger materials inherit, so the parent chain is resolved first, with
//     the loader reading parents out of the mount as well.
//   * The colour key order BCRMap -> AlbedoMap -> BCR_1 is measured, not guessed.
//     The Arma-side history is why it matters: picking the colour layer by FILENAME
//     broke on three consecutive generations, twice drawing a whole island white.
//   * A small mip, not the top one. An Everon ground BCR is 2048^2 BC7 and this is a
//     layer that gets minified anyway, so mip N costs nothing and keeps 22 materials
//     off the memory budget.
//! RFG-066: WHICH of the four ways an Enfusion material can name an albedo answered.
//!
//! Not cosmetic. "The buildings are pale and grey" is a claim about a proportion, and
//! before this there was no denominator anywhere in the load -- only a per-material
//! warning capped at 25 lines, which can say "these failed" and can never say "and
//! these 5,000 did not". The three earlier sessions that guessed at this each guessed
//! at a bucket that turns out to be empty.
enum class ColourKind
{
    None,      //!< nothing bindable; the section draws in the renderer's fallback
    OwnMap,    //!< `BCRMap` / `AlbedoMap` / `GBufferAlbedo` -- the object's own albedo
    LayerTile, //!< `BCR_1..4` -- a SHARED library tile, and see the census note below
    Flat       //!< no map at all, only a constant `Color` (RFG-039's `enfc|`)
};

//! The measured key order, in one place because two callers need it: the terrain's
//! surface palette and the model converter's texture slot. Picking the colour layer
//! by FILENAME instead broke on three consecutive Arma generations and twice drew a
//! whole island white.
std::string ColourTextureOf(const Poseidon::Asset::Material::EmatMaterial& material, ColourKind* kind = nullptr)
{
    const auto answer = [kind](const std::string& path, ColourKind k)
    {
        if (kind != nullptr)
            *kind = path.empty() ? ColourKind::None : k;
        return path;
    };

    std::string path = material.TextureOf("BCRMap");
    if (path.empty())
        path = material.TextureOf("AlbedoMap");
    if (!path.empty())
        return answer(path, ColourKind::OwnMap);
    // RFG-039: a `MatPBRMulti` numbers its layers, and layer 1 is not always the one
    // carrying an albedo -- `BarrelMetal_01` declares `Color_1` and `NMO_1` with no
    // `BCR_1`, and its actual maps are `BCR_2`..`BCR_4`. Taking only `BCR_1` left the
    // barrel white while four albedos sat in the same file.
    //
    // RFG-066 checked whether this order still leaves anything behind, over all 5,294
    // `.emat` under `Assets/Structures/**` with inheritance resolved, and it does not:
    // 2,176 answer a plain `BCRMap`, 2,889 a `BCR_N`, 121 only a flat `Color`, and the
    // 108 that answer nothing are 30 `MatLightPortal` + 1 `MatLightSource` (not
    // surfaces), 27 `MatPBRDecal` (already hidden below) and 50 genuinely empty base
    // materials. NOTHING falls through to a named layer map -- `MudBCRMap` (1,875
    // files) and `DirtBCRMap` (1,552) never occur without a `BCR_N` beside them, and
    // corpus-wide exactly 2 of 10,313 materials would ever reach such a fallback. So
    // the "take the dominant layer instead of nothing" repair this was expected to
    // need would move zero materials, and is deliberately not written.
    for (int layer = 1; layer <= 4 && path.empty(); ++layer)
        path = material.TextureOf("BCR_" + std::to_string(layer));
    // Skipping a layer whose `Enabled_N` is 0, the way the converting exporter does
    // (XobCommand.cpp), was measured too: layer 1 has no `Enabled_1` by construction
    // and is present in every one of them, so "lowest present" and "lowest ENABLED"
    // name the same tile in 0 of 9,745 `Assets/**` materials. The divergence from the
    // exporter is real and it is inert.
    if (!path.empty())
        return answer(path, ColourKind::LayerTile);
    return answer(material.TextureOf("GBufferAlbedo"), ColourKind::OwnMap);
}

//! RFG-066: what the load resolved, by kind, over the DISTINCT materials it touched.
//!
//! `tintDiscarded` is the one that names the reported defect. A `BCR_N` is not the
//! object's albedo: it is a one-metre shared library tile out of `Assets/_SharedData`
//! -- 2,548 of the 2,889 structure materials that use one, served by just 436 distinct
//! tiles -- and what makes a given wall its own colour is the per-layer `Color_N`
//! beside it. 2,608 of those 2,889 (90.3%) author one, median 0.385 0.356 0.322, and
//! this path used to bind the raw tile and discard it: unrelated walls came out the
//! same pale grey because they were literally the same square metre of texture.
//!
//! RFG-070 closed that. The tint now travels to the texture source as an `enft|r,g,b|`
//! wrapper around the name and the tile is rescaled to have it as its mean, which is
//! MAT-054's rule from the converting exporter (XobCommand.cpp) rather than a second
//! one. So `tintApplied` is what the repair does and `tintDiscarded` is what is LEFT --
//! and it must be read as "still dropped", not "dropped by design". It stays non-zero
//! only for materials that declare a `Color_N` this cannot resolve to a usable mix, and
//! for every material when the dev panel's switch is off, which is the A/B.
struct ColourCensus
{
    size_t ownMap = 0;
    size_t layerTile = 0;
    size_t tintAuthored = 0;  //!< subset of layerTile: the material authored a `Color_N` at all
    size_t tintApplied = 0;   //!< subset of tintAuthored: RFG-070 rescaled the tile to it
    size_t tintDiscarded = 0; //!< subset of tintAuthored: it was authored and still dropped
    size_t tintMaskWeighted = 0; //!< subset of tintApplied: a `MaskMap` decided the layer mix
    size_t flat = 0;
    size_t none = 0;
    std::string firstTintDiscarded;
    std::string firstNone;

    size_t Total() const { return ownMap + layerTile + flat + none; }
};

ColourCensus GColourCensus;

//! RFG-039: `enfc|R,G,B` for a material whose colour is a CONSTANT, not a map.
//!
//! Reforger's `MatPBRBasic` frequently carries no albedo at all -- 71 sections in one
//! village -- only a `Color` property. A section with no texture draws white, so a
//! material saying "dark grey" produced a bright white crash barrier. The colour is
//! there; nothing was reading it.
std::string ColourConstantOf(const Poseidon::Asset::Material::EmatMaterial& material)
{
    const auto* property = material.Find("Color");
    if (property == nullptr || property->values.size() < 3)
        return {};
    for (int i = 0; i < 3; ++i)
        if (!property->values[static_cast<size_t>(i)].isNumber)
            return {};
    char text[96];
    std::snprintf(text, sizeof(text), "enfc|%.4f,%.4f,%.4f", property->values[0].number, property->values[1].number,
                  property->values[2].number);
    return text;
}

//! Reads one `.emat` out of the mount, parents resolved.
bool LoadEmatFromMount(const EnfusionMount& mount, const std::string& ematPath,
                       Poseidon::Asset::Material::EmatMaterial& out)
{
    namespace Mat = Poseidon::Asset::Material;
    std::vector<uint8_t> bytes;
    if (!mount.Read(ematPath, bytes))
        return false;
    out = Mat::ParseEmat(std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()));
    if (!out.valid())
        return false;
    Mat::ResolveEmatInheritance(out,
                                [&mount](const std::string& parentPath, std::string& text)
                                {
                                    std::vector<uint8_t> parentBytes;
                                    if (!mount.Read(parentPath, parentBytes))
                                        return false;
                                    text.assign(reinterpret_cast<const char*>(parentBytes.data()),
                                                parentBytes.size());
                                    return true;
                                });
    return true;
}

//! One `.edds` out of the archives, decoded to RGBA at or below `maxEdge`.
bool DecodeEddsRgba(const EnfusionMount& mount, const std::string& path, int maxEdge, int& width, int& height,
                    std::vector<uint8_t>& rgba)
{
    std::vector<uint8_t> bytes;
    if (!mount.Read(path, bytes))
        return false;
    if (!Poseidon::IsEddsBuffer(bytes.data(), bytes.size()))
        return false;
    const Poseidon::EddsImage image = Poseidon::ReadEddsBuffer(bytes.data(), bytes.size());
    if (!image.valid() || image.mipmaps.empty())
        return false;
    size_t level = 0;
    for (size_t i = 0; i < image.mipmaps.size(); ++i)
    {
        level = i;
        if (image.mipmaps[i].width <= maxEdge && image.mipmaps[i].height <= maxEdge)
            break;
    }
    const auto& mip = image.mipmaps[level];
    if (mip.width <= 0 || mip.height <= 0 || mip.data.empty())
        return false;
    rgba.assign(static_cast<size_t>(mip.width) * static_cast<size_t>(mip.height) * 4, 0);
    if (!Poseidon::ConvertPixels(mip.data.data(), rgba.data(), mip.width, mip.height, image.format,
                                 Poseidon::PixelFormat::RGBA8888))
        return false;
    if (image.format == Poseidon::PixelFormat::ARGB8888)
        for (size_t i = 0; i + 2 < rgba.size(); i += 4)
            std::swap(rgba[i], rgba[i + 2]);
    width = mip.width;
    height = mip.height;
    return true;
}

//! RFG-070: the colour a shared layer tile is supposed to be worn in.
//!
//! This is MAT-054's rule (XobCommand.cpp:1030-1200), read out of the converting exporter
//! rather than re-derived, because the two paths drawing the same building in two colours
//! is a worse outcome than either colour being slightly wrong.
//!
//! What the exporter established, and what is copied verbatim:
//!
//!   * the TILE is the base layer -- the lowest present index -- because the mask weights
//!     OVERLAY layers (mud, rust, weathering) over a base, and picking the heaviest-weighted
//!     layer's tile swaps a church's ceramic roof for painted metal plates.
//!   * the COLOUR is the `Color_N` of every present, enabled layer, weighted by the
//!     `MaskMap`'s channel means -- R, G, B weight layers 2, 3, 4 and layer 1 takes the
//!     remainder, measured as a partition of unity on WaterTower_02's global mask.
//!   * first-wins is NOT good enough and this is the model that proved it: WaterTower_01's
//!     `Color_2` is a near-black blue (0.031 0.133 0.191) and its concrete and steel are
//!     0.381 and 0.402 grey, so taking layer 2 alone paints the whole tower near-black.
//!
//! One deliberate divergence, and it is a cost divergence, not a rule divergence: the mask
//! is decoded at a SMALL mip (64 px) instead of full size. Only its per-channel mean is
//! wanted and a mip is a box average, so the number is the same one; what changes is that
//! a world load does not decode a few thousand 2k masks to get it.
struct LayerTint
{
    bool authored = false;     //!< a `Color_N` sits beside a `BCR_N` in this material
    bool resolved = false;     //!< subset of authored: `rgb` below is usable
    bool maskWeighted = false; //!< the mix came from a `MaskMap` and not from equal weights
    float rgb[3] = {0.0f, 0.0f, 0.0f};
};

//! A mask's R, G and B means at its 64-px mip, or `decoded == false`.
//!
//! Memoised per path for the mount's current generation: decoding the mask (the whole
//! `.edds`, every mip) was most of what a tint costs, and the same material -- so the same
//! mask -- recurs across hundreds of part models and streamed conversions. The means are
//! the same numbers either way.
struct MaskMeans
{
    bool decoded = false;
    double mean[3] = {0.0, 0.0, 0.0};
};

MaskMeans MaskChannelMeans(const EnfusionMount& mount, const std::string& maskPath)
{
    static std::mutex mutex;
    static std::unordered_map<std::string, MaskMeans> cache;
    static const EnfusionMount* cacheMount = nullptr;
    static uint64_t cacheGeneration = 0;
    const uint64_t generation = mount.Generation();
    {
        std::lock_guard lock(mutex);
        if (cacheMount != &mount || cacheGeneration != generation)
        {
            cache.clear();
            cacheMount = &mount;
            cacheGeneration = generation;
        }
        if (const auto hit = cache.find(maskPath); hit != cache.end())
            return hit->second;
    }
    MaskMeans out;
    int width = 0, height = 0;
    std::vector<uint8_t> rgba;
    if (DecodeEddsRgba(mount, maskPath, 64, width, height, rgba) && !rgba.empty())
    {
        const size_t texels = rgba.size() / 4;
        for (int c = 0; c < 3; ++c)
        {
            double sum = 0.0;
            for (size_t t = 0; t < texels; ++t)
                sum += rgba[t * 4 + static_cast<size_t>(c)];
            out.mean[c] = sum / (255.0 * static_cast<double>(texels));
        }
        out.decoded = true;
    }
    std::lock_guard lock(mutex);
    if (cacheMount == &mount && cacheGeneration == generation)
        cache.emplace(maskPath, out);
    return out;
}

LayerTint ResolveLayerTint(const EnfusionMount& mount, const Poseidon::Asset::Material::EmatMaterial& material)
{
    LayerTint out;

    // The mask's channel means. Layer 1 is the base and takes whatever the three overlay
    // channels leave; a mask that will not decode is not an error, it just means the
    // layers weigh the same -- still a guess, but an unbiased one, where file order is not.
    float weight[5] = {0.0f, 0.0f, 0.0f, 0.0f, 0.0f}; // 1-based
    const std::string maskPath = material.TextureOf("MaskMap");
    if (!maskPath.empty())
    {
        if (const MaskMeans means = MaskChannelMeans(mount, maskPath); means.decoded)
        {
            double covered = 0.0;
            for (int c = 0; c < 3; ++c)
            {
                weight[c + 2] = static_cast<float>(means.mean[c]);
                covered += means.mean[c];
            }
            weight[1] = static_cast<float>(covered < 1.0 ? 1.0 - covered : 0.0);
            out.maskWeighted = true;
        }
    }

    float total = 0.0f;
    float blended[3] = {0.0f, 0.0f, 0.0f};
    for (int layer = 1; layer <= 4; ++layer)
    {
        const std::string index = std::to_string(layer);
        if (material.TextureOf("BCR_" + index).empty())
            continue;
        // RFG-131: layers 2..4 default OFF (Workbench class default); layer 1 has no switch.
        if (!Poseidon::Asset::Material::EmatLayerEnabled(material, layer))
            continue;
        float colour[4] = {0.0f, 0.0f, 0.0f, 0.0f};
        if (!material.Vec4Of("Color_" + index, colour))
            continue;
        const float w = out.maskWeighted ? weight[layer] : 1.0f;
        for (int c = 0; c < 3; ++c)
            blended[c] += colour[c] * w;
        total += w;
    }
    // `authored` and `resolved` are two different questions and the census needs both.
    // A material can declare a `Color_N` that this cannot use -- every weight landing on
    // a layer that has no colour, or a mask saying the base layer is the whole surface
    // while the base declares no `Color_1`. Those are the ones that must still be counted
    // as a dropped tint, because they are exactly the case where the wall keeps the
    // shared tile's colour and the log would otherwise claim the gap was closed.
    for (int layer = 1; layer <= 4 && !out.authored; ++layer)
    {
        float colour[4] = {0.0f, 0.0f, 0.0f, 0.0f};
        if (!material.TextureOf("BCR_" + std::to_string(layer)).empty() &&
            material.Vec4Of("Color_" + std::to_string(layer), colour))
            out.authored = true;
    }
    if (total > 1e-4f)
    {
        for (int c = 0; c < 3; ++c)
            out.rgb[c] = blended[c] / total;
        out.resolved = true;
    }
    else
    {
        out.maskWeighted = false;
    }
    // RFG-199: the material's own `Color` and `Diffuse` multiply every layer (class properties of
    // all PBR materials, default 1). Everon's village window frames are a pale shared wood tile
    // (`BCR_1` ST_WoodPlain_Mid) under `Color_1 0.286` AND `Diffuse 0.223`
    // (win_mountain_wood_brown.emat) -- dark brown in Reforger, the bare pale tile here, because
    // only the per-layer Color_N was read. A material with neither layer tint still takes these.
    // POSEIDON_EMAT_DIFFUSE=0 leaves both out (the pre-199 tint).
    static const bool globalFactors = []
    {
        const char* v = std::getenv("POSEIDON_EMAT_DIFFUSE");
        return !(v != nullptr && v[0] == '0');
    }();
    if (globalFactors)
    {
        float factor[3] = {1.0f, 1.0f, 1.0f};
        bool any = false;
        for (const char* key : {"Color", "Diffuse"})
        {
            float v[4] = {0.0f, 0.0f, 0.0f, 0.0f};
            if (!material.Vec4Of(key, v))
                continue;
            for (int c = 0; c < 3; ++c)
                factor[c] *= std::max(v[c], 0.0f);
            any = true;
        }
        if (any && (factor[0] != 1.0f || factor[1] != 1.0f || factor[2] != 1.0f))
        {
            if (!out.resolved)
            {
                out.rgb[0] = out.rgb[1] = out.rgb[2] = 1.0f;
                out.resolved = true;
            }
            for (int c = 0; c < 3; ++c)
                out.rgb[c] *= factor[c];
        }
    }
    return out;
}

//! RFG-015: what the converter asks about a model's materials, answered from the
//! archives.
//!
//! The asset CLI answers these by BAKING -- it writes a `.paa` beside the converted
//! `.p3d` and names that. The native path writes nothing, so it names the `.edds`
//! inside the archive and lets the texture layer's mount fallback open it. Same
//! question, no file.
class MountMaterialSink : public Poseidon::Asset::Formats::Enfusion::XobMaterialSink
{
  public:
    explicit MountMaterialSink(const EnfusionMount& mount) : _mount(mount) {}

    //! RFG-039: hide a decal that brought no albedo -- see Resolve().
    bool HideFaces(const std::string& materialSource) const override
    {
        const Resolved& resolved = Resolve(materialSource);
        // A water-erase sheet is hidden whether or not it resolved a colour: unlike a
        // decal, it has no legitimate visible form at all.
        return resolved.waterErase || (resolved.decal && resolved.colour.empty());
    }

    //! RFG-126: `MatPBRDecal` faces are lifted off their wall; POSEIDON_DECAL_LIFT_CM sets it
    //! (0 = off). Enfusion projects these decals, so their mesh need not lie in front.
    float DecalLift(const std::string& materialSource) const override
    {
        static const float lift = []
        {
            const char* env = std::getenv("POSEIDON_DECAL_LIFT_CM");
            const float cm = env ? static_cast<float>(std::atof(env)) : 2.0f;
            return std::isfinite(cm) ? std::clamp(cm, 0.0f, 50.0f) * 0.01f : 0.0f;
        }();
        return lift > 0.0f && Resolve(materialSource).decal ? lift : 0.0f;
    }

    std::string TexturePath(const std::string& materialSource) const override
    {
        const Resolved& r = Resolve(materialSource);
        if (r.colour.empty())
            return r.colour;
        // RFG-023: name the coverage WITH the colour so the texture layer can make
        // them one image. A face that names only the colour can never be a cutout,
        // and Enfusion keeps the coverage in its own file.
        std::string name = r.opacity.empty() ? r.colour : "enfa|" + r.opacity + "|" + r.colour;
        if (r.opacity.empty() && r.constantAlpha >= 0.0f && r.colour.find('|') == std::string::npos)
        {
            char head[24];
            std::snprintf(head, sizeof(head), "enfk|%.3f|", r.constantAlpha);
            name = head + r.colour;
        }
        // RFG-070: and wrap the layer colour around whichever of the two that was. The
        // tint is OUTERMOST because the texture source strips it first and then reads the
        // rest exactly as it did before -- which is the only reason a tinted cutout is
        // still a cutout everywhere downstream.
        if (r.tinted && Poseidon::Enfusion::LayerTintEnabled())
            name = Poseidon::Enfusion::MakeLayerTintName(r.tint, name);
        return name;
    }

    //! RFG-019: the opacity map that belongs to a colour texture, or empty.
    //!
    //! Enfusion keeps a leaf's coverage in its OWN file -- `..._A.edds` beside the
    //! `_BCR` -- and the adapter's own census says so in as many words: "the alpha
    //! is in BCR alpha" is false, it lives in `OpacityMap`, 1,715 files, bound as
    //! coverage and never as a blend. Looked up by the colour path because that is
    //! what a built shape's texture is named after.
    std::string OpacityForColour(const std::string& colourPath) const
    {
        const auto hit = _byColour.find(colourPath);
        return hit == _byColour.end() ? std::string() : hit->second;
    }

  private:
    struct Resolved
    {
        std::string colour;
        std::string opacity;
        bool decal = false;
        bool waterErase = false;
        //! RFG-070: the layer colour this material wears its shared tile in, when it has
        //! one. Resolved once per `.emat` here rather than at every TexturePath call --
        //! it costs a `MaskMap` decode, and the cache below is what keeps that at one per
        //! material instead of one per section.
        bool tinted = false;
        float tint[3] = {0.0f, 0.0f, 0.0f};
        //! RFG-119: glass whose whole transparency is `AlphaMul` (>= 0 when it applies).
        float constantAlpha = -1.0f;
    };

    const Resolved& Resolve(const std::string& materialSource) const
    {
        const auto cached = _cache.find(materialSource);
        if (cached != _cache.end())
            return cached->second;
        Resolved out;
        ColourKind kind = ColourKind::None;
        Poseidon::Asset::Material::EmatMaterial material;
        if (LoadEmatFromMount(_mount, materialSource, material))
        {
            out.colour = ColourTextureOf(material, &kind);
            out.opacity = material.TextureOf("OpacityMap");
            out.decal = material.className == "MatPBRDecal";
            // RFG-119: 33 corpus materials blend (`BlendMode AlphaBlend`) with no OpacityMap --
            // window panes, scope lenses -- and their only opacity is `AlphaMul` over a BCR whose
            // alpha is roughness. Named `enfk|<AlphaMul>|<colour>` so the texture is that
            // constant coverage. Basic + Glass families only: decals, roads and Multi keep theirs.
            // POSEIDON_ENFUSION_GLASS_ALPHA=0 draws them opaque again.
            {
                static const bool glassAlpha = []
                {
                    const char* env = std::getenv("POSEIDON_ENFUSION_GLASS_ALPHA");
                    return !(env && env[0] == '0');
                }();
                float alphaMul = 1.0f;
                const auto* blend = material.Find("BlendMode");
                if (glassAlpha && out.opacity.empty() &&
                    (material.className == "MatPBRBasicGlass" || material.className == "MatPBRBasic") && blend &&
                    !blend->values.empty() && !blend->values[0].isNumber &&
                    Poseidon::Asset::Material::EmatMaterial::NameMatches(blend->values[0].text, "AlphaBlend") &&
                    material.FloatOf("AlphaMul", alphaMul) && std::isfinite(alphaMul) && alphaMul < 1.0f)
                    out.constantAlpha = std::clamp(alphaMul, 0.02f, 1.0f);
            }
            // RFG-061: the OTHER invisible family, missing here and present in the
            // converting exporter since MAT-050.
            //
            // A `*WaterErase*` material is Enfusion's water-suppression surface: a big
            // flat sheet whose only job is to stop water drawing under a pier or inside
            // a hull. It carries no albedo because it is never meant to be seen. Drawn
            // opaque in fallback grey it becomes exactly what shows up on Everon's
            // shoreline in both maps -- an enormous stretched sail of sand-coloured
            // nothing, hanging across the view.
            //
            // Matched on the material PATH as well as the class name, because the
            // exporter found both spellings in the corpus and matching only one leaves
            // half of them drawing.
            {
                const std::string lowerPath = LowerCopy(materialSource);
                const std::string lowerClass = LowerCopy(material.className);
                out.waterErase = lowerPath.find("watererase") != std::string::npos ||
                                 lowerClass.find("watererase") != std::string::npos;
            }
            if (out.colour.empty())
            {
                // A decal is an overlay on the surface underneath it, and nothing here
                // can composite one. Drawn as an ordinary face it is a white rectangle
                // stuck to a wall, so a decal with no albedo of its own is hidden --
                // absent is closer to right than white.
                //
                // RFG-125: except a decal that DOES have a shape -- an OpacityMap -- and a flat
                // `Color` to paint it with. That is a stencil (Graffiti_02: near-black spray
                // paint, no BCRMap), and its letters are the coverage. Named
                // `enfa|<coverage>|enfc|r,g,b`. POSEIDON_ENFUSION_PAINT_DECALS=0 hides it again.
                static const bool paintDecals = []
                {
                    const char* env = std::getenv("POSEIDON_ENFUSION_PAINT_DECALS");
                    return !(env && env[0] == '0');
                }();
                const bool stencil = out.decal && paintDecals && !out.opacity.empty();
                if (!out.decal || stencil)
                    out.colour = ColourConstantOf(material);
                if (!stencil || out.colour.empty())
                    out.opacity.clear();
                if (!out.colour.empty())
                    kind = ColourKind::Flat;
            }

            // RFG-066: the census, over DISTINCT materials -- this branch runs once per
            // `.emat`, on the cache miss, which is the denominator that means anything.
            // Counting per SECTION would weight a material by how often the world uses
            // it and answer a different question than "how many materials resolve".
            switch (kind)
            {
                case ColourKind::OwnMap: ++GColourCensus.ownMap; break;
                case ColourKind::Flat: ++GColourCensus.flat; break;
                case ColourKind::LayerTile:
                {
                    ++GColourCensus.layerTile;
                    // RFG-070: the tile is SHARED -- 436 distinct one-metre tiles serve all
                    // 2,889 structure materials that use one -- so what makes a given wall
                    // its own colour is the `Color_N` beside it. Resolved here, applied
                    // through the name in TexturePath, and counted three ways because
                    // "authored" and "applied" are different claims and the difference is
                    // the size of the remaining gap.
                    const LayerTint tint = ResolveLayerTint(_mount, material);
                    if (tint.authored)
                        ++GColourCensus.tintAuthored;
                    if (tint.resolved && Poseidon::Enfusion::LayerTintEnabled())
                    {
                        out.tinted = true;
                        for (int c = 0; c < 3; ++c)
                            out.tint[c] = tint.rgb[c];
                        ++GColourCensus.tintApplied;
                        if (tint.maskWeighted)
                            ++GColourCensus.tintMaskWeighted;
                    }
                    else if (tint.authored)
                    {
                        ++GColourCensus.tintDiscarded;
                        if (GColourCensus.firstTintDiscarded.empty())
                            GColourCensus.firstTintDiscarded = materialSource;
                    }
                    break;
                }
                case ColourKind::None:
                    ++GColourCensus.none;
                    if (GColourCensus.firstNone.empty())
                        GColourCensus.firstNone = materialSource;
                    break;
            }
        }
        else
        {
            ++GColourCensus.none;
            if (GColourCensus.firstNone.empty())
                GColourCensus.firstNone = materialSource;
        }
        // A flat `enfc|` colour (RFG-125 stencils) is not a file and is shared by many decals.
        if (!out.colour.empty() && !out.opacity.empty() && out.colour.rfind("enfc|", 0) != 0)
            _byColour.emplace(LowerCopy(out.colour), out.opacity);
        // RFG-038: name the materials that yield no colour texture at all. 71 sections
        // in one village bind nothing, and a section with no texture draws white --
        // which is what "many buildings are white and untextured" is made of.
        if (out.colour.empty())
        {
            static int reported = 0;
            if (reported < 25)
            {
                ++reported;
                std::string keys;
                for (const auto& property : material.properties)
                    keys += (keys.empty() ? "" : ",") + property.name;
                LOG_WARN(World, "Enfusion native load: NO COLOUR for '{}' (class '{}', texture keys: {})",
                         materialSource, material.className, keys.empty() ? "none" : keys);
            }
        }
        return _cache.emplace(materialSource, std::move(out)).first->second;
    }

  public:

    //! RFG-034: the `.emat` path, and it must NOT be empty.
    //!
    //! This returned nothing on the argument that naming a file which cannot be
    //! opened is worse than naming none. That argument expired when the mount
    //! fallback landed in `ReadEmatTextExact`: the file opens now.
    //!
    //! What the empty string cost, all from one cause. With no surface material the
    //! section's `alpha_ref` stays 0, and `veg_cutout` in both model shaders is
    //! `is_veg && alpha_ref > 0`. So every leaf card lost, at once: the two-sided
    //! normal flip (half of every card unlit -- "the trees look flat"), the crown
    //! normals, the leaf sub-surface term, the depth write, and its place in the
    //! retained GPU set. The blended route it fell back to is also the one that
    //! makes a card cast a full rectangular shadow or none.
    //!
    //! `EmatUsesLeafCards` keys on `MatPBRTreeCrown`/`Grass`/`OpacityMap`/`AlphaTest`,
    //! which is exactly what these materials declare.
    std::string MaterialField(const std::string& materialSource) const override
    {
        return _mount.Has(materialSource) ? materialSource : std::string();
    }

  private:
    const EnfusionMount& _mount;
    mutable std::unordered_map<std::string, Resolved> _cache;
    mutable std::unordered_map<std::string, std::string> _byColour;
};

Ref<Texture> ResolveSurfaceTexture(const EnfusionMount& mount, const std::string& ematPath, std::string& why)
{
    namespace Mat = Poseidon::Asset::Material;

    std::vector<uint8_t> bytes;
    if (!mount.Read(ematPath, bytes))
    {
        why = "no such entry";
        return {};
    }
    Mat::EmatMaterial material =
        Mat::ParseEmat(std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()));
    if (!material.valid())
    {
        why = material.error;
        return {};
    }
    Mat::ResolveEmatInheritance(material,
                                [&mount](const std::string& parentPath, std::string& text)
                                {
                                    std::vector<uint8_t> parentBytes;
                                    if (!mount.Read(parentPath, parentBytes))
                                        return false;
                                    text.assign(reinterpret_cast<const char*>(parentBytes.data()), parentBytes.size());
                                    return true;
                                });

    std::string texturePath = ColourTextureOf(material);
    if (texturePath.empty())
    {
        // A colour-only material. The engine already has a mechanism for exactly this
        // and it is a name, not a new code path.
        float colour[4] = {0.5f, 0.5f, 0.5f, 1.0f};
        if (material.Vec4Of("Color", colour))
        {
            char name[96];
            std::snprintf(name, sizeof(name), "#(argb,8,8,3)color(%.3f,%.3f,%.3f,1,CO)", colour[0], colour[1],
                          colour[2]);
            why = "flat colour";
            return Poseidon::GlobLoadTexture(RStringB(name));
        }
        why = "no BCRMap/AlbedoMap/BCR_1 and no Color";
        return {};
    }

    std::vector<uint8_t> imageBytes;
    if (!mount.Read(texturePath, imageBytes))
    {
        why = "texture '" + texturePath + "' not in the archives";
        return {};
    }
    if (!Poseidon::IsEddsBuffer(imageBytes.data(), imageBytes.size()))
    {
        why = "'" + texturePath + "' is not an .edds";
        return {};
    }
    const Poseidon::EddsImage edds = Poseidon::ReadEddsBuffer(imageBytes.data(), imageBytes.size());
    if (!edds.valid() || edds.mipmaps.empty())
    {
        why = edds.error.empty() ? std::string("no mip levels") : edds.error;
        return {};
    }
    // The largest level at or below 256 px, so a ground layer costs a quarter of a
    // megabyte rather than sixteen.
    size_t level = 0;
    for (size_t i = 0; i < edds.mipmaps.size(); ++i)
    {
        level = i;
        if (edds.mipmaps[i].width <= 256 && edds.mipmaps[i].height <= 256)
            break;
    }
    const auto& mip = edds.mipmaps[level];
    if (mip.width <= 0 || mip.height <= 0 || mip.data.empty())
    {
        why = "empty mip";
        return {};
    }
    std::vector<uint8_t> rgba(static_cast<size_t>(mip.width) * static_cast<size_t>(mip.height) * 4);
    if (!Poseidon::ConvertPixels(mip.data.data(), rgba.data(), mip.width, mip.height, edds.format,
                                 Poseidon::PixelFormat::RGBA8888))
    {
        why = "cannot convert the pixel format";
        return {};
    }
    if (edds.format == Poseidon::PixelFormat::ARGB8888)
    {
        // The reader hands ARGB8888 back as B,G,R,A and the swap is the caller's, the
        // same way Image::FromFile does it. Getting this wrong is a blue island.
        for (size_t i = 0; i + 2 < rgba.size(); i += 4)
            std::swap(rgba[i], rgba[i + 2]);
    }

    AbstractTextBank* bank = Poseidon::GEngine != nullptr ? Poseidon::GEngine->TextBank() : nullptr;
    if (bank == nullptr)
    {
        why = "no texture bank";
        return {};
    }
    Ref<Texture> texture =
        bank->CreateDynamic(mip.width, mip.height, rgba.data(), static_cast<uint32_t>(rgba.size()), false);
    if (!texture)
    {
        why = "CreateDynamic refused";
        return {};
    }
    return texture;
}

/// The assembled Enfusion heightfield, still in raw units.
struct EnfusionTerrain
{
    TerrainDescriptor descriptor;
    std::vector<uint16_t> heights;
    uint32_t tileEdge = 0;
    uint32_t tilesX = 0;
    //! `<dir>/.Data/<name>_` -- the per-tile pages (`_supertexture.edds` and friends) share it
    std::string tilePrefix;
    size_t tilesFound = 0;
    size_t tilesFailed = 0;
    /// RFG-006: which authored surface covers each square metre, from the tiles' TMAT
    /// chunks. One byte per metre over the whole world, so 12.8 km costs 164 MB while
    /// it is being read and is thrown away as soon as the land grid has been filled.
    std::vector<uint8_t> materials;
    uint32_t materialEdge = 0;
    size_t subCells = 0;
    size_t subCellsFailed = 0;
    std::string materialError;
    std::string error;
};

EnfusionTerrain AssembleTerrain(const std::string& addonsDir)
{
    EnfusionTerrain out;

    // RFG-007: the archives are opened once into the process-wide mount and kept, so
    // the surface and model steps that come after this do not reopen sixteen files.
    EnfusionMount& mount = EnfusionMount::Instance();
    if (!mount.IsOpen() || mount.Root() != addonsDir)
    {
        if (!mount.Open(addonsDir))
        {
            out.error = "no readable .pak archives under '" + addonsDir + "'";
            return out;
        }
    }

    // A world's data is not guaranteed to sit in one archive; the mount indexes all
    // of them together, so this is one lookup over the whole install.
    const std::string needle = LowerCopy(WantedWorld());
    std::string descriptorPath;
    std::map<uint32_t, std::string> tiles;
    for (const std::string& path : mount.FindAll(needle))
    {
        if (path.size() > 5 && path.compare(path.size() - 5, 5, ".terr") == 0)
        {
            descriptorPath = path;
        }
        else if (path.size() > 6 && path.compare(path.size() - 6, 6, ".ttile") == 0)
        {
            // `<name>_<index>.ttile`; the index is row-major over the tile grid.
            const size_t underscore = path.rfind('_');
            if (underscore == std::string::npos)
                continue;
            const std::string digits = path.substr(underscore + 1, path.size() - underscore - 7);
            if (digits.empty() ||
                !std::all_of(digits.begin(), digits.end(), [](unsigned char c) { return std::isdigit(c) != 0; }))
                continue;
            tiles[static_cast<uint32_t>(std::stoul(digits))] = path;
            if (out.tilePrefix.empty())
                out.tilePrefix = path.substr(0, underscore + 1);
        }
    }

    if (descriptorPath.empty())
    {
        out.error = "no .terr descriptor matching '" + std::string(WantedWorld()) + "'";
        return out;
    }
    std::vector<uint8_t> bytes;
    if (!mount.Read(descriptorPath, bytes))
    {
        out.error = "cannot read '" + descriptorPath + "'";
        return out;
    }
    out.descriptor = ReadTerrainDescriptor(bytes.data(), bytes.size());
    if (!out.descriptor.valid())
    {
        out.error = out.descriptor.error;
        return out;
    }
    out.tilesFound = tiles.size();
    if (tiles.empty())
    {
        out.error = "no .ttile files matching '" + std::string(WantedWorld()) + "'";
        return out;
    }

    const uint32_t gridW = out.descriptor.gridWidth;
    const uint32_t gridH = out.descriptor.gridHeight;
    out.heights.assign(static_cast<size_t>(gridW) * gridH, 0);

    // The tile edge comes from the tiles themselves: the descriptor does not carry it
    // and it is not constant across the corpus.
    uint32_t tilesX = 0;
    // (PERF, 2026-10-14) Archive read + zlib + tile parse run on the task pool, a batch at a
    // time (bounded memory); everything below stays serial in index order, so the result is
    // the one the plain loop produced.
    struct LoadedTile
    {
        bool read = false;
        std::vector<uint8_t> bytes;
        TerrainTile tile;
    };
    const std::vector<std::pair<uint32_t, std::string>> tileList(tiles.begin(), tiles.end());
    Poseidon::TaskPool* tilePool = Poseidon::GetGlobalTaskPool();
    constexpr size_t kTileBatch = 256;
    std::vector<LoadedTile> batch;
    const auto loadBatch = [&](size_t first)
    {
        const size_t count = std::min(kTileBatch, tileList.size() - first);
        batch.clear();
        batch.resize(count);
        const auto loadTile = [&](size_t i)
        {
            LoadedTile& loaded = batch[i];
            loaded.read = mount.Read(tileList[first + i].second, loaded.bytes);
            if (loaded.read)
                loaded.tile = ReadTerrainTile(loaded.bytes.data(), loaded.bytes.size());
        };
        if (tilePool != nullptr && count > 1)
            tilePool->ParallelFor(static_cast<uint32_t>(count),
                                  [&](uint32_t start, uint32_t end)
                                  {
                                      for (uint32_t i = start; i < end; ++i)
                                          loadTile(i);
                                  });
        else
            for (size_t i = 0; i < count; ++i)
                loadTile(i);
    };
    for (size_t tileAt = 0; tileAt < tileList.size(); ++tileAt)
    {
        if (tileAt % kTileBatch == 0)
            loadBatch(tileAt);
        const uint32_t index = tileList[tileAt].first;
        const LoadedTile& loaded = batch[tileAt % kTileBatch];
        const std::vector<uint8_t>& tileBytes = loaded.bytes;
        if (!loaded.read)
        {
            out.tilesFailed++;
            continue;
        }
        const TerrainTile& tile = loaded.tile;
        if (!tile.valid() || tile.samples == 0)
        {
            out.tilesFailed++;
            continue;
        }
        if (out.tileEdge == 0)
        {
            out.tileEdge = tile.samples - 1;
            tilesX = (gridW - 1) / out.tileEdge;
            out.tilesX = tilesX;
            if (out.descriptor.subPerTileEdge > 0)
            {
                out.materialEdge = tilesX * out.descriptor.subPerTileEdge * Tmat::kMaskEdge;
                // 0xFF means "nothing said", which is distinguishable from material 0.
                out.materials.assign(static_cast<size_t>(out.materialEdge) * out.materialEdge, 0xFF);
            }
        }
        if (tilesX == 0)
            continue;
        const uint32_t originX = (index % tilesX) * out.tileEdge;
        const uint32_t originZ = (index / tilesX) * out.tileEdge;
        for (uint32_t z = 0; z < tile.samples; ++z)
        {
            const uint32_t worldZ = originZ + z;
            if (worldZ >= gridH)
                break;
            for (uint32_t x = 0; x < tile.samples; ++x)
            {
                const uint32_t worldX = originX + x;
                if (worldX >= gridW)
                    break;
                out.heights[static_cast<size_t>(worldZ) * gridW + worldX] = tile.At(x, z);
            }
        }

        // The surfaces ride in the same tile bytes that are already decompressed and
        // in hand; re-reading 2,500 tiles for a chunk we hold would be pure cost.
        if (out.materials.empty())
            continue;
        const IffFile tileIff = ReadIff(tileBytes.data(), tileBytes.size());
        const IffChunk* tmat = tileIff.valid() ? tileIff.Find(FourCC("TMAT")) : nullptr;
        if (tmat == nullptr)
            continue;
        std::vector<Tmat::SubCell> cells;
        std::string tmatError;
        if (!Tmat::ReadSubCells(tileBytes.data() + tmat->offset, tmat->size, cells, tmatError))
        {
            if (out.materialError.empty())
                out.materialError = tmatError;
            continue;
        }
        std::array<uint8_t, Tmat::kMaskEdge * Tmat::kMaskEdge> mask{};
        for (const Tmat::SubCell& cell : cells)
        {
            ++out.subCells;
            const size_t baseZ = static_cast<size_t>(cell.subY) * Tmat::kMaskEdge;
            const size_t baseX = static_cast<size_t>(cell.subX) * Tmat::kMaskEdge;
            if (baseZ + Tmat::kMaskEdge > out.materialEdge || baseX + Tmat::kMaskEdge > out.materialEdge)
            {
                ++out.subCellsFailed;
                continue;
            }
            if (cell.blendSize == 0)
            {
                // A single-material sub-cell carries no payload at all.
                mask.fill(0);
            }
            else if (!Tmat::DecodeBlend(cell.blend, cell.blendSize, cell.palette.size(), mask.data(), tmatError))
            {
                ++out.subCellsFailed;
                if (out.materialError.empty())
                    out.materialError = tmatError;
                mask.fill(0);
            }
            // The palette is the trap the decoder's own comment names: it is sorted
            // ascending by material index, so entry 0 is the lowest index present and
            // NOT the base layer.
            for (int mz = 0; mz < Tmat::kMaskEdge; ++mz)
                for (int mx = 0; mx < Tmat::kMaskEdge; ++mx)
                {
                    const uint8_t entry = mask[static_cast<size_t>(mz) * Tmat::kMaskEdge + mx];
                    if (entry < cell.palette.size())
                        out.materials[(baseZ + mz) * out.materialEdge + baseX + mx] =
                            static_cast<uint8_t>(cell.palette[entry]);
                }
        }
    }
    return out;
}

/// RFG-011: what the world places, resolved to meshes.
///
/// A placement names a prefab by GUID. Turning that into a drawable mesh is three
/// lookups, and each one has a trap the corpus taught somebody the hard way:
///
///   1. GUID -> `.et` path, from `resourceDatabase.rdb`. Those files sit LOOSE
///      beside the archives, not inside them. The tool also has a text-scan tier
///      that walks 57,000 pak entries to recover the same map; it is slower AND
///      incomplete -- it misses 562 Everon prefabs carrying 13,449 placements,
///      including the church that made a town churchless. Read the `.rdb`.
///   2. `.et` -> `.xob`, following inheritance (PrefabResolve.hpp).
///   3. Y is absolute or terrain-relative depending on a flag, and reading every Y
///      as absolute buries Everon's houses a median 29 m underground.
struct PlacementSummary
{
    size_t placements = 0;
    size_t withGuid = 0;
    size_t guidResolved = 0;
    size_t meshResolved = 0;
    size_t distinctMeshes = 0;
    size_t terrainRelative = 0;
    size_t yRuleToRelative = 0; //!< RFG-130: placements the authored RELATIVE_Y flag moved to relative
    size_t yRuleToAbsolute = 0; //!< ...and to absolute
    size_t yRuleUnknown = 0;    //!< ...and whose prefab chain declares no Flags (heuristic kept)
    size_t rivers = 0;          //!< RFG-134: SplineShapeEntity carriers with a RiverEntity
    size_t lakes = 0;           //!< RFG-163: PolylineShapeEntity carriers with a LakeGeneratorEntity
    size_t decals = 0;          //!< RFG-194: DecalEntity placements drawn as terrain strips
    // RFG-064, the attachment side. Counted separately from the mesh totals above
    // because "the houses are missing" and "the houses have no doors" are different
    // failures and the placement histogram cannot tell them apart.
    size_t slotPrefabs = 0;    //!< distinct prefabs whose .et chain declared slots
    size_t slotBones = 0;      //!< socket bones that matched a slot rule
    size_t slotUnresolved = 0; //!< of those, bones whose part prefab gave no .xob
    size_t slotRemapped = 0;   //!< RFG-128: distinct parts re-materialled by their parent's block
    size_t slotBuildings = 0;  //!< PLACEMENTS that carry at least one attachment
    size_t childPrefabs = 0;   //!< RFG-120: distinct prefabs whose transform children became parts
    size_t childParts = 0;     //!< RFG-120: those parts, per distinct prefab (furniture, props)
    size_t doorLeaves = 0;     //!< RFG-157: door leaves found, per distinct building prefab
    size_t doorMembers = 0;    //!< RFG-157: parts riding on them (glass, handles)
    size_t doorSkipped = 0;    //!< RFG-157: DoorComponents that do not turn as a whole entity
    size_t glassPanes = 0;     //!< RFG-158: destructible panes with a broken-phase model (per prefab)
    size_t glassNoPhase = 0;   //!< RFG-158: destructible panes naming no broken-phase model
    std::string slotFailure;
    std::string firstFailure;
    std::string error;
};

/// Every `resourceDatabase.rdb` beside the archives, merged.
bool LoadResourceDatabases(const std::string& addonsDir, std::unordered_map<std::string, std::string>& byGuid,
                           std::string& error)
{
    namespace Enf = Poseidon::Asset::Formats::Enfusion;
    std::error_code ec;
    size_t files = 0;
    for (std::filesystem::recursive_directory_iterator it(addonsDir, ec), end; it != end && !ec; it.increment(ec))
    {
        if (!it->is_regular_file(ec))
            continue;
        if (LowerCopy(it->path().filename().string()) != "resourcedatabase.rdb")
            continue;
        std::ifstream file(it->path(), std::ios::binary | std::ios::ate);
        if (!file)
            continue;
        // One sized read: the stream-iterator copy this replaces went through the stream a
        // byte at a time, and Reforger's databases are megabytes.
        std::vector<uint8_t> bytes(static_cast<size_t>(std::max<std::streamoff>(file.tellg(), 0)));
        file.seekg(0);
        if (!bytes.empty() &&
            !file.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size())))
            bytes.resize(static_cast<size_t>(std::max<std::streamsize>(file.gcount(), 0)));
        const Enf::ResourceDatabase db = Enf::ReadResourceDatabase(bytes.data(), bytes.size());
        // Refused WHOLE rather than partially: a walk that stopped early yields
        // plausible paths for the wrong GUIDs, which is worse than none.
        if (!db.closes())
        {
            error = it->path().string() + ": " + (db.error.empty() ? "does not close" : db.error);
            return false;
        }
        for (const auto& [guid, path] : db.byGuid)
            byGuid.emplace(guid, path);
        ++files;
    }
    if (files == 0)
    {
        error = "no resourceDatabase.rdb beside the archives";
        return false;
    }
    return true;
}

//! RFG-064: one part hung off a named bone of its building's mesh.
//!
//! Everon's houses had holes where their doors, gates and windows belong because
//! `ResolvePrefabModel` returns exactly one `.xob` per prefab and Enfusion keeps the
//! openings as SEPARATE prefabs bound to socket bones of the shell. The bone gives
//! the transform and the prefab gives the mesh; the pair is what this record is.
//!
//! Already FLATTENED into the shell's model space: a door set is a frame with its
//! own `socket_door_left` carrying the leaf, so the tree is two or three deep and
//! composing it once per prefab beats composing it once per placement.
struct MeshAttachment
{
    Vector3 offset;    //!< in the shell's model space
    Matrix3 basis;     //!< part model space -> shell model space
    uint32_t mesh = 0; //!< index into the ATTACHMENT mesh list
    //! RFG-157: a door leaf (DoorComponent, WholeEntity): its AngleRange, degrees; 0 = no door.
    float doorAngle = 0.0f;
    float doorAction[3] = {1.2f, 1.1f, 0.0f}; //!< the door's action point, leaf space
    float doorRadius = 0.65f;
    //! RFG-157: index in the set's parts of the door leaf this part rides on (its glass, its
    //! handle), or -1.
    int32_t doorLeaf = -1;
    //! RFG-158: a destructible pane: the attachment mesh of its broken phase, or none.
    uint32_t glassBroken = 0xffffffffu;
};

//! Everything one building prefab hangs on itself. Keyed per prefab, not per mesh:
//! two prefabs can share a shell `.xob` and dress it differently.
struct AttachSet
{
    std::vector<MeshAttachment> parts;
};

constexpr uint32_t kNoAttachSet = 0xffffffffu;

//! A socket bone's rotation, in the convention the rest of this loader already uses.
//!
//! The `.xob` stores a quaternion and the engine's `MRotationY` is the TRANSPOSE of
//! the textbook quaternion matrix, so one of the two readings is 180 degrees wrong on
//! every wall and the difference is not visible on a symmetric door frame. Measured
//! rather than picked: `FarmHouse_E_1L01_Base.et` places three curtain props by
//! explicit `angles` next to the sockets of the windows they hang in -- the curtain
//! in the +X wall carries `angles 0 -90 0` and the sockets in that same wall carry
//! `(0, -0.707, 0, 0.707)`, while the curtains in the -Z wall carry `angles 0 0 0`
//! against an identity socket quaternion. So a socket quaternion of yaw theta is the
//! same rotation the loader already feeds `AddObject` as theta degrees, and since
//! `AddObject` builds it with `Matrix4(MRotationY, ...)` the matching quaternion
//! matrix is the textbook one CONJUGATED.
inline Matrix3 BoneBasis(const float q[4])
{
    const float norm = q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3];
    if (!(norm > 1e-6f))
        return Matrix3(1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f);
    const float s = 2.0f / norm;
    // Conjugated: the vector part is negated on the way in, which is exactly the
    // transpose of the textbook matrix and costs nothing to write out directly.
    // RFG-068: no longer conjugated. This negation existed only to cancel the mirrored
    // yaw that AddObject was applying; with the sign fixed at the placement it would
    // mirror the sockets instead. The curtain-prop evidence in the comment above --
    // `angles 0 -90 0` beside a socket quaternion of (0, -0.707, 0, 0.707) -- matches
    // WITHOUT the conjugation, which is what says the two changes belong together.
    const float x = q[0], y = q[1], z = q[2], w = q[3];
    return Matrix3(1.0f - s * (y * y + z * z), s * (x * y - z * w), s * (x * z + y * w), s * (x * y + z * w),
                   1.0f - s * (x * x + z * z), s * (y * z - x * w), s * (x * z - y * w), s * (y * z + x * w),
                   1.0f - s * (x * x + y * y));
}


//! One placement, resolved: where it goes and which `.xob` draws it.
struct ResolvedPlacement
{
    float position[3] = {0.0f, 0.0f, 0.0f};
    float yawDeg = 0.0f;
    //! RFG-028: the placement's own scale, already folded through the parent chain
    //! by the EBIN reader. Dropping it silently was drawing every scaled instance at
    //! its prefab's full size -- Everon's scales run 0.7 to 1.0, so a stand of trees
    //! came out up to 43% too large with nothing in the manifest to show for it.
    float scale = 1.0f;
    //! RFG-058: pitch and roll, in degrees. Kept because 65% of Everon uses them.
    float pitchDeg = 0.0f;
    float rollDeg = 0.0f;
    bool terrainRelative = false;
    bool hasFlags = false;   //!< RFG-130 census: the entity carried its own `Flags`
    uint16_t classIndex = 0; //!< RFG-130 census: index into the census class names
    //! RFG-114: the prefab says `placement slopelandcontact` and the file stores no tilt: the
    //! object leans to the terrain at load, as Enfusion does (see SlopeAlignedOrientation).
    bool slopeAlign = false;
    uint32_t mesh = 0; //!< index into the mesh list
    uint32_t attachSet = kNoAttachSet; //!< RFG-064: index into the attachment sets, or none
};

//! RFG-130: the Y-rule census (POSEIDON_Y_CENSUS=1). Entity class names, interned.
std::vector<std::string>& YCensusClasses()
{
    static std::vector<std::string> names{"?"};
    return names;
}

uint16_t YCensusClassIndex(const std::string& className)
{
    static const bool on = []
    {
        const char* env = std::getenv("POSEIDON_Y_CENSUS");
        return env && env[0] == '1';
    }();
    if (!on)
        return 0;
    auto& names = YCensusClasses();
    for (size_t i = 0; i < names.size(); ++i)
        if (names[i] == className)
            return static_cast<uint16_t>(i);
    if (names.size() >= 0xFFFF)
        return 0;
    names.push_back(className);
    return static_cast<uint16_t>(names.size() - 1);
}

//! RFG-027: one road, ready to become a strip of geometry.
struct ResolvedRoad
{
    float origin[3] = {0.0f, 0.0f, 0.0f}; //!< the entity's own `coords`
    std::vector<float> points;            //!< x,y,z triples, local to `origin`
    float yawDeg = 0.0f;                  //!< the entity's own yaw, parent yaw folded in
    float width = 0.0f;                   //!< metres, 0 when the road left it default
    std::string texture;                  //!< colour `.edds`, empty when unresolved
    std::string material;                 //!< the `.emat` the texture came from
    //! From the road's MatPBRRoad: the coverage map that cuts the strip into its tracks (the
    //! ground shows between and beside them), the `Color` multiplier over the dark base
    //! texture, how many side-by-side variants the textures hold (`NumVersions`, U slices) and
    //! the length tiling (`GlobalMapsUVTransform TilingV`, repeats per width). Empty / 1 / 0
    //! when the material does not say.
    std::string opacity;
    float tint[3] = {1.0f, 1.0f, 1.0f};
    bool tinted = false;
    int versions = 1;
    float tilingV = 0.0f;
    //! RFG-134: a river ribbon. Its surface follows the spline's own height (plus the
    //! generator's SplineOffsetUp) instead of being draped, and its width can vary per point.
    bool river = false;
    std::vector<float> pointWidths; //!< aligned with `points`; <= 0 = `width`
    //! RFG-162: the river's `ReverseFlow`, and its MatRiver look for the water renderer: Color
    //! r, g, b, HalfLightDistance, FlowSpeed, Fresnel, SunPower, SunInfluence, WetFloor,
    //! WaterVisibility (RFG-190) -- RiverSurface_01's values when the material does not say.
    bool reverseFlow = false;
    float riverLook[10] = {0.035f, 0.04f, 0.019f, 30.0f, 0.2f, 0.02f, 1024.0f, 0.025f, 0.3f, 1.0f};
    //! RFG-163: a pond -- `points` is its shore polygon, `river` is false. Only ever drawn as
    //! water (never as a ribbon); its level is its lowest shore point.
    bool lake = false;
    //! RFG-194: a DecalEntity drawn as a two-point strip on the terrain (TerrainOnly decals):
    //! lifted `liftM` off the ground so it lies over the road it marks, and it never clears grass.
    bool decal = false;
    float liftM = 0.0f;
};

//! The parts of a road's `.emat` its strip is built from (see ResolvedRoad).
struct RoadLook
{
    std::string texture, material, opacity;
    float tint[3] = {1.0f, 1.0f, 1.0f};
    bool tinted = false;
    int versions = 1;
    float tilingV = 0.0f;
};

namespace Enf = Poseidon::Asset::Formats::Enfusion;

/// RFG-064: the caches one attachment walk needs, kept for the whole world load.
///
/// All three are keyed on a path rather than a placement because the work is per
/// ASSET: Everon places one farmhouse prefab thousands of times, and reading its
/// shell `.xob` -- a multi-megabyte zlib decompress -- once per placement would cost
/// more than the rest of the world load put together.
//! What the placement pass asks of each prefab, answered on the task pool before it runs.
//!
//! The serial pass keeps the order every mesh, part and counter is indexed and counted in, so
//! it stays serial; what it waited on was the chain walks (each a few archive reads and an
//! `.et` parse per question, ~4,000 prefabs on Everon). These are pure functions of the mount,
//! so a lookup here returns exactly what the pass would have computed; a path that is not here
//! is computed in place as before. POSEIDON_PREFAB_PREPASS=0 skips it.
struct PrefabPrepass
{
    struct Answers
    {
        Enf::PrefabResolution model;
        Enf::PrefabSlots slots;
        std::vector<Enf::PrefabChild> children;
        bool topLevel = false; //!< `placement` and `flags` are filled only for placed prefabs
        std::string placement;
        Enf::PrefabEntityFlags flags;
        Enf::PrefabDoor door; //!< RFG-157
        Enf::PrefabGlass glass; //!< RFG-158
    };
    struct Bones
    {
        bool read = false;
        Enf::XobHeader header;
    };
    //! Keyed by the exact `.et` path the pass passes (a GUID's path, a slot's or child's prefab).
    std::unordered_map<std::string, Answers> byPath;
    //! Keyed by the `.xob` (a mesh key's model, remap stripped), for prefabs that declare slots.
    std::unordered_map<std::string, Bones> bonesByXob;

    const Answers* Find(const std::string& path) const
    {
        const auto hit = byPath.find(path);
        return hit == byPath.end() ? nullptr : &hit->second;
    }
    const Bones* FindBones(const std::string& xob) const
    {
        const auto hit = bonesByXob.find(xob);
        return hit == bonesByXob.end() ? nullptr : &hit->second;
    }
};

struct AttachWorkspace
{
    const EnfusionMount* mount = nullptr;
    const PrefabPrepass* prepass = nullptr;
    std::unordered_map<std::string, std::string> partToMesh;              //!< `.et` (lower) -> `.xob`
    std::unordered_map<std::string, std::vector<Enf::XobBone>> meshBones; //!< `.xob` -> its bones
    std::unordered_map<std::string, uint32_t> index;                      //!< `.xob` -> attachment mesh slot
    std::vector<size_t> counts;                                           //!< placements per attachment mesh
    //! RFG-120: `.et` (lower) -> its transform-placed children (ResolvePrefabChildren).
    std::unordered_map<std::string, std::vector<Poseidon::Asset::Formats::Enfusion::PrefabChild>> children;
};

const std::vector<Enf::XobBone>& BonesOf(AttachWorkspace& ws, const std::string& xobPath, PlacementSummary& summary)
{
    const auto hit = ws.meshBones.find(xobPath);
    if (hit != ws.meshBones.end())
        return hit->second;
    std::vector<Enf::XobBone> bones;
    const std::string xob = Enf::SplitRemappedMeshKey(xobPath); // RFG-121: bones are the model's
    const auto apply = [&](const Enf::XobHeader& header)
    {
        if (header.valid())
            bones = header.bones;
        else if (summary.slotFailure.empty())
            summary.slotFailure = xobPath + ": " + header.error;
    };
    if (const PrefabPrepass::Bones* pre = ws.prepass ? ws.prepass->FindBones(xob) : nullptr)
    {
        if (pre->read)
            apply(pre->header);
    }
    else
    {
        std::vector<uint8_t> blob;
        if (ws.mount->Read(xob, blob))
            apply(Enf::ReadXobHeader(blob.data(), blob.size()));
    }
    return ws.meshBones.emplace(xobPath, std::move(bones)).first->second;
}

Enf::PrefabResolution PrefabModelOf(const AttachWorkspace& ws, const std::string& etPath)
{
    if (const PrefabPrepass::Answers* pre = ws.prepass ? ws.prepass->Find(etPath) : nullptr)
        return pre->model;
    return Enf::ResolvePrefabModel(*ws.mount, etPath);
}

Enf::PrefabSlots PrefabSlotsOf(const AttachWorkspace& ws, const std::string& etPath)
{
    if (const PrefabPrepass::Answers* pre = ws.prepass ? ws.prepass->Find(etPath) : nullptr)
        return pre->slots;
    return Enf::ResolvePrefabSlots(*ws.mount, etPath);
}

Enf::PrefabDoor PrefabDoorOf(const AttachWorkspace& ws, const std::string& etPath)
{
    if (!Poseidon::EnfusionDoorRegistry::Enabled())
        return {};
    if (const PrefabPrepass::Answers* pre = ws.prepass ? ws.prepass->Find(etPath) : nullptr)
        return pre->door;
    return Enf::ResolvePrefabDoor(*ws.mount, etPath);
}

Enf::PrefabGlass PrefabGlassOf(const AttachWorkspace& ws, const std::string& etPath)
{
    if (!Poseidon::EnfusionGlassRegistry::Enabled())
        return {};
    if (const PrefabPrepass::Answers* pre = ws.prepass ? ws.prepass->Find(etPath) : nullptr)
        return pre->glass;
    return Enf::ResolvePrefabGlass(*ws.mount, etPath);
}

std::vector<Enf::PrefabChild> PrefabChildrenOf(const AttachWorkspace& ws, const std::string& etPath)
{
    if (const PrefabPrepass::Answers* pre = ws.prepass ? ws.prepass->Find(etPath) : nullptr)
        return pre->children;
    return Enf::ResolvePrefabChildren(*ws.mount, etPath);
}

//! Fills `out` for the placed prefabs `topPaths` and, round by round, every slot part and
//! transform child they lead to -- the same paths the serial pass will ask about.
void BuildPrefabPrepass(const EnfusionMount& mount, const std::vector<std::string>& topPaths, bool wantPlacement,
                        bool wantFlags, PrefabPrepass& out)
{
    Poseidon::TaskPool* pool = Poseidon::GetGlobalTaskPool();
    const auto parallel = [pool](size_t count, const std::function<void(size_t)>& work)
    {
        if (pool != nullptr && count > 1)
            pool->ParallelFor(static_cast<uint32_t>(count),
                              [&](uint32_t start, uint32_t end)
                              {
                                  for (uint32_t i = start; i < end; ++i)
                                      work(i);
                              });
        else
            for (size_t i = 0; i < count; ++i)
                work(i);
    };
    std::vector<std::string> round = topPaths;
    std::unordered_set<std::string> seen(round.begin(), round.end());
    // Building -> set -> leaf for slots, four levels for children: six rounds cover both.
    for (int level = 0; level < 6 && !round.empty(); ++level)
    {
        std::vector<PrefabPrepass::Answers> answers(round.size());
        std::vector<uint8_t> ok(round.size(), 0);
        parallel(round.size(),
                 [&](size_t i)
                 {
                     try
                     {
                         PrefabPrepass::Answers& a = answers[i];
                         a.model = Enf::ResolvePrefabModel(mount, round[i]);
                         a.slots = Enf::ResolvePrefabSlots(mount, round[i]);
                         a.children = Enf::ResolvePrefabChildren(mount, round[i]);
                         if (Poseidon::EnfusionDoorRegistry::Enabled())
                             a.door = Enf::ResolvePrefabDoor(mount, round[i]);
                         if (Poseidon::EnfusionGlassRegistry::Enabled())
                             a.glass = Enf::ResolvePrefabGlass(mount, round[i]);
                         if (level == 0)
                         {
                             a.topLevel = true;
                             if (wantPlacement)
                                 a.placement = Enf::ResolvePrefabPlacement(mount, round[i]);
                             if (wantFlags)
                                 a.flags = Enf::ResolvePrefabEntityFlags(mount, round[i]);
                         }
                         ok[i] = 1;
                     }
                     catch (...)
                     {
                         // Left out: the serial pass computes it in place.
                     }
                 });
        std::vector<std::string> next;
        const auto follow = [&](const std::string& path)
        {
            if (!path.empty() && seen.insert(path).second)
                next.push_back(path);
        };
        for (size_t i = 0; i < round.size(); ++i)
        {
            if (!ok[i])
                continue;
            for (const Enf::PrefabSlot& slot : answers[i].slots.exact)
                follow(slot.prefab);
            for (const Enf::PrefabSlot& slot : answers[i].slots.prefixes)
                follow(slot.prefab);
            for (const Enf::PrefabChild& child : answers[i].children)
                follow(child.prefab);
            out.byPath.emplace(round[i], std::move(answers[i]));
        }
        round = std::move(next);
    }

    std::vector<std::string> xobs;
    {
        std::unordered_set<std::string> distinct;
        for (const auto& [path, a] : out.byPath)
            if (!a.slots.empty() && !a.model.xobPath.empty() && distinct.insert(a.model.xobPath).second)
                xobs.push_back(a.model.xobPath);
    }
    std::vector<PrefabPrepass::Bones> bones(xobs.size());
    std::vector<uint8_t> ok(xobs.size(), 0);
    parallel(xobs.size(),
             [&](size_t i)
             {
                 try
                 {
                     std::vector<uint8_t> blob;
                     bones[i].read = mount.Read(xobs[i], blob);
                     if (bones[i].read)
                         bones[i].header = Enf::ReadXobHeader(blob.data(), blob.size());
                     ok[i] = 1;
                 }
                 catch (...)
                 {
                 }
             });
    for (size_t i = 0; i < xobs.size(); ++i)
        if (ok[i])
            out.bonesByXob.emplace(xobs[i], std::move(bones[i]));
}

/// Every part a prefab hangs on its shell, flattened into the shell's model space.
///
/// Recursive because the tree is: `FarmHouse_E_1L01_Base.et` binds
/// `DoorSet_Village_E_01_L_EXT_ST_M1.et` to `socket_door_ext_left_01`, and that door
/// SET is itself a frame mesh with a `socket_door_LEFT` bone carrying the leaf. Stop
/// at the frame and every doorway has a frame and no door in it -- which looks like
/// the hole this whole change is here to close.
void CollectAttachments(AttachWorkspace& ws, PlacementSummary& summary, const std::string& etPath,
                        const std::string& xobPath, const Vector3& offset, const Matrix3& basis, int depth,
                        std::vector<MeshAttachment>& out, float inheritedDoorAngle = NAN)
{
    // Three levels is building -> set -> leaf, which is the deepest the corpus goes;
    // the limit is here to bound authored data, not to express an expectation.
    if (depth > 2)
        return;
    const Enf::PrefabSlots slots = PrefabSlotsOf(ws, etPath);
    if (slots.empty())
        return;
    if (depth == 0)
        ++summary.slotPrefabs;

    // Copied, not referenced: the recursive call below inserts into `meshBones`.
    const std::vector<Enf::XobBone> bones = BonesOf(ws, xobPath, summary);
    for (const Enf::XobBone& bone : bones)
    {
        const Enf::PrefabSlot* boneSlot = Enf::SlotForBone(slots, bone.name);
        const std::string partEt = boneSlot != nullptr ? boneSlot->prefab : std::string();
        if (partEt.empty())
            continue;
        ++summary.slotBones;
        // RFG-128: the parent's inline material override of this part is part of its identity.
        static const bool inlineRemap = []
        {
            const char* env = std::getenv("POSEIDON_SLOT_MATERIALS");
            return !(env && env[0] == '0');
        }();
        const bool overridden = inlineRemap && !boneSlot->materialRemap.empty();
        std::string key = LowerCopy(partEt);
        if (overridden)
            for (const auto& [source, assigned] : boneSlot->materialRemap)
                key += "|" + LowerCopy(source) + "=" + LowerCopy(assigned);
        auto cached = ws.partToMesh.find(key);
        if (cached == ws.partToMesh.end())
        {
            Enf::PrefabResolution resolved = PrefabModelOf(ws, partEt);
            if (resolved.xobPath.empty() && summary.slotFailure.empty())
                summary.slotFailure = partEt + ": " + resolved.reason;
            if (overridden)
            {
                std::vector<std::pair<std::string, std::string>> merged = boneSlot->materialRemap;
                for (auto& pair : resolved.materialRemap)
                {
                    bool known = false;
                    for (const auto& have : merged)
                        known = known || LowerCopy(have.first) == LowerCopy(pair.first);
                    if (!known)
                        merged.push_back(std::move(pair));
                }
                resolved.materialRemap = std::move(merged);
                ++summary.slotRemapped;
            }
            cached = ws.partToMesh.emplace(key, resolved.MeshKey()).first;
        }
        if (cached->second.empty())
        {
            ++summary.slotUnresolved;
            continue;
        }

        MeshAttachment part;
        part.basis = basis * BoneBasis(bone.rotation);
        part.offset = offset + basis * Vector3(bone.translation.x, bone.translation.y, bone.translation.z);
        {
            // RFG-100 diagnosis: the church's attachments, bone by bone.
            static int attachDiag = 0;
            if (LowerCopy(xobPath).find("church_01") != std::string::npos && attachDiag++ < 24)
                LOG_INFO(World, "RFG-100 attach: parent '{}' bone '{}' parent={} t=[{:.2f} {:.2f} {:.2f}] q=[{:.3f} {:.3f} {:.3f} {:.3f}] -> part '{}' offset=[{:.2f} {:.2f} {:.2f}] depth={}",
                         xobPath, bone.name, bone.parent, bone.translation.x, bone.translation.y, bone.translation.z,
                         bone.rotation[0], bone.rotation[1], bone.rotation[2], bone.rotation[3], cached->second,
                         part.offset.X(), part.offset.Y(), part.offset.Z(), depth);
        }
        auto slot = ws.index.find(cached->second);
        if (slot == ws.index.end())
        {
            slot = ws.index.emplace(cached->second, static_cast<uint32_t>(ws.counts.size())).first;
            ws.counts.push_back(0);
        }
        part.mesh = slot->second;
        // RFG-157: a door leaf. The angle is the nearest override (the building's instance block
        // for this door set, then this slot's own block), else the leaf prefab's AngleRange.
        const float slotAngle = std::isnan(inheritedDoorAngle) ? boneSlot->doorAngle : inheritedDoorAngle;
        const Enf::PrefabDoor door = PrefabDoorOf(ws, partEt);
        const bool isDoor = door.isDoor && door.wholeEntity;
        if (isDoor)
        {
            const float angle = !std::isnan(slotAngle) ? slotAngle : (!std::isnan(door.angleDeg) ? door.angleDeg : 90.0f);
            part.doorAngle = std::fabs(angle) > 0.5f ? angle : 0.0f;
            for (int i = 0; i < 3; ++i)
                if (!std::isnan(door.offset[i]))
                    part.doorAction[i] = door.offset[i];
            if (!std::isnan(door.radius) && door.radius > 0.0f)
                part.doorRadius = door.radius;
            if (part.doorAngle != 0.0f)
                ++summary.doorLeaves;
        }
        else if (door.isDoor)
            ++summary.doorSkipped;
        // RFG-158: a destructible pane keeps the model of its broken phase beside it (the same
        // material override, the phase's own .xob), as one more attachment mesh with no placements.
        if (const Enf::PrefabGlass glass = PrefabGlassOf(ws, partEt); glass.Destructible() && !glass.phaseModel.empty())
        {
            const std::string& intact = cached->second;
            std::string broken = glass.phaseModel;
            if (intact.compare(0, 5, "enfm|") == 0)
            {
                const size_t bar = intact.find('|', 5);
                if (bar != std::string::npos)
                    broken = intact.substr(0, bar + 1) + glass.phaseModel;
            }
            auto brokenSlot = ws.index.find(broken);
            if (brokenSlot == ws.index.end())
            {
                brokenSlot = ws.index.emplace(broken, static_cast<uint32_t>(ws.counts.size())).first;
                ws.counts.push_back(0);
            }
            part.glassBroken = brokenSlot->second;
            ++summary.glassPanes;
        }
        else if (glass.Destructible())
            ++summary.glassNoPhase;
        const size_t partIndex = out.size();
        out.push_back(part);

        CollectAttachments(ws, summary, partEt, cached->second, part.offset, part.basis, depth + 1, out,
                           isDoor ? NAN : slotAngle);
        if (isDoor && out[partIndex].doorAngle != 0.0f)
            for (size_t k = partIndex + 1; k < out.size(); ++k)
                if (out[k].doorLeaf < 0 && out[k].doorAngle == 0.0f)
                {
                    out[k].doorLeaf = static_cast<int32_t>(partIndex);
                    ++summary.doorMembers;
                }
    }
}

/// RFG-120: the parts a prefab places by TRANSFORM -- a house's furniture composition and
/// the props in it (Enf::ResolvePrefabChildren) -- folded into the same attachment set as
/// the socket parts, so the streamed and the placed draw paths take them unchanged. Each
/// child's transform is local to its parent and composed with the signs and order a world
/// placement uses (RFG-068: angles negated; yaw, then pitch, then roll; then scale). Its own
/// socket parts and its own children follow. POSEIDON_PREFAB_CHILDREN=0 turns it off.
void CollectChildParts(AttachWorkspace& ws, PlacementSummary& summary, const std::string& etPath,
                       const Vector3& offset, const Matrix3& basis, int depth, std::vector<MeshAttachment>& out)
{
    static const bool enabled = []
    {
        const char* env = std::getenv("POSEIDON_PREFAB_CHILDREN");
        return !(env && env[0] == '0');
    }();
    if (!enabled || depth > 3)
        return;
    const std::string key = LowerCopy(etPath);
    auto known = ws.children.find(key);
    if (known == ws.children.end())
        known = ws.children.emplace(key, PrefabChildrenOf(ws, etPath)).first;
    // Copied: the recursion below inserts into `children`.
    const std::vector<Enf::PrefabChild> children = known->second;
    constexpr float toRad = 0.01745329252f;
    for (const Enf::PrefabChild& child : children)
    {
        Matrix3 local(MRotationY, -child.angles[1] * toRad);
        if (std::fabs(child.angles[0]) > 0.01f)
            local = local * Matrix3(MRotationX, -child.angles[0] * toRad);
        if (std::fabs(child.angles[2]) > 0.01f)
            local = local * Matrix3(MRotationZ, -child.angles[2] * toRad);
        if (std::isfinite(child.scale) && child.scale > 0.0f && std::fabs(child.scale - 1.0f) > 1e-3f)
            local = local * Matrix3(MScale, child.scale);
        const Matrix3 childBasis = basis * local;
        const Vector3 childOffset = offset + basis * Vector3(child.position[0], child.position[1], child.position[2]);

        const std::string partKey = LowerCopy(child.prefab);
        auto cached = ws.partToMesh.find(partKey);
        if (cached == ws.partToMesh.end())
            cached = ws.partToMesh.emplace(partKey, PrefabModelOf(ws, child.prefab).MeshKey()).first;
        if (!cached->second.empty())
        {
            MeshAttachment part;
            part.basis = childBasis;
            part.offset = childOffset;
            auto slot = ws.index.find(cached->second);
            if (slot == ws.index.end())
            {
                slot = ws.index.emplace(cached->second, static_cast<uint32_t>(ws.counts.size())).first;
                ws.counts.push_back(0);
            }
            part.mesh = slot->second;
            out.push_back(part);
            ++summary.childParts;
            // A cabinet's doors, a window's curtains: the child's own socket parts.
            CollectAttachments(ws, summary, child.prefab, cached->second, childOffset, childBasis, 1, out);
        }
        // A composition (BuildingFurniture_base) draws nothing itself; its children do.
        CollectChildParts(ws, summary, child.prefab, childOffset, childBasis, depth + 1, out);
    }
}

//! RFG-194: what a DecalEntity prefab chain says about its decal (child first): its material,
//! its size (`scale`), `Stretch` and `TerrainOnly` -- the class defaults 1 / 1 / 1, read from
//! Workbench (BaseContainerTools.CreateContainer("DecalEntity")).
struct DecalLook
{
    bool resolved = false;
    RoadLook look;
    float scale = 1.0f;
    float stretch = 1.0f;
    bool terrainOnly = true;
};

namespace
{
//! The value after `<key> ` on an entity's top-level line (one leading space) of one `.et` body.
bool TopLevelValue(const std::string& text, const char* key, std::string& value)
{
    const std::string needle = std::string("\n ") + key + " ";
    const size_t at = text.find(needle);
    if (at == std::string::npos)
        return false;
    const size_t begin = at + needle.size();
    const size_t end = text.find_first_of("\r\n", begin);
    value = text.substr(begin, end == std::string::npos ? std::string::npos : end - begin);
    return !value.empty();
}

DecalLook ResolveDecalLook(const EnfusionMount& mount, std::string path)
{
    DecalLook out;
    bool haveMat = false, haveScale = false, haveStretch = false, haveTerrainOnly = false;
    std::string ematPath;
    for (int depth = 0; depth < 8 && !path.empty(); ++depth)
    {
        std::vector<uint8_t> blob;
        if (!mount.Read(path, blob))
            break;
        const std::string text(reinterpret_cast<const char*>(blob.data()), blob.size());
        std::string value;
        if (!haveMat && TopLevelValue(text, "Mat", value))
        {
            // "{GUID}Assets/....emat"
            const size_t close = value.find('}');
            ematPath = value.substr(close == std::string::npos ? 0 : close + 1);
            ematPath.erase(std::remove(ematPath.begin(), ematPath.end(), '"'), ematPath.end());
            haveMat = !ematPath.empty();
        }
        if (!haveScale && TopLevelValue(text, "scale", value))
            out.scale = std::strtof(value.c_str(), nullptr), haveScale = true;
        if (!haveStretch && TopLevelValue(text, "Stretch", value))
            out.stretch = std::strtof(value.c_str(), nullptr), haveStretch = true;
        if (!haveTerrainOnly && TopLevelValue(text, "TerrainOnly", value))
            out.terrainOnly = std::atoi(value.c_str()) != 0, haveTerrainOnly = true;
        path = Poseidon::Asset::Material::ParseEmat(text).parentPath;
    }
    if (!haveMat)
        return out;
    Poseidon::Asset::Material::EmatMaterial material;
    if (!LoadEmatFromMount(mount, ematPath, material))
        return out;
    out.look.material = ematPath;
    out.look.texture = ColourTextureOf(material);
    out.look.opacity = material.TextureOf("OpacityMap");
    float color[4];
    if (material.Vec4Of("Color", color))
    {
        out.look.tint[0] = color[0], out.look.tint[1] = color[1], out.look.tint[2] = color[2];
        out.look.tinted = color[0] != 1.0f || color[1] != 1.0f || color[2] != 1.0f;
    }
    out.resolved = !out.look.texture.empty();
    return out;
}

void AppendTerrainDecal(const Enf::EbinPlacement& placement, const std::unordered_map<std::string, std::string>& byGuid,
                        const EnfusionMount& mount, std::unordered_map<std::string, DecalLook>& looks,
                        std::vector<ResolvedRoad>& roads, size_t& count)
{
    auto cached = looks.find(placement.prefabGuid);
    if (cached == looks.end())
    {
        const auto hit = byGuid.find(placement.prefabGuid);
        cached = looks.emplace(placement.prefabGuid,
                               hit != byGuid.end() ? ResolveDecalLook(mount, hit->second) : DecalLook{}).first;
    }
    const DecalLook& decal = cached->second;
    if (!decal.resolved || !decal.terrainOnly)
        return;
    // The placed models' rotation (see the RFG-068 note in ResolvePlacements): the decal projects
    // along its local Z; its texture spans local X (width) and Y (length).
    constexpr float toRad = 0.01745329252f;
    const Matrix3 m = Matrix3(MRotationY, -placement.angles[1] * toRad) *
                      Matrix3(MRotationX, -placement.angles[0] * toRad) *
                      Matrix3(MRotationZ, -placement.angles[2] * toRad);
    const Vector3 projection = m * Vector3(0.0f, 0.0f, 1.0f);
    if (std::fabs(projection.Y()) < 0.7f)
        return; // not projected onto the ground
    Vector3 along = m * Vector3(0.0f, 1.0f, 0.0f);
    along[1] = 0.0f;
    if (along.SquareSize() < 1e-6f)
        along = Vector3(0.0f, 0.0f, 1.0f);
    along.Normalize();
    const float size = (std::isfinite(placement.scale) && std::fabs(placement.scale - 1.0f) > 1e-3f) ? placement.scale
                                                                                                    : decal.scale;
    const float length = std::max(size * std::max(decal.stretch, 0.01f), 0.05f);
    if (!(size > 0.05f))
        return;
    ResolvedRoad road;
    road.origin[0] = placement.position[0];
    road.origin[1] = placement.position[1];
    road.origin[2] = placement.position[2];
    const float half = 0.5f * length;
    road.points = {-along.X() * half, 0.0f, -along.Z() * half, along.X() * half, 0.0f, along.Z() * half};
    road.width = std::max(size, 0.11f);
    road.texture = decal.look.texture;
    road.material = decal.look.material;
    road.opacity = decal.look.opacity;
    std::copy(std::begin(decal.look.tint), std::end(decal.look.tint), road.tint);
    road.tinted = decal.look.tinted;
    road.tilingV = road.width / length; // the texture once over the strip's length
    road.decal = true;
    road.liftM = 0.03f;
    roads.push_back(std::move(road));
    ++count;
}
} // namespace

PlacementSummary ResolvePlacements(const EnfusionMount& mount, const std::string& addonsDir,
                                   std::vector<std::pair<std::string, size_t>>& meshes,
                                   std::vector<ResolvedPlacement>& resolved, std::vector<ResolvedRoad>& roads,
                                   std::vector<std::pair<std::string, size_t>>& attachMeshes,
                                   std::vector<AttachSet>& attachSets)
{
    namespace Enf = Poseidon::Asset::Formats::Enfusion;
    PlacementSummary out;

    // The resource databases load on their own thread while this one reads and parses the
    // world file; neither needs the other. The errors keep their order: databases first.
    std::unordered_map<std::string, std::string> byGuid;
    std::string rdbError;
    auto rdb = std::async(std::launch::async, [&] { return LoadResourceDatabases(addonsDir, byGuid, rdbError); });

    // The world's own `.ent`, beside the terrain in the same folder.
    std::string entPath;
    for (const std::string& path : mount.FindAll(std::string(WantedWorld()) + "/"))
        if (path.size() > 4 && path.compare(path.size() - 4, 4, ".ent") == 0 &&
            path.find("empty") == std::string::npos)
        {
            entPath = path;
            break;
        }
    std::string entError;
    std::vector<uint8_t> bytes;
    Enf::EbinWorld world;
    if (entPath.empty())
        entError = "no .ent world beside the terrain";
    else if (!mount.Read(entPath, bytes))
        entError = "cannot read " + entPath;
    else
    {
        world = Enf::ReadEbin(bytes.data(), bytes.size());
        if (!world.valid())
            entError = world.error;
        // RFG-WST: since Reforger's 2026-11-05 update the world's trees, bushes and rocks live in a
        // sibling `.wst` (EbinWorld.hpp AppendWorldStatics); the `.ent` keeps the rest. Without
        // it Everon has no forest. POSEIDON_REFORGER_WST=0 = the .ent alone.
        static const bool wstOn = []
        {
            const char* v = std::getenv("POSEIDON_REFORGER_WST");
            return !(v && v[0] == '0');
        }();
        if (entError.empty() && wstOn)
        {
            const std::string wstPath = entPath.substr(0, entPath.size() - 4) + ".wst";
            std::vector<uint8_t> wst;
            const size_t entPlacements = world.placements.size();
            if (mount.Read(wstPath, wst))
            {
                std::string wstError;
                const size_t added = Enf::AppendWorldStatics(wst.data(), wst.size(), world, wstError);
                if (!wstError.empty())
                    LOG_WARN(World, "Enfusion native load: {} not read ({}): the world's trees and rocks are missing",
                             wstPath, wstError);
                else
                    LOG_INFO(World,
                             "Enfusion native load: RFG-WST {} world statics (trees, bushes, rocks) from {} beside {} "
                             "placements of the .ent (POSEIDON_REFORGER_WST=0 = off)",
                             added, wstPath, entPlacements);
            }
            else
                LOG_INFO(World, "Enfusion native load: no {} (a world from before Reforger's .wst split)", wstPath);
        }
    }
    if (!rdb.get())
    {
        out.error = rdbError;
        return out;
    }
    if (!entError.empty())
    {
        out.error = entError;
        return out;
    }
    // RFG-132: every `.emat` parsed from here on resolves `{GUID}path` by its GUID.
    Poseidon::Asset::Material::Detail::SetEmatGuidPaths(
        std::make_shared<const Poseidon::Asset::Material::Detail::EmatGuidPaths>(byGuid));
    out.placements = world.placements.size();

    // One resolution per DISTINCT prefab, not per placement: Everon's 1.23 M
    // placements come from a few thousand prefabs, and the chain walk reads files.
    std::unordered_map<std::string, std::string> prefabToMesh;
    std::unordered_map<std::string, DecalLook> decalLooks; // RFG-194, by prefab GUID
    std::unordered_map<std::string, Enf::PrefabEntityFlags> prefabFlags; // RFG-130, per GUID
    std::unordered_map<std::string, bool> prefabSlopeAlign; // RFG-114, by prefab GUID
    std::unordered_map<std::string, uint32_t> meshIndex;
    std::vector<size_t> meshCounts;
    // RFG-HOUSE census: prefabs whose mesh the root-only read answers differently from the old
    // first-match read (a child entity's `Object` taken for the prefab's own), by prefab GUID.
    struct RootMeshChange
    {
        std::string prefab, legacy, now;
        size_t placements = 0;
    };
    std::unordered_map<std::string, RootMeshChange> rootMeshCensus;
    // RFG-064: the attachment side keeps its OWN mesh list. Sharing the main one
    // would put doors and windows into the histogram the model cap ranks, and a
    // door is a rare mesh by construction -- Everon uses hundreds of distinct ones --
    // so the cap would drop exactly the parts this is here to restore.
    std::unordered_map<std::string, uint32_t> prefabToAttach;
    AttachWorkspace workspace;
    workspace.mount = &mount;
    resolved.reserve(world.placements.size());

    static const bool slopeOn = []
    {
        const char* env = std::getenv("POSEIDON_SLOPE_PLACEMENT");
        return !(env && env[0] == '0');
    }();
    static const bool authoredY = []
    {
        const char* env = std::getenv("POSEIDON_Y_RULE_FLAGS");
        return !(env && env[0] == '0');
    }();
    PrefabPrepass prepass;
    {
        static const bool prepassOn = []
        {
            const char* env = std::getenv("POSEIDON_PREFAB_PREPASS");
            return !(env && env[0] == '0');
        }();
        if (prepassOn)
        {
            const auto prepassStart = std::chrono::steady_clock::now();
            std::vector<std::string> topPaths;
            std::unordered_set<std::string> seenGuid;
            for (const Enf::EbinPlacement& placement : world.placements)
                if (placement.points.empty() && !placement.prefabGuid.empty() &&
                    seenGuid.insert(placement.prefabGuid).second)
                    if (const auto hit = byGuid.find(placement.prefabGuid); hit != byGuid.end())
                        topPaths.push_back(hit->second);
            std::sort(topPaths.begin(), topPaths.end());
            topPaths.erase(std::unique(topPaths.begin(), topPaths.end()), topPaths.end());
            BuildPrefabPrepass(mount, topPaths, slopeOn, authoredY, prepass);
            workspace.prepass = &prepass;
            LOG_INFO(
                World,
                "Enfusion native load: prefab pre-pass answered {} prefabs ({} placed) and {} models' bones in "
                "{:.0f} ms (POSEIDON_PREFAB_PREPASS=0 = off)",
                prepass.byPath.size(), topPaths.size(), prepass.bonesByXob.size(),
                std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - prepassStart).count());
        }
    }
    // Resolved once per material GUID: 2,370 roads share a couple of dozen surfaces
    // and each resolution reads an `.emat` out of an archive.
    std::unordered_map<std::string, RoadLook> roadTextures;

    // RFG-134: rivers. A `SplineShapeEntity` holding a `RiverEntity` generator, read into its
    // own list by the EBIN walk; built here as level water ribbons along the spline.
    static const bool riversOn = []
    {
        const char* env = std::getenv("POSEIDON_ENFUSION_RIVERS");
        return !(env && env[0] == '0');
    }();
    static const bool riverOpaque = []
    {
        // OPT-IN for now (POSEIDON_RIVER_TRANSLUCENT=1): blended, the ribbons leave the retained
        // set for the per-draw path, and at Everon 5052/5312 that pushed the geometry pool past
        // 1088 MB on an 8 GB card -- device lost even with pressure growth. Opaque until that
        // path's cost is understood.
        const char* env = std::getenv("POSEIDON_RIVER_TRANSLUCENT");
        return !(env && env[0] == '1');
    }();
    static const float riverAlpha = []
    {
        const char* env = std::getenv("POSEIDON_RIVER_ALPHA");
        return (env && *env) ? static_cast<float>(std::atof(env)) : -1.0f;
    }();
    for (const Enf::EbinRiver& source : world.rivers)
    {
        if (!riversOn || !source.isRiver || source.points.size() < 6)
            continue;
        ResolvedRoad river;
        river.river = true;
        river.origin[0] = source.position[0];
        river.origin[1] = source.position[1] + source.splineOffsetUp;
        river.origin[2] = source.position[2];
        river.points = source.points;
        river.yawDeg = source.yawDeg;
        river.width = source.width > 0.1f ? source.width : 5.0f;
        river.reverseFlow = source.reverseFlow;
        river.pointWidths.assign(source.points.size() / 3, 0.0f);
        for (size_t i = 0; i < river.pointWidths.size() && i < source.pointWidths.size(); ++i)
            if (i < source.pointWidthModes.size() && source.pointWidthModes[i] == 2 && source.pointWidths[i] > 0.1f)
                river.pointWidths[i] = source.pointWidths[i];
        constexpr float kRiverFilmAlpha = 0.4f; // measured, see RFG-137 below
        if (const auto hit = byGuid.find(source.materialGuid); hit != byGuid.end())
        {
            river.material = hit->second;
            Poseidon::Asset::Material::EmatMaterial material;
            float colour[4];
            if (LoadEmatFromMount(mount, river.material, material) && material.Vec4Of("Color", colour))
            {
                char text[96];
                std::snprintf(text, sizeof(text), "enfc|%.4f,%.4f,%.4f", colour[0], colour[1], colour[2]);
                river.texture = text;
                for (int c = 0; c < 3; ++c)
                    river.riverLook[c] = colour[c];
                // RFG-162: the rest of the look the water renderer takes from the MatRiver.
                static constexpr const char* kLookKeys[7] = {"HalfLightDistance", "FlowSpeed", "Fresnel",
                                                             "SunPower",          "SunInfluence", "WetFloor",
                                                             "WaterVisibility"};
                for (int k = 0; k < 7; ++k)
                {
                    float value = 0.0f;
                    if (material.FloatOf(kLookKeys[k], value))
                        river.riverLook[3 + k] = value;
                }
            }
        }
        if (river.texture.empty())
            river.texture = "enfc|0.0350,0.0400,0.0190"; // RiverSurface_01's own Color
        // RFG-137: a river is a clear film over its bed, not an opaque sheet. Measured in
        // Workbench: Reforger's surface is ~0.1 m above the channel bottom (HalfLightDistance
        // 30 m makes that depth practically transparent) and the gravel shows through. The
        // constant-alpha route (`enfk|`, as glass) draws it blended and the shader composites the
        // Fresnel reflection on top at full strength. The film alpha is MEASURED, not read from
        // a field whose semantics are unknown: in Workbench the same gravel under the river is
        // 0.59/0.67/0.60 (R/G/B) of its dry brightness, i.e. (1 - a) ~ 0.62. Opt-in, see riverOpaque;
        // POSEIDON_RIVER_ALPHA=<0..1> overrides the alpha for an A/B.
        if (!riverOpaque)
        {
            char head[32];
            std::snprintf(head, sizeof(head), "enfk|%.3f|", std::clamp(riverAlpha >= 0.0f ? riverAlpha : kRiverFilmAlpha, 0.02f, 1.0f));
            river.texture = head + river.texture;
        }
        if (std::getenv("POSEIDON_RIVER_DUMP"))
        {
            size_t fixedPoints = 0;
            float minW = 1e9f, maxW = 0.0f;
            for (const float w : river.pointWidths)
                if (w > 0.1f)
                {
                    ++fixedPoints;
                    minW = std::min(minW, w);
                    maxW = std::max(maxW, w);
                }
            int modes[4] = {0, 0, 0, 0};
            for (const int m : source.pointWidthModes)
                ++modes[m >= 0 && m < 3 ? m : 3];
            LOG_INFO(World, "RFG-134 river at ({:.0f},{:.0f},{:.0f}): {} points, Width {:.2f} (authored {:.2f}), "
                            "offsetUp {:.2f}, fixed widths {} [{:.2f}..{:.2f}], WidthOverride modes 0:{} 1:{} 2:{} other:{}",
                     source.position[0], source.position[1], source.position[2], source.points.size() / 3, river.width,
                     source.width, source.splineOffsetUp, fixedPoints, fixedPoints ? minW : 0.0f, maxW, modes[0],
                     modes[1], modes[2], modes[3]);
        }
        ++out.rivers;
        roads.push_back(std::move(river));
    }
    // RFG-163: ponds. Water only (the river renderer); nothing was drawn for them before.
    for (const Enf::EbinRiver& source : world.rivers)
    {
        if (!riversOn || !source.isLake || source.isRiver || source.points.size() < 9)
            continue;
        ResolvedRoad lake;
        lake.lake = true;
        lake.origin[0] = source.position[0];
        // RFG-165: plus the generator's own offset (Lake_Center: 7 m below its spline).
        lake.origin[1] = source.position[1] + source.lakeOffsetY;
        lake.origin[2] = source.position[2];
        lake.points = source.points;
        lake.yawDeg = source.yawDeg;
        ++out.lakes;
        roads.push_back(std::move(lake));
    }

    for (const Enf::EbinPlacement& placement : world.placements)
    {
        if (!placement.points.empty())
        {
            ResolvedRoad road;
            road.origin[0] = placement.position[0];
            road.origin[1] = placement.position[1];
            road.origin[2] = placement.position[2];
            road.points = placement.points;
            road.yawDeg = placement.angles[1];
            road.width = placement.width;

            // Two routes to the same tarmac, and both are needed. 183 roads name a
            // `Material` GUID directly; 2,200 name a prefab whose `.et` names the
            // `.emat` in full. Keyed on whichever reference the road actually has,
            // so the cache never conflates a road that has neither with one that has
            // a material resolving to nothing.
            const std::string materialKey =
                placement.materialGuid.empty() ? ("et:" + placement.prefabGuid) : placement.materialGuid;
            auto cachedTexture = roadTextures.find(materialKey);
            if (cachedTexture == roadTextures.end())
            {
                std::string ematPath;
                const auto materialHit = byGuid.find(placement.materialGuid);
                if (materialHit != byGuid.end())
                {
                    ematPath = materialHit->second;
                }
                else
                {
                    const auto prefabHit = byGuid.find(placement.prefabGuid);
                    if (prefabHit != byGuid.end())
                        ematPath = Enf::ResolvePrefabMaterial(mount, prefabHit->second);
                }
                RoadLook look;
                look.material = ematPath;
                if (!ematPath.empty())
                {
                    Poseidon::Asset::Material::EmatMaterial material;
                    if (LoadEmatFromMount(mount, ematPath, material))
                    {
                        look.texture = ColourTextureOf(material);
                        look.opacity = material.TextureOf("OpacityMap");
                        float color[4];
                        if (material.Vec4Of("Color", color))
                        {
                            look.tint[0] = color[0], look.tint[1] = color[1], look.tint[2] = color[2];
                            look.tinted = color[0] != 1.0f || color[1] != 1.0f || color[2] != 1.0f;
                        }
                        if (const auto* versions = material.Find("NumVersions"); versions && !versions->values.empty())
                        {
                            const auto& v = versions->values[0];
                            const int n = v.isNumber ? static_cast<int>(v.number) : std::atoi(v.text.c_str());
                            look.versions = std::clamp(n, 1, 8);
                        }
                        Poseidon::Asset::Material::RvUvTransform uv;
                        if (Poseidon::Asset::Material::EmatUvTransform(material, "GlobalMapsUVTransform", uv) &&
                            uv.up[1] > 0.0f)
                            look.tilingV = uv.up[1];
                    }
                }
                // RFG-139 follow-up: name the roads that still resolve no texture (79 on Everon),
                // one line per distinct key, so the next fix starts from data.
                if (look.texture.empty())
                {
                    static int named = 0;
                    if (named++ < 12)
                    {
                        const auto prefabHit = byGuid.find(placement.prefabGuid);
                        LOG_INFO(World, "Enfusion road without texture: class {} material {} prefab {} ({}) emat '{}'",
                                 placement.className, placement.materialGuid.empty() ? "-" : placement.materialGuid,
                                 placement.prefabGuid.empty() ? "-" : placement.prefabGuid,
                                 prefabHit != byGuid.end() ? prefabHit->second : std::string("unresolved"), ematPath);
                    }
                }
                cachedTexture = roadTextures.emplace(materialKey, std::move(look)).first;
            }
            const RoadLook& look = cachedTexture->second;
            road.texture = look.texture;
            road.material = look.material;
            road.opacity = look.opacity;
            std::copy(std::begin(look.tint), std::end(look.tint), road.tint);
            road.tinted = look.tinted;
            road.versions = look.versions;
            road.tilingV = look.tilingV;
            roads.push_back(std::move(road));
            continue;
        }
        if (placement.prefabGuid.empty())
            continue;
        ++out.withGuid;
        if (!placement.hasFlags && std::fabs(placement.position[1]) < 2.0f)
            ++out.terrainRelative;

        auto cached = prefabToMesh.find(placement.prefabGuid);
        if (cached == prefabToMesh.end())
        {
            std::string mesh;
            const auto guidHit = byGuid.find(placement.prefabGuid);
            if (guidHit != byGuid.end())
            {
                const Enf::PrefabResolution resolved = PrefabModelOf(workspace, guidHit->second);
                if (!resolved.xobPath.empty())
                    mesh = resolved.MeshKey(); // RFG-121: a colour variant is its own model
                if (!resolved.legacyXob.empty())
                    rootMeshCensus.emplace(placement.prefabGuid,
                                           RootMeshChange{guidHit->second, resolved.legacyXob, resolved.xobPath, 0});
                else if (out.firstFailure.empty())
                    out.firstFailure = resolved.reason;
            }
            else if (out.firstFailure.empty())
            {
                out.firstFailure = "GUID " + placement.prefabGuid + " not in any resourceDatabase.rdb";
            }
            cached = prefabToMesh.emplace(placement.prefabGuid, mesh).first;
        }
        if (cached->second.empty())
        {
            // RFG-194: a DecalEntity has no mesh, so every one of Everon's 4,250 (asphalt patches,
            // cracks, crossroad wear, manholes, crosswalks, dirt patches, footprints) was dropped
            // here: village roads drew as clean light tarmac beside Reforger's. A TerrainOnly decal
            // (the DecalEntity class default) becomes a two-point strip draped on the terrain, its
            // prefab's `scale` metres wide and `scale x Stretch` long, in its `Mat`'s colour and
            // coverage, oriented by the same rotation placed models use. Wall decals
            // (TerrainOnly 0, a projection axis that is not vertical) are left for later.
            // POSEIDON_ENFUSION_DECALS=0 keeps dropping them.
            static const bool decalsOn = []
            {
                const char* env = std::getenv("POSEIDON_ENFUSION_DECALS");
                return !(env && env[0] == '0');
            }();
            if (decalsOn && placement.className == "DecalEntity")
                AppendTerrainDecal(placement, byGuid, mount, decalLooks, roads, out.decals);
            continue;
        }
        if (byGuid.count(placement.prefabGuid) != 0)
            ++out.guidResolved;
        ++out.meshResolved;
        if (!rootMeshCensus.empty())
            if (const auto changed = rootMeshCensus.find(placement.prefabGuid); changed != rootMeshCensus.end())
                ++changed->second.placements;

        auto slot = meshIndex.find(cached->second);
        if (slot == meshIndex.end())
        {
            slot = meshIndex.emplace(cached->second, static_cast<uint32_t>(meshCounts.size())).first;
            meshCounts.push_back(0);
        }
        ++meshCounts[slot->second];

        ResolvedPlacement item;
        item.position[0] = placement.position[0];
        item.position[1] = placement.position[1];
        item.position[2] = placement.position[2];
        // RFG-058: the WHOLE triple. This kept index 1 and discarded pitch and roll,
        // described as a documented reduction rather than an omission. Measured over
        // Everon, that reduction throws away the orientation of 804,254 of 1,233,078
        // placements -- 65.2%, with tilts up to 230 degrees.
        //
        // It is what makes walkways, jetties and stepped paths sit wrong: a run of
        // modules following a slope carries its slope in the two angles being dropped,
        // so every piece is laid flat and the run stops being flush. The converted map
        // has the same defect from the same reduction, which is what says the fault is
        // here and not in either map's placement code.
        // RFG-068: NEGATE all three. The engine's rotation matrices are the transpose
        // of the textbook ones, and Enfusion's `angles` are the textbook ones.
        //
        // `Matrix3P::SetRotationY` (Math3DP.cpp:393) builds [[c,0,-s],[0,1,0],[s,0,c]],
        // which is Ry(-theta) in the usual convention, and `Landscape::AddObject`
        // (Landscape.cpp:2563) uses exactly that. So every natively placed object stood
        // at MINUS its authored yaw -- mirrored, not merely offset.
        //
        // Measured on Everon: neighbouring pairs of the same modular prefab, rotated
        // back into the model frame, land exactly on a local axis --
        //
        //   ConcreteKerb_01_2m_v2   2,406 of 2,406 pairs (100%) with the textbook
        //                           rotation, 296 with the engine's
        //   Pier_01                 123 of 126 (97.6%) against 0 of 126
        //   39 modular families     8,180 of 14,277 against 993
        //
        // Two places in this repo already do the yaw ARITHMETIC by hand -- the child
        // composition in EbinWorld.cpp and the road pre-rotation below -- and both write
        // `x' = c*x + s*z`, the textbook form, and both produce correct results. Only the
        // object path went through `MRotationY`, and only it was mirrored. The comment at
        // the road rotation claims it is "the same basis AddObject builds"; it is the
        // transpose, and that wrong sentence is why this took three sessions to find.
        //
        // Pitch and roll are transposed for the same reason, which is why RFG-058 applied
        // them and nothing looked better: with the old signs a tilted module was measured
        // WORSE than applying no tilt at all (median axis error 5.65 deg against 3.37).
        // Negated, it is 2.04 deg.
        item.yawDeg = -placement.angles[1];
        item.pitchDeg = -placement.angles[0];
        item.rollDeg = -placement.angles[2];
        // RFG-114: Enfusion's `placement slopelandcontact` tilts the object to the ground at load;
        // the world file then carries no tilt (fence runs: pitch 0 / roll 0, stepped heights).
        // Only when the file stores none -- an authored tilt is the authored answer.
        if (std::fabs(placement.angles[0]) < 0.01f && std::fabs(placement.angles[2]) < 0.01f)
        {
            auto slope = prefabSlopeAlign.find(placement.prefabGuid);
            if (slope == prefabSlopeAlign.end())
            {
                bool align = false;
                const auto guidHit = byGuid.find(placement.prefabGuid);
                if (slopeOn && guidHit != byGuid.end())
                {
                    const PrefabPrepass::Answers* pre = workspace.prepass ? prepass.Find(guidHit->second) : nullptr;
                    align =
                        (pre && pre->topLevel ? pre->placement : Enf::ResolvePrefabPlacement(mount, guidHit->second)) ==
                        "slopelandcontact";
                }
                slope = prefabSlopeAlign.emplace(placement.prefabGuid, align).first;
            }
            item.slopeAlign = slope->second;
        }
        {
            // RFG-100 diagnosis: every church_01* placement as resolved (doors stand in the nave).
            static int churchDiag = 0;
            if (LowerCopy(cached->second).find("church_01") != std::string::npos && churchDiag++ < 12)
                LOG_INFO(World, "RFG-100 placement: '{}' class='{}' pos=[{:.2f} {:.2f} {:.2f}] angles=[{:.1f} {:.1f} {:.1f}] scale={:.2f} flags={} points={}",
                         cached->second, placement.className, placement.position[0], placement.position[1], placement.position[2],
                         placement.angles[0], placement.angles[1], placement.angles[2], placement.scale, placement.hasFlags ? 1 : 0,
                         placement.points.size());
        }
        {
            // POSEIDON_PLACEMENT_PROBE=<substring>: the first 40 matching placements as stored
            // (angles, flags, Y) -- what a "this object sits wrong" report needs first.
            static const char* probe = std::getenv("POSEIDON_PLACEMENT_PROBE");
            static int probeRows = 0;
            if (probe && *probe && probeRows < 40 && LowerCopy(cached->second).find(LowerCopy(probe)) != std::string::npos)
            {
                ++probeRows;
                LOG_INFO(World, "Placement probe: '{}' class='{}' pos=[{:.2f} {:.2f} {:.2f}] angles=[{:.2f} {:.2f} {:.2f}] "
                                "scale={:.2f} flags={}",
                         cached->second, placement.className, placement.position[0], placement.position[1],
                         placement.position[2], placement.angles[0], placement.angles[1], placement.angles[2],
                         placement.scale, placement.hasFlags ? 1 : 0);
            }
            // POSEIDON_PLACEMENT_REGION="x:z:radius": every placement within radius metres of
            // (x, z) (first 300), with its mesh and prefab class -- "what is standing at this
            // reported pose" without guessing a substring first.
            // Several regions separated by ';' (first 600 rows over all of them).
            static const std::vector<std::array<float, 3>> regions = []
            {
                std::vector<std::array<float, 3>> out;
                const char* env = std::getenv("POSEIDON_PLACEMENT_REGION");
                for (const char* p = env; p && *p;)
                {
                    std::array<float, 3> r{};
                    if (std::sscanf(p, "%f:%f:%f", &r[0], &r[1], &r[2]) == 3 && r[2] > 0.0f)
                        out.push_back(r);
                    p = std::strchr(p, ';');
                    if (p)
                        ++p;
                }
                return out;
            }();
            static int regionRows = 0;
            for (size_t ri = 0; ri < regions.size() && regionRows < 600; ++ri)
            {
                const float dx = placement.position[0] - regions[ri][0], dz = placement.position[2] - regions[ri][1];
                if (dx * dx + dz * dz <= regions[ri][2] * regions[ri][2])
                {
                    ++regionRows;
                    LOG_INFO(World, "Placement region {}: '{}' class='{}' guid={} pos=[{:.2f} {:.2f} {:.2f}] angles=[{:.1f} "
                                    "{:.1f} {:.1f}] scale={:.2f} flags={}",
                             ri, cached->second, placement.className, placement.prefabGuid, placement.position[0],
                             placement.position[1], placement.position[2], placement.angles[0], placement.angles[1],
                             placement.angles[2], placement.scale, placement.hasFlags ? 1 : 0);
                    break;
                }
            }
        }
        item.scale = (std::isfinite(placement.scale) && placement.scale > 0.0f) ? placement.scale : 1.0f;
        // The Y rule, measured over Everon's 1.23 M placements: with a Flags block
        // 96.3% sit within half a metre of the terrain, without one the median Y is
        // exactly 0. Reading every Y as absolute buries the houses a median 29 m
        // under, because SCR_DestructibleBuildingEntity is 93% flagless.
        item.terrainRelative = !placement.hasFlags && std::fabs(placement.position[1]) < 2.0f;
        // RFG-130: the authored rule replaces the heuristic above wherever the prefab chain
        // states its flags. Building_Base.et sets RELATIVE_Y (`Flags 0x80403 0`); Props_Base.et
        // does not (`Flags 0x403 0`); an instance may set or clear bits over that. The |Y| < 2
        // heuristic floated the harbour's sea bollards 2.7 m over the quay (relative Y ~5 over a
        // -2.8 m seabed) and is kept only for chains that declare nothing.
        {
            if (authoredY)
            {
                auto flagsHit = prefabFlags.find(placement.prefabGuid);
                if (flagsHit == prefabFlags.end())
                {
                    Enf::PrefabEntityFlags resolvedFlags;
                    if (const auto guidHit = byGuid.find(placement.prefabGuid); guidHit != byGuid.end())
                    {
                        const PrefabPrepass::Answers* pre = workspace.prepass ? prepass.Find(guidHit->second) : nullptr;
                        resolvedFlags =
                            pre && pre->topLevel ? pre->flags : Enf::ResolvePrefabEntityFlags(mount, guidHit->second);
                    }
                    flagsHit = prefabFlags.emplace(placement.prefabGuid, resolvedFlags).first;
                }
                if (flagsHit->second.known)
                {
                    const uint32_t flags = (flagsHit->second.flags | placement.flagsSet) & ~placement.flagsClear;
                    const bool relative = (flags & 0x80000u) != 0;
                    if (relative != item.terrainRelative)
                        ++(relative ? out.yRuleToRelative : out.yRuleToAbsolute);
                    item.terrainRelative = relative;
                }
                else
                    ++out.yRuleUnknown;
            }
        }
        item.hasFlags = placement.hasFlags;
        item.classIndex = YCensusClassIndex(placement.className);
        item.mesh = slot->second;
        // RFG-064: the parts this prefab hangs off its shell's socket bones. Once
        // per DISTINCT prefab GUID, like the mesh above.
        auto attachCached = prefabToAttach.find(placement.prefabGuid);
        if (attachCached == prefabToAttach.end())
        {
            uint32_t setIndex = kNoAttachSet;
            const auto guidHit = byGuid.find(placement.prefabGuid);
            if (guidHit != byGuid.end())
            {
                AttachSet set;
                const Matrix3 identity(1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f);
                CollectAttachments(workspace, out, guidHit->second, cached->second, Vector3(0.0f, 0.0f, 0.0f), identity, 0, set.parts);
                const size_t beforeChildren = set.parts.size();
                CollectChildParts(workspace, out, guidHit->second, Vector3(0.0f, 0.0f, 0.0f), identity, 0, set.parts);
                if (set.parts.size() > beforeChildren)
                    ++out.childPrefabs;
                if (!set.parts.empty())
                {
                    setIndex = static_cast<uint32_t>(attachSets.size());
                    attachSets.push_back(std::move(set));
                }
            }
            attachCached = prefabToAttach.emplace(placement.prefabGuid, setIndex).first;
        }
        item.attachSet = attachCached->second;
        if (item.attachSet != kNoAttachSet)
        {
            ++out.slotBuildings;
            for (const MeshAttachment& part : attachSets[item.attachSet].parts)
                ++workspace.counts[part.mesh];
        }

        resolved.push_back(item);
    }
    {
        // RFG-HOUSE: one line for the census, then the commonest changed prefabs by name.
        std::vector<const RootMeshChange*> changed;
        size_t changedPlacements = 0;
        for (const auto& [guid, change] : rootMeshCensus)
        {
            changed.push_back(&change);
            changedPlacements += change.placements;
        }
        std::sort(changed.begin(), changed.end(), [](const RootMeshChange* a, const RootMeshChange* b)
                  { return a->placements > b->placements || (a->placements == b->placements && a->prefab < b->prefab); });
        LOG_INFO(World,
                 "Enfusion native load: RFG-HOUSE root-entity mesh read changes {} placed prefabs ({} placements) from "
                 "the first-match read, which took a child entity's mesh for the prefab's own "
                 "(POSEIDON_PREFAB_ROOT_MESH=0 = old read)",
                 changed.size(), changedPlacements);
        for (size_t i = 0; i < changed.size() && i < 40; ++i)
            LOG_INFO(World, "RFG-HOUSE root mesh: {}x '{}': was '{}', now '{}'", changed[i]->placements,
                     changed[i]->prefab, changed[i]->legacy, changed[i]->now);
    }
    attachMeshes.resize(workspace.counts.size());
    for (const auto& [path, index] : workspace.index)
        attachMeshes[index] = {path, workspace.counts[index]};
    out.distinctMeshes = meshCounts.size();
    meshes.resize(meshCounts.size());
    for (const auto& [path, index] : meshIndex)
        meshes[index] = {path, meshCounts[index]};
    // The placements index INTO this list, so it cannot be sorted here; the callers
    // that want an order build their own. (An earlier version sorted it and left the
    // indices pointing at the wrong meshes, which drew the right number of the wrong
    // objects -- a picture that looks plausible and is not.)
    return out;
}

/// RFG-027: a road's centreline -> a strip of quads the engine can draw.
///
/// Everon ships no road geometry at all: Enfusion generates the strip at load time
/// from `RoadEntity`'s spline, so anything that wants roads has to generate them
/// too. This is the same generation, reduced to what it needs: a ribbon of the
/// authored width, mitred at each interior point so the seams do not gap on a bend.
///
/// RFG-104: what the strip is made of comes from its own MatPBRRoad.
///   * Three vertices across (left, centre, right), EACH draped on the ground through
///     `groundY`. Draping only the centreline left a strip that is level across its
///     width, so on any cross-slope the uphill edge sank under the terrain and the edge
///     drew as a sawtooth where the ground poked through between vertices.
///   * `OpacityMap` folded into the colour's alpha (`enfa|`): a road's look IS its
///     coverage -- a dirt trail is two worn tracks with the ground showing between and
///     beside them, not a solid band of gravel.
///   * `Color` as a multiplier over the base texture (`enft|`), which on Everon's dirt
///     roads is a near-black gravel tile that the colour turns grey-brown.
///   * `NumVersions` side-by-side variants: U spans ONE of them, picked per road. U 0..1
///     drew all of them abreast, which is a strip of parallel stripes.
///   * V repeats every width / `TilingV` metres (`GlobalMapsUVTransform`), which leaves a
///     2-version 0.5-tiling road texel-square.
///
/// Not modelled: crossings, end caps, line markings, Enfusion's terrain cut, and the
/// along-road variant switching (MidPiece weights).
//! RFG-162: one river's water surface for the renderer (Engine::SetRiverSurfaces): the dense
//! centreline as the road pass leaves it (yaw folded in, at the river's water level, local to
//! `origin`), a vertex either side at its half width, and per vertex the flow coordinates the
//! water shader advects its ripples in -- metres along (downstream: the spline's direction
//! unless `ReverseFlow`), the downstream direction, signed metres across, the half width.
void AppendRiverWater(const ResolvedRoad& road, std::vector<float>& vertices, std::vector<uint32_t>& indices)
{
    const size_t count = road.points.size() / 3;
    if (count < 2)
        return;
    const bool perPoint = road.pointWidths.size() == count;
    const float defaultWidth = road.width > 0.1f ? road.width : 5.0f;
    const float flowSign = road.reverseFlow ? -1.0f : 1.0f;
    std::vector<float> run(count, 0.0f);
    for (size_t i = 1; i < count; ++i)
    {
        const float dx = road.points[i * 3 + 0] - road.points[(i - 1) * 3 + 0];
        const float dz = road.points[i * 3 + 2] - road.points[(i - 1) * 3 + 2];
        run[i] = run[i - 1] + std::sqrt(dx * dx + dz * dz);
    }
    const float total = run.back();
    const uint32_t base = static_cast<uint32_t>(vertices.size() / 8);
    vertices.reserve(vertices.size() + count * 16);
    for (size_t i = 0; i < count; ++i)
    {
        float dx = 0.0f, dz = 0.0f;
        if (i + 1 < count)
        {
            dx += road.points[(i + 1) * 3 + 0] - road.points[i * 3 + 0];
            dz += road.points[(i + 1) * 3 + 2] - road.points[i * 3 + 2];
        }
        if (i > 0)
        {
            dx += road.points[i * 3 + 0] - road.points[(i - 1) * 3 + 0];
            dz += road.points[i * 3 + 2] - road.points[(i - 1) * 3 + 2];
        }
        const float length = std::sqrt(dx * dx + dz * dz);
        if (length > 1e-4f)
        {
            dx /= length;
            dz /= length;
        }
        else
        {
            dx = 1.0f;
            dz = 0.0f;
        }
        const float half = 0.5f * (perPoint && road.pointWidths[i] > 0.1f ? road.pointWidths[i] : defaultWidth);
        const float cx = road.origin[0] + road.points[i * 3 + 0];
        const float cy = road.origin[1] + road.points[i * 3 + 1];
        const float cz = road.origin[2] + road.points[i * 3 + 2];
        const float along = road.reverseFlow ? total - run[i] : run[i];
        for (const float side : {-1.0f, 1.0f})
        {
            const float across = side * half;
            // `across` is measured to the left of the FLOW (the shader's frame), which is the
            // spline's right where the river runs against it.
            vertices.insert(vertices.end(), {cx - dz * across, cy, cz + dx * across, along, dx * flowSign,
                                             dz * flowSign, across * flowSign, half});
        }
    }
    for (uint32_t i = 0; i + 1 < count; ++i)
    {
        const uint32_t a = base + 2 * i, b = a + 1, c = a + 2, d = a + 3;
        indices.insert(indices.end(), {a, c, b, b, c, d});
    }
}

//! RFG-163: one pond's water surface for the renderer: its shore polygon (yaw folded in by the
//! road pass, local to `origin`) ear-clipped flat at its lowest point -- the generator's
//! m_bFlattenByBottomPlane. Still water: the vertex's half width is -1, which the water shader
//! reads as "no current" (the ripples drift, they do not run); along/across are world x/z.
bool AppendLakeWater(const ResolvedRoad& road, std::vector<float>& vertices, std::vector<uint32_t>& indices)
{
    size_t count = road.points.size() / 3;
    if (count < 3)
        return false;
    std::vector<float> x, z;
    x.reserve(count);
    z.reserve(count);
    float level = 1e30f;
    for (size_t i = 0; i < count; ++i)
    {
        const float px = road.origin[0] + road.points[i * 3 + 0];
        const float pz = road.origin[2] + road.points[i * 3 + 2];
        level = std::min(level, road.origin[1] + road.points[i * 3 + 1]);
        // Repeated points (the closing one included) would make zero-length edges that block
        // every ear touching them.
        if (!x.empty() && std::fabs(px - x.back()) < 1e-3f && std::fabs(pz - z.back()) < 1e-3f)
            continue;
        x.push_back(px);
        z.push_back(pz);
    }
    count = x.size();
    if (count > 3 && std::fabs(x[0] - x[count - 1]) < 1e-3f && std::fabs(z[0] - z[count - 1]) < 1e-3f)
    {
        x.pop_back();
        z.pop_back();
        --count;
    }
    if (count < 3)
        return false;
    // RFG-190: what the level rule chooses from, per pond (shore lowest / mean / highest).
    {
        float hi = -1e30f, sum = 0.0f;
        const size_t raw = road.points.size() / 3;
        for (size_t i = 0; i < raw; ++i)
        {
            const float y = road.origin[1] + road.points[i * 3 + 1];
            hi = std::max(hi, y);
            sum += y;
        }
        const float cx = 0.5f * (*std::min_element(x.begin(), x.end()) + *std::max_element(x.begin(), x.end()));
        const float cz = 0.5f * (*std::min_element(z.begin(), z.end()) + *std::max_element(z.begin(), z.end()));
        LOG_INFO(World, "RFG-190 pond at {:.0f},{:.0f} ({:.0f} m wide): shore low {:.2f} mean {:.2f} high {:.2f}", cx, cz,
                 *std::max_element(x.begin(), x.end()) - *std::min_element(x.begin(), x.end()), level,
                 sum / static_cast<float>(raw), hi);
    }
    double area = 0.0;
    for (size_t i = 0; i < count; ++i)
    {
        const size_t j = (i + 1) % count;
        area += static_cast<double>(x[i]) * z[j] - static_cast<double>(x[j]) * z[i];
    }
    if (std::fabs(area) < 1e-3)
        return false;
    const float orientation = area > 0.0 ? 1.0f : -1.0f;
    const uint32_t base = static_cast<uint32_t>(vertices.size() / 8);
    // Ripple coordinates local to the pond: world metres (to 12.8 km) are past what the shader's
    // noise resolves.
    const float ox = *std::min_element(x.begin(), x.end()), oz = *std::min_element(z.begin(), z.end());
    for (size_t i = 0; i < count; ++i)
        vertices.insert(vertices.end(), {x[i], level, z[i], x[i] - ox, 1.0f, 0.0f, z[i] - oz, -1.0f});
    // Ear clipping: n is a few dozen at most.
    std::vector<uint32_t> ring(count);
    for (size_t i = 0; i < count; ++i)
        ring[i] = static_cast<uint32_t>(i);
    const auto cross = [&](uint32_t a, uint32_t b, uint32_t c)
    { return (x[b] - x[a]) * (z[c] - z[a]) - (z[b] - z[a]) * (x[c] - x[a]); };
    // Strictly inside: a shore point ON an ear's edge (collinear shore) does not block it.
    const auto inside = [&](uint32_t p, uint32_t a, uint32_t b, uint32_t c)
    {
        const float d1 = cross(a, b, p) * orientation, d2 = cross(b, c, p) * orientation, d3 = cross(c, a, p) * orientation;
        return d1 > 1e-6f && d2 > 1e-6f && d3 > 1e-6f;
    };
    size_t guard = count * count + 8;
    while (ring.size() > 3 && guard-- > 0)
    {
        bool clipped = false;
        for (size_t i = 0; i < ring.size(); ++i)
        {
            const uint32_t a = ring[(i + ring.size() - 1) % ring.size()], b = ring[i], c = ring[(i + 1) % ring.size()];
            if (cross(a, b, c) * orientation <= 0.0f)
                continue; // reflex (or straight) corner
            bool ear = true;
            for (const uint32_t p : ring)
                if (p != a && p != b && p != c && inside(p, a, b, c))
                {
                    ear = false;
                    break;
                }
            if (!ear)
                continue;
            indices.insert(indices.end(), {base + a, base + b, base + c});
            ring.erase(ring.begin() + static_cast<ptrdiff_t>(i));
            clipped = true;
            break;
        }
        if (!clipped)
            break; // a self-touching shore: what is left is not drawn rather than drawn wrong
    }
    if (ring.size() == 3)
        indices.insert(indices.end(), {base + ring[0], base + ring[1], base + ring[2]});
    // RFG-190: when the clipper gives up (Lake_Center's 884 m shore), the part it left is FILLED
    // rather than dropped -- with a grid of cells whose centre lies inside what is left. Half of
    // that lake drew as dry lakebed where Reforger has water to the far trees (Workbench measured
    // the same 50.9 m level ours uses). The stepped edge sits under the shore terrain, which stands
    // above the water. POSEIDON_POND_GRID_FILL=0 keeps the old drop.
    static const bool gridFill = []
    {
        const char* env = std::getenv("POSEIDON_POND_GRID_FILL");
        return !(env && env[0] == '0');
    }();
    if (ring.size() > 3)
    {
        const size_t left = ring.size();
        if (gridFill)
        {
            float x0 = 1e30f, x1 = -1e30f, z0 = 1e30f, z1 = -1e30f;
            for (const uint32_t p : ring)
            {
                x0 = std::min(x0, x[p]), x1 = std::max(x1, x[p]);
                z0 = std::min(z0, z[p]), z1 = std::max(z1, z[p]);
            }
            const float cell = std::max(2.0f, std::max(x1 - x0, z1 - z0) / 160.0f);
            // Even-odd point-in-polygon against the remaining ring.
            const auto insideRing = [&](float px, float pz)
            {
                bool in = false;
                for (size_t i = 0, j = ring.size() - 1; i < ring.size(); j = i++)
                {
                    const float xi = x[ring[i]], zi = z[ring[i]], xj = x[ring[j]], zj = z[ring[j]];
                    if ((zi > pz) != (zj > pz) && px < (xj - xi) * (pz - zi) / (zj - zi) + xi)
                        in = !in;
                }
                return in;
            };
            const float ox = *std::min_element(x.begin(), x.end()), oz = *std::min_element(z.begin(), z.end());
            size_t cells = 0;
            for (float cz = z0; cz < z1; cz += cell)
                for (float cx = x0; cx < x1; cx += cell)
                {
                    if (!insideRing(cx + 0.5f * cell, cz + 0.5f * cell))
                        continue;
                    const uint32_t v = static_cast<uint32_t>(vertices.size() / 8);
                    const float px[4] = {cx, cx + cell, cx, cx + cell};
                    const float pz[4] = {cz, cz, cz + cell, cz + cell};
                    for (int k = 0; k < 4; ++k)
                        vertices.insert(vertices.end(), {px[k], level, pz[k], px[k] - ox, 1.0f, 0.0f, pz[k] - oz, -1.0f});
                    // The ear triangles' winding: cross(a, b, c) * orientation > 0.
                    if (orientation > 0.0f)
                        indices.insert(indices.end(), {v, v + 1, v + 2, v + 1, v + 3, v + 2});
                    else
                        indices.insert(indices.end(), {v, v + 2, v + 1, v + 1, v + 2, v + 3});
                    ++cells;
                }
            LOG_INFO(World, "RFG-190 pond: the shore clipper left {} of {} points; filled with {} cells of {:.1f} m",
                     left, count, cells, cell);
        }
        else
            LOG_INFO(World, "RFG-190 pond: the shore clipper left {} of {} points undrawn", left, count);
    }
    return true;
}

//! The model half of a road: the draped ribbon, through the MLOD round trip. Pure (the ground
//! is read through `groundY`), so the loader builds every road's on the task pool and only
//! registers the shapes on the main thread.
//! PERF-DECAL-MERGE: the strip's geometry alone (BuildRoadModel wraps it into a Model), so several
//! decal strips can be concatenated into ONE model. False when there is nothing to build.
bool BuildRoadLod(const ResolvedRoad& road, const std::function<float(float, float)>& groundY, size_t variantSeed,
                  Poseidon::Asset::Formats::MLOD::WriteLod& lodOut)
{
    namespace Fmt = Poseidon::Asset::Formats;

    // Densified to at most 2 m between centreline points: the strip is draped vertex by vertex,
    // and the terrain between two draped vertices is not the straight line between them.
    std::vector<float> points;
    std::vector<float> halfWidths; // RFG-134: per point (rivers vary along their length)
    {
        const std::vector<float>& source = road.points;
        const size_t sourceCount = source.size() / 3;
        if (sourceCount < 2)
            return false;
        const float defaultWidth = (road.width > 0.1f) ? road.width : 6.0f;
        const bool perPoint = road.pointWidths.size() == sourceCount;
        const auto widthAt = [&](size_t i)
        { return perPoint && road.pointWidths[i] > 0.1f ? road.pointWidths[i] : defaultWidth; };
        points.reserve(source.size() * 2);
        for (size_t i = 0; i < sourceCount; ++i)
        {
            if (i > 0)
            {
                const float dx = source[i * 3 + 0] - source[(i - 1) * 3 + 0];
                const float dz = source[i * 3 + 2] - source[(i - 1) * 3 + 2];
                const int steps = std::max(1, static_cast<int>(std::ceil(std::sqrt(dx * dx + dz * dz) / 2.0f)));
                for (int k = 1; k < steps; ++k)
                {
                    const float t = static_cast<float>(k) / static_cast<float>(steps);
                    for (int c = 0; c < 3; ++c)
                        points.push_back(source[(i - 1) * 3 + c] + (source[i * 3 + c] - source[(i - 1) * 3 + c]) * t);
                    halfWidths.push_back(0.5f * (widthAt(i - 1) + (widthAt(i) - widthAt(i - 1)) * t));
                }
            }
            for (int c = 0; c < 3; ++c)
                points.push_back(source[i * 3 + c]);
            halfWidths.push_back(0.5f * widthAt(i));
        }
    }
    const size_t count = points.size() / 3;

    // The authored default. Everon's roads that set `Width` cluster on 6-8 m; a road
    // that leaves it unset gets the commonest value rather than a zero-area ribbon.
    const float width = (road.width > 0.1f) ? road.width : 6.0f;
    const float halfWidth = 0.5f * width;

    Fmt::MLOD::WriteLod lod;
    lod.resolution = 1.0f;
    lod.points.reserve(count * 3);
    lod.normals.reserve(count * 3);
    lod.faces.reserve(count * 4);

    std::vector<float> distance(count, 0.0f);
    for (size_t i = 1; i < count; ++i)
    {
        const float dx = points[i * 3 + 0] - points[(i - 1) * 3 + 0];
        const float dz = points[i * 3 + 2] - points[(i - 1) * 3 + 2];
        distance[i] = distance[i - 1] + std::sqrt(dx * dx + dz * dz);
    }

    for (size_t i = 0; i < count; ++i)
    {
        // The mitre direction: the average of the segments meeting at this point, so
        // an interior vertex is shared by both quads and the ribbon has no seam. A
        // real mitre would also widen the offset by 1/cos(half-angle); at Everon's
        // curvature that correction is under a centimetre and is left out.
        float dx = 0.0f, dz = 0.0f;
        if (i + 1 < count)
        {
            dx += points[(i + 1) * 3 + 0] - points[i * 3 + 0];
            dz += points[(i + 1) * 3 + 2] - points[i * 3 + 2];
        }
        if (i > 0)
        {
            dx += points[i * 3 + 0] - points[(i - 1) * 3 + 0];
            dz += points[i * 3 + 2] - points[(i - 1) * 3 + 2];
        }
        const float length = std::sqrt(dx * dx + dz * dz);
        if (length > 1e-4f)
        {
            dx /= length;
            dz /= length;
        }
        else
        {
            dx = 1.0f;
            dz = 0.0f;
        }
        // Perpendicular in the ground plane.
        const float half = road.river ? halfWidths[i] : halfWidth;
        const float nx = -dz * half;
        const float nz = dx * half;
        const float cx = points[i * 3 + 0], cz = points[i * 3 + 2];
        for (const float side : {1.0f, 0.0f, -1.0f}) // left, centre, right
        {
            Fmt::MLOD::WritePoint point;
            const float x = cx + side * nx, z = cz + side * nz;
            // RFG-134: a river is a level water surface across its width, at its centreline
            // height. The banks cover its edges: Reforger's authored Width is the full ribbon,
            // and at the matched Workbench pose only the part below the banks shows (lifting
            // the edges onto the ground drew a 7 m river ~2.5x wider than Reforger's frame).
            const float y = road.river ? points[i * 3 + 1] : groundY(x, z) + road.liftM;
            point.position = {x, y, z};
            lod.points.push_back(point);
            // ONE NORMAL PER POINT, indexed by the point index, exactly as the `.xob`
            // converter writes them. A single shared normal with every corner indexing 0
            // is a legal MLOD and loads without complaint -- and the section it produces
            // draws untextured, which is a much harder thing to see than a failure.
            //
            // And it points DOWN in the file, which is what an upward-facing surface
            // looks like here: `MeshBuild.cpp:44` negates every normal on the way to the
            // vertex buffer, and `shading.wgsl` then takes `max(dot(N, -sun), 0)`. A road
            // written with +Y gets no sun term at all AND samples the sky irradiance from
            // the darkest point of the dome -- which is the whole of "the roads are
            // black". The `.xob` path reaches the same convention from the other side,
            // via `fixOrientation`.
            lod.normals.push_back({0.0f, -1.0f, 0.0f});
        }
    }

    // Upper envelope. Each quad is checked against the terrain at its centre and edge
    // midpoints; where the ground rises above the quad's own interpolation there, its corners
    // are raised by the shortfall. Draping corners alone left whole stretches under a convex
    // terrain cell -- a run of the strip vanishing behind a straight triangle edge.
    //
    // RFG-134: never for a river. Its surface is level water and its banks are MEANT to cover
    // its edges (measured on Everon: banks 0.4 m above the spline at 1.5 m out, 1.4 m at 4.5 m);
    // raising the strip onto them drew every river at its full authored Width.
    if (!road.river)
    {
        std::vector<float> raise(lod.points.size(), 0.0f);
        const auto at = [&](size_t index)
        {
            const auto& p = lod.points[index].position;
            return std::array<float, 3>{p.x, p.y, p.z};
        };
        for (size_t i = 0; i + 1 < count; ++i)
            for (size_t c = 0; c < 2; ++c)
            {
                const size_t a = i * 3 + c, b = i * 3 + c + 1, d = (i + 1) * 3 + c, e = (i + 1) * 3 + c + 1;
                float shortfall = 0.0f;
                for (const auto& [s, t] : {std::pair{0.5f, 0.5f}, std::pair{0.5f, 0.0f}, std::pair{0.5f, 1.0f},
                                           std::pair{0.0f, 0.5f}, std::pair{1.0f, 0.5f}})
                {
                    // Bilinear over the quad (s across, t along) -- what the two triangles give
                    // to within their shared diagonal.
                    const auto lerp = [](const auto& p, const auto& q, float k)
                    {
                        return std::array<float, 3>{p[0] + (q[0] - p[0]) * k, p[1] + (q[1] - p[1]) * k,
                                                    p[2] + (q[2] - p[2]) * k};
                    };
                    const auto near = lerp(at(a), at(b), s), far = lerp(at(d), at(e), s);
                    const auto mid = lerp(near, far, t);
                    shortfall = std::max(shortfall, groundY(mid[0], mid[2]) - mid[1]);
                }
                for (const size_t v : {a, b, d, e})
                    raise[v] = std::max(raise[v], shortfall);
            }
        for (size_t v = 0; v < lod.points.size(); ++v)
            lod.points[v].position.y += raise[v];
    }

    // A road without a texture (dirt tracks, and any material that resolves to no colour
    // texture) would otherwise draw with the white untextured fallback across metres of
    // landscape: a flat dirt-grey constant through `enfc|` (RFG-039) instead.
    std::string texture = road.texture.empty() ? "enfc|0.40,0.35,0.29" : road.texture;
    static const bool roadOpacity = [] {
        const char* value = std::getenv("POSEIDON_ROAD_OPACITY");
        return !(value && value[0] == '0');
    }();
    if (!road.texture.empty() && !road.opacity.empty() && roadOpacity)
        texture = "enfa|" + road.opacity + "|" + texture;
    if (!road.texture.empty() && road.tinted && Poseidon::Enfusion::LayerTintEnabled())
        texture = Poseidon::Enfusion::MakeLayerTintName(road.tint, texture);

    const int versions = std::max(1, road.versions);
    const float slice = 1.0f / static_cast<float>(versions);
    const float u0 = slice * static_cast<float>(variantSeed % static_cast<size_t>(versions));
    const float uc = u0 + 0.5f * slice, u1 = u0 + slice;
    // V per metre of length. Without a TilingV, every 2 x width as before.
    const float vPerMetre = road.tilingV > 0.0f ? road.tilingV / width : 1.0f / (2.0f * width);

    for (size_t i = 0; i + 1 < count; ++i)
    {
        const float v0 = distance[i] * vPerMetre;
        const float v1 = distance[i + 1] * vPerMetre;
        const int32_t base = static_cast<int32_t>(i) * 3;
        // Two quads across: left-centre and centre-right. Each in the ring order the
        // single-quad strip used (near-left, near-right, far-right, far-left), which is
        // the engine's front face here even though the corner cross product comes out
        // negative on Y -- reversing it hides every road behind backface culling while
        // its shadow stays. The arithmetic was measured against the picture and lost.
        struct Quad
        {
            int32_t point[4];
            float u[4];
        };
        const Quad quads[2] = {{{base, base + 1, base + 4, base + 3}, {u0, uc, uc, u0}},
                               {{base + 1, base + 2, base + 5, base + 4}, {uc, u1, u1, uc}}};
        const float v[4] = {v0, v0, v1, v1};
        const int triangle[2][3] = {{0, 1, 2}, {0, 2, 3}};
        for (const Quad& quad : quads)
            for (const auto& corners : triangle)
            {
                Fmt::MLOD::WriteFace face;
                face.vertexCount = 3;
                face.texture = texture;
                face.material = road.material;
                for (int c = 0; c < 3; ++c)
                {
                    face.vertices[c].point = quad.point[corners[c]];
                    face.vertices[c].normal = quad.point[corners[c]];
                    face.vertices[c].u = quad.u[corners[c]];
                    face.vertices[c].v = v[corners[c]];
                }
                lod.faces.push_back(face);
            }
    }
    lodOut = std::move(lod);
    return true;
}

std::shared_ptr<Poseidon::Model::Model> ModelFromRoadLod(Poseidon::Asset::Formats::MLOD::WriteLod&& lod,
                                                         const std::string& name)
{
    namespace Fmt = Poseidon::Asset::Formats;
    Fmt::MLOD::WriteModel model;
    model.lods.push_back(std::move(lod));

    const std::vector<char> buffer = Fmt::MLODWriter::writeToBuffer(model);
    if (buffer.empty())
        return nullptr;
    auto parsed = std::make_shared<Poseidon::Model::Model>(
        Fmt::MLODLoader::loadFromBuffer(buffer.data(), static_cast<int>(buffer.size()), name));
    if (parsed->lodLevels.empty())
        return nullptr;
    return parsed;
}

std::shared_ptr<Poseidon::Model::Model> BuildRoadModel(const ResolvedRoad& road,
                                                       const std::function<float(float, float)>& groundY,
                                                       size_t variantSeed, const std::string& name)
{
    Poseidon::Asset::Formats::MLOD::WriteLod lod;
    if (!BuildRoadLod(road, groundY, variantSeed, lod))
        return nullptr;
    return ModelFromRoadLod(std::move(lod), name);
}

/// RFG-013: one `.xob` in the archives -> one shape the engine can draw.
///
/// The hop through MLOD in memory is deliberate. A direct XobModel -> Model builder
/// would have to reimplement the loader's vertex merge, section building, UV-set
/// handling and winding bookkeeping, and then keep them in step with the loader
/// forever; `writeToBuffer` / `loadFromBuffer` are pure memory, so the round trip
/// costs one serialise plus one parse per DISTINCT model and buys all of that.
/// Nothing is written to disk.
//! RFG-097: the model half of BuildShapeFromXob, on its own so the object stream's cold
//! path (ModelCache) can build a native model by NAME when a placement far from the
//! start comes into range. Everything about how a `.xob` becomes a Model lives here.
std::shared_ptr<Poseidon::Model::Model> BuildModelFromXob(const EnfusionMount& mount, const std::string& xobPath,
                                                          std::string& why)
{
    namespace Enf = Poseidon::Asset::Formats::Enfusion;
    namespace Fmt = Poseidon::Asset::Formats;

    // RFG-121: a mesh key may carry the placing prefab's material remap (enfm|...|<xob>).
    std::vector<std::pair<std::string, std::string>> materialRemap;
    std::vector<float> lodFactors; // RFG-182
    const std::string xobFile = Enf::SplitRemappedMeshKey(xobPath, &materialRemap, &lodFactors);
    std::vector<uint8_t> bytes;
    if (!mount.Read(xobFile, bytes))
    {
        why = "not in any archive";
        return nullptr;
    }
    Enf::ConvertOptions options;
    options.materialRemap = std::move(materialRemap);
    options.lodFactors = std::move(lodFactors);
    // Both corrections ON. They are opt-in flags in the tool because that is where
    // the A/B lives; for a world that has to look right there is no argument for
    // either default. Orientation is an XOR PAIR -- negate the normal AND swap the
    // winding -- and half of it is worse than none. Origin writes autocenter=0, and
    // without it Landscape::AddObject offsets every object by its own bounding
    // centre, which sinks a tree by half its height.
    options.fixOrientation = true;
    options.fixOrigin = true;
    // RFG-022: keep the authored LOD spacing. Reforger ladders span 1:500 in screen
    // coverage and their last level is a four-triangle impostor; numbering the levels
    // 1..5 brings that impostor in to a few tens of metres, which reads as a forest of
    // flat cards.
    options.lodFromThreshold = true;
    // RFG-103: and in the threshold's own unit, screen-height coverage. The engine selects a
    // level once distance * lodInvWidth * tan(halfFovX) passes its resolution; with
    // lodInvWidth = lodCoef * 2 / width that reaches coverage c of a diameter-D model at
    // resolution lodCoef * D / (height * c). Calibrated at the reference camera the bench
    // and default config use (lodCoef 10, 1080 lines); other widths and lodCoef settings then
    // scale these models exactly as they scale the engine's own. POSEIDON_XOB_LOD_COVERAGE=0
    // restores the RFG-022 ratio ladder for the A/B.
    {
        const char* env = std::getenv("POSEIDON_XOB_LOD_COVERAGE");
        options.lodCoverageScale = (env && env[0] == '0' && env[1] == '\0') ? 0.0f : 10.0f / 1080.0f;
        // RFG-111: Enfusion's measured triangle/pixel rule in place of the template thresholds.
        // POSEIDON_XOB_LOD_TPP overrides K (0 = the RFG-103 threshold reading).
        const char* tpp = std::getenv("POSEIDON_XOB_LOD_TPP");
        options.lodTrianglesPerPixel = tpp ? static_cast<float>(std::atof(tpp)) : 0.8f;
    }
    // RFG-072: BOTH UV sets. A `MatPBRMulti` paints its GLOBAL_MASK in the `.xob`'s second
    // stream (`UVSrcGlobalMaps "UV set 2"`), and without this block the mask sampled the
    // first -- the metre-scale tiling unwrap, u[-16..32] on Church_01's walls -- and
    // repeated ~47 times across the wall as dark patches. The exporter has had the flag
    // since AST-011C; the native path never set it, so no native model had a `uv1`.
    options.secondUv = true;
    options.preserveTangentFrame = Enf::XobAuthoredTangentPreviewEnabled();
    // The native path has no texture baker, so the `.xob`'s own material paths are
    // written and the models draw untextured until the material side lands.
    Fmt::MLOD::WriteModel model;
    Enf::ConvertStats stats;
    const MountMaterialSink sink(mount);
    if (!Enf::ConvertXob(bytes, options, &sink, xobFile, model, stats, why))
        return nullptr;

    // RFG-040: does the material path survive the trip? A section with no surface
    // material cannot reach `_materialBindings`, and that is the table the renderer
    // resolves a NORMAL MAP out of -- so "no normals on Reforger models" and "sections
    // report mat '(none)'" are one question, asked at two ends of the same chain. Count
    // it at the point the model leaves the converter, before MLOD can be blamed.
    {
        // Atomic: this runs on the streaming workers and the load's task pool too.
        static std::atomic<int> reportedMat{0};
        if (!model.lods.empty() && reportedMat.fetch_add(1, std::memory_order_relaxed) < 3)
        {
            size_t withMaterial = 0, withTexture = 0;
            for (const auto& face : model.lods[0].faces)
            {
                withMaterial += face.material.empty() ? 0 : 1;
                withTexture += face.texture.empty() ? 0 : 1;
            }
            LOG_INFO(World, "Enfusion native load: converter gave '{}' {} faces, {} with a material, {} with a texture",
                     xobPath, model.lods[0].faces.size(), withMaterial, withTexture);
        }
    }

    const std::vector<char> buffer = Fmt::MLODWriter::writeToBuffer(model);
    if (buffer.empty())
    {
        why = "MLOD writer produced nothing";
        return nullptr;
    }
    auto parsed = std::make_shared<Poseidon::Model::Model>(
        Fmt::MLODLoader::loadFromBuffer(buffer.data(), static_cast<int>(buffer.size()), xobPath,
                                      options.preserveTangentFrame ? &model.tangentFrames : nullptr));
    // A versioned producer mark prevents older/generated cached frames qualifying.
    // Serialized Model::Vertex already retains the optional axes; no blob layout change.
    if (options.preserveTangentFrame) Enf::MarkXobAuthoredTangentProducer(*parsed);
    if (parsed->lodLevels.empty())
    {
        why = "MLOD loader produced no levels";
        return nullptr;
    }
    return parsed;
}

//! The ShapeBank half of BuildShapeFromXob: MAIN THREAD ONLY (bank insert, texture and
//! material banks). BuildModelFromXob is the half that may run on workers.
//! `preadapted`: the model already converted with its bank tables (ConvertModelsOnPool); the
//! bank adopts it. Null converts in place, as before.
LODShapeWithShadow* InstallShapeFromXobModel(const std::string& xobPath, std::shared_ptr<Poseidon::Model::Model> parsed,
                                             std::string& why, LODShapeWithShadow* preadapted = nullptr)
{
    std::unique_ptr<LODShapeWithShadow> adopted(preadapted);
    if (!parsed)
        return nullptr;
    // The name is only a cache key here -- no file is opened, because the parsed
    // model is handed in.
    Poseidon::ShapeBank::WorldModelScope worldModel(Poseidon::Shapes); // RFG-099
    LODShapeWithShadow* shape =
        Poseidon::Shapes.NewFromModel(xobPath.c_str(), false, true, parsed, nullptr, adopted.release());
    if (shape == nullptr)
    {
        why = "ShapeBank refused the model";
        return shape;
    }
    // RFG-023 replaced an earlier attempt here: building a merged texture and
    // swapping it onto the shape with Shape::RegisterTexture. That does NOT work --
    // measured, the section keeps pointing at the entry it had ("same pointer: yes")
    // -- so the merge moved into the texture source, named through `enfa|`, where
    // the engine's own path uploads and classifies it.

    // What the DRAW path will see per section: its material and its alpha class.
    // The engine routes alpha by material family, not by texture histogram (see
    // ShapeDraw's own note), so "no material" and "wrong class" are the two answers
    // and they are not the same bug.
    {
        static int reportedSec = 0;
        // RFG-073: the section report was pinned to "betula" while the leaf cutout was
        // being chased, and stayed pinned. Every building question since then -- which
        // material a church wall actually carries, whether a section merged into a decal
        // -- ran into "the church never appears in any section line" and was read as
        // evidence about the church. It was evidence about this filter.
        // POSEIDON_REFORGER_LOG_SECTIONS=<substring> chooses the model; unset keeps the
        // old default so the log does not grow by 1,248 models.
        static const std::string sectionFilter = []
        {
            const char* v = std::getenv("POSEIDON_REFORGER_LOG_SECTIONS");
            return LowerCopy((v != nullptr && *v != 0) ? v : "betula");
        }();
        if (reportedSec < 6 && LowerCopy(xobPath).find(sectionFilter) != std::string::npos && shape->NLevels() > 0)
        {
            ++reportedSec;
            const Shape* level = shape->Level(0);
            std::string report;
            for (int i = 0; level != nullptr && i < level->NSections() && i < 8; ++i)
            {
                const ShapeSection& sec = level->GetSection(i);
                const char* mat = sec.surfMat.IsNull() ? nullptr : sec.surfMat->GetName().Data();
                Texture* tex = sec.properties.GetTexture();
                report += (report.empty() ? "" : " | ") + std::to_string(i) + ": mat '" +
                          (mat != nullptr && *mat != 0 ? mat : "(none)") + "' tex '" +
                          (tex != nullptr && tex->Name() != nullptr ? tex->Name() : "(none)") + "'";
                // Deliberately NOT GetAlphaClass() here: asking before the texture has
                // a source used to pin it to Opaque forever (RFG-024), and a
                // diagnostic that changes what it measures is worse than none.
            }
            LOG_INFO(World, "Enfusion native load: sections of '{}' -- {}", xobPath, report);
        }
    }

    // The LOD ladder as the engine sees it. A tree that draws as a flat card at
    // forty metres is either a cutout that did not punch or the WRONG LEVEL, and
    // those look identical from outside.
    {
        static int reportedLod = 0;
        if (reportedLod < 4 && LowerCopy(xobPath).find("betula") != std::string::npos)
        {
            ++reportedLod;
            std::string ladder;
            for (int i = 0; i < shape->NLevels(); ++i)
            {
                const Shape* lvl = shape->Level(i);
                ladder += (ladder.empty() ? "" : ", ") + std::to_string(i) + ": res " +
                          std::to_string(shape->Resolution(i)) + " tris " +
                          std::to_string(lvl != nullptr ? lvl->NFaces() : -1);
            }
            LOG_INFO(World, "Enfusion native load: LOD ladder for '{}' -- {}", xobPath, ladder);
        }
    }

    // RFG-038: every distinct texture a built shape actually binds, counted once.
    // "Many buildings are white and untextured" cannot be checked against the
    // untextured-section warning -- that fires only when a section binds NOTHING, and
    // all 166 of those were roads. A wrong texture is bound, not absent, so the list
    // of what IS bound is the only thing that can name it.
    if (POSEIDON_GETENV_ONCE("POSEIDON_REFORGER_TEXTURE_CENSUS") != nullptr && shape->NLevels() > 0)
    {
        static std::map<std::string, size_t> census;
        static size_t shapesSeen = 0;
        const Shape* level = shape->Level(0);
        for (int i = 0; level != nullptr && i < level->NSections(); ++i)
        {
            Texture* tex = level->GetSection(i).properties.GetTexture();
            ++census[tex != nullptr && tex->Name() != nullptr ? tex->Name() : "(none)"];
        }
        if (++shapesSeen % 200 == 0)
        {
            std::vector<std::pair<size_t, std::string>> ranked;
            for (const auto& [path, count] : census)
                ranked.emplace_back(count, path);
            std::sort(ranked.begin(), ranked.end(), std::greater<>());
            for (size_t i = 0; i < ranked.size() && i < 40; ++i)
                LOG_INFO(World, "Enfusion texture census: {}x '{}'", ranked[i].first, ranked[i].second);
        }
    }

    // What the model asks the renderer for, said once. "The trees are white" has two
    // very different causes -- the faces name nothing, or they name something that
    // will not open -- and they want opposite fixes.
    static int reported = 0;
    if (reported < 3 && shape->NLevels() > 0)
    {
        ++reported;
        const Shape* level = shape->Level(0);
        std::string first;
        if (level != nullptr && level->NTextures() > 0 && level->GetTexture(0) != nullptr)
            first = level->GetTexture(0)->Name();
        LOG_INFO(World, "Enfusion native load: '{}' level 0 has {} sections, {} textures, first '{}'", xobPath,
                 level != nullptr ? level->NSections() : -1, level != nullptr ? level->NTextures() : -1,
                 first.empty() ? "(none)" : first);
    }
    return shape;
}

LODShapeWithShadow* BuildShapeFromXob(const EnfusionMount& mount, const std::string& xobPath, std::string& why)
{
    return InstallShapeFromXobModel(xobPath, BuildModelFromXob(mount, xobPath, why), why);
}

//! PERF (2026-10-14): converts `models[i]` (installed as `names[i]`) with their bank tables
//! ahead of the install, the conversion itself on the pool. The split is the object
//! streamer's (SIM-807): the tables -- every texture and material bank call -- are built here,
//! on the main thread and in model order, and only the tables-mode conversion, which makes no
//! bank calls, runs on workers. For an MLOD model that is the whole conversion (its tail has
//! no proxies and stays inside it), so the shape the bank adopts is the one it would have
//! built. Entries the pool cannot convert stay null and convert in place.
//! POSEIDON_PART_POOL_ADAPT=0 converts every part and road in place.
//! ROAD-PHASES: where a call's time went -- the serial bank tables vs the pool conversion
//! (wall, and the summed work of the workers).
struct PoolConvertTiming
{
    double tablesMs = 0.0;
    double poolMs = 0.0;
    double workMs = 0.0;
};

std::vector<std::unique_ptr<LODShapeWithShadow>>
ConvertModelsOnPool(const std::vector<std::string>& names,
                    const std::vector<std::shared_ptr<Poseidon::Model::Model>>& models,
                    PoolConvertTiming* timing = nullptr)
{
    const auto tStart = std::chrono::steady_clock::now();
    namespace Adapter = Poseidon::Model::ShapeAdapter;
    std::vector<std::unique_ptr<LODShapeWithShadow>> out(models.size());
    static const bool enabled = []
    {
        const char* v = std::getenv("POSEIDON_PART_POOL_ADAPT");
        return !(v && v[0] == '0');
    }();
    Poseidon::TaskPool* pool = Poseidon::GetGlobalTaskPool();
    if (!enabled || pool == nullptr || models.size() < 2)
        return out;
    std::vector<Adapter::AdapterBankTables> tables(models.size());
    std::vector<uint8_t> wanted(models.size(), 0);
    for (size_t i = 0; i < models.size(); ++i)
    {
        Poseidon::Model::Model* model = models[i].get();
        if (model == nullptr || model->sourceFormat != "MLOD" || model->lodLevels.empty() ||
            Poseidon::Shapes.Find(names[i].c_str(), false, true) != nullptr)
            continue;
        bool sp3x = true;
        for (const auto& lod : model->lodLevels)
            sp3x = sp3x && lod.sourceEncoding == "SP3X";
        if (sp3x)
            continue; // the bank sends an all-SP3X MLOD down its legacy loader
        // The adapter names the shape from sourcePath: the bank's lowered, 127-character key.
        std::string low = names[i].substr(0, 127);
        for (char& c : low)
            if (c >= 'A' && c <= 'Z')
                c = static_cast<char>(c - 'A' + 'a');
        model->sourcePath = low;
        Adapter::BuildAdapterBankTables(*model, tables[i]);
        wanted[i] = 1;
    }
    const auto tTables = std::chrono::steady_clock::now();
    std::atomic<int64_t> workUs{0};
    pool->ParallelFor(static_cast<uint32_t>(models.size()),
                      [&](uint32_t start, uint32_t end)
                      {
                          const auto t0 = std::chrono::steady_clock::now();
                          for (uint32_t i = start; i < end; ++i)
                          {
                              if (!wanted[i])
                                  continue;
                              try
                              {
                                  out[i].reset(Adapter::convertToLODShape(*models[i], false, &tables[i],
                                                                          /*finishTail=*/false));
                              }
                              catch (...)
                              {
                                  out[i].reset();
                              }
                          }
                          workUs.fetch_add(std::chrono::duration_cast<std::chrono::microseconds>(
                                               std::chrono::steady_clock::now() - t0)
                                               .count(),
                                           std::memory_order_relaxed);
                      });
    if (timing)
    {
        const auto tEnd = std::chrono::steady_clock::now();
        timing->tablesMs = std::chrono::duration<double, std::milli>(tTables - tStart).count();
        timing->poolMs = std::chrono::duration<double, std::milli>(tEnd - tTables).count();
        timing->workMs = double(workUs.load()) / 1000.0;
    }
    return out;
}
} // namespace

namespace
{
//! RFG-097: the ModelCache's route to a native `.xob` by name (see ModelCache::SetExternalLoader).
std::shared_ptr<Poseidon::Model::Model> LoadXobModelForCache(const std::string& path, std::string& why)
{
    const EnfusionMount& mount = EnfusionMount::Instance();
    if (!mount.IsOpen())
    {
        why = "Enfusion archives are not mounted";
        return nullptr;
    }
    return BuildModelFromXob(mount, path, why);
}
} // namespace

// RFG-187: the native world's own place on Earth. Reforger puts the sun from the world's
// `TimeAndWeatherManager_<World>.et` (Everon: Latitude 47.685, Longitude -27.311); OP used the OFP
// default of 40 N for every world, so at the same hour the sun stood higher and elsewhere -- a
// matched parity pose had its lit and shaded walls swapped. Read at load, applied by
// World::ParseCfgWorld, which runs after the landscape. POSEIDON_ENFUSION_GEO=0 = the old 40 N.
namespace
{
struct EnfusionGeo
{
    bool valid = false;
    float latitudeDeg = 0.0f;
    float longitudeDeg = 0.0f;
};
EnfusionGeo GEnfusionGeo;

// `<Key> <number>` at the entity's top level of one `.et`, walking up its prefab parents.
bool FindPrefabNumber(const EnfusionMount& mount, std::string path, const char* key, float& out)
{
    for (int depth = 0; depth < 8 && !path.empty(); ++depth)
    {
        std::vector<uint8_t> blob;
        if (!mount.Read(path, blob))
            return false;
        const std::string text(reinterpret_cast<const char*>(blob.data()), blob.size());
        const std::string needle = std::string("\n ") + key + " ";
        if (const size_t at = text.find(needle); at != std::string::npos)
        {
            out = std::strtof(text.c_str() + at + needle.size(), nullptr);
            return true;
        }
        const auto parsed = Poseidon::Asset::Material::ParseEmat(text);
        path = parsed.parentPath;
    }
    return false;
}

void ResolveEnfusionGeo(const EnfusionMount& mount, const std::string& worldDirectory)
{
    GEnfusionGeo = {};
    const char* env = std::getenv("POSEIDON_ENFUSION_GEO");
    if (env && env[0] == '0')
        return;
    // worlds/eden -> Eden (the prefab folders are capitalised; the mount reads case-insensitively
    // when it can, so try the authored spelling first).
    std::string name = worldDirectory.substr(worldDirectory.find_last_of("/\\") + 1);
    if (name.empty())
        return;
    name[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(name[0])));
    const std::string prefab = "Prefabs/World/Game/" + name + "/TimeAndWeatherManager_" + name + ".et";
    float lat = 0.0f, lon = 0.0f;
    if (FindPrefabNumber(mount, prefab, "Latitude", lat) && FindPrefabNumber(mount, prefab, "Longitude", lon))
    {
        GEnfusionGeo = {true, lat, lon};
        LOG_INFO(World, "Enfusion native load: RFG-187 geo from {}: latitude {:.3f}, longitude {:.3f}", prefab, lat, lon);
    }
    else
        LOG_INFO(World, "Enfusion native load: RFG-187 no geo prefab {} -- the world keeps its CfgWorlds latitude", prefab);
}
} // namespace

bool Poseidon::GetEnfusionWorldGeo(float& latitudeDeg, float& longitudeDeg)
{
    if (!GEnfusionGeo.valid)
        return false;
    latitudeDeg = GEnfusionGeo.latitudeDeg;
    longitudeDeg = GEnfusionGeo.longitudeDeg;
    return true;
}

bool Landscape::LoadEnfusionNative(const char* addonsDir, const char* worldDirectory, bool localPreview)
{
    // RFG-097: from here on a `.xob` name is loadable through the ShapeBank like any
    // other model name, which is what lets the object stream bring native placements
    // into range on its own.
    const auto& cliWorld = Poseidon::Foundation::AppConfig::Instance().GetReforgerWorld();
    const char* envWorld = std::getenv("POSEIDON_REFORGER_WORLD");
    selectedNativeWorld = worldDirectory && *worldDirectory ? worldDirectory :
        !cliWorld.empty() ? cliWorld : envWorld && *envWorld ? envWorld : "worlds/eden";
    ModelCache::SetExternalLoader(&LoadXobModelForCache);
    if (addonsDir == nullptr || *addonsDir == 0)
        return false;

    const DWORD start = Poseidon::Foundation::GlobalTickCount();
    size_t streamedTerrainRelativeTotal = 0; // RFG-097, reported at the end of the load
    float  maxBoundingCentreTotal = 0.0f;
    // RFG-066: a second load must not report the first one's materials.
    GColourCensus = ColourCensus();
    const EnfusionTerrain terrain = AssembleTerrain(addonsDir);
    if (!terrain.error.empty())
    {
        LOG_WARN(World, "Enfusion native load: {}", terrain.error);
        return false;
    }
    ResolveEnfusionGeo(EnfusionMount::Instance(), selectedNativeWorld);

    const TerrainDescriptor& d = terrain.descriptor;
    const float extent = d.WorldWidth();
    LOG_INFO(World,
             "Enfusion native load: '{}' {}x{} samples at {:.2f} m ({:.0f} m), {} tiles ({} failed), "
             "height = raw * {} + {}, assembled in {} ms",
             WantedWorld(), d.gridWidth, d.gridHeight, d.cellSize, extent, terrain.tilesFound, terrain.tilesFailed,
             d.heightScale, d.heightOffset, Poseidon::Foundation::GlobalTickCount() - start);

    // The engine's grids are powers of two. 2048 terrain cells over 12.8 km is 6.25 m,
    // matching what the converting exporter emits, so a native frame and a converted
    // one are the same resolution and can be compared directly.
    //
    // RFG-135: 4096 (3.125 m) by default against Reforger's own 2 m field -- at 6.25 m a 7 m
    // river channel or a road cut is a single sample wide, and the smoothed V floated the rivers.
    // Terrain GPU time measured unchanged at the river pose (CDLOD: 1.27-1.43 ms at 6.25 m,
    // 1.40-1.70 ms at 3.125 m, run noise); load +15 s. POSEIDON_REFORGER_TERRAIN_CELLS=2048 restores.
    static const int terrainRange = []
    {
        const char* v = std::getenv("POSEIDON_REFORGER_TERRAIN_CELLS");
        const int wanted = (v != nullptr && *v != 0) ? std::atoi(v) : 4096;
        for (int candidate : {8192, 4096, 2048})
            if (wanted >= candidate)
                return candidate;
        return 2048;
    }();
    // RFG-009: 1024 land cells, not 256. The surface index is ONE material per land
    // cell, so a 50 m cell paints fifty metres of ground with whichever material sat
    // under its centre -- visible as square patches from the air. 12.5 m is four times
    // finer in each axis and still an exact divisor of the terrain grid.
    // POSEIDON_REFORGER_LAND_CELLS overrides it for an A/B.
    static const int landRange = []
    {
        const char* v = std::getenv("POSEIDON_REFORGER_LAND_CELLS");
        const int wanted = (v != nullptr && *v != 0) ? std::atoi(v) : 1024;
        // Must divide the terrain grid exactly and be a power of two.
        for (int candidate : {2048, 1024, 512, 256, 128})
            if (wanted >= candidate)
                return candidate;
        return 256;
    }();
    const float terrainGrid = extent / static_cast<float>(terrainRange);
    const float landGrid = extent / static_cast<float>(landRange);

    ProgressReset();
    ProgressStart(RString("Loading world"));
    Init();
    // No tide, for the same reason every other foreign world switches it off: these
    // coasts are authored against a sea at exactly zero.
    _tidal = false;
    Dim(landRange, landRange, terrainRange, terrainRange, landGrid);
    FlushCache();

    // Point-sampled, not filtered. A bilinear resample would look smoother and would
    // also invent heights the source does not have; for a first native frame the
    // question is whether the SHAPE arrives, and point sampling answers it without a
    // second thing to be wrong about.
    const uint32_t gridW = d.gridWidth;
    const uint32_t gridH = d.gridHeight;
    // RFG-135: finer than the default grid, the source is sampled bilinearly -- at 3.125 m over
    // a 2 m field, point sampling moves every bank and cut by up to a metre.
    if (terrainRange > 2048)
    {
        const float scaleX = static_cast<float>(gridW - 1) / static_cast<float>(terrainRange);
        const float scaleZ = static_cast<float>(gridH - 1) / static_cast<float>(terrainRange);
        const auto raw = [&](uint32_t sx, uint32_t sz)
        {
            return static_cast<float>(
                terrain.heights[static_cast<size_t>(std::min(sz, gridH - 1)) * gridW + std::min(sx, gridW - 1)]);
        };
        for (int z = 0; z < terrainRange; ++z)
        {
            const float fz = static_cast<float>(z) * scaleZ;
            const uint32_t z0 = static_cast<uint32_t>(fz);
            const float tz = fz - static_cast<float>(z0);
            for (int x = 0; x < terrainRange; ++x)
            {
                const float fx = static_cast<float>(x) * scaleX;
                const uint32_t x0 = static_cast<uint32_t>(fx);
                const float tx = fx - static_cast<float>(x0);
                const float top = raw(x0, z0) + (raw(x0 + 1, z0) - raw(x0, z0)) * tx;
                const float bottom = raw(x0, z0 + 1) + (raw(x0 + 1, z0 + 1) - raw(x0, z0 + 1)) * tx;
                SetData(x, z, (top + (bottom - top) * tz) * d.heightScale + d.heightOffset);
            }
        }
    }
    else
    for (int z = 0; z < terrainRange; ++z)
    {
        const uint32_t srcZ = std::min<uint32_t>(
            gridH - 1, static_cast<uint32_t>(static_cast<float>(z) * static_cast<float>(gridH - 1) /
                                             static_cast<float>(terrainRange)));
        for (int x = 0; x < terrainRange; ++x)
        {
            const uint32_t srcX = std::min<uint32_t>(
                gridW - 1, static_cast<uint32_t>(static_cast<float>(x) * static_cast<float>(gridW - 1) /
                                                 static_cast<float>(terrainRange)));
            const uint16_t raw = terrain.heights[static_cast<size_t>(srcZ) * gridW + srcX];
            SetData(x, z, static_cast<float>(raw) * d.heightScale + d.heightOffset);
        }
    }
    ProgressRefresh();

    // Geography is derived, not read: Enfusion carries none of OFP's per-cell AI
    // hints. InitGeography() below computes what it can from the heightfield, which
    // is gradient and water; the forest and road bits stay zero, and AI pathing on a
    // natively loaded world is therefore worse than on a converted one. Named rather
    // than hidden.
    // RFG-006: the surface index per land cell, point-sampled at the cell centre out
    // of the 1 m TMAT mask. A land cell is 50 m, so this picks one of 2,500 authored
    // square metres and calls it the cell -- a reduction the single-index terrain path
    // forces, and the same one the converting exporter makes.
    std::vector<int> histogram(d.materials.size() + 1, 0);
    for (int z = 0; z < landRange; ++z)
    {
        for (int x = 0; x < landRange; ++x)
        {
            _geography(x, z) = GeographyInfo{};
            int index = 0;
            if (terrain.materialEdge > 0)
            {
                const uint32_t mx = std::min<uint32_t>(
                    terrain.materialEdge - 1,
                    static_cast<uint32_t>((static_cast<float>(x) + 0.5f) *
                                          static_cast<float>(terrain.materialEdge) /
                                          static_cast<float>(landRange)));
                const uint32_t mz = std::min<uint32_t>(
                    terrain.materialEdge - 1,
                    static_cast<uint32_t>((static_cast<float>(z) + 0.5f) *
                                          static_cast<float>(terrain.materialEdge) /
                                          static_cast<float>(landRange)));
                const uint8_t sample = terrain.materials[static_cast<size_t>(mz) * terrain.materialEdge + mx];
                if (sample != 0xFF && sample < d.materials.size())
                    index = sample;
            }
            _tex(x, z) = static_cast<short>(index);
            if (static_cast<size_t>(index) < histogram.size())
                ++histogram[index];
        }
    }

    // RFG-PBR: the surface map the terrain shader blends, point-sampled at texel centres out of the
    // 1 m masks onto a 4096 grid (3.1 m on Everon; 16 MB on the GPU as R8). The land cell keeps its
    // single index above for everything that wants one (clutter, AI, the rain medium).
    _enfusionSurfaceMap.clear();
    _enfusionSurfaceEdge = 0;
    if (terrain.materialEdge > 0)
    {
        const int edge = static_cast<int>(std::min<uint32_t>(terrain.materialEdge, 4096));
        _enfusionSurfaceMap.assign(static_cast<size_t>(edge) * edge, 0);
        for (int z = 0; z < edge; ++z)
        {
            const uint32_t mz = std::min<uint32_t>(
                terrain.materialEdge - 1,
                static_cast<uint32_t>((z + 0.5) * terrain.materialEdge / edge));
            for (int x = 0; x < edge; ++x)
            {
                const uint32_t mx = std::min<uint32_t>(
                    terrain.materialEdge - 1,
                    static_cast<uint32_t>((x + 0.5) * terrain.materialEdge / edge));
                const uint8_t sample = terrain.materials[static_cast<size_t>(mz) * terrain.materialEdge + mx];
                _enfusionSurfaceMap[static_cast<size_t>(z) * edge + x] =
                    sample != 0xFF && sample < d.materials.size() ? sample : 0;
            }
        }
        _enfusionSurfaceEdge = edge;
    }
    // POSEIDON_ENFUSION_PROBE="x,z;x,z": the authored surface at those world points, from the
    // 1 m masks -- to name the ground in a capture before reasoning about how it renders.
    if (const char* probe = std::getenv("POSEIDON_ENFUSION_PROBE"); probe != nullptr && terrain.materialEdge > 0)
    {
        const float metresPerTexel = extent / static_cast<float>(terrain.materialEdge);
        for (const char* p = probe; *p != 0;)
        {
            char* end = nullptr;
            const float px = std::strtof(p, &end);
            if (end == p || *end != ',')
                break;
            const float pz = std::strtof(end + 1, &end);
            const uint32_t mx = std::min<uint32_t>(terrain.materialEdge - 1, static_cast<uint32_t>(std::max(px, 0.0f) / metresPerTexel));
            const uint32_t mz = std::min<uint32_t>(terrain.materialEdge - 1, static_cast<uint32_t>(std::max(pz, 0.0f) / metresPerTexel));
            const uint8_t m = terrain.materials[static_cast<size_t>(mz) * terrain.materialEdge + mx];
            LOG_INFO(World, "Enfusion probe [{:.0f} {:.0f}]: surface {} {}", px, pz, m,
                     m < d.materials.size() ? d.materials[m] : std::string("(none)"));
            p = (*end == ';') ? end + 1 : end;
            if (*end == 0)
                break;
        }
    }
    _enfusionTilePrefix = terrain.tilePrefix;
    _enfusionTilesX = static_cast<int>(terrain.tilesX);

    // The palette itself. The names resolve to nothing yet -- they are `.emat` paths
    // INSIDE the archives, and the engine's file layer cannot open a `.pak` -- so the
    // ground still draws in the fallback. What is right now is the INDEX per cell,
    // which is what the next step needs and what a wrong palette read would ruin
    // silently: entry 0 of a TMAT palette is the lowest index present, not the base
    // layer, and taking it renders Everon as 41% dirt.
    const int paletteSize = std::max<int>(1, static_cast<int>(d.materials.size()));
    _texture.Resize(paletteSize);
    _a3TerrainMaterials.Resize(paletteSize);
    // RFG-062: the surface NAME per palette entry, which is what the renderer's clutter
    // binding hangs on. The palette already carries it -- it just never left this file.
    _enfusionSurfaces.Resize(paletteSize);
    int bound = 0;
    std::string firstFailure;
    for (int i = 0; i < paletteSize; ++i)
    {
        // Zeroed for EVERY entry including the failures: surfaceCount == 0 is what
        // selects the legacy single-texture branch in the terrain shader, and a
        // half-filled record flips the whole world onto the paged authored path,
        // which needs a real satellite and mask to look like anything.
        _a3TerrainMaterials[i] = A3TerrainMaterial{};
        // offsetUV has NO initialiser in TextureInfo, unlike its sibling array, so
        // this is a must-fill rather than a default. True = tile the layer; false
        // clamps one image onto each 50 m cell.
        _texture[i].offsetUV = true;
        if (static_cast<size_t>(i) >= d.materials.size())
            continue;
        _enfusionSurfaces[i] = RStringB(d.materials[i].c_str());
        std::string why;
        _texture[i].texture = ResolveSurfaceTexture(EnfusionMount::Instance(), d.materials[i], why);
        if (_texture[i].texture)
            ++bound;
        else if (firstFailure.empty())
            firstFailure = d.materials[i] + ": " + why;
    }

    {
        // Say what came out, with a denominator. "Surfaces loaded" is not a claim
        // anybody can check; "the four commonest of 22 cover 78% of the island" is.
        std::vector<std::pair<int, int>> ranked;
        for (size_t i = 0; i < histogram.size(); ++i)
            if (histogram[i] > 0)
                ranked.emplace_back(histogram[i], static_cast<int>(i));
        std::sort(ranked.begin(), ranked.end(), std::greater<>());
        const int cells = landRange * landRange;
        std::string top;
        for (size_t i = 0; i < ranked.size() && i < 4; ++i)
        {
            const std::string& name =
                static_cast<size_t>(ranked[i].second) < d.materials.size() ? d.materials[ranked[i].second] : std::string();
            top += (top.empty() ? "" : ", ") + std::to_string(ranked[i].second) + "=" +
                   std::to_string(ranked[i].first * 100 / cells) + "% " + name;
        }
        LOG_INFO(World, "Enfusion native load: {} of {} palette entries bound a colour{}", bound, paletteSize,
                 firstFailure.empty() ? std::string() : ("; first failure: " + firstFailure));
        LOG_INFO(World,
                 "Enfusion native load: surfaces {} of {} palette entries used over {} land cells "
                 "({} sub-cells, {} failed{}); commonest: {}",
                 ranked.size(), d.materials.size(), cells, terrain.subCells, terrain.subCellsFailed,
                 terrain.materialError.empty() ? "" : (", first error: " + terrain.materialError), top);
    }

    _mountains.Resize(0);

    // RFG-011: what the world places. Off unless asked for while the mesh path is
    // still being built -- resolving 1.23 M placements costs seconds and draws
    // nothing yet, so it would be a tax on every load for a log line.
    if (const char* wantObjects = std::getenv("POSEIDON_REFORGER_OBJECTS");
        (wantObjects && *wantObjects) ? wantObjects[0] == '1' : localPreview)
    {
        const DWORD placeStart = Poseidon::Foundation::GlobalTickCount();
        std::vector<std::pair<std::string, size_t>> meshes;
        std::vector<ResolvedPlacement> placed;
        std::vector<ResolvedRoad> roads;
        std::vector<std::pair<std::string, size_t>> attachMeshes;
        std::vector<AttachSet> attachSets;
        const PlacementSummary summary = ResolvePlacements(EnfusionMount::Instance(), addonsDir, meshes, placed,
                                                           roads, attachMeshes, attachSets);
        if (!summary.error.empty())
        {
            LOG_WARN(World, "Enfusion native load: placements unavailable: {}", summary.error);
        }
        else
        {
            std::string top;
            for (size_t i = 0; i < meshes.size() && i < 5; ++i)
                top += (top.empty() ? "" : ", ") + std::to_string(meshes[i].second) + "x " + meshes[i].first;
            LOG_INFO(World,
                     "Enfusion native load: {} placements, {} with a prefab GUID, {} resolved to {} distinct "
                     "meshes ({} terrain-relative) in {} ms{}; commonest: {}",
                     summary.placements, summary.withGuid, summary.meshResolved, summary.distinctMeshes,
                     summary.terrainRelative, Poseidon::Foundation::GlobalTickCount() - placeStart,
                     summary.firstFailure.empty() ? "" : ("; first failure: " + summary.firstFailure), top);
            LOG_INFO(World,
                     "Enfusion native load: RFG-130 Y rule from EntityFlags.RELATIVE_Y: {} placements moved to "
                     "terrain-relative, {} to absolute, {} prefab chains declare no Flags (|Y|<2 heuristic kept) "
                     "(POSEIDON_Y_RULE_FLAGS=0 = heuristic only)",
                     summary.yRuleToRelative, summary.yRuleToAbsolute, summary.yRuleUnknown);
            LOG_INFO(World, "Enfusion native load: RFG-134 {} rivers (spline + RiverEntity, MatRiver), RFG-163 {} "
                            "ponds (polyline + LakeGeneratorEntity) (POSEIDON_ENFUSION_RIVERS=0 = off)",
                     summary.rivers, summary.lakes);
            LOG_INFO(World, "Enfusion native load: RFG-194 {} terrain decals (DecalEntity, TerrainOnly) as strips "
                            "(POSEIDON_ENFUSION_DECALS=0 = off)",
                     summary.decals);
            {
                // RFG-HOUSE census: ShapeBank keyed models by their name cut to 127 characters
                // (ShapeDraw.cpp BuildShapeCacheKey). Every mesh key over that, and every group of
                // DIFFERENT keys the cut made identical -- each group drew as whichever loaded first.
                std::unordered_map<std::string, std::vector<const std::string*>> byCut;
                size_t longKeys = 0;
                const auto note = [&](const std::string& key)
                {
                    if (key.size() <= 127)
                        return;
                    ++longKeys;
                    byCut[LowerCopy(key.substr(0, 127))].push_back(&key);
                };
                for (const auto& mesh : meshes)
                    note(mesh.first);
                for (const auto& mesh : attachMeshes)
                    note(mesh.first);
                size_t groups = 0, collided = 0;
                std::vector<const std::vector<const std::string*>*> named;
                for (const auto& [cut, keys] : byCut)
                    if (keys.size() > 1)
                    {
                        ++groups;
                        collided += keys.size();
                        named.push_back(&keys);
                    }
                LOG_INFO(World,
                         "Enfusion native load: RFG-HOUSE {} of {} mesh keys are longer than the 127 characters "
                         "ShapeBank used to keep; {} keys in {} groups were indistinguishable under that cut",
                         longKeys, meshes.size() + attachMeshes.size(), collided, groups);
                for (size_t g = 0; g < named.size() && g < 30; ++g)
                {
                    std::string models;
                    for (const std::string* key : *named[g])
                        models += (models.empty() ? "" : " | ") + Enf::SplitRemappedMeshKey(*key);
                    LOG_INFO(World, "RFG-HOUSE key collision: {}", models);
                }
            }

            // RFG-013: build the meshes and put their placements in the world.
            //
            // The caps default to "everything" -- Everon's 1,248 distinct meshes and
            // its full 1.23 M placements -- because a cap that hides the load is a cap
            // that hides what needs fixing. At 120 models the top of the histogram is
            // entirely vegetation and rock, so a village came out as an empty field
            // and the missing houses looked like a placement bug rather than a cap.
            // Both remain overridable for a cheap run.
            const size_t modelCap = [localPreview]
            {
                const char* v = std::getenv("POSEIDON_REFORGER_MAX_MODELS");
                return static_cast<size_t>((v != nullptr && *v != 0) ? std::atoi(v) : (localPreview ? 800 : 100000));
            }();
            const size_t objectCap = [localPreview]
            {
                const char* v = std::getenv("POSEIDON_REFORGER_MAX_OBJECTS");
                return static_cast<size_t>((v != nullptr && *v != 0) ? std::atoi(v) : (localPreview ? 400000 : 2000000));
            }();

            // RFG-032: a RADIUS around the viewer decides what is built, not a global
            // ranking. Everything inside it is built regardless of how rare its mesh
            // is; outside it, the interleaved ranking below fills whatever budget is
            // left, so distant landmarks still appear.
            //
            // This is the right shape for the problem. A global "top N meshes" budget
            // is a statement about the whole island and says nothing about what is in
            // front of the player: at 120 models a village came out as roads and empty
            // lots, because a house type with 30 placements loses to a rock type with
            // 11,000 no matter how close the house is. Distance is the thing the
            // player can actually see.
            //
            // The focus point is the free-fly camera when there is one -- that is
            // where a capture looks -- and the map centre otherwise.
            float focusX = 0.5f * static_cast<float>(gridW) * d.cellSize;
            float focusZ = 0.5f * static_cast<float>(gridH) * d.cellSize;
            {
                const std::vector<float>& freefly =
                    Poseidon::Foundation::AppConfig::Instance().GetTestWorldFreeFly();
                if (freefly.size() >= 2)
                {
                    focusX = freefly[0];
                    focusZ = freefly[1];
                }
            }
            const float nearRadius = [localPreview]
            {
                const char* v = std::getenv("POSEIDON_REFORGER_NEAR_RADIUS");
                return (v != nullptr && *v != 0) ? static_cast<float>(std::atof(v)) : (localPreview ? 300.0f : 800.0f);
            }();

            const auto isStructure = [](const std::string& path)
            {
                const std::string lower = LowerCopy(path);
                return lower.find("/structures/") != std::string::npos ||
                       lower.find("/props/") != std::string::npos ||
                       lower.find("/military/") != std::string::npos;
            };

            std::vector<bool> meshIsStructure(meshes.size(), false);
            for (size_t i = 0; i < meshes.size(); ++i)
                meshIsStructure[i] = isStructure(meshes[i].first);

            std::vector<bool> meshIsNear(meshes.size(), false);
            size_t nearPlacements = 0;
            for (const ResolvedPlacement& item : placed)
            {
                const float dx = item.position[0] - focusX;
                const float dz = item.position[2] - focusZ;
                if (dx * dx + dz * dz > nearRadius * nearRadius)
                    continue;
                ++nearPlacements;
                if (item.mesh < meshIsNear.size())
                    meshIsNear[item.mesh] = true;
            }

            // RFG-031: rank by placement count, but INTERLEAVE structures with the
            // rest rather than letting one list decide the whole budget.
            //
            // Everon's histogram is 820,184 trees and 307,497 environmental props
            // against 7,507 destructible buildings, so a budget filled strictly by
            // count is vegetation and rock for its first several hundred entries and
            // the houses never get built at all. At a 120-model cap that produced a
            // village of roads, fences and empty lots -- which reads as a placement
            // bug and is not one. Every second slot now goes to a structure while any
            // structure is left unbuilt, so a town has houses at any budget that can
            // afford trees.
            std::vector<std::pair<size_t, uint32_t>> structures;
            std::vector<std::pair<size_t, uint32_t>> others;
            for (size_t i = 0; i < meshes.size(); ++i)
            {
                auto& list = isStructure(meshes[i].first) ? structures : others;
                list.emplace_back(meshes[i].second, static_cast<uint32_t>(i));
            }
            std::sort(structures.begin(), structures.end(), std::greater<>());
            std::sort(others.begin(), others.end(), std::greater<>());

            std::vector<std::pair<size_t, uint32_t>> ranked;
            ranked.reserve(meshes.size());
            for (size_t a = 0, b = 0; a < structures.size() || b < others.size();)
            {
                if (a < structures.size())
                    ranked.push_back(structures[a++]);
                if (b < others.size())
                    ranked.push_back(others[b++]);
            }

            // Near first, in that order; then everything else.
            std::vector<std::pair<size_t, uint32_t>> byCount;
            byCount.reserve(ranked.size());
            size_t nearMeshes = 0;
            for (const auto& entry : ranked)
                if (entry.second < meshIsNear.size() && meshIsNear[entry.second])
                {
                    byCount.push_back(entry);
                    ++nearMeshes;
                }
            for (const auto& entry : ranked)
                if (!(entry.second < meshIsNear.size() && meshIsNear[entry.second]))
                    byCount.push_back(entry);

            // Furniture counted separately: "the houses are empty" is a claim about a
            // subtree of the asset tree, and the mesh histogram's top five will never
            // show it -- a village has thousands of trees and a handful of chairs.
            size_t furnitureMeshes = 0, furniturePlacements = 0;
            for (size_t i = 0; i < meshes.size(); ++i)
            {
                const std::string lower = LowerCopy(meshes[i].first);
                if (lower.find("/furniture/") == std::string::npos &&
                    lower.find("/props/civilian/") == std::string::npos)
                    continue;
                ++furnitureMeshes;
                furniturePlacements += meshes[i].second;
            }
            LOG_INFO(World,
                     "Enfusion native load: {} placements and {} distinct meshes within {:.0f} m of [{:.0f} {:.0f}]; "
                     "furniture and civilian props: {} meshes, {} placements world-wide",
                     nearPlacements, nearMeshes, nearRadius, focusX, focusZ, furnitureMeshes, furniturePlacements);

            std::unordered_map<uint32_t, LODShapeWithShadow*> shapes;
            size_t built = 0;
            size_t buildFailed = 0;
            std::string firstBuildFailure;
            const DWORD buildStart = Poseidon::Foundation::GlobalTickCount();
            // RFG-097/099: under streaming NO shape is pre-built here. A shape built now
            // has no object yet when ShapeBank::OptimizeAll converts every level at the end
            // of the load, so each level became a private CPU/GPU copy -- 5944 buffers,
            // 863 MB, identical for every budget. The stream's cold path builds the shape
            // when the first placement needs it, after the renderer registered it.
            const bool streamNative = Poseidon::Dev::GResidencyLevers().nativeStreaming; // RFG-097/099, Streaming tab
            for (size_t i = 0; !streamNative && i < byCount.size() && built < modelCap; ++i)
            {
                const uint32_t index = byCount[i].second;
                std::string why;
                LODShapeWithShadow* shape = BuildShapeFromXob(EnfusionMount::Instance(), meshes[index].first, why);
                if (shape == nullptr)
                {
                    ++buildFailed;
                    if (firstBuildFailure.empty())
                        firstBuildFailure = meshes[index].first + ": " + why;
                    continue;
                }
                shapes.emplace(index, shape);
                ++built;
                // RFG-030: name the giants. A Reforger asset is a house at most, so
                // anything with a hundred-metre bounding sphere is a resolution bug,
                // not a big model -- and it is the one defect a screenshot cannot
                // attribute, because at that size the offender fills the frame and
                // stops looking like an object at all.
                if (shape->BoundingSphere() > 60.0f)
                    LOG_WARN(World, "Enfusion native load: OVERSIZED '{}' radius {:.0f} m, {} placements",
                             meshes[index].first, shape->BoundingSphere(), meshes[index].second);
            }
            // RFG-064: the eager path builds attachment meshes OUTSIDE the
            // model cap, so rare doors and windows do not lose to common trees.
            //
            // The cap ranks meshes by placement count, and a door or a window is a
            // rare mesh by construction -- Everon draws hundreds of distinct ones,
            // each on a handful of houses. Ranked against 820,184 trees they never
            // make the budget, so a cap of 350-450 models (the owner's usual run)
            // would build every house shell and not one of the openings, and the
            // repair would show as nothing at all. This eager path builds every
            // distinct part resolved for the world, including parts of shells
            // outside the cap. Optional streaming deferral retains every part's
            // model path and flattened placement below for ordinary cold admission.
            // Keep eager attachment shapes as the default until the candidate's
            // GPU slowdown is explained; startup/lifecycle tests alone do not
            // establish performance acceptance.
            const char* deferAttachments = std::getenv("WGR_NATIVE_DEFER_ATTACHMENT_SHAPES");
            const bool deferAttachmentShapes = streamNative && deferAttachments != nullptr &&
                                               deferAttachments[0] == '1' && deferAttachments[1] == '\0';
            if (streamNative)
                LOG_INFO(World, "Enfusion native load: attachment shape deferral {} (WGR_NATIVE_DEFER_ATTACHMENT_SHAPES=1)",
                         deferAttachmentShapes ? "enabled" : "disabled");
            std::unordered_map<uint32_t, LODShapeWithShadow*> attachShapes;
            size_t attachBuilt = 0, attachBuildFailed = 0;
            std::string firstAttachFailure;
            // (PERF, 2026-10-14) The model half of every part is built up front on the task
            // pool -- archive read + XOB convert + in-memory MLOD round trip, the same pure
            // path the streaming workers run -- and only the ShapeBank install stays serial,
            // in the original order. 1,429 parts on Everon: 19.5 s serial on the main thread.
            std::vector<std::shared_ptr<Poseidon::Model::Model>> attachModels;
            std::vector<std::string> attachWhy;
            if (!deferAttachmentShapes)
            {
                attachModels.resize(attachMeshes.size());
                attachWhy.resize(attachMeshes.size());
                std::atomic<int64_t> workUs{0};
                const auto buildModel = [&](size_t i)
                {
                    const auto t = std::chrono::steady_clock::now();
                    attachModels[i] = BuildModelFromXob(EnfusionMount::Instance(), attachMeshes[i].first, attachWhy[i]);
                    workUs.fetch_add(
                        std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - t)
                            .count(),
                        std::memory_order_relaxed);
                };
                const auto parallelStart = std::chrono::steady_clock::now();
                Poseidon::TaskPool* pool = Poseidon::GetGlobalTaskPool();
                if (pool != nullptr && attachMeshes.size() > 1)
                    pool->ParallelFor(static_cast<uint32_t>(attachMeshes.size()),
                                      [&](uint32_t start, uint32_t end)
                                      {
                                          for (uint32_t i = start; i < end; ++i)
                                              buildModel(i);
                                      });
                else
                    for (size_t i = 0; i < attachMeshes.size(); ++i)
                        buildModel(i);
                LOG_INFO(
                    World, "Enfusion native load: {} part models built in {:.0f} ms on {} threads ({:.0f} ms of work)",
                    attachMeshes.size(),
                    std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - parallelStart).count(),
                    pool != nullptr ? pool->ThreadCount() : 1u, workUs.load() / 1000.0);
            }
            const auto installStart = std::chrono::steady_clock::now();
            // PERF (2026-10-14): each chunk's textures first, on the pool; its installs then take
            // them instead of reading and decoding each on this thread. Chunked so the prepared
            // sources waiting to be taken stay well inside the store's byte budget.
            std::unordered_set<std::string> installTextureClaims;
            Poseidon::NativeInstallTexturePrep partTextures;
            constexpr size_t kInstallChunk = 192;
            for (size_t chunk = 0; !deferAttachmentShapes && chunk < attachMeshes.size(); chunk += kInstallChunk)
            {
                const size_t chunkEnd = std::min(attachMeshes.size(), chunk + kInstallChunk);
                {
                    std::vector<const Poseidon::Model::Model*> batch;
                    for (size_t i = chunk; i < chunkEnd; ++i)
                        batch.push_back(attachModels[i].get());
                    const auto prep = Poseidon::PrepareNativeInstallTextures(batch, Poseidon::GetGlobalTaskPool(),
                                                                             installTextureClaims);
                    partTextures.names += prep.names;
                    partTextures.prepared += prep.prepared;
                    partTextures.failed += prep.failed;
                    partTextures.ms += prep.ms;
                }
                const Poseidon::NativeInstallTextureScope installTextures;
                std::vector<std::unique_ptr<LODShapeWithShadow>> converted;
                {
                    std::vector<std::string> names;
                    std::vector<std::shared_ptr<Poseidon::Model::Model>> models;
                    for (size_t i = chunk; i < chunkEnd; ++i)
                    {
                        names.push_back(attachMeshes[i].first);
                        models.push_back(attachModels[i]);
                    }
                    converted = ConvertModelsOnPool(names, models);
                }
                for (size_t i = chunk; i < chunkEnd; ++i)
                {
                    std::string why = std::move(attachWhy[i]);
                    LODShapeWithShadow* shape = InstallShapeFromXobModel(
                        attachMeshes[i].first, std::move(attachModels[i]), why, converted[i - chunk].release());
                    if (shape == nullptr)
                    {
                        ++attachBuildFailed;
                        if (firstAttachFailure.empty())
                            firstAttachFailure = attachMeshes[i].first + ": " + why;
                        continue;
                    }
                    attachShapes.emplace(static_cast<uint32_t>(i), shape);
                    ++attachBuilt;
                }
            }
            if (!deferAttachmentShapes)
                LOG_INFO(World, "Enfusion native load: part textures prepared {} of {} ({} fell back) in {:.0f} ms",
                         partTextures.prepared, partTextures.names, partTextures.failed, partTextures.ms);
            if (!deferAttachmentShapes)
                LOG_INFO(
                    World, "Enfusion native load: {} part shapes installed in {:.0f} ms", attachBuilt,
                    std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - installStart).count());
            const DWORD buildMs = Poseidon::Foundation::GlobalTickCount() - buildStart;

            // Near first here too: the object cap walks this list in order, so leaving
            // it in file order empties whatever region the file happened to write
            // last -- which is a different region every world and none of them the
            // one being looked at.
            //
            // Sorted by key -- the distance worked out once per placement rather than twice per
            // comparison, ties broken by file position -- which is exactly the order the
            // stable_sort by distance this replaces produced, on 1.2 M placements.
            {
                std::vector<std::pair<float, uint32_t>> order(placed.size());
                for (size_t i = 0; i < placed.size(); ++i)
                {
                    const float ax = placed[i].position[0] - focusX, az = placed[i].position[2] - focusZ;
                    order[i] = {ax * ax + az * az, static_cast<uint32_t>(i)};
                }
                std::sort(order.begin(), order.end(),
                          [](const std::pair<float, uint32_t>& a, const std::pair<float, uint32_t>& b)
                          { return a.first < b.first || (!(b.first < a.first) && a.second < b.second); });
                std::vector<ResolvedPlacement> sorted;
                sorted.reserve(placed.size());
                for (const auto& entry : order)
                    sorted.push_back(placed[entry.second]);
                placed = std::move(sorted);
            }

            size_t added = 0;
            size_t attachPlaced = 0;
            size_t attachSkipped = 0;
            // RFG-157: the doors of these buildings, registered as their parts are placed.
            _enfusionDoors.Clear();
            _enfusionGlass.Clear(); // RFG-158
            std::vector<int> doorOfPart; // per part of the current building: its door index, or -1
            const auto registerDoorPart = [&](const AttachSet& set, size_t partIndex, int objectId,
                                              const Matrix4& frame)
            {
                if (!Poseidon::EnfusionDoorRegistry::Enabled())
                    return;
                if (partIndex == 0)
                    doorOfPart.assign(set.parts.size(), -1);
                const MeshAttachment& part = set.parts[partIndex];
                if (part.doorAngle != 0.0f)
                {
                    Poseidon::EnfusionDoorRegistry::Spec spec;
                    spec.angleDeg = part.doorAngle;
                    for (int i = 0; i < 3; ++i)
                        spec.action[i] = part.doorAction[i];
                    spec.radius = part.doorRadius;
                    doorOfPart[partIndex] = _enfusionDoors.AddDoor(_enfusionDoors.AddSpec(spec), objectId, frame);
                }
                else if (part.doorLeaf >= 0 && static_cast<size_t>(part.doorLeaf) < doorOfPart.size() &&
                         doorOfPart[static_cast<size_t>(part.doorLeaf)] >= 0)
                    _enfusionDoors.AddMember(doorOfPart[static_cast<size_t>(part.doorLeaf)], objectId, frame);
            };
            const auto frameOf = [](const Vector3& position, const Matrix3& orientation)
            {
                Matrix4 frame;
                frame.SetOrientation(orientation);
                frame.SetPosition(position);
                return frame;
            };
            size_t buriedObjects = 0;
            size_t buriedStructures = 0;
            size_t rescuedObjects = 0;
            size_t floatingObjects = 0;
            std::string firstFloating;
            std::string firstBuried;
            std::string firstBuriedStructure;
            // RFG-097: STREAM the world instead of placing a radius of it.
            //
            // Until now every placement inside `nearRadius` of the start became a static
            // object at load and nothing outside it ever existed: fly 300 m and the terrain
            // is bare. The converted worlds never had that problem because the OPRW loader
            // hands its placements to the object stream (LandSave.cpp, `_modernObject*`),
            // which admits by distance from the camera, evicts what falls out of the window
            // and loads a model the first time a placement needs it. The native path now
            // does the same: every placement -- shell and attached door alike -- is a stream
            // placement carrying its `.xob` path, and the ShapeBank can load that path cold
            // through ModelCache's external loader (installed at the top of this function).
            // Budget, radius and window growth are the stream's own knobs
            // (WGR_OBJECT_STREAM_MAX_OBJECTS / _RADIUS_CELLS); POSEIDON_REFORGER_STREAM=0
            // restores the radius-at-load behaviour for an A/B.
            // ON by default since RFG-099 (the direct-path duplication is fixed; 24 ms/frame
            // streamed against 46 ms for the radius path at the church). The Streaming tab's
            // "Native Reforger worlds stream their objects" lever / POSEIDON_REFORGER_STREAM=0
            // restore the radius-at-load behaviour; streamNative is read above the shape build.
            size_t streamed = 0, streamedParts = 0;
            if (streamNative)
            {
                // Native model/placement tables can be rebuilt independently of near-stream
                // progress. Release an opt-in converted DayZ shape before either table changes.
                _modernPendingOwnerPrimaryTextures.reset();
                _modernObjectModels.clear();
                _modernObjectModels.reserve(meshes.size() + attachMeshes.size());
                for (const auto& mesh : meshes)
                    _modernObjectModels.emplace_back(mesh.first.c_str());
                for (const auto& mesh : attachMeshes)
                    _modernObjectModels.emplace_back(mesh.first.c_str());
                _modernRequiredObjects.clear();
                _modernLogicalOnlyObjects.clear();
                _modernObjectPlacements.clear();
                _modernPlacementsFollowTerrain = false;
                _modernObjectPlacements.reserve(placed.size() * 2);
                _modernObjectCells.assign(static_cast<size_t>(_landRange) * _landRange, {});
                _modernObjectCellActive.assign(_modernObjectCells.size(), 0);
                _modernObjectCellDesired.assign(_modernObjectCells.size(), 0);
                _modernObjectCellCursor.assign(_modernObjectCells.size(), 0);
                _modernObjectCandidates.clear();
                _modernObjectCandidatesValid = false;
                _modernObjectCandidateCenterX = -0x3fffffff;
                _modernObjectCandidateCenterZ = -0x3fffffff;
                _modernObjectCandidateRadius = 0;
                if (const char* radius = std::getenv("WGR_OBJECT_STREAM_RADIUS_CELLS"))
                    _modernObjectRadius = std::clamp(static_cast<int>(std::strtol(radius, nullptr, 10)), 8, _landRange);
                if (const char* budget = std::getenv("WGR_OBJECT_STREAM_MAX_OBJECTS"))
                    _modernObjectBudget =
                        static_cast<uint32_t>(std::clamp<long>(std::strtol(budget, nullptr, 10), 1000, 1000000));
                else
                    _modernObjectBudget = 20000;
                // The near shapes were built above (they warm the ShapeBank for the first
                // window); measure their bounding centres, because AddObject offsets an object
                // by its centre and ObjectCreate does not -- with the converter's autocenter=0
                // the two agree only if the centre is the origin.
                for (const auto& entry : shapes)
                    if (entry.second != nullptr)
                        maxBoundingCentreTotal = std::max(maxBoundingCentreTotal, entry.second->BoundingCenter().Size());
                _modernObjectStreaming = true;
                // RFG-103: arm the worker pre-parser for the native models. The OPRW path has
                // had it since the stream existed; the native branch never called it, so every
                // cold `.xob` parsed on the main thread (measured 226 ms parse + 220 ms adapt per
                // house: the hitches). The worker reads the pak (one ifstream per read) and runs
                // the pure converter; the adapt stays on the main thread (see
                // WGR_OBJECT_STREAM_ASYNC_ADAPT and the heap note).
                EnsureModernObjectPreparer();
                EnableGeographyAccumulation(); // RFG-101: streamed objects fill the geography
                _modernObjectResidencyPending = false;
                _modernObjectCenterX = -0x3fffffff;
                _modernObjectCenterZ = -0x3fffffff;
                _modernResidentObjectCount = 0;
            }
            const auto pushStreamPlacement = [&](uint32_t modelIndex, const Vector3& position, const Matrix3& orientation)
            {
                ModernObjectPlacement placement;
                placement.id = NewObjectID();
                placement.modelIndex = modelIndex;
                const Vector3 aside = orientation.DirectionAside();
                const Vector3 up = orientation.DirectionUp();
                const Vector3 dir = orientation.Direction();
                placement.rows = {aside.X(), aside.Y(), aside.Z(), up.X(), up.Y(), up.Z(),
                                  dir.X(),   dir.Y(),   dir.Z(),   position.X(), position.Y(), position.Z()};
                const int cx = std::clamp(static_cast<int>(std::floor(position.X() * _invLandGrid)), 0, _landRange - 1);
                const int cz = std::clamp(static_cast<int>(std::floor(position.Z() * _invLandGrid)), 0, _landRange - 1);
                const uint32_t index = static_cast<uint32_t>(_modernObjectPlacements.size());
                _modernObjectPlacements.push_back(std::move(placement));
                _modernObjectCells[static_cast<size_t>(cz) * _landRange + cx].push_back(index);
            };
            // RFG-114: `placement slopelandcontact` -- keep the authored heading, stand the object
            // on the ground's normal (central differences over 1 m), so a fence run follows the
            // slope instead of stepping down it in level pieces.
            size_t slopeAligned = 0;
            const auto slopeFrame = [this, &slopeAligned](const Matrix3& yawed, float x, float z)
            {
                const float d = 1.0f;
                const float hx = SurfaceY(x + d, z) - SurfaceY(x - d, z);
                const float hz = SurfaceY(x, z + d) - SurfaceY(x, z - d);
                Vector3 normal(-hx / (2.0f * d), 1.0f, -hz / (2.0f * d));
                normal.Normalize();
                Matrix3 framed;
                framed.SetUpAndDirection(normal, yawed.Direction());
                ++slopeAligned;
                return framed;
            };
            for (const ResolvedPlacement& item : placed)
            {
                if (streamNative)
                {
                    float y = item.position[1];
                    if (item.terrainRelative)
                    {
                        y += SurfaceY(item.position[0], item.position[2]);
                        ++streamedTerrainRelativeTotal;
                    }
                    const float groundHere = SurfaceY(item.position[0], item.position[2]);
                    // RFG-047, kept: a structure the coordinates put more than 10 m under the
                    // drawn surface stands on it instead.
                    if (!item.terrainRelative && y < groundHere - 10.0f && meshIsStructure[item.mesh])
                        y = groundHere + item.position[1];
                    // The same basis AddObject + the orientation block below build, so a
                    // streamed object stands exactly where the placed one did (RFG-068 signs).
                    Matrix3 orientation(MRotationY, item.yawDeg * (H_PI / 180));
                    if (std::fabs(item.pitchDeg) > 0.01f)
                        orientation = orientation * Matrix3(MRotationX, item.pitchDeg * 0.01745329252f);
                    if (std::fabs(item.rollDeg) > 0.01f)
                        orientation = orientation * Matrix3(MRotationZ, item.rollDeg * 0.01745329252f);
                    if (item.slopeAlign)
                        orientation = slopeFrame(orientation, item.position[0], item.position[2]);
                    if (std::fabs(item.scale - 1.0f) > 1e-3f)
                        orientation = orientation * Matrix3(MScale, item.scale);
                    const Vector3 position(item.position[0], y, item.position[2]);
                    pushStreamPlacement(item.mesh, position, orientation);
                    ++streamed;
                    if (item.attachSet != kNoAttachSet)
                    {
                        const AttachSet& set = attachSets[item.attachSet];
                        for (size_t partIndex = 0; partIndex < set.parts.size(); ++partIndex)
                        {
                            const MeshAttachment& part = set.parts[partIndex];
                            const Vector3 partPosition = position + orientation * part.offset;
                            const Matrix3 partOrientation = orientation * part.basis;
                            pushStreamPlacement(static_cast<uint32_t>(meshes.size() + part.mesh), partPosition,
                                                partOrientation);
                            registerDoorPart(set, partIndex, _modernObjectPlacements.back().id,
                                             frameOf(partPosition, partOrientation));
                            if (part.glassBroken != 0xffffffffu && Poseidon::EnfusionGlassRegistry::Enabled())
                                _enfusionGlass.AddPane(static_cast<uint32_t>(_modernObjectPlacements.size() - 1),
                                                       _modernObjectPlacements.back().id,
                                                       static_cast<uint32_t>(meshes.size() + part.glassBroken),
                                                       partPosition);
                            ++streamedParts;
                        }
                    }
                    continue;
                }
                if (added >= objectCap)
                    break;
                const auto shape = shapes.find(item.mesh);
                if (shape == shapes.end())
                    continue;
                // Enfusion's X/Z are the engine's X/Z; index 1 is up in both.
                float y = item.position[1];
                if (item.terrainRelative)
                {
                    // RFG-051: against the surface that is DRAWN, not the one the file
                    // was authored on.
                    //
                    // This used the raw 2 m Enfusion heightfield, on the reasoning that
                    // the offsets were authored against it and our 12.5 m resample is a
                    // different surface. True, and exactly backwards for rendering: an
                    // object has to stand on the ground the player can see. On flat land
                    // the two agree within centimetres and the choice does not show. At
                    // a cliff they differ by the height of the cliff -- and Everon's
                    // coast came out with a curtain of boulders hanging a hundred metres
                    // up in the air, tracing the clifftop exactly, because each one sat
                    // correctly on a fine-grid surface that is nowhere near the coarse
                    // one underneath it.
                    y += SurfaceY(item.position[0], item.position[2]);
                }
                // RFG-047: rescue a placement that would land absurdly deep.
                //
                // The Y rule reads a flagless `coords` Y as terrain-relative only when
                // it is within 2 m of zero (RFG-011's measurement: flagless placements
                // have median Y 0). A flagless part with Y = 9 -- a loudspeaker on a
                // pole, a chimney, a gutter -- falls outside that and is read as an
                // absolute 9 m above sea level, which on a 117 m hill puts it 108 m
                // underground. Measured: 265 structures buried, the deepest by exactly
                // that mechanism.
                //
                // Ten metres, not two: a rock or a pipe embedded a couple of metres
                // into the ground is authored that way and must stay. Nothing is
                // deliberately ten metres under Everon, so below that the absolute
                // reading is simply wrong and the offset reading is the one that puts
                // the part back on its building.
                const float groundHere = SurfaceY(item.position[0], item.position[2]);
                // Structures ONLY, and that restriction was learned the expensive way.
                //
                // Applied to everything, the rescue lifted Everon's coastal boulders into
                // the sky: a beach rock sits at an absolute Y of a couple of metres, and
                // where it stands at the foot of a cliff the 12.5 m terrain sample reads
                // the CLIFF TOP, a hundred metres up. The rock then looks "buried" and is
                // rescued to ground + 2 -- a hundred metres above where it belongs, and
                // clearly visible as rocks hanging in mid-air over the coast road.
                //
                // The mechanism this repairs only ever applied to structures: a building
                // part whose Y is an offset within its parent. Rocks and vegetation are
                // placed absolutely and must be left alone, however wrong the coarse
                // terrain says they look.
                if (!item.terrainRelative && y < groundHere - 10.0f && meshIsStructure[item.mesh])
                {
                    y = groundHere + item.position[1];
                    ++rescuedObjects;
                }
                Object* placedObject =
                    AddObject(Vector3(item.position[0], y, item.position[2]), item.yawDeg, shape->second);
                // `AddObject` has no scale parameter, and the engine keeps scale in the
                // orientation matrix rather than beside it -- `FrameBase::SetOrientation`
                // recovers `_scale` from the matrix it is handed. So the scale goes on
                // through the orientation, which is also why it must be applied AFTER
                // the object exists rather than folded into the call.
                if (placedObject != nullptr)
                {
                    // Yaw is already in the orientation AddObject built, so only the two
                    // it has no parameter for are applied here, and they are applied in
                    // the object's OWN frame -- right-multiplied -- so a tilt stays a
                    // tilt of the piece rather than becoming a swing about the world.
                    Matrix3 orientation = placedObject->Orientation();
                    if (std::fabs(item.pitchDeg) > 0.01f)
                        orientation = orientation * Matrix3(MRotationX, item.pitchDeg * 0.01745329252f);
                    if (std::fabs(item.rollDeg) > 0.01f)
                        orientation = orientation * Matrix3(MRotationZ, item.rollDeg * 0.01745329252f);
                    if (item.slopeAlign)
                        orientation = slopeFrame(orientation, item.position[0], item.position[2]);
                    if (std::fabs(item.scale - 1.0f) > 1e-3f)
                        orientation = orientation * Matrix3(MScale, item.scale);
                    placedObject->SetOrientation(orientation);

                    // RFG-064: the doors, gates and windows this building hangs on
                    // itself. `orientation` is the FINISHED house frame -- yaw, tilt
                    // and scale -- so a part rides all three, which is what makes it
                    // stay in its opening on a house standing on a slope.
                    //
                    // Not counted against `objectCap`: that budget exists to bound
                    // how much of the island is built, and a door is not a separate
                    // decision from the house it is in. Halving a house is worse than
                    // exceeding the cap by the number of its openings.
                    if (item.attachSet != kNoAttachSet)
                    {
                        const AttachSet& set = attachSets[item.attachSet];
                        for (size_t partIndex = 0; partIndex < set.parts.size(); ++partIndex)
                        {
                            const MeshAttachment& part = set.parts[partIndex];
                            if (partIndex == 0 && Poseidon::EnfusionDoorRegistry::Enabled())
                                doorOfPart.assign(set.parts.size(), -1);
                            const auto partShape = attachShapes.find(part.mesh);
                            if (partShape == attachShapes.end())
                            {
                                ++attachSkipped;
                                continue;
                            }
                            const Vector3 here = Vector3(item.position[0], y, item.position[2]) +
                                                 orientation * part.offset;
                            Object* attached = AddObject(here, item.yawDeg, partShape->second);
                            if (attached == nullptr)
                            {
                                ++attachSkipped;
                                continue;
                            }
                            attached->SetOrientation(orientation * part.basis);
                            registerDoorPart(set, partIndex, attached->ID(), attached->Transform());
                            if (part.glassBroken != 0xffffffffu && Poseidon::EnfusionGlassRegistry::Enabled())
                                _enfusionGlass.AddPane(0xffffffffu, attached->ID(), 0xffffffffu, here);
                            ++attachPlaced;
                        }
                    }
                }
                // RFG-035: count what ends up under the ground. "The buildings are
                // missing" and "the buildings are buried" look identical from the
                // air and have different causes, and nothing so far could tell them
                // apart. Measured against the engine's own surface, which is what the
                // player stands on.
                // RFG-052: the mirror of the buried counter. Everon's coast shows a
                // curtain of boulders hanging in mid-air, and three plausible causes were
                // each ruled out by a capture that looked identical -- the rescue rule,
                // the fine-vs-coarse height source, and the land grid resolution. None of
                // them moved a pixel. So the objects say what they are instead of being
                // guessed at: a counter cannot be argued with the way a screenshot can.
                if (y > groundHere + 50.0f)
                {
                    ++floatingObjects;
                    if (firstFloating.empty())
                        firstFloating = meshes[item.mesh].first + " at [" +
                                        std::to_string(int(item.position[0])) + " " +
                                        std::to_string(int(item.position[2])) + "] " +
                                        std::to_string(int(y - groundHere)) + " m up, coordsY " +
                                        std::to_string(int(item.position[1])) +
                                        (item.terrainRelative ? " (terrain-relative)" : " (absolute)");
                }
                if (y < groundHere - 2.0f)
                {
                    ++buriedObjects;
                    // Split by category, because the two halves mean opposite things.
                    // A rock or a pipe sunk into the ground is authored that way; a
                    // HOUSE two metres under is a height-rule bug. A single total
                    // cannot tell them apart and so cannot be acted on.
                    {
                        const std::string lower = LowerCopy(meshes[item.mesh].first);
                        if (lower.find("/structures/") != std::string::npos ||
                            lower.find("/houses/") != std::string::npos)
                        {
                            ++buriedStructures;
                            if (firstBuriedStructure.empty())
                                firstBuriedStructure = meshes[item.mesh].first + " at [" +
                                                       std::to_string(int(item.position[0])) + " " +
                                                       std::to_string(int(item.position[2])) + "] " +
                                                       std::to_string(int(groundHere - y)) + " m under";
                        }
                    }
                    if (firstBuried.empty())
                        firstBuried = meshes[item.mesh].first + " at [" + std::to_string(int(item.position[0])) +
                                      " " + std::to_string(int(item.position[2])) + "] " +
                                      std::to_string(int(SurfaceY(item.position[0], item.position[2]) - y)) +
                                      " m under";
                }
                ++added;
            }
            // Where the towns are. A world this size has no obvious place to point a
            // camera, and "fly around until you find a house" is not a method.
            {
                int shown = 0;
                for (const ResolvedPlacement& item : placed)
                {
                    if (shown >= 4)
                        break;
                    if (static_cast<size_t>(item.mesh) >= meshes.size())
                        continue;
                    const std::string& path = meshes[item.mesh].first;
                    const std::string lower = LowerCopy(path);
                    // Houses, not harbour furniture: piers and signs are "structures"
                    // too and there are thousands of them along the coast.
                    if (lower.find("structures/residential") == std::string::npos &&
                        lower.find("/house") == std::string::npos && lower.find("village") == std::string::npos)
                        continue;
                    ++shown;
                    LOG_INFO(World, "Enfusion native load: building at [{:.0f} {:.0f} {:.0f}] {}",
                             item.position[0], item.position[1], item.position[2], path);
                }
                // The same locator for interior dressing: "are the houses furnished"
                // is answered by standing in front of one, and finding one by eye
                // costs a run per guess.
                size_t shownProps = 0;
                for (const ResolvedPlacement& item : placed)
                {
                    if (shownProps >= 6)
                        break;
                    if (static_cast<size_t>(item.mesh) >= meshes.size())
                        continue;
                    const std::string lower = LowerCopy(meshes[item.mesh].first);
                    if (lower.find("/furniture/") == std::string::npos)
                        continue;
                    ++shownProps;
                    LOG_INFO(World, "Enfusion native load: furniture at [{:.0f} {:.0f} {:.0f}] {}",
                             item.position[0], item.position[1], item.position[2], meshes[item.mesh].first);
                }
            }
            // RFG-130: the Y-rule census, by entity class. For each placement: raw Y, the drawn
            // ground under it, and which reading puts it ON that ground. An absolute Y that is
            // far from the ground while Y itself is a small offset says "relative"; one that
            // matches the ground says "absolute". Measured, then the rule follows the data.
            if (YCensusClasses().size() > 1)
            {
                struct Row
                {
                    size_t n = 0, flags = 0, small = 0, absOnGround = 0, relOnly = 0, neither = 0;
                    std::vector<std::string> examples;
                };
                std::vector<Row> rows(YCensusClasses().size());
                for (const ResolvedPlacement& item : placed)
                {
                    Row& row = rows[item.classIndex < rows.size() ? item.classIndex : 0];
                    ++row.n;
                    if (item.hasFlags)
                    {
                        ++row.flags;
                        continue;
                    }
                    const float y = item.position[1];
                    const float g = SurfaceY(item.position[0], item.position[2]);
                    if (std::fabs(y) < 2.0f)
                    {
                        ++row.small;
                        continue;
                    }
                    if (std::fabs(y - g) < 1.5f)
                        ++row.absOnGround;
                    else if (y > 0.0f && y < 40.0f)
                    {
                        ++row.relOnly;
                        if (row.examples.size() < 4 && static_cast<size_t>(item.mesh) < meshes.size())
                            row.examples.push_back(meshes[item.mesh].first + " Y=" + std::to_string(y) +
                                                   " ground=" + std::to_string(g) + " at " +
                                                   std::to_string(int(item.position[0])) + "," +
                                                   std::to_string(int(item.position[2])));
                    }
                    else
                        ++row.neither;
                }
                for (size_t i = 0; i < rows.size(); ++i)
                {
                    const Row& row = rows[i];
                    if (row.n < 50)
                        continue;
                    std::string ex;
                    for (const auto& e : row.examples)
                        ex += " | " + e;
                    LOG_INFO(World,
                             "RFG-130 Y census: class '{}' n={} flags={} flagless|Y|<2={} flagless absolute-on-ground={} "
                             "flagless off-ground small-offset(0..40)={} other={}{}",
                             YCensusClasses()[i], row.n, row.flags, row.small, row.absOnGround, row.relOnly, row.neither, ex);
                }
            }
            LOG_INFO(World,
                     "Enfusion native load: built {} of {} meshes ({} failed) in {} ms, placed {} objects "
                     "({} more than 2 m under the terrain, {} of them structures, {} rescued from below 10 m){}{}",
                     built, meshes.size(), buildFailed, buildMs, added, buriedObjects, buriedStructures,
                     rescuedObjects,
                     firstBuriedStructure.empty() ? (firstBuried.empty() ? "" : ("; first: " + firstBuried))
                                                  : ("; first structure: " + firstBuriedStructure),
                     firstBuildFailure.empty() ? "" : ("; first build failure: " + firstBuildFailure));
            LOG_INFO(World, "Enfusion native load: {} placements stood on the terrain normal (prefab placement "
                            "slopelandcontact, no stored tilt; POSEIDON_SLOPE_PLACEMENT=0 = off)",
                     slopeAligned);

            // RFG-064: the one line that says whether the houses got their doors
            // back. Everything else about this feature is invisible from the air --
            // a house with no door and a house with a door look the same from 200 m
            // and identical in the placement histogram -- so the numbers say it
            // instead: how many buildings declared openings, how many bones matched a
            // part, how many parts were actually put in the world, and how many were
            // lost and to what.
            LOG_INFO(World,
                     "Enfusion native load: attachments: {} prefabs declared slots over {} socket bones "
                     "({} unresolved), {} distinct part meshes ({} built, {} failed); {} parts placed on {} "
                     "buildings, {} skipped{}{}",
                     summary.slotPrefabs, summary.slotBones, summary.slotUnresolved, attachMeshes.size(),
                     attachBuilt, attachBuildFailed, attachPlaced, summary.slotBuildings, attachSkipped,
                     summary.slotFailure.empty() ? "" : ("; first slot failure: " + summary.slotFailure),
                     firstAttachFailure.empty() ? "" : ("; first build failure: " + firstAttachFailure));
            LOG_INFO(World,
                     "Enfusion native load: RFG-120 prefab children: {} prefabs place {} transform children "
                     "(furniture, props; per distinct prefab) (POSEIDON_PREFAB_CHILDREN); RFG-128: {} socket "
                     "parts take their parent's inline material override (POSEIDON_SLOT_MATERIALS)",
                     summary.childPrefabs, summary.childParts, summary.slotRemapped);
            LOG_INFO(World,
                     "Enfusion native load: RFG-157 doors: {} door leaves in {} building prefabs carry {} riding "
                     "parts ({} DoorComponents not WholeEntity, skipped); {} doors registered with {} parts "
                     "(POSEIDON_ENFUSION_DOORS={})",
                     summary.doorLeaves, summary.slotPrefabs, summary.doorMembers, summary.doorSkipped,
                     _enfusionDoors.Count(), _enfusionDoors.MemberCount(), Poseidon::EnfusionDoorRegistry::Enabled() ? 1 : 0);
            LOG_INFO(World,
                     "Enfusion native load: RFG-158 glass: {} destructible pane parts with a broken-phase model ({} "
                     "without one, left whole) per building prefab; {} panes registered "
                     "(POSEIDON_ENFUSION_GLASS_BREAK={})",
                     summary.glassPanes, summary.glassNoPhase, _enfusionGlass.Count(),
                     Poseidon::EnfusionGlassRegistry::Enabled() ? 1 : 0);

            // RFG-027: the road network. One shape per road rather than one shared
            // shape placed many times, because every road is a different length and
            // a different curve -- there is nothing to instance.
            if (std::getenv("POSEIDON_REFORGER_NO_ROADS") == nullptr)
            {
                const DWORD roadStart = Poseidon::Foundation::GlobalTickCount();
                size_t roadsBuilt = 0, roadsFailed = 0, roadTextured = 0, decalsMerged = 0;
                std::map<std::string, size_t> textureUse;
                double roadKm = 0.0;
                // The land cells under the tarmac, for the clutter bake. A road is a
                // draped ribbon, not a surface, so the 12.5 m cell beneath it keeps its
                // grass index and would grow clutter through the road; Enfusion's own
                // road generator punches the clutter out under the carriageway (the
                // `cs_clutter_prepare$HOLES` permutation in the corpus). One byte per
                // cell, marked below as each ribbon is built.
                _enfusionRoadCells.assign(static_cast<size_t>(_landRange) * static_cast<size_t>(_landRange), 0);
                _enfusionRoadSegments.clear();
                size_t roadCells = 0;
                // PERF (2026-10-14): three passes. Building each ribbon's model -- drape
                // samples, the MLOD write and its parse -- was ~6 s of native Everon's load
                // on the main thread, one road after another. Preparing the centrelines
                // (densify, rotate, drape, the length total) stays serial and in order; the
                // models build on the task pool; registration, the land-cell marks and
                // AddObject then run serially in the same road order as before, so names,
                // object order and every counter come out as they did.
                std::vector<char> roadReady(roads.size(), 0);
                for (size_t r = 0; r < roads.size(); ++r)
                {
                    ResolvedRoad& road = roads[r];
                    if (road.points.size() < 6)
                        continue;
                    // RFG-163: a pond keeps its shore polygon as authored (rotated below) and its
                    // points' own heights -- the water stands at the lowest of them.
                    const bool lake = road.lake;

                    // Subdivide before draping. Everon's centrelines average one point
                    // every 16 m (26,271 points over 419.8 km) and run much longer than
                    // that on a straight, so a segment draped only at its ends cuts
                    // clean across the terrain between them: half the road buried, the
                    // other half standing on a black embankment with visible sides.
                    // That is exactly what the first draped capture showed, and it is
                    // a sampling artefact rather than a height-rule one -- the rule was
                    // right, the ribbon simply had nowhere to bend.
                    if (!lake)
                    {
                        std::vector<float> dense;
                        std::vector<float> denseWidths; // RFG-134: rivers only
                        const bool widths = road.river && road.pointWidths.size() == road.points.size() / 3;
                        dense.reserve(road.points.size() * 4);
                        const size_t source = road.points.size() / 3;
                        const auto widthAt = [&](size_t i)
                        { return road.pointWidths[i] > 0.1f ? road.pointWidths[i] : road.width; };
                        for (size_t i = 0; i + 1 < source; ++i)
                        {
                            const float ax = road.points[i * 3 + 0];
                            const float ay = road.points[i * 3 + 1];
                            const float az = road.points[i * 3 + 2];
                            const float bx = road.points[(i + 1) * 3 + 0];
                            const float by = road.points[(i + 1) * 3 + 1];
                            const float bz = road.points[(i + 1) * 3 + 2];
                            const float length = std::sqrt((bx - ax) * (bx - ax) + (bz - az) * (bz - az));
                            // 4 m: comfortably under the 12.5 m land cell, so every
                            // cell the road crosses gets at least two samples.
                            const int steps = std::max(1, static_cast<int>(length / 4.0f));
                            for (int k = 0; k < steps; ++k)
                            {
                                const float t = static_cast<float>(k) / static_cast<float>(steps);
                                dense.push_back(ax + (bx - ax) * t);
                                dense.push_back(ay + (by - ay) * t);
                                dense.push_back(az + (bz - az) * t);
                                if (widths)
                                    denseWidths.push_back(widthAt(i) + (widthAt(i + 1) - widthAt(i)) * t);
                            }
                        }
                        dense.push_back(road.points[(source - 1) * 3 + 0]);
                        dense.push_back(road.points[(source - 1) * 3 + 1]);
                        dense.push_back(road.points[(source - 1) * 3 + 2]);
                        if (widths)
                            denseWidths.push_back(widthAt(source - 1));
                        road.points = std::move(dense);
                        road.pointWidths = std::move(denseWidths);
                    }

                    const size_t pointCount = road.points.size() / 3;
                    if (pointCount < 2)
                        continue;

                    // RFG-056: rotate into world space FIRST, then drape, then place with
                    // no rotation of its own.
                    //
                    // The height was being sampled at the UNROTATED point and the ribbon
                    // drawn at the rotated one, so every road with a yaw was fitted to the
                    // ground somewhere it does not run. On flat ground that is invisible;
                    // on anything else the tarmac hangs in the air or sinks, and it is
                    // visibly turned against the terrain it is supposed to follow.
                    //
                    // Rotating the points removes the whole class of error rather than
                    // patching the sample position: after this there is only one place the
                    // road can be, and the drape and the draw agree by construction.
                    if (std::fabs(road.yawDeg) > 0.01f)
                    {
                        const float yaw = road.yawDeg * 0.01745329252f;
                        const float c = std::cos(yaw);
                        const float sn = std::sin(yaw);
                        for (size_t i = 0; i < pointCount; ++i)
                        {
                            const float lx = road.points[i * 3 + 0];
                            const float lz = road.points[i * 3 + 2];
                            // The same basis Landscape::AddObject builds from a heading:
                            // aside = (c, 0, -s), dir = (s, 0, c).
                            road.points[i * 3 + 0] = c * lx + sn * lz;
                            road.points[i * 3 + 2] = -sn * lx + c * lz;
                        }
                        road.yawDeg = 0.0f;
                    }

                    // The height rule: DRAPE on the engine's own terrain.
                    //
                    // The spline's own Y is the authored profile, smooth and correct
                    // against the 2 m heightfield Enfusion cuts to match it. Our grid
                    // is resampled from that to 12.5 m, so the two disagree by metres
                    // on a slope. Taking the higher of the two was tried first and is
                    // visibly worse than draping: on a hillside it builds the road as
                    // a black causeway standing a couple of metres proud of the
                    // ground, with its own side walls, which reads as a wall rather
                    // than as a road. Draping costs the smooth profile -- the road
                    // now follows every 12.5 m step of the coarse terrain -- and that
                    // is the cheaper defect until the terrain carries the road cut.
                    for (size_t i = 0; i < pointCount && !lake; ++i)
                    {
                        const float worldX = road.origin[0] + road.points[i * 3 + 0];
                        const float worldZ = road.origin[2] + road.points[i * 3 + 2];
                        const float splineY = road.origin[1] + road.points[i * 3 + 1];
                        const float groundY = SurfaceY(worldX, worldZ);
                        // RFG-134: a river's surface is its spline, already raised by its own
                        // SplineOffsetUp in `origin` -- Reforger's authored water level. Measured on
                        // Everon the 2 m channel bottom sits within ~0.1 m of it; our resampled ground
                        // smooths that V upward, so lifting the water onto it (the first cut) floated
                        // every river a few decimetres high. POSEIDON_RIVER_ON_GROUND=1 restores the 5 cm lift.
                        if (road.river)
                        {
                            static const bool onGround = []
                            {
                                const char* env = std::getenv("POSEIDON_RIVER_ON_GROUND");
                                return env && env[0] == '1';
                            }();
                            // Never under the ground at the centreline, though: the 3.125 m field
                            // still rounds the channel bottom up in places, and a river that
                            // dips under it breaks into pieces (2 cm, not the first cut's 5).
                            road.points[i * 3 + 1] =
                                std::max(splineY, groundY + (onGround ? 0.05f : 0.02f)) - road.origin[1];
                        }
                        else
                            road.points[i * 3 + 1] = groundY + 0.08f - road.origin[1];
                        if (i > 0)
                        {
                            const float dx = road.points[i * 3 + 0] - road.points[(i - 1) * 3 + 0];
                            const float dz = road.points[i * 3 + 2] - road.points[(i - 1) * 3 + 2];
                            roadKm += std::sqrt(double(dx) * dx + double(dz) * dz) / 1000.0;
                        }
                    }

                    roadReady[r] = 1;
                }
                // RFG-162: rivers go to the renderer as water when it can draw them, instead of
                // becoming opaque ribbon objects (WGR_RIVERS=0 keeps the ribbons).
                // ROAD-PHASES: where the road step's seconds go, in the summary line below.
                using RoadClock = std::chrono::steady_clock;
                const auto roadMs = [](RoadClock::time_point a, RoadClock::time_point b)
                { return std::chrono::duration<double, std::milli>(b - a).count(); };
                const RoadClock::time_point tRoadPrepared = RoadClock::now();
                RoadClock::time_point tRoadBuilt, tRoadTextures, tRoadConverted;
                double roadInstallMs = 0.0, roadAddMs = 0.0, roadCellMs = 0.0;
                PoolConvertTiming roadConvertTiming;
                const bool riversAsWater = Poseidon::GEngine != nullptr && Poseidon::GEngine->SupportsRiverSurfaces();
                std::vector<float> riverVertices;
                std::vector<uint32_t> riverIndices;
                const float* riverLook = nullptr;
                size_t riversAsWaterCount = 0, lakesAsWater = 0;
                std::vector<std::shared_ptr<Poseidon::Model::Model>> roadModels(roads.size());
                // PERF-DECAL-MERGE: Everon's ~4,000 terrain decals (RFG-194) were each their own
                // blended object -- hundreds of separate draws in the transparent pass (~0.4 ms
                // GPU at the village pose, A/B with POSEIDON_ENFUSION_DECALS=0). Decals whose
                // origins share a 64 m cell are now concatenated into the first one's model
                // (vertices rebased to its origin); faces keep their own texture, so a mixed
                // cell is one object with a few sections. The others are skipped below.
                // POSEIDON_ENFUSION_DECAL_MERGE=0 keeps one object per decal.
                std::vector<std::vector<size_t>> decalGroups;   // leader -> members (incl. leader)
                std::vector<int64_t> decalLeader(roads.size(), -1);
                {
                    static const bool decalMerge = []
                    {
                        const char* v = std::getenv("POSEIDON_ENFUSION_DECAL_MERGE");
                        return !(v && v[0] == '0');
                    }();
                    if (decalMerge)
                    {
                        std::unordered_map<uint64_t, size_t> cellGroup;
                        for (size_t r = 0; r < roads.size(); ++r)
                        {
                            if (!roadReady[r] || !roads[r].decal || roads[r].lake || roads[r].river)
                                continue;
                            const int64_t cx = static_cast<int64_t>(std::floor(roads[r].origin[0] / 64.0f));
                            const int64_t cz = static_cast<int64_t>(std::floor(roads[r].origin[2] / 64.0f));
                            const uint64_t key = (static_cast<uint64_t>(cx) << 32) ^ static_cast<uint64_t>(cz & 0xffffffff);
                            auto [it, fresh] = cellGroup.try_emplace(key, decalGroups.size());
                            if (fresh)
                                decalGroups.push_back({});
                            decalGroups[it->second].push_back(r);
                            decalLeader[r] = static_cast<int64_t>(decalGroups[it->second].front());
                        }
                    }
                }
                std::vector<int64_t> groupOfLeader(roads.size(), -1);
                for (size_t g = 0; g < decalGroups.size(); ++g)
                    groupOfLeader[decalGroups[g].front()] = static_cast<int64_t>(g);
                {
                    const auto buildRoad = [&](size_t r)
                    {
                        if (!roadReady[r] || roads[r].lake || (riversAsWater && roads[r].river))
                            return;
                        if (decalLeader[r] >= 0 && decalLeader[r] != static_cast<int64_t>(r))
                            return; // merged into its cell's leader
                        const ResolvedRoad& road = roads[r];
                        if (groupOfLeader[r] >= 0 && decalGroups[static_cast<size_t>(groupOfLeader[r])].size() > 1)
                        {
                            namespace Fmt = Poseidon::Asset::Formats;
                            Fmt::MLOD::WriteLod merged;
                            merged.resolution = 1.0f;
                            for (const size_t m : decalGroups[static_cast<size_t>(groupOfLeader[r])])
                            {
                                const ResolvedRoad& member = roads[m];
                                const auto groundM = [this, &member](float x, float z)
                                { return SurfaceY(member.origin[0] + x, member.origin[2] + z) + 0.08f - member.origin[1]; };
                                Fmt::MLOD::WriteLod part;
                                if (!BuildRoadLod(member, groundM, m, part))
                                    continue;
                                const float ox = member.origin[0] - road.origin[0];
                                const float oy = member.origin[1] - road.origin[1];
                                const float oz = member.origin[2] - road.origin[2];
                                const int32_t base = static_cast<int32_t>(merged.points.size());
                                for (auto point : part.points)
                                {
                                    point.position.x += ox;
                                    point.position.y += oy;
                                    point.position.z += oz;
                                    merged.points.push_back(point);
                                }
                                merged.normals.insert(merged.normals.end(), part.normals.begin(), part.normals.end());
                                for (auto face : part.faces)
                                {
                                    for (int c = 0; c < face.vertexCount; ++c)
                                    {
                                        face.vertices[c].point += base;
                                        face.vertices[c].normal += base;
                                    }
                                    merged.faces.push_back(face);
                                }
                            }
                            if (!merged.faces.empty())
                                roadModels[r] = ModelFromRoadLod(std::move(merged), "enfusion_road_" + std::to_string(r));
                            return;
                        }
                        // Each strip vertex sits on the engine's own terrain, 8 cm up, whatever the
                        // centreline's height (see BuildRoadModel: a strip draped by its centre
                        // alone sinks its uphill edge).
                        const auto ground = [this, &road](float x, float z)
                        { return SurfaceY(road.origin[0] + x, road.origin[2] + z) + 0.08f - road.origin[1]; };
                        roadModels[r] =
                            BuildRoadModel(road, ground, static_cast<size_t>(r), "enfusion_road_" + std::to_string(r));
                    };
                    Poseidon::TaskPool* pool = Poseidon::GetGlobalTaskPool();
                    if (pool != nullptr && roads.size() > 1)
                        pool->ParallelFor(static_cast<uint32_t>(roads.size()),
                                          [&](uint32_t start, uint32_t end)
                                          {
                                              for (uint32_t r = start; r < end; ++r)
                                                  buildRoad(r);
                                          });
                    else
                        for (size_t r = 0; r < roads.size(); ++r)
                            buildRoad(r);
                }
                tRoadBuilt = RoadClock::now();
                // Their textures first, on the pool, then the conversion -- IN CHUNKS (ROAD-PHASES,
                // 2026-11-18). Prepared on the pool in one batch, Everon's 96 road textures did not fit
                // the prepared-texture store's byte budget (512 MB; an `enfa|` alpha composite decodes
                // to RGBA): half were refused ("53 fell back") and were then decoded one by one on this
                // thread inside the bank tables -- 3.9-4.3 s of the road step. A chunk's textures are
                // taken by that chunk's bank tables before the next chunk is prepared, so the store
                // never holds more than one chunk's. POSEIDON_ROAD_PREP_CHUNK=0 = one batch, as before.
                std::optional<Poseidon::NativeInstallTextureScope> roadTextures;
                std::vector<std::unique_ptr<LODShapeWithShadow>> roadShapes(roads.size());
                {
                    static const size_t chunkSize = []
                    {
                        const char* v = std::getenv("POSEIDON_ROAD_PREP_CHUNK");
                        const long n = v ? std::strtol(v, nullptr, 10) : 512;
                        return n <= 0 ? std::numeric_limits<size_t>::max() : static_cast<size_t>(n);
                    }();
                    std::unordered_set<std::string> roadTextureClaims;
                    const auto storeBefore = Poseidon::render::PreparedTextureStore::Instance().SnapshotStats();
                    Poseidon::NativeInstallTexturePrep prepTotal;
                    double prepMs = 0.0;
                    size_t chunks = 0;
                    for (size_t first = 0; first < roads.size();)
                    {
                        // a chunk counts roads that have a model, so a run of lakes and rivers does not
                        // make a near-empty chunk
                        std::vector<size_t> members;
                        size_t r = first;
                        for (; r < roads.size() && members.size() < chunkSize; ++r)
                            if (roadReady[r] && roadModels[r])
                                members.push_back(r);
                        first = r;
                        if (members.empty())
                            continue;
                        ++chunks;
                        const auto tPrep = RoadClock::now();
                        std::vector<const Poseidon::Model::Model*> batch;
                        batch.reserve(members.size());
                        for (const size_t m : members)
                            batch.push_back(roadModels[m].get());
                        const auto prep = Poseidon::PrepareNativeInstallTextures(batch, Poseidon::GetGlobalTaskPool(),
                                                                                 roadTextureClaims);
                        prepTotal.prepared += prep.prepared;
                        prepTotal.names += prep.names;
                        prepTotal.failed += prep.failed;
                        prepMs += roadMs(tPrep, RoadClock::now());
                        if (!roadTextures)
                            roadTextures.emplace();
                        std::vector<std::string> names;
                        std::vector<std::shared_ptr<Poseidon::Model::Model>> models;
                        names.reserve(members.size());
                        models.reserve(members.size());
                        for (const size_t m : members)
                        {
                            names.push_back("enfusion_road_" + std::to_string(m));
                            models.push_back(roadModels[m]);
                        }
                        PoolConvertTiming chunkTiming;
                        auto shapes = ConvertModelsOnPool(names, models, &chunkTiming);
                        roadConvertTiming.tablesMs += chunkTiming.tablesMs;
                        roadConvertTiming.poolMs += chunkTiming.poolMs;
                        roadConvertTiming.workMs += chunkTiming.workMs;
                        for (size_t k = 0; k < members.size(); ++k)
                            roadShapes[members[k]] = std::move(shapes[k]);
                    }
                    if (!roadTextures)
                        roadTextures.emplace();
                    const auto storeAfter = Poseidon::render::PreparedTextureStore::Instance().SnapshotStats();
                    LOG_INFO(World,
                             "Enfusion native load: road textures prepared {} of {} ({} fell back) in {:.0f} ms over {} "
                             "chunk(s) (POSEIDON_ROAD_PREP_CHUNK); store: {} refused full, {} dup, {} taken, {} misses, "
                             "{:.0f} of {:.0f} MB held",
                             prepTotal.prepared, prepTotal.names, prepTotal.failed, prepMs, chunks,
                             storeAfter.rejectedFull - storeBefore.rejectedFull,
                             storeAfter.rejectedDup - storeBefore.rejectedDup,
                             storeAfter.ddsPreparedTakes - storeBefore.ddsPreparedTakes,
                             storeAfter.misses - storeBefore.misses, double(storeAfter.bytes) / 1048576.0,
                             double(Poseidon::render::PreparedTextureStore::ByteBudget()) / 1048576.0);
                }
                tRoadTextures = RoadClock::now();
                tRoadConverted = tRoadTextures;
                for (size_t r = 0; r < roads.size(); ++r)
                {
                    if (!roadReady[r])
                        continue;
                    if (decalLeader[r] >= 0 && decalLeader[r] != static_cast<int64_t>(r))
                    {
                        ++decalsMerged;
                        continue; // PERF-DECAL-MERGE: drawn by its cell's leader
                    }
                    ResolvedRoad& road = roads[r];
                    const size_t pointCount = road.points.size() / 3;
                    if (road.lake)
                    {
                        if (riversAsWater && AppendLakeWater(road, riverVertices, riverIndices))
                            ++lakesAsWater;
                        continue;
                    }
                    const bool asWater = riversAsWater && road.river;
                    LODShapeWithShadow* shape = nullptr;
                    if (!asWater)
                    {
                        const auto tInstall = RoadClock::now();
                        const std::string name = "enfusion_road_" + std::to_string(r);
                        shape = roadModels[r] ? Poseidon::Shapes.NewFromModel(name.c_str(), false, true,
                                                                              std::move(roadModels[r]), nullptr,
                                                                              roadShapes[r].release())
                                              : nullptr;
                        roadInstallMs += roadMs(tInstall, RoadClock::now());
                        if (shape == nullptr)
                        {
                            ++roadsFailed;
                            continue;
                        }
                        if (!road.texture.empty())
                            ++roadTextured;
                        ++textureUse[road.texture];
                    }
                    // Mark every land cell within half the road width plus a 1 m verge of
                    // the centreline. The dense points are up to 4 m apart (up to ~8 m
                    // where a source segment rounded down to one step), so each segment
                    // is walked at 2 m and each sample tests the cells it can reach as a
                    // disc against the cell SQUARE -- a cell the ribbon merely clips at a
                    // corner is cleared too, which is what actually keeps grass off the
                    // tarmac at this grid. The same default width BuildRoadModel uses.
                    // RFG-194: not for decals -- a dirt patch or footprints lie IN the grass.
                    const auto tCells = RoadClock::now();
                    if (!road.decal)
                    {
                        const float reach = 0.5f * ((road.width > 0.1f) ? road.width : 6.0f) + 1.0f;
                        const float reach2 = reach * reach;
                        for (size_t i = 0; i + 1 < pointCount; ++i)
                        {
                            const float ax = road.origin[0] + road.points[i * 3 + 0];
                            const float az = road.origin[2] + road.points[i * 3 + 2];
                            const float bx = road.origin[0] + road.points[(i + 1) * 3 + 0];
                            const float bz = road.origin[2] + road.points[(i + 1) * 3 + 2];
                            const float length = std::sqrt((bx - ax) * (bx - ax) + (bz - az) * (bz - az));
                            _enfusionRoadSegments.insert(_enfusionRoadSegments.end(),
                                                         {ax, az, bx, bz, reach - 1.0f});
                            const int sub = std::max(1, static_cast<int>(std::ceil(length / 2.0f)));
                            for (int k = 0; k <= sub; ++k)
                            {
                                const float t = static_cast<float>(k) / static_cast<float>(sub);
                                const float px = ax + (bx - ax) * t;
                                const float pz = az + (bz - az) * t;
                                const int x0 = std::max(0, static_cast<int>(std::floor((px - reach) * _invLandGrid)));
                                const int x1 = std::min(_landRange - 1,
                                                        static_cast<int>(std::floor((px + reach) * _invLandGrid)));
                                const int z0 = std::max(0, static_cast<int>(std::floor((pz - reach) * _invLandGrid)));
                                const int z1 = std::min(_landRange - 1,
                                                        static_cast<int>(std::floor((pz + reach) * _invLandGrid)));
                                for (int cz = z0; cz <= z1; ++cz)
                                {
                                    const float zMin = static_cast<float>(cz) * _landGrid;
                                    const float dz = std::max({zMin - pz, 0.0f, pz - (zMin + _landGrid)});
                                    for (int cx = x0; cx <= x1; ++cx)
                                    {
                                        const float xMin = static_cast<float>(cx) * _landGrid;
                                        const float dx = std::max({xMin - px, 0.0f, px - (xMin + _landGrid)});
                                        if (dx * dx + dz * dz > reach2)
                                            continue;
                                        uint8_t& cell = _enfusionRoadCells[static_cast<size_t>(cz) *
                                                                               static_cast<size_t>(_landRange) +
                                                                           static_cast<size_t>(cx)];
                                        if (cell == 0)
                                        {
                                            cell = 1;
                                            ++roadCells;
                                        }
                                    }
                                }
                            }
                        }
                    }
                    roadCellMs += roadMs(tCells, RoadClock::now());
                    if (asWater)
                    {
                        AppendRiverWater(road, riverVertices, riverIndices);
                        riverLook = road.riverLook;
                        ++riversAsWaterCount;
                        continue;
                    }
                    // The vertices are already local to `origin`, and a road carries
                    // no rotation of its own -- the spline is authored in world axes.
                    const auto tAdd = RoadClock::now();
                    AddObject(Vector3(road.origin[0], road.origin[1], road.origin[2]), road.yawDeg, shape);
                    roadAddMs += roadMs(tAdd, RoadClock::now());
                    ++roadsBuilt;
                }
                if (riversAsWater)
                {
                    // One look for all of them: Everon's rivers share RiverSurface_01 (the last
                    // river's MatRiver stands for the set).
                    Poseidon::GEngine->SetRiverSurfaces(riverVertices.data(), riverVertices.size(), riverIndices.data(),
                                              riverIndices.size(), riverLook, riverLook ? 10u : 0u);
                    _riversUploaded = !riverVertices.empty();
                    LOG_INFO(World, "Enfusion native load: RFG-162 {} rivers, RFG-163 {} ponds drawn as water ({} vertices)",
                             riversAsWaterCount, lakesAsWater, riverVertices.size() / 8);
                }
                roadTextures.reset();
                LOG_INFO(World,
                         "Enfusion native load: ROAD-PHASES prepare {:.0f} ms, models {:.0f} ms (pool), textures {:.0f} "
                         "ms (textures + conversion, chunked), convert {:.0f} ms (bank tables {:.0f} ms serial, pool {:.0f} ms wall / {:.0f} ms work), "
                         "install {:.0f} ms, AddObject {:.0f} ms, road cells {:.0f} ms, rest of the loop {:.0f} ms",
                         roadMs(RoadClock::now() - std::chrono::milliseconds(Poseidon::Foundation::GlobalTickCount() - roadStart), tRoadPrepared),
                         roadMs(tRoadPrepared, tRoadBuilt), roadMs(tRoadBuilt, tRoadTextures),
                         roadMs(tRoadTextures, tRoadConverted), roadConvertTiming.tablesMs, roadConvertTiming.poolMs,
                         roadConvertTiming.workMs, roadInstallMs, roadAddMs, roadCellMs,
                         roadMs(tRoadConverted, RoadClock::now()) - roadInstallMs - roadAddMs - roadCellMs);
                for (const auto& [path, count] : textureUse)
                    LOG_INFO(World, "Enfusion native load: road surface {}x '{}'", count,
                             path.empty() ? "(none)" : path);
                LOG_INFO(World, "Enfusion native load: {} objects more than 50 m above the terrain{}",
                     floatingObjects, firstFloating.empty() ? "" : ("; first: " + firstFloating));
            LOG_INFO(World,
                     "Enfusion native load: {} roads built ({} failed, {} textured, {} decals merged into their "
                     "cell's object), {:.1f} km, {} of {} land cells under roads ({:.2f}%), {} ms",
                     roadsBuilt, roadsFailed, roadTextured, decalsMerged, roadKm, roadCells, _enfusionRoadCells.size(),
                     _enfusionRoadCells.empty() ? 0.0 : 100.0 * double(roadCells) / double(_enfusionRoadCells.size()),
                     Poseidon::Foundation::GlobalTickCount() - roadStart);
            }
        }
    }

    ProgressFrame();
    if (_modernObjectStreaming)
    {
        LOG_INFO(World,
                 "Enfusion native load: STREAMING -- {} placements binned into {} land cells, {} models "
                 "({} terrain-relative), budget {} resident, window {} cells; largest bounding centre of a "
                 "pre-built shape {:.2f} m [POSEIDON_REFORGER_STREAM=0 or the Streaming tab restore the radius at load]",
                 _modernObjectPlacements.size(), _modernObjectCells.size(), _modernObjectModels.size(),
                 streamedTerrainRelativeTotal, _modernObjectBudget, _modernObjectRadius, maxBoundingCentreTotal);
    }
    {
        // RFG-096: the second UV set carries the MatPBRMulti mask; say what it looked like.
        auto& uv = Poseidon::Asset::Formats::Enfusion::GXobUvCensus();
        std::lock_guard<std::mutex> censusLock(uv.mutex); // streaming workers may still be converting
        LOG_INFO(World,
                 "Enfusion native load: UV set 2 census -- {} parts carry one, {} outside [0,1], {} degenerate (all "
                 "corners one texel), first outside: {}",
                 uv.partsWithSecond, uv.partsOutOfRange, uv.partsDegenerate,
                 uv.firstOutOfRange.empty() ? "-" : uv.firstOutOfRange.c_str());
        LOG_INFO(World, "Enfusion native load: UV set 1 census (RFG-102) -- {} parts: span<=1: {}, <=8: {}, <=64: {}, >64: {}",
                 uv.set0Parts, uv.set0SpanLe1, uv.set0SpanLe8, uv.set0SpanLe64, uv.set0SpanGt64);
        for (const std::string& w : uv.set0Wide)
            LOG_INFO(World, "RFG-102 wide UV set 1: {}", w);
        LOG_INFO(World, "Enfusion native load: face-UV transform census -- {} parts scaled by GlobalMapsUVTransform, first: {}",
                 uv.partsFaceUvScaled, uv.firstFaceUvScaled.empty() ? "-" : uv.firstFaceUvScaled.c_str());
    }
    InitGeography();
    // RFG-135: point-for-point terrain comparison against Reforger's own BaseWorld.GetSurfaceY
    // (the Workbench RfProbe helper reads the same file format: one "x z" per line).
    if (const char* probe = std::getenv("POSEIDON_SURFACE_PROBE"); probe != nullptr && *probe != 0)
    {
        std::ifstream in(probe);
        float x = 0.0f, z = 0.0f;
        while (in >> x >> z)
            LOG_INFO(World, "RFG-135 probe {:.2f} {:.2f} {:.3f}", x, z, SurfaceY(x, z));
    }
    ProgressFinish();

    // RFG-066: the denominator for "are the buildings' textures right". Without it the
    // only material evidence in the log was a 25-line cap of failures, which cannot
    // distinguish a repair that fixes 5% from one that fixes 90% -- and the three
    // repairs that were proposed for this before it was measured each addressed a
    // bucket that comes out at 0.
    if (GColourCensus.Total() != 0)
    {
        LOG_INFO(World,
                 "Enfusion native load: materials -- {} of {} resolved their own albedo map, {} a shared layer tile "
                 "(of those {} author a Color_N tint: {} applied [{} mask-weighted], {} still discarded, first: "
                 "'{}'), {} a flat colour, {} nothing (first: '{}'){}",
                 GColourCensus.ownMap, GColourCensus.Total(), GColourCensus.layerTile, GColourCensus.tintAuthored,
                 GColourCensus.tintApplied, GColourCensus.tintMaskWeighted, GColourCensus.tintDiscarded,
                 GColourCensus.firstTintDiscarded.empty() ? "none" : GColourCensus.firstTintDiscarded.c_str(),
                 GColourCensus.flat, GColourCensus.none,
                 GColourCensus.firstNone.empty() ? "none" : GColourCensus.firstNone.c_str(),
                 Poseidon::Enfusion::LayerTintEnabled() ? "" : " [RFG-070 layer tint OFF]");
    }

    LOG_INFO(World, "Enfusion native load: done in {} ms -- land {}x{} at {:.2f} m, terrain {}x{} at {:.2f} m",
             Poseidon::Foundation::GlobalTickCount() - start, landRange, landRange, landGrid, terrainRange,
             terrainRange, terrainGrid);
    return true;
}
