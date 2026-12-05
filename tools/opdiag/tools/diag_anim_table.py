"""diag_anim_table.py <label> - a table of a test run's diag_anim replies: move, cycle, the speed its step and
cycle give ("feet"), the unit's real speed ("body") and the slip between them; the probe's first word (a monster
brain's state, from triMonster) beside each row.

    python diag_anim_table.py amnb2     (reads <game>/_mw/shots-amnb2/responses.jsonl and probe.txt)

Put {"cmd": {"cmd": "diag_anim", "unit": "st"}} steps in the run every 0.2-0.4 s.  "feet" is the move's NOMINAL
speed: the engine stretches the clip with the body's speed (relSpeedMin..Max), so a body slower than "feet" inside
that range is not a slide.
"""
import json
import os
import re
import sys

GAME = r"G:\CWA-OLI"
# a probe line: <time> "\"<state> ..."  - the first word after the escaped quote
PROBE_LINE = re.compile(r'([\d.]+) .*?\\"(\w+) ')


def main():
    lab = sys.argv[1] if len(sys.argv) > 1 else "amnanim"
    base = os.path.join(GAME, "_mw", "shots-" + lab)
    states = {}
    probe = os.path.join(base, "probe.txt")
    if os.path.exists(probe):
        for line in open(probe, encoding="utf-8", errors="replace"):
            mo = PROBE_LINE.match(line)
            if mo:
                states[float(mo.group(1))] = mo.group(2)

    def near(t):
        return states.get(min(states, key=lambda x: abs(x - t)), "?") if states else "?"

    for line in open(os.path.join(base, "responses.jsonl"), encoding="utf-8"):
        r = json.loads(line)
        a = r.get("resp", {}).get("anim")
        if not a:
            continue
        p = a["primary"]
        feet = (-p["step"][2] / p["cycleSec"]) if p["cycleSec"] else 0.0
        slip = (a["unitSpeed"] / feet - 1.0) * 100.0 if feet > 0.05 else None
        print("t=%5.1f %-11s %-14s cycle %5.2f  feet %5.2f  body %5.2f  %s" % (
            r["t"], near(r["t"]), p["move"], p["cycleSec"], feet, a["unitSpeed"],
            ("slip %+4.0f%%" % slip) if slip is not None else ""))


if __name__ == "__main__":
    main()
