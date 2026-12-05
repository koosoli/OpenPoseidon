# EXPLOSION-R2: GPU cost and image equivalence of the explosion cuts, ONE game run (dev-missions/explosion-r2.eden).
# Four 120 mm shells plus a shell into a T-72's carousel at 40 m ("near") and 150 m ("far") from the fixed -Camera pose, each in an
# "old" arm (every cut off, by triSetEnv) and a "new" one (defaults), each as a PINNED capture (triCaptureFrames, 1/30 s a frame: the
# images are comparable pixel for pixel) and a FREE-RUNNING sequence (real time: the GPU trace). Prints, per sequence, the GPU ms per pass
# in the first 0-10 s (mean per frame, p95 and peak) and the PSNR old vs new of the pinned frames (whole frame and the central crop).
# Run under the game lock:
#   LOCK_OWNER=explosion-r2 timeout 900 bash scripts/with-game-lock.sh powershell -File scripts/Capture-ExplosionR2.ps1 -Tag r2 -Exe <exe>
param([string]$Tag='r2', [string]$Exe='', [string]$Set='', [int]$TimeoutSec=600, [string]$Camera='5092 4075 26 180 -4',
      [string]$GameDir='D:\SteamLibrary\steamapps\common\ARMA Cold War Assault', [string]$Regions='25,89,90,91,70,71,72,73,74,75,76')
$ErrorActionPreference='Stop'
if (!$env:LOCK_OWNER) {throw 'Use scripts/with-game-lock.sh'}
if (Get-Process OpenPoseidon -ErrorAction SilentlyContinue) {throw 'A game instance is already running'}
$root=Split-Path $PSScriptRoot -Parent
if (!$Exe) {$Exe=Join-Path $root 'dist\x64-win-rwdi\OpenPoseidon.exe'}
$out=Join-Path $root "build/explosion-r2/$Tag"
if (Test-Path $out) {Remove-Item -Recurse -Force $out}
$user=Join-Path $out 'user'
New-Item -ItemType Directory -Force $user | Out-Null
$env:POSEIDON_USER_DIR=$user
$env:TRI_OUTPUT_DIR=$out
$env:TRI_CAPTURE_FORMAT='png'
[IO.File]::WriteAllText((Join-Path $user 'graphics.cfg'), "qualityPreset=3;`nterrainDetail=4;`nmsaaSamples=4;`ndlssMode=-1;`nvsync=0;`nfpsCap=0;`n")
$env:POSEIDON_WIND_OVERRIDE='3 90 0'
$env:WGR_GPU_TRACE_REGIONS=$Regions
$env:WGR_FIRE_SMOKE_LINGER='8'
$env:OP_GROVE_CACHE=Join-Path $out 'gcache'
$env:OP_GROVE_GENERATE='0'
foreach ($kv in ($Set -split ';' | Where-Object {$_})) { $k,$v=$kv -split '=',2; Set-Item -Path ("Env:" + $k.Trim()) -Value $v.Trim() }
$mission=Join-Path $root 'dev-missions/explosion-r2.eden'
$log=Join-Path $out 'engine.log'; $err=Join-Path $out 'stderr.txt'
$pose=@($Camera -split '\s+' | Where-Object {$_})
$argv=@('--render','wgpu','--window','--no-dev','--width','1280','--height','720','--test-mission',('"'+$mission+'"'),'--test-world-freefly') + $pose + @('--log-file',('"'+$log+'"'))
@{exe=$Exe;exeHash=(Get-FileHash $Exe).Hash;dllHash=(Get-FileHash (Join-Path (Split-Path $Exe) 'wgpu_renderer.dll')).Hash;head=(& git -C $root rev-parse HEAD);set=$Set;camera=$Camera;argv=$argv} | ConvertTo-Json | Set-Content (Join-Path $out 'provenance.json')
$p=Start-Process -FilePath $Exe -WorkingDirectory $GameDir -WindowStyle Hidden -PassThru -ArgumentList $argv -RedirectStandardOutput (Join-Path $out 'stdout.txt') -RedirectStandardError $err
$null=$p.Handle
try {
  if (!$p.WaitForExit($TimeoutSec*1000)) {throw "capture $Tag timed out"}
  if (Select-String -LiteralPath $log -Pattern 'Validation Error|panicked at|DeviceLost' -Quiet) {throw "Renderer error in $Tag"}
} finally { if (!$p.HasExited) {$p.Kill()} }
& (Join-Path $PSScriptRoot 'Analyze-ExplosionR2.ps1') -Dir $out -Regions $Regions
