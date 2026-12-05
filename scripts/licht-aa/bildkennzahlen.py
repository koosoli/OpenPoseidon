#!/usr/bin/env python3
"""Bild-Kennzahlen fuer den Vergleich Tunnel <-> Fab-Vorlage (Licht-AA, 11.11.2026).

Aufruf:  bildkennzahlen.py [--ziel NN[,NN..]] bild1.png [bild2.png ...]
Ausgabe: je Bild eine Zeile (CSV mit ;) und, mit --ziel, der Abstand zu den Fab-Bildern NN.

Kennzahlen (alle im angezeigten Bild, sRGB 0..255, auf 480x270 verkleinert):
  p1 p5 p50 p95 p99   Helligkeits-Perzentile (Rec.709-Luma)
  schwarz             Anteil der Pixel mit Luma < 8 in Prozent ("abgesoffen")
  sat                 mittlere Saettigung (max-min)/max in Prozent
  dunkel/mitte/hell   mittlere Farbe des dunkelsten Zehntels, der mittleren 20 %, des hellsten Zehntels
  rand                Helligkeit Rand / Mitte (Vignette + Bildaufbau)

Die FAB-Tabelle unten sind dieselben Kennzahlen der 24 Bilder der Fab-Seite "Underground Tunnel"
(https://www.fab.com/listings/6c9e3f18-0b5e-4240-9aea-eecb515175c1), gemessen am 11.11.2026.
Es sind nur Zahlen, kein Bildinhalt.
"""
import sys

import numpy as np
from PIL import Image

W, H = 480, 270

# nr: (p5, p50, p95, p99, schwarz%, sat%, rand, dunkel, mitte, hell)
FAB = {
    0: (20, 37, 79, 109, 0.0, 31, 0.46, (23, 19, 22), (46, 35, 33), (116, 81, 59)),
    1: (14, 36, 63, 77, 0.6, 24, 0.45, (11, 14, 18), (38, 35, 34), (77, 66, 54)),
    2: (10, 21, 58, 66, 0.6, 44, 0.29, (4, 11, 17), (18, 22, 26), (52, 63, 59)),
    3: (14, 41, 113, 173, 0.0, 34, 0.73, (9, 15, 18), (35, 42, 41), (98, 130, 115)),
    4: (11, 29, 101, 196, 0.2, 27, 0.55, (7, 12, 17), (30, 29, 29), (97, 120, 109)),
    5: (20, 30, 48, 60, 0.0, 22, 0.72, (21, 19, 21), (36, 29, 27), (50, 51, 43)),
    6: (27, 44, 64, 89, 0.0, 42, 0.87, (31, 24, 22), (53, 42, 30), (92, 69, 38)),
    7: (24, 49, 146, 214, 0.0, 50, 0.62, (31, 22, 19), (62, 47, 30), (191, 153, 87)),
    8: (13, 29, 121, 204, 0.0, 60, 0.82, (18, 12, 15), (47, 24, 16), (173, 123, 67)),
    9: (13, 38, 88, 153, 0.0, 38, 0.45, (12, 13, 16), (44, 37, 28), (122, 101, 59)),
    10: (18, 31, 74, 88, 0.0, 30, 0.42, (18, 17, 19), (39, 29, 23), (86, 76, 57)),
    11: (10, 25, 82, 204, 0.2, 51, 0.36, (9, 10, 15), (37, 22, 17), (133, 99, 54)),
    12: (10, 19, 49, 57, 0.5, 37, 0.40, (7, 10, 15), (27, 18, 17), (43, 55, 52)),
    13: (18, 31, 76, 111, 0.0, 25, 0.50, (20, 16, 17), (36, 30, 25), (73, 86, 75)),
    14: (24, 38, 62, 79, 0.0, 26, 0.59, (20, 24, 29), (34, 39, 41), (71, 68, 56)),
    15: (23, 39, 61, 104, 0.0, 26, 0.57, (19, 23, 27), (39, 39, 39), (86, 72, 56)),
    16: (13, 30, 71, 142, 0.0, 42, 0.46, (13, 13, 16), (38, 27, 21), (114, 84, 44)),
    17: (20, 35, 64, 82, 0.0, 25, 0.69, (17, 19, 21), (36, 35, 31), (74, 70, 47)),
    18: (12, 28, 59, 74, 0.0, 46, 0.63, (18, 10, 15), (40, 25, 19), (65, 63, 49)),
    19: (10, 30, 77, 150, 0.6, 47, 0.32, (7, 10, 15), (39, 28, 22), (122, 89, 46)),
    20: (15, 33, 53, 82, 0.0, 61, 0.68, (20, 14, 15), (50, 30, 17), (81, 58, 30)),
    21: (24, 43, 173, 247, 0.0, 64, 1.34, (35, 21, 14), (60, 40, 20), (210, 177, 111)),
    22: (24, 44, 108, 154, 0.0, 47, 0.55, (24, 21, 19), (54, 43, 27), (133, 115, 70)),
    23: (15, 27, 56, 80, 0.0, 32, 0.38, (11, 15, 20), (24, 29, 32), (68, 64, 46)),
}
# Median ueber alle 24 Bilder: das allgemeine Ziel, wenn kein passendes Einzelbild genannt ist.
FAB_MEDIAN = (15, 33, 74, 109, 0.0, 38, 0.55, (17, 15, 18), (39, 30, 27), (86, 72, 56))


def kennzahlen(pfad):
    im = np.asarray(Image.open(pfad).convert("RGB").resize((W, H), Image.BILINEAR), dtype=np.float32)
    lum = 0.2126 * im[..., 0] + 0.7152 * im[..., 1] + 0.0722 * im[..., 2]
    q = lambda p: float(np.percentile(lum, p))
    mx, mn = im.max(-1), im.min(-1)
    sat = float(np.where(mx > 0, (mx - mn) / np.maximum(mx, 1.0), 0.0).mean() * 100.0)
    order = np.argsort(lum.ravel())
    px = im.reshape(-1, 3)[order]
    n = len(px)
    seg = lambda a, b: tuple(int(round(v)) for v in px[int(a * n):int(b * n)].mean(0))
    yy, xx = np.mgrid[0:H, 0:W]
    rr = np.hypot(xx / W - 0.5, yy / H - 0.5)
    mitte, rand = lum[rr < 0.2].mean(), lum[rr > 0.5].mean()
    return {
        "p1": q(1), "p5": q(5), "p50": q(50), "p95": q(95), "p99": q(99),
        "schwarz": float((lum < 8).mean() * 100.0), "sat": sat,
        "rand": float(rand / max(mitte, 1e-3)),
        "dunkel": seg(0, 0.1), "mitte": seg(0.4, 0.6), "hell": seg(0.9, 1.0),
    }


def farbton(rgb):
    """Farbe ohne Helligkeit: (G/R, B/R) mit kleinem Sockel, damit fast Schwarz keine Zufallsfarbe hat."""
    r = rgb[0] + 4.0
    return (rgb[1] + 4.0) / r, (rgb[2] + 4.0) / r


def abstand(k, ziel):
    """Gewichteter Abstand zu einer Fab-Zeile; 0 = gleich, ~1 = deutlich sichtbar anders.

    Helligkeiten in Blendenstufen (log2), damit dunkle Werte zaehlen; Farbe ueber die Verhaeltnisse
    G/R und B/R der drei Helligkeitsbereiche; Schwarzanteil und Saettigung linear.
    """
    p5, p50, p95, p99, schwarz, sat, _rand, dunkel, mitte, hell = ziel
    lg = lambda a, b: abs(np.log2((a + 2.0) / (b + 2.0)))
    teile = {
        "p5": 1.5 * lg(k["p5"], p5),
        "p50": 1.5 * lg(k["p50"], p50),
        "p95": 1.0 * lg(k["p95"], p95),
        "p99": 0.5 * lg(k["p99"], p99),
        "schwarz": abs(k["schwarz"] - schwarz) / 10.0,
        "sat": abs(k["sat"] - sat) / 15.0,
    }
    for name, soll in (("dunkel", dunkel), ("mitte", mitte), ("hell", hell)):
        g1, b1 = farbton(k[name])
        g0, b0 = farbton(soll)
        teile["farbe_" + name] = (abs(g1 - g0) + abs(b1 - b0)) / 0.3
    return float(sum(teile.values())), teile


def main(argv):
    ziele = None
    args = list(argv)
    if args and args[0] == "--ziel":
        ziele = [int(x) for x in args[1].split(",")]
        args = args[2:]
    if not args:
        print(__doc__)
        return 1
    print("bild;p1;p5;p50;p95;p99;schwarz%;sat%;rand;dunkel;mitte;hell;abstand;groesste_abweichung")
    for pfad in args:
        k = kennzahlen(pfad)
        if ziele:
            beste = min((abstand(k, FAB[z]) + (z,) for z in ziele), key=lambda t: t[0])
        else:
            beste = abstand(k, FAB_MEDIAN) + ("median",)
        gesamt, teile, _ = beste
        schlimm = max(teile, key=teile.get)
        print(";".join([
            pfad.replace("\\", "/").split("/")[-1],
            *(f"{k[x]:.0f}" for x in ("p1", "p5", "p50", "p95", "p99")),
            f"{k['schwarz']:.1f}", f"{k['sat']:.0f}", f"{k['rand']:.2f}",
            *(" ".join(str(v) for v in k[x]) for x in ("dunkel", "mitte", "hell")),
            f"{gesamt:.2f}", f"{schlimm}={teile[schlimm]:.2f}",
        ]))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
