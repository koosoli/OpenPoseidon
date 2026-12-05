# TUNNEL-OPTIK: ein Spielstart, der den Fab-Tunnel an festen Kameraposen unter mehreren Einstellungen ("Armen")
# fotografiert und jedes Bild mit bildkennzahlen.py gegen die Fab-Vorlage bewertet. Wird von go.ps1 (MODE=tunneloptik)
# aufgerufen, geht aber auch von Hand:
#   powershell -File TunnelOptik.ps1 -Bin ..\bin -Game <CWA>\Remastered -TunnelDir <CWA>\_OpenPoseidon-Tunnel -OutRoot ergebnis\x
#
# Ablauf (EIN Start): Spiel im Fenster 1280x720 mit der Tunnel-Testmission und dem Fab-Mod, Harness-Verbindung, Tunnel
# EINMAL aufbauen (aufbau.sqs, Standort SITE), dann fuer jeden Arm: Einstellungen setzen, warten, fuer jede Pose die
# Skriptkamera setzen, warten, Bild machen. Danach (falls Python da ist) bildkennzahlen.py ueber alle Bilder.
#
# Ein Arm ist eine Zeile der Armdatei (ARMS_FILE): erstes Wort = Name, danach Paare name=wert:
#   baseline
#   haze035      WGR_TUNNEL_HAZE_SIGMA=0.035
#   amb05        LAMP_AMB=0.05                       (Umgebungslicht je Lampe = Lampenfarbe * Wert)
#   hell         LAMP_GAIN=2 WGR_CAVE_EXPOSURE_KEY=0.12
#   rotleise     LAMP_GAIN=3 LAMP_RED=0.2               (rote Signallampen nur 0,2 x LAMP_GAIN)
#   vorlage      GRADE=0.96,-2.5,0.59,0.53              (setTunnelGrade: LUT-Staerke, Bias EV, Saettigung Rot, Vignette;
#                                                       LUT = -GradeLut; ein Arm ohne GRADE schaltet sie mit [] aus)
# LAMP_AMB und LAMP_GAIN wirken ueber SQF auf OP_TK_LAMPS (Ausgangswerte: OP_TK_LB, Farben OP_TK_LC aus lights.sqs;
# fehlt OP_TK_LC im Paket, gilt Grau). Jeder andere Name geht als  triRenderTune [name, wert]  an den Renderer; was ein
# Arm nicht nennt, wird vor dem naechsten Arm mit  triRenderTune [name]  zurueckgesetzt. Gibt es den Befehl im Build nicht,
# steht "triRenderTune fehlt" im Protokoll und diese Arme werden uebersprungen.
#
# Posen (POSES_FILE): name cx cz ch tx tz th [fab]  -- Koordinaten RELATIV zur Schachtmitte: x Ost, z Nord (Spiel),
# Hoehe relativ zum Gelaende an der Schachtmitte (Spiel-y der Teile; Unreal -> Spiel: rx = UE_x + 31, rz = -UE_y,
# h = UE_z - 36.02). Die Hoehe wird ABSOLUT (ASL = Gelaende an der Schachtmitte + h) gesetzt, nicht relativ zum
# Gelaende unter der Kamera. fab = Nummer(n) des Fab-Vergleichsbildes 0-23 (mehrere mit Komma), - = keins.
param(
    [string]$Bin,
    [string]$Game,
    [string]$TunnelDir,
    [string]$OutRoot,
    [string]$UserDir = '',
    [string]$ArmsFile = (Join-Path $PSScriptRoot 'tunneloptik-arme.txt'),
    [string]$PosesFile = (Join-Path $PSScriptRoot 'tunneloptik-posen.txt'),
    [string]$Site = '6400,5600',
    # Massstab der Anlage (fab_demo.py OP_FAB_SCALE, seit 11.11. 1,2)
    [double]$Scale = 1.2,
    [double]$Settle = 1.5,        # Sekunden nach jeder Kamerabewegung (TAA / Belichtung)
    [double]$ArmSettle = 1.5,     # Sekunden nach jeder Aenderung der Einstellungen
    [string]$Mission = '',
    [string]$Mod = '',
    [string]$Python = '',
    # TUNNEL-GRADE-LUT fuer Arme mit GRADE= (leer: TunnelDir\ue-export, dann H:\OpenPoseidonAssets\fab\underground-tunnel)
    [string]$GradeLut = '',
    [double]$Amb0 = 0.02,         # Umgebungsfaktor, mit dem lights.sqs gebaut wurde (OP_FAB_LAMP_AMB)
    [string]$LampCol = 'auto',    # auto = OP_TK_LC nutzen, wenn im Paket; pack | grey erzwingen
    [int]$Kennzahlen = 1,
    [string]$StatusFile = '',
    [string]$StopFile = ''
)
$ErrorActionPreference = 'Stop'
$inv = [Globalization.CultureInfo]::InvariantCulture
function St($s) { if ($StatusFile -ne '') { "$(Get-Date -Format 'HH:mm:ss') $s" | Add-Content $StatusFile } }
function K($s) { Write-Host $s }
function N($v) { ([double]$v).ToString('0.######', $inv) }
function Nums($s) { @([regex]::Matches("$s", '-?\d+(\.\d+)?(e[-+]?\d+)?') | ForEach-Object { [double]::Parse($_.Value, $inv) }) }
function Safe($s) { ($s -replace '[^A-Za-z0-9_.-]', '_') }

New-Item -ItemType Directory -Force $OutRoot | Out-Null
$result = Join-Path $OutRoot 'ergebnis.txt'
Set-Content $result "Tunnel-Optik $(Get-Date -Format s)"
function Res($s) { Add-Content $result $s; K $s; St $s }

# ---- Eingaben pruefen ----
$exe = Join-Path $Bin 'OpenPoseidon.exe'
if (-not (Test-Path $exe)) { Res "FAIL  kein Build: $exe"; exit 1 }
if (-not $Mod) { $Mod = Join-Path $TunnelDir '@OP_TunnelFab' }
$pbo = Join-Path $Mod 'AddOns\op_tunfab.pbo'
if (-not (Test-Path $pbo)) { Res "FAIL  Mod fehlt: $pbo"; exit 1 }
if (-not $Mission) { $Mission = Join-Path $TunnelDir 'missions\tunnel-test-fab.Eden' }
if (-not (Test-Path $Mission)) { Res "FAIL  Mission fehlt: $Mission"; exit 1 }
if (-not (Test-Path $ArmsFile)) { Res "FAIL  Armdatei fehlt: $ArmsFile"; exit 1 }
if (-not (Test-Path $PosesFile)) { Res "FAIL  Posendatei fehlt: $PosesFile"; exit 1 }
$built = Join-Path $Bin 'BUILT-FROM.txt'
Res "Build: $exe"
if (Test-Path $built) { Res ("       BUILT-FROM: " + ((Get-Content $built) -join ' | ')) } else { Res '       BUILT-FROM.txt fehlt' }
if ((Get-Item $exe).LastWriteTimeUtc.ToString('yyyyMMddHH') -ne (Get-Item (Join-Path $Bin 'wgpu_renderer.dll')).LastWriteTimeUtc.ToString('yyyyMMddHH')) {
    Res 'WARN  OpenPoseidon.exe und wgpu_renderer.dll haben unterschiedliche Zeitstempel'
}
Res "Mod: $Mod"
Res "Mission: $Mission (nur gelesen)"

# triRenderTune da? Ein Skriptfehler beendet das Spiel im Testmodus, deshalb nicht im Spiel ausprobieren, sondern im exe suchen.
$haveTune = $false; $hasSrcCmd = $false; $hasGradeCmd = $false
try {
    $txt = [Text.Encoding]::GetEncoding(28591).GetString([IO.File]::ReadAllBytes($exe))
    $haveTune = $txt.IndexOf('triRenderTune', [StringComparison]::OrdinalIgnoreCase) -ge 0
    $hasSrcCmd = $txt.IndexOf('setLightSourceRadius', [StringComparison]::OrdinalIgnoreCase) -ge 0
    $hasGradeCmd = $txt.IndexOf('setTunnelGrade', [StringComparison]::OrdinalIgnoreCase) -ge 0
    $txt = $null
} catch { Res "WARN  exe nicht durchsuchbar: $_" }
if ($haveTune) { Res 'INFO  triRenderTune im Build vorhanden' } else { Res 'WARN  triRenderTune fehlt (Arme mit Renderer-Werten werden uebersprungen)' }
# OP_TK_LC (Lampenfarben) im Paket? lights.sqs liegt unkomprimiert im PBO.
$haveLC = $false
if ($LampCol -eq 'pack') { $haveLC = $true }
elseif ($LampCol -eq 'auto') {
    # Seit 12.11. ist das Paket 1,5 GB gross: ein Lesen des ganzen PBO als Text scheitert still (Zeichenkette zu
    # gross) und meldete "keine OP_TK_LC", obwohl lights.sqs sie setzt. Deshalb wird im laufenden Spiel geprueft
    # (nach dem Aufbau: count OP_TK_LC gegen count OP_TK_LAMPS).
    $haveLC = $true
}

# ---- Arme und Posen lesen ----
$arms = @()
foreach ($line in Get-Content $ArmsFile) {
    $l = ($line -replace '#.*$', '').Trim()
    if ($l -eq '') { continue }
    $tok = @($l -split '\s+')
    $a = [ordered]@{ name = (Safe $tok[0]); tune = [ordered]@{}; amb = $null; gain = $null; lights = $null; src = $null; reach = $null; red = $null; grade = $null; raw = $l }
    $rest = @(); if ($tok.Count -gt 1) { $rest = @($tok[1..($tok.Count - 1)]) }
    foreach ($t in $rest) {
        if ($t -match '^LIGHTS=(.+)$') { $a.lights = $Matches[1]; continue }
        if ($t -match '^LAMP_SRC=(.+)$') { $a.src = [double]::Parse($Matches[1], $inv); continue }
        if ($t -match '^LAMP_REACH=(.+)$') { $a.reach = [double]::Parse($Matches[1], $inv); continue }
        if ($t -match '^LAMP_RED=(.+)$') { $a.red = [double]::Parse($Matches[1], $inv); continue }
        if ($t -match '^GRADE=(-?[0-9.]+),(-?[0-9.]+),(-?[0-9.]+),(-?[0-9.]+)$') {
            $a.grade = @(1..4 | ForEach-Object { [double]::Parse($Matches[$_], $inv) }); continue
        }
        if ($t -notmatch '^([A-Za-z0-9_]+)=(-?[0-9.]+(e[-+]?[0-9]+)?)$') { if ($t) { Res "WARN  Arm $($a.name): '$t' ist kein name=zahl, uebersprungen" }; continue }
        $v = [double]::Parse($Matches[2], $inv)
        switch ($Matches[1].ToUpper()) { 'LAMP_AMB' { $a.amb = $v } 'LAMP_GAIN' { $a.gain = $v } default { $a.tune[$Matches[1]] = $v } }
    }
    $arms += $a
}
$poses = @()
foreach ($line in Get-Content $PosesFile) {
    $l = ($line -replace '#.*$', '').Trim()
    if ($l -eq '') { continue }
    if ($l.Contains(';')) {
        # Format der Tunnel-Sitzung (vergleich-posen.txt, 12.11.): "Fab-Bild;Auge x;y;z;Ziel x;y;z;Sichtfeld"
        # in Spielkoordinaten der Anlage im Massstab SCALE (Ursprung = Unreal-Ursprung, Schachtmitte bei x -31*S,
        # y = Hoehe wie camSetPos), Sichtfeld horizontal in Grad.
        $f = @($l.Split(';') | ForEach-Object { $_.Trim() })
        if ($f.Count -lt 8) { Res "WARN  Pose uebersprungen (zu kurz): $l"; continue }
        $v = @($f[1..7] | ForEach-Object { [double]::Parse($_, $inv) })
        $sx = 31.0 * $Scale
        $poses += [pscustomobject]@{ name = (Safe ('vgl-' + $f[0])); c = @(($v[0] + $sx), $v[2], $v[1]); t = @(($v[3] + $sx), $v[5], $v[4]);
            fov = [Math]::Tan($v[6] * [Math]::PI / 360); fab = ($f[0] -replace '^(\d+).*$', '$1') }
        continue
    }
    $tok = @($l -split '\s+')
    if ($tok.Count -lt 7) { Res "WARN  Pose uebersprungen (zu kurz): $l"; continue }
    # alte Posen sind im Massstab 1 notiert, die Anlage steht seit 11.11. im Massstab SCALE (fab_demo.py OP_FAB_SCALE)
    $n = @($tok[1..6] | ForEach-Object { $Scale * [double]::Parse($_, $inv) })
    $poses += [pscustomobject]@{ name = (Safe $tok[0]); c = $n[0..2]; t = $n[3..5]; fov = 0.7; fab = $(if ($tok.Count -ge 8 -and $tok[7] -ne '-') { $tok[7] } else { '' }) }
}
Res "$($arms.Count) Arme, $($poses.Count) Posen -> $($arms.Count * $poses.Count) Bilder"
if ($arms.Count -eq 0 -or $poses.Count -eq 0) { Res 'FAIL  keine Arme oder keine Posen'; exit 1 }
Copy-Item $ArmsFile (Join-Path $OutRoot 'arme.txt') -Force
Copy-Item $PosesFile (Join-Path $OutRoot 'posen.txt') -Force

# ---- Spiel starten ----
if ($UserDir) { New-Item -ItemType Directory -Force $UserDir | Out-Null; $env:POSEIDON_USER_DIR = $UserDir }
$env:POSEIDON_NO_LLM = '1'
$listener = [Net.Sockets.TcpListener]::new([Net.IPAddress]::Loopback, 0)
$listener.Start(); $port = $listener.LocalEndpoint.Port; $listener.Stop()
$log = Join-Path $OutRoot 'engine.log'
$gameArgs = @('-C', ('"' + $Game + '"'), '--render=wgpu', '--window', '--width', '1280', '--height', '720', '--nosplash',
    '--harness', "$port", '--mods-dir', ('"' + (Split-Path $Mod -Parent) + '"'), '--mod', (Split-Path $Mod -Leaf),
    '--test-mission', ('"' + $Mission + '"'), '--log-file', ('"' + $log + '"'))
Res "Start: Port $port, Fenster 1280x720"
$p = Start-Process -FilePath $exe -ArgumentList $gameArgs -WorkingDirectory $Bin -PassThru `
    -RedirectStandardOutput (Join-Path $OutRoot 'stdout.txt') -RedirectStandardError (Join-Path $OutRoot 'stderr.txt')
$null = $p.Handle
$client = $null
function Send($command) {
    $script:writer.WriteLine(($command | ConvertTo-Json -Compress))
    do { $line = $script:reader.ReadLine(); if ($null -eq $line) { throw 'Harness geschlossen' }; $r = $line | ConvertFrom-Json } while ($null -eq $r.ok)
    if (-not $r.ok) { throw $line }
    return $r
}
function Eval($code) { return "$((Send @{ cmd = 'eval'; code = $code }).result)".Trim('"') }
function Shot($file) {
    try { $null = Send @{ cmd = 'screenshot'; path = $file } } catch { Res "WARN  Bild fehlgeschlagen: $file ($_)"; return $false }
    $t = Get-Date
    while (-not (Test-Path $file) -and ((Get-Date) - $t).TotalSeconds -lt 5) { Start-Sleep -Milliseconds 200 }
    return (Test-Path $file)
}
$images = @()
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

    # ---- Tunnel einmal aufbauen (wie fabdemo.ps1; Standort fest) ----
    # (eigener Name: $site waere in PowerShell derselbe [string]-Parameter $Site)
    $siteXY = Nums $Site
    if ($siteXY.Count -lt 2) { throw "SITE unlesbar: $Site" }
    $null = Eval 'OPT_PR = "HeliHEmpty" createVehicle [100, 100, 0]; OPT_TG = "HeliHEmpty" createVehicle [100, 100, 0]; true'
    function TH($x, $y) { [double]::Parse((Eval "OPT_PR setPos [$(N $x), $(N $y), 0]; format [""%1"", (getPosASL OPT_PR) select 2]"), $inv) }
    $h = TH $siteXY[0] $siteXY[1]
    Res "INFO  Schachtmitte $(N $siteXY[0]), $(N $siteXY[1]); Gelaende $(N $h) m ASL"
    $t0 = Get-Date
    $null = Eval "OP_FAB_TEILE = []; [$(N $siteXY[0]), $(N $siteXY[1]), $(N $h)] exec ""\op_tunfab\aufbau.sqs""; true"
    $expect = 273; $n = 0; $last = -1
    while (((Get-Date) - $t0).TotalSeconds -lt 600) {
        Start-Sleep -Seconds 5
        try { $n = [int](Eval 'format ["%1", count OP_FAB_TEILE]') } catch { continue }
        try { $e = [int](Eval 'format ["%1", OP_FAB_N]'); if ($e -gt 0) { $expect = $e } } catch { }
        if ($n -ge $expect -or ($n -gt 0 -and $n -eq $last)) { break }
        $last = $n
    }
    Start-Sleep -Seconds 5
    $nl = [int](Eval 'format ["%1", count OP_TK_LAMPS]')
    Res "$(if ($n -eq $expect) { 'PASS' } else { 'FAIL' })  Tunnel aufgebaut: $n von $expect Teilen, $nl Lichter ($([int]((Get-Date) - $t0).TotalSeconds) s)"
    if ($nl -lt 1) { throw 'keine Lichter' }
    $nRed = 0
    if ($haveLC) {
        $nc = -1
        try { $nc = [int](Eval 'format ["%1", count OP_TK_LC]') } catch { }
        if ($nc -ne $nl) { Res "INFO  OP_TK_LC hat $nc Eintraege, Lampen $nl -> Grau, LAMP_RED wirkungslos"; $haveLC = $false }
        else {
            # Rote Signallampen wie im Paket (lights.sqs, OP_FAB_LICHT_ROT): Farbe g == 0 und b == 0
            try { $nRed = [int](Eval 'OPT_NR = 0; {if (((_x select 1) == 0) && ((_x select 2) == 0)) then {OPT_NR = OPT_NR + 1}} forEach OP_TK_LC; format ["%1", OPT_NR]') } catch { }
            Res "INFO  Lampenfarben OP_TK_LC im Spiel: $nc Lampen, davon $nRed rot"
        }
    }

    # Spieler in die Halle stellen (wie fabdemo.ps1): Gelaendeloecher und Tunnel um ihn herum sind dann sicher aktiv
    $null = Eval "player setPosASL [$(N ($siteXY[0] - 1 * $Scale)), $(N ($siteXY[1] + 5 * $Scale)), $(N ($h - 38.52 * $Scale + 0.05))]; true"
    Start-Sleep -Seconds 3
    # ---- Kamera: Hoehe absolut. Eichen, ob camSetPos die Hoehe ueber dem Gelaende (ATL) oder ASL meint ----
    $null = Eval "showCinemaBorder false; OPT_CAM = ""camera"" camCreate [$(N $siteXY[0]), $(N $siteXY[1]), 5]; OPT_CAM cameraEffect [""internal"", ""back""]; true"
    $null = Eval "OPT_CAM camSetPos [$(N $siteXY[0]), $(N $siteXY[1]), 0]; OPT_CAM camCommit 0; true"
    Start-Sleep -Seconds 1
    $zc = (Nums (Eval 'format ["%1", (getPosASL OPT_CAM) select 2]'))[0]
    $camAtl = $true
    if ([Math]::Abs($zc - $h) -lt 0.75) { Res "INFO  camSetPos-Hoehe ist ueber Gelaende (ATL): bei 0 steht die Kamera auf $(N $zc) m ASL" }
    elseif ([Math]::Abs($zc) -lt 0.75) { $camAtl = $false; Res 'INFO  camSetPos-Hoehe ist ASL' }
    else { Res "WARN  camSetPos-Eichung unklar (0 -> $(N $zc) m ASL, Gelaende $(N $h)); nehme ATL" }
    function CamTo($pose) {
        $cx = $siteXY[0] + $pose.c[0]; $cy = $siteXY[1] + $pose.c[1]; $zA = $h + $pose.c[2]
        $tx = $siteXY[0] + $pose.t[0]; $ty = $siteXY[1] + $pose.t[1]; $tzA = $h + $pose.t[2]
        # Wie fabdemo.ps1 (dort am 09.11. bewaehrt): Posenhoehen direkt als camSetPos-Hoehe. Die Umrechnung ueber
        # das Gelaende unter der Kamera setzte die Kamera am 11.11. ueber das Gelaende bzw. in den Fels.
        $zc = $pose.c[2]; $zt = $pose.t[2]
        # Ziel als Position (gleiche Hoehenvereinbarung wie camSetPos, wie fabdemo.ps1). Ein Hilfsobjekt als Ziel
        # landete am 11.11. auf dem Gelaende ueber dem Tunnel (leere Objekte werden auf den Boden gesetzt).
        $null = Eval "OPT_CAM camSetFov $(N $pose.fov); OPT_CAM camSetPos [$(N $cx), $(N $cy), $(N $zc)]; OPT_CAM camSetTarget [$(N $tx), $(N $ty), $(N $zt)]; OPT_CAM camCommit 0; true"
        return $zA
    }

    # ---- Lampen / Renderer ----
    $curAmb = $Amb0; $curGain = 1.0; $curRed = 1.0
    function SetLamps([double]$amb, [double]$gain, [double]$red) {
        if ($haveLC) {
            $a = N $amb
            $null = Eval "OPT_I = 0; {_x setLightAmbient [((OP_TK_LC select OPT_I) select 0) * $a, ((OP_TK_LC select OPT_I) select 1) * $a, ((OP_TK_LC select OPT_I) select 2) * $a]; OPT_I = OPT_I + 1} forEach OP_TK_LAMPS; true"
        } else {
            $a = N $amb
            $null = Eval "{_x setLightAmbient [$a, $a, $a]} forEach OP_TK_LAMPS; true"
        }
        $g = N $gain
        if ($haveLC) {
            # LAMP_RED: eigener Faktor fuer die roten Signallampen (sonst faerben sie mit LAMP_GAIN die Szene rot)
            $r = N ($gain * $red)
            $null = Eval "OPT_I = 0; {OPT_C = OP_TK_LC select OPT_I; OPT_F = $g; if (((OPT_C select 1) == 0) && ((OPT_C select 2) == 0)) then {OPT_F = $r}; _x setLightBrightness ((OP_TK_LB select OPT_I) * OPT_F); OPT_I = OPT_I + 1} forEach OP_TK_LAMPS; true"
        } else {
            $null = Eval "OPT_I = 0; {_x setLightBrightness ((OP_TK_LB select OPT_I) * $g); OPT_I = OPT_I + 1} forEach OP_TK_LAMPS; true"
        }
    }
    $applied = @{}
    $curLights = ''; $curSrc = 0.0; $curReach = 0.0; $curGrade = ''
    if ($GradeLut -eq '') {
        foreach ($c in @((Join-Path $TunnelDir 'ue-export\textures\T_LUT_Grading.tga'),
                         'H:\OpenPoseidonAssets\fab\underground-tunnel\ue-export\textures\T_LUT_Grading.tga')) {
            if ($c -and (Test-Path -LiteralPath $c)) { $GradeLut = $c; break }
        }
    }
    if (@($arms | Where-Object { $null -ne $_.grade }).Count -gt 0) {
        if (-not $hasGradeCmd) { Res 'WARN  setTunnelGrade fehlt im Build, GRADE-Arme werden uebersprungen' }
        elseif ($GradeLut -eq '') { Res 'WARN  T_LUT_Grading.tga nicht gefunden: GRADE ohne LUT (nur Bias, Saettigung, Vignette)' }
        else { Res "INFO  LUT fuer GRADE: $GradeLut" }
    }

    $nShots = 0; $skipped = @()
    foreach ($arm in $arms) {
        if ($StopFile -ne '' -and (Test-Path $StopFile)) { Res 'STOP: abgebrochen'; break }
        if ($arm.tune.Count -gt 0 -and -not $haveTune) { Res "INFO  Arm $($arm.name) uebersprungen: triRenderTune fehlt"; $skipped += $arm.name; continue }
        if ($null -ne $arm.grade -and -not $hasGradeCmd) { Res "INFO  Arm $($arm.name) uebersprungen: setTunnelGrade fehlt"; $skipped += $arm.name; continue }
        # zurueck, was der vorige Arm gesetzt hat und dieser nicht nennt
        foreach ($nm in @($applied.Keys)) {
            if (-not $arm.tune.Contains($nm)) { $null = Eval "triRenderTune [""$nm""]; true"; $applied.Remove($nm) }
        }
        foreach ($nm in $arm.tune.Keys) {
            $null = Eval "triRenderTune [""$nm"", $(N $arm.tune[$nm])]; true"
            $applied[$nm] = $arm.tune[$nm]
        }
        # LIGHTS=<datei.sqf>: die Lampen im laufenden Tunnel neu setzen (fab_lights.py ... x.sqf). Bleibt fuer alle
        # folgenden Arme, bis ein anderer Arm eine andere Datei nennt (deshalb solche Arme ans Ende der Armdatei).
        if ($arm.lights -and $arm.lights -ne $curLights) {
            $lf = if ([IO.Path]::IsPathRooted($arm.lights)) { $arm.lights } else { Join-Path $PSScriptRoot $arm.lights }
            if (Test-Path $lf) {
                $cnt = Eval ((Get-Content $lf -Raw).Trim())
                Res "INFO  Lampen neu aus $($arm.lights): $cnt Lampen"
                $curLights = $arm.lights; $curAmb = $Amb0; $curGain = 1.0; $curRed = 1.0
            } else { Res "WARN  Lampendatei fehlt: $lf" }
        }
        $amb = if ($null -ne $arm.amb) { $arm.amb } else { $Amb0 }
        $gain = if ($null -ne $arm.gain) { $arm.gain } else { 1.0 }
        $red = if ($null -ne $arm.red) { $arm.red } else { 1.0 }
        if ($amb -ne $curAmb -or $gain -ne $curGain -or $red -ne $curRed) { SetLamps $amb $gain $red; $curAmb = $amb; $curGain = $gain; $curRed = $red }
        # LAMP_SRC=<m>: Quellradius aller Lampen (setLightSourceRadius, LAMP-CORE); 0 = wie bisher. Fehlt der Befehl im
        # Build, waere das ein Skriptfehler -> nur senden, wenn die exe ihn kennt.
        $src = if ($null -ne $arm.src) { $arm.src } else { 0.0 }
        if ($src -ne $curSrc) {
            if ($hasSrcCmd) { $null = Eval "{_x setLightSourceRadius $(N $src)} forEach OP_TK_LAMPS; true"; $curSrc = $src }
            else { Res "WARN  setLightSourceRadius fehlt im Build, LAMP_SRC ignoriert" }
        }
        # LAMP_REACH=<m>: eigene Reichweite aller Lampen mit Unreal-Abfall (setLightAttenuation [0,0,0,1,0,r]);
        # 0 = zurueck auf die Engine-Reichweite (10-facher Kern). Haelt den Lichtkegel klein, wenn LAMP_GAIN steigt.
        $reach = if ($null -ne $arm.reach) { $arm.reach } else { 0.0 }
        if ($reach -ne $curReach) {
            if ($reach -gt 0) { $null = Eval "{_x setLightAttenuation [0,0,0,1,0,$(N $reach)]} forEach OP_TK_LAMPS; true" }
            else { $null = Eval "{_x setLightAttenuation [0,0,0,1,0,0]} forEach OP_TK_LAMPS; true" }
            $curReach = $reach
        }
        # GRADE=<lut>,<bias>,<satR>,<vignette>: Farbkorrektur der Vorlage (TUNNEL-GRADE, setTunnelGrade)
        $gk = if ($null -ne $arm.grade) { ($arm.grade | ForEach-Object { N $_ }) -join ',' } else { '' }
        if ($gk -ne $curGrade) {
            if ($gk -ne '') {
                $g = $arm.grade
                $lutArg = if ($GradeLut -ne '') { '"' + $GradeLut + '"' } else { '""' }
                $null = Eval "setTunnelGrade [$lutArg, $(N $g[0]), $(N $g[1]), [$(N $g[2]), 1, 1, 1], $(N $g[3])]; true"
            } elseif ($hasGradeCmd) { $null = Eval 'setTunnelGrade []; true' }
            $curGrade = $gk
        }
        Res "ARM   $($arm.name): $($arm.raw)"
        Start-Sleep -Milliseconds ([int]($ArmSettle * 1000))
        $dir = Join-Path $OutRoot $arm.name
        New-Item -ItemType Directory -Force $dir | Out-Null
        foreach ($pose in $poses) {
            $zA = CamTo $pose
            Start-Sleep -Milliseconds ([int]($Settle * 1000))
            $file = Join-Path $dir ($pose.name + '.png')
            if (Shot $file) {
                $nShots++
                $images += [pscustomobject]@{ arm = $arm.name; pose = $pose.name; file = $file; fab = $pose.fab }
            }
        }
        # Lebenszeichen: lebt das Spiel noch?
        if ($p.HasExited) { throw 'Spiel beendet' }
    }
    # alles zurueck (Spiel wird gleich geschlossen, aber falls es offen bleibt)
    foreach ($nm in @($applied.Keys)) { try { $null = Eval "triRenderTune [""$nm""]; true" } catch { } }
    if ($curGrade -ne '') { try { $null = Eval 'setTunnelGrade []; true' } catch { } }
    $null = Eval 'OPT_CAM cameraEffect ["terminate", "back"]; camDestroy OPT_CAM; true'
    Res "PASS  $nShots Bilder"
} catch {
    Res "FAIL  Abbruch: $_"
} finally {
    if ($client) { $client.Dispose() }
    if (-not $p.HasExited) { Stop-Process -Id $p.Id -ErrorAction SilentlyContinue; $p.WaitForExit() }
}
if (Test-Path $log) {
    $errs = @(Select-String -Path $log -Pattern 'triRenderTune|Validation Error|panicked at|\[ERRR\]|\[ERROR\]' | Select-Object -First 15)
    Res "INFO  Logzeilen (triRenderTune/Fehler, erste 15):"
    foreach ($l in $errs) { Res ("LOG   " + $l.Line.Trim()) }
}

# ---- Kennzahlen ----
if ($Kennzahlen -ne 0 -and $images.Count -gt 0) {
    $py = $null
    foreach ($c in @($Python, 'python', 'py')) {
        if ($c -and (Get-Command $c -ErrorAction SilentlyContinue)) { $py = $c; break }
    }
    $bk = Join-Path $PSScriptRoot 'bildkennzahlen.py'
    if (-not $py) { Res 'INFO  kein python/py: bildkennzahlen.py bitte spaeter von Hand ausfuehren' }
    elseif (-not (Test-Path $bk)) { Res "WARN  $bk fehlt" }
    else {
        $csv = Join-Path $OutRoot 'kennzahlen.csv'
        $first = $true
        foreach ($im in $images) {
            $argv = @(); if ($py -eq 'py') { $argv += '-3' }
            $argv += $bk
            if ($im.fab) { $argv += @('--ziel', $im.fab) }
            $argv += $im.file
            $o = @(& $py @argv 2>&1 | ForEach-Object { "$_" })
            if ($o.Count -lt 2) { Res "WARN  Kennzahlen fuer $($im.file): $($o -join ' ')"; continue }
            if ($first) { Set-Content $csv ('arm;pose;' + $o[0]); $first = $false }
            Add-Content $csv ("$($im.arm);$($im.pose);" + $o[1])
        }
        if (Test-Path $csv) {
            Res "INFO  kennzahlen.csv: $csv"
            # Ueberblick je Arm: mittlerer Abstand (Spalte abstand) ueber alle Posen
            $rows = Import-Csv $csv -Delimiter ';'
            foreach ($g in ($rows | Group-Object arm)) {
                $d = @($g.Group | ForEach-Object { [double]::Parse($_.abstand, $inv) })
                Res ("KENN  {0,-24} mittlerer Abstand {1:N2} ueber {2} Bilder" -f $g.Name, (($d | Measure-Object -Average).Average), $d.Count)
            }
        }
    }
}
Res "ENDE  Tunnel-Optik: $($images.Count) Bilder"
if ($images.Count -gt 0) { exit 0 } else { exit 1 }
