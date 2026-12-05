# Tunnel-Testwaechter: einmal starten ("0 Tunnel-Testwaechter starten.cmd"), danach fuehrt er go.ps1 aus, sobald
# neben ihm eine request.txt erscheint (KEY=wert-Zeilen, siehe go.ps1). So kann eine Claude-Sitzung, die auf dem PC
# nicht klicken kann, Laeufe starten, indem sie diese Datei schreibt. Waehrend ein Auftrag laeuft heisst er
# request.running, danach request.done. Weitere Auftraege in queue\*.txt laufen der Reihe nach.
# STOP-WATCH beendet den Waechter, watch.status sagt, was er gerade tut.
$ErrorActionPreference = 'Continue'
# Nur EIN Waechter: zwei Waechter teilten sich request.job, der zweite ueberschrieb den Auftrag des ersten (09.11.:
# fabbau-i/-j/-l liefen nie, statt dessen zweimal derselbe Test). Ein zweiter Start meldet sich und endet.
$mutex = New-Object System.Threading.Mutex($false, 'Global\OP_TunnelTestWaechter')
if (-not $mutex.WaitOne(0)) { Write-Host 'Der Tunnel-Testwaechter laeuft schon (anderes Fenster). Dieses Fenster schliesst sich.'; Start-Sleep 5; exit 1 }
$here = $PSScriptRoot
$status = Join-Path $here 'watch.status'
function Ws($s) { "$(Get-Date -Format 'HH:mm:ss') $s" | Add-Content $status }
Set-Content $status "watcher start $(Get-Date -Format s) pid $PID"
Remove-Item (Join-Path $here 'STOP-WATCH') -ErrorAction SilentlyContinue
$stale = Join-Path $here 'request.running'
if (Test-Path $stale) {
    ((Get-Content $stale) + "aborted=$(Get-Date -Format s) (Waechter neu gestartet)") | Set-Content (Join-Path $here 'request.done')
    Remove-Item $stale -ErrorAction SilentlyContinue
    Ws 'altes request.running als abgebrochen abgelegt'
}
while (-not (Test-Path (Join-Path $here 'STOP-WATCH'))) {
    Set-Content (Join-Path $here 'watch.alive') (Get-Date -Format s)
    $req = Join-Path $here 'request.txt'
    if (-not (Test-Path $req)) {
        $q = Get-ChildItem (Join-Path $here 'queue') -Filter '*.txt' -ErrorAction SilentlyContinue | Sort-Object Name | Select-Object -First 1
        if ($q) { Move-Item $q.FullName $req -Force; Ws "aus der Warteschlange: $($q.Name)" }
    }
    if (Test-Path $req) {
        $job = Join-Path $here "request-$PID.job"  # eigener Name je Waechter, nie geteilt
        Move-Item $req $job -Force
        Ws "run $((Get-Content $job) -join ' | ')"
        & powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $here 'go.ps1') -JobFile $job
        Ws "done exit $LASTEXITCODE"
        ((Get-Content $job) + "exit=$LASTEXITCODE" + "finished=$(Get-Date -Format s)") | Set-Content (Join-Path $here 'request.done')
    }
    Start-Sleep 5
}
Ws 'watcher stopped'
