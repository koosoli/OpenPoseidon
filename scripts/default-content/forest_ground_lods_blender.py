"""Blender side of the forest-ground converters (convert_forest_ground.py for the CC0 Poly Haven pack, and
convert_fab_forest.py for the private Fab look-test), run headless: one downloaded model (glTF/GLB or FBX), or one
object of it, as a few triangle-budgeted levels of detail, written as one .npz in the frame and conventions
PoseidonFormats reads a model in (generate_tank.Reader), so the pack builder can treat it like a retail level:

* the file frame: Blender (x, y, z) -> (x, z, y) -- up z -> y, a mirror (right- to left-handed), so each
  triangle's corners are reversed to stay outward;
* normals inward (negated), v flipped (glTF's v runs up, the engine's down).

    blender -b --factory-startup --python forest_ground_lods_blender.py -- <mesh file> <out.npz> <tris,tris,...>
        [<stated height in metres, or ->] [<object name, or ->]

Arrays: pos<k>, nrm<k> (T x 3 x 3), uv<k> (T x 3 x 2) per level k, and source_tris. Metres, the model's own origin.
"""

import sys
from pathlib import Path

import bpy
import numpy as np


def main():
    argv = sys.argv[sys.argv.index("--") + 1:]
    src, out, budgets = Path(argv[0]), Path(argv[1]), [int(t) for t in argv[2].split(",")]
    bpy.ops.wm.read_factory_settings(use_empty=True)
    if src.suffix.lower() in (".gltf", ".glb"):
        bpy.ops.import_scene.gltf(filepath=str(src))
    elif src.suffix.lower() == ".fbx":
        bpy.ops.import_scene.fbx(filepath=str(src))
    else:
        raise SystemExit(f"unsupported mesh: {src}")
    meshes = [o for o in bpy.context.scene.objects if o.type == "MESH"]
    if not meshes:
        raise SystemExit("no mesh in " + str(src))
    # one object of a set (argument 5: its name, e.g. Poly Haven's rock_moss_set_01_rock03), else the whole download;
    # Megascans downloads can carry their own LODs as separate objects (..._LOD0, _LOD1 ...): take the finest only
    only = argv[4] if len(argv) > 4 and argv[4] != "-" else None
    if only:
        meshes = [o for o in meshes if o.name == only or o.name.startswith(only + ".")]
        if not meshes:
            raise SystemExit(f"no object {only} in {src}")
    lod0 = [o for o in meshes if "lod0" in o.name.lower()] or [o for o in meshes if "lod" not in o.name.lower()] or meshes
    for o in meshes:
        if o not in lod0:
            bpy.data.objects.remove(o, do_unlink=True)
    bpy.ops.object.select_all(action="DESELECT")
    for o in lod0:
        o.select_set(True)
    bpy.context.view_layer.objects.active = lod0[0]
    if len(lod0) > 1:
        bpy.ops.object.join()
    obj = bpy.context.view_layer.objects.active
    bpy.ops.object.transform_apply(location=True, rotation=True, scale=True)
    # Megascans' FBX are not consistent (measured 2026-11-06): the moss ledge, ledge rock and cliff came in centimetres
    # with their height along Blender's y, the two embankments in metres with it along z. So: centimetres when the
    # mesh is over 30 units long, and the up axis the one whose extent matches the listing's stated height (argument 4).
    import math
    from mathutils import Matrix
    co = np.array([v.co[:] for v in obj.data.vertices])
    ext = co.max(0) - co.min(0)
    scale = 0.01 if ext.max() > 30.0 else 1.0
    height = float(argv[3]) if len(argv) > 3 and argv[3] != "-" else None
    up = int(np.argmin(np.abs(ext * scale - height))) if height else 2
    turn = {0: Matrix.Rotation(math.radians(-90.0), 4, "Y"), 1: Matrix.Rotation(math.radians(90.0), 4, "X"),
            2: Matrix.Identity(4)}[up]
    obj.data.transform(turn @ Matrix.Scale(scale, 4))
    obj.data.update()
    print(f"forest_ground_lods: units x{scale}, up axis {'xyz'[up]} (extent {ext * scale}, stated height {height})")
    tri = obj.modifiers.new("tri", "TRIANGULATE")
    bpy.ops.object.modifier_apply(modifier=tri.name)
    source_tris = len(obj.data.polygons)
    arrays = {"source_tris": np.array(source_tris)}
    for level, budget in enumerate(budgets):
        dec = None
        if budget < source_tris:
            dec = obj.modifiers.new("dec", "DECIMATE")
            dec.decimate_type = "COLLAPSE"
            dec.ratio = budget / source_tris
            dec.use_collapse_triangulate = True
        dg = bpy.context.evaluated_depsgraph_get()
        mesh = obj.evaluated_get(dg).to_mesh()
        mesh.calc_loop_triangles()
        uvl = mesh.uv_layers.active.data
        cn = mesh.corner_normals
        pos, nrm, uvs = [], [], []
        for lt in mesh.loop_triangles:
            corners = list(lt.loops)[::-1]  # (the mirror turns the winding round: outward, as PoseidonFormats reads)
            co = np.array([list(mesh.vertices[mesh.loops[c].vertex_index].co) for c in corners])
            pos.append(np.stack([co[:, 0], co[:, 2], co[:, 1]], axis=1))
            n = np.array([list(cn[c].vector) for c in corners])
            nrm.append(-np.stack([n[:, 0], n[:, 2], n[:, 1]], axis=1))  # (inward, as PoseidonFormats reads)
            uvs.append([[uvl[c].uv[0], 1.0 - uvl[c].uv[1]] for c in corners])
        obj.evaluated_get(dg).to_mesh_clear()
        if dec:
            obj.modifiers.remove(dec)
        arrays[f"pos{level}"] = np.array(pos, dtype=np.float32)
        arrays[f"nrm{level}"] = np.array(nrm, dtype=np.float32)
        arrays[f"uv{level}"] = np.array(uvs, dtype=np.float32)
        print(f"forest_ground_lods: {src.name} level {level}: {len(pos)} tris (budget {budget}, source {source_tris})")
    np.savez_compressed(out, **arrays)


main()
