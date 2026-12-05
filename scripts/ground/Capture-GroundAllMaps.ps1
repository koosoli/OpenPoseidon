# GROUND-ALLMAPS A/B: ONE launch per arm and rep visits Nogova (the start world) and Kolgujev (POSEIDON_SHOT_SWITCH_WORLD)
# at fixed freefly poses, heights above the ground (POSEIDON_FREEFLY_AGL=1): grass / field / forest floor on Nogova,
# tundra moor on Kolgujev, each close at 1.7 m (parallax), 10 m and 50 m. Every shot writes its own metrics
# (GPU region "Terrain colour"). Run only through scripts/with-game-lock.sh, LOCK_KIND=exclusive (timings).
#   powershell -File scripts\ground\Capture-GroundAllMaps.ps1 -Out D:\OpenPoseidonAssets\captures\ground-maps\runs -Reps 3
# Every launch: POSEIDON_LOAD_PREPARSE=0 (forest-load race), a private Grove cache (OP_GROVE_CACHE, default
# D:\OPBuild\ground-maps\gcache, a copy of complete packs) with OP_GROVE_GENERATE=0, so the owner's cache is untouched.
# Arms: name=ENV=V,ENV=V ('-' = no extra env).
param(
    [string]$Out = 'D:\OpenPoseidonAssets\captures\ground-maps\runs',
    [string[]]$Arms = @('today=-', 'new=WGR_GROUND_ALLMAPS=1'),
    [int]$Reps = 1,
    [string]$Exe = ''
)
$ErrorActionPreference = 'Stop'
$repo = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
if (-not $Exe) { $Exe = Join-Path $repo 'dist\x64-win-rwdi\OpenPoseidon.exe' }
$game = 'D:\SteamLibrary\steamapps\common\ARMA Cold War Assault'
$mission = Join-Path $repo 'tests\perf\missions\perf_town.noe'
# name, X, Z, Y (AGL), azimuth, elevation; the first is the --test-world-freefly pose (the player is grounded there,
# so it is a high one: a close-up first would show the player's head)
$poses = @(
    @('noe_grass_50m', 3725, 6540, 50, 0, -30),
    @('noe_grass_10m', 3725, 6590, 10, 0, -30),
    @('noe_grass_close', 3725, 6612, 1.7, 0, -32),
    @('noe_field_close', 1425, 6362, 1.7, 0, -32),
    @('noe_field_50m', 1425, 6300, 50, 0, -30),
    @('noe_forest_close', 3925, 8612, 1.7, 0, -30),
    @('cain_moor_close', 6475, 3562, 1.7, 0, -32),
    @('cain_moor_10m', 6475, 3540, 10, 0, -30),
    @('cain_moor_50m', 6475, 3490, 50, 0, -30),
    @('cain_moor2_close', 3175, 4912, 1.7, 0, -32),
    @('cain_moor2_50m', 3175, 4840, 50, 0, -30),
    @('abel_grass_10m', 1125, 11835, 10, 0, -30)
)
$switchAfter = 5   # after shot 5 (noe_forest_close) the world becomes Kolgujev at pose 6
$switch2After = 10 # after shot 10 Malden (unchanged by the switch: the control row)
$times = @()
$t = 45
for ($i = 0; $i -lt $poses.Count; $i++) {
    $times += $t
    $t += $(if ($i -eq $switchAfter -or $i -eq $switch2After) { 45 } else { 9 })
}
$rest = @()
for ($i = 1; $i -lt $poses.Count; $i++) { $p = $poses[$i]; $rest += "$($p[1]) $($p[2]) $($p[3]) $($p[4]) $($p[5])" }
$common = @{ POSEIDON_NO_LLM = '1'; POSEIDON_LOAD_PREPARSE = '0'; OP_GROVE_GENERATE = '0'; OP_GROVE_CACHE = $(if ($env:OP_GROVE_CACHE) { $env:OP_GROVE_CACHE } else { 'D:\OPBuild\ground-maps\gcache' }); POSEIDON_VSYNC = '0'; POSEIDON_FPS_CAP = '0'; WGR_GPU_REGIONS_ALL = '1';
    POSEIDON_FREEFLY_DRIFT = '0,0,0'; POSEIDON_FREEFLY_AGL = '1'; POSEIDON_FREEFLY_POSES = ($rest -join ';');
    POSEIDON_SHOT_SWITCH_WORLD = "${switchAfter}:Cain;${switch2After}:Abel" }
foreach ($k in $common.Keys) { Set-Item "Env:$k" $common[$k] }
New-Item -ItemType Directory -Force $Out | Out-Null
$compilerNames = @('clang', 'clang-cl', 'clang++', 'cl', 'rustc', 'cargo', 'ninja', 'lld-link', 'link')
for ($rep = 1; $rep -le $Reps; $rep++) {
    foreach ($spec in $Arms) {
        $arm, $envs = $spec.Split('=', 2)
        $keys = @()
        if ($envs -and $envs -ne '-') { foreach ($kv in $envs.Split(',')) { $k, $v = $kv.Split('=', 2); Set-Item "Env:$k" $v; $keys += $k } }
        $dir = Join-Path $Out "${arm}_$rep"
        $last = $poses[$poses.Count - 1][0]
        if (Test-Path (Join-Path $dir "$last.png")) { foreach ($k in $keys) { Remove-Item "Env:$k" -ErrorAction SilentlyContinue }; continue }
        if (Test-Path $dir) { Remove-Item -Recurse -Force $dir }
        New-Item -ItemType Directory -Force $dir | Out-Null
        $trig = @()
        for ($i = 0; $i -lt $poses.Count; $i++) { $trig += "$($times[$i])s:$dir\$($poses[$i][0]).png" }
        $p0 = $poses[0]
        $argv = @('--render=wgpu', '--window', '--width=1280', '--height=720', '--dev', '-nosplash',
            '--test-mission', ('"' + $mission + '"'), '--test-world-freefly', "$($p0[1])", "$($p0[2])", "$($p0[3])", "$($p0[4])", "$($p0[5])",
            '--auto-screenshot', ('"' + ($trig -join ',') + '"'),
            '--capture-metrics', ('"' + (Join-Path $dir 'metrics.json') + '"'),
            '--log-file', ('"' + (Join-Path $dir 'game.log') + '"'), '--log-level', 'info')
        # no compiler beside a timing run (other agents build outside the game lock): wait up to 30 min for 20 quiet s
        $quiet = 0; $waitEnd = (Get-Date).AddMinutes(30)
        while ($quiet -lt 20 -and (Get-Date) -lt $waitEnd) {
            $c = @(Get-Process -ErrorAction SilentlyContinue | Where-Object { $compilerNames -contains $_.Name })
            if ($c.Count -gt 0) { $quiet = 0 } else { $quiet += 2 }
            Start-Sleep -Seconds 2
        }
        Write-Host "$arm rep $rep"
        $t0 = Get-Date
        $p = Start-Process -FilePath $Exe -WorkingDirectory $game -ArgumentList $argv -PassThru `
            -RedirectStandardOutput (Join-Path $dir 'out.txt') -RedirectStandardError (Join-Path $dir 'err.txt')
        $deadline = (Get-Date).AddSeconds($times[$times.Count - 1] + 150)
        # the game never outlives this script (and with it the game lock): 2026-11-18 a killed script left its
        # game running outside the lock. A hard kill of this process skips `finally`: then stop the game's PID by hand.
        try {
            while (-not $p.HasExited) {
                $c = @(Get-Process -ErrorAction SilentlyContinue | Where-Object { $compilerNames -contains $_.Name } | ForEach-Object { $_.Name })
                if ($c.Count -gt 0) { ((Get-Date).ToString('HH:mm:ss') + ' ' + ($c -join ',')) | Add-Content (Join-Path $dir 'COMPILERS') }
                $o = @(Get-Process -ErrorAction SilentlyContinue | Where-Object { $_.Name -eq 'OpenPoseidon' -and $_.Id -ne $p.Id })
                if ($o.Count -gt 0) { 'other game' | Add-Content (Join-Path $dir 'CONTENDED') }
                if ((Get-Date) -gt $deadline) { Stop-Process -Id $p.Id -Force; 'timeout' | Set-Content (Join-Path $dir 'TIMEOUT'); break }
                Start-Sleep -Seconds 2
            }
        } finally {
            if (-not $p.HasExited) { Stop-Process -Id $p.Id -Force -ErrorAction SilentlyContinue }
        }
        "start $($t0.ToString('o'))" | Set-Content (Join-Path $dir 'arm.txt')
        "$spec" | Add-Content (Join-Path $dir 'arm.txt')
        Start-Sleep -Seconds 3
        foreach ($k in $keys) { Remove-Item "Env:$k" -ErrorAction SilentlyContinue }
    }
}
Write-Host 'done'
