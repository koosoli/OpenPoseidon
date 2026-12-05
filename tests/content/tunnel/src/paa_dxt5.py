"""DXT5 (BC3) PAA writer in plain Python + numpy, for packs built where PoseidonTools is not at hand (the cloud
session that builds @OP_ForestUpgrade). It writes the file the engine's own encoder writes
(engine/Poseidon/Graphics/Textures/PAAEncoder.cpp WritePAA): the DXT5 magic, the FLAG tagg when any texel is
not fully opaque (without it a cutout classifies OPAQUE and draws solid, see the comment there), no palette,
up to 8 mip levels stored raw (LZO1X only for a level too large for the u24 size field), and the 0/0
terminator. Mips are box-filtered with alpha weighting (as
stb_image_resize2's non-premultiplied RGBA). The block encoder is a plain range fit (bounding-box endpoints
inset by 1/16, nearest palette entry), good for leaf atlases and bark, not a substitute for a tuned encoder.

    python paa_dxt5.py in.png out.paa        # one texture
    python paa_dxt5.py --selftest            # round trip check
"""

import argparse
import struct
import sys
from pathlib import Path

import numpy as np

try:  # Pillow nur fuer Dateien; paa_bytes nimmt auch ein numpy-Feld (Blender hat kein Pillow)
    from PIL import Image
except ImportError:
    Image = None

MAGIC_DXT5 = 0xFF05
MAGIC_DXT1 = 0xFF01
PAA_FLAG_ALPHA = 1
MAX_LEVELS = 8


def _to565(c):
    r = np.clip(np.rint(c[..., 0] * (31.0 / 255.0)), 0, 31).astype(np.uint32)
    g = np.clip(np.rint(c[..., 1] * (63.0 / 255.0)), 0, 63).astype(np.uint32)
    b = np.clip(np.rint(c[..., 2] * (31.0 / 255.0)), 0, 31).astype(np.uint32)
    return (r << 11) | (g << 5) | b


def _from565(v):
    r = ((v >> 11) & 31).astype(np.float32)
    g = ((v >> 5) & 63).astype(np.float32)
    b = (v & 31).astype(np.float32)
    return np.stack([r * 255.0 / 31.0, g * 255.0 / 63.0, b * 255.0 / 31.0], axis=-1)


def _blocks(rgba):
    h, w, _ = rgba.shape
    ph, pw = (h + 3) // 4 * 4, (w + 3) // 4 * 4
    if (ph, pw) != (h, w):
        rgba = np.pad(rgba, ((0, ph - h), (0, pw - w), (0, 0)), mode="edge")
    return rgba.reshape(ph // 4, 4, pw // 4, 4, 4).transpose(0, 2, 1, 3, 4).reshape(-1, 16, 4)


def _encode_chunk(blk):
    n = blk.shape[0]
    out = np.zeros((n, 16), dtype=np.uint8)
    # alpha: 8-value mode with a0 = max > a1 = min; a flat block keeps index 0 (= a0) everywhere
    a = blk[:, :, 3].astype(np.int32)
    a0 = a.max(axis=1)
    a1 = a.min(axis=1)
    w0 = np.array([7, 0, 6, 5, 4, 3, 2, 1], dtype=np.float32)
    pal_a = (w0[None, :] * a0[:, None] + (7 - w0)[None, :] * a1[:, None]) / 7.0  # n,8 (codes 0..7)
    ai = np.abs(a[:, :, None].astype(np.float32) - pal_a[:, None, :]).argmin(axis=2).astype(np.uint64)  # n,16
    ai[a0 == a1] = 0
    abits = np.zeros(n, dtype=np.uint64)
    for i in range(16):
        abits |= ai[:, i] << np.uint64(3 * i)
    out[:, 0] = a0.astype(np.uint8)
    out[:, 1] = a1.astype(np.uint8)
    for b in range(6):
        out[:, 2 + b] = ((abits >> np.uint64(8 * b)) & np.uint64(0xFF)).astype(np.uint8)
    # colour: bounding box inset by 1/16, always the four-colour palette (BC3)
    c = blk[:, :, :3].astype(np.float32)
    mn = c.min(axis=1)
    mx = c.max(axis=1)
    inset = (mx - mn) / 16.0
    e0 = _to565(np.clip(mx - inset, 0, 255))
    e1 = _to565(np.clip(mn + inset, 0, 255))
    # BC3 decodes four colours whatever the order; keep c0 > c1 anyway for decoders that do not know that
    swap = e0 < e1
    c0 = np.where(swap, e1, e0)
    c1 = np.where(swap, e0, e1)
    p0 = _from565(c0)
    p1 = _from565(c1)
    pal = np.stack([p0, p1, (2 * p0 + p1) / 3.0, (p0 + 2 * p1) / 3.0], axis=1)  # n,4,3
    d = ((c[:, :, None, :] - pal[:, None, :, :]) ** 2).sum(axis=3)  # n,16,4
    ci = d.argmin(axis=2).astype(np.uint32)
    ci[c0 == c1] = 0
    cbits = np.zeros(n, dtype=np.uint32)
    for i in range(16):
        cbits |= ci[:, i] << np.uint32(2 * i)
    out[:, 8] = (c0 & 0xFF).astype(np.uint8)
    out[:, 9] = (c0 >> 8).astype(np.uint8)
    out[:, 10] = (c1 & 0xFF).astype(np.uint8)
    out[:, 11] = (c1 >> 8).astype(np.uint8)
    for b in range(4):
        out[:, 12 + b] = ((cbits >> np.uint32(8 * b)) & 0xFF).astype(np.uint8)
    return out


def bc3_encode(rgba):
    blk = _blocks(np.ascontiguousarray(rgba, dtype=np.uint8))
    parts = [_encode_chunk(blk[i:i + 65536]) for i in range(0, blk.shape[0], 65536)]
    return np.concatenate(parts).tobytes()


def bc3_decode(data, w, h):
    """Reference decoder for the self-test (and for checking a written file)."""
    bw, bh = (w + 3) // 4, (h + 3) // 4
    raw = np.frombuffer(data, dtype=np.uint8).reshape(bh * bw, 16)
    a0 = raw[:, 0].astype(np.float32)
    a1 = raw[:, 1].astype(np.float32)
    abits = np.zeros(raw.shape[0], dtype=np.uint64)
    for b in range(6):
        abits |= raw[:, 2 + b].astype(np.uint64) << np.uint64(8 * b)
    w0 = np.array([7, 0, 6, 5, 4, 3, 2, 1], dtype=np.float32)
    pal8 = (w0[None, :] * a0[:, None] + (7 - w0)[None, :] * a1[:, None]) / 7.0
    w6 = np.array([5, 0, 4, 3, 2, 1], dtype=np.float32)
    pal6 = np.concatenate([(w6[None, :] * a0[:, None] + (5 - w6)[None, :] * a1[:, None]) / 5.0,
                           np.zeros((raw.shape[0], 1)), np.full((raw.shape[0], 1), 255.0)], axis=1)
    pala = np.where((a0 > a1)[:, None], pal8, pal6)
    ai = np.stack([((abits >> np.uint64(3 * i)) & np.uint64(7)).astype(np.int64) for i in range(16)], axis=1)
    alpha = np.take_along_axis(pala, ai, axis=1)
    c0 = raw[:, 8].astype(np.uint32) | (raw[:, 9].astype(np.uint32) << 8)
    c1 = raw[:, 10].astype(np.uint32) | (raw[:, 11].astype(np.uint32) << 8)
    p0, p1 = _from565(c0), _from565(c1)
    pal = np.stack([p0, p1, (2 * p0 + p1) / 3.0, (p0 + 2 * p1) / 3.0], axis=1)
    cbits = np.zeros(raw.shape[0], dtype=np.uint32)
    for b in range(4):
        cbits |= raw[:, 12 + b].astype(np.uint32) << np.uint32(8 * b)
    ci = np.stack([((cbits >> np.uint32(2 * i)) & 3).astype(np.int64) for i in range(16)], axis=1)
    rgb = np.take_along_axis(pal, ci[:, :, None].repeat(3, axis=2), axis=1)
    px = np.concatenate([rgb, alpha[:, :, None]], axis=2)
    img = px.reshape(bh, bw, 4, 4, 4).transpose(0, 2, 1, 3, 4).reshape(bh * 4, bw * 4, 4)
    return np.clip(np.rint(img[:h, :w]), 0, 255).astype(np.uint8)


def mip_chain(rgba, levels=MAX_LEVELS):
    out = [rgba]
    cur = rgba.astype(np.float32)
    while len(out) < levels and (cur.shape[0] > 1 or cur.shape[1] > 1):
        h, w = cur.shape[:2]
        nh, nw = max(h // 2, 1), max(w // 2, 1)
        c = cur[: nh * (h // nh), : nw * (w // nw)].reshape(nh, h // nh, nw, w // nw, 4)
        a = c[..., 3:4]
        wsum = a.sum(axis=(1, 3))
        rgb = np.where(wsum > 0, (c[..., :3] * a).sum(axis=(1, 3)) / np.maximum(wsum, 1e-6), c[..., :3].mean(axis=(1, 3)))
        alpha = a.mean(axis=(1, 3))
        cur = np.concatenate([rgb, alpha], axis=2)
        out.append(np.clip(np.rint(cur), 0, 255).astype(np.uint8))
    return out


def bc1_encode(rgba):
    """DXT1 (BC1) = die Farbhaelfte der BC3-Bloecke: c0 >= c1, und bei c0 == c1 stehen alle Indizes auf 0 (= c0),
    das ist in beiden BC1-Arten dieselbe Farbe. Nur fuer deckende Texturen."""
    return np.frombuffer(bc3_encode(rgba), np.uint8).reshape(-1, 16)[:, 8:].tobytes()


def paa_bytes(img, dxt1=False):
    if isinstance(img, np.ndarray):
        rgba = img if img.shape[2] == 4 else np.concatenate([img, np.full(img.shape[:2] + (1,), 255, np.uint8)], 2)
        rgba = np.ascontiguousarray(rgba, dtype=np.uint8)
    else:
        rgba = np.asarray(img.convert("RGBA"), dtype=np.uint8)
    buf = bytearray(struct.pack("<H", MAGIC_DXT1 if dxt1 else MAGIC_DXT5))
    if not dxt1 and (rgba[..., 3] != 255).any():
        buf += b"GGAT" + b"GALF" + struct.pack("<II", 4, PAA_FLAG_ALPHA)
    buf += struct.pack("<H", 0)
    for level in mip_chain(rgba):
        data = bc1_encode(level) if dxt1 else bc3_encode(level)
        h, w = level.shape[:2]
        flag = 0
        if len(data) >= 1 << 24:
            # The level size is a u24: a 4096x4096 DXT5 level (16 MB) does not fit stored raw (PAAEncoder.cpp
            # writes the wrapped size). Bit 15 of the width marks LZO1X block data (PAADecoder.cpp,
            # Foundation::Lzo1x), which the loader inflates. Without python-lzo, or if it does not shrink
            # enough, the level is left out and the next one becomes the top: half the size, never a bad file.
            try:
                import lzo  # python-lzo (needs liblzo2)
                packed = lzo.compress(data, 1, False)
            except ImportError:
                packed = None
            if packed is None or len(packed) >= 1 << 24:
                print(f"paa_dxt5: {w}x{h} level left out (no python-lzo or still too large); top level is "
                      f"{max(w // 2, 1)}x{max(h // 2, 1)}", file=sys.stderr)
                continue
            data = packed
            flag = 0x8000
        buf += struct.pack("<HH", w | flag, h) + len(data).to_bytes(3, "little") + data
    buf += struct.pack("<HH", 0, 0)
    return bytes(buf)


def write_paa(src, dst):
    Path(dst).write_bytes(paa_bytes(Image.open(src)))


def selftest():
    rng = np.random.default_rng(1)
    yy, xx = np.mgrid[0:64, 0:64]
    img = np.zeros((64, 64, 4), np.uint8)
    img[..., 0] = xx * 4
    img[..., 1] = yy * 4
    img[..., 2] = 128 + rng.integers(-20, 20, (64, 64))
    img[..., 3] = np.where((xx - 32) ** 2 + (yy - 32) ** 2 < 600, 255, 0)
    data = bc3_encode(img)
    assert len(data) == 64 * 64
    back = bc3_decode(data, 64, 64)
    err = np.abs(back[..., :3].astype(int) - img[..., :3].astype(int)).mean()
    aerr = np.abs(back[..., 3].astype(int) - img[..., 3].astype(int)).max()
    assert err < 6.0, err
    assert aerr == 0, aerr
    paa = paa_bytes(Image.fromarray(img))
    assert paa[:2] == struct.pack("<H", MAGIC_DXT5) and paa[2:10] == b"GGATGALF"
    print(f"selftest ok: mean colour error {err:.2f}, alpha exact, {len(paa)} bytes PAA")


if __name__ == "__main__":
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("src", nargs="?")
    ap.add_argument("dst", nargs="?")
    ap.add_argument("--selftest", action="store_true")
    args = ap.parse_args()
    if args.selftest:
        selftest()
    elif args.src and args.dst:
        write_paa(args.src, args.dst)
    else:
        ap.error("give SRC DST or --selftest")
        sys.exit(2)
