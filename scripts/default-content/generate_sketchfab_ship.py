"""A Sketchfab warship's source data (export_sketchfab_ship.py) -> the battleship pack's model and config classes.

Build-time only. Reads content/default-packs/battleship/source/<ship>/ (mesh.npz, meta.json, the textures) and writes,
into --out: <ship>.p3d (three visual LODs, the helm view, geometry and fire geometry boxes, a roadway from the deck
height map, memory points for the turrets' battery, the boarding points, the helipad, the bridge eye, and the side's flag
mount), its textures as PNG for PAA encoding (listed in <ship>.textures.json) and <ship>.classes: the CfgVehicles class,
spliced into the pack's config.cpp by generate_battleship.py. Every class is the battleship (OP_Battleship) in another
hull: the same armour, guns, price and helm (owner, 2026-10-28: "the game needs to remain balanced").

Credits (CC-BY 4.0): "USS New Jersey BB-62" (https://skfb.ly/pBCoy) and "Kirov-class cruiser" (https://skfb.ly/pBNos)
by SB-129, http://creativecommons.org/licenses/by/4.0/.
"""

import argparse
import json
import math
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parent))
import generate_battleship as gb  # noqa: E402

SHIPS = {
    # class, what the commander is offered, its side (the flag it flies empty: 1 the US, 0 the Soviet)
    "newjersey": dict(cls="OP_NewJersey", name="Iowa-class battleship (New Jersey)", side=1),
    "kirov": dict(cls="OP_Kirov", name="Kirov-class battlecruiser", side=0,
                  # her 100 mm mounts (AK-100) fire far faster than a battleship's 16-inch guns
                  extra="\t\tbatteryReload = 4;\n"),
}

# per visual level: hull triangles smaller than this (m) are left out
FAR_MIN_SIZE = (0.0, 0.25, 0.8)

# --auto-lod (MESHLET stage 1, opt-in until the owner has seen it): levels 1 and 2 simplified by
# engine/MeshletLod (meshoptimizer) from the full mesh instead of cut from it. Per level: the target
# fraction of each part's triangles and the error cap in metres (the level stops reducing there);
# pieces smaller than the error (rails, vents, ladders) are pruned, and hard (normal-only) edges may
# collapse while UV seams stay. Turret and gun selections and each texture are separate partitions
# whose borders never move. Measured on the New Jersey (2026-10-31): 22.5k -> 13.2k / 8.2k triangles
# where the cut-from-the-full-mesh ladder has 18.4k / 13.3k.
AUTO_LOD_LEVELS = ((0.35, 0.15), (0.12, 0.6))
AUTO_LOD_WEIGHTS = ("--normal-weight", "0.1", "--uv-weight", "1")


def part_of(key):
    p = (key >> 8) & 0xFF
    return p - 256 if p >= 128 else p


def auto_lod(arr, tool, sidecar=None):
    """Level 0 of the source arrays -> {pos1.., pos2..}: the MeshletLod chain, in visual_lod's array layout."""
    pos = arr["pos0"].astype(np.float32).reshape(-1, 3)
    nor = arr["nrm0"].astype(np.float32).reshape(-1, 3)
    uv = arr["uv0"].astype(np.float32).reshape(-1, 2)
    n = len(arr["pos0"])
    verts = np.concatenate([pos, nor, uv], axis=1).astype(np.float32)
    # partition key: the part (hull 0, turret t, its guns 10+t: the battery's selections) and the texture
    keys = ((arr["part0"].astype(np.int64) & 0xFF) << 8 | arr["img0"].astype(np.int64)).astype(np.uint32)
    with tempfile.TemporaryDirectory() as tmp:
        src, out = Path(tmp) / "mesh.opmi", Path(tmp) / "lods.opml"
        src.write_bytes(b"OPMI" + struct.pack("<III", 1, len(verts), n) + verts.tobytes() +
                        np.arange(n * 3, dtype=np.uint32).tobytes() + keys.tobytes())
        cmd = [str(tool), "--in", str(src), "--out-levels", str(out),
               "--levels", ",".join(f"{r}:{e}:permissive" for r, e in AUTO_LOD_LEVELS), *AUTO_LOD_WEIGHTS]
        if sidecar:
            cmd += ["--sidecar", str(sidecar), "--resolution", "1", "--check"]
        report = json.loads(subprocess.run(cmd, check=True, capture_output=True, text=True).stdout)
        data = out.read_bytes()
    assert data[:4] == b"OPML", "MeshletLod wrote no level file"
    count = struct.unpack_from("<I", data, 8)[0]
    off, levels = 12, {}
    for level in range(1, count + 1):
        _error, tris = struct.unpack_from("<fI", data, off)
        off += 8
        idx = np.frombuffer(data, np.uint32, tris * 3, off).astype(np.int64)
        off += tris * 12
        k = np.frombuffer(data, np.uint32, tris, off)
        off += tris * 4
        levels[f"pos{level}"] = pos[idx].reshape(-1, 3, 3)
        levels[f"nrm{level}"] = nor[idx].reshape(-1, 3, 3)
        levels[f"uv{level}"] = uv[idx].reshape(-1, 3, 2)
        levels[f"img{level}"] = (k & 0xFF).astype(np.uint8)
        levels[f"part{level}"] = np.array([part_of(int(v)) for v in k], dtype=np.int8)
    return levels, report


def masthead(arr):
    """Where the flag flies: on the tallest mast, its top half a metre under the mast's, at the mast itself (the points within a metre
    of the model's highest). The flag model is the cloth alone, hung from the proxy's point: placed by eye, the New
    Jersey's flew 9 m forward of her mast, in the air."""
    p = arr["pos0"].reshape(-1, 3).astype(np.float64)
    top = p[:, 1].max()
    head = p[p[:, 1] > top - 1.0]
    return np.array([float(np.median(head[:, 0])), float(top - 0.5 - gb.FLAG_HEIGHT), float(np.median(head[:, 2]))])


def visual_lod(arr, level, meta, textures, eye=None, min_size=0.0):
    lod = gb.Lod()
    pts = {}
    nrm = {}

    def point(p, part):
        # one vertex per place AND part: a corner the hull, a turret's house, its guns or a radar share would be moved
        # by each of their animations, the last winning, and the faces of the others stretched to it (owner,
        # 2026-10-31: "moving the shipps canon glitches the nearest canon barrels": a dark wedge from the first
        # turret's roof to the second's guns)
        key = (int(part),) + tuple(np.round(p, 3))
        if key not in pts:
            pts[key] = lod.point(p)
        return pts[key]

    def normal(n):
        key = tuple(np.round(n, 2))
        if key not in nrm:
            nrm[key] = lod.normal(n)
        return nrm[key]

    pos, nor, uv = arr[f"pos{level}"], arr[f"nrm{level}"].astype(np.float64), arr[f"uv{level}"]
    img, part = arr[f"img{level}"], arr[f"part{level}"]
    for i in range(len(pos)):
        a = pos[i].astype(np.float64)
        # the far level leaves out the hull's small fittings (rails, vents, ladders): its outline stays whole
        if min_size and part[i] == 0 and np.ptp(a, axis=0).max() < min_size:
            continue
        # degenerate after the reduction: dropped
        if np.linalg.norm(np.cross(a[1] - a[0], a[2] - a[0])) < 1e-6:
            continue
        ids = [point(p, part[i]) for p in a]
        if len(set(ids)) < 3:
            continue
        ns = [normal(n if np.linalg.norm(n) > 1e-3 else np.cross(a[1] - a[0], a[2] - a[0])) for n in nor[i]]
        uvs = [(float(u), 1.0 - float(v)) for u, v in uv[i]]  # (the GLB's v runs up; the engine's down)
        lod.faces.append((ids, ns, uvs, textures[int(img[i])]))
        t = int(part[i])
        if t >= 20:
            lod.select((f"op_radar_{t - 20}",), ids, [len(lod.faces) - 1])  # a radar antenna (Ship radars)
        elif t:
            names = (f"op_turret_{t % 10}",) + ((f"op_guns_{t % 10}",) if t >= 10 else ())
            lod.select(names, ids, [len(lod.faces) - 1])
    # the side's flag (Ship::GetShownFlagTexture; proxy:flag_alone_big.01 as the retail LST names it), its frame the
    # ship's (see generate_battleship.flag_proxy)
    at = masthead(arr)  # (the flag's hoist is the proxy's point: generate_battleship.FLAG_AT)
    ids = [lod.point(at), lod.point(at - np.array([0.0, 0.0, 0.1])), lod.point(at + np.array([0.0, 0.2, 0.0]))]
    k = lod.normal((0, 1, 0))
    lod.faces.append((ids, [k, k, k], [(0, 0)] * 3, ""))
    lod.select((gb.FLAG_PROXY,), ids, [len(lod.faces) - 1])
    if eye is not None:
        lod.select(("pilot",), [lod.point(eye)], [])
    return lod


def deck_height(grid, x, z):
    """The deck height map at (x, z), engine metres, or None off the ship."""
    i = int(round((z - grid["z0"]) / grid["dz"]))
    j = int(round((x - grid["x0"]) / grid["dx"]))
    rows = grid["heights"]
    if 0 <= i < len(rows) and 0 <= j < len(rows[i]):
        return rows[i][j]
    return None


def deck_level(meta):
    """The weather deck's height amidships: the most common height of the map's middle third."""
    hs = [h for row in meta["grid"]["heights"][len(meta["grid"]["heights"]) // 3: 2 * len(meta["grid"]["heights"]) // 3]
          for h in row if h is not None]
    hist, edges = np.histogram(hs, bins=60)
    return float(edges[hist.argmax()] + (edges[1] - edges[0]) / 2)


def boxes(meta):
    """Convex boxes: the hull in 16 m segments (waterline beam, keel to deck), the houses above the deck in the same
    segments, and each turret."""
    out = []
    secs = meta["sections"]
    grid = meta["grid"]
    deck = deck_level(meta)
    for k0 in range(0, len(secs), 4):
        seg = secs[k0:k0 + 4]
        z0, z1 = min(s["z"] for s in seg) - 2.0, max(s["z"] for s in seg) + 2.0
        hw = max(min(s["half_waterline"] or s["half"] for s in seg) * 0.95, 0.8)
        keel = max(s["keel"] for s in seg)
        rows = [r for i, r in enumerate(grid["heights"]) if z0 <= grid["z0"] + i * grid["dz"] <= z1]
        edge = [h for r in rows for j, h in enumerate(r) if h is not None and abs(grid["x0"] + j * grid["dx"]) < hw]
        top = float(np.percentile(edge, 15)) if edge else deck
        out.append(("hull", (-hw, keel, z0), (hw, top, z1)))
        # the houses over the deck, a box to every 4 m of it that holds any, fitted to what stands there (not the
        # turrets: they have their own) and reaching a metre down into the hull. One box to 16 m, standing on the deck,
        # took in open deck by the turrets and the superstructure, and a man walking there was inside it: the nearest
        # way out of it was down, and it pushed him down through her deck (the New Jersey's quarterdeck)
        for b0 in np.arange(z0, z1, 4.0):
            cells = [(grid["x0"] + j * grid["dx"], grid["z0"] + i * grid["dz"], h)
                     for i, r in enumerate(grid["heights"]) if b0 <= grid["z0"] + i * grid["dz"] < min(b0 + 4.0, z1)
                     for j, h in enumerate(r) if h is not None and h > top + 2.5]
            cells = [c for c in cells if not any(math.hypot(c[0] - t["pivot"][0], c[1] - t["pivot"][2]) < t["radius"] + 1.0
                                                 for t in meta["turrets"])]
            if len(cells) > 1:
                xs = [c[0] for c in cells]
                out.append(("house", (min(xs) - 1.0, top - 1.0, b0), (max(xs) + 1.0,
                            float(np.percentile([c[2] for c in cells], 60)), min(b0 + 4.0, z1))))
    for t in meta["turrets"]:
        p, r = t["pivot"], t["radius"]
        # down into the hull: a box standing just over the deck pushed a man who walked into it down through the deck
        out.append(("turret", (p[0] - r, p[1] - 2.0, p[2] - r), (p[0] + r, t["top"], p[2] + r)))
    return out, deck


def roadway(meta):
    """The deck height map as walkable quads (both windings), where four neighbouring heights lie within 0.6 m, or flat
    on the lowest of them where two or more do."""
    lod = gb.Lod()
    k = lod.normal((0, 1, 0))
    g = meta["grid"]
    rows = g["heights"]

    def quad(q):
        base = len(lod.points)
        for p in q:
            lod.point(p)
        for tri in ((0, 1, 2), (0, 2, 3), (0, 2, 1), (0, 3, 2)):
            lod.faces.append(([base + n for n in tri], [k, k, k], [(0, 0)] * 3, ""))

    for i in range(len(rows) - 1):
        for j in range(len(rows[i]) - 1):
            hs = [rows[i][j], rows[i][j + 1], rows[i + 1][j + 1], rows[i + 1][j]]
            if any(h is None for h in hs):
                continue
            if max(hs) - min(hs) > 0.6:
                # a fitting (a bitt, a vent) on a corner: the deck under it, flat, if two corners or more lie on it.
                # Left out, it was a 2 m hole a man fell through (the New Jersey's quarterdeck, 70 m aft)
                low = min(hs)
                if sum(1 for h in hs if h - low <= 0.6) < 2:
                    continue
                hs = [low] * 4
            xs = [g["x0"] + j * g["dx"], g["x0"] + (j + 1) * g["dx"]]
            zs = [g["z0"] + i * g["dz"], g["z0"] + (i + 1) * g["dz"]]
            quad([(xs[0], hs[0], zs[0]), (xs[1], hs[1], zs[0]), (xs[1], hs[2], zs[1]), (xs[0], hs[3], zs[1])])
    # the deck's edges, 1.5 m out at their own height: the map is sampled every 2 m and the last sample inboard
    # of her side stops up to 2 m short of it, where a man walking by the edge fell through the deck he could see
    # (the New Jersey abreast turret 1)
    def get(i, j):
        return rows[i][j] if 0 <= i < len(rows) and 0 <= j < len(rows[i]) else None

    half = 0.75
    for i in range(len(rows) - 1):
        for j in range(len(rows[i])):
            a, b = get(i, j), get(i + 1, j)
            if a is None or b is None or abs(a - b) > 0.6:
                continue
            x = g["x0"] + j * g["dx"]
            zs = [g["z0"] + i * g["dz"], g["z0"] + (i + 1) * g["dz"]]
            for step in (1, -1):
                if get(i, j + step) is None or get(i + 1, j + step) is None:
                    x1 = x + step * half * g["dx"]
                    quad([(x, a, zs[0]), (x1, a, zs[0]), (x1, b, zs[1]), (x, b, zs[1])])
    for i in range(len(rows)):
        for j in range(len(rows[i]) - 1):
            a, b = get(i, j), get(i, j + 1)
            if a is None or b is None or abs(a - b) > 0.6:
                continue
            z = g["z0"] + i * g["dz"]
            xs = [g["x0"] + j * g["dx"], g["x0"] + (j + 1) * g["dx"]]
            for step in (1, -1):
                if get(i + step, j) is None or get(i + step, j + 1) is None:
                    z1 = z + step * half * g["dz"]
                    quad([(xs[0], a, z), (xs[1], b, z), (xs[1], b, z1), (xs[0], a, z1)])
    return lod


def memory(meta, deck, bx):
    lod = gb.Lod()
    named = {"pilot": [meta["eye"]]}
    for n, t in enumerate(meta["turrets"], 1):
        p = t["pivot"]
        named[f"op_turret_{n}_axis"] = [p, [p[0], p[1] + 3.0, p[2]]]
        named[f"op_guns_{n}_axis"] = [[p[0] - 2.5, t["trunnion_y"], t["trunnion"]], [p[0] + 2.5, t["trunnion_y"], t["trunnion"]]]
        for g, gun in enumerate(t["guns"], 1):
            named[f"op_muzzle_{n}_{g}"] = [gun["muzzle"]]
            named[f"op_breech_{n}_{g}"] = [gun["breech"]]
    for r, radar in enumerate(meta.get("radars", []), 1):
        named[f"op_radar_{r}_axis"] = [radar["base"], radar["top"]]
    first = meta["turrets"][0]
    if first["guns"]:
        named["osa veze"] = named["op_turret_1_axis"]
        named["osa hlavne"] = named["op_guns_1_axis"]
        named["usti hlavne"] = [first["guns"][0]["muzzle"]]
        named["konec hlavne"] = [first["guns"][0]["breech"]]
    # the helipad, on the deck there
    hx, _, hz = meta["helipad"]
    h = deck_height(meta["grid"], hx, hz)
    named["op_helipad"] = [[hx, h if h is not None else deck, hz]]
    # boarding and stepping off the helm: open main deck, clear of every box by 1.5 m (a man set down against the
    # superstructure was pushed out over the side: the New Jersey's deck edge beside her bridge), nearest the bridge
    # for the helm and nearest the helipad for the passengers, one on each side
    g = meta["grid"]
    rows = g["heights"]
    open_deck = []
    for i in range(1, len(rows) - 1):
        for j in range(1, len(rows[i]) - 1):
            h = rows[i][j]
            if h is None or abs(h - deck) > 1.0:
                continue
            ring = [rows[i + di][j + dj] for di in (-1, 0, 1) for dj in (-1, 0, 1)]
            if any(r is None or abs(r - h) > 0.3 for r in ring):
                continue
            x, z = g["x0"] + j * g["dx"], g["z0"] + i * g["dz"]
            if any(lo[0] - 1.5 < x < hi[0] + 1.5 and lo[2] - 1.5 < z < hi[2] + 1.5 for kind, lo, hi in bx if kind != "hull"):
                continue
            open_deck.append((x, h, z))

    def nearest(z_want):
        out = []
        for side in (-1, 1):
            pts = [p for p in open_deck if p[0] * side > 0.5]
            if pts:
                out.append(list(min(pts, key=lambda p: abs(p[2] - z_want) + 0.1 * abs(abs(p[0]) - 4.0))))
        return out
    named["pos driver"] = nearest(meta["eye"][2])
    named["pos cargo"] = nearest(hz + 14.0 * (1 if hz < 0 else -1))
    print(" ", meta["ship"], "helm steps off at", [[round(v, 1) for v in p] for p in named["pos driver"]],
          "passengers at", [[round(v, 1) for v in p] for p in named["pos cargo"]])
    for name, pts in named.items():
        ids = [lod.point(p) for p in pts]
        lod.select((name,), ids, [])
    return lod


def whole_barrels(arr, meta, report=None):
    """Give each gun its whole barrel. The exporter took a turret's guns from a box in front of it and its house from a
    circle about it, and laid the guns it took level: the New Jersey's second turret, firing over the first, kept 6 m
    of its barrels, and their last 5 m stayed in the first turret's house, raised as the model has them, and turned
    with it (owner, 2026-10-31: "moving the shipps canon glitches the nearest canon barrels"). Here a house's faces on
    a line from a gun's muzzle, raised by the angle that finds the most of them, are laid down onto the gun's bore and
    made the gun's, and the muzzle point moves out to the barrel's end. Every level of the mesh is mended alike."""
    arr = {k: arr[k] for k in arr.files} if hasattr(arr, "files") else dict(arr)
    up = np.array([0.0, 1.0, 0.0])
    for t, tur in enumerate(meta["turrets"], 1):
        for gun in tur["guns"]:
            b = np.asarray(gun["breech"], dtype=np.float64)
            mz = np.asarray(gun["muzzle"], dtype=np.float64)
            d = (mz - b) / np.linalg.norm(mz - b)

            def tube(level, phi):
                c = arr[f"pos{level}"].reshape(-1, 3, 3).astype(np.float64).mean(axis=1)
                raised = d * np.cos(phi) + up * np.sin(phi)
                r = c - mz
                along = r @ raised
                off = np.linalg.norm(r - np.outer(along, raised), axis=1)
                part = arr[f"part{level}"]
                return (part >= 1) & (part <= 9) & (along > -0.2) & (along < 9.0) & (off < 0.6), along

            # the tip's angle: the one that puts the most house faces on its line (none under 10 faces: no stray tip;
            # under 8 degrees the line runs along the house's own roof)
            count, phi = max((int(tube(0, np.radians(a))[0].sum()), np.radians(a)) for a in range(8, 41))
            if count < 10:
                continue
            axis = np.cross(d, up)
            axis /= np.linalg.norm(axis)
            # turn the tip down by phi about the muzzle (Rodrigues about `axis`, the trunnion's direction)
            k = np.array([[0, -axis[2], axis[1]], [axis[2], 0, -axis[0]], [-axis[1], axis[0], 0]])
            rot = np.eye(3) + np.sin(-phi) * k + (1 - np.cos(-phi)) * (k @ k)
            end = float(np.linalg.norm(mz - b))
            for level in range(10):
                if f"pos{level}" not in arr:
                    break
                sel, along = tube(level, phi)
                pos = arr[f"pos{level}"].copy()
                nrm = arr[f"nrm{level}"].copy()
                part = arr[f"part{level}"].copy()
                pos[sel] = ((pos[sel].astype(np.float64) - mz) @ rot.T + mz).astype(pos.dtype)
                nrm[sel] = (nrm[sel].astype(np.float64) @ rot.T).astype(nrm.dtype)
                part[sel] = 10 + t
                arr[f"pos{level}"], arr[f"nrm{level}"], arr[f"part{level}"] = pos, nrm, part
                if level == 0:
                    end += float(along[sel].max())
                    if report is not None:
                        report.append(f"turret {t}: {int(sel.sum())} faces of a barrel's tip laid down "
                                      f"{np.degrees(phi):.0f} deg and given back, barrel now {end:.1f} m")
            gun["muzzle"] = (b + d * end).tolist()
    return arr


def build(src, key, tool=None, sidecar=None):
    meta = json.loads((src / "meta.json").read_text())
    mended = []
    arr = whole_barrels(np.load(src / "mesh.npz"), meta, mended)
    for line in mended:
        print(f"{key}: {line}")
    textures = [f"{gb.PREFIX}\\{t['name']}.paa" for t in meta["textures"]]
    lods = []
    if tool:
        # MESHLET stage 1 (--auto-lod): meshoptimizer simplification that keeps every part and texture border
        simplified, report = auto_lod(arr, tool, sidecar)
        print(f"{key}: auto-LOD {json.dumps(report)}")
        levels = {k: arr[k] for k in arr if k.endswith("0")}
        levels.update(simplified)
        for level, res in enumerate(gb.VISUAL_RES):
            lods.append((visual_lod(levels, level, meta, textures), res, {}))
    else:
        # every level is cut from the full mesh: Blender's decimation of these hulls (hundreds of loose pieces, not
        # one closed shell) tore them into shards that read as see-through from a few hundred metres
        for level, res in enumerate(gb.VISUAL_RES):
            lods.append((visual_lod(arr, 0, meta, textures, min_size=FAR_MIN_SIZE[level]), res, {}))
    lods.append((visual_lod(arr, 0, meta, textures, eye=np.array(meta["eye"])), gb.RES_VIEW_PILOT, {}))
    bx, deck = boxes(meta)
    geo = gb.box_lod(bx)
    com = gb.to_file((0.0, meta["draft"] - 0.5, 0.0))
    mass = gb.solve_masses([gb.to_file(p) for p in geo.points], gb.MASS, com)
    lods.append((geo, gb.RES_GEOMETRY, dict(mass=list(mass), properties=[("class", "vehicle"), ("map", "")])))
    lods.append((gb.box_lod(bx), gb.RES_FIRE, {}))
    lods.append((roadway(meta), gb.RES_ROADWAY, {}))
    lods.append((memory(meta, deck, bx), gb.RES_MEMORY, {}))
    allp = np.array([gb.to_file(p) for lod, _, _ in lods for p in lod.points])
    centre = (allp.min(axis=0) + allp.max(axis=0)) * 0.5
    blobs = [gb.lod_bytes(lod, res, centre, **kw) for lod, res, kw in lods]
    data = b"MLOD" + bytes([1, 1, 0, 0]) + gb.struct.pack("<I", len(blobs)) + b"".join(blobs)
    counts = [len(lod.faces) for lod, _, _ in lods[:3]]
    return data, meta, counts, len(bx), deck


def classes(key, meta):
    s = SHIPS[key]
    half_beam = max(sec["half"] for sec in meta["sections"])
    return f"""	// {s['name']}: a Sketchfab model (CC-BY 4.0, by SB-129; see the pack's README), the battleship's guns,
	// armour, price and helm in its hull (generate_sketchfab_ship.py)
	class {s['cls']}: {gb.CLASS}
	{{
		displayName = "{s['name']}";
		model = "\\{gb.PREFIX}\\{key}";
		side = {s['side']};
		opDraft = {meta['draft']:.2f};
		opHalfLength = {meta['length'] / 2:.1f};
		opHalfBeam = {half_beam:.1f};
		extCameraPosition[] = {{0, {meta['length'] * 0.17:.0f}, {-meta['length'] * 0.7:.0f}}};
{s.get('extra', '')}	}};
"""


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--source", type=Path, required=True, help="content/default-packs/battleship/source")
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--auto-lod", type=Path, default=None, metavar="OpenPoseidonMeshletLod.exe",
                        help="opt-in: levels 1-2 from the MeshletLod simplifier, plus a <ship>.clod cluster sidecar")
    parser.add_argument("--only", default=None, help="build one ship")
    args = parser.parse_args()
    args.out.mkdir(parents=True, exist_ok=True)
    for key in SHIPS:
        src = args.source / key
        if not (src / "meta.json").exists() or (args.only and key != args.only):
            continue
        data, meta, counts, nboxes, deck = build(src, key, args.auto_lod,
                                                 args.out / f"{key}.clod" if args.auto_lod else None)
        (args.out / f"{key}.p3d").write_bytes(data)
        listed = {"DXT1": [], "DXT5": []}
        for t in meta["textures"]:
            (args.out / f"{t['name']}.png").write_bytes((src / f"{t['name']}.png").read_bytes())
            listed["DXT5" if t["alpha"] else "DXT1"].append(t["name"])
        (args.out / f"{key}.textures.json").write_text(json.dumps(listed, indent=1))
        (args.out / f"{key}.classes").write_text(classes(key, meta), newline="\n")
        print(f"{key}.p3d: visual LOD faces {counts}, {nboxes} collision boxes, deck {deck:.1f} m, draft {meta['draft']:.2f} m, "
              f"{meta['length']:.0f} m long")


if __name__ == "__main__":
    main()
