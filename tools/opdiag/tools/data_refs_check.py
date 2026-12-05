"""Every file the game's configs name - models, sounds, pictures, animations - looked for where the game would look.

    python data_refs_check.py [game folder]      -> <game>/_reports/data_refs.txt

Configs read: BIN/config.cpp and the config.cpp in every AddOns/*.pbo.
Where files are: every DTA / AddOns / Campaigns pbo (name under its prefix: the header's "prefix", else the pbo's
name), plus loose files under the game folder, plus om_textures/<path>.png|.dds standing in for a picture.
Names resolve as ParamFileExt.cpp GetDefaultName does: a leading backslash is from the root, otherwise the kind's
folder first (data3d\\ models, data\\ pictures, sound\\ sounds, anim\\ animations), and the kind's extension when the
name has no dot.  A picture also counts when the other of .paa / .pac is there (the loader takes either).
A string is taken as a reference by its key (model, sound..., picture, icon, texture, file in moves) or, for any key,
by a file extension (.p3d .wss .wav .ogg .paa .pac .jpg .rtm).  Lines from #ifdef'd-out blocks are read too: a line
reported may be dead - check it.
"""
import os
import re
import struct
import sys
from collections import defaultdict

GAME = sys.argv[1] if len(sys.argv) > 1 else 'G:/CWA-OLI'
BS = chr(92)
PBO_DIRS = ('DTA', 'AddOns', 'Campaigns', 'Res', 'Missions')
EXT_KIND = {'.p3d': 'model', '.wss': 'sound', '.wav': 'sound', '.ogg': 'sound', '.paa': 'picture', '.pac': 'picture',
            '.jpg': 'picture', '.rtm': 'anim'}
KIND_DEF = {'model': ('data3d' + BS, '.p3d'), 'sound': ('sound' + BS, '.wss'), 'picture': ('data' + BS, '.paa'),
            'anim': ('anim' + BS, '.rtm')}


def pbo_list(path, entries=None):
    """[(name lowercase), ...], prefix; with a list given as `entries`, (name, size, method) are added to it and
    the offset of the first file's data is returned third"""
    d = open(path, 'rb').read(1 << 24)
    o, names, prefix = 0, [], None
    while True:
        e = d.index(b'\0', o)
        name = d[o:e].decode('latin-1')
        o = e + 1
        method, orig, res, ts, size = struct.unpack_from('<5I', d, o)
        o += 20
        if not name and method == 0x56657273:          # 'Vers' header: key\0value\0 ... \0
            while True:
                e = d.index(b'\0', o)
                k = d[o:e].decode('latin-1')
                o = e + 1
                if not k:
                    break
                e = d.index(b'\0', o)
                v = d[o:e].decode('latin-1')
                o = e + 1
                if k.lower() == 'prefix':
                    prefix = v
            continue
        if not name:
            break
        names.append(name.lower().replace('/', BS))
        if entries is not None:
            entries.append((name.lower().replace('/', BS), size, method))
    stem = os.path.splitext(os.path.basename(path))[0]
    pre = (prefix or stem).lower().strip(BS).replace('/', BS)
    return (names, pre, o) if entries is not None else (names, pre)


def pbo_read(path, want):
    ents = []
    _, _, at = pbo_list(path, ents)
    d = open(path, 'rb').read()
    for name, size, method in ents:
        if name == want:
            if method:
                return None
            return d[at:at + size]
        at += size
    return None


def index_files():
    have = set()
    where = {}
    for sub in PBO_DIRS:
        root = os.path.join(GAME, sub)
        if not os.path.isdir(root):
            continue
        for dp, _, fs in os.walk(root):
            for f in fs:
                if not f.lower().endswith('.pbo'):
                    continue
                p = os.path.join(dp, f)
                try:
                    names, prefix = pbo_list(p)
                except Exception:
                    continue
                for n in names:
                    k = prefix + BS + n
                    have.add(k)
                    where.setdefault(k, f)
    for dp, ds, fs in os.walk(GAME):
        rel = os.path.relpath(dp, GAME)
        if rel.split(os.sep)[0].startswith('_') or rel.split(os.sep)[0] in ('UserData', 'Reference', 'Research'):
            ds[:] = []
            continue
        for f in fs:
            k = os.path.normpath(os.path.join(rel, f)).replace(os.sep, BS).lower().lstrip('.' + BS)
            have.add(k)
    return have, where


def resolve(name, kind):
    if not name:
        return None
    n = name.replace('/', BS)
    if kind.startswith('raw-'):                         # an engine feature's own key: the name is a path as it is
        n = n.lstrip(BS)
        if '.' not in name:
            n += KIND_DEF[kind[4:]][1]
        return n.lower()
    if n[0] == BS:
        n = n[1:]
    else:
        ddir = KIND_DEF[kind][0]
        if not n.lower().startswith(ddir):
            n = ddir + n
    if '.' not in name:
        n += KIND_DEF[kind][1]
    return n.lower()


def exists(path, have):
    if path in have:
        return True
    base, ext = os.path.splitext(path)
    if ext in ('.paa', '.pac'):
        for alt in ('.paa', '.pac'):
            if base + alt in have:
                return True
        for alt in ('.png', '.dds'):
            if 'om_textures' + BS + base + alt in have:
                return True
    if ext in ('.wss', '.wav', '.ogg'):
        for alt in ('.wss', '.wav', '.ogg'):
            if base + alt in have:
                return True
    return False


KEY_KIND = [(re.compile(r'^(model|modelOptics|modelSpecial|shape|proxyShape|backModel|model\w*)$', re.I), 'model'),
            (re.compile(r'^(sound\w*|\w*Sound\w*|sounds|drySound|reloadMagazineSound|hitGround\w*|hitMan|hitArmor|hitBuilding)$', re.I), 'sound'),
            (re.compile(r'^(picture|icon|texture|textureN?\d*|logo|pictureMap|portrait|\w*Picture|\w*Icon|\w*Texture)$', re.I), 'picture'),
            (re.compile(r'^(file|animation|\w*Anim)$', re.I), 'anim')]
STR = re.compile(r'"((?:[^"]|"")*)"')
ASSIGN = re.compile(r'^\s*([A-Za-z_]\w*)\s*(\[\s*\])?\s*=\s*(.*)$')


def refs(text, src):
    out = []
    key = None
    for ln, line in enumerate(text.splitlines(), 1):
        s = line.split('//')[0]
        m = ASSIGN.match(s)
        if m:
            key = m.group(1)
            rhs = m.group(3)
        elif key and s.strip().startswith(('"', '{')):
            rhs = s                                         # a continued array
        else:
            if '}' in s and ';' in s:
                key = None
            continue
        kk = None
        for rx, kind in KEY_KIND:
            if rx.match(key):
                kk = kind
                break
        strs = [x.replace('""', '"') for x in STR.findall(rhs)]
        for i, v in enumerate(strs):
            v = v.strip()
            if not v or v.startswith('$') or ' ' in v and not BS in v:
                continue
            ext = os.path.splitext(v)[1].lower()
            kind = EXT_KIND.get(ext)
            if kind is None:
                if kk is None or ext:
                    continue
                if kk == 'sound' and i > 0 and rhs.count('"') > 2 and not strs[0].strip():
                    continue
                if kk == 'anim' and key.lower() == 'file' and not ext:
                    kind = 'anim'
                elif kk == 'model' and (BS in v or '.' not in v):
                    kind = 'model'
                elif kk == 'sound' and i == 0:
                    kind = 'sound'
                elif kk == 'picture':
                    kind = 'picture'
                else:
                    continue
                if re.fullmatch(r'[\d.\-+e]+', v) or v.lower() in ('none', 'empty', 'true', 'false', 'default'):
                    continue
            std = bool(re.match(r'^(model|modelOptics|modelSpecial|sound\w*|\w*Sound\w*|sounds|picture|icon|texture|file)$', key, re.I))
            out.append((src, ln, key, v, kind if std else 'raw-' + kind))
        if ';' in s and not s.rstrip().endswith(','):
            if rhs.count('{') <= rhs.count('}'):
                key = None
    return out


def main():
    have, where = index_files()
    print(len(have), 'files known')
    allrefs = []
    arrays = {}                                          # per config: names of its arrays (a value naming one is a
    prefixes = {}                                        # variant, RandomSound::TryLoad), and the addon's prefix
    arr_rx = re.compile(r'^\s*([A-Za-z_]\w*)\s*\[\s*\]\s*=', re.M)
    cfg = os.path.join(GAME, 'BIN', 'config.cpp')
    text = open(cfg, encoding='latin-1').read()
    arrays['BIN/config.cpp'] = {m.lower() for m in arr_rx.findall(text)}
    allrefs += refs(text, 'BIN/config.cpp')
    stock = set()                                       # what BIS's own untouched config already named and lacked
    orig = os.path.join(GAME, 'BIN', 'config.original.cpp')
    if os.path.exists(orig):
        for src, ln, key, v, kind in refs(open(orig, encoding='latin-1').read(), 'stock'):
            p = resolve(v, kind)
            if p and not exists(p, have):
                stock.add(p)
    adir = os.path.join(GAME, 'AddOns')
    for f in sorted(os.listdir(adir)):
        if not f.lower().endswith('.pbo'):
            continue
        d = pbo_read(os.path.join(adir, f), 'config.cpp')
        if d is None:
            continue
        text = d.decode('latin-1')
        src = 'AddOns/' + f + ':config.cpp'
        arrays[src] = {m.lower() for m in arr_rx.findall(text)}
        prefixes[src] = pbo_list(os.path.join(adir, f))[1]
        allrefs += refs(text, src)
    owned = set()
    for h in have:
        parts = h.split(BS)
        for i in range(1, len(parts)):
            owned.add((BS.join(parts[:i]), parts[-1]))
    missing = defaultdict(list)
    for src, ln, key, v, kind in allrefs:
        if v.lower() in arrays.get(src, ()) or key.lower() == 'namesound':
            continue                                     # a variant's name / a radio word, not a file
        p = resolve(v, kind)
        if p and src in prefixes and v[:1] not in (BS, '/'):
            inside = prefixes[src] + BS + v.replace('/', BS).lower()
            if exists(inside if '.' in v else inside + KIND_DEF[kind.replace('raw-', '')][1], have):
                continue                                 # the addon's own file, named from inside it
            if kind.startswith('raw-') and (prefixes[src], v.replace('/', BS).lower().split(BS)[-1]) in owned:
                continue                                 # its own feature's file, in a folder its own key names
        if p and not exists(p, have) and p not in stock:
            missing[(p, kind)].append((src, ln, key, v))
    out = os.path.join(GAME, '_reports', 'data_refs.txt')
    os.makedirs(os.path.dirname(out), exist_ok=True)
    with open(out, 'w', encoding='utf-8') as o:
        o.write('%d references checked, %d distinct files missing\n\n' % (len(allrefs), len(missing)))
        for (p, kind), uses in sorted(missing.items(), key=lambda kv: (kv[0][1], kv[0][0])):
            o.write('%-7s %s   (%d use%s)\n' % (kind, p, len(uses), '' if len(uses) == 1 else 's'))
            for src, ln, key, v in uses[:4]:
                o.write('          %s:%d  %s = "%s"\n' % (src, ln, key, v))
    print(len(allrefs), 'references,', len(missing), 'missing ->', out)


if __name__ == '__main__':
    main()
