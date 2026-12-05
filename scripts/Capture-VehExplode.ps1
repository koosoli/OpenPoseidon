# VEH-EXPLODE harness (owner report 2026-11-18: "in old OFP missions some vehicles just explode"): 30 AI vehicles in
# ten convoys drive Everon between ten villages (dev-missions/veh-explode.eden). The mission logs every death and
# every damage step (VEHDIAG lines); POSEIDON_CRASH_LOG=1 makes the engine log each collision crash with the object
# hit and whether it was on a road (VEH-CRASH / VEH-DEATH lines). Prints those lines and a death count.
# Run under the game lock:
#   LOCK_KIND=shared LOCK_OWNER=veh-explode bash scripts/with-game-lock.sh powershell -File scripts/Capture-VehExplode.ps1 -Tag on
# -Set 'OP_FOREST_GROUND=0;OP_GROVE_TREES=0' sets environment levers for this run only. -MissionDir <folder> -NoFreefly
# runs another mission (a retail one extracted from Missions\*.pbo) from the player's own view.
param([string]$Tag='on', [string]$Set='', [string]$Exe='', [string]$Mission='veh-explode', [string]$MissionDir='', [switch]$NoFreefly, [int]$Seconds=330,
      [string]$Camera='5600 6300 120 0 -35', [string]$Shots='', [string]$GroveCache='D:\OPBuild\veh-explode\gcache',
      [string]$OutRoot='D:\OpenPoseidonAssets\captures\vehicle-explode\runs',
      [string]$GameDir='D:\SteamLibrary\steamapps\common\ARMA Cold War Assault')
$ErrorActionPreference='Stop'
if (!$env:LOCK_OWNER) {throw 'Use scripts/with-game-lock.sh'}
# never beside another OpenPoseidon (the owner's or another agent's): wait up to 40 min for it to exit
$waitUntil=(Get-Date).AddMinutes(40)
while (Get-Process OpenPoseidon -ErrorAction SilentlyContinue) {
  if ((Get-Date) -gt $waitUntil) {throw 'An OpenPoseidon is still running after 40 min (the owner may be playing)'}
  Start-Sleep -Seconds 15
}
$root=Split-Path $PSScriptRoot -Parent
if (!$Exe) {$Exe=Join-Path $root 'dist\x64-win-rwdi\OpenPoseidon.exe'}
$out=Join-Path $OutRoot $Tag
if (Test-Path $out) {Remove-Item -Recurse -Force $out}
New-Item -ItemType Directory -Force $out | Out-Null
$User=Join-Path $out 'user'
New-Item -ItemType Directory -Force $User | Out-Null
$env:POSEIDON_USER_DIR=$User
$env:TRI_OUTPUT_DIR=$out
$env:POSEIDON_FREEFLY_AGL='1'
$env:POSEIDON_CRASH_LOG='1'
$env:OP_GROVE_CACHE=$GroveCache
$env:OP_GROVE_GENERATE='0'
[IO.File]::WriteAllText((Join-Path $User 'graphics.cfg'), "qualityPreset=2;`nterrainDetail=3;`nmsaaSamples=1;`ndlssMode=-1;`nvsync=0;`nfpsCap=60;`n")
foreach ($kv in ($Set -split ';' | Where-Object {$_})) {
  $k,$v=$kv -split '=',2
  Set-Item -Path ("Env:" + $k.Trim()) -Value $v.Trim()
}
$missionDir=$(if ($MissionDir) {$MissionDir} else {Join-Path $root "dev-missions/$Mission.eden"})
$log=Join-Path $out 'engine.log'
$pose=@($Camera -split '\s+' | Where-Object {$_})
$spec="$($Seconds)s:" + (Join-Path $out 'end.png')
if ($Shots) {
  $spec=((($Shots -split ',') | ForEach-Object { $t,$n=$_ -split ':',2; "$t" + ':' + (Join-Path $out "$n.png") }) -join ',') + ',' + $spec
}
$argv=@('--render','wgpu','--window','--no-dev','--width','1280','--height','720',
        '--test-mission',('"'+$missionDir+'"')) + $(if ($NoFreefly) {@()} else {@('--test-world-freefly') + $pose}) +
      @('--auto-screenshot',('"'+$spec+'"'),'--log-file',('"'+$log+'"'))
@{exe=$Exe;exeTime=(Get-Item $Exe).LastWriteTime.ToString('o');dllTime=(Get-Item (Join-Path (Split-Path $Exe) 'wgpu_renderer.dll')).LastWriteTime.ToString('o');
  head=(& git -C $root rev-parse HEAD);set=$Set;camera=$Camera;argv=$argv} | ConvertTo-Json | Set-Content (Join-Path $out 'provenance.json')
$p=Start-Process -FilePath $Exe -WorkingDirectory $GameDir -PassThru -ArgumentList $argv `
     -RedirectStandardOutput (Join-Path $out 'stdout.txt') -RedirectStandardError (Join-Path $out 'stderr.txt')
$null=$p.Handle
try {
  if (!$p.WaitForExit(($Seconds+240)*1000)) {Write-Warning "VehExplode $Tag timed out"}
} finally { if (!$p.HasExited) {$p.Kill()} }
if (Test-Path $log) {
  $lines=@(Select-String -LiteralPath $log -Pattern 'VEHDIAG|VEH-CRASH|VEH-DEATH|panicked at|DeviceLost|Landscape::LoadData' | ForEach-Object { $_.Line })
  $lines | Set-Content (Join-Path $out 'veh.txt')
  $lines | Select-Object -First 120
  $dead=@($lines | Where-Object { $_ -match 'VEHDIAG DEAD' }).Count
  Write-Host "[$Tag] dead=$dead  crashes=$(@($lines | Where-Object { $_ -match 'VEH-CRASH' }).Count)  set=$Set"
}
