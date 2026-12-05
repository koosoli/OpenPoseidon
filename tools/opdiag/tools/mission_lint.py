"""mission_lint.py (Claude, 24 Nov 2026; debug-tool idea 11 of the ofp-knowledge list - Dec "Go"): one report on a
mission folder, offline - the mistakes OFP / CWA missions are made of, found before a run.

    python mission_lint.py <mission folder> [--game G:/CWA-OLI]   (several folders: one report each)

Checks (each line: ERROR - it will break; WARN - likely wrong; the file and line):
  strings   every $STR_ key in mission.sqm, description.ext, briefing, scripts is in the mission's stringtable.csv or
            the game's BIN\\STRINGTABLE*.csv
  objectives every objStatus "N" (and "N" objStatus) has an OBJ_N anchor in a briefing, and the other way round
  goto      every goto "label" in an .sqs has a #label in that file
  loops     an .sqs loop (a goto back to a label above it) with no ~ wait or @ condition in it - a busy loop
  flags     global variables read in conditions (trigger/waypoint condition=, expCond=, an @ line) that nothing in
            the mission ever sets (x = ..., x set, publicVariable, in an init / onActivation / script)
  quotes    single quotes in mission.sqm or a script line (CWA strings take only "..." - write "" inside)
  commands  commands CWA does not have (allUnits, setVariable, spawn, execVM, sleep, waitUntil, ...: the
            ofp-knowledge skill's missions.md 6) - a script error ends the script (and a harness run)
Exit code 1 when any ERROR. Read only.
"""
import glob
import os
import re
import sys

ABSENT = ['allUnits', 'enableAI', 'playAction', 'modelToWorld', 'worldToModel', 'animationState', 'weaponDirection',
          'getNumber', 'getText', 'configFile', 'nearestObjects', 'typeName', 'attachTo', 'say3D',
          'selectionPosition', 'setVariable', 'getVariable', 'setVehicleInit', 'waypoints', 'lookAt', 'glanceAt',
          'compile', 'spawn', 'execVM', 'sleep', 'waitUntil', 'switch', 'toUpper', 'toLower', 'floor', 'round',
          'isNil', 'params', 'diag_log', 'remoteExec', 'selectRandom']
# (lineIntersects is ours since 23 Nov 2026: not in the list)
SCRIPT_EXT = ('.sqs', '.sqf')


def read(path):
    try:
        with open(path, encoding='latin-1') as f:
            return f.read()
    except OSError:
        return ''


def strip_strings(line):
    return re.sub(r'"(?:[^"]|"")*"', '""', line)


def game_strings(game):
    keys = set()
    for f in glob.glob(os.path.join(game, 'BIN', 'STRINGTABLE*.csv')) + \
            glob.glob(os.path.join(game, 'BIN', 'STRINGTABLE*.utf8.csv')):
        for line in read(f).splitlines():
            k = line.split(',', 1)[0].strip().upper()
            if k.startswith('STR'):
                keys.add(k)
    return keys


def lint(folder, game):
    out = []

    def add(level, where, msg):
        out.append((level, where, msg))

    files = {}
    for f in glob.glob(os.path.join(folder, '**', '*'), recursive=True):
        if os.path.isfile(f) and f.lower().endswith(('.sqm', '.ext', '.html', '.sqs', '.sqf', '.csv', '.hpp')):
            files[os.path.relpath(f, folder)] = read(f)
    if 'mission.sqm' not in [k.lower() for k in files]:
        return None  # (not a mission: a campaign's folder of missions - lint each mission in it)
    scripts = {k: v for k, v in files.items() if k.lower().endswith(SCRIPT_EXT)}
    code_files = {k: v for k, v in files.items() if k.lower().endswith(SCRIPT_EXT + ('.sqm', '.ext'))}

    # strings
    keys = game_strings(game)
    for k, v in files.items():
        base = os.path.basename(k).lower()
        if base.startswith('stringtable') and base.endswith('.csv'):
            for line in v.splitlines():
                key = line.split(',', 1)[0].strip().strip('"').upper()
                if key.startswith('STR'):
                    keys.add(key)
    for k, v in files.items():
        if k.lower().endswith('.csv'):
            continue
        for n, line in enumerate(v.splitlines(), 1):
            for m in re.finditer(r'\$?(STR_[A-Za-z0-9_]+)', line):
                if m.group(0).startswith('$') or k.lower().endswith(SCRIPT_EXT):
                    if m.group(1).upper() not in keys and m.group(0).startswith('$'):
                        add('ERROR', '%s:%d' % (k, n), 'string %s is in no stringtable' % m.group(1))

    # objectives
    used, anchored = {}, {}
    for k, v in code_files.items():
        for n, line in enumerate(v.splitlines(), 1):
            # ("id" objStatus "STATUS": the id is on the left; a HIDDEN objective need not be in the briefing)
            for m in re.finditer(r'"(\w+)"\s+objStatus\s+"(\w+)"', line.replace('""', '"'), re.I):
                if m.group(2).upper() != 'HIDDEN':
                    used.setdefault(m.group(1).upper(), '%s:%d' % (k, n))
    for k, v in files.items():
        if k.lower().endswith('.html'):
            for m in re.finditer(r'name\s*=\s*"OBJ_(\w+)"', v, re.I):
                anchored.setdefault(m.group(1).upper(), k)
    for o, where in used.items():
        if anchored and o not in anchored:
            add('ERROR', where, 'objStatus "%s" has no OBJ_%s in the briefing' % (o, o))
    for o, where in anchored.items():
        if used and o not in used:
            add('WARN', where, 'briefing objective OBJ_%s is never set by objStatus' % o)

    # goto / loops
    for k, v in scripts.items():
        if not k.lower().endswith('.sqs'):
            continue
        lines = v.splitlines()
        labels = {}
        for n, line in enumerate(lines, 1):
            s = line.strip()
            if s.startswith('#'):
                labels[s[1:].split()[0].lower() if len(s) > 1 else ''] = n
        for n, line in enumerate(lines, 1):
            s = strip_strings(line.split(';')[0]) if not line.strip().startswith(';') else ''
            for m in re.finditer(r'goto\s+"(\w+)"', line, re.I):
                if line.strip().startswith(';'):
                    continue
                lab = m.group(1).lower()
                if lab not in labels:
                    add('ERROR', '%s:%d' % (k, n), 'goto "%s" - no #%s in this file' % (m.group(1), m.group(1)))
                elif labels[lab] <= n and not line.strip().startswith('?'):
                    # (a conditional goto back is a counted loop - "?_j>_i:goto" - not a busy wait; only an
                    # unconditional one with no wait inside spins for ever)
                    body = lines[labels[lab]:n]
                    waits = [b for b in body if b.strip().startswith(('~', '@')) or re.search(r'^\s*~|;\s*~', b)]
                    # (a way out inside - "? ... : goto" elsewhere or exit - makes it a counted loop, not a busy wait)
                    exits = [b for b in body if b.strip().startswith('?') and re.search(r'goto|exit', b, re.I)]
                    if not waits and not exits:
                        add('WARN', '%s:%d' % (k, n), 'loop back to #%s with no ~ wait or @ condition: a busy loop'
                            % m.group(1))

    # flags: read in conditions, never set
    read_vars = {}
    for k, v in files.items():
        lk = k.lower()
        for n, line in enumerate(v.splitlines(), 1):
            conds = []
            if lk.endswith('.sqm'):
                for m in re.finditer(r'(?:expCond|condition)\s*=\s*"((?:[^"]|"")*)"', line, re.I):
                    conds.append(m.group(1))
            elif lk.endswith('.sqs') and line.strip().startswith('@'):
                conds.append(line.strip()[1:])
            for c in conds:
                c = strip_strings(c.replace('""', '"'))
                for name in re.findall(r'\b([A-Za-z][A-Za-z0-9_]*)\b', c):
                    read_vars.setdefault(name, '%s:%d' % (k, n))
    all_text = '\n'.join(v for k, v in files.items() if not k.lower().endswith(('.csv', '.html')))
    words = set(re.findall(r'\b[A-Za-z][A-Za-z0-9_]*\b', all_text))
    keywords = {'this', 'thislist', 'true', 'false', 'and', 'or', 'not', 'alive', 'player', 'time', 'in', 'count',
                'side', 'west', 'east', 'resistance', 'civilian', 'vehicle', 'damage', 'getdammage', 'objnull',
                'grpnull', 'units', 'group', 'list', 'leader', 'local', 'daytime', 'canmove', 'fuel', 'driver',
                'distance', 'getpos', 'select', 'knowsabout', 'behaviour', 'speed', 'random', 'abs', 'format',
                'call', 'canfire', 'someammo', 'captive', 'isnull', 'iserver', 'isserver', 'triggeractivated',
                'missionname', 'benchmark', 'cadetmode', 'dialog', 'fleeing', 'unitready', 'scudstate', 'mapanimdone',
                'camcommitted', 'preloadcamera', 'soundready', 'estimatedtimeleft', 'counttype', 'countside',
                'countenemy', 'countfriendly', 'countunknown', 'counttype', 'name', 'typeof', 'incar', 'driver',
                'gunner', 'commander', 'crew', 'magazines', 'weapons', 'primaryweapon', 'secondaryweapon', 'skill',
                'rating', 'score', 'getdir', 'getposasl', 'velocity', 'animationphase', 'locked', 'stopped',
                'surfaceiswater', 'gettterrainheightasl', 'nearestobject', 'objstatus', 'if', 'then', 'else', 'do',
                'while', 'foreach', 'x', 'exitwith', 'ammo', 'fleeing', 'hasweapon', 'getdammage', 'damage', 'dammage',
                'not', 'player', 'side', 'sidechat', 'nil', 'pi', 'objNull', 'commandertarget', 'assignedtarget',
                'currentcommand', 'getmarkerpos', 'getwppos', 'combatmode', 'formation', 'stance', 'lifestate',
                'canstand', 'handshit', 'object', 'cheat1', 'cheat2', 'cheat3', 'cheat4', 'cheat5'}  # (commands; cheats)
    for name, where in read_vars.items():
        ln = name.lower()
        if ln in keywords or name.startswith('_') or name[0].isdigit():
            continue
        set_re = re.compile(r'\b%s\s*=(?!=)|\b%s\s+set\b|publicVariable\s+""?%s""?|"%s"\s*setMarker|name\s*=\s*""?%s""?'
                            % ((re.escape(name),) * 5), re.I)
        if not set_re.search(all_text) and ('text' + ln) not in words:
            # (a unit or object name given in the editor counts as set: text="name" in mission.sqm)
            if not re.search(r'text\s*=\s*"%s"' % re.escape(name), all_text, re.I):
                add('WARN', where, 'condition reads "%s", which nothing in the mission sets' % name)

    # quotes and commands - in a script its code lines; in mission.sqm / description.ext only the code it carries
    # (init=, condition=, expCond=, expActiv=, expDesactiv=, onActivation=...: a waypoint type="SWITCH" is no command)
    code_keys = re.compile(r'\b(init|condition|expCond|expActiv|expDesactiv|onActivation|onDeactivation)\s*=\s*'
                           r'"((?:[^"]|"")*)"', re.I)
    for k, v in code_files.items():
        is_script = k.lower().endswith(SCRIPT_EXT)
        for n, raw in enumerate(v.splitlines(), 1):
            s = raw.strip()
            if not s or s.startswith(('//', ';')) or s.startswith('comment'):
                continue
            if is_script:
                line = strip_strings(raw)
            else:
                line = ' '.join(strip_strings(m.group(2).replace('""', '"')) for m in code_keys.finditer(raw))
                if not line:
                    continue
            if "'" in line and not s.startswith('#'):
                add('WARN', '%s:%d' % (k, n), 'single quote outside a "..." string (CWA strings take only "...")')
            for cmd in ABSENT:
                if re.search(r'\b%s\b' % cmd, line):
                    add('ERROR', '%s:%d' % (k, n), 'uses %s - CWA has no such command' % cmd)
    return out


def main():
    args = [a for a in sys.argv[1:]]
    game = 'G:/CWA-OLI'
    if '--game' in args:
        i = args.index('--game')
        game = args[i + 1]
        del args[i:i + 2]
    if not args:
        print(__doc__)
        return 0
    bad = 0
    for folder in args:
        res = lint(folder, game)
        if res is None:
            # a campaign: its missions, each
            subs = sorted(d for d in glob.glob(os.path.join(folder, '*')) if os.path.isfile(os.path.join(d, 'mission.sqm')))
            if not subs:
                print('== %s: no mission.sqm (not a mission)' % folder)
            args.extend(subs)
            continue
        errors = sum(1 for r in res if r[0] == 'ERROR')
        bad += errors
        print('== %s: %d errors, %d warnings' % (folder, errors, len(res) - errors))
        for level, where, msg in sorted(res, key=lambda r: (r[0] != 'ERROR', r[1])):
            print('  %-5s %s  %s' % (level, where, msg))
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
