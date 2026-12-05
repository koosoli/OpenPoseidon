# LICHT-AA Testlaeufe (Prio 4, MrDudeX-licht-aa im Gesamt-Build). Lebt in <CWA>\_OpenPoseidon-LichtAA auf dem
# Haupt-PC und wird vom Testwaechter (watch.ps1) fuer jeden Auftrag gestartet, oder von Hand:
#   powershell -File go.ps1 -JobFile job.txt
#
# Fasst die Remastered-Binaries nie an: getestet wird der Build in EXE (Standard bin\), mit
# Remastered als Arbeitsverzeichnis und einem eigenen Benutzerverzeichnis user\ (POSEIDON_USER_DIR).
# GRAPHICS=spieler kopiert vorher die aktuelle %APPDATA%\CWR\graphics.cfg des Spielers dorthin:
# gemessen wird mit seinen Einstellungen, sein Profil bleibt unberuehrt.
#
# Einstellungen in job.txt bzw. im Auftrag (KEY=wert, Auftrag gewinnt):
#   MODE=messung   die A/B-Messung (LichtAA-Messung.ps1)
#   MODE=tunneloptik  Fab-Tunnel an festen Posen unter mehreren Armen fotografieren und gegen die Fab-Vorlage
#                  bewerten (TunnelOptik.ps1; ARMS_FILE, POSES_FILE, SITE, SETTLE, ARM_SETTLE, BIN, TUNNELDIR,
#                  AMB0, LAMPCOL, KENNZAHLEN, PYTHON; Beispiel queue-beispiel-tunneloptik.txt)
#   DEPLOY=1       vorher das neueste ZIP (ZIP-Muster) aus ZIPDIRS nach EXE entpacken
#   RES, REPS, SECONDS, SZENEN, ARMS, REFONLY, TAG
#   PROFIL=spieler|nativ|taa|taa100  Grafikprofil (Kopie im eigenen user\, siehe unten)
#   WAIT / QUIET   wie lange auf ein fremdes Spiel gewartet wird / wie lange es weg sein muss
# Schreibt go.status und ergebnis\<TAG>\.
param([string]$JobFile = 'job.txt')
$ErrorActionPreference = 'Stop'
$here = $PSScriptRoot
$cwa = Split-Path $here -Parent
$game = Join-Path $cwa 'Remastered'
$job = @{ MODE = 'messung'; DEPLOY = '0'; ZIP = 'OpenPoseidon-Windows-MrDudeX-gesamt-*.zip'
          ZIPDIRS = 'incoming;H:\Downloads II'; EXE = 'bin'; GRAPHICS = 'spieler'
          RES = '1920x1080,2560x1080,5120x1440'; REPS = '2'; SECONDS = '30'
          SZENEN = 'horizont,schatten,nacht'; ARMS = 'alt,neu'; REFONLY = 'nacht'
          WAIT = '7200'; QUIET = '60'; STALE = '8'; TAG = ''; SERIE = '0'
          # MODE=tunneloptik (TunnelOptik.ps1)
          BIN = ''; TUNNELDIR = ''; ARMS_FILE = 'tunneloptik-arme.txt'; POSES_FILE = 'tunneloptik-posen.txt'
          SITE = '6400,5600'; SETTLE = '1.5'; ARM_SETTLE = '1.5'; AMB0 = '0.02'; LAMPCOL = 'auto'; KENNZAHLEN = '1'; PYTHON = '' }
$jobPath = if ([IO.Path]::IsPathRooted($JobFile)) { $JobFile } else { Join-Path $here $JobFile }
if (Test-Path $jobPath) {
    Get-Content $jobPath | ForEach-Object { if ($_ -match '^\s*([A-Za-z0-9_]+)\s*=(.*)$') { $job[$matches[1].ToUpper()] = $matches[2].Trim() } }
}
$status = Join-Path $here 'go.status'
function St($s) { "$(Get-Date -Format 'HH:mm:ss') $s" | Add-Content $status }
Set-Content $status "start $(Get-Date -Format s) mode=$($job.MODE)"
Remove-Item (Join-Path $here 'STOP') -ErrorAction SilentlyContinue
# Ordner mit OpenPoseidon.exe + wgpu_renderer.dll: Auftragsschluessel BIN (voller oder relativer Pfad), sonst EXE (bin)
function Get-BinDir {
    $b = if ($job.BIN) { $job.BIN } else { $job.EXE }
    if ([IO.Path]::IsPathRooted($b)) { $b } else { Join-Path $here $b }
}
function List($v) { @($v.Split(',') | ForEach-Object { $_.Trim() } | Where-Object { $_ -ne '' }) }

# Ein Spiel zur Zeit (the development guidelines 0d, Leitstand Regel 4): ein OpenPoseidon des Spielers oder einer
# anderen Sitzung wird abgewartet, ebenso jeder andere _OpenPoseidon-*-Waechter mitten in einem
# Auftrag (request.running bzw. auftrag.running juenger als STALE Stunden). Los geht es erst, wenn
# QUIET Sekunden lang nichts davon zu sehen war.
function Get-BusySiblings {
    $limit = (Get-Date).AddHours(-[double]$job.STALE)
    Get-ChildItem $cwa -Directory -Filter '_OpenPoseidon-*' -ErrorAction SilentlyContinue |
        Where-Object { $_.FullName -ne $here } | Where-Object {
            $d = $_.FullName
            @('request.running', 'auftrag.running') | Where-Object {
                $f = Join-Path $d $_
                (Test-Path $f) -and ((Get-Item $f).LastWriteTime -gt $limit)
            }
        }
}
# Warten OHNE eigenen Marker (06.11.: Verklemmung). watch.ps1 legt request.running an, bevor go.ps1
# startet. Warteten zwei Waechter gleichzeitig, sah jeder den Marker des anderen und beide warteten
# bis zum Abbruch (LichtAA und ForestVox, 06.11. 14:38). Solange dieser Auftrag nur wartet, heisst
# sein Marker deshalb request.wartet; erst wenn alles frei ist, wird er wieder request.running und
# es wird nach QUIET s noch einmal geprueft. Prio 1/2 (Leitstand Regel 4) gehen so vor.
$ownRun = Join-Path $here 'request.running'
$ownWait = Join-Path $here 'request.wartet'
function Set-OwnMarker([bool]$running) {
    if ($running) { if (Test-Path $ownWait) { Move-Item $ownWait $ownRun -Force } }
    else { if (Test-Path $ownRun) { Move-Item $ownRun $ownWait -Force } }
}
function Wait-GameFree {
    $quiet = [int]$job.QUIET; $deadline = (Get-Date).AddSeconds([int]$job.WAIT); $free = $null; $said = $false
    while ($true) {
        if (Test-Path (Join-Path $here 'STOP')) { Set-OwnMarker $true; St 'STOPPED while waiting'; exit 1 }
        $siblingRun = @(Get-BusySiblings)
        if ((Get-Process OpenPoseidon -ErrorAction SilentlyContinue) -or $siblingRun) {
            $free = $null
            Set-OwnMarker $false
            if (-not $said) { St "BUSY: Spiel oder Waechter aktiv ($(($siblingRun | ForEach-Object Name) -join ',')), warte (Marker request.wartet)"; $said = $true }
            if ((Get-Date) -gt $deadline) { Set-OwnMarker $true; St 'BUSY: Warten aufgegeben'; exit 1 }
        } elseif (-not $free) { $free = Get-Date }
        elseif (((Get-Date) - $free).TotalSeconds -ge $quiet) {
            if (-not (Test-Path $ownWait)) { if ($said) { St 'frei' }; return }
            # Marker zurueck und kurz nachsehen, ob ein anderer Waechter im selben Moment losging.
            Set-OwnMarker $true
            Start-Sleep 10
            if (-not @(Get-BusySiblings) -and -not (Get-Process OpenPoseidon -ErrorAction SilentlyContinue)) { St 'frei'; return }
            $free = $null
        }
        Start-Sleep 5
    }
}

try {
    $tag = if ($job.TAG -ne '') { $job.TAG } else { Get-Date -Format 'MMdd-HHmm' }
    Wait-GameFree

    if ($job.DEPLOY -eq '1') {
        $dirs = List ($job.ZIPDIRS -replace ';', ',') | ForEach-Object { if ([IO.Path]::IsPathRooted($_)) { $_ } else { Join-Path $here $_ } }
        # ZIPWAIT=<s>: so lange auf das ZIP warten (es wird oft gerade erst heruntergeladen); eine halbfertige
        # Datei (.crdownload/.part) passt nicht aufs Muster, und das ZIP muss 30 s unveraendert sein.
        # 13.11.: Waehrend des Wartens auf das ZIP gibt der Auftrag das Spiel frei (Marker request.wartet) und
        # hoert auf STOP; vorher hielt er request.running bis zu ZIPWAIT Sekunden und sperrte VFX/Arma3 aus.
        # Ist das ZIP da, wird das Spiel wie am Anfang neu belegt (Wait-GameFree).
        $zipDeadline = (Get-Date).AddSeconds([double]("0" + $job.ZIPWAIT))
        $zipWaited = $false
        do {
            $zipItem = $dirs | ForEach-Object { Get-ChildItem $_ -Filter $job.ZIP -File -ErrorAction SilentlyContinue } |
                Sort-Object LastWriteTime -Descending | Select-Object -First 1
            if ($zipItem -and ((Get-Date) - $zipItem.LastWriteTime).TotalSeconds -ge 30) { break }
            if ((Get-Date) -ge $zipDeadline) { break }
            if (Test-Path (Join-Path $here 'STOP')) { Set-OwnMarker $true; St 'STOPPED while waiting for the ZIP'; exit 1 }
            if (-not $zipWaited) { Set-OwnMarker $false; $zipWaited = $true }
            St "warte auf ZIP $($job.ZIP) (Spiel freigegeben)"; Start-Sleep -Seconds 60
        } while ($true)
        if ($zipWaited) { Set-OwnMarker $true; if ($zipItem) { Wait-GameFree } }
        if (-not $zipItem) { St "NO ZIP ($($job.ZIP) in $($dirs -join '; '))"; exit 1 }
        $ex = Join-Path $here 'bin.new'
        Remove-Item $ex -Recurse -Force -ErrorAction SilentlyContinue
        St "deploy $($zipItem.FullName)"
        # Der Browser oder der Virenscanner haelt das ZIP nach dem Download oft noch fest (11.11.: "von einem
        # anderen Prozess verwendet"): bis zu 10-mal im Abstand von 30 s versuchen.
        for ($try = 1; ; $try++) {
            try { Expand-Archive $zipItem.FullName $ex -Force -ErrorAction Stop; break }
            catch { if ($try -ge 10) { throw }; St "ZIP noch belegt, Versuch $try"; Start-Sleep -Seconds 30 }
        }
        if (-not (Test-Path "$ex\OpenPoseidon.exe") -or -not (Test-Path "$ex\wgpu_renderer.dll")) { St 'ZIP INCOMPLETE'; exit 1 }
        $bin = Get-BinDir
        New-Item -ItemType Directory -Force $bin | Out-Null
        # Gleiche Dateizeit fuer exe und dll: the development guidelines Regel 0 erkennt ein Paar daran.
        $t = Get-Date
        foreach ($f in Get-ChildItem $ex -File) { Copy-Item $f.FullName (Join-Path $bin $f.Name) -Force; (Get-Item (Join-Path $bin $f.Name)).LastWriteTime = $t }
        Remove-Item $ex -Recurse -Force -ErrorAction SilentlyContinue
        $built = if (Test-Path "$bin\BUILT-FROM.txt") { Get-Content "$bin\BUILT-FROM.txt" } else { @() }
        ($built + "installed from $($zipItem.FullName) by _OpenPoseidon-LichtAA\go.ps1" + "deployed=$(Get-Date -Format 'dd.MM.yyyy HH:mm')") |
            Set-Content "$bin\DEPLOYED-FROM.txt"
        St "DEPLOYED $(($built | Select-String 'commit=') -join ' ')"
    }

    $bin = Get-BinDir
    if (-not (Test-Path (Join-Path $bin 'OpenPoseidon.exe'))) { St "NO EXE in $bin"; exit 1 }
    $builtFile = Join-Path $bin 'BUILT-FROM.txt'
    $commit = if (Test-Path $builtFile) { ((Get-Content $builtFile | Select-String 'commit=') -join ' ') } else { 'unknown' }
    St "exe $bin ($commit)"

    $user = Join-Path $here 'user'
    New-Item -ItemType Directory -Force $user | Out-Null
    if ($job.GRAPHICS -eq 'spieler') {
        $owner = Join-Path $env:APPDATA 'CWR\graphics.cfg'
        if (Test-Path $owner) { Copy-Item $owner (Join-Path $user 'graphics.cfg') -Force; St "graphics.cfg des Spielers uebernommen ($owner)" }
        else { St "WARN: $owner fehlt, Spiel-Standard" }
    }
    # PROFIL: die Kopie im eigenen user\ fuer diesen Auftrag abwandeln (das Profil des Spielers bleibt).
    #   spieler = unveraendert; nativ = 100 %, kein Upscaler; taa = eigene TAA/TAAU bei der Renderskala
    #   des Spielers; taa100 = TAA bei 100 %. MSAA bleibt wie beim Spieler.
    $prof = if ($job.PROFIL) { $job.PROFIL } else { 'spieler' }
    $gcfg = Join-Path $user 'graphics.cfg'
    if ($prof -ne 'spieler' -and (Test-Path $gcfg)) {
        $set = switch ($prof) {
            'nativ'  { @{ dlssMode = '0'; upscalerQuality = '-1'; renderScale = '1.000000' } }
            'taa'    { @{ dlssMode = '3' } }
            'taa100' { @{ dlssMode = '3'; upscalerQuality = '-1'; renderScale = '1.000000' } }
            default  { St "UNKNOWN PROFIL $prof"; exit 1 }
        }
        $lines = @(Get-Content $gcfg | ForEach-Object {
            if ($_ -match '^\s*([A-Za-z0-9_]+)\s*=' -and $set.ContainsKey($matches[1])) { "$($matches[1])=$($set[$matches[1]]);" } else { $_ } })
        foreach ($k in $set.Keys) { if (-not ($lines -match "^\s*$k\s*=")) { $lines += "$k=$($set[$k]);" } }
        $lines | Set-Content $gcfg
        St "PROFIL ${prof}: $(($set.GetEnumerator() | ForEach-Object { "$($_.Key)=$($_.Value)" }) -join ' ')"
    }

    if ($job.MODE -notin @('messung', 'tunneloptik')) { St "UNKNOWN MODE $($job.MODE)"; exit 1 }
    $out = Join-Path $here "ergebnis\$tag"
    New-Item -ItemType Directory -Force $out | Out-Null
    if ($job.MODE -eq 'tunneloptik') {
        St "tunneloptik -> $out"
        # ENV=NAME=wert;NAME2=wert: Umgebung nur fuer diesen Spielstart (Schalter, die die Engine einmal liest)
        if ($job.ENV) {
            foreach ($kv in $job.ENV.Split(';')) {
                if ($kv -match '^\s*([A-Za-z0-9_]+)=(.*)$') { [Environment]::SetEnvironmentVariable($Matches[1], $Matches[2].Trim(), 'Process'); St "ENV $($Matches[1])=$($Matches[2].Trim())" }
            }
        }
        $rel = { param($f) if ([IO.Path]::IsPathRooted($f)) { $f } else { Join-Path $here $f } }
        $tdir = if ($job.TUNNELDIR) { $job.TUNNELDIR } else { Join-Path $cwa '_OpenPoseidon-Tunnel' }
        $run = @{
            Bin = $bin; Game = $game; TunnelDir = $tdir; OutRoot = $out; UserDir = $user
            ArmsFile = (& $rel $job.ARMS_FILE); PosesFile = (& $rel $job.POSES_FILE); Site = $job.SITE; Scale = $(if ($job.SCALE) { [double]::Parse($job.SCALE, [Globalization.CultureInfo]::InvariantCulture) } else { 1.2 })
            Settle = [double]::Parse($job.SETTLE, [Globalization.CultureInfo]::InvariantCulture)
            ArmSettle = [double]::Parse($job.ARM_SETTLE, [Globalization.CultureInfo]::InvariantCulture)
            Amb0 = [double]::Parse($job.AMB0, [Globalization.CultureInfo]::InvariantCulture)
            LampCol = $job.LAMPCOL; Kennzahlen = [int]$job.KENNZAHLEN; Python = $job.PYTHON
            StatusFile = $status; StopFile = (Join-Path $here 'STOP')
        }
        & (Join-Path $here 'TunnelOptik.ps1') @run *>&1 | ForEach-Object { "$_" } | Add-Content (Join-Path $out 'konsole.txt')
        $npng = @(Get-ChildItem $out -Recurse -Filter '*.png' -ErrorAction SilentlyContinue).Count
        if ($npng -gt 0) { St "FERTIG $out ($npng Bilder)"; exit 0 }
        St "FERTIG ohne Bilder (siehe $out\konsole.txt)"; exit 1
    }
    St "messung -> $out"
    # (nicht $args: das ist in PowerShell eine automatische Variable)
    $run = @{
        Bin = $bin; Game = $game; Res = (List $job.RES); Reps = [int]$job.REPS; Seconds = [int]$job.SECONDS
        CwaRoot = $cwa; StaleHours = [double]$job.STALE
        Szenen = (List $job.SZENEN); Arms = (List $job.ARMS); RefOnly = (List $job.REFONLY)
        OutRoot = $out; UserDir = $user; WaitFree = [int]$job.WAIT; StopFile = (Join-Path $here 'STOP')
        OwnMarker = $ownRun; Serie = [int]$job.SERIE
    }
    & (Join-Path $here 'LichtAA-Messung.ps1') @run *>&1 | ForEach-Object { "$_" } | Add-Content (Join-Path $out 'konsole.txt')
    $med = Join-Path $out 'median.csv'
    if (Test-Path $med) { St "FERTIG $out"; Import-Csv $med -Delimiter ';' | ForEach-Object { St ("  {0} {1} {2}: {3} ms (Wolken {4}, Rauch/Feuer {5})" -f $_.aufloesung, $_.szene, $_.arm, $_.gpu_frame_ms, $_.wolken_ms, $_.rauch_ms) } }
    else { St "FERTIG ohne median.csv (siehe $out\konsole.txt)"; exit 1 }
}
catch {
    St "FEHLER $($_.Exception.Message)"
    exit 1
}
finally {
    # watch.ps1 erwartet request.running am Ende wieder vorzufinden.
    Set-OwnMarker $true
}
