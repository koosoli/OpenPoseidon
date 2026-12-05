// Mission editor dialogs - see EditorDialogs.hpp. The functions behind them come from the
// VBS1 Remastered fork's editor (EditorOps / EditorWindows, GPL-3.0-or-later); the dialogs are
// our own, built on the stock Rsc control classes.
#include <Poseidon/UI/Map/EditorDialogs.hpp>

#include <Poseidon/Core/Global.hpp>
#include <Poseidon/Core/resincl.hpp>
#include <Poseidon/IO/ParamFileExt.hpp>
#include <Poseidon/UI/Controls/UIControlsWidgets.hpp>
#include <Poseidon/UI/Locale/Stringtable/Stringtable.hpp>

#include <cstdio>
#include <string>

namespace Poseidon
{
namespace
{
constexpr int PanelId = 63110;
constexpr int TitleId = 63111;
constexpr int ListId = 63112;
constexpr int StatusId = 63113;
constexpr int NameId = 63114;
constexpr int SaveId = 63115;
constexpr int PlaceId = 63116;
constexpr int DeleteId = 63117;
constexpr int CloseId = 63118;
constexpr int ContinueId = 63119;
constexpr int ShowId = 63120;
constexpr int TextId = 63121;
constexpr int NameLabelId = 63122;

std::string Loc(const char* key, const char* fallback)
{
    return LocalizeStringWithFallback(key, fallback);
}
} // namespace

// ------------------------------------------------------------------ base

EditorCodeDisplay::EditorCodeDisplay(ControlsContainer* parent) : Display(parent)
{
    _enableSimulation = false;
    _enableDisplay = false;
}

void EditorCodeDisplay::AddControl(const char* base, const char* name, int id, const char* text, float x, float y,
                                   float w, float h, bool multiline, bool isDefault)
{
    const ParamEntry* inherited = Res.FindEntry(base);
    if (!inherited || !inherited->IsClass())
        return;
    ParamClass* cls = _resources.AddClass(name);
    cls->Add("idc", id);
    cls->Add("text", RString(text));
    cls->Add("x", x);
    cls->Add("y", y);
    cls->Add("w", w);
    cls->Add("h", h);
    cls->Add("sizeEx", id == TitleId ? 0.032f : 0.026f);
    if (const ParamEntry* inheritedSize = inherited->FindEntry("size"))
        cls->Add("size", static_cast<float>(*inheritedSize) * 1.3f);
    cls->Add("rowHeight", 0.03f);
    const auto color = [&](const char* key, float r, float g, float b, float a) {
        ParamEntry* values = cls->AddArray(key);
        for (float value : {r, g, b, a})
            values->AddValue(value);
    };
    color("colorText", 0.94f, 0.95f, 0.97f, 1.0f);
    // a list box draws its selection bar in colorText and the selected row in colorSelect
    if (id == ListId)
        color("colorSelect", 0.03f, 0.08f, 0.14f, 1.0f);
    else
        color("colorSelect", 1.0f, 1.0f, 1.0f, 1.0f);
    color("colorActive", 0.24f, 0.38f, 0.49f, 1.0f);
    const bool button = std::string(base) == "RscButton";
    const bool edit = std::string(base) == "RscEdit";
    color("colorBackground", button ? 0.12f : 0.04f, button ? 0.19f : 0.05f, button ? 0.25f : 0.065f,
          id == PanelId ? 0.94f : (button || edit ? 1.0f : 0.0f));
    if (multiline)
    {
        cls->Add("style", ST_MULTI);
        cls->Add("lineSpacing", 1.0f);
    }
    if (isDefault)
        cls->Add("default", 1); // Enter presses it
    cls->SetBase(inherited->GetClassInterface());
    LoadControl(*cls);
}

void EditorCodeDisplay::SetText(int idc, const std::string& text)
{
    if (auto* ctrl = dynamic_cast<CStatic*>(GetCtrl(idc)))
        ctrl->SetText(text.c_str());
}

// ------------------------------------------------------------------ templates

DisplayEditorTemplates::DisplayEditorTemplates(ControlsContainer* parent, ArcadeTemplate* t, Vector3Par pos)
    : EditorCodeDisplay(parent), _template(t), _pos(pos)
{
    _idd = IDD_EDITOR_TEMPLATES;
    AddControl("RscText", "Panel", PanelId, "", 0.16f, 0.12f, 0.68f, 0.74f);
    AddControl("RscText", "Title", TitleId, Loc("STR_OP_EDN_TPL_TITLE", "COMPOSITION TEMPLATES").c_str(), 0.18f, 0.13f,
               0.64f, 0.05f);
    AddControl("RscText", "NameLabel", NameLabelId, Loc("STR_OP_EDN_TPL_NAME", "Name:").c_str(), 0.18f, 0.195f, 0.08f,
               0.04f);
    AddControl("RscEdit", "Name", NameId, "", 0.26f, 0.195f, 0.36f, 0.04f);
    AddControl("RscButton", "Save", SaveId, Loc("STR_OP_EDN_TPL_SAVE", "Save selection").c_str(), 0.635f, 0.195f,
               0.185f, 0.04f, false, true);
    AddControl("RscListBox", "List", ListId, "", 0.18f, 0.255f, 0.64f, 0.44f);
    AddControl("RscText", "Status", StatusId, "", 0.18f, 0.705f, 0.64f, 0.06f, true);
    AddControl("RscButton", "Place", PlaceId, Loc("STR_OP_EDN_TPL_PLACE", "Place at cursor").c_str(), 0.18f, 0.785f,
               0.2f, 0.045f);
    AddControl("RscButton", "Delete", DeleteId, Loc("STR_OP_EDN_TPL_DELETE", "Delete").c_str(), 0.40f, 0.785f, 0.2f,
               0.045f);
    AddControl("RscButton", "Close", CloseId, Loc("STR_OP_EDN_CLOSE", "Close").c_str(), 0.62f, 0.785f, 0.2f, 0.045f);

    // the name field starts with what the selection holds
    ArcadeTemplate sel;
    if (_template && EditorOps::ExtractSelection(*_template, sel))
    {
        if (auto* edit = dynamic_cast<CEdit*>(GetCtrl(NameId)))
            edit->SetText(EditorOps::SummaryText(EditorOps::Summarize(sel)).c_str());
        SetText(StatusId, Loc("STR_OP_EDN_TPL_HINT_SEL",
                              "Name the selection and press Save selection, or pick a template and Place it."));
    }
    else
        SetText(StatusId, Loc("STR_OP_EDN_TPL_HINT_NOSEL",
                              "Nothing is selected: drag a box round units on the map (Ctrl adds) to save them. "
                              "Pick a template and press Place to put it at the cursor."));
    Fill(0);
    if (_list.size() > 0 && !(_template && EditorOps::ExtractSelection(*_template, sel)))
        FocusCtrl(PlaceId);
}

void DisplayEditorTemplates::Fill(int select)
{
    _list = EditorOps::ListTemplates();
    auto* list = dynamic_cast<CListBox*>(GetCtrl(ListId));
    if (!list)
        return;
    list->ClearStrings();
    for (const auto& ti : _list)
    {
        std::string row = ti.name + "  -  " + EditorOps::SummaryText(ti.sum);
        if (!ti.world.empty())
            row += "  [" + ti.world + "]";
        if (!ti.created.empty())
            row += "  " + ti.created;
        list->AddString(row.c_str());
    }
    if (_list.empty())
        list->AddString(Loc("STR_OP_EDN_TPL_NONE", "(no templates saved yet)").c_str());
    list->SetCurSel(_list.empty() ? 0 : std::max(0, std::min(select, (int)_list.size() - 1)));
}

void DisplayEditorTemplates::PlaceSelected()
{
    auto* list = dynamic_cast<CListBox*>(GetCtrl(ListId));
    const int i = list ? list->GetCurSel() : -1;
    if (!_template || i < 0 || i >= (int)_list.size())
        return;
    ArcadeTemplate tpl;
    if (!EditorOps::LoadTemplate(_list[i].file, tpl))
    {
        SetText(StatusId, Loc("STR_OP_EDN_TPL_LOADFAIL", "The template could not be read."));
        return;
    }
    EditorOps::Place(*_template, tpl, _pos, 0);
    _placed = true;
    Exit(IDC_OK);
}

void DisplayEditorTemplates::OnButtonClicked(int idc)
{
    switch (idc)
    {
        case SaveId:
        {
            ArcadeTemplate sel;
            if (!_template || !EditorOps::ExtractSelection(*_template, sel))
            {
                SetText(StatusId, Loc("STR_OP_EDN_TPL_NOSEL", "Nothing is selected to save."));
                return;
            }
            std::string name;
            if (auto* edit = dynamic_cast<CEdit*>(GetCtrl(NameId)))
                name = (const char*)edit->GetText();
            if (name.empty())
                name = EditorOps::SummaryText(EditorOps::Summarize(sel));
            const std::string path = EditorOps::SaveTemplate(sel, name, std::string());
            if (path.empty())
                SetText(StatusId, Loc("STR_OP_EDN_TPL_SAVEFAIL", "The template could not be saved."));
            else
            {
                SetText(StatusId, Loc("STR_OP_EDN_TPL_SAVED", "Saved: ") + path);
                Fill(0);
                FocusCtrl(PlaceId); // Enter now places the template just saved
            }
            return;
        }
        case PlaceId:
            PlaceSelected();
            return;
        case DeleteId:
        {
            auto* list = dynamic_cast<CListBox*>(GetCtrl(ListId));
            const int i = list ? list->GetCurSel() : -1;
            if (i >= 0 && i < (int)_list.size())
            {
                EditorOps::DeleteTemplate(_list[i].file);
                SetText(StatusId, Loc("STR_OP_EDN_TPL_DELETED", "Deleted: ") + _list[i].name);
                Fill(i);
            }
            return;
        }
        case CloseId:
        case IDC_CANCEL:
            Exit(IDC_CANCEL);
            return;
        default:
            Display::OnButtonClicked(idc);
    }
}

void DisplayEditorTemplates::OnLBDblClick(int idc, int curSel)
{
    if (idc == ListId)
        PlaceSelected();
    else
        Display::OnLBDblClick(idc, curSel);
}

// ------------------------------------------------------------------ mission check

DisplayEditorCheck::DisplayEditorCheck(ControlsContainer* parent, const std::vector<EditorOps::Issue>& issues,
                                       const std::string& continueLabel)
    : EditorCodeDisplay(parent), _issues(issues)
{
    _idd = IDD_EDITOR_CHECK;
    const int errors = EditorOps::CountErrors(_issues);
    const int warnings = (int)_issues.size() - errors;
    char title[160];
    if (_issues.empty())
        snprintf(title, sizeof(title), "%s", Loc("STR_OP_EDN_CHK_TITLE_OK", "MISSION CHECK - no problems found").c_str());
    else
        snprintf(title, sizeof(title), Loc("STR_OP_EDN_CHK_TITLE", "MISSION CHECK - %d error(s), %d warning(s)").c_str(),
                 errors, warnings);
    AddControl("RscText", "Panel", PanelId, "", 0.16f, 0.16f, 0.68f, 0.66f);
    AddControl("RscText", "Title", TitleId, title, 0.18f, 0.17f, 0.64f, 0.05f);
    AddControl("RscListBox", "List", ListId, "", 0.18f, 0.235f, 0.64f, 0.42f);
    AddControl("RscText", "Status", StatusId,
               Loc("STR_OP_EDN_CHK_HINT", "Double-click an entry, or select it and press Show on map.").c_str(), 0.18f,
               0.665f, 0.64f, 0.05f, true);
    const bool cont = !continueLabel.empty();
    AddControl("RscButton", "Show", ShowId, Loc("STR_OP_EDN_CHK_SHOW", "Show on map").c_str(), 0.18f, 0.74f, 0.2f,
               0.045f);
    if (cont)
        AddControl("RscButton", "Continue", ContinueId, continueLabel.c_str(), 0.40f, 0.74f, 0.2f, 0.045f, false, true);
    AddControl("RscButton", "Close", CloseId, Loc("STR_OP_EDN_CLOSE", "Close").c_str(), 0.62f, 0.74f, 0.2f, 0.045f,
               false, !cont);

    if (auto* list = dynamic_cast<CListBox*>(GetCtrl(ListId)))
    {
        for (const auto& is : _issues)
        {
            const std::string row = std::string(is.severity >= 2 ? "ERROR    " : "warning  ") + is.text;
            const int k = list->AddString(row.c_str());
            list->SetFtColor(k, is.severity >= 2 ? PackedColor(Color(1.0f, 0.45f, 0.4f, 1.0f))
                                                 : PackedColor(Color(1.0f, 0.85f, 0.4f, 1.0f)));
        }
        if (_issues.empty())
            list->AddString(Loc("STR_OP_EDN_CHK_NONE", "Nothing to report.").c_str());
        list->SetCurSel(0);
    }
}

void DisplayEditorCheck::OnButtonClicked(int idc)
{
    switch (idc)
    {
        case ShowId:
        {
            auto* list = dynamic_cast<CListBox*>(GetCtrl(ListId));
            const int i = list ? list->GetCurSel() : -1;
            if (i >= 0 && i < (int)_issues.size() && _issues[i].hasPos)
            {
                _showPos = _issues[i].pos;
                Exit(IDC_EDITOR_CHECK_SHOW);
            }
            else
                SetText(StatusId, Loc("STR_OP_EDN_CHK_NOPOS", "This entry has no place on the map."));
            return;
        }
        case ContinueId:
            Exit(IDC_OK);
            return;
        case CloseId:
        case IDC_CANCEL:
            Exit(IDC_CANCEL);
            return;
        default:
            Display::OnButtonClicked(idc);
    }
}

void DisplayEditorCheck::OnLBDblClick(int idc, int curSel)
{
    if (idc == ListId)
        OnButtonClicked(ShowId);
    else
        Display::OnLBDblClick(idc, curSel);
}

// ------------------------------------------------------------------ help

std::string EditorHelpText()
{
    return Loc("STR_OP_EDN_HELP_TEXT",
               "F1 units   F2 groups   F3 triggers   F4 waypoints   F5 synchronize   F6 markers\n"
               "Ctrl+Z  undo                      Ctrl+Y / Ctrl+Shift+Z  redo\n"
               "Ctrl+C  copy selection            Ctrl+X / Shift+Del  cut\n"
               "Ctrl+V  paste at cursor           Ctrl+Shift+V  paste in place\n"
               "        (the clipboard is kept in the profile and survives into the next mission)\n"
               "Ctrl+T  composition templates: save the selection, place a saved one at the cursor\n"
               "Ctrl+K  mission check (also runs before Save and Preview)\n"
               "Ctrl+M  NATO symbols and trigger zones on / off\n"
               "Del  delete the item under the cursor     drag  move     drag a box  select (Ctrl adds)\n"
               "Num 5  centre on the player     F10  this help");
}

DisplayEditorHelp::DisplayEditorHelp(ControlsContainer* parent) : EditorCodeDisplay(parent)
{
    _idd = IDD_EDITOR_HELP;
    AddControl("RscText", "Panel", PanelId, "", 0.12f, 0.2f, 0.76f, 0.56f);
    AddControl("RscText", "Title", TitleId, Loc("STR_OP_EDN_HELP_TITLE", "MISSION EDITOR - KEYS").c_str(), 0.14f,
               0.21f, 0.72f, 0.05f);
    AddControl("RscText", "Text", TextId, EditorHelpText().c_str(), 0.14f, 0.27f, 0.72f, 0.4f, true);
    AddControl("RscButton", "Close", CloseId, Loc("STR_OP_EDN_CLOSE", "Close").c_str(), 0.66f, 0.69f, 0.2f, 0.045f,
               false, true);
}

void DisplayEditorHelp::OnButtonClicked(int idc)
{
    if (idc == CloseId || idc == IDC_CANCEL || idc == IDC_OK)
        Exit(IDC_CANCEL);
    else
        Display::OnButtonClicked(idc);
}
} // namespace Poseidon
