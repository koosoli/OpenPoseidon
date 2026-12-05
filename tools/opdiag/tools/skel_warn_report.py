"""skel_warn_report.py (Claude, 26 Nov 2026; Dec: "a inhuman / unrealistic twist detector"): the live skeleton's
skel_warn events of an mwDiag run (diag_skeleton_live on, --diag), counted by unit, bone and kind, with the moves they
happened in and the worst angle - "twist" a bone over 100 deg about its length against its parent, "fold" a limb bent
back over 165 deg, "snap" a joint turning over 75 deg against its parent between two frames, "detach" the mesh seam at
a joint opened (cm; a hand coming off the wrist), "scale" a bone's matrix grown/shrunk over 10% (percent).

    python skel_warn_report.py <events.jsonl> [...]
"""
import collections
import json
import sys


def report(path):
    rows = collections.defaultdict(lambda: {"n": 0, "worst": 0.0, "moves": collections.Counter(), "first": None})
    for line in open(path, encoding="utf-8"):
        try:
            e = json.loads(line)
        except ValueError:
            continue
        if e.get("ev") != "skel_warn":
            continue
        u = e.get("unit") or {}
        key = (u.get("cls", "?"), e.get("bone", "?"), e.get("kind", "?"))
        r = rows[key]
        r["n"] += 1
        r["worst"] = max(r["worst"], abs(float(e.get("deg", 0))))
        r["moves"][e.get("move", "")] += 1
        if r["first"] is None:
            r["first"] = e.get("t")
    print("==", path, "- skel_warn: %d kinds, %d events" % (len(rows), sum(r["n"] for r in rows.values())))
    for (cls, bone, kind), r in sorted(rows.items(), key=lambda x: -x[1]["n"]):
        moves = ", ".join("%s x%d" % (m, k) for m, k in r["moves"].most_common(4))
        unit = {"detach": "cm", "scale": "%"}.get(kind, "deg")
        print("   %-16s %-18s %-6s x%-3d worst %5.0f %-3s  first %.1f s  in %s" % (
            cls, bone, kind, r["n"], r["worst"], unit, r["first"] or 0, moves))


if __name__ == "__main__":
    for p in sys.argv[1:]:
        report(p)
