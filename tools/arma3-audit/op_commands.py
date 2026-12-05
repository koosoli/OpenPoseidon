#!/usr/bin/env python3
"""Inventar 1a: alle Skriptbefehle, die Open Poseidon registriert, aus dem Quelltext.

Status je Befehl:
  echt   - C++-Funktion (GameNular/GameFunction/GameOperator)
  makro  - Arma-3-Befehl als SQF ueber Engine-Befehle (kMacros in GameStateExtA3.cpp)
  stub   - neutrale Antwort (kStubs in GameStateExtA3Stubs.cpp)
  test   - nur Test-/Diagnosebefehl (GameStateExtTest*)
Aufruf: op_commands.py <repo> <out.csv>
"""
import csv, os, re, sys, collections

repo, out = sys.argv[1], sys.argv[2]
ctor = re.compile(r'Game(Nular|Function|Operator)\s*\(\s*[A-Za-z0-9_|: ]+,\s*"([^"]+)"')
tbl = re.compile(r'^\s*\{"([A-Za-z0-9_]+)",\s*\'([nub])\'', re.M)
kinds = {'Nular': 'n', 'Function': 'u', 'Operator': 'b'}
rows = collections.defaultdict(lambda: {'name': '', 'status': set(), 'arity': set(), 'files': set()})

def add(name, status, arity, f):
    r = rows[name.lower()]
    r['name'] = r['name'] or name
    r['status'].add(status); r['arity'].add(arity); r['files'].add(f)

for root in ('engine/Poseidon', 'engine/Evaluator'):
    for d, _, fs in os.walk(os.path.join(repo, root)):
        for f in fs:
            if not f.endswith(('.cpp', '.hpp', '.inc', '.h')):
                continue
            s = open(os.path.join(d, f), encoding='utf-8', errors='replace').read()
            if f == 'GameStateExtA3Stubs.cpp':
                for n, k in tbl.findall(s):
                    add(n, 'stub', k, f)
                continue
            if f == 'GameStateExtA3.cpp':
                for n, k in tbl.findall(s):
                    add(n, 'makro', k, f)
            st = 'test' if f.startswith('GameStateExtTest') or f.startswith('Conquest') else 'echt'
            for k, n in ctor.findall(s):
                add(n, st, kinds[k], f)

def best(st):
    for s in ('echt', 'makro', 'stub', 'test'):
        if s in st:
            return s

with open(out, 'w', newline='', encoding='utf-8') as fh:
    w = csv.writer(fh)
    w.writerow(['befehl', 'status', 'auch', 'aritaet', 'dateien'])
    for key in sorted(rows):
        r = rows[key]
        b = best(r['status'])
        w.writerow([r['name'], b, '+'.join(sorted(r['status'] - {b})), '/'.join(sorted(r['arity'])),
                    ' '.join(sorted(r['files']))])
c = collections.Counter(best(r['status']) for r in rows.values())
print('Befehle:', len(rows), dict(c))
both = [r['name'] for r in rows.values() if 'stub' in r['status'] and len(r['status']) > 1]
print('Stub und zugleich anders registriert (Arität pruefen):', len(both), ', '.join(sorted(both)[:40]))
