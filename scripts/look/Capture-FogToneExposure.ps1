# FOG-TONE-EXPOSURE A/B (visual-gap audit items 2, 3, 7): WGR_FROXEL_FOG, WGR_TONEMAP=agx and WGR_LOCAL_EXPOSURE,
# each OFF against ON at the SAME pose in ONE launch per scene (POSEIDON_SHOT_SETENV flips the switches between shots;
# all three are re-read every frame). Per pose the states run in an A B B A order, so every shot pair gives a GPU
# delta both ways round (AB/BA) from one streaming state. Every shot writes its own metrics (GPU regions: the froxel
# volume is timed inside "GodRays", local exposure inside "TonemapResolve").
#   LOCK_OWNER=fog-tone LOCK_KIND=exclusive bash scripts/with-game-lock.sh powershell -File scripts\look\Capture-FogToneExposure.ps1 -Scenes fognight,dawn
# Freefly, windowed 1280x720 (the development guidelines 1e). The cockpit scene is MISSION MODE (a cockpit LOD cannot be reached in
# freefly; the aircraft is re-posted every frame by its init.sqs). A private user dir per launch (no owner setting
# is read or written), a private Grove cache (OP_GROVE_CACHE) with OP_GROVE_GENERATE=0, a private cluster-LOD cache.
param(
    [string]$Scenes = 'fognight,dawn,noon,house,cockpit',
    [string]$Out = 'D:\OpenPoseidonAssets\captures\fog-tonemap-exposure\runs',
    [string]$Missions = 'D:\OPBuild\fog-tone\missions',
    [string]$Cache = 'D:\OPBuild\fog-tone',
    [string]$Exe = '',
    [int]$Rep = 1,
    [int]$Step = 8,
    [int]$Settle = 6,
    [int]$Grace = 240,
    # override every scene's state list, e.g. 'base,agx,agx,base' (a tonemap-only A/B)
    [string]$States = ''
)
$ErrorActionPreference = 'Stop'
if (!$env:LOCK_OWNER) { throw 'Use scripts/with-game-lock.sh' }
$repo = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
if (-not $Exe) { $Exe = Join-Path $repo 'dist\x64-win-rwdi\OpenPoseidon.exe' }
$game = 'D:\SteamLibrary\steamapps\common\ARMA Cold War Assault'
$state = @{
    base   = @{ WGR_TONEMAP = 'hable'; WGR_FROXEL_FOG = '0'; WGR_LOCAL_EXPOSURE = '0' }
    agx    = @{ WGR_TONEMAP = 'agx'; WGR_FROXEL_FOG = '0'; WGR_LOCAL_EXPOSURE = '0' }
    froxel = @{ WGR_TONEMAP = 'hable'; WGR_FROXEL_FOG = '1'; WGR_LOCAL_EXPOSURE = '0' }
    le     = @{ WGR_TONEMAP = 'hable'; WGR_FROXEL_FOG = '0'; WGR_LOCAL_EXPOSURE = '1' }
    all    = @{ WGR_TONEMAP = 'agx'; WGR_FROXEL_FOG = '1'; WGR_LOCAL_EXPOSURE = '1' }
}
# name, X, Z, Y, azimuth (0 = +Z), elevation. agl = Y is metres above the ground.
$sceneTable = @{
    fognight = @{ mission = 'fognight.eden'; agl = $false; first = 120; states = @('base', 'froxel', 'froxel', 'base', 'agx', 'all')
        poses = @(@('headlights', 5086, 4036, 19.5, 180, -6), @('town', 5100, 4078, 34, 195, -14)) }
    dawn = @{ mission = 'dawn.eden'; agl = $false; first = 120; states = @('base', 'froxel', 'froxel', 'base', 'agx', 'le', 'all')
        poses = @(@('valley_overview', 4950, 11750, 175, 12, -28), @('valley_low', 4950, 11750, 45, 12, -4)) }
    noon = @{ mission = 'noon.eden'; agl = $true; first = 120; states = @('base', 'agx', 'le', 'le', 'agx', 'base', 'all')
        poses = @(@('forest', 5060.37, 6040.41, 1.7, 20, 0), @('forest_up', 5060.37, 6040.41, 1.7, 20, 18), @('town', 5120.37, 3930.41, 1.7, 10, 2)) }
    house = @{ mission = 'house.eden'; agl = $true; first = 100; states = @('base', 'le', 'le', 'base', 'agx', 'all')
        poses = @(@('interior', 7052, 6500, 2.0, 270, -3)) }
    cockpit = @{ mission = 'cockpit.abel'; agl = $false; first = 45; freefly = $false; states = @('base', 'le', 'le', 'base', 'agx', 'all')
        poses = @(@('cockpit', 0, 0, 0, 0, 0)) }
}
$compilerNames = @('clang', 'clang-cl', 'clang++', 'cl', 'rustc', 'cargo', 'ninja', 'lld-link', 'link')
foreach ($sceneName in $Scenes.Split(',')) {
    $sc = $sceneTable[$sceneName]
    if (-not $sc) { throw "unknown scene $sceneName" }
    if ($States) { $sc.states = $States.Split(',') }
    $useFreefly = -not ($sc.ContainsKey('freefly') -and -not $sc.freefly)
    $shots = @()
    $t = $sc.first
    foreach ($p in $sc.poses) {
        if ($shots.Count -gt 0) { $t += $Settle }
        $i = 0
        foreach ($s in $sc.states) {
            $shots += , @("$($p[0])_$($i)_$s", $p, $s, $t)
            $t += $Step
            $i++
        }
    }
    $dir = Join-Path $Out "${sceneName}_$Rep"
    if (Test-Path (Join-Path $dir 'arm.txt')) { Write-Host "skip $sceneName (done)"; continue }
    if (Test-Path $dir) { Remove-Item -Recurse -Force $dir }
    New-Item -ItemType Directory -Force $dir | Out-Null
    $user = Join-Path $dir 'user'
    New-Item -ItemType Directory -Force $user | Out-Null
    [IO.File]::WriteAllText((Join-Path $user 'graphics.cfg'), "qualityPreset=3;`nterrainDetail=4;`nmsaaSamples=4;`ndlssMode=-1;`nvsync=0;`nfpsCap=0;`n")
    $poseList = @(); $setenv = @()
    for ($k = 0; $k -lt $shots.Count; $k++) {
        $next = $shots[[math]::Min($k + 1, $shots.Count - 1)]
        $np = $next[1]
        $poseList += "$($np[1]) $($np[2]) $($np[3]) $($np[4]) $($np[5])"
        foreach ($kv in $state[$next[2]].GetEnumerator()) { $setenv += "${k}:$($kv.Key)=$($kv.Value)" }
    }
    $envs = @{ POSEIDON_NO_LLM = '1'; POSEIDON_LOAD_PREPARSE = '0'; OP_GROVE_GENERATE = '0'; OP_GROVE_CACHE = (Join-Path $Cache 'gcache');
        POSEIDON_VSYNC = '0'; POSEIDON_FPS_CAP = '0'; WGR_GPU_REGIONS_ALL = '1'; POSEIDON_USER_DIR = $user;
        POSEIDON_FREEFLY_DRIFT = '0,0,0'; POSEIDON_FREEFLY_POSES = ($poseList -join ';'); POSEIDON_SHOT_SETENV = ($setenv -join ';');
        WGR_CLUSTER_LOD_CACHE_DIR = (Join-Path $Cache 'clcache') }
    foreach ($kv in $state[$shots[0][2]].GetEnumerator()) { $envs[$kv.Key] = $kv.Value }
    if ($sc.agl) { $envs['POSEIDON_FREEFLY_AGL'] = '1' } else { Remove-Item Env:POSEIDON_FREEFLY_AGL -ErrorAction SilentlyContinue }
    foreach ($k in $envs.Keys) { Set-Item "Env:$k" $envs[$k] }
    $trig = @($shots | ForEach-Object { "$($_[3])s:$dir\$($_[0]).png" })
    $p0 = $shots[0][1]
    $argv = @('--render=wgpu', '--window', '--width=1280', '--height=720', '--dev', '-nosplash',
        '--test-mission', ('"' + (Join-Path $Missions $sc.mission) + '"'))
    if ($useFreefly) { $argv += @('--test-world-freefly', "$($p0[1])", "$($p0[2])", "$($p0[3])", "$($p0[4])", "$($p0[5])") }
    $argv += @('--auto-screenshot', ('"' + ($trig -join ',') + '"'),
        '--capture-metrics', ('"' + (Join-Path $dir 'metrics.json') + '"'),
        '--log-file', ('"' + (Join-Path $dir 'game.log') + '"'), '--log-level', 'info')
    while (@(Get-Process -Name OpenPoseidon -ErrorAction SilentlyContinue).Count -gt 0) {
        Write-Host "$(Get-Date -Format HH:mm:ss) another OpenPoseidon is running; waiting"
        Start-Sleep -Seconds 60
    }
    $quiet = 0; $waitEnd = (Get-Date).AddMinutes(30)
    while ($quiet -lt 20 -and (Get-Date) -lt $waitEnd) {
        $c = @(Get-Process -ErrorAction SilentlyContinue | Where-Object { $compilerNames -contains $_.Name })
        if ($c.Count -gt 0) { $quiet = 0 } else { $quiet += 2 }
        Start-Sleep -Seconds 2
    }
    Write-Host "$sceneName rep $Rep ($($shots.Count) shots)"
    @{ exe = $Exe; exeTime = (Get-Item $Exe).LastWriteTime.ToString('o'); exeHash = (Get-FileHash $Exe).Hash;
        dllHash = (Get-FileHash (Join-Path (Split-Path $Exe) 'wgpu_renderer.dll')).Hash; head = (& git -C $repo rev-parse HEAD);
        scene = $sceneName; shots = @($shots | ForEach-Object { @{ name = $_[0]; state = $_[2]; t = $_[3] } }) } |
        ConvertTo-Json -Depth 4 | Set-Content (Join-Path $dir 'provenance.json')
    $t0 = Get-Date
    $proc = Start-Process -FilePath $Exe -WorkingDirectory $game -ArgumentList $argv -PassThru `
        -RedirectStandardOutput (Join-Path $dir 'out.txt') -RedirectStandardError (Join-Path $dir 'err.txt')
    $last = $shots[$shots.Count - 1]
    $deadline = (Get-Date).AddSeconds($last[3] + $Grace)
    try {
        while (-not $proc.HasExited) {
            $c = @(Get-Process -ErrorAction SilentlyContinue | Where-Object { $compilerNames -contains $_.Name } | ForEach-Object { $_.Name })
            if ($c.Count -gt 0) { ((Get-Date).ToString('HH:mm:ss') + ' ' + ($c -join ',')) | Add-Content (Join-Path $dir 'COMPILERS') }
            $o = @(Get-Process -ErrorAction SilentlyContinue | Where-Object { $_.Name -eq 'OpenPoseidon' -and $_.Id -ne $proc.Id })
            if ($o.Count -gt 0) { 'other game' | Add-Content (Join-Path $dir 'CONTENDED') }
            if ((Get-Date) -gt $deadline) { Stop-Process -Id $proc.Id -Force; 'timeout' | Set-Content (Join-Path $dir 'TIMEOUT'); break }
            if (Test-Path (Join-Path $dir "$($last[0]).png")) { Start-Sleep -Seconds 4; Stop-Process -Id $proc.Id -Force -ErrorAction SilentlyContinue; break }
            Start-Sleep -Seconds 2
        }
    } finally {
        if (-not $proc.HasExited) { Stop-Process -Id $proc.Id -Force -ErrorAction SilentlyContinue }
    }
    "start $($t0.ToString('o'))" | Set-Content (Join-Path $dir 'arm.txt')
    foreach ($k in $envs.Keys) { Remove-Item "Env:$k" -ErrorAction SilentlyContinue }
    Start-Sleep -Seconds 3
}
Write-Host 'done'
