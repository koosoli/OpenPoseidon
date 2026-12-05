"""Compile the @OP_FabBuildings archive (Quixel Megascans roof tiles and painted brick, Fab Standard License;
the development guidelines rule 1g). OFP-BUILDINGS-V2, variant A.

    python build_fab_buildings.py --tools <PoseidonTools.exe> --converted <converted-buildings> --out content/fab-packs/fab-buildings

1. bake_object_set.py bakes the object-upgrades.json entries of pack "fab-buildings" (motif remaps onto the retail
   layout, bake_building_motif.py) from the converted sets (convert_fab_buildings.py) into a scratch folder OUTSIDE the
   repository, deleted afterwards (the intermediate PNGs are never committed, EULA 4(c));
2. encodes them DXT1 (co) / DXT5 (nohq, R = parallax height) and writes materials-extra.json (PACK-MATERIAL-EXTRAS:
   merged over @OP_VisualUpgrade's materials.json, the same `source` key wins), prefix op_fab_buildings;
3. packs AddOns/op_fab_buildings.pbo. PoseidonTools refuses to unpack it (prefix op_fab_*).

Not in the default pack list: mount it with --mod "assets\\Mods\\@OP_FabBuildings". Each entry also has its own
switch: WGR_TEX_UPGRADE_BUILDINGS_FAB=0 keeps the retail texture even when the pack is mounted.
"""

import argparse
import json
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

P = "op_fab_buildings\\"
HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--tools", type=Path, required=True)
    ap.add_argument("--converted", type=Path, required=True)
    ap.add_argument("--out", type=Path, required=True)
    ap.add_argument("--retail-dirt", type=Path, default=None,
                    help="LOCAL ONLY: dir with the decoded retail tasky_p.png / 2_sloup_cihl_n.png; overlays the retail's own "
                         "dirt. The result is Bohemia-derived (APL-SA) and mixed with Fab content: never commit or ship it")
    a = ap.parse_args()
    if a.retail_dirt and a.out.resolve().is_relative_to(ROOT.resolve()):
        raise SystemExit("--retail-dirt output must be written outside the repository")
    spec = ROOT / "content/default-packs/visual/object-upgrades.json"
    sets = [e for e in json.loads(spec.read_text(encoding="utf-8"))["sets"] if e.get("pack") == "fab-buildings"]
    # A JSON "data\tasky_p.pac" is a TAB, not a backslash: the entry then never matches and binds silently to nothing.
    for e in sets:
        if any(ord(c) < 32 for c in e["retail"]):
            raise SystemExit(f"object-upgrades.json: control character in retail path {e['retail']!r} (escape the backslash)")
    work = Path(tempfile.mkdtemp(prefix="op_fab_buildings_"))
    # WALL-ANTITILE: an entry with "antitile" also ships its plain tiled bake (at "tiledOut", default half size) as a
    # fallback entry FIRST; the anti-tiled entry follows under WGR_WALL_ANTITILE as well (a later entry of the same
    # source wins in materials-extra.json; =0 drops it, so the tiled one binds)
    full = json.loads(spec.read_text(encoding="utf-8"))
    expanded, order = [], []
    for e in full["sets"]:
        if e.get("pack") == "fab-buildings" and e.get("antitile"):
            t = {k: v for k, v in e.items() if k not in ("antitile", "tiledOut")}
            t["name"] = e["name"] + "_tiled"
            t["out"] = e.get("tiledOut", [max(1, int(v) // 2) for v in e["out"]])
            expanded.append(t)
        expanded.append(e)
    full["sets"] = expanded
    sets = [e for e in expanded if e.get("pack") == "fab-buildings"]
    spec_x = work / "object-upgrades.expanded.json"
    spec_x.write_text(json.dumps(full, indent=1), encoding="utf-8")
    try:
        baked = work / "baked"
        subprocess.run([sys.executable, str(HERE / "bake_object_set.py"), "--spec", str(spec_x), "--sets", str(a.converted),
                        "--out", str(baked), "--pack", "fab-buildings"]
                       + (["--retail-dirt", str(a.retail_dirt)] if a.retail_dirt else []), check=True)
        # One archive per entry group ("archive", default "buildings"). Ship ONE: the default pack list mounts the
        # folder by its op_fab_buildings.pbo, and a split op_fab_roofs.pbo was not mounted in a default launch
        # (2026-11-24); every entry stays in "buildings" (roofs at 1024 keep it ~42 MB, under GitHub's 50 MB warning).
        stale = a.out / "AddOns" / "op_fab_roofs.pbo"
        if stale.exists():
            stale.unlink()
        groups = sorted({e.get("archive", "buildings") for e in sets})
        for group in groups:
            prefix = f"op_fab_{group}"
            pre = prefix + "\\"
            stage = work / f"stage_{group}"
            stage.mkdir(parents=True)
            materials = []
            for e in sets:
                if e.get("archive", "buildings") != group:
                    continue
                # "aliasOf": another entry's baked textures for one more retail texture (the 90-degree and darker
                # roof variants), no second bake; it must live in the same archive
                tex = e.get("aliasOf", e["name"])
                src_e = next((x for x in sets if x["name"] == tex), e)
                if "aliasOf" not in e:
                    # arh (bake_object_set.py): AO / roughness / height for the OFP-MATERIALS specular lane, bound
                    # by name beside the normal (TextureBankWgpu::LegacyPbr)
                    for kind, fmt in (("co", "DXT1"), ("nohq", "DXT5"), ("arh", "DXT5")):
                        subprocess.run([str(a.tools), "image", "convert", str(baked / f"{e['name']}_{kind}.png"),
                                        str(stage / f"{e['name']}_{kind}.paa"), "--format", fmt], check=True,
                                       capture_output=True)
                elif not any(x["name"] == tex and "aliasOf" not in x and x.get("archive", "buildings") == group
                             for x in sets):
                    raise SystemExit(f"object-upgrades.json: {e['name']} aliases {tex}, not a baked entry of {prefix}")
                materials.append({"source": e["retail"], "sourceArchive": e.get("sourceArchive", "Dta\\Data.pbo"),
                                  "albedo": pre + tex + "_co.paa", "normal": pre + tex + "_nohq.paa",
                                  "upgradeSwitch": (["WGR_TEX_UPGRADE_BUILDINGS_FAB", "WGR_WALL_ANTITILE"]
                                                    if e.get("antitile") else "WGR_TEX_UPGRADE_BUILDINGS_FAB"),
                                  "pom": True,
                                  **({"align": e["align"]} if e.get("align") else {}),
                                  **{k: src_e[k] for k in ("alignRows", "alignMetres") if k in src_e}})
            (stage / "materials-extra.json").write_text(json.dumps({"api": 1, "materials": materials}, indent=1),
                                                         encoding="utf-8")
            (a.out / "AddOns").mkdir(parents=True, exist_ok=True)
            subprocess.run([str(a.tools), "pbo", "pack", str(stage), str(a.out / f"AddOns/{prefix}.pbo"),
                            "--prefix", prefix], check=True, capture_output=True)
    finally:
        shutil.rmtree(work, ignore_errors=True)
    for pbo in sorted((a.out / "AddOns").glob("op_fab_*.pbo")):
        print("compiled", pbo, round(pbo.stat().st_size / 1e6, 1), "MB")


if __name__ == "__main__":
    main()
