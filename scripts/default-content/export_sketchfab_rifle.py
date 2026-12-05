"""Turn a Sketchfab rifle (GLB, CC-BY) into the rifles pack's source data. Run once per rifle in Blender:

    blender --background --factory-startup --python scripts/default-content/export_sketchfab_rifle.py -- <rifle> <glb> <out dir>

<rifle> is a key of RIFLES (owner, 2026-10-31: "can we replace the standard riffle in ofp with a better one ... maybe
right mouse click will use the real guns 3d iron sight"); credits in content/default-packs/rifles/README.md and CREDITS.md:

* m16a2: "M16 gun" (https://sketchfab.com/3d-models/m16-gun-b0b838d9d187481f96bd9b60869220e3) by hwa021216, CC-BY 4.0
  (owner, 2026-10-31: "i think the chosen rifle is too low poly": 87.5k triangles, the first M16A2 had 23.6k)
* ak47: "Ak 47 (FREE MODEL)" (https://sketchfab.com/3d-models/ak-47-free-model-5fb2facca2a146beb1d1c9fa35b6a8ae) by
  javadbayat, CC-BY 4.0 (owner, 2026-10-31: "auch will ich gerne versuchen einen ofp ak47 ersetzen"), from its glTF ZIP

What it does: turns the rifle muzzle forward and levels it along its bore (the bore is the middle line of the handguard,
a cylinder round the barrel), takes a magazine out of props laid beside it and seats it in the well when the model has
none there (RIFLES' props), and puts the rifle in the frame of the retail M16 it replaces (data3d\\m16_proxy.p3d, the soldier's
weapon proxy holds it there): the muzzle at x -0.562 along -x, the bore at y 0.081, its right side +z (where the empty
cases go), its real length. glTF is right-handed and the engine left-handed, so the frame is a mirror and every
triangle's winding is turned round to stay outward. Four detail levels; the memory points of the retail model, and
"eye" behind the rear sight on the sight line, from which the engine's 3D sights aim (MuzzleType::_optics3D).

Writes <out dir>/mesh.npz (per LOD: corner positions, normals, uvs, material), meta.json (memory points, materials) and
one PNG per texture. generate_rifle.py makes the model from them.
"""

import json
import math
import os
import sys

import bmesh
import bpy
import numpy as np
from mathutils import Matrix, Vector

RIFLES = {
    # glTF units, the model levelled: muzzle to +x, up +z, its right side -y
    "m16a2": dict(
        rifle=None, props=None,         # every object; its own magazine is in the well already
        turn=180.0,                     # degrees about the upright: its muzzle lies at -x
        handguard=(0.0, 6.0),           # x span of the handguard, for the bore line
        # the rear sight's aperture centre (x, z): the hole in the sight's middle line (z 2.703 .. 2.791); in game, with
        # the eye at the post's height, the aperture stood 70 px over the middle of the screen -- about this much
        rear_aperture=(-4.4, 2.747),
        front_post=(7.98, 2.589),       # the front sight post's tip (x, z), measured on the middle line
        eye_behind=2.58,                # the eye this far behind the aperture, on the sight line (11 cm)
        length=1.006,                   # muzzle to butt, metres
        # the retail model's frame (data3d\m16_proxy.p3d, read with PoseidonFormats): the muzzle's x, the bore's height,
        # and how far behind the muzzle its chamber point ("konec hlavne") lies
        frame=(-0.562, 0.081, 0.40)),
    "ak47": dict(
        # every part but the sling (band, band_metal) and the loose cartridge laid beside it (ammo)
        rifle=["polySurface59_kheashab_0", "polySurface38_wood_0", "polySurface70_pipe_0", "polySurface210_magasak_0",
               "polySurface79_pich_0", "polySurface100_body_0"],
        props=None,
        turn=90.0,                      # its muzzle lies at -y
        handguard=(0.45, 0.53),         # the bare barrel between the gas block and the front sight: its axis is the bore
        slice=0.01,
        tilt=0.0,
        metal_shade=0.6,                # its steel darkened to 40 % (see the textures below)
        # the rear sight's notch, its shoulders (x, z: the leaf's back end; the notch's floor is at 0.157), and the
        # front post's tip in its hood: the AK is aimed with the post's tip level with the shoulders
        rear_aperture=(0.076, 0.1667),
        front_post=(0.570, 0.1682),
        eye_behind=0.20,                # the eye 15 cm behind the notch (at 28 cm, on the comb, the view was inside the
                                        # soldier: the stock and his chest filled its bottom -- owner, 2026-10-31)
        cases=((-0.12, -0.035, 0.02), (-0.03, -0.12, 0.04)),  # the port over the magazine, out to the right
        length=0.880,                   # muzzle to butt, metres
        # data3d\ak_47_proxy.p3d has its bore at y 0.041, but the soldiers aim every rifle in one pose, whose eye is
        # ~0.15 over the frame (the M16A2's sight line): the AK's low sight line put the 3D sights' eye 6 cm under it,
        # inside his cheek and arm (owner, 2026-10-31: "the gun is clipping somewhat to the chest"). It is held 3.4 cm
        # higher, its sight line 2.5 cm under the eye.
        frame=(-0.398, 0.075, 0.184)),
}
LOD_TRIS = (None, 9000, 3500, 1200, 400)  # the first-person / near level keeps every triangle


def main():
    argv = sys.argv[sys.argv.index("--") + 1:]
    key, glb, out = argv[0], argv[1], os.path.abspath(argv[2])
    rifle = RIFLES[key]
    muzzle_x, bore_y, chamber_back = rifle["frame"]
    os.makedirs(out, exist_ok=True)
    bpy.ops.wm.read_factory_settings(use_empty=True)
    bpy.ops.import_scene.gltf(filepath=glb)
    meshes = [o for o in bpy.context.scene.objects if o.type == 'MESH']
    parts = [bpy.data.objects[n] for n in rifle["rifle"]] if rifle["rifle"] else meshes
    if rifle.get("turn"):
        turn = Matrix.Rotation(math.radians(rifle["turn"]), 4, 'Z')
        for o in meshes:
            o.matrix_world = turn @ o.matrix_world
        bpy.context.view_layer.update()

    # ---- level the bore
    pts = np.array([list(o.matrix_world @ v.co) for o in parts for v in o.data.vertices])
    xs, zs, spans = [], [], []
    lo, hi = rifle["handguard"]
    step = rifle.get("slice", 0.2)  # (glTF units: the M16's are 7 cm, the AK's 73)
    for x0 in np.arange(lo, hi, step):
        s = pts[(pts[:, 0] >= x0) & (pts[:, 0] < x0 + step)]
        if len(s):
            xs.append(x0 + 0.5 * step)
            zs.append(0.5 * (s[:, 2].min() + s[:, 2].max()))
            spans.append(s[:, 2].max() - s[:, 2].min())
    # (only slices across the whole handguard: one that holds a few points of its top alone is no middle line -- the
    # second M16A2's 8-point slices tilted it 2 degrees)
    full = np.array(spans) > 0.5 * max(spans)
    tilt = math.atan(np.polyfit(np.array(xs)[full], np.array(zs)[full], 1)[0])
    print("bore slices", [(round(x, 3), round(z, 4), round(sp, 4)) for x, z, sp in zip(xs, zs, spans)])
    if "tilt" in rifle:
        tilt = math.radians(rifle["tilt"])  # (a model already level: its bore's slices are too short to fit a slope)
    level = Matrix.Rotation(tilt, 4, 'Y')
    for o in bpy.context.scene.objects:
        if o.type == 'MESH':
            o.matrix_world = level @ o.matrix_world
    bpy.context.view_layer.update()
    pts = np.array([list(o.matrix_world @ v.co) for o in parts for v in o.data.vertices])
    s = pts[(pts[:, 0] >= lo) & (pts[:, 0] < hi)]
    bore_z = 0.5 * (s[:, 2].min() + s[:, 2].max())
    mid_y = 0.5 * (s[:, 1].min() + s[:, 1].max())
    x_muzzle, x_butt = pts[:, 0].max(), pts[:, 0].min()
    k = rifle["length"] / (x_muzzle - x_butt)
    print("levelled by %.1f deg, bore z %.3f, %.3f m a unit" % (math.degrees(tilt), bore_z, k))

    def eng(x, y, z):
        """Levelled glTF units -> the retail model's frame (a mirror: right-handed to left-handed)."""
        return np.array([muzzle_x + (x_muzzle - x) * k, bore_y + (z - bore_z) * k, -(y - mid_y) * k])

    # ---- one mesh: the rifle, and the upright magazine of the props seated in the well
    bm = bmesh.new()
    for o in parts:
        tmp = bmesh.new()
        tmp.from_mesh(o.data)
        tmp.transform(o.matrix_world)
        mesh_into(bm, tmp, o)
        tmp.free()
    if rifle["props"]:
        props = bpy.data.objects[rifle["props"]]
        tmp = bmesh.new()
        tmp.from_mesh(props.data)
        tmp.transform(props.matrix_world)
        keep = upright_group(tmp)
        bmesh.ops.delete(tmp, geom=[v for v in tmp.verts if v.index not in keep], context='VERTS')
        mlo = np.array([list(v.co) for v in tmp.verts]).min(0)
        mhi = np.array([list(v.co) for v in tmp.verts]).max(0)
        mx, mz = rifle["magazine_top"]
        tmp.transform(Matrix.Translation(Vector((mx - 0.5 * (mlo[0] + mhi[0]), mid_y - 0.5 * (mlo[1] + mhi[1]), mz - mhi[2]))))
        mesh_into(bm, tmp, props)
        tmp.free()
    bmesh.ops.triangulate(bm, faces=bm.faces)
    me = bpy.data.meshes.new("rifle")
    bm.to_mesh(me)
    bm.free()
    ob = bpy.data.objects.new("rifle", me)
    bpy.context.scene.collection.objects.link(ob)
    for o in list(bpy.context.scene.objects):
        if o.type == 'MESH' and o is not ob:
            bpy.data.objects.remove(o, do_unlink=True)
    for m in materials:
        ob.data.materials.append(m)
    print("rifle", len(me.polygons), "triangles")

    # ---- the detail levels
    arrays = {}
    for level_i, tris in enumerate(LOD_TRIS):
        src = ob.copy()
        src.data = ob.data.copy()
        bpy.context.scene.collection.objects.link(src)
        if tris:
            mod = src.modifiers.new("d", 'DECIMATE')
            mod.ratio = min(1.0, tris / len(ob.data.polygons))
            mod.use_collapse_triangulate = True
        dg = bpy.context.evaluated_depsgraph_get()
        mesh = src.evaluated_get(dg).to_mesh()
        mesh.calc_loop_triangles()
        uvl = mesh.uv_layers.active.data
        cn = mesh.corner_normals
        pos, nrm, uvs, img = [], [], [], []
        for lt in mesh.loop_triangles:
            corners = list(lt.loops)[::-1]  # (the mirror turns the winding round)
            pos.append([eng(*mesh.vertices[mesh.loops[c].vertex_index].co) for c in corners])
            nrm.append([eng(*cn[c].vector) - eng(0, 0, 0) for c in corners])
            uvs.append([list(uvl[c].uv) for c in corners])
            img.append(mesh.polygons[lt.polygon_index].material_index)
        src.evaluated_get(dg).to_mesh_clear()
        bpy.data.objects.remove(src, do_unlink=True)
        nrm = np.array(nrm)
        nrm /= np.maximum(np.linalg.norm(nrm, axis=2, keepdims=True), 1e-9)
        arrays[f"pos{level_i}"] = np.array(pos, dtype=np.float32)
        arrays[f"nrm{level_i}"] = nrm.astype(np.float16)
        arrays[f"uv{level_i}"] = np.array(uvs, dtype=np.float32)
        arrays[f"img{level_i}"] = np.array(img, dtype=np.uint8)
        print("LOD", level_i, len(pos), "triangles")
    np.savez_compressed(os.path.join(out, "mesh.npz"), **arrays)

    # ---- the textures: each material's base colour
    tex = []
    for i, m in enumerate(materials):
        image = base_image(m)
        name = f"{key}_{i}"
        shade = rifle.get("metal_shade", 0.0)
        metal = metal_image(m) if shade else None
        if metal is not None and tuple(metal.size) == tuple(image.size):
            # The engine draws the base colour as it is: a PBR model's blued steel (base 0.33, metallic 0.93) looked
            # light grey in game, where Sketchfab shows it near black. Its metalness is baked into the colour.
            px = np.array(image.pixels[:]).reshape(-1, 4)
            mt = np.array(metal.pixels[:]).reshape(-1, 4)[:, 2]  # glTF: metalness in blue
            px[:, :3] *= (1.0 - shade * mt)[:, None]
            image.pixels[:] = px.ravel()
        image.filepath_raw = os.path.join(out, name + ".png")
        image.file_format = 'PNG'
        image.save()
        tex.append(dict(name=name, material=m.name, size=list(image.size)))

    # ---- the memory points (the retail M16's, and the 3D sights' eye)
    # The sight line runs from the aperture's centre over the front post's tip, rising a little over the bore (the
    # rifle's zero). The engine aims, and its 3D sights look, along the muzzle's direction ("konec hlavne" to "usti
    # hlavne"): laid along the bore, the post stood over the middle of the screen and the aperture under it. So the
    # muzzle point stays at the muzzle and the chamber point is put on the sight line's slope behind it, and the eye on
    # the sight line behind the aperture: aperture, post and the rounds' line meet in the middle of the screen.
    (ax, az), (fx, fz) = rifle["rear_aperture"], rifle["front_post"]
    slope = (fz - az) / (fx - ax)
    chamber = x_muzzle - chamber_back / k  # as far behind the muzzle as the retail model has it
    ex = ax - rifle["eye_behind"]
    eh = az - slope * rifle["eye_behind"]
    # the ejection port and where the cases fly to (glTF units, from the rear sight: forward, right, up; then on from
    # the port: forward, right, up)
    (px, pside, pup), (fly_x, fly_side, fly_up) = rifle.get("cases", ((0.7, -0.13, 0.02), (-0.3, -1.2, 0.3)))
    port = ax + px
    print("sight line %.2f deg over the bore" % math.degrees(math.atan(slope)))
    memory = {
        "usti hlavne": eng(x_muzzle, mid_y, bore_z).tolist(),
        "konec hlavne": eng(chamber, mid_y, bore_z - slope * (x_muzzle - chamber)).tolist(),
        "nabojnicestart": eng(port, mid_y + pside, bore_z + pup).tolist(),
        "nabojniceend": eng(port + fly_x, mid_y + fly_side, bore_z + fly_up).tolist(),
        "eye": eng(ex, mid_y, eh).tolist(),
    }
    meta = dict(rifle=key, scale=k, tilt=math.degrees(tilt), textures=tex, memory=memory)
    json.dump(meta, open(os.path.join(out, "meta.json"), "w"), indent=1)
    print("WROTE", out, json.dumps(memory))


materials = []


def mesh_into(bm, tmp, o):
    """Append a bmesh (already in place) to bm, its faces keeping their material and UVs."""
    uv_in = tmp.loops.layers.uv.active
    uv_out = bm.loops.layers.uv.get("uv") or bm.loops.layers.uv.new("uv")
    vmap = {}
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
        if m not in materials:
            materials.append(m)
        nf.material_index = materials.index(m)
        for a, b in zip(nf.loops, f.loops):
            a[uv_out].uv = b[uv_in].uv if uv_in else (0.0, 0.0)


def upright_group(bm):
    """The vertex indices of the tallest group of touching loose parts: the props' upright magazine."""
    islands, seen = [], set()
    for v in bm.verts:
        if v.index in seen:
            continue
        stack, isl = [v], []
        seen.add(v.index)
        while stack:
            a = stack.pop()
            isl.append(a)
            for e in a.link_edges:
                b = e.other_vert(a)
                if b.index not in seen:
                    seen.add(b.index)
                    stack.append(b)
        islands.append(isl)
    boxes = [(np.array([list(a.co) for a in i]).min(0), np.array([list(a.co) for a in i]).max(0)) for i in islands]
    group = list(range(len(islands)))

    def find(i):
        while group[i] != i:
            group[i] = group[group[i]]
            i = group[i]
        return i

    for i in range(len(boxes)):
        for j in range(i + 1, len(boxes)):
            (alo, ahi), (blo, bhi) = boxes[i], boxes[j]
            if all(alo[c] <= bhi[c] + 0.02 and blo[c] <= ahi[c] + 0.02 for c in range(3)):
                group[find(i)] = find(j)
    groups = {}
    for i in range(len(islands)):
        lo, hi = groups.get(find(i), (None, None))[:2] if find(i) in groups else (boxes[i][0], boxes[i][1])
        idx = groups.get(find(i), (None, None, []))[2]
        groups[find(i)] = (np.minimum(lo, boxes[i][0]), np.maximum(hi, boxes[i][1]), idx + [a.index for a in islands[i]])
    best = max(groups.values(), key=lambda g: g[1][2] - g[0][2])
    return set(best[2])


def metal_image(m):
    """The image whose blue channel is the material's metalness (glTF metallicRoughness), or None."""
    for n in m.node_tree.nodes:
        if n.type == 'BSDF_PRINCIPLED':
            link = n.inputs["Metallic"].links
            node = link[0].from_node if link else None
            while node is not None and node.type != 'TEX_IMAGE':
                ins = [i for i in node.inputs if i.links]
                node = ins[0].links[0].from_node if ins else None
            return node.image if node is not None else None
    return None


def base_image(m):
    for n in m.node_tree.nodes:
        if n.type == 'BSDF_PRINCIPLED':
            link = n.inputs["Base Color"].links
            if link and link[0].from_node.type == 'TEX_IMAGE':
                return link[0].from_node.image
    raise RuntimeError(f"material {m.name} has no base colour image")


main()
