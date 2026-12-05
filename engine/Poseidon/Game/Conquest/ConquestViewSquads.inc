// SPDX-License-Identifier: GPL-3.0-or-later
// The command view's assets list -- the squads, the boats, the warship and the plane -- included by ConquestView.cpp
// inside its namespace (moved out to keep that file under 5000 lines).

// The assets list's vehicle icons (owner, 2026-11-02: "first you see all the squads and an icon if the squad has a tank,
// helicopter or whatever"): a small side view of what the squad drives, the boat, the warship and the plane.
enum class AssetIcon
{
    None,
    Truck,
    Apc,
    Tank,
    Heli,
    Boat,
    Ship,
    Plane
};

AssetIcon AssetIconOfRole(const std::string& role)
{
    if (role == "armour")
        return AssetIcon::Tank;
    if (role == "mechanised")
        return AssetIcon::Apc;
    if (role == "motorised" || role == "recon")
        return AssetIcon::Truck;
    if (role == "air" || role == "gunship")
        return AssetIcon::Heli;
    if (role == "boat")
        return AssetIcon::Boat;
    return AssetIcon::None;
}

// About 20 px wide, centred on c.
void DrawAssetIcon(ImDrawList* draw, ImVec2 c, AssetIcon icon, ImU32 col)
{
    const auto rect = [&](float x0, float y0, float x1, float y1) { draw->AddRectFilled(ImVec2(c.x + x0, c.y + y0), ImVec2(c.x + x1, c.y + y1), col, 1.0f); };
    switch (icon)
    {
        case AssetIcon::Tank:
            rect(-10.0f, 0.0f, 10.0f, 4.0f);   // hull and tracks
            rect(-5.0f, -4.0f, 4.0f, 0.0f);    // turret
            rect(4.0f, -3.0f, 12.0f, -2.0f);   // gun
            for (int i = 0; i < 4; i++)
                draw->AddCircleFilled(ImVec2(c.x - 7.0f + static_cast<float>(i) * 4.7f, c.y + 5.0f), 1.6f, col);
            break;
        case AssetIcon::Apc:
            rect(-10.0f, -3.0f, 10.0f, 3.0f);
            rect(-3.0f, -5.0f, 2.0f, -3.0f);
            for (int i = 0; i < 4; i++)
                draw->AddCircleFilled(ImVec2(c.x - 7.0f + static_cast<float>(i) * 4.7f, c.y + 4.5f), 1.8f, col);
            break;
        case AssetIcon::Truck:
            rect(-10.0f, -4.0f, 3.0f, 2.0f);   // the bed
            rect(4.0f, -2.0f, 10.0f, 2.0f);    // the cab
            draw->AddCircleFilled(ImVec2(c.x - 6.0f, c.y + 4.0f), 2.2f, col);
            draw->AddCircleFilled(ImVec2(c.x + 7.0f, c.y + 4.0f), 2.2f, col);
            break;
        case AssetIcon::Heli:
            draw->AddEllipseFilled(ImVec2(c.x - 2.0f, c.y + 1.0f), ImVec2(6.0f, 3.5f), col);
            rect(3.0f, 0.0f, 11.0f, 1.5f);     // the tail
            rect(-11.0f, -5.0f, 7.0f, -4.0f);  // the rotor
            rect(-2.5f, -4.0f, -1.5f, -2.0f);
            break;
        case AssetIcon::Boat:
        {
            const ImVec2 hull[4] = {ImVec2(c.x - 10.0f, c.y), ImVec2(c.x + 10.0f, c.y), ImVec2(c.x + 6.0f, c.y + 4.0f), ImVec2(c.x - 8.0f, c.y + 4.0f)};
            draw->AddConvexPolyFilled(hull, 4, col);
            rect(-3.0f, -4.0f, 3.0f, 0.0f);
            break;
        }
        case AssetIcon::Ship:
        {
            const ImVec2 hull[4] = {ImVec2(c.x - 11.0f, c.y), ImVec2(c.x + 11.0f, c.y), ImVec2(c.x + 8.0f, c.y + 4.0f), ImVec2(c.x - 9.0f, c.y + 4.0f)};
            draw->AddConvexPolyFilled(hull, 4, col);
            rect(-6.0f, -3.0f, 4.0f, 0.0f);
            rect(-2.0f, -6.0f, 0.0f, -3.0f);
            rect(4.0f, -2.0f, 10.0f, -1.0f);   // a gun
            break;
        }
        case AssetIcon::Plane:
        {
            rect(-10.0f, -1.0f, 10.0f, 1.0f);  // fuselage
            const ImVec2 wing[3] = {ImVec2(c.x - 2.0f, c.y), ImVec2(c.x + 3.0f, c.y), ImVec2(c.x - 1.0f, c.y + 6.0f)};
            draw->AddConvexPolyFilled(wing, 3, col);
            rect(-10.0f, -5.0f, -8.0f, 0.0f);  // the fins
            break;
        }
        case AssetIcon::None:
            break;
    }
}

void DrawSquadList(const Snapshot& snap, const std::vector<SquadDraw>& squads_)
{
    // Assets (owner, 2026-11-02: "extend the squad list (and maybe rename it) ... ship and boat will also be in that
    // list"): the squads first, then the boats, then the warship, then the plane while it is out.
    std::vector<SquadDraw> squads(squads_);
    std::stable_partition(squads.begin(), squads.end(), [](const SquadDraw& d) { return d.group.role != "boat"; });
    const ImGuiIO& io = ImGui::GetIO();
    // Above the minimap, never over it.
    ImGui::PushStyleColor(ImGuiCol_ScrollbarBg, IM_COL32(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_ScrollbarGrab, WithAlpha(ColSelect, 0.45f));
    ImGui::PushStyleColor(ImGuiCol_ScrollbarGrabHovered, WithAlpha(ColSelect, 0.7f));
    ImGui::PushStyleColor(ImGuiCol_ScrollbarGrabActive, WithAlpha(ColSelect, 0.9f));
    if (BeginPanel("##conquest_squads", ImVec2(14.0f, 96.0f), ImVec2(0.0f, 0.0f),
                   ImVec2(272.0f, std::max(120.0f, io.DisplaySize.y - 96.0f - 254.0f)), true))
    {
        // The header folds the list (owner, 2026-10-28: "make the squad list collapsible"); folded, it still shows
        // the squads in a firefight, and how many there are.
        State& st = St();
        const float width = 228.0f;
        const float pulse = 0.5f + 0.5f * std::sin(static_cast<float>(ImGui::GetTime()) * 7.0f);
        const int fighting = static_cast<int>(std::count_if(squads.begin(), squads.end(), [](const SquadDraw& d) { return d.group.fighting; }));
        {
            const ImVec2 at = ImGui::GetCursorScreenPos();
            if (ImGui::InvisibleButton("##squads_head", ImVec2(width, 22.0f)))
                st.squadsCollapsed = !st.squadsCollapsed;
            ImDrawList* draw = ImGui::GetWindowDrawList();
            if (ImGui::IsItemHovered())
                draw->AddRectFilled(at, ImVec2(at.x + width, at.y + 22.0f), ColCardHover, 5.0f);
            Put(draw, Font().display, 15.0f, ImVec2(at.x + 2.0f, at.y + 2.0f), ColMuted, st.squadsCollapsed ? "ASSETS  +" : "ASSETS  -");
            char count[48];
            if (fighting > 0)
                std::snprintf(count, sizeof(count), "%d in contact  %d", fighting, static_cast<int>(squads.size()));
            else
                std::snprintf(count, sizeof(count), "%d", static_cast<int>(squads.size()));
            const ImVec2 cw = Measure(Font().bold, 14.0f, count);
            Put(draw, Font().bold, 14.0f, ImVec2(at.x + width - cw.x - 2.0f, at.y + 3.0f),
                fighting > 0 ? WithAlpha(ColBad, 0.55f + 0.45f * pulse) : ColMuted, count);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip(st.squadsCollapsed ? "Show every squad, boat, the warship and the plane"
                                                     : "Fold the list (squads in a firefight stay)");
        }
        // The warship and the plane, pinned under the header side by side, folded or not (owner, 2026-11-02: "make sure
        // i can also select the big war ship from the list"): below the squads they were out of sight once there were
        // more than nine. The warship's card selects it; the plane's shows it while it is out.
        {
            const float half = (width - 6.0f) * 0.5f;
            const NavalInfo n = Naval();
            const bool shipThere = n.present && n.alive;
            {
                const ImVec2 at = ImGui::GetCursorScreenPos();
                if (ImGui::InvisibleButton("##ship_card", ImVec2(half, 30.0f)) && shipThere)
                {
                    SelectShip();
                    FocusOn(n.x, n.y);
                }
                const bool hovered = ImGui::IsItemHovered();
                ImDrawList* draw = ImGui::GetWindowDrawList();
                const ImVec2 b(at.x + half, at.y + 30.0f);
                draw->AddRectFilled(at, b, !shipThere ? IM_COL32(40, 40, 44, 160) : st.shipSelected ? WithAlpha(ColSelect, 0.16f)
                                                                                 : hovered ? ColCardHover : ColCard, 7.0f);
                if (st.shipSelected && shipThere)
                    draw->AddRect(at, b, WithAlpha(ColSelect, 0.8f), 7.0f, 0, 1.2f);
                DrawAssetIcon(draw, ImVec2(at.x + 16.0f, at.y + 15.0f), AssetIcon::Ship,
                              shipThere ? SideColour(PlayerSide(), 0.95f) : IM_COL32(110, 110, 118, 255));
                Put(draw, Font().bold, 13.0f, ImVec2(at.x + 32.0f, at.y + 2.0f), shipThere ? ColText : ColMuted, "Warship");
                Put(draw, Font().body, 11.0f, ImVec2(at.x + 32.0f, at.y + 16.0f), ColMuted,
                    !n.present ? "none" : !n.alive ? "sunk" : n.moving ? "under way" : "on station");
                if (hovered)
                    ImGui::SetTooltip(shipThere ? "Select the warship: right click water sails her, right click land fires her guns"
                                                : "No warship: build one from the command bar");
            }
            ImGui::SameLine(0.0f, 6.0f);
            {
                const AirStrikeInfo a = AirStrike();
                const ImVec2 at = ImGui::GetCursorScreenPos();
                if (ImGui::InvisibleButton("##plane_card", ImVec2(half, 30.0f)) && a.planeOut)
                    FollowPlane(a.plane, a.planeX, a.planeY);
                const bool hovered = ImGui::IsItemHovered();
                ImDrawList* draw = ImGui::GetWindowDrawList();
                const ImVec2 b(at.x + half, at.y + 30.0f);
                draw->AddRectFilled(at, b, !a.planeOut ? IM_COL32(40, 40, 44, 160) : hovered ? ColCardHover : ColCard, 7.0f);
                DrawAssetIcon(draw, ImVec2(at.x + 16.0f, at.y + 15.0f), AssetIcon::Plane,
                              a.planeOut ? SideColour(PlayerSide(), 0.95f) : IM_COL32(110, 110, 118, 255));
                Put(draw, Font().bold, 13.0f, ImVec2(at.x + 32.0f, at.y + 2.0f), a.planeOut ? ColText : ColMuted, "Plane");
                char what[48];
                if (!a.planeOut)
                    std::snprintf(what, sizeof(what), "%s", a.cooldownLeft > 0.0f ? "rearming" : "at base");
                else if (a.cover && a.coverLeft > 0.0f)
                    std::snprintf(what, sizeof(what), "covering %.0f s", a.coverLeft);
                else
                    std::snprintf(what, sizeof(what), "%s", a.cover ? "cover inbound" : "strike");
                Put(draw, Font().body, 11.0f, ImVec2(at.x + 32.0f, at.y + 16.0f), ColMuted, what);
                if (hovered)
                    ImGui::SetTooltip(a.planeOut ? "Show the plane" : "The attack plane: Air strike or Air cover in the command bar");
            }
        }
        for (const SquadDraw& d : squads)
        {
            if (st.squadsCollapsed && !d.group.fighting)
                continue;
            ImGui::PushID(d.group.id);
            const bool sel = IsSelected(d.group.id);
            const float h = sel ? 46.0f : 28.0f;
            const ImVec2 at = ImGui::GetCursorScreenPos();
            if (ImGui::InvisibleButton("card", ImVec2(width, h)))
            {
                if (io.KeyShift || io.KeyCtrl)
                {
                    ToggleSelected(d.group.id);
                    St().unit = nullptr;
                }
                else
                {
                    St().selected = {d.group.id};
                    FocusLeader(d.group.id);
                }
                St().shipSelected = false;
            }
            const bool hovered = ImGui::IsItemHovered();
            if (hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
                FocusOn(d.worldX, d.worldY);
            ImDrawList* draw = ImGui::GetWindowDrawList();
            const ImVec2 b(at.x + width, at.y + h);
            const ImU32 shade = SquadShade(d.group.side, d.group.id);
            draw->AddRectFilled(at, b, sel ? WithAlpha(ColSelect, 0.16f) : hovered ? ColCardHover : ColCard, 7.0f);
            if (sel)
                draw->AddRect(at, b, WithAlpha(ColSelect, 0.8f), 7.0f, 0, 1.2f);
            // Idle -- waiting for orders, or getting nowhere -- the card flashes yellow (owner, 2026-10-28: "if a unit
            // is idling ... the squad view also flashes up in yellow").
            if (d.group.idle && !d.group.fighting)
            {
                draw->AddRectFilled(at, b, WithAlpha(ColWarn, 0.08f + 0.22f * pulse), 7.0f);
                draw->AddRect(at, b, WithAlpha(ColWarn, 0.3f + 0.5f * pulse), 7.0f, 0, 1.6f);
            }
            // In a firefight the card flashes (owner, 2026-10-28: "make the squad that is in an active firefight flash
            // up"): red behind it, its edge and a bar on its left pulsing.
            if (d.group.fighting)
            {
                draw->AddRectFilled(at, b, WithAlpha(ColBad, 0.10f + 0.32f * pulse), 7.0f);
                draw->AddRect(at, b, WithAlpha(ColBad, 0.35f + 0.6f * pulse), 7.0f, 0, 2.0f);
                draw->AddRectFilled(ImVec2(at.x + 1.0f, at.y + 5.0f), ImVec2(at.x + 4.0f, b.y - 5.0f), WithAlpha(ColBad, 0.5f + 0.5f * pulse), 1.5f);
            }
            DrawSymbol(draw, ImVec2(at.x + 16.0f, at.y + 20.0f), 8.0f, ArmOfRole(d.group.role), false, shade, 1.0f, false);
            const std::string name = CallsignFull(d.group.id);
            Put(draw, Font().bold, 14.0f, ImVec2(at.x + 32.0f, at.y + 5.0f), ColText, name.c_str());
            if (d.group.locked && !d.group.playerLed)
            {
                const float nx = at.x + 32.0f + Measure(Font().bold, 14.0f, name.c_str()).x + 6.0f;
                draw->AddCircleFilled(ImVec2(nx + 3.0f, at.y + 14.0f), 3.0f, ColSelect); // under your orders
            }
            // Strength: one pip per soldier the squad started with.
            const int size = std::max(d.group.size, d.men);
            // what it drives, left of the pips
            if (const AssetIcon icon = AssetIconOfRole(d.group.role); icon != AssetIcon::None)
                DrawAssetIcon(draw, ImVec2(b.x - 10.0f - static_cast<float>(size) * 7.0f - 14.0f, at.y + 14.0f), icon,
                              IM_COL32(220, 224, 232, 230));
            for (int i = 0; i < size; i++)
            {
                const ImVec2 pt(b.x - 10.0f - static_cast<float>(size - 1 - i) * 7.0f, at.y + 14.0f);
                if (i < d.men)
                    draw->AddCircleFilled(pt, 2.5f, shade);
                else
                    draw->AddCircle(pt, 2.5f, IM_COL32(255, 255, 255, 60), 10, 1.0f);
            }
            if (sel)
            {
                std::string buffer;
                const char* task = Task(d.group, snap, buffer);
                Put(draw, Font().body, 12.5f, ImVec2(at.x + 32.0f, at.y + 26.0f),
                    d.group.stalled ? ColWarn : d.group.playerLed ? ColSelect : ColMuted, task);
            }
            else if (hovered)
            {
                std::string buffer;
                ImGui::BeginTooltip();
                ImGui::TextUnformatted((d.group.typeName + "  -  " + Task(d.group, snap, buffer) + (d.group.fighting ? "  -  IN CONTACT" : "")).c_str());
                ImGui::EndTooltip();
            }
            ImGui::PopID();
        }
        // The squads wiped out, greyed out under the living (the last six).
        if (!st.squadsCollapsed)
        {
            const std::vector<LostSquadInfo> lost = LostSquads();
            for (size_t i = lost.size() > 6 ? lost.size() - 6 : 0; i < lost.size(); i++)
            {
                const ImVec2 at = ImGui::GetCursorScreenPos();
                ImGui::Dummy(ImVec2(width, 24.0f));
                ImDrawList* draw = ImGui::GetWindowDrawList();
                draw->AddRectFilled(at, ImVec2(at.x + width, at.y + 22.0f), IM_COL32(40, 40, 44, 160), 7.0f);
                const std::string name = CallsignFull(lost[i].id);
                Put(draw, Font().bold, 13.0f, ImVec2(at.x + 32.0f, at.y + 4.0f), IM_COL32(120, 120, 128, 255), name.c_str());
                const std::string what = "wiped out " + lost[i].where;
                Put(draw, Font().body, 11.0f, ImVec2(at.x + 110.0f, at.y + 5.0f), IM_COL32(110, 110, 118, 255), what.c_str());
                draw->AddLine(ImVec2(at.x + 10.0f, at.y + 11.0f), ImVec2(at.x + 22.0f, at.y + 11.0f), IM_COL32(110, 110, 118, 255), 2.0f);
                if (ImGui::IsMouseHoveringRect(at, ImVec2(at.x + width, at.y + 22.0f)))
                    ImGui::SetTooltip("%s, wiped out %s, %.0f min ago", lost[i].type.c_str(), lost[i].where.c_str(), lost[i].secondsAgo / 60.0f);
            }
        }
        if (squads.empty())
            Label(Font().body, 13.0f, ColMuted, "No squads. Press B to deploy.");
        else if (st.squadsCollapsed && fighting == 0)
            Label(Font().body, 12.0f, ColMuted, "None in contact.");
        // more below: a fade at the panel's foot and a word that it scrolls
        if (ImGui::GetScrollMaxY() - ImGui::GetScrollY() > 1.0f)
        {
            ImDrawList* fg = ImGui::GetWindowDrawList();
            const ImVec2 wp = ImGui::GetWindowPos(), ws = ImGui::GetWindowSize();
            const float top = wp.y + ws.y - 34.0f;
            fg->PushClipRect(wp, ImVec2(wp.x + ws.x, wp.y + ws.y), false);
            fg->AddRectFilledMultiColor(ImVec2(wp.x + 4.0f, top), ImVec2(wp.x + ws.x - 4.0f, wp.y + ws.y - 4.0f), IM_COL32(16, 20, 28, 0),
                                        IM_COL32(16, 20, 28, 0), IM_COL32(16, 20, 28, 235), IM_COL32(16, 20, 28, 235));
            const char* more = "more below - scroll";
            const ImVec2 m = Measure(Font().bold, 12.0f, more);
            Put(fg, Font().bold, 12.0f, ImVec2(wp.x + (ws.x - m.x) * 0.5f, wp.y + ws.y - m.y - 8.0f), ColSelect, more);
            fg->PopClipRect();
        }
    }
    ImGui::End();
    ImGui::PopStyleColor(4);
}

