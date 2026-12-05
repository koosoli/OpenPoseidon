"""UNDERGROWTH-RICH (owner, 2026-11-07: "other plants for the forest ground ... as busy as the references"): the photo
atlases of the extra forest-floor species, into the committed, game-ready source of @OP_ForestGround
(content/default-packs/forest-ground/source/undergrowth/rich_*.jpg; the development guidelines rule 1g -- the raw downloads stay in
D:\\OpenPoseidonAssets and are fetched by):

    python fetch_polyhaven.py celandine_01 periwinkle_plant shrub_sorrel_01 grass_medium_02 --res 2k --maps Alpha
    (ambientCG LeafSet009, LeafSet022, LeafSet024, ScatteredLeaves003, ScatteredLeaves008: fetch_ambientcg.py)
    python convert_undergrowth_rich.py

Only single leaves, flowers and blades are cut out of the CC0 photographs (connected components of their alpha); every
sprig, rosette and spike is COMPOSED here, and the spruce needles, foxglove bells and mushroom skins are drawn here
(seeded, ours). Shapes are generate_undergrowth.py's. Each atlas is 1024 a side in 4 x 4 tiles of 256 unless noted,
written as <name>.jpg / <name>_alpha.jpg / <name>_normal.jpg (OpenGL):

  rich_shrubs  row 0 bilberry (periwinkle's small oval leaves), 1 beech (LeafSet024), 2 bramble (LeafSet009, in threes on
               a red cane), 3 holly-like (LeafSet022, dark and glossy)
  rich_herbs   row 0 wood sorrel (sorrel trefoils), 1 lesser celandine (leaves and yellow flowers), 2 wood anemone /
               periwinkle (periwinkle leaves, its flower whitened or kept pink), 3 foxglove spikes (drawn bells)
  rich_grass   Poly Haven Grass Medium 02 as photographed; rich_grass.json holds each blade's rectangle
  rich_spruce  512, 2 x 2 needle branchlets (drawn)
  rich_fungi   512, 4 columns: brown cap, fly agaric, ochre cap, stem (drawn; u round the cap, v apex to rim)
  rich_drift   2 x 2 drifts of fallen leaves (ambientCG ScatteredLeaves008, four windows), each with its own ragged outline
"""

import argparse
import json
import math
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw, ImageFilter

import convert_undergrowth as cu

OUT = cu.OUT
PH, ACG = cu.POLYHAVEN, cu.AMBIENTCG
T = 256  # tile
CREDITS = {
    "rich_shrubs": [dict(name="Periwinkle Plant", source="https://polyhaven.com/a/periwinkle_plant", licence="CC0 1.0"),
                    dict(name="Leaf Set 024", source="https://ambientcg.com/view?id=LeafSet024", licence="CC0 1.0"),
                    dict(name="Leaf Set 009", source="https://ambientcg.com/view?id=LeafSet009", licence="CC0 1.0"),
                    dict(name="Leaf Set 022", source="https://ambientcg.com/view?id=LeafSet022", licence="CC0 1.0")],
    "rich_herbs": [dict(name="Shrub Sorrel 01", source="https://polyhaven.com/a/shrub_sorrel_01", licence="CC0 1.0"),
                   dict(name="Celandine 01", source="https://polyhaven.com/a/celandine_01", licence="CC0 1.0"),
                   dict(name="Periwinkle Plant", source="https://polyhaven.com/a/periwinkle_plant", licence="CC0 1.0")],
    "rich_grass": [dict(name="Grass Medium 02", source="https://polyhaven.com/a/grass_medium_02", licence="CC0 1.0")],
    "rich_spruce": [dict(name="drawn (OpenPoseidon, GPL)", source="convert_undergrowth_rich.py", licence="GPL-3.0")],
    "rich_fungi": [dict(name="drawn (OpenPoseidon, GPL)", source="convert_undergrowth_rich.py", licence="GPL-3.0")],
    "rich_drift": [dict(name="Scattered Leaves 003", source="https://ambientcg.com/view?id=ScatteredLeaves003",
                        licence="CC0 1.0"),
                   dict(name="Scattered Leaves 008", source="https://ambientcg.com/view?id=ScatteredLeaves008",
                        licence="CC0 1.0")],
}


class Atlas:
    def __init__(self, size):
        self.rgb = np.zeros((size, size, 3), np.float32)
        self.a = np.zeros((size, size), np.float32)
        self.n = np.zeros((size, size, 3), np.float32)
        self.n[...] = (128, 128, 255)

    def stamp(self, part, cx, cy, turn, scale, box):
        """`part` (rgb, alpha, normal crops) turned `turn` degrees and scaled, centred at cx, cy, clipped to box."""
        rgb, al, nr = part["rgb"], part["alpha"], part["nrm"]
        size = (max(int(al.shape[1] * scale), 3), max(int(al.shape[0] * scale), 3))

        def tf(img):
            return np.asarray(Image.fromarray(img).resize(size, Image.LANCZOS).rotate(turn, Image.BICUBIC, expand=True),
                              np.float32)
        la = tf((al * 255).astype(np.uint8)) / 255
        lc = tf(rgb.astype(np.uint8))
        ln = tf(nr.astype(np.uint8))
        r = math.radians(turn)
        nx, ny = ln[..., 0] / 127.5 - 1, ln[..., 1] / 127.5 - 1
        ln = np.stack([(nx * math.cos(r) - ny * math.sin(r) + 1) * 127.5,
                       (nx * math.sin(r) + ny * math.cos(r) + 1) * 127.5, ln[..., 2]], -1)
        x0, y0 = int(cx - la.shape[1] / 2), int(cy - la.shape[0] / 2)
        bx0, by0, bx1, by1 = box
        ax0, ay0 = max(x0, bx0), max(y0, by0)
        ax1, ay1 = min(x0 + la.shape[1], bx1), min(y0 + la.shape[0], by1)
        if ax1 <= ax0 or ay1 <= ay0:
            return
        sub = (slice(ay0 - y0, ay1 - y0), slice(ax0 - x0, ax1 - x0))
        w = la[sub][..., None]
        self.rgb[ay0:ay1, ax0:ax1] = self.rgb[ay0:ay1, ax0:ax1] * (1 - w) + lc[sub] * w
        self.n[ay0:ay1, ax0:ax1] = self.n[ay0:ay1, ax0:ax1] * (1 - w) + ln[sub] * w
        self.a[ay0:ay1, ax0:ax1] = np.maximum(self.a[ay0:ay1, ax0:ax1], la[sub])

    def line(self, pts, rgb, width):
        layer = Image.new("L", self.a.shape[::-1])
        ImageDraw.Draw(layer).line(pts, fill=255, width=width)
        sa = np.asarray(layer, np.float32) / 255
        self.rgb = self.rgb * (1 - sa[..., None]) + np.asarray(rgb, np.float32) * sa[..., None]
        self.a = np.maximum(self.a, sa)

    def save(self, name, out):
        rgb = cu.dilate(self.rgb, (self.a > 0.5).astype(np.float32))
        cu.save(out, name, rgb, self.a * 255, self.n)


def parts(colour, alpha, normal, lo, hi, keep=None, size=None, erode=0):
    """Connected components of `alpha` (> 0.5) between lo and hi texels: dicts of rgb, alpha, nrm crops, their long
    axis (degrees, image x right, y up) and mean colour."""
    from scipy import ndimage
    c = cu.load(colour, "RGB", size)
    a = cu.load(alpha, "L", size) / 255 if alpha else (c.max(-1) > 28).astype(np.float32)
    n = cu.load(normal, "RGB", size)
    solid = a > 0.5
    # erode > 0: parts that touch in the photo (celandine's leaves and stalks) are cut apart at their narrow joins,
    # then each grown back inside the coverage
    lab, _ = ndimage.label(ndimage.binary_erosion(solid, iterations=erode) if erode else solid)
    out = []
    for i, sl in enumerate(ndimage.find_objects(lab)):
        if erode:
            sl = tuple(slice(max(s.start - erode, 0), s.stop + erode) for s in sl)
            m = (ndimage.binary_dilation(lab[sl] == i + 1, iterations=erode) & solid[sl]).astype(np.float32) * a[sl]
        else:
            m = (lab[sl] == i + 1).astype(np.float32) * a[sl]
        area = int((m > 0.5).sum())
        if not lo <= area <= hi:
            continue
        ys, xs = np.nonzero(m > 0.5)
        evals, evecs = np.linalg.eigh(np.cov(np.stack([xs - xs.mean(), ys - ys.mean()])))
        axis = evecs[:, 1]
        mean = (c[sl] * (m > 0.5)[..., None]).reshape(-1, 3).sum(0) / max(area, 1)
        p = dict(rgb=c[sl], alpha=m, nrm=n[sl], axis=math.degrees(math.atan2(-axis[1], axis[0])), mean=mean,
                 elong=evals[1] / max(evals[0], 1e-6), box=(sl[1].start, sl[0].start, sl[1].stop, sl[0].stop))
        if keep is None or keep(p):
            out.append(p)
    return out


def green(p):
    r, g, b = p["mean"]
    return g > r * 1.03 and g > b * 1.2 and p["elong"] < 12


def sprig(atlas, rng, ox, oy, pool, count, leaf_size, stem_rgb, stem_w, triple=False, flowers=None, upright=0.0):
    """A stem from the tile's bottom centre up, leaves stamped alternately along it (in threes: bramble)."""
    bend = rng.uniform(-0.3, 0.3)
    pts = [(ox + T * (0.5 + bend * math.sin(math.pi * s) * 0.5), oy + T * (0.97 - 0.88 * s)) for s in np.linspace(0, 1, 20)]
    atlas.line(pts, stem_rgb, stem_w)
    box = (ox, oy, ox + T, oy + T)
    for k in range(count):
        s = (k + 0.7) / (count + 0.3)
        px, py = pts[min(int(s * 19), 19)]
        side = 1 if k % 2 else -1
        leaf = pool[int(rng.integers(len(pool)))]
        size = leaf_size * (1.0 - 0.35 * s) * rng.uniform(0.85, 1.1)
        scale = size * T / max(leaf["alpha"].shape)
        for j in ((-1, 0, 1) if triple else (0,)):
            # (round 10) bramble's three leaflets used to sit 40 degrees apart at one reach, so the three full-size
            # round hazel leaves stacked into one bright ball: spread them and let the side ones reach further
            angle = 90 - side * rng.uniform(35, 70) * (1 - upright) + j * (60 if triple else 40) * side
            turn = angle - leaf["axis"]
            reach = size * T * (0.5 if (triple and j) else 0.33)
            a = math.radians(angle)
            atlas.stamp(leaf, px + math.cos(a) * reach, py - math.sin(a) * reach, turn,
                        scale * ((0.62 if triple else 0.8) if j else (0.8 if triple else 1.0)), box)
    if flowers:
        f = flowers[int(rng.integers(len(flowers)))]
        atlas.stamp(f, pts[-1][0], pts[-1][1] + 4, rng.uniform(0, 360), leaf_size * 0.8 * T / max(f["alpha"].shape),
                    box)


def shrubs(out, seed=31):
    rng = np.random.default_rng(seed)
    at = Atlas(4 * T)
    tex = PH / "periwinkle_plant" / "textures"
    peri = parts(tex / "periwinkle_plant_diff_2k.jpg", None, tex / "periwinkle_plant_nor_gl_2k.jpg", 2500, 60000,
                 keep=green)
    acg = lambda s: (ACG / s / f"{s}_1K-PNG_Color.png", ACG / s / f"{s}_1K-PNG_Opacity.png",  # noqa: E731
                     ACG / s / f"{s}_1K-PNG_NormalGL.png")
    beech = parts(*acg("LeafSet024"), 3000, 200000)
    hazel = parts(*acg("LeafSet009"), 3000, 200000)
    holly = parts(*acg("LeafSet022"), 3000, 200000)
    for h in holly:  # dark, glossy evergreen
        h["rgb"] = h["rgb"] * np.array([0.55, 0.72, 0.5])
    for h in hazel:  # (round 10) bramble: the hazel photo is a pale autumn yellow-green; bramble leaves are dark green
        h["rgb"] = h["rgb"] * np.array([0.5, 0.68, 0.42])
    print(f"  shrubs: {len(peri)} periwinkle, {len(beech)} beech, {len(hazel)} hazel, {len(holly)} holly leaves")
    rows = [(peri, 14, 0.24, (70, 52, 40), 3, False), (beech, 8, 0.3, (88, 70, 52), 4, False),
            (hazel, 5, 0.22, (96, 40, 44), 5, True), (holly, 8, 0.26, (60, 70, 40), 4, False)]
    for r, (pool, count, size, stem, w, triple) in enumerate(rows):
        for c in range(4):
            sprig(at, rng, c * T, r * T, pool, count + int(rng.integers(-1, 3)), size, stem, w, triple)
    at.save("rich_shrubs", out)


def herbs(out, seed=37):
    rng = np.random.default_rng(seed)
    at = Atlas(4 * T)
    s = PH / "shrub_sorrel_01" / "textures"
    sorrel = parts(s / "shrub_sorrel_01_diff_2k.jpg", s / "shrub_sorrel_01_alpha_2k.jpg", s / "shrub_sorrel_01_nor_gl_2k.jpg",
                   6000, 400000)
    sorrel_leaf = [p for p in sorrel if green(p)] or sorrel
    c = PH / "celandine_01" / "textures"
    cel = parts(c / "celandine_01_diff_2k.jpg", c / "celandine_01_alpha_2k.jpg", c / "celandine_01_nor_gl_2k.jpg",
                2500, 300000, erode=14)
    cel_leaf = [p for p in cel if p["mean"][1] > p["mean"][0] and p["mean"][1] > p["mean"][2] * 1.05 and p["elong"] < 2.2 and p["alpha"].sum() > 12000]
    cel_flower = [p for p in cel if p["mean"][0] > 150 and p["mean"][1] > 120 and p["mean"][2] < 90]
    pt = PH / "periwinkle_plant" / "textures"
    peri = parts(pt / "periwinkle_plant_diff_2k.jpg", None, pt / "periwinkle_plant_nor_gl_2k.jpg", 2500, 80000)
    peri_leaf = [p for p in peri if green(p)]
    peri_flower = [p for p in peri if p["mean"][0] > p["mean"][1] * 1.3 and p["mean"][2] > p["mean"][1]]
    white = []
    for f in peri_flower:  # wood anemone: the five-petalled flower, whitened
        lum = f["rgb"].mean(-1, keepdims=True)
        white.append(dict(f, rgb=np.clip(lum * 0.25 + 175 + (f["rgb"] - lum) * 0.08, 0, 255)))
    print(f"  herbs: {len(sorrel_leaf)} sorrel, {len(cel_leaf)}+{len(cel_flower)} celandine, "
          f"{len(peri_leaf)}+{len(peri_flower)} periwinkle")
    box = lambda r, k: (k * T, r * T, k * T + T, r * T + T)  # noqa: E731
    # row 0: wood sorrel -- trefoils on thin stalks, a low rosette seen from the side
    for k in range(4):
        for j in range(int(rng.integers(4, 7))):
            x = k * T + T * rng.uniform(0.2, 0.8)
            top = r0 = T * rng.uniform(0.25, 0.6)
            at.line([(x, T * 0.98), (x + rng.uniform(-12, 12), r0)], (120, 140, 90), 2)
            leaf = sorrel_leaf[int(rng.integers(len(sorrel_leaf)))]
            at.stamp(leaf, x, top, rng.uniform(-25, 25), T * rng.uniform(0.3, 0.42) / max(leaf["alpha"].shape),
                     box(0, k))
    # row 1: lesser celandine; row 2: periwinkle (pink) and wood anemone (white)
    for k in range(4):
        sprig(at, rng, k * T, T, cel_leaf, 6, 0.3, (90, 110, 60), 3, flowers=cel_flower, upright=0.3)
        sprig(at, rng, k * T, 2 * T, peri_leaf, 7, 0.22, (80, 90, 50), 3,
              flowers=white if k < 2 else peri_flower, upright=0.2)
    # row 3: foxglove spikes, bells drawn hanging along one side of a stalk
    for k in range(4):
        ox, oy = k * T, 3 * T
        x = ox + T * 0.5
        at.line([(x, oy + T * 0.99), (x + rng.uniform(-6, 6), oy + T * 0.04)], (70, 90, 50), 4)
        tint = np.array([200, 80, 160]) * rng.uniform(0.85, 1.05) if k < 3 else np.array([225, 215, 220])
        for b in range(int(rng.integers(9, 14))):
            t = b / 12
            by = oy + T * (0.1 + 0.62 * t)
            bw, bh = T * (0.07 + 0.05 * t), T * (0.1 + 0.05 * t)
            bx = x + (bw * 0.8 if b % 2 else -bw * 0.8)
            yy, xx = np.mgrid[0:int(bh * 2), 0:int(bw * 2)]
            e = ((xx - bw) / bw) ** 2 + ((yy - bh) / bh) ** 2
            al = np.clip((1 - e) * 4, 0, 1)
            shade = 0.65 + 0.35 * (yy / (2 * bh))  # lighter at the mouth
            rgb = tint[None, None] * shade[..., None]
            spots = (rng.random(al.shape) > 0.985) & (yy > bh)
            rgb[spots] = (60, 20, 50)
            nrm = np.dstack([128 + (xx - bw) / bw * 60, 128 - (yy - bh) / bh * 40, np.full(al.shape, 230.0)])
            at.stamp(dict(rgb=np.clip(rgb, 0, 255), alpha=al, nrm=np.clip(nrm, 0, 255)), bx, by, 0, 1.0, box(3, k))
    at.save("rich_herbs", out)


def grass(out):
    g = PH / "grass_medium_02" / "textures"
    size = 1024
    a = cu.load(g / "grass_medium_02_alpha_2k.jpg", "L", size)
    rgb = cu.dilate(cu.load(g / "grass_medium_02_diff_2k.jpg", "RGB", size), (a > 128).astype(np.float32))
    cu.save(out, "rich_grass", rgb, a, cu.load(g / "grass_medium_02_nor_gl_2k.jpg", "RGB", size))
    blades = parts(g / "grass_medium_02_diff_2k.jpg", g / "grass_medium_02_alpha_2k.jpg",
                   g / "grass_medium_02_nor_gl_2k.jpg", 300, 10 ** 6, size=size)
    rects = []
    for b in blades:
        x0, y0, x1, y1 = b["box"]
        if y1 - y0 > 2.5 * (x1 - x0) and y1 - y0 > 120:  # upright blades only (the atlas' tip is up)
            rects.append([round(x0 / size, 4), round(y0 / size, 4), round(x1 / size, 4), round(y1 / size, 4)])
    (out / "rich_grass.json").write_text(json.dumps({"blades": rects}) + "\n")
    print(f"  grass: {len(rects)} blades")


def spruce(out, seed=41):
    """Needle branchlets drawn: a twig, needles both sides, younger (lighter) toward the tip."""
    rng = np.random.default_rng(seed)
    S = 512
    at = Atlas(S)
    t = S // 2
    for k in range(4):
        ox, oy = (k % 2) * t, (k // 2) * t
        pts = [(ox + t * 0.5 + t * 0.06 * math.sin(3 * s), oy + t * (0.98 - 0.94 * s)) for s in np.linspace(0, 1, 16)]
        layer = Image.new("RGBA", (S, S))
        d = ImageDraw.Draw(layer)
        for side in (1, 2):
            for s in np.linspace(0, 1, 6)[1:-1]:  # side shoots
                i = int(s * 15)
                ang = math.radians(90 - (55 if side == 1 else -55) - rng.uniform(-10, 10))
                L = t * (0.42 - 0.25 * s)
                x0, y0 = pts[i]
                d.line([(x0, y0), (x0 + math.cos(ang) * L, y0 - math.sin(ang) * L)], fill=(70, 55, 35, 255), width=2)
                for q in np.linspace(0, 1, 18):
                    bx, by = x0 + math.cos(ang) * L * q, y0 - math.sin(ang) * L * q
                    for sgn in (-1, 1):
                        na = ang + sgn * math.radians(rng.uniform(45, 70))
                        nl = t * rng.uniform(0.035, 0.05)
                        col = tuple(int(v) for v in np.array([34, 62, 30]) * rng.uniform(0.8, 1.2) + q * np.array([20, 30, 10]))
                        d.line([(bx, by), (bx + math.cos(na) * nl, by - math.sin(na) * nl)], fill=col + (255,), width=3)
        d.line(pts, fill=(80, 60, 38, 255), width=4)
        for i, (x0, y0) in enumerate(pts):
            for sgn in (-1, 1):
                na = math.radians(90 + sgn * rng.uniform(40, 70))
                nl = t * 0.05
                col = tuple(int(v) for v in np.array([30, 58, 28]) * rng.uniform(0.85, 1.2))
                d.line([(x0, y0), (x0 + math.cos(na) * nl, y0 - math.sin(na) * nl)], fill=col + (255,), width=3)
        px = np.asarray(layer, np.float32)
        w = px[..., 3:4] / 255
        at.rgb = at.rgb * (1 - w) + px[..., :3] * w
        at.a = np.maximum(at.a, px[..., 3] / 255)
    # a soft rounded normal per needle cluster: blur the coverage into a height
    h = np.asarray(Image.fromarray((at.a * 255).astype(np.uint8)).filter(ImageFilter.GaussianBlur(2)), np.float32)
    gy, gx = np.gradient(h)
    at.n = np.dstack([128 - gx * 2, 128 + gy * 2, np.full_like(h, 235)]).clip(0, 255)
    at.save("rich_spruce", out)


def fungi(out, seed=43):
    """Mushroom skins, 4 columns of 128 x 512: u round the cap, v from the apex (top) to the rim; the last one the
    stem (v from the cap down)."""
    rng = np.random.default_rng(seed)
    S, W = 512, 128
    rgb = np.zeros((S, S, 3), np.float32)
    yy, xx = np.mgrid[0:S, 0:W] / np.array([S, W])[:, None, None]
    noise = lambda cells: np.asarray(Image.fromarray((rng.random((cells, cells // 4 or 1)) * 255).astype(np.uint8))  # noqa: E731
                                     .resize((W, S), Image.BICUBIC), np.float32) / 255
    caps = [((96, 58, 30), (150, 110, 70)), ((190, 30, 18), (230, 120, 40)), ((170, 120, 50), (210, 170, 100))]
    for k, (apex, rim) in enumerate(caps):
        t = yy ** 0.8
        col = np.array(apex)[None, None] * (1 - t[..., None]) + np.array(rim)[None, None] * t[..., None]
        col *= (0.85 + 0.3 * noise(32))[..., None]
        if k == 1:  # fly agaric: white warts
            spots = noise(48) > 0.78
            col[spots & (yy < 0.85)] = (235, 230, 215)
        col[yy > 0.94] *= 0.6  # the gills' shadow under the rim
        rgb[:, k * W:(k + 1) * W] = col
    stem = np.array([225, 215, 195])[None, None] * (0.8 + 0.2 * noise(64))[..., None] * (1 - 0.35 * yy[..., None])
    rgb[:, 3 * W:] = stem
    nrm = np.zeros((S, S, 3), np.float32)
    nrm[...] = (128, 128, 255)
    cu.save(out, "rich_fungi", rgb, None, nrm)


def drift(out, seed=47):
    tile = 512
    at = Atlas(2 * tile)
    rng = np.random.default_rng(seed)
    for t, s in enumerate(["ScatteredLeaves008"] * 4):
        src = ACG / s
        c = cu.load(src / f"{s}_2K-JPG_Color.jpg")
        o = cu.load(src / f"{s}_2K-JPG_Opacity.jpg", "L") / 255 if (src / f"{s}_2K-JPG_Opacity.jpg").exists() \
            else np.ones(c.shape[:2], np.float32)
        n = cu.load(src / f"{s}_2K-JPG_NormalGL.jpg")
        x, y = (int(v) for v in rng.integers(0, 2048, 2))

        def crop(img):
            w = np.roll(np.roll(img, -y, 0), -x, 1)[:1024, :1024]
            return np.asarray(Image.fromarray(w.astype(np.uint8)).resize((tile, tile), Image.LANCZOS), np.float32)
        oy, ox = (t // 2) * tile, (t % 2) * tile
        at.rgb[oy:oy + tile, ox:ox + tile] = crop(c)
        at.n[oy:oy + tile, ox:ox + tile] = crop(n)
        at.a[oy:oy + tile, ox:ox + tile] = crop(o * 255) / 255 * cu.blotch(rng, tile)
    at.save("rich_drift", out)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--out", type=Path, default=OUT)
    args = ap.parse_args()
    args.out.mkdir(parents=True, exist_ok=True)
    for fn in (shrubs, herbs, grass, spruce, fungi, drift):
        fn(args.out)
    (args.out / "credits_rich.json").write_text(json.dumps(CREDITS, indent=1) + "\n")
    print(f"convert_undergrowth_rich: -> {args.out}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
