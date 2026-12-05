"""A/B PSNR of two screenshots over the whole frame and a crop (x0 y0 x1 y1), plus a side-by-side crop PNG.

  python scripts/psnr_crop.py a.png b.png out_side_by_side.png [x0 y0 x1 y1]
"""
import sys

import numpy as np
from PIL import Image


def psnr(a, b):
    d = a.astype(np.float64) - b.astype(np.float64)
    mse = (d * d).mean()
    return 99.0 if mse < 1e-9 else 10 * np.log10(255.0 * 255.0 / mse)


def main():
    a = Image.open(sys.argv[1]).convert("RGB")
    b = Image.open(sys.argv[2]).convert("RGB")
    out = sys.argv[3]
    box = tuple(int(v) for v in sys.argv[4:8]) if len(sys.argv) >= 8 else (0, 0, a.width, a.height)
    full = psnr(np.asarray(a), np.asarray(b))
    ca, cb = a.crop(box), b.crop(box)
    crop = psnr(np.asarray(ca), np.asarray(cb))
    side = Image.new("RGB", (ca.width * 2 + 8, ca.height), (255, 0, 255))
    side.paste(ca, (0, 0))
    side.paste(cb, (ca.width + 8, 0))
    side.save(out)
    print(f"full {full:.2f} dB  crop{box} {crop:.2f} dB  -> {out}")


main()
