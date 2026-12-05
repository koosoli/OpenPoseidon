#!/usr/bin/env python3
"""Nur lights.sqs neu schreiben (TUNNEL-OPTIK, MrDudeX 2026-11-11).

Eine Lichtaenderung (Helligkeit, Farbe, Kegel, Reichweite, Lage) braucht seit dem Offset-Modus von fab_demo.py keine
neuen Modelle mehr: dieses Skript liest nur layout.json aus dem Unreal-Export und die Zellen des vorhandenen Pakets
(stage.json, Dateien fd_<i>_<j>.p3d) und schreibt lights.sqs mit derselben Umrechnung wie fab_demo.py.

Aufruf:  python fab_lights.py <ue-export>/layout.json <fab-stage>/stage.json <ausgabe>/lights.sqs
         python fab_lights.py ... <ausgabe>/lichter.sqf   (Endung .sqf: SQF-Ausdruck fuer einen LAUFENDEN Tunnel, der
         die Lampen aus OP_TK_LAMPS loescht und ueber OP_FAB_TEILE neu setzt; TunnelOptik.ps1 Arm-Schluessel LIGHTS=)
Umgebung wie fab_demo.py: OP_FAB_CAL, OP_FAB_LAMP_GAIN, OP_FAB_LAMP_AMB, OP_FAB_SPOTS, OP_FAB_LIGHT_FORMULA,
OP_FAB_SOURCE_RADIUS (LAMP-CORE: 0 = kein setLightSourceRadius, fuer Builds ohne den Befehl).
"""
import json
import math
import re
import sys
from pathlib import Path

import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parent))
import fab_demo as fd  # noqa: E402

Z0 = 36.02  # wie fab_demo.main


def cells_from_stage(stage_json):
    files = json.loads(Path(stage_json).read_text())["files"]
    out = set()
    for f in files:
        m = re.fullmatch(r"fd_(\d+)_(\d+)\.p3d", f)
        if m:
            out.add((int(m.group(1)) - 20, int(m.group(2)) - 20))
    return out


def collect(layout, cells):
    cell_lamps, dropped = {}, 0
    for l in layout["lights"]:
        if "Directional" in l["kind"] or "Sky" in l["kind"]:
            continue
        g = fd.to_game(np.array([l["pos_m"]], float), Z0)[0]
        col = tuple(float(c) for c in l.get("color_srgb", (1, 1, 1))[:3])
        if l.get("use_temperature"):
            col = tuple(c * k for c, k in zip(col, fd.kelvin_rgb(float(l.get("temperature", 6500.0)))))
        cone, reach, d = 0.0, 0.0, None
        if fd.FAB_SPOTS:
            reach = float(l.get("attenuation_radius", 0.0) or 0.0)
            if "Spot" in l.get("kind", "") and l.get("axes"):
                f = l["axes"][0]
                d = np.array([f[0], f[2], -f[1]], float)
                n = float(np.linalg.norm(d))
                if n > 1e-6:
                    d, cone = d / n, float(l.get("outer_cone_angle", 44.0))
                else:
                    d = None
        ij = (int(math.floor(g[0] / fd.CELL)), int(math.floor(g[2] / fd.CELL)))
        if ij not in cells:
            dropped += 1
            continue
        origin = np.array([(ij[0] + 0.5) * fd.CELL, 0.0, (ij[1] + 0.5) * fd.CELL])
        off = [round(float(v), 3) for v in (g - origin)]
        dd = [round(float(v), 4) for v in d] if d is not None else []
        # LAMP-CORE: Element 8 = Strahlerradius [m] (nur mit fd.SOURCE_ON, sonst Tabelle wie vorher)
        src = (fd.lamp_source_radius(l),) if fd.SOURCE_ON else ()
        cell_lamps.setdefault(ij, []).append(col + (fd.lamp_brightness(l), round(cone, 2), round(reach, 2), off, dd) + src)
    return cell_lamps, dropped


def _num(v):
    if isinstance(v, (list, tuple)):
        return "[" + ",".join(_num(x) for x in v) + "]"
    return f"{float(v):.4g}"


def lights_sqf(cl, amb):
    """Ein einziger SQF-Ausdruck (fuer die Harness-Eval): alte Lampen weg, neue nach Tabelle setzen."""
    tab = ",".join(f'["{fd.CLS}_{i + 20}_{j + 20}",[' + ",".join(_num(c[:6]) + "," + _num(c[6]) + "," + _num(c[7])
                                                       if False else "[" + ",".join(_num(x) for x in c) + "]"
                                                       for c in cols) + "]]"
                   for (i, j), cols in sorted(cl.items()))
    a = _num(amb)
    # LAMP-CORE: nur mit Strahlerradius (ein aelterer Build kennt setLightSourceRadius nicht)
    src = "if ((_c select 8)>0) then {_l setLightSourceRadius (_c select 8)}; " if fd.SOURCE_ON else ""
    return ("{deleteVehicle _x} forEach OP_TK_LAMPS; OP_TK_LAMPS=[]; OP_TK_LB=[]; OP_TK_LC=[]; "
            f"OP_TK_TAB=[{tab}]; "
            "{_o=_x; _t=typeOf _o; {if ((_x select 0)==_t) then {{_c=_x; "
            '_l="#lightpoint" createVehicle (getPos _o); _l setLightColor _c; '
            f"_l setLightAmbient [(_c select 0)*{a},(_c select 1)*{a},(_c select 2)*{a}]; "
            "_l setLightBrightness (_c select 3); " + src +
            "if ((_c select 5)>0) then {_l setLightAttenuation [0,0,0,1,0,_c select 5]}; "
            "if ((_c select 4)>0) then {_l lightAttachObject [_o,_c select 6,_c select 7]; _l setLightCone (_c select 4)} "
            "else {_l lightAttachObject [_o,_c select 6]}; "
            "OP_TK_LAMPS=OP_TK_LAMPS+[_l]; OP_TK_LB=OP_TK_LB+[_c select 3]; "
            "OP_TK_LC=OP_TK_LC+[[_c select 0,_c select 1,_c select 2]]} forEach (_x select 1)}} forEach OP_TK_TAB} "
            "forEach OP_FAB_TEILE; count OP_TK_LAMPS")


def main(argv):
    if len(argv) != 3:
        print(__doc__)
        return 1
    layout = json.loads(Path(argv[0]).read_text())
    cells = cells_from_stage(argv[1])
    cl, dropped = collect(layout, cells)
    if argv[2].lower().endswith(".sqf"):
        Path(argv[2]).write_text(lights_sqf(cl, fd.LAMP_AMB))
    else:
        Path(argv[2]).write_text(fd.lights_sqs(cl), newline="\r\n")
    n = sum(len(v) for v in cl.values())
    print(f"lights.sqs: {n} Lampen in {len(cl)} Zellen, {dropped} ausserhalb der Paketzellen verworfen")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
