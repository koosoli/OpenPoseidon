#pragma once
// The ranking behind the interaction prompt: which of the stock actions on the thing you look at is the
// one F runs. Pure (no engine state) so it is unit-tested. The stock UIAction list still decides what is
// offered; this only picks one of it. Getting in comes in the order driver, gunner, commander, cargo; then a
// door (the nearest), a ladder, ammunition before a weapon, the service actions. Everything else
// (drop, night vision, weapon in hand, ...) is never an F action - it stays in the classic action menu.
//
// Ported from the VBS1 Remastered fork (GPL-3.0-or-later): UI/InGame/InteractPrompt.cpp, MainAction. See
// THIRD_PARTY_NOTICES.md.

#include <Poseidon/Game/UIActionType.hpp>

namespace Poseidon::InteractRank
{
struct Candidate
{
    UIActionType type = ATNone;
    float priority = 0; //!< the stock UIAction priority
    float distance = 0; //!< metres from the player to what the action acts on
};

//! the rank of an action type: 0 = never an F action, bigger wins
inline int Class(UIActionType t)
{
    switch (t)
    {
        case ATGetInDriver:
            return 100;
        case ATGetInGunner:
            return 90;
        case ATGetInCommander:
            return 80;
        case ATGetInCargo:
            return 70;
        case ATOpenDoor:
        case ATCloseDoor:
            return 60;
        case ATLadderOnDown:
        case ATLadderOnUp:
            return 55;
        case ATTakeMagazine:
            return 50;
        case ATTakeWeapon:
            return 45;
        case ATHeal:
            return 44;
        case ATRepair:
            return 43;
        case ATRefuel:
            return 42;
        case ATRearm:
            return 41;
        case ATClimbAboard:
            return 40;
        case ATTakeFlag:
            return 35;
        default:
            return 0;
    }
}

inline bool Eligible(UIActionType t)
{
    return Class(t) > 0;
}

//! the index of the main action, or -1 when none is eligible. Higher class wins; within a class the
//! nearer one (the nearest door), then the higher stock priority.
inline int Best(const Candidate* c, int n)
{
    int best = -1;
    for (int i = 0; i < n; i++)
    {
        const int ci = Class(c[i].type);
        if (ci == 0)
            continue;
        if (best < 0)
        {
            best = i;
            continue;
        }
        const int cb = Class(c[best].type);
        if (ci != cb ? ci > cb
                     : (c[i].distance != c[best].distance ? c[i].distance < c[best].distance
                                                          : c[i].priority > c[best].priority))
            best = i;
    }
    return best;
}
} // namespace Poseidon::InteractRank
