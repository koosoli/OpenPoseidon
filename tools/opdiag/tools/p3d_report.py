"""p3d_report.py (Claude, 24 Nov 2026; debug idea 13): reports on one OFP/CWA model (MLOD or ODOL 7, loose or in a
pbo) - LODs, named selections, bone weights, memory points, proxies, hit zones - and checks it as a soldier or vehicle.
Offline and read only; the checks are the ofp-knowledge skill's lists (character-models.md 9, vehicle-models.md 7).

    python p3d_report.py <model.p3d>                       (a loose file, MLOD or ODOL)
    python p3d_report.py <addon.pbo> "mc vojakw2.p3d"      (a model inside a pbo; the name or its file name)
    python p3d_report.py <addon.pbo>::o\\misc\\x.p3d         (the same, in one argument)
    python p3d_report.py --find T72.p3d                    (looked up in the game's DTA\\*.pbo and AddOns\\*.pbo)
    python p3d_report.py --find uh-60.p3d --kind vehicle --json > uh60.json
    options: --kind auto|man|vehicle|object (auto: a man when LOD 0 has the stock skeleton's bones - a "crew pose"
                    if it has no memory / geometry LOD; a vehicle when it has "pos ..." points or crew proxies)
             --json (machine output)   --all (every selection with point/face counts, every weight outlier)
             --game <dir> (for --find; default M:\\Claude\\Open-Malprave)

Exit code 1 if any ERROR (unreadable model, no visual LOD, a malformed proxy - the engine's "Bad proxy object
definition"), else 0. WARN = a checklist item missing (character-models.md 9 / vehicle-models.md 7) or something odd.

Readers reused, not rewritten: vehicles/odol_mlod.py (read_odol / read_mlod: LODs, selections with weights, props,
mass, bounding centre), tools/odol7.py (the ODOL proxy list), tools/pbo_config.py (lzss). ODOL positions are given
back in model space (bounding centre added, as write_mlod(uncenter=True) does).
"""
import argparse
import glob
import json
import os
import struct
import sys

import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
sys.path.insert(0, os.path.join(HERE, '..', 'vehicles'))
import odol7  # noqa: E402
import odol_mlod  # noqa: E402
import pbo_config  # noqa: E402

GAME = r'G:\CWA-OLI'

# engine Graphics/Rendering/Draw/SpecLods.hpp (the resolution of each special level)
SPECIAL = [(1e13, 'geometry'), (1e15, 'memory'), (2e15, 'landContact'), (3e15, 'roadway'), (4e15, 'paths'),
           (5e15, 'hitpoints'), (6e15, 'viewGeometry'), (7e15, 'fireGeometry'), (8e15, 'viewCargoGeometry'),
           (9e15, 'viewCargoFire (unused)'), (1e16, 'viewCommander'), (1.1e16, 'viewCommanderGeometry'),
           (1.2e16, 'viewCommanderFire (unused)'), (1.3e16, 'viewPilotGeometry'), (1.4e16, 'viewPilotFire (unused)'),
           (1.5e16, 'viewGunnerGeometry'), (1.6e16, 'viewGunnerFire'), (1000, 'view gunner'), (1100, 'view pilot'),
           (1200, 'view cargo'), (10000, 'shadow volume (not used by CWA)')]

# the 25-bone stock skeleton (every stock RTM; character-models.md 3)
SKELETON = ('pchodidlo lchodidlo pprsty lprsty lholen pholen pstehno lstehno pzadek lzadek bricho zebra hrudnik krk '
            'prameno lrameno hlava pbiceps lbiceps ploket lloket roura zbran pruka lruka').split()
MAN_REQUIRED_BONES = ['zbran', 'roura', 'lruka', 'pruka', 'hlava']  # SoldierOldSimProxy.cpp LOG_ERRORs
TURRET_PARTS = {'otocvez': ('osaveze', 'turret'), 'otochlaven': ('osahlavne', 'gun'),
                'otocvelitele': ('osavelitele', 'commander turret'),
                'otochlavenvelitele': ('osahlavnevelitele', 'commander gun')}


def lod_name(r):
    for v, n in SPECIAL:
        if abs(r - v) <= v * 1e-4:
            return n
    if r < 1000:
        return 'visual'
    return 'unknown (%g)' % r


def is_visual(r):
    """a drawn level: visual resolutions and the view gunner / pilot / cargo interiors (the specials are >= 1e13 -
    compared with room to spare: a float32 1e13 reads 9.99999e12)"""
    return r < 0.5e13 and lod_name(r) != 'shadow volume (not used by CWA)'


# ---------------------------------------------------------------- loading

def pbo_index(path):
    """[(name, method, orig, size, offset)] from a pbo's header only (layout as in pbo_names.py / pbo_config.entries)"""
    with open(path, 'rb') as fh:
        d = fh.read(8 << 20)
    i, ents = 0, []
    while True:
        e = d.index(b'\0', i)
        name = d[i:e].decode('latin-1')
        method, orig, res, ts, size = struct.unpack_from('<5I', d, e + 1)
        i = e + 21
        if name == '' and method == 0x56657273:  # 'Vers': the product entry's properties, ended by an empty string
            while True:
                e = d.index(b'\0', i)
                k = d[i:e]
                i = e + 1
                if not k:
                    break
            continue
        if name == '':
            break
        ents.append([name, method, orig, size, 0])
    off = i
    for en in ents:
        en[4] = off
        off += en[3]
    return ents


def pbo_read(path, want):
    """one entry's bytes; `want` = its full name or its file name (case-insensitive). Returns (name, bytes)."""
    w = want.lower().replace('/', '\\')
    ents = pbo_index(path)
    hits = [e for e in ents if e[0].lower() == w] or [e for e in ents if os.path.basename(e[0]).lower() == w]
    if not hits:
        raise SystemExit('ERROR: %s not in %s' % (want, path))
    name, method, orig, size, off = hits[0]
    with open(path, 'rb') as fh:
        fh.seek(off)
        blob = fh.read(size)
    if method == 0x43707273 or (orig and orig != size):
        blob = pbo_config.lzss(blob, orig)
    return name, blob


def find_in_game(game, want):
    w = os.path.basename(want).lower()
    hits = []
    for pat in ('DTA\\*.pbo', 'AddOns\\*.pbo', 'Res\\AddOns\\*.pbo'):
        for p in sorted(glob.glob(os.path.join(game, pat))):
            try:
                ents = pbo_index(p)
            except Exception:
                continue
            for e in ents:
                if os.path.basename(e[0]).lower() == w or e[0].lower() == want.lower():
                    hits.append((p, e[0]))
    return hits


def load(data):
    """(format, model dict as odol_mlod gives it, per-LOD proxy lists (ODOL) or None)"""
    if data[:4] == b'ODOL':
        m = odol_mlod.read_odol(data)
        s = odol7.S(bytes(data))
        s.raw(4)
        s.i()
        n = s.i()
        proxies = [odol7.shape(s)['proxies'] for _ in range(n)]
        return 'ODOL 7', m, proxies
    if data[:4] == b'MLOD':
        m = odol_mlod.read_mlod(bytes(data))
        m['bcenter'] = np.zeros(3)
        return 'MLOD', m, None
    raise ValueError('not an ODOL or MLOD model (magic %r)' % bytes(data[:4]))


# ---------------------------------------------------------------- analysis

class Report:
    def __init__(self):
        self.findings = []

    def add(self, level, msg):
        self.findings.append({'level': level, 'msg': msg})


def sel_lookup(L):
    return {k.lower(): k for k in L['sels']}


def uniq_points(L, vidx):
    if not len(vidx):
        return np.zeros((0, 3))
    return np.unique(np.round(L['pos'][vidx], 4), axis=0)


def weights_of(vidx, w):
    return (w.astype(float) / 255.0) if len(w) else np.ones(len(vidx))


def analyse(m, proxies, kind_arg, rep, show_all):
    lods, res, bc = m['lods'], m['res'], m['bcenter']
    out = {'lods': [], 'weights': [], 'memory_points': [], 'proxies': [], 'hitpoints': []}
    by_name = {}
    for i, (L, r) in enumerate(zip(lods, res)):
        nm = lod_name(r)
        if nm != 'visual':
            if nm in by_name:
                rep.add('WARN', 'two LODs with resolution %g (%s): LOD %d and LOD %d' % (r, nm, by_name[nm], i))
            by_name.setdefault(nm, i)
        sels = {k: {'points': int(len(uniq_points(L, v))), 'vertices': int(len(v)), 'faces': int(len(f))}
                for k, (v, w, f) in sorted(L['sels'].items(), key=lambda kv: kv[0].lower())}
        out['lods'].append({'index': i, 'resolution': float(r), 'name': nm, 'points': int(len(L['pos'])),
                            'faces': int(len(L['faces'])), 'props': L['props'], 'selections': sels})
    for i, L in enumerate(lods):
        for k, v in L['props']:
            if k != k.strip() or v != v.strip():
                # (om_t62 t62.p3d has "lodnoshadow ": ShapeSetup.cpp #Property# only lowercases, Shape::FindProperty
                #  compares exactly - so that LOD is not "lodnoshadow" to the engine)
                # (stock ODOLs have it too - jeep.p3d "class ", trees "dammage " - INFO there: shipped as it is)
                rep.add('INFO' if proxies is not None else 'WARN',
                        'LOD %g: property "%s"="%s" has spaces round its name or value - the engine looks '
                        'properties up by exact (lowercased) name, so it does not count' % (res[i], k, v))
    visual = [i for i, r in enumerate(res) if is_visual(r)]
    if not visual:
        rep.add('ERROR', 'no visual LOD (every resolution is a special one)')
        return out, 'object'

    # ---- kind
    L0 = lods[visual[0]]
    names0 = sel_lookup(L0)
    nbones = sum(1 for b in SKELETON if b in names0)
    kind = kind_arg
    if kind == 'auto':
        # a vehicle: get-in points or a crew proxy (barrels, houses and ammo stores have memory + geometry too)
        mem = mem_names(lods, by_name)
        crew = any(k.startswith('proxy:') and any(c in k for c in ('driver', 'pilot', 'gunner', 'commander', 'cargo'))
                   for i in visual for k in sel_lookup(lods[i]))
        kind = 'man' if nbones >= 12 else ('vehicle' if crew or any(k.startswith('pos ') for k in mem) else 'object')
        if kind == 'man' and 'memory' not in by_name and 'geometry' not in by_name:
            # a posed crew man drawn as a vehicle's proxy (stock t55driver.p3d, busdriver.p3d: visual LODs only)
            kind = 'crew pose'
            rep.add('INFO', 'a man\'s bones but no memory / geometry LOD: a posed crew proxy model, no soldier '
                    'checklist (--kind man to force it)')

    # ---- weights (visual and view LODs)
    for i in visual:
        L, r = lods[i], res[i]
        npos = len(L['pos'])
        if kind in ('man', 'crew pose'):
            bones = [L['sels'][k] for k in (sel_lookup(L).get(b) for b in SKELETON) if k]
            bone_names = [k for k in (sel_lookup(L).get(b) for b in SKELETON) if k]
        else:  # a vehicle has no skeleton: only selections with part weights are of interest
            bone_names = [k for k, (v, w, f) in L['sels'].items() if len(w) and np.any(w < 250)
                          and not k.lower().startswith('proxy:')]
            bones = [L['sels'][k] for k in bone_names]
        if not bones:
            continue
        cnt = np.zeros(npos, int)
        tot = np.zeros(npos)
        hist = {}
        for k, (v, w, f) in zip(bone_names, bones):
            ww = weights_of(v, w)
            np.add.at(cnt, v, 1)
            np.add.at(tot, v, ww)
            b = np.histogram(ww, bins=[0, 0.25, 0.5, 0.75, 0.985, 1.001])[0]
            hist[k] = {'vertices': int(len(v)), 'min': round(float(ww.min()), 3) if len(ww) else None,
                       '<.25': int(b[0]), '.25-.5': int(b[1]), '.5-.75': int(b[2]), '.75-.985': int(b[3]),
                       'full': int(b[4])}
        used = np.zeros(npos, bool)
        for f in L['faces']:
            used[f[2]] = True
        over4 = np.nonzero(cnt > 4)[0]
        nonone = np.nonzero((cnt > 0) & (np.abs(tot - 1) > 0.03))[0]
        unskinned = np.nonzero((cnt == 0) & used)[0]
        ent = {'lod': i, 'resolution': float(r), 'skinned': kind in ('man', 'crew pose'), 'bones': hist, 'vertices': npos,
               'max_bones_per_vertex': int(cnt.max()) if npos else 0,
               'over_4_bones': [int(x) for x in over4], 'sum_not_1': len(nonone),
               'sum_not_1_examples': [(int(x), round(float(tot[x]), 3)) for x in nonone[:200 if show_all else 8]],
               'unskinned_drawn_vertices': int(len(unskinned)),
               'part_weighted_vertices': int(np.sum(tot[cnt > 0] < 0.985) + np.sum(cnt > 1))}
        out['weights'].append(ent)
        if len(over4) and kind in ('man', 'crew pose'):
            # the share of a vertex's weight the engine throws away (a 5th bone replaces the smallest)
            ws = {x: [] for x in over4}
            for k, (v, w, f) in zip(bone_names, bones):
                ww = weights_of(v, w)
                for x, wx in zip(v, ww):
                    if x in ws:
                        ws[x].append(wx)
            lost = max(sum(sorted(a)[:-4]) / sum(a) for a in ws.values())
            ent['over_4_max_dropped_share'] = round(float(lost), 3)
            # (BISman.p3d has 5-bone crotch vertices losing up to 12 %: INFO; WARN when a quarter is lost)
            rep.add('WARN' if lost > 0.25 else 'INFO',
                    'LOD %g: %d vertices in more than 4 bones (the engine keeps the 4 biggest weights; up to %.0f %% '
                    'of a vertex\'s weight dropped)' % (r, len(over4), 100 * lost))
        if kind == 'man' and len(unskinned):
            rep.add('WARN', 'LOD %g: %d drawn vertices in no bone selection - they stay in the bind pose'
                    % (r, len(unskinned)))

    # ---- memory points, proxies, hit zones
    mi = by_name.get('memory')
    if mi is not None:
        L = lods[mi]
        for k, (v, w, f) in sorted(L['sels'].items(), key=lambda kv: kv[0].lower()):
            u = uniq_points(L, v)
            if k.lower().startswith('proxy:') or not len(u):
                continue
            ent = {'name': k, 'points': int(len(u)), 'pos': [round(float(x), 3) for x in u[0] + bc]}
            if len(u) > 1:  # (an axis, or a point set like zbran: all its points)
                ent['all'] = [[round(float(x), 3) for x in q + bc] for q in u]
            out['memory_points'].append(ent)
    for i, L in enumerate(lods):
        plist = {}
        if proxies is not None:
            for p in proxies[i]:
                plist.setdefault(p[0].lower(), []).append(p)
        for k, (v, w, f) in sorted(L['sels'].items()):
            if not k.lower().startswith('proxy:'):
                continue
            u = uniq_points(L, v)
            nfaces = len(f)
            corners = [len(L['faces'][x][2]) for x in f if 0 <= x < len(L['faces'])]
            ok = len(u) == 3 and nfaces == 1 and corners == [3]
            pname = k[6:]
            base = pname.rsplit('.', 1)[0] if '.' in pname else pname
            in_list = None
            if proxies is not None:
                in_list = base.lower() in plist
                ok = ok and in_list
            ent = {'lod': i, 'resolution': float(res[i]), 'name': k, 'model': base, 'points': int(len(u)),
                   'faces': nfaces, 'well_formed': bool(ok)}
            if proxies is not None:
                ent['in_odol_proxy_list'] = in_list
            if len(u):
                ent['pos'] = [round(float(x), 3) for x in u.mean(0) + bc]
            out['proxies'].append(ent)
            if ok:
                continue
            # the loader (ShapeLOD.cpp ~946): points != 3 -> RptF "Bad proxy object definition", proxy skipped;
            # faces != 1 -> "Proxy object should be single face", the first face is hidden and used
            where = 'LOD %g: proxy "%s"' % (res[i], k)
            if not len(u):
                if proxies is not None and not in_list:
                    rep.add('INFO', '%s is an empty selection (binarise dropped it; no proxy there)' % where)
                else:  # (an MLOD: om_t62's t62.p3d has these in LOD 100 / fire geometry)
                    rep.add('WARN', '%s is an empty selection - the loader logs "Bad proxy object definition" and '
                            'skips it' % where)
            elif len(u) != 3:
                rep.add('ERROR', '%s has %d points, not 3 - "Bad proxy object definition", the proxy is skipped'
                        % (where, len(u)))
            elif nfaces != 1 or corners != [3]:
                # (MINI.PBO smallcar.p3d, an ODOL: its codriver proxy selection holds 16 faces, but the binarised
                #  proxy list has it - so only INFO for an ODOL)
                rep.add('INFO' if in_list else 'WARN', '%s: 3 points but %d face(s) %s - an MLOD loader says "Proxy '
                        'object should be single face" and hides / orients by the first%s'
                        % (where, nfaces, corners[:6], ' (in the ODOL proxy list: used as binarised)' if in_list else ''))
            elif in_list is False:
                rep.add('WARN', '%s is well formed but not in the ODOL proxy list (never drawn)' % where)
    hi = by_name.get('hitpoints')
    if hi is not None:
        L = lods[hi]
        for k, (v, w, f) in sorted(L['sels'].items(), key=lambda kv: kv[0].lower()):
            out['hitpoints'].append({'name': k, 'points': int(len(uniq_points(L, v)))})

    # ---- checklists
    if kind == 'man':
        check_man(m, lods, res, visual, by_name, out, rep)
    elif kind == 'vehicle':
        check_vehicle(m, lods, res, visual, by_name, out, rep)
    return out, kind


def need_lod(by_name, name, rep, level='WARN', why=''):
    if name not in by_name:
        rep.add(level, 'no %s LOD%s' % (name, (' - ' + why) if why else ''))
        return False
    return True


def mem_names(lods, by_name):
    mi = by_name.get('memory')
    return sel_lookup(lods[mi]) if mi is not None else {}


def check_man(m, lods, res, visual, by_name, out, rep):
    """character-models.md section 9"""
    L0 = sel_lookup(lods[visual[0]])
    for b in MAN_REQUIRED_BONES:
        if b not in L0:
            rep.add('WARN', 'man: bone selection "%s" missing in LOD %g (the engine needs this bone - weapon / hands '
                    '/ head attach to it - and nothing of the model follows it)' % (b, res[visual[0]]))
    missing = [b for b in SKELETON if b not in L0 and b not in MAN_REQUIRED_BONES]
    if missing:  # (BISman.p3d has no toe bones lprsty / pprsty - normal for a simpler man)
        rep.add('INFO', 'man: skeleton bones with no selection in LOD %g (nothing follows them): %s'
                % (res[visual[0]], ' '.join(missing)))
    for i in visual[1:]:
        names = sel_lookup(lods[i])
        skip = {'hlava', 'krk'} if lod_name(res[i]) == 'view pilot' else set()
        miss = [b for b in MAN_REQUIRED_BONES if b not in names and b not in skip]
        if miss:  # (a far LOD without a hand bone is normal: the stock soldier's 5.14 has no lruka)
            rep.add('INFO', 'man: LOD %g has no bone selection(s) %s' % (res[i], ' '.join(miss)))
    if 'view pilot' not in by_name:
        rep.add('INFO', 'man: no view pilot LOD (1100) - first person draws the normal LOD')
    if need_lod(by_name, 'memory', rep, 'WARN', 'no camera, aim point or weapon proxies'):
        mem = mem_names(lods, by_name)
        for p, why in (('pilot', 'eye / first-person camera'), ('zamerny', 'aim / camera point'),
                       ('stopal', 'left footprint'), ('stopap', 'right footprint')):
            if p not in mem:
                rep.add('WARN', 'man: memory point "%s" missing (%s)' % (p, why))
        for p in ('osa mireni', 'osa otaceni'):
            if p not in mem:
                rep.add('INFO', 'man: memory point "%s" missing (aiming / head axis)' % p)
        mp = [p for p in out['proxies'] if p['lod'] == by_name['memory']]
        if len(mp) < 3:  # (stock civilians, e.g. angelina.p3d, have 2: no pistol - only none is odd)
            rep.add('WARN' if not mp else 'INFO', 'man: %d proxies in the memory LOD (the soldier keeps primary / '
                    'launcher / pistol '
                    'weapon proxies there): %s' % (len(mp), ', '.join(p['name'] for p in mp) or 'none'))
    if need_lod(by_name, 'hitpoints', rep, 'WARN', 'no hit zones'):
        hp = sel_lookup(lods[by_name['hitpoints']])
        for z in ('hlava', 'telo', 'ruce', 'nohy'):
            if z not in hp:
                rep.add('WARN', 'man: hit zone "%s" missing from the hitpoints LOD' % z)
    for g in ('geometry', 'fireGeometry'):
        if need_lod(by_name, g, rep, 'WARN'):
            names = sel_lookup(lods[by_name[g]])
            nb = [b for b in SKELETON if b in names]
            if not nb:
                rep.add('WARN', 'man: %s LOD has no bone selections - it stays in the bind pose' % g)
    if 'landContact' not in by_name:
        rep.add('INFO', 'man: no landContact LOD')
    if m.get('total_mass', 0) <= 0:
        rep.add('WARN', 'man: no mass in the geometry LOD')
    props = {k.lower(): v for L in lods for k, v in L['props']}
    if props.get('autocenter') not in (None, '0'):
        rep.add('WARN', 'man: property autocenter=%s (a man must keep its origin; Man sets autocenter=0)'
                % props['autocenter'])
    inj = [s for s in ('head injury', 'body injury', 'l arm injury', 'p arm injury', 'l leg injury', 'p leg injury')
           if s not in L0 and s.replace('p ', 'r ') not in L0]
    if inj:
        rep.add('INFO', 'man: wound selections missing in LOD %g: %s' % (res[visual[0]], ', '.join(inj)))


def check_vehicle(m, lods, res, visual, by_name, out, rep):
    """vehicle-models.md section 7"""
    L0 = sel_lookup(lods[visual[0]])
    for g in ('geometry', 'memory'):
        need_lod(by_name, g, rep, 'WARN')
    # (stock A-10, Cessna, boats, the parachute have no hitpoints / fire geometry / landContact: INFO)
    for g, why in (('landContact', 'ground contact from the geometry'), ('hitpoints', 'no per-part damage'),
                   ('fireGeometry', 'bullets hit the view geometry, else the geometry (ShapeLOD.cpp ScanShapes)')):
        need_lod(by_name, g, rep, 'INFO', why)
    if m.get('total_mass', 0) <= 0:
        rep.add('WARN', 'vehicle: no mass in the geometry LOD')
    mem = mem_names(lods, by_name)
    memL = lods[by_name['memory']] if 'memory' in by_name else None
    heli = 'velka vrtule' in L0 or 'velka osa' in mem
    out['vehicle_type'] = 'helicopter' if heli else ('turreted' if 'otocvez' in L0 else 'vehicle')
    # 1. moving parts in the visual, geometry and fire geometry alike
    # (stock BIS skips this often: the T-72's cupola, the M113 / ZSU / jeep MG / PBR guns are not in one or both
    #  collision LODs. INFO per LOD; WARN only when the main turret is in no collision LOD at all)
    for part, (axis, what) in TURRET_PARTS.items():
        if part not in L0:
            continue
        coll = [g for g in ('geometry', 'fireGeometry') if g in by_name]
        absent = [g for g in coll if part not in sel_lookup(lods[by_name[g]])]
        for g in absent:
            rep.add('INFO', 'vehicle: %s "%s" is in the visual LOD but not in %s (that collision does not turn)'
                    % (what, L0[part], g))
        if coll and len(absent) == len(coll) and part == 'otocvez' and not heli:
            rep.add('WARN', 'vehicle: turret "%s" is in neither geometry nor fire geometry - nothing of its '
                    'collision turns' % L0[part])
        if memL is not None and axis not in mem:
            # (the config may name another point: turretAxis= / gunAxis=; stock PBR and HRL do)
            others = [real for k, real in mem.items() if k.startswith('osa')]
            rep.add('INFO' if others else 'WARN', 'vehicle: %s "%s" has no memory point "%s" (the default '
                    'turretAxis / gunAxis; config may name another%s)'
                    % (what, L0[part], axis, (': ' + ', '.join(others)) if others else ' - and there is no osa* point'))
    if 'otochlaven' in L0 and memL is not None:
        for p in ('usti hlavne', 'konec hlavne'):
            if p not in mem:
                rep.add('WARN', 'vehicle: gun without memory point "%s" (gunBeg / gunEnd)' % p)
    # 2. axes: an animation / hatch axis is a line (2 points); the turret and gun "axes" are pivots - TankTurret.cpp
    #    takes MemoryPoint(turretAxis / gunAxis), one point (stock T-72: OsaVeze, OsaHlavne have one point each)
    pivots = {a for a, _ in TURRET_PARTS.values()}
    if memL is not None:
        for k, real in sorted(mem.items()):
            if k.startswith('osa'):
                n = len(uniq_points(memL, memL['sels'][real][0]))
                if k in pivots:
                    if n > 2:
                        rep.add('WARN', 'vehicle: turret pivot "%s" has %d points (the engine takes their middle)'
                                % (real, n))
                elif n != 2 and any(t in k for t in ('poklop', 'dvere', 'door', 'hatch')):
                    rep.add('WARN', 'vehicle: memory axis "%s" has %d point(s) (a door / hatch rotation axis is 2)'
                            % (real, n))
                elif n > 2:  # (one point is a pivot - stock A-10 wheel axes "osa leveho kola" are one point each)
                    rep.add('INFO', 'vehicle: memory axis "%s" has %d points (an axis is 1 pivot or 2 points)'
                            % (real, n))
        missing = [p for p in ('vyfuk start', 'l svetlo', 'p svetlo', 'zamerny') if p not in mem]
        if missing:
            rep.add('INFO', 'vehicle: optional memory points absent: %s' % ', '.join(missing))
        # 5. get-in points
        pos = [real for k, real in mem.items() if k.startswith('pos ')]
        if not pos:
            rep.add('WARN', 'vehicle: no "pos ..." get-in memory points (pos driver / pos cargo / ...)')
    # 3. hit zones
    if 'hitpoints' in by_name:
        if not lods[by_name['hitpoints']]['sels']:
            rep.add('WARN', 'vehicle: hitpoints LOD has no named zones (config Hit* name= finds nothing)')
    mats = sorted({k for L in (lods[i] for i in visual) for k in L['sels'] if k.lower().startswith('-material')})
    if mats:
        rep.add('INFO', 'vehicle: damage-darkening selections: %s (need Hit* material= to match)' % ' '.join(mats))
    # 4. CfgModels reminder
    hide = [s for s in ('zasleh', 'l svetlo', 'p svetlo') if s in L0]
    if hide:
        rep.add('INFO', 'vehicle: %s present - needs a CfgModels class with these sections or they never hide'
                % ', '.join(L0[s] for s in hide))
    # 5. crew proxies
    crew = [p for p in out['proxies'] if p['lod'] in visual]
    if not crew:
        rep.add('INFO', 'vehicle: no proxies in any visual LOD (no visible crew / flag)')
    if not any(lod_name(r) in ('view pilot', 'view gunner', 'view cargo') for r in res):
        rep.add('INFO', 'vehicle: no view pilot / gunner / cargo LOD (interior views draw the outside)')


# ---------------------------------------------------------------- output

def text_report(src, fmt, kind, m, out, rep, show_all):
    w = []
    p = w.append
    p('%s  [%s, kind: %s%s]' % (src, fmt, kind, (' / ' + out['vehicle_type']) if 'vehicle_type' in out else ''))
    bc = m['bcenter']
    p('bounding centre %s   mass %.1f (geometry LOD %s)' % (np.round(bc, 3).tolist(), m['total_mass'],
                                                            m['geometry'] if m['geometry'] >= 0 else '-'))
    p('')
    p('LODs')
    for L in out['lods']:
        props = ' '.join('%s=%s' % kv for kv in L['props'])
        p('  %2d  %-12g %-22s points %5d  faces %5d  selections %3d  %s' % (
            L['index'], L['resolution'], L['name'], L['points'], L['faces'], len(L['selections']), props))
    p('')
    p('Named selections')
    for L in out['lods']:
        if not L['selections']:
            continue
        p('  LOD %d (%g %s):' % (L['index'], L['resolution'], L['name']))
        if show_all:
            for k, s in L['selections'].items():
                p('      %-30s points %4d  faces %4d' % (k, s['points'], s['faces']))
        else:
            line = '     '
            for k in L['selections']:
                if len(line) + len(k) + 3 > 118:
                    p(line)
                    line = '     '
                line += ' ' + (('"%s"' % k) if ' ' in k else k)
            p(line)
    if out['weights']:
        p('')
        if out['weights'][0]['skinned']:
            p('Bone weights (visual / view LODs; weight = byte / 255; the engine keeps 4 per vertex and normalises, '
              'BIS models rely on that)')
        else:
            p('Part-weighted selections (no skeleton: a vehicle animates whole selections, weights are informational)')
        for e in out['weights']:
            if e['skinned']:
                p('  LOD %g: %d bone selections, at most %d bones per vertex, %d vertices part-weighted, %d sum != 1, '
                  '%d drawn vertices in no bone, %d in >4 bones' % (
                      e['resolution'], len(e['bones']), e['max_bones_per_vertex'], e['part_weighted_vertices'],
                      e['sum_not_1'], e['unskinned_drawn_vertices'], len(e['over_4_bones'])))
            else:
                p('  LOD %g: %d selections with part weights, at most %d per vertex' % (
                    e['resolution'], len(e['bones']), e['max_bones_per_vertex']))
            if show_all or e is out['weights'][0]:
                p('      %-22s %5s %6s %5s %6s %6s %8s %5s' % ('bone', 'verts', 'min', '<.25', '.25-.5', '.5-.75',
                                                             '.75-.985', 'full'))
                for k, h in e['bones'].items():
                    p('      %-22s %5d %6s %5d %6d %6d %8d %5d' % (k, h['vertices'], h['min'], h['<.25'], h['.25-.5'],
                                                                 h['.5-.75'], h['.75-.985'], h['full']))
            if e['skinned'] and e['sum_not_1'] and (show_all or e is out['weights'][0]):
                p('      sum != 1 e.g. (vertex, sum): %s' % ', '.join('(%d, %.3f)' % x for x in e['sum_not_1_examples']))
    p('')
    p('Memory points (model space; selections of the memory LOD, one point each)')
    single = [mp for mp in out['memory_points'] if mp['points'] == 1]
    multi = [mp for mp in out['memory_points'] if mp['points'] > 1]
    if not out['memory_points']:
        p('  (none)')
    for mp in single:
        p('  %-26s (%7.3f %7.3f %7.3f)' % (mp['name'], *mp['pos']))
    if multi:
        p('  memory selections of several points (axes, point sets):')
        for mp in multi:
            pts = mp['all'] if show_all or mp['points'] <= 2 else mp['all'][:2]
            p('  %-26s %d points: %s%s' % (mp['name'], mp['points'],
                                          ' '.join('(%.3f %.3f %.3f)' % tuple(q) for q in pts),
                                          ' ...' if len(pts) < mp['points'] else ''))
    p('')
    p('Proxies')
    if not out['proxies']:
        p('  (none)')
    seen = {}
    for e in out['proxies']:
        seen.setdefault((e['name'].lower(), e['well_formed'], e['points'], e['faces']), []).append(e)
    for (nm, ok, npts, nf), es in seen.items():
        p('  %-34s %-4s %d points %d face(s)  LODs %s' % (es[0]['name'], 'ok' if ok else 'BAD', npts, nf,
                                                          ' '.join('%g' % e['resolution'] for e in es)))
    p('')
    p('Hit zones (hitpoints LOD)')
    if not out['hitpoints']:
        p('  (none)')
    line = ' '
    for h in out['hitpoints']:
        item = ' %s:%d' % ((('"%s"' % h['name']) if ' ' in h['name'] else h['name']), h['points'])
        if len(line) + len(item) > 118:
            p(line)
            line = ' '
        line += item
    if out['hitpoints']:
        p(line)
    p('')
    p('Findings')
    if not rep.findings:
        p('  (none)')
    for f in sorted(rep.findings, key=lambda f: ['ERROR', 'WARN', 'INFO'].index(f['level'])):
        p('  %-5s %s' % (f['level'], f['msg']))
    n = {lv: sum(1 for f in rep.findings if f['level'] == lv) for lv in ('ERROR', 'WARN', 'INFO')}
    p('')
    p('%d ERROR, %d WARN, %d INFO' % (n['ERROR'], n['WARN'], n['INFO']))
    return '\n'.join(w)


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split('\n\n')[0], formatter_class=argparse.RawTextHelpFormatter)
    ap.add_argument('model', nargs='?', help='a .p3d, a .pbo (then the entry), or pbo::entry')
    ap.add_argument('entry', nargs='?', help='the model inside the pbo')
    ap.add_argument('--find', help='look the model up in the game\'s DTA / AddOns pbos')
    ap.add_argument('--game', default=GAME)
    ap.add_argument('--kind', default='auto', choices=['auto', 'man', 'vehicle', 'object'])
    ap.add_argument('--json', action='store_true')
    ap.add_argument('--all', action='store_true', help='every selection with counts, every LOD\'s weight table')
    a = ap.parse_args(argv)
    rep = Report()
    if a.find:
        hits = find_in_game(a.game, a.find)
        if not hits:
            print('ERROR: %s not found in %s DTA / AddOns pbos' % (a.find, a.game))
            return 1
        pbo, entry = hits[-1]  # (AddOns are searched after DTA: an addon's copy is the one the game loads last)
        if len(hits) > 1:
            rep.add('INFO', 'also in: %s' % '; '.join('%s::%s' % h for h in hits[:-1]))
        name, data = pbo_read(pbo, entry)
        src = '%s::%s' % (pbo, name)
    elif a.model and '::' in a.model:
        pbo, entry = a.model.split('::', 1)
        name, data = pbo_read(pbo, entry)
        src = '%s::%s' % (pbo, name)
    elif a.model and a.model.lower().endswith('.pbo'):
        if not a.entry:
            ap.error('which model in the pbo?')
        name, data = pbo_read(a.model, a.entry)
        src = '%s::%s' % (a.model, name)
    elif a.model:
        data = open(a.model, 'rb').read()
        src = a.model
    else:
        ap.error('a model, a pbo + entry, or --find')
    try:
        fmt, m, proxies = load(data)
    except Exception as e:
        rep.add('ERROR', 'cannot read the model: %s' % e)
        if a.json:
            print(json.dumps({'source': src, 'findings': rep.findings}, indent=1))
        else:
            print('%s\n  ERROR cannot read the model: %s' % (src, e))
        return 1
    out, kind = analyse(m, proxies, a.kind, rep, a.all)
    if a.json:
        doc = {'source': src, 'format': fmt, 'kind': kind, 'bounding_centre': np.round(m['bcenter'], 4).tolist(),
               'mass': float(m['total_mass']), 'geometry_lod': int(m['geometry'])}
        doc.update(out)
        doc['findings'] = rep.findings
        print(json.dumps(doc, indent=1))
    else:
        print(text_report(src, fmt, kind, m, out, rep, a.all))
    return 1 if any(f['level'] == 'ERROR' for f in rep.findings) else 0


if __name__ == '__main__':
    sys.exit(main())
