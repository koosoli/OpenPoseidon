"""UNDERGROWTH-RICH wild plants: pack ten of the grass agent's CC0 Poly Haven plant cards (sorrel, weed plant, dandelion,
celandine, stinkkruid, periwinkle; assets/grass/plants/plant-<k>.png on feat/grass-upgrade, built by
scripts/build_grass_plant_atlas.py from polyhaven.com CC0 models) into one 4 x 4 atlas of 256 px tiles:

    python convert_wild_cards.py --cards D:/OpenPoseidonAssets/grass-plants-ga/assets/grass/plants

writes rich_wild.jpg / rich_wild_alpha.jpg / rich_wild_normal.jpg (flat) into content/default-packs/forest-ground/source/undergrowth.
Tile order is CARDS below; generate_undergrowth_rich.wild() reads a tile by index.
"""

import argparse
from pathlib import Path

import numpy as np
from PIL import Image

CARDS = [0, 1, 2, 3, 4, 8, 9, 13, 14, 10]  # sorrel x3, weed plant x2, celandine x2, periwinkle x2, stinkkruid
OUT = Path(__file__).resolve().parents[2] / "content" / "default-packs" / "forest-ground" / "source" / "undergrowth"


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--cards", required=True)
    a = ap.parse_args()
    atlas = np.zeros((1024, 1024, 4), np.uint8)
    for i, k in enumerate(CARDS):
        im = Image.open(Path(a.cards) / f"plant-{k}.png").convert("RGBA").resize((256, 256), Image.LANCZOS)
        arr = np.asarray(im)
        row, col = divmod(i, 4)
        atlas[row * 256:(row + 1) * 256, col * 256:(col + 1) * 256] = arr
    rgb, alpha = atlas[..., :3].copy(), atlas[..., 3]
    # colour into the transparent texels, so mips and filtering do not pull a dark fringe in
    mask = alpha > 8
    mean = rgb[mask].mean(axis=0) if mask.any() else np.array([60, 80, 40])
    rgb[~mask] = mean.astype(np.uint8)
    Image.fromarray(rgb).save(OUT / "rich_wild.jpg", quality=92)
    Image.fromarray(alpha).save(OUT / "rich_wild_alpha.jpg", quality=95)
    flat = np.zeros((1024, 1024, 3), np.uint8)
    flat[..., 0], flat[..., 1], flat[..., 2] = 128, 128, 255
    Image.fromarray(flat).save(OUT / "rich_wild_normal.jpg", quality=90)
    print("wrote rich_wild*", OUT)


if __name__ == "__main__":
    main()
