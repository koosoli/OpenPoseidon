"""Unreal Engine 5.8: export Quixel Megaplants (Fab) as FBX/TGA, with their Nanite Assemblies resolved.

A Megaplants pack holds a PVE graph plus pre-built "finished" plants (e.g. Tree_European_Beech_01_A..D) next to it.
Those are skeletal meshes whose Nanite Assembly instances further meshes on bones (tree -> branches -> twigs ->
leaves). The FBX exporter writes only the base mesh, and FMeshNaniteSettings.NaniteAssemblyData is a plain UPROPERTY()
that Python cannot read by name -- but struct.export_text() prints it. This script walks every finished plant's
assembly recursively, exports each distinct part mesh once and writes the instance tree to assembly.json.
mp_flatten.py then composes each plant into one mesh (npz) with LODs for ue2op.py.

Run (rendering must be allowed: the skeletal FBX exporter asserts on a null RHI):
  UnrealEditor-Cmd.exe <MegaplantsExport.uproject> -run=pythonscript -script=<this> -unattended -nosplash
      -AllowCommandletRendering
Environment:
  OP_MP_SRC    content root (default /Game/Megaplant_Library)
  OP_MP_OUT    output folder (default D:\\OpenPoseidonAssets\\fab\\megaplants\\ue-export)
  OP_MP_ROOTS  ;-separated asset paths of the plants to export (default: every SkeletalMesh in a folder that also
               holds a ProceduralVegetation asset, i.e. <Pack>/<Pack>_01/<Name>_A..D)
  OP_MP_ONLY   "json": only assembly.json/materials.json, no FBX/TGA (fast)
Output: parts\\<mesh>.fbx, textures\\<tex>.tga, assembly.json, materials.json, meshes.json (plants only), export.log.
Fab content (the development guidelines 1g): output stays under D:\\OpenPoseidonAssets\\fab\\, never in git.
"""

import json
import os
import re

import unreal

SRC = os.environ.get("OP_MP_SRC", "/Game/Megaplant_Library")
OUT = os.environ.get("OP_MP_OUT", r"D:\OpenPoseidonAssets\fab\megaplants\ue-export")
ROOTS = [x for x in os.environ.get("OP_MP_ROOTS", "").split(";") if x]
ONLY_JSON = os.environ.get("OP_MP_ONLY", "").strip().lower() == "json"

log_lines = []


def log(s):
    unreal.log(f"[OP-MP] {s}")
    log_lines.append(s)


def asset_class(ad):
    try:
        return str(ad.asset_class_path.asset_name)
    except Exception:  # noqa: BLE001
        return str(ad.asset_class)


def export(obj, filename, exporter):
    task = unreal.AssetExportTask()
    task.object = obj
    task.filename = filename
    task.automated = True
    task.prompt = False
    task.replace_identical = True
    task.exporter = exporter
    if isinstance(exporter, (unreal.StaticMeshExporterFBX, unreal.SkeletalMeshExporterFBX)):
        o = unreal.FbxExportOption()
        o.set_editor_property("collision", False)
        o.set_editor_property("level_of_detail", False)
        o.set_editor_property("vertex_color", True)
        task.options = o
    ok = unreal.Exporter.run_asset_export_task(task)
    if not ok:
        log(f"EXPORT FAILED: {obj.get_path_name()} -> {filename}")
    return ok


# --- material helpers (same output shape as tests/content/tunnel/src/ue_export_tunnel.py) -----------------------
def texture_params(material):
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
            log(f"textures of {material.get_name()} unreadable: {e}")
    return out


def number_params(material):
    scalars, vectors = {}, {}
    m = material
    while m is not None:
        if isinstance(m, unreal.MaterialInstance):
            for sp in m.get_editor_property("scalar_parameter_values") or []:
                scalars.setdefault(str(sp.get_editor_property("parameter_info").get_editor_property("name")),
                                   float(sp.get_editor_property("parameter_value")))
            for vp in m.get_editor_property("vector_parameter_values") or []:
                c = vp.get_editor_property("parameter_value")
                vectors.setdefault(str(vp.get_editor_property("parameter_info").get_editor_property("name")),
                                   [c.r, c.g, c.b, c.a])
            m = m.get_editor_property("parent")
        else:
            m = None
    return scalars, vectors


def blend_info(material):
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
        log(f"blend mode of {material.get_name()} unreadable: {e}")
    return out


# --- Nanite Assembly ---------------------------------------------------------------------------------------------
_F = r"(-?[0-9.]+(?:e[-+]?[0-9]+)?)"
RE_PART = re.compile(r'MeshObjectPath="([^"]+)"')
RE_ROT = re.compile(r"Rotation=\(X=" + _F + ",Y=" + _F + ",Z=" + _F + ",W=" + _F + r"\)")
RE_TRA = re.compile(r"Translation=\(X=" + _F + ",Y=" + _F + ",Z=" + _F + r"\)")
RE_SCA = re.compile(r"Scale3D=\(X=" + _F + ",Y=" + _F + ",Z=" + _F + r"\)")
RE_SPACE = re.compile(r"TransformSpace=(\w+)")


def parse_node(chunk):
    """One '(PartIndex=...' chunk of the exported Nodes array -> node dict (missing fields take UE's defaults)."""
    part = int(re.match(r"(\d+)", chunk).group(1))
    r, t, s, sp = RE_ROT.search(chunk), RE_TRA.search(chunk), RE_SCA.search(chunk), RE_SPACE.search(chunk)
    return {"part": part, "space": sp.group(1) if sp else "Local",
            "q": [float(x) for x in r.groups()] if r else [0.0, 0.0, 0.0, 1.0],
            "t": [float(x) for x in t.groups()] if t else [0.0, 0.0, 0.0],
            "s": [float(x) for x in s.groups()] if s else [1.0, 1.0, 1.0],
            "bones": [int(b) for b in re.findall(r"BoneIndex=(\d+)", chunk)]}


def assembly_of(mesh):
    """(parts [path], nodes [{part, space, q xyzw, t cm, s, bones}]) of a mesh's Nanite Assembly, or ([], [])."""
    try:
        txt = mesh.get_editor_property("nanite_settings").export_text()
    except Exception as e:  # noqa: BLE001
        log(f"{mesh.get_name()}: nanite_settings unreadable ({e})")
        return [], []
    i = txt.find("NaniteAssemblyData=")
    if i < 0:
        return [], []
    txt = txt[i:]
    j = txt.find("Nodes=")
    parts = RE_PART.findall(txt[:j] if j >= 0 else txt)
    nodes = []
    if j >= 0:
        nodes = [parse_node(c) for c in txt[j:].split("(PartIndex=")[1:]]
    return parts, nodes


def find_roots(assets):
    pve_dirs = {str(ad.package_path) for ad in assets if asset_class(ad) == "ProceduralVegetation"}
    return sorted(str(ad.package_name) for ad in assets
                  if asset_class(ad) == "SkeletalMesh" and str(ad.package_path) in pve_dirs)


def main():
    for d in ("parts", "textures"):
        os.makedirs(os.path.join(OUT, d), exist_ok=True)
    reg = unreal.AssetRegistryHelpers.get_asset_registry()
    assets = reg.get_assets_by_path(SRC, recursive=True)
    roots = ROOTS or find_roots(assets)
    log(f"{len(assets)} assets under {SRC}; {len(roots)} finished plants: {', '.join(r.split('/')[-1] for r in roots)}")
    assembly, materials, plants = {}, {}, {}
    todo = list(roots)
    while todo:
        path = todo.pop(0)
        pkg = path.split(".")[0]
        name = pkg.split("/")[-1]
        if name in assembly:
            continue
        mesh = unreal.load_asset(pkg)
        if mesh is None:
            log(f"not loadable: {path}")
            assembly[name] = {"path": pkg, "missing": True}
            continue
        parts, nodes = assembly_of(mesh)
        part_names = [p.split(".")[0].split("/")[-1] for p in parts]
        skeletal = isinstance(mesh, unreal.SkeletalMesh)
        if skeletal:
            slot_mats = [m.material_interface for m in mesh.materials]
            sub = unreal.get_editor_subsystem(unreal.SkeletalMeshEditorSubsystem)
            nverts = sub.get_num_verts(mesh, 0)
        else:
            slot_mats = [m.get_editor_property("material_interface") for m in mesh.get_editor_property("static_materials")]
            nverts = unreal.EditorStaticMeshLibrary.get_number_verts(mesh, 0)
        for mi in slot_mats:
            if mi and mi.get_name() not in materials:
                materials[mi.get_name()] = texture_params(mi)
                sc, vc = number_params(mi)
                if sc:
                    materials[mi.get_name()]["_scalars"] = sc
                if vc:
                    materials[mi.get_name()]["_vectors"] = vc
                materials[mi.get_name()].update(blend_info(mi))
        b = mesh.get_bounds()
        assembly[name] = {"path": pkg, "class": "SkeletalMesh" if skeletal else "StaticMesh", "verts_lod0": nverts,
                          "slots": [m.get_name() if m else None for m in slot_mats],
                          "bounds_cm": {"origin": [b.origin.x, b.origin.y, b.origin.z],
                                        "extent": [b.box_extent.x, b.box_extent.y, b.box_extent.z]},
                          "parts": part_names, "nodes": nodes}
        if not ONLY_JSON:
            fbx = os.path.join(OUT, "parts", name + ".fbx")
            if not os.path.exists(fbx):
                export(mesh, fbx, unreal.SkeletalMeshExporterFBX() if skeletal else unreal.StaticMeshExporterFBX())
        log(f"{name}: {nverts} verts, {len(parts)} parts, {len(nodes)} nodes")
        todo += [p for p in parts if p.split(".")[0].split("/")[-1] not in assembly]
        if path in roots:
            pack = pkg.split("/")[-3] if len(pkg.split("/")) >= 3 else ""
            plants[name] = {"path": pkg, "pack": pack, "size_m": [b.box_extent.x * 0.02, b.box_extent.y * 0.02,
                                                                   b.box_extent.z * 0.02]}
    # textures used by the materials
    textures = {}
    for m in materials.values():
        for k, p in list(m.items()):
            if k.startswith("_") or not isinstance(p, str):
                continue
            if p not in textures:
                tex = unreal.load_asset(p)
                fn = tex.get_name() + ".tga" if isinstance(tex, unreal.Texture2D) else None
                if fn and not ONLY_JSON and not os.path.exists(os.path.join(OUT, "textures", fn)):
                    if not export(tex, os.path.join(OUT, "textures", fn), unreal.TextureExporterTGA()):
                        fn = None
                textures[p] = fn
            m[k] = {"path": p, "file": textures[p]}
    for fn, data in (("assembly.json", assembly), ("materials.json", materials), ("meshes.json", plants)):
        with open(os.path.join(OUT, fn), "w", encoding="utf-8") as f:
            json.dump(data, f, indent=1)
    log(f"done: {len(plants)} plants, {len(assembly)} meshes, {len(materials)} materials, "
        f"{sum(1 for v in textures.values() if v)} textures -> {OUT}")
    with open(os.path.join(OUT, "export.log"), "w", encoding="utf-8") as f:
        f.write("\n".join(log_lines) + "\n")


main()
