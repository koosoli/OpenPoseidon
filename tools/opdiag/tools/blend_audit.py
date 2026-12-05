"""blend_audit.py (Claude, 24 Nov 2026; debug idea 16): for every blended edge of the game's CfgMoves* graphs, the
worst per-bone rotation between the two moves' poses where the blend starts - ranked, WARN over 60 deg, ERROR over
120 deg - because the engine blends bone matrices linearly and a limb shrinks to cos(angle/2) of its size mid-blend
(the candy-wrapper). Offline, read-only.

    python blend_audit.py [--cls CfgMovesMC ...] [--cut] [--top N] [--min DEG] [--csv <file>] [--strict]
                          [--end] [--game <folder>]

  --cls     only these classes (default every CfgMoves* class; an edge whose two states and two files are the same in
            several classes is listed once, "+N classes")
  --cut     also the cut edges (connectTo/From, transitionsSimple): A's last pose vs B's first. Not a blend - the
            number is the size of the snap - so these are listed apart and never ERROR
  --end     compare only A's end (its last key) with B's start, not every phase of A
  --top     rows printed per table (default 40);  --min  hide rows under this many degrees (default 0)
  --csv     every row to a CSV file;  --strict  exit 1 when there is an ERROR (stock data has some, so off by default)

What is compared (engine: SoldierOldMove.cpp, the MEdgeInterpol case): a blended edge can be taken at any phase t of
move A. B then starts at the same phase t (B keeps A's time) unless B has interpolationRestart=1 (B starts at 0); a
held pose (speed > 1e5) always sits at phase 0. While the blend runs the bones are (1-x)*A + x*B, matrix by matrix.
So for t over A's keys (at most 64 samples, every key of a short move) the angle between A(t) and B(t or 0) is
measured for every bone both RTMs key, and the worst (bone, t) is reported. A cut edge from a state with blendOut=1
(our Amnesia gait) is a blend too: A at its end against B at 0. Bones only one of the two keys blend against the
identity (the bind pose) - they are counted in the CSV "solo_bones" column, not measured. A bone with det < 0.2 in
either pose is taken as hidden on purpose (BIS shrinks the gun away in some moves) and not measured.

Columns: angle = the worst bone's angle; size = cos(angle/2), that limb's size half-way through the blend; bad = the
share of A's phases at which some bone is over 60 deg (100% = whenever the edge is taken); end = the worst angle at
A's last sampled phase; phase A>B = where the worst angle is. Rows are ranked by angle, then by "bad".
RTMs are sampled as the engine does (AnimationRT::Find: linear between keys; a looped move drops its last key at
time > 0.999 and wraps from the last kept key to the first).
"""
import argparse
import collections
import csv
import os
import sys

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import moves_data as md  # noqa: E402

WARN, ERR = 60.0, 120.0
MAX_SAMPLES = 64
HIDDEN = 0.2          # det below this = a bone shrunk away on purpose (not measured)


class Sampler:
    """an RTM as the engine plays it: keys (looped: the last >0.999 key dropped)"""

    def __init__(self, rtm, looped):
        self.rtm = rtm
        t, m = rtm.times, rtm.mats
        if looped and len(t) > 1 and t[-1] > 0.999:
            t, m = t[:-1], m[:-1]
        self.t, self.m, self.looped = t, m, looped
        self.low = [b.lower() for b in rtm.bones]

    def at(self, ts):
        """(len(ts), nb, 12) matrices at phases ts"""
        t, m = self.t, self.m
        if len(t) == 1:
            return np.repeat(m[:1], len(ts), axis=0)
        out = np.empty((len(ts), m.shape[1], 12))
        for i, x in enumerate(ts):
            k = np.searchsorted(t, x, side='right') - 1
            if k < 0:
                out[i] = m[0]
            elif k >= len(t) - 1:
                if self.looped and x > t[-1]:
                    span = 1.0 - t[-1] + t[0]
                    f = (x - t[-1]) / span if span > 1e-6 else 0
                    out[i] = (1 - f) * m[-1] + f * m[0]
                else:
                    out[i] = m[-1]
            else:
                f = (x - t[k]) / (t[k + 1] - t[k]) if t[k + 1] > t[k] else 0
                out[i] = (1 - f) * m[k] + f * m[k + 1]
        return out


def rot3(m):
    return np.stack([m[..., 0:3], m[..., 3:6], m[..., 6:9]], axis=-1)


def compare(sa, sb, ta, tb):
    """worst angle over samples and common bones -> (angle, bone, ta, tb, n common, n solo, share of samples with a
    bone over WARN, angle at the last sample)"""
    common = [b for b in sa.low if b in sb.low]
    solo = len(set(sa.low) ^ set(sb.low))
    if not common:
        return None
    ia = [sa.low.index(b) for b in common]
    ib = [sb.low.index(b) for b in common]
    A = rot3(sa.at(ta)[:, ia])
    B = rot3(sb.at(tb)[:, ib])
    ang = md.rot_angle(A, B)                      # (samples, bones)
    # a bone scaled to (almost) nothing in either pose is hidden (BIS hides the gun that way): its "rotation" is noise
    hidden = (np.linalg.det(A) < HIDDEN) | (np.linalg.det(B) < HIDDEN)
    ang = np.where(hidden, 0.0, ang)
    k, j = np.unravel_index(np.argmax(ang), ang.shape)
    share = float((ang.max(axis=1) > WARN).mean())
    return float(ang[k, j]), common[j], float(ta[k]), float(tb[k]), len(common), solo, share, float(ang[-1].max())


def sample_times(s, end_only):
    if end_only:
        return np.array([1.0 if not s.looped else s.t[-1]])
    t = s.t
    if len(t) > MAX_SAMPLES:
        t = np.linspace(0, t[-1], MAX_SAMPLES)
    return np.asarray(t, dtype=float)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0], formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--cls', nargs='*')
    ap.add_argument('--cut', action='store_true')
    ap.add_argument('--end', action='store_true')
    ap.add_argument('--top', type=int, default=40)
    ap.add_argument('--min', type=float, default=0.0)
    ap.add_argument('--csv')
    ap.add_argument('--strict', action='store_true')
    ap.add_argument('--game', default=md.GAME)
    a = ap.parse_args()
    cfg = md.Config(a.game)
    files = md.GameFiles(a.game)
    roots = cfg.moves_classes()
    if a.cls:
        want = {c.lower() for c in a.cls}
        roots = [r for r in roots if r in want]
        if not roots:
            sys.exit('no such CfgMoves class: %s (have: %s)' % (' '.join(a.cls), ', '.join(cfg.moves_classes())))
    rtms, samplers, results = {}, {}, {}
    rows = {}                         # key -> row dict
    missing = collections.Counter()
    for root in roots:
        g = md.MoveGraph(cfg, root)

        def sampler(s):
            gp = md.anim_path(g.file(s))
            if not gp:
                return None
            looped = bool(md.num(g.field(s, 'looped', '1'), 1))
            key = (gp, looped)
            if key not in samplers:
                r, _, err = md.load_rtm(files, gp, rtms)
                samplers[key] = Sampler(r, looped) if r is not None else None
                if r is None:
                    missing[gp] += 1
            return samplers[key]

        for (sa_name, sb_name), (kind, cost, origin) in g.edges.items():
            blend_out = kind == 'cut' and md.num(g.field(sa_name, 'blendout', '0')) != 0
            if kind == 'cut' and not blend_out and not a.cut:
                continue
            fa, fb = g.file(sa_name), g.file(sb_name)
            restart = md.num(g.field(sb_name, 'interpolationrestart', '0')) != 0
            held_a, held_b = g.rate(sa_name) is None, g.rate(sb_name) is None
            mode = 'blend' if kind == 'blend' else ('blendOut' if blend_out else 'cut')
            key = (g.display[sa_name], g.display[sb_name], fa.lower(), fb.lower(), mode, restart, held_a, held_b)
            if key in rows:
                rows[key]['classes'].append(g.name)
                continue
            A, B = sampler(sa_name), sampler(sb_name)
            if A is None or B is None:
                continue
            if mode == 'blend':
                ta = np.array([0.0]) if held_a else sample_times(A, a.end)
                tb = np.zeros_like(ta) if (restart or held_a or held_b) else ta.copy()
            else:                                            # cut / blendOut: A at its end, B at 0
                ta = np.array([0.0 if held_a else 1.0])
                tb = np.zeros(1)
            ck = (id(A), id(B), tuple(np.round(ta, 4)), tuple(np.round(tb, 4)))
            if ck not in results:
                results[ck] = compare(A, B, ta, tb)
            res = results[ck]
            if res is None:
                continue
            ang, bone, t0, t1, ncommon, solo, share, at_end = res
            rows[key] = dict(cls=g.name, classes=[g.name], a=g.display[sa_name], b=g.display[sb_name], mode=mode,
                             cost=cost, origin=origin, angle=ang, bone=bone, ta=t0, tb=t1, size=np.cos(np.radians(ang) / 2),
                             common=ncommon, solo=solo, fa=fa, fb=fb, restart=restart, share=share, end=at_end)
    blends = sorted((r for r in rows.values() if r['mode'] != 'cut'),
                    key=lambda r: (-round(r['angle'] / 5), -r['share'], -r['angle']))
    cuts = sorted((r for r in rows.values() if r['mode'] == 'cut'), key=lambda r: -r['angle'])
    for r in blends:
        r['sev'] = 'ERROR' if r['angle'] > ERR else 'WARN' if r['angle'] > WARN else 'ok'
    for r in cuts:
        r['sev'] = 'snap' if r['angle'] > WARN else 'ok'

    def table(title, lst):
        lst = [r for r in lst if r['angle'] >= a.min]
        print('\n%s (%d rows%s)' % (title, len(lst), ', the top %d' % a.top if len(lst) > a.top else ''))
        print('  %-5s %6s %5s %4s %5s  %-10s %-11s  %-30s %-30s %s' % (
            'sev', 'angle', 'size', 'bad', 'end', 'bone', 'phase A>B', 'from', 'to', 'class'))
        for r in lst[:a.top]:
            extra = ' +%d' % (len(r['classes']) - 1) if len(r['classes']) > 1 else ''
            print('  %-5s %6.1f %5.2f %3.0f%% %5.0f  %-10s %4.2f>%-5.2f  %-30s %-30s %s%s%s' % (
                r['sev'], r['angle'], r['size'], 100 * r['share'], r['end'], r['bone'], r['ta'], r['tb'], r['a'][:30],
                r['b'][:30], r['cls'], extra, ' (blendOut)' if r['mode'] == 'blendOut' else ''))

    print('blend_audit: %d class(es), %d blended edge(s) measured (%d distinct moves), %d cut edge(s)%s' % (
        len(roots), len(blends), len(samplers), len(cuts), '' if a.cut else ' (not measured: --cut)'))
    if missing:
        print('  %d RTM file(s) not found - their edges skipped (move_graph.py lists them)' % len(missing))
    table('Blended edges, worst bone angle between the two poses (size = cos(angle/2), the limb mid-blend)', blends)
    if a.cut:
        table('Cut edges, A\'s end vs B\'s start (a snap, not a shrink)', cuts)
    sev = collections.Counter(r['sev'] for r in blends)
    by_bone = collections.Counter(r['bone'] for r in blends if r['sev'] != 'ok')
    print('\nblended: %d ERROR (> %.0f deg), %d WARN (> %.0f deg), %d ok' % (sev['ERROR'], ERR, sev['WARN'], WARN, sev['ok']))
    if by_bone:
        print('worst bones of the flagged edges: ' + ', '.join('%s %d' % kv for kv in by_bone.most_common(8)))
    per = collections.defaultdict(collections.Counter)
    for r in blends:
        per[r['cls']][r['sev']] += 1
        per[r['cls']]['always'] += r['sev'] != 'ok' and r['share'] >= 0.999
    if len(per) > 1:
        print('per class (an edge shared by several classes counts for the first):')
        for c, n in sorted(per.items(), key=lambda kv: -kv[1]['ERROR']):
            print('  %-28s %5d ERROR %5d WARN %5d ok   %5d flagged at every phase' % (
                c, n['ERROR'], n['WARN'], n['ok'], n['always']))
    if a.cut:
        print('cut: %d snaps > %.0f deg of %d' % (sum(1 for r in cuts if r['sev'] == 'snap'), WARN, len(cuts)))
    if a.csv:
        with open(a.csv, 'w', newline='', encoding='utf-8') as f:
            w = csv.writer(f)
            w.writerow(['severity', 'angle_deg', 'size_midway', 'share_phases_over_60', 'angle_at_a_end', 'bone', 'phase_a',
                        'phase_b', 'from', 'to', 'kind', 'cost', 'defined_by', 'file_a', 'file_b', 'b_restarts',
                        'common_bones', 'solo_bones', 'class', 'classes'])
            for r in blends + cuts:
                w.writerow([r['sev'], '%.2f' % r['angle'], '%.3f' % r['size'], '%.2f' % r['share'], '%.2f' % r['end'],
                            r['bone'], '%.3f' % r['ta'], '%.3f' % r['tb'],
                            r['a'], r['b'], r['mode'], '%g' % r['cost'], r['origin'], r['fa'], r['fb'], int(r['restart']),
                            r['common'], r['solo'], r['cls'], ' '.join(r['classes'])])
        print('csv -> ' + a.csv)
    sys.exit(1 if a.strict and sev['ERROR'] else 0)


if __name__ == '__main__':
    main()
