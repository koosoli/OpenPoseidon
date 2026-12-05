"""Unreal Engine 5.3: Knotengraph der Materialien des Fab-Tunnels lesen (MrDudeX, 14.11.2026).

Wofuer: Die Fab-Waende sind dunkel, feucht und schmutzig, unsere hell. Die Materialinstanzen nennen eine Nass- und
Staubschicht ("Wet Albedo Multiplier", "Dust Blend", "Alpha Vertex Contrast", "Slope"), aber nicht, WOVON die Naesse
abhaengt (Vertexfarbe? Hangneigung? Weltraum-Rauschtextur? globaler Parameter?). Das steht nur im Elternmaterial.
Dieses Skript schreibt fuer die genannten Instanzen:
  * die Kette der Eltern bis zum Master-Material, je Stufe statische Schalter und Parameter,
  * vom Master die Knoten hinter BaseColor, Roughness, Normal, Metallic, Opacity rekursiv (auch in Materialfunktionen):
    Klasse, Name, Parametername, Konstanten, Texturen, Eingaenge -- als Baum,
  * alle im Master benutzten Texturen,
  * je Static-Mesh-Komponente der Demo-Karte mit diesen Materialien: Custom Primitive Data und ob sie eigene
    (gemalte) Vertexfarben traegt.
Ergebnis: <OP_UE_OUT>\\matgraph.json und matgraph.log. Liest nur, aendert nichts am Projekt.

    UnrealEditor-Cmd.exe "<Projekt>.uproject" -run=pythonscript -script="<dieser Pfad>"
    (oder ueexport.ps1 mit SCRIPT=ue_material_graph.py)
Umgebung: OP_UE_OUT (Zielordner), OP_UE_MATS (Komma-Liste der Instanzen, Standard siehe MATS), OP_UE_MAP (Karte).
"""
import json
import os

import unreal

OUT = os.environ.get("OP_UE_OUT", r"H:\OpenPoseidonAssets\fab\underground-tunnel\ue-export")
MAP = os.environ.get("OP_UE_MAP", "") or "/Game/UndergroundTunnel/Maps/Demonstration"
MATS = [m.strip() for m in os.environ.get("OP_UE_MATS", "MI_Env_ConcreteWall01a,MI_Env_ConcreteWall01b,"
        "MI_Env_ConcreteWall06a,MI_Env_ConcreteFloor01a,MI_Prop_VentilationPipe01a,MI_Prop_PipeSet01a,"
        "MI_Decal_Basic_Text,MI_Decal_Debris01a").split(",") if m]
lines = []
lib = unreal.MaterialEditingLibrary


def log(s):
    unreal.log(f"[OP-Matgraph] {s}")
    lines.append(str(s))


def prop(o, name):
    try:
        return o.get_editor_property(name)
    except Exception:  # noqa: BLE001
        return None


def plain(v):
    if v is None or isinstance(v, (bool, int, float, str)):
        return v
    if isinstance(v, unreal.Name):
        return str(v)
    if isinstance(v, unreal.LinearColor):
        return [v.r, v.g, v.b, v.a]
    if isinstance(v, unreal.Object):
        try:
            return v.get_path_name()
        except Exception:  # noqa: BLE001
            return str(v)
    if isinstance(v, (list, tuple)) or type(v).__name__ == "Array":
        return [plain(x) for x in v]
    try:
        return str(v)
    except Exception:  # noqa: BLE001
        return "?"


INTERESTING = ("parameter_name", "r", "g", "b", "a", "const_a", "const_b", "constant", "default_value", "texture",
               "coordinate_index", "texture_object", "material_function", "desc", "function_input_type",
               "input_name", "output_name", "mask_r", "mask_g", "mask_b", "mask_a", "r_mask", "g_mask", "b_mask",
               "a_mask", "component", "group", "default_value_r", "sampler_type", "collection", "parameter_name",
               "world_position_shader_offset", "vector_type", "texture_size", "exponent_in", "const_exponent",
               "use_blend_by_alpha", "blend_type", "default_bool", "inputs", "outputs")


def node(material, expr, seen, depth):
    key = expr.get_path_name()
    d = {"class": expr.get_class().get_name(), "name": expr.get_name()}
    for p in INTERESTING:
        v = prop(expr, p)
        if v is not None and p not in ("inputs", "outputs"):
            d[p] = plain(v)
    try:
        d["input_names"] = [str(n) for n in lib.get_material_expression_input_names(expr)]
    except Exception:  # noqa: BLE001
        pass
    if key in seen or depth > 60:
        d["ref"] = True
        return d
    seen.add(key)
    try:
        kids = lib.get_inputs_for_material_expression(material, expr) or []
    except Exception as e:  # noqa: BLE001
        kids = []
        d["inputs_error"] = str(e)
    d["in"] = []
    for i, k in enumerate(kids):
        if not k:
            d["in"].append(None)
            continue
        n = node(material, k, seen, depth + 1)
        try:
            n["from_output"] = str(lib.get_input_node_output_name_for_material_expression(
                expr, d.get("input_names", [""] * 99)[i]))
        except Exception:  # noqa: BLE001
            pass
        d["in"].append(n)
    # Materialfunktion: in die Funktion hineinsehen (ihre Ausgaenge)
    fn = prop(expr, "material_function")
    if fn is not None and key + "#fn" not in seen:
        seen.add(key + "#fn")
        d["function"] = function_graph(fn, seen, depth + 1)
    return d


def function_graph(fn, seen, depth):
    """Ausgaenge einer Materialfunktion rekursiv (UE 5.8: get_material_function_expressions und
    get_inputs_for_material_function_expression)."""
    out = {"path": fn.get_path_name(), "outputs": []}
    try:
        exprs = lib.get_material_function_expressions(fn) or []
    except Exception as e:  # noqa: BLE001
        out["note"] = f"Ausdruecke der Funktion nicht lesbar: {e}"
        return out
    for e in exprs:
        if e.get_class().get_name() == "MaterialExpressionFunctionOutput":
            out["outputs"].append(node_fn(fn, e, seen, depth))
    return out


def node_fn(fn, expr, seen, depth):
    key = expr.get_path_name()
    d = {"class": expr.get_class().get_name(), "name": expr.get_name()}
    for p in INTERESTING:
        v = prop(expr, p)
        if v is not None and p not in ("inputs", "outputs"):
            d[p] = plain(v)
    try:
        d["input_names"] = [str(n) for n in lib.get_material_expression_input_names(expr)]
    except Exception:  # noqa: BLE001
        pass
    if key in seen or depth > 60:
        d["ref"] = True
        return d
    seen.add(key)
    try:
        kids = lib.get_inputs_for_material_function_expression(fn, expr) or []
    except Exception as e:  # noqa: BLE001
        kids = []
        d["inputs_error"] = str(e)
    outs = []
    for i, k in enumerate(kids):
        if k is None:
            outs.append(None)
            continue
        n = node_fn(fn, k, seen, depth + 1)
        try:
            n["from_output"] = str(lib.get_input_node_output_name_for_material_expression(expr, d.get("input_names", [""] * 99)[i]))
        except Exception:  # noqa: BLE001
            pass
        outs.append(n)
    d["in"] = outs
    f2 = prop(expr, "material_function")
    if f2 is not None and key + "#fn" not in seen:
        seen.add(key + "#fn")
        d["function"] = function_graph(f2, seen, depth + 1)
    return d


def chain(mi):
    out = []
    m = mi
    while m is not None:
        st = {"name": m.get_name(), "class": m.get_class().get_name(), "path": m.get_path_name()}
        if isinstance(m, unreal.MaterialInstance):
            sp = prop(m, "static_parameters")
            if sp is not None:
                sw = []
                for s in prop(sp, "static_switch_parameters") or []:
                    info = prop(s, "parameter_info")
                    sw.append([str(prop(info, "name")), bool(prop(s, "value")), bool(prop(s, "override"))])
                st["static_switches"] = sw
            for pname in ("scalar_parameter_values", "vector_parameter_values", "texture_parameter_values"):
                vals = []
                for v in prop(m, pname) or []:
                    vals.append([str(prop(prop(v, "parameter_info"), "name")), plain(prop(v, "parameter_value"))])
                st[pname] = vals
            m = prop(m, "parent")
        else:
            try:
                st["static_switch_names"] = [str(n) for n in lib.get_static_switch_parameter_names(m)]
            except Exception:  # noqa: BLE001
                pass
            out.append(st)
            break
        out.append(st)
    return out, m


def main():
    os.makedirs(OUT, exist_ok=True)
    reg = unreal.AssetRegistryHelpers.get_asset_registry()
    found = {}
    alle = MATS == ["*"]
    for ad in reg.get_assets_by_path("/Game", recursive=True):
        n = str(ad.asset_name)
        cls = str(ad.asset_class_path.asset_name) if hasattr(ad, "asset_class_path") else str(ad.asset_class)
        if n in MATS or (alle and cls == "MaterialInstanceConstant"):
            found[n] = str(ad.package_name)
    if alle:
        MATS[:] = sorted(found)
    res = {"instances": {}, "masters": {}}
    for n in MATS:
        if n not in found:
            log(f"{n}: nicht gefunden")
            continue
        mi = unreal.EditorAssetLibrary.load_asset(found[n])
        ch, master = chain(mi)
        res["instances"][n] = ch
        if master is None or master.get_path_name() in res["masters"]:
            continue
        mres = {"path": master.get_path_name()}
        try:
            mres["textures"] = [t.get_path_name() for t in lib.get_used_textures(master)]
        except Exception as e:  # noqa: BLE001
            mres["textures_error"] = str(e)
        for label, mp in (("BaseColor", "MP_BASE_COLOR"), ("Roughness", "MP_ROUGHNESS"), ("Normal", "MP_NORMAL"),
                          ("Metallic", "MP_METALLIC"), ("Opacity", "MP_OPACITY"), ("AO", "MP_AMBIENT_OCCLUSION"),
                          ("Specular", "MP_SPECULAR"), ("Emissive", "MP_EMISSIVE_COLOR")):
            try:
                e = lib.get_material_property_input_node(master, getattr(unreal.MaterialProperty, mp))
            except Exception as ex:  # noqa: BLE001
                mres[label] = {"error": str(ex)}
                continue
            mres[label] = node(master, e, set(), 0) if e else None
        res["masters"][master.get_path_name()] = mres
        log(f"{n}: Master {master.get_path_name()}")
    # Komponenten der Karte mit diesen Materialien
    comps = []
    try:
        if MAP == "-":
            raise RuntimeError("Karte abgeschaltet (OP_UE_MAP=-)")
        world = unreal.EditorLoadingAndSavingUtils.load_map(MAP)
        if hasattr(unreal, "EditorActorSubsystem"):  # UE 5
            actors = unreal.get_editor_subsystem(unreal.EditorActorSubsystem).get_all_level_actors()
        else:
            actors = unreal.EditorLevelLibrary.get_all_level_actors()
        decals = []
        for a in actors:
            for c in a.get_components_by_class(unreal.DecalComponent):
                m = c.get_decal_material() if hasattr(c, "get_decal_material") else prop(c, "decal_material")
                e = {"actor": a.get_name(), "class": a.get_class().get_name(), "material": m.get_name() if m else None}
                if m is not None:
                    e["material_class"] = m.get_class().get_name()
                    e["parent"] = plain(prop(m, "parent"))
                    for pname in ("texture_parameter_values", "scalar_parameter_values", "vector_parameter_values"):
                        e[pname] = [[str(prop(prop(v, "parameter_info"), "name")), plain(prop(v, "parameter_value"))]
                                    for v in (prop(m, pname) or [])]
                    try:
                        e["used_textures"] = [t.get_path_name() for t in lib.get_used_textures(m)]
                    except Exception:  # noqa: BLE001
                        pass
                # Blueprint-Variablen des Abziehbild-Actors (Text, Textur, Farbe ...)
                for vn in ("Text", "Texture", "Decal Texture", "DecalTexture", "Number", "Color", "Colour", "Opacity"):
                    v = prop(a, vn.lower().replace(" ", "_"))
                    if v is not None:
                        e["bp_" + vn] = plain(v)
                decals.append(e)
        res["decals"] = decals
        log(f"Abziehbilder: {len(decals)}")
        # Szene (14.11., fuer die Licht-Sitzung): Nachbearbeitung, Nebel, Himmelslicht, Lichter -- alles, was die
        # Fab-Bilder dunkel, warm und dunstig macht und kein Material ist
        scene = {"post": [], "fog": [], "sky": [], "lights": [], "reflection": []}
        PP = ("auto_exposure_method", "auto_exposure_bias", "auto_exposure_min_brightness", "auto_exposure_max_brightness",
              "auto_exposure_apply_physical_camera_exposure", "auto_exposure_low_percent", "auto_exposure_high_percent",
              "bloom_intensity", "bloom_threshold", "color_saturation", "color_contrast", "color_gamma", "color_gain",
              "color_offset", "color_saturation_shadows", "color_contrast_shadows", "color_gain_shadows",
              "color_gamma_shadows", "color_saturation_highlights", "color_gain_highlights", "color_grading_lut",
              "color_grading_intensity", "white_temp", "white_tint", "film_slope", "film_toe", "film_shoulder",
              "film_black_clip", "film_white_clip", "scene_color_tint", "vignette_intensity", "grain_intensity",
              "ambient_occlusion_intensity", "ambient_occlusion_radius", "indirect_lighting_intensity",
              "indirect_lighting_color", "ambient_cube_intensity", "ambient_cube_tint", "local_exposure_contrast_scale",
              "local_exposure_highlight_contrast_scale", "local_exposure_shadow_contrast_scale",
              "screen_space_reflection_intensity", "lens_flare_intensity", "chromatic_aberration_start_offset",
              "scene_fringe_intensity", "depth_of_field_focal_distance", "depth_of_field_fstop", "motion_blur_amount",
              "dynamic_global_illumination_method", "reflection_method", "lumen_scene_lighting_quality")
        for a in actors:
            cn = a.get_class().get_name()
            try:
                if cn == "PostProcessVolume":
                    st = prop(a, "settings")
                    e = {"actor": a.get_name(), "unbound": plain(prop(a, "unbound")), "priority": plain(prop(a, "priority")),
                         "blend_weight": plain(prop(a, "blend_weight")), "pos": plain(a.get_actor_location()),
                         "scale": plain(a.get_actor_scale3d())}
                    for k in PP:
                        if prop(st, "override_" + k) or k in ("color_grading_lut",):
                            e[k] = plain(prop(st, k))
                    e["overrides"] = [k for k in PP if prop(st, "override_" + k)]
                    scene["post"].append(e)
                for c in a.get_components_by_class(unreal.ExponentialHeightFogComponent):
                    scene["fog"].append({"actor": a.get_name(), "pos": plain(a.get_actor_location()), **{k: plain(prop(c, k)) for k in (
                        "fog_density", "fog_height_falloff", "fog_inscattering_luminance", "fog_inscattering_color",
                        "fog_max_opacity", "start_distance", "fog_cutoff_distance", "volumetric_fog",
                        "volumetric_fog_scattering_distribution", "volumetric_fog_albedo", "volumetric_fog_extinction_scale",
                        "volumetric_fog_distance", "directional_inscattering_luminance", "second_fog_data")}})
                for c in a.get_components_by_class(unreal.SkyLightComponent):
                    scene["sky"].append({"actor": a.get_name(), **{k: plain(prop(c, k)) for k in (
                        "intensity", "light_color", "source_type", "cubemap", "lower_hemisphere_is_black",
                        "lower_hemisphere_color", "mobility", "indirect_lighting_intensity", "volumetric_scattering_intensity")}})
                for c in a.get_components_by_class(unreal.LightComponent):
                    scene["lights"].append({"actor": a.get_name(), "class": c.get_class().get_name(),
                                            "pos": plain(c.get_world_location()), **{k: plain(prop(c, k)) for k in (
                        "intensity", "intensity_units", "light_color", "temperature", "use_temperature", "attenuation_radius",
                        "inner_cone_angle", "outer_cone_angle", "source_radius", "soft_source_radius", "source_length",
                        "indirect_lighting_intensity", "volumetric_scattering_intensity", "cast_shadows", "mobility",
                        "light_function_material", "ies_texture", "use_ies_brightness", "visible")}})
                for c in a.get_components_by_class(unreal.ReflectionCaptureComponent):
                    scene["reflection"].append({"actor": a.get_name(), "class": c.get_class().get_name(),
                                                "pos": plain(c.get_world_location()), "brightness": plain(prop(c, "brightness"))})
            except Exception as ex:  # noqa: BLE001
                log(f"Szene {a.get_name()}: {ex}")
        try:
            ws = world.get_world_settings()
            scene["world"] = {k: plain(prop(ws, k)) for k in ("lightmass_settings", "default_color_scale", "default_max_distance_field_occlusion_distance")}
        except Exception as ex:  # noqa: BLE001
            scene["world_error"] = str(ex)
        res["scene"] = scene
        log(f"Szene: {len(scene['post'])} Nachbearbeitung, {len(scene['fog'])} Nebel, {len(scene['sky'])} Himmelslicht, "
            f"{len(scene['lights'])} Lichter, {len(scene['reflection'])} Reflexionsproben")
        for a in actors:
            for c in a.get_components_by_class(unreal.StaticMeshComponent):
                mats = [m.get_name() for m in (c.get_materials() or []) if m]
                if not any(m in MATS for m in mats):
                    continue
                e = {"actor": a.get_name(), "mesh": c.static_mesh.get_name() if c.static_mesh else None, "mats": mats}
                cpd = prop(c, "custom_primitive_data")
                if cpd is not None:
                    e["cpd"] = plain(prop(cpd, "data"))
                lod = prop(c, "lod_data")
                if lod:
                    e["lod_data"] = len(lod)
                comps.append(e)
        log(f"Komponenten mit den Materialien: {len(comps)} (Welt {world.get_name() if world else '?'})")
    except Exception as ex:  # noqa: BLE001
        log(f"Karte nicht lesbar: {ex}")
    res["components"] = comps[:400]
    # Texturen: sRGB, Kompression (fuer die Detailtexturen: wird T_Detail_* als sRGB oder linear gelesen?)
    texinfo = {}
    want = [t for t in os.environ.get("OP_UE_TEXINFO", "T_Detail_Concrete01a_Albedo,T_Detail_Concrete02a_Albedo,"
            "T_ConcreteWall01a_BaseColor,T_VentilationPipe01a_albedo").split(",") if t]
    for ad in reg.get_assets_by_path("/Game", recursive=True):
        acls = str(ad.asset_class_path.asset_name) if hasattr(ad, "asset_class_path") else str(ad.asset_class)
        if str(ad.asset_name) in want or (want == ["*"] and acls == "Texture2D"):
            t = unreal.EditorAssetLibrary.load_asset(str(ad.package_name))
            texinfo[str(ad.asset_name)] = {k: plain(prop(t, k)) for k in ("srgb", "compression_settings", "lod_group",
                                           "adjust_brightness", "adjust_saturation", "adjust_vibrance",
                                           "adjust_brightness_curve", "adjust_rgb_curve", "adjust_min_alpha")}
    res["textures"] = texinfo
    res["lib_functions"] = [n for n in dir(lib) if "unction" in n or "xpression" in n]
    with open(os.path.join(OUT, "matgraph.json"), "w", encoding="utf-8") as f:
        json.dump(res, f, indent=1)
    with open(os.path.join(OUT, "matgraph.log"), "w", encoding="utf-8") as f:
        f.write("\n".join(lines) + "\n")
    log("fertig")


main()
