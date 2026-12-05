"""Grosse Modelle fuer ue_objekte.py (MrDudeX, 15.11.2026): Photogrammetrie, Hoehlen, Gelaendestuecke, Gebaeude.

Ein Unreal-Modell mit mehr Ecken, als ein ODOL-LOD fassen kann (16-Bit-Indizes, ~32 000; hier OP_UE_MAXV = 30 000),
oder ein begehbares Modell (Hoehle, Tunnelstueck, Boden) wird
  * in raeumliche Kacheln geteilt, je Kachel <= MAXV Render-Ecken (Punkt, Normale, UV) -- Halbierung an der laengsten
    Achse, bis jede Kachel passt; jede Kachel ist ein eigenes Objekt mit eigenem Ursprung (Grundflaechenmitte);
  * je Kachel mit Fernstufen versehen (vereinfacht durch Ecken-Zusammenfassen auf einem Raster: Lage je Rasterzelle
    gemeinsam -- keine Risse --, UV je Zelle und UV-Insel, damit die Textur nicht ueber Nahtgrenzen verschmiert);
  * begehbar gemacht: Roadway aus den Flaechen bis 57 Grad Neigung (wie der Tunnel, fab_roadway vereinfacht),
    Kollision aus 0,5-m-Voxeln der steileren Flaechen (Waende, Decken, Felsen) zu Quadern zusammengefasst
    (fab_demo.greedy_boxes); Voxel knapp ueber einer Lauf-Flaeche fallen weg (sonst Knoechel-Waende, Tunnel 14.11.).

Alle Werte im Spielraum (x Ost, y oben, z Nord, Meter), Dreiecke als Ecken-Felder (n, 3, 3) wie in ue_objekte.py.
"""
import math

import numpy as np

WALK_NY = math.cos(math.radians(57.0))   # bis 57 Grad Roadway (Tunnel 11.11.: runde Waende)
VOX = 0.5
MAX_BOXES = 990                          # die Engine nimmt 999 Komponenten je LOD
STEP_UP = 0.45                           # so hoch ueber einer Lauf-Flaeche ist ein Voxel keine Wand


def corner_count(P, N, UV):
    k = np.concatenate([np.round(P.reshape(-1, 3) * 1e4), np.round(N.reshape(-1, 3) * 1e3),
                        np.round(UV.reshape(-1, 2) * 4096)], 1).astype(np.int64)
    return len(np.unique(k, axis=0))


def split(P, N, UV, maxv, idx=None, depth=0, maxext=24.0):
    """Dreiecks-Indizes -> Liste von Index-Feldern, je Teil <= maxv Render-Ecken und hoechstens maxext m Kante
    (Mittelpunkte; damit die Kollision bei 0,5-m-Voxeln unter 999 Quadern bleibt und die Sichtpruefung je Kachel greift)."""
    if idx is None:
        idx = np.arange(len(P))
    if len(idx) == 0:
        return []
    c = P[idx].mean(1)
    n = corner_count(P[idx], N[idx], UV[idx])
    if (n <= maxv and np.ptp(c, 0).max() <= maxext) or depth > 40 or len(idx) < 2:
        return [idx]
    ax = int(np.argmax(np.ptp(c, 0)))
    order = idx[np.argsort(c[:, ax], kind='stable')]
    h = len(order) // 2
    return (split(P, N, UV, maxv, order[:h], depth + 1, maxext) + split(P, N, UV, maxv, order[h:], depth + 1, maxext))


def _islands(tri_v, nv):
    """Zusammenhaengende Flaechenstuecke ueber gemeinsame Ecken (gleiche Lage UND gleiche UV) -> Insel je Ecke."""
    lab = np.arange(nv)
    for _ in range(4000):
        m = lab[tri_v].min(1)
        new = lab.copy()
        for c in range(3):
            np.minimum.at(new, tri_v[:, c], m)
        new = new[new]  # Sprung zum Wurzel-Label
        if np.array_equal(new, lab):
            break
        lab = new
    return lab


def simplify(P, N, UV, M, target):
    """Ecken auf einem Raster zusammenfassen, bis hoechstens `target` Render-Ecken bleiben.
    -> (P, N, UV, M) mit weniger Dreiecken, Rasterweite; None, wenn nichts zu vereinfachen ist."""
    pts = P.reshape(-1, 3)
    uvs = UV.reshape(-1, 2)
    nrm = N.reshape(-1, 3)
    key = np.concatenate([np.round(pts * 1e4), np.round(uvs * 4096)], 1).astype(np.int64)
    _, vi = np.unique(key, axis=0, return_inverse=True)
    vi = vi.reshape(-1)
    nv = vi.max() + 1
    tri_v = vi.reshape(-1, 3)
    isl = _islands(tri_v, nv)
    vp = np.zeros((nv, 3))
    vp[vi] = pts
    vu = np.zeros((nv, 2))
    vu[vi] = uvs
    vn = np.zeros((nv, 3))
    np.add.at(vn, vi, nrm)
    mats = np.repeat(M, 3)
    vm = np.zeros(nv, np.int64)
    vm[vi] = mats
    ext = float(np.ptp(pts, 0).max()) or 1.0
    cell = ext / 512
    best = None
    for use_isl in (True, False):
        c = cell
        for _ in range(24):
            g = np.floor(vp / c).astype(np.int64)
            _, cid = np.unique(g, axis=0, return_inverse=True)
            cid = cid.reshape(-1)
            k2 = np.stack([cid, isl if use_isl else np.zeros(nv, np.int64), vm], 1)
            _, sid = np.unique(k2, axis=0, return_inverse=True)
            sid = sid.reshape(-1)
            ns = sid.max() + 1
            cnt_c = np.bincount(cid).astype(float)
            pos_c = np.stack([np.bincount(cid, vp[:, a]) for a in range(3)], 1) / cnt_c[:, None]
            cnt_s = np.bincount(sid).astype(float)
            uv_s = np.stack([np.bincount(sid, vu[:, a]) for a in range(2)], 1) / cnt_s[:, None]
            n_s = np.stack([np.bincount(sid, vn[:, a]) for a in range(3)], 1)
            n_s /= np.linalg.norm(n_s, axis=1, keepdims=True) + 1e-12
            s_c = np.zeros(ns, np.int64)
            s_c[sid] = cid
            ts = sid[tri_v]
            tc = s_c[ts]
            ok = (tc[:, 0] != tc[:, 1]) & (tc[:, 1] != tc[:, 2]) & (tc[:, 0] != tc[:, 2])
            ts = ts[ok]
            used = len(np.unique(ts)) if len(ts) else 0
            if used <= target and len(ts):
                Pn = pos_c[s_c[ts]]
                Nn = n_s[ts]
                Un = uv_s[ts]
                Mn = M[ok]
                best = (Pn, Nn, Un, Mn, c)
                break
            c *= 1.35
        if best is not None:
            return best
    return None


def walk_tris(P, N):
    cr = np.cross(P[:, 1] - P[:, 0], P[:, 2] - P[:, 0])
    ln = np.linalg.norm(cr, axis=1) + 1e-12
    # Richtung aus den gemittelten Eckennormalen (nach aussen); die Flaechennormale nur fuer die Neigung
    nm = N.mean(1)
    up = np.abs(cr[:, 1]) / ln
    return (nm[:, 1] > 0) & (up >= WALK_NY) & (ln > 1e-8)


def collision_boxes(P, walk, vox=VOX):
    """Steile Flaechen -> Quader (x0, x1, y0, y1, z0, z1) im selben Raum; Voxel knapp ueber Lauf-Flaechen fallen
    weg. Bei mehr als MAX_BOXES gröber. -> (Quader, Voxelweite)."""
    import fab_demo as fd
    solid = P[~walk]
    if len(solid) == 0:
        return [], vox
    sp = fd.sample_tris(solid, vox * 0.45)
    if walk.any():
        wp = fd.sample_tris(P[walk], 0.2)
        keep = ~_above_walk(sp, wp, r=0.3, up=STEP_UP)
        sp = sp[keep]
    if len(sp) == 0:
        return [], vox
    lo, hi = sp.min(0), sp.max(0)
    v = vox
    for _ in range(6):
        g0 = np.floor(lo / v) * v
        shape = tuple(int(x) for x in np.floor((hi - g0) / v) + 1)
        occ = np.zeros(shape, bool)
        i = np.floor((sp - g0) / v).astype(int)
        occ[i[:, 0], i[:, 1], i[:, 2]] = True
        bx = fd.greedy_boxes(occ)
        if len(bx) <= MAX_BOXES:
            return [(g0[0] + b[0] * v, g0[0] + b[1] * v, g0[1] + b[2] * v, g0[1] + b[3] * v,
                     g0[2] + b[4] * v, g0[2] + b[5] * v) for b in bx], v
        v *= 2
    return [], v


def _above_walk(pts, wpts, r=0.3, up=0.45):
    """Maske: Punkte, unter denen (0..up m, seitlich innerhalb r) eine Lauf-Flaeche liegt."""
    BIG = 1.0e5

    def col(q, di=0, dj=0):
        return (np.floor(q[:, 0] / r).astype(np.int64) + di) * 2000003 + (np.floor(q[:, 2] / r).astype(np.int64) + dj)
    wc = col(wpts)
    cols, cinv = np.unique(wc, return_inverse=True)
    val = cinv.reshape(-1) * BIG + (wpts[:, 1] + 5000.0)
    val.sort()
    out = np.zeros(len(pts), bool)
    for di in (-1, 0, 1):
        for dj in (-1, 0, 1):
            pc = col(pts, di, dj)
            j = np.searchsorted(cols, pc)
            j = np.clip(j, 0, len(cols) - 1)
            hit = cols[j] == pc
            base = j * BIG + 5000.0
            lo = np.searchsorted(val, base + pts[:, 1] - up)
            hi = np.searchsorted(val, base + pts[:, 1], side='right')
            out |= hit & (hi > lo)
    return out


def openings(P, walk, cell=1.0, clear=1.0, min_cells=2):
    """Oeffnungen zum Himmel: Lauf-Flaechen, ueber denen (mehr als `clear` m hoeher) nichts vom Modell liegt --
    eingestuerzte Decken, Schaechte, Eingaenge einer Hoehle. -> [(x, z, r, boden_y)] im selben Raum (Kreis um die
    zusammenhaengenden Rasterzellen, 4er-Nachbarschaft)."""
    import fab_demo as fd
    if not walk.any():
        return []
    wp = fd.sample_tris(P[walk], cell * 0.4)
    ap = fd.sample_tris(P[~walk], cell * 0.4) if (~walk).any() else np.zeros((0, 3))
    allp = np.concatenate([wp, ap, fd.sample_tris(P[walk], cell * 0.4)])
    lo = allp.min(0)
    ij_w = np.floor((wp[:, [0, 2]] - lo[[0, 2]]) / cell).astype(np.int64)
    ij_a = np.floor((allp[:, [0, 2]] - lo[[0, 2]]) / cell).astype(np.int64)
    W = ij_w.max(0) + 2
    top = np.full((W[0], W[1]), -1e9)
    np.maximum.at(top, (ij_a[:, 0], ij_a[:, 1]), allp[:, 1])
    floor = np.full((W[0], W[1]), 1e9)
    np.minimum.at(floor, (ij_w[:, 0], ij_w[:, 1]), wp[:, 1])
    has_floor = floor < 1e8
    open_ = has_floor & (top <= floor + clear)
    # Zusammenhang
    lab = np.zeros(open_.shape, np.int64)
    n = 0
    out = []
    for i, j in zip(*np.nonzero(open_)):
        if lab[i, j]:
            continue
        n += 1
        stack, cells = [(i, j)], []
        lab[i, j] = n
        while stack:
            a, b = stack.pop()
            cells.append((a, b))
            for da, db in ((1, 0), (-1, 0), (0, 1), (0, -1)):
                c, d = a + da, b + db
                if 0 <= c < open_.shape[0] and 0 <= d < open_.shape[1] and open_[c, d] and not lab[c, d]:
                    lab[c, d] = n
                    stack.append((c, d))
        if len(cells) < min_cells:
            continue
        cc = np.array(cells, float)
        ctr = (cc + 0.5).mean(0) * cell + lo[[0, 2]]
        r = float(np.max(np.hypot(*(((cc + 0.5) * cell + lo[[0, 2]] - ctr).T))) + cell * 0.75)
        fy = float(min(floor[a, b] for a, b in cells))
        out.append((float(ctr[0]), float(ctr[1]), r, fy))
    return out
