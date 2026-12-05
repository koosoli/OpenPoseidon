"""CC0 photo textures for the procedural forest undergrowth (generate_undergrowth.py) into the committed, game-ready
source of @OP_ForestGround: content/default-packs/forest-ground/source/undergrowth/ (the development guidelines rule 1g: the raw
downloads stay in D:\\OpenPoseidonAssets, fetched by fetch_polyhaven.py and fetch_ambientcg.py).

    python fetch_polyhaven.py fern_02 nettle_plant pine_sapling_small --res 2k --maps Alpha twig_alpha
    python fetch_ambientcg.py ScatteredLeaves007
    python convert_undergrowth.py

Only the photographs are taken; every shape is made by generate_undergrowth.py. Writes, each 1024 a side unless noted,
as <name>.jpg (colour), <name>_alpha.jpg (coverage; none for bark) and <name>_normal.jpg (OpenGL, y up -- the pack
builder writes the engine's _nohq layout from it):

  fern     Poly Haven "Fern 02": its five photographed fronds, kept where they lie (generate_undergrowth.py FRONDS)
  sprigs   2 x 2 leafy sprigs COMPOSED here: single nettle leaves (Poly Haven "Nettle Plant") stamped along a drawn
           stem, alternating, smaller toward the tip, each leaf's normal turned with it
  bark     512 a side, Poly Haven "Pine Sapling Small" bark
  litter   2 x 2 patches of fallen leaves (ambientCG "ScatteredLeaves007"), each from another part of the photo and cut
           out by its own irregular outline, so no two litter cards share a shape or a repeat

Colours are graded at build time (build_forest_ground.py ALBEDO), not here.
"""

import argparse
import json
import math
import os
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw, ImageFilter

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
OUT = ROOT / "content/default-packs/forest-ground/source/undergrowth"
POLYHAVEN = Path(os.environ.get("OP_POLYHAVEN_ASSETS", r"D:\OpenPoseidonAssets\polyhaven"))
AMBIENTCG = Path(os.environ.get("OP_AMBIENTCG_ASSETS", r"D:\OpenPoseidonAssets\ambientcg"))
CREDITS = {
    "fern": dict(name="Fern 02", source="https://polyhaven.com/a/fern_02", licence="CC0 1.0"),
    "sprigs": dict(name="Nettle Plant", source="https://polyhaven.com/a/nettle_plant", licence="CC0 1.0"),
    "bark": dict(name="Pine Sapling Small", source="https://polyhaven.com/a/pine_sapling_small", licence="CC0 1.0"),
    "litter": dict(name="Scattered Leaves 007", source="https://ambientcg.com/view?id=ScatteredLeaves007",
                   licence="CC0 1.0"),
}


def load(path, mode="RGB", size=None):
    im = Image.open(path).convert(mode)
    if size:
        im = im.resize((size, size), Image.LANCZOS)
    return np.asarray(im, np.float32)


def dilate(rgb, cover):
    """Push-pull: the colour of covered texels spread into the clear ones, so mips do not pull leaf edges toward the
    photo's background."""
    rgb = rgb * cover[..., None]
    w = cover.copy()
    for radius in (2, 6, 16, 48):
        cb = np.asarray(Image.fromarray(np.clip(rgb, 0, 255).astype(np.uint8)).filter(ImageFilter.GaussianBlur(radius)),
                        np.float32)
        wb = np.asarray(Image.fromarray((w * 255).astype(np.uint8)).filter(ImageFilter.GaussianBlur(radius)),
                        np.float32) / 255
        fill = (w < 0.5) & (wb > 0.01)
        rgb[fill] = np.clip(cb[fill] / np.maximum(wb[fill, None], 1e-3), 0, 255)
        w = np.maximum(w, (wb > 0.01).astype(np.float32))
    return rgb


def save(out, name, rgb, alpha=None, normal=None):
    Image.fromarray(np.clip(rgb, 0, 255).astype(np.uint8)).save(out / f"{name}.jpg", quality=92)
    if alpha is not None:
        Image.fromarray(np.clip(alpha, 0, 255).astype(np.uint8)).save(out / f"{name}_alpha.jpg", quality=95)
    if normal is not None:
        Image.fromarray(np.clip(normal, 0, 255).astype(np.uint8)).save(out / f"{name}_normal.jpg", quality=95)


def fern(out):
    src = POLYHAVEN / "fern_02" / "textures"
    a = load(src / "fern_02_alpha_2k.jpg", "L", 1024) / 255
    rgb = dilate(load(src / "fern_02_diff_2k.jpg", "RGB", 1024), (a > 0.5).astype(np.float32))
    save(out, "fern", rgb, a * 255, load(src / "fern_02_nor_gl_2k.jpg", "RGB", 1024))


def leaves(rng):
    """The nettle photo's single leaves: (colour, alpha, normal) crops, each with its long axis measured."""
    from scipy import ndimage
    src = POLYHAVEN / "nettle_plant" / "textures"
    a = load(src / "nettle_plant_alpha_2k.jpg", "L") / 255
    c = load(src / "nettle_plant_diff_2k.jpg")
    n = load(src / "nettle_plant_nor_gl_2k.jpg")
    lab, count = ndimage.label(a > 0.5)
    out = []
    for i, sl in enumerate(ndimage.find_objects(lab)):
        h, w = sl[0].stop - sl[0].start, sl[1].stop - sl[1].start
        size = int((lab[sl] == i + 1).sum())
        # single leaves: not the plant's tangle of stems (one component spans most of the photo), not crumbs
        if not (20000 <= size <= 160000) or max(h, w) > 900:
            continue
        m = (lab[sl] == i + 1).astype(np.float32) * a[sl]
        ys, xs = np.nonzero(m > 0.5)
        cov = np.cov(np.stack([xs - xs.mean(), ys - ys.mean()]))
        evals, evecs = np.linalg.eigh(cov)
        axis = evecs[:, 1]
        # a leaf is green and not a sliver (the photo's stem pieces are brown streaks)
        mean = (c[sl] * (m > 0.5)[..., None]).reshape(-1, 3).sum(0) / max((m > 0.5).sum(), 1)
        if evals[1] > 9.0 * max(evals[0], 1e-6) or not (mean[1] > mean[0] * 1.05 and mean[1] > mean[2] * 1.3):
            continue
        out.append(dict(rgb=c[sl], alpha=m, nrm=n[sl], axis=math.degrees(math.atan2(-axis[1], axis[0]))))
    return out


def sprigs(out, seed=7):
    """2 x 2 sprigs (512 a side each): a drawn stem, leaves stamped along it."""
    rng = np.random.default_rng(seed)
    pool = leaves(rng)
    tile = 512
    rgb = np.zeros((2 * tile, 2 * tile, 3), np.float32)
    alpha = np.zeros((2 * tile, 2 * tile), np.float32)
    nrm = np.zeros((2 * tile, 2 * tile, 3), np.float32)
    nrm[...] = (128, 128, 255)
    stem_rgb = np.array([62, 52, 34], np.float32)
    for t in range(4):
        ox, oy = (t % 2) * tile, (t // 2) * tile
        # the stem: a gentle curve from the bottom centre up
        bend = rng.uniform(-0.25, 0.25)
        pts = [(ox + tile * (0.5 + bend * math.sin(math.pi * s) * 0.5), oy + tile * (0.97 - 0.9 * s))
               for s in np.linspace(0, 1, 24)]
        layer = Image.new("L", (2 * tile, 2 * tile))
        ImageDraw.Draw(layer).line(pts, fill=255, width=5)
        sa = np.asarray(layer, np.float32) / 255
        rgb = rgb * (1 - sa[..., None]) + stem_rgb * sa[..., None]
        alpha = np.maximum(alpha, sa)
        count = int(rng.integers(7, 11))
        for k in range(count):
            s = (k + 0.6) / (count + 0.4)
            px, py = pts[min(int(s * 23), 23)]
            leaf = pool[int(rng.integers(len(pool)))]
            side = 1 if k % 2 else -1
            # the leaf's axis out from the stem, leaning up, smaller toward the tip
            angle = 90 - side * rng.uniform(35, 70)
            turn = angle - leaf["axis"]
            scale = (0.55 - 0.25 * s) * tile / max(leaf["alpha"].shape)
            size = (max(int(leaf["alpha"].shape[1] * scale), 4), max(int(leaf["alpha"].shape[0] * scale), 4))
            def tf(img, m):
                return np.asarray(Image.fromarray(img).resize(size, Image.LANCZOS).rotate(turn, Image.BICUBIC, expand=True),
                                  np.float32)
            la = tf((leaf["alpha"] * 255).astype(np.uint8), "L") / 255
            lc = tf(leaf["rgb"].astype(np.uint8), "RGB")
            ln = tf(leaf["nrm"].astype(np.uint8), "RGB")
            # the tangent-space normal turns with the leaf (image y down, OpenGL normal y up)
            r = math.radians(turn)
            nx, ny = ln[..., 0] / 127.5 - 1, ln[..., 1] / 127.5 - 1
            ln = np.stack([(nx * math.cos(r) - ny * math.sin(r) + 1) * 127.5,
                           (nx * math.sin(r) + ny * math.cos(r) + 1) * 127.5, ln[..., 2]], -1)
            # the leaf's centre a little out from the stem, on its side
            cx = px + side * la.shape[1] * 0.32
            cy = py - la.shape[0] * 0.18
            x0, y0 = int(cx - la.shape[1] / 2), int(cy - la.shape[0] / 2)
            x1, y1 = x0 + la.shape[1], y0 + la.shape[0]
            # clip to the tile
            ax0, ay0, ax1, ay1 = max(x0, ox), max(y0, oy), min(x1, ox + tile), min(y1, oy + tile)
            if ax1 <= ax0 or ay1 <= ay0:
                continue
            sub = (slice(ay0 - y0, ay1 - y0), slice(ax0 - x0, ax1 - x0))
            w = la[sub][..., None]
            rgb[ay0:ay1, ax0:ax1] = rgb[ay0:ay1, ax0:ax1] * (1 - w) + lc[sub] * w
            nrm[ay0:ay1, ax0:ax1] = nrm[ay0:ay1, ax0:ax1] * (1 - w) + ln[sub] * w
            alpha[ay0:ay1, ax0:ax1] = np.maximum(alpha[ay0:ay1, ax0:ax1], la[sub])
    rgb = dilate(rgb, (alpha > 0.5).astype(np.float32))
    save(out, "sprigs", rgb, alpha * 255, nrm)


def bark(out):
    src = POLYHAVEN / "pine_sapling_small" / "textures"
    save(out, "bark", load(src / "pine_sapling_small_bark_diff_2k.jpg", "RGB", 512), None,
         load(src / "pine_sapling_small_bark_nor_gl_2k.jpg", "RGB", 512))


def blotch(rng, n=512):
    """An irregular, soft-edged outline (1 inside), from a noisy radius."""
    yy, xx = np.mgrid[0:n, 0:n] / (n - 1) * 2 - 1
    r = np.hypot(xx, yy)
    th = np.arctan2(yy, xx)
    edge = 0.72 + sum(rng.uniform(0.06, 0.16) / k * np.sin(k * th + rng.uniform(0, 6.3)) for k in range(2, 11))
    m = np.clip((edge - r) / 0.3, 0, 1)

    def noise(cells):
        g = (rng.random((cells, cells)) * 255).astype(np.uint8)
        return np.asarray(Image.fromarray(g).resize((n, n), Image.BICUBIC), np.float32) / 255

    # a ragged rim: leaves thin out toward it in clumps, not along a circle
    return np.clip(m * 1.8 - 0.55 * noise(n // 64) - 0.35 * noise(n // 16), 0, 1)


def litter(out, seed=11):
    src = AMBIENTCG / "ScatteredLeaves007"
    c = load(src / "ScatteredLeaves007_2K-JPG_Color.jpg")
    o = load(src / "ScatteredLeaves007_2K-JPG_Opacity.jpg", "L") / 255
    n = load(src / "ScatteredLeaves007_2K-JPG_NormalGL.jpg")
    rng = np.random.default_rng(seed)
    tile = 512
    rgb = np.zeros((2 * tile, 2 * tile, 3), np.float32)
    alpha = np.zeros((2 * tile, 2 * tile), np.float32)
    nrm = np.zeros((2 * tile, 2 * tile, 3), np.float32)
    for t in range(4):
        # a 1024-texel window of the (tiling) photo, from another place each time, halved
        x, y = (int(v) for v in rng.integers(0, 2048, 2))
        win = lambda img: np.roll(np.roll(img, -y, 0), -x, 1)[:1024, :1024]  # noqa: E731
        crop = lambda img, mode: np.asarray(Image.fromarray(win(img).astype(np.uint8)).resize((tile, tile), Image.LANCZOS),  # noqa: E731
                                            np.float32)
        oy, ox = (t // 2) * tile, (t % 2) * tile
        cover = crop(o * 255, "L") / 255 * blotch(rng, tile)
        rgb[oy:oy + tile, ox:ox + tile] = crop(c, "RGB")
        nrm[oy:oy + tile, ox:ox + tile] = crop(n, "RGB")
        alpha[oy:oy + tile, ox:ox + tile] = cover
    rgb = dilate(rgb, (alpha > 0.5).astype(np.float32))
    save(out, "litter", rgb, alpha * 255, nrm)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--out", type=Path, default=OUT)
    args = ap.parse_args()
    args.out.mkdir(parents=True, exist_ok=True)
    fern(args.out)
    sprigs(args.out)
    bark(args.out)
    litter(args.out)
    (args.out / "credits.json").write_text(json.dumps(CREDITS, indent=1) + "\n")
    print(f"convert_undergrowth: fern, sprigs, bark, litter -> {args.out}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
