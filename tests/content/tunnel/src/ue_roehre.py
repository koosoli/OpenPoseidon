"""Kleine begehbare Roehre aus den Teilen eines Hoehlen-Bausatzes (21.11.2026, MrDudeX).

Bausaetze wie das Fab-Paket "KHS - Billemotdonggul Lava Tube Pack" bringen Boden-, Wand- und Deckenstuecke ohne Karte;
jedes Stueck sitzt um seinen eigenen Ursprung. ue_objekte.py ruft plan() mit den Massen und Blickrichtungen aller Teile
auf und schreibt daraus ein Aufbau-Objekt <KLASSE>_Roehre: Boden der Laenge nach, links und rechts eine Wand mit der
Innenseite zur Roehre, oben Deckenstuecke mit der Unterseite nach unten. Die Engine kann Objekte nur um die Hochachse
drehen (setDir) -- Teile, die erst gekippt passen wuerden, nimmt die Auswahl deshalb nicht.

OP_UE_ROEHRE (ue2op --roehre, ue2op.ps1 ROEHRE=):
  1                                            Teile selbst waehlen
  boden=SM_A;wand=SM_B,SM_C;wand2=SM_F;decke=SM_D,SM_E;laenge=11   feste Wahl (fehlende Teile waehlt das Werkzeug
                                               selbst; wand2 = zweite Wandreihe darueber, links/rechts wie wand)

Raum (wie ue_objekte.py): Spiel-Koordinaten x Ost, y oben, z Nord; Ursprung jedes Teils = Grundflaechenmitte.
"""

import math

import numpy as np


def piece_info(P, N, size):
    """Dreiecke (n, 3, 3) eines Teils im Spielraum -> Masse und Blickrichtung (flaechengewichtete Normale)."""
    cr = np.cross(P[:, 1] - P[:, 0], P[:, 2] - P[:, 0])
    ar = np.linalg.norm(cr, axis=1) + 1e-12
    # Ausrichtung der Normalen aus den Ecken-Normalen (die Wicklung zeigt in ue_objekte.py in den Koerper)
    n = N.mean(1)
    n /= np.linalg.norm(n, axis=1, keepdims=True) + 1e-12
    A = ar.sum()
    net = (n * ar[:, None]).sum(0) / A
    return {"size": [float(x) for x in size], "net": [float(x) for x in net],
            "up": float(ar[n[:, 1] > 0.7].sum() / A), "dn": float(ar[n[:, 1] < -0.7].sum() / A)}


def _parse(spec):
    o = {}
    if spec and spec != "1":
        for part in spec.split(";"):
            if "=" in part:
                k, v = part.split("=", 1)
                o[k.strip().lower()] = [x.strip() for x in v.split(",") if x.strip()]
    return o


def _facing(info):
    """Blickrichtung waagerecht -> Winkel im Uhrzeigersinn von Nord (Vielfaches von 90), Staerke."""
    nx, nz = info["net"][0], info["net"][2]
    if abs(nx) >= abs(nz):
        return (90.0 if nx > 0 else 270.0), abs(nx)
    return (0.0 if nz > 0 else 180.0), abs(nz)


def _footprint(info, d):
    """waagerechte Ausdehnung (x, z) nach Drehung um d (Vielfache von 90)."""
    sx, _sy, sz = info["size"]
    return (sz, sx) if int(round(d / 90.0)) % 2 else (sx, sz)


def choose(infos, ntiles, spec):
    """Teile fuer Boden, Wand, Decke waehlen (oder die Vorgabe pruefen)."""
    o = _parse(spec)
    single = {n for n, k in ntiles.items() if k == 1}

    def ok(names):
        return [n for n in names if n in infos]

    boden = ok(o.get("boden", []))
    if not boden:
        c = [n for n in single if infos[n]["up"] > 0.75 and infos[n]["size"][1] < 1.0]
        c.sort(key=lambda n: -infos[n]["size"][0] * infos[n]["size"][2])
        boden = c[:1]
    wand = ok(o.get("wand", []))
    if not wand:
        c = [n for n in single if 2.5 <= infos[n]["size"][1] <= 5.0 and _facing(infos[n])[1] > 0.5 and infos[n]["up"] < 0.3]
        c.sort(key=lambda n: -max(infos[n]["size"][0], infos[n]["size"][2]) * infos[n]["size"][1])
        wand = c[:2]
    decke = ok(o.get("decke", []))
    if not decke:
        c = [n for n in single if infos[n]["dn"] > 0.4 and infos[n]["size"][1] < 1.6]
        c.sort(key=lambda n: -infos[n]["size"][0] * infos[n]["size"][2])
        decke = c[:2]
    laenge = float(o.get("laenge", ["0"])[0] or 0)
    return boden, wand, decke, laenge


def plan(infos, ntiles, spec):
    """-> ([(teil, x, y, z, richtung)], text). Roehre entlang Nord, Mitte im Ursprung, Unterkante y = 0."""
    boden, wand, decke, laenge = choose(infos, ntiles, spec)
    wand2 = [n for n in _parse(spec).get("wand2", []) if n in infos]
    if not (boden and wand and decke):
        return [], f"Roehre: keine passenden Teile (Boden {boden}, Wand {wand}, Decke {decke})"
    out = []
    # Boden: laengere waagerechte Seite quer (breiter Gang), abwechselnd 0/180 Grad
    b = infos[boden[0]]
    d0 = 0.0 if b["size"][0] >= b["size"][2] else 90.0
    W, step = _footprint(b, d0)
    n = max(1, math.ceil(laenge / step)) if laenge else 2
    L = n * step
    for i in range(n):
        name = boden[i % len(boden)]
        out.append((name, 0.0, 0.0, -L / 2 + step * (i + 0.5), d0 + (180.0 if i % 2 else 0.0)))
    # Waende: Innenseite zur Mitte, die lange Seite laeuft nach Nord; wand2 = zweite Reihe darueber (etwas weiter innen)
    def reihe(liste, y, inset):
        top = 99.0
        for side, target in ((-1, 90.0), (1, 270.0)):
            name = liste[0] if len(liste) == 1 else liste[(0 if side < 0 else 1) % len(liste)]
            w = infos[name]
            a, _ = _facing(w)
            d = (target - a) % 360.0
            fx, fz = _footprint(w, d)
            k = max(1, math.ceil((L - 0.5) / max(1.0, fz - 0.5)))
            x = side * (W / 2 + fx / 2 - min(0.8, fx / 2) - inset)
            for j in range(k):
                out.append((name, x, y, -L / 2 + (j + 0.5) * L / k, d))
            top = min(top, y + w["size"][1])
        return top
    hmin = reihe(wand, 0.0, 0.0)
    if wand2:
        hmin = reihe(wand2, round(0.45 * hmin, 2), 0.6)
    # Decke: Unterseite unten, quer ueber die Waende hinaus, 10 % Ueberlappung
    Wc = W + 1.0
    cy = max(2.4, hmin - (0.8 if wand2 else 0.7))
    cx = min(_footprint(infos[n], 0.0)[0] for n in decke)
    cz = min(_footprint(infos[n], 0.0)[1] for n in decke)
    nx = max(1, math.ceil(Wc / (cx * 0.9)))
    nz = max(1, math.ceil(L / (cz * 0.9)))
    k = 0
    for j in range(nz):
        for i in range(nx):
            name = decke[k % len(decke)]
            x = -Wc / 2 + (i + 0.5) * Wc / nx
            z = -L / 2 + (j + 0.5) * L / nz
            out.append((name, x, cy, z, 180.0 if (i + j) % 2 else 0.0))
            k += 1
    text = (f"Roehre: {L:.1f} m lang, {W:.1f} m breit, Decke ab {cy:.1f} m; Boden {','.join(boden)}, "
            f"Wand {','.join(wand)}{' + ' + ','.join(wand2) if wand2 else ''}, Decke {','.join(decke)} ({len(out)} Teile)")
    return out, text


def rot(x, z, d):
    """Versatz (x Ost, z Nord) um d Grad im Uhrzeigersinn drehen -- wie setDir und die Aufbau-Skripte."""
    c, s = math.cos(math.radians(d)), math.sin(math.radians(d))
    return x * c + z * s, -x * s + z * c


def sqs(cls_anchor, entries):
    """init-Skript des Roehren-Objekts. entries: [(klasse, x, y, z, richtung)] relativ zum Objekt (Richtung 0)."""
    L = [f"; {cls_anchor}: Roehre aus Bausatzteilen aufbauen (ue_roehre.py, MrDudeX). ERZEUGT.",
         "; Unterkante auf dem Gelaende unter dem Objekt, Richtung = getDir.",
         "_o = _this select 0", "~0.5", "_p = getPosASL _o", "_h = (_p select 2) - ((getPos _o) select 2)",
         "_d = getDir _o", "_c = cos _d", "_s = sin _d",
         '?(isNil "OP_UE_TEILE"): OP_UE_TEILE = []', "_teile = []"]
    for cls, x, y, z, d in entries:
        px = f"(_p select 0) + {x:.3f} * _c + {z:.3f} * _s"
        py = f"(_p select 1) - {x:.3f} * _s + {z:.3f} * _c"
        L += [f'_t = "{cls}" camCreate [{px}, {py}, 0]', f"_t setDir (_d + {d:.1f})",
              f"_t setPosASL [{px}, {py}, _h + {y:.3f}]", "_teile = _teile + [_t]", "~0.02"]
    L += ["OP_UE_TEILE = OP_UE_TEILE + _teile", "exit", ""]
    return "\r\n".join(L)
