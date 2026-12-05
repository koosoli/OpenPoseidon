"""Turn a Sketchfab plane (glTF) into the planes pack's source data. Run once per plane in Blender:

    blender --background --factory-startup --python scripts/default-content/export_sketchfab_plane.py -- <plane> <out dir>

<plane> is a key of PLANES (owner, 2026-11-01: "lets try the plane"); credits in content/default-packs/planes/README.md
and CREDITS.md:

* a10: "A-10C Thunderbolt II" (https://sketchfab.com/3d-models/a-10c-thunderbolt-ii-687b5c82dec9468c95f569378cedf909)
  by VTX, CC BY-NC-SA 4.0 -- its description names KoifDiscord's "A-10C 6x GBU-10 1x Litening II War Thunder" upload as
  a source; the owner took the licence as given (2026-11-01: "i take its license as proof to us that it is fair game").
  Its landing gear (the model is in flight, its wheels up in their pods) from "A-10 Thunderbolt II - Free"
  (https://sketchfab.com/3d-models/a-10-thunderbolt-ii-free-f297968397534b59bd41fe989497ffcb) by bohmerang, CC BY-NC-SA
  4.0. Not for commercial use: no sponsor builds.

What it does: drops what the game hangs on the plane itself (the model's bombs and targeting pod), fits the gear of the
second model under the first's gear pods, gives every face the retail model's part it moves with -- the split ailerons
(upper and lower halves), the flaps, the elevators, the rudders, the three gear legs -- by where it lies, scales it to
the real plane and puts it in the retail model's frame (forward -z, up +y, the left wing +x, its wheels on the retail
ground), measures each part's hinge line, and writes <out>/mesh.npz (per level: corners, normals, uvs, material, part),
meta.json (parts, textures, the memory points it moves, the land contact) and per material its base colour and, where
the model has one, its normal map as <name>_nohq.png (the engine's sibling normal map: G = y, B = z, A = x, DirectX's y).
"""

import json
import math
import os
import sys

import bmesh
import bpy
import numpy as np
from mathutils import Matrix

HULL = 0
# the retail A-10's animated selections (Airplane.cpp: AirplaneType::InitShape) and their part codes
PARTS = {1: "lkh klapka", 2: "lkd klapka", 3: "pkh klapka", 4: "pkd klapka", 5: "ls klapka", 6: "ps klapka",
         7: "leva vejskovka", 8: "prava vejskovka", 9: "leva smerovka", 10: "prava smerovka",
         11: "levy kolo", 12: "pravy kolo", 13: "predni kolo"}
DROP = 99

PLANES = {
    # The A-10C's frame (glTF -> Blender): forward -y, up +z, the left wing +x; 9 % over the real size.
    "a10": dict(
        gltf="D:/OpenPoseidonAssets/sketchfab/a10c_vtx/scene.gltf",
        gear_gltf="D:/OpenPoseidonAssets/sketchfab/a10_bohmerang/scene.gltf",
        gear_object="A-10-landingOn_6",          # the second model's gear, extended
        # the second model's frame onto the first's: forward +x, the left wing +y, decimetres; matched on the main
        # gear's track (2.78 m from the middle, the first's pods 3.03), and the fins' tops
        gear_map=dict(scale=0.109, z=-1.25),
        drop=["Object_16",                                                               # its inside: ribs and frames
              # (invisible from outside -- 9 pixels of a whole view -- they came through the far levels' skin)
              "Object_6", "Object_8", "Object_12", "Object_14", "Object_18",            # the targeting pod
              "Object_28", "Object_30", "Object_32", "Object_34", "Object_36",          # the bombs
              "Object_58", "Object_60", "Object_62"],                                    # its own wheels, up
        scale=0.918,                               # 17.53 m span, 16.26 m long: the A-10's
        # boxes in the first's frame (x across, y back, z up): (part left, part right), |x| from-to, y from-to, z
        surfaces=[
            ("aileron", (1, 2, 3, 4), (5.38, 8.66), (0.84, 2.4), (-1.3, -0.1)),
            ("flap", (5, 6), (1.05, 5.35), (0.93, 2.3), (-1.25, -0.65)),
            ("elevator", (7, 8), (0.36, 3.05), (7.6, 8.4), (-1.2, -0.75)),
            ("rudder", (9, 10), (2.95, 3.32), (7.55, 8.4), (-1.65, 1.7)),
        ],
        # the retail model (data3d\\a10.p3d): its middle along z, its wheels' ground
        retail_mid_z=0.04, retail_ground=-2.634,
        # (the far levels welded and their small pieces dropped before reducing, far_detail: reduced as they were,
        # 2.5 % to 0.6 %, the wings tore into spikes and the fuselage went -- owner, 2026-11-01: "from a distance the
        # flying planes do not render fully and become shoppy")
        levels=(1.0, 0.45, 0.22, 0.1, 0.05, 0.03, 0.02),
        far_detail={3: 0.15, 4: 0.35, 5: 0.6, 6: 0.9},  # level: the smallest piece kept (its box's diagonal, m)
        resolutions=(0.8, 1.5, 2.0, 4.0, 7.0, 11.0, 15.0)),
}


def classify(plane, c, n, gear):
    """A face's part from its centre and normal (the first's frame)."""
    if gear:
        if abs(c.x) < 1.2:
            return 13
        return 11 if c.x > 0 else 12
    for kind, codes, xs, ys, zs in plane["surfaces"]:
        if xs[0] <= abs(c.x) <= xs[1] and ys[0] <= c.y <= ys[1] and zs[0] <= c.z <= zs[1]:
            left = c.x > 0
            if kind == "aileron":  # the split aileron: its upper and lower halves open apart (a speed brake)
                up = n.z >= 0
                return (codes[0] if up else codes[1]) if left else (codes[2] if up else codes[3])
            return codes[0] if left else codes[1]
    return HULL


def main():
    argv = sys.argv[sys.argv.index("--") + 1:]
    key, out = argv[0], os.path.abspath(argv[1])
    plane = PLANES[key]
    os.makedirs(out, exist_ok=True)
    bpy.ops.wm.read_factory_settings(use_empty=True)

    # the gear first: the second model's extended gear, into the first's frame
    bpy.ops.import_scene.gltf(filepath=plane["gear_gltf"])
    bpy.context.view_layer.update()
    gear_parent = bpy.data.objects[plane["gear_object"]]
    gear_meshes = [o for o in gear_parent.children_recursive if o.type == 'MESH']
    gm = plane["gear_map"]
    # forward +x -> -y, left +y -> +x, up z -> z
    to_first = Matrix(((0, gm["scale"], 0, 0), (-gm["scale"], 0, 0, 0), (0, 0, gm["scale"], gm["z"]), (0, 0, 0, 1)))
    gear_data = []
    for o in gear_meshes:
        tmp = bmesh.new()
        tmp.from_mesh(o.data)
        tmp.transform(to_first @ o.matrix_world)
        gear_data.append((o, tmp))
    for o in [o for o in bpy.context.scene.objects]:
        if o.type == 'MESH' and o not in gear_meshes:
            bpy.data.objects.remove(o, do_unlink=True)

    bpy.ops.import_scene.gltf(filepath=plane["gltf"])
    bpy.context.view_layer.update()
    first = [o for o in bpy.context.scene.objects if o.type == 'MESH' and o not in gear_meshes
             and o.name not in plane["drop"]]

    materials = []
    bm = bmesh.new()
    part_layer = bm.faces.layers.int.new("part")
    uv_out = bm.loops.layers.uv.new("uv")

    def add(tmp, mats, gear):
        uv_in = tmp.loops.layers.uv.active
        vmap = {}
        for f in tmp.faces:
            c = f.calc_center_median()
            part = classify(plane, c, f.normal, gear)
            vs = []
            for v in f.verts:
                if v.index not in vmap:
                    vmap[v.index] = bm.verts.new(v.co)
                vs.append(vmap[v.index])
            try:
                nf = bm.faces.new(vs)
            except ValueError:
                continue
            m = mats[f.material_index] if f.material_index < len(mats) else None
            if m not in materials:
                materials.append(m)
            nf.material_index = materials.index(m)
            nf[part_layer] = part
            for a, b in zip(nf.loops, f.loops):
                a[uv_out].uv = b[uv_in].uv if uv_in else (0.0, 0.0)

    for o in first:
        tmp = bmesh.new()
        tmp.from_mesh(o.data)
        tmp.transform(o.matrix_world)
        add(tmp, [s.material for s in o.material_slots], False)
        tmp.free()
    for o, tmp in gear_data:
        add(tmp, [s.material for s in o.material_slots], True)
        tmp.free()
    bmesh.ops.triangulate(bm, faces=bm.faces)
    parts = sorted({f[part_layer] for f in bm.faces})
    counts = {p: sum(1 for f in bm.faces if f[part_layer] == p) for p in parts}
    print("parts", counts)

    # ---- the frame: the first's centre along its length on the retail model's, its wheels on the retail ground
    P = np.array([v.co[:] for v in bm.verts])
    gear_pts = np.array([v.co[:] for f in bm.faces if f[part_layer] in (11, 12, 13) for v in f.verts])
    ground = float(gear_pts[:, 2].min()) if len(gear_pts) else float(P[:, 2].min())
    hull_pts = np.array([v.co[:] for f in bm.faces if f[part_layer] == HULL for v in f.verts])
    mid_y = float((hull_pts[:, 1].min() + hull_pts[:, 1].max()) / 2)
    s = plane["scale"]

    def to_file(p):
        p = np.asarray(p, dtype=np.float64)
        return np.stack([s * p[..., 0], s * (p[..., 2] - ground) + plane["retail_ground"],
                         s * (p[..., 1] - mid_y) + plane["retail_mid_z"]], axis=-1)

    # ---- the hinges: each surface's leading edge, at its two ends; each gear leg's top
    hinges = {}
    for p in parts:
        if p == HULL or p == DROP:
            continue
        q = to_file(np.array([v.co[:] for f in bm.faces if f[part_layer] == p for v in f.verts]))
        if p >= 11:
            top = q[q[:, 1] > q[:, 1].max() - 0.15]
            hinges[PARTS[p]] = [top.mean(axis=0).tolist()]
            continue
        vertical = p in (9, 10)
        along = 1 if vertical else 0  # the hinge runs up a fin, across a wing
        lo, hi = q[:, along].min(), q[:, along].max()
        ends = []
        for t in (lo, hi):
            band = q[np.abs(q[:, along] - t) < max(0.1 * (hi - lo), 0.05)]
            lead = band[band[:, 2] < band[:, 2].min() + 0.03]  # forward is -z: the leading edge
            ends.append(lead.mean(axis=0).tolist())
        hinges[PARTS[p]] = ends
    print("hinges", json.dumps({k: np.round(v, 3).tolist() for k, v in hinges.items()}))

    # ---- one object per part, reduced on its own
    objs = {}
    for p in parts:
        if p == DROP:
            continue
        b2 = bm.copy()
        bmesh.ops.delete(b2, geom=[f for f in b2.faces if f[b2.faces.layers.int["part"]] != p], context='FACES')
        me = bpy.data.meshes.new(f"part{p}")
        b2.to_mesh(me)
        b2.free()
        ob = bpy.data.objects.new(f"part{p}", me)
        bpy.context.scene.collection.objects.link(ob)
        for m in materials:
            ob.data.materials.append(m)
        objs[p] = ob
    bm.free()
    for o in list(bpy.context.scene.objects):
        if o.type == 'MESH' and not o.name.startswith("part"):
            bpy.data.objects.remove(o, do_unlink=True)

    arrays = {}
    for level, share in enumerate(plane["levels"]):
        pos, nrm, uvs, img, prt = [], [], [], [], []
        for p, ob in objs.items():
            src = ob.copy()
            src.data = ob.data.copy()
            bpy.context.scene.collection.objects.link(src)
            keep = share if p == HULL else min(1.0, share * 2.0)  # (moving parts keep more: their edges show)
            smallest = plane.get("far_detail", {}).get(level)
            if smallest:
                # weld the seams (unwelded, the reducer tore holes along them) and drop the small pieces -- rivets,
                # antennas, latches -- before reducing what is left to the level's share of the whole
                before = len(src.data.polygons)
                b3 = bmesh.new()
                b3.from_mesh(src.data)
                bmesh.ops.remove_doubles(b3, verts=b3.verts, dist=0.004)
                b3.faces.ensure_lookup_table()
                seen, gone = set(), []
                for f0 in b3.faces:
                    if f0.index in seen:
                        continue
                    isl, stack = [], [f0]
                    seen.add(f0.index)
                    while stack:
                        g = stack.pop()
                        isl.append(g)
                        for e in g.edges:
                            for h in e.link_faces:
                                if h.index not in seen:
                                    seen.add(h.index)
                                    stack.append(h)
                    co = np.array([v.co[:] for g in isl for v in g.verts])
                    if np.linalg.norm(co.max(axis=0) - co.min(axis=0)) * s < smallest:
                        gone += isl
                bmesh.ops.delete(b3, geom=gone, context='FACES')
                b3.to_mesh(src.data)
                b3.free()
                after = len(src.data.polygons)
                keep = min(1.0, keep * before / max(after, 1))
            if keep < 1.0:
                mod = src.modifiers.new("d", 'DECIMATE')
                mod.ratio = keep
                mod.use_collapse_triangulate = True
            dg = bpy.context.evaluated_depsgraph_get()
            mesh = src.evaluated_get(dg).to_mesh()
            mesh.calc_loop_triangles()
            uvl = mesh.uv_layers.active.data
            cn = mesh.corner_normals
            for lt in mesh.loop_triangles:
                corners = list(lt.loops)[::-1]  # (the mirror turns the winding round, as the tanks' exporter)
                co = np.array([list(mesh.vertices[mesh.loops[c].vertex_index].co) for c in corners])
                pos.append(to_file(co))
                nn = np.array([list(cn[c].vector) for c in corners])
                nrm.append(-np.stack([nn[:, 0], nn[:, 2], nn[:, 1]], axis=1))
                uvs.append([[uvl[c].uv[0], 1.0 - uvl[c].uv[1]] for c in corners])
                img.append(mesh.polygons[lt.polygon_index].material_index)
                prt.append(p)
            src.evaluated_get(dg).to_mesh_clear()
            bpy.data.objects.remove(src, do_unlink=True)
        arrays[f"pos{level}"] = np.array(pos, dtype=np.float32)
        arrays[f"nrm{level}"] = np.array(nrm, dtype=np.float16)
        arrays[f"uv{level}"] = np.array(uvs, dtype=np.float32)
        arrays[f"img{level}"] = np.array(img, dtype=np.uint8)
        arrays[f"part{level}"] = np.array(prt, dtype=np.uint8)
        print("level", level, len(pos), "triangles")
    np.savez_compressed(os.path.join(out, "mesh.npz"), **arrays)

    # ---- textures: base colour and normal map per material
    tex = []
    for i, m in enumerate(materials):
        name = f"{key}_{i}"
        base, normal, alpha = images(m)
        if base is not None:
            base.filepath_raw = os.path.join(out, name + ".png")
            base.file_format = 'PNG'
            base.save()
        else:
            # (a material with a flat colour: a small image of it, its alpha kept -- the canopy's glass is black at 10 %
            # to 17 %; written opaque, it was a black canopy, owner: "the window is not really transparent from outside")
            col, a = flat_colour(m)
            img_ = bpy.data.images.new(name, 4, 4, alpha=True)
            img_.pixels = [col[0], col[1], col[2], a] * 16
            img_.filepath_raw = os.path.join(out, name + ".png")
            img_.file_format = 'PNG'
            img_.save()
        has_normal = False
        if normal is not None:
            w, h = normal.size
            px = np.array(normal.pixels[:], dtype=np.float32).reshape(h, w, 4)[::-1]  # (Blender's rows run up)
            nohq = np.zeros((h, w, 4), np.uint8)
            nohq[..., 1] = np.clip((1.0 - px[..., 1]) * 255 + 0.5, 0, 255)  # (OpenGL's y up -> DirectX's down)
            nohq[..., 2] = np.clip(px[..., 2] * 255 + 0.5, 0, 255)
            nohq[..., 3] = np.clip(px[..., 0] * 255 + 0.5, 0, 255)
            write_png(os.path.join(out, name + "_nohq.png"), nohq)
            has_normal = True
        tex.append(dict(name=name, material=m.name if m else "", normal=has_normal, alpha=alpha))

    gear_contacts = {k: v for k, v in hinges.items() if k.endswith("kolo")}
    contacts = {}
    for k in gear_contacts:
        p = [c for c, n in PARTS.items() if n == k][0]
        q = arrays["pos0"][arrays["part0"] == p].reshape(-1, 3)
        low = q[q[:, 1] < q[:, 1].min() + 0.02]
        contacts[k] = low.mean(axis=0).tolist()
    meta = dict(plane=key, scale=s, parts={PARTS.get(p, str(p)): c for p, c in counts.items()}, textures=tex,
                hinges=hinges, wheel_contacts=contacts, resolutions=list(plane["resolutions"]))
    json.dump(meta, open(os.path.join(out, "meta.json"), "w"), indent=1)
    print("WROTE", out)


def flat_colour(m):
    """A material's flat base colour and alpha (no texture)."""
    if m and m.node_tree:
        for n in m.node_tree.nodes:
            if n.type == 'BSDF_PRINCIPLED':
                c = n.inputs["Base Color"].default_value
                return (c[0], c[1], c[2]), float(n.inputs["Alpha"].default_value)
    c = m.diffuse_color if m else (0.5, 0.5, 0.5, 1)
    return (c[0], c[1], c[2]), float(c[3])


def images(m):
    """A material's base colour and normal map images, and whether its colour has alpha."""
    base = normal = None
    alpha = False
    if m and m.node_tree:
        for n in m.node_tree.nodes:
            if n.type == 'BSDF_PRINCIPLED':
                link = n.inputs["Base Color"].links
                if link and link[0].from_node.type == 'TEX_IMAGE':
                    base = link[0].from_node.image
                alpha = bool(n.inputs["Alpha"].links) or n.inputs["Alpha"].default_value < 0.99
            if n.type == 'NORMAL_MAP':
                link = n.inputs["Color"].links
                if link and link[0].from_node.type == 'TEX_IMAGE':
                    normal = link[0].from_node.image
    return base, normal, alpha


def write_png(path, rgba):
    import struct
    import zlib
    h, w, _ = rgba.shape
    raw = b"".join(b"\0" + rgba[y].tobytes() for y in range(h))

    def chunk(t, d):
        return struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d) & 0xFFFFFFFF)
    with open(path, "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 6, 0, 0, 0)) +
                chunk(b"IDAT", zlib.compress(raw, 6)) + chunk(b"IEND", b""))


main()
