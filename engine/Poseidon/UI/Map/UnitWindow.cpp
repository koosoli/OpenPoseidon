// The mission editor's unit window - see UnitWindow.hpp.
//
// Ported from the VBS1 Remastered fork (GPL-3.0-or-later), UI/Map/UnitWindow.cpp; roles, camo and the
// loadout dialog left out (they need the fork's config data).
//
// Drawn with the editor's pixel primitives (EditorHud) in window pixels; the layout is the concept's
// 1920x1080 frame scaled by H / 1080. Every frame the hit list is rebuilt while drawing; a click runs
// the hit under it. The stock dialog's controls stay the truth for the stock attributes: combos and
// sliders are read and set (hidden), the text fields are placed into the window's panels ("holes" the
// window lets the clicks through to).
#include <Poseidon/UI/Map/UnitWindow.hpp>
#include <Poseidon/UI/Editor/EditorStyle.hpp>

#include <Poseidon/AI/AI.hpp>
#include <Poseidon/AI/ArcadeTemplate.hpp>
#include <Poseidon/Core/Global.hpp>
#include <Poseidon/Core/resincl.hpp>
#include <Poseidon/Foundation/Framework/Log.hpp>
#include <Poseidon/Graphics/Core/Engine.hpp>
#include <Poseidon/Graphics/Textures/TextureBank.hpp>
#include <Poseidon/IO/ParamFileExt.hpp>
#include <Poseidon/Input/InputSubsystem.hpp>
#include <Poseidon/UI/Controls/UIControls.hpp>
#include <Poseidon/UI/Controls/UIControlsWidgets.hpp>
#include <Poseidon/UI/Editor/EditorHud.hpp>
#include <Poseidon/UI/Editor/EditorIcons.hpp>
#include <Poseidon/UI/Editor/EditorTheme.hpp>
#include <Poseidon/UI/Locale/Stringtable/Stringtable.hpp>
#include <Poseidon/UI/Locale/StringtableExt.hpp>
#include <Poseidon/UI/Map/TacticalSymbols.hpp>
#include <Poseidon/UI/Map/UIMap.hpp>
#include <Poseidon/World/World.hpp>
#include <Evaluator/express.hpp>

#include <SDL3/SDL_clipboard.h>
#include <SDL3/SDL_keycode.h>
#include <SDL3/SDL_scancode.h>
#include <SDL3/SDL_stdinc.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace Poseidon
{
namespace
{
using namespace EditorHud;
namespace TS = TacticalSymbols;

//! the id the stock dialog gives the MP description field (UIArcade.cpp, AddDescriptionField)
constexpr int kIdcDesc = 63132;

// ------------------------------------------------------------------ small helpers
RString Lc(RString s)
{
    if (s.GetLength() > 0 && s[0] == '$')
        s = LocalizeString((const char*)s + 1);
    return s;
}
std::string Low(const char* s)
{
    std::string o(s ? s : "");
    for (char& c : o)
        c = (char)tolower((unsigned char)c);
    return o;
}
float Ease(float t)
{
    t = std::clamp(t, 0.0f, 1.0f);
    const float u = 1 - t;
    return 1 - u * u * u;
}
const ParamEntry* VehCls(const char* cls)
{
    const ParamClass* v = Pars.GetClass("CfgVehicles");
    const ParamEntry* e = cls && *cls && v ? v->FindEntry(cls) : nullptr;
    return e && e->IsClass() ? e : nullptr;
}
const ParamEntry* WpnCls(const char* cls)
{
    const ParamClass* w = Pars.GetClass("CfgWeapons");
    const ParamEntry* e = cls && *cls && w ? w->FindEntry(cls) : nullptr;
    return e && e->IsClass() ? e : nullptr;
}
RString Str(const ParamEntry* c, const char* key)
{
    const ParamEntry* e = c ? c->FindEntry(key) : nullptr;
    return e ? RString(*e) : RString();
}
int Int(const ParamEntry* c, const char* key, int def = 0)
{
    const ParamEntry* e = c ? c->FindEntry(key) : nullptr;
    return e ? (int)*e : def;
}
AutoArray<RString> Arr(const ParamEntry* c, const char* key)
{
    AutoArray<RString> out;
    const ParamEntry* a = c ? c->FindEntry(key) : nullptr;
    for (int i = 0; a && a->IsArray() && i < a->GetSize(); i++)
        out.Add(RString((*a)[i]));
    return out;
}
bool IsMan(const char* cls)
{
    const RString s = Str(VehCls(cls), "simulation");
    return !stricmp(s, "soldier") || !stricmp(s, "soldierold");
}
RString ClassName(const char* cls)
{
    const RString dn = Lc(Str(VehCls(cls), "displayName"));
    return dn.GetLength() > 0 ? dn : RString(cls);
}
RString WeaponName(const char* w)
{
    const RString n = Lc(Str(WpnCls(w), "displayName"));
    return n.GetLength() > 0 ? n : RString(w);
}
RString MagName(const char* m)
{
    const ParamEntry* c = WpnCls(m);
    RString n = Lc(Str(c, "displayNameMagazine"));
    if (n.GetLength() == 0)
        n = Lc(Str(c, "displayName"));
    return n.GetLength() > 0 ? n : RString(m);
}
//! the unit-class label of a CfgVehicles vehicleClass ("Men" -> "Infantry")
RString VehicleClassLabel(const char* vc)
{
    std::string key = "STR_DISP_ARCUNIT_CLASS_";
    for (const char* p = vc; p && *p; p++)
        key.push_back((char)toupper((unsigned char)*p));
    const RString lab = LocalizeString(key.c_str());
    return lab.GetLength() > 0 ? lab : RString(vc);
}
Texture* Picture(const char* section, const char* cls)
{
    static std::map<std::string, Ref<Texture>> cache;
    const std::string key = std::string(section) + "/" + (cls ? cls : "");
    auto it = cache.find(key);
    if (it != cache.end())
        return it->second;
    Ref<Texture> t;
    const ParamClass* sec = Pars.GetClass(section);
    const ParamEntry* c = sec && cls && *cls ? sec->FindEntry(cls) : nullptr;
    if (c)
    {
        const RString pn = Str(c, "picture");
        if (pn.GetLength() > 0)
            t = GlobLoadTexture(GetPictureName(pn));
    }
    cache[key] = t;
    return t;
}
void DrawPicture(Texture* t, float x, float y, float w, float h, float a)
{
    if (!t || !GEngine)
        return;
    MipInfo mip = GEngine->TextBank()->UseMipmap(t, 0, 0);
    GEngine->Draw2D(mip, PackedColor(Color(1, 1, 1, a)), Rect2DPixel(x, y, w, h));
}
void Triangle(float x, float y, float s, PackedColor c)
{
    const float xy[6] = {x - s, y - 0.5f * s, x + s, y - 0.5f * s, x, y + 0.6f * s};
    EditorHud::Poly(xy, 3, c);
}
//! the tactical symbol's affiliation of a side
TS::Affil AffilOf(int side, TS::Role role)
{
    if (side == TLogic)
        return TS::Affil::None;
    if (side == TEmpty)
        return (role == TS::Role::Object || role == TS::Role::Logic) ? TS::Affil::None : TS::Affil::Friend;
    if (side == TCivilian)
        return TS::Affil::Neutral;
    return side == TWest ? TS::Affil::Friend : TS::Affil::Hostile;
}

// ------------------------------------------------------------------ the command list (init editor)
struct Cmd
{
    std::string name, lower, syntax, doc, example;
};
struct CmdDoc
{
    const char* name;
    const char* syntax;
    const char* doc;
    const char* example;
};
// the help of the commonest commands (our own words)
const CmdDoc kCmdDocs[] = {
    {"setdamage", "object setDamage number", "Sets the damage: 0 is whole, 1 is destroyed.", "this setDamage 0.5"},
    {"allowdamage", "object allowDamage boolean", "false makes the object take no damage.", "this allowDamage false"},
    {"disableai", "unit disableAI string", "Switches one part of the AI off: \"MOVE\", \"TARGET\", \"AUTOTARGET\".",
     "this disableAI \"MOVE\""},
    {"enableai", "unit enableAI string", "Switches one part of the AI back on.", "this enableAI \"MOVE\""},
    {"setcaptive", "unit setCaptive boolean", "A captive unit is not shot at by the enemy.", "this setCaptive true"},
    {"setbehaviour", "group setBehaviour string", "\"CARELESS\", \"SAFE\", \"AWARE\", \"COMBAT\" or \"STEALTH\".",
     "this setBehaviour \"SAFE\""},
    {"setcombatmode", "group setCombatMode string", "\"BLUE\", \"GREEN\", \"WHITE\", \"YELLOW\" or \"RED\".",
     "this setCombatMode \"YELLOW\""},
    {"setunitpos", "unit setUnitPos string", "\"UP\", \"MIDDLE\" or \"DOWN\": stand, crouch or lie.",
     "this setUnitPos \"DOWN\""},
    {"setskill", "unit setSkill number", "Sets the skill, 0 to 1.", "this setSkill 0.8"},
    {"setfuel", "vehicle setFuel number", "Sets the fuel, 0 to 1.", "this setFuel 0.3"},
    {"setvehicleammo", "vehicle setVehicleAmmo number", "Sets the ammunition of all weapons, 0 to 1.",
     "this setVehicleAmmo 1"},
    {"addweapon", "unit addWeapon string", "Gives the unit a weapon of CfgWeapons.", "this addWeapon \"Binocular\""},
    {"addmagazine", "unit addMagazine string", "Gives the unit a magazine of CfgWeapons.", "this addMagazine \"M16\""},
    {"removeallweapons", "unit removeAllWeapons", "Takes all weapons and magazines away.", "removeAllWeapons this"},
    {"lock", "vehicle lock boolean", "Locks or unlocks the vehicle for the players.", "this lock true"},
    {"addeventhandler", "object addEventHandler [name, code]", "Runs the code when the event happens.",
     "this addEventHandler [\"killed\", {hint \"down\"}]"},
    {"hint", "hint string", "Shows a message on the screen.", "hint \"hello\""},
    {"sleep", "sleep number", "Waits the given seconds (in a script).", "sleep 5"},
};
const CmdDoc* DocOf(const std::string& lower)
{
    for (const CmdDoc& d : kCmdDocs)
        if (lower == d.name)
            return &d;
    return nullptr;
}
bool AnyWord(const char*)
{
    return true;
}
std::vector<Cmd>& Commands()
{
    static std::vector<Cmd> cmds;
    static bool built = false;
    if (built || !GWorld || !GWorld->GetGameState())
        return cmds;
    built = true;
    AutoArray<RStringS> names;
    const GameState* gs = GWorld->GetGameState();
    gs->AppendNularOpList(names, AnyWord);
    gs->AppendFunctionList(names, AnyWord);
    gs->AppendOperatorList(names, AnyWord);
    std::unordered_set<std::string> seen;
    for (int i = 0; i < names.Size(); i++)
    {
        const std::string n = (const char*)names[i];
        if (n.empty() || !(isalpha((unsigned char)n[0]) || n[0] == '_'))
            continue;
        const std::string lo = Low(n.c_str());
        if (!seen.insert(lo).second)
            continue;
        Cmd c{n, lo, "", "", ""};
        if (const CmdDoc* d = DocOf(lo))
        {
            c.syntax = d->syntax;
            c.doc = d->doc;
            c.example = d->example;
        }
        cmds.push_back(c);
    }
    std::sort(cmds.begin(), cmds.end(), [](const Cmd& a, const Cmd& b) { return a.lower < b.lower; });
    LOG_INFO(World, "unit window: {} script commands", (int)cmds.size());
    return cmds;
}
const std::unordered_set<std::string>& CommandSet()
{
    static std::unordered_set<std::string> set;
    if (set.empty())
        for (const Cmd& c : Commands())
            set.insert(c.lower);
    return set;
}

// ------------------------------------------------------------------ behaviours: init snippets
struct Preset
{
    const char* id;
    const char* labelKey;
    const char* code;
    bool manOnly;
};
const Preset kPresets[] = {
    {"hold", "STR_OP_UW_B_HOLD", "this disableAI \"MOVE\"", false},
    {"careless", "STR_OP_UW_B_CARELESS", "this setBehaviour \"CARELESS\"", true},
    {"captive", "STR_OP_UW_B_CAPTIVE", "this setCaptive true", false},
    {"invuln", "STR_OP_UW_B_INVULN", "this allowDamage false", false},
    {"infammo", "STR_OP_UW_B_INFAMMO", "this addEventHandler [\"fired\", {(_this select 0) setVehicleAmmo 1}]", false},
};
struct Snippet
{
    const char* titleKey;
    const char* code;
};
const Snippet kSnippets[] = {
    {"STR_OP_UW_SN_DOWN", "this setUnitPos \"DOWN\";"},
    {"STR_OP_UW_SN_STEALTH", "this setBehaviour \"STEALTH\"; this setCombatMode \"GREEN\";"},
    {"STR_OP_UW_SN_DAMAGE", "this setDamage 0.5;"},
    {"STR_OP_UW_SN_FUEL", "this setFuel 0.3;"},
    {"STR_OP_UW_SN_BINOC", "this addWeapon \"Binocular\";"},
    {"STR_OP_UW_SN_EVENT", "this addEventHandler [\"killed\", {hint \"A unit was killed.\"}];"},
};
size_t FindNoCase(const std::string& text, const std::string& what)
{
    const std::string a = Low(text.c_str()), b = Low(what.c_str());
    return a.find(b);
}

// ------------------------------------------------------------------ copy / paste of a unit
struct Clip
{
    bool valid = false;
    RString vehicle;
    int side = 0;
    float skill = 0, health = 0, fuel = 0, ammo = 0, presence = 1;
    int rank = -1, special = -1, age = -1, lock = -1;
    std::string init, presenceCond, description;
};
Clip g_clip;

// ------------------------------------------------------------------ the window
enum UType
{
    TInf,
    TVeh,
    TAir,
    TStatic,
    TN
};
int TypeOfClass(const char* vehicleClass)
{
    if (!stricmp(vehicleClass, "Men"))
        return TInf;
    if (!stricmp(vehicleClass, "Air"))
        return TAir;
    for (const char* s : {"Static", "Objects", "Ammo", "Sounds", "Mines", "Fortifications", "Camera"})
        if (!stricmp(vehicleClass, s))
            return TStatic;
    return TVeh;
}

// The type of a unit class for the tabs. `vehicleClass` is a free string an addon may set to anything
// it likes, and judging by it alone put every modded soldier, helicopter and gun under Vehicles. What
// the class *is* comes from CfgVehicles: the simulation and the base it derives from; the string is
// only consulted when that says nothing (the stock "Static" / "Objects" groups).
int TypeOfVehicleClass(const char* cls)
{
    const ParamEntry* e = VehCls(cls);
    if (!e)
        return TVeh;
    const RString sim = Str(e, "simulation");
    if (!stricmp(sim, "soldier") || !stricmp(sim, "soldierold"))
        return TInf;
    if (!stricmp(sim, "airplane") || !stricmp(sim, "helicopter"))
        return TAir;
    const ParamClass* c = e->GetClassInterface();
    const ParamClass* vehicles = Pars.GetClass("CfgVehicles");
    auto derives = [&](const char* base)
    {
        const ParamClass* b = vehicles ? vehicles->GetClass(base) : nullptr;
        return b && c && c->IsDerivedFrom(*b);
    };
    if (derives("Man"))
        return TInf;
    if (derives("Air"))
        return TAir;
    // a weapon that does not move
    if (!stricmp(sim, "tank") && !Int(e, "hasDriver", 0) && Int(e, "hasGunner", 0))
        return TStatic;
    const RString vc = Str(e, "vehicleClass");
    if (vc.GetLength() > 0 && TypeOfClass(vc) == TStatic)
        return TStatic;
    if (derives("Land") || derives("Ship"))
        return TVeh;
    return vc.GetLength() > 0 ? TypeOfClass(vc) : TStatic;
}

//! the controls lists of a display are protected; a pointer to member through a derived type reaches them
struct ContainerPeek : ControlsContainer
{
    static RefArray<Control>& Foreground(ControlsContainer* c) { return c->*(&ContainerPeek::_controlsForeground); }
    static RefArray<Control>& Background(ControlsContainer* c) { return c->*(&ContainerPeek::_controlsBackground); }
};

struct Hit
{
    float x, y, w, h;
    std::function<void()> fn;
};
struct Item
{
    RString label, hint, cls, vclass;
    std::string lower;
};

class CUnitWindow : public Control
{
    DisplayArcadeUnit* _d;
    float _ox = 0, _oy = 0, _sx = 1, _sy = 1, _W = 1920, _H = 1080, _s = 1;
    float _mx = -1, _my = -1;
    Rect2DPixel _clip = Rect2DPixel(0, 0, 1, 1);
    std::vector<Hit> _hits;
    std::vector<std::array<float, 4>> _holes;
    struct Placed
    {
        int idc;
        float x, y, w, h;
    };
    std::vector<Placed> _placed;
    // popup list
    struct Popup
    {
        bool open = false;
        float x = 0, y = 0, w = 0, rowH = 0;
        std::vector<std::string> labels;
        int cur = -1, scroll = 0;
        std::function<void(int)> pick;
    } _pop;
    int _type = -1;
    int _listScroll = 0;
    float _listX = 0, _listY = 0, _listW = 0, _listH = 0;
    int _listRows = 0;
    std::vector<Item> _items;
    std::vector<int> _shown; //!< indices of _items that pass the search
    int _itemsSide = -99, _itemsType = -1;
    std::string _search, _searchFor = "\x01";
    bool _searchFocus = false;
    int _focusSeen = 0;
    Foundation::UITime _openAt;
    RString _shownName;
    Foundation::UITime _nameAt;
    std::function<void(float)> _drag;
    float _dragX = 0, _dragW = 1;
    std::string _toast;
    Foundation::UITime _toastAt;
    bool _ctrlHeld = false;
    // init editor
    bool _ed = false;
    std::vector<std::string> _lines;
    int _cl = 0, _cc = 0, _edTop = 0;
    std::string _query;
    bool _queryFocus = false;
    int _cmdSel = 0, _cmdScroll = 0;
    std::vector<int> _results;
    std::string _resultsFor = "\x01";
    bool _compl = false;
    std::vector<int> _complList;
    int _complSel = 0;
    std::string _checked = "\x01";
    bool _syntaxOk = true;
    std::string _syntaxErr;
    int _errLine = -1;
    Foundation::UITime _caretAt;

  public:
    explicit CUnitWindow(DisplayArcadeUnit* d) : Control(d, CT_STATIC, UnitWindow::kIdc, 0, 0, 0, 1, 1), _d(d)
    {
        _openAt = Glob.uiTime;
        _nameAt = Glob.uiTime;
        _toastAt = Foundation::UITime(-100);
        _caretAt = Glob.uiTime;
    }

    ArcadeUnitInfo& U() { return _d->_unit; }
    //! the class the dialog stands on: the chosen vehicle, else the unit's own
    RString Cls()
    {
        CCombo* vc = Combo(IDC_ARCUNIT_VEHICLE);
        const int i = vc ? vc->GetCurSel() : -1;
        return i < 0 ? U().vehicle : vc->GetData(i);
    }
    CCombo* Combo(int idc) { return dynamic_cast<CCombo*>(_d->GetCtrl(idc)); }
    CSlider* Slider(int idc) { return dynamic_cast<CSlider*>(_d->GetCtrl(idc)); }
    CEdit* Edit(int idc) { return dynamic_cast<CEdit*>(_d->GetCtrl(idc)); }
    int SideNow()
    {
        CCombo* c = Combo(IDC_ARCUNIT_SIDE);
        return c && c->GetCurSel() >= 0 ? c->GetValue(c->GetCurSel()) : (int)U().side;
    }

    // ---------------------------------------------------------------- space
    float UiX(float px) const { return _ox + px / _W * _sx; }
    float UiY(float py) const { return _oy + py / _H * _sy; }
    float PxX(float ux) const { return (ux - _ox) / _sx * _W; }
    float PxY(float uy) const { return (uy - _oy) / _sy * _H; }
    void TakeSpace()
    {
        _ox = EditorTheme::FullToUiX(0);
        _oy = EditorTheme::FullToUiY(0);
        _sx = EditorTheme::FullToUiW(1);
        _sy = EditorTheme::FullToUiH(1);
        _W = (float)GEngine->Width2D();
        _H = (float)GEngine->Height2D();
        _s = _H / 1080.0f;
        _clip = Rect2DPixel(0, 0, _W, _H);
    }
    bool Over(float x, float y, float w, float h) const { return _mx >= x && _mx < x + w && _my >= y && _my < y + h; }
    void AddHit(float x, float y, float w, float h, std::function<void()> fn)
    {
        _hits.push_back({x, y, w, h, std::move(fn)});
    }

    // ---------------------------------------------------------------- widgets
    void Label(float x, float y, const char* t, PackedColor c = CSand(0.75f)) { Text(FMono, 13 * _s, x, y, c, t); }
    //! text over up to `lines` lines of width w (the last cut with "..")
    void Wrap(FontKind k, float size, float x, float y, float w, const char* text, int lines, PackedColor c, float lh)
    {
        std::string line, word, t = std::string(text) + " ";
        int n = 0;
        for (char ch : t)
        {
            if (ch != ' ')
            {
                word += ch;
                continue;
            }
            const std::string trial = line.empty() ? word : line + " " + word;
            if (TextW(k, size, trial.c_str()) > w && !line.empty() && n < lines - 1)
            {
                Text(k, size, x, y + n * lh, c, line.c_str());
                n++;
                line = word;
            }
            else
                line = trial;
            word.clear();
        }
        if (!line.empty())
            Text(k, size, x, y + n * lh, c, Fit(k, size, line.c_str(), w));
    }
    void SectionTitle(float x, float y, float w, const char* title, const char* hint = nullptr)
    {
        Rect(x, y + 2 * _s, 4 * _s, 18 * _s, COrange());
        Text(FBody, 17 * _s, x + 12 * _s, y, CInk(), title);
        if (hint)
            Text(FMono, 12 * _s, x + w, y + 4 * _s, CSand(0.6f), hint, 1);
        Rect(x, y + 22 * _s, w, 1, CBorder(0.2f));
    }
    void Button(float x, float y, float w, float h, const char* label, bool accent, bool enabled,
                std::function<void()> fn, bool active = false)
    {
        const bool hv = enabled && Over(x, y, w, h);
        PackedColor bg = accent   ? COrange(hv ? 0.95f : 0.8f)
                         : active ? COrange(0.22f)
                                  : Col(255, 255, 255, hv ? 0.1f : 0.04f);
        Rect(x, y, w, h, bg);
        Outline(x, y, w, h, accent ? COrange() : active ? COrange(0.9f) : CBorder(hv ? 0.6f : 0.3f));
        const PackedColor tc = !enabled ? CSand(0.35f)
                               : accent ? Col(20, 14, 6)
                               : active ? CInk()
                                        : CSand(hv ? 1.0f : 0.85f);
        TextMid(FBody, 14 * _s, x + 0.5f * w, y + 0.5f * h, tc, Fit(FBody, 14 * _s, label, w - 8 * _s), 0, false);
        if (enabled && fn)
            AddHit(x, y, w, h, std::move(fn));
    }
    //! a drop-down box: the current text, a triangle; a click opens the list
    void Dropdown(float x, float y, float w, float h, const RString& text, const AutoArray<RString>& labels, int cur,
                  std::function<void(int)> pick, bool enabled = true)
    {
        const bool on = enabled && labels.Size() > 1;
        const bool hv = on && Over(x, y, w, h);
        Rect(x, y, w, h, Col(0, 0, 0, hv ? 0.55f : 0.4f));
        Outline(x, y, w, h, hv ? COrange(0.8f) : CBorder(on ? 0.4f : 0.18f));
        TextMid(FBody, 14 * _s, x + 9 * _s, y + 0.5f * h, on ? CInk() : CSand(enabled ? 0.85f : 0.45f),
                Fit(FBody, 14 * _s, text, w - 30 * _s), -1, false);
        if (on)
        {
            Triangle(x + w - 12 * _s, y + 0.5f * h, 4.5f * _s, COrange(0.9f));
            std::vector<std::string> l;
            for (int i = 0; i < labels.Size(); i++)
                l.push_back((const char*)labels[i]);
            AddHit(x, y, w, h, [this, x, y, w, h, l, cur, pick]() { OpenPopup(x, y + h, w, l, cur, pick); });
        }
    }
    void OpenPopup(float x, float y, float w, const std::vector<std::string>& labels, int cur,
                   std::function<void(int)> pick)
    {
        _pop.open = true;
        _pop.x = x;
        float widest = 0;
        for (const std::string& l : labels)
            widest = std::max(widest, TextW(FBody, 14 * _s, l.c_str()));
        _pop.w = std::max(w, std::min(widest + 32 * _s, 640 * _s));
        if (_pop.x + _pop.w > _W - 8 * _s)
            _pop.x = std::max(8 * _s, _W - 8 * _s - _pop.w);
        _pop.rowH = 28 * _s;
        _pop.labels = labels;
        _pop.cur = cur;
        _pop.pick = std::move(pick);
        const int rows = std::min((int)labels.size(), 14);
        _pop.y = y + rows * _pop.rowH > _H - 10 * _s ? y - rows * _pop.rowH - 34 * _s : y;
        _pop.scroll = std::clamp(cur - rows + 1, 0, std::max(0, (int)labels.size() - rows));
    }
    void DrawPopup()
    {
        if (!_pop.open)
            return;
        const int rows = std::min((int)_pop.labels.size(), 14);
        const float h = rows * _pop.rowH;
        Rect(_pop.x, _pop.y, _pop.w, h, Col(14, 16, 12, 0.98f));
        Outline(_pop.x, _pop.y, _pop.w, h, COrange(0.7f));
        for (int r = 0; r < rows; r++)
        {
            const int i = r + _pop.scroll;
            if (i >= (int)_pop.labels.size())
                break;
            const float y = _pop.y + r * _pop.rowH;
            const bool hv = Over(_pop.x, y, _pop.w, _pop.rowH);
            if (hv || i == _pop.cur)
                Rect(_pop.x + 1, y, _pop.w - 2, _pop.rowH, i == _pop.cur ? COrange(0.25f) : Col(255, 255, 255, 0.08f));
            TextMid(FBody, 14 * _s, _pop.x + 10 * _s, y + 0.5f * _pop.rowH, i == _pop.cur ? CInk() : CSand(),
                    Fit(FBody, 14 * _s, _pop.labels[i].c_str(), _pop.w - 20 * _s), -1, false);
        }
    }
    void Toggle(float x, float y, float w, float h, const char* label, bool on, bool enabled, std::function<void()> fn,
                const char* icon = nullptr)
    {
        const bool hv = enabled && Over(x, y, w, h);
        Rect(x, y, w, h, on ? COrange(0.2f) : Col(255, 255, 255, hv ? 0.08f : 0.03f));
        Outline(x, y, w, h, on ? COrange(0.85f) : CBorder(enabled ? 0.35f : 0.15f));
        const float b = 12 * _s, bx = x + 9 * _s, by = y + 0.5f * h - 0.5f * b;
        Outline(bx, by, b, b, on ? COrange() : CSand(enabled ? 0.6f : 0.25f));
        if (on)
            Rect(bx + 3 * _s, by + 3 * _s, b - 6 * _s, b - 6 * _s, COrange());
        float lx = bx + b + 8 * _s;
        if (icon && EditorIcons::Draw(icon, lx + 10 * _s, y + 0.5f * h, 20 * _s,
                                      enabled ? (on ? COrange() : CSand(0.85f)) : CSand(0.3f)))
            lx += 26 * _s;
        TextMid(FBody, 13.5f * _s, lx, y + 0.5f * h, enabled ? (on ? CInk() : CSand()) : CSand(0.35f),
                Fit(FBody, 13.5f * _s, label, x + w - lx - 8 * _s), -1, false);
        if (enabled && fn)
            AddHit(x, y, w, h, std::move(fn));
    }
    void SliderW(float x, float y, float w, float t, const char* label, const char* value, bool enabled,
                 std::function<void(float)> set)
    {
        Label(x, y, label, enabled ? CSand(0.75f) : CSand(0.35f));
        Text(FMono, 12 * _s, x + w, y, enabled ? CInk(0.9f) : CSand(0.35f), value, 1);
        const float ty = y + 22 * _s, th = 5 * _s;
        Rect(x, ty, w, th, Col(255, 255, 255, 0.08f));
        Rect(x, ty, w * std::clamp(t, 0.0f, 1.0f), th, enabled ? COrange(0.85f) : CSand(0.3f));
        const float kx = x + w * std::clamp(t, 0.0f, 1.0f);
        Rect(kx - 4 * _s, ty - 5 * _s, 8 * _s, th + 10 * _s, enabled ? CInk() : CSand(0.4f));
        if (enabled)
            AddHit(x - 4 * _s, ty - 9 * _s, w + 8 * _s, th + 18 * _s,
                   [this, x, w, set]()
                   {
                       _drag = set;
                       _dragX = x;
                       _dragW = w;
                       _drag(std::clamp((_mx - x) / w, 0.0f, 1.0f));
                   });
    }
    //! a stock combo as a drop-down
    void StockDropdown(int idc, float x, float y, float w, float h, bool enabled = true)
    {
        CCombo* c = Combo(idc);
        if (!c)
            return;
        AutoArray<RString> l;
        for (int i = 0; i < c->GetSize(); i++)
            l.Add(c->GetText(i));
        const int cur = c->GetCurSel();
        Dropdown(
            x, y, w, h, cur >= 0 ? c->GetText(cur) : RString("-"), l, cur,
            [this, idc](int i)
            {
                if (CCombo* cc = Combo(idc))
                    cc->SetCurSel(i);
            },
            enabled && c->IsEnabled());
    }
    //! a stock slider
    void StockSlider(int idc, float x, float y, float w, const char* label, bool enabled = true, bool percent = true)
    {
        CSlider* sl = Slider(idc);
        if (!sl)
            return;
        float mn, mx;
        sl->GetRange(mn, mx);
        const float v = sl->GetThumbPos();
        const float t = mx > mn ? (v - mn) / (mx - mn) : 0;
        char val[32];
        if (percent)
            snprintf(val, sizeof(val), "%d %%", (int)lrintf(v * 100));
        else
            snprintf(val, sizeof(val), "%.2f", v);
        SliderW(x, y, w, t, label, val, enabled,
                [this, idc, mn, mx](float k)
                {
                    if (CSlider* s2 = Slider(idc))
                        s2->SetThumbPos(mn + k * (mx - mn));
                });
    }
    //! a stock text field placed into the window
    void PlaceEdit(int idc, float x, float y, float w, float h)
    {
        if (!Edit(idc))
            return;
        Rect(x, y, w, h, Col(0, 0, 0, 0.45f));
        Outline(x, y, w, h, CBorder(0.4f));
        _placed.push_back({idc, x + 2 * _s, y + 2 * _s, w - 4 * _s, h - 4 * _s});
        _holes.push_back({x, y, w, h});
    }

    // ---------------------------------------------------------------- behaviours (init snippets)
    std::string InitText()
    {
        CEdit* e = Edit(IDC_ARCUNIT_INIT);
        return e ? (const char*)e->GetText() : (const char*)U().init;
    }
    void SetInitText(const std::string& t)
    {
        if (CEdit* e = Edit(IDC_ARCUNIT_INIT))
            e->SetText(t.c_str());
        else
            U().init = t.c_str();
    }
    bool PresetOn(const Preset& p) { return FindNoCase(InitText(), p.code) != std::string::npos; }
    void PresetToggle(const Preset& p)
    {
        std::string t = InitText();
        const size_t at = FindNoCase(t, p.code);
        if (at != std::string::npos)
        {
            size_t end = at + strlen(p.code);
            while (end < t.size() && (t[end] == ';' || t[end] == ' '))
                end++;
            t.erase(at, end - at);
            while (!t.empty() && t.back() == ' ')
                t.pop_back();
        }
        else
        {
            if (!t.empty() && t.back() != ' ')
                t += ' ';
            t += std::string(p.code) + ";";
        }
        SetInitText(t);
    }

    // ---------------------------------------------------------------- the list of classes
    void BuildItems(int side, int type)
    {
        if (side == _itemsSide && type == _itemsType)
            return;
        _itemsSide = side;
        _itemsType = type;
        _items.clear();
        _searchFor = "\x01";
        _listScroll = 0;
        const ParamClass* cls = Pars.GetClass("CfgVehicles");
        if (!cls)
            return;
        const ParamClass* man = cls->GetClass("Man");
        for (int i = 0; i < cls->GetEntryCount(); i++)
        {
            const ParamEntry& e = cls->GetEntry(i);
            const ParamClass* c = e.GetClassInterface();
            if (!c || Int(&e, "scope") != 2)
                continue;
            const int vs = Int(&e, "side", -1);
            const bool isMan = man && c->IsDerivedFrom(*man);
            // the same filter as the stock dialog's class and vehicle lists
            if (side == TEmpty)
            {
                if (vs == TLogic || isMan)
                    continue;
            }
            else
            {
                if (vs != side)
                    continue;
                if (!Int(&e, "hasDriver") && !Int(&e, "hasGunner") && !Int(&e, "hasCommander"))
                    continue;
            }
            const RString vc = Str(&e, "vehicleClass");
            // by what the class is, not by its vehicleClass string, and a class without the string is
            // listed too (VBS1 Remastered 13a22e3: a mod's units on the right tab)
            if (TypeOfVehicleClass(e.GetName()) != type)
                continue;
            Item it;
            it.cls = e.GetName();
            it.vclass = vc;
            it.label = ClassName(e.GetName());
            if (isMan)
            {
                // what he carries: the first weapons
                std::string h;
                const AutoArray<RString> w = Arr(&e, "weapons");
                int shown = 0;
                for (int k = 0; k < w.Size() && shown < 2; k++)
                {
                    const ParamEntry* wc = WpnCls(w[k]);
                    if (!wc || Str(wc, "displayName").GetLength() == 0 || !(Int(wc, "weaponType") & (1 | 2 | 16)))
                        continue;
                    h += std::string(h.empty() ? "" : " / ") + (const char*)WeaponName(w[k]);
                    shown++;
                }
                it.hint = h.empty() ? VehicleClassLabel(vc) : RString(h.c_str());
            }
            else
                it.hint = VehicleClassLabel(vc);
            it.lower = Low(it.label) + "\n" + Low(it.cls) + "\n" + Low(it.hint);
            _items.push_back(it);
        }
        std::sort(_items.begin(), _items.end(),
                  [](const Item& a, const Item& b) { return stricmp(a.label, b.label) < 0; });
    }
    void FilterItems()
    {
        if (_search == _searchFor)
            return;
        _searchFor = _search;
        _shown.clear();
        _listScroll = 0;
        const std::string q = Low(_search.c_str());
        for (int i = 0; i < (int)_items.size(); i++)
            if (q.empty() || _items[i].lower.find(q) != std::string::npos)
                _shown.push_back(i);
    }
    void ChooseItem(const Item& it)
    {
        if (CCombo* cc = Combo(IDC_ARCUNIT_CLASS))
            for (int i = 0; i < cc->GetSize(); i++)
                if (!stricmp(cc->GetData(i), it.vclass))
                {
                    if (cc->GetCurSel() != i)
                        cc->SetCurSel(i);
                    break;
                }
        if (CCombo* vc = Combo(IDC_ARCUNIT_VEHICLE))
            for (int i = 0; i < vc->GetSize(); i++)
                if (!stricmp(vc->GetData(i), it.cls))
                {
                    vc->SetCurSel(i);
                    break;
                }
    }
    void ChooseClass(const char* cls)
    {
        Item it;
        it.cls = cls;
        it.vclass = Str(VehCls(cls), "vehicleClass");
        ChooseItem(it);
        _type = TypeOfVehicleClass(Cls());
    }
    void SetSide(int side)
    {
        CCombo* c = Combo(IDC_ARCUNIT_SIDE);
        if (!c || !c->IsEnabled())
            return;
        for (int i = 0; i < c->GetSize(); i++)
            if (c->GetValue(i) == side)
            {
                c->SetCurSel(i);
                break;
            }
    }

    // ---------------------------------------------------------------- header
    RString UnitNameNow() { return ClassName(Cls()); }
    void DrawHeader(float x, float y, float w)
    {
        const float h = 92 * _s;
        Rect(x, y, 6 * _s, h, COrange());
        const RString name = UnitNameNow();
        if (stricmp(name, _shownName) != 0)
        {
            _shownName = name;
            _nameAt = Glob.uiTime;
        }
        const float k = Ease((Glob.uiTime - _nameAt) / 0.38f);
        // the unit's number in the group
        const float bx = x + 24 * _s, by = y + 16 * _s;
        Rect(bx, by + 4 * _s, 26 * _s, 26 * _s, COrange());
        char num[8];
        snprintf(num, sizeof(num), "%d", _d->_index >= 0 ? _d->_index + 1 : 0);
        TextMid(FBody, 16 * _s, bx + 13 * _s, by + 17 * _s, Col(20, 14, 6), _d->_index >= 0 ? num : "+", 0, false);
        Text(FCond, 34 * _s, bx + 38 * _s - 12 * _s * (1 - k), by - 4 * _s, CInk(0.2f + 0.8f * k),
             Fit(FCond, 34 * _s, name, w - 560 * _s));
        // class, group, variable
        std::string sub = IsMan(Cls()) ? (const char*)L("STR_OP_UW_SUB_NAMEHINT")
                                       : (const char*)VehicleClassLabel(Str(VehCls(Cls()), "vehicleClass"));
        char b[160];
        if (_d->_index >= 0 && _d->_indexGroup >= 0)
            snprintf(b, sizeof(b), (const char*)L("STR_OP_UW_SUB_GROUP"), _d->_indexGroup + 1, _d->_index + 1);
        else
            snprintf(b, sizeof(b), "%s", (const char*)L("STR_OP_UW_SUB_NEW"));
        sub += std::string(" \xC2\xB7 ") + b;
        if (CEdit* e = Edit(IDC_ARCUNIT_TEXT); e && e->GetText().GetLength() > 0)
        {
            snprintf(b, sizeof(b), (const char*)L("STR_OP_UW_SUB_VAR"), (const char*)e->GetText());
            sub += std::string(" \xC2\xB7 ") + b;
        }
        Text(FMono, 13 * _s, bx, y + 60 * _s, CSand(0.8f), Fit(FMono, 13 * _s, sub.c_str(), w - 560 * _s));
        // chips: side, type, control
        const int side = SideNow();
        PackedColor sc = side == TWest       ? CBlue()
                         : side == TEast     ? CRed()
                         : side == TGuerrila ? CGreen()
                         : side == TCivilian ? Col(190, 150, 220)
                                             : CSand();
        RString sideText = side == TWest       ? LocalizeString(IDS_WEST)
                           : side == TEast     ? LocalizeString(IDS_EAST)
                           : side == TGuerrila ? LocalizeString(IDS_GUERRILA)
                           : side == TCivilian ? LocalizeString(IDS_CIVILIAN)
                           : side == TLogic    ? LocalizeString(IDS_LOGIC)
                                               : LocalizeString(IDS_EMPTY);
        const char* typeKeys[] = {"STR_OP_UW_T_INF", "STR_OP_UW_T_VEH", "STR_OP_UW_T_AIR", "STR_OP_UW_T_STATIC"};
        const RString typeText = L(typeKeys[std::clamp(_type, 0, 3)]);
        int ctrl = U().player;
        if (CCombo* cc = Combo(IDC_ARCUNIT_CTRL); cc && cc->GetCurSel() >= 0)
            ctrl = cc->GetValue(cc->GetCurSel());
        const RString ctrlText = L(ctrl >= APPlayableC     ? "STR_OP_UW_C_PLAYABLE"
                                   : ctrl != APNonplayable ? "STR_OP_UW_C_PLAYER"
                                                           : "STR_OP_UW_C_AI");
        float cx = x + w - 24 * _s;
        auto chip = [&](const RString& t, PackedColor c)
        {
            const float tw = TextW(FBody, 16 * _s, t) + 28 * _s;
            cx -= tw;
            Outline(cx, y + 30 * _s, tw, 32 * _s, c, 2);
            TextMid(FBody, 16 * _s, cx + 0.5f * tw, y + 46 * _s, c, t, 0, false);
            cx -= 10 * _s;
        };
        chip(ctrlText, COrange());
        chip(typeText, CSand());
        chip(sideText, sc);
        Rect(x, y + h, w, 1, CBorder(0.2f));
    }

    // ---------------------------------------------------------------- left column
    void DrawLeft(float x, float y, float w, float h)
    {
        const float s = _s;
        SectionTitle(x, y, w, L("STR_OP_UW_S_SIDE"));
        CCombo* sideCombo = Combo(IDC_ARCUNIT_SIDE);
        const bool sideFree = sideCombo && sideCombo->IsEnabled();
        const int side = SideNow();
        const int sides[4] = {TWest, TEast, TGuerrila, TCivilian};
        const int ids[4] = {IDS_WEST, IDS_EAST, IDS_GUERRILA, IDS_CIVILIAN};
        static const char* const sideIcons[4] = {"side_west", "side_east", "side_guer", "side_civ"};
        const float bw = (w - 6 * s) / 2;
        for (int i = 0; i < 4; i++)
        {
            const int sv = sides[i];
            const float bx = x + (i % 2) * (bw + 6 * s), by = y + 32 * s + (i / 2) * 36 * s;
            Button(bx, by, bw, 30 * s, LocalizeString(ids[i]), false, sideFree || side == sv,
                   sideFree ? std::function<void()>([this, sv]() { SetSide(sv); }) : nullptr, side == sv);
            EditorIcons::Draw(sideIcons[i], bx + 18 * s, by + 15 * s, 20 * s,
                              Col(255, 255, 255, sideFree || side == sv ? 1.0f : 0.4f));
        }
        // type
        const char* typeKeys[] = {"STR_OP_UW_T_INF", "STR_OP_UW_T_VEH", "STR_OP_UW_T_AIR", "STR_OP_UW_T_STATIC"};
        static const char* const typeIcons[4] = {"cat_infantry", "cat_armor", "cat_heli", "cat_static"};
        const float tw = (w - 3 * 6 * s) / 4;
        for (int i = 0; i < 4; i++)
        {
            const RString name = L(typeKeys[i]);
            const bool fits = TextW(FBody, 14 * s, name) + 30 * s < tw;
            const float bx = x + i * (tw + 6 * s);
            Button(
                bx, y + 108 * s, tw, 30 * s, fits ? (const char*)(RString("      ") + name) : "", false, true,
                [this, i]() { _type = i; }, _type == i);
            const float ix = fits ? bx + 0.5f * (tw - TextW(FBody, 14 * s, name)) - 2 * s : bx + 0.5f * tw;
            EditorIcons::Draw(typeIcons[i], ix, y + 123 * s, 20 * s, _type == i ? CInk() : CSand(0.85f));
        }
        // the classes
        const float ly = y + 150 * s;
        SectionTitle(x, ly, w, L(_type == TInf ? "STR_OP_UW_S_SOLDIER" : "STR_OP_UW_S_VEHICLE"));
        // search
        {
            const float sy = ly + 30 * s, sh = 30 * s;
            const bool hv = Over(x, sy, w, sh);
            Rect(x, sy, w, sh, Col(0, 0, 0, 0.5f));
            Outline(x, sy, w, sh, _searchFocus ? COrange() : CBorder(hv ? 0.6f : 0.35f));
            const bool hint = _search.empty() && !_searchFocus;
            TextMid(FBody, 14 * s, x + 10 * s, sy + 0.5f * sh, hint ? CSand(0.45f) : CInk(),
                    Fit(FBody, 14 * s, hint ? (const char*)L("STR_OP_UW_SEARCH") : _search.c_str(), w - 40 * s), -1,
                    false);
            if (_searchFocus && fmodf(Glob.uiTime - _caretAt, 1.0f) < 0.6f)
                Rect(x + 10 * s + std::min(TextW(FBody, 14 * s, _search.c_str()), w - 40 * s), sy + 5 * s, 2 * s,
                     sh - 10 * s, COrange());
            if (!_search.empty())
            {
                Button(x + w - 28 * s, sy + 3 * s, 24 * s, sh - 6 * s, "x", false, true, [this]() { _search.clear(); });
            }
            AddHit(x, sy, w - (_search.empty() ? 0 : 30 * s), sh,
                   [this]()
                   {
                       _searchFocus = true;
                       _caretAt = Glob.uiTime;
                   });
        }
        BuildItems(side, _type);
        FilterItems();
        const float rowH = 40 * s;
        _listX = x;
        _listY = ly + 66 * s;
        _listW = w;
        _listH = h - (ly + 66 * s - y);
        _listRows = std::max(1, (int)(_listH / rowH));
        _listScroll = std::clamp(_listScroll, 0, std::max(0, (int)_shown.size() - _listRows));
        const RString shown = Cls();
        for (int r = 0; r < _listRows; r++)
        {
            const int i = r + _listScroll;
            if (i >= (int)_shown.size())
                break;
            const Item& it = _items[_shown[i]];
            const float iy = _listY + r * rowH;
            const bool sel = !stricmp(it.cls, shown);
            const bool hv = Over(x, iy, w, rowH - 2 * s);
            const float pad = hv ? 16 * s : 10 * s;
            Rect(x, iy, w, rowH - 2 * s, sel ? COrange(0.18f) : Col(255, 255, 255, hv ? 0.07f : 0.02f));
            if (sel)
                Rect(x, iy, 3 * s, rowH - 2 * s, COrange());
            // the class's tactical symbol, the text after it
            const TS::Role role = TS::Classify(it.cls);
            TS::Style st;
            st.fill = TS::SideColor(side);
            st.alpha = sel ? 1.0f : 0.85f;
            TS::Draw(x + 24 * s, iy + 19 * s, 22 * s, AffilOf(side, role), role, st, _clip);
            const float tx = x + 48 * s + (pad - 10 * s);
            Text(FBody, 15 * s, tx, iy + 3 * s, sel ? CInk() : CSand(),
                 Fit(FBody, 15 * s, it.label, x + w - tx - 8 * s));
            Text(FMono, 11 * s, tx, iy + 22 * s, CSand(0.5f), Fit(FMono, 11 * s, it.hint, x + w - tx - 8 * s));
            Item copy = it;
            AddHit(x, iy, w, rowH - 2 * s, [this, copy]() { ChooseItem(copy); });
        }
        if (_shown.empty())
            Text(FMono, 12 * s, x + 6 * s, _listY + 6 * s, CSand(0.45f), L("STR_OP_UW_NOCLASSES"));
        if ((int)_shown.size() > _listRows)
        {
            const float th = _listH * _listRows / (float)_shown.size();
            const float ty = _listY + (_listH - th) * _listScroll / (float)std::max(1, (int)_shown.size() - _listRows);
            Rect(x + w - 3 * s, ty, 3 * s, th, CSand(0.4f));
        }
    }
    void Toast(const RString& t)
    {
        _toast = (const char*)t;
        _toastAt = Glob.uiTime;
    }

    // ---------------------------------------------------------------- centre: the class
    //! the symbol, the name and the picture of the class
    float DrawPreview(float x, float y, float w)
    {
        const float s = _s;
        const RString cls = Cls();
        SectionTitle(x, y, w, L("STR_OP_UW_S_PREVIEW"));
        const float py = y + 30 * s, ph = 150 * s;
        Panel(x, py, w, ph, 0.5f, 0.25f);
        const int side = SideNow();
        const TS::Role role = TS::Classify(cls);
        TS::Style st;
        st.fill = TS::SideColor(side);
        TS::Draw(x + 70 * s, py + 0.5f * ph, 92 * s, AffilOf(side, role), role, st, _clip);
        const float tx = x + 150 * s;
        Text(FBody, 22 * s, tx, py + 18 * s, CInk(), Fit(FBody, 22 * s, ClassName(cls), w - 150 * s - 220 * s));
        Text(FMono, 13 * s, tx, py + 52 * s, CSand(0.7f), Fit(FMono, 13 * s, cls, w - 150 * s - 220 * s));
        Text(FMono, 13 * s, tx, py + 74 * s, CSand(0.55f),
             Fit(FMono, 13 * s, VehicleClassLabel(Str(VehCls(cls), "vehicleClass")), w - 150 * s - 220 * s));
        if (Texture* t = Picture("CfgVehicles", cls))
        {
            const float cw = 190 * s, chh = ph - 24 * s;
            Rect(x + w - cw - 12 * s, py + 12 * s, cw, chh, Col(226, 220, 204, 0.95f));
            const float iw = cw - 12 * s, ih = std::min(chh - 12 * s, iw);
            DrawPicture(t, x + w - cw - 6 * s, py + 12 * s + 0.5f * (chh - ih), iw, ih, 1);
        }
        return py + ph + 14 * s;
    }
    //! the weapons and magazines of the class, read-only (the class's own lists)
    void DrawLoadout(float x, float y, float w, float h)
    {
        const float s = _s;
        const RString cls = Cls();
        const ParamEntry* vc = VehCls(cls);
        SectionTitle(x, y, w, L("STR_OP_UW_S_WEAPONS"), L("STR_OP_UW_S_WEAPONS_HINT"));
        float yy = y + 30 * s;
        const AutoArray<RString> weapons = Arr(vc, "weapons");
        const AutoArray<RString> mags = Arr(vc, "magazines");
        // the weapons as cards
        float px = x;
        int cards = 0;
        const float cw = 150 * s, chh = 96 * s;
        for (int i = 0; i < weapons.Size(); i++)
        {
            const ParamEntry* wc = WpnCls(weapons[i]);
            if (!wc || Str(wc, "displayName").GetLength() == 0)
                continue;
            if (px + cw > x + w)
                break;
            Rect(px, yy, cw, chh, Col(226, 220, 204, 0.95f));
            if (Texture* t = Picture("CfgWeapons", weapons[i]))
            {
                const float iw = cw - 12 * s, ih = iw * 0.5f;
                DrawPicture(t, px + 6 * s, yy + 4 * s + 0.5f * (chh - 28 * s - ih), iw, ih, 1);
            }
            TextMid(FBody, 12.5f * s, px + 0.5f * cw, yy + chh - 12 * s, Col(30, 30, 26),
                    Fit(FBody, 12.5f * s, WeaponName(weapons[i]), cw - 8 * s), 0, false);
            px += cw + 8 * s;
            cards++;
        }
        if (cards == 0)
            Text(FMono, 12 * s, x + 4 * s, yy + 4 * s, CSand(0.45f), L("STR_OP_UW_NOWEAPONS"));
        yy += (cards > 0 ? chh + 14 * s : 26 * s);
        // the magazines, counted
        SectionTitle(x, yy, w, L("STR_OP_UW_S_MAGAZINES"));
        yy += 30 * s;
        std::vector<std::pair<RString, int>> rows;
        for (int i = 0; i < mags.Size(); i++)
        {
            bool found = false;
            for (auto& r : rows)
                if (!stricmp(r.first, mags[i]))
                {
                    r.second++;
                    found = true;
                    break;
                }
            if (!found)
                rows.push_back({mags[i], 1});
        }
        const float rowH = 28 * s, colW = (w - 10 * s) * 0.5f;
        const int perCol = std::max(1, (int)((y + h - yy) / rowH));
        for (int i = 0; i < (int)rows.size() && i < perCol * 2; i++)
        {
            const float rx = x + (i / perCol) * (colW + 10 * s), ry = yy + (i % perCol) * rowH;
            Rect(rx, ry, colW, rowH - 3 * s, Col(255, 255, 255, 0.03f));
            char n[16];
            snprintf(n, sizeof(n), "%d x", rows[i].second);
            Text(FMono, 13 * s, rx + 8 * s, ry + 4 * s, COrange(0.9f), n);
            Text(FBody, 13.5f * s, rx + 52 * s, ry + 3 * s, CSand(),
                 Fit(FBody, 13.5f * s, MagName(rows[i].first), colW - 60 * s));
        }
        if (rows.empty())
            Text(FMono, 12 * s, x + 4 * s, yy + 4 * s, CSand(0.45f), L("STR_OP_UW_NOMAGS"));
    }
    void DrawSoldier(float x, float y, float w, float h)
    {
        const float yy = DrawPreview(x, y, w);
        DrawLoadout(x, yy, w, y + h - yy);
    }
    void DrawVehicle(float x, float y, float w, float h)
    {
        const float s = _s;
        const RString cls = Cls();
        const ParamEntry* vc = VehCls(cls);
        float yy = DrawPreview(x, y, w);
        // crew and passengers
        SectionTitle(x, yy, w, L("STR_OP_UW_S_CREW"));
        yy += 30 * s;
        const bool air = _type == TAir;
        const RString crew = Str(vc, "crew");
        const RString crewName = crew.GetLength() > 0 ? ClassName(crew) : RString("-");
        const bool empty = SideNow() == TEmpty;
        auto seat = [&](const char* key, bool has)
        {
            if (!has)
                return;
            Rect(x, yy, w, 30 * s, Col(255, 255, 255, 0.03f));
            Text(FBody, 14 * s, x + 10 * s, yy + 6 * s, CSand(), L(key));
            Text(FBody, 14 * s, x + 0.4f * w, yy + 6 * s, empty ? CSand(0.4f) : CInk(),
                 empty ? L("STR_OP_UW_V_EMPTYNOW") : crewName);
            yy += 34 * s;
        };
        seat("STR_OP_UW_V_COMMANDER", Int(vc, "hasCommander") != 0);
        seat("STR_OP_UW_V_GUNNER", Int(vc, "hasGunner") != 0);
        seat(air ? "STR_OP_UW_V_PILOT" : "STR_OP_UW_V_DRIVER", Int(vc, "hasDriver") != 0);
        const int cargo = Int(vc, "transportSoldier");
        char b[64];
        if (cargo > 0)
            snprintf(b, sizeof(b), (const char*)L("STR_OP_UW_V_CARGO_N"), cargo);
        else
            snprintf(b, sizeof(b), "%s", (const char*)L("STR_OP_UW_V_CARGO_NONE"));
        Text(FBody, 14 * s, x + 10 * s, yy + 6 * s, CSand(), L("STR_OP_UW_V_CARGO"));
        Text(FBody, 14 * s, x + 0.4f * w, yy + 6 * s, CSand(0.7f), b);
        yy += 36 * s;
        CCombo* sideCombo = Combo(IDC_ARCUNIT_SIDE);
        const bool free = sideCombo && sideCombo->IsEnabled();
        static int lastSide = TWest;
        if (!empty)
            lastSide = SideNow();
        Button(
            x, yy, 200 * s, 30 * s, L("STR_OP_UW_V_FILL"), false, free && empty, [this]() { SetSide(lastSide); },
            !empty);
        Button(
            x + 210 * s, yy, 200 * s, 30 * s, L("STR_OP_UW_V_EMPTY"), false, free && !empty,
            [this]() { SetSide(TEmpty); }, empty);
        yy += 44 * s;
        DrawLoadout(x, yy, w, y + h - yy);
    }

    // ---------------------------------------------------------------- right column
    void DrawRight(float x, float y, float w, float h)
    {
        const float s = _s;
        const bool man = IsMan(Cls());
        const float cw = (w - 20 * s) * 0.5f;
        // A: the unit, state, placement
        float yy = y;
        SectionTitle(x, yy, cw, L(man ? "STR_OP_UW_S_UNIT" : "STR_OP_UW_S_VEHUNIT"));
        yy += 30 * s;
        const float fh = 30 * s, lw = 156 * s;
        auto row = [&](const char* label)
        {
            Label(x, yy + 8 * s, L(label));
            const float r = yy;
            yy += fh + 6 * s;
            return r;
        };
        if (man)
            StockDropdown(IDC_ARCUNIT_RANK, x + lw, row("STR_OP_UW_F_RANK"), cw - lw, fh);
        // control
        {
            const float ry = row("STR_OP_UW_F_CONTROL");
            CCombo* cc = Combo(IDC_ARCUNIT_CTRL);
            if (cc && man)
            {
                int vPlayer = -1, vPlayable = -1;
                for (int i = 0; i < cc->GetSize(); i++)
                {
                    const int v = cc->GetValue(i);
                    if (v >= APPlayerCommander && v <= APPlayerGunner && vPlayer < 0)
                        vPlayer = i;
                    if (v >= APPlayableC && vPlayable < 0)
                        vPlayable = i;
                }
                const int cur = cc->GetCurSel();
                const float bw = (cw - 8 * s) / 3;
                const int idx[3] = {vPlayer, vPlayable, 0};
                const char* keys[3] = {"STR_OP_UW_C_PLAYER", "STR_OP_UW_C_PLAYABLE", "STR_OP_UW_C_AI"};
                for (int k = 0; k < 3; k++)
                {
                    const int ii = idx[k];
                    Button(
                        x + k * (bw + 4 * s), ry + 27 * s, bw, fh, L(keys[k]), false, ii >= 0,
                        [this, ii]()
                        {
                            if (CCombo* c2 = Combo(IDC_ARCUNIT_CTRL))
                                c2->SetCurSel(ii);
                        },
                        cur == ii);
                }
                yy += 29 * s;
            }
            else
                StockDropdown(IDC_ARCUNIT_CTRL, x + lw, ry, cw - lw, fh);
        }
        PlaceEdit(IDC_ARCUNIT_TEXT, x + lw, row("STR_OP_UW_F_NAME"), cw - lw, fh);
        PlaceEdit(kIdcDesc, x + lw, row("STR_OP_UW_F_DESC"), cw - lw, fh);
        StockDropdown(IDC_ARCUNIT_AGE, x + lw, row("STR_OP_UW_F_AGE"), cw - lw, fh);
        StockDropdown(IDC_ARCUNIT_LOCK, x + lw, row("STR_OP_UW_F_LOCK"), cw - lw, fh);
        yy += 4 * s;
        SectionTitle(x, yy, cw, L("STR_OP_UW_S_STATE"));
        yy += 30 * s;
        StockSlider(IDC_ARCUNIT_SKILL, x, yy, cw, L("STR_OP_UW_F_SKILL"), true, false);
        yy += 40 * s;
        StockSlider(IDC_ARCUNIT_HEALTH, x, yy, cw, L("STR_OP_UW_F_HEALTH"));
        yy += 40 * s;
        StockSlider(IDC_ARCUNIT_AMMO, x, yy, cw, L("STR_OP_UW_F_AMMO"));
        yy += 40 * s;
        StockSlider(IDC_ARCUNIT_FUEL, x, yy, cw, man ? L("STR_OP_UW_F_FUEL_NA") : L("STR_OP_UW_F_FUEL"), !man);
        yy += 44 * s;
        SectionTitle(x, yy, cw, L("STR_OP_UW_S_PLACE"));
        yy += 30 * s;
        // azimuth dial + its edit
        {
            const float r = 34 * s, cx = x + r + 4 * s, cy = yy + r + 2 * s;
            CEdit* az = Edit(IDC_ARCUNIT_AZIMUT);
            const float deg = az ? (float)atof(az->GetText()) : U().azimut;
            for (int k = 0; k < 48; k++)
            {
                const float a0 = k * 6.2831853f / 48, a1 = (k + 1) * 6.2831853f / 48;
                const float xy[6] = {
                    cx, cy, cx + r * sinf(a0), cy - r * cosf(a0), cx + r * sinf(a1), cy - r * cosf(a1)};
                EditorHud::Poly(xy, 3, Col(0, 0, 0, 0.45f));
            }
            for (int k = 0; k < 24; k++)
            {
                const float a = k * 6.2831853f / 24, r0 = k % 6 == 0 ? r - 9 * s : r - 5 * s;
                const float xy[8] = {cx + r0 * sinf(a) - 1, cy - r0 * cosf(a),    cx + r * sinf(a) - 1,
                                     cy - r * cosf(a),      cx + r * sinf(a) + 1, cy - r * cosf(a),
                                     cx + r0 * sinf(a) + 1, cy - r0 * cosf(a)};
                EditorHud::Poly(xy, 4, CSand(0.6f));
            }
            const float a = deg * 3.14159265f / 180;
            const float nx = sinf(a), ny = -cosf(a);
            const float xy[6] = {cx + nx * (r - 4 * s), cy + ny * (r - 4 * s), cx - ny * 4 * s,
                                 cy + nx * 4 * s,       cx + ny * 4 * s,       cy - nx * 4 * s};
            EditorHud::Poly(xy, 3, COrange());
            Text(FMono, 10 * s, cx, cy - r - 1 * s, CInk(0.8f), "N", 0);
            AddHit(cx - r, cy - r, 2 * r, 2 * r,
                   [this, cx, cy]()
                   {
                       float d = atan2f(_mx - cx, -(_my - cy)) * 180 / 3.14159265f;
                       if (d < 0)
                           d += 360;
                       char b[16];
                       snprintf(b, sizeof(b), "%d", 5 * (int)lrintf(d / 5) % 360);
                       if (CEdit* e = Edit(IDC_ARCUNIT_AZIMUT))
                           e->SetText(b);
                   });
            Label(x + 2 * r + 16 * s, yy + 4 * s, L("STR_OP_UW_F_AZIMUTH"));
            PlaceEdit(IDC_ARCUNIT_AZIMUT, x + 2 * r + 16 * s, yy + 22 * s, 70 * s, fh);
            yy += 2 * r + 12 * s;
        }
        StockDropdown(IDC_ARCUNIT_SPECIAL, x + lw, row("STR_OP_UW_F_SPECIAL"), cw - lw, fh);
        PlaceEdit(IDC_ARCUNIT_PLACE, x + lw, row("STR_OP_UW_F_RADIUS"), 80 * s, fh);
        StockSlider(IDC_ARCUNIT_PRESENCE, x, yy, cw, L("STR_OP_UW_F_PRESENCE"));
        yy += 40 * s;
        Label(x, yy, L("STR_OP_UW_F_CONDITION"));
        PlaceEdit(IDC_ARCUNIT_PRESENCE_COND, x, yy + 18 * s, cw, fh);

        // B: behaviour presets + init
        const float bx = x + cw + 20 * s;
        yy = y;
        SectionTitle(bx, yy, cw, L("STR_OP_UW_S_BEHAVIOUR"), L("STR_OP_UW_S_BEH_HINT"));
        yy += 30 * s;
        const float th = 30 * s;
        for (const Preset& p : kPresets)
        {
            if (p.manOnly && !man)
                continue;
            const bool on = PresetOn(p);
            const std::string icon = std::string("beh_") + p.id;
            Toggle(bx, yy, cw, th, L(p.labelKey), on, true, [this, pp = &p]() { PresetToggle(*pp); }, icon.c_str());
            yy += th + 5 * s;
        }
        // random position from markers: the stock markers[] of the unit
        if (man)
        {
            std::vector<std::string> prefixes;
            for (int i = 0; _d->_template && i < _d->_template->markers.Size(); i++)
            {
                std::string n = (const char*)_d->_template->markers[i].name;
                const size_t u = n.find_last_of('_');
                const std::string p = u != std::string::npos ? n.substr(0, u + 1) + "*" : n;
                if (std::find(prefixes.begin(), prefixes.end(), p) == prefixes.end())
                    prefixes.push_back(p);
            }
            const bool on = U().markers.Size() > 0;
            const float tw = cw - 100 * s;
            Toggle(bx, yy, prefixes.empty() && !on ? cw : tw, th, L("STR_OP_UW_B_MARKERS"), on, on || !prefixes.empty(),
                   [this, on, prefixes]()
                   {
                       if (on)
                           U().markers.Clear();
                       else if (!prefixes.empty())
                           SetMarkers(prefixes[0]);
                   });
            if (!prefixes.empty())
            {
                AutoArray<RString> labels;
                for (const std::string& p : prefixes)
                    labels.Add(p.c_str());
                Dropdown(bx + tw + 6 * s, yy, 94 * s, th, on ? RString(U().markers[0]) : labels[0], labels, 0,
                         [this, prefixes](int i) { SetMarkers(prefixes[i]); });
            }
            yy += th + 5 * s;
        }
        // own script
        yy += 8 * s;
        SectionTitle(bx, yy, cw, L("STR_OP_UW_S_INIT"));
        yy += 30 * s;
        const float ih = std::min(y + h - yy, 210 * s);
        const bool hv = Over(bx, yy, cw, ih);
        Rect(bx, yy, cw, ih, Col(0, 0, 0, 0.5f));
        Outline(bx, yy, cw, ih, hv ? COrange(0.9f) : CBorder(0.35f));
        LoadLines();
        float ly = yy + 8 * s;
        if (_lines.size() == 1 && _lines[0].empty())
            Wrap(FBody, 14 * s, bx + 10 * s, ly, cw - 20 * s, L("STR_OP_UW_INIT_EMPTY"), 3, CSand(0.5f), 19 * s);
        for (size_t i = 0; i < _lines.size() && ly < yy + ih - 50 * s; i++)
        {
            DrawCodeLine(bx + 10 * s, ly, cw - 20 * s, _lines[i], 14 * s);
            ly += 20 * s;
        }
        Button(bx + cw - 190 * s, yy + ih - 36 * s, 180 * s, 28 * s, L("STR_OP_UW_EXPAND"), false, true,
               [this]() { OpenEditor(); });
        AddHit(bx, yy, cw, ih - 40 * s, [this]() { OpenEditor(); });
    }
    void SetMarkers(const std::string& prefix)
    {
        U().markers.Clear();
        const bool wild = !prefix.empty() && prefix.back() == '*';
        const std::string p = wild ? prefix.substr(0, prefix.size() - 1) : prefix;
        for (int i = 0; i < _d->_template->markers.Size(); i++)
        {
            const std::string n = (const char*)_d->_template->markers[i].name;
            if (wild ? n.compare(0, p.size(), p) == 0 : n == p)
                U().markers.Add(n.c_str());
        }
    }

    // ---------------------------------------------------------------- copy / paste
    void CopyUnit()
    {
        auto sel = [&](int idc)
        {
            CCombo* c = Combo(idc);
            return c ? c->GetCurSel() : -1;
        };
        auto slider = [&](int idc, float def)
        {
            CSlider* s = Slider(idc);
            return s ? s->GetThumbPos() : def;
        };
        auto text = [&](int idc)
        {
            CEdit* e = Edit(idc);
            return std::string(e ? (const char*)e->GetText() : "");
        };
        Clip c;
        c.valid = true;
        c.vehicle = Cls();
        c.side = SideNow();
        c.skill = slider(IDC_ARCUNIT_SKILL, U().skill);
        c.health = slider(IDC_ARCUNIT_HEALTH, U().health);
        c.fuel = slider(IDC_ARCUNIT_FUEL, U().fuel);
        c.ammo = slider(IDC_ARCUNIT_AMMO, U().ammo);
        c.presence = slider(IDC_ARCUNIT_PRESENCE, U().presence);
        c.rank = sel(IDC_ARCUNIT_RANK);
        c.special = sel(IDC_ARCUNIT_SPECIAL);
        c.age = sel(IDC_ARCUNIT_AGE);
        c.lock = sel(IDC_ARCUNIT_LOCK);
        c.init = InitText();
        c.presenceCond = text(IDC_ARCUNIT_PRESENCE_COND);
        c.description = text(kIdcDesc);
        g_clip = c;
        Toast(L("STR_OP_UW_COPIED"));
    }
    void PasteUnit()
    {
        if (!g_clip.valid)
            return;
        const Clip& c = g_clip;
        SetSide(c.side);
        ChooseClass(c.vehicle);
        auto setSel = [&](int idc, int i)
        {
            CCombo* cb = Combo(idc);
            if (cb && i >= 0 && i < cb->GetSize())
                cb->SetCurSel(i);
        };
        auto setSlider = [&](int idc, float v)
        {
            if (CSlider* s = Slider(idc))
                s->SetThumbPos(v);
        };
        auto setText = [&](int idc, const std::string& t)
        {
            if (CEdit* e = Edit(idc))
                e->SetText(t.c_str());
        };
        if (IsMan(Cls()))
            setSel(IDC_ARCUNIT_RANK, c.rank);
        setSel(IDC_ARCUNIT_SPECIAL, c.special);
        setSel(IDC_ARCUNIT_AGE, c.age);
        setSel(IDC_ARCUNIT_LOCK, c.lock);
        setSlider(IDC_ARCUNIT_SKILL, c.skill);
        setSlider(IDC_ARCUNIT_HEALTH, c.health);
        setSlider(IDC_ARCUNIT_AMMO, c.ammo);
        if (!IsMan(Cls()))
            setSlider(IDC_ARCUNIT_FUEL, c.fuel);
        setSlider(IDC_ARCUNIT_PRESENCE, c.presence);
        setText(IDC_ARCUNIT_PRESENCE_COND, c.presenceCond);
        setText(kIdcDesc, c.description);
        SetInitText(c.init);
        Toast(L("STR_OP_UW_PASTED"));
    }

    // ---------------------------------------------------------------- footer
    void DrawFooter(float x, float y, float w)
    {
        const float s = _s;
        Rect(x, y, w, 1, CBorder(0.2f));
        Text(FMono, 12 * s, x + 24 * s, y + 20 * s, CSand(0.6f),
             Fit(FMono, 12 * s, L("STR_OP_UW_HOTKEYS"), w - 760 * s));
        const float by = y + 12 * s, bh = 36 * s;
        Button(x + w - 24 * s - 140 * s, by, 140 * s, bh, L("STR_OP_UW_OK"), true, true, [this]() { Ok(); });
        Button(x + w - 24 * s - 290 * s, by, 140 * s, bh, L("STR_OP_UW_CANCEL"), false, true,
               [this]() { _d->Exit(IDC_CANCEL); });
        Button(x + w - 24 * s - 450 * s, by, 150 * s, bh, L("STR_OP_UW_PASTE"), false, g_clip.valid,
               [this]() { PasteUnit(); });
        Button(x + w - 24 * s - 610 * s, by, 150 * s, bh, L("STR_OP_UW_COPY"), false, true, [this]() { CopyUnit(); });
    }
    void Ok()
    {
        SaveLines();
        _d->Exit(IDC_OK);
    }

    // ---------------------------------------------------------------- the init: lines <-> the stock edit
    void LoadLines()
    {
        if (_ed)
            return;
        const std::string t = InitText();
        _lines.clear();
        std::string cur;
        bool str = false;
        for (char c : t)
        {
            cur += c;
            if (c == '"')
                str = !str;
            if (c == ';' && !str)
            {
                const size_t b = cur.find_first_not_of(' ');
                _lines.push_back(b == std::string::npos ? std::string() : cur.substr(b));
                cur.clear();
            }
        }
        const size_t b = cur.find_first_not_of(' ');
        if (b != std::string::npos)
            _lines.push_back(cur.substr(b));
        if (_lines.empty())
            _lines.push_back("");
    }
    std::string Joined() const
    {
        std::string out;
        for (const std::string& l : _lines)
        {
            if (l.empty())
                continue;
            if (!out.empty())
                out += " ";
            out += l;
        }
        return out;
    }
    void SaveLines()
    {
        if (!_ed)
            return;
        SetInitText(Joined());
    }
    void OpenEditor()
    {
        LoadLines();
        _ed = true;
        _cl = (int)_lines.size() - 1;
        _cc = (int)_lines[_cl].size();
        _pop.open = false;
        _searchFocus = false;
        _caretAt = Glob.uiTime;
        Commands();
    }
    void CloseEditor()
    {
        SaveLines();
        _ed = false;
        _compl = false;
        _queryFocus = false;
    }

    // ---------------------------------------------------------------- code drawing
    //! one line, coloured: strings, numbers, commands, this / _locals
    void DrawCodeLine(float x, float y, float maxW, const std::string& line, float size, int caret = -1)
    {
        const auto& set = CommandSet();
        float cx = x;
        size_t i = 0;
        auto piece = [&](const std::string& t, PackedColor c)
        {
            if (cx > x + maxW)
                return;
            Text(FMono, size, cx, y, c, t.c_str(), -1, false);
            cx += TextW(FMono, size, t.c_str());
        };
        while (i < line.size())
        {
            const char c = line[i];
            size_t j = i + 1;
            if (c == '"')
            {
                while (j < line.size() && line[j] != '"')
                    j++;
                j = std::min(line.size(), j + 1);
                piece(line.substr(i, j - i), CAmber());
            }
            else if (isdigit((unsigned char)c))
            {
                while (j < line.size() && (isdigit((unsigned char)line[j]) || line[j] == '.'))
                    j++;
                piece(line.substr(i, j - i), CBlue());
            }
            else if (isalpha((unsigned char)c) || c == '_')
            {
                while (j < line.size() && (isalnum((unsigned char)line[j]) || line[j] == '_'))
                    j++;
                const std::string word = line.substr(i, j - i);
                const std::string lo = Low(word.c_str());
                PackedColor col = CInk();
                if (lo == "this" || word[0] == '_')
                    col = CGreen();
                else if (set.count(lo))
                    col = COrange();
                piece(word, col);
            }
            else
                piece(line.substr(i, 1), CSand(0.8f));
            i = j;
        }
        if (caret >= 0 && fmodf(Glob.uiTime - _caretAt, 1.0f) < 0.6f)
        {
            const float px = x + TextW(FMono, size, line.substr(0, std::min((size_t)caret, line.size())).c_str());
            Rect(px, y, 2 * _s, size * 1.15f, COrange());
        }
    }
    void Check()
    {
        const std::string text = Joined();
        if (text == _checked)
            return;
        _checked = text;
        GameState* gs = GWorld ? GWorld->GetGameState() : nullptr;
        _syntaxOk = !gs || text.empty() || gs->CheckExecute(text.c_str());
        _syntaxErr.clear();
        _errLine = -1;
        if (!_syntaxOk)
        {
            _syntaxErr = (const char*)gs->GetLastErrorText();
            int pos = gs->GetLastErrorPos();
            for (size_t l = 0, off = 0; l < _lines.size(); l++)
            {
                if (_lines[l].empty())
                    continue;
                if (pos <= (int)(off + _lines[l].size()))
                {
                    _errLine = (int)l;
                    break;
                }
                off += _lines[l].size() + 1;
            }
        }
    }
    std::string WordBeforeCaret() const
    {
        const std::string& l = _lines[_cl];
        int b = std::min(_cc, (int)l.size());
        while (b > 0 && (isalnum((unsigned char)l[b - 1]) || l[b - 1] == '_'))
            b--;
        return l.substr(b, _cc - b);
    }
    void UpdateResults()
    {
        if (_query == _resultsFor)
            return;
        _resultsFor = _query;
        _results.clear();
        const std::string q = Low(_query.c_str());
        const auto& cmds = Commands();
        // the name's start first, then anywhere in it; then the help's words
        for (int pass = 0; pass < 3; pass++)
            for (int i = 0; i < (int)cmds.size(); i++)
            {
                const size_t at = cmds[i].lower.find(q);
                const bool hit = pass == 0   ? at == 0
                                 : pass == 1 ? (at != std::string::npos && at > 0)
                                             : (!q.empty() && at == std::string::npos &&
                                                Low(cmds[i].doc.c_str()).find(q) != std::string::npos);
                if (hit)
                    _results.push_back(i);
            }
        _cmdSel = 0;
        _cmdScroll = 0;
    }
    void Insert(const std::string& text)
    {
        for (char c : text)
        {
            if (c == '\n')
            {
                std::string rest = _lines[_cl].substr(_cc);
                _lines[_cl].resize(_cc);
                _lines.insert(_lines.begin() + _cl + 1, rest);
                _cl++;
                _cc = 0;
            }
            else if (c != '\r')
            {
                _lines[_cl].insert(_lines[_cl].begin() + _cc, c);
                _cc++;
            }
        }
        _caretAt = Glob.uiTime;
    }

    // ---------------------------------------------------------------- the init editor
    void DrawEditor(float x, float y, float w, float h)
    {
        const float s = _s;
        Rect(x, y, w, h, Col(11, 13, 10, 0.99f));
        Outline(x, y, w, h, CBorder(0.35f));
        Rect(x, y, 6 * s, 80 * s, COrange());
        Text(FCond, 28 * s, x + 24 * s, y + 10 * s, CInk(), Fit(FCond, 28 * s, L("STR_OP_UW_E_TITLE"), w * 0.5f));
        char sub[256];
        CEdit* name = Edit(IDC_ARCUNIT_TEXT);
        snprintf(sub, sizeof(sub), (const char*)L("STR_OP_UW_E_SUB"),
                 name && name->GetText().GetLength() > 0 ? (const char*)name->GetText() : (const char*)UnitNameNow());
        Text(FMono, 13 * s, x + 24 * s, y + 50 * s, CSand(0.8f), Fit(FMono, 13 * s, sub, w * 0.55f));
        Check();
        char st[300];
        if (_syntaxOk)
            snprintf(st, sizeof(st), "%s", (const char*)L("STR_OP_UW_E_OK"));
        else
            snprintf(st, sizeof(st), (const char*)L("STR_OP_UW_E_ERR"), _syntaxErr.c_str());
        Text(FBody, 14 * s, x + w - 260 * s, y + 18 * s, _syntaxOk ? CGreen() : CRed(),
             Fit(FBody, 14 * s, st, w * 0.4f), 1);
        Button(x + w - 240 * s, y + 14 * s, 216 * s, 32 * s, L("STR_OP_UW_COLLAPSE"), false, true,
               [this]() { CloseEditor(); });
        Rect(x, y + 80 * s, w, 1, CBorder(0.2f));
        // code
        const float side = 440 * s;
        const float cx = x + 16 * s, cy = y + 96 * s, cw = w - side - 40 * s, ch = h - 96 * s - 70 * s;
        Rect(cx, cy, cw, ch, Col(0, 0, 0, 0.55f));
        Outline(cx, cy, cw, ch, _queryFocus ? CBorder(0.3f) : COrange(0.6f));
        const float lh = 24 * s, fs = 15 * s;
        const int rows = std::max(1, (int)((ch - 16 * s) / lh));
        if (_cl < _edTop)
            _edTop = _cl;
        if (_cl >= _edTop + rows)
            _edTop = _cl - rows + 1;
        for (int r = 0; r < rows; r++)
        {
            const int l = _edTop + r;
            if (l >= (int)_lines.size())
                break;
            const float ly = cy + 8 * s + r * lh;
            if (l == _errLine)
                Rect(cx + 1, ly - 2 * s, cw - 2, lh, CRed(0.15f));
            char no[8];
            snprintf(no, sizeof(no), "%d", l + 1);
            Text(FMono, 13 * s, cx + 40 * s, ly + 2 * s, CSand(0.4f), no, 1, false);
            DrawCodeLine(cx + 56 * s, ly, cw - 70 * s, _lines[l], fs, (!_queryFocus && l == _cl) ? _cc : -1);
            const int line = l;
            AddHit(cx, ly - 2 * s, cw, lh,
                   [this, line, cx, s, fs]()
                   {
                       _queryFocus = false;
                       _compl = false;
                       _cl = line;
                       // the column nearest the click
                       const std::string& t = _lines[line];
                       int best = (int)t.size();
                       for (int k = 0; k <= (int)t.size(); k++)
                           if (cx + 56 * s + TextW(FMono, fs, t.substr(0, k).c_str()) >= _mx)
                           {
                               best = k;
                               break;
                           }
                       _cc = best;
                       _caretAt = Glob.uiTime;
                   });
        }
        AddHit(cx, cy, cw, ch, [this]() { _queryFocus = false; });
        // completion
        if (_compl && !_complList.empty())
        {
            const float px = cx + 56 * s + TextW(FMono, fs, _lines[_cl].substr(0, _cc).c_str());
            const float py = cy + 8 * s + (_cl - _edTop + 1) * lh;
            const int n = std::min((int)_complList.size(), 8);
            Rect(px, py, 360 * s, n * 26 * s, Col(14, 16, 12, 0.98f));
            Outline(px, py, 360 * s, n * 26 * s, COrange(0.7f));
            for (int i = 0; i < n; i++)
            {
                const Cmd& c = Commands()[_complList[i]];
                if (i == _complSel)
                    Rect(px + 1, py + i * 26 * s, 358 * s, 26 * s, COrange(0.25f));
                Text(FMono, 13 * s, px + 8 * s, py + i * 26 * s + 5 * s, COrange(), c.name.c_str(), -1, false);
                Text(FMono, 11 * s, px + 352 * s, py + i * 26 * s + 7 * s, CSand(0.5f),
                     Fit(FMono, 11 * s, c.syntax.c_str(), 180 * s), 1, false);
            }
        }
        // side: search, help, snippets
        const float sx = x + w - side - 12 * s, sw = side - 8 * s;
        float sy = cy;
        const bool qh = Over(sx, sy, sw, 34 * s);
        Rect(sx, sy, sw, 34 * s, Col(0, 0, 0, 0.5f));
        Outline(sx, sy, sw, 34 * s, _queryFocus ? COrange() : CBorder(qh ? 0.6f : 0.35f));
        const std::string shown =
            _query.empty() && !_queryFocus ? std::string((const char*)L("STR_OP_UW_E_SEARCH")) : _query;
        Text(FMono, 14 * s, sx + 10 * s, sy + 8 * s, _query.empty() ? CSand(0.45f) : CInk(), shown.c_str(), -1, false);
        if (_queryFocus && fmodf(Glob.uiTime - _caretAt, 1.0f) < 0.6f)
            Rect(sx + 10 * s + TextW(FMono, 14 * s, _query.c_str()), sy + 7 * s, 2 * s, 20 * s, COrange());
        AddHit(sx, sy, sw, 34 * s,
               [this]()
               {
                   _queryFocus = true;
                   _compl = false;
               });
        sy += 40 * s;
        UpdateResults();
        const int nRes = 9;
        _cmdScroll = std::clamp(_cmdScroll, 0, std::max(0, (int)_results.size() - nRes));
        for (int r = 0; r < nRes; r++)
        {
            const int k = r + _cmdScroll;
            if (k >= (int)_results.size())
                break;
            const Cmd& c = Commands()[_results[k]];
            const float ry = sy + r * 28 * s;
            const bool sel = k == _cmdSel;
            const bool hv = Over(sx, ry, sw, 26 * s);
            Rect(sx, ry, sw, 26 * s, sel ? COrange(0.2f) : Col(255, 255, 255, hv ? 0.07f : 0.02f));
            Text(FMono, 13 * s, sx + 8 * s, ry + 5 * s, sel ? CInk() : COrange(0.9f), c.name.c_str(), -1, false);
            const std::string sh = !c.doc.empty() ? c.doc : c.syntax;
            Text(FBody, 12 * s, sx + 160 * s, ry + 5 * s, CSand(0.55f), Fit(FBody, 12 * s, sh.c_str(), sw - 168 * s),
                 -1, false);
            AddHit(sx, ry, sw, 26 * s, [this, k]() { _cmdSel = k; });
        }
        if (_results.empty() && !_query.empty())
        {
            char b[160];
            snprintf(b, sizeof(b), (const char*)L("STR_OP_UW_E_NOCMD"), _query.c_str());
            Text(FBody, 13 * s, sx + 8 * s, sy + 6 * s, CSand(0.5f), Fit(FBody, 13 * s, b, sw - 16 * s));
        }
        sy += nRes * 28 * s + 4 * s;
        Text(FMono, 11 * s, sx, sy, CSand(0.45f), L("STR_OP_UW_E_KEYS"));
        sy += 22 * s;
        // help
        Rect(sx, sy, sw, 1, CBorder(0.2f));
        Text(FBody, 15 * s, sx, sy + 6 * s, CSand(0.8f), L("STR_OP_UW_E_HELP"));
        sy += 30 * s;
        if (_cmdSel >= 0 && _cmdSel < (int)_results.size())
        {
            const Cmd& c = Commands()[_results[_cmdSel]];
            Text(FBody, 20 * s, sx, sy, COrange(), c.name.c_str());
            sy += 28 * s;
            if (!c.syntax.empty())
            {
                Text(FMono, 12 * s, sx, sy, CInk(0.85f), Fit(FMono, 12 * s, c.syntax.c_str(), sw));
                sy += 18 * s;
            }
            if (!c.doc.empty())
            {
                Wrap(FBody, 13 * s, sx, sy + 4 * s, sw, c.doc.c_str(), 4, CSand(0.85f), 18 * s);
                sy += 4 * 18 * s + 6 * s;
            }
            const std::string ex = !c.example.empty() ? c.example : c.name;
            Text(FMono, 11 * s, sx, sy + 4 * s, CSand(0.6f), L("STR_OP_UW_E_EXAMPLE"));
            Rect(sx, sy + 22 * s, sw, 28 * s, Col(0, 0, 0, 0.5f));
            DrawCodeLine(sx + 8 * s, sy + 27 * s, sw - 16 * s, ex, 13 * s);
            sy += 56 * s;
            Button(sx, sy, 200 * s, 30 * s, L("STR_OP_UW_E_INSERT"), false, true,
                   [this, ex]()
                   {
                       _queryFocus = false;
                       Insert(ex);
                   });
            sy += 40 * s;
        }
        // snippets
        Rect(sx, sy, sw, 1, CBorder(0.2f));
        Text(FBody, 15 * s, sx, sy + 6 * s, CSand(0.8f), L("STR_OP_UW_E_SNIPPETS"));
        sy += 30 * s;
        {
            const float bw = (sw - 8 * s) * 0.5f;
            int i = 0;
            for (const Snippet& sn : kSnippets)
            {
                if (sy >= y + h - 110 * s)
                    break;
                const std::string code = sn.code;
                const float bx = sx + (i % 2) * (bw + 8 * s);
                Button(bx, sy, bw, 30 * s, L(sn.titleKey), false, true,
                       [this, code]()
                       {
                           _queryFocus = false;
                           if (!_lines[_cl].empty())
                           {
                               _cc = (int)_lines[_cl].size();
                               Insert("\n");
                           }
                           Insert(code);
                       });
                if (i % 2 == 1)
                    sy += 36 * s;
                i++;
            }
        }
        // footer
        char foot[200];
        snprintf(foot, sizeof(foot), (const char*)L("STR_OP_UW_E_FOOT"), (int)Commands().size());
        Rect(x, y + h - 58 * s, w, 1, CBorder(0.2f));
        Text(FMono, 12 * s, x + 24 * s, y + h - 38 * s, CSand(0.6f), Fit(FMono, 12 * s, foot, w - 220 * s));
        Button(x + w - 164 * s, y + h - 48 * s, 140 * s, 36 * s, L("STR_OP_UW_E_DONE"), true, true,
               [this]() { CloseEditor(); });
    }

    bool EditorKey(unsigned k, bool ctrl)
    {
        if (k == SDLK_ESCAPE)
        {
            if (_compl)
                _compl = false;
            else if (_queryFocus)
                _queryFocus = false;
            else
                CloseEditor();
            return true;
        }
        if (_queryFocus)
        {
            if (k == SDLK_BACKSPACE && !_query.empty())
            {
                while (!_query.empty())
                {
                    const unsigned char c = (unsigned char)_query.back();
                    _query.pop_back();
                    if ((c & 0xC0) != 0x80)
                        break;
                }
            }
            else if (k == SDLK_DOWN)
                _cmdSel = std::min(_cmdSel + 1, (int)_results.size() - 1);
            else if (k == SDLK_UP)
                _cmdSel = std::max(_cmdSel - 1, 0);
            else if ((k == SDLK_TAB || k == SDLK_RETURN || k == SDLK_KP_ENTER) && _cmdSel < (int)_results.size())
            {
                const Cmd& c = Commands()[_results[_cmdSel]];
                _queryFocus = false;
                Insert(c.example.empty() ? c.name + " " : c.example);
            }
            else if (k == SDLK_RETURN || k == SDLK_KP_ENTER)
            {
                _queryFocus = false;
                Insert(_query);
            }
            if (_cmdSel < _cmdScroll)
                _cmdScroll = _cmdSel;
            if (_cmdSel >= _cmdScroll + 9)
                _cmdScroll = _cmdSel - 8;
            return true;
        }
        if (_compl)
        {
            if (k == SDLK_DOWN)
            {
                _complSel = std::min(_complSel + 1, std::min((int)_complList.size(), 8) - 1);
                return true;
            }
            if (k == SDLK_UP)
            {
                _complSel = std::max(_complSel - 1, 0);
                return true;
            }
            if (k == SDLK_TAB || k == SDLK_RETURN || k == SDLK_KP_ENTER)
            {
                if (_complSel < (int)_complList.size())
                {
                    const std::string w = WordBeforeCaret();
                    const std::string& n = Commands()[_complList[_complSel]].name;
                    _lines[_cl].erase(_cc - (int)w.size(), w.size());
                    _cc -= (int)w.size();
                    Insert(n + " ");
                }
                _compl = false;
                return true;
            }
        }
        if (ctrl && k == SDLK_SPACE)
        {
            OpenCompletion();
            return true;
        }
        if (ctrl && k == SDLK_V)
        {
            if (char* t = SDL_GetClipboardText())
            {
                Insert(t);
                SDL_free(t);
            }
            return true;
        }
        if (ctrl && k == SDLK_F)
        {
            _queryFocus = true;
            return true;
        }
        std::string& l = _lines[_cl];
        switch (k)
        {
            case SDLK_RETURN:
            case SDLK_KP_ENTER:
                Insert("\n");
                break;
            case SDLK_BACKSPACE:
                if (_cc > 0)
                {
                    int b = _cc - 1;
                    while (b > 0 && ((unsigned char)l[b] & 0xC0) == 0x80)
                        b--;
                    l.erase(b, _cc - b);
                    _cc = b;
                }
                else if (_cl > 0)
                {
                    _cc = (int)_lines[_cl - 1].size();
                    _lines[_cl - 1] += l;
                    _lines.erase(_lines.begin() + _cl);
                    _cl--;
                }
                break;
            case SDLK_DELETE:
                if (_cc < (int)l.size())
                {
                    int e = _cc + 1;
                    while (e < (int)l.size() && ((unsigned char)l[e] & 0xC0) == 0x80)
                        e++;
                    l.erase(_cc, e - _cc);
                }
                else if (_cl + 1 < (int)_lines.size())
                {
                    l += _lines[_cl + 1];
                    _lines.erase(_lines.begin() + _cl + 1);
                }
                break;
            case SDLK_LEFT:
                if (_cc > 0)
                {
                    _cc--;
                    while (_cc > 0 && ((unsigned char)l[_cc] & 0xC0) == 0x80)
                        _cc--;
                }
                else if (_cl > 0)
                    _cc = (int)_lines[--_cl].size();
                break;
            case SDLK_RIGHT:
                if (_cc < (int)l.size())
                {
                    _cc++;
                    while (_cc < (int)l.size() && ((unsigned char)l[_cc] & 0xC0) == 0x80)
                        _cc++;
                }
                else if (_cl + 1 < (int)_lines.size())
                {
                    _cl++;
                    _cc = 0;
                }
                break;
            case SDLK_UP:
                if (_cl > 0)
                    _cl--;
                _cc = std::min(_cc, (int)_lines[_cl].size());
                break;
            case SDLK_DOWN:
                if (_cl + 1 < (int)_lines.size())
                    _cl++;
                _cc = std::min(_cc, (int)_lines[_cl].size());
                break;
            case SDLK_HOME:
                _cc = 0;
                break;
            case SDLK_END:
                _cc = (int)l.size();
                break;
            case SDLK_TAB:
                Insert("  ");
                break;
            default:
                return k < 0x40000000; // printable keys come again as chars
        }
        _caretAt = Glob.uiTime;
        if (_compl)
            OpenCompletion(false);
        return true;
    }
    void OpenCompletion(bool force = true)
    {
        const std::string w = Low(WordBeforeCaret().c_str());
        _complList.clear();
        _complSel = 0;
        if (w.empty() && !force)
        {
            _compl = false;
            return;
        }
        const auto& cmds = Commands();
        for (int i = 0; i < (int)cmds.size() && _complList.size() < 8; i++)
            if (cmds[i].lower.compare(0, w.size(), w) == 0)
                _complList.push_back(i);
        _compl = !_complList.empty();
    }

    // ---------------------------------------------------------------- frame
    void HideStock()
    {
        auto keep = [&](Control* c)
        {
            if (c == this)
                return true;
            if (_ed)
                return false;
            for (const Placed& p : _placed)
                if (c->IDC() == p.idc)
                    return true;
            return false;
        };
        RefArray<Control>& fg = ContainerPeek::Foreground(_d);
        for (int i = 0; i < fg.Size(); i++)
            if (Control* c = fg[i])
                c->ShowCtrl(keep(c));
        RefArray<Control>& bg = ContainerPeek::Background(_d);
        for (int i = 0; i < bg.Size(); i++)
            if (Control* c = bg[i])
                c->ShowCtrl(keep(c));
        if (_ed)
            return;
        for (const Placed& p : _placed)
            if (Control* e = dynamic_cast<Control*>(_d->GetCtrl(p.idc)))
            {
                const float x = UiX(p.x), y = UiY(p.y), w = p.w / _W * _sx, h = p.h / _H * _sy;
                if (fabsf(e->X() - x) > 1e-4f || fabsf(e->Y() - y) > 1e-4f || fabsf(e->W() - w) > 1e-4f ||
                    fabsf(e->H() - h) > 1e-4f)
                    e->SetPos(x, y, w, h);
            }
    }

    void OnDraw(float alpha) override
    {
        if (!GEngine)
            return;
        TakeSpace();
        if (_type < 0)
            _type = TypeOfVehicleClass(Cls());
        // a stock field that takes the focus ends the search box's
        const int fi = EditFocused() ? _d->GetFocusedIdc() : 0;
        if (fi != _focusSeen)
        {
            if (fi)
                _searchFocus = false;
            _focusSeen = fi;
        }
        {
            EditorTheme::FullScreenUi full;
            BeginFrame();
            _mx = EditorTheme::CursorX() * _W;
            _my = EditorTheme::CursorY() * _H;
            _hits.clear();
            _holes.clear();
            _placed.clear();
            const float s = _s;
            const float k = Ease((Glob.uiTime - _openAt) / 0.28f);
            Rect(0, 0, _W, _H, Col(6, 8, 6, 0.92f * k));
            const float ww = std::min(1720 * s, _W - 40 * s), wh = _H - 104 * s;
            const float wx = 0.5f * (_W - ww), wy = 92 * s + 14 * s * (1 - k);
            Rect(wx, wy, ww, wh, Col(11, 13, 10, 0.97f * k + 0.03f));
            Outline(wx, wy, ww, wh, CBorder(0.35f));
            if (_ed)
            {
                DrawEditor(wx, wy, ww, wh);
            }
            else
            {
                DrawHeader(wx, wy, ww);
                const float top = wy + 104 * s, bottom = wy + wh - 62 * s, ch = bottom - top;
                const float lw = 300 * s, rw = 640 * s;
                const float cw = ww - lw - rw - 4 * 24 * s;
                DrawLeft(wx + 24 * s, top, lw, ch);
                const float cx = wx + 24 * s + lw + 24 * s;
                if (IsMan(Cls()))
                    DrawSoldier(cx, top, cw, ch);
                else
                    DrawVehicle(cx, top, cw, ch);
                DrawRight(cx + cw + 24 * s, top, rw, ch);
                DrawFooter(wx, wy + wh - 60 * s, ww);
            }
            DrawPopup();
            if (Glob.uiTime - _toastAt < 2.5f)
            {
                const float a = std::min(1.0f, 2.5f - (Glob.uiTime - _toastAt));
                const float tw = TextW(FBody, 16 * s, _toast.c_str()) + 40 * s;
                Rect(0.5f * (_W - tw), wy + wh - 120 * s, tw, 40 * s, COrange(0.9f * a));
                TextMid(FBody, 16 * s, 0.5f * _W, wy + wh - 100 * s, Col(20, 14, 6, a), _toast.c_str(), 0, false);
            }
        }
        HideStock();
        // the stock text fields go over the window's panels
        if (!_ed)
            for (const Placed& p : _placed)
                if (IControl* e = _d->GetCtrl(p.idc); e && e->IsVisible())
                    e->OnDraw(alpha);
    }

    // ---------------------------------------------------------------- input
    bool IsInside(float x, float y) override
    {
        if (_ed || _pop.open)
            return true;
        const float px = PxX(x), py = PxY(y);
        for (const auto& h : _holes)
            if (px >= h[0] && px <= h[0] + h[2] && py >= h[1] && py <= h[1] + h[3])
                return false;
        return true;
    }
    void OnLButtonDown(float x, float y) override
    {
        _mx = PxX(x);
        _my = PxY(y);
        if (_pop.open)
        {
            const int rows = std::min((int)_pop.labels.size(), 14);
            if (_mx >= _pop.x && _mx <= _pop.x + _pop.w && _my >= _pop.y && _my < _pop.y + rows * _pop.rowH)
            {
                const int i = _pop.scroll + (int)((_my - _pop.y) / _pop.rowH);
                _pop.open = false;
                if (i >= 0 && i < (int)_pop.labels.size() && _pop.pick)
                {
                    EditorTheme::PlayClick();
                    _pop.pick(i);
                }
                return;
            }
            _pop.open = false;
            return;
        }
        _searchFocus = false;
        for (int i = (int)_hits.size() - 1; i >= 0; i--)
        {
            const Hit& h = _hits[i];
            if (_mx >= h.x && _mx < h.x + h.w && _my >= h.y && _my < h.y + h.h)
            {
                EditorTheme::PlayClick();
                auto fn = h.fn;
                fn();
                return;
            }
        }
    }
    void OnMouseMove(float x, float y, bool active) override
    {
        _mx = PxX(x);
        _my = PxY(y);
        if (_drag)
            _drag(std::clamp((_mx - _dragX) / std::max(1.0f, _dragW), 0.0f, 1.0f));
    }
    void OnMouseHold(float x, float y, bool active) override { OnMouseMove(x, y, active); }
    void OnLButtonUp(float x, float y) override { _drag = nullptr; }
    void OnMouseZChanged(float dz) override
    {
        if (fabsf(dz) < 1e-4f) // (comes every frame with 0)
            return;
        const int step = dz > 0 ? -1 : 1;
        if (_pop.open)
        {
            const int rows = std::min((int)_pop.labels.size(), 14);
            _pop.scroll = std::clamp(_pop.scroll + step, 0, std::max(0, (int)_pop.labels.size() - rows));
            return;
        }
        if (_ed)
        {
            if (_mx > _W * 0.6f)
                _cmdScroll = std::max(0, _cmdScroll + step);
            else
                _edTop = std::clamp(_edTop + step, 0, std::max(0, (int)_lines.size() - 1));
            return;
        }
        if (_mx >= _listX && _mx <= _listX + _listW && _my >= _listY && _my <= _listY + _listH)
            _listScroll = std::clamp(_listScroll + step, 0, std::max(0, (int)_shown.size() - _listRows));
    }

    bool Ctrl()
    {
        auto& input = InputSubsystem::Instance();
        return input.IsKeyDown(SDL_SCANCODE_LCTRL) || input.IsKeyDown(SDL_SCANCODE_RCTRL) || _ctrlHeld;
    }
    bool EditFocused() { return dynamic_cast<CEdit*>(_d->GetFocused()) != nullptr; }
    bool Key(unsigned k)
    {
        if (k == SDLK_LCTRL || k == SDLK_RCTRL)
        {
            _ctrlHeld = true;
            return false;
        }
        const bool ctrl = Ctrl();
        if (ctrl && k == SDLK_E)
        {
            if (_ed)
                CloseEditor();
            else
                OpenEditor();
            return true;
        }
        if (_ed)
            return EditorKey(k, ctrl);
        if (_pop.open)
        {
            if (k == SDLK_ESCAPE)
                _pop.open = false;
            else if (k == SDLK_DOWN)
                _pop.cur = std::min(_pop.cur + 1, (int)_pop.labels.size() - 1);
            else if (k == SDLK_UP)
                _pop.cur = std::max(_pop.cur - 1, 0);
            else if (k == SDLK_RETURN || k == SDLK_KP_ENTER)
            {
                _pop.open = false;
                if (_pop.cur >= 0 && _pop.pick)
                    _pop.pick(_pop.cur);
            }
            return true;
        }
        if (_searchFocus)
        {
            if (k == SDLK_ESCAPE)
            {
                if (_search.empty())
                    _searchFocus = false;
                else
                    _search.clear();
                return true;
            }
            if (k == SDLK_RETURN || k == SDLK_KP_ENTER)
            {
                _searchFocus = false;
                return true;
            }
            if (k == SDLK_BACKSPACE)
            {
                while (!_search.empty())
                {
                    const unsigned char c = (unsigned char)_search.back();
                    _search.pop_back();
                    if ((c & 0xC0) != 0x80)
                        break;
                }
                _caretAt = Glob.uiTime;
                return true;
            }
            if (k == SDLK_TAB)
                _searchFocus = false;
            else if (k < 0x40000000 && !ctrl)
                return true; // printable keys come again as chars
        }
        if (ctrl && k == SDLK_F)
        {
            _searchFocus = true;
            _caretAt = Glob.uiTime;
            return true;
        }
        if (k == SDLK_ESCAPE)
        {
            _d->Exit(IDC_CANCEL);
            return true;
        }
        if (k == SDLK_RETURN || k == SDLK_KP_ENTER)
        {
            Ok();
            return true;
        }
        if (k == SDLK_TAB)
        {
            // the text fields in turn
            const int order[] = {IDC_ARCUNIT_TEXT, kIdcDesc, IDC_ARCUNIT_AZIMUT, IDC_ARCUNIT_PLACE,
                                 IDC_ARCUNIT_PRESENCE_COND};
            const int cur = _d->GetFocusedIdc();
            int next = 0;
            for (int i = 0; i < 5; i++)
                if (order[i] == cur)
                    next = (i + 1) % 5;
            _d->FocusCtrl(order[next]);
            return true;
        }
        if (ctrl && !EditFocused())
        {
            if (k == SDLK_C)
            {
                CopyUnit();
                return true;
            }
            if (k == SDLK_V && g_clip.valid)
            {
                PasteUnit();
                return true;
            }
        }
        return false;
    }
    bool KeyUp(unsigned k)
    {
        if (k == SDLK_LCTRL || k == SDLK_RCTRL)
            _ctrlHeld = false;
        return false;
    }
    bool Char(unsigned c)
    {
        if (!_ed && !_searchFocus)
            return false;
        if (c < 32 || c == 127)
            return true;
        if (Ctrl())
            return true;
        char b[5] = {0};
        if (c < 0x80)
            b[0] = (char)c;
        else if (c < 0x800)
        {
            b[0] = (char)(0xC0 | (c >> 6));
            b[1] = (char)(0x80 | (c & 0x3F));
        }
        else
        {
            b[0] = (char)(0xE0 | (c >> 12));
            b[1] = (char)(0x80 | ((c >> 6) & 0x3F));
            b[2] = (char)(0x80 | (c & 0x3F));
        }
        if (!_ed)
        {
            if (_search.size() < 60)
                _search += b;
            _caretAt = Glob.uiTime;
            return true;
        }
        if (_queryFocus)
        {
            if (_query.size() < 60)
                _query += b;
        }
        else
        {
            Insert(b);
            if (_compl || isalpha((unsigned char)b[0]))
                OpenCompletion(false);
            if (!isalnum((unsigned char)b[0]) && b[0] != '_')
                _compl = false;
        }
        return true;
    }
};
} // namespace

namespace UnitWindow
{
bool Enabled()
{
    // only with the Extended editor style; Classic (the default) keeps the stock dialog (EditorStyle.hpp)
    return EditorStyle::Extended();
}
Control* Create(DisplayArcadeUnit* display)
{
    return new CUnitWindow(display);
}
bool OnKeyDown(Control* window, unsigned nChar)
{
    auto* w = dynamic_cast<CUnitWindow*>(window);
    return w && w->Key(nChar);
}
bool OnKeyUp(Control* window, unsigned nChar)
{
    auto* w = dynamic_cast<CUnitWindow*>(window);
    return w && w->KeyUp(nChar);
}
bool OnChar(Control* window, unsigned nChar)
{
    auto* w = dynamic_cast<CUnitWindow*>(window);
    return w && w->Char(nChar);
}
} // namespace UnitWindow
} // namespace Poseidon
