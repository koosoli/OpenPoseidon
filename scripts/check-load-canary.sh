#!/bin/bash
# The load canary under ONE exclusive game-lock hold (scripts/Check-LoadCanary.ps1 has the why).
#   bash scripts/check-load-canary.sh                         # dist\x64-win-rwdi pair vs the baseline
#   bash scripts/check-load-canary.sh -Exe 'D:\path\OpenPoseidon.exe' -ExtraEnv WGR_CLUSTER_LOD=1
# Exit code: 0 PASS, 1 WARN, 2 FAIL (4 = the lock refused: a game is running).
# Deploy.ps1 runs the same script itself; it already holds the lock, so do not wrap Deploy in this.
here="$(cd "$(dirname "$0")" && pwd)"
export LOCK_KIND=exclusive
export LOCK_OWNER="${LOCK_OWNER:-load canary}"
exec bash "$here/with-game-lock.sh" powershell -NoProfile -ExecutionPolicy Bypass \
    -File "$(cygpath -w "$here/Check-LoadCanary.ps1")" "$@"
