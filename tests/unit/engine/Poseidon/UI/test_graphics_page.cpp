#include <Poseidon/UI/Options/GraphicsPage.hpp>
#include <Poseidon/UI/Options/OptionsScrollList.hpp>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <string>

using namespace Poseidon;
namespace
{
// ROW INDICES ARE POSITIONS, AND POSITIONS MOVE.  GraphicsProvider's kRow*
// enum is private to GraphicsPage, so these tests address rows by raw index
// and every insertion into the middle of the list shifts the tail.  Current
// order: 0 preset, 1 terrain, 2 objectLod, 3 shadow, 4 particles, 5 grass,
// 6 reflections, 7 effects, 8 vsync, 9 fpsCap, 10 brightness, 11 gamma,
// 12 advanced(header), 13 antiAliasing, 14 supersampling, 15 multitexturing.  If a row is added,
// the failures here are index drift, not behaviour -- renumber, do not delete.
class TestableGraphicsPage : public GraphicsPage
{
  public:
    OptionsScrollList::Provider& Provider() { return ProviderRef(); }
};
} // namespace
TEST_CASE("GraphicsPage brightness slider conversion clamps into range", "[UI][GraphicsPage]")
{
    CHECK(GraphicsPage::BrightnessToSlider(0.1f) == 0);
    CHECK(GraphicsPage::BrightnessToSlider(0.4f) == 0);
    CHECK(GraphicsPage::BrightnessToSlider(1.1f) == 50);
    CHECK(GraphicsPage::BrightnessToSlider(1.8f) == 100);
    CHECK(GraphicsPage::BrightnessToSlider(2.2f) == 100);

    CHECK(GraphicsPage::SliderToBrightness(-10) == Catch::Approx(0.4f));
    CHECK(GraphicsPage::SliderToBrightness(50) == Catch::Approx(1.1f));
    CHECK(GraphicsPage::SliderToBrightness(100) == Catch::Approx(1.8f));
    CHECK(GraphicsPage::SliderToBrightness(120) == Catch::Approx(1.8f));
}

TEST_CASE("GraphicsPage gamma slider conversion clamps into range", "[UI][GraphicsPage]")
{
    CHECK(GraphicsPage::GammaToSlider(0.1f) == 0);
    CHECK(GraphicsPage::GammaToSlider(0.5f) == 0);
    CHECK(GraphicsPage::GammaToSlider(1.4f) == 50);
    CHECK(GraphicsPage::GammaToSlider(2.3f) == 100);
    CHECK(GraphicsPage::GammaToSlider(2.8f) == 100);

    CHECK(GraphicsPage::SliderToGamma(-10) == Catch::Approx(0.5f));
    CHECK(GraphicsPage::SliderToGamma(50) == Catch::Approx(1.4f));
    CHECK(GraphicsPage::SliderToGamma(100) == Catch::Approx(2.3f));
    CHECK(GraphicsPage::SliderToGamma(120) == Catch::Approx(2.3f));
}

// The row text prints one decimal, so every slider position must land on one.
TEST_CASE("GraphicsPage slider values snap to one decimal", "[UI][GraphicsPage]")
{
    for (int s = 0; s <= 100; ++s)
    {
        const float g = GraphicsPage::SliderToGamma(s);
        CHECK(g == Catch::Approx(std::round(g * 10.0f) / 10.0f));
        const float b = GraphicsPage::SliderToBrightness(s);
        CHECK(b == Catch::Approx(std::round(b * 10.0f) / 10.0f));
    }

    CHECK(GraphicsPage::SliderToGamma(GraphicsPage::GammaToSlider(1.2f)) == Catch::Approx(1.2f));
    CHECK(GraphicsPage::SliderToBrightness(GraphicsPage::BrightnessToSlider(1.6f)) == Catch::Approx(1.6f));
}

// Pins brightness and gamma to value text; other slider rows keep percent.
TEST_CASE("GraphicsPage brightness and gamma rows show values, not percentages", "[UI][GraphicsPage]")
{
    TestableGraphicsPage page;
    auto& p = page.Provider();

    // Rows 9/10 are Brightness/Gamma; an unmounted page holds the cfg defaults.
    REQUIRE(p.SliderValueText(9) != nullptr);
    CHECK(std::string(p.SliderValueText(9)) == "1.6");
    REQUIRE(p.SliderValueText(10) != nullptr);
    CHECK(std::string(p.SliderValueText(10)) == "1.2");

    CHECK(p.SliderValueText(7) == nullptr);
}

TEST_CASE("GraphicsPage fps-cap index mapping falls back to unlimited for unknown values", "[UI][GraphicsPage]")
{
    CHECK(GraphicsPage::FpsCapValueToIndex(0) == 0);
    CHECK(GraphicsPage::FpsCapValueToIndex(30) == 1);
    CHECK(GraphicsPage::FpsCapValueToIndex(60) == 2);
    CHECK(GraphicsPage::FpsCapValueToIndex(144) == 5);
    CHECK(GraphicsPage::FpsCapValueToIndex(240) == 6);
    CHECK(GraphicsPage::FpsCapValueToIndex(165) == 0);
}

TEST_CASE("GraphicsPage MSAA index mapping falls back to off for unknown counts", "[UI][GraphicsPage]")
{
    CHECK(GraphicsPage::MsaaSamplesToIndex(0) == 0);
    CHECK(GraphicsPage::MsaaSamplesToIndex(2) == 1);
    CHECK(GraphicsPage::MsaaSamplesToIndex(4) == 2);
    CHECK(GraphicsPage::MsaaSamplesToIndex(8) == 3);
    CHECK(GraphicsPage::MsaaSamplesToIndex(16) == 0);

    for (int i = 0; i < 4; ++i)
        CHECK(GraphicsPage::MsaaSamplesToIndex(GraphicsPage::MsaaIndexToSamples(i)) == i);
    CHECK(GraphicsPage::MsaaIndexToSamples(4) == 0);
    CHECK(GraphicsPage::MsaaIndexToSamples(-1) == 0);
}

TEST_CASE("GraphicsPage render-scale index mapping picks the nearest step", "[UI][GraphicsPage]")
{
    CHECK(GraphicsPage::RenderScaleToIndex(1.0f) == 0);
    CHECK(GraphicsPage::RenderScaleToIndex(1.25f) == 1);
    CHECK(GraphicsPage::RenderScaleToIndex(1.5f) == 2);
    CHECK(GraphicsPage::RenderScaleToIndex(1.75f) == 3);
    CHECK(GraphicsPage::RenderScaleToIndex(2.0f) == 4);

    CHECK(GraphicsPage::RenderScaleToIndex(1.6f) == 2);
    CHECK(GraphicsPage::RenderScaleToIndex(1.05f) == 0);

    for (int i = 0; i < 5; ++i)
        CHECK(GraphicsPage::RenderScaleToIndex(GraphicsPage::RenderScaleIndexToValue(i)) == i);
    CHECK(GraphicsPage::RenderScaleIndexToValue(5) == Catch::Approx(1.0f));
    CHECK(GraphicsPage::RenderScaleIndexToValue(-1) == Catch::Approx(1.0f));
}

TEST_CASE("GraphicsPage anti-aliasing rows round-trip through the provider", "[UI][GraphicsPage]")
{
    TestableGraphicsPage page;
    auto& p = page.Provider();

    // The provider reads the LIVE GraphicsConfig, which on a developer machine
    // carries whatever graphics.cfg says (MSAA 4x here read as index 2 and failed a
    // bare ==0 for months). Round-trip explicit values in both directions instead of
    // assuming this machine's defaults.
    p.SetRowValue(13, 0);
    CHECK(p.RowValue(13) == 0);
    p.SetRowValue(14, 0);
    CHECK(p.RowValue(14) == 0);

    p.SetRowValue(13, 2);
    CHECK(p.RowValue(13) == 2);
    p.SetRowValue(14, 4);
    CHECK(p.RowValue(14) == 4);
}

TEST_CASE("GraphicsPage offers the manual terrain tier last", "[UI][GraphicsPage]")
{
    TestableGraphicsPage page;
    auto& p = page.Provider();

    CHECK(p.RowFor(1).count == 5);
    CHECK(p.RowFor(2).count == 4);

    p.SetRowValue(1, 4);
    CHECK(p.RowValue(1) == 4);
    CHECK(p.RowValue(0) == GraphicsConfig::PresetCustom);

    const std::string description = p.RowDescription(1);
    CHECK(description.find("not recommended") != std::string::npos);
    CHECK(description.find("not fully compatible with the original game") != std::string::npos);
}

TEST_CASE("GraphicsPage multitexturing row is a boolean defaulting to on", "[UI][GraphicsPage]")
{
    TestableGraphicsPage page;
    auto& p = page.Provider();

    CHECK(p.RowKind(15) == OptionsScrollList::KindBoolean);
    CHECK(p.RowValue(15) == 1);

    p.SetRowValue(15, 0);
    CHECK(p.RowValue(15) == 0);
    p.SetRowValue(15, 1);
    CHECK(p.RowValue(15) == 1);
}

// A focusable divider would strand keyboard nav on a row with no value to change.
TEST_CASE("GraphicsPage advanced divider is an unfocusable header", "[UI][GraphicsPage]")
{
    TestableGraphicsPage page;
    auto& p = page.Provider();

    CHECK(p.RowKind(12) == OptionsScrollList::KindHeader);
    CHECK_FALSE(OptionsScrollList::CanRowReceiveFocus(p.RowKind(12)));
}

// REFLECT-001 R.5: Off / Low / Medium / High / Very high, a tier row in the preset bundles.
TEST_CASE("GraphicsPage reflections row offers five steps and joins the preset", "[UI][GraphicsPage]")
{
    TestableGraphicsPage page;
    auto& p = page.Provider();

    CHECK(p.RowFor(6).count == 5);
    CHECK(p.RowValue(6) == 4); // default Very high (Ultra preset)
    CHECK(p.RowValue(0) == GraphicsConfig::PresetUltra);

    p.SetRowValue(6, 2);
    CHECK(p.RowValue(6) == 2);
    CHECK(p.RowValue(0) == GraphicsConfig::PresetCustom);

    p.SetRowValue(0, GraphicsConfig::PresetLow);
    CHECK(p.RowValue(6) == 1);
    p.SetRowValue(0, GraphicsConfig::PresetHigh);
    CHECK(p.RowValue(6) == 3);
}

// PERF-EFFECTS: Low / High, a tier row in the preset bundles (Low preset -> Low, the rest -> High).
TEST_CASE("GraphicsPage effects row offers Low and High and joins the preset", "[UI][GraphicsPage]")
{
    TestableGraphicsPage page;
    auto& p = page.Provider();

    CHECK(p.RowFor(7).count == 2);
    CHECK(p.RowValue(7) == 1); // default High (Ultra preset)
    CHECK(p.RowValue(0) == GraphicsConfig::PresetUltra);

    p.SetRowValue(7, 0);
    CHECK(p.RowValue(7) == 0);
    CHECK(p.RowValue(0) == GraphicsConfig::PresetCustom);

    p.SetRowValue(0, GraphicsConfig::PresetLow);
    CHECK(p.RowValue(7) == 0);
    p.SetRowValue(0, GraphicsConfig::PresetMedium);
    CHECK(p.RowValue(7) == 1);
}
