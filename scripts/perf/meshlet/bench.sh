#!/bin/bash
# MESHLET stage 2 bench: one run = one arm x one pose x one repeat. Run under scripts/with-game-lock.sh.
# usage: bench.sh <tag> <model> <grid|none> <X Z Y az el> [extra env assignments...]
set -u
WT="$(cd "$(dirname "$0")/../../.." && pwd)"
GAME="D:/SteamLibrary/steamapps/common/ARMA Cold War Assault"
OUT="${BENCH_OUT:-$TEMP/ml/runs}"
tag=$1; model=$2; grid=$3; X=$4; Z=$5; Y=$6; AZ=$7; EL=$8; shift 8
mkdir -p "$OUT/$tag"
d="$(cygpath -w "$OUT/$tag")"
if tasklist | grep -qi "OpenPoseidon.exe"; then echo "OpenPoseidon.exe already running (owner playing?) -- refusing"; exit 3; fi
cd "$GAME"
env POSEIDON_NO_LLM=1 POSEIDON_LOCKSTEP_HZ=30 POSEIDON_VSYNC=0 WGR_LOD_GOVERNOR_RANGE="${GOV:-1}" WGR_VRAM_REPORT=1 \
    POSEIDON_TEST_MODEL_GRID="$grid" "$@" \
    "$WT/dist/x64-win-rwdi/OpenPoseidon.exe" --display-mode windowed --width 1280 --height 720 --dev \
    --test-mission "$(cygpath -w "$WT/tests/perf/missions/perf_field.eden")" \
    --addon-root "$(cygpath -w "$TEMP/ml/addons")" --test-model "$model" \
    --test-world-freefly "$X" "$Z" "$Y" "$AZ" "$EL" \
    --auto-screenshot "${SHOT_AT:-45s}:$d\\shot.png" --capture-metrics "$d\\metrics.json" \
    --log-file "$d\\game.log" > "$OUT/$tag/out.txt" 2> "$OUT/$tag/err.txt"
echo "$tag exit $?"
