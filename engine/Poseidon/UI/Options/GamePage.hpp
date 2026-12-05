#pragma once

#include <Poseidon/UI/Options/ScrollListPage.hpp>

#include <array>
#include <string>


namespace Poseidon
{
class GamePage : public ScrollListPage
{
  public:
    const char* TitleText() const override;

    static int ViewDistanceToSlider(float value);
    static float SliderToViewDistance(int slider);
    static int ViewDistanceSliderMax();

    void OnReshown(OptionsShell& shell) override;
    void Unmount(OptionsShell& shell) override;

  protected:
    OptionsScrollList::Provider& ProviderRef() override { return m_provider; }

  private:
    static const char* CloseLabel();
    static const char* CloseDescription();

    class GameProvider : public OptionsScrollList::Provider
    {
      public:
        enum : int
        {
            kRowTextLanguage = 0,
            kRowVoiceLanguage = 1,
            kRowViewDistance = 2,
            kRowRespectMissionViewDistance = 3,
            kRowBlood = 4,
            kRowSubtitles = 5,
            kRowRadioSubtitles = 6,
            // Classic / Vanilla (MrDudeX, 2026-12-01): switches back to the stock Cold War Assault look
            kRowVanillaHeader = 7,
            kRowEditorStyle = 8, // the mission editor: Classic (default) / Extended (VBS), EditorStyle.hpp
            kRowCount = 9,
        };

        int RowCount() const override { return kRowCount; }
        const char* RowLabel(int row) const override;
        const char* RowDescription(int row) const override;
        OptionsScrollList::RowDef RowFor(int row) const override;
        int RowValue(int row) const override;
        void SetRowValue(int row, int value) override;
        OptionsScrollList::Kind RowKind(int row) const override;
        const char* SliderValueText(int row) const override;

      private:
        void RefreshToggleTexts() const;
        mutable std::string m_sliderValueText;

        mutable std::array<std::string, 2> m_toggleText;
        mutable std::array<const char*, 2> m_toggleOptions{};
        mutable std::array<std::string, 2> m_editorStyleText;
        mutable std::array<const char*, 2> m_editorStyleOptions{};
    };

    GameProvider m_game;
    OptionsScrollList::WithCloseRow m_provider{m_game, CloseLabel(), CloseDescription()};
};

} // namespace Poseidon
