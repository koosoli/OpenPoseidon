"""Erzeugt missions\\tunnel-fab-manuell.Eden: die Fab-Demo-Karte (fab_demo.py, @OP_TunnelFab) zum Selberspielen.

Ort wie der automatische Test fabdemo12 (SITE=auto): Schachtmitte 6400, 5600 auf Everon, Gelaende ~71,8 m, flach,
kein Baum oder Haus im Umkreis von 40 m. Die
Tunnel liegen 38 m tief (Boden ~32 m ueber dem Meer). Die Anlage baut sich beim Start auf (~15 s, ein Teil je Bild);
danach steht der Spieler im Bahntunnel. Funk 0-0-: siehe TRIG. Aufruf: python make_fab_manual_mission.py
"""
from pathlib import Path

OUT = Path(__file__).resolve().parent / "missions" / "tunnel-fab-manuell.Eden"
SX, SY = 6400, 5600          # Schachtmitte (Welt x, y): flach, kein Baum/Haus im Umkreis von 40 m (fabdemo12)
# Punkte relativ zur Schachtmitte (Ost, Nord) und Bodenhoehe relativ zum Gelaende (wie fabdemo.ps1)
# im Massstab 1 notiert; die Anlage ist seit 11.11. um S vergroessert (fab_demo.py OP_FAB_SCALE)
S = 1.2
SPOTS = {"bahntunnel": (38, -1, -38.33), "halle": (-1, 5, -38.52), "ziegelgang": (22, 17, -37.77)}


def xy(x, y):
    return round(SX + S * x, 2), round(SY + S * y, 2)


def at(name, dz=0.05):
    x, y, h = SPOTS[name]
    X, Y = xy(x, y)
    return f"[{X}, {Y}, fbH + ({round(S * h + dz, 3)})]"


BT = [xy(38, -1), xy(14, -1), xy(16, -1), xy(18, -1)]
HA = [xy(-1, 5), xy(1, 5), xy(-3, 5)]


INIT = [
    "; Fab-Tunnel (Demo-Karte des Fab-Pakets Underground Tunnel) zum Selberspielen. Erzeugt von make_fab_manual_mission.py.",
    "{_x setCaptive true} forEach [player, a1, a2, a3]",
    f"fbSX = {SX}",
    f"fbSY = {SY}",
    f'fbPr = "HeliHEmpty" createVehicle [{SX}, {SY}, 0]',
    f"fbPr setPos [{SX}, {SY}, 0]",
    "fbH = (getPosASL fbPr) select 2",
    "deleteVehicle fbPr",
    "fbLampsOn = true",
    "OP_FAB_TEILE = []",
    "OP_FAB_FERTIG = false",
    "OP_TK_LAMPS = []",
    "showCinemaBorder false",
    # TUNNEL-HAZE-OPTION (owner 12.11.): Nebel unter der Erde im Aktionsmenue, 0,1-Schritte (der Funk ist voll)
    'player addAction ["Nebel staerker (+0,1)", "nebel_plus.sqs"]',
    'player addAction ["Nebel schwaecher (-0,1)", "nebel_minus.sqs"]',
    f'[{SX}, {SY}, fbH] exec "\\op_tunfab\\aufbau.sqs"',
    'hint "Die Fab-Tunnelanlage wird aufgebaut (einige Sekunden, die Teile erscheinen nacheinander). Danach stehst du im Bahntunnel."',
    "#warte",
    "~3",
    '?(!OP_FAB_FERTIG): goto "warte"',
    "~3",
    f"player setPosASL {at('bahntunnel')}",
    "player setDir 270",
    'hint "Anlage steht. Funk 0-0-: 1 du in den Bahntunnel, 2 in die Halle, 3 in den Ziegelgang, 4 nach oben an den Schacht, '
    '5 KI zu dir, 6 KI durch den Bahntunnel, 7 KI in die Halle, 8 Leuchten an/aus, 9 in den Aufzug, 0 an die lange Leiter. '
    'Leitern: am Fuss oder oben das Aktionsmenue. Aufzug: im Korb Aufzug fahren, an der Tuer Aufzug rufen. '
    'Nebel: Aktionsmenue Nebel staerker/schwaecher (0 = aus)."',
    "exit",
]

TRIG = [
    ("ALPHA", "Du: in den Bahntunnel", f"player setPosASL {at('bahntunnel')}; player setDir 270"),
    ("BRAVO", "Du: in die Halle", f"player setPosASL {at('halle')}; player setDir 180"),
    ("CHARLIE", "Du: in den Ziegelgang", f"player setPosASL {at('ziegelgang')}; player setDir 270"),
    ("DELTA", "Du: nach oben an den Schacht", f"player setPos [{SX + 30 * S}, {SY - 30 * S}, 0]; player setDir 315"),
    ("ECHO", "KI: zu dir (auch unter der Erde)",
     "fbPP = getPosASL player; {_x doMove [fbPP select 0, fbPP select 1, (fbPP select 2) - fbH]} forEach [a1, a2, a3]"),
    ("FOXTROT", "KI: durch den Bahntunnel",
     f"{{_x setPosASL [{BT[0][0]}, {BT[0][1]}, fbH - {round(38.33 * S - 0.05, 2)}]}} forEach [a1, a2, a3]; "
     f"a1 doMove [{BT[1][0]}, {BT[1][1]}, -{38.33 * S:.2f}]; a2 doMove [{BT[2][0]}, {BT[2][1]}, -{38.33 * S:.2f}]; "
     f"a3 doMove [{BT[3][0]}, {BT[3][1]}, -{38.33 * S:.2f}]"),
    ("GOLF", "KI: in die Halle",
     f"a1 doMove [{HA[0][0]}, {HA[0][1]}, -{38.52 * S:.2f}]; a2 doMove [{HA[1][0]}, {HA[1][1]}, -{38.52 * S:.2f}]; "
     f"a3 doMove [{HA[2][0]}, {HA[2][1]}, -{38.52 * S:.2f}]"),
    ("HOTEL", "Leuchten an/aus",
     # 18.11.: lampen.sqs schaltet Lichtquellen (mit dem Rot-Faktor wie lights.sqs), Glas und Gehaeuse. Vorher setzte
     # der Funk alle Lichter auf LB x OP_FAB_LICHT, ohne den Rot-Faktor: danach waren die roten Signale zu stark.
     "fbLampsOn = !fbLampsOn; [fbLampsOn] exec \"\\op_tunfab\\lampen.sqs\""),
    ("INDIA", "Du: in den Aufzug (Aktion 'Aufzug fahren')",
     "fbC = getPosASL OP_FAB_AUFZUG; player setPosASL [fbC select 0, fbC select 1, (fbC select 2) + 0.4]"),
    ("JULIET", "Du: an den Fuss der langen Leiter",
     "fbC = getPosASL (OP_FAB_ZEIGEN select 0); player setPosASL [fbC select 0, fbC select 1, (fbC select 2) + 0.05]"),
]

UNITS = [("pl", 0, True), ("a1", 3, False), ("a2", 6, False), ("a3", 9, False)]


def sqm():
    L = ["version=11;", "class Mission", "{", '\taddOns[]={"op_tunfab"};', '\taddOnsAuto[]={"op_tunfab"};',
         "\trandomSeed=4711;", "\tclass Intel", "\t{", "\t\tstartWeather=0.1;", "\t\tforecastWeather=0.1;",
         "\t\tstartFog=0;", "\t\tforecastFog=0;", "\t\tyear=1985;", "\t\tmonth=6;", "\t\tday=21;", "\t\thour=12;",
         "\t\tminute=0;", "\t};", "\tclass Groups", "\t{", f"\t\titems={len(UNITS)};"]
    for i, (name, dx, player) in enumerate(UNITS):
        L += [f"\t\tclass Item{i}", "\t\t{", '\t\t\tside="WEST";', "\t\t\tclass Vehicles", "\t\t\t{", "\t\t\t\titems=1;",
              "\t\t\t\tclass Item0", "\t\t\t\t{", f"\t\t\t\t\tposition[]={{{SX + 30 + dx},0,{SY - 30}}};",
              "\t\t\t\t\tazimut=315;", f"\t\t\t\t\tid={i};", '\t\t\t\t\tside="WEST";', '\t\t\t\t\tvehicle="SoldierWB";']
        if player:
            L.append('\t\t\t\t\tplayer="PLAYER COMMANDER";')
        L += ["\t\t\t\t\tleader=1;", "\t\t\t\t\tskill=0.6;", f'\t\t\t\t\ttext="{name}";', "\t\t\t\t};", "\t\t\t};", "\t\t};"]
    L += ["\t};", "\tclass Sensors", "\t{", f"\t\titems={len(TRIG)};"]
    for i, (act, text, code) in enumerate(TRIG):
        L += [f"\t\tclass Item{i}", "\t\t{", f"\t\t\tposition[]={{{SX + 30 + 2 * i},0,{SY - 30}}};", "\t\t\ta=0;",
              "\t\t\tb=0;", f'\t\t\tactivationBy="{act}";', "\t\t\trepeating=1;", "\t\t\tinterruptable=1;",
              '\t\t\tage="UNKNOWN";', f'\t\t\ttext="{text}";', '\t\t\texpActiv="' + code.replace('"', '""') + '";',
              "\t\t\tclass Effects", "\t\t\t{", "\t\t\t};", "\t\t};"]
    L += ["\t};", "};"]
    return "\r\n".join(L) + "\r\n"


# TUNNEL-HAZE-OPTION: setTunnelHaze/tunnelHaze (Engine-Befehle ab Build mit TUNNEL-HAZE-OPTION); Startwert aus der
# Startdatei (WGR_TUNNEL_HAZE_STRENGTH), 0 = aus, 1 = Fab-Vergleich 12.11., hoechstens 3.
NEBEL_HINT = 'hint format ["Nebel unter der Erde: %1 (0 = aus, 1 = Fab-Vergleich, hoechstens 3)", tunnelHaze]'
NEBEL = {
    "nebel_plus.sqs": ["; Nebel unter der Erde staerker (+0,1)", "fbNb = tunnelHaze + 0.1",
                       "?(fbNb > 3): fbNb = 3", "setTunnelHaze fbNb", NEBEL_HINT, "exit"],
    "nebel_minus.sqs": ["; Nebel unter der Erde schwaecher (-0,1)", "fbNb = tunnelHaze - 0.1",
                        "?(fbNb < 0.05): fbNb = 0", "setTunnelHaze fbNb", NEBEL_HINT, "exit"],
}

OUT.mkdir(parents=True, exist_ok=True)
for name, lines in NEBEL.items():
    (OUT / name).write_bytes(("\r\n".join(lines) + "\r\n").encode("latin1"))
(OUT / "mission.sqm").write_bytes(sqm().encode("latin1"))
(OUT / "init.sqs").write_bytes(("\r\n".join(INIT) + "\r\n").encode("latin1"))
print("geschrieben:", OUT)
