"""Branching trees with individual leaves for OFP's deciduous str* models (owner, 2026-10-31: "replace
trees entirely with better ones so we would have individual leaves", after RustBakedVoxelLighting's
procedural woodland). Build-time only; writes MLOD P3D models and appends them to the hedge redirect
manifest the engine already reads (ModelCache ModelRedirect, op_ground_materials\\models.json).

The stock trees are 40-80 faces: a trunk and a few large crossed photo cards. Here each is grown with
the growth structure of SamG-Coder's BakedVoxelLighting (src/plant-growth.js, MIT; see grow_ref):

* a wandering trunk, scaffold limbs that fork twice along their length, collars where a bough leaves
  its parent, the limbs reaching the stock model's crown envelope (the same size and outline: wide
  low, narrowing upward);
* every leaf spray hangs from a point on a twig, along it -- our own Blender-rendered leaf-and-twig
  cards per species (blender_leaf_cards.py), folded along the midrib, normals blended with the crown;
  the lower and inner sprays take darker atlas rows (TONE_GAINS);
* the reference's oak and birch bark (content/default-packs/visual/tree-bark, MIT);
* BRANCH-WIND: each limb its own swing phase in the second UV set (frame.wgsl branch_sway_at);
* VARIANTS geometry variants per species; the engine picks one per placement from its position
  (ModelCache::VariantFor). The entries are opt-in ("optin": "OP_TREES").

Non-visual LODs keep the stock behaviour class without copying stock geometry: a convex box in the
stock geometry LOD's measured extent with `map=tree` and `dammage=tree` (so the renderer sways it as
a tree and it still falls when destroyed), a fire-geometry box around the trunk, and a view-geometry
box over the crown (AI cannot see through a crown, as before). Extents measured from DTA\\Data3D.pbo
with PoseidonTools (2026-10-31).
"""

import argparse
import hashlib
import json
import math
import sys
from pathlib import Path

import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parent))
from generate_hedges import box, lod_bytes  # noqa: E402  (same MLOD writer as the hedges)

# stock bounding-box half extent (mm) and boundingCenter (bc: the ODOL's offset from the original origin),
# visual LOD 0 and geometry LOD extents (centred model space), LOD 0 resolution, the leaf card (CARDS),
# the share of the height that is bare trunk, the crown's shape (PROFILES) and the bark (BARKS)
TREES = {
    "str buk": dict(mm=(7.78, 8.16, 7.14), bc=(0.448, 8.054, 0.27), visual=((-7.28, -8.13, -7.14), (6.89, 7.35, 7.14)), geometry=((-4.18, -5.54, -4.23), (3.73, 5.9, 4.03)),
                    res=1.8, leaf=1, crown=0.13, shape="ovoid"),
    "str habr": dict(mm=(7.56, 6.62, 7.56), bc=(-0.098, 6.325, -0.071), visual=((-6.41, -6.4, -7.56), (7.56, 6.62, 6.8)), geometry=((-0.27, -6.62, -0.67), (0.49, -0.92, 0.41)),
                     res=1.5, leaf=1, crown=0.14, shape="round"),
    "str briza": dict(mm=(4.13, 5.06, 4.13), bc=(0.514, 4.953, -0.434), visual=((-4.13, -5.05, -3.14), (3.49, 5.06, 4.13)), geometry=((-0.85, -4.95, 0.1), (0.04, 0.62, 0.81)),
                      res=0.5, leaf=2, crown=0.22, shape="narrow", bark="birch"),
    "str osika": dict(mm=(3.9, 4.5, 3.39), bc=(-0.48, 4.263, 0.016), visual=((-2.96, -4.49, -3.39), (3.9, 4.5, 3.35)), geometry=((0.24, -4.5, -0.35), (0.84, -0.86, 0.19)),
                      res=1.5, leaf=2, crown=0.24, shape="narrow", bark="birch"),
    "str dub": dict(mm=(7.72, 5.88, 7.4), bc=(0.129, 5.862, -0.303), visual=((-6.1, -5.88, -6.31), (6.51, 5.88, 6.31)), geometry=((-0.78, -5.86, -0.26), (0.52, -0.54, 1.04)),
                    res=1.0, leaf=0, crown=0.14, shape="round"),
    "str javor": dict(mm=(6.94, 4.15, 6.94), bc=(-0.126, 3.803, 0.016), visual=((-6.37, -4.14, -6.47), (6.88, 4.15, 6.77)), geometry=((-0.26, -4.15, -0.63), (0.63, -1.52, 0.51)),
                      res=2.0, leaf=3, crown=0.13, shape="round"),
    "str kastan": dict(mm=(8.57, 11.21, 8.48), bc=(0.036, 10.566, 0.11), visual=((-8.5, -11.0, -8.48), (8.57, 10.89, 8.48)), geometry=((-0.54, -11.21, -0.67), (0.67, -6.98, 0.5)),
                       res=2.0, leaf=1, crown=0.13, shape="ovoid"),
    "str dub jiny": dict(mm=(11.03, 9.28, 10.43), bc=(0.706, 8.634, 1.213), visual=((-9.95, -9.06, -10.43), (11.03, 9.28, 10.43)), geometry=((-1.76, -9.28, -2.39), (0.51, -5.05, -0.06)),
                         res=1.0, leaf=0, crown=0.14, shape="round"),
    "str lipa": dict(mm=(9.5, 9.56, 9.0), bc=(-0.249, 9.264, 0.119), visual=((-9.5, -9.55, -9.0), (8.26, 9.56, 9.0)), geometry=((-0.36, -9.56, -0.8), (1.05, -5.19, 0.5)),
                     res=2.0, leaf=1, crown=0.13, shape="ovoid"),
}
# LODs: (resolution multiplier of LOD 0's, share of sprays kept and their scale, branch order kept,
# trunk sides, every n-th ring of a branch kept, how many of the thickest limbs keep their wood)
# Cost, measured 2026-11-01 (same exe, Everon str buk, 4 runs each): +5.7 ms GPU over stock with
# [16k, 7k, 2.6k, 2k] triangles -- most of it the many DISTANT trees, whose last LOD had 2k triangles
# where a stock tree has ~80, and the wood (9.8k of LOD 0's 18k). So the wood thins fastest: limbs
# lose sides and rings at every step, the far LODs keep only the thickest limbs, and a last LOD of
# ~170 triangles (trunk and a few dozen large sprays) carries the distance.
# The coarse LODs carry the crown's OUTLINE: the renderer's LOD governor drops to them whenever a frame is
# slow (memory: lod-detail-is-framerate-governed), so they keep a share of the sprays, larger.
LODS = [(1.0, 1.0, 1.0, 3, 7, 1, 99), (2.0, 0.40, 1.4, 2, 5, 2, 99), (4.0, 0.18, 1.95, 1, 4, 2, 14),
        (8.0, 0.07, 2.8, 1, 4, 3, 8), (16.0, 0.035, 3.6, 0, 3, 4, 0)]
RES_GEOMETRY = 1e13
RES_VIEW = 6e15
RES_FIRE = 7e15
LEAF_CROP = []  # (u from, u to, v from) per card, measured from the rendered cards' coverage in main()
# The cards (blender_leaf_cards.py, our own Blender renders): 0 oak, 1 beech, 2 birch, 3 maple; the
# `leaf=` of every TREES entry picks its card, so a beech wears beech leaves and a maple maple leaves.
CARDS = ("oak", "beech", "birch", "maple")
CARD_GAIN = 0.62
CARD_SATURATION = 0.78
# leaf-to-leaf value contrast around each card's mean (owner, 2026-11-01: "the leaves could be more contrasty"):
# the light, sun-facing leaves lighter and the old, shaded ones darker, at the same average tone
CARD_CONTRAST = 1.6
LEAF_TEXTURE = "tree_leaves.paa"  # one column per card, one row per TONE_GAINS entry
# The atlas's brightness rows, top (sunlit outer crown) to bottom: a spray takes a darker row the lower
# and the deeper in the crown it hangs (owner, 2026-11-01: "the crown should go darker the further down
# the tree, like a real tree") -- the lower and inner leaves see less sky and are older and darker.
TONE_GAINS = (1.0, 0.82, 0.66, 0.52)
BARK_TEXTURE = "tree_bark.paa"
# geometry variants per species, each grown from its own seed; a placement's position picks one in the
# engine (owner, 2026-11-01: "slight variation so no tree is the same as another")
VARIANTS = 3
# bark per kind -> the reference's source image (bark.png is its oak bark); a TREES entry picks one with bark=
BARKS = {"oak": "bark", "birch": "bark-birch"}


def crown_body(spec):
    (x0, y0, z0), (x1, y1, z1) = spec["visual"]
    (gx0, _, gz0), (gx1, _, gz1) = spec["geometry"]
    h = y1 - y0
    # the trunk stands where the stock collision says it does (a narrow geometry LOD is the trunk)
    if gx1 - gx0 < 3.0 and gz1 - gz0 < 3.0:
        tx, tz = (gx0 + gx1) / 2, (gz0 + gz1) / 2
    else:
        tx, tz = 0.0, 0.0
    base = y0 + h * spec["crown"]
    # the stock crowns fill their whole box (owner: "the trees do not look as mighty any more, I want
    # the same trees, only better"), so the envelope is the stock extent itself
    top = y1 - 0.02 * h
    rx, rz = (x1 - x0) / 2 * 0.98, (z1 - z0) / 2 * 0.98
    cx, cz = (x0 + x1) / 2, (z0 + z1) / 2
    rng = np.random.default_rng(int(abs(x0 * 1000 + z1 * 77 + y1 * 13)))
    lobes = []
    for _ in range(13):
        v = rng.normal(0, 1, 3)
        v[1] = v[1] * 0.6  # mostly sideways: bough masses at every height
        lobes.append((v / np.linalg.norm(v), rng.uniform(0.15, 0.38)))
    return dict(lobes=lobes, cx=cx, cz=cz, cy=(base + top) / 2, rx=rx, rz=rz, ry=(top - base) / 2, y0=y0, top=top, base=base,
                tx=tx, tz=tz, h=h, shape=spec["shape"], box=spec["visual"])


# Crown outline per shape: (height of the widest point as a share of the crown, how sharply the top
# narrows, horizontal scale). OFP's crowns are egg-shaped and come to a point (owner, 2026-10-31: "the
# crowns are too round now, I want the original shape"), not balls.
# widest low and narrowing upward, as the stock crowns (owner, 2026-11-01: "thick at the bottom, smaller at the top")
PROFILES = {"ovoid": (0.22, 0.9, 1.0), "round": (0.28, 0.75, 1.0), "narrow": (0.3, 0.95, 0.9)}


def envelope(b, p):
    """Normalised crown radius of p (1 = on the skin): its horizontal distance from the trunk axis against
    the crown's width at that height -- widest low, narrowing to a point at the top -- with a dozen lobes
    (b["lobes"]) pushing out the uneven bough masses of the stock silhouettes."""
    peak, sharp, scale = PROFILES[b["shape"]]
    t = (p[..., 1] - b["base"]) / max(b["top"] - b["base"], 1e-3)
    tc = np.clip(t, 1e-4, 1.0)
    k = math.log(0.5) / math.log(peak)
    width = np.sin(math.pi * tc ** k) ** sharp * scale
    width = np.where((t < 0) | (t > 1), 1e-3, np.maximum(width, 0.04))
    x = (p[..., 0] - b["cx"]) / b["rx"]
    z = (p[..., 2] - b["cz"]) / b["rz"]
    rr = np.sqrt(x * x + z * z)
    r = rr / width
    d = np.stack([x, (t - peak) * 1.5, z], -1)
    d = d / np.maximum(np.linalg.norm(d, axis=-1, keepdims=True), 1e-6)
    bulge = np.ones_like(rr)
    for direction, amp in b.get("lobes", ()):
        bulge = bulge + amp * np.maximum(d @ direction, 0.0) ** 10
    # 1.25: the base outline sits inside the stock box so the lobes, not the box clip, make the outline
    return r * 1.25 / bulge


# ---------------------------------------------------------------------------------------------------------
# REFERENCE GROWTH (owner, 2026-11-01: "the leaves do not hang on the branches, the whole tree is far too
# flat -- why don't you do it like the reference?"). A port of growStructure() from SamG-Coder's
# BakedVoxelLighting (src/plant-growth.js, MIT, (c) 2026 SamG-Coder; the procedural source of the
# RustBakedVoxelLighting woodland): scaffold limbs off the trunk that fork twice along their length
# (forks start ALONG the parent, not at one terminal junction), and every leaf spray is hung from a
# point on a twig, its long axis along that twig and its plane turned at random about it -- so the
# foliage IS the branch structure, with real gaps between the boughs, instead of a shell of cards on an
# envelope. Kept from ours: the stock crown extents (limbs reach the stock envelope), our Blender
# cards, BRANCH-WIND (each scaffold limb its own phase, weight rising along it) and the MLOD writer.
# The spray cards are shallow bowls (foliage.rs bowl_cards: centre raised 12 % of the short side).
REF_PROFILES = {
    # height (m, scales the spray size), lift, tip, spray (m), limbs, fork, wander, limb rise (base, per
    # crown fraction) -- the reference's oak / beech / birch profiles; limbs raised for the larger OFP crowns
    "round": dict(height=11.4, lift=0.10, tip=0.14, spray=1.2, limbs=16, fork=0.95, wander=0.20, rise=(0.0, 0.7)),
    "ovoid": dict(height=13.3, lift=0.14, tip=0.08, spray=1.15, limbs=17, fork=0.72, wander=0.11, rise=(0.0, 0.6)),
    "narrow": dict(height=14.2, lift=0.13, tip=-0.36, spray=1.08, limbs=17, fork=0.56, wander=0.09, rise=(0.15, 0.7)),
}
BOWL = 0.12
SPRAY_SCALE = 1.45
LIMB_SCALE = 1.5


def _sample(line, radii, t):
    """Point, direction and radius at fraction t along a polyline (plant-growth.js sample)."""
    u = min(0.99999, max(0.0, t)) * (len(line) - 1)
    i = int(u)
    f = u - i
    d = line[i + 1] - line[i]
    d = d / max(np.linalg.norm(d), 1e-6)
    return line[i] + (line[i + 1] - line[i]) * f, d, radii[i] + (radii[i + 1] - radii[i]) * f


def grow_ref(spec, seed):
    """Skeleton and sprays: branches [(order, points, radii, phase, weights)], sprays [dict]."""
    rng = np.random.default_rng(seed)
    b = crown_body(spec)
    prof = REF_PROFILES[b["shape"]]
    h = b["h"]
    branches, sprays = [], []
    up = np.array([0.0, 1.0, 0.0])
    crown_centre = np.array([b["cx"], b["base"] + PROFILES[b["shape"]][0] * (b["top"] - b["base"]), b["cz"]])

    def path(points, radius, order, phase, w0, w1, parent=None):
        end = min(max(0.0018, radius * 0.07), radius * 0.3)
        n = len(points)
        radii = [end + (radius - end) * (1 - i / (n - 1)) ** 1.25 for i in range(n)]
        if parent is not None:
            points, radii = collar(points, radii, parent, 4 if order == 1 else 2)
            n = len(points)
        weights = [w0 + (w1 - w0) * (i / (n - 1)) ** 1.2 for i in range(n)]
        branches.append((order, points, radii, phase, weights))
        return points, radii, weights

    def collar(points, radii, parent, rings):
        """The branch collar (growth.js skinPath): the first stretch of a branch is replaced by a curve that
        leaves the parent ALONG the parent and turns out into the branch, swelling 45 % at its middle -- the
        wood flowing from stem into bough instead of a cylinder stuck through a cylinder (owner, 2026-11-01:
        "where the trunk meets the branches looks odd")."""
        pp, pd, pr = parent
        dist = [0.0]
        for i in range(1, len(points)):
            dist.append(dist[-1] + float(np.linalg.norm(points[i] - points[i - 1])))

        def at(sv):
            i = 0
            while i < len(points) - 2 and dist[i + 1] < sv:
                i += 1
            t = min(max((sv - dist[i]) / max(dist[i + 1] - dist[i], 1e-6), 0.0), 1.0)
            return points[i] + (points[i + 1] - points[i]) * t, radii[i] + (radii[i + 1] - radii[i]) * t

        span = min(dist[-1] * 0.24, pr * 2.2 + radii[0] * 3.5)
        ep, er = at(span)
        direction = ep - pp
        direction /= max(np.linalg.norm(direction), 1e-6)
        c0 = pp - pd * min(pr * 0.9, span * 0.45)
        c1 = pp + pd * span * 0.22
        c2 = ep - direction * span * 0.4
        out_p, out_r = [], []
        for i in range(rings + 1):
            t = i / rings
            q = (1 - t) ** 3 * c0 + 3 * (1 - t) ** 2 * t * c1 + 3 * (1 - t) * t * t * c2 + t ** 3 * ep
            out_p.append(q)
            out_r.append((radii[0] + (er - radii[0]) * t) * (1 + 0.45 * math.sin(math.pi * t)))
        for i in range(1, len(points)):
            if dist[i] > span:
                out_p.append(points[i])
                out_r.append(radii[i])
        return out_p, out_r

    def spray(at, direction, size, phase, weight, spread=1.0):
        d = direction / max(np.linalg.norm(direction), 1e-6)
        normal = at + d * size * 0.46 - crown_centre
        normal[1] = normal[1] * 0.35 + 0.85
        sprays.append(dict(at=at, d=d, size=size, spread=spread, roll=(rng.uniform() - 0.5) * math.pi * 1.65,
                           n=normal / max(np.linalg.norm(normal), 1e-6), wind=(phase, weight),
                           keep=rng.uniform(), tone=rng.uniform(), flip=bool(rng.integers(2))))

    def limb(start, direction, length, radius, depth, phase, w0, lift, parent):
        d = direction / np.linalg.norm(direction)
        pts = [start - d * radius * 0.45]
        p = start.copy()
        steps = 6 if depth == 2 else 4 if depth == 1 else 3
        for i in range(1, steps + 1):
            bend = prof["tip"] * (0.4 + i / steps) if depth == 0 else lift
            d = d + np.array([(rng.uniform() - 0.5) * prof["wander"], bend, (rng.uniform() - 0.5) * prof["wander"]])
            d /= np.linalg.norm(d)
            step = length / steps
            # the stock crown is the limit: a bough about to leave the envelope takes a shorter step
            if envelope(b, p + d * step) > 1.0:
                step *= 0.4
            p = p + d * step
            pts.append(p.copy())
        w1 = w0 + (1.0 if depth == 2 else 0.45 if depth == 1 else 0.3)
        # collars on the limbs and their forks; a twig is too thin to show one and they are the most numerous
        line, radii, weights = path(pts, radius, 3 - depth, phase, w0, w1, parent if depth > 0 else None)
        if depth > 0:
            for k in range(3 if depth == 2 else 2):
                t = 0.3 + k * (0.23 if depth == 2 else 0.38) + (rng.uniform() - 0.5) * 0.035
                sp, sd, sr = _sample(line, radii, t)
                side = np.array([-sd[2], 0.0, sd[0]])
                side = side / max(np.linalg.norm(side), 1e-6) * (1 if k % 2 else -1)
                nd = sd * 0.6 + side * prof["fork"] + up * (0.1 if b["shape"] == "ovoid" else 0.24)
                wj = weights[min(int(t * (len(line) - 1)), len(line) - 1)]
                limb(sp, nd, length * (0.44 + rng.uniform() * 0.15), min(sr * 0.7, radius * 0.48), depth - 1,
                     (phase + rng.uniform(-0.12, 0.12)) % 1.0, wj, lift, (sp, sd, sr))
            tp, td, _ = _sample(line, radii, 0.87)
            spray(tp, td, size * (0.75 + rng.uniform() * 0.25), phase, weights[-1])
        else:
            for k in range(4):
                t = 0.18 + k * 0.24
                sp, sd, _ = _sample(line, radii, t)
                side = np.array([-sd[2], 0.0, sd[0]])
                side = side / max(np.linalg.norm(side), 1e-6) * (1 if k % 2 else -1)
                wk = weights[min(int(t * (len(line) - 1)), len(line) - 1)]
                spray(sp, sd * 0.55 + side * 0.65 + up * (-0.13 if b["shape"] == "ovoid" else 0.18),
                      size * (0.72 + rng.uniform() * 0.38), phase, wk)
                if k > 1:
                    spray(sp, sd + up * 0.22, size * (0.62 + rng.uniform() * 0.28), phase, wk, 0.85)

    # OFP crowns are dense and mighty: larger sprays and more limbs than the reference's open-grown trees
    size = prof["spray"] * h / prof["height"] * SPRAY_SCALE
    # trunk: a gently wandering leader from the ground into the crown
    phase0 = rng.uniform() * 6.28
    lean = rng.normal(0, 0.03, 2)
    trunk_h = b["top"] - b["y0"]
    trunk = []
    for i in range(13):
        t = i / 12
        trunk.append(np.array([b["tx"] + (math.sin(t * 3 + phase0) - math.sin(phase0)) * 0.22 + lean[0] * trunk_h * t * t,
                               b["y0"] - 0.22 + t * trunk_h * 0.92,
                               b["tz"] + (math.cos(t * 3.2 + phase0) - math.cos(phase0)) * 0.18 + lean[1] * trunk_h * t * t]))
    r0 = max(0.14, 0.026 * h)
    tline, tradii, _ = path(trunk, r0, 0, 0.0, 0.0, 0.0)
    crown_start = (b["base"] - b["y0"]) / trunk_h
    limbs = int(round(prof["limbs"] * LIMB_SCALE))
    for k in range(limbs):
        fraction = crown_start + (0.94 - crown_start) * (k / (limbs - 1)) + (rng.uniform() - 0.5) * 0.025
        sp, sd, sr = _sample(tline, tradii, fraction)
        angle = k * 2.399963 + rng.uniform() * 0.45
        lo, span = prof["rise"]
        direction = np.array([math.cos(angle), lo + fraction * span, math.sin(angle)])
        direction /= np.linalg.norm(direction)
        # the limb reaches for the stock crown's skin: the ray's length to the envelope, shortened so its
        # forks and sprays fill the last stretch (the crown keeps the stock size -- "the same trees")
        reach = 0.0
        while reach < 3 * h and envelope(b, sp + direction * (reach + 0.25)) < 1.0:
            reach += 0.25
        # low boughs stay level and spread wide, high ones climb: a crown thick below and narrow on top
        limb(sp, direction, max(reach * 0.9, 1.0), min(sr * 0.58, r0 * 0.52), 2, float(rng.uniform()), 0.0,
             prof["lift"] * (0.15 + 1.1 * fraction), (sp, sd, sr))
    tp, td, tr = _sample(tline, tradii, 0.92)
    limb(tp, td, h * 0.13, tr * 0.8, 1, float(rng.uniform()), 0.3, prof["lift"], (tp, td, tr))
    return b, branches, sprays


def spray_mesh(b, sprays, share, scale, leaf, texture, offset, uv1, segments):
    """The sprays as double-sided cards hung from their twig point (bowl-curved when segments > 1)."""
    pts, nrm, faces = [], [], []
    (bx0, by0, bz0), (bx1, by1, bz1) = b["box"]
    cu0, cu1, cv0 = LEAF_CROP[leaf]
    tw = 1.0 / len(CARDS)
    for k in sprays:
        if k["keep"] >= share:
            continue
        size = k["size"] * scale
        d = k["d"]
        # the card's across axis: perpendicular to the twig, turned about it by the spray's roll
        ref = np.array([0.0, 1.0, 0.0]) if abs(d[1]) < 0.95 else np.array([1.0, 0.0, 0.0])
        a0 = np.cross(d, ref)
        a0 /= np.linalg.norm(a0)
        a1 = np.cross(d, a0)
        across = a0 * math.cos(k["roll"]) + a1 * math.sin(k["roll"])
        face = np.cross(across, d)
        if face @ k["n"] < 0:
            face = -face
        # stem on the twig: the card starts just behind its attachment and runs out along the twig
        root = k["at"] - d * size * 0.04
        hw = size * k["spread"] * 0.5 * (cu1 - cu0)
        u0, u1 = (tw * cu1, tw * cu0) if k["flip"] else (tw * cu0, tw * cu1)
        u0, u1 = u0 + tw * leaf, u1 + tw * leaf
        # tone row (TONE_GAINS): darker low in the crown and deep inside it, with a little noise so the
        # rows do not band; v runs bottom-up while row 0 is the image's top
        rows = len(TONE_GAINS)
        t_h = (k["at"][1] - b["base"]) / max(b["top"] - b["base"], 1e-3)
        dark = 0.7 * (1.0 - min(max(t_h, 0.0), 1.0)) ** 1.3 + 0.3 * (1.0 - min(float(envelope(b, k["at"])), 1.0))
        row = int(min(max(round((dark + (k["tone"] - 0.5) * 0.35) * (rows - 1)), 0), rows - 1))
        v0 = (rows - 1 - row) / rows
        grid, gn, guv, gw = [], [], [], []
        for y in range(2):
            for x in range(segments + 1):
                s_, t_ = x / segments, float(y)
                a, bb = s_ * 2 - 1, t_ * 2 - 1
                # folded along the midrib (the fold carries the bowl's depth at half its triangles)
                lift = BOWL * 2 * hw * (1 - abs(a)) if segments > 1 else 0.0
                q = root + d * size * (cv0 + (1 - cv0) * t_) + across * hw * a + face * lift
                q = np.clip(q, (bx0 - 0.5, b["y0"], bz0 - 0.5), (bx1 + 0.5, by1 + 0.3, bz1 + 0.5))
                grid.append(q)
                # reference normals: a fan out of the card (the bowl), blended 45/55 with the crown normal
                fan = face * 0.7 + across * a * 0.35 + d * bb * 0.35
                fan /= np.linalg.norm(fan)
                nn = fan * 0.45 + k["n"] * 0.55
                gn.append(nn / np.linalg.norm(nn))
                guv.append((u0 + (u1 - u0) * s_, v0 + (cv0 + (1 - cv0) * t_) / rows))
                gw.append(wind_uv1(k["wind"][0], k["wind"][1] + 0.35 * t_))
        stride = segments + 1
        quads = [(x, x + 1, stride + x + 1, stride + x)
                 for x in range(segments)]
        for face_side in (0, 1):
            first = offset + len(pts)
            pts.extend(grid)
            nrm.extend(n.tolist() for n in gn)
            uv1.extend(gw)
            for qd in quads:
                tri = [(qd[0], qd[1], qd[2]), (qd[0], qd[2], qd[3])]
                if face_side == 1:
                    tri = [(t[0], t[2], t[1]) for t in tri]
                for t in tri:
                    faces.append(([first + i for i in t], [guv[i] for i in t], texture))
    return pts, nrm, faces


def wind_uv1(phase, weight):
    """BRANCH-WIND encoding in the second UV set (frame.wgsl branch_sway_at): u = phase, v = -3 - weight."""
    return (phase, -3.0 - min(max(weight, 0.0), 2.0))


def tube_mesh(branches, max_order, sides, texture, uv1, stride=1, max_limbs=99):
    pts, nrm, faces = [], [], []
    # the thickest limbs keep their wood on the far LODs; their forks only when the limb does
    limb_r = sorted((br[2][0] for br in branches if br[0] == 1), reverse=True)
    min_r = limb_r[max_limbs - 1] if 0 < max_limbs <= len(limb_r) else (float("inf") if max_limbs == 0 else 0.0)
    for order, line, radii, phase, weights in branches:
        if order > max_order or len(line) < 2:
            continue
        if order == 1 and radii[0] < min_r:
            continue
        if stride > 1:
            keep = list(range(0, len(line) - 1, stride)) + [len(line) - 1]
            line, radii, weights = [line[i] for i in keep], [radii[i] for i in keep], [weights[i] for i in keep]
        # a limb is thin next to the trunk: 3 sides read as round past a few metres
        s = sides if order == 0 else max(3, sides - 2 - order)
        length = 0.0
        rings = []
        for k, p in enumerate(line):
            if k:
                length += float(np.linalg.norm(p - line[k - 1]))
            d = (line[min(k + 1, len(line) - 1)] - line[max(k - 1, 0)])
            d /= max(np.linalg.norm(d), 1e-6)
            u = np.cross(d, [0.0, 0.0, 1.0]) if abs(d[2]) < 0.9 else np.cross(d, [1.0, 0.0, 0.0])
            u /= np.linalg.norm(u)
            w = np.cross(d, u)
            ring = []
            for j in range(s + 1):
                a = 2 * math.pi * j / s
                n = u * math.cos(a) + w * math.sin(a)
                # the reference's bark mapping (growth.js tube): a tile per 0.85 m round the stem, 0.28 tiles a
                # metre along it, offset per path so neighbouring boughs do not line up
                ring.append((len(pts), j / s * max(0.18, radii[0] * 2 * math.pi / 0.85) + line[0][0] * 0.19,
                             length * 0.28 + line[0][1] * 0.17 + line[0][2] * 0.13))
                pts.append(p + n * max(radii[k], 0.01))
                nrm.append(n)
                uv1.append(wind_uv1(phase, weights[k]))
            rings.append(ring)
        for k in range(len(rings) - 1):
            for j in range(s):
                a0, a1, b0, b1 = rings[k][j], rings[k][j + 1], rings[k + 1][j], rings[k + 1][j + 1]
                # clockwise seen from outside (OFP's front face); the other winding drew the bark black
                for tri in ((a0, b1, b0), (a0, a1, b1)):
                    faces.append(([t[0] for t in tri], [(t[1], t[2]) for t in tri], texture))
    return pts, nrm, faces


def card_atlas(cards_dir, out_png, out_nohq, tile=1024):
    """The tree leaf atlas from the Blender cards: one 1024 px column per species, one row per TONE_GAINS
    entry, colour pushed into the clear texels so mips do not pull leaf edges toward black, a soft
    few-texel alpha rim (anti-aliased cutout), and the normal map from each card's rendered height
    (each leaf's fold, curl and tilt). Returns the per-card crop (u0, u1, v0)."""
    from PIL import Image, ImageFilter

    n = len(CARDS)
    rows = len(TONE_GAINS)
    atlas = np.zeros((rows * tile, n * tile, 4), np.float32)
    nohq = np.zeros((rows * tile, n * tile, 4), np.uint8)
    crops = []
    for c, name in enumerate(CARDS):
        im = Image.open(Path(cards_dir) / f"{name}_albedo.png").convert("RGBA").resize((tile, tile), Image.LANCZOS)
        a = np.asarray(im).astype(np.float32)
        alpha = a[..., 3] / 255.0
        cov = alpha >= 0.5
        rgb = a[..., :3] * cov[..., None]
        w = cov.astype(np.float32)
        for radius in (2, 6, 16, 48):
            cb = np.asarray(Image.fromarray(rgb.astype(np.uint8)).filter(ImageFilter.GaussianBlur(radius))).astype(np.float32)
            wb = np.asarray(Image.fromarray((w * 255).astype(np.uint8)).filter(ImageFilter.GaussianBlur(radius))).astype(np.float32) / 255
            fill = (w < 0.5) & (wb > 0.01)
            rgb[fill] = (cb[fill] / np.maximum(wb[fill, None], 1e-3)).clip(0, 255)
            w = np.maximum(w, (wb > 0.01).astype(np.float32))
        t = np.clip((alpha - 0.3) / 0.4, 0.0, 1.0)
        soft = t * t * (3 - 2 * t)
        # graded toward the meadow: the Blender cards are lit as plain emission, and in game the crown
        # read lime next to the grass (first capture, 2026-10-31)
        lum = rgb @ np.array([0.2126, 0.7152, 0.0722])
        mean = float(lum[cov].mean())
        rgb = rgb * (np.maximum(mean + (lum - mean) * CARD_CONTRAST, 0.0) / np.maximum(lum, 1.0))[..., None]
        lum = rgb @ np.array([0.2126, 0.7152, 0.0722])
        rgb = (lum[..., None] + (rgb - lum[..., None]) * CARD_SATURATION) * CARD_GAIN
        for row, gain in enumerate(TONE_GAINS):
            atlas[row * tile:(row + 1) * tile, c * tile:(c + 1) * tile, :3] = (rgb * gain).clip(0, 255)
            atlas[row * tile:(row + 1) * tile, c * tile:(c + 1) * tile, 3] = soft * 255
        h16 = np.asarray(Image.open(Path(cards_dir) / f"{name}_height.png")).astype(np.float32)
        h16 = h16[..., 0] if h16.ndim == 3 else h16
        h = np.asarray(Image.fromarray((h16 / h16.max() * 65535 if h16.max() > 0 else h16).astype(np.uint16)).resize((tile, tile))).astype(np.float32) / 65535.0
        h = h * 0.1 - 0.05  # back to card units (blender_leaf_cards.py maps -0.05..0.05)
        h = np.where(cov, h, 0.0)
        texel = 1.0 / tile
        dx = (np.roll(h, -1, 1) - np.roll(h, 1, 1)) / (2 * texel)
        dy = (np.roll(h, -1, 0) - np.roll(h, 1, 0)) / (2 * texel)
        inv = 1.0 / np.sqrt(dx * dx + dy * dy + 1.0)
        block = np.zeros((tile, tile, 4), np.uint8)
        block[..., 1] = np.rint((0.5 - 0.5 * dy * inv) * 255)
        block[..., 2] = np.rint((0.5 + 0.5 * inv) * 255)
        block[..., 3] = np.rint((0.5 - 0.5 * dx * inv) * 255)
        for row in range(rows):
            nohq[row * tile:(row + 1) * tile, c * tile:(c + 1) * tile] = block
        ys, xs = np.where(cov)
        crops.append((max(0.0, xs.min() / tile - 0.01), min(1.0, xs.max() / tile + 0.01),
                      max(0.0, 1.0 - ys.max() / tile - 0.01)))
    Image.fromarray(atlas.astype(np.uint8)).save(out_png)
    Image.fromarray(nohq).save(out_nohq)
    return crops


def bark_textures(src_dir, out_png, size=1024):
    """The reference's bark (owner, 2026-11-01: "use the trunk texture from the github reference"):
    SamG-Coder/BakedVoxelLighting public/textures/bark*.png at c7ca1495 (MIT, (c) 2026 SamG-Coder; copied
    to content/default-packs/visual/tree-bark with its SOURCE.md). For each BARKS entry, writes
    <out>.png / <out>_nohq.png (oak) and <out>_<kind>.png / _nohq.png, resized to a power of two. The
    reference's normal maps are RGB tangent space; the engine reads _nohq as G = y, B = z, A = x, R = 0."""
    from PIL import Image

    out_png = Path(out_png)
    for kind, src in BARKS.items():
        stem = out_png.stem if kind == "oak" else f"{out_png.stem}_{kind}"
        Image.open(Path(src_dir) / f"{src}.png").convert("RGB").resize((size, size), Image.LANCZOS).save(
            out_png.with_name(stem + ".png"))
        n = np.asarray(Image.open(Path(src_dir) / f"{src}-normal.png").convert("RGB").resize((size, size), Image.LANCZOS))
        nohq = np.zeros((size, size, 4), np.uint8)
        nohq[..., 1], nohq[..., 2], nohq[..., 3] = n[..., 1], n[..., 2], n[..., 0]
        Image.fromarray(nohq).save(out_png.with_name(stem + "_nohq.png"))


def to_original(spec):
    """The stock extents are the ODOL's CENTRED space; a placement puts the model's ORIGINAL origin (the
    MLOD's zero, at the foot of the trunk) on its world position, and the engine re-centres an MLOD
    itself. So the new model must be written in original space: centred + the stock boundingCenter
    (read from the ODOL tail, 2026-10-31). The geometry LOD's `autocenter=0` keeps it there: without it the
    MLOD loader re-centres the model in the IR and drops the offset (bcenter 0), the elevation fix-up in
    Landscape::ObjectCreateFromShape then lowers the centre onto the ground, and every tree stood with its
    lower half underground -- the "bush on the ground" of the first captures."""
    o = np.array(spec["bc"])
    s = dict(spec)
    s["visual"] = tuple(tuple(np.array(c) + o) for c in spec["visual"])
    s["geometry"] = tuple(tuple(np.array(c) + o) for c in spec["geometry"])
    return s


def build(name, spec, leaf_tex, bark_tex, variant=0):
    spec = to_original(spec)
    seed = int(hashlib.sha256(name.encode()).hexdigest()[:8], 16) + variant * 7919
    b, branches, sprays = grow_ref(spec, seed)
    lods, triangles = [], []
    for i, (res_k, share, scale, order, sides, stride, max_limbs) in enumerate(LODS):
        uv1 = []
        tp, tn, tf = tube_mesh(branches, order, sides, bark_tex, uv1, stride, max_limbs)
        lp, ln, lf = spray_mesh(b, sprays, share, scale, spec["leaf"], leaf_tex, len(tp), uv1, 2 if i == 0 else 1)
        pts, nrm, faces = tp + lp, tn + ln, tf + lf
        triangles.append(len(faces))
        # LODs 0 and 1 cast no shadow: the cascades draw LOD 2 (a fifth of the sprays, larger), whose
        # shadow is the same crown at shadow-map resolution and a fraction of the alpha-tested fill
        props = [("lodnoshadow", "1")] if i <= 1 else []
        lods.append(with_uv_sets(lod_bytes(pts, nrm, faces, spec["res"] * res_k, props), faces, uv1))
    # collision: one convex box in the stock geometry LOD's extent, written inward (the engine's convention)
    def inward_box(lo, hi):
        v, f = box(lo, hi)
        c = np.mean(v, 0)
        n = [(np.array(p) - c) / max(np.linalg.norm(np.array(p) - c), 1e-6) for p in v]
        return v, n, [((a, cc, bb), [(0, 0)] * 3, "") for a, bb, cc in f]

    gv, gn, gf = inward_box(*spec["geometry"])
    lods.append(lod_bytes(gv, gn, gf, RES_GEOMETRY, [("map", "tree"), ("dammage", "tree"), ("canocclude", "0"),
                                                     ("autocenter", "0")],
                          {"Component01": (list(range(8)), list(range(12)))}, [1000.0 / 8] * 8))
    vv, vn, vf = inward_box((b["cx"] - b["rx"] * 0.6, b["base"] + 0.5, b["cz"] - b["rz"] * 0.6),
                            (b["cx"] + b["rx"] * 0.6, b["top"] - 0.5, b["cz"] + b["rz"] * 0.6))
    lods.append(lod_bytes(vv, vn, vf, RES_VIEW, (), {"Component01": (list(range(8)), list(range(12)))}))
    r = max(0.12, 0.022 * b["h"]) * 1.2
    fv, fn, ff = inward_box((b["tx"] - r, b["y0"], b["tz"] - r), (b["tx"] + r, b["base"] + (b["top"] - b["base"]) * 0.5, b["tz"] + r))
    lods.append(lod_bytes(fv, fn, ff, RES_FIRE, (), {"Component01": (list(range(8)), list(range(12)))}))
    data = b"MLOD" + bytes([1, 1, 0, 0]) + struct_len(len(lods)) + b"".join(lods)
    return data, triangles


def with_uv_sets(lod, faces, uv1):
    """Add the two #UVSet# taggs to a lod_bytes() LOD: set 0 repeats the face records' UVs (as written:
    v flipped), set 1 carries BRANCH-WIND per face corner. The MLOD reader promotes set 1 to the vertex's
    uv1 (MLODLoader convertGeometry); the payload is one (u, v) per ACTUAL face corner."""
    import struct

    marker = b"\x01#EndOfFile#\0"
    at = lod.rindex(marker)
    corners = sum(len(idx) for idx, _, _ in faces)
    blocks = []
    for set_id in (0, 1):
        pay = [struct.pack("<i", set_id)]
        for idx, uvs, _ in faces:
            for c, p in enumerate(idx):
                u, v = (uvs[c][0], 1.0 - uvs[c][1]) if set_id == 0 else uv1[p]
                pay.append(struct.pack("<ff", float(u), float(v)))
        data = b"".join(pay)
        assert len(data) == 4 + 8 * corners
        blocks.append(b"\x01#UVSet#\0" + struct.pack("<i", len(data)) + data)
    return lod[:at] + b"".join(blocks) + lod[at:]


def struct_len(n):
    import struct

    return struct.pack("<I", n)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, required=True, help="the hedges' output dir (models.json is extended in place)")
    parser.add_argument("--prefix", default="op_ground_materials")
    parser.add_argument("--bark", type=Path, required=True, help="where to write the bark PNG (siblings: _nohq, _birch)")
    parser.add_argument("--bark-src", type=Path, default=Path(__file__).resolve().parents[2] / "content/default-packs/visual/tree-bark",
                        help="the reference's bark images (bark.png, bark-normal.png, bark-birch*.png)")
    parser.add_argument("--cards", type=Path, required=True, help="blender_leaf_cards.py output (<species>_albedo/_height.png)")
    parser.add_argument("--atlas", type=Path, required=True, help="where to write the tree leaf atlas PNG")
    args = parser.parse_args()
    args.out.mkdir(parents=True, exist_ok=True)
    bark_textures(args.bark_src, args.bark)
    LEAF_CROP.extend(card_atlas(args.cards, args.atlas, args.atlas.with_name(args.atlas.stem + "_nohq.png")))
    manifest_path = args.out / "models.json"
    manifest = json.loads(manifest_path.read_text()) if manifest_path.exists() else {"api": 1, "models": []}
    manifest["models"] = [m for m in manifest["models"] if not m["model"].split("\\")[-1].startswith("tree_")]
    for name, spec in TREES.items():
        bark = BARK_TEXTURE if spec.get("bark", "oak") == "oak" else BARK_TEXTURE.replace(".paa", f"_{spec['bark']}.paa")
        files = []
        for k in range(VARIANTS):
            data, triangles = build(name, spec, f"{args.prefix}\\{LEAF_TEXTURE}", f"{args.prefix}\\{bark}", k)
            file = f"tree_{name.replace(' ', '_')}" + (f"_v{k}" if k else "") + ".p3d"
            (args.out / file).write_bytes(data)
            files.append(f"{args.prefix}\\{file}")
            print(f"{name} variant {k}: LOD triangles {triangles}")
        # the engine picks one per placement from its position (ModelCache::VariantFor)
        # off unless OP_TREES=1 until the owner has accepted them (ModelCache reads "optin")
        manifest["models"].append({"source": f"data3d\\{name}.p3d", "model": files[0], "variants": files[1:],
                                   "optin": "OP_TREES"})
    manifest_path.write_text(json.dumps(manifest, indent=2) + "\n", encoding="ascii")


if __name__ == "__main__":
    main()
