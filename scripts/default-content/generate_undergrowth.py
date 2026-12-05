"""Procedural forest undergrowth for @OP_ForestGround (owner, 2026-11-06: "fix and extend" -- ferns, low bushes,
saplings and leaf litter on the forest floor). Every shape is generated here from a seed; only the photographs are
third-party, CC0 (convert_undergrowth.py: Poly Haven's Fern 02, Nettle Plant and Pine Sapling Small, ambientCG's
Scattered Leaves 007). No shape or texture of any Fab asset is used.

build_forest_ground.py imports this and writes each plant as an MLOD; the levels come back in its frame (x right,
y up, z forward; faces wound outward -- cross(p1 - p0, p2 - p0) along the side they show -- normals INWARD, as
PoseidonFormats reads a model; v runs down the image).

* fern: 7-13 fronds from a crown, each an arched strip of the photographed frond (one of five), drooping toward the
  tip; normals from a dome over the crown, so the plant shades as one mass.
* bush: a low rounded shrub of leafy sprig cards rooted inside an ellipsoid and pointing out of it (the hedges'
  method, generate_hedges.py), deeper sprigs turned darker.
* sapling: a thin bark trunk with sprig cards in a narrow crown.
* litter: a flat, slightly domed card of fallen leaves, one of four cut-outs, hugging the ground.

Plants carry `map=bush` on their first level, so the renderer sways them with the wind, bends their normals round
the crown, gives them the foliage look and a per-instance tint; their first level casts no shadow (the second does,
as the hedges). Levels end in a few large cards.
"""

import math

import numpy as np

# where the five photographed fronds lie in fern.jpg (u0, v0 tip, u1, v1 stem; measured from fern_02's alpha map)
FRONDS = [(0.088, 0.112, 0.235, 0.949), (0.313, 0.025, 0.455, 0.763), (0.508, 0.027, 0.659, 0.500),
          (0.512, 0.511, 0.628, 0.965), (0.714, 0.109, 0.837, 0.896)]
# the 2 x 2 sprig and litter atlases (u0, v0 top, u1, v1 bottom)
TILES = [(0.0, 0.0, 0.5, 0.5), (0.5, 0.0, 1.0, 0.5), (0.0, 0.5, 0.5, 1.0), (0.5, 0.5, 1.0, 1.0)]

# level resolutions: the near level to ~15 m, the middle to ~35 m, then cards (at the 1280x720 lod width 0.092/m)
PLANT_RES = (0.5, 1.4, 3.2)
LITTER_RES = (0.5, 1.8)


class Mesh:
    def __init__(self):
        self.pos, self.nrm, self.uv, self.faces, self.fmat = [], [], [], [], []
        self.textures = []

    def tex(self, name):
        if name not in self.textures:
            self.textures.append(name)
        return self.textures.index(name)

    def vert(self, p, n_out, uv):
        self.pos.append(np.asarray(p, np.float64))
        n = np.asarray(n_out, np.float64)
        self.nrm.append(-n / max(np.linalg.norm(n), 1e-9))  # (inward, as PoseidonFormats reads)
        self.uv.append(uv)
        return len(self.pos) - 1

    def tri(self, a, b, c, texture, both=False):
        t = self.tex(texture)
        self.faces.append((a, b, c))
        self.fmat.append(t)
        if both:
            self.faces.append((a, c, b))
            self.fmat.append(t)

    def level(self, res, props=()):
        n = len(self.pos)
        return dict(res=res, pos=np.array(self.pos).reshape(-1, 3), nrm=np.array(self.nrm).reshape(-1, 3),
                    uv=np.array(self.uv, np.float64).reshape(-1, 2), vflags=np.zeros(n, np.uint32),
                    faces=np.array(self.faces, np.int64).reshape(-1, 3), fmat=np.array(self.fmat, np.int64),
                    fflags=np.zeros(len(self.faces), np.uint32), textures=list(self.textures), sels={},
                    props=list(props))


def strip(mesh, spine, across, widths, rect, texture, normal_fn, both=True):
    """A ribbon along `spine` (k points, base first), `widths` its full width at each, mapped to `rect` (u0, v0 tip,
    u1, v1 base)."""
    u0, v0, u1, v1 = rect
    k = len(spine)
    rows = []
    for i, (p, a, w) in enumerate(zip(spine, across, widths)):
        v = v1 + (v0 - v1) * i / (k - 1)
        left, right = p - a * w * 0.5, p + a * w * 0.5
        rows.append((mesh.vert(left, normal_fn(left), (u0, v)), mesh.vert(right, normal_fn(right), (u1, v))))
    up_side = np.cross(spine[-1] - spine[0], across[0])  # (the side the strip's front faces)
    for (a, b), (c, d) in zip(rows, rows[1:]):
        pa, pb, pc = mesh.pos[a], mesh.pos[b], mesh.pos[c]
        if np.dot(np.cross(pb - pa, pc - pa), up_side) < 0:
            mesh.tri(a, b, c, texture, both)
            mesh.tri(b, d, c, texture, both)
        else:
            mesh.tri(a, c, b, texture, both)
            mesh.tri(b, c, d, texture, both)


def dome_normal(centre, lift=0.6):
    def fn(p):
        d = np.asarray(p) - centre
        d[1] = max(d[1], 0.0) + lift
        return d
    return fn


# ---------------------------------------------------------------- fern
def fern(seed, texture, size_range=(0.75, 1.3), count_range=(7, 14), shadow=True):
    rng = np.random.default_rng(seed)
    count = int(rng.integers(*count_range))
    size = rng.uniform(*size_range)  # frond length, m
    fronds = []
    for i in range(count):
        az = 2 * math.pi * (i + rng.uniform(-0.3, 0.3)) / count
        fronds.append(dict(az=az, el=math.radians(rng.uniform(48, 80)), length=size * rng.uniform(0.7, 1.15),
                           droop=rng.uniform(0.2, 0.55), rect=FRONDS[int(rng.integers(len(FRONDS)))],
                           twist=rng.uniform(-0.35, 0.35), keep=rng.uniform()))
    centre = np.array([0.0, size * 0.25, 0.0])
    levels = []
    for li, (share, segments) in enumerate(((1.0, 6), (0.55, 3), (0.3, 1))):
        mesh = Mesh()
        # the fronds a level keeps: a share of them, never fewer than three
        kept = sorted(fronds, key=lambda f: f["keep"])[:max(3, int(round(share * count)))]
        for f in kept:
            h = np.array([math.cos(f["az"]), 0.0, math.sin(f["az"])])
            up = np.array([0.0, 1.0, 0.0])
            L = f["length"] * (1.0 if li < 2 else 1.08)
            p0 = h * 0.04
            p1 = p0 + (h * math.cos(f["el"]) + up * math.sin(f["el"])) * L * 0.6
            p2 = p0 + h * L * 0.8 * math.cos(f["el"] * 0.55) + up * L * (math.sin(f["el"]) * 0.6 - f["droop"] * 0.3)
            p2[1] = max(p2[1], 0.03)
            ts = np.linspace(0, 1, segments + 1)
            spine = [(1 - t) ** 2 * p0 + 2 * (1 - t) * t * p1 + t * t * p2 for t in ts]
            side = np.cross(up, h)
            across = []
            for t in ts:
                # the frond's blade turns a little about its rib toward the tip
                a = side * math.cos(f["twist"] * t) + up * math.sin(f["twist"] * t)
                across.append(a / np.linalg.norm(a))
            u0, v0, u1, v1 = f["rect"]
            width = L * (u1 - u0) / (v1 - v0) * 1.15
            widths = [width] * len(ts)
            strip(mesh, spine, across, widths, f["rect"], texture, dome_normal(centre))
        props = plant_props(li, shadow)
        levels.append(mesh.level(PLANT_RES[li], props))
    return levels


# ---------------------------------------------------------------- sprig cards (bush, sapling crown)
def sprig_cards(mesh, rng, cards, body_centre, radii, texture, scale, tile_choice, dark_floor, tiles=None):
    rx, ry, rz = radii
    for c in cards:
        if c["skip"]:
            continue
        p = c["p"]
        out = (p - body_centre) / np.array([rx * rx, ry * ry, rz * rz])
        out = out / max(np.linalg.norm(out), 1e-9)
        axis = out + c["bend"] + np.array([0.0, 0.35, 0.0])
        axis /= np.linalg.norm(axis)
        side = np.cross(axis, [0.0, 1.0, 0.0])
        if np.linalg.norm(side) < 1e-3:
            side = np.array([1.0, 0.0, 0.0])
        side /= np.linalg.norm(side)
        other = np.cross(axis, side)
        across = side * math.cos(c["roll"]) + other * math.sin(c["roll"])
        length = c["length"] * scale
        base = p - axis * length * 0.1
        u0, v0, u1, v1 = (tiles or TILES)[tile_choice(c)]
        if c["flip"]:
            u0, u1 = u1, u0
        # body normals, deeper sprigs turned down (the interior reads darker: models carry no AO)
        dark = min(max((0.95 - c["depth"]) / 0.6, 0.0), 1.0) * dark_floor

        def nfn(q):
            d = (np.asarray(q) - body_centre) / np.array([rx, ry, rz])
            d = d / max(np.linalg.norm(d), 1e-9) + np.array([0.0, 0.3, 0.0])
            return d * (1 - 0.6 * dark) + np.array([0.0, -0.5, 0.0]) * dark
        strip(mesh, [base, base + axis * length], [across, across], [length * 0.62, length * 0.62],
              (u0, v0, u1, v1), texture, nfn)


def body_cards(rng, n, centre, radii, length, inner=0.35):
    out = []
    for _ in range(n):
        d = rng.normal(size=3)
        d /= np.linalg.norm(d)
        d[1] = abs(d[1]) * 0.9 + 0.1 * rng.uniform()  # (the upper part of the body, not under the ground)
        depth = rng.uniform(inner, 0.95) if rng.uniform() < 0.3 else 0.78 + 0.2 * math.sqrt(rng.uniform())
        p = centre + d * np.array(radii) * depth
        p[1] = max(p[1], 0.05)
        out.append(dict(p=p, depth=depth, length=rng.uniform(*length), roll=rng.uniform(0, math.pi),
                        bend=rng.normal(0, 0.4, 3), flip=bool(rng.integers(2)), keep=rng.uniform(), skip=False,
                        tile=int(rng.integers(4))))
    return out


def bush(seed, texture):
    rng = np.random.default_rng(seed)
    h = rng.uniform(0.6, 1.3)
    rx, rz = h * rng.uniform(0.45, 0.7), h * rng.uniform(0.45, 0.7)
    centre = np.array([0.0, h * 0.42, 0.0])
    radii = (rx, h * 0.55, rz)
    skin = 4 * math.pi * ((rx * rz + rx * radii[1] + rz * radii[1]) / 3)
    n = int(np.clip(skin * 26, 60, 190))
    cards = body_cards(rng, n, centre, radii, (0.35, 0.6))
    levels = []
    for li, (share, scale) in enumerate(((1.0, 1.0), (0.33, 1.55), (0.1, 2.4))):
        mesh = Mesh()
        for c in cards:
            c["skip"] = c["keep"] >= share
        sprig_cards(mesh, rng, cards, centre, radii, texture, scale, lambda c: c["tile"], 1.0)
        props = [("map", "bush"), ("lodnoshadow", "1")] if li == 0 else []
        levels.append(mesh.level(PLANT_RES[li], props))
    return levels


def trunk(mesh, height, r0, sides, rings, bark, lean):
    """A tapered bark cylinder, base at the origin."""
    idx = []
    for j in range(rings + 1):
        t = j / rings
        r = r0 * (1 - 0.8 * t)
        c = lean * t * t * height + np.array([0.0, t * height, 0.0])
        row = []
        for i in range(sides + 1):
            a = 2 * math.pi * i / sides
            d = np.array([math.cos(a), 0.0, math.sin(a)])
            row.append(mesh.vert(c + d * r, d, (i / sides, (1 - t) * height / 0.6)))
        idx.append(row)
    for j in range(rings):
        for i in range(sides):
            a, b, c, d = idx[j][i], idx[j][i + 1], idx[j + 1][i], idx[j + 1][i + 1]
            pa, pb, pc = mesh.pos[a], mesh.pos[b], mesh.pos[c]
            out = pa - np.array([0.0, pa[1], 0.0])
            if np.dot(np.cross(pb - pa, pc - pa), out) > 0:
                mesh.tri(a, b, c, bark)
                mesh.tri(b, d, c, bark)
            else:
                mesh.tri(a, c, b, bark)
                mesh.tri(b, c, d, bark)


def sapling(seed, texture, bark):
    rng = np.random.default_rng(seed)
    height = rng.uniform(1.4, 3.0)
    r0 = rng.uniform(0.018, 0.035)
    lean = np.array([rng.normal(0, 0.06), 0.0, rng.normal(0, 0.06)])
    crown_base, crown_top = height * rng.uniform(0.3, 0.45), height * 1.04
    centre = np.array([0.0, (crown_base + crown_top) / 2, 0.0]) + lean * height * 0.5
    radii = (height * rng.uniform(0.18, 0.28), (crown_top - crown_base) / 2, height * rng.uniform(0.18, 0.28))
    n = int(np.clip(height * 30, 40, 90))
    cards = body_cards(rng, n, centre, radii, (0.3, 0.5), inner=0.2)
    for c in cards:
        c["p"][1] = max(c["p"][1], crown_base)
    levels = []
    for li, (share, scale, sides, rings) in enumerate(((1.0, 1.0, 6, 4), (0.33, 1.5, 4, 2), (0.12, 2.3, 3, 1))):
        mesh = Mesh()
        trunk(mesh, height * 0.92, r0, sides, rings, bark, lean)
        for c in cards:
            c["skip"] = c["keep"] >= share
        sprig_cards(mesh, rng, cards, centre, radii, texture, scale, lambda c: c["tile"], 0.8)
        props = [("map", "bush"), ("lodnoshadow", "1")] if li == 0 else []
        levels.append(mesh.level(PLANT_RES[li], props))
    return levels


# ---------------------------------------------------------------- litter
def litter(seed, texture, tile):
    rng = np.random.default_rng(seed)
    size = rng.uniform(1.4, 2.6)
    u0, v0, u1, v1 = TILES[tile]
    if rng.integers(2):
        u0, u1 = u1, u0
    levels = []
    for li, n in enumerate((3, 2)):
        mesh = Mesh()
        grid = []
        for j in range(n):
            row = []
            for i in range(n):
                s, t = i / (n - 1), j / (n - 1)
                x, z = (s - 0.5) * size, (t - 0.5) * size
                # domed a few centimetres in the middle, the rim on the ground
                y = 0.035 * (1 - (2 * s - 1) ** 2) * (1 - (2 * t - 1) ** 2) if n > 2 else 0.0
                row.append(mesh.vert((x, y, z), (0.0, 1.0, 0.0), (u0 + (u1 - u0) * s, v0 + (v1 - v0) * t)))
            grid.append(row)
        for j in range(n - 1):
            for i in range(n - 1):
                a, b, c, d = grid[j][i], grid[j][i + 1], grid[j + 1][i], grid[j + 1][i + 1]
                pa, pb, pc = mesh.pos[a], mesh.pos[b], mesh.pos[c]
                if np.cross(pb - pa, pc - pa)[1] > 0:
                    mesh.tri(a, b, c, texture)
                    mesh.tri(b, d, c, texture)
                else:
                    mesh.tri(a, c, b, texture)
                    mesh.tri(b, c, d, texture)
        # no shadow at all: a leaf layer on the ground casts none worth drawing
        levels.append(mesh.level(LITTER_RES[li], [("lodnoshadow", "1")]))
    return levels


def plant_props(li, shadow=True):
    """map=bush on the first level; no shadow from the first level, or from any level when `shadow` is off (small
    plants: their shadow is not worth its cost)."""
    out = [("map", "bush")] if li == 0 else []
    if li == 0 or not shadow:
        out.append(("lodnoshadow", "1"))
    return out


def tris(levels):
    return [len(l["faces"]) for l in levels]
