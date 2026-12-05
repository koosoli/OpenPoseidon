"""sheet.py OUT.jpg label=rundir ... : rows = arms, columns = poses, plus a 2x close-up crop of 'close' per arm."""
import sys
from pathlib import Path
from PIL import Image, ImageDraw

POSES = ['stand', 'inside', 'close', 'edge']
out = sys.argv[1]
arms = [a.split('=', 1) for a in sys.argv[2:]]
W, H = 480, 270
cols = len(POSES) + 1
img = Image.new('RGB', (cols * W, len(arms) * H + 24), (20, 20, 20))
d = ImageDraw.Draw(img)
for c, p in enumerate(POSES + ['close-up (close, 2x centre)']):
    d.text((c * W + 6, 6), p, fill=(255, 255, 255))
for r, (label, run) in enumerate(arms):
    for c, p in enumerate(POSES):
        f = Path(run) / f'{p}.png'
        if f.exists():
            img.paste(Image.open(f).convert('RGB').resize((W, H)), (c * W, 24 + r * H))
    f = Path(run) / 'close.png'
    if f.exists():
        im = Image.open(f).convert('RGB')
        w, h = im.size
        crop = im.crop((w // 4, h // 4, 3 * w // 4, 3 * h // 4)).resize((W, H))
        img.paste(crop, (len(POSES) * W, 24 + r * H))
    d.rectangle((0, 24 + r * H, 90, 24 + r * H + 16), fill=(0, 0, 0))
    d.text((4, 26 + r * H), label, fill=(255, 255, 0))
img.save(out, quality=88)
print(out)
