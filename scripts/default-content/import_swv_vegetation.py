"""Import the trees and bushes of SW Vegetation Y Remastered (owner, 2026-11-01: "someone else allowed me
to use his work on trees ... I think we should just use his trees") into the visual pack, with our
per-branch wind added.

The mod ships as full replacement Dta\\Data3D.pbo / Data.pbo / AddOns\\O.pbo (it also re-does houses,
icons and more). Only its vegetation is taken: the single trees, conifers and bushes, whose models are
SP3X MLODs. Each model is

* converted to P3DM (the MLOD the engine reads together with a second UV set), LOD for LOD, faces,
  selections and properties unchanged;
* re-pointed at its textures inside this pack (`<prefix>\\data\\...`, `<prefix>\\o\\tree\\...`) where the mod
  ships its own or a changed copy of a retail one, so nothing outside the stock vegetation changes;
* given BRANCH-WIND in its visual LODs (frame.wgsl branch_sway_at): a #UVSet# 1 with, per face corner,
  a swing phase per bough (the crown cut into sectors around the trunk and bands up it, one phase per
  face so a leaf card moves whole) and a weight that grows from 0 at the trunk to the crown's edge.

The forest blocks (les*) and the binarised (ODOL) clutter stay stock: their textures cannot be
re-pointed without rewriting ODOL, and the stock blocks keep OFP's dark forest floor (owner, same day:
"make sure that a forest floor is as dark as it is with ofp forest"). Our generated hedges (krovi*) stay.

The redirect entries go into the hedges' models.json, on by default since the owner accepted them
(2026-11-01: "looks good, make those trees default"; OP_HEDGES=0 turns all pack redirects off). Source: D:\\OpenPoseidonAssets\\@SW_Vegetation_Y_Remastered, used with its author's permission
given to the owner (2026-11-01); the mod's own and changed files only, never a retail one.
"""

import argparse
import json
import math
import re
import shutil
import struct
import subprocess
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import mlod  # noqa: E402

BS = "\\"
# vegetation the mod changes, by stock name; SP3X MLODs only (checked per file)
VEGETATION = re.compile(r"^(af)?str[ _]|^pahejl |^jablon|^hrusen|^ker (buxus|deravej|listnac|pichlavej|rakosi|s bobulema)")
# the forest blocks (owner, 2026-11-01: "we keep the new forest"); binarised ODOL, see retarget_odol
FOREST = re.compile(r"^les[ _]")
VISUAL_LIMIT = 1000.0  # LOD resolutions below this are visual LODs (the rest are geometry, shadow, view...)
# Leaf textures (those with an alpha cutout) graded toward the stock trees (owner, 2026-11-01: "those
# leaves need to be darker and more contrasty, similar to the original OFP trees"): value contrast
# around each texture's mean, then a gain. Bark and other opaque textures are copied unchanged.
LEAF_CONTRAST = 1.4
LEAF_GAIN = 0.8


def pbo_list(tools, pbo):
    out = subprocess.run([tools, "pbo", "list", str(pbo)], capture_output=True, text=True, errors="replace").stdout
    files = {}
    for line in out.splitlines():
        m = re.match(r"^(.*?)\s{2,}([\d.]+ [KMG]?B)\s", line)
        if m:
            files[m.group(1).strip().lower()] = m.group(2)
    return files


def extract(tools, pbo, dest):
    if not dest.exists():
        subprocess.run([tools, "pbo", "extract", str(pbo), str(dest)], check=True, capture_output=True)
    return dest


def find(root, rel):
    """A file under root by case-insensitive relative path."""
    p = root / rel
    if p.exists():
        return p
    want = rel.replace(BS, "/").lower()
    for q in root.rglob("*"):
        if q.relative_to(root).as_posix().lower() == want:
            return q
    return None


def read_sp3x(data):
    """SP3X MLOD -> [mlod.Lod]; None when the file is not an all-SP3X MLOD."""
    if data[:4] != b"MLOD":
        return None
    (count,) = struct.unpack_from("<I", data, 8)
    at, lods = 12, []
    for _ in range(count):
        if data[at:at + 4] != b"SP3X":
            return None
        _size, _ver, np_, nn, nf, flags = struct.unpack_from("<iiiiii", data, at + 4)
        at += 28
        lod = mlod.Lod()
        lod.header = struct.pack("<iiiiii", 28, 256, np_, nn, nf, flags)
        lod.point_count = np_
        lod.points = data[at:at + np_ * 16]
        at += np_ * 16
        lod.normals = data[at:at + nn * 12]
        at += nn * 12
        for _ in range(nf):
            texture = data[at:at + 32].split(b"\0")[0].decode("latin-1")
            (n,) = struct.unpack_from("<i", data, at + 32)
            corners = [struct.unpack_from("<iiff", data, at + 36 + 16 * k) for k in range(4)]
            (fflags,) = struct.unpack_from("<I", data, at + 100)
            lod.faces.append(dict(n=n, corners=corners, flags=fflags, texture=texture, material=""))
            at += 104
        assert data[at:at + 4] == b"TAGG"
        at += 4
        while True:
            name = data[at:at + 64].split(b"\0")[0].decode("latin-1")
            (length,) = struct.unpack_from("<i", data, at + 64)
            payload = data[at + 68:at + 68 + length]
            at += 68 + length
            if name == "#EndOfFile#":
                break
            lod.taggs.append((name, payload))
        (lod.resolution,) = struct.unpack_from("<f", data, at)
        at += 4
        lods.append(lod)
    return lods


def retarget_odol(data, retarget):
    """Re-point an ODOL's texture names. ODOL v7 keeps each LOD's textures as a count and NUL-terminated
    names, read in order with no offsets into what follows, so a name may grow. Every NUL-preceded
    `data\\` / `o\\` texture name is offered to `retarget` (old -> new or None)."""
    out, at, changed = bytearray(), 0, 0
    for m in re.finditer(rb"(?<=\x00)((?:data|o)\\[^\x00]{1,120}?\.pa[ac])\x00", data, re.I):
        new = retarget(m.group(1).decode("latin-1").lower())
        if new is None:
            continue
        out += data[at:m.start(1)] + new.encode("latin-1")
        at = m.end(1)
        changed += 1
    out += data[at:]
    return bytes(out), changed


def wind(lod):
    """Per face corner (phase, weight) for BRANCH-WIND: phase per bough sector, weight trunk -> crown edge."""
    pos = lod.positions()
    if not pos:
        return []
    ys = sorted(p[1] for p in pos)
    y0, y1 = ys[0], ys[-1]
    h = max(y1 - y0, 1e-3)
    low = [p for p in pos if p[1] < y0 + 0.15 * h] or pos
    ax = sorted(p[0] for p in low)[len(low) // 2]
    az = sorted(p[2] for p in low)[len(low) // 2]
    radii = sorted(math.hypot(p[0] - ax, p[2] - az) for p in pos)
    rmax = max(radii[int(len(radii) * 0.95)], 0.5)
    rtrunk = max(radii[int(len(radii) * 0.05)], 0.05)
    out = []
    for f in lod.faces:
        idx = [c[0] for c in f["corners"][:f["n"]]]
        cx = sum(pos[i][0] for i in idx) / len(idx) - ax
        cy = (sum(pos[i][1] for i in idx) / len(idx) - y0) / h
        cz = sum(pos[i][2] for i in idx) / len(idx) - az
        sector = int((math.atan2(cz, cx) + math.pi) / (2 * math.pi) * 7) % 7
        band = min(int(cy * 3), 2)
        phase = (math.sin(sector * 12.9898 + band * 78.233) * 43758.5453) % 1.0
        corners = []
        for i in idx:
            r = math.hypot(pos[i][0] - ax, pos[i][2] - az)
            t = min(max((r - rtrunk * 1.5) / max(rmax - rtrunk * 1.5, 1e-3), 0.0), 1.0)
            t = t * t * (3 - 2 * t)
            hy = (pos[i][1] - y0) / h
            corners.append((phase, 1.5 * t * (0.6 + 0.4 * hy)))
        out.append(corners)
    return out


def uvset_taggs(lod, per_face_wind):
    """#UVSet# 0 (the face UVs as stored) and 1 (BRANCH-WIND: u = phase, v = -3 - weight)."""
    taggs = []
    for set_id in (0, 1):
        pay = [struct.pack("<i", set_id)]
        for fi, f in enumerate(lod.faces):
            for c in range(f["n"]):
                if set_id == 0:
                    pay.append(struct.pack("<ff", f["corners"][c][2], f["corners"][c][3]))
                else:
                    phase, w = per_face_wind[fi][c]
                    pay.append(struct.pack("<ff", phase, -3.0 - min(max(w, 0.0), 2.0)))
        taggs.append(("#UVSet#", b"".join(pay)))
    return taggs


def grade_leaves(tools, src, dst, scratch):
    """Write a darker, higher-contrast copy of a cutout (leaf) texture to dst; False for an opaque one."""
    import numpy as np
    from PIL import Image

    scratch.mkdir(parents=True, exist_ok=True)
    png = scratch / (dst.stem + ".png")
    subprocess.run([tools, "image", "convert", str(src), str(png)], check=True, capture_output=True)
    a = np.asarray(Image.open(png).convert("RGBA")).astype(np.float32)
    cover = a[..., 3] > 127
    if cover.all() or not cover.any():
        return False
    rgb = a[..., :3]
    lum = rgb @ np.array([0.2126, 0.7152, 0.0722], np.float32)
    mean = float(lum[cover].mean())
    scale = np.maximum(mean + (lum - mean) * LEAF_CONTRAST, 0.0) / np.maximum(lum, 1.0)
    a[..., :3] = np.clip(rgb * scale[..., None] * LEAF_GAIN, 0, 255)
    Image.fromarray(a.astype(np.uint8)).save(png)
    out = scratch / (dst.stem + ".paa")
    subprocess.run([tools, "image", "convert", str(png), str(out), "--format", "DXT5"], check=True, capture_output=True)
    shutil.copyfile(out, dst)  # PAA content; a .pac name is kept, the loader reads the header
    return True


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--swv", type=Path, required=True, help="the mod folder (holding Dta\\ and AddOns\\)")
    ap.add_argument("--retail", type=Path, required=True, help="the game folder (for the retail PBOs to compare)")
    ap.add_argument("--tools", required=True, help="PoseidonTools.exe")
    ap.add_argument("--work", type=Path, required=True, help="scratch dir for the extracted PBOs")
    ap.add_argument("--out", type=Path, required=True, help="the op_swv PBO source dir to fill")
    ap.add_argument("--manifest", type=Path, required=True, help="the hedges' models.json to append to")
    ap.add_argument("--prefix", default="op_swv")
    args = ap.parse_args()
    root = args.swv
    if (root / root.name).is_dir():
        root = root / root.name  # the archive's own folder level
    mod = {"data3d": root / "Dta" / "Data3D.pbo", "data": root / "Dta" / "Data.pbo", "o": root / "AddOns" / "O.pbo"}
    ret = {"data": args.retail / "DTA" / "Data.pbo", "o": args.retail / "AddOns" / "O.pbo"}
    mod_list = {k: pbo_list(args.tools, p) for k, p in mod.items()}
    ret_list = {k: pbo_list(args.tools, p) for k, p in ret.items()}
    ret_data3d = pbo_list(args.tools, args.retail / "DTA" / "Data3D.pbo")
    ex = {k: extract(args.tools, p, args.work / k) for k, p in mod.items()}
    if args.out.exists():
        shutil.rmtree(args.out)
    args.out.mkdir(parents=True)
    manifest = json.loads(args.manifest.read_text()) if args.manifest.exists() else {"api": 1, "models": []}
    manifest["models"] = [m for m in manifest["models"] if not m["model"].lower().startswith(args.prefix + BS)]
    # models the pack already replaces (our generated hedges cover four of the mod's ker* bushes) keep theirs
    taken = {m["source"].lower() for m in manifest["models"]}
    textures, imported = {}, 0
    tree_textures = set()  # graded darker; the forest blocks' own textures keep the mod's look (owner liked it)
    def retarget(t):
        area, _, rel = t.partition(BS)
        own = mod_list[area].get(rel) if area in mod_list else None
        if own and own != ret_list[area].get(rel):
            textures[t] = (area, rel)
            return args.prefix + BS + t
        return None

    for name in sorted(mod_list["data3d"]):
        if not name.endswith(".p3d"):
            continue
        if FOREST.search(name) and not (name in ret_data3d and ret_data3d[name] == mod_list["data3d"][name]):
            # the mod's forest blocks: binarised, textures re-pointed in place, no branch wind (whole
            # blocks of many trees; they still sway with the stock vegetation wind)
            src = find(ex["data3d"], name)
            data = src.read_bytes() if src else b""
            if data[:4] != b"ODOL":
                print(f"skip {name}: not ODOL")
                continue
            data, _ = retarget_odol(data, retarget)
            (args.out / name).write_bytes(data)
            manifest["models"].append({"source": f"data3d{BS}{name}", "model": f"{args.prefix}{BS}{name}"})
            imported += 1
            continue
        if not VEGETATION.search(name):
            continue
        if name in ret_data3d and ret_data3d[name] == mod_list["data3d"][name]:
            continue  # unchanged from retail
        if f"data3d{BS}{name}" in taken:
            continue
        src = find(ex["data3d"], name)
        lods = read_sp3x(src.read_bytes()) if src else None
        if lods is None:
            print(f"skip {name}: not an SP3X MLOD")
            continue
        for lod in lods:
            for f in lod.faces:
                t = f["texture"].lower()
                new = retarget(t) if t else None
                if new:
                    f["texture"] = new
                    tree_textures.add(t)
            # autocenter=0 on the geometry LOD: the model is authored with its origin at the stock place, and
            # a re-centred MLOD is lowered onto the ground by the placement (half the tree underground)
            if 0.9e13 < lod.resolution < 1.1e13 and not any(
                    n == "#Property#" and p[:10].lower() == b"autocenter" for n, p in lod.taggs):
                lod.taggs.append(("#Property#", b"autocenter".ljust(64, b"\0") + b"0".ljust(64, b"\0")))
            # the two finest visual LODs cast no shadow (the cascades draw LOD 2): measured 2026-11-01, the
            # imported trees put 4.7M triangles into the far cascade (+1.4 ms) where stock drew none
            if lod is lods[0] or lod is lods[1]:
                if not any(n == "#Property#" and p[:12].lower() == b"lodnoshadow" + bytes(1) for n, p in lod.taggs):
                    lod.taggs.append(("#Property#", b"lodnoshadow".ljust(64, bytes(1)) + b"1".ljust(64, bytes(1))))
            if lod.resolution < VISUAL_LIMIT:
                lod.taggs = [tg for tg in lod.taggs if tg[0] != "#UVSet#"] + uvset_taggs(lod, wind(lod))
        (args.out / name).write_bytes(mlod.write(b"MLOD\x01\x01\x00\x00", lods))
        manifest["models"].append({"source": f"data3d{BS}{name}", "model": f"{args.prefix}{BS}{name}"})
        imported += 1
    for t, (area, rel) in sorted(textures.items()):
        src = find(ex[area], rel)
        if not src:
            print(f"missing texture {t}")
            continue
        dst = args.out / area / Path(rel.replace(BS, "/"))
        dst.parent.mkdir(parents=True, exist_ok=True)
        if t not in tree_textures or not grade_leaves(args.tools, src, dst, args.work / "grade"):
            shutil.copyfile(src, dst)
    args.manifest.write_text(json.dumps(manifest, indent=2) + "\n", encoding="ascii")
    print(f"imported {imported} SW Vegetation models with {len(textures)} textures into {args.out}")


if __name__ == "__main__":
    main()
