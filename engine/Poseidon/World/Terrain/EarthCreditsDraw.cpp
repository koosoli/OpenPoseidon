// SPDX-License-Identifier: GPL-3.0-or-later
// Whole World data credits on screen (EarthCredits.hpp): one small line, bottom left, with a dark shadow so it
// reads over any imagery. Drawn by World every frame while the Whole World is on; nothing otherwise.
#include <Poseidon/World/Terrain/EarthCredits.hpp>
#include <Poseidon/World/Terrain/EarthStreamingMode.hpp>

#include <Poseidon/Graphics/Core/Engine.hpp>
#include <Poseidon/IO/ParamFile/ParamFile.hpp>
#include <Poseidon/IO/ParamFileExt.hpp>

namespace Poseidon
{
void DrawEarthCredits()
{
    if (!EarthStreaming::Enabled() || !GEngine)
        return;
    const std::string line = EarthStreaming::Credits().Line();
    if (line.empty())
        return;
    static Ref<Font> font;
    if (!font)
    {
        const ParamEntry& cls = Res >> "RscTitlesText";
        font = GLOB_ENGINE->LoadFont(GetFontID(cls >> "fontBasic"));
        if (!font)
            return;
    }
    constexpr float size = 0.022f;
    const float x = 0.008f, y = 1.0f - size - 0.006f;
    GEngine->DrawText(Point2DFloat(x + 0.0012f, y + 0.0016f), size, font, PackedColor(0xc0000000), line.c_str());
    GEngine->DrawText(Point2DFloat(x, y), size, font, PackedColor(0xf0ffffff), line.c_str());
}
} // namespace Poseidon
