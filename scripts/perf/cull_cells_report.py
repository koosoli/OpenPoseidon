"""CULL-CELLS report: per-pose on/off GPU regions and the visible-set identity from Run-CullCells.ps1 runs.

    python scripts/perf/cull_cells_report.py <out>            # tables (markdown) from <out>/ab and <out>/ba
    python scripts/perf/cull_cells_report.py <out> --sheet <jpg>   # A/B sheet from <out>/look (or the first run present)

Shots per pose are X, Y, X (Run-CullCells.ps1). Timing deltas use the settled pair (shots 1 and 2); the identity
compares every visible-set counter of shot 1 against shot 2 (the switch flipped between them) and, as the
control, shot 0 against shot 2 (same state).
"""
import json
import os
import sys

REGIONS = [
    ('frame', 'GPU frame total'),
    ('cull_main', 'Objects: cull (main)'),
    ('cull_shadow', 'Objects: cull (shadow cascades)'),
    ('hiz', 'Objects: Hi-Z + occlusion cull'),
    ('sky_cull', 'Interior sky: cull'),
]
COUNTS = ['main_instances', 'main_records', 'main_draws', 'main_tris', 'color_instances', 'color_records',
          'color_draws', 'color_tris']


def shots(run_dir):
    with open(os.path.join(run_dir, 'arm.txt'), encoding='utf-8-sig') as f:
        for line in f:
            if line.startswith('shots '):
                return line.split()[1:]
    return []


def load(run_dir, k):
    p = os.path.join(run_dir, f'metrics_{k}.json')
    if not os.path.exists(p):
        return None
    with open(p, encoding='utf-8') as f:
        return json.load(f)


def regions(m):
    out = {}
    by = {g['name']: g['milliseconds'] for g in m['gpu_timings_ms']}
    for key, name in REGIONS:
        out[key] = by.get(name, -1.0)
    out['cull_sum'] = sum(max(out[k], 0.0) for k in ('cull_main', 'cull_shadow', 'hiz', 'sky_cull'))
    return out


def counts(m):
    o = m['objects']
    c = {k: o.get(k) for k in COUNTS}
    for s in o.get('shadow_cascades', []):
        for k in ('instances', 'draws', 'tris'):
            c[f"sh{s['cascade']}_{k}"] = s[k]
    c['lod_hist'] = tuple(o.get('main_lod_histogram', []))
    c['registered'] = o.get('registered_instances')
    return c


def poses(run_dir):
    names = shots(run_dir)
    out = {}
    for k, n in enumerate(names):
        pose, s, state = n.rsplit('_', 2)
        out.setdefault(pose, {})[int(s)] = (k, state, n)
    return out


def report(root):
    runs = [r for r in ('ab', 'ba') if os.path.exists(os.path.join(root, r, 'arm.txt'))]
    rows = {}
    ident = []
    for r in runs:
        d = os.path.join(root, r)
        void = [v for v in ('COMPILERS', 'CONTENDED', 'TIMEOUT') if os.path.exists(os.path.join(d, v))]
        if void:
            print(f'NOTE run {r}: {",".join(void)}')
        for pose, sh in poses(d).items():
            ms = {s: load(d, k) for s, (k, _, _) in sh.items()}
            if any(ms.get(s) is None for s in (0, 1, 2)):
                print(f'NOTE {r} {pose}: missing metrics')
                continue
            st = {s: sh[s][1] for s in sh}
            on = 1 if st[1] == '1' else 2
            off = 2 if on == 1 else 1
            ro, rf = regions(ms[on]), regions(ms[off])
            rows.setdefault(pose, []).append((r, rf, ro))
            c0, c1, c2 = counts(ms[0]), counts(ms[1]), counts(ms[2])
            diff_t = [k for k in c1 if c1[k] != c2.get(k)]
            diff_c = [k for k in c0 if c0[k] != c2.get(k)]
            ident.append((r, pose, c1, c2, diff_t, diff_c))
    print('\n## GPU ms, settled pair (off / on / delta), mean over reps ' + '+'.join(runs) + '\n')
    print('| pose | frame off | frame on | d frame | cull off (main+shadow+HiZ+sky) | cull on | d cull | shadow cull off/on | main cull off/on | HiZ off/on | per-rep d frame |')
    print('|---|---|---|---|---|---|---|---|---|---|---|')
    for pose, lst in rows.items():
        n = len(lst)
        mean = lambda f: sum(f(x) for x in lst) / n
        fo, fn = mean(lambda x: x[1]['frame']), mean(lambda x: x[2]['frame'])
        co, cn = mean(lambda x: x[1]['cull_sum']), mean(lambda x: x[2]['cull_sum'])
        so, sn = mean(lambda x: x[1]['cull_shadow']), mean(lambda x: x[2]['cull_shadow'])
        mo, mn = mean(lambda x: x[1]['cull_main']), mean(lambda x: x[2]['cull_main'])
        ho, hn = mean(lambda x: x[1]['hiz']), mean(lambda x: x[2]['hiz'])
        per = ', '.join(f"{x[0]} {x[2]['frame'] - x[1]['frame']:+.2f}" for x in lst)
        print(f'| {pose} | {fo:.2f} | {fn:.2f} | {fn - fo:+.2f} | {co:.2f} | {cn:.2f} | {cn - co:+.2f} | '
              f'{so:.2f} / {sn:.2f} | {mo:.2f} / {mn:.2f} | {ho:.2f} / {hn:.2f} | {per} |')
    print('\n## Visible-set identity (shot 1 vs shot 2 = switch flipped; shot 0 vs 2 = same state)\n')
    print('| rep | pose | main inst / records / tris | colour inst / tris | shadow tris (c0..c3) | flipped pair differs in | control pair differs in |')
    print('|---|---|---|---|---|---|---|')
    for r, pose, c1, c2, dt, dc in ident:
        sh = '/'.join(f"{(c2.get(f'sh{i}_tris') or 0) / 1e6:.2f}M" for i in range(4))
        print(f"| {r} | {pose} | {c2['main_instances']} / {c2['main_records']} / {c2['main_tris']} | "
              f"{c2['color_instances']} / {c2['color_tris']} | {sh} | {', '.join(dt) or 'nothing'} | {', '.join(dc) or 'nothing'} |")


def sheet(root, out):
    from PIL import Image, ImageDraw
    import numpy as np
    run = next(r for r in ('look', 'ab', 'ba') if os.path.exists(os.path.join(root, r, 'arm.txt')))
    d = os.path.join(root, run)
    W, H = 427, 240
    ps = poses(d)
    sheet_img = Image.new('RGB', (W * 5, (H + 22) * len(ps) + 30), (16, 16, 16))
    dr = ImageDraw.Draw(sheet_img)
    dr.text((6, 8), f'CULL-CELLS A/B ({run} run): off | on | |off-on| x8 | |X-X| same-state control x8 | max-diff box', fill=(230, 230, 230))
    y = 30
    for pose, sh in ps.items():
        imgs = {}
        for s, (k, state, n) in sh.items():
            p = os.path.join(d, n + '.png')
            if os.path.exists(p):
                imgs[s] = (state, np.asarray(Image.open(p).convert('RGB')).astype(np.int16))
        if len(imgs) < 3:
            y += H + 22
            continue
        on = 1 if imgs[1][0] == '1' else 2
        off = 2 if on == 1 else 1
        a, b = imgs[off][1], imgs[on][1]
        test = np.abs(a - b)
        ctrl = np.abs(imgs[0][1] - imgs[2][1])
        tm, cm = test.mean(), ctrl.mean()
        tp8, cp8 = (test.max(axis=2) > 8).mean() * 100, (ctrl.max(axis=2) > 8).mean() * 100
        g = test.max(axis=2)
        bs = 48
        hh, ww = g.shape[0] // bs, g.shape[1] // bs
        blocks = g[:hh * bs, :ww * bs].reshape(hh, bs, ww, bs).mean(axis=(1, 3))
        by, bx = np.unravel_index(np.argmax(blocks), blocks.shape)
        tiles = [a, b, np.clip(test * 8, 0, 255), np.clip(ctrl * 8, 0, 255)]
        for i, t in enumerate(tiles):
            im = Image.fromarray(t.astype(np.uint8)).resize((W, H))
            sheet_img.paste(im, (i * W, y + 20))
        crop = Image.fromarray(np.concatenate([a[by * bs:(by + 1) * bs, bx * bs:(bx + 1) * bs],
                                               b[by * bs:(by + 1) * bs, bx * bs:(bx + 1) * bs]], axis=1).astype(np.uint8))
        sheet_img.paste(crop.resize((W, W // 2), Image.NEAREST), (4 * W, y + 20))
        sx, sy = W / a.shape[1], H / a.shape[0]
        for i in range(2):
            dr.rectangle([i * W + bx * bs * sx, y + 20 + by * bs * sy, i * W + (bx + 1) * bs * sx, y + 20 + (by + 1) * bs * sy], outline=(255, 40, 40))
        m0 = load(d, sh[off][0]); m1 = load(d, sh[on][0])
        fo = regions(m0)['frame'] if m0 else -1
        fn = regions(m1)['frame'] if m1 else -1
        same = ''
        if m0 and m1:
            c0, c1 = counts(m0), counts(m1)
            same = 'counts identical' if c0 == c1 else 'counts differ: ' + ','.join(k for k in c0 if c0[k] != c1.get(k))
        dr.text((6, y + 4), f'{pose}: off {fo:.2f} ms / on {fn:.2f} ms GPU | test mean {tm / 255 * 100:.2f}% px>8 {tp8:.2f}% | '
                f'control mean {cm / 255 * 100:.2f}% px>8 {cp8:.2f}% | {same}', fill=(230, 230, 230))
        y += H + 22
    os.makedirs(os.path.dirname(out), exist_ok=True)
    sheet_img.save(out, quality=90)
    print('sheet', out)


if __name__ == '__main__':
    root = sys.argv[1]
    if '--sheet' in sys.argv:
        sheet(root, sys.argv[sys.argv.index('--sheet') + 1])
    else:
        report(root)
