"""pose_booth.py (Claude, 24 Nov 2026; debug-tool idea 19 of the ofp-knowledge list - Dec "Go"): photograph a man in a
list of moves, each at phases 0, 0.5 and 1, from the front and the side, and make one contact sheet.

    python pose_booth.py steps  <out.json> Move1 Move2 ... [--class SoldierWB] [--phases 0,0.5,1] [--views front,side]
    python pose_booth.py sheet  <shots dir> <sheet.png>

"steps" writes a step file for mw-test-steps.ps1 (any mission with a player; ZZEastLook is used for weapon tests):
a man of the class on open ground 40 m from the player, held in each move at each phase (triPose), a camera
(camCreate) 3.2 m from him at chest height for each view, a frozen photo per pose and view, named
<nn>_<move>_<phase>_<view>. Film look off; the man is captive and does not move (disableAI MOVE).
Then run it, e.g.
    mw-test-steps.ps1 -Label poses -Mission <game>\\Missions\\ZZEastLook.Eden -Steps <out.json> -Until <the last t>
and "sheet" lays the photos out: a row per move, a column per phase and view, the names written on them.
Replaces: triPose + camera steps per move written by hand (Dec asked for poses to be checked from the front and
the side; see the om-testing skill).
Which one: pose_booth = a fresh soldier of any class, any exe, quick front/side check of the game's moves, missing
moves flagged. posesheet.py + viewsheet.py = units already in a mission (creatures, imports), Diag exe (diag_pose
freezes the world), six views incl. top, x-ray/overlay optional - use it for imported creatures and twisting checks.
"""
import glob
import json
import os
import sys

VIEWS = {'front': (0.0, 3.2), 'side': (3.2, 0.0), 'back': (0.0, -3.2), 'left': (-3.2, 0.0)}


def make_steps(out, moves, cls, phases, views):
    q = '"'
    steps = [
        {"t": 1.0, "exec": "triSetFilmLook 0; player setCaptive true; player allowDamage false; p0 = getPos player; "
                           "bx = (p0 select 0) + 40; bz = (p0 select 1); " + q + cls + q +
                           " createUnit [[bx, bz, 0], group player, " + q + "pb = this" + q + "]"},
        {"t": 1.5, "exec": "[pb] join grpNull; pb disableAI " + q + "MOVE" + q + "; pb setCaptive true; "
                           "pb allowDamage false; pb setPos [bx, bz, 0]; pb setDir 0; cam = " + q + "camera" + q +
                           " camCreate [bx, bz + 3, 1.3]; cam cameraEffect [" + q + "internal" + q + ", " + q +
                           "back" + q + "]; cam camSetFov 0.7"},
    ]
    t = 2.5
    for i, move in enumerate(moves):
        for ph in phases:
            # a move the game does not have (triPose "FAIL:no_such_move") leaves him in his own pose and the photos
            # look plausible (24 Nov: "LyingRunF" is not a move): triPose's answer goes to _mw/script.log and "sheet"
            # marks the row (titleText does not show in the harness photos)
            steps.append({"t": round(t, 2), "exec": "triLog (" + q + "posebooth " + move + " " + q + " + (triPose [pb, "
                                                     + q + move + q + ", %g, 0]))" % ph})
            t += 0.6
            for v in views:
                dx, dz = VIEWS[v]
                steps.append({"t": round(t, 2), "exec": "cam camSetPos [bx + %g, bz + %g, 1.25]; cam camSetTarget "
                                                         "[bx, bz, 0.95]; cam camCommit 0" % (dx, dz)})
                t += 0.4
                steps.append({"t": round(t, 2), "shot": "%02d_%s_%s_%s" % (i, move, ('%g' % ph).replace('.', 'p'), v)})
                t += 0.3
        steps.append({"t": round(t, 2), "exec": "triPose [pb, " + q + q + "]"})
        t += 0.3
    steps.append({"t": round(t + 0.5, 2), "exec": "q = 1"})
    with open(out, 'w', encoding='utf-8') as f:
        f.write('[\n' + ',\n'.join(json.dumps(s) for s in steps) + '\n]\n')
    print('%d steps -> %s; run with -Until %g' % (len(steps), out, t + 0.5))


def make_sheet(shots, out):
    from PIL import Image, ImageDraw
    files = sorted(glob.glob(os.path.join(shots, '[0-9][0-9]_*.png')))
    if not files:
        sys.exit('no pose photos in ' + shots)
    rows = {}
    for f in files:
        rows.setdefault(os.path.basename(f).split('_')[0], []).append(f)
    # triPose's answers ("posebooth <move> OK:..." / "FAIL:...") from <game>\_mw\script.log, the last one per move
    answers = {}
    log = os.path.join(os.path.dirname(os.path.abspath(shots)), 'script.log')
    if os.path.isfile(log):
        for line in open(log, encoding='utf-8', errors='replace'):
            parts = line.split()
            if len(parts) >= 4 and parts[1] == 'posebooth':
                answers[parts[2]] = parts[3]
    cols = max(len(v) for v in rows.values())
    w, h = 320, 180
    sheet = Image.new('RGB', (w * cols, (h + 16) * len(rows)), (20, 20, 20))
    d = ImageDraw.Draw(sheet)
    for r, key in enumerate(sorted(rows)):
        for c, f in enumerate(rows[key]):
            x, y = c * w, r * (h + 16)
            sheet.paste(Image.open(f).convert('RGB').resize((w, h)), (x, y + 16))
            d.text((x + 4, y + 2), os.path.basename(f)[3:-4], fill=(230, 230, 230))
            move = os.path.basename(f)[3:].rsplit('_', 2)[0]
            if answers.get(move, 'OK').startswith('FAIL'):
                d.rectangle((x, y + 16, x + w - 1, y + 16 + h - 1), outline=(230, 40, 40), width=4)
                d.text((x + 10, y + 26), 'NOT POSED: ' + answers[move], fill=(255, 60, 60))
    sheet.save(out)
    bad = sorted(m for m, a in answers.items() if a.startswith('FAIL'))
    print('sheet', out, '-', len(rows), 'moves x', cols, ('; NOT POSED (triPose failed): ' + ', '.join(bad)) if bad else '')


def main():
    a = sys.argv[1:]
    if len(a) >= 3 and a[0] == 'steps':
        opts = {'--class': 'SoldierWB', '--phases': '0,0.5,1', '--views': 'front,side'}
        moves = []
        i = 2
        while i < len(a):
            if a[i] in opts and i + 1 < len(a):
                opts[a[i]] = a[i + 1]
                i += 2
            else:
                moves.append(a[i])
                i += 1
        make_steps(a[1], moves, opts['--class'], [float(x) for x in opts['--phases'].split(',')],
                   opts['--views'].split(','))
    elif len(a) == 3 and a[0] == 'sheet':
        make_sheet(a[1], a[2])
    else:
        print(__doc__)


if __name__ == '__main__':
    main()
