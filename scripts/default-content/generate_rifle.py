"""The rifles pack (@OP_Rifles): a Sketchfab rifle's source data (export_sketchfab_rifle.py) -> its model and config.

Build-time only. Reads content/default-packs/rifles/source/<rifle>/ (mesh.npz, meta.json, the textures) and writes, into
--out: <rifle>.p3d, its textures as PNG for PAA encoding (rifles.textures.json) and config.cpp, which puts the model on
the retail weapon class it replaces and aims it through its own sights (owner, 2026-10-31: "can we replace the standard
riffle in ofp with a better one ... maybe right mouse click will use the real guns 3d iron sight").

The model keeps the retail model's frame (the soldier's weapon proxy holds it there: no centring) and its levels: the
first-person view (1100) with every triangle, four distance levels, and the memory LOD -- the retail points ("usti
hlavne", "konec hlavne", "nabojnicestart", "nabojniceend") and "eye" behind the rear sight, from which the engine's 3D
sights aim (optics3D). The muzzle flash ("zasleh") is the retail one's: crossed planes with its textures.

Credits (CC-BY 4.0, http://creativecommons.org/licenses/by/4.0/): "M16 gun"
(https://sketchfab.com/3d-models/m16-gun-b0b838d9d187481f96bd9b60869220e3) by hwa021216; "Ak 47 (FREE MODEL)"
(https://sketchfab.com/3d-models/ak-47-free-model-5fb2facca2a146beb1d1c9fa35b6a8ae) by javadbayat.
"""

import argparse
import json
import sys
from pathlib import Path

import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parent))
import generate_battleship as gb  # noqa: E402  (the MLOD writer)

PREFIX = "op_rifles"
RIFLES = {
    # the retail class it replaces; its first-person zoom (a 3D sight sees no farther than the eye)
    "m16a2": dict(weapon="M16", name="M16A2", zoom=0.42, author="hwa021216"),
    # (owner, 2026-10-31: "auch will ich gerne versuchen einen ofp ak47 ersetzen")
    "ak47": dict(weapon="AK47", name="AK-47", zoom=0.42, author="javadbayat",
                 # and the retail rifles the default soldiers carry, with the same model and sights (owner, 2026-11-02:
                 # "iron sightes for the ak47 is still not working in default, still have the 2d one if pressing v"):
                 # the East soldiers' AK-74 and the resistance's AK-47CZ (vz. 58), each over its retail base class,
                 # keeping its own ammunition and handling. (The AKS-74U and the grenade-launcher AKs keep theirs.)
                 also=(("AK74", "Riffle"), ("AK47CZ", "AK47"))),
}
# (resolution, source level): the first-person view keeps every triangle, the distance levels the exporter's reductions
LEVELS = ((0.35, 1), (0.7, 2), (1.5, 3), (3.0, 4), (gb.RES_VIEW_PILOT, 0))
# The engine holds an MLOD weapon turned half round against the retail ODOL one (Man::HeldWeaponTransform, REM_REVERSED):
# written in the retail frame, the M16A2 came out butt first. Every point, normal and memory point is turned back here.
TURN = np.array([-1.0, 1.0, -1.0])
FLASH_SIDE = "data\\zasleh_side.01.paa"  # the retail M16's muzzle flash (data3d\m16_proxy.p3d)
FLASH_FRONT = "data\\zasleh_front.01.paa"


def visual(arr, level, textures, muzzle):
    lod = gb.Lod()
    pts, nrm = {}, {}

    def point(p):
        key = tuple(np.round(p, 5))
        if key not in pts:
            pts[key] = lod.point(np.asarray(p, dtype=np.float64))
        return pts[key]

    def normal(n):
        key = tuple(np.round(n, 3))
        if key not in nrm:
            nrm[key] = lod.normal(np.asarray(n, dtype=np.float64))
        return nrm[key]

    pos, nor = arr[f"pos{level}"].astype(np.float64) * TURN, arr[f"nrm{level}"].astype(np.float64) * TURN
    uv, img = arr[f"uv{level}"], arr[f"img{level}"]
    for i in range(len(pos)):
        a = pos[i].astype(np.float64)
        if np.linalg.norm(np.cross(a[1] - a[0], a[2] - a[0])) < 1e-10:
            continue
        ids = [point(p) for p in a]
        if len(set(ids)) < 3:
            continue
        uvs = [(float(u), 1.0 - float(v)) for u, v in uv[i]]  # (Blender's v runs up; the engine's down)
        lod.faces.append((ids, [normal(n) for n in nor[i]], uvs, textures[int(img[i])]))
    flash(lod, muzzle)
    return lod


def flash(lod, muzzle):
    """The muzzle flash: two crossed planes ahead of the muzzle (the side texture) and one across it (the front),
    the selection "zasleh" that the engine shows as the rifle fires."""
    m = np.asarray(muzzle, dtype=np.float64)
    length, half = 0.30, 0.07  # ahead of the muzzle: +x (the model turned half round)
    quads = [
        ([m + (0, -half, 0), m + (length, -half, 0), m + (length, half, 0), m + (0, half, 0)], FLASH_SIDE),
        ([m + (0, 0, -half), m + (length, 0, -half), m + (length, 0, half), m + (0, 0, half)], FLASH_SIDE),
        ([m + (0.02, -half, -half), m + (0.02, half, -half), m + (0.02, half, half), m + (0.02, -half, half)], FLASH_FRONT),
    ]
    k = lod.normal((1.0, 0.0, 0.0))
    for corners, texture in quads:
        ids = [lod.point(c) for c in corners]
        uvq = [(0, 0), (1, 0), (1, 1), (0, 1)]
        faces = []
        for tri in ((0, 1, 2), (0, 2, 3), (0, 2, 1), (0, 3, 2)):  # both sides
            lod.faces.append(([ids[t] for t in tri], [k, k, k], [uvq[t] for t in tri], texture))
            faces.append(len(lod.faces) - 1)
        lod.select(("zasleh",), ids, faces)


def memory(meta):
    lod = gb.Lod()
    for name, p in meta["memory"].items():
        lod.select((name,), [lod.point(np.asarray(p, dtype=np.float64) * TURN)], [])
    return lod


def build(src, key):
    meta = json.loads((src / "meta.json").read_text())
    arr = np.load(src / "mesh.npz")
    textures = [f"{PREFIX}\\{t['name']}.paa" for t in meta["textures"]]
    muzzle = np.asarray(meta["memory"]["usti hlavne"]) * TURN
    # Not centred by the loader either (autocenter 0, read from the first level): centred on its bounding box the
    # rifle was held 21 cm back from the retail M16's place, the hands on the magazine and the front sight and the stock
    # behind the shoulder (owner, 2026-10-31: "the riffle is too much gripped from the the front").
    lods = [(visual(arr, level, textures, muzzle), res, {"properties": [("autocenter", "0")]} if n == 0 else {})
            for n, (res, level) in enumerate(LEVELS)]
    lods.append((memory(meta), gb.RES_MEMORY, {}))
    origin = np.zeros(3)  # the retail frame, as the weapon proxy holds it: never centred
    blobs = [gb.lod_bytes(lod, res, origin, **kw) for lod, res, kw in lods]
    data = b"MLOD" + bytes([1, 1, 0, 0]) + gb.struct.pack("<I", len(blobs)) + b"".join(blobs)
    return data, meta, [len(lod.faces) for lod, _, _ in lods]


def config(keys):
    classes = []
    for key in keys:
        r = RIFLES[key]
        for cls, base in r.get("also", ()):
            classes.append(f"""	// the retail {cls}: the {r['name']}'s model and iron sights
	class {cls}: {base}
	{{
		model = "\\{PREFIX}\\{key}";
		modelOptics = "";
		optics = 1;
		optics3D = 1;
		opticsZoomMin = {r['zoom']};
		opticsZoomMax = {r['zoom']};
		opticsZoomInit = {r['zoom']};
	}};
""")
        classes.insert(len(classes) - len(r.get("also", ())), f"""	// {r['name']}: a Sketchfab model (CC-BY 4.0, by {r['author']}; see the pack's README) in the retail {r['weapon']}'s
	// place and frame, aimed through its own iron sights (generate_rifle.py)
	class {r['weapon']}: Riffle
	{{
		model = "\\{PREFIX}\\{key}";
		modelOptics = "";
		optics = 1;
		optics3D = 1;
		opticsZoomMin = {r['zoom']};
		opticsZoomMax = {r['zoom']};
		opticsZoomInit = {r['zoom']};
	}};
""")
    return f"""// Generated by scripts/default-content/generate_rifle.py -- do not edit by hand.
class CfgPatches
{{
	class {PREFIX}
	{{
		units[] = {{}};
		weapons[] = {{{", ".join('"' + w + '"' for k in keys for w in [RIFLES[k]['weapon']] + [c for c, _ in RIFLES[k].get("also", ())])}}};
		requiredVersion = 0;
		requiredAddons[] = {{}};
	}};
}};
class CfgWeapons
{{
	class Riffle;
{"".join(classes)}}};
"""


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--source", required=True, help="content/default-packs/rifles/source")
    ap.add_argument("--out", required=True)
    a = ap.parse_args()
    src, out = Path(a.source), Path(a.out)
    out.mkdir(parents=True, exist_ok=True)
    keys = [k for k in RIFLES if (src / k / "meta.json").exists()]
    pngs, normals = [], []
    for key in keys:
        data, meta, counts = build(src / key, key)
        (out / f"{key}.p3d").write_bytes(data)
        for t in meta["textures"]:
            (out / f"{t['name']}.png").write_bytes((src / key / f"{t['name']}.png").read_bytes())
            pngs.append(t["name"])
            if t.get("normal"):
                # its normal map (import_normal_maps.py), bound by name: X_nohq.paa is X.paa's
                (out / f"{t['name']}_nohq.png").write_bytes((src / key / f"{t['name']}_nohq.png").read_bytes())
                normals.append(f"{t['name']}_nohq")
        print(f"  {key}.p3d: levels {counts} faces")
    (out / "rifles.textures.json").write_text(json.dumps({"DXT1": pngs, "DXT5": normals}, indent=1))
    (out / "config.cpp").write_text(config(keys))
    print(f"Wrote {len(keys)} rifle(s) to {out}")


if __name__ == "__main__":
    main()
