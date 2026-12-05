"""The Fab ground downloads (Quixel Megascans, Fab Standard License) into the intermediate source the @OP_FabGround
builder reads. the development guidelines rule 1g: the downloads AND this intermediate output stay on the owner's machine
(D:\\OpenPoseidonAssets\\fab, ...\\converted-ground); only the compiled pack (DXT PAAs and the catalog, in
content/fab-packs/fab-ground/AddOns/op_fab_ground.pbo, prefix op_fab_ground) is committed, under LICENSE-FAB.md.

    python convert_fab_ground.py [--assets D:\\OpenPoseidonAssets\\fab] [--out <dir>]

Each listing's folder holds Fab's 2K zip; it is unpacked to _unpacked_ground and converted with
import_ground_pbr.py (Quixel naming: BaseColor / Normal (OpenGL) / Roughness / AO / Displacement, the 8-bit
displacement stretched over its 0.5th..99.5th percentile). The road sets are mirror-tiled to the road UV tile
(tile_road_set.py).
"""

import argparse
import re
import subprocess
import sys
import zipfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
# set name -> listing zip prefix (the folder's download)
SETS = {
    "fcliff_wall": "rock_wall",
    "fcliff_rough": "rough_rock_wall",
    "fcliff_lichen": "lichened_rock_wall",
    "fmoor_moss": "stony_moss_ground",
    "fmoor_soil": "swamp_soil",
    "fpeat_soil": "soil_mud",
    "fpeat_mud": "moist_chunky_mud",
    "ftmp_asph": "asphalt_road",
    "ftmp_dirt": "dirt_road",
}
LISTINGS = {
    "rock_wall": "Rock Wall", "rough_rock_wall": "Rough Rock Wall", "lichened_rock_wall": "Lichened Rock Wall",
    "stony_moss_ground": "Stony Moss Ground", "swamp_soil": "Swamp Soil", "soil_mud": "Soil Mud",
    "moist_chunky_mud": "Moist Chunky Mud", "asphalt_road": "Asphalt Road", "dirt_road": "Dirt Road",
}


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--assets", type=Path, default=Path("D:/OpenPoseidonAssets/fab"))
    ap.add_argument("--out", type=Path, default=None)
    a = ap.parse_args()
    out = a.out or a.assets / "converted-ground"
    out.mkdir(parents=True, exist_ok=True)
    for name, prefix in SETS.items():
        zips = [z for z in sorted(a.assets.glob("*_2k.zip")) if re.fullmatch(prefix + r"_[a-z0-9]+_2k\.zip", z.name)]
        if not zips:
            print("missing", prefix, file=sys.stderr)
            return 1
        folder = a.assets / "_unpacked_ground" / zips[0].stem
        if not folder.is_dir():
            zipfile.ZipFile(zips[0]).extractall(folder)
        r = subprocess.run([sys.executable, str(HERE / "import_ground_pbr.py"), str(folder), str(out), name],
                           capture_output=True, text=True)
        print(r.stdout.strip().splitlines()[-1] if r.stdout.strip() else r.stderr[-300:])
    for src, dst, metres, nx, ny in (("ftmp_asph", "froads_asphalt", 2.0, 4, 3), ("ftmp_dirt", "froads_dirt", 2.0, 2, 3)):
        subprocess.run([sys.executable, str(HERE / "tile_road_set.py"), src, dst, str(metres), str(nx), str(ny), "--dir", str(out), "--long", "1536"],
                       check=True)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
