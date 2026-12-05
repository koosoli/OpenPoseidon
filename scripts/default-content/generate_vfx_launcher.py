"""The VFX test rocket launcher's own model (@OP_VFXWeapons), made from boxes and tubes -- no third-party content.

Build-time only. Writes, into --out: op_vfx_launcher.p3d (MLOD, the M16's weapon frame and memory points, so the
soldier holds it as he holds a rifle), its two textures as PNG (op_vfx_launcher_body, op_vfx_launcher_glow) and, with
--paa, the PAAs too (paa_dxt5.py; the pack builder converts with PoseidonTools instead).

The look follows the RedefineFX destruction playground's launcher (owner, 2026-11-21): a chunky dark gunmetal body, a
thick barrel shroud, and bright orange light strips along the sides, the barrel and the stock. The engine draws no
emission, so the strips are a saturated orange that reads as lit.

The source frame is the M16A2 source's (content/default-packs/rifles/source/m16a2/meta.json): x along the barrel (the
muzzle at -x), y up, z to the side; generate_rifle.build turns it half round as it writes.
"""

import argparse
import json
import sys
import tempfile
from pathlib import Path

import numpy as np
from PIL import Image

sys.path.insert(0, str(Path(__file__).resolve().parent))
import generate_rifle as gr

NAME = "op_vfx_launcher"
PREFIX = "op_vfx_weapons"
BODY, GLOW = 0, 1
# where the eye sits behind the sights in the optics view (memory point "eye"); the sights are built to its height
EYE = (0.24, 0.165, 0.0)


class Mesh:
    def __init__(self):
        self.tris, self.norms, self.uvs, self.imgs = [], [], [], []

    def quad(self, a, b, c, d, img, uvscale=4.0, centre=None):
        a, b, c, d = (np.asarray(p, dtype=np.float64) for p in (a, b, c, d))
        n = np.cross(b - a, d - a)
        ln = np.linalg.norm(n)
        if ln < 1e-12:
            return
        n /= ln
        if centre is not None and np.dot((a + b + c + d) / 4.0 - centre, n) < 0.0:
            # wound inward: turn it round (the parts are convex, their middle inside)
            b, d = d, b
            n = -n
        # planar UVs from the quad's own edges
        u = b - a
        v = d - a
        lu, lv = np.linalg.norm(u), np.linalg.norm(v)
        uv = [(0, 0), (lu * uvscale, 0), (lu * uvscale, lv * uvscale), (0, lv * uvscale)]
        for tri in ((0, 1, 2), (0, 2, 3)):
            pts = [(a, b, c, d)[t] for t in tri]
            self.tris.append(pts)
            self.norms.append([n, n, n])
            self.uvs.append([uv[t] for t in tri])
            self.imgs.append(img)

    def box(self, lo, hi, img=BODY, bevel=0.0):
        x0, y0, z0 = lo
        x1, y1, z1 = hi
        if bevel > 0.0:
            # the long edges along x cut at 45 degrees: a chunkier, machined look
            b = bevel
            ring = [(y0 + b, z0), (y0, z0 + b), (y0, z1 - b), (y0 + b, z1), (y1 - b, z1), (y1, z1 - b), (y1, z0 + b), (y1 - b, z0)]
            self._prism(x0, x1, ring, img)
            return
        p = lambda x, y, z: (x, y, z)
        c = np.array([(x0 + x1) / 2, (y0 + y1) / 2, (z0 + z1) / 2])
        self.quad(p(x0, y0, z1), p(x1, y0, z1), p(x1, y1, z1), p(x0, y1, z1), img, centre=c)  # +z
        self.quad(p(x1, y0, z0), p(x0, y0, z0), p(x0, y1, z0), p(x1, y1, z0), img, centre=c)  # -z
        self.quad(p(x0, y1, z1), p(x1, y1, z1), p(x1, y1, z0), p(x0, y1, z0), img, centre=c)  # +y
        self.quad(p(x0, y0, z0), p(x1, y0, z0), p(x1, y0, z1), p(x0, y0, z1), img, centre=c)  # -y
        self.quad(p(x1, y0, z1), p(x1, y0, z0), p(x1, y1, z0), p(x1, y1, z1), img, centre=c)  # +x
        self.quad(p(x0, y0, z0), p(x0, y0, z1), p(x0, y1, z1), p(x0, y1, z0), img, centre=c)  # -x

    def _prism(self, x0, x1, ring, img):
        """A prism along x over a closed outline in (y, z), its ends capped by a fan."""
        n = len(ring)
        cy = sum(y for y, _ in ring) / n
        cz = sum(z for _, z in ring) / n
        centre = np.array([(x0 + x1) / 2, cy, cz])
        for i in range(n):
            (ya, za), (yb, zb) = ring[i], ring[(i + 1) % n]
            self.quad((x0, ya, za), (x1, ya, za), (x1, yb, zb), (x0, yb, zb), img, centre=centre)
        for x in (x0, x1):
            for i in range(n):
                (ya, za), (yb, zb) = ring[i], ring[(i + 1) % n]
                self._tri((x, cy, cz), (x, ya, za), (x, yb, zb), img, centre=centre)

    def _tri(self, a, b, c, img, centre=None):
        a, b, c = (np.asarray(p, dtype=np.float64) for p in (a, b, c))
        n = np.cross(b - a, c - a)
        ln = np.linalg.norm(n)
        if ln < 1e-12:
            return
        n /= ln
        if centre is not None and np.dot((a + b + c) / 3.0 - centre, n) < 0.0:
            b, c = c, b
            n = -n
        self.tris.append([a, b, c])
        self.norms.append([n, n, n])
        self.uvs.append([(0.5, 0.5), (0.6, 0.5), (0.5, 0.6)])
        self.imgs.append(img)

    def tube(self, x0, x1, y, z, r, img=BODY, sides=12):
        ring = [(y + r * np.cos(2 * np.pi * k / sides), z + r * np.sin(2 * np.pi * k / sides)) for k in range(sides)]
        self._prism(x0, x1, ring, img)


def model():
    m = Mesh()
    # the body: a chunky receiver, bevelled
    m.box((-0.32, -0.02, -0.048), (0.28, 0.115, 0.048), bevel=0.018)
    # the barrel shroud and the barrel ahead of it
    m.box((-0.52, 0.035, -0.04), (-0.30, 0.125, 0.04), bevel=0.02)
    m.tube(-0.64, -0.50, 0.08, 0.0, 0.034)
    # the muzzle ring, lit
    m.tube(-0.655, -0.635, 0.08, 0.0, 0.040, img=GLOW)
    # the top rail, and iron sights on it (owner, 2026-11-24: "Kimme und Korn liegen nicht übereinander" -- the old
    # block at the back stood across the line of sight and there was no front sight at all). The line from the eye
    # runs at the eye's height, parallel to the barrel: the rear sight is a notch (two posts, a 1.2 cm gap) and the
    # front sight a thin post at the front of the shroud, both with their tops on that line.
    m.box((-0.26, 0.115, -0.02), (0.20, 0.14, 0.02))
    eye_y = EYE[1]
    for z0, z1 in ((-0.02, -0.006), (0.006, 0.02)):
        m.box((0.16, 0.14, z0), (0.18, eye_y, z1))
    m.box((0.16, 0.14, -0.02), (0.18, eye_y - 0.012, 0.02))
    m.box((-0.505, 0.125, -0.0025), (-0.495, eye_y, 0.0025))
    m.box((-0.51, 0.125, -0.012), (-0.49, 0.14, 0.012))
    # the pistol grip, raked back, and a front grip under the shroud
    for i in range(6):
        t0, t1 = i / 6, (i + 1) / 6
        m.box((0.08 + 0.05 * t0, -0.02 - 0.13 * t1, -0.022), (0.13 + 0.05 * t0, -0.02 - 0.13 * t0, 0.022))
    m.box((-0.42, -0.07, -0.02), (-0.36, 0.035, 0.02), bevel=0.008)
    # the magazine housing in front of the grip
    m.box((-0.05, -0.10, -0.03), (0.04, -0.02, 0.03), bevel=0.01)
    # the stock
    m.box((0.28, 0.0, -0.035), (0.50, 0.10, 0.035), bevel=0.015)
    m.box((0.48, -0.04, -0.038), (0.52, 0.12, 0.038))
    # the light strips: both sides of the body and the shroud, the stock's top and the rail's flanks
    for z in (0.0485, -0.0485):
        s = 1 if z > 0 else -1
        m.box((-0.28, 0.045, min(z, z + 0.004 * s)), (0.24, 0.062, max(z, z + 0.004 * s)), img=GLOW)
        m.box((-0.50, 0.075, min(s * 0.0405, s * 0.0445)), (-0.32, 0.088, max(s * 0.0405, s * 0.0445)), img=GLOW)
        m.box((0.30, 0.06, min(s * 0.0355, s * 0.0395)), (0.47, 0.072, max(s * 0.0355, s * 0.0395)), img=GLOW)
    m.box((-0.24, 0.14, -0.006), (0.12, 0.146, 0.006), img=GLOW)
    return m


def textures(out):
    rng = np.random.default_rng(7)
    size = 256
    # body: dark gunmetal with a faint brushed grain and panel seams
    base = np.full((size, size, 3), (38, 40, 44), dtype=np.float64)
    grain = rng.normal(0.0, 4.0, (size, 1, 1)) + rng.normal(0.0, 2.0, (size, size, 1))
    body = base + grain
    body[::64, :, :] *= 0.55
    body[:, ::64, :] *= 0.55
    Image.fromarray(np.clip(body, 0, 255).astype(np.uint8)).save(out / f"{NAME}_body.png")
    # glow: a saturated orange, brighter in the middle of the strip
    y = np.linspace(-1, 1, size)[:, None]
    core = 1.0 - 0.35 * y * y
    glow = np.stack([255 * core, 150 * core + 20, 30 * core], axis=-1) * np.ones((size, size, 1))
    Image.fromarray(np.clip(glow, 0, 255).astype(np.uint8)).save(out / f"{NAME}_glow.png")


def write_source(src):
    m = model()
    tris, norms = m.tris, m.norms
    pos = np.asarray(tris, dtype=np.float32)
    nrm = np.asarray(norms, dtype=np.float16)
    uv = np.asarray(m.uvs, dtype=np.float32)
    img = np.asarray(m.imgs, dtype=np.uint8)
    arrays = {}
    for level in range(5):
        arrays[f"pos{level}"], arrays[f"nrm{level}"], arrays[f"uv{level}"], arrays[f"img{level}"] = pos, nrm, uv, img
    np.savez(src / "mesh.npz", **arrays)
    meta = {
        "rifle": NAME,
        "textures": [{"name": f"{NAME}_body"}, {"name": f"{NAME}_glow"}],
        "memory": {
            "usti hlavne": [-0.66, 0.08, 0.0],
            "konec hlavne": [-0.30, 0.08, 0.0],
            "nabojnicestart": [0.0, 0.06, 0.05],
            "nabojniceend": [0.0, 0.08, 0.1],
            "eye": list(EYE),
        },
    }
    (src / "meta.json").write_text(json.dumps(meta, indent=1))
    return len(tris)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", required=True)
    ap.add_argument("--paa", action="store_true", help="also write the PAAs (paa_dxt5.py)")
    a = ap.parse_args()
    out = Path(a.out)
    out.mkdir(parents=True, exist_ok=True)
    gr.PREFIX = PREFIX
    with tempfile.TemporaryDirectory() as tmp:
        src = Path(tmp)
        n = write_source(src)
        data, _, faces = gr.build(src, NAME)
    (out / f"{NAME}.p3d").write_bytes(data)
    textures(out)
    if a.paa:
        import paa_dxt5

        for t in ("body", "glow"):
            paa_dxt5.write_paa(out / f"{NAME}_{t}.png", out / f"{NAME}_{t}.paa")
    print(f"{NAME}: {n} triangles, levels {faces}")


if __name__ == "__main__":
    main()
