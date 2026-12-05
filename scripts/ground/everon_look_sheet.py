"""EVERON-LOOK: the one-page A/B sheet (all three switches off left, default right), one row per pose, a red box where
the two differ most, GPU frame / terrain colour / per-draw ops ms in each row label. Runs from Capture-EveronLook.ps1.

    python scripts/ground/everon_look_sheet.py <runs dir> <out.jpg> [off arm] [on arm]
"""
import json
import sys
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw, ImageFont

POSES = ['overview_150m', 'dirt_owner', 'road_owner', 'road_5m']
ROWS = [
    ('dirt_owner', 'Owner pose 1 [5018.8, 12033.2, 49.45] az 254.7 el -74.5: dirt + grass ground'),
    ('road_owner', 'Owner pose 2 [4799.0, 11940.2, 49.45] az 182.6 el -52.8: runway asphalt'),
    ('road_5m', 'Airfield asphalt road (asfaltka), 5 m'),
    ('overview_150m', 'Overview, 150 m'),
]
# a fixed red box (x0, y0, x1, y1 on the 960 x 540 panel) where the automatic "biggest change" would land on
# something the switches do not touch (the overview's sea moves between the two launches)
BOXES = {'dirt_owner': (190, 370, 425, 540), 'overview_150m': (225, 200, 560, 400)}
REGIONS = [('GPU frame total', 'frame'), ('Terrain: main colour', 'terrain'), ('[container] ops pre-water', 'ops')]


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
    a = runs / (sys.argv[3] if len(sys.argv) > 3 else 'off_1')
    b = runs / (sys.argv[4] if len(sys.argv) > 4 else 'on_1')
    W, H, gap, head = 960, 540, 16, 54
    sheet = Image.new('RGB', (2 * W + gap, 64 + len(ROWS) * (H + head)), (16, 16, 16))
    d = ImageDraw.Draw(sheet)
    d.text((12, 12), 'Everon look: OFF (WGR_GROUND_DIRT_VAR=0, WGR_GROUND_GRASS_DESAT=0, WGR_ROAD_ASPHALT2=0) left | ON (default) right. '
           'Red box = biggest change.', fill=(255, 255, 255), font=font(24))
    for i, (pose, label) in enumerate(ROWS):
        y = 64 + i * (H + head)
        pa, pb = a / f'{pose}.png', b / f'{pose}.png'
        parts = []
        for name, short in REGIONS:
            ta, tb = ms(a, pose, name), ms(b, pose, name)
            if ta is not None and tb is not None:
                parts.append(f'{short} {ta:.2f}->{tb:.2f} ({tb - ta:+.2f})')
        d.text((12, y + 12), f'{label}  |  GPU ms: ' + ', '.join(parts), fill=(235, 235, 235), font=font(20))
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
        if pose in BOXES:
            x0, y0, x1, y1 = BOXES[pose]
            bx, by, bw, bh, best = x0, y0, x1 - x0, y1 - y0, float(diff[y0:y1, x0:x1].mean())
        print(f'{pose}: mean |diff| {float(diff.mean()):.2f}, box {best:.2f}; ' + ', '.join(parts))
        for j, im in enumerate((ia, ib)):
            x = j * (W + gap)
            sheet.paste(im, (x, y + head))
            if best > 1.0:
                d.rectangle([x + bx, y + head + by, x + bx + bw, y + head + by + bh], outline=(255, 30, 30), width=6)
    out.parent.mkdir(parents=True, exist_ok=True)
    sheet.save(out, quality=88)


if __name__ == '__main__':
    main()
