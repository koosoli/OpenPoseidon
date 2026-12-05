"""Grade a converted ground set's albedo to a target mean colour (per channel, in linear light), keeping its structure.

Usage: python scripts/default-content/grade_ground_set.py <set> <R> <G> <B>   (target mean, sRGB 0..255)
Works in place on content/default-packs/visual/source/ground-pbr/<set>_co.jpg. Run it on a fresh import: the
gain is relative to the file's current mean, so a second run just re-targets.
"""
import sys

import numpy as np
from PIL import Image

D = "content/default-packs/visual/source/ground-pbr"
if "--dir" in sys.argv:
    i = sys.argv.index("--dir")
    D = sys.argv[i + 1]
    del sys.argv[i:i + 2]
path = f"{D}/{sys.argv[1]}_co.jpg"
target = np.array([float(v) for v in sys.argv[2:5]]) / 255.0


def lin(v):
    return np.where(v <= 0.04045, v / 12.92, ((v + 0.055) / 1.055) ** 2.4)


def srgb(v):
    return np.where(v <= 0.0031308, v * 12.92, 1.055 * np.power(np.maximum(v, 0), 1 / 2.4) - 0.055)


img = np.asarray(Image.open(path).convert("RGB"), np.float32) / 255.0
cur = lin(img).reshape(-1, 3).mean(0)
gain = lin(target) / np.maximum(cur, 1e-6)
out = np.clip(srgb(np.clip(lin(img) * gain, 0, 1)) * 255.0 + 0.5, 0, 255).astype(np.uint8)
Image.fromarray(out).save(path, quality=93, subsampling=0)
print(sys.argv[1], "mean sRGB", (out.reshape(-1, 3).mean(0)).round(1), "gain", gain.round(2))
