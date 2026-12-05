"""motion_report.py (Claude, 27 Nov 2026; Dec bug 1: "AI soldiers on screen are jerking, like low-ping lag on a
server"): read a run's "motion" events (diag_motion: each watched unit's drawn place every frame) and measure how
smoothly each unit moves on screen: per frame the distance it moved over the frame's time (its drawn speed), how many
frames it stood still while moving overall (stalls), how many it jumped (more than 2.5x its median step), and the
spread of the drawn speed - a smooth runner has steps in step with the frame times.
    python motion_report.py <events.jsonl> [from_s to_s]
"""
import collections
import json
import math
import statistics
import sys


def main():
    t0 = float(sys.argv[2]) if len(sys.argv) > 2 else 0
    t1 = float(sys.argv[3]) if len(sys.argv) > 3 else 1e9
    tracks = collections.defaultdict(list)
    for l in open(sys.argv[1]):
        j = json.loads(l)
        if j["ev"] == "motion" and t0 <= j["t"] <= t1:
            tracks[j["name"]].append((j["rt"], j["x"], j["z"], j.get("lod", 0)))
    print("unit                         frames  speed m/s  stalls  jumps  speed-spread  worst-step/median")
    for name, tr in sorted(tracks.items()):
        steps = []
        for i, ((ta, xa, za, _), (tb, xb, zb, _)) in enumerate(zip(tr, tr[1:])):
            dt = tb - ta
            if dt <= 0:
                continue
            # (only while he is running: his average speed over the half second around this frame above 1.5 m/s -
            # standing before the order and after arriving are not stalls)
            j0, j1 = i, i + 1
            while j0 > 0 and tr[i][0] - tr[j0][0] < 0.25:
                j0 -= 1
            while j1 < len(tr) - 1 and tr[j1][0] - tr[i][0] < 0.25:
                j1 += 1
            span = tr[j1][0] - tr[j0][0]
            if span <= 0 or math.hypot(tr[j1][1] - tr[j0][1], tr[j1][2] - tr[j0][2]) / span < 1.5:
                continue
            steps.append((math.hypot(xb - xa, zb - za), dt))
        if len(steps) < 10:
            continue
        moving = [d for d, _ in steps]
        med = statistics.median(moving) or 1e-9
        speeds = [d / dt for d, dt in steps]
        mean_speed = statistics.mean(speeds)
        stalls = sum(1 for d in moving if d < med * 0.1) if mean_speed > 0.5 else 0
        jumps = sum(1 for d in moving if d > med * 2.5)
        spread = statistics.pstdev(speeds) / mean_speed if mean_speed > 0.05 else 0
        print("%-28s %6d  %9.2f  %6d  %5d  %12.2f  %8.1f" % (name[:28], len(tr), mean_speed, stalls, jumps, spread,
                                                         max(moving) / med))


if __name__ == "__main__":
    main()
