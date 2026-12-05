"""Poly Haven's coastal rock scans (CC0, the "Smugglers Cove" and "Verdant Trail" collections) into the committed,
game-ready source of @OP_CoastRocks: content/default-packs/coast-rocks/source/ (the development guidelines rule 1g: the raw downloads
stay in D:\\OpenPoseidonAssets\\polyhaven, fetched by fetch_polyhaven.py; this converted output is what ships).

    python fetch_polyhaven.py boulder_01 coast_rocks_03 coast_rocks_05 coast_land_rocks_02 coast_land_rocks_03 \\
        coast_land_rocks_04 sand_rocks_small_01 --res 2k
    python convert_coast_rocks.py [--assets D:\\OpenPoseidonAssets\\polyhaven] [--blender <blender.exe>]

The same converter as the forest ground (convert_forest_ground.py: Blender headless decimation into three visual
levels, 1024 textures with the scan's AO multiplied in, the OpenGL normal map kept for the _nohq map), with this
pack's pieces. build_coast_rocks.py builds the pack from this source alone.

Pieces (sizes as Poly Haven scanned them):
  boulder_01            1.3 x 1.8 x 1.0 m   a single rounded boulder
  coast_rocks_05        3.0 x 2.8 x 1.0 m   a weathered shore boulder
  sand_rocks_small_01   4.6 x 3.9 x 0.5 m   a bed of small stones half in the sand
  coast_land_rocks_02   10.5 x 4.9 x 1.4 m  a rocky shore outcrop
  coast_land_rocks_03   9.0 x 5.6 x 1.5 m   a rocky shore outcrop
  coast_land_rocks_04   10.0 x 11.5 x 0.85 m a flat rock shelf
  coast_rocks_03        21 x 28 x 3.2 m     a large reef of shore rock (rare)
"""

import sys
from pathlib import Path

import convert_forest_ground as cfg

HERE = Path(__file__).resolve().parent
cfg.OUT = HERE.parents[1] / "content/default-packs/coast-rocks/source"
BOULDER = (1400, 450, 140)
OUTCROP = (3200, 1000, 300)
# piece -> (Poly Haven asset, object, triangle budget per level, scale, sink in metres, weight, collision box)
cfg.PIECES = {
    "boulder_01": ("boulder_01", None, BOULDER, 1.0, 0.1, 3, True),
    "boulder_05": ("coast_rocks_05", None, BOULDER, 1.0, 0.1, 3, True),
    "stones_01": ("sand_rocks_small_01", None, (2400, 800, 240), 1.0, 0.02, 2, False),
    "outcrop_02": ("coast_land_rocks_02", None, OUTCROP, 1.0, 0.15, 1, True),
    "outcrop_03": ("coast_land_rocks_03", None, OUTCROP, 1.0, 0.15, 1, True),
    "shelf_04": ("coast_land_rocks_04", None, OUTCROP, 1.0, 0.1, 1, True),
    "reef_03": ("coast_rocks_03", None, (6000, 2000, 600), 1.0, 0.3, 0.3, True),
}

WELD = ["boulder_01"]  # downloads whose vertices are split (coast_rocks_merge_blender.py)


def weld(assets, blender):
    import subprocess
    for asset in WELD:
        folder = assets / asset
        out = folder / f"{asset}_0merged.gltf"
        src = sorted(p for p in folder.glob("*.gltf") if p != out)
        if src and not out.exists():
            subprocess.run([str(blender), "-b", "--factory-startup", "--python", str(HERE / "coast_rocks_merge_blender.py"),
                            "--", str(src[0]), str(out)], check=True, stdout=subprocess.DEVNULL)


if __name__ == "__main__":
    import argparse
    import os
    pre = argparse.ArgumentParser(add_help=False)
    pre.add_argument("--assets", type=Path, default=Path(os.environ.get("OP_POLYHAVEN_ASSETS",
                                                                      r"D:\OpenPoseidonAssets\polyhaven")))
    pre.add_argument("--blender", type=Path, default=cfg.find_blender())
    known, _ = pre.parse_known_args()
    weld(known.assets, known.blender)
    sys.exit(cfg.main())
