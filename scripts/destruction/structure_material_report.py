#!/usr/bin/env python3
"""BREAK-MAT-1: which material every building texture gets, and which ones are not surely recognised.

Runs the same chain as the engine (engine/Poseidon/World/Effects/StructureMaterial.hpp) as far as it can without
the game: MrDudeX's correction list -> Oli's table -> the name rules -> the model's name -> plastered brick. The
name rules are READ FROM THE C++ HEADER, so the script and the engine cannot drift apart; --check also runs the
shared cases of tests/fixtures/structure-material/name-rule-cases.tsv. Not covered offline: an addon's
opFracture / CfgOpMaterials (config) and the colour guess (texture pixels) -- the engine's STRUCTMAT log lines show
those.

Without game data it classifies every texture of Oli's table. With game data, give it a texture list
(--textures): one texture path per line, optionally followed by a TAB and the model path that uses it, e.g. from
`PoseidonTools model inspect -t --sections` over the placed models, or the `STRUCTMAT` lines of a game log
(--log). The report lists every texture whose class came from a guess (table "low", an object word, the model
name, the default), grouped by the class it got -- the worklist for destruction-materials-mrdudex.json.

Examples:
  python scripts/destruction/structure_material_report.py
  python scripts/destruction/structure_material_report.py --check
  python scripts/destruction/structure_material_report.py --textures textures.txt --out report.md --csv report.csv
  python scripts/destruction/structure_material_report.py --log cwr.log
"""

import argparse
import csv
import json
import re
import sys
from collections import Counter, defaultdict
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
HEADER = ROOT / "engine/Poseidon/World/Effects/StructureMaterial.hpp"
OLI = ROOT / "content/default-packs/visual/destruction-materials.json"
DUDEX = ROOT / "content/default-packs/visual/destruction-materials-mrdudex.json"
CASES = ROOT / "tests/fixtures/structure-material/name-rule-cases.tsv"

CLASS_NAMES = {
    "Concrete": "concrete", "Brick": "brick", "BrickPlastered": "brick_plastered", "Plaster": "plaster",
    "Stone": "stone", "Tile": "tile", "RoofTile": "roof_tile", "Wood": "wood", "Glass": "glass",
    "SheetMetal": "sheet_metal", "Steel": "steel", "ArmorSteel": "armor_steel", "Sandbag": "sandbag",
    "Earth": "earth", "None": "none",
}
ALIASES = {"beton": "concrete", "masonry": "brick_plastered", "rock": "stone", "ceramic": "tile",
           "metal": "sheet_metal", "corrugated": "sheet_metal", "armour_steel": "armor_steel", "armor": "armor_steel",
           "soil": "earth"}
KNOWN = set(CLASS_NAMES.values())
SURE_SOURCES = {"opFracture", "CfgOpMaterials", "mrdudex-texture", "mrdudex-model"}


def class_name(name):
    n = name.lower()
    n = ALIASES.get(n, n)
    return n if n in KNOWN else None


def read_rules():
    rx = re.compile(r'\{"([^"]+)", Class::(\w+), Mode::(\w+), (true|false)\}')
    text = HEADER.read_text(encoding="utf-8")
    start = text.index("inline constexpr NameRule NameRules[]")
    end = text.index("};", start)
    rules = [(w, CLASS_NAMES[c], m.lower(), s == "true") for w, c, m, s in rx.findall(text[start:end])]
    if len(rules) < 100:
        sys.exit(f"only {len(rules)} name rules read from {HEADER}: has the rule format changed?")
    return rules


def key(path):
    k = path.replace("/", "\\").lower().lstrip("\\")
    k = k.split("#", 1)[0]
    sep, dot = k.rfind("\\"), k.rfind(".")
    if dot > sep:
        k = k[:dot]
    return k


def words(path):
    stem = re.split(r"[\\/]", path)[-1]
    if "." in stem:
        stem = stem[: stem.rfind(".")] or stem
    return re.findall(r"[a-z]+", stem.lower())


def matches(word, rule, mode):
    if mode == "exact":
        return word == rule
    if mode == "prefix":
        return word.startswith(rule)
    return rule in word


def match_name(path, rules, extra):
    ws = words(path)
    for w_rule, cls, mode in extra:
        for w in ws:
            if matches(w, w_rule, mode):
                return cls, True, w_rule
    for w_rule, cls, mode, strong in rules:
        for w in ws:
            if matches(w, w_rule, mode):
                return cls, strong, w_rule
    return None


def load_tables():
    oli = json.loads(OLI.read_text(encoding="utf-8"))
    table, aliases = {}, {key(a): key(b) for a, b in (oli.get("aliases") or {}).items()}
    for e in oli["textures"]:
        table.setdefault(key(e["path"]), e)
    dudex = json.loads(DUDEX.read_text(encoding="utf-8")) if DUDEX.exists() else {}
    tex = {key(k): v for k, v in (dudex.get("textures") or {}).items()}
    models = {key(k): v for k, v in (dudex.get("models") or {}).items()}
    extra = [(r["word"].lower(), class_name(r["class"]), r.get("mode", "prefix")) for r in dudex.get("rules") or []]
    bad = [k for k, v in list(tex.items()) + list(models.items()) if not class_name(v.get("class", ""))]
    bad += [e["path"] for e in oli["textures"] if not class_name(e.get("class", ""))]
    return table, aliases, tex, models, extra, bad


def resolve(texture, model, rules, tables):
    """(class, source, sure, why) -- the engine's Resolve without config and colour."""
    table, aliases, tex, models, extra, _ = tables
    tk, mk = key(texture) if texture else "", key(model) if model else ""
    if tk in tex:
        return class_name(tex[tk]["class"]), "mrdudex-texture", True, tex[tk].get("why", "")
    if mk and mk in models:
        return class_name(models[mk]["class"]), "mrdudex-model", True, models[mk].get("why", "")
    k = aliases.get(tk, tk)
    e = table.get(k)
    if e and not (e["class"] == "none" and e.get("confidence") == "low"):
        conf = e.get("confidence", "high")
        return class_name(e["class"]), "table", conf != "low", f"Oli, confidence {conf}"
    hit = match_name(texture, rules, extra) if texture else None
    if hit:
        return hit[0], "name", hit[1], f'word "{hit[2]}"' + ("" if hit[1] else " (object word)")
    hit = match_name(model, rules, extra) if model else None
    if hit:
        return hit[0], "model", False, f'model word "{hit[2]}"'
    return "brick_plastered", "default", False, "nothing matched"


def check(rules):
    fails = n = 0
    for line in CASES.read_text(encoding="utf-8").splitlines():
        if not line.strip() or line.startswith("#"):
            continue
        cols = line.split("\t")
        texture, expected = cols[0], cols[1]
        hit = match_name(texture, rules, [])
        got = hit[0] if hit else "-"
        n += 1
        if expected == "-":
            ok = hit is None
        elif expected.startswith("!"):
            ok = got != expected[1:]
        else:
            ok = got == expected
        if not ok:
            fails += 1
            print(f"FAIL {texture}: expected {expected}, got {got}")
    print(f"{n} name-rule cases, {fails} failed")
    return fails == 0


def read_list(path):
    items = []
    for line in Path(path).read_text(encoding="utf-8", errors="replace").splitlines():
        line = line.strip()
        if not line or line.startswith("#"):
            continue
        cols = line.split("\t")
        items.append((cols[0].strip(), cols[1].strip() if len(cols) > 1 else ""))
    return items


def read_log(path):
    # STRUCTMAT <texture> -> <class> (<source>[: rule][, unsure]) model <model>
    rx = re.compile(r"STRUCTMAT (\S.*?) -> (\w+) \((.*?)\) model (.*)$")
    items = []
    for line in Path(path).read_text(encoding="utf-8", errors="replace").splitlines():
        m = rx.search(line)
        if m and m.group(1) != "<no texture>":
            items.append((m.group(1), m.group(4).strip()))
    return items


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--textures", help="texture list: path[TAB model] per line (from the game data)")
    ap.add_argument("--log", help="a game log: its STRUCTMAT lines (texture and model) are classified")
    ap.add_argument("--check", action="store_true", help="run the shared name-rule cases and stop")
    ap.add_argument("--out", help="write the report as Markdown here (default: print it)")
    ap.add_argument("--csv", help="also write every texture as CSV here")
    ap.add_argument("--all", action="store_true", help="list every texture in the report, not only the unsure ones")
    args = ap.parse_args()

    rules = read_rules()
    if args.check:
        sys.exit(0 if check(rules) else 1)
    tables = load_tables()
    if tables[5]:
        print(f"unknown classes in the tables: {tables[5][:10]}", file=sys.stderr)

    if args.textures:
        items, origin = read_list(args.textures), f"texture list {args.textures}"
    elif args.log:
        items, origin = read_log(args.log), f"STRUCTMAT lines of {args.log}"
    else:
        items, origin = [(e["path"], "") for e in json.loads(OLI.read_text(encoding="utf-8"))["textures"]], \
            "every texture of Oli's destruction-materials.json"
    seen, rows = set(), []
    for texture, model in items:
        k = (key(texture), key(model) if model else "")
        if k in seen:
            continue
        seen.add(k)
        cls, source, sure, why = resolve(texture, model, rules, tables)
        rows.append({"texture": texture, "model": model, "class": cls, "source": source, "sure": sure, "why": why})

    by_source, by_class = Counter(r["source"] for r in rows), Counter(r["class"] for r in rows)
    unsure = [r for r in rows if not r["sure"]]
    out = [f"# Gebaeudematerial: Bericht (BREAK-MAT-1)", "",
           f"Quelle: {origin}. {len(rows)} Texturen, davon {len(rows) - len(unsure)} sicher und "
           f"**{len(unsure)} nicht sicher erkannt**.", "",
           "Kette wie in der Engine (StructureMaterial.hpp), ohne Addon-Config und ohne Farbanalyse. "
           "Korrekturen gehoeren in `content/default-packs/visual/destruction-materials-mrdudex.json`.", "",
           "| Quelle | Anzahl |", "|---|---|"]
    out += [f"| {s} | {n} |" for s, n in by_source.most_common()]
    out += ["", "| Klasse | Anzahl |", "|---|---|"]
    out += [f"| {c} | {n} |" for c, n in by_class.most_common()]
    groups = defaultdict(list)
    for r in (rows if args.all else unsure):
        groups[r["class"]].append(r)
    out += ["", "## " + ("Alle Texturen" if args.all else "Nicht sicher erkannt (fuer die Korrekturliste)"), ""]
    for cls in sorted(groups, key=lambda c: (-len(groups[c]), c)):
        out += [f"### {cls} ({len(groups[cls])})", "", "| Textur | Modell | Quelle | Grund |", "|---|---|---|---|"]
        for r in sorted(groups[cls], key=lambda r: r["texture"].lower()):
            out.append(f"| `{r['texture']}` | {('`' + r['model'] + '`') if r['model'] else ''} | {r['source']} | {r['why']} |")
        out.append("")
    text = "\n".join(out) + "\n"
    if args.out:
        Path(args.out).write_text(text, encoding="utf-8")
        print(f"{args.out}: {len(rows)} textures, {len(unsure)} unsure")
    else:
        sys.stdout.write(text)
    if args.csv:
        with open(args.csv, "w", newline="", encoding="utf-8") as f:
            w = csv.DictWriter(f, fieldnames=["texture", "model", "class", "source", "sure", "why"])
            w.writeheader()
            w.writerows(rows)


if __name__ == "__main__":
    main()
