# ARMA-GROUND-POM A/B: ONE launch per arm per world at fixed freefly poses on the Arma 2 (Takistan), Arma 1 (Sahrani)
# and DayZ (Chernarus+) authored ground, heights above the ground (POSEIDON_FREEFLY_AGL=1): 5 m looking down and
# 2 m grazing on a rock-ish and a soft layer. Poses from the layer census (tile p_<i>-<j>: x = 480 i + 240,
# z = size - 480 j - 240). Grass blades off (WGR_GRASS=0) so the ground shows. Every shot writes its own metrics
# (GPU region "Terrain: main colour").
# Run only through scripts/with-game-lock.sh (LOCK_KIND=exclusive: timings):
#   LOCK_OWNER=arma-pom bash scripts/with-game-lock.sh powershell -File scripts\ground\Capture-ArmaGroundPom.ps1 -World sara
# Every launch: POSEIDON_LOAD_PREPARSE=0, a private Grove cache (OP_GROVE_CACHE) with OP_GROVE_GENERATE=0.
# Arms: name=ENV=V,ENV=V ('-' = no extra env), as ONE string (powershell -File cannot pass an array).
param(
    [ValidateSet('takistan', 'sara', 'chplus')]
    [string]$World = 'sara',
    [string]$Out = 'D:\OpenPoseidonAssets\captures\arma-pom\runs',
    [string]$ArmList = 'off=WGR_ARMA_GROUND_POM=0;on=-',
    [int]$Reps = 1,
    [string]$Exe = '',
    [string]$Hour = '9'
)
$Arms = $ArmList -split ';'
$ErrorActionPreference = 'Stop'
if (!$env:LOCK_OWNER) { throw 'Use scripts/with-game-lock.sh' }
$repo = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$main = (& git -C $repo rev-parse --path-format=absolute --git-common-dir) | Split-Path -Parent
if (-not $Exe) { $Exe = Join-Path $repo 'dist\x64-win-rwdi\OpenPoseidon.exe' }
$game = 'D:\SteamLibrary\steamapps\common\ARMA Cold War Assault'
$mission = Join-Path $game 'dev-missions\devtest.abel'
# name, X, Z, Y (AGL), azimuth (0 = +Z), elevation
switch ($World) {
    'takistan' {
        $wrp = Join-Path $main 'packages\a2-compat\world\takistan\takistan.wrp'
        # --addon-root is not recursive: every Arma 2 / OA leaf directory that holds PBOs
        $corpus = Join-Path $main 'inspiration\officialarma'
        $roots = @(Get-ChildItem $corpus -Directory -Recurse | Where-Object { $_.FullName -match '\\(ALDP_A2|A2SM_)' -and (Get-ChildItem $_.FullName -Filter *.pbo -File | Select-Object -First 1) } | ForEach-Object { $_.FullName })
        $addon = @('--addon-root', ('"' + ($roots -join ';') + '"'))
        $poses = @(
            @('village_5m', 2780, 862, 5, 0, -40),
            @('village_graze_2m', 2780, 850, 2, 0, -12),
            @('mountain_5m', 5700, 5300, 5, 0, -40),
            @('mountain_graze_2m', 5700, 5290, 2, 0, -12)
        )
    }
    'sara' {
        $wrp = Join-Path $main 'packages\a1-compat\world\sara\sara.wrp'
        $addon = @('--addon-root', ('"' + (Join-Path $main 'packages\a1-compat\addons') + '"'))
        $poses = @(
            @('rock_5m', 10800, 14000, 5, 0, -40),
            @('rock_graze_2m', 10800, 13990, 2, 0, -12),
            @('grass_5m', 14640, 14000, 5, 0, -40),
            @('grass_graze_2m', 14640, 13990, 2, 0, -12)
        )
    }
    'chplus' {
        $wrp = Join-Path $main 'packages\dayz-compat\world\chernarusplus\chernarusplus.wrp'
        $addon = @('--addon-root', '"D:\SteamLibrary\steamapps\common\DayZ\Addons"')
        $poses = @(
            @('gravel_5m', 12720, 9360, 5, 0, -40),
            @('gravel_graze_2m', 12720, 9350, 2, 0, -12),
            @('grass_5m', 12720, 5520, 5, 0, -40),
            @('grass_graze_2m', 12720, 5510, 2, 0, -12)
        )
    }
}
$first = $(if ($World -eq 'sara') { 70 } else { 90 })
$times = @()
$t = $first
for ($i = 0; $i -lt $poses.Count; $i++) { $times += $t; $t += 10 }
$rest = @()
for ($i = 1; $i -lt $poses.Count; $i++) { $p = $poses[$i]; $rest += "$($p[1]) $($p[2]) $($p[3]) $($p[4]) $($p[5])" }
$common = @{ POSEIDON_NO_LLM = '1'; POSEIDON_LOAD_PREPARSE = '0'; OP_GROVE_GENERATE = '0'; OP_GROVE_CACHE = $(if ($env:OP_GROVE_CACHE) { $env:OP_GROVE_CACHE } else { 'D:\OPBuild\arma-pom\gcache' }); POSEIDON_VSYNC = '0'; POSEIDON_FPS_CAP = '0'; WGR_GPU_REGIONS_ALL = '1';
    WGR_GRASS = '0'; POSEIDON_FREEFLY_DRIFT = '0,0,0'; POSEIDON_FREEFLY_AGL = '1'; POSEIDON_FREEFLY_POSES = ($rest -join ';');
    WGR_CLUSTER_LOD_CACHE_DIR = 'D:\OPBuild\arma-pom\clcache' }
foreach ($k in $common.Keys) { Set-Item "Env:$k" $common[$k] }
$Out = Join-Path $Out $World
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
        $argv = @('--render=wgpu', '--window', '--width=1280', '--height=720', '--dev', '-nosplash') + $addon + @(
            '--test-mission', ('"' + $mission + '"'), '--test-world', ('"' + $wrp + '"'), '--test-world-hour', $Hour,
            '--test-world-freefly', "$($p0[1])", "$($p0[2])", "$($p0[3])", "$($p0[4])", "$($p0[5])",
            '--auto-screenshot', ('"' + ($trig -join ',') + '"'),
            '--capture-metrics', ('"' + (Join-Path $dir 'metrics.json') + '"'),
            '--log-file', ('"' + (Join-Path $dir 'game.log') + '"'), '--log-level', 'info')
        # never beside another game (the owner's included): wait, checking every 60 s
        while (@(Get-Process -Name OpenPoseidon -ErrorAction SilentlyContinue).Count -gt 0) {
            Write-Host "$(Get-Date -Format HH:mm:ss) another OpenPoseidon is running; waiting"
            Start-Sleep -Seconds 60
        }
        # no compiler beside a timing run: wait up to 30 min for 20 quiet s
        $quiet = 0; $waitEnd = (Get-Date).AddMinutes(30)
        while ($quiet -lt 20 -and (Get-Date) -lt $waitEnd) {
            $c = @(Get-Process -ErrorAction SilentlyContinue | Where-Object { $compilerNames -contains $_.Name })
            if ($c.Count -gt 0) { $quiet = 0 } else { $quiet += 2 }
            Start-Sleep -Seconds 2
        }
        Write-Host "$World $arm rep $rep"
        @{ exe = $Exe; exeTime = (Get-Item $Exe).LastWriteTime.ToString('o'); exeHash = (Get-FileHash $Exe).Hash;
           dllHash = (Get-FileHash (Join-Path (Split-Path $Exe) 'wgpu_renderer.dll')).Hash; head = (& git -C $repo rev-parse HEAD); arm = $spec; world = $World } |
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
                if (Test-Path (Join-Path $dir "$last.png")) { Start-Sleep -Seconds 4; Stop-Process -Id $p.Id -Force -ErrorAction SilentlyContinue; break }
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
