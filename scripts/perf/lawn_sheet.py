"""LAWN A/B sheet: per pose OFF | ON (| reference), red boxes where ON differs from OFF by more than OFF differs
from OFF (the same-config control: wind and clouds make two shots of one config differ).

    python scripts/perf/lawn_sheet.py <out.jpg> <reference.jpg|-> <label>=<off.png>,<off2.png>,<on.png>[,<timing text>] ...

off2 is the second OFF shot of the pose (the control); boxes mark ON-vs-OFF differences above the control's 99th
percentile, merged into regions.
"""
import sys

import numpy as np
from PIL import Image, ImageDraw, ImageFont
from scipy import ndimage


def load(p, size=None):
    im = Image.open(p).convert('RGB')
    if size:
        im = im.resize(size, Image.LANCZOS)
    return im


def blurred(a):
    return ndimage.uniform_filter(a.astype(np.float32), size=(9, 9, 1))


def boxes(off, off2, on, max_boxes=6):
    a, b, c = blurred(np.asarray(off)), blurred(np.asarray(off2)), blurred(np.asarray(on))
    control = np.abs(a - b).mean(axis=2)
    diff = np.abs(c - a).mean(axis=2)
    thr = max(np.percentile(control, 99.0), 6.0)
    mask = ndimage.binary_opening(diff > thr, iterations=2)
    mask = ndimage.binary_dilation(mask, iterations=6)
    lab, n = ndimage.label(mask)
    out = []
    for sl in ndimage.find_objects(lab):
        y, x = sl
        area = (y.stop - y.start) * (x.stop - x.start)
        out.append((area, (x.start, y.start, x.stop, y.stop)))
    out.sort(reverse=True)
    return [b for _, b in out[:max_boxes] if _ > 400], float(control.mean()), float(diff.mean())


def main(argv):
    out_path, ref = argv[0], argv[1]
    rows = []
    for spec in argv[2:]:
        label, files = spec.split('=', 1)
        parts = files.split(',')
        rows.append((label, parts[0], parts[1], parts[2], ','.join(parts[3:]) if len(parts) > 3 else ''))
    w, h = 640, 360
    cols = 3 if ref != '-' else 2
    pad, head = 6, 26
    sheet = Image.new('RGB', (cols * (w + pad) + pad, len(rows) * (h + head + pad) + pad + head), (20, 20, 20))
    d = ImageDraw.Draw(sheet)
    try:
        font = ImageFont.truetype('arial.ttf', 15)
    except OSError:
        font = ImageFont.load_default()
    titles = ['OFF (blade rings)', 'ON (WGR_LAWN=1: lawn past the mid ring end)', 'SmartImposter reference (their lawn)']
    for k in range(cols):
        d.text((pad + k * (w + pad) + 4, 5), titles[k], fill=(230, 230, 230), font=font)
    refim = load(ref, (w, h)) if ref != '-' else None
    for r, (label, off, off2, on, note) in enumerate(rows):
        y0 = head + pad + r * (h + head + pad)
        a, b, c = load(off, (w, h)), load(off2, (w, h)), load(on, (w, h))
        bx, ctl, dif = boxes(a, b, c)
        cd = ImageDraw.Draw(c)
        for x0, yy0, x1, yy1 in bx:
            cd.rectangle((x0, yy0, x1, yy1), outline=(255, 0, 0), width=3)
        sheet.paste(a, (pad, y0 + head))
        sheet.paste(c, (pad + w + pad, y0 + head))
        if refim is not None and r == 0:
            sheet.paste(refim, (pad + 2 * (w + pad), y0 + head))
        d.text((pad + 4, y0 + 4), f'{label}   {note}   mean |ON-OFF| {dif:.1f} vs control |OFF-OFF| {ctl:.1f}',
               fill=(255, 220, 120), font=font)
    sheet.save(out_path, quality=92)
    print('wrote', out_path)


if __name__ == '__main__':
    main(sys.argv[1:])
