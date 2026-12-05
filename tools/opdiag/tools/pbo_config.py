"""Read config.cpp / config.bin out of an OFP/CWA .pbo and print it as text (read only).
    python pbocfg.py <addon.pbo>
"""
import struct
import sys


def lzss(data, size):
    out = bytearray()
    i = 0
    while len(out) < size and i < len(data):
        flags = data[i]
        i += 1
        for bit in range(8):
            if len(out) >= size or i >= len(data):
                break
            if flags & (1 << bit):
                out.append(data[i])
                i += 1
            else:
                lo, hi = data[i], data[i + 1]
                i += 2
                rpos = len(out) - (lo | ((hi & 0xF0) << 4))
                rlen = (hi & 0x0F) + 3
                for k in range(rlen):
                    p = rpos + k
                    out.append(out[p] if 0 <= p < len(out) else 0x20)
    return bytes(out[:size])


def entries(path):
    d = open(path, 'rb').read()
    i = 0
    ents = []
    while True:
        e = d.index(b'\0', i)
        name = d[i:e].decode('latin-1')
        method, orig, res, ts, size = struct.unpack_from('<5I', d, e + 1)
        i = e + 21
        if name == '' and method == 0x56657273:  # 'Vers': extensions follow
            while True:
                e = d.index(b'\0', i)
                k = d[i:e]
                i = e + 1
                if not k:
                    break
                e = d.index(b'\0', i)
                i = e + 1
            continue
        if name == '' and size == 0:
            break
        ents.append((name, method, orig, size))
    off = i
    out = {}
    for name, method, orig, size in ents:
        blob = d[off:off + size]
        off += size
        if method == 0x43707273 or (orig and orig != size):
            blob = lzss(blob, orig)
        out[name.lower()] = blob
    return out


def rd_cint(d, i):
    v = 0
    shift = 0
    while True:
        b = d[i]
        i += 1
        v |= (b & 0x7F) << shift
        if b < 0x80:
            return v, i
        shift += 7


def rd_str(d, i):
    e = d.index(b'\0', i)
    return d[i:e].decode('latin-1'), e + 1


def unrap(d):
    # OFP rap: "\0raP", u32 0, u32 8, then the root class body (inherit string, count, entries)
    assert d[:4] == b'\0raP'
    lines = []

    def value(i, t):
        if t == 0:
            s, i = rd_str(d, i)
            return '"%s"' % s, i
        if t == 1:
            return '%g' % struct.unpack_from('<f', d, i)[0], i + 4
        if t == 2:
            return '%d' % struct.unpack_from('<i', d, i)[0], i + 4
        raise ValueError(t)

    def array(i):
        n, i = rd_cint(d, i)
        vals = []
        for _ in range(n):
            t = d[i]
            i += 1
            if t == 3:
                v, i = array(i)
            else:
                v, i = value(i, t)
            vals.append(v)
        return '{' + ', '.join(vals) + '}', i

    def body(i, depth):
        inh, i = rd_str(d, i)
        n, i = rd_cint(d, i)
        for _ in range(n):
            kind = d[i]
            i += 1
            pad = '\t' * depth
            if kind == 0:
                name, i = rd_str(d, i)
                off = struct.unpack_from('<I', d, i)[0]
                i += 4
                sub = []
                lines.append((pad, name, off))
            elif kind == 1:
                t = d[i]
                i += 1
                name, i = rd_str(d, i)
                v, i = value(i, t)
                lines.append(pad + '%s = %s;' % (name, v))
            elif kind == 2:
                name, i = rd_str(d, i)
                v, i = array(i)
                lines.append(pad + '%s[] = %s;' % (name, v))
            else:
                raise ValueError(kind)
        return inh, i

    out = []

    def walk(off, depth):
        start = len(lines)
        inh, _ = body(off, depth)
        mine = lines[start:]
        del lines[start:]
        for ln in mine:
            if isinstance(ln, tuple):
                pad, name, sub = ln
                sinh, _ = rd_str(d, sub)
                out.append(pad + 'class %s%s' % (name, ': ' + sinh if sinh else '') + '\n' + pad + '{')
                walk(sub, depth + 1)
                out.append(pad + '};')
            else:
                out.append(ln)

    walk(12, 0)
    return '\n'.join(out)


def main():
    files = entries(sys.argv[1])
    if 'config.cpp' in files:
        print(files['config.cpp'].decode('latin-1'))
    elif 'config.bin' in files:
        d = files['config.bin']
        print(unrap4(d) if d[4] == 4 else unrap(d))
    else:
        print('no config in', list(files)[:20])


def unrap4(d):
    """OFP's string-table rap (version 4): every string is an index; a new one is followed by its characters"""
    table = ['']
    pos = [d.index(b'\0', 9) + 1]  # after "\0raP", u32 4, u8 0, the source file name

    def u8():
        b = d[pos[0]]
        pos[0] += 1
        return b

    def cint():
        v, pos[0] = rd_cint(d, pos[0])
        return v

    def string():
        idx = cint()
        if idx == len(table):
            s, pos[0] = rd_str(d, pos[0])
            table.append(s)
        return table[idx]

    def value(t):
        if t == 0:
            return '"%s"' % string()
        if t == 1:
            v = struct.unpack_from('<f', d, pos[0])[0]
            pos[0] += 4
            return '%g' % v
        if t == 2:
            v = struct.unpack_from('<i', d, pos[0])[0]
            pos[0] += 4
            return '%d' % v
        raise ValueError('value type %d at %d' % (t, pos[0]))

    def array():
        n = cint()
        vals = []
        for _ in range(n):
            t = u8()
            vals.append(array() if t == 3 else value(t))
        return '{' + ', '.join(vals) + '}'

    out = []

    def body(depth):
        inh, pos[0] = rd_str(d, pos[0])  # (a class's base: plain characters, not from the table)
        n = cint()
        pad = '\t' * depth
        for _ in range(n):
            kind = u8()
            if kind == 0:
                name = string()
                save = len(out)
                out.append(None)
                out.append(pad + '{')
                sinh = body(depth + 1)
                out[save] = pad + 'class %s%s' % (name, ': ' + sinh if sinh else '')
                out.append(pad + '};')
            elif kind == 1:
                t = u8()
                name = string()
                out.append(pad + '%s = %s;' % (name, value(t)))
            elif kind == 2:
                name = string()
                out.append(pad + '%s[] = %s;' % (name, array()))
            else:
                raise ValueError('kind %d at %d' % (kind, pos[0]))
        return inh

    body(0)
    return '\n'.join(out)


if __name__ == '__main__':
    main()
