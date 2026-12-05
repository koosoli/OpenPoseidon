"""A battleship of our own for Conquest's warships (owner, 2026-10-27: "build the big battle ship with new hull").

Build-time only, and no inputs: the whole ship is this code -- hull lines lofted from stations, the turrets,
superstructure, funnels and masts from primitives, the paint from procedural textures. No model, texture or drawing from
any game or other source. It writes, into --out:

* battleship.p3d  MLOD: three visual LODs, the helm view (1100: the open bridge), geometry (convex boxes carrying
                  the mass), fire geometry, a roadway (the weather decks and the helipad) and memory (the turrets' axes
                  and guns, the boarding points, the helipad, the bridge eye);
* bs_*.png        the textures (hull paint by height, teak deck, superstructure plating and roofs, flat colours), all
                  listed in textures.json for PAA encoding;
* config.cpp      CfgVehicles OP_Battleship: a BigShip that is this model.

Frames: authored as the engine sees the model -- +y up, +z forward (the bow), y = 0 the design waterline -- with outward
counter-clockwise triangles. The engine's MLOD loader turns a model half round about y (file (x, y, z) loads as
(-x, y, -z)), so the file stores the turned points; MLOD triangles and normals point INTO the surface, so the winding and
the normals are reversed on writing (the conventions measured on Tidewater's boat, generate_tidewater_boat.py).

Floating: a ship this heavy is the engine's big-ship model (Ship.cpp: not "smallShip"), which floats the hull on a grid
of patches at the shape's lowest point with a rest draft of 4 * GeometrySphere / 80. The keel is put that far under the
design waterline, so the boot topping is where the sea meets the hull.
"""

import argparse
import json
import math
import re
import struct
from pathlib import Path

import numpy as np
from PIL import Image

PREFIX = "op_battleship"
MODEL = "battleship.p3d"
CLASS = "OP_Battleship"

RES_GEOMETRY = 1e13
RES_MEMORY = 1e15
RES_ROADWAY = 3e15
RES_FIRE = 7e15
VISUAL_RES = (1.0, 4.0, 12.0)

HALF_LENGTH = 84.0  # 168 m overall
BEAM = 24.0
MASS = 6.0e6  # kg: over Ship.cpp's small-ship limit (858 500 kg), so the big-ship float
YT, YB = 12.0, -6.0  # the hull texture's height range (v = 0 at YT)

RES_VIEW_PILOT = 1100.0
HELIPAD_Z = -71.0  # the helicopter's spot on the quarterdeck (owner, 2026-10-28: "carry a helicopter in the back")
# where a man boards and steps out: the main deck abreast the bridge and abreast the helipad, both sides
BOARDING = [(10.0, 10.0), (-10.0, 10.0), (8.5, -50.0), (-8.5, -50.0)]
# The side's flag at the main masthead, under the truck: a flag proxy, which the engine flies as cloth with the flag of the
# ship's side (Ship::GetShownFlagTexture: crewed, the commander's side; empty, the class's -- side 1 US, 0 Soviet),
# as the retail LST (newport.p3d) carries flag_alone_big
FLAG_PROXY = "proxy:flag_alone_big.01"  # named as newport.p3d names it (with a path, the ship never flew it)
FLAG_AT = (0.0, 37.9, 9.6)  # on the main mast, the flag's top 0.5 m under the pole's (41 m)
# The flag's cloth (data3d\flag_alone_big.p3d) is 4.95 x 2.64 m with its hoist at the proxy's point: in game its
# fabric spans x 0.01 .. 4.96 and y 0 .. 2.63 of the flag's frame and is pinned along x 0.01 (Flag::Init,
# POSEIDON_FLAG_FRAME_LOG). So the point goes on the pole, the flag's height under its top (owner, 2026-10-31: "our flag
# of the big ship is not attached to the pole of the ship but floating in the air"; a point 2.5 m under the top flew
# the flag above the masthead, and moving the point sideways took the hoist off the pole).
FLAG_HEIGHT = 2.64

# flat colours (sRGB) -- one 8x8 cell each of bs_palette
COLOURS = {
    "barrel": (104, 110, 118), "canvas": (150, 147, 136), "black": (30, 30, 32), "glass": (22, 28, 36),
    "rail": (150, 156, 162), "mast": (118, 124, 132), "lens": (190, 196, 200), "dark": (52, 56, 62),
    "pad": (62, 66, 72), "yellow": (222, 190, 44), "white": (232, 232, 226),
}
PALETTE_KEYS = list(COLOURS)


def tex(name):
    return f"{PREFIX}\\{name}.paa"


def palette_uv(key):
    i = PALETTE_KEYS.index(key)
    return ((i % 8) * 8 + 4) / 64.0, ((i // 8) * 8 + 4) / 64.0


# ---- hull lines -------------------------------------------------------------------------------------

def smooth01(x):
    return min(max(x, 0.0), 1.0)


def sheer(t):
    """Deck height at the side above the waterline: a long flat midbody, the forecastle rising to the bow."""
    return 7.0 + 4.0 * smooth01((t - 0.25) / 0.75) ** 1.8 - 0.8 * smooth01((-t - 0.4) / 0.6)


def keel(t, draft):
    """The keel's height (negative): flat amidships, cut up to the forefoot and swept up to the transom."""
    if t > 0.7:
        return -draft * (1 - 0.7 * ((t - 0.7) / 0.3) ** 2)
    if t < -0.55:
        return -draft + (draft - 0.4) * ((-t - 0.55) / 0.45) ** 1.6
    return -draft


def half_beam(t, deck):
    """Half beam at the waterline (deck=False) or at the deck edge (deck=True)."""
    b = BEAM / 2
    if t > 0.15:
        u = (t - 0.15) / 0.85
        return b * max(1 - u ** (2.0 if deck else 1.7), 0.0) ** (0.62 if deck else 0.85)
    if t < -0.3:
        u = (-t - 0.3) / 0.7
        return b * (1 - (0.45 if deck else 0.55) * u ** 2.2)
    return b


def squareness(t):
    return 2.2 + 2.8 * (1 - smooth01((abs(t) - 0.3) / 0.6))


def bow_rake(t, y, s, k):
    """How far aft of the station a point of the stem region lies: the stem is raked, the forefoot 7 m aft of the
    deck's tip."""
    w = smooth01((t - 0.6) / 0.4) ** 2
    return -7.0 * w * (s - y) / max(s - k, 1e-6)


def section(t, draft, below, above):
    """Half section, keel (x = 0) to deck edge, as (x, y) points."""
    bw, bd, k, s, n = half_beam(t, False), half_beam(t, True), keel(t, draft), sheer(t), squareness(t)
    pts = []
    for i in range(below + 1):  # superellipse from the keel to the waterline
        th = (1 - i / below) * math.pi / 2
        pts.append((bw * math.cos(th) ** (2 / n), k * math.sin(th) ** (2 / n)))
    for i in range(1, above + 1):  # topsides, flaring to the deck edge
        f = i / above
        pts.append((bw + (bd - bw) * f ** 1.5, s * f))
    return pts


def stations(count):
    return [math.sin(a) for a in np.linspace(-math.pi / 2, math.pi / 2, count)]


# ---- mesh building ----------------------------------------------------------------------------------

class Lod:
    """One LOD as authored (engine frame, outward counter-clockwise faces)."""

    def __init__(self):
        self.points, self.normals, self.faces, self.sel = [], [], [], {}

    def point(self, p):
        self.points.append(np.asarray(p, dtype=np.float64))
        return len(self.points) - 1

    def normal(self, n):
        n = np.asarray(n, dtype=np.float64)
        self.normals.append(n / max(np.linalg.norm(n), 1e-12))
        return len(self.normals) - 1

    def select(self, names, pts, faces):
        for name in names:
            sp, sf = self.sel.setdefault(name, (set(), set()))
            sp.update(pts)
            sf.update(faces)


class Builder:
    """Adds parts to a LOD; every part's points and faces join the named selections in `groups`."""

    def __init__(self, lod):
        self.lod = lod
        self.groups = ()

    def tri(self, idx, nrm, uvs, texture):
        """A triangle of point indices, with normals per corner, made to face away from `interior`."""
        self.lod.faces.append((list(idx), list(nrm), list(uvs), texture))
        if self.groups:
            self.lod.select(self.groups, idx, [len(self.lod.faces) - 1])

    def surface(self, rings, texture, uv, interior, smooth=True, closed=False, cap0=None, cap1=None):
        """Bands between consecutive rings of points (each ring the same length), oriented away from `interior`
        (a point inside, or a function of the face centre giving one). closed: each ring wraps round. cap0/cap1: the
        texture of a flat cap on the first/last ring (fanned from its centre), or None."""
        P = np.asarray(rings, dtype=np.float64)
        nr, nc = P.shape[:2]
        inside = interior if callable(interior) else (lambda c, v=np.asarray(interior, dtype=np.float64): v)
        cols = nc if closed else nc - 1
        idx = np.array([[self.lod.point(P[i, j]) for j in range(nc)] for i in range(nr)])
        acc = np.zeros_like(P)
        tris = []
        for i in range(nr - 1):
            for j in range(cols):
                j1 = (j + 1) % nc
                for a, b, c in (((i, j), (i + 1, j), (i + 1, j1)), ((i, j), (i + 1, j1), (i, j1))):
                    pa, pb, pc = P[a], P[b], P[c]
                    n = np.cross(pb - pa, pc - pa)
                    if np.linalg.norm(n) < 1e-9:
                        continue
                    centre = (pa + pb + pc) / 3
                    if np.dot(n, centre - inside(centre)) < 0:
                        b, c = c, b
                        n = -n
                    tris.append((a, b, c, n))
                    for v in (a, b, c):
                        acc[v] += n
        for a, b, c, n in tris:
            corners = (a, b, c)
            if smooth:
                nrm = [self.lod.normal(acc[v]) for v in corners]
            else:
                k = self.lod.normal(n)
                nrm = [k, k, k]
            unit = n / np.linalg.norm(n)
            self.tri([idx[v] for v in corners], nrm, [uv(P[v], unit) for v in corners], texture)
        for ring, texture_cap in ((0, cap0), (nr - 1, cap1)):
            if texture_cap is not None:  # (caps close convex parts: the middle of all the rings is inside)
                self.cap(P[ring], texture_cap, uv, P.reshape(-1, 3).mean(axis=0))

    def cap(self, ring, texture, uv, interior):
        ring = np.asarray(ring, dtype=np.float64)
        centre = ring.mean(axis=0)
        normal = np.zeros(3)
        for j in range(len(ring)):
            normal += np.cross(ring[j] - centre, ring[(j + 1) % len(ring)] - centre)
        if np.linalg.norm(normal) < 1e-9:
            return
        if np.dot(normal, centre - np.asarray(interior)) < 0:
            ring = ring[::-1]
            normal = -normal
        unit = normal / np.linalg.norm(normal)
        k = self.lod.normal(unit)
        c = self.lod.point(centre)
        ids = [self.lod.point(p) for p in ring]
        for j in range(len(ring)):
            a, b = j, (j + 1) % len(ring)
            if np.linalg.norm(np.cross(ring[a] - centre, ring[b] - centre)) < 1e-9:
                continue
            self.tri([c, ids[a], ids[b]], [k, k, k], [uv(centre, unit), uv(ring[a], unit), uv(ring[b], unit)], texture)

    def quad(self, corners, texture, uv, facing):
        """A flat quad (four corners in order) facing along `facing`."""
        c = np.asarray(corners, dtype=np.float64)
        centre = c.mean(axis=0)
        self.surface([[c[0], c[1]], [c[3], c[2]]], texture, uv, centre - np.asarray(facing, dtype=np.float64), smooth=False)


def uv_box(scale):
    def uv(p, n):
        a = np.abs(n)
        if a[1] >= a[0] and a[1] >= a[2]:
            return p[0] / scale, p[2] / scale
        if a[0] >= a[2]:
            return p[2] / scale, -p[1] / scale
        return p[0] / scale, -p[1] / scale
    return uv


def uv_flat(key):
    u = palette_uv(key)
    return lambda p, n: u


UV_SUPER = uv_box(6.0)
UV_DECK = lambda p, n: (p[0] / 6.0, p[2] / 6.0)
UV_HULL = lambda p, n: (p[2] / 12.0, (YT - p[1]) / (YT - YB))


def rect(x0, x1, z0, z1, y):
    return [(x0, y, z0), (x1, y, z0), (x1, y, z1), (x0, y, z1)]


def octagon(hw, z0, z1, chamfer, y):
    """A deckhouse footprint: a rectangle with its forward corners cut."""
    return [(-hw, y, z0), (hw, y, z0), (hw, y, z1 - chamfer), (hw - chamfer, y, z1), (-hw + chamfer, y, z1),
            (-hw, y, z1 - chamfer)]


def block(b, ring_lo, ring_hi, side=None, roof=None):
    """A deckhouse level: two rings joined, flat-shaded, roofed."""
    side = side or tex("bs_super")
    roof = roof or tex("bs_roof")
    lo, hi = np.asarray(ring_lo, float), np.asarray(ring_hi, float)
    b.surface([lo, hi], side, UV_SUPER, (lo.mean(axis=0) + hi.mean(axis=0)) / 2, smooth=False, closed=True,
              cap0=side, cap1=roof)


def circle(c, r, y, seg, rz=None, phase=0.0):
    rz = r if rz is None else rz
    return [(c[0] + r * math.sin(phase + 2 * math.pi * k / seg), y, c[1] + rz * math.cos(phase + 2 * math.pi * k / seg))
            for k in range(seg)]


def tube(b, a, d, radii, seg, texture, uv, cap_end=True, cap_start=False, cap_tex=None):
    """A round tube from point a along direction d: radii is [(distance along, radius)]."""
    a, d = np.asarray(a, float), np.asarray(d, float)
    d = d / np.linalg.norm(d)
    ref = np.array([0.0, 1.0, 0.0]) if abs(d[1]) < 0.9 else np.array([1.0, 0.0, 0.0])
    e1 = np.cross(d, ref)
    e1 /= np.linalg.norm(e1)
    e2 = np.cross(d, e1)
    rings = [[a + d * s + (e1 * math.cos(2 * math.pi * k / seg) + e2 * math.sin(2 * math.pi * k / seg)) * r
              for k in range(seg)] for s, r in radii]
    mid = a + d * (radii[0][0] + radii[-1][0]) / 2
    axis = lambda c: a + d * np.dot(c - a, d)  # the axis point nearest the face: a long tube's inside
    b.surface(rings, texture, uv, axis, smooth=True, closed=True,
              cap0=(cap_tex or texture) if cap_start else None, cap1=(cap_tex or texture) if cap_end else None)
    return mid


def rod(b, p0, p1, r, seg, key="mast"):
    p0, p1 = np.asarray(p0, float), np.asarray(p1, float)
    d = p1 - p0
    tube(b, p0, d, [(0, r), (np.linalg.norm(d), r)], seg, tex("bs_palette"), uv_flat(key), cap_end=True, cap_start=True)


# ---- the ship's parts -------------------------------------------------------------------------------

class Detail:
    def __init__(self, level):
        self.level = level
        self.stations = (72, 40, 22)[level]
        self.below, self.above = ((9, 6), (6, 4), (4, 2))[level]
        self.seg = (16, 10, 6)[level]
        self.small = level == 0
        self.medium = level <= 1


def hull(b, det, draft):
    ts = stations(det.stations)
    rings, decks = [], []
    for t in ts:
        half = section(t, draft, det.below, det.above)
        z, s, k = t * HALF_LENGTH, sheer(t), keel(t, draft)
        full = [(-x, y) for x, y in reversed(half[1:])] + half
        rings.append([(x, y, z + bow_rake(t, y, s, k)) for x, y in full])
        bd = half_beam(t, True)
        across = 6
        decks.append([(x, s + 0.25 * (1 - (x / bd) ** 2) if bd > 1e-6 else s, z)
                      for x in np.linspace(-bd, bd, across + 1)])
    # inside the hull: on the centre line, half way up, and a tenth of the way back towards amidships -- level with the
    # face, near the stem (where both sides close on the centre line) the test turned faces inward: the bow was see-
    # through from ahead (owner, 2026-10-28)
    mid = lambda c: np.array([0.0, (sheer(c[2] / HALF_LENGTH) + keel(c[2] / HALF_LENGTH, draft)) / 2, c[2] * 0.9])
    b.surface(rings, tex("bs_hull"), UV_HULL, mid, smooth=True)
    b.surface(decks, tex("bs_deck"), UV_DECK, lambda c: c - np.array([0, 1.0, 0]), smooth=True)
    # the transom: the stern section closed by the deck's camber
    stern = rings[0] + [p for p in reversed(decks[0][1:-1])]
    b.cap(stern, tex("bs_hull"), lambda p, n: (p[0] / 12.0, (YT - p[1]) / (YT - YB)),
          np.array([0, 3.0, ts[0] * HALF_LENGTH + 5]))
    return ts


def deck_y(z, x=0.0):
    t = z / HALF_LENGTH
    bd = half_beam(t, True)
    return sheer(t) + 0.25 * (1 - min((x / bd) ** 2, 1.0) if bd > 1e-6 else 0.0)


def turret(b, det, cx, cz, base_y, yaw_deg, guns, scale, barbette, names=(), gun_names=(), rangefinder=False):
    """A gun house on its barbette. Local frame: z out along the guns; yaw turns it about y (0 = facing the bow)."""
    yaw = math.radians(yaw_deg)
    cy, sy = math.cos(yaw), math.sin(yaw)

    def place(p):
        x, y, z = p
        return (cx + x * cy + z * sy, y, cz - x * sy + z * cy)

    s = scale
    foot = [(3.6, 5.6), (5.3, 2.5), (5.3, -5.0), (4.4, -6.4)]  # starboard half, bow to stern
    roof = [(3.5, 3.6), (5.0, 2.0), (5.0, -4.8), (4.2, -6.1)]  # set back: a sloped face plate

    def ring(outline, y):
        half = [(x * s, z * s) for x, z in outline]
        return [place((x, y, z)) for x, z in half + [(-x, z) for x, z in reversed(half)]]

    h = 3.1 * s
    if barbette > 0:  # (fixed: the house turns on it)
        seg = max(det.seg, 8)
        lo = [place(p) for p in circle((0, 0), 5.4 * s, base_y - barbette - 0.4, seg)]
        hi = [place(p) for p in circle((0, 0), 5.4 * s, base_y, seg)]
        b.surface([lo, hi], tex("bs_super"), UV_SUPER, place((0, base_y - barbette / 2, 0)), smooth=True, closed=True)
    b.groups = tuple(names)
    lo_ring, hi_ring = ring(foot, base_y), ring(roof, base_y + h)
    block(b, lo_ring, hi_ring)
    if det.medium and scale > 0.6:
        for hx in (-2.4, 2.4):  # roof hatches
            thin_box_local(b, place, (hx * s - 0.5, base_y + h, -3.6 * s), (hx * s + 0.5, base_y + h + 0.35, -2.4 * s), "dark")
    if rangefinder:
        tube(b, place((-7.0 * s, base_y + h - 0.6, -3.2 * s)), np.subtract(place((1, 0, 0)), place((0, 0, 0))),
             [(0, 0.42 * s), (14.0 * s, 0.42 * s)], max(det.seg // 2, 6), tex("bs_super"), UV_SUPER, cap_start=True)
    # the guns, elevated 3 degrees; their roots inside the face
    b.groups = tuple(names) + tuple(gun_names)
    el = math.radians(3.0)
    d = np.subtract(place((0, math.sin(el), math.cos(el))), place((0, 0, 0)))
    spacing = 1.75 * s if guns == 3 else 1.2 * s
    offsets = [(-1 + i) * spacing for i in range(3)] if guns == 3 else [-spacing / 2, spacing / 2]
    length = 17.0 * s
    muzzles = []
    for ox in offsets:
        root = place((ox, base_y + 1.5 * s, 3.0 * s))
        radii = [(0, 0.55 * s), (1.0 * s, 0.5 * s), (length - 0.8 * s, 0.33 * s), (length - 0.75 * s, 0.39 * s),
                 (length, 0.39 * s)]
        tube(b, root, d, radii, det.seg, tex("bs_palette"), uv_flat("barrel"), cap_tex=tex("bs_palette"))
        if det.medium:  # canvas blast bag where the gun leaves the house
            bag = np.asarray(root) + d * (1.2 * s)
            tube(b, bag, d, [(0, 0.78 * s), (1.3 * s, 0.7 * s)], det.seg, tex("bs_palette"), uv_flat("canvas"),
                 cap_start=True)
        muzzles.append((np.asarray(root), np.asarray(root) + d * length))
    b.groups = ()
    return muzzles, place((0, base_y + 1.5 * s, 3.0 * s)), place


def thin_box_local(b, place, lo, hi, key):
    ring_lo = [place(p) for p in rect(lo[0], hi[0], lo[2], hi[2], lo[1])]
    ring_hi = [place(p) for p in rect(lo[0], hi[0], lo[2], hi[2], hi[1])]
    centre = np.mean(np.vstack([ring_lo, ring_hi]), axis=0)
    b.surface([ring_lo, ring_hi], tex("bs_palette"), uv_flat(key), centre, smooth=False, closed=True,
              cap0=tex("bs_palette"), cap1=tex("bs_palette"))


def windows(b, p0, p1, y0, y1, count, out):
    """A row of window panes on a wall from p0 to p1 (x, z), 3 cm proud of it, facing `out`."""
    p0, p1, out = np.asarray(p0, float), np.asarray(p1, float), np.asarray(out, float)
    for k in range(count):
        a = p0 + (p1 - p0) * (k + 0.15) / count
        c = p0 + (p1 - p0) * (k + 0.85) / count
        off = out * 0.03
        corners = [(a[0] + off[0], y0, a[1] + off[2]), (c[0] + off[0], y0, c[1] + off[2]),
                   (c[0] + off[0], y1, c[1] + off[2]), (a[0] + off[0], y1, a[1] + off[2])]
        b.quad(corners, tex("bs_palette"), uv_flat("glass"), out)


def funnel(b, det, cz, y0, y1, rake):
    seg = max(det.seg + 4, 8)
    rings = []
    for f in (0.0, 0.55, 0.88):
        y = y0 + (y1 - y0) * f
        rings.append(circle((0, cz - rake * f), 2.5, y, seg, rz=3.6))
    b.surface(rings, tex("bs_super"), UV_SUPER, lambda c: np.array([0, c[1], cz - rake * (c[1] - y0) / (y1 - y0)]),
              smooth=True, closed=True)
    cap = [rings[-1], circle((0, cz - rake), 2.5, y1, seg, rz=3.6), circle((0, cz - rake), 2.15, y1, seg, rz=3.2)]
    b.surface(cap, tex("bs_palette"), uv_flat("black"), lambda c: np.array([0, c[1] - 1, cz - rake]), smooth=True,
              closed=True)
    inner = circle((0, cz - rake), 2.15, y1 - 0.05, seg, rz=3.2)
    b.cap(inner, tex("bs_palette"), uv_flat("black"), np.array([0, y1 - 3, cz - rake]))


def aa_mount(b, det, x, y, z, yaw):
    yawr = math.radians(yaw)
    cy, sy = math.cos(yawr), math.sin(yawr)
    place = lambda p: (x + p[0] * cy + p[2] * sy, p[1], z - p[0] * sy + p[2] * cy)
    thin_box_local(b, place, (-0.9, y, -0.9), (0.9, y + 0.9, 0.9), "mast")
    d = np.subtract(place((0, math.sin(0.5), math.cos(0.5))), place((0, 0, 0)))
    for ox in (-0.3, 0.3):
        tube(b, place((ox, y + 0.6, 0.5)), d, [(0, 0.07), (3.0, 0.07)], 4, tex("bs_palette"), uv_flat("dark"))


def superstructure(b, det):
    D = 6.9  # the base of the houses, under the cambered deck
    hw = 9.0
    block(b, octagon(hw, -27.0, 15.0, 2.5, D), octagon(hw, -27.0, 15.0, 2.5, 10.6))  # 01 level
    block(b, octagon(6.5, 3.0, 15.0, 1.8, 10.6), octagon(6.5, 3.0, 15.0, 1.8, 13.4))  # 02 level
    block(b, octagon(5.5, 7.0, 14.0, 1.5, 13.4), octagon(5.5, 7.0, 14.0, 1.5, 15.8))  # the bridge
    thin_box_local(b, lambda p: p, (-8.6, 14.7, 10.2), (8.6, 15.0, 12.8), "rail")  # bridge wings
    # the tower, tapering to the main director
    block(b, rect(-3.2, 3.2, 7.4, 12.2, 15.8), rect(-2.0, 2.0, 8.4, 11.2, 30.0))
    for y, r in ((21.0, 4.6), (26.0, 3.8)):
        thin_box_local(b, lambda p: p, (-r, y, 6.6), (r, y + 0.35, 12.8), "mast")
    block(b, rect(-2.6, 2.6, 7.8, 11.8, 30.0), rect(-2.4, 2.4, 8.0, 11.5, 32.2))
    tube(b, (-4.6, 31.4, 9.0), (1, 0, 0), [(0, 0.38), (9.2, 0.38)], max(det.seg // 2, 6), tex("bs_super"), UV_SUPER,
         cap_start=True)
    rod(b, (0, 32.2, 9.6), (0, 41.0, 9.6), 0.22, max(det.seg // 3, 4))
    rod(b, (-5.0, 37.5, 9.6), (5.0, 37.5, 9.6), 0.1, 4)
    # windows: the bridge front and sides, the 02 level's front
    windows(b, (-4.0, 14.0), (4.0, 14.0), 14.35, 15.25, 8, (0, 0, 1))
    for sgn in (-1, 1):
        windows(b, (sgn * 5.5, 7.6), (sgn * 5.5, 12.4), 14.35, 15.25, 4, (sgn, 0, 0))
        windows(b, (sgn * 4.0, 14.0), (sgn * 5.5, 12.5), 14.35, 15.25, 1, (sgn * 0.71, 0, 0.71))
    windows(b, (-4.7, 15.0), (4.7, 15.0), 11.7, 12.5, 7, (0, 0, 1))
    funnel(b, det, -2.0, 10.6, 22.6, 1.8)
    funnel(b, det, -13.5, 10.6, 21.6, 1.8)
    # aft superstructure and its tripod mast
    block(b, octagon(4.0, -27.0, -19.0, 1.0, 10.6), octagon(4.0, -27.0, -19.0, 1.0, 14.4))
    apex = (0.0, 27.0, -22.5)
    for foot in ((0.0, 14.4, -19.6), (-3.0, 14.4, -25.5), (3.0, 14.4, -25.5)):
        rod(b, foot, apex, 0.32, max(det.seg // 3, 4))
    thin_box_local(b, lambda p: p, (-2.2, 22.0, -24.6), (2.2, 22.3, -20.6), "mast")
    block(b, rect(-1.4, 1.4, -23.6, -21.0, 22.3), rect(-1.3, 1.3, -23.4, -21.2, 24.0))
    rod(b, (0, 27.0, -22.5), (0, 33.5, -22.5), 0.16, 4)
    rod(b, (-3.5, 30.0, -22.5), (3.5, 30.0, -22.5), 0.08, 4)
    if det.medium:
        for x, y, z, yaw in ((-4.9, 13.4, 4.4, -60), (4.9, 13.4, 4.4, 60), (-2.6, 14.4, -24.2, -120), (2.6, 14.4, -24.2, 120),
                             (-7.5, 10.6, -24.8, -100), (7.5, 10.6, -24.8, 100)):
            aa_mount(b, det, x, y, z, yaw)
        for sgn in (-1, 1):  # searchlights on the funnel platform
            tube(b, (sgn * 3.3, 13.0, -7.9), (0, 0, 1), [(0, 0.55), (0.9, 0.55)], 8, tex("bs_palette"), uv_flat("mast"),
                 cap_start=True, cap_tex=tex("bs_palette"))
            thin_box_local(b, lambda p: p, (sgn * 3.3 - 0.9, 10.6, -8.5), (sgn * 3.3 + 0.9, 12.4, -6.2), "mast")


def forecastle(b, det, draft):
    # the breakwater ahead of turret A: a low V of plate
    rings = []
    for x in np.linspace(-6.5, 6.5, 9):
        z = 57.0 + 3.2 * (1 - abs(x) / 6.5)
        y0 = deck_y(z, x) - 0.2
        rings.append([(x, y0, z), (x, y0 + 1.3, z)])
    rings = np.asarray(rings).transpose(1, 0, 2)
    b.surface(rings, tex("bs_super"), UV_SUPER, lambda c: c - np.array([0, 0, 0.5]), smooth=False)
    b.surface(rings + np.array([0, 0, -0.08]), tex("bs_super"), UV_SUPER, lambda c: c + np.array([0, 0, 0.5]), smooth=False)
    # the jack staff (no ensign staff aft: the helicopter's rotor turns there)
    rod(b, (0, deck_y(82.5), 82.5), (0, deck_y(82.5) + 5.0, 82.5), 0.08, 4)
    # the hawse pipes: dark ovals on the bow, 3 cm proud of the plating
    for sgn in (-1, 1):
        z = 73.5
        t = z / HALF_LENGTH
        y = sheer(t) - 1.4
        half = section(t, draft, 24, 24)
        x = max(px for px, py in half if py <= y + 0.5)
        ring = [(sgn * (x + 0.06), y + 0.55 * math.cos(a), z + 0.8 * math.sin(a)) for a in np.linspace(0, 2 * math.pi, 9)[:-1]]
        b.cap(ring, tex("bs_palette"), uv_flat("black"), np.array([0, y, z]))


def railings(b, ts):
    """Stanchions and two rails along both deck edges (the finest LOD only)."""
    for sgn in (-1, 1):
        edge = []
        for t in ts:
            if t < -0.995 or t > 0.97:
                continue
            bd = half_beam(t, True)
            edge.append(np.array([sgn * (bd - 0.15), sheer(t), t * HALF_LENGTH]))
        for k in range(len(edge) - 1):
            for h in (0.55, 1.05):
                a, c = edge[k] + [0, h, 0], edge[k + 1] + [0, h, 0]
                d = c - a
                tube(b, a, d, [(0, 0.035), (np.linalg.norm(d), 0.035)], 3, tex("bs_palette"), uv_flat("rail"), cap_end=False)
        last = -1e9
        for p in edge:
            if p[2] - last < 2.4:
                continue
            last = p[2]
            tube(b, p - [0, 0.1, 0], (0, 1, 0), [(0, 0.03), (1.15, 0.03)], 3, tex("bs_palette"), uv_flat("rail"))


TURRETS = [  # name, z, yaw, barbette height above the deck, rangefinder
    ("A", 44.0, 0.0, 1.0, False), ("B", 27.0, 0.0, 3.8, True), ("X", -37.0, 180.0, 3.8, True),
]  # (no Y turret: the quarterdeck aft of X is the helipad)
SECONDARIES = [(-1.0, 45.0), (-10.0, 90.0), (-21.0, 125.0)]


def visual(det, draft):
    lod = Lod()
    b = Builder(lod)
    ts = hull(b, det, draft)
    mounts = []
    # the main turrets are the ship's battery (ShipBattery.cpp): "op_turret_N" turns, "op_guns_N" elevates
    for n, (name, z, yaw, barbette, rf) in enumerate(TURRETS, 1):
        base = deck_y(z) + barbette
        muzzles, trunnion, place = turret(b, det, 0.0, z, base, yaw, 3, 1.0, barbette + 0.3, (f"op_turret_{n}",),
                                          (f"op_guns_{n}",), rf)
        mounts.append((muzzles, trunnion, place, base))
    superstructure(b, det)
    for z, yaw in SECONDARIES:
        for sgn in (-1, 1):
            turret(b, det, sgn * 6.4, z, 10.6, sgn * yaw, 2, 0.42, 0.0)
    forecastle(b, det, draft)
    helipad(b)
    flag_proxy(lod)
    if det.small:
        railings(b, ts)
    return lod, mounts


def deck_quad(b, x0, x1, z0, z1, key, n=4):
    """A painted patch on the deck, 3 cm proud of it, following the camber."""
    rows = [[(x, deck_y(z, x) + 0.03, z) for x in np.linspace(x0, x1, n + 1)] for z in np.linspace(z0, z1, n + 1)]
    b.surface(rows, tex("bs_palette"), uv_flat(key), lambda c: c - np.array([0, 1.0, 0]), smooth=False)


def helipad(b):
    """The quarterdeck's landing spot: a dark non-skid square, the yellow touchdown circle and a white H."""
    z = HELIPAD_Z
    deck_quad(b, -8.3, 8.3, z - 10.5, z + 10.5, "pad", 6)
    segs = 40
    for k in range(segs):  # the circle, 0.5 m wide, 7 m radius
        a0, a1 = 2 * math.pi * k / segs, 2 * math.pi * (k + 1) / segs
        ring = [(r * math.sin(a), r * math.cos(a)) for r, a in ((6.75, a0), (7.25, a0), (7.25, a1), (6.75, a1))]
        quad = [(x, deck_y(z + zz, x) + 0.05, z + zz) for x, zz in ring]
        b.quad(quad, tex("bs_palette"), uv_flat("yellow"), (0, 1, 0))
    for x0, x1, z0, z1 in ((-2.6, -1.8, -3.0, 3.0), (1.8, 2.6, -3.0, 3.0), (-1.8, 1.8, -0.4, 0.4)):  # the H
        quad = [(x, deck_y(z + zz, x) + 0.05, z + zz) for x, zz in ((x0, z0), (x1, z0), (x1, z1), (x0, z1))]
        b.quad(quad, tex("bs_palette"), uv_flat("white"), (0, 1, 0))




def flag_proxy(lod):
    """The flag proxy's triangle: its origin at FLAG_AT, its frame the ship's (a proxy's frame is read from the file's
    points without the loader's half turn, so the forward edge is written to come out as the file's +z, the
    Tidewater boat's crew proxies' measured rule)."""
    at = np.asarray(FLAG_AT)
    ids = [lod.point(at), lod.point(at - np.array([0.0, 0.0, 0.1])), lod.point(at + np.array([0.0, 0.2, 0.0]))]
    k = lod.normal((0, 1, 0))
    lod.faces.append((ids, [k, k, k], [(0, 0)] * 3, ""))
    lod.select((FLAG_PROXY,), ids, [len(lod.faces) - 1])


# ---- geometry, roadway, memory ----------------------------------------------------------------------

def hull_boxes(draft):
    out = []
    edges = np.linspace(-HALF_LENGTH, HALF_LENGTH, 15)
    for z0, z1 in zip(edges[:-1], edges[1:]):
        ts = np.linspace(z0, z1, 6) / HALF_LENGTH
        hw = min(half_beam(t, False) for t in ts)
        if z1 > 0.9 * HALF_LENGTH:
            hw = half_beam(z0 / HALF_LENGTH, False) * 0.5
        hw = max(hw, 0.8)
        bottom = max(keel(t, draft) for t in ts)
        top = min(sheer(t) for t in ts)
        out.append(("hull", (-hw * 0.96, bottom, z0), (hw * 0.96, top, z1)))
    return out


def upper_boxes():
    out = [("01 level", (-9.0, 6.9, -27.0), (9.0, 10.6, 15.0)), ("02 level", (-6.5, 10.6, 3.0), (6.5, 13.4, 15.0)),
           ("bridge", (-5.5, 13.4, 7.0), (5.5, 15.8, 14.0)), ("tower", (-2.6, 15.8, 7.8), (2.6, 32.2, 11.8)),
           ("funnel 1", (-2.5, 10.6, -6.4), (2.5, 22.6, 2.4)), ("funnel 2", (-2.5, 10.6, -17.9), (2.5, 21.6, -9.1)),
           ("aft house", (-4.0, 10.6, -27.0), (4.0, 14.4, -19.0))]
    for name, z, yaw, barbette, _ in TURRETS:
        base = deck_y(z) + barbette
        out.append((f"turret {name}", (-5.3, deck_y(z) - 0.2, z - 6.4), (5.3, base + 3.1, z + 6.4)))
    return out


def box_faces(lo, hi):
    (x0, y0, z0), (x1, y1, z1) = lo, hi
    v = [(x0, y0, z0), (x1, y0, z0), (x1, y1, z0), (x0, y1, z0), (x0, y0, z1), (x1, y0, z1), (x1, y1, z1), (x0, y1, z1)]
    f = [(0, 2, 1), (0, 3, 2), (4, 5, 6), (4, 6, 7), (0, 1, 5), (0, 5, 4), (3, 7, 6), (3, 6, 2), (0, 4, 7), (0, 7, 3), (1, 2, 6),
         (1, 6, 5)]
    return v, f  # outward-facing (b - a) x (c - a)


def box_lod(boxes):
    lod = Lod()
    for i, (_, lo, hi) in enumerate(boxes):
        v, f = box_faces(lo, hi)
        base = len(lod.points)
        for p in v:
            lod.point(p)
        first = len(lod.faces)
        k = lod.normal((0, 1, 0))
        for t in f:
            lod.faces.append(([base + t[0], base + t[1], base + t[2]], [k, k, k], [(0, 0)] * 3, ""))
        lod.select((f"Component{i + 1:02d}",), range(base, base + 8), range(first, len(lod.faces)))
    return lod


def solve_masses(points, total, com):
    """Point masses as even as possible (maximum entropy: w_i = exp(lambda . (1, x, y, z)), all positive) whose sum is
    total and whose centre is com."""
    p = np.asarray(points, dtype=np.float64)
    phi = np.hstack([np.ones((len(p), 1)), p])
    b = np.array([total, total * com[0], total * com[1], total * com[2]])
    lam = np.array([np.log(total / len(p)), 0.0, 0.0, 0.0])
    for _ in range(200):
        w = np.exp(phi @ lam)
        r = phi.T @ w - b
        if np.abs(r).max() < 1e-6 * total:
            return w
        lam -= np.linalg.solve(phi.T @ (phi * w[:, None]), r)
    raise RuntimeError("mass distribution did not converge")


def roadway():
    """The weather decks a man stands on (quads both ways round, as the Tidewater boat's)."""
    lod = Lod()
    k = lod.normal((0, 1, 0))
    ts = stations(30)
    for t0, t1 in zip(ts[:-1], ts[1:]):
        for x0, x1 in ((-1, 0), (0, 1)):
            q = []
            for t, xs in ((t0, (x0, x1)), (t1, (x1, x0))):
                bd = half_beam(t, True)
                for x in xs:
                    q.append((x * bd, deck_y(t * HALF_LENGTH, x * bd), t * HALF_LENGTH))
            base = len(lod.points)
            for p in q:
                lod.point(p)
            for tri in ((0, 1, 2), (0, 2, 3), (0, 2, 1), (0, 3, 2)):
                lod.faces.append(([base + i for i in tri], [k, k, k], [(0, 0)] * 3, ""))
    for _, lo, hi in upper_boxes():  # the house tops and turret roofs (the open bridge on top among them)
        q = [(lo[0], hi[1], lo[2]), (hi[0], hi[1], lo[2]), (hi[0], hi[1], hi[2]), (lo[0], hi[1], hi[2])]
        base = len(lod.points)
        for p in q:
            lod.point(p)
        for tri in ((0, 1, 2), (0, 2, 3), (0, 2, 1), (0, 3, 2)):
            lod.faces.append(([base + i for i in tri], [k, k, k], [(0, 0)] * 3, ""))
    return lod


def memory(mounts):
    lod = Lod()
    muzzles, trunnion, _, base = mounts[0]
    centre_root, centre_muzzle = muzzles[1]
    named = {  # turret A for the type's Turret (BigShip's gun), the bridge eye
        "osa veze": [(0.0, base, TURRETS[0][1]), (0.0, base + 3.0, TURRETS[0][1])],
        "osa hlavne": [(trunnion[0] - 2.5, trunnion[1], trunnion[2]), (trunnion[0] + 2.5, trunnion[1], trunnion[2])],
        "usti hlavne": [centre_muzzle], "konec hlavne": [centre_root],
        "pilot": [(0.0, 15.2, 13.2)],
        "op_helipad": [(0.0, deck_y(HELIPAD_Z), HELIPAD_Z)],
        "pos driver": [(x, deck_y(z, x), z) for x, z in BOARDING],
        "pos cargo": [(x, deck_y(z, x), z) for x, z in BOARDING],
    }
    for n, (muzzles, trunnion, place, base) in enumerate(mounts, 1):
        named[f"op_turret_{n}_axis"] = [place((0.0, base - 1.0, 0.0)), place((0.0, base + 3.0, 0.0))]
        named[f"op_guns_{n}_axis"] = [place((-2.5, trunnion[1], 3.0)), place((2.5, trunnion[1], 3.0))]
        for k, (root, muzzle) in enumerate(muzzles, 1):
            named[f"op_muzzle_{n}_{k}"] = [muzzle]
            named[f"op_breech_{n}_{k}"] = [root]
    for name, pts in named.items():
        ids = [lod.point(p) for p in pts]
        lod.select((name,), ids, [])
    return lod


# ---- textures ---------------------------------------------------------------------------------------

def noise(shape, cells, seed):
    """Tileable value noise, 0..1."""
    rng = np.random.default_rng(seed)
    h, w = shape
    g = rng.random((cells[0], cells[1]))
    y = np.arange(h) * cells[0] / h
    x = np.arange(w) * cells[1] / w
    y0, x0 = np.floor(y).astype(int), np.floor(x).astype(int)
    fy, fx = (y - y0)[:, None], (x - x0)[None, :]
    fy, fx = fy * fy * (3 - 2 * fy), fx * fx * (3 - 2 * fx)
    a = g[y0 % cells[0]][:, x0 % cells[1]]
    b = g[y0 % cells[0]][:, (x0 + 1) % cells[1]]
    c = g[(y0 + 1) % cells[0]][:, x0 % cells[1]]
    d = g[(y0 + 1) % cells[0]][:, (x0 + 1) % cells[1]]
    return a * (1 - fx) * (1 - fy) + b * fx * (1 - fy) + c * (1 - fx) * fy + d * fx * fy


def fractal(shape, seed, base=4):
    return sum(noise(shape, (base * 2 ** o, base * 2 ** o), seed + o) * 0.5 ** o for o in range(4)) / 1.875


def save(img, path):
    Image.fromarray(np.clip(img + 0.5, 0, 255).astype(np.uint8)).save(path)


def hull_image():
    """The hull's paint, by height (rows, YT at the top) and along the hull (columns, 12 m a tile): antifouling red,
    boot topping, the dark navy blue of the hull up to the lowest deck edge, haze grey above; plate seams, portholes,
    rust from the seams and grime at the waterline."""
    h, w = 1024, 512
    y = YT - (np.arange(h) + 0.5) / h * (YT - YB)
    z = (np.arange(w) + 0.5) / w * 12.0
    Y, Z = np.meshgrid(y, z, indexing="ij")
    img = np.zeros((h, w, 3))
    bands = [(-99, -0.75, (112, 42, 36)), (-0.75, 0.55, (34, 35, 38)), (0.55, 6.0, (66, 75, 88)), (6.0, 99, (126, 133, 141))]
    for lo, hi, c in bands:
        m = (Y >= lo) & (Y < hi)
        img[m] = c
    img *= (0.94 + 0.12 * fractal((h, w), 3))[..., None]
    above = Y > 0.55
    grime = np.clip(1 - (Y - 0.55) / 0.5, 0, 1) * above
    img = img * (1 - 0.25 * grime[..., None]) + np.array([40, 48, 38]) * 0.25 * grime[..., None]
    # strakes every 2.2 m and butts every 6 m (staggered per strake)
    strake = np.floor((Y - 0.55) / 2.2)
    seam_h = np.abs(((Y - 0.55) / 2.2) - np.round((Y - 0.55) / 2.2)) * 2.2 < 0.02
    butt = np.abs(((Z + 3.0 * (strake % 2)) / 6.0) - np.round((Z + 3.0 * (strake % 2)) / 6.0)) * 6.0 < 0.025
    seams = (seam_h | butt) & above
    img[seams] *= 0.86
    # portholes, two rows
    for row_y in (4.3, 8.4):
        for k in range(8):
            pz = (k + 0.5) * 1.5
            d = np.hypot(Y - row_y, Z - pz)
            img[d < 0.2] = img[d < 0.2] * 0.8 + 20
            img[d < 0.15] = (24, 28, 34)
    # rust: streaks running down from a few seams and portholes
    rng = np.random.default_rng(11)
    for _ in range(14):
        sz, sy = rng.random() * 12.0, rng.choice([4.15, 8.25, 2.75, 4.95])
        width, length = 0.05 + rng.random() * 0.08, 0.6 + rng.random() * 1.6
        dz = np.abs(Z - sz)
        dz = np.minimum(dz, 12.0 - dz)
        m = (dz < width) & (Y < sy) & (Y > sy - length) & above
        fade = (1 - (sy - Y) / length) * (1 - dz / width)
        a = np.clip(fade * 0.35, 0, 1)[m][:, None]
        img[m] = img[m] * (1 - a) + np.array([105, 62, 40]) * a
    return img


def deck_image():
    """Teak planks along the ship (v), 15 cm wide, butted every 4-6 m, black caulking."""
    n = 512
    x = (np.arange(n) + 0.5) / n * 6.0
    zz = (np.arange(n) + 0.5) / n * 6.0
    Z, X = np.meshgrid(zz, x, indexing="ij")
    plank = np.floor(X / 0.15)
    rng = np.random.default_rng(5)
    tone = rng.random(64)
    offs = rng.random(64) * 6.0
    base = np.array([152, 124, 92], dtype=np.float64)
    t = tone[(plank % 64).astype(int)]
    img = base * (0.86 + 0.2 * t)[..., None]
    grain = noise((n, n), (8, 96), 21)
    img *= (0.93 + 0.1 * grain)[..., None]
    img *= (0.95 + 0.08 * fractal((n, n), 7))[..., None]
    caulk = (X / 0.15 - plank) < 0.08
    butt = np.abs(((Z + offs[(plank % 64).astype(int)]) % 6.0) - 3.0) > 2.97
    img[caulk | butt] = (40, 34, 28)
    return img


def plating_image(colour, seed, streaks):
    n = 512
    img = np.ones((n, n, 3)) * np.array(colour, dtype=np.float64)
    img *= (0.95 + 0.08 * fractal((n, n), seed))[..., None]
    v = (np.arange(n) + 0.5) / n * 6.0
    V, U = np.meshgrid(v, v, indexing="ij")
    seam = (np.abs(U / 1.5 - np.round(U / 1.5)) * 1.5 < 0.012) | (np.abs(V / 2.0 - np.round(V / 2.0)) * 2.0 < 0.012)
    img[seam] *= 0.9
    if streaks:  # rain streaks: darker where water runs down the walls
        s = noise((n, n), (2, 48), seed + 9)
        img *= (1 - 0.07 * np.clip(s * 2 - 1, 0, 1))[..., None]
    return img


def palette_image():
    img = np.zeros((64, 64, 3))
    for i, k in enumerate(PALETTE_KEYS):
        r, c = divmod(i, 8)
        img[r * 8:(r + 1) * 8, c * 8:(c + 1) * 8] = COLOURS[k]
    return img


TEXTURES = {
    "bs_hull": hull_image, "bs_deck": deck_image, "bs_super": lambda: plating_image((128, 135, 143), 31, True),
    "bs_roof": lambda: plating_image((70, 80, 94), 41, False), "bs_palette": palette_image,
}


# ---- writing ----------------------------------------------------------------------------------------

def to_file(p):
    """Engine frame -> MLOD file (the loader turns it back: (x, y, z) -> (-x, y, -z))."""
    return np.asarray(p, dtype=np.float64) * np.array([-1.0, 1.0, -1.0])


def lod_bytes(lod, resolution, centre, mass=None, properties=()):
    pts = [to_file(p) - centre for p in lod.points]
    nrm = [-to_file(n) for n in lod.normals] or [np.array([0.0, 1.0, 0.0])]
    np_, nf = len(pts), len(lod.faces)
    out = [b"P3DM", struct.pack("<iiiiii", 28, 256, np_, len(nrm), nf, 0)]
    out.append(b"".join(struct.pack("<fffi", float(p[0]), float(p[1]), float(p[2]), 0) for p in pts))
    out.append(b"".join(struct.pack("<fff", float(n[0]), float(n[1]), float(n[2])) for n in nrm))
    for pidx, nidx, uvs, texture in lod.faces:
        order = (0, 2, 1)  # into the surface, as MLOD faces are
        rec = [struct.pack("<i", 3)]
        for i in range(4):
            if i < 3:
                o = order[i]
                rec.append(struct.pack("<iiff", int(pidx[o]), int(nidx[o]) if nidx else 0, float(uvs[o][0]), float(uvs[o][1])))
            else:
                rec.append(struct.pack("<iiff", 0, 0, 0.0, 0.0))
        rec.append(struct.pack("<I", 0))
        rec.append(texture.encode("ascii") + b"\0" + b"\0")
        out.append(b"".join(rec))
    out.append(b"TAGG")
    for name, (sp, sf) in lod.sel.items():
        pay = bytearray(np_ + nf)
        for p in sp:
            pay[p] = 1
        for f in sf:
            pay[np_ + f] = 1
        out.append(b"\x01" + name.encode() + b"\0" + struct.pack("<i", len(pay)) + bytes(pay))
    if mass is not None:
        pay = struct.pack(f"<{np_}f", *mass)
        out.append(b"\x01#Mass#\0" + struct.pack("<i", len(pay)) + pay)
    for k, v in properties:
        pay = k.encode().ljust(64, b"\0") + v.encode().ljust(64, b"\0")
        out.append(b"\x01#Property#\0" + struct.pack("<i", len(pay)) + pay)
    out.append(b"\x01#EndOfFile#\0" + struct.pack("<i", 0))
    out.append(struct.pack("<f", resolution))
    return b"".join(out)


def predicted_draft(boxes):
    """Ship.cpp's rest draft for this hull: 4 * GeometrySphere / 80 (the geometry LOD's bounding sphere, about the
    centre the loader puts the model on)."""
    pts = np.array([p for _, lo, hi in boxes for p in (lo, hi)], dtype=np.float64)
    centre = (pts.min(axis=0) + pts.max(axis=0)) / 2
    corners = np.array([[x, y, z] for _, lo, hi in boxes for x in (lo[0], hi[0]) for y in (lo[1], hi[1]) for z in (lo[2], hi[2])])
    return max(1.0, 4.0 * np.linalg.norm(corners - centre, axis=1).max() / 80.0)


def build():
    # the draft depends on the geometry, which depends on the draft only through the keel: two passes settle it
    draft = 4.3
    for _ in range(3):
        draft = predicted_draft(hull_boxes(draft) + upper_boxes())
    visuals = []
    for level, res in enumerate(VISUAL_RES):
        lod, gun_a = visual(Detail(level), draft)
        visuals.append((lod, res, gun_a))
    boxes = hull_boxes(draft) + upper_boxes()
    geo = box_lod(boxes)
    lods = [(lod, res, {}) for lod, res, _ in visuals]
    # the centre of mass a little under the waterline, amidships
    com = to_file((0.0, -0.5, 0.0))
    mass = solve_masses([to_file(p) for p in geo.points], MASS, com)
    lods.append((geo, RES_GEOMETRY, dict(mass=list(mass), properties=[("class", "vehicle"), ("map", "")])))
    lods.append((box_lod(boxes), RES_FIRE, {}))
    lods.append((roadway(), RES_ROADWAY, {}))
    # the helm view: the medium detail seen from the open bridge on the bridge's roof
    helm, _ = visual(Detail(1), draft)
    k = helm.point((0.0, 17.5, 11.0))
    helm.select(("pilot",), [k], [])
    lods.append((helm, RES_VIEW_PILOT, {}))
    lods.append((memory(visuals[0][2]), RES_MEMORY, {}))
    # written centred on the box of every LOD's points, where the engine puts the model origin
    allp = np.array([to_file(p) for lod, _, _ in lods for p in lod.points])
    centre = (allp.min(axis=0) + allp.max(axis=0)) * 0.5
    # the masses were solved before centring: a rigid shift moves their centre with the points
    blobs = [lod_bytes(lod, res, centre, **kw) for lod, res, kw in lods]
    data = b"MLOD" + bytes([1, 1, 0, 0]) + struct.pack("<I", len(blobs)) + b"".join(blobs)
    counts = [len(lod.faces) for lod, _, _ in visuals]
    return data, draft, counts, len(boxes), centre, visuals[0][0]


def write_obj(lod, path):
    """A preview of a visual LOD as Wavefront OBJ (Blender), in the engine frame, y up."""
    lines = [f"mtllib {path.stem}.mtl"]
    for p in lod.points:
        lines.append(f"v {p[0]:.4f} {p[1]:.4f} {p[2]:.4f}")
    for n in lod.normals:
        lines.append(f"vn {n[0]:.4f} {n[1]:.4f} {n[2]:.4f}")
    uvi = 0
    current = None
    for pidx, nidx, uvs, texture in lod.faces:
        name = texture.split("\\")[-1].replace(".paa", "")
        if name != current:
            lines.append(f"usemtl {name}")
            current = name
        for u, v in uvs:
            lines.append(f"vt {u:.5f} {1 - v:.5f}")
        corners = [f"{pidx[i] + 1}/{uvi + i + 1}/{nidx[i] + 1}" for i in range(3)]
        uvi += 3
        lines.append("f " + " ".join(corners))
    path.write_text("\n".join(lines))
    mtl = []
    for name in TEXTURES:
        mtl += [f"newmtl {name}", f"map_Kd {name}.png", ""]
    path.with_suffix(".mtl").write_text("\n".join(mtl))


def config(draft, extra=""):
    return f"""// A battleship of our own for Conquest's warships (owner, 2026-10-27: "build the big battle ship with new hull").
// GENERATED by scripts/default-content/generate_battleship.py -- edit the generator, not this file.
// The model is that code (hull lines and primitives, procedural paint): no other game's content. 168 m, 24 m beam,
// four triple turrets; floated by Ship.cpp's big-ship model at a {draft:.2f} m draft. Sinks as BigShip does.
class CfgPatches
{{
	class {PREFIX}
	{{
		units[] = {{"{CLASS}", "{CLASS}_US", "{CLASS}_SU"{"".join(', "' + u + '"' for u in extra_units(extra))}}};
		weapons[] = {{}};
		requiredVersion = 0;
		requiredAddons[] = {{}};
	}};
}};
class WeaponFireGun;
class WeaponCloudsGun;
class CfgVehicles
{{
	class BigShip;
	class {CLASS}: BigShip
	{{
		scope = 2;
		vehicleClass = "Ship";
		displayName = "Battleship";
		model = "\\{PREFIX}\\{Path(MODEL).stem}";
		armor = 1000;
		cost = 10000000;
		maxSpeed = 50; // km/h at the helm (Ship::SteerBigShip): 27 knots
		fuelCapacity = 5000; // (BigShip has none: its engine stopped as soon as it started)
		// her hull's half length and half beam, for Conquest's deep-water checks (ConquestRefereeNaval.inc)
		opHalfLength = {HALF_LENGTH:g};
		opHalfBeam = {BEAM / 2:g};
		// a player can take the helm (owner, 2026-10-28: "make that the gunship can be controlled by the player"):
		// the helmsman stands on the open bridge (the 1100 LOD) and is not drawn; the third-person view follows the
		// ship. He and up to twelve others board from the main deck abreast the bridge or the helipad (memory "pos
		// driver" / "pos cargo") -- a swimmer from alongside -- and step out onto the deck, which carries them
		// (Ship::CarryRiders)
		hasDriver = 1;
		hasGunner = 0;
		hasCommander = 0;
		driverIsCommander = 1;
		driverAction = "ManActShipDriver";
		transportSoldier = 12;
		cargoAction[] = {{"ManActShipCargo"}};
		getInRadius = 12;
		hideProxyInCombat = 1;
		extCameraPosition[] = {{0, 30, -120}}; // the third-person view: behind and above the bridge, the whole ship in it
		// the flag at the aft masthead (a flag proxy) is the side's: the _US / _SU classes are the two sides' ships, this
		// one the Resistance's
		side = 2;
		// the three main turrets as a battery a script trains and fires (ShipBattery.cpp): each may train this far
		// either side of its rest (the superstructure is in the way beyond), and fires with this report
		batteryArc = 150;
		// a turret's next salvo after this many seconds: the 16-inch Mark 7's two rounds a minute (owner, 2026-10-31:
		// "a realistic cool down for reloading")
		batteryReload = 30;
		batterySound[] = {{"Weapons\\gun120", 31.6, 0.55}};
		// a big gun's blast: a tank's flash and smoke (Ship's GunFire / GunClouds) made the size of a battleship's
		class GunFire: WeaponFireGun
		{{
			cloudletSize = 4;
			size = 10;
			sourceSize = 2;
			cloudletDuration = 0.6;
		}};
		class GunClouds: WeaponCloudsGun
		{{
			cloudletSize = 5;
			size = 12;
			sourceSize = 3;
			cloudletDuration = 4;
			cloudletGrowUp = 2.5;
			cloudletFadeOut = 4;
			interval = 0.03;
			cloudletColor[] = {{0.75, 0.72, 0.68, 0}};
		}};
	}};
	class {CLASS}_US: {CLASS}
	{{
		displayName = "Battleship (US)";
		side = 1;
	}};
	class {CLASS}_SU: {CLASS}
	{{
		displayName = "Battleship (Soviet)";
		side = 0;
	}};
{extra}}};
"""


def extra_units(extra):
    """The class names of the other warships' classes spliced in."""
    return re.findall(r"^\tclass (\w+):", extra, re.M)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--preview", type=Path, help="also write the finest visual LOD as OBJ + textures here")
    parser.add_argument("--extra", type=Path, help="a folder of more warships' classes (generate_sketchfab_ship.py)")
    args = parser.parse_args()
    args.out.mkdir(parents=True, exist_ok=True)
    data, draft, counts, nboxes, centre, lod0 = build()
    (args.out / MODEL).write_bytes(data)
    for name, make in TEXTURES.items():
        save(make(), args.out / f"{name}.png")
    (args.out / "textures.json").write_text(json.dumps({"DXT1": list(TEXTURES), "DXT5": []}, indent=1))
    extra = "".join(p.read_text() for p in sorted(args.extra.glob("*.classes"))) if args.extra else ""
    (args.out / "config.cpp").write_text(config(draft, extra), newline="\n")
    if args.preview:
        args.preview.mkdir(parents=True, exist_ok=True)
        write_obj(lod0, args.preview / "battleship.obj")
        for name in TEXTURES:
            (args.preview / f"{name}.png").write_bytes((args.out / f"{name}.png").read_bytes())
    print(f"{MODEL}: visual LOD faces {counts}, {nboxes} collision boxes, draft {draft:.2f} m, "
          f"waterline at model y {-centre[1]:.2f}")


if __name__ == "__main__":
    main()
