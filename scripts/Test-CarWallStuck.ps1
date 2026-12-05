<#
.SYNOPSIS
    AI jeeps against Morton's house walls (fix/ai-car-wall-stuck): does a crewed jeep whose way runs into a house
    get free and reach its goal? Runs the worktree's dist build windowed at 1280x720, hidden; nothing is deployed.

.DESCRIPTION
    dev-missions/car-wall-stuck.eden places only the player. Through the harness each run creates a Jeep with a
    WEST crew (driver + one passenger in its own group), puts it at a start pose, orders the group to a point,
    and polls the jeep's position once a second. A run passes when the jeep's group leader is within 10 m of the
    goal (10 m) before the time is up. POSEIDON_CAR_PILOT_LOG=1 logs the car pilot's state each second (engine.log).

      -Explore           list the buildings round Morton (type, position, direction, bounding box) and exit
      -Unstick 0         the old pilot (POSEIDON_CAR_UNSTICK=0) for the before/after
      -Runs n            how many times each approach is driven (default 1)

    Must run under the game lock; it takes it itself when LOCK_OWNER is not set.
#>
param(
    [string]$GameDir = 'D:\SteamLibrary\steamapps\common\ARMA Cold War Assault',
    [string]$Bin = '',
    [switch]$Explore,
    [string]$Unstick = '1',
    [int]$Runs = 1,
    [int]$Seconds = 90,
    [string]$Only = '',
    [string]$Vehicle = 'Jeep',
    [switch]$Conquest,
    [double]$AccTime = 1
)
$ErrorActionPreference = 'Stop'
[Threading.Thread]::CurrentThread.CurrentCulture = [Globalization.CultureInfo]::InvariantCulture
$root = Split-Path $PSScriptRoot -Parent
if (!$env:LOCK_OWNER) {
    $shellExe = Join-Path $PSHOME 'powershell.exe'
    $argv = @((Join-Path $PSScriptRoot 'with-game-lock.sh'), $shellExe.Replace('\', '/'), '-NoProfile', '-File', $PSCommandPath,
        '-GameDir', $GameDir, '-Unstick', $Unstick, '-Runs', "$Runs", '-Seconds', "$Seconds", '-Vehicle', $Vehicle)
    if ($Bin) { $argv += @('-Bin', $Bin) }
    if ($Only) { $argv += @('-Only', $Only) }
    if ($Explore) { $argv += '-Explore' }
    if ($Conquest) { $argv += @('-Conquest', '-AccTime', "$AccTime") }
    $env:LOCK_OWNER = 'car-stuck'
    $env:LOCK_KIND = 'shared' # an AI test, not a timing run: one of the lock's two slots
    try { & 'C:\Program Files\Git\bin\bash.exe' @argv; exit $LASTEXITCODE }
    finally { Remove-Item Env:LOCK_OWNER }
}
# No "Game already running" check: a second instance is allowed now (two lock slots), and the trunk lock script
# (with-game-lock.sh since 4a70580af, taken here with LOCK_KIND=shared or by the caller) refuses when more instances
# run than the other slot accounts for, which is what that check guarded against.
if (!$Bin) { $Bin = Join-Path $root 'dist/x64-win-rwdi' }
$exe = Join-Path $Bin 'OpenPoseidon.exe'
if (!(Test-Path $exe)) { throw "Missing build: $exe" }
$out = Join-Path $root ('build/car-wall-stuck/' + (Get-Date -Format yyyyMMdd-HHmmss) + "-unstick$Unstick")
New-Item -ItemType Directory -Force $out | Out-Null
$mission = Join-Path $root $(if ($Conquest) { 'content/default-packs/conquest/missions/conquest-everon.Eden' } else { 'dev-missions/car-wall-stuck.eden' })

# Approaches: a start pose [x, z, dir] and a goal [x, z]. Filled from -Explore's list of Morton's houses: each
# start is a few metres from a wall, facing it, and the goal is the far side of that house.
$approaches = @((Get-Content (Join-Path $PSScriptRoot 'car-wall-stuck-approaches.json') -Raw | ConvertFrom-Json) | ForEach-Object { $_ }) # (5.1 hands a JSON array over as one object)

$env:POSEIDON_USER_DIR = Join-Path $out 'user'
New-Item -ItemType Directory -Force $env:POSEIDON_USER_DIR | Out-Null
[IO.File]::WriteAllLines((Join-Path $env:POSEIDON_USER_DIR 'graphics.cfg'), @('qualityPreset=1;', 'dlssMode=0;', 'vsync=0;', 'fpsCap=60;'))
$env:POSEIDON_RNG_SEED = '9'
$env:POSEIDON_NO_LLM = '1'
$env:POSEIDON_CAR_PILOT_LOG = '1'
$env:OP_AI_UNSTICK = $Unstick
$env:POSEIDON_CAR_UNSTICK = $Unstick
$listener = [Net.Sockets.TcpListener]::new([Net.IPAddress]::Loopback, 0)
$listener.Start(); $port = $listener.LocalEndpoint.Port; $listener.Stop()
$log = Join-Path $out 'engine.log'
$gameArgs = @('-C', ('"' + $GameDir + '"'), '--render=wgpu', '--window', '--no-dev', '--width', '1280', '--height', '720',
    '--harness', "$port", '--test-mission', ('"' + $mission + '"'), '--log-file', ('"' + $log + '"'))
$p = Start-Process -FilePath $exe -ArgumentList $gameArgs -WorkingDirectory $Bin -PassThru -WindowStyle Hidden `
    -RedirectStandardOutput (Join-Path $out 'stdout.txt') -RedirectStandardError (Join-Path $out 'stderr.txt')
$null = $p.Handle

function Send($command) {
    $script:writer.WriteLine(($command | ConvertTo-Json -Compress))
    do { $line = $script:reader.ReadLine(); if ($null -eq $line) { throw 'Harness closed' }; $r = $line | ConvertFrom-Json } while ($null -eq $r.ok)
    if (!$r.ok) { throw $line }
    return $r
}
function Eval($code) { return "$((Send @{cmd = 'eval'; code = $code }).result)".Trim('"') }
function Nums($s) { return @([regex]::Matches($s, '-?\d+(\.\d+)?(e-?\d+)?') | ForEach-Object { [double]$_.Value }) }

$results = @()
$client = $null
try {
    $client = [Net.Sockets.TcpClient]::new()
    $deadline = [DateTime]::UtcNow.AddSeconds(120)
    while (!$client.Connected) {
        try { $client.Connect('127.0.0.1', $port) } catch {
            if ($p.HasExited -or [DateTime]::UtcNow -gt $deadline) { throw }
            Start-Sleep -Milliseconds 250
        }
    }
    $stream = $client.GetStream(); $stream.ReadTimeout = 120000
    $script:reader = [IO.StreamReader]::new($stream)
    $script:writer = [IO.StreamWriter]::new($stream, [Text.UTF8Encoding]::new($false)); $script:writer.AutoFlush = $true
    $deadline = [DateTime]::UtcNow.AddSeconds(180)
    while ((Eval 'format ["%1", alive player]') -ne 'true') {
        if ($p.HasExited -or [DateTime]::UtcNow -gt $deadline) { throw 'mission never started' }
        Start-Sleep -Seconds 2
    }
    Start-Sleep -Seconds 3
    if ($Conquest) {
        # The Everon war, both sides the AI's (the player in command, no view): every 5 s each AI-driven car and
        # tank, where it is and whether its driver has an order. Stuck = moved under 1 m in 30 s with an order
        # throughout (Measure-CarWallStuck.ps1 reads samples.txt).
        $deadline = [DateTime]::UtcNow.AddSeconds(180)
        while ((Eval 'conquestState') -match 'inactive') {
            if ($p.HasExited -or [DateTime]::UtcNow -gt $deadline) { throw 'Conquest never became active' }
            Start-Sleep -Seconds 2
        }
        $null = Eval 'conquestStart ["WEST", "commander", "contacts", "noview"]'
        Start-Sleep -Seconds 3
        $null = Eval "setAccTime $AccTime; true"
        $t0 = [DateTime]::UtcNow
        while (([DateTime]::UtcNow - $t0).TotalSeconds -lt $Seconds) {
            Start-Sleep -Seconds 5
            # (no `vehicles`: its entities "AllVehicles" is a script error here, which aborts a test run)
            $s = Eval ('_r = []; if (isNil "cwsN") then {cwsN = 0}; {_v = vehicle _x; if (_v != _x && alive _x && !isPlayer _x) then {if (driver _v == _x && alive _v && (_v isKindOf "LandVehicle")) then {' +
                'if ((_v getVariable ["cwsId", 0]) == 0) then {cwsN = cwsN + 1; _v setVariable ["cwsId", cwsN]}; ' +
                '_p = getPos _v; _r = _r + [[_v getVariable ["cwsId", 0], typeOf _v, _p select 0, _p select 1, if (unitReady _x) then {1} else {0}, if (_v isKindOf "Tank") then {1} else {0}]]}}} forEach allUnits; ' +
                'format ["%1|%2", time, _r]')
            Add-Content (Join-Path $out 'samples.txt') $s
        }
    } elseif ($Explore) {
        $list = Eval '_r = []; {_b = boundingBox _x; _r = _r + [[typeOf _x, getPos _x, getDir _x, _b]]} forEach (nearestObjects [[5134, 3955], ["House"], 160]); format ["%1", _r]'
        $list | Set-Content (Join-Path $out 'houses.txt')
        Write-Output $list
    } else {
        foreach ($a in $approaches) {
            if ($Only -and !($Only.Split(',') | Where-Object { $a.name -like "$_*" })) { continue } # -Only G,H,I
            foreach ($k in 1..$Runs) {
                $name = "$($a.name)#$k"
                $sx = $a.start[0]; $sz = $a.start[1]; $sd = $a.start[2]; $gx = $a.goal[0]; $gz = $a.goal[1]
                $veh = $(if ($a.vehicle) { $a.vehicle } else { $Vehicle }) # an approach may name its own (a tank)
                # (SQF strings in double quotes only: a single-quoted one is a script error, and that aborts a test run)
                $null = Eval (("cwsV = createVehicle [`"$veh`", [$sx, $sz, 0], [], 0, `"NONE`"]; cwsV setDir $sd; cwsV setPos [$sx, $sz, 0]; " +
                    "cwsG = createGroup west; cwsD = cwsG createUnit [`"SoldierWB`", [$sx + 8, $sz, 0], [], 0, `"NONE`"]; " +
                    "cwsP = cwsG createUnit [`"SoldierWB`", [$sx + 9, $sz, 0], [], 0, `"NONE`"]; cwsD moveInDriver cwsV; cwsP moveInCargo cwsV; " +
                    "cwsG addVehicle cwsV; cwsD assignAsDriver cwsV; cwsP assignAsCargo cwsV; true"))
                # A convoy: `convoy` names the vehicles following the first, 14 m apart behind it, each with a driver of
                # the same group (formation followers), to check that driving where nothing blocks is unchanged.
                $null = Eval 'cwsC = []; true'
                $i = 0
                foreach ($cv in @($a.convoy | Where-Object { $_ })) {
                    $i++
                    $rad = $sd * [math]::PI / 180
                    $cx = $sx - [math]::Sin($rad) * 14 * $i; $cz = $sz - [math]::Cos($rad) * 14 * $i
                    $null = Eval (("_v = createVehicle [`"$cv`", [$cx, $cz, 0], [], 0, `"NONE`"]; _v setDir $sd; _v setPos [$cx, $cz, 0]; " +
                        "_d = cwsG createUnit [`"SoldierWB`", [$cx + 8, $cz, 0], [], 0, `"NONE`"]; _d moveInDriver _v; cwsG addVehicle _v; " +
                        "_d assignAsDriver _v; cwsC = cwsC + [_v]; true"))
                }
                Start-Sleep -Seconds 2
                $null = Eval "cwsG move [$gx, $gz, 0]; true"
                $track = @(); $reached = -1; $how = ""; $t0 = [DateTime]::UtcNow
                for ($s = 0; $s -lt $Seconds; $s++) {
                    Start-Sleep -Seconds 1
                    $v = Nums (Eval 'format ["%1 %2 %3", getPos cwsV, getPos leader cwsG, if (vehicle leader cwsG == cwsV) then {1} else {0}]')
                    $track += ('{0} car {1:F1} {2:F1} leader {3:F1} {4:F1} in {5}' -f $s, $v[0], $v[1], $v[3], $v[4], $v[6])
                    if ($i -gt 0) { $track[-1] += ' convoy ' + (Eval '_r = ""; {_p = getPos _x; _r = _r + format ["%1,%2 ", round ((_p select 0) * 10) / 10, round ((_p select 1) * 10) / 10]} forEach cwsC; _r') }
                    $dl = [math]::Sqrt([math]::Pow($v[3] - $gx, 2) + [math]::Pow($v[4] - $gz, 2))
                    # A far goal (a town, as Conquest orders) with `pass`: passed only when the car is `pass` m from the
                    # start AND at least 0.8 x `pass` m nearer the goal AND, on the start->goal line, more than `beyond`
                    # m along it (past the house) -- a car that drove the wrong way or circled passes none of those.
                    # Every approach without `pass` (A-I) still needs the strict "within 10 m of the goal".
                    if ($dl -lt 10) { $reached = $s; $how = 'within 10 m of the goal'; break }
                    if ($a.pass) {
                        $moved = [math]::Sqrt([math]::Pow($v[0] - $sx, 2) + [math]::Pow($v[1] - $sz, 2))
                        $d0 = [math]::Sqrt([math]::Pow($sx - $gx, 2) + [math]::Pow($sz - $gz, 2))
                        $along = (($v[0] - $sx) * ($gx - $sx) + ($v[1] - $sz) * ($gz - $sz)) / $d0
                        if ($moved -gt $a.pass -and ($d0 - $dl) -ge 0.8 * $a.pass -and $along -gt $a.beyond) {
                            $reached = $s
                            $how = ('passed: moved {0:F0} m, {1:F0} m nearer the goal, {2:F0} m along the line' -f $moved, ($d0 - $dl), $along)
                            break
                        }
                    }
                }
                $first = $track[0]; $last = $track[-1]
                $track | Set-Content (Join-Path $out ($a.name + "-$k.track.txt"))
                $results += [pscustomobject]@{ run = $name; reached = $reached; first = $first; last = $last }
                Write-Output ("{0}: {1}  ({2} -> {3})" -f $name, $(if ($reached -ge 0) { "REACHED in $reached s ($how)" } else { 'NOT reached' }), $first, $last)
                $null = Eval '{{deleteVehicle _x} forEach crew _x; deleteVehicle _x} forEach cwsC; {deleteVehicle _x} forEach crew cwsV; {deleteVehicle _x} forEach units cwsG; deleteVehicle cwsV; true'
                Start-Sleep -Seconds 2
            }
        }
        $results | Format-Table -AutoSize | Out-String | Set-Content (Join-Path $out 'results.txt')
    }
    $null = Send @{cmd = 'exit' }
    $null = $p.WaitForExit(30000)
} finally {
    if ($client) { $client.Dispose() }
    if (!$p.HasExited) { Stop-Process -Id $p.Id; $p.WaitForExit() }
}
Write-Output "out: $out"
$unstuck = (Select-String -Path $log -Pattern 'Car unstick:' -ErrorAction SilentlyContinue | Measure-Object).Count
Write-Output "Car unstick lines: $unstuck"
