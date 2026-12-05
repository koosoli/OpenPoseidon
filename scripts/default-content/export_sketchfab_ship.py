"""Turn a Sketchfab warship (GLB, CC-BY) into the battleship pack's source data. Run once per ship in Blender:

    blender --background --factory-startup --python scripts/default-content/export_sketchfab_ship.py -- <ship> <glb> <out dir>

<ship> is a key of SHIPS. The ships (owner, 2026-10-28, for Conquest's warship choice: WEST the New Jersey, EAST the
Kirov; their credits are in content/default-packs/battleship/README.md and CREDITS.md):

* newjersey: "USS New Jersey BB-62" (https://skfb.ly/pBCoy) by SB-129, CC-BY 4.0
* kirov:     "Kirov-class cruiser" (https://skfb.ly/pBNos) by SB-129, CC-BY 4.0

What it does: scales the ship to 0.8 of her real length (one rule for every warship: they fit Everon's waters and stay
in proportion), turns her into the engine's authoring frame (+y up, +z to the bow, y = 0 her keel), leaves out what the
game puts there itself (the Kirov's own Ka-27: Conquest parks the side's helicopter on the pad), cuts her main turrets
out of the hull -- each house and its guns, found by where they stand -- and lays the guns level (the model raises them;
the battery elevates them for the range). The hull is reduced to three detail levels; the turrets keep theirs. It also
casts rays down onto her to map the deck heights (the walkable roadway and the collision boxes are built from them).

Writes <out dir>/mesh.npz (per LOD: corner positions, normals, uvs, material, part), meta.json (turrets, guns, deck
height map, draft, materials) and one PNG per texture. generate_sketchfab_ship.py makes the model from them.
"""

import json
import math
import os
import sys

import bmesh
import bpy
import numpy as np
from mathutils import Matrix, Vector

SCALE_OF_REAL = 0.8

SHIPS = {
    # Model units (the GLB's, times `unit`): x to starboard, y from bow to stern, z up from the keel.
    "newjersey": dict(
        real_length=270.4, unit=1.0, waterline=7.48, drop=[],
        turrets=[  # pivot x, y; base (top of the ring) and top z of the house; its radius; gun objects; +1 aft, -1 fore
            dict(pivot=(0.0, 112.2), base=12.25, top=15.6, radius=5.3, guns=["Object_14"], facing=-1),
            dict(pivot=(0.0, 125.8), base=13.30, top=16.6, radius=5.3, guns=["Object_14"], facing=-1),
            dict(pivot=(0.2, 197.8), base=12.20, top=15.6, radius=5.3, guns=["Object_14"], facing=1),
        ],
        radars=[["Object_4"], ["Object_5"]],  # the SPS-49 mesh on the mainmast, the solid reflector before it
        helipad=(0.0, 228.4), flag=(0.0, 149.5, 41.5), eye=(0.0, 143.0, 31.0)),
    "kirov": dict(
        real_length=252.0, unit=1453.0, waterline=10.0, drop=["Object_6"],
        turrets=[
            dict(pivot=(-0.14, 287.34), base=22.97, top=26.2, radius=2.9, guns=["Object_75", "Object_77"], facing=1),
            dict(pivot=(-0.01, 299.87), base=19.56, top=22.8, radius=2.9, guns=["Object_85", "Object_87"], facing=1),
        ],
        radars=[["Object_11", "Object_13"], ["Object_15"]],  # the back-to-back pair on the foremast; the mesh aft
        helipad=(0.5, 333.5), flag=(0.0, 232.4, 58.0), eye=(0.0, 205.0, 36.0)),
}
LOD_HULL_TRIS = (19000, 7000, 2600)
LOD_TURRET_RATIO = (1.0, 0.45, 0.2)


def main():
    argv = sys.argv[sys.argv.index("--") + 1:]
    key, glb, out = argv[0], argv[1], os.path.abspath(argv[2])
    ship = SHIPS[key]
    os.makedirs(out, exist_ok=True)
    bpy.ops.wm.read_factory_settings(use_empty=True)
    bpy.ops.import_scene.gltf(filepath=glb)
    for name in ship["drop"]:
        o = bpy.data.objects.get(name)
        if o:
            bpy.data.objects.remove(o, do_unlink=True)
    meshes = [o for o in bpy.context.scene.objects if o.type == 'MESH']
    unit = ship["unit"]

    # ---- the frame: model units (x, y, z) * unit -> engine (x, z-up, bow +z), scaled to SCALE_OF_REAL
    pts = [o.matrix_world @ Vector(c) for o in meshes for c in o.bound_box]
    ylo, yhi = min(p.y for p in pts) * unit, max(p.y for p in pts) * unit
    zlo = min(p.z for p in pts) * unit
    k = SCALE_OF_REAL * ship["real_length"] / (yhi - ylo)
    yc = (ylo + yhi) / 2

    def eng(x, y, z):
        """Model units (already * unit) -> the engine's authoring frame: a turn, not a mirror (the faces stay
        counter-clockwise outward)."""
        return np.array([x * k, (z - zlo) * k, -(y - yc) * k])

    # one mesh, every face tagged with its material image and its part
    images = []

    def image_of(mat):
        if mat is None or not mat.use_nodes:
            return None
        for n in mat.node_tree.nodes:
            if n.type == 'BSDF_PRINCIPLED':
                link = n.inputs["Base Color"].links
                if link and link[0].from_node.type == 'TEX_IMAGE':
                    return link[0].from_node.image
        return None

    mat_index = {}
    for o in meshes:
        for slot in o.material_slots:
            m = slot.material
            if m and m.name not in mat_index:
                img = image_of(m)
                mat_index[m.name] = len(images)
                colour = None
                if img is None:
                    bsdf = next((n for n in m.node_tree.nodes if n.type == 'BSDF_PRINCIPLED'), None) if m.use_nodes else None
                    colour = list(bsdf.inputs["Base Color"].default_value) if bsdf else [0.5, 0.5, 0.5, 1]
                images.append(dict(material=m.name, image=img, colour=colour))

    bm = bmesh.new()
    mat_layer = bm.faces.layers.int.new("img")
    part_layer = bm.faces.layers.int.new("part")
    obj_layer = bm.faces.layers.int.new("obj")
    obj_names = []
    for o in meshes:
        tmp = bmesh.new()
        tmp.from_mesh(o.data)
        tmp.transform(Matrix.Scale(unit, 4) @ o.matrix_world)
        bmesh.ops.triangulate(tmp, faces=tmp.faces)
        uv = tmp.loops.layers.uv.active
        oi = len(obj_names)
        obj_names.append(o.name)
        vmap = {}
        uv_out = bm.loops.layers.uv.get("uv") or bm.loops.layers.uv.new("uv")
        for f in tmp.faces:
            vs = []
            for v in f.verts:
                if v.index not in vmap:
                    vmap[v.index] = bm.verts.new(v.co)
                vs.append(vmap[v.index])
            try:
                nf = bm.faces.new(vs)
            except ValueError:
                continue
            m = o.material_slots[f.material_index].material if o.material_slots else None
            nf[mat_layer] = mat_index.get(m.name, 0) if m else 0
            nf[part_layer] = 0
            nf[obj_layer] = oi
            for lo, li in zip(nf.loops, f.loops):
                lo[uv_out].uv = li[uv].uv if uv else (0.0, 0.0)
        tmp.free()
    bmesh.ops.remove_doubles(bm, verts=bm.verts, dist=0.002)
    bm.faces.ensure_lookup_table()

    # ---- the turrets: houses by place, guns by their objects' islands in front of the pivot
    meta_turrets = []
    gun_islands = set()
    for t, tur in enumerate(ship["turrets"], 1):
        px, py = tur["pivot"]
        names = {obj_names.index(n) for n in tur["guns"] if n in obj_names}
        guns = []
        for f in bm.faces:
            if f[obj_layer] in names and f[part_layer] == 0:
                c = f.calc_center_median()
                ahead = (c.y - py) * tur["facing"]
                if abs(c.x - px) < 3.5 and 0.0 < ahead < 16.0 and c.z > tur["base"] - 0.5:
                    f[part_layer] = 10 + t
                    guns.append(f)
        for f in bm.faces:
            if f[part_layer] != 0:
                continue
            c = f.calc_center_median()
            if math.hypot(c.x - px, c.y - py) < tur["radius"] and tur["base"] - 0.05 < c.z < tur["top"] + 1.0:
                f[part_layer] = t
        # each barrel: an island of its gun faces; lay them level about the breech, the trunnion
        gv = {v for f in guns for v in f.verts}
        islands = []
        left = set(gv)
        while left:
            seed = left.pop()
            comp, stack = {seed}, [seed]
            while stack:
                v = stack.pop()
                for e in v.link_edges:
                    w = e.other_vert(v)
                    if w in left:
                        left.discard(w)
                        comp.add(w)
                        stack.append(w)
            islands.append(comp)
        # a barrel of two parts (the Kirov's) is one gun: merge islands whose centres lie within 0.6 m across
        barrels = []
        for comp in islands:
            cs = np.array([list(v.co) for v in comp])
            c = cs.mean(axis=0)
            for b in barrels:
                if abs(b["c"][0] - c[0]) < 0.6 and abs(b["c"][2] - c[2]) < 0.8:
                    b["v"] |= comp
                    b["c"] = np.array([list(v.co) for v in b["v"]]).mean(axis=0)
                    break
            else:
                barrels.append(dict(v=set(comp), c=c))
        # the elevation the model gives them, from the longest barrel's ends
        def ends(vs):
            cs = np.array([list(v.co) for v in vs])
            along = (cs[:, 1] - py) * tur["facing"]
            near, far = cs[along < along.min() + 0.5].mean(axis=0), cs[along > along.max() - 0.5].mean(axis=0)
            return near, far
        if barrels:
            near, far = ends(max(barrels, key=lambda b: len(b["v"]))["v"])
            run = abs(far[1] - near[1])
            rise = far[2] - near[2]
            angle = math.atan2(rise, run)
            trunnion = Vector((px, near[1], near[2]))
            # turn about the lateral axis through the breech so the muzzle comes down to the breech's height
            axis = Vector((1.0, 0.0, 0.0))
            rot = Matrix.Translation(trunnion) @ Matrix.Rotation(angle * tur["facing"], 4, axis) @ Matrix.Translation(-trunnion)
            for b in barrels:
                for v in b["v"]:
                    v.co = rot @ v.co
            # check: the rotation sense (level now?)
            near2, far2 = ends(barrels[0]["v"])
            if abs(far2[2] - near2[2]) > abs(rise) * 0.5:
                rot2 = Matrix.Translation(trunnion) @ Matrix.Rotation(-2 * angle * tur["facing"], 4, axis) @ Matrix.Translation(-trunnion)
                for b in barrels:
                    for v in b["v"]:
                        v.co = rot2 @ v.co
        guns_meta = []
        for b in barrels:
            near, far = ends(b["v"])
            guns_meta.append(dict(breech=eng(*near).tolist(), muzzle=eng(*far).tolist()))
        trunnion_z = float(np.mean([g["breech"][1] for g in guns_meta])) if guns_meta else eng(px, py, tur["base"] + 1.5)[1]
        breech_y = np.mean([near[1] for near, _ in [ends(b["v"]) for b in barrels]]) if barrels else py + 2 * tur["facing"]
        meta_turrets.append(dict(
            pivot=eng(px, py, tur["base"]).tolist(), top=float(eng(px, py, tur["top"])[1]),
            trunnion=eng(px, breech_y, 0)[2].item(), trunnion_y=trunnion_z, guns=guns_meta, facing=tur["facing"],
            radius=tur["radius"] * k))
        print("turret", t, "guns", len(guns_meta), "house faces", sum(1 for f in bm.faces if f[part_layer] == t),
              "elevation removed %.1f deg" % math.degrees(angle) if barrels else "")

    # ---- the radars (owner, 2026-10-31: "make it that the radar of both battleships are spinning"): each antenna's
    # objects are a part of their own (20 + r), turning about the upright through the middle of its mount -- the lowest
    # sixth of it, where it stands on the mast
    meta_radars = []
    for r, objs in enumerate(ship.get("radars", []), 1):
        names = {obj_names.index(n) for n in objs if n in obj_names}
        faces = [f for f in bm.faces if f[obj_layer] in names and f[part_layer] == 0]
        if not faces:
            continue
        for f in faces:
            f[part_layer] = 20 + r
        vs = np.array([list(v.co) for v in {v for f in faces for v in f.verts}])
        zmin, zmax = vs[:, 2].min(), vs[:, 2].max()
        mount = vs[vs[:, 2] < zmin + (zmax - zmin) / 6.0]
        cx, cy = float(mount[:, 0].mean()), float(mount[:, 1].mean())
        meta_radars.append(dict(base=eng(cx, cy, zmin).tolist(), top=eng(cx, cy, zmax).tolist()))
        print("radar", r, objs, "faces", len(faces), "axis at", eng(cx, cy, zmin).round(2))

    # ---- the deck height map (before reduction): rays straight down on a 2 m grid (engine metres)
    me = bpy.data.meshes.new("ship")
    bm.to_mesh(me)
    ob = bpy.data.objects.new("ship", me)
    bpy.context.scene.collection.objects.link(ob)
    for o in meshes:
        bpy.data.objects.remove(o, do_unlink=True)
    bpy.context.view_layer.update()
    dg = bpy.context.evaluated_depsgraph_get()
    xs_lo, xs_hi = min(v.co.x for v in me.vertices), max(v.co.x for v in me.vertices)
    ys_lo, ys_hi = min(v.co.y for v in me.vertices), max(v.co.y for v in me.vertices)
    ztop = max(v.co.z for v in me.vertices) + 10
    step = 2.0 / k
    heights = []
    for yi in np.arange(ys_lo, ys_hi, step):
        row = []
        for xi in np.arange(xs_lo, xs_hi, step):
            hit, loc, *_ = bpy.context.scene.ray_cast(dg, Vector((xi, yi, ztop)), Vector((0, 0, -1)))
            row.append(float(eng(xi, yi, loc.z)[1]) if hit else None)
        heights.append(row)
    grid = dict(x0=float(xs_lo * k), z0=float(eng(0, ys_lo, 0)[2]), dz=-2.0, dx=2.0, heights=heights)

    # ---- the hull's sections (engine), every 4 m: the keel (a ray up from below), the half beam at the waterline (rays
    # in from either side) and over the whole height (the vertices: a hull of few, large triangles has no vertex low
    # down between its stations, so the keel and the waterline are cast, not read)
    sections = []
    vco = np.array([list(v.co) for v in me.vertices])
    wl = ship["waterline"] + zlo
    reach = (xs_hi - xs_lo) * 4
    def cast(origin, direction):
        hit, loc, *_ = bpy.context.scene.ray_cast(dg, Vector(origin), Vector(direction))
        return loc if hit else None
    for y0 in np.arange(ys_lo, ys_hi, 4.0 / k):
        ym = y0 + 2.0 / k
        sel = vco[(vco[:, 1] >= y0) & (vco[:, 1] < y0 + 4.0 / k)]
        if not len(sel):
            continue
        bottom = cast((0.0, ym, zlo - 50.0), (0, 0, 1))
        sides = [cast((sgn * reach, ym, wl), (-sgn, 0, 0)) for sgn in (1, -1)]
        sides = [abs(p.x) for p in sides if p is not None]
        sections.append(dict(z=float(eng(0, ym, 0)[2]), keel=float(((bottom.z if bottom else sel[:, 2].min()) - zlo) * k),
                             half_waterline=float(min(sides) * k) if sides else 0.0,
                             half=float(np.abs(sel[:, 0]).max() * k)))

    # ---- the detail levels: the hull reduced, the turrets kept
    lods = {}
    for level, (hull_tris, turret_ratio) in enumerate(zip(LOD_HULL_TRIS, LOD_TURRET_RATIO)):
        tris = []
        for part in sorted({int(a.value) for a in me.attributes["part"].data}):
            src = bpy.data.objects.new("p", me.copy())
            bpy.context.scene.collection.objects.link(src)
            bmp = bmesh.new()
            bmp.from_mesh(src.data)
            pl = bmp.faces.layers.int.get("part")
            bmesh.ops.delete(bmp, geom=[f for f in bmp.faces if f[pl] != part], context='FACES')
            bmp.to_mesh(src.data)
            bmp.free()
            n = len(src.data.polygons)
            ratio = (hull_tris / max(n, 1)) if part == 0 else turret_ratio
            if ratio < 0.999:
                mod = src.modifiers.new("d", 'DECIMATE')
                mod.ratio = max(min(ratio, 1.0), 0.02)
                mod.use_collapse_triangulate = True
                bpy.context.view_layer.objects.active = src
                bpy.ops.object.modifier_apply(modifier="d")
            # normals: smooth within 35 degrees
            bpy.context.view_layer.objects.active = src
            src.select_set(True)
            bpy.ops.object.shade_smooth_by_angle(angle=math.radians(35))
            src.select_set(False)
            dgp = bpy.context.evaluated_depsgraph_get()
            mesh = src.evaluated_get(dgp).to_mesh()
            mesh.calc_loop_triangles()
            uvl = mesh.uv_layers.active.data if mesh.uv_layers.active else None
            img = mesh.attributes["img"].data if "img" in mesh.attributes else None
            cn = mesh.corner_normals
            for lt in mesh.loop_triangles:
                pos = [eng(*mesh.vertices[v].co) for v in lt.vertices]
                nrm = [list(Vector((cn[l].vector.x, cn[l].vector.z, -cn[l].vector.y))) for l in lt.loops]
                uvs = [list(uvl[l].uv) if uvl else [0, 0] for l in lt.loops]
                tris.append((pos, nrm, uvs, img[lt.polygon_index].value if img else 0, part))
            src.evaluated_get(dgp).to_mesh_clear()
            bpy.data.objects.remove(src, do_unlink=True)
        lods[level] = tris
        print("LOD", level, len(tris), "triangles")

    arrays = {}
    for level, tris in lods.items():
        arrays[f"pos{level}"] = np.array([t[0] for t in tris], dtype=np.float32)
        arrays[f"nrm{level}"] = np.array([t[1] for t in tris], dtype=np.float16)
        arrays[f"uv{level}"] = np.array([t[2] for t in tris], dtype=np.float32)
        arrays[f"img{level}"] = np.array([t[3] for t in tris], dtype=np.uint8)
        arrays[f"part{level}"] = np.array([t[4] for t in tris], dtype=np.int8)
    np.savez_compressed(os.path.join(out, "mesh.npz"), **arrays)

    # ---- the textures
    tex = []
    for i, entry in enumerate(images):
        name = f"{key}_{i}"
        img = entry["image"]
        alpha = False
        if img is not None:
            px = np.array(img.pixels[:], dtype=np.float32).reshape(img.size[1], img.size[0], img.channels)
            if img.channels == 4:
                alpha = bool((px[:, :, 3] < 0.95).mean() > 0.002)
            rgba = np.clip(px[::-1] * 255 + 0.5, 0, 255).astype(np.uint8)
            from_size = img.size[:]
        else:
            c = entry["colour"]
            rgba = np.full((8, 8, 4), [int(255 * min(max(v, 0), 1) ** (1 / 2.2)) for v in c[:3]] + [255], np.uint8)
            from_size = (8, 8)
        write_png(os.path.join(out, name + ".png"), rgba[:, :, :4] if rgba.shape[2] >= 4 else rgba)
        tex.append(dict(name=name, alpha=alpha, material=entry["material"], size=list(from_size)))

    hx, hy = ship["helipad"]
    meta = dict(ship=key, scale=k, length=float((yhi - ylo) * k), draft=ship["waterline"] * k, turrets=meta_turrets,
                textures=tex, grid=grid, sections=sections, helipad=eng(hx, hy, 0).tolist(),
                flag=eng(*ship["flag"]).tolist(), eye=eng(*ship["eye"]).tolist(), radars=meta_radars)
    json.dump(meta, open(os.path.join(out, "meta.json"), "w"), indent=1)
    print("WROTE", out, "length %.1f m, draft %.2f m" % (meta["length"], meta["draft"]))


def write_png(path, rgba):
    """Through Blender's own image writer (no PIL in Blender's Python)."""
    h, w = rgba.shape[:2]
    img = bpy.data.images.new("out", w, h, alpha=rgba.shape[2] == 4)
    px = rgba[::-1].astype(np.float32) / 255.0
    if px.shape[2] == 3:
        px = np.concatenate([px, np.ones((h, w, 1), np.float32)], axis=2)
    img.pixels.foreach_set(px.ravel())
    img.filepath_raw = path
    img.file_format = 'PNG'
    img.save()
    bpy.data.images.remove(img)


main()
