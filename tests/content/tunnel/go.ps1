# Tunnel-Test (OP Tunnel-Kit): baut auf Everon ein kleines Tunnelnetz auf (Einfahrt, gerades Stueck, Kreuzung,
# Seitenstueck) und prueft mit drei KI-Soldaten ueber den Harness, ob die Gelaendeloecher der Engine tragen:
# Stehen im Tunnel, Oberflaeche ueber dem Tunnel, Laufen im Tunnel und ueber Stueckgrenzen, Hinein- und
# Hinausgehen ueber die Rampe. Ergebnis: ergebnis\<TAG>\ergebnis.txt (PASS/FAIL/INFO), verlauf.csv, Bilder, Log.
#
# Auftrag (request.job, KEY=wert):
#   TAG     Name des Ergebnisordners (Standard: Datum-Uhrzeit)
#   BIN     Ordner mit OpenPoseidon.exe + wgpu_renderer.dll (Standard: bin\ hier, der Build MrDudeX-Tunnel; sonst ..\_OpenPoseidon-Gesamt\bin)
#   GAME    Spieldaten (Standard: ..\Remastered)
#   MOD     der Tunnel-Mod (Standard: @OP_TunnelKit hier)
#   SITE    x,y der Einfahrt auf Everon (Standard 4870,11305: flach, frei; dort stand auch die Sinkhole-Testhoehle)
#   FAB     1 = die Fab-Teile (@OP_TunnelFab, Klassen OP_TunnelFab*) statt des eigenen Kits
#   SHOTS   0 = keine Bilder (Standard 1; beim Fab-Paket immer 0: dessen Optik bekommt keine KI zu sehen)
#   WAIT / QUIET / STALE   wie bei den anderen Waechtern (fremdes Spiel abwarten)
param([string]$JobFile = (Join-Path $PSScriptRoot 'request.job'))
$ErrorActionPreference = 'Stop'
$here = $PSScriptRoot
$cwa = Split-Path $here -Parent
$status = Join-Path $here 'go.status'
$inv = [Globalization.CultureInfo]::InvariantCulture
$job = @{ TAG = ''; BIN = $(if (Test-Path (Join-Path $here 'bin\OpenPoseidon.exe')) { Join-Path $here 'bin' } else { Join-Path $cwa '_OpenPoseidon-Gesamt\bin' }); GAME = (Join-Path $cwa 'Remastered')
          MOD = ''; SITE = '4870,11305'; WAIT = '7200'; QUIET = '30'; STALE = '8'; FAB = '0'; SHOTS = '1' }
if (Test-Path $JobFile) {
    foreach ($line in Get-Content $JobFile) {
        if ($line -match '^\s*([A-Z_]+)\s*=\s*(.*?)\s*$') { $job[$Matches[1]] = $Matches[2] }
    }
}
# TEST=stadt: der Stadt-Regressionstest der KI-Wege (stadt.ps1) statt des Tunnel-Tests; manuell: Mission zum Selberspielen;
# ueexport: Fab-Tunnel aus Unreal exportieren (ueexport.ps1); fabbau: Fab-Paket bauen (fabbau.ps1); uestart: Unreal
# mit Projekt oeffnen (uestart.ps1); fabdemo: die Fab-Demo-Karte aufbauen und testen (fabdemo.ps1); packen: den
# Tunnel-Ordner samt Paketen als ZIP fuer einen anderen PC (packen.ps1); ue2op: ein Unreal-Paket mit einem Auftrag
# als eigenes Add-on (ue2op.ps1, 15.11.)
if ($job.TEST -in @('stadt', 'manuell', 'ueexport', 'fabbau', 'uestart', 'fabdemo', 'laden', 'entpacken', 'packen', 'ue2op')) {
    $sp = Join-Path $here ($job.TEST + '.ps1'); $pe = $null
    $null = [System.Management.Automation.Language.Parser]::ParseFile($sp, [ref]$null, [ref]$pe)
    if ($pe) { $pe | ForEach-Object { "$(Get-Date -Format 'HH:mm:ss') FEHLER $($job.TEST).ps1 Zeile $($_.Extent.StartLineNumber): $($_.Message)" } | Set-Content (Join-Path $here 'go.status'); exit 1 }
    & powershell -NoProfile -ExecutionPolicy Bypass -File $sp -JobFile $JobFile; exit $LASTEXITCODE
}
$fab = $job.FAB -eq '1'
if (-not $job.MOD) { $job.MOD = Join-Path $here $(if ($fab) { '@OP_TunnelFab' } else { '@OP_TunnelKit' }) }
$pboName = if ($fab) { 'op_tunfab.pbo' } else { 'op_tunnelkit.pbo' }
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
Set-Content $result "Tunnel-Test $tag  $(Get-Date -Format s)"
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
if ($job.AIENV) {
    foreach ($kv in ($job.AIENV -split ',')) { $a = $kv.Split('=', 2); if ($a.Count -eq 2) { Set-Item -Path ("env:" + $a[0].Trim()) -Value $a[1].Trim(); Res "INFO  $($a[0].Trim())=$($a[1].Trim())" } }
}
$listener = [Net.Sockets.TcpListener]::new([Net.IPAddress]::Loopback, 0)
$listener.Start(); $port = $listener.LocalEndpoint.Port; $listener.Stop()
$log = Join-Path $out 'engine.log'
$mission = Join-Path $here $(if ($fab) { 'missions\tunnel-test-fab.Eden' } else { 'missions\tunnel-test.Eden' })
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

    # ---- Tunnelnetz aufbauen: Lage der Einfahrt aus ihren Pfadpunkten (Pos1 unten, Pos2 oben) ----
    $site = Nums $job.SITE
    # 1) Gelaendehoehe ueber einen unsichtbaren Hubschrauberlandeplatz (HeliHEmpty) als Sonde; 2) Einfahrt setzen und
    # die Richtung aus ihren Pfadpunkten lesen (Pos1 unten, Pos2 oben)
    $build = @'
tkPr = "HeliHEmpty" createVehicle [SX, SY, 0];
tkGH = {tkPr setPos [_this select 0, _this select 1, 0]; (getPosASL tkPr) select 2};
tkX = SX; tkY = SY; tkH = [tkX, tkY] call tkGH;
tkE = "OP_TunnelEntrance" createVehicle [tkX, tkY, 0]; tkE setDir 0; tkE setPosASL [tkX, tkY, tkH];
tkB = tkE buildingPos 0; tkT = tkE buildingPos 1;
tkUx = (tkB select 0) - (tkT select 0); tkUy = (tkB select 1) - (tkT select 1); tkL = sqrt (tkUx * tkUx + tkUy * tkUy);
format ["%1|%2|%3|%4|%5|%6", tkH, tkL, tkUx, tkUy, typeOf tkE, [tkB, tkT]]
'@
    $r = Eval ($build.Replace('OP_Tunnel', $cls).Replace('SX', (N $site[0])).Replace('SY', (N $site[1])).Replace("`r", '').Replace("`n", ' '))
    Res "INFO  Einfahrt: $r"
    $parts = $r.Split('|')
    $h = [double]::Parse($parts[0], $inv); $bl = [double]::Parse($parts[1], $inv)
    Check ($parts[4] -eq ($cls + 'Entrance')) "Einfahrt erzeugt (Mod geladen: $($parts[4]))"
    Check ($bl -gt 5) "Einfahrt: Pfadpunkte lesbar (Abstand unten-oben $(N $bl) m)"
    if ($bl -gt 5) { $ux = [double]::Parse($parts[2], $inv) / $bl; $uy = [double]::Parse($parts[3], $inv) / $bl }
    else { $ux = 0.0; $uy = -1.0 }   # setDir 0: das Modell-Minus-z zeigt nach Sueden
    $vx = $uy; $vy = -$ux
    $dir = [Math]::Atan2($ux, $uy) * 180 / [Math]::PI
    $sx = $site[0]; $sy = $site[1]
    $s1 = @(($sx + 12 * $ux), ($sy + 12 * $uy)); $c = @(($sx + 24 * $ux), ($sy + 24 * $uy))
    $s2 = @(($c[0] + 12 * $vx), ($c[1] + 12 * $vy))
    # Gelaende an allen Messstellen, bevor die verdeckten Loecher liegen
    $pts = [ordered]@{ s1 = $s1; c = $c; s2 = $s2; t2 = @(($s1[0] + 0.5 * $vx), ($s1[1] + 0.5 * $vy))
                       t8 = @(($c[0] + 0.5 * $vx), ($c[1] + 0.5 * $vy)); t6 = @(($sx - 18 * $ux), ($sy - 18 * $uy))
                       t7 = @(($sx - 16 * $ux), ($sy - 16 * $uy)) }
    $list = ($pts.Values | ForEach-Object { "[$(N $_[0]), $(N $_[1])] call tkGH" }) -join ', '
    $hs = Nums (Eval "format [""%1"", [$list]]")
    $gnd = @{}; $i = 0; foreach ($k in $pts.Keys) { $gnd[$k] = $hs[$i]; $i++ }
    Res "INFO  Gelaende: $(($pts.Keys | ForEach-Object { "$_ $(N $gnd[$_])" }) -join ', ') (Einfahrt $(N $h))"
    $pieces = @'
tkP1 = "OP_TunnelStraight" createVehicle [AX, AY, 0]; tkP1 setDir DA; tkP1 setPosASL [AX, AY, tkH];
tkP2 = "OP_TunnelCross" createVehicle [BX, BY, 0]; tkP2 setDir DA; tkP2 setPosASL [BX, BY, tkH];
tkP3 = "OP_TunnelStraight" createVehicle [CX, CY, 0]; tkP3 setDir DB; tkP3 setPosASL [CX, CY, tkH];
deleteVehicle tkPr;
CAPS
format ["%1|%2|%3", typeOf tkP1, typeOf tkP2, typeOf tkP3]
'@
    $pieces = $pieces.Replace('OP_Tunnel', $cls).Replace('AX', (N $s1[0])).Replace('AY', (N $s1[1])).Replace('BX', (N $c[0])).Replace('BY', (N $c[1]))
    $pieces = $pieces.Replace('CX', (N $s2[0])).Replace('CY', (N $s2[1])).Replace('DA', (N $dir)).Replace('DB', (N ($dir + 90)))
    # Kit v2: Abschlusswaende an den drei offenen Enden (Kreuzung vorn und links, Ende des Seitenstuecks) und die
    # Deckenleuchten (lights.sqs aus dem Paket). Das Fab-Paket hat seit 07.11. beides auch (Abschlusswand in Betonoptik,
    # wenn das Asset keine hat; Leuchten an den Lichtern der Quelle oder an den Orten des Kits).
    $caps = ''
    $pfx = [IO.Path]::GetFileNameWithoutExtension($pboName)
    $ends = @(@(($c[0] + 6 * $ux), ($c[1] + 6 * $uy), $ux, $uy), @(($c[0] - 6 * $vx), ($c[1] - 6 * $vy), -$vx, -$vy),
              @(($s2[0] + 6 * $vx), ($s2[1] + 6 * $vy), $vx, $vy))
    $k = 0
    foreach ($e in $ends) {
        $k++
        $d = [Math]::Atan2($e[2], $e[3]) * 180 / [Math]::PI
        $caps += "tkC$k = ""$($cls)Cap"" createVehicle [$(N $e[0]), $(N $e[1]), 0]; tkC$k setDir $(N $d); tkC$k setPosASL [$(N $e[0]), $(N $e[1]), tkH]; "
    }
    $caps += "[tkE, tkP1, tkP2, tkP3] exec ""\$pfx\lights.sqs"";"
    $pieces = $pieces.Replace('CAPS', $caps)
    $r = Eval ($pieces.Replace("`r", '').Replace("`n", ' '))
    Check ($r -match ($cls + 'Cross')) "Tunnelstuecke erzeugt ($r, Richtung $(N $dir) Grad)"
    $floor = $h - 5.0
    Start-Sleep -Seconds 2

    # ---- T1: steht ein Mann im Tunnel? ----
    $null = Eval "a1 setPosASL [$(N ($s1[0] - 4 * $ux)), $(N ($s1[1] - 4 * $uy)), $(N ($floor + 0.1))]; true"
    Start-Sleep -Seconds 5
    $q = Pos 'a1' $gnd.s1; Log-Pos 'T1' 'a1' $q
    Check ($q[4] -and [Math]::Abs($q[2] - $floor) -lt 0.4) "T1 a1 steht im geraden Stueck auf dem Tunnelboden (z $(N $q[2]), Boden $(N $floor))"

    # ---- T2: traegt die Oberflaeche ueber dem Tunnel? ----
    $null = Eval "a2 setPos [$(N ($s1[0] + 0.5 * $vx)), $(N ($s1[1] + 0.5 * $vy)), 0]; true"
    Start-Sleep -Seconds 5
    $q = Pos 'a2' $gnd.t2; Log-Pos 'T2' 'a2' $q
    Check ($q[4] -and [Math]::Abs($q[2] - $q[3]) -lt 0.5) "T2 a2 steht ueber dem Tunnel auf dem Gelaende (z $(N $q[2]), Gelaende $(N $q[3]))"

    # ---- T3-T5: Laufen im Tunnel (T3: 8 m im selben Stueck; unter 5 m sucht die KI keinen Weg, AIUnit DIST_NOT_SEARCH) ----
    $w = Walk 'T3' 'a1' ($s1[0] + 4 * $ux) ($s1[1] + 4 * $uy) 45 1.8 $gnd.s1 ($floor - $gnd.s1)
    Check ($w[0] -and $w[3] -lt $floor + 1.0) "T3 a1 laeuft im Stueck 8 m weiter ($(N $w[4]) s, z $(N $w[2])..$(N $w[3]); $(Where2 $w[1] ($s1[0] + 4 * $ux) ($s1[1] + 4 * $uy)))"
    $w = Walk 'T4' 'a1' $c[0] $c[1] 60 1.8 $gnd.c ($floor - $gnd.c)
    Check ($w[0] -and $w[3] -lt $floor + 1.0) "T4 a1 laeuft ueber die Stueckgrenze in die Kreuzung ($(N $w[4]) s, z $(N $w[2])..$(N $w[3]); $(Where2 $w[1] $c[0] $c[1]))"
    $tx = $s2[0] + 4 * $vx; $ty = $s2[1] + 4 * $vy
    $w = Walk 'T5' 'a1' $tx $ty 60 1.8 $gnd.s2 ($floor - $gnd.s2)
    Check ($w[0] -and $w[3] -lt $floor + 1.0) "T5 a1 biegt in das Seitenstueck ab ($(N $w[4]) s, z $(N $w[2])..$(N $w[3]); $(Where2 $w[1] $tx $ty))"

    # ---- T6: von der Oberflaeche ueber die Rampe hinein ----
    $null = Eval "a3 setPos [$(N ($sx - 18 * $ux)), $(N ($sy - 18 * $uy)), 0]; true"
    Start-Sleep -Seconds 3
    $w = Walk 'T6' 'a3' $s1[0] $s1[1] 90 2.0 $gnd.s1 ($floor - $gnd.s1)
    Check ($w[0] -and $w[1][2] -lt $floor + 0.6) "T6 a3 geht von der Oberflaeche ueber die Rampe in den Tunnel ($(N $w[4]) s; $(Where2 $w[1] $s1[0] $s1[1]))"

    # ---- T7: hinaus auf die Oberflaeche ----
    $tx = $sx - 16 * $ux; $ty = $sy - 16 * $uy
    $w = Walk 'T7' 'a1' $tx $ty 120 2.5 $gnd.t7
    Check ($w[0] -and [Math]::Abs($w[1][2] - $w[1][3]) -lt 0.6) "T7 a1 geht aus dem Seitenstueck hinaus auf die Oberflaeche ($(N $w[4]) s; $(Where2 $w[1] $tx $ty))"

    # ---- T8: ueber dem Tunnel auf der Oberflaeche laufen (Ziel ueber der Kreuzung) ----
    $w = Walk 'T8' 'a2' ($c[0] + 0.5 * $vx) ($c[1] + 0.5 * $vy) 60 2.5 $gnd.t8
    Check ($w[0] -and $w[2] -gt $gnd.t8 - 1.0) "T8 a2 laeuft ueber dem Tunnel auf der Oberflaeche zur Kreuzung, ohne hineinzufallen ($(N $w[4]) s, z $(N $w[2])..$(N $w[3]); $(Where2 $w[1] ($c[0] + 0.5 * $vx) ($c[1] + 0.5 * $vy)))"

    # ---- Bilder (Skriptkamera, damit die Maus nichts verstellt; Licht im Tunnel) ----
    if ($job.SHOTS -ne '0') {
    # Licht: die Deckenleuchten des Kits (lights.sqs, beim Aufbau eingeschaltet) -- keine Hilfslampen mehr
    $null = Eval "tkCam = ""camera"" camCreate [$(N $sx), $(N $sy), 5]; tkCam cameraEffect [""internal"", ""back""]; true"
    function CamShot($name, $px, $py, $pz, $tx, $ty, $tz) {
        $null = Eval "tkCam camSetPos [$(N $px), $(N $py), $(N $pz)]; tkCam camSetTarget [$(N $tx), $(N $ty), $(N $tz)]; tkCam camCommit 0; true"
        Start-Sleep -Seconds 3
        Shot $name
    }
    CamShot 'bild1-einfahrt-von-oben' ($sx - 22 * $ux) ($sy - 22 * $uy) 7 ($sx + 4 * $ux) ($sy + 4 * $uy) -3
    CamShot 'bild2-oberflaeche-ueber-tunnel' ($c[0] + 18 * $vx - 10 * $ux) ($c[1] + 18 * $vy - 10 * $uy) 12 $c[0] $c[1] 0
    CamShot 'bild3-im-tunnel' ($sx + 7 * $ux) ($sy + 7 * $uy) -3.4 $c[0] $c[1] -3.6
    CamShot 'bild4-rampe-von-unten' ($s1[0]) ($s1[1]) -3.4 ($sx - 8 * $ux) ($sy - 8 * $uy) 0
    CamShot 'bild5-kreuzung-seitenstueck' ($c[0] - 1.5 * $vx + 1.2 * $ux) ($c[1] - 1.5 * $vy + 1.2 * $uy) -3.3 ($s2[0] + 6 * $vx) ($s2[1] + 6 * $vy) -3.8
    $null = Eval 'tkCam cameraEffect ["terminate", "back"]; camDestroy tkCam; true'
    # 3rd-Person-Kamera eines Mannes im Tunnel (Test des Eigentuemers 07.11.: die Kamera blieb oben auf dem Gelaende)
    $null = Eval "player setPosASL [$(N ($s1[0] + 3 * $ux)), $(N ($s1[1] + 3 * $uy)), $(N ($floor + 0.05))]; player setDir $(N ($dir + 180)); player switchCamera ""EXTERNAL""; true"
    Start-Sleep -Seconds 4
    Shot 'bild6-3rdperson-im-tunnel'
    $null = Eval "player setPosASL [$(N ($sx + 2 * $ux)), $(N ($sy + 2 * $uy)), $(N ($h - 4.0))]; player setDir $(N ($dir + 180)); true"
    Start-Sleep -Seconds 4
    Shot 'bild7-3rdperson-rampe'
    } else { Res 'INFO  keine Bilder (SHOTS=0)' }

    # ---- K1/K2: 3rd-Person-Kamera an der Wand (Test des Eigentuemers 07.11. abends: Wand rechts neben ihm, Drehung mit
    # der Maus nach links -> die Kamera schwenkt in die Wand und sprang hinauf auf das Gelaende). Genau so nachgestellt:
    # der Mann steht 0,4 m vor der rechten Innenwand mit Blick den Tunnel entlang und dreht sich mit Mausbewegungen
    # (Harness mouse_motion, wie die Hand des Spielers) nach links, bis die Kamera hinter ihm in die Wand zeigt, dann
    # zurueck. (Lauf 11 drehte mit setDir: Blick und Kamera folgen dem nicht -- der Spieler blickt, wohin die Maus zeigt.)
    # Die Kameralage liest der Harness (terrain_coverage: die Kamera des zuletzt gezeichneten Bildes). Gilt auch fuer das
    # Fab-Paket: dessen Geometrie (Waende, Decke) ist die des Kits; Bilder gibt es dort keine (SHOTS=0).
    $kx = $s1[0] + 1.6 * $vx; $ky = $s1[1] + 1.6 * $vy
    $null = Eval "player setPosASL [$(N $kx), $(N $ky), $(N ($floor + 0.05))]; player setDir $(N $dir); player switchCamera ""EXTERNAL""; true"
    Start-Sleep -Seconds 3
    function CamNow() {
        # [seitlich der Achse (+ = zur rechten Wand), Hoehe ueber dem Boden, Abstand zum Mann waagrecht, Winkel der Kamera
        #  vom Mann aus gegen "hinter ihm" (0 = hinter ihm, 90 = genau in der rechten Wand), x, y, z]
        try { $cov = Send @{ cmd = 'terrain_coverage' } } catch { return $null }
        $q = Nums (Eval 'format ["%1", getPos player]')
        $cx = [double]$cov.camera[0]; $cy = [double]$cov.camera[1]; $cz = [double]$cov.camera[2]
        $side = ($cx - $s1[0]) * $vx + ($cz - $s1[1]) * $vy
        $dx = $cx - $q[0]; $dz = $cz - $q[1]
        $hd = [Math]::Sqrt($dx * $dx + $dz * $dz)
        $back = - ($dx * $ux + $dz * $uy); $right = $dx * $vx + $dz * $vy
        $ang = [Math]::Atan2($right, $back) * 180 / [Math]::PI
        return @($side, ($cy - $floor), $hd, $ang, $cx, $cy, $cz)
    }
    # vorher: Blick den Tunnel entlang -- mit der Maus nachstellen, bis die Kamera hinter ihm steht (|Winkel| < 15)
    for ($i = 0; $i -lt 40; $i++) {
        $k = CamNow
        if ($null -eq $k -or [Math]::Abs($k[3]) -lt 15) { break }
        $null = Send @{ cmd = 'mouse_motion'; dx = $(if ($k[3] -gt 0) { 20 } else { -20 }); dy = 0 }   # Maus nach rechts = Drehung nach rechts
        Start-Sleep -Milliseconds 200
    }
    Start-Sleep -Seconds 2
    $k = CamNow
    if ($null -ne $k) { Res "INFO  K1 Start: Kamera $(N $k[3]) Grad gegen hinter ihm, $(N $k[2]) m entfernt, $(N $k[0]) m seitlich, $(N $k[1]) m ueber dem Boden" }
    if ($job.SHOTS -ne '0') { Shot 'bild8-wand-start' }
    $maxSide = -99.0; $minUp = 99.0; $maxUp = -99.0; $read = 0; $maxAng = -999.0; $steps = 0; $shot45 = $false
    for ($i = 0; $i -lt 60; $i++) {
        $null = Send @{ cmd = 'mouse_motion'; dx = -20; dy = 0 }   # nach links drehen
        $steps++
        Start-Sleep -Milliseconds 250
        $k = CamNow
        if ($null -eq $k) { continue }
        $read++
        $maxSide = [Math]::Max($maxSide, $k[0]); $minUp = [Math]::Min($minUp, $k[1]); $maxUp = [Math]::Max($maxUp, $k[1])
        $maxAng = [Math]::Max($maxAng, $k[3])
        if ($i % 4 -eq 0 -or $k[3] -ge 90) {
            Res "INFO  K1 Schritt $($i + 1): Kamera $(N $k[3]) Grad, $(N $k[2]) m vom Mann, $(N $k[0]) m seitlich (Innenwand bei 2), $(N $k[1]) m ueber dem Boden (Decke bei 3,2)"
        }
        if (-not $shot45 -and $k[3] -ge 45 -and $job.SHOTS -ne '0') { Shot 'bild8-wand-45-grad'; $shot45 = $true }
        if ($k[3] -ge 95) { break }
    }
    if ($job.SHOTS -ne '0') { Start-Sleep -Milliseconds 500; Shot 'bild8-wand-90-grad' }
    Check ($maxAng -ge 80) "K1a die Maus dreht den Mann, bis die Kamera hinter ihm in der rechten Wand waere ($(N $maxAng) Grad, $steps Mausschritte)"
    Check ($read -ge 5 -and $maxSide -lt 1.95 -and $minUp -gt 0.2 -and $maxUp -lt 3.15) "K1 3rd-Person-Kamera bleibt dabei im Tunnel (hoechstens $(N $maxSide) m seitlich, Innenwand bei 2; $(N $minUp)..$(N $maxUp) m ueber dem Boden, Decke bei 3,2; $read Messungen)"
    # K2: zurueckgedreht -- die Kamera geht wieder auf ihren vollen Abstand hinter den Mann (1 m/s)
    for ($i = 0; $i -lt $steps; $i++) { $null = Send @{ cmd = 'mouse_motion'; dx = 20; dy = 0 }; Start-Sleep -Milliseconds 120 }
    Start-Sleep -Seconds 5
    $k = CamNow
    if ($null -ne $k) {
        Check ($k[2] -gt 2.4 -and $k[0] -lt 1.95 -and [Math]::Abs($k[3]) -lt 30) "K2 Kamera nach dem Zurueckdrehen wieder hinter dem Mann ($(N $k[3]) Grad, $(N $k[2]) m entfernt, $(N $k[0]) m seitlich)"
    } else { Check $false 'K2 Kamera nach dem Zurueckdrehen lesbar' }
    if ($job.SHOTS -ne '0') { Shot 'bild8-wand-zurueck' }

    Check (-not $p.HasExited) 'Spiel laeuft am Ende noch (kein Absturz)'
    $null = Send @{ cmd = 'exit' }
    $null = $p.WaitForExit(30000)
} catch {
    Res "FAIL  Abbruch: $_"
    $script:fails++
} finally {
    if ($client) { $client.Dispose() }
    if (-not $p.HasExited) { Stop-Process -Id $p.Id -ErrorAction SilentlyContinue; $p.WaitForExit() }
    Remove-Item (Join-Path $here 'request.running') -ErrorAction SilentlyContinue
}
if (Test-Path $log) {
    $holes = Select-String -Path $log -Pattern 'terrainHole|terrain hole|Wgpu terrain holes|op_tunnelkit' -SimpleMatch:$false | Select-Object -First 20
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
