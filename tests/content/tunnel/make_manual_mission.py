"""Erzeugt missions\\tunnel-manuell.Eden (manueller Tunnel-Test, Tunnel-Kit v2). Aufruf: python make_manual_mission.py"""
from pathlib import Path

OUT = Path(__file__).resolve().parent / "missions" / "tunnel-manuell.Eden"

# Netz (Weltkoordinaten x, y; Boden 5 m unter dem Gelaende). Einfahrt bei 4870,11305 mit der Rampe nach Sueden.
#   Einfahrt -> gerade (11293) -> Kreuzung (11281) -> Sued: gerade (11269) -> Ecke (11257) -> West: gerade (4858,11257)
#   Kreuzung West: gerade (4858,11281); offene Enden mit Abschlusswaenden.
PIECES = [
    ("tkE", "OP_TunnelEntrance", 4870, 11305, 0),
    ("tkP1", "OP_TunnelStraight", 4870, 11293, 180),
    ("tkP2", "OP_TunnelCross", 4870, 11281, 180),
    ("tkP3", "OP_TunnelStraight", 4858, 11281, 270),
    ("tkP4", "OP_TunnelStraight", 4870, 11269, 180),
    ("tkP5", "OP_TunnelCorner", 4870, 11257, 180),
    ("tkP6", "OP_TunnelStraight", 4858, 11257, 270),
    ("tkC1", "OP_TunnelCap", 4876, 11281, 90),    # Kreuzung Ost
    ("tkC2", "OP_TunnelCap", 4852, 11281, 270),   # Ende Seitenstueck West
    ("tkC3", "OP_TunnelCap", 4852, 11257, 270),   # Ende hinterer Gang
]
LIT = ["tkE", "tkP1", "tkP2", "tkP3", "tkP4", "tkP5", "tkP6"]

INIT = [
    "; Manueller Tunnel-Test (Tunnel-Kit v2 + Build MrDudeX-Tunnel). Erzeugt von make_manual_mission.py.",
    "; Netz: Einfahrt (Rampe nach Sueden) -> gerades Stueck -> Kreuzung -> Seitengang West und Rundgang ueber die",
    "; Ecke im Sueden. Deckenleuchten aus dem Paket (lights.sqs), offene Enden mit Abschlusswaenden.",
    "{_x setCaptive true} forEach [player, a1, a2, a3]",
    'tkPr = "HeliHEmpty" createVehicle [4870, 11305, 0]',
    "tkPr setPos [4870, 11305, 0]",
    "tkH = (getPosASL tkPr) select 2",
    "deleteVehicle tkPr",
]
for var, cls, x, y, d in PIECES:
    INIT += [f'{var} = "{cls}" createVehicle [{x}, {y}, 0]', f"{var} setDir {d}", f"{var} setPosASL [{x}, {y}, tkH]"]
INIT += [
    f'[{", ".join(LIT)}] exec "\\op_tunnelkit\\lights.sqs"',
    "showCinemaBorder false",
    'hint "Tunnel steht (Einfahrt suedlich von dir, Leuchten an). Funk 0-0-: 1 KI in den Tunnel, 2 Kreuzung, 3 Seitengang, '
    '4 hinaus, 5 oben ueber den Tunnel, 6 Leuchten an/aus, 7 du in den Tunnel, 8 du nach oben, 9 KI zu dir, '
    '0 KI in den hinteren Gang (ueber die Ecke)"',
    "tkLampsOn = true",
    "exit",
]

TRIG = [
    ("ALPHA", "KI: in den Tunnel (gerades Stueck)", "a1 doMove [4870,11295,-5]; a2 doMove [4870,11292,-5]; a3 doMove [4870,11289,-5]"),
    ("BRAVO", "KI: zur Kreuzung", "a1 doMove [4870,11281,-5]; a2 doMove [4871.5,11282,-5]; a3 doMove [4868.5,11280,-5]"),
    ("CHARLIE", "KI: in den Seitengang (West)", "a1 doMove [4855,11281,-5]; a2 doMove [4858,11281,-5]; a3 doMove [4861,11281,-5]"),
    ("DELTA", "KI: hinaus nach oben", "a1 doMove [4870,11321,0]; a2 doMove [4873,11322,0]; a3 doMove [4867,11322,0]"),
    ("ECHO", "KI: oben ueber den Tunnel zur Kreuzung", "a1 doMove [4869.5,11281,0]; a2 doMove [4872,11282,0]; a3 doMove [4867,11280,0]"),
    ("FOXTROT", "Leuchten an/aus", "tkLampsOn = !tkLampsOn; {if (tkLampsOn) then {_x setLightBrightness 0.07} else {_x setLightBrightness 0}} forEach OP_TK_LAMPS"),
    ("GOLF", "Du: in den Tunnel setzen", "player setPosASL [4870, 11296, tkH - 4.9]"),
    ("HOTEL", "Du: nach oben setzen", "player setPos [4880, 11325, 0]"),
    ("INDIA", "KI: zu dir (auch unter der Erde)", "tkPP = getPosASL player; {_x doMove [tkPP select 0, tkPP select 1, (tkPP select 2) - tkH]} forEach [a1, a2, a3]"),
    ("JULIET", "KI: in den hinteren Gang (ueber die Ecke)", "a1 doMove [4855,11257,-5]; a2 doMove [4858,11257,-5]; a3 doMove [4861,11257,-5]"),
]

UNITS = [("pl", 4900, True), ("a1", 4904, False), ("a2", 4907, False), ("a3", 4910, False)]


def sqm():
    L = ["version=11;", "class Mission", "{", '\taddOns[]={"op_tunnelkit"};', '\taddOnsAuto[]={"op_tunnelkit"};',
         "\trandomSeed=4711;", "\tclass Intel", "\t{", "\t\tstartWeather=0.1;", "\t\tforecastWeather=0.1;",
         "\t\tstartFog=0;", "\t\tforecastFog=0;", "\t\tyear=1985;", "\t\tmonth=6;", "\t\tday=21;", "\t\thour=12;",
         "\t\tminute=0;", "\t};", "\tclass Groups", "\t{", f"\t\titems={len(UNITS)};"]
    for i, (name, x, player) in enumerate(UNITS):
        L += [f"\t\tclass Item{i}", "\t\t{", '\t\t\tside="WEST";', "\t\t\tclass Vehicles", "\t\t\t{", "\t\t\t\titems=1;",
              "\t\t\t\tclass Item0", "\t\t\t\t{", f"\t\t\t\t\tposition[]={{{x},0,11345}};", "\t\t\t\t\tazimut=180;",
              f"\t\t\t\t\tid={i};", '\t\t\t\t\tside="WEST";', '\t\t\t\t\tvehicle="SoldierWB";']
        if player:
            L.append('\t\t\t\t\tplayer="PLAYER COMMANDER";')
        L += ["\t\t\t\t\tleader=1;", "\t\t\t\t\tskill=0.6;", f'\t\t\t\t\ttext="{name}";', "\t\t\t\t};", "\t\t\t};", "\t\t};"]
    L += ["\t};", "\tclass Sensors", "\t{", f"\t\titems={len(TRIG)};"]
    for i, (act, text, code) in enumerate(TRIG):
        L += [f"\t\tclass Item{i}", "\t\t{", f"\t\t\tposition[]={{{4895 + 2 * i},0,11350}};", "\t\t\ta=0;", "\t\t\tb=0;",
              f'\t\t\tactivationBy="{act}";', "\t\t\trepeating=1;", "\t\t\tinterruptable=1;", '\t\t\tage="UNKNOWN";',
              f'\t\t\ttext="{text}";', '\t\t\texpActiv="' + code.replace('"', '""') + '";', "\t\t\tclass Effects",
              "\t\t\t{", "\t\t\t};", "\t\t};"]
    L += ["\t};", "};"]
    return "\r\n".join(L) + "\r\n"


OUT.mkdir(parents=True, exist_ok=True)
(OUT / "mission.sqm").write_bytes(sqm().encode("latin1"))
(OUT / "init.sqs").write_bytes(("\r\n".join(INIT) + "\r\n").encode("latin1"))
print("geschrieben:", OUT)
