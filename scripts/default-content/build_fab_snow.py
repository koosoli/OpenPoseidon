"""Compile the @OP_FabSnow pack (Fab Standard License, the development guidelines 1g: compiled-only, content/fab-packs/fab-snow/
LICENSE-FAB.md) from convert_fab_snow.py's output OUTSIDE git:

* ground_pbr.json: the GROUND-PBR-SNOW entries `snow` (deep cover: Fresh Windswept Snow, Fresh Snow in patches, Icy
  Road as the icy patches) and `snowthin` (thin and pressed cover: Snow On Grass, Trampled Snow, Dirty Snow), which
  replace the CC0 snow entry of op_ground_materials (TerrainWgpuGroundPbr.cpp), each with its scan's displacement as
  the parallax height (the development guidelines 1f2) and its stated relief as pomDepth;
* the snow-covered rocks and the snow bank as binarised ODOL with `objectpom` (OBJECT-POM, the height in the _nohq R)
  and op_licence=fab-standard, and snow_clutter.json for the SNOW-ELEMENTS ring (TerrainWgpuSnowClutter.cpp).

    python build_fab_snow.py --tools <PoseidonTools.exe> --out content/fab-packs/fab-snow
        [--converted D:\\OpenPoseidonAssets\\fab\\converted-snow]
"""

import argparse
import json
import subprocess
import sys
import tempfile
from pathlib import Path

import numpy as np

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import build_forest_ground as bfg  # noqa: E402

PREFIX = "op_fab_snow"
SWITCH = "WGR_GROUND_PBR_SNOW"
ROCK_ALBEDO = 0.06  # snow-covered rocks: half snow, half dark rock (linear mean)
BANK_ALBEDO = 0.55  # the snow bank, as the generated drifts


def entry(sets, base, variant, variant2, relief, metres):
    t = lambda n: f"{PREFIX}\\{n}"  # noqa: E731

    def tex(n, m, amount=None):
        d = dict(albedo=t(f"{n}_co.paa"), normal=t(f"{n}_nohq.paa"), arh=t(f"{n}_arh.paa"), metres=m,
                 pomDepth=round(min(relief.get(n, 0.03), 0.06), 3))
        if amount is not None:
            d["amount"] = amount
        return d
    e = dict(switch=SWITCH, defaultOn=False, **tex(base, metres[0]), detailMetres=0.6, nearMetres=120, farScale=0.35,
             heightContrast=6, normalStrength=1.2, tone=0.8, brightness=1.0, saturation=0.6, aoStrength=0.5, macro=0.4,
             wetness=0.6, hexRotation=1.0, pomMetres=20)
    if variant in sets:
        e["variant"] = tex(variant, metres[1], 0.4)
    if variant2 in sets:
        e["variant2"] = tex(variant2, metres[2], 0.25)
    return e


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--tools", required=True, type=Path)
    ap.add_argument("--out", required=True, type=Path)
    ap.add_argument("--converted", type=Path, default=Path(r"D:\OpenPoseidonAssets\fab\converted-snow"))
    args = ap.parse_args()
    src = args.converted
    spec = json.loads((src / "pieces.json").read_text(encoding="utf-8"))
    relief = {k: v["relief"] for k, v in spec["surfaces"].items()}
    with tempfile.TemporaryDirectory() as tmp:
        stage = Path(tmp) / "stage"
        stage.mkdir()
        sets = set()
        for name in spec["surfaces"]:
            for kind, ext, fmt in (("co", "jpg", "DXT1"), ("nohq", "png", "DXT5"), ("arh", "png", "DXT5")):
                subprocess.run([str(args.tools), "image", "convert", str(src / "ground" / f"{name}_{kind}.{ext}"),
                                str(stage / f"{name}_{kind}.paa"), "--format", fmt], check=True, stdout=subprocess.DEVNULL)
            sets.add(name)
        kinds = {}
        if "fs_windswept" in sets:
            kinds["snow"] = entry(sets, "fs_windswept", "fs_fresh", "fs_icy", relief, (2.0, 2.0, 2.0))
        if "fs_grass" in sets:
            kinds["snowthin"] = entry(sets, "fs_grass", "fs_trampled", "fs_dirty", relief, (2.0, 2.0, 2.0))
        catalog = json.dumps({"api": 1, "comment": "GROUND-PBR-SNOW with the owner's Quixel Megascans snow (Fab "
                              "Standard License, LICENSE-FAB.md); replaces the CC0 snow entry (TerrainWgpuGroundPbr.cpp).",
                              "kinds": kinds}, indent=1)
        json.loads(catalog)
        (stage / "ground_pbr.json").write_text(catalog)
        print(f"{PREFIX}: {len(sets)} surfaces, kinds {list(kinds)}")
        pieces, drifts = [], []
        for key, p in spec["pieces"].items():
            if not p.get("normal") or min(p["tris"]) < 20:  # (a flat card, not a model: Windswept Snowy Stones)
                print(f"  {key}: skipped ({p['tris']} tris)")
                continue
            arr = np.load(src / p["mesh"])
            bank = key == "snow_bank"
            bfg.write_texture(key, src / "textures" / f"{key}.jpg", stage, args.tools, tmp,
                              BANK_ALBEDO if bank else ROCK_ALBEDO,
                              mask=bfg.uv_mask([arr["uv0"]], (1024, 1024)),
                              normal=src / "textures" / f"{key}_normal.jpg", saturation=0.7,
                              height=src / "textures" / f"{key}_disp.png")
            texture = f"{PREFIX}\\{key}.paa"
            lods = [bfg.piece_lod(arr, k, 1.0, res, texture) for k, res in enumerate(bfg.LOD_RES)]
            for lod in lods:
                lod["props"] = [("objectpom", "1"), ("op_licence", "fab-standard")]
            (stage / f"{key}.p3d").write_bytes(bfg.mlod(lods))
            model = f"{PREFIX}\\{key}.p3d"
            if bank:
                drifts.append(dict(model=model, length=p["size"][0], scale=[0.6, 1.0], sink=0.08))
            else:
                pieces.append(dict(model=model, weight=2.0, scale=[0.35, 0.8], sink=0.1, tilt=0.5, drift=0.6))
            print(f"  {key}: {' / '.join(str(len(l['faces'])) for l in lods)} tris")
        clutter = json.dumps({"api": 1, "pieces": pieces, "drifts": drifts}, indent=1)
        json.loads(clutter)
        (stage / "snow_clutter.json").write_text(clutter)
        bfg.binarise(stage, args.tools)
        (args.out / "AddOns").mkdir(parents=True, exist_ok=True)
        subprocess.run([str(args.tools), "pbo", "pack", str(stage), str(args.out / "AddOns" / f"{PREFIX}.pbo"), "--prefix",
                        PREFIX], check=True, stdout=subprocess.DEVNULL)
    print(f"{PREFIX}: {(args.out / 'AddOns' / f'{PREFIX}.pbo').stat().st_size / 1e6:.1f} MB -> {args.out}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
