"""GRASS-POM report: per-shot GPU regions from Run-GrassPom.ps1 runs.

    python scripts/perf/grass_pom_report.py <run_dir> [<run_dir> ...]

Prints, per pose, every shot's state with GPU frame and the grass regions. For the step-0 ring census
(states 0,2,0,1,4,0,7 of WGR_GRASS_RING_SKIP) it also prints each ring's price: the mean of the state-0
shots minus the shot with that ring skipped.
"""
import json
import os
import sys

REG = [
    ('frame', 'GPU frame total'),
    ('gcol', 'Grass colour'),
    ('gpre', 'Grass prepass'),
    ('gsh', 'Grass shadow'),
    ('cr', 'Whitewater'),
    ('pnear', 'Place near (compute)'),
    ('pmid', 'Place mid (compute)'),
    ('pfar', 'Place far (compute)'),
    ('tcol', 'Terrain: main colour'),
    ('tpre', 'Terrain: depth+normal prepass'),
]


def shots(run_dir):
    with open(os.path.join(run_dir, 'arm.txt'), encoding='utf-8-sig') as f:
        for line in f:
            if line.startswith('shots '):
                return line.split()[1:]
    return []


def regions(run_dir, k):
    p = os.path.join(run_dir, f'metrics_{k}.json')
    if not os.path.exists(p):
        return None
    with open(p, encoding='utf-8') as f:
        m = json.load(f)
    by = {g['name']: g['milliseconds'] for g in m['gpu_timings_ms']}
    r = {key: by.get(name, -1.0) for key, name in REG}
    r['grass'] = sum(max(r[k], 0.0) for k in ('gcol', 'gpre', 'gsh', 'cr', 'pnear', 'pmid', 'pfar'))
    return r


def main(dirs):
    for d in dirs:
        void = [v for v in ('COMPILERS', 'CONTENDED', 'TIMEOUT') if os.path.exists(os.path.join(d, v))]
        print(f'## {d}' + (f'  NOTE {",".join(void)}' if void else ''))
        by_pose = {}
        for k, n in enumerate(shots(d)):
            pose, s, state = n.rsplit('_', 2)
            r = regions(d, k)
            if r:
                by_pose.setdefault(pose, []).append((int(s), state, r))
        cols = ['frame', 'grass', 'gcol', 'gpre', 'cr', 'pmid', 'gsh', 'tcol']
        for pose, rows in by_pose.items():
            print(f'### {pose}')
            print('| shot | state | ' + ' | '.join(cols) + ' |')
            print('|---|---|' + '---|' * len(cols))
            for s, st, r in rows:
                print(f'| {s} | {st} | ' + ' | '.join(f'{r[c]:.2f}' for c in cols) + ' |')
            base = [r for _, st, r in rows if st == '0']
            if base:
                mean = {c: sum(r[c] for r in base) / len(base) for c in cols}
                for _, st, r in rows:
                    if st != '0':
                        print(f'  skip {st}: ' + ', '.join(f'{c} {mean[c] - r[c]:+.2f}' for c in ('frame', 'grass', 'gcol', 'gpre', 'cr', 'tcol')))


if __name__ == '__main__':
    main(sys.argv[1:])
