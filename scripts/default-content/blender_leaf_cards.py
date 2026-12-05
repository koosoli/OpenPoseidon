"""Leaf-and-twig cards for the generated trees, modelled and rendered in Blender (run with
`blender --background --factory-startup --python blender_leaf_cards.py -- <out dir>`).

Owner, 2026-10-31: the crowns read as "bad cutout" -- every species wore one of two borrowed leaf sheets.
These cards are our own: a branchlet per species (oak, beech, birch, maple) with real leaf outlines --
lobed, oval and pointed, toothed-ovate, palmate -- built as 3D geometry (folded along the midrib, curled,
tilted on their petioles), and rendered orthographically top-down on a square card whose stem enters at
the bottom centre (generate_trees.py hangs a card from that point). Three passes per species:

* <sp>_albedo.png  RGBA, unlit colour (per-leaf hue/value variation, lighter midrib and veins,
  darker margins) times a short-range AO (leaves shading the leaves below) with the leaves' coverage in alpha;
* <sp>_height.png  16-bit grey, the surface height towards the camera (the fold, the curl, the tilt),
  which generate_trees.py turns into the card's normal map;

No third-party image or model is used; the geometry and colours are generated here.
"""

import math
import os
import random
import sys

import bpy
from mathutils import Vector

OUT = sys.argv[sys.argv.index("--") + 1] if "--" in sys.argv else os.getcwd()
RES = 1024

# species: leaf outline kind, leaf length (card units: a card is ~1.3 m, so 0.08 = ~10 cm), colours
SPECIES = {
    "oak": dict(kind="lobed", length=0.085, width=0.36, base=(0.050, 0.110, 0.022), leaves=7, twigs=9),
    "beech": dict(kind="oval", length=0.072, width=0.30, base=(0.060, 0.135, 0.025), leaves=9, twigs=10),
    "birch": dict(kind="ovate", length=0.055, width=0.42, base=(0.080, 0.150, 0.030), leaves=9, twigs=11),
    "maple": dict(kind="palmate", length=0.095, width=1.0, base=(0.055, 0.125, 0.024), leaves=5, twigs=8),
}


def outline_width(kind, u):
    """Half-width (fraction of the leaf length) of the blade at u along the midrib (0 base, 1 tip)."""
    if kind == "lobed":  # oak: rounded lobes, deep sinuses, widest past the middle
        env = math.sin(math.pi * min(u, 1.0) ** 0.85) * (0.75 + 0.35 * u)
        lobes = 0.55 + 0.45 * abs(math.sin(math.pi * 4.5 * u)) ** 0.6
        return 0.36 * env * lobes
    if kind == "oval":  # beech: oval, pointed tip, wavy margin
        return 0.30 * math.sin(math.pi * u ** 0.8) * (1 + 0.04 * math.sin(math.pi * 14 * u))
    if kind == "ovate":  # birch: broad base, long tip, toothed
        env = 2.6 * (u ** 0.45) * (1 - u) ** 1.1
        return 0.42 * env * (1 + 0.07 * abs(math.sin(math.pi * 22 * u)))
    raise ValueError(kind)


def palmate_radius(theta):
    """Maple: five pointed lobes around the petiole (theta 0 = along the leaf's axis)."""
    lobe = abs(math.cos(2.5 * theta)) ** 0.7
    teeth = 1 + 0.06 * abs(math.sin(9 * theta))
    back = 1.0 if abs(theta) < 2.3 else 0.55  # the notch around the petiole
    return 0.5 * (0.35 + 0.65 * lobe) * teeth * back


def leaf_mesh(kind, rng):
    """Vertices (x along the midrib, y across, z up), faces, and a per-vertex shade (veins, margin)."""
    verts, faces, shade = [], [], []
    fold = rng.uniform(0.08, 0.2)   # V-fold along the midrib
    curl = rng.uniform(-0.15, 0.25)  # tip curling up or down
    if kind == "palmate":
        rings, spokes = 7, 72
        verts.append((0.0, 0.0, 0.0))
        shade.append(1.08)
        for r in range(1, rings + 1):
            t = r / rings
            for s in range(spokes):
                th = -math.pi + 2 * math.pi * s / spokes
                rad = palmate_radius(th) * t
                x, y = rad * math.cos(th) + 0.42, rad * math.sin(th)
                z = -fold * abs(math.sin(th * 2.5)) * t * 0.3 + curl * t * t * 0.3
                verts.append((x, y, z))
                vein = max(0.0, 1 - abs(math.sin(2.5 * th)) * 9) * 0.1
                shade.append(1.0 + vein - 0.18 * max(0.0, t - 0.8) / 0.2)
        for r in range(rings):
            for s in range(spokes):
                s1 = (s + 1) % spokes
                if r == 0:
                    faces.append((0, 1 + s, 1 + s1))
                else:
                    a, b = 1 + (r - 1) * spokes, 1 + r * spokes
                    faces.append((a + s, b + s, b + s1, a + s1))
        return verts, faces, shade
    rows, cols = 22, 5
    for i in range(rows + 1):
        u = i / rows
        w = outline_width(kind, u)
        for j in range(-cols, cols + 1):
            v = j / cols
            x, y = u, v * w
            z = -fold * abs(v) * w + curl * u * u * 0.4
            verts.append((x, y, z))
            # midrib and lateral veins lighter, the margin a little darker
            lateral = max(0.0, 1 - abs(((u * 9 - abs(v) * 1.4) % 1.0) - 0.5) * 9)
            shade.append(1.0 + (0.35 if j == 0 else 0.0) + 0.18 * lateral * (1 - abs(v)) - 0.25 * abs(v) ** 6)
    n = 2 * cols + 1
    for i in range(rows):
        for j in range(n - 1):
            a = i * n + j
            faces.append((a, a + n, a + n + 1, a + 1))
    return verts, faces, shade


def add_object(name, verts, faces, colors, mat):
    mesh = bpy.data.meshes.new(name)
    mesh.from_pydata(verts, [], faces)
    mesh.update()
    attr = mesh.color_attributes.new("col", "FLOAT_COLOR", "POINT")
    for k, c in enumerate(colors):
        attr.data[k].color = (*c, 1.0)
    obj = bpy.data.objects.new(name, mesh)
    obj.data.materials.append(mat)
    bpy.context.scene.collection.objects.link(obj)
    return obj


def cylinder(p0, p1, r0, r1, sides=6):
    d = (p1 - p0)
    length = d.length
    d.normalize()
    up = Vector((0, 0, 1)) if abs(d.z) < 0.9 else Vector((1, 0, 0))
    a = d.cross(up).normalized()
    b = d.cross(a).normalized()
    verts, faces = [], []
    for k, (p, r) in enumerate(((p0, r0), (p1, r1))):
        for s in range(sides):
            t = 2 * math.pi * s / sides
            verts.append(tuple(p + (a * math.cos(t) + b * math.sin(t)) * r))
    for s in range(sides):
        s1 = (s + 1) % sides
        faces.append((s, s1, sides + s1, sides + s))
    return verts, faces


def build(sp, spec, mat, seed):
    rng = random.Random(seed)
    base_col = Vector(spec["base"])
    stem_col = (0.16, 0.12, 0.07)
    all_v, all_f, all_c = [], [], []

    def emit(verts, faces, colors):
        o = len(all_v)
        all_v.extend(verts)
        all_f.extend(tuple(o + i for i in f) for f in faces)
        all_c.extend(colors)

    # main stem from the bottom centre, slightly curved
    main = [Vector((0.0, 0.02, 0.0))]
    ang = rng.uniform(-0.15, 0.15)
    for k in range(10):
        ang += rng.uniform(-0.08, 0.08)
        main.append(main[-1] + Vector((math.sin(ang), math.cos(ang), 0.0)) * 0.085)
    for k in range(len(main) - 1):
        r = 0.006 * (1 - k / len(main)) + 0.0015
        v, f = cylinder(main[k], main[k + 1], r, r * 0.9)
        emit(v, f, [stem_col] * len(v))
    # side twigs, alternating
    for t in range(spec["twigs"]):
        at = 0.18 + 0.75 * t / spec["twigs"]
        k = min(int(at * (len(main) - 1)), len(main) - 2)
        p0 = main[k].lerp(main[k + 1], 0.5)
        side = 1 if t % 2 == 0 else -1
        tw_ang = side * rng.uniform(0.6, 1.0) * (1.0 - 0.35 * at)
        length = rng.uniform(0.2, 0.34) * (1.1 - 0.5 * at)
        pts = [p0]
        a = math.atan2(1, 0) - tw_ang
        for s in range(6):
            a += rng.uniform(-0.1, 0.1)
            pts.append(pts[-1] + Vector((math.cos(a), math.sin(a), rng.uniform(-0.02, 0.02))) * (length / 6))
        for s in range(len(pts) - 1):
            v, f = cylinder(pts[s], pts[s + 1], 0.0028, 0.0018, 5)
            emit(v, f, [stem_col] * len(v))
        # leaves along the twig, alternating, plus one at its tip
        n_leaves = spec["leaves"]
        for li in range(n_leaves):
            q = (li + 0.6) / n_leaves
            s = min(int(q * (len(pts) - 1)), len(pts) - 2)
            pos = pts[s].lerp(pts[s + 1], (q * (len(pts) - 1)) % 1.0)
            tw_dir = (pts[s + 1] - pts[s]).normalized()
            lside = 1 if li % 2 == 0 else -1
            leaf_dir_ang = math.atan2(tw_dir.y, tw_dir.x) + lside * rng.uniform(0.5, 0.95) * (0.0 if li == n_leaves - 1 else 1.0)
            emit_leaf(emit, spec, rng, base_col, pos, leaf_dir_ang)
    # a few leaves on the main stem's top
    for li in range(4):
        pos = main[-1 - li]
        emit_leaf(emit, spec, rng, base_col, pos, math.pi / 2 + rng.uniform(-0.9, 0.9))
    add_object(sp, all_v, all_f, all_c, mat)


def emit_leaf(emit, spec, rng, base_col, pos, ang):
    verts, faces, shade = leaf_mesh(spec["kind"], rng)
    size = spec["length"] * rng.uniform(0.75, 1.2)
    tilt = rng.uniform(-0.6, 0.6)  # roll about the leaf's own axis
    pitch = rng.uniform(-0.25, 0.35)
    # per-leaf colour: hue and value jitter, now and then a yellower or darker leaf
    jitter = Vector((rng.uniform(-0.012, 0.016), rng.uniform(-0.02, 0.02), rng.uniform(-0.006, 0.006)))
    # a real spray is not one green: sunlit outer leaves pale and yellowish, inner ones deep and bluish,
    # with a wide value spread (owner, 2026-10-31: "no contrast, looks like a children's game")
    val = rng.uniform(0.5, 1.35) ** 1.2
    col = (base_col + jitter) * val
    r = rng.random()
    if r < 0.12:
        col = col * 0.65 + Vector((0.16, 0.15, 0.04)) * 0.35
    elif r < 0.30:
        col = col * 0.6 + Vector((0.012, 0.030, 0.022)) * 0.4
    ca, sa = math.cos(ang), math.sin(ang)
    out_v, out_c = [], []
    petiole = 0.012
    for (x, y, z), sh in zip(verts, shade):
        # roll and pitch in leaf space, then scale and rotate into the card plane
        y2 = y * math.cos(tilt) - z * math.sin(tilt)
        z2 = y * math.sin(tilt) + z * math.cos(tilt)
        x2 = x * math.cos(pitch) - z2 * math.sin(pitch)
        z3 = x * math.sin(pitch) + z2 * math.cos(pitch)
        lx, ly, lz = (x2 * size + petiole), y2 * size, z3 * size
        out_v.append((pos.x + lx * ca - ly * sa, pos.y + lx * sa + ly * ca, pos.z + lz + 0.004))
        out_c.append(tuple(max(0.0, min(1.0, c * sh)) for c in col))
    emit(out_v, faces, out_c)


def material(mode):
    mat = bpy.data.materials.new(f"leaf_{mode}")
    mat.use_nodes = True
    nt = mat.node_tree
    for n in list(nt.nodes):
        nt.nodes.remove(n)
    out = nt.nodes.new("ShaderNodeOutputMaterial")
    emis = nt.nodes.new("ShaderNodeEmission")
    if mode == "albedo":
        attr = nt.nodes.new("ShaderNodeVertexColor")
        attr.layer_name = "col"
        # fine mottling across each leaf (cells, light spots, a slightly glossy patchiness)
        noise = nt.nodes.new("ShaderNodeTexNoise")
        noise.inputs["Scale"].default_value = 260.0
        noise.inputs["Detail"].default_value = 6.0
        ramp = nt.nodes.new("ShaderNodeMapRange")
        ramp.inputs["To Min"].default_value = 0.78
        ramp.inputs["To Max"].default_value = 1.22
        mul = nt.nodes.new("ShaderNodeVectorMath")
        mul.operation = "SCALE"
        nt.links.new(noise.outputs["Fac"], ramp.inputs["Value"])
        nt.links.new(attr.outputs["Color"], mul.inputs[0])
        nt.links.new(ramp.outputs["Result"], mul.inputs["Scale"])
        # contact shadow between the layered leaves and along the twigs: the depth that makes a spray read
        # as leaves over leaves instead of one flat sticker
        ao = nt.nodes.new("ShaderNodeAmbientOcclusion")
        ao.samples = 16
        ao.inputs["Distance"].default_value = 0.035
        pw = nt.nodes.new("ShaderNodeMath")
        pw.operation = "POWER"
        pw.inputs[1].default_value = 1.8
        mul2 = nt.nodes.new("ShaderNodeVectorMath")
        mul2.operation = "SCALE"
        nt.links.new(ao.outputs["AO"], pw.inputs[0])
        nt.links.new(mul.outputs["Vector"], mul2.inputs[0])
        nt.links.new(pw.outputs["Value"], mul2.inputs["Scale"])
        nt.links.new(mul2.outputs["Vector"], emis.inputs["Color"])
    else:  # height: the surface's z (card units), mapped 0.5 +- 0.1 m around the card plane
        geo = nt.nodes.new("ShaderNodeNewGeometry")
        sep = nt.nodes.new("ShaderNodeSeparateXYZ")
        mp = nt.nodes.new("ShaderNodeMapRange")
        mp.inputs["From Min"].default_value = -0.05
        mp.inputs["From Max"].default_value = 0.05
        nt.links.new(geo.outputs["Position"], sep.inputs["Vector"])
        nt.links.new(sep.outputs["Z"], mp.inputs["Value"])
        nt.links.new(mp.outputs["Result"], emis.inputs["Color"])
    nt.links.new(emis.outputs["Emission"], out.inputs["Surface"])
    return mat


def main():
    bpy.ops.wm.read_factory_settings(use_empty=True)
    scene = bpy.context.scene
    scene.render.engine = "CYCLES"
    scene.cycles.device = "CPU"
    scene.cycles.samples = 24
    scene.render.resolution_x = RES
    scene.render.resolution_y = RES
    scene.render.film_transparent = True
    scene.view_settings.view_transform = "Standard"
    scene.display_settings.display_device = "sRGB"
    cam_data = bpy.data.cameras.new("cam")
    cam_data.type = "ORTHO"
    cam_data.ortho_scale = 1.0
    cam = bpy.data.objects.new("cam", cam_data)
    cam.location = (0.0, 0.5, 2.0)
    scene.collection.objects.link(cam)
    scene.camera = cam
    mats = {m: material(m) for m in ("albedo", "height")}
    os.makedirs(OUT, exist_ok=True)
    for i, (sp, spec) in enumerate(SPECIES.items()):
        for o in list(scene.collection.objects):
            if o.type == "MESH":
                bpy.data.objects.remove(o, do_unlink=True)
        build(sp, spec, mats["albedo"], 1000 + i)
        obj = bpy.data.objects[sp]
        for mode in ("albedo", "height"):
            obj.data.materials[0] = mats[mode]
            if mode == "albedo":
                scene.render.image_settings.color_depth = "8"
                scene.view_settings.view_transform = "Standard"
            else:
                scene.render.image_settings.color_depth = "16"
                scene.view_settings.view_transform = "Raw" if "Raw" in [t.identifier for t in type(scene.view_settings).bl_rna.properties["view_transform"].enum_items] else "Standard"
            scene.render.image_settings.file_format = "PNG"
            scene.render.image_settings.color_mode = "RGBA"
            scene.render.filepath = os.path.join(OUT, f"{sp}_{mode}.png")
            bpy.ops.render.render(write_still=True)
        print("LEAFCARD", sp, len(obj.data.vertices))


main()
