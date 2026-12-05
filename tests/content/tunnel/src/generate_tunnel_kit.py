"""OP Tunnel-Kit: ein eigenes, modulares Tunnelsystem fuer Open Poseidon (MrDudeX, 06.11.2026).

Komplett aus Code erzeugt (Quader, Rampen, prozedurale Betontexturen): keine fremden Modelle oder Texturen.
Dient als
  * eigener, frei verteilbarer Tunnelbaukasten (CC0-faehig, eigener Code),
  * Testfall fuer die Gelaendeloecher der Engine (TerrainHoles.cpp: terrain_hole, terrain_hole_hidden,
    terrain_hole_ceiling) mit KI-Einheiten,
  * Vorlage fuer die Funktions-LODs eines spaeter gekauften Tunnel-Assets: dessen Modelle ersetzen dann nur die
    sichtbaren LODs, Geometrie, Roadway, Pfade und Loecher kommen von hier (wie @OP_Tanks die Retail-LODs behaelt).

Teile (Ursprung = Gelaendehoehe ueber der Mitte, autocenter = 0; x rechts, y oben, z vorne):
  OP_TunnelStraight   gerades Stueck, 12 m
  OP_TunnelCross      Kreuzung 12 x 12 m
  OP_TunnelT          T-Stueck 12 x 12 m (Arme -z, +z, -x)
  OP_TunnelCorner     90-Grad-Ecke (Arme -z und +x)
  OP_TunnelEntrance   offene Rampe von der Oberflaeche (z = +10) hinunter zum Tunnelmund (z = -6)
  OP_TunnelCap        Abschlusswand fuer ein offenes Armende (Ursprung = Armende, die Wand liegt bei z = 0..0,5)

Licht (v2, 07.11.2026): Deckenleuchten (Gehaeuse in der sichtbaren LOD, Speicherpunkte lampa1..n). Das Licht selbst
setzt ein Skript aus dem Paket: [teil1, teil2, ...] exec "\\op_tunnelkit\\lights.sqs" (je Leuchte ein "#lightpoint",
an den Speicherpunkt gehaengt). Unter der Erde leuchten sie in Open Poseidon auch bei Tag (MrDudeX-Tunnel).

Masse: Boden 5 m unter dem Gelaende, lichte Hoehe 3,2 m, lichte Breite 4 m, Wand 0,4 m, Decke 0,6 m. Die Arme
enden bei +-6 m und passen aneinander (Tunnelmitte auf Mitte).

Loecher: die unterirdischen Teile haben verdeckte Loecher (terrain_hole_hidden*) mit Decke (terrain_hole_ceiling =
Oberkante der Tunneldecke, 1,2 m unter dem Gelaende): darueber traegt das Gelaende Menschen und Fahrzeuge wie
immer, darunter gilt das Tunnelinnere. Die Einfahrt hat ein sichtbares Loch (terrain_hole) ohne Decke: der
Einschnitt ist offen, Gelaender (Bruestung 1 m) halten Leute davon ab, hineinzufallen.

Dateiformat wie tests/content/sinkhole/tools/build_ug.py (im Spiel geprueft): MLOD SP3X; in Dateireihenfolge zeigt
cross(p1-p0, p2-p0) IN den Koerper hinein; Roadway-Flaechen zeigen nach unten.

    python generate_tunnel_kit.py --out <ordner>          # schreibt @OP_TunnelKit\\AddOns\\op_tunnelkit.pbo
    python generate_tunnel_kit.py --out <ordner> --plan    # zusaetzlich vorschau\\plan.png + Texturen
"""

import argparse
import json
import struct
import sys
from pathlib import Path

import numpy as np

try:  # Pillow nur fuer Texturen/Plan des eigenen Kits; im Fab-Modus (Blender) nicht noetig
    from PIL import Image, ImageDraw
except ImportError:
    Image = ImageDraw = None

sys.path.insert(0, str(Path(__file__).resolve().parent))
import paa_dxt5  # noqa: E402

PREFIX = "op_tunnelkit"
FL = -5.0      # Boden
CE = -1.8      # Unterkante Decke (lichte Hoehe 3,2 m)
RT = -1.2      # Oberkante Decke = terrain_hole_ceiling
HW = 2.0       # halbe lichte Breite
OW = 2.5       # halbe Aussenbreite (Wand 0,5 m: duennere Geometrie lassen schnelle Soldaten durch, PMC)
HL = 6.0       # halbe Stueck-Laenge
EXT = 0.25     # Ueberlappung der Loecher am Stueck-Ende (die Nachbarn decken sich so lueckenlos)
RW = 0.1       # Ueberstand des Roadways am Stueck-Ende
PAR = 1.0      # Bruestung der Einfahrt ueber Gelaende
SLAB = 0.3     # Bodenplatte (nur Feuergeometrie)
END = 5.9      # in-Punkte 0,1 m vor dem Stueckende: die in-Punkte zweier Nachbarn liegen 0,2 m auseinander
PH = 0.15      # Pfadnetz 0,1-0,2 m ueber dem Boden (BI-Wiki 0,1 m, PMC-Tutorial 0,2 m)
# Einfahrt
E_FOOT, E_TOP, E_END = -3.0, 9.0, 10.3

T_WALL, T_FLOOR, T_CEIL = (f"{PREFIX}\\tk_wall.paa", f"{PREFIX}\\tk_floor.paa", f"{PREFIX}\\tk_ceil.paa")
T_LAMP = f"{PREFIX}\\tk_lamp.paa"
LAMP_Y = CE - 0.35  # Speicherpunkt der Leuchte: unter dem Gehaeuse
LAMP_RGB = (1, 0.88, 0.7)  # warmweiss

RES_VISUAL = 1.0
RES_GEOMETRY = 1e13
RES_MEMORY = 1e15
RES_ROADWAY = 3e15
RES_PATHS = 4e15
RES_VIEWGEO = 6e15
RES_FIRE = 7e15


# ---- Grundbausteine (wie build_ug.py) ----------------------------------------------------------------------------

def cross(p):
    p = [np.array(q, float) for q in p]
    return np.cross(p[1] - p[0], p[2] - p[0])


def face_into(pts, into):
    """Polygon so ordnen, dass cross(p1-p0, p2-p0) in Richtung 'into' zeigt."""
    return list(pts) if np.dot(cross(pts), into) > 0 else list(pts)[::-1]


def quad(x0, x1, y0, y1, z0, z1, axis):
    if axis == "y":
        return [(x0, y0, z0), (x1, y0, z0), (x1, y0, z1), (x0, y0, z1)]
    if axis == "x":
        return [(x0, y0, z0), (x0, y1, z0), (x0, y1, z1), (x0, y0, z1)]
    return [(x0, y0, z0), (x1, y0, z0), (x1, y1, z0), (x0, y1, z0)]


def box_quads(x0, x1, y0, y1, z0, z1):
    """Die sechs Seiten eines Quaders, jeweils mit Blick in den Quader hinein geordnet."""
    c = np.array([(x0 + x1) / 2, (y0 + y1) / 2, (z0 + z1) / 2])
    out = []
    for q in (quad(x0, x1, y0, y0, z0, z1, "y"), quad(x0, x1, y1, y1, z0, z1, "y"), quad(x0, x0, y0, y1, z0, z1, "x"),
              quad(x1, x1, y0, y1, z0, z1, "x"), quad(x0, x1, y0, y1, z0, z0, "z"), quad(x0, x1, y0, y1, z1, z1, "z")):
        fc = np.mean(np.array(q), 0)
        out.append(face_into(q, c - fc))
    return out


class Lod:
    def __init__(self, res):
        self.res = res
        self.pts, self.idx, self.faces, self.sels, self.props = [], {}, [], {}, []
        self.mass = None

    def P(self, q):
        k = tuple(np.round(q, 4))
        if k not in self.idx:
            self.idx[k] = len(self.pts)
            self.pts.append(tuple(float(v) for v in q))
        return self.idx[k]

    def face(self, pts, sel=None, tex="", uv=None, nrm=None, uvs=None):
        """uv: Funktion (Punkt, Normale) -> (u, v); uvs/nrm: Werte je Ecke (Fab-Modelle aus Blender)."""
        ids = [self.P(q) for q in pts]
        self.faces.append((ids, tex, uv, nrm, uvs))
        if sel:
            s = self.sels.setdefault(sel, (set(), set()))
            s[0].update(ids)
            s[1].add(len(self.faces) - 1)
        return ids

    def point(self, q, sel):
        i = self.P(q)
        self.sels.setdefault(sel, (set(), set()))[0].add(i)

    def box(self, b, sel):
        for q in box_quads(*b):
            self.face(q, sel)

    def build(self):
        nrm, F = [], []
        for ids, tex, uvf, cn, cuv in self.faces:
            n = cross([self.pts[i] for i in ids])
            ln = np.linalg.norm(n)
            n = -n / ln if ln > 1e-9 else np.array([0, 1.0, 0])
            vs = []
            for k, i in enumerate(ids):
                nrm.append(tuple(float(v) for v in (cn[k] if cn is not None else n)))
                if cuv is not None:
                    u, v = cuv[k]
                else:
                    u, v = uvf(self.pts[i], n) if uvf else (0.0, 0.0)
                vs.append((i, len(nrm) - 1, float(u), float(v)))
            while len(vs) < 4:
                vs.append((0, 0, 0.0, 0.0))
            F.append((tex, len(ids), vs, 0))
        tags = []
        for name, (ps, fs) in self.sels.items():
            b = bytearray(len(self.pts) + len(F))
            for i in ps:
                b[i] = 1
            for i in fs:
                b[len(self.pts) + i] = 1
            tags.append((name, bytes(b)))
        if self.mass is not None:
            tags.append(("#Mass#", struct.pack("<%df" % len(self.pts), *([self.mass] * len(self.pts)))))
        for pn, pv in self.props:
            tags.append(("#Property#", pn.encode().ljust(64, b"\0") + pv.encode().ljust(64, b"\0")))
        tags.append(("#EndOfFile#", b""))
        return dict(pts=[(x, y, z, 0) for x, y, z in self.pts], nrm=nrm, faces=F, tags=tags, res=self.res)


def mlod_bytes(lods):
    out = bytearray(b"MLOD") + struct.pack("<II", 0x101, len(lods))
    for L in lods:
        out += b"SP3X" + struct.pack("<6i", 28, 0x100, len(L["pts"]), len(L["nrm"]), len(L["faces"]), 0)
        for x, y, z, f in L["pts"]:
            out += struct.pack("<3fi", x, y, z, f)
        for x, y, z in L["nrm"]:
            out += struct.pack("<3f", x, y, z)
        for tex, nv, vs, ff in L["faces"]:
            out += tex.encode("latin1")[:31].ljust(32, b"\0") + struct.pack("<i", nv)
            for a, b, c, e in vs:
                out += struct.pack("<2i2f", a, b, c, e)
            out += struct.pack("<i", ff)
        out += b"TAGG"
        for name, data in L["tags"]:
            out += name.encode("latin1").ljust(64, b"\0") + struct.pack("<i", len(data)) + data
        out += struct.pack("<f", L["res"])
    return bytes(out)


def pbo_bytes(prefix, files):
    def hdr(name, method, orig, ts, size):
        return name.encode() + b"\0" + struct.pack("<5I", method, orig, 0, ts, size)
    out = hdr("", 0x56657273, 0, 0, 0) + b"prefix\0" + prefix.encode() + b"\0" + b"\0"
    for name, data in files:
        out += hdr(name, 0, 0, 0, len(data))
    out += hdr("", 0, 0, 0, 0)
    for _, data in files:
        out += data
    return out


# ---- Teile als Daten -------------------------------------------------------------------------------------------

class Piece:
    """solids: Quader (x0,x1,y0,y1,z0,z1); floors: begehbare Polygone; wedges: (oben4, unten4) fuer Rampen;
    holes: (Polygon xz, sichtbar?); ceiling: y oder None; nodes/links/ins/poss: Hauspfade."""

    def __init__(self, cls, name, display):
        self.cls, self.name, self.display = cls, name, display
        self.solids, self.floors, self.wedges, self.holes = [], [], [], []
        self.ceiling = RT
        self.nodes, self.links, self.ins, self.poss = {}, [], [], []
        self.lamps = []  # Deckenleuchten: (x, z, entlang 'x' oder 'z')
        self.lamp_pts = None  # Fab-Modus: Leuchten aus der Quelle, [(x, y, z, (r, g, b)), ...] statt self.lamps

    def lamp_points(self):
        """Speicherpunkte lampa1..n: (x, y, z, Farbe)."""
        if self.lamp_pts is not None:
            return list(self.lamp_pts)
        return [(lx, LAMP_Y, lz, LAMP_RGB) for lx, lz, _ in self.lamps]

    def chain(self, *names):
        for a, b in zip(names[:-1], names[1:]):
            self.links.append((a, b))


def rect(x0, x1, z0, z1):
    return [(x0, z0), (x1, z0), (x1, z1), (x0, z1)]


def flat(x0, x1, z0, z1, y=FL):
    return quad(x0, x1, y, y, z0, z1, "y")


def straight():
    p = Piece("OP_TunnelStraight", "tunnel_straight", "Tunnel: gerade 12 m")
    p.solids += [(-OW, -HW, FL, CE, -HL, HL), (HW, OW, FL, CE, -HL, HL), (-OW, OW, CE, RT, -HL, HL)]
    p.floors.append(flat(-HW, HW, -HL - RW, HL + RW))
    p.holes.append((rect(-OW, OW, -HL - EXT, HL + EXT), False))
    p.nodes = {"in1": (0, FL, -END), "p1": (0, FL, -4.0), "p2": (0, FL, 0.0), "p3": (0, FL, 4.0), "in2": (0, FL, END)}
    p.chain("in1", "p1", "p2", "p3", "in2")
    p.ins, p.poss = ["in1", "in2"], ["p1", "p2", "p3"]
    p.lamps = [(0.0, -3.0, "z"), (0.0, 3.0, "z")]
    return p


def junction(arms, cls, name, display):
    """arms: Teilmenge von '-z', '+z', '-x', '+x'."""
    p = Piece(cls, name, display)
    p.solids.append((-HL, HL, CE, RT, -HL, HL))  # Decke ueber allem
    # Eckbloecke (massiver Fels/Beton zwischen den Armen), geschlossene Arme werden zu Wandbloecken
    xs = {"-x": (-HL, -HW), "+x": (HW, HL)}
    zs = {"-z": (-HL, -HW), "+z": (HW, HL)}
    for sx in ("-x", "+x"):
        for sz in ("-z", "+z"):
            p.solids.append((xs[sx][0], xs[sx][1], FL, CE, zs[sz][0], zs[sz][1]))
    if "-x" not in arms:
        p.solids.append((-OW, -HW, FL, CE, -HW, HW))
    if "+x" not in arms:
        p.solids.append((HW, OW, FL, CE, -HW, HW))
    if "-z" not in arms:
        p.solids.append((-HW, HW, FL, CE, -OW, -HW))
    if "+z" not in arms:
        p.solids.append((-HW, HW, FL, CE, HW, OW))
    zl = -HL - RW if "-z" in arms else -HW
    zh = HL + RW if "+z" in arms else HW
    p.floors.append(flat(-HW, HW, zl, zh))
    if "-x" in arms:
        p.floors.append(flat(-HL - RW, -HW, -HW, HW))
    if "+x" in arms:
        p.floors.append(flat(HW, HL + RW, -HW, HW))
    zl2 = -HL - EXT if "-z" in arms else -OW
    zh2 = HL + EXT if "+z" in arms else OW
    p.holes.append((rect(-OW, OW, zl2, zh2), False))
    if "-x" in arms or "+x" in arms:
        xl = -HL - EXT if "-x" in arms else -OW
        xh = HL + EXT if "+x" in arms else OW
        p.holes.append((rect(xl, xh, -OW, OW), False))
    p.nodes["c"] = (0, FL, 0.0)
    ends = {"-z": ((0, FL, -END), (0, FL, -3.5)), "+z": ((0, FL, END), (0, FL, 3.5)),
            "-x": ((-END, FL, 0), (-3.5, FL, 0)), "+x": ((END, FL, 0), (3.5, FL, 0))}
    for k, arm in enumerate(arms, 1):
        p.nodes[f"in{k}"], p.nodes[f"p{k}"] = ends[arm]
        p.chain(f"in{k}", f"p{k}", "c")
        p.ins.append(f"in{k}")
        p.poss.append(f"p{k}")
    p.poss.append("c")
    p.lamps = [(0.0, 0.0, "z")]
    return p


def corner():
    p = Piece("OP_TunnelCorner", "tunnel_corner", "Tunnel: Ecke 90 Grad")
    p.solids += [(-OW, -HW, FL, CE, -HL, OW),      # Aussenwand links
                 (-HW, HL, FL, CE, HW, OW),        # Aussenwand hinten
                 (HW, HL, FL, CE, -HL, -HW),       # Innenecke
                 (-OW, HL, CE, RT, -HL, OW)]       # Decke
    p.floors += [flat(-HW, HW, -HL - RW, HW), flat(HW, HL + RW, -HW, HW)]
    p.holes += [(rect(-OW, OW, -HL - EXT, OW), False), (rect(-OW, HL + EXT, -OW, OW), False)]
    p.nodes = {"in1": (0, FL, -END), "p1": (0, FL, -3.0), "c": (0, FL, 0.0), "p2": (3.0, FL, 0), "in2": (END, FL, 0)}
    p.chain("in1", "p1", "c", "p2", "in2")
    p.ins, p.poss = ["in1", "in2"], ["p1", "c", "p2"]
    p.lamps = [(0.0, 0.0, "z")]
    return p


def entrance():
    p = Piece("OP_TunnelEntrance", "tunnel_entrance", "Tunnel: Einfahrt (Rampe)")
    p.ceiling = None  # offener Einschnitt: das Loch gilt in voller Hoehe
    p.solids += [(-OW, -HW, FL, PAR, -HL, E_TOP), (HW, OW, FL, PAR, -HL, E_TOP),   # Stuetzwaende mit Bruestung
                 (-OW, OW, CE, PAR, -HL, -HL + 0.4)]                              # Stirnwand ueber dem Tunnelmund
    ramp = [(-HW, FL, E_FOOT), (HW, FL, E_FOOT), (HW, 0.0, E_TOP), (-HW, 0.0, E_TOP)]
    p.floors += [flat(-HW, HW, -HL - RW, E_FOOT), ramp, flat(-OW, OW, E_TOP, E_END, y=0.0)]
    B = FL - SLAB
    p.wedges.append((ramp, [(-HW, B, E_FOOT), (HW, B, E_FOOT), (HW, B, E_TOP), (-HW, B, E_TOP)]))
    p.holes.append((rect(-OW, OW, -HL - EXT, E_TOP), True))
    p.nodes = {"in1": (0, 0.0, 10.0), "top": (0, 0.0, 9.3), "foot": (0, FL, -2.6), "bot": (0, FL, -4.5),
               "in2": (0, FL, -END)}
    p.chain("in1", "top", "foot", "bot", "in2")
    # Pos1 = unten am Tunnelmund, Pos2 = oben an der Rampe (der Test liest daraus die Lage im Spiel)
    p.ins, p.poss = ["in1", "in2"], ["bot", "top"]
    p.lamps = [(0.0, -HL + 0.2, "x")]  # unter der Stirnwand ueber dem Tunnelmund
    return p


def cap():
    """Abschlusswand fuer ein offenes Armende (Kreuzung, T, gerades Stueck am Netzende). Ursprung = Mitte des Armendes
    auf Gelaendehoehe, +z zeigt vom Tunnel weg: setDir so waehlen, dass +z nach aussen zeigt."""
    p = Piece("OP_TunnelCap", "tunnel_cap", "Tunnel: Abschlusswand")
    p.ceiling = None
    p.solids.append((-OW, OW, FL - SLAB, RT, 0.0, 0.5))
    return p


def pieces():
    return [straight(),
            junction(["-z", "+z", "-x", "+x"], "OP_TunnelCross", "tunnel_cross", "Tunnel: Kreuzung"),
            junction(["-z", "+z", "-x"], "OP_TunnelT", "tunnel_t", "Tunnel: T-Stueck"),
            corner(), entrance(), cap()]


# ---- Modell schreiben ------------------------------------------------------------------------------------------

def pick(q):
    """Textur und UV-Abbildung einer sichtbaren Flaeche."""
    q = np.asarray(q, float)
    n = cross(q)
    n = n / (np.linalg.norm(n) + 1e-9)
    y = q[:, 1].mean()
    if abs(n[1]) < 0.7:   # Wand: u entlang der Wand, v nach Hoehe (v = 0 am Boden)
        along = 2 if abs(n[0]) > abs(n[2]) else 0
        return T_WALL, (lambda p, nn, a=along: (p[a] / 4.0, -(p[1] - FL) / 4.0 + 1.0))
    if abs(n[1]) < 0.99 or y <= FL + 0.01 or y >= -0.01:  # Rampen, Boeden, Bruestungskronen
        return (T_FLOOR if y < -0.01 or abs(n[1]) < 0.99 else T_WALL), (lambda p, nn: (p[0] / 4.0, p[2] / 4.0))
    return T_CEIL, (lambda p, nn: (p[0] / 4.0, p[2] / 4.0))


def build_piece(p, visual=None, tex_prefix=PREFIX):
    """visual: None (eigene Betonoptik) oder dict(pos (T,3,3), nrm (T,3,3), uv (T,3,2), mat (T,), tex [Pfade]) im
    Modellraum dieses Teils -- die sichtbare LOD eines anderen Modells (Fab-Modus); alle Funktions-LODs bleiben.
    tex_prefix: Ordner der eigenen Betontexturen (das Fab-Paket bringt sie fuer Teile ohne Fab-Modell selbst mit)."""

    def own(tex):
        return tex.replace(PREFIX + "\\", tex_prefix + "\\", 1)
    lods = []
    # sichtbar: alle Quaderseiten (Normale nach aussen) und Boeden (Normale nach oben), EINSEITIG. v1 zeichnete jede
    # Flaeche zweimal mit entgegengesetzter Wicklung: die Rueckseite (Normale weg vom Licht, also schwarz) lag in
    # derselben Tiefe und kaempfte um jedes Pixel -- das Flackern und die schwarzen Streifen im Test des Eigentuemers
    # (07.11.2026). Vergrabene Seiten (Oberseite der Decke unter dem Gelaende) bleiben weg.
    v = Lod(RES_VISUAL)
    up = np.array([0, 1.0, 0])

    def vis(q):
        tex, uvf = pick(q)
        v.face(q, tex=own(tex), uv=uvf)
    if visual is None:
        for b in p.solids:
            for q in box_quads(*b):
                ys = [c[1] for c in q]
                if min(ys) >= RT - 1e-6 and max(ys) <= RT + 1e-6 and p.ceiling is not None:
                    continue  # Deckenoberseite liegt im Boden
                vis(q)
        for q in p.floors:
            vis(face_into(q, -up))  # Normale nach oben
        for lx, lz, along in p.lamps:  # Leuchtengehaeuse an der Decke (nur eigene Optik: ein Fab-Modell bringt seine mit)
            hx, hz = (0.6, 0.15) if along == "x" else (0.15, 0.6)
            for q in box_quads(lx - hx, lx + hx, CE - 0.12, CE, lz - hz, lz + hz):
                if min(c[1] for c in q) >= CE - 1e-6:
                    continue  # Oberseite liegt an der Decke
                v.face(q, tex=own(T_LAMP), uv=lambda pt, nn: (0.5 + pt[0] * 0.5, 0.5 + pt[2] * 0.5))
    else:
        for t in range(len(visual["mat"])):
            v.face([tuple(c) for c in visual["pos"][t]], tex=visual["tex"][int(visual["mat"][t])],
                   nrm=[tuple(c) for c in visual["nrm"][t]], uvs=[tuple(c) for c in visual["uv"][t]])
    v.props.append(("lodnoshadow", "1"))
    lods.append(v.build())
    # Geometrie: die Quader (kein Boden: den traegt das Roadway)
    g = Lod(RES_GEOMETRY)
    g.mass = 5000.0
    for k, b in enumerate(p.solids, 1):
        g.box(b, "Component%02d" % k)
    g.props += [("autocenter", "0"), ("class", "house"), ("dammage", "no"),
                ("map", "bunker" if p.ceiling is None else "hide")]
    lods.append(g.build())
    # Memory: Loecher, Decke
    m = Lod(RES_MEMORY)
    nv, nh = 0, 0
    for poly, visible in p.holes:
        if visible:
            name = "terrain_hole" if nv == 0 else "terrain_hole%d" % nv
            nv += 1
        else:
            name = "terrain_hole_hidden" if nh == 0 else "terrain_hole_hidden%d" % nh
            nh += 1
        for x, z in poly:
            m.point((x, 0.0, z), name)
    if p.ceiling is not None:
        m.point((0.0, p.ceiling, 0.0), "terrain_hole_ceiling")
    for k, (lx, ly, lz, _) in enumerate(p.lamp_points(), 1):
        m.point((lx, ly, lz), "lampa%d" % k)
    lods.append(m.build())
    # Roadway (Normalen nach unten)
    r = Lod(RES_ROADWAY)
    down = np.array([0, -1.0, 0])
    for q in p.floors:
        r.face(face_into(q, down))
    lods.append(r.build())
    # Pfade (die Abschlusswand hat keine)
    pl = Lod(RES_PATHS)
    for a, b in p.links:
        A, B = np.array(p.nodes[a], float) + [0, PH, 0], np.array(p.nodes[b], float) + [0, PH, 0]
        d = B - A
        side = np.cross(d, [0, 1.0, 0])
        side = side / (np.linalg.norm(side) + 1e-9) * 0.25
        pl.face(face_into([tuple(A), tuple(B), tuple(B + side)], down))
    for k, n in enumerate(p.ins, 1):
        pl.point(np.array(p.nodes[n], float) + [0, PH, 0], "in%d" % k)
    for k, n in enumerate(p.poss, 1):
        pl.point(np.array(p.nodes[n], float) + [0, PH, 0], "pos%d" % k)
    if p.links:
        lods.append(pl.build())
    # Sichtgeometrie (KI-Sicht) = die Quader
    vg = Lod(RES_VIEWGEO)
    for k, b in enumerate(p.solids, 1):
        vg.box(b, "Component%02d" % k)
    lods.append(vg.build())
    # Feuergeometrie: Quader + Bodenplatten + Keile unter Rampen
    f = Lod(RES_FIRE)
    f.mass = 5000.0
    k = 0
    for b in p.solids:
        k += 1
        f.box(b, "Component%02d" % k)
    for q in p.floors:
        a = np.array(q)
        if np.ptp(a[:, 1]) < 1e-6:
            k += 1
            f.box((a[:, 0].min(), a[:, 0].max(), a[0, 1] - SLAB, a[0, 1], a[:, 2].min(), a[:, 2].max()),
                  "Component%02d" % k)
    for top, bot in p.wedges:
        k += 1
        sel = "Component%02d" % k
        w = list(top) + list(bot)
        c = np.mean(np.array(w), 0)
        for q in ([w[0], w[1], w[2], w[3]], [w[4], w[5], w[6], w[7]], [w[0], w[1], w[5], w[4]],
                  [w[3], w[2], w[6], w[7]], [w[0], w[3], w[7], w[4]], [w[1], w[2], w[6], w[5]]):
            fc = np.mean(np.array(q), 0)
            f.face(face_into(q, c - fc), sel)
    lods.append(f.build())
    return mlod_bytes(lods)


# ---- Texturen --------------------------------------------------------------------------------------------------

def noise(n, cells, rng):
    g = rng.random((cells, cells))
    y = np.arange(n) * cells / n
    y0 = np.floor(y).astype(int)
    fy = y - y0
    fy = fy * fy * (3 - 2 * fy)
    a = g[y0 % cells][:, y0 % cells]
    b = g[y0 % cells][:, (y0 + 1) % cells]
    c = g[(y0 + 1) % cells][:, y0 % cells]
    d = g[(y0 + 1) % cells][:, (y0 + 1) % cells]
    fx, fz = fy[None, :], fy[:, None]
    return a * (1 - fx) * (1 - fz) + b * fx * (1 - fz) + c * (1 - fx) * fz + d * fx * fz


def fbm(n, seed, base=4, octaves=6):
    rng = np.random.default_rng(seed)
    out, amp, tot = np.zeros((n, n)), 1.0, 0.0
    for o in range(octaves):
        cells = base * 2 ** o
        if cells > n // 2:
            break
        out += amp * noise(n, cells, rng)
        tot += amp
        amp *= 0.55
    out /= tot
    return (out - out.min()) / (np.ptp(out) + 1e-9)


def concrete(n, seed, base_rgb, seams, stain=0.0):
    h = fbm(n, seed)
    grain = fbm(n, seed + 11, base=32, octaves=3)
    shade = 0.82 + 0.25 * h + 0.08 * (grain - 0.5)
    img = np.asarray(base_rgb, float)[None, None, :] * shade[..., None]
    if seams:  # Schalungsfugen alle 1 m (Textur = 4 m), weich: harte 2-Pixel-Linien flimmerten unter flachem Winkel
        t = np.arange(n)
        per = n // 4
        d = np.minimum(t % per, per - t % per).astype(float)
        line = np.exp(-(d / 2.5) ** 2)
        img *= (1 - 0.22 * np.maximum(line[None, :], line[:, None] * (seams > 1)))[..., None]
    if stain:  # Feuchteflecken unten an der Wand (v = 1 am Boden)
        v = (np.arange(n) / n)[:, None]
        img *= (1 - stain * np.clip((v - 0.75) * 4, 0, 1) * (0.6 + 0.4 * fbm(n, seed + 3)))[..., None]
    return np.clip(img, 0, 255).astype(np.uint8)


def lamp_texture(n=64):
    """Leuchte: warmweisse Streuscheibe mit dunklem Rahmen."""
    t = np.arange(n)
    edge = np.minimum(np.minimum(t[None, :], t[:, None]), np.minimum(n - 1 - t[None, :], n - 1 - t[:, None]))
    img = np.where((edge < 4)[..., None], np.array([70, 70, 72], float), np.array([255, 244, 215], float))
    return img.astype(np.uint8)


def textures_own():
    """Die eigenen Betontexturen als RGB-Felder (uint8 HxWx3); ohne Pillow, damit sie auch in Blender entstehen."""
    return {"tk_wall.paa": concrete(512, 5, (150, 148, 140), 1, stain=0.35),
            "tk_floor.paa": concrete(512, 9, (112, 110, 104), 2),
            "tk_ceil.paa": concrete(512, 13, (128, 126, 120), 1),
            "tk_lamp.paa": lamp_texture()}


# ---- Konfiguration ---------------------------------------------------------------------------------------------

def lights_sqs(ps, prefix=PREFIX):
    """Skript, das die Deckenleuchten einschaltet: je Teil-Klasse die Zahl der Speicherpunkte lampa1..n und ihre Farbe
    (eigenes Kit: warmweiss; Fab-Paket: die Farben der Lichter aus der Quelle). CWA-SQS, eine Anweisung je Zeile."""
    def num(v):
        return f"{v:.3g}"
    table = []
    for p in ps:
        pts = p.lamp_points()
        if not pts:
            continue
        cols = ", ".join("[" + ", ".join(num(c) for c in col) + "]" for _, _, _, col in pts)
        table.append(f'?(_t == "{p.cls}"): _n = {len(pts)}')
        table.append(f'?(_t == "{p.cls}"): _cs = [{cols}]')
    body = "\n".join(table)
    return f"""; OP Tunnel-Kit: Deckenleuchten einschalten (generate_tunnel_kit.py, MrDudeX). ERZEUGT.
; Aufruf: [teil1, teil2, ...] exec "\\{prefix}\\lights.sqs"
; Je Leuchte (Speicherpunkte lampa1..n) ein "#lightpoint", an das Teil gehaengt. Die Lichter stehen danach in der
; globalen Liste OP_TK_LAMPS (z. B. zum Ausschalten: {{_x setLightBrightness 0}} forEach OP_TK_LAMPS).
; Unter der Erde leuchten die Lampen in Open Poseidon auch bei Tag (MrDudeX-Tunnel); an der Oberflaeche nur nachts.
_b = 0.07
OP_TK_LAMPS = []
_i = 0
#teil
?(_i >= count _this): exit
_o = _this select _i
_i = _i + 1
_t = typeOf _o
_n = 0
_cs = []
{body}
_k = 1
#lampe
?(_k > _n): goto "teil"
_c = _cs select (_k - 1)
_l = "#lightpoint" createVehicle (getPos _o)
_l setLightColor _c
_l setLightAmbient [(_c select 0) * 0.25, (_c select 1) * 0.25, (_c select 2) * 0.25]
_l setLightBrightness _b
_l lightAttachObject [_o, format ["lampa%1", _k]]
OP_TK_LAMPS = OP_TK_LAMPS + [_l]
_k = _k + 1
goto "lampe"
"""


def config(ps, prefix=PREFIX, vclass="OP_Tunnel", vclass_name="Tunnel (OP)", header=""):
    units = ", ".join(f'"{p.cls}"' for p in ps)
    classes = "".join(f"""
\tclass {p.cls}: House
\t{{
\t\tscope = 2;
\t\tmodel = "\\{prefix}\\{p.name}";
\t\tdisplayName = "{p.display}";
\t\tvehicleClass = "{vclass}";
\t\tarmor = 100000;
\t\tdestrType = "DestructNo";
\t}};""" for p in ps)
    return f"""// OP Tunnel-Kit (generate_tunnel_kit.py, MrDudeX): eigener modularer Tunnel fuer die Gelaendeloecher der Engine.
// ERZEUGT -- den Generator aendern, nicht diese Datei.{header}
class CfgPatches
{{
\tclass {prefix}
\t{{
\t\tunits[] = {{{units}}};
\t\tweapons[] = {{}};
\t\trequiredVersion = 1.3;
\t}};
}};
class CfgVehicleClasses
{{
\tclass {vclass}
\t{{
\t\tdisplayName = "{vclass_name}";
\t}};
}};
class CfgVehicles
{{
\tclass All {{}};
\tclass Static: All {{}};
\tclass Building: Static {{}};
\tclass NonStrategic: Building {{}};
\tclass House: NonStrategic {{}};{classes}
}};
"""


FAB_PREFIX = "op_tunfab"

LICENSE_FAB = """{url}
"""  # Lizenztext folgt spaeter (Eigentuemer, 08.11.2026); bis dahin nur der Fab-Link


def build_fab_stage(visuals, textures, stage, credit, lamps=None):
    """Fab-Modus: die eigenen Teile mit den sichtbaren LODs eines gekauften Modells. Schreibt MLODs, PAAs,
    config.cpp, lights.sqs und LICENSE-FAB.md nach stage; das Umwandeln in ODOL und Packen macht 'Fab-Paket
    bauen.cmd'. Das Paket ist vollstaendig: ein Teil, dem kein Fab-Modell angehaengt ist (z. B. Abschlusswand oder
    Einfahrt, die das Asset nicht hat), bekommt die eigene Betonoptik, und deren Texturen liegen mit im Paket.
    visuals: {teilname: dict(pos, nrm, uv, mat, tex)}  (tex = kurze Texturnamen ohne Endung)
    textures: {kurzname: (rgba uint8 HxWx4, nohq uint8 HxWx4 oder None)}
    lamps: {teilname: [(x, y, z, (r, g, b)), ...]}  Lichter aus der Quelle (sonst die Leuchtenorte des Kits)
    Gibt (Klassen, Teile mit eigener Optik) zurueck."""
    stage = Path(stage)
    stage.mkdir(parents=True, exist_ok=True)
    lamps = lamps or {}
    ps, files, own_look = [], [], []
    for p in pieces():
        vis = visuals.get(p.name)
        p.cls = p.cls.replace("OP_Tunnel", "OP_TunnelFab")
        p.display = p.display.replace("Tunnel:", "Tunnel (Fab):")
        if p.name in lamps:
            p.lamp_pts = [tuple(l) for l in lamps[p.name]]
        if vis is not None:
            vis = dict(vis)
            vis["tex"] = [f"{FAB_PREFIX}\\{t}.paa" for t in vis["tex"]]
        else:
            own_look.append(p.name)
        files.append(p.name + ".p3d")
        (stage / (p.name + ".p3d")).write_bytes(build_piece(p, vis, FAB_PREFIX))
        ps.append(p)
    for name, (rgba, nohq) in textures.items():
        (stage / f"{name}.paa").write_bytes(paa_dxt5.paa_bytes(rgba))
        files.append(f"{name}.paa")
        if nohq is not None:
            (stage / f"{name}_nohq.paa").write_bytes(paa_dxt5.paa_bytes(nohq))
            files.append(f"{name}_nohq.paa")
    if own_look:
        for name, img in textures_own().items():
            (stage / name).write_bytes(paa_dxt5.paa_bytes(img))
            files.append(name)
    hdr = "\n// Sichtbare Modelle: " + credit.get("url", "")
    (stage / "config.cpp").write_text(config(ps, FAB_PREFIX, "OP_TunnelFab", "Tunnel (Fab)", hdr), newline="\n")
    (stage / "lights.sqs").write_text(lights_sqs(ps, FAB_PREFIX), newline="\r\n")
    (stage / "LICENSE-FAB.md").write_text(LICENSE_FAB.format(**credit), newline="\n")
    (stage / "stage.json").write_text(json.dumps({"prefix": FAB_PREFIX, "models": [p.name for p in ps],
                                                  "own_look": own_look,
                                                  "files": ["config.cpp", "lights.sqs", "LICENSE-FAB.md"] + files},
                                                 indent=1))
    return [p.cls for p in ps], own_look


def plan(ps, path):
    """Draufsicht: Waende grau, Boeden hell, verdeckte Loecher blau gestrichelt, sichtbare rot, Pfade gruen."""
    S, M = 18, 12
    img = Image.new("RGB", (len(ps) * (S * 22 + M), S * 22 + 40), "white")
    d = ImageDraw.Draw(img)
    for i, p in enumerate(ps):
        ox, oz = i * (S * 22 + M) + S * 11, S * 11 + 20

        def P(x, z):
            return (ox + x * S, oz - z * S)
        for q in p.floors:
            d.polygon([P(c[0], c[2]) for c in q], fill=(225, 225, 210))
        for b in p.solids:
            if b[3] <= CE + 1e-6 or b[2] < CE - 1e-6:
                if not (abs(b[2] - CE) < 1e-6 and abs(b[3] - RT) < 1e-6):
                    d.rectangle([P(b[0], b[5]), P(b[1], b[4])], fill=(120, 120, 120))
        for poly, visible in p.holes:
            pts = [P(x, z) for x, z in poly] + [P(*poly[0])]
            d.line(pts, fill=(220, 0, 0) if visible else (0, 60, 220), width=2)
        for a, b in p.links:
            d.line([P(p.nodes[a][0], p.nodes[a][2]), P(p.nodes[b][0], p.nodes[b][2])], fill=(0, 150, 0), width=2)
        d.text((ox - S * 10, 4), p.cls, fill="black")
    img.save(path)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--out", type=Path, required=True)
    ap.add_argument("--plan", action="store_true")
    args = ap.parse_args()
    ps = pieces()
    files = [("config.cpp", config(ps).encode("ascii")),
             ("lights.sqs", lights_sqs(ps).replace("\n", "\r\n").encode("ascii"))]
    for p in ps:
        files.append((p.name + ".p3d", build_piece(p)))
    for name, img in textures_own().items():
        files.append((name, paa_dxt5.paa_bytes(img)))
        if args.plan:
            (args.out / "vorschau").mkdir(parents=True, exist_ok=True)
            Image.fromarray(img).save(args.out / "vorschau" / name.replace(".paa", ".png"))
    addons = args.out / "@OP_TunnelKit" / "AddOns"
    addons.mkdir(parents=True, exist_ok=True)
    (addons / f"{PREFIX}.pbo").write_bytes(pbo_bytes(PREFIX, files))
    for name, data in files:
        print(f"  {name:24s} {len(data):8d} Bytes")
    if args.plan:
        plan(ps, args.out / "vorschau" / "plan.png")
    print(f"geschrieben: {addons / (PREFIX + '.pbo')}")


if __name__ == "__main__":
    main()
