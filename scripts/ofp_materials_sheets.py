"""OFP-MATERIALS A/B sheets: per shot, the arms side by side, red boxes where an arm differs from the first arm.

Usage: python scripts/ofp_materials_sheets.py --raw D:/OpenPoseidonAssets/captures/ofp-materials/raw \
           --out D:/OpenPoseidonAssets/captures/ofp-materials --world eden --arms off,ggx,ofp,full

The boxes: |arm - base| in linear-ish luminance, blurred over 8 px cells, cells above --threshold (0..255) grouped into
connected regions; each region of at least --min-cells cells gets a red rectangle (on the arm, not the base). The
mean absolute difference of the whole frame is printed under each arm.
"""

import argparse
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw


def boxes(diff: np.ndarray, cell: int, threshold: float, min_cells: int):
    h, w = diff.shape
    gh, gw = h // cell, w // cell
    g = diff[: gh * cell, : gw * cell].reshape(gh, cell, gw, cell).mean(axis=(1, 3))
    on = g > threshold
    seen = np.zeros_like(on)
    out = []
    for y in range(gh):
        for x in range(gw):
            if not on[y, x] or seen[y, x]:
                continue
            stack = [(y, x)]
            seen[y, x] = True
            ys, xs = [], []
            while stack:
                cy, cx = stack.pop()
                ys.append(cy)
                xs.append(cx)
                for ny in range(max(cy - 1, 0), min(cy + 2, gh)):
                    for nx in range(max(cx - 1, 0), min(cx + 2, gw)):
                        if on[ny, nx] and not seen[ny, nx]:
                            seen[ny, nx] = True
                            stack.append((ny, nx))
            if len(ys) >= min_cells:
                out.append((min(xs) * cell, min(ys) * cell, (max(xs) + 1) * cell, (max(ys) + 1) * cell))
    return out


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--raw", type=Path, required=True)
    ap.add_argument("--out", type=Path, required=True)
    ap.add_argument("--world", default="eden")
    ap.add_argument("--arms", default="off,ggx,ofp,full")
    ap.add_argument("--threshold", type=float, default=6.0)
    ap.add_argument("--min-cells", type=int, default=3)
    ap.add_argument("--scale", type=float, default=0.5)
    a = ap.parse_args()
    arms = a.arms.split(",")
    base_dir = a.raw / f"{a.world}-{arms[0]}"
    shots = sorted(p.stem for p in base_dir.rglob("*.png") if not p.stem.startswith("bench"))
    a.out.mkdir(parents=True, exist_ok=True)
    report = []
    for shot in shots:
        imgs = []
        for arm in arms:
            hits = list((a.raw / f"{a.world}-{arm}").rglob(f"{shot}.png"))
            imgs.append(Image.open(hits[0]).convert("RGB") if hits else None)
        if imgs[0] is None:
            continue
        base = np.asarray(imgs[0], np.float32)
        w, h = imgs[0].size
        tw, th = int(w * a.scale), int(h * a.scale)
        sheet = Image.new("RGB", (tw * len(arms), th + 22), (20, 20, 20))
        draw = ImageDraw.Draw(sheet)
        for i, (arm, im) in enumerate(zip(arms, imgs)):
            if im is None:
                draw.text((i * tw + 6, th + 4), f"{arm}: missing", fill=(255, 80, 80))
                continue
            tile = im.copy()
            label = arm
            if i > 0 and im.size == imgs[0].size:
                cur = np.asarray(im, np.float32)
                diff = np.abs(cur - base).mean(axis=2)
                mad = float(diff.mean())
                td = ImageDraw.Draw(tile)
                bx = boxes(diff, 8, a.threshold, a.min_cells)
                for b in bx:
                    td.rectangle(b, outline=(255, 0, 0), width=3)
                label = f"{arm}  mean |d| {mad:.2f}/255  boxes {len(bx)}"
                report.append(f"{a.world} {shot} {arm}: mean|d| {mad:.2f} boxes {len(bx)}")
            sheet.paste(tile.resize((tw, th), Image.LANCZOS), (i * tw, 0))
            draw.text((i * tw + 6, th + 4), label, fill=(235, 235, 235))
        sheet.save(a.out / f"{a.world}_{shot}.png", optimize=True)
        print(a.out / f"{a.world}_{shot}.png")
    (a.out / f"{a.world}_diff.txt").write_text("\n".join(report) + "\n")
    print("\n".join(report))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
