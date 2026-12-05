// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// MENU-SWITCH: which game a file, an archive or a script comes from.
//
// Shared interface of the two menu-switch work streams: the file-path stream (archives and
// references per game, docs/handover/MENU-SWITCH-PATHS.md) and the script-dialect stream
// (docs/handover/MENU-SWITCH-SCRIPTS.md). Keep this header small and dependency-free; change it
// only after agreeing on it through the menu-switch integration branch.

#include <string_view>

namespace Poseidon::Compat
{

enum class ArmaGame : int
{
    Cwa = 0,
    Arma1 = 1,
    Arma2 = 2,
    Arma3 = 3,
};

inline constexpr int kArmaGameCount = 4;

/// Human-readable name for logs ("CWA", "Arma 1", ...).
constexpr std::string_view ArmaGameName(ArmaGame game)
{
    switch (game)
    {
        case ArmaGame::Cwa:
            return "CWA";
        case ArmaGame::Arma1:
            return "Arma 1";
        case ArmaGame::Arma2:
            return "Arma 2";
        case ArmaGame::Arma3:
            return "Arma 3";
    }
    return "?";
}

/// Mount root that makes this game's archive prefixes unique when several games are loaded
/// together: Arma 1 and Arma 2 share their `ca\...` prefixes, so they get `arma1\` / `arma2\`.
/// CWA and Arma 3 (`a3\...`) overlap with nothing and keep their prefixes (empty root).
constexpr std::string_view ArmaGameRootPrefix(ArmaGame game)
{
    switch (game)
    {
        case ArmaGame::Arma1:
            return "arma1";
        case ArmaGame::Arma2:
            return "arma2";
        default:
            return {};
    }
}

/// The value AppConfig::GetArmaGeneration() returns (0 none/CWA, 1, 2, 3) as a game.
constexpr ArmaGame ArmaGameFromGeneration(int generation)
{
    return generation == 1   ? ArmaGame::Arma1
           : generation == 2 ? ArmaGame::Arma2
           : generation == 3 ? ArmaGame::Arma3
                             : ArmaGame::Cwa;
}

} // namespace Poseidon::Compat
