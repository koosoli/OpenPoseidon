"""Unreal-Modelle einzeln als Open-Poseidon-Objekte (MrDudeX, 13.11.2026) -- die "Kompatibilitaetsschicht" fuer Unreal-
Assets, Stufe 1: jedes Static Mesh eines Unreal-Exports wird EIN im Editor setzbares Objekt.

Eingabe ist derselbe Export wie fuer fab_demo.py (kein neuer Schritt in Unreal):
  <ue-export>   meshes.json, materials.json (ue_export_tunnel.py)
  <npz-ordner>  je Modell eine .npz (fab_extract.py, Blender liest die FBX)
  <stage>       Zielordner; texplan.json darin ordnet jeder Material-Schicht ihre Textur zu (fab_demo.py schreibt sie,
                fab_textures.py/fab_rvmat.py bauen daraus mNN.paa, mNN_nohq.paa, mNN_smdi.paa und mNN.rvmat)

    python ue_objekte.py <ue-export> <npz-ordner> <stage-der-texturen> <ziel> [Muster ...]

Muster: Namen mit * (z. B. SM_Oildrum* SM_Train*); ohne Muster alle Modelle.
Schalter (Umgebung): OP_UE_PREFIX (PBO-Praefix, Standard op_tunfab_teile), OP_UE_CLS (Klassenpraefix, OP_FabTeil),
OP_UE_TEX (Praefix der Texturen, Standard op_tunfab -- die Teile nutzen die Texturen und Materialien des Hauptpakets),
OP_FAB_SCALE (Massstab wie fab_demo.py, Standard 1,2), OP_UE_MAXV (hoechstens so viele Ecken je Modell, 30000).

Je Modell entsteht <ziel>\\<name>.p3d (MLOD, SP3X):
  * sichtbar: das Modell mit seinen Material-Schichten (Zwei-Schicht-Materialien nach Vertexfarbe wie in fab_demo.py);
    Ursprung = Mitte der Grundflaeche, autocenter 0 -- das Objekt steht mit der Unterkante auf dem Boden
  * Geometrie: je zusammenhaengendem Stueck ein gedrehter Quader (fab_demo._local_obbs), Masse nach Volumen
  * keine weiteren LODs (Unreal-LODs stehen nicht im Export) -- fuer grosse Mengen spaeter nachziehen
und <ziel>\\config.cpp mit einer Klasse je Modell (scope 2, Editor-Gruppe nach dem Namensanfang) sowie bericht.txt.
Fab-Inhalt: das Ergebnis ist wie das Hauptpaket nur lokal und nie in git (the development guidelines 1g).

15.11. (ue2op.py, jedes Unreal-Paket, nicht nur der Tunnel):
  * Eigenes Texturpaket: ist OP_UE_TEX gleich OP_UE_PREFIX, kommen die Texturen und Materialien aus <stage>
    (mNN.paa, _nohq, _smdi, .rvmat, lights\\*.rvmat, der CfgTextureToMaterial-Block aus stage\\config.cpp) mit in
    dieses PBO, requiredAddons bleibt leer -- ein Paket = ein PBO.
  * Fernstufen: jedes Objekt mit mehr als OP_UE_LOD_AB Ecken (Standard 1500) bekommt vereinfachte Sicht-LODs
    (ue_gross.simplify, OP_UE_LODS Anteile, Standard "0.4,0.15"). Eigene <name>_LOD<n>.npz gehen vor.
  * Grosse und begehbare Modelle (mehr als OP_UE_MAXV Ecken, groesser als OP_UE_GROSS_M = 12 m, oder Name passt zu
    OP_UE_BEGEHBAR, z. B. "SM_Cave*;SM_Rock_Floor*"): Kacheln mit je <= MAXV Ecken, je Kachel ein Objekt (scope 1) mit
    Fernstufen, Roadway bis 57 Grad und Voxel-Kollision (ue_gross.py). Im Editor steht EIN Objekt <CLS>_<Name>
    (Gruppe "... (begehbar)"); sein init baut die Kacheln an seiner Stelle und in seiner Richtung auf
    (<praefix>\\gross_<name>.sqs, camCreate wie fab_demo, Unterkante des Modells auf dem Gelaende).
  * Gruppen: OP_UE_GRUPPEN=pfad nimmt den Unreal-Ordner des Modells (meshes.json "path"), sonst die Tunnel-Gruppen;
    Anzeigename der Gruppen: OP_UE_TITEL (Standard "Fab-Tunnel Teile").
"""
import fnmatch
import math
import json
import os
import re
import sys
from collections import defaultdict
from pathlib import Path

import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parent))
import fab_demo as fd  # noqa: E402
import fab_roadway  # noqa: E402
import generate_tunnel_kit as kit  # noqa: E402
import ue_gross  # noqa: E402
import ue_roehre  # noqa: E402

PREFIX = os.environ.get("OP_UE_PREFIX", "op_tunfab_teile")
CLS = os.environ.get("OP_UE_CLS", "OP_FabTeil")
TEX = os.environ.get("OP_UE_TEX", "op_tunfab")
MAXV = int(os.environ.get("OP_UE_MAXV", "30000"))
GROSS_M = float(os.environ.get("OP_UE_GROSS_M", "12"))
BEGEHBAR = [x for x in os.environ.get("OP_UE_BEGEHBAR", "").split(";") if x]
LOD_AB = int(os.environ.get("OP_UE_LOD_AB", "1500"))
LODS = [float(x) for x in os.environ.get("OP_UE_LODS", "0.4,0.15").split(",") if x.strip()]
GRUPPEN = os.environ.get("OP_UE_GRUPPEN", "")
TITEL = os.environ.get("OP_UE_TITEL", "Fab-Tunnel Teile")
# Photogrammetrie (Nanite-Quellen mit Millionen Dreiecken): vor dem Kacheln auf hoechstens so viele Dreiecke je Modell
# vereinfachen (0 = nicht); die Feinheit bleibt in der Normalenkarte
MAX_DREIECKE = int(os.environ.get("OP_UE_MAX_DREIECKE", "0"))
KACHEL_M = float(os.environ.get("OP_UE_KACHEL_M", "24"))  # hoechstens so lange Kacheln
# Unter der Erde (19.11., Hoehlen wie die Lava-Roehre): Oberkante des Modells so viele Meter unter dem Gelaende; jede
# Kachel bekommt ein verdecktes Gelaendeloch (terrain_hole_hidden + terrain_hole_ceiling = Oberkante der Kachel, wie die
# Tunnelzellen), Oeffnungen zum Himmel (eingestuerzte Decke, Eingang) je ein sichtbares rundes Loch als eigenes
# Objekt (wie fd_schacht: die Decke eines Modells gilt fuer alle seine Loecher). Leer = auf dem Gelaende.
UNTER = os.environ.get("OP_UE_UNTER_M", "")
ROEHRE = os.environ.get("OP_UE_ROEHRE", "")  # 21.11.: kleine Roehre aus Bausatzteilen (ue_roehre.py)
GROUPS = (("Env", ("SM_Tunnel", "SM_Junction", "SM_Elevator", "SM_Concrete", "SM_Brick", "SM_Wall", "SM_Floor")),
          ("Rohre", ("SM_Pipe", "SM_Electrical", "SM_Wire", "SM_Cable")),
          ("Licht", ("SM_Light", "SM_Signal")),
          ("Bahn", ("SM_Train", "SM_Track", "SM_Rail")))


def group(name, meta=None):
    if GRUPPEN == "pfad" and meta and meta.get("path"):
        parts = [x for x in str(meta["path"]).split(".")[0].split("/") if x and x not in ("Game", "Meshes", "Mesh",
                                                                                       "StaticMeshes", "Models")]
        if len(parts) >= 3:
            return "".join(c if c.isalnum() else "_" for c in parts[-2])[:40]
        # alles in einem Ordner (Bausatz, z. B. Lava-Hoehle: Mesh\SM_Wall6R): nach dem Namensanfang gruppieren
        m = re.match(r"(?:SM_|S_)?([A-Za-z]+(?:_[A-Za-z]+)*?)(?:_?\d|$)", name)
        return (m.group(1) if m else "Teile")[:40]
    for g, keys in GROUPS:
        if name.startswith(keys):
            return g
    return "Teile"


def build_mesh(d, slotmat, mats, short_of, notes, name, origin=None):
    """npz eines Modells -> (P, N, UV, M-Namen) im Spielraum, Ursprung Grundflaechenmitte. None, wenn nichts Sichtbares."""
    g = fd.to_game(d["pos"].astype(np.float64), 0.0)
    gn = fd.to_game(d["nrm"].astype(np.float64), 0.0, 1.0)
    gn /= np.linalg.norm(gn, axis=1, keepdims=True) + 1e-12
    lo, hi = g.min(0), g.max(0)
    if origin is None:
        origin = np.array([(lo[0] + hi[0]) / 2, lo[1], (lo[2] + hi[2]) / 2])
    g = g - origin
    tri = d["tri"]
    va = d["va"].astype(np.float32)
    P, N, UV, T = [], [], [], []
    for si in np.unique(d["slot"]):
        m = slotmat[int(si)] if int(si) < len(slotmat) else ""
        if m in ("M_Water", ""):
            continue
        base = fd.VARIANTS.get(m, m)
        if base not in mats:
            import re
            alt = re.sub(r"(\d\d)[b-z]$", r"\1a", m)
            if alt in mats:
                base = alt
        lay = fd.mat_layers(mats.get(base, {}))
        t = tri[d["slot"] == si]
        layer = np.full(len(t), "A")
        if "B" in lay and lay["B"] is not lay["A"]:
            layer = np.where(va[t].mean(1) < 0.5, "B", "A")
        for L in np.unique(layer):
            short = short_of.get((m, str(L))) or short_of.get((base, str(L))) or short_of.get((base, "A"))
            if not short:
                notes.append(f"{name}: Material {m} Schicht {L} ohne Textur im Plan -- Flaechen weggelassen")
                continue
            tt = t[layer == L]
            P.append(g[tt])
            N.append(gn[tt])
            uv = d["uv"][tt].astype(np.float64).copy()
            uv[..., 1] = 1.0 - uv[..., 1]
            UV.append(uv)
            T.append(np.full(len(tt), short, object))
    if not P:
        return None
    P, N, UV, T = np.concatenate(P), np.concatenate(N), np.concatenate(UV), np.concatenate(T)
    cr = np.cross(P[:, 1] - P[:, 0], P[:, 2] - P[:, 0])  # Wicklung wie fab_demo.assemble: cross IN den Koerper
    flip = np.einsum("ij,ij->i", cr, N.mean(1)) > 0
    P[flip] = P[flip][:, ::-1]
    N[flip] = N[flip][:, ::-1]
    UV[flip] = UV[flip][:, ::-1]
    return P, N, UV, T, origin, hi - lo


def lods_for(P, N, UV, M, name, npzdir, d_slots, mats, short_of, notes, origin, shorts):
    """Fernstufen: eigene <name>_LOD<n>.npz, sonst vereinfacht (ue_gross.simplify) -> [(P, N, UV, M-Index)]."""
    out = []
    own = sorted(npzdir.glob(f"{name}_LOD[0-9]*.npz"))
    for f in own:
        dl = dict(np.load(f))
        r = build_mesh(dl, [str(x) for x in dl["slots"]], mats, short_of, notes, f.stem, origin)
        if r is None:
            continue
        Pl, Nl, UVl, Tl = r[:4]
        out.append((Pl, Nl, UVl, np.array([shorts.index(t) if t in shorts else 0 for t in Tl], np.int32)))
    if out:
        return out
    n0 = ue_gross.corner_count(P, N, UV)
    if n0 <= LOD_AB:
        return out
    last = n0
    for frac in LODS:
        r = ue_gross.simplify(P, N, UV, M, max(64, int(n0 * frac)))
        if r is None:
            break
        Pl, Nl, UVl, Ml, cell = r
        n = ue_gross.corner_count(Pl, Nl, UVl)
        if n >= last * 0.85:
            break
        out.append((Pl, Nl, UVl, Ml))
        last = n
    return out


def visual_lods(P, N, UV, M, texnames, extra):
    lods = [fd.visual_lod(P, N, UV, M, texnames)]
    for k, (Pl, Nl, UVl, Ml) in enumerate(extra, 2):
        lods.append(fd.visual_lod(Pl, Nl, UVl, Ml, texnames, res=float(k)))
    return lods


def walkable(name, size):
    return max(size) > GROSS_M or any(fnmatch.fnmatch(name, p) for p in BEGEHBAR)


def gross_tiles(name, P, N, UV, M, texnames, notes, out):
    """Grosses/begehbares Modell -> Kacheln (p3d je Kachel). -> [(kachel-name, ursprung relativ, groesse, dreiecke,
    quader)]"""
    if MAX_DREIECKE and len(P) > MAX_DREIECKE:
        n0 = ue_gross.corner_count(P, N, UV)
        r = ue_gross.simplify(P, N, UV, M, int(n0 * MAX_DREIECKE / len(P)))
        if r is not None:
            notes.append(f"{name}: vor dem Kacheln vereinfacht {len(P)} -> {len(r[0])} Dreiecke (Raster {r[4]:.3f} m)")
            P, N, UV, M = r[:4]
    walk = ue_gross.walk_tris(P, N)
    parts = ue_gross.split(P, N, UV, MAXV, maxext=KACHEL_M)
    tiles = []
    for k, idx in enumerate(parts):
        Pt, Nt, UVt, Mt = P[idx], N[idx], UV[idx], M[idx]
        lo, hi = Pt.reshape(-1, 3).min(0), Pt.reshape(-1, 3).max(0)
        o = np.array([(lo[0] + hi[0]) / 2, lo[1], (lo[2] + hi[2]) / 2])
        Pl = Pt - o
        extra = []
        n0 = ue_gross.corner_count(Pl, Nt, UVt)
        last = n0
        for frac in LODS:
            r = ue_gross.simplify(Pl, Nt, UVt, Mt, max(64, int(n0 * frac)))
            if r is None:
                break
            n = ue_gross.corner_count(r[0], r[1], r[2])
            if n >= last * 0.85:
                break
            extra.append(r[:4])
            last = n
        lods = visual_lods(Pl, Nt, UVt, Mt, texnames, extra)
        # Kollision: Voxel-Quader der steilen Flaechen dieser Kachel
        boxes, v = ue_gross.collision_boxes(Pl, walk[idx])
        g = kit.Lod(kit.RES_GEOMETRY)
        g.mass = 10000.0
        for b, box in enumerate(boxes, 1):
            g.box(box, "Component%02d" % b)
        if not boxes:
            g.point((0.0, 0.0, 0.0), "op_anker")
        g.props += [("autocenter", "0"), ("class", "house"), ("dammage", "no"), ("map", "hide"), ("canocclude", "0")]
        lods.append(fd.kit_lod_bytes(g.build()))
        # Sicht/Feuer: dieselben Quader
        for res in (kit.RES_VIEWGEO, kit.RES_FIRE):
            gl = kit.Lod(res)
            for b, box in enumerate(boxes, 1):
                gl.box(box, "Component%02d" % b)
            if boxes:
                lods.append(fd.kit_lod_bytes(gl.build()))
        # Roadway: vereinfachte Lauf-Flaechen (fab_roadway, wie der Tunnel 13.11.)
        wt = Pl[walk[idx]]
        nroad = 0
        if len(wt):
            rt = fab_roadway.simplify(wt) if len(wt) > 200 else wt
            lods.append(fd.roadway_lod(rt, None, np.zeros(3)))
            nroad = len(rt)
        if UNTER:
            mm = kit.Lod(kit.RES_MEMORY)
            h0, h1 = Pl.reshape(-1, 3).min(0), Pl.reshape(-1, 3).max(0)
            e = kit.EXT
            for x, z in ((h0[0] - e, h0[2] - e), (h1[0] + e, h0[2] - e), (h1[0] + e, h1[2] + e), (h0[0] - e, h1[2] + e)):
                mm.point((float(x), 0.0, float(z)), "terrain_hole_hidden")
            mm.point((0.0, float(h1[1]) - 0.05, 0.0), "terrain_hole_ceiling")
            lods.append(fd.kit_lod_bytes(mm.build()))
        tn = f"{name.lower()}_t{k:02d}"
        (out / (tn + ".p3d")).write_bytes(fd.mlod(lods))
        tiles.append((f"{name}_t{k:02d}", tn, o, hi - lo, len(idx), len(boxes), nroad, len(extra), v))
    if UNTER:
        for k, (x, z, r, fy) in enumerate(ue_gross.openings(P, walk)):
            # sichtbares rundes Loch (3-16 Punkte), Ursprung auf dem Boden der Oeffnung; ein winziger Roadway darunter
            # (ein Loch braucht einen Boden, wie fd_schacht)
            tri = np.array([[[0.0, -0.5, 0.0], [0.05, -0.5, 0.0], [0.0, -0.5, 0.05]]])
            lods = [fd.visual_lod(tri, np.tile([0.0, 1.0, 0.0], (1, 3, 1)), np.zeros((1, 3, 2)), np.zeros(1, int), texnames)]
            g = kit.Lod(kit.RES_GEOMETRY)
            g.point((0.0, 0.0, 0.0), "op_anker")
            g.props += [("autocenter", "0"), ("class", "house"), ("dammage", "no"), ("map", "hide"), ("canocclude", "0")]
            lods.append(fd.kit_lod_bytes(g.build()))
            mm = kit.Lod(kit.RES_MEMORY)
            for q in range(16):
                a = 2 * math.pi * q / 16
                mm.point((r * math.cos(a), 0.0, r * math.sin(a)), "terrain_hole")
            lods.append(fd.kit_lod_bytes(mm.build()))
            rr = kit.Lod(kit.RES_ROADWAY)
            rr.face(kit.face_into([(0.0, -0.02, 0.0), (0.05, -0.02, 0.0), (0.0, -0.02, 0.05)], np.array([0, -1.0, 0])))
            lods.append(fd.kit_lod_bytes(rr.build()))
            tn = f"{name.lower()}_e{k:02d}"
            (out / (tn + ".p3d")).write_bytes(fd.mlod(lods))
            tiles.append((f"{name}_e{k:02d}", tn, np.array([x, fy, z]), np.array([2 * r, 0.0, 2 * r]), 0, 0, 0, 0, 0.0))
            notes.append(f"{name}: Oeffnung zum Himmel e{k:02d} bei x {x:.1f}, z {z:.1f}, Radius {r:.1f} m -> sichtbares Gelaendeloch")
    notes.append(f"{name}: begehbar, {len(tiles)} Kacheln, " + ", ".join(
        f"t{k:02d} {t[4]} Dreiecke/{t[5]} Quader ({t[8]:g} m)/{t[6]} Roadway/{t[7]} Fernstufen" for k, t in enumerate(tiles)))
    return tiles


def gross_sqs(cls_name, tiles, prefix, drop=0.0):
    """init-Skript des Aufbau-Objekts: Kacheln an der Stelle und in der Richtung des Objekts aufstellen.
    drop > 0: unter der Erde -- Unterkante des Modells so tief unter dem Gelaende (Oberkante + OP_UE_UNTER_M)."""
    L = [f"; {cls_name}: Kacheln aufbauen (ue_objekte.py, MrDudeX). ERZEUGT.",
         "; Aufruf ueber EventHandlers/init. Unterkante des Modells auf dem Gelaende unter dem Objekt"
         + (f" minus {drop:.2f} m (unter der Erde)" if drop else "") + ", Richtung = getDir.",
         "_o = _this select 0", "~0.5", "_p = getPosASL _o", f"_h = (_p select 2) - ((getPos _o) select 2) - {drop:.3f}",
         "_d = getDir _o", "_c = cos _d", "_s = sin _d",
         '?(isNil "OP_UE_TEILE"): OP_UE_TEILE = []', "_teile = []"]
    for full, _tn, o, _sz, *_ in tiles:
        ox, oy, oz = (float(x) for x in o)
        L += [f'_t = "{CLS}_{full}" camCreate [(_p select 0) + {ox:.3f} * _c + {oz:.3f} * _s, (_p select 1) - {ox:.3f} * _s + {oz:.3f} * _c, 0]',
              "_t setDir _d",
              f"_t setPosASL [(_p select 0) + {ox:.3f} * _c + {oz:.3f} * _s, (_p select 1) - {ox:.3f} * _s + {oz:.3f} * _c, _h + {oy:.3f}]",
              "_teile = _teile + [_t]", "~0.02"]
    L += ["OP_UE_TEILE = OP_UE_TEILE + _teile", "exit", ""]
    return "\r\n".join(L)


def main():
    exp, npzdir, texstage, out = (Path(a) for a in sys.argv[1:5])
    pats = sys.argv[5:]
    out.mkdir(parents=True, exist_ok=True)
    for f in out.glob("*.p3d"):
        f.unlink()
    meshes = json.loads((exp / "meshes.json").read_text())
    mats = json.loads((exp / "materials.json").read_text())
    plan = json.loads((texstage / "texplan.json").read_text())
    short_of = {(e["mat"], e["layer"]): e["short"] for e in plan}
    for e in plan:
        short_of.setdefault((e["base"], e["layer"]), e["short"])
    selfpack = TEX == PREFIX or os.environ.get("OP_UE_TEXPACK") == "1"
    notes, classes, grosse, scripts = [], [], [], []
    infos = {}
    for f in sorted(npzdir.glob("*.npz")):
        name = f.stem
        if re.search(r"_LOD\d+$", name):
            continue
        if name in fd.SKIP or (pats and not any(fnmatch.fnmatch(name, p) for p in pats)):
            continue
        d = dict(np.load(f))
        slots_fbx = [str(s) for s in d["slots"]]
        r = build_mesh(d, slots_fbx, mats, short_of, notes, name)
        if r is None:
            notes.append(f"{name}: nichts Sichtbares (uebersprungen)")
            continue
        P, N, UV, T, origin, size = r
        infos[name] = ue_roehre.piece_info(P, N, size)
        corners = ue_gross.corner_count(P, N, UV)
        shorts = sorted(set(T))
        M = np.array([shorts.index(s) for s in T], np.int32)
        texnames = [f"{TEX}\\{s}.paa" for s in shorts]
        if corners > MAXV or walkable(name, size):
            tiles = gross_tiles(name, P, N, UV, M, texnames, notes, out)
            grosse.append((name, size, len(P), tiles, group(name, meshes.get(name))))
            continue
        extra = lods_for(P, N, UV, M, name, npzdir, slots_fbx, mats, short_of, notes, origin, shorts)
        lods = visual_lods(P, N, UV, M, texnames, extra)
        g = kit.Lod(kit.RES_GEOMETRY)
        boxes = fd._local_obbs(d["pos"], d["tri"])
        nb = 0
        for c in boxes[:200]:
            cg = fd.to_game(np.asarray(c, np.float64), 0.0) - origin
            if np.ptp(cg, 0).max() < 0.1:
                continue
            nb += 1
            fd.obb_faces(g, cg, "Component%02d" % nb)
        if nb:
            vol = float(np.prod(np.maximum(size, 0.05)))
            g.mass = max(5.0, min(20000.0, 250.0 * vol)) / max(1, len(g.pts))
            g.props += [("class", "house"), ("dammage", "no"), ("canocclude", "0")]
        else:
            g.point((0.0, 0.0, 0.0), "op_anker")
        g.props += [("autocenter", "0")]
        lods.append(fd.kit_lod_bytes(g.build()))
        low = name.lower()
        (out / (low + ".p3d")).write_bytes(fd.mlod(lods))
        classes.append((name, low, size, len(P), nb, len(extra), group(name, meshes.get(name))))
    roehre = []
    if ROEHRE:
        ntiles = {n: 1 for n, *_ in classes}
        ntiles.update({n: len(t) for n, _s, _x, t, _g in grosse})
        rplan, text = ue_roehre.plan(infos, ntiles, ROEHRE)
        notes.append(text)
        print(text, flush=True)
        tiles_of = {n: t for n, _s, _x, t, _g in grosse}
        for name, x, y, z, d in rplan:
            t = tiles_of.get(name)
            if t is None or (len(t) == 1 and not UNTER):
                roehre.append((f"{CLS}_{name}", x, y, z, d))
                continue
            for full, _tn, o, *_ in t:
                ox, oz = ue_roehre.rot(float(o[0]), float(o[2]), d)
                roehre.append((f"{CLS}_{full}", x + ox, y + float(o[1]), z + oz, d))
    # Aufbau-Objekte der grossen Modelle: nur ein Punkt (unsichtbar), init baut die Kacheln
    if roehre or any(len(t) > 1 or UNTER for _n, _s, _t, t, _g in grosse):
        m = kit.Lod(kit.RES_VISUAL)
        m.point((0.0, 0.0, 0.0), "op_anker")
        anker = [fd.kit_lod_bytes(m.build())]
        g = kit.Lod(kit.RES_GEOMETRY)
        g.point((0.0, 0.0, 0.0), "op_anker")
        g.props += [("autocenter", "0")]
        anker.append(fd.kit_lod_bytes(g.build()))
        (out / "op_ue_anker.p3d").write_bytes(fd.mlod(anker))
    units = [f'"{CLS}_{c[0]}"' for c in classes] + [f'"{CLS}_{gname}"' for gname, *_ in grosse]
    if roehre:
        units.append(f'"{CLS}_Roehre"')
    cfg = [f'// Unreal-Modelle einzeln als Objekte (ue_objekte.py, MrDudeX). ERZEUGT. Quelle: {os.environ.get("OP_UE_QUELLE", fd.URL)}',
           "class CfgPatches", "{", f"\tclass {PREFIX}", "\t{",
           "\t\tunits[] = {" + ", ".join(units) + "};", "\t\tweapons[] = {};",
           "\t\trequiredVersion = 1.3;", "\t\trequiredAddons[] = {" + ("" if selfpack else f'"{TEX}"') + "};", "\t};", "};",
           "class CfgVehicleClasses", "{"]
    used = sorted({c[6] for c in classes} | {gr for *_, gr in grosse})
    for gname in used:
        cfg += [f"\tclass {CLS}_{gname}", "\t{", f'\t\tdisplayName = "{TITEL}: {gname}";', "\t};"]
    if roehre or any(len(t) > 1 or UNTER for _n, _s, _t, t, _g in grosse):
        cfg += [f"\tclass {CLS}_Begehbar", "\t{", f'\t\tdisplayName = "{TITEL} (begehbar)";', "\t};"]
    cfg += ["};", "class CfgVehicles", "{", "\tclass All {};", "\tclass Static: All {};", "\tclass Building: Static {};",
            "\tclass NonStrategic: Building {};", "\tclass House: NonStrategic {};"]

    def disp(n):
        return (meshes.get(n, {}).get("display") or (n[3:] if n.startswith("SM_") else n)).replace('"', "'")
    for n, low, size, ntri, nb, nl, gr in classes:
        cfg += [f"\tclass {CLS}_{n}: House", "\t{", "\t\tscope = 2;", f'\t\tmodel = "\\{PREFIX}\\{low}";',
                f'\t\tdisplayName = "{disp(n)}";', f'\t\tvehicleClass = "{CLS}_{gr}";',
                "\t\tarmor = 100000;", '\t\tdestrType = "DestructNo";', "\t};"]
    for gname, size, ntri, tiles, gr in grosse:
        if len(tiles) == 1 and not UNTER:
            # begehbar, aber nur eine Kachel (Felsstueck, Bodenplatte eines Bausatzes): direkt setzbar, ohne
            # Aufbau-Objekt; Ursprung der Kachel = Grundflaechenmitte des Modells (20.11., Lava-Hoehle)
            full, tn = tiles[0][0], tiles[0][1]
            cfg += [f"\tclass {CLS}_{gname}: House", "\t{", "\t\tscope = 2;", f'\t\tmodel = "\\{PREFIX}\\{tn}";',
                    f'\t\tdisplayName = "{disp(gname)}";', f'\t\tvehicleClass = "{CLS}_{gr}";',
                    "\t\tarmor = 100000;", '\t\tdestrType = "DestructNo";', "\t};"]
            continue
        for full, tn, *_ in tiles:
            cfg += [f"\tclass {CLS}_{full}: House", "\t{", "\t\tscope = 1;", f'\t\tmodel = "\\{PREFIX}\\{tn}";',
                    f'\t\tdisplayName = "{disp(gname)} ({full[len(gname) + 1:]})";',
                    "\t\tarmor = 100000;", '\t\tdestrType = "DestructNo";', "\t};"]
        sqs = f"gross_{gname.lower()}.sqs"
        drop = (float(UNTER) + float(size[1])) if UNTER else 0.0
        scripts.append((sqs, gross_sqs(f"{CLS}_{gname}", tiles, PREFIX, drop)))
        cfg += [f"\tclass {CLS}_{gname}: House", "\t{", "\t\tscope = 2;", f'\t\tmodel = "\\{PREFIX}\\op_ue_anker";',
                f'\t\tdisplayName = "{disp(gname)} (ganz, {len(tiles)} Teile)";', f'\t\tvehicleClass = "{CLS}_Begehbar";',
                "\t\tarmor = 100000;", '\t\tdestrType = "DestructNo";',
                f'\t\tclass EventHandlers {{init = "_this exec ""\\{PREFIX}\\{sqs}""";}};', "\t};"]
    if roehre:
        scripts.append(("roehre.sqs", ue_roehre.sqs(f"{CLS}_Roehre", roehre)))
        cfg += [f"\tclass {CLS}_Roehre: House", "\t{", "\t\tscope = 2;", f'\t\tmodel = "\\{PREFIX}\\op_ue_anker";',
                f'\t\tdisplayName = "{TITEL}: Roehre ({len(roehre)} Teile)";', f'\t\tvehicleClass = "{CLS}_Begehbar";',
                "\t\tarmor = 100000;", '\t\tdestrType = "DestructNo";',
                f'\t\tclass EventHandlers {{init = "_this exec ""\\{PREFIX}\\roehre.sqs""";}};', "\t};"]
    cfg += ["};", ""]
    if selfpack and (texstage / "config.cpp").exists():
        # CfgTextureToMaterial (fab_rvmat.py) aus dem Stage-config uebernehmen
        sc = (texstage / "config.cpp").read_text(encoding="latin-1")
        m = re.search(r"// >>> fab_rvmat\.py.*?// <<< fab_rvmat\.py", sc, re.S)
        if m:
            cfg += [m.group(0), ""]
    (out / "config.cpp").write_text("\r\n".join(cfg), encoding="latin-1", newline="")
    for sqs, body in scripts:
        (out / sqs).write_text(body, encoding="latin-1", newline="")
    rep = [f"{len(classes)} Modelle als Objekte, {len(grosse)} begehbare/grosse Modelle "
           f"({sum(len(t[3]) for t in grosse)} Kacheln), Massstab {fd.SCALE:g}, Texturen aus {TEX}"
           + (" (im selben PBO)" if selfpack else "")]
    by = defaultdict(int)
    for c in classes:
        by[c[6]] += 1
    rep.append("Gruppen: " + ", ".join(f"{k} {v}" for k, v in sorted(by.items())))
    rep += [f"{n}: {size[0]:.2f} x {size[1]:.2f} x {size[2]:.2f} m, {ntri} Dreiecke, {nb} Quader, {nl} Fernstufen"
            for n, low, size, ntri, nb, nl, gr in classes]
    rep += [f"{n} (begehbar): {size[0]:.2f} x {size[1]:.2f} x {size[2]:.2f} m, {ntri} Dreiecke, {len(t)} Kacheln"
            for n, size, ntri, t, gr in grosse]
    rep += ["", "Hinweise:"] + notes
    (out / "bericht.txt").write_text("\n".join(rep) + "\n", encoding="utf-8")
    # zum Ausprobieren gleich als PBO (unkomprimiert, MLOD): <ziel>\\<praefix>.pbo
    # Zum Weitergeben gilt dasselbe wie fuer das Hauptpaket: erst kompiliert (ODOL) und mit Lizenzdatei (1g).
    files = [("config.cpp", (out / "config.cpp").read_bytes())]
    for lic in ("LICENSE-FAB.md", "QUELLE.txt"):
        if (texstage / lic).exists():
            files.append((lic, (texstage / lic).read_bytes()))
    files += [(sqs, (out / sqs).read_bytes()) for sqs, _ in scripts]
    files += [(f.name, f.read_bytes()) for f in sorted(out.glob("*.p3d"))]
    if selfpack:
        files += [(f.name, f.read_bytes()) for f in sorted(texstage.glob("*.paa"))]
        files += [(f.name, f.read_bytes()) for f in sorted(texstage.glob("*.rvmat"))]
        files += [("lights\\" + f.name, f.read_bytes()) for f in sorted((texstage / "lights").glob("*.rvmat"))]
    total = sum(len(b) for _n, b in files)
    if total > 1_900_000_000:
        # PBO-Eintraege haben 32-Bit-Groessen und -Versaetze: ab 2 GiB liest das Spiel Unsinn ("Data file too short",
        # weisse Flaechen, kaputte rvmat; Lava-Hoehle 20.11. mit 2,36 GB). Texturen kleiner (--max-textur) oder Teile waehlen.
        raise SystemExit(f"PBO waere {total / 1e9:.2f} GB -- hoechstens 1,9 GB (PBO hat 32-Bit-Groessen). "
                         "Kleinere Texturen (ue2op --max-textur 2048/1024) oder weniger Modelle (Muster).")
    (out / (PREFIX + ".pbo")).write_bytes(kit.pbo_bytes(PREFIX, files))
    print(rep[0], "|", rep[1], "|", len(notes), "Hinweise")


if __name__ == "__main__":
    main()
