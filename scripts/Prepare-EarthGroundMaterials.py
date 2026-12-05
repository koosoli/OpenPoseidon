# SPDX-License-Identifier: GPL-3.0-or-later
# Portions ported from FableFlight (c) 2026 Rolandjg, MIT; see THIRD_PARTY_NOTICES.md
"""FABLEFLIGHT WP2: the Whole World ground-material atlas (assets/earth/ground/earth_ground_layers.png).

Each CC0 scan is reduced to what the satellite photo does not already carry -- its structure below the
photo's texel -- the way FableFlight's materials.rs prepares its scans: every texel of the colour map is
divided, per channel and in linear light, by a wide blur of the map (wrapping, so the tile stays seamless).
The result has mean 1 everywhere: multiplied onto the photo it adds grain, stones and blades without
changing the photo's colour seen from a distance (the plan's mean-preserving rule). The cavity (AO) map is
normalised the same way. Every layer ships colour detail + height + normal + cavity (owner rule: always ship
normal maps; parallax on every relief surface).

Atlas 2048 x 2048, tiles of 512 x 512, 4 columns:
  rows 0 and 2: RGB = colour detail / 2 (linear; 0.5 = no change), A = height (0..1)
  rows 1 and 3: RG = tangent normal x, y (OpenGL, +y = north) * 0.5 + 0.5, B = cavity / 2, A = 1
  layer i at column i % 4, rows 2 * (i // 4) and 2 * (i // 4) + 1.
Layers: 0 grass (polyhaven leafy_grass), 1 soil (farm_soil), 2 rock (rocks_ground_02), 3 asphalt
(asphalt_02), 4 sand (sand_01), 5 forest floor (forest_leaves_02), 6 paving (cobblestone_floor_08); 5 and 6 are
EARTH-GROUND2's. Column 3 of rows 2..3 is flat (detail 0.5, height 0.5): the engine writes the class maps there.

Sources are read from D:\\OpenPoseidonAssets\\polyhaven (owner rule: asset index first, no runtime downloads).

    python scripts/Prepare-EarthGroundMaterials.py [--source D:/OpenPoseidonAssets/polyhaven] [--out assets/earth/ground]
"""
import argparse
import json
import pathlib

import numpy as np
from PIL import Image

TILE = 512
LAYERS = [  # (name, polyhaven set, colour map suffix, height map suffix)
    ("grass", "leafy_grass", "diff", "disp"),
    ("soil", "farm_soil", "diff", "disp"),
    ("rock", "rocks_ground_02", "col", "height"),
    ("asphalt", "asphalt_02", "diff", "disp"),
    ("sand", "sand_01", "diff", "disp"),
    # EARTH-GROUND2 (WGR_EARTH_GROUND2=1): forest floor and paving, chosen by the land cover
    ("forest_floor", "forest_leaves_02", "diffuse", "disp"),
    ("paving", "cobblestone_floor_08", "diff", "disp"),
]


def load(path, mode):
    im = Image.open(path)
    if im.mode in ("I;16", "I;16B", "I"):
        a = np.asarray(im, dtype=np.float64)
        a = a / max(a.max(), 1.0)
        im = Image.fromarray((a * 65535).astype(np.uint16))
        im = im.resize((TILE, TILE), Image.LANCZOS)
        return np.asarray(im, dtype=np.float64) / 65535.0
    im = im.convert(mode).resize((TILE, TILE), Image.LANCZOS)
    return np.asarray(im, dtype=np.float64) / 255.0


def srgb_to_linear(c):
    return np.where(c <= 0.04045, c / 12.92, ((c + 0.055) / 1.055) ** 2.4)


def wrap_blur(a, radius, passes=3):
    """Separable box blur with wrap-around, three passes (close to a Gaussian); keeps the tile seamless."""
    out = a.copy()
    k = 2 * radius + 1
    for _ in range(passes):
        for axis in (0, 1):
            c = np.cumsum(np.concatenate([np.take(out, range(-radius - 1, 0), axis=axis), out,
                                          np.take(out, range(0, radius), axis=axis)], axis=axis), axis=axis)
            hi = np.take(c, range(k, k + out.shape[axis]), axis=axis)
            lo = np.take(c, range(0, out.shape[axis]), axis=axis)
            out = (hi - lo) / k
    return out


def layer(source, name, folder, col, height):
    d = source / folder
    colour = srgb_to_linear(load(d / f"{folder}_{col}_2k.png", "RGB"))
    detail = colour / np.maximum(wrap_blur(colour, TILE // 16), 1e-3)
    for _ in range(4):  # clipping the brightest specks lowers the mean: put it back to 1
        detail = np.clip(detail / detail.reshape(-1, 3).mean(0), 0.0, 2.0)
    h = load(d / f"{folder}_{height}_2k.png", "L")
    if h.ndim == 3:
        h = h[..., 0]
    h = (h - h.min()) / max(h.max() - h.min(), 1e-6)
    n = load(d / f"{folder}_nor_gl_2k.png", "RGB")
    ao = load(d / f"{folder}_ao_2k.png", "L")
    if ao.ndim == 3:
        ao = ao[..., 0]
    cavity = np.clip(ao / np.maximum(wrap_blur(ao, TILE // 16), 1e-3), 0.0, 2.0)
    top = np.dstack([detail * 0.5, h])
    bottom = np.dstack([n[..., 0], n[..., 1], cavity * 0.5, np.ones_like(h)])
    stats = {"layer": name, "source": f"polyhaven/{folder} (CC0)", "detail_mean": [round(float(x), 4) for x in detail.reshape(-1, 3).mean(0)],
             "cavity_mean": round(float(cavity.mean()), 4)}
    return top, bottom, stats


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--source", default="D:/OpenPoseidonAssets/polyhaven")
    ap.add_argument("--out", default=str(pathlib.Path(__file__).resolve().parent.parent / "assets/earth/ground"))
    args = ap.parse_args()
    source, out = pathlib.Path(args.source), pathlib.Path(args.out)
    out.mkdir(parents=True, exist_ok=True)
    atlas = np.zeros((4 * TILE, 4 * TILE, 4))
    atlas[..., 0:3] = 0.5
    atlas[..., 3] = 0.5
    for r in (1, 3):  # flat normals, cavity 1
        atlas[r * TILE:(r + 1) * TILE, :, :] = (0.5, 0.5, 0.5, 1.0)
    manifest = []
    for i, (name, folder, col, height) in enumerate(LAYERS):
        top, bottom, stats = layer(source, name, folder, col, height)
        cx, ry = (i % 4) * TILE, 2 * (i // 4) * TILE
        atlas[ry:ry + TILE, cx:cx + TILE] = top
        atlas[ry + TILE:ry + 2 * TILE, cx:cx + TILE] = bottom
        manifest.append(stats)
        print(stats)
    Image.fromarray(np.clip(np.round(atlas * 255.0), 0, 255).astype(np.uint8)).save(out / "earth_ground_layers.png", optimize=True)
    (out / "earth_ground_layers.json").write_text(json.dumps({"tile": TILE, "columns": 4, "layers": manifest}, indent=1) + "\n")
    (out / "README.md").write_text(
        "# Whole World ground materials (FABLEFLIGHT WP2)\n\n"
        "`earth_ground_layers.png` is generated by `scripts/Prepare-EarthGroundMaterials.py` from Poly Haven scans,\n"
        "all CC0 1.0 (https://polyhaven.com/license): leafy_grass, farm_soil, rocks_ground_02 (Rob Tuytel),\n"
        "asphalt_02 (Rob Tuytel), sand_01 (Rob Tuytel), forest_leaves_02 and cobblestone_floor_08 (Rob Tuytel).\n"
        "Layout and normalisation are documented in the script.\n")


if __name__ == "__main__":
    main()
