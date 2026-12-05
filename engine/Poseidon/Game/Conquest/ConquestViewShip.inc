// SPDX-License-Identifier: GPL-3.0-or-later
// The warship's command bar, included by ConquestView.cpp inside its namespace after SelectShip (moved out to keep
// ConquestView.cpp under its size limit).

// The command bar for the warship: its orders, its helicopter.
void DrawShipBar()
{
    State& s = St();
    const NavalInfo n = Naval();
    Label(Font().bold, 15.0f, ColSelect, "Warship");
    ImGui::SameLine(0.0f, 14.0f);
    char line[96];
    std::snprintf(line, sizeof(line), !n.alive ? "sunk" : n.cooldownLeft > 0.0f ? "guns reloading, %.0f s" : n.moving ? "under way" : "on station",
                  n.cooldownLeft);
    Label(Font().body, 13.0f, ColMuted, line);
    ImGui::SameLine(0.0f, 14.0f);
    Label(Font().body, 13.0f, ColMuted, "Right click: water sails, land attacks");
    if (!n.alive)
        return;
    // Like a squad's Go to and Seek & destroy (owner, 2026-10-28: "why can I not set it to attack a place").
    if (ImGui::Button("Go to"))
    {
        s.targeting = true;
        s.targetGo = s.targetEngage = s.targetAir = false;
        s.targetDuty = 6;
        SetStatus("Click where the warship sails to (on the shore: the deep water off it). Right click cancels.", ColSelect);
    }
    ImGui::SameLine(0.0f, 8.0f);
    if (ImGui::Button("Take control"))
    {
        std::string why;
        if (TakeWarship(&why))
        {
            CommanderCaptive(false);
            InputSubsystem::Instance().ForgetKeys();
            SetActive(false);
        }
        else
            SetStatus("Cannot take the helm: " + why + ".", ColWarn);
    }
    ImGui::SameLine(0.0f, 8.0f);
    if (ImGui::Button("Attack"))
    {
        s.targeting = true;
        s.targetGo = s.targetEngage = s.targetAir = false;
        s.targetDuty = 5;
        SetStatus("Click the place to attack: she sails into her guns' reach of it (3 km) and fires. Right click cancels.", ColWarn);
    }

    // Its helicopter, a squad of its own (ConquestRefereeShipHeli.inc): select it to order it.
    int heli = 0;
    ForEachGroup([&](const LiveGroup& g)
                 {
                     if (g.side == PlayerSide() && g.typeName == "Ship's helicopter")
                         heli = g.id;
                 });
    if (heli)
    {
        ImGui::SameLine(0.0f, 8.0f);
        if (ImGui::Button("Its helicopter"))
        {
            s.shipSelected = false;
            s.selected = {heli};
            FocusLeader(heli);
            SetStatus("The warship's helicopter: right click to send it; To base brings it home to the ship.", ColSelect);
        }
    }
    ImGui::SameLine(0.0f, 8.0f);
    if (ImGui::Button("Deselect"))
        s.shipSelected = false;
}

// The naval guns' aim, while the commander picks their target: their reach drawn round the warship, the aim under the
// pointer, and whether it is in reach (out of it she sails in first) -- before, nothing on the map said the click
// was awaited (owner, 2026-11-02: "it is not clear to me what naval guns button does, if i click it nothing happens")
void DrawNavalAim(ImDrawList* draw)
{
    const NavalInfo n = Naval();
    const ImVec2 m = ImGui::GetIO().MousePos;
    float x = 0.0f, y = 0.0f;
    const bool ground = GroundAt(m.x, m.y, x, y);
    const bool inReach = ground && n.alive && std::hypot(x - n.x, y - n.y) <= n.range;
    if (n.alive && n.range > 0.0f)
    {
        ScreenPoint prev;
        bool prevOk = false;
        for (int i = 0; i <= 96; i++)
        {
            const float a = static_cast<float>(i) * (2.0f * Pi / 96.0f);
            const float px = n.x + std::cos(a) * n.range, py = n.y + std::sin(a) * n.range;
            ScreenPoint p;
            const bool ok = Project(Vector3(px, Ground(px, py) + 0.4f, py), p);
            if (ok && prevOk)
                draw->AddLine(ImVec2(prev.x, prev.y), ImVec2(p.x, p.y), WithAlpha(ColWarn, 0.85f), 2.5f);
            prev = p;
            prevOk = ok;
        }
    }
    const ImU32 aim = inReach ? ColWarn : ColBad;
    draw->AddCircle(m, 14.0f, aim, 24, 2.0f);
    draw->AddLine(ImVec2(m.x - 20.0f, m.y), ImVec2(m.x + 20.0f, m.y), aim, 1.5f);
    draw->AddLine(ImVec2(m.x, m.y - 20.0f), ImVec2(m.x, m.y + 20.0f), aim, 1.5f);
    Pill(draw, ImVec2(m.x, m.y + 34.0f), Font().body, 13.0f,
         !ground ? "Point at the ground or the sea" : inReach ? "Naval guns: click to fire here" : "Out of reach: she sails in first, then fires",
         IM_COL32(16, 20, 26, 220), aim);
}

// A target the warship was ordered onto and waits to fire on (her guns reloading, support not yet cleared, or she is
// sailing into reach): a pulsing ring on it and how long until the guns fire, so the order is not taken for ignored
// (owner, 2026-11-02: "text says firing it as soon as they are ready but it is not doing it").
void DrawNavalTarget(ImDrawList* draw)
{
    const NavalInfo n = Naval();
    if (!n.attack || !n.alive)
        return;
    ScreenPoint c;
    if (!Project(Vector3(n.attackX, Ground(n.attackX, n.attackY) + 0.4f, n.attackY), c))
        return;
    const float pulse = 0.5f + 0.5f * std::sin(static_cast<float>(ImGui::GetTime()) * 4.0f);
    const ImVec2 at(c.x, c.y);
    draw->AddCircle(at, 16.0f + 6.0f * pulse, WithAlpha(ColWarn, 0.5f + 0.5f * pulse), 32, 2.5f);
    draw->AddLine(ImVec2(at.x - 10.0f, at.y), ImVec2(at.x + 10.0f, at.y), ColWarn, 1.5f);
    draw->AddLine(ImVec2(at.x, at.y - 10.0f), ImVec2(at.x, at.y + 10.0f), ColWarn, 1.5f);
    char text[64];
    if (n.attackIn > 0.0f)
        std::snprintf(text, sizeof(text), "Naval guns: fire in %.0f s", n.attackIn);
    else
        std::snprintf(text, sizeof(text), "Naval guns: sailing into reach");
    Pill(draw, ImVec2(at.x, at.y + 32.0f), Font().body, 13.0f, text, IM_COL32(16, 20, 26, 220), ColWarn);
}
