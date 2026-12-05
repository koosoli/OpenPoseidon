"""Compile the @OP_FabGround archive (Quixel Megascans ground sets, Fab Standard License; the development guidelines rule 1g).

    python build_fab_ground.py --tools <PoseidonTools.exe> --converted <converted-ground> --out content/fab-packs/fab-ground

Stages DXT1 / DXT5 / DXT5 PAAs (co / nohq / arh, as Build-DefaultContent.ps1 does for the CC0 sets) plus
ground_pbr.json under prefix op_fab_ground and packs them. The catalog entries carry the SAME names as the CC0
ones in @OP_VisualUpgrade (cliff, moor, peat), so GroundPbr's pack merge (WGR_FAB_GROUND=1) lets these replace them.
The two road sets (froads_*) are applied by the material catalog (WGR_ROAD_PBR=2).
earth_ground3_fab.bin (Prepare-EarthGround3.py --fab-out, in --converted): the Megascans layers of EARTH-GROUND3.
The PoseidonTools build refuses to unpack the result (prefix op_fab_*).
"""

import argparse
import json
import shutil
import subprocess
from pathlib import Path

P = "op_fab_ground\\"
HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]


def tx(name, metres, amount=None, pom=None):
    d = {"albedo": P + name + "_co.paa", "normal": P + name + "_nohq.paa", "arh": P + name + "_arh.paa", "metres": metres}
    if amount is not None:
        d["amount"] = amount
    if pom is not None:
        d["pomDepth"] = pom
    return d


def catalog():
    base = json.loads((ROOT / "content/default-packs/visual/ground-pbr.json").read_text(encoding="utf-8"))["kinds"]
    out = {}

    def derive(name, b, v1=None, v2=None, **kw):
        e = {k: v for k, v in base[name].items() if k not in ("albedo", "normal", "arh", "metres", "pomDepth", "variant", "variant2")}
        e["comment"] = "Quixel Megascans (Fab Standard License), replaces the CC0 '%s' set: %s" % (name, kw.pop("why"))
        e.update(b)
        if v1:
            e["variant"] = v1
        if v2:
            e["variant2"] = v2
        e.update(kw)
        return e

    out["cliff"] = derive("cliff", tx("fcliff_wall", 3.0), tx("fcliff_rough", 3.0, 0.4, 0.14), tx("fcliff_lichen", 3.0, 0.3, 0.1),
                          pomDepth=0.18, why="Rock Wall, Rough Rock Wall, Lichened Rock Wall")
    out["moor"] = derive("moor", tx("fmoor_moss", 2.0), tx("fmoor_soil", 2.0, 0.3, 0.05),
                         pomDepth=0.06, why="Stony Moss Ground, Swamp Soil")
    out["peat"] = derive("peat", tx("fpeat_soil", 2.0), tx("fpeat_mud", 2.0, 0.3, 0.06),
                         pomDepth=0.07, why="Soil Mud, Moist Chunky Mud")
    return {"api": 1, "comment": "@OP_FabGround: Megascans sets merged over the CC0 catalog by name (WGR_FAB_GROUND=1).", "kinds": out}


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--tools", type=Path, required=True)
    ap.add_argument("--converted", type=Path, required=True)
    ap.add_argument("--out", type=Path, required=True)
    a = ap.parse_args()
    stage = a.out / "_stage"
    shutil.rmtree(stage, ignore_errors=True)
    stage.mkdir(parents=True)
    names = [n for n in ("fcliff_wall", "fcliff_rough", "fcliff_lichen", "fmoor_moss", "fmoor_soil", "fpeat_soil", "fpeat_mud",
                         "froads_asphalt", "froads_dirt")]
    for n in names:
        for kind, ext, fmt in (("co", "jpg", "DXT1"), ("nohq", "png", "DXT5"), ("arh", "png", "DXT5")):
            subprocess.run([str(a.tools), "image", "convert", str(a.converted / f"{n}_{kind}.{ext}"), str(stage / f"{n}_{kind}.paa"),
                            "--format", fmt], check=True, capture_output=True)
    # EARTH-GROUND3: the Megascans slots of the Whole World ground atlas, compiled by Prepare-EarthGround3.py --fab-out
    # (raw tiles, already normalised; EngineWgpu overlays them on the CC0 earth_ground3_layers.png)
    earth3 = a.converted / "earth_ground3_fab.bin"
    if earth3.exists():
        shutil.copyfile(earth3, stage / "earth_ground3_fab.bin")
    (stage / "ground_pbr.json").write_text(json.dumps(catalog(), indent=1), encoding="utf-8")
    (a.out / "AddOns").mkdir(parents=True, exist_ok=True)
    subprocess.run([str(a.tools), "pbo", "pack", str(stage), str(a.out / "AddOns/op_fab_ground.pbo"), "--prefix", "op_fab_ground"],
                   check=True, capture_output=True)
    shutil.rmtree(stage, ignore_errors=True)
    print("compiled", a.out / "AddOns/op_fab_ground.pbo", round((a.out / "AddOns/op_fab_ground.pbo").stat().st_size / 1e6, 1), "MB")


if __name__ == "__main__":
    main()
