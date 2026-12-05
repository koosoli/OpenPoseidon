"""FBX-Leser ohne Blender gegen Blender pruefen (MrDudeX, 15.11.2026): liest FBX eines Unreal-Exports mit
fbx_lesen.py und vergleicht mit den npz, die fab_extract.py mit Blender geschrieben hat (gleiche Felder, gleicher Raum).

    python fbx_vergleich.py <ue-export> <npz-ordner-blender> [hoechstens n Modelle, Standard 40]

Je Modell: Ecken (beide Richtungen, naechster Nachbar ueber Lage + UV), Dreiecke, Slot-Namen, Wicklung (Anteil der
Dreiecke mit cross . n > 0). Ergebnis-Zeilen PASS/FAIL, Ende mit Zusammenfassung.
"""
import sys
from pathlib import Path

import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parent))
import fbx_lesen  # noqa: E402


def nn_max(A, B, cell=0.05):
    """groesster Abstand von Punkten A zum naechsten Punkt in B (Raster-Suche, ohne scipy)."""
    from collections import defaultdict
    g = defaultdict(list)
    kb = np.floor(B[:, :3] / cell).astype(np.int64)
    for i, k in enumerate(map(tuple, kb)):
        g[k].append(i)
    worst = 0.0
    ka = np.floor(A[:, :3] / cell).astype(np.int64)
    step = max(1, len(A) // 4000)
    for i in range(0, len(A), step):
        k = ka[i]
        best = 1e9
        for dx in (-1, 0, 1):
            for dy in (-1, 0, 1):
                for dz in (-1, 0, 1):
                    for j in g.get((k[0] + dx, k[1] + dy, k[2] + dz), ()):
                        best = min(best, float(np.linalg.norm(A[i] - B[j])))
        worst = max(worst, best if best < 1e9 else cell * 2)
    return worst


def wind(d):
    P, T, N = d['pos'].astype(np.float64), d['tri'], d['nrm'].astype(np.float64)
    c = np.cross(P[T[:, 1]] - P[T[:, 0]], P[T[:, 2]] - P[T[:, 0]])
    return float((np.einsum('ij,ij->i', c, N[T].mean(1)) > 0).mean())


def main():
    exp, ref = Path(sys.argv[1]), Path(sys.argv[2])
    n = int(sys.argv[3]) if len(sys.argv) > 3 else 40
    files = [f for f in sorted((exp / 'meshes').glob('*.fbx')) if (ref / (f.stem + '.npz')).exists()][:n]
    bad = 0
    for f in files:
        b = dict(np.load(ref / (f.stem + '.npz')))
        p = fbx_lesen.szene_npz(f, 'unreal')
        if p is None:
            print(f'FAIL  {f.stem}: Python-Leser liefert nichts')
            bad += 1
            continue
        A = np.concatenate([p['pos'], p['uv'] * 0.01], 1).astype(np.float64)
        B = np.concatenate([b['pos'], b['uv'] * 0.01], 1).astype(np.float64)
        d1, d2 = nn_max(A, B), nn_max(B, A)
        sp, sb = sorted(str(x) for x in p['slots']), sorted(str(x) for x in b['slots'])
        wp, wb = wind(p), wind(b)
        ok = d1 < 2e-3 and d2 < 2e-3 and len(p['tri']) == len(b['tri']) and sp == sb and abs(wp - wb) < 0.02
        bad += not ok
        print(f'{"PASS" if ok else "FAIL"}  {f.stem}: Abstand {d1:.4f}/{d2:.4f} m, Dreiecke {len(p["tri"])}/{len(b["tri"])}, '
              f'Slots {"gleich" if sp == sb else f"{sp} / {sb}"}, Wicklung {wp:.2f}/{wb:.2f}', flush=True)
    print(f'ENDE  {len(files) - bad} von {len(files)} gleich')
    sys.exit(1 if bad else 0)


if __name__ == '__main__':
    main()
