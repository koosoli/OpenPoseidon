// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Whole World: the data credits drawn on screen while their data is (FABLEFLIGHT WP3, needed for Google's
// Photorealistic 3D Tiles, whose terms require the logo and the visible tiles' copyright strings on screen;
// the other sources' credits ride the same line). Each source sets its own entry (key -> text) while it is
// in use and clears it (empty text) when not; World::DrawEarthCredits joins them, bottom left, every frame.
#include <map>
#include <mutex>
#include <string>

namespace Poseidon::EarthStreaming
{
class CreditRegistry
{
  public:
    void Set(const std::string& key, std::string text)
    {
        std::lock_guard lock(_mutex);
        if (text.empty())
            _credits.erase(key);
        else
            _credits[key] = std::move(text);
    }
    std::string Line() const
    {
        std::lock_guard lock(_mutex);
        std::string line;
        for (const auto& [key, text] : _credits)
            line += (line.empty() ? "" : "  |  ") + text;
        return line;
    }

  private:
    mutable std::mutex _mutex;
    std::map<std::string, std::string> _credits; // ordered by key: "0 imagery", "1 content", "2 photo3d", ...
};
inline CreditRegistry& Credits()
{
    static CreditRegistry registry;
    return registry;
}
} // namespace Poseidon::EarthStreaming

namespace Poseidon
{
// EarthCreditsDraw.cpp: the joined line, bottom left (World, every frame; nothing outside the Whole World)
void DrawEarthCredits();
} // namespace Poseidon
