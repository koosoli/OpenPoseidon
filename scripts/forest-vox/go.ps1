# FOREST-VOX Testlaeufe (MrDudeX-wgpu-forest-vox). Lebt in <CWA>\_OpenPoseidon-ForestVox auf dem
# Haupt-PC und wird vom Testwaechter (watch.ps1) fuer jeden Auftrag gestartet, oder von Hand:
#   powershell -File go.ps1 -JobFile job.txt
#
# Fasst die Remastered-Binaries nie an: getestet wird der Build in EXE (Standard bin\), mit
# Remastered als Arbeitsverzeichnis und einem eigenen Benutzerverzeichnis user\ (POSEIDON_USER_DIR).
# GRAPHICS=spieler kopiert vorher die aktuelle %APPDATA%\CWR\graphics.cfg des Spielers dorthin:
# gemessen wird mit seinen Einstellungen, sein Profil bleibt unberuehrt. GRAPHICS=niedrig schreibt
# stattdessen das Niedrig-Profil der Laptop-Tests (wie _OpenPoseidon-Umbau\user_niedrig),
# GRAPHICS=behalten laesst user\graphics.cfg, wie es ist.
#
# Einstellungen in job.txt bzw. im Auftrag (KEY=wert, Auftrag gewinnt):
#   MODE=messung   die A/B-Messung (ForestVox-Messung.ps1)
#   DEPLOY=1       vorher das neueste ZIP (ZIP-Muster) aus ZIPDIRS nach EXE entpacken
#   RES, REPS, SECONDS, POSES, ARMS, REFONLY, SEAM=0/1, TAG, LODFIX (leer = LOD-Regler wie im Spiel),
#   MODS (zusaetzliche Mod-Ordner fuer --mod, relativ zum Waechter, z. B. packs\@OP_ForestUpgrade)
#   PACK=1         vorher das neueste Wald-Paket-ZIP (PACKZIP, CI-Workflow forest-pack-windows.yml) aus
#                  ZIPDIRS nach packs\@OP_ForestUpgrade entpacken (nur wenn es ein anderes ist als dort)
#   TOOLS=1        vorher das neueste PoseidonTools-ZIP (TOOLSZIP, CI-Workflow forest-pack-windows.yml) aus
#                  ZIPDIRS nach tools\ entpacken (nur wenn es ein anderes ist als dort)
#   FABTREES=1     vorher das Fab-Baum-Paket bauen (FAB-TREES, the development guidelines 1g: nur auf diesem PC):
#                  fabtrees\scripts\Build-FabTrees.ps1 -Rebuild mit tools\PoseidonTools.exe aus FABCONV
#                  (convert_fab_trees.py-Ausgabe, Standard fabtrees\converted) nach packs\@OP_FabTrees
#   MODE=bau       nur TOOLS/PACK/FABTREES, keine Messung
#   SMOKE, SMOKEPOSES  Sichtpruefung: Arme/Posen fuer Bildserien (8 Bilder, 0,5 s Abstand), z. B.
#                  SMOKE=stock,ptree,ptree_laubsturm
#   GPUBUSY        Prozent 3D-Last, ab der ein anderer Prozess als fremder GPU-Nutzer gilt (0 = aus)
#   WAITZIP        so viele Sekunden auf ein noch nicht heruntergeladenes ZIP/Paket-ZIP warten (0 = nicht)
#   WAIT / QUIET   wie lange auf ein fremdes Spiel gewartet wird / wie lange es weg sein muss
# Schreibt go.status und ergebnis\<TAG>\.
param([string]$JobFile = 'job.txt')
$ErrorActionPreference = 'Stop'
$here = $PSScriptRoot
$cwa = Split-Path $here -Parent
$game = Join-Path $cwa 'Remastered'
$job = @{ MODE = 'messung'; DEPLOY = '0'; ZIP = 'OpenPoseidon-Windows-MrDudeX-wgpu-forest-vox-*.zip'
          ZIPDIRS = 'incoming;H:\Downloads II'; EXE = 'bin'; GRAPHICS = 'spieler'
          RES = '1920x1080,2560x1080,5120x1440'; REPS = '2'; SECONDS = '40'; POSES = 'nah,rand,luft'
          ARMS = 'aus,an,an_baeume'; REFONLY = 'an_ohneMaterial,an_baeume,an_baeume_ohneMaterial,an_baeume_mitMaterial,orig,orig_an,orig_an_baeume,an_hart,karten,karten_1s,karten_hart'; SEAM = '1'
          WAIT = '7200'; QUIET = '60'; STALE = '8'; TAG = ''; LODFIX = '0.05'; MODS = ''
          PACK = '0'; PACKZIP = 'OpenPoseidon-ForestUpgrade-MrDudeX-wgpu-forest-vox-*.zip'
          SMOKE = ''; SMOKEPOSES = 'baum_nah,baum_dicht'; GPUBUSY = '15'; WAITZIP = '0'
          TOOLS = '0'; TOOLSZIP = 'OpenPoseidon-Tools-MrDudeX-wgpu-forest-vox-*.zip'; FABTREES = '0'; FABCONV = 'fabtrees\converted' }
$jobPath = if ([IO.Path]::IsPathRooted($JobFile)) { $JobFile } else { Join-Path $here $JobFile }
if (Test-Path $jobPath) {
    Get-Content $jobPath | ForEach-Object { if ($_ -match '^\s*([A-Za-z0-9_]+)\s*=(.*)$') { $job[$matches[1].ToUpper()] = $matches[2].Trim() } }
}
$status = Join-Path $here 'go.status'
function St($s) { "$(Get-Date -Format 'HH:mm:ss') $s" | Add-Content $status }
Set-Content $status "start $(Get-Date -Format s) mode=$($job.MODE)"
Remove-Item (Join-Path $here 'STOP') -ErrorAction SilentlyContinue
function List($v) { @($v.Split(',') | ForEach-Object { $_.Trim() } | Where-Object { $_ -ne '' }) }

# Ein Spiel zur Zeit (the development guidelines 0d): ein OpenPoseidon des Spielers oder einer anderen Sitzung wird
# abgewartet, ebenso ein anderer _OpenPoseidon-*-Waechter mitten in einem Auftrag (seine Laeufe sind
# je ein Spielprozess, und die Pausen dazwischen sind nicht frei). Ein Auftrag laeuft, solange dort
# request.running (Arma 3, Reforger, ForestVox) oder auftrag.running (Umbau, WGPU) liegt -- aber nur,
# wenn die Datei juenger als STALE Stunden ist: ein nach Absturz oder Neustart liegen gebliebener
# Marker (Arma 3 vom 01.11., Reforger vom 15.10.) blockiert sonst fuer immer.
# Los geht es erst, wenn QUIET Sekunden lang nichts davon zu sehen war.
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
# Warten OHNE eigenen Marker (wie LichtAA 9ecd28f, 06.11.): watch.ps1 legt request.running an, bevor go.ps1
# startet. Wartet dieser Auftrag nur, sieht ein anderer Waechter sonst unseren Marker und wartet auf uns, waehrend
# wir auf ihn warten (06.11. 18:34 gab LichtAA deshalb auf). Solange nur gewartet wird, heisst der Marker
# request.wartet; erst wenn alles frei ist, wird er wieder request.running und nach 10 s noch einmal geprueft.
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
            # Marker zurueck und kurz nachsehen, ob ein anderer Waechter im selben Moment losging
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
    # MODE=bau startet kein Spiel (nur TOOLS/PACK/FABTREES): er wartet auf niemanden
    if ($job.MODE -ne 'bau') { Wait-GameFree }

    # %USERPROFILE%\Downloads usw. werden aufgeloest (der Laptop hat kein H:\Downloads II).
    $dirs = List ($job.ZIPDIRS -replace ';', ',') | ForEach-Object { [Environment]::ExpandEnvironmentVariables($_) } |
        ForEach-Object { if ([IO.Path]::IsPathRooted($_)) { $_ } else { Join-Path $here $_ } }
    # Das neueste ZIP zu einem Muster; mit WAITZIP wird darauf gewartet (der Eigentuemer laedt es gerade).
    # Ein Download, der noch schreibt, ist erst fertig, wenn seine Groesse 10 s lang gleich bleibt.
    function Find-Zip([string]$pattern) {
        $deadline = (Get-Date).AddSeconds([int]$job.WAITZIP); $said = $false
        while ($true) {
            $z = $dirs | ForEach-Object { Get-ChildItem $_ -Filter $pattern -File -ErrorAction SilentlyContinue } |
                Sort-Object LastWriteTime -Descending | Select-Object -First 1
            if ($z) {
                $len = $z.Length; Start-Sleep 10; $z.Refresh()
                if ($z.Length -eq $len -and $len -gt 0) { return $z }
            } elseif ((Get-Date) -gt $deadline) { return $null }
            elseif (-not $said) { St "warte auf $pattern (WAITZIP $($job.WAITZIP) s)"; $said = $true; Start-Sleep 20 }
            else { Start-Sleep 20 }
            if (Test-Path (Join-Path $here 'STOP')) { St 'STOPPED while waiting for a ZIP'; exit 1 }
        }
    }
    if ($job.PACK -eq '1') {
        $packItem = Find-Zip $job.PACKZIP
        if (-not $packItem) { St "NO PACK ZIP ($($job.PACKZIP) in $($dirs -join '; '))"; exit 1 }
        $packDir = Join-Path $here 'packs\@OP_ForestUpgrade'
        $packStamp = Join-Path $packDir 'INSTALLED-FROM.txt'
        if ((Test-Path $packStamp) -and ((Get-Content $packStamp -TotalCount 1) -eq $packItem.Name)) { St "pack schon installiert: $($packItem.Name)" }
        else {
            St "pack $($packItem.FullName)"
            Remove-Item $packDir -Recurse -Force -ErrorAction SilentlyContinue
            Expand-Archive $packItem.FullName $packDir -Force
            if (-not (Test-Path (Join-Path $packDir 'AddOns\op_forest_upgrade.pbo'))) { St 'PACK ZIP INCOMPLETE'; exit 1 }
            @($packItem.Name, "installed=$(Get-Date -Format 'dd.MM.yyyy HH:mm')") | Set-Content $packStamp
            St ("PACK installiert ({0:N0} MB)" -f ((Get-Item (Join-Path $packDir 'AddOns\op_forest_upgrade.pbo')).Length / 1MB))
        }
    }

    if ($job.TOOLS -eq '1') {
        $toolsItem = Find-Zip $job.TOOLSZIP
        if (-not $toolsItem) { St "NO TOOLS ZIP ($($job.TOOLSZIP) in $($dirs -join '; '))"; exit 1 }
        $toolsDir = Join-Path $here 'tools'
        $toolsStamp = Join-Path $toolsDir 'INSTALLED-FROM.txt'
        if ((Test-Path $toolsStamp) -and ((Get-Content $toolsStamp -TotalCount 1) -eq $toolsItem.Name)) { St "tools schon installiert: $($toolsItem.Name)" }
        else {
            Remove-Item $toolsDir -Recurse -Force -ErrorAction SilentlyContinue
            Expand-Archive $toolsItem.FullName $toolsDir -Force
            if (-not (Test-Path (Join-Path $toolsDir 'PoseidonTools.exe'))) { St 'TOOLS ZIP INCOMPLETE'; exit 1 }
            @($toolsItem.Name, "installed=$(Get-Date -Format 'dd.MM.yyyy HH:mm')") | Set-Content $toolsStamp
            St "TOOLS installiert ($($toolsItem.Name))"
        }
    }
    if ($job.FABTREES -eq '1') {
        # FAB-TREES: gebaut wird hier, auf dem PC des Besitzers (the development guidelines 1g); die Fab-Form verlaesst ihn nur kompiliert
        $conv = if ([IO.Path]::IsPathRooted($job.FABCONV)) { $job.FABCONV } else { Join-Path $here $job.FABCONV }
        $fabOut = Join-Path $here 'packs\@OP_FabTrees'
        St "fabtrees: $conv -> $fabOut"
        & (Join-Path $here 'fabtrees\scripts\Build-FabTrees.ps1') -Rebuild -Tools (Join-Path $here 'tools\PoseidonTools.exe') `
            -Converted $conv -Out $fabOut *>&1 | ForEach-Object { "$_" } | Add-Content (Join-Path $here 'fabtrees\build.log')
        if (-not (Test-Path (Join-Path $fabOut 'AddOns\op_fab_trees.pbo'))) { St 'FABTREES fehlgeschlagen (fabtrees\build.log)'; exit 1 }
        St ("FABTREES gebaut ({0:N1} MB)" -f ((Get-Item (Join-Path $fabOut 'AddOns\op_fab_trees.pbo')).Length / 1MB))
    }
    if ($job.MODE -eq 'bau') { St 'FERTIG (nur Bau)'; exit 0 }

    if ($job.DEPLOY -eq '1') {
        $zipItem = Find-Zip $job.ZIP
        if (-not $zipItem) { St "NO ZIP ($($job.ZIP) in $($dirs -join '; '))"; exit 1 }
        $ex = Join-Path $here 'bin.new'
        Remove-Item $ex -Recurse -Force -ErrorAction SilentlyContinue
        St "deploy $($zipItem.FullName)"
        Expand-Archive $zipItem.FullName $ex -Force
        if (-not (Test-Path "$ex\OpenPoseidon.exe") -or -not (Test-Path "$ex\wgpu_renderer.dll")) { St 'ZIP INCOMPLETE'; exit 1 }
        $bin = Join-Path $here $job.EXE
        New-Item -ItemType Directory -Force $bin | Out-Null
        # Gleiche Dateizeit fuer exe und dll: the development guidelines Regel 0 erkennt ein Paar daran.
        $t = Get-Date
        foreach ($f in Get-ChildItem $ex -File) { Copy-Item $f.FullName (Join-Path $bin $f.Name) -Force; (Get-Item (Join-Path $bin $f.Name)).LastWriteTime = $t }
        Remove-Item $ex -Recurse -Force -ErrorAction SilentlyContinue
        $built = if (Test-Path "$bin\BUILT-FROM.txt") { Get-Content "$bin\BUILT-FROM.txt" } else { @() }
        ($built + "installed from $($zipItem.FullName) by _OpenPoseidon-ForestVox\go.ps1" + "deployed=$(Get-Date -Format 'dd.MM.yyyy HH:mm')") |
            Set-Content "$bin\DEPLOYED-FROM.txt"
        St "DEPLOYED $(($built | Select-String 'commit=') -join ' ')"
    }

    $bin = Join-Path $here $job.EXE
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
    } elseif ($job.GRAPHICS -eq 'niedrig') {
        $low = @('qualityPreset=0;', 'terrainDetail=1;', 'objectLod=1;', 'shadowQuality=0;', 'particlesQuality=0;',
            'grassQuality=0;', 'vsync=0;', 'fpsCap=0;', 'alphaToCoverage=0;', 'optionalReShade=0;', 'renderScale=1;',
            'msaaSamples=0;', 'dlssMode=0;', 'upscalerQuality=-1;', 'multitexturing=0;', 'version=3;')
        [IO.File]::WriteAllText((Join-Path $user 'graphics.cfg'), (($low -join "`r`n") + "`r`n"))
        St 'graphics.cfg: Niedrig-Profil (Laptop)'
    } elseif ($job.GRAPHICS -ne 'behalten') {
        St "WARN: unbekanntes GRAPHICS=$($job.GRAPHICS), user\graphics.cfg bleibt"
    }

    if ($job.MODE -ne 'messung') { St "UNKNOWN MODE $($job.MODE)"; exit 1 }
    $out = Join-Path $here "ergebnis\$tag"
    New-Item -ItemType Directory -Force $out | Out-Null
    St "messung -> $out"
    # (nicht $args: das ist in PowerShell eine automatische Variable)
    $run = @{
        Bin = $bin; Game = $game; Res = (List $job.RES); Reps = [int]$job.REPS; Seconds = [int]$job.SECONDS
        CwaRoot = $cwa; StaleHours = [double]$job.STALE; LodFix = $job.LODFIX
        # MODS: Ordner relativ zum Waechter (z. B. packs\@OP_ForestUpgrade) oder absolut, Semikolon-getrennt
        Mods = ((List ($job.MODS -replace ';', ',') | ForEach-Object { if ([IO.Path]::IsPathRooted($_)) { $_ } else { Join-Path $here $_ } }) -join ';')
        Poses = (List $job.POSES); Arms = (List $job.ARMS); RefOnlyArms = (List $job.REFONLY)
        SmokeArms = (List $job.SMOKE); SmokePoses = (List $job.SMOKEPOSES); GpuBusyPct = [double]$job.GPUBUSY
        OutRoot = $out; UserDir = $user; WaitFree = [int]$job.WAIT; StopFile = (Join-Path $here 'STOP')
    }
    if ($job.SEAM -eq '0') { $run.NoSeam = $true }
    & (Join-Path $here 'ForestVox-Messung.ps1') @run *>&1 | ForEach-Object { "$_" } | Add-Content (Join-Path $out 'konsole.txt')
    $med = Join-Path $out 'median.csv'
    if (Test-Path $med) { St "FERTIG $out"; Import-Csv $med -Delimiter ';' | ForEach-Object { St ("  {0} {1} {2}: {3} ms" -f $_.aufloesung, $_.pose, $_.arm, $_.gpu_frame_ms) } }
    else { St "FERTIG ohne median.csv (siehe $out\konsole.txt)"; exit 1 }
}
catch {
    St "FEHLER $($_.Exception.Message)"
    exit 1
}
finally {
    # watch.ps1 erwartet request.running am Ende wieder vorzufinden
    Set-OwnMarker $true
}
