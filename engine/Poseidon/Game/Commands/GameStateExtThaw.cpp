// SPDX-License-Identifier: GPL-3.0-or-later
// VBS1R-THAW script commands (after VBS1 Remastered's GameStateExtThaw.cpp, 9eec9ef).
//
//   time setThaw amount       the air over the snow: 0 frost .. 1 a thaw (rain, slush, meltwater), eased
//                             over `time` seconds (0: at once)
//   time setSnowMelt amount   the melt: 0 fresh snow .. 1 all gone, moved there over `time` seconds; in a
//                             thaw it goes on by itself from there
//   thawState                 [air, melt, slush, meltwater]

#include <Poseidon/Game/Commands/GameStateExtCommon.hpp>

#include <Poseidon/World/Weather/SnowMelt.hpp>

using namespace Poseidon;

GameValue ThawSetAirCmd(const GameState*, GameValuePar oper1, GameValuePar oper2)
{
    GSnowMelt().SetAir((float)oper2, (float)oper1);
    return NOTHING;
}

GameValue ThawSetMeltCmd(const GameState*, GameValuePar oper1, GameValuePar oper2)
{
    GSnowMelt().SetMelt((float)oper2, (float)oper1);
    return NOTHING;
}

GameValue ThawStateCmd(const GameState* state)
{
    GameValue value = state->CreateGameValue(GameArray);
    GameArrayType& array = value;
    const SnowMelt& m = GSnowMelt();
    array.Add(m.Air());
    array.Add(m.Melt());
    array.Add(m.Slush());
    array.Add(m.Meltwater());
    return value;
}
