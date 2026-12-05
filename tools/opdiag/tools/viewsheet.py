"""viewsheet.py (Claude, mwDiag9, job 163): contact sheets from posesheet.py shots.
  python viewsheet.py <shots folder> <out folder> [--size 320] [--crop 0.62]
One sheet per unit + move: rows = clip times, columns = views (in the order the views were shot), each picture the
centre crop of the screenshot (the camera aims at the middle of the model), labelled with time and view.
"""
import argparse, os, re, collections
from PIL import Image, ImageDraw

ap = argparse.ArgumentParser()
ap.add_argument("shots")
ap.add_argument("out")
ap.add_argument("--size", type=int, default=320)
ap.add_argument("--crop", type=float, default=0.62, help="share of the screenshot height kept (centre square)")
a = ap.parse_args()
os.makedirs(a.out, exist_ok=True)
rx = re.compile(r"^(.+?)_(.+)_(\d{3})_([a-z0-9]+)\.png$", re.I)
groups = collections.OrderedDict()
for f in sorted(os.listdir(a.shots), key=lambda n: os.path.getmtime(os.path.join(a.shots, n))):
    m = rx.match(f)
    if m:
        groups.setdefault((m.group(1), m.group(2)), []).append((int(m.group(3)), m.group(4), f))
for (unit, move), items in groups.items():
    times = sorted({t for t, _, _ in items})
    order = ["front", "rear", "left", "right", "top", "corner", "corner2", "corner3", "corner4", "low"]
    views = sorted({v for _, v, _ in items}, key=lambda x: order.index(x) if x in order else 99)
    S = a.size
    sheet = Image.new("RGB", (S * len(views), (S + 16) * len(times) + 20), (20, 20, 20))
    d = ImageDraw.Draw(sheet)
    d.text((4, 4), "%s  %s" % (unit, move), fill=(255, 255, 0))
    for t, v, f in items:
        im = Image.open(os.path.join(a.shots, f)).convert("RGB")
        W, H = im.size
        c = int(H * a.crop)
        im = im.crop(((W - c) // 2, (H - c) // 2, (W + c) // 2, (H + c) // 2)).resize((S, S))
        x, y = views.index(v) * S, 20 + times.index(t) * (S + 16)
        sheet.paste(im, (x, y + 16))
        d.text((x + 4, y + 2), "t %.2f  %s" % (t / 100.0, v), fill=(200, 200, 200))
    name = os.path.join(a.out, "%s_%s.jpg" % (unit, move))
    sheet.save(name, quality=88)
    print(name, len(items), "shots")
