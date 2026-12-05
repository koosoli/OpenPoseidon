"""The Fab building downloads (Quixel Megascans, Fab Standard License) into the intermediate source the
@OP_FabBuildings builder reads. the development guidelines rule 1g: the downloads AND this output stay on the owner's machine
(D:\\OpenPoseidonAssets\\fab\\<listing>, ...\\converted-buildings); only the compiled pack is committed.

    python convert_fab_buildings.py [--assets D:\\OpenPoseidonAssets\\fab] [--out <dir>]

Each listing folder holds the unpacked 2K maps (BaseColor / Normal / Roughness / AO / Displacement); they are
converted at 2048 with import_ground_pbr.py (the ground sets' co / nohq / arh layout, height in the arh alpha).
A scan that is not square (Megascans' 4 x 2 m roof tiles are 2048 x 1024) is first stacked into a square of whole
copies (it tiles), so the converter's square resize does not squash it.
"""

import argparse
import shutil
import subprocess
import tempfile
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
SETS = {"fpier_brick": "Flaked Painted Brick Wall",
        "fbrick_rough_old": "Brick Wall th4kbhcdy (rough old)",
        # 2026-11-24: the second round (downloads in buildings-v2\<key>; the picked candidate of each pair)
        **{f"fb_{k}": f"buildings-v2/{k}" for k in ("stone_b", "floor_a", "planks_b", "darkplanks_a", "rough_a",
                                                     "concrete_b", "plaster_b", "damaged_a", "metal_b")},
        # roofs (2026-11-24): weathered clay scans, authored downslope along +v ("align": "downslope")
        "fb_roofred_b": "buildings-v2/roofred_b", "fb_roofred_a": "buildings-v2/roofred_a",
        # round 3 (2026-11-24, downloads in buildings-v3\<key>)
        **{f"fb3_{k}": f"buildings-v3/{k}" for k in ("corrugated", "stainedconcrete", "roughconcrete", "roofingsheet",
                                                      "shingle", "slate")},
        # WALL-ANTITILE v2 (2026-11-25): a second worn brick scan, quilted together with damaged_a / damaged_b / fpier_brick
        "fb3_brickworn": "buildings-v3/brickworn", "fb_damaged_b": "buildings-v2/damaged_b"}


def squared(folder: Path) -> Path:
    """The folder itself when its maps are square, else a temp copy with every map stacked into a square."""
    from PIL import Image
    maps = [p for p in folder.iterdir() if p.suffix.lower() in (".jpg", ".png")]
    w, h = Image.open(maps[0]).size
    if w == h:
        return folder
    tmp = Path(tempfile.mkdtemp(prefix="fab_square_"))
    for p in maps:
        im = Image.open(p)
        n = max(w, h) // min(w, h)
        sq = Image.new(im.mode, (max(w, h), max(w, h)))
        for i in range(n):
            sq.paste(im, (0, i * h) if w > h else (i * w, 0))
        sq.save(tmp / p.name, quality=97) if p.suffix.lower() == ".jpg" else sq.save(tmp / p.name)
    return tmp


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--assets", type=Path, default=Path("D:/OpenPoseidonAssets/fab"))
    ap.add_argument("--out", type=Path, default=None)
    ap.add_argument("--only", nargs="*", default=None, help="convert only these set names")
    a = ap.parse_args()
    out = a.out or a.assets / "converted-buildings"
    out.mkdir(parents=True, exist_ok=True)
    for name, listing in SETS.items():
        if a.only and name not in a.only:
            continue
        src = squared(a.assets / listing)
        r = subprocess.run([sys.executable, str(HERE / "import_ground_pbr.py"), str(src), str(out), name,
                            "--size", "2048"], capture_output=True, text=True)
        if src != a.assets / listing:
            shutil.rmtree(src, ignore_errors=True)
        if r.returncode != 0:
            print(r.stderr[-400:], file=sys.stderr)
            return 1
        print(r.stdout.strip().splitlines()[-1])
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
