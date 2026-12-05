"""Silver-birch bark for @OP_ForestTrees (FOREST-TREES broadleaf species): drawn over a CC0 photo bark.

Neither Poly Haven nor ambientCG has a CC0 birch bark, so it is composed (TREES-QUALITY, 2026-11-07; the owner's
reference: chalk-white trunks with black torn patches):
- the WHITE: a chalk-white base with a faint warm/grey mottle and fine horizontal peel lines, raised;
- LENTICELS: short black horizontal dashes, many, sunk;
- TORN PATCHES: large irregular black blotches, wider than tall, from a horizontally stretched noise threshold. Their
  inside is a real photo bark (ambientCG Bark007, CC0) darkened to near black, so the patches have the deep cracked
  relief of an old birch's fissures; their rim is a thin raised curl of peeled bark, a little brighter than the white.
The height field (white raised, lenticels and fissures sunk, the photo bark's own displacement inside the patches)
becomes the DirectX-layout normal map (G = y down), like the bark conversions next to it. The albedo is darkest in
the deepest fissures, so BARK-POM (which marches the albedo's luminance) reads the same relief. Every feature wraps.

    python make_birch_bark.py [--size 1024] [--seed 7] [--acg D:/OpenPoseidonAssets/ambientcg]
writes content/default-packs/forest-trees/source/textures/birch_bark.jpg and birch_bark_normal.jpg.
"""

import argparse
from pathlib import Path

import numpy as np
from PIL import Image

ROOT = Path(__file__).resolve().parents[2]
OUT = ROOT / "content/default-packs/forest-trees/source/textures"


def tiled_noise(rng, size, cells_x, cells_y=None):
    """Smooth value noise that wraps: a random grid upsampled bicubically on a torus (cells_y rows)."""
    cells_y = cells_y or cells_x
    g = rng.random((cells_y, cells_x)).astype(np.float32)
    big = np.tile(g, (3, 3))
    img = Image.fromarray((big * 255).astype(np.uint8)).resize((size * 3, size * 3), Image.BICUBIC)
    return np.asarray(img, dtype=np.float32)[size:2 * size, size:2 * size] / 255.0


def stamp(field, cx, cy, rx, ry, depth):
    """Sink a soft ellipse (wrapping) into the height field."""
    n = field.shape[0]
    ys = np.arange(-int(ry) - 2, int(ry) + 3)
    xs = np.arange(-int(rx) - 2, int(rx) + 3)
    yy, xx = np.meshgrid(ys, xs, indexing="ij")
    d = (xx / max(rx, 0.5)) ** 2 + (yy / max(ry, 0.5)) ** 2
    w = np.clip(1.0 - d, 0.0, 1.0) ** 0.6
    rows = (int(cy) + ys) % n
    cols = (int(cx) + xs) % n
    field[np.ix_(rows, cols)] = np.minimum(field[np.ix_(rows, cols)], 1.0 - depth * w)


def blur_wrap(a, r):
    """Box blur, wrapping, radius r (three passes ~ gaussian)."""
    for _ in range(3):
        for ax in (0, 1):
            a = sum(np.roll(a, k, ax) for k in range(-r, r + 1)) / (2 * r + 1)
    return a


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--size", type=int, default=1024)
    ap.add_argument("--seed", type=int, default=7)
    ap.add_argument("--acg", type=Path, default=Path("D:/OpenPoseidonAssets/ambientcg"))
    args = ap.parse_args()
    n = args.size
    s = n / 1024
    rng = np.random.default_rng(args.seed)

    # the photo bark for the fissures (tiles by itself; ambientCG maps are seamless)
    photo = Image.open(args.acg / "Bark007" / "Bark007_2K-PNG_Color.png").convert("L").resize((n, n), Image.LANCZOS)
    photo = np.asarray(photo, np.float32) / 255.0
    pdisp = Image.open(args.acg / "Bark007" / "Bark007_2K-PNG_Displacement.png").convert("L").resize((n, n),
                                                                                                   Image.LANCZOS)
    pdisp = np.asarray(pdisp, np.float32) / 255.0
    lo, hi = np.percentile(pdisp, [2, 98])
    pdisp = np.clip((pdisp - lo) / max(hi - lo, 1e-3), 0, 1)

    # torn patches: horizontally stretched noise (5 cells across, 30 down), thresholded, with a rough edge
    torn = tiled_noise(rng, n, 5, 30) * 0.65 + tiled_noise(rng, n, 16, 80) * 0.35
    torn += (tiled_noise(rng, n, 96, 256) - 0.5) * 0.16
    patch = np.clip((torn - 0.62) * 14.0, 0.0, 1.0)  # 1 = inside a black patch
    rim = np.clip(1.0 - np.abs(torn - 0.60) * 30.0, 0.0, 1.0) * (1 - patch)  # the curl just outside a patch

    height = np.ones((n, n), np.float32)
    dark = np.zeros((n, n), np.float32)
    # lenticels: short horizontal dashes, many small, some long
    for _ in range(int(1400 * s * s)):
        cx, cy = rng.random() * n, rng.random() * n
        rx = rng.uniform(5, 28) * s
        ry = rng.uniform(1.0, 2.8) * s
        depth = rng.uniform(0.35, 0.8)
        before = height.copy()
        stamp(height, cx, cy, rx, ry, depth)
        dark = np.maximum(dark, (before - height) / max(depth, 1e-3) * rng.uniform(0.6, 0.95))
    # fine peel lines on the white
    peel = tiled_noise(rng, n, 64)
    rows = (np.sin(np.linspace(0, 2 * np.pi * 70, n, endpoint=False))[:, None] * 0.5 + 0.5) ** 10
    height -= rows * 0.06 * peel
    # the patches sink 0.5 and carry the photo bark's relief; the rim is raised
    height = height * (1 - patch) + (0.5 * patch) * (0.35 + 0.65 * pdisp) + 0.0 * patch
    height += rim * 0.12
    height = blur_wrap(height, 1)

    mottle = tiled_noise(rng, n, 10) * 0.6 + tiled_noise(rng, n, 36) * 0.4
    white = np.stack([0.88 + 0.06 * mottle, 0.87 + 0.05 * mottle, 0.83 + 0.04 * mottle], -1)
    grey = tiled_noise(rng, n, 5, 14)
    white *= (1 - 0.22 * np.clip((grey - 0.55) * 3.0, 0, 1))[..., None]  # weathered grey bands
    black = np.array([0.07, 0.065, 0.06], np.float32)
    d = np.clip(dark, 0, 1)[..., None]
    col = white * (1 - d) + black * d
    # inside the patches: the photo bark, near black, its ridges a dark grey-brown
    fiss = (0.05 + 0.20 * photo * (0.3 + 0.7 * pdisp))[..., None] * np.array([1.0, 0.93, 0.85], np.float32)
    pm = patch[..., None]
    col = col * (1 - pm) + fiss * pm
    col = col * (1 + 0.06 * rim[..., None])
    col *= (0.9 + 0.1 * np.clip(height, 0, 1))[..., None]
    Image.fromarray((np.clip(col, 0, 1) * 255).astype(np.uint8)).save(OUT / "birch_bark.jpg", quality=92)

    # normal from the wrapped height gradient, DirectX layout (green = -dy)
    strength = 7.0 * s
    hx = (np.roll(height, -1, 1) - np.roll(height, 1, 1)) * 0.5 * strength * 1024 / n * n / 1024
    hy = (np.roll(height, -1, 0) - np.roll(height, 1, 0)) * 0.5 * strength
    nz = 1.0 / np.sqrt(hx * hx + hy * hy + 1.0)
    nrm = np.stack([-hx * nz, hy * nz, nz], -1) * 0.5 + 0.5
    Image.fromarray((np.clip(nrm, 0, 1) * 255).astype(np.uint8)).save(OUT / "birch_bark_normal.jpg", quality=95)
    print("birch_bark", n, f"patch {patch.mean():.2f}")


if __name__ == "__main__":
    main()
