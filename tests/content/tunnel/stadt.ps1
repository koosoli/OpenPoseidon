# Stadt-Regressionstest (MrDudeX-Ai-Path): stellt bei Everon (noerdlich der Tunnel-Teststelle) normale CWA-Haeuser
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
$job = @{ TAG = ''; BIN = (Join-Path $cwa '_OpenPoseidon-Gesamt\bin'); GAME = (Join-Path $cwa 'Remastered')
          MOD = (Join-Path $here '@OP_TunnelKit'); ROW = '4760,11385'; STEP = '45'; WAIT = '7200'; QUIET = '30'; STALE = '8' }
foreach ($line in Get-Content $JobFile) { if ($line -match '^\s*([A-Z_]+)\s*=\s*(.*?)\s*$') { $job[$Matches[1]] = $Matches[2] } }
trap { "$(Get-Date -Format 'HH:mm:ss') FEHLER: $_ (Zeile $($_.InvocationInfo.ScriptLineNumber))" | Add-Content (Join-Path $PSScriptRoot 'go.status'); exit 1 }
function St($s) { "$(Get-Date -Format 'HH:mm:ss') $s" | Add-Content $status }
Set-Content $status "start $(Get-Date -Format s) (Stadt-Test)"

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

$tag = if ($job.TAG) { $job.TAG } else { 'stadt-' + (Get-Date -Format 'MMdd-HHmm') }
$out = Join-Path $here "ergebnis\$tag"
New-Item -ItemType Directory -Force $out | Out-Null
$result = Join-Path $out 'ergebnis.txt'
$trace = Join-Path $out 'verlauf.csv'
Set-Content $result "Stadt-Test $tag  $(Get-Date -Format s)"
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
$mission = Join-Path $here 'missions\tunnel-test.Eden'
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

    # ---- Haeuser in eine Reihe stellen (setPos nach createVehicle: die Stelle nicht verschieben lassen) ----
    $row = Nums $job.ROW; $step = [double]$job.STEP
    $idx = (0..40 | ForEach-Object { "stT buildingPos $_" }) -join ', '
    $hs = @()
    $null = Eval "stPr = ""HeliHEmpty"" createVehicle [$(N $row[0]), $(N ($row[1] - 30)), 0]; true"   # Sonde fuer die Gelaendehoehe
    for ($i = 0; $i -lt $houses.Count; $i++) {
        $cls = $houses[$i][0]; $bx = $row[0] + $i * $step; $by = $row[1]
        $g = (Nums (Eval "stPr setPos [$(N $bx), $(N $by), 0]; format [""%1"", (getPosASL stPr) select 2]"))[0]
        $r = Eval "stT = ""$cls"" createVehicle [$(N $bx), $(N $by), 0]; stT setDir 0; stT setPos [$(N $bx), $(N $by), 0]; stH$i = stT; format [""%1|%2"", typeOf stT, [$idx]]"
        $parts = $r.Split('|', 2)
        $n = Nums $parts[1]
        $pos = @()
        for ($k = 0; $k + 2 -lt $n.Count; $k += 3) {
            if ($n[$k] -eq 0 -and $n[$k + 1] -eq 0) { break }   # buildingPos ausserhalb: [0, 0, 0]
            $pos += , @($n[$k], $n[$k + 1], $n[$k + 2], ($k / 3))
        }
        $hs += , @{ cls = $cls; art = $houses[$i][1]; x = $bx; y = $by; g = $g; pos = $pos; type = $parts[0] }
        $zs = if ($pos.Count) { ($pos | ForEach-Object { $_[2] } | Measure-Object -Minimum -Maximum) } else { $null }
        Res ("INFO  {0} ({1}): {2} Hauspositionen{3}, Gelaende {4} m" -f $cls, $houses[$i][1], $pos.Count, $(if ($zs) { ", Hoehe $(N $zs.Minimum)..$(N $zs.Maximum) m" } else { '' }), (N $g))
    }
    Check (($hs | Where-Object { $_.type -eq $_.cls }).Count -eq $houses.Count) "alle $($houses.Count) Haeuser erzeugt"
    Start-Sleep -Seconds 2

    # ---- je Haus: rein (hoechste Position), runter (tiefste), nah anderes Stockwerk, raus ----
    foreach ($h in $hs) {
        $hn = $h.cls
        if ($h.pos.Count -lt 1) { Res "INFO  $hn hat keine Hauspositionen -- uebersprungen"; continue }
        $top = $h.pos | Sort-Object { $_[2] } -Descending | Select-Object -First 1
        $low = $h.pos | Sort-Object { $_[2] } | Select-Object -First 1
        $minY = ($h.pos | ForEach-Object { $_[1] } | Measure-Object -Minimum).Minimum
        $outside = @($h.x, ([Math]::Min($minY, $h.y) - 12), 0)
        $null = Eval "a1 setPos [$(N $outside[0]), $(N ($outside[1] - 4)), 0]; true"
        Start-Sleep -Seconds 3

        $w = Go 'S1' $hn 'a1' $top 60 1.5 1.0 $h.g
        Check $w[0] "S1 $hn rein auf Position $($top[3]) (hoechste) -- $(Desc $w $top)"
        if ($h.pos.Count -ge 2 -and $low[3] -ne $top[3]) {
            $w = Go 'S2' $hn 'a1' $low 45 1.5 1.0 $h.g
            Check $w[0] "S2 $hn im Haus auf Position $($low[3]) (tiefste) -- $(Desc $w $low)"
            # S4: von der tiefsten auf eine Position, die nah (< 5 m) aber > 2 m hoeher liegt -- falls es eine gibt
            $near = $h.pos | Where-Object {
                $dxy = [Math]::Sqrt(($_[0] - $low[0]) * ($_[0] - $low[0]) + ($_[1] - $low[1]) * ($_[1] - $low[1]))
                $dxy -lt 5 -and ($_[2] - $low[2]) -gt 2 } | Select-Object -First 1
            if ($w[0] -and $near) {
                $w = Go 'S4' $hn 'a1' $near 30 1.5 1.0 $h.g
                Check $w[0] "S4 $hn nah, anderes Stockwerk: Position $($low[3]) -> $($near[3]) -- $(Desc $w $near)"
            } elseif (-not $near) { Res "INFO  S4 ${hn}: keine Position < 5 m neben der tiefsten und > 2 m hoeher" }
        }
        $w = Go 'S3' $hn 'a1' $outside 60 2.5 1.0 $h.g
        Check $w[0] "S3 $hn hinaus aufs Gelaende -- $(Desc $w $outside)"
    }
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
    # die Haeuser beruehren sich nicht: kein einziger Verbund-Weg darf entstehen
    $hl = @(Select-String -Path $log -Pattern 'HouseLink ')
    Check ($hl.Count -eq 0) "kein Gebaeudeverbund bei Haeusern, die sich nicht beruehren ($($hl.Count) HouseLink-Zeilen)"
    foreach ($l in ($hl | Select-Object -First 10)) { Res ("LOG   " + $l.Line.Trim()) }
    $pl = @(Select-String -Path $log -Pattern 'Paths LOD of' | Select-Object -First 15)
    Res "INFO  Paths-LOD-Meldungen (V8): $($pl.Count)"
    foreach ($l in $pl) { Res ("LOG   " + $l.Line.Trim()) }
    $errs = @(Select-String -Path $log -Pattern '\[ERRR\]|\[ERROR\]')
    Res "INFO  Fehlerzeilen im Log: $($errs.Count)"
    foreach ($l in ($errs | Select-Object -First 15)) { Res ("LOG   " + $l.Line.Trim()) }
}
Res "ENDE  $($script:passes) PASS, $($script:fails) FAIL"
if ($script:fails -gt 0) { exit 1 } else { exit 0 }
