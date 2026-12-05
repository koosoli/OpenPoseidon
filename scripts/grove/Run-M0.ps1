# GROVE-P0 / M0 baseline: ONE launch per arm and rep, four parked OFF-GRID poses each (stand, inside, close, edge),
# then three revisits of "inside" that sweep the shadow cluster budget (WGR_CLUSTER_LOD_SHADOW_PX, polled per frame).
# 14 launches by default (docs/handover/GROVE-PERF-PLAN.md section 6, M0):
#   harness (1280x720, MSAA 1x, TAAU): vanilla, swv, grove x 3 reps, interleaved A B C A B C A B C   = 9
#   harness, MSAA 4x (ties to t7): grove x 1                                                         = 1
#   owner configuration (graphics.cfg untouched, OWNER_GFX=1): vanilla, grove x 2                    = 4
# NOT run by this commit. Run it only inside the EXCLUSIVE lock, with nothing else compiling:
#   LOCK_OWNER=grove-p0 LOCK_KIND=exclusive bash scripts/with-game-lock.sh powershell -NoProfile -File scripts/grove/Run-M0.ps1 -Out D:\OpenPoseidonAssets\captures\perf-grove-p0\m0
# Needs: dist\x64-win-rwdi\OpenPoseidon.exe + wgpu_renderer.dll from ONE commit (Run-M0 refuses otherwise),
# the Grove pack dir (-GrovePack, holds @OP_GroveTrees), the retail game folder.
# Arms:
#   vanilla = OP_HEDGES=0 (TreeSets kStock: no pack model redirects at all)
#   swv     = OP_TREES=0 OP_FOREST_TREES=0 OP_FAB_TREES=0 (kSwv: the current per-tree pack)
#   grove   = @OP_GroveTrees mounted + OP_GROVE_TREES=1 OP_FOREST_TREES=0 (as t7/h12_gocc_1)
# A rep is VOID (written to VOID in its folder) when: a compiler/cargo runs during it (COMPILERS), another game runs
# (CONTENDED), the launch times out, or the census printed VOID (dropped clusters/records) in err.txt.
param(
    [Parameter(Mandatory)][string]$Out,
    [string]$GrovePack = 'D:\OPBuild\grove-bark\packs\gbark',
    [string]$Game = 'D:\SteamLibrary\steamapps\common\ARMA Cold War Assault',
    [string]$Mods = 'D:\OPBuild\feat-forest-trees\dist\x64-win-rwdi\assets\Mods',
    [int]$Reps = 3,
    [int]$Hour = 12,
    [int]$LoadSeconds = 75,      # loading takes about 60 s; the first shot lands after it
    [switch]$SkipOwner,
    [switch]$DryRun              # print the launch plan and the command lines, start nothing
)
$ErrorActionPreference = 'Stop'
$repo = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
$exe = Join-Path $repo 'dist\x64-win-rwdi\OpenPoseidon.exe'
$dll = Join-Path $repo 'dist\x64-win-rwdi\wgpu_renderer.dll'
if (-not $DryRun) {
    foreach ($f in $exe, $dll) { if (-not (Test-Path $f)) { throw "missing $f" } }
    $dt = [math]::Abs(((Get-Item $exe).LastWriteTime - (Get-Item $dll).LastWriteTime).TotalMinutes)
    if ($dt -gt 30) { throw "exe and dll differ by $([int]$dt) min: not one build (the development guidelines rule 0)" }
}
$commit = (git -C $repo rev-parse --short HEAD).Trim()

# Off-grid poses: x/z carry a fractional part so no pose sits on a sky-snap boundary (GROVE-S0-SKY-CACHE.md,
# run c: whole metres flip the snapped view and redraw the interior sky layers every frame).
# POSEIDON_FREEFLY_AGL=1: Y is metres above the ground under the camera. Eye 1.7 m everywhere.
# The stand pose is the --test-world-freefly start; the list is reached after shot k (0-based): inside, close, edge,
# then inside again for the shadow-PX sweep.
$start = @('5060.37', '6040.41', '1.7', '20', '0')
$poses = @('5077.43 6040.61 1.7 100 0', '5062.29 6045.19 1.7 200 0', '5025.31 4000.47 1.7 0 0',
           '5077.43 6040.61 1.7 100 0', '5077.43 6040.61 1.7 100 0', '5077.43 6040.61 1.7 100 0')
$names = 'stand', 'inside', 'close', 'edge', 'inside_spx_a', 'inside_spx_b', 'inside_spx_c'
$spxDefault = '4'   # WGR_CLUSTER_LOD_SHADOW_PX default; shots 4..6 revisit inside at these (grove arms only)
$sweep = @{ 3 = '1'; 4 = '8'; 5 = '16' }   # applied after shot k, so shot k+1 sees it
$gap = 14           # seconds between shots (each shot stalls ~170 ms; sky layers and LOD settle)

function Get-Specs {
    $mk = { param($name, $pack, $envs, $msaa, $owner) [pscustomobject]@{ Name = $name; Pack = $pack; Env = $envs; Msaa = $msaa; Owner = $owner } }
    $van = @{ OP_HEDGES = '0' }
    $swv = @{ OP_TREES = '0'; OP_FOREST_TREES = '0'; OP_FAB_TREES = '0' }
    $gro = @{ OP_GROVE_TREES = '1'; OP_FOREST_TREES = '0' }
    $s = @()
    for ($r = 1; $r -le $Reps; $r++) {
        $s += & $mk "vanilla_msaa1_r$r" '-' $van 1 $false
        $s += & $mk "swv_msaa1_r$r" '-' $swv 1 $false
        $s += & $mk "grove_msaa1_r$r" $GrovePack $gro 1 $false
    }
    $s += & $mk 'grove_msaa4_r1' $GrovePack $gro 4 $false
    if (-not $SkipOwner) {
        for ($r = 1; $r -le 2; $r++) {
            $s += & $mk "vanilla_owner_r$r" '-' $van 0 $true
            $s += & $mk "grove_owner_r$r" $GrovePack $gro 0 $true
        }
    }
    $s
}

$cfg = Join-Path $env:APPDATA 'CWR\graphics.cfg'
$bak = "$cfg.m0bak"
function Set-Msaa([int]$n) {
    # graphics.cfg wins over WGR_MSAA (SeedRendererEnvFromGraphicsConfig), so the harness arms edit it and
    # restore it afterwards. A leftover .m0bak from a crashed run is restored first.
    if (Test-Path $bak) { Copy-Item $bak $cfg -Force; Remove-Item $bak }
    if ($n -le 0) { return }
    if (Test-Path $cfg) {
        Copy-Item $cfg $bak -Force
        (Get-Content $cfg -Raw) -replace 'msaaSamples=\d+;', "msaaSamples=$n;" | Set-Content -Encoding ascii $cfg
    }
}

# Mission with hour set; the player stands in the Everon forest field mission used by the t7 runs.
$m = Join-Path $Out "mission\gs_h$Hour.eden"
$sqm = Join-Path $repo 'scripts\forest-vox\perf_field.eden\mission.sqm'
$compilerNames = @('clang', 'clang-cl', 'clang++', 'cl', 'rustc', 'cargo', 'ninja', 'lld-link', 'link')
$specs = Get-Specs
$times = 0..6 | ForEach-Object { $LoadSeconds + $_ * $gap }
Write-Host "M0: $($specs.Count) launches, commit $commit, shots at $($times -join ',') s"
if ($DryRun) { $specs | Format-Table Name, Msaa, Owner, Pack -AutoSize | Out-String | Write-Host }
if (-not $DryRun) {
    New-Item -ItemType Directory -Force $m | Out-Null
    (Get-Content $sqm -Raw).Replace('hour=12', "hour=$Hour") | Set-Content -Encoding ascii (Join-Path $m 'mission.sqm')
    "~2`r`nplayer setPos [6532, 6466, 0]`r`n" | Set-Content -Encoding ascii (Join-Path $m 'init.sqs')
}
$base = @()
foreach ($p in @('@OP_VisualUpgrade', '@OP_ForestGround', '@OP_FabForest')) { $d = Join-Path $Mods $p; if (Test-Path $d) { $base += $d } }

try {
    foreach ($spec in $specs) {
        $dir = Join-Path $Out $spec.Name
        if (Test-Path (Join-Path $dir 'arm.txt')) { Write-Host "skip $($spec.Name) (done)"; continue }
        $isGrove = $spec.Name -like 'grove*'
        $nShots = if ($isGrove) { 7 } else { 4 }
        $envs = @{ POSEIDON_NO_LLM = '1'; POSEIDON_VSYNC = '0'; POSEIDON_FPS_CAP = '0'; WGR_GPU_REGIONS_ALL = '1';
            WGR_TREE_CENSUS = '1'; WGR_SLOW_BLOCK_MS = '30'; POSEIDON_FREEFLY_DRIFT = '0,0,0'; POSEIDON_LOD_FIX = '0.05';
            POSEIDON_FREEFLY_AGL = '1';
            POSEIDON_FREEFLY_POSES = ($poses[0..($nShots - 2)] -join ';') }
        if ($isGrove) {
            $envs['POSEIDON_SHOT_SETENV'] = (($sweep.Keys | Sort-Object | ForEach-Object { "${_}:WGR_CLUSTER_LOD_SHADOW_PX=$($sweep[$_])" }) -join ';')
        }
        if ($spec.Owner) { $envs['OWNER_GFX'] = '1' } else { $envs['WGR_MSAA'] = "$($spec.Msaa)" }
        foreach ($k in $spec.Env.Keys) { $envs[$k] = $spec.Env[$k] }
        $modList = @($base)
        if ($spec.Pack -ne '-') { $modList += @(Get-ChildItem -Directory $spec.Pack -Filter '@OP_*' | ForEach-Object { $_.FullName }) }
        # Screenshot paths: forward slashes, no embedded quotes (the trigger list is comma/colon separated).
        $d2 = $dir.Replace('\', '/')
        $trig = (0..($nShots - 1) | ForEach-Object { "$($times[$_])s:$d2/$($names[$_]).png" }) -join ','
        $argv = @('--render=wgpu', '--window', '--width=1280', '--height=720', '--dev', '-nosplash',
            '--test-mission', ('"' + $m + '"'),
            '--test-world-freefly', $start[0], $start[1], $start[2], $start[3], $start[4],
            '--auto-screenshot', $trig,
            '--capture-metrics', ('"' + (Join-Path $dir 'metrics.json') + '"'),
            '--log-file', ('"' + (Join-Path $dir 'game.log') + '"'), '--log-level', 'info',
            '--mod', ('"' + ($modList -join ';') + '"'))
        Write-Host "== $($spec.Name)  msaa=$($spec.Msaa) owner=$($spec.Owner)"
        if ($DryRun) { Write-Host "   $exe $($argv -join ' ')"; continue }
        New-Item -ItemType Directory -Force $dir | Out-Null
        Set-Msaa $(if ($spec.Owner) { 0 } else { $spec.Msaa })
        foreach ($k in $envs.Keys) { Set-Item "Env:$k" $envs[$k] }
        $t0 = Get-Date
        $p = Start-Process -FilePath $exe -WorkingDirectory $Game -ArgumentList $argv -PassThru `
            -RedirectStandardOutput (Join-Path $dir 'out.txt') -RedirectStandardError (Join-Path $dir 'err.txt')
        $deadline = (Get-Date).AddSeconds($times[$nShots - 1] + 90)
        while (-not $p.HasExited) {
            $c = @(Get-Process -ErrorAction SilentlyContinue | Where-Object { $compilerNames -contains $_.Name -or $_.Name -like 'wgpu_renderer-*' } | ForEach-Object { $_.Name })
            if ($c.Count -gt 0) { ((Get-Date).ToString('HH:mm:ss') + ' ' + ($c -join ',')) | Add-Content (Join-Path $dir 'COMPILERS') }
            $o = @(Get-Process -ErrorAction SilentlyContinue | Where-Object { $_.Name -eq 'OpenPoseidon' -and $_.Id -ne $p.Id })
            if ($o.Count -gt 0) { 'other game' | Add-Content (Join-Path $dir 'CONTENDED') }
            if ((Get-Date) -gt $deadline) { Stop-Process -Id $p.Id -Force; 'timeout' | Set-Content (Join-Path $dir 'TIMEOUT'); break }
            Start-Sleep -Seconds 2
        }
        foreach ($k in $envs.Keys) { Remove-Item "Env:$k" -ErrorAction SilentlyContinue }
        $void = @()
        foreach ($f in 'COMPILERS', 'CONTENDED', 'TIMEOUT') { if (Test-Path (Join-Path $dir $f)) { $void += $f } }
        if ((Test-Path (Join-Path $dir 'err.txt')) -and (Select-String -Path (Join-Path $dir 'err.txt') -Pattern '\[tree-census\].*VOID' -Quiet)) { $void += 'census-dropped' }
        if ($void.Count -gt 0) { ($void -join ',') | Set-Content (Join-Path $dir 'VOID'); Write-Host "   VOID: $($void -join ',')" }
        @("start $($t0.ToString('o'))", "commit $commit", "arm $($spec.Name)",
          ("env " + (($envs.Keys | Sort-Object | ForEach-Object { "$_=$($envs[$_])" }) -join ' ')),
          "pack $($spec.Pack)") | Set-Content (Join-Path $dir 'arm.txt')
        Set-Msaa 0
        Start-Sleep -Seconds 3
    }
} finally {
    if (-not $DryRun) { Set-Msaa 0 }
}
Write-Host 'done. Per-rep medians: python scripts/grove/regions.py <out>/*/metrics_*.json ; census: Select-String [tree-census] <out>/*/err.txt'
