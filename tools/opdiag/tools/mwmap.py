"""mwmap.py (Claude, CoF port chat): top-down replay map of a Malprave test run around one building.

Draws the building's walls (its Geometry LOD sliced at knee and chest height above the ground floor), then each
unit's trail with time labels, and the chase / death events from the mwDiag log on top.

  python mwmap.py --events events.jsonl --probe probe.txt --probe-units s1,s2,s3,c1 \
      --building Dum_mesto2.p3d --at 9704.71 1572.04 14.8969 --out map.png [--t0 30 --t1 46] [--span 30]

Positions come from "trail" events (mwDiag7, every 0.25 s per watched unit) when present, else from the probe
(getPos lists, one per probe line, in --probe-units order) and from ai / chase / stuck events.
Model space: x right, y up, z forward. World: x east, z north; dir in degrees clockwise from north.
"""
import argparse, json, math, re, sys, os
import numpy as np
import matplotlib
matplotlib.use("Agg")
import matplotlib.pyplot as plt

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from odol7 import read


def pick(lods, res, v):
    for l, r in zip(lods, res):
        if abs(r / v - 1) < 1e-3:
            return l


def components(geo):
    """convex components of a Geometry LOD as plane sets (outward normals)"""
    pos = geo['pos']
    comps = []
    for name, ((vsel, w), fsel) in geo['sels'].items():
        if not name.lower().startswith('component'):
            continue
        vs_set = set(int(v) for v in vsel)
        if len(vs_set) < 4:
            continue
        V = pos[np.array(sorted(vs_set), int)]
        c = V.mean(0)
        planes = []
        for ti, vs, spec in geo['faces']:
            if not set(vs) <= vs_set:
                continue
            a, b, cc = pos[vs[0]], pos[vs[1]], pos[vs[2]]
            n = np.cross(b - a, cc - a)
            ln = np.linalg.norm(n)
            if ln < 1e-9:
                continue
            n /= ln
            d = -n @ a
            if n @ c + d > 0:
                n, d = -n, -d
            planes.append(np.r_[n, d])
        if len(planes) >= 4:
            comps.append(dict(name=name, planes=np.array(planes), lo=V.min(0), hi=V.max(0)))
    return comps


def solid_mask(comps, pts):
    hit = np.zeros(len(pts), bool)
    for c in comps:
        m = np.all((pts >= c['lo'] - 1e-3) & (pts <= c['hi'] + 1e-3), 1) & ~hit
        if not m.any():
            continue
        q = pts[m]
        dist = q @ c['planes'][:, :3].T + c['planes'][:, 3]
        hit[np.where(m)[0][np.all(dist <= 1e-3, 1)]] = True
    return hit


def to_world(mx, mz, cx, cz, d):
    c, s = math.cos(d), math.sin(d)
    return cx + mx * c + mz * s, cz - mx * s + mz * c


def to_local(wx, wz, cx, cz, d):
    c, s = math.cos(d), math.sin(d)
    dx, dz = wx - cx, wz - cz
    return dx * c - dz * s, dx * s + dz * c


def parse_probe(path, units):
    """probe.txt lines: '<t> "\"[ [x,y,z], [x,y,z], ... ]\""' -> {unit: [(t,x,z)]}"""
    out = {u: [] for u in units}
    for line in open(path, encoding='utf-8', errors='replace'):
        m = re.match(r'\s*([0-9.]+)\s+(.*)$', line)
        if not m:
            continue
        t = float(m.group(1))
        body = m.group(2).replace('\\"', '"').strip().strip('"')
        vecs = re.findall(r'\[\s*(-?[0-9.e+-]+)\s*,\s*(-?[0-9.e+-]+)\s*,\s*(-?[0-9.e+-]+)\s*\]', body)
        for u, v in zip(units, vecs):
            x, z = float(v[0]), float(v[1])
            if x == 0 and z == 0:
                continue  # deleted / dead unit
            out[u].append((t, x, z))
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--events', required=True)
    ap.add_argument('--probe')
    ap.add_argument('--probe-units', default='')
    ap.add_argument('--building', required=True)
    ap.add_argument('--at', nargs=3, type=float, required=True, metavar=('X', 'Z', 'DIR'))
    ap.add_argument('--out', required=True)
    ap.add_argument('--t0', type=float, default=0)
    ap.add_argument('--t1', type=float, default=1e9)
    ap.add_argument('--span', type=float, default=26, help='metres shown around the building centre')
    ap.add_argument('--title', default='')
    a = ap.parse_args()
    cx, cz, ddeg = a.at
    d = math.radians(ddeg)

    lods, res, _ = read(a.building)
    geo = pick(lods, res, 1e13)
    rd = pick(lods, res, 3e15)
    pa = pick(lods, res, 4e15)
    comps = components(geo)
    floor = float(rd['pos'][:, 1].min()) if rd is not None and len(rd['pos']) else float(geo['pos'][:, 1].min())

    # wall slices on a 0.08 m grid in model space
    lo, hi = geo['pos'].min(0), geo['pos'].max(0)
    xs = np.arange(lo[0] - 0.5, hi[0] + 0.5, 0.08)
    zs = np.arange(lo[2] - 0.5, hi[2] + 0.5, 0.08)
    GX, GZ = np.meshgrid(xs, zs)
    slices = {}
    for label, h in (('knee', 0.45), ('chest', 1.3)):
        pts = np.c_[GX.ravel(), np.full(GX.size, floor + h), GZ.ravel()]
        slices[label] = solid_mask(comps, pts).reshape(GX.shape)

    fig, ax = plt.subplots(figsize=(11, 11), dpi=110)
    # chest-only solid (open at knee = none) and knee solid (wall) in two greys; openings at chest height
    # (windows) show as knee-grey only
    for label, col, alpha in (('knee', '#9a9a9a', 1.0), ('chest', '#404040', 1.0)):
        m = slices[label]
        wx, wz = to_world(GX, GZ, cx, cz, d)
        ax.scatter(wx[m], wz[m], s=1.2, c=col, marker='s', linewidths=0, alpha=alpha, zorder=1)
    # house doors / exits from the Paths LOD
    if pa is not None and len(pa['pos']):
        names = {}
        for nm, ((vs, w), f) in pa['sels'].items():
            for v in vs:
                names[int(v)] = nm
        for i, p in enumerate(pa['pos']):
            if names.get(i, '').lower().startswith('in'):
                ex, ez = to_world(p[0], p[2], cx, cz, d)
                ax.plot(ex, ez, marker='*', color='red', ms=14, zorder=5)
                ax.annotate('door', (ex, ez), textcoords='offset points', xytext=(6, 6), color='red', fontsize=9)

    # trails
    trails = {}
    evs = []
    for line in open(a.events, encoding='utf-8', errors='replace'):
        try:
            e = json.loads(line)
        except Exception:
            continue
        evs.append(e)
    have_trail = any(e.get('ev') == 'trail' for e in evs)
    for e in evs:
        t = e.get('t', 0)
        if t < a.t0 or t > a.t1:
            continue
        u = e.get('unit') if isinstance(e.get('unit'), dict) else None
        if not u or not u.get('pos'):
            continue
        if have_trail and e['ev'] != 'trail':
            continue
        if not have_trail and e['ev'] not in ('ai', 'chase', 'stuck', 'move', 'death', 'corpse'):
            continue
        trails.setdefault(u['name'], []).append((t, u['pos'][0], u['pos'][1]))
    if a.probe and a.probe_units and not have_trail:
        for u, pts in parse_probe(a.probe, a.probe_units.split(',')).items():
            trails.setdefault(u, []).extend(p for p in pts if a.t0 <= p[0] <= a.t1)
    colors = plt.rcParams['axes.prop_cycle'].by_key()['color']
    for k, (u, pts) in enumerate(sorted(trails.items())):
        pts = sorted(set(pts))
        if not pts:
            continue
        col = colors[k % len(colors)]
        P = np.array(pts)
        ax.plot(P[:, 1], P[:, 2], '-', color=col, lw=1.6, alpha=0.85, zorder=3, label=u)
        ax.plot(P[:, 1], P[:, 2], '.', color=col, ms=4, zorder=3)
        last = -99
        for t, x, z in pts:
            if t - last >= 2.0:
                ax.annotate('%.0f' % t, (x, z), textcoords='offset points', xytext=(3, 3), fontsize=7, color=col)
                last = t
    # chase / death markers
    mk = {'target': ('o', 'blue'), 'direct': ('^', 'green'), 'path': ('v', 'orange'),
          'path_blocked': ('X', 'red'), 'swing': ('P', 'purple'), 'stop_no_target': ('s', 'black'),
          'stop_blocked': ('s', 'black')}
    seen = set()
    for e in evs:
        t = e.get('t', 0)
        if t < a.t0 or t > a.t1:
            continue
        if e.get('ev') == 'chase' and isinstance(e.get('unit'), dict) and e['unit'].get('pos'):
            w = e.get('what', '')
            m_, c_ = mk.get(w, ('.', 'gray'))
            ax.plot(e['unit']['pos'][0], e['unit']['pos'][1], marker=m_, color=c_, ms=9, mfc='none', mew=1.8,
                    zorder=6, label=('chase: ' + w) if w not in seen else None)
            seen.add(w)
        if e.get('ev') == 'death' and isinstance(e.get('unit'), dict):
            p = e['unit']['pos']
            ax.plot(p[0], p[1], marker='x', color='black', ms=12, mew=2.5, zorder=7)
            ax.annotate('%s dies %.1f' % (e['unit']['name'], t), (p[0], p[1]), textcoords='offset points',
                        xytext=(6, -12), fontsize=8)
    ax.set_xlim(cx - a.span, cx + a.span)
    ax.set_ylim(cz - a.span, cz + a.span)
    ax.set_aspect('equal')
    ax.grid(True, lw=0.3, alpha=0.5)
    ax.set_xlabel('world x (m, east)')
    ax.set_ylabel('world z (m, north)')
    ax.set_title((a.title + '\n' if a.title else '') + '%s: light grey = wall at knee height (0.45 m), dark = also at '
                 'chest (1.3 m); knee-only = window sill; red star = door\ntrail labels = mission seconds' %
                 os.path.basename(a.building), fontsize=9)
    ax.legend(loc='upper right', fontsize=8)
    fig.tight_layout()
    fig.savefig(a.out)
    print('wrote', a.out, {u: len(p) for u, p in trails.items()})


if __name__ == '__main__':
    main()
