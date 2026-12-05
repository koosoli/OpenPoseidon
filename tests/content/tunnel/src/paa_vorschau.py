"""PAA (DXT1/DXT5) -> kleine PNG-Vorschau (Blockmittel der obersten Stufe). python paa_vorschau.py a.paa ... ausordner"""
import struct, sys
from pathlib import Path
import numpy as np
from PIL import Image

def mip0(b):
    magic = struct.unpack_from("<H", b, 0)[0]; o = 2
    while b[o:o + 4] == b"GGAT":
        n = struct.unpack_from("<I", b, o + 8)[0]; o += 12 + n
    npal = struct.unpack_from("<H", b, o)[0]; o += 2 + 3 * npal
    w, h = struct.unpack_from("<HH", b, o); o += 4
    size = b[o] | b[o + 1] << 8 | b[o + 2] << 16; o += 3
    lzo = bool(w & 0x8000); w &= 0x7FFF
    return magic, w, h, b[o:o + size], lzo

def c565(v):
    r = (v >> 11) & 31; g = (v >> 5) & 63; bb = v & 31
    return np.stack([r * 255 // 31, g * 255 // 63, bb * 255 // 31], -1)

for p in sys.argv[1:-1]:
    b = Path(p).read_bytes(); magic, w, h, d, lzo = mip0(b)
    bs = 8 if magic == 0xFF01 else 16
    nb = (w // 4) * (h // 4)
    a = np.frombuffer(d[:nb * bs], np.uint8).reshape(h // 4, w // 4, bs)
    cb = a[..., bs - 8:]
    c0 = cb[..., 0].astype(np.uint16) | cb[..., 1].astype(np.uint16) << 8
    c1 = cb[..., 2].astype(np.uint16) | cb[..., 3].astype(np.uint16) << 8
    img = ((c565(c0).astype(np.uint32) + c565(c1)) // 2).astype(np.uint8)
    im = Image.fromarray(img); im.thumbnail((512, 512))
    out = Path(sys.argv[-1]) / (Path(p).stem + ".png"); im.save(out)
    print(p, hex(magic), w, h, "lzo" if lzo else "", len(d), nb * bs)
