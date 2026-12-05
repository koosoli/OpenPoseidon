"""Turn a Sketchfab tank (glTF, CC-BY) into the tanks pack's source data. Run once per tank in Blender:

    blender --background --factory-startup --python scripts/default-content/export_sketchfab_tank.py -- <tank> <gltf> <out dir>

<tank> is a key of TANKS (owner, 2026-10-31: "i would like to test to replace a stock tank or plane"); credits in
content/default-packs/tanks/README.md and CREDITS.md:

* t72: "T72M1" (https://sketchfab.com/3d-models/t72m1-e5c1edee1c27446c874bde41fa8c7911) by DustyMojito, CC-BY 4.0
* m60: "M60 Patton Tank" (https://sketchfab.com/3d-models/m60-patton-tank-311239ed8cf44e29a1acd9d6a07fd9c2) by jesamabin,
  CC-BY 4.0

What it does: cuts the model into the parts the retail tank animates -- the turret, its gun, the commander's cupola, each
road wheel, the idlers and drive sprockets -- by where they are (the model is a soup of small islands, its objects coarse:
the gun is in the turret's, the wheels in the tracks'), scales it to its real size and puts it in the retail model's frame
(the file's: forward -z, up +y, the left track +x), its turret ring on the retail turret's axis and its tracks on the retail
ground. Six detail levels, each part reduced on its own so no part bleeds into another. Writes <out dir>/mesh.npz (per
level: corner positions, normals, uvs, material, part), meta.json (parts, materials, the memory points it moves) and one
PNG per material. generate_tank.py puts them in the retail model's place.
"""

import json
import math
import os
import sys

import bmesh
import bpy
import numpy as np

# part codes (generate_tank.PARTS names them)
HULL, TURRET, GUN, CUPOLA = 0, 1, 2, 3
ROAD_L, ROAD_R = 10, 20          # + 1..6, front to back
IDLER_L, SPROCKET_L, IDLER_R, SPROCKET_R = 31, 32, 41, 42
TRACK_L, TRACK_R = 50, 51         # the model's own links: left out, the band stands in for them
DROP = 99                         # faces left out of the model
BAND_L, BAND_R = 52, 53           # the track band (pasoffsetl / pasoffsetp: its texture scrolls)
BAND_UNDER_L, BAND_UNDER_R = 60, 70  # + 1..6: the band's piece under road wheel i (podkolol / podkolop i)

TANKS = {
    # glTF/Blender units: forward -y, up +z, the left track +x (the commander's machine gun at -x, as the retail
    # cupola is)
    "t72": dict(
        scale=1.224,                            # 6.88 m hull, 3.62 m wide: the T-72's
        ring=(-0.087, 1.269),                   # the turret ring's centre (x, y): the middle of the turret's lowest band
        ground=-0.043,                          # the tracks' underside
        gun_axis=(-0.086, 1.378),               # the barrel's axis (x, z), the middle of its section ahead of the turret
        gun_front=0.05,                         # turret faces ahead of this y are the gun (barrel and its sleeve)
        cupola=(-0.61, 1.45, 1.95, 0.45),       # the commander's cupola: centre (x, y), above z, within this radius
        cupola_objects=["Mg_Accent_0"],         # its machine gun
        turret_objects=["Turret1_Turret_0"],
        turret_strips=["Strips2_Strips_0"],     # strips on the turret's sides (with it inside the ring's 1.5 m)
        wheel_objects=["Tracks1_Tracks_0"],     # road wheels, idlers, sprockets (the rest of it is track)
        track_objects=["Tracks1_Tracks_0", "Tracks1_Tracks_0.001"],  # the links (what is not a wheel)
        road_wheels=([-0.595, 0.10, 0.80, 1.475, 2.19, 2.86], 0.34, 0.29),  # centres' y, their z, radius
        idler=(-1.15, 0.66, 0.25), sprocket=(3.625, 0.64, 0.33),
        # the retail frame (data3d\t72.p3d memory, the file's frame): the turret's axis, the tracks' underside
        retail_ring=(-0.036, 1.547), retail_ground=-2.25,
        # share of the triangles each visual level keeps: the first all of them (owner, 2026-11-01: "it looksed like it
        # had much more polygone especially on its lights that were round ... dont scalem them down too much"; at 0.45
        # the headlights came out polygons)
        levels=(1.0, 0.4, 0.15, 0.06, 0.025, 0.01),
        # the band (Blender units): half its width, its thickness, the link pitch, links a texture repeat
        band=(0.238, 0.06, 0.1035, 16),
        track_tile=os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "build", "tanks", "track_tile.png"),
        resolutions=(0.5, 1.0, 3.0, 5.0, 7.0, 9.5)),
    # The US side's tank (owner, 2026-11-01: "redo one of the most used tanks from the us side ... the one that in
    # conquest mode the us army gets at start": Conquest's Armour squads, M60). Its objects are clean -- the gun, the
    # turret, the commander's cupola, every road wheel and sprocket, both tracks each their own -- and it lies along x:
    # turned 90 degrees about z it is in the frame above (forward -y, the left track +x). Its right idler is not modelled
    # (behind the side plate). Measured in that frame (POSEIDON scratch m60_measure.py, 2026-11-01): road wheels 0.472
    # round at 1.087 apart, the turret ring a 1.11 circle at (0.785, 1.226), the cupola's at (0.259, 1.394), the barrel
    # 3.02 up at x 0.857, the links 0.315 apart.
    "m60": dict(
        rotate_z=90.0,
        mirror_objects=["main wheels_tracks and wheels_0"],  # its one idler, the left: mirrored to the right (owner,
                                                # 2026-11-01: "i do not see the front wheel in your smoke test of the m60")
        track_pieces_to_wheels=False,           # (its wheels are objects of their own: the track's small pieces --
                                                # end connectors round the idler -- are dropped, not spun with a wheel)
        scale=0.70,                             # its road wheels 0.66 m (the M60's 26 in), 6.8 m hull, 3.21 m high
        ring=(0.785, 1.226),
        ground=0.001,
        gun_axis=(0.857, 3.02),
        gun_pivot=-0.9,                         # the trunnions: 30 cm inside the turret's front face (y -1.18)
        gun_front=-99.0,                        # (the gun is its own object: gun_objects)
        gun_objects=["turret.002_turret_0"],
        cupola=(0.0, 0.0, 99.0, 0.0),           # (the cupola is its own object)
        cupola_ring=(0.259, 1.394),             # its turning axis (memory osavelitele)
        cupola_objects=["mg turret_mg turret_0"],
        turret_objects=["turret.001_turret_0"],
        turret_strips=[],
        wheel_objects=["main wheels_tracks and wheels_0", "wheels.001_tracks and wheels_0",
                       "wheels.002_tracks and wheels_0"] +
                      [f"main wheels.{i:03d}_tracks and wheels_0" for i in range(1, 13)],
        track_objects=["track_tracks and wheels_0", "track.001_tracks and wheels_0"],
        road_wheels=([-0.788, 0.308, 1.403, 2.491, 3.577, 4.644], 0.605, 0.50),
        idler=(-2.171, 1.546, 0.50), sprocket=(5.306, 1.572, 0.53),
        retail_ring=(0.111, 1.187), retail_ground=-3.19,   # data3d\m60.p3d: memory osaveze, the land contact
        levels=(1.0, 0.4, 0.15, 0.06, 0.025),
        band=(0.56, 0.08, 0.315, 12),           # (12 links a repeat: the ground run is 5.5 long)
        track_tile=os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "build", "tanks", "m60_track_tile.png"),
        resolutions=(0.5, 1.0, 2.0, 4.0, 7.0)),
}


def main():
    argv = sys.argv[sys.argv.index("--") + 1:]
    key, gltf, out = argv[0], argv[1], os.path.abspath(argv[2])
    tank = TANKS[key]
    os.makedirs(out, exist_ok=True)
    bpy.ops.wm.read_factory_settings(use_empty=True)
    bpy.ops.import_scene.gltf(filepath=gltf)
    if tank.get("rotate_z"):
        from mathutils import Matrix
        for o in [o for o in bpy.context.scene.objects if o.parent is None]:
            o.matrix_world = Matrix.Rotation(math.radians(tank["rotate_z"]), 4, 'Z') @ o.matrix_world
    bpy.context.view_layer.update()
    s = tank["scale"]
    rx, ry = tank["ring"]
    tx, tz = tank["retail_ring"]

    def to_file(p):
        """Blender (x, y, z) -> the retail file frame: x stays, forward -y -> -z, up z -> y (a mirror: right-handed
        to left-handed, so every face's winding is turned round)."""
        p = np.asarray(p, dtype=np.float64)
        return np.stack([s * (p[..., 0] - rx) + tx, s * (p[..., 2] - tank["ground"]) + tank["retail_ground"],
                         s * (p[..., 1] - ry) + tz], axis=-1)

    # ---- every face's part, by where it is
    bm = bmesh.new()
    part_layer = bm.faces.layers.int.new("part")
    uv_out = bm.loops.layers.uv.new("uv")
    # (the tank's centre line, for mirroring: halfway between its tracks' outer edges)
    tracks = [o for o in bpy.context.scene.objects if o.name in tank["track_objects"]]
    if tracks:
        xs = [(o.matrix_world @ v.co).x for o in tracks for v in o.data.vertices]
        mid_x = (min(xs) + max(xs)) / 2
    passes = [(o, False) for o in bpy.context.scene.objects if o.type == 'MESH']
    passes += [(o, True) for o in bpy.context.scene.objects if o.type == 'MESH' and o.name in tank.get("mirror_objects", ())]
    for o, mirrored in passes:
        tmp = bmesh.new()
        tmp.from_mesh(o.data)
        tmp.transform(o.matrix_world)
        if mirrored:
            from mathutils import Matrix
            tmp.transform(Matrix.Translation((2 * mid_x, 0, 0)) @ Matrix.Scale(-1, 4, (1, 0, 0)))
        uv_in = tmp.loops.layers.uv.active
        vmap = {}
        for f in tmp.faces:
            c = f.calc_center_median()
            part = classify(tank, o.name, c)
            vs = []
            for v in f.verts:
                if v.index not in vmap:
                    vmap[v.index] = bm.verts.new(v.co)
                vs.append(vmap[v.index])
            loops_in = list(f.loops)
            if mirrored:
                vs, loops_in = vs[::-1], loops_in[::-1]  # (a mirror turns the winding round)
            try:
                nf = bm.faces.new(vs)
            except ValueError:
                continue
            m = o.material_slots[f.material_index].material if o.material_slots else None
            if m not in materials:
                materials.append(m)
            nf.material_index = materials.index(m)
            nf[part_layer] = part
            for a, b in zip(nf.loops, loops_in):
                a[uv_out].uv = b[uv_in].uv if uv_in else (0.0, 0.0)
        tmp.free()
    bmesh.ops.triangulate(bm, faces=bm.faces)
    regroup_track(tank, bm, part_layer)
    parts = sorted({f[part_layer] for f in bm.faces})
    counts = {p: sum(1 for f in bm.faces if f[part_layer] == p) for p in parts}
    print("parts", counts)

    # ---- the tracks' centre lines (the engine runs every track point round its side's line)
    paths, raw_paths = {}, {}
    for side, part in (("l", TRACK_L), ("r", TRACK_R)):
        pts = np.array([list(v.co) for f in bm.faces if f[part_layer] == part for v in f.verts])
        raw_paths[side] = centre_line(tank, pts)
        paths[side] = to_file(raw_paths[side]).tolist()
        print("track", side, len(pts), "points, centre line", len(paths[side]), "points,",
              "%.2f m round" % float(np.linalg.norm(np.diff(np.array(paths[side] + paths[side][:1]), axis=0), axis=1).sum()))

    # ---- one object per part (each reduced on its own: a level never merges a wheel into the hull)
    objs = {}
    for p in parts:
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
    for level, share in enumerate(tank["levels"]):
        pos, nrm, uvs, img, prt = [], [], [], [], []
        for p, ob in objs.items():
            if p in (TRACK_L, TRACK_R, DROP):
                continue  # (the band stands in for the links: band_triangles)
            src = ob.copy()
            src.data = ob.data.copy()
            bpy.context.scene.collection.objects.link(src)
            wheel = 11 <= p <= 26 or p in (IDLER_L, SPROCKET_L, IDLER_R, SPROCKET_R)
            # (a wheel reduced as hard as the hull came out lumpy: points 0.47 m from a 0.41 m wheel's axle at level
            # 1, and it turns -- the wheels keep twice the share, never under the first level's)
            keep = max(share * 2.5, tank["levels"][0]) if wheel and level <= 3 else share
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
                corners = list(lt.loops)[::-1]  # (the mirror turns the winding round: outward, as PoseidonFormats reads)
                co = np.array([list(mesh.vertices[mesh.loops[c].vertex_index].co) for c in corners])
                pos.append(to_file(co))
                n = np.array([list(cn[c].vector) for c in corners])
                nrm.append(-np.stack([n[:, 0], n[:, 2], n[:, 1]], axis=1))  # (inward, as PoseidonFormats reads)
                uvs.append([[uvl[c].uv[0], 1.0 - uvl[c].uv[1]] for c in corners])  # (glTF's v runs up, the engine's down)
                img.append(mesh.polygons[lt.polygon_index].material_index)
                prt.append(p)
            src.evaluated_get(dg).to_mesh_clear()
            bpy.data.objects.remove(src, do_unlink=True)
        for side, part in (("l", BAND_L), ("r", BAND_R)):
            bp, bn, bu, bpart = band_triangles(tank, raw_paths[side], part, to_file)
            pos += bp
            nrm += bn
            uvs += bu
            img += [len(materials)] * len(bp)  # (the track tile: the last texture)
            prt += bpart
        arrays[f"pos{level}"] = np.array(pos, dtype=np.float32)
        arrays[f"nrm{level}"] = np.array(nrm, dtype=np.float16)
        arrays[f"uv{level}"] = np.array(uvs, dtype=np.float32)
        arrays[f"img{level}"] = np.array(img, dtype=np.uint8)
        arrays[f"part{level}"] = np.array(prt, dtype=np.uint8)
        print("level", level, len(pos), "triangles")
    np.savez_compressed(os.path.join(out, "mesh.npz"), **arrays)

    # ---- the textures: each material's base colour
    tex = []
    for i, m in enumerate(materials):
        image = base_image(m)
        name = f"{key}_{i}"
        image.filepath_raw = os.path.join(out, name + ".png")
        image.file_format = 'PNG'
        image.save()
        tex.append(dict(name=name, material=m.name, size=list(image.size)))
    # the band's texture: the model's own tread, 16 links (render_track_tile.py)
    import shutil
    shutil.copyfile(tank["track_tile"], os.path.join(out, f"{key}_track.png"))
    tex.append(dict(name=f"{key}_track", material="track band", size=[128, 1024]))

    # ---- the memory points the new gun moves: its axis, muzzle and chamber (the elevation turns about the axis point,
    # the rounds leave along chamber -> muzzle)
    gx, gz = tank["gun_axis"]
    gun = np.array([[gx, 0.0, gz]])
    turret = bpy.data.objects.get(f"part{GUN}")
    ys = [v.co.y for v in turret.data.vertices] if turret else [0.0]
    muzzle = to_file([[gx, min(ys), gz]])[0]
    axis_y = to_file(gun)[0][1]
    memory = {"usti hlavne": muzzle.tolist(), "konec hlavne": (muzzle + [0.0, 0.0, 1.183]).tolist(),
              "osahlavne": [float(muzzle[0]), float(axis_y), 0.544]}
    if "gun_pivot" in tank:
        memory["osahlavne"] = to_file([[gx, tank["gun_pivot"], gz]])[0].tolist()
    if "cupola_ring" in tank:
        cx, cy = tank["cupola_ring"]
        memory["osavelitele"] = to_file([[cx, cy, gz]])[0].tolist()
    # the land contact: a point under each road wheel, on its track's line (owner, 2026-10-31: "can we make it that we
    # have a per wheel suspention like the real tank has"): the engine's ground contact springs each point on its own,
    # the retail T-72 had six
    ys, _, _ = tank["road_wheels"]
    contacts = []
    for side in ("l", "r"):
        x = float(np.mean(np.array(paths[side])[:, 0]))
        for wy in ys:
            p = to_file([[0.0, wy, tank["ground"]]])[0]
            contacts.append([x, float(p[1]), float(p[2])])
    # every wheel's axle (memory osa_<wheel>: the engine turns the wheel about it, not about its points' centroid)
    axles = {}
    for side, xs in (("l", "kolol"), ("r", "kolop")):
        x = float(np.mean(np.array(paths[side])[:, 0]))
        for i, wy in enumerate(ys, 1):
            axles[f"osa_{xs}{i}"] = [x] + to_file([[0.0, wy, tank["road_wheels"][1]]])[0][1:].tolist()
        end = "koll" if side == "l" else "kolp"
        for k, (wy, wz2, _) in ((1, tank["idler"]), (2, tank["sprocket"])):
            axles[f"osa_{end}{k}"] = [x] + to_file([[0.0, wy, wz2]])[0][1:].tolist()
    meta = dict(tank=key, scale=s, parts=counts, textures=tex, memory=memory, resolutions=list(tank["resolutions"]),
                track_paths=paths, wheel_contacts=contacts, wheel_axles=axles)
    json.dump(meta, open(os.path.join(out, "meta.json"), "w"), indent=1)
    print("WROTE", out, json.dumps(memory))


materials = []


def classify(tank, obj, c):
    """A face's part from its object and centre (Blender units)."""
    if obj in tank["cupola_objects"]:
        return CUPOLA
    if obj in tank.get("gun_objects", ()):
        return GUN
    rx, ry = tank["ring"]
    if obj in tank["turret_objects"] or (obj in tank["turret_strips"] and math.hypot(c.x - rx, c.y - ry) < 1.5):
        if c.y < tank["gun_front"]:
            return GUN
        cx, cy, cz, cr = tank["cupola"]
        if c.z > cz and math.hypot(c.x - cx, c.y - cy) < cr:
            return CUPOLA
        return TURRET
    if obj in tank["wheel_objects"]:
        side_l = c.x > rx
        ys, wz, wr = tank["road_wheels"]
        for i, wy in enumerate(ys):
            if math.hypot(c.y - wy, c.z - wz) < wr:
                return (ROAD_L if side_l else ROAD_R) + i + 1
        for (wy, wz2, wr2), (l, r) in ((tank["idler"], (IDLER_L, IDLER_R)), (tank["sprocket"], (SPROCKET_L, SPROCKET_R))):
            if math.hypot(c.y - wy, c.z - wz2) < wr2:
                return l if side_l else r
    if obj in tank["track_objects"]:
        return TRACK_L if c.x > rx else TRACK_R
    return HULL


def band_triangles(tank, line, part, to_file):
    """The track band round one side's centre line (Blender units, closed, in the order a ground point runs): its
    outer and inner faces and its two edges, outward wound in the file frame with inward normals (as the visual
    levels are stored), v the distance along it in texture repeats. A segment of the bottom run under road wheel i is
    its own part (BAND_UNDER + i), so the engine lifts it with the wheel."""
    hw, th, pitch, links = tank["band"]
    ys, wz, wr = tank["road_wheels"]
    # the bottom run between the first and the last road wheel: a point under each wheel and none between, as Arma 3's
    # MBT_02 has it -- a wheel's row lifted then pulls the band straight to its neighbours' (a row every 5 cm lifted
    # alone made a spike)
    bottom = (line[:, 2] < wz) & (line[:, 1] > min(ys) - 0.02) & (line[:, 1] < max(ys) + 0.02)
    z_bottom = float(np.median(line[bottom, 2]))
    first = int(np.argmax(bottom))
    keep = [p for p, b in zip(line, bottom) if not b]
    rows = [np.array([line[0, 0], y, z_bottom]) for y in sorted(ys)]  # (the ground run runs rearward: +y)
    line = np.array(keep[:first] + rows + keep[first:])
    n = len(line)
    seg = np.roll(line, -1, axis=0) - line
    along = np.concatenate([[0.0], np.cumsum(np.linalg.norm(seg, axis=1))])
    tang = seg / np.maximum(np.linalg.norm(seg, axis=1, keepdims=True), 1e-9)
    # outward in the side's (y, z) plane: the loop runs counter-clockwise there (centre_line)
    outward = np.stack([np.zeros(n), tang[:, 2], -tang[:, 1]], axis=1)
    pos, nrm, uvs, parts = [], [], [], []
    under_base = BAND_UNDER_L if part == BAND_L else BAND_UNDER_R
    for i in range(n):
        j = (i + 1) % n
        mid = (line[i] + line[j]) / 2
        p = part  # (one connected band: generate_tank picks the rows under the wheels, as Arma 3's MBT_02 has them)
        v0, v1 = along[i] / (pitch * links), along[i + 1] / (pitch * links)
        corners = {}
        for name, c, o in (("a", line[i], outward[i]), ("b", line[j], outward[j])):
            for side_x, u in ((-hw, 0.0), (hw, 1.0)):
                for face, off in (("out", th / 2), ("in", -th / 2)):
                    corners[(name, side_x, face)] = (c + np.array([side_x, 0, 0]) + o * off, u)
        def quad(k0, k1, k2, k3, va, vb, normal):
            q = [corners[k] for k in (k0, k1, k2, k3)]
            pts = [to_file(np.array([x[0]]))[0] for x in q]
            uv = [(q[0][1], va), (q[1][1], va), (q[2][1], vb), (q[3][1], vb)]
            nf = to_file(np.array([normal]))[0] - to_file(np.zeros((1, 3)))[0]
            for tri in ((0, 1, 2), (0, 2, 3)):
                a, b, c = (pts[t] for t in tri)
                if np.cross(b - a, c - a) @ nf < 0:
                    tri = (tri[0], tri[2], tri[1])
                pos.append([pts[t] for t in tri])
                nrm.append([-nf / max(np.linalg.norm(nf), 1e-9)] * 3)
                uvs.append([uv[t] for t in tri])
                parts.append(p)
        o = (outward[i] + outward[j]) / 2
        quad(("a", -hw, "out"), ("a", hw, "out"), ("b", hw, "out"), ("b", -hw, "out"), v0, v1, o)
        quad(("a", -hw, "in"), ("a", hw, "in"), ("b", hw, "in"), ("b", -hw, "in"), v0, v1, -o)
        for sx, sgn in ((-hw, -1.0), (hw, 1.0)):
            quad(("a", sx, "out"), ("a", sx, "in"), ("b", sx, "in"), ("b", sx, "out"), v0, v1, np.array([sgn, 0, 0]))
    return pos, nrm, uvs, parts


def regroup_track(tank, bm, part_layer):
    """Only the links run round the loop: a piece of the track objects narrower across than a link (a wheel's rim, a
    roller -- their faces fell outside the wheels' circles) goes back to the wheel it lies in, else to the hull. Run
    round with the links, they smeared the wheels into a glitching chain (owner, 2026-10-31)."""
    track = [f for f in bm.faces if f[part_layer] in (TRACK_L, TRACK_R)]
    seen, moved = set(), 0
    ys, wz, wr = tank["road_wheels"]
    circles = [(y, wz, wr, ROAD_L + i + 1, ROAD_R + i + 1) for i, y in enumerate(ys)]
    circles += [tank["idler"] + (IDLER_L, IDLER_R), tank["sprocket"] + (SPROCKET_L, SPROCKET_R)]
    for f in track:
        if f.index in seen:
            continue
        island, stack = [], [f]
        seen.add(f.index)
        while stack:
            g = stack.pop()
            island.append(g)
            for e in g.edges:
                for h in e.link_faces:
                    if h.index not in seen and h[part_layer] in (TRACK_L, TRACK_R):
                        seen.add(h.index)
                        stack.append(h)
        xs = [v.co.x for g in island for v in g.verts]
        if max(xs) - min(xs) >= 0.2:
            continue  # a link: as wide as the track
        cy = sum(v.co.y for g in island for v in g.verts) / (3 * len(island))
        cz = sum(v.co.z for g in island for v in g.verts) / (3 * len(island))
        side_l = island[0][part_layer] == TRACK_L
        part = DROP  # (a piece of the old links -- a guide horn, a pad's edge: the band stands in for them)
        for y, z, r, l, rr in (circles if tank.get("track_pieces_to_wheels", True) else ()):
            if cz < z - 0.6 * r:
                break  # (down at the band: a guide horn between the wheels' rims, not the wheel's)
            if math.hypot(cy - y, cz - z) < r + 0.1:
                # a piece of the wheel only if it lies within the wheel's rim: a suspension arm or a hub plate reaching
                # beyond it turned with the wheel round its axle (POSEIDON_TANK_WHEEL_LOG: points 0.53 m from a 0.36 m
                # wheel's axle -- "the wheels stop being round")
                far = max(math.hypot(v.co.y - y, v.co.z - z) for g in island for v in g.verts)
                part = (l if side_l else rr) if far <= r + 0.04 else HULL
                break
        for g in island:
            g[part_layer] = part
        moved += len(island)
    print("track: %d faces of wheels and rollers taken off the links" % moved)


def centre_line(tank, pts, step=0.05):
    """A track's centre line in its side's (y, z) plane (Blender units), closed, in the order a point on the ground run
    moves as the tank drives ahead: rearward along the bottom, up round the sprocket, forward over the top, down round
    the idler. The guide is the hull round the wheels; the line follows the track's own middle off it (the top run
    sags onto the road wheels), measured from the track's points in 2 cm bins."""
    ys, wz, wr = tank["road_wheels"]
    circles = [(y, wz, wr) for y in ys] + [tank["idler"], tank["sprocket"]]
    ring = np.array([(y + r * math.cos(a), z + r * math.sin(a)) for y, z, r in circles
                     for a in np.linspace(0, 2 * math.pi, 180, endpoint=False)])
    hull = convex_hull(ring)  # counter-clockwise in (y, z): rearward along the bottom first
    seg = np.diff(np.vstack([hull, hull[:1]]), axis=0)
    seglen = np.linalg.norm(seg, axis=1)
    total = seglen.sum()
    u = np.arange(0.0, total, 0.01)
    cum = np.concatenate([[0.0], np.cumsum(seglen)])
    j = np.clip(np.searchsorted(cum, u, side="right") - 1, 0, len(hull) - 1)
    guide = hull[j] + seg[j] * ((u - cum[j]) / seglen[j])[:, None]
    tang = seg[j] / seglen[j][:, None]
    normal = np.stack([tang[:, 1], -tang[:, 0]], axis=1)  # outward from a counter-clockwise loop
    yz = pts[:, 1:3]
    best = np.zeros(len(yz), dtype=np.int64)
    for k in range(0, len(yz), 4000):
        d = ((yz[k:k + 4000, None, :] - guide[None, :, :]) ** 2).sum(axis=2)
        best[k:k + 4000] = d.argmin(axis=1)
    h = ((yz - guide[best]) * normal[best]).sum(axis=1)
    bins = (u[best] / 0.02).astype(np.int64)
    nb = int(total / 0.02) + 1
    sums, cnt = np.bincount(bins, h, nb), np.bincount(bins, None, nb)
    mean = np.where(cnt > 0, sums / np.maximum(cnt, 1), np.nan)
    idx = np.arange(nb)
    good = ~np.isnan(mean)
    mean = np.interp(idx, idx[good], mean[good], period=nb)
    kernel = np.ones(5) / 5.0
    mean = np.convolve(np.concatenate([mean[-2:], mean, mean[:2]]), kernel, mode="valid")
    out = []
    for us in np.arange(0.0, total, step):
        k = min(int(us / 0.01), len(guide) - 1)
        g, n = guide[k], normal[k]
        m = mean[min(int(us / 0.02), nb - 1)]
        out.append((float(np.mean(pts[:, 0])), g[0] + n[0] * m, g[1] + n[1] * m))
    return np.array(out)


def convex_hull(p):
    """Andrew's monotone chain: the hull of 2D points, counter-clockwise."""
    p = sorted(map(tuple, p))
    def half(points):
        h = []
        for q in points:
            while len(h) >= 2 and (h[-1][0] - h[-2][0]) * (q[1] - h[-2][1]) - (h[-1][1] - h[-2][1]) * (q[0] - h[-2][0]) <= 0:
                h.pop()
            h.append(q)
        return h
    lower, upper = half(p), half(reversed(p))
    return np.array(lower[:-1] + upper[:-1])


def base_image(m):
    for n in m.node_tree.nodes:
        if n.type == 'BSDF_PRINCIPLED':
            link = n.inputs["Base Color"].links
            if link and link[0].from_node.type == 'TEX_IMAGE':
                return link[0].from_node.image
    raise RuntimeError(f"material {m.name} has no base colour image")


main()
