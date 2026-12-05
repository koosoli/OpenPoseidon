#!/usr/bin/env python3
"""Bild-Kennzahlen fuer Phase 1/4 des Plans licht-aa-audit-plan-1811 (laeuft in der Cloud oder ueberall mit Pillow+numpy).

  flimmer <laufordner>...   Phase 1.3: zeitliche Schwankung an Kanten. Je Lauf shot.png + serie_XX.png
                            (Kamera steht). Mass = mittlere Standardabweichung der Helligkeit ueber die Bilder,
                            nur an Kantenpixeln (oberste 5 % des Gradienten im Mittelbild), in Graustufen 0..255.
  treppe <shot.png>...      Phase 1.4: Kantenbreite am Horizont. Je Spalte die Zeile mit dem staerksten senkrechten
                            Helligkeitssprung in der oberen Bildhaelfte; Breite = Pixel zwischen 10 % und 90 % des
                            Sprungs (Zeilen 40-75 % der Hoehe). Ausgabe: Median der Breite und Anteil der Spalten mit Breite <= 1 (harte Treppe).
  schwarz <shot.png>...     Phase 4.3: Anteil fast schwarzer Pixel (Helligkeit < 8) im mittleren Bilddrittel.
"""
import sys
from pathlib import Path

import numpy as np
from PIL import Image


def luma(path):
    a = np.asarray(Image.open(path).convert("RGB"), dtype=np.float32)
    return a @ np.array([0.2126, 0.7152, 0.0722], dtype=np.float32)


def flimmer(run_dir):
    d = Path(run_dir)
    frames = [d / "shot.png"] + sorted(d.glob("serie_*.png"))
    frames = [f for f in frames if f.exists()]
    if len(frames) < 3:
        return None
    stack = np.stack([luma(f) for f in frames])
    mean = stack.mean(axis=0)
    gy, gx = np.gradient(mean)
    grad = np.hypot(gx, gy)
    edge = grad >= np.percentile(grad, 95)
    std = stack.std(axis=0)
    return {"bilder": len(frames), "kante": float(std[edge].mean()), "gesamt": float(std.mean())}


def treppe(path):
    y = luma(path)
    h, w = y.shape
    # Horizont liegt in den Messbildern bei 40-75 % der Bildhoehe (Fernblick, leicht ueber den Horizont).
    top = y[int(h * 0.40) : int(h * 0.75)]
    d = np.abs(np.diff(top, axis=0))
    widths = []
    for x in range(0, w, 2):
        r = int(np.argmax(d[:, x]))
        if d[r, x] < 8:  # keine klare Kante in dieser Spalte
            continue
        lo, hi = max(r - 8, 0), min(r + 9, top.shape[0])
        col = top[lo:hi, x]
        a, b = col[0], col[-1]
        if abs(b - a) < 12:
            continue
        t = (col - a) / (b - a)
        inside = np.where((t > 0.1) & (t < 0.9))[0]
        widths.append(len(inside))
    if not widths:
        return None
    wv = np.array(widths)
    return {"spalten": len(wv), "breite_median": float(np.median(wv)), "anteil_hart": float((wv <= 1).mean())}


def schwarz(path):
    y = luma(path)
    h, w = y.shape
    mid = y[h // 3 : 2 * h // 3, w // 3 : 2 * w // 3]
    return {"anteil_schwarz": float((mid < 8).mean()), "helligkeit": float(mid.mean())}


def main(argv):
    if len(argv) < 3:
        print(__doc__)
        return 2
    fn = {"flimmer": flimmer, "treppe": treppe, "schwarz": schwarz}[argv[1]]
    for p in argv[2:]:
        r = fn(p)
        print(p, r if r is None else {k: round(v, 3) if isinstance(v, float) else v for k, v in r.items()})
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
