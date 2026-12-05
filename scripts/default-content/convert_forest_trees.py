"""Convert the raw CC0 downloads into @OP_ForestTrees' committed source textures (the development guidelines 1g).

Raw downloads stay in D:\\OpenPoseidonAssets\\polyhaven\\<asset>\\ and D:\\OpenPoseidonAssets\\ambientcg\\<id>\\ (2K PNGs
from api.polyhaven.com / ambientcg.com, never in git); this writes 1K game-ready textures to
content/default-packs/forest-trees/source/textures:

- barks (+ _normal), all real photo scans with their displacement (TREES-QUALITY, 2026-11-07; before, fir and pine
  used the low-detail bark of Poly Haven's tree MODELS):
    fir_bark   ambientCG Bark014 (fir: grey-brown scaled bark)
    pine_bark  Poly Haven pine_bark (Scots-pine plates)
    beech_bark Poly Haven tree_bark_03 (grey bark with lichen, the reference trunks)
    oak_bark   Poly Haven bark_brown_02 (deep oak ridges)
  The albedo is darkened in the scan's crevices (its displacement, a baked cavity): the relief reads under flat
  forest light, and BARK-POM -- which marches the albedo's luminance as height -- finds the scan's real relief.
  Normal maps are DirectX layout (the engine's _nohq reads G = y down).
- fir_spray (+ _normal): one fir twig cut from Poly Haven fir_tree_01's twig atlas, alpha from its alpha map, stem at
  the bottom, the way `PoseidonTools tree generate --leaf-texture` wants a sheet;
- oak_spray_normal: a normal map for ez-tree's oak sheet (MIT), from its leaf luminance (veins sunk), edges raised.
The broadleaf sprays come from make_leaf_sprays.py, the birch bark from make_birch_bark.py.

    python convert_forest_trees.py [--raw D:/OpenPoseidonAssets/polyhaven] [--acg D:/OpenPoseidonAssets/ambientcg]
"""

import argparse
from pathlib import Path

import numpy as np
from PIL import Image

ROOT = Path(__file__).resolve().parents[2]
OUT = ROOT / "content/default-packs/forest-trees/source/textures"
EZ_LEAVES = ROOT / "content/default-packs/visual/third-party/ez-tree/leaves"

# Twig crop in the 2K atlas (x0, y0, x1, y1): the large spray bottom left of centre, stem at the bottom.
FIR_SPRAY_BOX = (628, 812, 1316, 1600)
SATURATION_CUT = 0.45

# name: (colour, normal DX, displacement, cavity strength, colour gain (r, g, b))
BARKS = {
    "fir_bark": ("acg:Bark014/Bark014_2K-PNG_Color", "acg:Bark014/Bark014_2K-PNG_NormalDX",
                 "acg:Bark014/Bark014_2K-PNG_Displacement", 0.35, (1.1, 1.1, 1.1)),
    "pine_bark": ("ph:pine_bark/pine_bark_diff_2k", "ph:pine_bark/pine_bark_nor_dx_2k", "ph:pine_bark/pine_bark_disp_2k",
                  0.35, (1.18, 1.12, 1.08)),
    "beech_bark": ("ph:tree_bark_03/tree_bark_03_diff_2k", "ph:tree_bark_03/tree_bark_03_nor_dx_2k",
                   "ph:tree_bark_03/tree_bark_03_disp_2k", 0.35, (0.92, 0.92, 0.92)),
    # hornbeam: smooth, grey, a little green (TREES-QUALITY round 2)
    "hornbeam_bark": ("acg:Bark005/Bark005_2K-PNG_Color", "acg:Bark005/Bark005_2K-PNG_NormalDX",
                      "acg:Bark005/Bark005_2K-PNG_Displacement", 0.3, (1.75, 1.7, 1.75)),
    "oak_bark": ("ph:bark_brown_02/bark_brown_02_diff_2k", "ph:bark_brown_02/bark_brown_02_nor_dx_2k",
                 "ph:bark_brown_02/bark_brown_02_disp_2k", 0.6, (1.0, 1.0, 1.0)),
}


def raw(spec, args):
    kind, rel = spec.split(":", 1)
    return (args.acg if kind == "acg" else args.raw) / (rel + ".png")


def convert_bark(name, spec, args):
    colour, normal, disp, cavity, gain = spec
    c = np.asarray(Image.open(raw(colour, args)).convert("RGB").resize((1024, 1024), Image.LANCZOS), np.float32) / 255
    d = np.asarray(Image.open(raw(disp, args)).convert("L").resize((1024, 1024), Image.LANCZOS), np.float32) / 255
    lo, hi = np.percentile(d, [2, 98])
    d = np.clip((d - lo) / max(hi - lo, 1e-3), 0, 1)
    c = c * (1.0 - cavity + cavity * d ** 0.8)[..., None] * np.array(gain, np.float32)
    # the scans' red-brown reads orange in game light (first capture 2026-11-07): halfway to grey-brown
    grey = (c @ np.array([0.3, 0.59, 0.11], np.float32))[..., None] * np.array([1.0, 0.95, 0.88], np.float32)
    c = c * (1.0 - SATURATION_CUT) + grey * SATURATION_CUT
    Image.fromarray((np.clip(c, 0, 1) * 255).astype(np.uint8)).save(OUT / f"{name}.jpg", quality=92)
    Image.open(raw(normal, args)).convert("RGB").resize((1024, 1024), Image.LANCZOS).save(
        OUT / f"{name}_normal.jpg", quality=95)
    print(name)


def oak_spray_normal():
    im = np.asarray(Image.open(EZ_LEAVES / "oak.png").convert("RGBA"), np.float32) / 255
    lum = im[..., :3] @ np.array([0.3, 0.59, 0.11], np.float32)
    a = im[..., 3]
    h = lum * 0.6 + a * 0.4  # veins (dark) sunk, the leaf body raised over the cut-out
    hx = (np.roll(h, -1, 1) - np.roll(h, 1, 1)) * 2.5
    hy = (np.roll(h, -1, 0) - np.roll(h, 1, 0)) * 2.5
    nz = 1.0 / np.sqrt(hx * hx + hy * hy + 1.0)
    nrm = np.stack([-hx * nz, hy * nz, nz], -1) * 0.5 + 0.5
    Image.fromarray((np.clip(nrm, 0, 1) * 255).astype(np.uint8)).save(OUT / "oak_spray_normal.png", optimize=True)
    print("oak_spray_normal")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--raw", type=Path, default=Path("D:/OpenPoseidonAssets/polyhaven"))
    ap.add_argument("--acg", type=Path, default=Path("D:/OpenPoseidonAssets/ambientcg"))
    args = ap.parse_args()
    OUT.mkdir(parents=True, exist_ok=True)

    for name, spec in BARKS.items():
        convert_bark(name, spec, args)

    d = args.raw / "fir_tree_01"
    diff = Image.open(d / "fir_tree_01_twig_diff_2k.png").convert("RGB").crop(FIR_SPRAY_BOX)
    alpha = Image.open(d / "fir_tree_01_twig_alpha_2k.png").convert("L").crop(FIR_SPRAY_BOX)
    normal = Image.open(d / "fir_tree_01_twig_nor_dx_2k.png").convert("RGB").crop(FIR_SPRAY_BOX)
    spray = diff.copy()
    spray.putalpha(alpha)
    spray.resize((512, 512), Image.LANCZOS).save(OUT / "fir_spray.png", optimize=True)
    normal.resize((512, 512), Image.LANCZOS).save(OUT / "fir_spray_normal.png", optimize=True)
    print("fir_spray")
    oak_spray_normal()


if __name__ == "__main__":
    main()
