"""Parse Run-MPCompare.ps1 runs: per pose the median/p95 GPU frame (WGR_GPU_TRACE_REGIONS totals on stderr) and the
tree census (main-view instances and triangles), then a table per arm (median over reps).

    py -3 mp_parse.py <out-dir> [--md table.md]

A screenshot stalls the frame (~170 ms gap in the trace clock); shot k is the k-th such gap from the end
(n poses -> the last n gaps). Pose k's window: [shot_{k-1} + SETTLE, shot_k - 300 ms]; pose 0: 10 s before shot 0.
"""
import json
import re
import statistics
import sys
from pathlib import Path

SETTLE = 6000.0


def pct(v, p):
    v = sorted(v)
    return v[min(len(v) - 1, max(0, int(round(p / 100.0 * (len(v) - 1)))))] if v else None


def parse_run(d):
    arm = dict(re.findall(r"^(\w+) (.*)$", (d / "arm.txt").read_text(), re.M))
    names = arm["gap"].split("poses ")[1].split(",")
    frames, census = [], []
    tre = re.compile(r"GPU_TRACE t=(\S+) total=(\S+)")
    for line in open(d / "err.txt", encoding="utf-8", errors="replace"):
        m = tre.match(line)
        if m:
            frames.append((float(m.group(1)), float(m.group(2))))
        elif "[tree-census]" in line and frames:
            c = {}
            for key, a, b in re.findall(r"(main|colour|shadow) inst=([\d/]+) tris=([\d/]+)", line):
                c[key + "_inst"] = sum(int(x) for x in a.split("/"))
                c[key + "_tris"] = sum(int(x) for x in b.split("/"))
            census.append((frames[-1][0], c))
    if len(frames) < 50:
        return {"error": f"{len(frames)} trace frames", "arm": arm}
    gaps = [frames[i][0] for i in range(1, len(frames)) if frames[i][0] - frames[i - 1][0] > 120.0]
    n = len(names)
    if len(gaps) < n:
        return {"error": f"{len(gaps)} shot gaps for {n} poses", "arm": arm}
    # Screenshots are exactly `gap` seconds apart; slow arms also hitch over 120 ms, so pick the gap sequence that
    # matches that spacing (most matches, then the latest), not simply the last n gaps.
    step = float(arm["gap"].split()[0]) * 1000.0
    best = None
    for g0 in gaps:
        seq = []
        for k in range(n):
            near = [g for g in gaps if abs(g - (g0 + k * step)) < 600.0]
            seq.append(min(near, key=lambda g: abs(g - (g0 + k * step))) if near else None)
        score = (sum(s is not None for s in seq), g0)
        if best is None or score > best[0]:
            best = (score, seq)
    if best[0][0] < n:
        return {"error": f"only {best[0][0]} of {n} shots found at {step:.0f} ms spacing", "arm": arm}
    shots = best[1]
    out = {"arm": arm, "poses": {}}
    for k, name in enumerate(names):
        lo = shots[k - 1] + SETTLE if k else shots[0] - 10000.0
        hi = shots[k] - 300.0
        v = [t for (ts, t) in frames if lo <= ts <= hi]
        cs = [c for (ts, c) in census if lo <= ts <= hi]
        out["poses"][name] = {"n": len(v), "gpu_med": statistics.median(v) if v else None, "gpu_p95": pct(v, 95),
                              "census": cs[-1] if cs else {}}
    return out


def main():
    root = Path(sys.argv[1])
    runs = {}
    for d in sorted(root.glob("*_r*")):
        if not (d / "arm.txt").exists():
            continue
        r = parse_run(d)
        (d / "parsed.json").write_text(json.dumps(r, indent=1))
        arm = d.name.rsplit("_r", 1)[0]
        runs.setdefault(arm, []).append(r)
    rows, poses = {}, []
    for arm, rs in runs.items():
        for r in rs:
            if "error" in r:
                print(arm, "ERROR", r["error"])
                continue
            for p, v in r["poses"].items():
                if p not in poses:
                    poses.append(p)
                rows.setdefault(arm, {}).setdefault(p, []).append(v)
    lines = ["| arm | reps | " + " | ".join(poses) + " |", "|---|---|" + "---|" * len(poses)]
    for arm, ps in rows.items():
        cells = []
        for p in poses:
            vs = ps.get(p, [])
            meds = [v["gpu_med"] for v in vs if v["gpu_med"] is not None]
            tri = [v["census"].get("main_tris") for v in vs if v["census"].get("main_tris") is not None]
            cells.append((f"{statistics.median(meds):.2f}" if meds else "-")
                         + (f" ({'/'.join(f'{m:.1f}' for m in meds)})" if len(meds) > 1 else "")
                         + (f" [{statistics.median(tri) / 1e6:.1f} M tris]" if tri else ""))
        lines.append(f"| {arm} | {len(next(iter(ps.values())))} | " + " | ".join(cells) + " |")
    txt = "\n".join(lines)
    print(txt)
    if "--md" in sys.argv:
        Path(sys.argv[sys.argv.index("--md") + 1]).write_text(txt + "\n")


if __name__ == "__main__":
    main()
