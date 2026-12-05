# EVERON-LOOK A/B (2026-11-21, owner look feedback): the dirt variation (WGR_GROUND_DIRT_VAR), the grass ground's
# desaturation (WGR_GROUND_GRASS_DESAT) and the rebuilt asphalt (WGR_ROAD_ASPHALT2), OFF against ON, at the owner's two
# freefly poses on Everon, a 5 m close-up on the airfield's asphalt road and a 150 m overview. ONE launch per arm
# (perf_field.eden, noon); every pose is an ABSOLUTE freefly position (X Z Y AZ EL, Y = metres above the sea), the
# first is the --test-world-freefly start (a high one: the player stands under it). Grass on (the owner's view).
# Every shot writes its own metrics (GPU regions). Run only through scripts/with-game-lock.sh:
#   LOCK_OWNER=everon-look LOCK_KIND=exclusive bash scripts/with-game-lock.sh powershell -File scripts\ground\Capture-EveronLook.ps1 -Exe <exe> -Mod <@OP_VisualUpgrade dir>
# A private user dir per arm (POSEIDON_USER_DIR: no owner setting is read or written), a private Grove cache
# (OP_GROVE_CACHE) with OP_GROVE_GENERATE=0, a private cluster-LOD cache.
param(
    [string]$Out = 'D:\OpenPoseidonAssets\captures\everon-look\runs',
    [string[]]$Arms = @('off=WGR_GROUND_DIRT_VAR=0,WGR_GROUND_GRASS_DESAT=0,WGR_ROAD_ASPHALT2=0', 'on=-'),
    [int]$Reps = 1,
    [string]$Exe = '',
    # the @OP_VisualUpgrade folder to mount instead of the game folder's (the pack this branch builds)
    [string]$Mod = '',
    [string]$Cache = 'D:\OPBuild\everon-look',
    # arms as one ';'-separated string (powershell -File binds one value per parameter)
    [string]$ArmList = '',
    # a look-only run: do not wait for the compilers of other sessions to go quiet (no timing is read from it)
    [switch]$NoQuiet,
    # seconds after the main loop starts for the first shot, between shots, and the grace before a kill (a loaded
    # machine takes minutes to stream Everon in)
    [int]$FirstShot = 150,
    [int]$Step = 12,
    [int]$Grace = 300
)
$ErrorActionPreference = 'Stop'
if ($ArmList) { $Arms = $ArmList.Split(';') }
if (!$env:LOCK_OWNER) { throw 'Use scripts/with-game-lock.sh' }
$repo = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
if (-not $Exe) { $Exe = Join-Path $repo 'dist\x64-win-rwdi\OpenPoseidon.exe' }
$game = 'D:\SteamLibrary\steamapps\common\ARMA Cold War Assault'
$mission = Join-Path $repo 'tests\perf\missions\perf_field.eden'
$poses = @(
    @('overview_150m', 4950, 11750, 175, 12, -28),
    @('dirt_owner', 5018.82, 12033.21, 49.45, 254.7, -74.5),
    @('road_owner', 4799.01, 11940.24, 49.45, 182.6, -52.8),
    @('road_5m', 4883.6, 11660, 29.7, 171, -30)
)
$times = @()
$t = $FirstShot
for ($i = 0; $i -lt $poses.Count; $i++) { $times += $t; $t += $Step }
$rest = @()
for ($i = 1; $i -lt $poses.Count; $i++) { $p = $poses[$i]; $rest += "$($p[1]) $($p[2]) $($p[3]) $($p[4]) $($p[5])" }
$common = @{ POSEIDON_NO_LLM = '1'; POSEIDON_LOAD_PREPARSE = '0'; OP_GROVE_GENERATE = '0'; OP_GROVE_CACHE = (Join-Path $Cache 'gcache');
    POSEIDON_VSYNC = '0'; POSEIDON_FPS_CAP = '0'; WGR_GPU_REGIONS_ALL = '1';
    POSEIDON_FREEFLY_DRIFT = '0,0,0'; POSEIDON_FREEFLY_POSES = ($rest -join ';');
    WGR_CLUSTER_LOD_CACHE_DIR = (Join-Path $Cache 'clcache') }
foreach ($k in $common.Keys) { Set-Item "Env:$k" $common[$k] }
Remove-Item Env:POSEIDON_FREEFLY_AGL -ErrorAction SilentlyContinue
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
        if ($Mod) { $argv += @('--mod', ('"' + $Mod + '"')) }
        # no compiler beside a timing run: wait up to 30 min for 20 quiet s
        $quiet = $(if ($NoQuiet) { 20 } else { 0 }); $waitEnd = (Get-Date).AddMinutes(30)
        while ($quiet -lt 20 -and (Get-Date) -lt $waitEnd) {
            $c = @(Get-Process -ErrorAction SilentlyContinue | Where-Object { $compilerNames -contains $_.Name })
            if ($c.Count -gt 0) { $quiet = 0 } else { $quiet += 2 }
            Start-Sleep -Seconds 2
        }
        Write-Host "$arm rep $rep"
        @{ exe = $Exe; exeTime = (Get-Item $Exe).LastWriteTime.ToString('o'); exeHash = (Get-FileHash $Exe).Hash;
           dllHash = (Get-FileHash (Join-Path (Split-Path $Exe) 'wgpu_renderer.dll')).Hash; head = (& git -C $repo rev-parse HEAD); arm = $spec; mod = $Mod } |
            ConvertTo-Json | Set-Content (Join-Path $dir 'provenance.json')
        $t0 = Get-Date
        $p = Start-Process -FilePath $Exe -WorkingDirectory $game -ArgumentList $argv -PassThru `
            -RedirectStandardOutput (Join-Path $dir 'out.txt') -RedirectStandardError (Join-Path $dir 'err.txt')
        $deadline = (Get-Date).AddSeconds($times[$times.Count - 1] + $Grace)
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
