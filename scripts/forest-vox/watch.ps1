# FOREST-VOX Testwaechter: einmal starten ("0 ForestVox-Testwaechter starten.cmd"), danach fuehrt er
# go.ps1 aus, sobald neben ihm eine request.txt erscheint -- so kann eine Sitzung, die auf dem PC
# nicht klicken kann, Laeufe starten, indem sie diese Datei schreibt. request.txt enthaelt KEY=wert-
# Zeilen wie job.txt (sie ueberschreiben job.txt). Waehrend ein Auftrag laeuft, heisst er
# request.running, danach request.done (mit Endzeit). Weitere Auftraege in queue\*.txt laufen der
# Reihe nach. STOP-WATCH beendet den Waechter, STOP bricht den laufenden Auftrag nach dem aktuellen
# Lauf ab. watch.status sagt, was er gerade tut.
$ErrorActionPreference = 'Continue'
$here = $PSScriptRoot
$status = Join-Path $here 'watch.status'
function Ws($s) { "$(Get-Date -Format 'HH:mm:ss') $s" | Add-Content $status }
# Nur ein Waechter je Ordner. Das Fenster laeuft minimiert und ist leicht zu uebersehen: am 05.11. liefen
# nach mehreren Doppelklicks drei Waechter, die drei Auftraege gleichzeitig nahmen (jeder go.ps1 sieht nur
# fremde Ordner als belegt). Ein zweiter Waechter meldet sich in watch.status und endet sofort.
$sha = [Security.Cryptography.SHA1]::Create()
$key = ([BitConverter]::ToString($sha.ComputeHash([Text.Encoding]::UTF8.GetBytes($here.ToLowerInvariant())))).Replace('-', '').Substring(0, 16)
$mutex = New-Object System.Threading.Mutex($false, "Local\OpenPoseidonForestVoxWatch_$key")
$owned = $false
try { $owned = $mutex.WaitOne(0) } catch [System.Threading.AbandonedMutexException] { $owned = $true }
if (-not $owned) { Ws "zweiter Waechter (pid $PID) beendet sich: es laeuft schon einer"; exit 0 }
Set-Content $status "watcher start $(Get-Date -Format s) pid $PID"
Remove-Item (Join-Path $here 'STOP-WATCH') -ErrorAction SilentlyContinue
# Ein abgebrochener Vorgaenger (PC neu gestartet) laesst request.running liegen; das wuerde andere
# Waechter fuer immer warten lassen. Es wird als abgebrochen abgelegt.
$stale = Join-Path $here 'request.running'
if (Test-Path $stale) {
    ((Get-Content $stale) + "aborted=$(Get-Date -Format s) (Waechter neu gestartet)") | Set-Content (Join-Path $here 'request.done')
    Remove-Item $stale -ErrorAction SilentlyContinue
    Ws 'alter request.running als abgebrochen abgelegt'
}
while (-not (Test-Path (Join-Path $here 'STOP-WATCH'))) {
    # Lebenszeichen wie beim Umbau-Waechter (watch_umbau.alive): andere Sitzungen sehen daran, dass er laeuft.
    Set-Content (Join-Path $here 'watch.alive') (Get-Date -Format s)
    $req = Join-Path $here 'request.txt'
    if (-not (Test-Path $req)) {
        $q = Get-ChildItem (Join-Path $here 'queue') -Filter '*.txt' -ErrorAction SilentlyContinue | Sort-Object Name | Select-Object -First 1
        if ($q) { Move-Item $q.FullName $req -Force; Ws "aus der Warteschlange: $($q.Name)" }
    }
    if (Test-Path $req) {
        $running = Join-Path $here 'request.running'
        Move-Item $req $running -Force
        $merged = @()
        if (Test-Path (Join-Path $here 'job.txt')) { $merged += Get-Content (Join-Path $here 'job.txt') }
        $merged += Get-Content $running
        $merged | Set-Content (Join-Path $here 'request.job')
        Ws "run $((Get-Content $running) -join ' | ')"
        & powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $here 'go.ps1') -JobFile (Join-Path $here 'request.job')
        Ws "done exit $LASTEXITCODE"
        ((Get-Content $running) + "exit=$LASTEXITCODE" + "finished=$(Get-Date -Format s)") | Set-Content (Join-Path $here 'request.done')
        Remove-Item $running -ErrorAction SilentlyContinue
    }
    Start-Sleep 5
}
Ws 'watcher stopped'
$mutex.ReleaseMutex()
