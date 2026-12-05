"""Fab "Underground Tunnel" (MacKenzie Shirk): die Demo-Karte des Pakets 1:1 als Open-Poseidon-Objekte (MrDudeX, 09.11.2026).

Eingabe: der Unreal-Export (ue_export_tunnel.py: layout.json, meshes.json, materials.json), die Modelle als npz
(fab_extract.py, Blender liest die FBX) und die Texturen (2K, PNG/JPG). Kein Fab-Inhalt liegt in git -- nur dieses Skript.

Aufbau:
  * Die Karte wird in Zellen zu 16 x 16 m geschnitten (Dreiecke nach ihrem Mittelpunkt). Jede Zelle ist ein Haus-Objekt
    OP_FabTunnel_<i>_<j>; ihr Ursprung liegt auf Gelaendehoehe ueber der Zellmitte. Sichtbare LODs haben hoechstens
    30000 Ecken (ODOL v7: 16-Bit-Indizes) -- was mehr hat, kommt in Teilobjekte _b, _c, ... (nur Optik).
  * Sichtbar: alle Fab-Modelle an ihrem Platz, mit ihren Texturen. Farbton, Verdeckung (AO aus ORM) sind in die Farbkarte
    eingerechnet, Normalenkarten als _nohq. Zwei-Schicht-Materialien (Ziegel/Putz) waehlen die Schicht je Dreieck nach
    der Vertexfarbe (Alpha), wie Unreal sie mischt.
  * Funktions-LODs werden aus der Geometrie erzeugt: Roadway aus begehbaren Flaechen (Normale nach oben), Geometrie /
    Sicht / Feuer aus einem 0,5-m-Voxelgitter der Waende und Gegenstaende (zu Quadern zusammengefasst), verdeckte
    Gelaendeloecher je Zelle mit Decke, ein sichtbares rundes Loch ueber dem Schacht der Halle, Leuchten (lampa) aus den
    45 Lichtern der Karte, KI-Wege auf einem 2-m-Raster mit in-Punkten an den Zellgrenzen.
  * Die Oberkante des Schachtrings (Unreal z = 36) liegt auf Gelaendehoehe: die Tunnel liegen ~38 m tief, Treppe und
    Aufzug fuehren vom Schacht nach oben.
Aufruf:  python fab_demo.py <ue-export> <npz-ordner> <textur-ordner> <stage>
Danach:  stage enthaelt MLODs, PAAs, config.cpp, aufbau.sqs, lights.sqs, LICENSE-FAB.md und op_tunfab.pbo (MLOD, zum
         Ausprobieren). Fuer die Weitergabe: 'Fab-Paket bauen' (ODOL, PoseidonTools).
"""
import json
import math
from collections import Counter
import os
import struct
import sys
from collections import defaultdict
from pathlib import Path

import numpy as np
from PIL import Image

sys.path.insert(0, str(Path(__file__).resolve().parent))
import generate_tunnel_kit as kit
import fab_roadway  # noqa: E402
import paa_dxt5  # noqa: E402

# 15.11. (ue2op.py, andere Pakete als der Tunnel): Praefix, Klassen und Lizenzmarke umschaltbar; Standard = Tunnel
PREFIX = os.environ.get("OP_FAB_PREFIX", "op_tunfab")
CLS = os.environ.get("OP_FAB_CLS", "OP_FabTunnel")
SCALE = float(os.environ.get("OP_FAB_SCALE", "1.2"))  # 11.11., Eigentuemer: "der Soldat wirkt wie ein 2-m-Mensch",
# Treppen und Gaenge zu eng. Das Original ist echt 1:1 (Tuer 2,0 m, Treppe 2,1 m breit); OFP-Gebaeude sind gegenueber
# dem Soldaten grosszuegiger. 1,2: Tueren 2,4 m, Treppen 2,5 m, Bahntunnel ~5,3 m. Alles (Optik, Kollision, Lichter,
# Wege, Schacht) skaliert mit; CELL auch, damit Zellen und Klassennamen gleich bleiben (lights.sqs der Licht-Sitzung).
CELL = 16.0 * SCALE
VOX = 0.5
MAX_VERTS = 30000
SKIP = {"SM_Skydome01a", "SM_Skydome01a_Blocker", "SM_WaterPlane01a_dense", "Plane"}
# begehbar (Roadway, Fussboden der Wege)
WALK = ("SM_Tunnel0", "SM_Junction01a", "SM_Junction01_Platform01a", "SM_ElevatorStairCase01a", "SM_ConcreteStair",
        "SM_Tunnel01a_Track", "SM_Track_Junction", "SM_Elevator01a", "SM_MetalGrate", "SM_ElevatorShaft01a_base")
NOT_WALK = ("Rail", "Roof", "Gate", "Wires")
# keine Kollision (duenn, flach oder ueber Kopf ohne Belang)
NO_SOLID = ("Decal", "UEWater", "Wire", "DebrisPile", "bracket", "Bracket", "ChainLink", "Sign", "SM_Light", "Track", "StairCase01a_",
            "ConcreteStair", "Elevatorshaft01a_Wireframe", "Paintcan", "OilBottle", "Bucket", "GasCan", "Cinderblock",
            "WoodBoard", "Signal", "Pipe0", "PipeSet", "_joint", "MetalCap", "Toolbox",
            "SM_Ladder", "Elevator01a_Gate")  # Leitern: man steigt (ladders[]); Gitter: steht offen
SOLID_KEEP = ("Railing", "StairCaseRail", "StairRail", "StairFrame")
# grosse Schalen (Waende, Decken, Boeden): Kollision als Voxel hinter der Flaeche; alles andere je Stueck ein Quader
ENV = ("SM_Tunnel0", "SM_Junction01a", "SM_ElevatorShaft01a_base", "SM_ElevatorShaft01a_mid")
SHADOW_R = 30.0  # Zellen weiter als das vom Schacht werfen keinen Schatten (dort scheint keine Sonne hin)
OBB_MIN = 0.08   # kleinere Stuecke (Schrauben, Laschen) bekommen keine Kollision
# Leuchten: die Fab-Bilder sind ~3x dunkler als unser Tunnel war (mittlere Helligkeit 35-45 gegen 95-130 von 255,
# 09.11.). Unreal: gebackenes Licht, enge Lichtkegel, kaum Streulicht. Zusatz-Umgebungslicht machte alles flach.
# TUNNEL-OPTIK (11.11.): Lichtstaerke physikalisch umgerechnet (siehe light_candela / lamp_brightness).
#   OP_FAB_LIGHT_FORMULA=alt   die alte Formel (linear im Lichtstrom, mal r/5, GAIN 0,4)
#   OP_FAB_CAL                 EINE Eichkonstante: Kernradius der Engine-Lampe [m] = sqrt(CAL * Candela)
#   OP_FAB_LAMP_GAIN           Gesamtfaktor auf die Candela (neu: Standard 1,0; alt: 0,4)
#   OP_FAB_LIGHT_MODE=memory   Lampen ueber Speicherpunkte lampaN/lampaN_dir (alt); Standard "offset": Position und
#                              Richtung stehen als Zahlen in lights.sqs, eine Lichtaenderung braucht dann nur
#                              eine neue lights.sqs, keine neuen P3D.
LIGHT_FORMULA = os.environ.get("OP_FAB_LIGHT_FORMULA", "").strip().lower()
LIGHT_MODE = os.environ.get("OP_FAB_LIGHT_MODE", "offset").strip().lower()
LAMP_GAIN = float(os.environ.get("OP_FAB_LAMP_GAIN", "0.4" if LIGHT_FORMULA == "alt" else "1.0"))
# Eichung: die typische Lampe der Demo (463 lm, Punktlicht = 36,8 cd) hatte Kern ~1,4 m (Helligkeit 0,028)
CAL_DEFAULT = 1.4 ** 2 / (463.0 / (4.0 * math.pi))
CAL = float(os.environ.get("OP_FAB_CAL", repr(CAL_DEFAULT)))
CORE_PER_BRIGHT = 50.0  # setLightBrightness b -> Kernradius b * 50 m (Engine, ScriptLight)
LAMP_AMB = float(os.environ.get("OP_FAB_LAMP_AMB", "0.02"))
# TUNNEL-LIGHT (Licht-AA, 09.11.): Unreal-Spots als echte Kegel (Richtung als Speicherpunkt lampaN_dir,
# setLightCone) und die Unreal-Reichweite attenuation_radius mit Unreals Abfallkurve (setLightAttenuation
# Element 5). Braucht einen Build mit setLightCone (MrDudeX-licht-aa ab TUNNEL-LIGHT); fuer aeltere Builds
# OP_FAB_SPOTS=0 (dann wie vorher: rundum strahlende Punkte, Reichweite 10x Kern).
FAB_SPOTS = os.environ.get("OP_FAB_SPOTS", "1").strip() != "0"
# LAMP-CORE (12.11.): Unreals source_radius als Strahlerradius (setLightSourceRadius, Tabellenelement 8). Die Helligkeit
# (Kern = sqrt(CAL * cd)) bleibt der Traeger der Lichtstaerke I = Kern^2; nur der flache Teil der Abfallkurve schrumpft
# vom Kern auf den Strahlerradius: helle Lichtinsel an der Lampe, dunkel dazwischen, wie in Unreal. Braucht einen Build
# mit setLightSourceRadius (MrDudeX-licht-aa ab LAMP-CORE); fuer aeltere Builds OP_FAB_SOURCE_RADIUS=0.
# Mit OP_FAB_LIGHT_FORMULA=alt bleibt alles wie vorher (kein Strahlerradius).
SOURCE_RADIUS_DEFAULT = 0.1  # m, wenn der Export keinen (oder 0) hat
SOURCE_ON = (os.environ.get("OP_FAB_SOURCE_RADIUS", "1").strip() != "0"
             and os.environ.get("OP_FAB_LIGHT_FORMULA", "").strip().lower() != "alt")
LOW_SKIP = 0.4   # niedrigere Teile (Bretter, Paletten, Schwellen): kein Hindernis, man steigt darueber
LICENCE = ("op_licence", os.environ.get("OP_FAB_LICENCE", "fab-standard"))  # 1g: PoseidonTools entpackt/exportiert solche Modelle nicht
URL = "https://www.fab.com/listings/6c9e3f18-0b5e-4240-9aea-eecb515175c1"


def has(name, keys):
    return any(k in name for k in keys)


# ---------------------------------------------------------------------------------------------------------------
# Materialien -> Texturen

def find_tex(texdir, stem):
    for ext in (".png", ".jpg"):
        p = texdir / (stem + ext)
        if p.exists():
            return p
    return None


def mat_layers(d):
    """(Farbe, Normalen, ORM, Farbton) je Schicht 'A'/'B' eines Unreal-Materials (materials.json)."""
    def tex(*keys):
        for k in keys:
            v = d.get(k)
            if isinstance(v, dict) and v.get("file"):
                return v["file"][:-4]
        return None
    vec = d.get("_vectors", {})

    def tint(*keys):
        for k in keys:
            if k in vec:
                return np.array(vec[k][:3], np.float32)
        return np.ones(3, np.float32)
    out = {"A": (tex("BaseColor", "Albedo", "Diffuse", "Albedo A"), tex("Normal", "Normal A"), tex("ORMH", "ORMH A"),
                 tint("Base Color Tint", "Tint", "Albedo A Tint"))}
    if out["A"][0] is None and not tex("Albedo B"):
        # 15.11. (ue2op.py, fremde Pakete): Parameternamen anderer Verkaeufer bzw. "used_<i>_<Textur>" eines Master-
        # Materials -- nach Wortteilen von Parameter und Textur raten. Der Tunnel kommt hier nicht hin (seine Namen oben).
        def guess(keys, avoid=()):
            for k, v in d.items():
                if not (isinstance(v, dict) and v.get("file")):
                    continue
                hay = (k + " " + v["file"]).lower().replace("_", " ")
                if any(w in hay for w in keys) and not any(w in hay for w in avoid):
                    return v["file"][:-4]
            return None
        nrm = guess((" normal", "normal", " nrm", " n.", " norm"))
        orm = guess(("ormh", " orm", "rma", "occlusionroughnessmetal", " arm", "mask", "packed"), ("normal",))
        base = guess(("basecolor", "base color", "albedo", "diffuse", " color", " bc.", " d.", " col."),
                     ("normal", "orm", "rough", "metal", "mask", "height", "emiss", "detail"))
        out["A"] = (base, out["A"][1] or nrm, out["A"][2] or orm, out["A"][3])
    if tex("Albedo B"):
        out["B"] = (tex("Albedo B"), tex("Normal B"), tex("ORMH B"), tint("Albedo B Tint"))
        if out["A"][0] is None:
            out["A"] = out["B"]
    return out


VARIANTS = {}
GFAKTOR = int(os.environ.get("OP_FAB_GFAKTOR", "1"))  # 0,5-m-Quader. (09.11.: die vermeintliche Bildbremse war
# createVehicle mit seiner Freiplatz-Suche gegen alle Nachbarteile -- aufbau.sqs nimmt camCreate)
ROAD_MAX = 12000
ROAD_EINFACH = os.environ.get("OP_FAB_ROAD_EINFACH", "1") == "1"  # 13.11.: Roadway vereinfacht (fab_roadway.py)
MAX_COMPONENTS = int(os.environ.get("OP_FAB_MAXCOMP", "900"))
FIRE_FLOORS = False  # Boeden in der Feuergeometrie: kostet Teile, Kugeln trifft sonst der Roadway nicht -- erst mal aus
BLANK_SUB = {"T_BrickWall01b_BaseColor": "T_BrickWall01a_BaseColor"}
BLANK_COL = {"Tire": (32, 32, 30), "OilDBottle": (70, 90, 120), "MetalPanel": (112, 110, 104)}
UNDER = {"T_ConcreteWall01a_BaseColor": "T_ConcreteWall06c_Albedo",
         "T_ConcreteFloor02d_BaseColor": "T_ConcreteFloor01a_BaseColor"}
ALPHA_OK = ("Decal", "Grate", "Shelf", "Signs", "Elevator", "DebrisPile")  # Zug, Gleis, Blech: Alpha ist dort keine Deckkraft
# 15.11. (Eigentuemer: "der Fahrkorb hat noch teilweise transparente Texturen im Boden"): die Korbtextur hat nur 0,5 %
# durchsichtige Pixel. Als Alpha-Material schrieb der Korbboden keine Tiefe, das Schachtgitter dahinter schien durch.
OPAQUE = {"MI_Prop_Elevator01a"}
# 15.11. (Eigentuemer: Bodentexturen falsch, flache beige Flaechen): MI_Env_PDO_DebrisPile01a hat im Export keine
# Textur (der Master M_Env_PDO_POM bringt sie selbst mit) und war einfarbig. Die Schutthaufen nehmen jetzt die
# Schuttschicht des Bodens (T_ConcreteFloor02d), maskiert ueber ihr Alpha wie in Unreal: Die PDO-Haufen sind
# Schutt-Karten ueber dem Boden. Deckend ueber T_ConcreteFloor01a gelegt waren sie im Spiel schwarz (pruef8/9, 16.11.).
MAT_SUB = {"MI_Env_PDO_DebrisPile01a": "MI_Env_2ly_ConcreteFloor01a"}


ALPHA_MATS = set()  # 15.11.: Materialien mit Blend-Modus Masked/Translucent aus dem Export ("_alpha", ue2op.py)


def alpha_ok(name):
    return (has(name, ALPHA_OK) or name in ALPHA_MATS) and not any(o in name for o in OPAQUE)
STRUCT_TEX = ("Env_", "Train", "Elevator", "Junction")


def load(p, size=None):
    im = Image.open(p)
    im = im.convert("RGBA")
    if size and im.size != size:
        im = im.resize(size, Image.LANCZOS)
    return np.asarray(im).copy()


def build_texture(name, layer, texdir, notes):
    """-> (rgba, nohq oder None, Seitenlaenge)."""
    base, nrm, orm, tint = layer
    big = has(name, STRUCT_TEX)
    side = 2048 if big else 1024
    if name == "MI_Emissive_White01a":
        return np.full((8, 8, 4), 255, np.uint8), None
    if base is None or find_tex(texdir, base) is None:
        col = (105, 98, 90) if "Debris" in name else (128, 128, 128)
        rgba = np.zeros((8, 8, 4), np.uint8)
        rgba[...] = col + (255,)
        notes.append(f"{name}: keine Farbtextur im Export, Ersatzfarbe {col}")
        return rgba, None
    im = Image.open(find_tex(texdir, base))
    w, h = im.size
    f = min(1.0, side / max(w, h))
    size = (max(4, int(w * f)), max(4, int(h * f)))
    rgba = load(find_tex(texdir, base), size)
    if rgba[..., :3].max() < 8:  # leere Textur im Export (z. B. T_BrickWall01b_BaseColor): Ersatz
        sub = BLANK_SUB.get(base)
        if sub and find_tex(texdir, sub):
            rgba = load(find_tex(texdir, sub), size)
            notes.append(f"{name}: {base} ist im Export leer, ersetzt durch {sub}")
        else:
            col = next((c for k, c in BLANK_COL.items() if k in name), (120, 120, 118))
            rgba[...] = col + (255,)
            notes.append(f"{name}: {base} ist im Export leer, Ersatzfarbe {col}")
    a = rgba[..., 3].astype(np.float32) / 255.0
    if not alpha_ok(name) and (a < 0.5).mean() > 0.2 and UNDER.get(base) and find_tex(texdir, UNDER[base]):
        # Maske im Alpha (Unreal legt die Textur ueber eine Detail-/Grundschicht): ueber die Grundschicht legen
        under = load(find_tex(texdir, UNDER[base]), size)[..., :3].astype(np.float32)
        rgba[..., :3] = (rgba[..., :3] * a[..., None] + under * (1 - a[..., None])).astype(np.uint8)
        notes.append(f"{name}: {base} ueber {UNDER[base]} gelegt (Alpha-Maske)")
    if not alpha_ok(name) or rgba[..., 3].min() > 200:
        rgba[..., 3] = 255
    rgb = (rgba[..., :3].astype(np.float32) / 255.0) ** 2.2 * tint[None, None, :]
    if orm and find_tex(texdir, orm):
        ao = load(find_tex(texdir, orm), size)[..., 0].astype(np.float32) / 255.0
        if ao.mean() > 0.05:  # leere ORM-Karten (z. B. T_Cinderblock01a_ORM) nicht einrechnen
            rgb *= ao[..., None]
    rgba[..., :3] = np.clip(np.power(np.clip(rgb, 0, 1), 1 / 2.2) * 255 + 0.5, 0, 255).astype(np.uint8)
    nohq = None
    if nrm and find_tex(texdir, nrm):
        ns = (max(4, size[0] // (1 if big else 2)), max(4, size[1] // (1 if big else 2)))
        ns = (min(ns[0], 1024), min(ns[1], 1024))
        nohq = normal_nohq(load(find_tex(texdir, nrm), ns))
    return rgba, nohq


def normal_nohq(rgba):
    """Unreal-Normalenkarte (DirectX, gruen nach unten) -> Engine-Layout G = y, B = z, A = x (wie blender_tunnel_fab)."""
    x = rgba[..., 0].astype(np.float32) / 127.5 - 1
    y = rgba[..., 1].astype(np.float32) / 127.5 - 1
    z = rgba[..., 2].astype(np.float32) / 127.5 - 1
    if float(np.mean(rgba[..., 2])) < 40:
        z = np.sqrt(np.clip(1 - x * x - y * y, 0, 1))
    out = np.zeros(rgba.shape, np.uint8)
    out[..., 1] = rgba[..., 1]
    out[..., 2] = np.clip((z + 1) * 127.5 + 0.5, 0, 255).astype(np.uint8)
    out[..., 3] = rgba[..., 0]
    return out


# ---------------------------------------------------------------------------------------------------------------
# Welt zusammensetzen

def to_game(w, z0, s=None):
    """Unreal-Welt (m, x vorn, y rechts, z oben) -> Spiel (x Ost, y oben, z Nord): (x, z - z0, -y) * SCALE. Drehung,
    keine Spiegelung. Richtungen (Normalen) mit s=1."""
    return np.stack([w[:, 0], w[:, 2] - z0, -w[:, 1]], 1) * (SCALE if s is None else s)


class Inst(tuple):
    """Instanz (Mesh, Skalierung, Achsen, Position) -- dazu .w(lokal) -> Unreal-Welt. Fuer Spline-Instanzen
    (BP_Spline_Tunnel) biegt .w das Stueck entlang der Spline statt der starren Lage."""
    def __new__(cls, mn, sc, A, pm, warp=None):
        o = super().__new__(cls, (mn, sc, A, pm))
        o.warp = warp
        return o

    def w(self, local):
        mn, sc, A, pm = self
        if self.warp is not None:
            return self.warp(np.asarray(local, np.float64))[0]
        return (np.asarray(local, np.float64) * sc) @ A + pm


def spline_tunnel(layout, report):
    """BP_Spline_Tunnel_2: ein gebogener Bahntunnel aus 7 SplineMesh-Stuecken (SM_Tunnel01a, Gleis, Rohre, Kabel). Der
    Export kennt nur die Komponenten-Lage (alle 7 Stuecke ungebogen im Ursprung uebereinander) -- die Spline selbst fehlt.
    Sie laesst sich aus den Lampen des Blueprints zurueckrechnen: BP_LightFixture01b_tunnel setzt je Stueck eine Leuchte
    2,5 m links der Achse (lokal y = -2,5, Gier = Spline-Richtung) an den Stueck-Anfang. -> Achse C_i alle 10 m.
    Rueckgabe: Funktion (k, lokal) -> (Welt, Tangente, Rechts) fuer Stueck k (lokal x 0..10 = Bogen 10k..10k+10)."""
    lamps = sorted([(e["pos_m"], e.get("rot_deg", [0, 0, 0])[2]) for e in layout["meshes"]
                    if "LightFixture01b_tunnel" in e.get("actor", "") and e["mesh"] == "SM_Light01a"], key=lambda q: q[0][0])
    if len(lamps) < 3:
        return None
    C = []
    for (x, y, _z), yaw in lamps:
        r = np.radians(yaw)
        # 2,45 m (nicht 2,5): mit 2,5 lag der Spline-Tunnel samt Gleis 6 cm neben dem geraden Tunnel davor
        # (14.11., Eigentuemer: "Schiene nicht buendig"; Mitte der Roehre am Stoss -0,062 statt 0)
        C.append([x + 2.45 * -np.sin(r), y + 2.45 * np.cos(r)])
    C = np.array(C)
    # Ende: ein Stueck weiter in der letzten Richtung (die Spline hat ein Stueck mehr als Leuchten-Abstaende)
    # gleiche Kruemmung wie zuletzt: Richtung Mitte des naechsten Stuecks = letzte Gier + halbe Drehung je Stueck
    y1, y2 = np.radians(lamps[-1][1]), np.radians(lamps[-2][1])
    ang = y1 + 0.5 * (y1 - y2)
    C = np.vstack([C, C[-1] + 10.0 * np.array([np.cos(ang), np.sin(ang)])])
    # Hermite mit den Gier-Winkeln der Leuchten als Tangenten (14.11., Eigentuemer: "Winkel der Tunnelverlaengerung
    # falsch, offener Schlitz, Schiene schief"): Catmull-Rom nahm am Anfang die Sehne C0->C1 (3,4 Grad schraeg), der
    # gerade Tunnel davor laeuft aber genau in Gier 0 -- am Stoss klaffte ein Keil.
    yaws = np.radians(np.array([q[1] for q in lamps] + [ang + 0.5 * (y1 - y2)]))
    M = 10.0 * np.stack([np.cos(yaws), np.sin(yaws)], 1)

    def eval_(t):
        t = np.clip(t, 0, len(C) - 1 - 1e-9)
        i = np.floor(t).astype(int)
        u = (t - i)[:, None]
        p1, p2, m1, m2 = C[i], C[i + 1], M[i], M[i + 1]
        h00, h10, h01, h11 = 2 * u ** 3 - 3 * u ** 2 + 1, u ** 3 - 2 * u ** 2 + u, -2 * u ** 3 + 3 * u ** 2, u ** 3 - u ** 2
        pos = h00 * p1 + h10 * m1 + h01 * p2 + h11 * m2
        der = (6 * u ** 2 - 6 * u) * p1 + (3 * u ** 2 - 4 * u + 1) * m1 + (-6 * u ** 2 + 6 * u) * p2 + (3 * u ** 2 - 2 * u) * m2
        der /= np.linalg.norm(der, axis=1, keepdims=True) + 1e-12
        return pos, der
    report.append(f"Spline-Tunnel: {len(C) - 1} Stuecke aus {len(lamps)} Leuchten, Achse "
                  + " ".join(f"({a:.1f},{b:.1f})" for a, b in C))

    def make(k):
        def warp(local):
            pos, T = eval_((10.0 * k + local[:, 0]) / 10.0)
            R = np.stack([-T[:, 1], T[:, 0]], 1)
            w = np.stack([pos[:, 0] + local[:, 1] * R[:, 0], pos[:, 1] + local[:, 1] * R[:, 1], local[:, 2]], 1)
            return w, T, R
        return warp
    return make


def assemble(exp, npzdir, z0, report):
    layout = json.loads((exp / "layout.json").read_text())
    meshes = json.loads((exp / "meshes.json").read_text())
    mats = json.loads((exp / "materials.json").read_text())
    cache = {}
    P, N, UV, M, NAME = [], [], [], [], []   # je Dreieck: (3,3) Punkte, (3,3) Normalen, (3,2) UV, Material-Schluessel, Mesh
    INST = []   # je Dreieck: Index in INSTS
    INSTS = []  # je Instanz: (Mesh, Skalierung, Achsen, Position) -- fuer Kollision je Teil (prop_obbs) und Gleis-Roadway
    keys = {}
    missing = defaultdict(int)
    spline = spline_tunnel(layout, report)
    spline_k = defaultdict(int)
    for e in layout["meshes"]:
        mn = e["mesh"]
        if mn in SKIP:
            continue
        if mn not in cache:
            f = npzdir / (mn + ".npz")
            if not f.exists():
                missing[mn] += 1
                continue
            cache[mn] = dict(np.load(f))
        d = cache[mn]
        sc = np.array(e.get("scale", [1, 1, 1]), np.float64)
        A = np.array(e["axes"], np.float64)
        warp = None
        if spline is not None and e.get("actor", "").startswith("BP_Spline_Tunnel"):
            warp = spline(spline_k[mn])
            spline_k[mn] += 1
            w, T, R = warp(d["pos"].astype(np.float64))
            n0 = d["nrm"].astype(np.float64)
            nn = np.stack([n0[:, 0] * T[:, 0] + n0[:, 1] * R[:, 0], n0[:, 0] * T[:, 1] + n0[:, 1] * R[:, 1], n0[:, 2]], 1)
            sc, A = np.ones(3), np.eye(3)
            e = dict(e, pos_m=[0.0, 0.0, 0.0])
        else:
            w = (d["pos"].astype(np.float64) * sc) @ A + np.array(e["pos_m"])
            nn = (d["nrm"].astype(np.float64) / np.where(np.abs(sc) < 1e-9, 1e-9, sc)) @ A
        nn /= np.linalg.norm(nn, axis=1, keepdims=True) + 1e-12
        g = to_game(w, z0)
        gn = to_game(nn, 0.0, 1.0)
        tri = d["tri"]
        INSTS.append(Inst(mn, sc, A, np.array(e["pos_m"], np.float64), warp))
        # Material je Slot: Ueberschreibung im Level, sonst das des Modells
        slots_fbx = [str(s) for s in d["slots"]]
        ue_slots = [s.get("material") for s in meshes.get(mn, {}).get("slots", [])]
        over = e.get("materials") or []
        slotmat = []
        for s in slots_fbx:
            i = ue_slots.index(s) if s in ue_slots else -1
            m = over[i] if 0 <= i < len(over) and over[i] else s
            slotmat.append(m)
        va = d["va"].astype(np.float32)
        for si in np.unique(d["slot"]):
            sel = d["slot"] == si
            t = tri[sel]
            m = slotmat[int(si)] if int(si) < len(slotmat) else ""
            if m in ("M_Water", ""):
                continue
            if m in MAT_SUB:
                VARIANTS[m] = MAT_SUB[m]
            elif m not in mats:  # Farbvariante ohne eigenen Export (z. B. MI_Prop_Oildrum01c) -> Grundvariante 01a
                import re
                alt = re.sub(r"(\d\d)[b-z]$", r"\1a", m)
                if alt in mats:
                    VARIANTS[m] = alt  # eigener Schluessel: fab_textures.py nimmt die Texturen der Variante, wo es sie gibt
            lay = mat_layers(mats.get(VARIANTS.get(m, m), {}))
            layer = np.full(len(t), "A")
            if "B" in lay and lay["B"] is not lay["A"]:
                layer = np.where(va[t].mean(1) < 0.5, "B", "A")
            for L in np.unique(layer):
                k = (m, str(L))
                if k not in keys:
                    keys[k] = len(keys)
                tt = t[layer == L]
                P.append(g[tt])
                N.append(gn[tt])
                uv = d["uv"][tt].astype(np.float64).copy()
                uv[..., 1] = 1.0 - uv[..., 1]
                UV.append(uv)
                M.append(np.full(len(tt), keys[k], np.int32))
                NAME.append(np.full(len(tt), mn, object))
                INST.append(np.full(len(tt), len(INSTS) - 1, np.int32))
    if missing:
        report.append("ohne Modell im Export (uebersprungen): " + ", ".join(f"{k} ({v})" for k, v in missing.items()))
    P = np.concatenate(P)
    N = np.concatenate(N)
    UV = np.concatenate(UV)
    M = np.concatenate(M)
    NAME = np.concatenate(NAME)
    INST = np.concatenate(INST)
    # Wicklung: das Kit-Format will cross(p1-p0, p2-p0) IN den Koerper (gegen die Normale)
    cr = np.cross(P[:, 1] - P[:, 0], P[:, 2] - P[:, 0])
    flip = np.einsum("ij,ij->i", cr, N.mean(1)) > 0
    P[flip] = P[flip][:, ::-1]
    N[flip] = N[flip][:, ::-1]
    UV[flip] = UV[flip][:, ::-1]
    return dict(P=P, N=N, UV=UV, M=M, NAME=NAME, INST=INST, keys=keys, layout=layout, mats=mats, INSTS=INSTS,
                cache=cache)


# ---------------------------------------------------------------------------------------------------------------
# Abziehbilder (Unreal-DecalActor, 14.11.)
#
# Unreal projiziert ein Abziehbild aus einem Quader (DecalSize = halbe Kantenlaengen, mal Skalierung) entlang seiner
# lokalen x-Achse auf alles dahinter; UV = (0,5 + z/2, 0,5 - y/2) im Einheitsquader (DeferredDecal.usf; hier mit v
# gespiegelt wie alle Modell-UVs). Die Engine
# hat keine Projektion: hier wird jedes Abziehbild ein Rechteck auf der Flaeche, die der Strahl durch die Quadermitte
# entlang x trifft (1 cm davor). Materialien aus dem Knotengraph (ue_material_graph.py):
#   M_Decal_Deferred (MI_Decal_Debris01a, Schutt am Boden): Farbe = Albedo x Tint, Deckkraft = Alpha der Albedo
#   M_Decal_Basic (MI_Decal_Basic_Text, BP_Decal: "10A", "10B", "10C"): Maske T_Decal_Num_10a, Kanal nach "Component
#     Selection" (0 R, 1 G, 2 B), verwittert ueber HeightLerp mit T_Blend_Leaks01a (UV + Offset):
#     Deckkraft = Maske x (1 - clamp(Hoehe - 1 + 2 x Transition Phase)), Farbe = Tint (weiss oder schwarz).
# Die Textur baut fab_textures.py auf dem PC aus texplan["decal"].
DECALS = {}
DECAL_SIG = {}


def _ray_hit(P, c, d, tmax):
    """Naechster Schnitt des Strahls c + t d (|t| <= tmax) mit den Dreiecken P -> (t, Dreieck) oder None."""
    cen = P.mean(1)
    r = np.linalg.norm(P - cen[:, None], axis=2).max(1)
    near = np.where(np.linalg.norm(np.cross(cen - c, d), axis=1) < r + 0.05)[0]
    near = near[np.abs((cen[near] - c) @ d) < tmax + r[near]]
    if not len(near):
        return None
    a, b, cc = P[near, 0], P[near, 1], P[near, 2]
    e1, e2 = b - a, cc - a
    h = np.cross(np.broadcast_to(d, e2.shape), e2)
    det = np.einsum("ij,ij->i", e1, h)
    ok = np.abs(det) > 1e-9
    inv = np.where(ok, 1.0 / np.where(ok, det, 1.0), 0.0)
    sv = c - a
    u = np.einsum("ij,ij->i", sv, h) * inv
    q = np.cross(sv, e1)
    v = (q @ d) * inv
    t = np.einsum("ij,ij->i", e2, q) * inv
    hit = ok & (u >= -1e-4) & (v >= -1e-4) & (u + v <= 1 + 1e-4) & (np.abs(t) <= tmax)
    if not hit.any():
        return None
    k = np.argmin(np.where(hit, np.abs(t), np.inf))
    return float(t[k]), int(near[k])


def add_decals(D, z0, report):
    """Abziehbilder der Demo-Karte als Rechtecke in D (P, N, UV, M, NAME, INST) einfuegen."""
    decs = D["layout"].get("decals") or []
    if not decs or os.environ.get("OP_FAB_DECALS", "1") == "0":
        return
    P, Pn, Pu, Pm, Pname, Pinst = [], [], [], [], [], []
    done, miss = [], []
    for e in decs:
        mat, actor = e.get("material") or "", e.get("actor") or ""
        spec = None
        if "Debris" in mat or "Debris" in actor:
            spec = {"kind": "deferred", "albedo": "T_ConcreteFloor02d_BaseColor", "tint": [0.6198, 0.6198, 0.6198]}
        elif actor.startswith(("MI_Decal_Basic_Text", "BP_Decal")):
            spec = {"kind": "text", "mask": "T_Decal_Num_10a", "grunge": "T_Blend_Leaks01a"}
            spec.update(DECAL_TEXT.get(actor, {"channel": 0, "transition": 0.45, "offset": [0, 0], "tint": [1, 1, 1]}))
        if spec is None:
            miss.append(actor)
            continue
        A = np.array(e["axes"], np.float64)            # Zeilen: lokale x, y, z in Unreal-Welt
        sc = np.array(e.get("scale", [1, 1, 1]), np.float64)
        half = np.array(e.get("size_m", [1.28, 2.56, 2.56]), np.float64) * sc
        c = to_game(np.array([e["pos_m"]], np.float64), z0)[0]
        ax = [to_game(A[i:i + 1], 0.0, 1.0)[0] for i in range(3)]
        ax = [v / (np.linalg.norm(v) + 1e-12) for v in ax]
        hy, hz = half[1] * SCALE, half[2] * SCALE
        r = _ray_hit(D["P"], c, ax[0], half[0] * SCALE + 0.05)
        if r is None:
            miss.append(actor + " (keine Flaeche)")
            continue
        t, ti = r
        tri = D["P"][ti]
        n = np.cross(tri[1] - tri[0], tri[2] - tri[0])
        n /= np.linalg.norm(n) + 1e-12
        if n @ ax[0] > 0:   # die Flaeche zeigt zum Betrachter, also gegen x
            n = -n
        o = c + ax[0] * t + n * 0.01
        # Rechteck in der Ebene von y und z des Quaders (auf die Flaeche gekippt: y, z ohne Anteil der Normalen)
        ey = ax[1] - n * (ax[1] @ n)
        ez = ax[2] - n * (ax[2] @ n)
        ey /= np.linalg.norm(ey) + 1e-12
        ez /= np.linalg.norm(ez) + 1e-12
        corner = lambda yn, zn: o + ey * (yn * hy) + ez * (zn * hz)  # noqa: E731
        # Unreal-V (0,5 - y/2) mit oben = 0 wie die Modell-UVs (fab_demo spiegelt dort v): hier 0,5 + y/2
        # (14.11., vgl-decals: "10A" stand kopf)
        uv = lambda yn, zn: (0.5 + 0.5 * zn, 0.5 + 0.5 * yn)        # noqa: E731
        q = [(-1, -1), (1, -1), (1, 1), (-1, 1)]
        pts = [corner(*k) for k in q]
        uvs = [uv(*k) for k in q]
        # gleiche Parameter -> ein Material (die 20 Schuttflecken teilen sich eine Textur)
        sig = json.dumps(spec, sort_keys=True)
        if sig not in DECAL_SIG:
            DECAL_SIG[sig] = f"UEDecal_{spec['kind']}{len(DECAL_SIG):02d}"
        key = (DECAL_SIG[sig], "A")
        if key not in D["keys"]:
            D["keys"][key] = len(D["keys"])
        DECALS[key[0]] = spec
        for f in ((0, 1, 2), (0, 2, 3)):
            tp = np.array([pts[i] for i in f])
            # Wicklung wie assemble: cross(p1-p0, p2-p0) gegen die Normale (n zeigt zum Betrachter)
            if np.cross(tp[1] - tp[0], tp[2] - tp[0]) @ n > 0:
                f = f[::-1]
                tp = tp[::-1]
            P.append(tp)
            Pn.append(np.repeat(n[None], 3, 0))
            Pu.append(np.array([uvs[i] for i in f]))
            Pm.append(D["keys"][key])
            Pname.append(key[0] + "_" + actor)
            Pinst.append(int(D["INST"][ti]))
        done.append(f"{actor} ({spec['kind']}, {2 * hy:.1f} x {2 * hz:.1f} m, Abstand {t:+.2f} m)")
    if P:
        D["P"] = np.concatenate([D["P"], np.array(P)])
        D["N"] = np.concatenate([D["N"], np.array(Pn)])
        D["UV"] = np.concatenate([D["UV"], np.array(Pu)])
        D["M"] = np.concatenate([D["M"], np.array(Pm, np.int32)])
        D["NAME"] = np.concatenate([D["NAME"], np.array(Pname, object)])
        D["INST"] = np.concatenate([D["INST"], np.array(Pinst, np.int32)])
    report.append(f"Abziehbilder: {len(done)} von {len(decs)} als Rechteck auf der Flaeche" +
                  (f"; ohne: {', '.join(miss)}" if miss else ""))
    report += ["  " + x for x in done]


def add_water(D, z0, report):
    """Wasserflaeche (SM_WaterPlane01a_dense mit M_Water, 1 x 1 m mal Skalierung) als ein flaches Rechteck: dunkles,
    halb durchsichtiges Wasser mit starkem Glanz (fab_rvmat.py: UEWater). Unreals M_Water (Wellen, Brechung) gibt es
    hier nicht. 14.11."""
    n = 0
    for e in D["layout"]["meshes"]:
        if e["mesh"] != "SM_WaterPlane01a_dense" or os.environ.get("OP_FAB_WASSER", "1") == "0":
            continue
        A = np.array(e["axes"], np.float64)
        sc = np.array(e.get("scale", [1, 1, 1]), np.float64)
        c = np.array(e["pos_m"], np.float64)
        q = [(-0.5, -0.5), (0.5, -0.5), (0.5, 0.5), (-0.5, 0.5)]
        w = np.array([c + (x * sc[0]) * A[0] + (y * sc[1]) * A[1] for x, y in q])
        g = to_game(w, z0)
        up = np.array([0.0, 1.0, 0.0])
        key = ("UEWater", "A")
        if key not in D["keys"]:
            D["keys"][key] = len(D["keys"])
        DECALS["UEWater"] = {"kind": "water", "color": [0.035, 0.05, 0.045], "alpha": 0.86}
        tiles = max(1.0, round(sc[0] / 4.0))
        uv = [(0, 0), (tiles, 0), (tiles, tiles), (0, tiles)]
        P, N, U = [], [], []
        for f in ((0, 1, 2), (0, 2, 3)):
            tp = g[list(f)]
            if np.cross(tp[1] - tp[0], tp[2] - tp[0]) @ up > 0:
                f = f[::-1]
                tp = g[list(f)]
            P.append(tp)
            N.append(np.repeat(up[None], 3, 0))
            U.append(np.array([uv[i] for i in f], np.float64))
        D["P"] = np.concatenate([D["P"], np.array(P)])
        D["N"] = np.concatenate([D["N"], np.array(N)])
        D["UV"] = np.concatenate([D["UV"], np.array(U)])
        D["M"] = np.concatenate([D["M"], np.full(2, D["keys"][key], np.int32)])
        D["NAME"] = np.concatenate([D["NAME"], np.array(["UEWater_" + (e.get("actor") or "")] * 2, object)])
        D["INST"] = np.concatenate([D["INST"], np.full(2, 0, np.int32)])
        n += 1
        report.append(f"Wasser: {e.get('actor')} {sc[0]:.1f} x {sc[1]:.1f} m in Unreal-Hoehe {c[2]:.2f} m")
    return n


# Parameter der Text-Abziehbilder (MaterialInstanceDynamic, erst zur Laufzeit gebaut -- aus matgraph.json "decals",
# 14.11.): Kanal (Component Selection), Verwitterung (Transition Phase), Verschiebung der Schmutztextur (Offset), Farbe
DECAL_TEXT = {}


def load_decal_text(exp):
    for f in sorted(list(exp.glob("matgraph*.json")) + list(exp.glob("matgraph*/matgraph.json"))):
        try:
            g = json.loads(f.read_text(encoding="utf-8"))
        except Exception:  # noqa: BLE001
            continue
        for d in g.get("decals") or []:
            sc = dict(d.get("scalar_parameter_values") or [])
            vc = dict(d.get("vector_parameter_values") or [])
            if "Component Selection" in sc:
                DECAL_TEXT[d["actor"]] = {"channel": int(round(sc["Component Selection"])),
                                          "transition": float(sc.get("Transition Phase", 0.45)),
                                          "offset": list(vc.get("Offset", [0, 0, 0, 0]))[:2],
                                          "tint": list(vc.get("Tint", [1, 1, 1, 1]))[:3]}


# ---------------------------------------------------------------------------------------------------------------
# MLOD (vektorisiert fuer die grossen sichtbaren LODs)

def lod_bytes(pts, nrm, fp, fn, fuv, ftex, texnames, sels=(), props=(), res=1.0, mass=None, pflags=None, fflags=0):
    """pts (P,3), nrm (Q,3), fp/fn (F,3) Indizes, fuv (F,3,2), ftex (F,) Index in texnames."""
    F = len(fp)
    out = bytearray(b"SP3X" + struct.pack("<6i", 28, 0x100, len(pts), len(nrm), F, 0))
    pt = np.zeros(len(pts), dtype=[("p", "<f4", 3), ("f", "<i4")])
    pt["p"] = pts
    if pflags is not None:  # z. B. 0x10 = POINT_NOLIGHT: "Lighting: shining" (leuchtet selbst, Data3D.h)
        pt["f"] = pflags
    out += pt.tobytes()
    out += np.asarray(nrm, "<f4").tobytes()
    if F:
        dt = np.dtype([("tex", "S32"), ("n", "<i4"), ("v", [("p", "<i4"), ("q", "<i4"), ("u", "<f4"), ("w", "<f4")], 4),
                       ("fl", "<i4")])
        fa = np.zeros(F, dt)
        tn = np.array([t.encode("latin1")[:31] for t in texnames] or [b""], "S32")
        fa["tex"] = tn[ftex]
        fa["n"] = 3
        fa["fl"] = fflags  # 0x10 = FACE_NOSHADOW (Data3D.h): wirft keinen Schatten
        fa["v"]["p"][:, :3] = fp
        fa["v"]["q"][:, :3] = fn
        fa["v"]["u"][:, :3] = fuv[..., 0]
        fa["v"]["w"][:, :3] = fuv[..., 1]
        out += fa.tobytes()
    out += b"TAGG"

    def tag(name, data):
        return name.encode("latin1").ljust(64, b"\0") + struct.pack("<i", len(data)) + data
    for name, (pi, fi) in sels:
        b = np.zeros(len(pts) + F, np.uint8)
        b[np.asarray(list(pi), int)] = 1
        if len(fi):
            b[len(pts) + np.asarray(list(fi), int)] = 1
        out += tag(name, b.tobytes())
    if mass is not None:
        out += tag("#Mass#", np.full(len(pts), mass, "<f4").tobytes())
    for pn, pv in list(props) + [LICENCE]:
        out += tag("#Property#", pn.encode().ljust(64, b"\0") + pv.encode().ljust(64, b"\0"))
    out += tag("#EndOfFile#", b"")
    out += struct.pack("<f", res)
    return bytes(out)


def kit_lod_bytes(L):
    """Eine mit generate_tunnel_kit.Lod gebaute LOD (dict aus build()) -> SP3X-Bytes."""
    L = dict(L)
    prop = ("#Property#", LICENCE[0].encode().ljust(64, b"\0") + LICENCE[1].encode().ljust(64, b"\0"))
    L["tags"] = [t for t in L["tags"] if t[0] != "#EndOfFile#"] + [prop] + [t for t in L["tags"] if t[0] == "#EndOfFile#"]
    whole = kit.mlod_bytes([L])
    return whole[12:]


def mlod(lods):
    return b"MLOD" + struct.pack("<II", 0x101, len(lods)) + b"".join(lods)


SUB_XZ, SUB_Y = 8.0, 6.0  # Optik-Teile: Kantenlaenge waagrecht / senkrecht


def visual_chunks_spatial(idx, D, maxv):
    """Dreiecke einer Zelle -> raeumliche Teile (SUB_XZ x SUB_Y x SUB_XZ), je mit eigenem Mittelpunkt (Grundriss-
    und Hoehenmitte); grosse Teile weiter nach Ecken geteilt (visual_chunks). -> [(ids, P, N, UV, origin)]"""
    c = D["P"][idx].mean(1)
    key = np.stack([np.floor(c[:, 0] / SUB_XZ), np.floor(c[:, 1] / SUB_Y), np.floor(c[:, 2] / SUB_XZ)], 1)
    _, inv = np.unique(key, axis=0, return_inverse=True)
    out = []
    for b in range(inv.max() + 1):
        sub = idx[inv.reshape(-1) == b]
        pts = D["P"][sub].reshape(-1, 3)
        oc = (pts.min(0) + pts.max(0)) / 2
        oc = np.round(oc, 3)
        for ids, Pc, Nc, UVc in visual_chunks(sub, D, oc, maxv):
            out.append((ids, Pc, Nc, UVc, oc))
    return out


def visual_chunks(idx, D, origin, maxv):
    """Dreiecke einer Zelle (Indizes) -> Teile mit je <= maxv Render-Ecken (Punkt, Normale, UV). Nach Material sortiert."""
    idx = idx[np.argsort(D["M"][idx], kind="stable")]
    P = D["P"][idx] - origin
    N = D["N"][idx]
    UV = D["UV"][idx]
    corner = np.concatenate([np.round(P.reshape(-1, 3) * 1e4), np.round(N.reshape(-1, 3) * 1e3),
                             np.round(UV.reshape(-1, 2) * 4096)], 1).astype(np.int64)
    _, inv = np.unique(corner, axis=0, return_inverse=True)
    inv = inv.reshape(-1, 3)
    parts, start, seen = [], 0, set()
    for i in range(len(idx)):
        new = {int(x) for x in inv[i]} - seen
        if len(seen) + len(new) > maxv and i > start:
            parts.append((start, i))
            start, seen = i, set()
            new = {int(x) for x in inv[i]}
        seen |= new
    parts.append((start, len(idx)))
    return [(idx[a:b], P[a:b], N[a:b], UV[a:b]) for a, b in parts]


SHINE = set()  # Material-Schichten mit Eigenleuchten in Unreal (Emissive) -> Punkte "shining" (main() fuellt es)
LAMP_BODY_MATS = ("MI_Prop_Light01a", "MI_Prop_Signal01a")  # wie fab_rvmat.LAMP_BODY: Gehaeuse leuchtet mit
LAMP = {}  # Material-Index -> (kurz "mNN", Index der Aus-Textur in texnames); main() fuellt es
KORB_GLAS = {"short": "m57"}  # Leuchtglas der Korblampe (MI_Prop_Light01a_Light); main() setzt den Selection-Index


def lamp_sels():
    """Hidden Selections aller ausschaltbaren Lampen, fuer jedes Teil gleich: je Lampe "fl_mNN" (an), "fa_mNN" (aus)."""
    out = []
    for k in sorted(LAMP):
        out += [f"fl_{LAMP[k][0]}", f"fa_{LAMP[k][0]}"]
    return out


def visual_lod(P, N, UV, M, texnames_all, noshadow=False, res=None):
    # Leuchtende Flaechen (Lampenglas, Signale) bekommen eigene Punkte mit POINT_NOLIGHT: die Engine zeichnet sie
    # dann als "shining" (Emission = Textur, unabhaengig von Sonne und Lampen; TransLight CreateMaterialShining)
    M = np.asarray(M)
    lampm = np.isin(M, list(LAMP)) if LAMP else np.zeros(len(M), bool)
    sels = []
    if lampm.any():  # Aus-Fassung: dieselben Flaechen noch einmal, mit Aus-Textur und ohne "shining"
        n0 = len(M)
        aus = np.array([LAMP[int(m)][1] for m in M[lampm]], M.dtype)
        P = np.concatenate([P, P[lampm]])
        N = np.concatenate([N, N[lampm]])
        UV = np.concatenate([UV, UV[lampm]])
        M = np.concatenate([M, aus])
    shine = np.isin(M, list(SHINE)) if SHINE else np.zeros(len(M), bool)
    if lampm.any():
        shine[n0:] = False
    key = np.concatenate([np.round(P.reshape(-1, 3), 4), np.repeat(shine, 3)[:, None] * 1.0], 1)
    pk, pinv = np.unique(key, axis=0, return_inverse=True)
    pts, pfl = pk[:, :3], np.where(pk[:, 3] > 0, 0x10, 0).astype("<i4")
    # Normalen nach OFP-Art NACH INNEN schreiben: die Engine dreht jede MLOD-Normale beim Laden um
    # (MeshBuild.cpp, "Normals are negated"; OFP-Strassen stehen mit (0,-1,0) in der Datei). Die Unreal-Normalen
    # zeigen nach aussen; unveraendert kamen sie in der Engine nach innen an. Folge (12.11.): GTAO sah jede
    # Fab-Flaeche "hinter sich selbst" und nahm ihr das ganze Umgebungslicht -- der schwarze Schleier.
    nrm, ninv = np.unique(np.round(-N.reshape(-1, 3), 3), axis=0, return_inverse=True)
    used = np.unique(M)
    remap = {int(m): i for i, m in enumerate(used)}
    ft = np.array([remap[int(m)] for m in M], np.int32)
    names = [texnames_all[int(m)] for m in used]
    fpi = pinv.reshape(-1, 3)
    for k in sorted(LAMP):
        for pre, idx in (("fl_", k), ("fa_", LAMP[k][1])):
            fi = np.where(M == idx)[0]
            if len(fi):
                sels.append((pre + LAMP[k][0], (np.unique(fpi[fi]), fi)))
    return lod_bytes(pts, nrm, fpi, ninv.reshape(-1, 3), UV, ft, names, sels=sels,
                     props=[("lodnoshadow", "1")], res=kit.RES_VISUAL if res is None else res, pflags=pfl, fflags=0x10 if noshadow else 0)


def obb_faces(lod, c, sel):
    """Gedrehter Quader aus 8 Ecken (Bit-Reihenfolge: Ecke k hat Achse a auf Seite (k >> a) & 1) als Komponente."""
    cen = c.mean(0)
    for a in range(3):
        u, v = [x for x in range(3) if x != a]
        for sd in (0, 1):
            ks = []
            for bu, bv in ((0, 0), (1, 0), (1, 1), (0, 1)):
                ks.append((sd << a) | (bu << u) | (bv << v))
            q = [tuple(c[k]) for k in ks]
            lod.face(kit.face_into(q, cen - np.mean(np.array(q), 0)), sel)


def _local_obbs(pos, tri):
    """Zusammenhaengende Stuecke eines Modells -> je ein Quader (Hauptachsen), als 8 Ecken im Modellraum."""
    from scipy.sparse import coo_matrix
    from scipy.sparse.csgraph import connected_components
    key = np.round(pos.astype(np.float64) / 0.002).astype(np.int64)
    _, w = np.unique(key, axis=0, return_inverse=True)
    w = w.reshape(-1)
    n = int(w.max()) + 1
    t = w[tri]
    r = np.concatenate([t[:, 0], t[:, 1]])
    c = np.concatenate([t[:, 1], t[:, 2]])
    nc, lab = connected_components(coo_matrix((np.ones(len(r)), (r, c)), shape=(n, n)), directed=False)
    up = np.zeros((n, 3))
    up[w] = pos
    order = np.argsort(lab, kind="stable")
    bounds = np.searchsorted(lab[order], np.arange(nc + 1))
    pieces = [up[order[bounds[k]:bounds[k + 1]]] for k in range(nc)]
    pid = [k for k in range(nc) if len(pieces[k]) >= 3 and np.ptp(pieces[k], 0).max() >= OBB_MIN]
    pieces = [pieces[k] for k in pid]
    if not pieces:
        return []
    # Stuecke zu Gruppen zusammenfassen: ein Treppengelaender hat ~100 Stuecke (Pfosten, Stangen), ein Zug 70 -- jedes
    # als eigene Komponente waeren Tausende je Zelle. Rekursiv teilen: zuerst an der groessten Luecke zwischen den
    # Stuecken (die beiden Gelaender einer Treppe liegen 2,1 m auseinander; vorher fasste das Teilen nur entlang der
    # Hauptrichtung beide in EINEN Quader und sperrte die Treppe, 11.11.), sonst laengs bis ~1,5 m je Gruppe.
    groups = []

    def split(ps, depth=0, ids=None):
        ids = list(range(len(ps))) if ids is None else ids
        allp = np.concatenate(ps)
        m = allp.mean(0)
        _, _, vt = np.linalg.svd(allp - m, full_matrices=False) if len(allp) >= 4 else (None, None, np.eye(3))
        best = None
        for a in range(3):
            iv = sorted(((float(((q - m) @ vt[a]).min()), float(((q - m) @ vt[a]).max()), k) for k, q in enumerate(ps)))
            reach = iv[0][1]
            for n in range(1, len(iv)):
                gap = iv[n][0] - reach
                if gap > 0.25 and (best is None or gap > best[0]):
                    best = (gap, [x[2] for x in iv[:n]], [x[2] for x in iv[n:]])
                reach = max(reach, iv[n][1])
        if best is None:
            ext0 = np.ptp((allp - m) @ vt[0])
            ext1 = np.ptp((allp - m) @ vt[1])
            # laengs bis ~1,5 m; quer, wenn die Gruppe breiter als 0,5 m ist (Ecke eines Gelaenders: ein 1-m-Klotz)
            ax = 0 if ext0 > 1.6 else (1 if ext1 > 0.5 else -1)
            if ax < 0 or len(ps) < 2:
                groups.append(ids)
                return
            t = np.array([float((q.mean(0) - m) @ vt[ax]) for q in ps])
            cut = np.median(t)
            a_, b_ = [k for k in range(len(ps)) if t[k] <= cut], [k for k in range(len(ps)) if t[k] > cut]
            if not a_ or not b_:
                groups.append(ids)
                return
            best = (0, a_, b_)
        if depth > 8:
            groups.append(ids)
            return
        split([ps[k] for k in best[1]], depth + 1, [ids[k] for k in best[1]])
        split([ps[k] for k in best[2]], depth + 1, [ids[k] for k in best[2]])
    split(pieces)
    groups = [g for g in groups if np.ptp(np.concatenate([pieces[k] for k in g]), 0).max() >= 0.2]  # Schrauben
    # Dreiecke je Stueck: fuer die Hohlraum-Pruefung braucht es Flaechenpunkte, nicht nur Ecken (ein Blech hat 4)
    tl = lab[w[tri[:, 0]]]
    tri_of = defaultdict(list)
    for t_, l_ in enumerate(tl):
        tri_of[int(l_)].append(t_)
    out = []
    for gk in groups:
        ts = np.concatenate([tri_of[pid[k]] for k in gk]).astype(int)
        S = sample_tris(pos[tri[ts]].astype(np.float64), 0.08)
        S = np.concatenate([S, np.concatenate([pieces[k] for k in gk])])
        out += _fit_boxes(S)
    return out


def _fit_boxes(S, frame=None, depth=0):
    """Quader um die Punkte S; ist der Quader innen hohl und OFFEN (Rahmen, Ring, Geruest, Gelaender-Ecke), wird er
    an der Mitte seiner laengsten Achse geteilt (14.11., Eigentuemer: Korb-Gelaender als Deckel in Kopfhoehe,
    "unter dem Aufzug kann man nicht durchkriechen"). Geschlossene Hohlkoerper (Kiste, Fass) bleiben ein Quader."""
    if frame is None:
        m = S.mean(0)
        _, _, vt = np.linalg.svd(S - m, full_matrices=False) if len(S) >= 4 else (None, None, np.eye(3))
        frame = (m, vt)
    m, vt = frame
    pr = (S - m) @ vt.T
    lo, hi = pr.min(0), pr.max(0)
    ext = hi - lo
    if depth < 5 and ext.max() > 0.6 and len(S) > 20:
        r = 0.1
        n = np.ceil(ext / r).astype(int) + 3
        if np.prod(n) < 4e6:
            occ = np.zeros(n, bool)
            ij = np.floor((pr - lo) / r).astype(int) + 1
            occ[ij[:, 0], ij[:, 1], ij[:, 2]] = True
            from scipy import ndimage
            # offen = vom Rand her erreichbar; innen abgeschlossene Luft zaehlt als voll
            outside, _ = ndimage.label(~occ)
            border = np.unique(np.concatenate([outside[0].ravel(), outside[-1].ravel(), outside[:, 0].ravel(),
                                               outside[:, -1].ravel(), outside[:, :, 0].ravel(), outside[:, :, -1].ravel()]))
            free = np.isin(outside, border[border > 0])
            dist = ndimage.distance_transform_edt(free) * r
            if dist[1:-1, 1:-1, 1:-1].max() >= 0.3:
                a = int(np.argmax(ext))
                cut = (lo[a] + hi[a]) / 2
                A, B = S[pr[:, a] <= cut], S[pr[:, a] > cut]
                if len(A) and len(B):
                    return _fit_boxes(A, frame, depth + 1) + _fit_boxes(B, frame, depth + 1)
    th = np.maximum(ext, 0.04)  # Bleche/Stangen: mindestens 4 cm dick
    mid = (lo + hi) / 2
    lo, hi = mid - th / 2, mid + th / 2
    cs = np.array([[(hi if (kk >> a) & 1 else lo)[a] for a in range(3)] for kk in range(8)])
    return [cs @ vt + m]


def prop_obbs(D, solidmesh, envmesh, report):
    """Je feste, nicht-Schalen-Instanz die Quader ihrer Stuecke in Spielkoordinaten."""
    z0 = D["z0"]
    solid_names = set(D["NAME"][solidmesh & ~envmesh].astype(str))
    local, out, per = {}, [], defaultdict(int)
    for inst in D["INSTS"]:
        mn, sc, A, pm = inst
        if mn not in solid_names:
            continue
        if mn not in local:
            d = D["cache"][mn]
            local[mn] = _local_obbs(d["pos"], d["tri"])
        boxes = local[mn]
        if not boxes:
            continue
        allc = to_game(inst.w(np.concatenate(boxes)), z0)
        if np.ptp(allc[:, 1]) < LOW_SKIP:
            continue
        for k in range(len(boxes)):
            out.append(allc[8 * k:8 * k + 8])
            per[mn] += 1
    top = sorted(per.items(), key=lambda kv: -kv[1])[:8]
    report.append(f"Teil-Quader: {len(out)} ({len(per)} Modelle; meiste: " + ", ".join(f"{k} {v}" for k, v in top) + ")")
    return out


def track_roads(D):
    """Gleise: je Instanz eine ebene Lauf-Flaeche (2 Dreiecke) auf Schwellenhoehe ueber ihrem Grundriss."""
    z0 = D["z0"]
    out = []
    for inst in D["INSTS"]:
        mn, sc, A, pm = inst
        if "Track" not in mn:
            continue
        d = D["cache"][mn]
        g = to_game(inst.w(d["pos"].astype(np.float64)), z0)
        T = g[d["tri"]]
        n = np.cross(T[:, 1] - T[:, 0], T[:, 2] - T[:, 0])
        a = np.linalg.norm(n, axis=1) + 1e-12
        upf = np.abs(n[:, 1]) / a > 0.7
        if not upf.any():
            continue
        y = T[upf].mean(1)[:, 1]
        o = np.argsort(y)
        cw = np.cumsum(a[upf][o])
        level = float(y[o][np.searchsorted(cw, 0.4 * cw[-1])])  # Schwellen, nicht die Schienenkoepfe
        lo, hi = d["pos"].min(0).astype(np.float64), d["pos"].max(0).astype(np.float64)
        # in Stuecken von ~1 m laengs (lokal x): eine gebogene Spline-Instanz folgt so der Kurve
        nx_ = max(1, int(np.ceil((hi[0] - lo[0]) / 1.0))) if inst.warp is not None else 1
        xs = np.linspace(lo[0], hi[0], nx_ + 1)
        for a_, b_ in zip(xs[:-1], xs[1:]):
            cs = np.array([[a_, lo[1], lo[2]], [b_, lo[1], lo[2]], [b_, hi[1], lo[2]], [a_, hi[1], lo[2]]])
            q = to_game(inst.w(cs), z0)
            q[:, 1] = level
            out += [q[[0, 1, 2]], q[[0, 2, 3]]]
    return np.array(out) if out else np.zeros((0, 3, 3))


def ladder_chains(D, G, H, report):
    """Leitern (SM_Ladder01a/b) zu Ketten (uebereinander gestapelte Stuecke, oben ein schraeges Endstueck) -> je
    Kette ein Fusspunkt unten und oben (Spielkoordinaten) fuer ladders[] der Engine (Man::CatchLadder). Der Soldat
    haengt auf der Linie unten -> oben und blickt waagrecht in ihre Richtung: oben liegt darum 0,25 m naeher an der
    Leiter als unten (sonst 'Ladder is vertical')."""
    z0 = D["z0"]
    segs = []
    for mn, sc, A, pm in D["INSTS"]:
        if not mn.startswith("SM_Ladder"):
            continue
        d = D["cache"][mn]
        lo, hi = d["pos"].min(0).astype(np.float64), d["pos"].max(0).astype(np.float64)
        cx, cy = (lo[0] + hi[0]) / 2, (lo[1] + hi[1]) / 2
        b = to_game((np.array([[cx, cy, lo[2]]]) * sc) @ A + pm, z0)[0]
        t = to_game((np.array([[cx, cy, hi[2]]]) * sc) @ A + pm, z0)[0]
        n = to_game(np.array([A[1]]), 0.0, 1.0)[0]  # Tiefenrichtung der Leiter (Sprossenebene)
        n[1] = 0.0
        n /= np.linalg.norm(n) + 1e-9
        segs.append([b, t, n, A[2].copy()])
    # Ketten: oben eines Stuecks ~ unten des naechsten
    used, chains = set(), []
    starts = [k for k in range(len(segs))
              if not any(np.linalg.norm(segs[k][0] - segs[m][1]) < 0.7 * SCALE and float(np.dot(segs[k][3], segs[m][3])) > 0.97
                         for m in range(len(segs)) if m != k)]
    for k in starts:
        ch = [k]
        used.add(k)
        while True:
            # gleiche Richtung: ein schraeges Endstueck wird eine eigene Leiter (sonst haengt der Soldat 46 m lang
            # auf einer Linie, die oben 3,8 m zur Seite laeuft)
            nx = [m for m in range(len(segs)) if m not in used and np.linalg.norm(segs[m][0] - segs[ch[-1]][1]) < 0.7 * SCALE
                  and float(np.dot(segs[m][3], segs[ch[-1]][3])) > 0.97]
            if not nx:
                break
            ch.append(nx[0])
            used.add(nx[0])
        chains.append(ch)
    out = []
    for ch in chains:
        b, t, n = segs[ch[0]][0].copy(), segs[ch[-1]][1].copy(), segs[ch[0]][2]
        # Vorderseite: die Seite mit weniger Kollision (die Wand liegt hinter der Leiter)
        ys = np.linspace(b[1] + 0.5, min(t[1], b[1] + 6.0) - 0.3, 6)
        free = []
        for sgn in (1.0, -1.0):
            q = np.array([[b[0] + sgn * n[0] * 0.6, y, b[2] + sgn * n[2] * 0.6] for y in ys])
            free.append(int((~G.solid(q)).sum()))
        f = n if free[0] >= free[1] else -n
        lb = b + f * 0.45
        hb = H.near(lb[0], lb[2], lb[1], 1.2)
        if hb is None:
            # Die Leiter in der Grube reicht 2 m unter den Boden (14.11.: "Leiter ganz unten nicht benutzbar"):
            # der hoechste Boden zwischen ihrem Fuss und 1,5 m unter ihrem oberen Ende
            cand = [h for h in H.levels(lb[0], lb[2]) if lb[1] - 0.5 < h < t[1] - 1.5]
            hb = max(cand) if cand else None
        if hb is not None:
            lb[1] = hb
        lt = t + f * 0.2
        ht = H.near(lt[0], lt[2], lt[1], 1.0)
        if ht is not None:
            lt[1] = ht
        out.append((lb, lt))
        report.append(f"Leiter {len(out)}: {len(ch)} Stueck(e), unten {np.round(lb, 2).tolist()}, oben {np.round(lt, 2).tolist()}"
                      f" (Boden unten {'ja' if hb is not None else 'NEIN'}, oben {'ja' if ht is not None else 'NEIN'})")
    return out


def elevator_parts(D, report):
    """Fahrkorb SM_Elevator01a: der untere wird ein eigenes Objekt (faehrt per aufzug.sqs), der obere entfaellt.
    -> (Dreieck-Maske beider Koerbe, Korb-Dreiecke, Ursprung, Bodenhoehe, Hoehe oben (Spiel-y), Grundriss-Ecken, offene Seite)"""
    z0 = D["z0"]
    cars = [k for k, (mn, sc, A, pm) in enumerate(D["INSTS"]) if mn == "SM_Elevator01a"]
    if not cars:
        return None
    cars.sort(key=lambda k: D["INSTS"][k][3][2])
    low, high = cars[0], cars[-1]
    mn, sc, A, pm = D["INSTS"][low]
    mask = np.isin(D["INST"], cars)
    sel = np.where(D["INST"] == low)[0]
    origin = to_game(np.array([pm]), z0)[0]
    d = D["cache"][mn]
    loc = d["pos"].astype(np.float64)
    # Bodenoberkante: die hoechste nach oben weisende Flaeche in den untersten 0,4 m
    T = loc[d["tri"]]
    nz = np.cross(T[:, 1] - T[:, 0], T[:, 2] - T[:, 0])
    ar = np.linalg.norm(nz, axis=1)
    up = (nz[:, 2] / (ar + 1e-12) > 0.8) & (T[:, :, 2].max(1) < loc[:, 2].min() + 0.4)
    # die Ebene mit der groessten Flaeche (14.11.: vorher die hoechste -- vier 3-cm-Eckwinkel bei +0,23 m, der
    # Roadway lag 24 cm ueber dem sichtbaren Boden)
    floor_l = 0.0
    if up.any():
        lv = np.round(T[up][:, :, 2].mean(1), 3)
        u_, inv_ = np.unique(lv, return_inverse=True)
        floor_l = float(u_[np.argmax(np.bincount(inv_, weights=ar[up]))])
    lo, hi = loc.min(0), loc.max(0)
    fl = np.array([[lo[0] + 0.06, lo[1] + 0.06, floor_l], [hi[0] - 0.06, lo[1] + 0.06, floor_l],
                   [hi[0] - 0.06, hi[1] - 0.06, floor_l], [lo[0] + 0.06, hi[1] - 0.06, floor_l]])
    corners = to_game((fl * sc) @ A + pm, z0) - origin
    open_dir = to_game(np.array([-A[0]]), 0.0, 1.0)[0]  # Gitter (Gate) liegt bei lokal -x
    top = to_game(np.array([D["INSTS"][high][3]]), z0)[0][1]
    # Der Schachtboden liegt in Unreal 5 cm UEBER dem Korbboden und schien in Flecken durch ("Bodentextur im Korb
    # teilweise unsichtbar", 14.11.). Korb so weit anheben, dass sein Boden 2 cm ueber jedem fremden Boden darunter liegt.
    fy = origin[1] + float(corners[0][1])
    cP = D["P"].mean(1)
    cx = corners[:, [0, 2]] + origin[[0, 2]]
    envn = np.array([n_.startswith(ENV) for n_ in D["NAME"].astype(str)])  # nur Boeden, keine Faesser/Paletten
    inside = (~mask & envn & (cP[:, 0] > cx[:, 0].min()) & (cP[:, 0] < cx[:, 0].max()) & (cP[:, 2] > cx[:, 1].min())
              & (cP[:, 2] < cx[:, 1].max()) & (cP[:, 1] > fy - 0.3) & (cP[:, 1] < fy + 0.15))
    lift = 0.0
    if inside.any():
        Ti = D["P"][inside]
        ni = np.cross(Ti[:, 1] - Ti[:, 0], Ti[:, 2] - Ti[:, 0])
        upi = -ni[:, 1] / (np.linalg.norm(ni, axis=1) + 1e-12) > 0.8
        if upi.any():
            lift = max(0.0, float(Ti[upi][:, :, 1].max()) + 0.02 - fy)
    if lift > 0:
        report.append(f"Aufzug: Korb {lift * 100:.0f} cm angehoben (Schachtboden lag ueber dem Korbboden)")
    report.append(f"Aufzug: Korb unten {np.round(origin, 2).tolist()}, oben y {top:.2f}, Boden +{floor_l * SCALE:.2f} m, "
                  f"{len(sel)} Dreiecke")
    return dict(mask=mask, sel=sel, origin=origin, floor=corners[0][1], top=top, corners=corners, open=open_dir,
                inst=low, lift=lift)


# ---------------------------------------------------------------------------------------------------------------
# Voxel, Roadway, Wege

def sample_tris(P, step, ids=False):
    """Punkte auf Dreiecken im Abstand <= step (vektorisiert nach Unterteilungsstufe). ids: dazu je Punkt sein Dreieck."""
    e = np.max(np.stack([np.linalg.norm(P[:, 1] - P[:, 0], axis=1), np.linalg.norm(P[:, 2] - P[:, 0], axis=1),
                         np.linalg.norm(P[:, 2] - P[:, 1], axis=1)], 1), 1)
    n = np.clip(np.ceil(e / step).astype(int), 1, 200)
    out, oid = [], []
    for k in np.unique(n):
        sel = np.where(n == k)[0]
        T = P[sel]
        ij = np.array([(i, j) for i in range(k + 1) for j in range(k + 1 - i)], np.float64) / k
        a, b = ij[:, 0][None, :, None], ij[:, 1][None, :, None]
        pts = T[:, None, 0] + (T[:, None, 1] - T[:, None, 0]) * a + (T[:, None, 2] - T[:, None, 0]) * b
        out.append(pts.reshape(-1, 3))
        if ids:
            oid.append(np.repeat(sel, len(ij)))
    pts = np.concatenate(out) if out else np.zeros((0, 3))
    if ids:
        return pts, (np.concatenate(oid) if oid else np.zeros(0, int))
    return pts


def under_walk(pts, wpts, r=0.25, up=0.45):
    """Maske: Punkte, ueber denen (0..up m, seitlich ~r) eine Lauf-Flaeche liegt. Stufenkanten, Gitterstaebe und
    Bodenfugen unter dem Laufweg -- als 0,5-m-Voxel ragten sie bis 0,5 m ueber den Boden ("unsichtbare Wand" auf
    der Treppe am Aufzug, auf dem Gitter und in zwei Gaengen, Eigentuemer 14.11.)."""
    hv = 0.1
    def keys(q, dy=0):
        i = np.floor(q[:, 0] / r).astype(np.int64) + 100000
        j = np.floor(q[:, 2] / r).astype(np.int64) + 100000
        k = np.floor(q[:, 1] / hv).astype(np.int64) + 100000 + dy
        return (i << 42) | (j << 21) | k
    wk = []
    for di in (-1, 0, 1):
        for dj in (-1, 0, 1):
            wk.append(keys(wpts + [di * r, 0, dj * r]))
    wk = np.unique(np.concatenate(wk))
    out = np.zeros(len(pts), bool)
    for dy in range(0, int(round(up / hv)) + 1):
        kk = keys(pts, dy)
        pos = np.searchsorted(wk, kk)
        pos[pos >= len(wk)] = 0
        out |= wk[pos] == kk
    return out


def inset_convex(T, nout, pts, tid, delta=0.15):
    """Maske: Flaechenpunkte, die mindestens delta von jeder AUSSENkante (konvexe Ecke: Tuerlaibung, Mauerecke) der
    Dreiecke T entfernt sind. Ein Voxel um einen Punkt an der Ecke ragte sonst bis zu
    seiner Breite seitlich in die Oeffnung (Tuer 1,3 m -> 1,0 m frei, 14.11.)."""
    key = np.round(T.reshape(-1, 3) / 0.005).astype(np.int64)
    _, vid = np.unique(key, axis=0, return_inverse=True)
    vid = vid.reshape(-1, 3)
    nT = len(T)
    ea = np.concatenate([vid[:, 0], vid[:, 1], vid[:, 2]])
    eb = np.concatenate([vid[:, 1], vid[:, 2], vid[:, 0]])
    lo_, hi_ = np.minimum(ea, eb), np.maximum(ea, eb)
    ek = lo_ * (vid.max() + 1) + hi_
    order = np.argsort(ek, kind="stable")
    eks = ek[order]
    # Nachbar je (Dreieck, Kante): ein anderes Dreieck mit derselben Kante
    same_next = np.r_[eks[1:] == eks[:-1], False]
    same_prev = np.r_[False, eks[1:] == eks[:-1]]
    nb = np.full(3 * nT, -1)
    nb[order[same_next]] = order[np.where(same_next)[0] + 1] % nT
    nb[order[same_prev]] = order[np.where(same_prev)[0] - 1] % nT
    nb = nb.reshape(3, nT).T  # Kante j von Dreieck t: Ecken j -> j+1
    convex = np.zeros((nT, 3), bool)
    cen = T.mean(1)
    for j in range(3):
        o = nb[:, j]
        ok = o >= 0
        e = T[:, (j + 1) % 3] - T[:, j]
        inw = np.cross(nout, e)
        inw *= np.sign(np.einsum("ij,ij->i", cen - T[:, j], inw))[:, None]
        inw /= np.linalg.norm(inw, axis=1, keepdims=True) + 1e-12
        # Aussenkante: die Normale des Nachbarn kippt von der eigenen Flaeche weg (auch ueber 1-cm-Fasen: je ~18 Grad)
        convex[ok, j] = np.einsum("ij,ij->i", nout[o[ok]], inw[ok]) < -0.1
    # Punkte naeher als delta an irgendeiner Aussenkante weglassen (auch die Ecke eines Nachbar-Dreiecks, das die
    # Kante nur mit einer Spitze beruehrt); die Punkte weiter innen decken die Flaeche weiter ab
    tt, jj = np.nonzero(convex)
    if not len(tt):
        return np.ones(len(pts), bool)
    A, B = T[tt, jj], T[tt, (jj + 1) % 3]
    L = np.linalg.norm(B - A, axis=1)
    n = np.clip(np.ceil(L / 0.03).astype(int), 1, 400)
    idx = np.repeat(np.arange(len(A)), n + 1)
    off = np.r_[0, np.cumsum(n + 1)[:-1]]
    u = (np.arange(len(idx)) - off[idx]) / n[idx]
    es = A[idx] + (B[idx] - A[idx]) * u[:, None]
    from scipy.spatial import cKDTree
    dist, _ = cKDTree(es).query(pts, distance_upper_bound=delta)
    return dist >= delta


def greedy_boxes(occ):
    """Belegte Voxel (bool [x, y, z]) -> Quader (x0, x1, y0, y1, z0, z1) in Voxel-Indizes (exklusive Obergrenzen)."""
    occ = occ.copy()
    X, Y, Z = occ.shape
    boxes = []
    for y in range(Y):
        layer = occ[:, y, :]
        if not layer.any():
            continue
        for x in range(X):
            for z in range(Z):
                if not occ[x, y, z]:
                    continue
                z1 = z
                while z1 + 1 < Z and occ[x, y, z1 + 1]:
                    z1 += 1
                x1 = x
                while x1 + 1 < X and occ[x1 + 1, y, z:z1 + 1].all():
                    x1 += 1
                y1 = y
                while y1 + 1 < Y and occ[x:x1 + 1, y1 + 1, z:z1 + 1].all():
                    y1 += 1
                occ[x:x1 + 1, y:y1 + 1, z:z1 + 1] = False
                boxes.append((x, x1 + 1, y, y1 + 1, z, z1 + 1))
    return boxes


class Grid:
    def __init__(self, lo, hi, s):
        self.lo = np.floor(np.asarray(lo) / s) * s - s
        self.s = s
        self.shape = tuple(int(v) for v in np.ceil((np.asarray(hi) - self.lo) / s) + 2)
        self.occ = np.zeros(self.shape, bool)

    def idx(self, p):
        return np.floor((p - self.lo) / self.s).astype(int)

    def mark(self, pts):
        i = self.idx(pts)
        ok = np.all((i >= 0) & (i < np.array(self.shape)), 1)
        i = i[ok]
        self.occ[i[:, 0], i[:, 1], i[:, 2]] = True

    def solid(self, p):
        i = self.idx(np.atleast_2d(p))
        ok = np.all((i >= 0) & (i < np.array(self.shape)), 1)
        r = np.zeros(len(i), bool)
        j = i[ok]
        r[ok] = self.occ[j[:, 0], j[:, 1], j[:, 2]]
        fine = getattr(self, "fine", None)
        if fine is not None:
            r |= fine.solid(p)
        return r


class Heights:
    """Begehbare Hoehen je 0,25-m-Spalte aus den Roadway-Dreiecken (mehrere Ebenen je Spalte)."""

    def __init__(self, R, s=0.25):
        self.s = s
        self.col = defaultdict(list)
        pts = sample_tris(R, s * 0.7)
        ij = np.floor(pts[:, [0, 2]] / s).astype(int)
        order = np.lexsort((pts[:, 1], ij[:, 1], ij[:, 0]))
        for (i, j), y in zip(map(tuple, ij[order]), pts[order, 1]):
            c = self.col[(i, j)]
            if not c or y - c[-1] > 0.3:
                c.append(y)
            else:
                c[-1] = max(c[-1], y)

    def near(self, x, z, y, tol):
        """Begehbare Hoehe an (x, z) nahe y (|dy| <= tol), sonst None."""
        best = None
        i, j = int(math.floor(x / self.s)), int(math.floor(z / self.s))
        for di in (0, -1, 1):
            for dj in (0, -1, 1):
                for h in self.col.get((i + di, j + dj), ()):
                    if abs(h - y) <= tol and (best is None or abs(h - y) < abs(best - y)):
                        best = h
            if best is not None and di == 0:
                break
        return best

    def levels(self, x, z):
        return list(self.col.get((int(math.floor(x / self.s)), int(math.floor(z / self.s))), ()))


def clear(G, x, y, z, lo=0.6, hi=1.7):
    return not G.solid(np.array([[x, y + lo, z], [x, y + (lo + hi) / 2, z], [x, y + hi, z]])).any()


def walk_ok(H, G, a, b):
    """Weg von a nach b begehbar? Schritte 0,25 m, Hoehensprung <= 0,4 m, Kopffreiheit. -> Hoehen-Funktion oder None."""
    d = np.array(b) - np.array(a)
    L = math.hypot(d[0], d[2])
    n = max(2, int(L / 0.25))
    y = a[1]
    for k in range(1, n + 1):
        t = k / n
        x, z = a[0] + d[0] * t, a[2] + d[2] * t
        h = H.near(x, z, y, 0.4)
        if h is None or not clear(G, x, h, z):
            return False
        y = h
    return abs(y - b[1]) < 0.3


# ---------------------------------------------------------------------------------------------------------------

def main():
    exp, npzdir, texdir, stage = (Path(a) for a in sys.argv[1:5])
    global STAGE
    STAGE = stage
    stage.mkdir(parents=True, exist_ok=True)
    report = []
    z0 = 36.02  # Oberkante des Schachtrings (SM_Junction01a_Top, 36,0 m) knapp unter dem Gelaende
    D = assemble(exp, npzdir, z0, report)
    D["z0"] = z0
    # Buendig vergrabene Teile (Lueftungsrohr Pipe02a_Top, Rohrbogen) ausserhalb der Schachtoeffnung: ihre Oberseite
    # liegt in Unreal genau auf Bodenhoehe, bei uns je nach Gelaende (+-0,3 m) knapp darueber oder darunter. Darueber
    # flimmert sie mit dem Gelaende, darunter haelt die Engine sie fuer Hoehle und zeichnet sie schwarz (11.11.,
    # fabdemo23: schwarze Flaechen mit Gras darauf neben dem Schacht). Das Gelaende ist dort die Oberflaeche: weg damit.
    sc0 = to_game(np.array([[-31.0, 0.0, z0]]), z0)[0]
    cP = D["P"].mean(1)
    ymax = np.full(len(D["INSTS"]), -1e9)
    np.maximum.at(ymax, D["INST"], D["P"][:, :, 1].max(1))
    rin = np.hypot(cP[:, 0] - sc0[0], cP[:, 2] - sc0[2])
    cut = (ymax[D["INST"]] < 0.6) & (rin > 12.75 * SCALE + 0.3) & (D["P"][:, :, 1].min(1) > -0.8)
    if cut.any():
        report.append(f"Buendig vergraben, an der Oberflaeche entfernt: {int(cut.sum())} Dreiecke "
                      + ", ".join(f"{k} {v}" for k, v in Counter(D['NAME'][cut].astype(str)).most_common(5)))
        for k in ("P", "N", "UV", "M", "NAME", "INST"):
            D[k] = D[k][~cut]
    load_decal_text(exp)
    add_decals(D, z0, report)
    add_water(D, z0, report)
    # Fahrkorb: eigenes Objekt (aufzug.sqs), aus den Zellen heraus
    EL = elevator_parts(D, report)
    if EL:
        EL.update({k: D[k][EL["sel"]] for k in ("P", "N", "UV", "M")})
        keep = ~EL["mask"]
        for k in ("P", "N", "UV", "M", "NAME", "INST"):
            D[k] = D[k][keep]
    # Schachttore (SM_Elevator01a_Gate): eigene Objekte, die sich mit dem Korb heben (14.11., Eigentuemer: "die
    # Aufzugstuer oben soll aufgehen, nach oben"). Unreal zeigt unten ein geschlossenes und oben ein gehobenes Tor.
    TORE = None
    gates = sorted([k for k, i in enumerate(D["INSTS"]) if i[0] == "SM_Elevator01a_Gate"], key=lambda k: D["INSTS"][k][3][2])
    if EL and len(gates) >= 2:
        gsel = D["INST"] == gates[0]
        go = to_game(np.array([D["INSTS"][gates[0]][3]]), z0)[0]
        # Schilder am Gitter ("Keep clear", "Keep locked") fahren mit (14.11.: blieben beim Heben haengen)
        cP_ = D["P"].mean(1)
        signs = []
        for gk in gates:
            gq = D["P"][D["INST"] == gk].reshape(-1, 3)
            gm_ = gq.mean(0)
            _, _, gvt_ = np.linalg.svd(gq - gm_, full_matrices=False)
            glo_, ghi_ = ((gq - gm_) @ gvt_.T).min(0) - 0.15, ((gq - gm_) @ gvt_.T).max(0) + 0.15
            for sk, inst_ in enumerate(D["INSTS"]):
                if "Sign" not in inst_[0]:
                    continue
                sm_ = D["INST"] == sk
                if not sm_.any():
                    continue
                pr_ = (cP_[sm_].mean(0) - gm_) @ gvt_.T
                if np.all(pr_ > glo_) and np.all(pr_ < ghi_):
                    signs.append((sk, gk))
        for sk, gk in signs:
            if gk == gates[0]:
                gsel = gsel | (D["INST"] == sk)
        Pg = D["P"][gsel]
        TORE = dict({k: D[k][gsel] for k in ("P", "N", "UV", "M")}, origin=go, dy=float(go[1] - EL["origin"][1]))
        gmask = np.isin(D["INST"], gates + [sk for sk, _ in signs])
        report.append("Schachttore: Schilder am Gitter: " + ", ".join(f"{D['INSTS'][sk][0]} (Tor {gates.index(gk) + 1})"
                                                                for sk, gk in signs))
        for k in ("P", "N", "UV", "M", "NAME", "INST"):
            D[k] = D[k][~gmask]
        report.append(f"Schachttore: {len(gates)} -> eigene Objekte (unten geschlossen, Hub 2,4 m), {int(gsel.sum())} Dreiecke")
    # Korblampe (SM_Light02a ueber dem unteren Korb): faehrt mit dem Korb und wird beim Fahren zur Rundumleuchte
    # (14.11., Eigentuemer). Ihr Licht bleibt in lights.sqs; aufbau.sqs haengt es an den Speicherpunkt "lampe".
    if EL:
        oc_ = EL["origin"]
        cs_ = EL["corners"] + oc_
        best = None
        for lk, inst_ in enumerate(D["INSTS"]):
            if not inst_[0].startswith("SM_Light"):
                continue
            lm_ = D["INST"] == lk
            if not lm_.any():
                continue
            lc_ = D["P"][lm_].reshape(-1, 3).mean(0)
            if (cs_[:, 0].min() - 0.5 < lc_[0] < cs_[:, 0].max() + 0.5 and cs_[:, 2].min() - 0.5 < lc_[2] < cs_[:, 2].max() + 0.5
                    and 1.5 < lc_[1] - oc_[1] < 4.5):
                best = (lk, lc_)
        if best:
            lm_ = D["INST"] == best[0]
            for k in ("P", "N", "UV", "M"):
                EL[k] = np.concatenate([EL[k], D[k][lm_]])
            lights_ = [to_game(np.array([l["pos_m"]], float), z0)[0] for l in D["layout"]["lights"]
                       if "Directional" not in l["kind"] and "Sky" not in l["kind"]]
            lp_ = min(lights_, key=lambda q: np.linalg.norm(q - best[1]))
            EL["lampe"] = lp_ if np.linalg.norm(lp_ - best[1]) < 0.6 else best[1]
            # Leuchtkopf und Achse der wandmontierten Lampe (18.11., Eigentuemer: "Setze den Befestigungs- und
            # Drehpunkt direkt an die Lampe ... in dessen lokalen Koordinaten"). SM_Light02a steht lokal entlang +y aus
            # der Wand (Fuss y = 0, Glas y 0,08-0,22, Radius 0,056): Kopfmitte, Achsenende und zwei Querachsen.
            EL["kopf"] = to_game(D["INSTS"][best[0]].w(np.array([[0, 0.15, 0], [0, 1.15, 0], [1, 0.15, 0], [0, 0.15, 1]], float)), z0)
            for k in ("P", "N", "UV", "M", "NAME", "INST"):
                D[k] = D[k][~lm_]
            report.append(f"Korblampe: {D['INSTS'][best[0]][0]} faehrt mit, Licht bei {np.round(EL['lampe'], 2).tolist()}")
    # Tueren (SM_Door01a): eigene Objekte mit Angel im Ursprung, Aktion "Tuer auf/zu" (14.11., Eigentuemer: alle Tueren
    # sollen auf- und zugehen, auch wenn dahinter noch kein Raum liegt). Zu = Richtung des Tuerrahmens.
    TUEREN = []

    def ofp_dir(Am):
        g = to_game(np.array([Am[0]]), 0.0, 1.0)[0]
        return float(np.degrees(np.arctan2(-g[2], g[0])))
    frames = [i for i in D["INSTS"] if i[0] == "SM_Door01a_FrameA"]
    for dk, inst_ in enumerate(D["INSTS"]):
        if inst_[0] != "SM_Door01a":
            continue
        dm_ = D["INST"] == dk
        if not dm_.any():
            continue
        mn_, sc_d, A_d, pm_d = inst_
        # Schilder an der Tuer ("Keep locked") drehen mit (wie am Schachtgitter)
        dq = D["P"][dm_].reshape(-1, 3)
        dm0 = dq.mean(0)
        _, _, dvt = np.linalg.svd(dq - dm0, full_matrices=False)
        dlo, dhi = ((dq - dm0) @ dvt.T).min(0) - 0.1, ((dq - dm0) @ dvt.T).max(0) + 0.1
        cPd = D["P"].mean(1)
        for sk, inst_s in enumerate(D["INSTS"]):
            if "Sign" not in inst_s[0]:
                continue
            sm_ = D["INST"] == sk
            if sm_.any():
                pr_ = (cPd[sm_].mean(0) - dm0) @ dvt.T
                if np.all(pr_ > dlo) and np.all(pr_ < dhi):
                    dm_ = dm_ | sm_
                    report.append(f"Tuer: Schild {inst_s[0]} dreht mit")
        hinge = to_game(np.array([pm_d]), z0)[0]
        d_now = ofp_dir(A_d)
        fr = [f for f in frames if np.linalg.norm(np.array(f[3]) - np.array(pm_d)) < 0.5]
        d_zu = ofp_dir(fr[0][2]) if fr else d_now
        r_ = np.radians(d_now)

        def to_model(v, r=r_):  # Welt (relativ zur Angel) -> Modell (Richtung 0)
            x, z = v[..., 0], v[..., 2]
            return np.stack([x * np.cos(r) - z * np.sin(r), v[..., 1], x * np.sin(r) + z * np.cos(r)], -1)
        TUEREN.append(dict(P=to_model(D["P"][dm_] - hinge), N=to_model(D["N"][dm_]), UV=D["UV"][dm_], M=D["M"][dm_],
                           hinge=hinge, d_now=d_now, d_zu=d_zu))
        for k in ("P", "N", "UV", "M", "NAME", "INST"):
            D[k] = D[k][~dm_]
    if TUEREN:
        report.append(f"Tueren: {len(TUEREN)} eigene Objekte (" + ", ".join(
            f"{t['d_now']:.0f}/{t['d_zu']:.0f} Grad" for t in TUEREN) + ", jetzt/zu)")
    P, NAME = D["P"], D["NAME"]
    print("Dreiecke", len(P), "Materialien", len(D["keys"]), flush=True)
    report.append(f"Dreiecke gesamt: {len(P)}, Material-Schichten: {len(D['keys'])}")

    # ---- Texturen ----
    texnames, notes, texplan = [], [], []
    tex_files = []
    for (m, L), k in sorted(D["keys"].items(), key=lambda kv: kv[1]):
        mp = D["mats"].get(VARIANTS.get(m, m)) or {}
        em = max([v for n, v in mp.get("_scalars", {}).items() if "miss" in n.lower() and "strength" in n.lower()] +
                 [max(v[:3]) for n, v in mp.get("_vectors", {}).items() if n.lower() == "emissive"] + [0.0])
        # "Emissve Strength" steht in fast allen Instanzen des Meister-Materials (meist 1: nur mit Maske wirksam).
        # Selbst leuchtend sind nur die eigenen Leucht-Schichten ("..._Light") und reine Emissive-Materialien.
        if em > 0 and (m.endswith("_Light") or "Emissive" in m):
            SHINE.add(k)
            report.append(f"Leuchtet (Emissive {em:g} in Unreal): {m}")
        short = f"m{k:02d}"
        texnames.append(f"{PREFIX}\\{short}.paa")
        texplan.append({"short": short, "mat": m, "base": VARIANTS.get(m, m), "layer": L})
        if m in DECALS:
            texplan[-1]["decal"] = DECALS[m]
        if os.environ.get("OP_FAB_NOTEX"):  # Texturen baut fab_textures.py auf dem PC aus den Originalen
            tex_files += [f"{short}.paa", f"{short}_nohq.paa"]
            continue
        lay = mat_layers(D["mats"].get(VARIANTS.get(m, m), {}))[L]
        rgba, nohq = build_texture(m, lay, texdir, notes)
        (stage / f"{short}.paa").write_bytes(paa_dxt5.paa_bytes(rgba))
        tex_files.append(f"{short}.paa")
        if nohq is not None:
            (stage / f"{short}_nohq.paa").write_bytes(paa_dxt5.paa_bytes(nohq))
            tex_files.append(f"{short}_nohq.paa")
        report.append(f"{short}: {m} Schicht {L}, {rgba.shape[1]}x{rgba.shape[0]}" +
                      (", Normalen" if nohq is not None else "") + (", Alpha" if (rgba[..., 3] < 255).any() else ""))
        print(short, m, L, flush=True)
    # Lampen ausschaltbar (15.11., Eigentuemer: "wenn alle Lampen aus sind ... haben alle kleinen Lampen noch eine
    # Textur"): Leuchtglas (SHINE) und Lampengehaeuse (fab_rvmat LAMP_BODY, Eigenleuchten) bekommen je eine
    # Aus-Fassung: dieselben Flaechen noch einmal, mit eigener Textur ohne Leuchten, als Hidden Selection
    # "fa_mNN" (sonst versteckt); die leuchtenden heissen "fl_mNN". lampen.sqs schaltet um (setObjectTexture).
    for (m, L), k in sorted(D["keys"].items(), key=lambda kv: kv[1]):
        if k in SHINE or m in LAMP_BODY_MATS:
            short = f"m{k:02d}"
            LAMP[k] = (short, len(texnames))
            texnames.append(f"{PREFIX}\\{short}_aus.paa")
            texplan.append({"short": short + "_aus", "mat": m, "base": VARIANTS.get(m, m), "layer": L, "aus": True,
                            "dunkel": 0.12 if k in SHINE else 1.0})
            tex_files.append(f"{short}_aus.paa")
            report.append(f"Lampe ausschaltbar: {short} {m} (aus: {short}_aus.paa)")
    # Korbglas (18.11.): eigene Texturen fuer "an" (hell leuchtend) und "Fahrt" (rot leuchtend), per setObjectTexture
    # auf die Hidden Selection fl_<glas> des Korbs (korblampe.sqs, rkl.sqs). Material wie das Glas (lights\, Eigenschein).
    for k in sorted(LAMP):
        m_ = next(m for (m, L), kk in D["keys"].items() if kk == k)
        if EL and k in SHINE and m_ == "MI_Prop_Light01a_Light":
            KORB_GLAS.update(short=LAMP[k][0], idx=lamp_sels().index("fl_" + LAMP[k][0]))
            for suf, tint in (("hell", [2.2, 2.0, 1.6]), ("rot", [3.0, 0.05, 0.03])):
                texplan.append({"short": f"{LAMP[k][0]}_{suf}", "mat": m_, "base": VARIANTS.get(m_, m_), "layer": "A",
                                "tint": tint})
                tex_files.append(f"{LAMP[k][0]}_{suf}.paa")
            report.append(f"Korbglas: {LAMP[k][0]} (Selection {KORB_GLAS['idx']}), Texturen _hell und _rot")
            break
    report += notes
    (stage / "texplan.json").write_text(json.dumps(texplan, indent=1))
    if VARIANTS:
        report.append("Farbvarianten ohne eigene Texturen im Export, mit der Grundvariante dargestellt: " +
                      ", ".join(f"{k} -> {v}" for k, v in sorted(VARIANTS.items())))

    # ---- Einteilung ----
    cen = P.mean(1)
    names = NAME
    un, uinv = np.unique(names.astype(str), return_inverse=True)
    walkmesh = np.array([has(n, WALK) and not has(n, NOT_WALK) for n in un])[uinv]
    fn = np.cross(P[:, 1] - P[:, 0], P[:, 2] - P[:, 0])
    fl = np.linalg.norm(fn, axis=1) + 1e-12
    ny = -fn[:, 1] / fl  # Normale nach aussen = -cross
    # Runde Tunnelwaende (11.11., Eigentuemer: "an den runden Tunnelwaenden wackelt die Einheit"): zwischen
    # ny 0,5 und 0,7 war die Flaeche weder Roadway noch Kollision -- wer dort hinkam, stand auf nichts und die Engine
    # zog ihn hin und her. Jetzt durchgehend: bis 57 Grad Roadway, steiler Kollision.
    walk = walkmesh & (ny > 0.55)
    solidmesh = np.array([(not has(n, NO_SOLID)) or has(n, SOLID_KEEP) for n in un])[uinv]
    solid = solidmesh & ~(walkmesh & (ny > 0.55))
    # Kollision (09.11. nachmittags, Eigentuemer: "zappelt auf der Schiene", "durch die engen Gelaender komme ich nicht"):
    # nur die grossen Schalen (Tunnel, Halle, Treppenstufen, Boeden) als 0,5-m-Voxel hinter der Flaeche. Alle anderen
    # festen Teile (Gelaender, Gerueste, Faesser, Kisten, Schraenke, Zug) als je ein enger, gedrehter Quader pro
    # zusammenhaengendem Stueck (prop_obbs): ein Voxel blaehte ein 4-cm-Gelaender auf 0,5-1 m auf und schloss die
    # Durchgaenge, und es sind viel weniger Teile (jedes Teil kostet die Simulation der Soldaten in jedem Takt).
    # Gelaender der Laufflaechen (Plattform-Gelaender) sind Teil-Quader, keine Voxel: ein Voxel blaehte sie auf 1 m auf
    envmesh = np.array([(has(n, WALK) and not has(n, NOT_WALK)) or n.startswith(ENV) for n in un])[uinv]
    trackmesh = np.array(["Track" in n for n in un])[uinv]
    walk = walk & ~trackmesh  # Schienenkoepfe 12-16 cm ueber den Schwellen: der Soldat sprang von Kante zu Kante
    extra_road = track_roads(D)
    report.append(f"Gleise: {len(extra_road) // 2} ebene Laufflaechen statt Schienen/Schwellen im Roadway")
    obbs = prop_obbs(D, solidmesh, envmesh, report)
    solid = solid & envmesh
    lo = P.reshape(-1, 3).min(0) - 1
    hi = P.reshape(-1, 3).max(0) + 1
    lo[[0, 2]] = np.floor(lo[[0, 2]] / CELL) * CELL - CELL  # Zellgrenzen liegen im Gitter
    hi[[0, 2]] = np.ceil(hi[[0, 2]] / CELL) * CELL + CELL
    G = Grid(lo, hi, VOX)
    # Kollision hinter die sichtbare Flaeche schieben (gegen die Aussennormale, ins Erdreich): die groben
    # Quader (GFAKTOR x 0,5 m) sollen den Raum im Tunnel nicht verkleinern
    push = 0.3 if GFAKTOR == 1 else VOX * GFAKTOR * 0.6
    Ps = P[solid]
    nout = -fn[solid] / fl[solid, None]
    wall_raw, wall_t = sample_tris(Ps, VOX * 0.4, ids=True)
    wpts_all = sample_tris(np.concatenate([P[walk], extra_road]) if len(extra_road) else P[walk], 0.2)
    # Stufenkanten, Gitterstaebe, Bodenfugen unter einem Laufweg: keine Kollision (der Roadway traegt)
    wm = walkmesh[solid][wall_t]
    drop = np.zeros(len(wall_raw), bool)
    drop[wm] = under_walk(wall_raw[wm], wpts_all)
    report.append(f"Kollision: {int(drop.sum())} von {len(wall_raw)} Wandpunkten unter Laufflaechen weggelassen "
                  "(Stufen, Gitter, Fugen)")
    wall_raw, wall_t = wall_raw[~drop], wall_t[~drop]
    G.mark(wall_raw - nout[wall_t] * push)
    # Ein 0,5-m-Voxel ragt bis 0,2 m vor die Wand und an Kanten bis 0,5 m zur Seite: in Tueren (1,3 m) und an
    # Treppen blieb so kaum Platz ("unsichtbare Waende in zwei Gaengen, durch nur rennend", 14.11.). Wo ein Voxel in
    # den Koerperraum ueber einer Lauf-Flaeche ragt (0,4-1,8 m), ersetzen ihn 0,25-m-Voxel aus Wandpunkten, die an
    # Aussenkanten 0,15 m nach innen gerueckt sind: 0,05-0,3 m hinter der Wand, hoechstens ~0,1 m ueber Ecken hinaus.
    body = np.zeros(G.shape, bool)
    for dy in np.arange(0.4, 1.81, 0.2):
        i_ = G.idx(wpts_all + [0, dy, 0])
        ok = np.all((i_ >= 0) & (i_ < np.array(G.shape)), 1)
        body[i_[ok, 0], i_[ok, 1], i_[ok, 2]] = True
    C = G.occ & body
    G.occ_full = G.occ.copy()  # Sicht/Feuer behalten die groben Quader
    G.occ &= ~C
    G2 = Grid.__new__(Grid)
    G2.lo, G2.s, G2.shape = G.lo.copy(), VOX / 2, tuple(2 * v for v in G.shape)
    G2.occ = np.zeros(G2.shape, bool)
    pc = G.idx(wall_raw - nout[wall_t] * push)
    okc = np.all((pc >= 0) & (pc < np.array(G.shape)), 1)
    inC = np.zeros(len(wall_raw), bool)
    inC[okc] = C[pc[okc, 0], pc[okc, 1], pc[okc, 2]]
    # dichtere Punkte fuer das feine Gitter (0,1 m), nur dort
    tsel = np.unique(wall_t[inC])
    fpts, ft = sample_tris(Ps[tsel], 0.1, ids=True)
    ft = tsel[ft]
    keep_e = inset_convex(Ps, nout, fpts, ft, 0.15)
    fpts, ft = fpts[keep_e], ft[keep_e]
    fpts = fpts - nout[ft] * push
    pc = G.idx(fpts)
    okc = np.all((pc >= 0) & (pc < np.array(G.shape)), 1)
    keepf = np.zeros(len(fpts), bool)
    keepf[okc] = C[pc[okc, 0], pc[okc, 1], pc[okc, 2]]
    G2.mark(fpts[keepf])
    G.fine = G2
    report.append(f"Kollision: {int(C.sum())} Voxel ragten in den Koerperraum -> {int(G2.occ.sum())} 0,25-m-Voxel")
    # Reichweite: nur Voxel bis 2,5 m ueber einer Lauf-Flaeche (und 1 m daneben) braucht die Kollision der Soldaten;
    # Decken, hohe Schachtwaende und die obere Tunnelroehre erreicht niemand. Sicht- und Feuergeometrie behalten alles.
    walkpts = sample_tris(np.concatenate([P[walk], extra_road]) if len(extra_road) else P[walk], VOX * 0.5)
    wi = G.idx(walkpts)
    REACH = np.zeros(G.shape, bool)
    for dy in range(-1, int(round(2.5 / VOX)) + 1):
        j = wi + [0, dy, 0]
        ok = np.all((j >= 0) & (j < np.array(G.shape)), 1)
        REACH[j[ok, 0], j[ok, 1], j[ok, 2]] = True
    from scipy import ndimage
    REACH = ndimage.binary_dilation(REACH, structure=np.ones((5, 1, 5), bool))  # +-1 m seitlich
    G.reach = REACH
    # Teil-Quader nur, wo man hinkommt (Gerueste, Rahmen und Gelaender ueber Kopf zaehlen nicht)
    def reach_any(c):
        q = np.concatenate([c, c.mean(0, keepdims=True)])
        i_ = G.idx(q)
        ok = np.all((i_ >= 0) & (i_ < np.array(G.shape)), 1)
        return bool(REACH[i_[ok, 0], i_[ok, 1], i_[ok, 2]].any())
    n0 = len(obbs)
    obbs = [o for o in obbs if reach_any(o)]
    report.append(f"Teil-Quader in Reichweite: {len(obbs)} von {n0}")
    if os.environ.get("OP_FAB_DIAG"):  # Pruefdaten fuer koll_pruef.py (Hindernisse mitten im Laufweg)
        import pickle
        with open(os.environ["OP_FAB_DIAG"], "wb") as fh:
            pickle.dump(dict(lo=G.lo, occ=G.occ, fine=G.fine.occ, obbs=obbs, wpts=wpts_all), fh)
    report.append(f"Kollision: {int((G.occ & REACH).sum())} von {int(G.occ.sum())} Voxeln in Reichweite der Laufflaechen")
    F = Grid(lo, hi, VOX)  # Boeden fuer die Feuergeometrie
    F.mark(sample_tris(P[walk], VOX * 0.4) - [0, 0.1, 0])
    print("Voxel", G.occ.sum(), F.occ.sum(), flush=True)
    H = Heights(np.concatenate([P[walk], extra_road]) if len(extra_road) else P[walk])
    print("Hoehenspalten", len(H.col), flush=True)
    LAD = ladder_chains(D, G, H, report)

    ci = np.floor(cen[:, 0] / CELL).astype(int)
    cj = np.floor(cen[:, 2] / CELL).astype(int)
    cells = sorted(set(zip(ci.tolist(), cj.tolist())))

    # ---- Wege: Knoten auf dem 2-m-Raster (ungerade Meter), Kanten zu den 8 Nachbarn ----
    nodes = {}  # (gx, gz, ebene) -> (x, y, z)
    xs = np.arange(math.floor(lo[0] / 2) * 2 + 1, hi[0], 2.0)
    zs = np.arange(math.floor(lo[2] / 2) * 2 + 1, hi[2], 2.0)
    for x in xs:
        for z in zs:
            for k, h in enumerate(H.levels(x, z)):
                if clear(G, x, h, z, 0.4, 1.8) and not G.solid(np.array([[x, h + 0.2, z]]))[0]:
                    nodes[(int(x), int(z), k)] = (float(x), float(h), float(z))
    byxz = defaultdict(list)
    for key, p in nodes.items():
        byxz[(key[0], key[1])].append(key)
    links = []
    for key, a in nodes.items():
        for dx, dz in ((2, 0), (0, 2), (2, 2), (2, -2)):
            for k2 in byxz.get((key[0] + dx, key[1] + dz), ()):
                b = nodes[k2]
                if abs(b[1] - a[1]) > 1.6:
                    continue
                if walk_ok(H, G, a, b):
                    links.append((key, k2))
    print("Wegknoten", len(nodes), "Kanten", len(links), flush=True)
    report.append(f"KI-Wege: {len(nodes)} Knoten, {len(links)} Kanten")
    (stage / "wege.json").write_text(json.dumps({"nodes": {"%d,%d,%d" % k: v for k, v in nodes.items()},
                                                 "links": [["%d,%d,%d" % a, "%d,%d,%d" % b] for a, b in links],
                                                 "walk": [[float(c[0]), float(c[2]), float(c[1])] for c in
                                                          P[walk].mean(1)[::7]]}))

    def cell_of(p):
        return (int(math.floor(p[0] / CELL)), int(math.floor(p[2] / CELL)))

    # ---- Lichter ----
    lights = []
    for l in D["layout"]["lights"]:
        if "Directional" in l["kind"] or "Sky" in l["kind"]:
            continue
        g = to_game(np.array([l["pos_m"]], float), z0)[0]
        col = tuple(float(c) for c in l.get("color_srgb", (1, 1, 1))[:3])
        if l.get("use_temperature"):  # 30 der 45 Lampen: 2500 K (warmes Orange); color_srgb ist dann nur weiss
            col = tuple(c * k for c, k in zip(col, kelvin_rgb(float(l.get("temperature", 6500.0)))))
        cone, reach, d = 0.0, 0.0, None
        if FAB_SPOTS:
            reach = float(l.get("attenuation_radius", 0.0) or 0.0)
            if "Spot" in l.get("kind", "") and l.get("axes"):
                f = l["axes"][0]  # Unreal-Spots strahlen entlang ihrer Vorwaertsachse
                d = np.array([f[0], f[2], -f[1]], float)  # wie to_game, ohne Verschiebung
                n = float(np.linalg.norm(d))
                if n > 1e-6:
                    d = d / n
                    cone = float(l.get("outer_cone_angle", 44.0))
                else:
                    d = None
        lights.append((g, col + (lamp_brightness(l), round(cone, 2), round(reach, 2)), d, lamp_source_radius(l)))
    report.append(f"Leuchten: {len(lights)}")

    # ---- Schacht: sichtbares Loch (Ring innen r ~ 13 m um Unreal (-31, 0)) ----
    shaft_c = to_game(np.array([[-31.0, 0.0, z0]]), z0)[0]
    shaft_r = 12.75 * SCALE
    shaft_cell = cell_of(shaft_c)

    # Quader/Laufflaechen, deren Mitte in keiner Zelle liegt, gehoeren zur naechsten
    cellset = set(cells)

    def near_cell(p):
        c = cell_of(p)
        if c in cellset:
            return c
        return min(cells, key=lambda q: (q[0] + 0.5 - p[0] / CELL) ** 2 + (q[1] + 0.5 - p[2] / CELL) ** 2)
    cell_of_obj = near_cell

    # ---- Zellen schreiben ----
    classes = []
    allp = set()
    cell_parts = {}
    road_total = [0, 0]
    for (i, j) in cells:
        sel = np.where((ci == i) & (cj == j))[0]
        origin = np.array([(i + 0.5) * CELL, 0.0, (j + 0.5) * CELL])
        chunks = visual_chunks_spatial(sel, D, MAX_VERTS)
        base = f"fd_{i + 20}_{j + 20}"
        cell_parts[(i, j)] = []
        # Roadway in Stuecke zu hoechstens ROAD_MAX Dreiecken auf die Teile verteilt: ein grosser Roadway-LOD
        # (fd_17_20: 55000 Dreiecke) kommt aus der ODOL-Umwandlung kaputt zurueck (LZW-Pruefsumme, 09.11.)
        road = sel[walk[sel]]
        if ROAD_EINFACH and len(road):
            # 13.11.: Roadway vereinfacht (fab_roadway.py). Die Unreal-Boeden direkt kosteten jede Hoehenabfrage der
            # Engine bis 52 000 Flaechenpruefungen und die Wegplanung ~650 ms (koll2). Teilstuecke nach x sortiert.
            rt = fab_roadway.simplify(P[road])
            report.append(f"Zelle {i},{j}: Roadway {len(road)} -> {len(rt)} Dreiecke (vereinfacht)")
            road_total[0] += len(road); road_total[1] += len(rt)
            nroad = min(len(chunks) + 1, max(1, -(-len(rt) // ROAD_MAX)))
            order = np.argsort(rt.mean(1)[:, 0]) if len(rt) else np.zeros(0, int)
            roads = [rt[k] for k in np.array_split(order, nroad)]
            road_p = None
        else:
            nroad = min(len(chunks) + 1, max(1, -(-len(road) // ROAD_MAX)))
            roads = np.array_split(road, nroad)
            road_p = P
        if nroad < -(-(len(roads[0]) * nroad) // ROAD_MAX):
            report.append(f"Zelle {i},{j}: Roadway {len(road)} Dreiecke auf {nroad} Teile verteilt (mehr als {ROAD_MAX} je Teil)")
        # Schatten wirft nur, was die Sonne durch den Schacht trifft; sonst kostet es nur (3-4 Mio. Dreiecke je Kaskade)
        noshadow = math.hypot(origin[0] - shaft_c[0], origin[2] - shaft_c[2]) > SHADOW_R
        cell_obbs = [o for o in obbs if cell_of_obj(o.mean(0)) == (i, j)]
        # Teil-Quader in die Optik-Teile (8 x 6 x 8 m) der Naehe: so sind es je Teil wenige (die Engine nimmt 999
        # Komponenten je Teil; der Treppenturm allein hat ~900), und die Kollision prueft nur Teile in der Naehe
        chunk_obbs = defaultdict(list)
        if chunks:
            ocs = np.array([c[4] for c in chunks])
            for o in cell_obbs:
                chunk_obbs[int(np.argmin(np.linalg.norm(ocs - o.mean(0), axis=1)))].append(o)
            cell_obbs = []
        cell_road = [t for t in extra_road if cell_of_obj(t.mean(0)) == (i, j)]
        # Teil 0 der Zelle: nur die Funktion (Kollision, Loch, Leuchten, Roadway, Wege), sichtbar ein winziges Dreieck.
        # Die Optik liegt in kleinen Teilen (8 x 6 x 8 m) mit eigenem Mittelpunkt: so verwirft die Verdeckungsrechnung
        # alles hinter den Tunnelwaenden. Vorher zeichnete die Grafikkarte in jedem Bild 3-5 Mio. Dreiecke, fast die
        # ganze Anlage (fabdemo20), weil jedes Zellteil von der Oberflaeche bis 40 m tief reichte.
        tiny = np.array([[[0.0, -60.0, 0.0], [0.01, -60.0, 0.0], [0.0, -60.0, 0.01]]])
        lods = [visual_lod(tiny, np.tile([0.0, 1.0, 0.0], (1, 3, 1)), np.zeros((1, 3, 2)), np.zeros(1, int), texnames,
                           noshadow=True)]
        spill = []
        lods += functional_lods(i, j, origin, sel, D, G, F, walk, nodes, links, cell_of, lights,
                                None, shaft_r, report, roads[0], cell_obbs, cell_road, road_p, spill=spill)
        if spill and chunks:
            ocs = np.array([c[4] for c in chunks])
            for o in spill:
                chunk_obbs[int(np.argmin(np.linalg.norm(ocs - o.mean(0), axis=1)))].append(o)
        (stage / (base + ".p3d")).write_bytes(mlod(lods))
        classes.append((base, origin, True))
        cell_parts[(i, j)].append(base)
        for n, (ids, Pc, Nc, UVc, oc) in enumerate(chunks, 1):
            name = f"{base}_t{n}"
            lods = [visual_lod(Pc, Nc, UVc, D["M"][ids], texnames, noshadow=noshadow)]
            g = kit.Lod(kit.RES_GEOMETRY)
            mine_o = chunk_obbs.get(n - 1, [])[:990]
            if mine_o:
                g.mass = 5000.0
                for k, c in enumerate(mine_o, 1):
                    obb_faces(g, c - oc, "Component%02d" % k)
                g.props += [("class", "house"), ("dammage", "no"), ("map", "hide"), ("canocclude", "0")]
            else:
                g.point((0.0, 0.0, 0.0), "op_anker")
            g.props += [("autocenter", "0")]
            lods.append(kit_lod_bytes(g.build()))
            if n < nroad:
                lods.append(roadway_lod(roads[n], road_p, oc))
            (stage / (name + ".p3d")).write_bytes(mlod(lods))
            classes.append((name, oc, False))
            cell_parts[(i, j)].append(name)
        print("Zelle", i, j, len(sel), "Dreiecke,", len(chunks), "Teil(e)", flush=True)
    report.append(f"Zellen: {len(cells)}, Objekte: {len(classes)}")
    if road_total[0]:
        report.append(f"Roadway gesamt: {road_total[0]} -> {road_total[1]} Dreiecke (fab_roadway.py)")

    # ---- Schacht: eigenes Objekt nur fuer das sichtbare Geländeloch ----
    # Die Decke (terrain_hole_ceiling) einer Zelle gilt fuer ALLE Loecher ihres Modells. Lag das runde Schachtloch in
    # der Zelle, schnitt es das Gelaende nur dort weg, wo es tiefer als die Decke (5 cm unter der Oberkante) lag: auf
    # leicht geneigtem Boden ein halber Kreis (09.11., fabdemo12: von unten Gras und Erde ueber dem Schacht). Hier ohne
    # Decke; der Roadway (ein Hole braucht einen Boden) ist ein winziges Dreieck 2 cm unter dem tiefsten Schachtboden.
    rw = P[walk].mean(1)
    inr = np.hypot(rw[:, 0] - shaft_c[0], rw[:, 2] - shaft_c[2]) < shaft_r
    floor_y = float(rw[inr, 1].min()) - 0.02 if inr.any() else -40.0
    so = np.array([shaft_c[0], 0.0, shaft_c[2]])
    tri = np.array([[[0.0, floor_y - 0.5, 0.0], [0.05, floor_y - 0.5, 0.0], [0.0, floor_y - 0.5, 0.05]]])
    lods = [visual_lod(tri, np.tile([0.0, 1.0, 0.0], (1, 3, 1)), np.zeros((1, 3, 2)), np.zeros(1, int), texnames)]
    g = kit.Lod(kit.RES_GEOMETRY)
    g.point((0.0, 0.0, 0.0), "op_anker")
    g.props += [("autocenter", "0"), ("class", "house"), ("dammage", "no"), ("map", "hide"), ("canocclude", "0")]
    lods.append(kit_lod_bytes(g.build()))
    m = kit.Lod(kit.RES_MEMORY)
    for k in range(16):  # die Engine nimmt 3-16 Punkte je Loch
        a = 2 * math.pi * k / 16
        m.point((shaft_r * math.cos(a), 0.0, shaft_r * math.sin(a)), "terrain_hole")
    lods.append(kit_lod_bytes(m.build()))
    r = kit.Lod(kit.RES_ROADWAY)
    r.face(kit.face_into([(0.0, floor_y, 0.0), (0.05, floor_y, 0.0), (0.0, floor_y, 0.05)], np.array([0, -1.0, 0])))
    lods.append(kit_lod_bytes(r.build()))
    (stage / "fd_schacht.p3d").write_bytes(mlod(lods))
    classes.append(("fd_schacht", so, False))

    # ---- Dunkelkasten: schwarze Innenwaende um die ganze Anlage (unter der Erde) ----
    # Wo die Demo-Karte offen endet (Tunnelenden, Gaenge), sah man aus dem Tunnel heraus Himmel, Nebel und die
    # Unterseite des Gelaendes (09.11., fabdemo14: Gruen am Ende des Ziegelgangs). In Unreal ist dort Dunkel. Der
    # Kasten ist nur sichtbar (keine Kollision), schwarz und "shining" (kein Licht hellt ihn auf), oben mit einem
    # Fenster ueber dem Schacht und seinem Ring (dort steht Geometrie bis ueber die Erde).
    Pall = P.reshape(-1, 3)
    blo, bhi = Pall.min(0) - 1.5, Pall.max(0) + 1.5
    top = -3.0
    above = Pall[(Pall[:, 1] > top)]
    hx = float(np.max(np.abs(above[:, [0, 2]] - shaft_c[[0, 2]]))) + 0.5 if len(above) else shaft_r + 1
    x0, x1, z0b, z1b, y0 = blo[0], bhi[0], blo[2], bhi[2], blo[1]
    sx0, sx1, sz0, sz1 = shaft_c[0] - hx, shaft_c[0] + hx, shaft_c[2] - hx, shaft_c[2] + hx
    quads = [  # je vier Ecken (x, y, z)
        [(x0, y0, z0b), (x1, y0, z0b), (x1, y0, z1b), (x0, y0, z1b)],          # Boden
        [(x0, y0, z0b), (x1, y0, z0b), (x1, top, z0b), (x0, top, z0b)],        # Sued
        [(x0, y0, z1b), (x1, y0, z1b), (x1, top, z1b), (x0, top, z1b)],        # Nord
        [(x0, y0, z0b), (x0, y0, z1b), (x0, top, z1b), (x0, top, z0b)],        # West
        [(x1, y0, z0b), (x1, y0, z1b), (x1, top, z1b), (x1, top, z0b)],        # Ost
    ]
    for ax0, ax1, az0, az1 in ((x0, x1, z0b, sz0), (x0, x1, sz1, z1b), (x0, sx0, sz0, sz1), (sx1, x1, sz0, sz1)):
        if ax1 > ax0 and az1 > az0:  # Decke ohne das Schachtfenster
            quads.append([(ax0, top, az0), (ax1, top, az0), (ax1, top, az1), (ax0, top, az1)])
    do = np.array([(x0 + x1) / 2, 0.0, (z0b + z1b) / 2])
    tris = []
    for q in quads:
        q = np.array(q) - do
        for t in ((0, 1, 2), (0, 2, 3), (0, 2, 1), (0, 3, 2)):  # beidseitig
            tris.append(q[list(t)])
    tris = np.array(tris)
    nrm_d = np.tile([0.0, 1.0, 0.0], (len(tris), 3, 1))
    dark_names = texnames + [f"{PREFIX}\\schwarz.paa"]
    SHINE.add(len(texnames))
    dl = [visual_lod(tris, nrm_d, np.zeros((len(tris), 3, 2)), np.full(len(tris), len(texnames)), dark_names,
                     noshadow=True)]
    SHINE.discard(len(texnames))
    g = kit.Lod(kit.RES_GEOMETRY)
    g.point((0.0, 0.0, 0.0), "op_anker")
    g.props += [("autocenter", "0"), ("class", "house"), ("dammage", "no"), ("map", "hide"), ("canocclude", "0")]
    dl.append(kit_lod_bytes(g.build()))
    (stage / "fd_dunkel.p3d").write_bytes(mlod(dl))
    import paa_dxt5
    (stage / "schwarz.paa").write_bytes(paa_dxt5.paa_bytes(np.zeros((8, 8, 3), np.uint8), dxt1=True))
    tex_files.append("schwarz.paa")
    classes.append(("fd_dunkel", do, False))
    report.append(f"Dunkelkasten: x {x0:.1f}..{x1:.1f}, z {z0b:.1f}..{z1b:.1f}, y {y0:.1f}..{top}, Schachtfenster +-{hx:.1f} m")
    report.append(f"Schachtloch: eigenes Objekt fd_schacht, r = {shaft_r} m, Boden {floor_y:.2f} m")

    # ---- Leitern, Aufzug, Rufknoepfe: kleine eigene Objekte ----
    def tiny_lods(geo_extra=None, mem=None, road=None):
        t = np.array([[[0.0, -0.05, 0.0], [0.01, -0.05, 0.0], [0.0, -0.05, 0.01]]])
        ls = [visual_lod(t, np.tile([0.0, 1.0, 0.0], (1, 3, 1)), np.zeros((1, 3, 2)), np.zeros(1, int), texnames,
                         noshadow=True)]
        g = kit.Lod(kit.RES_GEOMETRY)
        if geo_extra:
            g.mass = 5000.0
            geo_extra(g)
        else:
            g.point((0.0, 0.0, 0.0), "op_anker")
        g.props += [("autocenter", "0"), ("class", "house"), ("dammage", "no"), ("map", "hide"), ("canocclude", "0")]
        ls.append(kit_lod_bytes(g.build()))
        if mem:
            mm = kit.Lod(kit.RES_MEMORY)
            for pnt, nm in mem:
                mm.point(tuple(float(v) for v in pnt), nm)
            ls.append(kit_lod_bytes(mm.build()))
        if road is not None:
            ls.append(road)
        return ls
    for k, (lb, lt) in enumerate(LAD, 1):
        name = f"fd_leiter{k}"
        (stage / (name + ".p3d")).write_bytes(mlod(tiny_lods(mem=[((0, 0, 0), "lb"), (lt - lb, "lt")])))
        classes.append((name, np.round(lb, 3), False))
        EXTRA_CFG[name] = '\t\tladders[] = {{"lb", "lt"}};\n'
    if EL:
        oc = EL["origin"]
        cs = EL["corners"]
        fy = float(cs[0][1])
        lods = [visual_lod(EL["P"] - oc, EL["N"], EL["UV"], EL["M"], texnames)]
        car_mesh = D["cache"]["SM_Elevator01a"]
        _, sc_, A_, pm_ = D["INSTS"][EL["inst"]]
        walls = []
        lo_l = car_mesh["pos"].min(0)
        for c in _local_obbs(car_mesh["pos"], car_mesh["tri"]):
            # Waende des Korbs (ohne die offene Gitterseite lokal -x, ohne Dach und Seilrahmen)
            if c[:, 2].min() > 2.2 or c[:, 2].max() < 0.15 or c.mean(0)[0] < lo_l[0] + 0.3:
                continue
            walls.append(to_game((c * sc_) @ A_ + pm_, D["z0"]) - oc)

        def car_geo(g):
            fb = np.concatenate([cs - [0, 0.15, 0], cs])  # 8 Ecken: unten 0-3, oben 4-7
            # obb_faces will Ecke k: Achse a auf Seite (k >> a) & 1 (Bit 0 lokal x, Bit 1 lokal y, Bit 2 unten/oben)
            c8 = np.array([fb[[0, 1, 3, 2][k & 3] + (4 if k & 4 else 0)] for k in range(8)])
            obb_faces(g, c8, "Component01")
            for n_, w in enumerate(walls[:60], 2):
                obb_faces(g, w, "Component%02d" % n_)
        r = kit.Lod(kit.RES_ROADWAY)
        for tt in ((0, 1, 2), (0, 2, 3)):
            r.face(kit.face_into([tuple(cs[q]) for q in tt], np.array([0, -1.0, 0])))
        lmem = [((EL["lampe"] - oc), "lampe")] if "lampe" in EL else None
        lods += tiny_lods(geo_extra=car_geo, road=kit_lod_bytes(r.build()), mem=lmem)[1:]
        (stage / "fd_aufzug.p3d").write_bytes(mlod(lods))
        lift = np.array([0.0, EL.get("lift", 0.0), 0.0])
        classes.append(("fd_aufzug", np.round(oc + lift, 3), False))
        AUFZUG.update(lo=float(oc[1] + lift[1]), hi=float(EL["top"]))
        if "lampe" in EL:  # Versatz der Lampe zum Korb in ASL-Achsen [Ost, Nord, Hoch]
            lo_ = EL["lampe"] - (oc + lift)
            AUFZUG.update(lampe=[float(lo_[0]), float(lo_[2]), float(lo_[1])],
                          lampe_welt=[float(EL["lampe"][0]), float(EL["lampe"][2]), float(EL["lampe"][1])])
        if "kopf" in EL:  # Modellkoordinaten des Korbs (x Ost, y oben, z Nord), wie lightAttachObject sie nimmt
            kp_ = EL["kopf"] - (oc + lift)
            ax_ = [(kp_[j] - kp_[0]) / (np.linalg.norm(kp_[j] - kp_[0]) + 1e-9) for j in (1, 2, 3)]
            AUFZUG.update(kopf=[[float(v) for v in kp_[0]]] + [[float(v) for v in a] for a in ax_])
            report.append(f"Korblampe: Kopf {np.round(kp_[0], 3).tolist()} (Korb-Modell), Achse aus der Wand "
                          f"{np.round(ax_[0], 3).tolist()}")
        od = EL["open"] / (np.linalg.norm(EL["open"]) + 1e-9)
        for k, y in ((1, float(oc[1])), (2, float(EL["top"]))):
            rp = oc + od * (1.15 * SCALE + 0.8)
            rp[1] = y + fy + 1.0
            (stage / f"fd_ruf{k}.p3d").write_bytes(mlod(tiny_lods()))
            classes.append((f"fd_ruf{k}", np.round(rp, 3), False))
        report.append(f"Aufzug: {len(walls)} Wand-Quader, Rufknoepfe unten/oben")
    if EL and TORE:
        go = TORE["origin"]
        gl = [visual_lod(TORE["P"] - go, TORE["N"], TORE["UV"], TORE["M"], texnames)]
        gp = TORE["P"].reshape(-1, 3) - go
        gm = gp.mean(0)
        _, _, gvt = np.linalg.svd(gp - gm, full_matrices=False)
        pr = (gp - gm) @ gvt.T
        glo, ghi = pr.min(0), pr.max(0)
        th = np.maximum(ghi - glo, 0.08)
        mid = (glo + ghi) / 2
        glo, ghi = mid - th / 2, mid + th / 2
        gc8 = np.array([[(ghi if (kk >> a) & 1 else glo)[a] for a in range(3)] for kk in range(8)]) @ gvt + gm

        def tor_geo(g):
            obb_faces(g, gc8, "Component01")
        gl += tiny_lods(geo_extra=tor_geo)[1:]
        for k, y in ((1, float(EL["origin"][1])), (2, float(EL["top"]))):
            (stage / f"fd_tor{k}.p3d").write_bytes(mlod(gl))
            classes.append((f"fd_tor{k}", np.round(np.array([go[0], y + TORE["dy"], go[2]]), 3), False))
        AUFZUG.update(tor_hub=2.4)
    for n_t, T_ in enumerate(TUEREN, 1):
        tl = [visual_lod(T_["P"], T_["N"], T_["UV"], T_["M"], texnames)]
        tp = T_["P"].reshape(-1, 3)
        tlo, thi = tp.min(0), tp.max(0)
        th_ = np.maximum(thi - tlo, 0.06)
        tmid = (tlo + thi) / 2
        tlo, thi = tmid - th_ / 2, tmid + th_ / 2
        tc8 = np.array([[(thi if (kk >> a) & 1 else tlo)[a] for a in range(3)] for kk in range(8)])

        def tuer_geo(g, tc8=tc8):
            obb_faces(g, tc8, "Component01")
        tl += tiny_lods(geo_extra=tuer_geo)[1:]
        # Oeffnungsseite: die Viertelkreis-Flaeche mit Boden und ohne Kollision (hinter blinden Tueren liegt nichts)
        width = float(thi[0])
        free = []
        for sgn in (1.0, -1.0):
            n_ok = 0
            for a in np.linspace(10, 80, 8):
                for rr in np.linspace(0.3, width * 0.95, 4):
                    d_ = np.radians(T_["d_zu"] + sgn * a)
                    q = T_["hinge"] + [rr * np.cos(d_), 1.0, -rr * np.sin(d_)]
                    if H.near(q[0], q[2], T_["hinge"][1], 0.3) is not None and not G.solid(q[None])[0]:
                        n_ok += 1
            free.append(n_ok)
        sgn = 1.0 if free[0] > free[1] else -1.0
        dd = (T_["d_now"] - T_["d_zu"] + 180) % 360 - 180
        if abs(dd) > 5:  # in Unreal schon offen: in diese Richtung
            sgn = 1.0 if dd > 0 else -1.0
        name_t = f"fd_tuer{n_t}"
        (stage / f"{name_t}.p3d").write_bytes(mlod(tl))
        classes.append((name_t, np.round(T_["hinge"], 3), False))
        DIRS[name_t] = T_["d_now"] % 360
        TUER_CFG[name_t] = (T_["d_zu"] % 360, (T_["d_zu"] + sgn * 90) % 360)
        report.append(f"Tuer {n_t}: Angel {np.round(T_['hinge'], 2).tolist()}, zu {T_['d_zu'] % 360:.0f}, auf "
                      f"{(T_['d_zu'] + sgn * 90) % 360:.0f}, jetzt {T_['d_now'] % 360:.0f} (frei {free})")
    # Editor-Objekt der ganzen Anlage (config: OP_FabTunnel_Anlage): nur ein Anker, im Editor ein Symbol
    (stage / "fd_anlage.p3d").write_bytes(mlod(tiny_lods()))

    # ---- config, Aufbau-Skript, Lichter ----
    cfg = config_cpp(classes)
    (stage / "config.cpp").write_text(cfg, newline="\n")
    # Index des Korblampen-Lichts in der Reihenfolge, in der lights.sqs die Lichter anlegt (Teile wie in aufbau.sqs,
    # je Zelle lampa1..n): korblampe.sqs findet es so in OP_TK_LAMPS (die Lage eines angehaengten Lichts liefert
    # getPosASL nicht, 14.11. koll7)
    if EL and "lampe" in EL:
        idx = 0
        for n_c, _, _ in classes:
            if n_c in ("fd_schacht", "fd_dunkel"):
                continue
            parts = n_c.split("_")
            if len(parts) == 3 and parts[0] == "fd" and parts[1].lstrip("-").isdigit() and parts[2].lstrip("-").isdigit():
                ij = (int(parts[1]) - 20, int(parts[2]) - 20)
                pos_c = [gp for gp, col in lights if cell_of(gp) == ij]
                hit = [k for k, gp in enumerate(pos_c) if np.linalg.norm(gp - EL["lampe"]) < 1e-3]
                if hit:
                    AUFZUG["lampe_idx"] = idx + hit[0]
                    break
                idx += len(cell_lamps.get(ij, []))
        report.append(f"Korblampe: Licht Nr. {AUFZUG.get('lampe_idx')} in lights.sqs")
    (stage / "aufbau.sqs").write_text(aufbau_sqs(classes, shaft_c), newline="\r\n")
    (stage / "lights.sqs").write_text(lights_sqs(cell_lamps), newline="\r\n")
    (stage / "aufzug.sqs").write_text(AUFZUG_SQS, newline="\r\n")
    (stage / "tor.sqs").write_text(TOR_SQS, newline="\r\n")
    (stage / "tuer.sqs").write_text(TUER_SQS, newline="\r\n")
    def korb_txt(t):  # Platzhalter der Korbglas-Selection (KORB_GLAS, Index in lamp_sels) einsetzen
        return (t.replace("KORBGLAS_IDX", str(KORB_GLAS.get("idx", -1))).replace("KORBGLAS", KORB_GLAS["short"])
                .replace("PREFIX", PREFIX))
    (stage / "rkl.sqs").write_text(korb_txt(RKL_SQS), newline="\r\n")
    (stage / "korblampe.sqs").write_text(korb_txt(KORBLAMPE_SQS), newline="\r\n")
    (stage / "lampen.sqs").write_text(lampen_sqs(), newline="\r\n")
    (stage / "torfahrt.sqs").write_text(TORFAHRT_SQS, newline="\r\n")
    (stage / "zeigen.sqs").write_text(ZEIGEN_SQS, newline="\r\n")
    (stage / "anlage.sqs").write_text(ANLAGE_SQS, newline="\r\n")
    (stage / "LICENSE-FAB.md").write_text(URL + "\n", newline="\n")
    files = ["config.cpp", "aufbau.sqs", "lights.sqs", "aufzug.sqs", "tor.sqs", "torfahrt.sqs", "tuer.sqs", "rkl.sqs", "korblampe.sqs", "lampen.sqs", "zeigen.sqs", "anlage.sqs", "LICENSE-FAB.md"] + [c[0] + ".p3d" for c in classes] + tex_files
    (stage / "stage.json").write_text(json.dumps({"prefix": PREFIX, "files": files, "shaft": shaft_c.tolist()}, indent=1))
    (stage / "bericht.txt").write_text("\n".join(report) + "\n", encoding="utf-8")
    if os.environ.get("OP_FAB_NOTEX"):
        print("fertig (ohne Texturen, ohne PBO):", len(classes), "Objekte", flush=True)
        return
    pbo = kit.pbo_bytes(PREFIX, [(f, (stage / f).read_bytes()) for f in files])
    mod = stage / "@OP_TunnelFab" / "AddOns"
    mod.mkdir(parents=True, exist_ok=True)
    (mod / f"{PREFIX}.pbo").write_bytes(pbo)
    (stage / "@OP_TunnelFab" / "LICENSE-FAB.md").write_text(URL + "\n", newline="\n")
    print("fertig:", len(classes), "Objekte,", len(pbo) // 1e6, "MB", flush=True)


cell_lamps = {}
EXTRA_CFG = {}  # Klasse -> zusaetzliche config-Zeilen (Leitern)
AUFZUG = {}     # lo/hi: Spiel-y des Korb-Ursprungs unten/oben
DIRS = {}       # Klasse -> setDir beim Aufbau (Tueren)
TUER_CFG = {}   # Tuer -> (Richtung zu, Richtung auf)


def roadway_lod(tris, P, origin, extra=()):
    """tris: Indizes in P (P gegeben) oder schon Ecken (n, 3, 3) (P None, vereinfachter Roadway)."""
    r = kit.Lod(kit.RES_ROADWAY)
    down = np.array([0, -1.0, 0])
    for t in tris:
        r.face(kit.face_into([tuple(v) for v in ((t if P is None else P[t]) - origin)], down))
    for t in extra:
        r.face(kit.face_into([tuple(v) for v in (t - origin)], down))
    return kit_lod_bytes(r.build())


def functional_lods(i, j, origin, sel, D, G, F, walk, nodes, links, cell_of, lights, shaft, shaft_r, report, road,
                    obbs=(), xroad=(), road_p="P", spill=None):
    P = D["P"]
    x0, z0c = i * CELL, j * CELL
    out = []
    # Geometrie / Sicht / Feuer: Voxel der Zelle -> Quader. Sicht/Feuer aus dem vollen groben Gitter, die Bewegung
    # aus dem groben ohne die Koerperraum-Voxel plus dem feinen (main, 14.11.)
    i0 = G.idx(np.array([[x0, 0, z0c]]))[0]
    nx = int(round(CELL / VOX))
    occ_full = getattr(G, "occ_full", G.occ)
    sub = occ_full[i0[0]:i0[0] + nx, :, i0[2]:i0[2] + nx]
    subm = G.occ[i0[0]:i0[0] + nx, :, i0[2]:i0[2] + nx]
    subr = subm & G.reach[i0[0]:i0[0] + nx, :, i0[2]:i0[2] + nx]
    fsub = F.occ[i0[0]:i0[0] + nx, :, i0[2]:i0[2] + nx]
    scale = 1
    f = GFAKTOR
    if f > 1:  # Kollision mit groeberen Voxeln (f x 0,5 m)
        s2 = sub[: nx // f * f, : sub.shape[1] // f * f, : nx // f * f]
        sub = s2.reshape(nx // f, f, s2.shape[1] // f, f, nx // f, f).any((1, 3, 5))
        scale = f
    boxes = greedy_boxes(sub)
    if len(boxes) > MAX_COMPONENTS:  # zu viele Teile: groeber (1 m). Jedes Teil kostet die Engine in jedem Bild Zeit
        # (09.11.: 4 Zellen mit je ~540 Quadern -> 11-25 s je Bild, mit einem Quader 0,05 s)
        X, Y, Z = (d // 2 * 2 for d in sub.shape)
        s2 = sub[:X, :Y, :Z].reshape(X // 2, 2, Y // 2, 2, Z // 2, 2).any((1, 3, 5))
        boxes, scale = greedy_boxes(s2), 2 * scale
        report.append(f"Zelle {i},{j}: Geometrie mit 1-m-Voxeln ({len(boxes)} Quader)")
    fboxes = greedy_boxes(fsub) if FIRE_FLOORS else []

    def world(b, sc):
        x = G.lo[0] + (i0[0] + np.array(b[0:2]) * sc) * VOX - origin[0]
        y = G.lo[1] + np.array(b[2:4]) * sc * VOX
        z = G.lo[2] + (i0[2] + np.array(b[4:6]) * sc) * VOX - origin[2]
        return (x[0], x[1], y[0], y[1], z[0], z[1])
    wb = [world(b, scale) for b in boxes]  # Sicht/Feuer: alles
    # Bewegung: nur die Quader, die einen erreichbaren Voxel beruehren (ganze Quader, damit die Zahl nicht durch
    # Zerstueckeln waechst)
    mboxes = greedy_boxes(subm) if scale == 1 else boxes
    wg = [world(b, scale) for b in mboxes
          if subr[b[0] * scale:b[1] * scale, b[2] * scale:b[3] * scale, b[4] * scale:b[5] * scale].any()]
    fine = getattr(G, "fine", None)
    if fine is not None and scale == 1:  # 0,25-m-Voxel an Tueren, Kanten und Treppen (siehe main)
        fsub2 = fine.occ[2 * i0[0]:2 * (i0[0] + nx), :, 2 * i0[2]:2 * (i0[2] + nx)]
        fr2 = np.repeat(np.repeat(np.repeat(G.reach[i0[0]:i0[0] + nx, :, i0[2]:i0[2] + nx], 2, 0), 2, 1), 2, 2)
        wf = [world(b, 0.5) for b in greedy_boxes(fsub2) if fr2[b[0]:b[1], b[2]:b[3], b[4]:b[5]].any()]
        room = max(0, 990 - len(wg) - len(obbs))
        if len(wf) > room and spill is not None:
            # zu viele fuer Teil 0 (die Engine nimmt 999 Komponenten je Teil): der Rest in die Optik-Teile
            for b in wf[room:]:
                spill.append(np.array([[b[1] if k & 1 else b[0], b[3] if k & 2 else b[2], b[5] if k & 4 else b[4]]
                                       for k in range(8)]) + origin)
            report.append(f"Zelle {i},{j}: {len(wf) - room} feine Quader in die Optik-Teile verlegt")
            wf = wf[:room]
        wg += wf
    if os.environ.get("OP_FAB_GEO1") and wb:  # Messversuch: ein einziger Quader
        wb = [(-1.0, 1.0, -40.0, -39.0, -1.0, 1.0)]
        fboxes = []
        obbs = ()
    fb = [world(b, 1) for b in fboxes][: max(0, 990 - len(wb))]
    top = max([b[3] for b in wb] + [-0.05])
    EXP = os.environ.get("OP_FAB_EXP", "")
    one = [(-1.0, 1.0, -40.0, -39.0, -1.0, 1.0)]
    g = kit.Lod(kit.RES_GEOMETRY)
    g.mass = 5000.0
    # Bewegung (Geometrie-LOD) zuerst: bis 990 Komponenten (die Engine nimmt 999); Sicht/Feuer kuerzen eher
    obl = [o - origin for o in obbs][: max(0, 990 - len(wg))]
    oblv = obl[: max(0, MAX_COMPONENTS - len(wb))]
    if os.environ.get("OP_FAB_GEO1"):
        wg = wb
    if len(obl) < len(obbs):
        report.append(f"Zelle {i},{j}: {len(obbs) - len(obl)} Teil-Quader verworfen (mehr als {MAX_COMPONENTS} Teile)")
    for k, b in enumerate(one if EXP == "nur-sichtfeuer" else wg, 1):
        g.box(b, "Component%02d" % k)
    for k, c in enumerate(obl, len(wg) + 1):
        obb_faces(g, c, "Component%02d" % k)
    if not (wg or obl):
        g.point((0.0, 0.0, 0.0), "op_anker")
    report.append(f"Zelle {i},{j}: Kollision {len(wg)} Voxel-Quader + {len(obl)} Teil-Quader (Sicht/Feuer {len(wb)})")
    # canocclude 0: die Engine wuerde die Sichtgeometrie (hunderte Quader) sonst in jedem Bild in ihren
    # Verdeckungspuffer zeichnen und jeden Verdeckungstest damit pruefen (09.11.: 4 Zellen -> 11-25 s je Bild)
    g.props += [("autocenter", "0"), ("class", "house"), ("dammage", "no"), ("map", "hide"), ("canocclude", "0")]
    out.append(kit_lod_bytes(g.build()))
    # Memory: verdecktes Loch (Zellquadrat + 0,25 m), Decke, Leuchten, Schacht
    m = kit.Lod(kit.RES_MEMORY)
    h = CELL / 2 + kit.EXT
    for x, z in ((-h, -h), (h, -h), (h, h), (-h, h)):
        m.point((x, 0.0, z), "terrain_hole_hidden")
    ceil_y = min(top, -0.05)
    m.point((0.0, ceil_y, 0.0), "terrain_hole_ceiling")
    if shaft is not None:
        for k in range(16):  # die Engine nimmt 3-16 Punkte je Loch
            a = 2 * math.pi * k / 16
            m.point((shaft[0] + shaft_r * math.cos(a) - origin[0], 0.0, shaft[2] + shaft_r * math.sin(a) - origin[2]),
                    "terrain_hole")
    lamps = []
    for gp, col, d, src in lights:
        if cell_of(gp) == (i, j):
            off = [round(float(v), 3) for v in (gp - origin)]
            dd = [round(float(v), 4) for v in d] if d is not None else []
            lamps.append(col + (off, dd) + ((src,) if SOURCE_ON else ()))
            if LIGHT_MODE == "memory":
                m.point(tuple(gp - origin), "lampa%d" % len(lamps))
                if d is not None:  # TUNNEL-LIGHT: der Kegel zeigt auf diesen Punkt (0,5 m vor der Lampe)
                    m.point(tuple(gp - origin + 0.5 * d), "lampa%d_dir" % len(lamps))
    if lamps:
        cell_lamps[(i, j)] = lamps
    out.append(kit_lod_bytes(m.build()))
    # Roadway
    out.append(roadway_lod(road, P if isinstance(road_p, str) else road_p, origin, xroad))
    down = np.array([0, -1.0, 0])
    # Pfade
    pl = kit.Lod(kit.RES_PATHS)
    mine = {k for k, p in nodes.items() if cell_of(p) == (i, j)}
    pos = []
    ins = []

    def seg(A, B):
        A = np.array(A) + [0, kit.PH, 0] - origin
        B = np.array(B) + [0, kit.PH, 0] - origin
        side = np.cross(B - A, [0, 1.0, 0])
        side = side / (np.linalg.norm(side) + 1e-9) * 0.25
        pl.face(kit.face_into([tuple(A), tuple(B), tuple(B + side)], down))
    for a, b in links:
        ia, ib = a in mine, b in mine
        if ia and ib:
            seg(nodes[a], nodes[b])
        elif ia or ib:
            A, B = (nodes[a], nodes[b]) if ia else (nodes[b], nodes[a])
            # Grenzpunkt 0,1 m vor der Zellgrenze (der Nachbar hat seinen 0,1 m dahinter)
            A_, B_ = np.array(A), np.array(B)
            lo_ = np.array([x0, -1e9, z0c])
            hi_ = lo_ + [CELL, 2e9, CELL]
            t = 1.0
            for ax in (0, 2):
                dv = B_[ax] - A_[ax]
                if abs(dv) > 1e-9:
                    for lim in (lo_[ax], hi_[ax]):
                        tt = (lim - A_[ax]) / dv
                        if 0 < tt < t:
                            t = tt
            L = np.linalg.norm((B_ - A_)[[0, 2]])
            t = max(0.0, t - 0.1 / max(L, 1e-6))
            C = A_ + (B_ - A_) * t
            seg(tuple(A_), tuple(C))
            ins.append(C)
    for k in sorted(mine)[:: max(1, len(mine) // 8)][:8]:
        pos.append(np.array(nodes[k]))
    for k, c in enumerate(ins, 1):
        pl.point(np.array(c) + [0, kit.PH, 0] - origin, "in%d" % k)
    for k, c in enumerate(pos, 1):
        pl.point(np.array(c) + [0, kit.PH, 0] - origin, "pos%d" % k)
    if pl.faces and not os.environ.get("OP_FAB_NOPATHS"):
        out.append(kit_lod_bytes(pl.build()))
    # Sicht- und Feuergeometrie
    vg = kit.Lod(kit.RES_VIEWGEO)
    for k, b in enumerate(one if EXP == "nur-geo" else wb, 1):
        vg.box(b, "Component%02d" % k)
    for k, c in enumerate(oblv, len(wb) + 1):
        obb_faces(vg, c, "Component%02d" % k)
    if not (wb or oblv):
        vg.point((0.0, 0.0, 0.0), "op_anker")
    out.append(kit_lod_bytes(vg.build()))
    f = kit.Lod(kit.RES_FIRE)
    f.mass = 5000.0
    for k, b in enumerate(one if EXP == "nur-geo" else wb + fb, 1):
        f.box(b, "Component%02d" % k)
    for k, c in enumerate(oblv, len(wb) + len(fb) + 1):
        obb_faces(f, c, "Component%02d" % k)
    if not (wb or fb or oblv):
        f.point((0.0, 0.0, 0.0), "op_anker")
    out.append(kit_lod_bytes(f.build()))
    return out


def kelvin_rgb(t):
    """Farbtemperatur -> RGB 0..1 (Naeherung nach Tanner Helland), auf den hellsten Kanal normiert."""
    t = max(1000.0, min(40000.0, t)) / 100.0
    r = 255.0 if t <= 66 else 329.698727446 * (t - 60) ** -0.1332047592
    g = 99.4708025861 * math.log(t) - 161.1195681661 if t <= 66 else 288.1221695283 * (t - 60) ** -0.0755148492
    b = 255.0 if t >= 66 else (0.0 if t <= 19 else 138.5177312231 * math.log(t - 10) - 305.0447927307)
    c = [min(255.0, max(0.0, v)) for v in (r, g, b)]
    m = max(c)
    return tuple(round(v / m, 3) for v in c)


def light_candela(l, spots=None):
    """Unreal-Lichtstaerke -> Candela (Lichtstaerke in Hauptstrahlrichtung), je Lichtart:
      Punkt (Lumen)        cd = lm / 4 pi
      Spot  (Lumen)        cd = lm / (2 pi (1 - cos Aussenwinkel))   (Kegel; ohne Kegel in der Engine wie Punkt)
      Rechteck (Lumen)     cd = lm / pi                              (Lambert-Flaeche)
      Candela              cd = Wert
      Ohne Einheit (UNITLESS)  cd ~ Wert * 16 / 10^4                 (Naeherung; nur fuer die Groessenordnung)
    spots: wie FAB_SPOTS (Standard: der Schalter)."""
    spots = FAB_SPOTS if spots is None else spots
    i = float(l.get("intensity", 463.0))  # die typische Lampe der Demo: 463 Lumen
    units = str(l.get("intensity_units", "LUMENS")).upper()
    kind = str(l.get("kind", ""))
    if "CANDELA" in units:
        return i
    if "UNITLESS" in units:
        return i * 16.0 / 1e4
    if "Rect" in kind:
        return i / math.pi
    if "Spot" in kind and spots:
        c = math.cos(math.radians(max(1.0, min(89.0, float(l.get("outer_cone_angle", 44.0))))))
        return i / (2.0 * math.pi * (1.0 - c))
    return i / (4.0 * math.pi)


def lamp_brightness(l):
    """Helligkeit eines #lightpoint. Neu: Kernradius [m] = sqrt(CAL * cd * GAIN), Helligkeit = Kern / 50 (die Engine
    macht aus dem Kern die Reichweite mit Unreals Abfall; die Unreal-Reichweite kommt getrennt als Element 5).
    OP_FAB_LIGHT_FORMULA=alt: die alte Formel (0,07 fuer 463 lm, linear, mal sqrt(r/5), Spots nur Kegelanteil)."""
    if LIGHT_FORMULA == "alt":
        i = float(l.get("intensity", 463.0))
        if "CANDELAS" in str(l.get("intensity_units", "")):
            i *= 12.57  # cd -> lm (Punktlicht, 4 pi)
        r = float(l.get("attenuation_radius", 5.0))
        if "Spot" in l.get("kind", "") and not FAB_SPOTS:
            i *= (1.0 - math.cos(math.radians(float(l.get("outer_cone_angle", 44.0))))) / 2.0
        b = 0.07 * LAMP_GAIN * i / 463.0 * min(1.0, max(r, 0.1) / 5.0) ** 0.5
        return round(min(0.6, max(0.002, b)), 4)
    cd = light_candela(l) * LAMP_GAIN
    core = math.sqrt(max(0.0, CAL * cd))
    # Der flache Kern darf nicht ueber die Unreal-Reichweite hinaus wachsen: die Engine macht die Reichweite nie
    # kleiner als 1,02 x Kern, eine Anzeigelampe mit 0,12 m Reichweite wuerde sonst 3 m weit leuchten (11.11.).
    reach = float(l.get("attenuation_radius", 0.0) or 0.0) if FAB_SPOTS else 0.0
    if reach > 0.0:
        # LAMP-CORE: mit Strahlerradius ist der Kern nur noch Lichtstaerke, kein flaches Plateau mehr; die einzige
        # Grenze ist dann die der Engine (Reichweite >= 1,02 x Kern), sonst bliebe I unter der Unreal-Candela.
        core = min(core, reach / 1.02 if SOURCE_ON else 0.5 * reach)
    return round(min(0.6, max(0.002, core / CORE_PER_BRIGHT)), 4)


def lamp_source_radius(l):
    """LAMP-CORE: Strahlerradius [m] aus Unreals source_radius. Der Export (ue_export_tunnel.py) schreibt ihn roh in cm
    (source_radius) und umgerechnet (source_radius_m); fehlt er oder ist 0 (Unreals Punktlicht): 0,1 m. 0 = keiner
    (OP_FAB_SOURCE_RADIUS=0 oder OP_FAB_LIGHT_FORMULA=alt)."""
    if not SOURCE_ON:
        return 0.0
    r = l.get("source_radius_m")
    if r is None and l.get("source_radius") is not None:
        r = float(l["source_radius"]) / 100.0  # cm -> m
    r = float(r or 0.0)
    if r <= 0.0:
        r = SOURCE_RADIUS_DEFAULT
    return round(max(0.01, r), 3)


def selftest():
    """Reine Python-Pruefung der Umrechnung und von lights.sqs (python3 fab_demo.py --selftest)."""
    global LIGHT_FORMULA
    ok = True

    def check(cond, what):
        nonlocal ok
        print(("PASS  " if cond else "FAIL  ") + what)
        ok = ok and bool(cond)

    typ = {"kind": "PointLightComponent", "intensity": 463.0, "intensity_units": "LUMENS", "attenuation_radius": 5.0}
    old_formula, LIGHT_FORMULA = LIGHT_FORMULA, ""
    try:
        check(abs(light_candela(typ) - 36.84) < 0.05, "Punkt 463 lm = 36,8 cd")
        if LAMP_GAIN == 1.0 and abs(CAL - CAL_DEFAULT) < 1e-12:
            b = lamp_brightness(typ)
            check(abs(b - 0.028) < 0.0005, f"typische Lampe: Helligkeit {b} ~ 0,028 (Kern 1,4 m)")
        spot = {"kind": "SpotLightComponent", "intensity": 1000.0, "intensity_units": "LUMENS", "outer_cone_angle": 44.0}
        want = 1000.0 / (2 * math.pi * (1 - math.cos(math.radians(44.0))))
        check(abs(light_candela(spot, True) - want) < 1e-6, f"Spot 1000 lm, 44 Grad = {want:.1f} cd")
        check(abs(light_candela(spot, False) - 1000.0 / (4 * math.pi)) < 1e-6, "Spot ohne Kegel (OP_FAB_SPOTS=0) wie Punkt")
        check(abs(light_candela({"kind": "RectLightComponent", "intensity": 314.159}) - 100.0) < 1e-3, "Rechteck 314,16 lm = 100 cd")
        check(light_candela({"kind": "PointLightComponent", "intensity": 7.0, "intensity_units": "LightUnits.CANDELAS"}) == 7.0,
              "Candela bleibt")
        check(abs(light_candela({"kind": "PointLightComponent", "intensity": 5000.0, "intensity_units": "UNITLESS"}) - 8.0) < 1e-9,
              "ohne Einheit: Wert * 16 / 10^4")
        mono = [lamp_brightness(dict(typ, intensity=x)) for x in (50, 200, 463, 2000, 10000)]
        check(all(a <= c for a, c in zip(mono, mono[1:])) and mono[0] >= 0.002 and mono[-1] <= 0.6,
              f"monoton und begrenzt: {mono}")
        if LAMP_GAIN == 1.0 and abs(CAL - CAL_DEFAULT) < 1e-12:
            wide = dict(typ, attenuation_radius=20.0)
            a2, a1 = lamp_brightness(dict(wide, intensity=463 * 4.0)), lamp_brightness(wide)
            check(abs(a2 / a1 - 2.0) < 0.05, "vierfacher Lichtstrom = doppelter Kern (sqrt)")
            tiny = lamp_brightness(dict(typ, attenuation_radius=0.12))
            lim = 0.12 / 1.02 if SOURCE_ON else 0.06  # LAMP-CORE: mit Strahlerradius nur die Engine-Grenze
            check(tiny <= max(0.002, round(lim / CORE_PER_BRIGHT, 4)) + 1e-9,
                  f"Anzeigelampe 0,12 m: Kern hoechstens {lim:.3f} m ({tiny})")
        extra = (0.1,) if SOURCE_ON else ()  # LAMP-CORE: Element 8
        col = (1.0, 0.8, 0.5, 0.028, 44.0, 5.0, [1.0, 2.0, 3.0], [0.0, -1.0, 0.0]) + extra
        col2 = (1.0, 1.0, 1.0, 0.01, 0.0, 0.0, [0.5, 0.25, -0.125], []) + extra
        txt = lights_sqs({(0, 0): [col, col2]})
        check("[1.000, 2.000, 3.000]" in txt and "[0.500, 0.250, -0.125]" in txt, "lights.sqs traegt die Offsets")
        check("[0.000, -1.000, 0.000]" in txt and (", [], 0.1]" if SOURCE_ON else ", []]") in txt, "lights.sqs traegt Richtung (und leere Richtung)")
        check("OP_TK_LC" in txt, "lights.sqs: Farbliste OP_TK_LC")
        if SOURCE_ON:  # LAMP-CORE
            check(lamp_source_radius({"source_radius": 25.0}) == 0.25, "source_radius 25 cm = 0,25 m")
            check(lamp_source_radius({"source_radius_m": 0.05, "source_radius": 99.0}) == 0.05, "source_radius_m zuerst")
            check(lamp_source_radius({}) == SOURCE_RADIUS_DEFAULT and lamp_source_radius({"source_radius": 0.0}) == 0.1,
                  "ohne (oder 0) Strahlerradius: 0,1 m")
            check("_l setLightSourceRadius (_c select 8)" in txt, "lights.sqs setzt den Strahlerradius")
            if LAMP_GAIN == 1.0 and abs(CAL - CAL_DEFAULT) < 1e-12:
                b = lamp_brightness(typ)
                core = b * CORE_PER_BRIGHT
                check(abs(core * core - CAL * light_candela(typ)) / (CAL * light_candela(typ)) < 0.01,
                      f"I = Kern^2 = CAL * cd ({core:.3f} m)")
        else:
            check("setLightSourceRadius" not in txt, "ohne Strahlerradius kein setLightSourceRadius")
        if LIGHT_MODE != "memory":
            check("lightAttachObject [_o, _c select 6, _c select 7]" in txt and "lampa" not in txt,
                  "Offset-Modus: Attach mit Offset und Richtung, keine Speicherpunkte")
    finally:
        LIGHT_FORMULA = old_formula
    print("SELFTEST " + ("OK" if ok else "FEHLER"))
    return 0 if ok else 1


STAGE = None


def lamp_cfg(n):
    """hiddenSelections fuer Teile mit ausschaltbaren Lampen (lampen.sqs): an = eigene Textur, aus = versteckt."""
    if not LAMP or STAGE is None or b"fl_m" not in (STAGE / (n + ".p3d")).read_bytes():
        return ""
    sel = lamp_sels()
    tex = []
    for k in sorted(LAMP):
        tex += [f'"\\{PREFIX}\\{LAMP[k][0]}.paa"', '""']
    return ("\t\thiddenSelections[] = {" + ", ".join(f'"{x}"' for x in sel) + "};\n"
            "\t\thiddenSelectionsTextures[] = {" + ", ".join(tex) + "};\n")


def lampen_sqs():
    """[an] exec "\\op_tunfab\\lampen.sqs": Leuchtglas und Lampengehaeuse aller Teile an- oder ausschalten.
    Nur die Flaechen -- die Lichtquellen selbst schaltet der Aufrufer (setLightBrightness)."""
    an, aus = [], []
    for i, k in enumerate(sorted(LAMP)):
        s_ = LAMP[k][0]
        an += [f'_x setObjectTexture [{2 * i}, "\\{PREFIX}\\{s_}.paa"]', f'_x setObjectTexture [{2 * i + 1}, ""]']
        aus += [f'_x setObjectTexture [{2 * i}, ""]', f'_x setObjectTexture [{2 * i + 1}, "\\{PREFIX}\\{s_}_aus.paa"]']
    return "\n".join([
        "; Lampen an/aus (fab_demo.py, ERZEUGT): [true] oder [false] exec \"\\" + PREFIX + "\\lampen.sqs\"",
        "; Leuchtglas und Gehaeuse jeder Lampe sind Hidden Selections: fl_mNN leuchtet, fa_mNN ist die dunkle Fassung.",
        "; 18.11.: schaltet auch die Lichtquellen, mit denselben Faktoren wie lights.sqs (x OP_FAB_LICHT, rein rote",
        "; x OP_FAB_LICHT_ROT). Der Funk 0-0-8 setzte vorher alle auf LB x OP_FAB_LICHT -- danach leuchteten die roten",
        "; Signale 3,3-mal so hell wie beim Aufbau (\"manchmal zu stark rot\"). Die Korblampe bekommt ihren eigenen Wert.",
        "_an = _this select 0",
        "OP_FAB_LAMPEN_AN = _an",
        "if (!isNil \"OP_TK_LAMPS\") then {_i = 0; {_b = 0; if (_an) then {_b = (OP_TK_LB select _i) * OP_FAB_LICHT; "
        "if (!isNil \"OP_TK_LC\") then {_c = OP_TK_LC select _i; if ((_c select 1) == 0 && (_c select 2) == 0) then "
        "{_b = _b * OP_FAB_LICHT_ROT}}}; _x setLightBrightness _b; _i = _i + 1} forEach OP_TK_LAMPS}",
        "?(isNil \"OP_FAB_TEILE\"): exit",
        "?(_an): {" + "; ".join(an) + "} forEach OP_FAB_TEILE",
        "?!(_an): {" + "; ".join(aus) + "} forEach OP_FAB_TEILE",
        "; Korblampe: eigene Helligkeit (korblampe.sqs) und helles Glas; faehrt der Korb, macht rkl.sqs das Glas rot",
        "if (!isNil \"OP_FAB_AUFZUEGE\") then {{_l = _x select 6; if (count _l > 1 && _an) then {(_l select 0) "
        "setLightBrightness (_l select 1)}; if (_an && !((_x select 0) in OP_FAB_RKL)) then {(_x select 0) setObjectTexture "
        f"[{KORB_GLAS.get('idx', -1)}, \"\\{PREFIX}\\{KORB_GLAS['short']}_hell.paa\"]}}; if (_an && ((_x select 0) in OP_FAB_RKL)) then {{(_x select 0) setObjectTexture "
        f"[{KORB_GLAS.get('idx', -1)}, \"\\{PREFIX}\\{KORB_GLAS['short']}_rot.paa\"]}}}} forEach OP_FAB_AUFZUEGE}}",
        "exit", ""])


def config_cpp(classes):
    units = ", ".join([f'"{CLS}_{n[3:]}"' for n, _, _ in classes] + [f'"{CLS}_Anlage"'])
    init = '"_this exec ""\\' + PREFIX + '\\anlage.sqs"""'
    body = "".join(f"""
\tclass {CLS}_{n[3:]}: House
\t{{
\t\tscope = 1;
\t\tmodel = "\\{PREFIX}\\{n}";
\t\tdisplayName = "Fab-Tunnel {n[3:]}";
\t\tvehicleClass = "OP_TunnelFab";
\t\tarmor = 100000;
\t\tdestrType = "DestructNo";
{EXTRA_CFG.get(n, "")}{lamp_cfg(n)}\t}};""" for n, _, _ in classes)
    return f"""// Fab "Underground Tunnel" (MacKenzie Shirk), Demo-Karte als Zellen (fab_demo.py, MrDudeX). ERZEUGT.
// Sichtbare Modelle und Texturen: {URL}
class CfgPatches
{{
\tclass {PREFIX}
\t{{
\t\tunits[] = {{{units}}};
\t\tweapons[] = {{}};
\t\trequiredVersion = 1.3;
\t}};
}};
class CfgVehicleClasses
{{
\tclass OP_TunnelFab
\t{{
\t\tdisplayName = "Tunnel (Fab)";
\t}};
}};
class CfgVehicles
{{
\tclass All {{}};
\tclass Static: All {{}};
\tclass Building: Static {{}};
\tclass NonStrategic: Building {{}};
\tclass House: NonStrategic {{}};{body}
\t// Im Editor: die ganze Anlage als EIN Objekt. Es baut beim Missionsstart alle Teile um sich herum auf (anlage.sqs).
\t// Die Teile selbst sind scope = 1 (nur fuer Skripte); einzeln ergaeben die 16-m-Zellen keinen Sinn.
\tclass {CLS}_Anlage: House
\t{{
\t\tscope = 2;
\t\tmodel = "\\{PREFIX}\\fd_anlage";
\t\tdisplayName = "Fab-Tunnel (ganze Anlage, Schachtmitte)";
\t\tvehicleClass = "OP_TunnelFab";
\t\tarmor = 100000;
\t\tdestrType = "DestructNo";
\t\tclass EventHandlers
\t\t{{
\t\t\tinit = {init};
\t\t}};
\t}};
}};
// Aufzug-Geraeusche (14.11., vom Eigentuemer; liegen nur im Paket unter sound/, nicht in git): aufzug.sqs / rkl.sqs
class CfgSounds
{{
\tclass fabAufzugAlarm {{name = "fabAufzugAlarm"; sound[] = {{"\\{PREFIX}\\sound\\aufzug_alarm.ogg", db+0, 1.0}}; titles[] = {{}};}};
\tclass fabAufzugStart {{name = "fabAufzugStart"; sound[] = {{"\\{PREFIX}\\sound\\aufzug_start.ogg", db+0, 1.0}}; titles[] = {{}};}};
\tclass fabAufzugFahrt {{name = "fabAufzugFahrt"; sound[] = {{"\\{PREFIX}\\sound\\aufzug_fahrt.ogg", db+0, 1.0}}; titles[] = {{}};}};
\tclass fabAufzugStop {{name = "fabAufzugStop"; sound[] = {{"\\{PREFIX}\\sound\\aufzug_stop.ogg", db+0, 1.0}}; titles[] = {{}};}};
}};
"""


def aufbau_sqs(classes, shaft):
    """[x, y, hoeheASL] exec "\\op_tunfab\\aufbau.sqs": baut die ganze Anlage so, dass die Schachtmitte auf (x, y) liegt
    und die Gelaendeoberkante auf hoeheASL (Nord = Spiel +z). Legt die Objekte in OP_FAB_TEILE ab."""
    lines = [f"; Fab-Tunnel aufbauen (fab_demo.py, MrDudeX). ERZEUGT.",
             f"; Aufruf: [x, y, hoeheASL] exec \"\\{PREFIX}\\aufbau.sqs\"  (x, y = Mitte des Schachts, hoeheASL = Gelaende dort)",
             "_x0 = _this select 0", "_y0 = _this select 1", "_h = _this select 2",
             # 12.11.: beliebig viele Anlagen je Mission -- _teile gehoert dieser Anlage, OP_FAB_TEILE sammelt alle
             '?(isNil "OP_FAB_TEILE"): OP_FAB_TEILE = []', '?(isNil "OP_FAB_BAUT"): OP_FAB_BAUT = 0',
             "OP_FAB_BAUT = OP_FAB_BAUT + 1", "_teile = []",
             "OP_FAB_FERTIG = false",
             f"OP_FAB_N = {sum(1 for n, _, _ in classes if n not in ('fd_schacht', 'fd_dunkel'))}"]
    for n, o, _ in classes:
        if n in ("fd_schacht", "fd_dunkel"):  # Geländeloch / Dunkelkasten: zaehlen nicht zu OP_FAB_TEILE (Tests warten auf 115)
            v = "OP_FAB_" + n[3:].upper()
            dx, dz = o[0] - shaft[0], o[2] - shaft[2]
            lines.append(f'{v} = "{CLS}_{n[3:]}" camCreate [_x0 + {dx:.3f}, _y0 + {dz:.3f}, 0]')
            lines.append(f"{v} setDir 0")
            lines.append(f"{v} setPosASL [_x0 + {dx:.3f}, _y0 + {dz:.3f}, _h]")
            continue
        dx, dz = o[0] - shaft[0], o[2] - shaft[2]
        # camCreate setzt genau dort, ohne die Freiplatz-Suche von createVehicle (die prueft die Kollision gegen alle
        # Nachbarteile: bei 115 grossen Teilen Minuten)
        lines.append(f'_o = "{CLS}_{n[3:]}" camCreate [_x0 + {dx:.3f}, _y0 + {dz:.3f}, 0]')
        lines.append(f"_o setDir {DIRS.get(n, 0):g}")
        lines.append(f"_o setPosASL [_x0 + {dx:.3f}, _y0 + {dz:.3f}, _h + {o[1]:.3f}]")
        lines.append("_teile = _teile + [_o]")
        lines.append("OP_FAB_TEILE = OP_FAB_TEILE + [_o]")
        lines.append("~0.02")  # ein Teil je Bild: das Spiel bleibt ansprechbar, waehrend die Anlage entsteht
    lines.append("OP_FAB_BAUT = OP_FAB_BAUT - 1")
    lines.append("OP_FAB_FERTIG = (OP_FAB_BAUT <= 0)")
    # Leitern, Aufzug, Rufknoepfe: die Engine zeigt Leiter- und Benutzer-Aktionen nur fuer Objekte in der
    # Zielliste der Gruppe -- zeigen.sqs meldet sie dem Spieler alle 2 s (reveal).
    # Je Anlage ein Eintrag in OP_FAB_AUFZUEGE: [korb, z unten, z oben, [rufknoepfe]] -- aufzug.sqs sucht darin den
    # Korb zu dem Objekt, an dem die Aktion haengt. OP_FAB_AUFZUG / _Z zeigen auf die zuletzt gebaute Anlage (Tests).
    lines.append('?(isNil "OP_FAB_ZEIGEN"): OP_FAB_ZEIGEN = []')
    lines.append('?(isNil "OP_FAB_AUFZUEGE"): OP_FAB_AUFZUEGE = []')
    lines.append('?(isNil "OP_FAB_TUEREN"): OP_FAB_TUEREN = []')
    lines.append('?(isNil "OP_FAB_RKL"): OP_FAB_RKL = []')
    lines.append('?(isNil "OP_FAB_TUER_LAEUFT"): OP_FAB_TUER_LAEUFT = []')
    lines.append('?(isNil "OP_FAB_AUFZUG_BELEGT"): OP_FAB_AUFZUG_BELEGT = []')
    lines.append("_car = objNull")
    lines.append("_rufe = []")
    lines.append("_tore = []")
    hat_korb = False
    for n, o, _ in classes:
        if n.startswith(("fd_leiter", "fd_aufzug", "fd_ruf")):
            lines.append(f'{{if (typeOf _x == "{CLS}_{n[3:]}") then {{OP_FAB_ZEIGEN = OP_FAB_ZEIGEN + [_x]}}}} forEach _teile')
        if n == "fd_aufzug":
            hat_korb = True
            lines.append(f'{{if (typeOf _x == "{CLS}_{n[3:]}") then {{_car = _x}}}} forEach _teile')
        if n.startswith("fd_ruf"):
            lines.append(f'{{if (typeOf _x == "{CLS}_{n[3:]}") then {{_rufe = _rufe + [_x]; _x addAction ["Aufzug rufen", "\\{PREFIX}\\aufzug.sqs"]}}}} forEach _teile')
        if n in TUER_CFG:
            zu, auf = TUER_CFG[n]
            lines.append(f'{{if (typeOf _x == "{CLS}_{n[3:]}") then {{OP_FAB_TUEREN = OP_FAB_TUEREN + [[_x, {zu:g}, {auf:g}]]; OP_FAB_ZEIGEN = OP_FAB_ZEIGEN + [_x]; _x addAction ["Tuer auf/zu", "\\{PREFIX}\\tuer.sqs"]}}}} forEach _teile')
        if n.startswith("fd_tor"):
            lines.append(f'{{if (typeOf _x == "{CLS}_{n[3:]}") then {{_tore = _tore + [[_x, (getPosASL _x) select 2]]; OP_FAB_ZEIGEN = OP_FAB_ZEIGEN + [_x]; _x addAction ["Tor auf/zu", "\\{PREFIX}\\tor.sqs"]}}}} forEach _teile')
    lines.append("OP_FAB_AUFZUG = _car")
    lines.append("OP_FAB_AUFZUG_FAEHRT = false")
    if hat_korb:
        lines.append(f"OP_FAB_AUFZUG_Z = [_h + {AUFZUG['lo']:.3f}, _h + {AUFZUG['hi']:.3f}]")
        lines.append(f'_car addAction ["Aufzug fahren", "\\{PREFIX}\\aufzug.sqs"]')
        lo_ = AUFZUG.get("lampe", [0, 0, 2.8])
        lines.append(f"OP_FAB_AUFZUEGE = OP_FAB_AUFZUEGE + [[_car, _h + {AUFZUG['lo']:.3f}, _h + {AUFZUG['hi']:.3f}, _rufe, _tore, "
                     f"[{lo_[0]:.3f}, {lo_[1]:.3f}, {lo_[2]:.3f}], [], {json.dumps(AUFZUG.get('kopf', []))}]]")
        # der Korb steht unten: das untere Tor ist offen (gehoben)
        if AUFZUG.get("tor_hub"):
            lines.append(f"{{_q = getPosASL (_x select 0); if (abs ((_x select 1) - (_h + {AUFZUG['lo']:.3f})) < 4) then "
                         f"{{(_x select 0) setPosASL [_q select 0, _q select 1, (_x select 1) + {AUFZUG['tor_hub']:.2f}]}}}} forEach _tore")
    lines.append(f'?(isNil "OP_FAB_ZEIGT"): OP_FAB_ZEIGT = true; [] exec "\\{PREFIX}\\zeigen.sqs"')
    # Lampen: 11.11., Eigentuemer "das Licht ist zu stark" -- vorbelegt, eine Mission kann vorher anders setzen.
    # Gewaehlt aus fablicht1 (vier Saetze, gleiche Blicke): 1,2 / 0,12 / 0,4 -- Ziegelgang und Halle warm und dunkel
    # wie auf den Fab-Bildern (Mittel 30-50 von 255), rote Signale nur noch als Akzent. Die Helligkeit ist 1,2 statt 1,
    # weil die Abstaende mit dem Massstab wachsen.
    # 12.11.: seit dem Normalen-Fix (03b595f) bekommt jede Flaeche das Umgebungslicht, das GTAO vorher auf 0
    # setzte -- der Tunnel war fast taghell. fablicht2: 0,7 / 0 / 0,3 (Bahntunnel Mittel ~45 von 255, Fab 35-45).
    lines.append('?(isNil "OP_FAB_LICHT"): OP_FAB_LICHT = 0.7')
    # 18.11. (Eigentuemer: "alle roten Lampen ... viel zu stark ... mache es schwaecher; das normale gelbe Licht im
    # Fahrkorb ist auch schwach"): Rot 0,3 -> 0,15, Korblampe x 2,5.
    lines.append('?(isNil "OP_FAB_LICHT_KORB"): OP_FAB_LICHT_KORB = 2.5')
    lines.append('?(isNil "OP_FAB_LICHT_AMB"): OP_FAB_LICHT_AMB = 0.0')
    # Rote Signallampen (18.11. abends: 0,15 war dem Eigentuemer unten zu schwach -> 0,22). Die Rundumleuchte am Korb hat
    # einen eigenen Faktor (OP_FAB_LICHT_RKL), sie war mit 0,15 richtig.
    lines.append('?(isNil "OP_FAB_LICHT_ROT"): OP_FAB_LICHT_ROT = 0.22')
    lines.append('?(isNil "OP_FAB_LICHT_RKL"): OP_FAB_LICHT_RKL = 0.15')
    lines.append('_l0 = 0')
    lines.append('?(!isNil "OP_TK_LAMPS"): _l0 = count OP_TK_LAMPS')
    lines.append(f'_teile exec "\\{PREFIX}\\lights.sqs"')
    if hat_korb and AUFZUG.get("lampe_idx") is not None:
        lines.append(f'[_car, _l0 + {AUFZUG["lampe_idx"]}] exec "\\{PREFIX}\\korblampe.sqs"')
    lines.append("exit")
    return "\n".join(lines) + "\n"


def _sqs_num(c):
    if isinstance(c, (list, tuple)):
        return "[" + ", ".join(f"{float(v):.3f}" for v in c) + "]"
    return f"{c:.3g}"


def lights_sqs(cl):
    table = []
    for (i, j), cols in sorted(cl.items()):
        # [r, g, b, hell, kegel, reichw., [x, y, z] Lage im Modell, [dx, dy, dz] Richtung oder [](, strahlerradius m)]
        cs = ", ".join("[" + ", ".join(_sqs_num(c) for c in col) + "]" for col in cols)
        t = f"{CLS}_{i + 20}_{j + 20}"
        table.append(f'?(_t == "{t}"): _n = {len(cols)}')
        table.append(f'?(_t == "{t}"): _cs = [{cs}]')
    body = "\n".join(table)
    if LIGHT_MODE == "memory":  # alt: Speicherpunkte lampaN / lampaN_dir im P3D
        att, att_dir = '[_o, format ["lampa%1", _k]]', '[_o, format ["lampa%1", _k], format ["lampa%1_dir", _k]]'
    else:  # Offset und Richtung als Zahlen (Modellraum des Teils; Teile stehen mit setDir 0)
        att, att_dir = '[_o, _c select 6]', '[_o, _c select 6, _c select 7]'
    if FAB_SPOTS:
        # TUNNEL-LIGHT: Unreal-Reichweite (Element 5) und, bei Spots, Kegel mit Richtung
        spot_lines = ('?((_c select 5) > 0): _l setLightAttenuation [0, 0, 0, 1, 0, _c select 5]\n'
                      f'?((_c select 4) > 0): _l lightAttachObject {att_dir}\n'
                      '?((_c select 4) > 0): _l setLightCone (_c select 4)\n'
                      f'?((_c select 4) <= 0): _l lightAttachObject {att}')
    else:
        spot_lines = f'_l lightAttachObject {att}'
    if SOURCE_ON:  # LAMP-CORE: Strahlerradius (Element 8), vor dem Anhaengen
        spot_lines = '?((_c select 8) > 0): _l setLightSourceRadius (_c select 8)\n' + spot_lines
    return f"""; Fab-Tunnel: Lichter der Demo-Karte einschalten (fab_demo.py, MrDudeX). ERZEUGT.
; Aufruf: [teil1, teil2, ...] exec "\\{PREFIX}\\lights.sqs" -- je Lampe ein "#lightpoint" (Lage/Richtung: Elemente 6/7 der Tabelle).
; Globale Listen: OP_TK_LAMPS (Lichter), OP_TK_LB (Helligkeit), OP_TK_LC (Farbe [r,g,b]) fuer Messlaeufe (TunnelOptik.ps1).
_b = 0.07
?(isNil "OP_TK_LAMPS"): OP_TK_LAMPS = []
?(isNil "OP_TK_LB"): OP_TK_LB = []
?(isNil "OP_TK_LC"): OP_TK_LC = []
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
_l setLightAmbient [(_c select 0) * {LAMP_AMB}, (_c select 1) * {LAMP_AMB}, (_c select 2) * {LAMP_AMB}]
_l setLightBrightness (_c select 3)
{spot_lines}
OP_TK_LAMPS = OP_TK_LAMPS + [_l]
OP_TK_LB = OP_TK_LB + [_c select 3]
OP_TK_LC = OP_TK_LC + [[_c select 0, _c select 1, _c select 2]]
_k = _k + 1
goto "lampe"
"""


ANLAGE_SQS = """; Fab-Tunnel: Editor-Objekt "ganze Anlage" (fab_demo.py, MrDudeX). ERZEUGT.
; Aufruf ueber EventHandlers/init ([objekt]). Das Objekt markiert die Schachtmitte auf dem Gelaende; die Anlage reicht
; von dort ~46 m in die Tiefe (Boden ueber dem Meeresspiegel noetig) und ~110 x 75 m in die Flaeche, Nord = oben.
_o = _this select 0
~0.5
; beliebig viele Anlagen je Mission (seit 12.11.): jede baut ihre eigenen Teile, Lampen, Leitern und ihren Aufzug
?(isNil "OP_FAB_ANLAGEN"): OP_FAB_ANLAGEN = []
OP_FAB_ANLAGEN = OP_FAB_ANLAGEN + [_o]
OP_FAB_ANLAGE = _o
_p = getPosASL _o
; Gelaende unter dem Objekt (ASL): Objekthoehe ueber Grund abziehen
_h = (_p select 2) - ((getPos _o) select 2)
[_p select 0, _p select 1, _h] exec "\\op_tunfab\\aufbau.sqs"
exit
"""

ZEIGEN_SQS = """; Fab-Tunnel: Leitern, Aufzug und Rufknoepfe dem Spieler bekannt halten (fab_demo.py). ERZEUGT.
; Leiter-Aktionen (ladders[]) und addAction erscheinen nur fuer Objekte in der Zielliste der Gruppe.
#z
{player reveal _x} forEach OP_FAB_ZEIGEN
~2
goto "z"
"""

AUFZUG_SQS = """; Fab-Tunnel: Aufzug fahren (fab_demo.py, MrDudeX). ERZEUGT.
; addAction am Korb ("Aufzug fahren": zum anderen Halt) und an den Rufknoepfen ("Aufzug rufen": zu diesem Halt).
; Wer im Korb steht, faehrt mit (setPosASL in jedem Bild; attachTo wirkt erst ab der Arma-2-Stufe).
_t = _this select 0
; der Korb der Anlage, zu der _t gehoert (Korb selbst oder einer ihrer Rufknoepfe)
_e = []
{if (_t == (_x select 0) || _t in (_x select 3)) then {_e = _x}} forEach OP_FAB_AUFZUEGE
?(count _e == 0): exit
_car = _e select 0
?(isNull _car): exit
?(_car in OP_FAB_AUFZUG_BELEGT): exit
_zl = _e select 1
_zh = _e select 2
_m = (_zl + _zh) / 2
_p = getPosASL _car
_z = _p select 2
_ziel = _zl
?(_t == _car && _z < _m): _ziel = _zh
?(_t != _car && ((getPosASL _t) select 2) > _m): _ziel = _zh
?(abs (_ziel - _z) < 0.05): exit
OP_FAB_AUFZUG_BELEGT = OP_FAB_AUFZUG_BELEGT + [_car]
OP_FAB_AUFZUG_FAEHRT = true
; Rundumleuchte am Korb (14.11.): dreht orange, solange der Korb belegt ist, und 5 s nach der Ankunft; dazu Warnton
[_car] exec "\\op_tunfab\\rkl.sqs"
_car say ["fabAufzugStart", 80]
; Schachttore (14.11.): das Tor dieses Halts schliesst (senkt sich), bevor der Korb abfaehrt
_tore = []
?(count _e > 4): _tore = _e select 4
{if (abs ((_x select 1) - _z) < 4) then {[_x select 0, _x select 1, 0] exec "\\op_tunfab\\torfahrt.sqs"}} forEach _tore
?(count _tore == 0): goto "los"
~1.4
#los
_mit = []
{_q = getPosASL _x; if ((((_q select 0) - (_p select 0)) ^ 2 + ((_q select 1) - (_p select 1)) ^ 2) < 2.4 && (_q select 2) > _z - 0.6 && (_q select 2) < _z + 2.5) then {_mit = _mit + [_x]}} forEach allUnits
; Hoehe jedes Mitfahrers ueber dem Korbboden (18.11.): er wird in jedem Bild auf Korbboden + diesen Abstand gesetzt, nicht
; nur um die Fahrstrecke verschoben. Vorher blieb auf der Fahrt nach unten wer an der Tuer stand ~2,2 m vor dem Halt
; auf der Oberkante des geschlossenen unteren Schachttors liegen (die Engine nimmt sie als Boden unter ihm, sobald der
; Korbboden darunter sinkt) und hing ueber dem Korb; nach oben schiebt der Korbboden, da trat es nicht auf.
_off = []
{_o = ((getPosASL _x) select 2) - _z; if (_o < 0) then {_o = 0}; if (_o > 0.5) then {_o = 0.5}; _off = _off + [_o]} forEach _mit
_dir = 1
?(_ziel < _z): _dir = -1
_z0 = _z
_v = 3.0
; Zeit ab Abfahrt (vorher lief _time schon, waehrend das Tor schloss: der Korb sprang 4 m)
_t0 = _time
_nf = 0
#fahrt
~0.01
if (_time >= _nf) then {_car say ["fabAufzugFahrt", 80]; _nf = _time + 3.9}
_nz = _z0 + _dir * _v * (_time - _t0)
?(_dir > 0 && _nz > _ziel): _nz = _ziel
?(_dir < 0 && _nz < _ziel): _nz = _ziel
_car setPosASL [_p select 0, _p select 1, _nz]
_i = 0
{_q = getPosASL _x; _x setPosASL [_q select 0, _q select 1, _nz + (_off select _i)]; _i = _i + 1} forEach _mit
_z = _nz
?(_nz != _ziel): goto "fahrt"
_car say ["fabAufzugStop", 80]
; Tor am Ziel hebt sich (oeffnet nach oben)
{if (abs ((_x select 1) - _ziel) < 4) then {[_x select 0, _x select 1, 2.4] exec "\\op_tunfab\\torfahrt.sqs"}} forEach _tore
; KI-Mitfahrer aussteigen lassen (14.11.): der Korb ist ein eigenes Objekt ohne Wegpunkte -- die KI fand von dort
; keinen Weg in das Wegenetz der Halle und blieb stehen. Sie tritt 2,2 m vor den Korb, in Richtung des Rufknopfs
; dieses Halts (er haengt neben der Tuer), und findet dann ihren Weg selbst.
_k = objNull
{_q = getPosASL _x; if (abs ((_q select 2) - _ziel) < 4) then {_k = _x}} forEach (_e select 3)
?(isNull _k): goto "frei"
_q = getPosASL _k
_dx = (_q select 0) - (_p select 0)
_dy = (_q select 1) - (_p select 1)
_l = sqrt (_dx * _dx + _dy * _dy)
?(_l < 0.1): goto "frei"
{if (_x != player && alive _x) then {_u = getPosASL _x; _x setPosASL [(_p select 0) + _dx / _l * 2.2, (_p select 1) + _dy / _l * 2.2, _u select 2]}} forEach _mit
#frei
OP_FAB_AUFZUG_BELEGT = OP_FAB_AUFZUG_BELEGT - [_car]
OP_FAB_AUFZUG_FAEHRT = (count OP_FAB_AUFZUG_BELEGT > 0)
exit
"""


TOR_SQS = """; Fab-Tunnel: Schachttor auf/zu (fab_demo.py, MrDudeX). ERZEUGT. Aktion am Tor.
_t = _this select 0
_tz = -99999
{_l = []; if (count _x > 4) then {_l = _x select 4}; {if ((_x select 0) == _t) then {_tz = _x select 1}} forEach _l} forEach OP_FAB_AUFZUEGE
?(_tz < -9000): exit
_ziel = 2.4
?(((getPosASL _t) select 2) - _tz > 1.2): _ziel = 0
[_t, _tz, _ziel] exec "\\op_tunfab\\torfahrt.sqs"
exit
"""

TORFAHRT_SQS = """; Fab-Tunnel: Schachttor bewegen (fab_demo.py, MrDudeX). ERZEUGT. [tor, z geschlossen, hub] -- hub 0 = zu, 2,4 = auf.
_t = _this select 0
_tz = _this select 1
_ziel = _this select 2
_q = getPosASL _t
_o0 = (_q select 2) - _tz
_d = _ziel - _o0
?(abs _d < 0.02): exit
_dauer = (abs _d) / 2.0
#lauf
~0.01
_f = _time / _dauer
?(_f > 1): _f = 1
_t setPosASL [_q select 0, _q select 1, _tz + _o0 + _d * _f]
?(_f < 1): goto "lauf"
exit
"""


KORBLAMPE_SQS = """; Fab-Tunnel: das Licht der Korblampe an den Korb haengen (fab_demo.py, MrDudeX). ERZEUGT. [korb, index]
; lights.sqs haengt jedes Licht an einen Speicherpunkt seiner Zelle; die Korblampe faehrt aber mit dem Korb.
; index = Stelle des Lichts in OP_TK_LAMPS (fab_demo.py zaehlt die Lampen der Zellen in der Aufbau-Reihenfolge).
; 18.11.: heller (x OP_FAB_LICHT_KORB), das Glas leuchtet mit eigener heller Textur.
_car = _this select 0
_i = _this select 1
~3
_e = []
{if ((_x select 0) == _car) then {_e = _x}} forEach OP_FAB_AUFZUEGE
?(count _e < 7): exit
?(_i >= count OP_TK_LAMPS): exit
_l = OP_TK_LAMPS select _i
_l lightAttachObject [_car, "lampe"]
_b = OP_TK_LB select _i
; licht-aa-Fassung von lights.sqs (mit OP_TK_LC) setzt Helligkeit x OP_FAB_LICHT
if (!isNil "OP_TK_LC") then {_b = _b * OP_FAB_LICHT}
_b = _b * OP_FAB_LICHT_KORB
_c = [1, 0.85, 0.6]
if (!isNil "OP_TK_LC") then {if (_i < count OP_TK_LC) then {_c = OP_TK_LC select _i}}
_e set [6, [_l, _b, _c]]
_an = true
if (!isNil "OP_FAB_LAMPEN_AN") then {_an = OP_FAB_LAMPEN_AN}
?(_an): _l setLightBrightness _b
?(_an): _car setObjectTexture [KORBGLAS_IDX, "\\PREFIX\\KORBGLAS_hell.paa"]
exit
"""

RKL_SQS = """; Fab-Tunnel: Rundumkennleuchte am Fahrkorb (fab_demo.py, MrDudeX). ERZEUGT. [korb]
; 18.11. (Eigentuemer): Der Leuchtkopf der wandmontierten Korblampe leuchtet rot (Textur _rot), und ein rotes Licht
; kreist dicht am Kopf um die Lampenachse (aus der Wand heraus) -- 360 Grad, 0,8 s je Umdrehung. Das Licht haengt
; per lightAttachObject in Modellkoordinaten am Korb und faehrt so ohne Nachziehen mit. Solange der Korb belegt ist und
; noch 5 s nach der Ankunft; die normale Korblampe ist so lange gedimmt.
_car = _this select 0
?(_car in OP_FAB_RKL): exit
OP_FAB_RKL = OP_FAB_RKL + [_car]
_e = []
{if ((_x select 0) == _car) then {_e = _x}} forEach OP_FAB_AUFZUEGE
?(count _e < 8): goto "ende"
_k = _e select 7
?(count _k < 4): goto "ende"
_m = _k select 0
_ax = _k select 1
_u = _k select 2
_v = _k select 3
_lb = _e select 6
_lamp = objNull
_b0 = 0
_c0 = [1, 0.85, 0.6]
if (count _lb > 1) then {_lamp = _lb select 0; _b0 = _lb select 1}
if (count _lb > 2) then {_c0 = _lb select 2}
_r = "#lightpoint" createVehicle (getPos _car)
_r setLightColor [1, 0.06, 0.03]
_r setLightAmbient [0, 0, 0]
_r setLightBrightness 0
; Das Licht im Kopf selbst wird rot und schwach: Es beleuchtet das Glas von innen (der Korb faehrt, ein Eigenschein
; des Glases wirkt auf bewegten Objekten nicht -- korb1-1811: das rote Glas blieb dunkel, solange die Lampe gedimmt war).
?(!isNull _lamp): _lamp setLightColor [1, 0.08, 0.04]
?(!isNull _lamp): _lamp setLightBrightness (_b0 * 0.15)
_car setObjectTexture [KORBGLAS_IDX, "\\PREFIX\\KORBGLAS_rot.paa"]
_aus = -1
_na = 0
_t0 = _time
#lauf
~0.01
if (_aus < 0 && _time >= _na) then {_car say ["fabAufzugAlarm", 80]; _na = _time + 0.98}
_a = (_time - _t0) * 450
_c = 0.17 * (cos _a)
_s = 0.17 * (sin _a)
_r lightAttachObject [_car, [(_m select 0) + 0.05 * (_ax select 0) + _c * (_u select 0) + _s * (_v select 0), (_m select 1) + 0.05 * (_ax select 1) + _c * (_u select 1) + _s * (_v select 1), (_m select 2) + 0.05 * (_ax select 2) + _c * (_u select 2) + _s * (_v select 2)]]
_r setLightBrightness (OP_FAB_LICHT_RKL * (0.05 + 0.07 * (abs (sin (_a / 2)))))
?(_car in OP_FAB_AUFZUG_BELEGT): _aus = -1
?(!(_car in OP_FAB_AUFZUG_BELEGT) && _aus < 0): _aus = _time
?(_aus < 0): goto "lauf"
?(_time - _aus < 5): goto "lauf"
deleteVehicle _r
; Lampen per Funk aus (lampen.sqs, OP_FAB_LAMPEN_AN): die Korblampe bleibt dann aus
_an = true
if (!isNil "OP_FAB_LAMPEN_AN") then {_an = OP_FAB_LAMPEN_AN}
?(!isNull _lamp): _lamp setLightColor _c0
?(!isNull _lamp && _an): _lamp setLightBrightness _b0
?(!isNull _lamp && !_an): _lamp setLightBrightness 0
?(_an): _car setObjectTexture [KORBGLAS_IDX, "\\PREFIX\\KORBGLAS_hell.paa"]
?(!_an): _car setObjectTexture [KORBGLAS_IDX, ""]
#ende
OP_FAB_RKL = OP_FAB_RKL - [_car]
exit
"""

TUER_SQS = """; Fab-Tunnel: Tuer auf/zu (fab_demo.py, MrDudeX). ERZEUGT. Aktion an der Tuer; dreht sie in 1 s um die Angel.
_t = _this select 0
_zu = -1
_auf = -1
{if ((_x select 0) == _t) then {_zu = _x select 1; _auf = _x select 2}} forEach OP_FAB_TUEREN
?(_zu < 0): exit
?(_t in OP_FAB_TUER_LAEUFT): exit
OP_FAB_TUER_LAEUFT = OP_FAB_TUER_LAEUFT + [_t]
_p = getPosASL _t
_d0 = getDir _t
_dz = ((_zu - _d0 + 540) mod 360) - 180
_ziel = _zu
?(abs _dz < 5): _ziel = _auf
_dd = ((_ziel - _d0 + 540) mod 360) - 180
_k = 0
#lauf
~0.03
_k = _k + 1
_t setDir (_d0 + _dd * _k / 30)
_t setPosASL _p
?(_k < 30): goto "lauf"
OP_FAB_TUER_LAEUFT = OP_FAB_TUER_LAEUFT - [_t]
exit
"""


if __name__ == "__main__":
    if "--selftest" in sys.argv:
        sys.exit(selftest())
    main()
