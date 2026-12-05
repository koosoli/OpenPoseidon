"""Put test screenshots side by side on one sheet, each labelled (Claude, 19 Nov 2026).

    python contact_sheet.py <out.png> <cols> <width of each> <picture> [<picture> ...]   (globs allowed)

For looking at a run of photos at once (a wiper's sweep, a rocket's flight): one image to read instead of many.
"""
import glob
import os
import sys

from PIL import Image, ImageDraw

out, cols, each = sys.argv[1], int(sys.argv[2]), int(sys.argv[3])
files = []
for a in sys.argv[4:]:
    files += sorted(glob.glob(a)) or [a]
ims = [Image.open(f).convert('RGB') for f in files]
if not ims:
    sys.exit('no pictures')
h = int(ims[0].height * each / ims[0].width)
rows = (len(ims) + cols - 1) // cols
sheet = Image.new('RGB', (cols * each, rows * (h + 16)), (20, 20, 20))
d = ImageDraw.Draw(sheet)
for i, (f, im) in enumerate(zip(files, ims)):
    x, y = (i % cols) * each, (i // cols) * (h + 16)
    sheet.paste(im.resize((each, h)), (x, y + 16))
    d.text((x + 4, y + 2), os.path.basename(f), fill=(255, 255, 0))
sheet.save(out)
print(out, sheet.size)
