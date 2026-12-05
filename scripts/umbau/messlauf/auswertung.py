#!/usr/bin/env python3
"""WGPU-Umbau Messgeruest: Auswertung eines Messlaufs (Paket 0, 18.11.2026).

Liest <messordner>/manifest.csv und die Logs, rechnet je Lauf die Kennzahlen und je Arm den Median,
vergleicht jeden Arm mit dem Referenzarm (erster Arm im Plan oder --ref) und wendet die Tore an:

  T1 Build      exe/dll-Stempel im Log == erwarteter Commit
  T2 Fehler     Anzahl [ERR-Zeilen (gegen Referenzarm)
  T5 Leistung   Median-fps-Unterschied gegen Rauschgrenze (Streuung des Referenzarms, mind. 2 %)
  T6 Bild       Anteil Pixel > 8/255 gegen Referenz, Rauschgrenze = Referenz Lauf 1 gegen Lauf 2
  T7 Ruckler    Bildzeit p99 (Median der Fenster) nicht schlechter als +10 % und +2 ms (ab 2 Laeufen je Arm)
  T8 Stoerung   GPU p95 > 1.5 x GPU p50 im Lauf -> Lauf verworfen

Aufruf: python3 auswertung.py <messordner> [--plan plan.json] [--ref <arm>] [--md bericht.md]
"""
import argparse, csv, json, os, re, statistics, sys
from collections import defaultdict

RE_PERF = re.compile(r'triPerfStats (.*)')
RE_KV = re.compile(r'(\S+?)=(\S+)')
RE_W7 = re.compile(r'W7 frame stats: (\d+) frames \| wall ms p50 ([\d.]+) p95 ([\d.]+) p99 ([\d.]+) \| GPU frame ms p50 ([\d.]+) p95 ([\d.]+) p99 ([\d.]+)')
RE_ACC = re.compile(r'Frame accounting: attributed=([\d.]+) of frame=([\d.]+)')
RE_PROV = re.compile(r'build provenance .* exe (\w+), wgpu_renderer\.dll (\w+)')
RE_RT = re.compile(r'render thread window: frames=\d+ busy=([\d.]+) ms')
RE_A4 = re.compile(r'UMBAU-A4 (direct|shadow) class: (.*)')


def med(v):
    v = [x for x in v if x is not None]
    return statistics.median(v) if v else None


def parse_log(path):
    r = dict(fps=None, worst=None, p95max=None, maxframe=None, wall50=None, wall95=None, wall99=None,
             gpu50=None, gpu95=None, gpuacc=None, rt_busy=None, err=0, exe=None, dll=None, windows=0,
             a4_direct=None, a4_shadow=None, started=False, killed=False)
    if not os.path.exists(path):
        return r
    perf, w7, acc, rt = [], [], [], []
    with open(path, encoding='utf-8', errors='replace') as f:
        for line in f:
            if 'Game starting' in line:
                perf, w7, acc, rt = [], [], [], []
                r['started'] = True
            m = RE_PERF.search(line)
            if m:
                d = dict(RE_KV.findall(m.group(1)))
                try:
                    fr = d['frame'].split('/')
                    perf.append((int(d['frames']), float(fr[0]), float(d['fps']), float(fr[1]), float(fr[2])))
                except (KeyError, ValueError, IndexError):
                    pass
                continue
            m = RE_W7.search(line)
            if m:
                w7.append(tuple(float(x) for x in m.groups()[1:]))
                continue
            m = RE_ACC.search(line)
            if m:
                acc.append(float(m.group(2)))
                continue
            m = RE_RT.search(line)
            if m:
                rt.append(float(m.group(1)))
                continue
            m = RE_PROV.search(line)
            if m:
                r['exe'], r['dll'] = m.group(1), m.group(2)
            m = RE_A4.search(line)
            if m:
                r['a4_' + m.group(1)] = m.group(2)[:200]
            if 'AUTO-TEST mission ended: player killed' in line:
                r['killed'] = True
            if '[ERR' in line:
                r['err'] += 1
    if perf:
        frames = sum(p[0] for p in perf)
        ms = sum(p[0] * p[1] for p in perf)
        r['fps'] = frames / (ms / 1000.0) if ms > 0 else None
        r['worst'] = min(p[2] for p in perf)
        r['p95max'] = max(p[3] for p in perf)
        r['maxframe'] = max(p[4] for p in perf)
        r['windows'] = len(perf)
    w7 = w7[2:] if len(w7) > 4 else w7   # Aufwaermen weglassen
    if w7:
        r['wall50'] = med([x[0] for x in w7]); r['wall95'] = med([x[1] for x in w7]); r['wall99'] = med([x[2] for x in w7])
        r['gpu50'] = med([x[3] for x in w7]); r['gpu95'] = med([x[4] for x in w7])
    r['gpuacc'] = med(acc[2:] if len(acc) > 4 else acc)
    r['rt_busy'] = med(rt)
    return r


def img_diff(a, b):
    try:
        from PIL import Image, ImageChops
    except ImportError:
        return None
    if not (os.path.exists(a) and os.path.exists(b)):
        return None
    A = Image.open(a).convert('RGB'); B = Image.open(b).convert('RGB')
    if A.size != B.size:
        return None
    h = ImageChops.difference(A, B).convert('L').histogram()
    return 100.0 * sum(h[9:]) / max(1, sum(h))


def fmt(v, nd=1):
    return '–' if v is None else f'{v:.{nd}f}'


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('dir'); ap.add_argument('--plan'); ap.add_argument('--ref'); ap.add_argument('--md')
    a = ap.parse_args()
    plan = json.load(open(a.plan, encoding='utf-8-sig')) if a.plan else None
    expect = (plan or {}).get('expectCommit')
    rows = list(csv.DictReader(open(os.path.join(a.dir, 'manifest.csv'), encoding='utf-8-sig')))
    runs = defaultdict(list)          # (szene, aufl, arm) -> [(lauf, metrics)]
    calib = []
    for row in rows:
        m = parse_log(os.path.join(a.dir, row['log']))
        m['exit'] = row['exit']; m['lauf'] = int(row['lauf'])
        m['disturbed'] = bool(m['gpu50'] and m['gpu95'] and m['gpu95'] > 1.5 * m['gpu50'])
        if row['log'].startswith('eich_'):
            calib.append((row['arm'], m)); continue
        runs[(row['szene'], row['aufloesung'], row['arm'])].append((m['lauf'], m))
    arms = [x['id'] for x in plan['arms']] if plan else sorted({k[2] for k in runs})
    ref = a.ref or arms[0]
    out = []
    P = out.append
    P(f"# Messlauf {os.path.basename(os.path.normpath(a.dir))}\n")
    if expect:
        bad = [r['log'] for r in rows if not r['log'].startswith('eich_')
               and (lambda m: m['exe'] and not m['exe'].startswith(expect[:7]))(parse_log(os.path.join(a.dir, r['log'])))]
        P(f"**T1 Build:** erwartet `{expect}` – {'bestanden' if not bad else 'FEHLER in ' + ', '.join(bad)}\n")
    if calib:
        P('**Eichlauf (Referenz-Build, Tageszustand):** ' + ', '.join(
            f"{arm}: {fmt(m['fps'])} fps, GPU p50 {fmt(m['gpu50'],2)} ms" for arm, m in calib) + '\n')
    gesamt_urteil = {}
    for (sc, res) in sorted({(k[0], k[1]) for k in runs}):
        P(f"\n## {sc} {res}\n")
        P('| Arm | Läufe (verwendet) | fps je Lauf | Median fps | Δ zu ' + ref + ' | GPU p50 ms | Bild p99 ms | GPU-Bild ms | RT busy ms | [ERR | Urteil |')
        P('|---|---|---|---|---|---|---|---|---|---|---|')
        refruns = [m for _, m in runs.get((sc, res, ref), []) if not m['disturbed'] and m['fps']]
        reffps = [m['fps'] for m in refruns]
        refmed = med(reffps)
        noise = max(2.0, 100.0 * (max(reffps) - min(reffps)) / refmed) if reffps and len(reffps) > 1 else 2.0
        refp99 = med([m['wall99'] for m in refruns]); referr = med([m['err'] for m in refruns]) or 0
        for arm in arms:
            lst = sorted(runs.get((sc, res, arm), []), key=lambda t: t[0])
            if not lst:
                continue
            ok = [m for _, m in lst if not m['disturbed'] and m['fps']]
            fpsl = ' / '.join(fmt(m['fps']) + ('*' if m['disturbed'] else '') + ('†' if m['killed'] else '') for _, m in lst)
            mf = med([m['fps'] for m in ok])
            delta = None if (mf is None or not refmed) else 100.0 * (mf - refmed) / refmed
            p99 = med([m['wall99'] for m in ok]); err = med([m['err'] for m in ok])
            verdict = 'Referenz' if arm == ref else '–'
            if arm != ref and delta is not None:
                parts = []
                parts.append(('besser' if delta > 0 else 'schlechter') if abs(delta) > noise else 'Rauschen')
                if len(ok) >= 2 and len(refruns) >= 2 and refp99 and p99 and p99 > max(1.10 * refp99, refp99 + 2.0):
                    parts.append('T7 p99!')
                if err is not None and err > referr:
                    parts.append('T2 [ERR+')
                verdict = ', '.join(parts)
                gesamt_urteil.setdefault(arm, []).append((sc, res, delta, noise, verdict))
            P(f"| {arm} | {len(lst)} ({len(ok)}) | {fpsl} | {fmt(mf)} | {'' if arm == ref else fmt(delta, 1) + ' %'} | "
              f"{fmt(med([m['gpu50'] for m in ok]), 2)} | {fmt(p99, 1)} | {fmt(med([m['gpuacc'] for m in ok]), 2)} | "
              f"{fmt(med([m['rt_busy'] for m in ok]), 2)} | {fmt(err, 0)} | {verdict} |")
        P(f"\nRauschgrenze {noise:.1f} % (Streuung {ref}, mind. 2 %). `*` = Lauf gestört (T8), nicht verwendet. `†` = Spieler gestorben, Mission vorzeitig beendet (weniger Messfenster).")
        # A4-Zaehlung, falls vorhanden
        for arm in arms:
            for _, m in runs.get((sc, res, arm), [])[:1]:
                if m['a4_direct'] or m['a4_shadow']:
                    P(f"- A4 {arm}: {m['a4_direct'] or ''} | {m['a4_shadow'] or ''}")
        # Bilder
        shots = os.path.join(a.dir, 'shots')
        if os.path.isdir(shots):
            def sd(arm, lauf):
                return os.path.join(shots, f"{sc}_{res}_{arm}_r{lauf}")
            refdir1 = sd(ref, 1)
            if os.path.isdir(refdir1):
                names = sorted(os.listdir(refdir1))
                n1 = [img_diff(os.path.join(refdir1, n), os.path.join(sd(ref, 2), n)) for n in names]
                P(f"\n**Bilder** (Anteil Pixel > 8/255, je Ansicht {', '.join(names)}):")
                P(f"- Rauschgrenze {ref} r1 gegen r2: " + ' / '.join(fmt(x, 2) for x in n1))
                for arm in arms:
                    if arm == ref:
                        continue
                    d = [img_diff(os.path.join(refdir1, n), os.path.join(sd(arm, 1), n)) for n in names]
                    flag = any(x is not None and y is not None and x > y + 0.5 for x, y in zip(d, n1))
                    P(f"- {arm} r1 gegen {ref} r1: " + ' / '.join(fmt(x, 2) for x in d) + (' **→ über Rauschgrenze, ansehen**' if flag else ' → im Rauschen'))
    if gesamt_urteil:
        P('\n## Zusammenfassung je Arm\n')
        for arm, lst in gesamt_urteil.items():
            best = max(d for _, _, d, _, _ in lst); worst = min(d for _, _, d, _, _ in lst)
            sig_better = any(v.startswith('besser') for *_, v in lst)
            sig_worse = any(v.startswith('schlechter') or 'T7' in v or 'T2' in v for *_, v in lst)
            regel = 'Standard-an-Kandidat (bitgleich vorausgesetzt)' if sig_better and not sig_worse and worst > -1.0 else (
                'verwerfen / aus lassen' if sig_worse else 'kein messbarer Effekt')
            P(f"- **{arm}**: Δ {worst:+.1f} … {best:+.1f} % → {regel}")
    text = '\n'.join(out) + '\n'
    if a.md:
        open(a.md, 'w', encoding='utf-8').write(text)
    sys.stdout.write(text)


if __name__ == '__main__':
    main()
