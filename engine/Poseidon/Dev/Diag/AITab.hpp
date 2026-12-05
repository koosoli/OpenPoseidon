#pragma once

namespace Poseidon
{
class EntityAI;
}

namespace Poseidon::Dev
{

/// AI tuning that is judged by eye rather than by measurement. See AITuning.hpp.
void DrawAITab();

/// AI-EYE (AIEyeTab.cpp): pick an AI, look through his eyes, see his sight lines and why each is (not) seen.
void DrawAIEyeSection();
/// World overlay of the selected AI's sight lines; one bool test when switched off. Call once per ImGui frame.
void DrawAIEyeOverlay();
/// Harness (`ai_eye`): drive the same tool without the panel -- select an AI and switch the fan / all-AI cones.
void SetAIEyeFan(EntityAI* selected, bool fan, bool allAI, float allRadius, int stance, float range, bool preview);

} // namespace Poseidon::Dev
