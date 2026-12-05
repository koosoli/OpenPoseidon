// AI-EYE (owner, 2026-11-19: "a way to see what the AI sees, to better debug the AI"): pick an AI, look through
// its eyes, draw its sight lines to every target its group knows, and list per target what attenuates the line
// (AISight::Explain: view geometry, grass, snow, fog layers, light, stance) next to what the AI makes of it
// (knowsAbout, spotting delay, last seen, fire target).
//
// Debug only and read-only: nothing here changes the simulation except the camera (switchCamera, as the SQF command
// does). Zero cost when unused: the overlay is one bool test per frame, and the breakdown is computed only while
// the section is drawn.

#include <Poseidon/Dev/Diag/AITab.hpp>

#include <Poseidon/AI/AI.hpp>
#include <Poseidon/AI/AICenter.hpp>
#include <Poseidon/AI/AIDesignRange.hpp>
#include <Poseidon/AI/AIGroup.hpp>
#include <Poseidon/AI/AISight.hpp>
#include <Poseidon/AI/AIUnit.hpp>
#include <Poseidon/AI/EntityAI.hpp>
#include <Poseidon/AI/VehicleAI.hpp>
#include <Poseidon/Core/Global.hpp>
#include <Poseidon/Graphics/Core/Engine.hpp>
#include <Poseidon/World/Entities/Infantry/Person.hpp>
#include <Poseidon/World/Scene/Camera/Camera.hpp>
#include <Poseidon/World/Scene/Scene.hpp>
#include <Poseidon/World/Terrain/Landscape.hpp>
#include <Poseidon/Graphics/Rendering/Lighting/Lights.hpp>
#include <Poseidon/World/World.hpp>

#undef DebugLog

#include <imgui.h>

#include <Poseidon/Dev/Debug/DevPanelWidgets.hpp>

#include <algorithm>
#include <cstdio>
#include <vector>

namespace Poseidon::Dev
{
namespace
{
OLink<EntityAI> s_selected;
OLink<Object> s_cameraBefore;
CameraType s_cameraTypeBefore = CamInternal;
bool s_eye = false;
bool s_overlay = false;

// Field-of-view fan ("raymarching, but visualised"): rays from the selected AI's eye, each sampled at growing range
// with the AI's own tests, drawn as a line whose colour follows the visibility left at that range.
bool s_fan = false;
bool s_fanAll = false;      // cone outline + effective range for every AI within s_allRadius
bool s_fanPreview = false;  // apply the AI-SIGHT terms even when the switches are off
float s_allRadius = 200.0f;
int s_stance = 0;           // 0 standing, 1 crouched, 2 prone: the height of the man the ray looks for
float s_fanRange = 400.0f;
constexpr int kFanRays = 41;          // -100..+100 deg, denser in the 45 deg eye cone
constexpr int kSamplesPerFrame = 260; // progressive: a whole fan takes a few frames, so the frame never stalls
struct FanPoint
{
    Vector3 pos;
    float dist;
    AISight::RaySample s;
};
struct FanCache
{
    OLink<EntityAI> owner;
    Vector3 eye = VZero, dir = VForward;
    int stance = -1;
    bool preview = false;
    float range = 0;
    float limit = 0; // effective sight range: nothing is marched or drawn beyond it
    int ray = 0; // next ray to march
    bool done = false;
    std::vector<FanPoint> rays[kFanRays];
} s_cache;

float FanYaw(int i)
{
    // bearing offsets in degrees: 25 rays across +-45, 8 a side out to +-100
    if (i < 8)
        return -100.0f + i * (55.0f / 8.0f);
    if (i >= kFanRays - 8)
        return 45.0f + (i - (kFanRays - 8) + 1) * (55.0f / 8.0f);
    return -45.0f + (i - 8) * (90.0f / 24.0f);
}

float StanceHeight()
{
    return s_stance == 0 ? 1.5f : s_stance == 1 ? 0.9f : 0.3f;
}

AIUnit* UnitOf(EntityAI* e)
{
    return e ? e->CommanderUnit() : nullptr;
}

bool NightVision(AIUnit* unit, EntityAI* veh)
{
    Person* person = unit ? unit->GetPerson() : nullptr;
    return (person && person->IsNVEnabled() && person->IsNVWanted()) || (veh && veh->GetType()->GetNightVision());
}

ImU32 ColourFor(float v)
{
    if (v > 0.5f)
        return IM_COL32(90, 255, 120, 255);
    if (v > 0.1f)
        return IM_COL32(255, 220, 70, 255);
    if (v > 0.02f)
        return IM_COL32(255, 140, 40, 255);
    return IM_COL32(255, 60, 60, 255);
}

bool Project(Vector3Par world, ImVec2& out)
{
    const Camera* camera = GScene ? GScene->GetCamera() : nullptr;
    if (camera == nullptr || GEngine == nullptr)
        return false;
    const Vector3 p = GScene->ScaledInvTransform() * world;
    if (p.Z() < camera->Near())
        return false;
    const Matrix4& proj = camera->Projection();
    const float invZ = 1.0f / p.Z();
    const float px = proj(0, 2) + proj(0, 0) * p[0] * invZ;
    const float py = proj(1, 2) + proj(1, 1) * p[1] * invZ;
    const ImVec2 display = ImGui::GetIO().DisplaySize;
    const float sx = GEngine->Width() > 0 ? display.x / static_cast<float>(GEngine->Width()) : 1.0f;
    const float sy = GEngine->Height() > 0 ? display.y / static_cast<float>(GEngine->Height()) : 1.0f;
    out = ImVec2(px * sx, py * sy);
    return true;
}

void SetEye(bool on)
{
    if (!GWorld)
        return;
    EntityAI* sel = s_selected;
    if (on && sel)
    {
        if (!s_eye)
        {
            s_cameraBefore = GWorld->CameraOn();
            s_cameraTypeBefore = GWorld->GetCameraType();
        }
        GWorld->SwitchCameraTo(sel, CamInternal);
        s_eye = true;
        return;
    }
    if (s_eye)
    {
        Object* back = s_cameraBefore;
        if (back == nullptr)
            back = GWorld->PlayerOn();
        if (back)
            GWorld->SwitchCameraTo(back, s_cameraTypeBefore);
    }
    s_eye = false;
}

struct Candidate
{
    EntityAI* veh;
    float dist;
};

std::vector<Candidate> NearbyAI()
{
    std::vector<Candidate> out;
    const Camera* camera = GScene ? GScene->GetCamera() : nullptr;
    if (!GWorld || camera == nullptr)
        return out;
    const Vector3 from = camera->Position();
    AICenter* centers[] = {GWorld->GetWestCenter(), GWorld->GetEastCenter(), GWorld->GetGuerrilaCenter(),
                           GWorld->GetCivilianCenter()};
    for (AICenter* c : centers)
    {
        if (!c)
            continue;
        for (int g = 0; g < c->NGroups(); g++)
        {
            AIGroup* grp = c->GetGroup(g);
            if (!grp)
                continue;
            for (int i = 0; i < MAX_UNITS_PER_GROUP; i++)
            {
                AIUnit* u = grp->UnitWithID(i + 1);
                if (!u || u->IsAnyPlayer())
                    continue;
                EntityAI* v = u->GetVehicle();
                if (!v || v->IsDammageDestroyed())
                    continue;
                out.push_back({v, v->Position().Distance(from)});
            }
        }
    }
    std::sort(out.begin(), out.end(), [](const Candidate& a, const Candidate& b) { return a.dist < b.dist; });
    if (out.size() > 40)
        out.resize(40);
    return out;
}
} // namespace

void DrawAIEyeSection()
{
    ImGui::TextUnformatted("What this AI sees");
    Dev::PanelSameLine();
    Dev::PanelHelp("Pick an AI soldier. 'AI eye' puts the camera in his head (switchCamera). 'Sight lines' draws his "
                   "eye to every target his group knows of, green = he sees him now, yellow/orange = partly, red = "
                   "hidden. The table splits the line into the 2001 view geometry and the AI-SIGHT terms (grass, "
                   "snow, fog, snowfall, light) -- computed even when AI_FOLIAGE_VIS / AI_SIGHT_ENV are off, so the "
                   "'applied' line says which the game uses. Read-only; costs nothing while unused.");
    if (!GWorld || !GScene)
    {
        ImGui::TextUnformatted("(no world)");
        return;
    }
    bool foliage = AISight::FoliageEnabled();
    if (ImGui::Checkbox("New AI sight: grass / snow / foliage (AI_FOLIAGE_VIS)", &foliage))
        AISight::SetFoliageEnabled(foliage);
    bool env = AISight::EnvEnabled();
    if (ImGui::Checkbox("New AI sight: fog / night / snowfall (AI_SIGHT_ENV)", &env))
        AISight::SetEnvEnabled(env);
    ImGui::Text("fire memory %.0f s  (both off = the 2001 AI)", AISight::FireMemorySeconds());
    bool design = AIDesignRange::Enabled();
    if (ImGui::Checkbox("Stock missions: AI sees as far as designed (AI_DESIGN_RANGE)", &design))
        AIDesignRange::SetEnabled(design);
    Dev::PanelSameLine();
    Dev::PanelHelp("The 2001 AI's eyes and armour's IR scanner were built from the view distance (900 m default; "
                   "Resistance sets 1200 m). This fork draws much farther, so in a stock campaign or single mission "
                   "the AI keeps the mission's own setViewDistance, else 900 m, whatever is rendered. Other missions "
                   "only with description.ext aiDesignViewDistance = <m>;");
    ImGui::Text("%s mission: AI view distance %.0f m (rendered %.0f m), tactical range %.0f m",
                AIDesignRange::StockMission() ? "stock" : "non-stock", TACTICAL_VISIBILITY, ENGINE_CONFIG.tacticalZ,
                GScene->GetTacticalVisibility());

    const std::vector<Candidate> list = NearbyAI();
    EntityAI* sel = s_selected;
    char preview[160];
    std::snprintf(preview, sizeof(preview), "%s", sel ? static_cast<const char*>(sel->GetDebugName()) : "<none>");
    if (ImGui::BeginCombo("AI unit", preview))
    {
        for (const Candidate& c : list)
        {
            char label[200];
            std::snprintf(label, sizeof(label), "%s  (%.0f m)##%p", static_cast<const char*>(c.veh->GetDebugName()),
                          c.dist, static_cast<const void*>(c.veh));
            if (ImGui::Selectable(label, c.veh == sel))
            {
                s_selected = c.veh;
                if (s_eye)
                    SetEye(true);
            }
        }
        ImGui::EndCombo();
    }
    Dev::PanelSameLine();
    if (ImGui::Button("Nearest") && !list.empty())
    {
        s_selected = list.front().veh;
        if (s_eye)
            SetEye(true);
    }
    sel = s_selected;
    if (sel && sel->IsDammageDestroyed())
        sel = nullptr;
    bool eye = s_eye;
    if (ImGui::Checkbox("AI eye camera", &eye))
        SetEye(eye && sel);
    Dev::PanelSameLine();
    ImGui::Checkbox("Sight lines overlay", &s_overlay);
    ImGui::Checkbox("Field-of-view fan", &s_fan);
    Dev::PanelSameLine();
    Dev::PanelHelp("Rays from the selected AI's eye, -100..+100 deg, each sampled out to the range with the tests the "
                   "AI uses, for a man of the chosen stance standing there: terrain and View Geometry (buildings, "
                   "trees, hedges), grass and lying snow, distance fog / ground fog / snowfall, and the light. The "
                   "colour along a ray is what is left at that range: green = he would see the man, yellow/orange = "
                   "attenuated, red = blind. Width is the eye cone: thick = 15 deg focus, medium = 45 deg, thin = "
                   "peripheral (inside 150 m only), hairline = behind him. Fly round it in freefly. The white cone is "
                   "the 45/15 deg eye cone out to where fog and darkness leave 10 %%.");
    Dev::PanelSameLine();
    ImGui::Checkbox("All AI within", &s_fanAll);
    Dev::PanelSameLine();
    ImGui::SetNextItemWidth(90);
    Dev::SliderFloat("m##aiAll", &s_allRadius, 25.0f, 1000.0f, "%.0f");
    ImGui::SetNextItemWidth(160);
    ImGui::Combo("Man to find", &s_stance, "standing\0crouched\0prone\0");
    Dev::PanelSameLine();
    ImGui::SetNextItemWidth(120);
    Dev::SliderFloat("range m", &s_fanRange, 50.0f, 1200.0f, "%.0f");
    Dev::PanelSameLine();
    ImGui::Checkbox("Preview AI-SIGHT terms", &s_fanPreview);
    if (!sel)
    {
        if (s_eye)
            SetEye(false);
        return;
    }
    AIUnit* unit = UnitOf(sel);
    AIGroup* grp = unit ? unit->GetGroup() : nullptr;
    if (!unit || !grp)
    {
        ImGui::TextUnformatted("(no AI brain)");
        return;
    }
    const bool nv = NightVision(unit, sel);
    Target* fireTarget = sel->GetFireTarget();
    Target* enableFire = unit->GetEnableFireTarget();
    ImGui::Text("NVG %s   fire target %s   fire enabled at %s", nv ? "on" : "off",
                fireTarget && fireTarget->idExact ? static_cast<const char*>(fireTarget->idExact->GetDebugName()) : "-",
                enableFire && enableFire->idExact ? static_cast<const char*>(enableFire->idExact->GetDebugName()) : "-");

    const TargetList& targets = grp->GetTargetList();
    const int n = std::min(targets.Size(), 24);
    constexpr ImGuiTableFlags kFlags =
        ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_ScrollX;
    if (n > 0 && ImGui::BeginTable("##aieye", 17, kFlags))
    {
        const char* heads[] = {"target", "dist", "knows", "spot", "known", "seen ago", "delay", "sensor", "view",
                               "grass", "snow", "fog", "layer", "snowfall", "light", "stance", "seen now"};
        for (const char* h : heads)
            ImGui::TableSetupColumn(h);
        ImGui::TableHeadersRow();
        const float now = Glob.time.toFloat();
        for (int i = 0; i < n; i++)
        {
            Target* t = targets[i];
            EntityAI* veh = t ? static_cast<EntityAI*>(t->idExact) : nullptr;
            if (!veh || veh == sel)
                continue;
            const AISight::Breakdown b = AISight::Explain(sel, veh, nv);
            const float sensor = GWorld->Visibility(unit, veh);
            const float seenAgo = Glob.time - GWorld->VisibilityTime(unit, veh);
            ImGui::TableNextRow();
            int col = 0;
            auto cell = [&](const char* fmt, double v)
            {
                ImGui::TableSetColumnIndex(col++);
                ImGui::Text(fmt, v);
            };
            ImGui::TableSetColumnIndex(col++);
            ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(ColourFor(b.seenNow)), "%s%s",
                               static_cast<const char*>(veh->GetDebugName()), t == fireTarget ? " [FIRE]" : "");
            cell("%.0f", b.dist);
            cell("%.2f", t->FadingSideAccuracy());
            cell("%.2f", t->FadingSpotability());
            ImGui::TableSetColumnIndex(col++);
            ImGui::TextUnformatted(t->IsKnownBy(unit) ? "yes" : (t->isKnown ? "group" : "no"));
            cell(seenAgo < 1e5f ? "%.1f s" : "never", seenAgo < 1e5f ? seenAgo : 0.0);
            cell("%.1f s", std::max(t->delay.toFloat() - now, 0.0f));
            cell("%.2f", sensor);
            cell("%.2f", b.landView);
            cell("%.2f", b.grass);
            cell("%.2f", b.snow);
            cell("%.2f", b.tacticalFog);
            cell("%.2f", b.layeredFog);
            cell("%.2f", b.snowfall);
            ImGui::TableSetColumnIndex(col++);
            ImGui::Text("%.3g lx x%.2f", b.lux, b.darkness);
            cell("%.2f", b.stance);
            cell("%.2f", b.seenNow);
        }
        ImGui::EndTable();
    }
    else if (n == 0)
    {
        ImGui::TextUnformatted("His group knows of no targets.");
    }
}

namespace
{
Vector3 Flat(Vector3Par v)
{
    Vector3 f(v.X(), 0, v.Z());
    const float n = f.Size();
    return n > 1e-4f ? f * (1.0f / n) : VForward;
}

Vector3 Rotate(Vector3Par flatDir, float deg)
{
    const float a = deg * (3.14159265f / 180.0f);
    const float c = std::cos(a), sn = std::sin(a);
    return Vector3(flatDir.X() * c + flatDir.Z() * sn, 0, -flatDir.X() * sn + flatDir.Z() * c);
}

void Segment(ImDrawList* draw, Vector3Par a, Vector3Par b, ImU32 col, float width)
{
    ImVec2 pa, pb;
    if (Project(a, pa) && Project(b, pb))
        draw->AddLine(pa, pb, col, width);
}

// distance at which a standing man in the open drops below 10 % on the central ray: fog, snowfall, night
float EffectiveRange(EntityAI* veh, bool nv, float limit)
{
    const Vector3 eye = veh->CameraPosition();
    const Vector3 dir = Flat(veh->GetEyeDirection());
    // never beyond the farthest an eye picks out a man (1200 m), nor the tactical range (fog, rain, night)
    limit = std::min(limit, (s_fanPreview || AISight::EnvEnabled()) ? AISight::MaxSightRange(nullptr)
                                                                    : GScene->GetTacticalVisibility());
    float last = 0;
    for (float d = 10; d <= limit; d += 10)
    {
        Vector3 p = eye + dir * d;
        p[1] = GLandscape->SurfaceY(p.X(), p.Z()) + 1.5f;
        float fog = std::max(1.0f - GScene->TacticalFog8(eye.Distance2(p)) * (1.0f / 255), 0.0f);
        float light = 1.0f;
        const LightSun* sun = GScene->MainLight();
        if (s_fanPreview || AISight::EnvEnabled())
        {
            fog *= AISight::ExtraFogTransmittance(eye, p);
            if (sun && sun->NightEffect() > 0)
                light = AISight::DarknessFactor(AISight::TargetLux(p), d, nv);
        }
        else if (sun)
        {
            const float n = std::clamp(sun->NightEffect(), 0.0f, 1.0f);
            light = (1 - n) * (1 - 0.9f * n);
        }
        if (fog * light < 0.1f)
            break;
        last = d;
    }
    return last;
}

void DrawCone(ImDrawList* draw, EntityAI* veh, float range, ImU32 col)
{
    const Vector3 eye = veh->CameraPosition();
    const Vector3 dir3 = veh->GetEyeDirection();
    const Vector3 dir = Flat(dir3);
    // horizontal: the 45 deg eye cone and the 15 deg focus, out to the effective range, with a ground-following arc
    for (float edge : {-45.0f, 45.0f, -15.0f, 15.0f})
    {
        Vector3 p = eye + Rotate(dir, edge) * range;
        p[1] = GLandscape->SurfaceY(p.X(), p.Z()) + 0.3f;
        Segment(draw, eye, p, col, std::fabs(edge) > 20 ? 1.5f : 1.0f);
    }
    Vector3 prev = VZero;
    for (int i = 0; i <= 24; i++)
    {
        Vector3 p = eye + Rotate(dir, -45.0f + i * (90.0f / 24.0f)) * range;
        p[1] = GLandscape->SurfaceY(p.X(), p.Z()) + 0.3f;
        if (i > 0)
            Segment(draw, prev, p, col, 1.5f);
        prev = p;
    }
    {
        Vector3 mid = eye + dir * range;
        mid[1] = GLandscape->SurfaceY(mid.X(), mid.Z()) + 0.3f;
        ImVec2 pm;
        if (Project(mid, pm))
        {
            char t[32];
            std::snprintf(t, sizeof(t), "%.0f m", range);
            draw->AddText(ImVec2(pm.x + 1, pm.y - 15), IM_COL32(0, 0, 0, 255), t);
            draw->AddText(ImVec2(pm.x, pm.y - 16), col, t);
        }
    }
    // vertical: the same 45 deg cone above and below the gaze, 30 m long
    for (float edge : {-45.0f, 45.0f})
    {
        const float a = edge * (3.14159265f / 180.0f);
        const Vector3 d = dir * std::cos(a) + Vector3(0, 1, 0) * std::sin(a);
        Segment(draw, eye, eye + d * 30.0f, col, 1.0f);
    }
}

void UpdateFan(EntityAI* sel, bool nv)
{
    const Vector3 eye = sel->CameraPosition();
    const Vector3 dir = sel->GetEyeDirection();
    const bool changed = s_cache.owner != sel || s_cache.eye.Distance2(eye) > 0.25f || s_cache.dir.CosAngle(dir) < 0.995f ||
                         s_cache.stance != s_stance || s_cache.preview != s_fanPreview || s_cache.range != s_fanRange;
    if (changed)
    {
        s_cache.owner = sel;
        s_cache.eye = eye;
        s_cache.dir = dir;
        s_cache.stance = s_stance;
        s_cache.preview = s_fanPreview;
        s_cache.range = s_fanRange;
        s_cache.limit = std::max(EffectiveRange(sel, nv, s_fanRange), 5.0f);
        s_cache.ray = 0;
        s_cache.done = false;
        for (auto& r : s_cache.rays)
            r.clear();
    }
    if (s_cache.done)
        return;
    const Vector3 flat = Flat(dir);
    const float h = StanceHeight();
    int budget = kSamplesPerFrame;
    while (budget > 0 && s_cache.ray < kFanRays)
    {
        std::vector<FanPoint>& ray = s_cache.rays[s_cache.ray];
        const Vector3 d = Rotate(flat, FanYaw(s_cache.ray));
        float dist = ray.empty() ? 0.0f : ray.back().dist;
        bool finished = false;
        while (budget > 0)
        {
            dist += std::max(2.0f, dist * 0.04f); // 2 m steps near, 4 % of the range far
            if (dist > s_cache.limit)
            {
                finished = true;
                break;
            }
            Vector3 p = s_cache.eye + d * dist;
            p[1] = GLandscape->SurfaceY(p.X(), p.Z()) + h;
            ray.push_back({p, dist, AISight::SampleSightRay(sel, s_cache.eye, s_cache.dir, p, nv, s_fanPreview)});
            --budget;
        }
        if (finished)
            ++s_cache.ray;
    }
    if (s_cache.ray >= kFanRays)
        s_cache.done = true;
}
} // namespace

void SetAIEyeFan(EntityAI* selected, bool fan, bool allAI, float allRadius, int stance, float range, bool preview)
{
    s_selected = selected;
    s_fan = fan;
    s_fanAll = allAI;
    s_allRadius = std::clamp(allRadius, 25.0f, 1000.0f);
    s_stance = std::clamp(stance, 0, 2);
    s_fanRange = std::clamp(range, 50.0f, 1200.0f);
    s_fanPreview = preview;
}

void DrawAIEyeOverlay()
{
    if (!s_overlay && !s_fan && !s_fanAll)
        return;
    if (!GWorld || !GScene || !GLandscape)
        return;
    ImDrawList* fanDraw = ImGui::GetForegroundDrawList();
    if (s_fanAll)
    {
        for (const Candidate& c : NearbyAI())
        {
            if (c.dist > s_allRadius)
                break;
            const bool nv = NightVision(UnitOf(c.veh), c.veh);
            DrawCone(fanDraw, c.veh, std::max(EffectiveRange(c.veh, nv, s_fanRange), 5.0f), IM_COL32(120, 200, 255, 160));
        }
    }
    EntityAI* fanSel = s_selected;
    if (s_fan && fanSel && !fanSel->IsDammageDestroyed())
    {
        const bool nv = NightVision(UnitOf(fanSel), fanSel);
        UpdateFan(fanSel, nv);
        DrawCone(fanDraw, fanSel, s_cache.limit, IM_COL32(255, 255, 255, 200));
        for (const auto& ray : s_cache.rays)
        {
            Vector3 prev = s_cache.eye;
            float prevV = 1;
            for (const FanPoint& fp : ray)
            {
                // colour: what is left of the man at this range (geometry, grass/snow, fog, light);
                // width: the 2001 eye cone (thick 15 deg focus, medium 45 deg, thin peripheral, hairline behind)
                const float v = fp.s.view * fp.s.foliage * fp.s.fog * fp.s.light;
                const float w = fp.s.cone >= 1 ? 3.0f : fp.s.cone >= 0.5f ? 2.0f : fp.s.cone > 0 ? 1.0f : 0.5f;
                ImU32 c = ColourFor(0.5f * (v + prevV));
                if (fp.s.cone <= 0)
                    c = (c & 0x00FFFFFFu) | (90u << 24); // behind him: faint
                Segment(fanDraw, prev, fp.pos, c, w);
                prev = fp.pos;
                prevV = v;
            }
        }
    }
    {
        const float x = 14, y = 120;
        const char* rows[] = {"clearly visible (> 0.5)", "partly (0.1 - 0.5)", "barely (0.02 - 0.1)", "blocked / beyond sight (< 0.02)"};
        const float vals[] = {1.0f, 0.3f, 0.05f, 0.0f};
        char ring[160];
        std::snprintf(ring, sizeof(ring), "ring = sight range for a standing man: %.0f m (max %.0f m by eye, less in fog/night)",
                      s_cache.owner ? s_cache.limit : 0.0f, AISight::MaxSightRange(nullptr));
        fanDraw->AddRectFilled(ImVec2(x - 6, y - 6), ImVec2(x + 470, y + 5 * 18 + 4), IM_COL32(0, 0, 0, 170));
        for (int i = 0; i < 4; i++)
        {
            fanDraw->AddRectFilled(ImVec2(x, y + i * 18 + 3), ImVec2(x + 22, y + i * 18 + 13), ColourFor(vals[i]));
            fanDraw->AddText(ImVec2(x + 30, y + i * 18), IM_COL32(235, 235, 235, 255), rows[i]);
        }
        fanDraw->AddText(ImVec2(x, y + 4 * 18), IM_COL32(235, 235, 235, 255), ring);
    }
    if (!s_overlay)
        return;
    EntityAI* sel = s_selected;
    if (!sel || sel->IsDammageDestroyed() || !GWorld || !GScene)
        return;
    AIUnit* unit = UnitOf(sel);
    AIGroup* grp = unit ? unit->GetGroup() : nullptr;
    if (!grp)
        return;
    const bool nv = NightVision(unit, sel);
    ImDrawList* draw = ImGui::GetForegroundDrawList();
    const Vector3 eye = sel->CameraPosition();
    ImVec2 e;
    const bool eyeOn = !s_eye && Project(eye, e);
    const TargetList& targets = grp->GetTargetList();
    const int n = std::min(targets.Size(), 24);
    for (int i = 0; i < n; i++)
    {
        Target* t = targets[i];
        EntityAI* veh = t ? static_cast<EntityAI*>(t->idExact) : nullptr;
        if (!veh || veh == sel)
            continue;
        const AISight::Breakdown b = AISight::Explain(sel, veh, nv);
        if (b.dist > b.maxRange)
            continue; // beyond the farthest he could pick this target out: draw nothing
        const ImU32 col = ColourFor(b.seenNow);
        ImVec2 a;
        if (!Project(veh->AimingPosition(), a))
            continue;
        if (eyeOn)
        {
            draw->AddLine(e, a, IM_COL32(0, 0, 0, 200), 4.0f);
            draw->AddLine(e, a, col, 2.0f);
        }
        // a box the size of a man at that range: 0.8 m x his visible height
        ImVec2 top, bottom;
        const Vector3 aim = veh->AimingPosition();
        if (Project(aim + Vector3(0, 0.9f, 0), top) && Project(aim - Vector3(0, 0.9f, 0), bottom))
        {
            const float h = std::max(bottom.y - top.y, 6.0f);
            const float w = std::max(h * 0.45f, 4.0f);
            draw->AddRect(ImVec2(a.x - w * 0.5f, top.y), ImVec2(a.x + w * 0.5f, top.y + h), col, 0.0f, 0, 2.0f);
        }
        char text[160];
        std::snprintf(text, sizeof(text), "%.0f m  seen %.2f  knows %.2f  view %.2f grass %.2f snow %.2f fog %.2f light %.2f",
                      b.dist, b.seenNow, t->FadingSideAccuracy(), b.landView, b.grass, b.snow,
                      std::max(b.tacticalFog, 0.0f) * b.layeredFog * b.snowfall, b.darkness);
        draw->AddText(ImVec2(a.x + 8, a.y - 6), IM_COL32(0, 0, 0, 255), text);
        draw->AddText(ImVec2(a.x + 7, a.y - 7), col, text);
    }
}

} // namespace Poseidon::Dev
