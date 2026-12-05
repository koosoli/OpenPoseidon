"""FLOOR-3D: small 3D pieces for the forest floor near the camera (owner, 2026-11-06: "the forest floor should look
3D", after Quixel's scanned "Forest Terrain" patch -- used as a picture only, nothing of it is in here).

build_forest_ground.py imports this and writes every piece as an MLOD into @OP_ForestGround, with
`floor_clutter.json`, which the WGPU renderer reads for its near-camera ring (TerrainWgpuFloorClutter.cpp,
WGR_FLOOR_CLUTTER=1). Every shape is generated here from a seed; the textures are CC0 photographs already committed
for other pieces (Poly Haven's Rock Moss Set 01/02 and the bark of generate_undergrowth's saplings, the GROUND-PBR
forest litter) and one generated here (moss: value noise, ours).

* pebbles: clusters of 3-6 stones, each one of Poly Haven's scanned mossy rocks (its middle and far levels) shrunk
  to 7-33 cm and half sunk, so the cluster reads as stones pushing through the litter;
* twigs: a bundle of 3-8 bent, tapering sticks (1.6-4 cm thick, 30-90 cm long) crossing on the ground, bark-textured;
* moss: a lumpy cushion of moss, 15-45 cm across and a few centimetres high, its rim tucked under the ground;
* mound: a low hump of litter and soil, 0.5-1.2 m across and 3-8 cm high, textured with the forest floor's own
  photograph at its own 1.5 m repeat so it reads as the ground rising, not as an object on it.

Frame and winding as generate_undergrowth.py (x right, y up, z forward; faces wound outward, normals INWARD, as
PoseidonFormats reads a model). Two visual levels each: the near one a few hundred triangles (at most ~1.6k for a
pebble cluster), the far one a fifth of that; the ring ends at 12-22 m, so nothing is drawn far.
"""

import math

import numpy as np

import generate_undergrowth as ug

NEAR_RES, FAR_RES = 0.5, 1.6


def _vnoise(x, y, seed):
    """Smooth 2D value noise, 0..1 (numpy arrays)."""
    xi, yi = np.floor(x).astype(np.int64), np.floor(y).astype(np.int64)
    fx, fy = x - xi, y - yi
    ux, uy = fx * fx * (3 - 2 * fx), fy * fy * (3 - 2 * fy)

    def h(a, b):
        v = (xi + a) * 374761393 + (yi + b) * 668265263 + seed * 2147483647
        v = (v ^ (v >> 13)) * 1274126177
        return ((v ^ (v >> 16)) & 0xFFFF) / 65535.0

    a = h(0, 0) + (h(1, 0) - h(0, 0)) * ux
    b = h(0, 1) + (h(1, 1) - h(0, 1)) * ux
    return a + (b - a) * uy


def _fbm(x, y, seed, octaves=5, period=None):
    """Tileable fractal noise over [0, period) when `period` is given (wrapped lattice)."""
    out, amp, norm, f = 0.0, 1.0, 0.0, 1.0
    for o in range(octaves):
        if period is not None:
            p = period * f
            n = _tile_noise(x * f, y * f, seed + o, int(round(p)))
        else:
            n = _vnoise(x * f, y * f, seed + o)
        out = out + n * amp
        norm += amp
        amp *= 0.5
        f *= 2.0
    return out / norm


def _tile_noise(x, y, seed, period):
    xi, yi = np.floor(x).astype(np.int64), np.floor(y).astype(np.int64)
    fx, fy = x - xi, y - yi
    ux, uy = fx * fx * (3 - 2 * fx), fy * fy * (3 - 2 * fy)

    def h(a, b):
        v = ((xi + a) % period) * 374761393 + ((yi + b) % period) * 668265263 + seed * 2147483647
        v = (v ^ (v >> 13)) * 1274126177
        return ((v ^ (v >> 16)) & 0xFFFF) / 65535.0

    a = h(0, 0) + (h(1, 0) - h(0, 0)) * ux
    b = h(0, 1) + (h(1, 1) - h(0, 1)) * ux
    return a + (b - a) * uy


def moss_texture(size=512, seed=7):
    """A tileable moss photograph stand-in: sRGB colour (H x W x 3, uint8) and an OpenGL normal map (same), from
    fractal value noise -- cushions of fine fronds, olive to yellow-green with darker hollows and a few dry tips."""
    y, x = np.mgrid[0:size, 0:size].astype(np.float64) / size
    cushion = _fbm(x * 8, y * 8, seed, 4, period=8)
    fuzz = _fbm(x * 96, y * 96, seed + 11, 3, period=96)
    tips = _fbm(x * 40, y * 40, seed + 23, 2, period=40)
    h = 0.6 * cushion + 0.4 * fuzz
    dark = np.array([0.10, 0.13, 0.04])
    mid = np.array([0.30, 0.38, 0.10])
    light = np.array([0.52, 0.56, 0.20])
    dry = np.array([0.50, 0.42, 0.22])
    t = np.clip((h - 0.3) / 0.45, 0, 1)[..., None]
    c = np.where(t < 0.5, dark + (mid - dark) * (t * 2), mid + (light - mid) * (t * 2 - 1))
    c = c + (dry - c) * (np.clip((tips - 0.68) / 0.12, 0, 1) * 0.6)[..., None]
    srgb = np.clip(c ** (1 / 2.2) * 255 + 0.5, 0, 255).astype(np.uint8)
    # normal from the height (tileable central differences), OpenGL y up
    k = 6.0
    dx = (np.roll(h, -1, 1) - np.roll(h, 1, 1)) * k
    dy = (np.roll(h, -1, 0) - np.roll(h, 1, 0)) * k
    n = np.dstack([-dx, dy, np.ones_like(h)])
    n /= np.linalg.norm(n, axis=2, keepdims=True)
    nrm = np.clip((n * 0.5 + 0.5) * 255 + 0.5, 0, 255).astype(np.uint8)
    return srgb, nrm


def _grid_mound(mesh, rx, rz, height, rim_sink, cols, rows, texture, rng, lump, uv_scale, uv_off):
    """A lumpy dome over an ellipse rx x rz: polar grid, the rim `rim_sink` below 0 (tucked into the ground), planar
    UV (x, z) / uv_scale + uv_off."""
    phase = rng.uniform(0, 100, 4)
    grid = []
    for j in range(rows + 1):
        r = j / rows
        row = []
        for i in range(cols):
            a = 2 * math.pi * i / cols
            edge = 1.0 + 0.18 * math.sin(3 * a + phase[0]) + 0.1 * math.sin(5 * a + phase[1])
            x, z = math.cos(a) * rx * r * edge, math.sin(a) * rz * r * edge
            dome = (1 - r * r) ** 0.8
            bump = 1 + lump * (math.sin(x * 23 + phase[2]) * math.sin(z * 19 + phase[3]))
            y = height * dome * bump - rim_sink * r ** 4
            # outward normal of the dome (approximate: the gradient of the profile)
            g = 1.6 * height * r / max(rx, rz)
            n = (math.cos(a) * g, 1.0, math.sin(a) * g)
            row.append(mesh.vert((x, y, z), n, (x / uv_scale + uv_off[0], z / uv_scale + uv_off[1])))
        grid.append(row)
    centre = mesh.vert((0.0, height * (1 + lump * 0.3), 0.0), (0.0, 1.0, 0.0),
                       (uv_off[0], uv_off[1]))
    for i in range(cols):
        a, b = grid[1][i], grid[1][(i + 1) % cols]
        mesh.tri(centre, b, a, texture)
    for j in range(1, rows):
        for i in range(cols):
            a, b = grid[j][i], grid[j][(i + 1) % cols]
            c, d = grid[j + 1][i], grid[j + 1][(i + 1) % cols]
            mesh.tri(a, b, d, texture)
            mesh.tri(a, d, c, texture)


def _fix_winding(level):
    """Every face wound outward (against its stored inward normals), as PoseidonFormats reads a model."""
    pos, nrm, faces = level["pos"], level["nrm"], level["faces"]
    for k, (a, b, c) in enumerate(faces):
        f = np.cross(pos[b] - pos[a], pos[c] - pos[a])
        if np.dot(f, -(nrm[a] + nrm[b] + nrm[c])) < 0:
            faces[k] = (a, c, b)
    return level


def mound(seed, texture, uv_metres):
    rng = np.random.default_rng(seed)
    rx, rz = rng.uniform(0.25, 0.6), rng.uniform(0.25, 0.6)
    h = rng.uniform(0.03, 0.08)
    off = rng.uniform(0, 1, 2)
    levels = []
    for res, cols, rows in ((NEAR_RES, 18, 5), (FAR_RES, 8, 2)):
        m = ug.Mesh()
        _grid_mound(m, rx, rz, h, 0.03, cols, rows, texture, rng, 0.25, uv_metres, off)
        levels.append(_fix_winding(m.level(res, [("lodnoshadow", "1")])))
    return levels


def moss(seed, texture):
    rng = np.random.default_rng(seed)
    rx, rz = rng.uniform(0.08, 0.22), rng.uniform(0.08, 0.22)
    h = rng.uniform(0.035, 0.1)
    off = rng.uniform(0, 1, 2)
    levels = []
    for res, cols, rows in ((NEAR_RES, 16, 5), (FAR_RES, 8, 2)):
        m = ug.Mesh()
        _grid_mound(m, rx, rz, h, 0.02, cols, rows, texture, rng, 0.35, 0.35, off)
        # a second, smaller cushion beside the first (moss grows in clumps)
        if rng.uniform() < 0.7:
            m2 = ug.Mesh()
            _grid_mound(m2, rx * 0.6, rz * 0.6, h * 0.7, 0.02, cols, rows, texture, rng, 0.35, 0.35, off + 0.3)
            shift = np.array([rx * 0.9, 0.0, rz * 0.5]) * rng.choice([-1, 1], 3)
            base = len(m.pos)
            m.pos += [p + shift for p in m2.pos]
            m.nrm += m2.nrm
            m.uv += m2.uv
            m.faces += [(a + base, b + base, c + base) for a, b, c in m2.faces]
            m.fmat += m2.fmat
        levels.append(_fix_winding(m.level(res)))
    return levels


def _stick(mesh, start, direction, length, r0, sides, segs, texture, rng, v_off):
    """One bent, tapering stick lying from `start` along `direction` (xz), arched a little off the ground."""
    d = np.array([direction[0], 0.0, direction[1]])
    d /= np.linalg.norm(d)
    side = np.array([-d[2], 0.0, d[0]])
    bend = rng.uniform(-0.15, 0.15) * length
    lift = rng.uniform(0.0, 0.03)
    rings = []
    for s in range(segs + 1):
        t = s / segs
        c = np.asarray(start) + d * length * t + side * bend * math.sin(math.pi * t)
        r = r0 * (1.0 - 0.55 * t)
        c = c + np.array([0.0, r + lift * math.sin(math.pi * t), 0.0])
        tang = d + side * bend * math.pi * math.cos(math.pi * t) / length
        tang /= np.linalg.norm(tang)
        up = np.array([0.0, 1.0, 0.0])
        b = np.cross(tang, up)
        b /= np.linalg.norm(b)
        u = np.cross(b, tang)
        ring = []
        for k in range(sides):
            a = 2 * math.pi * k / sides
            n = math.cos(a) * u + math.sin(a) * b
            ring.append(mesh.vert(c + n * r, n, (k / sides, v_off + t * length / 0.25)))
        # the seam: the first vertex again at u = 1
        n = u
        ring.append(mesh.vert(c + n * r, n, (1.0, v_off + t * length / 0.25)))
        rings.append(ring)
    for s in range(segs):
        for k in range(sides):
            a, b = rings[s][k], rings[s][k + 1]
            c, e = rings[s + 1][k], rings[s + 1][k + 1]
            mesh.tri(a, c, e, texture)
            mesh.tri(a, e, b, texture)


def twigs(seed, texture):
    rng = np.random.default_rng(seed)
    n = int(rng.integers(3, 9))
    sticks = []
    for _ in range(n):
        a = rng.uniform(0, 2 * math.pi)
        length = rng.uniform(0.3, 0.9)
        r0 = rng.uniform(0.008, 0.02)
        start = (rng.uniform(-0.15, 0.15), 0.0, rng.uniform(-0.15, 0.15))
        sticks.append((start, (math.cos(a), math.sin(a)), length, r0, rng.uniform(0, 1)))
    levels = []
    for res, sides, segs in ((NEAR_RES, 5, 6), (FAR_RES, 3, 2)):
        m = ug.Mesh()
        for st in sticks:
            # (the same bend on both levels)
            _stick(m, st[0], st[1], st[2], st[3], sides, segs, texture, np.random.default_rng(int(st[4] * 1e6)), st[4])
        levels.append(_fix_winding(m.level(res)))
    return levels


def pebbles(seed, rocks, texture):
    """3-6 scanned rocks (`rocks`: (pos1, nrm1, uv1, pos2, nrm2, uv2) of each, in PoseidonFormats' frame, centred,
    base at 0) shrunk to 7-33 cm and half sunk, merged into one cluster."""
    rng = np.random.default_rng(seed)
    n = int(rng.integers(3, 7))
    picks = [rocks[int(rng.integers(len(rocks)))] for _ in range(n)]
    places = []
    for k in range(n):
        size = rng.uniform(0.07, 0.22) * (1.5 if k == 0 else 1.0)
        a = rng.uniform(0, 2 * math.pi)
        r = 0.0 if k == 0 else rng.uniform(0.06, 0.3)
        places.append((size, rng.uniform(0, 2 * math.pi), (math.cos(a) * r, math.sin(a) * r), rng.uniform(0.3, 0.55)))
    levels = []
    for li, res in ((0, NEAR_RES), (1, FAR_RES)):
        pos, nrm, uv = [], [], []
        for rock, (size, yaw, (x, z), sink) in zip(picks, places):
            p, nm, t = rock[li * 3], rock[li * 3 + 1], rock[li * 3 + 2]
            ext = (p.max(0) - p.min(0)).max()
            k = size / max(ext, 1e-6)
            c, s = math.cos(yaw), math.sin(yaw)
            rot = np.array([[c, 0, -s], [0, 1, 0], [s, 0, c]])
            q = (p * k) @ rot.T
            q[:, 1] -= sink * q[:, 1].max()
            q[:, 0] += x
            q[:, 2] += z
            pos.append(q)
            nrm.append(nm @ rot.T)
            uv.append(t)
        pos, nrm, uv = np.concatenate(pos), np.concatenate(nrm), np.concatenate(uv)
        m = len(pos)
        levels.append(dict(res=res, pos=pos, nrm=nrm, uv=uv, vflags=np.zeros(m, np.uint32),
                           faces=np.arange(m, dtype=np.int64).reshape(-1, 3), fmat=np.zeros(m // 3, np.int64),
                           fflags=np.zeros(m // 3, np.uint32), textures=[texture], sels={},
                           props=[]))
    return levels


def tris(levels):
    return [len(l["faces"]) for l in levels]
