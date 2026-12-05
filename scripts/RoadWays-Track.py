"""ROAD-WAYS: distance of an AI vehicle's track to the generated ways' centrelines.

Reads the frames Capture-RoadWays.ps1 kept (named NNN_p_<t>_<x>_<z>.png by
dev-missions/road-ways.eden/roadways.sqs) and the sidecar, and prints per sample the
nearest way and the distance to its centreline, plus a summary.

    python scripts/RoadWays-Track.py build/road-ways/drive dev-missions/road-ways.eden/eden.ways
"""
import math
import pathlib
import re
import sys


def read_ways(path):
    nodes, ways = {}, []
    for line in pathlib.Path(path).read_text(encoding="utf-8").splitlines():
        line = line.split("#", 1)[0].split()
        if not line:
            continue
        if line[0] == "node":
            nodes[int(line[1])] = (float(line[2]), float(line[3]))
        elif line[0] == "way":
            ways.append((int(line[1]), float(line[2]), [int(n) for n in line[4:]]))
    return [(wid, width, [nodes[n] for n in ids]) for wid, width, ids in ways]


def seg_dist(p, a, b):
    dx, dz = b[0] - a[0], b[1] - a[1]
    l2 = dx * dx + dz * dz
    t = 0.0 if l2 == 0 else max(0.0, min(1.0, ((p[0] - a[0]) * dx + (p[1] - a[1]) * dz) / l2))
    return math.hypot(p[0] - a[0] - t * dx, p[1] - a[1] - t * dz)


def main():
    frames, ways = pathlib.Path(sys.argv[1]), read_ways(sys.argv[2])
    pat = re.compile(r"_p_(\d+)_(-?[\d.]+)_(-?[\d.]+)\.png$")
    samples = sorted((int(m.group(1)), float(m.group(2)), float(m.group(3)))
                     for f in frames.rglob("*.png") if (m := pat.search(f.name)))
    on, moving, last = 0, 0, None
    for t, x, z in samples:
        best = min(((seg_dist((x, z), a, b), wid, width) for wid, width, pts in ways
                    for a, b in zip(pts, pts[1:])), default=(float("inf"), None, 0))
        moved = last is not None and math.hypot(x - last[0], z - last[1]) > 1.0
        inside = best[0] <= best[2] * 0.5
        on += inside
        moving += moved
        print(f"t={t:3d}s  x={x:8.1f} z={z:8.1f}  way {best[1]}  {best[0]:5.1f} m from centre"
              f"{'  ON ROAD' if inside else ''}{'' if moved or last is None else '  (stationary)'}")
        last = (x, z)
    print(f"{len(samples)} samples, {on} on the way surface, {moving} moving")


if __name__ == "__main__":
    main()
