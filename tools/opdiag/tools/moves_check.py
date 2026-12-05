"""The movement graphs: every state a CfgMoves* class names (connectTo[], interpolateTo[], equivalentTo, the actions
classes' fields) is looked for among that CfgMoves* class's States - BIN/config.cpp and every AddOns config merged.

    python moves_check.py [game folder]      -> <game>/_reports/moves_check.txt

A name with no state: the engine finds no such move (a unit asked to go there stays or snaps).  The config is read
by a small tokenizer (classes, name = value; name[] = {...}); #define'd names are not expanded (reported as such).
"""
import os
import re
import sys
from collections import defaultdict

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from data_refs_check import pbo_list, pbo_read  # noqa: E402

GAME = sys.argv[1] if len(sys.argv) > 1 else 'G:/CWA-OLI'
TOK = re.compile(r'"(?:[^"]|"")*"|-?[0-9]+\.?[0-9]*(?:e[-+]?[0-9]+)?(?![A-Za-z_0-9])|[0-9]*[A-Za-z_][A-Za-z_0-9]*|\[\]|[{}=;:,]|\S', re.I)


def strip(text):
    text = re.sub(r'/\*.*?\*/', ' ', text, flags=re.S)
    out = []
    for line in text.splitlines():
        if line.lstrip().startswith('#'):
            continue
        i, q = 0, False
        while i < len(line):                      # cut // comments outside strings
            c = line[i]
            if c == '"':
                q = not q
            elif not q and line.startswith('//', i):
                line = line[:i]
                break
            i += 1
        out.append(line)
    return '\n'.join(out)


def parse(text, src, tree):
    """tree: path tuple (lowercase) -> {'_fields': {name: value or list}, '_src': src, '_base': base}"""
    toks = TOK.findall(strip(text))
    stack = [()]
    i = 0
    while i < len(toks):
        t = toks[i]
        if t.lower() == 'enum' and i + 1 < len(toks) and toks[i + 1] == '{':   # enum { ... }; - not a class
            depth, i = 1, i + 2
            while i < len(toks) and depth:
                depth += (toks[i] == '{') - (toks[i] == '}')
                i += 1
            continue
        if t.lower() == 'class' and i + 1 < len(toks):
            name = toks[i + 1]
            j = i + 2
            base = None
            if j < len(toks) and toks[j] == ':':
                base = toks[j + 1]
                j += 2
            if j < len(toks) and toks[j] == '{':
                path = stack[-1] + (name.lower(),)
                node = tree.setdefault(path, {'_fields': {}, '_src': src, '_base': None, '_name': name})
                if base:
                    node['_base'] = base.lower()
                stack.append(path)
                i = j + 1
                continue
            path = stack[-1] + (name.lower(),)                      # forward declaration: the name exists
            tree.setdefault(path, {'_fields': {}, '_src': src, '_base': None, '_name': name, '_fwd': True})
            i = j + 1 if j < len(toks) and toks[j] == ';' else j
            continue
        if t == '}':
            if len(stack) > 1:
                stack.pop()
            i += 1
            if i < len(toks) and toks[i] == ';':
                i += 1
            continue
        if re.match(r'[A-Za-z_]', t) and i + 1 < len(toks) and toks[i + 1] in ('=', '[]'):
            name = t.lower()
            j = i + 1
            arr = toks[j] == '[]'
            if arr:
                j += 1
            j += 1                                   # '='
            if j < len(toks) and toks[j] == '{':            # (an array written without [] too)
                depth, vals = 1, []
                j += 1
                while j < len(toks) and depth:
                    if toks[j] == '{':
                        depth += 1
                    elif toks[j] == '}':
                        depth -= 1
                    elif toks[j] != ',':
                        vals.append(toks[j])
                    j += 1
                tree.setdefault(stack[-1], {'_fields': {}, '_src': src, '_base': None, '_name': ''})['_fields'][name] = vals
            else:
                v = toks[j] if j < len(toks) else ''
                tree.setdefault(stack[-1], {'_fields': {}, '_src': src, '_base': None, '_name': ''})['_fields'][name] = v
                j += 1
            i = j
            continue
        i += 1


def unq(v):
    return v[1:-1].replace('""', '"') if v.startswith('"') else v


def main():
    tree = {}
    parse(open(os.path.join(GAME, 'BIN', 'config.cpp'), encoding='latin-1').read(), 'BIN/config.cpp', tree)
    for f in sorted(os.listdir(os.path.join(GAME, 'AddOns'))):
        if f.lower().endswith('.pbo'):
            d = pbo_read(os.path.join(GAME, 'AddOns', f), 'config.cpp')
            if d:
                parse(d.decode('latin-1'), 'AddOns/' + f, tree)
    roots = sorted({p[0] for p in tree if p and p[0].startswith('cfgmoves')})
    problems = []
    checked = 0
    toplevel = {p[0] for p in tree if len(p) == 1}

    def chain(root):                                  # the root and every CfgMoves* class it inherits from
        out, r = [], root
        while r and r not in out:
            out.append(r)
            r = tree.get((r,), {}).get('_base')
        return out

    for root in roots:
        ch = chain(root)
        states = {p[2] for p in tree if len(p) == 3 and p[0] in ch and p[1] == 'states'}
        actions = {p[2] for p in tree if len(p) == 3 and p[0] in ch and p[1] == 'actions'} | toplevel
        outer = {p[1] for p in tree if len(p) == 2 and p[0] in ch}      # bases are looked up in the enclosing scopes
        for p, node in tree.items():
            if len(p) == 3 and p[0] == root and p[1] == 'states' and not node.get('_fwd'):
                f = node['_fields']
                for key in ('connectto', 'interpolateto', 'connectfrom'):
                    vals = f.get(key)
                    if isinstance(vals, list):
                        for k in range(0, len(vals), 2):
                            n = unq(vals[k]).lower()
                            checked += 1
                            if n and n not in states:
                                problems.append((root, node['_src'], node['_name'], key, unq(vals[k])))
                for key in ('equivalentto',):
                    v = f.get(key)
                    if isinstance(v, str) and v:
                        n = unq(v).lower()
                        checked += 1
                        if n and n not in states:
                            problems.append((root, node['_src'], node['_name'], key, unq(v)))
                v = f.get('actions')
                if isinstance(v, str) and v:
                    checked += 1
                    if unq(v).lower() not in actions:
                        problems.append((root, node['_src'], node['_name'], 'actions', unq(v)))
                if node['_base'] and node['_base'] not in states and node['_base'] not in toplevel and node['_base'] not in outer:
                    problems.append((root, node['_src'], node['_name'], 'base class', node['_base']))
            if len(p) == 3 and p[0] == root and p[1] == 'actions' and not node.get('_fwd'):
                for key, v in node['_fields'].items():
                    if isinstance(v, str) and v.startswith('"') and key not in ('upDegree', 'updegree', 'turnspeed', 'limitfast'):
                        n = unq(v).lower()
                        if n and not re.fullmatch(r'[-0-9.e]+', n):
                            checked += 1
                            if n not in states:
                                problems.append((root, node['_src'], 'Actions.' + node['_name'], key, unq(v)))
                if node['_base'] and node['_base'] not in actions and node['_base'] not in outer:
                    problems.append((root, node['_src'], 'Actions.' + node['_name'], 'base class', node['_base']))
    out = os.path.join(GAME, '_reports', 'moves_check.txt')
    with open(out, 'w', encoding='utf-8') as o:
        o.write('%d references checked in %s; %d point at nothing\n\n' % (checked, ', '.join(roots), len(problems)))
        by = defaultdict(list)
        for r in problems:
            by[(r[0], r[1])].append(r)
        for (root, src), rows in sorted(by.items()):
            o.write('== %s (%s): %d\n' % (root, src, len(rows)))
            for _, _, cls, key, name in rows[:60]:
                o.write('   %-34s %-14s -> %s\n' % (cls, key, name))
    print(checked, 'references,', len(problems), 'dangling ->', out)


if __name__ == '__main__':
    main()
