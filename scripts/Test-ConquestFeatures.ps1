<#
.SYNOPSIS
    Conquest feature check: setup screen, death carry-on, HQ orders, command posts, mortars, air support,
    the follow camera at ground level. Captures go to build/conquest-runs/features-<time>/.

.DESCRIPTION
    Five runs of the worktree's dist build (nothing is deployed), A-D on the Everon war, E on Malden:
      A  WEST, as a soldier, no commander view: HQ orders the player's squad; killing the player twice
         must carry them on into other soldiers, never end the mission.
      B  EAST, in command (default fog of war): the command view with posts and symbols, a mortar barrage, the
         camera following a squad leader down to the ground; the possessed soldier's death returns
         the player to command; air support shot down on its way in drops nothing.
      C  EAST, in command: mortars, then air support on the same ground (one plane at a time).
      D  GUER, the Resistance on, three villages to win, uneven supplies.
      E  Malden: the war made from the island's town list; the shroud option, seen from above.
    Exit code 1 on a failed check. Must run under the game lock; it takes it itself when LOCK_OWNER is not set.
#>
param(
    [string]$GameDir = 'D:\SteamLibrary\steamapps\common\ARMA Cold War Assault',
    [string]$Bin = '',
    [string]$Only = '' # run only the sections whose name starts with this (A, B, ... G)
)
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
if (!$env:LOCK_OWNER) {
    $shellExe = Join-Path $PSHOME 'powershell.exe'
    $argv = @((Join-Path $PSScriptRoot 'with-game-lock.sh'), $shellExe.Replace('\', '/'), '-NoProfile', '-File', $PSCommandPath,
        '-GameDir', $GameDir)
    if ($Bin) { $argv += @('-Bin', $Bin) }
    if ($Only) { $argv += @('-Only', $Only) }
    $env:LOCK_OWNER = 'conquest feature test'
    try { & 'C:\Program Files\Git\bin\bash.exe' @argv; exit $LASTEXITCODE }
    finally { Remove-Item Env:LOCK_OWNER }
}
if (Get-Process OpenPoseidon -ErrorAction SilentlyContinue) { throw 'Game already running' }
if (!$Bin) { $Bin = Join-Path $root 'dist/x64-win-rwdi' }
$exe = Join-Path $Bin 'OpenPoseidon.exe'
if (!(Test-Path $exe)) { throw "Missing build: $exe" }
$base = Join-Path $root ('build/conquest-runs/features-' + (Get-Date -Format yyyyMMdd-HHmmss))
$mission = Join-Path $root 'content/default-packs/conquest/missions/conquest-everon.Eden'
$script:failures = @()
function Check($ok, $what) {
    if ($ok) { Write-Output "PASS $what" } else { Write-Output "FAIL $what"; $script:failures += $what }
}

function Invoke-Run($name, [scriptblock]$body, [string]$runMission = $mission) {
    if ($Only -and !$name.StartsWith($Only.TrimEnd('$'))) { return }
    if ($Only.EndsWith('$') -and $name -ne $Only.TrimEnd('$')) { return } # -Only 'Z-rifle$': that section alone
    if (!$Only -and $name.StartsWith('Z')) { return } # Z sections are probes, run only when asked for
    $out = Join-Path $base $name
    New-Item -ItemType Directory -Force $out | Out-Null
    $env:POSEIDON_USER_DIR = Join-Path $out 'user'
    New-Item -ItemType Directory -Force $env:POSEIDON_USER_DIR | Out-Null
    [IO.File]::WriteAllLines((Join-Path $env:POSEIDON_USER_DIR 'graphics.cfg'), @('qualityPreset=1;', 'dlssMode=0;', 'vsync=0;', 'fpsCap=60;'))
    # Speech by the offline Windows voices (no key): the squad leaders' radio answers are heard (B).
    [IO.File]::WriteAllText((Join-Path $env:POSEIDON_USER_DIR 'npcChat.json'), '{"tts": 1}')
    $env:POSEIDON_RNG_SEED = '9'
    $env:POSEIDON_NO_LLM = '1' # no language model in a test: never the owner's key (the phrase parser answers)
    # V: the squads' voice takes the model's path, answered by a stand-in in the game (no network, no key)
    $env:POSEIDON_MOCK_LLM = $(if ($name -like 'V-*') { '1' } elseif ($name -like 'R-*') { 'reasoning' } elseif ($name -like 'Q-*') { 'stubborn' } else { $null })
    $listener = [Net.Sockets.TcpListener]::new([Net.IPAddress]::Loopback, 0)
    $listener.Start(); $port = $listener.LocalEndpoint.Port; $listener.Stop()
    $log = Join-Path $out 'engine.log'
    $gameArgs = @('-C', ('"' + $GameDir + '"'), '--render=wgpu', '--window', '--no-dev', '--width', $(if ($env:CONQUEST_TEST_W) { $env:CONQUEST_TEST_W } else { '1280' }), '--height', $(if ($env:CONQUEST_TEST_H) { $env:CONQUEST_TEST_H } else { '720' }),
        '--harness', "$port", '--test-mission', ('"' + $runMission + '"'), '--log-file', ('"' + $log + '"'))
    # A feature pack this build stages that the game folder does not have, or has in another version (a new one or a
    # changed one, before any deploy): mounted from the build, so it is tested without touching the game folder. (By
    # content: a deploy from another branch makes the installed copy the newer file.)
    $newPacks = @(Get-ChildItem -LiteralPath (Join-Path $Bin 'assets/Mods') -Directory -Filter '@OP_*' -ErrorAction SilentlyContinue |
        Where-Object {
            $installed = Join-Path $GameDir ('assets/Mods/' + $_.Name + '/AddOns')
            if (!(Test-Path -LiteralPath $installed)) { return $true }
            foreach ($f in Get-ChildItem -LiteralPath (Join-Path $_.FullName 'AddOns') -File) {
                $other = Join-Path $installed $f.Name
                if (!(Test-Path -LiteralPath $other)) { return $true }
                if ((Get-Item -LiteralPath $other).Length -ne $f.Length -or
                    (Get-FileHash -LiteralPath $other).Hash -ne (Get-FileHash -LiteralPath $f.FullName).Hash) { return $true }
            }
            $false
        } | ForEach-Object { $_.FullName })
    if ($name -like '*-retail') {
        # the retail weapons and vehicles: an empty @OP_Rifles / @OP_Tanks given as a mod owns the pack's identity, so
        # neither the build's nor the game folder's is mounted
        foreach ($retailPack in @('@OP_Rifles', '@OP_Tanks')) {
            $empty = Join-Path $root ('build/conquest-runs/empty-mods/' + $retailPack)
            New-Item -ItemType Directory -Force (Join-Path $empty 'AddOns') | Out-Null # (a mod is a folder with AddOns)
            $newPacks = @($newPacks | Where-Object { (Split-Path $_ -Leaf) -ne $retailPack }) + @($empty)
        }
    }
    if ($newPacks.Count -gt 0) { $gameArgs += @('--mod', ('"' + ($newPacks -join ';') + '"')) }
    # CONQUEST_TEST_ARGS: more game arguments for a run (W-storm's --diag); {out} is the run's folder
    if ($env:CONQUEST_TEST_ARGS) { $gameArgs += @($env:CONQUEST_TEST_ARGS.Replace('{out}', $out) -split ' ') }
    $p = Start-Process -FilePath $exe -ArgumentList $gameArgs -WorkingDirectory $Bin -PassThru -WindowStyle Hidden `
        -RedirectStandardOutput (Join-Path $out 'stdout.txt') -RedirectStandardError (Join-Path $out 'stderr.txt')
    $null = $p.Handle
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
        $script:out = $out
        $script:log = $log
        $deadline = [DateTime]::UtcNow.AddSeconds(180)
        if ($runMission -ne $mission) {
            # a mission of its own (the tanks' test ground): it is running once its player is
            while ((Eval 'format ["%1", alive player]') -ne 'true') {
                if ($p.HasExited -or [DateTime]::UtcNow -gt $deadline) { throw "$runMission never started" }
                Start-Sleep -Seconds 2
            }
        } else {
            while ((Eval 'conquestState') -match 'inactive') {
                if ($p.HasExited -or [DateTime]::UtcNow -gt $deadline) { throw 'Conquest never became active' }
                Start-Sleep -Seconds 2
            }
        }
        Start-Sleep -Seconds 3
        & $body
        Check (!$p.HasExited) "$name : the game is still running"
        $null = Send @{cmd = 'exit' }
        $null = $p.WaitForExit(30000)
    } finally {
        if ($client) { $client.Dispose() }
        if (!$p.HasExited) { Stop-Process -Id $p.Id; $p.WaitForExit() }
    }
}
function Send($command) {
    $script:writer.WriteLine(($command | ConvertTo-Json -Compress))
    do { $line = $script:reader.ReadLine(); if ($null -eq $line) { throw 'Harness closed' }; $r = $line | ConvertFrom-Json } while ($null -eq $r.ok)
    if (!$r.ok) { throw $line }
    return $r
}
function Eval($code) { return "$((Send @{cmd = 'eval'; code = $code }).result)".Trim('"') }
function Shot($name) { $null = Send @{cmd = 'screenshot'; path = (Join-Path $script:out ($name + '.png')) } }
# The commander camera: [x, y, distance] (the soldier in focus, 4th, is left out: his name has digits).
function Cam { return @([regex]::Matches((Eval 'conquestCameraState'), '-?\d+(\.\d+)?(e-?\d+)?') | Select-Object -First 3 | ForEach-Object { [double]$_.Value }) }
function LogCount($pattern) { return ([regex]::Matches((Get-Content $script:log -Raw), $pattern)).Count }
# Waits for something to happen in the game run it at 4x: the checks are about game time, and the real-time
# waits were most of the test (a plane's flight, a helicopter's 1.9 km).
function Fast { $null = Eval 'setAccTime 4; true' }
function Normal { $null = Eval 'setAccTime 1; true' }

Invoke-Run 'A-soldier' {
    Shot 'setup-screen'
    Check ((Eval 'conquestStart ["WEST", "soldier", "contacts", "noview"]') -eq 'true') 'A: the war starts from conquestStart'
    Start-Sleep -Seconds 12
    Shot 'soldier-hq-order'
    Check ((LogCount 'HQ to the player squad') -ge 1) 'A: HQ gave the player''s squad an order'
    Check ((LogCount 'Conquest: the war begins') -eq 1) 'A: the war began once'
    # The arsenal at WEST's HQ (Morton) brings ammunition for every weapon it offers, the sniper rifle's too.
    $mags = Eval '_b = [5134, 3955] nearObjects ["ReammoBoxWest", 600]; if (count _b == 0) then {"no box"} else {format ["%1", (getMagazineCargo (_b select 0)) select 0]}'
    Check ($mags -match 'M21') "A: the arsenal holds sniper rounds ($mags)"
    Check ($mags -match 'CarlGustav') "A: and Carl Gustav rounds ($mags)"
    $guns = Eval '_b = [5134, 3955] nearObjects ["ReammoBoxWest", 600]; if (count _b == 0) then {"no box"} else {format ["%1", (getWeaponCargo (_b select 0)) select 0]}'
    Check ($guns -match 'M21') "A: and the sniper rifle ($guns)"
    foreach ($k in 1..2) {
        $null = Eval 'player setDammage 1'
        Start-Sleep -Seconds 5
        Shot "after-death-$k"
        Check ((Eval 'alive player') -eq 'true') "A: after death $k the player is a living soldier"
        Check ((LogCount 'the player was killed and carries on') -ge $k) "A: death $k carried the player on"
    }
    Start-Sleep -Seconds 6
    Check ((Eval 'conquestState') -notmatch 'inactive') 'A: the war still runs after two deaths'
    Check ((LogCount 'stays out of this war') -ge 1) 'A: the Resistance is out by default'
    # A soldier builds: at Morton's command post (WEST's HQ, objective 0) the panel opens with Ctrl+B, and a
    # sandbag position he orders goes up in front of him once built.
    # The command tent stands on the post (conquestPost): first 30 m off it, then beside it.
    $null = Eval 'conqTestF = conquestPost 0; player setPos [conqTestF select 0, (conqTestF select 1) - 30, 0]'
    Start-Sleep -Seconds 1
    Check ((Eval 'conquestSoldierBuild [0, 3, false]') -match 'command tent') 'A: 30 m from the command tent, no building'
    $null = Eval 'player setPos [conqTestF select 0, (conqTestF select 1) - 7, 0]'
    Start-Sleep -Seconds 2
    $null = Send @{cmd = 'key'; sc = 5; mod = 64 } # Ctrl+B
    Start-Sleep -Seconds 1
    Shot 'soldier-build-panel'
    $null = Send @{cmd = 'key'; sc = 41 } # Esc closes it
    Check ((Eval 'conquestSoldierBuild [0, 3, false]') -eq '') 'A: the soldier orders a sandbag position at Morton'
    Fast
    $deadline = [DateTime]::UtcNow.AddSeconds(15)
    while ((Eval 'format ["%1", {_x select 5} count conquestBuilds]') -eq '0' -and [DateTime]::UtcNow -lt $deadline) { Start-Sleep -Seconds 1 }
    Normal
    $sp = Eval 'conquestSoldierBuild [0, 3, true]'
    if ($sp -ne '') { $null = Eval 'player setDir 90'; Start-Sleep -Seconds 1; $sp = Eval 'conquestSoldierBuild [0, 3, true]' }
    if ($sp -ne '') { $null = Eval 'player setDir 180'; Start-Sleep -Seconds 1; $sp = Eval 'conquestSoldierBuild [0, 3, true]' }
    Check ($sp -eq '') "A: and puts it up in front of him ($sp)"
    Check ((Eval 'conquestState') -notmatch 'GUER') 'A: two sides only'
}

Invoke-Run 'B-commander' {
    Check ((Eval 'conquestStart ["EAST", "commander", "contacts", "", [], false, 0, [500, 1500], 0, false, 0]') -eq 'true') 'B: the war starts in command'
    Start-Sleep -Seconds 8
    Check ((LogCount 'commander view on') -ge 1) 'B: the command view opened at the start'
    $mags = Eval '_b = [4772, 10923] nearObjects ["ReammoBoxEast", 600]; if (count _b == 0) then {"no box"} else {format ["%1", (getMagazineCargo (_b select 0)) select 0]}'
    Check ($mags -match 'SVD') "B: EAST's arsenal holds sniper rounds ($mags)"
    $null = Eval 'conquestCamera [4772, 10700, 700, 55, 180]'
    Start-Sleep -Seconds 2
    Shot 'command-airfield'
    $null = Eval 'conquestCamera [5000, 7500, 3000, 70, 180]'
    Start-Sleep -Seconds 2
    Shot 'command-overview'
    # The command post at the airfield, close.
    $null = Eval 'conquestCamera [4772, 10923, 90, 35, 200]'
    Start-Sleep -Seconds 2
    Shot 'command-post-airfield'
    # Mortars on open ground near the airfield, watched from a safe distance.
    $result = Eval 'conquestBarrage [4700, 10450]'
    Check ($result -eq 'true') "B: the barrage was ordered ($result)"
    $null = Eval 'conquestCamera [4700, 10450, 350, 40, 180]'
    Start-Sleep -Seconds 10
    Shot 'barrage'
    Start-Sleep -Seconds 4
    Shot 'barrage-2'
    Check ((Eval 'conquestBarrage [4700, 10450]') -match 'reloading') 'B: the mortars reload after a barrage'
    # Follow an EAST squad leader (each side starts with ten squads: WEST 1-10, EAST 11-20), then all the way down.
    Check ((Eval 'conquestCamera [11, 25, 30]') -eq 'true') 'B: following squad 11'
    Start-Sleep -Seconds 3
    Shot 'follow-25m'
    $null = Eval 'conquestCamera [11, 3, 3]'
    Start-Sleep -Seconds 3
    Shot 'follow-ground-level'
    # Into a soldier, killed: back in command.
    $took = Eval 'conquestTakeControl 11'
    Check ($took -eq 'true') "B: took control of squad 11 ($took)"
    Start-Sleep -Seconds 3
    $null = Eval 'player setDammage 1'
    Start-Sleep -Seconds 5
    Shot 'back-in-command'
    Check ((LogCount 'the soldier you controlled was killed; back in command') -ge 1) 'B: the death returned the player to command'
    # The wheel: zooming out leaves the camera where it is; zooming in moves it toward the pointer, a little.
    $null = Eval 'conquestCamera [4772, 10700, 700, 55, 180]'
    Start-Sleep -Seconds 1
    $c0 = Cam
    $null = Send @{cmd = 'mouse_wheel'; steps = -2; x = 900; y = 300 }
    Start-Sleep -Seconds 1
    $c1 = Cam
    Check ([Math]::Abs($c1[0] - $c0[0]) -lt 1 -and [Math]::Abs($c1[1] - $c0[1]) -lt 1 -and $c1[2] -gt $c0[2]) "B: zooming out keeps the camera in place ($c0 -> $c1)"
    $null = Send @{cmd = 'mouse_wheel'; steps = 1; x = 900; y = 300 }
    Start-Sleep -Seconds 1
    $c2 = Cam
    $moved = [Math]::Sqrt(($c2[0] - $c1[0]) * ($c2[0] - $c1[0]) + ($c2[1] - $c1[1]) * ($c2[1] - $c1[1]))
    Check ($moved -gt 0 -and $moved -le $c1[2] / 3 + 1 -and $c2[2] -lt $c1[2]) "B: zooming in moves toward the pointer, at most a third of the distance ($moved m)"
    # Any soldier, not just the leader: Tab steps to the next man of the selected squad, T takes control of him.
    Check ((Eval 'conquestCamera [12, 25, 30]') -eq 'true') 'B: following squad 12'
    $null = Send @{cmd = 'key'; sc = 43 }
    Start-Sleep -Seconds 1
    Check ((Eval 'conqTestU = conquestCameraState select 3; format ["%1", !(isNull conqTestU) && conqTestU != leader group conqTestU]') -eq 'true') 'B: Tab focuses a soldier who is not the leader'
    $null = Send @{cmd = 'key'; sc = 23 }
    Start-Sleep -Seconds 3
    Check ((Eval 'format ["%1", player == conqTestU]') -eq 'true') 'B: T takes control of that very soldier'
    $null = Eval 'player setDammage 1'
    Start-Sleep -Seconds 5
    Check ((LogCount 'the soldier you controlled was killed; back in command') -ge 2) 'B: back in command'
    # A command answered on the radio, in the squad leader's voice.
    Check ((Eval 'conquestSquad [[13], "holdfire"]') -eq '1') 'B: squad 13 told to hold fire'
    Start-Sleep -Seconds 4
    Check ((LogCount 'for speaker radio') -ge 1) 'B: the squad leader answered on the radio'
    Check ((Eval 'conquestState') -notmatch 'inactive') 'B: the war still runs'
    # Air support shot down on the way in: no bombs, the strike is lost.
    $air = Eval 'conquestAirStrike [4700, 10450]'
    Check ($air -eq 'true') "B: the air strike was called ($air)"
    Start-Sleep -Seconds 6
    $null = Eval '{_x setDammage 1} forEach ([4700, 10450] nearObjects ["Su25", 6000])'
    Start-Sleep -Seconds 4
    Check ((LogCount 'EAST air strike lost') -ge 1) 'B: the plane shot down, the strike is lost'
    Fast
    Start-Sleep -Seconds 10
    Normal
    Check ((LogCount 'EAST air strike: bombs away') -eq 0) 'B: a downed plane drops nothing'
    # Leaving the command view: the AI commander takes over at once.
    $null = Eval 'conquestCommanderView false'
    Start-Sleep -Seconds 2
    Check ((LogCount 'EAST is back under the AI commander') -ge 1) 'B: the AI takes command when the player leaves it'
}

Invoke-Run 'C-support-panel' {
    # The command bar's support buttons, Air cover under Air strike (owner, 2026-11-02: "the button ... is off screen
    # ... it needs to go under air strice"); CONQUEST_TEST_W/H 3440/1440 for the owner's screen. At 720 the support
    # buttons are below the deploy panel's fold: it is scrolled down for a second picture.
    Check ((Eval 'conquestStart ["WEST", "commander", "contacts", "", [], false, 0, [500, 1500], 0, false, 0]') -eq 'true') 'C: the war starts in command'
    Start-Sleep -Seconds 8
    Shot 'support-panel'
    $w = $(if ($env:CONQUEST_TEST_W) { [int]$env:CONQUEST_TEST_W } else { 1280 })
    $null = Send @{cmd = 'mouse_wheel'; steps = -10; x = ($w - 180); y = 400 }
    Start-Sleep -Seconds 1
    Shot 'support-panel-scrolled'
}

Invoke-Run 'C-naval-fire' {
    # The warship ordered onto a point while her guns wait (owner, 2026-11-02: "text says firing it as soon as they are
    # ready but it is not doing it", "it does not look like my warship is firing where i tell it too"): the war starts
    # with the support delay running (25 s), the attack is ordered at once, 1.5 km from her; the rounds must follow
    Check ((Eval 'conquestStart ["WEST", "commander", "contacts", "", [], false, 0, [3000, 3000], 0, false, 25, 1, false, false, true]') -eq 'true') 'C: the war starts with warships'
    Start-Sleep -Seconds 6
    $n = [regex]::Matches((Eval 'format ["%1 %2", (conquestNavy select 1), (conquestNavy select 2)]'), '-?\d+(\.\d+)?') | ForEach-Object { [double]$_.Value }
    $tx = [math]::Round($n[0]); $ty = [math]::Round($n[1] + 1500)
    Write-Output "PROBE warship at $($n -join ', '), target $tx, $ty"
    $r = Eval "conquestNavalAttack [$tx, $ty]"
    Check ($r -eq 'true') "C: the attack is ordered ($r)"
    $null = Eval "conquestCamera [$tx, $ty, 400, 45, 0]"
    $deadline = [DateTime]::UtcNow.AddSeconds(70)
    while ((LogCount 'WEST naval barrage on') -lt 1 -and [DateTime]::UtcNow -lt $deadline) { Start-Sleep -Seconds 1 }
    Check ((LogCount 'WEST naval barrage on') -ge 1) "C: the guns fire once ready ($([regex]::Match((Get-Content $script:log -Raw), 'WEST naval barrage on [^

]*').Value))"
    # the rounds: a frame a second from the first salvo, the camera closer
    $null = Eval "conquestCamera [$tx, $ty, 220, 35, 0]"
    $deadline = [DateTime]::UtcNow.AddSeconds(40)
    while ((LogCount 'speech start speaker=radio') -lt 4 -and [DateTime]::UtcNow -lt $deadline) { Start-Sleep -Milliseconds 300 }
    foreach ($t in 1..14) { Start-Sleep -Seconds 1; Shot ('naval-fire-' + $t.ToString('00')) }
    Write-Output ('PROBE log: ' + (([regex]::Matches((Get-Content $script:log -Raw), '(?m)^.*(naval|warship|Naval|Warship).*$') | ForEach-Object { $_.Value.Substring([math]::Min(60, $_.Value.Length)) }) -join ' || '))
}

Invoke-Run 'C-naval-guns' {
    # The naval guns' aim made plain (owner, 2026-11-02: "it is not clear to me what naval guns button does, if i click it
    # nothing happens"): the button pressed (NAVAL_BTN_X/Y: where it is once the deploy panel is scrolled to SUPPORT at
    # 1280x720), then the pointer over the map: the instruction stays up, the 3 km ring round the warship, the aim
    Check ((Eval 'conquestStart ["WEST", "commander", "contacts", "", [], false, 0, [3000, 3000], 0, false, 0, 1, false, false, true]') -eq 'true') 'C: the war starts with warships'
    Start-Sleep -Seconds 8
    # (the pointer over the panel first: the wheel goes to what is under it)
    $null = Send @{cmd = 'mouse_motion'; dx = 0; dy = 0; x = 1100; y = 400 }
    Start-Sleep -Milliseconds 300
    $null = Send @{cmd = 'mouse_wheel'; steps = -10; x = 1100; y = 400 }
    Start-Sleep -Seconds 1
    Shot 'naval-panel'
    if ($env:NAVAL_BTN_X) {
        $null = Send @{cmd = 'mouse_motion'; dx = 0; dy = 0; x = [int]$env:NAVAL_BTN_X; y = [int]$env:NAVAL_BTN_Y }
        Start-Sleep -Milliseconds 400
        Shot 'naval-hover'
        $null = Send @{cmd = 'mouse_button'; button = 1; down = $true }
        Start-Sleep -Milliseconds 100
        $null = Send @{cmd = 'mouse_button'; button = 1; down = $false }
        Start-Sleep -Milliseconds 400
        $null = Send @{cmd = 'mouse_motion'; dx = 0; dy = 0; x = 640; y = 420 }
        Start-Sleep -Seconds 7
        Shot 'naval-aim'
        $null = Send @{cmd = 'mouse_motion'; dx = 0; dy = 0; x = 400; y = 300 }
        Start-Sleep -Seconds 1
        Shot 'naval-aim-2'
    }
}

Invoke-Run 'C-aircover' {
    # Air cover (owner, 2026-11-02): the A-10 over a point for three minutes, low, its gun only; the assets list with
    # the plane on it. West, so the plane is the A-10.
    Check ((Eval 'conquestStart ["WEST", "commander", "contacts", "", [], false, 0, [500, 1500], 0, false, 0]') -eq 'true') 'C: the war starts in command'
    Start-Sleep -Seconds 6
    $cover = Eval 'conquestAirCover [4600, 10650]'
    Check ($cover -eq 'true') "C: air cover was called ($cover)"
    Check ((Eval 'conquestAirStrike [4600, 10650]') -match 'on its way|rearming|already') 'C: one plane at a time'
    $deadline = [DateTime]::UtcNow.AddSeconds(90)
    while ((LogCount 'WEST air cover on station') -lt 1 -and [DateTime]::UtcNow -lt $deadline) { Start-Sleep -Milliseconds 500 }
    Check ((LogCount 'WEST air cover on station') -ge 1) 'C: the plane is on station'
    Write-Output ('PROBE plane: ' + (Eval 'format ["%1 m up, %2 km/h, weapons %3", round (((getPos (([4600, 10650] nearObjects ["A10", 3000]) select 0)) select 2)), round (speed (([4600, 10650] nearObjects ["A10", 3000]) select 0)), weapons (([4600, 10650] nearObjects ["A10", 3000]) select 0)]'))
    Shot 'cover-assets'
    if ($env:COVER_NO_CEILING) { $null = Eval '(([4600, 10650] nearObjects ["A10", 3000]) select 0) planeCeiling 0' }
    $null = Eval 'conquestCamera [4600, 10650, 500, 40, 90]'
    foreach ($t in 1..6) {
        Start-Sleep -Seconds 5
        Shot "cover-$t"
        Write-Output ('PROBE height ' + $t + ': ' + (Eval 'round ((getPos (([4600, 10650] nearObjects ["A10", 3000]) select 0)) select 2)') + ' m, ammo ' + (Eval 'format ["%1", (([4600, 10650] nearObjects ["A10", 3000]) select 0) ammo "MachineGun30A10Burst"]'))
    }
    Fast
    $deadline = [DateTime]::UtcNow.AddSeconds(120)
    while ((LogCount 'WEST air cover ends') -lt 1 -and [DateTime]::UtcNow -lt $deadline) { Start-Sleep -Milliseconds 500 }
    Normal
    Check ((LogCount 'WEST air cover ends') -ge 1) 'C: the cover ends after its three minutes'
    Write-Output ('PROBE engaged: ' + (LogCount 'WEST air cover engaging') + ', rolls: ' + (LogCount 'WEST air cover rolls'))
}

Invoke-Run 'C-barrage' {
    # Mortars watched with the default fog of war, on open ground west of the airfield's runway.
    Check ((Eval 'conquestStart ["EAST", "commander", "contacts", "", [], false, 0, [500, 1500], 0, false, 0]') -eq 'true') 'C: the war starts in command'
    Start-Sleep -Seconds 6
    $null = Eval 'conquestCamera [4600, 10650, 260, 38, 90]'
    Check ((Eval 'conquestBarrage [4600, 10650]') -eq 'true') 'C: the barrage was ordered'
    Start-Sleep -Seconds 6
    foreach ($t in 1..8) {
        Start-Sleep -Milliseconds 1300
        Shot "rounds-$t"
    }
    # Air support on the same open ground: the plane comes in and drops on the point.
    $air = Eval 'conquestAirStrike [4600, 10650]'
    Check ($air -eq 'true') "C: the air strike was called ($air)"
    Check ((Eval 'conquestAirStrike [4600, 10650]') -match 'on its way|rearming') 'C: one plane at a time'
    Fast
    $deadline = [DateTime]::UtcNow.AddSeconds(30)
    while ((LogCount 'EAST air strike: bombs away') -lt 1 -and [DateTime]::UtcNow -lt $deadline) { Start-Sleep -Milliseconds 500 }
    Normal
    Check ((LogCount 'EAST air strike: bombs away') -ge 1) 'C: the plane dropped its bombs'
    foreach ($t in 1..4) {
        Start-Sleep -Milliseconds 700
        Shot "bombs-$t"
    }
    # The command bar's orders. EAST's squads: 11 motorised, 12 rifle, 13 recon, 14-18 tanks, 19 air assault, 20 supply truck.
    Check ((Eval 'conquestSquad [[11, 12], "engage"]') -eq '2') 'C: two squads told to engage'
    Check ((Eval 'conquestSquad [[12], "stop"]') -eq '1') 'C: a squad told to stop'
    Check ((Eval 'conquestSquad [[11], "board"]') -eq '1') 'C: a squad told to board its truck'
    # A soldier of the rifle squad detached as a squad of his own, then back; two mounted squads are not merged.
    $alone = Eval 'conquestDetach [12, 2]'
    Check ($alone -match '^\d+$') "C: a rifleman detached as a squad of his own ($alone)"
    Start-Sleep -Seconds 3
    Check ((LogCount 'leaves .* as ') -ge 1) 'C: the war log has him leave his squad'
    Check ((Eval "conquestMerge [12, $alone]") -eq '') 'C: and he rejoins it'
    Check ((LogCount 'merges 1 squad') -ge 1) 'C: the war log has the merge'
    Check ((Eval 'conquestMerge [11, 14]') -match 'vehicles') 'C: two squads with vehicles are not merged'
    # An operation: recon (13 is the recon squad), assembly short of Tyrone, then the attack.
    Check ((Eval 'conquestOperation [[12, 13], 4946, 9056]') -eq '') 'C: an operation against Tyrone starts'
    Start-Sleep -Seconds 1
    Check ((LogCount 'commander: operation .* against Tyrone') -ge 1) 'C: and the war log has it'
    # Go to: a point inside a town is a move there, not an attack on the town.
    Check ((Eval 'conquestOrder [[13], 4946, 9056, true]') -eq '1') 'C: the recon squad told to go to a point in Tyrone'
    Start-Sleep -Seconds 1
    Check ((LogCount 'commander: [^\n]* move') -ge 1) 'C: and it is a move, not an attack'
    # Engage with a target: the tanks (11) on a building in Tyrone.
    $what = Eval 'conquestEngage [[14], 4946, 9056]'
    Check ($what -ne '') "C: the tanks engage a building in Tyrone ($what)"
    # The helicopter squad to Tyrone (1.9 km): it must land to unload, not hover over the drop.
    Check ((Eval 'conquestOrder [[19], 4946, 9056]') -eq '1') 'C: the air assault squad sent to Tyrone'
    Fast
    $deadline = [DateTime]::UtcNow.AddSeconds(45)
    $landed = $false
    while (!$landed -and [DateTime]::UtcNow -lt $deadline) {
        Start-Sleep -Seconds 2
        # the Mi-17 near Tyrone: on the ground (under 2 m) with only its pilot left aboard
        $state = Eval '_h = [4946, 9056] nearObjects ["Mi17", 600]; if (count _h == 0) then {"none"} else {format ["%1 %2", (getPos (_h select 0)) select 2, count crew (_h select 0)]}'
        if ($state -match '^([\d.]+) (\d+)$' -and [double]$Matches[1] -lt 2.0 -and [int]$Matches[2] -le 1) { $landed = $true }
    }
    Normal
    Shot 'helicopter-unloaded'
    Check $landed "C: the helicopter landed and unloaded at Tyrone ($state)"
}

Invoke-Run 'F-support-delay' {
    # Support waits for the war's first five minutes (the default supportDelay).
    Check ((Eval 'conquestStart ["EAST", "commander", "contacts", "", [], false, 0, [2000, 2000]]') -eq 'true') 'F: the war starts'
    Start-Sleep -Seconds 6
    Check ((Eval 'conquestBarrage [4700, 10450]') -match 'support is ready') 'F: no mortars at the start'
    Check ((Eval 'conquestAirStrike [4700, 10450]') -match 'support is ready') 'F: no air strike at the start'
}

Invoke-Run 'G-production' {
    # Production, Command & Conquer's way: EAST in command, 1500 supplies, rain. The Airfield (objective 17) is
    # EAST's HQ; squad types: 0 rifle, 6 tank; structures: 0 barracks tent, 1 motor pool, 2 helipad.
    Check ((Eval 'conquestStart ["EAST", "commander", "contacts", "", [], false, 0, [500, 1500], 0, false, 0, 4]') -eq 'true') 'G: the war starts in rain'
    Start-Sleep -Seconds 6
    Check ((LogCount 'weather: rain') -ge 1) 'G: the weather is the one chosen'
    Check ((Eval 'format ["%1", rain > 0.3 && overcast > 0.7]') -eq 'true') "G: it rains ($(Eval 'format [""%1 %2"", rain, overcast]'))"
    Check ((Eval '{_x select 0 == 17} count conquestStructures') -eq '4') 'G: the HQ starts with its barracks, motor pool, helipad and aid station'
    # A rifle squad: its clock runs, paid as it goes, and it deploys when full.
    Check ((Eval 'conquestQueue [17, 0, false]') -eq '') 'G: a rifle squad queued at the HQ'
    Start-Sleep -Seconds 3
    $p1 = [double](Eval 'format ["%1", ((conquestBuilds select 0) select 3)]')
    Check ($p1 -gt 0 -and $p1 -lt 1) "G: its clock runs ($p1)"
    Fast
    $deadline = [DateTime]::UtcNow.AddSeconds(20)
    while ((LogCount 'Rifle squad ready at Airfield') -lt 1 -and [DateTime]::UtcNow -lt $deadline) { Start-Sleep -Milliseconds 500 }
    Normal
    Check ((LogCount 'Rifle squad ready at Airfield') -ge 1) 'G: the rifle squad deploys when its clock is full'
    # No barracks, no soldiers: the HQ's tent destroyed, a rifle squad is refused; a new tent is built and put up.
    $null = Eval '{if (_x select 0 == 17 && _x select 1 == 0) then {(nearestObject [[_x select 2, _x select 3, 0], "Camp"]) setDammage 1}} forEach conquestStructures'
    Start-Sleep -Seconds 2
    Check ((Eval 'conquestQueue [17, 0, false]') -match 'needs a Barracks tent') 'G: without a barracks no soldiers'
    $q = Eval 'conquestQueue [17, 0, true]'
    Check ($q -eq '') "G: a barracks tent under construction ($q)"
    Fast
    $deadline = [DateTime]::UtcNow.AddSeconds(30)
    while ((Eval 'format ["%1", {_x select 5} count conquestBuilds]') -eq '0' -and [DateTime]::UtcNow -lt $deadline) { Start-Sleep -Seconds 1 }
    Normal
    Check ((Eval 'format ["%1", {_x select 5} count conquestBuilds]') -eq '1') 'G: built, it waits for the commander to place it'
    Check ((Eval 'conquestPlace [17, 0, 3000, 3000]') -match 'outside') 'G: not outside the base'
    Check ((Eval 'conquestPlace [17, 0, 4772, 10923]') -match 'road') 'G: not on the runway'
    $placed = Eval 'conquestPlace [17, 0, 4700, 10870]'
    if ($placed -ne '') { $placed = Eval 'conquestPlace [17, 0, 4830, 10990]' }
    Check ($placed -eq '') "G: the barracks stands where the commander clicked ($placed)"
    Check ((Eval 'conquestQueue [17, 0, false]') -eq '') 'G: and the HQ builds soldiers again'
    Start-Sleep -Seconds 2
    Check ((Eval 'conquestCancel [17, 0, false]') -eq 'true') 'G: a queued squad cancelled, its supplies back'
    # Defences: a sandbag position and an MG nest; a soldier of the base goes to man the gun.
    Check ((Eval 'conquestQueue [17, 3, true]') -eq '') 'G: a sandbag position under construction'
    Check ((Eval 'conquestQueue [17, 4, true]') -eq '') 'G: an MG nest under construction'
    Fast
    $deadline = [DateTime]::UtcNow.AddSeconds(30)
    while ((Eval 'format ["%1", {_x select 5} count conquestBuilds]') -ne '2' -and [DateTime]::UtcNow -lt $deadline) { Start-Sleep -Seconds 1 }
    Normal
    $sb = Eval 'conquestPlace [17, 3, 4720, 10980]'
    if ($sb -ne '') { $sb = Eval 'conquestPlace [17, 3, 4840, 10860]' }
    Check ($sb -eq '') "G: the sandbags stand ($sb)"
    $mg = Eval 'conquestPlace [17, 4, 4740, 10840]'
    if ($mg -ne '') { $mg = Eval 'conquestPlace [17, 4, 4810, 10880]' }
    Check ($mg -eq '') "G: the MG nest stands ($mg)"
    Fast
    $deadline = [DateTime]::UtcNow.AddSeconds(30)
    while ((LogCount 'sends a man to the MG nest') -lt 1 -and [DateTime]::UtcNow -lt $deadline) { Start-Sleep -Seconds 1 }
    $null = Eval '{if (_x select 0 == 17 && _x select 1 == 4) then {conqTestG = nearestObject [[_x select 2, _x select 3, 0], "M2StaticMG"]}} forEach conquestStructures'
    $deadline = [DateTime]::UtcNow.AddSeconds(60) # he walks over from wherever his squad was
    while ((Eval 'format ["%1", count crew conqTestG]') -ne '1' -and [DateTime]::UtcNow -lt $deadline) { Start-Sleep -Seconds 2 }
    Normal
    Check ((LogCount 'sends a man to the MG nest') -ge 1) 'G: a soldier is sent to man the MG nest'
    Check ((Eval 'format ["%1", count crew conqTestG]') -eq '1') 'G: and mans it'
    # The aid station: a wounded soldier beside it heals (paid from the HQ's supplies).
    $null = Eval 'conqTestA = []; {if (_x select 0 == 17 && _x select 1 == 5) then {conqTestA = _x}} forEach conquestStructures; conqTestH = objNull; {if (isNull conqTestH && vehicle _x == _x && alive _x && _x != player) then {conqTestH = _x}} forEach ([4772, 10923] nearObjects ["SoldierEB", 3000]); conqTestH setPos [(conqTestA select 2) + 4, (conqTestA select 3) + 4, 0]; conqTestH setDammage 0.6'
    Fast
    $deadline = [DateTime]::UtcNow.AddSeconds(20) # (a step a second: 8 s was only just enough on a quiet box)
    while ((Eval 'format ["%1", getDammage conqTestH < 0.5]') -ne 'true' -and [DateTime]::UtcNow -lt $deadline) { Start-Sleep -Seconds 1 }
    Normal
    Check ((Eval 'format ["%1", getDammage conqTestH < 0.5]') -eq 'true') "G: a wounded soldier heals at the aid station ($(Eval 'format [""%1"", getDammage conqTestH]'))"
    # Three tanks on what is left (about 1000): the second waits, paused, for supplies.
    foreach ($k in 1..3) { $null = Eval 'conquestQueue [17, 6, false]' }
    Start-Sleep -Seconds 2 # conquestBuilds reads the snapshot, refreshed each second
    Check ((Eval 'count conquestBuilds') -eq '3') 'G: three tanks in the queue'
    Fast
    $deadline = [DateTime]::UtcNow.AddSeconds(45)
    while ((Eval 'format ["%1", {_x select 4} count conquestBuilds]') -eq '0' -and [DateTime]::UtcNow -lt $deadline) { Start-Sleep -Seconds 1 }
    Normal
    $null = Send @{cmd = 'key'; sc = 5 } # B: the deploy panel, its tiles and clocks
    Start-Sleep -Seconds 1
    Shot 'production-paused'
    $null = Send @{cmd = 'key'; sc = 5 }
    Check ((Eval 'format ["%1", {_x select 4} count conquestBuilds]') -ne '0') 'G: short of supplies, the clock pauses'
    # A fight at the base: building stops, and says why.
    $null = Eval '_w = ([5134, 3955] nearObjects ["SoldierWB", 3000]) select 0; {"SoldierWB" createUnit [[4772, 10930, 0], group _w]} forEach [1, 2, 3]'
    Start-Sleep -Seconds 4
    Check ((Eval 'conquestQueue [17, 3, true]') -match 'no building while') "G: no building while the enemy is in the base ($(Eval 'conquestQueue [17, 3, true]'))"
    # The HQ's motor pool and helipad, close.
    $m = [regex]::Matches((Eval 'format ["%1", conquestStructures select 1]'), '-?\d+(\.\d+)?') | ForEach-Object { [double]$_.Value }
    $null = Eval "conquestCamera [$($m[2]), $($m[3]), 70, 35, 150]"
    Start-Sleep -Seconds 2
    Shot 'production-structures'
}

Invoke-Run 'H-villages' {
    # Rebels and civilians: [side, start, fog, view, llm, resistance, villages, supplies, limit, ally, delay, weather, rebels, civilians]
    Check ((Eval 'conquestStart ["WEST", "commander", "contacts", "", [], false, 0, [2000, 2000], 0, false, 0, 1, true, true]') -eq 'true') 'H: the war starts with rebels and civilians'
    Start-Sleep -Seconds 16
    Check ((LogCount 'Rebels: [1-9]\d* fighters') -ge 1) "H: the rebels are in the villages ($([regex]::Match((Get-Content $script:log -Raw), 'Rebels: [^
]*').Value))"
    Check ((LogCount 'Rebels: .*, [1-9]\d* mines on the roads') -ge 1) 'H: they laid mines on the roads'
    Check ((LogCount 'Rebels: .*; [1-9]\d* raiders in the forests') -ge 1) 'H: raiders camp in the forests'
    Check ((LogCount 'civilians: [1-9]\d* people') -ge 1) "H: civilians live in the villages ($([regex]::Match((Get-Content $script:log -Raw), 'civilians: [^
]*').Value))"
    # Close-ups for the owner: a civilian at home, a rebel squad in its village.
    $c = [regex]::Matches((Eval '_c = ([5134, 3955] nearObjects ["Civilian", 9000]) select 0; format ["%1 %2", round ((getPos _c) select 0), round ((getPos _c) select 1)]'), '-?\d+') | ForEach-Object { [double]$_.Value }
    if ($c.Count -ge 2) { $null = Eval "conquestCamera [$($c[0]), $($c[1]), 9, 12, 30]"; Start-Sleep -Seconds 3; Shot 'civilian-at-home' }
    $g = [regex]::Matches((Eval '_g = ([5134, 3955] nearObjects ["SoldierGLAW", 9000]) select 0; format ["%1 %2", round ((getPos _g) select 0), round ((getPos _g) select 1)]'), '-?\d+') | ForEach-Object { [double]$_.Value }
    if ($g.Count -ge 2) { $null = Eval "conquestCamera [$($g[0]), $($g[1]), 12, 18, 210]"; Start-Sleep -Seconds 3; Shot 'rebels-in-village' }
    # A fight in a civilian's village: WEST and EAST soldiers at its command post (the village is contested; squads
    # fighting near it count too). Its people leave. The fighters join no squad of the war: a squad's leader is
    # elsewhere, and the commander's own body stands at the HQ.
    $null = Eval 'conqTestC = ([5134, 3955] nearObjects ["Civilian", 6000]) select 0; _c = getPos conqTestC; _best = 1e9; _post = _c; _i = 0; while {_i < 40} do {_q = conquestPost _i; if (count _q >= 2) then {_d = (_c distance [_q select 0, _q select 1, 0]); if (_d < _best) then {_best = _d; _post = [_q select 0, _q select 1, 0]}}; _i = _i + 1}; conqTestPost = _post; _gw = createGroup west; _ge = createGroup east; {_gw createUnit ["SoldierWB", [(_post select 0) + 8, _post select 1, 0], [], 0, "NONE"]} forEach [1, 2, 3]; {_ge createUnit ["SoldierEB", [(_post select 0) - 8, _post select 1, 0], [], 0, "NONE"]} forEach [1, 2, 3]; true'
    Fast
    $deadline = [DateTime]::UtcNow.AddSeconds(60)
    while ((LogCount 'civilians flee') -lt 1 -and [DateTime]::UtcNow -lt $deadline) { Start-Sleep -Seconds 2 }
    Normal
    Check ((LogCount 'civilians flee|civilians: ') -ge 1 -and (LogCount 'civilians flee') -ge 1) "H: civilians flee the fighting ($([regex]::Match((Get-Content $script:log -Raw), 'civilians flee [^
]*').Value))"
    # A civilian killed by WEST: WEST pays 100.
    $before = [double]([regex]::Match((Eval 'conquestState'), 'WEST pool (\d+)').Groups[1].Value)
    $null = Eval '_c = ([5134, 3955] nearObjects ["Civilian", 9000]) select 1; _w = ([5134, 3955] nearObjects ["SoldierWB", 3000]) select 0; conquestCivilianKilled [_c, _w]'
    Start-Sleep -Seconds 2
    $after = [double]([regex]::Match((Eval 'conquestState'), 'WEST pool (\d+)').Groups[1].Value)
    Check ((LogCount 'WEST killed a civilian') -ge 1 -and $after -le $before - 90) "H: a civilian killed by WEST costs WEST supplies ($before -> $after)"
    Shot 'civilian-penalty' # the top bar: the supplies flash red, the penalty beside them
}

Invoke-Run 'N-naval' {
    # Warships: [side, start, fog, view, llm, resistance, villages, supplies, limit, ally, delay, weather, rebels, civilians, navy]
    Check ((Eval 'conquestStart ["WEST", "commander", "contacts", "", [], false, 0, [3000, 3000], 0, false, 0, 1, false, false, true]') -eq 'true') 'N: the war starts with warships'
    Start-Sleep -Seconds 6
    # Every side starts with its warship (owner, 2026-10-28: "just give everyone a battle ship at startup ... one of
    # the new ones"): the New Jersey and the Kirov when the pack has them.
    Check ((LogCount 'WEST starts with its warship') -ge 1) 'N: WEST starts with its warship'
    Check ((LogCount 'WEST warship on station off \S+ \(OP_NewJersey\)') -ge 1 -or (LogCount 'OP_NewJersey') -eq 0) 'N: the New Jersey, when installed'
    Start-Sleep -Seconds 2
    Check ((LogCount 'WEST warship on station off') -ge 1) 'N: WEST has a warship off its HQ'
    $n = [regex]::Matches((Eval 'format ["%1 %2", (conquestNavy select 1), (conquestNavy select 2)]'), '-?\d+') | ForEach-Object { [double]$_.Value }
    Write-Output ("PROBE warship at " + ($n -join ', '))
    Check ($n.Count -ge 2) 'N: and the player sees it'
    # Its guns on the coast towards the HQ, 1.5 km from the ship.
    $hq = [regex]::Matches((Eval '_p = conquestPost 0; format ["%1 %2", round (_p select 0), round (_p select 1)]'), '-?\d+') | ForEach-Object { [double]$_.Value }
    $len = [Math]::Sqrt(($hq[0] - $n[0]) * ($hq[0] - $n[0]) + ($hq[1] - $n[1]) * ($hq[1] - $n[1]))
    $tx = [Math]::Round($n[0] + ($hq[0] - $n[0]) / $len * [Math]::Min(1500, $len)); $ty = [Math]::Round($n[1] + ($hq[1] - $n[1]) / $len * [Math]::Min(1500, $len))
    Check ((LogCount 'WEST warship on station off \S+ \(OP_(NewJersey|\w+_US)\)') -ge 1) 'N: the warship is a US one, the New Jersey when installed (@OP_Battleship)'
    Check ((LogCount 'EAST warship on station off \S+ \(OP_(Kirov|\w+_SU)\)') -ge 1) 'N: and the AI commander of EAST ordered a Soviet one, the Kirov when installed'
    # The ship and the helicopter on its quarterdeck (71 m aft of her middle), as scripts can reach them.
    $null = Eval 'conqShip = conquestNavy select 3; true'
    $pad = 'conqPad = [(getPos conqShip select 0) - 71 * sin getDir conqShip, (getPos conqShip select 1) - 71 * cos getDir conqShip, 0]; true'
    $deadline = [DateTime]::UtcNow.AddSeconds(30)
    while ((LogCount "WEST UH60\w* on the warship's helipad") -lt 1 -and [DateTime]::UtcNow -lt $deadline) { Start-Sleep -Milliseconds 500 }
    Check ((LogCount "WEST UH60\w* on the warship's helipad") -ge 1) 'N: a UH60 stands on the helipad'
    Start-Sleep -Seconds 6
    $null = Eval $pad
    # (the ship's position is her model's middle, not the hull's: the pad is found near enough, and the helicopter is
    # then measured from the ship)
    $heli = Eval 'conqHeli = nearestObject [conqPad, "UH60MG"]; if (isNull conqHeli) then {conqHeli = nearestObject [conqPad, "UH60"]}; format ["%1 %2", conqHeli distance conqShip, getPos conqHeli select 2]'
    Write-Output "PROBE helicopter from the ship's middle, height: $heli"
    $heliFrom = [double]($heli -split ' ')[0]
    Check ((Eval 'format ["%1", isNull conqHeli]') -eq 'false' -and $heliFrom -gt 50 -and $heliFrom -lt 90 -and (Eval 'format ["%1", alive conqHeli]') -eq 'true') "N: and stays on it as the hull rides ($heli; getPos height is over the deck)"
    $null = Eval "conquestCamera [(conqPad select 0), (conqPad select 1), 55, 22, 160]"
    Start-Sleep -Seconds 2
    Shot 'warship-helipad'
    # Sails 400 m out to sea: away from the HQ first, then round the compass until a bearing has deep water.
    $away = [Math]::Atan2($n[1] - $hq[1], $n[0] - $hq[0]); $sail = ''
    foreach ($k in 0..11) {
        $ang = $away + [Math]::PI * 2 * $k / 12
        $sx = [Math]::Round($n[0] + [Math]::Cos($ang) * 400); $sy = [Math]::Round($n[1] + [Math]::Sin($ang) * 400)
        $sail = Eval "conquestSail [$sx, $sy]"
        if ($sail -eq 'true') { break }
    }
    Check ($sail -eq 'true') "N: the warship is ordered out to sea ($sail)"
    Fast
    Start-Sleep -Seconds 25
    Normal
    $m = [regex]::Matches((Eval 'format ["%1 %2", (conquestNavy select 1), (conquestNavy select 2)]'), '-?\d+') | ForEach-Object { [double]$_.Value }
    $moved = [Math]::Sqrt(($m[0] - $n[0]) * ($m[0] - $n[0]) + ($m[1] - $n[1]) * ($m[1] - $n[1]))
    Check ($moved -gt 150) "N: and it sails ($([Math]::Round($moved)) m)"
    # (crewed or not, it stays lashed until the commander sends it off: ConquestRefereeShipHeli.inc)
    $heli = Eval 'format ["%1", conqHeli distance conqShip]'
    Check ([Math]::Abs([double]$heli - $heliFrom) -lt 5) "N: the helicopter sails with her ($heliFrom -> $heli m from her middle)"
    # (sailed before her guns fire: firing gives her away, and the enemy's plane sank her mid-test once)
    $n = $m
    $len = [Math]::Sqrt(($hq[0] - $n[0]) * ($hq[0] - $n[0]) + ($hq[1] - $n[1]) * ($hq[1] - $n[1]))
    $tx = [Math]::Round($n[0] + ($hq[0] - $n[0]) / $len * [Math]::Min(1500, $len)); $ty = [Math]::Round($n[1] + ($hq[1] - $n[1]) / $len * [Math]::Min(1500, $len))
    # The ship at rest first (the owner could not find the old BigShip from 150 m): from afar, close, the other side.
    $null = Eval "conquestCamera [$($n[0]), $($n[1]), 330, 22, 0]"
    Start-Sleep -Seconds 2
    Shot 'warship'
    $null = Eval "conquestCamera [$($n[0]), $($n[1]), 150, 12, 30]"
    Start-Sleep -Seconds 2
    Shot 'warship-close'
    $null = Eval "conquestCamera [$($n[0]), $($n[1]), 140, 8, 200]"
    Start-Sleep -Seconds 2
    Shot 'warship-side'
    # and from ahead (owner, 2026-10-28: "it is transparent from the front")
    $hd = [double](Eval 'format ["%1", getDir conqShip]')
    $null = Eval "conquestCamera [$($n[0]), $($n[1]), 150, 6, $hd]"
    Start-Sleep -Seconds 2
    Shot 'warship-bow'
    $null = Eval "conquestCamera [$($n[0]), $($n[1]), 150, 6, $($hd + 180)]"
    Start-Sleep -Seconds 2
    Shot 'warship-bow-2'
    $fired = Eval "conquestNaval [$tx, $ty]"
    Check ($fired -eq 'true') "N: the naval guns fire on the coast ($fired)"
    Check ((Eval "conquestNaval [$tx, $ty]") -match 'reloading') 'N: then they reload'
    # The turrets train round on the target and fire turret by turret (owner: "make sure the canons can rotate and
    # fire"): a capture while they train, then a run of captures through the salvos for the flashes.
    # (from the target's side: the guns turn towards the camera)
    $null = Eval "conquestCamera [$($n[0]), $($n[1]), 180, 10, 200]"
    Start-Sleep -Seconds 4
    Shot 'warship-training'
    $deadline = [DateTime]::UtcNow.AddSeconds(40); $k = 0
    while ((LogCount 'Ship battery: turret \d fires') -lt 4 -and [DateTime]::UtcNow -lt $deadline) {
        if ((LogCount 'Ship battery: turret \d fires') -ge 1 -and $k -lt 16) { Shot ('warship-fire-' + $k); $k++ }
        Start-Sleep -Milliseconds 250
    }
    Shot 'warship-trained'
    Check ((LogCount 'Ship battery: turret \d fires') -ge 4) "N: the three turrets train on the target and fire twelve rounds ($(LogCount 'Ship battery: turret \d fires') salvos)"
    Start-Sleep -Seconds 12 # the last rounds in the air
    # Sunk by bombs.
    $null = Eval '_p = [conquestNavy select 1, conquestNavy select 2, 0]; "LaserGuidedBomb" createVehicle _p; "LaserGuidedBomb" createVehicle _p'
    Start-Sleep -Seconds 5
    Check ((LogCount 'WEST warship sunk') -ge 1) 'N: bombs sink it'
    Check ((Eval 'format ["%1", conquestNavy select 0]') -eq 'false') 'N: and it is gone'
    # A new one takes long to build (owner: "if it is destroyed construction for a new one will take a long time").
    $again = Eval 'conquestBuildWarship "OP_Battleship"'
    $left = [double](Eval 'format ["%1", conquestNavy select 5]')
    Check ($again -eq 'true' -and $left -gt 500) "N: a new warship is ordered and is being built ($again, $([Math]::Round($left)) s)"
}

Invoke-Run 'S-shipboard' {
    # The battleship as the player's (owner, 2026-10-28: "make that the gunship can be controlled by the player ... make
    # it that one can walk on deck"): a soldier takes the helm and drives her with the keys, third person; he steps out
    # onto the deck and walks on it.
    Check ((Eval 'conquestStart ["WEST", "soldier", "contacts", "noview", [], false, 0, [3000, 3000], 0, false, 0, 1, false, false, true]') -eq 'true') 'S: the war starts with warships'
    Start-Sleep -Seconds 8
    $n = [regex]::Matches((Eval 'format ["%1 %2", (conquestNavy select 1), (conquestNavy select 2)]'), '-?\d+') | ForEach-Object { [double]$_.Value }
    $null = Eval 'conqShip = conquestNavy select 3; true'
    Check ((Eval 'format ["%1", isNull conqShip]') -eq 'false') 'S: the AI commander ordered a warship and it is there'
    $null = Eval 'player moveInDriver conqShip; true'
    Start-Sleep -Seconds 2
    Check ((Eval 'format ["%1", driver conqShip == player]') -eq 'true') 'S: the player takes the helm'
    # (the camera on the ship: the soldier's own body stays where moveInDriver took him from)
    $null = Eval 'vehicle player switchCamera "EXTERNAL"; true'
    $from = Eval 'format ["%1 %2 %3", getPos conqShip select 0, getPos conqShip select 1, getDir conqShip]'
    $null = Send @{cmd = 'key'; sc = 26; hold = $true } # W: ahead
    Start-Sleep -Seconds 15
    Shot 'ship-helm'
    $null = Send @{cmd = 'key'; sc = 7; hold = $true } # D: to starboard
    Start-Sleep -Seconds 15
    $null = Send @{cmd = 'key_up'; sc = 7 }
    $null = Send @{cmd = 'key_up'; sc = 26 }
    Shot 'ship-helm-turn'
    $to = Eval 'format ["%1 %2 %3", getPos conqShip select 0, getPos conqShip select 1, getDir conqShip]'
    $a = $from -split ' ' | ForEach-Object { [double]$_ }; $b = $to -split ' ' | ForEach-Object { [double]$_ }
    $run = [Math]::Sqrt(($b[0] - $a[0]) * ($b[0] - $a[0]) + ($b[1] - $a[1]) * ($b[1] - $a[1]))
    $turn = [Math]::Abs((($b[2] - $a[2] + 540) % 360) - 180)
    Write-Output "PROBE helm: $from -> $to"
    Check ($run -gt 20) "S: she steams ahead under the player ($([Math]::Round($run)) m)"
    Check ($turn -gt 5) "S: and turns ($([Math]::Round($turn)) deg)"
    # Out onto the deck, and a walk along it
    $null = Eval 'player action ["getOut", conqShip]; true'
    Start-Sleep -Seconds 4
    $deck = Eval 'format ["%1 %2 %3", vehicle player == player, player distance conqShip, getPos player select 2]'
    Write-Output "PROBE on deck (out, from the ship's middle, height): $deck"
    $d = $deck -split ' '
    Check ($d[0] -eq 'true' -and [double]$d[1] -lt 80) "S: he steps out onto the deck ($deck)"
    Shot 'ship-deck'
    # a few steps her way (four seconds took a man stepped out beside the New Jersey's turret 2 over her side where
    # the bow narrows: there are no rails, and that is a fall, not a fault)
    $null = Eval 'player setDir getDir conqShip; true'
    $null = Send @{cmd = 'key'; sc = 26; hold = $true }
    Start-Sleep -Seconds 2
    $null = Send @{cmd = 'key_up'; sc = 26 }
    # then aft along her, and in toward her middle, into whatever stands there (owner, 2026-10-28: "when i walk on deck
    # i still glitch through it")
    $null = Eval 'player setDir ((getDir conqShip) + 180); true'
    $null = Send @{cmd = 'key'; sc = 26; hold = $true }
    Start-Sleep -Seconds 3
    $null = Send @{cmd = 'key_up'; sc = 26 }
    $null = Eval '_p = getPos player; _s = getPos conqShip; player setDir (((_s select 0) - (_p select 0)) atan2 ((_s select 1) - (_p select 1))); true'
    $null = Send @{cmd = 'key'; sc = 26; hold = $true }
    Start-Sleep -Seconds 2
    $null = Send @{cmd = 'key_up'; sc = 26 }
    Start-Sleep -Seconds 2
    $walk = Eval 'format ["%1 %2", player distance conqShip, alive player]'
    Write-Output "PROBE after the walk (from the ship's middle, alive): $walk"
    Check ([double]($walk -split ' ')[0] -lt 85 -and ($walk -split ' ')[1] -eq 'true') "S: and walks on it, still aboard ($walk)"
    # (the engine's own word: he left her deck at no point after stepping out -- the distance alone passed a man who
    # had walked off her side; the log reaches the file late, so give it a moment)
    Start-Sleep -Seconds 4
    $me = Eval 'format ["%1", name player]'
    $deckWords = @([regex]::Matches((Get-Content $script:log -Raw), "\($([regex]::Escape($me))\) (stands on|left) a boat deck") | ForEach-Object { $_.Groups[1].Value })
    Write-Output "PROBE deck words after stepping out: $($deckWords -join ', ')"
    Check ($deckWords.Count -gt 0 -and $deckWords[-1] -eq 'stands on') "S: stepped out of the helm he stays on her deck ($($deckWords -join ', '))"
    Shot 'ship-deck-walk'
}

Invoke-Run 'D-deckends' {
    # A soldier stands anywhere on the New Jersey's deck, not only within 25 m of her middle (the landscape's road
    # search reaches an object only that far from the cell it stands in: her helicopter sank through her helipad, 89 m
    # aft, until the ship looked at her own roadway).
    Check ((Eval 'conquestStart ["WEST", "soldier", "contacts", "noview", [], false, 0, [3000, 3000], 0, false, 0, 1, false, false, true]') -eq 'true') 'D: the war starts with warships'
    Start-Sleep -Seconds 8
    $null = Eval 'conqShip = conquestNavy select 3; true'
    Check ((Eval 'format ["%1", typeOf conqShip]') -match 'NewJersey') "D: WEST's warship is the New Jersey ($(Eval 'format ["%1", typeOf conqShip]'))"
    $me = Eval 'format ["%1", name player]'
    $spots = @()
    # (not her middle: that is inside her superstructure)
    # each with her deck's height over the sea there (content/default-packs/battleship/source/newjersey: the deck map)
    # [along her, deck over the sea, to starboard, facing (0 her way, 180 aft)]: -85 is beside her helicopter, which
    # stands on that spot; -60 steps into turret 3; -79 faces aft and walks into the helicopter's nose, -90 into her side
    foreach ($spot in @(@(60, 6.4, 0, 0), @(-70, 5.0, 0, 0), @(85, 7.1, 0, 0), @(-85, 5.4, 6, 0), @(-60, 5.0, 0, 0), @(-79, 5.3, 0, 180), @(-90, 5.4, 6, 270))) {
        $along = $spot[0]; $side = $spot[2]
        $null = Eval ('_s = getPos conqShip; _d = getDir conqShip; player setPos [(_s select 0) + ' + $along + ' * sin _d + ' + $side + ' * cos _d, (_s select 1) + ' + $along + ' * cos _d - ' + $side + ' * sin _d, ' + ($spot[1] + 0.5) + ']; player setDir (_d + ' + $spot[3] + '); true')
        # (setPos height is over the sea here; half a metre over her deck. Then a step forward: a man put somewhere and
        # left alone is not simulated until he moves, and hung in the air)
        Start-Sleep -Milliseconds 500
        $null = Send @{cmd = 'key'; sc = 26; hold = $true }
        Start-Sleep -Seconds 2
        $null = Send @{cmd = 'key_up'; sc = 26 }
        Start-Sleep -Seconds 3
        $at = Eval 'format ["%1 %2 %3", round (player distance conqShip), vehicle player == player, alive player]'
        $spots += , @($along, (Get-Date), $at)
        Shot ('deck-at-' + $along)
    }
    # (getPos height is over whatever surface the engine finds under him: 0 on her deck as in the sea. The engine's own
    # word is what counts: its last "stands on / left a boat deck" for him before each check, read once the log is
    # written out -- it reaches the file seconds late)
    Start-Sleep -Seconds 5
    $deck = [regex]::Matches((Get-Content $script:log -Raw), "\[(\d{4}-\d\d-\d\d \d\d:\d\d:\d\d\.\d+)\][^\r\n]*\($([regex]::Escape($me))\) (stands on|left) a boat deck")
    foreach ($spot in $spots) {
        $last = $null
        foreach ($m in $deck) { if ([DateTime]::Parse($m.Groups[1].Value) -lt $spot[1]) { $last = $m.Groups[2].Value } }
        Write-Output "PROBE deck at $($spot[0]) m (from her middle, on foot, alive): $($spot[2]), last said: $last"
        Check ($last -eq 'stands on' -and $spot[2] -match 'true true$') "D: he stands on her deck $($spot[0]) m from her middle ($($spot[2]))"
    }
}

Invoke-Run 'B-board' {
    # A swimmer climbs aboard the New Jersey from anywhere alongside (owner, 2026-10-28: "if i swim to the ship that i
    # can board it just no matter where i am near to the ship"): her deck stands 5-7 m over the sea, out of a boat's reach.
    Check ((Eval 'conquestStart ["WEST", "soldier", "contacts", "noview", [], false, 0, [3000, 3000], 0, false, 0, 1, false, false, true]') -eq 'true') 'B: the war starts with warships'
    Start-Sleep -Seconds 8
    $null = Eval 'conqShip = conquestNavy select 3; true'
    Check ((Eval 'format ["%1", typeOf conqShip]') -match 'NewJersey') "B: WEST's warship is the New Jersey"
    # [along her, to starboard (+) or port (-)]: amidships, by the bow, by the stern
    foreach ($spot in @(@(30, 16), @(80, -9), @(-90, 15))) {
        $null = Eval ('_s = getPos conqShip; _d = getDir conqShip; player setPos [(_s select 0) + ' + $spot[0] + ' * sin _d + ' + $spot[1] + ' * cos _d, (_s select 1) + ' + $spot[0] + ' * cos _d - ' + $spot[1] + ' * sin _d, 0]; player setDir (_d + 180); true')
        # a stroke along her side: a man put somewhere and left alone is not simulated (not swimming) until he moves
        Start-Sleep -Milliseconds 500
        $null = Send @{cmd = 'key'; sc = 26; hold = $true }
        Start-Sleep -Milliseconds 700
        $null = Send @{cmd = 'key_up'; sc = 26 }
        Start-Sleep -Seconds 3
        $before = LogCount 'climbed aboard'
        $null = Eval 'player action ["CLIMB ABOARD", conqShip]; true'
        Start-Sleep -Seconds 4
        $after = LogCount 'climbed aboard'
        $at = Eval 'format ["%1 %2", round (player distance conqShip), vehicle player == player]'
        Write-Output "PROBE climbed at $($spot[0]) m along, $($spot[1]) m out: $before -> $after, now $at m from her middle"
        Check ($after -gt $before) "B: he climbs aboard from the water $($spot[0]) m along her, $($spot[1]) m to the side ($at)"
        Shot ('board-' + $spot[0])
    }
}

Invoke-Run 'H-helmguns' {
    # At the New Jersey's helm the arrow keys lay her battery and Left Ctrl fires it, a marker showing where the rounds
    # fall (owner, 2026-10-28: "i would like with the arrow key as driver to control the canons and be able to shoot
    # manually, and indicator on the cursor shows where we shoot"); the arrows no longer steer her.
    Check ((Eval 'conquestStart ["WEST", "soldier", "contacts", "noview", [], false, 0, [3000, 3000], 0, false, 0, 1, false, false, true]') -eq 'true') 'H: the war starts with warships'
    Start-Sleep -Seconds 8
    $null = Eval 'conqShip = conquestNavy select 3; player moveInDriver conqShip; true'
    Start-Sleep -Seconds 2
    $null = Eval 'vehicle player switchCamera "EXTERNAL"; true'
    $dir0 = [double](Eval 'format ["%1", getDir conqShip]')
    $null = Send @{cmd = 'key'; sc = 79; hold = $true } # right arrow: the laying swings to starboard
    Start-Sleep -Seconds 4
    $null = Send @{cmd = 'key_up'; sc = 79 }
    $null = Send @{cmd = 'key'; sc = 82; hold = $true } # up arrow: farther
    Start-Sleep -Seconds 1
    $null = Send @{cmd = 'key_up'; sc = 82 }
    $dir1 = [double](Eval 'format ["%1", getDir conqShip]')
    $turned = [Math]::Abs((($dir1 - $dir0 + 540) % 360) - 180)
    Check ($turned -lt 3) "H: the arrows lay the guns, they do not steer her ($([Math]::Round($turned, 1)) deg)"
    foreach ($k in 1..5) { # the turrets train after the laying (12 deg/s): while they swing
        Start-Sleep -Milliseconds 1200
        Shot ('helm-guns-training-' + $k)
    }
    Start-Sleep -Seconds 6
    Shot 'helm-guns-laid'
    $before = LogCount 'the helm fires'
    foreach ($k in 1..3) {
        $null = Send @{cmd = 'key'; sc = 224 } # Left Ctrl: fire
        Start-Sleep -Seconds 1
    }
    Start-Sleep -Seconds 2
    $fired = (LogCount 'the helm fires') - $before
    Check ($fired -ge 2) "H: Left Ctrl fires the turrets that bear ($fired salvos)"
    Shot 'helm-guns-fire'
    Start-Sleep -Seconds 14
    Shot 'helm-guns-splash'
    # close up, a camera fixed on her (model space: [right, forward, up]): the forward turrets while the laying swings back across the bow
    # (owner, 2026-10-31: "moving the shipps canon glitches the nearest canon barrels"), and the flag on the main mast
    $null = Eval '_c = "camera" camCreate (conqShip modelToWorld [18, 30, 14]); _c camSetTarget (conqShip modelToWorld [0, 52, -8]); _c cameraEffect ["internal", "back"]; _c camCommit 0; opShipCam = _c; true'
    $null = Send @{cmd = 'key'; sc = 75; hold = $true } # left arrow: the laying swings back to port
    foreach ($k in 1..4) {
        Start-Sleep -Milliseconds 1500
        Shot ('turrets-training-' + $k)
    }
    $null = Send @{cmd = 'key_up'; sc = 75 }
    foreach ($view in @(@('side', '[12, -3.6, 26]'), @('aft', '[0, -18, 26]'), @('ahead', '[0, 10, 27]'))) {
        $null = Eval ('opShipCam camSetPos (conqShip modelToWorld ' + $view[1] + '); opShipCam camSetTarget (conqShip modelToWorld [-0.5, -3.6, 24.3]); opShipCam camCommit 0; true')
        Start-Sleep -Seconds 2
        Shot ('flag-' + $view[0])
    }
    $null = Eval 'opShipCam cameraEffect ["terminate", "back"]; camDestroy opShipCam; true'
}

foreach ($radarSide in @(@('WEST', 'R-radar-nj', 'NewJersey'), @('EAST', 'R-radar-kirov', 'Kirov'))) {
    Invoke-Run $radarSide[1] {
        # The battleships' radars turn (owner, 2026-10-31: "make it that the radar of both battleships are spinning"): the
        # camera held on her masts, three pictures 1.5 s apart, the antennas at a different bearing in each.
        Check ((Eval ('conquestStart ["' + $radarSide[0] + '", "commander", "contacts", "", [], false, 0, [3000, 3000], 0, false, 0, 1, false, false, true]')) -eq 'true') 'R: the war starts with warships'
        Start-Sleep -Seconds 10
        $null = Eval 'conqShip = conquestNavy select 3; true'
        Check ((Eval 'format ["%1", typeOf conqShip]') -match $radarSide[2]) "R: the warship is the $($radarSide[2])"
        $n = [regex]::Matches((Eval 'format ["%1 %2", round (getPos conqShip select 0), round (getPos conqShip select 1)]'), '-?\d+') | ForEach-Object { [double]$_.Value }
        $hd = [double](Eval 'format ["%1", getDir conqShip]')
        $null = Eval "conquestCamera [$($n[0]), $($n[1]), 170, 6, $($hd + 90)]"
        Start-Sleep -Seconds 3
        foreach ($k in 1..3) {
            Shot ('radar-' + $k)
            Start-Sleep -Milliseconds 1500
        }
        # her flag end on, from ahead and astern: its hoist on the mast, not beside it in the air (owner, 2026-10-31)
        $null = Eval "conquestCamera [$($n[0]), $($n[1]), 150, 8, $($hd + 180)]"
        Start-Sleep -Seconds 2
        Shot 'flag-ahead'
        $null = Eval "conquestCamera [$($n[0]), $($n[1]), 150, 8, $hd]"
        Start-Sleep -Seconds 2
        Shot 'flag-astern'
        # nearer (90 m), astern and abeam: the cloth itself, not a few pixels of it
        $null = Eval "conquestCamera [$($n[0]), $($n[1]), 90, 8, $hd]"
        Start-Sleep -Seconds 2
        Shot 'flag-astern-near'
        $null = Eval "conquestCamera [$($n[0]), $($n[1]), 90, 8, $($hd + 90)]"
        Start-Sleep -Seconds 2
        Shot 'flag-abeam-near'
    }
}

Invoke-Run 'K-kirov' {
    # EAST's warship, the Kirov (owner, 2026-10-28: the Soviet counterpart of the New Jersey): ordered by EAST's
    # commander, floating at her waterline, her guns training and firing.
    Check ((Eval 'conquestStart ["EAST", "commander", "contacts", "", [], false, 0, [3000, 3000], 0, false, 0, 1, false, false, true]') -eq 'true') 'K: the war starts with warships'
    Start-Sleep -Seconds 6
    Check ((LogCount 'EAST starts with its warship') -ge 1) "K: EAST starts with its warship"
    Start-Sleep -Seconds 4
    Check ((LogCount 'EAST warship on station off \S+ \(OP_Kirov\)') -ge 1) 'K: the Kirov is on station'
    $n = [regex]::Matches((Eval 'format ["%1 %2", (conquestNavy select 1), (conquestNavy select 2)]'), '-?\d+') | ForEach-Object { [double]$_.Value }
    $null = Eval 'conqShip = conquestNavy select 3; true'
    $hd = [double](Eval 'format ["%1", getDir conqShip]')
    foreach ($v in @(@('kirov', 260, 18, 30), @('kirov-close', 140, 8, 110), @('kirov-side', 170, 6, ($hd + 90)), @('kirov-bow', 150, 6, ($hd + 180)))) {
        $null = Eval "conquestCamera [$($n[0]), $($n[1]), $($v[1]), $($v[2]), $($v[3])]"
        Start-Sleep -Seconds 2
        Shot $v[0]
    }
    $hq = [regex]::Matches((Eval '_p = conquestPost 0; format ["%1 %2", round (_p select 0), round (_p select 1)]'), '-?\d+') | ForEach-Object { [double]$_.Value }
    $len = [Math]::Sqrt(($hq[0] - $n[0]) * ($hq[0] - $n[0]) + ($hq[1] - $n[1]) * ($hq[1] - $n[1]))
    $tx = [Math]::Round($n[0] + ($hq[0] - $n[0]) / $len * [Math]::Min(1500, $len)); $ty = [Math]::Round($n[1] + ($hq[1] - $n[1]) / $len * [Math]::Min(1500, $len))
    Check ((Eval "conquestNaval [$tx, $ty]") -eq 'true') 'K: her guns fire'
    $deadline = [DateTime]::UtcNow.AddSeconds(45)
    while ((LogCount 'Ship battery: turret \d fires') -lt 6 -and [DateTime]::UtcNow -lt $deadline) { Start-Sleep -Milliseconds 500 }
    Check ((LogCount 'Ship battery: turret \d fires') -ge 6) "K: both mounts train and fire the twelve rounds ($(LogCount 'Ship battery: turret \d fires') salvos)"
    $null = Eval "conquestCamera [$($n[0]), $($n[1]), 140, 8, $($hd + 180)]"
    Start-Sleep -Seconds 2
    Shot 'kirov-trained'
}

Invoke-Run 'W-storm' {
    # The warship in the strongest sea (owner, 2026-10-28: "if I set wind to the max, the big ship gets partially
    # submerged, and eventually destroyed; they should be able to take that kind of waves"). Run with
    # POSEIDON_WIND_OVERRIDE="30 90 0.6" (the weather tab's maximum) and, for the hits, CONQUEST_TEST_ARGS=
    # "--diag {out}/diag --diag-cats hit,death". The commander's warship rides it out for three minutes.
    Check ((Eval 'conquestStart ["WEST", "commander", "contacts", "", [], false, 0, [3000, 3000], 0, false, 0, 1, false, false, true]') -eq 'true') 'W: the war starts with warships'
    Start-Sleep -Seconds 8
    $null = Eval 'conqShip = conquestNavy select 3; true'
    Check ((Eval 'format ["%1", isNull conqShip]') -eq 'false') 'W: the warship is there'
    $n = [regex]::Matches((Eval 'format ["%1 %2", (conquestNavy select 1), (conquestNavy select 2)]'), '-?\d+') | ForEach-Object { [double]$_.Value }
    $worst = 0.0
    foreach ($k in 0..17) {
        Start-Sleep -Seconds 10
        $state = Eval 'format ["%1 %2 %3", getDammage conqShip, alive conqShip, getPos conqShip select 2]'
        Write-Output "PROBE storm t=$(($k + 1) * 10)s damage/alive/height: $state"
        $worst = [Math]::Max($worst, [double]($state -split ' ')[0])
        if ($k -eq 2 -or $k -eq 9 -or $k -eq 17) {
            $null = Eval "conquestCamera [$($n[0]), $($n[1]), 200, 8, $(30 + 70 * $k)]"
            Start-Sleep -Seconds 2
            Shot ('storm-' + (($k + 1) * 10))
        }
    }
    Check ($worst -lt 0.05) "W: no damage from the sea (worst $worst)"
    Check ((Eval 'format ["%1", alive conqShip]') -eq 'true') 'W: and she is afloat'
}

Invoke-Run 'V-voice' {
    # Push-to-talk orders (ConquestVoice.hpp), fed the words speech-to-text would give: the selected squad
    # (following it selects it) takes them; the commander wears an officer's uniform.
    Check ((Eval 'conquestStart ["WEST", "commander", "contacts", "", [], false, 0, [2000, 2000], 0, false, 0, 1]') -eq 'true') 'V: the war starts'
    Start-Sleep -Seconds 6
    Check ((LogCount "officer's uniform \(OfficerW\)") -ge 1) 'V: the commander wears an officer''s uniform'
    Check ((Eval 'conquestCamera [2, 40, 45]') -eq 'true') 'V: squad 2 selected'
    $before = LogCount 'commander: W2 '
    Check ((Eval 'conquestHeard "Bravo, move to Figari"') -eq 'true') 'V: "move to Figari" goes to the selected squad'
    Start-Sleep -Seconds 2
    Check ((LogCount 'commander: W2 ') -gt $before) 'V: and it moves out'
    Check ((Eval 'conquestHeard "hold your fire"') -eq 'true') 'V: "hold your fire" taken'
    Check ((Eval 'conquestHeard "Bravo, report"') -eq 'true') 'V: "report" answered'
    Check ((Eval 'conquestHeard "attack the big hill"') -eq 'true') 'V: an order without a town is asked about'
    # From a side, and a flank timed on the attack (ConquestRefereeApproach.inc); every order in conquest-orders.log.
    Check ((Eval 'conquestHeard "attack Figari from the north"') -eq 'true') 'V: "attack Figari from the north" taken'
    Check ((LogCount 'to attack Figari from the north') -ge 1) 'V: the squad goes round to the north first'
    Check ((Eval 'conquestCamera [3, 40, 45]') -eq 'true') 'V: squad 3 selected'
    Check ((Eval 'conquestHeard "flank Figari from the sides as soon as the attack from the north starts"') -eq 'true') 'V: a flank on the attack taken'
    Check ((LogCount 'to attack Figari from the north, on the flanks, when the attack starts') -ge 1) 'V: it goes round the flank and waits'
    Check ((LogCount 'report from') -ge 1) 'V: the squads report to the commander'
    # Small talk is answered by the model, not met with "say again, give us a town" (owner, 2026-10-28: "I was
    # asking how his day was and it just went with the script").
    Check ((Eval 'conquestHeard "Hey guys, how is your day going?"') -eq 'true') 'V: small talk taken'
    $orders = Get-Content (Join-Path $out 'user/conquest-orders.log') -Raw
    Check ($orders -match 'how is your day going\?"  -> not understood  -> talk: Mock') 'V: and the model answers it in its own words'
    Check ($orders -notmatch 'day going\?"  -> not understood  -> not understood') 'V: not the phrase parser''s "say again"'
    # The warship is talked to like any unit (owner, 2026-10-28: "why would the battleship be different?")
    Check ((Eval 'conquestSelectShip') -eq 'true') 'V: the warship selected'
    Check ((Eval 'conquestHeard "Captain, how is the sea today?"') -eq 'true') 'V: the warship hears small talk'
    Check ((Get-Content (Join-Path $out 'user/conquest-orders.log') -Raw) -match 'warship talk: Mock') 'V: and her captain answers it'
    # In first person a squad is called by its callsign, and does what it is told: "get down" (owner, 2026-10-28)
    $null = Eval 'conquestCommanderView false'
    Start-Sleep -Seconds 1
    Check ((Eval 'conquestHeard "Bravo, get down"') -eq 'true') 'V: in first person, Bravo called by its callsign'
    Check ((LogCount 'commander: Bravo style stance DOWN') -ge 1) 'V: and Bravo goes prone'
    Check ((Eval 'conquestHeard "how is everybody doing"') -eq 'false') 'V: words for no squad go to NPC chat'
    Start-Sleep -Seconds 2
    Shot 'voice-orders'
}

Invoke-Run 'R-reasoning' {
    # A thinking model that answers small talk with reasoning and no reply (owner, 2026-10-28: a free Nemotron spent
    # its 2500 tokens thinking, and the squad said its canned "say again"): asked again with reasoning off, the
    # squad answers in its own words (POSEIDON_MOCK_LLM=reasoning stands in, no network).
    Check ((Eval 'conquestStart ["WEST", "commander", "contacts", "", [], false, 0, [2000, 2000], 0, false, 0, 1]') -eq 'true') 'R: the war starts'
    Start-Sleep -Seconds 6
    Check ((Eval 'conquestCamera [2, 40, 45]') -eq 'true') 'R: squad 2 selected'
    Check ((Eval 'conquestHeard "Hey guys, how is your day so far?"') -eq 'true') 'R: small talk taken'
    Start-Sleep -Seconds 2
    $orders = Get-Content (Join-Path $out 'user/conquest-orders.log') -Raw
    Check ($orders -match 'asked again with reasoning off') 'R: the thinking answer is asked again'
    Check ($orders -match 'talk: Mock') 'R: and the squad answers in its own words'
    Check ($orders -notmatch 'Say again') 'R: never the canned order list'
}

Invoke-Run 'Q-stubborn' {
    # A model that thinks even with reasoning off and never answers (POSEIDON_MOCK_LLM=stubborn): the built-in
    # phrases take over (owner, 2026-10-28: "if the LLM does not work, the built-in AI should take over with the
    # standard commands"); an order is carried out and acknowledged as usual, small talk gets "the net is busy".
    Check ((Eval 'conquestStart ["WEST", "commander", "contacts", "", [], false, 0, [2000, 2000], 0, false, 0, 1]') -eq 'true') 'Q: the war starts'
    Start-Sleep -Seconds 6
    Check ((Eval 'conquestCamera [2, 40, 45]') -eq 'true') 'Q: squad 2 selected'
    $before = LogCount 'commander: W2 '
    Check ((Eval 'conquestHeard "Bravo, move to Figari"') -eq 'true') 'Q: an order taken'
    Start-Sleep -Seconds 2
    Check ((LogCount 'commander: W2 ') -gt $before) 'Q: the phrases carry it out though the model did not answer'
    $orders = Get-Content (Join-Path $out 'user/conquest-orders.log') -Raw
    Check ($orders -match 'phrases instead') 'Q: the model''s failure is logged'
    Check ($orders -match 'move Figari  -> done') 'Q: and the order is done'
}

Invoke-Run 'G-boats' {
    # Gun boats (ConquestRefereeBoats.inc): each side starts with one, crewed, in the water off its HQ.
    Check ((Eval 'conquestStart ["WEST", "commander", "contacts", "", [], false, 0, [2000, 2000], 0, false, 0, 1]') -eq 'true') 'G: the war starts'
    Start-Sleep -Seconds 8
    $line = [regex]::Match((Get-Content $script:log -Raw), 'WEST gun boat group (\d+) \((\d+) aboard\) in the water off [^
]* at (\d+) (\d+)')
    Check $line.Success "G: WEST has a gun boat off its HQ ($($line.Value))"
    Check ((LogCount 'EAST gun boat group') -ge 1) 'G: so has EAST'
    if ($line.Success) {
        $id = $line.Groups[1].Value
        Check ([int]$line.Groups[2].Value -ge 3) 'G: fully crewed'
        $aboard = Eval ('_l = leader (conquestSquadLeader ' + $id + '); format ["%1", count (crew vehicle (conquestSquadLeader ' + $id + '))]')
        Write-Output "PROBE crew in the boat: $aboard"
        Check ((Eval "conquestCamera [$id, 30, 20]") -eq 'true') 'G: the boat selected'
        Start-Sleep -Seconds 3
        Shot 'gunboat'
        # The commander sends it to a town: it goes to the water off it.
        Check ((Eval 'conquestHeard "move to Saint Pierre"') -eq 'true') 'G: ordered by voice to Saint Pierre'
        Start-Sleep -Seconds 2
        Check ((LogCount 'boat under way|boat: no water') -ge 1) 'G: the boat takes the order'
    }
}

Invoke-Run 'P-paradrop' {
    # The paradrop (ConquestRefereeParadrop.inc): ready at the very start (no support delay), a squad jumps over
    # the point, then the cooldown.
    Check ((Eval 'conquestStart ["WEST", "commander", "contacts", "", [], false, 0, [2000, 2000], 0, false, 300, 1]') -eq 'true') 'P: the war starts (5 min support delay)'
    Start-Sleep -Seconds 6
    $drop = Eval 'conquestParadrop [5600, 5300]'
    Check ($drop -eq 'true') "P: a paradrop at once, despite the support delay ($drop)"
    Check ((Eval 'conquestParadrop [5900, 5100]') -eq 'true') 'P: a second drop at once (two at the start)'
    Check ((Eval 'conquestParadrop [5600, 5300]') -match 'ready in') 'P: no third'
    $null = Eval 'conquestCamera [5600, 5300, 260, 20, 200]'
    Fast
    for ($i = 0; $i -lt 120 -and (LogCount 'paradrop: .* jump|paradrop lost') -lt 1; $i++) { Start-Sleep -Seconds 1 }
    Write-Output ('PROBE ' + [regex]::Match((Get-Content $script:log -Raw), 'paradrop: [^
]*|Paradrop lost[^
]*|paradrop could not[^
]*').Value)
    Normal
    Check ((LogCount 'paradrop: [\w-]+ jump') -ge 1) 'P: the squad jumps over the point'
    Fast
    for ($i = 0; $i -lt 60 -and (LogCount 'paradrop: [\w-]+ on the ground') -lt 1; $i++) { Start-Sleep -Seconds 1 }
    Normal
    $landed = [regex]::Match((Get-Content $script:log -Raw), 'paradrop: [\w-]+ on the ground, (\d+) men')
    Check ($landed.Success -and [int]$landed.Groups[1].Value -ge 7) "P: the squad lands under its canopies, alive ($($landed.Value))"
    Start-Sleep -Seconds 2
    Shot 'paradrop-chutes'
    Start-Sleep -Seconds 25
    $null = Eval 'conquestCamera [5600, 5300, 60, 30, 200]'
    Start-Sleep -Seconds 3
    Shot 'paradrop-landed'
    Check ((Eval 'conquestParadrop [5600, 5300]') -match 'ready in') 'P: then the cooldown'
    # (both drops called at once take off side by side: on one pad the two helicopters destroyed each other in the owner's game as EAST)
    Check ((LogCount 'WEST paradrop: [\w-]+ jump') -ge 2 -and (LogCount 'WEST paradrop lost') -eq 0) "P: both drops called at once jump ($(LogCount 'WEST paradrop: [\w-]+ jump') jumped, $(LogCount 'WEST paradrop lost') lost)"
    Check ((LogCount 'EAST paradrop on') -ge 2) 'P: the AI uses both of its drops at the start'
}

Invoke-Run 'K-aibuild' {
    # The AI commander rebuilds what it needs to deploy (ConquestRefereeBuild.inc AiBuildStructures): WEST (the AI
    # here) loses its HQ's motor pool and helipad; it queues them again.
    Check ((Eval 'conquestStart ["EAST", "commander", "contacts", "", [], false, 0, [2000, 2000], 0, false, 0, 1]') -eq 'true') 'K: the war starts'
    Start-Sleep -Seconds 6
    $null = Eval '{if (_x select 0 != 17 && (_x select 1 == 1 || _x select 1 == 2)) then {(nearestObjects [[_x select 2, _x select 3, 0], ["Shed", "HeliH"], 30]) select 0 setDammage 1}} forEach conquestStructures'
    $null = Eval '{if (_x select 0 != 17 && _x select 1 == 1) then {(nearestObject [[_x select 2, _x select 3, 0], "Shed"]) setDammage 1}; if (_x select 0 != 17 && _x select 1 == 2) then {(nearestObject [[_x select 2, _x select 3, 0], "HeliH"]) setDammage 1}} forEach conquestStructures'
    Fast
    $deadline = [DateTime]::UtcNow.AddSeconds(40)
    while ((LogCount 'WEST builds a Motor pool') -lt 1 -and [DateTime]::UtcNow -lt $deadline) { Start-Sleep -Seconds 1 }
    Normal
    Check ((LogCount 'WEST builds a Motor pool') -ge 1) 'K: the AI rebuilds its motor pool (tanks)'
    Fast
    $deadline = [DateTime]::UtcNow.AddSeconds(60)
    while ((LogCount 'WEST builds a Helipad') -lt 1 -and [DateTime]::UtcNow -lt $deadline) { Start-Sleep -Seconds 1 }
    Normal
    Check ((LogCount 'WEST builds a Helipad') -ge 1) 'K: and its helipad (helicopters)'
}

Invoke-Run 'Z-sides' {
    # A probe for the owner (2026-10-31: "in the russian base there is a us soldier spawning"): every man standing
    # within 80 m of a base's structures, by base, class and side, through the first minutes of a war.
    foreach ($me in @($(if ($env:PROBE_SIDE) { $env:PROBE_SIDE } else { 'EAST' }))) {
        $null = Eval "conquestStart [""$me"", ""commander"", ""contacts"", """", [], false, 0, [2000, 2000], 0, false, 0, 1, false, false, true]"
        foreach ($t in 8, 40, 90, 160) {
            Fast
            Start-Sleep -Seconds ([Math]::Max(1, [int]($t / 8)))
            Normal
            $men = Eval '_r = []; {_b = _x select 0; {_e = format ["%1 %2 %3 captive=%4 player=%5", _b, typeOf _x, side _x, captive _x, _x == player]; if (!(_e in _r)) then {_r set [count _r, _e]}} forEach (nearestObjects [[_x select 2, _x select 3, 0], ["Man"], 80])} forEach conquestStructures; format ["%1", _r]'
            Write-Output "PROBE $me t$t men at bases: $men"
            # The command tent itself (2026-11-02: the US rifleman the mission starts the player in stood there, an AI).
            $tent = Eval '_r = []; {_r set [count _r, format ["%1 %2 alive=%3 captive=%4 player=%5 %6m", typeOf _x, side _x, alive _x, captive _x, _x == player, round (_x distance player)]]} forEach (nearestObjects [getPos player, ["Man"], 40]); format ["%1", _r]'
            Write-Output "PROBE $me t$t men by the player: $tent"
        }
        Shot "sides-$me"
    }
}

Invoke-Run 'Z-navyeast' {
    # A probe for the owner: EAST's battleship (OP_Battleship_SU) and the Soviet flag at its masthead.
    $null = Eval 'conquestStart ["EAST", "commander", "contacts", "", [], false, 0, [3000, 3000], 0, false, 0, 1, false, false, true]'
    Start-Sleep -Seconds 20
    $n = [regex]::Matches((Eval 'format ["%1 %2", (conquestNavy select 1), (conquestNavy select 2)]'), '-?\d+') | ForEach-Object { [double]$_.Value }
    Write-Output ("PROBE EAST warship at " + ($n -join ', ') + " " + (Eval '_s = (nearestObjects [[(conquestNavy select 1), (conquestNavy select 2), 0], ["Ship"], 120]) select 0; typeOf _s'))
    if ($n.Count -ge 2) {
        $null = Eval "conquestCamera [$($n[0]), $($n[1]), 90, 12, 60]"
        Start-Sleep -Seconds 3
        Shot 'warship-east'
        $null = Eval "conquestCamera [$($n[0]), $($n[1]), 45, 25, 200]"
        Start-Sleep -Seconds 3
        Shot 'warship-east-mast'
    }
}

Invoke-Run 'W-warship' {
    # The warship's helicopter as a squad of its own (ConquestRefereeShipHeli.inc): crewed on the deck, it flies where
    # it is sent, and "fall back" brings it home to the deck.
    Check ((Eval 'conquestStart ["WEST", "commander", "contacts", "", [], false, 0, [3000, 3000], 0, false, 0, 1, false, false, true]') -eq 'true') 'W: the war starts with warships'
    Start-Sleep -Seconds 6
    Start-Sleep -Seconds 20
    $line = [regex]::Match((Get-Content $script:log -Raw), "WEST the warship's helicopter is group (\d+)")
    Check $line.Success "W: the helicopter has a crew of its own ($($line.Value))"
    if ($line.Success) {
        $id = $line.Groups[1].Value
        Check ((Eval "conquestCamera [$id, 60, 30]") -eq 'true') 'W: the helicopter selected'
        Check ((Eval 'conquestHeard "move to Chotain"') -eq 'true') 'W: ordered inland'
        Fast
        Start-Sleep -Seconds 20
        Normal
        $far = [double](Eval ('_h = vehicle (conquestSquadLeader ' + $id + '); _s = [conquestNavy select 1, conquestNavy select 2, 0]; format ["%1", round (_h distance _s)]'))
        Check ($far -gt 300) "W: it flew off the ship ($far m)"
        Shot 'shipheli-away'
        Check ((Eval 'conquestHeard "fall back"') -eq 'true') 'W: called home'
        Fast
        for ($i = 0; $i -lt 120 -and (LogCount "back on the warship's deck") -lt 1; $i++) { Start-Sleep -Seconds 1 }
        Normal
        $back = Eval ('_h = vehicle (conquestSquadLeader ' + $id + '); format ["%1 %2", round (_h distance (conquestNavy select 3)), round (getPos _h select 2)]')
        Write-Output "PROBE helicopter from the ship, height: $back"
        Check ((LogCount "back on the warship's deck") -ge 1) 'W: it lands on the deck again'
        $n = [regex]::Matches((Eval 'format ["%1 %2", (conquestNavy select 1), (conquestNavy select 2)]'), '-?\d+') | ForEach-Object { [double]$_.Value }
        if ($n.Count -ge 2) { $null = Eval "conquestCamera [$($n[0]), $($n[1]), 120, 20, 30]"; Start-Sleep -Seconds 3; Shot 'shipheli-home' }
    }
}

Invoke-Run 'Z-follow' {
    # A probe for the owner (2026-11-02: "if i select a plane, it does not really follow with the camera that
    # plane"): the warship's helicopter selected and sent inland; how far the view's centre is from it, each second.
    $null = Eval 'conquestStart ["WEST", "commander", "contacts", "", [], false, 0, [3000, 3000], 0, false, 0, 1, false, false, true]'
    Start-Sleep -Seconds 26
    $line = [regex]::Match((Get-Content $script:log -Raw), "WEST the warship's helicopter is group (\d+)")
    if ($line.Success) {
        $id = $line.Groups[1].Value
        $null = Eval "conquestCamera [$id, 60, 30]"
        $null = Eval 'conquestHeard "move to Chotain"'
        for ($t = 0; $t -lt 40; $t++) {
            Start-Sleep -Seconds 1
            $e = Eval ('_h = vehicle (conquestSquadLeader ' + $id + '); _c = conquestCameraState; format ["%1 %2 %3 %4 %5", round ([_c select 0, _c select 1, 0] distance [getPos _h select 0, getPos _h select 1, 0]), round (speed _h), round (getPos _h select 2), round (_c select 2), typeOf _h]')
            Write-Output "PROBE follow t$t focus-to-heli speed height distance type: $e"
            if ($t -eq 15 -or $t -eq 35) { Shot "follow-t$t" }
        }
    }
}

Invoke-Run 'Z-follow-plane' {
    # The plane's card follows the plane (owner, 2026-11-02, on 20eee175a: "also camera is not yet following the plane";
    # the card only moved the view to where it was): air cover called, the card pressed, the view's centre to the plane.
    $null = Eval 'conquestStart ["WEST", "commander", "contacts", "", [], false, 0, [3000, 3000], 0, false, 0, 1, false, false, true]'
    Start-Sleep -Seconds 6
    Write-Output ("PROBE air cover: " + (Eval 'conquestAirCover [5300, 5400]'))
    $on = 'false'
    for ($i = 0; $i -lt 90 -and $on -ne 'true'; $i++) { Start-Sleep -Seconds 1; $on = Eval 'conquestCamera [-1, 120, 20]' }
    Check ($on -eq 'true') 'Z: the plane card follows the plane'
    for ($t = 0; $t -lt 40; $t++) {
        Start-Sleep -Seconds 1
        $e = Eval '_c = conquestCameraState; _p = (nearestObjects [[_c select 0, _c select 1, 0], ["Plane"], 3000]) select 0; format ["%1 %2 %3 %4", round ([_c select 0, _c select 1, 0] distance [getPos _p select 0, getPos _p select 1, 0]), round (speed _p), round (getPos _p select 2), typeOf _p]'
        Write-Output "PROBE plane t$t focus-to-plane speed height type: $e"
        if ($t -eq 10 -or $t -eq 30) { Shot "follow-plane-t$t" }
    }
}

Invoke-Run 'Z-follow-taxi' {
    # The same, for a squad picked on foot that then boards its helicopter (Bravo asks for one at the start).
    $null = Eval 'conquestStart ["WEST", "commander", "contacts", "", [], false, 0, [3000, 3000], 0, false, 0, 1, false, false, true]'
    Start-Sleep -Seconds 3
    $id = [regex]::Match((Get-Content $script:log -Raw), "WEST group (\d+): attack").Groups[1].Value
    $taxi = [regex]::Match((Get-Content $script:log -Raw), "WEST (\w+) asks for a helicopter")
    Write-Output "PROBE taxi: $($taxi.Value)"
    $null = Eval 'conquestCamera [2, 60, 30]'
    for ($t = 0; $t -lt 60; $t++) {
        Start-Sleep -Seconds 1
        $e = Eval ('_l = conquestSquadLeader 2; _v = vehicle _l; _c = conquestCameraState; format ["%1 %2 %3 %4 %5", round ([_c select 0, _c select 1, 0] distance [getPos _v select 0, getPos _v select 1, 0]), round (speed _v), round (getPos _v select 2), typeOf _v, _c select 3]')
        Write-Output "PROBE taxi t$t focus-to-vehicle speed height type focused: $e"
        if ($t -eq 45) { Shot 'follow-taxi' }
    }
}

Invoke-Run 'W-attack' {
    # The warship ordered like a unit (owner, 2026-10-28: "if I select the battleship why can I not set it to attack a
    # place"): a town beyond her guns' reach, she sails into reach and fires; by voice with her selected.
    Check ((Eval 'conquestStart ["WEST", "commander", "contacts", "", [], false, 0, [3000, 3000], 0, false, 0, 1, false, false, true]') -eq 'true') 'WA: the war starts with warships'
    Start-Sleep -Seconds 6
    Start-Sleep -Seconds 10
    $n = [regex]::Matches((Eval 'format ["%1 %2", (conquestNavy select 1), (conquestNavy select 2)]'), '-?\d+') | ForEach-Object { [double]$_.Value }
    $target = $null
    for ($o = 0; $o -lt 30 -and !$target; $o++) {
        $p = [regex]::Matches((Eval "_p = conquestPost $o; format [""%1 %2"", round (_p select 0), round (_p select 1)]"), '-?\d+') | ForEach-Object { [double]$_.Value }
        if ($p.Count -lt 2) { continue }
        $d = [Math]::Sqrt(($p[0] - $n[0]) * ($p[0] - $n[0]) + ($p[1] - $n[1]) * ($p[1] - $n[1]))
        if ($d -gt 4000 -and $d -lt 7000) { $target = $p; Write-Output "PROBE target post $o at $($p -join ' '), $([Math]::Round($d)) m from her" }
    }
    Check ($null -ne $target) 'WA: a town 4-7 km from her'
    if ($target) {
        $r = Eval "conquestNavalAttack [$($target[0]), $($target[1])]"
        Check ($r -eq 'true') "WA: ordered to attack it, out of reach ($r)"
        Check ((LogCount 'warship sails to attack') -ge 1) 'WA: she sails into reach first'
        Fast
        $deadline = [DateTime]::UtcNow.AddSeconds(150)
        while ((LogCount 'in reach of its target: guns firing') -lt 1 -and [DateTime]::UtcNow -lt $deadline) { Start-Sleep -Seconds 2 }
        Normal
        Check ((LogCount 'in reach of its target: guns firing') -ge 1) 'WA: and her guns fire once in reach'
        $m = [regex]::Matches((Eval 'format ["%1 %2", (conquestNavy select 1), (conquestNavy select 2)]'), '-?\d+') | ForEach-Object { [double]$_.Value }
        $d = [Math]::Sqrt(($target[0] - $m[0]) * ($target[0] - $m[0]) + ($target[1] - $m[1]) * ($target[1] - $m[1]))
        Write-Output "PROBE she fired from $([Math]::Round($d)) m"
        Shot 'warship-attack'
    }
    # By voice, with her selected: she answers, and the radio is on screen.
    Check ((Eval 'conquestSelectShip') -eq 'true') 'WA: the warship selected'
    $before = (LogCount 'warship sails to attack') + (LogCount 'naval barrage on')
    Check ((Eval 'conquestHeard "attack Regina"') -eq 'true') 'WA: told by voice to attack Regina'
    Start-Sleep -Seconds 2
    $radio = Eval 'conquestRadio'
    Write-Output "PROBE radio on screen: $radio"
    Check (((LogCount 'warship sails to attack') + (LogCount 'naval barrage on')) -gt $before -or $radio -match 'target noted') 'WA: and she takes it'
    Check ($radio -match 'HQ:') 'WA: the radio is on screen'
    Shot 'radio-feed'
}

Invoke-Run 'T-takecontrol' {
    # Taken over mid-walk, a soldier stands still until the player moves him (owner, 2026-10-28: "any unit I select
    # and take control of keeps walking and I cannot make it stop").
    Check ((Eval 'conquestStart ["WEST", "commander", "contacts", "", [], false, 0, [2000, 2000], 0, false, 0, 1]') -eq 'true') 'T: the war starts'
    Start-Sleep -Seconds 8
    $null = Eval 'conquestOrder [[2], 6500, 6500, true]'
    Start-Sleep -Seconds 6
    $took = Eval 'conquestTakeControl 2'
    Check ($took -eq 'true') "T: took control of squad 2's leader ($took)"
    Start-Sleep -Seconds 2
    $a = [regex]::Matches((Eval 'format ["%1 %2", round ((getPos player) select 0), round ((getPos player) select 1)]'), '-?\d+') | ForEach-Object { [double]$_.Value }
    Start-Sleep -Seconds 8
    $b = [regex]::Matches((Eval 'format ["%1 %2", round ((getPos player) select 0), round ((getPos player) select 1)]'), '-?\d+') | ForEach-Object { [double]$_.Value }
    if ($a.Count -ge 2 -and $b.Count -ge 2) {
        $moved = [Math]::Sqrt(($b[0] - $a[0]) * ($b[0] - $a[0]) + ($b[1] - $a[1]) * ($b[1] - $a[1]))
        Write-Output "PROBE moved with no input: $moved m"
        Check ($moved -lt 3) "T: he stands still with no input ($moved m in 8 s)"
    }
}

Invoke-Run 'T-leave' {
    # Left again, a soldier goes back under the AI (owner, 2026-11-04: "every soldier i once took control in conquest
    # mode will no longer be ai driven once i leave its control"). Squad 2 starts the war attacking Figari; its leader
    # is taken and left at once (PROBE_NOTAKE=1: never taken, the control arm), then watched for 40 s.
    Check ((Eval 'conquestStart ["WEST", "commander", "contacts", "", [], false, 0, [2000, 2000], 0, false, 0, 1]') -eq 'true') 'T: the war starts'
    Start-Sleep -Seconds 6
    if ($env:PROBE_NOTAKE) {
        $null = Eval 'conquestLeftMan = conquestSquadLeader 2'
    } else {
        Check ((Eval 'conquestTakeControl 2') -eq 'true') 'T: took control of squad 2''s leader'
        Start-Sleep -Seconds 2
        $mark = (Get-Content $script:log).Count
        $null = Eval 'conquestLeftMan = player; conquestCommanderView true'
        Start-Sleep -Seconds 1
        Check ((Eval 'format ["%1", player != conquestLeftMan]') -eq 'true') 'T: back in the commander''s body'
    }
    $start = Eval 'format ["%1 %2", (getPos conquestLeftMan) select 0, (getPos conquestLeftMan) select 1]'
    $p0 = [regex]::Matches($start, '-?\d+(\.\d+)?') | ForEach-Object { [double]$_.Value }
    for ($t = 10; $t -le 120; $t += 10) {
        Start-Sleep -Seconds 10
        $now = Eval 'format ["%1 %2 %3 %4", (getPos conquestLeftMan) select 0, (getPos conquestLeftMan) select 1, vehicle conquestLeftMan == conquestLeftMan, (conquestSquadLeader 2) == conquestLeftMan]'
        $p = [regex]::Matches($now, '-?\d+(\.\d+)?') | ForEach-Object { [double]$_.Value }
        $d = [Math]::Round([Math]::Sqrt(($p[0] - $p0[0]) * ($p[0] - $p0[0]) + ($p[1] - $p0[1]) * ($p[1] - $p0[1])), 1)
        Write-Output "PROBE t$t the left soldier is $d m from where he was left ($now)"
        Write-Output ("PROBE t$t helicopters near: " + (Eval '_r = []; {_r set [count _r, format ["%1 at %2 %3 h%4 v%5 driver=%6 inside=%7 nearest man %8 at %9 m", typeOf _x, round ((getPos _x) select 0), round ((getPos _x) select 1), round ((getPos _x) select 2), round (speed _x), alive driver _x, count crew _x, typeOf ((nearestObjects [_x, ["Man"], 60]) select 0), round (_x distance ((nearestObjects [_x, ["Man"], 60]) select 0))]]} forEach (nearestObjects [getPos conquestLeftMan, ["Helicopter"], 4000]); format ["%1", _r]'))
        if ($t -eq 10) { $null = Eval 'conquestMates0 = []; {conquestMates0 set [count conquestMates0, getPos _x]} forEach units group conquestLeftMan' }
        if ($t -eq 20 -and $env:PROBE_DOMOVE) { Write-Output ("PROBE doMove 40 m east: " + (Eval '_p = getPos conquestLeftMan; conquestLeftMan doMove [(_p select 0) + 40, _p select 1, 0]; "sent"')) }
        else { Write-Output ("PROBE t$t squad-mates moved (m): " + (Eval '_r = []; _i = 0; {if (_i < count conquestMates0) then {_r set [count _r, round ((getPos _x) distance (conquestMates0 select _i))]}; _i = _i + 1} forEach units group conquestLeftMan; format ["%1", _r]')) }
    }
    # Back under the AI: his squad is given a task again (an attack, a hold, a helicopter it waits for) or he walks.
    $after = (Get-Content $script:log | Select-Object -Skip ([int]$mark)) -join "`n"
    $tasked = $after -match 'Conquest: WEST (group 2:|Bravo asks for a helicopter|Bravo aboard)'
    Write-Output ("PROBE squad 2 after leaving: " + ((([regex]::Matches($after, 'Conquest: WEST (group 2:|Bravo)[^
]*')) | ForEach-Object { $_.Value }) -join ' | '))
    Write-Output "PROBE after leaving, squad 2 tasked again: $tasked"
    if (-not $env:PROBE_NOTAKE) { Check ($tasked -or $d -gt 15) "T: the left soldier's squad is under the AI again (tasked: $tasked, $d m)" }
}

Invoke-Run 'I-island' {
    # A squad on an island sent to a town across the water asks for a helicopter, with or without a truck there
    # (owner, 2026-10-28: "they get in, they get out, they try to swim to land").
    Check ((Eval 'conquestStart ["WEST", "commander", "contacts", "", [], false, 0, [3000, 3000], 0, false, 0, 1]') -eq 'true') 'I: the war starts'
    Start-Sleep -Seconds 8
    $isle = [regex]::Match((Get-Content $script:log -Raw), 'Isle off Morton \((\d+) (\d+)\)')
    Check $isle.Success "I: an island off Morton ($($isle.Value))"
    if ($isle.Success) {
        $ix = $isle.Groups[1].Value; $iy = $isle.Groups[2].Value
        $null = Eval "{_x setPos [$ix + (random 16), $iy + (random 16), 0]} forEach units (group (conquestSquadLeader 2)); true"
        Start-Sleep -Seconds 2
        $null = Eval 'conquestOrder [[2], 6967, 2532]'
        Fast
        for ($i = 0; $i -lt 90 -and (LogCount 'WEST \S+ asks for a helicopter') -lt 1; $i++) { Start-Sleep -Seconds 1 }
        Normal
        Check ((LogCount 'WEST \S+ asks for a helicopter') -ge 1) 'I: it asks for a helicopter off the island'
        Check ((LogCount 'took a truck at Isle') -eq 0) 'I: nobody is given a truck on an island'
    }
}

Invoke-Run 'U-supply' {
    # The commander's supply policy (owner, 2026-10-28: "an option so that the commander can decide if supplies should
    # remain at the HQ"): kept at the HQ, no truck loads by itself; let go, they run again.
    Check ((Eval 'conquestStart ["WEST", "commander", "contacts", "", [], false, 0, [3000, 3000], 0, false, 0, 1]') -eq 'true') 'U: the war starts'
    Start-Sleep -Seconds 6
    Check ((Eval 'conquestSupplyMode 1') -eq '1') 'U: supplies kept at the HQ'
    Fast
    $deadline = [DateTime]::UtcNow.AddSeconds(150) # a town is taken and wants supplies
    while ((LogCount 'WEST captured') -lt 1 -and [DateTime]::UtcNow -lt $deadline) { Start-Sleep -Seconds 2 }
    Start-Sleep -Seconds 40
    Normal
    Check ((LogCount 'WEST captured') -ge 1) "U: WEST holds a town ($(LogCount 'WEST captured'))"
    Check ((LogCount 'WEST supply truck \S+ takes') -eq 0) 'U: and no truck takes the HQ''s supplies by itself'
    Check ((Eval 'conquestSupplyMode 0') -eq '0') 'U: the trucks decide again'
    Fast
    $deadline = [DateTime]::UtcNow.AddSeconds(90)
    while ((LogCount 'WEST supply truck \S+ takes') -lt 1 -and [DateTime]::UtcNow -lt $deadline) { Start-Sleep -Seconds 2 }
    Normal
    Check ((LogCount 'WEST supply truck \S+ takes') -ge 1) 'U: and a truck runs supplies out'
}

Invoke-Run 'X-leader' {
    # The tester's report, 2026-10-31, as a squad leader: the map click is the game's own when no war squad is
    # selected; HQ sends a boat or a helicopter on request; the war score and its drain are said at the start.
    Check ((Eval 'conquestStart ["WEST", "soldier", "contacts", "noview"]') -eq 'true') 'X: the war starts, the player a soldier'
    Start-Sleep -Seconds 12
    Check ((LogCount 'war score \d+ each, drain for towns behind: \w+') -eq 1) "X: the war score and its drain are set ($([regex]::Match((Get-Content $script:log -Raw), 'war score [^\r\n]*').Value))"
    $p = [regex]::Matches((Eval 'format ["%1 %2", round ((getPos player) select 0), round ((getPos player) select 1)]'), '-?\d+') | ForEach-Object { [double]$_.Value }
    Check ((Eval "conquestMapClick [[$($p[0] + 300), $($p[1]), 0], false, false]") -eq 'false') 'X: a map click with no war squad selected is the game''s own'
    # A boat: by the gun boat off the HQ, where there is water
    $boat = [regex]::Match((Get-Content $script:log -Raw), 'WEST gun boat group \d+ \(\d+ aboard\) in the water off \S+ at (\d+) (\d+)')
    if ($boat.Success) {
        $null = Eval "player setPos [$($boat.Groups[1].Value) + 40, $($boat.Groups[2].Value), 0]; true"
        Start-Sleep -Seconds 1
        $answer = Eval 'conquestHqSupport ["", "boat"]'
        Write-Output "PROBE boat: $answer"
        Check ($answer -match 'boat is waiting') "X: HQ sends a boat ($answer)"
    }
    $null = Eval '_p = conquestPost 0; player setPos [(_p select 0) + 20, (_p select 1) + 20, 0]; true' # back on land, by the HQ
    Start-Sleep -Seconds 2
    $answer = Eval 'conquestHqSupport ["Figari", "helicopter"]'
    Write-Output "PROBE helicopter: $answer"
    Check ($answer -match 'on its way') "X: HQ sends a helicopter for the squad ($answer)"
    Check ((LogCount 'asks for a helicopter') -ge 1) 'X: the taxi flies out'
}

Invoke-Run 'J-jump' {
    # A tester (2026-10-31): "jump works in the editor, not in Conquest; Space conflicts with weapon change". Real
    # keys through the harness: Space on foot lifts the soldier; Right Ctrl switches his weapon.
    Check ((Eval 'conquestStart ["WEST", "soldier", "contacts", "noview"]') -eq 'true') 'J: the war starts, the player a soldier'
    Start-Sleep -Seconds 12
    Write-Output ("PROBE player: " + (Eval 'format ["%1 in %2, %3", typeOf player, typeOf vehicle player, leader group player == player]'))
    $null = Eval 'conqJumpTop = 0; true'
    $null = Send @{cmd = 'key'; sc = 44; hold = $true }   # Space
    $top = 0.0
    for ($i = 0; $i -lt 12; $i++) {
        $h = [double](Eval 'format ["%1", (getPos player) select 2]')
        if ($h -gt $top) { $top = $h }
        Start-Sleep -Milliseconds 80
    }
    $null = Send @{cmd = 'key_up'; sc = 44 }
    Write-Output "PROBE jump top: $top m"
    Check ($top -gt 0.25) "J: Space lifts the soldier ($top m)"
    $w0 = Eval 'format ["%1", currentWeapon player]'
    $null = Send @{cmd = 'key'; sc = 228; hold = $true }  # Right Ctrl
    Start-Sleep -Milliseconds 300
    $null = Send @{cmd = 'key_up'; sc = 228 }
    Start-Sleep -Seconds 2
    $w1 = Eval 'format ["%1", currentWeapon player]'
    Write-Output "PROBE weapon: $w0 -> $w1"
    # G is the compass: no grenade leaves (tester: "pressing G throws a grenade instead of showing the compass")
    $m0 = [int](Eval 'format ["%1", count magazines player]')
    $null = Send @{cmd = 'key'; sc = 10; hold = $true }   # G
    Start-Sleep -Milliseconds 600
    $null = Send @{cmd = 'key_up'; sc = 10 }
    Start-Sleep -Seconds 3
    $m1 = [int](Eval 'format ["%1", count magazines player]')
    Write-Output "PROBE magazines before and after G: $m0 -> $m1"
    Check ($m1 -eq $m0) "J: G throws nothing ($m0 -> $m1 magazines)"
    # The watch, held up (tester: "the watch is missing its clock dial texture"): a picture of it
    $null = Send @{cmd = 'key'; sc = 23; hold = $true }   # T
    Start-Sleep -Seconds 2
    Shot 'watch-held'
    $null = Send @{cmd = 'key_up'; sc = 23 }
}

Invoke-Run 'Z-sail' {
    # A probe: the warship sent to open water all round the island (owner, 2026-10-28: "no way there over open
    # waters, which makes no sense"); every point she refuses, and why.
    Check ((Eval 'conquestStart ["WEST", "commander", "contacts", "", [], false, 0, [3000, 3000], 0, false, 0, 1, false, false, true]') -eq 'true') 'ZS: the war starts with warships'
    Start-Sleep -Seconds 12
    $ok = 0; $bad = 0
    foreach ($p in @(@(1500, 1500), @(6400, 600), @(11300, 1500), @(12200, 6400), @(11300, 11300), @(6400, 12200), @(1500, 11300), @(600, 6400), @(3000, 2500), @(9000, 2000))) {
        $r = Eval "conquestSail [$($p[0]), $($p[1])]"
        Write-Output "PROBE sail to $($p[0]) $($p[1]): $r"
        if ($r -eq 'true') { $ok++ } else { $bad++ }
    }
    Write-Output "PROBE $ok accepted, $bad refused"
}

Invoke-Run 'Z-rifle' {
    # A probe for the owner: the M16A2 of @OP_Rifles in a soldier's hands -- outside, first person, and through its iron
    # sights (V, the optics key) (owner, 2026-10-31: "can we replace the standard riffle in ofp with a better one").
    $null = Eval 'conquestStart ["WEST", "soldier", "contacts", "noview", [], false, 0, [2000, 2000], 0, false, 0, 1]'
    Start-Sleep -Seconds 8
    Write-Output ("PROBE weapon " + (Eval 'format ["%1", primaryWeapon player]'))
    $null = Eval 'player switchCamera "EXTERNAL"; true'
    Start-Sleep -Seconds 2
    Shot 'rifle-outside'
    $null = Eval 'player selectWeapon "M16"; player switchCamera "INTERNAL"; true' # (not the binoculars)
    Start-Sleep -Seconds 2
    Shot 'rifle-first-person'
    $null = Send @{cmd = 'key'; sc = 25 } # V: optics
    Start-Sleep -Seconds 2
    Shot 'rifle-sights'
    foreach ($k in 1..3) { # he breathes: the sight picture drifts a little from one to the next (owner, 2026-10-31)
        Start-Sleep -Milliseconds 700
        Shot ('rifle-sights-breath-' + $k)
    }
    $null = Send @{cmd = 'key'; sc = 25 }
    Start-Sleep -Seconds 1
}

$rifleHold = {
    # The rifle in the player's hands from 1.6 m to his left and right, standing still: where the hands hold it (owner,
    # 2026-10-31: "the riffle is too much gripped from the the front")
    $null = Eval 'conquestStart ["WEST", "soldier", "contacts", "noview", [], false, 0, [2000, 2000], 0, false, 0, 1]'
    Start-Sleep -Seconds 8
    $null = Eval 'player selectWeapon "M16"; true'
    Start-Sleep -Seconds 2
    foreach ($side in @(@('left', -1.6), @('right', 1.6))) {
        $null = Eval ('_c = "camera" camCreate (player modelToWorld [' + $side[1] + ', 0.5, 1.4]); _c camSetTarget (player modelToWorld [0, 0.45, 1.25]); _c cameraEffect ["internal", "back"]; _c camCommit 0; opRifleCam = _c; true')
        Start-Sleep -Seconds 2
        Shot ('rifle-hold-' + $side[0])
        $null = Eval 'opRifleCam cameraEffect ["terminate", "back"]; camDestroy opRifleCam; true'
    }
}
Invoke-Run 'Z-rifle-hold' $rifleHold
# the same with the retail M16, for side-by-side pictures (owner, 2026-10-31)
Invoke-Run 'Z-rifle-hold-retail' $rifleHold

$akHold = {
    # The AK-47 of @OP_Rifles in the player's hands (-retail: the stock OFP one), from 1.6 m to his left and right and
    # through its sights (V), for side-by-side pictures (owner, 2026-10-31: "make sure to give me a before after picute
    # with stock ofp vs our new ak47")
    $null = Eval 'conquestStart ["WEST", "soldier", "contacts", "noview", [], false, 0, [2000, 2000], 0, false, 0, 1]'
    Start-Sleep -Seconds 8
    $null = Eval 'removeAllWeapons player; player addMagazine "AK47"; player addMagazine "AK47"; player addWeapon "AK47"; player selectWeapon "AK47"; true'
    Start-Sleep -Seconds 3
    Write-Output ("PROBE weapon " + (Eval 'format ["%1", primaryWeapon player]'))
    foreach ($side in @(@('left', -1.6), @('right', 1.6))) {
        $null = Eval ('_c = "camera" camCreate (player modelToWorld [' + $side[1] + ', 0.5, 1.4]); _c camSetTarget (player modelToWorld [0, 0.45, 1.25]); _c cameraEffect ["internal", "back"]; _c camCommit 0; opRifleCam = _c; true')
        Start-Sleep -Seconds 2
        Shot ('ak-hold-' + $side[0])
        $null = Eval 'opRifleCam cameraEffect ["terminate", "back"]; camDestroy opRifleCam; true'
    }
    $null = Eval 'player switchCamera "INTERNAL"; true'
    Start-Sleep -Seconds 2
    Shot 'ak-first-person'
    $null = Send @{cmd = 'key'; sc = 25 } # V: optics
    Start-Sleep -Seconds 2
    Shot 'ak-sights'
    $null = Send @{cmd = 'key'; sc = 25 }
    Start-Sleep -Seconds 1
}
Invoke-Run 'Z-ak' $akHold
Invoke-Run 'Z-ak-retail' $akHold

$tankLook = {
    # The T-72 of @OP_Tanks (-retail: the stock OFP one) parked 25 m ahead of the player, its turret turned a
    # quarter round to the left, from four sides, for side-by-side pictures (owner, 2026-10-31: "for the t72 i want to
    # see both modesl side by side")
    $null = Eval 'conquestStart ["WEST", "soldier", "contacts", "noview", [], false, 0, [2000, 2000], 0, false, 0, 1]'
    Start-Sleep -Seconds 8
    $null = Eval ('_p = player modelToWorld [0, 25, 0]; opTank = "' + $tankClass + '" createVehicle _p; opTank setDir (getDir player + 90); opTank setPos _p; true')
    Start-Sleep -Seconds 4
    Write-Output ("PROBE tank " + (Eval 'format ["%1 %2 dir %3", typeOf opTank, getPos opTank, round getDir opTank]'))
    foreach ($view in @(@('front-left', '[-7, 8, 2.5]'), @('left', '[-10, 0, 2]'), @('rear-right', '[7, -8, 2.5]'), @('high', '[-6, 6, 7]'))) {
        $null = Eval ('_c = "camera" camCreate (opTank modelToWorld ' + $view[1] + '); _c camSetTarget (opTank modelToWorld [0, 0, 1.2]); _c cameraEffect ["internal", "back"]; _c camCommit 0; opTankCam = _c; true')
        Start-Sleep -Seconds 2
        Shot ('tank-' + $view[0])
        $null = Eval 'opTankCam cameraEffect ["terminate", "back"]; camDestroy opTankCam; true'
    }
}
$tankClass = 'T72'
Invoke-Run 'Z-tank' $tankLook
$tankSmoke = {
    # The exhaust while driving (owner, 2026-11-01: "did you add enough smoke for tanks when they drive around?";
    # opExhaustSmoke, TankOrCar::SimulateExhaust): on the test ground's runway, idling, then a driver takes it 90 m
    # north, the camera behind and to the side following it
    Start-Sleep -Seconds 6
    $null = Eval ('opTank = "' + $tankClass + '" createVehicle [4760, 10880, 0]; opTank setDir 0; opTank setPos [4760, 10880, 0]; "SoldierWB" createUnit [[4770, 10880, 0], group player]; true')
    Start-Sleep -Seconds 2
    $null = Eval '_u = units group player; opDriver = _u select ((count _u) - 1); opDriver moveInDriver opTank; opTank engineOn true; true'
    $null = Eval '_c = "camera" camCreate (opTank modelToWorld [-10, -12, 3.5]); _c camSetTarget (opTank modelToWorld [0, -2, 1.5]); _c cameraEffect ["internal", "back"]; _c camCommit 0; opTankCam = _c; true'
    Start-Sleep -Seconds 5
    Shot 'tank-smoke-idle'
    $null = Eval 'opDriver doMove [4760, 10970, 0]; true'
    foreach ($k in 1..4) {
        Start-Sleep -Milliseconds 1500
        $null = Eval 'opTankCam camSetPos (opTank modelToWorld [-10, -12, 3.5]); opTankCam camSetTarget (opTank modelToWorld [0, -2, 1.5]); opTankCam camCommit 0; true'
        Start-Sleep -Milliseconds 300
        Shot ('tank-smoke-drive-' + $k)
    }
    Write-Output ('PROBE smoke: speed ' + (Eval 'format ["%1", round speed opTank]'))
    $null = Eval 'opTankCam cameraEffect ["terminate", "back"]; camDestroy opTankCam; true'
}
$tankMove = {
    # The T-72 crewed: a gunner turns the turret a quarter round and raises the gun, then a driver takes it 60 m ahead
    # (its wheels, turret and gun are the retail model's selections on the new model). (The player's own W does not
    # move a tank in the harness, the stock one neither.)
    $null = Eval 'conquestStart ["WEST", "soldier", "contacts", "noview", [], false, 0, [2000, 2000], 0, false, 0, 1]'
    Start-Sleep -Seconds 8
    $null = Eval ('_p = player modelToWorld [0, 25, 0]; opTank = "' + $tankClass + '" createVehicle _p; opTank setDir (getDir player + 90); opTank setPos _p; "SoldierWB" createUnit [player modelToWorld [3, 0, 0], group player]; "SoldierWB" createUnit [player modelToWorld [4, 0, 0], group player]; true')
    Start-Sleep -Seconds 2
    $null = Eval '_u = units group player; opGunner = _u select ((count _u) - 1); opDriver = _u select ((count _u) - 2); opGunner moveInGunner opTank; opDriver moveInDriver opTank; true'
    Start-Sleep -Seconds 2
    $null = Eval 'opGunner doWatch (opTank modelToWorld [-60, 0, 2]); true'
    $null = Eval '_c = "camera" camCreate (opTank modelToWorld [-8, 9, 3]); _c camSetTarget (opTank modelToWorld [0, 0, 1.2]); _c cameraEffect ["internal", "back"]; _c camCommit 0; opTankCam = _c; true'
    Start-Sleep -Seconds 8
    Shot 'tank-turret-left'
    $null = Eval 'opGunner doWatch (opTank modelToWorld [-60, 0, 25]); true'
    Start-Sleep -Seconds 5
    Shot 'tank-gun-up'
    $p0 = Eval 'format ["%1", getPos opTank]'
    $null = Eval 'opDriver doMove (opTank modelToWorld [0, 60, 0]); opTankCam camSetPos (opTank modelToWorld [-12, 30, 3]); opTankCam camSetTarget (opTank modelToWorld [0, 30, 1]); opTankCam camCommit 0; true'
    Start-Sleep -Seconds 7
    Shot 'tank-driving'
    Start-Sleep -Seconds 5
    $p1 = Eval 'format ["%1", getPos opTank]'
    Write-Output "PROBE tank from $p0 to $p1"
    $null = Eval 'opTankCam cameraEffect ["terminate", "back"]; camDestroy opTankCam; true'
}
Invoke-Run 'Z-tank-move' $tankMove
# The tanks' test ground: Everon's airfield, clear for 45 m round (4772, 10950) (content/default-packs/tanks/test-mission)
$tankMission = Join-Path $root 'content/default-packs/tanks/test-mission/tank-test.Eden'
$tankTrial = {
    # A T-72 ($tankClass: the new one, or OP_T72Stock, the stock OFP model under a class of its own) parked heading
    # east, from four sides; then it is driven at 1.5 m/s over a concrete block and a steel pipe lying across its way
    # (@OP_Tanks' test obstacles), a fixed camera beside them: the hull climbs them on its land contact, the wheels and
    # the track's bottom run with them; its height and pitch logged (owner, 2026-10-31: "with an obsticle like a block
    # or cyclinder and let it drive over it, the tracks need to move realisticly"; "a dedicated test map where you also
    # compare against the stock tanks behavior")
    Start-Sleep -Seconds 6
    $null = Eval ('opTank = "' + $tankClass + '" createVehicle [4740, 10950, 0]; opTank setDir 90; opTank setPos [4740, 10950, 0]; true')
    $null = Eval 'opBlock = "OP_TestBlock" createVehicle [4754, 10950, 0]; opBlock setDir 90; opBlock setPos [4754, 10950, 0]; opPipe = "OP_TestPipe" createVehicle [4766, 10950, 0]; opPipe setDir 90; opPipe setPos [4766, 10950, 0]; true'
    Start-Sleep -Seconds 3
    Write-Output ("PROBE " + (Eval 'format ["%1; %2 at %3, %4 at %5", typeOf opTank, typeOf opBlock, getPos opBlock, typeOf opPipe, getPos opPipe]'))
    foreach ($view in @(@('front-left', '[-7, 8, 2.5]'), @('left', '[-10, 0, 2]'), @('rear-right', '[7, -8, 2.5]'), @('high', '[-6, 6, 7]'))) {
        $null = Eval ('_c = "camera" camCreate (opTank modelToWorld ' + $view[1] + '); _c camSetTarget (opTank modelToWorld [0, 0, 1.2]); _c cameraEffect ["internal", "back"]; _c camCommit 0; opTankCam = _c; true')
        Start-Sleep -Seconds 2
        Shot ('tank-' + $view[0])
        $null = Eval 'opTankCam cameraEffect ["terminate", "back"]; camDestroy opTankCam; true'
    }
    $null = Eval 'player moveInDriver opTank; true'
    Start-Sleep -Seconds 2
    # (a camera running beside it, 11 m off its right and 2.2 m up, over the grass: the whole tank and its tracks in view
    # (owner: "you are far to close with the camera"); made after the player is in -- under a
    # scripted camera moveInDriver does not take, and an empty tank sleeps)
    # (each step it glides 0.4 s on to where the tank is, the engine smoothing between: a camera set by the harness ten
    # times a second jerked, owner: "wieso ist die kamera so ruckelig?"; one tied to the tank, or gliding at a fixed
    # speed, lost it)
    $null = Eval '_c = "camera" camCreate [4740, 10939, 2.2]; _c camSetTarget [4740, 10950, 0.5]; _c cameraEffect ["internal", "back"]; _c camCommit 0; opTankCam = _c; true'
    # (a scripted camera takes the player's keys, as a cutscene does: the harness holds the tank at 1.5 m/s ahead, its
    # height left to the physics; the player at the controls keeps it simulated -- an empty tank sleeps)
    $trace = @()
    $shots = 0
    foreach ($k in 1..400) {
        $null = Eval '_v = velocity opTank; opTank setVelocity [1.5, 0, _v select 2]; _x = (getPos opTank) select 0; opTankCam camSetPos [_x + 1, 10939, 2.2]; opTankCam camSetTarget [_x + 1, 10950, 0.5]; opTankCam camCommit 0.4; true'
        Start-Sleep -Milliseconds 100
        $row = Eval 'format ["%1 %2 %3", (round (10 * ((getPos opTank) select 0))) / 10, (round (100 * ((getPos opTank) select 2))) / 100, (round (100 * (((opTank modelToWorld [0, 3, 0]) select 2) - ((opTank modelToWorld [0, -3, 0]) select 2)))) / 100]'
        $trace += $row
        $x = [double]($row -split ' ')[0]
        # (frames while it crosses the block, x 4747 .. 4761, and the pipe, 4760 .. 4773)
        if ($x -ge 4747 -and $k % 2 -eq 0 -and $shots -lt 60) { $shots++; Shot ('tank-over-' + $shots.ToString('00')) }
        if ($x -ge 4774) { break }
    }
    Write-Output ("PROBE trace (x, height, nose over tail on 6 m) " + ($trace -join ' | '))
    # the way it came: its tracks pressed into the grass (owner, 2026-11-01: "will tanks make an impact on grass now?")
    $null = Eval 'opTankCam camSetPos [4736, 10943, 7]; opTankCam camSetTarget [4752, 10950, 0]; opTankCam camCommit 0; true'
    Start-Sleep -Seconds 2
    Shot 'tank-grass-trail'
    $null = Eval 'opTankCam cameraEffect ["terminate", "back"]; camDestroy opTankCam; true'
}
$tankTurnOut = {
    # The driver turned out -- his head and shoulders out of the hatch (owner, 2026-11-01: "check if as driver the
    # postion where one has the head out ... looks fine"): the tank parked, the player in the driver's seat turned
    # out, seen from the front-left and the front-right, close, and his own view; $tankClass, the new or the stock.
    Start-Sleep -Seconds 6
    $null = Eval ('opTank = "' + $tankClass + '" createVehicle [4740, 10950, 0]; opTank setDir 90; opTank setPos [4740, 10950, 0]; true')
    Start-Sleep -Seconds 2
    $null = Eval 'player moveInDriver opTank; true'
    Start-Sleep -Seconds 2
    $null = Eval 'player action ["TURNOUT", opTank]; true'
    Start-Sleep -Seconds 4
    Write-Output ("PROBE " + (Eval 'format ["%1 driver %2", typeOf opTank, name driver opTank]'))
    foreach ($view in @(@('front-left', '[-2.4, 4.2, 1.0]'), @('front-right', '[2.4, 4.2, 1.0]'), @('above', '[-1.2, 3.8, 2.6]'))) {
        $null = Eval ('_c = "camera" camCreate (opTank modelToWorld ' + $view[1] + '); _c camSetTarget (opTank modelToWorld [0, 1.5, 0.2]); _c cameraEffect ["internal", "back"]; _c camCommit 0; opTankCam = _c; true')
        Start-Sleep -Seconds 2
        Shot ('turnout-' + $view[0])
        $null = Eval 'opTankCam cameraEffect ["terminate", "back"]; camDestroy opTankCam; true'
    }
    $null = Eval 'opTank switchCamera "INTERNAL"; true'
    Start-Sleep -Seconds 2
    Shot 'turnout-driver-view'
}
$tankClass = 'T72'
Invoke-Run 'Z-tank-turnout' $tankTurnOut $tankMission
$tankClass = 'OP_T72Stock'
Invoke-Run 'Z-tank-turnout-stock' $tankTurnOut $tankMission
# The A-10 of @OP_Planes (owner, 2026-11-01: "lets try the plane"; "make it that our new version supports barrel rolls
# and other modern manuvers"), $planeClass the new one or OP_A10Stock: parked on the airfield from four sides; flown by
# an AI pilot (the gear up); and with the player at the stick at 400 m, D held 4 s -- a full roll, its bank logged
# (the model's up, world y, a tenth of a second apart; from the game's own camera: a scripted one stops KeyboardPilot)
$planeLook = {
    Start-Sleep -Seconds 6
    $null = Eval ('opPlane = "' + $planeClass + '" createVehicle [4760, 10950, 0]; opPlane setDir 90; opPlane setPos [4760, 10950, 0]; true')
    Start-Sleep -Seconds 4
    foreach ($view in @(@('front-left', '[-14, 14, 4]'), @('left', '[-20, 0, 3]'), @('rear-right', '[14, -14, 4]'), @('high', '[-12, 10, 14]'))) {
        $null = Eval ('_c = "camera" camCreate (opPlane modelToWorld ' + $view[1] + '); _c camSetTarget (opPlane modelToWorld [0, 0, 1]); _c cameraEffect ["internal", "back"]; _c camCommit 0; opPlaneCam = _c; true')
        Start-Sleep -Seconds 2
        Shot ('plane-' + $view[0])
        $null = Eval 'opPlaneCam cameraEffect ["terminate", "back"]; camDestroy opPlaneCam; true'
    }
}
$planeFar = {
    # the far levels (owner, 2026-11-01: "from a distance the flying planes do not render fully and become shoppy"):
    # the plane from 40 to 600 m at the normal field of view, so the engine picks the level it would in play -- the
    # frames are to be cropped round the middle
    Start-Sleep -Seconds 6
    $null = Eval ('opPlane = "' + $planeClass + '" createVehicle [4760, 10950, 0]; opPlane setDir 90; opPlane setPos [4760, 10950, 0]; true')
    Start-Sleep -Seconds 4
    foreach ($d in @(40, 80, 150, 300, 600)) {
        $null = Eval ('_c = "camera" camCreate (opPlane modelToWorld [' + (-0.7 * $d) + ', ' + (0.7 * $d) + ', ' + (0.12 * $d) + ']); _c camSetTarget (opPlane modelToWorld [0, 0, 1]); _c cameraEffect ["internal", "back"]; _c camCommit 0; opPlaneCam = _c; true')
        Start-Sleep -Seconds 2
        Shot ('plane-far-' + $d.ToString('000'))
        $null = Eval 'opPlaneCam cameraEffect ["terminate", "back"]; camDestroy opPlaneCam; true'
    }
}
$planeFly = {
    Start-Sleep -Seconds 6
    $null = Eval ('opPlane = "' + $planeClass + '" createVehicle [4760, 10950, 0]; opPlane setPos [4760, 10950, 400]; opPlane setDir 0; opPlane setVelocity [0, 110, 0]; "SoldierWPilot" createUnit [[4700, 10900, 0], group player]; true')
    Start-Sleep -Seconds 1
    $null = Eval '_u = units group player; opPilot = _u select ((count _u) - 1); opPilot moveInDriver opPlane; opPlane flyInHeight 400; opPilot doMove [4760, 14000, 400]; true'
    Start-Sleep -Seconds 15
    Write-Output ("PROBE flying: " + (Eval 'format ["height %1, speed %2", round ((getPos opPlane) select 2), round (speed opPlane)]'))
    foreach ($view in @(@('chase-left', '[-12, -10, 2]'), @('chase-under', '[6, -6, -5]'))) {
        $null = Eval ('_c = "camera" camCreate (opPlane modelToWorld ' + $view[1] + '); _c camSetTarget opPlane; _c cameraEffect ["internal", "back"]; _c camCommit 0; opPlaneCam = _c; true')
        Start-Sleep -Milliseconds 300
        Shot ('plane-' + $view[0])
        $null = Eval 'opPlaneCam cameraEffect ["terminate", "back"]; camDestroy opPlaneCam; true'
    }
}
$planeRoll = {
    Start-Sleep -Seconds 6
    $null = Eval ('opPlane = "' + $planeClass + '" createVehicle [4760, 10950, 0]; opPlane setPos [4760, 10950, 400]; opPlane setDir 0; opPlane setVelocity [0, 120, 0]; player moveInDriver opPlane; true')
    Start-Sleep -Seconds 2
    $null = Eval 'opPlane setVelocity [0, 120, 0]; opPlane switchCamera "EXTERNAL"; true'
    Start-Sleep -Seconds 1
    $bank = @()
    $null = Send @{cmd = 'key'; sc = 7; hold = $true}   # D: roll right
    foreach ($k in 1..40) {
        Start-Sleep -Milliseconds 100
        $bank += (Eval 'format ["%1", (round (100 * (((opPlane modelToWorld [0, 0, 1]) select 2) - ((opPlane modelToWorld [0, 0, 0]) select 2)))) / 100]')
        if ($k % 8 -eq 0) { Shot ('plane-roll-' + $k.ToString('00')) }
    }
    $null = Send @{cmd = 'key_up'; sc = 7}
    foreach ($k in 1..30) {
        Start-Sleep -Milliseconds 100
        $bank += (Eval 'format ["%1", (round (100 * (((opPlane modelToWorld [0, 0, 1]) select 2) - ((opPlane modelToWorld [0, 0, 0]) select 2)))) / 100]')
    }
    Shot 'plane-roll-after'
    Write-Output ("PROBE roll (the model's up, world y; 4 s D held, then 3 s let go) " + ($bank -join ' '))
}
$planeTaxi = {
    # on the ground (owner, 2026-11-01: "i can not stear left or right during taxi", "also reverse during taxi is not
    # working"): W to roll, then A held with it -- the heading should turn left; stopped, S held -- it should back
    Start-Sleep -Seconds 6
    $null = Eval ('opPlane = "' + $planeClass + '" createVehicle [4760, 10950, 0]; opPlane setDir 0; opPlane setPos [4760, 10950, 0]; player moveInDriver opPlane; true')
    Start-Sleep -Seconds 3
    $null = Eval 'opPlane engineOn true; opPlane switchCamera "EXTERNAL"; true'
    Start-Sleep -Seconds 2
    $probe ='format ["dir %1 speed %2 fwd %3", round getDir opPlane, round speed opPlane, (round (10 * (((velocity opPlane) select 0) * sin getDir opPlane + ((velocity opPlane) select 1) * cos getDir opPlane))) / 10]'
    Write-Output ('PROBE taxi start ' + (Eval $probe))
    $null = Send @{cmd = 'key'; sc = 26; hold = $true}   # W (HID usage codes)
    Start-Sleep -Seconds 3
    Write-Output ('PROBE taxi rolling ' + (Eval $probe))
    $null = Send @{cmd = 'key'; sc = 4; hold = $true}   # A
    foreach ($k in 1..4) { Start-Sleep -Seconds 1; Write-Output ("PROBE taxi A+W $k s " + (Eval $probe)) }
    Shot 'plane-taxi-turn'
    $null = Send @{cmd = 'key_up'; sc = 4}
    $null = Send @{cmd = 'key_up'; sc = 26}
    $null = Eval 'opPlane setVelocity [0, 0, 0]; true'
    Start-Sleep -Seconds 4
    Write-Output ('PROBE taxi stopped ' + (Eval $probe))
    $null = Send @{cmd = 'key'; sc = 22; hold = $true}   # S
    foreach ($k in 1..5) { Start-Sleep -Seconds 1; Write-Output ("PROBE taxi S $k s " + (Eval $probe)) }
    Shot 'plane-taxi-reverse'
    $null = Send @{cmd = 'key_up'; sc = 22}
}
$planeGlass = {
    # The canopy's glass with the vehicle reflections (MrDudeX's REFLECT, Glass by the texture's name: a10_*_canopy_glass;
    # WGR_REFLECT_QUALITY pins the level, 0 off .. 4 very high): close outside from two sides, then the pilot's seat
    Start-Sleep -Seconds 6
    $null = Eval ('opPlane = "' + $planeClass + '" createVehicle [4760, 10950, 0]; opPlane setDir 90; opPlane setPos [4760, 10950, 0]; true')
    Start-Sleep -Seconds 4
    foreach ($view in @(@('front-left', '[-4, 8, 3]'), @('right', '[4.5, 3.5, 2.6]'))) {
        $null = Eval ('_c = "camera" camCreate (opPlane modelToWorld ' + $view[1] + '); _c camSetTarget (opPlane modelToWorld [0, 4.3, 1.1]); _c cameraEffect ["internal", "back"]; _c camCommit 0; opPlaneCam = _c; true')
        Start-Sleep -Seconds 3
        Shot ('glass-' + $view[0])
        $null = Eval 'opPlaneCam cameraEffect ["terminate", "back"]; camDestroy opPlaneCam; true'
    }
    $null = Eval 'player moveInDriver opPlane; true'
    Start-Sleep -Seconds 3
    $null = Eval 'opPlane switchCamera "INTERNAL"; true'
    Start-Sleep -Seconds 3
    Shot 'glass-cockpit'
}
$showcase = {
    # A showcase scene (content/feature-reel, generate_showcase.py; owner, 2026-11-01: "with obs i want to record a scene of
    # the new features"): its own camera runs from init.sqs; a frame every 2.5 s for 125 s
    foreach ($k in 1..50) {
        Start-Sleep -Milliseconds 2500
        Shot ('show-' + $k.ToString('00'))
    }
}
$planeGear = {
    # The A-10's gear (owner, 2026-11-01: "the front wheel of the a10 is still wrong!!"): the nose gear close while
    # parked; an AI A-10 in flight from below (its gear should be up: POSEIDON_PLANE_GEAR_LOG logs every change); then a
    # plane dived into the ground ("if a plane crashes to the ground it will end in a fireball explosion")
    Start-Sleep -Seconds 6
    $null = Eval 'opPark = "A10" createVehicle [4760, 10950, 0]; opPark setDir 340; opPark setPos [4760, 10950, 0]; true'
    Start-Sleep -Seconds 3
    $null = Eval '_c = "camera" camCreate (opPark modelToWorld [-4, 9, -1.6]); _c camSetTarget (opPark modelToWorld [0, 5.5, -1.8]); _c cameraEffect ["internal", "back"]; _c camCommit 0; opCam = _c; true'
    Start-Sleep -Seconds 2
    Shot 'gear-nose-parked'
    $null = Eval 'opFly = "A10" createVehicle [4760, 9000, 300]; opFly setPos [4760, 9000, 300]; opFly setDir 0; opFly setVelocity [0, 120, 0]; "SoldierWPilot" createUnit [[4700, 10900, 0], group player]; _u = units group player; opPilot = _u select ((count _u) - 1); opPilot moveInDriver opFly; opFly flyInHeight 120; opPilot doMove [4760, 14000, 120]; true'
    Start-Sleep -Seconds 12
    $null = Eval 'opCam camAttach [opFly, [-4, -6, -5], [0, 6, 0]]; true'
    Start-Sleep -Milliseconds 800
    Shot 'gear-flight-below'
    # the nose gear folded, close: from the left and below, and from straight beneath
    $null = Eval 'opCam camAttach [opFly, [-5, 9, -2.2], [0, 6, -1.2]]; true'
    Start-Sleep -Milliseconds 800
    Shot 'gear-nose-flight-side'
    $null = Eval 'opCam camAttach [opFly, [-0.5, 6, -7], [0, 6.2, 0]]; true'
    Start-Sleep -Milliseconds 800
    Shot 'gear-nose-flight-below'
    # the main legs folded into their pods (owner, 2026-11-02: "the rear wheels of the a10 are still not inside of the
    # body"): the left one from beside it, and from ahead and below
    $null = Eval 'opCam camAttach [opFly, [-7, 1, -1.2], [-2.5, 0, -0.9]]; true'
    Start-Sleep -Milliseconds 800
    Shot 'gear-main-flight-side'
    $null = Eval 'opCam camAttach [opFly, [-4, 8, -3], [-2.5, 0, -0.9]]; true'
    Start-Sleep -Milliseconds 800
    Shot 'gear-main-flight-front'
    Write-Output ('PROBE flight: ' + (Eval 'format ["height %1 speed %2", round ((getPos opFly) select 2), round (speed opFly)]'))
    # the crewed plane nosed hard into the ground, the camera beside it, then held where it strikes
    $null = Eval '(driver opFly) setDammage 1; opFly setVelocity [0, 70, -90]; opCam camAttach [opFly, [-55, 25, 6], [0, 0, 0]]; true'
    Start-Sleep -Milliseconds 900
    # (the camera stays beside it: when it strikes it stops there, and the camera with it)
    foreach ($k in 1..14) { Start-Sleep -Milliseconds 450; Shot ('gear-crash-' + $k); Write-Output ('PROBE fall ' + (Eval 'format ["%1 %2 %3", round ((getPos opFly) select 2), round ((velocity opFly) select 2), alive opFly]')) }
    Write-Output ('PROBE crash: ' + (Eval 'format ["alive %1 damage %2", alive opFly, damage opFly]'))
}
$showcaseQuiet = {
    # a showcase scene without screenshots (each stalls the game ~170 ms): for the frame-pacing trace
    # (POSEIDON_FRAME_TRACE, scripts/pace-analyse.py; owner, 2026-11-01: "i think it is a tick sync problem")
    Start-Sleep -Seconds $(if ($env:SHOWCASE_SECONDS) { [int]$env:SHOWCASE_SECONDS } else { 70 })
    Shot 'quiet-end'
    # (a clean exit: the trace is written when the game shuts down, not when the harness ends it)
    $null = Send @{cmd = 'eval'; code = 'triEndTest'}
    Start-Sleep -Seconds 2
}
$trackBand = {
    # Does the track band run (owner, 2026-11-01: "the tank wheel are spinning but not the chain")? The T-72 pushed
    # along at 2 m/s, a camera fixed close beside its left track; two frames 0.4 s apart while it moves: the links must
    # have moved with the wheels
    Start-Sleep -Seconds 6
    $null = Eval ('opTank = "' + $tankClass + '" createVehicle [4780, 10950, 0]; opTank setDir 0; opTank setPos [4780, 10950, 0]; player moveInDriver opTank; true')
    Start-Sleep -Seconds 3
    $null = Eval '_c = "camera" camCreate [4746.5, 10962, 1.2]; _c camSetTarget [4752, 10962, 0.6]; _c cameraEffect ["internal", "back"]; _c camCommit 0; opCam = _c; true'
    $push = '_v = velocity opTank; opTank setVelocity [0, 5, _v select 2]; true'
    foreach ($k in 1..80) {
        $null = Eval $push
        Start-Sleep -Milliseconds 100
        if ([double](Eval 'format ["%1", (getPos opTank) select 1]') -ge 10960) { break }
    }
    # the camera rides the tank, close beside its left track: the hull stands still in the picture, only the links move
    $null = Eval 'opCam camAttach [opTank, [-4.2, 0.5, -1.15], [-1.5, 1.0, -1.55]]; true'
    foreach ($k in 1..5) { $null = Eval $push; Start-Sleep -Milliseconds 100 }
    Shot 'band-1'
    foreach ($k in 1..5) { $null = Eval $push; Start-Sleep -Milliseconds 90 }
    Shot 'band-2'
    Write-Output ('PROBE band: ' + (Eval 'format ["y %1 speed %2", (getPos opTank) select 1, speed opTank]'))
}
$rifleSights = {
    # The rifles' 3D iron sights through a rifleman's own eyes, as the feature reel shows them (owner, 2026-11-01: "ak47 is
    # clipping when looking throw the iron sides"): an AI soldier with the AK-47, then one with the M16, the camera his
    # (switchCamera "GUNNER"), aiming down the runway
    Start-Sleep -Seconds 6
    $null = Eval '"SoldierEB" createUnit [[4775, 10990, 0], group player]; "SoldierWB" createUnit [[4782, 10990, 0], group player]; true'
    Start-Sleep -Seconds 1
    $null = Eval '_u = units group player; opAk = _u select ((count _u) - 2); opM16 = _u select ((count _u) - 1); removeAllWeapons opAk; {opAk addMagazine "AK47"} forEach [1, 2, 3]; opAk addWeapon "AK47"; opAk selectWeapon "AK47"; {_x setUnitPos "UP"; _x setDir 0; _x setBehaviour "COMBAT"; _x allowDammage false} forEach [opAk, opM16]; true'
    # something to aim at, 80 m up the runway: the rifles come up into the shoulder
    $null = Eval 'opTarget = "Jeep" createVehicle [4778, 11075, 0]; true'
    $null = Eval '{_x doWatch [4778, 11075, 1.2]; _x doTarget opTarget} forEach [opAk, opM16]; true'
    Start-Sleep -Seconds 5
    $null = Eval 'opAk switchCamera "GUNNER"; true'
    Start-Sleep -Seconds 2
    Shot 'sights-ak47'
    $null = Eval 'opM16 switchCamera "GUNNER"; true'
    Start-Sleep -Seconds 2
    Shot 'sights-m16'
}
$defaultSights = {
    # The default soldiers' own rifles through their sights (owner, 2026-11-02: "iron sightes for the ak47 is still not
    # working in default, still have the 2d one if pressing v"): an East soldier with his AK-74 and a resistance soldier
    # with his AK-47CZ, as the game arms them, the camera theirs (switchCamera "GUNNER"), aiming down the runway
    Start-Sleep -Seconds 6
    $null = Eval '"SoldierEB" createUnit [[4775, 10990, 0], group player]; "SoldierGB" createUnit [[4782, 10990, 0], group player]; true'
    Start-Sleep -Seconds 1
    $null = Eval '_u = units group player; opEast = _u select ((count _u) - 2); opRes = _u select ((count _u) - 1); {_x setUnitPos "UP"; _x setDir 0; _x setBehaviour "COMBAT"; _x allowDammage false} forEach [opEast, opRes]; true'
    Write-Output ('PROBE weapons: ' + (Eval 'format ["%1 | %2", weapons opEast, weapons opRes]'))
    $null = Eval 'opTarget = "Jeep" createVehicle [4778, 11075, 0]; true'
    $null = Eval '{_x doWatch [4778, 11075, 1.2]; _x doTarget opTarget} forEach [opEast, opRes]; true'
    Start-Sleep -Seconds 5
    $null = Eval 'opEast switchCamera "GUNNER"; true'
    Start-Sleep -Seconds 2
    Shot 'sights-ak74'
    $null = Eval 'opRes switchCamera "GUNNER"; true'
    Start-Sleep -Seconds 2
    Shot 'sights-ak47cz'
    $null = Eval 'opEast switchCamera "EXTERNAL"; true'
    Start-Sleep -Seconds 2
    Shot 'ak74-external'
}
$planeHorizon = {
    # The cockpit's artificial horizon (the view level's "horizont" about "osa_horizont", Airplane::Animate's vario)
    # (owner, 2026-11-02: "can you also double check if the a10 false horizon in the cockpit works?"): an AI A-10 in
    # level flight seen from its pilot's seat, then rolling (planeRoll), the instrument at each attitude
    Start-Sleep -Seconds 6
    $null = Eval ('opFly = "' + $planeClass + '" createVehicle [4760, 9000, 300]; opFly setPos [4760, 9000, 300]; opFly setDir 0; opFly setVelocity [0, 110, 0]; "SoldierWPilot" createUnit [[4700, 10900, 0], group player]; _u = units group player; opPilot = _u select ((count _u) - 1); opPilot moveInDriver opFly; opFly flyInHeight 300; opPilot doMove [4760, 16000, 300]; true')
    Start-Sleep -Seconds 8
    $null = Eval 'opFly switchCamera "INTERNAL"; true'
    Start-Sleep -Seconds 2
    Shot 'horizon-level'
    Write-Output ('PROBE level: ' + (Eval 'format ["%1", vectorUp opFly]'))
    $null = Eval 'opFly planeRoll 1; true'
    foreach ($k in 1..6) { Start-Sleep -Milliseconds 500; Shot ('horizon-roll-' + $k); Write-Output ('PROBE roll ' + $k + ': ' + (Eval 'format ["%1", vectorUp opFly]')) }
}
$planeRecoil = {
    # The A-10's cannon slows it (config opRecoil; owner, 2026-11-02: "should it not slow down the vehicle because of
    # physics?"): an AI A-10 in level flight, its speed over 3 s without firing, then over 3 s firing 15 shots (its gun is MachineGun30A10Burst)
    Start-Sleep -Seconds 6
    $null = Eval ('opFly = "' + $planeClass + '" createVehicle [4760, 9000, 300]; opFly setPos [4760, 9000, 300]; opFly setDir 0; opFly setVelocity [0, 110, 0]; "SoldierWPilot" createUnit [[4700, 10900, 0], group player]; _u = units group player; opPilot = _u select ((count _u) - 1); opPilot moveInDriver opFly; opFly flyInHeight 300; opPilot doMove [4760, 16000, 300]; true')
    Start-Sleep -Seconds 10
    $a = Eval 'speed opFly'; Start-Sleep -Seconds 3; $b = Eval 'speed opFly'
    Write-Output ('PROBE coasting 3 s: ' + $a + ' -> ' + $b + ' km/h')
    $a = Eval 'speed opFly'
    $null = Eval 'opFly selectWeapon "MachineGun30A10Burst"; true'
    foreach ($k in 1..15) { $null = Eval 'opFly fire "MachineGun30A10Burst"; true'; Start-Sleep -Milliseconds 200 }
    $b = Eval 'speed opFly'
    Write-Output ('PROBE firing 3 s: ' + $a + ' -> ' + $b + ' km/h, ammo ' + (Eval 'opFly ammo "MachineGun30A10Burst"'))
}
$planeCockpit = {
    # the pilot's seat: the retail cockpit (its view level) in the new plane's canopy, from the game's own camera
    Start-Sleep -Seconds 6
    $null = Eval ('opPlane = "' + $planeClass + '" createVehicle [4760, 10950, 0]; opPlane setDir 90; opPlane setPos [4760, 10950, 0]; player moveInDriver opPlane; true')
    Start-Sleep -Seconds 3
    $null = Eval 'opPlane switchCamera "INTERNAL"; true'
    Start-Sleep -Seconds 2
    Shot 'plane-cockpit'
    $null = Eval 'opPlane switchCamera "EXTERNAL"; true'
    Start-Sleep -Seconds 2
    Shot 'plane-external'
}
$planeGauges = {
    # the cockpit's instruments in flight (owner, 2026-11-01: "the displays are static, can we not animate them like it
    # is done with the stock a10"): 400 m, rolling on D, the pilot's view twice 3 s apart -- the needles, the horizon
    # and the compass should have moved
    Start-Sleep -Seconds 6
    $null = Eval ('opPlane = "' + $planeClass + '" createVehicle [4760, 10950, 0]; opPlane setPos [4760, 10950, 400]; opPlane setDir 0; opPlane setVelocity [0, 120, 0]; player moveInDriver opPlane; true')
    Start-Sleep -Seconds 2
    $null = Eval 'opPlane setVelocity [0, 120, 0]; opPlane switchCamera "INTERNAL"; true'
    Start-Sleep -Seconds 1
    Shot 'gauges-1'
    $null = Send @{cmd = 'key'; sc = 7; hold = $true}
    Start-Sleep -Milliseconds 1500
    $null = Send @{cmd = 'key_up'; sc = 7}
    Start-Sleep -Milliseconds 1500
    Shot 'gauges-2'
}
$planeClass = 'A10'
Invoke-Run 'Z-a10-gauges' $planeGauges $tankMission
Invoke-Run 'Z-a10-cockpit' $planeCockpit $tankMission
Invoke-Run 'Z-a10-taxi' $planeTaxi $tankMission
Invoke-Run 'Z-sights' $rifleSights $tankMission
Invoke-Run 'Z-sights-default' $defaultSights $tankMission
$tankClass = 'T72'
Invoke-Run 'Z-band' $trackBand $tankMission
$env:POSEIDON_GPU_PARTS = '0'
Invoke-Run 'Z-band-cpu' $trackBand $tankMission
Remove-Item Env:POSEIDON_GPU_PARTS -ErrorAction SilentlyContinue
$env:POSEIDON_PLANE_GEAR_LOG = '1'
Invoke-Run 'Z-a10-gear' $planeGear $tankMission
Invoke-Run 'Z-a10-horizon' $planeHorizon $tankMission
Invoke-Run 'Z-a10-recoil' $planeRecoil $tankMission
Remove-Item Env:POSEIDON_PLANE_GEAR_LOG -ErrorAction SilentlyContinue
Invoke-Run 'Z-show-showroom' $showcase (Join-Path $root 'content/feature-reel/showroom.Eden')
Invoke-Run 'Z-show-tanks' $showcase (Join-Path $root 'content/feature-reel/tanks.Eden')
Invoke-Run 'Z-show-planes' $showcase (Join-Path $root 'content/feature-reel/planes.Eden')
Invoke-Run 'Z-show-obstacles' $showcase (Join-Path $root 'content/feature-reel/obstacles.Eden')
Invoke-Run 'Z-show-infantry' $showcase (Join-Path $root 'content/feature-reel/infantry.Eden')
Invoke-Run 'Z-show-barrage' $showcase (Join-Path $root 'content/feature-reel/barrage.Eden')
Invoke-Run 'Z-show-assault' $showcase (Join-Path $root 'content/feature-reel/assault.Eden')
Invoke-Run 'Z-show-ship' $showcase (Join-Path $root 'content/feature-reel/ship.Eden')
Invoke-Run 'Z-show-closeups' $showcase (Join-Path $root 'content/feature-reel/closeups.Eden')
Invoke-Run 'Z-pace-planes' $showcaseQuiet (Join-Path $root 'content/feature-reel/planes.Eden')
Invoke-Run 'Z-pace-showroom' $showcaseQuiet (Join-Path $root 'content/feature-reel/showroom.Eden')
Invoke-Run 'Z-pace-infantry' $showcaseQuiet (Join-Path $root 'content/feature-reel/infantry.Eden')
Invoke-Run 'Z-pace-tanks' $showcaseQuiet (Join-Path $root 'content/feature-reel/tanks.Eden')
$env:POSEIDON_WIND_OVERRIDE = '3 90 0'
Invoke-Run 'Z-show-fire-day' $showcase (Join-Path $root 'content/feature-reel/fire-day.Eden')
Invoke-Run 'Z-show-fire-night' $showcase (Join-Path $root 'content/feature-reel/fire-night.Eden')
Remove-Item Env:POSEIDON_WIND_OVERRIDE -ErrorAction SilentlyContinue
$env:WGR_REFLECT_QUALITY = '0'
Invoke-Run 'Z-a10-glass-off' $planeGlass $tankMission
$env:WGR_REFLECT_QUALITY = '4'
Invoke-Run 'Z-a10-glass-vhigh' $planeGlass $tankMission
Remove-Item Env:WGR_REFLECT_QUALITY -ErrorAction SilentlyContinue
Invoke-Run 'Z-a10' $planeLook $tankMission
Invoke-Run 'Z-a10-far' $planeFar $tankMission
Invoke-Run 'Z-a10-fly' $planeFly $tankMission
Invoke-Run 'Z-a10-roll' $planeRoll $tankMission
$planeClass = 'OP_A10Stock'
Invoke-Run 'Z-a10-stock' $planeLook $tankMission
Invoke-Run 'Z-a10-roll-stock' $planeRoll $tankMission
Invoke-Run 'Z-a10-gauges-stock' $planeGauges $tankMission
Invoke-Run 'Z-a10-taxi-stock' $planeTaxi $tankMission
# The M60 of @OP_Tanks (owner, 2026-11-01: "redo one of the most used tanks from the us side"), the same sections, and
# the stock one beside it
$tankClass = 'T72'
Invoke-Run 'Z-smoke-t72' $tankSmoke $tankMission
$tankClass = 'OP_T72Stock'
Invoke-Run 'Z-smoke-t72-stock' $tankSmoke $tankMission
$tankClass = 'M60'
Invoke-Run 'Z-smoke-m60' $tankSmoke $tankMission
$tankClass = 'OP_M60Stock'
Invoke-Run 'Z-smoke-m60-stock' $tankSmoke $tankMission
$tankClass = 'M60'
Invoke-Run 'Z-m60' $tankLook
Invoke-Run 'Z-m60-move' $tankMove
Invoke-Run 'Z-m60-trial' $tankTrial $tankMission
Invoke-Run 'Z-m60-turnout' $tankTurnOut $tankMission
$tankClass = 'OP_M60Stock'
Invoke-Run 'Z-m60-stock' $tankLook
Invoke-Run 'Z-m60-turnout-stock' $tankTurnOut $tankMission
$tankClass = 'T72'
$tankClass = 'T72'
Invoke-Run 'Z-tank-trial' $tankTrial $tankMission
$tankClass = 'OP_T72Stock'
Invoke-Run 'Z-tank-trial-stock' $tankTrial $tankMission
Invoke-Run 'Z-tank-move-retail' $tankMove
Invoke-Run 'Z-tank-retail' $tankLook

Invoke-Run 'Z-rifle-side' {
    # The same rifle in an AI soldier's hands, from his right side 3 m off (the ejection port and the forward assist
    # belong on the right: the model is mirrored from glTF's frame into the engine's).
    $null = Eval 'conquestStart ["WEST", "commander", "contacts", "", [], false, 0, [2000, 2000], 0, false, 0, 1]'
    Start-Sleep -Seconds 8
    $p = [regex]::Matches((Eval '_u = conquestSquadLeader 1; _p = getPos _u; format ["%1 %2 %3", round ((_p select 0) * 10), round ((_p select 1) * 10), round (getDir _u)]'), '-?\d+') | ForEach-Object { [double]$_.Value }
    Write-Output "PROBE leader of 1 at $($p -join ' ')"
    if ($p.Count -ge 3) {
        $null = Eval "conquestCamera [$($p[0] / 10), $($p[1] / 10), 3, 10, $($p[2] + 270)]"
        Start-Sleep -Seconds 2
        Shot 'rifle-right-side'
        $null = Eval "conquestCamera [$($p[0] / 10), $($p[1] / 10), 3, 10, $($p[2] + 90)]"
        Start-Sleep -Seconds 2
        Shot 'rifle-left-side'
    }
}

Invoke-Run 'Z-objects' {
    # A probe, not a check: candidate objects for defences in a row at Morton, from the commander camera.
    $null = Eval 'conquestStart ["WEST", "commander", "contacts", "", [], false, 0, [2000, 2000], 0, false, 0]'
    Start-Sleep -Seconds 6
    $x = 5180
    foreach ($cls in @('Fortress1', 'Fence', 'M2StaticMG', 'Camp')) {
        $null = Eval ('"' + $cls + '" createVehicle [' + $x + ', 3990, 0]')
        Start-Sleep -Seconds 1
        $size = Eval ('_o = nearestObject [[' + $x + ', 3990, 0], "' + $cls + '"]; format ["%1 %2", typeOf _o, (boundingBox _o) select 1]')
        Write-Output "PROBE $cls -> $size"
        $null = Eval "conquestCamera [$x, 3990, 14, 25, 0]"
        Start-Sleep -Seconds 2
        Shot ('object-' + $cls)
        $x += 25
    }
}

Invoke-Run 'Z-grass' {
    # A probe for the owner: an AI rifle squad (12) walks across the open field west of the Airfield; the camera
    # looks back along its way from just behind its leader. Its men should leave a trail in the grass.
    $null = Eval 'conquestStart ["EAST", "commander", "contacts", "", [], false, 0, [2000, 2000], 0, false, 0, 1]'
    Start-Sleep -Seconds 6
    # The men press the grass only within 150 m of the camera, so the camera follows the squad while it walks.
    $null = Eval 'conquestOrder [[12], 4450, 10950, true]'
    foreach ($k in 1..10) {
        $f = [regex]::Matches((Eval '_p = getPos (conquestSquadLeader 12); format ["%1 %2", round (_p select 0), round (_p select 1)]'), '-?\d+') | ForEach-Object { [double]$_.Value }
        if ($f.Count -ge 2) { $null = Eval "conquestCamera [$($f[0]), $($f[1]), 40, 50, 90]" }
        Start-Sleep -Seconds 5
    }
    Write-Output ("PROBE " + (LogCount 'AI grass trail') + " press log lines")
    # Whole metres: the game writes decimals with this PC's comma, which split each number in two.
    $m = [regex]::Matches((Eval '_p = getPos (conquestSquadLeader 12); format ["%1 %2", round (_p select 0), round (_p select 1)]'), '-?\d+') | ForEach-Object { [double]$_.Value }
    Write-Output ("PROBE leader of 12 at " + ($m -join ', '))
    if ($m.Count -ge 2 -and ($m[0] -ne 0 -or $m[1] -ne 0)) {
        $null = Eval "conquestCamera [$($m[0]) + 12, $($m[1]), 9, 22, 90]" # low, just ahead, looking east back along its way
        Start-Sleep -Seconds 3
        Shot 'ai-grass-trail'
        # The same view 30 m to the side, over grass nobody walked: the trail is the difference.
        $null = Eval "conquestCamera [$($m[0]) + 12, $($m[1]) + 30, 9, 22, 90]"
        Start-Sleep -Seconds 3
        Shot 'ai-grass-untrodden'
        $null = Eval "conquestCamera [$($m[0]), $($m[1]), 35, 55, 90]"
        Start-Sleep -Seconds 2
        Shot 'ai-grass-trail-wide'
    }
}

Invoke-Run 'Z-naval' {
    # A probe: which ship can stand offshore as a naval gun, and can it be destroyed? West of Morton, out at sea:
    # the first point westwards that is water and 300 m beyond it.
    $null = Eval 'conquestStart ["WEST", "commander", "contacts", "", [], false, 0, [2000, 2000], 0, false, 0, 1]'
    Start-Sleep -Seconds 4
    $sea = [regex]::Matches((Eval '_x = 5134; while {_x > 100 && !(surfaceIsWater [_x, 3955])} do {_x = _x - 50}; format ["%1", round (_x - 300)]'), '-?\d+') | ForEach-Object { [double]$_.Value }
    $x = if ($sea.Count -ge 1) { $sea[0] } else { 3000 }
    Write-Output "PROBE sea at x=$x"
    foreach ($cls in @('BigShip', 'GuardShip', 'SmallShip', 'BoatW')) {
        $made = Eval ('_s = "' + $cls + '" createVehicle [' + $x + ', 3955, 0]; conqTestS = _s; format ["%1 alive %2 dmg %3 sea %4 z %5", typeOf _s, alive _s, getDammage _s, surfaceIsWater getPos _s, round ((getPos _s) select 2)]')
        Write-Output "PROBE $cls -> $made"
        $null = Eval "conquestCamera [$x, 3955, 90, 25, 90]"
        Start-Sleep -Seconds 2
        Shot ('naval-' + $cls)
        $null = Eval '"LaserGuidedBomb" createVehicle getPos conqTestS; "LaserGuidedBomb" createVehicle getPos conqTestS'
        Start-Sleep -Seconds 4
        Write-Output ("PROBE $cls after two bombs -> " + (Eval 'format ["alive %1 dmg %2", alive conqTestS, getDammage conqTestS]'))
        $x -= 200
    }
}

Invoke-Run 'Z-boats' {
    # A probe: which small boat is a gun boat (its weapons, a gunner seat a soldier can take)?
    $null = Eval 'conquestStart ["WEST", "commander", "contacts", "", [], false, 0, [2000, 2000], 0, false, 0, 1]'
    Start-Sleep -Seconds 4
    $sea = [regex]::Matches((Eval '_x = 5134; while {_x > 100 && !(surfaceIsWater [_x, 3955])} do {_x = _x - 50}; format ["%1", round (_x - 150)]'), '-?\d+') | ForEach-Object { [double]$_.Value }
    $x = if ($sea.Count -ge 1) { $sea[0] } else { 3000 }
    foreach ($cls in @('BoatW', 'BoatE', 'OP_TidewaterBoat')) {
        $made = Eval ('_s = "' + $cls + '" createVehicle [' + $x + ', 3955, 0]; conqTestS = _s; format ["%1 weapons %2 sea %3", typeOf _s, weapons _s, surfaceIsWater getPos _s]')
        Write-Output "PROBE $cls -> $made"
        $seat = Eval '_d = ([5134, 3955] nearObjects ["SoldierWB", 3000]) select 0; [_d] join grpNull; _d moveInGunner conqTestS; format ["gunner %1 driver %2", (gunner conqTestS) == _d, isNull driver conqTestS]'
        Write-Output "PROBE $cls seat -> $seat"
        $null = Eval "conquestCamera [$x, 3955, 30, 20, 90]"
        Start-Sleep -Seconds 2
        Shot ('boat-' + $cls)
        $x -= 120
    }
}

Invoke-Run 'Z-mines' {
    # A probe: can a live AT mine be put down from a script, and does a vehicle driving over it suffer?
    $null = Eval 'conquestStart ["WEST", "commander", "contacts", "", [], false, 0, [2000, 2000], 0, false, 0]'
    Start-Sleep -Seconds 4
    foreach ($cls in @('MineMine', 'Mine', 'MineE')) {
        Write-Output ("PROBE create $cls -> " + (Eval ('_m = "' + $cls + '" createVehicle [5300, 3700, 0]; format ["%1 %2", typeOf _m, getPos _m]')))
    }
    # A manned M113 rolled onto the mine at 5 m/s, and one set right on it: does the mine go off?
    $null = Eval '_v = "M113" createVehicle [5300, 3690, 0]; _d = ([5134, 3955] nearObjects ["SoldierWB", 3000]) select 0; [_d] join grpNull; _d moveInDriver _v; conqTestV = _v; _v setDir 0; _v setVelocity [0, 5, 0]'
    Start-Sleep -Seconds 6
    Write-Output ("PROBE M113 rolled over the mine -> " + (Eval 'format ["%1 damage %2 alive %3", getPos conqTestV, getDammage conqTestV, alive conqTestV]'))
    $null = Eval '_m = "Mine" createVehicle [5350, 3700, 0]; _w = "M113" createVehicle [5350, 3680, 0]; _w setPos [5350, 3700, 0]; conqTestW = _w'
    Start-Sleep -Seconds 4
    Write-Output ("PROBE M113 set on a mine -> " + (Eval 'format ["damage %1 alive %2 mine %3", getDammage conqTestW, alive conqTestW, count ([5350, 3700] nearObjects ["Mine", 10])]'))
}

Invoke-Run 'Z-roads' {
    # A probe: what the placement check says along a line through Morton and on the Airfield's runway.
    $null = Eval 'conquestStart ["WEST", "commander", "contacts", "", [], false, 0, [2000, 2000], 0, false, 0]'
    Start-Sleep -Seconds 4
    foreach ($x in 5040..5230) {
        if ($x % 10 -ne 0) { continue }
        Write-Output ("PROBE Morton $x 3955 -> " + (Eval "conquestPlaceCheck [0, $x, 3955]"))
    }
    foreach ($p in @('4772, 10923', '4772, 10800', '4772, 11000', '4700, 10923')) {
        Write-Output ("PROBE Airfield $p -> " + (Eval "conquestPlaceCheck [17, $p]"))
    }
}

Invoke-Run 'D-resistance' {
    # Three sides, three villages to win, uneven supplies: [side, start, fog, view, llm, resistance, villages, supplies]
    Check ((Eval 'conquestStart ["GUER", "soldier", "contacts", "", [], true, 3, [900, 400, 650]]') -eq 'true') 'D: the war starts with the Resistance'
    Start-Sleep -Seconds 12
    $state = Eval 'conquestState'
    Check ($state -match 'GUER') "D: the Resistance takes part"
    Check ((LogCount 'stays out of this war') -eq 0) 'D: nobody was left out'
    Check ((LogCount 'GUER bought|GUER builds|GUER group') -ge 1) 'D: the Resistance commander acts'
    Shot 'resistance-soldier'
}

Invoke-Run 'E-malden' {
    # An island without a hand-written war: the objectives come from its town list.
    Check ((LogCount 'objectives from the island''s towns') -eq 1) 'E: Malden''s war was made from its towns'
    Check ((LogCount 'the player''s body waits at .*command tent') -ge 1) 'E: the player''s own soldier waits at the HQ''s command tent'
    # The shroud (an option, never the default) is a top-down overlay: checked from high above only.
    Check ((Eval 'conquestStart ["WEST", "commander", "shroud"]') -eq 'true') 'E: the war starts on Malden (shroud option)'
    Start-Sleep -Seconds 10
    Check ((Eval 'conquestState') -match 'WEST') 'E: the war runs'
    $null = Eval 'conquestCamera [6400, 6400, 4000, 75, 0]'
    Start-Sleep -Seconds 3
    Shot 'malden-shroud-from-above'
} (Join-Path $root 'content/default-packs/conquest/missions/conquest-malden.Abel')

Write-Output "Conquest feature test: $base"
if ($script:failures.Count) { Write-Output "$($script:failures.Count) check(s) failed"; exit 1 }
Write-Output 'all checks passed'
