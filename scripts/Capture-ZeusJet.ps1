# ZEUS-AIR capture (Zeus "Spawn in the air as pilot", DebugOverlay.cpp SpawnZeusAirAsPilot): Everon, a free-fly camera,
# the dev panel open on the Zeus tab with the Vehicle preset list held open on OP_F16 (POSEIDON_ZEUS_SHOW_LIST), then
# the seed POSEIDON_ZEUS_AIR_SPAWN presses the button: the player ends up as the pilot of the F-16 in flight. The log
# carries "Zeus air spawn" and three "Zeus harness air check" lines (seat, height above ground, speed).
# Run under the game lock:
#   LOCK_KIND=shared LOCK_OWNER=zeus-jet bash scripts/with-game-lock.sh powershell -File scripts/Capture-ZeusJet.ps1
param([string]$Tag='everon', [string]$Exe='', [string]$Class='OP_F16', [double]$Alt=500, [double]$Speed=250,
      [int]$SpawnAt=30, [string]$Camera='5300 4300 160 0 -15', [string]$Shots='26s:list,44s:fly1,48s:fly2,54s:fly3',
      [int]$Seconds=60, [string]$MissionDir='', [string]$Extra='', [string]$GroveCache='D:\OPBuild\zeus-jet\gcache',
      [string]$OutRoot='D:\OpenPoseidonAssets\captures\zeus-jet\runs',
      [string]$GameDir='D:\SteamLibrary\steamapps\common\ARMA Cold War Assault')
$ErrorActionPreference='Stop'
if (!$env:LOCK_OWNER) {throw 'Use scripts/with-game-lock.sh'}
# never beside another OpenPoseidon (the owner's or another agent's): wait up to 60 min for it to exit
$waitUntil=(Get-Date).AddMinutes(60)
while (Get-Process OpenPoseidon -ErrorAction SilentlyContinue) {
  if ((Get-Date) -gt $waitUntil) {throw 'An OpenPoseidon is still running after 60 min (the owner may be playing)'}
  Start-Sleep -Seconds 30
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
$env:OP_GROVE_CACHE=$GroveCache
$env:OP_GROVE_GENERATE='0'
$env:POSEIDON_ZEUS_SHOW_LIST='1'
$env:POSEIDON_ZEUS_AIR_SPAWN="$SpawnAt"
$env:POSEIDON_ZEUS_AIR_CLASS=$Class
$env:POSEIDON_ZEUS_AIR_ALT="$Alt"
$env:POSEIDON_ZEUS_AIR_SPEED="$Speed"
[IO.File]::WriteAllText((Join-Path $User 'graphics.cfg'), "qualityPreset=2;`nterrainDetail=3;`nmsaaSamples=1;`ndlssMode=-1;`nvsync=0;`nfpsCap=60;`n")
$missionPath=$(if ($MissionDir) {$MissionDir} else {Join-Path $root 'dev-missions/zeus-jet.eden'})
$log=Join-Path $out 'engine.log'
$pose=@($Camera -split '\s+' | Where-Object {$_})
$spec=((($Shots -split ',') | ForEach-Object { $t,$n=$_ -split ':',2; "$t" + ':' + (Join-Path $out "$n.png") }) -join ',') +
      ",$($Seconds)s:" + (Join-Path $out 'end.png')
$argv=@('--render','wgpu','--window','--dev','--width','1280','--height','720',
        '--test-mission',('"'+$missionPath+'"'),'--test-world-freefly') + $pose +
      @('--auto-screenshot',('"'+$spec+'"'),'--log-file',('"'+$log+'"')) + @($Extra -split '\s+' | Where-Object {$_})
@{exe=$Exe;exeTime=(Get-Item $Exe).LastWriteTime.ToString('o');dllTime=(Get-Item (Join-Path (Split-Path $Exe) 'wgpu_renderer.dll')).LastWriteTime.ToString('o');
  head=(& git -C $root rev-parse HEAD);camera=$Camera;argv=$argv} | ConvertTo-Json | Set-Content (Join-Path $out 'provenance.json')
$p=Start-Process -FilePath $Exe -WorkingDirectory $GameDir -PassThru -ArgumentList $argv `
     -RedirectStandardOutput (Join-Path $out 'stdout.txt') -RedirectStandardError (Join-Path $out 'stderr.txt')
$null=$p.Handle
try {
  if (!$p.WaitForExit(($Seconds+240)*1000)) {Write-Warning "ZeusJet $Tag timed out"}
} finally { if (!$p.HasExited) {$p.Kill()} }
if (Test-Path $log) {
  Select-String -LiteralPath $log -Pattern 'Zeus air spawn|Zeus harness|panicked at|DeviceLost|op_jet|OP_F16' |
    ForEach-Object { $_.Line } | Select-Object -First 40
}
Get-ChildItem $out -Filter *.png | Select-Object Name,Length
