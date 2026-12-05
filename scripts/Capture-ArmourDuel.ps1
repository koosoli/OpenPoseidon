# ARMOUR-DUEL harness (vehicle armour port, 2026-12-03): a T-72 and an M1A1 on Everon, stock Shell120 rounds fired at them
# by script (dev-missions/armour-duel.eden/duel.sqs): a ricochet, a penetration with its modules, a vented ammunition
# bustle.  The mission takes its own screenshots (triScreenshot) and ends itself (triEndTest).  The engine log carries
# every verdict (POSEIDON_ARMOUR_LOG=1).  Run under the game lock, windowed 1280x720, freefly:
#   LOCK_KIND=exclusive LOCK_OWNER=armour-duel timeout 900 bash scripts/with-game-lock.sh powershell -File scripts/Capture-ArmourDuel.ps1 -Tag run1
# -Set 'POSEIDON_ARMOUR=0;...' sets environment levers for this run only (POSEIDON_ARMOUR=0 is the stock-damage control).
param([string]$Tag='run1', [string]$Set='', [string]$Exe='', [int]$Seconds=150,
      [string]$Camera='5061 3964 3.2 0 -1', [string]$GroveCache='D:\OPBuild\port-vbs1r-armour\gcache',
      [string]$OutRoot='D:\OpenPoseidonAssets\captures\armour-duel',
      [string]$GameDir='D:\SteamLibrary\steamapps\common\ARMA Cold War Assault')
$ErrorActionPreference='Stop'
if (!$env:LOCK_OWNER) {throw 'Use scripts/with-game-lock.sh'}
if (Get-Process OpenPoseidon -ErrorAction SilentlyContinue) {throw 'An OpenPoseidon is running (the owner may be playing): not starting beside it'}
$root=Split-Path $PSScriptRoot -Parent
if (!$Exe) {$Exe=Join-Path $root 'dist\x64-win-rwdi\OpenPoseidon.exe'}
$out=Join-Path $OutRoot $Tag
if (Test-Path $out) {Remove-Item -Recurse -Force $out}
New-Item -ItemType Directory -Force $out | Out-Null
$User=Join-Path $out 'user'
New-Item -ItemType Directory -Force $User | Out-Null
$env:POSEIDON_USER_DIR=$User          # never the owner's %LOCALAPPDATA%\OpenPoseidon
$env:TRI_OUTPUT_DIR=$out
$env:POSEIDON_FREEFLY_AGL='1'
$env:POSEIDON_ARMOUR_LOG='1'
$env:OP_GROVE_CACHE=$GroveCache
$env:OP_GROVE_GENERATE='0'
[IO.File]::WriteAllText((Join-Path $User 'graphics.cfg'), "qualityPreset=2;`nterrainDetail=3;`nmsaaSamples=1;`ndlssMode=-1;`nvsync=0;`nfpsCap=60;`n")
foreach ($kv in ($Set -split ';' | Where-Object {$_})) {
  $k,$v=$kv -split '=',2
  Set-Item -Path ("Env:" + $k.Trim()) -Value $v.Trim()
}
$missionDir=Join-Path $root 'dev-missions/armour-duel.eden'
$log=Join-Path $out 'engine.log'
$pose=@($Camera -split '\s+' | Where-Object {$_})
$spec="$($Seconds)s:" + (Join-Path $out 'end.png')
$argv=@('--render','wgpu','--window','--no-dev','--width','1280','--height','720',
        '--test-mission',('"'+$missionDir+'"'),'--test-world-freefly') + $pose +
      @('--auto-screenshot',('"'+$spec+'"'),'--log-file',('"'+$log+'"'))
@{exe=$Exe;exeTime=(Get-Item $Exe).LastWriteTime.ToString('o');dllTime=(Get-Item (Join-Path (Split-Path $Exe) 'wgpu_renderer.dll')).LastWriteTime.ToString('o');
  head=(& git -C $root rev-parse HEAD);set=$Set;camera=$Camera;argv=$argv} | ConvertTo-Json | Set-Content (Join-Path $out 'provenance.json')
$p=Start-Process -FilePath $Exe -WorkingDirectory $GameDir -PassThru -ArgumentList $argv `
     -RedirectStandardOutput (Join-Path $out 'stdout.txt') -RedirectStandardError (Join-Path $out 'stderr.txt')
$null=$p.Handle
try {
  if (!$p.WaitForExit(($Seconds+60)*1000)) {Write-Warning "ArmourDuel $Tag timed out: killing it"}
} finally { if (!$p.HasExited) {$p.Kill()} }
if (Test-Path $log) {
  $lines=@(Select-String -LiteralPath $log -Pattern 'armour:|panicked at|DeviceLost' | ForEach-Object { $_.Line })
  $lines | Set-Content (Join-Path $out 'armour.txt')
  $lines | Select-Object -First 150
}
Get-ChildItem $out -Filter *.png | ForEach-Object { $_.FullName }
