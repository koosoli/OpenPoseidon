<#
.SYNOPSIS
    AI-SIGHT evidence run: can an AI see / shoot a man he could not reasonably see? One launch per arm.

.DESCRIPTION
    Runs a build (default: this worktree's dist; nothing is deployed) on Everon with
    tests/perf/missions/ai_sight.eden and the harness, then:
      1. finds test poses deterministically from the game's own data: a grass meadow strip
         (AI-SIGHT grass map), an open non-grass field with a clear 300 m line, and a bush
         ("BUSH" terrain objects) that hides a crouched man from 80 m;
      2. runs each case with a FRESH East observer (standing, watching the target, AWARE) and a
         FRESH unarmed West target held in his stance, for -PhaseSeconds:
           grass prone 60/100/150 m, grass standing 100 m (control), open standing 100 m (control),
           open prone 100 m (control), bush crouched 80 m, fog 0.8 at 50/150/300 m,
           night moonless / full moon / moonless+NVG / moonless under a lamp at 100 m,
           prone in 0.3 m lying snow at 100 m;
      3. records per case: time to first knowsAbout > 0 and >= 1.5, max knowsAbout, shots fired,
         time to first shot, target damage, and the ai_sight_probe factors (2001 view geometry,
         foliage, sensor visibility, tactical fog, layered fog, lux, darkness);
      4. takes two screenshots per case from the observer's eye (target shown / target hidden) at
         FOV -Fov, so the rendered visibility can be measured as a difference image.
    Writes cases.jsonl, scene.txt and the PNGs into -Out\<arm>.

    Arms set AI_FOLIAGE_VIS / AI_SIGHT_ENV: off = both 0, on = both 1.
    Takes the game lock itself (LOCK_KIND=shared: functional test, not a timing run).
#>
param(
    [ValidateSet('off', 'on', 'both')][string]$Arm = 'off',
    [string]$Out = 'D:\OpenPoseidonAssets\captures\ai-foliage-vis\runs',
    [string]$GameDir = 'D:\SteamLibrary\steamapps\common\ARMA Cold War Assault',
    [string]$Bin = '',
    [string]$GroveCache = 'D:\OPBuild\feat-ai-foliage-vis\gcache',
    [int]$PhaseSeconds = 25,
    [double]$Fov = 0.25,
    [string]$Only = '',
    [string]$FanOut = ''   # AI-EYE: after the cases, freefly shots of the field-of-view fan into this folder (runs with --dev)
)
$ErrorActionPreference = 'Stop'
$root = Split-Path (Split-Path $PSScriptRoot -Parent) -Parent
if (!$env:LOCK_OWNER) {
    $shellExe = Join-Path $PSHOME 'powershell.exe'
    $argv = @((Join-Path $root 'scripts/with-game-lock.sh'), $shellExe.Replace('\', '/'), '-NoProfile', '-File', $PSCommandPath,
        '-Arm', $Arm, '-Out', $Out, '-GameDir', $GameDir, '-GroveCache', $GroveCache, '-PhaseSeconds', "$PhaseSeconds", '-Fov', "$Fov")
    if ($Bin) { $argv += @('-Bin', $Bin) }
    if ($Only) { $argv += @('-Only', $Only) }
    if ($FanOut) { $argv += @('-FanOut', $FanOut) }
    $env:LOCK_OWNER = "ai-foliage AI-SIGHT cases ($Arm, $(if ($Arm -eq 'both') { 2 } else { 1 }) launch)"
    $env:LOCK_KIND = 'shared'
    try { & 'C:\Program Files\Git\bin\bash.exe' @argv; if ($LASTEXITCODE) { throw "AI-SIGHT run exited $LASTEXITCODE" } }
    finally { Remove-Item Env:LOCK_OWNER; Remove-Item Env:LOCK_KIND -ErrorAction SilentlyContinue }
    return
}
if ($Arm -eq 'both') {
    # both arms inside ONE hold, one launch each, off first
    foreach ($a in 'off', 'on') {
        $rest = @{ Arm = $a; Out = $Out; GameDir = $GameDir; GroveCache = $GroveCache; PhaseSeconds = $PhaseSeconds; Fov = $Fov }
        if ($Bin) { $rest.Bin = $Bin }
        if ($Only) { $rest.Only = $Only }
        & $PSCommandPath @rest
    }
    return
}
$dir = Join-Path $Out $Arm
if (Test-Path $dir) { Remove-Item -Recurse -Force $dir }
New-Item -ItemType Directory -Force $dir | Out-Null
if (!$Bin) { $Bin = Join-Path $root 'dist/x64-win-rwdi' }
$exe = Join-Path $Bin 'OpenPoseidon.exe'
if (!(Test-Path $exe)) { throw "Missing build: $exe" }
$env:POSEIDON_USER_DIR = Join-Path $dir 'user'
New-Item -ItemType Directory -Force $env:POSEIDON_USER_DIR | Out-Null
[IO.File]::WriteAllLines((Join-Path $env:POSEIDON_USER_DIR 'graphics.cfg'), @('qualityPreset=3;', 'dlssMode=0;', 'vsync=0;', 'fpsCap=60;'))
$flag = $(if ($Arm -eq 'on') { '1' } else { '0' })
$envs = @{ AI_FOLIAGE_VIS = $flag; AI_SIGHT_ENV = $flag; OP_GROVE_CACHE = $GroveCache; OP_GROVE_GENERATE = '0';
    POSEIDON_NO_LLM = '1'; POSEIDON_LOAD_PREPARSE = '0'; POSEIDON_LOCKSTEP_HZ = '60'; POSEIDON_RNG_SEED = '1234' }
foreach ($k in $envs.Keys) { Set-Item "Env:$k" $envs[$k] }
$mission = Join-Path $root 'tests/perf/missions/ai_sight.eden'
$listener = [Net.Sockets.TcpListener]::new([Net.IPAddress]::Loopback, 0)
$listener.Start(); $port = $listener.LocalEndpoint.Port; $listener.Stop()
$log = Join-Path $dir 'engine.log'
$gameArgs = @('-C', ('"' + $GameDir + '"'), '--render=wgpu', '--window', $(if ($FanOut) { '--dev' } else { '--no-dev' }), '--width', '1280', '--height', '720', '--harness', "$port",
    '--test-mission', ('"' + $mission + '"'), '--log-file', ('"' + $log + '"'), '--log-level', 'info')
$p = Start-Process -FilePath $exe -ArgumentList $gameArgs -WorkingDirectory $Bin -PassThru -WindowStyle Normal `
    -RedirectStandardOutput (Join-Path $dir 'stdout.txt') -RedirectStandardError (Join-Path $dir 'stderr.txt')
$null = $p.Handle
$jsonl = Join-Path $dir 'cases.jsonl'
function Note($text) { Write-Output $text; Add-Content -LiteralPath (Join-Path $dir 'scene.txt') -Value $text }
try {
    $client = [Net.Sockets.TcpClient]::new()
    $deadline = [DateTime]::UtcNow.AddSeconds(180)
    while (!$client.Connected) {
        try { $client.Connect('127.0.0.1', $port) } catch {
            if ($p.HasExited -or [DateTime]::UtcNow -gt $deadline) { throw }
            Start-Sleep -Milliseconds 500
        }
    }
    $stream = $client.GetStream(); $stream.ReadTimeout = 60000
    $reader = [IO.StreamReader]::new($stream)
    $writer = [IO.StreamWriter]::new($stream, [Text.UTF8Encoding]::new($false)); $writer.AutoFlush = $true
    function Send($command) {
        $writer.WriteLine(($command | ConvertTo-Json -Compress -Depth 6))
        do { $line = $reader.ReadLine(); if ($null -eq $line) { throw 'Harness closed' }; $r = $line | ConvertFrom-Json } while ($null -eq $r.ok)
        if (!$r.ok) { throw "harness: $line" }
        return $r
    }
    function Sqf($code) { $null = Send @{cmd = 'exec'; code = $code } }
    function Eval($code) { return (Send @{cmd = 'eval'; code = $code }).result }
    function Num($code) { return [double]::Parse((Eval $code), [Globalization.CultureInfo]::InvariantCulture) }
    function Probe() { return (Send @{cmd = 'ai_sight_probe'; obs = 'sightObs'; tgt = 'sightTgt' }) }
    function Shot($name) { $null = Send @{cmd = 'screenshot'; path = (Join-Path $dir ($name + '.png')) }; Start-Sleep -Milliseconds 600 }
    function F($v) { return ([double]$v).ToString('0.###', [Globalization.CultureInfo]::InvariantCulture) }

    # wait for the mission to run
    $deadline = [DateTime]::UtcNow.AddSeconds(240)
    while ($true) {
        try { if ((Eval 'alive sightPlayer') -eq 'true') { break } } catch { }
        if ($p.HasExited -or [DateTime]::UtcNow -gt $deadline) { throw 'mission did not start' }
        Start-Sleep -Seconds 2
    }
    Start-Sleep -Seconds 8
    Note "arm=$Arm AI_FOLIAGE_VIS=$flag AI_SIGHT_ENV=$flag exe=$exe ($((Get-Item $exe).LastWriteTime))"

    # ---------------------------------------------------------------- pose search
    $cells = @{}
    $step = 25
    foreach ($c in @(@(6400, 6400), @(4400, 8400), @(8400, 4400), @(3600, 4400), @(9000, 8600))) {
        $r = Send @{cmd = 'ai_sight_probe'; scan = @($c[0], $c[1], 1200, $step) }
        foreach ($row in $r.cells) { $cells["$([int]$row[0]),$([int]$row[1])"] = $row }
    }
    Note "scanned $($cells.Count) cells"
    function Cell($x, $z) { return $cells["$([int]$x),$([int]$z)"] }
    # a straight strip of n steps from (x,z) along (dx,dz) whose cells all satisfy $pred, ground above sea, and whose
    # terrain never rises above the straight eye line (no crest between observer and target)
    function Strip($x, $z, $dx, $dz, $n, $pred) {
        $g0 = $null; $gN = $null
        $c0 = Cell $x $z; $cN = Cell ($x + $dx * $n * $step) ($z + $dz * $n * $step)
        if (!$c0 -or !$cN) { return $false }
        $g0 = [double]$c0[3]; $gN = [double]$cN[3]
        if ([Math]::Abs($gN - $g0) -gt 6) { return $false }
        for ($i = 0; $i -le $n; $i++) {
            $c = Cell ($x + $dx * $i * $step) ($z + $dz * $i * $step)
            if (!$c -or !(& $pred $c) -or [double]$c[3] -lt 3) { return $false }
            $line = $g0 + 1.6 + ($gN + 0.3 - $g0 - 1.6) * $i / $n
            if ($i -gt 0 -and $i -lt $n -and [double]$c[3] -gt $line - 0.4) { return $false }
        }
        return $true
    }
    $dirs = @(@(1, 0), @(0, 1), @(-1, 0), @(0, -1))
    $keys = $cells.Keys | Sort-Object
    $meadow = $null; $open = $null
    foreach ($k in $keys) {
        $c = $cells[$k]; $x = [double]$c[0]; $z = [double]$c[1]
        foreach ($d in $dirs) {
            if (!$meadow -and [double]$c[2] -ge 0.999 -and (Strip $x $z $d[0] $d[1] 7 { param($q) [double]$q[2] -ge 0.999 })) { $meadow = @($x, $z, $d[0], $d[1]) }
            if (!$open -and [double]$c[2] -le 0.0 -and (Strip $x $z $d[0] $d[1] 13 { param($q) [double]$q[2] -le 0.0 })) {
                if (!$script:openCands) { $script:openCands = @() }
                if ($script:openCands.Count -lt 40) { $script:openCands += , @($x, $z, $d[0], $d[1]) }
            }
        }
        if ($meadow -and $script:openCands.Count -ge 40) { break }
    }
    if (!$meadow) { throw 'no meadow strip found' }
    Note ("meadow strip: obs at $($meadow[0]),$($meadow[1]) looking ($($meadow[2]),$($meadow[3]))")

    # units used by every case
    Sqf 'sightObs = objNull; sightTgt = objNull; sightGE = createGroup east; sightGW = createGroup west; sightFired = 0; sightFirst = -1; sightT0 = time'
    # compass heading (0 = north/+z, clockwise) from (x0,z0) towards (x1,z1); CWA has no getDir
    function Heading($x0, $z0, $x1, $z1) {
        $h = [Math]::Atan2($x1 - $x0, $z1 - $z0) * 180 / [Math]::PI
        if ($h -lt 0) { $h += 360 }
        return $h.ToString('0.##', [Globalization.CultureInfo]::InvariantCulture)
    }
    function Spawn($ox, $oz, $tx, $tz, $stance, $nvg) {
        Sqf 'if (!isNull sightObs) then {deleteVehicle sightObs}; if (!isNull sightTgt) then {deleteVehicle sightTgt}'
        Start-Sleep -Milliseconds 500
        Sqf ("sightObs = sightGE createUnit [""SoldierEB"", [$ox,$oz,0], [], 0, ""NONE""]; sightObs setPos [$ox,$oz,0]; " +
            "sightObs disableAI ""MOVE""; sightObs setUnitPos ""UP""; sightObs setBehaviour ""AWARE""; sightObs setCombatMode ""RED""; sightObs setSkill 0.8; " +
            "sightObs addEventHandler [""fired"", ""sightFired = sightFired + 1; if (sightFirst < 0) then {sightFirst = time - sightT0}""]")
        if ($nvg) { Sqf 'sightObs addWeapon "NVGoggles"' }
        Sqf ("sightTgt = sightGW createUnit [""SoldierWB"", [$tx,$tz,0], [], 0, ""NONE""]; sightTgt setPos [$tx,$tz,0]; sightTgt setCombatMode ""BLUE""; " +
            "sightTgt disableAI ""MOVE""; sightTgt disableAI ""TARGET""; sightTgt disableAI ""AUTOTARGET""; sightTgt setUnitPos ""$stance""; " +
            "sightTgt setDir $(Heading $tx $tz $ox $oz)")
        Sqf ("sightObs doWatch [$tx,$tz,0.5]; sightObs setDir $(Heading $ox $oz $tx $tz)")
    }
    function Probe-Json() { return (Probe | Select-Object -Property * -ExcludeProperty ok | ConvertTo-Json -Compress) }

    # open field: the first candidate whose 300 m line the 2001 sensor sees clearly (no forest, no house)
    foreach ($cand in $script:openCands) {
        $ox = $cand[0]; $oz = $cand[1]; $tx = $ox + $cand[2] * 300; $tz = $oz + $cand[3] * 300
        Spawn $ox $oz $tx $tz 'UP' $false
        Sqf 'sightTgt setCaptive true'
        Start-Sleep -Seconds 3
        $pr = Probe
        if ([double]$pr.landView -gt 0.6) { $open = $cand; break }
    }
    if (!$open) { throw 'no open field found' }
    Note ("open field: obs at $($open[0]),$($open[1]) looking ($($open[2]),$($open[3]))")

    # bush: a BUSH terrain object near the meadow/open centre that hides a crouched man 1.8 m behind it from 80 m
    # map bushes and hedges (ker*/krovi*) from the harness: CWA has no nearestTerrainObjects; hedge rows first
    $bpos = @()
    foreach ($ctr in @(@($open[0], $open[1]), @($meadow[0], $meadow[1]))) {
        $br = Send @{cmd = 'ai_sight_probe'; bushes = @($ctr[0], $ctr[1], 1500) }
        foreach ($row in $br.bushes) { $bpos += , @([double]$row[0], [double]$row[1], [string]$row[2], [double]$row[3], [double]$row[4]) }
    }
    $spr = @($bpos | Where-Object { $_[2] -match 'smrk' })
    $bpos = @($bpos | Where-Object { $_[2] -match '(^|\\)(ker|krovi|hedge_krovi)' })
    Note "bush/hedge objects: $($bpos.Count) ($(@($bpos | Where-Object { $_[2] -match 'krovi' }).Count) hedges)"
    Spawn ($open[0]) ($open[1]) ($open[0] + 5) ($open[1] + 5) 'MIDDLE' $false
    Sqf 'sightTgt setCaptive true; sightObs setCaptive true'
    Start-Sleep -Seconds 3
    # each object from both faces: target $gapM behind it, observer $range out; the control is the same target
    # IN FRONT of it (same line, nothing but the object between the two positions). Keep the object with the
    # largest front - behind difference in the 2001 view geometry, whatever it is (it may be none: that is a finding).
    function Find-Cover($label, $list, $range, $gapM, $maxTries) {
        $tries = 0; $best = $null; $bestGap = -1
        foreach ($b in $list) {
            foreach ($d in @(@($b[3], $b[4]), @(-$b[3], -$b[4]))) {
                if ($tries -ge $maxTries) { break }
                $tries++
                $tx = $b[0] + $d[0] * $gapM; $tz = $b[1] + $d[1] * $gapM
                $ox = $b[0] - $d[0] * $range; $oz = $b[1] - $d[1] * $range
                Sqf "sightObs setPos [$ox,$oz,0]; sightTgt setPos [$tx,$tz,0]"
                Start-Sleep -Milliseconds 300
                $behind = Probe
                Sqf ("sightTgt setPos [" + ($b[0] - $d[0] * $gapM) + "," + ($b[1] - $d[1] * $gapM) + ",0]")
                Start-Sleep -Milliseconds 300
                $front = Probe
                $gap = [double]$front.landView - [double]$behind.landView
                if ([double]$front.landView -gt 0.6 -and [double]$behind.dist -gt ($range - 10) -and $gap -gt $bestGap) {
                    $bestGap = $gap; $best = @($ox, $oz, $tx, $tz, $b[2], [double]$behind.landView, [double]$front.landView, ($behind.viewObstacles | ConvertTo-Json -Compress -Depth 4))
                }
            }
            if ($tries -ge $maxTries) { break }
        }
        if ($best) { $null = Note ("${label}: $($best[4]) obs at $($best[0]),$($best[1]), target at $($best[2]),$($best[3]); 2001 view geometry: behind $(F $best[5]), in front $(F $best[6]) ($tries tries); obstacles behind: $($best[7])"); return , $best[0..3] }
        $null = Note "${label}: none found ($tries tries)"
        return $null
    }
    # TREE-CROWNS: a man crouched right behind a dense single spruce / a big bush. Keep the object whose crown hides
    # him best by the AI's own crown term while the same spot IN FRONT of it is in the clear (no grass, no hill), and
    # report how much the 2001 View Geometry alone lets through for every candidate tried.
    function Find-Dense($label, $list, $range, $gapM, $maxTries) {
        $tries = 0; $best = $null; $bestT = 2; $vgSees = 0; $crownHides = 0
        foreach ($b in $list) {
            foreach ($d in @(@($b[3], $b[4]), @(-$b[3], -$b[4]))) {
                if ($tries -ge $maxTries) { break }
                $tries++
                $tx = $b[0] + $d[0] * $gapM; $tz = $b[1] + $d[1] * $gapM
                $ox = $b[0] - $d[0] * $range; $oz = $b[1] - $d[1] * $range
                Sqf "sightObs setPos [$ox,$oz,0]; sightTgt setPos [$tx,$tz,0]"
                Start-Sleep -Milliseconds 300
                $behind = Probe
                Sqf ("sightTgt setPos [" + ($b[0] - $d[0] * ($gapM + 2.5)) + "," + ($b[1] - $d[1] * ($gapM + 2.5)) + ",0]")
                Start-Sleep -Milliseconds 300
                $front = Probe
                if ([double]$front.landView -lt 0.6 -or [double]$front.foliage -lt 0.9 -or [double]$behind.dist -lt ($range - 10)) { continue }
                if ([double]$behind.landView -gt 0.3) { $vgSees++ }
                if ([double]$behind.trees -lt 0.1) { $crownHides++ }
                if ([double]$behind.trees -lt $bestT) {
                    $bestT = [double]$behind.trees
                    $best = @($ox, $oz, $tx, $tz, $b[2], [double]$behind.landView, [double]$behind.trees, [double]$behind.foliage)
                }
            }
            if ($tries -ge $maxTries) { break }
        }
        $null = Note ("${label}: $tries tries; usable (clear in front) poses where the 2001 View Geometry lets > 0.3 through: $vgSees, where the crown term hides (< 0.1): $crownHides")
        if ($best) { $null = Note ("${label}: $($best[4]) obs at $($best[0]),$($best[1]), target at $($best[2]),$($best[3]); behind it: 2001 view $(F $best[5]), crowns $(F $best[6]), foliage total $(F $best[7])"); return , $best[0..3] }
        return $null
    }
    $spruce = Find-Dense 'dense spruce' $spr 80 1.5 60
    $bigBush = Find-Dense 'big bush' @($bpos | Where-Object { $_[2] -match '(^|\\)ker' -and $_[2] -notmatch 'travy' }) 70 1.2 60
    $bush = Find-Cover 'hedge' @($bpos | Where-Object { $_[2] -match 'krovi' }) 80 1.8 60
    # single bushes (ker*, drawn by Grove Singles): a crouched man 1.2 m behind one, 60 m out
    $single = Find-Cover 'single bush' @($bpos | Where-Object { $_[2] -match '(^|\\)ker' }) 60 1.2 60
    Sqf ("sightPlayer setPos [" + ($open[0] - $open[2] * 900) + "," + ($open[1] - $open[3] * 900) + ",0]")

    # ---------------------------------------------------------------- cases
    $mx = $meadow[0]; $mz = $meadow[1]; $mdx = $meadow[2]; $mdz = $meadow[3]
    $fx = $open[0]; $fz = $open[1]; $fdx = $open[2]; $fdz = $open[3]
    $cases = @(
        @{n = 'grass_prone_60'; o = @($mx, $mz); d = @($mdx, $mdz); r = 60; s = 'DOWN' },
        @{n = 'grass_prone_100'; o = @($mx, $mz); d = @($mdx, $mdz); r = 100; s = 'DOWN' },
        @{n = 'grass_prone_150'; o = @($mx, $mz); d = @($mdx, $mdz); r = 150; s = 'DOWN' },
        @{n = 'grass_stand_100'; o = @($mx, $mz); d = @($mdx, $mdz); r = 100; s = 'UP' },
        @{n = 'open_stand_100'; o = @($fx, $fz); d = @($fdx, $fdz); r = 100; s = 'UP' },
        @{n = 'open_prone_100'; o = @($fx, $fz); d = @($fdx, $fdz); r = 100; s = 'DOWN' },
        @{n = 'bush_crouch_80'; bush = $true; s = 'MIDDLE' },
        @{n = 'open_stand_300'; o = @($fx, $fz); d = @($fdx, $fdz); r = 300; s = 'UP' },
        @{n = 'open_crouch_150'; o = @($fx, $fz); d = @($fdx, $fdz); r = 150; s = 'MIDDLE' },
        @{n = 'single_bush_crouch_60'; single = $true; s = 'MIDDLE' },
        @{n = 'tree_spruce_crouch_80'; spruce = $true; s = 'MIDDLE' },
        @{n = 'tree_spruce_stand_80'; spruce = $true; s = 'UP' },
        @{n = 'tree_bush_crouch_70'; bigbush = $true; s = 'MIDDLE' },
        @{n = 'reveal_tree_spruce_crouch_80'; spruce = $true; s = 'MIDDLE'; reveal = $true },
        @{n = 'reveal_tree_bush_crouch_70'; bigbush = $true; s = 'MIDDLE'; reveal = $true },
        @{n = 'fog_stand_50'; o = @($fx, $fz); d = @($fdx, $fdz); r = 50; s = 'UP'; fog = 0.8 },
        @{n = 'fog_stand_150'; o = @($fx, $fz); d = @($fdx, $fdz); r = 150; s = 'UP'; fog = 0.8 },
        @{n = 'fog_stand_300'; o = @($fx, $fz); d = @($fdx, $fdz); r = 300; s = 'UP'; fog = 0.8 },
        @{n = 'night_moonless_100'; o = @($fx, $fz); d = @($fdx, $fdz); r = 100; s = 'UP'; night = 'new' },
        @{n = 'night_fullmoon_100'; o = @($fx, $fz); d = @($fdx, $fdz); r = 100; s = 'UP'; night = 'full' },
        @{n = 'night_moonless_nvg_100'; o = @($fx, $fz); d = @($fdx, $fdz); r = 100; s = 'UP'; night = 'new'; nvg = $true },
        @{n = 'night_lamp_100'; o = @($fx, $fz); d = @($fdx, $fdz); r = 100; s = 'UP'; night = 'new'; lamp = $true },
        @{n = 'snow_prone_100'; o = @($fx, $fz); d = @($fdx, $fdz); r = 100; s = 'DOWN'; snow = 0.3 },
        @{n = 'snow15_prone_100'; o = @($fx, $fz); d = @($fdx, $fdz); r = 100; s = 'DOWN'; snow = 0.15 },
        @{n = 'snow50_prone_100'; o = @($fx, $fz); d = @($fdx, $fdz); r = 100; s = 'DOWN'; snow = 0.5 },
        @{n = 'snow30_stand_100'; o = @($fx, $fz); d = @($fdx, $fdz); r = 100; s = 'UP'; snow = 0.3 },
        @{n = 'snowfall_stand_150'; o = @($fx, $fz); d = @($fdx, $fdz); r = 150; s = 'UP'; storm = $true },
        @{n = 'snowfall_stand_300'; o = @($fx, $fz); d = @($fdx, $fdz); r = 300; s = 'UP'; storm = $true },
        @{n = 'rain_stand_300'; o = @($fx, $fz); d = @($fdx, $fdz); r = 300; s = 'UP'; rain = $true },
        # "he knows roughly where I am": the observer is told about the target (reveal), as after a shot or a
        # radio report, and the question is only whether he then FIRES at a man he cannot see
        @{n = 'reveal_grass_prone_60'; o = @($mx, $mz); d = @($mdx, $mdz); r = 60; s = 'DOWN'; reveal = $true },
        @{n = 'reveal_grass_prone_100'; o = @($mx, $mz); d = @($mdx, $mdz); r = 100; s = 'DOWN'; reveal = $true },
        @{n = 'reveal_grass_prone_150'; o = @($mx, $mz); d = @($mdx, $mdz); r = 150; s = 'DOWN'; reveal = $true },
        @{n = 'reveal_grass_crouch_100'; o = @($mx, $mz); d = @($mdx, $mdz); r = 100; s = 'MIDDLE'; reveal = $true },
        @{n = 'reveal_open_prone_100'; o = @($fx, $fz); d = @($fdx, $fdz); r = 100; s = 'DOWN'; reveal = $true },
        @{n = 'reveal_bush_crouch_80'; bush = $true; s = 'MIDDLE'; reveal = $true },
        @{n = 'reveal_single_bush_crouch_60'; single = $true; s = 'MIDDLE'; reveal = $true },
        @{n = 'reveal_snow50_prone_100'; o = @($fx, $fz); d = @($fdx, $fdz); r = 100; s = 'DOWN'; snow = 0.5; reveal = $true },
        @{n = 'reveal_snowfall_stand_300'; o = @($fx, $fz); d = @($fdx, $fdz); r = 300; s = 'UP'; storm = $true; reveal = $true },
        @{n = 'reveal_snow_prone_100'; o = @($fx, $fz); d = @($fdx, $fdz); r = 100; s = 'DOWN'; snow = 0.3; reveal = $true },
        @{n = 'reveal_night_moonless_100'; o = @($fx, $fz); d = @($fdx, $fdz); r = 100; s = 'UP'; night = 'new'; reveal = $true },
        @{n = 'reveal_fog_stand_300'; o = @($fx, $fz); d = @($fdx, $fdz); r = 300; s = 'UP'; fog = 0.8; reveal = $true }
    )
    $moonDays = $null
    foreach ($cs in $cases) {
        if ($Only -and $cs.n -notmatch $Only) { continue }
        if ($cs.bush -and !$bush) { Note "$($cs.n): skipped (no bush pose)"; continue }
        if ($cs.single -and !$single) { Note "$($cs.n): skipped (no single-bush pose)"; continue }
        if ($cs.spruce -and !$spruce) { Note "$($cs.n): skipped (no spruce pose)"; continue }
        if ($cs.bigbush -and !$bigBush) { Note "$($cs.n): skipped (no big-bush pose)"; continue }
        if ($cs.bush) { $ox = $bush[0]; $oz = $bush[1]; $tx = $bush[2]; $tz = $bush[3] }
        elseif ($cs.single) { $ox = $single[0]; $oz = $single[1]; $tx = $single[2]; $tz = $single[3] }
        elseif ($cs.spruce) { $ox = $spruce[0]; $oz = $spruce[1]; $tx = $spruce[2]; $tz = $spruce[3] }
        elseif ($cs.bigbush) { $ox = $bigBush[0]; $oz = $bigBush[1]; $tx = $bigBush[2]; $tz = $bigBush[3] }
        else { $ox = $cs.o[0]; $oz = $cs.o[1]; $tx = $ox + $cs.d[0] * $cs.r; $tz = $oz + $cs.d[1] * $cs.r }
        # environment
        $fogV = $(if ($cs.fog) { $cs.fog } else { 0 })
        Sqf "0 setFog $fogV"
        if ($cs.night) {
            if (!$moonDays) {
                # find a full and a new moon at 00:30 from the game's own ephemeris
                Spawn $ox $oz $tx $tz 'UP' $false
                Sqf 'sightTgt setCaptive true; sightObs setCaptive true'
                $best = -1; $bestD = 1; $least = 99; $leastD = 1
                foreach ($day in 1..29) {
                    Sqf "setDate [1985,6,$day,0,30]"; Start-Sleep -Milliseconds 400
                    $pr = Probe
                    if ([double]$pr.nightEffect -ge 0.99) {
                        if ([double]$pr.moonLight -gt $best) { $best = [double]$pr.moonLight; $bestD = $day }
                        if ([double]$pr.moonLight -lt $least) { $least = [double]$pr.moonLight; $leastD = $day }
                    }
                }
                $moonDays = @{ full = $bestD; new = $leastD }
                Note "moon: full moon on June $bestD (moonLight $best), new moon on June $leastD (moonLight $least)"
            }
            Sqf "setDate [1985,6,$($moonDays[$cs.night]),0,30]"
        }
        else { Sqf 'setDate [1985,6,21,12,0]' }
        if ($cs.rain) { Sqf '0 setOvercast 1; 0 setRain 1' } else { Sqf '0 setRain 0; 0 setOvercast 0' }
        if ($cs.storm) {
            $null = Send @{cmd = 'dev_snow'; action = 'enable' }
            $null = Send @{cmd = 'dev_snow'; action = 'storm' }
            $null = Send @{cmd = 'dev_snow'; action = 'depth-limit'; metres = 0.01 }  # falling, not lying: 1 cm
        }
        if ($cs.snow) {
            $null = Send @{cmd = 'dev_snow'; action = 'enable' }
            $null = Send @{cmd = 'dev_snow'; action = 'still' }
            # Deposit ADDS to what lies there (and 'disable' keeps it): cap the depth at the case's value and fill to it
            $null = Send @{cmd = 'dev_snow'; action = 'depth-limit'; metres = $cs.snow }
            $null = Send @{cmd = 'dev_snow'; action = 'deposit'; metres = 1.0 }
        }
        Start-Sleep -Seconds 1
        Spawn $ox $oz $tx $tz $cs.s ([bool]$cs.nvg)
        if ($cs.lamp) {
            Sqf ("if (!isNil ""sightLamp"") then {deleteVehicle sightLamp}; sightLamp = ""#lightpoint"" createVehicleLocal [$tx,$tz,4.5]; " +
                "sightLamp setPos [$tx,$tz,4.5]; sightLamp setLightColor [1,0.62,0.3]; sightLamp setLightAmbient [0.1,0.06,0.03]; sightLamp setLightBrightness 0.18")
        }
        # captive while the stance settles and the eye-view screenshots are taken (nobody may see or shoot yet)
        Sqf 'sightTgt setCaptive true; sightObs setCaptive true'
        Start-Sleep -Seconds 4
        # eye and target from the probe (world x, height ASL, z, ground under it): CWA has no eyePos/getPosASL
        $pp = Probe
        $eye = $pp.eye; $th = $pp.tgtHead; $tf = $pp.tgtFeet
        $teye = @($th[0], $th[2], $th[1]); $tgr = @($tf[0], $tf[2], $tf[1])  # SQF order x, z, height
        $eAgl = [double]$eye[1] - [double]$eye[3]
        $aimAgl = (([double]$th[1] + [double]$tf[1]) / 2) - [double]$th[3]
        Sqf ("sightCam = ""camera"" camCreate [$ox,$oz,1.6]; sightCam cameraEffect [""internal"",""back""]; " +
            "sightCam camSetPos [$(F $eye[0]),$(F $eye[2]),$(F $eAgl)]; " +
            "sightCam camSetTarget [$(F $th[0]),$(F $th[2]),$(F $aimAgl)]; sightCam camSetFov $Fov; sightCam camCommit 0")
        Start-Sleep -Seconds 2
        Shot "$($cs.n)_shown"
        # CWA has no hideObject: the (captive) target steps 400 m aside for the empty frame and comes back
        Sqf "sightTgt setPos [$(F ($tx + 400)),$(F $tz),0]"
        Start-Sleep -Milliseconds 800
        Shot "$($cs.n)_hidden"
        Sqf "sightTgt setPos [$tx,$tz,0]; sightCam cameraEffect [""terminate"",""back""]; camDestroy sightCam"
        Start-Sleep -Seconds 2
        Start-Sleep -Milliseconds 500
        $pre = Probe-Json
        # go
        Sqf 'sightFired = 0; sightFirst = -1; sightT0 = time; sightTgt setCaptive false; sightObs setCaptive false'
        if ($cs.reveal) { Sqf 'sightObs reveal sightTgt' }
        $t0 = Num 'time'
        $tKnow = -1; $tKnow15 = -1; $kMax = 0; $mid = $null
        for ($i = 0; $i -lt $PhaseSeconds; $i++) {
            Start-Sleep -Seconds 1
            $t = (Num 'time') - $t0
            $k = Num '(group sightObs) knowsAbout sightTgt'
            if ($k -gt $kMax) { $kMax = $k }
            if ($k -gt 0.01 -and $tKnow -lt 0) { $tKnow = $t }
            if ($k -ge 1.5 -and $tKnow15 -lt 0) { $tKnow15 = $t }
            if ($i -eq 5) { $mid = Probe-Json }
            if ((Eval 'alive sightTgt') -ne 'true') { break }
        }
        $fired = Num 'sightFired'; $first = Num 'sightFirst'; $dmg = Num 'damage sightTgt'
        $rec = [ordered]@{ case = $cs.n; arm = $Arm; dist = $cs.r; stance = $cs.s; knowsAbout0 = (F $tKnow); knowsAbout15 = (F $tKnow15); knowsMax = (F $kMax);
            fired = $fired; firstShot = (F $first); damage = (F $dmg); headAboveGround = (F ($teye[2] - $tgr[2])); probeStart = ($pre | ConvertFrom-Json); probe5s = $(if ($mid) { $mid | ConvertFrom-Json } else { $null }) }
        ($rec | ConvertTo-Json -Compress -Depth 6) | Add-Content $jsonl
        Note ("$($cs.n): know>0 at $(F $tKnow) s, >=1.5 at $(F $tKnow15) s, max $(F $kMax), fired $fired (first $(F $first) s), damage $(F $dmg)")
        if ($cs.lamp) { Sqf 'deleteVehicle sightLamp' }
        if ($cs.snow -or $cs.storm) { $null = Send @{cmd = 'dev_snow'; action = 'reset-settings' }; $null = Send @{cmd = 'dev_snow'; action = 'disable' } }
    }
    if ($FanOut) {
        New-Item -ItemType Directory -Force $FanOut | Out-Null
        # harness screenshot only: it carries the ImGui overlay. NEVER grab the desktop -- on 2026-11-19 a window grab
        # photographed whatever app was in front of the game (the owner's private chat), not the game.
        function Grab($name) { $null = Send @{cmd = 'screenshot'; path = (Join-Path $FanOut ($name + '.png')) } }
        function FanShot($name, $ox, $oz, $lx, $lz, $stance, $night, $lamp) {
            Sqf "0 setFog 0; 0 setRain 0; 0 setOvercast 0"
            if ($night) { Sqf "setDate [1985,6,$($moonDays[$night]),0,30]" } else { Sqf 'setDate [1985,6,21,10,0]' }
            Spawn $ox $oz $lx $lz 'UP' $false
            Sqf 'sightObs setCaptive true; sightTgt setCaptive true'
            Sqf "sightTgt setPos [$(F ($lx + 600)),$(F $lz),0]"
            if ($lamp) {
                Sqf ("if (!isNil ""sightLamp"") then {deleteVehicle sightLamp}; sightLamp = ""#lightpoint"" createVehicleLocal [$lx,$lz,4.5]; " +
                    "sightLamp setPos [$lx,$lz,4.5]; sightLamp setLightColor [1,0.62,0.3]; sightLamp setLightAmbient [0.1,0.06,0.03]; sightLamp setLightBrightness 0.18")
            }
            Start-Sleep -Seconds 3
            $null = Send @{cmd = 'ai_eye'; obs = 'sightObs'; fan = $true; all = $false; stance = $stance; range = 300; preview = $false }
            # freefly-style overview: behind and above the AI, looking along his gaze
            $dx = $lx - $ox; $dz = $lz - $oz; $n = [Math]::Sqrt($dx * $dx + $dz * $dz); $dx /= $n; $dz /= $n
            $cx = $ox - $dx * 30 - $dz * 18; $cz = $oz - $dz * 30 + $dx * 18
            Sqf ("sightCam = ""camera"" camCreate [$(F $cx),$(F $cz),40]; sightCam cameraEffect [""internal"",""back""]; " +
                "sightCam camSetPos [$(F $cx),$(F $cz),40]; sightCam camSetTarget [$(F ($ox + $dx * 110)),$(F ($oz + $dz * 110)),0]; sightCam camSetFov 0.9; sightCam camCommit 0")
            Start-Sleep -Seconds 5
            Grab $name
            Sqf 'sightCam cameraEffect ["terminate","back"]; camDestroy sightCam'
            if ($lamp) { Sqf 'deleteVehicle sightLamp' }
            $null = Send @{cmd = 'ai_eye'; fan = $false }
        }
        # forest edge over the meadow: the AI stands where the tree-line case hid its target, looking back out
        if ($single) {
            FanShot 'fan_forest_edge_standing' $single[2] $single[3] $single[0] $single[1] 0 $null $false
            FanShot 'fan_forest_edge_prone' $single[2] $single[3] $single[0] $single[1] 2 $null $false
        }
        if ($moonDays) { FanShot 'fan_night_fullmoon_lamp' $fx $fz ($fx + $fdx * 100) ($fz + $fdz * 100) 0 'full' $true }
        Note "fan shots: $FanOut"
    }
    # cost: the AI-SIGHT counters the engine logs every 10 game seconds
    Get-Content -LiteralPath $log -ErrorAction SilentlyContinue | Where-Object { $_ -match 'AI-SIGHT cost|AI-SIGHT: grass map' } | ForEach-Object { Note $_ }
    Note 'done'
}
finally {
    try { if ($client -and $client.Connected) { $client.Close() } } catch { }
    if (!$p.HasExited) { Stop-Process -Id $p.Id -Force -ErrorAction SilentlyContinue }
    foreach ($k in $envs.Keys) { Remove-Item "Env:$k" -ErrorAction SilentlyContinue }
}
