// SPDX-License-Identifier: GPL-3.0-or-later
//
// Arma 3's Virtual Arsenal (RscDisplayArsenal), run natively. Arma 3 builds it in
// BIS_fnc_arsenal: "Open" stores the unit (BIS_fnc_arsenal_center) and creates the display, whose
// onLoad runs the rest of the script -- the tabs, the lists filled from the config, the orbit
// camera, the item on the unit as a row is chosen. This engine has neither the list commands nor
// the display event handlers that script drives, so the display is drawn from Arma 3's own
// RscDisplayArsenal (Arma3Menu::Screen) and filled and driven here, as Arma3Menu does for
// RscDisplayMain:
//   - the left tabs (weapons, uniform, vest, backpack, headgear, goggles, NVG, binoculars, map,
//     GPS, radio, compass, watch, face, voice, insignia) list every scope-2 class of their kind,
//     base weapons only, sorted by name, with an <empty> row where the slot can be emptied;
//   - with a weapon tab open, the right tabs list the optics, side rails, muzzles and bipods that
//     weapon takes (BIS_fnc_compatibleItems);
//   - choosing a row puts the item on the unit through the script commands (addWeapon,
//     forceAddUniform, linkItem, addPrimaryWeaponItem ...), as Arma 3's "SelectItem" does;
//   - a camera circles the unit (right mouse button, or the left one off the lists; the wheel
//     zooms), the HUD is hidden, and "arsenalOpened" / "arsenalClosed" are raised for the mission.
// The cargo tabs (magazines and items in the containers), sorting, templates, import / export and
// the item statistics are not done yet.
//
// OP_A3_ARSENAL_SELFTEST=1: once open, every row of every tab is chosen in turn and read back from
// the unit; the result is logged as "A3ARSENAL selftest ..." and the arsenal closes.
#include <Poseidon/UI/Arma3Menu.hpp>
#include <Poseidon/UI/Controls/UIControls.hpp>
#include <Poseidon/Core/resincl.hpp>
#include <Poseidon/Foundation/Framework/Log.hpp>
#include <Poseidon/Game/Compat/Arma1Compat.hpp>
#include <Poseidon/Input/InputSubsystem.hpp>
#include <Poseidon/World/World.hpp>
#include <Evaluator/express.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace Poseidon::Arma3Menu
{
namespace
{
// RscDisplayArsenal's idcs (a3\ui_f\hpp\defineResinclDesign.inc): per tab index i, its tab button
// 930 + i, the icon copies the script places 900 + i / 830 + i, its sort combo 800 + i, its list
// 960 + i.
constexpr int kTabFirst = 930, kIconFirst = 900, kIconBackFirst = 830, kSortFirst = 800, kListFirst = 960;
constexpr int kTabCount = 27;
constexpr int kBackgroundLeft = 994, kBackgroundRight = 995, kFrameLeft = 1801, kFrameRight = 1802,
              kTabsFrame = 1800, kLineIcon = 1803, kLineTabLeft = 1804, kLineTabLeftSelected = 1805,
              kLineTabRight = 1806, kArrowLeft = 992, kArrowRight = 993, kMessage = 996, kSpace = 27903,
              kInfo = 25815, kInfoName = 24516, kInfoAuthor = 24517, kDlcBackground = 24518, kDlcIcon = 24715,
              kStats = 28644, kTemplate = 35919, kMouseBlock = 898, kLoad = 990, kLoadCargo = 991;
constexpr int kButtonClose = 44448, kButtonOk = 44346, kButtonInterface = 44151, kButtonRandom = 44150,
              kButtonSave = 44146, kButtonLoad = 44147, kButtonExport = 44148, kButtonImport = 44149;

// The tabs, by Arma 3's index.
enum Tab
{
    kPrimary = 0, kLauncher = 1, kHandgun = 2, kUniform = 3, kVest = 4, kBackpack = 5, kHeadgear = 6,
    kGoggles = 7, kNvg = 8, kBinoculars = 9, kMap = 10, kGps = 11, kRadio = 12, kCompass = 13, kWatch = 14,
    kFace = 15, kVoice = 16, kInsignia = 17, kOptic = 18, kSideRail = 19, kMuzzle = 20, kCargoMag = 21,
    kCargoThrow = 22, kCargoPut = 23, kCargoMisc = 24, kBipod = 25, kCargoMagAll = 26,
};
constexpr bool IsLeft(int tab) { return tab <= kInsignia; }
constexpr bool IsAttachment(int tab) { return tab == kOptic || tab == kSideRail || tab == kMuzzle || tab == kBipod; }
constexpr bool IsAssigned(int tab) { return tab >= kMap && tab <= kWatch; }
// BIS_fnc_compatibleItems' item type per attachment tab
int AttachmentType(int tab)
{
    return tab == kOptic ? 201 : tab == kSideRail ? 301 : tab == kMuzzle ? 101 : 302;
}
// Whether Arma 3 offers an <empty> row (a unit always wears a face and speaks with a voice).
constexpr bool HasEmpty(int tab) { return tab != kFace && tab != kVoice; }

constexpr const char* kCenter = "(missionNamespace getVariable ['BIS_fnc_arsenal_center', player])";

struct Item
{
    RString name;  // class
    RString label; // displayName
    RString author;
};

std::string LowerOf(const char* s)
{
    std::string out = s ? s : "";
    std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return out;
}

RString TextOf(const ParamEntry& cls, const char* name)
{
    const ParamEntry* e = cls.FindEntry(name);
    return e && !e->IsClass() && !e->IsArray() ? RString(*e) : RString();
}

float NumberOf(const ParamEntry& cls, const char* name, float fallback)
{
    const ParamEntry* e = cls.FindEntry(name);
    return e && !e->IsClass() && !e->IsArray() ? static_cast<float>(*e) : fallback;
}

// A name a player can read: a "$STR_..." the stringtable does not have is no name.
bool Readable(const RString& s)
{
    return s.GetLength() > 0 && s[0] != '$' && _strnicmp(s, "str_", 4) != 0;
}

// What a CfgWeapons class is in the Arsenal; -1 for nothing it lists.
int WeaponTab(const ParamEntry& cls)
{
    const RString simulation = TextOf(cls, "simulation");
    if (_stricmp(simulation, "NVGoggles") == 0)
        return kNvg;
    if (_stricmp(simulation, "Binocular") == 0)
        return kBinoculars;
    if (_stricmp(simulation, "ItemMap") == 0)
        return kMap;
    if (_stricmp(simulation, "ItemGPS") == 0)
        return kGps;
    if (_stricmp(simulation, "ItemRadio") == 0)
        return kRadio;
    if (_stricmp(simulation, "ItemCompass") == 0)
        return kCompass;
    if (_stricmp(simulation, "ItemWatch") == 0)
        return kWatch;
    if (const ParamEntry* info = cls.FindEntry("ItemInfo"); info && info->IsClass())
    {
        switch (static_cast<int>(NumberOf(*info, "type", 0)))
        {
            case 801: return kUniform;
            case 701: return kVest;
            case 605: return kHeadgear;
            case 201: return kOptic;
            case 301: return kSideRail;
            case 101: return kMuzzle;
            case 302: return kBipod;
            default: break;
        }
    }
    switch (static_cast<int>(NumberOf(cls, "type", 0)))
    {
        case 1: return kPrimary;
        case 4: return kLauncher;
        case 2: return kHandgun;
        case 4096: return kBinoculars;
        default: return -1;
    }
}

void SortItems(std::vector<Item>& items)
{
    std::sort(items.begin(), items.end(),
              [](const Item& a, const Item& b)
              {
                  const int c = _stricmp(a.label, b.label);
                  return c != 0 ? c < 0 : _stricmp(a.name, b.name) < 0;
              });
}

// Every class the Arsenal lists, per tab, from Arma 3's config (the full Arsenal: no mission limits).
std::array<std::vector<Item>, kTabCount> CollectItems()
{
    std::array<std::vector<Item>, kTabCount> tabs;
    const ParamEntry* root = Arma1Compat::ConfigRoot();
    if (!root)
        return tabs;
    const auto add = [&](int tab, const ParamEntry& cls, RString label = RString())
    {
        if (label.GetLength() == 0)
            label = TextOf(cls, "displayName");
        if (!Readable(label))
            return;
        tabs[tab].push_back({RString(cls.GetName()), label, TextOf(cls, "author")});
    };
    if (const ParamEntry* weapons = root->FindEntry("CfgWeapons"); weapons && weapons->IsClass())
        for (int i = 0; i < weapons->GetEntryCount(); i++)
        {
            const ParamEntry& cls = weapons->GetEntry(i);
            if (!cls.IsClass() || NumberOf(cls, "scope", 0) < 2)
                continue;
            const int tab = WeaponTab(cls);
            if (tab < 0)
                continue;
            // the base weapon only, not its variants with attachments (BIS_fnc_baseWeapon)
            if (tab == kPrimary || tab == kLauncher || tab == kHandgun)
            {
                const RString base = TextOf(cls, "baseWeapon");
                if (base.GetLength() > 0 && _stricmp(base, cls.GetName()) != 0)
                    continue;
            }
            add(tab, cls);
        }
    if (const ParamEntry* vehicles = root->FindEntry("CfgVehicles"); vehicles && vehicles->IsClass())
        for (int i = 0; i < vehicles->GetEntryCount(); i++)
        {
            const ParamEntry& cls = vehicles->GetEntry(i);
            if (cls.IsClass() && NumberOf(cls, "scope", 0) >= 2 && NumberOf(cls, "isBackpack", 0) == 1)
                add(kBackpack, cls);
        }
    if (const ParamEntry* glasses = root->FindEntry("CfgGlasses"); glasses && glasses->IsClass())
        for (int i = 0; i < glasses->GetEntryCount(); i++)
        {
            const ParamEntry& cls = glasses->GetEntry(i);
            if (cls.IsClass() && NumberOf(cls, "scope", 0) >= 2 && _stricmp(cls.GetName(), "None") != 0)
                add(kGoggles, cls);
        }
    if (const ParamEntry* faces = root->FindEntry("CfgFaces"); faces && faces->IsClass())
        if (const ParamEntry* man = faces->FindEntry("Man_A3"); man && man->IsClass())
            for (int i = 0; i < man->GetEntryCount(); i++)
            {
                const ParamEntry& cls = man->GetEntry(i);
                if (cls.IsClass() && NumberOf(cls, "disabled", 0) == 0 && TextOf(cls, "head").GetLength() > 0)
                    add(kFace, cls);
            }
    if (const ParamEntry* voices = root->FindEntry("CfgVoice"); voices && voices->IsClass())
        for (int i = 0; i < voices->GetEntryCount(); i++)
        {
            const ParamEntry& cls = voices->GetEntry(i);
            if (cls.IsClass() && NumberOf(cls, "scope", 0) >= 2)
                add(kVoice, cls);
        }
    if (const ParamEntry* insignia = root->FindEntry("CfgUnitInsignia"); insignia && insignia->IsClass())
        for (int i = 0; i < insignia->GetEntryCount(); i++)
        {
            const ParamEntry& cls = insignia->GetEntry(i);
            if (cls.IsClass() && NumberOf(cls, "scope", 2) >= 2)
                add(kInsignia, cls);
        }
    for (auto& items : tabs)
        SortItems(items);
    return tabs;
}

GameState* Script()
{
    return GWorld ? GWorld->GetGameState() : nullptr;
}

// Runs `code` in a scope of its own: its private _u ... are locals, which Execute's global space refuses
// ("local variable in global space", the first run of tests_arsenal_f0aae28).
void Run(const std::string& code)
{
    GameState* gs = Script();
    if (!gs)
        return;
    GameVarSpace local(gs->GetContext());
    gs->BeginContext(&local);
    gs->EvaluateMultiple(code.c_str());
    gs->EndContext();
}

RString Ask(const std::string& expression)
{
    GameState* gs = Script();
    if (!gs)
        return RString();
    const GameValue value = gs->Evaluate(expression.c_str());
    return value.GetType() == GameString ? RString(value) : RString();
}

std::vector<std::string> AskList(const std::string& expression)
{
    std::vector<std::string> out;
    GameState* gs = Script();
    if (!gs)
        return out;
    const GameValue value = gs->Evaluate(expression.c_str());
    if (value.GetType() != GameArray)
        return out;
    const GameArrayType& a = value;
    for (int i = 0; i < a.Size(); i++)
        if (a[i].GetType() == GameString)
            out.push_back(LowerOf(RString(a[i])));
    return out;
}

// A class name inside SQF single quotes (class names have no quotes; be safe anyway).
std::string Quoted(const RString& name)
{
    std::string out = "'";
    for (const char* p = name; *p; p++)
        out += *p == '\'' ? std::string("''") : std::string(1, *p);
    return out + "'";
}

class ArsenalDisplay : public Display
{
    Screen _screen;
    std::array<std::vector<Item>, kTabCount> _items;
    std::array<std::vector<Item>, kTabCount> _shown; // the rows of each list (with <empty> first)
    int _left = kPrimary;  // the open left tab
    int _right = -1;       // the open right tab, -1 none
    int _weaponTab = kPrimary; // the weapon whose attachments the right tabs list
    bool _started = false, _closed = false, _hidden = false;
    std::string _action; // the last playActionNow
    // the orbit camera: around the unit's chest, `_yaw` from its front, `_pitch` up, `_distance` away
    // 0: tests_arsenal_51283d9 showed the unit from behind, but 180 (0ec70e55e) showed no unit at all, only a
    // VR target -- the camera's aim (camSetTarget) is still to be checked; 0 at least shows the unit.
    float _yaw = 0, _pitch = 10, _distance = 5, _height = 0.85f;
    float _lastX = 0, _lastY = 0;
    bool _dragging = false, _cameraDirty = true;
    float _cameraTimer = 0;
    // OP_A3_ARSENAL_SELFTEST
    bool _selfTest = false;
    int _testTab = 0, _testRow = 0;
    std::array<int, kTabCount> _testOk{}, _testCount{};
    std::vector<std::string> _testBad;

  public:
    explicit ArsenalDisplay(ControlsContainer* parent) : Display(parent)
    {
        InputSubsystem::Instance().ChangeGameFocus(+1);
        _idd = -1;
        _screen.Load(*this, "RscDisplayArsenal", _controlsBackground, _controlsForeground);
        _items = CollectItems();
        const char* test = std::getenv("OP_A3_ARSENAL_SELFTEST");
        _selfTest = test && *test && *test != '0';
        std::string counts;
        for (int t = 0; t < kTabCount; t++)
            if (!_items[t].empty())
                counts += (counts.empty() ? "" : " ") + std::to_string(t) + ":" + std::to_string(_items[t].size());
        LOG_INFO(UI, "A3ARSENAL opened natively; items per tab {}", counts);
        Layout();
    }

    ~ArsenalDisplay() override { InputSubsystem::Instance().ChangeGameFocus(-1); }

    void OnSimulate(EntityAI* vehicle) override
    {
        Tick();
        Display::OnSimulate(vehicle);
    }

    // A user dialog is drawn every frame; should it not be simulated, the drawing ticks it.
    void OnDraw(EntityAI* vehicle, float alpha) override
    {
        if (_drawnTick == _tick)
            Tick();
        _drawnTick = _tick;
        Display::OnDraw(vehicle, alpha);
    }

    bool OnKeyDown(unsigned nChar, unsigned nRepCnt, unsigned nFlags) override
    {
        if (nChar == SDLK_ESCAPE)
        {
            Close(IDC_CANCEL);
            return true;
        }
        if (nChar == SDLK_BACKSPACE)
        {
            // Arma 3: Backspace hides / shows the interface
            ToggleInterface();
            return true;
        }
        return Display::OnKeyDown(nChar, nRepCnt, nFlags);
    }

    void OnButtonClicked(int idc) override
    {
        if (idc >= kTabFirst && idc < kTabFirst + kTabCount)
        {
            SelectTab(idc - kTabFirst);
            return;
        }
        switch (idc)
        {
            case kButtonClose:
            case kButtonOk:
            case IDC_CANCEL:
            case IDC_OK:
                Close(IDC_OK);
                return;
            case kButtonInterface:
                ToggleInterface();
                return;
            case kButtonRandom:
                Randomize();
                return;
            default:
                Display::OnButtonClicked(idc);
        }
    }

    void OnLBSelChanged(int idc, int curSel) override
    {
        const int tab = idc - kListFirst;
        if (tab < 0 || tab >= kTabCount || curSel < 0 || curSel >= static_cast<int>(_shown[tab].size()))
            return;
        const Item& item = _shown[tab][curSel];
        Apply(tab, item.name);
        ShowAction(tab, item.name.GetLength() == 0);
        ShowInfo(item);
        if (tab == kPrimary || tab == kLauncher || tab == kHandgun)
            RefreshAttachments();
    }

  private:
    unsigned _tick = 0, _drawnTick = 0;

    void Tick()
    {
        _tick++;
        if (!_started)
        {
            // the script that created this display is still running: start on the first frame after
            _started = true;
            Start();
        }
        if (_closed)
            return;
        UpdateCamera();
        if (_selfTest)
            SelfTestStep();
    }

    void Layout()
    {
        // what the script places or fades in itself, or what is not done here
        for (int t = 0; t < kTabCount; t++)
        {
            _screen.Show(kIconFirst + t, false);
            _screen.Show(kIconBackFirst + t, false);
            _screen.Show(kSortFirst + t, false);
            _screen.Show(kListFirst + t, false);
            _screen.Show(kTabFirst + t, IsLeft(t));
        }
        for (const int idc : {kLineIcon, kLineTabLeft, kLineTabLeftSelected, kLineTabRight, kArrowLeft, kArrowRight,
                              kMessage, kSpace, kStats, kTemplate, kMouseBlock, kLoad, kLoadCargo, kDlcBackground,
                              kDlcIcon, kButtonSave, kButtonLoad, kButtonExport, kButtonImport})
            _screen.Show(idc, false);
        for (const int idc : {kBackgroundLeft, kFrameLeft, kTabsFrame, kInfo})
            _screen.Show(idc, true);
        _screen.Show(kBackgroundRight, false);
        _screen.Show(kFrameRight, false);
    }

    void Start()
    {
        // the camera, the HUD, the mission's own handlers (Arsenal.VR hides its targets on "arsenalOpened")
        Run(std::string("private _u = ") + kCenter +
            "; BIS_fnc_arsenal_cam = 'camera' camCreate (getPosATL _u);"
            " BIS_fnc_arsenal_cam cameraEffect ['internal', 'back'];"
            " uiNamespace setVariable ['BIS_fnc_arsenal_cam', BIS_fnc_arsenal_cam];"
            " showHUD false; cutText ['', 'plain'];"
            " [missionNamespace, 'arsenalOpened', [displayNull, false]] call BIS_fnc_callScriptedEventHandler;");
        _cameraDirty = true;
        SelectTab(kPrimary);
        ShowAction(kPrimary, Current(kPrimary).empty());
    }

    void Close(int code)
    {
        if (_closed)
            return;
        _closed = true;
        Run("if (!isNil 'BIS_fnc_arsenal_cam') then { BIS_fnc_arsenal_cam cameraEffect ['terminate', 'back'];"
            " camDestroy BIS_fnc_arsenal_cam; }; BIS_fnc_arsenal_cam = nil;"
            " uiNamespace setVariable ['BIS_fnc_arsenal_cam', nil]; showHUD true;"
            " [missionNamespace, 'arsenalClosed', [displayNull, false]] call BIS_fnc_callScriptedEventHandler;"
            " missionNamespace setVariable ['BIS_fnc_arsenal_center', nil];");
        LOG_INFO(UI, "A3ARSENAL closed");
        Exit(code);
    }

    void ToggleInterface()
    {
        _hidden = !_hidden;
        const bool hidden = _hidden;
        for (int t = 0; t < kTabCount; t++)
        {
            _screen.Show(kTabFirst + t, !hidden && (IsLeft(t) || (IsAttachment(t) && _right >= 0)));
            _screen.Show(kListFirst + t, !hidden && (t == _left || t == _right));
        }
        for (const int idc : {kBackgroundLeft, kFrameLeft, kTabsFrame, kInfo})
            _screen.Show(idc, !hidden);
        _screen.Show(kBackgroundRight, !hidden && _right >= 0);
        _screen.Show(kFrameRight, !hidden && _right >= 0);
    }

    void SelectTab(int tab)
    {
        if (tab < 0 || tab >= kTabCount)
            return;
        if (IsLeft(tab))
        {
            _screen.Show(kListFirst + _left, false);
            _left = tab;
            if (tab == kPrimary || tab == kLauncher || tab == kHandgun)
                _weaponTab = tab;
            Fill(tab);
            _screen.Show(kListFirst + tab, true);
            // the right side: the open weapon's attachments, else nothing (the cargo tabs are not done)
            const bool weapon = tab == kPrimary || tab == kLauncher || tab == kHandgun;
            for (const int t : {kOptic, kSideRail, kMuzzle, kBipod})
                _screen.Show(kTabFirst + t, weapon);
            if (weapon)
                SelectTab(_right >= 0 ? _right : kOptic);
            else
            {
                if (_right >= 0)
                    _screen.Show(kListFirst + _right, false);
                _right = -1;
                _screen.Show(kBackgroundRight, false);
                _screen.Show(kFrameRight, false);
            }
            return;
        }
        if (!IsAttachment(tab))
            return; // cargo tabs: not done
        if (_right >= 0)
            _screen.Show(kListFirst + _right, false);
        _right = tab;
        Fill(tab);
        _screen.Show(kListFirst + tab, true);
        _screen.Show(kBackgroundRight, true);
        _screen.Show(kFrameRight, true);
    }

    void RefreshAttachments()
    {
        if (_right >= 0)
            Fill(_right);
    }

    // The weapon whose attachments are listed, and the command family that equips them.
    std::string WeaponExpr() const
    {
        return _weaponTab == kLauncher ? "secondaryWeapon " : _weaponTab == kHandgun ? "handgunWeapon " : "primaryWeapon ";
    }
    std::string ItemsExpr() const
    {
        return _weaponTab == kLauncher ? "secondaryWeaponItems " : _weaponTab == kHandgun ? "handgunItems " : "primaryWeaponItems ";
    }
    std::string ItemCommand(bool add) const
    {
        if (_weaponTab == kLauncher)
            return add ? " addSecondaryWeaponItem " : " removeSecondaryWeaponItem ";
        if (_weaponTab == kHandgun)
            return add ? " addHandgunItem " : " removeHandgunItem ";
        return add ? " addPrimaryWeaponItem " : " removePrimaryWeaponItem ";
    }

    // The rows of `tab`: for an attachment tab, what the open weapon takes.
    std::vector<Item> Rows(int tab) const
    {
        std::vector<Item> rows;
        if (HasEmpty(tab))
            rows.push_back({RString(), RString("<Empty>"), RString()});
        if (!IsAttachment(tab))
        {
            rows.insert(rows.end(), _items[tab].begin(), _items[tab].end());
            return rows;
        }
        const RString weapon = Ask(WeaponExpr() + kCenter);
        if (weapon.GetLength() == 0)
            return rows;
        const std::vector<std::string> compatible = AskList("[" + Quoted(weapon) + ", " +
                                                            std::to_string(AttachmentType(tab)) +
                                                            "] call BIS_fnc_compatibleItems");
        for (const Item& item : _items[tab])
            if (std::find(compatible.begin(), compatible.end(), LowerOf(item.name)) != compatible.end())
                rows.push_back(item);
        return rows;
    }

    // What the unit has in `tab`'s slot ("" for nothing), lower case.
    std::string Current(int tab) const
    {
        const std::string c = kCenter;
        switch (tab)
        {
            case kPrimary: return LowerOf(Ask("primaryWeapon " + c));
            case kLauncher: return LowerOf(Ask("secondaryWeapon " + c));
            case kHandgun: return LowerOf(Ask("handgunWeapon " + c));
            case kUniform: return LowerOf(Ask("uniform " + c));
            case kVest: return LowerOf(Ask("vest " + c));
            case kBackpack: return LowerOf(Ask("backpack " + c));
            case kHeadgear: return LowerOf(Ask("headgear " + c));
            case kGoggles: return LowerOf(Ask("goggles " + c));
            case kNvg: return LowerOf(Ask("hmd " + c));
            case kBinoculars: return LowerOf(Ask("binocular " + c));
            case kFace: return LowerOf(Ask("face " + c));
            case kVoice: return LowerOf(Ask("speaker " + c));
            case kInsignia: return LowerOf(Ask(c + " call BIS_fnc_getUnitInsignia"));
            default: break;
        }
        if (IsAssigned(tab))
        {
            const std::vector<std::string> assigned = AskList("assignedItems " + c);
            for (const Item& item : _items[tab])
                if (std::find(assigned.begin(), assigned.end(), LowerOf(item.name)) != assigned.end())
                    return LowerOf(item.name);
            return std::string();
        }
        if (IsAttachment(tab))
        {
            const std::vector<std::string> items = AskList(ItemsExpr() + c);
            for (const Item& item : _items[tab])
                if (std::find(items.begin(), items.end(), LowerOf(item.name)) != items.end())
                    return LowerOf(item.name);
        }
        return std::string();
    }

    void Fill(int tab)
    {
        _shown[tab] = Rows(tab);
        std::vector<RString> labels;
        labels.reserve(_shown[tab].size());
        const std::string current = Current(tab);
        int selected = HasEmpty(tab) ? 0 : -1;
        for (size_t i = 0; i < _shown[tab].size(); i++)
        {
            labels.push_back(_shown[tab][i].label);
            if (!current.empty() && LowerOf(_shown[tab][i].name) == current)
                selected = static_cast<int>(i);
        }
        _screen.SetRows(kListFirst + tab, labels, selected);
    }

    // The unit shows what was chosen, as the script's "ShowItem" does (Stand, PrimaryWeapon, Binoculars ...).
    // Arma 3 plays those as actions (playActionNow), which this engine does not run; their moves are set
    // instead (switchMove), and "Stand" lowers a rifle when there is one.
    void ShowAction(int tab, bool empty)
    {
        const char* move = nullptr;
        switch (tab)
        {
            case kUniform: case kVest: case kBackpack: case kHeadgear: case kGoggles: case kNvg: case kInsignia:
                move = "stand";
                break;
            case kBinoculars: move = empty ? "stand" : "AmovPercMstpSoptWbinDnon"; break;
            case kPrimary: move = empty ? "stand" : "AmovPercMstpSrasWrflDnon"; break;
            case kLauncher: move = empty ? "stand" : "AmovPercMstpSrasWlnrDnon"; break;
            case kHandgun: move = empty ? "stand" : "AmovPercMstpSrasWpstDnon"; break;
            default: return;
        }
        if (_action == move)
            return;
        _action = move;
        if (std::strcmp(move, "stand") == 0)
            Run(std::string("private _u = ") + kCenter +
                "; _u switchMove (if (primaryWeapon _u != '') then {'AmovPercMstpSlowWrflDnon'} else {'AmovPercMstpSnonWnonDnon'});");
        else
            Run(std::string(kCenter) + " switchMove '" + move + "';");
    }

    void ShowInfo(const Item& item)
    {
        _screen.SetText(kInfoName, item.label);
        _screen.SetText(kInfoAuthor, item.author);
    }

    // Puts `name` ("" to empty the slot) on the unit, as Arma 3's "SelectItem" does.
    void Apply(int tab, const RString& name)
    {
        const bool empty = name.GetLength() == 0;
        const std::string q = Quoted(name);
        std::string code = std::string("private _u = ") + kCenter + "; ";
        switch (tab)
        {
            case kPrimary:
            case kLauncher:
            case kHandgun:
            {
                const char* get = tab == kPrimary ? "primaryWeapon" : tab == kLauncher ? "secondaryWeapon" : "handgunWeapon";
                // the old weapon goes with its magazines
                code += std::string("{ _u removeMagazines _x; } forEach getArray (configFile >> 'CfgWeapons' >> (") +
                        get + " _u) >> 'magazines'); _u removeWeapon (" + get + " _u);";
                if (!empty)
                    // the weapon first, then its magazines: with the magazines first a machine gun's
                    // belts or a launcher's rockets filled the slots and the weapon did not fit
                    // (tests_arsenal_f407ce0: 18 MG/LMG and all 25 launchers not equipped)
                    code += " _u addWeapon " + q + "; private _m = getArray (configFile >> 'CfgWeapons' >> " + q +
                            " >> 'magazines'); if (count _m > 0) then { _u addMagazine (_m select 0);"
                            " _u addMagazine (_m select 0); _u addMagazine (_m select 0); };"
                            " _u selectWeapon " + q + ";";
                break;
            }
            case kUniform:
                code += "removeUniform _u;";
                if (!empty)
                    code += " _u forceAddUniform " + q + ";";
                break;
            case kVest:
                code += "removeVest _u;";
                if (!empty)
                    code += " _u addVest " + q + ";";
                break;
            case kBackpack:
                code += "removeBackpack _u;";
                if (!empty)
                    code += " _u addBackpack " + q + ";";
                break;
            case kHeadgear:
                code += "removeHeadgear _u;";
                if (!empty)
                    code += " _u addHeadgear " + q + ";";
                break;
            case kGoggles:
                code += "removeGoggles _u;";
                if (!empty)
                    code += " _u addGoggles " + q + ";";
                break;
            case kNvg:
                code += "if (hmd _u != '') then { _u unlinkItem (hmd _u); };";
                if (!empty)
                    code += " _u linkItem " + q + ";";
                break;
            case kBinoculars:
                code += "if (binocular _u != '') then { _u removeWeapon (binocular _u); };";
                if (!empty)
                    code += " _u addWeapon " + q + ";";
                break;
            case kFace:
                code += "_u setFace " + q + ";";
                break;
            case kVoice:
                code += "_u setSpeaker " + q + ";";
                break;
            case kInsignia:
                code += "[_u, " + q + "] call BIS_fnc_setUnitInsignia;";
                break;
            default:
                if (IsAssigned(tab))
                {
                    const std::string old = Current(tab);
                    if (!old.empty())
                        code += "_u unlinkItem " + Quoted(RString(old.c_str())) + ";";
                    if (!empty)
                        code += " _u linkItem " + q + ";";
                }
                else if (IsAttachment(tab))
                {
                    const std::string old = Current(tab);
                    if (!old.empty())
                        code += "_u" + ItemCommand(false) + Quoted(RString(old.c_str())) + ";";
                    if (!empty)
                        code += " _u" + ItemCommand(true) + q + ";";
                }
                else
                    return;
                break;
        }
        Run(code);
        _cameraDirty = true;
    }

    void Randomize()
    {
        for (const int tab : {kPrimary, kHandgun, kUniform, kVest, kBackpack, kHeadgear, kGoggles})
        {
            const std::vector<Item>& items = _items[tab];
            if (!items.empty())
                Apply(tab, items[static_cast<size_t>(std::rand()) % items.size()].name);
        }
        Fill(_left);
        if (_right >= 0)
            Fill(_right);
    }

    void UpdateCamera()
    {
        auto& input = InputSubsystem::Instance();
        const float x = input.GetCursorX(), y = input.GetCursorY();
        // the lists take the left and right fifth of the screen; the rest turns the camera
        const bool overView = x > -0.55f && x < 0.55f;
        const bool drag = input.IsMouseRightDown() || (input.IsMouseLeftDown() && overView);
        if (drag && _dragging)
        {
            _yaw -= (x - _lastX) * 180.0f;
            _pitch = std::clamp(_pitch + (y - _lastY) * 90.0f, -60.0f, 80.0f);
            if (x != _lastX || y != _lastY)
                _cameraDirty = true;
        }
        _dragging = drag;
        _lastX = x;
        _lastY = y;
        if (const float wheel = input.GetMouseWheel(); wheel != 0 && overView)
        {
            _distance = std::clamp(_distance - (wheel > 0 ? 0.5f : -0.5f), 1.0f, 10.0f);
            _cameraDirty = true;
        }
        // the unit moves a little (its animations): follow it now and then
        _cameraTimer += 0.016f;
        if (!_cameraDirty && _cameraTimer < 0.5f)
            return;
        _cameraTimer = 0;
        _cameraDirty = false;
        // a script may set the view: missionNamespace OP_arsenalView = [yaw, pitch, distance] (tests: front, back,
        // close-ups of the worn gear in the test watcher's plain shots, OP_A2_SHOT_PLAIN)
        {
            float yaw = 0, pitch = 0, distance = 0, height = 0.85f;
            const std::string view = (const char*)Ask("str (missionNamespace getVariable ['OP_arsenalView', []])");
            // [yaw, pitch, distance] or [yaw, pitch, distance, height of the aim point above his feet]
            if (const int n = std::sscanf(view.c_str(), "[%f,%f,%f,%f]", &yaw, &pitch, &distance, &height); n >= 3)
            {
                _yaw = yaw;
                _pitch = std::clamp(pitch, -60.0f, 80.0f);
                _distance = std::clamp(distance, 0.5f, 10.0f);
                _height = n >= 4 ? std::clamp(height, 0.0f, 2.2f) : 0.85f;
            }
        }
        char code[640];
        std::snprintf(code, sizeof(code),
                      "if (!isNil 'BIS_fnc_arsenal_cam') then { private _u = %s; private _t = _u modelToWorld [0, 0, %.2f];"
                      " private _a = (getDir _u) + %.2f; private _e = %.2f; private _d = %.2f;"
                      " BIS_fnc_arsenal_cam camSetPos [(_t select 0) + _d * (sin _a) * (cos _e),"
                      " (_t select 1) + _d * (cos _a) * (cos _e), (_t select 2) + _d * (sin _e)];"
                      " BIS_fnc_arsenal_cam camSetTarget _t; BIS_fnc_arsenal_cam camCommit 0; };",
                      kCenter, _height, _yaw, _pitch, _distance);
        Run(code);
    }

    // OP_A3_ARSENAL_SELFTEST: a few rows a frame, each put on the unit and read back.
    void SelfTestStep()
    {
        for (int budget = 0; budget < 12; budget++)
        {
            while (_testTab < kTabCount && (_testTab == kFace || _testTab == kVoice || _testTab == kInsignia ||
                                            !(IsLeft(_testTab) || IsAttachment(_testTab)) ||
                                            _testRow >= static_cast<int>(_items[_testTab].size())))
            {
                _testTab++;
                _testRow = 0;
                if (_testTab < kTabCount && IsAttachment(_testTab))
                {
                    // the attachments of one rifle that takes all four kinds
                    _weaponTab = kPrimary;
                    Apply(kPrimary, RString("arifle_MX_F"));
                    const std::vector<Item> rows = Rows(_testTab);
                    _items[_testTab] = std::vector<Item>(rows.begin() + (HasEmpty(_testTab) ? 1 : 0), rows.end());
                }
            }
            if (_testTab >= kTabCount)
            {
                FinishSelfTest();
                return;
            }
            const Item& item = _items[_testTab][_testRow++];
            Apply(_testTab, item.name);
            _testCount[_testTab]++;
            if (Current(_testTab) == LowerOf(item.name))
                _testOk[_testTab]++;
            else if (_testBad.size() < 60)
                _testBad.push_back(std::to_string(_testTab) + ":" + (const char*)item.name);
        }
    }

    void FinishSelfTest()
    {
        _selfTest = false;
        std::string ok, n, bad;
        int okSum = 0, nSum = 0;
        for (int t = 0; t < kTabCount; t++)
        {
            if (_testCount[t] == 0)
                continue;
            ok += (ok.empty() ? "" : " ") + std::to_string(t) + ":" + std::to_string(_testOk[t]);
            n += (n.empty() ? "" : " ") + std::to_string(t) + ":" + std::to_string(_testCount[t]);
            okSum += _testOk[t];
            nSum += _testCount[t];
        }
        for (const std::string& b : _testBad)
            bad += (bad.empty() ? "" : ", ") + b;
        LOG_INFO(UI, "A3ARSENAL selftest {} of {} ok; ok per tab [{}] of [{}]; failed [{}]", okSum, nSum, ok, n, bad);
        // a dressed unit for the screenshots
        Apply(kUniform, RString("U_B_CombatUniform_mcam"));
        Apply(kVest, RString("V_PlateCarrier1_rgr"));
        Apply(kHeadgear, RString("H_HelmetB"));
        Apply(kBackpack, RString("B_AssaultPack_mcamo"));
        Apply(kPrimary, RString("arifle_MX_F"));
        ShowAction(kPrimary, false);
        Fill(_left);
    }
};
} // namespace

std::string ArsenalMission()
{
    if (!Arma1Compat::Active() || Arma1Compat::Generation() != 3)
        return std::string();
    for (const std::string& path : Arma1Compat::MissionFiles())
    {
        std::string sqm = LowerOf(path.c_str());
        std::replace(sqm.begin(), sqm.end(), '/', '\\');
        if (sqm.find("\\arsenal.vr\\mission.sqm") != std::string::npos &&
            sqm.find("missions_f_bootcamp") != std::string::npos)
            return sqm;
    }
    return std::string();
}

Display* CreateArsenalDisplay(ControlsContainer* parent)
{
    if (!Arma1Compat::Active() || Arma1Compat::Generation() != 3)
        return nullptr;
    Arma1Compat::LoadConfig();
    const ParamEntry* root = Arma1Compat::ConfigRoot();
    const ParamEntry* screen = root ? root->FindEntry("RscDisplayArsenal") : nullptr;
    if (!screen || !screen->IsClass())
    {
        LOG_WARN(UI, "A3ARSENAL: RscDisplayArsenal is not in Arma 3's config");
        return nullptr;
    }
    // asked again while open (BIS_fnc_arsenal "Open" twice): the one open answers
    for (ControlsContainer* open = parent; open; open = open->Child())
        if (auto* shown = dynamic_cast<ArsenalDisplay*>(open))
            return shown;
    return new ArsenalDisplay(parent);
}
} // namespace Poseidon::Arma3Menu
