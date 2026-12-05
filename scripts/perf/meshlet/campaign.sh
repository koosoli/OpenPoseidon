#!/bin/bash
SP="$(dirname "$0")"; WT="$(cd "$SP/../../.." && pwd)"
GRID="4000,3000,20,20,60,240,0,500"
declare -A POSE=( [over]="4570 2500 650 0 -15" [street]="4570 2850 512 0 -1" [wall]="3930 5010 505 90 0" )
run() { LOCK_OWNER="meshlet stage2 $1" bash "$WT/scripts/with-game-lock.sh" bash "$SP/bench.sh" "$@"; }
for rep in 1 2; do for pose in over street wall; do
  run "C-$pose-$rep" 'op_meshlet_bench\nj_full.p3d' "" ${POSE[$pose]}
  run "F-$pose-$rep" 'op_meshlet_bench\nj_full.p3d' "$GRID" ${POSE[$pose]}
  run "A-$pose-$rep" 'op_meshlet_bench\nj_auto.p3d' "$GRID" ${POSE[$pose]}
done; done
for rep in 1 2; do
  GOV=16 run "F-over-gov16-$rep" 'op_meshlet_bench\nj_full.p3d' "$GRID" ${POSE[over]}
  GOV=16 run "A-over-gov16-$rep" 'op_meshlet_bench\nj_auto.p3d' "$GRID" ${POSE[over]}
done
echo CAMPAIGN DONE
