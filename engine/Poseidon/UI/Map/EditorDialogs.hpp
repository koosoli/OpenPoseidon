#pragma once
// Mission editor dialogs built in code on the stock Rsc control classes (no resource data needed):
// composition templates, the mission check and the editor's key help. The operations behind them
// are in EditorOps; the editor screen (DisplayArcadeMap) opens them.

#include <Poseidon/UI/Controls/UIControls.hpp>
#include <Poseidon/UI/Map/EditorOps.hpp>

#include <string>
#include <vector>

namespace Poseidon
{
constexpr int IDD_EDITOR_TEMPLATES = 63101;
constexpr int IDD_EDITOR_CHECK = 63102;
constexpr int IDD_EDITOR_HELP = 63103;

//! the exit code of the mission check when the user asked to see an issue on the map
constexpr int IDC_EDITOR_CHECK_SHOW = 63150;

//! Code-built dialog base: a dark panel and controls derived from the stock Rsc classes.
class EditorCodeDisplay : public Display
{
  protected:
    ParamFile _resources;
    void AddControl(const char* base, const char* name, int id, const char* text, float x, float y, float w, float h,
                    bool multiline = false, bool isDefault = false);
    void SetText(int idc, const std::string& text);

  public:
    explicit EditorCodeDisplay(ControlsContainer* parent);
};

//! Save the selection as a template, list the saved ones, place or delete one.
class DisplayEditorTemplates : public EditorCodeDisplay
{
    ArcadeTemplate* _template;
    Vector3 _pos;
    std::vector<EditorOps::TemplateInfo> _list;
    void Fill(int select);
    void PlaceSelected();

  public:
    //! `pos`: where a placed template is centred (the mouse on the map when the dialog opened)
    DisplayEditorTemplates(ControlsContainer* parent, ArcadeTemplate* t, Vector3Par pos);
    void OnButtonClicked(int idc) override;
    void OnLBDblClick(int idc, int curSel) override;
    //! true once something was placed (the editor clears its click state)
    bool _placed = false;
};

//! The mission check's result. `continueLabel` non-empty: a button that lets the action go on
//! (exit IDC_OK); "Show on map" exits IDC_EDITOR_CHECK_SHOW with _showPos set.
class DisplayEditorCheck : public EditorCodeDisplay
{
    std::vector<EditorOps::Issue> _issues;

  public:
    DisplayEditorCheck(ControlsContainer* parent, const std::vector<EditorOps::Issue>& issues,
                       const std::string& continueLabel);
    void OnButtonClicked(int idc) override;
    void OnLBDblClick(int idc, int curSel) override;
    Vector3 _showPos = VZero;
};

//! The editor's keys.
class DisplayEditorHelp : public EditorCodeDisplay
{
  public:
    explicit DisplayEditorHelp(ControlsContainer* parent);
    void OnButtonClicked(int idc) override;
};

//! the text of the key help (also used by the tests)
std::string EditorHelpText();
} // namespace Poseidon
