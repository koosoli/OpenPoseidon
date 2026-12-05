# Dateien herunterladen, gestartet vom Testwaechter (TEST=laden): LISTE=<datei mit "name url" je Zeile>, ZIEL=<ordner>.
# Nur Listen, die eine Claude-Sitzung auf Wunsch des Eigentuemers ablegt (z. B. die Fab-Screenshots); Ziel standardmaessig
# H:\Downloads II\<Listenname>.
param([string]$JobFile)
$ErrorActionPreference = 'Continue'
$ProgressPreference = 'SilentlyContinue'  # Invoke-WebRequest mit Fortschrittsbalken: ~1 MB/min (12.11.)
$here = $PSScriptRoot
$job = @{ TAG = 'laden' }
foreach ($l in (Get-Content $JobFile)) { if ($l -match '^\s*([A-Z_]+)\s*=\s*(.*)$') { $job[$Matches[1]] = $Matches[2].Trim() } }
$res = Join-Path $here ('ergebnis\' + $job.TAG); New-Item -ItemType Directory -Force $res | Out-Null
$out = Join-Path $res 'ergebnis.txt'
function Res($s) { $line = "$(Get-Date -Format 'HH:mm:ss') $s"; Add-Content $out $line; Add-Content (Join-Path $here 'go.status') $line }
Set-Content $out "Laden $(Get-Date -Format s)"
$liste = Join-Path $here $job.LISTE
$ziel = if ($job.ZIEL) { $job.ZIEL } else { Join-Path 'H:\Downloads II' ([IO.Path]::GetFileNameWithoutExtension($liste)) }
New-Item -ItemType Directory -Force $ziel | Out-Null
$ok = 0; $bad = 0
[Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12
foreach ($z in (Get-Content $liste)) {
    if ($z -notmatch '^\s*(\S+)\s+(https://\S+)') { continue }
    $name = $Matches[1]; $url = $Matches[2]; $ext = [IO.Path]::GetExtension(($url -split '\?')[0])
    $f = Join-Path $ziel ($name + $ext)
    try { Invoke-WebRequest -UseBasicParsing -Uri $url -OutFile $f -TimeoutSec 900; $ok++ } catch { $bad++; Res "FAIL  $name $url : $($_.Exception.Message)" }
}
Res "$(if ($bad -eq 0) { 'PASS' } else { 'FAIL' })  $ok Dateien nach $ziel ($bad Fehler)"
Res 'ENDE  Laden'
