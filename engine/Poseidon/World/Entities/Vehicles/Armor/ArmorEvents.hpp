// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Vehicle armour: the events of hits on vehicles for whoever listens (a crew voice, a damage card, a
// log).  Notify is called at every outcome - on the machine that decided it AND on every machine that got
// it over the network; the listener sets g_onEvent and keeps what concerns its local player.  A function
// pointer, so the armour code needs no listener to build.  Ported from VBS1 Remastered's ArmorEvents.

#include <cstdint>

namespace Poseidon
{
class EntityAI;

namespace ArmorEvents
{
enum class Ev : uint8_t
{
    ShotPen,
    ShotKill,
    ShotTurretOff,
    ShotRicochet,
    ShotNoPen,
    ShotDud,
    ShotOver,
    ShotShort,
    ShotLost,
    HitRicochet,
    HitNoPen,
    HitPen,
    Spall,
    Module,
    Immobilized,
    Fire,
    FireAuto,
    FireOut,
    AmmoBlowout,
    CrewWounded,
    CrewKilled,
    BailOut
};
// vehicle: the vehicle the line is about (the shooter's for Shot*, the hit one for the rest)
// module: kind ("engine", "track", "sight" ...) or nullptr; seat: "driver" / "gunner" / ... or nullptr
using Fn = void (*)(EntityAI* vehicle, Ev ev, const char* module, const char* seat);
extern Fn g_onEvent; // nullptr = nobody listens (defined in VehicleArmor.cpp)
inline void Notify(EntityAI* v, Ev e, const char* module = nullptr, const char* seat = nullptr)
{
    if (g_onEvent)
        g_onEvent(v, e, module, seat);
}
// the event's name for logs ("ShotPen" ...)
const char* Name(Ev e);
} // namespace ArmorEvents
} // namespace Poseidon
