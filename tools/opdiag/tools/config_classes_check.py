"""Class names the config uses, looked for: every base class (in its enclosing scopes), CfgVehicles crew / weapons[] /
magazines[], CfgWeapons ammo / magazines[] / muzzles[], over BIN/config.cpp and every AddOns config merged.

    python config_classes_check.py [game folder]      -> <game>/_reports/config_classes.txt

Uses moves_check.py's tokenizer.  A missing base: the class does not load as written; a missing weapon / magazine /
ammo / crew: the unit or vehicle comes without it, or the engine reports it on spawn.
"""
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from data_refs_check import pbo_read  # noqa: E402
from moves_check import parse, unq  # noqa: E402

GAME = sys.argv[1] if len(sys.argv) > 1 else 'G:/CWA-OLI'


def main():
    tree = {}
    parse(open(os.path.join(GAME, 'BIN', 'config.cpp'), encoding='latin-1').read(), 'BIN/config.cpp', tree)
    for f in sorted(os.listdir(os.path.join(GAME, 'AddOns'))):
        if f.lower().endswith('.pbo'):
            d = pbo_read(os.path.join(GAME, 'AddOns', f), 'config.cpp')
            if d:
                parse(d.decode('latin-1'), 'AddOns/' + f, tree)
    children = {}
    for p in tree:
        children.setdefault(p[:-1], set()).add(p[-1] if p else '')
    problems = []

    def resolve(scope, name):
        """the path a name means from scope: the scope, its bases' members, then the enclosing scopes"""
        while True:
            seen, sc = set(), scope
            while sc is not None and sc not in seen:
                seen.add(sc)
                if name in children.get(sc, ()):
                    return sc + (name,)
                b = tree.get(sc, {}).get('_base') if sc else None
                sc = resolve(sc[:-1], b) if b else None
            if not scope:
                return None
            scope = scope[:-1]

    def visible(scope, name):
        return resolve(scope, name) is not None

    # bases: looked up in the scope and every enclosing one
    for p, node in tree.items():
        b = node.get('_base')
        if not b:
            continue
        found = visible(p[:-1], b)
        if not found:
            problems.append(('base', node['_src'], '.'.join(p), b))

    def names(cfg):
        return children.get((cfg,), set())

    weapons, ammo, vehicles = names('cfgweapons'), names('cfgammo'), names('cfgvehicles')

    def fields(path):
        """the class's fields with its bases' (its own first)"""
        out, seen = {}, set()
        while path in tree and path not in seen:
            seen.add(path)
            for k, v in tree[path]['_fields'].items():
                out.setdefault(k, v)
            b = tree[path].get('_base')
            if not b:
                break
            scope = path[:-1]
            nxt = None
            while True:
                if scope + (b,) in tree:
                    nxt = scope + (b,)
                    break
                if not scope:
                    break
                scope = scope[:-1]
            path = nxt
        return out

    for name in sorted(vehicles):
        p = ('cfgvehicles', name)
        if tree.get(p, {}).get('_fwd'):
            continue
        f = fields(p)
        for key, pool, label in (('weapons', weapons, 'weapon'), ('magazines', weapons, 'magazine')):
            v = f.get(key)
            if isinstance(v, list):
                for x in v:
                    n = unq(x).lower()
                    if n and n not in pool:
                        problems.append((label, tree[p]['_src'], 'CfgVehicles.' + name, unq(x)))
        c = f.get('crew')
        if isinstance(c, str) and unq(c) and unq(c).lower() not in vehicles:
            problems.append(('crew', tree[p]['_src'], 'CfgVehicles.' + name, unq(c)))
    for name in sorted(weapons):
        p = ('cfgweapons', name)
        if tree.get(p, {}).get('_fwd'):
            continue
        f = fields(p)
        a = f.get('ammo')
        if isinstance(a, str) and unq(a) and unq(a).lower() not in ammo:
            problems.append(('ammo', tree[p]['_src'], 'CfgWeapons.' + name, unq(a)))
        for key in ('magazines', 'muzzles'):
            v = f.get(key)
            if isinstance(v, list):
                for x in v:
                    n = unq(x).lower()
                    if n and n != 'this' and n not in weapons and (key == 'magazines' or (p + (n,)) not in tree):
                        problems.append((key[:-1], tree[p]['_src'], 'CfgWeapons.' + name, unq(x)))
    out = os.path.join(GAME, '_reports', 'config_classes.txt')
    with open(out, 'w', encoding='utf-8') as o:
        o.write('%d classes; %d names point at nothing\n\n' % (len(tree), len(problems)))
        for kind, src, where, name in sorted(problems):
            o.write('%-9s %-30s %-50s -> %s\n' % (kind, src, where, name))
    print(len(tree), 'classes,', len(problems), 'dangling ->', out)


if __name__ == '__main__':
    main()
