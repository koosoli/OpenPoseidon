"""E1 Sichtpruefung: rendert eine OpenVDB-Bildfolge (JangaFX-EmberGen-Exporte) headless mit Blender
und legt Standbilder zu festen Zeitpunkten ab, dazu einen Kontaktbogen und info.txt.

Zweck
    Vergleichsbilder der CC0-Referenzsimulationen von JangaFX (Ground Explosion, Gasoline Explosion,
    Grenade Dust Impact), gegen die unsere Echtzeit-Effekte (Feuerball, Staub, Rauch) gehalten werden.
    Die VDB-Daten selbst liegen NICHT im Repo; sie gehoeren in einen lokalen Ordner und werden mit
    --vdb-dir uebergeben.

Aufruf (Blender 4.x / 5.x, so startet der Testwaechter Blender; --out wird immer uebergeben)
    blender -b --factory-startup --python-exit-code 1 -P scripts/vfx/render_vdb.py -- \
        --out <ordner> --vdb-dir <ordner mit .vdb> [--fps 30] [--times 0.1,0.25,0.4,1,1.6,2.5,4] \
        [--res 960x540] [--samples 64] [--engine cycles|eevee] [--device auto|gpu|cpu] \
        [--views front,side] [--sequence <praefix>] [--up z|y] [--density 1.0] [--emission 8.0] \
        [--temp-range lo,hi] [--flame-range lo,hi] [--kelvin 900,2600]
    Geht auch mit dem pip-Modul `bpy` (python render_vdb.py --out ... --vdb-dir ...).

    --fps fehlt: Bildrate aus README*/ *.txt/ *.ember im VDB-Ordner ("30 fps", "fps: 24"), sonst 30.
    Zeitpunkt t -> Datei Nr. round(t * fps) ab der ersten Datei der Folge (erste Datei = 0 s).
    Liegt t hinter dem Ende der Folge, wird die letzte Datei genommen und das in info.txt vermerkt.

Ausgabe in --out
    t<sek>s_<ansicht>.png je Zeitpunkt und Ansicht (mit eingestempeltem Zeitpunkt), contact_sheet.png
    (Zeilen = Ansichten, Spalten = Zeitpunkte), info.txt (Grids mit Wertebereich, Dateien/Frames,
    Bounding Box ueber die Folge, Zuordnung Zeit -> Datei, Renderzeiten).

Grid-Namen (tolerant, Gross-/Kleinschreibung egal, alle gefundenen Namen werden geloggt)
    Dichte:      density, dens, smoke, density_smoke, soot   (sonst erstes Float-Grid)
    Temperatur:  temperature, temp, heat                     (Farbe ueber Schwarzkoerper)
    Flamme:      flame, flames, fire, fuel_burn, burn, heat  (Leuchtstaerke)
    Fehlt Flamme, steuert die Temperatur auch die Staerke; fehlt beides, leuchtet nichts (Staub).

Lizenz
    Skript: wie das Repo (GPL-3.0-or-later). Referenzdaten: JangaFX EmberGen-Beispiel-VDBs, CC0
    (https://jangafx.com/software/embergen/download/free-vdb-animations) -- nicht eingecheckt.
"""

import argparse
import math
import os
import re
import sys
import time

import bpy
from mathutils import Matrix, Vector

DEFAULT_TIMES = "0.1,0.25,0.4,1,1.6,2.5,4"

DENSITY_NAMES = ("density", "dens", "smoke", "density_smoke", "soot")
TEMP_NAMES = ("temperature", "temp", "heat")
FLAME_NAMES = ("flame", "flames", "fire", "fuel_burn", "burn", "heat")


def log(*a):
    print("[render_vdb]", *a, flush=True)


# --------------------------------------------------------------------------------------------- args

def parse_args():
    argv = sys.argv
    argv = argv[argv.index("--") + 1:] if "--" in argv else argv[1:]
    p = argparse.ArgumentParser(prog="render_vdb.py", description=__doc__.split("\n")[0])
    p.add_argument("--out", required=True, help="Ausgabeordner")
    p.add_argument("--vdb-dir", required=True, help="Ordner mit der .vdb-Folge")
    p.add_argument("--sequence", default=None, help="Dateipraefix, wenn mehrere Folgen im Ordner liegen")
    p.add_argument("--fps", type=float, default=None, help="Bildrate der Folge (Standard: README, sonst 30)")
    p.add_argument("--times", default=DEFAULT_TIMES, help="Zeitpunkte in Sekunden, kommagetrennt")
    p.add_argument("--res", default="960x540")
    p.add_argument("--samples", type=int, default=64)
    p.add_argument("--engine", choices=("cycles", "eevee"), default="cycles")
    p.add_argument("--device", choices=("auto", "gpu", "cpu"), default="auto")
    p.add_argument("--views", default="front", help="front, side oder front,side")
    p.add_argument("--up", choices=("z", "y"), default="z", help="Hochachse der VDB-Daten (y = Houdini/Unreal)")
    p.add_argument("--density", type=float, default=1.0, help="Faktor auf das Dichte-Grid")
    p.add_argument("--emission", type=float, default=8.0, help="Leuchtstaerke bei voller Flamme")
    p.add_argument("--temp-range", default=None, help="lo,hi des Temperatur-Grids (Standard: aus den Daten)")
    p.add_argument("--flame-range", default=None, help="lo,hi des Flammen-Grids (Standard: aus den Daten)")
    p.add_argument("--kelvin", default="900,2600", help="Schwarzkoerper-Temperatur fuer lo,hi in Kelvin")
    p.add_argument("--stats-frames", type=int, default=24, help="Hoechstzahl Dateien fuer Wertebereiche")
    p.add_argument("--no-denoise", action="store_true")
    a = p.parse_args(argv)
    try:
        w, h = a.res.lower().split("x")
        a.res = (int(w), int(h))
    except ValueError:
        p.error("--res erwartet BREITExHOEHE, z. B. 960x540")
    a.times = [float(t) for t in a.times.split(",") if t.strip()]
    a.views = [v.strip() for v in a.views.split(",") if v.strip()]
    for v in a.views:
        if v not in ("front", "side"):
            p.error("--views kennt nur front und side")
    a.kelvin = pair(a.kelvin)
    a.temp_range = pair(a.temp_range) if a.temp_range else None
    a.flame_range = pair(a.flame_range) if a.flame_range else None
    return a


def pair(s):
    lo, hi = (float(x) for x in s.split(","))
    return lo, hi


# ------------------------------------------------------------------------------------------ files

SEQ_RE = re.compile(r"^(.*?)(\d+)\.vdb$", re.IGNORECASE)


def find_sequence(vdb_dir, prefix):
    groups = {}
    for name in os.listdir(vdb_dir):
        m = SEQ_RE.match(name)
        if m:
            groups.setdefault(m.group(1), []).append((int(m.group(2)), name))
        elif name.lower().endswith(".vdb"):
            groups.setdefault(name, []).append((0, name))
    if not groups:
        raise RuntimeError(f"keine .vdb-Dateien in {vdb_dir}")
    for k, v in sorted(groups.items()):
        log(f"Folge gefunden: '{k}#' {len(v)} Dateien")
    if prefix is not None:
        if prefix not in groups:
            raise RuntimeError(f"--sequence '{prefix}' nicht gefunden, vorhanden: {sorted(groups)}")
        key = prefix
    else:
        key = max(groups, key=lambda k: (len(groups[k]), k))
        if len(groups) > 1:
            log(f"mehrere Folgen, nehme die laengste: '{key}' (andere mit --sequence waehlen)")
    files = sorted(groups[key])
    nums = [n for n, _ in files]
    gaps = [n for n in range(nums[0], nums[-1] + 1) if n not in set(nums)]
    if gaps:
        log(f"WARNUNG: Luecken in der Nummerierung: {gaps[:10]}{' ...' if len(gaps) > 10 else ''}")
    return key, [(n, os.path.join(vdb_dir, f)) for n, f in files]


def detect_fps(vdb_dir):
    pat = re.compile(r"(\d+(?:\.\d+)?)\s*fps|fps\W{0,3}(\d+(?:\.\d+)?)|frame\s*rate\W{0,3}(\d+(?:\.\d+)?)",
                     re.IGNORECASE)
    for name in sorted(os.listdir(vdb_dir)):
        low = name.lower()
        if not (low.startswith("readme") or low.endswith((".txt", ".md", ".ember", ".json"))):
            continue
        try:
            with open(os.path.join(vdb_dir, name), "r", encoding="utf-8", errors="ignore") as f:
                text = f.read(200000)
        except OSError:
            continue
        m = pat.search(text)
        if m:
            val = float(next(g for g in m.groups() if g))
            if 1 <= val <= 240:
                return val, name
    return None, None


# ---------------------------------------------------------------------------- openvdb statistics

def import_openvdb():
    """Blender bringt das Python-Modul mit (4.4+: openvdb, aelter: pyopenvdb), beim pip-bpy liegt es
    in bpy/<ver>/python/lib/pythonX.Y/site-packages und ist nicht im Pfad."""
    for mod in ("openvdb", "pyopenvdb"):
        try:
            return __import__(mod)
        except ImportError:
            pass
    pyv = f"python{sys.version_info[0]}.{sys.version_info[1]}"
    roots = set()
    for kind in ("LOCAL", "SYSTEM"):
        try:
            roots.add(bpy.utils.resource_path(kind))
        except (AttributeError, ValueError):
            pass
    for root in filter(None, roots):
        for cand in (os.path.join(root, "python", "lib", pyv, "site-packages"),
                     os.path.join(root, "python", "lib", "site-packages")):  # Windows
            if os.path.isdir(cand) and cand not in sys.path:
                sys.path.append(cand)
    for mod in ("openvdb", "pyopenvdb"):
        try:
            return __import__(mod)
        except ImportError:
            pass
    return None


def pick(names, wanted, exclude=()):
    low = {n.lower(): n for n in names}
    for w in wanted:
        if w in low and low[w] not in exclude:
            return low[w]
    for w in wanted:  # Teilstring, z. B. "density_grid" oder "Flames01"
        for ln, n in low.items():
            if w in ln and n not in exclude and not ln.startswith("vel"):
                return n
    return None


def sample_indices(count, must, limit):
    step = max(1, math.ceil(count / max(1, limit)))
    idx = set(range(0, count, step)) | set(must) | {count - 1}
    return sorted(i for i in idx if 0 <= i < count)


def vdb_stats(ov, files, must_idx, limit):
    """Grids, Wertebereiche (ueber eine Auswahl Dateien) und Bounding Box (ueber alle Dateien, aus den
    Metadaten wenn vorhanden, sonst aus den Baeumen der Auswahl) -- alles in VDB-Koordinaten."""
    grids = {}
    bmin = [math.inf] * 3
    bmax = [-math.inf] * 3

    def grow(lo, hi):
        for i in range(3):
            bmin[i] = min(bmin[i], lo[i])
            bmax[i] = max(bmax[i], hi[i])

    def world_box(grid, ijk_lo, ijk_hi):
        xf = grid.transform
        pts = [xf.indexToWorld((x, y, z))
               for x in (ijk_lo[0] - 0.5, ijk_hi[0] + 0.5)
               for y in (ijk_lo[1] - 0.5, ijk_hi[1] + 0.5)
               for z in (ijk_lo[2] - 0.5, ijk_hi[2] + 0.5)]
        return ([min(p[i] for p in pts) for i in range(3)], [max(p[i] for p in pts) for i in range(3)])

    meta_ok = True
    for _, path in files:  # Bounding Box aus Metadaten, billig
        try:
            metas = ov.readAllGridMetadata(path)
        except Exception as e:  # noqa: BLE001
            log(f"Metadaten nicht lesbar ({os.path.basename(path)}): {e}")
            meta_ok = False
            break
        for g in metas:
            md = g.metadata
            if "file_bbox_min" not in md or "file_bbox_max" not in md:
                meta_ok = False
                continue
            info = grids.setdefault(g.name, {"type": g.valueTypeName, "min": math.inf, "max": -math.inf})
            info["type"] = g.valueTypeName
            lo, hi = md["file_bbox_min"], md["file_bbox_max"]
            if lo[0] <= hi[0]:
                grow(*world_box(g, lo, hi))

    for i in sample_indices(len(files), must_idx, limit):
        path = files[i][1]
        try:
            gl, _ = ov.readAll(path)
        except Exception as e:  # noqa: BLE001
            log(f"WARNUNG: {os.path.basename(path)} nicht lesbar: {e}")
            continue
        for g in gl:
            info = grids.setdefault(g.name, {"type": g.valueTypeName, "min": math.inf, "max": -math.inf})
            if g.valueTypeName in ("float", "double", "int32", "int64", "half"):
                try:
                    lo, hi = g.evalMinMax()
                    info["min"] = min(info["min"], float(lo))
                    info["max"] = max(info["max"], float(hi))
                except Exception as e:  # noqa: BLE001
                    log(f"Wertebereich von '{g.name}' nicht ermittelbar: {e}")
            if not meta_ok and not g.empty():
                grow(*world_box(g, *g.evalActiveVoxelBoundingBox()))
    box = None if bmin[0] == math.inf else (bmin, bmax)
    return grids, box


# ------------------------------------------------------------------------------------------ scene

def reset_scene():
    bpy.ops.wm.read_factory_settings(use_empty=True)
    return bpy.context.scene


def set_engine(scene, args):
    info = {}
    if args.engine == "eevee":
        ids = [e.identifier for e in bpy.types.RenderSettings.bl_rna.properties["engine"].enum_items]
        scene.render.engine = "BLENDER_EEVEE_NEXT" if "BLENDER_EEVEE_NEXT" in ids else "BLENDER_EEVEE"
        ev = scene.eevee
        ev.taa_render_samples = args.samples
        for attr, val in (("volumetric_tile_size", "2"), ("volumetric_samples", 128),
                          ("volumetric_end", 10000.0), ("use_volumetric_shadows", True),
                          ("volumetric_shadow_samples", 32), ("volumetric_ray_depth", 16)):
            if hasattr(ev, attr):
                try:
                    setattr(ev, attr, val)
                except (TypeError, ValueError):
                    pass
        info["engine"] = scene.render.engine
        info["device"] = "GPU (EEVEE)"
        return info

    scene.render.engine = "CYCLES"
    cy = scene.cycles
    cy.samples = args.samples
    if hasattr(cy, "use_adaptive_sampling"):
        cy.use_adaptive_sampling = True
    for attr, val in (("volume_bounces", 2), ("volume_step_rate", 1.0), ("volume_max_steps", 1024),
                      ("max_bounces", 6)):
        if hasattr(cy, attr):
            setattr(cy, attr, val)
    cy.use_denoising = not args.no_denoise
    device = "CPU"
    if args.device != "cpu":
        device = enable_gpu() or "CPU"
        if device == "CPU" and args.device == "gpu":
            raise RuntimeError("--device gpu verlangt, aber keine GPU fuer Cycles gefunden")
    cy.device = "GPU" if device != "CPU" else "CPU"
    if cy.use_denoising and device == "CPU" and hasattr(cy, "denoiser"):
        try:
            cy.denoiser = "OPENIMAGEDENOISE"
        except TypeError:
            cy.use_denoising = False
    info["engine"] = "CYCLES"
    info["device"] = device
    return info


def enable_gpu():
    try:
        prefs = bpy.context.preferences.addons["cycles"].preferences
    except KeyError:
        return None
    for kind in ("OPTIX", "CUDA", "HIP", "ONEAPI", "METAL"):
        try:
            prefs.compute_device_type = kind
        except TypeError:
            continue
        try:
            prefs.refresh_devices()
        except AttributeError:
            prefs.get_devices()
        gpus = [d for d in prefs.devices if d.type == kind]
        if gpus:
            for d in prefs.devices:
                d.use = d.type == kind
            names = ", ".join(d.name for d in gpus)
            log(f"Cycles-GPU: {kind} ({names})")
            return f"GPU {kind}: {names}"
    prefs.compute_device_type = "NONE"
    log("keine GPU fuer Cycles gefunden, rendere auf der CPU")
    return None


def use_nodes(idblock):
    """use_nodes ist ab Blender 5 veraltet (Knoten sind dort immer an) und faellt in 6.0 weg."""
    import warnings
    with warnings.catch_warnings():
        warnings.simplefilter("ignore", DeprecationWarning)
        if hasattr(idblock, "use_nodes") and not idblock.use_nodes:
            idblock.use_nodes = True


def new_node(nt, kind, loc):
    n = nt.nodes.new(kind)
    n.location = loc
    return n


def attr_node(nt, name, loc):
    n = new_node(nt, "ShaderNodeAttribute", loc)
    n.attribute_type = "GEOMETRY"
    n.attribute_name = name
    return n


def map_range(nt, src, lo, hi, to_lo, to_hi, loc):
    m = new_node(nt, "ShaderNodeMapRange", loc)
    m.clamp = True
    m.inputs["From Min"].default_value = lo
    m.inputs["From Max"].default_value = hi if hi > lo else lo + 1e-3
    m.inputs["To Min"].default_value = to_lo
    m.inputs["To Max"].default_value = to_hi
    nt.links.new(src, m.inputs["Value"])
    return m


def math_node(nt, op, a, b, loc):
    n = new_node(nt, "ShaderNodeMath", loc)
    n.operation = op
    for i, v in enumerate((a, b)):
        if isinstance(v, (int, float)):
            n.inputs[i].default_value = v
        else:
            nt.links.new(v, n.inputs[i])
    return n.outputs[0]


def volume_material(roles, ranges, args):
    mat = bpy.data.materials.new("VDB_Volume")
    use_nodes(mat)
    nt = mat.node_tree
    nt.nodes.clear()
    out = new_node(nt, "ShaderNodeOutputMaterial", (600, 0))
    pv = new_node(nt, "ShaderNodeVolumePrincipled", (300, 0))
    nt.links.new(pv.outputs[0], out.inputs["Volume"])
    pv.inputs["Color"].default_value = (0.42, 0.42, 0.42, 1.0)  # Rauch grau
    pv.inputs["Absorption Color"].default_value = (0.0, 0.0, 0.0, 1.0)
    pv.inputs["Anisotropy"].default_value = 0.3
    pv.inputs["Blackbody Intensity"].default_value = 0.0  # Schwarzkoerper unten selbst, steuerbar
    pv.inputs["Density Attribute"].default_value = ""
    pv.inputs["Temperature Attribute"].default_value = ""

    dens = attr_node(nt, roles["density"], (-500, 200))
    nt.links.new(math_node(nt, "MULTIPLY", dens.outputs["Fac"], args.density, (-250, 200)),
                 pv.inputs["Density"])

    strength_grid = roles.get("flame") or roles.get("temperature")
    color_grid = roles.get("temperature") or roles.get("flame")
    if strength_grid:
        lo, hi = ranges[strength_grid]
        s = attr_node(nt, strength_grid, (-900, -100))
        h = map_range(nt, s.outputs["Fac"], lo, hi, 0.0, 1.0, (-650, -100)).outputs[0]
        strength = math_node(nt, "POWER", h, 2.0, (-400, -100))
        nt.links.new(math_node(nt, "MULTIPLY", strength, args.emission, (-200, -100)),
                     pv.inputs["Emission Strength"])
        clo, chi = ranges[color_grid]
        c = s if color_grid == strength_grid else attr_node(nt, color_grid, (-900, -350))
        k = map_range(nt, c.outputs["Fac"], clo, chi, args.kelvin[0], args.kelvin[1], (-650, -350))
        bb = new_node(nt, "ShaderNodeBlackbody", (-400, -350))
        nt.links.new(k.outputs[0], bb.inputs["Temperature"])
        nt.links.new(bb.outputs[0], pv.inputs["Emission Color"])
    else:
        pv.inputs["Emission Strength"].default_value = 0.0
    return mat


def add_object(scene, name, data):
    ob = bpy.data.objects.new(name, data)
    scene.collection.objects.link(ob)
    return ob


def build_world(scene):
    w = bpy.data.worlds.new("Sky")
    use_nodes(w)
    bg = w.node_tree.nodes.get("Background") or w.node_tree.nodes.new("ShaderNodeBackground")
    bg.inputs["Color"].default_value = (0.38, 0.55, 0.85, 1.0)  # Himmelblau
    bg.inputs["Strength"].default_value = 0.8
    scene.world = w

    sun = bpy.data.lights.new("Sun", "SUN")
    sun.energy = 4.0
    sun.angle = math.radians(1.0)
    ob = add_object(scene, "Sun", sun)
    # 60 Grad Hoehe, Licht kommt von vorn-links (Azimut 210 Grad)
    ob.rotation_euler = (math.radians(30.0), 0.0, math.radians(-150.0))


def build_ground(scene, z, size, center):
    me = bpy.data.meshes.new("Ground")
    s = size / 2
    me.from_pydata([(-s, -s, 0), (s, -s, 0), (s, s, 0), (-s, s, 0)], [], [(0, 1, 2, 3)])
    mat = bpy.data.materials.new("Ground")
    use_nodes(mat)
    bsdf = mat.node_tree.nodes.get("Principled BSDF")
    if bsdf:
        bsdf.inputs["Base Color"].default_value = (0.32, 0.32, 0.32, 1.0)
        bsdf.inputs["Roughness"].default_value = 0.9
    me.materials.append(mat)
    ob = add_object(scene, "Ground", me)
    ob.location = (center.x, center.y, z)


def build_camera(scene, name, center, radius, azimuth_deg, aspect):
    cam = bpy.data.cameras.new(name)
    cam.lens = 50.0
    cam.sensor_width = 36.0
    cam.sensor_fit = "HORIZONTAL"
    hfov = 2 * math.atan(cam.sensor_width / (2 * cam.lens))
    vfov = 2 * math.atan(math.tan(hfov / 2) / aspect)
    fov = min(hfov, vfov)
    dist = radius / math.sin(fov / 2) * 1.08
    cam.clip_start = max(0.01, dist * 0.01)
    cam.clip_end = dist * 50
    elev = math.radians(12.0)
    az = math.radians(azimuth_deg)
    off = Vector((math.cos(elev) * math.sin(az), -math.cos(elev) * math.cos(az), math.sin(elev))) * dist
    ob = add_object(scene, name, cam)
    ob.location = center + off
    ob.rotation_euler = (center - ob.location).to_track_quat("-Z", "Y").to_euler()
    return ob


# ------------------------------------------------------------------------------------------- volume

def make_volume(scene, files, args):
    first_num, first_path = files[0]
    vol = bpy.data.volumes.new("VDB")
    vol.filepath = first_path
    if len(files) > 1:
        vol.is_sequence = True
        vol.frame_start = 1
        vol.frame_duration = files[-1][0] - first_num + 1
        vol.frame_offset = first_num - 1  # Szenenframe 1 = erste Datei
        vol.sequence_mode = "CLIP"
    ob = add_object(scene, "VDB", vol)
    if args.up == "y":
        ob.rotation_euler = (math.radians(90.0), 0.0, 0.0)
    return ob, vol


def load_grids(vol):
    try:
        return vol.grids.load()  # Blender 5.x
    except TypeError:
        return vol.grids.load(bpy.context.blend_data)  # aeltere Signatur


def show_file(scene, vol, path, frame):
    """Setzt den Szenenframe und prueft, ob Blender wirklich diese Datei laedt; sonst direkt laden."""
    scene.frame_set(frame)
    if vol.is_sequence:
        load_grids(vol)
        got = vol.grids.frame_filepath
        if got and os.path.normcase(os.path.abspath(bpy.path.abspath(got))) == os.path.normcase(
                os.path.abspath(path)):
            return "sequence"
        log(f"Folge zeigt {got!r} statt {os.path.basename(path)}, lade direkt")
        vol.is_sequence = False
    vol.filepath = path
    if hasattr(vol.grids, "unload"):
        vol.grids.unload()
    scene.frame_set(frame)
    load_grids(vol)
    return "direct"


def blender_grids(vol):
    load_grids(vol)
    if vol.grids.error_message:
        log(f"Blender meldet: {vol.grids.error_message}")
    return {g.name: {"type": g.data_type, "min": math.inf, "max": -math.inf} for g in vol.grids}


def blender_bbox(scene, ob, frames):
    lo = Vector((math.inf,) * 3)
    hi = Vector((-math.inf,) * 3)
    dg = bpy.context.evaluated_depsgraph_get()
    for f in frames:
        scene.frame_set(f)
        ev = ob.evaluated_get(dg)
        for c in ev.bound_box:
            p = Vector(c)
            lo = Vector(map(min, lo, p))
            hi = Vector(map(max, hi, p))
    return (list(lo), list(hi)) if lo.x != math.inf else None


# ---------------------------------------------------------------------------------------- montage

def contact_sheet(paths_grid, out_path, labels_ok):
    rows = [[p for p in row] for row in paths_grid]
    try:
        from PIL import Image
        ims = [[Image.open(p).convert("RGB") for p in row] for row in rows]
        w, h = ims[0][0].size
        tw, th = w // 2, h // 2
        sheet = Image.new("RGB", (tw * len(ims[0]), th * len(ims)), (20, 20, 20))
        for r, row in enumerate(ims):
            for c, im in enumerate(row):
                sheet.paste(im.resize((tw, th), Image.LANCZOS), (c * tw, r * th))
        sheet.save(out_path)
        return
    except ImportError:
        pass
    import numpy as np
    tiles = []
    for row in rows:
        line = []
        for p in row:
            img = bpy.data.images.load(p)
            w, h = img.size
            px = np.empty(w * h * 4, np.float32)
            img.pixels.foreach_get(px)
            px = px.reshape(h, w, 4)[: h - h % 2, : w - w % 2]
            line.append(px.reshape(px.shape[0] // 2, 2, px.shape[1] // 2, 2, 4).mean(axis=(1, 3)))
            bpy.data.images.remove(img)
        tiles.append(np.concatenate(line, axis=1))
    sheet = np.concatenate(tiles[::-1], axis=0)  # Blender-Pixel beginnen unten
    h, w, _ = sheet.shape
    img = bpy.data.images.new("contact_sheet", w, h, alpha=True)
    img.pixels.foreach_set(sheet.astype(np.float32).ravel())
    img.filepath_raw = out_path
    img.file_format = "PNG"
    img.save()


# ------------------------------------------------------------------------------------------- main

def main():
    t_start = time.time()
    args = parse_args()
    os.makedirs(args.out, exist_ok=True)
    vdb_dir = os.path.abspath(args.vdb_dir)
    if not os.path.isdir(vdb_dir):
        raise RuntimeError(f"--vdb-dir {vdb_dir} ist kein Ordner")
    log(f"Blender {bpy.app.version_string}")

    seq_key, files = find_sequence(vdb_dir, args.sequence)
    fps_src = "--fps"
    if args.fps is None:
        fps, src = detect_fps(vdb_dir)
        args.fps, fps_src = (fps, src) if fps else (30.0, "Standard")
    log(f"Folge '{seq_key}#': {len(files)} Dateien (Nr. {files[0][0]}..{files[-1][0]}), "
        f"{args.fps:g} fps ({fps_src}), Dauer {len(files) / args.fps:.2f} s")

    # Zeitpunkt -> Index in der Liste (Nummer der ersten Datei = 0 s)
    plan = []
    for t in args.times:
        idx = math.floor(t * args.fps + 0.5)  # kaufmaennisch, nicht round() (2.5 -> 2)
        clamped = idx > len(files) - 1
        idx = min(max(idx, 0), len(files) - 1)
        plan.append((t, idx, clamped))
        if clamped:
            log(f"WARNUNG: t={t:g} s liegt hinter dem Ende der Folge, nehme die letzte Datei")

    scene = reset_scene()
    ov = import_openvdb()
    if ov:
        log(f"openvdb-Modul {getattr(ov, 'LIBRARY_VERSION', '?')}: lese Grids/Wertebereiche direkt")
        grids, box = vdb_stats(ov, files, [p[1] for p in plan], args.stats_frames)
    else:
        log("WARNUNG: kein openvdb-Python-Modul, Grids/Box ueber Blender, Wertebereiche aus Argumenten")
        grids, box = {}, None

    ob, vol = make_volume(scene, files, args)
    bl_grids = blender_grids(vol)
    for name, g in bl_grids.items():
        grids.setdefault(name, g)
    if not grids:
        raise RuntimeError("keine Grids in der ersten Datei gefunden")
    for name, g in sorted(grids.items()):
        rng = f"{g['min']:.4g}..{g['max']:.4g}" if g["max"] > -math.inf else "?"
        log(f"Grid '{name}' ({g['type']}) Werte {rng}")

    names = list(grids)
    scalar = [n for n in names if str(grids[n]["type"]).lower() in ("float", "double", "half", "int32", "int64")]
    roles = {"density": pick(names, DENSITY_NAMES) or (scalar[0] if scalar else names[0])}
    roles["temperature"] = pick(names, TEMP_NAMES, exclude=(roles["density"],))
    roles["flame"] = pick(names, FLAME_NAMES, exclude=(roles["density"], roles["temperature"]))
    log("Zuordnung: " + ", ".join(f"{k}={v}" for k, v in roles.items()))

    ranges = {}
    for role, user in (("temperature", args.temp_range), ("flame", args.flame_range)):
        n = roles.get(role)
        if not n:
            continue
        g = grids[n]
        if user:
            ranges[n] = user
        elif g["max"] > -math.inf and g["max"] > g["min"]:
            lo = g["min"] + 0.1 * (g["max"] - g["min"])  # Umgebungswert soll nicht leuchten
            ranges[n] = (lo, g["max"])
        else:
            ranges[n] = (0.1, 1.0)
            log(f"WARNUNG: kein Wertebereich fuer '{n}', nehme 0.1..1 (mit --{'temp' if role == 'temperature' else role}-range setzen)")
        log(f"{role}: '{n}' {ranges[n][0]:.4g}..{ranges[n][1]:.4g} -> Kelvin {args.kelvin[0]:g}..{args.kelvin[1]:g}")

    vol.materials.append(volume_material(roles, ranges, args))

    # Bounding Box in Weltkoordinaten
    mw = ob.matrix_world if args.up == "z" else Matrix.Rotation(math.radians(90.0), 4, "X")
    if box:
        corners = [mw @ Vector((x, y, z)) for x in (box[0][0], box[1][0]) for y in (box[0][1], box[1][1])
                   for z in (box[0][2], box[1][2])]
        wlo = Vector([min(c[i] for c in corners) for i in range(3)])
        whi = Vector([max(c[i] for c in corners) for i in range(3)])
        box_src = "openvdb (alle Dateien)" if ov else "?"
    else:
        frames = [i + 1 for i in sample_indices(len(files), [p[1] for p in plan], 60)]
        if len(files) == 1:
            frames = [1]
        b = blender_bbox(scene, ob, frames)
        if not b:
            raise RuntimeError("Bounding Box leer: enthaelt die Folge Voxel?")
        wlo, whi = Vector(b[0]), Vector(b[1])
        box_src = f"Blender ({len(frames)} Frames)"
    center = (wlo + whi) / 2
    radius = max((whi - wlo).length / 2, 1e-3)
    log(f"Bounding Box {tuple(round(v, 3) for v in wlo)} .. {tuple(round(v, 3) for v in whi)} [{box_src}]")

    build_world(scene)
    build_ground(scene, wlo.z, radius * 40, center)
    aspect = args.res[0] / args.res[1]
    cams = {"front": build_camera(scene, "Cam_front", center, radius, 0.0, aspect),
            "side": build_camera(scene, "Cam_side", center, radius, 90.0, aspect)}

    r = scene.render
    r.resolution_x, r.resolution_y = args.res
    r.resolution_percentage = 100
    r.image_settings.file_format = "PNG"
    r.image_settings.color_mode = "RGB"
    r.use_stamp = True
    for attr in dir(r):
        if attr.startswith("use_stamp_") and attr not in ("use_stamp_note", "use_stamp_labels"):
            try:
                setattr(r, attr, False)
            except (AttributeError, TypeError):
                pass
    r.use_stamp_note = True
    r.stamp_font_size = max(12, args.res[1] // 30)
    eng = set_engine(scene, args)
    scene.frame_start = 1
    scene.frame_end = files[-1][0] - files[0][0] + 1
    scene.render.fps = max(1, round(args.fps))

    shots, times_log, grid = [], [], []
    for view in args.views:
        scene.camera = cams[view]
        row = []
        for t, idx, clamped in plan:
            num, path = files[idx]
            frame = num - files[0][0] + 1
            how = show_file(scene, vol, path, frame)
            r.stamp_note_text = f"t={t:g} s  {view}  {os.path.basename(path)}" + ("  (Ende)" if clamped else "")
            out = os.path.join(os.path.abspath(args.out), f"t{t:05.2f}s_{view}.png")
            r.filepath = out
            t0 = time.time()
            bpy.ops.render.render(write_still=True)
            dt = time.time() - t0
            if not os.path.isfile(out):
                raise RuntimeError(f"Render hat {out} nicht geschrieben")
            log(f"{os.path.basename(out)} <- {os.path.basename(path)} ({how}) {dt:.1f} s")
            row.append(out)
            shots.append((t, view, os.path.basename(path), clamped, dt, os.path.basename(out)))
        grid.append(row)
        times_log.append(view)

    sheet = os.path.join(os.path.abspath(args.out), "contact_sheet.png")
    contact_sheet(grid, sheet, True)
    log(f"Kontaktbogen {sheet}")

    total = time.time() - t_start
    with open(os.path.join(args.out, "info.txt"), "w", encoding="utf-8") as f:
        f.write(f"render_vdb.py  Blender {bpy.app.version_string}  {time.strftime('%Y-%m-%d %H:%M:%S')}\n")
        f.write(f"VDB-Ordner: {vdb_dir}\nFolge: '{seq_key}#'  {len(files)} Dateien, Nr. {files[0][0]}..{files[-1][0]}\n")
        f.write(f"Bildrate: {args.fps:g} fps ({fps_src}), Dauer {len(files) / args.fps:.3f} s\n")
        f.write(f"Hochachse: {args.up}   Renderer: {eng['engine']}  Geraet: {eng['device']}  "
                f"{args.res[0]}x{args.res[1]}  {args.samples} Samples\n\nGrids:\n")
        for name, g in sorted(grids.items()):
            rng = f"{g['min']:.5g} .. {g['max']:.5g}" if g["max"] > -math.inf else "?"
            role = [k for k, v in roles.items() if v == name]
            f.write(f"  {name:<20} {g['type']!s:<10} {rng}{'  -> ' + '/'.join(role) if role else ''}\n")
        for n, (lo, hi) in ranges.items():
            f.write(f"  Leuchtbereich '{n}': {lo:.5g} .. {hi:.5g} -> {args.kelvin[0]:g}..{args.kelvin[1]:g} K\n")
        f.write(f"  Dichte-Faktor {args.density:g}, Emission {args.emission:g}\n\n")
        f.write(f"Bounding Box (Welt, {box_src}):\n  min {tuple(round(v, 4) for v in wlo)}\n"
                f"  max {tuple(round(v, 4) for v in whi)}\n  Groesse {tuple(round(v, 4) for v in whi - wlo)}\n\n")
        f.write("Bilder (Zeit, Ansicht, Datei, Renderzeit):\n")
        for t, view, src, clamped, dt, name in shots:
            f.write(f"  {t:6.2f} s  {view:<5} {src:<40} {dt:7.1f} s  {name}{'  (hinter Folgenende)' if clamped else ''}\n")
        f.write(f"\nRenderzeit gesamt {sum(s[4] for s in shots):.1f} s, Laufzeit gesamt {total:.1f} s\n")
    log(f"fertig in {total:.1f} s -> {os.path.abspath(args.out)}")


if __name__ == "__main__":
    main()
