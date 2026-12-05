// SPDX-License-Identifier: GPL-3.0-or-later
// The radio on screen, included by ConquestView.cpp inside its namespace after DrawToast (owner, 2026-10-28: "units
// still do not call in that they are under attack"). They did, in the chat and on a voice the owner had switched
// off: the command view now shows the radio's last lines under the top bar, a squad under attack or wiped out in red,
// for fourteen seconds each.

constexpr float RadioShown = 14.0f; // seconds a line stays on screen

void DrawRadioFeed()
{
    const std::vector<RadioLine> lines = RecentRadio(RadioShown);
    if (lines.empty())
        return;
    const ImGuiIO& io = ImGui::GetIO();
    ImDrawList* draw = ImGui::GetForegroundDrawList();
    float y = 140.0f; // under the top bar and the status toast
    int shown = 0;
    for (auto it = lines.rbegin(); it != lines.rend() && shown < 4; ++it, ++shown)
    {
        const RadioLine& line = *it;
        const float alpha = line.age > RadioShown - 1.5f ? std::max(0.0f, (RadioShown - line.age) / 1.5f) : 1.0f;
        const std::string text = line.who + ": " + line.text;
        const ImVec2 t = Measure(Font().body, 15.0f, text.c_str());
        const float w = std::min(t.x, io.DisplaySize.x - 120.0f);
        const ImVec2 a(io.DisplaySize.x * 0.5f - w * 0.5f - 14.0f, y), b(io.DisplaySize.x * 0.5f + w * 0.5f + 14.0f, y + t.y + 10.0f);
        const ImU32 colour = line.urgent ? ColBad : ColText;
        draw->AddRectFilled(a, b, WithAlpha(ColPanel, 0.85f * alpha), 8.0f);
        draw->AddRectFilled(a, ImVec2(a.x + 4.0f, b.y), WithAlpha(line.urgent ? ColBad : ColSelect, alpha), 8.0f, ImDrawFlags_RoundCornersLeft);
        draw->PushClipRect(a, b, true);
        Put(draw, Font().body, 15.0f, ImVec2(a.x + 14.0f, y + 5.0f), WithAlpha(colour, alpha), text.c_str());
        draw->PopClipRect();
        y = b.y + 4.0f;
    }
}
