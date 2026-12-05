"""Poly Haven forest-floor models (CC0) into the committed, game-ready source of @OP_ForestGround:
content/default-packs/forest-ground/source/ (the development guidelines rule 1g: the raw downloads stay in
D:\\OpenPoseidonAssets\\polyhaven, fetched by fetch_polyhaven.py; this converted output is what ships).

    python fetch_polyhaven.py rock_moss_set_01 rock_moss_set_02 tree_stump_01 tree_stump_02 dead_tree_trunk \\
        pine_roots dry_branches_medium_01 --res 2k
    python convert_forest_ground.py [--assets D:\\OpenPoseidonAssets\\polyhaven] [--blender <blender.exe>]

Writes
  meshes/<piece>.npz      the piece's three decimated visual levels (forest_ground_lods_blender.py, Blender headless),
                          in PoseidonFormats' frame
  textures/<set>.jpg      1024 a side, base colour with the asset's AO (glTF ARM's R) multiplied in
  textures/<set>_normal.jpg  1024 a side, OpenGL (Poly Haven's nor_gl): build_forest_ground.py makes the _nohq map
  pieces.json             every piece's mesh, texture, placement parameters and its asset's credit

build_forest_ground.py builds the pack from this source alone.
"""

import argparse
import json
import os
import subprocess
import sys
import tempfile
from pathlib import Path

import numpy as np
from PIL import Image

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
OUT = ROOT / "content/default-packs/forest-ground/source"
TEX_SIZE = 1024
AO_STRENGTH = 0.7
ROCK = (800, 260, 80)
WOOD = (1200, 400, 120)
# piece -> (Poly Haven asset, its object (None: the whole model), triangle budget per level, scale, sink in metres,
# scatter weight, collision box). Sizes as Poly Haven scanned them (metres).
PIECES = {
    **{f"mossrock_{k:02d}": ("rock_moss_set_01", f"rock_moss_set_01_rock{k:02d}", ROCK, 1.0, 0.08, 2, True)
       for k in range(1, 7)},
    **{f"mossrock_{k:02d}": ("rock_moss_set_02", f"rock_moss_set_02_rock{k:02d}", ROCK, 1.0, 0.08, 2, True)
       for k in range(7, 14)},
    "stump_01": ("tree_stump_01", None, WOOD, 1.0, 0.05, 3, True),
    "stump_02": ("tree_stump_02", None, WOOD, 1.0, 0.05, 3, True),
    "dead_trunk": ("dead_tree_trunk", None, WOOD, 1.0, 0.06, 3, True),
    "pine_roots": ("pine_roots", "pine_roots_a", (1000, 330, 100), 1.0, 0.03, 2, False),
    "dry_branches": ("dry_branches_medium_01", "dry_branches_medium_01_a", (800, 260, 80), 1.0, 0.02, 3, False),
}


def find_blender():
    """$BLENDER, else the newest blender.exe in Program Files or Downloads (this box: a 5.3 beta in Downloads)."""
    if os.environ.get("BLENDER"):
        return Path(os.environ["BLENDER"])
    roots = [Path(r"C:\Program Files\Blender Foundation"), Path.home() / "Downloads"]
    hits = [p for r in roots if r.exists() for p in r.glob("**/blender.exe")]
    return max(hits, key=lambda p: p.stat().st_mtime) if hits else Path("blender")


def gltf_textures(gltf_path, obj):
    """(base colour, normal, ARM) image paths of the material the object (or the model's first mesh) uses."""
    g = json.loads(gltf_path.read_text(encoding="utf-8"))
    node = next((n for n in g["nodes"] if "mesh" in n and (obj is None or n.get("name") == obj)), None)
    mat = g["materials"][g["meshes"][node["mesh"]]["primitives"][0].get("material", 0)]
    pbr = mat.get("pbrMetallicRoughness", {})

    def image(ref):
        if not ref:
            return None
        return gltf_path.parent / g["images"][g["textures"][ref["index"]]["source"]]["uri"]

    return image(pbr.get("baseColorTexture")), image(mat.get("normalTexture")), image(pbr.get("metallicRoughnessTexture")), \
        mat.get("name", gltf_path.stem)


def write_texture(name, albedo, normal, arm, out):
    img = np.asarray(Image.open(albedo).convert("RGB").resize((TEX_SIZE, TEX_SIZE), Image.LANCZOS), np.float32)
    if arm:  # (glTF's occlusion is the R of the ARM map Poly Haven ships)
        ao = np.asarray(Image.open(arm).convert("RGB").resize((TEX_SIZE, TEX_SIZE), Image.LANCZOS), np.float32)[..., 0] / 255
        img = img * (1 - AO_STRENGTH + AO_STRENGTH * ao[..., None])
    Image.fromarray(np.clip(img, 0, 255).astype(np.uint8)).save(out / f"{name}.jpg", quality=90)
    if normal:
        Image.open(normal).convert("RGB").resize((TEX_SIZE, TEX_SIZE), Image.LANCZOS).save(out / f"{name}_normal.jpg",
                                                                                         quality=92)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--assets", type=Path, default=Path(os.environ.get("OP_POLYHAVEN_ASSETS",
                                                                     r"D:\OpenPoseidonAssets\polyhaven")))
    ap.add_argument("--blender", type=Path, default=find_blender())
    ap.add_argument("--out", type=Path, default=OUT)
    args = ap.parse_args()
    (args.out / "meshes").mkdir(parents=True, exist_ok=True)
    (args.out / "textures").mkdir(parents=True, exist_ok=True)
    manifest, credits, textures_done = {}, {}, set()
    for key, (asset, obj, budget, scale, sink, weight, solid) in PIECES.items():
        folder = args.assets / asset
        gltfs = sorted(folder.glob("*.gltf"))
        if not gltfs:
            print(f"convert_forest_ground: {asset} not downloaded (fetch_polyhaven.py {asset}) -- {key} left out")
            continue
        albedo, normal, arm, material = gltf_textures(gltfs[0], obj)
        tex = material.replace(" ", "_").lower()
        if tex not in textures_done:
            write_texture(tex, albedo, normal, arm, args.out / "textures")
            textures_done.add(tex)
        npz = args.out / "meshes" / f"{key}.npz"
        subprocess.run([str(args.blender), "-b", "--factory-startup", "--python",
                        str(HERE / "forest_ground_lods_blender.py"), "--", str(gltfs[0]), str(npz),
                        ",".join(map(str, budget)), "-", obj or "-"], check=True, stdout=subprocess.DEVNULL)
        a = np.load(npz)
        p = a["pos0"].reshape(-1, 3)
        info = json.loads((folder / "info.json").read_text(encoding="utf-8"))
        credits[asset] = dict(name=info["name"], authors=list(info.get("authors", {})),
                              url=f"https://polyhaven.com/a/{asset}", licence="CC0 1.0 (https://polyhaven.com/license)")
        manifest[key] = dict(asset=asset, object=obj, mesh=f"meshes/{key}.npz", texture=tex,
                             normal=normal is not None, scale=scale, sink=sink, weight=weight, solid=solid,
                             source_tris=int(a["source_tris"]),
                             tris=[int(len(a[f"pos{k}"])) for k in range(len(budget))],
                             size=[round(float(v), 2) for v in (p.max(0) - p.min(0))])
        print(f"convert_forest_ground: {key}: {asset}/{obj or '*'} {manifest[key]['source_tris']} tris -> "
              f"{manifest[key]['tris']}, {manifest[key]['size']} m")
    (args.out / "pieces.json").write_text(json.dumps({"pieces": manifest, "credits": credits}, indent=1) + "\n")
    print(f"convert_forest_ground: {len(manifest)} pieces, {len(textures_done)} textures -> {args.out}")
    return 0 if manifest else 1


if __name__ == "__main__":
    sys.exit(main())
