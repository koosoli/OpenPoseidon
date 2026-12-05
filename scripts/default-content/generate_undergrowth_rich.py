"""UNDERGROWTH-RICH (owner, 2026-11-07: "other plants for the forest ground ... it needs to be as busy as the references
... but without adding too much cost"): the extra forest-floor species, every shape generated here from a seed (GPL,
ours); the photo atlases are convert_undergrowth_rich.py's (CC0 leaves, drawn needles, bells and mushroom skins).

Same frame and conventions as generate_undergrowth.py (x right, y up, z forward, faces outward, normals inward, v down).
Every species has three levels at RICH_RES, the last a handful of cards, so a plant still reads at 40-80 m for a few
triangles. Small plants (herbs, grass, mushrooms, carpets, drifts) cast no shadow at any level; tall ones (bracken,
saplings, holly, bramble) only from their middle level.

  bracken      upright stalk, 3-6 fronds held level at the top (the fern photo), 0.7-1.5 m
  fern_low     a small low fern, 0.3-0.55 m fronds
  shrub        bilberry / holly-like: sprig cards round a low ellipsoid (rich_shrubs rows 0, 3)
  sapling      beech (rich_shrubs row 1) on a thin trunk
  spruce       young spruce: trunk and whorls of needle cards, 0.6-2.2 m (rich_spruce)
  bramble      3-6 arching canes, leaf sprigs along them (rich_shrubs row 2)
  herbs        a patch of small crossed cards: wood sorrel, celandine, anemone/periwinkle (rich_herbs rows 0-2)
  foxglove     a rosette of leaf cards and 1-3 crossed flower spikes (rich_herbs row 3)
  grass        a clump of arched blades (rich_grass), sedges in the shade, grass in the light
  fungi        1-6 mushrooms: stem and domed cap (rich_fungi), brown, fly agaric or ochre
  drift        a wide card of fallen leaves (rich_drift)
"""

import math

import numpy as np

import generate_undergrowth as ug
from generate_undergrowth import Mesh, strip, dome_normal


def plant_props(li, shadow=True):
    """map=bush on the first level; with `shadow` every level casts (alpha-tested cards), so a bush shades itself and the
    plants round it, near the camera too (owner 2026-11-07: leaves self-shadow). Small plants (shadow off) cast none."""
    out = [("map", "bush")] if li == 0 else []
    if not shadow:
        out.append(("lodnoshadow", "1"))
    return out

RICH_RES = (0.5, 1.6, 4.0)
TILES4 = [(c / 4, r / 4, (c + 1) / 4, (r + 1) / 4) for r in range(4) for c in range(4)]


def tile(row, col):
    return TILES4[row * 4 + col]


def card(mesh, base, up, side, height, width, rect, texture, nfn, bend=0.0, segments=1):
    """An upright card from `base`, `height` along `up` (bent forward by `bend` m at the top), mapped to `rect`."""
    fwd = np.cross(side, up)
    ts = np.linspace(0, 1, segments + 1)
    spine = [base + up * height * t + fwd * bend * t * t for t in ts]
    strip(mesh, spine, [side] * len(ts), [width] * len(ts), rect, texture, nfn)


def bracken(seed, texture):
    rng = np.random.default_rng(seed)
    h = rng.uniform(0.7, 1.5)
    n = int(rng.integers(3, 7))
    lean = np.array([rng.normal(0, 0.08), 0, rng.normal(0, 0.08)])
    top = np.array([0.0, h, 0.0]) + lean * h
    centre = np.array([0.0, h * 0.85, 0.0])
    fronds = [dict(az=2 * math.pi * (i + rng.uniform(-0.25, 0.25)) / n, length=h * rng.uniform(0.45, 0.7),
                   rect=ug.FRONDS[int(rng.integers(len(ug.FRONDS)))], keep=rng.uniform(), droop=rng.uniform(0.1, 0.3))
              for i in range(n)]
    levels = []
    for li, (share, segs) in enumerate(((1.0, 4), (0.6, 2), (0.34, 1))):
        mesh = Mesh()
        # the stalk: a thin card pair (the frond photo's rib is enough at this size)
        for a in (0.0, math.pi / 2):
            side = np.array([math.cos(a), 0.0, math.sin(a)])
            if li < 2 or a == 0.0:
                strip(mesh, [np.zeros(3), top], [side, side], [0.025, 0.02], (0.16, 0.6, 0.17, 0.95), texture,
                      dome_normal(centre))
        kept = sorted(fronds, key=lambda f: f["keep"])[:max(2, int(round(share * n)))]
        for f in kept:
            d = np.array([math.cos(f["az"]), 0.0, math.sin(f["az"])])
            L = f["length"]
            ts = np.linspace(0, 1, segs + 1)
            # held nearly level, rising a little then drooping to the tip
            spine = [top + d * L * t + np.array([0.0, L * (0.25 * t - f["droop"] * t * t), 0.0]) for t in ts]
            side = np.cross([0.0, 1.0, 0.0], d)
            u0, v0, u1, v1 = f["rect"]
            width = L * (u1 - u0) / (v1 - v0) * 1.3
            # the frond's blade lies flat: `across` horizontal
            strip(mesh, spine, [side] * len(ts), [width] * len(ts), f["rect"], texture, dome_normal(centre, 1.2))
        levels.append(mesh.level(RICH_RES[li], plant_props(li, shadow=True)))
    return levels


def fern_low(seed, texture):
    levels = ug.fern(seed, texture, size_range=(0.3, 0.55), count_range=(6, 11), shadow=False)
    for l, r in zip(levels, RICH_RES):
        l["res"] = r
    return levels


def shrub(seed, texture, row, height, density=26.0, shadow=False):
    rng = np.random.default_rng(seed)
    h = rng.uniform(*height)
    rx, rz = h * rng.uniform(0.55, 0.85), h * rng.uniform(0.55, 0.85)
    centre = np.array([0.0, h * 0.42, 0.0])
    radii = (rx, h * 0.55, rz)
    skin = 4 * math.pi * ((rx * rz + rx * radii[1] + rz * radii[1]) / 3)
    n = int(np.clip(skin * density, 18, 120))
    card_len = (0.22, 0.4) if h < 0.6 else (0.35, 0.6)
    cards = ug.body_cards(rng, n, centre, radii, card_len)
    levels = []
    tiles = [tile(row, c) for c in range(4)]
    for li, (share, scale) in enumerate(((1.0, 1.0), (0.33, 1.55), (0.12, 2.3))):
        mesh = Mesh()
        for c in cards:
            c["skip"] = c["keep"] >= share
        ug.sprig_cards(mesh, rng, cards, centre, radii, texture, scale, lambda c: c["tile"], 1.0, tiles=tiles)
        levels.append(mesh.level(RICH_RES[li], plant_props(li, shadow)))
    return levels


def sapling(seed, texture, bark, row, height=(1.2, 2.6)):
    rng = np.random.default_rng(seed)
    hgt = rng.uniform(*height)
    r0 = rng.uniform(0.015, 0.03)
    lean = np.array([rng.normal(0, 0.06), 0.0, rng.normal(0, 0.06)])
    crown_base, crown_top = hgt * rng.uniform(0.35, 0.5), hgt * 1.04
    centre = np.array([0.0, (crown_base + crown_top) / 2, 0.0]) + lean * hgt * 0.5
    radii = (hgt * rng.uniform(0.2, 0.3), (crown_top - crown_base) / 2, hgt * rng.uniform(0.2, 0.3))
    cards = ug.body_cards(rng, int(np.clip(hgt * 26, 30, 70)), centre, radii, (0.3, 0.5), inner=0.2)
    for c in cards:
        c["p"][1] = max(c["p"][1], crown_base)
    tiles = [tile(row, c) for c in range(4)]
    levels = []
    for li, (share, scale, sides, rings) in enumerate(((1.0, 1.0, 5, 3), (0.33, 1.5, 3, 1), (0.12, 2.3, 3, 1))):
        mesh = Mesh()
        if li < 2:
            ug.trunk(mesh, hgt * 0.92, r0, sides, rings, bark, lean)
        for c in cards:
            c["skip"] = c["keep"] >= share
        ug.sprig_cards(mesh, rng, cards, centre, radii, texture, scale, lambda c: c["tile"], 0.8, tiles=tiles)
        levels.append(mesh.level(RICH_RES[li], plant_props(li, True)))
    return levels


def spruce(seed, texture, bark):
    """A young spruce: whorls of needle cards, longer toward the base, drooping; a few tiers at the far level."""
    rng = np.random.default_rng(seed)
    h = rng.uniform(0.6, 2.2)
    centre = np.array([0.0, h * 0.45, 0.0])
    whorls = max(3, int(h / 0.22))
    levels = []
    for li, (keep_every, per) in enumerate(((1, 5), (2, 4), (3, 3))):
        mesh = Mesh()
        if li < 2:
            ug.trunk(mesh, h, 0.012 + 0.01 * h, 4 if li == 0 else 3, 2 if li == 0 else 1, bark, np.zeros(3))
        for w in range(0, whorls, keep_every):
            t = (w + 0.5) / whorls  # 0 at the base
            y = h * (0.12 + 0.86 * t)
            L = h * 0.5 * (1 - t) ** 0.9 + 0.12
            L *= 1.0 + 0.25 * (keep_every - 1)
            k = per + (1 if t < 0.5 else 0)
            phase = rng.uniform(0, 2 * math.pi)
            for i in range(k):
                a = phase + 2 * math.pi * i / k + rng.uniform(-0.2, 0.2)
                d = np.array([math.cos(a), 0.0, math.sin(a)])
                side = np.cross([0.0, 1.0, 0.0], d)
                droop = rng.uniform(0.05, 0.25)
                spine = [np.array([0.0, y, 0.0]) + d * L * s + np.array([0.0, -droop * L * s * s, 0.0])
                         for s in (0.0, 0.5, 1.0)]
                # a branch card lies roughly flat, its needles' face up; the far level stands it at 30 degrees
                tilt = side * math.cos(0.5) + np.array([0.0, math.sin(0.5), 0.0]) if li == 2 else side
                strip(mesh, spine, [tilt] * 3, [L * 0.75] * 3, ug.TILES[int(rng.integers(4))], texture,
                      dome_normal(centre, 0.4))
        levels.append(mesh.level(RICH_RES[li], plant_props(li, True)))
    return levels


def bramble(seed, texture, bark):
    rng = np.random.default_rng(seed)
    canes = int(rng.integers(3, 7))
    span = rng.uniform(0.8, 1.6)
    tiles = [tile(2, c) for c in range(4)]
    centre = np.array([0.0, span * 0.3, 0.0])
    arcs = []
    for i in range(canes):
        a = 2 * math.pi * (i + rng.uniform(-0.3, 0.3)) / canes
        d = np.array([math.cos(a), 0.0, math.sin(a)])
        L = span * rng.uniform(0.7, 1.1)
        hgt = L * rng.uniform(0.35, 0.6)
        pts = [d * L * s + np.array([0.0, hgt * math.sin(math.pi * s ** 0.8), 0.0]) for s in np.linspace(0, 1, 7)]
        arcs.append(dict(pts=pts, d=d, keep=rng.uniform(), leaves=[(int(j), int(rng.integers(4)), rng.uniform(0, math.pi))
                                                                    for j in rng.choice(np.arange(1, 7), 4, False)]))
    levels = []
    for li, share in enumerate((1.0, 0.6, 0.35)):
        mesh = Mesh()
        for arc in sorted(arcs, key=lambda c: c["keep"])[:max(2, int(round(share * canes)))]:
            pts = arc["pts"] if li == 0 else arc["pts"][::3]
            side = np.cross([0.0, 1.0, 0.0], arc["d"])
            if li < 2:  # the cane: a thin reddish bark ribbon
                strip(mesh, pts, [side] * len(pts), [0.012] * len(pts), (0.0, 0.0, 0.1, 1.0), bark,
                      dome_normal(centre))
            for j, t, roll in arc["leaves"][:4 if li == 0 else 2]:
                p = arc["pts"][j]
                axis = np.array([0.0, 1.0, 0.0]) * 0.6 + arc["d"] * 0.4
                axis /= np.linalg.norm(axis)
                across = side * math.cos(roll) + np.cross(axis, side) * math.sin(roll)
                L = 0.35 * (1.0 if li == 0 else 1.5)
                strip(mesh, [p - axis * 0.05, p + axis * L], [across] * 2, [L * 0.7] * 2, tiles[t], texture,
                      dome_normal(centre, 0.8))
        levels.append(mesh.level(RICH_RES[li], plant_props(li, li > 0)))
    return levels


def herbs(seed, texture, row, spread=(0.4, 1.2), height=(0.12, 0.3), count=(8, 16)):
    """A patch of a small herb: crossed card pairs, each its own tile, height and lean."""
    rng = np.random.default_rng(seed)
    r = rng.uniform(*spread) * 0.5
    n = int(rng.integers(*count))
    tufts = []
    for _ in range(n):
        q = rng.normal(0, 0.5, 2) * r
        tufts.append(dict(p=np.array([q[0], 0.0, q[1]]), h=rng.uniform(*height), a=rng.uniform(0, math.pi),
                          t=int(rng.integers(4)), keep=rng.uniform(), bend=rng.normal(0, 0.03)))
    centre = np.array([0.0, 0.0, 0.0])
    levels = []
    for li, share in enumerate((1.0, 0.45, 0.2)):
        mesh = Mesh()
        for f in sorted(tufts, key=lambda c: c["keep"])[:max(2, int(round(share * n)))]:
            for k in ((0, 1) if li == 0 else (0,)):
                a = f["a"] + k * math.pi / 2
                side = np.array([math.cos(a), 0.0, math.sin(a)])
                hh = f["h"] * (1.0 if li == 0 else 1.25)
                card(mesh, f["p"], np.array([0.0, 1.0, 0.0]), side, hh, hh, tile(row, f["t"]), texture,
                     dome_normal(centre, 0.3), f["bend"])
        levels.append(mesh.level(RICH_RES[li], plant_props(li, False)))
    return levels


def foxglove(seed, texture, leaves):
    rng = np.random.default_rng(seed)
    spikes = int(rng.integers(1, 4))
    centre = np.array([0.0, 0.3, 0.0])
    levels = []
    sp = [dict(p=np.array([rng.normal(0, 0.1), 0.0, rng.normal(0, 0.1)]), h=rng.uniform(0.7, 1.4),
               a=rng.uniform(0, math.pi), t=int(rng.integers(4)) if rng.uniform() < 0.85 else 3) for _ in range(spikes)]
    for li in range(3):
        mesh = Mesh()
        for s in sp[:spikes if li < 2 else 1]:
            for k in ((0, 1) if li < 2 else (0,)):
                a = s["a"] + k * math.pi / 2
                side = np.array([math.cos(a), 0.0, math.sin(a)])
                card(mesh, s["p"], np.array([0.0, 1.0, 0.0]), side, s["h"], s["h"] * 0.4, tile(3, s["t"]), texture,
                     dome_normal(centre, 0.5))
        # the basal rosette: celandine-row leaf cards lying out low (the far level drops it)
        if li < 2:
            for i in range(6 if li == 0 else 3):
                a = 2 * math.pi * i / (6 if li == 0 else 3) + rng.uniform(-0.3, 0.3)
                d = np.array([math.cos(a), 0.0, math.sin(a)])
                strip(mesh, [np.zeros(3), d * 0.35 + np.array([0.0, 0.12, 0.0])], [np.cross([0.0, 1.0, 0.0], d)] * 2,
                      [0.22, 0.22], tile(1, i % 4), leaves, dome_normal(centre, 0.5))
        levels.append(mesh.level(RICH_RES[li], plant_props(li, li > 0)))
    return levels


def grass(seed, texture, blades_uv, height=(0.25, 0.6), count=(14, 30), spread=0.18):
    rng = np.random.default_rng(seed)
    n = int(rng.integers(*count))
    blades = []
    for _ in range(n):
        a = rng.uniform(0, 2 * math.pi)
        d = np.array([math.cos(a), 0.0, math.sin(a)])
        r = abs(rng.normal(0, spread))
        blades.append(dict(p=d * r, d=d, h=rng.uniform(*height), lean=rng.uniform(0.1, 0.5),
                           rect=blades_uv[int(rng.integers(len(blades_uv)))], keep=rng.uniform()))
    centre = np.array([0.0, 0.0, 0.0])
    levels = []
    for li, (share, segs) in enumerate(((1.0, 3), (0.45, 2), (0.2, 1))):
        mesh = Mesh()
        for b in sorted(blades, key=lambda c: c["keep"])[:max(3, int(round(share * n)))]:
            u0, v0, u1, v1 = b["rect"]
            w = b["h"] * (u1 - u0) / (v1 - v0) * (1.0 if li == 0 else 1.6)
            ts = np.linspace(0, 1, segs + 1)
            spine = [b["p"] + b["d"] * b["h"] * b["lean"] * t * t + np.array([0.0, b["h"] * t, 0.0]) for t in ts]
            side = np.cross([0.0, 1.0, 0.0], b["d"])
            strip(mesh, spine, [side] * len(ts), [max(w, 0.012)] * len(ts), b["rect"], texture,
                  dome_normal(centre, 0.8))
        levels.append(mesh.level(RICH_RES[li], plant_props(li, False)))
    return levels


def fungi(seed, texture, kind):
    """1-6 mushrooms; kind 0 brown, 1 fly agaric, 2 ochre (the skin's column), stems from the fourth column."""
    rng = np.random.default_rng(seed)
    n = int(rng.integers(1, 4)) if kind == 1 else int(rng.integers(2, 7))
    shrooms = []
    for i in range(n):
        q = rng.normal(0, 0.06 + 0.02 * n, 2) if i else np.zeros(2)
        size = rng.uniform(0.04, 0.09) * (1.8 if kind == 1 else 1.0)
        shrooms.append(dict(p=np.array([q[0], 0.0, q[1]]), r=size, h=size * rng.uniform(1.2, 2.2),
                            lean=rng.normal(0, 0.12, 2)))
    cap_u = (kind / 4, (kind + 1) / 4)
    levels = []
    for li, (sides, rings) in enumerate(((8, 3), (5, 2), (4, 1))):
        mesh = Mesh()
        for m in shrooms[:n if li < 2 else max(1, n // 2)]:
            top = m["p"] + np.array([m["lean"][0] * m["h"], m["h"], m["lean"][1] * m["h"]])
            if li < 2:  # the stem
                rows = []
                for j, y in enumerate((0.0, 1.0)):
                    c = m["p"] + (top - m["p"]) * y
                    row = []
                    for i in range(sides + 1):
                        a = 2 * math.pi * i / sides
                        d = np.array([math.cos(a), 0.0, math.sin(a)])
                        row.append(mesh.vert(c + d * m["r"] * 0.28, d, (0.75 + 0.25 * i / sides, 0.1 + 0.8 * y)))
                    rows.append(row)
                for i in range(sides):
                    a, b, c, d = rows[0][i], rows[0][i + 1], rows[1][i], rows[1][i + 1]
                    out = mesh.pos[a] - m["p"]
                    if np.dot(np.cross(mesh.pos[b] - mesh.pos[a], mesh.pos[c] - mesh.pos[a]), out) > 0:
                        mesh.tri(a, b, c, texture)
                        mesh.tri(b, d, c, texture)
                    else:
                        mesh.tri(a, c, b, texture)
                        mesh.tri(b, c, d, texture)
            # the cap: a dome of `rings` rings round its apex, flat underneath (one fan)
            apex = top + np.array([0.0, m["r"] * (0.7 if kind != 1 else 0.45), 0.0])
            ring_idx = []
            for j in range(rings + 1):
                t = j / rings
                ang = t * math.pi / 2
                rr, yy = m["r"] * math.sin(ang), (apex - top)[1] * math.cos(ang)
                row = []
                for i in range(sides + 1):
                    a = 2 * math.pi * i / sides
                    d = np.array([math.cos(a), 0.0, math.sin(a)])
                    n_out = d * math.sin(ang) + np.array([0.0, math.cos(ang) + 0.2, 0.0])
                    row.append(mesh.vert(top + d * rr + np.array([0.0, yy, 0.0]), n_out,
                                         (cap_u[0] + (cap_u[1] - cap_u[0]) * i / sides, 0.02 + 0.92 * t)))
                ring_idx.append(row)
            for j in range(rings):
                for i in range(sides):
                    a, b, c, d = ring_idx[j][i], ring_idx[j][i + 1], ring_idx[j + 1][i], ring_idx[j + 1][i + 1]
                    out = mesh.pos[c] - top
                    for tri in ((a, b, c), (b, d, c)):
                        pa, pb, pc = (mesh.pos[k] for k in tri)
                        if np.dot(np.cross(pb - pa, pc - pa), out + np.array([0.0, 1e-3, 0.0])) > 0:
                            mesh.tri(*tri, texture)
                        else:
                            mesh.tri(tri[0], tri[2], tri[1], texture)
            # the underside (gills): one fan, facing down
            under = mesh.vert(top, (0.0, -1.0, 0.0), (cap_u[0] + 0.5 * (cap_u[1] - cap_u[0]), 0.97))
            rim = ring_idx[-1]
            for i in range(sides):
                a, b = rim[i], rim[i + 1]
                if np.cross(mesh.pos[a] - mesh.pos[under], mesh.pos[b] - mesh.pos[under])[1] < 0:
                    mesh.tri(under, a, b, texture)
                else:
                    mesh.tri(under, b, a, texture)
        levels.append(mesh.level(RICH_RES[li], [("lodnoshadow", "1")]))
    return levels


def drift(seed, texture, t):
    levels = ug.litter(seed, texture, t)
    rng = np.random.default_rng(seed + 1)
    k = rng.uniform(1.4, 2.0)  # wider than the litter cards: a drift against a log or in a hollow
    for l in levels:
        l["pos"] = l["pos"] * np.array([k, 1.0, k * rng.uniform(0.6, 1.0)])
    return levels


def litter_mat(seed, texture, t):
    """A broad leaf-litter mat (owner 2026-11-07: leaf litter between the shrubs): the litter card widened 2.4-3.6 x."""
    levels = ug.litter(seed, texture, t)
    rng = np.random.default_rng(seed + 7)
    k = rng.uniform(2.4, 3.6)
    for lv in levels:
        lv["pos"] = lv["pos"] * np.array([k, 1.0, k * rng.uniform(0.7, 1.0)])
    return levels


def twigs(seed, bark_texture):
    """Fallen twigs: 3-6 thin bent ribbons lying on the ground, 0.35-1.1 m, in the bark texture (no shadow)."""
    levels = []
    for li, segs in enumerate((4, 2)):
        r = np.random.default_rng(seed)  # the same sticks at both levels
        mesh = Mesh()
        for _ in range(int(r.integers(3, 7))):
            length, width = r.uniform(0.35, 1.1), r.uniform(0.012, 0.03)
            cx, cz, yaw = r.uniform(-0.5, 0.5), r.uniform(-0.5, 0.5), r.uniform(0, math.tau)
            bend = r.uniform(-0.25, 0.25)
            d = np.array([math.cos(yaw), 0.0, math.sin(yaw)])
            side = np.array([-d[2], 0.0, d[0]])
            ring = []
            for s in range(segs + 1):
                u = s / segs - 0.5
                c = np.array([cx, 0.012 + 0.02 * (1 - (2 * u) ** 2), cz]) + d * u * length \
                    + side * bend * (1 - (2 * u) ** 2)
                w = width * (1.0 - 0.6 * (s / segs))
                ring.append((mesh.vert(tuple(c - side * w), (0.0, 1.0, 0.0), (0.0, s / segs)),
                             mesh.vert(tuple(c + side * w), (0.0, 1.0, 0.0), (0.2, s / segs))))
            for s in range(segs):
                a, b = ring[s]
                c2, d2 = ring[s + 1]
                for tri in ((a, b, c2), (b, d2, c2)):
                    pa, pb, pc = (mesh.pos[i] for i in tri)
                    ok = np.cross(pb - pa, pc - pa)[1] > 0
                    mesh.tri(tri[0], tri[1] if ok else tri[2], tri[2] if ok else tri[1], bark_texture)
        levels.append(mesh.level(ug.LITTER_RES[li], [("lodnoshadow", "1")]))
    return levels

# ---- deadwood (round 6) -------------------------------------------------------------------------------------------
def _tube(mesh, pts, radii, sides, tex_side, tex_top=None, vtile=1.2, cap_end=False, cap_start=False):
    """A tube along `pts` (radius per point), faces outward; the faces looking up take `tex_top` (moss on a log)."""
    pts = [np.asarray(p, np.float64) for p in pts]
    rings = []
    length = 0.0
    for k, p in enumerate(pts):
        if k:
            length += float(np.linalg.norm(p - pts[k - 1]))
        t = (pts[min(k + 1, len(pts) - 1)] - pts[max(k - 1, 0)])
        t = t / max(np.linalg.norm(t), 1e-9)
        u = np.cross(t, np.array([0.0, 1.0, 0.0]))
        if np.linalg.norm(u) < 1e-6:
            u = np.array([1.0, 0.0, 0.0])
        u = u / np.linalg.norm(u)
        v = np.cross(t, u)
        ring = []
        for a in range(sides + 1):
            ang = a / sides * math.tau
            n = math.cos(ang) * u + math.sin(ang) * v
            ring.append(mesh.vert(tuple(p + n * radii[k]), tuple(n), (a / sides * 2.0, length / vtile)))
        rings.append(ring)
    def face(a, b, c, n_out):
        pa, pb, pc = mesh.pos[a], mesh.pos[b], mesh.pos[c]
        tex = tex_top if (tex_top and n_out[1] > 0.35) else tex_side
        if np.dot(np.cross(pb - pa, pc - pa), n_out) > 0:
            mesh.tri(a, b, c, tex)
        else:
            mesh.tri(a, c, b, tex)
    for k in range(len(pts) - 1):
        for a in range(sides):
            a0, a1, b0, b1 = rings[k][a], rings[k][a + 1], rings[k + 1][a], rings[k + 1][a + 1]
            n_out = -(mesh.nrm[a0] + mesh.nrm[b1])  # nrm is stored inward
            face(a0, a1, b0, n_out)
            face(a1, b1, b0, n_out)
    for ring, p, r, end in ((rings[-1], pts[-1], radii[-1], 1), (rings[0], pts[0], radii[0], -1)):
        if (end == 1 and not cap_end) or (end == -1 and not cap_start):
            continue
        dirn = (pts[-1] - pts[-2]) if end == 1 else (pts[0] - pts[1])
        dirn = dirn / max(np.linalg.norm(dirn), 1e-9)
        c = mesh.vert(tuple(p), tuple(dirn), (0.5, 0.5))
        for a in range(sides):
            face(c, ring[a], ring[a + 1], dirn)


def branch(seed, bark_texture, moss_texture=None):
    """A fallen branch, 1.5-4 m, 4-8 cm radius at the butt (round 10: thinner ones did not read), bent, with 1-3 forks,
    moss on the faces looking up; two levels (7 / 4 sides)."""
    levels = []
    for li, (sides, segs) in enumerate(((7, 7), (4, 4))):
        r = np.random.default_rng(seed)
        mesh = Mesh()
        length = r.uniform(1.5, 4.0)
        rad0 = r.uniform(0.04, 0.08)
        yaw = r.uniform(0, math.tau)
        bend = r.uniform(-0.5, 0.5)
        d = np.array([math.cos(yaw), 0.0, math.sin(yaw)])
        side = np.array([-d[2], 0.0, d[0]])
        def path(origin, direction, sidev, ln, bnd, radii):
            # lying on the ground: each ring's centre one radius up (a small sag lift in the middle)
            n = len(radii) - 1
            out = []
            for k in range(n + 1):
                u = k / n
                p = origin + direction * u * ln + sidev * bnd * ln * 0.25 * math.sin(u * math.pi)
                p[1] = radii[k] + 0.02 * math.sin(u * math.pi)
                out.append(p)
            return out
        main_r = [rad0 * (1.0 - 0.75 * k / segs) for k in range(segs + 1)]
        main = path(np.zeros(3), d, side, length, bend, main_r)
        _tube(mesh, main, main_r, sides, bark_texture, moss_texture)
        for _ in range(int(r.integers(1, 4))):
            at = int(r.integers(2, max(3, segs - 1)))
            ang = r.uniform(0.4, 0.9) * (1 if r.random() < 0.5 else -1)
            fd = d * math.cos(ang) + side * math.sin(ang)
            fl = length * r.uniform(0.2, 0.45)
            fr = main_r[at] * 0.7
            fork_r = [fr * (1.0 - 0.8 * k / 3) for k in range(4)]
            fork = path(main[at] * np.array([1.0, 0.0, 1.0]), fd, side, fl, r.uniform(-0.3, 0.3), fork_r)
            _tube(mesh, fork, fork_r, sides, bark_texture, moss_texture)
        levels.append(mesh.level(ug.LITTER_RES[li], [("lodnoshadow", "1")]))
    return levels


def log(seed, bark_texture, moss_texture):
    """A fallen log, 5-12 m long, 0.2-0.5 m thick, a little curved, moss on top; casts a shadow from level 1."""
    levels = []
    for li, (sides, segs) in enumerate(((10, 9), (6, 5))):
        r = np.random.default_rng(seed)
        mesh = Mesh()
        length = r.uniform(5.0, 12.0)
        rad = r.uniform(0.1, 0.25)
        yaw = r.uniform(0, math.tau)
        bend = r.uniform(-0.6, 0.6)
        d = np.array([math.cos(yaw), 0.0, math.sin(yaw)])
        side = np.array([-d[2], 0.0, d[0]])
        pts = [d * (k / segs - 0.5) * length + side * bend * math.sin(k / segs * math.pi) + np.array([0.0, rad * 0.8, 0.0])
               for k in range(segs + 1)]
        radii = [rad * (1.0 - 0.3 * k / segs) * (1.0 + 0.1 * math.sin(k * 2.1)) for k in range(segs + 1)]
        _tube(mesh, pts, radii, sides, bark_texture, moss_texture, vtile=1.0, cap_end=True, cap_start=True)
        levels.append(mesh.level(ug.LITTER_RES[li], [("lodnoshadow", "1")] if li == 0 else []))
    return levels


def stump(seed, bark_texture, moss_texture):
    """A stump, 0.25-0.5 m high, flared at the foot, a cut top."""
    levels = []
    for li, sides in enumerate((9, 5)):
        r = np.random.default_rng(seed)
        mesh = Mesh()
        h = r.uniform(0.25, 0.5)
        rad = r.uniform(0.12, 0.28)
        pts = [np.array([0.0, y, 0.0]) for y in (0.0, h * 0.3, h * 0.7, h)]
        radii = [rad * 1.35, rad * 1.05, rad, rad * 0.95]
        _tube(mesh, pts, radii, sides, bark_texture, moss_texture, vtile=0.8, cap_end=True)
        levels.append(mesh.level(ug.LITTER_RES[li], [("lodnoshadow", "1")]))
    return levels

def wild(seed, texture, idx, height=(0.18, 0.4), count=(4, 8), spread=(0.5, 1.1)):
    """A clump of one grass-agent plant card (rich_wild tile `idx`, see convert_wild_cards.py): crossed cards, each its own
    height and lean. Low broadleaf wild plants for the forest floor (sorrel, weed plant, celandine, periwinkle)."""
    rng = np.random.default_rng(seed)
    r = rng.uniform(*spread) * 0.5
    n = int(rng.integers(*count))
    row, col = divmod(idx, 4)
    tufts = []
    for _ in range(n):
        q = rng.normal(0, 0.5, 2) * r
        tufts.append(dict(p=np.array([q[0], 0.0, q[1]]), h=rng.uniform(*height), a=rng.uniform(0, math.pi),
                          keep=rng.uniform(), bend=rng.normal(0, 0.03)))
    centre = np.array([0.0, 0.0, 0.0])
    levels = []
    for li, share in enumerate((1.0, 0.5, 0.25)):
        mesh = Mesh()
        for f in sorted(tufts, key=lambda c: c["keep"])[:max(2, int(round(share * n)))]:
            for k in ((0, 1) if li == 0 else (0,)):
                a = f["a"] + k * math.pi / 2
                side = np.array([math.cos(a), 0.0, math.sin(a)])
                hh = f["h"] * (1.0 if li == 0 else 1.25)
                card(mesh, f["p"], np.array([0.0, 1.0, 0.0]), side, hh, hh, tile(row, col), texture,
                     dome_normal(centre, 0.3), f["bend"])
        levels.append(mesh.level(RICH_RES[li], plant_props(li, False)))
    return levels