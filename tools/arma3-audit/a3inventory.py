#!/usr/bin/env python3
"""Arma-3-Audit, Phase 0: Inventare 1-6 offline aus der Installation (kein Spielstart, nur lesen).

Aufruf:
  python3 -I a3inventory.py <Arma-3-Ordner> <op_befehle.csv> <Ausgabeordner> [--repo <Repo fuer Inventar 5>]

Liest nur dokumentierte Formate (PBO, raP, Text). Verschluesselte .ebo werden gezaehlt, nicht geoeffnet.
Schreibt CSV-Dateien und zusammenfassung.md in den Ausgabeordner. Belegstufe aller Zahlen: gesehen
(aus den Dateien gezaehlt); Spalten mit "gefolgert" im Namen sind Heuristik.
"""
import csv, os, re, sys, collections, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from a3pbo import Pbo, is_rap, parse_rap, RapClass

SKIP_DIRS = {'!workshop', 'keys', 'battleye', 'dll', 'launcher', 'directx', 'redist', '_commonredist',
             'missions', 'mpmissions'}
TEXT_EXT = ('.sqf', '.sqs', '.fsm', '.hpp', '.h', '.inc', '.ext', '.cpp', '.sqm', '.bikb', '.txt')
SCRIPT_EXT = ('.sqf', '.sqs', '.fsm')
WORD = re.compile(r'[A-Za-z_][A-Za-z0-9_]*')
FEATURES = {
    'dialog': re.compile(r'\b(createDialog|createDisplay|cutRsc|titleRsc)\b', re.I),
    'video': re.compile(r'\.ogv\b|BIS_fnc_playVideo', re.I),
    'gespraech': re.compile(r'\.bikb\b|\bkbTell\b|BIS_fnc_kbTell', re.I),
    'missionsende': re.compile(r'\b(endMission|failMission|BIS_fnc_endMission|BIS_fnc_endMissionServer)\b|type\'?\s*[:=]\s*[\'"](END\d|LOOSE)[\'"]', re.I),
    'speichern': re.compile(r'\b(saveGame|BIS_fnc_saveGame|enableSaving|saveStatus)\b', re.I),
    'aufgaben': re.compile(r'\b(BIS_fnc_taskCreate|createSimpleTask|BIS_fnc_setTask|BIS_fnc_taskSetState)\b', re.I),
    'kamera': re.compile(r'\b(camCreate|BIS_fnc_establishingShot|BIS_fnc_camera)\b', re.I),
    'nachbearbeitung': re.compile(r'\bppEffectCreate\b', re.I),
    'zeus': re.compile(r'curator', re.I),
    'drohne': re.compile(r'\bUAV|_UAV_|UGV', re.I),
    'arsenal': re.compile(r'BIS_fnc_arsenal|arsenal', re.I),
    'respawn': re.compile(r'\brespawn\s*=|BIS_fnc_addRespawn', re.I),
    'revive': re.compile(r'revive', re.I),
    'pylone': re.compile(r'pylon', re.I),
    'aussenlast': re.compile(r'\b(setSlingLoad|ropeCreate)\b', re.I),
    'mehrspieler': re.compile(r'\b(remoteExec|publicVariable|isServer|isDedicated)\b', re.I),
}


def log(*a):
    print(time.strftime('%H:%M:%S'), *a, flush=True)


def find_pbos(root):
    pbos, ebos = [], collections.Counter()
    for d, dirs, files in os.walk(root):
        rel = os.path.relpath(d, root)
        parts = [p.lower() for p in rel.split(os.sep) if p != '.']
        if parts and (parts[0] in SKIP_DIRS or parts[0].startswith('@')):
            dirs[:] = []
            continue
        dirs[:] = [x for x in dirs if x.lower() not in SKIP_DIRS and not x.startswith('@')]
        for f in files:
            fl = f.lower()
            if fl.endswith('.pbo'):
                pbos.append(os.path.join(d, f))
            elif fl.endswith('.ebo'):
                ebos[parts[0] if parts else '.'] += 1
    return sorted(pbos), ebos


def text(b):
    return b.decode('utf-8', 'replace')


def load_op(path):
    op = {}
    with open(path, encoding='utf-8') as fh:
        for r in csv.DictReader(fh):
            op[r['befehl'].lower()] = (r['befehl'], r['status'])
    return op


def strip_comments(s):
    s = re.sub(r'/\*.*?\*/', ' ', s, flags=re.S)
    s = re.sub(r'//[^\n]*', ' ', s)
    return s


def main():
    args = sys.argv[1:]
    repo = None
    if '--repo' in args:
        i = args.index('--repo'); repo = args[i + 1]; del args[i:i + 2]
    a3, op_csv, out = args
    os.makedirs(out, exist_ok=True)
    op = load_op(op_csv)
    pbos, ebos = find_pbos(a3)
    log('PBOs', len(pbos), 'EBOs', sum(ebos.values()))

    cmd_hits = collections.Counter()          # Inventar 1: Token-Aufrufe ueber alle Skripte
    cmd_files = collections.Counter()
    unknown = collections.Counter()           # gefolgert: Bezeichner, die Open Poseidon nicht kennt
    fn_rows = []                              # Inventar 2
    classes = {}                              # Inventar 3: (cfg, name) -> info
    class_use = collections.Counter()
    missions = collections.defaultdict(lambda: {'files': [], 'pbo': ''})  # Inventar 4
    dialogs = collections.Counter()           # Inventar 5
    dialog_missions = collections.defaultdict(set)
    odol = collections.Counter()              # Inventar 6
    odol_samples = {}
    errors = []
    stub_names = {k for k, v in op.items() if v[1] == 'stub'}

    for n, path in enumerate(pbos, 1):
        try:
            p = Pbo(path)
        except Exception as e:
            errors.append((path, 'pbo', str(e))); continue
        if n % 50 == 0:
            log(n, '/', len(pbos), os.path.basename(path))
        pre = p.prefix
        names = p.names()
        lower = [x.lower() for x in names]
        # Missionen: Ordner mit mission.sqm
        mroots = [x[:-len('mission.sqm')].rstrip('\\') for x in lower if x.endswith('mission.sqm')]
        pfh = None
        for name, ln in zip(names, lower):
            full = (pre + '\\' + name) if pre else name
            if ln.endswith('.p3d'):
                try:
                    if pfh is None:
                        pfh = open(path, 'rb')
                    off = p.index[ln][0]; pfh.seek(off); h = pfh.read(8)
                    key = h[:4].decode('latin-1') + ('%d' % int.from_bytes(h[4:8], 'little') if h[:4] == b'ODOL' else '')
                    odol[key] += 1; odol_samples.setdefault(key, full)
                except Exception as e:
                    errors.append((full, 'p3d', str(e)))
                continue
            if ln.endswith('config.bin') or ln.endswith('config.cpp'):
                try:
                    b = p.read(name)
                    if is_rap(b):
                        cfg = parse_rap(b)
                        for cfgname in ('CfgVehicles', 'CfgWeapons', 'CfgAmmo', 'CfgMagazines'):
                            for k, v in (cfg.get(cfgname) or {}).items():
                                if isinstance(v, RapClass):
                                    info = classes.setdefault((cfgname, k.lower()), {'name': k, 'base': v.base})
                                    for fld in ('simulation', 'scope', 'side', 'model', 'displayName', 'vehicleClass',
                                                'initSpeed', 'hit', 'caliber', 'ammo', 'type'):
                                        if fld in v and not isinstance(v[fld], (RapClass, list)):
                                            info[fld] = v[fld]
                                    if v.base:
                                        info['base'] = v.base
                        for tag, cls in (cfg.get('CfgFunctions') or {}).items():
                            if not isinstance(cls, RapClass):
                                continue
                            for cat, c2 in cls.items():
                                if not isinstance(c2, RapClass):
                                    continue
                                for fn, c3 in c2.items():
                                    if isinstance(c3, RapClass):
                                        fn_rows.append({'funktion': '%s_fnc_%s' % (cls.get('tag', tag), fn),
                                                        'datei': c3.get('file', c2.get('file', '')), 'pbo': os.path.basename(path)})
                except Exception as e:
                    errors.append((full, 'config', str(e)))
                continue
            if not ln.endswith(TEXT_EXT):
                continue
            mroot = next((m for m in mroots if ln.startswith(m + '\\') or (m == '' and True)), None)
            try:
                b = p.read(name)
            except Exception as e:
                errors.append((full, 'read', str(e))); continue
            if ln.endswith('.sqm') and is_rap(b):
                try:
                    sqm = parse_rap(b)
                    s = repr(sqm)
                except Exception as e:
                    errors.append((full, 'sqm', str(e))); s = ''
            else:
                s = text(b)
            if mroot is not None:
                key = (pre + '\\' + mroot) if mroot else pre
                missions[key]['files'].append((ln, s)); missions[key]['pbo'] = os.path.basename(path)
            if ln.endswith('.sqm'):
                for t in re.findall(r"type'?\s*[:=]\s*['\"]([A-Za-z0-9_]+)['\"]", s):
                    class_use[t.lower()] += 1
            if ln.endswith(SCRIPT_EXT) or ln.endswith(('.sqm', '.ext', '.hpp', '.inc', '.h')):
                code = strip_comments(s)
                seen = set()
                for w in WORD.findall(code):
                    lw = w.lower()
                    if lw in op:
                        if ln.endswith(SCRIPT_EXT):
                            cmd_hits[lw] += 1; seen.add(lw)
                    elif ln.endswith(SCRIPT_EXT) and not w.startswith('_') and '_fnc_' not in lw and not lw.startswith(('bis_', 'bin_', 'a3_')) \
                            and re.match(r'^[a-z]+[A-Z][A-Za-z0-9]*$', w):
                        unknown[w] += 1
                for lw in seen:
                    cmd_files[lw] += 1
                for m in re.finditer(r'\b(?:createDialog|createDisplay|cutRsc|titleRsc)\b\s*\[?\s*"([A-Za-z0-9_]+)"', code):
                    dialogs[m.group(1)] += 1
                    if mroot is not None:
                        dialog_missions[m.group(1)].add((pre + '\\' + mroot) if mroot else pre)

        if pfh is not None:
            pfh.close()
    log('Auswertung')
    # ---- Inventar 1
    with open(os.path.join(out, 'inv1_befehle.csv'), 'w', newline='', encoding='utf-8') as fh:
        w = csv.writer(fh); w.writerow(['befehl', 'status_open_poseidon', 'aufrufe_in_installation', 'dateien'])
        for lw, (name, st) in sorted(op.items(), key=lambda kv: -cmd_hits[kv[0]]):
            w.writerow([name, st, cmd_hits[lw], cmd_files[lw]])
    with open(os.path.join(out, 'inv1_unbekannt_gefolgert.csv'), 'w', newline='', encoding='utf-8') as fh:
        w = csv.writer(fh); w.writerow(['bezeichner_gefolgert', 'vorkommen'])
        for k, c in unknown.most_common():
            if c >= 3:
                w.writerow([k, c])
    # ---- Inventar 2
    stub_re = re.compile(r'\b(' + '|'.join(sorted(map(re.escape, stub_names), key=len, reverse=True)) + r')\b', re.I) if stub_names else None
    with open(os.path.join(out, 'inv2_funktionen.csv'), 'w', newline='', encoding='utf-8') as fh:
        w = csv.writer(fh); w.writerow(['funktion', 'datei', 'pbo'])
        for r in sorted(fn_rows, key=lambda r: r['funktion'].lower()):
            w.writerow([r['funktion'], r['datei'], r['pbo']])
    # ---- Inventar 3
    def kind(cfg, info):
        sim = str(info.get('simulation', '')).lower()
        return sim or cfg
    with open(os.path.join(out, 'inv3_klassen.csv'), 'w', newline='', encoding='utf-8') as fh:
        w = csv.writer(fh)
        w.writerow(['config', 'klasse', 'basis', 'scope', 'simulation', 'in_missionen', 'modell', 'initSpeed', 'hit', 'caliber'])
        for (cfg, lk), info in sorted(classes.items(), key=lambda kv: (kv[0][0], -class_use[kv[0][1]])):
            w.writerow([cfg, info['name'], info.get('base', ''), info.get('scope', ''), info.get('simulation', ''),
                        class_use[lk], info.get('model', ''), info.get('initSpeed', ''), info.get('hit', ''), info.get('caliber', '')])
    # ---- Inventar 4
    feat_tot = collections.Counter()
    with open(os.path.join(out, 'inv4_missionen.csv'), 'w', newline='', encoding='utf-8') as fh:
        w = csv.writer(fh)
        w.writerow(['mission', 'pbo', 'dateien', 'module'] + list(FEATURES) + ['stub_aufrufe_statisch', 'stubs_statisch'])
        for key in sorted(missions):
            files = missions[key]['files']
            alltext = '\n'.join(f + '\n' + s for f, s in files)
            mods = sorted({m for m in re.findall(r"['\"](Module[A-Za-z0-9_]*|[A-Za-z0-9]+_Module[A-Za-z0-9_]*)['\"]", alltext)})
            flags = []
            for f, rx in FEATURES.items():
                hit = 1 if rx.search(alltext) else 0
                flags.append(hit); feat_tot[f] += hit
            code = strip_comments('\n'.join(s2 for f2, s2 in files if f2.endswith(SCRIPT_EXT)))
            st = collections.Counter(w.lower() for w in WORD.findall(code) if w.lower() in stub_names)
            w.writerow([key, missions[key]['pbo'], len(files), ' '.join(mods)] + flags +
                       [sum(st.values()), ' '.join('%s:%d' % kv for kv in sorted(st.items(), key=lambda kv: -kv[1])[:15])])
    # ---- Inventar 5
    engine_text = ''
    if repo:
        for sub in ('engine/Poseidon/UI', 'engine/Poseidon/Game'):
            for d, _, fs in os.walk(os.path.join(repo, sub)):
                for f in fs:
                    if f.endswith(('.cpp', '.hpp')):
                        engine_text += open(os.path.join(d, f), encoding='utf-8', errors='replace').read()
    with open(os.path.join(out, 'inv5_oberflaeche.csv'), 'w', newline='', encoding='utf-8') as fh:
        w = csv.writer(fh); w.writerow(['klasse', 'aufrufe', 'missionen', 'im_engine_quelltext_gefolgert'])
        for k, c in dialogs.most_common():
            w.writerow([k, c, len(dialog_missions[k]), ('ja' if k.lower() in engine_text.lower() else 'nein') if repo else '?'])
    # ---- Inventar 6
    with open(os.path.join(out, 'inv6_modelle.csv'), 'w', newline='', encoding='utf-8') as fh:
        w = csv.writer(fh); w.writerow(['format', 'anzahl', 'beispiel'])
        for k, c in odol.most_common():
            w.writerow([k, c, odol_samples[k]])
    with open(os.path.join(out, 'fehler.csv'), 'w', newline='', encoding='utf-8') as fh:
        w = csv.writer(fh); w.writerow(['datei', 'art', 'fehler']); w.writerows(errors)

    used = [(lw, op[lw]) for lw in cmd_hits]
    st = collections.Counter(v[1] for _, v in used)
    top_stub = sorted(((cmd_hits[lw], v[0]) for lw, v in used if v[1] == 'stub'), reverse=True)[:25]
    with open(os.path.join(out, 'zusammenfassung.md'), 'w', encoding='utf-8') as fh:
        fh.write('# Arma-3-Audit Phase 0 – Offline-Inventar\n\n')
        fh.write('Installation: `%s` · %d PBOs gelesen · %d verschlüsselte .ebo nicht geöffnet (%s) · %d Lesefehler\n\n' % (
            a3, len(pbos), sum(ebos.values()), ', '.join('%s %d' % kv for kv in ebos.most_common()), len(errors)))
        fh.write('## Inventar 1 – Befehle\n\nVon %d Open-Poseidon-Befehlen kommen %d in den Skripten der Installation vor: %s.\n\n' % (
            len(op), len(used), ', '.join('%s %d' % kv for kv in st.most_common())))
        fh.write('Meistbenutzte Stubs (Token-Vorkommen in allen Skripten):\n\n| Stub | Vorkommen |\n|---|---|\n')
        for c, nme in top_stub:
            fh.write('| `%s` | %d |\n' % (nme, c))
        fh.write('\nBezeichner, die Open Poseidon nicht kennt (gefolgert, Heuristik), Top 25: %s\n\n' % ', '.join(
            '`%s` %d' % kv for kv in unknown.most_common(25)))
        fh.write('## Inventar 2 – Funktionen\n\n%d Einträge in CfgFunctions.\n\n' % len(fn_rows))
        cc = collections.Counter(k[0] for k in classes)
        fh.write('## Inventar 3 – Klassen\n\n%s. In mission.sqm benutzte Klassen: %d.\n\n' % (
            ', '.join('%s %d' % kv for kv in cc.most_common()), len(class_use)))
        fh.write('## Inventar 4 – Missionen\n\n%d Missionsordner. Merkmale (Missionen mit mindestens einem Treffer): %s\n\n' % (
            len(missions), ', '.join('%s %d' % kv for kv in feat_tot.most_common())))
        fh.write('## Inventar 5 – Oberfläche\n\n%d Dialog-/Titelklassen werden per Skript geöffnet.\n\n' % len(dialogs))
        fh.write('## Inventar 6 – Modellformate\n\n%s\n' % ', '.join('%s %d' % kv for kv in odol.most_common()))
    log('fertig ->', out)


if __name__ == '__main__':
    main()
