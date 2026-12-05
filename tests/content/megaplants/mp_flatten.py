"""Compose exported Megaplants (ue_export_megaplants.py) into one mesh per plant, with LODs, as npz for ue2op.py.

A finished Megaplants tree is 1-27 M triangles once its Nanite Assembly is expanded (every leaf is real geometry of
~90-500 triangles). This script decimates each PART mesh once per LOD ratio (VTK DecimatePro through pyvista: it only
deletes vertices, so the survivors keep their exact UV and normal; leaves stay separate pieces and keep their outline
longest), then places the decimated parts at the assembly nodes. Bark and foliage are decimated as separate meshes.

    py -3 mp_flatten.py <ue-export> <npz-out> --plant Tree_European_Beech_01_A=MP_Beech_A:2500000,600000,150000,40000
                        [--plant ...] [--eq MP_Beech_A_eq=Tree_European_Beech_01_A:150000]

--plant SRC=NAME:T0,T1,...  triangle targets for LOD0, LOD1, ... -> NAME.npz, NAME_LOD1.npz, ...
--eq NAME=SRC:T             a one-level variant at T triangles (equal-cost look check against Grove)
Also writes <ue-export>/meshes.json entries for the output names (ue_objekte.py reads display/path/size from it) and
<npz-out>/flatten.json (triangle counts per level). Fab content: outputs stay under D:\\OpenPoseidonAssets\\fab\\.
"""
import argparse
import json
import re
import sys
from pathlib import Path

import numpy as np

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent / "tunnel" / "src"))
import fbx_lesen  # noqa: E402

_parts = {}
_dec = {}
MATS = set()
BIG_ISLAND_M = 1.0    # pieces longer than this (stems, culms, limbs) are always kept and never scaled
TWO_SIDED = True     # --one-sided turns it off
SCALE_ISLAND_M = 0.3  # only pieces shorter than this (leaves, spikelets) grow to keep the crown's cover


def slot_name(s):
    """FBX import suffixes a material used twice in one mesh ('MI_X_1'); map it back to the exported material."""
    s = str(s)
    base = re.sub(r"_\d+$", "", s)
    return base if s not in MATS and base in MATS else s


def load_part(exp, name):
    if name not in _parts:
        _parts[name] = fbx_lesen.szene_npz(str(exp / "parts" / (name + ".fbx")))  # npz space = UE space / 100 (m)
    return _parts[name]


def decimate(d, ratio):
    """Part npz dict -> decimated copy (per material slot); ratio = kept triangle share (1 = unchanged)."""
    if ratio >= 0.999:
        return d
    import pyvista as pv
    out = {k: [] for k in ("pos", "nrm", "uv", "va", "tri", "slot")}
    base = 0
    for s in np.unique(d["slot"]):
        tri = d["tri"][d["slot"] == s]
        used, inv = np.unique(tri, return_inverse=True)
        t = inv.reshape(-1, 3)
        pos = d["pos"][used].astype(np.float64)
        poly = pv.PolyData(pos, np.hstack([np.full((len(t), 1), 3), t]).astype(np.int64).ravel())
        poly.point_data["src"] = np.arange(len(used), dtype=np.int64)
        r = max(ratio, min(1.0, 12.0 / len(t)))
        if len(t) > 64 and r < 0.999:
            dec = poly.decimate_pro(1.0 - r, preserve_topology=False, boundary_vertex_deletion=True,
                                    splitting=False, feature_angle=45.0)
        else:
            dec = poly
        if dec.n_cells == 0:
            continue
        src = used[np.asarray(dec.point_data["src"], np.int64)]
        faces = dec.faces.reshape(-1, 4)[:, 1:]
        g = {k: d[k][src] for k in ("pos", "nrm", "uv", "va")}
        want = max(12, int(r * len(t)))
        if len(faces) > 1.15 * want:  # DecimatePro's floor (every leaf keeps ~19 triangles): second stage
            if "foliage" in str(d["slots"][s]).lower():
                g, faces = thin_islands(g, faces, want / len(faces))
            else:
                g, faces = quadric(g, faces, want / len(faces))
        if len(faces) == 0:
            continue
        for k in ("pos", "nrm", "uv", "va"):
            out[k].append(g[k])
        out["tri"].append(faces + base)
        out["slot"].append(np.full(len(faces), s, d["slot"].dtype))
        base += len(g["pos"])
    if not out["tri"]:
        return {"pos": d["pos"][:0], "nrm": d["nrm"][:0], "uv": d["uv"][:0], "va": d["va"][:0],
                "tri": d["tri"][:0], "slot": d["slot"][:0], "slots": d["slots"]}
    return {**{k: np.concatenate(v) for k, v in out.items()}, "slots": d["slots"]}


def islands(pos, faces):
    """Connected pieces (welded at 0.2 mm) -> label per triangle."""
    from scipy.sparse import coo_matrix
    from scipy.sparse.csgraph import connected_components
    _, w = np.unique(np.round(pos / 0.0002).astype(np.int64), axis=0, return_inverse=True)
    w = w.reshape(-1)
    t = w[faces]
    n = int(w.max()) + 1
    r, c = np.r_[t[:, 0], t[:, 1]], np.r_[t[:, 1], t[:, 2]]
    _, lab = connected_components(coo_matrix((np.ones(len(r)), (r, c)), shape=(n, n)), directed=False)
    return lab[t[:, 0]]


def thin_islands(g, faces, share, max_scale=2.5):
    """Keep about `share` of the leaves (whole pieces, deterministic), each scaled about its centre by share^-0.5
    (capped) so the crown keeps most of its cover: the far-level trick of Grove's leaf thinning."""
    lab = islands(g["pos"], faces)
    n_isl = int(lab.max()) + 1
    # island extent: stems and culms (reed: same Foliage material) are never thinned or scaled, only small pieces
    tp = g["pos"][faces].astype(np.float64)
    lo = np.full((n_isl, 3), np.inf)
    hi = np.full((n_isl, 3), -np.inf)
    np.minimum.at(lo, lab, tp.min(1))
    np.maximum.at(hi, lab, tp.max(1))
    ext = (hi - lo).max(1)
    tri_n = np.bincount(lab, minlength=n_isl)
    big = ext > BIG_ISLAND_M
    want = share * len(faces)
    small_tris = tri_n[~big].sum()
    s_small = 1.0 if small_tris == 0 else float(np.clip((want - tri_n[big].sum()) / small_tris, 0.0, 1.0))
    ids = np.arange(n_isl)
    h = (ids.astype(np.uint64) * np.uint64(2654435761)) % np.uint64(4294967296)
    keep = ids[big | ((h.astype(np.float64) / 4294967296.0 < s_small) & (tri_n > 0))]
    if len(keep) == 0:
        keep = ids[tri_n > 0][:1]
    share = max(s_small, 1e-6)
    scale_ok = ext < SCALE_ISLAND_M
    kf = np.isin(lab, keep)
    faces = faces[kf]
    used, inv = np.unique(faces, return_inverse=True)
    faces = inv.reshape(-1, 3)
    pos = g["pos"][used].astype(np.float64)
    vlab = np.empty(len(used), np.int64)
    vlab[faces.ravel()] = lab[kf].repeat(3)
    k = min(max_scale, share ** -0.5)
    cen = np.zeros((int(lab.max()) + 1, 3))
    cnt = np.bincount(vlab, minlength=len(cen)).astype(np.float64)
    for a in range(3):
        cen[:, a] = np.bincount(vlab, weights=pos[:, a], minlength=len(cen))
    cen /= np.maximum(cnt, 1)[:, None]
    kv = np.where(scale_ok[vlab], k, 1.0)[:, None]
    pos = cen[vlab] + (pos - cen[vlab]) * kv
    return {"pos": pos.astype(g["pos"].dtype), "nrm": g["nrm"][used], "uv": g["uv"][used], "va": g["va"][used]}, faces


def quadric(g, faces, share):
    """Bark: VTK quadric decimation (moves vertices), UV and normals carried as attributes."""
    import pyvista as pv
    poly = pv.PolyData(g["pos"].astype(np.float64),
                       np.hstack([np.full((len(faces), 1), 3), faces]).astype(np.int64).ravel())
    poly.active_texture_coordinates = g["uv"].astype(np.float64)
    poly.point_data["Normals"] = g["nrm"].astype(np.float64)
    poly.point_data.active_normals_name = "Normals"
    dec = poly.decimate(1.0 - share, volume_preservation=True, attribute_error=True, normals=True, tcoords=True)
    if dec.n_cells == 0:
        return g, faces
    nrm = np.asarray(dec.point_data["Normals"], np.float64)
    nrm /= np.linalg.norm(nrm, axis=1, keepdims=True) + 1e-12
    uv = np.asarray(dec.active_texture_coordinates)
    return {"pos": np.asarray(dec.points, g["pos"].dtype), "nrm": nrm.astype(g["nrm"].dtype),
            "uv": uv.astype(g["uv"].dtype), "va": np.ones(dec.n_points, g["va"].dtype)}, \
        dec.faces.reshape(-1, 4)[:, 1:]


def two_sided(g):
    """Megaplants leaves are single sheets (~90 % of a leaf's triangles face one way) and the foliage materials are
    not two-sided: UE's Nanite foliage path hides that, a plain opaque draw culls half the crown. Foliage triangles get
    a reversed copy with its own vertices and negated normals."""
    fol = np.array(["foliage" in str(x).lower() for x in g["slots"]])
    f = fol[np.clip(g["slot"], 0, len(fol) - 1)] if len(g["tri"]) else np.zeros(0, bool)
    if not f.any():
        return g
    tri = g["tri"][f]
    used, inv = np.unique(tri, return_inverse=True)
    base = len(g["pos"])
    back = inv.reshape(-1, 3)[:, ::-1] + base
    return {"pos": np.concatenate([g["pos"], g["pos"][used]]),
            "nrm": np.concatenate([g["nrm"], -g["nrm"][used]]),
            "uv": np.concatenate([g["uv"], g["uv"][used]]), "va": np.concatenate([g["va"], g["va"][used]]),
            "tri": np.concatenate([g["tri"], back]), "slot": np.concatenate([g["slot"], g["slot"][f]]),
            "slots": g["slots"]}


def dec_part(exp, name, ratio):
    key = (name, round(ratio, 5))
    if key not in _dec:
        g = decimate(load_part(exp, name), ratio)
        _dec[key] = two_sided(g) if TWO_SIDED else g
    return _dec[key]


def quat_mat(q):
    x, y, z, w = q
    return np.array([[1 - 2 * (y * y + z * z), 2 * (x * y - z * w), 2 * (x * z + y * w)],
                     [2 * (x * y + z * w), 1 - 2 * (x * x + z * z), 2 * (y * z - x * w)],
                     [2 * (x * z - y * w), 2 * (y * z + x * w), 1 - 2 * (x * x + y * y)]])


def tris_total(asm, exp, name):
    a = asm[name]
    own = len(load_part(exp, name)["tri"])
    return own + sum(tris_total(asm, exp, a["parts"][n["part"]]) for n in a["nodes"])


def compose(asm, exp, name, ratio, M=np.eye(3), t=np.zeros(3), acc=None, slots=None):
    """Append the plant's geometry (decimated at ratio) transformed by (M, t) to acc."""
    acc = [] if acc is None else acc
    slots = [] if slots is None else slots
    g = dec_part(exp, name, ratio)
    smap = []
    for s in g["slots"]:
        s = slot_name(s)
        if s not in slots:
            slots.append(s)
        smap.append(slots.index(s))
    nrm = g["nrm"].astype(np.float64) @ np.linalg.inv(M)  # (M^-T n) as rows
    nrm /= np.linalg.norm(nrm, axis=1, keepdims=True) + 1e-12
    acc.append(dict(pos=g["pos"] @ M.T + t, nrm=nrm, uv=g["uv"], va=g["va"], tri=g["tri"],
                    slot=np.asarray(smap, np.int64)[np.clip(g["slot"], 0, len(smap) - 1)]))
    for nd in asm[name]["nodes"]:
        if nd["space"] != "Local":
            print(f"  {name}: node space {nd['space']} not handled, skipped", flush=True)
            continue
        R = quat_mat(nd["q"]) * np.asarray(nd["s"])[None, :]
        compose(asm, exp, asm[name]["parts"][nd["part"]], ratio, M @ R, M @ (np.asarray(nd["t"]) / 100.0) + t, acc,
                slots)
    return acc, slots


def pack(acc, slots):
    P, N, U, A, T, S = [], [], [], [], [], []
    base = 0
    for g in acc:
        P.append(g["pos"])
        N.append(g["nrm"])
        U.append(g["uv"])
        A.append(g["va"])
        T.append(g["tri"] + base)
        S.append(g["slot"])
        base += len(g["pos"])
    return dict(pos=np.concatenate(P).astype(np.float32), nrm=np.concatenate(N).astype(np.float16),
                uv=np.concatenate(U).astype(np.float32), va=np.concatenate(A).astype(np.float16),
                tri=np.concatenate(T).astype(np.int32), slot=np.concatenate(S).astype(np.int16), slots=np.array(slots))


def build(asm, exp, src, target, out):
    full = tris_total(asm, exp, src)
    ratio = min(1.0, target / full)
    got = 0
    for _ in range(4):  # DecimatePro misses its target on small parts; correct the ratio once or twice
        acc, slots = compose(asm, exp, src, ratio)
        got = sum(len(g["tri"]) for g in acc)
        if ratio >= 1.0 or abs(got - target) < 0.1 * target:
            break
        ratio = min(1.0, ratio * target / max(got, 1))
    d = pack(acc, slots)
    np.savez_compressed(out, **d)
    print(f"  {out.name}: {got:,} tris of {full:,} (ratio {ratio:.4f}), {len(d['pos']):,} verts", flush=True)
    return got, full


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("export")
    ap.add_argument("npz")
    ap.add_argument("--plant", action="append", default=[])
    ap.add_argument("--eq", action="append", default=[])
    ap.add_argument("--one-sided", action="store_true")
    a = ap.parse_args()
    global TWO_SIDED
    TWO_SIDED = not a.one_sided
    exp, npz = Path(a.export), Path(a.npz)
    npz.mkdir(parents=True, exist_ok=True)
    asm = json.loads((exp / "assembly.json").read_text())
    MATS.update(json.loads((exp / "materials.json").read_text()))
    meshes_p = exp / "meshes.json"
    meshes = json.loads(meshes_p.read_text())
    report = json.loads((npz / "flatten.json").read_text()) if (npz / "flatten.json").exists() else {}
    jobs = []
    for p in a.plant:
        src, rest = p.split("=")
        name, ts = rest.split(":")
        jobs += [(src, name if k == 0 else f"{name}_LOD{k}", int(t), name) for k, t in enumerate(ts.split(","))]
    for e in a.eq:
        name, rest = e.split("=")
        src, t = rest.split(":")
        jobs.append((src, name, int(t), name))
    for src, out, target, cls in jobs:
        print(f"{src} -> {out} ({target:,} tris)", flush=True)
        got, full = build(asm, exp, src, target, npz / (out + ".npz"))
        report[out] = {"source": src, "target": target, "tris": got, "full_tris": full}
        if out == cls:
            meshes[cls] = dict(meshes.get(src, {}), display=cls.replace("_", " "), source=src)
    (npz / "flatten.json").write_text(json.dumps(report, indent=1))
    meshes_p.write_text(json.dumps(meshes, indent=1))


if __name__ == "__main__":
    main()
