"""Selbsttest der Unreal-Ladeschicht ue2op.py ohne Unreal und ohne Spiel (MrDudeX, 15.11.2026).

Baut einen kuenstlichen Unreal-Export und schickt ihn durch die ganze Kette:
  * FBX-Modelle (Pfad als Argument, z. B. die CC0-Modelle von KayKit "City Builder Bits" -- github.com/KayKit-Game-
    Assets): Einzelobjekte mit Fernstufen;
  * eine erzeugte Lava-Roehre (80 m, ~190 000 Dreiecke, Boden, verrauschte Wand) als npz: steht fuer die
    Photogrammetrie-Hoehle -- Kacheln, Roadway, Voxel-Kollision;
  * Texturen: Farbe, Normalen (DirectX wie Unreal), ORMH.
Danach werden die MLODs gelesen und geprueft: Ecken je Sicht-LOD <= 30 000 (ODOL v7), Komponenten <= 999,
Roadway und Kollision vorhanden, PBO enthaelt Texturen, Materialien, Lizenzdatei, Aufbau-Skript.

    python ue2op_test.py <ordner-mit-fbx> <arbeitsordner>
"""
import json
import math
import shutil
import struct
import subprocess
import sys
from pathlib import Path

import numpy as np
from PIL import Image

HERE = Path(__file__).resolve().parent
FAILS = []


def check(ok, msg):
    print(('PASS  ' if ok else 'FAIL  ') + msg, flush=True)
    if not ok:
        FAILS.append(msg)


def roehre(n_len=400, n_umf=240, laenge=80.0, r=5.0, seed=3, skylight=True):
    """Lava-Roehre entlang Unreal-x (vorn), Boden flach bei z = 0, Normalen nach innen. -> npz-Felder."""
    rng = np.random.default_rng(seed)
    x = np.linspace(0, laenge, n_len)
    a = np.linspace(0, 2 * math.pi, n_umf + 1)[:-1]
    noise = rng.normal(0, 0.12, (n_len, n_umf))
    for _ in range(3):  # glaetten
        noise = (noise + np.roll(noise, 1, 0) + np.roll(noise, -1, 0) + np.roll(noise, 1, 1) + np.roll(noise, -1, 1)) / 5
    noise *= 3
    bend = 6 * np.sin(x / laenge * math.pi)  # leichte Kurve nach rechts
    rr = r + noise
    y = bend[:, None] + rr * np.cos(a)[None, :]
    z = r + rr * np.sin(a)[None, :]
    z = np.maximum(z, 0.15 + 0.05 * noise)  # flacher Boden
    P = np.stack([np.repeat(x[:, None], n_umf, 1), y, z], -1).reshape(-1, 3)
    uv = np.stack([np.repeat(x[:, None] / 4, n_umf, 1), np.repeat(a[None, :] / (2 * math.pi) * 8, n_len, 0)], -1).reshape(-1, 2)
    T = []
    for i in range(n_len - 1):
        for j in range(n_umf):
            j2 = (j + 1) % n_umf
            p0, p1, p2, p3 = i * n_umf + j, i * n_umf + j2, (i + 1) * n_umf + j, (i + 1) * n_umf + j2
            T += [(p0, p2, p1), (p1, p2, p3)]
    T = np.array(T, np.int64)
    fn = np.cross(P[T[:, 1]] - P[T[:, 0]], P[T[:, 2]] - P[T[:, 0]])
    N = np.zeros_like(P)
    np.add.at(N, T.reshape(-1), np.repeat(fn, 3, 0))
    N /= np.linalg.norm(N, axis=1, keepdims=True) + 1e-12
    c = np.stack([P[:, 0], bend.repeat(n_umf), np.full(len(P), r)], 1)
    inward = np.einsum('ij,ij->i', N, c - P) > 0
    N[~inward] *= -1
    # Wicklung wie fab_extract (cross . n > 0)
    fn = np.cross(P[T[:, 1]] - P[T[:, 0]], P[T[:, 2]] - P[T[:, 0]])
    flip = np.einsum('ij,ij->i', fn, N[T].mean(1)) < 0
    T[flip] = T[flip][:, ::-1]
    if skylight:  # eingestuerzte Decke: Dreiecke oben zwischen x 30 und 36 m entfernen
        c = P[T].mean(1)
        T = T[~((c[:, 0] > 30) & (c[:, 0] < 36) & (c[:, 2] > r + 2.5))]
    return dict(pos=P.astype(np.float32), nrm=N.astype(np.float16), uv=uv.astype(np.float32), tri=T.astype(np.int32),
                va=np.ones(len(P), np.float16), slot=np.zeros(len(T), np.int16), slots=np.array(['MI_LavaRock']))


def read_mlod(b):
    """MLOD (SP3X wie fab_demo.lod_bytes) -> [(Aufloesung, Punkte, Flaechen, Komponenten, Texturen)]."""
    assert b[:4] == b'MLOD'
    n = struct.unpack('<I', b[8:12])[0]
    o = 12
    out = []
    for _ in range(n):
        assert b[o:o + 4] == b'SP3X', b[o:o + 4]
        hs, _v, npt, nn, nf, _f = struct.unpack('<6i', b[o + 4:o + 28])
        o += 28
        o += npt * 16 + nn * 12
        texs = set()
        for k in range(nf):
            tex = b[o:o + 32].split(b'\0')[0]
            texs.add(tex.decode('latin-1'))
            o += 32 + 4 + 4 * 16 + 4
        assert b[o:o + 4] == b'TAGG'
        o += 4
        comps = 0
        while True:
            name = b[o:o + 64].split(b'\0')[0].decode('latin-1')
            size = struct.unpack('<i', b[o + 64:o + 68])[0]
            o += 68 + size
            if name.startswith('Component'):
                comps += 1
            if name == '#EndOfFile#':
                break
        res = struct.unpack('<f', b[o:o + 4])[0]
        o += 4
        out.append((res, npt, nf, comps, texs))
    return out


def main():
    fbxdir, work = Path(sys.argv[1]), Path(sys.argv[2])
    if work.exists():
        shutil.rmtree(work)
    exp = work / 'ue-export'
    (exp / 'meshes').mkdir(parents=True)
    (exp / 'textures').mkdir()
    names = ['bench', 'building_F', 'watertower', 'streetlight', 'car_police']
    meshes = {}
    for n in names:
        f = fbxdir / f'{n}.fbx'
        if f.exists():
            shutil.copy2(f, exp / 'meshes' / f'SM_{n}.fbx')
            meshes[f'SM_{n}'] = {'path': f'/Game/KayKit/Props/SM_{n}.SM_{n}', 'slots': [{'slot': 'citybits_texture', 'material': 'citybits_texture'}]}
    atlas = next(iter(fbxdir.parent.glob('texture/*.png')), None)
    if atlas:
        Image.open(atlas).convert('RGBA').save(exp / 'textures' / 'T_citybits.tga')
    # Lava-Gestein: Farbe, Normalen (DirectX), ORMH -- erzeugt
    rng = np.random.default_rng(1)
    h = rng.random((512, 512))
    for _ in range(6):
        h = (h + np.roll(h, 1, 0) + np.roll(h, 1, 1) + np.roll(h, -1, 0) + np.roll(h, -1, 1)) / 5
    h = (h - h.min()) / (np.ptp(h) + 1e-9)
    col = np.stack([40 + 50 * h, 30 + 35 * h, 28 + 30 * h, np.full_like(h, 255)], -1).astype(np.uint8)
    Image.fromarray(col).save(exp / 'textures' / 'T_LavaRock_BaseColor.tga')
    gx, gy = np.gradient(h * 8)
    nrm = np.stack([-gx, gy, np.ones_like(h)], -1)  # DirectX: G nach unten -> +gy
    nrm /= np.linalg.norm(nrm, axis=-1, keepdims=True)
    Image.fromarray(((nrm * 0.5 + 0.5) * 255).astype(np.uint8)).save(exp / 'textures' / 'T_LavaRock_Normal.tga')
    ormh = np.stack([200 + 55 * h, 180 + 40 * h, np.zeros_like(h), 255 * h], -1).astype(np.uint8)
    Image.fromarray(ormh).save(exp / 'textures' / 'T_LavaRock_ORMH.tga')
    mats = {'citybits_texture': {'BaseColor': {'path': '/Game/KayKit/T_citybits', 'file': 'T_citybits.tga'}},
            'MI_LavaRock': {'BaseColor': {'path': '/Game/Cave/T_LavaRock_BaseColor', 'file': 'T_LavaRock_BaseColor.tga'},
                            'Normal': {'path': '/Game/Cave/T_LavaRock_Normal', 'file': 'T_LavaRock_Normal.tga'},
                            'ORMH': {'path': '/Game/Cave/T_LavaRock_ORMH', 'file': 'T_LavaRock_ORMH.tga'},
                            '_blend': 'BLEND_OPAQUE'}}
    meshes['SM_LavaTube'] = {'path': '/Game/Cave/Meshes/SM_LavaTube.SM_LavaTube', 'slots': [{'slot': 'MI_LavaRock', 'material': 'MI_LavaRock'}]}
    (exp / 'meshes.json').write_text(json.dumps(meshes, indent=1))
    (exp / 'materials.json').write_text(json.dumps(mats, indent=1))
    (work / 'arbeit' / 'npz').mkdir(parents=True)
    np.savez_compressed(work / 'arbeit' / 'npz' / 'SM_LavaTube.npz', **roehre())
    r = subprocess.run([sys.executable, HERE / 'ue2op.py', exp, work / 'arbeit', '--praefix', 'op_test_ue2op',
                        '--klasse', 'OP_TestUe2op', '--titel', 'ue2op-Selbsttest', '--lizenz', 'cc0',
                        '--quelle', 'KayKit City Builder Bits; Kay Lousberg; CC0; erzeugte Lava-Roehre', '--unter', '3'],
                       cwd=HERE)
    check(r.returncode == 0, 'ue2op.py ohne Fehler')
    add = work / 'arbeit' / 'addon'
    bericht = (add / 'bericht.txt').read_text(encoding='utf-8') if (add / 'bericht.txt').exists() else ''
    print(bericht)
    p3d = sorted(add.glob('*.p3d'))
    check(len(p3d) >= len(names), f'{len(p3d)} Modelle geschrieben')
    worst_v, worst_c = 0, 0
    tiles = [p for p in p3d if '_t' in p.stem and p.stem.startswith('sm_lavatube')]
    eing = [p for p in p3d if p.stem.startswith('sm_lavatube_e')]
    check(len(eing) == 1, f'Oeffnung zum Himmel erkannt: {len(eing)} (erwartet 1, eingestuerzte Decke bei x 30-36 m)')
    for p in p3d:
        lods = read_mlod(p.read_bytes())
        vis = [l for l in lods if l[0] < 1000]
        for l in vis:
            worst_v = max(worst_v, l[1])
        for l in lods:
            worst_c = max(worst_c, l[3])
        if p in tiles:
            check(any(abs(l[0] - 3e15) < 1e12 for l in lods), f'{p.stem}: Roadway vorhanden')
            check(any(abs(l[0] - 1e13) < 1e9 and l[3] > 0 for l in lods), f'{p.stem}: Kollision ({max(l[3] for l in lods)} Quader)')
            check(len(vis) >= 2, f'{p.stem}: {len(vis)} Sicht-LODs ({", ".join(str(l[1]) for l in vis)} Punkte)')
            check(b'terrain_hole_hidden' in p.read_bytes() and b'terrain_hole_ceiling' in p.read_bytes(),
                  f'{p.stem}: verdecktes Gelaendeloch mit Decke')
        elif p.stem != 'op_ue_anker':
            print(f'  {p.stem}: Sicht-LODs ' + ', '.join(f'{l[0]:g}:{l[2]} Flaechen' for l in vis))
    check(len(tiles) >= 4, f'Lava-Roehre in {len(tiles)} Kacheln')
    check(worst_v <= 32000, f'hoechstens {worst_v} Punkte je Sicht-LOD (ODOL v7: 16-Bit)')
    check(worst_c <= 999, f'hoechstens {worst_c} Komponenten je LOD')
    pbo = work / 'arbeit' / '@OP_TestUe2op' / 'AddOns' / 'op_test_ue2op.pbo'
    check(pbo.exists(), f'Add-on {pbo.name}')
    if pbo.exists():
        b = pbo.read_bytes()
        for want in (b'config.cpp', b'm00.paa', b'm00_nohq.paa', b'.rvmat', b'QUELLE.txt', b'gross_sm_lavatube.sqs', b'op_ue_anker.p3d'):
            check(want in b[:200000], f'PBO enthaelt {want.decode()}')
        cfg = (add / 'config.cpp').read_text(encoding='latin-1')
        check('CfgTextureToMaterial' in cfg, 'config.cpp mit CfgTextureToMaterial')
        check('requiredAddons[] = {};' in cfg, 'eigenes Texturpaket (requiredAddons leer)')
        sqs = (add / 'gross_sm_lavatube.sqs').read_text(encoding='latin-1')
        check('- 13.' in sqs or '- 1' in sqs.split('_h = ')[1][:60], 'Aufbau unter der Erde (Absenkung im Skript)')
        check('OP_TestUe2op_SM_LavaTube' in cfg and 'exec ""\\op_test_ue2op\\gross_sm_lavatube.sqs""' in cfg,
              'Aufbau-Objekt der Roehre mit init')
    print(f'\n{len(FAILS)} Fehler')
    sys.exit(1 if FAILS else 0)


if __name__ == '__main__':
    main()
