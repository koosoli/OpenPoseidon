#pragma once

// The script dialect of the mission (and of the main menu) -- menu switch P1-5,
// docs/handover/MENU-SWITCH-SCRIPTS.md.
//
// With OP_SCRIPT_DIALECT=1 the rules a mission's own code runs under (init lines, triggers,
// waypoints, the scripts in its folder) are the rules of the game the mission belongs to:
//   - an original mission: the game whose archive or folder it comes from (Cold War Assault for
//     CWA's own and the player's missions);
//   - a mission made in the editor: what it was saved with (mission.sqm `opScriptDialect`), which
//     is the game of the main menu the editor was opened from (owner, 2026-11-29: Arma 3 menu ->
//     Arma 3, CWA / Open Poseidon menu -> always Cold War Assault). The editor shows the value and
//     can change it.
// The main menu runs under the game of the menu shown. Without OP_SCRIPT_DIALECT=1 nothing here
// changes any rule.

namespace Poseidon::MissionDialect
{
// 0 Cold War Assault, 1 Arma 1, 2 Arma 2, 3 Arma 3 (ScriptDialect::Game).

// The game of the program: the Arma game a single-game start mounted (Arma1Compat::Generation()),
// 0 without one.
int ProgramGame();

// The game a mission folder belongs to, from where it lies (Arma archives or folders: the mounted
// Arma game; everything else: Cold War Assault).
int GameForMissionDirectory(const char* missionDirectory);

// The game now in force for missions and menus (the last one applied, else ProgramGame()).
int Current();

// Sets the program-wide script rules to `game` (with OP_SCRIPT_DIALECT=1) and remembers it.
// `why` goes to the log when the game changes.
void Apply(int game, const char* why);

// A mission was selected (SetMission): its game from where it lies, or from description.ext's
// `opScriptDialect` when it has one.
void OnMissionSelected(const char* missionDirectory, const char* descriptionDialect);

// A main menu was opened: the game of the menu shown.
void OnMainMenu(int menuGame);

// The game of the main menu last opened (ProgramGame() before any): a mission made new in the
// editor takes it (owner, 2026-11-29).
int MenuGame();

// The game a mission edited in the editor runs under: its saved `opScriptDialect`, else the game
// its folder gives (Current()).
int EditorGame(const char* savedDialect);

// Display name for the editor: "Cold War Assault", "Arma 1", "Arma 2", "Arma 3".
const char* DisplayName(int game);

// "cwa" / "arma1" / "arma2" / "arma3" (also "0".."3", "ofp", "a1".."a3"); -1 when not recognised.
int ParseName(const char* name);
const char* Name(int game);
} // namespace Poseidon::MissionDialect
