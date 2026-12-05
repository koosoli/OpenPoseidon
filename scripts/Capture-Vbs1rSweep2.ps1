# VBS1R sweep 2: both look A/Bs in ONE game run (dev-missions/vbs1r-sweep2.eden): fast missiles
# (POSEIDON_FAST_MISSILE_HIDE 0/1) and light-vehicle exhaust colour (POSEIDON_EXHAUST_BLUE 0/1), flipped live
# through triRenderTune. Freefly, 1280x720 windowed, private user dir and Grove cache.
# Output: build/vbs1r-sweep2/<tag>/. Run under the game lock:
#   LOCK_OWNER=vbs1r-sweep2 bash scripts/with-game-lock.sh powershell -File scripts/Capture-Vbs1rSweep2.ps1 -GroveCache D:\OPBuild\vbs1r-sweep\gcache
param([string]$Tag='ab', [string]$Set='', [string]$Exe='', [string]$GroveCache='',
      [string]$GameDir='D:\SteamLibrary\steamapps\common\ARMA Cold War Assault')
$ErrorActionPreference='Stop'
if (!$env:LOCK_OWNER) {throw 'Use scripts/with-game-lock.sh'}
if (Get-Process OpenPoseidon -ErrorAction SilentlyContinue) {throw 'A game instance is already running'}
$root=Split-Path $PSScriptRoot -Parent
if (!$Exe) {$Exe=Join-Path $root 'dist\x64-win-rwdi\OpenPoseidon.exe'}
$out=Join-Path $root "build/vbs1r-sweep2/$Tag"
if (Test-Path $out) {Remove-Item -Recurse -Force $out}
$user=Join-Path $out 'user'
New-Item -ItemType Directory -Force $user | Out-Null
$env:POSEIDON_USER_DIR=$user
if (!$GroveCache) {throw 'Pass -GroveCache: a private copy, never the owner''s %LOCALAPPDATA% cache'}
$env:OP_GROVE_CACHE=$GroveCache
$env:OP_GROVE_GENERATE='0'
$env:TRI_OUTPUT_DIR=$out
[IO.File]::WriteAllText((Join-Path $user 'graphics.cfg'), "qualityPreset=3;`nterrainDetail=4;`ndlssMode=1;`nvsync=0;`nfpsCap=0;`n")
$env:POSEIDON_WIND_OVERRIDE='2 90 0'
$env:WGR_GROUND_DENTS_TRACE='1'   # every triRenderTune prints a TUNE_MARK on the GPU_TRACE clock
foreach ($kv in ($Set -split ';' | Where-Object {$_})) {
  $k,$v=$kv -split '=',2
  Set-Item -Path ("Env:" + $k.Trim()) -Value $v.Trim()
}
$mission=Join-Path $root 'dev-missions/vbs1r-sweep2.eden'
$log=Join-Path $out 'engine.log'
$err=Join-Path $out 'stderr.txt'
$argv=@('--render','wgpu','--window','--no-dev','--width','1280','--height','720',
        '--test-mission',('"'+$mission+'"'),'--test-world-freefly','4700','3700','60','0','-10','--log-file',('"'+$log+'"'))
@{exe=$Exe;exeHash=(Get-FileHash $Exe).Hash;dllHash=(Get-FileHash (Join-Path (Split-Path $Exe) 'wgpu_renderer.dll')).Hash;
  head=(& git -C $root rev-parse HEAD);set=$Set;argv=$argv} | ConvertTo-Json | Set-Content (Join-Path $out 'provenance.json')
$p=Start-Process -FilePath $Exe -WorkingDirectory $GameDir -WindowStyle Hidden -PassThru -ArgumentList $argv `
     -RedirectStandardOutput (Join-Path $out 'stdout.txt') -RedirectStandardError $err
$null=$p.Handle
try {
  if (!$p.WaitForExit(600000)) {throw "Capture $Tag timed out"}
} finally { if (!$p.HasExited) {$p.Kill()} }
if (Select-String -LiteralPath $log -Pattern 'Validation Error|panicked at|DeviceLost' -Quiet) {Write-Host "RENDERER ERROR in $Tag (see engine.log)"}
$ev=@(Select-String -LiteralPath $log -Pattern 'TUNE POSEIDON_' | ForEach-Object {$_.Line}); $ev | Set-Content (Join-Path $out 'events.txt'); $ev | ForEach-Object {Write-Host $_}
Get-ChildItem $out -Filter *.png -Recurse | ForEach-Object { Write-Host $_.FullName }
