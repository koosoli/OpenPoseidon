# Pruefung der Mission zum Selberspielen (missions\tunnel-manuell.Eden), Auftrag TEST=manuell: startet sie mit dem
# Harness, prueft den Aufbau (alle Teile, Leuchten), fuehrt den Code jedes Funkbefehls einmal aus (ein Skriptfehler
# beendet das Spiel im Testmodus -- das waere ein FAIL) und macht Bilder aus der Sicht des Spielers.
# (Kopf wie stadt.ps1.) Stadt-Regressionstest (MrDudeX-Ai-Path): stellt bei Everon (noerdlich der Tunnel-Teststelle) normale CWA-Haeuser
# in eine Reihe -- mehrstoeckige Stadthaeuser, Krankenhaus, Gasthaus, zwei mit Leitern -- und laesst a1 in jedem
#   S1 von draussen auf die hoechste Hausposition gehen (buildingPos),
#   S2 von dort auf die tiefste,
#   S4 von dort auf eine Position < 5 m daneben, aber > 2 m hoeher (die "nah, anderes Stockwerk"-Regel, V5),
#   S3 wieder hinaus aufs Gelaende.
# Die Haeuser beruehren sich nicht: der Gebaeudeverbund (HouseLink) darf hier NIE eingreifen -- das prueft der Test
# im Log. Mit AIENV=...=0 (alle Schalter alt) laeuft derselbe Test als Gegenprobe; beide Laeufe zusammen zeigen, dass
# sich fuer normale Haeuser nichts aendert ausser dem, was V5 absichtlich verbessert.
# Aufgerufen von go.ps1, wenn im Auftrag TEST=stadt steht. Ergebnis: ergebnis\<TAG>\ergebnis.txt, verlauf.csv, Log.
param([string]$JobFile = (Join-Path $PSScriptRoot 'request.job'))
$ErrorActionPreference = 'Stop'
$here = $PSScriptRoot
$cwa = Split-Path $here -Parent
$status = Join-Path $here 'go.status'
$inv = [Globalization.CultureInfo]::InvariantCulture
$job = @{ TAG = ''; BIN = $(if (Test-Path (Join-Path $here 'bin\OpenPoseidon.exe')) { Join-Path $here 'bin' } else { Join-Path $cwa '_OpenPoseidon-Gesamt\bin' }); GAME = (Join-Path $cwa 'Remastered')
          MOD = (Join-Path $here '@OP_TunnelKit'); ROW = '4760,11385'; STEP = '45'; WAIT = '7200'; QUIET = '30'; STALE = '8' }
foreach ($line in Get-Content $JobFile) { if ($line -match '^\s*([A-Z_]+)\s*=\s*(.*?)\s*$') { $job[$Matches[1]] = $Matches[2] } }
trap { "$(Get-Date -Format 'HH:mm:ss') FEHLER: $_ (Zeile $($_.InvocationInfo.ScriptLineNumber))" | Add-Content (Join-Path $PSScriptRoot 'go.status'); exit 1 }
function St($s) { "$(Get-Date -Format 'HH:mm:ss') $s" | Add-Content $status }
Set-Content $status "start $(Get-Date -Format s) (Mission manuell)"

# Haeuser: Klasse, Art. Alle aus der CWA-Config (Remastered\BIN\CONFIG.BIN), Klasse House; die letzten zwei haben ladders[].
$houses = @(
    @('Housedum_mesto_in', 'Stadthaus innen'), @('Housecihlovej_dum_in', 'Ziegelhaus innen'),
    @('Housedum_rasovna_in', 'Haus innen (Pos3 fehlt)'), @('Househospital', 'Krankenhaus'),
    @('Househospoda_mesto', 'Gasthaus'), @('ViewTower', 'Wachturm mit Leiter'), @('Househruzdum', 'Haus mit Leiter'))

# ---- ein Spiel zur Zeit (wie go.ps1) ----
function Get-BusySiblings {
    $limit = (Get-Date).AddHours(-[double]$job.STALE)
    Get-ChildItem $cwa -Directory -Filter '_OpenPoseidon-*' -ErrorAction SilentlyContinue |
        Where-Object { $_.FullName -ne $here } | Where-Object {
            $d = $_.FullName
            @('request.running', 'auftrag.running') | Where-Object { $f = Join-Path $d $_; (Test-Path $f) -and ((Get-Item $f).LastWriteTime -gt $limit) }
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

$tag = if ($job.TAG) { $job.TAG } else { 'manuell-' + (Get-Date -Format 'MMdd-HHmm') }
$out = Join-Path $here "ergebnis\$tag"
New-Item -ItemType Directory -Force $out | Out-Null
$result = Join-Path $out 'ergebnis.txt'
$trace = Join-Path $out 'verlauf.csv'
Set-Content $result "Mission manuell $tag  $(Get-Date -Format s)"
Set-Content $trace 'zeit;test;haus;x;y;zAGL;lebt'
$script:fails = 0; $script:passes = 0
function Res($s) { Add-Content $result $s; St $s }
function Check($ok, $what) { if ($ok) { $script:passes++; Res "PASS  $what" } else { $script:fails++; Res "FAIL  $what" } }
function N($v) { ([double]$v).ToString('0.##', $inv) }
function Nums($s) { @([regex]::Matches("$s", '-?\d+(\.\d+)?(e[-+]?\d+)?') | ForEach-Object { [double]::Parse($_.Value, $inv) }) }

$exe = Join-Path $job.BIN 'OpenPoseidon.exe'
if (-not (Test-Path $exe)) { Res "FAIL  kein Build: $exe"; exit 1 }
Res "Build: $exe"
$built = Join-Path $job.BIN 'BUILT-FROM.txt'
if (Test-Path $built) { Res ("       " + ((Get-Content $built) -join ' | ')) }

Wait-GameFree
Set-Content (Join-Path $here 'request.running') "tag=$tag" -ErrorAction SilentlyContinue

$user = Join-Path $out 'user'
New-Item -ItemType Directory -Force $user | Out-Null
$gcfg = Join-Path $env:APPDATA 'CWR\graphics.cfg'
if (Test-Path $gcfg) { Copy-Item $gcfg (Join-Path $user 'graphics.cfg') -Force }
$env:POSEIDON_USER_DIR = $user
$env:POSEIDON_AI_PATHLOG_HOUSE = '1'
if ($job.AIENV) {
    foreach ($kv in ($job.AIENV -split ',')) { $a = $kv.Split('=', 2); if ($a.Count -eq 2) { Set-Item -Path ("env:" + $a[0].Trim()) -Value $a[1].Trim(); Res "INFO  $($a[0].Trim())=$($a[1].Trim())" } }
}
$listener = [Net.Sockets.TcpListener]::new([Net.IPAddress]::Loopback, 0)
$listener.Start(); $port = $listener.LocalEndpoint.Port; $listener.Stop()
$log = Join-Path $out 'engine.log'
$fab = $job.FAB -eq '1'  # FAB=1: die Fab-Demo-Karte (missions\tunnel-fab-manuell.Eden, @OP_TunnelFab)
if ($fab) { $job.MOD = Join-Path $here '@OP_TunnelFab' }
$mission = Join-Path $here $(if ($fab) { 'missions\tunnel-fab-manuell.Eden' } else { 'missions\tunnel-manuell.Eden' })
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
# Position der Einheit, Hoehe ueber dem Gelaende wie buildingPos und doMove: [x, y, z, lebt]. Nicht getPos: das misst
# ueber der Flaeche unter dem Mann (auch einem Stockwerk), ein Mann im ersten Stock hat dort 0 (Stadt-Lauf 1).
# $g: Gelaendehoehe (ASL) am Haus, vor dem Aufstellen gemessen.
function UPos($unit, $g) {
    $s = Eval "format [""%1|%2"", getPosASL $unit, alive $unit]"
    $parts = $s.Split('|'); $n = Nums $parts[0]
    return @($n[0], $n[1], ($n[2] - $g), ($parts[1] -eq 'true'))
}
# geht $unit zum Ziel $t = [x, y, zAGL]? [erreicht, letzte Position, Sekunden]
function Go($test, $hn, $unit, $t, $timeout, $tolXY, $tolZ, $g) {
    $null = Eval "$unit doMove [$(N $t[0]), $(N $t[1]), $(N $t[2])]; true"
    $t0 = Get-Date; $q = $null
    while (((Get-Date) - $t0).TotalSeconds -lt $timeout) {
        Start-Sleep -Seconds 2
        $q = UPos $unit $g
        Add-Content $trace ("{0};{1};{2};{3};{4};{5};{6}" -f (Get-Date -Format 'HH:mm:ss'), $test, $hn, (N $q[0]), (N $q[1]), (N $q[2]), $q[3])
        if (-not $q[3]) { break }
        $dxy = [Math]::Sqrt(($q[0] - $t[0]) * ($q[0] - $t[0]) + ($q[1] - $t[1]) * ($q[1] - $t[1]))
        if ($dxy -le $tolXY -and [Math]::Abs($q[2] - $t[2]) -le $tolZ) { return @($true, $q, ((Get-Date) - $t0).TotalSeconds) }
    }
    return @($false, $q, ((Get-Date) - $t0).TotalSeconds)
}
function Desc($w, $t) {
    $q = $w[1]
    if (-not $q) { return "$(N $w[2]) s, keine Position" }
    $dxy = [Math]::Sqrt(($q[0] - $t[0]) * ($q[0] - $t[0]) + ($q[1] - $t[1]) * ($q[1] - $t[1]))
    "$(N $w[2]) s; Ziel $(N $t[0]),$(N $t[1]) h $(N $t[2]); steht bei $(N $q[0]),$(N $q[1]) h $(N $q[2]), Abstand $(N $dxy) m, dz $(N ($q[2] - $t[2])) m"
}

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


    function Shot($name) { try { $null = Send @{ cmd = 'screenshot'; path = (Join-Path $out ($name + '.png')) } } catch { Res "INFO  Bild $name fehlgeschlagen: $_" } }
    Start-Sleep -Seconds 4
    if ($fab) {
        # Fab: die Anlage baut sich selbst auf (init.sqs), dann stellt sie den Spieler in den Bahntunnel
        $t0 = Get-Date; $n = 0
        while (((Get-Date) - $t0).TotalSeconds -lt 600) {
            Start-Sleep -Seconds 5
            try { $n = [int](Eval 'format ["%1", count OP_FAB_TEILE]') } catch { continue }
            try { $nn = [int](Eval 'format ["%1", OP_FAB_N]') } catch { $nn = 0 }  # Teilezahl aus aufbau.sqs
            if ($nn -gt 0 -and $n -ge $nn) { break }
        }
        Start-Sleep -Seconds 8
        $r = Eval 'format ["%1|%2|%3|%4", count OP_FAB_TEILE, count OP_TK_LAMPS, (getPosASL player select 2) - fbH, OP_FAB_N]'
        Res "INFO  Aufbau: $r ($([int]((Get-Date) - $t0).TotalSeconds) s)"
        $parts = $r.Split('|')
        Check ([int]$parts[0] -eq [int]$parts[3]) "alle Teile der Anlage stehen ($($parts[0]) von $($parts[3]))"
        Check ([int]$parts[1] -ge 40) "Leuchten an ($($parts[1]))"
        Check ([Math]::Abs([double]::Parse($parts[2], $inv) + 38.3 * 1.2) -lt 0.6) "Spieler steht nach dem Aufbau im Bahntunnel ($($parts[2]) m unter dem Gelaende)"
        Shot 'bild1-start-im-bahntunnel'
        $sqm = Get-Content (Join-Path $mission 'mission.sqm') -Raw
        $acts = [regex]::Matches($sqm, 'text="([^"]*)";\s*expActiv="((?:[^"]|"")*)";')
        Res "INFO  Funkbefehle in der Mission: $($acts.Count)"
        $k = 1
        foreach ($m in $acts) {
            $code = $m.Groups[2].Value.Replace('""', '"')
            try { $null = Eval "$code; true"; Check (-not $p.HasExited) "Funkbefehl laeuft: $($m.Groups[1].Value)" }
            catch { Check $false "Funkbefehl laeuft: $($m.Groups[1].Value) ($_)" }
            if ($m.Groups[1].Value -like 'Du:*') { Start-Sleep -Seconds 4; $k++; Shot ("bild$k-" + ($m.Groups[1].Value -replace '[^A-Za-z]', '').ToLower()) }
            Start-Sleep -Milliseconds 500
        }
        # Probe auf Tageslicht unter der Erde: Leuchten aus, im Bahntunnel (sollte fast schwarz sein), dann wieder an
        $null = Eval "{_x setLightBrightness 0} forEach OP_TK_LAMPS; player setPosASL [fbSX + 45.6, fbSY - 1.2, fbH - 45.94]; player setDir 270; true"
        Start-Sleep -Seconds 4
        Shot 'bild8-bahntunnel-leuchten-aus'
        $null = Eval 'fbLampsOn = true; fbI = 0; while {fbI < count OP_TK_LAMPS} do {(OP_TK_LAMPS select fbI) setLightBrightness ((OP_TK_LB select fbI) * OP_FAB_LICHT); fbI = fbI + 1}; true'
        Start-Sleep -Seconds 4
        Shot 'bild9-bahntunnel-leuchten-an'
        Check (-not $p.HasExited) 'Spiel laeuft am Ende noch (kein Absturz)'
        $null = Send @{ cmd = 'exit' }
        $null = $p.WaitForExit(30000)
    } else {
    $r = Eval 'format ["%1|%2|%3|%4", [typeOf tkE, typeOf tkP1, typeOf tkP2, typeOf tkP3, typeOf tkP4, typeOf tkP5, typeOf tkP6], [typeOf tkC1, typeOf tkC2, typeOf tkC3], count OP_TK_LAMPS, tkH]'
    Res "INFO  Aufbau: $r"
    $parts = $r.Split('|')
    Check ($parts[0] -match 'OP_TunnelEntrance' -and $parts[0] -match 'OP_TunnelCorner' -and ([regex]::Matches($parts[0], 'OP_TunnelStraight')).Count -eq 4) 'alle sieben Tunnelteile stehen'
    Check (([regex]::Matches($parts[1], 'OP_TunnelCap')).Count -eq 3) 'drei Abschlusswaende stehen'
    Check ([int]$parts[2] -eq 11) "Leuchten an ($($parts[2]) von 11)"
    # jeden Funkbefehl einmal ausfuehren (Code aus mission.sqm, verdoppelte Anfuehrungszeichen zurueck)
    $sqm = Get-Content (Join-Path $mission 'mission.sqm') -Raw
    $acts = [regex]::Matches($sqm, 'text="([^"]*)";\s*expActiv="((?:[^"]|"")*)";')
    Res "INFO  Funkbefehle in der Mission: $($acts.Count)"
    foreach ($m in $acts) {
        $code = $m.Groups[2].Value.Replace('""', '"')
        try { $null = Eval "$code; true"; Check (-not $p.HasExited) "Funkbefehl laeuft: $($m.Groups[1].Value)" }
        catch { Check $false "Funkbefehl laeuft: $($m.Groups[1].Value) ($_)" }
        Start-Sleep -Milliseconds 500
    }
    # Leuchten wieder an (Funkbefehl 6 schaltet um), Spieler in den Tunnel, Bilder
    $null = Eval 'tkLampsOn = true; {_x setLightBrightness 0.07} forEach OP_TK_LAMPS; player setPosASL [4870, 11296, tkH - 4.9]; player setDir 180; true'
    Start-Sleep -Seconds 4
    Shot 'bild1-spieler-im-tunnel'
    $null = Eval 'player switchCamera "EXTERNAL"; true'
    Start-Sleep -Seconds 3
    Shot 'bild2-spieler-3rdperson'
    $null = Eval 'player setPosASL [4866, 11257, tkH - 4.9]; player setDir 90; true'
    Start-Sleep -Seconds 4
    Shot 'bild3-ecke-hinterer-gang'
    $null = Eval 'player setPosASL [4870, 11308, tkH - 2]; player setDir 0; true'
    Start-Sleep -Seconds 4
    Shot 'bild4-rampe-hinauf'
    Check (-not $p.HasExited) 'Spiel laeuft am Ende noch (kein Absturz)'
    $null = Send @{ cmd = 'exit' }
    $null = $p.WaitForExit(30000)
    }
} catch {
    Res "FAIL  Abbruch: $_"
    $script:fails++
} finally {
    if ($client) { $client.Dispose() }
    if (-not $p.HasExited) { Stop-Process -Id $p.Id -ErrorAction SilentlyContinue; $p.WaitForExit() }
    Remove-Item (Join-Path $here 'request.running') -ErrorAction SilentlyContinue
}
if (Test-Path $log) {
    $errs = @(Select-String -Path $log -Pattern '\[ERRR\]|\[ERROR\]')
    Res "INFO  Fehlerzeilen im Log: $($errs.Count)"
    foreach ($l in ($errs | Select-Object -First 15)) { Res ("LOG   " + $l.Line.Trim()) }
}
Res "ENDE  $($script:passes) PASS, $($script:fails) FAIL"
if ($script:fails -gt 0) { exit 1 } else { exit 0 }
