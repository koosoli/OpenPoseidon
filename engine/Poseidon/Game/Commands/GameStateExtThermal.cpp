// SPDX-License-Identifier: GPL-3.0-or-later
// VBS1R-THERMAL script commands (VBS1 Remastered 4023860 drove its imager from sights and vehicle optics).
//
//   true setCamUseTi 0        (OA) the camera's view to thermal mode n: even n white hot, odd black hot;
//                             false setCamUseTi n turns it off
//   setThermalView n          0 off, 1 white hot, 2 black hot
//   thermalView               the current mode

#include <Poseidon/Game/Commands/GameStateExtCommon.hpp>

#include <Poseidon/World/Scene/ThermalModel.hpp>

#include <cmath>

using namespace Poseidon;

GameValue ThermalSetCamUseTi(const GameState*, GameValuePar oper1, GameValuePar oper2)
{
    const bool on = (bool)oper1;
    const float n = (float)oper2;
    const int mode = std::isfinite(n) ? static_cast<int>(std::floor(n)) : 0;
    Thermal::SetViewMode(on ? ((mode & 1) != 0 ? 2 : 1) : 0);
    return NOTHING;
}

GameValue ThermalSetView(const GameState*, GameValuePar oper1)
{
    const float n = (float)oper1;
    Thermal::SetViewMode(std::isfinite(n) ? static_cast<int>(n) : 0);
    return NOTHING;
}

GameValue ThermalViewCmd(const GameState*)
{
    return GameValue(static_cast<float>(Thermal::ViewMode()));
}
