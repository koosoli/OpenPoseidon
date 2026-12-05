"""FBX lesen ohne Blender (MrDudeX, 14./15.11.2026): binaer (6100-7700) und ASCII (7.x).

Liefert die Szene einer FBX-Datei: Knoten (Model) mit Eltern, lokaler und Welt-Matrix, Geometrie je Knoten (Ecken,
Normalen, erster UV-Kanal, Vertexfarben, Material je Dreieck), Materialien mit Farbe und angeschlossenen Texturen,
und die Achsen-/Einheiten-Angaben der Datei (GlobalSettings).

Koordinaten: `kanonisch` = rechtshaendig, y oben, x rechts, z zum Betrachter, Meter (UnitScaleFactor beruecksichtigt).
Daraus rechnet `szene_npz()` wie fab_extract.py (Blender liest die FBX aus dem Unreal-Export, danach y gespiegelt) in
den "Unreal-Lokalraum", den die npz der Tunnel-Kette erwarten. Nur fuer Unreal-Exporte (ue_export_tunnel.py).

    python fbx_lesen.py <datei.fbx>                      Knoten, Meshes, Materialien, Achsen ausgeben
    python fbx_lesen.py <datei.fbx> --farben             Vertexfarben (alter Aufruf)
    python fbx_lesen.py <datei.fbx> --npz <ziel.npz>
                                                         alle Meshes zusammen als npz wie fab_extract.py
Fremde Dateien sind Daten: hier wird nur gelesen, nichts ausgefuehrt.
"""
import math
import re
import struct
import sys
import zlib

import numpy as np


# ---------------------------------------------------------------------------------------------------------------
# Knotenbaum: (name, props, kinder) -- gleich fuer binaer und ASCII

def _read_binary(b):
    ver = struct.unpack('<I', b[23:27])[0]
    big = ver >= 7500

    def node(o):
        if big:
            end, np_, _pl = struct.unpack('<QQQ', b[o:o + 24])
            o += 24
        else:
            end, np_, _pl = struct.unpack('<III', b[o:o + 12])
            o += 12
        nl = b[o]
        o += 1
        if end == 0:
            return None, o
        name = b[o:o + nl].decode('latin-1')
        o += nl
        props = []
        for _ in range(np_):
            t = chr(b[o])
            o += 1
            if t in 'YCILFD':
                f = {'Y': '<h', 'C': '<?', 'I': '<i', 'L': '<q', 'F': '<f', 'D': '<d'}[t]
                s = struct.calcsize(f)
                props.append(struct.unpack(f, b[o:o + s])[0])
                o += s
            elif t in 'fdlib':
                _n, enc, cl = struct.unpack('<III', b[o:o + 12])
                o += 12
                raw = b[o:o + cl]
                o += cl
                if enc:
                    raw = zlib.decompress(raw)
                dt = {'f': '<f4', 'd': '<f8', 'l': '<i8', 'i': '<i4', 'b': '?'}[t]
                props.append(np.frombuffer(raw, dt))
            elif t in 'SR':
                n = struct.unpack('<I', b[o:o + 4])[0]
                o += 4
                props.append(b[o:o + n])
                o += n
            else:
                raise ValueError(f'FBX: unbekannter Eigenschaftstyp {t!r} bei {o}')
        kids = []
        while o < end:
            k, o2 = node(o)
            if k is None:
                o = o2
                break
            kids.append(k)
            o = o2
        return (name, props, kids), end
    o = 27
    out = []
    while o < len(b) - 13:
        n, o2 = node(o)
        if n is None:
            break
        out.append(n)
        o = o2
    return out, ver


_TOK = re.compile(r'\s*(?:;[^\n]*\n?|("(?:[^"\\]|\\.)*")|([A-Za-z_][\w|\-]*)\s*:|(\*\d+)|([{},])|([^\s,{};"]+))', re.S)


def _read_ascii(text):
    pos, n = 0, len(text)
    toks = []
    while pos < n:
        m = _TOK.match(text, pos)
        if not m or m.end() == pos:
            pos += 1
            continue
        pos = m.end()
        s, key, cnt, sym, val = m.groups()
        if s is not None:
            toks.append(('s', s[1:-1].encode('utf-8')))
        elif key is not None:
            toks.append(('k', key))
        elif cnt is not None:
            toks.append(('n', int(cnt[1:])))
        elif sym is not None:
            toks.append((sym, sym))
        elif val is not None:
            toks.append(('v', val))
    i = 0

    def number(v):
        try:
            return int(v)
        except ValueError:
            try:
                return float(v)
            except ValueError:
                return v.encode()

    def parse_block():
        nonlocal i
        nodes = []
        while i < len(toks):
            t, v = toks[i]
            if t == '}':
                i += 1
                return nodes
            if t != 'k':
                i += 1
                continue
            name = v
            i += 1
            props, kids = [], []
            while i < len(toks) and toks[i][0] in ('s', 'v', ',', 'n'):
                tt, vv = toks[i]
                if tt == 's':
                    props.append(vv)
                elif tt == 'v':
                    props.append(number(vv))
                elif tt == 'n':  # Array: *N { a: ... }
                    i += 1
                    if i < len(toks) and toks[i][0] == '{':
                        i += 1
                        vals = []
                        while i < len(toks) and toks[i][0] != '}':
                            if toks[i][0] == 'v':
                                vals.append(toks[i][1])
                            i += 1
                        i += 1
                        isf = any(('.' in x or 'e' in x.lower()) for x in vals)
                        props.append(np.array([float(x) for x in vals], np.float64) if isf
                                     else np.array([int(x) for x in vals], np.int64))
                    continue
                i += 1
            if i < len(toks) and toks[i][0] == '{':
                i += 1
                kids = parse_block()
            nodes.append((name, props, kids))
        return nodes
    return parse_block(), 7000


def read(path):
    b = open(path, 'rb').read()
    if b[:20] == b'Kaydara FBX Binary  ':
        return _read_binary(b)
    text = b.decode('utf-8', 'replace')
    m = re.search(r'FBXVersion:\s*(\d+)', text)
    tree, _ = _read_ascii(text)
    return tree, int(m.group(1)) if m else 7000


def find(nodes, name):
    for n in nodes:
        if n[0] == name:
            yield n
        yield from find(n[2], name)


def child(node, name):
    for k in node[2]:
        if k[0] == name:
            return k
    return None


def _s(v):
    return v.decode('utf-8', 'replace') if isinstance(v, bytes) else str(v)


def objname(v):
    """'Name\\x00\\x01Model' (binaer) oder 'Model::Name' (ASCII) -> 'Name'."""
    s = _s(v)
    if '\x00\x01' in s:
        return s.split('\x00\x01')[0]
    if '::' in s:
        return s.split('::', 1)[1]
    return s


def props70(node):
    out = {}
    p = child(node, 'Properties70') or child(node, 'Properties60')
    if not p:
        return out
    for e in p[2]:
        if e[0] in ('P', 'Property') and e[1]:
            k = _s(e[1][0])
            vals = e[1][4:] if e[0] == 'P' else e[1][3:]
            out[k] = vals[0] if len(vals) == 1 else list(vals)
    return out


# ---------------------------------------------------------------------------------------------------------------
# Transformationen (FBX: Spaltenvektoren, Euler in Grad)

def _rx(a):
    c, s = math.cos(a), math.sin(a)
    return np.array([[1, 0, 0], [0, c, -s], [0, s, c]])


def _ry(a):
    c, s = math.cos(a), math.sin(a)
    return np.array([[c, 0, s], [0, 1, 0], [-s, 0, c]])


def _rz(a):
    c, s = math.cos(a), math.sin(a)
    return np.array([[c, -s, 0], [s, c, 0], [0, 0, 1]])


_ORDERS = ['XYZ', 'XZY', 'YZX', 'YXZ', 'ZXY', 'ZYX', 'XYZ']


def euler(deg, order=0):
    """FBX-Euler (Grad) -> 3x3. Reihenfolge 'XYZ': erst um X, dann Y, dann Z (R = Rz Ry Rx)."""
    d = [math.radians(float(x)) for x in deg]
    f = {'X': _rx(d[0]), 'Y': _ry(d[1]), 'Z': _rz(d[2])}
    R = np.eye(3)
    for ax in _ORDERS[int(order) if 0 <= int(order) < 7 else 0]:
        R = f[ax] @ R
    return R


def _m4(R=None, t=None, s=None):
    M = np.eye(4)
    if R is not None:
        M[:3, :3] = R
    if s is not None:
        M[:3, :3] = M[:3, :3] @ np.diag(s)
    if t is not None:
        M[:3, 3] = t
    return M


def _v3(p, k, d):
    v = p.get(k, d)
    return np.array([float(x) for x in v], np.float64) if isinstance(v, (list, tuple)) else np.array(d, np.float64)


def local_matrix(p):
    """Knoten-Matrix nach dem FBX-SDK: T Roff Rp Rpre R Rpost^-1 Rp^-1 Soff Sp S Sp^-1."""
    T = _v3(p, 'Lcl Translation', (0, 0, 0))
    R = _v3(p, 'Lcl Rotation', (0, 0, 0))
    S = _v3(p, 'Lcl Scaling', (1, 1, 1))
    order = int(p.get('RotationOrder', 0) or 0)
    Roff, Rp = _v3(p, 'RotationOffset', (0, 0, 0)), _v3(p, 'RotationPivot', (0, 0, 0))
    Soff, Sp = _v3(p, 'ScalingOffset', (0, 0, 0)), _v3(p, 'ScalingPivot', (0, 0, 0))
    pre = euler(_v3(p, 'PreRotation', (0, 0, 0)))
    post = euler(_v3(p, 'PostRotation', (0, 0, 0)))
    M = (_m4(t=T) @ _m4(t=Roff) @ _m4(t=Rp) @ _m4(pre) @ _m4(euler(R, order)) @ _m4(post.T) @ _m4(t=-Rp)
         @ _m4(t=Soff) @ _m4(t=Sp) @ _m4(s=S) @ _m4(t=-Sp))
    return M


def geometric_matrix(p):
    return _m4(euler(_v3(p, 'GeometricRotation', (0, 0, 0))), _v3(p, 'GeometricTranslation', (0, 0, 0)),
               _v3(p, 'GeometricScaling', (1, 1, 1)))


# ---------------------------------------------------------------------------------------------------------------
# Geometrie

def _layer(geo, name):
    for k in geo[2]:
        if k[0] == name:
            return k
    return None


def _layer_values(le, vname, iname, width, poly_corner_vert, corner_poly, ncp):
    """Werte je Flaechenecke (corner) einer LayerElement-Angabe."""
    d = {k[0]: k[1] for k in le[2]}
    vals = d.get(vname, [None])[0]
    if vals is None:
        return None
    vals = np.asarray(vals, np.float64).reshape(-1, width)
    mapping = _s(d.get('MappingInformationType', [b'ByPolygonVertex'])[0])
    ref = _s(d.get('ReferenceInformationType', [b'Direct'])[0])
    idx = None
    for key in (iname, iname.replace('Index', 'sIndex'), 'NormalsIndex', 'UVIndex', 'ColorIndex'):
        if key in d and len(d[key]) and isinstance(d[key][0], np.ndarray):
            idx = np.asarray(d[key][0], np.int64)
            break
    if mapping in ('ByPolygonVertex',):
        sel = np.arange(len(poly_corner_vert))
    elif mapping in ('ByVertice', 'ByVertex', 'ByControlPoint'):
        sel = poly_corner_vert
    elif mapping == 'ByPolygon':
        sel = corner_poly
    elif mapping == 'AllSame':
        sel = np.zeros(len(poly_corner_vert), np.int64)
    else:
        return None
    if ref in ('IndexToDirect', 'Index') and idx is not None:
        sel = idx[np.clip(sel, 0, len(idx) - 1)]
    sel = np.clip(sel, 0, len(vals) - 1)
    return vals[sel]


def geometry(geo):
    """Mesh-Geometrie -> dict(pos (n,3), nrm (n,3), uv (n,2), va (n,), tri (t,3), mat (t,)) je Flaechenecke,
    Dreiecke aus Faechern; lokal im Geometrie-Raum der Datei (ohne Knoten-Matrix)."""
    d = {k[0]: k[1] for k in geo[2]}
    if 'Vertices' not in d or 'PolygonVertexIndex' not in d:
        return None
    V = np.asarray(d['Vertices'][0], np.float64).reshape(-1, 3)
    pvi = np.asarray(d['PolygonVertexIndex'][0], np.int64)
    if not len(pvi):
        return None
    end = pvi < 0
    vert = np.where(end, -pvi - 1, pvi)
    poly = np.concatenate([[0], np.cumsum(end)[:-1]])
    starts = np.concatenate([[0], np.nonzero(end)[0][:-1] + 1])
    ncp = len(vert)
    pos = V[np.clip(vert, 0, len(V) - 1)]
    nle = _layer(geo, 'LayerElementNormal')
    nrm = _layer_values(nle, 'Normals', 'NormalsIndex', 3, vert, poly, ncp) if nle else None
    ule = _layer(geo, 'LayerElementUV')
    uv = _layer_values(ule, 'UV', 'UVIndex', 2, vert, poly, ncp) if ule else None
    cle = _layer(geo, 'LayerElementColor')
    col = _layer_values(cle, 'Colors', 'ColorIndex', 4, vert, poly, ncp) if cle else None
    mle = _layer(geo, 'LayerElementMaterial')
    mat_c = None
    if mle:
        md = {k[0]: k[1] for k in mle[2]}
        mv = md.get('Materials', [None])[0]
        if mv is not None and len(mv):
            mv = np.asarray(mv, np.int64)
            mapping = _s(md.get('MappingInformationType', [b'AllSame'])[0])
            mat_c = np.full(ncp, int(mv[0])) if mapping == 'AllSame' or len(mv) == 1 else mv[np.clip(poly, 0, len(mv) - 1)]
    # Faecher: (start, start+k, start+k+1) je Polygon -- vektorisiert ueber die Polygongroesse (Photogrammetrie:
    # Millionen Dreiecke)
    ends = np.nonzero(end)[0]
    lens = ends - starts + 1
    parts = []
    for k in range(1, int(lens.max()) - 1 if len(lens) else 0):
        sel = lens > k + 1
        s0 = starts[sel]
        parts.append(np.stack([s0, s0 + k, s0 + k + 1], 1))
    tri = np.concatenate(parts).astype(np.int64) if parts else np.zeros((0, 3), np.int64)
    if mat_c is not None:
        tmat = mat_c[tri[:, 0]]
    else:
        tmat = np.zeros(len(tri), np.int64)
    if nrm is None:  # flache Normalen
        fn = np.cross(pos[tri[:, 1]] - pos[tri[:, 0]], pos[tri[:, 2]] - pos[tri[:, 0]])
        fn /= np.linalg.norm(fn, axis=1, keepdims=True) + 1e-12
        nrm = np.zeros_like(pos)
        for c in range(3):
            nrm[tri[:, c]] = fn
    if uv is None:
        uv = np.zeros((ncp, 2))
    va = col[:, 3] if col is not None else np.ones(ncp)
    return dict(pos=pos, nrm=nrm, uv=uv, va=va, rgb=col[:, :3] if col is not None else None,
                tri=tri, mat=np.asarray(tmat, np.int64))


# ---------------------------------------------------------------------------------------------------------------
# Szene

class Szene:
    def __init__(self, path):
        self.path = str(path)
        self.tree, self.version = read(path)
        gs = next(find(self.tree, 'GlobalSettings'), None)
        self.settings = props70(gs) if gs else {}
        self.unit = float(self.settings.get('UnitScaleFactor', 1.0) or 1.0)  # cm je Datei-Einheit
        self.objects = {}   # id -> (art, name, unterart, knoten)
        objs = next(find(self.tree, 'Objects'), None)
        for o in (objs[2] if objs else []):
            if not o[1]:
                continue
            oid = o[1][0] if isinstance(o[1][0], int) else hash(_s(o[1][0]))
            sub = _s(o[1][2]) if len(o[1]) > 2 else ''
            self.objects[oid] = (o[0], objname(o[1][1]) if len(o[1]) > 1 else '', sub, o)
        self.children = {}  # Eltern-id -> [(kind-id, eigenschaft)]
        self.parent = {}
        con = next(find(self.tree, 'Connections'), None)
        for c in (con[2] if con else []):
            if c[0] not in ('C', 'Connect') or len(c[1]) < 3:
                continue
            kind, a, b_ = _s(c[1][0]), c[1][1], c[1][2]
            a = a if isinstance(a, int) else hash(_s(a))
            b_ = b_ if isinstance(b_, int) else hash(_s(b_))
            prop = _s(c[1][3]) if len(c[1]) > 3 else ''
            self.children.setdefault(b_, []).append((a, prop, kind))
            if kind == 'OO' and a in self.objects and self.objects[a][0] == 'Model':
                self.parent[a] = b_
        self.models = {i: o for i, o in self.objects.items() if o[0] == 'Model'}
        self._world = {}

    # Achsen der Datei -> kanonisch (rechtshaendig, y oben, x rechts, z zum Betrachter), in Metern
    def axis_matrix(self):
        s = self.settings
        up, ups = int(s.get('UpAxis', 1)), int(s.get('UpAxisSign', 1))
        co, cos_ = int(s.get('CoordAxis', 0)), int(s.get('CoordAxisSign', 1))
        r = np.zeros(3)
        r[co] = cos_
        u = np.zeros(3)
        u[up] = ups
        if abs(np.dot(r, u)) > 0.5:  # kaputte Angaben: Y oben annehmen
            r, u = np.array([1., 0, 0]), np.array([0., 1, 0])
        bz = np.cross(r, u)
        return np.stack([r, u, bz])  # Zeilen: kanonische Achsen in Datei-Koordinaten

    def scale_m(self):
        return self.unit * 0.01

    def local(self, mid):
        return local_matrix(props70(self.models[mid][3]))

    def world(self, mid):
        if mid in self._world:
            return self._world[mid]
        M = self.local(mid)
        p = self.parent.get(mid)
        if p in self.models and p != mid:
            M = self.world(p) @ M
        self._world[mid] = M
        return M

    def kids_of(self, oid, art):
        return [a for a, _p, _k in self.children.get(oid, []) if a in self.objects and self.objects[a][0] == art]

    def materials_of(self, mid):
        return [self.objects[a][1] for a in self.kids_of(mid, 'Material')]

    def material_info(self):
        """Material-Name -> dict(diffuse, emissive, opacity, texturen{eigenschaft: datei})."""
        out = {}
        for i, (art, name, _sub, node) in self.objects.items():
            if art != 'Material':
                continue
            p = props70(node)
            info = {'diffuse': [float(x) for x in p.get('DiffuseColor', p.get('Diffuse', [0.8, 0.8, 0.8]))][:3],
                    'emissive': [float(x) for x in p.get('EmissiveColor', [0, 0, 0])][:3],
                    'emissive_factor': float(p.get('EmissiveFactor', 1.0) or 0.0),
                    'opacity': float(p.get('Opacity', 1.0) if not isinstance(p.get('Opacity'), list) else 1.0),
                    'textures': {}}
            for a, prop, _k in self.children.get(i, []):
                if a in self.objects and self.objects[a][0] == 'Texture':
                    tn = self.objects[a][3]
                    d = {k[0]: k[1] for k in tn[2]}
                    fn = _s((d.get('RelativeFilename') or d.get('FileName') or [b''])[0])
                    info['textures'][prop] = fn.replace('\\', '/')
            out[name] = info
        return out

    def meshes(self):
        """[(model-id, knotenname, geometrie-dict, Materialnamen)] -- Geometrie im Knotenraum (Geometric-Matrix
        angewandt), in Datei-Einheiten und Datei-Achsen."""
        out = []
        for mid, (_a, name, sub, node) in self.models.items():
            for g in self.kids_of(mid, 'Geometry'):
                if self.objects[g][2] not in ('Mesh', ''):
                    continue
                geo = geometry(self.objects[g][3])
                if geo is None or not len(geo['tri']):
                    continue
                G = geometric_matrix(props70(node))
                if not np.allclose(G, np.eye(4)):
                    geo['pos'] = geo['pos'] @ G[:3, :3].T + G[:3, 3]
                    nm = np.linalg.inv(G[:3, :3]).T
                    geo['nrm'] = geo['nrm'] @ nm.T
                out.append((mid, name, geo, self.materials_of(mid)))
        return out


# ---------------------------------------------------------------------------------------------------------------
# Zielraeume der npz (fab_extract.py: "Unreal-Lokalraum [m]")

# kanonisch -> Blender (x rechts, y hinten, z oben) -> y gespiegelt wie fab_extract.py: (x, z, y)
NPZ_FROM_CANON_UNREAL = np.array([[1.0, 0, 0], [0, 0, 1.0], [0, 1.0, 0]])


def to_npz(geo, L, P=None):
    """Geometrie mit linearer Abbildung L (3x3, Datei -> npz-Raum, inkl. Massstab) und Verschiebung P.
    Spiegelnde Abbildungen drehen die Dreiecke um (wie fab_extract.py), damit die Wicklung erhalten bleibt."""
    pos = geo['pos'] @ L.T + (0 if P is None else P)
    nm = np.linalg.inv(L).T
    nrm = geo['nrm'] @ nm.T
    nrm /= np.linalg.norm(nrm, axis=1, keepdims=True) + 1e-12
    tri = geo['tri']
    if np.linalg.det(L) < 0:
        tri = tri[:, ::-1]
    return dict(geo, pos=pos, nrm=nrm, tri=tri)


def pack_npz(parts, slots_all):
    """[(geo im npz-Raum, slot-Abbildung Materialindex -> globaler Slot)] -> Felder wie fab_extract.py
    (pos f32, nrm f16, uv f32, tri i32, va f16, slot i16, slots), gleiche Ecken zusammengefasst."""
    P, N, U, T, S, A = [], [], [], [], [], []
    base = 0
    for g, smap in parts:
        P.append(g['pos'])
        N.append(g['nrm'])
        U.append(g['uv'])
        A.append(g['va'])
        T.append(g['tri'] + base)
        sm = np.asarray(smap if len(smap) else [0], np.int64)
        S.append(sm[np.clip(g['mat'], 0, len(sm) - 1)])
        base += len(g['pos'])
    P, N, U, T, S, A = (np.concatenate(x) for x in (P, N, U, T, S, A))
    key = np.round(np.concatenate([P * 1000, N * 100, U * 4096, A[:, None] * 100], 1)).astype(np.int64)
    _, first, inv = np.unique(key, axis=0, return_index=True, return_inverse=True)
    P, N, U, A = P[first], N[first], U[first], A[first]
    T = inv.reshape(-1)[T]
    return dict(pos=P.astype(np.float32), nrm=N.astype(np.float16), uv=U.astype(np.float32), tri=T.astype(np.int32),
                va=A.astype(np.float16), slot=S.astype(np.int16), slots=np.array(slots_all if slots_all else ['']))


def szene_npz(path, modus='unreal'):
    """Ganze Datei als ein Modell (wie fab_extract.py fuer Unreal-Exporte): alle Meshes in Weltlage."""
    if modus != 'unreal':
        raise ValueError('nur Unreal-Exporte')
    sz = Szene(path)
    A = sz.axis_matrix() * sz.scale_m()
    C = NPZ_FROM_CANON_UNREAL
    slots_all, parts = [], []
    for mid, _name, geo, mats in sz.meshes():
        W = sz.world(mid)
        L = C @ A @ W[:3, :3]
        t = C @ A @ W[:3, 3]
        smap = []
        for m in (mats or ['']):
            if m not in slots_all:
                slots_all.append(m)
            smap.append(slots_all.index(m))
        parts.append((to_npz(geo, L, t), smap))
    if not parts:
        return None
    return pack_npz(parts, slots_all)


if __name__ == '__main__':
    f = sys.argv[1]
    if '--farben' in sys.argv:
        t, _ = read(f)
        for g in find(t, 'Geometry'):
            for lc in find(g[2], 'LayerElementColor'):
                d = {k[0]: k[1] for k in lc[2]}
                c = d['Colors'][0].reshape(-1, 4)
                print('map', d.get('MappingInformationType'), d.get('ReferenceInformationType'), len(c))
                idx = d.get('ColorIndex', [None])[0]
                if idx is not None:
                    c = c[idx]
                print('RGBA pct', np.percentile(c, [0, 10, 50, 90, 100], axis=0).round(2))
    elif '--npz' in sys.argv:
        out = sys.argv[sys.argv.index('--npz') + 1]
        d = szene_npz(f)
        np.savez_compressed(out, **d)
        print(out, len(d['pos']), 'Ecken', len(d['tri']), 'Dreiecke', list(d['slots']))
    else:
        sz = Szene(f)
        print('FBX', sz.version, 'Einheit', sz.unit, 'cm, Achsen (Zeilen kanonisch x/y/z in Datei):')
        print(sz.axis_matrix())
        for mid, name, geo, mats in sz.meshes():
            W = sz.world(mid)
            print(f'  {name}: {len(geo["tri"])} Dreiecke, Materialien {mats}, Lage {W[:3, 3].round(3)}')
        for k, v in sz.material_info().items():
            print('  Material', k, v)
