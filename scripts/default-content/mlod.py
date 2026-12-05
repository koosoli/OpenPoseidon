"""Minimal MLOD (P3DM 28/256) reader and writer for the default-content importers.

Reads every LOD of an MLOD into points, normals, faces (corner point/normal/uv, flags, texture,
material), the TAGG list (raw payloads, in order) and the resolution, and writes it back byte for byte.
Importers change what they need (a face's texture, an added #UVSet# tagg) and leave the rest as read.
"""

import struct


class Lod:
    def __init__(self):
        self.header = b""  # the 28-byte P3DM header after the magic (size, version, counts, flags)
        self.points = b""  # raw point records (x, y, z, flags)
        self.normals = b""
        self.faces = []  # dicts: n, corners [(point, normal, u, v)], flags, texture, material
        self.taggs = []  # (name, payload bytes), #EndOfFile# excluded
        self.resolution = 0.0
        self.point_count = 0

    def positions(self):
        return [struct.unpack_from("<fff", self.points, i * 16) for i in range(self.point_count)]


def _cstr(data, at):
    end = data.index(b"\0", at)
    return data[at:end].decode("latin-1"), end + 1


def read(data):
    """(file header bytes, [Lod])."""
    assert data[:4] == b"MLOD", "not an MLOD"
    head = data[:12]
    (count,) = struct.unpack_from("<I", data, 8)
    at = 12
    lods = []
    for _ in range(count):
        lod = Lod()
        assert data[at:at + 4] == b"P3DM", f"LOD magic at {at}"
        size, version, np_, nn, nf, flags = struct.unpack_from("<iiiiii", data, at + 4)
        assert (size, version) == (28, 256), (size, version)
        lod.header = data[at + 4:at + 28]
        lod.point_count = np_
        at += 28
        lod.points = data[at:at + np_ * 16]
        at += np_ * 16
        lod.normals = data[at:at + nn * 12]
        at += nn * 12
        for _ in range(nf):
            (n,) = struct.unpack_from("<i", data, at)
            corners = [struct.unpack_from("<iiff", data, at + 4 + 16 * k) for k in range(4)]
            (fflags,) = struct.unpack_from("<I", data, at + 68)
            texture, at2 = _cstr(data, at + 72)
            material, at2 = _cstr(data, at2)
            lod.faces.append(dict(n=n, corners=corners, flags=fflags, texture=texture, material=material))
            at = at2
        assert data[at:at + 4] == b"TAGG", f"TAGG at {at}"
        at += 4
        while True:
            assert data[at] == 1, f"tagg marker at {at}"
            name, at = _cstr(data, at + 1)
            (length,) = struct.unpack_from("<i", data, at)
            payload = data[at + 4:at + 4 + length]
            at += 4 + length
            if name == "#EndOfFile#":
                break
            lod.taggs.append((name, payload))
        (lod.resolution,) = struct.unpack_from("<f", data, at)
        at += 4
        lods.append(lod)
    return head, lods, data[at:]


def write(head, lods, tail=b""):
    out = [head[:8], struct.pack("<I", len(lods))]
    for lod in lods:
        out.append(b"P3DM")
        out.append(struct.pack("<iiiiii", 28, 256, lod.point_count, len(lod.normals) // 12, len(lod.faces),
                               struct.unpack_from("<i", lod.header, 20)[0]))
        out.append(lod.points)
        out.append(lod.normals)
        for f in lod.faces:
            out.append(struct.pack("<i", f["n"]))
            for c in f["corners"]:
                out.append(struct.pack("<iiff", *c))
            out.append(struct.pack("<I", f["flags"]))
            out.append(f["texture"].encode("latin-1") + b"\0" + f["material"].encode("latin-1") + b"\0")
        out.append(b"TAGG")
        for name, payload in lod.taggs:
            out.append(b"\x01" + name.encode("latin-1") + b"\0" + struct.pack("<i", len(payload)) + payload)
        out.append(b"\x01#EndOfFile#\0" + struct.pack("<i", 0))
        out.append(struct.pack("<f", lod.resolution))
    out.append(tail)
    return b"".join(out)
