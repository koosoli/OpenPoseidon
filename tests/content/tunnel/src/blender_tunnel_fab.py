"""Blender (5.x): ein gekauftes Tunnel-Asset auf unsere Tunnel-Kit-Teile setzen und das Fab-Paket vorbereiten.

Die Funktions-LODs (Kollision, Roadway, KI-Pfade, Gelaendeloecher) kommen immer aus generate_tunnel_kit.py; aus dem
Asset werden nur die sichtbaren Modelle und Texturen uebernommen (wie @OP_Tanks die Retail-LODs behaelt).
Laeuft komplett beim Nutzer; die Daten des Assets gehen an keinen KI-Dienst (Fab-Kennzeichnung "NoAI").

Schritte (siehe LIESMICH-Fab.txt):
  vorbereiten:  blender --python blender_tunnel_fab.py -- vorbereiten "<ue-export-Ordner>"
                legt fuer jedes Kit-Teil ein Ziel "OP_<teil>" mit Hilfslinien an (Waende grau, Boden gruen,
                Gelaendeloch blau/rot) und importiert alle FBX aus dem Unreal-Export samt Texturen in die
                Sammlung "Fab Import" (nebeneinander, damit man sie sieht). Gibt es layout.json (Demo-Karte),
                steht der Tunnel ausserdem so zusammengesetzt wie im Original in der Sammlung "Fab Demo-Anordnung"
                -- mit seinen Lichtern (Blender-Lichter) und Abziehbildern (Platzhalter decal_*).
  von Hand:     die passenden Fab-Teile auf die Hilfslinien ziehen, drehen, ggf. skalieren und mit Strg+P an das
                Ziel "OP_<teil>" haengen (mehrere Objekte je Teil erlaubt) -- aus "Fab Import" oder gleich aus der
                Demo-Anordnung. Lichter ebenso anhaengen: sie werden die Deckenleuchten des Teils (Ort und Farbe);
                ein Teil ohne Licht behaelt die Leuchtenorte des Kits. Hilfslinien nicht exportieren -- sie
                heissen guide_* und werden ignoriert. Datei speichern.
  bauen:        blender "<datei>.blend" --background --python blender_tunnel_fab.py -- bauen "<stage-Ordner>"
                [--max-dreiecke 0] [--max-textur 4096] [--leuchten 1] [--ao 1] [--tint 1]
                [--titel "Underground Tunnel"] [--verkaeufer "MacKenzie Shirk"] [--url ...]
                schreibt MLOD-Modelle, PAA-Texturen (+ _nohq-Normalen), config.cpp, LICENSE-FAB.md nach stage;
                danach "Fab-Paket bauen.cmd" (ODOL + PBO, nur kompiliert).

Vollstaendig (Wunsch des Eigentuemers, 07.11.2026): alle Texturen und alle 3D-Teile des Assets bleiben erhalten.
  - Standard: KEINE Reduktion der Dreiecke (--max-dreiecke 0). Eine Zahl > 0 reduziert nur, wenn ein Teil mehr hat.
  - Texturen in voller Aufloesung bis --max-textur (Standard 4096; Kanten auf die naechste Zweierpotenz AUFgerundet,
    damit nichts kleiner wird), Alphakanal bleibt (Gitter, Kabel, Abziehbilder).
  - Jedes Material bekommt seine Farb- und Normalenkarte. Was die Engine (noch) nicht als eigene Karte darstellt, wird
    in die Farbe eingerechnet, soweit das geht: Leuchtkarte (--leuchten, addiert, Lampenscheiben wirken hell),
    Umgebungsverdeckung (--ao, auch der R-Kanal gepackter ORM-Karten, multipliziert), Farbton-Parameter "*Tint*" aus
    Unreal (--tint). Rauheit, Metall, Hoehe und unbekannte Karten stehen mit Namen im bericht.txt -- nichts davon wird
    stillschweigend verworfen.
  - Ein Kit-Teil, dem kein Fab-Modell angehaengt ist (etwa die Abschlusswand oder die Einfahrt, wenn das Asset keine
    hat), bekommt die eigene Betonoptik: das Paket ist immer vollstaendig.

Achsen: Blender x rechts, y vorn, z oben = Modell x, z, y (Modell: y oben, z vorn). Der Ursprung eines Ziels ist
die Gelaendehoehe ueber der Tunnelmitte; der Tunnelboden liegt 5 m darunter.
"""

import json
import math
import os
import sys
from pathlib import Path

import bpy
import numpy as np
from mathutils import Matrix

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import generate_tunnel_kit as kit  # noqa: E402

MAX_TEX = 4096
SPACING = 40.0


def args():
    a = sys.argv[sys.argv.index("--") + 1:] if "--" in sys.argv else []
    if not a:
        raise SystemExit("Aufruf: ... -- vorbereiten <ue-export> | bauen <stage>")
    opts = {"max": 0, "maxtex": MAX_TEX, "leuchten": 1, "ao": 1, "tint": 1,
            "titel": "Underground Tunnel", "verkaeufer": "MacKenzie Shirk",
            "url": "https://www.fab.com/listings/6c9e3f18-0b5e-4240-9aea-eecb515175c1"}
    rest = a[2:]
    for i in range(0, len(rest) - 1, 2):
        k = rest[i].lstrip("-")
        if k == "max-dreiecke":
            opts["max"] = int(rest[i + 1])
        elif k == "max-textur":
            opts["maxtex"] = int(rest[i + 1])
        elif k in ("leuchten", "ao", "tint"):
            opts[k] = int(rest[i + 1])
        elif k in ("titel", "verkaeufer", "url"):
            opts[k] = rest[i + 1]
    return a[0], (a[1] if len(a) > 1 else ""), opts


def m2b(p):
    """Modell (x, y, z) -> Blender (x, z, y)."""
    return (p[0], p[2], p[1])


# ---- vorbereiten ---------------------------------------------------------------------------------------------

def coll(name):
    c = bpy.data.collections.get(name) or bpy.data.collections.new(name)
    if c.name not in bpy.context.scene.collection.children:
        bpy.context.scene.collection.children.link(c)
    return c


def mat(name, rgba):
    m = bpy.data.materials.get(name) or bpy.data.materials.new(name)
    m.diffuse_color = rgba
    return m


def guide_mesh(name, verts, faces, material, parent, c, wire=False):
    me = bpy.data.meshes.new(name)
    me.from_pydata([m2b(v) for v in verts], [], faces)
    me.materials.append(material)
    ob = bpy.data.objects.new(name, me)
    ob.parent = parent
    ob.display_type = "WIRE" if wire else "SOLID"
    ob.hide_render = True
    ob.hide_select = True
    c.objects.link(ob)
    return ob


def guides():
    c = coll("OP Tunnel Ziele")
    wall, floor, hole_h, hole_v = (mat("guide_wand", (0.5, 0.5, 0.5, 0.35)), mat("guide_boden", (0.2, 0.8, 0.2, 0.6)),
                                   mat("guide_loch_verdeckt", (0.1, 0.3, 1, 1)), mat("guide_loch_offen", (1, 0.1, 0.1, 1)))
    for i, p in enumerate(kit.pieces()):
        name = "OP_" + p.name
        if bpy.data.objects.get(name):
            continue
        e = bpy.data.objects.new(name, None)
        e.empty_display_type = "ARROWS"
        e.empty_display_size = 3
        e.location = (i * SPACING, 0, 0)
        c.objects.link(e)
        verts, faces = [], []
        for b in p.solids:
            for q in kit.box_quads(*b):
                faces.append([len(verts) + k for k in range(4)])
                verts += q
        guide_mesh(f"guide_{p.name}_waende", verts, faces, wall, e, c, wire=True)
        verts, faces = [], []
        for q in p.floors:
            faces.append([len(verts) + k for k in range(len(q))])
            verts += [(x, y + 0.01, z) for x, y, z in q]
        guide_mesh(f"guide_{p.name}_boden", verts, faces, floor, e, c)
        for k, (poly, visible) in enumerate(p.holes):
            verts = [(x, 0.02, z) for x, z in poly]
            guide_mesh(f"guide_{p.name}_loch{k}", verts, [list(range(len(verts)))], hole_v if visible else hole_h, e, c,
                       wire=True)
    print(f"Ziele angelegt: {', '.join('OP_' + p.name for p in kit.pieces())}")


KINDS = [  # (Art, Kennzeichen im Parameter- oder Dateinamen) -- die Reihenfolge zaehlt
    ("orm", ("orm", "_arm.", "_arm_", "occlusionroughnessmetal", "_rma.", "_mra.", "roughnessmetallicao")),
    ("emissive", ("emissive", "emission", "_e.", "glow")),
    ("ao", ("ambientocclusion", "ambient_occlusion", "_ao.", "_ao_", " ao", "occlusion")),
    ("roughness", ("roughness", "_r.", "_rough")),
    ("metallic", ("metallic", "metalness", "_m.", "_metal")),
    ("opacity", ("opacity", "alpha", "_mask.", "_o.")),
    ("height", ("height", "displacement", "_h.", "_disp", "parallax")),
    ("base", ("basecolor", "base_color", "albedo", "diffuse", "_bc", "_d.", "color", "_alb", "_col")),
]


def classify(param, path):
    s = (param + " " + (path or "")).lower()
    if "normal" in s or s.endswith("_n") or "_n." in s or "_nrm" in s:
        return "normal"
    for kind, keys in KINDS:
        if any(k in s for k in keys):
            return kind
    return None


def named(d, *words):
    """(Name, Wert) des ersten Eintrags in d, dessen Name eines der Woerter enthaelt (Gross/klein egal)."""
    for k, v in (d or {}).items():
        if any(w in k.lower() for w in words):
            return k, v
    return None, None


def ue_matrix(entry, offset):
    """Unreal-Platzierung (layout.json) -> Blender-Matrix. Der FBX-Export spiegelt y (Unreal ist linkshaendig): ein
    Modellpunkt (a, b, c) liegt in Blender bei (a, -b, c). Daher die Spalten S*vorn, -S*rechts, S*oben mit
    S = diag(1, -1, 1); der Ort (x, -y, z)."""
    f, r, u = entry.get("axes") or [[1, 0, 0], [0, 1, 0], [0, 0, 1]]
    sx, sy, sz = entry.get("scale", [1, 1, 1])
    x, y, z = entry["pos_m"]
    c0 = (f[0] * sx, -f[1] * sx, f[2] * sx)
    c1 = (-r[0] * sy, r[1] * sy, -r[2] * sy)
    c2 = (u[0] * sz, -u[1] * sz, u[2] * sz)
    return Matrix(((c0[0], c1[0], c2[0], x + offset[0]),
                   (c0[1], c1[1], c2[1], -y + offset[1]),
                   (c0[2], c1[2], c2[2], z + offset[2]),
                   (0, 0, 0, 1)))


def demo_layout(export_dir, roots):
    """Die Demo-Karte nachstellen: jedes Teil an seinem Ort (verknuepfte Kopien der Importe), die Lichter als
    Blender-Lichter, die Abziehbilder als Platzhalter. Liegt 60 m neben den Zielen."""
    lj = Path(export_dir) / "layout.json"
    if not lj.exists():
        return
    data = json.loads(lj.read_text(encoding="utf-8"))
    if isinstance(data, list):  # erstes Format: nur Teile
        data = {"meshes": data, "lights": [], "decals": []}
    entries = data.get("meshes", []) + data.get("lights", []) + data.get("decals", [])
    if not entries:
        return
    lo = [min(e["pos_m"][k] for e in entries) for k in range(3)]
    hi_y = max(e["pos_m"][1] for e in entries)
    offset = (-lo[0], 60.0 + hi_y, -lo[2])  # Blender-y = -Unreal-y: der Aufbau beginnt bei y = 60
    c = coll("Fab Demo-Anordnung")
    placed, missing = 0, set()
    for e in data.get("meshes", []):
        rs = roots.get(e["mesh"])
        if not rs:
            missing.add(e["mesh"])
            continue
        mw = ue_matrix(e, offset)
        for ob, m0 in rs:
            dup = ob.copy()  # verknuepfte Kopie: dieselben Mesh-Daten
            dup.parent = None
            c.objects.link(dup)
            dup.matrix_world = mw @ m0
            dup["op_demo"] = e.get("actor", "")
        placed += 1
    kinds = {"PointLightComponent": "POINT", "SpotLightComponent": "SPOT", "RectLightComponent": "AREA"}
    nl = 0
    for e in data.get("lights", []):
        kind = kinds.get(e.get("kind"))
        if kind is None:
            continue  # Sonne, Himmelslicht: gibt es unter der Erde nicht
        ld = bpy.data.lights.new(f"licht_{e.get('actor', nl)}", kind)
        ld.color = [min(1.0, max(0.0, ch)) ** 2.2 for ch in e.get("color_srgb", [1, 1, 1])]
        ld.energy = 100.0
        if kind == "SPOT" and "outer_cone_angle" in e:
            ld.spot_size = math.radians(min(179.0, 2 * float(e["outer_cone_angle"])))
        ob = bpy.data.objects.new(ld.name, ld)
        ob.matrix_world = ue_matrix(e, offset)
        for k in ("intensity", "intensity_units", "attenuation_radius"):
            if k in e:
                ob["ue_" + k] = e[k] if isinstance(e[k], (int, float)) else str(e[k])
        c.objects.link(ob)
        nl += 1
    nd = 0
    for e in data.get("decals", []):
        ob = bpy.data.objects.new(f"decal_{e.get('material') or 'ohne'}", None)
        ob.empty_display_type = "CUBE"
        half = [max(0.01, v / 2) for v in e.get("size_m", [0.2, 0.2, 0.2])]
        ob.matrix_world = ue_matrix(e, offset) @ Matrix.Diagonal((half[0], half[1], half[2], 1.0))
        c.objects.link(ob)
        nd += 1
    print(f"Demo-Anordnung: {placed} Teile, {nl} Lichter, {nd} Abziehbilder"
          + (f"; ohne Modell im Export: {', '.join(sorted(missing))}" if missing else ""))


def import_ue(export_dir):
    export_dir = Path(export_dir)
    c = coll("Fab Import")
    materials = {}
    mj = export_dir / "materials.json"
    if mj.exists():
        materials = json.loads(mj.read_text(encoding="utf-8"))
    fbx = sorted((export_dir / "meshes").glob("*.fbx"))
    roots = {}  # Mesh-Name -> [(Objekt, Lage direkt nach dem Import)] fuer die Demo-Anordnung
    for i, f in enumerate(fbx):
        before = set(bpy.data.objects)
        bpy.ops.import_scene.fbx(filepath=str(f))
        new = [o for o in bpy.data.objects if o not in before]
        for o in new:
            for cc in list(o.users_collection):
                cc.objects.unlink(o)
            c.objects.link(o)
            if o.parent is None:
                if o.type == "MESH":
                    roots.setdefault(f.stem, []).append((o, o.matrix_world.copy()))
                o.location = (i % 8 * 15.0, -30.0 - (i // 8) * 15.0, 0)
    for m in bpy.data.materials:
        params = materials.get(m.name) or materials.get(m.name.rsplit(".", 1)[0])
        if not params:
            continue
        m.use_nodes = True
        nt = m.node_tree
        bsdf = next((n for n in nt.nodes if n.type == "BSDF_PRINCIPLED"), None)
        if bsdf is None:
            continue
        scalars, vectors = params.get("_scalars", {}), params.get("_vectors", {})
        tname, tint = named(vectors, "tint")
        if tint:
            m["op_tint"] = list(tint[:3])
            m["op_tint_param"] = tname

        def link(out, inp):
            if inp in bsdf.inputs and not bsdf.inputs[inp].is_linked:
                nt.links.new(out, bsdf.inputs[inp])
        for pname, info in params.items():
            if pname.startswith("_") or not isinstance(info, dict) or not info.get("file"):
                continue
            kind = classify(pname, info.get("file"))
            img_path = export_dir / "textures" / info["file"]
            if not img_path.exists():
                continue
            img = bpy.data.images.load(str(img_path), check_existing=True)
            tex = nt.nodes.new("ShaderNodeTexImage")
            tex.image = img
            tex.label = f"op_{kind or 'unbekannt'}:{pname}"
            if kind not in (None, "base"):
                img.colorspace_settings.name = "Non-Color"
            if kind == "base":
                link(tex.outputs["Color"], "Base Color")
            elif kind == "normal":
                # der FBX-Import legt oft schon einen leeren Normal-Map-Knoten vor den Shader: dann die Karte dort
                # einstecken, sonst einen anlegen
                nm = next((lk.from_node for lk in bsdf.inputs["Normal"].links if lk.from_node.type == "NORMAL_MAP"),
                          None)
                if nm is None and not bsdf.inputs["Normal"].is_linked:
                    nm = nt.nodes.new("ShaderNodeNormalMap")
                    nt.links.new(nm.outputs["Normal"], bsdf.inputs["Normal"])
                if nm is not None and not nm.inputs["Color"].is_linked:
                    nt.links.new(tex.outputs["Color"], nm.inputs["Color"])
            elif kind == "emissive":
                img.colorspace_settings.name = "sRGB"
                link(tex.outputs["Color"], "Emission Color")
                _, strength = named(scalars, "emissive", "emission", "glow")
                if "Emission Strength" in bsdf.inputs:
                    bsdf.inputs["Emission Strength"].default_value = min(50.0, max(0.0, strength)) if strength else 1.0
            elif kind == "roughness":
                link(tex.outputs["Color"], "Roughness")
            elif kind == "metallic":
                link(tex.outputs["Color"], "Metallic")
            elif kind == "opacity":
                link(tex.outputs["Color"], "Alpha")
            elif kind == "orm":  # gepackt: R = Verdeckung, G = Rauheit, B = Metall
                sep = nt.nodes.new("ShaderNodeSeparateColor")
                nt.links.new(tex.outputs["Color"], sep.inputs["Color"])
                link(sep.outputs["Green"], "Roughness")
                link(sep.outputs["Blue"], "Metallic")
            # ao, height, unbekannt: nur der beschriftete Knoten (bauen rechnet AO ein und nennt den Rest)
    print(f"{len(fbx)} FBX importiert ({export_dir})")
    demo_layout(export_dir, roots)


# ---- bauen ---------------------------------------------------------------------------------------------------

def upstream_image(socket):
    """Das erste Bild hinter einem Shader-Eingang (auch durch Normal-Map- oder andere Knoten hindurch)."""
    seen = set()
    stack = [l.from_node for l in socket.links]
    while stack:
        n = stack.pop()
        if n in seen:
            continue
        seen.add(n)
        if n.type == "TEX_IMAGE" and n.image:
            return n.image
        for inp in n.inputs:
            stack += [l.from_node for l in inp.links]
    return None


def image_array(img, max_tex=None, size=None):
    """Bild als uint8 HxWx4, oben-links zuerst, hoechstens max_tex, Kanten auf Zweierpotenzen AUFgerundet
    (size = (Breite, Hoehe): genau diese Groesse, fuer Karten, die in eine andere eingerechnet werden)."""
    max_tex = max_tex or MAX_TEX
    w, h = img.size
    tw = min(max_tex, 1 << max(2, int(math.ceil(math.log2(max(w, 4)) - 1e-9))))
    th = min(max_tex, 1 << max(2, int(math.ceil(math.log2(max(h, 4)) - 1e-9))))
    if size:
        tw, th = size
    src = img
    if (w, h) != (tw, th):
        src = img.copy()
        src.scale(tw, th)
    px = np.empty(tw * th * 4, np.float32)
    src.pixels.foreach_get(px)
    if src is not img:
        bpy.data.images.remove(src)
    return np.clip(px.reshape(th, tw, 4)[::-1] * 255 + 0.5, 0, 255).astype(np.uint8)


def normal_nohq(rgba):
    """Normalenkarte (Unreal: DirectX, gruen nach unten) -> Engine-Layout G = y, B = z, A = x."""
    x = rgba[..., 0].astype(np.float32) / 127.5 - 1
    y = rgba[..., 1].astype(np.float32) / 127.5 - 1
    z = rgba[..., 2].astype(np.float32) / 127.5 - 1
    if float(np.mean(rgba[..., 2])) < 40:  # BC5/zweikanalig exportiert: z fehlt
        z = np.sqrt(np.clip(1 - x * x - y * y, 0, 1))
    out = np.zeros(rgba.shape, np.uint8)
    out[..., 1] = rgba[..., 1]
    out[..., 2] = np.clip((z + 1) * 127.5 + 0.5, 0, 255).astype(np.uint8)
    out[..., 3] = rgba[..., 0]
    return out


def labelled_image(m, prefix):
    """(Bild, Beschriftung) des ersten Bildknotens, dessen Beschriftung mit prefix beginnt (import_ue beschriftet)."""
    if not (m and m.use_nodes):
        return None, None
    for n in m.node_tree.nodes:
        if n.type == "TEX_IMAGE" and n.image and n.label.startswith(prefix):
            return n.image, n.label
    return None, None


def to_lin(c):
    return (c / 255.0) ** 2.2


def to_srgb(c):
    return np.clip(np.power(np.clip(c, 0, 1), 1 / 2.2) * 255 + 0.5, 0, 255)


def bake_into_base(rgba, m, bsdf, opts, notes):
    """Was die Engine nicht als eigene Karte hat, in die Farbkarte einrechnen (linear gerechnet)."""
    h, w = rgba.shape[:2]
    rgb = to_lin(rgba[..., :3].astype(np.float32))
    if opts["tint"] and m is not None and "op_tint" in m:
        t = np.array(list(m["op_tint"])[:3], np.float32)
        rgb *= t[None, None, :]
        notes.append(f"Farbton {m.get('op_tint_param', 'Tint')} ({', '.join(f'{x:.2f}' for x in t)})")
    if opts["ao"]:
        img, label = labelled_image(m, "op_orm:")
        chan = 0
        if img is None:
            img, label = labelled_image(m, "op_ao:")
        if img is not None:
            ao = image_array(img, opts["maxtex"], size=(w, h))[..., chan].astype(np.float32) / 255.0
            rgb *= ao[..., None]
            what = "R-Kanal der ORM-Karte" if label.startswith("op_orm") else "AO"
            notes.append(f"Verdeckung aus {img.name} ({what})")
    if opts["leuchten"] and bsdf is not None and "Emission Color" in bsdf.inputs:
        strength = bsdf.inputs["Emission Strength"].default_value if "Emission Strength" in bsdf.inputs else 1.0
        k = min(1.0, max(0.0, float(strength)))
        img = upstream_image(bsdf.inputs["Emission Color"])
        if img is not None and k > 0:
            em = to_lin(image_array(img, opts["maxtex"], size=(w, h))[..., :3].astype(np.float32))
            rgb += em * k
            notes.append(f"Leuchtkarte {img.name} addiert (Staerke {k:.2f})")
        elif not bsdf.inputs["Emission Color"].is_linked and k > 0:
            ec = np.array(list(bsdf.inputs["Emission Color"].default_value)[:3], np.float32)
            if float(ec.max()) > 0.01:
                rgb += ec[None, None, :] * k
                notes.append(f"Leuchtfarbe ({', '.join(f'{x:.2f}' for x in ec)}) addiert")
    out = rgba.copy()
    out[..., :3] = to_srgb(rgb).astype(np.uint8)
    return out


def collect_lamps(empty, report):
    """Lichter (Punkt, Spot, Flaeche), die am Ziel haengen -> [(x, y, z, (r, g, b))] im Modellraum. Sie werden die
    Speicherpunkte lampa1..n des Teils; lights.sqs setzt dort je ein Licht in ihrer Farbe. Ein Licht ausserhalb des
    Tunnelraums wird hineingeschoben (unter die Decke, ueber den Boden): sonst gilt es nicht als unterirdisch."""
    inv = empty.matrix_world.inverted()
    out = []
    for o in empty.children_recursive:
        if o.type != "LIGHT" or o.data.type not in ("POINT", "SPOT", "AREA"):
            continue
        v = (inv @ o.matrix_world).to_translation()
        x, y, z = v.x, v.z, v.y  # Blender -> Modell
        y = min(max(y, kit.FL + 0.3), kit.CE - 0.1)
        c = list(o.data.color)
        peak = max(c) or 1.0
        out.append((round(x, 3), round(y, 3), round(z, 3), tuple(round(ch / peak, 3) for ch in c)))
    if out:
        report.append(f"{empty.name}: {len(out)} Licht(er) aus der Quelle als Deckenleuchten")
    return out


def collect_piece(empty, max_tris, texnames, report):
    inv = empty.matrix_world.inverted()
    objs = [o for o in empty.children_recursive if o.type == "MESH" and not o.name.startswith("guide_")]
    if not objs:
        return None
    dg = bpy.context.evaluated_depsgraph_get()
    total = 0
    for o in objs:
        ev = o.evaluated_get(dg)
        me = ev.to_mesh()
        me.calc_loop_triangles()
        total += len(me.loop_triangles)
        ev.to_mesh_clear()
    ratio = 1.0
    if max_tris and total > max_tris:
        ratio = max_tris / total
        for o in objs:
            mod = o.modifiers.new("op_reduzieren", "DECIMATE")
            mod.ratio = ratio
        dg = bpy.context.evaluated_depsgraph_get()
        dg.update()
    pos, nrm, uv, mt = [], [], [], []
    for o in objs:
        ev = o.evaluated_get(dg)
        me = ev.to_mesh()
        me.calc_loop_triangles()
        m = inv @ o.matrix_world
        nm = m.to_3x3().inverted().transposed()
        flip = m.to_3x3().determinant() < 0
        uvl = me.uv_layers.active.data if me.uv_layers.active else None
        cn = me.corner_normals
        for tri in me.loop_triangles:
            slot = o.material_slots[tri.material_index].material if tri.material_index < len(o.material_slots) else None
            key = slot.name if slot else "_ohne"
            if key not in texnames:
                texnames[key] = (f"t{len(texnames):02d}", slot)
            loops = list(tri.loops)
            if flip:
                loops.reverse()
            tp, tn, tu = [], [], []
            for li in loops:
                v = m @ me.vertices[me.loops[li].vertex_index].co
                n = (nm @ cn[li].vector).normalized()
                tp.append((v.x, v.z, v.y))
                tn.append((n.x, n.z, n.y))
                u = uvl[li].uv if uvl else (0.0, 0.0)
                tu.append((u[0], 1.0 - u[1]))
            pos.append(tp)
            nrm.append(tn)
            uv.append(tu)
            mt.append(int(texnames[key][0][1:]))
        ev.to_mesh_clear()
    for o in objs:
        mod = o.modifiers.get("op_reduzieren")
        if mod:
            o.modifiers.remove(mod)
    report.append(f"{empty.name}: {len(objs)} Objekt(e), {total} Dreiecke" +
                  (f" -> auf {len(mt)} reduziert (Faktor {ratio:.2f})" if ratio < 1 else " (vollstaendig)"))
    return dict(pos=np.array(pos), nrm=np.array(nrm), uv=np.array(uv), mat=np.array(mt), tex=None)


def build(stage, opts):
    texnames = {}
    visuals = {}
    lamps = {}
    report = []
    for p in kit.pieces():
        e = bpy.data.objects.get("OP_" + p.name)
        if e is None:
            continue
        v = collect_piece(e, opts["max"], texnames, report)
        if v is not None:
            visuals[p.name] = v
        ls = collect_lamps(e, report)
        if ls:
            lamps[p.name] = ls
    if not visuals:
        raise SystemExit("Keinem Ziel OP_<teil> ist ein Modell angehaengt (Strg+P).")
    order = sorted(texnames.values(), key=lambda t: t[0])
    tex_list = [t[0] for t in order]
    for v in visuals.values():
        v["tex"] = tex_list
    textures = {}
    normals_missing = []
    for short, m in order:
        base = nrm_img = bsdf = None
        notes = []
        colour = (0.6, 0.6, 0.6, 1)
        if m and m.use_nodes:
            bsdf = next((n for n in m.node_tree.nodes if n.type == "BSDF_PRINCIPLED"), None)
            if bsdf:
                base = upstream_image(bsdf.inputs["Base Color"])
                nrm_img = upstream_image(bsdf.inputs["Normal"])
                colour = tuple(bsdf.inputs["Base Color"].default_value)
        elif m:
            colour = tuple(m.diffuse_color)
        unused = []
        if m and m.use_nodes and bsdf:
            for inp in ("Roughness", "Metallic", "Specular IOR Level", "Emission Color", "Emission Strength", "Alpha",
                        "Coat Weight", "Sheen Weight", "Transmission Weight"):
                if inp in bsdf.inputs and bsdf.inputs[inp].is_linked:
                    if inp.startswith("Emission") and opts["leuchten"]:
                        continue  # wird in die Farbe eingerechnet
                    img = upstream_image(bsdf.inputs[inp])
                    unused.append(f"{inp}{' (' + img.name + ')' if img else ''}")
            for n in m.node_tree.nodes:  # beschriftete Karten ohne Eingang (import_ue): Hoehe, unbekannte, AO
                if n.type == "TEX_IMAGE" and n.image and (n.label.startswith(("op_height:", "op_unbekannt:")) or (
                        n.label.startswith("op_ao:") and not opts["ao"])):
                    unused.append(f"{n.label[3:]} ({n.image.name})")
        if base is not None:
            rgba = image_array(base, opts["maxtex"])
            if int(rgba[..., 3].min()) >= 250:
                rgba[..., 3] = 255  # kein echter Alphakanal
        else:
            rgba = np.zeros((8, 8, 4), np.uint8)
            rgba[...] = [int(min(1, max(0, c)) ** (1 / 2.2) * 255) for c in colour[:3]] + [255]
        rgba = bake_into_base(rgba, m, bsdf, opts, notes)
        nohq = normal_nohq(image_array(nrm_img, opts["maxtex"])) if nrm_img is not None else None
        if nohq is None:
            normals_missing.append(f"{short} ({m.name if m else '-'})")
        textures[short] = (rgba, nohq)
        report.append(f"{short}: Material {m.name if m else '-'}, Farbe {'Bild ' + base.name if base else 'einfarbig'},"
                      f" {rgba.shape[1]}x{rgba.shape[0]}{' mit Alpha' if int(rgba[..., 3].min()) < 255 else ''},"
                      f" Normalen {'Bild ' + nrm_img.name if nrm_img else 'keine'}"
                      + (f"; eingerechnet: {', '.join(notes)}" if notes else "")
                      + (f"; in der Quelle, von der Engine noch nicht genutzt: {', '.join(unused)}" if unused else ""))
    credit = dict(title=opts["titel"], seller=opts["verkaeufer"], url=opts["url"])
    classes, own_look = kit.build_fab_stage(visuals, textures, stage, credit, lamps)
    report.append(f"Klassen: {', '.join(classes)}")
    report.append("Teile ohne Fab-Modell (eigene Betonoptik, damit das Paket vollstaendig ist): "
                  + (", ".join(own_look) or "keine"))
    report.append("Deckenleuchten aus Lichtern der Quelle: "
                  + (", ".join(f"{k} ({len(v)})" for k, v in lamps.items()) or "keine (Leuchtenorte des Kits)"))
    decals = [o.name for o in bpy.data.objects if o.name.startswith("decal_")]
    if decals:
        report.append(f"Abziehbilder der Demo-Karte (noch nicht uebernommen, die Engine hat keine): {len(decals)}")
    report.append(f"Materialien ohne Normalenkarte in der Quelle: {', '.join(normals_missing) or 'keine'}")
    Path(stage, "bericht.txt").write_text("\n".join(report) + "\n", encoding="utf-8")
    print("\n".join(report))
    print(f"Stage: {stage}  -> jetzt 'Fab-Paket bauen.cmd'")


def main():
    mode, path, opts = args()
    if mode == "vorbereiten":
        guides()
        if path:
            import_ue(path)
    elif mode == "bauen":
        build(path or str(HERE.parent / "fab-stage"), opts)
    else:
        raise SystemExit(f"unbekannter Modus {mode}")


if __name__ == "__main__":
    main()
