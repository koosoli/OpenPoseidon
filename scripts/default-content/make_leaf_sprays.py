"""Broadleaf spray sheets for @OP_ForestTrees (FOREST-TREES beech and birch) from ambientCG's CC0 leaf scans.

`PoseidonTools tree generate --leaf-texture` wants a SPRAY: one twig with its leaves, stem at the bottom centre of a
square sheet, alpha cut out (ez-tree's sheets, fir_spray.png). ambientCG has no beech or birch sprays, but it has
CC0 single-leaf scans whose shapes are right: LeafSet024 (oval, short-pointed, parallel veins: beech) and
LeafSet009 (ovate, double-toothed: birch). This lays those leaves along a drawn twig -- alternate, angled forward,
smaller toward the tip -- and does the same with each leaf's DirectX normal map (its xy turned with the leaf), so the
sheet ships with its _nohq (the development guidelines 1f).

Raw downloads stay in D:\\OpenPoseidonAssets\\ambientcg\\<id>\\ (1K PNG zips from ambientcg.com, never in git):

    python make_leaf_sprays.py [--raw D:/OpenPoseidonAssets/ambientcg]

writes content/default-packs/forest-trees/source/textures/{beech,birch}_spray.png and *_spray_normal.png (512 px).
"""

import argparse
import math
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw

ROOT = Path(__file__).resolve().parents[2]
OUT = ROOT / "content/default-packs/forest-trees/source/textures"

# species: (ambientCG set, its leaf grid cols x rows, leaves on the twig, leaf length as a share of the sheet,
#           colour gain (r, g, b), twig sway, droop of the tip)
SPECIES = {
    "beech": ("LeafSet024", (3, 3), 24, 0.21, (0.80, 0.92, 0.68), 0.10, 0.0),
    # 2026-11-08: birch had 32 leaves at 0.15 of the sheet -- smooth oval blobs that read as green balls at eye
    # height. Now many small serrated leaves (72 at 0.085), lighter, and the sheet kept at 1K (OUT_SIZE) so the
    # double teeth survive.
    "birch": ("LeafSet009", (3, 2), 72, 0.085, (0.66, 0.82, 0.48), 0.16, 0.10),
}
OUT_SIZE = {"beech": 512, "birch": 1024}
SIZE = 1024  # drawn at 1K, saved at 512


def leaves(raw, set_id, grid):
    d = raw / set_id
    col = Image.open(d / f"{set_id}_1K-PNG_Color.png").convert("RGB")
    alpha = Image.open(d / f"{set_id}_1K-PNG_Opacity.png").convert("L")
    nrm = Image.open(d / f"{set_id}_1K-PNG_NormalDX.png").convert("RGB")
    cols, rows = grid
    w, h = col.size
    out = []
    for r in range(rows):
        for c in range(cols):
            box = (c * w // cols, r * h // rows, (c + 1) * w // cols, (r + 1) * h // rows)
            a = alpha.crop(box)
            bb = a.point(lambda v: 255 if v > 64 else 0).getbbox()
            if not bb:
                continue
            bb = (bb[0] + box[0], bb[1] + box[1], bb[2] + box[0], bb[3] + box[1])
            out.append((col.crop(bb), alpha.crop(bb), nrm.crop(bb)))
    return out


def rotate_normal(img, deg):
    """Turn a DirectX normal map's xy by `deg` (counter-clockwise on screen), then the image itself."""
    a = np.asarray(img, np.float32) / 127.5 - 1.0
    t = math.radians(deg)
    x, y = a[..., 0], -a[..., 1]  # DX: green is y down; make it y up
    xr = x * math.cos(t) - y * math.sin(t)
    yr = x * math.sin(t) + y * math.cos(t)
    a = np.stack([xr, -yr, a[..., 2]], -1)
    turned = Image.fromarray(np.clip((a + 1.0) * 127.5, 0, 255).astype(np.uint8))
    return turned.rotate(deg, resample=Image.BICUBIC, expand=True, fillcolor=(128, 128, 255))


def twig_points(x, y, heading, length, bend, steps=24):
    """A twig from (x, y) (y down) setting off at `heading` degrees (ccw from +x), turning `bend` degrees over its
    length; returns its points."""
    pts = [(x, y)]
    for i in range(steps):
        h = math.radians(heading + bend * (i + 0.5) / steps)
        x += math.cos(h) * length / steps
        y -= math.sin(h) * length / steps
        pts.append((x, y))
    return pts


def make(name, raw, rng):
    set_id, grid, count, length, gain, sway, droop = SPECIES[name]
    src = leaves(raw, set_id, grid)
    colour = Image.new("RGBA", (SIZE, SIZE), (0, 0, 0, 0))
    normal = Image.new("RGB", (SIZE, SIZE), (128, 128, 255))
    # A branched spray that fills the square (the far LODs draw it as a plain quad, so empty sheet is fill
    # paid for nothing): the main shoot from the bottom centre, and two pairs of side shoots leaving it
    # alternately, the upper pair shorter. Birch's side shoots arch over and hang (droop).
    main = twig_points(SIZE / 2, SIZE - 1, 90 + rng.uniform(-4, 4), SIZE * (0.90 - droop * 0.5), sway * 60)
    twigs = [(main, 1.0, 9)]
    for t, side, frac in ((0.26, 1, 0.55), (0.38, -1, 0.55), (0.56, 1, 0.38), (0.66, -1, 0.38)):
        bx, by = main[int(t * (len(main) - 1))]
        heading = 90 + side * rng.uniform(44, 56)
        bend = -side * 25 - side * droop * 260
        twigs.append((twig_points(bx, by, heading, SIZE * frac, bend), frac, 6))
    draw = ImageDraw.Draw(colour)
    for pts, frac, width in twigs:
        for i in range(len(pts) - 1):
            w = width * (1.0 - 0.6 * i / len(pts))
            draw.line([pts[i], pts[i + 1]], fill=(74, 58, 44, 255), width=max(int(round(w)), 2))
    total = sum(frac for _p, frac, _w in twigs)
    for pts, frac, _w in twigs:
        n = max(3, int(round(count * frac / total)))
        for k in range(n):
            t = 0.2 + 0.8 * k / max(n - 1, 1)
            i = min(int(t * (len(pts) - 1)), len(pts) - 2)
            (x0, y0), (x1, y1) = pts[i], pts[i + 1]
            heading = math.degrees(math.atan2(-(y1 - y0), x1 - x0))  # twig direction, ccw from +x
            side = 1 if k % 2 == 0 else -1
            angle = heading - 90 + side * rng.uniform(38, 62)  # leaf tip direction relative to "up"
            if k == n - 1:
                angle = heading - 90  # the terminal leaf continues the twig
            c, a, nm = src[rng.integers(len(src))]
            scale = length * SIZE * (1.0 - 0.3 * t) * rng.uniform(0.85, 1.1) / c.size[1]
            size = (max(int(c.size[0] * scale), 4), max(int(c.size[1] * scale), 4))
            c, a, nm = c.resize(size, Image.LANCZOS), a.resize(size, Image.LANCZOS), nm.resize(size, Image.LANCZOS)
            rgb = np.asarray(c, np.float32) * np.array(gain, np.float32) * rng.uniform(0.9, 1.05)
            c = Image.fromarray(np.clip(rgb, 0, 255).astype(np.uint8))
            rgba = c.copy()
            rgba.putalpha(a)
            rgba = rgba.rotate(angle, resample=Image.BICUBIC, expand=True)
            nr = rotate_normal(nm, angle)
            ar = a.rotate(angle, resample=Image.BICUBIC, expand=True)
            # the stem (bottom centre of the unrotated leaf) goes to the twig point
            th = math.radians(angle)
            sx = (size[1] / 2.0) * math.sin(th)
            sy = (size[1] / 2.0) * math.cos(th)
            px = int(x0 - (rgba.size[0] / 2 + sx))
            py = int(y0 - (rgba.size[1] / 2 + sy))
            colour.paste(rgba, (px, py), rgba)
            normal.paste(nr, (px, py), ar)
    out = OUT_SIZE[name]
    colour.resize((out, out), Image.LANCZOS).save(OUT / f"{name}_spray.png", optimize=True)
    normal.resize((out, out), Image.LANCZOS).save(OUT / f"{name}_spray_normal.png", optimize=True)
    print(name, set_id, count)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--raw", type=Path, default=Path("D:/OpenPoseidonAssets/ambientcg"))
    ap.add_argument("--seed", type=int, default=11)
    ap.add_argument("--only", default="", help="one species (the others' sheets are left as they are)")
    args = ap.parse_args()
    for i, name in enumerate(SPECIES):
        if not args.only or name == args.only:
            make(name, args.raw, np.random.default_rng(args.seed + i))


if __name__ == "__main__":
    main()
