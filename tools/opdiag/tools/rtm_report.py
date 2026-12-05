"""rtm_report.py (Claude, 24 Nov 2026; debug idea 14): lint RTM animations - header, bones, phase times, loop
closure, matrix scale/shear (candy-wrapper risk), big jumps between keys, step vs the CfgMoves speed (ground speed),
and bones missing against the soldier skeleton or a model. Offline, read-only.

    python rtm_report.py [what ...] [--ref <rtm>] [--skeleton <p3d>] [--game <folder>] [--no-config]
                         [--all] [--verbose] [--quiet]

  what      an .rtm file, a folder (every .rtm under it), a .pbo (every .rtm in it), a file inside a pbo as
            <pbo>::<name> (e.g. M:\\Claude\\Open-Malprave\\DTA\\Anim.pbo::bezstanistat.rtm), or a game path the
            config would use (anim\\bezstanistat.rtm, o\\anim\\zenskachuze0.rtm). Default: the game's DTA\\Anim.pbo.
  --ref     the reference skeleton (bones a soldier move should key): default anim\\bezstanistat.rtm, the stock
            Stand pose (25 bones). Bones it has and the RTM lacks stay in the bind pose ("frozen").
  --skeleton  a soldier model (.p3d, ODOL 7: odol7.py; loose or <pbo>::<name> or a game path like
            data3d\\vojakw2.p3d): RTM bones the model has no selection for (they move nothing) and model bones of
            the reference the RTM lacks.
  --no-config   do not read the CfgMoves classes (no loop / speed checks; faster)
  --all     list every file, not only those with findings;  --verbose  per-file header and bone list too;
  --quiet   the summary only.

Checks (per file; severities: ERROR exits 1, WARN and info do not):
  format     magic RTM_0101/0100, counts, size, frame bone names = the list (WARN), duplicate bones, NaN (ERROR)
  times      strictly increasing (ERROR if not), inside 0..1 (WARN), first key at 0 (WARN)
  matrices   per bone per key: det and column lengths of the 3x3 part. The engine blends matrices linearly and never
             re-orthonormalises, so a shrunk key shows as a shrunk limb. WARN det < 0.8 or a column < 0.85 / > 1.15
             (stock BIS files have many keys at 0.9: their exporter baked linear blends); ERROR det <= 0.1 on a body
             bone (collapsed) or det < 0 (mirrored); a collapsed weapon bone (zbran/roura) is WARN (BIS hides the
             gun that way).
  jumps      rotation of a bone between consecutive keys > 60 deg (linear blending between them shrinks the limb by
             cos(angle/2) at mid-way) WARN; > 120 deg ERROR.
  loop       for every state using the file with looped=1: last key (time > 0.999, which the engine drops) vs the
             first - rotation > 3 deg or position > 2 cm WARN (a pop each cycle).
  speed      for every state using the file: ground speed = |step (x,z)| x rate (speed > 0: cycles/s; < 0:
             1/-speed); held poses (speed >= 1e9) with a non-zero step WARN (the body drifts); > 12 m/s WARN.
  bones      reference bones missing (frozen) WARN; bones beyond the reference info.
"""
import argparse
import collections
import os
import sys

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import moves_data as md  # noqa: E402

WEAPON_BONES = {'zbran', 'roura'}
DET_WARN, LEN_LO, LEN_HI, DET_ERR = 0.8, 0.85, 1.15, 0.1
JUMP_WARN, JUMP_ERR = 60.0, 120.0
LOOP_ROT, LOOP_POS = 3.0, 0.02
FAST = 12.0


class Finding:
    def __init__(self, sev, kind, text):
        self.sev, self.kind, self.text = sev, kind, text


def gather(args, files):
    """-> [(label, game path or None, bytes-loader)]"""
    out = []
    for w in args or [os.path.join(files.game, 'DTA', 'Anim.pbo')]:
        if '::' in w:
            pbo, inner = w.split('::', 1)
            pb = md.Pbo(pbo)
            out.append((w, pb.prefix + md.BS + inner.lower(), lambda pb=pb, i=inner: pb.read(i)))
        elif os.path.isdir(w):
            for dp, _, fs in os.walk(w):
                for f in sorted(fs):
                    if f.lower().endswith('.rtm'):
                        p = os.path.join(dp, f)
                        out.append((p, game_rel(files.game, p), lambda p=p: open(p, 'rb').read()))
        elif w.lower().endswith('.pbo') and os.path.isfile(w):
            pb = md.Pbo(w)
            for n in sorted(pb.files):
                if n.endswith('.rtm'):
                    out.append(('%s::%s' % (os.path.basename(w), n), pb.prefix + md.BS + n,
                                lambda pb=pb, n=n: pb.read(n)))
        elif os.path.isfile(w):
            out.append((w, game_rel(files.game, w), lambda p=w: open(p, 'rb').read()))
        else:
            gp = md.anim_path(w) if not w.lower().startswith('anim' + md.BS) and md.BS not in w else w.lower()
            where, data = files.find(gp)
            if data is None:
                sys.exit('not found: %s (as %s)' % (w, gp))
            out.append((where, gp, lambda d=data: d))
    return out


def game_rel(game, path):
    try:
        rel = os.path.relpath(os.path.abspath(path), os.path.abspath(game))
    except ValueError:
        return None
    return None if rel.startswith('..') else rel.lower()


def state_index(cfg):
    """-> (game path -> [(class display, state display, looped, speed value)], one class of each identical group;
           class display -> its game paths)"""
    idx = collections.defaultdict(list)
    cls_files = {}
    seen_sig = set()
    for root in cfg.moves_classes():
        g = md.MoveGraph(cfg, root)
        sig = tuple(sorted((s, g.file(s).lower(), g.sfield(s, 'speed'), g.sfield(s, 'looped'))
                           for s in g.state_paths))
        if sig in seen_sig:
            continue
        seen_sig.add(sig)
        cls_files[g.name] = set()
        for s in g.state_paths:
            f = g.file(s)
            if f:
                gp = md.anim_path(f)
                cls_files[g.name].add(gp)
                idx[gp].append((g.name, g.display[s], md.num(g.field(s, 'looped', '1'), 1),
                                md.num(g.field(s, 'speed', '0.5'), 0.5)))
    return idx, cls_files


class Skeletons:
    """The bones a move class keys in most of its RTMs (its core skeleton; the engine's skeleton is the union)."""

    def __init__(self, files, cls_files):
        self.files, self.cls_files, self.cache, self.rtms = files, cls_files, {}, {}

    def core(self, cls):
        if cls not in self.cache:
            cnt, n = collections.Counter(), 0
            for gp in self.cls_files.get(cls, ()):
                r, _, _ = md.load_rtm(self.files, gp, self.rtms)
                if r is not None:
                    n += 1
                    cnt.update({b.lower() for b in r.bones})
            self.cache[cls] = [b for b, c in cnt.most_common() if c >= 0.5 * n] if n else []
        return self.cache[cls]


def pick_ref(rtm, soldier, states, skel):
    """the soldier reference when the RTM keys most of it; else the core skeleton of the class using it"""
    low = {b.lower() for b in rtm.bones}
    if soldier and len(low & set(soldier)) >= 0.6 * len(soldier):
        return soldier, 'the soldier reference'
    if states and skel:
        cls = states[0][0]
        core = skel.core(cls)
        if core:
            return core, 'the %s core skeleton (bones in at least half its RTMs)' % cls
    return None, None


def model_bones(spec, files):
    if '::' in spec:
        pbo, inner = spec.split('::', 1)
        data = md.Pbo(pbo).read(inner)
    elif os.path.isfile(spec):
        data = open(spec, 'rb').read()
    else:
        _, data = files.find(spec)
        if data is None:
            sys.exit('model not found: ' + spec)
    import odol7
    s = odol7.S(data)
    if s.raw(4) != b'ODOL' or s.i() != 7:
        sys.exit('%s: not an ODOL 7 model (MLOD is not read here)' % spec)
    n = s.i()
    lod0 = odol7.shape(s)
    del n
    return {k.lower() for k in lod0['sels']}


def check(rtm, ref, states, model, ref_name='the reference'):
    f = []
    nf, nb = rtm.mats.shape[:2]
    for p in rtm.problems:
        f.append(Finding('WARN', 'format', p))
    low = [b.lower() for b in rtm.bones]
    dup = [b for b, c in collections.Counter(low).items() if c > 1]
    if dup:
        f.append(Finding('ERROR', 'format', 'bone listed twice: ' + ' '.join(dup)))
    if nf == 0:
        f.append(Finding('ERROR', 'format', 'no phases'))
        return f
    if not np.all(np.isfinite(rtm.mats)) or not np.all(np.isfinite(rtm.times)):
        f.append(Finding('ERROR', 'format', 'NaN or infinite numbers in the keys'))
        return f
    t = rtm.times
    d = np.diff(t)
    if np.any(d <= 0):
        k = int(np.argmax(d <= 0))
        f.append(Finding('ERROR', 'times', 'not increasing: key %d at %.4f, key %d at %.4f' % (k, t[k], k + 1, t[k + 1])))
    if t.min() < -1e-4 or t.max() > 1.0001:
        f.append(Finding('WARN', 'times', 'outside 0..1: %.4f .. %.4f' % (t.min(), t.max())))
    if abs(t[0]) > 1e-4:
        f.append(Finding('WARN', 'times', 'first key at %.4f, not 0' % t[0]))
    R = rtm.rot()
    det = np.linalg.det(R)
    L = np.linalg.norm(R, axis=-2)
    shrunk = []                                                # (det, bone, key, columns, n keys)
    for b in range(nb):
        name = low[b]
        db, lb = det[:, b], L[:, b]
        neg = np.where(db < 0)[0]
        col = np.where((db <= DET_ERR) & (db >= 0))[0]
        gun = name in WEAPON_BONES
        if len(neg):
            f.append(Finding('WARN' if gun else 'ERROR', 'matrix', '%s mirrored (det %.3f) at key %d' % (
                rtm.bones[b], db[neg[0]], neg[0])))
        if len(col):
            f.append(Finding('WARN' if gun else 'ERROR', 'matrix', '%s collapsed (det %.3f) at %d key(s), first %d%s' % (
                rtm.bones[b], db[col].min(), len(col), col[0], ' - the gun hidden?' if gun else '')))
        bad = np.where((db > DET_ERR) & ((db < DET_WARN) | (lb.min(axis=-1) < LEN_LO) | (lb.max(axis=-1) > LEN_HI)))[0]
        if len(bad):
            k = bad[np.argmin(db[bad])]
            shrunk.append((db[k], rtm.bones[b], k, lb[k], len(bad)))
    if shrunk:
        shrunk.sort(key=lambda x: x[0])
        f.append(Finding('WARN', 'matrix', '%d bone(s) scaled/sheared (det < %.2f or a column outside %.2f..%.2f); worst: %s' % (
            len(shrunk), DET_WARN, LEN_LO, LEN_HI, '; '.join('%s key %d det %.2f (%d keys)' % (bn, k, d, n)
                                                             for d, bn, k, _, n in shrunk[:4]))))
    if nf > 1:
        ang = md.rot_angle(R[:-1], R[1:])                      # (nf-1, nb)
        for gun in (False, True):
            cols = [b for b in range(nb) if (low[b] in WEAPON_BONES) == gun]
            if not cols:
                continue
            sub = ang[:, cols]
            k, j = np.unravel_index(np.argmax(sub), sub.shape)
            b = cols[j]
            if ang[k, b] > JUMP_WARN:
                n = int((sub > JUMP_WARN).sum())
                sev = 'ERROR' if ang[k, b] > JUMP_ERR and not gun else 'WARN'
                f.append(Finding(sev, 'jump', '%s turns %.0f deg between keys %d and %d (t %.3f -> %.3f; size mid-way %.2f)%s' % (
                    rtm.bones[b], ang[k, b], k, k + 1, t[k], t[k + 1], np.cos(np.radians(ang[k, b]) / 2),
                    '; %d %s bone-steps > %.0f deg in all' % (n, 'gun' if gun else 'body', JUMP_WARN) if n > 1 else '')))
    # loop and speed, per state
    step = np.array(rtm.step)
    ground = float(np.hypot(step[0], step[2]))
    looped_states = [s for s in states if s[2] and s[3] <= md.HELD]
    if looped_states and nf > 2 and t[-1] > 0.999:
        # the engine drops the last key of a looped move (RemoveLoopFrame): it plays key n-2 -> key 0, not -> key n-1
        a = md.rot_angle(R[0], R[-1])
        p = np.linalg.norm(rtm.mats[0, :, 9:12] - rtm.mats[-1, :, 9:12], axis=-1)
        wrap = md.rot_angle(R[-2], R[0])
        wrap_p = np.linalg.norm(rtm.mats[-2, :, 9:12] - rtm.mats[0, :, 9:12], axis=-1)
        reg = md.rot_angle(R[:-2], R[1:-1]).max(axis=0) if nf > 2 else np.zeros(nb)
        reg_p = np.linalg.norm(rtm.mats[1:-1, :, 9:12] - rtm.mats[:-2, :, 9:12], axis=-1).max(axis=0)
        pop = np.maximum(wrap - reg, 0)
        pop_p = np.maximum(wrap_p - reg_p, 0)
        b, bp = int(np.argmax(a)), int(np.argmax(p))
        if a[b] > LOOP_ROT or p[bp] > LOOP_POS:
            jb = int(np.argmax(pop))
            big = pop[jb] > 10 or pop_p.max() > 0.05
            f.append(Finding('WARN' if big else 'info', 'loop',
                             'looped (%s): last key differs from the first by %s %.1f deg, %s %.3f m; the wrap '
                             'key %d -> 0 %s' % (names(looped_states), rtm.bones[b], a[b], rtm.bones[bp], p[bp], nf - 2,
                                                 ('turns %s %.0f deg, %.0f more than its largest step in the cycle - a pop'
                                                  % (rtm.bones[jb], wrap[jb], pop[jb])) if big else
                                                 'is no bigger than the cycle\'s own steps (no visible pop)')))
    for cls, st, looped, speed in states:
        if speed > md.HELD:
            continue                                           # held pose: no phase and no step (SoldierOldMove.cpp:197)
        if speed == 0:
            f.append(Finding('ERROR', 'speed', '%s/%s speed = 0: the move never advances' % (cls, st)))
            continue
        rate = speed if speed > 0 else -1.0 / speed
        v = ground * rate
        sev = 'WARN' if v > FAST else 'info'
        f.append(Finding(sev, 'speed', '%s/%s: %.2f s a cycle, step %.3f m -> %.2f m/s on the ground%s' % (
            cls, st, 1.0 / rate, ground, v, ' (fast)' if sev == 'WARN' else '')))
    if ref is not None:
        miss = [b for b in ref if b not in low]
        extra = [b for b in low if b not in ref]
        if miss:
            f.append(Finding('WARN', 'bones', 'missing %d bone(s) of %s (they stay in the bind pose): %s' % (
                len(miss), ref_name, ' '.join(miss))))
        if extra:
            f.append(Finding('info', 'bones', 'beyond %s: %s' % (ref_name, ' '.join(extra))))
    else:
        f.append(Finding('info', 'bones', 'no reference skeleton fits (not a soldier move, no move class uses it)'))
    if model is not None:
        nosel = [b for b in low if b not in model]
        if nosel:
            f.append(Finding('WARN', 'model', 'bones with no selection in the model (move nothing): ' + ' '.join(nosel)))
        if ref is not None:
            frozen = [b for b in ref if b in model and b not in low]
            if frozen:
                f.append(Finding('WARN', 'model', 'model parts this RTM leaves in the bind pose: ' + ' '.join(frozen)))
    return f


def names(states):
    s = ['%s/%s' % (c, n) for c, n, _, _ in states]
    return ', '.join(s[:3]) + (' +%d' % (len(s) - 3) if len(s) > 3 else '')


def fmt3(v):
    return '(%s)' % ', '.join('%.3f' % x for x in v)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0], formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('what', nargs='*')
    ap.add_argument('--ref', default='anim' + md.BS + 'bezstanistat.rtm')
    ap.add_argument('--skeleton')
    ap.add_argument('--game', default=md.GAME)
    ap.add_argument('--no-config', action='store_true')
    ap.add_argument('--all', action='store_true')
    ap.add_argument('--verbose', action='store_true')
    ap.add_argument('--quiet', action='store_true')
    a = ap.parse_args()
    files = md.GameFiles(a.game)
    todo = gather(a.what, files)
    ref = None
    if a.ref:
        if os.path.isfile(a.ref):
            rd = open(a.ref, 'rb').read()
        elif '::' in a.ref:
            p, i = a.ref.split('::', 1)
            rd = md.Pbo(p).read(i)
        else:
            _, rd = files.find(a.ref)
        if rd is None:
            sys.exit('reference not found: ' + a.ref)
        ref = [b.lower() for b in md.Rtm(rd).bones]
    model = model_bones(a.skeleton, files) if a.skeleton else None
    idx, cls_files = ({}, {}) if a.no_config else state_index(md.Config(a.game))
    skel = Skeletons(files, cls_files)
    by_base = collections.defaultdict(list)
    for gp in idx:
        by_base[os.path.basename(gp)].append(gp)
    count = collections.Counter()
    kinds = collections.Counter()
    for label, gp, load in todo:
        try:
            r = md.Rtm(load(), label)
        except Exception as e:  # noqa: BLE001
            fs = [Finding('ERROR', 'format', str(e))]
            r = None
        else:
            states = idx.get(gp or '', [])
            if not states and gp is None:                   # a loose file outside the game: match by name
                cands = by_base.get(os.path.basename(label).lower(), [])
                if len(cands) == 1:
                    states = idx[cands[0]]
            use, use_name = pick_ref(r, ref, states, skel)
            fs = check(r, use, states, model, use_name)
        sev = 'ERROR' if any(x.sev == 'ERROR' for x in fs) else 'WARN' if any(x.sev == 'WARN' for x in fs) else 'ok'
        count[sev] += 1
        for x in fs:
            if x.sev != 'info':
                kinds[(x.sev, x.kind)] += 1
        if a.quiet:
            continue
        show = [x for x in fs if x.sev != 'info' or a.verbose or len(todo) == 1]
        if not show and not a.all and len(todo) > 1:
            continue
        if r is not None:
            print('%s  %s  %d keys  %d bones  step %s  %s' % (label, r.magic.decode('latin-1'), len(r.times), len(r.bones),
                                                            fmt3(r.step), sev))
            if a.verbose or len(todo) == 1:
                print('    times: ' + ' '.join('%.3f' % x for x in r.times[:16]) + (' ...' if len(r.times) > 16 else ''))
                print('    bones: ' + ' '.join(r.bones))
                st = idx.get(gp or '', [])
                if st:
                    print('    used by: ' + names(st))
        else:
            print('%s  unreadable  ERROR' % label)
        for x in show:
            print('    %-5s %-7s %s' % (x.sev, x.kind, x.text))
    print()
    print('%d file(s): %d ok, %d with warnings, %d with errors' % (len(todo), count['ok'], count['WARN'], count['ERROR']))
    for (sev, kind), n in sorted(kinds.items()):
        print('  %-5s %-7s %d' % (sev, kind, n))
    sys.exit(1 if count['ERROR'] else 0)


if __name__ == '__main__':
    main()
