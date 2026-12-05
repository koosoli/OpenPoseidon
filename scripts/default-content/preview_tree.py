"""TREES-QUALITY: look at a generated tree MLOD without launching the game.

    python preview_tree.py <tree.p3d> <lod> <texdir> <out.png> [view...]
view = dist,height,target_y,fov (several -> side by side). Textures: <texdir>/<name>.png, the tree's PAAs converted
with `PoseidonTools image convert x.paa x.png`. A numpy software rasteriser: z-buffer, alpha test 0.5, Lambert from
one sun plus sky ambient, normal maps ignored -- for shape, bark and crown density, not for lighting.
"""
import math
import sys
from pathlib import Path

import numpy as np
from PIL import Image

sys.path.insert(0, str(Path(__file__).resolve().parent))
import mlod  # noqa: E402

p3d, lodi, texdir, out = Path(sys.argv[1]), int(sys.argv[2]), Path(sys.argv[3]), Path(sys.argv[4])
views = [tuple(float(x) for x in v.split(",")) for v in sys.argv[5:]] or [(30, 10, 10, 50)]
head, lods, _ = mlod.read(p3d.read_bytes())
lod = lods[lodi]
P = np.array(lod.positions(), dtype=np.float32)
N = np.frombuffer(lod.normals, dtype=np.float32).reshape(-1, 3)
texcache = {}


def tex(name):
    key = name.split("\\")[-1].lower().replace(".paa", "")
    if key not in texcache:
        f = texdir / (key + ".png")
        texcache[key] = np.asarray(Image.open(f).convert("RGBA"), dtype=np.float32) / 255.0 if f.exists() else None
    return texcache[key]


tris = []  # (p3 idx, n3 idx, uv3, texname)
for f in lod.faces:
    c = f["corners"][: f["n"]]
    for k in range(1, f["n"] - 1):
        tri = [c[0], c[k], c[k + 1]]
        tris.append(([t[0] for t in tri], [t[1] for t in tri], [(t[2], t[3]) for t in tri], f["texture"]))
print(f"LOD {lodi} res {lod.resolution}: {len(lod.faces)} faces, {len(tris)} tris, points {len(P)}")
W, H = 640, 900
sun = np.array([0.5, 0.8, 0.35]); sun /= np.linalg.norm(sun)
panels = []
for dist, hgt, ty, fov in views:
    eye = np.array([dist * 0.6, hgt, -dist * 0.8])
    tgt = np.array([0.0, ty, 0.0])
    fwd = tgt - eye; fwd /= np.linalg.norm(fwd)
    right = np.cross(np.array([0, 1.0, 0]), fwd); right /= np.linalg.norm(right)
    up = np.cross(fwd, right)
    f = 0.5 * H / math.tan(math.radians(fov) / 2)
    rel = P - eye
    cx, cy, cz = rel @ right, rel @ up, rel @ fwd
    sx = W / 2 + f * cx / np.maximum(cz, 1e-3)
    sy = H / 2 - f * cy / np.maximum(cz, 1e-3)
    zb = np.full((H, W), np.inf, dtype=np.float32)
    img = np.zeros((H, W, 3), dtype=np.float32)
    img[:] = (np.linspace(0.75, 0.55, H)[:, None, None] * np.array([0.6, 0.75, 1.0]))
    gy0 = int(H * 0.0)
    for pi, ni, uv, tn in tris:
        if min(cz[pi]) < 0.05:
            continue
        t = tex(tn)
        xs, ys, zs = sx[pi], sy[pi], cz[pi]
        x0, x1 = max(int(min(xs)), 0), min(int(max(xs)) + 1, W - 1)
        y0, y1 = max(int(min(ys)), 0), min(int(max(ys)) + 1, H - 1)
        if x0 > x1 or y0 > y1:
            continue
        area = (xs[1] - xs[0]) * (ys[2] - ys[0]) - (xs[2] - xs[0]) * (ys[1] - ys[0])
        if abs(area) < 1e-9:
            continue
        gx, gyy = np.meshgrid(np.arange(x0, x1 + 1) + 0.5, np.arange(y0, y1 + 1) + 0.5)
        w0 = ((xs[1] - gx) * (ys[2] - gyy) - (xs[2] - gx) * (ys[1] - gyy)) / area
        w1 = ((xs[2] - gx) * (ys[0] - gyy) - (xs[0] - gx) * (ys[2] - gyy)) / area
        w2 = 1 - w0 - w1
        m = (w0 >= 0) & (w1 >= 0) & (w2 >= 0)
        if not m.any():
            continue
        iz = w0 / zs[0] + w1 / zs[1] + w2 / zs[2]
        z = 1 / np.where(m, iz, 1)
        u = (w0 * uv[0][0] / zs[0] + w1 * uv[1][0] / zs[1] + w2 * uv[2][0] / zs[2]) * z
        v = (w0 * uv[0][1] / zs[0] + w1 * uv[1][1] / zs[1] + w2 * uv[2][1] / zs[2]) * z
        if t is not None:
            th, tw = t.shape[:2]
            px = t[(np.floor(v * th).astype(int) % th), (np.floor(u * tw).astype(int) % tw)]
        else:
            px = np.ones(u.shape + (4,)) * np.array([1, 0, 1, 1.0])
        m &= px[..., 3] > 0.5
        sub = zb[y0:y1 + 1, x0:x1 + 1]
        m &= z < sub
        if not m.any():
            continue
        n = N[ni[0]] + N[ni[1]] + N[ni[2]]
        n = n / (np.linalg.norm(n) + 1e-9)
        nn = w0[..., None] * N[ni[0]] + w1[..., None] * N[ni[1]] + w2[..., None] * N[ni[2]]
        nn /= np.linalg.norm(nn, axis=-1, keepdims=True) + 1e-9
        nn = -nn  # the engine stores normals pointing into the surface
        lam = np.clip(nn @ sun, 0, 1)
        if "leaves" in tn:
            lam = 0.5 + 0.5 * np.abs(nn @ sun)
        col = px[..., :3] * (0.35 + 0.75 * lam[..., None])
        sub[m] = z[m]
        img[y0:y1 + 1, x0:x1 + 1][m] = col[m]
    panels.append((np.clip(img, 0, 1) ** (1 / 1.1) * 255).astype(np.uint8))
Image.fromarray(np.concatenate(panels, axis=1)).save(out)
print(out)
