# GROUND-POM-ALL A/B: ONE launch per arm visits Nogova (the start world), Everon and Malden (POSEIDON_SHOT_SWITCH_WORLD)
# at fixed freefly poses, heights above the ground (POSEIDON_FREEFLY_AGL=1): Malden's mountain rock at 10 m and 2 m on
# its sand-rock edge layers (shshshpi: the rock is the layer's SECOND kind) and on a pure sh cell (control), and the codes that had no parallax before -- Nogova's runway (runpi) and snow (n1), Everon's concrete pad (bpl),
# Malden's concrete (bt). Cells from scripts/ground/ground_code_census.py on the exported 4WVR worlds. Grass blades
# off (WGR_GRASS=0) so the ground shows. Every shot writes its own metrics (GPU region "Terrain: main colour").
# Run only through scripts/with-game-lock.sh (LOCK_KIND=exclusive: timings):
#   LOCK_OWNER=ground-pom-all bash scripts/with-game-lock.sh powershell -File scripts\ground\Capture-GroundPomAll.ps1
# Every launch: POSEIDON_LOAD_PREPARSE=0, a private Grove cache (OP_GROVE_CACHE) with OP_GROVE_GENERATE=0.
# Arms: name=ENV=V,ENV=V ('-' = no extra env).
param(
    [string]$Out = 'D:\OpenPoseidonAssets\captures\ground-pom-all\runs',
    [string[]]$Arms = @('today=WGR_GROUND_POM_ALL=0', 'new=-'),
    [int]$Reps = 1,
    [string]$Exe = '',
    # -Malden: Malden only (perf_abel.abel, no world switch): a wide 50 m view for cost, then the edge-layer rock
    [switch]$Malden
)
$ErrorActionPreference = 'Stop'
if (!$env:LOCK_OWNER) { throw 'Use scripts/with-game-lock.sh' }
$repo = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
if (-not $Exe) { $Exe = Join-Path $repo 'dist\x64-win-rwdi\OpenPoseidon.exe' }
$game = 'D:\SteamLibrary\steamapps\common\ARMA Cold War Assault'
$mission = Join-Path $repo 'tests\perf\missions\perf_town.noe'
# name, X, Z, Y (AGL), azimuth (0 = +Z), elevation; the first is the --test-world-freefly pose (the player stands
# there, so it is a high one)
$poses = @(
    @('noe_runway_50m', 1525, 4650, 50, 0, -30),
    @('noe_runway_2m', 1525, 4760, 2, 0, -32),
    @('noe_snow_2m', 9275, 9775, 2, 104, -32),
    @('eden_pad_2m', 7525, 4110, 2, 0, -32),
    @('abel_mtn_10m', 4616, 10233, 10, 133, -30),
    @('abel_mtn_2m', 4625, 10225, 2, 133, -32),
    @('abel_mtn2_2m', 7675, 6075, 2, 233, -32),
    @('abel_concrete_2m', 10100, 4010, 2, 0, -32),
    @('abel_mtn3_2m', 4475, 9075, 2, 109, -32)
)
$switchAfter = 2  # after shot 2 (noe_snow_2m) Everon at pose 3
$switch2After = 3 # after shot 3 Malden at pose 4
if ($Malden) {
    $mission = Join-Path $repo 'tests\perf\missions\perf_abel.abel'
    $poses = @(
        @('abel_wide_50m', 4580, 10180, 50, 133, -25),
        @('abel_mtn_10m', 4616, 10233, 10, 133, -30),
        @('abel_mtn_2m', 4625, 10225, 2, 133, -32),
        @('abel_mtn2_2m', 7675, 6075, 2, 233, -32)
    )
    $switchAfter = -1
    $switch2After = -1
}
$times = @()
$t = 45
for ($i = 0; $i -lt $poses.Count; $i++) {
    $times += $t
    $t += $(if ($i -eq $switchAfter -or $i -eq $switch2After) { 45 } else { 9 })
}
$rest = @()
for ($i = 1; $i -lt $poses.Count; $i++) { $p = $poses[$i]; $rest += "$($p[1]) $($p[2]) $($p[3]) $($p[4]) $($p[5])" }
$common = @{ POSEIDON_NO_LLM = '1'; POSEIDON_LOAD_PREPARSE = '0'; OP_GROVE_GENERATE = '0'; OP_GROVE_CACHE = $(if ($env:OP_GROVE_CACHE) { $env:OP_GROVE_CACHE } else { 'D:\OPBuild\ground-pom-all\gcache' }); POSEIDON_VSYNC = '0'; POSEIDON_FPS_CAP = '0'; WGR_GPU_REGIONS_ALL = '1';
    WGR_GRASS = '0'; POSEIDON_FREEFLY_DRIFT = '0,0,0'; POSEIDON_FREEFLY_AGL = '1'; POSEIDON_FREEFLY_POSES = ($rest -join ';');
    POSEIDON_SHOT_SWITCH_WORLD = "${switchAfter}:Eden;${switch2After}:Abel" }
if ($Malden) { $common.Remove('POSEIDON_SHOT_SWITCH_WORLD'); Remove-Item Env:POSEIDON_SHOT_SWITCH_WORLD -ErrorAction SilentlyContinue }
# a private cluster-LOD cache (WGR_CLUSTER_LOD_CACHE_DIR): a capture neither reads nor writes the shared one
$common['WGR_CLUSTER_LOD_CACHE_DIR'] = $(if ($env:WGR_CLUSTER_LOD_CACHE_DIR) { $env:WGR_CLUSTER_LOD_CACHE_DIR } else { 'D:\OPBuild\ground-pom-all\clcache' })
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
        $user = Join-Path $dir 'user'
        New-Item -ItemType Directory -Force $user | Out-Null
        $env:POSEIDON_USER_DIR = $user
        [IO.File]::WriteAllText((Join-Path $user 'graphics.cfg'), "qualityPreset=3;`nterrainDetail=4;`nmsaaSamples=4;`ndlssMode=-1;`nvsync=0;`nfpsCap=0;`n")
        $trig = @()
        for ($i = 0; $i -lt $poses.Count; $i++) { $trig += "$($times[$i])s:$dir\$($poses[$i][0]).png" }
        $p0 = $poses[0]
        $argv = @('--render=wgpu', '--window', '--width=1280', '--height=720', '--dev', '-nosplash',
            '--test-mission', ('"' + $mission + '"'), '--test-world-freefly', "$($p0[1])", "$($p0[2])", "$($p0[3])", "$($p0[4])", "$($p0[5])",
            '--auto-screenshot', ('"' + ($trig -join ',') + '"'),
            '--capture-metrics', ('"' + (Join-Path $dir 'metrics.json') + '"'),
            '--log-file', ('"' + (Join-Path $dir 'game.log') + '"'), '--log-level', 'info')
        # no compiler beside a timing run: wait up to 30 min for 20 quiet s
        $quiet = 0; $waitEnd = (Get-Date).AddMinutes(30)
        while ($quiet -lt 20 -and (Get-Date) -lt $waitEnd) {
            $c = @(Get-Process -ErrorAction SilentlyContinue | Where-Object { $compilerNames -contains $_.Name })
            if ($c.Count -gt 0) { $quiet = 0 } else { $quiet += 2 }
            Start-Sleep -Seconds 2
        }
        Write-Host "$arm rep $rep"
        @{ exe = $Exe; exeTime = (Get-Item $Exe).LastWriteTime.ToString('o'); exeHash = (Get-FileHash $Exe).Hash;
           dllHash = (Get-FileHash (Join-Path (Split-Path $Exe) 'wgpu_renderer.dll')).Hash; head = (& git -C $repo rev-parse HEAD); arm = $spec } |
            ConvertTo-Json | Set-Content (Join-Path $dir 'provenance.json')
        $t0 = Get-Date
        $p = Start-Process -FilePath $Exe -WorkingDirectory $game -ArgumentList $argv -PassThru `
            -RedirectStandardOutput (Join-Path $dir 'out.txt') -RedirectStandardError (Join-Path $dir 'err.txt')
        $deadline = (Get-Date).AddSeconds($times[$times.Count - 1] + 150)
        # the game never outlives this script (and with it the game lock)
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
