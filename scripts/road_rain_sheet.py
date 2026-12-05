"""ROAD-WEAR / RAIN-WET A/B sheets: OFF | ON per pose, side by side, with red boxes round the regions that differ.

    python scripts/road_rain_sheet.py <off_dir> <on_dir> <out.jpg> "<title>" [pose ...] [--thr 18] [--min 4] [--labels A,B] [--stats]

Pose names are the capture's frame names without the index prefix (000_road5m.png -> road5m); default: every
frame present in both. Boxes: |ON - OFF| luminance, blurred, above --thr (0..255), connected regions over ~0.2 % of
the frame. --stats prints the mean absolute difference per pose (the no-regression control).
"""
import glob
import os
import sys

import numpy as np
from PIL import Image, ImageDraw, ImageFilter, ImageFont


def frames(d):
    out = {}
    for f in glob.glob(os.path.join(d, '*.png')):
        b = os.path.basename(f)[:-4]
        out[b.split('_', 1)[1] if '_' in b else b] = f
    return out


MIN_CELLS = 4


def boxes(a, b, thr):
    la = np.asarray(a.convert('L').filter(ImageFilter.GaussianBlur(3)), dtype=np.float32)
    lb = np.asarray(b.convert('L').filter(ImageFilter.GaussianBlur(3)), dtype=np.float32)
    m = np.abs(la - lb) > thr
    h, w = m.shape
    cs = 16
    g = m[: h // cs * cs, : w // cs * cs].reshape(h // cs, cs, w // cs, cs).mean(axis=(1, 3)) > 0.15
    seen = np.zeros_like(g)
    out = []
    for y in range(g.shape[0]):
        for x in range(g.shape[1]):
            if g[y, x] and not seen[y, x]:
                st = [(y, x)]
                seen[y, x] = True
                ys, xs = [], []
                while st:
                    cy, cx = st.pop()
                    ys.append(cy)
                    xs.append(cx)
                    for dy in (-1, 0, 1):
                        for dx in (-1, 0, 1):
                            ny, nx = cy + dy, cx + dx
                            if 0 <= ny < g.shape[0] and 0 <= nx < g.shape[1] and g[ny, nx] and not seen[ny, nx]:
                                seen[ny, nx] = True
                                st.append((ny, nx))
                if len(ys) >= MIN_CELLS:
                    out.append((min(xs) * cs, min(ys) * cs, (max(xs) + 1) * cs, (max(ys) + 1) * cs))
    return out


def main():
    args = [a for a in sys.argv[1:]]
    thr = 18.0
    stats = '--stats' in args
    if stats:
        args.remove('--stats')
    global MIN_CELLS
    labels = ('OFF', 'ON')
    if '--labels' in args:
        i = args.index('--labels')
        labels = tuple(args[i + 1].split(',', 1))
        del args[i : i + 2]
    if '--min' in args:
        i = args.index('--min')
        MIN_CELLS = int(args[i + 1])
        del args[i : i + 2]
    if '--thr' in args:
        i = args.index('--thr')
        thr = float(args[i + 1])
        del args[i : i + 2]
    off_dir, on_dir, out, title = args[:4]
    poses = args[4:]
    fo, fn = frames(off_dir), frames(on_dir)
    if not poses:
        poses = [p for p in sorted(fo, key=lambda k: fo[k]) if p in fn]
    try:
        font = ImageFont.truetype('arial.ttf', 22)
        big = ImageFont.truetype('arialbd.ttf', 26)
    except OSError:
        font = big = ImageFont.load_default()
    W, H = 960, 540
    sheet = Image.new('RGB', (2 * W + 30, 60 + len(poses) * (H + 40)), (24, 24, 24))
    d = ImageDraw.Draw(sheet)
    d.text((10, 14), title, fill=(255, 255, 255), font=big)
    for i, p in enumerate(poses):
        a = Image.open(fo[p]).convert('RGB')
        b = Image.open(fn[p]).convert('RGB')
        if stats:
            diff = np.abs(np.asarray(a, dtype=np.float32) - np.asarray(b, dtype=np.float32)).mean()
            print(f'{p}: mean |diff| {diff:.2f} / 255')
        bx = boxes(a, b, thr)
        sx, sy = W / a.width, H / a.height
        y0 = 60 + i * (H + 40)
        for j, (im, lab) in enumerate(((a, labels[0]), (b, labels[1]))):
            t = im.resize((W, H))
            td = ImageDraw.Draw(t)
            for (x0, y0b, x1, y1) in bx:
                td.rectangle((x0 * sx, y0b * sy, x1 * sx, y1 * sy), outline=(255, 30, 30), width=3)
            sheet.paste(t, (10 + j * (W + 10), y0 + 30))
            d.text((10 + j * (W + 10), y0 + 4), f'{p}  {lab}', fill=(230, 230, 230), font=font)
    sheet.save(out, quality=88)
    print(out)


if __name__ == '__main__':
    main()
