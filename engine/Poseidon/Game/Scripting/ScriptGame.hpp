#pragma once

// The game whose rules the script now running follows (menu switch P1-4,
// docs/handover/MENU-SWITCH-SCRIPTS.md).
//
// Script commands used to ask Arma1Compat::Generation(): the one Arma game mounted for the whole
// program. With several games loaded at once a command must follow the script that calls it: an
// Arma 2 command called from an Arma 1 script behaves as in Arma 1. With OP_SCRIPT_DIALECT=1 this
// is the dialect in force (ScriptDialect.hpp); without it, Generation() as before.
//
// Outside any script scope the dialect in force is the program's, which a single-game start sets
// to that game (Arma1Compat::MountArchives), so both answers agree there.

#include <Evaluator/ScriptDialect.hpp>
#include <Poseidon/Game/Compat/Arma1Compat.hpp>

inline int ScriptDialectGame()
{
    return ScriptDialect::PerScript() ? ScriptDialect::Current().game : Poseidon::Arma1Compat::Generation();
}
