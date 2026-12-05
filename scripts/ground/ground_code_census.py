"""GROUND-POM-ALL census: every ground texture code of an OFP world, its share of the land, and the Tidewater kind it
gets (so whether it draws a photographed set with height + parallax) with and without WGR_GROUND_POM_ALL.

    PoseidonTools terrain export-rvw4 <world.wrp> <world.4wvr>      (OPRW -> plain 4WVR, 256 x 256 cells of 50 m)
    python scripts/ground/ground_code_census.py <world.4wvr> [...]

Corner shares: a transition layer (8 letters) counts a quarter for each 2-letter corner, a pure image counts whole.
Land = a cell whose height is above the sea. KIND mirrors TidewaterGround::KindOf at today's defaults
(WGR_GROUND_PBR, WGR_GROUND_ALLMAPS on; dirt off), and with WGR_GROUND_POM_ALL -- keep it in step with TerrainWgpuTidewaterGround.cpp.
"""
import struct
import sys
from collections import Counter
from pathlib import Path

KINDS = ['-', 'sand', 'rock', 'grass', 'forest', 'gravel', 'dirt', 'field', 'moor', 'peat', '', '', 'asphalt']


def kind_today(c, pom_all=False):
    if pom_all:
        # GROUND-POM-ALL: the codes no kind took whose look a photographed set carries
        if c == 'mt':
            return 7
        if c in ('ta', 'tb', 'tc', 'td', 'te'):
            return 8
        if c == 'm3':
            return 3
    if c in ('ps', 'pi'):
        return 1
    if c in ('tn', 'tt', 'tv'):
        return 3
    if c in ('pl', 'pb', 'j1'):
        return 4
    if c in ('p4', 't1', 'b1', 'trava2', 'trava3', 'blita2', 'blita3'):
        return 3
    if c == 'zbh':
        return 7
    if c in ('j9', 't9', 'u2', 'e2', 'l4'):
        return 8
    if c in ('k5', 'h5'):
        return 9
    if c in ('pt', 'pole1', 'pole2', 'pol', 'sp'):
        return 7
    if c in ('l1', 'lom2'):
        return 2
    if len(c) == 3 and c.startswith('rw'):
        return 12
    if c == 'sz':
        return 5
    if len(c) == 2 and c[0] == 's':
        return 2
    return 0


def corners(base):
    return [base[i:i + 2] for i in range(0, 8, 2)] if len(base) == 8 else [base]


def census(path):
    b = Path(path).read_bytes()
    assert b[:4] == b'4WVR', path
    sx, sy = struct.unpack_from('<ii', b, 4)
    n = sx * sy
    heights = struct.unpack_from(f'<{n}h', b, 12)
    tex = struct.unpack_from(f'<{n}H', b, 12 + 2 * n)
    off = 12 + 4 * n
    names = [b[off + 32 * i: off + 32 * (i + 1)].split(b'\0')[0].decode('latin1').lower() for i in range(512)]
    share = Counter()
    land = 0
    for h, t in zip(heights, tex):
        if h <= 0:
            continue
        land += 1
        base = names[t].replace('/', '\\').rsplit('\\', 1)[-1].split('.')[0]
        cs = corners(base)
        for c in cs:
            share[c] += 1.0 / len(cs)
    return land, share, names


def main():
    for p in sys.argv[1:]:
        land, share, names = census(p)
        world = Path(p).stem
        print(f'## {world}: {land} land cells')
        print('| code | share of land | kind today | photo + POM today | GROUND-POM-ALL |')
        print('|---|---|---|---|---|')
        for c, v in share.most_common():
            k = kind_today(c)
            k2 = kind_today(c, True)
            after = f'photo {KINDS[k2]}' if k2 else 'own relief (from its image)'
            print(f'| {c} | {100 * v / land:.2f} % | {KINDS[k]} | {"yes" if k else "NO"} | {after if k2 != k or not k else "unchanged"} |')
        flat = sum(v for c, v in share.items() if kind_today(c) == 0)
        print(f'flat (no POM) today: {100 * flat / land:.1f} % of the land\n')


if __name__ == '__main__':
    main()
