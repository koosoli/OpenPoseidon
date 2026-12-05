# CONTRAILS on every aircraft, ONE game run (dev-missions/contrails.eden): a jet (the retail Su-25) and a propeller
# airplane (OP_TestProp from the capture-only mod -ModDir, the Su-25 with maxSpeed 330) at 10 km and at 2 km, natural
# conditions (WGR_JET_FX_FORCE unset), Everon at noon, freefly camera 1.9 km off the airplane, 1280x720 windowed.
# The scene also writes the airplane/helicopter config census as TUNE_MARK lines into stderr.txt. Output: build/contrails/<tag>/.
# Run under the game lock:
#   LOCK_OWNER=contrails bash scripts/with-game-lock.sh powershell -File scripts/Capture-Contrails.ps1 -ModDir D:\path\mods
# -ModDir is a folder holding @OP_TestProp\AddOns\op_testprop.pbo (class OP_TestProp: Su25 { maxSpeed = 330; }).
param([string]$Tag='run', [string]$Exe='', [string]$ModDir='', [string]$GroveCache='',
      [string]$GameDir='D:\SteamLibrary\steamapps\common\ARMA Cold War Assault')
$ErrorActionPreference='Stop'
if (!$env:LOCK_OWNER) {throw 'Use scripts/with-game-lock.sh'}
if (!$ModDir -or !(Test-Path -LiteralPath (Join-Path $ModDir '@OP_TestProp'))) {throw 'Pass -ModDir holding @OP_TestProp'}
if (Get-Process OpenPoseidon -ErrorAction SilentlyContinue) {throw 'A game instance is already running'}
$root=Split-Path $PSScriptRoot -Parent
if (!$Exe) {$Exe=Join-Path $root 'dist\x64-win-rwdi\OpenPoseidon.exe'}
$out=Join-Path $root "build/contrails/$Tag"
if (Test-Path $out) {Remove-Item -Recurse -Force $out}
$user=Join-Path $out 'user'
New-Item -ItemType Directory -Force $user | Out-Null
if (!$GroveCache) {$GroveCache=Join-Path $out 'gcache'}
New-Item -ItemType Directory -Force $GroveCache | Out-Null
$env:OP_GROVE_CACHE=$GroveCache
$env:OP_GROVE_GENERATE='0'   # copy a complete pack into -GroveCache first (a cold cache grows the trees for 25 minutes)
$env:POSEIDON_USER_DIR=$user
$env:TRI_OUTPUT_DIR=$out
[IO.File]::WriteAllText((Join-Path $user 'graphics.cfg'), "qualityPreset=3;`nterrainDetail=4;`ndlssMode=-1;`nmsaaSamples=1;`nvsync=0;`nfpsCap=0;`n")
Remove-Item Env:WGR_JET_FX_FORCE -ErrorAction SilentlyContinue
Remove-Item Env:WGR_JET_FX -ErrorAction SilentlyContinue
$env:POSEIDON_WIND_OVERRIDE='2 90 0'
$env:WGR_JET_FX_LOG='1'
$env:WGR_GROUND_DENTS_TRACE='1'   # every triRenderTune prints a TUNE_MARK line
$mission=Join-Path $root 'dev-missions/contrails.eden'
$log=Join-Path $out 'engine.log'
$err=Join-Path $out 'stderr.txt'
$argv=@('--render','wgpu','--window','--no-dev','--width','1280','--height','720',
        '--mods-dir',('"'+$ModDir+'"'),'--mod','@OP_TestProp',
        '--test-mission',('"'+$mission+'"'),'--test-world-freefly','4700','3700','60','0','-10','--log-file',('"'+$log+'"'))
@{exe=$Exe;exeHash=(Get-FileHash $Exe).Hash;dllHash=(Get-FileHash (Join-Path (Split-Path $Exe) 'wgpu_renderer.dll')).Hash;
  head=(& git -C $root rev-parse HEAD);argv=$argv} | ConvertTo-Json | Set-Content (Join-Path $out 'provenance.json')
$p=Start-Process -FilePath $Exe -WorkingDirectory $GameDir -WindowStyle Hidden -PassThru -ArgumentList $argv `
     -RedirectStandardOutput (Join-Path $out 'stdout.txt') -RedirectStandardError $err
$null=$p.Handle
try {
  $deadline=(Get-Date).AddSeconds(420)
  while (!$p.HasExited -and (Get-Date) -lt $deadline) {
    Start-Sleep -Seconds 3
    if (@(Get-ChildItem $out -Filter contrail_*.png -Recurse -ErrorAction SilentlyContinue).Count -ge 4) {Start-Sleep -Seconds 3; break}
  }
} finally { if (!$p.HasExited) {$p.Kill()} }
if (Select-String -LiteralPath $log -Pattern 'Validation Error|panicked at|DeviceLost' -Quiet) {Write-Host "RENDERER ERROR (see engine.log)"}
Select-String -LiteralPath $err -Pattern 'name=cfg_' | ForEach-Object {($_.Line -replace '^TUNE_MARK t=\d+ name=','')} | Set-Content (Join-Path $out 'census.txt')
Get-ChildItem $out -Filter *.png -Recurse | ForEach-Object { Write-Host $_.FullName }
