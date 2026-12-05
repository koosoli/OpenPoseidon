# Tunnel-Kit und Tunnel-/KI-Tests (MrDudeX-Tunnel)

Eigener, aus Code erzeugter Tunnelbaukasten fuer die Gelaendeloecher der Engine (`TerrainHoles.cpp`), dazu der
automatische KI-Test, der Stadt-Regressionstest der KI-Wege und eine Mission zum Selberspielen. Spiegelt den
Testordner `<CWA>\_OpenPoseidon-Tunnel` auf dem PC des Eigentuemers (dort laeuft `watch.ps1`).

- **Herkunft/Lizenz:** alles eigener Code (MrDudeX, 2026), Modelle und Texturen prozedural erzeugt, keine fremden
  Assets -- frei verteilbar (CC0). Das gekaufte Fab-Asset "Underground Tunnel" ist NICHT hier: der Fab-Weg (`fab\`,
  `src\blender_tunnel_fab.py`, `src\ue_export_tunnel.py`) laeuft nur beim Eigentuemer, die Daten gehen an keinen
  KI-Dienst (Fab "NoAI", the development guidelines 1g), und ein daraus gebautes Paket ist nur kompiliert und separat lizenziert.
- **Paket bauen:** `python src/generate_tunnel_kit.py --out <ordner> [--plan]` schreibt
  `@OP_TunnelKit\AddOns\op_tunnelkit.pbo`. Noch nicht in `Deploy.ps1`/`Package-Share.ps1` (the development guidelines 1c): bis dahin
  ein Test-Mod, der mit `--mods-dir`/`--mod` geladen wird.
- **Teile:** `OP_TunnelStraight`, `OP_TunnelCross`, `OP_TunnelT`, `OP_TunnelCorner`, `OP_TunnelEntrance`,
  `OP_TunnelCap` (v2). Deckenleuchten: `[teil1, ...] exec "\op_tunnelkit\lights.sqs"`.
- **Tests:** `go.ps1` (Tunnel T1-T8 + Bilder), `stadt.ps1` (Auftrag `TEST=stadt`), Ergebnisse im Testordner unter
  `ergebnis\<TAG>\`. Engine-Seite: `engine/Poseidon/AI/Path/HouseLink.*` (Zweig `MrDudeX-Ai-Path`), Kamera und
  Leuchten unter der Erde (Zweig `MrDudeX-Tunnel`).

## Unreal-Pakete als eigenes Add-on: `ue2op` (15.11.2026)

Ein Auftrag macht aus einem Unreal-Export (`TEST=ueexport`, `src/ue_export_tunnel.py`) ein eigenes Add-on, unabhängig
vom Tunnel: `TEST=ue2op` (`ue2op.ps1` → `src/ue2op.py`).
- Modelle → npz mit Blender oder ohne (`src/fbx_lesen.py`, `LESER=python`).
- Texturen, Glanz und Leuchten wie beim Tunnel (`fab_textures.py`, `fab_rvmat.py`), im selben PBO.
- Ein Editor-Objekt je Modell (`ue_objekte.py`) mit vereinfachten Fernstufen.
- Große oder begehbare Modelle (Höhlen, Photogrammetrie, ab `GROSS_M` oder `BEGEHBAR=`) werden zu Kacheln mit
  höchstens 30 000 Ecken und 24 m Kante (`src/ue_gross.py`), je Kachel Roadway bis 57° und Voxel-Kollision. Im Editor
  steht ein Aufbau-Objekt `<KLASSE>_<Name>`.
- Prüfen: `TEST=fabdemo MOD=<Tunnel-Ordner>\@<KLASSE> MISSION=ue2op-test.Eden KLASSE=<KLASSE> TEILE=SM_a,SM_b` bzw.
  `GROSS=<KLASSE>_<Name>`.
- Selbsttest ohne Unreal und ohne Spiel: `python src/ue2op_test.py <ordner mit CC0-FBX> <arbeitsordner>`.
- Python- gegen Blender-Leser: `TEST=ue2op EXPORT=<ue-export> LESERVERGLEICH=<npz-ordner von fab_extract>`.

Fab-Inhalte bleiben nach Regel 1g lokal (`H:\OpenPoseidonAssets\fab\<paket>\`); in git liegen nur die Skripte.
