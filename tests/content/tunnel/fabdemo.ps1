# Fab-Tunnel-Test: baut die Demo-Karte des Fab-Pakets "Underground Tunnel" (fab_demo.py, @OP_TunnelFab) auf Everon auf
# und prueft sie: alle Objekte da, Lichter, Stehen im Bahntunnel / in der Halle / im Ziegelgang (kein Sprung an die
# Oberflaeche), ein KI-Soldat laeuft durch den Bahntunnel ueber Zellgrenzen, Bilder (Schacht, Halle, Tunnel, Gang,
# Treppenturm, 3rd-Person). Aufruf ueber den Testwaechter: TEST=fabdemo (go.ps1 leitet weiter).
#   SITE     x,y der Schachtmitte, oder auto (Standard): die flachste baumfreie Stelle mit Gelaende >= 60 m
#            (die Tunnel liegen 38 m tief; darunter waere der Boden unter dem Meeresspiegel = Unterwasser-Optik)
#   EXPECT   erwartete Objektzahl (aus fab_demo.py, stage.json)
#   MANUELL  1 = nur aufbauen, Spieler in den Bahntunnel stellen, Spiel offen lassen (zum Selbertesten)
#   SHOTS    0 = keine Bilder
#   PROBE    Liste von Zellen (z. B. 17_20,17_20_t1): nur deren Ladezeit messen, nichts testen
param([string]$JobFile = (Join-Path $PSScriptRoot 'request.job'))
$ErrorActionPreference = 'Stop'
$here = $PSScriptRoot
$cwa = Split-Path $here -Parent
$status = Join-Path $here 'go.status'
$inv = [Globalization.CultureInfo]::InvariantCulture
$job = @{ EXPECT = '115'; MANUELL = '0'; TAG = ''; BIN = $(if (Test-Path (Join-Path $here 'bin\OpenPoseidon.exe')) { Join-Path $here 'bin' } else { Join-Path $cwa '_OpenPoseidon-Gesamt\bin' }); GAME = (Join-Path $cwa 'Remastered')
          MOD = ''; SCALE = '1.2'; SITE = 'auto'; WAIT = '7200'; QUIET = '30'; STALE = '8'; FAB = '0'; SHOTS = '1' }
if (Test-Path $JobFile) {
    foreach ($line in Get-Content $JobFile) {
        if ($line -match '^\s*([A-Z_]+)\s*=\s*(.*?)\s*$') { $job[$Matches[1]] = $Matches[2] }
    }
}
$fab = $true
if (-not $job.MOD) { $job.MOD = Join-Path $here $(if ($fab) { '@OP_TunnelFab' } else { '@OP_TunnelKit' }) }
$pboName = if ($job.PBO) { $job.PBO } elseif ($fab) { 'op_tunfab.pbo' } else { 'op_tunnelkit.pbo' }  # PBO= (20.11., ue2op-Pakete)
$cls = if ($fab) { 'OP_TunnelFab' } else { 'OP_Tunnel' }
trap { "$(Get-Date -Format 'HH:mm:ss') FEHLER: $_ (Zeile $($_.InvocationInfo.ScriptLineNumber))" | Add-Content (Join-Path $PSScriptRoot 'go.status'); exit 1 }
function St($s) { "$(Get-Date -Format 'HH:mm:ss') $s" | Add-Content $status }
Set-Content $status "start $(Get-Date -Format s)"

# ---- ein Spiel zur Zeit (wie die anderen _OpenPoseidon-*-Waechter) ----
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
function Wait-GameFree {
    $quiet = [int]$job.QUIET; $deadline = (Get-Date).AddSeconds([int]$job.WAIT); $free = $null; $said = $false
    while ($true) {
        if (Test-Path (Join-Path $here 'STOP')) { St 'STOP beim Warten'; exit 1 }
        $sib = @(Get-BusySiblings)
        if ((Get-Process OpenPoseidon -ErrorAction SilentlyContinue) -or $sib) {
            $free = $null
            if (-not $said) { St "BELEGT: Spiel oder Waechter aktiv ($(($sib | ForEach-Object Name) -join ',')), warte"; $said = $true }
            if ((Get-Date) -gt $deadline) { St 'BELEGT: Warten aufgegeben'; exit 1 }
        } elseif (-not $free) { $free = Get-Date }
        elseif (((Get-Date) - $free).TotalSeconds -ge $quiet) { if ($said) { St 'frei' }; return }
        Start-Sleep 5
    }
}

$tag = if ($job.TAG) { $job.TAG } else { Get-Date -Format 'MMdd-HHmm' }
$out = Join-Path $here "ergebnis\$tag"
New-Item -ItemType Directory -Force $out | Out-Null
$result = Join-Path $out 'ergebnis.txt'
$trace = Join-Path $out 'verlauf.csv'
Set-Content $result "Fab-Tunnel-Test (Demo-Karte) $tag  $(Get-Date -Format s)"
Set-Content $trace 'zeit;test;einheit;x;y;zASL;bodenASL;lebt'
$script:fails = 0; $script:passes = 0
function Res($s) { Add-Content $result $s; St $s }
function Check($ok, $what) {
    if ($ok) { $script:passes++; Res "PASS  $what" } else { $script:fails++; Res "FAIL  $what" }
}
function N($v) { ([double]$v).ToString('0.###', $inv) }
function Nums($s) { @([regex]::Matches("$s", '-?\d+(\.\d+)?(e[-+]?\d+)?') | ForEach-Object { [double]::Parse($_.Value, $inv) }) }

$exe = Join-Path $job.BIN 'OpenPoseidon.exe'
if (-not (Test-Path $exe)) { Res "FAIL  kein Build: $exe"; exit 1 }
$built = Join-Path $job.BIN 'BUILT-FROM.txt'
Res "Build: $exe"
if (Test-Path $built) { Res ("       " + ((Get-Content $built) -join ' | ')) }
if (-not (Test-Path (Join-Path $job.MOD "AddOns\$pboName"))) { Res "FAIL  Mod fehlt: $($job.MOD)\AddOns\$pboName"; exit 1 }
Res "Mod: $($job.MOD) (Klassen $cls*)"


Wait-GameFree
Set-Content (Join-Path $here 'request.running') "tag=$tag" -ErrorAction SilentlyContinue

# ---- Spiel starten (Fenster, eigenes Benutzerverzeichnis mit deinen Grafikeinstellungen) ----
$user = Join-Path $out 'user'
New-Item -ItemType Directory -Force $user | Out-Null
$gcfg = Join-Path $env:APPDATA 'CWR\graphics.cfg'
if (Test-Path $gcfg) { Copy-Item $gcfg (Join-Path $user 'graphics.cfg') -Force }
$env:POSEIDON_USER_DIR = $user
# KI-Weg (MrDudeX-Ai-Path): Weg-Protokoll an; AIENV=NAME=0,NAME2=1 schaltet einzelne Verbesserungen fuer A/B-Laeufe um
$env:POSEIDON_AI_PATHLOG_HOUSE = '1'
# 3rd-Person-Kamera unter der Erde: eine Zeile je Sekunde, wie weit der Kameraarm reicht (World, UndergroundCameraArm)
$env:POSEIDON_CAM_LOG = '1'
if ($job.ENV) { foreach ($kv in $job.ENV.Split(';')) { if ($kv -match '^([A-Za-z0-9_]+)=(.*)$') { Set-Item "Env:$($Matches[1])" $Matches[2] } } }  # ENV=A=1;B=2: Schalter fuer Messlaeufe
if ($job.AIENV) {
    foreach ($kv in ($job.AIENV -split ',')) { $a = $kv.Split('=', 2); if ($a.Count -eq 2) { Set-Item -Path ("env:" + $a[0].Trim()) -Value $a[1].Trim(); Res "INFO  $($a[0].Trim())=$($a[1].Trim())" } }
}
$listener = [Net.Sockets.TcpListener]::new([Net.IPAddress]::Loopback, 0)
$listener.Start(); $port = $listener.LocalEndpoint.Port; $listener.Stop()
$log = Join-Path $out 'engine.log'
$mission = Join-Path $here 'missions\tunnel-test-fab.Eden'
if ($job.MISSION) { $mission = Join-Path $here ('missions\' + $job.MISSION) }  # MISSION=tunnel-film.Eden: eine andere Mission (mit FILM)
$gameArgs = @('-C', ('"' + $job.GAME + '"'), '--render=wgpu', '--window', '--width', '1280', '--height', '720', '--nosplash',
    '--harness', "$port", '--mods-dir', ('"' + (Split-Path $job.MOD -Parent) + '"'), '--mod', (Split-Path $job.MOD -Leaf), '--test-mission', ('"' + $mission + '"'), '--log-file', ('"' + $log + '"'))
Res "Start: Port $port"
$p = Start-Process -FilePath $exe -ArgumentList $gameArgs -WorkingDirectory $job.BIN -PassThru `
    -RedirectStandardOutput (Join-Path $out 'stdout.txt') -RedirectStandardError (Join-Path $out 'stderr.txt')
$null = $p.Handle
$client = $null
function Send($command) {
    $script:writer.WriteLine(($command | ConvertTo-Json -Compress))
    do { $line = $script:reader.ReadLine(); if ($null -eq $line) { throw 'Harness geschlossen' }; $r = $line | ConvertFrom-Json } while ($null -eq $r.ok)
    if (-not $r.ok) { throw $line }
    return $r
}
function Eval($code) { return "$((Send @{ cmd = 'eval'; code = $code }).result)".Trim('"') }
function Shot($name) { try { $null = Send @{ cmd = 'screenshot'; path = (Join-Path $out ($name + '.png')) } } catch { Res "INFO  Bild $name fehlgeschlagen: $_" } }
function Pos($unit, $g) {
    # [x, y, zASL, Gelaende ASL (vorab gemessen, vom Aufrufer), lebt]. getTerrainHeightASL gibt es nur im Arma-3-Modus,
    # und ein Skriptfehler beendet das Spiel im Testmodus -- daher nur Befehle von CWA.
    $s = Eval "format [""%1|%2"", getPosASL $unit, alive $unit]"
    $parts = $s.Split('|')
    $n = Nums $parts[0]
    return @($n[0], $n[1], $n[2], $g, ($parts[1] -eq 'true'))
}
function Log-Pos($test, $unit, $q) {
    Add-Content $trace ("{0};{1};{2};{3};{4};{5};{6};{7}" -f (Get-Date -Format 'HH:mm:ss'), $test, $unit, (N $q[0]), (N $q[1]), (N $q[2]), (N $q[3]), $q[4])
}
# Laeuft $unit nach (x, y)? Wartet bis $timeout s. Gibt [erreicht, letzte Position, tiefste z, hoechste z] zurueck.
# $tz: Zielhoehe ueber dem Gelaende (negativ = unter der Erde, z. B. der Tunnelboden; doMove rechnet relativ zum Gelaende)
function Walk($test, $unit, $tx, $ty, $timeout, $tol, $g, $tz = 0) {
    $null = Eval "$unit doMove [$(N $tx), $(N $ty), $(N $tz)]; true"
    $t0 = Get-Date; $zmin = 1e9; $zmax = -1e9; $q = $null
    while (((Get-Date) - $t0).TotalSeconds -lt $timeout) {
        Start-Sleep -Seconds 2
        $q = Pos $unit $g
        Log-Pos $test $unit $q
        $zmin = [Math]::Min($zmin, $q[2]); $zmax = [Math]::Max($zmax, $q[2])
        if (-not $q[4]) { break }
        $d = [Math]::Sqrt(($q[0] - $tx) * ($q[0] - $tx) + ($q[1] - $ty) * ($q[1] - $ty))
        if ($d -le $tol) { return @($true, $q, $zmin, $zmax, ((Get-Date) - $t0).TotalSeconds) }
    }
    return @($false, $q, $zmin, $zmax, ((Get-Date) - $t0).TotalSeconds)
}
function Where2($q, $tx, $ty) { "bei $(N $q[0]), $(N $q[1]), z $(N $q[2]) (Gelaende $(N $q[3])), Abstand $(N ([Math]::Sqrt(($q[0]-$tx)*($q[0]-$tx)+($q[1]-$ty)*($q[1]-$ty)))) m" }

try {
    $client = [Net.Sockets.TcpClient]::new()
    $deadline = [DateTime]::UtcNow.AddSeconds(180)
    while (-not $client.Connected) {
        try { $client.Connect('127.0.0.1', $port) } catch {
            if ($p.HasExited -or [DateTime]::UtcNow -gt $deadline) { throw 'Harness nicht erreichbar' }
            Start-Sleep -Milliseconds 500
        }
    }
    $stream = $client.GetStream(); $stream.ReadTimeout = 120000
    $script:reader = [IO.StreamReader]::new($stream)
    $script:writer = [IO.StreamWriter]::new($stream, [Text.UTF8Encoding]::new($false)); $script:writer.AutoFlush = $true
    $deadline = [DateTime]::UtcNow.AddSeconds(240)
    while ((Eval 'format ["%1", alive player]') -ne 'true') {
        if ($p.HasExited -or [DateTime]::UtcNow -gt $deadline) { throw 'Mission startet nicht' }
        Start-Sleep -Seconds 2
    }
    Start-Sleep -Seconds 3
    Res 'Mission laeuft'
    if ($job.FILM) {
        # FILM=sekunden (mit MISSION=tunnel-film.Eden): die Mission laeuft von selbst (Kameraskript); alle SCHRITT Sekunden
        # (Standard 4) ein Standbild film-NNN.png, dazu die Filmzeit FILM_T-Marke und wo Lkw und Korb gerade sind.
        $step = if ($job.SCHRITT) { [double]$job.SCHRITT } else { 4.0 }
        $t0f = $null; $k = 0; $tEnd = (Get-Date).AddSeconds([double]$job.FILM + 90)
        while ((Get-Date) -lt $tEnd) {
            if ($p.HasExited) { Res 'FAIL  Spiel beendet (Skriptfehler?)'; $script:fails++; break }
            if (-not $t0f) {
                $ftv = ''; try { $ftv = Eval 'format ["%1", FILM_T]' } catch { Res "INFO  Harness antwortet nicht (Spiel haengt kurz): $_" }
                if ($ftv -eq '0') { $t0f = Get-Date; Res 'INFO  Film beginnt' } else { Start-Sleep -Milliseconds 500; continue }
            }
            $ft = ((Get-Date) - $t0f).TotalSeconds
            if ($ft -gt [double]$job.FILM) { break }
            if ($ft -ge $k * $step) {
                Shot ('film-{0:000}' -f [int]($k * $step))
                try { Res ("INFO  t={0:0} film {5} Lkw {1} Korb {2} s1 {3} e1 {4} Heli {6}" -f $ft, (Eval 'format ["%1", getPos tr]'), (Eval 'format ["%1", (getPosASL OP_FAB_AUFZUG) select 2]'), (Eval 'format ["%1", getPos s1]'), (Eval 'format ["%1", getPosASL e1]'), (Eval 'format ["%1", time - FILM_Z]'), (Eval 'format ["%1", getPos heli]')) } catch { }
                $k++
            } else { Start-Sleep -Milliseconds 200 }
        }
        Check ($k -gt 5) "Film gelaufen: $k Standbilder"
        $ff = ''; try { $ff = Eval 'format ["%1", FILM_FERTIG]' } catch { }
        Check ($ff -eq 'true') 'Film bis zum Ende gelaufen (FILM_FERTIG)'
        $script:keepOpen = $false
        return
    }

    if ($job.TEILE) {
        # TEILE=SM_Oildrum01a,SM_Train01a,...: einzelne Unreal-Modelle (ue_objekte.py, op_tunfab_teile.pbo) in einer Reihe
        # aufstellen und fotografieren -- prueft die Kompatibilitaetsschicht "ein Static Mesh = ein Objekt".
        $sx = 4870.0; $sy = 11305.0; $k = 0; $okc = 0
        if ($job.SITE -match '^\s*(-?[\d.]+)\s*,\s*(-?[\d.]+)') { $sx = [double]$Matches[1]; $sy = [double]$Matches[2] }
        $names = @($job.TEILE.Split(','))
        $tcls = if ($job.KLASSE) { $job.KLASSE } else { 'OP_FabTeil' }  # 15.11. (ue2op.py): Klassenpraefix anderer Pakete
        foreach ($n in $names) {
            $x = $sx + 6 * ($k % 6); $y = $sy + 8 * [Math]::Floor($k / 6)
            $r = Eval "fdT = ""$($tcls)_$n"" createVehicle [$(N $x), $(N $y), 0]; fdT setPos [$(N $x), $(N $y), 0]; format [""%1|%2"", isNull fdT, getPos fdT]"
            if ($r -like 'false*') { $okc++ } else { Res "INFO  $n nicht erzeugt ($r)" }
            $k++
        }
        Check ($okc -eq $names.Count) "Einzelteile erzeugt: $okc von $($names.Count)"
        $null = Eval "player setPos [$(N ($sx + 15)), $(N ($sy - 14)), 0]; player setDir 0; true"
        $null = Eval "fdCam = ""camera"" camCreate [$(N ($sx + 15)), $(N ($sy - 16)), 6]; fdCam cameraEffect [""internal"", ""back""]; fdCam camSetTarget [$(N ($sx + 15)), $(N ($sy + 4)), 1]; fdCam camSetFov 0.8; fdCam camCommit 0; true"
        Start-Sleep -Seconds 6; Shot 'teile-reihe'
        $k = 0
        foreach ($n in $names) {
            $x = $sx + 6 * ($k % 6); $y = $sy + 8 * [Math]::Floor($k / 6)
            $null = Eval "fdCam camSetPos [$(N ($x + 2.5)), $(N ($y - 4.5)), 1.8]; fdCam camSetTarget [$(N $x), $(N $y), 0.8]; fdCam camSetFov 0.6; fdCam camCommit 0; true"
            Start-Sleep -Seconds 3; Shot "teil-$n"
            $k++
        }
        Start-Sleep -Seconds 3
        $script:keepOpen = $false
        return
    }
    if ($job.ROEHRE) {
        # ROEHRE=<Klasse>_Roehre (21.11., ue_roehre.py): kleine Roehre aus Bausatzteilen (Boden, Waende, Decke) nach Nord
        # aufbauen; pruefen: alle Teile da, Stehen in der Mitte, ein KI-Soldat laeuft von Sueden nach Norden hindurch
        # und bleibt dabei zwischen den Waenden; Bilder von aussen, vom Eingang und von innen. SITE=x,y wie GROSS.
        $sx = 4870.0; $sy = 11305.0
        if ($job.SITE -match '^\s*(-?[\d.]+)\s*,\s*(-?[\d.]+)') { $sx = [double]$Matches[1]; $sy = [double]$Matches[2] }
        $null = Eval "OP_UE_TEILE = []; fdR = ""$($job.ROEHRE)"" createVehicle [$(N $sx), $(N $sy), 0]; fdR setPos [$(N $sx), $(N $sy), 0]; fdR setDir 0; true"
        $n = 0; $last = -1; $t0g = Get-Date
        while (((Get-Date) - $t0g).TotalSeconds -lt 120) {
            Start-Sleep -Seconds 2
            try { $n = [int](Eval 'format ["%1", count OP_UE_TEILE]') } catch { continue }
            if ($n -gt 0 -and $n -eq $last) { break }
            $last = $n
        }
        Check ($n -ge 5) "Roehre aufgebaut: $n Teile ($([int]((Get-Date) - $t0g).TotalSeconds) s)"
        $h = [double]::Parse((Eval 'format ["%1", ((getPosASL fdR) select 2) - ((getPos fdR) select 2)]'), $inv)
        $null = Eval "fdCam = ""camera"" camCreate [$(N ($sx - 18)), $(N ($sy - 20)), 14]; fdCam cameraEffect [""internal"", ""back""]; fdCam camSetTarget [$(N $sx), $(N $sy), 1.5]; fdCam camSetFov 0.8; fdCam camCommit 0; true"
        Start-Sleep -Seconds 5; Shot 'roehre-aussen'
        $null = Eval "fdCam camSetPos [$(N $sx), $(N ($sy - 11)), 1.8]; fdCam camSetTarget [$(N $sx), $(N ($sy + 6)), 1.2]; fdCam camSetFov 0.9; fdCam camCommit 0; true"
        Start-Sleep -Seconds 4; Shot 'roehre-eingang'
        $null = Eval "fdCam camSetPos [$(N ($sx + 0.5)), $(N ($sy - 3)), 1.9]; fdCam camSetTarget [$(N ($sx - 0.5)), $(N ($sy + 8)), 1.4]; fdCam camSetFov 0.9; fdCam camCommit 0; true"
        Start-Sleep -Seconds 4; Shot 'roehre-innen'
        $null = Eval 'fdCam cameraEffect ["terminate", "back"]; camDestroy fdCam; true'
        # Stehen in der Mitte: 1,5 m ueber der Unterkante absetzen
        $null = Eval "player setPosASL [$(N $sx), $(N $sy), $(N ($h + 1.5))]; player setDir 0; true"
        Start-Sleep -Seconds 4
        $z = [double]::Parse((Eval 'format ["%1", (getPosASL player) select 2]'), $inv)
        Check (($z -gt $h - 0.3) -and ($z -lt $h + 2.6)) "Stehen in der Roehre: $(N ($z - $h)) m ueber der Unterkante"
        Shot 'roehre-spieler'
        # KI von Sueden nach Norden
        $null = Eval "a1 setPosASL [$(N $sx), $(N ($sy - 9)), $(N ($h + 1.0))]; a1 doMove [$(N $sx), $(N ($sy + 12)), 0]; true"
        $maxx = 0.0; $innen = 0; $ax = 0.0; $ay = -9.0
        for ($k = 0; $k -lt 25; $k++) {
            Start-Sleep -Seconds 1
            $ap = (Eval 'format ["%1|%2", (getPos a1) select 0, (getPos a1) select 1]').Split('|')
            $ax = [double]::Parse($ap[0], $inv) - $sx; $ay = [double]::Parse($ap[1], $inv) - $sy
            if ([Math]::Abs($ay) -lt 5) { $innen++; $maxx = [Math]::Max($maxx, [Math]::Abs($ax)) }
            if ($k -eq 8) { Shot 'roehre-ki' }
        }
        Res "INFO  KI nach 25 s bei x $(N $ax), y $(N $ay) (relativ zur Roehrenmitte), $innen s in der Roehre, seitlich hoechstens $(N $maxx) m"
        Check ($ay -gt 4) "KI laeuft durch die Roehre nach Norden: $(N ($ay + 9)) m"
        Check (($innen -gt 0) -and ($maxx -lt 3.5)) "KI bleibt zwischen den Waenden (seitlich hoechstens $(N $maxx) m)"
        $script:keepOpen = $false
        return
    }
    if ($job.GROSS) {
        # GROSS=<Klasse> (15.11., ue2op.py): ein grosses/begehbares Modell (Hoehle, Photogrammetrie) ueber sein
        # Aufbau-Objekt aufstellen; pruefen: alle Kacheln da, Stehen auf dem Roadway in jeder Kachel (kein Durchfallen),
        # ein KI-Soldat laeuft 10 s; Bilder von aussen und innen. SITE=x,y (Standard 4870,11305 wie TEILE).
        $sx = 4870.0; $sy = 11305.0
        if ($job.SITE -match '^\s*(-?[\d.]+)\s*,\s*(-?[\d.]+)') { $sx = [double]$Matches[1]; $sy = [double]$Matches[2] }
        $null = Eval "OP_UE_TEILE = []; fdG = ""$($job.GROSS)"" createVehicle [$(N $sx), $(N $sy), 0]; fdG setPos [$(N $sx), $(N $sy), 0]; true"
        $n = 0; $last = -1; $t0g = Get-Date
        while (((Get-Date) - $t0g).TotalSeconds -lt 120) {
            Start-Sleep -Seconds 2
            try { $n = [int](Eval 'format ["%1", count OP_UE_TEILE]') } catch { continue }
            if ($n -gt 0 -and $n -eq $last) { break }
            $last = $n
        }
        Check ($n -gt 0) "Kacheln aufgebaut: $n ($([int]((Get-Date) - $t0g).TotalSeconds) s)"
        $null = Eval "fdCam = ""camera"" camCreate [$(N ($sx - 40)), $(N ($sy - 40)), 30]; fdCam cameraEffect [""internal"", ""back""]; fdCam camSetTarget [$(N $sx), $(N $sy), 2]; fdCam camSetFov 0.9; fdCam camCommit 0; true"
        Start-Sleep -Seconds 4; Shot 'gross-aussen'
        $null = Eval 'fdCam cameraEffect ["terminate", "back"]; camDestroy fdCam; true'
        $okc = 0
        for ($i = 0; $i -lt $n; $i++) {
            # Mitte der Kachel (Ursprung = Grundflaechenmitte), 1,2 m darueber absetzen; nach 3 s nicht tiefer als 0,6 m darunter
            $r = Eval "_t = OP_UE_TEILE select $i; _p = getPosASL _t; player setPosASL [(_p select 0), (_p select 1), (_p select 2) + 1.2]; fdZ = (_p select 2); format [""%1"", fdZ]"
            Start-Sleep -Seconds 3
            $z = Eval 'format ["%1|%2", (getPosASL player) select 2, fdZ]'
            $zz = $z.Split('|')
            $ok = ([double]::Parse($zz[0], $inv) -gt [double]::Parse($zz[1], $inv) - 0.6) -and ([double]::Parse($zz[0], $inv) -lt [double]::Parse($zz[1], $inv) + 6)
            if ($ok) { $okc++ } else { Res "INFO  Kachel $i : Spieler bei $($zz[0]), Kachelboden $($zz[1])" }
            if ($i -eq [Math]::Floor($n / 2)) { Shot 'gross-innen' }
        }
        Check ($okc -eq $n) "Stehen in den Kacheln: $okc von $n"
        $r = Eval "_t = OP_UE_TEILE select $([Math]::Floor($n / 2)); _p = getPosASL _t; a1 setPosASL [(_p select 0), (_p select 1), (_p select 2) + 0.5]; fdA = getPosASL a1; a1 doMove [(_p select 0) + 15, (_p select 1), 0]; true"
        Start-Sleep -Seconds 12
        $d = [double]::Parse((Eval 'format ["%1", a1 distance fdA]'), $inv)
        Check ($d -gt 2) "KI laeuft in der Hoehle: $(N $d) m in 12 s"
        $script:keepOpen = $false
        return
    }
    # ---- Demo-Karte aufbauen: Schachtmitte auf SITE, Gelaendehoehe dort ueber eine unsichtbare Sonde ----
    $null = Eval 'fdPr = "HeliHEmpty" createVehicle [100, 100, 0]; true'
    function TH($x, $y) { [double]::Parse((Eval "fdPr setPos [$(N $x), $(N $y), 0]; format [""%1"", (getPosASL fdPr) select 2]"), $inv) }
    if ($job.SITE -eq 'auto') {
        $best = $null; $t0s = Get-Date; $dbg = 0
        for ($x = 800; $x -le 12000; $x += 400) {
            for ($y = 800; $y -le 12000; $y += 400) {
                $c = TH $x $y
                if ($c -lt 60) { continue }
                $hs = foreach ($a in 0..7) { TH ($x + 25 * [Math]::Cos($a * 0.785)) ($y + 25 * [Math]::Sin($a * 0.785)) }
                $span = (($hs + $c) | Measure-Object -Maximum -Minimum | ForEach-Object { $_.Maximum - $_.Minimum })
                if ($span -gt 3 -or ($null -ne $best -and $span -ge $best[2])) { continue }
                # frei von Baeumen und Haeusern im Umkreis 30 m (Schacht r 16 m, Treppenturm, Baumkronen)
                $null = Eval 'fdPr setPos [100, 100, 0]; true'
                $fr = [double]::Parse((Eval "_n = nearestObject [$(N $x), $(N $y), 0]; _d = 999; if (!(isNull _n)) then {_p = getPos _n; _dx = (_p select 0) - $(N $x); _dy = (_p select 1) - $(N $y); _d = sqrt ((_dx * _dx) + (_dy * _dy))}; format [""%1"", _d]"), $inv)
                if ($dbg -lt 10) { Res "INFO  Kandidat $x, $y : Gelaende $(N $c), Unterschied $(N $span), naechstes Objekt $(N $fr) m"; $dbg++ }
                if ($fr -lt 30) { continue }
                $best = @($x, $y, $span, $c, $fr)
            }
        }
        if ($null -eq $best) { Res 'FAIL  keine Stelle mit Gelaende >= 60 m gefunden'; throw 'kein Ort' }
        Res "INFO  Ort automatisch: $($best[0]), $($best[1]) (Gelaende $(N $best[3]) m, Hoehenunterschied im Umkreis 25 m: $(N $best[2]) m, naechstes Objekt $(N $best[4]) m, Suche $([int]((Get-Date) - $t0s).TotalSeconds) s)"
        $site = @([double]$best[0], [double]$best[1])
    } else { $site = Nums $job.SITE }
    $h = TH $site[0] $site[1]
    Res "INFO  Schachtmitte $(N $site[0]), $(N $site[1]); Gelaende $(N $h) m ASL"
    if ($job.PROBE) {
        # Messung: einzelne Teile nacheinander setzen und die Zeit je createVehicle stoppen (zweimal: Laden + Setzen,
        # dann nur Setzen mit geladenem Modell)
        foreach ($round in 1, 2) {
            foreach ($c in $job.PROBE.Split(',')) {
                $c = $c.Trim(); $tp = Get-Date
                try { $null = Eval "_o = ""OP_FabTunnel_$c"" createVehicle [$(N $site[0]), $(N $site[1]), 0]; _o setPosASL [$(N $site[0]), $(N $site[1]), $(N $h)]; true" }
                catch { Res "FAIL  Messung $c (Runde $round): $_"; continue }
                Res "INFO  Messung Runde ${round}: OP_FabTunnel_$c $([int]((Get-Date) - $tp).TotalMilliseconds) ms"
            }
        }
        $script:keepOpen = $false
        return
    }
    $t0 = Get-Date
    if ($job.LICHT) {  # LICHT=helligkeit/umgebung/rot (Regler aus aufbau.sqs / lights.sqs)
        $lv = $job.LICHT.Split('/')
        $null = Eval "OP_FAB_LICHT = $($lv[0]); OP_FAB_LICHT_AMB = $($lv[1]); OP_FAB_LICHT_ROT = $($lv[2]); true"
    }
    if ($job.ANLAGE -in '1','2') {  # ANLAGE=2: danach noch eine zweite Anlage (unten). ANLAGE=1: wie im Editor -- das Objekt OP_FabTunnel_Anlage setzen, sein init-Ereignis baut auf
        $null = Eval "OP_FAB_TEILE = []; fdAnl = ""OP_FabTunnel_Anlage"" createVehicle [$(N $site[0]), $(N $site[1]), 0]; true"
        Res "INFO  ANLAGE=1: Editor-Objekt gesetzt, Aufbau ueber EventHandlers/init"
    } else {
        $null = Eval "OP_FAB_TEILE = []; [$(N $site[0]), $(N $site[1]), $(N $h)] exec ""\op_tunfab\aufbau.sqs""; true"
    }
    $n = 0; $last = -1
    while (((Get-Date) - $t0).TotalSeconds -lt 600) {
        Start-Sleep -Seconds 5
        try { $n = [int](Eval 'format ["%1", count OP_FAB_TEILE]') } catch { continue }
        # Teilezahl aus aufbau.sqs (OP_FAB_N, seit den kleinen Optik-Teilen 273), aeltere Pakete: EXPECT
        try { $e = [int](Eval 'format ["%1", OP_FAB_N]'); if ($e -gt 0) { $job.EXPECT = "$e" } } catch { }
        if ($n -ge [int]$job.EXPECT -or ($n -gt 0 -and $n -eq $last)) { break }
        $last = $n
    }
    Start-Sleep -Seconds 5
    $nl = [int](Eval 'format ["%1", count OP_TK_LAMPS]')
    Check ($n -eq [int]$job.EXPECT) "Demo-Karte aufgebaut: $n von $($job.EXPECT) Objekten ($([int]((Get-Date) - $t0).TotalSeconds) s)"
    Check ($nl -ge 40) "Lichter der Demo-Karte eingeschaltet: $nl"
    # Massstab der Anlage (fab_demo.py OP_FAB_SCALE, seit 11.11. 1,2): alle Punkte unten sind im Massstab 1 notiert
    $S = [double]::Parse($job.SCALE, $inv)
    function M($rx, $rz) { @(($site[0] + $S * $rx), ($site[1] + $S * $rz)) }
    if ($job.VERGLEICH) {
        # VERGLEICH=vergleich-posen.txt: dieselben Blicke wie auf den Fab-Bildern (Posen in Spielkoordinaten der Anlage,
        # Ursprung Unreal-Ursprung; die Schachtmitte liegt bei x -31 * S), Sichtfeld in Grad (horizontal, 16:9)
        $null = Eval "fdCam = ""camera"" camCreate [$(N $site[0]), $(N $site[1]), 5]; fdCam cameraEffect [""internal"", ""back""]; true"
        $sx = 31.0 * $S
        foreach ($line in Get-Content (Join-Path $here $job.VERGLEICH)) {
            if ($line -match '^\s*#' -or -not $line.Trim()) { continue }
            $f = $line.Split(';'); $v = @($f[1..7] | ForEach-Object { [double]::Parse($_, $inv) })
            $fov = [Math]::Tan([double]::Parse($f[7], $inv) * [Math]::PI / 360)  # gemessen (fabvgl2): tan(halbes Sichtfeld) = camSetFov
            $null = Eval "fdCam camSetFov $(N $fov); fdCam camSetPos [$(N ($site[0] + $v[0] + $sx)), $(N ($site[1] + $v[2])), $(N $v[1])]; fdCam camSetTarget [$(N ($site[0] + $v[3] + $sx)), $(N ($site[1] + $v[5])), $(N $v[4])]; fdCam camCommit 0; true"
            Start-Sleep -Seconds 4
            Shot "vgl-$($f[0])"
        }
        Start-Sleep -Seconds 4  # das letzte Bild wurde sonst nicht mehr geschrieben (fabvgl2-4: 09 fehlte)
        Res "INFO  Vergleichsbilder: $($job.VERGLEICH)"
        $script:keepOpen = $false
        return
    }
    if ($job.FAHRT) {
        # FAHRT=1 (18.11.): Spieler und ein KI-Soldat stehen im Korb an der Tuer (nicht in der Mitte), Fahrt hinauf und
        # wieder hinab. Auf der Fahrt nach unten blieben Mitfahrer ~2 m vor dem Halt ueber dem Korb haengen.
        $cp = Nums (Eval 'format ["%1", getPosASL OP_FAB_AUFZUG]')
        $nx = 0.82; $ny = 0.573; $tx = -0.573; $ty = 0.82
        # beide 0,85 m vor der Korbmitte zur Tuer hin, 0,35 m seitlich versetzt (0,7 m seitlich lag zu nah an der
        # Seitenwand: der KI-Soldat rutschte beim Absetzen in den Spalt unter den Korb)
        $px = $cp[0] + 0.85 * $nx - 0.35 * $tx; $py = $cp[1] + 0.85 * $ny - 0.35 * $ty
        $ax = $cp[0] + 0.85 * $nx + 0.35 * $tx; $ay = $cp[1] + 0.85 * $ny + 0.35 * $ty
        $null = Eval "player setPosASL [$(N $px), $(N $py), $(N ($cp[2] + 0.1))]; true"
        $null = Eval "fdFU = objNull; ""SoldierWB"" createUnit [[$(N $ax), $(N $ay), 0], group a1, ""fdFU = this""]; true"
        Start-Sleep -Seconds 1
        $null = Eval "fdFU setPosASL [$(N $ax), $(N $ay), $(N ($cp[2] + 0.1))]; fdFU disableAI ""MOVE""; true"
        Start-Sleep -Seconds 3
        function Lage($tag) {
            $v = Nums (Eval 'format ["%1", [(getPosASL OP_FAB_AUFZUG) select 2, (getPosASL player) select 2, (getPosASL fdFU) select 2, alive player, alive fdFU]]')
            $r = Eval 'format ["%1|%2", alive player, alive fdFU]'
            Res ("INFO  {0}: Korb {1}  Spieler +{2}  KI +{3}  lebt {4}" -f $tag, (N $v[0]), (N ($v[1] - $v[0])), (N ($v[2] - $v[0])), $r)
            return @(($v[1] - $v[0]), ($v[2] - $v[0]), $r)
        }
        $null = Lage 'Start unten'
        $null = Eval '[OP_FAB_AUFZUG, player, 0] exec "\op_tunfab\aufzug.sqs"; true'
        Start-Sleep -Seconds 22
        $o = Lage 'oben'
        Check ([Math]::Abs($o[0]) -lt 0.4 -and [Math]::Abs($o[1]) -lt 0.4) "Hinauf: beide im Korb (Spieler +$(N $o[0]), KI +$(N $o[1]))"
        # aufzug.sqs laesst KI-Mitfahrer am Ziel 2,2 m vor den Korb treten: fuer die Fahrt hinab wieder hineinstellen
        $ct = (Nums (Eval 'format ["%1", getPosASL OP_FAB_AUFZUG]'))[2]
        $null = Eval "fdFU setPosASL [$(N $ax), $(N $ay), $(N ($ct + 0.1))]; true"
        Start-Sleep -Seconds 2
        $null = Lage 'oben wieder im Korb'
        $null = Eval '[OP_FAB_AUFZUG, player, 0] exec "\op_tunfab\aufzug.sqs"; true'
        Start-Sleep -Seconds 9
        $worst = 0.0
        foreach ($i in 1..16) {
            $o = Lage "hinab $i"
            $worst = [Math]::Max($worst, [Math]::Max([Math]::Abs($o[0]), [Math]::Abs($o[1])))
            if ($i -eq 10) { $null = Eval "fdCam = ""camera"" camCreate [$(N ($cp[0] - 1.8 * $nx)), $(N ($cp[1] - 1.8 * $ny)), 0]; fdCam cameraEffect [""internal"", ""back""]; fdCam camSetFov 0.9; true" }
            if ($i -ge 10) {
                $cz = (Nums (Eval 'format ["%1", getPosASL OP_FAB_AUFZUG]'))[2]
                $null = Eval "fdCam camSetPos [$(N ($cp[0] - 1.0 * $nx)), $(N ($cp[1] - 1.0 * $ny)), $(N ($cz - $h + 2.6))]; fdCam camSetTarget [$(N $px), $(N $py), $(N ($cz - $h + 0.6))]; fdCam camCommit 0; true"
                Shot "fahrt-hinab-$i"
            }
            Start-Sleep -Milliseconds 500
        }
        Start-Sleep -Seconds 3
        $o = Lage 'unten angekommen'
        Shot 'fahrt-unten'
        Check ([Math]::Abs($o[0]) -lt 0.4 -and [Math]::Abs($o[1]) -lt 0.4 -and $o[2] -eq 'true|true') "Hinab: beide bis unten im Korb und am Leben (Spieler +$(N $o[0]), KI +$(N $o[1]), lebt $($o[2]))"
        Check ($worst -lt 0.6) "Hinab: nie ueber dem Korb gehangen (groesster Abstand zum Boden $(N $worst) m)"
        $script:keepOpen = $false
        return
    }
    if ($job.KORB) {
        # KORB=1 (18.11.): Korblampe bei Nacht -- an (helles Glas), Rundumleuchte (rotes Glas, rotes Licht kreist um die
        # Lampenachse aus der Wand), danach wieder an; dazu ein rotes Signal vor und nach Funk aus/an (Rot-Faktor).
        $null = Eval 'skipTime (23 - daytime); true'
        Start-Sleep -Seconds 4
        $k = Nums (Eval 'format ["%1", (OP_FAB_AUFZUEGE select 0) select 7]')
        $cz = Nums (Eval 'format ["%1", getPosASL OP_FAB_AUFZUG]')
        # Modell (x, y oben, z) -> ASL (x, z, y); Kopf, Achse aus der Wand
        $hx = $cz[0] + $k[0]; $hy = $cz[1] + $k[2]; $hz = $cz[2] + $k[1]
        $ex = $hx + 1.6 * $k[3] + 0.6 * $k[6]; $ey = $hy + 1.6 * $k[5] + 0.6 * $k[8]; $ez = $hz + 1.6 * $k[4] + 0.6 * $k[7] - 0.3
        Res "INFO  Korblampe: Kopf ASL $(N $hx), $(N $hy), $(N $hz); Achse $(N $k[3]), $(N $k[4]), $(N $k[5])"
        $null = Eval "fdCam = ""camera"" camCreate [$(N $ex), $(N $ey), $(N ($ez - $h))]; fdCam cameraEffect [""internal"", ""back""]; fdCam camSetFov 0.75; fdCam camSetTarget [$(N $hx), $(N $hy), $(N ($hz - $h))]; fdCam camCommit 0; true"
        Start-Sleep -Seconds 3
        Shot 'korb-an'
        $null = Eval 'OP_FAB_AUFZUG_BELEGT = OP_FAB_AUFZUG_BELEGT + [OP_FAB_AUFZUG]; [OP_FAB_AUFZUG] exec "\op_tunfab\rkl.sqs"; true'
        Start-Sleep -Seconds 2
        foreach ($i in 1..6) { Shot "korb-rkl-$i"; Start-Sleep -Milliseconds 130 }
        # Weiter weg: das kreisende Licht auf den Waenden
        $null = Eval "fdCam camSetPos [$(N ($hx + 3.2 * $k[3])), $(N ($hy + 3.2 * $k[5])), $(N ($hz + 3.2 * $k[4] - $h - 0.4))]; fdCam camSetFov 1.1; fdCam camCommit 0; true"
        Start-Sleep -Seconds 1
        foreach ($i in 1..4) { Shot "korb-rkl-weit-$i"; Start-Sleep -Milliseconds 200 }
        $null = Eval 'OP_FAB_AUFZUG_BELEGT = OP_FAB_AUFZUG_BELEGT - [OP_FAB_AUFZUG]; true'
        Start-Sleep -Seconds 7
        $rkl = Eval 'format ["%1", OP_FAB_AUFZUG in OP_FAB_RKL]'
        Check ($rkl -eq 'false') "Rundumleuchte nach 5 s Nachleuchten aus ($rkl)"
        Shot 'korb-wieder-an'
        # Rot-Faktor: ein rotes Signal vor und nach Funk aus/an
        $sig = Eval 'fbR = -1; fbI = 0; {if (fbR < 0 && ((_x select 1) == 0) && ((_x select 2) == 0)) then {fbR = fbI}; fbI = fbI + 1} forEach OP_TK_LC; format ["%1", getPosASL (OP_TK_LAMPS select fbR)]'
        $sp = Nums $sig
        if ($sp.Count -ge 3) {
            $null = Eval "fdCam camSetPos [$(N ($sp[0] + 3)), $(N ($sp[1] + 3)), $(N ($sp[2] - $h + 0.5))]; fdCam camSetTarget [$(N $sp[0]), $(N $sp[1]), $(N ($sp[2] - $h - 0.5))]; fdCam camSetFov 1.0; fdCam camCommit 0; true"
            Start-Sleep -Seconds 2; Shot 'rot-vorher'
            $null = Eval '[false] exec "\op_tunfab\lampen.sqs"; true'; Start-Sleep -Seconds 2
            $null = Eval '[true] exec "\op_tunfab\lampen.sqs"; true'; Start-Sleep -Seconds 2
            Shot 'rot-nachher'
        }
        $script:keepOpen = $false
        return
    }
    if ($job.PRUEF) {
        # PRUEF=1 (15.11.): (1) an der Oberflaeche ueber den Tunneln stehen (verdeckte Gelaendeloecher, flache Decke je
        # Zelle: am Hang fehlte der Boden), (2) Lampen bei Nacht an und aus (lampen.sqs), (3) Fahrkorbboden, (4) Vergleichsposen
        $sx = 31.0 * $S; $nn = 0; $ok = 0; $bad = @(); $badp = @()
        # RASTER=<m> (16.11.): dichtes Raster ueber den ganzen Grundriss der Anlage (x -60..85, z -55..55, Massstab 1)
        # statt der 44 Stichproben; jede Stelle, an der ein Soldat durchfaellt, wird danach von oben fotografiert.
        $rxs = @(-40, -25, -10, 5, 20, 35, 50, 65); $rzs = @(-40, -25, -10, 5, 20, 35); $wt = @(700, 500, 2200)
        if ($job.RASTER) {
            $st = [double]::Parse($job.RASTER, $inv)
            $rxs = @(for ($v = -60.0; $v -le 85.0; $v += $st) { $v }); $rzs = @(for ($v = -55.0; $v -le 55.0; $v += $st) { $v })
            $wt = @(500, 300, 1500)
        }
        foreach ($rx in $rxs) {
            foreach ($rz in $rzs) {
                if ([Math]::Sqrt($rx * $rx + $rz * $rz) -lt 16) { continue }  # Schachtoeffnung (r 12,75 m im Massstab 1)
                $sp = M $rx $rz
                # ein frischer Soldat je Punkt, nicht der Spieler: faellt der Spieler 40 m tief, endet die Mission (pruef1/2)
                $null = Eval "fdSU = objNull; ""SoldierWB"" createUnit [[$(N $sp[0]), $(N $sp[1]), 0], group a1, ""fdSU = this""]; true"
                Start-Sleep -Milliseconds $wt[0]
                $null = Eval "fdSU setPos [$(N $sp[0]), $(N $sp[1]), 0]; doStop fdSU; true"
                Start-Sleep -Milliseconds $wt[1]
                $z0 = (Nums (Eval 'format ["%1", getPosASL fdSU]'))[2]
                Start-Sleep -Milliseconds $wt[2]
                $z1 = (Nums (Eval 'format ["%1", getPosASL fdSU]'))[2]
                $null = Eval 'deleteVehicle fdSU; true'
                $nn++
                if ([Math]::Abs($z1 - $z0) -le 0.5) { $ok++ } else { $bad += "($rx, $rz) = Welt $(N $sp[0]), $(N $sp[1]): $(N $z0) -> $(N $z1) m ASL"; $badp += ,@($rx, $rz, $sp[0], $sp[1]) }
            }
        }
        Check ($ok -eq $nn) "Oberflaeche ueber den Tunneln: $ok von $nn Punkten stehen (kein Durchfallen)"
        foreach ($b in $bad) { Res "INFO  durchgefallen: $b" }
        $null = Eval "fdCam = ""camera"" camCreate [$(N $site[0]), $(N $site[1]), 5]; fdCam cameraEffect [""internal"", ""back""]; true"
        foreach ($b in $badp) {  # Bild je Durchfallstelle: von 6 m schraeg oben auf den Punkt
            $null = Eval "fdCam camSetFov 0.9; fdCam camSetPos [$(N ($b[2] - 4)), $(N ($b[3] - 4)), 6]; fdCam camSetTarget [$(N $b[2]), $(N $b[3]), 0]; fdCam camCommit 0; true"
            Start-Sleep -Seconds 2
            Shot "durchfall_$($b[0])_$($b[1])"
        }
        if ($job.RASTER) { Start-Sleep -Seconds 2; $script:keepOpen = $false; return }  # nur das Raster
        function Posen($file, $pre) {
            foreach ($line in Get-Content (Join-Path $here $file)) {
                if ($line -match '^\s*#' -or -not $line.Trim()) { continue }
                $f = $line.Split(';'); $v = @($f[1..7] | ForEach-Object { [double]::Parse($_, $inv) })
                $fov = [Math]::Tan([double]::Parse($f[7], $inv) * [Math]::PI / 360)
                $null = Eval "fdCam camSetFov $(N $fov); fdCam camSetPos [$(N ($site[0] + $v[0] + $sx)), $(N ($site[1] + $v[2])), $(N $v[1])]; fdCam camSetTarget [$(N ($site[0] + $v[3] + $sx)), $(N ($site[1] + $v[5])), $(N $v[4])]; fdCam camCommit 0; true"
                Start-Sleep -Seconds 3
                Shot "$pre-$($f[0])"
            }
        }
        # Fahrkorbboden von oben (Tag, Lampen an)
        $cz = (Nums (Eval 'format ["%1", getPosASL OP_FAB_AUFZUG]'))
        $null = Eval "fdCam camSetFov 0.7; fdCam camSetPos [$(N ($cz[0] + 0.5)), $(N ($cz[1] + 0.5)), $(N ($cz[2] - $h + 2.9))]; fdCam camSetTarget [$(N $cz[0]), $(N $cz[1]), $(N ($cz[2] - $h + 1.2))]; fdCam camCommit 0; true"
        Start-Sleep -Seconds 3
        Shot 'korbboden'
        Posen 'vergleich-fab-1411.txt' 'tag'
        if (Test-Path (Join-Path $here 'schutt-posen.txt')) { Posen 'schutt-posen.txt' 'tag' }
        $null = Eval 'skipTime (23 - daytime); true'
        Start-Sleep -Seconds 4
        Posen 'lampen-posen.txt' 'nacht-an'
        $null = Eval 'fbI = 0; {_x setLightBrightness 0; fbI = fbI + 1} forEach OP_TK_LAMPS; [false] exec "\op_tunfab\lampen.sqs"; true'
        Start-Sleep -Seconds 3
        $an = Eval 'format ["%1", OP_FAB_LAMPEN_AN]'
        Check ($an -eq 'false') "lampen.sqs: Lampen aus (OP_FAB_LAMPEN_AN = $an)"
        Posen 'lampen-posen.txt' 'nacht-aus'
        Posen 'vergleich-fab-1411.txt' 'nacht-aus'
        $null = Eval 'fbI = 0; {_x setLightBrightness ((OP_TK_LB select fbI) * OP_FAB_LICHT); fbI = fbI + 1} forEach OP_TK_LAMPS; [true] exec "\op_tunfab\lampen.sqs"; true'
        Start-Sleep -Seconds 2
        Posen 'lampen-posen.txt' 'nacht-wieder-an'
        Start-Sleep -Seconds 4
        $script:keepOpen = $false
        return
    }
    if ($job.LICHTVERGLEICH) {
        # LICHTVERGLEICH="1.1/0.12/0.5;1.44/0.2/1": je Satz alle Lampen umstellen und dieselben Blicke fotografieren
        $null = Eval "fdCam = ""camera"" camCreate [$(N $site[0]), $(N $site[1]), 5]; fdCam cameraEffect [""internal"", ""back""]; true"
        $views = @(
            @('bahntunnel', (M 33 0.6), (-36.9 * $S), (M 11 0), (-37.2 * $S)),
            @('halle', (M -6 -7), (-36.9 * $S), (M 5 5), (-32 * $S)),
            @('ziegelgang', (M 24 17), (-36.3 * $S), (M 11 17), (-36.6 * $S)))
        $i = 0
        foreach ($set in $job.LICHTVERGLEICH.Split(';')) {
            $i++; $lv = $set.Split('/')
            $null = Eval "fbI = 0; {_c = OP_TK_LC select fbI; _f = $($lv[0]); if ((_c select 1) == 0 && (_c select 2) == 0) then {_f = _f * $($lv[2])}; _x setLightBrightness ((OP_TK_LB select fbI) * _f); _x setLightAmbient [(_c select 0) * $($lv[1]), (_c select 1) * $($lv[1]), (_c select 2) * $($lv[1])]; fbI = fbI + 1} forEach OP_TK_LAMPS; true"
            foreach ($v in $views) {
                $null = Eval "fdCam camSetPos [$(N $v[1][0]), $(N $v[1][1]), $(N $v[2])]; fdCam camSetTarget [$(N $v[3][0]), $(N $v[3][1]), $(N $v[4])]; fdCam camCommit 0; true"
                Start-Sleep -Seconds 3
                Shot "licht$i-$($v[0])"
            }
            Res "INFO  Licht $i = $set (Helligkeit x / Umgebung / Rot x)"
        }
        $script:keepOpen = $false
        return
    }
    # Punkte relativ zur Schachtmitte (Spiel-x Ost, Spiel-z Nord) und Bodenhoehe relativ zum Gelaende (aus wege.json)
    $spots = [ordered]@{
        'bahntunnel' = @(38, -1, -38.33); 'halle' = @(-1, 5, -38.52); 'ziegelgang' = @(22, 17, -37.77) }
    if ($job.STEHPROBEN) {
        # STEHPROBEN=steh-punkte.txt: der Spieler an jeden Wegpunkt (Pose x;Hoehe;z, Hoehe ueber Gelaende), 2 s warten:
        # steht er auf dem Boden (hoechstens 0,35 m daneben)? Prueft den Roadway ueberall, wo die KI laeuft.
        $sx = 31.0 * $S; $ok = 0; $nn = 0; $bad = @()
        foreach ($line in Get-Content (Join-Path $here $job.STEHPROBEN)) {
            if ($line -match '^\s*#' -or -not $line.Trim()) { continue }
            $f = $line.Split(';'); $v = @($f[1..3] | ForEach-Object { [double]::Parse($_, $inv) })
            $want = $h + $v[1]
            $null = Eval "player setPosASL [$(N ($site[0] + $v[0] + $sx)), $(N ($site[1] + $v[2])), $(N ($want + 0.3))]; true"
            Start-Sleep -Milliseconds 2000
            $z = (Nums (Eval 'format ["%1", getPosASL player]'))[2]
            $nn++
            if ([Math]::Abs($z - $want) -le 0.35) { $ok++ } else { $bad += "$($f[0]) (Pose $($f[1]), $($f[2]), $($f[3]): Boden $(N $want), Spieler $(N $z))" }
        }
        Check ($ok -eq $nn) "Stehproben an Wegpunkten: $ok von $nn auf dem Boden"
        foreach ($b in $bad) { Res "INFO  daneben: $b" }
        $script:keepOpen = $false
        return
    }
    if ($job.KOLL) {
        # KOLL=N: Messung "was kostet ein Soldat an der Anlage". N Soldaten stehen still (disableAI MOVE) nacheinander
        # in der Halle, im Bahntunnel, im Ziegelgang und an der Oberflaeche (300 m oestlich); je Ort 25 s. Aus engine.log
        # (World "Sim stage ms/tick", Feld vehicles=) der Mittelwert je Ort. Vermutung (13.11.): Landscape::RoadSurfaceY
        # prueft jede Laufflaechen-Flaeche der Objekte in der Naehe einzeln -- Halle ~52 000, Bahntunnel ~10 000.
        $nK = [int]$job.KOLL
        $null = Eval 'fdK = []; fdKG = group a1; true'
        for ($k = 0; $k -lt $nK; $k++) {
            $null = Eval "fdU = fdKG createUnit [""SoldierWB"", [$(N ($site[0] + 300 + 2 * $k)), $(N ($site[1] + 40)), 0], [], 0, ""NONE""]; fdU setCaptive true; fdU disableAI ""MOVE""; fdK = fdK + [fdU]; true"
        }
        $nk2 = [int](Eval 'format ["%1", count fdK]')
        Res "INFO  KOLL: $nk2 Soldaten erzeugt"
        $marks = @()
        function Phase($name, $px, $pz, $dz, $asl) {
            # Soldaten auf ein 4er-Raster um (px, pz) stellen, Abstand 1 m; asl: Hoehe ASL des Bodens
            for ($k = 0; $k -lt $nK; $k++) {
                $x = $px + ($k % 4) * 1.0 - 1.5; $z = $pz + [Math]::Floor($k / 4) * 1.0 - 1.0
                $null = Eval "(fdK select $k) setPosASL [$(N $x), $(N $z), $(N ($asl + $dz))]; true"
            }
            if ($job.KOLLMODUS -eq 'gehen') {
                # KOLLMODUS=gehen: alle laufen 6 m nach Osten und wieder zurueck (doMove, jeder fuer sich)
                for ($k = 0; $k -lt $nK; $k++) {
                    $x = $px + ($k % 4) * 1.0 - 1.5 + 6; $z = $pz + [Math]::Floor($k / 4) * 1.0 - 1.0
                    $null = Eval "(fdK select $k) enableAI ""MOVE""; (fdK select $k) doMove [$(N $x), $(N $z), 0]; true"
                }
            }
            Start-Sleep -Seconds 5
            $t1 = Get-Date
            Start-Sleep -Seconds 10
            if ($job.KOLLMODUS -eq 'gehen') {
                for ($k = 0; $k -lt $nK; $k++) {
                    $x = $px + ($k % 4) * 1.0 - 1.5; $z = $pz + [Math]::Floor($k / 4) * 1.0 - 1.0
                    $null = Eval "(fdK select $k) doMove [$(N $x), $(N $z), 0]; true"
                }
            }
            Start-Sleep -Seconds 10
            $script:marks += ,@($name, $t1, (Get-Date))
            $pp = Eval 'format ["%1", getPosASL (fdK select 0)]'
            Res "INFO  KOLL $name : erster Soldat bei $pp"
            if ($job.KOLLMODUS -eq 'gehen') { $null = Eval '{_x disableAI "MOVE"; doStop _x} forEach fdK; true' }
            Res "INFO  KOLL $name : $(Get-Date $t1 -Format 'HH:mm:ss') bis $(Get-Date -Format 'HH:mm:ss')"
        }
        $script:marks = @()
        Start-Sleep -Seconds 5; $t1 = Get-Date; Start-Sleep -Seconds 15; $script:marks += ,@('ohne (Soldaten weit weg)', $t1, (Get-Date))
        foreach ($sp in 'halle', 'bahntunnel', 'ziegelgang') {
            $q = $spots[$sp]; $m = M $q[0] $q[1]
            Phase $sp $m[0] $m[1] 0.1 ($h + $S * $q[2])
        }
        $gx = $site[0] + 300; $gy = $site[1] + 60
        $null = Eval "fdPr setPos [$(N $gx), $(N $gy), 0]; true"
        $gh = [double]::Parse((Eval 'format ["%1", (getPosASL fdPr) select 2]'), $inv)
        Phase 'oberflaeche' $gx $gy 0.1 $gh
        $null = Eval '{deleteVehicle _x} forEach fdK; true'
        Start-Sleep -Seconds 4
        # Auswertung aus engine.log (Zeilen mit Zeitstempel [yyyy-MM-dd HH:mm:ss.fff])
        $lines = @(Select-String -Path $log -Pattern 'Sim stage ms/tick' | ForEach-Object Line)
        foreach ($mk in $script:marks) {
            $v = @(); $tt = @(); $ai = @()
            foreach ($l in $lines) {
                if ($l -match '^\[(\d{4}-\d\d-\d\d \d\d:\d\d:\d\d\.\d+)\].*total ([\d.]+)\).*ai=([\d.]+) vehicles=([\d.]+)') {
                    $ts = [DateTime]::ParseExact($Matches[1], 'yyyy-MM-dd HH:mm:ss.fff', $inv)
                    if ($ts -ge $mk[1] -and $ts -le $mk[2]) { $v += [double]$Matches[4]; $ai += [double]$Matches[3]; $tt += [double]$Matches[2] }
                }
            }
            if ($v.Count) {
                Res ("KOLL  {0,-26} vehicles {1,6:0.00} ms/Schritt (hoechstens {4,6:0.00}), ai {5,6:0.00} (hoechstens {6,7:0.00}), gesamt {2,6:0.00} ms ({3} Proben)" -f $mk[0], ($v | Measure-Object -Average).Average, ($tt | Measure-Object -Average).Average, $v.Count, ($v | Measure-Object -Maximum).Maximum, ($ai | Measure-Object -Average).Average, ($ai | Measure-Object -Maximum).Maximum)
            } else { Res "KOLL  $($mk[0]): keine Proben" }
        }
        $script:keepOpen = $false
        return
    }
    if ($job.MANUELL -eq '1') {
        $q = $spots['bahntunnel']; $m = M $q[0] $q[1]
        $null = Eval "player setPosASL [$(N $m[0]), $(N $m[1]), $(N ($h + $S * $q[2] + 0.05))]; player setDir 270; player switchCamera ""EXTERNAL""; true"
        Res 'INFO  MANUELL: Spieler steht im Bahntunnel, das Spiel bleibt offen'
        $script:keepOpen = $true
        return
    }
    foreach ($k in $spots.Keys) {
        $q = $spots[$k]; $m = M $q[0] $q[1]; $want = $h + $S * $q[2]
        $null = Eval "player setPosASL [$(N $m[0]), $(N $m[1]), $(N ($want + 0.05))]; true"
        Start-Sleep -Seconds 6
        $z = (Nums (Eval 'format ["%1", getPosASL player]'))[2]
        Check ([Math]::Abs($z - $want) -lt 0.6) "Stehen: $k (Boden $(N $want), Spieler $(N $z) m ASL)"
        if ($job.SHOTS -ne '0') {
            $null = Eval 'player switchCamera "EXTERNAL"; true'; Start-Sleep -Seconds 3; Shot "3rdperson-$k"
        }
    }
    # ---- KI: a1 laeuft im Bahntunnel 24 m nach Westen, ueber zwei Zellgrenzen ----
    $a = M 38 -1; $b = M 14 -1; $fl = $h - 38.33 * $S
    $null = Eval "a1 setPosASL [$(N $a[0]), $(N $a[1]), $(N ($fl + 0.05))]; true"
    Start-Sleep -Seconds 3
    $w = Walk 'ki-bahntunnel' 'a1' $b[0] $b[1] 90 2.5 $h (-38.33 * $S)
    Check ($w[0]) "KI laeuft durch den Bahntunnel (24 m, $([int]$w[4]) s, $(Where2 $w[1] $b[0] $b[1]))"
    Check ($w[3] -lt $h - 30) "KI bleibt dabei unter der Erde (hoechster Punkt $(N $w[3]) m ASL)"
    # ---- Tuer im Ziegelgang (14.11., Eigentuemer: "unsichtbare Wand, nur rennend durch"): a1 geht durch ----
    $a = M 23.9 12.5; $b = M 26.4 12.5; $fl = $h - 37.77 * $S
    $null = Eval "a1 setPosASL [$(N $a[0]), $(N $a[1]), $(N ($fl + 0.05))]; a1 setSpeedMode ""LIMITED""; true"
    Start-Sleep -Seconds 3
    $w = Walk 'ki-tuer' 'a1' $b[0] $b[1] 40 0.8 $h (-37.77 * $S)
    # nur INFO: der 1,7 m breite Gang hat im 2-m-Wegeraster (ungerade Meter) keinen eigenen Knoten -- ob die KI dort
    # losgeht, haengt am Wegenetz, nicht an der Kollision der Tuer (koll2-1411: blieb am Start stehen)
    Res "INFO  KI langsam durch die Tuer am Ziegelgang: $(if ($w[0]) { 'durch' } else { 'nicht durch' }) ($([int]$w[4]) s, $(Where2 $w[1] $b[0] $b[1]))"
    $null = Eval 'a1 setSpeedMode "NORMAL"; true'
    # ---- Leitern (ladders[] der Engine): a1 an den Fuss jeder Leiter, LADDERONUP, nach 10 s hoeher? ----
    $nlad = 0
    try { $nlad = [int](Eval 'format ["%1", {typeOf _x in ["OP_FabTunnel_leiter1", "OP_FabTunnel_leiter2", "OP_FabTunnel_leiter3", "OP_FabTunnel_leiter4", "OP_FabTunnel_leiter5"]} count OP_FAB_ZEIGEN]') } catch { }
    Check ($nlad -ge 2) "Leitern als eigene Objekte: $nlad"
    for ($k = 0; $k -lt $nlad; $k++) {
        $lp = Nums (Eval "fdL = OP_FAB_ZEIGEN select $k; format [""%1"", getPosASL fdL]")
        # je Leiter ein frischer Soldat (14.11.): a1 hing nach Leiter 2 mitten auf der Leiter, fiel nach LADDEROFF,
        # verletzte sich oder griff am Sims oben die Nachbarleiter (Leiter 1 endet 0,25 m neben dem Fuss von Leiter 3)
        $null = Eval "fdLU = objNull; ""SoldierWB"" createUnit [[$(N $lp[0]), $(N $lp[1]), 0], group a1, ""fdLU = this""]; true"
        Start-Sleep -Seconds 1
        $null = Eval "fdLU setPosASL [$(N $lp[0]), $(N $lp[1]), $(N ($lp[2] + 0.05))]; doStop fdLU; true"
        Start-Sleep -Seconds 2
        $null = Eval 'fdLU action ["LADDERONUP", fdL, 0, 0]; true'
        Start-Sleep -Seconds 15
        $z1 = (Nums (Eval 'format ["%1", getPosASL fdLU]'))[2]
        Check ($z1 -gt $lp[2] + 2.0) "Leiter $($k + 1): KI steigt hinauf (Fuss $(N $lp[2]) m, nach 15 s $(N $z1) m ASL)"
        if ($job.SHOTS -ne '0' -and $k -eq 0) {
            $null = Eval "fdCam2 = ""camera"" camCreate [$(N ($lp[0] + 3)), $(N ($lp[1] + 3)), 0]; fdCam2 cameraEffect [""internal"", ""back""]; fdCam2 camSetPos [$(N ($lp[0] + 3)), $(N ($lp[1] + 2)), $(N ($z1 - $h + 1))]; fdCam2 camSetTarget fdLU; fdCam2 camCommit 0; true"
            Start-Sleep -Seconds 3; Shot "bild7-leiter"
            $null = Eval 'fdCam2 cameraEffect ["terminate", "back"]; camDestroy fdCam2; true'
        }
        $null = Eval 'deleteVehicle fdLU; true'
        Start-Sleep -Seconds 1
    }
    # ---- Aufzug: Spieler in den Korb, aufzug.sqs, nach 25 s oben? ----
    $hasCar = (Eval 'format ["%1", !(isNull OP_FAB_AUFZUG)]') -eq 'true'
    Check $hasCar "Aufzug als eigenes Objekt"
    if ($hasCar) {
        $zz = Nums (Eval 'format ["%1", OP_FAB_AUFZUG_Z]')
        $cp = Nums (Eval 'format ["%1", getPosASL OP_FAB_AUFZUG]')
        $null = Eval "player setPosASL [$(N $cp[0]), $(N $cp[1]), $(N ($cp[2] + 0.45))]; true"
        Start-Sleep -Seconds 4
        $pz0 = (Nums (Eval 'format ["%1", getPosASL player]'))[2]
        # 14.11.: Roadway auf dem sichtbaren Korbboden (+0,03 m; vorher +0,27 auf vier Eckwinkeln)
        Check ([Math]::Abs($pz0 - $cp[2] - 0.05) -lt 0.25) "Steht im Korb (Korb $(N $cp[2]), Spieler $(N $pz0) m ASL)"
        $null = Eval '[OP_FAB_AUFZUG, player, 0] exec "\op_tunfab\aufzug.sqs"; true'
        Start-Sleep -Seconds 5
        # Rundumleuchte (14.11.): laeuft waehrend der Fahrt, die Korblampe haengt am Korb
        $rk = Eval 'fdE = []; {if ((_x select 0) == OP_FAB_AUFZUG) then {fdE = _x}} forEach OP_FAB_AUFZUEGE; fdN = -1; if (count fdE > 6) then {fdN = count (fdE select 6)}; format ["%1|%2", count OP_FAB_RKL, fdN]'
        $rkp = $rk.Split('|')
        Check ([int]$rkp[0] -ge 1) "Rundumleuchte dreht waehrend der Fahrt (OP_FAB_RKL: $($rkp[0]))"
        Check ([int]$rkp[1] -eq 2) "Korblampe am Korb eingehaengt (Eintrag: $($rkp[1]))"
        if ($job.SHOTS -ne '0') {
            $null = Eval 'player switchCamera "EXTERNAL"; true'; Start-Sleep -Seconds 1; Shot "bild8b-rundumleuchte"
        }
        Start-Sleep -Seconds 20
        $cz = (Nums (Eval 'format ["%1", getPosASL OP_FAB_AUFZUG]'))[2]
        $pz = (Nums (Eval 'format ["%1", getPosASL player]'))[2]
        Check ([Math]::Abs($cz - $zz[1]) -lt 0.1) "Aufzug faehrt hinauf (Ziel $(N $zz[1]), Korb $(N $cz) m ASL)"
        Check ([Math]::Abs($pz - $cz - 0.05) -lt 0.4) "Spieler faehrt mit (Spieler $(N $pz), Korb $(N $cz) m ASL)"
        # Schachttore (14.11.): oben gehoben (offen), unten geschlossen
        $tg = Eval 'fdTore = []; {if (count _x > 4) then {fdTore = _x select 4}} forEach OP_FAB_AUFZUEGE; format ["%1", count fdTore]'
        if ([int]$tg -ge 2) {
            $t0z = Nums (Eval 'format ["%1", [((getPosASL ((fdTore select 0) select 0)) select 2) - ((fdTore select 0) select 1), ((getPosASL ((fdTore select 1) select 0)) select 2) - ((fdTore select 1) select 1)]]')
            Check ($t0z[0] -lt 0.1 -and $t0z[1] -gt 2.0) "Tore bei Korb oben: unten zu (Hub $(N $t0z[0])), oben offen (Hub $(N $t0z[1]))"
        } else { Check $false "Schachttore als eigene Objekte: $tg" }
        if ($job.SHOTS -ne '0') {
            $null = Eval 'player switchCamera "EXTERNAL"; true'; Start-Sleep -Seconds 3; Shot "bild8-aufzug-oben"
        }
        $null = Eval '[OP_FAB_AUFZUG, player, 0] exec "\op_tunfab\aufzug.sqs"; true'
        Start-Sleep -Seconds 25
        $cz = (Nums (Eval 'format ["%1", getPosASL OP_FAB_AUFZUG]'))[2]
        Check ([Math]::Abs($cz - $zz[0]) -lt 0.1) "Aufzug faehrt wieder hinab (Korb $(N $cz) m ASL)"
        $rk2 = Eval 'format ["%1", count OP_FAB_RKL]'
        Check ([int]$rk2 -eq 0) "Rundumleuchte nach Ankunft und 5 s Nachleuchten aus (OP_FAB_RKL: $rk2)"
        if ([int]$tg -ge 2) {
            $t1z = Nums (Eval 'format ["%1", [((getPosASL ((fdTore select 0) select 0)) select 2) - ((fdTore select 0) select 1), ((getPosASL ((fdTore select 1) select 0)) select 2) - ((fdTore select 1) select 1)]]')
            Check ($t1z[0] -gt 2.0 -and $t1z[1] -lt 0.1) "Tore bei Korb unten: unten offen (Hub $(N $t1z[0])), oben zu (Hub $(N $t1z[1]))"
        }
    }
    # ---- Tueren (14.11.): eigene Objekte, Aktion "Tuer auf/zu" dreht sie um die Angel ----
    $nt = 0
    try { $nt = [int](Eval 'format ["%1", count OP_FAB_TUEREN]') } catch { }
    Check ($nt -ge 5) "Tueren als eigene Objekte: $nt"
    for ($k = 0; $k -lt $nt; $k++) {
        $tz = Nums (Eval "fdT = OP_FAB_TUEREN select $k; format [""%1"", [getDir (fdT select 0), fdT select 1, fdT select 2]]")
        $null = Eval '[fdT select 0, player, 0] exec "\op_tunfab\tuer.sqs"; true'
        Start-Sleep -Seconds 2
        $d1 = (Nums (Eval 'format ["%1", [getDir (fdT select 0)]]'))[0]
        $null = Eval '[fdT select 0, player, 0] exec "\op_tunfab\tuer.sqs"; true'
        Start-Sleep -Seconds 2
        $d2 = (Nums (Eval 'format ["%1", [getDir (fdT select 0)]]'))[0]
        function AD($a, $b) { $x = (($a - $b) % 360 + 540) % 360 - 180; [Math]::Abs($x) }
        $want1 = if ((AD $tz[0] $tz[1]) -lt 5) { $tz[2] } else { $tz[1] }
        $want2 = if ((AD $want1 $tz[1]) -lt 5) { $tz[2] } else { $tz[1] }
        Check ((AD $d1 $want1) -lt 3 -and (AD $d2 $want2) -lt 3) "Tuer $($k + 1): auf/zu (Start $(N $tz[0]), zu $(N $tz[1]), auf $(N $tz[2]); nach 1. Aktion $(N $d1), nach 2. $(N $d2))"
    }
    # ---- ANLAGE=2: zweite Anlage 300 m oestlich -- eigene Teile, Lampen, Leitern und ein eigener Aufzug ----
    if ($job.ANLAGE -eq '2') {
        $n1 = [int](Eval 'fdCar1 = OP_FAB_AUFZUG; format ["%1", count OP_FAB_TEILE]')
        $l1 = [int](Eval 'format ["%1", count OP_TK_LAMPS]')
        $z1 = [int](Eval 'format ["%1", count OP_FAB_ZEIGEN]')
        $null = Eval "fdAnl2 = ""OP_FabTunnel_Anlage"" createVehicle [$(N ($site[0] + 300)), $(N $site[1]), 0]; true"
        $t2 = Get-Date; $n2 = 0
        while (((Get-Date) - $t2).TotalSeconds -lt 240) {
            Start-Sleep -Seconds 5
            try { $n2 = [int](Eval 'format ["%1", count OP_FAB_TEILE]') } catch { continue }
            if ($n2 -ge 2 * $n1 -and (Eval 'format ["%1", OP_FAB_FERTIG]') -eq 'true') { break }
        }
        Start-Sleep -Seconds 15
        Check ($n2 -eq 2 * $n1) "Zweite Anlage aufgebaut: $n2 Teile (erste allein $n1)"
        $l2 = [int](Eval 'format ["%1", count OP_TK_LAMPS]')
        Check ($l2 -eq 2 * $l1) "Zweite Anlage hat eigene Lampen: $l2 (erste allein $l1)"
        $z2 = [int](Eval 'format ["%1", count OP_FAB_ZEIGEN]')
        Check ($z2 -eq 2 * $z1) "Zweite Anlage hat eigene Leitern/Rufknoepfe: $z2 (erste allein $z1)"
        $na = [int](Eval 'format ["%1", count OP_FAB_AUFZUEGE]')
        $neu = (Eval 'format ["%1", OP_FAB_AUFZUG != fdCar1]') -eq 'true'
        Check ($na -eq 2 -and $neu) "Zwei Aufzuege, je Anlage einer ($na)"
        $zz2 = Nums (Eval 'format ["%1", OP_FAB_AUFZUG_Z]')
        $a1 = (Nums (Eval 'format ["%1", getPosASL fdCar1]'))[2]
        $null = Eval '[OP_FAB_AUFZUG, player, 0] exec "\op_tunfab\aufzug.sqs"; true'
        Start-Sleep -Seconds 25
        $c2 = (Nums (Eval 'format ["%1", getPosASL OP_FAB_AUFZUG]'))[2]
        $c1 = (Nums (Eval 'format ["%1", getPosASL fdCar1]'))[2]
        Check ([Math]::Abs($c2 - $zz2[1]) -lt 0.1 -and [Math]::Abs($c1 - $a1) -lt 0.05) "Aufzug 2 faehrt allein hinauf (Korb 2 $(N $c2), Ziel $(N $zz2[1]); Korb 1 bleibt $(N $c1))"
        $null = Eval '[fdCar1, player, 0] exec "\op_tunfab\aufzug.sqs"; true'
        Start-Sleep -Seconds 25
        $c1b = (Nums (Eval 'format ["%1", getPosASL fdCar1]'))[2]
        $c2b = (Nums (Eval 'format ["%1", getPosASL OP_FAB_AUFZUG]'))[2]
        Check ([Math]::Abs($c1b - $a1) -gt 40 -and [Math]::Abs($c2b - $c2) -lt 0.05) "Aufzug 1 faehrt allein (Korb 1 $(N $a1) -> $(N $c1b); Korb 2 bleibt $(N $c2b))"
    }
    # ---- Bilder mit freier Kamera ----
    if ($job.SHOTS -ne '0') {
        $null = Eval "fdCam = ""camera"" camCreate [$(N $site[0]), $(N $site[1]), 5]; fdCam cameraEffect [""internal"", ""back""]; true"
        function CamShot($name, $p, $py, $t, $ty) {
            $pm = M $p[0] $p[1]; $tm = M $t[0] $t[1]
            # camSetPos: Hoehe ueber dem Gelaende
            $null = Eval "fdCam camSetPos [$(N $pm[0]), $(N $pm[1]), $(N ($S * $py))]; fdCam camSetTarget [$(N $tm[0]), $(N $tm[1]), $(N ($S * $ty))]; fdCam camCommit 0; true"
            Start-Sleep -Seconds 4
            Shot $name
        }
        CamShot 'bild1-schacht-von-oben' @(14, -14) 14 @(0, 0) -25
        CamShot 'bild2-halle' @(-6, -7) -36.9 @(5, 5) -32
        CamShot 'bild3-bahntunnel' @(33, 0.6) -36.9 @(11, 0) -37.2
        CamShot 'bild4-ziegelgang' @(24, 17) -36.3 @(11, 17) -36.6
        CamShot 'bild5-treppenturm' @(22, -10) 4 @(6, 4) 2
        CamShot 'bild6-halle-nach-oben' @(-8, 2) -37 @(0, 0) -5
        CamShot 'bild9-treppe' @(2.5, 3.5) -36.0 @(4.4, 7.8) -34.0
        CamShot 'bild10-lampe' @(33, -1.5) -37.0 @(28, -2.6) -35.8
        $null = Eval 'fdCam cameraEffect ["terminate", "back"]; camDestroy fdCam; true'
    }
} catch {
    Res "FAIL  Abbruch: $_"
    $script:fails++
} finally {
    if ($client) { $client.Dispose() }
    if (-not $script:keepOpen -and -not $p.HasExited) { Stop-Process -Id $p.Id -ErrorAction SilentlyContinue; $p.WaitForExit() }
    Remove-Item (Join-Path $here 'request.running') -ErrorAction SilentlyContinue
}
if (Test-Path $log) {
    $holes = Select-String -Path $log -Pattern 'terrainHole|terrain hole|Wgpu terrain holes|op_tunfab' -SimpleMatch:$false | Select-Object -First 20
    foreach ($l in $holes) { Res ("LOG   " + $l.Line.Trim()) }
    $hl = @(Select-String -Path $log -Pattern 'HouseLink|Paths LOD of' | Select-Object -First 25)
    Res "INFO  KI-Weg durch Gebaeude (HouseLink, $($hl.Count) Zeilen):"
    foreach ($l in $hl) { Res ("LOG   " + $l.Line.Trim()) }
    $cl = @(Select-String -Path $log -Pattern 'Camera underground' | Select-Object -Last 15)
    Res "INFO  Kameraarm unter der Erde ($($cl.Count) Zeilen, die letzten):"
    foreach ($l in $cl) { Res ("LOG   " + $l.Line.Trim()) }
    $errs = @(Select-String -Path $log -Pattern '\[ERRR\]|\[ERROR\]|error' -CaseSensitive:$false | Select-Object -First 15)
    Res "INFO  Fehlerzeilen im Log (erste 15 von $(@(Select-String -Path $log -Pattern '\[ERRR\]|\[ERROR\]').Count)):"
    foreach ($l in $errs) { Res ("LOG   " + $l.Line.Trim()) }
}
Res "ENDE  $($script:passes) PASS, $($script:fails) FAIL"
if ($script:fails -gt 0) { exit 1 } else { exit 0 }
