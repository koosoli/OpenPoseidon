"""move_graph.py (Claude, 24 Nov 2026; debug idea 15): draw the game's CfgMoves* graphs as one self-contained HTML
page (states grouped by posture, cut and blended edges with their costs, entry points, unreachable states and dead
ends marked) plus a text summary of the problems; Graphviz .dot files with --dot. Offline, read-only.

    python move_graph.py [--cls CfgMovesMC ...] [--out <file.html>] [--dot] [--game <folder>] [--list N]

  --cls    only these classes (default: every CfgMoves* class with States; classes whose graph is the same as an
           earlier one's are folded into it - e.g. the 30 Chaos Bleeds weapon variants)
  --out    the page (default <game>\\_mw\\move_graph.html); --dot also writes <out stem>_<class>.dot next to it
  --list   how many names to print per problem in the text summary (default 25)

The graph is the engine's (moves_data.MoveGraph = MotionType::Load): Interpolations groups, transitions*,
connectTo/From (cut: the move plays to its end, then the next starts), interpolateTo/From/With (blend: the next
move fades in at once), connectAs, transitionsDisabled. Entry points: every state an action map names (Actions
classes, as ActionMap reads them, inherited), CfgVehicleActions, and variantsPlayer/variantsAI. The engine path-finds
from the current state to the one asked for; with no path the unit stays where it is (Man::SetMoveQueue).

Problems (text summary; ERROR exits 1):
  ERROR  a state's RTM file is not found (the man is drawn in the bind pose), speed = 0 on a looped move
  WARN   unreachable: no path from any entry point (only switchMove / playMove can start it)
         dead end: not terminal and no edge out (a unit that gets there stays for good)
         cannot die: its action map's die move has no path from it (a man killed there does not fall; states
         reachable from a CfgVehicleActions entry are left out - crew deaths are the vehicle's)
         a name in an edge / transition that is no state (moves_check.py lists these too)
  info   isolated: unreachable with no edge in or out - a base class, or a state that is there only so the
         engine loads its action map (the creatures' *_Map* stance states); not counted as unreachable / dead end
         no die action on a state whose map has other actions
Entry points come only from the action maps some state uses (the engine loads no other).
"""
import argparse
import collections
import html
import math
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import moves_data as md  # noqa: E402

POSTURE_ORDER = ['Stand', 'Combat', 'Crouch', 'Lying', 'Weapon', 'NoWeapon', 'LyingNoWeapon', 'Civil', 'HandGunStand',
                 'HandGunCrouch', 'HandGunLying', 'HandGun', 'Binoc', 'BinocStand', 'BinocLying', 'Swim', 'Ladder',
                 'Vehicle', 'Effect', 'Dying', 'Dead', 'Other']


def analyse(g, files):
    """-> dict of problem lists for one MoveGraph"""
    states = sorted(g.state_paths, key=lambda s: g.display[s].lower())
    D = g.display
    terminal = {s for s in states if md.num(g.field(s, 'terminal', '0')) != 0}
    entries = set(g.entry)
    reach = g.reach(entries)
    vehicle = g.reach({s for s, why in g.entry.items() if any(w.startswith('vehicle') for w in why)})
    bases = set()
    for s, path in g.state_paths.items():
        b = (g.cfg.tree[path]['_base'] or '').lower()
        if b in g.state_paths and b != s:
            bases.add(b)
    isolated = {s for s in states if not g.out[s] and not g.inn[s] and s not in reach}
    p = collections.OrderedDict()
    p['missing file'] = []
    p['speed 0'] = []
    p['unreachable'] = [D[s] for s in states if s not in reach and s not in isolated]
    p['dead end'] = [D[s] for s in states if not g.out[s] and s not in terminal and s not in isolated]
    p['cannot die'] = []
    p['bad reference'] = ['%s %s -> %s' % r for r in g.bad_refs]
    p['isolated'] = [D[s] + (' (a base class)' if s in bases else '') for s in states if s in isolated]
    p['no die action'] = []
    reach_cache = {}
    for s in states:
        f = g.file(s)
        if f and not files.exists(md.anim_path(f)):
            p['missing file'].append('%s (%s)' % (D[s], f))
        if md.num(g.field(s, 'speed', '0.5'), 0.5) == 0 and md.num(g.field(s, 'looped', '1'), 1):
            p['speed 0'].append(D[s])
        if s in terminal or s in isolated or s in vehicle:     # (a crew member's death is the vehicle's business)
            continue
        m = g.maps.get(g.actions_of(s))
        if m is None:
            m = g.action_map(g.actions_of(s))
        die = m.get('die')
        if die:
            if die != s:
                if s not in reach_cache:
                    reach_cache[s] = g.reach({s})
                if die not in reach_cache[s]:
                    p['cannot die'].append('%s (die = %s)' % (D[s], D[die]))
        elif any(k in m for k in ('stop', 'default')):
            p['no die action'].append(D[s])
    return p, terminal, reach


SEV = {'missing file': 'ERROR', 'speed 0': 'ERROR', 'unreachable': 'WARN', 'dead end': 'WARN', 'cannot die': 'WARN',
       'bad reference': 'WARN', 'isolated': 'info', 'no die action': 'info'}


def graph_sig(g):
    return (frozenset(g.state_paths), frozenset((a, b, e[0], round(e[1], 3)) for (a, b), e in g.edges.items()))


def esc(s):
    return html.escape(str(s), quote=True)


def anchor(cls, s):
    return 'c-%s-%s' % (cls, s.replace(' ', '_'))


def posture_svg(g, groups):
    """an overview: postures as circles, edge counts between them (cut solid, blend dashed)"""
    names = [n for n in POSTURE_ORDER if n in groups] + sorted(n for n in groups if n not in POSTURE_ORDER)
    n = len(names)
    W = H = 560
    cx = cy = W / 2
    rad = W / 2 - 70
    pos = {nm: (cx + rad * math.cos(2 * math.pi * i / n - math.pi / 2), cy + rad * math.sin(2 * math.pi * i / n - math.pi / 2))
           for i, nm in enumerate(names)}
    post = {s: g.posture(s) for s in g.state_paths}
    cnt = collections.Counter()
    for (a, b), e in g.edges.items():
        pa, pb = post[a], post[b]
        if pa != pb:
            cnt[(min(pa, pb), max(pa, pb), e[0])] += 1
    out = ['<svg viewBox="0 0 %d %d" class="ov" role="img" aria-label="posture overview">' % (W, H)]
    mx = max(cnt.values()) if cnt else 1
    for (pa, pb, kind), c in sorted(cnt.items()):
        (x1, y1), (x2, y2) = pos[pa], pos[pb]
        off = 4 if kind == 'cut' else -4
        dx, dy = y2 - y1, x1 - x2
        ln = math.hypot(dx, dy) or 1
        ox, oy = off * dx / ln, off * dy / ln
        out.append('<line x1="%.0f" y1="%.0f" x2="%.0f" y2="%.0f" class="%s" stroke-width="%.1f"><title>%s - %s: %d %s '
                   'edge(s)</title></line>' % (x1 + ox, y1 + oy, x2 + ox, y2 + oy, 'cut' if kind == 'cut' else 'blend',
                                              0.8 + 4 * c / mx, esc(pa), esc(pb), c, kind))
    for nm in names:
        x, y = pos[nm]
        k = len(groups[nm])
        r = 10 + 2.2 * math.sqrt(k)
        out.append('<a href="#%s"><circle cx="%.0f" cy="%.0f" r="%.0f" class="pnode"/><text x="%.0f" y="%.0f" '
                   'class="plabel">%s</text><text x="%.0f" y="%.0f" class="pcount">%d</text></a>' % (
                       esc(groups[nm][0][1]), x, y, r, x, y - r - 5, esc(nm), x, y + 4, k))
    out.append('</svg>')
    return '\n'.join(out)


def class_html(g, probs, terminal, reach, same_as, cid):
    post = collections.defaultdict(list)
    for s in sorted(g.state_paths, key=lambda s: g.display[s].lower()):
        post[g.posture(s)].append((s, anchor(cid, s)))
    order = [n for n in POSTURE_ORDER if n in post] + sorted(n for n in post if n not in POSTURE_ORDER)
    bad = {}
    for k, lst in probs.items():
        for item in lst:
            bad.setdefault(item.split(' ')[0].lower(), []).append(k)
    kinds = collections.Counter(e[0] for e in g.edges.values())
    h = ['<section class="cls" id="cls-%s"><h2>%s</h2>' % (esc(cid), esc(g.name))]
    if same_as:
        h.append('<p class="same">Same graph (states and edges) as: %s</p>' % esc(', '.join(same_as)))
    h.append('<p class="stats">%d states, %d cut edges, %d blended edges, %d entry points, %d terminal.</p>' % (
        len(g.state_paths), kinds['cut'], kinds['blend'], len(g.entry), len(terminal)))
    h.append('<ul class="probs">')
    for k, lst in probs.items():
        sev = SEV[k]
        h.append('<li class="%s"><b>%s</b> %s: %d%s</li>' % (sev.lower(), sev, esc(k), len(lst),
                                                            (' - ' + ', '.join(link_list(g, cid, lst[:40])) +
                                                             (' ...' if len(lst) > 40 else '')) if lst else ''))
    h.append('</ul>')
    h.append('<div class="ovwrap">%s<p class="hint">Postures (the state\'s action map upDegree) and how many edges '
             'join them: solid = cut, dashed = blended. Click a posture to jump to its states.</p></div>' %
             posture_svg(g, post))
    for nm in order:
        h.append('<h3 id="%s-g-%s">%s <span class="n">(%d)</span></h3><div class="grid">' % (
            esc(cid), esc(nm), esc(nm), len(post[nm])))
        for s, aid in post[nm]:
            flags = bad.get(s, [])
            cls = ['card']
            if 'isolated' in flags:
                cls.append('isolated')
            elif s not in reach:
                cls.append('unreach')
            if 'dead end' in flags:
                cls.append('deadend')
            if s in g.entry:
                cls.append('entry')
            f = g.file(s)
            rate = g.rate(s)
            spd = 'held' if rate is None else ('%.2f s' % (1 / rate) if rate else 'speed 0')
            tags = []
            if s in g.entry:
                tags.append('<span class="tag e" title="%s">entry</span>' % esc('; '.join(sorted(g.entry[s])[:12])))
            if s in terminal:
                tags.append('<span class="tag t">terminal</span>')
            for fl in flags:
                tags.append('<span class="tag b">%s</span>' % esc(fl))
            outs = sorted(g.out[s], key=lambda t: (g.edges[(s, t)][0], g.display[t].lower()))
            links = []
            for t in outs:
                kind, cost, origin = g.edges[(s, t)]
                links.append('<a class="%s" href="#%s" title="%s">%s <i>%g</i></a>' % (
                    kind, anchor(cid, t), esc(origin), esc(g.display[t]), cost))
            ins = sorted(g.inn[s], key=lambda t: g.display[t].lower())
            h.append('<div class="%s" id="%s"><div class="hd"><b>%s</b> %s</div>'
                     '<div class="meta">%s | %s%s | actions %s</div>'
                     '<div class="out">%s</div><details><summary>from %d</summary>%s</details></div>' % (
                         ' '.join(cls), aid, esc(g.display[s]), ' '.join(tags), esc(f or '(no file)'), spd,
                         ', looped' if md.num(g.field(s, 'looped', '1'), 1) else '', esc(g.actions_of(s) or '-'),
                         ' '.join(links) or '<span class="none">no way out</span>', len(ins),
                         ' '.join('<a class="%s" href="#%s">%s</a>' % (g.edges[(t, s)][0], anchor(cid, t),
                                                                      esc(g.display[t])) for t in ins)))
        h.append('</div>')
    h.append('</section>')
    return '\n'.join(h)


def link_list(g, cid, items):
    out = []
    for it in items:
        s = it.split(' ')[0].lower()
        if s in g.state_paths:
            out.append('<a href="#%s">%s</a>%s' % (anchor(cid, s), esc(g.display[s]), esc(it[len(s):])))
        else:
            out.append(esc(it))
    return out


CSS = """
:root{--bg:#fbfbf9;--fg:#1d1d1b;--mut:#6b6b66;--card:#fff;--line:#d9d8d2;--cut:#2a5db0;--blend:#8a5a00;
--bad:#c62828;--badbg:#fdecea;--warn:#a15c00;--warnbg:#fff4e0;--ent:#1b7f3b;--entbg:#e7f5ec;--node:#eef1f7}
@media (prefers-color-scheme:dark){:root{--bg:#161615;--fg:#e8e6df;--mut:#9a988f;--card:#1f1f1d;--line:#3a3935;
--cut:#7fa7ee;--blend:#e0a84a;--bad:#ff7b72;--badbg:#3a1d1b;--warn:#f0b35a;--warnbg:#33270f;--ent:#6fd391;
--entbg:#15301f;--node:#262a33}}
*{box-sizing:border-box}body{margin:0;background:var(--bg);color:var(--fg);font:14px/1.45 system-ui,Segoe UI,sans-serif}
header{position:sticky;top:0;background:var(--bg);border-bottom:1px solid var(--line);padding:10px 16px;z-index:2}
header h1{font-size:18px;margin:0 0 6px}header nav a{margin-right:10px;white-space:nowrap}
input{padding:5px 8px;border:1px solid var(--line);border-radius:6px;background:var(--card);color:var(--fg);width:min(320px,100%)}
main{padding:0 16px 40px;max-width:1500px;margin:auto}a{color:var(--cut);text-decoration:none}
.cls{border-top:2px solid var(--line);margin-top:24px}h2{margin:14px 0 4px}h3{margin:18px 0 6px;font-size:15px}
.n,.hint,.stats,.same{color:var(--mut)}.probs{padding-left:18px}.probs li{margin:2px 0}
.error b{color:var(--bad)}.warn b{color:var(--warn)}.info b{color:var(--mut)}
.ovwrap{display:flex;gap:16px;align-items:center;flex-wrap:wrap}.ov{width:min(560px,100%);height:auto}
.ov line.cut{stroke:var(--cut);opacity:.55}.ov line.blend{stroke:var(--blend);stroke-dasharray:5 4;opacity:.55}
.pnode{fill:var(--node);stroke:var(--mut)}.plabel{font-size:12px;text-anchor:middle;fill:var(--fg)}
.pcount{font-size:11px;text-anchor:middle;fill:var(--mut)}
.grid{display:grid;grid-template-columns:repeat(auto-fill,minmax(330px,1fr));gap:8px}
.card{background:var(--card);border:1px solid var(--line);border-radius:8px;padding:6px 8px;font-size:12.5px}
.card.entry{border-left:4px solid var(--ent)}.card.unreach{background:var(--badbg);border-color:var(--bad)}
.card.deadend{background:var(--warnbg)}.card.isolated{opacity:.6;border-style:dashed}
.card:target{outline:3px solid var(--cut)}
.hd b{font-size:13.5px}.meta{color:var(--mut);word-break:break-all}.out{margin-top:3px}
.out a,details a{display:inline-block;margin:1px 3px 1px 0;padding:0 4px;border-radius:4px}
a.cut{border:1px solid var(--cut)}a.blend{border:1px dashed var(--blend);color:var(--blend)}
a i{color:var(--mut);font-style:normal;font-size:11px}.none{color:var(--bad)}
.tag{font-size:11px;padding:0 5px;border-radius:9px;margin-left:3px}.tag.e{background:var(--entbg);color:var(--ent)}
.tag.t{background:var(--node)}.tag.b{background:var(--badbg);color:var(--bad)}
details summary{cursor:pointer;color:var(--mut);font-size:11.5px}.legend span{margin-right:12px}
"""

JS = """
const q=document.getElementById('q');
q.addEventListener('input',()=>{const v=q.value.trim().toLowerCase();
document.querySelectorAll('.card').forEach(c=>{c.style.display=!v||c.id.toLowerCase().includes(v)?'':'none'});});
"""


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0], formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--cls', nargs='*')
    ap.add_argument('--out')
    ap.add_argument('--dot', action='store_true')
    ap.add_argument('--game', default=md.GAME)
    ap.add_argument('--list', type=int, default=25)
    a = ap.parse_args()
    cfg = md.Config(a.game)
    files = md.GameFiles(a.game)
    roots = cfg.moves_classes()
    if a.cls:
        want = {c.lower() for c in a.cls}
        roots = [r for r in roots if r in want]
        if not roots:
            sys.exit('no such CfgMoves class: %s (have: %s)' % (' '.join(a.cls), ', '.join(cfg.moves_classes())))
    out = a.out or os.path.join(a.game, '_mw', 'move_graph.html')
    os.makedirs(os.path.dirname(os.path.abspath(out)), exist_ok=True)
    graphs, sigs, folded = [], {}, collections.defaultdict(list)
    for r in roots:
        g = md.MoveGraph(cfg, r)
        sg = graph_sig(g)
        if sg in sigs:
            folded[sigs[sg]].append(g)
            continue
        sigs[sg] = r
        graphs.append(g)
    errors = 0
    body = []
    nav = []
    for g in graphs:
        probs, terminal, reach = analyse(g, files)
        others = folded.get(g.root, [])
        for o in others:                                    # same graph: their files may still differ
            op, _, _ = analyse(o, files)
            for k in ('missing file', 'speed 0'):
                probs[k] += ['%s [%s]' % (x, o.name) for x in op[k] if x not in probs[k]]
        print('== %s: %d states, %d edges, %d entry points%s' % (
            g.name, len(g.state_paths), len(g.edges), len(g.entry),
            ('; same graph: ' + ', '.join(o.name for o in others)) if others else ''))
        for k, lst in probs.items():
            if lst:
                print('   %-5s %-14s %4d  %s%s' % (SEV[k], k, len(lst), ', '.join(lst[:a.list]),
                                                  ' ...' if len(lst) > a.list else ''))
                if SEV[k] == 'ERROR':
                    errors += len(lst)
        cid = g.root
        nav.append('<a href="#cls-%s">%s</a>' % (esc(cid), esc(g.name)))
        body.append(class_html(g, probs, terminal, reach, [o.name for o in others], cid))
        if a.dot:
            write_dot(g, terminal, reach, os.path.splitext(out)[0] + '_' + g.name + '.dot')
    page = ('<!doctype html><html lang="en"><head><meta charset="utf-8"><meta name="viewport" '
            'content="width=device-width,initial-scale=1"><title>Move Graphs</title><style>%s</style></head><body>'
            '<header><h1>Open Malprave move graphs</h1><nav>%s</nav><p class="legend"><input id="q" '
            'placeholder="filter states by name" aria-label="filter states"> <span><a class="cut">cut</a> plays to '
            'the end, then switches</span><span><a class="blend">blend</a> fades in at once</span><span>green edge = '
            'entry point</span><span>red card = unreachable</span><span>amber = dead end</span><span>faded, dashed = '
            'isolated</span> numbers = cost'
            '</p></header><main>%s</main><script>%s</script></body></html>') % (CSS, ' '.join(nav), '\n'.join(body), JS)
    with open(out, 'w', encoding='utf-8') as f:
        f.write(page)
    print('\n%d class(es) drawn (%d folded as the same graph) -> %s (%d KB)' % (
        len(graphs), sum(len(v) for v in folded.values()), out, os.path.getsize(out) // 1024))
    sys.exit(1 if errors else 0)


def write_dot(g, terminal, reach, path):
    def q(s):
        return '"' + s.replace('"', '\\"') + '"'
    post = collections.defaultdict(list)
    for s in g.state_paths:
        post[g.posture(s)].append(s)
    lines = ['digraph %s {' % q(g.name), '  rankdir=LR; node [shape=box, fontsize=10]; edge [fontsize=8];']
    for i, (nm, ss) in enumerate(sorted(post.items())):
        lines.append('  subgraph cluster_%d { label=%s;' % (i, q(nm)))
        for s in sorted(ss):
            attr = []
            if not g.out[s] and not g.inn[s] and s not in reach:
                attr += ['style=dashed', 'color=grey', 'fontcolor=grey']      # isolated
            elif s not in reach:
                attr += ['style=filled', 'fillcolor="#f4b4b0"']
            elif not g.out[s] and s not in terminal:
                attr += ['style=filled', 'fillcolor="#ffe0a3"']
            if s in g.entry:
                attr.append('penwidth=2.5, color="#1b7f3b"')
            if s in terminal:
                attr.append('shape=doubleoctagon')
            lines.append('    %s [%s];' % (q(g.display[s]), ', '.join(attr)))
        lines.append('  }')
    for (a, b), (kind, cost, origin) in sorted(g.edges.items()):
        lines.append('  %s -> %s [label="%g"%s];' % (q(g.display[a]), q(g.display[b]), cost,
                                                    ', style=dashed, color="#8a5a00"' if kind == 'blend' else ''))
    lines.append('}')
    with open(path, 'w', encoding='utf-8') as f:
        f.write('\n'.join(lines) + '\n')


if __name__ == '__main__':
    main()
