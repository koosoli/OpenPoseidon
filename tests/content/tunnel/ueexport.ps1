# Fab-Tunnel aus Unreal exportieren, gestartet vom Testwaechter (TEST=ueexport). Macht dasselbe wie
# "fab\1 Unreal-Export.cmd", nur ohne Klick: UnrealEditor-Cmd laeuft ohne Fenster mit src\ue_export_tunnel.py.
# Auftrag (request.txt / queue\*.txt):
#   TEST=ueexport
#   TAG=...                    Ergebnisordner ergebnis\<TAG>
#   PROJECT=<pfad.uproject>    sonst: die neueste .uproject unter H:\OpenPoseidonAssets\fab und Dokumente\Unreal Projects
#   SRC=/Game/...              Content-Ordner des Pakets (Standard /Game: alles im Projekt)
#   OUT=<ordner>               Standard H:\OpenPoseidonAssets\fab\underground-tunnel\ue-export
#   UE=<UnrealEditor-Cmd.exe>  Standard: die neueste Unreal-Version unter ...\Epic Games\UE_*
#   UE_ONLY=layout             nur layout.json neu schreiben (kein FBX-/TGA-Export; Sekunden statt Minuten)
#   SCRIPT=<datei in src\>     Standard ue_export_tunnel.py; ue_material_graph.py liest nur den Knotengraph der
#                              Materialien und die Abziehbilder (matgraph.json im OUT-Ordner, 14.11.)
# Das Projekt braucht die Plugins PythonScriptPlugin und EditorScriptingUtilities; fehlen sie in der .uproject, werden
# sie eingetragen (die alte Datei bleibt als .uproject.vor-op-export daneben).
param([string]$JobFile)
$ErrorActionPreference = 'Stop'
$here = $PSScriptRoot
$job = @{ TAG = 'ueexport'; PROJECT = ''; SRC = '/Game'; OUT = 'H:\OpenPoseidonAssets\fab\underground-tunnel\ue-export'; UE = ''; UE_ONLY = ''; SCRIPT = 'ue_export_tunnel.py' }
foreach ($l in (Get-Content $JobFile)) { if ($l -match '^\s*([A-Z_]+)\s*=\s*(.*)$') { $job[$Matches[1]] = $Matches[2].Trim() } }
$res = Join-Path $here ('ergebnis\' + $job.TAG)
New-Item -ItemType Directory -Force $res | Out-Null
$out = Join-Path $res 'ergebnis.txt'
function Res($s) { $line = "$(Get-Date -Format 'HH:mm:ss') $s"; Add-Content $out $line; Add-Content (Join-Path $here 'go.status') $line }
Set-Content $out "Unreal-Export $(Get-Date -Format s)"

if (-not $job.UE) {
    $cands = foreach ($root in 'H:\Program Files\Epic Games', 'C:\Program Files\Epic Games', 'D:\Program Files\Epic Games') {
        Get-ChildItem $root -Directory -Filter 'UE_*' -ErrorAction SilentlyContinue }
    $ue = $cands | Sort-Object { [version]($_.Name -replace '^UE_', '') } -Descending |
        ForEach-Object { Join-Path $_.FullName 'Engine\Binaries\Win64\UnrealEditor-Cmd.exe' } |
        Where-Object { Test-Path $_ } | Select-Object -First 1
    $job.UE = $ue
}
if (-not $job.UE -or -not (Test-Path $job.UE)) { Res "FAIL  UnrealEditor-Cmd.exe nicht gefunden ($($job.UE))"; exit 2 }
if (-not $job.PROJECT) {
    $roots = @('H:\OpenPoseidonAssets\fab', (Join-Path ([Environment]::GetFolderPath('MyDocuments')) 'Unreal Projects'))
    $p = foreach ($r in $roots) { Get-ChildItem $r -Recurse -Filter '*.uproject' -ErrorAction SilentlyContinue -Depth 4 }
    $job.PROJECT = ($p | Sort-Object LastWriteTime -Descending | Select-Object -First 1).FullName
}
if (-not $job.PROJECT -or -not (Test-Path $job.PROJECT)) { Res "FAIL  keine .uproject gefunden ($($job.PROJECT))"; exit 2 }
Res "INFO  Unreal: $($job.UE)"
Res "INFO  Projekt: $($job.PROJECT)"
Res "INFO  Content: $($job.SRC) -> $($job.OUT)"

# Python- und Editor-Skript-Plugins sicherstellen
$up = Get-Content $job.PROJECT -Raw | ConvertFrom-Json
if (-not $up.PSObject.Properties['Plugins']) { $up | Add-Member Plugins @() }
$changed = $false
foreach ($name in 'PythonScriptPlugin', 'EditorScriptingUtilities') {
    $hit = @($up.Plugins | Where-Object { $_.Name -eq $name })
    if ($hit.Count -eq 0) { $up.Plugins = @($up.Plugins) + [pscustomobject]@{ Name = $name; Enabled = $true }; $changed = $true }
    elseif (-not $hit[0].Enabled) { $hit[0].Enabled = $true; $changed = $true }
}
if ($changed) {
    Copy-Item $job.PROJECT ($job.PROJECT + '.vor-op-export') -Force
    $up | ConvertTo-Json -Depth 10 | Set-Content $job.PROJECT -Encoding UTF8
    Res 'INFO  Plugins PythonScriptPlugin und EditorScriptingUtilities in der .uproject eingeschaltet'
}

foreach ($k in @($job.Keys)) { if ($k -like 'OP_UE_*') { Set-Item "Env:$k" $job[$k] } }   # z. B. OP_UE_MATS=* (14.11.)
$env:OP_UE_SRC = $job.SRC
$env:OP_UE_OUT = $job.OUT
if ($job.UE_ONLY) { $env:OP_UE_ONLY = $job.UE_ONLY; Res "INFO  UE_ONLY=$($job.UE_ONLY)" } else { Remove-Item Env:OP_UE_ONLY -ErrorAction SilentlyContinue }
if ($job.MAP) { $env:OP_UE_MAP = $job.MAP } else { Remove-Item Env:OP_UE_MAP -ErrorAction SilentlyContinue }
$script = Join-Path $here ('src\' + $job.SCRIPT)
$script = $script -replace '\\', '/'   # "src\ue_..." kam bei Unreal als "src_..." an (\u als Escape, 14.11.)
$log = Join-Path $res 'unreal.log'
$t0 = Get-Date
$p = Start-Process -FilePath $job.UE -PassThru -NoNewWindow -RedirectStandardOutput $log -RedirectStandardError (Join-Path $res 'unreal-err.log') `
    -ArgumentList @("`"$($job.PROJECT)`"", '-run=pythonscript', "-script=`"$script`"", '-unattended', '-nosplash', '-nullrhi', '-stdout', '-FullStdOutLogOutput')
$p.WaitForExit()
Res "INFO  Unreal fertig nach $([int]((Get-Date) - $t0).TotalSeconds) s, Exit $($p.ExitCode)"
if ($job.SCRIPT -ne 'ue_export_tunnel.py') {
    $g = Join-Path $job.OUT 'matgraph.json'
    foreach ($f in 'matgraph.json', 'matgraph.log') { if (Test-Path (Join-Path $job.OUT $f)) { Copy-Item (Join-Path $job.OUT $f) $res -Force } }
    if (Test-Path (Join-Path $job.OUT 'matgraph.log')) { foreach ($l in (Get-Content (Join-Path $job.OUT 'matgraph.log'))) { Res "LOG   $l" } }
    Res "$(if (Test-Path $g) { 'PASS' } else { 'FAIL' })  $($job.SCRIPT): matgraph.json $(if (Test-Path $g) { (Get-Item $g).Length } else { 'fehlt' })"
    Res "ENDE  Unreal-Skript"
    exit $(if (Test-Path $g) { 0 } else { 1 })
}
$elog = Join-Path $job.OUT 'export.log'
if (Test-Path $elog) {
    Copy-Item $elog (Join-Path $res 'export.log') -Force
    foreach ($l in (Get-Content $elog | Select-Object -Last 25)) { Res "LOG   $l" }
} else { Res 'FAIL  kein export.log -- siehe unreal.log' }
$nm = @(Get-ChildItem (Join-Path $job.OUT 'meshes') -Filter *.fbx -ErrorAction SilentlyContinue).Count
$nt = @(Get-ChildItem (Join-Path $job.OUT 'textures') -ErrorAction SilentlyContinue).Count
$lay = Test-Path (Join-Path $job.OUT 'layout.json')
if ($job.UE_ONLY -eq 'layout') {
    Res "$(if ($lay) { 'PASS' } else { 'FAIL' })  Nur Layout: layout.json $(if ($lay) { 'da' } else { 'fehlt' }) (Meshes/Texturen unberuehrt)"
    Res 'ENDE  Unreal-Export (layout)'
    exit $(if ($lay) { 0 } else { 1 })
}
Res "$(if ($nm -gt 0) { 'PASS' } else { 'FAIL' })  Export: $nm Meshes, $nt Texturen, layout.json $(if (Test-Path (Join-Path $job.OUT 'layout.json')) { 'da' } else { 'fehlt' })"
Res "ENDE  Unreal-Export"
exit $(if ($nm -gt 0) { 0 } else { 1 })
