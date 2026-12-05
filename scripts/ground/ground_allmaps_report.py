"""GROUND-ALLMAPS: timing table and phone-readable A/B sheets from Capture-GroundAllMaps.ps1 runs.

    python scripts/ground/ground_allmaps_report.py <runs dir> <sheet out dir>

Each run dir is <arm>_<rep>/ with <pose>.png and metrics_<k>.json (k = shot index). Prints the GPU
"Terrain colour" (and total) per pose and arm (median over reps) and writes one sheet per map:
rows = poses, columns = today | new, with an arrow at the area to judge.
"""
import json
import statistics
import sys
from pathlib import Path

from PIL import Image, ImageDraw, ImageFont

POSES = ['noe_grass_50m', 'noe_grass_10m', 'noe_grass_close', 'noe_field_close', 'noe_field_50m', 'noe_forest_close',
         'cain_moor_close', 'cain_moor_10m', 'cain_moor_50m', 'cain_moor2_close', 'cain_moor2_50m', 'abel_grass_10m']
NOTE = {
    'close': ((640, 560), 'parallax relief, 2-4 m'),
    '10m': ((640, 470), 'grain + colour'),
    '50m': ((640, 380), 'repeat / patches'),
}


def region(metrics, names):
    out = {}
    for r in metrics.get('gpu_timings_ms', []):
        if r.get('name') in names and r.get('milliseconds', -1) >= 0:
            out[r['name']] = r['milliseconds']
    return out


def font(size):
    for f in ('C:/Windows/Fonts/segoeuib.ttf', 'C:/Windows/Fonts/arialbd.ttf'):
        try:
            return ImageFont.truetype(f, size)
        except OSError:
            pass
    return ImageFont.load_default()


def arrow(d, tip, colour=(255, 230, 0)):
    x, y = tip
    d.line([(x - 90, y - 90), (x - 8, y - 8)], fill=colour, width=7)
    d.polygon([(x, y), (x - 34, y - 8), (x - 8, y - 34)], fill=colour)


def main():
    runs, out = Path(sys.argv[1]), Path(sys.argv[2])
    out.mkdir(parents=True, exist_ok=True)
    arms = sorted({p.name.rsplit('_', 1)[0] for p in runs.iterdir() if p.is_dir()})
    table = {}
    for d in runs.iterdir():
        if not d.is_dir():
            continue
        arm = d.name.rsplit('_', 1)[0]
        for k, pose in enumerate(POSES):
            m = d / f'metrics_{k}.json'
            if not m.exists():
                continue
            r = region(json.loads(m.read_text()), {'Terrain: main colour'})
            tc = r.get('Terrain: main colour')
            if tc is not None:
                table.setdefault((pose, arm), []).append(tc)
    print('| pose | ' + ' | '.join(f'{a} terrain colour ms (n)' for a in arms) + ' | delta |')
    print('|---|' + '---|' * (len(arms) + 1))
    for pose in POSES:
        vals = [table.get((pose, a), []) for a in arms]
        med = [statistics.median(v) if v else None for v in vals]
        cells = [f'{m:.3f} ({len(v)})' if m is not None else 'NA' for m, v in zip(med, vals)]
        delta = f'{med[-1] - med[0]:+.3f}' if None not in med and len(med) > 1 else ''
        print(f'| {pose} | ' + ' | '.join(cells) + f' | {delta} |')
    # sheets: rep 1 of the first and last arm
    a, b = arms[0], arms[-1]
    if 'today' in arms and 'new' in arms:
        a, b = 'today', 'new'
    W, H = 960, 540
    big, small = font(34), font(26)
    for world, label in (('noe', 'Nogova'), ('cain', 'Kolgujev')):
        rows = [p for p in POSES if p.startswith(world)]
        sheet = Image.new('RGB', (2 * W + 30, len(rows) * (H + 60) + 70), (18, 18, 18))
        d = ImageDraw.Draw(sheet)
        d.text((14, 12), f'{label}: today (left) | GROUND-ALLMAPS (right)', fill=(255, 255, 255), font=big)
        for i, pose in enumerate(rows):
            y = 70 + i * (H + 60)
            kind = pose.split('_')[-1]
            tip, what = NOTE.get(kind, NOTE['50m'])
            for j, arm in enumerate((a, b)):
                png = runs / f'{arm}_1' / f'{pose}.png'
                x = j * (W + 30)
                if png.exists():
                    im = Image.open(png).convert('RGB').resize((W, H), Image.LANCZOS)
                    sheet.paste(im, (x, y + 50))
                    dd = ImageDraw.Draw(sheet)
                    arrow(dd, (x + tip[0] * W // 1280, y + 50 + tip[1] * H // 720))
                ms = table.get((pose, arm))
                t = f'{arm}  {statistics.median(ms):.2f} ms' if ms else arm
                d.text((x + 8, y + 8), f'{pose.replace(world + "_", "")}  [{t}]  look: {what}', fill=(230, 230, 230), font=small)
        sheet.save(out / f'ground-allmaps-{label.lower()}.jpg', quality=88)
        print('sheet', out / f'ground-allmaps-{label.lower()}.jpg')


if __name__ == '__main__':
    main()
