#include <Poseidon/UI/Options/GraphicsPage.hpp>
#include <Poseidon/UI/Options/OptionsShell.hpp>

#include <Poseidon/Core/Global.hpp>
#include <Poseidon/Graphics/Core/Engine.hpp>
#include <Poseidon/UI/Settings/GraphicsApply.hpp>
#include <Poseidon/UI/Locale/Stringtable/Stringtable.hpp>
#include <Poseidon/Foundation/Common/GamePaths.hpp>

#include <algorithm>
#include <cstdio>
#include <cmath>
#include <Poseidon/Foundation/Framework/Log.hpp>
#include <Poseidon/Foundation/Strings/RString.hpp>

namespace Poseidon
{

namespace
{
// labelEn / descEn render when the key is missing from the loaded data package.
struct GraphicsRowText
{
    const char* label;
    const char* desc;
    const char* labelEn;
    const char* descEn;
};
const GraphicsRowText kRows[] = {
    {"STR_DISP_MAIN_OPT_GRAPHICS_QUALITY_PRESET", "STR_DISP_MAIN_OPT_GRAPHICS_QUALITY_PRESET_DESC", "Quality Preset",
     "Sets the four quality tiers below to a known bundle. Touching any tier row drops the preset to Custom."},
    {"STR_DISP_MAIN_OPT_GRAPHICS_TERRAIN_DETAIL", "STR_DISP_MAIN_OPT_GRAPHICS_TERRAIN_DETAIL_DESC", "Terrain Detail",
     "Terrain mesh density. Lower means a coarser ground silhouette but cheaper rendering. Extreme is not recommended "
     "and is not fully compatible with the original game."},
    {"STR_DISP_MAIN_OPT_GRAPHICS_OBJECT_LOD", "STR_DISP_MAIN_OPT_GRAPHICS_OBJECT_LOD_DESC", "Object LOD",
     "Bias for entity LOD selection. Higher means finer geometry at the same distance."},
    {"STR_DISP_MAIN_OPT_GRAPHICS_SHADOW_QUALITY", "STR_DISP_MAIN_OPT_GRAPHICS_SHADOW_QUALITY_DESC", "Shadow Quality",
     "Whether dynamic objects and vehicles cast shadows."},
    {"STR_DISP_MAIN_OPT_GRAPHICS_PARTICLES", "STR_DISP_MAIN_OPT_GRAPHICS_PARTICLES_DESC", "Particles & Volumetrics",
     "Cloudlets smoke dust and muzzle flashes."},
    {"STR_DISP_MAIN_OPT_GRAPHICS_GRASS", "STR_DISP_MAIN_OPT_GRAPHICS_GRASS_DESC", "Grass Detail",
     "Density and draw distance of ground clutter. The most expensive single setting: Off is worth about a quarter of "
     "the GPU frame. Lower it first if the frame rate is short."},
    {"STR_DISP_MAIN_OPT_GRAPHICS_REFLECTIONS", "STR_DISP_MAIN_OPT_GRAPHICS_REFLECTIONS_DESC", "Reflections",
     "Reflections in vehicle paint, glass and chrome. Low mirrors the sky and the lights; Medium adds the world "
     "on screen (people, vehicles, buildings, the ground) with a short search; High searches further; Very high "
     "furthest."},
    {"STR_DISP_MAIN_OPT_GRAPHICS_EFFECTS", "STR_DISP_MAIN_OPT_GRAPHICS_EFFECTS_DESC", "Screen Effects",
     "Screen-space ambient occlusion and global illumination, and the god rays. Low leaves them out: the "
     "picture changes little, and on a weak GPU it is worth about a fifth of the frame."},
    {"STR_DISP_MAIN_OPT_GRAPHICS_VSYNC", "STR_DISP_MAIN_OPT_GRAPHICS_VSYNC_DESC", "VSync",
     "Synchronise frame presentation to the monitor refresh. Adaptive syncs while the frame rate keeps up and shows a late frame at once instead of holding it for the next refresh, which avoids the stutter below the refresh rate (Vulkan; elsewhere it behaves like Off without tearing where possible)."},
    {"STR_DISP_MAIN_OPT_GRAPHICS_FPS_CAP", "STR_DISP_MAIN_OPT_GRAPHICS_FPS_CAP_DESC", "FPS Cap",
     "Limits how fast frames are drawn. Native follows your monitor's refresh rate. Unlimited keeps a 300 FPS "
     "ceiling."},
    {"STR_DISP_MAIN_OPT_GRAPHICS_BRIGHTNESS", "STR_DISP_MAIN_OPT_GRAPHICS_BRIGHTNESS_DESC", "Brightness",
     "Uniform multiplier in the post pass."},
    {"STR_DISP_MAIN_OPT_GRAPHICS_GAMMA", "STR_DISP_MAIN_OPT_GRAPHICS_GAMMA_DESC", "Gamma", "Display LUT gamma curve."},
    {"STR_DISP_MAIN_OPT_GRAPHICS_ADVANCED", "", "Advanced", ""},
    {"STR_DISP_MAIN_OPT_GRAPHICS_ANTIALIASING", "STR_DISP_MAIN_OPT_GRAPHICS_ANTIALIASING_DESC", "Anti-aliasing",
     "Multisample anti-aliasing on the frame target. Higher sample counts smooth polygon edges at a GPU cost."},
    {"STR_DISP_MAIN_OPT_GRAPHICS_SUPERSAMPLING", "STR_DISP_MAIN_OPT_GRAPHICS_SUPERSAMPLING_DESC", "Supersampling",
     "Renders the whole frame above window resolution and downsamples it. The strongest cure for sub-pixel shimmer "
     "and the most expensive."},
    {"STR_DISP_MAIN_OPT_GRAPHICS_MULTITEXTURING", "STR_DISP_MAIN_OPT_GRAPHICS_MULTITEXTURING_DESC", "Multitexturing",
     "Detail and specular texture stages on terrain and objects. Off falls back to the base texture like the "
     "original compatibility switch."},
    {"STR_DISP_MAIN_OPT_GRAPHICS_UPSCALER", "STR_DISP_MAIN_OPT_GRAPHICS_UPSCALER_DESC", "Upscaler",
     "Renders the 3D scene below window resolution and reconstructs it for large FPS gains. Auto picks DLSS on "
     "supported NVIDIA cards, otherwise FSR 1. Off renders every pixel natively."},
    {"STR_DISP_MAIN_OPT_GRAPHICS_UPSCALER_QUALITY", "STR_DISP_MAIN_OPT_GRAPHICS_UPSCALER_QUALITY_DESC", "Upscaler Quality",
     "Internal render resolution when an upscaler is active. Quality (67%) is the recommended sweet spot; "
     "Performance trades sharpness for the highest frame rate."},
    {"STR_DISP_MAIN_OPT_GRAPHICS_SHARPNESS", "STR_DISP_MAIN_OPT_GRAPHICS_SHARPNESS_DESC", "Sharpness",
     "Image sharpening strength (RCAS), applied by FSR 1 and on top of DLSS. Left = sharpest, right = mildest."},
    {"STR_DISP_MAIN_OPT_GRAPHICS_DEPTH_OF_FIELD", "STR_DISP_MAIN_OPT_GRAPHICS_DEPTH_OF_FIELD_DESC", "Depth of Field",
     "Softens what is very close to the eye (your weapon, grass at your feet) and pulls focus to what you look at. "
     "Distant terrain and units always stay sharp; scopes and binoculars are never blurred. Cinematic is stronger, "
     "mostly in cut-scenes and behind menus."},
};
constexpr int kFpsCapValues[] = {0, 30, 60, 90, 120, 144, 240};
constexpr int kMsaaValues[] = {0, 2, 4, 8};
constexpr float kRenderScaleValues[] = {1.0f, 1.25f, 1.5f, 1.75f, 2.0f};

// Brightness 0.4 .. 1.8 → slider 0..100; Gamma 0.5 .. 2.3 → slider 0..100.
int FloatToSlider(float v, float lo, float hi)
{
    float c = std::clamp(v, lo, hi);
    return (int)std::lround((c - lo) / (hi - lo) * 100.0f);
}
// Snapped to 0.1 so the printed value is exactly the value that gets stored.
float SliderToFloat(int s, float lo, float hi)
{
    int c = std::clamp(s, 0, 100);
    const float raw = lo + (c / 100.0f) * (hi - lo);
    return std::round(raw * 10.0f) / 10.0f;
}

std::string GraphicsCfgPath()
{
    return GamePaths::Instance().UserDir() + "graphics.cfg";
}

int FpsValueToIndex(int fps)
{
    for (int i = 0; i < (int)(sizeof(kFpsCapValues) / sizeof(int)); ++i)
        if (kFpsCapValues[i] == fps)
            return i;
    return 0; // unknown → Unlimited
}

// Drop the displayed Quality Preset to PresetCustom whenever the
// four tier rows no longer match any bundle.  Caller invokes this
// after each tier-row write.
void RederivePreset(GraphicsConfig& cfg)
{
    cfg.qualityPreset = cfg.DerivePresetFromTiers();
}
} // namespace

// Bound at construction so row queries work on a page never shown.
GraphicsPage::GraphicsPage()
{
    m_graphics.SetPage(this);
}

const char* GraphicsPage::TitleText() const
{
    return LocalizeString("STR_DISP_MAIN_OPT_GRAPHICS");
}

int GraphicsPage::BrightnessToSlider(float value)
{
    return FloatToSlider(value, 0.4f, 1.8f);
}

float GraphicsPage::SliderToBrightness(int slider)
{
    return SliderToFloat(slider, 0.4f, 1.8f);
}

int GraphicsPage::GammaToSlider(float value)
{
    return FloatToSlider(value, 0.5f, 2.3f);
}

float GraphicsPage::SliderToGamma(int slider)
{
    return SliderToFloat(slider, 0.5f, 2.3f);
}

int GraphicsPage::FpsCapValueToIndex(int fps)
{
    return FpsValueToIndex(fps);
}

int GraphicsPage::MsaaSamplesToIndex(int samples)
{
    for (int i = 0; i < (int)(sizeof(kMsaaValues) / sizeof(int)); ++i)
        if (kMsaaValues[i] == samples)
            return i;
    return 0;
}

int GraphicsPage::MsaaIndexToSamples(int index)
{
    if (index < 0 || index >= (int)(sizeof(kMsaaValues) / sizeof(int)))
        return 0;
    return kMsaaValues[index];
}

int GraphicsPage::RenderScaleToIndex(float scale)
{
    int best = 0;
    float bestDiff = std::fabs(scale - kRenderScaleValues[0]);
    for (int i = 1; i < (int)(sizeof(kRenderScaleValues) / sizeof(float)); ++i)
    {
        const float diff = std::fabs(scale - kRenderScaleValues[i]);
        if (diff < bestDiff)
        {
            best = i;
            bestDiff = diff;
        }
    }
    return best;
}

float GraphicsPage::RenderScaleIndexToValue(int index)
{
    if (index < 0 || index >= (int)(sizeof(kRenderScaleValues) / sizeof(float)))
        return 1.0f;
    return kRenderScaleValues[index];
}

const char* GraphicsPage::CloseLabel()
{
    return LocalizeString("STR_DISP_CLOSE");
}

const char* GraphicsPage::CloseDescription()
{
    return LocalizeString("STR_DISP_MAIN_OPT_CLOSE_DESC");
}

namespace
{
bool UiGerman()
{
    return strcmpi(GLanguage, "German") == 0;
}
} // namespace

const char* GraphicsPage::GraphicsProvider::RowLabel(int row) const
{
    static_assert(sizeof(kRows) / sizeof(kRows[0]) == kRowCount, "GraphicsPage row table out of sync with kRowCount");
    if (row < 0 || row >= kRowCount)
        return "";
    // REFLECT-001 R.5: the data packages carry no key for this row; the fallback speaks the
    // UI language for the two the owner plays in.
    if (row == kRowReflections && UiGerman())
        return LocalizeStringWithFallback(kRows[row].label, "Spiegelungen");
    if (row == kRowEffects && UiGerman())
        return LocalizeStringWithFallback(kRows[row].label, "Bildeffekte");
    if (row == kRowDepthOfField && UiGerman())
        return LocalizeStringWithFallback(kRows[row].label, "Tiefenunsch\xC3\xA4rfe");
    return LocalizeStringWithFallback(kRows[row].label, kRows[row].labelEn);
}

const char* GraphicsPage::GraphicsProvider::RowDescription(int row) const
{
    if (row < 0 || row >= kRowCount)
        return "";
    // The Upscaler row says which runtimes this install actually has, so a tester
    // reading "Auto" can see what Auto resolves to on their machine.
    if (row == kRowUpscaler)
    {
        static std::string s_upscalerDesc;
        const std::string ver = DlssRuntimeVersionString();
        s_upscalerDesc = std::string(LocalizeStringWithFallback(kRows[row].desc, kRows[row].descEn));
        s_upscalerDesc += ver.empty() ? " Installed: FSR 1.0 and TAA (no DLSS runtime found)."
                                      : " Installed: DLSS " + ver + ", FSR 1.0 and TAA.";
        s_upscalerDesc += " TAA: the engine's own temporal anti-aliasing and upscaler, for any GPU"
                          " (Upscaler Quality sets its render scale, 75 % on Auto).";
        return s_upscalerDesc.c_str();
    }
    if (row == kRowReflections && UiGerman())
        return LocalizeStringWithFallback(
            kRows[row].desc,
            "Spiegelungen in Lack, Glas und Chrom. Niedrig spiegelt Himmel und Lichter; Mittel zus\xC3\xA4tzlich die "
            "Welt auf dem Bildschirm (Menschen, Fahrzeuge, Geb\xC3\xA4ude, Boden) mit kurzer Suche; Hoch sucht weiter; "
            "Sehr hoch am weitesten.");
    if (row == kRowDepthOfField && UiGerman())
        return LocalizeStringWithFallback(
            kRows[row].desc,
            "Macht sehr Nahes weich (die eigene Waffe, Gras vor den F\xC3\xBC\xC3\x9F" "en) und stellt auf das "
            "scharf, was man ansieht. Ferne Landschaft und Einheiten bleiben immer scharf, Zielfernrohre und "
            "Ferngl\xC3\xA4ser werden nie unscharf. Filmisch ist st\xC3\xA4rker, vor allem in Zwischensequenzen "
            "und hinter Men\xC3\xBCs.");
    if (row == kRowEffects && UiGerman())
        return LocalizeStringWithFallback(
            kRows[row].desc,
            "Umgebungsverdeckung und indirektes Licht im Bildschirmraum sowie die Lichtstrahlen. Niedrig l\xC3\xA4sst "
            "sie weg: Das Bild \xC3\xA4ndert sich wenig, auf einer schwachen GPU bringt es etwa ein F\xC3\xBCnftel "
            "der Bildzeit.");
    return LocalizeStringWithFallback(kRows[row].desc, kRows[row].descEn);
}

OptionsScrollList::RowDef GraphicsPage::GraphicsProvider::RowFor(int row) const
{
    switch (row)
    {
        case kRowPreset:
            return {502, m_page->m_presetCStrs.data(), 5};
        case kRowTerrain:
            return {512, m_page->m_terrainCStrs.data(), 5};
        case kRowObjectLod:
            return {522, m_page->m_tierFourCStrs.data(), 4};
        case kRowShadow:
            return {532, m_page->m_shadowCStrs.data(), 4};
        case kRowParticles:
            return {542, m_page->m_particlesCStrs.data(), 3};
        case kRowGrass:
            // 632: a fresh control id. The others step by 10 from 502 in row order, but
            // they are identities rather than positions, so appending one keeps every
            // existing row's id stable instead of renumbering the tail.
            return {632, m_page->m_grassCStrs.data(), 5};
        case kRowReflections:
            return {672, m_page->m_reflectionCStrs.data(), 5}; // fresh id, see Grass
        case kRowEffects:
            return {682, m_page->m_effectsCStrs.data(), 2}; // fresh id, see Grass
        case kRowVsync:
            return {552, m_page->m_vsyncCStrs.data(), 3};
        case kRowFpsCap:
            return {562, m_page->m_fpsCapCStrs.data(), 7};
        case kRowBrightness:
            return {572, nullptr, -1}; // slider
        case kRowGamma:
            return {582, nullptr, -1}; // slider
        case kRowAdvanced:
            return {592, nullptr, 0};
        case kRowAntiAliasing:
            return {602, m_page->m_msaaCStrs.data(), 4};
        case kRowSupersampling:
            return {612, m_page->m_renderScaleCStrs.data(), 5};
        case kRowMultitexturing:
            return {622, m_page->m_offOnCStrs.data(), 2};
        case kRowUpscaler:
            return {642, m_page->m_upscalerCStrs.data(), 5};
        case kRowUpscalerQuality:
            return {652, m_page->m_upscalerQualityCStrs.data(), 4};
        case kRowSharpness:
            return {662, nullptr, -1}; // slider
        case kRowDepthOfField:
            return {692, m_page->m_dofCStrs.data(), 3}; // fresh id, see Grass
    }
    return {-1, nullptr, 0};
}

OptionsScrollList::Kind GraphicsPage::GraphicsProvider::RowKind(int row) const
{
    if (row == kRowAdvanced)
        return OptionsScrollList::KindHeader;
    if (row == kRowMultitexturing)
        return OptionsScrollList::KindBoolean;
    return OptionsScrollList::Provider::RowKind(row);
}

int GraphicsPage::GraphicsProvider::RowValue(int row) const
{
    if (!m_page)
        return 0;
    const GraphicsConfig& c = m_page->m_cfg;
    switch (row)
    {
        case kRowPreset:
            return (c.qualityPreset >= GraphicsConfig::PresetLow && c.qualityPreset <= GraphicsConfig::PresetCustom)
                       ? (int)c.qualityPreset
                       : (int)GraphicsConfig::PresetCustom;
        case kRowTerrain:
            return (int)c.terrainDetail - (int)GraphicsConfig::TierLow;
        case kRowObjectLod:
            return (int)c.objectLod - (int)GraphicsConfig::TierLow;
        case kRowShadow:
            // TierOff (0) → 0; TierLow..High (1..3) → 1..3.
            return (int)c.shadowQuality;
        case kRowGrass:
            // TierOff (0) -> 0; TierLow..TierUltra (1..4) -> 1..4.
            return (int)c.grassQuality;
        case kRowReflections:
            return (int)c.reflectionQuality;
        case kRowEffects:
            // TierLow -> 0, TierHigh -> 1.
            return c.effectsQuality == GraphicsConfig::TierLow ? 0 : 1;
        case kRowParticles:
        {
            // Off (0) → 0; Low (1) → 1; High (3) → 2.
            switch (c.particlesQuality)
            {
                case GraphicsConfig::TierOff:
                    return 0;
                case GraphicsConfig::TierLow:
                    return 1;
                case GraphicsConfig::TierHigh:
                    return 2;
                default:
                    return 2;
            }
        }
        case kRowAntiAliasing:
            return GraphicsPage::MsaaSamplesToIndex(c.msaaSamples);
        case kRowSupersampling:
            return GraphicsPage::RenderScaleToIndex(c.renderScale);
        case kRowMultitexturing:
            return c.multitexturing ? 1 : 0;
        case kRowUpscaler:
            // Auto(-1)->0, Off(0)->1, DLSS(1)->2, FSR(2)->3, TAA(3)->4.
            return c.dlssMode >= 0 && c.dlssMode <= 3 ? c.dlssMode + 1 : 0;
        case kRowUpscalerQuality:
            return c.upscalerQuality == 67 ? 1 : c.upscalerQuality == 58 ? 2 : c.upscalerQuality == 50 ? 3 : 0;
        case kRowSharpness:
            return FloatToSlider(c.fsrSharpness, 0.0f, 2.0f);
        case kRowVsync:
            return (int)c.vsync;
        case kRowFpsCap:
            return GraphicsPage::FpsCapValueToIndex(c.fpsCap);
        case kRowBrightness:
            return GraphicsPage::BrightnessToSlider(c.brightness);
        case kRowGamma:
            return GraphicsPage::GammaToSlider(c.gamma);
        case kRowDepthOfField:
            return std::clamp(c.depthOfField, 0, 2);
    }
    return 0;
}

// Brightness is a gain and gamma an exponent, so both rows print their value;
// the bar carries the position in the range.
const char* GraphicsPage::GraphicsProvider::SliderValueText(int row) const
{
    if (!m_page || (row != kRowBrightness && row != kRowGamma && row != kRowSharpness))
        return nullptr;

    const GraphicsConfig& c = m_page->m_cfg;
    char buffer[16];
    snprintf(buffer, sizeof(buffer), row == kRowSharpness ? "%.2f" : "%.1f",
             row == kRowSharpness ? c.fsrSharpness
             : row == kRowBrightness ? c.brightness
                                     : c.gamma);
    m_sliderValueText = buffer;
    return m_sliderValueText.c_str();
}

void GraphicsPage::GraphicsProvider::SetRowValue(int row, int v)
{
    if (!m_page)
        return;
    GraphicsConfig& c = m_page->m_cfg;
    bool tierTouched = false;
    bool msaaProposedOff = false;   // set when switching to TAAU turned MSAA off (persisted below)
    switch (row)
    {
        case kRowPreset:
            // Selecting a preset stamps the four tier rows.  Custom
            // is a derived state — picking it from the dropdown is a
            // no-op (the UI never explicitly chooses Custom).
            if (v >= GraphicsConfig::PresetLow && v <= GraphicsConfig::PresetUltra)
            {
                c.qualityPreset = static_cast<GraphicsConfig::Preset>(v);
                c.ApplyPresetToTiers(c.qualityPreset);
            }
            break;
        case kRowTerrain:
            if (v >= 0 && v < 5)
            {
                c.terrainDetail = static_cast<GraphicsConfig::Tier>((int)GraphicsConfig::TierLow + v);
                tierTouched = true;
            }
            break;
        case kRowObjectLod:
            if (v >= 0 && v < 4)
            {
                c.objectLod = static_cast<GraphicsConfig::Tier>((int)GraphicsConfig::TierLow + v);
                tierTouched = true;
            }
            break;
        case kRowShadow:
            // Index 0..3 → TierOff..TierHigh.
            if (v >= 0 && v < 4)
            {
                c.shadowQuality = static_cast<GraphicsConfig::Tier>(v);
                tierTouched = true;
            }
            break;
        case kRowParticles:
            // 0 → Off, 1 → Low, 2 → High.
            switch (v)
            {
                case 0:
                    c.particlesQuality = GraphicsConfig::TierOff;
                    tierTouched = true;
                    break;
                case 1:
                    c.particlesQuality = GraphicsConfig::TierLow;
                    tierTouched = true;
                    break;
                case 2:
                    c.particlesQuality = GraphicsConfig::TierHigh;
                    tierTouched = true;
                    break;
            }
            break;
        case kRowGrass:
            // Index 0..4 -> TierOff..TierUltra, one to one.
            if (v >= 0 && v < 5)
            {
                c.grassQuality = static_cast<GraphicsConfig::Tier>(v);
                tierTouched = true;
            }
            break;
        case kRowReflections:
            // Index 0..4 -> TierOff..TierUltra ("Very high"), one to one.
            if (v >= 0 && v < 5)
            {
                c.reflectionQuality = static_cast<GraphicsConfig::Tier>(v);
                tierTouched = true;
            }
            break;
        case kRowEffects:
            if (v == 0 || v == 1)
            {
                c.effectsQuality = v == 0 ? GraphicsConfig::TierLow : GraphicsConfig::TierHigh;
                tierTouched = true;
            }
            break;
        case kRowAntiAliasing:
            c.msaaSamples = GraphicsPage::MsaaIndexToSamples(v);
            break;
        case kRowSupersampling:
            c.renderScale = GraphicsPage::RenderScaleIndexToValue(v);
            break;
        case kRowMultitexturing:
            c.multitexturing = v != 0;
            break;
        case kRowUpscaler:
            // 0 Auto, 1 Off, 2 DLSS, 3 FSR 1, 4 TAA (the engine's own TAAU).
            if (v >= 0 && v <= 4)
            {
                // UMBAU-F.3 (owner 2026-11-20): switching TO the engine TAAU proposes MSAA off. TAAU
                // already resolves edges from its jittered history; MSAA on top doubled the edge work
                // and cost ~4 ms GPU a frame (Everon firefight 75 -> 107 fps at 1920x1080, edges in
                // the picture sheet near identical). Only on the switch itself: a saved profile is
                // never rewritten at load, and MSAA can be raised again on the next row.
                const bool toTaau = (v - 1) == 3 && c.dlssMode != 3;
                c.dlssMode = v - 1;
                if (toTaau && c.msaaSamples != 0)
                {
                    c.msaaSamples = 0;
                    msaaProposedOff = true;
                }
            }
            break;
        case kRowUpscalerQuality:
        {
            static const int kQuality[] = {-1, 67, 58, 50};
            if (v >= 0 && v < 4)
                c.upscalerQuality = kQuality[v];
            break;
        }
        case kRowSharpness:
            c.fsrSharpness = SliderToFloat(v, 0.0f, 2.0f);
            break;
        case kRowVsync:
            if (v >= 0 && v <= 2)
                c.vsync = static_cast<GraphicsConfig::VsyncMode>(v);
            break;
        case kRowFpsCap:
            if (v >= 0 && v < (int)(sizeof(kFpsCapValues) / sizeof(int)))
                c.fpsCap = kFpsCapValues[v];
            break;
        case kRowBrightness:
            c.brightness = GraphicsPage::SliderToBrightness(v);
            break;
        case kRowGamma:
            c.gamma = GraphicsPage::SliderToGamma(v);
            break;
        case kRowDepthOfField:
            if (v >= 0 && v <= 2)
                c.depthOfField = v;
            break;
    }

    // Tier change → re-derive Preset (drops to Custom on divergence).
    if (tierTouched)
        RederivePreset(c);

    // Live-apply: push the whole cfg to the engine every time, idempotent.
    ApplyGraphicsConfigToEngine(c);

    // MSAA only takes effect on the next launch (the renderer's pipelines are fixed per run), so it
    // must not depend on Unmount running: a game closed from this screen, or ended by a test harness,
    // never unmounts, and the choice came back at its old value on the next start (01.11.: "MSAA 0
    // requested", next launch 8x again). Persist it at once; Unmount still writes the final state.
    if ((row == kRowAntiAliasing || msaaProposedOff) && !c.Save(GraphicsCfgPath()))
        LOG_WARN(Graphics, "GraphicsPage: failed to write graphics.cfg after an MSAA change");
}

// GraphicsPage — Mount snapshots cfg, Unmount persists it.

void GraphicsPage::Mount(OptionsShell& shell)
{
    // Read graphics.cfg from disk so the rows reflect what's currently
    // live (which the boot path put there at autodetect time, and any
    // previous Unmount may have updated).  If the file is missing the
    // instance falls back to class defaults — same as PresetUltra.
    if (!m_cfg.Load(GraphicsCfgPath()))
        m_cfg.LoadDefaults();
    // Ensure the displayed Preset is consistent with the tiers loaded
    // from disk; a hand-edited file might set preset=Ultra with mismatched
    // tiers, in which case we derive Custom.
    m_cfg.qualityPreset = m_cfg.DerivePresetFromTiers();

    RefreshLocalizedChoices();
    ScrollListPage::Mount(shell);
}

void GraphicsPage::OnReshown(OptionsShell& shell)
{
    RefreshLocalizedChoices();
    m_provider.SetCloseTexts(CloseLabel(), CloseDescription());
    ScrollListPage::OnReshown(shell);
}

void GraphicsPage::RefreshLocalizedChoices()
{
    m_presetLabels[0] = LocalizeString("STR_DISP_MAIN_OPT_VALUE_LOW");
    m_presetLabels[1] = LocalizeString("STR_DISP_MAIN_OPT_VALUE_MEDIUM");
    m_presetLabels[2] = LocalizeString("STR_DISP_MAIN_OPT_VALUE_HIGH");
    m_presetLabels[3] = LocalizeString("STR_DISP_MAIN_OPT_VALUE_ULTRA");
    m_presetLabels[4] = LocalizeString("STR_DISP_MAIN_OPT_VALUE_CUSTOM");
    for (size_t i = 0; i < m_presetLabels.size(); ++i)
        m_presetCStrs[i] = m_presetLabels[i].c_str();

    m_terrainLabels[0] = LocalizeString("STR_DISP_MAIN_OPT_VALUE_LOW");
    m_terrainLabels[1] = LocalizeString("STR_DISP_MAIN_OPT_VALUE_MEDIUM");
    m_terrainLabels[2] = LocalizeString("STR_DISP_MAIN_OPT_VALUE_HIGH");
    m_terrainLabels[3] = LocalizeString("STR_DISP_MAIN_OPT_VALUE_ULTRA");
    m_terrainLabels[4] = LocalizeString("STR_DISP_MAIN_OPT_VALUE_EXTREME");
    for (size_t i = 0; i < m_terrainLabels.size(); ++i)
        m_terrainCStrs[i] = m_terrainLabels[i].c_str();

    m_tierFourLabels[0] = LocalizeString("STR_DISP_MAIN_OPT_VALUE_LOW");
    m_tierFourLabels[1] = LocalizeString("STR_DISP_MAIN_OPT_VALUE_MEDIUM");
    m_tierFourLabels[2] = LocalizeString("STR_DISP_MAIN_OPT_VALUE_HIGH");
    m_tierFourLabels[3] = LocalizeString("STR_DISP_MAIN_OPT_VALUE_ULTRA");
    for (size_t i = 0; i < m_tierFourLabels.size(); ++i)
        m_tierFourCStrs[i] = m_tierFourLabels[i].c_str();

    m_shadowLabels[0] = LocalizeString("STR_DISP_MAIN_OPT_VALUE_OFF");
    m_shadowLabels[1] = LocalizeString("STR_DISP_MAIN_OPT_VALUE_LOW");
    m_shadowLabels[2] = LocalizeString("STR_DISP_MAIN_OPT_VALUE_MEDIUM");
    m_shadowLabels[3] = LocalizeString("STR_DISP_MAIN_OPT_VALUE_HIGH");
    for (size_t i = 0; i < m_shadowLabels.size(); ++i)
        m_shadowCStrs[i] = m_shadowLabels[i].c_str();

    m_particlesLabels[0] = LocalizeString("STR_DISP_MAIN_OPT_VALUE_OFF");
    m_particlesLabels[1] = LocalizeString("STR_DISP_MAIN_OPT_VALUE_LOW");
    m_particlesLabels[2] = LocalizeString("STR_DISP_MAIN_OPT_VALUE_HIGH");
    for (size_t i = 0; i < m_particlesLabels.size(); ++i)
        m_particlesCStrs[i] = m_particlesLabels[i].c_str();

    m_grassLabels[0] = LocalizeString("STR_DISP_MAIN_OPT_VALUE_OFF");
    m_grassLabels[1] = LocalizeString("STR_DISP_MAIN_OPT_VALUE_LOW");
    m_grassLabels[2] = LocalizeString("STR_DISP_MAIN_OPT_VALUE_MEDIUM");
    m_grassLabels[3] = LocalizeString("STR_DISP_MAIN_OPT_VALUE_HIGH");
    m_grassLabels[4] = LocalizeString("STR_DISP_MAIN_OPT_VALUE_ULTRA");
    for (size_t i = 0; i < m_grassLabels.size(); ++i)
        m_grassCStrs[i] = m_grassLabels[i].c_str();

    m_reflectionLabels[0] = m_grassLabels[0];
    m_reflectionLabels[1] = m_grassLabels[1];
    m_reflectionLabels[2] = m_grassLabels[2];
    m_reflectionLabels[3] = m_grassLabels[3];
    m_reflectionLabels[4] = LocalizeStringWithFallback("STR_DISP_MAIN_OPT_VALUE_VERY_HIGH",
                                                       UiGerman() ? "Sehr hoch" : "Very high");
    for (size_t i = 0; i < m_reflectionLabels.size(); ++i)
        m_reflectionCStrs[i] = m_reflectionLabels[i].c_str();

    m_effectsLabels[0] = m_grassLabels[1]; // Low
    m_effectsLabels[1] = m_grassLabels[3]; // High
    for (size_t i = 0; i < m_effectsLabels.size(); ++i)
        m_effectsCStrs[i] = m_effectsLabels[i].c_str();

    m_dofLabels[0] = LocalizeString("STR_DISP_MAIN_OPT_VALUE_OFF");
    m_dofLabels[1] = LocalizeStringWithFallback("STR_DISP_MAIN_OPT_VALUE_SUBTLE", UiGerman() ? "Dezent" : "Subtle");
    m_dofLabels[2] =
        LocalizeStringWithFallback("STR_DISP_MAIN_OPT_VALUE_CINEMATIC", UiGerman() ? "Filmisch" : "Cinematic");
    for (size_t i = 0; i < m_dofLabels.size(); ++i)
        m_dofCStrs[i] = m_dofLabels[i].c_str();

    m_msaaLabels[0] = LocalizeString("STR_DISP_MAIN_OPT_VALUE_OFF");
    m_msaaLabels[1] = "2x";
    m_msaaLabels[2] = "4x";
    m_msaaLabels[3] = "8x";
    for (size_t i = 0; i < m_msaaLabels.size(); ++i)
        m_msaaCStrs[i] = m_msaaLabels[i].c_str();

    m_renderScaleLabels[0] = LocalizeString("STR_DISP_MAIN_OPT_VALUE_OFF");
    m_renderScaleLabels[1] = "125%";
    m_renderScaleLabels[2] = "150%";
    m_renderScaleLabels[3] = "175%";
    m_renderScaleLabels[4] = "200%";
    for (size_t i = 0; i < m_renderScaleLabels.size(); ++i)
        m_renderScaleCStrs[i] = m_renderScaleLabels[i].c_str();

    // The DLSS entry names the runtime version actually installed, so the picker
    // itself answers "which DLSS is this" (owner request; the row description was
    // easy to miss).
    const std::string dlssVer = DlssRuntimeVersionString();
    m_upscalerLabels[0] = LocalizeStringWithFallback("STR_DISP_MAIN_OPT_VALUE_AUTO", "Auto");
    m_upscalerLabels[1] = LocalizeString("STR_DISP_MAIN_OPT_VALUE_OFF");
    m_upscalerLabels[2] = dlssVer.empty() ? std::string("DLSS (not found)") : "DLSS " + dlssVer;
    m_upscalerLabels[3] = "FSR 1.0";
    m_upscalerLabels[4] = "TAA";
    for (size_t i = 0; i < m_upscalerLabels.size(); ++i)
        m_upscalerCStrs[i] = m_upscalerLabels[i].c_str();

    m_upscalerQualityLabels[0] = LocalizeStringWithFallback("STR_DISP_MAIN_OPT_VALUE_AUTO", "Auto");
    m_upscalerQualityLabels[1] = "Quality (67%)";
    m_upscalerQualityLabels[2] = "Balanced (58%)";
    m_upscalerQualityLabels[3] = "Performance (50%)";
    for (size_t i = 0; i < m_upscalerQualityLabels.size(); ++i)
        m_upscalerQualityCStrs[i] = m_upscalerQualityLabels[i].c_str();

    m_offOnLabels[0] = LocalizeString("STR_DISP_MAIN_OPT_VALUE_OFF");
    m_offOnLabels[1] = LocalizeString("STR_DISP_MAIN_OPT_VALUE_ON");
    for (size_t i = 0; i < m_offOnLabels.size(); ++i)
        m_offOnCStrs[i] = m_offOnLabels[i].c_str();

    m_vsyncLabels[0] = LocalizeString("STR_DISP_MAIN_OPT_VALUE_OFF");
    m_vsyncLabels[1] = LocalizeString("STR_DISP_MAIN_OPT_VALUE_ON");
    m_vsyncLabels[2] = LocalizeString("STR_DISP_MAIN_OPT_VALUE_ADAPTIVE");
    for (size_t i = 0; i < m_vsyncLabels.size(); ++i)
        m_vsyncCStrs[i] = m_vsyncLabels[i].c_str();

    m_fpsCapLabels[0] = LocalizeString("STR_DISP_MAIN_OPT_VALUE_UNLIMITED");
    m_fpsCapLabels[1] = "30";
    m_fpsCapLabels[2] = "60";
    m_fpsCapLabels[3] = "90";
    m_fpsCapLabels[4] = "120";
    m_fpsCapLabels[5] = "144";
    m_fpsCapLabels[6] = "240";
    for (size_t i = 0; i < m_fpsCapLabels.size(); ++i)
        m_fpsCapCStrs[i] = m_fpsCapLabels[i].c_str();
}

void GraphicsPage::Unmount(OptionsShell& shell)
{
    // Live-apply pattern (same as AudioPage): values already flowed to
    // the engine on each row change.  Unmount just persists the final
    // state.  Any boot-time normalize-but-don't-persist values are now
    // committed since the user explicitly visited the screen.
    if (!m_cfg.Save(GraphicsCfgPath()))
        LOG_WARN(Graphics, "GraphicsPage::Unmount: failed to write graphics.cfg");

    // Multitexturing also lives in the per-profile user params that
    // Engine::LoadConfig replays on a profile switch; both stores must agree.
    if (GEngine)
        GEngine->SaveConfig();

    ScrollListPage::Unmount(shell);
}

} // namespace Poseidon
