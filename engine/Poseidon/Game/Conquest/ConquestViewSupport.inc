// SPDX-License-Identifier: GPL-3.0-or-later
// The command bar's Air cover button, included by ConquestView.cpp inside its namespace before the deploy panel
// (moved out to keep that file under 5000 lines).

// Air cover: the air strike's plane over a point for three minutes, low, with its gun (owner, 2026-11-02); under
// Air strike, its row's left slot blank.
void DrawAirCoverButton(const Snapshot& snap, int me)
{
    State& s = St();
    const AirStrikeInfo a = AirStrike();
    const bool ready = a.cooldownLeft <= 0.0f && !a.inbound && snap.war.pool[me] >= a.cost;
    const bool aiming = s.targeting && s.targetAir && s.targetCover;
    const ImVec2 at = ImGui::GetCursorScreenPos();
    const float w = 156.0f, h = 50.0f;
    const bool pressed = ImGui::InvisibleButton("aircover", ImVec2(w, h));
    const bool hovered = ImGui::IsItemHovered();
    ImDrawList* draw = ImGui::GetWindowDrawList();
    draw->AddRectFilled(at, ImVec2(at.x + w, at.y + h),
                        aiming ? WithAlpha(ColWarn, 0.25f)
                        : ready ? (hovered ? IM_COL32(60, 78, 102, 255) : IM_COL32(38, 48, 64, 255))
                                : IM_COL32(30, 34, 42, 200),
                        10.0f);
    Put(draw, Font().bold, 14.0f, ImVec2(at.x + 12.0f, at.y + 7.0f), ready ? ColText : ColMuted, "Air cover");
    char line[96];
    if (a.cover && a.coverLeft > 0.0f)
        std::snprintf(line, sizeof(line), "on station, %.0f s", a.coverLeft);
    else if (a.inbound)
        std::snprintf(line, sizeof(line), "plane out");
    else if (a.cooldownLeft > 0.0f)
        std::snprintf(line, sizeof(line), "rearming, %.0f s", a.cooldownLeft);
    else
        std::snprintf(line, sizeof(line), "3 min, gun, %s", aiming ? "aim" : "ready");
    Put(draw, Font().body, 12.0f, ImVec2(at.x + 12.0f, at.y + 28.0f), ColMuted, line);
    std::snprintf(line, sizeof(line), "%.0f", a.cost);
    const ImVec2 ct = Measure(Font().display, 16.0f, line);
    Put(draw, Font().display, 16.0f, ImVec2(at.x + w - ct.x - 10.0f, at.y + h - ct.y - 6.0f),
        snap.war.pool[me] >= a.cost ? ColGood : ColBad, line);
    if (a.cooldownLeft > 0.0f && a.cooldown > 0.0f)
        DrawClock(draw, at, ImVec2(at.x + w, at.y + h), 1.0f - a.cooldownLeft / a.cooldown, IM_COL32(0, 0, 0, 130));
    if (hovered)
        ImGui::SetTooltip("The plane holds over the point for three minutes, low, and guns every enemy within 450 m of it.");
    if (pressed)
    {
        if (aiming)
            s.targeting = s.targetAir = s.targetCover = false;
        else if (ready)
        {
            s.targeting = true;
            s.targetAir = true;
            s.targetCover = true;
            s.targetGo = s.targetEngage = false;
            s.targetDuty = 0;
            SetStatus("Click the point the plane should hold. Right click cancels.", ColWarn);
        }
        else
            SetStatus(a.inbound ? "The plane is already out." : a.cooldownLeft > 0.0f ? "The plane is rearming."
                                                                                    : "Not enough supplies for air cover.",
                      ColWarn);
    }
}
