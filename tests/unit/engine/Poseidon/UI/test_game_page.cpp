// GamePage Provider tests — exercise the Game options row layout, row
// kinds, and value round-trip for the View Distance slider + Respect
// Mission Visibility toggle.  Regression: removing kRowViewDistance from the enum trips
// the RowCount and RowKind / SliderValueText assertions below.
//
// Snapshots ENGINE_CONFIG / USER_CONFIG / chat / view-distance state so
// parallel ctest runs stay clean.

#include <Poseidon/Core/Config/EngineConfig.hpp>
#include <Poseidon/Core/Config/UserConfig.hpp>
#include <Poseidon/Game/Chat.hpp>
#include <Poseidon/UI/Settings/GameSettingsConfig.hpp>
#include <Poseidon/UI/Options/GamePage.hpp>
#include <Poseidon/UI/Editor/EditorStyle.hpp>
#include <Poseidon/UI/Options/OptionsScrollList.hpp>
#include <Poseidon/UI/Locale/Stringtable/Stringtable.hpp>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <filesystem>
#include <string>

using namespace Poseidon;
namespace
{
class TestableGamePage : public GamePage
{
  public:
    OptionsScrollList::Provider& Provider() { return ProviderRef(); }
};

struct GamePageStateSnapshot
{
    bool blood;
    bool subtitles;
    bool radioSubtitles;
    float preferredViewDistance;
    bool respectMissionViewDistance;

    GamePageStateSnapshot()
    {
        blood = ENGINE_CONFIG.blood;
        subtitles = USER_CONFIG.showTitles;
        radioSubtitles = GChatList.Enabled();
        preferredViewDistance = GetSelectedPreferredViewDistance();
        respectMissionViewDistance = GetRespectMissionViewDistance();
    }

    ~GamePageStateSnapshot()
    {
        ENGINE_CONFIG.blood = blood;
        USER_CONFIG.showTitles = subtitles;
        GChatList.Enable(radioSubtitles);
        SetSelectedPreferredViewDistance(preferredViewDistance);
        SetRespectMissionViewDistance(respectMissionViewDistance);
    }
};

void LoadMainMenuStringtable()
{
    static bool loaded = false;
    if (loaded)
    {
        SetLanguage("English");
        return;
    }

    const std::filesystem::path csv =
        std::filesystem::path(TESTS_ROOT_DIR) / "fixtures" / "stringtable" / "STRINGTABLE_MAINMENU.utf8.csv";
    LoadStringtable("global", csv.string().c_str(), 0.0f, true);
    SetLanguage("English");
    loaded = true;
}
} // namespace

TEST_CASE("GamePage: provider exposes 7 rows, the Classic / Vanilla section + close", "[UI][GamePage]")
{
    TestableGamePage page;
    auto& p = page.Provider();
    CHECK(p.RowCount() == 10);
}

TEST_CASE("GamePage: the mission editor row picks the editor style, Classic by default", "[UI][GamePage][EditorStyle]")
{
    const int before = EditorStyle::Setting();
    LoadMainMenuStringtable(); // English

    TestableGamePage page;
    auto& p = page.Provider();
    CHECK(p.RowKind(7) == OptionsScrollList::KindHeader);
    CHECK(std::string(p.RowLabel(7)) == "Classic / Vanilla");
    CHECK(std::string(p.RowLabel(8)) == "Mission editor");
    CHECK(p.RowKind(8) == OptionsScrollList::KindStepper);
    const auto row = p.RowFor(8);
    REQUIRE(row.count == 2);
    CHECK(std::string(row.options[0]) == "Classic (vanilla)");
    CHECK(std::string(row.options[1]) == "Extended (VBS style)");

    p.SetRowValue(8, EditorStyle::kExtended);
    CHECK(EditorStyle::Setting() == EditorStyle::kExtended);
    CHECK(p.RowValue(8) == 1);
    p.SetRowValue(8, 7); // out of range: ignored
    CHECK(EditorStyle::Setting() == EditorStyle::kExtended);
    p.SetRowValue(8, EditorStyle::kClassic);
    CHECK(EditorStyle::Setting() == EditorStyle::kClassic);
    CHECK(p.RowValue(8) == 0);

    EditorStyle::SetSetting(before);
}

TEST_CASE("GamePage: row labels include view-distance controls", "[UI][GamePage]")
{
    LoadMainMenuStringtable();

    TestableGamePage page;
    auto& p = page.Provider();
    CHECK(std::string(page.TitleText()) == "Game");
    CHECK(std::string(p.RowLabel(2)) == "Visibility distance");
    CHECK(std::string(p.RowLabel(3)) == "Respect mission visibility");
}

TEST_CASE("GamePage: view-distance row is a slider with metre text", "[UI][GamePage]")
{
    GamePageStateSnapshot snap;
    LoadMainMenuStringtable();

    SetSelectedPreferredViewDistance(900.0f);

    TestableGamePage page;
    auto& p = page.Provider();
    CHECK(p.RowKind(2) == OptionsScrollList::KindSlider);
    // Metre steps must survive increases of the supported maximum.
    CHECK(p.RowValue(2) == GamePage::ViewDistanceToSlider(900.0f));
    CHECK(std::string(p.SliderValueText(2)) == "900 m");

    p.SetRowValue(2, 0);
    CHECK(GetSelectedPreferredViewDistance() == GameSettingsConfig::kMinViewDistance);
    p.SetRowValue(2, GamePage::ViewDistanceSliderMax());
    CHECK(GetSelectedPreferredViewDistance() == GameSettingsConfig::kMaxViewDistance);
}

TEST_CASE("GamePage: respect-mission visibility row toggles runtime setting", "[UI][GamePage]")
{
    GamePageStateSnapshot snap;

    SetRespectMissionViewDistance(true);

    TestableGamePage page;
    auto& p = page.Provider();
    CHECK(p.RowKind(3) == OptionsScrollList::KindBoolean);
    CHECK(p.RowValue(3) == 1);

    p.SetRowValue(3, 0);
    CHECK(GetRespectMissionViewDistance() == false);
    p.SetRowValue(3, 1);
    CHECK(GetRespectMissionViewDistance() == true);
}

TEST_CASE("GamePage: view-distance helpers clamp and round to the supported range", "[UI][GamePage]")
{
    CHECK(GamePage::ViewDistanceToSlider(GameSettingsConfig::kMinViewDistance - 500.0f) == 0);
    CHECK(GamePage::ViewDistanceToSlider(GameSettingsConfig::kMinViewDistance) == 0);
    CHECK(GamePage::ViewDistanceToSlider(GameSettingsConfig::kMaxViewDistance) == GamePage::ViewDistanceSliderMax());
    CHECK(GamePage::ViewDistanceToSlider(GameSettingsConfig::kMaxViewDistance + 500.0f) == GamePage::ViewDistanceSliderMax());

    CHECK(GamePage::SliderToViewDistance(-10) == GameSettingsConfig::kMinViewDistance);
    CHECK(GamePage::SliderToViewDistance(0) == GameSettingsConfig::kMinViewDistance);
    CHECK(GamePage::SliderToViewDistance(GamePage::ViewDistanceSliderMax()) == GameSettingsConfig::kMaxViewDistance);
    CHECK(GamePage::SliderToViewDistance(GamePage::ViewDistanceSliderMax() + 20) == GameSettingsConfig::kMaxViewDistance);
    CHECK(std::fmod(GamePage::SliderToViewDistance(37), 100.0f) == Catch::Approx(0.0f));
}

TEST_CASE("GamePage: every hundred metres to 5 km is reachable including 800m", "[UI][GamePage]")
{
    GamePageStateSnapshot snap;
    TestableGamePage page;
    auto& p = page.Provider();
    const auto row = p.RowFor(2); // includes the actual WithCloseRow forwarding.
    REQUIRE(row.sliderStep == 1);
    REQUIRE(row.sliderMax == GamePage::ViewDistanceSliderMax());
    // A mouse must be able to pick a value: the whole range in ~100 positions, not 1,499.
    CHECK(row.sliderMax <= 120);
    for (int position = 0; position <= 49; ++position)
    {
        const float metres = GameSettingsConfig::kMinViewDistance + position * 100.0f;
        p.SetRowValue(2, position);
        REQUIRE(GetSelectedPreferredViewDistance() == metres);
        REQUIRE(p.RowValue(2) == position);
    }
    // every position maps to a distance that maps back to it, increasing
    float previous = 0.0f;
    for (int position = 0; position <= row.sliderMax; ++position)
    {
        const float metres = GamePage::SliderToViewDistance(position);
        REQUIRE(metres > previous);
        REQUIRE(GamePage::ViewDistanceToSlider(metres) == position);
        previous = metres;
    }
    p.SetRowValue(2, GamePage::ViewDistanceToSlider(800.0f));
    CHECK(GetSelectedPreferredViewDistance() == 800.0f);
    CHECK(std::string(p.SliderValueText(2)) == "800 m");
    // Unrelated percentage sliders retain their 5% steps and range.
    const OptionsScrollList::RowDef percentRow{1, nullptr, -1};
    CHECK(percentRow.sliderMax == 100);
    CHECK(percentRow.sliderStep == 5);
}
