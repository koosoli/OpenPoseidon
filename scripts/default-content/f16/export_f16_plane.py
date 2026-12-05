# SPDX-License-Identifier: GPL-3.0-or-later
"""The F-16C (make_f16.py, our re-implementation of SmartImposter's generator, MIT) as the jet pack's source data, in the
planes pack's format (export_sketchfab_plane.py's: mesh.npz, meta.json, a PNG per material, <name>_nohq.png normal maps)
so generate_jet.py can put it on the retail Su-25's levels. Run in Blender after make_f16.py:

    blender --background --factory-startup --python scripts/default-content/f16/export_f16_plane.py -- <make_f16 out> <out dir>

Reads <make_f16 out>/f16c.glb and its skin maps, writes only into <out dir>.

What it does: gives every face the retail Su-25's animated part it moves with, by its object (the flaperons are the
ailerons' upper selections, the stabilators the elevators, the rudder the left rudder; the leading-edge flaps and the
speed brakes stay fixed), on the side the Su-25 has that selection; puts the model in the Su-25's frame (forward -z, up
+y) with its ejection seat on the Su-25's pilot (so the retail pilot proxy, view and eye fit the F-16's cockpit) and its
middle along its length on the Su-25's; measures each part's hinge line; writes one mesh per visual level (the cockpit
only in the near ones).
"""

import json
import os
import sys

import bmesh
import bpy
import numpy as np

HULL = 0
PARTS = {1: "lkh klapka", 3: "pkh klapka", 7: "leva vejskovka", 8: "prava vejskovka", 9: "leva smerovka"}
# (object, part on the Su-25's -x side, part on its +x side): in the retail su25.p3d lkh klapka and leva vejskovka are
# at -x (generate_jet.py checks it)
MOVING = {"flaperon_L": (1, 3), "flaperon_R": (1, 3), "stabilator_L": (7, 8), "stabilator_R": (7, 8),
          "rudder": (9, 9)}
# the retail Su-25 (data: AddOns\su25.pbo su25.p3d, read with PoseidonFormats): its pilot proxy's lowest point (the
# seat) in visual level 0, its wheels' ground and its middle along z. The F-16 (no landing gear: make_f16.py builds it
# in flight) stands with its lowest point (the ventral fins) BELLY_CLEARANCE over that ground; the pilot proxy moves
# onto its seat by meta.json's pilot_shift (generate_jet.py)
SU25_SEAT = (0.0, -1.34, -2.64)
SU25_GROUND = -2.49
SU25_MID_Z = 0.0
BELLY_CLEARANCE = 0.6
# share of the triangles kept per visual level (the Su-25 has six), and the last level with the cockpit's inside
LEVELS = (1.0, 0.5, 0.25, 0.12, 0.06, 0.03)
COCKPIT_LEVELS = 1
RESOLUTIONS = (0.5, 1.0, 2.5, 5.0, 7.0, 9.0)
SKIN_SCALE = 2  # the 4096 x 8192 skin maps halved for the game


def main():
    argv = sys.argv[sys.argv.index("--") + 1:]
    src, out = os.path.abspath(argv[0]), os.path.abspath(argv[1])
    os.makedirs(out, exist_ok=True)
    bpy.ops.wm.read_factory_settings(use_empty=True)
    bpy.ops.import_scene.gltf(filepath=os.path.join(src, "f16c.glb"))
    bpy.context.view_layer.update()
    objects = [o for o in bpy.context.scene.objects if o.type == 'MESH']

    # ---- the frame: Blender's (nose -y, up +z, x across) to the Su-25's file frame (forward -z, up +y)
    seat = [o for o in objects if o.name.startswith("cockpit_seat")]
    hull = np.array([(o.matrix_world @ v.co)[:] for o in objects for v in o.data.vertices])
    seat_pts = np.array([(o.matrix_world @ v.co)[:] for o in seat for v in o.data.vertices]) if seat else hull
    seat_low = (float(seat_pts[:, 1].mean()), float(seat_pts[:, 2].min()))
    mid_y = float((hull[:, 1].min() + hull[:, 1].max()) / 2)

    lift = SU25_GROUND + BELLY_CLEARANCE - float(hull[:, 2].min())

    def to_file(p):
        p = np.asarray(p, dtype=np.float64)
        return np.stack([p[..., 0], p[..., 2] + lift, p[..., 1] - mid_y + SU25_MID_Z], axis=-1)

    seat_file = to_file([0.0, seat_low[0], seat_low[1]])
    pilot_shift = (seat_file - np.array(SU25_SEAT)).tolist()
    print("seat at", np.round(seat_file, 2), "pilot shift", np.round(pilot_shift, 2), "belly",
          round(float(to_file(hull)[:, 1].min()), 2))

    # ---- faces, by part
    materials = []
    tris = []  # (part, object name, material index, corners (3, 3), normals (3, 3), uvs (3, 2))
    dg = bpy.context.evaluated_depsgraph_get()
    for o in objects:
        base = o.name.split(".")[0]
        mesh = o.evaluated_get(dg).to_mesh()
        mesh.calc_loop_triangles()
        uvl = mesh.uv_layers.active.data if mesh.uv_layers.active else None
        cn = mesh.corner_normals
        m3 = o.matrix_world.to_3x3()
        for lt in mesh.loop_triangles:
            corners = list(lt.loops)[::-1]  # (the frame's mirror turns the winding round, as the planes' exporter)
            co = np.array([(o.matrix_world @ mesh.vertices[mesh.loops[c].vertex_index].co)[:] for c in corners])
            nn = np.array([(m3 @ cn[c].vector).normalized()[:] for c in corners])
            uv = [[uvl[c].uv[0], 1.0 - uvl[c].uv[1]] if uvl else [0.0, 0.0] for c in corners]
            slot = mesh.polygons[lt.polygon_index].material_index
            mat = o.material_slots[slot].material if slot < len(o.material_slots) else None
            if mat not in materials:
                materials.append(mat)
            part = HULL
            if base in MOVING:
                part = MOVING[base][0] if to_file(co)[:, 0].mean() < 0 else MOVING[base][1]
            tris.append((part, base, materials.index(mat), to_file(co), -np.stack([nn[:, 0], nn[:, 2], nn[:, 1]], 1), uv))
        o.evaluated_get(dg).to_mesh_clear()
    counts = {}
    for t in tris:
        counts[t[0]] = counts.get(t[0], 0) + 1
    print("parts", counts)

    # ---- the hinges: each surface's leading edge at its two ends (forward is -z)
    hinges = {}
    for p in PARTS:
        q = np.array([c for t in tris if t[0] == p for c in t[3]])
        if not len(q):
            continue
        along = 1 if p == 9 else 0  # up the fin, across a tailplane or wing
        lo, hi = q[:, along].min(), q[:, along].max()
        ends = []
        for v in (lo, hi):
            band = q[np.abs(q[:, along] - v) < max(0.1 * (hi - lo), 0.05)]
            ends.append(band[band[:, 2] < band[:, 2].min() + 0.03].mean(axis=0).tolist())
        hinges[PARTS[p]] = ends
    print("hinges", json.dumps({k: np.round(v, 3).tolist() for k, v in hinges.items()}))

    # ---- the visual levels: each part's triangles reduced on their own (Blender's collapse decimation)
    arrays = {}
    for level, share in enumerate(LEVELS):
        pos, nrm, uvs, img, prt = [], [], [], [], []
        groups = {}
        for t in tris:
            if level >= COCKPIT_LEVELS and t[1].startswith("cockpit"):
                continue
            groups.setdefault(t[0], []).append(t)
        for p, group in groups.items():
            keep = share if p == HULL else min(1.0, share * 2.0)
            if keep >= 1.0:
                for t in group:
                    pos.append(t[3]), nrm.append(t[4]), uvs.append(t[5]), img.append(t[2]), prt.append(p)
                continue
            bm = bmesh.new()
            uv_layer = bm.loops.layers.uv.new("uv")
            for t in group:
                vs = [bm.verts.new(c) for c in t[3]]
                try:
                    f = bm.faces.new(vs)
                except ValueError:
                    continue
                f.material_index = t[2]
                f.smooth = True
                for loop, u in zip(f.loops, t[5]):
                    loop[uv_layer].uv = u
            bmesh.ops.remove_doubles(bm, verts=bm.verts, dist=1e-5)
            me = bpy.data.meshes.new("lvl")
            bm.to_mesh(me)
            bm.free()
            for m in materials:
                me.materials.append(m)
            ob = bpy.data.objects.new("lvl", me)
            bpy.context.scene.collection.objects.link(ob)
            mod = ob.modifiers.new("d", 'DECIMATE')
            mod.ratio = keep
            mod.use_collapse_triangulate = True
            dg = bpy.context.evaluated_depsgraph_get()
            mesh = ob.evaluated_get(dg).to_mesh()
            mesh.calc_loop_triangles()
            uvl = mesh.uv_layers.active.data
            cn = mesh.corner_normals
            for lt in mesh.loop_triangles:
                corners = list(lt.loops)
                pos.append([mesh.vertices[mesh.loops[c].vertex_index].co[:] for c in corners])
                # (built in the file frame from the mirrored, re-wound triangles, its own normals are the mirrored outward
                # ones: stored negated, as the full level's)
                nrm.append([(-cn[c].vector)[:] for c in corners])
                uvs.append([uvl[c].uv[:] for c in corners])
                img.append(mesh.polygons[lt.polygon_index].material_index)
                prt.append(p)
            ob.evaluated_get(dg).to_mesh_clear()
            bpy.data.objects.remove(ob, do_unlink=True)
            bpy.data.meshes.remove(me)
        arrays[f"pos{level}"] = np.array(pos, dtype=np.float32)
        arrays[f"nrm{level}"] = np.array(nrm, dtype=np.float16)
        arrays[f"uv{level}"] = np.array(uvs, dtype=np.float32)
        arrays[f"img{level}"] = np.array(img, dtype=np.uint8)
        arrays[f"part{level}"] = np.array(prt, dtype=np.uint8)
        print("level", level, len(pos), "triangles")
    np.savez_compressed(os.path.join(out, "mesh.npz"), **arrays)

    # ---- textures: the painted skin (its albedo and normal map) and a small image per flat material
    tex = []
    for i, m in enumerate(materials):
        name = f"f16_{i}"
        path = os.path.join(out, name + ".png")
        has_normal = alpha = False
        if m and m.name.split(".")[0] == "skin":
            image = bpy.data.images.load(os.path.join(src, "f16c_albedo.png"))
            w, h = image.size
            image.scale(w // SKIN_SCALE, h // SKIN_SCALE)
            image.filepath_raw = path
            image.file_format = 'PNG'
            image.save()
            normal = bpy.data.images.load(os.path.join(src, "f16c_normal.png"))
            normal.colorspace_settings.name = 'Non-Color'
            normal.scale(w // SKIN_SCALE, h // SKIN_SCALE)
            nw, nh = normal.size
            px = np.array(normal.pixels[:], dtype=np.float32).reshape(nh, nw, 4)[::-1]  # (Blender's rows run up)
            nohq = np.zeros((nh, nw, 4), np.uint8)
            nohq[..., 1] = np.clip((1.0 - px[..., 1]) * 255 + 0.5, 0, 255)  # (OpenGL's y up -> DirectX's down)
            nohq[..., 2] = np.clip(px[..., 2] * 255 + 0.5, 0, 255)
            nohq[..., 3] = np.clip(px[..., 0] * 255 + 0.5, 0, 255)
            write_png(os.path.join(out, name + "_nohq.png"), nohq)
            has_normal = True
        else:
            col = tuple(m.diffuse_color) if m else (0.5, 0.5, 0.5, 1.0)  # (the sRGB colour make_f16.py sets)
            alpha = col[3] < 0.99
            image = bpy.data.images.new(name, 4, 4, alpha=True)
            image.pixels = [col[0], col[1], col[2], col[3]] * 16
            image.filepath_raw = path
            image.file_format = 'PNG'
            image.save()
        tex.append(dict(name=name, material=m.name.split(".")[0] if m else "", normal=has_normal, alpha=alpha))

    meta = dict(plane="f16", scale=1.0, parts={PARTS.get(p, str(p)): c for p, c in counts.items()}, textures=tex,
                hinges=hinges, wheel_contacts={}, resolutions=list(RESOLUTIONS), pilot_shift=pilot_shift)
    with open(os.path.join(out, "meta.json"), "w") as f:
        json.dump(meta, f, indent=1)
    print("WROTE", out)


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
