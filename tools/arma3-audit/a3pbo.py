"""PBO- und raP-Leser fuer das Arma-3-Audit (nur dokumentierte Formate, nur lesen)."""
import struct, io

def _z(f):
    b = bytearray()
    while True:
        c = f.read(1)
        if not c or c == b'\0':
            return b.decode('utf-8', 'replace')
        b += c

def _lzss(data, size):
    out = bytearray(); i = 0
    while len(out) < size and i < len(data):
        flags = data[i]; i += 1
        for bit in range(8):
            if len(out) >= size or i >= len(data):
                break
            if flags & (1 << bit):
                out.append(data[i]); i += 1
            else:
                if i + 1 >= len(data):
                    break
                rpos = len(out) - (data[i] | ((data[i + 1] & 0xF0) << 4))
                rlen = (data[i + 1] & 0x0F) + 3; i += 2
                for _ in range(rlen):
                    out.append(out[rpos] if 0 <= rpos < len(out) else 0x20); rpos += 1
    return bytes(out[:size])

class Pbo:
    def __init__(self, path):
        self.path = path; self.props = {}; self.entries = []
        with open(path, 'rb') as f:
            while True:
                name = _z(f)
                method, orig, _res, _ts, size = struct.unpack('<5I', f.read(20))
                if not name and method == 0x56657273:
                    while True:
                        k = _z(f)
                        if not k:
                            break
                        self.props[k] = _z(f)
                    continue
                if not name:
                    break
                self.entries.append((name.replace('/', '\\'), method, orig, size))
            self.data_start = f.tell()
        off = self.data_start; self.index = {}
        for name, method, orig, size in self.entries:
            self.index[name.lower()] = (off, method, orig, size); off += size
        self.prefix = self.props.get('prefix', '').strip('\\')

    def names(self):
        return [e[0] for e in self.entries]

    def read(self, name):
        off, method, orig, size = self.index[name.lower()]
        with open(self.path, 'rb') as f:
            f.seek(off); b = f.read(size)
        if method == 0x43707273 and orig and orig != size:
            return _lzss(b, orig)
        return b

# raP (binaerisierte Config): Ergebnis als verschachtelte dicts, Klassen unter Schluessel, Werte als Python-Werte
def _cint(f):
    v = 0; s = 0
    while True:
        b = f.read(1)[0]; v |= (b & 0x7F) << s; s += 7
        if not b & 0x80:
            return v

def _arr(f):
    out = []
    for _ in range(_cint(f)):
        t = f.read(1)[0]
        if t == 0: out.append(_z(f))
        elif t == 1: out.append(struct.unpack('<f', f.read(4))[0])
        elif t == 2: out.append(struct.unpack('<i', f.read(4))[0])
        elif t == 3: out.append(_arr(f))
        elif t == 4: out.append(_z(f))
        elif t == 6: out.append(struct.unpack('<q', f.read(8))[0])
        else: raise ValueError('raP array type %d' % t)
    return out

class RapClass(dict):
    base = ''

def _cls(f, buf):
    c = RapClass(); c.base = _z(f)
    for _ in range(_cint(f)):
        t = f.read(1)[0]
        if t == 0:
            n = _z(f); off = struct.unpack('<I', f.read(4))[0]
            g = io.BytesIO(buf); g.seek(off); c[n] = _cls(g, buf)
        elif t == 1:
            st = f.read(1)[0]; n = _z(f)
            if st == 0 or st == 4: c[n] = _z(f)
            elif st == 1: c[n] = struct.unpack('<f', f.read(4))[0]
            elif st == 2: c[n] = struct.unpack('<i', f.read(4))[0]
            elif st == 6: c[n] = struct.unpack('<q', f.read(8))[0]
            else: raise ValueError('raP value type %d' % st)
        elif t == 2: n = _z(f); c[n] = _arr(f)
        elif t == 3: n = _z(f); c.setdefault(n, RapClass())
        elif t == 4: _z(f)
        elif t == 5: f.read(4); n = _z(f); c[n] = _arr(f)
        else: raise ValueError('raP entry type %d' % t)
    return c

def is_rap(b):
    return b[:4] == b'\0raP'

def parse_rap(b):
    f = io.BytesIO(b); f.read(16)
    return _cls(f, b)
