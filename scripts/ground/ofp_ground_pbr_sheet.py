"""OFP-GROUND-PBR A/B sheets: per pose, the off arm, the on arm and their difference amplified.

    python ofp_ground_pbr_sheet.py <off dir> <on dir> <out prefix> [--gain 8] [--per 4]

Each arm dir holds the capture's PNGs (any depth; matched by file name). Writes <out prefix>-N.png sheets of --per
poses each and prints, per pose, the mean / 99th-percentile absolute difference (0..255) and the mean luminance
change (a beige wash shows as a large positive mean).
"""
import argparse
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("off", type=Path)
    ap.add_argument("on", type=Path)
    ap.add_argument("out")
    ap.add_argument("--gain", type=float, default=8.0)
    ap.add_argument("--per", type=int, default=4)
    ap.add_argument("--width", type=int, default=640)
    a = ap.parse_args()
    off = {p.name: p for p in a.off.rglob("*.png")}
    on = {p.name: p for p in a.on.rglob("*.png")}
    names = sorted(set(off) & set(on))
    rows = []
    for n in names:
        x = np.asarray(Image.open(off[n]).convert("RGB"), np.float32)
        y = np.asarray(Image.open(on[n]).convert("RGB"), np.float32)
        if x.shape != y.shape:
            continue
        d = np.abs(y - x)
        lum = np.array([0.2126, 0.7152, 0.0722], np.float32)
        dl = float(((y - x) @ lum).mean())
        st = f"{n}: mean |d| {d.mean():.2f}  p99 {np.percentile(d.max(axis=2), 99):.1f}  mean dLum {dl:+.2f}"
        print(st)
        amp = np.clip(d * a.gain, 0, 255)
        rows.append((n, x, y, amp, st))
    w = a.width
    for k in range(0, len(rows), a.per):
        chunk = rows[k:k + a.per]
        h = int(w * chunk[0][1].shape[0] / chunk[0][1].shape[1])
        sheet = Image.new("RGB", (w * 3, (h + 18) * len(chunk)), (20, 20, 20))
        dr = ImageDraw.Draw(sheet)
        for i, (n, x, y, amp, st) in enumerate(chunk):
            for j, im in enumerate((x, y, amp)):
                sheet.paste(Image.fromarray(im.astype(np.uint8)).resize((w, h), Image.LANCZOS), (j * w, i * (h + 18) + 18))
            dr.text((4, i * (h + 18) + 3), f"OFF (before) | ON (OFP-GROUND-PBR) | |ON-OFF| x{a.gain:g}    {st}", fill=(255, 255, 0))
        out = Path(f"{a.out}-{k // a.per + 1}.png")
        sheet.save(out)
        print(out)


if __name__ == "__main__":
    main()
