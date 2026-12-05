# Unreal-/Fab-Paket mit einem Auftrag nach Open Poseidon (TEST=ue2op, 15.11.2026, MrDudeX). Ruft src\ue2op.py auf:
# Modelle -> npz -> Texturen -> Materialien -> Objekte (mit Fernstufen; grosse/begehbare Modelle als Kacheln mit
# Roadway und Kollision) -> eigenes Add-on. Den Unreal-Export davor macht TEST=ueexport (OUT= derselbe Ordner).
# Auftrag (request.txt / queue\*.txt):
#   TEST=ue2op
#   TAG=...                    Ergebnisordner ergebnis\<TAG>
#   EXPORT=<ordner>            der Unreal-Export (meshes\, textures\, meshes.json, materials.json)
#   ARBEIT=<ordner>            Arbeitsordner (Standard: <EXPORT>\..\ue2op); darin npz\, stage\, addon\, @<Mod>\
#   PRAEFIX=op_...             PBO-Praefix (klein, eindeutig)          KLASSE=OP_...   Klassenpraefix
#   TITEL=...                  Editor-Gruppe                            LIZENZ=fab-standard|cc0|cc-by
#   QUELLE=Name; Verkaeufer; URL; Hinweis                               BEGEHBAR=SM_Cave*;SM_Floor*
#   GROSS_M=12                 ab dieser Kantenlaenge (m) begehbar     MASSSTAB=1.0
#   MAX_DREIECKE=0             Photogrammetrie: je Modell vorher auf so viele Dreiecke vereinfachen (0 = nicht)
#   MAX_TEXTUR=2048            Kantenlaenge der Texturen (ein PBO muss unter 2 GB bleiben)
#   ROEHRE=1                   kleine begehbare Roehre aus Boden-, Wand- und Deckenteilen (Klasse <KLASSE>_Roehre);
#                              fest: ROEHRE=boden=SM_A;wand=SM_B;decke=SM_C,SM_D;laenge=11
#   UNTER=3                    Hoehle unter der Erde: Oberkante so viele m unter dem Gelaende (leer = obenauf)
#   MUSTER=SM_A* SM_B*         nur diese Modelle                        SCHRITTE=1-6
#   LESER=blender|python       FBX lesen mit Blender (Standard, wenn gefunden) oder fbx_lesen.py
#   BLENDER=<blender.exe>      Standard H:\SteamLibrary\steamapps\common\Blender\blender.exe
#   PYTHON=<python.exe>        Standard: py -3, sonst python;  PIP=1 installiert fehlendes numpy/Pillow/scipy (--user)
#   INSTALL=1                  das Add-on nach <Tunnel-Ordner>\@<Mod> kopieren (fuer TEST=fabdemo MOD=...)
#   LESERVERGLEICH=<npz-ordner> statt allem: fbx_vergleich.py (Python-Leser gegen Blender-npz dieses Ordners)
# Fab-Inhalt (Regel 1g): EXPORT und ARBEIT unter H:\OpenPoseidonAssets\fab\<paket>\, nie in git.
param([string]$JobFile)
$ErrorActionPreference = 'Stop'
$here = $PSScriptRoot
$job = @{ TAG = 'ue2op'; EXPORT = ''; ARBEIT = ''; PRAEFIX = ''; KLASSE = ''; TITEL = ''; LIZENZ = 'fab-standard'; QUELLE = '';
          BEGEHBAR = ''; GROSS_M = '12'; MAX_DREIECKE = '0'; MAX_TEXTUR = '2048'; ROEHRE = ''; UNTER = ''; MASSSTAB = '1.0'; MUSTER = ''; SCHRITTE = '1-6'; LESER = '';
          BLENDER = 'H:\SteamLibrary\steamapps\common\Blender\blender.exe'; PYTHON = ''; PIP = '0'; INSTALL = '0'; LESERVERGLEICH = '' }
foreach ($l in (Get-Content $JobFile)) { if ($l -match '^\s*([A-Z_]+)\s*=\s*(.*)$') { $job[$Matches[1]] = $Matches[2].Trim() } }
$res = Join-Path $here ('ergebnis\' + $job.TAG)
New-Item -ItemType Directory -Force $res | Out-Null
$out = Join-Path $res 'ergebnis.txt'
function Res($s) { $line = "$(Get-Date -Format 'HH:mm:ss') $s"; Add-Content $out $line; Add-Content (Join-Path $here 'go.status') $line }
Set-Content $out "ue2op $(Get-Date -Format s)"
if (-not $job.EXPORT -or -not (Test-Path (Join-Path $job.EXPORT 'meshes.json'))) { Res "FAIL  kein Unreal-Export in '$($job.EXPORT)' (meshes.json fehlt)"; exit 2 }
# Python finden
$py = @()
if ($job.PYTHON) { $py = @($job.PYTHON) }
elseif (Get-Command py -ErrorAction SilentlyContinue) { $py = @('py', '-3') }
elseif (Get-Command python -ErrorAction SilentlyContinue) { $py = @('python') }
else { Res 'FAIL  kein Python gefunden (PYTHON=<python.exe> angeben)'; exit 2 }
$src = Join-Path $here 'src'
$env:PYTHONIOENCODING = 'utf-8'
# Python mit numpy und Pillow? (20.11.: der erste Lauf endete nach Schritt 1 ohne Meldung). PIP=1 installiert fehlende
# Pakete fuer den Benutzer (pip install --user numpy pillow).
$ErrorActionPreference = 'Continue'
$pyArgs = @($py[1..9] | Where-Object { $_ })
$chk = (& $py[0] @pyArgs -c "import sys; print(sys.executable, sys.version.split()[0]); import numpy, PIL, scipy; print('numpy', numpy.__version__, 'Pillow', PIL.__version__, 'scipy', scipy.__version__)" 2>&1 | ForEach-Object { "$_" }) -join ' | '
Res "INFO  Python: $($py -join ' ') -> $chk"
if ($chk -notmatch 'scipy \d') {
    if ($job.PIP -eq '1') {
        $pip = (& $py[0] @pyArgs -m pip install --user numpy pillow scipy 2>&1 | Select-Object -Last 3 | ForEach-Object { "$_" }) -join ' | '
        Res "INFO  pip: $pip"
    } else { Res 'FAIL  numpy/Pillow/scipy fehlen in diesem Python (PIP=1 installiert sie, oder PYTHON=<python.exe>)'; exit 2 }
}
$ErrorActionPreference = 'Stop'
if ($job.LESERVERGLEICH) {
    $log = Join-Path $res 'leservergleich.txt'
    $ErrorActionPreference = 'Continue'
    & $py[0] @($py[1..9] | Where-Object { $_ }) (Join-Path $src 'fbx_vergleich.py') $job.EXPORT $job.LESERVERGLEICH 40 2>&1 | ForEach-Object { "$_" } | Out-File -FilePath $log -Encoding utf8
    Get-Content $log | Select-Object -Last 45 | ForEach-Object { Res $_ }
    exit $LASTEXITCODE
}
if (-not $job.PRAEFIX -or -not $job.KLASSE) { Res 'FAIL  PRAEFIX= und KLASSE= angeben'; exit 2 }
if (-not $job.ARBEIT) { $job.ARBEIT = Join-Path (Split-Path $job.EXPORT -Parent) 'ue2op' }
$args2 = @((Join-Path $src 'ue2op.py'), $job.EXPORT, $job.ARBEIT, '--praefix', $job.PRAEFIX, '--klasse', $job.KLASSE,
           '--lizenz', $job.LIZENZ, '--gross-m', $job.GROSS_M, '--max-dreiecke', $job.MAX_DREIECKE, '--max-textur', $job.MAX_TEXTUR, '--massstab', $job.MASSSTAB, '--schritte', $job.SCHRITTE)
if ($job.TITEL) { $args2 += @('--titel', $job.TITEL) }
if ($job.QUELLE) { $args2 += @('--quelle', $job.QUELLE) }
if ($job.BEGEHBAR) { $args2 += @('--begehbar', $job.BEGEHBAR) }
if ($job.UNTER) { $args2 += @('--unter', $job.UNTER) }
if ($job.ROEHRE) { $args2 += @('--roehre', $job.ROEHRE) }
$leser = if ($job.LESER) { $job.LESER } elseif (Test-Path $job.BLENDER) { 'blender' } else { 'python' }
if ($leser -eq 'blender') { $args2 += @('--blender', $job.BLENDER) }
if ($job.MUSTER) { $args2 += @('--muster') + @($job.MUSTER.Split(' ') | Where-Object { $_ }) }
Res "INFO  Export $($job.EXPORT) -> $($job.ARBEIT), Praefix $($job.PRAEFIX), Leser $leser"
$t0 = Get-Date
$log = Join-Path $res 'ue2op.txt'
# Native Programme schreiben Warnungen nach stderr; mit 'Stop' bricht PowerShell 5 dort ab (20.11.: Lauf endete nach
# Schritt 1 ohne Meldung). Ausgabe als UTF-8 statt Tee-Object (das schreibt UTF-16).
$ErrorActionPreference = 'Continue'
& $py[0] @($py[1..9] | Where-Object { $_ }) @args2 2>&1 | ForEach-Object { "$_" } | Out-File -FilePath $log -Encoding utf8
$code = $LASTEXITCODE
$ErrorActionPreference = 'Stop'
Get-Content $log | Select-Object -Last 30 | ForEach-Object { Res "      $_" }
$mod = Join-Path $job.ARBEIT "@$($job.KLASSE)"
$pbo = Join-Path $mod "AddOns\$($job.PRAEFIX).pbo"
if ($code -ne 0 -or -not (Test-Path $pbo)) { Res "FAIL  ue2op.py (Code $code)"; exit 1 }
Copy-Item (Join-Path $job.ARBEIT 'addon\bericht.txt') $res -Force -ErrorAction SilentlyContinue
Res "PASS  $pbo ($([int]((Get-Item $pbo).Length / 1MB)) MB, $([int]((Get-Date) - $t0).TotalSeconds) s)"
if ($job.INSTALL -eq '1') {
    $dst = Join-Path $here "@$($job.KLASSE)"
    New-Item -ItemType Directory -Force (Join-Path $dst 'AddOns') | Out-Null
    for ($w = 0; $w -lt 60 -and (Get-Process OpenPoseidon -ErrorAction SilentlyContinue); $w++) { Start-Sleep -Seconds 2 }
    Copy-Item $pbo (Join-Path $dst 'AddOns') -Force
    Get-ChildItem $mod -File | Copy-Item -Destination $dst -Force
    Res "INFO  installiert nach $dst (Test: TEST=fabdemo MOD=$dst MISSION=ue2op-test.Eden TEILE=... KLASSE=$($job.KLASSE) oder GROSS=$($job.KLASSE)_<Name>)"
}
Res 'ENDE  ue2op'
