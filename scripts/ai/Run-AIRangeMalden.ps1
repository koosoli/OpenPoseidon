<#
.SYNOPSIS
    AI-RANGE repro of the owner's Malden report (2026-11-19, __cur_sp.abel near Houdan): a BMP on the hill at
    [7124.9, 6032.6] killed a WEST tank at [8184.1, 5140.4] (1386 m) with its first 73 mm shot.

.DESCRIPTION
    One launch per arm (off = AI_SIGHT_ENV/AI_FOLIAGE_VIS 0, on = 1; 'both' runs both in one game-lock hold) on
    Malden with tests/perf/missions/ai_range.abel. Cases: the owner's tank at 1386 m, the same tank at 800 m and at
    400 m on the same bearing. Each: a fresh crewed BMP and a fresh crewed M1 (held fire, cannot move), PhaseSeconds
    of fight, then BMP shots, first-shot time, hits (tank damage) and the ai_sight_probe of the line (2001 view
    geometry, what blocks it, the crown term). One AI-eye frame from the BMP's eye and one AI-EYE fan overview per
    case. Writes cases.jsonl / scene.txt / PNGs into -Out\<arm>.
#>
param(
    [ValidateSet('off', 'on', 'both', 'reveal')][string]$Arm = 'both',
    [string]$Out = 'D:\OpenPoseidonAssets\captures\ai-range-malden',
    [string]$GameDir = 'D:\SteamLibrary\steamapps\common\ARMA Cold War Assault',
    [string]$Bin = '',
    [string]$GroveCache = 'D:\OPBuild\feat-ai-foliage-vis\gcache',
    [int]$PhaseSeconds = 60,
    [switch]$Reveal,  # one launch: both arms by runtime switch, tank on clear ground REVEALED to the BMP at 800 / 1386 m
    # AI-DESIGN-RANGE: the mission asks for the 2001 AI view distance (description.ext aiDesignViewDistance = 900),
    # as every stock mission gets it -- the harness mission is not stock. Writes into -Out\<arm>-design.
    [switch]$AIDesign
)
$ErrorActionPreference = 'Stop'
$root = Split-Path (Split-Path $PSScriptRoot -Parent) -Parent
if (!$env:LOCK_OWNER) {
    $shellExe = (Join-Path $PSHOME 'powershell.exe').Replace('\', '/')
    $argv = @((Join-Path $root 'scripts/with-game-lock.sh'), $shellExe, '-NoProfile', '-File', $PSCommandPath, '-Arm', $Arm, '-Out', $Out,
        '-GameDir', $GameDir, '-GroveCache', $GroveCache, '-PhaseSeconds', "$PhaseSeconds")
    if ($Bin) { $argv += @('-Bin', $Bin) }
    if ($Reveal) { $argv += '-Reveal' }
    if ($AIDesign) { $argv += '-AIDesign' }
    $env:LOCK_OWNER = "ai-foliage AI-RANGE Malden ($Arm)"; $env:LOCK_KIND = 'shared'
    try { & 'C:\Program Files\Git\bin\bash.exe' @argv; if ($LASTEXITCODE) { throw "exited $LASTEXITCODE" } }
    finally { Remove-Item Env:LOCK_OWNER; Remove-Item Env:LOCK_KIND -ErrorAction SilentlyContinue }
    return
}
if ($Reveal) { $Arm = 'reveal' }
if ($Arm -eq 'both') {
    foreach ($a in 'off', 'on') {
        $rest = @{ Arm = $a; Out = $Out; GameDir = $GameDir; GroveCache = $GroveCache; PhaseSeconds = $PhaseSeconds }
        if ($Bin) { $rest.Bin = $Bin }
        if ($AIDesign) { $rest.AIDesign = $true }
        & $PSCommandPath @rest
    }
    return
}
$dir = Join-Path $Out $(if ($AIDesign) { "$Arm-design" } else { $Arm })
if (Test-Path $dir) { Remove-Item -Recurse -Force $dir }
New-Item -ItemType Directory -Force $dir | Out-Null
if (!$Bin) { $Bin = Join-Path $root 'dist/x64-win-rwdi' }
$exe = Join-Path $Bin 'OpenPoseidon.exe'
$env:POSEIDON_USER_DIR = Join-Path $dir 'user'
New-Item -ItemType Directory -Force $env:POSEIDON_USER_DIR | Out-Null
[IO.File]::WriteAllLines((Join-Path $env:POSEIDON_USER_DIR 'graphics.cfg'), @('qualityPreset=3;', 'dlssMode=0;', 'vsync=0;', 'fpsCap=60;'))
$flag = $(if ($Arm -eq 'off') { '0' } else { '1' })
$envs = @{ AI_FOLIAGE_VIS = $flag; AI_SIGHT_ENV = $flag; OP_GROVE_CACHE = $GroveCache; OP_GROVE_GENERATE = '0';
    POSEIDON_NO_LLM = '1'; POSEIDON_LOCKSTEP_HZ = '60'; POSEIDON_RNG_SEED = '1234' }
foreach ($k in $envs.Keys) { Set-Item "Env:$k" $envs[$k] }
$mission = Join-Path $root 'tests/perf/missions/ai_range.abel'
if ($AIDesign) {
    $copy = Join-Path $dir 'mission\ai_range.abel'
    New-Item -ItemType Directory -Force $copy | Out-Null
    Copy-Item (Join-Path $mission '*') $copy -Recurse
    [IO.File]::WriteAllLines((Join-Path $copy 'description.ext'), @('aiDesignViewDistance = 900;'))
    $mission = $copy
}
$listener = [Net.Sockets.TcpListener]::new([Net.IPAddress]::Loopback, 0); $listener.Start(); $port = $listener.LocalEndpoint.Port; $listener.Stop()
$log = Join-Path $dir 'engine.log'
$gameArgs = @('-C', ('"' + $GameDir + '"'), '--render=wgpu', '--window', '--dev', '--width', '1280', '--height', '720', '--harness', "$port",
    '--test-mission', ('"' + $mission + '"'), '--log-file', ('"' + $log + '"'), '--log-level', 'info')
$p = Start-Process -FilePath $exe -ArgumentList $gameArgs -WorkingDirectory $Bin -PassThru -RedirectStandardOutput (Join-Path $dir 'stdout.txt') -RedirectStandardError (Join-Path $dir 'stderr.txt')
$null = $p.Handle
function Note($t) { Write-Output $t; Add-Content -LiteralPath (Join-Path $dir 'scene.txt') -Value $t }
function F($v) { return ([double]$v).ToString('0.###', [Globalization.CultureInfo]::InvariantCulture) }
try {
    $client = [Net.Sockets.TcpClient]::new(); $deadline = [DateTime]::UtcNow.AddSeconds(180)
    while (!$client.Connected) { try { $client.Connect('127.0.0.1', $port) } catch { if ($p.HasExited -or [DateTime]::UtcNow -gt $deadline) { throw }; Start-Sleep -Milliseconds 500 } }
    $stream = $client.GetStream(); $stream.ReadTimeout = 60000
    $reader = [IO.StreamReader]::new($stream); $writer = [IO.StreamWriter]::new($stream, [Text.UTF8Encoding]::new($false)); $writer.AutoFlush = $true
    function Send($c) { $writer.WriteLine(($c | ConvertTo-Json -Compress -Depth 6)); do { $l = $reader.ReadLine(); if ($null -eq $l) { throw 'closed' }; $r = $l | ConvertFrom-Json } while ($null -eq $r.ok); if (!$r.ok) { throw "harness: $l" }; return $r }
    function Sqf($c) { $null = Send @{cmd = 'exec'; code = $c } }
    function Eval($c) { return (Send @{cmd = 'eval'; code = $c }).result }
    function Num($c) { return [double]::Parse((Eval $c), [Globalization.CultureInfo]::InvariantCulture) }
    $deadline = [DateTime]::UtcNow.AddSeconds(240)
    while ($true) { try { if ((Eval 'alive sightPlayer') -eq 'true') { break } } catch { }; if ($p.HasExited -or [DateTime]::UtcNow -gt $deadline) { throw 'mission did not start' }; Start-Sleep 2 }
    Start-Sleep 8
    Note "arm=$Arm exe=$exe ($((Get-Item $exe).LastWriteTime))"
    $wv = Send @{cmd = 'weather_visibility' }
    Note "view distance: rendered $(F $wv.selectedRange) m, AI $(F $wv.aiViewDistance) m (design $($wv.aiDesignEnabled), stock $($wv.aiDesignStock)), tactical $(F $wv.tacticalVisibility) m, fog $(F $wv.fog)"
    $bx = 7124.9; $bz = 6032.6; $tx0 = 8184.1; $tz0 = 5140.4
    if ($Reveal) {
        Sqf 'sightPlayer setPos [6600,6600,0]; rngGE = createGroup east; rngGW = createGroup west; rngFired = 0; rngT0 = time'
        function Spawn2($bx, $bz, $tx, $tz) {
            Sqf 'if (!isNil "rngBmp") then {{deleteVehicle _x} forEach [rngC, rngG, rngD, rngW1, rngW2, rngBmp, rngTank]}'
            Start-Sleep 1
            Sqf ("rngBmp = ""BMP"" createVehicle [$bx,$bz,0]; rngBmp setPos [$bx,$bz,0]; " +
                "rngC = rngGE createUnit [""SoldierECrew"", [$bx,$bz,0], [], 0, ""NONE""]; rngC moveInCommander rngBmp; " +
                "rngG = rngGE createUnit [""SoldierECrew"", [$bx,$bz,0], [], 0, ""NONE""]; rngG moveInGunner rngBmp; " +
                "rngD = rngGE createUnit [""SoldierECrew"", [$bx,$bz,0], [], 0, ""NONE""]; rngD moveInDriver rngBmp; rngD disableAI ""MOVE""; " +
                "rngGE setCombatMode ""RED""; rngGE setBehaviour ""COMBAT""; " +
                "rngBmp addEventHandler [""fired"", ""rngFired = rngFired + 1""]")
            Sqf ("rngTank = ""M1Abrams"" createVehicle [$tx,$tz,0]; rngTank setPos [$tx,$tz,0]; " +
                "rngW1 = rngGW createUnit [""SoldierWCrew"", [$tx,$tz,0], [], 0, ""NONE""]; rngW1 moveInCommander rngTank; " +
                "rngW2 = rngGW createUnit [""SoldierWCrew"", [$tx,$tz,0], [], 0, ""NONE""]; rngW2 moveInDriver rngTank; rngW2 disableAI ""MOVE""; " +
                "rngGW setCombatMode ""BLUE""; rngTank setCaptive true; rngBmp setCaptive true")
            Start-Sleep 3
        }
        # clear ground: a bearing from the BMP's hill where the tank sits on land and both 800 m and 1386 m lines are
        # clear of terrain, View Geometry and crowns
        $best = $null
        Spawn2 $bx $bz ($bx + 800) $bz
        foreach ($deg in 0..35) {
            $a = $deg * 10 * [Math]::PI / 180; $ux = [Math]::Sin($a); $uz = [Math]::Cos($a)
            $ok = $true; $vals = @()
            foreach ($r in 800, 1386) {
                Sqf "rngTank setPos [$(F ($bx + $ux * $r)),$(F ($bz + $uz * $r)),0]"; Start-Sleep -Milliseconds 400
                $pr = Send @{cmd = 'ai_sight_probe'; obs = 'rngBmp'; tgt = 'rngTank' }
                $g = [double]$pr.tgtFeet[1]
                $vals += "r$r view $(F $pr.landView) crowns $(F $pr.trees) asl $(F $g)"
                if ([double]$pr.landView -lt 0.9 -or [double]$pr.trees -lt 0.9 -or $g -lt 2) { $ok = $false; break }
            }
            if ($ok) { $best = @($ux, $uz, $deg * 10); Note "clear bearing $($deg * 10) deg: $($vals -join '; ')"; break }
        }
        if (!$best) { throw 'no clear bearing from the BMP hill' }
        $mags = Send @{cmd = 'ai_eye'; obs = 'rngBmp'; fan = $false }
        Note ("BMP magazines: " + ($mags.magazines | ConvertTo-Json -Compress -Depth 4))
        foreach ($arm in 'off', 'on') {
            $sw = $arm -eq 'on'
            $null = Send @{cmd = 'ai_eye'; fan = $false; sightEnv = $sw; sightFoliage = $sw }
            foreach ($r in 800, 1386) {
                $tx = $bx + $best[0] * $r; $tz = $bz + $best[1] * $r
                Spawn2 $bx $bz $tx $tz
                Sqf 'rngFired = 0; rngT0 = time; rngTank setCaptive false; rngBmp setCaptive false; rngG reveal rngTank; rngC reveal rngTank'
                $t0 = Num 'time'; $kill = -1; $firstHit = -1
                while (((Num 'time') - $t0) -lt 30) {
                    Start-Sleep -Milliseconds 500
                    $t = (Num 'time') - $t0
                    if ($firstHit -lt 0 -and (Num 'damage rngTank') -gt 0.01) { $firstHit = $t }
                    if ((Eval 'alive rngTank') -ne 'true') { $kill = $t; break }
                }
                $rec = [ordered]@{ arm = $arm; dist = $r; fired = (Num 'rngFired'); tankDamage = (F (Num 'damage rngTank')); firstHit = (F $firstHit); killTime = (F $kill); knows = (F (Num 'rngGE knowsAbout rngTank')) }
                ($rec | ConvertTo-Json -Compress) | Add-Content (Join-Path $dir 'cases.jsonl')
                Note ("$arm $r m: BMP fired $($rec.fired), tank damage $($rec.tankDamage), first hit $($rec.firstHit) s, killed at $($rec.killTime) s, knows $($rec.knows)")
            }
        }
        Note 'done'
        return
    }
    $dx = $tx0 - $bx; $dz = $tz0 - $bz; $full = [Math]::Sqrt($dx * $dx + $dz * $dz)
    Sqf 'sightPlayer setPos [6600,6600,0]; rngGE = createGroup east; rngGW = createGroup west; rngFired = 0; rngFirst = -1; rngT0 = time'
    foreach ($cs in @(@{n = 'tank_1386'; r = $full }, @{n = 'tank_800'; r = 800 }, @{n = 'tank_400'; r = 400 })) {
        $tx = $bx + $dx / $full * $cs.r; $tz = $bz + $dz / $full * $cs.r
        Sqf 'if (!isNil "rngBmp") then {{deleteVehicle _x} forEach [rngC, rngG, rngD, rngW1, rngW2, rngBmp, rngTank]}'
        Start-Sleep 1
        Sqf ("rngBmp = ""BMP"" createVehicle [$bx,$bz,0]; rngBmp setPos [$bx,$bz,0]; rngBmp setDir $(F ([Math]::Atan2($dx, $dz) * 180 / [Math]::PI)); " +
            "rngC = rngGE createUnit [""SoldierECrew"", [$bx,$bz,0], [], 0, ""NONE""]; rngC moveInCommander rngBmp; " +
            "rngG = rngGE createUnit [""SoldierECrew"", [$bx,$bz,0], [], 0, ""NONE""]; rngG moveInGunner rngBmp; " +
            "rngD = rngGE createUnit [""SoldierECrew"", [$bx,$bz,0], [], 0, ""NONE""]; rngD moveInDriver rngBmp; rngD disableAI ""MOVE""; " +
            "rngGE setCombatMode ""RED""; rngGE setBehaviour ""COMBAT""; " +
            "rngBmp addEventHandler [""fired"", ""rngFired = rngFired + 1; if (rngFirst < 0) then {rngFirst = time - rngT0}""]")
        Sqf ("rngTank = ""M1Abrams"" createVehicle [$tx,$tz,0]; rngTank setPos [$tx,$tz,0]; " +
            "rngW1 = rngGW createUnit [""SoldierWCrew"", [$tx,$tz,0], [], 0, ""NONE""]; rngW1 moveInCommander rngTank; " +
            "rngW2 = rngGW createUnit [""SoldierWCrew"", [$tx,$tz,0], [], 0, ""NONE""]; rngW2 moveInDriver rngTank; rngW2 disableAI ""MOVE""; " +
            "rngGW setCombatMode ""BLUE""; rngTank setCaptive true; rngBmp setCaptive true")
        Start-Sleep 4
        $pr = Send @{cmd = 'ai_sight_probe'; obs = 'rngBmp'; tgt = 'rngTank' }
        # AI-eye frame from the BMP's eye, then the AI-EYE fan from above and behind it
        $eye = $pr.eye; $th = $pr.tgtHead
        Sqf ("rngCam = ""camera"" camCreate [$bx,$bz,3]; rngCam cameraEffect [""internal"",""back""]; rngCam camSetPos [$(F $eye[0]),$(F $eye[2]),$(F ([double]$eye[1] - [double]$eye[3]))]; " +
            "rngCam camSetTarget [$(F $th[0]),$(F $th[2]),1.5]; rngCam camSetFov 0.12; rngCam camCommit 0")
        Start-Sleep 3
        $null = Send @{cmd = 'screenshot'; path = (Join-Path $dir "$($cs.n)_eye.png") }
        $null = Send @{cmd = 'ai_eye'; obs = 'rngBmp'; fan = $true; stance = 0; range = 1200; preview = $true }
        Sqf ("rngCam camSetPos [$(F ($bx - $dx / $full * 40)),$(F ($bz - $dz / $full * 40)),45]; rngCam camSetTarget [$(F ($bx + $dx / $full * 300)),$(F ($bz + $dz / $full * 300)),0]; rngCam camSetFov 0.9; rngCam camCommit 0")
        Start-Sleep 5
        $null = Send @{cmd = 'screenshot'; path = (Join-Path $dir "$($cs.n)_fan.png") }
        $null = Send @{cmd = 'ai_eye'; fan = $false }
        Sqf 'rngCam cameraEffect ["terminate","back"]; camDestroy rngCam'
        Sqf 'rngFired = 0; rngFirst = -1; rngT0 = time; rngTank setCaptive false; rngBmp setCaptive false'
        $kMax = 0; $t0 = Num 'time'
        for ($i = 0; $i -lt $PhaseSeconds; $i++) { Start-Sleep 1; $k = Num 'rngGE knowsAbout rngTank'; if ($k -gt $kMax) { $kMax = $k }; if ((Eval 'alive rngTank') -ne 'true') { break } }
        $rec = [ordered]@{ case = $cs.n; arm = $Arm; dist = (F $cs.r); knowsMax = (F $kMax); fired = (Num 'rngFired'); firstShot = (F (Num 'rngFirst')); tankDamage = (F (Num 'damage rngTank')); tankAlive = (Eval 'alive rngTank'); seconds = (F ((Num 'time') - $t0)); probe = ($pr | Select-Object * -ExcludeProperty ok) }
        ($rec | ConvertTo-Json -Compress -Depth 6) | Add-Content (Join-Path $dir 'cases.jsonl')
        Note ("$($cs.n): knows max $(F $kMax), BMP fired $($rec.fired) (first $($rec.firstShot) s), tank damage $($rec.tankDamage) alive $($rec.tankAlive) after $($rec.seconds) s; line: view $(F $pr.landView) crowns $(F $pr.trees) obstacles $($pr.viewObstacles | ConvertTo-Json -Compress -Depth 4)")
    }
    Note 'done'
}
finally {
    try { if ($client -and $client.Connected) { $client.Close() } } catch { }
    if (!$p.HasExited) { Stop-Process -Id $p.Id -Force -ErrorAction SilentlyContinue }
    foreach ($k in $envs.Keys) { Remove-Item "Env:$k" -ErrorAction SilentlyContinue }
}
