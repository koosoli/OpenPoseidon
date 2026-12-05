# ROAD-WAYS proof capture: model-free procedural roads (<world>.ways, docs/road-ways.md) on Everon.
# Runs dev-missions/<Mission>.eden with the test sidecar dev-missions/road-ways.eden/eden.ways supplied
# through POSEIDON_ROAD_WAYS_FILE (nothing is written into the game folder), windowed 1280x720 under wgpu,
# a fixed freefly camera that the mission's SQS re-poses with triFreeFlyPose. Writes the mission's
# triScreenshot frames, engine.log and provenance.json into build/road-ways/<Tag>/.
# Run under the game lock:
#   LOCK_KIND=shared LOCK_OWNER=road-ways bash scripts/with-game-lock.sh powershell -File scripts/Capture-RoadWays.ps1 -Tag proof
# -NoWays runs the same mission without the sidecar (the vanilla control).
param([string]$Tag='proof', [string]$Mission='road-ways', [switch]$NoWays, [string]$Exe='', [string]$Set='',
      [string]$Camera='5134 3955 400 0 -89', [int]$TimeoutSec=300,
      [string]$GameDir='D:\SteamLibrary\steamapps\common\ARMA Cold War Assault')
$ErrorActionPreference='Stop'
if (!$env:LOCK_OWNER) {throw 'Use scripts/with-game-lock.sh'}
$root=Split-Path $PSScriptRoot -Parent
if (!$Exe) {$Exe=Join-Path $root 'dist\x64-win-rwdi\OpenPoseidon.exe'}
$out=Join-Path $root "build/road-ways/$Tag"
if (Test-Path $out) {Remove-Item -Recurse -Force $out}
$user=Join-Path $out 'user'
New-Item -ItemType Directory -Force $user | Out-Null
$env:POSEIDON_USER_DIR=$user
$env:TRI_OUTPUT_DIR=$out
[IO.File]::WriteAllText((Join-Path $user 'graphics.cfg'), "qualityPreset=3;`nterrainDetail=4;`nmsaaSamples=4;`ndlssMode=-1;`nvsync=0;`n")
$ways=Join-Path $root 'dev-missions/road-ways.eden/eden.ways'
if ($NoWays) {Remove-Item Env:POSEIDON_ROAD_WAYS_FILE -ErrorAction SilentlyContinue} else {$env:POSEIDON_ROAD_WAYS_FILE=$ways}
foreach ($kv in ($Set -split ';' | Where-Object {$_})) {
  $k,$v=$kv -split '=',2
  Set-Item -Path ("Env:" + $k.Trim()) -Value $v.Trim()
}
$missionDir=Join-Path $root "dev-missions/$Mission.eden"
$log=Join-Path $out 'engine.log'
$pose=@($Camera -split '\s+' | Where-Object {$_})
$argv=@('--render','wgpu','--window','--no-dev','--width','1280','--height','720',
        '--test-mission',('"'+$missionDir+'"'),'--test-world-freefly') + $pose + @('--log-file',('"'+$log+'"'))
@{exe=$Exe;exeHash=(Get-FileHash $Exe).Hash;dllHash=(Get-FileHash (Join-Path (Split-Path $Exe) 'wgpu_renderer.dll')).Hash;
  head=(& git -C $root rev-parse HEAD);dirty=(& git -C $root status --porcelain -uno);ways=$(if ($NoWays) {''} else {$ways});
  set=$Set;argv=$argv} | ConvertTo-Json | Set-Content (Join-Path $out 'provenance.json')
$p=Start-Process -FilePath $Exe -WorkingDirectory $GameDir -WindowStyle Hidden -PassThru -ArgumentList $argv `
     -RedirectStandardOutput (Join-Path $out 'stdout.txt') -RedirectStandardError (Join-Path $out 'stderr.txt')
$null=$p.Handle
try {
  if (!$p.WaitForExit($TimeoutSec*1000)) {Write-Host "Road-ways capture $Tag timed out"}
} finally { if (!$p.HasExited) {$p.Kill()} }
if (Test-Path $log) {
  Select-String -LiteralPath $log -Pattern 'Road ways|Road net:|Generated road|road way|procedural|AI route rejected|ROADWAYS|Validation Error|panicked at|DeviceLost' |
    ForEach-Object {$_.Line} | Select-Object -First 60 | Tee-Object (Join-Path $out 'roadways-log.txt')
}
Get-ChildItem $out -Recurse -Filter *.png | ForEach-Object { Write-Host $_.FullName }
