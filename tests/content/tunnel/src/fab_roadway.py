"""Laufflaeche (Roadway) vereinfachen: Dreiecksuppe -> Hoehenraster -> zu Rechtecken zusammengefasst (MrDudeX, 13.11.).

Warum: Landscape::RoadSurfaceY prueft fuer jede Hoehenabfrage JEDE Roadway-Flaeche aller Objekte in der Naehe einzeln,
und die Wegplanung (OperField::CreateField) fragt das zweimal je Kollisionsquader jedes Objekts der Umgebung ab. Mit den
Unreal-Boeden als Roadway (bis 52 000 Dreiecke in der Halle, 209 000 in der Anlage) kostete eine Planung ~650 ms und
hielt das Spiel an (koll2, 13.11.: operPlan 162 ms je Schritt, 8,5 s Stillstand nach einem Marschbefehl an 10 Mann).

Verfahren: die Laufflaechen auf ein Raster g (0,25 m) abtasten, je Rasterpunkt die Ebenen (Hoehen mit mehr als lev_gap
Abstand), auch knapp ausserhalb einer Flaeche (grow), damit schmale Stege und Raender nicht wegfallen; je vier
Nachbarpunkte mit passender Ebene ein Viereck; Vierecke, deren Rasterhoehen auf einer Ebene liegen (tol), zu grossen
Rechtecken zusammenfassen. Stufen unter step (0,3 m) werden dabei zur Rampe -- wie der Roadway von OFP-Treppen.
Raster an Vielfachen von g ausgerichtet: benachbarte Zellen tasten dieselben Punkte ab, die Naht schliesst sich.
"""
import numpy as np


def raster(T, g=0.25, lev_gap=0.6, grow=0.0):
    """Dreiecke (n,3,3; x, y=hoch, z) -> {(ix, iz): [hoehen...]} je Rasterpunkt, mehrere Ebenen getrennt."""
    lo = np.floor(T[:, :, [0, 2]].min((0, 1)) / g) * g - 2 * g  # an Vielfachen von g: gleiche Punkte in allen Zellen
    cells = {}
    for t in T:
        a, b, c = t
        xs = t[:, 0]; zs = t[:, 2]
        i0 = int(np.ceil((xs.min() - grow - lo[0]) / g)); i1 = int(np.floor((xs.max() + grow - lo[0]) / g))
        k0 = int(np.ceil((zs.min() - grow - lo[1]) / g)); k1 = int(np.floor((zs.max() + grow - lo[1]) / g))
        if i1 < i0 or k1 < k0:
            continue
        ii, kk = np.meshgrid(np.arange(i0, i1 + 1), np.arange(k0, k1 + 1), indexing="ij")
        px = lo[0] + ii.ravel() * g; pz = lo[1] + kk.ravel() * g
        v0 = np.array([c[0] - a[0], c[2] - a[2]]); v1 = np.array([b[0] - a[0], b[2] - a[2]])
        v2x = px - a[0]; v2z = pz - a[2]
        d00 = v0 @ v0; d01 = v0 @ v1; d11 = v1 @ v1
        den = d00 * d11 - d01 * d01
        if abs(den) < 1e-12:
            continue
        d20 = v2x * v0[0] + v2z * v0[1]; d21 = v2x * v1[0] + v2z * v1[1]
        u = (d11 * d20 - d01 * d21) / den; w = (d00 * d21 - d01 * d20) / den
        ok = (u >= -1e-6) & (w >= -1e-6) & (u + w <= 1 + 1e-6)
        if grow > 0:  # auch Punkte knapp ausserhalb (Abstand zum Dreieck in XZ <= grow): Ebene fortgesetzt
            P2 = np.stack([px, pz], 1)
            dmin = np.full(len(px), 1e9)
            for p_, q_ in ((a, b), (b, c), (c, a)):
                e = np.array([q_[0] - p_[0], q_[2] - p_[2]]); L = e @ e
                tt = np.clip(((P2[:, 0] - p_[0]) * e[0] + (P2[:, 1] - p_[2]) * e[1]) / (L + 1e-12), 0, 1)
                dx = P2[:, 0] - (p_[0] + tt * e[0]); dz = P2[:, 1] - (p_[2] + tt * e[1])
                dmin = np.minimum(dmin, np.hypot(dx, dz))
            ok = ok | (dmin <= grow)
        y = a[1] + u * (c[1] - a[1]) + w * (b[1] - a[1])
        for i, k, yy in zip(ii.ravel()[ok], kk.ravel()[ok], y[ok]):
            cells.setdefault((int(i), int(k)), []).append(float(yy))
    # je Punkt: Ebenen = Hoehen-Haufen (Abstand > lev_gap), je Haufen die hoechste Hoehe (man steht oben)
    lev = {}
    for key, hs in cells.items():
        hs = sorted(hs)
        grp = [[hs[0]]]
        for h in hs[1:]:
            if h - grp[-1][-1] > lev_gap:
                grp.append([h])
            else:
                grp[-1].append(h)
        lev[key] = [max(g_) for g_ in grp]
    return lo, g, lev


def quads(lo, g, lev, step=0.35):
    """Je 2x2-Rasterpunkte mit passenden Ebenen ein Viereck. -> Liste (i, k, [y00, y10, y11, y01])."""
    out = []
    for (i, k), ys in lev.items():
        n1 = lev.get((i + 1, k)); n2 = lev.get((i + 1, k + 1)); n3 = lev.get((i, k + 1))
        if not (n1 and n2 and n3):
            continue
        for y in ys:
            c = [y]
            for n in (n1, n2, n3):
                d = [abs(v - y) for v in n]
                j = int(np.argmin(d))
                if d[j] > step:
                    c = None
                    break
                c.append(n[j])
            if c:
                out.append((i, k, c))
    return out


def merge(lo, g, qs, tol=0.03):
    """Vierecke zu groesseren Rechtecken zusammenfassen, solange alle Rasterhoehen auf der Ebene der Ecken liegen."""
    H = {}  # (i, k, ebene) -> Hoehen der Ecken
    by = {}
    for i, k, c in qs:
        by.setdefault((i, k), []).append(c)
    used = set()
    tris = []
    # einfache Gier-Zusammenfassung je Ebene: wir arbeiten auf dem Hoehenwert der Ecke (i,k) als Ebenen-Schluessel
    def h(i, k, ref):
        best = None
        for c in by.get((i, k), []):
            if best is None or abs(c[0] - ref) < abs(best[0] - ref):
                best = c
        return best
    keys = sorted(by.keys())
    for (i, k) in keys:
        for c in by[(i, k)]:
            if (i, k, round(c[0], 3)) in used:
                continue
            # Ebene aus dem Startviereck
            y00, y10, y11, y01 = c
            gx = (y10 - y00) / g; gz = (y01 - y00) / g
            def plane(ii, kk):
                return y00 + (ii - i) * g * gx + (kk - k) * g * gz
            def fits(ii, kk):
                q = h(ii, kk, plane(ii, kk))
                if q is None or (ii, kk, round(q[0], 3)) in used:
                    return False
                e = (abs(q[0] - plane(ii, kk)), abs(q[1] - plane(ii + 1, kk)), abs(q[2] - plane(ii + 1, kk + 1)), abs(q[3] - plane(ii, kk + 1)))
                return max(e) < tol
            w = 1
            while fits(i + w, k) and w < 64:
                w += 1
            d = 1
            while d < 64 and all(fits(i + x, k + d) for x in range(w)):
                d += 1
            for x in range(w):
                for z in range(d):
                    q = h(i + x, k + z, plane(i + x, k + z))
                    used.add((i + x, k + z, round(q[0], 3)))
            X0 = lo[0] + i * g; X1 = lo[0] + (i + w) * g; Z0 = lo[1] + k * g; Z1 = lo[1] + (k + d) * g
            p00 = (X0, plane(i, k), Z0); p10 = (X1, plane(i + w, k), Z0); p11 = (X1, plane(i + w, k + d), Z1); p01 = (X0, plane(i, k + d), Z1)
            tris.append((p00, p10, p11)); tris.append((p00, p11, p01))
    return np.array(tris)


def covered(T, R, tol=0.15):
    """Fuer jede Flaeche von T: liegt ueber/unter ihrem Mittelpunkt (in XZ) eine Flaeche von R hoechstens tol daneben?"""
    if len(R) == 0:
        return np.zeros(len(T), bool)
    c = T.mean(1)
    g = 1.0
    lo = np.floor(R[:, :, [0, 2]].min((0, 1)) / g) * g
    buckets = {}
    rx0 = np.floor((R[:, :, 0].min(1) - lo[0]) / g).astype(int); rx1 = np.floor((R[:, :, 0].max(1) - lo[0]) / g).astype(int)
    rz0 = np.floor((R[:, :, 2].min(1) - lo[1]) / g).astype(int); rz1 = np.floor((R[:, :, 2].max(1) - lo[1]) / g).astype(int)
    for k in range(len(R)):
        for i in range(rx0[k], rx1[k] + 1):
            for j in range(rz0[k], rz1[k] + 1):
                buckets.setdefault((i, j), []).append(k)
    out = np.zeros(len(T), bool)
    for n, p in enumerate(c):
        ks = buckets.get((int(np.floor((p[0] - lo[0]) / g)), int(np.floor((p[2] - lo[1]) / g))))
        if not ks:
            continue
        a, b, cc = R[ks, 0], R[ks, 1], R[ks, 2]
        v0 = (cc - a)[:, [0, 2]]; v1 = (b - a)[:, [0, 2]]; v2 = p[[0, 2]] - a[:, [0, 2]]
        d00 = (v0 * v0).sum(1); d01 = (v0 * v1).sum(1); d11 = (v1 * v1).sum(1)
        d20 = (v2 * v0).sum(1); d21 = (v2 * v1).sum(1)
        den = d00 * d11 - d01 * d01 + 1e-12
        u = (d11 * d20 - d01 * d21) / den; w = (d00 * d21 - d01 * d20) / den
        ok = (u >= -1e-6) & (w >= -1e-6) & (u + w <= 1 + 1e-6)
        if ok.any():
            y = a[ok, 1] + u[ok] * (cc[ok, 1] - a[ok, 1]) + w[ok] * (b[ok, 1] - a[ok, 1])
            out[n] = np.min(np.abs(y - p[1])) <= tol
    return out


def simplify(T, g=0.25, lev_gap=0.15, grow=0.25, step=0.3, tol=0.03, keep_tol=0.15, steep_ny=0.85):
    """Roadway-Dreiecke (n, 3, 3) -> vereinfachte Dreiecke (m, 3, 3).

    Nachtrag: jede steile Original-Flaeche (ny < steep_ny, ~32 Grad), die das Raster nicht wiedergibt (Mittelpunkt mehr
    als keep_tol daneben), kommt unveraendert dazu -- steile Flaechen (Treppenwangen, die unteren runden Tunnelwaende, bis 57 Grad
    absichtlich Roadway): dort liegen zwei Rasterpunkte mehr als step auseinander, die Flaeche fiel weg (steh1,
    13.11.: oberster Absatz des Treppenturms 0,5 m zu tief)."""
    T = np.asarray(T, np.float64)
    if len(T) == 0:
        return T
    lo, gg, lev = raster(T, g, lev_gap=lev_gap, grow=grow)
    r = merge(lo, gg, quads(lo, gg, lev, step=step), tol)
    if len(r) == 0:
        return T
    n = np.cross(T[:, 1] - T[:, 0], T[:, 2] - T[:, 0])
    ny = np.abs(n[:, 1]) / (np.linalg.norm(n, axis=1) + 1e-12)
    steep = np.where(ny < steep_ny)[0]
    if len(steep) == 0:
        return r
    miss = steep[~covered(T[steep], r, keep_tol)]
    return np.concatenate([r, T[miss]]) if len(miss) else r
