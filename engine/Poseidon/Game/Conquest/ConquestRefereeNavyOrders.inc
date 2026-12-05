// SPDX-License-Identifier: GPL-3.0-or-later
// The warship ordered at a place like any unit, included by ConquestReferee.cpp inside its anonymous namespace after
// ConquestRefereeNaval.inc (owner, 2026-10-28: "if I select the battleship why can I not set it to attack a place? I
// cannot click on it and say go there").
//
// Attack: a target within her guns' reach is fired on (as soon as the guns are ready); one beyond it, she sails to a
// station off it first -- open water three quarters of the guns' reach away, the nearest to her that she can get to --
// and the guns fire when she is within reach. Go there: SailFor, which takes the nearest deep water to a point on the
// shallows or the shore.

// The side's warship on (x, y): fires, or sails into reach and then fires. False with the reason when she cannot.
bool NavyAttackFor(Referee& r, int side, float x, float y, std::string* reason)
{
    const auto refuse = [&](const std::string& why)
    {
        if (reason)
            *reason = why;
        return false;
    };
    if (side < 0 || side >= r.war.sideCount)
        return refuse("no war");
    NavyState& n = r.navy[side];
    const EntityAI* ship = n.ship;
    if (!ship || ship->IsDammageDestroyed())
        return refuse("there is no warship");
    const Vector3 at = ship->Position();
    const float now = Now();
    if (std::hypot(at.X() - x, at.Z() - y) <= NavalRange)
    {
        if (now >= n.lastShot + NavalCooldown && SupportWait(r, now) <= 0.0f)
            return NavalFor(r, side, x, y, reason);
        n.attack = true;
        n.attackX = x;
        n.attackY = y;
        const float wait = std::max(n.lastShot + NavalCooldown - now, SupportWait(r, now));
        Radio(r, side, "Warship: target noted. Her guns " +
                           std::string(SupportWait(r, now) >= n.lastShot + NavalCooldown - now ? "are not cleared to fire yet"
                                                                                               : "are reloading") +
                           "; they fire on it in " + std::to_string(static_cast<int>(wait + 0.5f)) + " seconds.");
        return true;
    }
    // Out of reach: a station off the target, the nearest to her.
    float bestD = 1.0e9f, sx = 0.0f, sy = 0.0f;
    for (const float frac : {0.75f, 0.9f, 0.6f})
    {
        const float radius = NavalRange * frac;
        for (int k = 0; k < 48; k++)
        {
            const float a = 6.2831853f * static_cast<float>(k) / 48.0f;
            const float px = x + std::sin(a) * radius, py = y + std::cos(a) * radius;
            const float d = std::hypot(px - at.X(), py - at.Z());
            if (d < bestD && ShipFits(n, px, py, std::atan2(px - at.X(), py - at.Z())))
            {
                bestD = d;
                sx = px;
                sy = py;
            }
        }
        if (bestD < 1.0e9f)
            break;
    }
    if (bestD >= 1.0e9f)
        return refuse("there is no open water within the guns' reach of it");
    std::string why;
    if (!SailFor(r, side, sx, sy, &why))
        return refuse(why);
    n.attack = true;
    n.attackX = x;
    n.attackY = y;
    Radio(r, side, "Warship sailing into range of the target. Her guns fire as soon as it is within reach.");
    WarLog(Name(side) + " warship sails to attack " + std::to_string(static_cast<int>(x)) + " " + std::to_string(static_cast<int>(y)));
    return true;
}

// Once a second: a warship with a target fires when it is in reach and her guns are ready; one that stopped short of
// it says so.
void StepNavyAttacks(Referee& r, float now)
{
    for (int side = 0; side < r.war.sideCount; side++)
    {
        NavyState& n = r.navy[side];
        if (!n.attack)
            continue;
        const EntityAI* ship = n.ship;
        if (!ship || ship->IsDammageDestroyed())
        {
            n.attack = false;
            continue;
        }
        const float d = std::hypot(ship->Position().X() - n.attackX, ship->Position().Z() - n.attackY);
        if (d > NavalRange)
        {
            if (!n.moving)
            {
                n.attack = false;
                Radio(r, side, "Commander, the warship could not get within reach of the target. Please advise.");
            }
            continue;
        }
        if (now < n.lastShot + NavalCooldown || SupportWait(r, now) > 0.0f)
            continue;
        n.attack = false;
        std::string why;
        if (NavalFor(r, side, n.attackX, n.attackY, &why))
            WarLog(Name(side) + " warship in reach of its target: guns firing");
        else
            Radio(r, side, "Commander, the warship cannot fire: " + why + ".");
    }
}
