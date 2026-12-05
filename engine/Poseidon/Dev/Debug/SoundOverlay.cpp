// Sound overlay (G2): see SoundOverlay.hpp.

#include <Poseidon/Dev/Debug/SoundOverlay.hpp>

#include <Poseidon/Audio/IAudioSystem.hpp>
#include <Poseidon/Graphics/Core/Engine.hpp>
#include <Poseidon/World/Scene/Scene.hpp>
#include <Poseidon/World/Scene/Camera/Camera.hpp>

// Logging.hpp (PCH) #defines DebugLog(), which collides with ImGui::DebugLog() (as in DebugOverlay.cpp)
#ifdef DebugLog
#undef DebugLog
#endif
#include <imgui.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <string>
#include <unordered_map>
#include <vector>

namespace Poseidon::Dev::SoundOverlay
{
namespace
{
bool s_enabled = false;

constexpr double kHold = 1.5;       // seconds a sound stays up after it stops
constexpr float kFallDbPerS = 30.f; // the shown level falls this fast (a peak meter), rises at once
constexpr float kFloorDb = -72.f;
constexpr int kListMax = 18;

struct Entry
{
    std::string name; // file name only
    bool is3D = false;
    Vector3 pos = VZero;
    WaveKind kind = WaveEffect;
    float shownDb = kFloorDb; // peak meter
    float maxDb = kFloorDb;   // loudest since it started
    double lastSeen = 0;
    bool playing = false;
};

std::unordered_map<const void*, Entry> s_entries;
double s_lastNow = 0;

double Now()
{
    using namespace std::chrono;
    return duration<double>(steady_clock::now().time_since_epoch()).count();
}

std::string ShortName(const char* path)
{
    std::string s = path ? path : "";
    const size_t slash = s.find_last_of("\\/");
    if (slash != std::string::npos)
        s = s.substr(slash + 1);
    const size_t dot = s.find_last_of('.');
    if (dot != std::string::npos && dot > 0)
        s = s.substr(0, dot);
    return s.empty() ? std::string("?") : s;
}

float ToDb(float peak)
{
    return peak > 1e-6f ? std::max(kFloorDb, 20.f * std::log10(peak)) : kFloorDb;
}

// loud red, then orange, yellow, green; quiet grey
ImU32 LevelColour(float db, float alpha)
{
    int r, g, b;
    if (db >= -6)
        r = 255, g = 60, b = 60;
    else if (db >= -18)
        r = 255, g = 150, b = 40;
    else if (db >= -30)
        r = 240, g = 230, b = 60;
    else if (db >= -48)
        r = 90, g = 230, b = 90;
    else
        r = 150, g = 150, b = 150;
    return IM_COL32(r, g, b, static_cast<int>(255 * std::clamp(alpha, 0.f, 1.f)));
}

const char* KindName(WaveKind k)
{
    switch (k)
    {
        case WaveSpeech:
            return "speech";
        case WaveMusic:
            return "music";
        default:
            return "";
    }
}

void Gather(double now, float dt)
{
    for (auto& kv : s_entries)
        kv.second.playing = false;
    if (GSoundsys)
    {
        std::vector<IAudioSystem::DiagSound> sounds;
        Vector3 listener;
        GSoundsys->DiagSounds(sounds, listener);
        const float master = GSoundsys->DiagMasterGain();
        for (const IAudioSystem::DiagSound& s : sounds)
        {
            Entry& e = s_entries[s.id];
            const std::string name = ShortName(s.name);
            if (e.name != name) // a new wave in a freed one's place
                e = Entry{};
            e.name = name;
            e.is3D = s.is3D;
            e.pos = s.pos;
            e.kind = s.kind;
            e.playing = true;
            e.lastSeen = now;
            const float db = ToDb(s.peak * master);
            e.shownDb = std::max(db, e.shownDb - kFallDbPerS * dt);
            e.maxDb = std::max(e.maxDb, db);
        }
    }
    for (auto it = s_entries.begin(); it != s_entries.end();)
    {
        Entry& e = it->second;
        if (!e.playing)
            e.shownDb = std::max(kFloorDb, e.shownDb - kFallDbPerS * dt);
        if (now - e.lastSeen > kHold)
            it = s_entries.erase(it);
        else
            ++it;
    }
}

struct View
{
    const Camera* cam = nullptr;
    Matrix4 inv;
    float x0 = 0, y0 = 0, w = 0, h = 0;
};

// where a 3D sound goes on the screen: a ring at its place, or (behind / off screen) an arrow at the edge pointing
// the way to turn. False for one on the listener (under 0.5 m: no direction; the list has it).
struct Placed
{
    const Entry* e = nullptr;
    ImVec2 at;
    bool edge = false;
    float dx = 0, dy = 0; // edge: the outward direction
    float alpha = 1;
    int more = 0; // sounds merged into this one
};

bool Place(const View& v, const Entry& e, const Vector3& listener, Placed& out)
{
    if (e.pos.Distance(listener) < 0.5f)
        return false;
    const Vector3 c = v.inv.FastTransform(e.pos);
    const float cx = v.x0 + v.w * 0.5f, cy = v.y0 + v.h * 0.5f;
    out.e = &e;
    if (c.Z() > 0.3f)
    {
        const float sx = cx + 0.5f * v.w * c.X() / c.Z() * v.cam->InvLeft();
        const float sy = cy - 0.5f * v.h * c.Y() / c.Z() * v.cam->InvTop();
        if (sx > v.x0 + 8 && sx < v.x0 + v.w - 8 && sy > v.y0 + 8 && sy < v.y0 + v.h - 8)
        {
            out.at = ImVec2(sx, sy);
            out.edge = false;
            return true;
        }
    }
    float dx = c.X(), dy = -c.Y();
    if (std::fabs(dx) < 1e-3f && std::fabs(dy) < 1e-3f)
        dx = 1;
    const float len = std::sqrt(dx * dx + dy * dy);
    dx /= len;
    dy /= len;
    // where that ray from the middle meets the edge (inset 28 px)
    const float hx = v.w * 0.5f - 28, hy = v.h * 0.5f - 28;
    const float t = std::min(std::fabs(dx) > 1e-4f ? hx / std::fabs(dx) : 1e9f,
                             std::fabs(dy) > 1e-4f ? hy / std::fabs(dy) : 1e9f);
    out.at = ImVec2(cx + dx * t, cy + dy * t);
    out.edge = true;
    out.dx = dx;
    out.dy = dy;
    return true;
}

bool Overlaps(const ImVec4& a, const ImVec4& b)
{
    return a.x < b.z && b.x < a.z && a.y < b.w && b.y < a.w;
}

// a label near `anchor` that overlaps none of `taken`: tried at the anchor, then a line lower / higher in turn;
// none free -> not drawn (the ring or arrow stays, the list has the name)
void Label(ImDrawList* dl, const View& v, std::vector<ImVec4>& taken, ImVec2 anchor, const char* text, ImU32 col,
           ImU32 shadow)
{
    const ImVec2 size = ImGui::CalcTextSize(text);
    const float step = size.y + 1;
    for (int k = 0; k < 9; k++)
    {
        const float off = (k == 0) ? 0.f : ((k & 1) ? 1.f : -1.f) * step * static_cast<float>((k + 1) / 2);
        const float x = std::clamp(anchor.x, v.x0 + 4, v.x0 + v.w - size.x - 4);
        const float y = std::clamp(anchor.y + off, v.y0 + 4, v.y0 + v.h - size.y - 4);
        const ImVec4 r(x - 1, y, x + size.x + 1, y + size.y);
        bool free = true;
        for (const ImVec4& t : taken)
            if (Overlaps(r, t))
            {
                free = false;
                break;
            }
        if (!free)
            continue;
        taken.push_back(r);
        dl->AddText(ImVec2(x + 1, y + 1), shadow, text);
        dl->AddText(ImVec2(x, y), col, text);
        return;
    }
}

void DrawPlaced(ImDrawList* dl, const View& v, std::vector<ImVec4>& taken, const Placed& p, const Vector3& listener)
{
    const Entry& e = *p.e;
    char label[180];
    if (p.more > 0)
        snprintf(label, sizeof(label), "%s  %.0f m  %.0f dB  +%d more", e.name.c_str(), e.pos.Distance(listener),
                 e.shownDb, p.more);
    else
        snprintf(label, sizeof(label), "%s  %.0f m  %.0f dB", e.name.c_str(), e.pos.Distance(listener), e.shownDb);
    const ImU32 col = LevelColour(e.shownDb, p.alpha);
    const ImU32 shadow = IM_COL32(0, 0, 0, static_cast<int>(200 * p.alpha));
    if (!p.edge)
    {
        const float radius = 5.f + 14.f * std::clamp((e.shownDb - kFloorDb) / -kFloorDb, 0.f, 1.f);
        dl->AddCircle(p.at, radius + 1.5f, shadow, 0, 4.f);
        dl->AddCircle(p.at, radius, col, 0, e.playing ? 2.5f : 1.2f);
        Label(dl, v, taken, ImVec2(p.at.x + radius + 4, p.at.y - 8), label, col, shadow);
        return;
    }
    const ImVec2 tip(p.at.x + p.dx * 16, p.at.y + p.dy * 16);
    const ImVec2 side(-p.dy * 9, p.dx * 9);
    dl->AddTriangleFilled(tip, ImVec2(p.at.x + side.x, p.at.y + side.y), ImVec2(p.at.x - side.x, p.at.y - side.y),
                          col);
    const ImVec2 size = ImGui::CalcTextSize(label);
    Label(dl, v, taken,
          ImVec2(p.at.x - p.dx * (size.x * 0.5f + 12) - size.x * 0.5f, p.at.y - p.dy * (size.y + 6) - size.y * 0.5f),
          label, col, shadow);
}
} // namespace

void SetEnabled(bool on)
{
    s_enabled = on;
    if (!on)
        s_entries.clear();
}

bool IsEnabled()
{
    return s_enabled;
}

void Toggle()
{
    SetEnabled(!s_enabled);
}

void Draw()
{
    if (!s_enabled)
        return;
    const double now = Now();
    const float dt = s_lastNow > 0 ? static_cast<float>(std::min(now - s_lastNow, 0.5)) : 0.f;
    s_lastNow = now;
    Gather(now, dt);

    ImDrawList* dl = ImGui::GetBackgroundDrawList();
    const ImGuiIO& io = ImGui::GetIO();
    if (!dl || io.DisplaySize.x <= 0)
        return;

    Vector3 listener = VZero;
    if (GSoundsys)
        listener = GSoundsys->GetListenerPosition();

    // the 3D view's rect (pillarbox / crop aware), as the diag overlay projects
    View v;
    float wl = 0, wt = 0, wr = 1, wb = 1;
    if (GEngine)
    {
        AspectSettings a;
        GEngine->GetAspectSettings(a);
        if (a.worldRight > a.worldLeft && a.worldBottom > a.worldTop)
        {
            wl = a.worldLeft;
            wt = a.worldTop;
            wr = a.worldRight;
            wb = a.worldBottom;
        }
    }
    v.x0 = wl * io.DisplaySize.x;
    v.y0 = wt * io.DisplaySize.y;
    v.w = (wr - wl) * io.DisplaySize.x;
    v.h = (wb - wt) * io.DisplaySize.y;
    v.cam = GScene ? GScene->GetCamera() : nullptr;

    // loudest first: the list's order, and the markers' (the loudest get the merge heads and the best label spots)
    std::vector<const Entry*> list;
    list.reserve(s_entries.size());
    // never heard: playing at no volume (the nature loops of the habitats not here are kept running at 0) - counted
    // in the header, not shown
    int silent = 0;
    for (const auto& kv : s_entries)
    {
        if (kv.second.maxDb <= kFloorDb + 0.5f)
        {
            silent += kv.second.playing ? 1 : 0;
            continue;
        }
        list.push_back(&kv.second);
    }
    // (the ones still playing first: the fading ones sink to the bottom of the list)
    std::sort(list.begin(), list.end(),
              [](const Entry* a, const Entry* b)
              { return a->playing != b->playing ? a->playing : a->shownDb > b->shownDb; });

    auto alphaOf = [&](const Entry& e) { return e.playing ? 1.f : static_cast<float>(1.0 - (now - e.lastSeen) / kHold); };

    // the list's box, reserved first so no marker label lands under it
    const float lineH = ImGui::GetTextLineHeight() + 2;
    const int rows = std::min<int>(static_cast<int>(list.size()), kListMax);
    const float x = v.x0 + 10, y = v.y0 + 10, boxW = 360;
    const ImVec4 box(x - 6, y - 4, x + boxW, y + lineH * (rows + 1) + 4);
    std::vector<ImVec4> taken{box};

    if (v.cam && v.w > 0 && v.h > 0)
    {
        v.inv = v.cam->GetInvTransform();
        // place, then merge what lands within 24 px of a louder one (a burst of impacts is one ring, "+N more")
        std::vector<Placed> heads;
        for (const Entry* e : list)
        {
            Placed p;
            if (!e->is3D || !Place(v, *e, listener, p))
                continue;
            p.alpha = alphaOf(*e);
            bool merged = false;
            for (Placed& h : heads)
            {
                const float ddx = h.at.x - p.at.x, ddy = h.at.y - p.at.y;
                if (h.edge == p.edge && ddx * ddx + ddy * ddy < 24.f * 24.f)
                {
                    h.more++;
                    h.alpha = std::max(h.alpha, p.alpha);
                    merged = true;
                    break;
                }
            }
            if (!merged)
                heads.push_back(p);
        }
        dl->PushClipRect(ImVec2(v.x0, v.y0), ImVec2(v.x0 + v.w, v.y0 + v.h), true);
        for (const Placed& h : heads)
            DrawPlaced(dl, v, taken, h, listener);
        dl->PopClipRect();
    }

    // the list
    dl->AddRectFilled(ImVec2(box.x, box.y), ImVec2(box.z, box.w), IM_COL32(0, 0, 0, 210), 4.f);
    char line[200];
    const int heard = static_cast<int>(std::count_if(list.begin(), list.end(), [](const Entry* e) { return e->playing; }));
    if (silent > 0)
        snprintf(line, sizeof(line), "Sounds: %d playing, %d silent   (Ctrl+Shift+F8 hides)", heard, silent);
    else
        snprintf(line, sizeof(line), "Sounds: %d playing   (Ctrl+Shift+F8 hides)", heard);
    dl->AddText(ImVec2(x, y), IM_COL32(230, 230, 230, 255), line);
    for (int i = 0; i < rows; i++)
    {
        const Entry& e = *list[i];
        const float a = alphaOf(e);
        const float ry = y + lineH * (i + 1);
        // level bar: -72 .. 0 dB over 70 px
        const float frac = std::clamp((e.shownDb - kFloorDb) / -kFloorDb, 0.f, 1.f);
        dl->AddRectFilled(ImVec2(x, ry + 3), ImVec2(x + 70, ry + lineH - 3), IM_COL32(60, 60, 60, static_cast<int>(200 * a)));
        dl->AddRectFilled(ImVec2(x, ry + 3), ImVec2(x + 70 * frac, ry + lineH - 3), LevelColour(e.shownDb, a));
        const char* kind = KindName(e.kind);
        if (e.is3D)
            snprintf(line, sizeof(line), "%4.0f dB  %s  %.0f m%s%s", e.shownDb, e.name.c_str(), e.pos.Distance(listener),
                     *kind ? "  " : "", kind);
        else
            snprintf(line, sizeof(line), "%4.0f dB  %s  (2D%s%s)", e.shownDb, e.name.c_str(), *kind ? " " : "", kind);
        dl->AddText(ImVec2(x + 78, ry), LevelColour(e.shownDb, a), line);
    }
}

} // namespace Poseidon::Dev::SoundOverlay
