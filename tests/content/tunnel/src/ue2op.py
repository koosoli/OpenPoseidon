"""Ein Unreal-/Fab-Paket mit einem Aufruf nach Open Poseidon (MrDudeX, 15.11.2026) -- die Ladeschicht fuer Unreal.

Voraussetzung ist nur der Export aus Unreal (ue_export_tunnel.py ueber ueexport.ps1: meshes\\*.fbx, textures\\*.tga,
meshes.json, materials.json). Danach baut dieses Skript ein eigenes Add-on, unabhaengig vom Tunnel:

  1. Modelle -> npz        fab_extract.py (mit Blender, wenn --blender angegeben; sonst der FBX-Leser fbx_lesen.py)
  2. Texturplan            je Material und Schicht eine Kurzbezeichnung mNN (stage\\texplan.json)
  3. Texturen              fab_textures.py: Farbe (DXT1/DXT5), Normalen (_nohq), Parallax-Hoehe
  4. Materialien           fab_rvmat.py: Glanz (SMDI) und Leuchten als .rvmat, CfgTextureToMaterial
  5. Objekte               ue_objekte.py: ein Editor-Objekt je Modell mit Fernstufen und Kollision; grosse und
                           begehbare Modelle (Hoehlen, Photogrammetrie) als Kacheln mit Roadway und Voxel-Kollision
  6. Add-on                <arbeit>\\@<Mod>\\AddOns\\<praefix>.pbo (MLOD, Texturen im selben PBO) + Lizenzdatei

    python ue2op.py <ue-export> <arbeit> --praefix op_khs_lava --klasse OP_KhsLava --titel "KHS Lava-Hoehle"
                    [--lizenz fab-standard|cc0|cc-by] [--quelle "Name; Verkaeufer; URL; Hinweis"]
                    [--begehbar "SM_Cave*;SM_Lava*"] [--gross-m 12] [--massstab 1.0] [--muster SM_Rock* ...]
                    [--max-dreiecke 400000]  (Photogrammetrie: je Modell vorher vereinfachen)
                    [--unter 3]  (Hoehle unter der Erde: Oberkante 3 m unter dem Gelaende, Gelaendeloecher,
                                  Oeffnungen zum Himmel als sichtbare Loecher)
                    [--blender <blender.exe>] [--mod @OP_KhsLava] [--schritte 1-6]

Die Zwischenstaende bleiben im Arbeitsordner (npz\\, stage\\, addon\\); fertige Texturen werden nicht neu gebaut.
Fab-Inhalt (Regel 1g): Arbeitsordner und Add-on nur lokal (H:\\OpenPoseidonAssets\\fab\\<paket>\\), nie in git; zum
Weitergeben ODOL + LICENSE-FAB.md (fabbau.ps1 bzw. PoseidonTools), sobald der ODOL-Konverter repariert ist.
"""
import argparse
import json
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent


def run(args, env, log):
    print('>', ' '.join(str(a) for a in args), flush=True)
    r = subprocess.run([str(a) for a in args], env=env, cwd=str(HERE), stdout=subprocess.PIPE,
                       stderr=subprocess.STDOUT, text=True, encoding='utf-8', errors='replace')
    log.write(r.stdout)
    tail = r.stdout.strip().splitlines()[-4:]
    for line in tail:
        print('  ', line, flush=True)
    if r.returncode != 0:
        raise SystemExit(f'Schritt fehlgeschlagen ({r.returncode}): {args[1] if len(args) > 1 else args[0]}')


def texplan(exp, npzdir, stage, pats):
    """Je benutztem Material und Schicht (A, B) eine Kurzbezeichnung mNN -- wie fab_demo.py, ohne die Szene."""
    import fnmatch

    import numpy as np
    sys.path.insert(0, str(HERE))
    import fab_demo as fd
    mats = json.loads((exp / 'materials.json').read_text(encoding='utf-8'))
    used = []
    for f in sorted(npzdir.glob('*.npz')):
        if pats and not any(fnmatch.fnmatch(f.stem, p) for p in pats) and not re.search(r'_LOD\d+$', f.stem):
            continue
        for s in np.load(f)['slots']:
            s = str(s)
            if s and s not in used:
                used.append(s)
    plan, k = [], 0
    for m in used:
        base = m
        if base not in mats:
            alt = re.sub(r'(\d\d)[b-z]$', r'\1a', m)
            base = alt if alt in mats else m
        lay = fd.mat_layers(mats.get(base, {}))
        for L in sorted(lay):
            plan.append({'short': f'm{k:02d}', 'mat': m, 'base': base, 'layer': L})
            k += 1
    (stage / 'texplan.json').write_text(json.dumps(plan, indent=1), encoding='utf-8')
    return plan


LICENSE_FAB = """# {titel} -- Lizenz

Dieses Paket ist NICHT Teil von OpenPoseidon und steht NICHT unter der GPL.

Inhalt: umgewandelte Modelle und Texturen aus dem Fab-Angebot

{quelle}

Die Inhalte unterliegen der Fab-EULA (Standard License). Sie duerfen nur als Teil von OpenPoseidon / CWA-CE benutzt
werden. Herausloesen, Umwandeln zurueck in ein bearbeitbares Format und Weiterverwenden ausserhalb des Spiels sind
nicht erlaubt (Fab-EULA 4(c), 6(b)(iii)). Erstellt mit ue2op.py (MrDudeX).
"""


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('export')
    ap.add_argument('arbeit')
    ap.add_argument('--praefix', required=True)
    ap.add_argument('--klasse', required=True)
    ap.add_argument('--titel', default='')
    ap.add_argument('--lizenz', default='fab-standard')
    ap.add_argument('--quelle', default='')
    ap.add_argument('--begehbar', default='')
    ap.add_argument('--gross-m', default='12')
    ap.add_argument('--massstab', default='1.0')
    ap.add_argument('--max-dreiecke', default='0')
    ap.add_argument('--roehre', default='', help='kleine Roehre aus Bausatzteilen: 1 oder boden=..;wand=..;decke=..;laenge=..')
    ap.add_argument('--max-textur', default='2048', help='Kantenlaenge der Farb- und Normalentexturen (Tunnel: 4096)')
    ap.add_argument('--unter', default='', help='Hoehle unter der Erde: Oberkante so viele m unter dem Gelaende')
    ap.add_argument('--muster', nargs='*', default=[])
    ap.add_argument('--blender', default='')
    ap.add_argument('--mod', default='')
    ap.add_argument('--schritte', default='1-6')
    a = ap.parse_args()
    exp, work = Path(a.export).resolve(), Path(a.arbeit).resolve()
    npzdir, stage, addon = work / 'npz', work / 'stage', work / 'addon'
    for d in (npzdir, stage, addon):
        d.mkdir(parents=True, exist_ok=True)
    lo, hi = (int(x) for x in a.schritte.split('-')) if '-' in a.schritte else (int(a.schritte), int(a.schritte))
    steps = range(lo, hi + 1)
    titel = a.titel or a.klasse
    env = dict(os.environ, PYTHONIOENCODING='utf-8', OP_FAB_PREFIX=a.praefix, OP_FAB_CLS=a.klasse,
               OP_FAB_LICENCE=a.lizenz, OP_FAB_SCALE=a.massstab, OP_FAB_ALPHA_EXPORT='1',
               OP_UE_PREFIX=a.praefix, OP_UE_TEX=a.praefix, OP_UE_CLS=a.klasse, OP_UE_GRUPPEN='pfad',
               OP_UE_TITEL=titel, OP_UE_BEGEHBAR=a.begehbar, OP_UE_GROSS_M=a.gross_m, OP_UE_MAX_DREIECKE=a.max_dreiecke, OP_FAB_MAX_BASE=a.max_textur, OP_FAB_MAX_NRM=a.max_textur, OP_FAB_MAX_TRI=a.max_dreiecke, OP_UE_UNTER_M=a.unter, OP_UE_ROEHRE=a.roehre,
               OP_UE_QUELLE=a.quelle.split(';')[-1].strip() if a.quelle else '')
    py = sys.executable
    with open(work / 'ue2op.log', 'a', encoding='utf-8') as log:
        if 1 in steps:
            fbx = sorted((exp / 'meshes').glob('*.fbx'))
            todo = [f for f in fbx if not (npzdir / (f.stem + '.npz')).exists()]
            print(f'1 Modelle: {len(fbx)} FBX, {len(todo)} noch ohne npz', flush=True)
            if todo:
                if a.blender:
                    run([a.blender, '-b', '--python', HERE / 'fab_extract.py', '--', exp, npzdir], env, log)
                else:
                    run([py, HERE / 'fab_extract.py', exp, npzdir], dict(env, OP_FAB_EXTRACT='python'), log)
        if 2 in steps:
            plan = texplan(exp, npzdir, stage, a.muster)
            print(f'2 Texturplan: {len(plan)} Material-Schichten', flush=True)
            cfg = stage / 'config.cpp'
            if not cfg.exists():
                cfg.write_text('// Stage fuer ue2op.py: nur der CfgTextureToMaterial-Block (fab_rvmat.py)\n', encoding='latin-1')
            q = '\n'.join(f'- {x.strip()}' for x in a.quelle.split(';') if x.strip()) or '- (Quelle nicht angegeben)'
            if a.lizenz == 'fab-standard':
                (stage / 'LICENSE-FAB.md').write_text(LICENSE_FAB.format(titel=titel, quelle=q), encoding='utf-8')
            else:
                (stage / 'QUELLE.txt').write_text(f'{titel}\nLizenz: {a.lizenz}\n{q}\n', encoding='utf-8')
        if 3 in steps:
            run([py, HERE / 'fab_textures.py', exp, stage], env, log)
            print(f'3 Texturen: {len(list(stage.glob("m*.paa")))} PAA', flush=True)
        if 4 in steps:
            run([py, HERE / 'fab_rvmat.py', exp, stage], env, log)
        if 5 in steps:
            run([py, HERE / 'ue_objekte.py', exp, npzdir, stage, addon] + a.muster, env, log)
        if 6 in steps:
            mod = work / (a.mod or f'@{a.klasse}') / 'AddOns'
            mod.mkdir(parents=True, exist_ok=True)
            shutil.copy2(addon / f'{a.praefix}.pbo', mod / f'{a.praefix}.pbo')
            for lic in ('LICENSE-FAB.md', 'QUELLE.txt'):
                if (stage / lic).exists():
                    shutil.copy2(stage / lic, mod.parent / lic)
            print(f'6 Add-on: {mod / (a.praefix + ".pbo")} ({(mod / (a.praefix + ".pbo")).stat().st_size // 1024} KB)')
            print((addon / 'bericht.txt').read_text(encoding='utf-8').split('\n\nHinweise')[0])


if __name__ == '__main__':
    main()
