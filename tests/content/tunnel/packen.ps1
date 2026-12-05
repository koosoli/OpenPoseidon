# Den Tunnel-Ordner fuer einen anderen PC packen, vom Testwaechter (TEST=packen). Eine ZIP mit allem, was zum Spielen
# und Testen noetig ist: bin\, Start-Dateien, Missionen, fab\, src\, Skripte, @OP_TunnelFab und @OP_TunnelKit.
# NICHT dabei: Zwischenstaende (fab-stage, fab-pack-src, alt, ergebnis, bin-*). Das Fab-Paket steht unter der Fab-
# Lizenz: die ZIP ist nur fuer die eigenen Rechner des Eigentuemers, nicht zum Hochladen oder Weitergeben (the development guidelines 1g).
#   ZIEL=<zip>   Standard H:\Downloads II\OpenPoseidon-Tunnel-komplett.zip
param([string]$JobFile)
$ErrorActionPreference = 'Continue'
$here = $PSScriptRoot
$job = @{ TAG = 'packen'; ZIEL = 'H:\Downloads II\OpenPoseidon-Tunnel-komplett.zip' }
foreach ($l in (Get-Content $JobFile)) { if ($l -match '^\s*([A-Z_]+)\s*=\s*(.*)$') { $job[$Matches[1]] = $Matches[2].Trim() } }
$res = Join-Path $here ('ergebnis\' + $job.TAG); New-Item -ItemType Directory -Force $res | Out-Null
$out = Join-Path $res 'ergebnis.txt'
function Res($s) { $line = "$(Get-Date -Format 'HH:mm:ss') $s"; Add-Content $out $line; Add-Content (Join-Path $here 'go.status') $line }
Set-Content $out "Packen $(Get-Date -Format s)"
$inhalt = @('bin', 'missions', 'fab', 'Werkzeuge', 'src', 'film-sound', '@OP_TunnelFab', '@OP_TunnelKit') |
    Where-Object { Test-Path (Join-Path $here $_) }
$inhalt += @(Get-ChildItem $here -File | Where-Object { $_.Extension -in @('.cmd', '.ps1', '.txt', '.md') } |
    ForEach-Object { $_.Name })
# AUSWAHL=<liste> (21.11.): nur diese Eintraege (durch ; getrennt, z. B. bin;@OP_TunnelFab;missions\tunnel-film.Eden),
# BEGLEIT=<ordner> legt dessen Dateien oben in die ZIP (statt der .cmd/.txt dieses Ordners), WURZEL=<name> setzt alles
# unter diesen Ordnernamen. Fuer ein Testpaket an einen anderen Rechner ohne fab\, src\ und Skripte.
$begleit = @()
if ($job.AUSWAHL) {
    $inhalt = @($job.AUSWAHL.Split(';') | ForEach-Object { $_.Trim() } | Where-Object { $_ -and (Test-Path (Join-Path $here $_)) })
    if ($job.BEGLEIT) { $begleit = @(Get-ChildItem (Join-Path $here $job.BEGLEIT) -File | ForEach-Object { $_.Name }) }
}
$tmp = $job.ZIEL + '.part'
Remove-Item $tmp -Force -ErrorAction SilentlyContinue
$t0 = Get-Date
Push-Location $here
# "./" davor: bsdtar liest ein Argument mit @ am Anfang als einzubindendes Archiv (@OP_TunnelFab)
$targs = @('-c', '--format', 'zip', '-f', $tmp, '--exclude', '__pycache__')
$quelle = $here
if ($job.WURZEL) {
    # Windows-tar kennt -s/-C hier nicht (21.11.: nur die Hilfe): eine Kopie unter weitergabe\stage\<WURZEL> anlegen
    $quelle = Join-Path $here 'weitergabe\stage'
    $w = Join-Path $quelle $job.WURZEL
    if (Test-Path $w) { Remove-Item $w -Recurse -Force }
    New-Item -ItemType Directory -Force $w | Out-Null
    foreach ($i in $inhalt) {
        $ziel = Join-Path $w $i
        if (Test-Path (Join-Path $here $i) -PathType Container) {
            $null = & robocopy.exe (Join-Path $here $i) $ziel /E /NFL /NDL /NJH /NJS /NP /XD __pycache__
        } else { New-Item -ItemType Directory -Force (Split-Path $ziel -Parent) | Out-Null; Copy-Item (Join-Path $here $i) $ziel -Force }
    }
    foreach ($b in $begleit) { Copy-Item (Join-Path (Join-Path $here $job.BEGLEIT) $b) $w -Force }
    $targs += @($job.WURZEL)  # ohne ./ davor: sonst stehen die Namen in der ZIP als ./<WURZEL>/...
} else {
    $targs += @($inhalt | ForEach-Object { './' + ($_ -replace '\\', '/') })
}
Pop-Location
Push-Location $quelle
$log = & tar.exe @targs 2>&1
$rc = $LASTEXITCODE
if ($log) { $log | Select-Object -Last 5 | ForEach-Object { Res "INFO  tar: $_" } }
Pop-Location
if ($rc -ne 0 -or -not (Test-Path $tmp)) { Res "FAIL  tar.exe ($rc)"; Res 'ENDE  Packen'; exit 1 }
Move-Item $tmp $job.ZIEL -Force
$mb = [int]((Get-Item $job.ZIEL).Length / 1MB)
Res "PASS  $($job.ZIEL) ($mb MB, $($inhalt.Count) Eintraege, $([int]((Get-Date) - $t0).TotalSeconds) s)"
Res 'ENDE  Packen'
