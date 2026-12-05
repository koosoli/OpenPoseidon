"""The Fab forest-ground downloads (Quixel Megascans, Fab Standard License) into the intermediate source the
@OP_FabForest builder reads. the development guidelines rule 1g, Fab: the downloads AND this intermediate output stay on the owner's
machine (D:\\OpenPoseidonAssets\\fab, D:\\OpenPoseidonAssets\\fab\\converted); only the compiled pack (ODOL models, DXT
PAAs, in content/fab-packs/fab-forest/AddOns/op_fab_forest.pbo) is committed, under LICENSE-FAB.md.

Same layout as convert_forest_ground.py writes, so build_forest_ground.py builds either pack:
  meshes/<piece>.npz         three decimated visual levels (forest_ground_lods_blender.py, Blender headless)
  textures/<piece>.jpg       1024 a side, the scan's AO multiplied in
  textures/<piece>_normal.jpg  1024 a side, OpenGL (measured: G follows +dh/drow of the scan's bump map)
  pieces.json                every piece's placement parameters and its listing's credit

    python convert_fab_forest.py [--assets D:\\OpenPoseidonAssets\\fab] [--out <dir>] [--blender <blender.exe>]

--assets: one folder per listing as PIECES names it, holding Fab's download zip (FBX, any tier) or its files.
"""

import argparse
import json
import os
import subprocess
import sys
import tempfile
import zipfile
from pathlib import Path

import numpy as np
from PIL import Image

HERE = Path(__file__).resolve().parent
TEX_SIZE = 1024
AO_STRENGTH = 0.7
LICENCE = "Fab Standard License (https://www.fab.com/eula); Quixel Megascans via Fab"
# piece -> the listing (Quixel Megascans on Fab, free under the Standard License on 2026-11-06), the folder its download
# is in, the triangle budget of each visual level (near, mid, far), its height as the listing states it (metres; it
# tells which axis of the FBX is up), and its placement: scale, sink (metres), scatter weight, collision box
PIECES = {
    "moss_small": dict(title="Nordic Forest Ledge Moss Small 02",
                       url="https://www.fab.com/listings/aa3c1bba-0534-46dc-99a0-1087c027f70f",
                       folder="Nordic Forest Ledge Moss Small 02", budget=(1200, 400, 120), height=0.29,
                       scale=1.0, sink=0.06, weight=3, solid=False),
    "embankment_a": dict(title="Mossy Embankment (tkvsei1fa)",
                         url="https://www.fab.com/listings/dc18ad21-15ab-4966-a052-b4da3ed52fa1",
                         folder="Mossy Embankment dc18ad21", budget=(1200, 400, 120), height=0.31,
                         scale=1.0, sink=0.08, weight=2, solid=False),
    "embankment_b": dict(title="Mossy Embankment (thxwahida)",
                         url="https://www.fab.com/listings/65c47533-5367-41d9-bc3b-ea02ea917f78",
                         folder="Mossy Embankment 65c47533", budget=(1200, 400, 120), height=0.42,
                         scale=1.0, sink=0.10, weight=2, solid=False),
    "ledge_rock": dict(title="Nordic Forest Ledge Rock Large",
                       url="https://www.fab.com/listings/7ecc46cf-6b02-4976-b17d-523d3b61f180",
                       folder="Nordic Forest Ledge Rock Large", budget=(2400, 800, 200), height=1.75,
                       scale=0.7, sink=0.30, weight=1, solid=True),
    # an 18.8 m wall as scanned: a ledge cropping out of the floor at a quarter of that
    "cliff_outcrop": dict(title="Nordic Forest Cliff Large",
                          url="https://www.fab.com/listings/3630ed15-8b52-4f4e-a11f-0c0e85ba0b05",
                          folder="Nordic Forest Cliff Large", budget=(2400, 800, 200), height=5.47,
                          scale=0.25, sink=0.35, weight=1, solid=True),
}


def find_blender():
    """$BLENDER, else the newest blender.exe in Program Files or Downloads (this box: a 5.3 beta in Downloads)."""
    if os.environ.get("BLENDER"):
        return Path(os.environ["BLENDER"])
    roots = [Path(r"C:\Program Files\Blender Foundation"), Path.home() / "Downloads"]
    hits = [p for r in roots if r.exists() for p in r.glob("**/blender.exe")]
    return max(hits, key=lambda p: p.stat().st_mtime) if hits else Path("blender")


def unpack(folder, tmp):
    """The download's files: the zip(s) in the folder unpacked into tmp, else the folder's own files."""
    zips = sorted(folder.glob("*.zip"))
    if not zips:
        return [p for p in folder.rglob("*") if p.is_file()]
    for z in zips:
        with zipfile.ZipFile(z) as f:
            f.extractall(tmp)
    return [p for p in Path(tmp).rglob("*") if p.is_file()]


def pick(files, word):
    hits = [p for p in files if p.suffix.lower() in (".jpg", ".jpeg", ".png") and word in p.stem.lower()]
    return max(hits, key=lambda p: p.stat().st_size) if hits else None


def convert(key, spec, assets, blender, dest):
    folder = assets / spec["folder"]
    if not folder.exists():
        print(f"convert_fab_forest: {folder} missing -- {key} not converted")
        return None
    with tempfile.TemporaryDirectory() as tmp:
        files = unpack(folder, tmp)
        meshes = sorted((p for p in files if p.suffix.lower() in (".fbx", ".glb", ".gltf")), key=lambda p: -p.stat().st_size)
        albedo, normal, ao = pick(files, "basecolor"), pick(files, "normal"), pick(files, "_ao")
        if not meshes or not albedo:
            print(f"convert_fab_forest: {folder}: no mesh or base colour -- {key} not converted")
            return None
        npz = dest / "meshes" / f"{key}.npz"
        subprocess.run([str(blender), "-b", "--factory-startup", "--python", str(HERE / "forest_ground_lods_blender.py"),
                        "--", str(meshes[0]), str(npz), ",".join(map(str, spec["budget"])), str(spec["height"])],
                       check=True, stdout=subprocess.DEVNULL)
        img = np.asarray(Image.open(albedo).convert("RGB").resize((TEX_SIZE, TEX_SIZE), Image.LANCZOS), np.float32)
        if ao:
            a = np.asarray(Image.open(ao).convert("L").resize((TEX_SIZE, TEX_SIZE), Image.LANCZOS), np.float32) / 255
            img = img * (1 - AO_STRENGTH + AO_STRENGTH * a[..., None])
        Image.fromarray(np.clip(img, 0, 255).astype(np.uint8)).save(dest / "textures" / f"{key}.jpg", quality=92)
        if normal:
            Image.open(normal).convert("RGB").resize((TEX_SIZE, TEX_SIZE), Image.LANCZOS).save(
                dest / "textures" / f"{key}_normal.jpg", quality=95)
        # OBJECT-POM (the development guidelines 1f2): the scan's displacement, for the parallax height in the _nohq's R
        disp = pick(files, "displacement")
        if disp:
            Image.open(disp).convert("L").resize((TEX_SIZE, TEX_SIZE), Image.LANCZOS).save(
                dest / "textures" / f"{key}_disp.png")
        a = np.load(npz)
        p = a["pos0"].reshape(-1, 3)
        entry = dict(asset=spec["title"], mesh=f"meshes/{key}.npz", texture=key, normal=normal is not None,
                     scale=spec["scale"], sink=spec["sink"], weight=spec["weight"], solid=spec["solid"],
                     source_tris=int(a["source_tris"]), download=meshes[0].name,
                     tris=[int(len(a[f"pos{k}"])) for k in range(len(spec["budget"]))],
                     size=[round(float(v), 2) for v in (p.max(0) - p.min(0))])
        print(f"convert_fab_forest: {key}: {entry['download']} {entry['source_tris']} tris -> {entry['tris']}")
        return entry


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--assets", type=Path, default=Path(os.environ.get("OP_FAB_ASSETS", r"D:\OpenPoseidonAssets\fab")))
    ap.add_argument("--out", type=Path, help="default: <assets>\\converted")
    ap.add_argument("--blender", type=Path, default=find_blender())
    args = ap.parse_args()
    dest = args.out or args.assets / "converted"
    (dest / "meshes").mkdir(parents=True, exist_ok=True)
    (dest / "textures").mkdir(parents=True, exist_ok=True)
    pieces, credits = {}, {}
    for key, spec in PIECES.items():
        entry = convert(key, spec, args.assets, args.blender, dest)
        if entry:
            pieces[key] = entry
            credits[key] = dict(name=spec["title"], authors=["Quixel Megascans"], url=spec["url"], licence=LICENCE)
    (dest / "pieces.json").write_text(json.dumps({"pieces": pieces, "credits": credits}, indent=1) + "\n")
    print(f"convert_fab_forest: {len(pieces)}/{len(PIECES)} converted into {dest}")
    return 0 if pieces else 1


if __name__ == "__main__":
    sys.exit(main())
