import json, sys

for p in sys.argv[1:]:
    d = json.load(open(p, encoding='utf-8'))
    r = {}
    for t in d['gpu_timings_ms']:
        if t['milliseconds'] > 0:
            r[t['name']] = t['milliseconds']
    top = sorted(r.items(), key=lambda kv: -kv[1])[:16]
    print(p.replace('\\', '/').split('/')[-2], ' | '.join(f"{k} {v:.2f}" for k, v in top))
    for k, v in d.items():
        if k in ('gpu_timings_ms', 'build'):
            continue
        if isinstance(v, dict):
            print('  ', k, {kk: vv for kk, vv in v.items() if not isinstance(vv, (list, dict))})
        elif not isinstance(v, list):
            print('  ', k, v)
