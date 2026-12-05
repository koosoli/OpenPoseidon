#!/bin/bash
# Serialise every use of the ONE game folder: launching the game, and deploying into it.
#
# Why this exists. the development guidelines rule 0d already says one session owns the game folder at a
# time, but nothing enforced it, and on 2026-09-07 three agents worked in this worktree at
# once. The damage was not theoretical:
#
#   * two of them deployed over a third mid-campaign (stamps at 10:12 and 10:20), so half
#     its captures came from a different binary than the other half;
#   * concurrent game instances starved each other -- one measurement run rendered 88-224
#     frames by t=9 s against 1117 on a quiet run, which moved a "must not change" control
#     box from 0.43 to 3.9 and made two arms of the same A/B incomparable;
#   * a deploy could not restamp DEPLOYED-FROM.txt because another instance held
#     wgpu_renderer.dll open, so the stamp lied about what was installed.
#
# None of that announces itself. A contended capture looks exactly like a real regression.
#
# TWO SLOTS (owner, 2026-11-07: "two instances of the game can run at the same time as long as
# no performance measurements are done"):
#   LOCK_KIND=exclusive (the DEFAULT) takes BOTH slots: every timing / performance run, every
#     deploy, anything whose numbers or files another instance could disturb. Same as before.
#   LOCK_KIND=shared takes ONE free slot: look captures, functional tests (AI, gameplay),
#     builds and cargo runs. Two shared holders may run side by side; an exclusive holder
#     waits until both slots are free and then has the machine to itself.
# Slot 0 is the historical lock path, so an older copy of this script (which only knows slot 0)
# still excludes itself from exclusive holders. Exclusive takes slot 0 first and keeps it while
# it waits for slot 1, so no new shared holder can start in the meantime; no deadlock.
#
# Usage:
#   scripts/with-game-lock.sh <command...>
#   LOCK_OWNER="smoke A/B" scripts/with-game-lock.sh bash run-capture.sh
#   LOCK_KIND=shared LOCK_OWNER="look capture" scripts/with-game-lock.sh bash shots.sh
#
# Wraps ANY command: a capture batch, Deploy.ps1, a build+deploy script. Waits for the
# lock, runs the command, always releases (including on Ctrl+C or a crash, via trap).

# The whole body is one function, called on the last line: bash parses it completely before
# running, so editing this file while other instances wait cannot make them run half old,
# half new lines (bash reads a plain script incrementally, by byte offset).
game_lock_main() {
set -u

LOCK0="${POSEIDON_GAME_LOCK:-/tmp/poseidon-gamefolder.lock}"
LOCK1="${LOCK0}.slot1"
KIND="${LOCK_KIND:-exclusive}"
case "$KIND" in exclusive|shared) ;; *) echo "game-lock: LOCK_KIND must be exclusive or shared, not '$KIND'" >&2; exit 2 ;; esac
# A capture campaign can legitimately hold this for a while; anything past this is a
# crashed holder. See the "stale locks survive a crash" lesson -- a lock directory left by
# a killed process makes every other agent wait for ever, and the symptom is silence.
STALE_SECONDS="${POSEIDON_GAME_LOCK_STALE:-1800}"
WAIT_NOTICE=60

held=()
release() { for l in "${held[@]}"; do rm -rf "$l" 2>/dev/null; done; }
trap release EXIT INT TERM

# break a slot left by a crashed holder; true when the slot is (now) free to try
clear_stale() {
    local lock="$1"
    [ -d "$lock" ] || return 0
    local age=$(( $(date +%s) - $(stat -c %Y "$lock" 2>/dev/null || date +%s) ))
    if [ "$age" -gt "$STALE_SECONDS" ]; then
        echo "game-lock: breaking a stale lock held ${age}s by: $(cat "$lock/owner" 2>/dev/null || echo unknown)" >&2
        rm -rf "$lock" 2>/dev/null
    fi
}

take() {
    local lock="$1"
    clear_stale "$lock"
    if mkdir "$lock" 2>/dev/null; then
        printf '%s pid=%s %s %s\n' "${LOCK_OWNER:-unnamed}" "$$" "$KIND" "$(date -Is)" > "$lock/owner"; echo "queued ${QUEUED_AT:-?}" >> "$lock/owner"
        held+=("$lock")
        return 0
    fi
    return 1
}

start=$(date +%s)
notified=0
notice() {
    local waited=$(( $(date +%s) - start ))
    if [ "$notified" = "0" ] && [ "$waited" -ge "$WAIT_NOTICE" ]; then
        notified=1
        echo "game-lock ($KIND): waiting ${waited}s for: $(cat "$LOCK0/owner" 2>/dev/null) $(cat "$LOCK1/owner" 2>/dev/null)" >&2
    fi
}

# FIRST COME, FIRST SERVED. Every waiter files a ticket named <arrival time>-<pid>-<kind> in the
# queue directory and refreshes it while it waits (a ticket not refreshed for 60 s belongs to a
# dead waiter and is dropped). A waiter may only take a slot when no OLDER ticket would be
# overtaken: an exclusive waiter goes when it is the oldest ticket of all; a shared waiter goes
# when no older EXCLUSIVE ticket waits (older shared tickets can run beside it). Without this,
# back-to-back exclusive holders starved a shared build for over an hour (2026-11-07).
QUEUE="${LOCK0}.queue"
mkdir -p "$QUEUE" 2>/dev/null
QUEUED_AT=$(date +%H:%M:%S)
# LOCK_PRIORITY=1 (main session only, for the owner's build/deploy): a ticket name starting with "0" sorts
# before every timestamp ticket, so it is served next once the current holders finish.
TICKET="$QUEUE/${LOCK_PRIORITY:+0}$(date +%s%N)-$$-$KIND"
touch "$TICKET"
trap 'rm -f "$TICKET"; release' EXIT INT TERM

my_turn() {
    local f age name
    for f in "$QUEUE"/*; do
        [ -e "$f" ] || continue
        [ "$f" = "$TICKET" ] && continue
        age=$(( $(date +%s) - $(stat -c %Y "$f" 2>/dev/null || echo 0) ))
        if [ "$age" -ge 60 ]; then rm -f "$f" 2>/dev/null; continue; fi
        name=$(basename "$f")
        # only tickets older than mine can stand in my way
        [[ "$name" < "$(basename "$TICKET")" ]] || continue
        # Strict FIFO for every kind (2026-11-07): letting a shared waiter pass older SHARED waiters made
        # them race for each freed slot every 5 s, and a build queued at 14:57 was still waiting at 15:35
        # while holders that queued at 15:06/15:08 took the slots. With two slots the second-oldest still
        # starts as soon as the oldest has taken its slot (its ticket is gone then).
        if true; then
            return 1
        fi
    done
    return 0
}

if [ "$KIND" = "exclusive" ]; then
    until my_turn && take "$LOCK0"; do notice; touch "$TICKET"; sleep 5; done
    until take "$LOCK1"; do notice; touch "$TICKET"; sleep 5; done
else
    # shared: either free slot; slot 1 first, so slot 0 (the one exclusive holders queue on)
    # is the last to be taken
    until my_turn && { take "$LOCK1" || take "$LOCK0"; }; do notice; touch "$TICKET"; sleep 5; done
fi
rm -f "$TICKET"

# The lock says nobody ELSE holding it will start a game. It cannot say nobody bypassed it
# -- the owner playing the game themselves, or an agent that has not been told about this
# script. Refuse rather than measure against a contended machine. A shared holder allows the
# one instance the other slot's holder may legitimately be running.
# (POSEIDON_GAME_LOCK_TEST_RUNNING overrides the process count: only for testing this script)
if [ -n "${POSEIDON_GAME_LOCK_TEST_RUNNING:-}" ]; then
    running="$POSEIDON_GAME_LOCK_TEST_RUNNING"
else
    running=$(powershell -NoProfile -Command "(Get-Process OpenPoseidon -ErrorAction SilentlyContinue | Measure-Object).Count" 2>/dev/null | tr -d '\r')
fi
running=${running:-0}
allowed=0
if [ "$KIND" = "shared" ]; then
    for other in "$LOCK0" "$LOCK1"; do
        mine=0
        for l in "${held[@]}"; do [ "$l" = "$other" ] && mine=1; done
        [ "$mine" = "0" ] && [ -d "$other" ] && allowed=$((allowed + 1))
    done
fi
if [ "$running" -gt "$allowed" ]; then
    echo "game-lock: REFUSED, $running OpenPoseidon instance(s) running, $allowed accounted for by the other slot" >&2
    exit 4
fi

# HEARTBEAT (2026-11-15). The stale test reads the slot's mtime, and nothing used to refresh it, so
# a legitimate hold longer than STALE_SECONDS was "broken" by the next waiter, which then ran a
# second game beside a timing campaign (GROVE-PERF M0, 2026-11-14: four owner-resolution runs
# invalid). Touch every held slot each 60 s while the command runs; only a dead holder goes stale.
(
    while sleep 60; do
        kill -0 $$ 2>/dev/null || exit 0
        for l in "${held[@]}"; do [ -d "$l" ] && touch "$l" 2>/dev/null; done
    done
) &
heartbeat=$!
trap 'kill $heartbeat 2>/dev/null; rm -f "$TICKET"; release' EXIT INT TERM

"$@"
    rc=$?
    kill $heartbeat 2>/dev/null
    return $rc
}
game_lock_main "$@"
exit $?
