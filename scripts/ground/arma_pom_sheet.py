"""ARMA-GROUND-POM: the one-page A/B sheet (WGR_ARMA_GROUND_POM=0 left, default right), one row per world and pose, a
red box where the two differ most, GPU "Terrain: main colour" ms in each row label. Runs on Capture-ArmaGroundPom.ps1's
output (<runs>/<world>/off_1, on_1).

    python scripts/ground/arma_pom_sheet.py <runs dir> <out.jpg>
"""
import json
import sys
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw, ImageFont

POSES = {
    'takistan': ['village_5m', 'village_graze_2m', 'mountain_5m', 'mountain_graze_2m'],
    'sara': ['rock_5m', 'rock_graze_2m', 'grass_5m', 'grass_graze_2m'],
    'chplus': ['gravel_5m', 'gravel_graze_2m', 'grass_5m', 'grass_graze_2m'],
}
TITLE = {'takistan': 'Arma 2 OA Takistan (_nopx red)', 'sara': 'Arma 1 Sahrani (_nohq: height from the normal)',
         'chplus': 'DayZ Chernarus+ (_nopx red; grass_tall inverted)'}


def ms(run, world, pose, name='Terrain: main colour'):
    m = run / f'metrics_{POSES[world].index(pose)}.json'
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
    rows = [(w, p) for w in POSES for p in POSES[w] if (runs / w / 'on_1' / f'{p}.png').exists()]
    W, H, gap, head = 960, 540, 16, 54
    sheet = Image.new('RGB', (2 * W + gap, 64 + len(rows) * (H + head)), (16, 16, 16))
    d = ImageDraw.Draw(sheet)
    d.text((12, 12), 'Arma ground parallax: WGR_ARMA_GROUND_POM=0 (left) | default (right). Red box = biggest change.',
           fill=(255, 255, 255), font=font(28))
    for i, (world, pose) in enumerate(rows):
        y = 64 + i * (H + head)
        a, b = runs / world / 'off_1', runs / world / 'on_1'
        pa, pb = a / f'{pose}.png', b / f'{pose}.png'
        ta, tb = ms(a, world, pose), ms(b, world, pose)
        t = f'terrain colour {ta:.2f} -> {tb:.2f} ms GPU ({tb - ta:+.2f})' if ta is not None and tb is not None else 'terrain colour n/a'
        d.text((12, y + 10), f'{TITLE[world]}, {pose}  |  {t}', fill=(235, 235, 235), font=font(26))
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
        print(f'{world} {pose}: mean |diff| {float(diff.mean()):.2f}, box {best:.2f}; terrain colour {ta} -> {tb}')
        for j, im in enumerate((ia, ib)):
            x = j * (W + gap)
            sheet.paste(im, (x, y + head))
            if best > 1.0:
                d.rectangle([x + bx, y + head + by, x + bx + bw, y + head + by + bh], outline=(255, 30, 30), width=6)
    out.parent.mkdir(parents=True, exist_ok=True)
    sheet.save(out, quality=88)


if __name__ == '__main__':
    main()
