"""Reader for OFP/CWA binarized models (ODOL version 7), following Poseidon's LODShape/Shape::SerializeBin."""
import struct, sys, numpy as np
class S:
    def __init__(s, d): s.d = d; s.p = 0
    def i(s): v = struct.unpack_from('<i', s.d, s.p)[0]; s.p += 4; return v
    def h(s): v = struct.unpack_from('<h', s.d, s.p)[0]; s.p += 2; return v
    def c(s): v = s.d[s.p]; s.p += 1; return v
    def f(s): v = struct.unpack_from('<f', s.d, s.p)[0]; s.p += 4; return v
    def raw(s, n): v = s.d[s.p:s.p+n]; s.p += n; return v
    def vec(s): return np.array(struct.unpack_from('<3f', s.raw(12)))
    def mat(s): m = struct.unpack_from('<12f', s.raw(48)); M = np.eye(4); M[:3,0],M[:3,1],M[:3,2],M[:3,3] = m[0:3],m[3:6],m[6:9],m[9:12]; return M
    def z(s): e = s.d.index(b'\0', s.p); v = s.d[s.p:e].decode('latin1'); s.p = e + 1; return v
    def lzss(s, size):
        N, F, TH = 4096, 18, 2; buf = bytearray(b' ' * N); r = N - F; out = bytearray(); flags = 0
        while len(out) < size:
            flags >>= 1
            if not flags & 256: flags = s.c() | 0xff00
            if flags & 1:
                ch = s.c(); out.append(ch); buf[r] = ch; r = (r + 1) & (N - 1)
            else:
                a = s.c(); b = s.c(); a |= (b & 0xf0) << 4; ln = (b & 0x0f) + TH; a = r - a   # (back from where it writes)
                for k in range(ln + 1):
                    ch = buf[(a + k) & (N - 1)]; out.append(ch); buf[r] = ch; r = (r + 1) & (N - 1)
        s.p += 4   # checksum
        return bytes(out[:size])
    def barr(s, esize):
        n = s.i(); size = n * esize
        return n, (s.lzss(size) if size >= 1024 else s.raw(size))
def selection(s):
    n, sel = s.barr(2); nw, w = s.barr(1)
    return np.frombuffer(sel, '<i2'), np.frombuffer(w, np.uint8)
def shape(s):
    L = {}
    nclip, _ = s.barr(4); ntex, tex = s.barr(8)
    npos = s.i(); pos = np.array([s.vec() for _ in range(npos)])
    nn = s.i(); norm = np.array([s.vec() for _ in range(nn)])   # (kept 20 Nov 2026: stored vertex normals, engine convention - inward)
    s.raw(8); s.vec(); s.vec(); s.vec(); s.f()
    nt = s.i(); textures = [s.z() for _ in range(nt)]
    s.barr(2); s.barr(2)
    nf = s.i(); size = s.i(); faces = []
    for _ in range(nf):
        spec = s.i(); ti = s.h(); n = s.c(); faces.append((ti, [s.h() for _ in range(n)], spec))
    nsec = s.i()
    for _ in range(nsec): s.raw(4 + 4 + 4 + 2 + 4)
    nsel = s.i(); sels = {}
    for _ in range(nsel):
        name = s.z(); fsel = selection(s)
        s.barr(4); s.c(); s.barr(4)                 # FaceSelection: offsets, needsSections, sections
        vsel = selection(s); sels[name] = (vsel, fsel)
    nprop = s.i(); props = [(s.z(), s.z()) for _ in range(nprop)]
    nph = s.i()
    for _ in range(nph):
        s.f(); k = s.i(); [s.vec() for _ in range(k)]
    s.raw(8); s.i()
    nprox = s.i(); prox = []
    for _ in range(nprox):
        name = s.z(); M = s.mat(); pid = s.i(); seli = s.i(); prox.append((name, M, pid, seli))
    return dict(pos=pos, norm=norm, uv=np.frombuffer(tex, '<f4').reshape(-1, 2), faces=faces, textures=textures, sels=sels, props=props, proxies=prox)
def read(path):
    s = S(open(path, 'rb').read())
    assert s.raw(4) == b'ODOL' and s.i() == 7
    n = s.i(); lods = [shape(s) for _ in range(n)]
    res = struct.unpack_from('<%df' % n, s.d, s.p); s.p += 4 * n
    return lods, res, s
if __name__ == '__main__':
    lods, res, s = read(sys.argv[1])
    for l, r in zip(lods, res):
        print('res %g pts %d faces %d sels %d proxies %s' % (r, len(l['pos']), len(l['faces']), len(l['sels']), [(p[0], p[3]) for p in l['proxies']]))
