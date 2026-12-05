"""FAB-TREES: the Quixel Megaplants trees' FORM, for PoseidonTools' tree generator, with OUR leaf and bark.

Owner, 2026-11-06: "Megaplants-Form, eigene Texturen". Fab's free Megaplants listings ship as USD without any texture
(two flat preview colours) and with real modelled leaves -- millions of triangles a tree. What they do carry is the
tree's architecture, and that is what this reads:

* the trunk and limbs: the tree's wind skeleton (UsdSkel joints, one chain per limb). A chain becomes a branch of tube
  sections; each section's radius is measured from the trunk mesh's vertices skinned to that joint.
* the twigs: the top-level PointInstancer placing a few twig prototypes hundreds of times. Every placement becomes a
  spray (a card) at the twig's stem, along the twig, facing the twig's leaf plane, as large as the twig.
* one twig card per species: the most used twig prototype drawn flat -- its real leaf silhouettes, each leaf coloured
  with our own procedural leaf (TreeCommand DrawLeaf's vein and margin pattern, the species' tone) and the twig wood in
  our bark tone.

The generator then meshes it like a grown tree (TreeGenerator FAB-TREES): wood LODs, cluster cards, wind, seasons,
gameplay LODs, op_licence=fab-standard. the development guidelines rule 1g: the downloads AND everything this writes stay on the owner's
machine (D:\\OpenPoseidonAssets\\fab, ...\\converted); only the compiled pack (Build-FabTrees.ps1 -Rebuild) is
committed, under content/fab-packs/fab-trees/LICENSE-FAB.md. The listings are marked "no AI": this is a fixed
geometric conversion, nothing here is generative, and nothing it reads or writes is fed to a generative model.

    python convert_fab_trees.py --assets <dir with the Megaplants *_usd.zip> --out <converted\\trees> [--only beech]

Needs numpy, Pillow and usd-core (pip install usd-core).
"""

import argparse
import json
import math
import os
import shutil
import sys
import tempfile
import zipfile
from pathlib import Path

import numpy as np
from PIL import Image

try:
    from pxr import Usd, UsdGeom, UsdSkel
except ImportError:  # pragma: no cover
    sys.exit("convert_fab_trees.py needs usd-core: pip install usd-core")

CARD_SIZE = 1024
# species -> its listing (Quixel Megaplants on Fab, free under the Standard License, acquired 2026-11-06), the
# download, the leaf tone (the card's mean leaf colour, sRGB 0..255, near ez-tree's oak sheet that the generator's
# grading was tuned on), the drawn leaf's outline and the bark the generator puts on the wood
SPECIES = {
    "beech": dict(title="Megaplants: European Beech", zip="tree_european_beech_01_usd.zip",
                  url="https://www.fab.com/listings/cefe5722-9c31-4aa2-9ee2-e5426610d5e6",
                  tone=(92, 124, 46), leaf="beech", bark="bark", preset="oak_large"),
    "maple": dict(title="Megaplants: Norway Maple Forest", zip="tree_norway_maple_01_usd.zip",
                  url="https://www.fab.com/listings/e789ad04-cf79-4973-adb0-85c794d77144",
                  tone=(88, 126, 48), leaf="maple", bark="bark", preset="oak_large"),
    "aspen": dict(title="Megaplants: European Aspen", zip="tree_european_aspen_01_usd.zip",
                  url="https://www.fab.com/listings/ffa90e1a-e420-43d6-ade3-daa4bc189a0a",
                  tone=(100, 132, 58), leaf="aspen", bark="bark-birch", preset="ash_medium"),
    "alder": dict(title="Megaplants: Black Alder", zip="tree_black_alder_01_usd.zip",
                  url="https://www.fab.com/listings/9257b627-e37a-4112-82c7-4a99c1a8aec6",
                  tone=(78, 108, 44), leaf="aspen", bark="bark", preset="oak_large"),
    "birch": dict(title="Megaplants: Silver Birch", zip="tree_silver_birch_01_usd.zip",
                  url="https://www.fab.com/listings/94262633-61ed-4f4b-993e-dbc24af3e6ba",
                  tone=(104, 134, 56), leaf="birch", bark="bark-birch", preset="ash_medium"),
    "oak": dict(title="Megaplants: English Oak", zip="tree_english_oak_forest_01_usd.zip",
                url="https://www.fab.com/listings/83642c38-7661-4df1-8629-0422e1898d26",
                tone=(84, 114, 46), leaf="oak", bark="bark", preset="oak_large"),
    "willow": dict(title="Megaplants: Goat Willow", zip="tree_goat_willow_01_usd.zip",
                   url="https://www.fab.com/listings/7186b73d-7bca-4095-b195-15f050262c64",
                   tone=(96, 124, 60), leaf="birch", bark="bark", preset="ash_large"),
    "hazel": dict(title="Megaplants: Common Hazel", zip="tree_common_hazel_01_usd.zip",
                  url="https://www.fab.com/listings/27ded0d2-8bb2-4e44-a795-3a35725af218",
                  tone=(90, 122, 50), leaf="aspen", bark="bark", preset="bush_2"),
    "pine": dict(title="Megaplants: Baltic Pine", zip="tree_baltic_pine_01_usd.zip",
                 url="https://www.fab.com/listings/a2b04e81-5075-479f-a9d2-4940022f330a",
                 tone=(78, 98, 42), leaf="needle", bark="bark", preset="pine_medium"),
}
# the stock tree -> the species that replaces it and the stock tree's height (build_forest_upgrade.py PTREE_SPECIES,
# measured on Everon); the generator scales each variant to that height, keeping the Megaplants proportions
# and, where it was measured (generate_trees.py TREES, the stock LOD 0 extents), its crown's width per metre of height
STOCK = {
    "str buk": ("beech", 16.3, 0.92), "str habr": ("beech", 13.2, 1.10), "str briza": ("birch", 10.1, 0.75),
    "str osika": ("aspen", 9.0, 0.76), "str dub": ("oak", 11.8, 1.07), "str javor": ("maple", 8.3, 1.60),
    "str kastan": ("oak", 22.4, 0.78), "str dub jiny": ("oak", 18.6, 1.14), "str lipa": ("maple", 19.1, 0.94),
    "str vrba": ("willow", 11.3, None), "str_topol": ("aspen", 25.6, None),
    "str_topol2": ("aspen", 22.9, None), "str_briza_kriva": ("birch", 10.3, None),
    "str_briza_rovna": ("birch", 11.0, None), "str borovice": ("pine", 11.7, None),
    "str borovice horska": ("pine", 11.3, None),
    # not yet: "str_liskac" as the hazel -- its 1,261 twigs on a 4.7 m bush, scaled to the stock 7.8 m, alpha-test
    # three times a beech's card area (892 m2 at LOD 0, 2026-11-06)
}
# Megaplants trees are forest-grown: a third as wide per metre as OFP's open-grown stock trees. A crown is widened
# toward the stock tree's (TreeGenerator --spread: x and z only), but no further than this -- beyond it the limbs
# lie visibly flat
MAX_SPREAD = 1.5
# the wood the generator meshes: the trunk and the limbs that carry the crown. The skeleton's twig chains (a willow
# has 2,373) are the cards' business: a chain shorter than this share of the tree's height, or thinner at its base
# than this share of the trunk, is left out, and at most MAX_BRANCHES are kept (the longest and thickest)
MIN_BRANCH_LENGTH = 0.035
MIN_BRANCH_RADIUS = 0.04
MAX_BRANCHES = 260
SECTION_SPACING = 0.03
SECTION_TURN = 18.0
MAX_VARIANTS = 3
# a variant smaller than this share of the species' tallest is a young tree: scaled up to a mature stock tree's
# height it would read as a stretched sapling, so it is left out
MIN_VARIANT_SHARE = 0.55
SEGMENTS = (10, 7, 5, 4)  # radial sides per branch level at LOD 0, before the LOD's factor


# ----------------------------------------------------------------------------------------------------------------
# USD helpers
# ----------------------------------------------------------------------------------------------------------------
def to_np(m):
    """Gf.Matrix4d -> numpy 4x4, row vectors (USD's convention: p' = p @ M)."""
    return np.array(m, dtype=np.float64).reshape(4, 4)


def up_fix(stage):
    """A Z-up stage turned Y-up, scaled to metres."""
    s = UsdGeom.GetStageMetersPerUnit(stage) or 1.0
    m = np.diag([s, s, s, 1.0])
    if UsdGeom.GetStageUpAxis(stage) == UsdGeom.Tokens.z:
        rot = np.array([[1, 0, 0, 0], [0, 0, -1, 0], [0, 1, 0, 0], [0, 0, 0, 1]], dtype=np.float64)
        m = m @ rot
    return m


def mesh_arrays(mesh):
    pts = np.array(mesh.GetPointsAttr().Get(), dtype=np.float64)
    counts = np.array(mesh.GetFaceVertexCountsAttr().Get(), dtype=np.int64)
    idx = np.array(mesh.GetFaceVertexIndicesAttr().Get(), dtype=np.int64)
    # fan every polygon into triangles
    tris = []
    start = np.concatenate([[0], np.cumsum(counts)[:-1]])
    for n in np.unique(counts):
        if n < 3:
            continue
        sel = start[counts == n]
        for k in range(1, n - 1):
            tris.append(np.stack([idx[sel], idx[sel + k], idx[sel + k + 1]], axis=1))
    tris = np.concatenate(tris) if tris else np.zeros((0, 3), np.int64)
    return pts, tris


def is_wood(prim):
    """A mesh in the bark material (Megaplants: Tileable_Material) rather than the leaves' TwoSided_Material."""
    for sub in UsdGeom.Subset.GetAllGeomSubsets(UsdGeom.Mesh(prim)):
        name = sub.GetPrim().GetName().lower()
        if "tileable" in name or "bark" in name:
            return True
        if "twosided" in name or "leaf" in name:
            return False
    n = prim.GetName().lower()
    return not ("leaf" in n or "leaves" in n or "bud" in n or "needle" in n or "foliage" in n)


def outside_prototypes(prim):
    return "Prototypes" not in str(prim.GetPath())


# ----------------------------------------------------------------------------------------------------------------
# Trunk and limbs from the wind skeleton
# ----------------------------------------------------------------------------------------------------------------
def simplify_chain(chain, pos, height):
    """The joints a tube needs: the first and the last, and one wherever the chain has run SECTION_SPACING of the tree's
    height since the last kept, or turned more than SECTION_TURN degrees from it."""
    if len(chain) <= 2:
        return chain
    keep = [chain[0]]
    run = 0.0
    for k in range(1, len(chain) - 1):
        a, b, c = pos[keep[-1]], pos[chain[k]], pos[chain[k + 1]]
        run += float(np.linalg.norm(pos[chain[k]] - pos[chain[k - 1]]))
        d0, d1 = b - a, c - b
        n0, n1 = np.linalg.norm(d0), np.linalg.norm(d1)
        turn = math.degrees(math.acos(np.clip(d0 @ d1 / max(n0 * n1, 1e-12), -1, 1))) if n0 > 1e-9 and n1 > 1e-9 else 0
        if run >= SECTION_SPACING * height or turn > SECTION_TURN:
            keep.append(chain[k])
            run = 0.0
    keep.append(chain[-1])
    return keep


def skeleton_branches(stage, fix):
    skel_prim = next((p for p in stage.Traverse() if p.IsA(UsdSkel.Skeleton) and outside_prototypes(p)), None)
    mesh_prim = next((p for p in stage.Traverse() if p.IsA(UsdGeom.Mesh) and outside_prototypes(p)), None)
    if skel_prim is None or mesh_prim is None:
        raise SystemExit("no tree skeleton or trunk mesh outside the instancer prototypes")
    skel = UsdSkel.Skeleton(skel_prim)
    joints = [str(j) for j in skel.GetJointsAttr().Get()]
    xc = UsdGeom.XformCache(0)
    # UsdSkel: bindTransforms are the joints' world-space bind pose, so only the stage's up axis and units apply
    bind = [to_np(m) for m in skel.GetBindTransformsAttr().Get()]
    pos = np.array([(b @ fix)[3, :3] for b in bind])
    index = {j: i for i, j in enumerate(joints)}
    parent = np.array([index.get(j.rsplit("/", 1)[0], -1) if "/" in j else -1 for j in joints])
    children = [[] for _ in joints]
    for i, p in enumerate(parent):
        if p >= 0:
            children[p].append(i)

    # radius per joint from the skinned trunk mesh: each vertex's strongest joint, its distance from that joint's
    # segment (joint -> its main child, else parent -> joint)
    mesh = UsdGeom.Mesh(mesh_prim)
    mpts = np.array(mesh.GetPointsAttr().Get(), dtype=np.float64)
    mw = to_np(xc.GetLocalToWorldTransform(mesh_prim)) @ fix
    mpts = mpts @ mw[:3, :3] + mw[3, :3]
    pv = UsdGeom.PrimvarsAPI(mesh_prim)
    ji, jw = pv.GetPrimvar("skel:jointIndices"), pv.GetPrimvar("skel:jointWeights")
    size = ji.GetElementSize()
    jidx = np.array(ji.Get(), dtype=np.int64).reshape(-1, size)
    jwt = np.array(jw.Get(), dtype=np.float64).reshape(-1, size)
    mapped = UsdSkel.BindingAPI(mesh_prim).GetJointsAttr().Get()
    if mapped:  # the mesh's own joint order -> the skeleton's
        remap = np.array([index.get(str(j), 0) for j in mapped])
        jidx = remap[jidx]
    strongest = jidx[np.arange(len(jidx)), np.argmax(jwt, axis=1)]

    # subtree path length decides which child continues a chain (the heaviest path is the limb itself)
    order = sorted(range(len(joints)), key=lambda i: -joints[i].count("/"))
    reach = np.zeros(len(joints))
    for i in order:
        for c in children[i]:
            reach[i] = max(reach[i], reach[c] + np.linalg.norm(pos[c] - pos[i]))
    main = [max(children[i], key=lambda c: reach[c] + np.linalg.norm(pos[c] - pos[i])) if children[i] else -1
            for i in range(len(joints))]

    radius = np.zeros(len(joints))
    for j in range(len(joints)):
        verts = mpts[strongest == j]
        a = pos[j]
        b = pos[main[j]] if main[j] >= 0 else (2 * pos[j] - pos[parent[j]] if parent[j] >= 0 else pos[j] + [0, 1, 0])
        if len(verts) < 3:
            continue
        ab = b - a
        t = np.clip(((verts - a) @ ab) / max(ab @ ab, 1e-9), 0, 1)
        d = np.linalg.norm(verts - (a + t[:, None] * ab), axis=1)
        radius[j] = np.median(d)

    # chains: the trunk from the root along main children; every other child starts a branch one level up
    branches = []
    queue = [(int(np.flatnonzero(parent < 0)[0]), -1, -1, 0)]
    while queue:
        start, parent_branch, attach_joint, level = queue.pop(0)
        chain = [start]
        while main[chain[-1]] >= 0:
            chain.append(main[chain[-1]])
        if attach_joint >= 0:
            chain = [attach_joint] + chain  # begins inside its parent, at the fork
        bi = len(branches)
        branches.append(dict(chain=chain, parent=parent_branch, level=level, attach_joint=attach_joint))
        for k, j in enumerate(chain):
            for c in children[j]:
                if c != main[j] and not (attach_joint >= 0 and k == 0):
                    queue.append((c, bi, j, min(level + 1, 3)))

    out = []
    height = max(float(pos[:, 1].max()), 1e-3)
    for b in branches:
        chain = b["chain"]
        # fewer rings than joints: a wind skeleton has a joint every few centimetres (a birch 9,611), the tube needs one
        # where the limb bends or every SECTION_SPACING of the tree's height
        chain = simplify_chain(chain, pos, height)
        p = pos[chain]
        r = radius[chain].copy()
        known = r > 0
        if not known.any():
            r[:] = 0.02
        else:  # joints without vertices take their neighbours' radius
            r = np.interp(np.arange(len(r)), np.flatnonzero(known), r[known])
        # a limb tapers: running minimum from the base (a joint whose vertices sit on a fork reads too thick)
        r = np.minimum.accumulate(np.maximum(r, 0.004))
        if b["parent"] >= 0:
            r[0] = r[min(1, len(r) - 1)]
        dirs = np.gradient(p, axis=0) if len(p) > 1 else np.array([[0, 1, 0]])
        dirs /= np.maximum(np.linalg.norm(dirs, axis=1, keepdims=True), 1e-9)
        if len(p) < 2:
            continue
        attach = 0.0
        if b["parent"] >= 0:
            pchain = branches[b["parent"]]["chain"]
            attach = pchain.index(b["attach_joint"]) / max(len(pchain) - 1, 1)
        out.append(dict(parent=b["parent"], level=b["level"], segments=SEGMENTS[b["level"]], attach=round(attach, 4),
                        continuation=False, chain=chain,
                        sections=[[*map(float, p[i].round(4)), *map(float, dirs[i].round(4)), float(round(r[i], 4))]
                                  for i in range(len(p))]))
    # only the limbs that carry the crown (see MIN_BRANCH_*): parents are earlier by construction (breadth-first), so a
    # branch whose parent went goes too; then renumber
    height = max(float(pos[:, 1].max()), 1e-3)
    trunk_r = out[0]["sections"][0][6] if out else 0.1

    def length(b):
        q = np.array([sec[:3] for sec in b["sections"]])
        return float(np.linalg.norm(np.diff(q, axis=0), axis=1).sum())

    worth = {i: length(b) * b["sections"][0][6] for i, b in enumerate(out)}
    allowed = {0} | {i for i, b in enumerate(out) if i and length(b) >= MIN_BRANCH_LENGTH * height
                     and b["sections"][0][6] >= MIN_BRANCH_RADIUS * trunk_r}
    allowed = set(sorted(allowed, key=lambda i: -worth[i])[:MAX_BRANCHES]) | {0}
    keep, remap = [], {}
    for i, b in enumerate(out):
        if i not in allowed or (b["parent"] >= 0 and b["parent"] not in remap):
            continue
        remap[i] = len(keep)
        keep.append(b)
    for b in keep:
        b["parent"] = remap.get(b["parent"], -1)
    return keep, pos


# ----------------------------------------------------------------------------------------------------------------
# Twigs: the top-level instancer
# ----------------------------------------------------------------------------------------------------------------
def top_instancer(stage):
    best = None
    for p in stage.Traverse():
        if p.IsA(UsdGeom.PointInstancer) and outside_prototypes(p):
            n = len(UsdGeom.PointInstancer(p).GetProtoIndicesAttr().Get() or [])
            if best is None or n > best[1]:
                best = (p, n)
    if best is None:
        raise SystemExit("no twig instancer")
    return best[0]


def prototype_geometry(stage, proto_path):
    """A twig prototype in its own space: wood triangles, and every leaf mesh instance (its local points, its
    triangles, the components that are single leaves)."""
    root = stage.GetPrimAtPath(proto_path)
    xc = UsdGeom.XformCache(0)
    inv_root = np.linalg.inv(to_np(xc.GetLocalToWorldTransform(root)))
    wood, leaves = [], []
    leaf_cache = {}
    for prim in Usd.PrimRange(root):
        if prim.IsA(UsdGeom.Mesh) and str(prim.GetPath()).count("Prototypes") == str(proto_path).count("Prototypes"):
            pts, tris = mesh_arrays(UsdGeom.Mesh(prim))
            m = to_np(xc.GetLocalToWorldTransform(prim)) @ inv_root
            pts = pts @ m[:3, :3] + m[3, :3]
            (wood if is_wood(prim) else leaves).append((pts, tris, prim.GetPath()))
        elif (prim.IsA(UsdGeom.PointInstancer) and prim.GetPath() != proto_path
              and str(prim.GetPath()).count("Prototypes") == str(proto_path).count("Prototypes")):
            pi = UsdGeom.PointInstancer(prim)
            protos = pi.GetPrototypesRel().GetTargets()
            idx = np.array(pi.GetProtoIndicesAttr().Get() or [], dtype=np.int64)
            xf = pi.ComputeInstanceTransformsAtTime(0, 0)
            base = to_np(xc.GetLocalToWorldTransform(prim)) @ inv_root
            for i, k in enumerate(idx):
                ppath = protos[int(k)]
                if ppath not in leaf_cache:
                    meshes = []
                    pr = stage.GetPrimAtPath(ppath)
                    pinv = np.linalg.inv(to_np(xc.GetLocalToWorldTransform(pr)))
                    for q in Usd.PrimRange(pr):
                        if q.IsA(UsdGeom.Mesh):
                            pts, tris = mesh_arrays(UsdGeom.Mesh(q))
                            qm = to_np(xc.GetLocalToWorldTransform(q)) @ pinv
                            meshes.append((pts @ qm[:3, :3] + qm[3, :3], tris, is_wood(q)))
                    leaf_cache[ppath] = meshes
                m = to_np(xf[i]) @ base
                for pts, tris, woody in leaf_cache[ppath]:
                    (wood if woody else leaves).append((pts @ m[:3, :3] + m[3, :3], tris, ppath))
    return wood, leaves


def components(tris, npts):
    """Connected face groups (single leaves) by shared vertices: label per triangle."""
    parent = np.arange(npts)

    def find(a):
        while parent[a] != a:
            parent[a] = parent[parent[a]]
            a = parent[a]
        return a

    for a, b, c in tris:
        ra, rb, rc = find(a), find(b), find(c)
        parent[rb] = ra
        parent[find(rc)] = ra
    roots = np.array([find(v) for v in range(npts)])
    return roots[tris[:, 0]]


def card_frame(wood, leaves):
    """The twig's card: up the twig toward its leaves, facing the leaves' plane, CROPPED to the leaves (the bare stem
    below them and the empty sides would only be alpha-tested for nothing: a whole-twig square was 8 % leaf). Returns
    the frame, the square (its edge and lower-left corner in card space, the stem at 0,0) and the leaf density."""
    lp = np.concatenate([p for p, _, _ in (leaves or wood)])
    stem = np.zeros(3)
    axis = lp.mean(0) - stem
    if np.linalg.norm(axis) < 1e-6:
        axis = np.array([0.0, 1.0, 0.0])
    axis /= np.linalg.norm(axis)
    c = lp - lp.mean(0)
    _, _, vt = np.linalg.svd(c[:: max(1, len(c) // 20000)], full_matrices=False)
    normal = vt[2] - axis * (vt[2] @ axis)
    normal /= max(np.linalg.norm(normal), 1e-9)
    across = np.cross(axis, normal)
    x, y = (lp - stem) @ across, (lp - stem) @ axis
    x0, x1 = np.percentile(x, [0.2, 99.8])
    y0, y1 = np.percentile(y, [0.2, 99.8])
    size = float(max(x1 - x0, y1 - y0) * 1.04)
    sx0, sy0 = float((x0 + x1) / 2 - size / 2), float((y0 + y1) / 2 - size / 2)
    area = 0.0
    for p, t, _ in leaves:
        q = np.stack([(p - stem) @ across, (p - stem) @ axis], 1)[t]
        area += 0.5 * np.abs((q[:, 1, 0] - q[:, 0, 0]) * (q[:, 2, 1] - q[:, 0, 1])
                             - (q[:, 2, 0] - q[:, 0, 0]) * (q[:, 1, 1] - q[:, 0, 1])).sum()
    return dict(stem=stem, axis=axis, normal=normal, across=across, size=size, sx0=sx0, sy0=sy0,
                density=float(area / (size * size)))


# ----------------------------------------------------------------------------------------------------------------
# The twig card: our own leaf drawn onto each real leaf
# ----------------------------------------------------------------------------------------------------------------
def leaf_colour(u, v, shape):
    """TreeCommand DrawLeaf's pattern (our procedural leaf): margin and tip a little lighter, a lighter midrib and
    paired lateral veins. u across -0.5..0.5, v base 0 .. tip 1. RGB 0..255 before the species tone."""
    w = 0.42 * np.power(np.clip(np.sin(np.pi * np.clip(v, 0, 1)), 0, 1), 0.8) + 1e-3
    if shape == "needle":
        w = np.full_like(v, 0.5)
    edge = np.clip(np.abs(u) / w, 0, 1)
    lift = 1.0 + 0.10 * edge + 0.08 * v
    rgb = np.stack([64.0 * lift, 96.0 * lift, 28.0 * lift], axis=-1)
    au = np.abs(u)
    midrib = au < 0.010 + 0.006 * (1.0 - v)
    phase = (v - au * 1.3) * 9.0
    vein = (np.abs(phase - np.round(phase)) < 0.06) & (au > 0.012) & (edge < 0.92)
    if shape != "needle":
        rgb[midrib] += [34.0, 30.0, 10.0]
        rgb[vein & ~midrib] += [12.0, 14.0, 4.0]
    return rgb


def rasterise(tris2d, depth, size):
    """Z-buffered triangles (nearest +z wins): per pixel the winning triangle and its barycentrics."""
    zbuf = np.full((size, size), -np.inf)
    tri_id = np.full((size, size), -1, np.int64)
    bary = np.zeros((size, size, 3))
    for t in range(len(tris2d)):
        (x0, y0), (x1, y1), (x2, y2) = tris2d[t]
        xmin, xmax = int(max(math.floor(min(x0, x1, x2)), 0)), int(min(math.ceil(max(x0, x1, x2)), size - 1))
        ymin, ymax = int(max(math.floor(min(y0, y1, y2)), 0)), int(min(math.ceil(max(y0, y1, y2)), size - 1))
        if xmax < xmin or ymax < ymin:
            continue
        den = (y1 - y2) * (x0 - x2) + (x2 - x1) * (y0 - y2)
        if abs(den) < 1e-12:
            continue
        xs, ys = np.meshgrid(np.arange(xmin, xmax + 1) + 0.5, np.arange(ymin, ymax + 1) + 0.5)
        a = ((y1 - y2) * (xs - x2) + (x2 - x1) * (ys - y2)) / den
        b = ((y2 - y0) * (xs - x2) + (x0 - x2) * (ys - y2)) / den
        c = 1.0 - a - b
        inside = (a >= -1e-6) & (b >= -1e-6) & (c >= -1e-6)
        if not inside.any():
            continue
        z = a * depth[t, 0] + b * depth[t, 1] + c * depth[t, 2]
        win = inside & (z > zbuf[ymin:ymax + 1, xmin:xmax + 1])
        if not win.any():
            continue
        zbuf[ymin:ymax + 1, xmin:xmax + 1][win] = z[win]
        tri_id[ymin:ymax + 1, xmin:xmax + 1][win] = t
        bary[ymin:ymax + 1, xmin:xmax + 1][win] = np.stack([a, b, c], -1)[win]
    return tri_id, bary, zbuf


def draw_card(wood, leaves, frame, spec, out_png):
    stem, axis, normal, across = frame["stem"], frame["axis"], frame["normal"], frame["across"]
    size, sx0, sy0 = frame["size"], frame["sx0"], frame["sy0"]
    S = CARD_SIZE
    tris2d, depth, kind, uv, shade = [], [], [], [], []
    light = np.array([0.35, 0.75, 0.55])
    light /= np.linalg.norm(light)
    rng = np.random.default_rng(1234)
    for pts, tris, _ in leaves:
        if len(tris) == 0:
            continue
        lab = components(tris, len(pts))
        local = np.stack([(pts - stem) @ across, (pts - stem) @ axis, (pts - stem) @ normal], 1)
        # per leaf (component): its own length axis, across and tone
        u_v = np.zeros((len(pts), 2))
        tone_v = np.ones(len(pts))
        for comp in np.unique(lab):
            vids = np.unique(tris[lab == comp])
            p = pts[vids]
            c = p.mean(0)
            if len(vids) >= 3:
                _, _, vt = np.linalg.svd(p - c, full_matrices=False)
                e1, e2 = vt[0], vt[1]
            else:
                e1, e2 = axis, across
            t1, t2 = (p - c) @ e1, (p - c) @ e2
            # the leaf's base: the end nearer the twig's stem
            if np.linalg.norm(c + e1 * t1.max() - stem) < np.linalg.norm(c + e1 * t1.min() - stem):
                t1 = -t1
            length = max(t1.max() - t1.min(), 1e-6)
            width = max(2 * np.abs(t2).max(), 1e-6)
            u_v[vids, 0] = t2 / width * 0.9
            u_v[vids, 1] = (t1 - t1.min()) / length
            tone_v[vids] = 1.0 + rng.uniform(-0.09, 0.09)
        e = pts[tris[:, 1]] - pts[tris[:, 0]]
        f = pts[tris[:, 2]] - pts[tris[:, 0]]
        n = np.cross(e, f)
        n /= np.maximum(np.linalg.norm(n, axis=1, keepdims=True), 1e-12)
        lam = 0.80 + 0.20 * np.abs(n @ (light[0] * across + light[1] * axis + light[2] * normal))
        tris2d.append(np.stack([local[tris][:, :, 0], local[tris][:, :, 1]], -1))
        depth.append(local[tris][:, :, 2])
        kind.append(np.ones(len(tris), np.int8))
        uv.append(u_v[tris])
        shade.append((lam[:, None] * tone_v[tris]))
    for pts, tris, _ in wood:
        if len(tris) == 0:
            continue
        local = np.stack([(pts - stem) @ across, (pts - stem) @ axis, (pts - stem) @ normal], 1)
        tris2d.append(np.stack([local[tris][:, :, 0], local[tris][:, :, 1]], -1))
        depth.append(local[tris][:, :, 2] + 0.002)  # the twig in front of the leaves it carries
        kind.append(np.zeros(len(tris), np.int8))
        uv.append(np.zeros((len(tris), 3, 2)))
        shade.append(np.full((len(tris), 3), 0.9))
    tris2d = np.concatenate(tris2d)
    depth = np.concatenate(depth)
    kind = np.concatenate(kind)
    uv = np.concatenate(uv)
    shade = np.concatenate(shade)
    # card space -> pixels: the cropped square, x sx0..sx0+size -> 0..S, y sy0..sy0+size -> S..0 (image top = up)
    px = (tris2d[..., 0] - sx0) / size * S
    py = (1.0 - (tris2d[..., 1] - sy0) / size) * S
    tid, bary, zbuf = rasterise(np.stack([px, py], -1), depth, S)
    cover = tid >= 0
    t = tid[cover]
    b = bary[cover]
    is_leaf = kind[t] == 1
    puv = (uv[t] * b[..., None]).sum(1)
    pshade = (shade[t] * b).sum(1)
    rgb = np.zeros((cover.sum(), 3))
    rgb[is_leaf] = leaf_colour(puv[is_leaf, 0], puv[is_leaf, 1], spec["leaf"])
    rgb[~is_leaf] = np.array([119.0, 105.9, 87.7]) * 0.55  # our bark's mean, darker: a twig in the shade
    # deeper in the twig (further behind the front leaves) a little darker: the card keeps some volume
    z = zbuf[cover]
    zn = (z - z.min()) / max(z.max() - z.min(), 1e-6)
    rgb *= (pshade * (0.85 + 0.15 * zn))[:, None]
    # the species' tone: leaves scaled so their mean is the asked colour (the variation stays)
    mean = rgb[is_leaf].mean(0) if is_leaf.any() else np.ones(3)
    rgb[is_leaf] *= np.array(spec["tone"], np.float64) / np.maximum(mean, 1e-3)
    img = np.zeros((S, S, 4), np.uint8)
    img[cover, :3] = np.clip(rgb, 0, 255).astype(np.uint8)
    img[cover, 3] = 255
    Image.fromarray(img, "RGBA").save(out_png)
    return dict(coverage=float(cover.mean()), leaf_share=float(is_leaf.mean()) if cover.any() else 0.0,
                triangles=int(len(tris2d)), anchor=[round(-sx0 / size, 4), round(-sy0 / size, 4)])


# ----------------------------------------------------------------------------------------------------------------
def convert_variant(usd_path):
    stage = Usd.Stage.Open(str(usd_path))
    fix = up_fix(stage)
    branches, joint_pos = skeleton_branches(stage, fix)
    inst = top_instancer(stage)
    pi = UsdGeom.PointInstancer(inst)
    protos = [str(p) for p in pi.GetPrototypesRel().GetTargets()]
    idx = np.array(pi.GetProtoIndicesAttr().Get(), dtype=np.int64)
    xf = pi.ComputeInstanceTransformsAtTime(0, 0)
    xc = UsdGeom.XformCache(0)
    base = to_np(xc.GetLocalToWorldTransform(inst)) @ fix
    frames = {}
    for k, path in enumerate(protos):
        wood, leaves = prototype_geometry(stage, path)
        if not any(len(t) for _, t, _ in wood + leaves):
            continue  # a prototype with nothing drawable (an empty slot): its placements are dropped
        frames[k] = (card_frame(wood, leaves), wood, leaves, path)
    # every branch section, for hanging each spray on its nearest limb
    sec_pos, sec_branch, sec_along = [], [], []
    for bi, b in enumerate(branches):
        n = len(b["sections"])
        for si, s in enumerate(b["sections"]):
            sec_pos.append(s[:3])
            sec_branch.append(bi)
            sec_along.append(si / max(n - 1, 1))
    sec_pos = np.array(sec_pos)
    leaves = []
    for i, k in enumerate(idx):
        if int(k) not in frames:
            continue
        f = frames[int(k)][0]
        stem, axis, normal, size = f["stem"], f["axis"], f["normal"], f["size"]
        m = to_np(xf[i]) @ base
        rot = m[:3, :3]
        scale = np.cbrt(abs(np.linalg.det(rot)))
        o = stem @ rot + m[3, :3]
        a = axis @ rot
        nrm = normal @ rot
        a /= np.linalg.norm(a)
        nrm /= np.linalg.norm(nrm)
        near = int(np.argmin(np.linalg.norm(sec_pos - o, axis=1)))
        leaves.append([*map(float, o.round(4)), *map(float, a.round(4)), *map(float, nrm.round(4)),
                       float(round(size * scale, 4)), sec_branch[near], float(round(sec_along[near], 3))])
    counts = np.bincount(idx, minlength=len(protos))
    lo = sec_pos.min(0)
    hi = np.maximum(sec_pos.max(0), np.array([leaf[:3] for leaf in leaves]).max(0)) if leaves else sec_pos.max(0)
    info = dict(branches=len(branches), sprays=len(leaves), joints=int(len(joint_pos)),
                height=float(hi[1]), width=float(max(hi[0] - lo[0], hi[2] - lo[2])),
                trunk_radius=float(branches[0]["sections"][0][6]) if branches else 0.0,
                prototype_use=counts.tolist())
    for b in branches:
        b.pop("chain", None)
    return dict(branches=branches, leaves=leaves), frames, counts, info


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--assets", required=True, type=Path, help="folder holding the Megaplants *_usd.zip downloads")
    ap.add_argument("--out", required=True, type=Path, help="converted output (stays on this machine, never in git)")
    ap.add_argument("--only", help="comma-separated species (beech,maple,...) for a quick look")
    args = ap.parse_args()
    args.out.mkdir(parents=True, exist_ok=True)
    only = set(args.only.split(",")) if args.only else None
    trees, credits, report = [], [], {}
    for name, spec in SPECIES.items():
        if only and name not in only:
            continue
        z = next((p for p in [args.assets / spec["zip"], *args.assets.glob(f"*/{spec['zip']}")] if p.exists()), None)
        if z is None:
            print(f"{name}: {spec['zip']} not in {args.assets} -- skipped")
            continue
        tmp = Path(tempfile.mkdtemp(prefix=f"fabtree_{name}_", dir=os.environ.get("FAB_TMP")))
        try:
            with zipfile.ZipFile(z) as f:
                f.extractall(tmp)
            files = sorted(p for p in tmp.rglob("*") if p.suffix.lower() in (".usd", ".usda", ".usdc")
                           and not any(w in p.stem.lower() for w in ("branches", "foliage")))
            variants = []
            for usd in files:
                try:
                    skel, frames, counts, info = convert_variant(usd)
                except SystemExit as e:
                    print(f"  {usd.name}: {e} -- skipped")
                    continue
                if info["sprays"] < 20:  # its twigs live in a file the download does not carry (a broken reference)
                    print(f"  {usd.name}: {info['sprays']} twigs -- skipped")
                    continue
                variants.append((info["height"], usd, skel, frames, counts, info))
            if not variants:
                continue
            tallest = max(v[0] for v in variants)
            # the widest crowns (per metre of height) first: they are the nearest to the stock trees' open-grown form
            variants = sorted([v for v in variants if v[0] >= MIN_VARIANT_SHARE * tallest],
                              key=lambda v: -v[5]["width"] / v[0])
            variants = variants[:MAX_VARIANTS]
            ratio = float(np.mean([v[5]["width"] / v[0] for v in variants]))
            names = []
            for k, (_, usd, skel, frames, counts, info) in enumerate(variants):
                out = f"{name}_{chr(65 + k)}.json"
                (args.out / out).write_text(json.dumps(skel, separators=(",", ":")))
                names.append(out)
                report[f"{name}_{chr(65 + k)}"] = dict(file=usd.name, **info)
                print(f"{name} {usd.name}: {info['height']:.1f} m tall, {info['width']:.1f} m wide, "
                      f"{info['branches']} branches from {info['joints']} joints, {info['sprays']} sprays, "
                      f"trunk r {info['trunk_radius']:.2f} m")
            # the card: the densest twig among those the tallest variant uses (a tenth of its placements or more)
            _, _, _, frames, counts, _ = variants[0]
            used = [k for k in frames if counts[k] >= 0.1 * max(counts[j] for j in frames)]
            k = max(used, key=lambda k: frames[k][0]["density"])
            frame, wood, leaves, path = frames[k]
            card = f"{name}_card.png"
            stats = draw_card(wood, leaves, frame, spec, args.out / card)
            report[f"{name}_card"] = dict(prototype=str(path).rsplit("/", 1)[-1], size_m=round(frame["size"], 3),
                                          density=round(frame["density"], 3), **stats)
            print(f"  card {card}: twig {str(path).rsplit('/', 1)[-1]}, {frame['size']:.2f} m square, "
                  f"{stats['coverage'] * 100:.0f} % covered, stem at {stats['anchor']} "
                  f"({stats['triangles']} triangles drawn)")
            for stock, (species, height, stock_ratio) in STOCK.items():
                if species != name:
                    continue
                spread = round(min(max(stock_ratio / ratio, 1.0), MAX_SPREAD), 3) if stock_ratio else 1.0
                trees.append(dict(name="fab_" + stock.replace(" ", "_"), source=f"data3d\\{stock}.p3d",
                                  height=height, spread=spread, preset=spec["preset"], card=card,
                                  anchor=stats["anchor"], bark=spec["bark"], skeletons=names, species=name))
            credits.append(dict(species=name, title=spec["title"], seller="Quixel Megaplants", url=spec["url"],
                                download=spec["zip"]))
        finally:
            shutil.rmtree(tmp, ignore_errors=True)
    (args.out / "trees.json").write_text(json.dumps(dict(trees=trees, credits=credits), indent=1))
    (args.out / "report.json").write_text(json.dumps(report, indent=1))
    print(f"{len(trees)} stock trees from {len(credits)} species -> {args.out}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
