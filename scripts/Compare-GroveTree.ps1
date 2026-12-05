# One Grove Studio tree beside our current trees (owner, 2026-11-08: "just add a single groove tree into our game
# next to our other (already newer) trees, and this way we can compare and benchmark").
#
#   .\scripts\Compare-GroveTree.ps1              look: our new oak, beech, birch, spruce and the Grove oak in a row on
#                                                Malden, freefly (mouse/keys move the camera), window 1280x720
#   .\scripts\Compare-GroveTree.ps1 -Bench       benchmark: the same pose with ONLY our oak, then ONLY the Grove oak,
#                                                interleaved -Runs times; prints the GPU frame and colour pass medians
#
# The Grove pack is D:\OpenPoseidonAssets\grove\@OP_GroveTest (grove_oak\oak.p3d, made by
#   grove-studio --headless --preset solstice-poseidon-oak --seed 42 --out ...\grove_oak\oak.p3d --lod all
#   PoseidonTools pbo pack grove_oak ...\@OP_GroveTest\AddOns\grove_oak.pbo --prefix grove_oak).
# It is a local test pack, not shipped: Grove's leaf/bark textures come from Solstice (MIT) and the tree is 482k triangles.
param([switch]$Bench,
      [int]$Runs = 3,
      [string]$Game = 'D:\SteamLibrary\steamapps\common\ARMA Cold War Assault',
      [string]$Pack = 'D:\OpenPoseidonAssets\grove\@OP_GroveTest',
      [string]$Out = 'D:\OpenPoseidonAssets\grove\bench')
$ErrorActionPreference = 'Stop'
$exe = Join-Path $Game 'OpenPoseidon.exe'
$mission = Join-Path $PSScriptRoot 'forest-vox\baeume.abel'
if (-not (Test-Path (Join-Path $Pack 'AddOns\grove_oak.pbo'))) { throw "No Grove pack at $Pack" }
if (Get-Process OpenPoseidon -ErrorAction SilentlyContinue) { throw 'An OpenPoseidon is already running; close it first.' }
$q = [char]34
$ours = @('str dub', 'str buk', 'str briza', 'str smrk')
$grove = 'grove_oak\oak.p3d'

$env:OP_FOREST_TREES = '1'          # our newest (forest-trees) models replace the stock names
$env:POSEIDON_FREEFLY_AGL = '1'
$env:POSEIDON_NO_LLM = '1'
# 16 m apart, one row, centred on x 5094 / z 3850 on Malden, rows going south; the camera stands 45 m north, looking south
$env:POSEIDON_TEST_MODEL_ROW = '16,8,5094,3850,180'
$pose = @('--test-world-freefly', '5094', '3895', '18', '180', '-10')

function Start-Game([string[]]$models, [string[]]$extra) {
    $argv = @('--render=wgpu', '--window', '--width=1280', '--height=720', '--dev', '-nosplash',
        '--mod', ($q + $Pack + $q), '--test-mission', ($q + $mission + $q)) + $pose + $extra
    foreach ($m in $models) {
        $path = if ($m -like '*\*') { $m } else { "data3d\$m.p3d" }
        $argv += @('--test-model', ($q + $path + $q))
    }
    Start-Process -FilePath $exe -WorkingDirectory $Game -ArgumentList $argv -PassThru
}

if (-not $Bench) {
    Write-Host ('Left to right: ' + (($ours + 'GROVE oak') -join ' | '))
    Write-Host ("Game: " + ((Get-Content (Join-Path $Game 'DEPLOYED-FROM.txt') -ErrorAction SilentlyContinue) -join ' '))
    $p = Start-Game ($ours + $grove) @('--test-type', 'screenshot', '--screenshot-delay', '2000000000',
        '--screenshot', ($q + (Join-Path $env:TEMP 'grove-look.png') + $q))
    Write-Host 'Freefly: move with mouse/WASD. Close the game when done.'
    exit 0
}

$env:POSEIDON_VSYNC = '0'; $env:POSEIDON_FPS_CAP = '0'; $env:WGR_GPU_REGIONS_ALL = '1'
New-Item -ItemType Directory -Force $Out | Out-Null
$rows = @()
for ($r = 1; $r -le $Runs; $r++) {
    foreach ($arm in @('ours', 'grove')) {
        $dir = Join-Path $Out "$arm-$r"
        New-Item -ItemType Directory -Force $dir | Out-Null
        $model = if ($arm -eq 'ours') { 'str dub' } else { $grove }
        Write-Host "run $r $arm"
        $p = Start-Game @($model) @('--auto-screenshot', ($q + "30s:$dir\shot.png" + $q),
            '--capture-metrics', ($q + "$dir\metrics.json" + $q), '--log-file', ($q + "$dir\game.log" + $q))
        if (-not $p.WaitForExit(240000)) { Stop-Process -Id $p.Id -Force; 'timeout' | Set-Content "$dir\TIMEOUT"; continue }
        if (-not (Test-Path "$dir\metrics.json")) { continue }
        $j = Get-Content "$dir\metrics.json" -Raw | ConvertFrom-Json
        $g = @{}; foreach ($t in $j.gpu_timings_ms) { $g[$t.name] = $t.milliseconds }
        $rows += [pscustomobject]@{ arm = $arm; run = $r; gpu = $g['GPU frame total']; colour = $g['[container] 3D colour sub-pass']
            fps = $j.cpu_frame_phases_ms.avg_fps }
    }
}
$rows | Format-Table -AutoSize
foreach ($arm in @('ours', 'grove')) {
    $v = @($rows | Where-Object { $_.arm -eq $arm -and $_.gpu -ne $null } | ForEach-Object { [double]$_.gpu } | Sort-Object)
    if ($v.Count) { Write-Host ("{0,-6} GPU frame median {1:N2} ms over {2} runs" -f $arm, $v[[int][math]::Floor($v.Count / 2)], $v.Count) }
}
$rows | ConvertTo-Json | Set-Content (Join-Path $Out 'summary.json')
