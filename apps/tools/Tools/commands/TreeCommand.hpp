// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <CLI/CLI.hpp>

namespace PoseidonTools
{
// PTREE-001: `tree presets` and `tree generate` -- procedural trees as MLOD models
// (engine/Poseidon/Asset/Formats/Procedural/TreeGenerator.hpp).
class TreeCommand
{
  public:
    static void Setup(CLI::App& app);
};
} // namespace PoseidonTools
