"""Unreal Engine 5.3: alle Static Meshes und Texturen eines Content-Ordners als FBX/TGA exportieren (fuer den
Tunnel-Umbau nach Open Poseidon). Laeuft im Unreal-Editor des Nutzers; das Modell geht dabei nirgendwohin sonst.

Aufruf (siehe "1 Unreal-Export.cmd"):
  UnrealEditor-Cmd.exe "<Projekt>.uproject" -run=pythonscript -script="<dieser Pfad>"
oder im Editor: Tools > Execute Python Script... (Plugin "Python Editor Script Plugin" muss an sein).

Einstellungen ueber Umgebungsvariablen:
  OP_UE_SRC   Content-Pfad des Pakets, z. B. /Game/UndergroundTunnel   (Standard: /Game)
  OP_UE_OUT   Zielordner (Standard: H:\\OpenPoseidonAssets\\fab\\underground-tunnel\\ue-export)
  OP_UE_MAP   die Demo-Karte des Pakets, z. B. /Game/UndergroundTunnel/Maps/Demo -- ihre Anordnung der Teile, Lichter
              und Abziehbilder kommt nach layout.json. Leer: die Karte im Paket wird selbst gesucht (bevorzugt mit
              "Demo", "Showcase", "Overview" oder "Example" im Namen); "-" schaltet das ab.

  OP_UE_ONLY  "layout": nur layout.json schreiben (kein FBX-/TGA-Export, meshes.json/materials.json bleiben unberuehrt);
              dauert Sekunden statt Minuten. Job-Schluessel UE_ONLY=layout in ueexport.ps1.

Ergebnis im Zielordner:
  meshes\\<Name>.fbx, textures\\<Name>.tga, materials.json (Material -> Texturparameter, dazu "_scalars" und
  "_vectors": Zahlen- und Farbparameter wie Tint oder Leuchtstaerke), meshes.json (Groesse in m, Materialslots),
  layout.json (optional, aus der Demo-Karte: "meshes" -- auch jede Instanz von Instanced/Hierarchical-Instanced-
  Static-Mesh-Komponenten --, "lights" (Punkt-, Spot-, Flaechenlichter mit Farbe, Staerke, Reichweite) und "decals"),
  export.log

Vollstaendig (Wunsch des Eigentuemers, 07.11.2026): auch Texturen, die die Materialien des Pakets aus anderen
Content-Ordnern holen, werden exportiert; export.log nennt alles, was nicht exportiert werden konnte.
"""

import json
import os

import unreal

SRC = os.environ.get("OP_UE_SRC", "/Game")
OUT = os.environ.get("OP_UE_OUT", r"H:\OpenPoseidonAssets\fab\underground-tunnel\ue-export")
MAP = os.environ.get("OP_UE_MAP", "")
LAYOUT_ONLY = os.environ.get("OP_UE_ONLY", "").strip().lower() == "layout"

log_lines = []


def log(s):
    unreal.log(f"[OP-Export] {s}")
    log_lines.append(s)


def export(obj, filename, exporter, options=None):
    task = unreal.AssetExportTask()
    task.object = obj
    task.filename = filename
    task.automated = True
    task.prompt = False
    task.replace_identical = True
    task.exporter = exporter
    if options is not None:
        task.options = options
    ok = unreal.Exporter.run_asset_export_task(task)
    if not ok:
        log(f"FEHLER beim Export: {obj.get_path_name()} -> {filename}")
    return ok


def number_params(material):
    """(Zahlen, Farben) eines Materials: {Name: Wert}, {Name: [r, g, b, a]}; die Werte einer Instanz vor denen der
    Eltern."""
    scalars, vectors = {}, {}
    m = material
    while m is not None:
        if isinstance(m, unreal.MaterialInstance):
            for sp in m.get_editor_property("scalar_parameter_values") or []:
                name = str(sp.get_editor_property("parameter_info").get_editor_property("name"))
                scalars.setdefault(name, float(sp.get_editor_property("parameter_value")))
            for vp in m.get_editor_property("vector_parameter_values") or []:
                name = str(vp.get_editor_property("parameter_info").get_editor_property("name"))
                c = vp.get_editor_property("parameter_value")
                vectors.setdefault(name, [c.r, c.g, c.b, c.a])
            m = m.get_editor_property("parent")
        elif isinstance(m, unreal.Material):
            lib = unreal.MaterialEditingLibrary
            try:
                for name in lib.get_scalar_parameter_names(m) or []:
                    scalars.setdefault(str(name), float(lib.get_material_default_scalar_parameter_value(m, name)))
                for name in lib.get_vector_parameter_names(m) or []:
                    c = lib.get_material_default_vector_parameter_value(m, name)
                    vectors.setdefault(str(name), [c.r, c.g, c.b, c.a])
            except Exception as e:  # noqa: BLE001
                log(f"Zahlen-/Farbparameter von {m.get_name()} nicht lesbar: {e}")
            m = None
        else:
            m = None
    return scalars, vectors


def blend_info(material):
    """15.11. (ue2op.py): Blend-Modus und zweiseitig aus dem Basis-Material (Instanzen: mit Ueberschreibung)."""
    out = {}
    try:
        base = material.get_base_material() if hasattr(material, "get_base_material") else material
        bm = base.get_editor_property("blend_mode")
        two = base.get_editor_property("two_sided")
        if isinstance(material, unreal.MaterialInstance):
            ov = material.get_editor_property("base_property_overrides")
            if ov and ov.get_editor_property("override_blend_mode"):
                bm = ov.get_editor_property("blend_mode")
            if ov and ov.get_editor_property("override_two_sided"):
                two = ov.get_editor_property("two_sided")
        out["_blend"] = str(bm).split(".")[-1]
        out["_two_sided"] = bool(two)
        if "MASKED" in out["_blend"].upper() or "TRANSLUCENT" in out["_blend"].upper():
            out["_alpha"] = True
    except Exception as e:  # noqa: BLE001
        log(f"Blend-Modus von {material.get_name()} nicht lesbar: {e}")
    return out


def axes(rotator):
    """Achsen (vorn, rechts, oben) einer Drehung in Unreal-Weltkoordinaten -- fuer die Umrechnung in Blender."""
    ml = unreal.MathLibrary
    out = []
    for f in (ml.get_forward_vector, ml.get_right_vector, ml.get_up_vector):
        v = f(rotator)
        out.append([v.x, v.y, v.z])
    return out


def placement(t):
    loc, rot, sc = t.translation, t.rotation.rotator(), t.scale3d
    return {"pos_m": [loc.x / 100, loc.y / 100, loc.z / 100], "rot_deg": [rot.roll, rot.pitch, rot.yaw],
            "axes": axes(rot), "scale": [sc.x, sc.y, sc.z]}


def instance_transform(comp, i):
    r = comp.get_instance_transform(i, True)
    if isinstance(r, unreal.Transform):
        return r
    if isinstance(r, (tuple, list)):
        for x in r:
            if isinstance(x, unreal.Transform):
                return x
    return None


def texture_params(material):
    """{Parametername: Texturpfad} eines Materials (Instanz: ihre Parameter; Material: die benutzten Texturen)."""
    out = {}
    if isinstance(material, unreal.MaterialInstance):
        for tp in material.get_editor_property("texture_parameter_values") or []:
            tex = tp.get_editor_property("parameter_value")
            name = str(tp.get_editor_property("parameter_info").get_editor_property("name"))
            if tex:
                out[name] = tex.get_path_name()
        parent = material.get_editor_property("parent")
        if parent:
            for k, v in texture_params(parent).items():
                out.setdefault(k, v)
    elif isinstance(material, unreal.Material):
        try:
            for i, tex in enumerate(unreal.MaterialEditingLibrary.get_used_textures(material)):
                out.setdefault(f"used_{i}_{tex.get_name()}", tex.get_path_name())
        except Exception as e:  # noqa: BLE001
            log(f"Texturen von {material.get_name()} nicht lesbar: {e}")
    return out


_miss = set()


def rd(obj, name, default=None, what=None):
    """get_editor_property mit Protokoll: ein fehlender Name wird je (Klasse, Name) einmal in export.log genannt."""
    try:
        return obj.get_editor_property(name)
    except Exception as e:  # noqa: BLE001
        key = (type(obj).__name__, name)
        if key not in _miss:
            _miss.add(key)
            log(f"Eigenschaft nicht lesbar: {what or type(obj).__name__}.{name} ({str(e).splitlines()[0][:80]})")
        return default


def jv(v, depth=0):
    """Beliebigen Unreal-Wert JSON-tauglich machen (Vektoren, Farben, Enums, verschachtelte Structs)."""
    if v is None or isinstance(v, (bool, int, float, str)):
        return v
    if isinstance(v, (list, tuple, set)):
        return [jv(x, depth + 1) for x in v]
    for cls, keys in ((getattr(unreal, "LinearColor", None), "rgba"), (getattr(unreal, "Color", None), "rgba"),
                      (getattr(unreal, "Vector", None), "xyz"), (getattr(unreal, "Vector4", None), "xyzw"),
                      (getattr(unreal, "Vector2D", None), "xy"), (getattr(unreal, "Rotator", None), ("roll", "pitch", "yaw"))):
        if cls is not None and isinstance(v, cls):
            return [float(getattr(v, k)) for k in keys]
    if depth < 3 and hasattr(v, "get_editor_property") and not hasattr(v, "get_name"):
        return struct_dump(v, depth + 1)
    return str(v)


def struct_dump(st, depth=0):
    """Alle lesbaren Felder einer Struct (dir() der Python-Huelle); Fehler werden uebersprungen."""
    out = {}
    try:
        names = [n for n in dir(st) if not n.startswith("_")]
    except Exception:  # noqa: BLE001
        return str(st)
    for n in names:
        try:
            v = st.get_editor_property(n)
        except Exception:  # noqa: BLE001
            continue
        out[n] = jv(v, depth)
    return out


def props(obj, names, what=None):
    """{Name: Wert} fuer die genannten Eigenschaften; fehlende stehen im Log."""
    out = {}
    for n in names:
        v = rd(obj, n, KeyError, what)
        if v is not KeyError:
            out[n] = jv(v)
    return out


def post_settings(settings, what):
    """Nur Einstellungen, deren override_<name> an ist (so wirken sie in Unreal)."""
    out = {}
    try:
        names = [n for n in dir(settings) if n.startswith("override_")]
    except Exception as e:  # noqa: BLE001
        log(f"{what}: Einstellungen nicht aufzaehlbar: {e}")
        return out
    for n in names:
        try:
            if not settings.get_editor_property(n):
                continue
        except Exception:  # noqa: BLE001
            continue
        base = n[len("override_"):]
        try:
            out[base] = jv(settings.get_editor_property(base))
        except Exception as e:  # noqa: BLE001
            log(f"{what}: {base} nicht lesbar ({str(e).splitlines()[0][:60]})")
            out[base] = None
    return out


def project_info():
    info = {}
    try:
        info["engine_version"] = str(unreal.SystemLibrary.get_engine_version())
    except Exception as e:  # noqa: BLE001
        log(f"Engine-Version nicht lesbar: {e}")
    try:
        rs = unreal.RendererSettings.get_default_object()
        info["renderer"] = props(rs, [
            "extend_default_luminance_range", "default_feature_auto_exposure", "default_feature_auto_exposure_method",
            "default_feature_auto_exposure_low_percent", "default_feature_auto_exposure_high_percent",
            "default_feature_auto_exposure_min_brightness", "default_feature_auto_exposure_max_brightness",
            "default_feature_auto_exposure_speed_up", "default_feature_auto_exposure_speed_down",
            "default_feature_auto_exposure_bias", "default_feature_bloom", "default_feature_ambient_occlusion",
            "default_feature_ambient_occlusion_static_fraction", "default_feature_motion_blur",
            "default_feature_lens_flare", "default_feature_anti_aliasing", "tonemapper_film",
            "dynamic_global_illumination_method", "reflection_method", "use_hardware_ray_tracing",
            "allow_static_lighting", "early_z_pass", "mobile_hdr"], "RendererSettings")
    except Exception as e:  # noqa: BLE001
        log(f"RendererSettings nicht lesbar: {e}")
    return info


def light_extra(comp, light):
    """Weitere Lichteigenschaften (Beweglichkeit, Abfall, Quellgroesse ...), je in try/except."""
    light["class"] = comp.get_class().get_name()
    for name in ("mobility", "visible", "use_inverse_squared_falloff", "light_falloff_exponent",
                 "indirect_lighting_intensity", "volumetric_scattering_intensity", "cast_shadows", "cast_static_shadow",
                 "cast_dynamic_shadow", "affect_translucent_lighting"):
        v = rd(comp, name, KeyError, "Licht")
        if v is not KeyError:
            light[name] = jv(v)
    for name, key in (("source_radius", "source_radius_m"), ("soft_source_radius", "soft_source_radius_m"),
                      ("source_length", "source_length_m")):
        v = rd(comp, name, KeyError, "Licht")
        if isinstance(v, (int, float)):
            light[key] = float(v) / 100  # cm -> m


def placement_of(actor):
    return placement(actor.get_actor_transform())


def read_extras(layout, actors):
    """project / post / fog / sky / captures / cameras / lightmass / built_data -- jeder Teil fuer sich in try/except."""
    def part(name, fn):
        try:
            layout[name] = fn()
        except Exception as e:  # noqa: BLE001
            log(f"layout.{name} nicht gelesen: {e}")

    part("project", project_info)

    def post():
        out = []
        cls = getattr(unreal, "PostProcessVolume", None)
        for a in actors:
            if cls is None or not isinstance(a, cls):
                continue
            d = dict(actor=a.get_name(), unbound=jv(rd(a, "unbound", None, "PPV")),
                     priority=jv(rd(a, "priority", None, "PPV")), blend_weight=jv(rd(a, "blend_weight", None, "PPV")),
                     blend_radius=jv(rd(a, "blend_radius", None, "PPV")), enabled=jv(rd(a, "enabled", None, "PPV")),
                     **placement_of(a))
            try:
                o, e = a.get_actor_bounds(False)
                d["bounds_origin_m"] = [o.x / 100, o.y / 100, o.z / 100]
                d["bounds_extent_m"] = [e.x / 100, e.y / 100, e.z / 100]
            except Exception as ex:  # noqa: BLE001
                log(f"PPV-Grenzen nicht lesbar: {ex}")
            st = rd(a, "settings", None, "PPV")
            d["settings"] = post_settings(st, "PostProcessVolume " + a.get_name()) if st is not None else {}
            out.append(d)
        log(f"PostProcessVolumes: {len(out)}")
        return out
    part("post", post)

    def fog():
        out = []
        for a in actors:
            for c in a.get_components_by_class(unreal.ExponentialHeightFogComponent):
                d = dict(actor=a.get_name(), **props(c, [
                    "fog_density", "fog_height_falloff", "fog_inscattering_color", "fog_max_opacity", "start_distance",
                    "fog_cutoff_distance", "second_fog_data", "directional_inscattering_exponent",
                    "directional_inscattering_start_distance", "directional_inscattering_color",
                    "inscattering_color_cubemap", "inscattering_color_cubemap_angle", "volumetric_fog",
                    "volumetric_fog_scattering_distribution", "volumetric_fog_albedo", "volumetric_fog_emissive",
                    "volumetric_fog_extinction_scale", "volumetric_fog_distance",
                    "volumetric_fog_static_lighting_scattering_intensity",
                    "override_light_colors_with_fog_inscattering_colors", "holdout", "visible", "mobility"], "Fog"),
                    **placement(c.get_world_transform()))
                out.append(d)
        return out
    part("fog", fog)

    def sky():
        out = []
        for a in actors:
            for c in a.get_components_by_class(unreal.SkyLightComponent):
                out.append(dict(actor=a.get_name(), **props(c, [
                    "intensity", "light_color", "source_type", "cubemap", "lower_hemisphere_is_black",
                    "lower_hemisphere_color", "indirect_lighting_intensity", "volumetric_scattering_intensity",
                    "cast_shadows", "occlusion_max_distance", "contrast", "occlusion_exponent", "min_occlusion",
                    "occlusion_tint", "real_time_capture", "mobility", "visible", "sky_distance_threshold",
                    "affect_translucent_lighting"], "SkyLight"), **placement(c.get_world_transform())))
        return out
    part("sky", sky)

    def captures():
        out = []
        for a in actors:
            for c in a.get_components_by_class(unreal.ReflectionCaptureComponent):
                out.append(dict(actor=a.get_name(), kind=c.get_class().get_name(), **props(c, [
                    "brightness", "influence_radius", "capture_offset", "box_transition_distance", "capture_distance",
                    "cubemap", "visible", "mobility"], "ReflectionCapture"), **placement(c.get_world_transform())))
        log(f"ReflectionCaptures: {len(out)}")
        return out
    part("captures", captures)

    def cameras():
        out = []
        for a in actors:
            if not isinstance(a, unreal.CameraActor):
                continue
            cc = rd(a, "camera_component", None, "Camera")
            d = dict(actor=a.get_name(), kind=a.get_class().get_name(), **placement_of(a))
            if cc is not None:
                d.update(props(cc, ["field_of_view", "aspect_ratio", "constrain_aspect_ratio", "projection_mode",
                                    "post_process_blend_weight"], "Camera"))
                if hasattr(unreal, "CineCameraComponent") and isinstance(cc, unreal.CineCameraComponent):
                    d.update(props(cc, ["current_focal_length", "current_aperture", "current_focus_distance",
                                        "filmback", "lens_settings", "focus_settings", "current_horizontal_fov"],
                                   "CineCamera"))
                st = rd(cc, "post_process_settings", None, "Camera")
                d["post"] = post_settings(st, "Kamera " + a.get_name()) if st is not None else {}
            out.append(d)
        log(f"Kameras: {len(out)}")
        return out
    part("cameras", cameras)

    def lightmass():
        world = None
        for getter in (lambda: unreal.get_editor_subsystem(unreal.UnrealEditorSubsystem).get_editor_world(),
                       lambda: unreal.EditorLevelLibrary.get_editor_world()):
            try:
                world = getter()
                if world:
                    break
            except Exception:  # noqa: BLE001
                continue
        if world is None:
            raise RuntimeError("keine Editor-Welt")
        ws = world.get_world_settings()
        return struct_dump(rd(ws, "lightmass_settings", None, "WorldSettings"))
    part("lightmass", lightmass)

    def built():
        return {"asset": MAP + "_BuiltData", "exists": bool(unreal.EditorAssetLibrary.does_asset_exist(MAP + "_BuiltData"))}
    part("built_data", built)


def asset_class(ad):
    try:
        return str(ad.asset_class_path.asset_name)  # UE 5.1+
    except Exception:  # noqa: BLE001
        return str(ad.asset_class)


def find_map(assets):
    worlds = [str(ad.package_name) for ad in assets if asset_class(ad) == "World"]
    for key in ("demo", "showcase", "overview", "example"):
        for w in worlds:
            if key in w.lower():
                return w
    return worlds[0] if worlds else ""


def main():
    global MAP
    os.makedirs(os.path.join(OUT, "meshes"), exist_ok=True)
    os.makedirs(os.path.join(OUT, "textures"), exist_ok=True)
    reg = unreal.AssetRegistryHelpers.get_asset_registry()
    assets = reg.get_assets_by_path(SRC, recursive=True)
    skip = [x for x in os.environ.get("OP_UE_EXCLUDE", "/Game/StarterContent;/Engine").split(";") if x]
    assets = [ad for ad in assets if not any(str(ad.package_name).startswith(x) for x in skip)]
    log(f"{len(assets)} Assets unter {SRC} (ohne {', '.join(skip)})")
    if MAP == "-":
        MAP = ""
    elif not MAP:
        MAP = find_map(assets)
        log(f"Demo-Karte: {MAP or 'keine im Paket gefunden'}")
    fbx = unreal.FbxExportOption()
    fbx.set_editor_property("collision", False)
    fbx.set_editor_property("level_of_detail", False)
    fbx.set_editor_property("vertex_color", True)
    meshes, materials, textures = {}, {}, {}
    if LAYOUT_ONLY:
        log("OP_UE_ONLY=layout: kein FBX-/TGA-Export, meshes.json und materials.json bleiben unberuehrt")
    for ad in ([] if LAYOUT_ONLY else assets):
        obj = ad.get_asset()
        if isinstance(obj, unreal.StaticMesh):
            name = obj.get_name()
            export(obj, os.path.join(OUT, "meshes", name + ".fbx"), unreal.StaticMeshExporterFBX(), fbx)
            bounds = obj.get_bounds()
            ext = bounds.box_extent
            slots = []
            for sm in obj.get_editor_property("static_materials"):
                mi = sm.get_editor_property("material_interface")
                slot = str(sm.get_editor_property("material_slot_name"))
                if mi and mi.get_name() not in materials:
                    materials[mi.get_name()] = texture_params(mi)
                    sc, vc = number_params(mi)
                    if sc:
                        materials[mi.get_name()]["_scalars"] = sc
                    if vc:
                        materials[mi.get_name()]["_vectors"] = vc
                    materials[mi.get_name()].update(blend_info(mi))
                slots.append({"slot": slot, "material": mi.get_name() if mi else None})
            try:
                tris = unreal.EditorStaticMeshLibrary.get_number_verts(obj, 0)
            except Exception:  # noqa: BLE001
                tris = None
            meshes[name] = {"path": obj.get_path_name(), "size_m": [ext.x * 0.02, ext.y * 0.02, ext.z * 0.02],
                            "vertices_lod0": tris, "slots": slots}
            log(f"Mesh {name}: {ext.x * 0.02:.2f} x {ext.y * 0.02:.2f} x {ext.z * 0.02:.2f} m")
        elif isinstance(obj, unreal.Texture2D):
            name = obj.get_name()
            if export(obj, os.path.join(OUT, "textures", name + ".tga"), unreal.TextureExporterTGA()):
                textures[obj.get_path_name()] = name + ".tga"
    # Texturen, die ein Material aus einem anderen Content-Ordner holt (gemeinsame Bibliotheken des Verkaeufers)
    for m in ([] if LAYOUT_ONLY else materials.values()):
        for k, path in list(m.items()):
            if k.startswith("_") or not isinstance(path, str) or path in textures:
                continue
            tex = unreal.load_asset(path)
            if isinstance(tex, unreal.Texture2D):
                name = tex.get_name()
                if export(tex, os.path.join(OUT, "textures", name + ".tga"), unreal.TextureExporterTGA()):
                    textures[path] = name + ".tga"
                    log(f"Textur ausserhalb von {SRC} mitgenommen: {path}")
            else:
                log(f"Textur nicht exportierbar ({type(tex).__name__ if tex else 'nicht ladbar'}): {path}")
    for m in materials.values():
        for k in list(m):
            if not k.startswith("_") and isinstance(m[k], str):
                m[k] = {"path": m[k], "file": textures.get(m[k])}
    if not LAYOUT_ONLY:
        with open(os.path.join(OUT, "meshes.json"), "w", encoding="utf-8") as f:
            json.dump(meshes, f, indent=1)
        with open(os.path.join(OUT, "materials.json"), "w", encoding="utf-8") as f:
            json.dump(materials, f, indent=1)
    if MAP:
        try:
            unreal.EditorLoadingAndSavingUtils.load_map(MAP)
            if hasattr(unreal, "EditorActorSubsystem"):  # UE 5
                sub = unreal.get_editor_subsystem(unreal.EditorActorSubsystem)
            else:  # UE 4.27
                sub = unreal.EditorLevelLibrary
            layout = {"units": "m", "frame": "Unreal-Welt: x vorn, y rechts, z oben (linkshaendig)", "map": MAP,
                      "meshes": [], "lights": [], "decals": []}
            for actor in sub.get_all_level_actors():
                for comp in actor.get_components_by_class(unreal.StaticMeshComponent):
                    mesh = comp.get_editor_property("static_mesh")
                    if not mesh:
                        continue
                    overrides = [m.get_name() if m else None
                                 for m in comp.get_editor_property("override_materials") or []]
                    if isinstance(comp, unreal.InstancedStaticMeshComponent):  # auch HISM/Foliage
                        for i in range(comp.get_instance_count()):
                            t = instance_transform(comp, i)
                            if t is not None:
                                layout["meshes"].append(dict(mesh=mesh.get_name(), actor=actor.get_name(), instance=i,
                                                             materials=overrides, **placement(t)))
                        continue
                    layout["meshes"].append(dict(mesh=mesh.get_name(), actor=actor.get_name(), materials=overrides,
                                                 **placement(comp.get_world_transform())))
                for comp in actor.get_components_by_class(unreal.LightComponent):
                    kind = comp.get_class().get_name()
                    c = comp.get_editor_property("light_color")
                    light = dict(kind=kind, actor=actor.get_name(), color_srgb=[c.r / 255, c.g / 255, c.b / 255],
                                 intensity=float(comp.get_editor_property("intensity")),
                                 **placement(comp.get_world_transform()))
                    for prop in ("intensity_units", "attenuation_radius", "inner_cone_angle", "outer_cone_angle",
                                 "source_width", "source_height", "source_radius", "temperature", "use_temperature"):
                        try:
                            v = comp.get_editor_property(prop)
                        except Exception:  # noqa: BLE001  (gibt es nicht bei jeder Lichtart)
                            continue
                        light[prop] = v if isinstance(v, (bool, int, float)) else str(v)
                    if "attenuation_radius" in light:
                        light["attenuation_radius"] = float(light["attenuation_radius"]) / 100  # cm -> m
                    try:
                        light_extra(comp, light)
                    except Exception as e:  # noqa: BLE001
                        log(f"Licht {actor.get_name()}: Zusatzeigenschaften nicht lesbar: {e}")
                    layout["lights"].append(light)
                for comp in actor.get_components_by_class(unreal.DecalComponent):
                    mat = comp.get_editor_property("decal_material")
                    size = comp.get_editor_property("decal_size")
                    layout["decals"].append(dict(material=mat.get_name() if mat else None, actor=actor.get_name(),
                                                 size_m=[size.x / 100, size.y / 100, size.z / 100],
                                                 **placement(comp.get_world_transform())))
                    if mat and mat.get_name() not in materials:
                        log(f"Abziehbild-Material {mat.get_name()}: nur in layout.json genannt (keine Mesh-Textur)")
            try:
                read_extras(layout, list(sub.get_all_level_actors()))
            except Exception as e:  # noqa: BLE001
                log(f"Zusatzdaten des Layouts nicht gelesen: {e}")
            with open(os.path.join(OUT, "layout.json"), "w", encoding="utf-8") as f:
                json.dump(layout, f, indent=1)
            log(f"Layout aus {MAP}: {len(layout['meshes'])} Teile, {len(layout['lights'])} Lichter, "
                f"{len(layout['decals'])} Abziehbilder")
        except Exception as e:  # noqa: BLE001
            log(f"Layout nicht gelesen ({MAP}): {e}")
    log(f"fertig: {len(meshes)} Meshes, {len(textures)} Texturen, {len(materials)} Materialien -> {OUT}")
    with open(os.path.join(OUT, "export.log"), "w", encoding="utf-8") as f:
        f.write("\n".join(log_lines) + "\n")


main()
