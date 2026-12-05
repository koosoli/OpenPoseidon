"""soak.py (Claude, 24 Nov 2026; debug research list item 7): run one test mission many times with a different
random seed (and optionally jittered spawns) and check rules on each run's event log - crashes, stuck, spinning,
brain-state flapping, hunting with no path, script errors - keeping the seed and the log of every failing run.

    python soak.py --mission <game>\\_amnesia\\missions\\mwgrunt.eden --runs 10 --until 40
                   [--steps extra-steps.json] [--jitter st:15 --jitter lit:5] [--seed 1000] [--label soak]
                   [--flap 6/3] [--allow stuck,spin] [--probe "triMonster st"]

Each run: the Diag exe through mw-test-steps.ps1 with --diag <dir> --diag-seed <seed> (GRandGen and srand, so SQS
`random` too), no x-ray, no photos (unless --steps has shots), diag_watch on every --jitter unit. --jitter u:r moves
unit u by up to r metres (seeded `random`) at 0.5 s. Rules (FAIL lines; --allow drops a rule):
  exit      the game's exit code is not 0, a "crash" event, or a harness PROBLEM line
  script    a "script" event (SQS/SQF error)
  stuck     a "stuck" event (a unit has not moved for diag_stuck seconds while it wants to)
  spin      a "spin" event (turned on the spot for seconds)
  flap      more than N brain-state changes of one unit within S seconds (--flap N/S, default 6/3)
  nopath    a monster brain hunting (brain enter "hunt") while its AI reports path 0 for 3 s on end
  melee     a melee_hit the melee_frames.py table puts outside the attack's hit window (when that tool is present)
Results: <game>\\_mw\\soak-<label>\\report.txt (one line a run) and fail-<n>-seed<seed>\\ (events.jsonl, probe.txt,
engine.log, harness.txt) per failing run. Rerun one failure exactly: --runs 1 --seed <its seed>. Exit 1 if any run
failed. Check tasklist first: never over Dec's game (the script refuses when a game is running).
"""
import argparse
import json
import os
import random
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
MWDIAG = os.path.dirname(HERE)
HARNESS = os.path.join(MWDIAG, 'op-test-steps.ps1')


def game_running():
    out = subprocess.run(['tasklist'], capture_output=True, text=True).stdout.lower()
    return 'open malprave' in out


def load_events(path):
    ev = []
    if not os.path.isfile(path):
        return ev
    with open(path, encoding='utf-8', errors='replace') as f:
        for line in f:
            try:
                ev.append(json.loads(line))
            except ValueError:
                pass
    return ev


def uname(e, key='unit'):
    u = e.get(key)
    return u.get('name', '?') if isinstance(u, dict) else str(u)


def check(events, harness_text, exit_code, flap_n, flap_s, allow):
    fails = []

    def fail(rule, msg):
        if rule not in allow:
            fails.append('%s: %s' % (rule, msg))

    if exit_code != 0:
        fail('exit', 'game exit code %s' % exit_code)
    for line in harness_text.splitlines():
        if line.startswith('PROBLEM'):
            fail('exit', line.strip()[:200])
    brain = {}
    nopath = {}
    hunting = {}
    for e in events:
        k = e.get('ev')
        t = e.get('t', 0)
        if k == 'crash':
            fail('exit', 'crash %s at t %.1f (dump %s)' % (e.get('code'), t, e.get('dump')))
        elif k == 'script':
            fail('script', 't %.1f %s' % (t, str(e.get('error', e))[:160]))
        elif k == 'stuck':
            fail('stuck', 't %.1f %s %.1f s, wants %.1f m, state %s, move %s' % (
                t, uname(e), e.get('sec', 0), e.get('wantDist', 0), e.get('state'), e.get('move')))
        elif k == 'spin':
            fail('spin', 't %.1f %s turned %.0f deg in %.1f s, move %s' % (
                t, uname(e), e.get('turned', 0), e.get('sec', 0), e.get('move')))
        elif k == 'brain' and e.get('what') == 'enter':
            n = uname(e)
            brain.setdefault(n, []).append((t, e.get('state')))
            hunting[n] = e.get('state') == 'hunt'
            nopath.pop(n, None)
        elif k == 'ai':
            n = uname(e)
            if hunting.get(n) and e.get('path', 1) == 0:
                start = nopath.setdefault(n, t)
                if t - start >= 3.0:
                    fail('nopath', 't %.1f %s hunting with path 0 since %.1f' % (t, n, start))
                    nopath[n] = t + 1e9  # once
            else:
                nopath.pop(n, None)
    for n, seq in brain.items():
        times = [t for t, _ in seq]
        for i in range(len(times)):
            j = i
            while j + 1 < len(times) and times[j + 1] - times[i] <= flap_s:
                j += 1
            if j - i + 1 > flap_n:
                states = ' > '.join(s for _, s in seq[i:j + 1])
                fail('flap', '%s %d brain changes in %.1f s from t %.1f: %s' % (n, j - i + 1, flap_s, times[i],
                                                                               states[:200]))
                break
    return fails


def melee_fails(events_path, allow):
    """melee_frames.py's log check, when that tool exists (research item 8)"""
    if 'melee' in allow:
        return []
    tool = os.path.join(HERE, 'melee_frames.py')
    if not os.path.isfile(tool):
        return []
    r = subprocess.run([sys.executable, '-I', tool, '--log', events_path], capture_output=True, text=True)
    return ['melee: ' + ln.strip()[:200] for ln in r.stdout.splitlines() if 'OUTSIDE' in ln.upper()]


def run_once(game, mission, steps, until, seed, label, probe=''):
    """one Diag-exe run of the steps with --diag-seed; -> (events list, harness text, exit code, events path,
    shots dir). Used by soak runs and by brain_fuzz.py."""
    steps = sorted(steps + [{"t": until, "exec": "q = 1"}], key=lambda s: s['t'])
    sf = os.path.join(tempfile.gettempdir(), 'soak-%s-steps.json' % label)
    with open(sf, 'w', encoding='utf-8') as f:
        json.dump(steps, f)
    diag = os.path.join(game, '_mw', 'diag-soak-' + label)
    shutil.rmtree(diag, ignore_errors=True)
    run_label = 'soak-%s-run' % label

    def q(s):
        return "'" + str(s).replace("'", "''") + "'"
    # (-Command, not -File: -File cannot pass -Extra as an array)
    ps = "& %s -Label %s -Mission %s -Steps %s -Until %s -NoXray -Extra %s,%s,%s,%s" % (
        q(HARNESS), q(run_label), q(mission), q(sf), until, q('--diag'), q(diag), q('--diag-seed'), q(seed))
    if probe:
        ps += ' -Probe %s -ProbeStep 0.5' % q(probe)
    r = subprocess.run(['powershell', '-NoProfile', '-ExecutionPolicy', 'Bypass', '-Command', ps],
                       capture_output=True, text=True)
    text = r.stdout + r.stderr
    code = -998
    for line in text.splitlines():
        if line.startswith('game exit code:'):
            try:
                code = int(line.split(':')[1])
            except ValueError:
                code = -999
    events_path = os.path.join(diag, 'events.jsonl')
    return load_events(events_path), text, code, events_path, os.path.join(game, '_mw', 'shots-' + run_label)


def save_failure(root, name, events_path, shots, text, fails, steps=None):
    fd = os.path.join(root, name)
    os.makedirs(fd, exist_ok=True)
    for src in (events_path, os.path.join(shots, 'probe.txt'), os.path.join(shots, 'engine.log')):
        if os.path.isfile(src):
            shutil.copy(src, fd)
    with open(os.path.join(fd, 'harness.txt'), 'w', encoding='utf-8') as f:
        f.write(text)
    with open(os.path.join(fd, 'fails.txt'), 'w', encoding='utf-8') as f:
        f.write('\n'.join(fails) + '\n')
    if steps is not None:
        with open(os.path.join(fd, 'steps.json'), 'w', encoding='utf-8') as f:
            f.write('[\n' + ',\n'.join(json.dumps(s) for s in steps) + '\n]\n')
    return fd


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--mission', required=True)
    ap.add_argument('--runs', type=int, default=10)
    ap.add_argument('--until', type=float, default=40)
    ap.add_argument('--steps', default='')
    ap.add_argument('--jitter', action='append', default=[])
    ap.add_argument('--seed', type=int, default=None, help='first seed (default: random); run i uses seed + i')
    ap.add_argument('--label', default='soak')
    ap.add_argument('--flap', default='6/3')
    ap.add_argument('--allow', default='')
    ap.add_argument('--probe', default='')
    ap.add_argument('--game', default=r'G:\CWA-OLI')
    a = ap.parse_args()
    if game_running():
        sys.exit('a game is running - not starting over it (check tasklist)')
    flap_n, flap_s = (float(x) for x in a.flap.split('/'))
    allow = set(x.strip() for x in a.allow.split(',') if x.strip())
    seed0 = a.seed if a.seed is not None else random.randint(1, 1000000)
    root = os.path.join(a.game, '_mw', 'soak-' + a.label)
    os.makedirs(root, exist_ok=True)
    report = []
    extra_steps = json.load(open(a.steps, encoding='utf-8')) if a.steps else []
    failed = 0
    for i in range(a.runs):
        seed = seed0 + i
        steps = []
        for j in a.jitter:
            u, r = j.split(':')
            steps.append({"t": 0.4, "cmd": {"cmd": "diag_watch", "unit": u, "on": True}})
            steps.append({"t": 0.5, "exec": "_p = getPos %s; %s setPos [(_p select 0) + (random %s) - %s, "
                                            "(_p select 1) + (random %s) - %s, 0]" % (u, u, 2 * float(r), r,
                                                                                    2 * float(r), r)})
        steps += extra_steps
        events, text, code, events_path, shots = run_once(a.game, a.mission, steps, a.until, seed, a.label, a.probe)
        fails = check(events, text, code, flap_n, flap_s, allow)
        fails += melee_fails(events_path, allow)
        line = 'run %d seed %d: %s' % (i, seed, 'ok' if not fails else 'FAIL (%d)' % len(fails))
        print(line, flush=True)
        report.append(line)
        if fails:
            failed += 1
            save_failure(root, 'fail-%d-seed%d' % (i, seed), events_path, shots, text, fails, steps)
            for fl in fails:
                print('   ' + fl)
                report.append('   ' + fl)
    report.append('%d of %d runs failed (seeds %d-%d, %s)' % (failed, a.runs, seed0, seed0 + a.runs - 1, a.mission))
    with open(os.path.join(root, 'report.txt'), 'w', encoding='utf-8') as f:
        f.write('\n'.join(report) + '\n')
    print(report[-1])
    print('report:', os.path.join(root, 'report.txt'))
    sys.exit(1 if failed else 0)


if __name__ == '__main__':
    main()
