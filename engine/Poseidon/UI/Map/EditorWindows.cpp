// The mission editor's windows - see EditorWindows.hpp.
//
// Ported from the VBS1 Remastered fork (GPL-3.0-or-later): UI/Map/EditorWindows.cpp. Same primitives
// and proportions as the unit window (EditorHud, the concept's 1920x1080 frame scaled by H / 1080): a
// header with the title, columns of sections, a footer with Cancel / OK. Each frame the hit list is
// rebuilt while drawing; the stock dialog's controls are read and set by idc. The fork's strike window
// and its Russian texts are left out. See THIRD_PARTY_NOTICES.md.
#include <Poseidon/UI/Map/EditorWindows.hpp>
#include <Poseidon/UI/Editor/EditorStyle.hpp>

#include <Poseidon/Core/Global.hpp>
#include <Poseidon/Core/resincl.hpp>
#include <Poseidon/UI/Editor/EditorHud.hpp>
#include <Poseidon/UI/Editor/EditorTheme.hpp>
#include <Poseidon/UI/Map/TacticalSymbols.hpp>
#include <Poseidon/Graphics/Core/Engine.hpp>
#include <Poseidon/Input/InputSubsystem.hpp>
#include <Poseidon/IO/ParamFileExt.hpp>
#include <Poseidon/UI/Controls/UIControls.hpp>
#include <Poseidon/UI/Controls/UIControlsWidgets.hpp>
#include <Poseidon/UI/Locale/Stringtable/Stringtable.hpp>
#include <Poseidon/UI/Map/UIMap.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

namespace Poseidon
{
namespace
{
using namespace EditorHud;
namespace Theme = EditorTheme;
namespace Sym = TacticalSymbols;

//! the fork's texts came in English and Russian; this port keeps the English
const char* T(const char* en, const char*)
{
    return en;
}
float Ease(float t)
{
    t = std::clamp(t, 0.0f, 1.0f);
    const float u = 1 - t;
    return 1 - u * u * u;
}

// the stock text fields in the window's face (the unit window's resource does
// this in config; here the existing controls are restyled in place)
struct EditLook : public CEdit
{
    static void Apply(CEdit* e)
    {
        static Ref<Font> font;
        if (!font)
            font = GEngine->LoadFont(GetFontID("cwrBodyB48"));
        auto* a = static_cast<EditLook*>(e);
        if (font)
            a->_font = font;
        a->_size = 0.0158f * Theme::FullToUiH(1);
        a->_ftColor = PackedColor(Color(0.95f, 0.93f, 0.86f, 1));
        a->_selColor = PackedColor(Color(0.91f, 0.54f, 0.18f, 0.45f));
    }
};

//! the controls lists of a display are protected; a pointer to member through a derived type reaches them
struct ContainerPeek : ControlsContainer
{
    static RefArray<Control>& Foreground(ControlsContainer* c) { return c->*(&ContainerPeek::_controlsForeground); }
    static RefArray<Control>& Background(ControlsContainer* c) { return c->*(&ContainerPeek::_controlsBackground); }
};

//! a stock button's text (protected)
struct ButtonLook : public CButton
{
    static RString Text(CButton* b) { return static_cast<ButtonLook*>(b)->_text; }
};

struct Hit
{
    float x, y, w, h;
    std::function<void()> fn;
};

class CEdWindow : public Control
{
    Display* _d;
    EditorWindows::Kind _kind;
    float _ox = 0, _oy = 0, _sx = 1, _sy = 1, _W = 1920, _H = 1080, _s = 1;
    float _mx = -1, _my = -1;
    std::vector<Hit> _hits;
    std::vector<std::array<float, 4>> _holes;
    struct Placed
    {
        int idc;
        float x, y, w, h;
    };
    std::vector<Placed> _placed;
    std::vector<int> _styled;
    struct Popup
    {
        bool open = false;
        float x = 0, y = 0, w = 0, rowH = 0;
        std::vector<std::string> labels;
        int cur = -1, scroll = 0;
        std::function<void(int)> pick;
    } _pop;
    Foundation::UITime _openAt;
    std::function<void(float)> _drag;
    float _dragX = 0, _dragW = 1;

  public:
    CEdWindow(Display* d, EditorWindows::Kind k)
        : Control(d, CT_STATIC, EditorWindows::kIdc, 0, 0, 0, 1, 1), _d(d), _kind(k)
    {
        _openAt = Glob.uiTime;
    }

    // ---------------------------------------------------------------- stock controls
    IControl* Ctrl(int idc) { return _d->GetCtrl(idc); }
    CCombo* Combo(int idc) { return dynamic_cast<CCombo*>(Ctrl(idc)); }
    CToolBox* Tool(int idc) { return dynamic_cast<CToolBox*>(Ctrl(idc)); }
    CSlider* Slider(int idc) { return dynamic_cast<CSlider*>(Ctrl(idc)); }
    CEdit* Edit(int idc) { return dynamic_cast<CEdit*>(Ctrl(idc)); }
    bool Has(int idc) { return Ctrl(idc) != nullptr; }
    float EditNum(int idc, float def)
    {
        CEdit* e = Edit(idc);
        if (!e)
            return def;
        RString t = e->GetText();
        return t.GetLength() ? (float)atof(t) : def;
    }
    void SetEditNum(int idc, float v)
    {
        if (CEdit* e = Edit(idc))
        {
            char b[32];
            snprintf(b, sizeof(b), "%g", v);
            e->SetText(b);
        }
    }
    RString ComboData(int idc)
    {
        CCombo* c = Combo(idc);
        return c && c->GetCurSel() >= 0 ? c->GetData(c->GetCurSel()) : RString();
    }

    // ---------------------------------------------------------------- space
    float UiX(float px) const { return _ox + px / _W * _sx; }
    float UiY(float py) const { return _oy + py / _H * _sy; }
    float PxX(float ux) const { return (ux - _ox) / _sx * _W; }
    float PxY(float uy) const { return (uy - _oy) / _sy * _H; }
    void TakeSpace()
    {
        _ox = Theme::FullToUiX(0);
        _oy = Theme::FullToUiY(0);
        _sx = Theme::FullToUiW(1);
        _sy = Theme::FullToUiH(1);
        _W = (float)GEngine->Width();
        _H = (float)GEngine->Height();
        _s = _H / 1080.0f;
    }
    bool Over(float x, float y, float w, float h) const { return _mx >= x && _mx < x + w && _my >= y && _my < y + h; }
    void AddHit(float x, float y, float w, float h, std::function<void()> fn)
    {
        _hits.push_back({x, y, w, h, std::move(fn)});
    }

    // ---------------------------------------------------------------- widgets (the unit window's)
    void Label(float x, float y, const char* t, PackedColor c = CSand(0.75f)) { Text(FMono, 13 * _s, x, y, c, t); }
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
    void Dropdown(float x, float y, float w, float h, const RString& text, const std::vector<std::string>& labels,
                  int cur, std::function<void(int)> pick, bool enabled = true)
    {
        const bool on = enabled && labels.size() > 1;
        const bool hv = on && Over(x, y, w, h);
        Rect(x, y, w, h, Col(0, 0, 0, hv ? 0.55f : 0.4f));
        Outline(x, y, w, h, hv ? COrange(0.8f) : CBorder(on ? 0.4f : 0.18f));
        TextMid(FBody, 14 * _s, x + 9 * _s, y + 0.5f * h, on ? CInk() : CSand(enabled ? 0.85f : 0.45f),
                Fit(FBody, 14 * _s, text, w - 30 * _s), -1, false);
        if (on)
        {
            const float tx = x + w - 12 * _s, ty = y + 0.5f * h, ts = 4.5f * _s;
            const float xy[6] = {tx - ts, ty - ts * 0.5f, tx + ts, ty - ts * 0.5f, tx, ty + ts * 0.6f};
            EditorHud::Poly(xy, 3, COrange(0.9f));
            AddHit(x, y, w, h, [this, x, y, w, h, labels, cur, pick]() { OpenPopup(x, y + h, w, labels, cur, pick); });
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
        // the list as wide as its longest item (the unit window's rule)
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
    void Segments(float x, float y, float w, float h, const std::vector<std::string>& labels, int cur,
                  std::function<void(int)> pick)
    {
        const int n = (int)labels.size();
        if (n == 0)
            return;
        const float gap = 3 * _s, bw = (w - gap * (n - 1)) / n;
        for (int i = 0; i < n; i++)
        {
            const float bx = x + i * (bw + gap);
            const bool on = i == cur, hv = Over(bx, y, bw, h);
            Rect(bx, y, bw, h, on ? COrange() : Col(28, 30, 25, hv ? 1.0f : 0.95f));
            TextMid(FBody, 13.5f * _s, bx + 0.5f * bw, y + 0.5f * h, on ? Col(20, 14, 6) : CSand(hv ? 1.0f : 0.85f),
                    Fit(FBody, 13.5f * _s, labels[i].c_str(), bw - 6 * _s), 0, false);
            AddHit(bx, y, bw, h, [pick, i]() { pick(i); });
        }
    }
    void SliderW(float x, float y, float w, float t, const char* label, const char* value,
                 std::function<void(float)> set)
    {
        Label(x, y, label);
        Text(FMono, 12 * _s, x + w, y, CInk(0.9f), value, 1);
        const float ty = y + 22 * _s, th = 5 * _s;
        t = std::clamp(t, 0.0f, 1.0f);
        Rect(x, ty, w, th, Col(255, 255, 255, 0.08f));
        Rect(x, ty, w * t, th, COrange(0.85f));
        const float kx = x + w * t;
        Rect(kx - 4 * _s, ty - 5 * _s, 8 * _s, th + 10 * _s, CInk());
        AddHit(x - 4 * _s, ty - 9 * _s, w + 8 * _s, th + 18 * _s,
               [this, x, w, set]()
               {
                   _drag = set;
                   _dragX = x;
                   _dragW = w;
                   _drag(std::clamp((_mx - x) / w, 0.0f, 1.0f));
               });
    }

    // ---------------------------------------------------------------- stock fields
    //! a stock combo / toolbox: segments when there are few choices and room, else a drop-down
    float Choice(int idc, float x, float y, float w, const char* label, bool preferSegments = true)
    {
        IControl* c = Ctrl(idc);
        if (!c)
            return y;
        std::vector<std::string> l;
        int cur = -1;
        std::function<void(int)> set;
        if (CCombo* cb = Combo(idc))
        {
            for (int i = 0; i < cb->GetSize(); i++)
                l.push_back((const char*)cb->GetText(i));
            cur = cb->GetCurSel();
            set = [this, idc](int i)
            {
                if (CCombo* c2 = Combo(idc))
                    c2->SetCurSel(i);
            };
        }
        else if (CToolBox* tb = Tool(idc))
        {
            for (int i = 0; i < tb->GetSize(); i++)
                l.push_back((const char*)tb->GetText(i));
            cur = tb->GetCurSel();
            set = [this, idc](int i)
            {
                if (CToolBox* t2 = Tool(idc))
                {
                    t2->SetCurSel(i);
                    _d->OnToolBoxSelChanged(idc, i); // as a click on it would (the marker's kind shows its fields)
                }
            };
        }
        else
            return y;
        if (l.empty())
            return y;
        Label(x, y, label);
        y += 18 * _s;
        float widest = 0;
        for (const auto& s : l)
            widest = std::max(widest, TextW(FBody, 13.5f * _s, s.c_str()) + 14 * _s);
        if (preferSegments && l.size() <= 5 && widest * l.size() <= w)
            Segments(x, y, w, 32 * _s, l, cur, set);
        else
            Dropdown(x, y, w, 32 * _s, cur >= 0 ? RString(l[cur].c_str()) : RString("-"), l, cur, set);
        return y + 32 * _s + 14 * _s;
    }
    float StockSlider(int idc, float x, float y, float w, const char* label, const char* fmt)
    {
        CSlider* sl = Slider(idc);
        if (!sl)
            return y;
        float mn, mx;
        sl->GetRange(mn, mx);
        const float v = sl->GetThumbPos();
        char val[48];
        snprintf(val, sizeof(val), fmt, v, v * 100);
        SliderW(x, y, w, mx > mn ? (v - mn) / (mx - mn) : 0, label, val,
                [this, idc, mn, mx](float k)
                {
                    if (CSlider* s2 = Slider(idc))
                        s2->SetThumbPos(mn + k * (mx - mn));
                });
        return y + 42 * _s;
    }
    float Field(int idc, float x, float y, float w, const char* label, float h = 32)
    {
        CEdit* e = Edit(idc);
        if (!e)
            return y;
        if (std::find(_styled.begin(), _styled.end(), idc) == _styled.end())
        {
            EditLook::Apply(e);
            _styled.push_back(idc);
        }
        Label(x, y, label);
        y += 18 * _s;
        Rect(x, y, w, h * _s, Col(0, 0, 0, 0.45f));
        Outline(x, y, w, h * _s, CBorder(0.4f));
        _placed.push_back({idc, x + 4 * _s, y + 3 * _s, w - 8 * _s, h * _s - 6 * _s});
        _holes.push_back({x, y, w, h * _s});
        return y + h * _s + 14 * _s;
    }
    //! a number field with - / + steps
    float Number(int idc, float x, float y, float w, const char* label, float step, float mn, float mx,
                 const char* unit)
    {
        if (!Edit(idc))
            return y;
        Label(x, y, label);
        y += 18 * _s;
        const float h = 32 * _s, b = h;
        const float v = EditNum(idc, 0);
        Button(x, y, b, h, "-", false, v > mn,
               [this, idc, step, mn]() { SetEditNum(idc, std::max(mn, EditNum(idc, 0) - step)); });
        const float fw = w - 2 * b - 8 * _s;
        Rect(x + b + 4 * _s, y, fw, h, Col(0, 0, 0, 0.45f));
        Outline(x + b + 4 * _s, y, fw, h, CBorder(0.4f));
        if (std::find(_styled.begin(), _styled.end(), idc) == _styled.end())
        {
            EditLook::Apply(Edit(idc));
            _styled.push_back(idc);
        }
        _placed.push_back({idc, x + b + 10 * _s, y + 3 * _s, fw - 12 * _s - TextW(FMono, 12 * _s, unit), h - 6 * _s});
        _holes.push_back({x + b + 4 * _s, y, fw, h});
        Text(FMono, 12 * _s, x + b + 4 * _s + fw - 6 * _s, y + 9 * _s, CSand(0.6f), unit, 1);
        Button(x + w - b, y, b, h, "+", false, v < mx,
               [this, idc, step, mx]() { SetEditNum(idc, std::min(mx, EditNum(idc, 0) + step)); });
        return y + h + 14 * _s;
    }
    //! the stock timeout fields (min / mid / max, seconds) as one row of steppers
    float Timeouts(int idcMin, int idcMid, int idcMax, float x, float y, float w)
    {
        const float gap = 10 * _s, tw = (w - 2 * gap) / 3;
        const float y1 = Number(idcMin, x, y, tw, T("Minimum", "Минимум"), 5, 0, 36000, T("s", "с"));
        Number(idcMid, x + tw + gap, y, tw, T("Middle", "Среднее"), 5, 0, 36000, T("s", "с"));
        Number(idcMax, x + 2 * (tw + gap), y, tw, T("Maximum", "Максимум"), 5, 0, 36000, T("s", "с"));
        return y1;
    }
    float IdcButton(int idc, float x, float y, float w, const char* label)
    {
        if (!Has(idc))
            return y;
        Button(x, y, w, 34 * _s, label, false, true, [this, idc]() { _d->OnButtonClicked(idc); });
        return y + 34 * _s + 14 * _s;
    }

    // ---------------------------------------------------------------- the windows
    void Header(float x, float y, float w, const char* title, const std::string& sub)
    {
        Text(FBody, 26 * _s, x + 24 * _s, y + 18 * _s, CInk(), title);
        Text(FMono, 13 * _s, x + 24 * _s, y + 54 * _s, CSand(0.7f), Fit(FMono, 13 * _s, sub.c_str(), w - 48 * _s));
        Rect(x, y + 80 * _s, w, 1, CBorder(0.2f));
    }
    void Footer(float x, float y, float w, const char* hint)
    {
        Rect(x, y, w, 1, CBorder(0.2f));
        Text(FMono, 12 * _s, x + 24 * _s, y + 20 * _s, CSand(0.6f), Fit(FMono, 12 * _s, hint, w - 400 * _s));
        const float by = y + 12 * _s, bh = 36 * _s;
        Button(x + w - 24 * _s - 140 * _s, by, 140 * _s, bh, LocalizeString("STR_DISP_OK"), true, true,
               [this]() { _d->Exit(IDC_OK); });
        Button(x + w - 24 * _s - 290 * _s, by, 140 * _s, bh, LocalizeString("STR_DISP_CANCEL"), false, true,
               [this]() { _d->Exit(IDC_CANCEL); });
    }

    void DrawWaypoint(float x, float y, float w, float h)
    {
        const float gap = 28 * _s, cw = (w - 2 * gap) / 3;
        float c1 = y, c2 = y, c3 = y;
        const float x1 = x, x2 = x + cw + gap, x3 = x + 2 * (cw + gap);
        SectionTitle(x1, c1, cw, T("Action", "Действие"));
        c1 += 36 * _s;
        c1 = Choice(IDC_ARCWP_TYPE, x1, c1, cw, T("Type", "Тип"), false);
        c1 = Choice(IDC_ARCWP_SEQ, x1, c1, cw, T("Order in the route", "Порядок в маршруте"), false);
        c1 = Field(IDC_ARCWP_DESC, x1, c1, cw, T("Description", "Описание"));
        c1 = Field(IDC_ARCWP_PLACE, x1, c1, cw, T("Placement radius, m", "Радиус размещения, м"));
        c1 = Choice(IDC_ARCWP_HOUSEPOS, x1, c1, cw, T("Position in the building", "Позиция в здании"), false);
        c1 = Choice(IDC_ARCWP_SHOW, x1, c1, cw, T("Show the waypoint", "Показывать точку"));
        SectionTitle(x2, c2, cw, T("Behaviour", "Поведение"));
        c2 += 36 * _s;
        c2 = Choice(IDC_ARCWP_COMBAT, x2, c2, cw, T("Behaviour", "Поведение"), false);
        c2 = Choice(IDC_ARCWP_SEMAPHORE, x2, c2, cw, T("Combat mode", "Режим огня"), false);
        c2 = Choice(IDC_ARCWP_FORM, x2, c2, cw, T("Formation", "Строй"), false);
        c2 = Choice(IDC_ARCWP_SPEED, x2, c2, cw, T("Speed", "Скорость"));
        c2 += 6 * _s;
        SectionTitle(x2, c2, cw, T("Wait", "Ожидание"), T("min / mid / max", "мин / сред / макс"));
        c2 += 36 * _s;
        c2 = Timeouts(IDC_ARCWP_TIMEOUT_MIN, IDC_ARCWP_TIMEOUT_MID, IDC_ARCWP_TIMEOUT_MAX, x2, c2, cw);
        SectionTitle(x3, c3, cw, T("Condition & scripts", "Условие и скрипты"));
        c3 += 36 * _s;
        c3 = Field(IDC_ARCWP_EXPCOND, x3, c3, cw, T("Condition", "Условие"), 64);
        c3 = Field(IDC_ARCWP_EXPACTIV, x3, c3, cw, T("On activation", "При активации"), 64);
        c3 = Field(IDC_ARCWP_SCRIPT, x3, c3, cw, T("Script", "Скрипт"));
        c3 = IdcButton(IDC_ARCWP_EFFECTS, x3, c3, cw,
                       T("Effects: camera, sound, title...", "Эффекты: камера, звук, титры…"));
        (void)h;
    }
    void DrawTrigger(float x, float y, float w, float h)
    {
        const float gap = 28 * _s, cw = (w - 2 * gap) / 3;
        float c1 = y, c2 = y, c3 = y;
        const float x1 = x, x2 = x + cw + gap, x3 = x + 2 * (cw + gap);
        SectionTitle(x1, c1, cw, T("Area & type", "Зона и тип"));
        c1 += 36 * _s;
        c1 = Choice(IDC_ARCSENS_RECT, x1, c1, cw, T("Shape", "Форма"));
        const float hw = (cw - 12 * _s) / 2;
        float a = Field(IDC_ARCSENS_A, x1, c1, hw, T("Axis A, m", "Ось A, м"));
        Field(IDC_ARCSENS_B, x1 + hw + 12 * _s, c1, hw, T("Axis B, m", "Ось B, м"));
        c1 = a;
        c1 = Field(IDC_ARCSENS_ANGLE, x1, c1, cw, T("Angle, °", "Угол, °"));
        c1 = Choice(IDC_ARCSENS_TYPE, x1, c1, cw, T("Type (end of the mission...)", "Тип (конец миссии…)"), false);
        c1 = Field(IDC_ARCSENS_TEXT, x1, c1, cw, T("Text", "Текст"));
        c1 = Field(IDC_ARCSENS_NAME, x1, c1, cw, T("Name (variable)", "Имя (переменная)"));
        c1 = Choice(IDC_ARCSENS_AGE, x1, c1, cw, T("Information age", "Давность сведений"), false);
        SectionTitle(x2, c2, cw, T("Activation", "Активация"));
        c2 += 36 * _s;
        c2 = Choice(IDC_ARCSENS_ACTIV, x2, c2, cw, T("Activated by", "Кто активирует"), false);
        c2 = Choice(IDC_ARCSENS_PRESENCE, x2, c2, cw, T("How", "Как"), false);
        c2 = Choice(IDC_ARCSENS_REPEATING, x2, c2, cw, T("Once / repeatedly", "Раз / повторно"));
        c2 = Choice(IDC_ARCSENS_INTERRUPT, x2, c2, cw, T("Countdown / timeout", "Отсчёт / таймер"));
        c2 = Timeouts(IDC_ARCSENS_TIMEOUT_MIN, IDC_ARCSENS_TIMEOUT_MID, IDC_ARCSENS_TIMEOUT_MAX, x2, c2, cw);
        SectionTitle(x3, c3, cw, T("Condition & scripts", "Условие и скрипты"));
        c3 += 36 * _s;
        c3 = Field(IDC_ARCSENS_EXPCOND, x3, c3, cw, T("Condition", "Условие"), 64);
        c3 = Field(IDC_ARCSENS_EXPACTIV, x3, c3, cw, T("On activation", "При активации"), 64);
        c3 = Field(IDC_ARCSENS_EXPDESACTIV, x3, c3, cw, T("On deactivation", "При деактивации"), 48);
        c3 = IdcButton(IDC_ARCSENS_EFFECTS, x3, c3, cw,
                       T("Effects: camera, sound, title...", "Эффекты: камера, звук, титры…"));
        (void)h;
    }
    void DrawMarker(float x, float y, float w, float h)
    {
        const float gap = 28 * _s, cw = (w - gap) / 2;
        float c1 = y, c2 = y;
        const float x1 = x, x2 = x + cw + gap;
        SectionTitle(x1, c1, cw, T("Marker", "Маркер"));
        c1 += 36 * _s;
        c1 = Field(IDC_ARCMARK_NAME, x1, c1, cw, T("Name", "Имя"));
        c1 = Field(IDC_ARCMARK_TEXT, x1, c1, cw, T("Text on the map", "Текст на карте"));
        c1 = Choice(IDC_ARCMARK_MARKER, x1, c1, cw, T("Kind", "Вид"));
        c1 = Choice(IDC_ARCMARK_TYPE, x1, c1, cw, T("Icon", "Значок"), false);
        c1 = Choice(IDC_ARCMARK_COLOR, x1, c1, cw, T("Colour", "Цвет"), false);
        c1 = Choice(IDC_ARCMARK_FILL, x1, c1, cw, T("Fill", "Заливка"), false);
        SectionTitle(x2, c2, cw, T("Size & angle", "Размер и угол"));
        c2 += 36 * _s;
        c2 = Field(IDC_ARCMARK_A, x2, c2, cw, T("Axis A", "Ось A"));
        c2 = Field(IDC_ARCMARK_B, x2, c2, cw, T("Axis B", "Ось B"));
        c2 = Field(IDC_ARCMARK_ANGLE, x2, c2, cw, T("Angle, °", "Угол, °"));
        Wrap(x2, c2 + 8 * _s, cw,
             T("Markers are seen on the player's map. A unit tied to markers (Groups, drag to a marker) starts at a "
               "random one of them.",
               "Маркеры видны на карте игрока. Боец, привязанный к маркерам (Группы, протянуть к маркеру), появляется "
               "у случайного из них."));
        (void)h;
    }
    void Wrap(float x, float y, float w, const char* text)
    {
        std::string line, word, t = std::string(text) + " ";
        float ly = y;
        for (char ch : t)
        {
            if (ch != ' ')
            {
                word += ch;
                continue;
            }
            const std::string trial = line.empty() ? word : line + " " + word;
            if (TextW(FMono, 12.5f * _s, trial.c_str()) > w && !line.empty())
            {
                Text(FMono, 12.5f * _s, x, ly, CSand(0.6f), line.c_str());
                ly += 18 * _s;
                line = word;
            }
            else
                line = trial;
            word.clear();
        }
        if (!line.empty())
            Text(FMono, 12.5f * _s, x, ly, CSand(0.6f), line.c_str());
    }
    void DrawGroup(float x, float y, float w, float h)
    {
        const float gap = 28 * _s, cw = (w - gap) / 2;
        float c1 = y, c2 = y;
        const float x1 = x, x2 = x + cw + gap;
        SectionTitle(x1, c1, cw, T("Group", "Группа"));
        c1 += 36 * _s;
        c1 = Choice(IDC_ARCGRP_SIDE, x1, c1, cw, T("Side", "Сторона"));
        c1 = Choice(IDC_ARCGRP_TYPE, x1, c1, cw, T("Kind", "Род"), false);
        c1 = Choice(IDC_ARCGRP_NAME, x1, c1, cw, T("Group", "Группа"), false);
        c1 = Number(IDC_ARCGRP_AZIMUT, x1, c1, cw, T("Azimuth", "Азимут"), 15, 0, 359, "°");
        // the group's make-up from the config, with the map's symbols
        SectionTitle(x2, c2, cw, T("Who is in it", "Состав"));
        c2 += 36 * _s;
        const RString side = ComboData(IDC_ARCGRP_SIDE), type = ComboData(IDC_ARCGRP_TYPE),
                      name = ComboData(IDC_ARCGRP_NAME);
        const ParamEntry* g = nullptr;
        if (side.GetLength() && type.GetLength() && name.GetLength())
            if (const ParamEntry* cg = Pars.FindEntry("CfgGroups"))
                if (const ParamEntry* s = cg->FindEntry(side))
                    if (const ParamEntry* t = s->FindEntry(type))
                        g = t->FindEntry(name);
        int n = 0;
        for (int i = 0; g && i < g->GetEntryCount() && c2 < y + h - 40 * _s; i++)
        {
            const ParamEntry& u = g->GetEntry(i);
            if (!u.IsClass())
                continue;
            const RString cls = u.ReadValue("vehicle", RString());
            const int sd = u.ReadValue("side", 1);
            Sym::Style st;
            st.fill = Sym::SideColor(sd);
            st.echelon = n == 0 ? Sym::EchelonFor(g->GetEntryCount()) : Sym::Echelon::None;
            Sym::Draw(x2 + 22 * _s, c2 + 14 * _s, 18 * _s,
                      sd == 1   ? Sym::Affil::Friend
                      : sd == 3 ? Sym::Affil::Neutral
                                : Sym::Affil::Hostile,
                      Sym::Classify(cls), st, Rect2DPixel(0, 0, _W, _H));
            const ParamEntry* v = Pars.FindEntry("CfgVehicles");
            const ParamEntry* ve = v ? v->FindEntry(cls) : nullptr;
            RString dn = ve ? ve->ReadValue("displayName", cls) : cls;
            TextMid(FBody, 14 * _s, x2 + 48 * _s, c2 + 14 * _s, CInk(), Fit(FBody, 14 * _s, dn, cw - 160 * _s), -1,
                    false);
            TextMid(FMono, 12 * _s, x2 + cw, c2 + 14 * _s, CSand(0.6f), u.ReadValue("rank", RString()), 1, false);
            c2 += 30 * _s;
            n++;
        }
        (void)h;
    }
    void DrawIntel(float x, float y, float w, float h)
    {
        const float gap = 28 * _s, cw = (w - 2 * gap) / 3;
        float c1 = y, c2 = y, c3 = y;
        const float x1 = x, x2 = x + cw + gap, x3 = x + 2 * (cw + gap);
        SectionTitle(x1, c1, cw, T("Date & time", "Дата и время"));
        c1 += 36 * _s;
        const float hw = (cw - 12 * _s) / 2;
        float a = Choice(IDC_INTEL_DAY, x1, c1, hw, T("Day", "День"), false);
        Choice(IDC_INTEL_MONTH, x1 + hw + 12 * _s, c1, hw, T("Month", "Месяц"), false);
        c1 = a;
        a = Choice(IDC_INTEL_HOUR, x1, c1, hw, T("Hour", "Час"), false);
        Choice(IDC_INTEL_MINUTE, x1 + hw + 12 * _s, c1, hw, T("Minute", "Минута"), false);
        c1 = a + 6 * _s;
        SectionTitle(x1, c1, cw, T("Resistance is friendly to", "Сопротивление дружит с"));
        c1 += 36 * _s;
        c1 = Choice(IDC_INTEL_RESISTANCE, x1, c1, cw, "");
        SectionTitle(x2, c2, cw, T("Weather now", "Погода сейчас"));
        c2 += 36 * _s;
        c2 = StockSlider(IDC_INTEL_WEATHER, x2, c2, cw, T("Overcast", "Облачность"), "%.2f");
        c2 = StockSlider(IDC_INTEL_FOG, x2, c2, cw, T("Fog", "Туман"), "%.2f");
        c2 += 10 * _s;
        SectionTitle(x2, c2, cw, T("Forecast", "Прогноз"));
        c2 += 36 * _s;
        c2 = StockSlider(IDC_INTEL_WEATHER_FORECAST, x2, c2, cw, T("Overcast", "Облачность"), "%.2f");
        c2 = StockSlider(IDC_INTEL_FOG_FORECAST, x2, c2, cw, T("Fog", "Туман"), "%.2f");
        SectionTitle(x3, c3, cw, T("Briefing", "Брифинг"));
        c3 += 36 * _s;
        c3 = Field(IDC_INTEL_BRIEFING_NAME, x3, c3, cw, T("Mission name", "Название миссии"));
        c3 = Field(IDC_INTEL_BRIEFING_DESC, x3, c3, cw, T("Description", "Описание"), 96);
        // ours: the winter snow switch of the stock intel dialog, with its own (changing) text
        if (auto* b = dynamic_cast<CButton*>(Ctrl(IDC_INTEL_WINTER_SNOW)))
        {
            c3 += 6 * _s;
            const RString text = ButtonLook::Text(b);
            c3 = IdcButton(IDC_INTEL_WINTER_SNOW, x3, c3, cw, text.GetLength() ? (const char*)text : "Winter snow");
        }
        // MrDudeX's menu switch P1-5 (OP_SCRIPT_DIALECT=1): the script language button of the stock intel
        // dialog; it exists only with the switch on, and HideStock would otherwise hide it here
        if (auto* b = dynamic_cast<CButton*>(Ctrl(IDC_INTEL_SCRIPT_DIALECT)))
        {
            const RString text = ButtonLook::Text(b);
            c3 = IdcButton(IDC_INTEL_SCRIPT_DIALECT, x3, c3, cw,
                           text.GetLength() ? (const char*)text : "Script language");
        }
        (void)h;
    }
    // ---------------------------------------------------------------- frame
    void HideStock()
    {
        auto keep = [&](Control* c)
        {
            if (c == this)
                return true;
            for (const Placed& p : _placed)
                if (c->IDC() == p.idc)
                    return true;
            return false;
        };
        for (RefArray<Control>* list : {&ContainerPeek::Foreground(_d), &ContainerPeek::Background(_d)})
            for (int i = 0; i < list->Size(); i++)
                if (Control* c = (*list)[i])
                    c->ShowCtrl(keep(c));
        for (const Placed& p : _placed)
            if (CEdit* e = Edit(p.idc))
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
        {
            Theme::FullScreenUi full;
            BeginFrame();
            _mx = Theme::CursorX() * _W;
            _my = Theme::CursorY() * _H;
            _hits.clear();
            _holes.clear();
            _placed.clear();
            const float s = _s;
            const float k = Ease((Glob.uiTime - _openAt) / 0.28f);
            Rect(0, 0, _W, _H, Col(6, 8, 6, 0.86f * k));
            static const float widths[6] = {1500, 1500, 1100, 1100, 1500, 1500};
            static const float heights[6] = {860, 860, 640, 700, 900, 640};
            const float ww = std::min(widths[_kind] * s, _W - 40 * s), wh = std::min(heights[_kind] * s, _H - 60 * s);
            const float wx = 0.5f * (_W - ww), wy = 0.5f * (_H - wh) + 14 * s * (1 - k);
            Rect(wx, wy, ww, wh, Col(11, 13, 10, 0.97f * k + 0.03f));
            Outline(wx, wy, ww, wh, CBorder(0.35f));
            static const char* const titlesEn[6] = {"Waypoint", "Trigger", "Group",
                                                    "Marker",   "Strike",  "Date, weather & briefing"};
            static const char* const titlesRu[6] = {"Точка маршрута", "Триггер", "Группа",
                                                    "Маркер",         "Удар",    "Дата, погода и брифинг"};
            Header(wx, wy, ww, T(titlesEn[_kind], titlesRu[_kind]), Subtitle());
            const float bx = wx + 24 * s, by = wy + 100 * s, bw = ww - 48 * s, bh = wh - 100 * s - 70 * s;
            switch (_kind)
            {
                case EditorWindows::KWaypoint:
                    DrawWaypoint(bx, by, bw, bh);
                    break;
                case EditorWindows::KTrigger:
                    DrawTrigger(bx, by, bw, bh);
                    break;
                case EditorWindows::KGroup:
                    DrawGroup(bx, by, bw, bh);
                    break;
                case EditorWindows::KMarker:
                    DrawMarker(bx, by, bw, bh);
                    break;
                case EditorWindows::KIntel:
                    DrawIntel(bx, by, bw, bh);
                    break;
            }
            Footer(wx, wy + wh - 60 * s, ww,
                   T("[Enter] OK · [Esc] cancel · every field is saved in mission.sqm as before",
                     "[Enter] ОК · [Esc] отмена · все поля пишутся в mission.sqm как раньше"));
            DrawPopup();
        }
        HideStock();
        for (const Placed& p : _placed)
            if (CEdit* e = Edit(p.idc); e && e->IsVisible())
                e->OnDraw(alpha);
    }
    std::string Subtitle()
    {
        switch (_kind)
        {
            case EditorWindows::KWaypoint:
                return T("where the group goes and what it does there", "куда идёт группа и что делает на месте");
            case EditorWindows::KTrigger:
                return T("an area and a condition; what happens when it holds",
                         "зона и условие; что происходит, когда оно выполнено");
            case EditorWindows::KGroup:
                return T("a group from the config, placed where you clicked",
                         "группа из конфига, ставится в точку клика");
            case EditorWindows::KMarker:
                return T("a sign on the players' map", "знак на карте игроков");
            default:
                return T("for the whole mission", "для всей миссии");
        }
    }

    // ---------------------------------------------------------------- input
    bool IsInside(float x, float y) override
    {
        if (_pop.open)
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
                    Theme::PlayClick();
                    _pop.pick(i);
                }
                return;
            }
            _pop.open = false;
            return;
        }
        for (int i = (int)_hits.size() - 1; i >= 0; i--)
        {
            const Hit& h = _hits[i];
            if (_mx >= h.x && _mx < h.x + h.w && _my >= h.y && _my < h.y + h.h)
            {
                Theme::PlayClick();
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
        if (fabsf(dz) < 1e-4f || !_pop.open)
            return;
        const int rows = std::min((int)_pop.labels.size(), 14);
        _pop.scroll = std::clamp(_pop.scroll + (dz > 0 ? -1 : 1), 0, std::max(0, (int)_pop.labels.size() - rows));
    }
};
} // namespace

namespace EditorWindows
{
bool Enabled(Kind k)
{
    // the stock dialogs with the Classic editor style (the default, EditorStyle.hpp), or one by one:
    // POSEIDON_OLD_EDDLG=1 (all) / =waypoint,trigger,group,marker,intel
    if (!EditorStyle::Extended())
        return false;
    const char* e = getenv("POSEIDON_OLD_EDDLG");
    if (!e || !*e || *e == '0')
        return true;
    if (*e == '1' && e[1] == 0)
        return false;
    static const char* const names[6] = {"waypoint", "trigger", "group", "marker", "strike", "intel"};
    return strstr(e, names[k]) == nullptr;
}
Control* Create(ControlsContainer* display, Kind k)
{
    auto* d = dynamic_cast<Display*>(display);
    return d ? new CEdWindow(d, k) : nullptr;
}
} // namespace EditorWindows
} // namespace Poseidon
