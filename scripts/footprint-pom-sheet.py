"""FOOTPRINT-POM A/B sheet from scripts/Capture-FootprintPom.ps1 runs.

Left: the prints flat (today: footprint_pom off, same frame, same prints), right: pressed into the parallax
relief. A red box on both halves where the two differ most; terrain colour GPU ms of each window in the labels
(and of the compiled-out run, today's shader, when --base is given).

    python scripts/footprint-pom-sheet.py --run build/footprint-pom/on --base build/footprint-pom/off \
        --out D:/OpenPoseidonAssets/captures/footprint-pom/ab-sheet.jpg
"""
import argparse
import glob
import json
import os

import numpy as np
from PIL import Image, ImageDraw, ImageFont

ap = argparse.ArgumentParser()
ap.add_argument('--run', required=True)
ap.add_argument('--base', default='')
ap.add_argument('--out', required=True)
ap.add_argument('--width', type=int, default=1600)
ap.add_argument('--only', default='', help='comma list of shot names to keep (e.g. low_f_ruts); pose numbers stay those of the run')
a = ap.parse_args()


def summary(d):
    p = os.path.join(d, 'summary.json')
    if not d or not os.path.exists(p):
        return []
    s = json.load(open(p, encoding='utf-8-sig'))
    return s if isinstance(s, list) else [s]


run, base = summary(a.run), summary(a.base)


def window(rows, pose, dents):
    for r in rows:
        if int(r['pose']) == pose and str(r['dents']).startswith(dents):
            return r
    return None


shots = sorted(glob.glob(os.path.join(a.run, '*_off.png')))
font = ImageFont.load_default(size=15) if hasattr(ImageFont, 'load_default') else None
try:
    font = ImageFont.truetype('arial.ttf', 15)
    big = ImageFont.truetype('arialbd.ttf', 18)
except OSError:
    big = font
half = (a.width - 30) // 2
rows = []
for k, off_path in enumerate(shots, start=1):
    # the harness numbers every shot: the 'on' frame is the next number, same name
    name = os.path.basename(off_path)[4:-8]
    on_hits = glob.glob(os.path.join(a.run, f'*_{name}_on.png'))
    if not on_hits or (a.only and name not in a.only.split(',')):
        continue
    on_path = on_hits[0]
    A = Image.open(off_path).convert('RGB')
    B = Image.open(on_path).convert('RGB')
    # where the two differ most: mean |diff| over a 160 x 110 window (16 px blocks)
    d = np.abs(np.asarray(A, np.float32) - np.asarray(B, np.float32)).mean(axis=2)
    bs = 16
    h, w = d.shape[0] // bs, d.shape[1] // bs
    blk = d[:h * bs, :w * bs].reshape(h, bs, w, bs).mean(axis=(1, 3))
    kw, kh = 10, 7
    c = np.cumsum(np.cumsum(np.pad(blk, ((1, 0), (1, 0))), 0), 1)
    win = c[kh:, kw:] - c[:-kh, kw:] - c[kh:, :-kw] + c[:-kh, :-kw]
    y, x = np.unravel_index(np.argmax(win), win.shape)
    box = (x * bs, y * bs, (x + kw) * bs, (y + kh) * bs)
    s = half / A.width
    ra, rb = A.resize((half, int(A.height * s)), Image.LANCZOS), B.resize((half, int(B.height * s)), Image.LANCZOS)
    for im in (ra, rb):
        dr = ImageDraw.Draw(im)
        bx = [int(v * s) for v in box]
        for t in range(3):
            dr.rectangle([bx[0] - t, bx[1] - t, bx[2] + t, bx[3] + t], outline=(230, 20, 20))
    w_off, w_on = window(run, k, '0'), window(run, k, '1')
    w_base = window(base, k, '0') or window(base, k, '1')
    def ms(r):
        return f"{r['terrain_colour']:.3f}" if r and r['terrain_colour'] >= 0 else 'n/a'
    delta = ''
    if w_off and w_on and w_off['terrain_colour'] >= 0 and w_on['terrain_colour'] >= 0:
        delta = f"  (+{w_on['terrain_colour'] - w_off['terrain_colour']:.3f} ms)"
    left = f"{name}: today, flat prints   terrain colour {ms(w_off)} ms GPU"
    if base:
        left += f" | compiled out {ms(w_base)} ms"
    right = f"{name}: prints pressed (WGR_FOOTPRINT_POM=1)   terrain colour {ms(w_on)} ms{delta}"
    rows.append((ra, rb, left, right, float(win.max()) / (kw * kh)))
H = 44 + sum(r[0].height + 30 for r in rows)
sheet = Image.new('RGB', (a.width, H), (24, 24, 24))
dr = ImageDraw.Draw(sheet)
dr.text((10, 10), 'FOOTPRINT-POM A/B, Everon, same exe, same prints: left flat (today), right pressed into the parallax '
        'relief. Red box: largest change. 1280x720, GPU ms = median terrain colour pass; compiled out = the shader without dents.', fill=(240, 240, 240), font=big)
y = 44
for ra, rb, l, r, m in rows:
    dr.text((10, y + 5), l, fill=(220, 220, 220), font=font)
    dr.text((20 + half, y + 5), r, fill=(220, 220, 220), font=font)
    sheet.paste(ra, (10, y + 26))
    sheet.paste(rb, (20 + half, y + 26))
    y += ra.height + 30
os.makedirs(os.path.dirname(a.out), exist_ok=True)
sheet.save(a.out, quality=88)
print(a.out, sheet.size, [round(r[4], 2) for r in rows])
