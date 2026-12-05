# Fab-Paket bauen, gestartet vom Testwaechter (TEST=fabbau). Macht dasselbe wie "fab\4 Fab-Paket bauen.cmd", ohne Klick:
# fab-stage\*.p3d -> ODOL (PoseidonTools model convert), dazu PAA, config.cpp, *.sqs, LICENSE-FAB.md -> fab-pack-src,
# gepackt nach @OP_TunnelFab\AddOns\op_tunfab.pbo. Nur kompiliert (the development guidelines 1g). Die alte PBO wandert nach alt\.
#   TAG=...    Ergebnisordner ergebnis\<TAG>
#   STAGE=...  Standard fab-stage neben diesem Skript
#   MLOD=muster  nur diese Modelle (z. B. fd_19_21*) unkompiliert lassen -- Vergleich ODOL/MLOD bei Bildfehlern
#   ODOL=0     Modelle unkompiliert (MLOD) packen -- nur zum lokalen Testen, wenn PoseidonTools zu alt ist (MLOD
#              liest es erst ab de5851c0); so ein Paket nicht weitergeben (1g)
param([string]$JobFile)
$ErrorActionPreference = 'Continue'  # PowerShell 5.1: stderr eines Programms waere sonst ein Abbruch
$here = $PSScriptRoot
# ODOL ist vorerst AUS: die Umwandlung (PoseidonTools model convert, ModelCache + ShapeAdapter) vertauscht bei
# vielen Teilen Texturen/UVs (09.11., fabdemo15 gegen fabdemo17: Schilder fehlen, gelbes Rohr grau, Schaltschrank
# gestreift). MLOD laedt dieser Build in ~1 s fuer alle Teile und sieht aus wie in Unreal. Zum WEITERGEBEN muss
# es ODOL sein (1g): erst nach dem Fix im Konverter, dann ODOL=1.
$job = @{ ODOL = '0'; TAG = 'fabbau'; STAGE = (Join-Path $here 'fab-stage') }
foreach ($l in (Get-Content $JobFile)) { if ($l -match '^\s*([A-Z_]+)\s*=\s*(.*)$') { $job[$Matches[1]] = $Matches[2].Trim() } }
$res = Join-Path $here ('ergebnis\' + $job.TAG)
New-Item -ItemType Directory -Force $res | Out-Null
$out = Join-Path $res 'ergebnis.txt'
function Res($s) { $line = "$(Get-Date -Format 'HH:mm:ss') $s"; Add-Content $out $line; Add-Content (Join-Path $here 'go.status') $line }
Set-Content $out "Fab-Paket bauen $(Get-Date -Format s)"
# die neueste PoseidonTools im Spielordner (_EXTRA\tools ist oft alt; MLOD -> ODOL kann sie erst ab de5851c0)
$cwa = Split-Path $here -Parent
$tools = if ($job.TOOLS) { $job.TOOLS } else {
    @((Join-Path $cwa '_EXTRA\tools\PoseidonTools.exe')) + @(Get-ChildItem $cwa -Directory -Filter '_OpenPoseidon-*' |
        ForEach-Object { Join-Path $_.FullName 'tools\PoseidonTools.exe' }) | Where-Object { Test-Path $_ } |
        Sort-Object { (Get-Item $_).LastWriteTime } -Descending | Select-Object -First 1 }
Res "INFO  PoseidonTools: $tools"
$stage = $job.STAGE
# Neue Stage-Daten als tar in fab-in\ (so kommen sie aus der Cloud): fab-stage leeren und auspacken
$tars = @(Get-ChildItem (Join-Path $here 'fab-in') -Filter *.tar -ErrorAction SilentlyContinue | Sort-Object Name)
if ($tars.Count -gt 0) {
    New-Item -ItemType Directory -Force $stage | Out-Null
    Get-ChildItem $stage -File | Remove-Item -Force
    foreach ($t in $tars) {
        & tar.exe -xf $t.FullName -C $stage
        if ($LASTEXITCODE -ne 0) { Res "FAIL  Auspacken $($t.Name)"; exit 2 }
        Remove-Item $t.FullName -Force
    }
    Res "INFO  fab-stage aus $($tars.Count) tar-Dateien ausgepackt: $(@(Get-ChildItem $stage -File).Count) Dateien"
}
if ($job.NUR_AUSPACKEN -eq '1') { Res 'ENDE  nur ausgepackt (NUR_AUSPACKEN=1)'; exit 0 }  # z. B. damit fab_textures.py die Texturen dazubaut
# Teil-Updates als tar in fab-patch\: ueber fab-stage auspacken (ohne zu leeren)
foreach ($t in @(Get-ChildItem (Join-Path $here 'fab-patch') -Filter *.tar -ErrorAction SilentlyContinue | Sort-Object Name)) {
    & tar.exe -xf $t.FullName -C $stage
    if ($LASTEXITCODE -ne 0) { Res "FAIL  Auspacken $($t.Name)"; exit 2 }
    Remove-Item $t.FullName -Force
    Res "INFO  fab-stage ergaenzt aus $($t.Name)"
}
$src = Join-Path $here 'fab-pack-src'
$mod = Join-Path $here '@OP_TunnelFab'
# ZIELMOD=<ordner> (21.11.): das PBO in einen anderen Mod-Ordner bauen (z. B. @OP_TunnelFabOdol), damit ein ODOL-Versuch
# das gepruefte MLOD-Paket in @OP_TunnelFab nicht ersetzt; Test dann mit fabdemo MOD=<ordner>.
if ($job.ZIELMOD) { $mod = Join-Path $here $job.ZIELMOD; New-Item -ItemType Directory -Force (Join-Path $mod 'AddOns') | Out-Null }
if (-not (Test-Path $tools)) { Res "FAIL  PoseidonTools nicht gefunden: $tools"; exit 2 }
if (-not (Test-Path (Join-Path $stage 'config.cpp'))) { Res "FAIL  keine config.cpp in $stage"; exit 2 }
New-Item -ItemType Directory -Force $src, (Join-Path $mod 'AddOns'), (Join-Path $here 'alt') | Out-Null
$t0 = Get-Date
$p3d = @(Get-ChildItem $stage -Filter *.p3d)
# PROBE=<muster> (21.11.): nur Fehlersuche am Konverter -- das erste passende Modell einmal allein in einem leeren
# Ordner (ohne Texturen) und einmal an seinem Platz umwandeln, Exit-Codes melden, dann Ende (nichts wird gepackt).
if ($job.PROBE) {
    $f = $p3d | Where-Object { $_.Name -like $job.PROBE } | Select-Object -First 1
    $leer = Join-Path $res 'probe-leer'; New-Item -ItemType Directory -Force $leer | Out-Null
    Copy-Item $f.FullName $leer -Force
    $a = & $tools model convert -v (Join-Path $leer $f.Name) (Join-Path $res 'probe-leer.p3d') 2>&1; $ra = $LASTEXITCODE
    Res "INFO  PROBE $($f.Name) ohne Texturen: Exit $ra | $(($a | Select-Object -Last 4) -join ' | ')"
    $tr = @(); if ($job.TEXROOT) { $tr = @('--texroot', $job.TEXROOT) }
    $b = & $tools model convert -v @tr $f.FullName (Join-Path $res 'probe-platz.p3d') 2>&1; $rb = $LASTEXITCODE
    Res "INFO  PROBE $($f.Name) mit Texturen: Exit $rb | $(($b | Select-Object -Last 4) -join ' | ')"
    $c = & $tools model inspect $f.FullName 2>&1; $rc2 = $LASTEXITCODE
    Res "INFO  PROBE model inspect: Exit $rc2 | $(($c | Select-Object -First 6) -join ' | ')"
    Res 'ENDE  Fab-Paket bauen'; exit 0
}
$bad = 0
Get-ChildItem $src -File -ErrorAction SilentlyContinue | Remove-Item -Force
foreach ($f in $p3d) {
    $o = Join-Path $src $f.Name
    if ($job.ODOL -eq '0' -or ($job.MLOD -and $f.Name -like $job.MLOD)) { Copy-Item $f.FullName $o -Force; continue }
    # ODOLARGS='-v' (21.11.): zusaetzliche Schalter fuer model convert (Fehlersuche: der Konverter aus MrDudeX-odol-fix
    # stuerzte ohne jede Ausgabe ab, Exit 0xC0000005)
    $xa = @(); if ($job.ODOLARGS) { $xa = @($job.ODOLARGS.Split(' ') | Where-Object { $_ }) }
    if ($job.TEXROOT) { $xa += @('--texroot', $job.TEXROOT) }  # TEXROOT=<ordner>: Texturen nur fuer die Alpha-Bits (klein_texroot.py)
    $log = & $tools model convert @xa $f.FullName $o 2>&1
    $rc = $LASTEXITCODE
    if ($rc -ne 0 -or -not (Test-Path $o)) {
        $bad++; Res "FAIL  ODOL $($f.Name) (Exit $rc, $(@($log).Count) Zeilen): $(($log | Select-Object -Last 3) -join ' | ')"
        # 21.11.: ganze Ausgabe der ersten Fehler aufheben und nach 5 Fehlern abbrechen statt alle Modelle durchzuprobieren
        if ($bad -le 5) { ($log | ForEach-Object { "$_" }) | Set-Content (Join-Path $res "odol-fehler-$($f.BaseName).txt") }
        if ($bad -ge 5) { Res "FAIL  ODOL: nach 5 Fehlern abgebrochen (Ausgabe in $res\odol-fehler-*.txt)"; Res 'ENDE  Fab-Paket bauen'; exit 1 }
    }
}
if ($job.ODOL -eq '0') { Res 'INFO  ODOL=0: Modelle unkompiliert (MLOD) gepackt -- nur zum lokalen Testen, nicht weitergeben' }
Res "$(if ($bad -eq 0) { 'PASS' } else { 'FAIL' })  ODOL: $($p3d.Count - $bad) von $($p3d.Count) Modellen ($([int]((Get-Date) - $t0).TotalSeconds) s)"
if ($bad -gt 0) { Res 'ENDE  Fab-Paket bauen'; exit 1 }
Copy-Item (Join-Path $stage '*.paa'), (Join-Path $stage 'config.cpp'), (Join-Path $stage '*.sqs'), (Join-Path $stage 'LICENSE-FAB.md') $src -Force
# Materialien (fab_rvmat.py: Glanz, SMDI, Leuchtglas) -- nur wenn es welche gibt
if (Test-Path (Join-Path $stage '*.rvmat')) { Copy-Item (Join-Path $stage '*.rvmat') $src -Force }
if (Test-Path (Join-Path $stage 'lights')) { New-Item -ItemType Directory -Force (Join-Path $src 'lights') | Out-Null; Copy-Item (Join-Path $stage 'lights\*.rvmat') (Join-Path $src 'lights') -Force }
# Geraeusche (Aufzug, 14.11.): liegen nur in fab-stage\sound, nicht in git
if (Test-Path (Join-Path $stage 'sound')) { New-Item -ItemType Directory -Force (Join-Path $src 'sound') | Out-Null; Copy-Item (Join-Path $stage 'sound\*.ogg') (Join-Path $src 'sound') -Force }
$pbo = Join-Path $mod 'AddOns\op_tunfab.pbo'
# 15.11.: ein eben beendetes Spiel (Testlauf davor) haelt das PBO noch ein paar Sekunden offen -- dann schlug
# Move-Item fehl und das Packen auch (fabbau-1511b/c). Warten, bis kein OpenPoseidon mehr laeuft (hoechstens 120 s).
for ($w = 0; $w -lt 60 -and (Get-Process OpenPoseidon -ErrorAction SilentlyContinue); $w++) { Start-Sleep -Seconds 2 }
Start-Sleep -Seconds 3
if (Test-Path $pbo) { Move-Item $pbo (Join-Path $here ("alt\op_tunfab-$(Get-Date -Format yyyyMMdd-HHmmss).pbo")) -Force }
$log = & $tools pbo pack $src $pbo --prefix op_tunfab 2>&1
if (-not (Test-Path $pbo)) {
    # alte PoseidonTools (ohne --prefix): selbst packen, unkomprimiert, mit Praefix (Aufbau wie generate_tunnel_kit.pbo_bytes)
    $files = @(Get-ChildItem $src -File | Sort-Object Name)
    $fs = [System.IO.File]::Create($pbo); $bw = New-Object System.IO.BinaryWriter($fs)
    function Hdr($name, $method, $size) {
        $bw.Write([System.Text.Encoding]::ASCII.GetBytes($name)); $bw.Write([byte]0)
        foreach ($v in @($method, 0, 0, 0, $size)) { $bw.Write([uint32]$v) }
    }
    Hdr '' 0x56657273 0; $bw.Write([System.Text.Encoding]::ASCII.GetBytes("prefix`0op_tunfab`0`0"))
    foreach ($f in $files) { Hdr $f.Name 0 $f.Length }
    Hdr '' 0 0
    foreach ($f in $files) { $in = [System.IO.File]::OpenRead($f.FullName); $in.CopyTo($fs); $in.Close() }
    $bw.Flush(); $fs.Close()
    $log = "selbst gepackt: $($files.Count) Dateien"
}
if ($LASTEXITCODE -ne 0 -or -not (Test-Path $pbo)) { Res "FAIL  PBO packen: $(($log | Select-Object -Last 3) -join ' | ')"; Res 'ENDE  Fab-Paket bauen'; exit 1 }
Copy-Item (Join-Path $stage 'LICENSE-FAB.md') $mod -Force
Res "PASS  $pbo ($([int]((Get-Item $pbo).Length / 1MB)) MB, $([int]((Get-Date) - $t0).TotalSeconds) s)"
Res 'ENDE  Fab-Paket bauen'
exit 0
