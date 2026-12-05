"""Every vehicle class the game's own missions place (mission.sqm vehicle="..."), looked for in CfgVehicles
(BIN/config.cpp + every AddOns config).  Missions: folders and pbos under Missions, MPMissions, Campaigns, Templates,
SPTemplates; pbos inside campaign folders too.

    python mission_classes_check.py [game folder]      -> <game>/_reports/mission_classes.txt

A class not there: that unit/vehicle is left out of the mission (or the mission refuses to load).
"""
import os
import re
import sys
from collections import defaultdict

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from data_refs_check import pbo_list, pbo_read  # noqa: E402
from moves_check import parse  # noqa: E402

GAME = sys.argv[1] if len(sys.argv) > 1 else 'G:/CWA-OLI'
VEH = re.compile(r'\bvehicle\s*=\s*"([^"]+)"', re.I)
ADDONS = re.compile(r'addOns(?:Auto)?\[\]\s*=\s*\{([^}]*)\}', re.I)


def sqms():
    for sub in ('Missions', 'MPMissions', 'Campaigns', 'Templates', 'SPTemplates'):
        root = os.path.join(GAME, sub)
        if not os.path.isdir(root):
            continue
        for dp, _, fs in os.walk(root):
            for f in fs:
                p = os.path.join(dp, f)
                if f.lower() == 'mission.sqm':
                    yield os.path.relpath(p, GAME), open(p, encoding='latin-1', errors='replace').read()
                elif f.lower().endswith('.pbo'):
                    try:
                        names, _ = pbo_list(p)
                    except Exception:
                        continue
                    for n in names:
                        if n.endswith('mission.sqm'):
                            d = pbo_read(p, n)
                            if d and not d.startswith(b'\0raP'):
                                yield os.path.relpath(p, GAME) + ':' + n, d.decode('latin-1', errors='replace')


def main():
    tree = {}
    parse(open(os.path.join(GAME, 'BIN', 'config.cpp'), encoding='latin-1').read(), 'BIN', tree)
    for f in sorted(os.listdir(os.path.join(GAME, 'AddOns'))):
        if f.lower().endswith('.pbo'):
            d = pbo_read(os.path.join(GAME, 'AddOns', f), 'config.cpp')
            if d:
                parse(d.decode('latin-1'), f, tree)
    vehicles = {p[1] for p in tree if len(p) == 2 and p[0] == 'cfgvehicles'}
    patches = {p[1] for p in tree if len(p) == 2 and p[0] == 'cfgpatches'}
    missing = defaultdict(set)
    addons = defaultdict(set)
    n = 0
    for name, text in sqms():
        n += 1
        for m in VEH.finditer(text):
            if m.group(1).lower() not in vehicles:
                missing[m.group(1)].add(name)
        for m in ADDONS.finditer(text):
            for a in re.findall(r'"([^"]+)"', m.group(1)):
                if a.lower() not in patches:
                    addons[a].add(name)
    out = os.path.join(GAME, '_reports', 'mission_classes.txt')
    with open(out, 'w', encoding='utf-8') as o:
        o.write('%d missions; %d vehicle classes not in CfgVehicles; %d required addons not in CfgPatches\n\n'
                % (n, len(missing), len(addons)))
        for cls, where in sorted(missing.items()):
            o.write('class  %-28s %d: %s\n' % (cls, len(where), ', '.join(sorted(where)[:4])))
        for a, where in sorted(addons.items()):
            o.write('addon  %-28s %d: %s\n' % (a, len(where), ', '.join(sorted(where)[:4])))
    print(n, 'missions,', len(missing), 'classes,', len(addons), 'addons missing ->', out)


if __name__ == '__main__':
    main()
