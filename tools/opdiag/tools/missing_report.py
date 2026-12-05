"""missing_report.py (Claude, 27 Nov 2026): read a run's diag "missing" events (diag_missing: static objects within
40 m well inside the view that were not drawn) and list them by round of the pan test (make_pan_missing_steps.py) and
by model, with why (occluded / not drawn).
    python missing_report.py <events.jsonl> [round starts in seconds, e.g. 4 23.1 43 63.4]
"""
import collections
import json
import sys


def main():
    path = sys.argv[1]
    starts = [float(x) for x in sys.argv[2:]] or [0.0]
    names = "ABCDEFGH"
    rounds = collections.defaultdict(collections.Counter)
    why = collections.Counter()
    for l in open(path):
        j = json.loads(l)
        if j["ev"] != "missing":
            continue
        r = sum(1 for s in starts if j["t"] >= s) - 1
        key = names[max(r, 0)]
        rounds[key][(j["model"].split("\\")[-1], j["why"])] += 1
        why[j["why"]] += 1
    for k in sorted(rounds):
        c = rounds[k]
        print("round %s: %d missing events" % (k, sum(c.values())))
        for (m, w), n in c.most_common(12):
            print("   %4d  %-40s %s" % (n, m, w))
    print("by reason:", dict(why))


if __name__ == "__main__":
    main()
