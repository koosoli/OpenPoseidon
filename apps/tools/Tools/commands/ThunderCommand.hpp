#pragma once

#include <CLI/CLI.hpp>

namespace PoseidonTools
{

// `PoseidonTools thunder render`: a lightning flash's thunder at a given distance, rendered through
// the game's own code -- the bank choice / synthesis (Lightning, LightningDirector::ThunderWav) and
// the Steam Audio mixer (3D distance gain, air absorption, panning, outdoor reverb, output clip) --
// into a 48 kHz stereo WAV. THUNDER-SOUND's offline check of what the player hears.
class ThunderCommand
{
  public:
    static void Setup(CLI::App& app);
};

} // namespace PoseidonTools
