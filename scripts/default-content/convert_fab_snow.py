"""The owner's Quixel Megascans snow downloads (Fab Standard License) into the converted source of @OP_FabSnow -- OUTSIDE
git (the development guidelines 1g: Fab content ships only as the compiled, separately licensed pack; neither the downloads nor this
converter's output are ever committed). Build-FabSnow.ps1 builds the pack from that output.

    python convert_fab_snow.py [--fab D:\\OpenPoseidonAssets\\fab] [--out D:\\OpenPoseidonAssets\\fab\\converted-snow]
        [--blender <blender.exe>]

Writes, under --out:
  ground/<set>_co.jpg, _nohq.png, _arh.png   the six snow SURFACES as GROUND-PBR sets (import_ground_pbr.py: the
                                              displacement -- or the Bump where a scan has none -- as the parallax
                                              height, the development guidelines 1f2)
  meshes/<piece>.npz, textures/<piece>.jpg, _normal.jpg, _disp.png   the snow-covered rocks and the embankment
                                              (forest_ground_lods_blender.py, three levels), their height for the
                                              object parallax (OBJECT-POM) from the bump/height map where the
                                              download has one, else integrated from the normal map at build time
  pieces.json                                 the pieces, their sizes and their listings
"""

import argparse
import json
import os
import subprocess
import sys
import zipfile
from pathlib import Path

import numpy as np
from PIL import Image

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import convert_forest_ground as cfg  # noqa: E402

TEX = 1024
# set name -> (download zip stem fragment, listing title, listing URL)
SURFACES = {
    "fs_windswept": ("fresh_windswept_snow", "Fresh Windswept Snow",
                     "https://www.fab.com/listings/6ac5c478-8f2c-47cc-88e1-ac36aac010c8"),
    "fs_fresh": ("fresh_snow_", "Fresh Snow", "https://www.fab.com/listings/6b239c80-a0e3-48a4-a9bd-fdbb47ad539e"),
    "fs_icy": ("icy_road", "Icy Road", "https://www.fab.com/listings/2af106f2-8841-4aa8-bb4b-8d77799116a5"),
    "fs_grass": ("snow_on_grass", "Snow On Grass", "https://www.fab.com/listings/c87aa6ac-be54-4307-9b95-34150aeb1db5"),
    "fs_trampled": ("trampled_snow", "Trampled Snow", "https://www.fab.com/listings/9fc0937c-dead-4ff8-8879-43c02affa3cf"),
    "fs_dirty": ("dirty_snow", "Dirty Snow", "https://www.fab.com/listings/bf92471a-caf2-4661-b899-a7ae96067175"),
}
# piece -> (download zip stem fragment, title, URL, triangle budgets)
PIECES = {
    "snowy_rocks": ("snowy_rocks_pile", "Snowy Rocks Pile", "https://www.fab.com/listings/04274b83-2102-4255-9fca-37117e6a2045",
                    (2400, 800, 240)),
    "rocky_snow": ("rocky_snow_pile", "Rocky Snow Pile", "https://www.fab.com/listings/0c6bddcc-8949-4e2d-bb42-0fb27c00121d",
                   (2400, 800, 240)),
    "snowy_stones": ("windswept_snowy_stones", "Windswept Snowy Stones",
                     "https://www.fab.com/listings/3a3c3231-76c5-417e-a133-16851b9be193", (1600, 500, 160)),
    "snow_bank": ("snow_embankment", "Snow Embankment", "https://www.fab.com/listings/3d107ff1-74c8-47ae-82b5-c5e9e2146beb",
                  (2000, 700, 200)),
}


def unpacked(fab, frag):
    zips = sorted(z for z in fab.rglob("*.zip") if frag in z.name.lower() and "_unpacked" not in z.parts)
    if not zips:
        return None
    d = fab / "_unpacked" / zips[0].stem
    if not d.exists():
        zipfile.ZipFile(zips[0]).extractall(d)
    return d


def pick(d, *words):
    for w in words:
        hits = [p for p in d.rglob("*") if p.suffix.lower() in (".jpg", ".jpeg", ".png") and w in p.name.lower()]
        if hits:
            return max(hits, key=lambda p: p.stat().st_size)
    return None


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--fab", type=Path, default=Path(os.environ.get("OP_FAB_ASSETS", r"D:\OpenPoseidonAssets\fab")))
    ap.add_argument("--out", type=Path)
    ap.add_argument("--blender", type=Path, default=cfg.find_blender())
    args = ap.parse_args()
    out = args.out or args.fab / "converted-snow"
    for sub in ("ground", "meshes", "textures"):
        (out / sub).mkdir(parents=True, exist_ok=True)
    listing = {"surfaces": {}, "pieces": {}}
    for name, (frag, title, url) in SURFACES.items():
        d = unpacked(args.fab, frag)
        if d is None:
            print(f"convert_fab_snow: {title} not downloaded -- {name} left out")
            continue
        # (Icy Road and Trampled Snow ship only a near-flat Bump: their height is integrated from the normal map)
        flat = ["--height-from-normal"] if not any("displacement" in f.name.lower() for f in d.rglob("*")) else []
        subprocess.run([sys.executable, str(HERE / "import_ground_pbr.py"), str(d), str(out / "ground"), name,
                        "--size", str(TEX)] + flat, check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        meta = json.loads(next(d.glob("*.json")).read_text(encoding="utf-8"))
        h = {m.get("key"): m.get("value") for m in meta.get("meta", []) if isinstance(m, dict)}.get("height", "0.03 m")
        listing["surfaces"][name] = dict(title=title, url=url, relief=float(str(h).split()[0]))
        print(f"convert_fab_snow: {name} <- {title}, relief {h}")
    for key, (frag, title, url, budget) in PIECES.items():
        d = unpacked(args.fab, frag)
        if d is None:
            print(f"convert_fab_snow: {title} not downloaded -- {key} left out")
            continue
        mesh = next(iter(sorted(d.rglob("*.gltf")) + sorted(d.rglob("*.fbx"))), None)
        albedo = pick(d, "albedo", "basecolor", "_2k_b.")
        normal = pick(d, "normal", "_2k_n.")
        orm = pick(d, "orm")
        if mesh is None or albedo is None:
            print(f"convert_fab_snow: {title}: no mesh or albedo -- {key} left out")
            continue
        npz = out / "meshes" / f"{key}.npz"
        subprocess.run([str(args.blender), "-b", "--factory-startup", "--python", str(HERE / "forest_ground_lods_blender.py"),
                        "--", str(mesh), str(npz), ",".join(map(str, budget))], check=True, stdout=subprocess.DEVNULL)
        img = np.asarray(Image.open(albedo).convert("RGB").resize((TEX, TEX), Image.LANCZOS), np.float32)
        if orm:  # (glTF ORM: R occlusion)
            ao = np.asarray(Image.open(orm).convert("RGB").resize((TEX, TEX), Image.LANCZOS), np.float32)[..., 0] / 255
            img = img * (1 - cfg.AO_STRENGTH + cfg.AO_STRENGTH * ao[..., None])
        Image.fromarray(np.clip(img, 0, 255).astype(np.uint8)).save(out / "textures" / f"{key}.jpg", quality=92)
        if normal:
            Image.open(normal).convert("RGB").resize((TEX, TEX), Image.LANCZOS).save(out / "textures" / f"{key}_normal.jpg",
                                                                                   quality=95)
        a = np.load(npz)
        p = a["pos0"].reshape(-1, 3)
        listing["pieces"][key] = dict(title=title, url=url, mesh=f"meshes/{key}.npz", texture=key,
                                      normal=normal is not None, tris=[int(len(a[f"pos{k}"])) for k in range(3)],
                                      size=[round(float(v), 2) for v in (p.max(0) - p.min(0))])
        print(f"convert_fab_snow: {key} <- {title}: {listing['pieces'][key]['tris']} tris, {listing['pieces'][key]['size']} m")
    (out / "pieces.json").write_text(json.dumps(listing, indent=1))
    return 0


if __name__ == "__main__":
    sys.exit(main())
