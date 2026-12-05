#include <Poseidon/UI/Options/GamePage.hpp>

#include <Poseidon/Core/Config/EngineConfig.hpp>
#include <Poseidon/Core/Config/UserConfig.hpp>
#include <Poseidon/Core/Global.hpp>
#include <Poseidon/Game/Chat.hpp>
#include <Poseidon/UI/Settings/GameSettingsConfig.hpp>
#include <Poseidon/UI/Editor/EditorStyle.hpp>

#include <Poseidon/UI/Locale/SupportedLanguages.hpp>
#include <Poseidon/UI/Locale/LanguageRegistry.hpp>
#include <Poseidon/UI/Locale/Stringtable/Stringtable.hpp>

#include <algorithm>
#include <cmath>
#include <stdio.h>
#include <vector>
#include <Poseidon/Foundation/Strings/RString.hpp>

namespace Poseidon
{

void ApplyCurrentMissionViewDistance();

namespace
{
// Classic / Vanilla rows: the data packages carry no keys for them, so the text follows the UI language
// for the two the owner plays in (as GraphicsPage does for its newer rows).
const char* VanillaText(const char* german, const char* english)
{
    return strcmpi(GLanguage, "German") == 0 ? german : english;
}

int CurrentLanguageIndex(const std::string& language)
{
    const int idx = CfgLib::FindSupportedLanguageIndex(language);
    return idx >= 0 ? idx : 0;
}

// The slider is STEPPED, not linear: 100 m steps up to 5 km (every island view distance), 500 m to
// 20 km, 5 km to the whole-world maximum. Linear 100 m steps over 100 m .. 150 km were 1,499
// positions; a mouse drag moved several hundred metres a pixel and 800 m could no longer be picked
// (tester report, 2026-10-04). Each segment: the distance it ends at, and its step.
struct ViewDistanceSegment
{
    float end;
    float step;
};
constexpr ViewDistanceSegment kViewDistanceSegments[] = {
    {5000.0f, 100.0f},
    {20000.0f, 500.0f},
    {GameSettingsConfig::kMaxViewDistance, 5000.0f},
};

int ViewDistanceToSliderImpl(float value)
{
    const float clamped = ClampPreferredViewDistance(value);
    float start = GameSettingsConfig::kMinViewDistance;
    int base = 0;
    for (const ViewDistanceSegment& seg : kViewDistanceSegments)
    {
        if (clamped <= seg.end)
            return base + (int)std::lround((clamped - start) / seg.step);
        base += (int)std::lround((seg.end - start) / seg.step);
        start = seg.end;
    }
    return base;
}

float SliderToViewDistanceImpl(int slider)
{
    int left = std::clamp(slider, 0, GamePage::ViewDistanceSliderMax());
    float start = GameSettingsConfig::kMinViewDistance;
    for (const ViewDistanceSegment& seg : kViewDistanceSegments)
    {
        const int steps = (int)std::lround((seg.end - start) / seg.step);
        if (left <= steps)
            return start + left * seg.step;
        left -= steps;
        start = seg.end;
    }
    return start;
}
} // namespace

const char* GamePage::TitleText() const
{
    return LocalizeString("STR_DISP_MAIN_OPT_GAME");
}

int GamePage::ViewDistanceToSlider(float value)
{
    return ViewDistanceToSliderImpl(value);
}

float GamePage::SliderToViewDistance(int slider)
{
    return SliderToViewDistanceImpl(slider);
}

int GamePage::ViewDistanceSliderMax()
{
    return ViewDistanceToSliderImpl(GameSettingsConfig::kMaxViewDistance);
}

const char* GamePage::CloseLabel()
{
    return LocalizeString("STR_DISP_CLOSE");
}

const char* GamePage::CloseDescription()
{
    return LocalizeString("STR_DISP_MAIN_OPT_CLOSE_DESC");
}

void GamePage::OnReshown(OptionsShell& shell)
{
    m_provider.SetCloseTexts(CloseLabel(), CloseDescription());
    ScrollListPage::OnReshown(shell);
}

void GamePage::Unmount(OptionsShell& shell)
{
    SaveGameSettings();
    UserConfig_SaveDifficulties(USER_CONFIG);
    ScrollListPage::Unmount(shell);
}

const char* GamePage::GameProvider::RowLabel(int row) const
{
    switch (row)
    {
        case kRowTextLanguage:
            return LocalizeString("STR_DISP_MAIN_OPT_GAME_TEXT_LANGUAGE");
        case kRowVoiceLanguage:
            return LocalizeString("STR_DISP_MAIN_OPT_GAME_VOICE_LANGUAGE");
        case kRowViewDistance:
            return LocalizeString("STR_DISP_MAIN_OPT_GAME_VIEW_DISTANCE");
        case kRowRespectMissionViewDistance:
            return LocalizeString("STR_DISP_MAIN_OPT_GAME_RESPECT_MISSION_VIEW_DISTANCE");
        case kRowBlood:
            return LocalizeString("STR_DISP_MAIN_OPT_GAME_BLOOD");
        case kRowSubtitles:
            return LocalizeString("STR_DISP_MAIN_OPT_GAME_SUBTITLES");
        case kRowRadioSubtitles:
            return LocalizeString("STR_DISP_MAIN_OPT_GAME_RADIO_SUBTITLES");
        case kRowVanillaHeader:
            return VanillaText("Klassisch / Vanilla", "Classic / Vanilla");
        case kRowEditorStyle:
            return VanillaText("Missionseditor", "Mission editor");
        default:
            return "";
    }
}

const char* GamePage::GameProvider::RowDescription(int row) const
{
    switch (row)
    {
        case kRowTextLanguage:
            return LocalizeString("STR_DISP_MAIN_OPT_GAME_TEXT_LANGUAGE_DESC");
        case kRowVoiceLanguage:
            return LocalizeString("STR_DISP_MAIN_OPT_GAME_VOICE_LANGUAGE_DESC");
        case kRowViewDistance:
            return LocalizeString("STR_DISP_MAIN_OPT_GAME_VIEW_DISTANCE_DESC");
        case kRowRespectMissionViewDistance:
            return LocalizeString("STR_DISP_MAIN_OPT_GAME_RESPECT_MISSION_VIEW_DISTANCE_DESC");
        case kRowBlood:
            return LocalizeString("STR_DISP_MAIN_OPT_GAME_BLOOD_DESC");
        case kRowSubtitles:
            return LocalizeString("STR_DISP_MAIN_OPT_GAME_SUBTITLES_DESC");
        case kRowRadioSubtitles:
            return LocalizeString("STR_DISP_MAIN_OPT_GAME_RADIO_SUBTITLES_DESC");
        case kRowVanillaHeader:
            return VanillaText("Teile von Open Poseidon auf den Original-Stil von Cold War Assault stellen.",
                               "Switch parts of Open Poseidon back to the original Cold War Assault style.");
        case kRowEditorStyle:
            return VanillaText("Klassisch: der Original-Editor von Cold War Assault. Erweitert: der Editor aus VBS1 "
                               "Remastered mit Werkzeugleiste, Missionsbaum, Inspektor und NATO-Symbolen. Die "
                               "Missionen bleiben gleich. Gilt ab dem n\xC3\xA4" "chsten \xC3\x96" "ffnen des Editors.",
                               "Classic: the original Cold War Assault editor. Extended: the VBS1 Remastered editor "
                               "with tool rail, mission tree, inspector and NATO symbols. Missions stay the same. "
                               "Applies the next time the editor opens.");
        default:
            return "";
    }
}

OptionsScrollList::RowDef GamePage::GameProvider::RowFor(int row) const
{
    RefreshToggleTexts();

    switch (row)
    {
        case kRowTextLanguage:
            return {502, CfgLib::LanguageRegistry::Instance().DisplayNamePtrs(),
                    CfgLib::LanguageRegistry::Instance().Count()};
        case kRowVoiceLanguage:
            // Only languages the game provides dubbing for (hasVoice), not the full text set.
            return {512, CfgLib::LanguageRegistry::Instance().VoiceDisplayNamePtrs(),
                    CfgLib::LanguageRegistry::Instance().VoiceCount()};
        case kRowViewDistance:
            // One arrow press is 100m even though the supported range reaches 50km.
            return {522, nullptr, -1, GamePage::ViewDistanceSliderMax(), 1};
        case kRowRespectMissionViewDistance:
            return {532, m_toggleOptions.data(), 2};
        case kRowBlood:
            return {542, m_toggleOptions.data(), 2};
        case kRowSubtitles:
            return {552, m_toggleOptions.data(), 2};
        case kRowRadioSubtitles:
            return {562, m_toggleOptions.data(), 2};
        case kRowVanillaHeader:
            return {572, nullptr, 0};
        case kRowEditorStyle:
            return {582, m_editorStyleOptions.data(), 2};
        default:
            return {-1, nullptr, 0};
    }
}

void GamePage::GameProvider::RefreshToggleTexts() const
{
    m_toggleText[0] = LocalizeString("STR_DISABLED");
    m_toggleText[1] = LocalizeString("STR_ENABLED");
    m_toggleOptions[0] = m_toggleText[0].c_str();
    m_toggleOptions[1] = m_toggleText[1].c_str();
    m_editorStyleText[EditorStyle::kClassic] = VanillaText("Klassisch (Vanilla)", "Classic (vanilla)");
    m_editorStyleText[EditorStyle::kExtended] = VanillaText("Erweitert (VBS-Stil)", "Extended (VBS style)");
    m_editorStyleOptions[0] = m_editorStyleText[0].c_str();
    m_editorStyleOptions[1] = m_editorStyleText[1].c_str();
}

int GamePage::GameProvider::RowValue(int row) const
{
    switch (row)
    {
        case kRowTextLanguage:
            return CurrentLanguageIndex((const char*)GLanguage);
        case kRowVoiceLanguage:
        {
            // Index into the voice-capable subset; fall back to the first (English) if the
            // persisted voice language isn't voice-capable (e.g. an old config or a text-only pick).
            const int v = CfgLib::LanguageRegistry::Instance().VoiceIndexOf(GetSelectedVoiceLanguage());
            return v < 0 ? 0 : v;
        }
        case kRowViewDistance:
            return GamePage::ViewDistanceToSlider(GetSelectedPreferredViewDistance());
        case kRowRespectMissionViewDistance:
            return GetRespectMissionViewDistance() ? 1 : 0;
        case kRowBlood:
            return ENGINE_CONFIG.blood ? 1 : 0;
        case kRowSubtitles:
            return USER_CONFIG.showTitles ? 1 : 0;
        case kRowRadioSubtitles:
            return GChatList.Enabled() ? 1 : 0;
        case kRowEditorStyle:
            return EditorStyle::Setting();
        default:
            return 0;
    }
}

void GamePage::GameProvider::SetRowValue(int row, int value)
{
    if (row == kRowVanillaHeader)
        return;
    if (row == kRowEditorStyle)
    {
        // saved to game.cfg with the page (SaveGameSettings in Unmount); applies at the next editor open
        if (value == EditorStyle::kClassic || value == EditorStyle::kExtended)
            EditorStyle::SetSetting(value);
        return;
    }
    if (row == kRowBlood || row == kRowSubtitles || row == kRowRadioSubtitles || row == kRowRespectMissionViewDistance)
    {
        if (value < 0 || value >= 2)
            return;
    }
    else if (row == kRowViewDistance)
    {
        value = std::clamp(value, 0, GamePage::ViewDistanceSliderMax());
    }
    else if (row == kRowVoiceLanguage)
    {
        // Voice row indexes the voice-capable subset, not the full language set.
        if (value < 0 || value >= CfgLib::LanguageRegistry::Instance().VoiceCount())
            return;
    }
    else if (value < 0 || value >= CfgLib::LanguageRegistry::Instance().Count())
    {
        return;
    }

    switch (row)
    {
        case kRowTextLanguage:
            SetLanguage(RString(CfgLib::LanguageRegistry::Instance().Languages()[value].name.c_str()));
            return;
        case kRowVoiceLanguage:
            SetSelectedVoiceLanguage(CfgLib::LanguageRegistry::Instance().VoiceNameAt(value));
            return;
        case kRowViewDistance:
            SetSelectedPreferredViewDistance(GamePage::SliderToViewDistance(value));
            ApplyCurrentMissionViewDistance();
            return;
        case kRowRespectMissionViewDistance:
            SetRespectMissionViewDistance(value != 0);
            ApplyCurrentMissionViewDistance();
            return;
        case kRowBlood:
            ENGINE_CONFIG.blood = value != 0;
            return;
        case kRowSubtitles:
            USER_CONFIG.showTitles = value != 0;
            return;
        case kRowRadioSubtitles:
            GChatList.Enable(value != 0);
            return;
    }
}

OptionsScrollList::Kind GamePage::GameProvider::RowKind(int row) const
{
    if (row == kRowViewDistance)
        return OptionsScrollList::KindSlider;
    if (row == kRowBlood || row == kRowSubtitles || row == kRowRadioSubtitles || row == kRowRespectMissionViewDistance)
        return OptionsScrollList::KindBoolean;
    if (row == kRowVanillaHeader)
        return OptionsScrollList::KindHeader;
    return OptionsScrollList::Provider::RowKind(row);
}

const char* GamePage::GameProvider::SliderValueText(int row) const
{
    if (row != kRowViewDistance)
        return nullptr;

    char buffer[32];
    snprintf(buffer, sizeof(buffer), LocalizeString("STR_DISP_MAIN_OPT_GAME_VIEW_DISTANCE_FORMAT"),
             (int)std::lround(GetSelectedPreferredViewDistance()));
    m_sliderValueText = buffer;
    return m_sliderValueText.c_str();
}

} // namespace Poseidon
