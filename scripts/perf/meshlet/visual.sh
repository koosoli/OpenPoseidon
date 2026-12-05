#!/bin/bash
SP="$(dirname "$0")"; WT="$(cd "$SP/../../.." && pwd)"
export BENCH_OUT="$TEMP/ml/visual" SHOT_AT=40s
for d in 120 350 800 1600; do for arm in full auto; do
  x=$((4000 - d))
  LOCK_OWNER="meshlet visual $arm $d" bash "$WT/scripts/with-game-lock.sh" bash "$SP/bench.sh" "$arm-$d" "op_meshlet_bench\nj_$arm.p3d" "4000,3000,1,1,0,0,0,500" $x 3000 512 90 0
done; done
echo VISUAL DONE
