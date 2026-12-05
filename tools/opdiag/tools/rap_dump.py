"""rap_dump.py (Claude, 24 Nov 2026): read a binarized OFP / CWA config ("\\0raP": CONFIG.BIN, RESOURCE.BIN, a pbo's
config.bin) and print one class (and everything in it) as config text. Read-only.

    python rap_dump.py <file.bin> [ClassPath, e.g. RscDisplayArcadeSensor or CfgVehicles/SoldierWB] [--depth N]

Format (OFP 1.x rap): "\\0raP", u32 0, u32 8, u32 enum offset; then the root class body. A class body: its parent's
name (asciiz), an entry count (compressed int), entries. Entry type byte: 0 class (name, u32 offset of its body),
1 value (subtype: 0 string, 1 float, 2 int; name; value), 2 array (name, array), 3 extern class (name), 4 delete
(name). An array: compressed count, elements each a type byte (0 string, 1 float, 2 int, 3 array) and value.
Written for the trigger dialog's controls[] (the mission editor's trigger height field) - layouts in RESOURCE.BIN
cannot be read any other way here.
"""
import struct
import sys


class Rap:
    def __init__(self, data):
        if data[:4] != b'\0raP':
            raise ValueError('not a rap file')
        self.d = data

    def cint(self, p):
        v, s = 0, 0
        while True:
            b = self.d[p]
            p += 1
            v |= (b & 0x7f) << s
            s += 7
            if not b & 0x80:
                return v, p

    def asciiz(self, p):
        e = self.d.index(b'\0', p)
        return self.d[p:e].decode('latin-1'), e + 1

    def array(self, p):
        n, p = self.cint(p)
        out = []
        for _ in range(n):
            t = self.d[p]
            p += 1
            if t == 0:
                s, p = self.asciiz(p)
                out.append('"%s"' % s)
            elif t == 1:
                out.append(repr(round(struct.unpack_from('<f', self.d, p)[0], 6)))
                p += 4
            elif t == 2:
                out.append(str(struct.unpack_from('<i', self.d, p)[0]))
                p += 4
            elif t == 3:
                sub, p = self.array(p)
                out.append('{' + ','.join(sub) + '}')
            else:
                raise ValueError('array element type %d' % t)
        return out, p

    def body(self, p):
        parent, p = self.asciiz(p)
        n, p = self.cint(p)
        entries = []
        for _ in range(n):
            t = self.d[p]
            p += 1
            if t == 0:
                name, p = self.asciiz(p)
                off = struct.unpack_from('<I', self.d, p)[0]
                p += 4
                entries.append(('class', name, off))
            elif t == 1:
                st = self.d[p]
                p += 1
                name, p = self.asciiz(p)
                if st == 0:
                    v, p = self.asciiz(p)
                    v = '"%s"' % v
                elif st == 1:
                    v = repr(round(struct.unpack_from('<f', self.d, p)[0], 6))
                    p += 4
                else:
                    v = str(struct.unpack_from('<i', self.d, p)[0])
                    p += 4
                entries.append(('value', name, v))
            elif t == 2:
                name, p = self.asciiz(p)
                arr, p = self.array(p)
                entries.append(('array', name, arr))
            elif t == 3:
                name, p = self.asciiz(p)
                entries.append(('extern', name, None))
            elif t == 4:
                name, p = self.asciiz(p)
                entries.append(('delete', name, None))
            else:
                raise ValueError('entry type %d at %d' % (t, p))
        return parent, entries

    def find(self, path):
        p = 16
        for part in [x for x in path.split('/') if x]:
            _, entries = self.body(p)
            hit = [e for e in entries if e[0] == 'class' and e[1].lower() == part.lower()]
            if not hit:
                raise KeyError(part)
            p = hit[0][2]
        return p

    def dump(self, name, p, depth, ind=''):
        parent, entries = self.body(p)
        lines = [ind + 'class ' + name + (': ' + parent if parent else '') + ' {']
        for kind, n, v in entries:
            if kind == 'class':
                if depth > 0:
                    lines += self.dump(n, v, depth - 1, ind + '    ')
                else:
                    lines.append(ind + '    class ' + n + ' {...};')
            elif kind == 'value':
                lines.append(ind + '    %s = %s;' % (n, v))
            elif kind == 'array':
                lines.append(ind + '    %s[] = {%s};' % (n, ','.join(v)))
            else:
                lines.append(ind + '    %s %s;' % (kind, n))
        lines.append(ind + '};')
        return lines


def main():
    args = [a for a in sys.argv[1:] if not a.startswith('--')]
    depth = 99
    if '--depth' in sys.argv:
        depth = int(sys.argv[sys.argv.index('--depth') + 1])
        args = [a for a in args if a != str(depth)]
    r = Rap(open(args[0], 'rb').read())
    path = args[1] if len(args) > 1 else ''
    p = r.find(path) if path else 16
    print('\n'.join(r.dump(path.split('/')[-1] or 'root', p, depth)))


if __name__ == '__main__':
    main()
