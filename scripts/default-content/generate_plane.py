"""The planes pack (@OP_Planes): a retail plane's model with its visual levels from a Sketchfab model (owner, 2026-11-01:
"lets try the plane"). Every level of the retail model but the visual ones is kept -- geometry and its mass, fire
geometry, the pilot's view, memory points, land contact -- so the retail config, its weapons and its pilot fit; the
visual levels carry the retail model's animated selections (the split ailerons, the flaps, the elevators, the rudders,
the gear legs) so Airplane turns them, the memory points their hinges, the land contact the new wheels.

  python generate_plane.py --retail <dir with a10.p3d> --dll <PoseidonFormats.dll> --out <dir> --source <planes source>

The source is export_sketchfab_plane.py's (mesh.npz, meta.json, a PNG per material and, where the model has one, its
normal map as <name>_nohq.png: the engine binds X_nohq.paa as X.paa's normal map, EngineWgpu legacy enhancement).
"""

import argparse
import json
import sys
from pathlib import Path

import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parent))
from generate_tank import Reader, VISUAL_MAX, mlod_level  # noqa: E402

PREFIX = "op_planes"
PLANES = {
    "a10": dict(cls="A10", retail="a10", name="A-10", base="Plane", glass=("a10_2", "a10_4")),
}


def paa_name(key, name):
    """A source texture's name in the pack. The canopy's glass materials (the plane's `glass`: the model names its
    materials by GUID) are named so: the renderer's reflections find a vehicle's glass by its texture's name
    (ReflectMaterial.hpp PartFromNames: "glass", "canopy", "sklo" ...)."""
    return f"{name}_canopy_glass" if name in PLANES[key].get("glass", ()) else name
# what the new visual levels keep of the retail ones: the pilot, the weapons' and the flag's proxies, the lights
KEEP = ("l svetlo",)
# each hinge's retail axis selection, and which of the new hinge's two ends the retail axis names first (by |x| for a
# surface across the wing, by height for a fin): the order sets which way a surface turns
AXES = {"lkh klapka": ("osa lk klapky", "outer"), "pkh klapka": ("osa pk klapky", "outer"),
        "ls klapka": ("osa ls klapky", "outer"), "ps klapka": ("osa ps klapky", "outer"),
        "leva vejskovka": ("osa leve vejskovky", "outer"), "prava vejskovka": ("osa prave vejskovky", "inner"),
        "leva smerovka": ("osa leve smerovky", "top"), "prava smerovka": ("osa prave smerovky", "top"),
        "levy kolo": ("osa leveho kola", None), "pravy kolo": ("osa praveho kola", None),
        "predni kolo": ("osa predniho kola", None)}
# the Mavericks' proxies onto the new wing's pylons (owner, 2026-11-02: "the rocket are not properly attached to the
# plane"): the retail ones hang under the retail wing, from a triple launcher's beam whose bottom is at -1.55 m -- under
# the new wing, whose pylons end at -0.86 m (inner, x 1.65) and -0.79 m (outer, x 3.64), they floated in the air below
# it. Each proxy's axis (its triangle's lowest point) to |x|, height: the inner pylon's single missile and the outer's
# middle one with their tops on the pylon (a Maverick's radius 0.15 m), the outer's two side ones beside it, as wide
# apart as the retail launcher's, their tops at the wing's underside (-0.49 m inboard, -0.36 m outboard)
MAVERICKS = {"01": (1.65, -1.005), "02": (1.65, -1.005), "03": (3.635, -0.94), "04": (3.635, -0.94),
             "05": (3.055, -0.65), "06": (3.055, -0.65), "07": (4.215, -0.52), "08": (4.215, -0.52)}
PART_NAMES = {1: "lkh klapka", 2: "lkd klapka", 3: "pkh klapka", 4: "pkd klapka", 5: "ls klapka", 6: "ps klapka",
              7: "leva vejskovka", 8: "prava vejskovka", 9: "leva smerovka", 10: "prava smerovka",
              11: "levy kolo", 12: "pravy kolo", 13: "predni kolo"}


def new_visual(src, key, level, retail_lod):
    arr = np.load(src / "mesh.npz")
    meta = json.loads((src / "meta.json").read_text())
    textures = [f"{PREFIX}\\{paa_name(key, t['name'])}.paa" for t in meta["textures"]]
    pos, nrm, uv = arr[f"pos{level}"].astype(np.float64), arr[f"nrm{level}"].astype(np.float64), arr[f"uv{level}"]
    img, part = arr[f"img{level}"], arr[f"part{level}"]
    # the nose gear's open doors -- the second model's long door hanging ahead of the leg (z < -7.0) and its thin panel
    # behind it (z > -5.85, above the wheel) -- out: they turned with the leg and stuck out of the nose in flight
    # (owner, 2026-11-01: "the front wheel of the a10 is still wrong!!"); the first model's nose has its doors shut
    c = pos.mean(axis=1)
    keep = ~((part == 13) & ((c[:, 2] < -7.0) | ((c[:, 2] > -5.85) & (c[:, 1] > -1.8))))
    pos, nrm, uv, img, part = pos[keep], nrm[keep], uv[keep], img[keep], part[keep]
    index, P, N, U, faces, fmat, sels = {}, [], [], [], [], [], {}
    for t in range(len(pos)):
        ids = []
        for c in range(3):
            k = (int(part[t]),) + tuple(np.round(pos[t, c], 4)) + tuple(np.round(nrm[t, c], 2)) + tuple(np.round(uv[t, c], 4))
            if k not in index:
                index[k] = len(P)
                P.append(pos[t, c])
                N.append(nrm[t, c])
                U.append(uv[t, c])
                name = PART_NAMES.get(int(part[t]))
                if name:
                    sels.setdefault(name, []).append(index[k])
            ids.append(index[k])
        if len(set(ids)) < 3:
            continue
        faces.append(ids)
        fmat.append(int(img[t]))
    r = retail_lod
    keep_pts = set()
    for name, pts in r["sels"].items():
        if name in KEEP or name.lower().startswith("proxy:"):
            keep_pts.update(pts)
    moved = {}
    for name, pts in r["sels"].items():
        n = name.lower()
        if n.startswith("proxy:maverik_proxy.") and n[-2:] in MAVERICKS:
            x, y = MAVERICKS[n[-2:]]
            p = np.asarray([r["pos"][v] for v in pts], dtype=np.float64)
            d = np.array([np.sign(p[:, 0].mean()) * x - p[:, 0].mean(), y - p[:, 1].min(), 0.0])
            moved.update({v: np.asarray(r["pos"][v], dtype=np.float64) + d for v in pts})
    remap = {}
    for v in sorted(keep_pts):
        remap[v] = len(P)
        P.append(moved.get(v, r["pos"][v]))
        N.append(r["nrm"][v])
        U.append(r["uv"][v])
    for name, pts in r["sels"].items():
        if name in KEEP or name.lower().startswith("proxy:"):
            sels.setdefault(name, []).extend(remap[v] for v in pts if v in remap)
    tex_base = len(textures)
    for fi, f in enumerate(r["faces"]):
        if all(v in remap for v in f):
            faces.append([remap[v] for v in f])
            fmat.append(tex_base + int(r["fmat"][fi]))
    return dict(res=r["res"], pos=np.array(P), nrm=np.array(N), uv=np.array(U), vflags=np.zeros(len(P), np.uint32),
                faces=np.array(faces, dtype=np.int64), fmat=np.array(fmat), fflags=np.zeros(len(faces), np.uint32),
                textures=textures + list(r["textures"]), sels={k: sorted(set(v)) for k, v in sels.items()},
                props=r["props"])


def alpha_last(lod):
    """A copied view level's faces, the alpha-textured (.paa) ones after the rest, each group in its order. The retail
    ODOL keeps a few of its instrument panel's faces (a10_panel_l/r.paa: the panel with the dials' holes) ahead of the
    dials behind it (a10_pristroje.pac), the binariser's sections keeping them apart; loaded from an MLOD the engine
    draws the .paa faces in their given order (Shape.cpp CompareSecPoly), so the panel went first, its depth stood
    over the coplanar dials, and the cockpit's upper gauges were holes to the sea (Z-a10-gauges, 2026-11-01)."""
    paa = [i for i, m in enumerate(lod["fmat"]) if 0 <= m < len(lod["textures"]) and
           lod["textures"][m].lower().endswith(".paa")]
    is_paa = set(paa)
    order = [i for i in range(len(lod["faces"])) if i not in is_paa] + paa
    lod["faces"] = np.asarray(lod["faces"])[order]
    lod["fmat"] = np.asarray(lod["fmat"])[order]
    lod["fflags"] = np.asarray(lod["fflags"])[order]


def build(reader, retail, source, key):
    lods, mass = reader.load(retail)
    meta = json.loads((source / "meta.json").read_text())
    visual = [i for i, l in enumerate(lods) if l["res"] < VISUAL_MAX]
    for level, i in enumerate(visual):
        lods[i] = new_visual(source, key, min(level, len(meta["resolutions"]) - 1), lods[i])
    # the hinges: each retail axis onto the new part's
    mem = [l for l in lods if 1e14 < l["res"] < 1.5e15][0]
    for part, (axis, first) in AXES.items():
        ends = meta["hinges"].get(part)
        pts = mem["sels"].get(axis, [])
        if not ends or not pts:
            continue
        ends = [np.array(e) for e in ends]
        if len(ends) == 2 and first:
            if first in ("outer", "inner"):
                ends.sort(key=lambda e: -abs(e[0]) if first == "outer" else abs(e[0]))
            else:
                ends.sort(key=lambda e: -e[1])
        for v, p in zip(pts, ends):
            mem["pos"][v] = p
    # the wheels' memory points (their dust) and the land contact: the new wheels' bottoms
    for name, p in meta["wheel_contacts"].items():
        for lod in lods:
            if 1.5e15 < lod["res"] < 2.5e15:
                for v in lod["sels"].get(name, []):
                    lod["pos"][v] = p
    # the centre of mass 0.8 m ahead of the main wheels (the retail geometry's masses, tilted along the plane): the
    # retail A-10 has its main gear 1.8 m further back than the real one, and with its masses as they were the new
    # plane sat back on its tail and a wing (Z-a10, 2026-11-01)
    mains = [meta["wheel_contacts"][k][2] for k in ("levy kolo", "pravy kolo") if k in meta["wheel_contacts"]]
    centre_z = float(np.mean(mains)) - 0.8 if mains else None
    blobs = []
    for lod in lods:
        geometry = abs(lod["res"] - 1e13) < 1e9
        m = mass if geometry and mass is not None and len(mass) == len(lod["pos"]) else None
        if m is not None and centre_z is not None:
            z = lod["pos"][:, 2]
            zbar = float(np.sum(m * z) / m.sum())
            var = float(np.sum(m * (z - zbar) ** 2) / m.sum())
            w = np.clip(1.0 + ((centre_z - zbar) / var if var > 1e-6 else 0.0) * (z - zbar), 0.05, None)
            m = m * w * (float(mass.sum()) / float(np.sum(m * w)))
            print(f"  mass: centre of mass z {zbar:.2f} -> {float(np.sum(m * z) / m.sum()):.2f} (main wheels {np.mean(mains):.2f})")
        if VISUAL_MAX <= lod["res"] < 1e13:
            alpha_last(lod)
        blobs.append(mlod_level(lod, m))
    import struct
    return b"MLOD" + bytes([1, 1, 0, 0]) + struct.pack("<I", len(blobs)) + b"".join(blobs), lods


def config(keys):
    classes = "".join(f"""	// {PLANES[k]['name']}: the retail model's levels, its visual levels a Sketchfab model's (see the pack's README)
	class {PLANES[k]['cls']}: {PLANES[k]['base']}
	{{
		model = "\\{PREFIX}\\{k}";
		opAerobatic = 1; // rolls, loops: a held roll or pitch key flies the controls directly (AirplaneAuto::KeyboardPilot)
		opTaxiReverse = 1; // on the ground A/D steer and the brake key at a standstill backs (Airplane)
		opGearFrontAngle = -0.55; // the nose leg folds back into the fuselage (folded forward, as the retail one, it stuck out ahead of the nose)
		opGearMainAngle = 0.5; // the main legs fold forward level ...
		opGearMainShift[] = {{0, 0.08, -0.95}}; // ... and slide back (+z is forward) and up into their pods (folded alone, the wheels hung under the pods' fronts)
		opGearHideUp = 1; // once up the gear is gone: its 0.9 m main wheels are deeper than their pods, no fold hides them
	}};
	// the retail model under a class of its own, beside the new one
	class OP_{PLANES[k]['cls']}Stock: {PLANES[k]['cls']}
	{{
		scope = 1;
		model = "{PLANES[k]['retail']}";
		opAerobatic = 0;
		opTaxiReverse = 0;
		opGearFrontAngle = 0.58;
		opGearMainAngle = 0.45;
		opGearMainShift[] = {{0, 0, 0}};
		opGearHideUp = 0;
	}};
""" for k in keys)
    return f"""// Generated by scripts/default-content/generate_plane.py -- do not edit by hand.
class CfgPatches
{{
	class {PREFIX}
	{{
		units[] = {{{", ".join('"' + PLANES[k]['cls'] + '"' for k in keys)}}};
		weapons[] = {{}};
		requiredVersion = 0;
		requiredAddons[] = {{}};
	}};
}};
class CfgVehicles
{{
	class Plane;
{classes}}};
// The A-10's GAU-8 pushes the plane back as it fires (owner, 2026-11-02: "does the board gun of the a10 work? if yes
// should it not slow down the vehicle because of physics?"): about 45 kN while it fires. The game fires it slower than the
// real 65 rounds a second -- a shot (4 rounds) every 0.18 s -- so each shot carries the real gun's push over that
// time, 45 kN x 0.18 s: a burst slows the plane as much as the real one. The engine takes it as an impulse
// (EntityAI::FireMGun); with 2760 N s a shot (the rounds' own momentum) it was 2 km/h over 3 s, hardly felt.
class CfgWeapons
{{
	class MachineGun30;
	class MachineGun30A10: MachineGun30
	{{
		opRecoil = 8100;
	}};
}};
"""


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--retail", required=True)
    ap.add_argument("--dll", required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("--source", required=True)
    a = ap.parse_args()
    out = Path(a.out)
    out.mkdir(parents=True, exist_ok=True)
    reader = Reader(a.dll)
    keys = [k for k in PLANES if (Path(a.source) / k / "meta.json").exists()]
    dxt1, dxt5 = [], []
    for key in keys:
        source = Path(a.source) / key
        data, lods = build(reader, Path(a.retail) / f"{PLANES[key]['retail']}.p3d", source, key)
        (out / f"{key}.p3d").write_bytes(data)
        print(f"  {key}.p3d: {len(lods)} levels, " + ", ".join(f"{l['res']:g}:{len(l['faces'])}" for l in lods))
        for t in json.loads((source / "meta.json").read_text())["textures"]:
            (out / f"{paa_name(key, t['name'])}.png").write_bytes((source / f"{t['name']}.png").read_bytes())
            (dxt5 if t.get("alpha") else dxt1).append(paa_name(key, t["name"]))
            if t.get("normal"):
                (out / f"{t['name']}_nohq.png").write_bytes((source / f"{t['name']}_nohq.png").read_bytes())
                dxt5.append(f"{t['name']}_nohq")
    (out / "planes.textures.json").write_text(json.dumps({"DXT1": dxt1, "DXT5": dxt5}, indent=1))
    (out / "config.cpp").write_text(config(keys))
    print(f"Wrote {len(keys)} plane(s) to {out}")


if __name__ == "__main__":
    main()
