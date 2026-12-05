// The interaction prompt - see InteractPrompt.hpp.
// Ported from the VBS1 Remastered fork (GPL-3.0-or-later): UI/InGame/InteractPrompt.cpp (the focus pick, the
// main-action rule and the prompt under the target). Left out: the vehicle seat picker, the hold-F list, the
// medic and mine-disarm parts (they need the fork's HUD and injury model).
#include <Poseidon/UI/InGame/InteractPrompt.hpp>
#include <Poseidon/UI/InGame/InteractPromptRank.hpp>

#include <Poseidon/AI/AI.hpp>
#include <Poseidon/AI/VehicleAI.hpp>
#include <Poseidon/Core/Global.hpp>
#include <Poseidon/Game/UiActions.hpp>
#include <Poseidon/Graphics/Core/Engine.hpp>
#include <Poseidon/Input/InputSubsystem.hpp>
#include <Poseidon/Network/Network.hpp>
#include <Poseidon/UI/Editor/EditorHud.hpp>
#include <Poseidon/UI/Editor/EditorTheme.hpp>
#include <Poseidon/UI/InGame/InGameUIImpl.hpp>
#include <Poseidon/World/Entities/Infantry/Person.hpp>
#include <Poseidon/World/Scene/Camera/Camera.hpp>
#include <Poseidon/World/World.hpp>

#include <SDL3/SDL_scancode.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>

namespace Poseidon
{
// friend of InGameUI: the stock action list this prompt reads
struct InteractAccess
{
    static UIActions& Actions(InGameUI& ui) { return ui._actions; }
};

namespace InteractPrompt
{
namespace
{
struct State
{
    bool valid = false;
    UIAction main;
    RString text;
    RString targetName;
    Vector3 anchor; //!< world position the prompt hangs under
} S;

bool IsSelf(const UIAction& a, AIUnit* unit)
{
    EntityAI* t = a.target;
    return !t || t == unit->GetPerson();
}

float Dist(const Vector3& a, const Vector3& b)
{
    return (a - b).Size();
}
} // namespace

bool Enabled()
{
    static const bool on = [] {
        const char* v = std::getenv("POSEIDON_INTERACT_PROMPT");
        return !(v && v[0] == '0'); // default on since 2026-11-30 (owner); =0 off
    }();
    return on;
}

void Simulate(InGameUI& ui, const Camera& camera, AIUnit* unit)
{
    S.valid = false;
    if (!Enabled() || !unit || !unit->GetPerson() || unit->GetLifeState() != AIUnit::LSAlive)
        return;
    // in a vehicle the classic menu / keys stay as they are
    if (unit->GetVehicleIn())
        return;
    UIActions& acts = InteractAccess::Actions(ui);
    Person* me = unit->GetPerson();
    const Vector3 dir = camera.Direction();

    // the object the crosshair is on: the eligible action target nearest the view axis; the person's own
    // actions (a door within reach) only when no other target is in view
    EntityAI* focus = nullptr;
    float bestCos = 0;
    const float cone = cosf(16.0f * H_PI / 180.0f);
    bool haveSelf = false;
    for (int i = 0; i < acts.Size(); i++)
    {
        const UIAction& a = acts[i];
        if (!InteractRank::Eligible(a.type))
            continue;
        if (IsSelf(a, unit))
        {
            haveSelf = true;
            continue;
        }
        EntityAI* t = a.target;
        if (!t || t == unit->GetVehicle())
            continue;
        const Vector3 d = t->AimingPosition() - camera.Position();
        const float dist = d.Size();
        if (dist < 0.1f)
            continue;
        // a big object (a vehicle): a wider cone
        const float extra = atanf(std::min(t->VisibleSize() * 0.5f / dist, 1.0f));
        const float need = cosf(std::min(16.0f * H_PI / 180.0f + extra, 0.9f));
        const float c = (d * dir) / dist;
        if (c > need && (!focus || c > bestCos))
        {
            focus = t;
            bestCos = c;
        }
    }
    (void)cone;
    if (!focus && !haveSelf)
        return;

    InteractRank::Candidate cand[64];
    const UIAction* src[64];
    int n = 0;
    for (int i = 0; i < acts.Size() && n < 64; i++)
    {
        const UIAction& a = acts[i];
        if (!InteractRank::Eligible(a.type))
            continue;
        const bool self = IsSelf(a, unit);
        if (focus ? (EntityAI*)a.target != focus : !self)
            continue;
        cand[n].type = a.type;
        cand[n].priority = a.priority;
        cand[n].distance = self ? 0.0f : Dist(((EntityAI*)a.target)->Position(), me->Position());
        src[n++] = &a;
    }
    const int best = InteractRank::Best(cand, n);
    if (best < 0)
        return;
    S.main = *src[best];
    S.text = S.main.GetDisplayName(unit);
    if (S.text.GetLength() == 0)
        return;
    EntityAI* t = S.main.target;
    // (a get-in text already names the vehicle)
    S.targetName = (focus && t && InteractRank::Class(S.main.type) < 70) ? RString(t->GetDisplayName()) : RString();
    S.anchor = (focus && t) ? t->AimingPosition() : me->Position() + me->Direction() * 1.2f + Vector3(0, 1.1f, 0);
    S.valid = true;

    // F: the main action, run the way the action menu runs it
    auto& input = InputSubsystem::Instance();
    if (!input.IsKeyDown(SDL_SCANCODE_LCTRL) && !input.IsKeyDown(SDL_SCANCODE_LALT) &&
        input.ConsumeKeyPress(SDL_SCANCODE_F))
    {
        if (!GetNetworkManager().IsControlsPaused())
        {
            if (S.main.hideOnUse)
                acts.Hide();
            unit->GetVehicle()->StartActionProcessing(S.main, unit);
        }
    }
}

void Draw(InGameUI& ui, const Camera& camera, AIUnit* unit)
{
    (void)ui;
    (void)unit;
    if (!S.valid || !GEngine)
        return;
    using namespace EditorHud;
    EditorTheme::FullScreenUi full;
    BeginFrame();
    const EditorHud::Frame& f = F();
    const float u = f.u;

    float x = 0.5f * f.W, y = 0.62f * f.H;
    {
        const Vector3 p = camera.GetInvTransform().FastTransform(S.anchor);
        if (p.Z() > 0.2f)
        {
            x = 0.5f * (1.0f + p.X() / p.Z() * camera.InvLeft()) * f.W;
            y = 0.5f * (1.0f - p.Y() / p.Z() * camera.InvTop()) * f.H + 26 * u;
            x = std::clamp(x, 0.2f * f.W, 0.8f * f.W);
            y = std::clamp(y, 0.3f * f.H, 0.8f * f.H);
        }
    }
    const float ts = 15 * u, hs = 11 * u;
    const float wText = TextW(FBody, ts, S.text);
    const float wName = S.targetName.GetLength() > 0 ? TextW(FMono, hs, S.targetName) : 0.0f;
    const float keyH = 24 * u;
    const float w = 14 * u + keyH + 12 * u + std::max(wText, wName) + 14 * u;
    const float h = (wName > 0 ? 50 : 38) * u;
    const float px = floorf(x - 0.5f * w), py = floorf(y);
    Panel(px, py, w, h, 0.7f, 0.35f);
    KeyCap(px + 14 * u, py + 0.5f * (h - keyH), keyH, "F", true);
    const float tx = px + 14 * u + keyH + 12 * u;
    if (wName > 0)
    {
        TextMid(FMono, hs, tx, py + 14 * u, CSand(0.8f), S.targetName);
        TextMid(FBody, ts, tx, py + 33 * u, CInk(), S.text);
    }
    else
        TextMid(FBody, ts, tx, py + 0.5f * h, CInk(), S.text);
}
} // namespace InteractPrompt
} // namespace Poseidon
