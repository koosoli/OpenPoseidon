// The mission editor screen - see EditorScreen.hpp.
//
// Ported from the VBS1 Remastered fork (GPL-3.0-or-later, as this project): Game/Vbs1/EditorUi.cpp.
// Changes: the fork's PAA icons are vector drawings (EditorIcons), list rows show tactical symbols
// instead of silhouettes, its roles (CfgVBS1RRoles) and strikes are left out, its texts are built in
// (EditorStrings), and undo / templates / the check go through our EditorOps. See THIRD_PARTY_NOTICES.md.
#include <Poseidon/UI/Editor/EditorScreen.hpp>
#include <Poseidon/UI/Editor/EditorStyle.hpp>
#include <Poseidon/UI/Editor/EditorIcons.hpp>
#include <Poseidon/UI/Editor/EditorStrings.hpp>
#include <Poseidon/UI/Editor/EditorTheme.hpp>
#include <Poseidon/UI/Map/EditorOps.hpp>
#include <Poseidon/UI/Map/TacticalSymbols.hpp>

#include <Poseidon/Core/Global.hpp>
#include <Poseidon/Core/resincl.hpp>
#include <Poseidon/Foundation/Common/FltOpts.hpp>
#include <Poseidon/Foundation/Framework/Log.hpp>
#include <Poseidon/Graphics/Core/Engine.hpp>
#include <Poseidon/Graphics/Rendering/Draw/Font.hpp>
#include <Poseidon/IO/Filesystem/Utf8Paths.hpp>
#include <Poseidon/IO/ParamFileExt.hpp>
#include <Poseidon/Graphics/Textures/TextureBank.hpp>
#include <Poseidon/Input/InputSubsystem.hpp>
#include <Poseidon/UI/Controls/UIControls.hpp>
#include <Poseidon/UI/Controls/UIControlsWidgets.hpp>
#include <Poseidon/UI/Locale/Stringtable/Stringtable.hpp>
#include <Poseidon/UI/Map/UIMap.hpp>
#include <Poseidon/UI/Map/UIMapCommon.hpp>
#include <Poseidon/World/Scene/Scene.hpp>
#include <Poseidon/World/Terrain/Landscape.hpp>

#include <SDL3/SDL_keycode.h>
#include <SDL3/SDL_scancode.h>
#include <SDL3/SDL_timer.h>

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <map>
#include <set>
#include <string>
#include <vector>

#ifdef _WIN32
#include <Poseidon/Foundation/Common/Win.h>
#include <shellapi.h>
#endif

namespace Poseidon
{
RString GetUserDirectory();
ArcadeTemplate& GetGClipboard();
extern Vector3 GClipboardPos;
} // namespace Poseidon

namespace Poseidon::EditorScreen
{
namespace
{
namespace Theme = EditorTheme;
using Theme::Ink;
using Theme::Orange;
using Theme::Rgba;
using Theme::Sand;
namespace Ops = EditorOps;

// the tactical symbols, drawn over the whole window (the fork's Vbs1Map helpers)
namespace Sym
{
using TacticalSymbols::Affil;
using TacticalSymbols::Classify;
using TacticalSymbols::Echelon;
using TacticalSymbols::EchelonFor;
using TacticalSymbols::Role;
using TacticalSymbols::SideColor;
using TacticalSymbols::Style;
Rect2DPixel Screen()
{
    return Rect2DPixel(0, 0, (float)GLOB_ENGINE->Width2D(), (float)GLOB_ENGINE->Height2D());
}
float Draw(float cx, float cy, float h, Affil a, Role r, const Style& st, const Rect2DPixel* clip = nullptr)
{
    return TacticalSymbols::Draw(cx, cy, h, a, r, st, clip ? *clip : Screen());
}
void FillQuad(const float* x, const float* y, PackedColor c)
{
    Theme::FillConvex(x, y, 4, c);
}
void DashedLine(float x0, float y0, float x1, float y1, float w, float dash, float gap, PackedColor c)
{
    Theme::DashedLine(x0, y0, x1, y1, w, dash, gap, c);
}
} // namespace Sym

// ------------------------------------------------------------------ text
std::string Loc(const char* key)
{
    return EditorStrings::Get(key);
}
std::string Fmt(const char* key, ...)
{
    char buf[512];
    va_list ap;
    va_start(ap, key);
    vsnprintf(buf, sizeof(buf), Loc(key).c_str(), ap);
    va_end(ap);
    return buf;
}
std::string LowerUtf8(const std::string& s)
{
    // ASCII and Cyrillic А-Я / Ё
    std::string r;
    r.reserve(s.size());
    for (size_t i = 0; i < s.size(); i++)
    {
        unsigned char c = (unsigned char)s[i];
        if (c < 0x80)
        {
            r += (char)tolower(c);
            continue;
        }
        if ((c == 0xD0) && i + 1 < s.size())
        {
            unsigned char d = (unsigned char)s[i + 1];
            if (d >= 0x90 && d <= 0x9F) // А-П -> а-п
            {
                r += (char)0xD0, r += (char)(d + 0x20), i++;
                continue;
            }
            if (d >= 0xA0 && d <= 0xAF) // Р-Я -> р-я
            {
                r += (char)0xD1, r += (char)(d - 0x20), i++;
                continue;
            }
            if (d == 0x81) // Ё
            {
                r += (char)0xD1, r += (char)0x91, i++;
                continue;
            }
        }
        r += (char)c;
    }
    return r;
}
void AppendUtf8(std::string& s, unsigned cp)
{
    if (cp < 0x80)
        s += (char)cp;
    else if (cp < 0x800)
        s += (char)(0xC0 | (cp >> 6)), s += (char)(0x80 | (cp & 0x3F));
    else if (cp < 0x10000)
        s += (char)(0xE0 | (cp >> 12)), s += (char)(0x80 | ((cp >> 6) & 0x3F)), s += (char)(0x80 | (cp & 0x3F));
}
void PopUtf8(std::string& s)
{
    while (!s.empty() && (((unsigned char)s.back()) & 0xC0) == 0x80)
        s.pop_back();
    if (!s.empty())
        s.pop_back();
}
std::string NowHM()
{
    std::time_t now = std::time(nullptr);
    std::tm tmv{};
#ifdef _WIN32
    localtime_s(&tmv, &now);
#else
    localtime_r(&now, &tmv);
#endif
    char buf[16];
    strftime(buf, sizeof(buf), "%H:%M", &tmv);
    return buf;
}
std::string CfgName(const char* cls)
{
    const ParamEntry* cfg = Pars.FindEntry("CfgVehicles");
    const ParamEntry* e = cfg ? cfg->FindEntry(cls) : nullptr;
    if (e)
        if (const ParamEntry* d = e->FindEntry("displayName"))
        {
            RString s = *d;
            if (s.GetLength() > 0)
                return (const char*)s;
        }
    return cls ? cls : "";
}

// ------------------------------------------------------------------ frame
struct Rect
{
    float x = 0, y = 0, w = 0, h = 0;
    bool In(float px, float py) const { return px >= x && px <= x + w && py >= y && py <= y + h; }
};
struct Frame
{
    float W = 1, H = 1, ux = 0.5625f, alpha = 1;
    float mx = 0, my = 0;
    bool down = false, click = false, clickUsed = false, interactive = true, rclick = false;
    float wheel = 0;
    bool popupLayer = false; // drawing the popups: they own the click
    bool popupOwnsClick = false;
} F;

Font* Body()
{
    return Theme::BodyFont();
}
Font* Title()
{
    // VBS1R editor: the condensed title face is unreadable at these sizes - headings
    // use the body face (as the menu's cards do)
    return Theme::BodyFont();
}
void Text(float size, float x, float y, PackedColor c, const std::string& t, Font* f = nullptr)
{
    Theme::Text(f ? f : Body(), size, x, y, c, t.c_str());
}
float TextW(float size, const std::string& t, Font* f = nullptr)
{
    return Theme::TextW(f ? f : Body(), size, t.c_str());
}
std::string Fit(float size, const std::string& t, float maxW, Font* f = nullptr)
{
    if (TextW(size, t, f) <= maxW)
        return t;
    std::string s = t;
    while (!s.empty() && TextW(size, s + "…", f) > maxW)
        PopUtf8(s);
    return s + "…";
}
// word-wrapped text; returns the height it took
float Wrap(float size, float x, float y, float maxW, PackedColor c, const std::string& t, int maxLines = 3)
{
    std::vector<std::string> lines;
    std::string cur;
    size_t i = 0;
    while (i <= t.size())
    {
        size_t j = t.find(' ', i);
        if (j == std::string::npos)
            j = t.size();
        const std::string word = t.substr(i, j - i);
        const std::string next = cur.empty() ? word : cur + " " + word;
        if (!cur.empty() && TextW(size, next) > maxW)
        {
            lines.push_back(cur);
            cur = word;
        }
        else
            cur = next;
        i = j + 1;
    }
    if (!cur.empty())
        lines.push_back(cur);
    const float lh = size * 1.25f;
    int n = 0;
    for (size_t k = 0; k < lines.size() && n < maxLines; k++, n++)
    {
        std::string l = lines[k];
        if (n == maxLines - 1 && k + 1 < lines.size())
            l = Fit(size, l + " " + lines[k + 1], maxW);
        Text(size, x, y + n * lh, c, l);
    }
    return n * lh;
}
void Fill(const Rect& r, PackedColor c)
{
    Theme::Fill(r.x, r.y, r.w, r.h, c);
}
void Border(const Rect& r, PackedColor c)
{
    const float t = 0.0014f, tx = t * F.ux * 1.2f;
    Theme::Fill(r.x, r.y, r.w, t, c);
    Theme::Fill(r.x, r.y + r.h - t, r.w, t, c);
    Theme::Fill(r.x, r.y, tx, r.h, c);
    Theme::Fill(r.x + r.w - tx, r.y, tx, r.h, c);
}
bool Hover(const Rect& r)
{
    if (!F.interactive)
        return false;
    if (F.popupOwnsClick && !F.popupLayer)
        return false;
    return r.In(F.mx, F.my);
}
bool Clicked(const Rect& r)
{
    if (!F.click || F.clickUsed || !Hover(r))
        return false;
    F.clickUsed = true;
    Theme::PlayClick();
    return true;
}
// pixels of the full window
float PX(float x)
{
    return x * F.W;
}
float PY(float y)
{
    return y * F.H;
}

PackedColor Dim(float a = 1)
{
    return Rgba(143, 135, 111, a * F.alpha);
}
PackedColor Txt(float a = 1)
{
    return Rgba(242, 236, 220, a * F.alpha);
}
PackedColor Acc(float a = 1)
{
    return Rgba(232, 137, 47, a * F.alpha);
}
PackedColor Line(float a = 0.22f)
{
    return Rgba(216, 201, 160, a * F.alpha);
}
PackedColor BtnBg(float a = 1)
{
    return Rgba(22, 24, 20, a * F.alpha);
}

struct BtnStyle
{
    bool accent = false, danger = false, active = false, enabled = true, ghost = false;
};
bool Button(const Rect& r, const std::string& label, BtnStyle st = BtnStyle(), float size = 0.019f)
{
    const bool hv = st.enabled && Hover(r);
    PackedColor bg = st.accent   ? Acc(hv ? 1.0f : 0.9f)
                     : st.active ? Rgba(232, 137, 47, 0.22f * F.alpha)
                     : st.ghost  ? Rgba(0, 0, 0, 0)
                                 : BtnBg(0.95f);
    if (!st.accent && hv)
        bg = Rgba(216, 201, 160, 0.14f * F.alpha);
    Fill(r, bg);
    if (!st.accent && !st.ghost)
        Border(r, st.active ? Acc(0.9f) : Line(0.3f));
    PackedColor tc = !st.enabled ? Dim(0.6f)
                     : st.accent ? Rgba(20, 14, 6, F.alpha)
                     : st.danger ? Rgba(224, 83, 61, F.alpha)
                                 : Txt();
    const std::string s = Fit(size, label, r.w - 0.012f * F.ux);
    Text(size, r.x + (r.w - TextW(size, s)) * 0.5f, r.y + (r.h - size) * 0.5f, tc, s);
    return st.enabled && Clicked(r);
}
// a small triangle (menus): pointing down
void TriDown(float cx, float cy, float s, PackedColor c)
{
    const float x[4] = {PX(cx) - s, PX(cx) + s, PX(cx), PX(cx)},
                y[4] = {PY(cy) - s * 0.5f, PY(cy) - s * 0.5f, PY(cy) + s * 0.6f, PY(cy) + s * 0.6f};
    Sym::FillQuad(x, y, c);
}
void TriRight(float cx, float cy, float s, PackedColor c)
{
    const float x[4] = {PX(cx) - s * 0.5f, PX(cx) + s * 0.7f, PX(cx) - s * 0.5f, PX(cx) - s * 0.5f},
                y[4] = {PY(cy) - s, PY(cy), PY(cy) + s, PY(cy) + s};
    Sym::FillQuad(x, y, c);
}

// ------------------------------------------------------------------ state
enum Modal
{
    MNone,
    MIssues,
    MSlots,
    MTimeline,
    MBriefing,
    MTplSave, // F9: save the selection as a template (Template.dc.html)
    MObject,  // F8: an object at the clicked point (Object.dc.html)
    MHelp,    // ? / F10: the hotkeys
    MFind,    // Ctrl+F: find on the map
};
enum Popup
{
    PNone,
    PSave,
    PMore,
    PPreview,
};
enum Focus
{
    FNone,
    FSearch,
    FTplName,
    FTplDesc,
    FObjName,
    FObjInit,
    FFind,
};
enum Pick
{
    KNone,
    KJoin,
    KPreview,
    KRuler,
};

struct VehEntry
{
    std::string cls, name, vclass, vlabel, search;
    int side = -1;
    int cat = 1; // 0 infantry, 1 vehicles, 2 air, 3 statics
    bool man = false, crewed = false;
};
struct GroupEntry
{
    const ParamEntry* cls = nullptr;
    std::string name, meta, search, desc;
    bool ready = false;
    int units = 0;
};

struct State
{
    unsigned serial = 0;
    bool inited = false;
    int tool = 0;
    int sideTab[9] = {0, 0, 0, 0, 0, 0, 0, 0, 0};
    std::string search[9];
    float scroll[9] = {};
    float treeScroll = 0;
    Focus focus = FNone;
    // armed browser item
    std::string armedClass;
    int armedSide = -1;
    int armedGroup = -1; // F2 index into the side's list
    int armedTpl = -1;   // F9 index: user templates first, then ready groups
    ArcadeTemplate ghost;
    bool ghostValid = false;
    int placeRot = 0; // degrees
    int tplSide = -1;
    int tplSpread = 0;
    // template save form
    bool tplForm = false;
    std::string tplName, tplDesc;
    std::vector<Ops::TemplateInfo> templates;
    bool templatesLoaded = false;
    // popups / modal / pick
    Popup popup = PNone;
    Rect popupRect;
    Modal modal = MNone;
    Rect modalRect;
    Pick pick = KNone;
    bool rulerHasA = false, rulerHasB = false;
    Vector3 rulerA, rulerB;
    int layers = LGrid | LRelief | LForest | LRoutes | LTriggers | LLabels;
    std::vector<Rect> overMap; // widgets lying on the map (block its clicks)
    Rect mapRect;
    int outroLoose = 0;
    // H: only the map; Ctrl+F: find on the map
    bool hideUi = false;
    std::string findText;
    bool findGo = false;
    // F9 save window: what goes in (1 units, 2 empty vehicles, 4 routes, 8 triggers, 16 markers)
    int tplParts = 31;
    // F8 object window
    Vector3 objPos;
    std::string objClass, objName, objInit, objCat;
    float objAz = 0, objHealth = 1, objPresence = 1;
    int objScroll = 0;
    // dev (shots): POSEIDON_EDDLG_OPEN=<waypoint|trigger|group|marker|strike|intel|template|object>[:index]
    int devFrames = 0, devIdx = 0;
    bool devDone = false;
    // side panels: open / collapsed (Ctrl+[ / Ctrl+]), animated 0..1, kept in the profile
    bool leftOpen = true, rightOpen = true, uiLoaded = false;
    float leftK = 1, rightK = 1;
    // tree
    std::set<int> expandedGroups;
    bool expandEmpty = false, expandTriggers = false, expandMarkers = false, expandStrikes = false;
    int lastRowClick = -1000;
    Foundation::UITime lastRowTime;
    // undo / autosave / check
    ArcadeTemplate* tmpl = nullptr;
    std::vector<ArcadeTemplate> undo, redo;
    ArcadeTemplate committed;
    unsigned long long hash = 0, autosavedHash = 0, checkedHash = 1;
    bool dirty = false;
    bool prevDown = true, hadChild = false;
    Foundation::UITime lastAutosave;
    std::string savedAt, autosavedAt;
    std::vector<Ops::Issue> issues;
    std::string toast;
    Foundation::UITime toastTime;
};
State S;
DisplayArcadeMap* s_display = nullptr;
void DrawTemplateWindow(DisplayArcadeMap* d, float x, float y, float iw, float bottom);
void DrawHelpWindow(float x, float y, float iw, float bottom);
void DrawFindWindow(DisplayArcadeMap* d, float x, float y, float iw, float bottom);
void DrawObjectWindow(DisplayArcadeMap* d, float x, float y, float iw, float bottom);
std::string* FocusField()
{
    switch (S.focus)
    {
        case FTplName:
            return &S.tplName;
        case FTplDesc:
            return &S.tplDesc;
        case FObjName:
            return &S.objName;
        case FObjInit:
            return &S.objInit;
        case FFind:
            return &S.findText;
        default:
            return &S.search[S.tool];
    }
}
void SaveUiState();
bool DrawIcon(const char* name, float cx, float cy, float size, PackedColor c);

std::vector<VehEntry>& Vehicles()
{
    static std::vector<VehEntry> list;
    static bool built = false;
    if (built)
        return list;
    built = true;
    const ParamEntry* cfg = Pars.FindEntry("CfgVehicles");
    if (!cfg)
        return list;
    const ParamEntry* man = cfg->FindEntry("Man");
    for (int i = 0; i < cfg->GetEntryCount(); i++)
    {
        const ParamEntry& e = cfg->GetEntry(i);
        if (!e.IsClass() || e.ReadValue("scope", 0) != 2)
            continue;
        VehEntry v;
        v.cls = (const char*)e.GetName();
        v.side = e.ReadValue("side", -1);
        v.man = man && man->IsClass() && e.GetClassInterface()->IsDerivedFrom(*man->GetClassInterface());
        v.crewed =
            e.ReadValue("hasDriver", false) || e.ReadValue("hasGunner", false) || e.ReadValue("hasCommander", false);
        v.name = CfgName(v.cls.c_str());
        std::string weapons;
        if (v.man)
        {
            // the soldier's weapons are searchable too ("at", "sniper", "m21")
            if (const ParamEntry* wl = e.FindEntry("weapons"))
                if (wl->IsArray())
                    for (int k = 0; k < wl->GetSize(); k++)
                        weapons += std::string(" ") + (const char*)RString((*wl)[k]);
        }
        RString vc = e.ReadValue("vehicleClass", RString());
        v.vclass = (const char*)vc;
        // four groups: infantry, vehicles, air, statics
        const Sym::Role role = Sym::Classify(v.cls.c_str());
        if (v.man)
            v.cat = 0;
        else if (role == Sym::Role::Helicopter || role == Sym::Role::Plane || stricmp(v.vclass.c_str(), "Air") == 0)
            v.cat = 2;
        else if (!v.crewed || role == Sym::Role::StaticMG || role == Sym::Role::Mortar ||
                 stricmp(v.vclass.c_str(), "Static") == 0)
            v.cat = 3;
        else
            v.cat = 1;
        static const char* const catKeys[4] = {"STR_OP_ME_CAT_INF", "STR_OP_ME_CAT_VEH", "STR_OP_ME_CAT_AIR",
                                               "STR_OP_ME_CAT_STATIC"};
        v.vlabel = Loc(catKeys[v.cat]);
        v.search = LowerUtf8(v.name + " " + v.cls + " " + v.vlabel + weapons);
        list.push_back(std::move(v));
    }
    std::stable_sort(list.begin(), list.end(),
                     [](const VehEntry& a, const VehEntry& b)
                     {
                         if (a.cat != b.cat)
                             return a.cat < b.cat;
                         return a.name < b.name;
                     });
    return list;
}

const char* kGroupSides[3] = {"West", "East", "Guerrila"};
const int kGroupSideIds[3] = {1, 0, 2};

std::vector<GroupEntry>& Groups(int tab)
{
    static std::vector<GroupEntry> lists[3];
    static bool built[3] = {};
    tab = std::clamp(tab, 0, 2);
    if (built[tab])
        return lists[tab];
    built[tab] = true;
    auto countUnits = [](const ParamEntry& g)
    {
        int n = 0;
        for (int k = 0; k < g.GetEntryCount(); k++)
            n += g.GetEntry(k).IsClass() ? 1 : 0;
        return n;
    };
    if (const ParamEntry* ready = Pars.FindEntry("CfgEditorGroups"))
        if (const ParamEntry* side = ready->FindEntry(kGroupSides[tab]))
            for (int i = 0; i < side->GetEntryCount(); i++)
            {
                const ParamEntry& g = side->GetEntry(i);
                if (!g.IsClass())
                    continue;
                GroupEntry ge;
                ge.cls = &g;
                ge.ready = true;
                ge.name = (const char*)RString(g.ReadValue("displayName", RString(g.GetName())));
                ge.desc = (const char*)RString(g.ReadValue("description", RString()));
                ge.units = countUnits(g);
                ge.meta = Fmt("STR_OP_ME_NUNITS", ge.units);
                ge.search = LowerUtf8(ge.name + " " + ge.desc);
                lists[tab].push_back(ge);
            }
    if (const ParamEntry* cg = Pars.FindEntry("CfgGroups"))
        if (const ParamEntry* side = cg->FindEntry(kGroupSides[tab]))
            for (int i = 0; i < side->GetEntryCount(); i++)
            {
                const ParamEntry& type = side->GetEntry(i);
                if (!type.IsClass())
                    continue;
                const std::string tname = (const char*)RString(type.ReadValue("name", RString(type.GetName())));
                for (int j = 0; j < type.GetEntryCount(); j++)
                {
                    const ParamEntry& g = type.GetEntry(j);
                    if (!g.IsClass())
                        continue;
                    GroupEntry ge;
                    ge.cls = &g;
                    ge.name = (const char*)RString(g.ReadValue("name", RString(g.GetName())));
                    ge.units = countUnits(g);
                    ge.meta = tname + " · " + std::to_string(ge.units);
                    ge.search = LowerUtf8(ge.name + " " + tname);
                    lists[tab].push_back(ge);
                }
            }
    return lists[tab];
}

ArcadeTemplate* Tmpl(DisplayArcadeMap* d)
{
    return d ? (ArcadeTemplate*)d->_currentTemplate : nullptr;
}

void Toast(const std::string& s)
{
    S.toast = s;
    S.toastTime = Glob.uiTime;
}

// ------------------------------------------------------------------ undo / autosave / check
void ResetTracking(ArcadeTemplate* t)
{
    S.tmpl = t;
    S.undo.clear();
    S.redo.clear();
    S.committed = *t;
    S.hash = Ops::Fingerprint(*t);
    S.checkedHash = S.hash + 1;
    S.dirty = false;
}
void Commit(DisplayArcadeMap* d)
{
    ArcadeTemplate* t = Tmpl(d);
    if (!t)
        return;
    if (t != S.tmpl)
    {
        ResetTracking(t);
        return;
    }
    S.dirty = false;
    const unsigned long long h = Ops::Fingerprint(*t);
    if (h == S.hash)
        return;
    S.undo.push_back(S.committed);
    if (S.undo.size() > 60)
        S.undo.erase(S.undo.begin());
    S.redo.clear();
    S.committed = *t;
    S.hash = h;
}
void ClearClicks(DisplayArcadeMap* d)
{
    if (!d->_map)
        return;
    d->_map->_infoClick._type = signNone;
    d->_map->_infoClickCandidate._type = signNone;
    d->_map->_infoMove._type = signNone;
}
void Undo(DisplayArcadeMap* d, bool redo)
{
    Commit(d);
    ArcadeTemplate* t = Tmpl(d);
    auto& from = redo ? S.redo : S.undo;
    auto& to = redo ? S.undo : S.redo;
    if (!t || from.empty())
        return;
    to.push_back(*t);
    *t = from.back();
    from.pop_back();
    S.committed = *t;
    S.hash = Ops::Fingerprint(*t);
    ClearClicks(d);
    d->ShowButtons();
    Toast(Loc(redo ? "STR_OP_ME_REDONE" : "STR_OP_ME_UNDONE"));
}
std::string AutosavePath()
{
    std::string name = *Glob.header.filename ? Glob.header.filename : "unnamed";
    return std::string((const char*)GetUserDirectory()) + "EditorAutosave\\" + name + "." + Glob.header.worldname;
}
void Autosave(DisplayArcadeMap* d)
{
    if (Glob.uiTime.Diff(S.lastAutosave) < 90.0f || S.hash == S.autosavedHash || d->Child())
        return;
    S.lastAutosave = Glob.uiTime;
    const std::string dir = AutosavePath();
    CreateDirectoryUtf8((std::string((const char*)GetUserDirectory()) + "EditorAutosave").c_str());
    CreateDirectoryUtf8(dir.c_str());
    if (d->SaveMissionTo((dir + "\\mission.sqm").c_str()))
    {
        S.autosavedHash = S.hash;
        S.autosavedAt = NowHM();
    }
}
void QuickSave(DisplayArcadeMap* d)
{
    if (!*Glob.header.filename)
    {
        Theme::DialogUi dialogUi;
        d->OnButtonClicked(IDC_ARCMAP_SAVE);
        return;
    }
    const std::string path = std::string((const char*)GetMissionDirectory()) + "mission.sqm";
    if (d->SaveMissionTo(path.c_str()))
    {
        S.savedAt = NowHM();
        Toast(Fmt("STR_OP_ME_SAVED", S.savedAt.c_str()));
    }
}

// ------------------------------------------------------------------ selection
struct Sel
{
    int count = 0;
    ArcadeUnitInfo* unit = nullptr;
    int ug = -1, ui = -1;
    ArcadeSensorInfo* sensor = nullptr;
    int sg = -1, si = -1;
    ArcadeWaypointInfo* wp = nullptr;
    int wg = -1, wi = -1;
    ArcadeMarkerInfo* marker = nullptr;
    int mi = -1;
};
Sel Selection(ArcadeTemplate* t)
{
    Sel s;
    if (!t)
        return s;
    for (int i = 0; i < t->groups.Size(); i++)
    {
        ArcadeGroupInfo& g = t->groups[i];
        for (int j = 0; j < g.units.Size(); j++)
            if (g.units[j].selected)
            {
                s.count++;
                if (!s.unit)
                    s.unit = &g.units[j], s.ug = i, s.ui = j;
            }
        for (int j = 0; j < g.waypoints.Size(); j++)
            if (g.waypoints[j].selected)
            {
                s.count++;
                if (!s.wp)
                    s.wp = &g.waypoints[j], s.wg = i, s.wi = j;
            }
        for (int j = 0; j < g.sensors.Size(); j++)
            if (g.sensors[j].selected)
            {
                s.count++;
                if (!s.sensor)
                    s.sensor = &g.sensors[j], s.sg = i, s.si = j;
            }
    }
    for (int i = 0; i < t->emptyVehicles.Size(); i++)
        if (t->emptyVehicles[i].selected)
        {
            s.count++;
            if (!s.unit)
                s.unit = &t->emptyVehicles[i], s.ug = -1, s.ui = i;
        }
    for (int i = 0; i < t->sensors.Size(); i++)
        if (t->sensors[i].selected)
        {
            s.count++;
            if (!s.sensor)
                s.sensor = &t->sensors[i], s.sg = -1, s.si = i;
        }
    for (int i = 0; i < t->markers.Size(); i++)
        if (t->markers[i].selected)
        {
            s.count++;
            if (!s.marker)
                s.marker = &t->markers[i], s.mi = i;
        }
    return s;
}
void CenterOn(DisplayArcadeMap* d, Vector3Par p)
{
    if (d->_map)
        static_cast<CStaticMap*>(d->_map)->Center(p);
}
void SelectUnit(DisplayArcadeMap* d, int ig, int iu, bool center)
{
    ArcadeTemplate* t = Tmpl(d);
    t->ClearSelection();
    ArcadeUnitInfo* u = ig >= 0 ? &t->groups[ig].units[iu] : &t->emptyVehicles[iu];
    u->selected = true;
    d->_map->_infoClick._type = signArcadeUnit;
    d->_map->_infoClick._indexGroup = ig;
    d->_map->_infoClick._index = iu;
    if (center)
        CenterOn(d, u->position);
}
void SelectGroup(DisplayArcadeMap* d, int ig, bool center)
{
    ArcadeTemplate* t = Tmpl(d);
    t->ClearSelection();
    ArcadeGroupInfo& g = t->groups[ig];
    g.Select(true);
    for (int j = 0; j < g.waypoints.Size(); j++)
        g.waypoints[j].selected = false;
    int leader = 0;
    for (int j = 0; j < g.units.Size(); j++)
        if (g.units[j].leader)
            leader = j;
    d->_map->_infoClick._type = signArcadeUnit;
    d->_map->_infoClick._indexGroup = ig;
    d->_map->_infoClick._index = leader;
    if (center && g.units.Size() > 0)
        CenterOn(d, g.units[leader].position);
}

// ------------------------------------------------------------------ dialogs of the stock editor
void OpenUnit(DisplayArcadeMap* d, int ig, int iu)
{
    ArcadeTemplate* t = Tmpl(d);
    ArcadeUnitInfo& u = ig >= 0 ? t->groups[ig].units[iu] : t->emptyVehicles[iu];
    Theme::DialogUi dialogUi;
    d->CreateChild(new DisplayArcadeUnit(d, ig, iu, u, t, d->_advanced));
}
void OpenSelected(DisplayArcadeMap* d, const Sel& s)
{
    ArcadeTemplate* t = Tmpl(d);
    Theme::DialogUi dialogUi;
    if (s.unit)
        d->CreateChild(new DisplayArcadeUnit(d, s.ug, s.ui, *s.unit, t, d->_advanced));
    else if (s.sensor)
        d->CreateChild(new DisplayArcadeSensor(d, s.sg, s.si, *s.sensor, t, d->_advanced));
    else if (s.wp)
        d->CreateChild(new DisplayArcadeWaypoint(d, t, s.wg, s.wi, *s.wp, d->_advanced));
    else if (s.marker)
        d->CreateChild(new DisplayArcadeMarker(d, s.mi, *s.marker, t, d->_advanced));
}

// ------------------------------------------------------------------ operations
void CopySelection(DisplayArcadeMap* d)
{
    ArcadeTemplate* t = Tmpl(d);
    if (!t || !d->_map)
        return;
    d->_map->EditorCopy();
    Vector3 sum = VZero;
    int n = 0;
    GetGClipboard().CalculateCenter(sum, n, false);
    if (n > 0)
        GClipboardPos = sum / (float)n;
    Ops::SaveClipboard();
    Toast(Loc("STR_OP_ME_COPIED"));
}
void Paste(DisplayArcadeMap* d)
{
    Ops::LoadClipboardIfEmpty();
    d->_map->EditorPaste();
    d->ShowButtons();
    S.dirty = true;
}
void DeleteSelection(DisplayArcadeMap* d)
{
    d->_map->EditorDelete();
    ClearClicks(d);
    d->ShowButtons();
    S.dirty = true;
}
void RotateSelection(DisplayArcadeMap* d, float deg)
{
    ArcadeTemplate* t = Tmpl(d);
    Vector3 sum = VZero;
    int n = 0;
    t->CalculateCenter(sum, n, true);
    if (n == 0)
        return;
    t->Rotate(sum / (float)n, deg * (H_PI / 180.0f), true);
    S.dirty = true;
}
void SetTool(DisplayArcadeMap* d, int tool)
{
    static const InsertMode kMode[9] = {
        IMUnits,   IMGroups, IMSensors, IMWaypoints, IMSynchronize,
        IMMarkers, IMUnits,  IMUnits,   IMUnits}; // F7 (the fork's strikes) is not available
    tool = std::clamp(tool, 0, 8);
    if (S.tool != tool)
    {
        S.armedClass.clear();
        S.armedGroup = -1;
        S.armedTpl = -1;
        S.ghostValid = false;
        S.tplForm = false;
    }
    S.tool = tool;
    S.focus = FNone;
    d->_mode = kMode[tool];
    if (auto* box = dynamic_cast<CToolBox*>(d->GetCtrl(IDC_ARCMAP_MODE)))
        box->SetCurSel(d->_mode);
    if (tool == 8)
        S.templatesLoaded = false;
}
void SetPhase(DisplayArcadeMap* d, int section)
{
    if (auto* combo = dynamic_cast<CCombo*>(d->GetCtrl(IDC_ARCMAP_SECTION)))
        combo->SetCurSel(section);
    else
        d->OnComboSelChanged(IDC_ARCMAP_SECTION, section);
}
int CurrentPhase(DisplayArcadeMap* d)
{
    ArcadeTemplate* t = Tmpl(d);
    if (t == &d->_templateIntro)
        return 1;
    if (t == &d->_templateOutroWin)
        return 2;
    if (t == &d->_templateOutroLoose)
        return 3;
    return 0;
}

Vector3 Grounded(Vector3 p)
{
    p[1] = GLOB_LAND->RoadSurfaceY(p[0], p[2]);
    return p;
}

void PlaceUnit(DisplayArcadeMap* d, const std::string& cls, int side, Vector3Par pos)
{
    ArcadeTemplate* t = Tmpl(d);
    ArcadeUnitInfo u;
    u.rank = d->_lastUnit.rank;
    u.skill = d->_lastUnit.skill;
    u.vehicle = cls.c_str();
    u.side = (TargetSide)side;
    u.position = Grounded(pos);
    u.azimut = (float)S.placeRot;
    u.player = APNonplayable;
    if (side >= 0 && side <= 3 && !t->FindPlayer())
        u.player = APPlayerCommander;
    u.health = u.fuel = u.ammo = u.presence = 1.0f;
    u.placement = 0;
    int ig = -1, iu = -1;
    t->ClearSelection();
    u.selected = true;
    t->UnitUpdate(ig, iu, u);
    d->_map->_infoClick._type = signArcadeUnit;
    d->_map->_infoClick._indexGroup = ig;
    d->_map->_infoClick._index = iu;
    d->ShowButtons();
    S.dirty = true;
}

bool BuildGroupTemplate(const ParamEntry& cls, ArcadeTemplate& out)
{
    out.Clear();
    out.AddGroup(cls, VZero);
    return out.groups.Size() > 0 && out.groups[out.groups.Size() - 1].units.Size() > 0;
}

// the F9 list: user templates, then the ready groups of every side
struct TplRow
{
    bool mine;
    int index; // into S.templates, or packed side*100+i for ready groups
};
std::vector<TplRow> TemplateRows()
{
    std::vector<TplRow> rows;
    for (int i = 0; i < (int)S.templates.size(); i++)
        rows.push_back({true, i});
    for (int s = 0; s < 3; s++)
    {
        const auto& gl = Groups(s);
        for (int i = 0; i < (int)gl.size(); i++)
            if (gl[i].ready)
                rows.push_back({false, s * 100 + i});
    }
    return rows;
}
bool ArmTemplate(int row)
{
    const auto rows = TemplateRows();
    if (row < 0 || row >= (int)rows.size())
        return false;
    S.ghostValid = false;
    if (rows[row].mine)
        S.ghostValid = Ops::LoadTemplate(S.templates[rows[row].index].file, S.ghost);
    else
    {
        const auto& gl = Groups(rows[row].index / 100);
        S.ghostValid = BuildGroupTemplate(*gl[rows[row].index % 100].cls, S.ghost);
    }
    S.armedTpl = S.ghostValid ? row : -1;
    return S.ghostValid;
}

// ------------------------------------------------------------------ layout
const float kTop = 0.064f;
const float kStatus = 0.036f;
const float kRail = 0.084f; // height units
const float kLeft = 0.315f; // height units
const float kRight = 0.37f; // height units

const int kNoStrikes = 6; // F7
const char* kToolKeys[9] = {"F1", "F2", "F3", "F4", "F5", "F6", "F7", "F8", "F9"};

void SideName(int side, std::string& s)
{
    switch (side)
    {
        case 1:
            s = Loc("STR_OP_ME_SIDE_W");
            break;
        case 0:
            s = Loc("STR_OP_ME_SIDE_E");
            break;
        case 2:
            s = Loc("STR_OP_ME_SIDE_G");
            break;
        case 3:
            s = Loc("STR_OP_ME_SIDE_C");
            break;
        case 7:
            s = Loc("STR_OP_ME_SIDE_L");
            break;
        default:
            s = Loc("STR_OP_ME_SIDE_EMPTY");
            break;
    }
}
PackedColor SideInk(int side, float a = 1)
{
    PackedColor c = Sym::SideColor(side);
    return PackedColor(c.R8(), c.G8(), c.B8(), int(255 * a * F.alpha));
}

// a symbol in a list row (full-window space)
void RowSymbol(float cx, float cy, float hPx, int side, const char* cls, bool friendly)
{
    Sym::Style st;
    st.fill = Sym::SideColor(side);
    st.alpha = F.alpha;
    const Sym::Affil a = side == 8 || side == 7 ? Sym::Affil::None
                         : side == 3            ? Sym::Affil::Neutral
                         : friendly             ? Sym::Affil::Friend
                                                : Sym::Affil::Hostile;
    Sym::Role r = Sym::Classify(cls);
    if (a == Sym::Affil::None && r != Sym::Role::Object && r != Sym::Role::Logic)
    {
        // an empty vehicle: grey friend frame
        Sym::Draw(PX(cx), PY(cy), hPx, Sym::Affil::Friend, r, st);
        return;
    }
    Sym::Draw(PX(cx), PY(cy), hPx, a, r, st);
}
bool Friendly(ArcadeTemplate* t, int side)
{
    if (side < 0 || side > 2)
        return true;
    const int me = Glob.header.playerSide;
    if (me < 0 || me > 2)
        return side == 1;
    return t->intel.friends[me][side] >= 0.5f;
}

// ------------------------------------------------------------------ the search / text field
void TextField(const Rect& r, std::string& value, Focus which, const std::string& placeholder)
{
    const bool focused = S.focus == which;
    Fill(r, Rgba(24, 26, 22, F.alpha));
    Border(r, focused ? Acc(0.9f) : Line(0.3f));
    const float size = 0.018f;
    std::string shown = value.empty() && !focused ? placeholder : value;
    PackedColor c = value.empty() && !focused ? Dim(0.8f) : Txt();
    // show the end of a long text
    while (!shown.empty() && TextW(size, shown) > r.w - 0.02f * F.ux)
        shown.erase(0, 1);
    Text(size, r.x + 0.008f * F.ux, r.y + (r.h - size) * 0.5f, c, shown);
    if (focused && fmodf(Glob.uiTime.toFloat(), 1.0f) < 0.6f)
    {
        const float cx = r.x + 0.008f * F.ux + (value.empty() ? 0 : TextW(size, shown));
        Theme::Fill(cx, r.y + r.h * 0.2f, 0.0012f, r.h * 0.6f, Txt());
    }
    if (Clicked(r))
        S.focus = which;
}

// ------------------------------------------------------------------ panels
void DrawTopBar(DisplayArcadeMap* d)
{
    const float ux = F.ux;
    Theme::Fill(0, 0, 1, kTop, Rgba(11, 13, 10, 0.97f * F.alpha));
    Theme::Fill(0, kTop - 0.0015f, 1, 0.0015f, Line(0.3f));
    ArcadeTemplate* t = Tmpl(d);
    // mission + save state
    float x = 0.014f * ux;
    {
        std::string title = *Glob.header.filename ? Glob.header.filename : Loc("STR_OP_ME_UNTITLED");
        Text(0.026f, x, 0.008f, Txt(), Fit(0.026f, title, 0.26f * ux, Title()), Title());
        std::string sub = std::string(Glob.header.worldname);
        if (!S.savedAt.empty())
            sub += " · " + Fmt("STR_OP_ME_SAVEDAT", S.savedAt.c_str());
        sub += " · " + (S.autosavedAt.empty() ? Loc("STR_OP_ME_AUTOSAVE")
                                              : Fmt("STR_OP_ME_AUTOSAVEDAT", S.autosavedAt.c_str()));
        if (S.hash != S.autosavedHash && !S.undo.empty())
            sub += " ·";
        Text(0.0145f, x, 0.040f, Dim(), Fit(0.0145f, sub, 0.28f * ux));
    }
    x += 0.29f * ux;
    // phases
    {
        static const char* keys[4] = {"STR_OP_ME_PH_BRIEF", "STR_OP_ME_PH_MISSION", "STR_OP_ME_PH_INTRO",
                                      "STR_OP_ME_PH_OUTRO"};
        const int cur = CurrentPhase(d);
        const int active = S.modal == MBriefing ? 0 : cur == 0 ? 1 : cur == 1 ? 2 : 3;
        const float bw = 0.088f * ux, bh = 0.038f, by = (kTop - bh) * 0.5f;
        for (int i = 0; i < 4; i++)
        {
            Rect r{x + i * (bw + 0.003f * ux), by, bw, bh};
            std::string label = Loc(keys[i]);
            if (i == 3 && cur >= 2)
                label += cur == 2 ? " +" : " -";
            const bool on = i == active;
            Fill(r, on ? Acc(1) : Rgba(28, 30, 25, F.alpha));
            const bool hv = Hover(r);
            if (hv && !on)
                Fill(r, Rgba(216, 201, 160, 0.10f * F.alpha));
            const float sz = 0.0175f;
            Text(sz, r.x + (r.w - TextW(sz, label)) * 0.5f, r.y + (r.h - sz) * 0.5f,
                 on ? Rgba(20, 14, 6, F.alpha) : Sand(F.alpha), label);
            if (Clicked(r))
            {
                if (i == 0)
                    S.modal = S.modal == MBriefing ? MNone : MBriefing;
                else
                {
                    S.modal = MNone;
                    int section = i == 1 ? 0 : i == 2 ? 1 : (cur == 2 ? 3 : 2); // outro: click again = win / lose
                    if (i == 3 && cur < 2)
                        section = 2;
                    SetPhase(d, section);
                }
            }
        }
        x += 4 * (bw + 0.003f * ux) + 0.014f * ux;
    }
    // weather + time = Intel
    if (t)
    {
        const ArcadeIntel& in = t->intel;
        std::string s = Fmt("STR_OP_ME_WEATHER", in.day, in.month, in.hour, in.minute, int(in.weather * 100 + 0.5f),
                            int(in.fog * 100 + 0.5f));
        const float sz = 0.0175f;
        const float bw = TextW(sz, s) + 0.05f * ux, bh = 0.040f;
        Rect r{x, (kTop - bh) * 0.5f, bw, bh};
        const bool hv = Hover(r);
        Fill(r, hv ? Rgba(40, 42, 36, F.alpha) : BtnBg());
        Border(r, Line(0.3f));
        const float cx = PX(r.x + 0.018f * ux), cy = PY(r.y + r.h * 0.5f), rr = PY(0.0065f);
        Theme::AaRing(cx, cy, rr, 1.6f, Acc());
        for (int k = 0; k < 8; k++)
        {
            const float a = k * H_PI / 4;
            Theme::AaLine(cx + cosf(a) * rr * 1.5f, cy + sinf(a) * rr * 1.5f, cx + cosf(a) * rr * 2.1f,
                          cy + sinf(a) * rr * 2.1f, 1.5f, Acc());
        }
        Text(sz, r.x + 0.036f * ux, r.y + (r.h - sz) * 0.5f, Txt(), s);
        if (Clicked(r))
        {
            Theme::DialogUi dialogUi;
            d->OnButtonClicked(IDC_ARCMAP_INTEL);
        }
    }

    // right cluster, right to left
    float xr = 1.0f - 0.012f * ux;
    const float bh = 0.040f, by = (kTop - bh) * 0.5f;
    auto rightBtn = [&](const std::string& label, BtnStyle st, float extra = 0) -> bool
    {
        const float w = TextW(0.019f, label) + 0.034f * ux + extra;
        Rect r{xr - w, by, w, bh};
        xr -= w + 0.006f * ux;
        return Button(r, label, st);
    };
    {
        BtnStyle g;
        g.ghost = true;
        if (rightBtn(Loc("STR_OP_ME_EXIT"), g))
        {
            Theme::DialogUi dialogUi;
            d->OnButtonClicked(IDC_CANCEL);
        }
    }
    {
        // preview + its menu (from here)
        const float mw = 0.026f * ux;
        Rect rm{xr - mw, by, mw, bh};
        IControl* pv = d->GetCtrl(IDC_ARCMAP_PREVIEW);
        const bool canPreview = pv && pv->IsVisible();
        BtnStyle a;
        a.accent = true;
        a.enabled = canPreview;
        Fill(rm, canPreview ? Acc(0.75f) : BtnBg());
        TriDown(rm.x + rm.w * 0.5f, rm.y + rm.h * 0.5f, PY(0.006f), canPreview ? Rgba(20, 14, 6, F.alpha) : Dim());
        if (canPreview && Clicked(rm))
            S.popup = S.popup == PPreview ? PNone : PPreview,
            S.popupRect = Rect{rm.x - 0.22f * ux, kTop, 0.22f * ux + mw, 0.05f};
        xr -= mw + 0.002f * ux;
        const std::string label = "  " + Loc("STR_OP_ME_PREVIEW");
        const float w = TextW(0.02f, label) + 0.04f * ux;
        Rect r{xr - w, by, w, bh};
        xr -= w + 0.006f * ux;
        if (Button(r, label, a, 0.02f))
        {
            S.pick = KNone;
            Theme::DialogUi dialogUi;
            d->OnButtonClicked(IDC_ARCMAP_PREVIEW);
        }
        TriRight(r.x + 0.016f * ux, r.y + r.h * 0.5f, PY(0.007f), canPreview ? Rgba(20, 14, 6, F.alpha) : Dim());
    }
    {
        int errors = 0;
        for (const auto& is : S.issues)
            errors += is.severity >= 2;
        BtnStyle st;
        st.active = S.modal == MIssues;
        if (rightBtn(Loc("STR_OP_ME_CHECK"), st))
        {
            Ops::CheckMission(*t, d->_multiplayer, S.issues);
            S.modal = S.modal == MIssues ? MNone : MIssues;
        }
    }
    {
        BtnStyle st;
        st.active = S.popup == PSave;
        const std::string label = Loc("STR_OP_ME_SAVE") + "   ";
        const float w = TextW(0.019f, label) + 0.034f * ux;
        Rect r{xr - w, by, w, bh};
        xr -= w + 0.006f * ux;
        if (Button(r, label, st))
            S.popup = S.popup == PSave ? PNone : PSave, S.popupRect = Rect{r.x, kTop, 0.26f * ux, 0.12f};
        TriDown(r.x + r.w - 0.014f * ux, r.y + r.h * 0.5f, PY(0.005f), Sand(F.alpha));
    }
    if (rightBtn(Loc("STR_OP_ME_OPEN"), BtnStyle()))
    {
        Theme::DialogUi dialogUi;
        d->OnButtonClicked(IDC_ARCMAP_LOAD);
    }
    // undo / redo (arrows) and more (three dots)
    auto iconBtn = [&](int kind, bool enabled) -> bool
    {
        const float w = 0.040f * ux;
        Rect r{xr - w, by, w, bh};
        xr -= w + 0.004f * ux;
        const bool hv = enabled && Hover(r);
        Fill(r, hv ? Rgba(40, 42, 36, F.alpha) : BtnBg());
        Border(r, Line(0.3f));
        const PackedColor c = enabled ? Sand(F.alpha) : Dim(0.5f);
        const float cx = PX(r.x + r.w * 0.5f), cy = PY(r.y + r.h * 0.5f), s = PY(0.009f);
        static const char* const iconNames[3] = {"act_undo", "act_redo", "act_more"};
        if (DrawIcon(iconNames[kind], cx, cy, PY(0.0185f), c))
            return enabled && Clicked(r);
        if (kind == 2)
        {
            for (int k = -1; k <= 1; k++)
                Theme::AaDisc(cx + k * s * 0.8f, cy, s * 0.18f + 0.8f, c);
        }
        else
        {
            const float dir = kind == 0 ? -1.0f : 1.0f;
            Theme::AaLine(cx - dir * s, cy + s * 0.5f, cx + dir * s * 0.6f, cy + s * 0.5f, 1.8f, c);
            Theme::AaLine(cx + dir * s * 0.6f, cy + s * 0.5f, cx + dir * s * 0.6f, cy - s * 0.4f, 1.8f, c);
            Theme::AaLine(cx + dir * s * 0.6f, cy - s * 0.4f, cx - dir * s * 0.4f, cy - s * 0.4f, 1.8f, c);
            Theme::AaLine(cx - dir * s * 0.4f, cy - s * 0.4f, cx - dir * s * 0.05f, cy - s * 0.8f, 1.8f, c);
            Theme::AaLine(cx - dir * s * 0.4f, cy - s * 0.4f, cx - dir * s * 0.05f, cy, 1.8f, c);
        }
        return enabled && Clicked(r);
    };
    {
        // ?: the hotkeys
        const float w = 0.034f * ux;
        Rect r{xr - w, by, w, bh};
        xr -= w + 0.004f * ux;
        BtnStyle st;
        st.active = S.modal == MHelp;
        if (Button(r, "?", st, 0.021f))
            S.modal = S.modal == MHelp ? MNone : MHelp;
    }
    if (iconBtn(2, true))
        S.popup = S.popup == PMore ? PNone : PMore,
        S.popupRect = Rect{xr + 0.004f * ux - 0.0f, kTop, 0.30f * ux, 0.30f};
    if (iconBtn(1, !S.redo.empty()))
        Undo(d, true);
    if (iconBtn(0, !S.undo.empty() || S.dirty))
        Undo(d, false);
}

// vector icons of the tools (pixels): units, groups, triggers, waypoints, links,
// markers, strikes, objects, templates
// icons of the icons lane (UiIcons.cpp, MD/lanes/icons.md); false -> the vector stand-ins below
bool DrawIcon(const char* name, float cx, float cy, float size, PackedColor c)
{
    return EditorIcons::Draw(name, cx, cy, size, c);
}

void RailIcon(int tool, float cx, float cy, float s, PackedColor c)
{
    static const char* const names[9] = {"tool_units",     "tool_groups",  "tool_triggers",
                                         "tool_waypoints", "tool_links",   "tool_markers",
                                         "tool_strikes",   "tool_objects", "tool_templates"};
    if (DrawIcon(names[std::clamp(tool, 0, 8)], cx, cy, std::max(24.0f, s * 1.8f), c))
        return;
    const float w = std::max(1.4f, s * 0.13f);
    const PackedColor ink = Rgba(18, 20, 22, F.alpha);
    auto frame = [&](float x, float y, float hw, float hh)
    {
        const float xs[4] = {x - hw, x + hw, x + hw, x - hw}, ys[4] = {y - hh, y - hh, y + hh, y + hh};
        Sym::FillQuad(xs, ys, c);
    };
    switch (tool)
    {
        case 0: // units: a friendly infantry frame
            frame(cx, cy, s * 0.75f, s * 0.5f);
            Theme::AaLine(cx - s * 0.75f, cy - s * 0.5f, cx + s * 0.75f, cy + s * 0.5f, w, ink);
            Theme::AaLine(cx - s * 0.75f, cy + s * 0.5f, cx + s * 0.75f, cy - s * 0.5f, w, ink);
            break;
        case 1: // groups: the frame with a squad dot above
            frame(cx, cy + s * 0.15f, s * 0.75f, s * 0.42f);
            Theme::AaLine(cx - s * 0.75f, cy - s * 0.27f, cx + s * 0.75f, cy + s * 0.57f, w, ink);
            Theme::AaLine(cx - s * 0.75f, cy + s * 0.57f, cx + s * 0.75f, cy - s * 0.27f, w, ink);
            for (int k = -1; k <= 1; k++)
                Theme::AaDisc(cx + k * s * 0.32f, cy - s * 0.55f, s * 0.1f + 0.5f, c);
            break;
        case 2: // triggers: a dashed zone and its centre
            Theme::AaRing(cx, cy, s * 0.72f, w, c, true);
            Theme::AaDisc(cx, cy, s * 0.16f, c);
            break;
        case 3: // waypoints: two points and the dashed leg
            Sym::DashedLine(cx - s * 0.55f, cy + s * 0.45f, cx + s * 0.55f, cy - s * 0.45f, w, s * 0.2f, s * 0.14f, c);
            Theme::AaDisc(cx - s * 0.6f, cy + s * 0.5f, s * 0.24f, c);
            Theme::AaDisc(cx + s * 0.6f, cy - s * 0.5f, s * 0.24f, c);
            break;
        case 4: // links: two rings joined
            Theme::AaRing(cx - s * 0.5f, cy, s * 0.3f, w, c);
            Theme::AaRing(cx + s * 0.5f, cy, s * 0.3f, w, c);
            Theme::AaLine(cx - s * 0.2f, cy, cx + s * 0.2f, cy, w, c);
            break;
        case 5: // markers: a flag
            Theme::AaLine(cx - s * 0.4f, cy + s * 0.7f, cx - s * 0.4f, cy - s * 0.7f, w, c);
            {
                const float xs[4] = {cx - s * 0.4f, cx + s * 0.6f, cx - s * 0.4f, cx - s * 0.4f},
                            ys[4] = {cy - s * 0.7f, cy - s * 0.35f, cy, cy};
                Sym::FillQuad(xs, ys, c);
            }
            break;
        case 6: // strikes: a target cross
            Theme::AaRing(cx, cy, s * 0.5f, w, c);
            Theme::AaLine(cx - s * 0.8f, cy, cx - s * 0.2f, cy, w, c);
            Theme::AaLine(cx + s * 0.2f, cy, cx + s * 0.8f, cy, w, c);
            Theme::AaLine(cx, cy - s * 0.8f, cx, cy - s * 0.2f, w, c);
            Theme::AaLine(cx, cy + s * 0.2f, cx, cy + s * 0.8f, w, c);
            break;
        case 7: // objects: a crate
            frame(cx, cy, s * 0.55f, s * 0.55f);
            Theme::AaLine(cx - s * 0.55f, cy - s * 0.55f, cx + s * 0.55f, cy + s * 0.55f, w, ink);
            Theme::AaLine(cx - s * 0.55f, cy + s * 0.55f, cx + s * 0.55f, cy - s * 0.55f, w, ink);
            break;
        default: // templates: stacked sheets
        {
            const float o = s * 0.22f;
            for (int k = 2; k >= 0; k--)
            {
                const float x = cx + (k - 1) * o, y = cy - (k - 1) * o;
                const float xs[4] = {x - s * 0.5f, x + s * 0.5f, x + s * 0.5f, x - s * 0.5f},
                            ys[4] = {y - s * 0.38f, y - s * 0.38f, y + s * 0.38f, y + s * 0.38f};
                Sym::FillQuad(xs, ys, k == 0 ? c : Rgba(c.R8(), c.G8(), c.B8(), 0.45f * c.A8() / 255.0f));
            }
            break;
        }
    }
}

void DrawRail(DisplayArcadeMap* d)
{
    const float ux = F.ux;
    const float x = 0, y = kTop, w = kRail * ux, h = 1 - kTop - kStatus;
    Theme::Fill(x, y, w, h, Rgba(11, 13, 10, 0.97f * F.alpha));
    Theme::Fill(x + w - 0.0012f, y, 0.0012f, h, Line(0.18f));
    const float bh = std::min(0.074f, (h - 0.02f) / 9.0f);
    for (int i = 0; i < 9; i++)
    {
        Rect r{x, y + 0.008f + i * (bh + 0.002f), w - 0.0012f, bh};
        const bool on = S.tool == i;
        const bool hv = Hover(r);
        if (on || hv)
            Fill(r, Rgba(216, 201, 160, (on ? 0.12f : 0.07f) * F.alpha));
        if (on)
            Theme::Fill(r.x, r.y, 0.0035f * ux * 1.2f, r.h, Acc());
        char k1[48], k2[48];
        snprintf(k1, sizeof(k1), "STR_OP_ME_TOOLI_%d", i + 1);
        snprintf(k2, sizeof(k2), "STR_OP_ME_TOOL_%d", i + 1);
        const std::string name = Loc(k2);
        (void)k1;
        const float s2 = 0.0145f, s3 = 0.012f;
        // F7 is the fork's strikes (cruise missiles / drones), a system this engine does not have:
        // the slot stays so the keys match the fork's, shown greyed
        const bool off = i == kNoStrikes;
        RailIcon(i, PX(r.x + r.w * 0.5f), PY(r.y + r.h * 0.27f), PY(r.h * 0.17f),
                 off  ? Dim(0.35f)
                 : on ? Acc()
                      : Sand(0.9f * F.alpha));
        const std::string nm = Fit(s2, name, r.w - 0.004f * ux);
        Text(s2, r.x + (r.w - TextW(s2, nm)) * 0.5f, r.y + r.h * 0.48f,
             off  ? Dim(0.45f)
             : on ? Txt()
                  : Sand(0.85f * F.alpha),
             nm);
        Text(s3, r.x + (r.w - TextW(s3, kToolKeys[i])) * 0.5f, r.y + r.h * 0.72f, Dim(off ? 0.35f : 0.8f),
             kToolKeys[i]);
        if (Clicked(r))
        {
            if (off)
                Toast(Loc("STR_OP_ME_NOSTRIKES"));
            else
                SetTool(d, i);
        }
    }
}

// one list row of the browser; returns true when clicked
bool ListRow(const Rect& r, bool selected, bool header = false)
{
    if (header)
        return false;
    const bool hv = Hover(r);
    if (selected)
        Fill(r, Rgba(232, 137, 47, 0.18f * F.alpha)), Border(r, Acc(0.8f));
    else
    {
        if (hv)
            Fill(r, Rgba(216, 201, 160, 0.08f * F.alpha));
        Border(r, Line(0.10f));
    }
    return Clicked(r);
}

void SideTabs(const Rect& area, const int* sides, int n, int& tab)
{
    const float w = (area.w - 0.003f * F.ux * (n - 1)) / n;
    for (int i = 0; i < n; i++)
    {
        Rect r{area.x + i * (w + 0.003f * F.ux), area.y, w, area.h};
        const bool on = tab == i;
        const PackedColor sc = sides[i] == 8 ? Rgba(176, 176, 166, F.alpha) : SideInk(sides[i]);
        Fill(r, on ? sc : Rgba(28, 30, 25, F.alpha));
        std::string name;
        SideName(sides[i], name);
        const float sz = 0.0155f;
        name = Fit(sz, name, w - 0.004f * F.ux);
        static const char* const sideIcon[9] = {"side_east", "side_west", "side_guer", "side_civ",  "",
                                                "",          "",          "",          "side_empty"};
        const float tw = TextW(sz, name), iconPx = PY(r.h) * 0.62f;
        const bool withIcon = sides[i] >= 0 && sides[i] <= 8 && *sideIcon[sides[i]] && PX(w) > PX(tw) + iconPx + 14;
        const float tx = r.x + (w - tw + (withIcon ? (iconPx + 4) / F.W : 0)) * 0.5f;
        if (withIcon)
            EditorIcons::Draw(sideIcon[sides[i]], PX(tx) - iconPx * 0.5f - 4, PY(r.y + r.h * 0.5f), iconPx,
                              PackedColor(255, 255, 255, int(255 * F.alpha)));
        Text(sz, tx, r.y + (r.h - sz) * 0.5f, on ? Rgba(11, 22, 32, F.alpha) : sc, name);
        if (Clicked(r))
            tab = i;
    }
}

// scrolling list area: returns the first row index shown; wheel when hovered
int Scroll(const Rect& area, float rowH, int rows, float& scroll)
{
    const int visible = std::max(1, int(area.h / rowH));
    const int maxFirst = std::max(0, rows - visible);
    if (Hover(area) && F.wheel != 0)
        scroll -= (F.wheel > 0 ? 3.0f : -3.0f);
    scroll = std::clamp(scroll, 0.0f, (float)maxFirst);
    if (rows > visible)
    {
        // a thin scroll bar
        const float bh = area.h * visible / rows, by = area.y + (area.h - bh) * (scroll / std::max(1, maxFirst));
        Theme::Fill(area.x + area.w - 0.003f * F.ux, by, 0.0025f * F.ux, bh, Line(0.4f));
    }
    return (int)scroll;
}

void DrawLeft(DisplayArcadeMap* d)
{
    const float ux = F.ux;
    if (S.leftK < 0.01f)
        return;
    const float x0 = (kRail - kLeft * (1 - S.leftK)) * ux, w = kLeft * ux, y0 = kTop, h = 1 - kTop - kStatus;
    Theme::Fill(x0, y0, w, h, Rgba(11, 13, 10, 0.96f * F.alpha));
    Theme::Fill(x0 + w - 0.0012f, y0, 0.0012f, h, Line(0.18f));
    ArcadeTemplate* t = Tmpl(d);
    const float pad = 0.014f * ux;
    float x = x0 + pad, y = y0 + 0.012f;
    const float iw = w - 2 * pad;
    char key[48];
    snprintf(key, sizeof(key), "STR_OP_ME_TOOL_%d", S.tool + 1);
    Text(0.024f, x, y, Acc(), Loc(key), Title());
    y += 0.036f;
    const int tool = S.tool;
    const bool hasSearch = tool == 0 || tool == 1 || tool == 7 || tool == 8;
    if (hasSearch)
    {
        TextField(Rect{x, y, iw, 0.034f}, S.search[tool], FSearch, Loc("STR_OP_ME_SEARCH"));
        y += 0.042f;
    }
    if (tool == 0)
    {
        static const int sides[5] = {1, 0, 2, 3, 8};
        SideTabs(Rect{x, y, iw, 0.028f}, sides, 5, S.sideTab[0]);
        y += 0.036f;
    }
    else if (tool == 1)
    {
        static const int sides[3] = {1, 0, 2};
        SideTabs(Rect{x, y, iw, 0.028f}, sides, 3, S.sideTab[1]);
        y += 0.036f;
    }
    snprintf(key, sizeof(key), "STR_OP_ME_HINT_%d", tool + 1);
    y += Wrap(0.0145f, x, y, iw, Dim(), Loc(key), 2) + 0.008f;

    const float footer = 0.03f;
    const std::string q = LowerUtf8(S.search[tool]);
    const float rowH = 0.036f;

    if (tool == 0 || tool == 7)
    {
        // units / objects
        static const int sides[5] = {1, 0, 2, 3, 8};
        const int side = tool == 0 ? sides[S.sideTab[0]] : 8;
        std::vector<const VehEntry*> rows;
        std::string lastClass;
        for (const VehEntry& v : Vehicles())
        {
            if (tool == 0)
            {
                if (side == 8)
                {
                    if (v.man || !v.crewed || v.side == 7)
                        continue;
                }
                else if (side == 3)
                {
                    if (!(v.side == 3 || v.side == 7) || !(v.man || v.crewed || v.side == 7))
                        continue;
                }
                else if (v.side != side || !(v.man || v.crewed))
                    continue;
            }
            else if (v.man || v.crewed || v.side == 7)
                continue;
            if (!q.empty() && v.search.find(q) == std::string::npos)
                continue;
            rows.push_back(&v);
        }
        // section headers by vehicle class
        std::vector<std::pair<const VehEntry*, bool>> lines; // entry, isHeader
        for (const VehEntry* v : rows)
        {
            if (v->vlabel != lastClass)
                lines.push_back({v, true}), lastClass = v->vlabel;
            lines.push_back({v, false});
        }
        Rect area{x, y, iw, y0 + h - footer - y};
        const int first = Scroll(area, rowH, (int)lines.size(), S.scroll[tool]);
        float ry = y;
        for (int i = first; i < (int)lines.size() && ry + rowH <= area.y + area.h + 1e-4f; i++)
        {
            const VehEntry* v = lines[i].first;
            if (lines[i].second)
            {
                Text(0.0145f, x + 0.004f * ux, ry + 0.012f, Acc(0.8f), v->vlabel);
                ry += rowH;
                continue;
            }
            Rect r{x, ry + 0.002f, iw - 0.006f * ux, rowH - 0.004f};
            const bool sel = S.armedClass == v->cls;
            if (ListRow(r, sel))
            {
                if (sel)
                    S.armedClass.clear();
                else
                {
                    S.armedClass = v->cls;
                    S.armedSide = tool == 7 || side == 8 ? 8 : (v->side == 7 ? 7 : side);
                }
            }
            const int rowSide = tool == 7 || side == 8 ? 8 : v->side;
            const PackedColor tint = rowSide == 8 ? Sand(F.alpha) : SideInk(rowSide);
            // the tactical symbol the map will show (the fork draws PAA silhouettes here)
            const bool sil = false;
            (void)tint;
            RowSymbol(r.x + 0.022f * ux, r.y + r.h * 0.5f, PY(0.016f), rowSide, v->cls.c_str(), Friendly(t, v->side));
            const float sz = 0.0175f;
            const float tx = sil ? (PX(r.x) + 76) / F.W : r.x + 0.05f * ux;
            Text(sz, tx, r.y + (r.h - sz) * 0.5f, Txt(), Fit(sz, v->name, r.x + r.w - tx - 0.01f * ux));
            ry += rowH;
        }
    }
    else if (tool == 1)
    {
        const auto& gl = Groups(S.sideTab[1]);
        std::vector<int> idx;
        for (int i = 0; i < (int)gl.size(); i++)
            if (q.empty() || gl[i].search.find(q) != std::string::npos)
                idx.push_back(i);
        Rect area{x, y, iw, y0 + h - footer - y - 0.05f};
        const float gh = 0.046f;
        const int first = Scroll(area, gh, (int)idx.size() + 1, S.scroll[1]);
        float ry = y;
        bool headerReady = false, headerCfg = false;
        for (int k = first; k < (int)idx.size() && ry + gh <= area.y + area.h + 1e-4f; k++)
        {
            const GroupEntry& g = gl[idx[k]];
            if (g.ready && !headerReady)
                headerReady = true;
            if (!g.ready && !headerCfg)
            {
                headerCfg = true;
                Text(0.0145f, x + 0.004f * ux, ry + 0.006f, Acc(0.8f), Loc("STR_OP_ME_CFGGROUPS"));
                ry += 0.026f;
            }
            Rect r{x, ry + 0.002f, iw - 0.006f * ux, gh - 0.004f};
            const bool sel = S.armedGroup == idx[k];
            if (ListRow(r, sel))
            {
                S.armedGroup = sel ? -1 : idx[k];
                S.ghostValid = !sel && BuildGroupTemplate(*g.cls, S.ghost);
            }
            // the group's leader symbol with its echelon
            {
                std::string lead;
                for (int u = 0; u < g.cls->GetEntryCount(); u++)
                    if (g.cls->GetEntry(u).IsClass())
                    {
                        lead = (const char*)RString(g.cls->GetEntry(u).ReadValue("vehicle", RString()));
                        break;
                    }
                Sym::Style st;
                st.fill = Sym::SideColor(kGroupSideIds[S.sideTab[1]]);
                st.echelon = Sym::EchelonFor(g.units);
                Sym::Draw(PX(r.x + 0.024f * ux), PY(r.y + r.h * 0.58f), PY(0.016f),
                          Friendly(t, kGroupSideIds[S.sideTab[1]]) ? Sym::Affil::Friend : Sym::Affil::Hostile,
                          Sym::Classify(lead.c_str()), st);
            }
            const float sz = 0.0175f;
            Text(sz, r.x + 0.052f * ux, r.y + 0.004f, Txt(), Fit(sz, g.name, r.w - (g.ready ? 0.12f : 0.06f) * ux));
            Text(0.0135f, r.x + 0.052f * ux, r.y + 0.024f, Dim(),
                 Fit(0.0135f, g.ready ? g.desc : g.meta, r.w - 0.06f * ux));
            if (g.ready)
                Text(0.0135f, r.x + r.w - 0.008f * ux - TextW(0.0135f, g.meta), r.y + 0.005f, Sand(0.8f * F.alpha),
                     g.meta);
            ry += gh;
        }
        // rotation for the placement
        const float by = y0 + h - footer - 0.044f;
        char rot[64];
        snprintf(rot, sizeof(rot), "%s %d°", Loc("STR_OP_ME_ROTATE").c_str(), S.placeRot);
        if (Button(Rect{x, by, iw, 0.036f}, rot, BtnStyle(), 0.0165f))
            S.placeRot = (S.placeRot + 45) % 360;
    }
    else if (tool == 8)
    {
        // templates
        if (!S.templatesLoaded)
        {
            S.templates = Ops::ListTemplates();
            S.templatesLoaded = true;
        }
        const auto rows = TemplateRows();
        const float formH = S.tplForm ? 0.20f : 0.0f;
        const float ctrlH = 0.10f;
        Rect area{x, y, iw, y0 + h - footer - y - ctrlH - formH - 0.01f};
        const float th = 0.064f;
        std::vector<int> shown;
        for (int i = 0; i < (int)rows.size(); i++)
        {
            std::string name, meta;
            if (rows[i].mine)
                name = S.templates[rows[i].index].name + " " + S.templates[rows[i].index].description;
            else
                name = Groups(rows[i].index / 100)[rows[i].index % 100].search;
            if (q.empty() || LowerUtf8(name).find(q) != std::string::npos)
                shown.push_back(i);
        }
        const int first = Scroll(area, th, (int)shown.size(), S.scroll[8]);
        float ry = y;
        if (S.templates.empty() && q.empty() && first == 0)
        {
            ry += Wrap(0.0145f, x, ry, iw, Dim(), Loc("STR_OP_ME_TPL_NONE"), 3) + 0.008f;
        }
        bool builtinHeader = false;
        for (int k = first; k < (int)shown.size() && ry + th <= area.y + area.h + 1e-4f; k++)
        {
            const TplRow& row = rows[shown[k]];
            if (!row.mine && !builtinHeader)
            {
                builtinHeader = true;
                Text(0.0145f, x + 0.004f * ux, ry + 0.006f, Acc(0.8f), Loc("STR_OP_ME_TPL_BUILTIN"));
                ry += 0.026f;
                if (ry + th > area.y + area.h)
                    break;
            }
            Rect r{x, ry + 0.002f, iw - 0.006f * ux, th - 0.006f};
            const bool sel = S.armedTpl == shown[k];
            if (ListRow(r, sel))
            {
                if (sel)
                    S.armedTpl = -1, S.ghostValid = false;
                else
                    ArmTemplate(shown[k]);
            }
            std::string name, meta, tags;
            int side = -1;
            if (row.mine)
            {
                const Ops::TemplateInfo& ti = S.templates[row.index];
                name = ti.name;
                meta = ti.description;
                if (meta.empty())
                    meta = Fmt("STR_OP_ME_TPL_SUM", ti.sum.men, ti.sum.vehicles, ti.sum.waypoints, ti.sum.triggers,
                               ti.sum.markers);
                side = ti.side;
                std::string sn;
                SideName(side, sn);
                tags = (side >= 0 ? sn : Loc("STR_OP_ME_ANYSIDE")) + " · " + Loc("STR_OP_ME_MINE") + " · " + ti.created;
            }
            else
            {
                const GroupEntry& g = Groups(row.index / 100)[row.index % 100];
                name = g.name;
                meta = g.desc;
                side = kGroupSideIds[row.index / 100];
                SideName(side, tags);
                tags += " · " + g.meta;
            }
            Text(0.0175f, r.x + 0.008f * ux, r.y + 0.004f, Txt(), Fit(0.0175f, name, r.w - 0.016f * ux));
            Text(0.0135f, r.x + 0.008f * ux, r.y + 0.024f, Sand(0.85f * F.alpha),
                 Fit(0.0135f, meta, r.w - 0.016f * ux));
            Text(0.0125f, r.x + 0.008f * ux, r.y + 0.041f, side >= 0 ? SideInk(side, 0.9f) : Dim(),
                 Fit(0.0125f, tags, r.w - 0.016f * ux));
            ry += th;
        }
        // placement controls
        float cy = y0 + h - footer - ctrlH - formH;
        {
            const float bw = (iw - 0.006f * ux) / 3;
            char b1[64], b3[64];
            snprintf(b1, sizeof(b1), "%s %d°", Loc("STR_OP_ME_ROT_R").c_str(), S.placeRot);
            std::string b2;
            if (S.tplSide < 0)
                b2 = Loc("STR_OP_ME_SIDE_ASIS");
            else
                SideName(S.tplSide, b2);
            snprintf(b3, sizeof(b3), "%s ±%d", Loc("STR_OP_ME_SPREAD").c_str(), S.tplSpread);
            if (Button(Rect{x, cy, bw, 0.032f}, b1, BtnStyle(), 0.015f))
                S.placeRot = (S.placeRot + 45) % 360;
            if (Button(Rect{x + bw + 0.003f * ux, cy, bw, 0.032f}, b2, BtnStyle(), 0.015f))
                S.tplSide = S.tplSide < 0 ? 1 : S.tplSide == 1 ? 0 : S.tplSide == 0 ? 2 : -1;
            if (Button(Rect{x + 2 * (bw + 0.003f * ux), cy, bw, 0.032f}, b3, BtnStyle(), 0.015f))
                S.tplSpread = S.tplSpread == 0 ? 25 : S.tplSpread == 25 ? 50 : S.tplSpread == 50 ? 100 : 0;
            cy += 0.038f;
            const Sel s = Selection(t);
            BtnStyle a;
            a.accent = true;
            a.enabled = s.count > 0;
            const auto rowsNow = TemplateRows();
            const bool mineArmed = S.armedTpl >= 0 && S.armedTpl < (int)rowsNow.size() && rowsNow[S.armedTpl].mine;
            const float delW = mineArmed ? 0.09f * ux : 0;
            if (Button(Rect{x, cy, iw - delW - (mineArmed ? 0.004f * ux : 0), 0.04f}, Loc("STR_OP_ME_TPL_SAVESEL"), a,
                       0.0175f))
            {
                const Ops::Summary sum = [&]
                {
                    ArcadeTemplate tmp;
                    Ops::ExtractSelection(*t, tmp);
                    return Ops::Summarize(tmp);
                }();
                S.tplForm = false;
                S.modal = MTplSave;
                S.tplParts = 31;
                S.tplName = Fmt("STR_OP_ME_TPL_DEFNAME", sum.men + sum.vehicles);
                S.tplDesc = Fmt("STR_OP_ME_TPL_SUM", sum.men, sum.vehicles, sum.waypoints, sum.triggers, sum.markers);
                S.focus = FTplName;
            }
            if (mineArmed)
            {
                BtnStyle dz;
                dz.danger = true;
                if (Button(Rect{x + iw - delW, cy, delW, 0.04f}, Loc("STR_OP_ME_DELETE"), dz, 0.016f))
                {
                    Ops::DeleteTemplate(S.templates[rowsNow[S.armedTpl].index].file);
                    S.armedTpl = -1;
                    S.ghostValid = false;
                    S.templatesLoaded = false;
                }
            }
            cy += 0.046f;
        }
        if (S.tplForm)
        {
            Rect fr{x, cy, iw, formH - 0.008f};
            Fill(fr, Rgba(232, 137, 47, 0.08f * F.alpha));
            Border(fr, Acc(0.6f));
            float fy = cy + 0.008f;
            Text(0.0145f, x + 0.008f * ux, fy, Dim(), Loc("STR_OP_ME_TPL_NAME"));
            fy += 0.02f;
            TextField(Rect{x + 0.008f * ux, fy, iw - 0.016f * ux, 0.032f}, S.tplName, FTplName, "");
            fy += 0.038f;
            Text(0.0145f, x + 0.008f * ux, fy, Dim(), Loc("STR_OP_ME_TPL_DESC"));
            fy += 0.02f;
            TextField(Rect{x + 0.008f * ux, fy, iw - 0.016f * ux, 0.032f}, S.tplDesc, FTplDesc, "");
            fy += 0.04f;
            const float bw = (iw - 0.02f * ux) / 2;
            BtnStyle a;
            a.accent = true;
            if (Button(Rect{x + 0.008f * ux, fy, bw, 0.034f}, Loc("STR_OP_ME_SAVE"), a, 0.0175f))
            {
                ArcadeTemplate tmp;
                if (Ops::ExtractSelection(*t, tmp) && !Ops::SaveTemplate(tmp, S.tplName, S.tplDesc).empty())
                {
                    Toast(Fmt("STR_OP_ME_TPL_SAVED", S.tplName.c_str()));
                    S.templatesLoaded = false;
                }
                else
                    Toast(Loc("STR_OP_ME_TPL_FAIL"));
                S.tplForm = false;
                S.focus = FNone;
            }
            if (Button(Rect{x + 0.012f * ux + bw, fy, bw, 0.034f}, Loc("STR_OP_ME_CANCEL"), BtnStyle(), 0.0175f))
                S.tplForm = false, S.focus = FNone;
        }
        Wrap(0.0125f, x, y0 + h - footer - 0.004f, iw, Dim(0.8f), Loc("STR_OP_ME_TPL_FOOT"), 2);
        return;
    }
    else
    {
        // triggers / waypoints / synchronisations / markers / strikes: what the mission has
        struct Item
        {
            std::string name, meta;
            int kind, g, i; // kind 0 trigger, 1 group, 2 marker, 3 strike, 4 sync
            Vector3 pos;
            int side;
        };
        std::vector<Item> items;
        if (tool == 2)
        {
            auto add = [&](const ArcadeSensorInfo& s, int g, int i, int n)
            {
                Item it;
                it.name = s.text.GetLength()   ? (const char*)s.text
                          : s.name.GetLength() ? (const char*)s.name
                                               : Fmt("STR_OP_ME_TRIGN", n);
                char m[96];
                snprintf(m, sizeof(m), "%s %.0f m", s.rectangular ? "[ ]" : "R", std::max(s.a, s.b));
                it.meta = m;
                it.kind = 0, it.g = g, it.i = i, it.pos = s.position, it.side = -1;
                items.push_back(it);
            };
            int n = 1;
            for (int i = 0; i < t->sensors.Size(); i++)
                add(t->sensors[i], -1, i, n++);
            for (int g = 0; g < t->groups.Size(); g++)
                for (int i = 0; i < t->groups[g].sensors.Size(); i++)
                    add(t->groups[g].sensors[i], g, i, n++);
        }
        else if (tool == 3 || tool == 4)
        {
            for (int g = 0; g < t->groups.Size(); g++)
            {
                const ArcadeGroupInfo& gi = t->groups[g];
                if (gi.units.Size() == 0)
                    continue;
                int leader = 0;
                for (int j = 0; j < gi.units.Size(); j++)
                    if (gi.units[j].leader)
                        leader = j;
                int syncs = 0;
                for (int j = 0; j < gi.waypoints.Size(); j++)
                    syncs += gi.waypoints[j].synchronizations.Size();
                if (tool == 4 && syncs == 0)
                    continue;
                Item it;
                it.name = Fmt("STR_OP_ME_GROUPN", g + 1) + " · " + CfgName(gi.units[leader].vehicle);
                it.meta = tool == 3 ? Fmt("STR_OP_ME_NWP", gi.waypoints.Size()) : Fmt("STR_OP_ME_NSYNC", syncs);
                it.kind = 1, it.g = g, it.i = leader, it.pos = gi.units[leader].position, it.side = gi.side;
                items.push_back(it);
            }
        }
        else if (tool == 5)
        {
            for (int i = 0; i < t->markers.Size(); i++)
            {
                const ArcadeMarkerInfo& m = t->markers[i];
                Item it;
                it.name = m.text.GetLength() ? (const char*)Localize(m.text) : (const char*)m.name;
                it.meta = (const char*)m.type;
                it.kind = 2, it.g = -1, it.i = i, it.pos = m.position, it.side = -1;
                items.push_back(it);
            }
        }
        Rect area{x, y, iw, y0 + h - footer - y - (tool == 2 ? 0.05f : 0.0f)};
        const int first = Scroll(area, rowH, (int)items.size(), S.scroll[tool]);
        float ry = y;
        if (items.empty())
            Text(0.0145f, x, ry, Dim(0.8f), Fit(0.0145f, Loc("STR_OP_ME_EMPTYLIST"), iw));
        const Sel s = Selection(t);
        for (int k = first; k < (int)items.size() && ry + rowH <= area.y + area.h + 1e-4f; k++)
        {
            const Item& it = items[k];
            Rect r{x, ry + 0.002f, iw - 0.006f * ux, rowH - 0.004f};
            bool sel = false;
            if (it.kind == 0)
                sel = s.sensor && s.sg == it.g && s.si == it.i;
            else if (it.kind == 1)
                sel = s.unit && s.ug == it.g;
            else if (it.kind == 2)
                sel = s.marker && s.mi == it.i;
            if (ListRow(r, sel))
            {
                if (it.kind == 1)
                    SelectGroup(d, it.g, true);
                else
                {
                    t->ClearSelection();
                    if (it.kind == 0)
                    {
                        (it.g >= 0 ? t->groups[it.g].sensors[it.i] : t->sensors[it.i]).selected = true;
                        d->_map->_infoClick._type = signArcadeSensor;
                        d->_map->_infoClick._indexGroup = it.g;
                        d->_map->_infoClick._index = it.i;
                    }
                    else if (it.kind == 2)
                    {
                        t->markers[it.i].selected = true;
                        d->_map->_infoClick._type = signArcadeMarker;
                        d->_map->_infoClick._index = it.i;
                    }
                    CenterOn(d, it.pos);
                }
            }
            const PackedColor dot = it.side >= 0 ? SideInk(it.side) : Acc();
            Theme::Fill(r.x + 0.008f * ux, r.y + r.h * 0.5f - 0.005f, 0.01f * ux, 0.01f, dot);
            const float sz = 0.0170f;
            const float mw = TextW(0.0135f, it.meta);
            Text(sz, r.x + 0.026f * ux, r.y + (r.h - sz) * 0.5f, Txt(), Fit(sz, it.name, r.w - 0.04f * ux - mw));
            Text(0.0135f, r.x + r.w - 0.008f * ux - mw, r.y + (r.h - 0.0135f) * 0.5f, Dim(), it.meta);
            ry += rowH;
        }
        if (tool == 2)
        {
            if (Button(Rect{x, y0 + h - footer - 0.044f, iw, 0.036f}, Loc("STR_OP_ME_TIMELINE"), BtnStyle(), 0.0165f))
                S.modal = S.modal == MTimeline ? MNone : MTimeline;
        }
    }
    snprintf(key, sizeof(key), "STR_OP_ME_FOOT_%d", tool + 1);
    Wrap(0.0125f, x, y0 + h - footer - 0.004f, iw, Dim(0.8f), Loc(key), 2);
}

// ---- right: mission tree + inspector
struct TreeRow
{
    int kind; // 0 side header, 1 group, 2 unit, 3 section header, 4 empty vehicle, 5 trigger, 6 marker, 7 strike
    int side, g, i;
    std::string name, meta;
    float indent;
    bool selected;
};
void BuildTree(ArcadeTemplate* t, std::vector<TreeRow>& rows)
{
    rows.clear();
    static const int sideOrder[5] = {1, 0, 2, 3, 7};
    for (int so : sideOrder)
    {
        bool any = false;
        int count = 0;
        for (int g = 0; g < t->groups.Size(); g++)
            if ((int)t->groups[g].side == so)
                any = true, count += t->groups[g].units.Size();
        if (!any)
            continue;
        TreeRow h{0, so, -1, -1, "", std::to_string(count), 0, false};
        SideName(so, h.name);
        rows.push_back(h);
        for (int g = 0; g < t->groups.Size(); g++)
        {
            const ArcadeGroupInfo& gi = t->groups[g];
            if ((int)gi.side != so || gi.units.Size() == 0)
                continue;
            int leader = 0;
            bool sel = false;
            for (int j = 0; j < gi.units.Size(); j++)
            {
                if (gi.units[j].leader)
                    leader = j;
                sel = sel || gi.units[j].selected;
            }
            const ArcadeUnitInfo& lu = gi.units[leader];
            TreeRow r{1, so, g, leader, "", "", 1, false};
            r.name = Fmt("STR_OP_ME_GROUPN", g + 1) + " · " +
                     (lu.name.GetLength() ? std::string((const char*)lu.name) : CfgName(lu.vehicle));
            r.meta = std::to_string(gi.units.Size());
            if (lu.player != APNonplayable)
                r.meta = "* " + r.meta;
            rows.push_back(r);
            if (sel || S.expandedGroups.count(g))
                for (int j = 0; j < gi.units.Size(); j++)
                {
                    const ArcadeUnitInfo& u = gi.units[j];
                    TreeRow ur{2, so, g, j, CfgName(u.vehicle), (const char*)u.name, 2, u.selected};
                    if (u.player == APPlayerCommander || u.player == APPlayerDriver || u.player == APPlayerGunner)
                        ur.meta = Loc("STR_OP_ME_PLAYER");
                    else if (u.player != APNonplayable && ur.meta.empty())
                        ur.meta = Loc("STR_OP_ME_PLAYABLE");
                    rows.push_back(ur);
                }
        }
    }
    auto section = [&](const char* key, int n, bool& expanded, int kind)
    {
        if (n == 0)
            return false;
        TreeRow h{3, -1, kind, -1, Loc(key), std::to_string(n), 0, false};
        rows.push_back(h);
        return expanded;
    };
    if (section("STR_OP_ME_T_EMPTY", t->emptyVehicles.Size(), S.expandEmpty, 4))
        for (int i = 0; i < t->emptyVehicles.Size(); i++)
            rows.push_back(TreeRow{4, 8, -1, i, CfgName(t->emptyVehicles[i].vehicle),
                                   (const char*)t->emptyVehicles[i].name, 1, t->emptyVehicles[i].selected});
    int trig = t->sensors.Size();
    for (int g = 0; g < t->groups.Size(); g++)
        trig += t->groups[g].sensors.Size();
    if (section("STR_OP_ME_T_TRIGGERS", trig, S.expandTriggers, 5))
    {
        int n = 1;
        for (int i = 0; i < t->sensors.Size(); i++, n++)
        {
            const ArcadeSensorInfo& s = t->sensors[i];
            rows.push_back(TreeRow{5, -1, -1, i,
                                   s.text.GetLength()   ? (const char*)s.text
                                   : s.name.GetLength() ? (const char*)s.name
                                                        : Fmt("STR_OP_ME_TRIGN", n),
                                   "", 1, s.selected});
        }
        for (int g = 0; g < t->groups.Size(); g++)
            for (int i = 0; i < t->groups[g].sensors.Size(); i++, n++)
            {
                const ArcadeSensorInfo& s = t->groups[g].sensors[i];
                rows.push_back(TreeRow{5, -1, g, i,
                                       s.text.GetLength() ? (const char*)s.text : Fmt("STR_OP_ME_TRIGN", n),
                                       Fmt("STR_OP_ME_GROUPN", g + 1), 1, s.selected});
            }
    }
    if (section("STR_OP_ME_T_MARKERS", t->markers.Size(), S.expandMarkers, 6))
        for (int i = 0; i < t->markers.Size(); i++)
            rows.push_back(TreeRow{6, -1, -1, i, (const char*)t->markers[i].name, (const char*)t->markers[i].type, 1,
                                   t->markers[i].selected});
}

std::string RankName(Rank r)
{
    static const char* keys[] = {"STR_OP_ME_RANK0", "STR_OP_ME_RANK1", "STR_OP_ME_RANK2", "STR_OP_ME_RANK3",
                                 "STR_OP_ME_RANK4", "STR_OP_ME_RANK5", "STR_OP_ME_RANK6"};
    const int i = std::clamp((int)r, 0, 6);
    return Loc(keys[i]);
}
std::string ControlName(ArcadeUnitPlayer p)
{
    switch (p)
    {
        case APNonplayable:
            return Loc("STR_OP_ME_AI");
        case APPlayerCommander:
        case APPlayerDriver:
        case APPlayerGunner:
            return Loc("STR_OP_ME_PLAYER");
        default:
            return Loc("STR_OP_ME_PLAYABLE");
    }
}
std::string GridText(Vector3Par p)
{
    char grid[32] = {};
    PositionToAA11(p, grid);
    char buf[96];
    snprintf(buf, sizeof(buf), "%s · %.0f / %.0f", grid, p.X(), p.Z());
    return buf;
}

void DrawRight(DisplayArcadeMap* d)
{
    const float ux = F.ux;
    if (S.rightK < 0.01f)
        return;
    const float w = kRight * ux, x0 = 1 - w * S.rightK, y0 = kTop, h = 1 - kTop - kStatus;
    Theme::Fill(x0, y0, w, h, Rgba(11, 13, 10, 0.96f * F.alpha));
    Theme::Fill(x0, y0, 0.0012f, h, Line(0.18f));
    ArcadeTemplate* t = Tmpl(d);
    const float pad = 0.014f * ux;
    const float x = x0 + pad, iw = w - 2 * pad;
    const float treeH = h * 0.48f;
    Text(0.024f, x, y0 + 0.012f, Acc(), Loc("STR_OP_ME_MISSION"), Title());
    {
        const Ops::Summary sum = Ops::Summarize(*t);
        Text(0.0135f, x + TextW(0.024f, Loc("STR_OP_ME_MISSION"), Title()) + 0.012f * ux, y0 + 0.020f, Dim(),
             Fmt("STR_OP_ME_MSUM", sum.men, sum.vehicles, sum.groups, sum.triggers));
    }
    std::vector<TreeRow> rows;
    BuildTree(t, rows);
    const float rowH = 0.030f;
    Rect area{x, y0 + 0.048f, iw, treeH - 0.052f};
    const int first = Scroll(area, rowH, (int)rows.size(), S.treeScroll);
    float ry = area.y;
    const Sel s = Selection(t);
    for (int k = first; k < (int)rows.size() && ry + rowH <= area.y + area.h + 1e-4f; k++)
    {
        const TreeRow& r = rows[k];
        Rect rr{x, ry, iw - 0.006f * ux, rowH - 0.002f};
        bool sel = r.selected;
        if (r.kind == 1)
            sel = s.unit && s.ug == r.g;
        const bool hv = Hover(rr);
        if (sel)
            Fill(rr, Rgba(232, 137, 47, 0.18f * F.alpha));
        else if (hv)
            Fill(rr, Rgba(216, 201, 160, 0.08f * F.alpha));
        const float ix = x + 0.010f * ux + r.indent * 0.016f * ux;
        const bool header = r.kind == 0 || r.kind == 3;
        if (r.kind == 1 || r.kind == 3)
        {
            const bool open = r.kind == 1 ? (S.expandedGroups.count(r.g) || sel)
                              : r.g == 4  ? S.expandEmpty
                              : r.g == 5  ? S.expandTriggers
                              : r.g == 6  ? S.expandMarkers
                                          : S.expandStrikes;
            if (open)
                TriDown(ix - 0.006f * ux, ry + rowH * 0.5f, PY(0.0045f), Sand(F.alpha));
            else
                TriRight(ix - 0.006f * ux, ry + rowH * 0.5f, PY(0.0045f), Sand(F.alpha));
        }
        const PackedColor dot = r.side >= 0 ? SideInk(r.side == 7 ? 8 : r.side) : Acc();
        Theme::Fill(ix + 0.004f * ux, ry + rowH * 0.5f - 0.0045f, 0.009f * ux, 0.009f, dot);
        const float sz = header ? 0.0170f : 0.0165f;
        const float mw = TextW(0.0130f, r.meta);
        Text(sz, ix + 0.02f * ux, ry + (rowH - sz) * 0.5f, header ? Acc() : Txt(),
             Fit(sz, r.name, x + iw - ix - 0.04f * ux - mw));
        Text(0.0130f, x + iw - 0.012f * ux - mw, ry + (rowH - 0.0130f) * 0.5f, Dim(), r.meta);
        if (Clicked(rr))
        {
            const bool dbl = S.lastRowClick == k && Glob.uiTime.Diff(S.lastRowTime) < 0.4f;
            S.lastRowClick = k;
            S.lastRowTime = Glob.uiTime;
            switch (r.kind)
            {
                case 1:
                    if (S.expandedGroups.count(r.g) && sel)
                        S.expandedGroups.erase(r.g);
                    else
                        S.expandedGroups.insert(r.g);
                    SelectGroup(d, r.g, true);
                    break;
                case 2:
                    SelectUnit(d, r.g, r.i, true);
                    if (dbl)
                        OpenUnit(d, r.g, r.i);
                    break;
                case 3:
                    (r.g == 4   ? S.expandEmpty
                     : r.g == 5 ? S.expandTriggers
                     : r.g == 6 ? S.expandMarkers
                                : S.expandStrikes) ^= true;
                    break;
                case 4:
                    SelectUnit(d, -1, r.i, true);
                    if (dbl)
                        OpenUnit(d, -1, r.i);
                    break;
                case 5:
                {
                    t->ClearSelection();
                    ArcadeSensorInfo& si = r.g >= 0 ? t->groups[r.g].sensors[r.i] : t->sensors[r.i];
                    si.selected = true;
                    d->_map->_infoClick._type = signArcadeSensor;
                    d->_map->_infoClick._indexGroup = r.g;
                    d->_map->_infoClick._index = r.i;
                    CenterOn(d, si.position);
                    if (dbl)
                        OpenSelected(d, Selection(t));
                    break;
                }
                case 6:
                    t->ClearSelection();
                    t->markers[r.i].selected = true;
                    CenterOn(d, t->markers[r.i].position);
                    if (dbl)
                        OpenSelected(d, Selection(t));
                    break;
                default:
                    break;
            }
        }
        ry += rowH;
    }
    if (rows.empty())
        Text(0.0145f, x, area.y, Dim(0.8f), Fit(0.0145f, Loc("STR_OP_ME_EMPTYMISSION"), iw));

    // ---- inspector
    const float iy0 = y0 + treeH;
    Theme::Fill(x0, iy0, w, 0.0012f, Line(0.18f));
    float y = iy0 + 0.012f;
    Text(0.024f, x, y, Acc(), Loc("STR_OP_ME_SELECTED"), Title());
    y += 0.038f;
    const Sel sel = Selection(t);
    auto rowKV = [&](const std::string& k, const std::string& v)
    {
        Text(0.0160f, x, y, Dim(), k);
        Text(0.0160f, x + iw * 0.42f, y, Txt(), Fit(0.0160f, v, iw * 0.58f));
        y += 0.024f;
    };
    auto pct = [](float v)
    {
        char b[16];
        snprintf(b, sizeof(b), "%d %%", int(v * 100 + 0.5f));
        return std::string(b);
    };
    if (sel.count == 0)
    {
        y += Wrap(0.0155f, x, y, iw, Dim(), Loc("STR_OP_ME_NOSEL"), 2) + 0.006f;
        Wrap(0.0140f, x, y, iw, Dim(0.85f), Loc("STR_OP_ME_NOSEL2"), 4);
        return;
    }
    bool canSettings = true;
    if (sel.count > 1 && !(sel.unit && sel.count > 1 && false))
    {
        Text(0.026f, x, y, Txt(), Fmt("STR_OP_ME_NSEL", sel.count), Title());
        y += 0.036f;
        const Ops::Summary sum = [&]
        {
            ArcadeTemplate tmp;
            Ops::ExtractSelection(*t, tmp);
            return Ops::Summarize(tmp);
        }();
        Text(
            0.0150f, x, y, Sand(0.85f * F.alpha),
            Fit(0.015f, Fmt("STR_OP_ME_TPL_SUM", sum.men, sum.vehicles, sum.waypoints, sum.triggers, sum.markers), iw));
        y += 0.03f;
        if (sel.unit)
        {
            rowKV(Loc("STR_OP_ME_K_FIRST"), CfgName(sel.unit->vehicle));
            rowKV(Loc("STR_OP_ME_K_POS"), GridText(sel.unit->position));
        }
        canSettings = sel.unit != nullptr;
    }
    else if (sel.unit)
    {
        const ArcadeUnitInfo& u = *sel.unit;
        std::string title = CfgName(u.vehicle);
        Text(0.026f, x, y, Txt(), Fit(0.026f, title, iw, Title()), Title());
        y += 0.034f;
        std::string sub;
        SideName(u.side, sub);
        if (sel.ug >= 0)
            sub = Fmt("STR_OP_ME_GROUPN", sel.ug + 1) + " · " + Fmt("STR_OP_ME_UNITN", sel.ui + 1) + " · " + sub;
        if (u.name.GetLength())
            sub += " · " + std::string((const char*)u.name);
        Text(0.0150f, x, y, Sand(0.85f * F.alpha), Fit(0.015f, sub, iw));
        y += 0.03f;
        if (u.side != TEmpty)
        {
            rowKV(Loc("STR_OP_ME_K_RANK"), RankName(u.rank));
            rowKV(Loc("STR_OP_ME_K_CTRL"), ControlName(u.player));
            char sk[16];
            snprintf(sk, sizeof(sk), "%.2f", u.skill);
            rowKV(Loc("STR_OP_ME_K_SKILL"), sk);
        }
        rowKV(Loc("STR_OP_ME_K_STATE"), pct(u.health) + " · " + pct(u.fuel) + " · " + pct(u.ammo));
        rowKV(Loc("STR_OP_ME_K_POS"), GridText(u.position));
        char az[32];
        snprintf(az, sizeof(az), "%.0f°", u.azimut);
        rowKV(Loc("STR_OP_ME_K_AZ"), az);
        if (u.presence < 0.999f || u.presenceCondition.GetLength())
            rowKV(Loc("STR_OP_ME_K_PRES"), pct(u.presence));
        if (u.markers.Size() > 0 || u.placement > 0)
        {
            char pl[64];
            snprintf(pl, sizeof(pl), "%d · %.0f m", u.markers.Size(), u.placement);
            rowKV(Loc("STR_OP_ME_K_RANDOM"), pl);
        }
    }
    else if (sel.sensor)
    {
        const ArcadeSensorInfo& s = *sel.sensor;
        Text(0.026f, x, y, Txt(),
             Fit(0.026f, s.text.GetLength() ? (const char*)s.text : Loc("STR_OP_ME_TRIGGER"), iw, Title()), Title());
        y += 0.036f;
        char ab[64];
        snprintf(ab, sizeof(ab), "%.0f x %.0f m", s.a, s.b);
        rowKV(Loc("STR_OP_ME_K_AREA"), ab);
        rowKV(Loc("STR_OP_ME_K_COND"), s.expCond.GetLength() ? (const char*)s.expCond : "this");
        rowKV(Loc("STR_OP_ME_K_ACT"), s.expActiv.GetLength() ? (const char*)s.expActiv : "—");
        char to[64];
        snprintf(to, sizeof(to), "%.0f / %.0f / %.0f s", s.timeoutMin, s.timeoutMid, s.timeoutMax);
        rowKV(Loc("STR_OP_ME_K_TIMEOUT"), to);
        rowKV(Loc("STR_OP_ME_K_SYNC"), std::to_string(s.synchronizations.Size()));
    }
    else if (sel.wp)
    {
        const ArcadeWaypointInfo& w = *sel.wp;
        Text(0.026f, x, y, Txt(), Fmt("STR_OP_ME_WPN", sel.wi + 1), Title());
        y += 0.036f;
        rowKV(Loc("STR_OP_ME_K_GROUP"), Fmt("STR_OP_ME_GROUPN", sel.wg + 1));
        rowKV(Loc("STR_OP_ME_K_POS"), GridText(w.position));
        rowKV(Loc("STR_OP_ME_K_SYNC"), std::to_string(w.synchronizations.Size()));
    }
    else if (sel.marker)
    {
        const ArcadeMarkerInfo& m = *sel.marker;
        Text(0.026f, x, y, Txt(), Fit(0.026f, (const char*)m.name, iw, Title()), Title());
        y += 0.036f;
        rowKV(Loc("STR_OP_ME_K_TEXT"), (const char*)Localize(m.text));
        rowKV(Loc("STR_OP_ME_K_TYPE"), (const char*)m.type);
        rowKV(Loc("STR_OP_ME_K_POS"), GridText(m.position));
    }
    // actions
    y = std::max(y + 0.008f, iy0 + (h - treeH) - 0.11f);
    BtnStyle a;
    a.accent = true;
    a.enabled = canSettings;
    if (Button(Rect{x, y, iw, 0.042f}, Loc("STR_OP_ME_SETTINGS"), a, 0.019f))
        OpenSelected(d, sel);
    y += 0.048f;
    const float bw = (iw - 0.008f * ux) / 3;
    if (Button(Rect{x, y, bw, 0.036f}, Loc("STR_OP_ME_COPY"), BtnStyle(), 0.0165f))
        CopySelection(d);
    BtnStyle j;
    j.active = S.pick == KJoin;
    j.enabled = sel.unit != nullptr && sel.ug >= 0;
    if (Button(Rect{x + bw + 0.004f * ux, y, bw, 0.036f}, Loc("STR_OP_ME_TOGROUP"), j, 0.0165f))
        S.pick = S.pick == KJoin ? KNone : KJoin;
    BtnStyle dz;
    dz.danger = true;
    if (Button(Rect{x + 2 * (bw + 0.004f * ux), y, bw, 0.036f}, Loc("STR_OP_ME_DELETE"), dz, 0.0165f))
        DeleteSelection(d);
}

void DrawStatus(DisplayArcadeMap* d)
{
    const float ux = F.ux;
    const float y = 1 - kStatus;
    Theme::Fill(0, y, 1, kStatus, Rgba(11, 13, 10, 0.98f * F.alpha));
    Theme::Fill(0, y, 1, 0.0014f, Line(0.25f));
    ArcadeTemplate* t = Tmpl(d);
    const float sz = 0.0150f, ty = y + (kStatus - sz) * 0.5f;
    float x = 0.014f * ux;
    // cursor on the map
    if (S.mapRect.In(F.mx, F.my) && d->_map)
    {
        const Vector3 p = d->_map->ScreenToWorld(DrawCoord(Theme::FullToUiX(F.mx), Theme::FullToUiY(F.my)));
        char buf[128];
        char grid[32] = {};
        PositionToAA11(p, grid);
        snprintf(buf, sizeof(buf), "%s %s · %.0f / %.0f m · %s %.0f m", Loc("STR_OP_ME_CURSOR").c_str(), grid, p.X(),
                 p.Z(), Loc("STR_OP_ME_HEIGHT").c_str(), GLOB_LAND->SurfaceY(p.X(), p.Z()));
        Text(sz, x, ty, Sand(0.9f * F.alpha), buf);
    }
    x += 0.42f * ux;
    const Sel s = Selection(t);
    Text(sz, x, ty, Sand(0.9f * F.alpha), Fmt("STR_OP_ME_SELCOUNT", s.count));
    x += 0.13f * ux;
    int errors = 0, warnings = 0;
    for (const auto& is : S.issues)
        (is.severity >= 2 ? errors : warnings)++;
    std::string chk;
    PackedColor cc;
    if (errors + warnings == 0)
        chk = "• " + Loc("STR_OP_ME_CHK_OK"), cc = Rgba(127, 191, 106, F.alpha);
    else
    {
        const auto& first = S.issues.front();
        chk = (errors ? Fmt("STR_OP_ME_CHK_ERR", errors, warnings) : Fmt("STR_OP_ME_CHK_WARN", warnings)) + ": " +
              first.text;
        cc = errors ? Rgba(224, 83, 61, F.alpha) : Rgba(224, 161, 61, F.alpha);
    }
    const float right = 0.22f * ux;
    Rect cr{x, y, 1 - right - x, kStatus};
    if (Hover(cr))
        Fill(cr, Rgba(216, 201, 160, 0.06f * F.alpha));
    Text(sz, x, ty, cc, Fit(sz, chk, cr.w - 0.01f * ux));
    if (Clicked(cr) && errors + warnings > 0)
        S.modal = MIssues;
    // toast / pick hint / version on the right
    std::string r = std::string(Glob.header.worldname) + " · OpenPoseidon";
    if (S.pick == KJoin)
        r = Loc("STR_OP_ME_PICK_JOIN");
    else if (S.pick == KPreview)
        r = Loc("STR_OP_ME_PICK_PREVIEW");
    else if (S.pick == KRuler)
        r = Loc("STR_OP_ME_PICK_RULER");
    else if (!S.toast.empty() && Glob.uiTime.Diff(S.toastTime) < 4.0f)
        r = S.toast;
    r = Fit(sz, r, right - 0.01f * ux);
    Text(sz, 1 - 0.012f * ux - TextW(sz, r), ty, S.pick != KNone ? Acc() : Dim(), r);
}

// ---- the widgets on the map: layers, ruler / zoom, shortcuts
void DrawMapWidgets(DisplayArcadeMap* d)
{
    const float ux = F.ux;
    const Rect& m = S.mapRect;
    S.overMap.clear();
    // layers
    {
        static const char* keys[6] = {"STR_OP_ME_L_GRID",   "STR_OP_ME_L_RELIEF",   "STR_OP_ME_L_FOREST",
                                      "STR_OP_ME_L_ROUTES", "STR_OP_ME_L_TRIGGERS", "STR_OP_ME_L_LABELS"};
        static const int bits[6] = {LGrid, LRelief, LForest, LRoutes, LTriggers, LLabels};
        const float w = 0.16f * ux, rh = 0.026f;
        Rect p{m.x + m.w - w - 0.012f * ux, m.y + 0.012f, w, 0.03f + 6 * rh + 0.008f};
        Fill(p, Rgba(11, 13, 10, 0.9f * F.alpha));
        Border(p, Line(0.25f));
        S.overMap.push_back(p);
        Text(0.0125f, p.x + 0.01f * ux, p.y + 0.008f, Dim(), Loc("STR_OP_ME_LAYERS"));
        for (int i = 0; i < 6; i++)
        {
            Rect r{p.x + 0.006f * ux, p.y + 0.028f + i * rh, w - 0.012f * ux, rh};
            const bool on = (S.layers & bits[i]) != 0;
            const float b = 0.014f;
            Rect box{r.x + 0.004f * ux, r.y + (rh - b) * 0.5f, b * ux, b};
            Border(box, Sand(F.alpha));
            if (on)
                Fill(Rect{box.x + 0.003f * ux, box.y + 0.003f, box.w - 0.006f * ux, box.h - 0.006f}, Acc());
            Text(0.0160f, r.x + 0.026f * ux, r.y + (rh - 0.016f) * 0.5f, Hover(r) ? Txt() : Sand(F.alpha),
                 Loc(keys[i]));
            if (Clicked(r))
            {
                S.layers ^= bits[i];
                SaveUiState();
            }
        }
    }
    // ruler + zoom
    {
        const float bh = 0.036f;
        float xr = m.x + m.w - 0.012f * ux;
        const float y = m.y + m.h - bh - 0.012f;
        auto mb = [&](const std::string& label, bool active, float w)
        {
            Rect r{xr - w, y, w, bh};
            xr -= w + 0.005f * ux;
            Fill(r, active ? Rgba(232, 137, 47, 0.3f * F.alpha) : Rgba(11, 13, 10, 0.9f * F.alpha));
            Border(r, active ? Acc() : Line(0.3f));
            const float sz = label.size() == 1 ? 0.022f : 0.0165f;
            const char* icon = label == "+" ? "act_zoom_in" : label == "-" ? "act_zoom_out" : "act_ruler";
            if (label.size() == 1)
            {
                if (!EditorIcons::Draw(icon, PX(r.x + r.w * 0.5f), PY(r.y + bh * 0.5f), PY(bh) * 0.6f, Txt()))
                    Text(sz, r.x + (r.w - TextW(sz, label)) * 0.5f, r.y + (bh - sz) * 0.5f, Txt(), label);
            }
            else
            {
                const float ip = PY(bh) * 0.55f;
                const bool ic = EditorIcons::Draw(icon, PX(r.x) + ip * 0.5f + 8, PY(r.y + bh * 0.5f), ip, Txt());
                const float tx = ic ? (PX(r.x) + ip + 12) / F.W : r.x + (r.w - TextW(sz, label)) * 0.5f;
                Text(sz, tx, r.y + (bh - sz) * 0.5f, Txt(), label);
            }
            S.overMap.push_back(r);
            return Clicked(r);
        };
        if (mb("-", false, 0.036f * ux) && d->_map)
        {
            const Vector3 c = d->_map->GetCenter();
            d->_map->SetScale(std::min(d->_map->GetScale() * 1.5f, 1.0f));
            static_cast<CStaticMap*>(d->_map)->Center(c);
        }
        if (mb("+", false, 0.036f * ux) && d->_map)
        {
            const Vector3 c = d->_map->GetCenter();
            d->_map->SetScale(d->_map->GetScale() / 1.5f);
            static_cast<CStaticMap*>(d->_map)->Center(c);
        }
        const std::string rl = Loc("STR_OP_ME_RULER");
        if (mb(rl, S.pick == KRuler, TextW(0.0165f, rl) + 0.045f * ux))
        {
            S.pick = S.pick == KRuler ? KNone : KRuler;
            S.rulerHasA = S.rulerHasB = false;
        }
    }
    // shortcuts
    {
        const std::string s = Loc("STR_OP_ME_SHORTCUTS");
        const float sz = 0.0135f;
        const float w = std::min(TextW(sz, s) + 0.02f * ux, m.w * 0.62f);
        Rect r{m.x + 0.012f * ux, m.y + m.h - 0.036f - 0.012f, w, 0.030f};
        Fill(r, Rgba(11, 13, 10, 0.88f * F.alpha));
        Text(sz, r.x + 0.01f * ux, r.y + (r.h - sz) * 0.5f, Sand(0.9f * F.alpha), Fit(sz, s, w - 0.02f * ux));
    }
}

// ---- popups
void DrawPopups(DisplayArcadeMap* d)
{
    if (S.popup == PNone)
        return;
    F.popupLayer = true;
    const float ux = F.ux;
    struct Item
    {
        std::string label;
        int id;
        bool enabled;
    };
    std::vector<Item> items;
    if (S.popup == PSave)
    {
        items.push_back({Loc("STR_OP_ME_SAVE_QUICK"), 1, true});
        items.push_back({Loc("STR_OP_ME_SAVE_AS"), 2, true});
        IControl* merge = d->GetCtrl(IDC_ARCMAP_MERGE);
        items.push_back({Loc("STR_OP_ME_MERGE"), 3, merge != nullptr});
    }
    else if (S.popup == PPreview)
        items.push_back({Loc("STR_OP_ME_PREVIEW_HERE"), 10, true});
    else
    {
        items.push_back({d->_advanced ? Loc("STR_OP_ME_MODE_ADV") : Loc("STR_OP_ME_MODE_EASY"), 20, true});
        items.push_back({(d->_map && d->_map->IsShowingIds() ? "• " : "   ") + Loc("STR_OP_ME_SHOWIDS"), 21, true});
        items.push_back({(d->_map && !d->_map->IsShowingScale() ? "• " : "   ") + Loc("STR_OP_ME_TEXTURES"), 22, true});
        items.push_back({Loc("STR_OP_ME_SLOTS"), 23, true});
        items.push_back({Loc("STR_OP_ME_TIMELINE"), 24, true});
        items.push_back({Loc("STR_OP_ME_PASTE"), 25, true});
        IControl* cont = d->GetCtrl(IDC_ARCMAP_CONTINUE);
        if (cont && cont->IsVisible())
            items.push_back({Loc("STR_OP_ME_CONTINUE"), 26, true});
        items.push_back({Loc("STR_OP_ME_CLEAR"), 27, true});
    }
    const float ih = 0.036f;
    Rect p = S.popupRect;
    p.h = items.size() * ih + 0.012f;
    if (S.popup == PMore)
        p.x = std::max(0.0f, p.x - p.w * 0.5f);
    p.x = std::min(p.x, 1 - p.w - 0.004f);
    S.popupRect = p;
    Fill(p, Rgba(16, 18, 15, 0.98f * F.alpha));
    Border(p, Acc(0.6f));
    S.overMap.push_back(p);
    for (size_t i = 0; i < items.size(); i++)
    {
        Rect r{p.x + 0.004f * ux, p.y + 0.006f + i * ih, p.w - 0.008f * ux, ih};
        const bool hv = Hover(r);
        if (hv && items[i].enabled)
            Fill(r, Rgba(232, 137, 47, 0.2f * F.alpha));
        Text(0.0175f, r.x + 0.01f * ux, r.y + (ih - 0.0175f) * 0.5f, items[i].enabled ? Txt() : Dim(),
             Fit(0.0175f, items[i].label, r.w - 0.02f * ux));
        if (items[i].enabled && Clicked(r))
        {
            S.popup = PNone;
            Theme::DialogUi dialogUi;
            switch (items[i].id)
            {
                case 1:
                    QuickSave(d);
                    break;
                case 2:
                    d->OnButtonClicked(IDC_ARCMAP_SAVE);
                    break;
                case 3:
                    d->OnButtonClicked(IDC_ARCMAP_MERGE);
                    break;
                case 10:
                    S.pick = KPreview;
                    break;
                case 20:
                    d->OnButtonClicked(IDC_ARCMAP_DIFF);
                    break;
                case 21:
                    d->OnButtonClicked(IDC_ARCMAP_IDS);
                    break;
                case 22:
                    d->OnButtonClicked(IDC_ARCMAP_TEXTURES);
                    break;
                case 23:
                    S.modal = MSlots;
                    break;
                case 24:
                    S.modal = MTimeline;
                    break;
                case 25:
                    Paste(d);
                    break;
                case 26:
                    d->OnButtonClicked(IDC_ARCMAP_CONTINUE);
                    break;
                case 27:
                    d->OnButtonClicked(IDC_ARCMAP_CLEAR);
                    break;
                default:
                    break;
            }
            break;
        }
    }
    F.popupLayer = false;
}

// ---- modal panels over the map
void DrawModal(DisplayArcadeMap* d)
{
    if (S.modal == MNone)
        return;
    F.popupLayer = true;
    const float ux = F.ux;
    const Rect& m = S.mapRect;
    Rect p{m.x + m.w * 0.06f, m.y + 0.04f, m.w * 0.88f, m.h * 0.80f};
    S.modalRect = p;
    S.overMap.push_back(p);
    Fill(p, Rgba(12, 14, 11, 0.97f * F.alpha));
    Border(p, Acc(0.6f));
    ArcadeTemplate* t = Tmpl(d);
    const float pad = 0.016f * ux;
    float x = p.x + pad, y = p.y + 0.014f;
    const float iw = p.w - 2 * pad;
    static const char* titles[] = {"",
                                   "STR_OP_ME_ISSUES",
                                   "STR_OP_ME_SLOTS",
                                   "STR_OP_ME_TIMELINE",
                                   "STR_OP_ME_BRIEFING",
                                   "STR_OP_ME_TPL_SAVESEL",
                                   "STR_OP_ME_OBJ_TITLE",
                                   "STR_OP_ME_HELP",
                                   "STR_OP_ME_FIND"};
    Text(0.026f, x, y, Acc(), Loc(titles[S.modal]), Title());
    if (Button(Rect{p.x + p.w - pad - 0.1f * ux, y, 0.1f * ux, 0.034f}, Loc("STR_OP_ME_CLOSE"), BtnStyle(), 0.0165f))
    {
        S.modal = MNone;
        F.popupLayer = false;
        return;
    }
    y += 0.05f;
    const float rowH = 0.030f;
    const float bottom = p.y + p.h - 0.012f;
    if (S.modal == MTplSave)
    {
        DrawTemplateWindow(d, x, y, iw, bottom);
        F.popupLayer = false;
        return;
    }
    if (S.modal == MObject)
    {
        DrawObjectWindow(d, x, y, iw, bottom);
        F.popupLayer = false;
        return;
    }
    if (S.modal == MHelp)
    {
        DrawHelpWindow(x, y, iw, bottom);
        F.popupLayer = false;
        return;
    }
    if (S.modal == MFind)
    {
        DrawFindWindow(d, x, y, iw, bottom);
        F.popupLayer = false;
        return;
    }
    if (S.modal == MIssues)
    {
        if (S.issues.empty())
            Text(0.018f, x, y, Rgba(127, 191, 106, F.alpha), "• " + Loc("STR_OP_ME_CHK_OK"));
        for (const auto& is : S.issues)
        {
            if (y + rowH > bottom)
                break;
            Rect r{x, y, iw, rowH - 0.002f};
            if (Hover(r))
                Fill(r, Rgba(216, 201, 160, 0.08f * F.alpha));
            const PackedColor c = is.severity >= 2 ? Rgba(224, 83, 61, F.alpha) : Rgba(224, 161, 61, F.alpha);
            Text(0.0170f, x + 0.006f * ux, y + (rowH - 0.017f) * 0.5f, c, is.severity >= 2 ? "•" : "!");
            Text(0.0170f, x + 0.03f * ux, y + (rowH - 0.017f) * 0.5f, Txt(), Fit(0.017f, is.text, iw - 0.04f * ux));
            if (Clicked(r) && is.hasPos)
                CenterOn(d, is.pos);
            y += rowH;
        }
    }
    else if (S.modal == MSlots)
    {
        const float c1 = 0.10f * ux, c2 = 0.30f * ux, c3 = 0.58f * ux;
        Text(0.015f, x, y, Dim(), Loc("STR_OP_ME_COL_SIDE"));
        Text(0.015f, x + c1, y, Dim(), Loc("STR_OP_ME_COL_UNIT"));
        Text(0.015f, x + c2, y, Dim(), Loc("STR_OP_ME_COL_DESC"));
        Text(0.015f, x + c3, y, Dim(), Loc("STR_OP_ME_COL_CTRL"));
        y += 0.028f;
        int n = 0;
        for (int g = 0; g < t->groups.Size(); g++)
            for (int j = 0; j < t->groups[g].units.Size(); j++)
            {
                const ArcadeUnitInfo& u = t->groups[g].units[j];
                if (u.player == APNonplayable)
                    continue;
                n++;
                if (y + rowH > bottom)
                    continue;
                Rect r{x, y, iw, rowH - 0.002f};
                if (Hover(r))
                    Fill(r, Rgba(216, 201, 160, 0.08f * F.alpha));
                std::string sn;
                SideName(u.side, sn);
                Text(0.016f, x, y + 0.006f, SideInk(u.side), sn);
                Text(0.016f, x + c1, y + 0.006f, Txt(),
                     Fit(0.016f, Fmt("STR_OP_ME_GROUPN", g + 1) + " · " + CfgName(u.vehicle), c2 - c1 - 0.01f * ux));
                Text(0.016f, x + c2, y + 0.006f, Sand(F.alpha),
                     Fit(0.016f, u.description.GetLength() ? (const char*)u.description : "—", c3 - c2 - 0.01f * ux));
                Text(0.016f, x + c3, y + 0.006f, Txt(), ControlName(u.player));
                if (Clicked(r))
                    SelectUnit(d, g, j, true);
                y += rowH;
            }
        if (n == 0)
            Text(0.017f, x, y, Dim(), Loc("STR_OP_ME_NOSLOTS"));
    }
    else if (S.modal == MTimeline)
    {
        struct Row
        {
            const ArcadeSensorInfo* s;
            int g, i, n;
        };
        std::vector<Row> rows;
        int n = 1;
        for (int i = 0; i < t->sensors.Size(); i++)
            rows.push_back({&t->sensors[i], -1, i, n++});
        for (int g = 0; g < t->groups.Size(); g++)
            for (int i = 0; i < t->groups[g].sensors.Size(); i++)
                rows.push_back({&t->groups[g].sensors[i], g, i, n++});
        std::stable_sort(rows.begin(), rows.end(),
                         [](const Row& a, const Row& b) { return a.s->timeoutMin < b.s->timeoutMin; });
        const float c1 = 0.24f * ux, c2 = 0.44f * ux, c3 = 0.66f * ux;
        Text(0.015f, x, y, Dim(), Loc("STR_OP_ME_TRIGGER"));
        Text(0.015f, x + c1, y, Dim(), Loc("STR_OP_ME_K_ACTBY"));
        Text(0.015f, x + c2, y, Dim(), Loc("STR_OP_ME_K_COND"));
        Text(0.015f, x + c3, y, Dim(), Loc("STR_OP_ME_K_TIMEOUT"));
        y += 0.028f;
        static const char* act[] = {"—",       "EAST",  "WEST", "GUER",    "CIV",  "LOGIC", "ANY",   "ALPHA", "BRAVO",
                                    "CHARLIE", "DELTA", "ECHO", "FOXTROT", "GOLF", "HOTEL", "INDIA", "JULIET"};
        static const char* how[] = {"present", "not present", "W detected", "E detected", "G detected", "C detected"};
        for (const Row& r : rows)
        {
            if (y + rowH > bottom)
                break;
            const ArcadeSensorInfo& s = *r.s;
            Rect rr{x, y, iw, rowH - 0.002f};
            if (Hover(rr))
                Fill(rr, Rgba(216, 201, 160, 0.08f * F.alpha));
            // a bar of the timeout on a 0..max scale
            const std::string name = s.text.GetLength() ? (const char*)s.text : Fmt("STR_OP_ME_TRIGN", r.n);
            Text(0.016f, x, y + 0.006f, Txt(), Fit(0.016f, name, c1 - 0.01f * ux));
            std::string a = s.activationBy >= 0 && s.activationBy <= ASAJuliet           ? act[s.activationBy]
                            : s.activationBy == ASAVehicle || s.activationBy == ASAGroup ? "VEHICLE / GROUP"
                                                                                         : "STATIC";
            if (s.activationBy != ASANone && (int)s.activationType >= 0 && (int)s.activationType < 6)
                a += std::string(" · ") + how[s.activationType];
            if (s.repeating)
                a += " (rep)";
            Text(0.016f, x + c1, y + 0.006f, Sand(F.alpha), Fit(0.016f, a, c2 - c1 - 0.01f * ux));
            Text(0.016f, x + c2, y + 0.006f, Sand(F.alpha),
                 Fit(0.016f, s.expCond.GetLength() ? (const char*)s.expCond : "this", c3 - c2 - 0.01f * ux));
            char to[64];
            snprintf(to, sizeof(to), "%s %.0f-%.0f s", s.interruptable ? "countdown" : "timeout", s.timeoutMin,
                     s.timeoutMax);
            Text(0.016f, x + c3, y + 0.006f, Txt(), to);
            const float maxT = 120.0f;
            const float bx = x + c3 + 0.17f * ux, bw = iw - c3 - 0.18f * ux;
            if (bw > 0.02f)
            {
                Theme::Fill(bx, y + rowH * 0.45f, bw, 0.003f, Line(0.3f));
                const float a0 = std::min(s.timeoutMin / maxT, 1.0f),
                            a1 = std::min(std::max(s.timeoutMax, s.timeoutMin + 1) / maxT, 1.0f);
                Theme::Fill(bx + bw * a0, y + rowH * 0.3f, std::max(bw * (a1 - a0), 0.002f), rowH * 0.32f, Acc(0.8f));
            }
            if (Clicked(rr))
                CenterOn(d, s.position);
            y += rowH;
        }
        if (rows.empty())
            Text(0.017f, x, y, Dim(), Loc("STR_OP_ME_EMPTYLIST"));
    }
    else if (S.modal == MBriefing)
    {
        const ArcadeIntel& in = t->intel;
        Text(0.016f, x, y, Dim(), Loc("STR_OP_ME_BRIEF_NAME"));
        Text(0.020f, x + 0.16f * ux, y, Txt(), in.briefingName.GetLength() ? (const char*)in.briefingName : "—");
        y += 0.032f;
        Text(0.016f, x, y, Dim(), Loc("STR_OP_ME_BRIEF_DESC"));
        Text(0.017f, x + 0.16f * ux, y, Txt(),
             Fit(0.017f, in.briefingDescription.GetLength() ? (const char*)in.briefingDescription : "—",
                 iw - 0.16f * ux));
        y += 0.04f;
        const bool saved = *Glob.header.filename != 0;
        const std::string html =
            saved ? std::string((const char*)GetMissionDirectory()) + "briefing.html" : std::string();
        const bool exists = saved && FileExistsUtf8(html.c_str());
        Text(0.016f, x, y, Dim(), "briefing.html");
        Text(0.016f, x + 0.16f * ux, y, exists ? Rgba(127, 191, 106, F.alpha) : Rgba(224, 161, 61, F.alpha),
             Fit(0.016f,
                 !saved   ? Loc("STR_OP_ME_BRIEF_UNSAVED")
                 : exists ? html
                          : Loc("STR_OP_ME_BRIEF_NONE"),
                 iw - 0.16f * ux));
        y += 0.05f;
        BtnStyle a;
        a.accent = true;
        a.enabled = saved;
        if (Button(Rect{x, y, 0.26f * ux, 0.04f}, Loc("STR_OP_ME_BRIEF_OPEN"), a, 0.017f))
        {
            if (!exists)
            {
                const char stub[] =
                    "<html><head><title>Briefing</title></head><body>\n<p><a name=\"Main\"></a>\n</p>\n<hr>\n"
                    "<p><a name=\"OBJ_1\"></a>\n</p>\n<hr>\n</body></html>\n";
                WriteFileUtf8(html.c_str(), stub, sizeof(stub) - 1);
            }
#ifdef _WIN32
            const std::wstring wpath = Utf8PathToWide(html.c_str());
            ShellExecuteW(nullptr, L"open", wpath.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
#endif
        }
        if (Button(Rect{x + 0.27f * ux, y, 0.22f * ux, 0.04f}, Loc("STR_OP_ME_BRIEF_INTEL"), BtnStyle(), 0.017f))
        {
            S.modal = MNone;
            Theme::DialogUi dialogUi;
            d->OnButtonClicked(IDC_ARCMAP_INTEL);
        }
        y += 0.06f;
        Text(0.0145f, x, y, Dim(0.8f), Fit(0.0145f, Loc("STR_OP_ME_BRIEF_HINT"), iw));
    }
    F.popupLayer = false;
}

// ---- the side panels' state in the profile
std::string UiStatePath()
{
    return std::string((const char*)GetUserDirectory()) + "vbs1r_editor_ui.txt";
}
void LoadUiState()
{
    S.uiLoaded = true;
    const std::vector<char> data = ReadFileUtf8(UiStatePath().c_str());
    const std::string t(data.begin(), data.end());
    int l = 1, r = 1, layers = S.layers;
    if (sscanf(t.c_str(), "left=%d right=%d layers=%d", &l, &r, &layers) >= 2)
    {
        S.leftOpen = l != 0;
        (void)r; // the right panel opens folded every time (the user's wish)
        S.layers = layers;
        S.leftK = S.leftOpen ? 1.0f : 0.0f;
    }
}
void SaveUiState()
{
    char buf[96];
    const int n =
        snprintf(buf, sizeof(buf), "left=%d right=%d layers=%d", S.leftOpen ? 1 : 0, S.rightOpen ? 1 : 0, S.layers);
    WriteFileUtf8(UiStatePath().c_str(), buf, (size_t)n);
}
void TogglePanel(bool left)
{
    (left ? S.leftOpen : S.rightOpen) ^= true;
    SaveUiState();
}
// tabs on the map's edges that fold the side panels away
void DrawPanelTabs(DisplayArcadeMap* d)
{
    (void)d;
    const float ux = F.ux;
    const Rect& m = S.mapRect;
    const float tw = 0.016f * ux, th = 0.07f, ty = m.y + (m.h - th) * 0.5f;
    for (int side = 0; side < 2; side++)
    {
        const bool left = side == 0;
        Rect r{left ? m.x : m.x + m.w - tw, ty, tw, th};
        const bool hv = Hover(r);
        Fill(r, Rgba(11, 13, 10, (hv ? 0.98f : 0.85f) * F.alpha));
        Border(r, hv ? Acc(0.9f) : Line(0.3f));
        const bool open = left ? S.leftOpen : S.rightOpen;
        // the arrow points where the panel goes
        const bool pointLeft = left == open;
        const float cx = PX(r.x + r.w * 0.5f), cy = PY(r.y + r.h * 0.5f), a = PY(0.008f);
        const float xs[4] = {pointLeft ? cx + a * 0.45f : cx - a * 0.45f, pointLeft ? cx - a * 0.55f : cx + a * 0.55f,
                             pointLeft ? cx + a * 0.45f : cx - a * 0.45f, pointLeft ? cx + a * 0.45f : cx - a * 0.45f};
        const float ys[4] = {cy - a, cy, cy + a, cy + a};
        static const char* const tabIcons[4] = {"act_panel_left_open", "act_panel_left_close", "act_panel_right_open",
                                                "act_panel_right_close"};
        if (!DrawIcon(tabIcons[(left ? 0 : 2) + (open ? 1 : 0)], cx, cy, PY(0.02f), hv ? Acc() : Sand(F.alpha)))
            Sym::FillQuad(xs, ys, hv ? Acc() : Sand(F.alpha));
        S.overMap.push_back(r);
        if (Clicked(r))
            TogglePanel(left);
    }
}

// ---- F9: save the selection as a template (concept Template.dc.html)
void ApplyParts(ArcadeTemplate& t, int parts)
{
    if (!(parts & 1))
        t.groups.Clear();
    if (!(parts & 2))
        t.emptyVehicles.Clear();
    for (int i = 0; i < t.groups.Size(); i++)
    {
        if (!(parts & 4))
            t.groups[i].waypoints.Clear();
        if (!(parts & 8))
            t.groups[i].sensors.Clear();
        if (!(parts & 16))
            for (int j = 0; j < t.groups[i].units.Size(); j++)
                t.groups[i].units[j].markers.Clear();
    }
    if (!(parts & 8))
        t.sensors.Clear();
    if (!(parts & 16))
        t.markers.Clear();
    t.CheckSynchro();
    t.Compact();
}
void DrawTemplateWindow(DisplayArcadeMap* d, float x, float y, float iw, float bottom)
{
    const float ux = F.ux;
    ArcadeTemplate* t = Tmpl(d);
    ArcadeTemplate sel;
    Ops::ExtractSelection(*t, sel);
    const Ops::Summary all = Ops::Summarize(sel);
    const float cw = (iw - 0.04f * ux) / 3;
    // column 1: description
    float c = y;
    Text(0.017f, x, c, Acc(), Loc("STR_OP_ME_TPLW_DESC"));
    c += 0.03f;
    Text(0.0145f, x, c, Dim(), Loc("STR_OP_ME_TPL_NAME"));
    c += 0.02f;
    TextField(Rect{x, c, cw, 0.034f}, S.tplName, FTplName, "");
    c += 0.046f;
    Text(0.0145f, x, c, Dim(), Loc("STR_OP_ME_TPL_DESC"));
    c += 0.02f;
    TextField(Rect{x, c, cw, 0.034f}, S.tplDesc, FTplDesc, "");
    c += 0.05f;
    Wrap(0.0135f, x, c, cw, Dim(0.85f), Loc("STR_OP_ME_TPLW_HINT"), 4);
    // column 2: what goes in
    const float x2 = x + cw + 0.02f * ux;
    c = y;
    Text(0.017f, x2, c, Acc(), Loc("STR_OP_ME_TPLW_PARTS"));
    c += 0.03f;
    int wps = 0, grpTrig = 0;
    for (int i = 0; i < sel.groups.Size(); i++)
        wps += sel.groups[i].waypoints.Size(), grpTrig += sel.groups[i].sensors.Size();
    struct Part
    {
        int bit;
        const char* key;
        int n;
    } parts[5] = {{1, "STR_OP_ME_TPLW_UNITS", all.men + (all.vehicles - sel.emptyVehicles.Size())},
                  {2, "STR_OP_ME_TPLW_EMPTY", sel.emptyVehicles.Size()},
                  {4, "STR_OP_ME_TPLW_ROUTES", wps},
                  {8, "STR_OP_ME_TPLW_TRIGGERS", sel.sensors.Size() + grpTrig},
                  {16, "STR_OP_ME_TPLW_MARKERS", sel.markers.Size()}};
    for (const Part& pt : parts)
    {
        Rect r{x2, c, cw, 0.036f};
        const bool on = (S.tplParts & pt.bit) != 0 && pt.n > 0;
        const bool hv = Hover(r);
        Fill(r, on ? Rgba(232, 137, 47, 0.16f * F.alpha) : Rgba(255, 255, 255, (hv ? 0.07f : 0.03f) * F.alpha));
        Border(r, on ? Acc(0.8f) : Line(0.2f));
        const float b = 0.014f;
        Rect box{r.x + 0.008f * ux, r.y + (r.h - b) * 0.5f, b * ux, b};
        Border(box, on ? Acc() : Sand(0.6f * F.alpha));
        if (on)
            Fill(Rect{box.x + 0.003f * ux, box.y + 0.003f, box.w - 0.006f * ux, box.h - 0.006f}, Acc());
        Text(0.0165f, r.x + 0.03f * ux, r.y + 0.009f, pt.n > 0 ? Txt() : Dim(0.6f), Loc(pt.key));
        const std::string n = std::to_string(pt.n);
        Text(0.0145f, r.x + r.w - 0.01f * ux - TextW(0.0145f, n), r.y + 0.01f, Dim(), n);
        if (pt.n > 0 && Clicked(r))
            S.tplParts ^= pt.bit;
        c += 0.042f;
    }
    // column 3: the preview with the map's symbols
    const float x3 = x2 + cw + 0.02f * ux;
    c = y;
    Text(0.017f, x3, c, Acc(), Loc("STR_OP_ME_TPLW_PREVIEW"));
    c += 0.03f;
    Rect pv{x3, c, cw, std::min(cw / ux * 0.9f, bottom - c - 0.08f)};
    Fill(pv, Rgba(201, 199, 168, 0.18f * F.alpha));
    Border(pv, Line(0.25f));
    {
        float x0 = 1e9f, z0 = 1e9f, x1 = -1e9f, z1 = -1e9f;
        auto grow = [&](Vector3Par q)
        { x0 = std::min(x0, q.X()), x1 = std::max(x1, q.X()), z0 = std::min(z0, q.Z()), z1 = std::max(z1, q.Z()); };
        for (int g = 0; g < sel.groups.Size(); g++)
        {
            for (int j = 0; j < sel.groups[g].units.Size(); j++)
                grow(sel.groups[g].units[j].position);
            for (int j = 0; j < sel.groups[g].waypoints.Size(); j++)
                grow(sel.groups[g].waypoints[j].position);
        }
        for (int j = 0; j < sel.emptyVehicles.Size(); j++)
            grow(sel.emptyVehicles[j].position);
        if (x1 >= x0)
        {
            const float span = std::max(std::max(x1 - x0, z1 - z0), 50.0f);
            const float scale = std::min(PX(pv.w), PY(pv.h)) * 0.8f / span;
            const float cx = PX(pv.x + pv.w * 0.5f), cy = PY(pv.y + pv.h * 0.5f);
            const float mx = (x0 + x1) * 0.5f, mz = (z0 + z1) * 0.5f;
            auto at = [&](Vector3Par q, float& px, float& py)
            { px = cx + (q.X() - mx) * scale, py = cy - (q.Z() - mz) * scale; };
            for (int g = 0; g < sel.groups.Size() && (S.tplParts & 4); g++)
            {
                float px, py, qx, qy;
                if (sel.groups[g].units.Size() == 0)
                    continue;
                at(sel.groups[g].units[0].position, px, py);
                for (int w = 0; w < sel.groups[g].waypoints.Size(); w++)
                {
                    at(sel.groups[g].waypoints[w].position, qx, qy);
                    Sym::DashedLine(px, py, qx, qy, 1.8f, 7, 5, Sym::SideColor(sel.groups[g].side));
                    px = qx, py = qy;
                }
            }
            for (int g = 0; g < sel.groups.Size() && (S.tplParts & 1); g++)
                for (int j = 0; j < sel.groups[g].units.Size(); j++)
                {
                    const ArcadeUnitInfo& u = sel.groups[g].units[j];
                    float px, py;
                    at(u.position, px, py);
                    Sym::Style st;
                    st.fill = Sym::SideColor(u.side);
                    st.echelon = u.leader ? Sym::EchelonFor(sel.groups[g].units.Size()) : Sym::Echelon::None;
                    Sym::Draw(px, py, PY(u.leader ? 0.02f : 0.016f),
                              Friendly(t, u.side) ? Sym::Affil::Friend : Sym::Affil::Hostile, Sym::Classify(u.vehicle),
                              st);
                }
        }
    }
    c = pv.y + pv.h + 0.012f;
    char size[96];
    snprintf(size, sizeof(size), "%s %d · %s", Loc("STR_OP_ME_TPLW_SIDE").c_str(), all.side,
             Ops::TemplatesDir().c_str());
    std::string sn;
    SideName(all.side, sn);
    Wrap(0.0135f, x3, c, cw, Dim(0.85f), Loc("STR_OP_ME_TPLW_SIDE") + " " + sn + " · " + Ops::TemplatesDir(), 3);
    (void)size;
    // footer
    const float by = bottom - 0.046f;
    BtnStyle a;
    a.accent = true;
    a.enabled = all.men + all.vehicles + all.triggers + all.markers > 0;
    if (Button(Rect{x + iw - 0.24f * ux, by, 0.24f * ux, 0.042f}, Loc("STR_OP_ME_TPLW_SAVE"), a, 0.0175f))
    {
        ApplyParts(sel, S.tplParts);
        if (!Ops::SaveTemplate(sel, S.tplName, S.tplDesc).empty())
        {
            Toast(Fmt("STR_OP_ME_TPL_SAVED", S.tplName.c_str()));
            S.templatesLoaded = false;
            S.modal = MNone;
            S.focus = FNone;
        }
        else
            Toast(Loc("STR_OP_ME_TPL_FAIL"));
    }
    if (Button(Rect{x + iw - 0.42f * ux, by, 0.17f * ux, 0.042f}, Loc("STR_OP_ME_CANCEL"), BtnStyle(), 0.0175f))
        S.modal = MNone, S.focus = FNone;
    Text(0.0130f, x, by + 0.014f, Dim(0.8f), Fit(0.013f, Loc("STR_OP_ME_TPLW_FOOT"), iw - 0.45f * ux));
}

// ---- F8: an object at the clicked point (concept Object.dc.html)
void OpenObjectWindow(Vector3Par pos)
{
    S.modal = MObject;
    S.objPos = pos;
    if (S.objClass.empty())
        S.objClass = S.armedClass;
    S.objName.clear();
    S.objInit.clear();
    S.objHealth = S.objPresence = 1;
    S.objScroll = 0;
}
float SliderRow(float x, float y, float w, const std::string& label, float v, float mn, float mx, const char* fmt,
                float& out)
{
    char val[32];
    snprintf(val, sizeof(val), fmt, v);
    Text(0.0145f, x, y, Dim(), label);
    Text(0.0145f, x + w - TextW(0.0145f, val), y, Txt(), val);
    const float ty = y + 0.026f;
    Rect track{x, ty - 0.008f, w, 0.02f};
    const float t = std::clamp((v - mn) / (mx - mn), 0.0f, 1.0f);
    Theme::Fill(x, ty, w, 0.004f, Rgba(255, 255, 255, 0.1f * F.alpha));
    Theme::Fill(x, ty, w * t, 0.004f, Acc(0.85f));
    Theme::Fill(x + w * t - 0.002f, ty - 0.006f, 0.004f, 0.016f, Txt());
    if (F.down && F.interactive && track.In(F.mx, F.my))
        out = mn + std::clamp((F.mx - x) / w, 0.0f, 1.0f) * (mx - mn);
    else
        out = v;
    return ty + 0.026f;
}
void DrawObjectWindow(DisplayArcadeMap* d, float x, float y, float iw, float bottom)
{
    const float ux = F.ux;
    // categories of the statics (the F8 list)
    std::vector<std::string> cats;
    std::map<std::string, int> counts;
    for (const VehEntry& v : Vehicles())
        if (!v.man && !v.crewed && v.side != 7)
        {
            const std::string key = v.vclass.empty() ? std::string("-") : v.vclass;
            if (!counts.count(key))
                cats.push_back(key);
            counts[key]++;
        }
    if (S.objCat.empty() && !cats.empty())
        S.objCat = cats[0];
    const float catW = 0.17f * ux, setW = 0.26f * ux, gridW = iw - catW - setW - 0.04f * ux;
    float c = y;
    Text(0.017f, x, c, Acc(), Loc("STR_OP_ME_OBJ_CATS"));
    c += 0.03f;
    for (const std::string& cat : cats)
    {
        if (c > bottom - 0.08f)
            break;
        Rect r{x, c, catW, 0.032f};
        const bool on = cat == S.objCat;
        if (on || Hover(r))
            Fill(r, on ? Rgba(232, 137, 47, 0.2f * F.alpha) : Rgba(255, 255, 255, 0.06f * F.alpha));
        std::string key = "STR_DISP_ARCUNIT_CLASS_";
        for (char ch : cat)
            key += (char)toupper((unsigned char)ch);
        RString lab = LocalizeString(key.c_str());
        const std::string name = lab.GetLength() ? std::string((const char*)lab) : cat;
        Text(0.0165f, r.x + 0.008f * ux, r.y + 0.008f, on ? Txt() : Sand(F.alpha),
             Fit(0.0165f, name, catW - 0.04f * ux));
        const std::string n = std::to_string(counts[cat]);
        Text(0.0135f, r.x + r.w - 0.008f * ux - TextW(0.0135f, n), r.y + 0.01f, Dim(), n);
        if (Clicked(r))
            S.objCat = cat, S.objScroll = 0;
        c += 0.035f;
    }
    // the objects as cards
    const float gx = x + catW + 0.02f * ux;
    c = y;
    Text(0.017f, gx, c, Acc(), Loc("STR_OP_ME_OBJ_PICK"));
    c += 0.03f;
    TextField(Rect{gx, c, gridW, 0.032f}, S.search[7], FSearch, Loc("STR_OP_ME_SEARCH"));
    c += 0.042f;
    const std::string q = LowerUtf8(S.search[7]);
    std::vector<const VehEntry*> items;
    for (const VehEntry& v : Vehicles())
        if (!v.man && !v.crewed && v.side != 7 &&
            (q.empty() ? (v.vclass.empty() ? std::string("-") : v.vclass) == S.objCat
                       : v.search.find(q) != std::string::npos))
            items.push_back(&v);
    const int cols = 3;
    const float cardW = (gridW - 0.01f * ux * (cols - 1)) / cols, cardH = 0.06f;
    Rect area{gx, c, gridW, bottom - 0.06f - c};
    const int rowsVisible = std::max(1, int(area.h / (cardH + 0.008f)));
    const int totalRows = ((int)items.size() + cols - 1) / cols;
    if (Hover(area) && F.wheel != 0)
        S.objScroll = std::clamp(S.objScroll + (F.wheel > 0 ? -1 : 1), 0, std::max(0, totalRows - rowsVisible));
    for (int i = S.objScroll * cols; i < (int)items.size() && (i / cols - S.objScroll) < rowsVisible; i++)
    {
        const int row = i / cols - S.objScroll, col = i % cols;
        Rect r{gx + col * (cardW + 0.01f * ux), c + row * (cardH + 0.008f), cardW, cardH};
        const bool on = items[i]->cls == S.objClass;
        const bool hv = Hover(r);
        Fill(r, on ? Rgba(232, 137, 47, 0.18f * F.alpha) : Rgba(20, 22, 18, (hv ? 1.0f : 0.9f) * F.alpha));
        Border(r, on ? Acc() : Line(0.18f));
        Sym::Style st;
        st.fill = Sym::SideColor(8);
        Sym::Draw(PX(r.x + 0.02f * ux), PY(r.y + r.h * 0.5f), PY(0.018f), Sym::Affil::None,
                  Sym::Classify(items[i]->cls.c_str()), st);
        Text(0.0155f, r.x + 0.04f * ux, r.y + 0.008f, Txt(), Fit(0.0155f, items[i]->name, r.w - 0.05f * ux));
        Text(0.012f, r.x + 0.04f * ux, r.y + 0.032f, Dim(), Fit(0.012f, items[i]->cls, r.w - 0.05f * ux));
        if (Clicked(r))
            S.objClass = items[i]->cls;
    }
    // settings
    const float sx = x + iw - setW;
    c = y;
    Text(0.017f, sx, c, Acc(), Loc("STR_OP_ME_OBJ_SET"));
    c += 0.03f;
    {
        // a compass of the azimuth
        const float r = PY(0.04f), cx = PX(sx + 0.05f * ux), cy = PY(c + 0.045f);
        Theme::AaRing(cx, cy, r, 1.5f, Sand(0.7f * F.alpha));
        const float a = S.objAz * (H_PI / 180.0f);
        Theme::AaLine(cx, cy, cx + sinf(a) * r, cy - cosf(a) * r, 2.5f, Acc());
        Text(0.013f, sx + 0.044f * ux, c, Dim(), "N");
        float out;
        SliderRow(sx + 0.11f * ux, c + 0.01f, setW - 0.11f * ux, Loc("STR_OP_ME_K_AZ"), S.objAz, 0, 355, "%.0f°", out);
        S.objAz = floorf(out / 5 + 0.5f) * 5;
        c += 0.1f;
    }
    Text(0.0145f, sx, c, Dim(), Loc("STR_OP_ME_OBJ_NAME"));
    c += 0.02f;
    TextField(Rect{sx, c, setW, 0.032f}, S.objName, FObjName, "");
    c += 0.044f;
    float out;
    c = SliderRow(sx, c, setW, Loc("STR_OP_ME_OBJ_HEALTH"), S.objHealth * 100, 0, 100, "%.0f %%", out);
    S.objHealth = out / 100;
    c = SliderRow(sx, c, setW, Loc("STR_OP_ME_K_PRES"), S.objPresence * 100, 0, 100, "%.0f %%", out);
    S.objPresence = out / 100;
    Text(0.0145f, sx, c, Dim(), "Init");
    c += 0.02f;
    TextField(Rect{sx, c, setW, 0.032f}, S.objInit, FObjInit, "this allowDamage true");
    c += 0.05f;
    Wrap(0.013f, sx, c, setW, Dim(0.85f), Loc("STR_OP_ME_OBJ_HINT"), 3);
    // footer
    const float by = bottom - 0.046f;
    BtnStyle a;
    a.accent = true;
    a.enabled = !S.objClass.empty();
    if (Button(Rect{x + iw - 0.2f * ux, by, 0.2f * ux, 0.042f}, Loc("STR_OP_ME_OBJ_PLACE"), a, 0.0175f))
    {
        PlaceUnit(d, S.objClass, (int)TEmpty, S.objPos);
        ArcadeTemplate* t = Tmpl(d);
        if (t->emptyVehicles.Size() > 0)
        {
            ArcadeUnitInfo& u = t->emptyVehicles[t->emptyVehicles.Size() - 1];
            u.azimut = S.objAz;
            u.name = S.objName.c_str();
            u.init = S.objInit.c_str();
            u.health = S.objHealth;
            u.presence = S.objPresence;
        }
        S.armedClass = S.objClass;
        S.armedSide = 8;
        S.modal = MNone;
        S.focus = FNone;
    }
    if (Button(Rect{x + iw - 0.37f * ux, by, 0.15f * ux, 0.042f}, Loc("STR_OP_ME_CANCEL"), BtnStyle(), 0.0175f))
        S.modal = MNone, S.focus = FNone;
}

// dev (shots): POSEIDON_EDDLG_OPEN=<kind>[:index] opens a window once the editor stands
void DevOpen(DisplayArcadeMap* d)
{
    // a list "waypoint,trigger:2,intel" opens the next one each time the last is closed
    const char* e = getenv("POSEIDON_EDDLG_OPEN");
    if (!e || !*e || S.devDone || d->Child() || S.modal != MNone)
    {
        S.devFrames = 0;
        return;
    }
    if (++S.devFrames < 40)
        return;
    S.devFrames = 0;
    std::vector<std::string> list;
    for (const char* q = e; *q;)
    {
        const char* c = strchr(q, ',');
        list.push_back(c ? std::string(q, c - q) : std::string(q));
        q = c ? c + 1 : q + strlen(q);
    }
    if (S.devIdx >= (int)list.size())
    {
        S.devDone = true;
        return;
    }
    const std::string spec = list[S.devIdx++];
    const size_t colon = spec.find(':');
    const std::string kind = spec.substr(0, colon);
    const int index = colon == std::string::npos ? 0 : atoi(spec.c_str() + colon + 1);
    ArcadeTemplate* t = Tmpl(d);
    const Vector3 c = Grounded(d->_map->GetCenter());
    Theme::DialogUi dialogUi;
    if (kind == "waypoint")
    {
        for (int g = 0, n = 0; g < t->groups.Size(); g++)
            for (int w = 0; w < t->groups[g].waypoints.Size(); w++, n++)
                if (n == index)
                {
                    d->CreateChild(new DisplayArcadeWaypoint(d, t, g, w, t->groups[g].waypoints[w], d->_advanced));
                    return;
                }
        if (t->groups.Size() > 0)
        {
            ArcadeWaypointInfo wi;
            wi.position = c;
            d->CreateChild(new DisplayArcadeWaypoint(d, t, 0, -1, wi, d->_advanced));
        }
    }
    else if (kind == "trigger")
    {
        if (index < t->sensors.Size())
            d->CreateChild(new DisplayArcadeSensor(d, -1, index, t->sensors[index], t, d->_advanced));
        else
        {
            ArcadeSensorInfo si;
            si.position = c;
            d->CreateChild(new DisplayArcadeSensor(d, -1, -1, si, t, d->_advanced));
        }
    }
    else if (kind == "marker")
    {
        if (index < t->markers.Size())
            d->CreateChild(new DisplayArcadeMarker(d, index, t->markers[index], t, d->_advanced));
        else
        {
            ArcadeMarkerInfo mi;
            mi.position = c;
            d->CreateChild(new DisplayArcadeMarker(d, -1, mi, t, d->_advanced));
        }
    }
    else if (kind == "group")
        d->CreateChild(new DisplayArcadeGroup(d, c, "West", "Infantry", "", 0));
    else if (kind == "intel")
        d->OnButtonClicked(IDC_ARCMAP_INTEL);
    else if (kind == "template")
    {
        SetTool(d, 8);
        if (index < t->groups.Size())
            SelectGroup(d, index, true);
        S.modal = MTplSave;
        S.tplParts = 31;
        S.tplName = Fmt("STR_OP_ME_TPL_DEFNAME", 1);
        S.tplDesc = "";
    }
    else if (kind == "object")
    {
        SetTool(d, 7);
        OpenObjectWindow(c);
    }
}

// ---- the hotkeys: one table for the help window and MD/lanes/editor.md (the handlers are
// OnKeyDown / DrawAndSimulate here, UnitWindow.cpp, EditorWindows.cpp)
struct Hotkey
{
    int section; // 0 map & tools, 1 selection & editing, 2 view & panels, 3 unit window, 4 script editor, 5 waypoint /
                 // trigger windows
    const char* keys; // as printed; "$KEY" = a stringtable word (STR_OP_ME_HKK_KEY)
    const char* what; // STR_OP_ME_HK_<what>
};
const Hotkey kHotkeys[] = {
    {0, "F1 - F9", "TOOLS"},
    {0, "1 2 3 4 5", "SIDES"},
    {0, "$DBLCLICK", "PLACE"},
    {0, "R / Shift+R", "ROTPLACE"},
    {0, "Ctrl+F", "FIND"},
    {0, "Space", "PREVIEW"},
    {0, "Ctrl+S", "SAVE"},
    {0, "Esc", "ESC"},
    {1, "$CLICK", "SEL"},
    {1, "Shift+$CLICK", "SELGRP"},
    {1, "$DRAG", "BOX"},
    {1, "Ctrl+A", "ALL"},
    {1, "Ctrl+C / Ctrl+V", "COPY"},
    {1, "Ctrl+D", "DUP"},
    {1, "Del", "DEL"},
    {1, "Ctrl+Z / Ctrl+Y", "UNDO"},
    {1, "R / Shift+R", "ROT"},
    {1, "Alt+$WHEEL", "ROTWHEEL"},
    {1, "Shift+$DRAG", "ROTDRAG"},
    {2, "H", "HIDE"},
    {2, "Ctrl+[ / Ctrl+]", "PANELS"},
    {2, "$WHEEL", "ZOOM"},
    {2, "? / F10", "HELP"},
    {3, "Tab", "UW_TAB"},
    {3, "Ctrl+C / Ctrl+V", "UW_COPY"},
    {3, "Ctrl+G", "UW_GROUP"},
    {3, "Ctrl+E", "UW_SCRIPT"},
    {3, "Enter / Esc", "OKCANCEL"},
    {4, "Ctrl+Space", "SE_SUGGEST"},
    {4, "Tab / Enter", "SE_ACCEPT"},
    {4, "Ctrl+F", "SE_FIND"},
    {4, "Ctrl+V", "SE_PASTE"},
    {4, "Esc", "SE_CLOSE"},
    {5, "Enter / Esc", "OKCANCEL"},
    {5, "$CLICK", "DW_FIELD"},
    {5, "$WHEEL", "DW_LIST"},
};
std::string HotkeyKeys(const char* k)
{
    // "$WORD" parts come from the stringtable
    std::string out;
    for (const char* q = k; *q;)
    {
        if (*q == '$')
        {
            const char* e = q + 1;
            while (*e && (isalnum((unsigned char)*e) || *e == '_'))
                e++;
            out += Loc(("STR_OP_ME_HKK_" + std::string(q + 1, e - q - 1)).c_str());
            q = e;
        }
        else
            out += *q++;
    }
    return out;
}
void DrawHelpWindow(float x, float y, float iw, float bottom)
{
    const float ux = F.ux;
    const float cw = (iw - 0.04f * ux) / 3;
    static const char* const sections[6] = {"STR_OP_ME_HKS_MAP",  "STR_OP_ME_HKS_EDIT",   "STR_OP_ME_HKS_VIEW",
                                            "STR_OP_ME_HKS_UNIT", "STR_OP_ME_HKS_SCRIPT", "STR_OP_ME_HKS_DIALOGS"};
    float colY[3] = {y, y, y};
    for (int sec = 0; sec < 6; sec++)
    {
        const int col = sec < 2 ? sec : (sec == 2 ? 2 : sec - 3);
        float& c = colY[col];
        const float cx = x + col * (cw + 0.02f * ux);
        if (c > y)
            c += 0.012f;
        Theme::Fill(cx, c + 0.002f, 0.003f * ux, 0.02f, Acc());
        Text(0.0175f, cx + 0.008f * ux, c, Txt(), Loc(sections[sec]));
        c += 0.028f;
        for (const Hotkey& h : kHotkeys)
        {
            if (h.section != sec || c > bottom - 0.03f)
                continue;
            const std::string keys = HotkeyKeys(h.keys);
            const float kw = std::min(TextW(0.0145f, keys) + 0.012f * ux, cw * 0.45f);
            Fill(Rect{cx, c, kw, 0.024f}, Rgba(255, 255, 255, 0.07f * F.alpha));
            Border(Rect{cx, c, kw, 0.024f}, Line(0.35f));
            Text(0.0145f, cx + 0.006f * ux, c + 0.004f, Acc(), Fit(0.0145f, keys, kw - 0.008f * ux));
            Text(0.0150f, cx + kw + 0.008f * ux, c + 0.004f, Sand(F.alpha),
                 Fit(0.015f, Loc(("STR_OP_ME_HK_" + std::string(h.what)).c_str()), cw - kw - 0.01f * ux));
            c += 0.03f;
        }
    }
}

// ---- Ctrl+F: find a unit / group / trigger / marker / strike by name or text
void DrawFindWindow(DisplayArcadeMap* d, float x, float y, float iw, float bottom)
{
    const float ux = F.ux;
    ArcadeTemplate* t = Tmpl(d);
    TextField(Rect{x, y, iw * 0.6f, 0.036f}, S.findText, FFind, Loc("STR_OP_ME_FIND_HINT"));
    float c = y + 0.05f;
    const std::string q = LowerUtf8(S.findText);
    struct Hit
    {
        int kind, g, i; // 0 unit, 1 group, 2 trigger, 3 marker, 4 strike, 5 empty vehicle
        std::string name, meta;
        Vector3 pos;
    };
    std::vector<Hit> hits;
    auto match = [&](const std::string& a) { return q.empty() || LowerUtf8(a).find(q) != std::string::npos; };
    for (int g = 0; g < t->groups.Size(); g++)
    {
        const ArcadeGroupInfo& gi = t->groups[g];
        const std::string gname = Fmt("STR_OP_ME_GROUPN", g + 1);
        if (gi.units.Size() > 0 && match(gname))
            hits.push_back({1, g, 0, gname, CfgName(gi.units[0].vehicle), gi.units[0].position});
        for (int j = 0; j < gi.units.Size(); j++)
        {
            const ArcadeUnitInfo& u = gi.units[j];
            const std::string n = (const char*)u.name, cls = CfgName(u.vehicle);
            if (match(n) || match(cls))
                hits.push_back({0, g, j, n.empty() ? cls : n + " · " + cls, gname, u.position});
        }
        for (int j = 0; j < gi.sensors.Size(); j++)
            if (match((const char*)gi.sensors[j].text) || match((const char*)gi.sensors[j].name))
                hits.push_back(
                    {2, g, j, (const char*)gi.sensors[j].text, Loc("STR_OP_ME_TRIGGER"), gi.sensors[j].position});
    }
    for (int j = 0; j < t->emptyVehicles.Size(); j++)
    {
        const ArcadeUnitInfo& u = t->emptyVehicles[j];
        const std::string n = (const char*)u.name, cls = CfgName(u.vehicle);
        if (match(n) || match(cls))
            hits.push_back({5, -1, j, n.empty() ? cls : n + " · " + cls, Loc("STR_OP_ME_T_EMPTY"), u.position});
    }
    for (int j = 0; j < t->sensors.Size(); j++)
    {
        const ArcadeSensorInfo& si = t->sensors[j];
        const std::string n = si.text.GetLength() ? (const char*)si.text : (const char*)si.name;
        if (match(n) || match((const char*)si.name))
            hits.push_back(
                {2, -1, j, n.empty() ? Fmt("STR_OP_ME_TRIGN", j + 1) : n, Loc("STR_OP_ME_TRIGGER"), si.position});
    }
    for (int j = 0; j < t->markers.Size(); j++)
    {
        const ArcadeMarkerInfo& m = t->markers[j];
        if (match((const char*)m.name) || match((const char*)m.text))
            hits.push_back({3, -1, j, (const char*)m.name, Loc("STR_OP_ME_T_MARKERS"), m.position});
    }
    auto go = [&](const Hit& h)
    {
        switch (h.kind)
        {
            case 0:
                SelectUnit(d, h.g, h.i, true);
                break;
            case 5:
                SelectUnit(d, -1, h.i, true);
                break;
            case 1:
                SelectGroup(d, h.g, true);
                break;
            default:
                t->ClearSelection();
                if (h.kind == 2)
                    (h.g >= 0 ? t->groups[h.g].sensors[h.i] : t->sensors[h.i]).selected = true;
                else if (h.kind == 3)
                    t->markers[h.i].selected = true;
                CenterOn(d, h.pos);
                break;
        }
        S.modal = MNone;
        S.focus = FNone;
    };
    if (S.findGo)
    {
        S.findGo = false;
        if (!hits.empty())
        {
            go(hits[0]);
            return;
        }
    }
    const float rowH = 0.032f;
    for (size_t k = 0; k < hits.size() && c + rowH < bottom; k++)
    {
        Rect r{x, c, iw, rowH - 0.003f};
        if (Hover(r))
            Fill(r, Rgba(232, 137, 47, 0.16f * F.alpha));
        Text(0.0165f, x + 0.008f * ux, c + 0.007f, Txt(), Fit(0.0165f, hits[k].name, iw * 0.6f));
        Text(0.0140f, x + iw * 0.65f, c + 0.009f, Dim(), Fit(0.014f, hits[k].meta, iw * 0.34f));
        if (Clicked(r))
        {
            go(hits[k]);
            return;
        }
        c += rowH;
    }
    if (hits.empty())
        Text(0.0165f, x, c, Dim(), Loc("STR_OP_ME_EMPTYLIST"));
}

void SelectAll(DisplayArcadeMap* d)
{
    // what the current tool works with: units (F1 F2 F8 F9), triggers (F3), waypoints (F4), waypoints and triggers
    // (F5), markers (F6), strikes (F7)
    ArcadeTemplate* t = Tmpl(d);
    t->ClearSelection();
    const int tool = S.tool;
    for (int g = 0; g < t->groups.Size(); g++)
    {
        ArcadeGroupInfo& gi = t->groups[g];
        if (tool == 0 || tool == 1 || tool == 7 || tool == 8)
            for (int j = 0; j < gi.units.Size(); j++)
                gi.units[j].selected = true;
        if (tool == 3 || tool == 4)
            for (int j = 0; j < gi.waypoints.Size(); j++)
                gi.waypoints[j].selected = true;
        if (tool == 2 || tool == 4)
            for (int j = 0; j < gi.sensors.Size(); j++)
                gi.sensors[j].selected = true;
    }
    if (tool == 0 || tool == 1 || tool == 7 || tool == 8)
        for (int j = 0; j < t->emptyVehicles.Size(); j++)
            t->emptyVehicles[j].selected = true;
    if (tool == 2 || tool == 4)
        for (int j = 0; j < t->sensors.Size(); j++)
            t->sensors[j].selected = true;
    if (tool == 5)
        for (int j = 0; j < t->markers.Size(); j++)
            t->markers[j].selected = true;
    ClearClicks(d);
}

void Duplicate(DisplayArcadeMap* d)
{
    // the selection with its routes and triggers, 25 m to the south-east, selected
    ArcadeTemplate* t = Tmpl(d);
    ArcadeTemplate tmp;
    if (!Ops::ExtractSelection(*t, tmp))
        return;
    Vector3 sum = VZero;
    int n = 0;
    tmp.CalculateCenter(sum, n, false);
    if (n == 0)
        return;
    const Vector3 c = sum / (float)n;
    Ops::Place(*t, tmp, c + Vector3(25, 0, -25), 0, -1, 0);
    ClearClicks(d);
    d->ShowButtons();
    S.dirty = true;
    Toast(Loc("STR_OP_ME_DUPLICATED"));
}

// cursor in the map's own (dialog) space -> world
bool CursorWorld(CStaticMapArcade* map, Vector3& out)
{
    auto& in = InputSubsystem::Instance();
    const float x = 0.5f + in.GetCursorX() * 0.5f, y = 0.5f + in.GetCursorY() * 0.5f;
    out = map->ScreenToWorld(DrawCoord(x, y));
    return true;
}

// nearest unit to a world point within a few pixels
bool NearestUnit(ArcadeTemplate* t, CStaticMapArcade* map, Vector3Par p, int& ig, int& iu)
{
    const DrawCoord c = map->WorldToScreen(p);
    float best = 18.0f * map->_hScreen / 480.0f;
    ig = iu = -1;
    for (int g = 0; g < t->groups.Size(); g++)
        for (int j = 0; j < t->groups[g].units.Size(); j++)
        {
            const DrawCoord q = map->WorldToScreen(t->groups[g].units[j].position);
            const float dx = (q.x - c.x) * map->_wScreen, dy = (q.y - c.y) * map->_hScreen;
            const float dist = sqrtf(dx * dx + dy * dy);
            if (dist < best)
                best = dist, ig = g, iu = j;
        }
    return ig >= 0;
}

void PreviewFrom(DisplayArcadeMap* d, Vector3Par pos)
{
    ArcadeTemplate* t = Tmpl(d);
    ArcadeGroupInfo* g = t->FindPlayerGroup();
    if (!g)
    {
        Toast(Loc("STR_OP_ME_CHK_NOPLAYER"));
        return;
    }
    ArcadeUnitInfo* me = t->FindPlayer();
    const Vector3 off = pos - me->position;
    std::vector<Vector3> keep;
    for (int j = 0; j < g->units.Size(); j++)
    {
        keep.push_back(g->units[j].position);
        Vector3 p = g->units[j].position + off;
        p[1] = GLOB_LAND->RoadSurfaceYAboveWater(p[0], p[2]);
        g->units[j].position = p;
    }
    {
        Theme::DialogUi dialogUi;
        d->OnButtonClicked(IDC_ARCMAP_PREVIEW); // the preview copies the template here
    }
    if (ArcadeGroupInfo* g2 = t->FindPlayerGroup())
        for (int j = 0; j < g2->units.Size() && j < (int)keep.size(); j++)
            g2->units[j].position = keep[j];
}
} // namespace

// ================================================================== public

bool PointOverScreen(const ScreenRect* widgets, int count, const ScreenRect& map, float x, float y)
{
    if (!map.In(x, y))
        return true;
    for (int i = 0; i < count; i++)
        if (widgets[i].In(x, y))
            return true;
    return false;
}

bool SelectionOpensUnitWindow(ArcadeTemplate& t, int* group, int* unit)
{
    const Sel s = Selection(&t);
    if (s.count != 1 || !s.unit)
        return false;
    if (group)
        *group = s.ug;
    if (unit)
        *unit = s.ui;
    return true;
}

bool Enabled()
{
    // Options > Game > Classic / Vanilla (game.cfg editorStyle, default Classic = the stock editor
    // screen); POSEIDON_EDITOR overrides it. See EditorStyle.hpp.
    return EditorStyle::Extended();
}

namespace
{
std::vector<Rect> s_labels; // this frame's map labels and symbols (2D space fractions)
bool LabelFree(const Rect& r)
{
    for (const Rect& o : s_labels)
        if (r.x < o.x + o.w && r.x + r.w > o.x && r.y < o.y + o.h && r.y + r.h > o.y)
            return false;
    return true;
}
void PlaceMapLabelObstacle(float x, float y, float w, float h)
{
    if (s_labels.size() < 4096)
        s_labels.push_back(Rect{x, y, w, h});
}
} // namespace

void BeginMapLabels()
{
    s_labels.clear();
}

bool PlaceMapLabel(float& x, float& y, float w, float h)
{
    // the place asked for, then a step down, up, two down... (a small stack)
    for (int k = 0; k < 7; k++)
    {
        const float step = (k + 1) / 2 * (h + 0.002f) * ((k & 1) ? 1.0f : -1.0f);
        Rect r{x, y + (k == 0 ? 0 : step), w, h};
        if (LabelFree(r))
        {
            y = r.y;
            s_labels.push_back(r);
            return true;
        }
    }
    return false;
}

bool WheelTaken(const CStaticMap* map)
{
    if (!s_display || !Enabled() || map != (const CStaticMap*)s_display->_map)
        return false;
    auto& in = InputSubsystem::Instance();
    return in.IsKeyDown(SDL_SCANCODE_LALT) || in.IsKeyDown(SDL_SCANCODE_RALT);
}

bool LayerOn(const CStaticMap* map, int layer)
{
    if (!s_display || !Enabled() || !map || map != (const CStaticMap*)s_display->_map)
        return true;
    return (S.layers & layer) != 0;
}

void DrawUnitSymbol(CStaticMap* map, const ArcadeUnitInfo& u, float px, float py, bool friendly, bool active,
                    int groupUnits, bool leader)
{
    const Rect2DPixel& c = map->_clipRect;
    if (px < c.x - 40 || py < c.y - 40 || px > c.x + c.w + 40 || py > c.y + c.h + 40)
        return;
    const int side = (int)u.side;
    Sym::Role r = Sym::Classify(u.vehicle);
    Sym::Affil a;
    if (side == TEmpty)
        a = (r == Sym::Role::Object || r == Sym::Role::Logic) ? Sym::Affil::None : Sym::Affil::Friend;
    else if (side == TLogic)
        a = Sym::Affil::None;
    else if (side == TCivilian)
        a = Sym::Affil::Neutral;
    else
        a = friendly ? Sym::Affil::Friend : Sym::Affil::Hostile;
    Sym::Style st;
    st.fill = Sym::SideColor(side);
    st.alpha = active ? 1.0f : 0.78f;
    st.selected = u.selected;
    st.echelon = leader ? Sym::EchelonFor(groupUnits) : Sym::Echelon::None;
    st.azimuth = u.azimut * (H_PI / 180.0f);
    const float h = (leader && groupUnits > 1 ? 15.0f : 12.5f) * map->_hScreen / 480.0f;
    const float hw = Sym::Draw(px, py, h, a, r, st);
    const float W2 = (float)GLOB_ENGINE->Width2D(), H2 = (float)GLOB_ENGINE->Height2D();
    // the symbol itself is an obstacle for the labels that follow
    {
        float ox = (px - hw) / W2, oy = (py - h * 0.8f) / H2;
        PlaceMapLabelObstacle(ox, oy, 2 * hw / W2, h * 1.6f / H2);
    }
    // labels: one per group (its leader: name or class, and the count), the
    // selected units, named empty vehicles; kept clear of each other
    const bool lone = side == TEmpty || groupUnits <= 1;
    if (LayerOn(map, LLabels) && (leader || u.selected || (lone && u.name.GetLength() > 0)))
    {
        std::string label = u.name.GetLength() > 0 ? std::string((const char*)u.name) : CfgName(u.vehicle);
        if (leader && groupUnits > 1)
            label += " · " + std::to_string(groupUnits);
        Font* f = Theme::BodyFont();
        const float size = 0.0165f;
        const float tw = Theme::TextW(f, size, label.c_str());
        float bx = px / W2 - tw * 0.5f - 0.003f, by = (py + std::max(hw, h * 0.6f) + 3) / H2;
        const float bw = tw + 0.006f, bh = size + 0.004f;
        if (PlaceMapLabel(bx, by, bw, bh))
        {
            Theme::Fill(bx, by, bw, bh, PackedColor(11, 13, 10, active ? 200 : 140));
            Theme::Text(f, size, bx + 0.003f, by + 0.001f, PackedColor(242, 236, 220, active ? 255 : 200),
                        label.c_str());
        }
    }
}

bool OnKeyDown(ControlsContainer* parent, unsigned key)
{
    auto* d = dynamic_cast<DisplayArcadeMap*>(parent);
    if (!d || !Enabled() || d != s_display)
        return false;
    auto& in = InputSubsystem::Instance();
    const bool ctrl = in.IsKeyDown(SDL_SCANCODE_LCTRL) || in.IsKeyDown(SDL_SCANCODE_RCTRL);
    const bool shift = in.IsKeyDown(SDL_SCANCODE_LSHIFT) || in.IsKeyDown(SDL_SCANCODE_RSHIFT);
    // a text field takes the keys
    if (S.focus != FNone)
    {
        std::string* field = FocusField();
        switch (key)
        {
            case SDLK_ESCAPE:
                S.focus = FNone;
                return true;
            case SDLK_RETURN:
            case SDLK_KP_ENTER:
                if (S.focus == FFind)
                    S.findGo = true; // the first result
                S.focus = FNone;
                return true;
            case SDLK_BACKSPACE:
                PopUtf8(*field);
                return true;
            default:
                if (key >= SDLK_F1 && key <= SDLK_F12)
                    break;
                return true; // the char comes through OnChar
        }
    }
    S.dirty = true; // keys may change the template (Del, stock shortcuts)
    if (key >= SDLK_F1 && key <= SDLK_F9)
    {
        if (int(key - SDLK_F1) == kNoStrikes)
            Toast(Loc("STR_OP_ME_NOSTRIKES"));
        else
            SetTool(d, int(key - SDLK_F1));
        return true;
    }
    // ---- the hotkeys (kHotkeys lists them for the help window)
    if (key == SDLK_F10 || (shift && key == SDLK_SLASH))
    {
        S.modal = S.modal == MHelp ? MNone : MHelp;
        return true;
    }
    if (ctrl && key == 'd')
    {
        Duplicate(d);
        return true;
    }
    if (ctrl && key == 'a')
    {
        SelectAll(d);
        return true;
    }
    if (ctrl && key == 'f')
    {
        S.modal = MFind;
        S.focus = FFind;
        return true;
    }
    if (!ctrl && key == 'h')
    {
        S.hideUi = !S.hideUi;
        S.popup = PNone;
        return true;
    }
    if (!ctrl && key == SDLK_SPACE)
    {
        Vector3 p;
        if (S.mapRect.In(F.mx, F.my) && CursorWorld(d->_map, p))
            PreviewFrom(d, p);
        else
        {
            Theme::DialogUi dialogUi;
            d->OnButtonClicked(IDC_ARCMAP_PREVIEW);
        }
        return true;
    }
    if (!ctrl && key >= '1' && key <= '5' && (S.tool == 0 || S.tool == 1))
    {
        const int tab = int(key - '1');
        if (S.tool == 0)
            S.sideTab[0] = tab;
        else if (tab < 3)
            S.sideTab[1] = tab;
        S.scroll[S.tool] = 0;
        return true;
    }
    if (ctrl && (key == SDLK_LEFTBRACKET || key == SDLK_RIGHTBRACKET))
    {
        TogglePanel(key == SDLK_LEFTBRACKET);
        return true;
    }
    if (ctrl && key == 'z')
    {
        Undo(d, shift);
        return true;
    }
    if (ctrl && key == 'y')
    {
        Undo(d, true);
        return true;
    }
    if (ctrl && key == 's')
    {
        QuickSave(d);
        return true;
    }
    if (ctrl && key == 'c')
    {
        CopySelection(d);
        return true;
    }
    if (ctrl && key == 'v' && !shift)
    {
        Paste(d);
        return true;
    }
    if (!ctrl && key == 'r')
    {
        if (!S.armedClass.empty() || S.armedGroup >= 0 || S.armedTpl >= 0)
            S.placeRot = (S.placeRot + (shift ? 315 : 45)) % 360;
        else
            RotateSelection(d, shift ? -15.0f : 15.0f);
        return true;
    }
    if (key == SDLK_ESCAPE)
    {
        if (S.popup != PNone || S.modal != MNone || S.pick != KNone || !S.armedClass.empty() || S.armedGroup >= 0 ||
            S.armedTpl >= 0 || S.tplForm)
        {
            S.popup = PNone;
            S.modal = MNone;
            S.pick = KNone;
            S.armedClass.clear();
            S.armedGroup = S.armedTpl = -1;
            S.ghostValid = false;
            S.tplForm = false;
            return true;
        }
    }
    return false;
}

bool OnChar(ControlsContainer* parent, unsigned ch)
{
    auto* d = dynamic_cast<DisplayArcadeMap*>(parent);
    if (!d || !Enabled() || S.focus == FNone || ch < 32 || ch == 127)
        return false;
    std::string* field = FocusField();
    if (field->size() < 120)
        AppendUtf8(*field, ch);
    if (S.focus == FSearch)
        S.scroll[S.tool] = 0;
    return true;
}

bool MapInputBlocked(ControlsContainer* parent)
{
    auto* d = dynamic_cast<DisplayArcadeMap*>(parent);
    if (!d || !Enabled() || d != s_display)
        return false;
    if (S.modal != MNone || S.popup != PNone)
        return true;
    Theme::FullScreenUi fs;
    std::vector<ScreenRect> widgets;
    widgets.reserve(S.overMap.size());
    for (const Rect& r : S.overMap)
        widgets.push_back(ScreenRect{r.x, r.y, r.w, r.h});
    const ScreenRect map{S.mapRect.x, S.mapRect.y, S.mapRect.w, S.mapRect.h};
    // before the first frame the map's rectangle is not known yet: only the widgets count
    if (map.w <= 0 || map.h <= 0)
        return false;
    return PointOverScreen(widgets.data(), (int)widgets.size(), map, Theme::CursorX(), Theme::CursorY());
}

bool OnMapClick(ControlsContainer* parent, CStaticMapArcade* map, float x, float y)
{
    auto* d = dynamic_cast<DisplayArcadeMap*>(parent);
    if (!d || !Enabled() || S.pick == KNone)
        return false;
    S.focus = FNone;
    const Vector3 p = map->ScreenToWorld(DrawCoord(x, y));
    ArcadeTemplate* t = Tmpl(d);
    switch (S.pick)
    {
        case KRuler:
            if (!S.rulerHasA || S.rulerHasB)
                S.rulerA = p, S.rulerHasA = true, S.rulerHasB = false;
            else
                S.rulerB = p, S.rulerHasB = true;
            return true;
        case KPreview:
            S.pick = KNone;
            PreviewFrom(d, p);
            return true;
        case KJoin:
        {
            int tg, tu;
            S.pick = KNone;
            if (!NearestUnit(t, map, p, tg, tu))
            {
                Toast(Loc("STR_OP_ME_PICK_NONE"));
                return true;
            }
            const int targetId = t->groups[tg].units[tu].id;
            for (int guard = 0; guard < 256; guard++)
            {
                int ig = -1, iu = -1;
                t->FindUnit(targetId, ig, iu);
                if (ig < 0)
                    break;
                const int targetGroup = ig;
                int sg = -1, su = -1;
                for (int g = 0; g < t->groups.Size() && sg < 0; g++)
                    if (g != targetGroup)
                        for (int j = 0; j < t->groups[g].units.Size(); j++)
                            if (t->groups[g].units[j].selected)
                            {
                                sg = g, su = j;
                                break;
                            }
                if (sg < 0)
                    break;
                t->UnitChangeGroup(sg, su, targetGroup);
            }
            ClearClicks(d);
            S.dirty = true;
            Toast(Loc("STR_OP_ME_JOINED"));
            return true;
        }
        default:
            return false;
    }
}

bool OnMapDblClick(ControlsContainer* parent, CStaticMapArcade* map, float x, float y, bool emptySpot)
{
    auto* d = dynamic_cast<DisplayArcadeMap*>(parent);
    if (!d || !Enabled() || d != s_display)
        return false;
    S.focus = FNone;
    if (!emptySpot)
        return false; // editing what is there: the stock dialogs
    Vector3 p = map->ScreenToWorld(DrawCoord(x, y));
    p[1] = GLOB_LAND->RoadSurfaceY(p[0], p[2]);
    ArcadeTemplate* t = Tmpl(d);
    if ((S.tool == 0 || S.tool == 7) && !S.armedClass.empty())
    {
        PlaceUnit(d, S.armedClass, S.armedSide == 8 ? (int)TEmpty : S.armedSide, p);
        return true;
    }
    if (S.tool == 1 && S.armedGroup >= 0 && S.ghostValid)
    {
        Ops::Place(*t, S.ghost, p, S.placeRot * (H_PI / 180.0f), -1, 0);
        ClearClicks(d);
        d->ShowButtons();
        S.dirty = true;
        return true;
    }
    if (S.tool == 8)
    {
        if (S.armedTpl >= 0 && S.ghostValid)
        {
            Ops::Place(*t, S.ghost, p, S.placeRot * (H_PI / 180.0f), S.tplSide, (float)S.tplSpread);
            ClearClicks(d);
            d->ShowButtons();
            S.dirty = true;
            Toast(Loc("STR_OP_ME_TPL_PLACED"));
        }
        return true; // F8 / F9 never open the unit dialog
    }
    if (S.tool == 7)
    {
        OpenObjectWindow(p); // VBS1R editor: the object window (Object.dc.html)
        return true;
    }
    return false;
}

void DrawMapOverlay(CStaticMapArcade* map)
{
    if (!s_display || !Enabled() || map != s_display->_map)
        return;
    DisplayArcadeMap* d = s_display;
    ArcadeTemplate* t = Tmpl(d);
    const float W = map->_wScreen, H = map->_hScreen;
    // the ruler
    if (S.pick == KRuler && S.rulerHasA)
    {
        Vector3 b = S.rulerB;
        if (!S.rulerHasB)
            CursorWorld(map, b);
        const DrawCoord pa = map->WorldToScreen(S.rulerA), pb = map->WorldToScreen(b);
        const PackedColor c(232, 137, 47, 255);
        Sym::DashedLine(pa.x * W, pa.y * H, pb.x * W, pb.y * H, 2.2f, 10, 6, c);
        Theme::AaDisc(pa.x * W, pa.y * H, 4, c);
        Theme::AaDisc(pb.x * W, pb.y * H, 4, c);
        const float dx = b.X() - S.rulerA.X(), dz = b.Z() - S.rulerA.Z();
        float az = atan2f(dx, dz) * (180.0f / H_PI);
        if (az < 0)
            az += 360;
        char buf[64];
        snprintf(buf, sizeof(buf), "%.0f m · %03.0f°", sqrtf(dx * dx + dz * dz), az);
        Font* f = Theme::BodyFont();
        const float tw = Theme::TextW(f, 0.018f, buf);
        const float tx = (pa.x + pb.x) * 0.5f + 0.01f, ty = (pa.y + pb.y) * 0.5f - 0.03f;
        Theme::Fill(tx - 0.004f, ty - 0.002f, tw + 0.008f, 0.024f, PackedColor(11, 13, 10, 220));
        Theme::Text(f, 0.018f, tx, ty, PackedColor(232, 137, 47, 255), buf);
    }
    // the ghost of what a double click would place
    if (!d->Child() && S.mapRect.w > 0)
    {
        Vector3 cur;
        CursorWorld(map, cur);
        const DrawCoord cc = map->WorldToScreen(cur);
        const Rect2DPixel& clip = map->_clipRect;
        if (cc.x * W < clip.x || cc.y * H < clip.y || cc.x * W > clip.x + clip.w || cc.y * H > clip.y + clip.h)
            return;
        Sym::Style st;
        st.alpha = 0.55f;
        if ((S.tool == 0 || S.tool == 7) && !S.armedClass.empty())
        {
            st.fill = Sym::SideColor(S.armedSide == 8 ? 8 : S.armedSide);
            st.azimuth = S.placeRot * (H_PI / 180.0f);
            const Sym::Role r = Sym::Classify(S.armedClass.c_str());
            const Sym::Affil a = S.armedSide == 8   ? (r == Sym::Role::Object ? Sym::Affil::None : Sym::Affil::Friend)
                                 : S.armedSide == 3 ? Sym::Affil::Neutral
                                 : Friendly(t, S.armedSide) ? Sym::Affil::Friend
                                                            : Sym::Affil::Hostile;
            Sym::Draw(cc.x * W, cc.y * H, 13.0f * H / 480.0f, a, r, st);
        }
        else if (S.ghostValid && ((S.tool == 1 && S.armedGroup >= 0) || (S.tool == 8 && S.armedTpl >= 0)))
        {
            Vector3 sum = VZero;
            int n = 0;
            S.ghost.CalculateCenter(sum, n, false);
            if (n == 0)
                return;
            const Vector3 c = sum / (float)n;
            const float ang = S.placeRot * (H_PI / 180.0f);
            Matrix3 rot(MRotationY, -ang);
            auto place = [&](Vector3Par p) { return cur + rot * Vector3(p.X() - c.X(), 0, p.Z() - c.Z()); };
            // routes first
            for (int g = 0; g < S.ghost.groups.Size(); g++)
            {
                const ArcadeGroupInfo& gi = S.ghost.groups[g];
                if (gi.units.Size() == 0)
                    continue;
                DrawCoord prev = map->WorldToScreen(place(gi.units[0].position));
                for (int w = 0; w < gi.waypoints.Size(); w++)
                {
                    const DrawCoord q = map->WorldToScreen(place(gi.waypoints[w].position));
                    Sym::DashedLine(prev.x * W, prev.y * H, q.x * W, q.y * H, 1.6f, 8, 6,
                                    PackedColor(232, 137, 47, 150));
                    prev = q;
                }
            }
            for (int g = 0; g < S.ghost.groups.Size(); g++)
            {
                const ArcadeGroupInfo& gi = S.ghost.groups[g];
                for (int j = 0; j < gi.units.Size(); j++)
                {
                    const ArcadeUnitInfo& u = gi.units[j];
                    int side = S.tplSide >= 0 && S.tool == 8 ? S.tplSide : (int)u.side;
                    std::string cls = S.tplSide >= 0 && S.tool == 8 ? Ops::ClassForSide((const char*)u.vehicle, side)
                                                                    : std::string((const char*)u.vehicle);
                    const DrawCoord q = map->WorldToScreen(place(u.position));
                    st.fill = Sym::SideColor(side);
                    st.echelon = u.leader ? Sym::EchelonFor(gi.units.Size()) : Sym::Echelon::None;
                    st.azimuth = (u.azimut * (H_PI / 180.0f)) + ang;
                    Sym::Draw(q.x * W, q.y * H, (u.leader ? 14.0f : 11.5f) * H / 480.0f,
                              side == 3           ? Sym::Affil::Neutral
                              : Friendly(t, side) ? Sym::Affil::Friend
                                                  : Sym::Affil::Hostile,
                              Sym::Classify(cls.c_str()), st);
                }
            }
            for (int j = 0; j < S.ghost.emptyVehicles.Size(); j++)
            {
                const ArcadeUnitInfo& u = S.ghost.emptyVehicles[j];
                const DrawCoord q = map->WorldToScreen(place(u.position));
                st.fill = Sym::SideColor(8);
                st.echelon = Sym::Echelon::None;
                const Sym::Role r = Sym::Classify(u.vehicle);
                Sym::Draw(q.x * W, q.y * H, 12.0f * H / 480.0f,
                          r == Sym::Role::Object ? Sym::Affil::None : Sym::Affil::Friend, r, st);
            }
        }
    }
}

void DrawAndSimulate(DisplayArcadeMap* d, float alpha)
{
    if (!d || !GLOB_ENGINE || !GLOB_SCENE)
        return;
    if (!Enabled())
        return;
    s_display = d;
    ArcadeTemplate* t = Tmpl(d);
    if (!t || !d->_map)
        return;
    Theme::FullScreenUi fullScreen;
    F.W = (float)GLOB_ENGINE->Width2D();
    F.H = (float)GLOB_ENGINE->Height2D();
    F.ux = F.H > 0 ? F.H / F.W : 0.5625f;
    F.alpha = alpha;
    auto& in = InputSubsystem::Instance();
    F.mx = Theme::CursorX();
    F.my = Theme::CursorY();
    const bool child = d->Child() != nullptr;
    F.interactive = !child;
    if (S.serial != d->EditorSerial())
    {
        // a new editor: start clean
        S.serial = d->EditorSerial();
        // for scripted input (tests, captures): a full-window point (fx, fy) is the cursor
        // (2 * (x0 + fx * (x1 - x0)) - 1, 2 * (y0 + fy * (y1 - y0)) - 1)
        LOG_INFO(UI, "Editor screen: window {}x{}, dialog space x0={} x1={} y0={} y1={}", (int)F.W, (int)F.H,
                 Theme::FullToUiX(0), Theme::FullToUiX(1), Theme::FullToUiY(0), Theme::FullToUiY(1));
        S.prevDown = true;
        S.popup = PNone;
        S.modal = MNone;
        S.pick = KNone;
        S.focus = FNone;
        S.armedClass.clear();
        S.armedGroup = S.armedTpl = -1;
        S.ghostValid = false;
        S.savedAt.clear();
        S.autosavedAt.clear();
        S.lastAutosave = Glob.uiTime;
        S.tmpl = nullptr;
        S.expandedGroups.clear();
        S.rightOpen = false; // the tree + inspector: folded at every opening, Ctrl+] or its tab opens it
        S.rightK = 0;
        Ops::LoadClipboardIfEmpty();
        SetTool(d, std::clamp((int)d->_mode, 0, 5));
    }
    F.down = in.IsMouseLeftDown();
    F.click = F.down && !S.prevDown && F.interactive;
    if (!F.down && S.prevDown)
        S.dirty = true; // a drag on the map ended
    S.prevDown = F.down;
    F.clickUsed = false;
    F.wheel = F.interactive ? in.GetMouseWheel() : 0;
    if (S.hadChild && !child)
        S.dirty = true; // a dialog closed (OK may have changed the mission)
    S.hadChild = child;

    // popups own the click inside them; outside, a click closes them
    F.popupOwnsClick = false;
    if (S.popup != PNone || S.modal != MNone)
    {
        const bool inPopup =
            (S.popup != PNone && S.popupRect.In(F.mx, F.my)) || (S.modal != MNone && S.modalRect.In(F.mx, F.my));
        if (inPopup)
            F.popupOwnsClick = true;
        else if (F.click && S.popup != PNone)
        {
            S.popup = PNone;
            F.clickUsed = true; // only closes
        }
    }

    // the map between the panels (dialog space)
    // side panels: load their state once, ease towards open / collapsed
    if (!S.uiLoaded)
        LoadUiState();
    auto ease = [](float& k, bool open)
    {
        const float target = open ? 1.0f : 0.0f;
        k += (target - k) * 0.28f;
        if (fabsf(target - k) < 0.004f)
            k = target;
    };
    ease(S.leftK, S.leftOpen);
    ease(S.rightK, S.rightOpen);
    const float mx0 = S.hideUi ? 0 : (kRail + kLeft * S.leftK) * F.ux,
                mx1 = S.hideUi ? 1 : 1 - kRight * S.rightK * F.ux;
    const float top = S.hideUi ? 0 : kTop, bot = S.hideUi ? 1 : 1 - kStatus;
    S.mapRect = Rect{mx0, top, mx1 - mx0, bot - top};
    if (auto* map = dynamic_cast<Control*>(d->GetCtrl(IDC_MAP)))
    {
        const float x = Theme::FullToUiX(mx0), y = Theme::FullToUiY(top);
        const float w = Theme::FullToUiW(mx1 - mx0), h = Theme::FullToUiH(bot - top);
        if (fabsf(map->X() - x) > 1e-4f || fabsf(map->Y() - y) > 1e-4f || fabsf(map->W() - w) > 1e-4f ||
            fabsf(map->H() - h) > 1e-4f)
        {
            const Vector3 keep = d->_map->GetCenter();
            map->SetPos(x, y, w, h);
            d->_map->SetVisibleRect(x, y, w, h);
            static_cast<CStaticMap*>(d->_map)->Center(keep);
        }
    }

    // undo bookkeeping, autosave, the check
    if (t != S.tmpl)
        ResetTracking(t);
    if (S.dirty && !F.down && !child)
        Commit(d);
    if (S.checkedHash != S.hash && !F.down)
    {
        Ops::CheckMission(*t, d->_multiplayer, S.issues);
        S.checkedHash = S.hash;
    }
    if (!child)
        Autosave(d);

    // a click anywhere outside a field drops its focus
    if (F.click && S.focus != FNone)
        S.focus = FNone; // a field clicked this frame takes it again

    // Alt+wheel over the map turns the selection (5°, Shift 1°); the map does not zoom then (WheelTaken)
    if (F.wheel != 0 && S.mapRect.In(F.mx, F.my) &&
        (in.IsKeyDown(SDL_SCANCODE_LALT) || in.IsKeyDown(SDL_SCANCODE_RALT)))
    {
        const bool fine = in.IsKeyDown(SDL_SCANCODE_LSHIFT) || in.IsKeyDown(SDL_SCANCODE_RSHIFT);
        RotateSelection(d, (F.wheel > 0 ? 1.0f : -1.0f) * (fine ? 1.0f : 5.0f));
    }
    if (S.hideUi)
    {
        // H: only the map, a small note how to get the interface back
        S.overMap.clear();
        const std::string note = Loc("STR_OP_ME_HIDDEN");
        const float w = TextW(0.0145f, note) + 0.02f * F.ux;
        Rect r{0.5f - w * 0.5f, 0.012f, w, 0.03f};
        Fill(r, Rgba(11, 13, 10, 0.85f * F.alpha));
        Text(0.0145f, r.x + 0.01f * F.ux, r.y + 0.007f, Sand(F.alpha), note);
        DrawModal(d);
        DrawPopups(d);
        DevOpen(d);
        return;
    }
    DrawMapWidgets(d);
    DrawTopBar(d);
    DrawLeft(d);
    DrawRail(d);
    DrawRight(d);
    DrawPanelTabs(d);
    DrawStatus(d);
    DrawModal(d);
    DrawPopups(d);
    DevOpen(d);

    if (F.interactive)
    {
        static int s_lastHover = -1;
        (void)s_lastHover;
    }
}
} // namespace Poseidon::EditorScreen
