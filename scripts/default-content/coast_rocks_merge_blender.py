"""Blender side of convert_coast_rocks.py, run headless: weld a download's split vertices (Poly Haven's Boulder 01
ships every vertex twice, so Blender's collapse decimation finds no edge to collapse and every level kept all 66,122
triangles) and write it back beside the download as <asset>_0merged.gltf, which the converter then takes first.

    blender -b --factory-startup --python coast_rocks_merge_blender.py -- <in.gltf> <out.gltf>
"""

import sys

import bmesh
import bpy

src, out = sys.argv[sys.argv.index("--") + 1:][:2]
bpy.ops.wm.read_factory_settings(use_empty=True)
bpy.ops.import_scene.gltf(filepath=src)
for o in [o for o in bpy.context.scene.objects if o.type == "MESH"]:
    bm = bmesh.new()
    bm.from_mesh(o.data)
    bmesh.ops.remove_doubles(bm, verts=bm.verts, dist=0.0005)
    bm.to_mesh(o.data)
    bm.free()
bpy.ops.export_scene.gltf(filepath=out, export_format="GLTF_SEPARATE", export_texture_dir="merged_tex")
