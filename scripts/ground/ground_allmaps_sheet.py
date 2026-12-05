"""GROUND-ALLMAPS: the one-page A/B sheet (today left, WGR_GROUND_ALLMAPS=1 right), one row per map plus a parallax
close-up, a red box where the two differ most, GPU "Terrain: main colour" ms in each row label.

    python scripts/ground/ground_allmaps_sheet.py <runs dir> <out.jpg>
"""
import json
import statistics
import sys
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw, ImageFont

POSES = ['noe_grass_50m', 'noe_grass_10m', 'noe_grass_close', 'noe_field_close', 'noe_field_50m', 'noe_forest_close',
         'cain_moor_close', 'cain_moor_10m', 'cain_moor_50m', 'cain_moor2_close', 'cain_moor2_50m', 'abel_grass_10m']
ROWS = [
    ('noe_grass_50m', 'Nogova, 50 m (t1/b1 meadow -> grass PBR)'),
    ('noe_grass_10m', 'Nogova, 10 m'),
    ('cain_moor_50m', 'Kolgujev, 50 m (j9/t9/u2 tundra -> moor PBR)'),
    ('abel_grass_10m', 'Malden, 10 m (control: already PBR since 11-08, unchanged)'),
    ('noe_grass_close', 'Close-up 1.7 m, Nogova grass: parallax'),
    ('cain_moor_close', 'Close-up 1.7 m, Kolgujev moor: parallax'),
]


def ms(run, pose):
    """median over every rep of this arm (<arm>_1, <arm>_2, ...)"""
    vals = []
    for d in run.parent.glob(run.name.rsplit('_', 1)[0] + '_*'):
        m = d / f'metrics_{POSES.index(pose)}.json'
        if not m.exists():
            continue
        for r in json.loads(m.read_text()).get('gpu_timings_ms', []):
            if r.get('name') == 'Terrain: main colour' and r.get('milliseconds', -1) >= 0:
                vals.append(r['milliseconds'])
    return statistics.median(vals) if vals else None


def font(size):
    for f in ('C:/Windows/Fonts/segoeuib.ttf', 'C:/Windows/Fonts/arialbd.ttf'):
        try:
            return ImageFont.truetype(f, size)
        except OSError:
            pass
    return ImageFont.load_default()


def main():
    runs, out = Path(sys.argv[1]), Path(sys.argv[2])
    a, b = runs / 'today_1', runs / 'new_1'
    W, H, gap, head = 960, 540, 16, 54
    sheet = Image.new('RGB', (2 * W + gap, 64 + len(ROWS) * (H + head)), (16, 16, 16))
    d = ImageDraw.Draw(sheet)
    d.text((12, 12), 'OFP ground, today (left) | GROUND-ALLMAPS photo PBR + parallax (right). Red box = biggest change.',
           fill=(255, 255, 255), font=font(30))
    for i, (pose, label) in enumerate(ROWS):
        y = 64 + i * (H + head)
        pa, pb = a / f'{pose}.png', b / f'{pose}.png'
        ta, tb = ms(a, pose), ms(b, pose)
        t = f'terrain colour {ta:.2f} -> {tb:.2f} ms ({tb - ta:+.2f}, median of reps)' if ta is not None and tb is not None else 'terrain colour n/a'
        d.text((12, y + 10), f'{label}  |  {t}', fill=(235, 235, 235), font=font(28))
        if not (pa.exists() and pb.exists()):
            d.text((12, y + head + 20), 'missing capture', fill=(255, 80, 80), font=font(28))
            continue
        ia = Image.open(pa).convert('RGB').resize((W, H), Image.LANCZOS)
        ib = Image.open(pb).convert('RGB').resize((W, H), Image.LANCZOS)
        diff = np.abs(np.asarray(ia, np.float32) - np.asarray(ib, np.float32)).mean(axis=2)
        bw, bh = W // 4, H // 3
        best, bx, by = -1.0, 0, 0
        for yy in range(0, H - bh + 1, bh // 4):
            for xx in range(0, W - bw + 1, bw // 4):
                v = float(diff[yy:yy + bh, xx:xx + bw].mean())
                if v > best:
                    best, bx, by = v, xx, yy
        for j, im in enumerate((ia, ib)):
            x = j * (W + gap)
            sheet.paste(im, (x, y + head))
            if best > 2.0:
                d.rectangle([x + bx, y + head + by, x + bx + bw, y + head + by + bh], outline=(255, 30, 30), width=6)
    sheet.save(out, quality=88)
    print('wrote', out)


if __name__ == '__main__':
    main()
