#pragma once
// The interaction prompt: look at a vehicle, a door, a ladder or something to take and a small prompt names
// the main action and its key; F runs it. The actions are the stock UIAction list (InGameUI::ProcessActions
// builds it) and F runs one exactly the way the action menu does (EntityAI::StartActionProcessing), so the
// rules, animations and the multiplayer path are the stock ones. The classic action menu is untouched and
// keeps working beside it; no key binding changes (F is also Walk's default key: that still works too). Off
// unless POSEIDON_INTERACT_PROMPT=1.
//
// Ported from the VBS1 Remastered fork (GPL-3.0-or-later): UI/InGame/InteractPrompt.cpp. See
// THIRD_PARTY_NOTICES.md.

namespace Poseidon
{
class InGameUI;
class AIUnit;
class Camera;

namespace InteractPrompt
{
//! POSEIDON_INTERACT_PROMPT=1
bool Enabled();
//! InGameUI::SimulateHUD, right after ProcessActions: choose the focus and its main action, run F
void Simulate(InGameUI& ui, const Camera& camera, AIUnit* unit);
//! InGameUI::DrawHUD: the prompt
void Draw(InGameUI& ui, const Camera& camera, AIUnit* unit);
} // namespace InteractPrompt
} // namespace Poseidon
