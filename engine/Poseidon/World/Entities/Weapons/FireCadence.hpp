// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

namespace Poseidon::FireCadence
{

/// A full-auto weapon's rate of fire must not depend on the frame rate.
///
/// The reload countdown (`Magazine::_reload`) runs down in every fixed simulation step, and the
/// player's trigger is read once per frame after those steps. The original countdown stopped at
/// zero and each shot set it straight back to the weapon's `reloadTime`, throwing away the time the
/// round had already been due. A shot interval therefore rounded UP to a whole number of frames: a
/// 0.1 s weapon (600 rpm) fired at 450 rpm at 15 fps, and nothing fired faster than one round per frame.
///
/// Now the countdown runs on below zero (to at most `MaxCatchUpSeconds`), and `ReloadAfterShot`
/// subtracts that overshoot from the next interval, so held fire averages exactly `interval`. A
/// countdown still below zero after a shot means a second round fell due in the same frame; the
/// player's trigger then fires it too (up to `MaxShotsPerFrame`).

/// The longest a weapon may owe rounds for. A hitch longer than this does not become a burst.
inline constexpr float MaxCatchUpSeconds = 0.1f;

/// Rounds one trigger frame may fire when the frame is longer than the shot interval.
inline constexpr int MaxShotsPerFrame = 8;

/// The countdown to set after a shot.
///
/// `interval`: this shot's interval (the mode's `reloadTime`, scaled for AI skill between bursts).
/// `remaining`: the countdown at the moment of the shot; at or below zero when loaded, and how far
/// below zero is how long ago the round fell due.
/// `frameSeconds`: the frame the shot is fired in. A round that fell due within it was fired at the
/// first chance, as held fire does, so its lateness is owed. One due for longer sat in the chamber
/// with the trigger released and owes nothing: tapping a trigger never fires faster than holding it.
inline float ReloadAfterShot(float interval, float remaining, float frameSeconds)
{
    float overdue = remaining < 0.0f ? -remaining : 0.0f;
    if (overdue > frameSeconds + 0.002f)
    {
        overdue = 0.0f;
    }
    if (overdue > MaxCatchUpSeconds)
    {
        overdue = MaxCatchUpSeconds;
    }
    return interval - overdue;
}

/// The current frame's simulated time (World::Simulate sets it before anything fires).
inline float& FrameSecondsRef()
{
    static float seconds = 1.0f / 60.0f;
    return seconds;
}
inline void SetFrameSeconds(float seconds) { FrameSecondsRef() = seconds; }
inline float FrameSeconds() { return FrameSecondsRef(); }

} // namespace Poseidon::FireCadence
