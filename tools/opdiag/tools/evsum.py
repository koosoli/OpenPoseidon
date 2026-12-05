"""evsum.py (Claude, mwDiag9, job 163): one-screen summary of a debug run's events.jsonl.
  python evsum.py <events.jsonl> [--unit s0] [--last 12]
Prints: the boot line, script errors, per unit (deaths / kills, damage taken by attacker, "dmg" paths and reasons,
bullet zones, melee hits and misses by reason, melee_stuck, stagger counts, moves), perf, and the last events of a unit.
"""
import argparse, json, collections

ap = argparse.ArgumentParser()
ap.add_argument("events")
ap.add_argument("--unit", action="append", default=[])
ap.add_argument("--last", type=int, default=12)
a = ap.parse_args()
ev = []
for line in open(a.events, encoding="utf-8", errors="replace"):
    line = line.strip()
    if line:
        try:
            ev.append(json.loads(line))
        except ValueError:
            pass
nm = lambda o: (o or {}).get("name") or "?"
C = collections.Counter(e["ev"] for e in ev)
print("events %d: %s" % (len(ev), ", ".join("%s %d" % kv for kv in C.most_common(14))))
for e in ev:
    if e["ev"] == "boot":
        print("boot:", {k: v for k, v in e.items() if k not in ("rt", "f")})
scr = [e for e in ev if e["ev"] == "script"]
if scr:
    print("script errors: %d, first: %s" % (len(scr), json.dumps(scr[0])[:240]))
U = collections.defaultdict(lambda: collections.defaultdict(collections.Counter))
for e in ev:
    k = e["ev"]
    if k == "death":
        U[nm(e["unit"])]["death"]["by " + nm(e.get("killer"))] += 1
        U[nm(e.get("killer"))]["kills"][nm(e["unit"])] += 1
    elif k == "hit":
        U[nm(e.get("target"))]["damage by"][nm(e.get("by"))] += round(float(e.get("delta") or 0), 3)
    elif k == "dmg":
        U[nm(e["unit"])]["dmg"]["%s/%s" % (e.get("path"), e.get("why"))] += 1
    elif k == "hitzone":
        U[nm(e["unit"])]["zones"]["%s x%s" % (e.get("zone"), e.get("mult"))] += 1
    elif k == "melee_hit":
        U[nm(e.get("by"))]["melee hits"][nm(e.get("target"))] += 1
    elif k == "melee_miss":
        U[nm(e.get("by"))]["melee misses"][e.get("why")] += 1
    elif k == "melee_stuck":
        U[nm(e.get("by"))]["MELEE STUCK"]["%s %s" % (nm(e.get("target")), e.get("why"))] = e.get("misses")
    elif k == "stagger":
        U[nm(e["unit"])]["stagger"][e.get("what")] += 1
    elif k == "move":
        U[nm(e["unit"])]["moves"][e.get("to")] += 1
    elif k == "sndev":
        U[nm(e["unit"])]["sound events"][e.get("name")] += 1
for u in sorted(U):
    print("== %s" % u)
    for sec, c in U[u].items():
        print("   %-13s %s" % (sec, ", ".join("%s %s" % (k, v) for k, v in c.most_common(10))))
perf = [e for e in ev if e["ev"] == "perf"]
if perf:
    fps = [p.get("fps", 0) for p in perf]
    print("perf: %d s, fps avg %.0f min %.0f" % (len(fps), sum(fps) / len(fps), min(fps)))
for u in a.unit:
    mine = [e for e in ev if u in (nm(e.get("unit")), nm(e.get("by")), nm(e.get("target")))]
    print("== last %d events of %s" % (a.last, u))
    for e in mine[-a.last:]:
        print("  ", json.dumps({k: v for k, v in e.items() if k not in ("rt", "f")})[:220])
