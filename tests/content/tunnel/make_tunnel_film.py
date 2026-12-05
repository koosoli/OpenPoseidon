"""Erzeugt missions\\tunnel-film.Eden: ein Kurzfilm (reines Kameraskript, ~2,5 Minuten) durch die Fab-Tunnelanlage.

    python make_tunnel_film.py [wege.json]        (wege.json: fab-stage\\wege.json, Standard neben diesem Skript gesucht)

Ablauf (Sekunden ab Filmbeginn, nach dem Aufbau der Anlage):
   0  Totale der Schachtanlage in der Abendsonne, ein Hubschrauber zieht darueber
   9  Lkw und Jeep fahren vor, der Trupp sitzt ab
  25  der Trupp geht zum Schacht
  35  Kran-Fahrt ueber den Schachtrand, Blick in die Tiefe
  45  der Aufzug faehrt mit drei Mann hinab (von unten gesehen), dann Ankunft in der Halle
  63  Halle: der Trupp geht los, Arbeiter und Posten
  76  Bahntunnel (Blick wie Fab-Bild 23): eine Streife kommt entgegen
  90  Kamerafahrt: den Bahntunnel entlang, an der Streife vorbei, in den Ziegelgang (Nebengang), durch ihn hindurch
      bis in die Mitte der Halle, Blick den Schacht hinauf, Abblende, Abspann
Danach steht der Spieler im Bahntunnel und kann sich umsehen.

Geraeusche und Musik: sound\\*.ogg, rechnerisch erzeugt von src\\film_sounds.py (keine fremden Aufnahmen).
Koordinaten: "Pose" = Spielkoordinaten der Anlage relativ zum Unreal-Ursprung im Massstab 1,2 (wie vergleich-posen.txt
und wege.json): Welt x = SX + 37,2 + px, Welt y = SY + pz, Hoehe ueber Gelaende. Schachtmitte = Pose (-37,2; 0).
"""
import json
import math
import shutil
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
OUT = HERE / "missions" / "tunnel-film.Eden"
SX, SY = 6400, 5600
OX = 37.2                      # 31 m x Massstab 1,2
HOUR, MINUTE = 18, 40          # Abendsonne an der Oberflaeche
NIGHT_SKIP = 0.0               # Stunden, die beim Schnitt unter die Erde vergehen. 3 = Nacht: sieht am besten aus, aber die
                               # Engine faellt dann unter der Erde auf ~5 Bilder/s (110 Lichter, film4 13.11.) -- darum 0

wege = Path(sys.argv[1]) if len(sys.argv) > 1 else next(
    (p for p in (HERE / "fab-stage" / "wege.json", HERE / "wege.json") if p.exists()), None)
NODES = list(json.loads(wege.read_text())["nodes"].values()) if wege else []


def W(px, pz):
    return round(SX + OX + px, 2), round(SY + pz, 2)


def floor(px, pz, guess=-46.0, lo=-49.5, hi=-43.0):
    """Bodenhoehe (ueber Gelaende, negativ) am naechsten Wegknoten der Anlage."""
    best = None
    for x, y, z in NODES:
        if lo <= y <= hi:
            d = math.hypot(x - px, z - pz)
            if best is None or d < best[0]:
                best = (d, y)
    return round(best[1], 2) if best and best[0] < 2.5 else guess


def asl(px, pz, dz=0.15, **kw):
    x, y = W(px, pz)
    return f"[{x}, {y}, fbH + ({round(floor(px, pz, **kw) + dz, 2)})]"


def mv(px, pz, **kw):
    x, y = W(px, pz)
    return f"[{x}, {y}, {floor(px, pz, **kw)}]"


def cam(px, h, pz):
    x, y = W(px, pz)
    return f"[{x}, {y}, {h}]"


CAR = (-33.43, 6.99)            # Aufzugkorb (Pose)
KORB_BODEN = 1.22               # Boden des Korbs ueber seinem Ursprung (film10: e1 stand dort; mit +0,4 sank er mitten
                                # in der Fahrt in den Korb und zappelte)
TR_STOP = (-20, -58)            # Halt des Lkw: suedlich des Schachts (dort liegt nichts unter der Erde, die KI faehrt gerade)
JP_STOP = (-29, -51)

# ---------------------------------------------------------------------------------------------- Einheiten (mission.sqm)
FAR = (150, 160)               # Sammelplatz ausser Sicht fuer alle, die erst unter der Erde auftreten
UNITS = [
    # name, Klasse, Pose x, z, Richtung, Gruppe, extra
    ("pl", "SoldierWB", FAR[0] + 20, FAR[1], 0, "pl", 'player="PLAYER COMMANDER";'),
    ("heli", "UH60", 289, -134, 292, "heli", 'special="FLY";'),
    ("tr", "Truck5t", -20, -170, 0, "tr", ""),
    ("jp", "Jeep", -27, -148, 0, "jp", ""),
    ("s1", "OfficerW", -10, -180, 0, "trupp", ""),
    ("s2", "SoldierWB", -12, -180, 0, "trupp", ""),
    ("s3", "SoldierWMG", -14, -180, 0, "trupp", ""),
    ("e1", "OfficerW", FAR[0], FAR[1], 0, "e", ""),
    ("e2", "SoldierWB", FAR[0] + 2, FAR[1], 0, "e", ""),
    ("h1", "Civilian3", FAR[0], FAR[1] + 4, 0, "h1", ""),
    ("p1", "SoldierWB", FAR[0], FAR[1] + 8, 0, "p", ""),
    ("p2", "SoldierWB", FAR[0] + 2, FAR[1] + 8, 0, "p", ""),
    ("c1", "SoldierWB", FAR[0] + 4, FAR[1] + 8, 0, "c1", ""),
    ("w1", "SoldierWB", FAR[0], FAR[1] + 12, 0, "w", ""),
]


def sqm():
    groups = []
    for u in UNITS:
        if u[5] not in groups:
            groups.append(u[5])
    L = ["version=11;", "class Mission", "{", '\taddOns[]={"op_tunfab"};', '\taddOnsAuto[]={"op_tunfab"};',
         "\trandomSeed=1311;", "\tclass Intel", "\t{", "\t\tstartWeather=0.25;", "\t\tforecastWeather=0.25;",
         "\t\tstartFog=0.05;", "\t\tforecastFog=0.05;", "\t\tyear=1985;", "\t\tmonth=6;", "\t\tday=21;",
         f"\t\thour={HOUR};", f"\t\tminute={MINUTE};", "\t};", "\tclass Groups", "\t{", f"\t\titems={len(groups)};"]
    uid = 0
    for gi, g in enumerate(groups):
        mem = [u for u in UNITS if u[5] == g]
        L += [f"\t\tclass Item{gi}", "\t\t{", '\t\t\tside="WEST";', "\t\t\tclass Vehicles", "\t\t\t{", f"\t\t\t\titems={len(mem)};"]
        for k, (name, cls, px, pz, az, _g, extra) in enumerate(mem):
            x, y = W(px, pz)
            L += [f"\t\t\t\tclass Item{k}", "\t\t\t\t{", f"\t\t\t\t\tposition[]={{{x},0,{y}}};", f"\t\t\t\t\tazimut={az};",
                  f"\t\t\t\t\tid={uid};", '\t\t\t\t\tside="WEST";', f'\t\t\t\t\tvehicle="{cls}";']
            if extra:
                L.append("\t\t\t\t\t" + extra)
            if k == 0:
                L.append("\t\t\t\t\tleader=1;")
            L += ["\t\t\t\t\tskill=0.6;", f'\t\t\t\t\ttext="{name}";', "\t\t\t\t};"]
            uid += 1
        L += ["\t\t\t};", "\t\t};"]
    L += ["\t};", "};"]
    return "\r\n".join(L) + "\r\n"


# ------------------------------------------------------------------------------------------------------------ Skripte
EXT = """// Tunnel-Film: Geraeusche und Musik (sound\\*.ogg, erzeugt von src\\film_sounds.py -- eigene, rechnerisch erzeugte Klaenge)
class CfgSounds
{
	sounds[] = {filmWind, filmTunnel, filmAufzug, filmSchlag, filmMusik};
	class filmWind {name = "filmWind"; sound[] = {"wind.ogg", db-4, 1.0}; titles[] = {};};
	class filmTunnel {name = "filmTunnel"; sound[] = {"tunnel.ogg", db+0, 1.0}; titles[] = {};};
	class filmAufzug {name = "filmAufzug"; sound[] = {"aufzug.ogg", db+2, 1.0}; titles[] = {};};
	class filmSchlag {name = "filmSchlag"; sound[] = {"schlag.ogg", db+0, 1.0}; titles[] = {};};
	class filmMusik {name = "filmMusik"; sound[] = {"musik.ogg", db+0, 1.0}; titles[] = {};};
};
"""

INIT = f"""; Tunnel-Film (make_tunnel_film.py, MrDudeX). Schwarzbild, Anlage aufbauen, dann film.sqs.
cutText ["", "BLACK OUT", 0.01]
showCinemaBorder true
FILM_FERTIG = false
FILM_T = -1
FILM_Z = 0
{{_x setCaptive true}} forEach [pl, s1, s2, s3, e1, e2, h1, p1, p2, c1, w1]
{{_x setBehaviour "SAFE"; _x setSpeedMode "LIMITED"}} forEach [s1, e1, h1, p1, c1, w1]
{{_x moveInCargo tr}} forEach [s1, s2, s3]
heli flyInHeight 45
fbPr = "HeliHEmpty" createVehicle [{SX}, {SY}, 0]
fbPr setPos [{SX}, {SY}, 0]
fbH = (getPosASL fbPr) select 2
deleteVehicle fbPr
OP_FAB_TEILE = []
OP_FAB_FERTIG = false
[{SX}, {SY}, fbH] exec "\\op_tunfab\\aufbau.sqs"
playSound "filmWind"
~1
titleText ["O P E N   P O S E I D O N", "PLAIN", 2]
~11
titleText ["Die Anlage wird aufgebaut und die Kolonne rollt an -- das dauert ein bis zwei Minuten", "PLAIN DOWN", 2]
~6
titleText ["nach dem Fab-Asset\\nU n d e r g r o u n d   T u n n e l\\nvon MacKenzie Shirk", "PLAIN", 2]
#warte
~1
?(!OP_FAB_FERTIG): goto "warte"
~2
[] exec "film.sqs"
exit
"""


# ------------------------------------------------------------------------------------- Kamerafahrt (Szene 8, 13.11.)
# Wegpunkte (Pose x, z) auf den Mittellinien, gemessen aus den begehbaren Flaechen (wege.json "walk"): Bahntunnel
# Sohle -46, Mitte z ~0 (x <= 4) bis -1,5 (x 20-32); Ziegelgang x -9,6..-7,2 (Mitte -8,4) und z 19,25..21,6 (Mitte 20,4),
# Boden -45,32; Uebergang in die Halle bei x -39..-36. Im Bahntunnel faehrt die Kamera 1 m noerdlich der Mitte, weil dort
# die Streife steht.
FLUG = [(38, 0.3), (32, -0.5), (26, -0.5), (20, -0.4), (14, 0.2), (8, 0.6), (3, 1.0), (-2, 1.1), (-6.0, 1.0),
        (-7.8, 1.1), (-8.8, 1.8), (-8.9, 3.0), (-8.6, 4.5), (-8.4, 6), (-8.4, 10), (-8.4, 14), (-8.4, 18.4), (-8.8, 19.7), (-10.0, 20.4),
        (-13, 20.4), (-18, 20.4), (-24, 20.4), (-30, 20.4), (-33, 20.4), (-35.0, 20.6), (-36.6, 20.8), (-37.5, 20.3),
        (-37.7, 19.2), (-37.4, 18.0), (-37.3, 16.5), (-37.3, 14.5), (-37.3, 12.5), (-37.3, 10.2),
        (-37.3, 7.5), (-37.3, 4.5), (-37.3, 2.5)]   # bis unter die Schachtoeffnung (bei z 8-14 haengt der Laufsteg-Ring darueber)
# Ecken (film10): Tuer Bahntunnel -> Ziegelgang x -9,6..-7,2 ab z ~2,8; Westende Ziegelgang x -38,5, Abstieg zur Halle
# x -38,5..-36,0 -- die Kamera nimmt die Ecken aussen: >= 1,7 m zu den Innenecken (-7,2; 2,8) und (-36,0; 19,25)
FLUG_V = 2.8          # m/s auf den Geraden; in Kurven bis 60 % langsamer, Anfang und Ende weich
FLUG_H = 1.55         # Augenhoehe ueber dem Boden
FLUG_DT = 0.25        # s je Kameraschritt


def _walk():
    if not wege:
        return []
    return json.loads(wege.read_text()).get("walk", [])


def flugbahn():
    """Catmull-Rom durch FLUG, nach Bogenlaenge abgetastet; je Punkt (x, h, z) mit geglaetteter Bodenhoehe."""
    P = [FLUG[0]] + FLUG + [FLUG[-1]]
    dense = []
    for i in range(1, len(P) - 2):
        p0, p1, p2, p3 = P[i - 1], P[i], P[i + 1], P[i + 2]
        for k in range(20):
            t = k / 20
            dense.append(tuple(0.5 * (2 * p1[j] + (-p0[j] + p2[j]) * t + (2 * p0[j] - 5 * p1[j] + 4 * p2[j] - p3[j]) * t * t
                                      + (-p0[j] + 3 * p1[j] - 3 * p2[j] + p3[j]) * t ** 3) for j in range(2)))
    dense.append(FLUG[-1])
    walk = _walk()
    fl = []
    for x, z in dense:
        near = sorted(h for wx, wz, h in walk if abs(wx - x) < 0.7 and abs(wz - z) < 0.7 and -47.5 < h < -44.5)
        fl.append(near[len(near) // 2] if near else None)
    last = next((f for f in fl if f is not None), -46.0)
    for i, f in enumerate(fl):
        fl[i] = last = (f if f is not None else last)
    s = [0.0]
    for i in range(1, len(dense)):
        s.append(s[-1] + math.dist(dense[i], dense[i - 1]))
    # Boden ueber ~3 m glaetten (Stufe Bahntunnel -> Ziegelgang)
    sm = []
    for i in range(len(dense)):
        w = [fl[j] for j in range(len(dense)) if abs(s[j] - s[i]) < 1.5]
        sm.append(sum(w) / len(w))
    return dense, s, sm


def flug_schritte():
    dense, s, fl = flugbahn()
    L = s[-1]

    def at(d):
        d = max(0.0, min(L, d))
        i = max(1, next((k for k in range(1, len(s)) if s[k] >= d), len(s) - 1))
        f = 0 if s[i] == s[i - 1] else (d - s[i - 1]) / (s[i] - s[i - 1])
        return tuple(dense[i - 1][j] + (dense[i][j] - dense[i - 1][j]) * f for j in range(2)), fl[i - 1] + (fl[i] - fl[i - 1]) * f

    def heading(d):
        (a, _), (b, _) = at(d - 1.5), at(d + 1.5)
        return math.atan2(b[1] - a[1], b[0] - a[0])

    out, d, t = [], 0.0, 0.0
    while d < L:
        turn = abs((heading(d + 1.5) - heading(d - 1.5) + math.pi) % (2 * math.pi) - math.pi)
        v = FLUG_V * (1 - 0.6 * min(1.0, turn / (math.pi / 2)))
        v *= min(1.0, 0.35 + d / 6.0) * min(1.0, 0.15 + (L - d) / 7.0)
        (x, z), f = at(d)
        (tx, tz), tf = at(d + 5.0)
        if d + 5.0 > L:  # am Ende: die letzte Richtung verlaengern
            (ax, az), _ = at(L - 2.0)
            (bx, bz), _ = at(L)
            k = (d + 5.0 - L) / 2.0
            tx, tz = bx + (bx - ax) * k, bz + (bz - az) * k
        out.append((round(x, 2), round(f + FLUG_H, 2), round(z, 2), round(tx, 2), round(tf + FLUG_H - 0.25, 2), round(tz, 2)))
        d += v * FLUG_DT
        t += FLUG_DT
    return out, L, t


def film():
    L = []
    a = L.append

    def shot(pos, target, fov, pos2=None, t=0, fov2=None, target2=None):
        """Schnitt auf eine Einstellung; mit pos2/t faehrt die Kamera danach langsam weiter."""
        a(f"_cam camSetPos {pos}")
        a(f"_cam camSetTarget {target}")
        a(f"_cam camSetFov {fov}")
        a("_cam camCommit 0")
        a("@camCommitted _cam")
        if pos2:
            a(f"_cam camSetPos {pos2}")
            if target2:
                a(f"_cam camSetTarget {target2}")
            if fov2:
                a(f"_cam camSetFov {fov2}")
            a(f"_cam camCommit {t}")

    def unten(name, px, pz, d):
        a(f"{name} setPosASL {asl(px, pz)}")
        a(f"{name} setDir {d}")

    a("; Tunnel-Film: Kamera, Darsteller, Ton (make_tunnel_film.py, MrDudeX). ERZEUGT -- nicht von Hand aendern.")
    a("; Zwei Grenzen der Engine bestimmen den Aufbau (gemessen film4-film6, 13.11.):")
    a(";  * jeder Soldat unter der Erde kostet die Simulation ~1,5-2 ms je Schritt -> hoechstens sieben Mann unten")
    a(";  * ein Marschbefehl an der Anlage laesst das Spiel 2-40 s stehen (Wegsuche) -> es gibt genau einen (die Streife),")
    a(";    und der faellt in die Schwarzblende; alle anderen Darsteller stehen, die Bewegung kommt von der Kamera")
    a("; ---- Darsteller unter die Erde (alles im Schwarzbild) ----")
    unten("h1", -38.4, 6.0, 200)
    unten("p1", 24.0, -1.5, 270)       # Streife auf der Mittellinie des Bahntunnels (am Rand treten sie auf der Stelle)
    unten("p2", 27.0, -1.5, 270)
    unten("e2", -35.0, 4.5, 33)        # erwartet den Aufzug in der Halle (nur einer faehrt: zwei im Korb zappeln)
    a('e2 disableAI "MOVE"')            # sonst laeuft er seinem Gruppenfuehrer e1 in den Korb nach
    unten("c1", 4.5, 14.0, 270)
    unten("w1", -58.0, -1.0, 90)
    a("_q = getPosASL OP_FAB_AUFZUG")
    a(f"e1 setPosASL [_q select 0, _q select 1, (_q select 2) + {KORB_BODEN}]")
    a("e1 setDir 200")
    a('e1 disableAI "MOVE"')
    a("~1")
    a("; ---- Vorspann: Titel auf Schwarz, Musik, die Fahrzeuge rollen an ----")
    a('playSound "filmMusik"')
    a('titleText ["U N T E R G R U N D", "PLAIN", 2]')
    tx, ty = W(*TR_STOP)
    a(f"tr doMove [{tx}, {ty}, 0]")
    x, y = W(*JP_STOP)
    a(f"jp doMove [{x}, {y}, 0]")
    x, y = W(-900, 360)
    a(f"heli doMove [{x}, {y}, 0]")
    a('playSound "filmWind"')
    a("; der Korb steht nach dem Aufbau unten: mit den beiden Mann hinauffahren, sie fahren im Film wieder hinab")
    a('[OP_FAB_AUFZUG, e1, 0] exec "\\op_tunfab\\aufzug.sqs"')
    a("~5")
    a("FILM_Z = time")
    a("FILM_T = 0")
    a("; ---- 1: Totale im Gegenlicht, die Kolonne kommt von Sueden, der Hubschrauber zieht darueber ----")
    a(f'_cam = "camera" camCreate {cam(24, 3, -72)}')
    a('_cam cameraEffect ["internal", "back"]')
    shot(cam(24, 3, -72), cam(-37.2, 2, -10), 0.75, cam(15, 10.5, -64), 10, 0.62)
    a('cutText ["", "BLACK IN", 3]')
    a("~4")
    a('titleText ["", "PLAIN", 1]')
    a("~5")
    a("; ---- 2: Lkw und Jeep fahren vor ----")
    a('playSound "filmWind"')
    shot(cam(-6.5, 1.7, -53), "tr", 0.55, cam(-8, 2.0, -57), 16)
    a("_w = 0")
    a("#anfahrt")
    a("~0.5")
    a("_w = _w + 0.5")
    a("_q = getPos tr")
    a(f'?(_w < 14 && ((((_q select 0) - {tx}) ^ 2 + ((_q select 1) - {ty}) ^ 2) > 64) && (_w < 3 || (speed tr) > 1)): goto "anfahrt"')
    a("~1")
    a("; ---- 3: der Trupp sitzt ab (naeher, von schraeg hinten) ----")
    a("{unassignVehicle _x} forEach [s1, s2, s3]")
    a("[s1, s2, s3] orderGetIn false")
    a("_q = getPos tr")
    a("_cam camSetPos [(_q select 0) + 5.5, (_q select 1) - 7.5, 1.5]")
    a("_cam camSetTarget tr")
    a("_cam camSetFov 0.5")
    a("_cam camCommit 0")
    a("@camCommitted _cam")
    a("_cam camSetPos [(_q select 0) + 3.5, (_q select 1) - 9.5, 1.9]")
    a("_cam camCommit 9")
    a('playSound "filmWind"')
    a("~8.5")
    a("; ---- 4: Kran ueber den Schachtrand, Blick in die Tiefe ----")
    shot(cam(-37, 5, -23.5), cam(-37, -12, 0), 0.7, cam(-37, 9.5, -11.5), 10, target2=cam(-37, -46, 3))
    a("~8.5")
    a('cutText ["", "BLACK OUT", 1.2]')
    a("~1.3")
    a("; ---- im Schwarzbild: der einzige Marschbefehl des Films (die Streife im Bahntunnel) ----")
    a('(group p1) setFormation "COLUMN"')
    a(f"p1 doMove {mv(-1.0, 0.0)}")
    a(f"p2 doMove {mv(2.0, 0.0)}")
    a("~0.5")
    a("; ---- 5: der Aufzug faehrt hinab -- die Kamera faehrt neben dem Korb mit ----")
    if NIGHT_SKIP:
        a(f"skipTime {NIGHT_SKIP}")
    a('playSound "filmTunnel"')
    a('playSound "filmAufzug"')
    a('[OP_FAB_AUFZUG, e1, 0] exec "\\op_tunfab\\aufzug.sqs"')
    # erst von der Hallensohle hinauf zum Korb (oben im Schacht ist es dunkel), dann die letzten Meter neben dem Korb
    cx, cz = CAR
    shot(cam(-42.5, -45.0, 0.5), "OP_FAB_AUFZUG", 0.7, cam(-40.8, -44.9, 1.8), 8)
    a('cutText ["", "BLACK IN", 1.5]')
    a("~7.5")
    a("_cam camSetFov 0.75")
    a("_q = getPosASL OP_FAB_AUFZUG")
    a("_cam camSetPos [(_q select 0) - 2.3, (_q select 1) - 2.9, ((_q select 2) - fbH) + 2.0]")
    a("_cam camSetTarget e1")
    a("_cam camCommit 0")
    a("@camCommitted _cam")
    a("_te = time + 9.5")
    a("#mitfahrt")
    a("_q = getPosASL OP_FAB_AUFZUG")
    a("_cam camSetPos [(_q select 0) - 2.3, (_q select 1) - 2.9, ((_q select 2) - fbH) + 2.0]")
    a("_cam camCommit 0")
    a(f"e1 setPosASL [_q select 0, _q select 1, (_q select 2) + {KORB_BODEN}]")
    a("~0.01")
    a('?(time < _te): goto "mitfahrt"')
    a("; ---- 6: Halle, langsame Fahrt quer ----")
    shot(cam(-46.5, -44.6, -7.5), cam(-33, -43.5, 4), 0.65, cam(-40.0, -44.2, -9.8), 12, target2=cam(-30, -43.0, 5))
    a("~5")
    a('playSound "filmTunnel"')
    a("~7.5")
    a("; ---- 7: Bahntunnel (Fab-Bild 23), die Streife kommt entgegen ----")
    shot(cam(-14, -43.0, 0.1), cam(22, -47.0, -0.6), 0.84, cam(-9.5, -44.0, -0.1), 14, 0.72)
    a("~13.5")
    a("; ---- 8: Kamerafahrt den Bahntunnel entlang, in den Ziegelgang und durch ihn bis in die Mitte der Halle ----")
    a('playSound "filmTunnel"')
    steps, flen, ftime = flug_schritte()
    x, h, z, tx, th, tz = steps[0]
    shot(cam(x, h, z), cam(tx, th, tz), 0.7)
    for k, (x, h, z, tx, th, tz) in enumerate(steps[1:]):
        if k and k % 60 == 0:
            a('playSound "filmTunnel"')
        a(f"_cam camSetPos {cam(x, h, z)}")
        a(f"_cam camSetTarget {cam(tx, th, tz)}")
        a(f"_cam camCommit {FLUG_DT}")
        a(f"~{FLUG_DT}")
    a(f"; Fahrt: {flen:.0f} m in {ftime:.0f} s")
    a("; Ankunft in der Hallenmitte: langsam den Schacht hinaufsehen")
    # Ziel als unsichtbares Objekt in fester Hoehe (ASL): ein Ziel ueber Gelaende liegt ueber dem Schacht im Gelaendeloch
    # und war zu hoch -- die Kamera kippte ueber die Senkrechte (film10/11: Schild "Keep clear" kopfueber)
    a(f'fbZiel = "HeliHEmpty" createVehicle {cam(-37.2, 0, -3.5)}')
    x, y = W(-37.2, -3.5)
    a(f"fbZiel setPosASL [{x}, {y}, fbH - 4]")   # ~80 Grad steil: der Schacht ist oben enger als die Halle (film13)
    a("_cam camSetTarget fbZiel")
    a("_cam camSetFov 0.8")
    # Die Kamera kippt 14 s lang nach oben, die Abblende kommt bei gut der Haelfte: am Ende der Drehung stand sie in
    # film10-14 jedes Mal vor dem Aufzugturm ("Keep clear"), auf halbem Weg sieht sie den Himmel ueber dem Schacht
    a("_cam camCommit 14")
    a("~5")
    a('cutText ["", "BLACK OUT", 3.5]')
    a("~4")
    a('titleText ["U N T E R G R U N D\\n\\nFab-Asset Underground Tunnel von MacKenzie Shirk\\nin Open Poseidon", "PLAIN", 2]')
    a("~7")
    a("; ---- danach: selbst umsehen ----")
    a('_cam cameraEffect ["terminate", "back"]')
    a("camDestroy _cam")
    a("showCinemaBorder false")
    a(f"pl setPosASL {asl(38 * 1.2, -1.2)}")
    a("pl setDir 270")
    a('titleText ["", "PLAIN", 1]')
    a('cutText ["", "BLACK IN", 3]')
    a("FILM_FERTIG = true")
    a('hint "Der Film ist zu Ende. Du stehst im Bahntunnel und kannst dich umsehen."')
    a("exit")
    return "\r\n".join(L) + "\r\n"


OUT.mkdir(parents=True, exist_ok=True)
(OUT / "mission.sqm").write_bytes(sqm().encode("latin1"))
(OUT / "init.sqs").write_bytes(INIT.replace("\n", "\r\n").encode("latin1"))
(OUT / "film.sqs").write_bytes(film().encode("latin1"))
(OUT / "description.ext").write_bytes(EXT.replace("\n", "\r\n").encode("latin1"))
snd = HERE / "film-sound"
if snd.exists():
    (OUT / "sound").mkdir(exist_ok=True)
    for f in snd.glob("*.ogg"):
        shutil.copyfile(f, OUT / "sound" / f.name)
print("geschrieben:", OUT, "| Wegknoten:", len(NODES))
