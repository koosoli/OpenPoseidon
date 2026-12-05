# ENGINE-PERF runner: Run-OfpPerf.ps1 plus the Whole World (earth, Run-Lawn.ps1's fixture at 46.6N 8.1E) and the
# deterministic firefight (combat: perf_combat.eden from a parked freefly camera, POSEIDON_LOCKSTEP_HZ=30, LOD governor
# pinned). ONE launch per run on one world (Arma 3 Altis / Stratis from the Arma 3 install, or OFP
# Everon) visits the named freefly poses; every pose gets one shot per entry of -States, and the lever (-Lever,
# an env var the code reads per frame) is set to that state before the shot by POSEIDON_SHOT_SETENV, so each pose
# carries a same-exe, same-streaming A/B with its own noise control (repeat a state: 0,1,0,1).
# Every shot writes metrics_<k>.json (GPU regions on, CPU phases over the last 256 frames).
# Run only inside the EXCLUSIVE lock, nothing else compiling:
#   LOCK_OWNER=altis-perf LOCK_KIND=exclusive bash scripts/with-game-lock.sh powershell -NoProfile -File scripts/perf/Run-AltisPerf.ps1 -Out <dir> -Run <name> -World altis ...
param(
    [Parameter(Mandatory)][string]$Out,
    [Parameter(Mandatory)][string]$Run,
    [ValidateSet('altis', 'stratis', 'malden', 'everon', 'earth', 'combat', 'contact')][string]$World = 'everon',
    [string]$Lever = 'ALTIS_PERF_NOOP',
    [string[]]$States = @('0', '0'),
    [string[]]$PoseNames = @(),
    [string]$Exe = '',
    [string]$ExtraEnv = '',
    [int]$Load = 150,
    [int]$Settle = 25,
    [int]$Gap = 10,
    [string]$GroveCache = 'D:\OPBuild\engine-perf\gcache',
    [string]$ClusterCache = 'D:\OPBuild\engine-perf\clcache',
    # a COPY of world-stream (the game writes tiles into it)
    [string]$EarthCache = '',
    # everon: the mission's hour (local lights draw only at night unless they are daylight-visible)
    [int]$Hour = 12,
    [string]$Game = 'D:\SteamLibrary\steamapps\common\ARMA Cold War Assault',
    [string]$Arma3 = 'D:\SteamLibrary\steamapps\common\Arma 3',
    [switch]$Functional   # a look/recipe check, no timings: do not wait for compilers
)
$ErrorActionPreference = 'Stop'
# powershell -File passes "a,b" as one string
$States = @($States | ForEach-Object { $_ -split ',' } | Where-Object { $_ -ne '' })
$PoseNames = @($PoseNames | ForEach-Object { $_ -split ',' } | Where-Object { $_ -ne '' })
$repo =(Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
if (-not $Exe) { $Exe = Join-Path $repo 'dist\x64-win-rwdi\OpenPoseidon.exe' }
$dll = Join-Path (Split-Path $Exe) 'wgpu_renderer.dll'
foreach ($f in $Exe, $dll) { if (-not (Test-Path $f)) { throw "missing $f" } }
$dt = [math]::Abs(((Get-Item $Exe).LastWriteTime - (Get-Item $dll).LastWriteTime).TotalMinutes)
if ($dt -gt 30) { throw "exe and dll differ by $([int]$dt) min: not one build (the development guidelines rule 0)" }
$commit = (git -C $repo rev-parse --short HEAD).Trim()

# X Z Y(AGL) az el (az 0 = +Z)
$worlds = @{
    'altis'   = [ordered]@{
        'kavala'  = '3420 12780 30 50 -9'
        'hills'   = '10500 15000 3 90 -2'
        'forest'  = '14200 20300 2 45 -1'
        'fly300'  = '8000 14500 300 60 -15'
    }
    'stratis' = [ordered]@{
        'marina'  = '2700 5900 20 60 -8'
        'hills'   = '4200 4300 3 30 -2'
        'fly300'  = '3000 4000 300 20 -15'
    }
    'malden'  = [ordered]@{
        'town'    = '3600 7900 25 45 -8'
        'fly300'  = '5000 6000 300 0 -15'
    }
    'everon'  = [ordered]@{
        'town'    = '5120.37 3930.41 1.7 10 2'
        'meadow'  = '8118.37 4108.41 1.7 0 10'
        'forest'  = '5060.37 6040.41 1.7 20 0'
        'aerial'  = '5632.53 4741.74 150 71 -16.7'
    }
    # the Whole World fixture's local frame around 6400 6400 (Run-Lawn.ps1's e150)
    'earth'   = [ordered]@{
        'e150'    = '6400 6400 150 0 -25'
    }
    # deterministic-firefight-bench: 172 m absolute over terrain at 148.8 m
    'combat'  = [ordered]@{
        'fight'   = '6100 6440 23.2 75 -10'
    }
    # contact_player.eden: the player at 5060 3980 and a walking soldier from 5080 4000, seen from a few metres (skinning)
    'contact' = [ordered]@{
        'close'   = '5072 3990 1.7 40 -4'
    }
}
$allPoses = $worlds[$World]
if ($PoseNames.Count -eq 0) { $PoseNames = @($allPoses.Keys) }
$poses = @($PoseNames | ForEach-Object { if (-not $allPoses.Contains($_)) { throw "unknown pose $_" }; , @($_, $allPoses[$_]) })

$compilerNames = @('clang', 'clang-cl', 'clang++', 'cl', 'rustc', 'cargo', 'ninja', 'lld-link', 'link')
$dir = Join-Path $Out $Run
if (Test-Path (Join-Path $dir 'arm.txt')) { Write-Host "skip $Run (done)"; exit 0 }
if (Test-Path $dir) { Remove-Item -Recurse -Force $dir }
New-Item -ItemType Directory -Force $dir | Out-Null
$n = $States.Count
$times = @(); $names = @(); $setenv = @(); $poseList = @()
$t = $Load
$k = 0
for ($p = 0; $p -lt $poses.Count; $p++) {
    if ($p -gt 0) { $t += $Settle }
    for ($s = 0; $s -lt $n; $s++) {
        if ($s -gt 0) { $t += $Gap }
        $times += $t
        $names += "$($poses[$p][0])_${s}_$($States[$s])"
        $next = $States[($s + 1) % $n]
        $setenv += "${k}:$Lever=$next"
        $np = if ($s -lt $n - 1) { $p } else { [math]::Min($p + 1, $poses.Count - 1) }
        $poseList += $poses[$np][1]
        $k++
    }
}
# private user dir: the owner's graphics settings minus VSync and DLSS (this build has none), native render scale
$user = Join-Path $dir 'user'
New-Item -ItemType Directory -Force $user | Out-Null
$gfx = "qualityPreset=4;`nterrainDetail=4;`nobjectLod=4;`nshadowQuality=3;`nparticlesQuality=4;`ngrassQuality=4;`nreflectionQuality=4;`neffectsQuality=3;`nvsync=0;`nfpsCap=0;`nalphaToCoverage=1;`nrenderScale=1.000000;`nmsaaSamples=4;`ndlssMode=-1;`nupscalerQuality=100;`ndepthOfField=2;`nmultitexturing=1;`nversion=4;`n"
[IO.File]::WriteAllText((Join-Path $user 'graphics.cfg'), $gfx)

$envs = @{ POSEIDON_NO_LLM = '1'; POSEIDON_LOAD_PREPARSE = '0'; POSEIDON_VSYNC = '0'; POSEIDON_FPS_CAP = '0';
    WGR_GPU_REGIONS_ALL = '1'; POSEIDON_FREEFLY_DRIFT = '0,0,0'; POSEIDON_FREEFLY_AGL = '1';
    OP_GROVE_CACHE = $GroveCache; OP_GROVE_GENERATE = '0'; $Lever = $States[0]; POSEIDON_USER_DIR = $user;
    WGR_CLUSTER_LOD_CACHE_DIR = $ClusterCache;
    POSEIDON_FREEFLY_POSES = ($poseList -join ';'); POSEIDON_SHOT_SETENV = ($setenv -join ';') }
if ($ExtraEnv) { foreach ($kv in $ExtraEnv.Split(';')) { $kk, $vv = $kv.Split('=', 2); $envs[$kk] = $vv } }
$d2 = $dir.Replace('\', '/')
$trig = (0..($times.Count - 1) | ForEach-Object { "$($times[$_])s:$d2/$($names[$_]).png" }) -join ','
$p0 = $poses[0][1].Split(' ')
$argv = @('--render=wgpu', '--window', '--width=1280', '--height=720', '--dev', '-nosplash')
switch ($World) {
    'everon' {
        $m = Join-Path $Out "mission\ap_h$Hour.eden"
        New-Item -ItemType Directory -Force $m | Out-Null
        $sqm = [IO.File]::ReadAllText((Join-Path $repo 'scripts\forest-vox\perf_field.eden\mission.sqm'))
        [IO.File]::WriteAllText((Join-Path $m 'mission.sqm'), $sqm.Replace('hour=12;', "hour=$Hour;"))
        $argv += @('--test-mission', ('"' + $m + '"'))
    }
    'contact' {
        $argv += @('--test-mission', ('"' + (Join-Path $repo 'tests\perf\missions\contact_player.eden') + '"'))
        $envs['POSEIDON_LOCKSTEP_HZ'] = '30'
    }
    'combat' {
        $argv += @('--test-mission', ('"' + (Join-Path $repo 'tests\perf\missions\perf_combat.eden') + '"'))
        $envs['POSEIDON_LOCKSTEP_HZ'] = '30'; $envs['WGR_LOD_GOVERNOR_RANGE'] = '1'
    }
    'earth' {
        if (-not $EarthCache -or -not (Test-Path $EarthCache)) { throw "earth needs -EarthCache (a copy of world-stream)" }
        $wworld = & (Join-Path $repo 'scripts\Launch-WholeWorld.ps1') -PrepareOnly -CacheDirectory $EarthCache
        $argv += @('--test-mission', ('"' + (Join-Path $EarthCache 'fixture\earth-preview.abel') + '"'),
            '--test-world', ('"' + $wworld + '"'), '--test-world-hour', '12', '--vd', '20000')
        $envs['POSEIDON_WHOLE_WORLD'] = '1'; $envs['POSEIDON_EARTH_LATITUDE'] = '46.6'; $envs['POSEIDON_EARTH_LONGITUDE'] = '8.1'
        $envs['POSEIDON_EARTH_CACHE'] = $EarthCache; $envs['POSEIDON_EARTH_IMAGERY_PROVIDER'] = 'esri'
    }
    default {
        $wrp = @{ altis = 'a3\map_altis\altis.wrp'; stratis = 'a3\map_stratis\stratis.wrp'; malden = 'a3\map_malden\malden.wrp' }[$World]
        $argv += @('--test-mission', ('"' + (Join-Path $Game 'dev-missions\devtest.abel') + '"'), '--test-world', $wrp,
            '--test-world-hour', '10', '--map-archive-root', ('"' + (Join-Path $Arma3 'Addons') + '"'))
    }
}
$argv += @('--test-world-freefly', $p0[0], $p0[1], $p0[2], $p0[3], $p0[4],
    '--auto-screenshot', ('"' + $trig + '"'),
    '--capture-metrics', ('"' + (Join-Path $dir 'metrics.json') + '"'),
    '--log-file', ('"' + (Join-Path $dir 'game.log') + '"'), '--log-level', 'info')
# never beside another game (the owner's included): wait, checking every 60 s
while (@(Get-Process -ErrorAction SilentlyContinue | Where-Object { $_.Name -eq 'OpenPoseidon' }).Count -gt 0) {
    Write-Host 'another OpenPoseidon is running; waiting 60 s'
    Start-Sleep -Seconds 60
}
# no compiler beside a timing run: wait up to 30 min for 20 quiet s
$quiet = 0; $waitEnd = (Get-Date).AddMinutes(30)
while (-not $Functional -and $quiet -lt 20 -and (Get-Date) -lt $waitEnd) {
    $c = @(Get-Process -ErrorAction SilentlyContinue | Where-Object { $compilerNames -contains $_.Name })
    if ($c.Count -gt 0) { $quiet = 0 } else { $quiet += 2 }
    Start-Sleep -Seconds 2
}
Write-Host "== $World $Run, $($times.Count) shots, last at $($times[-1]) s"
foreach ($key in $envs.Keys) { Set-Item "Env:$key" $envs[$key] }
$t0 = Get-Date
$proc = Start-Process -FilePath $Exe -WorkingDirectory $Game -ArgumentList $argv -PassThru `
    -RedirectStandardOutput (Join-Path $dir 'out.txt') -RedirectStandardError (Join-Path $dir 'err.txt')
$deadline = (Get-Date).AddSeconds($times[-1] + 240)
try {
    while (-not $proc.HasExited) {
        $c = @(Get-Process -ErrorAction SilentlyContinue | Where-Object { $compilerNames -contains $_.Name } | ForEach-Object { $_.Name })
        if ($c.Count -gt 0) { ((Get-Date).ToString('HH:mm:ss') + ' ' + ($c -join ',')) | Add-Content (Join-Path $dir 'COMPILERS') }
        $o = @(Get-Process -ErrorAction SilentlyContinue | Where-Object { $_.Name -eq 'OpenPoseidon' -and $_.Id -ne $proc.Id })
        if ($o.Count -gt 0) { 'other game' | Add-Content (Join-Path $dir 'CONTENDED') }
        if ((Get-Date) -gt $deadline) { Stop-Process -Id $proc.Id -Force; 'timeout' | Set-Content (Join-Path $dir 'TIMEOUT'); break }
        Start-Sleep -Seconds 2
    }
} finally {
    if (-not $proc.HasExited) { Stop-Process -Id $proc.Id -Force -ErrorAction SilentlyContinue }
    foreach ($key in $envs.Keys) { Remove-Item "Env:$key" -ErrorAction SilentlyContinue }
}
@("start $($t0.ToString('o'))", "commit $commit", "exe $Exe $((Get-Item $Exe).LastWriteTime.ToString('o'))",
  "world $World run $Run lever=$Lever states=$($States -join ',')",
  ("env " + (($envs.Keys | Sort-Object | ForEach-Object { "$_=$($envs[$_])" }) -join ' ')),
  ("shots " + ($names -join ' '))) | Set-Content (Join-Path $dir 'arm.txt')
Write-Host 'done'
