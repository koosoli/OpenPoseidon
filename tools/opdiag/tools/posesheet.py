"""posesheet.py (Claude, mwDiag9, job 163): writes a mw-test-steps.ps1 step list that poses units in moves at fixed
times and photographs each pose from several sides with diag_camera (debug exe only).

  python posesheet.py --out steps.json --start 2 \
      --pose s0:CoFSw_Idle:0 --pose s0:CoFSw_Hurt:0.15,0.5 --views front,rear,left,right,top,corner

Each --pose is unit:move:time[,time...] (time 0..1 of the clip). Shots are named <unit>_<move>_<time%>_<view>.png in
.mw\\shots-<label>\; tools\\viewsheet.py turns them into one contact sheet per unit and move (rows = times, columns =
views). The world is paused by diag_pose, so the steps after the first one use "after" (real seconds); the last steps
give the camera back and resume the clock.
"""
import argparse, json

ap = argparse.ArgumentParser()
ap.add_argument("--out", required=True)
ap.add_argument("--start", type=float, default=2.0, help="mission time of the first step")
ap.add_argument("--pose", action="append", required=True, help="unit:move:t1,t2,...")
ap.add_argument("--views", default="front,rear,left,right,top,corner")
ap.add_argument("--dist", type=float, default=0, help="camera distance (0 = fit the model)")
ap.add_argument("--settle", type=float, default=0.35, help="real seconds after a camera move before the shot")
ap.add_argument("--overlay", action="store_true", help="keep the --diag-draw labels / lines and the x-ray wireframes")
a = ap.parse_args()

steps = []
units = []
for p in a.pose:
    u = p.split(":")[0]
    if u not in units:
        units.append(u)
first = True
if not a.overlay:
    # clean pictures: no labels / lines, x-ray objects hidden instead of drawn as wireframes
    steps.append({"t": a.start - 0.2, "cmd": {"cmd": "diag_draw", "on": False}})
    steps.append({"t": a.start - 0.1, "cmd": {"cmd": "diag_xray", "auto": True, "mode": "hide"}})
for u in units:
    steps.append({"t": a.start, "cmd": {"cmd": "diag_watch", "unit": u, "on": True}} if first else
                 {"after": 0.1, "cmd": {"cmd": "diag_watch", "unit": u, "on": True}})
    first = False
for p in a.pose:
    unit, move, times = p.split(":")
    for t in [float(x) for x in times.split(",")]:
        steps.append({"after": 0.2, "cmd": {"cmd": "diag_pose", "unit": unit, "move": move, "time": t, "pause": True}})
        for v in a.views.split(","):
            cam = {"cmd": "diag_camera", "unit": unit, "view": v, "follow": False}
            if a.dist > 0:
                cam["dist"] = a.dist
            steps.append({"after": 0.15, "cmd": cam})
            steps.append({"after": a.settle, "shot": "%s_%s_%03d_%s" % (unit, move, round(t * 100), v)})
steps.append({"after": 0.2, "cmd": {"cmd": "diag_camera", "off": True}})
steps.append({"after": 0.2, "cmd": {"cmd": "diag_resume"}})
if not a.overlay:
    steps.append({"after": 0.1, "cmd": {"cmd": "diag_draw", "on": True}})
json.dump(steps, open(a.out, "w"), indent=1)
print("%d steps, %d shots" % (len(steps), sum(1 for s in steps if "shot" in s)))
