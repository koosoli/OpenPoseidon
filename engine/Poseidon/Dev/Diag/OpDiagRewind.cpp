// OpDiag: the rewind recorder (Claude, 24 Nov 2026; research list item 4 - Dec "Go do them all"; after Unreal's
// Visual Logger / Rewind Debugger and CryEngine's AI Recorder - no determinism needed, it records what happened).
//
// Ten times a second (mission time) every unit within 400 m of the camera (at most 256) is kept: name, place,
// facing, move, damage, a monster brain's state and focus, where a chasing man heads, and for watched units the
// stick figure (the soldier skeleton's joints, as diag_skeleton draws it). The last `seconds` (default 60) stay.
//   - dev panel (--dev, Ctrl+`) tab "Rewind": record on/off, length, pause the game and drag a slider back in time:
//     the overlay (diag_draw / --diag-draw) shows everyone as they were then - dot, facing, label, trail, skeleton
//   - harness diag_rewind {on, seconds, at, show}: "at" = mission time to show; the reply lists the units then
// Recording is on whenever --diag is (cheap: a few hundred small records a second).

#if POSEIDON_DIAG
#undef DebugLog // (the engine's DebugLog macro, via the precompiled header, breaks imgui.h's ImGui::DebugLog)
#include <imgui.h>
#include <Poseidon/Dev/Diag/OpDiag.hpp>
#include <Poseidon/Dev/Diag/OpDiagInternal.hpp>
#include <Poseidon/Dev/Harness/HarnessServer.hpp>
#include <Poseidon/Dev/Harness/HarnessProtocol.hpp>
#include <Poseidon/World/World.hpp>
#include <Poseidon/World/Scene/Scene.hpp>
#include <Poseidon/World/Scene/Camera/Camera.hpp>
#include <Poseidon/World/Entities/Infantry/SoldierOld.hpp>
#if OPDIAG_MALPRAVE_MONSTERS
#include <Poseidon/World/Entities/Infantry/MonsterBrainState.hpp>
#endif
#include <Poseidon/Graphics/Rendering/Shape/Shape.hpp>
#include <Poseidon/AI/AI.hpp>
#include <imgui.h>
#include <cmath>
#include <cstdio>
#include <deque>
#include <string>

namespace Poseidon::Dev::OpDiag
{
namespace
{
bool s_on = true;
float s_seconds = 60;
bool s_show = false;
double s_at = 0;
const double kPeriod = 0.1;
std::deque<Internal::RewindSnap>& Snaps()
{
    static auto* d = new std::deque<Internal::RewindSnap>(); // heap: no destructor at exit
    return *d;
}

const char* kLinks[][2] = {{"hlava", "krk"},       {"krk", "hrudnik"},     {"hrudnik", "zebra"},  {"zebra", "bricho"},
                           {"krk", "prameno"},     {"prameno", "pbiceps"}, {"pbiceps", "ploket"}, {"ploket", "pruka"},
                           {"krk", "lrameno"},     {"lrameno", "lbiceps"}, {"lbiceps", "lloket"}, {"lloket", "lruka"},
                           {"bricho", "pstehno"},  {"pstehno", "pholen"},  {"pholen", "pchodidlo"},
                           {"bricho", "lstehno"},  {"lstehno", "lholen"},  {"lholen", "lchodidlo"}};

bool JointAt(Man* man, const Shape* lod0, const char* bone, Vector3& out)
{
    const int si = lod0->FindNamedSel(bone);
    if (si < 0 || lod0->NamedSel(si).Size() <= 0)
        return false;
    out = man->PositionModelToWorld(man->AnimatePoint(0, lod0->NamedSel(si)[0]));
    return true;
}

void Capture(Internal::RewindSnap& snap)
{
    const Camera* cam = GScene ? GScene->GetCamera() : nullptr;
    const Vector3 eye = cam ? cam->Position() : VZero;
    for (int i = 0; GWorld && i < GWorld->NVehicles() && snap.units.size() < 256; i++)
    {
        EntityAI* ai = dyn_cast<EntityAI>(GWorld->GetVehicle(i));
        if (!ai || (cam && ai->Position().Distance2(eye) > 400.0f * 400.0f))
            continue;
        Internal::RewindUnit u;
        u.name = ObjName(ai);
        u.pos = ai->Position();
        u.dir = ai->Direction();
        u.dmg = ai->GetTotalDammage();
        if (Man* m = dyn_cast<Man>(ai))
        {
            u.move = m->DiagMoveName();
#if OPDIAG_MALPRAVE_MONSTERS
            if (m->Type()->_monsterBrain)
            {
                const MonsterBrainState& b = m->_monster;
                u.state = MonsterBrainStateName(b.state);
                const Target* t = b.focus;
                if (const Object* f = t ? static_cast<const Object*>(t->idExact.GetLink()) : nullptr)
                    u.state += " > " + ObjName(f);
            }
            if (m->IsChasing())
            {
                u.hasChase = true;
                u.chase = m->_chase.pos;
            }
#endif
            LODShape* sh = m->GetShape();
            const Shape* lod0 = sh && sh->NLevels() > 0 ? sh->Level(0) : nullptr;
            if (lod0 && Watching(m))
            {
                for (auto& l : kLinks)
                {
                    Vector3 a, c;
                    if (JointAt(m, lod0, l[0], a) && JointAt(m, lod0, l[1], c))
                    {
                        u.bones.push_back(a);
                        u.bones.push_back(c);
                    }
                }
            }
        }
        snap.units.push_back(std::move(u));
    }
}

const Internal::RewindSnap* SnapAt(double t)
{
    const auto& d = Snaps();
    if (d.empty())
        return nullptr;
    // binary search on time (the deque is in time order)
    size_t lo = 0, hi = d.size() - 1;
    while (lo < hi)
    {
        const size_t mid = (lo + hi) / 2;
        if (d[mid].t < t)
            lo = mid + 1;
        else
            hi = mid;
    }
    if (lo > 0 && std::fabs(d[lo - 1].t - t) < std::fabs(d[lo].t - t))
        lo--;
    return &d[lo];
}
} // namespace

void RewindRecord()
{
    if (!s_on || !Enabled())
        return;
    const double t = Internal::MissionTimeNow();
    auto& d = Snaps();
    if (!d.empty() && t < d.back().t)
        d.clear(); // a new mission (time went back)
    if (!d.empty() && t - d.back().t < kPeriod)
        return;
    Internal::RewindSnap snap;
    snap.t = t;
    Capture(snap);
    d.push_back(std::move(snap));
    while (!d.empty() && d.front().t < t - s_seconds)
        d.pop_front();
}

namespace Internal
{
const RewindSnap* RewindShown()
{
    return s_show ? SnapAt(s_at) : nullptr;
}

void RewindTrail(const std::string& name, double t0, double t1, std::vector<Vector3>& out)
{
    out.clear();
    for (const RewindSnap& s : Snaps())
    {
        if (s.t < t0 || s.t > t1)
            continue;
        for (const RewindUnit& u : s.units)
            if (u.name == name)
            {
                out.push_back(u.pos);
                break;
            }
    }
}
} // namespace Internal

void RewindPanel()
{
    ImGui::Checkbox("Record (10 a second, units within 400 m)", &s_on);
    ImGui::SliderFloat("Keep seconds", &s_seconds, 10, 600, "%.0f");
    const auto& d = Snaps();
    if (d.empty())
    {
        ImGui::TextDisabled("Nothing recorded yet (needs --diag).");
        return;
    }
    const double t0 = d.front().t, t1 = d.back().t;
    ImGui::Text("Recorded %.1f - %.1f s (%d moments)", t0, t1, (int)d.size());
    if (!s_show)
        s_at = t1;
    if (ImGui::Button(Paused() ? "Resume game" : "Pause game"))
    {
        if (Paused())
            Resume();
        else
            Pause();
    }
    ImGui::SameLine();
    ImGui::Checkbox("Show the moment (needs diag_draw)", &s_show);
    float at = (float)s_at;
    if (ImGui::SliderFloat("Time", &at, (float)t0, (float)t1, "%.2f s"))
    {
        s_at = at;
        s_show = true;
    }
    if (ImGui::Button("-1 s"))
        s_at = std::max(t0, s_at - 1), s_show = true;
    ImGui::SameLine();
    if (ImGui::Button("-0.1 s"))
        s_at = std::max(t0, s_at - 0.1), s_show = true;
    ImGui::SameLine();
    if (ImGui::Button("+0.1 s"))
        s_at = std::min(t1, s_at + 0.1), s_show = true;
    ImGui::SameLine();
    if (ImGui::Button("+1 s"))
        s_at = std::min(t1, s_at + 1), s_show = true;
    if (const Internal::RewindSnap* s = SnapAt(s_at))
    {
        ImGui::Separator();
        ImGui::Text("At %.2f s:", s->t);
        if (ImGui::BeginTable("rewind", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY, ImVec2(0, 260)))
        {
            ImGui::TableSetupColumn("unit");
            ImGui::TableSetupColumn("brain");
            ImGui::TableSetupColumn("move");
            ImGui::TableSetupColumn("dmg");
            ImGui::TableHeadersRow();
            for (const auto& u : s->units)
            {
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(u.name.c_str());
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(u.state.c_str());
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(u.move.c_str());
                ImGui::TableNextColumn();
                ImGui::Text("%.2f", u.dmg);
            }
            ImGui::EndTable();
        }
    }
}

void RegisterHarnessRewind(HarnessServer& hs)
{
    hs.RegisterCommand({"diag_rewind",
                        "OpDiag: the rewind recorder - on (record), seconds (kept), at (mission time to show in the "
                        "overlay), show (false: back to now); replies with the units at that moment",
                        {{"on", "bool", false}, {"seconds", "number", false}, {"at", "number", false},
                         {"show", "bool", false}}},
                       [](const std::string&, cJSON* root) -> std::string
                       {
                           if (cJSON* v = cJSON_GetObjectItem(root, "on"))
                               s_on = cJSON_IsTrue(v);
                           if (cJSON* v = cJSON_GetObjectItem(root, "seconds"))
                               s_seconds = (float)std::max(5.0, v->valuedouble);
                           if (cJSON* v = cJSON_GetObjectItem(root, "at"))
                           {
                               s_at = v->valuedouble;
                               s_show = true;
                           }
                           if (cJSON* v = cJSON_GetObjectItem(root, "show"))
                               s_show = cJSON_IsTrue(v);
                           const auto& d = Snaps();
                           std::string s = "{\"ok\":true,\"moments\":" + std::to_string(d.size());
                           if (!d.empty())
                               s += ",\"from\":" + std::to_string(d.front().t) + ",\"to\":" + std::to_string(d.back().t);
                           const double at = cJSON_GetObjectItem(root, "at") ? s_at : (d.empty() ? 0 : d.back().t);
                           if (const Internal::RewindSnap* snap = SnapAt(at))
                           {
                               s += ",\"at\":" + std::to_string(snap->t) + ",\"units\":[";
                               for (size_t i = 0; i < snap->units.size(); i++)
                               {
                                   const auto& u = snap->units[i];
                                   if (i)
                                       s += ",";
                                   s += "{\"name\":";
                                   AppendJsonString(s, u.name.c_str());
                                   s += ",\"pos\":";
                                   Internal::Vec(s, u.pos);
                                   s += ",\"move\":";
                                   AppendJsonString(s, u.move.c_str());
                                   s += ",\"brain\":";
                                   AppendJsonString(s, u.state.c_str());
                                   s += ",\"dmg\":";
                                   Internal::Num(s, u.dmg);
                                   s += ",\"bones\":" + std::to_string(u.bones.size() / 2) + "}";
                               }
                               s += "]";
                           }
                           return s + "}\n";
                       });
}

} // namespace Poseidon::Dev::OpDiag
#endif // POSEIDON_DIAG
