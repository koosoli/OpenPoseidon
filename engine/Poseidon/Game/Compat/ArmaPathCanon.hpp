// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// MENU-SWITCH-PATHS: make an archive path unique when several Arma games are loaded together.
//
// Arma 1 and Arma 2 declare the same archive prefixes (`ca\a10`, `ca\weapons`, ... 19 in all) and
// 6,428 identical file paths, 75 % of them different files. With both mounted, QIFStreamB::AutoBank
// answers every such path from whichever archive was mounted first. The plan (handover
// docs/handover/MENU-SWITCH-PATHS.md) mounts each game under its own root (`arma1\ca\...`,
// `arma2\ca\...`) and resolves every reference once, from (path, game it came from), here.
//
// Pure path logic, standard library only, so it is testable without the engine. Nothing calls it
// yet (P2-1): no mount, loader or cache behaves differently until a later package wires it in.
//
// Thread safety: fill an ArmaPrefixDirectory on one thread (mount time), then read it from any
// number of threads. The fallback counter is atomic.

#include <Poseidon/Game/Compat/ArmaGame.hpp>

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace Poseidon::Compat
{

/// Canonical spelling for comparisons, the way AutoBank compares (CmpStartStr): lower case,
/// '/' read as '\', leading separators dropped (callers strip the leading '\' before AutoBank).
std::string NormalizeArmaPath(std::string_view path);

/// Which archive prefixes each game declares (the PBO header's `prefix`, or the file stem).
class ArmaPrefixDirectory
{
  public:
    /// Record a declared prefix of `game`; stored normalized with one trailing '\'.
    void Add(ArmaGame game, std::string_view prefix);
    void Clear();

    /// Longest declared prefix of `game` that `path` starts with, normalized with its trailing
    /// '\'; empty if none. Longest wins, like AutoBank (Arma 3 nests its prefixes).
    std::string_view Match(ArmaGame game, std::string_view path) const;
    bool Has(ArmaGame game, std::string_view path) const { return !Match(game, path).empty(); }

    /// Bit (1 << int(game)) set for every game that declares a prefix `path` falls under.
    unsigned GamesFor(std::string_view path) const;

    /// Prefixes declared by both games (the Arma 1 x Arma 2 overlap), sorted.
    std::vector<std::string> SharedPrefixes(ArmaGame a, ArmaGame b) const;

    std::size_t Count(ArmaGame game) const { return _prefixes[Index(game)].size(); }

  private:
    static std::size_t Index(ArmaGame game) { return static_cast<std::size_t>(game) & 3u; }
    std::array<std::vector<std::string>, kArmaGameCount> _prefixes;
};

struct ArmaPathStats
{
    /// Paths of an Arma 1/2 file that no prefix of that game covers: left unchanged (the CWA
    /// fallback) and counted, so a log can name references that leave their own game.
    std::atomic<std::uint64_t> fallbacks{0};
    /// Paths rewritten under the game's own root.
    std::atomic<std::uint64_t> rooted{0};
};

/// True when `path` already starts with a game root (`arma1\`, `arma2\`) and is unique.
bool IsGameRootedPath(std::string_view path);

/// The unique path for `path` as referenced from a file of `game`:
///  - Arma 1 / Arma 2, path under one of that game's declared prefixes -> `<root>\<path>`
///    (`ca\a10\a10.p3d` from Arma 1 -> `arma1\ca\a10\a10.p3d`); a leading '\' is kept, '/' becomes
///    '\', the case of the path is kept (lookups are case-insensitive).
///  - CWA, Arma 3 (`a3\...`), already rooted paths, empty paths, drive paths: unchanged.
///  - Arma 1 / Arma 2, path not under any of that game's prefixes: unchanged, counted in
///    `stats->fallbacks` (CWA fallback).
std::string CanonicalArmaPath(std::string_view path, ArmaGame game, const ArmaPrefixDirectory& directory,
                              ArmaPathStats* stats = nullptr);

} // namespace Poseidon::Compat
