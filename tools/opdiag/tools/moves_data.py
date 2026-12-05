"""moves_data.py (Claude, 24 Nov 2026; shared by rtm_report.py, move_graph.py, blend_audit.py): the game's move
classes and their RTMs, read offline as the engine reads them. Library, no command line.

  Config:  BIN/config.cpp + every AddOns/*.pbo config (config.cpp text, or a binarized config.bin), merged by
           moves_check.parse (the same tokenizer moves_check.py uses).  Class lookups follow ParamFile rules: an
           entry not in a class is looked for in its base; a base name is looked for in the enclosing classes.
  Graph:   MoveGraph rebuilds MotionType::Load (engine/Poseidon/World/Entities/Infantry/SoldierOld.cpp:459):
           Interpolations groups (every pair, both ways, blended), transitionsInterpolated / transitionsSimple,
           each state's connectFrom / connectTo (cut), interpolateWith (both ways) / interpolateTo /
           interpolateFrom (blended), then connectAs copies, then transitionsDisabled deletes.  A later edge
           between the same two states replaces the earlier one (MotionType::AddEdge).
           StatesExt (CfgMovesMCWoman) only swaps a state's file/speed/looped (MovesType::MovesType,
           SoldierOldSimProxy.cpp:1680); its edges are never read.
  RTMs:    file="x.rtm" -> anim\\x.rtm, "\\o\\anim\\x.rtm" -> pbo with prefix "o" (ParamFileExt.cpp GetAnimationName);
           a loose file under the game folder is used first, then DTA / AddOns pbos (by their prefix).
"""
import os
import re
import struct
import sys

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import moves_check  # noqa: E402  (parse, unq)
import pbo_config  # noqa: E402  (lzss, unrap, unrap4)

GAME = r'G:\CWA-OLI'
BS = chr(92)
HELD = 1e5          # speed above this = a held pose: no phase, no step (SoldierOldMove.cpp:197; stock writes 1e10)

# ManActions.hpp, lower case (the keys an action map is read for)
MAN_ACTIONS = ('stop stoprelaxed turnl turnr turnlrelaxed turnrrelaxed reloadmagazine reloadmgun reloadat '
               'reloadmortar throwgrenade walkf walklf walkrf walkl walkr walklb walkrb walkb slowf slowlf slowrf '
               'slowl slowr slowlb slowrb slowb fastf fastlf fastrf fastl fastr fastlb fastrb fastb down up lying '
               'stand combat crouch civil civillying firenotpossible die weaponon weaponoff default jumpoff '
               'strokefist strokegun sitdown salute binocon binocoff putdown medic treated ladderondown '
               'ladderonup ladderoff ladderofftop ladderoffbottom getincar getoutcar getintank getouttank takeflag '
               'handgunon pee').split()


# ---------------------------------------------------------------------------------------------------- pbos
class Pbo:
    """A pbo's file table, read without loading the whole file. names are lower case with backslashes."""

    def __init__(self, path):
        self.path = path
        self.files = {}
        with open(path, 'rb') as f:
            head = f.read(1 << 20)
            while True:
                try:
                    self._table(head)
                    break
                except (ValueError, struct.error):
                    more = f.read(len(head))
                    if not more:
                        raise
                    head += more

    def _table(self, d):
        o, ents, prefix = 0, [], None
        self.files = {}
        while True:
            e = d.index(b'\0', o)
            name = d[o:e].decode('latin-1')
            o = e + 1
            method, orig, res, ts, size = struct.unpack_from('<5I', d, o)
            o += 20
            if not name and method == 0x56657273:          # 'Vers': key\0value\0 ... \0
                while True:
                    e = d.index(b'\0', o)
                    k = d[o:e].decode('latin-1')
                    o = e + 1
                    if not k:
                        break
                    e = d.index(b'\0', o)
                    if k.lower() == 'prefix':
                        prefix = d[o:e].decode('latin-1')
                    o = e + 1
                continue
            if not name:
                break
            ents.append((name.lower().replace('/', BS), method, orig, size))
        stem = os.path.splitext(os.path.basename(self.path))[0]
        self.prefix = (prefix or stem).lower().strip(BS).replace('/', BS)
        at = o
        for name, method, orig, size in ents:
            self.files[name] = (at, method, orig, size)
            at += size

    def read(self, name):
        at, method, orig, size = self.files[name.lower().replace('/', BS)]
        with open(self.path, 'rb') as f:
            f.seek(at)
            blob = f.read(size)
        if method == 0x43707273 or (orig and orig != size):
            blob = pbo_config.lzss(blob, orig)
        return blob


class GameFiles:
    """Finds a game path (e.g. anim\\x.rtm, o\\anim\\x.rtm, data3d\\x.p3d) as a loose file or in a pbo."""

    def __init__(self, game=GAME):
        self.game = game
        self.pbos = {}            # prefix -> Pbo (AddOns win over DTA, as an addon may replace a bank)
        self._paths = []
        for sub in ('DTA', 'AddOns'):
            d = os.path.join(game, sub)
            if os.path.isdir(d):
                self._paths += [os.path.join(d, f) for f in sorted(os.listdir(d)) if f.lower().endswith('.pbo')]
        self._loaded = False

    def _load(self):
        if self._loaded:
            return
        for p in self._paths:
            try:
                pb = Pbo(p)
            except Exception:
                continue
            self.pbos[pb.prefix] = pb
        self._loaded = True

    def exists(self, path):
        path = path.lower().replace('/', BS).lstrip(BS)
        if os.path.isfile(os.path.join(self.game, path)):
            return True
        self._load()
        parts = path.split(BS)
        for k in range(len(parts) - 1, 0, -1):
            pb = self.pbos.get(BS.join(parts[:k]))
            if pb and BS.join(parts[k:]) in pb.files:
                return True
        return False

    def find(self, path):
        """-> (where text, bytes) or (None, None)"""
        path = path.lower().replace('/', BS).lstrip(BS)
        loose = os.path.join(self.game, path)
        if os.path.isfile(loose):
            return loose, open(loose, 'rb').read()
        self._load()
        parts = path.split(BS)
        for k in range(len(parts) - 1, 0, -1):            # the longest prefix that is a pbo's
            pre = BS.join(parts[:k])
            pb = self.pbos.get(pre)
            if pb:
                rest = BS.join(parts[k:])
                if rest in pb.files:
                    return '%s:%s' % (os.path.basename(pb.path), rest), pb.read(rest)
        return None, None


def anim_path(file_value):
    """CfgMoves file= -> game path (GetDefaultName: no leading backslash -> anim\\, no dot -> .rtm)"""
    f = file_value.strip().replace('/', BS)
    if not f:
        return ''
    if not os.path.splitext(f)[1]:
        f += '.rtm'
    if f.startswith(BS):
        return f.lstrip(BS).lower()
    return ('anim' + BS + f).lower()


# ---------------------------------------------------------------------------------------------------- RTM
class Rtm:
    """An .rtm: magic, step (x,y,z), bones, times (nf), mats (nf, nb, 12) - aside, up, dir, position.
    problems: format notes (frame bone name differing from the list, short file...)."""

    def __init__(self, data, name=''):
        self.name = name
        self.problems = []
        self.magic = data[:8]
        if self.magic == b'RTM_0101':
            self.step = struct.unpack_from('<3f', data, 8)
            o = 20
        elif self.magic == b'RTM_0100':
            self.step = (0.0, 0.0, struct.unpack_from('<f', data, 8)[0])
            o = 12
        else:
            raise ValueError('not an RTM (magic %r)' % data[:8])
        nf, nb = struct.unpack_from('<ii', data, o)
        o += 8
        if not (0 <= nf <= 100000 and 0 <= nb <= 1000):
            raise ValueError('bad counts: %d phases, %d bones' % (nf, nb))
        self.bones = [data[o + 32 * i:o + 32 * i + 32].split(b'\0')[0].decode('latin-1') for i in range(nb)]
        o += 32 * nb
        need = o + nf * (4 + nb * 80)
        if len(data) < need:
            raise ValueError('file is %d bytes, the header says %d' % (len(data), need))
        if len(data) > need:
            self.problems.append('%d bytes after the last phase' % (len(data) - need))
        self.times = np.zeros(nf)
        self.mats = np.zeros((nf, nb, 12))
        rec = np.dtype([('name', 'S32'), ('m', '<f4', 12)])
        for a in range(nf):
            self.times[a] = struct.unpack_from('<f', data, o)[0]
            o += 4
            arr = np.frombuffer(data, rec, nb, o)
            o += 80 * nb
            self.mats[a] = arr['m']
            if a == 0 or a == nf - 1:
                for i, nm in enumerate(arr['name']):
                    nm = nm.split(b'\0')[0].decode('latin-1')
                    if nm.lower() != self.bones[i].lower():
                        self.problems.append('phase %d bone %d is named %r, the list says %r' % (a, i, nm, self.bones[i]))
                        break

    def rot(self):
        """(nf, nb, 3, 3) rotation/scale part, columns = aside, up, dir"""
        m = self.mats
        return np.stack([m[..., 0:3], m[..., 3:6], m[..., 6:9]], axis=-1)

    def bone_index(self):
        return {b.lower(): i for i, b in enumerate(self.bones)}


def rot_angle(a, b):
    """degrees of the rotation between 3x3 matrices a and b (broadcasts over leading axes); both are first made
    orthonormal (polar part), so a little scale does not count as rotation."""
    qa, qb = polar(a), polar(b)
    r = np.einsum('...ji,...jk->...ik', qa, qb)
    c = (np.trace(r, axis1=-2, axis2=-1) - 1) / 2
    return np.degrees(np.arccos(np.clip(c, -1, 1)))


def polar(m):
    u, s, vt = np.linalg.svd(m)
    q = u @ vt
    bad = np.linalg.det(q) < 0                       # a mirror: keep a rotation
    if np.any(bad):
        u = u.copy()
        u[..., :, -1] = np.where(bad[..., None], -u[..., :, -1], u[..., :, -1])
        q = u @ vt
    return q


# ---------------------------------------------------------------------------------------------------- config
_UNQUOTED = re.compile(r'(=[ \t]*)([^"{\s;][^;\n"]*?)([ \t]*;)')


def quote_bare(text):
    """name = \\ch47\\x.rtm;  ->  name = "\\ch47\\x.rtm";  (ParamFile takes an unquoted value up to the ';' -
    the tokenizer would split it)"""
    def fix(m):
        v = m.group(2)
        if re.fullmatch(r'[-+]?[A-Za-z0-9_.]+', v):
            return m.group(0)
        return m.group(1) + '"' + v.replace('"', '""') + '"' + m.group(3)
    return _UNQUOTED.sub(fix, text)


def parse_text(text, src, tree):
    moves_check.parse(quote_bare(text), src, tree)


class Config:
    """The merged config tree (moves_check.parse format: path tuple -> node) with ParamFile-style lookups."""

    def __init__(self, game=GAME, extra=()):
        self.game = game
        self.tree = {}
        self.sources = []
        path = os.path.join(game, 'BIN', 'config.cpp')
        parse_text(open(path, encoding='latin-1').read(), 'BIN/config.cpp', self.tree)
        self.sources.append('BIN/config.cpp')
        ad = os.path.join(game, 'AddOns')
        for f in sorted(os.listdir(ad)) if os.path.isdir(ad) else []:
            if not f.lower().endswith('.pbo'):
                continue
            try:
                pb = Pbo(os.path.join(ad, f))
                if 'config.cpp' in pb.files:
                    text = pb.read('config.cpp').decode('latin-1')
                elif 'config.bin' in pb.files:
                    d = pb.read('config.bin')
                    text = pbo_config.unrap4(d) if d[4] == 4 else pbo_config.unrap(d)
                else:
                    continue
            except Exception as e:  # noqa: BLE001  (a broken addon config is reported, not fatal)
                self.sources.append('AddOns/%s (unreadable: %s)' % (f, e))
                continue
            parse_text(text, 'AddOns/' + f, self.tree)
            self.sources.append('AddOns/' + f)
        for p in extra:
            parse_text(open(p, encoding='latin-1').read(), p, self.tree)
            self.sources.append(p)
        self.kids = {}
        for p, node in self.tree.items():
            if p:
                self.kids.setdefault(p[:-1], []).append(p[-1])

    def node(self, path):
        return self.tree.get(path)

    def base_of(self, path):
        """the class path `path`'s base names, looked up from the enclosing class outwards"""
        n = self.tree.get(path)
        if not n or not n['_base']:
            return None
        b = n['_base']
        scope = path[:-1]
        while True:
            hit = self.find_class(scope, b, exclude=path)
            if hit:
                return hit
            if not scope:
                return None
            scope = scope[:-1]

    def find_class(self, path, name, exclude=None, _seen=None):
        """class `name` inside class `path`, its own or inherited"""
        _seen = _seen or set()
        if path in _seen:
            return None
        _seen.add(path)
        p = path + (name.lower(),)
        if p in self.tree and p != exclude and not self._extern(p):
            return p
        if path:
            b = self.base_of(path)
            if b:
                return self.find_class(b, name, exclude, _seen)
        return None

    def get(self, path, key, default=None):
        """field `key` of class `path`, inherited"""
        key = key.lower()
        seen = set()
        while path and path not in seen:
            seen.add(path)
            n = self.tree.get(path)
            if n and key in n['_fields']:
                return n['_fields'][key]
            path = self.base_of(path)
        return default

    def _extern(self, p):
        """only ever declared (class X;) - no body anywhere"""
        n = self.tree[p]
        return n.get('_fwd') and not n['_fields'] and not n['_base'] and not self.kids.get(p)

    def own_classes(self, path):
        return [path + (k,) for k in self.kids.get(path, []) if not self._extern(path + (k,))]

    def moves_classes(self):
        """top-level CfgMoves* classes that have (own or inherited) States"""
        out = []
        for p in self.tree:
            if len(p) == 1 and p[0].startswith('cfgmoves') and self.find_class(p, 'states'):
                out.append(p[0])
        return sorted(out)


def unq(v):
    return moves_check.unq(v) if isinstance(v, str) else v


def num(v, default=0.0):
    try:
        return float(unq(v))
    except (TypeError, ValueError):
        return default


def pairs(arr):
    """['"A"', '0.1', '"B"', '1'] -> [('A', 0.1), ...]"""
    if not isinstance(arr, list):
        return []
    return [(unq(arr[k]), num(arr[k + 1])) for k in range(0, len(arr) - 1, 2)]


# ---------------------------------------------------------------------------------------------------- graph
class MoveGraph:
    """One CfgMoves* class: states (lower -> display name), per-state fields, the engine's edge table
    edges[(a, b)] = (kind 'cut'|'blend', cost, origin), entry points, action maps."""

    def __init__(self, cfg, root):
        self.cfg = cfg
        self.root = root
        self.name = cfg.tree[(root,)]['_name'] or root
        self.states_path = cfg.find_class((root,), 'states')
        self.ext_path = cfg.find_class((root,), 'statesext')
        self.actions_path = cfg.find_class((root,), 'actions')
        self.state_paths = {p[-1]: p for p in cfg.own_classes(self.states_path)}
        self.display = {k: (cfg.tree[p]['_name'] or k) for k, p in self.state_paths.items()}
        self.edges = {}
        self.bad_refs = []           # (where, key, name) - a name with no state
        self._build()
        self._entries()

    # --- fields of a state, as MovesType reads them (StatesExt wins for the move's own data)
    def field(self, state, key, default=None):
        if self.ext_path and key.lower() in ('file', 'speed', 'looped'):
            ep = self.ext_path + (state,)
            if ep in self.cfg.tree:
                return self.cfg.get(ep, key, default)
        return self.cfg.get(self.state_paths[state], key, default)

    def sfield(self, state, key, default=''):
        v = self.field(state, key, None)
        return unq(v) if isinstance(v, str) else default

    def nfield(self, state, key, default=0.0):
        return num(self.field(state, key, None), default)

    def file(self, state):
        return self.sfield(state, 'file')

    def rate(self, state):
        """cycles a second (speed > 0), 1/-speed when negative; None for a held pose"""
        s = self.nfield(state, 'speed', 0.5)
        if s > HELD:
            return None
        if s < 0:
            return -1.0 / s
        return s

    def _add(self, a, b, kind, cost, origin):
        a, b = a.lower(), b.lower()
        if a not in self.state_paths or b not in self.state_paths:
            return False
        self.edges[(a, b)] = (kind, cost, origin)
        return True

    def _build(self):
        cfg, root = self.cfg, (self.root,)
        ip = cfg.find_class(root, 'interpolations')
        if ip:
            for key, val in sorted(cfg.tree[ip]['_fields'].items()):
                if not isinstance(val, list) or not val:
                    continue
                cost = num(val[0])
                names = [unq(v) for v in val[1:]]
                for s in names:
                    for r in names:
                        if r != s:
                            self._add(r, s, 'blend', cost, 'Interpolations.' + key)
        for key, kind in (('transitionsinterpolated', 'blend'), ('transitionssimple', 'cut')):
            arr = cfg.get(root, key, [])
            for k in range(0, len(arr) - 2, 3):
                a, b, c = unq(arr[k]), unq(arr[k + 1]), num(arr[k + 2])
                if not self._add(a, b, kind, c, key):
                    self.bad_refs.append((key, a, b))
        for s, p in self.state_paths.items():
            nm = self.display[s]
            for key, kind, rev, both in (('connectfrom', 'cut', True, False), ('connectto', 'cut', False, False),
                                         ('interpolatewith', 'blend', False, True),
                                         ('interpolateto', 'blend', False, False),
                                         ('interpolatefrom', 'blend', True, False)):
                for t, c in pairs(cfg.get(p, key, [])):
                    if not t:
                        continue
                    if t.lower() not in self.state_paths:
                        self.bad_refs.append((nm, key, t))
                        continue
                    if rev:
                        self._add(t, s, kind, c, nm + '.' + key)
                    else:
                        self._add(s, t, kind, c, nm + '.' + key)
                    if both:
                        self._add(t, s, kind, c, nm + '.' + key)
        for s, p in self.state_paths.items():
            a = unq(cfg.get(p, 'connectas', '') or '').lower()
            if not a or a not in self.state_paths:
                continue
            for (x, y), e in list(self.edges.items()):
                if x == a and (s, y) not in self.edges:
                    self.edges[(s, y)] = (e[0], e[1], self.display[s] + '.connectAs')
            for (x, y), e in list(self.edges.items()):
                if y == a and (x, s) not in self.edges:
                    self.edges[(x, s)] = (e[0], e[1], self.display[s] + '.connectAs')
        arr = cfg.get(root, 'transitionsdisabled', [])
        for k in range(0, len(arr) - 1, 2):
            self.edges.pop((unq(arr[k]).lower(), unq(arr[k + 1]).lower()), None)
        self.out = {s: [] for s in self.state_paths}
        self.inn = {s: [] for s in self.state_paths}
        for (a, b) in self.edges:
            self.out[a].append(b)
            self.inn[b].append(a)

    # --- entry points: what an action map, a vehicle action or a variant asks for
    def action_map(self, name):
        """{action: state lower} of an action map, inherited"""
        if not self.actions_path or not name:
            return {}
        p = self.cfg.find_class(self.actions_path, name)
        if not p:
            return {}
        out = {}
        for act in MAN_ACTIONS:
            v = self.cfg.get(p, act, None)
            if isinstance(v, str):
                v = unq(v).lower()
                if v in self.state_paths:
                    out[act] = v
        return out

    def _entries(self):
        self.entry = {}              # state -> set of reasons
        self.maps = {}               # action map name lower -> {action: state}
        used = {self.actions_of(s) for s in self.state_paths} | {'noactions'}   # maps the engine loads
        if self.actions_path:
            for p in self.cfg.own_classes(self.actions_path):
                if p[-1] not in used:
                    continue
                m = self.action_map(p[-1])
                self.maps[p[-1]] = m
                for act, st in m.items():
                    self.entry.setdefault(st, set()).add('action %s.%s' % (self.cfg.tree[p]['_name'], act))
        va = unq(self.cfg.get((self.root,), 'vehicleactions', '') or '')
        vp = self.cfg.find_class((), va) if va else None
        if vp:
            for key, v in self.cfg.tree[vp]['_fields'].items():
                if isinstance(v, str) and unq(v).lower() in self.state_paths:
                    self.entry.setdefault(unq(v).lower(), set()).add('vehicle ' + key)
        for s in self.state_paths:
            for key in ('variantsplayer', 'variantsai'):
                for t, _ in pairs(self.field(s, key, [])):
                    if t and t.lower() in self.state_paths and t.lower() != s:
                        self.entry.setdefault(t.lower(), set()).add('variant of ' + self.display[s])

    def reach(self, starts):
        seen = set(starts)
        todo = list(starts)
        while todo:
            m = todo.pop()
            for n in self.out.get(m, ()):
                if n not in seen:
                    seen.add(n)
                    todo.append(n)
        return seen

    def actions_of(self, state):
        return unq(self.field(state, 'actions', '') or '').lower()

    def posture(self, state):
        """a group name: the state's action map's upDegree (ManPosStand -> Stand ...), else from the name"""
        m = self.actions_of(state)
        up = ''
        if self.actions_path and m:
            p = self.cfg.find_class(self.actions_path, m)
            if p:
                up = unq(self.cfg.get(p, 'updegree', '') or '')
        nm = self.display[state].lower()
        if 'swim' in nm:
            return 'Swim'
        if 'ladder' in nm:
            return 'Ladder'
        if up and not re.fullmatch(r'-?[0-9.]+', up):
            g = re.sub(r'(?i)^manpos', '', up).lower()
            return POSTURES.get(g, g.capitalize())
        for k in ('driver', 'gunner', 'commander', 'cargo', 'pilot'):
            if k in nm:
                return 'Vehicle'
        for k in ('lying', 'crouch', 'combat', 'stand', 'civil', 'weapon', 'binoc', 'handgun', 'dead', 'dying',
                  'effect'):
            if k in nm:
                return POSTURES.get(k, k.capitalize())
        return 'Other'


POSTURES = {'stand': 'Stand', 'combat': 'Combat', 'crouch': 'Crouch', 'lying': 'Lying', 'weapon': 'Weapon',
            'noweapon': 'NoWeapon', 'lyingnoweapon': 'LyingNoWeapon', 'binoc': 'Binoc', 'binocstand': 'BinocStand',
            'binoclying': 'BinocLying', 'dead': 'Dead', 'dying': 'Dying', 'civil': 'Civil',
            'handgun': 'HandGun', 'handgunstand': 'HandGunStand', 'handguncrouch': 'HandGunCrouch',
            'handgunlying': 'HandGunLying', 'effect': 'Effect'}


def load_rtm(files, game_path, cache):
    """-> (Rtm or None, where, error)"""
    if game_path in cache:
        return cache[game_path]
    where, data = files.find(game_path)
    if data is None:
        r = (None, None, 'not found')
    else:
        try:
            r = (Rtm(data, game_path), where, None)
        except Exception as e:  # noqa: BLE001
            r = (None, where, str(e))
    cache[game_path] = r
    return r
