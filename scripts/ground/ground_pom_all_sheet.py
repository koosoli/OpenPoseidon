"""GROUND-POM-ALL: the one-page A/B sheet (WGR_GROUND_POM_ALL=0 left, default right), one row per pose, a red box where
the two differ most, GPU "Terrain: main colour" ms (and the frame) in each row label. Runs from Capture-GroundPomAll.ps1.

    python scripts/ground/ground_pom_all_sheet.py <runs dir> <out.jpg>
"""
import json
import sys
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw, ImageFont

POSES = ['noe_runway_50m', 'noe_runway_2m', 'noe_snow_2m', 'eden_pad_2m', 'abel_mtn_10m', 'abel_mtn_2m', 'abel_mtn2_2m',
         'abel_concrete_2m', 'abel_mtn3_2m']
ROWS = [
    ('abel_mtn_10m', 'Malden mountain rock, edge layer shshshpi, 10 m'),
    ('abel_mtn_2m', 'Malden mountain rock, edge layer shshshpi, 2 m'),
    ('abel_mtn2_2m', 'Malden mountain rock, second slope (shshshpi), 2 m'),
    ('abel_mtn3_2m', 'Malden pure sh rock (had POM: control), 2 m'),
    ('abel_concrete_2m', 'Malden concrete (bt, was flat), 2 m'),
    ('noe_runway_2m', 'Nogova runway (runpi, was flat), 2 m'),
    ('noe_snow_2m', 'Nogova summit snow (n1, was flat), 2 m'),
    ('eden_pad_2m', 'Everon concrete pad (bpl, was flat), 2 m'),
]


def ms(run, pose, name):
    m = run / f'metrics_{POSES.index(pose)}.json'
    if not m.exists():
        return None
    for r in json.loads(m.read_text()).get('gpu_timings_ms', []):
        if r.get('name') == name and r.get('milliseconds', -1) >= 0:
            return r['milliseconds']
    return None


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
    d.text((12, 12), 'Ground parallax: before, WGR_GROUND_POM_ALL=0 (left) | after, GROUND-POM-ALL (right). Red box = biggest change.',
           fill=(255, 255, 255), font=font(28))
    for i, (pose, label) in enumerate(ROWS):
        y = 64 + i * (H + head)
        pa, pb = a / f'{pose}.png', b / f'{pose}.png'
        ta, tb = ms(a, pose, 'Terrain: main colour'), ms(b, pose, 'Terrain: main colour')
        t = f'terrain colour {ta:.2f} -> {tb:.2f} ms GPU ({tb - ta:+.2f})' if ta is not None and tb is not None else 'terrain colour n/a'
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
        print(f'{pose}: mean |diff| {float(diff.mean()):.2f}, box {best:.2f}; terrain colour {ta} -> {tb}')
        for j, im in enumerate((ia, ib)):
            x = j * (W + gap)
            sheet.paste(im, (x, y + head))
            if best > 1.0:
                d.rectangle([x + bx, y + head + by, x + bx + bw, y + head + by + bh], outline=(255, 30, 30), width=6)
    out.parent.mkdir(parents=True, exist_ok=True)
    sheet.save(out, quality=88)
    print('wrote', out)


if __name__ == '__main__':
    main()
