# FABLEFLIGHT island regression (design notes, section 4): Everon at fixed freefly
# poses, 1280x720 windowed, POSEIDON_WHOLE_WORLD unset. Two shots (a near ground view, an aerial view), GPU frame
# totals on stderr (WGR_GPU_SPIKE_MS=0), engine.log for the "new code did not run" count. Nothing is written into
# the game folder; -Exe picks the binary (the game folder's for "before", dist\ for "after").
#   LOCK_OWNER=fableflight bash scripts/with-game-lock.sh powershell -File scripts/Capture-IslandRegression.ps1 -Tag everon-after
param([Parameter(Mandatory)][string]$Tag, [string]$Exe = '', [string]$Set = '', [int]$TimeoutSec = 240,
      [string]$Mission = 'dev-missions/freefly-lights.eden', [int]$Hour = 13,
      [string]$Pose = '5060 4100 40 200 -12', [string]$Pose2 = '4700 3600 350 40 -22',
      [string]$Out = 'D:\OpenPoseidonAssets\captures\fableflight',
      [string]$GameDir = 'D:\SteamLibrary\steamapps\common\ARMA Cold War Assault')
$ErrorActionPreference = 'Stop'
if (!$env:LOCK_OWNER) { throw 'Use scripts/with-game-lock.sh' }
$root = Split-Path $PSScriptRoot -Parent
if (!$Exe) { $Exe = Join-Path $root 'dist\x64-win-rwdi\OpenPoseidon.exe' }
$outDir = Join-Path $Out $Tag
if (Test-Path $outDir) { Remove-Item -Recurse -Force $outDir }
$user = Join-Path $outDir 'user'
New-Item -ItemType Directory -Force $user | Out-Null
[IO.File]::WriteAllText((Join-Path $user 'graphics.cfg'), "qualityPreset=3;`nterrainDetail=4;`nmsaaSamples=4;`ndlssMode=-1;`nvsync=0;`n")
$env:POSEIDON_USER_DIR = $user
Remove-Item Env:POSEIDON_WHOLE_WORLD -ErrorAction SilentlyContinue
$env:WGR_GPU_SPIKE_MS = '0'
$env:POSEIDON_FREEFLY_POSES = $Pose2
foreach ($kv in ($Set -split ';' | Where-Object { $_ })) {
    $k, $v = $kv -split '=', 2
    Set-Item -Path ("Env:" + $k.Trim()) -Value $v.Trim()
}
$log = Join-Path $outDir 'engine.log'
$shots = ('45s:' + (Join-Path $outDir 'near.png')) + ',' + ('75s:' + (Join-Path $outDir 'aerial.png'))
$argv = @('--render', 'wgpu', '--window', '--no-dev', '--width', '1280', '--height', '720',
          '--test-mission', ('"' + (Join-Path $root $Mission) + '"'), '--test-world-hour', "$Hour",
          '--test-world-freefly') + @($Pose -split '\s+' | Where-Object { $_ }) +
        @('--auto-screenshot', ('"' + $shots + '"'), '--log-file', ('"' + $log + '"'))
@{exe = $Exe; exeHash = (Get-FileHash $Exe).Hash; dllHash = (Get-FileHash (Join-Path (Split-Path $Exe) 'wgpu_renderer.dll')).Hash
  head = (& git -C $root rev-parse HEAD); set = $Set; argv = $argv } | ConvertTo-Json | Set-Content (Join-Path $outDir 'provenance.json')
$p = Start-Process -FilePath $Exe -WorkingDirectory $GameDir -WindowStyle Hidden -PassThru -ArgumentList $argv `
     -RedirectStandardOutput (Join-Path $outDir 'stdout.txt') -RedirectStandardError (Join-Path $outDir 'stderr.txt')
$null = $p.Handle
try {
    # the run ends itself only on a test end; the two timed shots are done by 80 s
    $deadline = (Get-Date).AddSeconds($TimeoutSec)
    while (!$p.HasExited -and (Get-Date) -lt $deadline -and !(Test-Path (Join-Path $outDir 'aerial.png'))) { Start-Sleep -Milliseconds 500 }
    Start-Sleep -Seconds 3
} finally { if (!$p.HasExited) { $p.Kill() } }
$count = 0
if (Test-Path $log) { $count = @(Select-String -LiteralPath $log -Pattern 'Earth vector|Earth live weather|EarthVector|OpenFreeMap').Count }
"new-code log lines: $count" | Tee-Object (Join-Path $outDir 'run.txt')
Get-ChildItem $outDir -Filter *.png | ForEach-Object { Write-Host $_.FullName }
