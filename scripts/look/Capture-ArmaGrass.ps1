# ARMA-GRASS A/B: ground clutter on ARMA CONTENT local maps (Arma 1 Sahrani, Arma 2 Chernarus, Arma 3 Stratis).
# One launch per world per arm; each launch visits that world's poses (heights above ground, POSEIDON_FREEFLY_AGL=1)
# and writes a screenshot + --capture-metrics file (GPU regions) per pose. Local maps are launched the way the
# ARMA CONTENT browser does (LocalMapsDisplay.cpp): --test-world <worldPath> --map-archive-root <roots>; the
# owner's descriptor (%APPDATA%\CWR\LocalMapWorlds\<id>.json) is only read.
# Exclusive lock (GPU ms count):
#   LOCK_OWNER=arma-grass bash scripts/with-game-lock.sh powershell -NoProfile -File scripts/look/Capture-ArmaGrass.ps1 `
#       -Arms 'before=OP_ARMA_NATIVE_CLUTTER=1;after=-'
# Arms: name=ENV=V,ENV=V ('-' = no extra env).
param(
    [string]$Out = 'D:\OpenPoseidonAssets\captures\sahrani-grass\runs',
    [string[]]$Arms = @('now=-'),
    [string[]]$Worlds = @('sara', 'chernarus', 'stratis'),
    [string]$Exe = '',
    [string]$GroveCache = 'D:\OPBuild\sahrani-grass\gcache',
    [int]$Settle = 100
)
$ErrorActionPreference = 'Stop'
$repo = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
if (-not $Exe) { $Exe = Join-Path $repo 'dist\x64-win-rwdi\OpenPoseidon.exe' }
$dll = Join-Path (Split-Path $Exe) 'wgpu_renderer.dll'
$dt = [math]::Abs(((Get-Item $Exe).LastWriteTime - (Get-Item $dll).LastWriteTime).TotalMinutes)
if ($dt -gt 60) { throw "exe and dll differ by $([int]$dt) min: not one build (the development guidelines rule 0)" }
$game = 'D:\SteamLibrary\steamapps\common\ARMA Cold War Assault'
$descDir = Join-Path $env:APPDATA 'CWR\LocalMapWorlds'
# world -> descriptor id, poses: name, X, Z, AGL, azimuth, elevation. The first is the --test-world-freefly pose.
$sets = [ordered]@{
    # Sahrani in ABSOLUTE heights (agl = '0'): the owner's line is absolute and its camera sat at the ground
    # (SurfaceY there is 146.07). The first pose is a throwaway high one: --test-world-freefly grounds the player
    # under it, and a player under the owner's pose fills the frame with his own body.
    'sara' = @{ id = 'OP_Local_e0ef97911e33e50a'; agl = '0'; date = '1985-05-10'; hour = 7.5167; overcast = '0.5'; poses = @(
        @('sara_park', 10700, 9400, 400, 200.6, -15.8),
        @('sara_owner', 10490.25, 9219.11, 145.41, 200.6, -15.8),  # owner report, exact
        @('sara_close', 10490.25, 9219.11, 147.9, 200.6, -12),      # 1.8 m over the ground there
        @('sara_30m', 10490.25, 9219.11, 176, 200.6, -30)) }
    'chernarus' = @{ id = 'OP_Local_2b82069293eb66fa'; date = '1985-05-10'; hour = 10; overcast = '0.3'; poses = @(
        @('cher_park', 4400, 8100, 300, 200, -25),
        @('cher_30m', 6100, 7700, 30, 200, -25),
        @('cher_close', 6100, 7700, 1.8, 200, -8)) }
    'stratis' = @{ id = 'OP_Local_34892b597aae9d94'; date = '1985-05-10'; hour = 10; overcast = '0.3'; poses = @(
        @('stratis_park', 4600, 4700, 300, 200, -25),
        @('stratis_30m', 4300, 4400, 30, 200, -25),
        @('stratis_close', 4300, 4400, 1.8, 200, -8)) }
}
if ($Arms.Count -eq 1 -and $Arms[0].Contains(';')) { $Arms = $Arms[0].Split(';') }
if ($Worlds.Count -eq 1 -and $Worlds[0].Contains(',')) { $Worlds = $Worlds[0].Split(',') }
New-Item -ItemType Directory -Force $Out | Out-Null
foreach ($w in $Worlds) {
    $s = $sets[$w]; if (-not $s) { throw "unknown world $w" }
    $desc = Get-Content -Raw (Join-Path $descDir ($s.id + '.json')) | ConvertFrom-Json
    $poses = $s.poses
    $times = @(); $t = $Settle
    for ($i = 0; $i -lt $poses.Count; $i++) { $times += $t; $t += 12 }
    $rest = @(); for ($i = 1; $i -lt $poses.Count; $i++) { $p = $poses[$i]; $rest += "$($p[1]) $($p[2]) $($p[3]) $($p[4]) $($p[5])" }
    foreach ($spec in $Arms) {
        $arm, $envs = $spec.Split('=', 2)
        $dir = Join-Path $Out "${w}_$arm"
        if ($env:ARMA_GRASS_SKIP_DONE -and (Test-Path (Join-Path $dir "$($poses[$poses.Count - 1][0]).png"))) { continue }
        if (Test-Path $dir) { Remove-Item -Recurse -Force $dir }
        $user = Join-Path $dir 'user'
        New-Item -ItemType Directory -Force $user | Out-Null
        [IO.File]::WriteAllText((Join-Path $user 'graphics.cfg'), "qualityPreset=3;`nterrainDetail=4;`nmsaaSamples=4;`ndlssMode=-1;`nvsync=0;`n")
        $mission = Join-Path $dir 'LocalMapBrowser.Eden'
        New-Item -ItemType Directory -Force $mission | Out-Null
        [IO.File]::WriteAllText((Join-Path $mission 'mission.sqm'), ("version=11; class Mission { randomSeed=1; class Intel { resistanceWest=0; resistanceEast=1; " +
            "startWeather=$($s.overcast); weather=$($s.overcast); startFog=0; fog=0; year=1985; month=5; day=10; hour=12; minute=0; }; " +
            "class Groups { items=1; class Item0 { side=`"WEST`"; class Vehicles { items=1; " +
            "class Item0 { position[]={1000,0,1000}; azimut=0; id=0; side=`"WEST`"; vehicle=`"SoldierWB`"; " +
            "player=`"PLAYER COMMANDER`"; skill=0.6; }; }; }; }; };"))
        $envAll = @{ POSEIDON_USER_DIR = $user; POSEIDON_NO_LLM = '1'; OP_GROVE_GENERATE = '0'; OP_GROVE_CACHE = $GroveCache;
            POSEIDON_VSYNC = '0'; POSEIDON_FPS_CAP = '0'; WGR_GPU_REGIONS_ALL = '1'; POSEIDON_WIND_OVERRIDE = '0 0 0';
            POSEIDON_FREEFLY_AGL = $(if ($s.agl) { $s.agl } else { '1' }); POSEIDON_FREEFLY_POSES = ($rest -join ';'); POSEIDON_TEST_DATE = $s.date;
            POSEIDON_TEST_OVERCAST = $s.overcast; POSEIDON_TEST_FOG = '0' }
        $keys = @()
        if ($envs -and $envs -ne '-') { foreach ($kv in $envs.Split(',')) { $k, $v = $kv.Split('=', 2); $envAll[$k] = $v } }
        foreach ($k in $envAll.Keys) { Set-Item "Env:$k" $envAll[$k]; $keys += $k }
        $trig = @(); for ($i = 0; $i -lt $poses.Count; $i++) { $trig += "$($times[$i])s:$dir\$($poses[$i][0]).png" }
        $p0 = $poses[0]
        $argv = @('--render=wgpu', '--window', '--width=1280', '--height=720', '--dev', '-nosplash',
            '--test-mission', ('"' + $mission + '"'),
            '--test-world', ('"' + $desc.worldPath + '"'), '--map-archive-root', ('"' + (@($desc.archiveRoots) -join ';') + '"'),
            '--test-world-freefly', "$($p0[1])", "$($p0[2])", "$($p0[3])", "$($p0[4])", "$($p0[5])",
            '--test-world-hour', "$($s.hour)",
            '--auto-screenshot', ('"' + ($trig -join ',') + '"'),
            '--capture-metrics', ('"' + (Join-Path $dir 'metrics.json') + '"'),
            '--log-file', ('"' + (Join-Path $dir 'game.log') + '"'), '--log-level', 'info')
        # The previous arm's instance can take a few seconds to go after Stop-Process.
        for ($w8 = 0; $w8 -lt 30; $w8++) {
            $other = @(Get-Process -ErrorAction SilentlyContinue | Where-Object { $_.Name -in @('OpenPoseidon', 'ColdWarAssault', 'PoseidonGame') })
            if ($other.Count -eq 0) { break }
            Start-Sleep -Seconds 2
        }
        if ($other.Count -gt 0) { throw 'another game instance is running; not launching beside it' }
        Write-Host "$w $arm"
        $p = Start-Process -FilePath $Exe -WorkingDirectory $game -ArgumentList $argv -PassThru
        $deadline = (Get-Date).AddSeconds($times[$times.Count - 1] + 240)
        $last = Join-Path $dir "$($poses[$poses.Count - 1][0]).png"
        try {
            while (-not $p.HasExited -and -not (Test-Path $last)) {
                if ((Get-Date) -gt $deadline) { 'timeout' | Set-Content (Join-Path $dir 'TIMEOUT'); break }
                Start-Sleep -Seconds 2
            }
            Start-Sleep -Seconds 4
        } finally {
            if (-not $p.HasExited) { Stop-Process -Id $p.Id -Force -ErrorAction SilentlyContinue }
            $null = $p.WaitForExit(30000)
        }
        foreach ($k in $keys) { Remove-Item "Env:$k" -ErrorAction SilentlyContinue }
    }
}
