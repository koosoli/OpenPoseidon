import json, os, re, sys, glob
root = sys.argv[1] if len(sys.argv) > 1 else os.environ['TEMP'] + '/ml/runs'
REG = {'GPU frame total': 'gpu', 'Objects: prepass solid': 'pre_s', 'Objects: prepass alpha-test': 'pre_a',
       'Objects: colour solid': 'col_s', 'Objects: colour alpha-test': 'col_a', 'Objects: cull (main)': 'cull',
       'Objects: Hi-Z + occlusion cull': 'hiz', 'Objects: cull (shadow cascades)': 'cull_sh'}
rows = []
for d in sorted(glob.glob(root + '/*/')):
    tag = os.path.basename(d.rstrip('/\\'))
    try:
        m = json.load(open(d + 'metrics.json'))
    except Exception as e:
        print(tag, 'NO METRICS', e); continue
    r = {'tag': tag, 'ver': m['build']['version'], 'res': f"{m['build'].get('render_width')}x{m['build'].get('render_height')}",
         'up': m['build'].get('upscaler')}
    sh = 0.0
    for g in m['gpu_timings_ms']:
        if g['name'] in REG: r[REG[g['name']]] = g['milliseconds']
        if g['name'].startswith('Shadow cascade') and g['milliseconds'] > 0: sh += g['milliseconds']
    r['shadow'] = sh
    o = m['objects']
    r['main_tris'] = o['main_tris'] / 1e6; r['col_tris'] = o['color_tris'] / 1e6
    r['sh_tris'] = sum(c['tris'] for c in o['shadow_cascades']) / 1e6
    r['draws'] = o['color_draws']; r['lod'] = o.get('main_lod_histogram')
    c = m['cpu_frame_phases_ms']; r['cpu'] = c['frame_avg']; r['p95'] = c['frame_p95']; r['swap'] = c['phases']['swap']['avg']
    err = open(d + 'err.txt', errors='ignore').read()
    a = re.findall(r'allocator total (\d+) MB reserved (\d+) MB', err)
    b = re.findall(r'VRAM report: buffers (\d+) MB, textures (\d+) MB', err)
    r['vram'] = int(a[-1][0]) if a else None; r['vbuf'] = int(b[-1][0]) if b else None
    log = open(d + 'game.log', errors='ignore').read()
    g = re.findall(r'geometry pool split: vertex live (\d+) / prefix \d+ / capacity (\d+) MB, index live (\d+)', log)
    r['geo_live'] = (int(g[-1][0]) + int(g[-1][2])) if g else None
    rows.append(r)
cols = ['tag', 'res', 'up', 'gpu', 'pre_s', 'col_s', 'pre_a', 'col_a', 'shadow', 'cull', 'hiz', 'main_tris', 'col_tris', 'sh_tris',
        'draws', 'cpu', 'p95', 'swap', 'vram', 'vbuf', 'geo_live']
print(' | '.join(cols))
for r in rows:
    print(' | '.join(f"{r.get(k):.2f}" if isinstance(r.get(k), float) else str(r.get(k)) for k in cols))
print()
for r in rows:
    print(r['tag'], r['ver'], 'lod', r['lod'])
json.dump(rows, open(root + '/summary.json', 'w'), indent=1)
