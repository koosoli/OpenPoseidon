"""Every $STR_ key the configs and the menu resources use, looked for in the stringtables.

    python stringtable_check.py [game folder]      -> <game>/_reports/stringtable_missing.txt

Configs: BIN/config.cpp, BIN/resource-extra.cpp (when there), each AddOns/*.pbo config.cpp.
Stringtables: BIN/*.csv, every stringtable.csv inside a DTA / AddOns pbo.
The first column of a csv row is the key.  A key missing shows as nothing or the raw name in the game.
"""
import csv
import io
import os
import re
import sys
from collections import defaultdict

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from data_refs_check import pbo_list, pbo_read  # noqa: E402

GAME = sys.argv[1] if len(sys.argv) > 1 else 'G:/CWA-OLI'
KEY = re.compile(r'\$(STR_\w+)', re.I)


def csv_keys(text):
    keys = set()
    for row in csv.reader(io.StringIO(text)):
        if row and row[0].strip().upper().startswith('STR'):
            keys.add(row[0].strip().lower())
    return keys


def main():
    have = set()
    for f in os.listdir(os.path.join(GAME, 'BIN')):
        if f.lower().endswith('.csv'):
            have |= csv_keys(open(os.path.join(GAME, 'BIN', f), encoding='utf-8', errors='replace').read())
    sources = {}
    for sub in ('DTA', 'AddOns'):
        d = os.path.join(GAME, sub)
        for f in sorted(os.listdir(d)):
            if not f.lower().endswith('.pbo'):
                continue
            p = os.path.join(d, f)
            try:
                names, _ = pbo_list(p)
            except Exception:
                continue
            for n in names:
                if n.endswith('stringtable.csv'):
                    data = pbo_read(p, n)
                    if data:
                        have |= csv_keys(data.decode('utf-8', errors='replace'))
            if sub == 'AddOns' and 'config.cpp' in names:
                data = pbo_read(p, 'config.cpp')
                if data:
                    sources['AddOns/' + f] = data.decode('latin-1')
    for f in ('config.cpp', 'resource-extra.cpp'):
        p = os.path.join(GAME, 'BIN', f)
        if os.path.exists(p):
            sources['BIN/' + f] = open(p, encoding='latin-1').read()
    missing = defaultdict(list)
    used = 0
    for src, text in sources.items():
        for ln, line in enumerate(text.splitlines(), 1):
            for m in KEY.finditer(line.split('//')[0]):
                used += 1
                k = m.group(1).lower()
                if k not in have:
                    missing[m.group(1)].append('%s:%d' % (src, ln))
    out = os.path.join(GAME, '_reports', 'stringtable_missing.txt')
    with open(out, 'w', encoding='utf-8') as o:
        o.write('%d keys known, %d uses, %d keys missing\n\n' % (len(have), used, len(missing)))
        for k, where in sorted(missing.items()):
            o.write('%-40s %s%s\n' % (k, ', '.join(where[:3]), ' ...' if len(where) > 3 else ''))
    print(len(have), 'keys,', used, 'uses,', len(missing), 'missing ->', out)


if __name__ == '__main__':
    main()
