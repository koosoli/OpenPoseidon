"""Mirror-tile a converted ground set to a road model's UV tile (metres), so the photo is not stretched.

Usage: python scripts/default-content/tile_road_set.py <set> <out set> <source metres> <nx> <ny>
(both in content/default-packs/visual/source/ground-pbr). Mirrored copies hide the seam and the repeat;
the normal map's x (A) and y (G) are flipped with the mirror so the lighting stays consistent.
"""
import sys

import numpy as np
from PIL import Image

O = 'content/default-packs/visual/source/ground-pbr/'
if '--dir' in sys.argv:
    i = sys.argv.index('--dir')
    O = sys.argv[i + 1].rstrip(chr(47) + chr(92)) + '/'
    del sys.argv[i:i + 2]
name, out, src_m, nx, ny = sys.argv[1], sys.argv[2], float(sys.argv[3]), int(sys.argv[4]), int(sys.argv[5])
LONG = 1536
if '--long' in sys.argv:
    LONG = int(sys.argv[sys.argv.index('--long') + 1])
    del sys.argv[sys.argv.index('--long'):sys.argv.index('--long') + 2]


def tile(a, flipfix=None):
    rows = []
    for j in range(ny):
        row = []
        for i in range(nx):
            t = a
            if i % 2:
                t = t[:, ::-1].copy()
                if flipfix == 'nrm':
                    t[..., 3] = 255 - t[..., 3]  # A = x
            if j % 2:
                t = t[::-1].copy()
                if flipfix == 'nrm':
                    t[..., 1] = 255 - t[..., 1]  # G = y
            row.append(t)
        rows.append(np.concatenate(row, axis=1))
    return np.concatenate(rows, axis=0)


for kind, ext, fix, mode in (('co', 'jpg', None, 'RGB'), ('nohq', 'png', 'nrm', 'RGBA'), ('arh', 'png', None, 'RGBA')):
    im = np.array(Image.open(O + '%s_%s.%s' % (name, kind, ext)).convert(mode))
    img = Image.fromarray(tile(im, fix))
    s = min(1.0, LONG / max(img.size))
    img = img.resize((int(img.size[0] * s) // 4 * 4, int(img.size[1] * s) // 4 * 4), Image.LANCZOS)
    dst = O + '%s_%s.%s' % (out, kind, ext)
    if ext == 'jpg':
        img.save(dst, quality=92)
    else:
        img.save(dst, optimize=True)
    print(out, kind, img.size)
