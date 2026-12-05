"""Fab-Tunnel, Schritt 1 der Demo-Karte (MrDudeX, 09.11.2026): FBX des Unreal-Exports -> npz je Modell.

Je Modell: Ecken (pos, nrm, uv, Vertexfarben-Alpha) im Unreal-Lokalraum [m] (der FBX-Export spiegelt y; hier wieder
zurueck), Dreiecke, Materialslot je Dreieck und die Slot-Namen. Eingabe fuer fab_demo.py.
    blender -b --python fab_extract.py -- <ue-export> <npz-ordner> [teil teile]
    python fab_extract.py <ue-export> <npz-ordner> [teil teile]      (mit dem Python-Modul bpy)
Ohne Blender (15.11.): OP_FAB_EXTRACT=python, oder automatisch, wenn bpy fehlt -- fbx_lesen.py liest die FBX selbst
(binaer und ASCII), gleicher Raum und gleiche Felder; geprueft an 82 KayKit-Modellen gegen ihre glTF-Fassung.
Die npz enthalten Fab-Inhalt: nur lokal, nie in git.
"""
import sys, json, os
from pathlib import Path
import numpy as np
try:
    import bpy
except ImportError:  # kein Blender: eigener FBX-Leser
    bpy = None
ARGS = sys.argv[sys.argv.index("--") + 1:] if "--" in sys.argv else sys.argv[1:]
EXP = Path(ARGS[0]); OUT = Path(ARGS[1]); OUT.mkdir(parents=True, exist_ok=True)
meta = json.load(open(EXP / "meshes.json"))
rep = {}
files = sorted((EXP / "meshes").glob("*.fbx"))
part, parts = (int(ARGS[2]), int(ARGS[3])) if len(ARGS) > 3 else (0, 1)
PYTHON = bpy is None or os.environ.get("OP_FAB_EXTRACT", "") == "python"
# 20.11. (ue2op.py, Photogrammetrie): Modelle mit mehr Dreiecken beim Einlesen vereinfachen -- Blender: Decimate
# (Collapse, haelt UV-Naehte), Python-Leser: ue_gross.simplify. 0 = nicht.
MAX_TRI = int(os.environ.get("OP_FAB_MAX_TRI", "0") or 0)
if PYTHON:
    sys.path.insert(0, str(Path(__file__).resolve().parent))
    import fbx_lesen
else:
    bpy.ops.wm.read_factory_settings(use_empty=True)
for f in files[part::parts]:
    name = f.stem
    o_npz = OUT / (name + ".npz")
    if o_npz.exists():
        continue
    if PYTHON:
        try:
            d = fbx_lesen.szene_npz(f, "unreal")
        except Exception as e:  # noqa: BLE001
            rep[name] = f"Fehler: {e}"
            print(name, rep[name], flush=True)
            continue
        if d is None:
            rep[name] = "leer"
            continue
        if MAX_TRI and len(d["tri"]) > MAX_TRI:
            import ue_gross
            Pt = d["pos"][d["tri"]].astype(np.float64)
            Nt = d["nrm"][d["tri"]].astype(np.float64)
            Ut = d["uv"][d["tri"]].astype(np.float64)
            n0 = ue_gross.corner_count(Pt, Nt, Ut)
            r = ue_gross.simplify(Pt, Nt, Ut, d["slot"].astype(np.int64), int(n0 * MAX_TRI / len(d["tri"])))
            if r is not None:
                Pn, Nn, Un, Mn, cell = r
                vt = len(Pn)
                d = fbx_lesen.pack_npz([(dict(pos=Pn.reshape(-1, 3), nrm=Nn.reshape(-1, 3), uv=Un.reshape(-1, 2),
                                              va=np.ones(vt * 3), tri=np.arange(vt * 3).reshape(-1, 3), mat=Mn),
                                         list(range(len(d["slots"]))))], [str(x) for x in d["slots"]])
                print(name, f"vereinfacht auf {len(d['tri'])} Dreiecke (Raster {cell:.3f} m)", flush=True)
        np.savez_compressed(o_npz, **d)
        P = d["pos"]
        ext = P.max(0) - P.min(0)
        rep[name] = dict(v=len(P), t=len(d["tri"]), ext=[round(float(x), 3) for x in ext],
                         want=meta.get(name, {}).get("size_m"), slots=[str(x) for x in d["slots"]], leser="python")
        print(name, rep[name], flush=True)
        continue
    for o in list(bpy.data.objects): bpy.data.objects.remove(o, do_unlink=True)
    for coll in (bpy.data.meshes, bpy.data.materials, bpy.data.images, bpy.data.armatures):
        for x in list(coll): coll.remove(x)
    bpy.ops.import_scene.fbx(filepath=str(f))
    obs = [o for o in bpy.context.scene.objects if o.type == "MESH"]
    if MAX_TRI:
        ntri = 0
        for o in obs:
            o.data.calc_loop_triangles()
            ntri += len(o.data.loop_triangles)
        if ntri > MAX_TRI:
            ratio = MAX_TRI / ntri
            for o in obs:
                m = o.modifiers.new("op_dec", "DECIMATE")
                m.decimate_type = "COLLAPSE"
                m.ratio = ratio
                m.use_collapse_triangulate = True
                bpy.context.view_layer.objects.active = o
                bpy.ops.object.modifier_apply(modifier="op_dec")
            print(name, f"Blender-Decimate {ntri} -> ~{MAX_TRI} Dreiecke", flush=True)
    P, N, U, T, S, A = [], [], [], [], [], []
    slots_all = []
    base = 0
    for o in obs:
        me = o.data
        me.calc_loop_triangles()
        mw = o.matrix_world
        nm = mw.to_3x3().inverted().transposed()
        nl = len(me.loops)
        co = np.empty(len(me.vertices) * 3, np.float32); me.vertices.foreach_get("co", co); co = co.reshape(-1, 3)
        lv = np.empty(nl, np.int32); me.loops.foreach_get("vertex_index", lv)
        cn = np.empty(nl * 3, np.float32); me.corner_normals.foreach_get("vector", cn); cn = cn.reshape(-1, 3)
        uv = np.zeros((nl, 2), np.float32)
        if me.uv_layers:
            lay = me.uv_layers[0]  # erster UV-Kanal = Textur (Unreal: UV0)
            tmp = np.empty(nl * 2, np.float32); lay.data.foreach_get("uv", tmp); uv = tmp.reshape(-1, 2)
        va = np.ones(nl, np.float32)
        if me.color_attributes:
            a = me.color_attributes[0]
            c = np.empty(len(a.data) * 4, np.float32); a.data.foreach_get("color", c); c = c.reshape(-1, 4)[:, 3]
            va = c if a.domain == "CORNER" else c[lv]
        M = np.array(mw, np.float64); NM = np.array(nm, np.float64)
        p = co[lv] @ M[:3, :3].T + M[:3, 3]
        n = cn @ NM.T; n /= np.linalg.norm(n, axis=1, keepdims=True) + 1e-12
        nt = len(me.loop_triangles)
        tl = np.empty(nt * 3, np.int32); me.loop_triangles.foreach_get("loops", tl); tl = tl.reshape(-1, 3)
        tm = np.empty(nt, np.int32); me.loop_triangles.foreach_get("material_index", tm)
        smap = []
        for s in o.material_slots:
            nmn = s.material.name if s.material else ""
            if nmn not in slots_all: slots_all.append(nmn)
            smap.append(slots_all.index(nmn))
        if not smap:
            slots_all.append(""); smap = [len(slots_all) - 1]
        if mw.to_3x3().determinant() < 0: tl = tl[:, ::-1]
        A.append(va); P.append(p); N.append(n); U.append(uv); T.append(tl + base); S.append(np.array(smap)[np.clip(tm, 0, len(smap) - 1)])
        base += nl
    if not P:
        rep[name] = "leer"; continue
    P = np.concatenate(P); N = np.concatenate(N); U = np.concatenate(U); T = np.concatenate(T); S = np.concatenate(S); A = np.concatenate(A)
    # Blender -> Unreal-Lokal: y gespiegelt (FBX-Export von Unreal)
    P[:, 1] *= -1; N[:, 1] *= -1; T = T[:, ::-1]
    # gleiche Ecken zusammenfassen
    key = np.round(np.concatenate([P * 1000, N * 100, U * 4096, A[:, None] * 100], 1)).astype(np.int64)
    _, first, inv = np.unique(key, axis=0, return_index=True, return_inverse=True)
    P, N, U, A = P[first], N[first], U[first], A[first]; T = inv.reshape(-1)[T]
    np.savez_compressed(o_npz, pos=P.astype(np.float32), nrm=N.astype(np.float16), uv=U.astype(np.float32),
                        tri=T.astype(np.int32), va=A.astype(np.float16), slot=S.astype(np.int16), slots=np.array(slots_all))
    ext = P.max(0) - P.min(0)
    want = meta.get(name, {}).get("size_m")
    rep[name] = dict(v=len(P), t=len(T), ext=[round(float(x), 3) for x in ext], want=want, slots=slots_all)
    print(name, rep[name], flush=True)
json.dump(rep, open(OUT / f"_report{part}.json", "w"), indent=0)
