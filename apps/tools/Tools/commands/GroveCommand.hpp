// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <CLI/CLI.hpp>

namespace PoseidonTools
{
// GROVE-INGAME-GEN: `grove build` -- a Grove tree pack (@OP_GroveTrees / @OP_GroveSingles) from its recipe, the
// species text and grove-gen (engine/Poseidon/Asset/Formats/Procedural/GrovePack.hpp).
class GroveCommand
{
  public:
    static void Setup(CLI::App& app);
};
} // namespace PoseidonTools
