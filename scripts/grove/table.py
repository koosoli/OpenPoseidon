"""table.py OUTDIR: per arm and pose, GPU frame / alpha prepass+colour / cascades / main tris, medians over reps."""
import json, statistics, sys
from pathlib import Path

POSES = ['stand', 'inside', 'close', 'edge']
KEYS = {
    'gpu': ['GPU frame total'],
    'pre_a': ['Objects: prepass alpha-test'], 'pre_s': ['Objects: prepass solid'],
    'col_a': ['Objects: colour alpha-test'], 'col_s': ['Objects: colour solid'],
    'casc': ['Shadow cascade 0', 'Shadow cascade 1', 'Shadow cascade 2', 'Shadow cascade 3'],
    'cull': ['Objects: cull (main)', 'Objects: cull (colour)', 'Objects: cull (shadow cascades)'],
}
out = Path(sys.argv[1])
rows = {}
for run in sorted(out.iterdir()):
    if not run.is_dir():
        continue
    _h, arm, rep = run.name.split('_')
    flags = [f for f in ('COMPILERS', 'CONTENDED', 'TIMEOUT') if (run / f).exists()]
    for k, pose in enumerate(POSES):
        f = run / f'metrics_{k}.json'
        if not f.exists():
            continue
        d = json.load(open(f, encoding='utf-8'))
        r = {t['name']: t['milliseconds'] for t in d['gpu_timings_ms'] if t['milliseconds'] > 0}
        v = {key: sum(r.get(n, 0.0) for n in names) for key, names in KEYS.items()}
        o = d.get('objects', {})
        v['mtris'] = o.get('main_tris', 0) / 1e6
        v['ctris'] = o.get('color_tris', 0) / 1e6
        rows.setdefault((pose, arm), []).append((v, flags, rep))
for pose in POSES:
    for (p, arm), runs in sorted(rows.items()):
        if p != pose:
            continue
        med = {k: statistics.median(v[k] for v, _f, _r in runs) for k in runs[0][0]}
        fl = ','.join(sorted({x for _v, f, _r in runs for x in f}))
        print(f"{pose:6} {arm:6} n={len(runs)} gpu {med['gpu']:6.1f} [{' '.join('%.1f' % v['gpu'] for v, _f, _r in runs)}] "
              f"pre a/s {med['pre_a']:.1f}/{med['pre_s']:.1f} col a/s {med['col_a']:.1f}/{med['col_s']:.1f} "
              f"casc {med['casc']:.1f} cull {med['cull']:.2f} main {med['mtris']:.1f}M col {med['ctris']:.1f}M {fl}")
