"""Render a repeating track texture from a Sketchfab tank's own links. Run once per tank in Blender:

    blender --background --factory-startup --python scripts/default-content/render_track_tile.py -- <gltf> <out.png> <x0> <x1> <y0> <pitch> <links> [<track object prefix> [<turn about z, degrees>]]

The tank pack's tracks are a band with a scrolling texture, as OFP's and Arma 3's are (selections pasoffsetl/p, the
pieces under the road wheels podkolol/p: owner, 2026-10-31, "check how it is done in arma 3"). The texture is the
model's own ground run seen from below -- the tread side -- over <links> link pitches from <y0>, across x <x0> .. <x1>
(Blender units), so it repeats seamlessly along the band. Flat light: the texture's albedo, as the model's.
"""

import sys

import bpy

argv = sys.argv[sys.argv.index("--") + 1:]
gltf, out = argv[0], argv[1]
x0, x1, y0, pitch, links = float(argv[2]), float(argv[3]), float(argv[4]), float(argv[5]), int(argv[6])
prefix = argv[7] if len(argv) > 7 else "Tracks1"   # the track's objects (the T-72's Tracks1_*, the M60's track_*)
turn = float(argv[8]) if len(argv) > 8 else 0.0     # the model turned so it runs along y, as the exporter turns it
y1 = y0 + pitch * links
bpy.ops.wm.read_factory_settings(use_empty=True)
bpy.ops.import_scene.gltf(filepath=gltf)
if turn:
    import math
    from mathutils import Matrix
    for o in [o for o in bpy.context.scene.objects if o.parent is None]:
        o.matrix_world = Matrix.Rotation(math.radians(turn), 4, 'Z') @ o.matrix_world
    bpy.context.view_layer.update()
for o in list(bpy.context.scene.objects):
    if o.type == 'MESH' and not o.name.startswith(prefix):
        bpy.data.objects.remove(o, do_unlink=True)
# only the ground run under the window (a little past it, so links cut by the window's edges are whole in the picture)
import bmesh  # noqa: E402
for o in [o for o in bpy.context.scene.objects if o.type == 'MESH']:
    bm = bmesh.new()
    bm.from_mesh(o.data)
    bm.transform(o.matrix_world)
    gone = [f for f in bm.faces if not (x0 - 0.05 < f.calc_center_median().x < x1 + 0.05 and
                                        y0 - 0.3 < f.calc_center_median().y < y1 + 0.3 and
                                        f.calc_center_median().z < 0.12)]
    bmesh.ops.delete(bm, geom=gone, context='FACES')
    bm.transform(o.matrix_world.inverted())
    bm.to_mesh(o.data)
    bm.free()
scene = bpy.context.scene
cam_data = bpy.data.cameras.new("tile")
cam_data.type = 'ORTHO'
cam_data.ortho_scale = max(x1 - x0, y1 - y0)
cam = bpy.data.objects.new("tile", cam_data)
scene.collection.objects.link(cam)
cam.location = ((x0 + x1) / 2, (y0 + y1) / 2, -2.0)
cam.rotation_euler = (3.14159265, 0.0, 0.0)  # looking up at the tread
scene.camera = cam
scene.render.engine = 'BLENDER_WORKBENCH'
scene.display.shading.light = 'FLAT'
scene.display.shading.color_type = 'TEXTURE'
scene.render.film_transparent = False
scene.world = bpy.data.worlds.new("w")
scene.world.color = (0.03, 0.03, 0.03)
px = 128
scene.render.resolution_x = int(round(px * (x1 - x0) / cam_data.ortho_scale)) if x1 - x0 < y1 - y0 else px
scene.render.resolution_y = 1024
scene.render.resolution_x = 128
cam_data.ortho_scale = y1 - y0
scene.render.pixel_aspect_x = 1.0
cam_data.sensor_fit = 'VERTICAL'
scene.render.pixel_aspect_y = ((y1 - y0) / 1024) / ((x1 - x0) / 128)
scene.render.filepath = out
scene.render.image_settings.file_format = 'PNG'
bpy.ops.render.render(write_still=True)
print("WROTE", out)
