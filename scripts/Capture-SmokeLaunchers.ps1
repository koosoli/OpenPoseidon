# WP4 harness (FABLE-AUDIT-SI-VBS1R-20261130): smoke launchers and IR flares on Everon (dev-missions/smoke-launchers.eden).
# A T-72 fires its smoke launchers (the scripted menu action), a second T-72 takes a hit it survives and its AI
# commander screens it, a UH-60 crossing the camera drops flares, an AA gunner then fires at it. Writes the mission's
# triScreenshot frames plus the engine log lines (POSEIDON_VEHICLE_SMOKE_LOG=1) to <OutRoot>\<Tag>.
# Run under the game lock:
#   LOCK_KIND=shared LOCK_OWNER=smoke-launchers bash scripts/with-game-lock.sh powershell -File scripts/Capture-SmokeLaunchers.ps1 -Tag run1
# -Set 'POSEIDON_VEHICLE_SMOKE=0' runs the same mission with the feature off (the "before").
param([string]$Tag='run1', [string]$Set='', [string]$Exe='', [int]$TimeoutSec=330,
      [string]$Camera='5092 4040 10 180 2',
      [string]$GroveCache='D:\OPBuild\smoke-launchers\gcache',
      [string]$OutRoot='D:\OpenPoseidonAssets\captures\smoke-launchers',
      [string]$GameDir='D:\SteamLibrary\steamapps\common\ARMA Cold War Assault')
$ErrorActionPreference='Stop'
if (!$env:LOCK_OWNER) {throw 'Use scripts/with-game-lock.sh'}
# never beside another OpenPoseidon (the owner's or another agent's): wait up to 40 min for it to exit
$waitUntil=(Get-Date).AddMinutes(40)
while (Get-Process OpenPoseidon -ErrorAction SilentlyContinue) {
  if ((Get-Date) -gt $waitUntil) {throw 'An OpenPoseidon is still running after 40 min'}
  Start-Sleep -Seconds 15
}
$root=Split-Path $PSScriptRoot -Parent
if (!$Exe) {$Exe=Join-Path $root 'dist\x64-win-rwdi\OpenPoseidon.exe'}
$out=Join-Path $OutRoot $Tag
if (Test-Path $out) {Remove-Item -Recurse -Force $out}
$user=Join-Path $out 'user'
New-Item -ItemType Directory -Force $user | Out-Null
$env:POSEIDON_USER_DIR=$user
$env:TRI_OUTPUT_DIR=$out
$env:POSEIDON_FREEFLY_AGL='1'
$env:POSEIDON_VEHICLE_SMOKE_LOG='1'
$env:OP_GROVE_CACHE=$GroveCache
$env:OP_GROVE_GENERATE='0'
[IO.File]::WriteAllText((Join-Path $user 'graphics.cfg'), "qualityPreset=2;`nterrainDetail=3;`nmsaaSamples=1;`ndlssMode=-1;`nvsync=0;`nfpsCap=60;`n")
foreach ($kv in ($Set -split ';' | Where-Object {$_})) {
  $k,$v=$kv -split '=',2
  Set-Item -Path ("Env:" + $k.Trim()) -Value $v.Trim()
}
$mission=Join-Path $root 'dev-missions/smoke-launchers.eden'
$log=Join-Path $out 'engine.log'
$pose=@($Camera -split '\s+' | Where-Object {$_})
$argv=@('--render','wgpu','--window','--no-dev','--width','1280','--height','720',
        '--test-mission',('"'+$mission+'"'),'--test-world-freefly') + $pose + @('--log-file',('"'+$log+'"'))
@{exe=$Exe;exeTime=(Get-Item $Exe).LastWriteTime.ToString('o');dllTime=(Get-Item (Join-Path (Split-Path $Exe) 'wgpu_renderer.dll')).LastWriteTime.ToString('o');
  head=(& git -C $root rev-parse HEAD);set=$Set;camera=$Camera;argv=$argv} | ConvertTo-Json | Set-Content (Join-Path $out 'provenance.json')
$p=Start-Process -FilePath $Exe -WorkingDirectory $GameDir -WindowStyle Hidden -PassThru -ArgumentList $argv `
     -RedirectStandardOutput (Join-Path $out 'stdout.txt') -RedirectStandardError (Join-Path $out 'stderr.txt')
$null=$p.Handle
try {
  if (!$p.WaitForExit($TimeoutSec*1000)) {Write-Warning "SmokeLaunchers $Tag timed out"}
} finally { if (!$p.HasExited) {$p.Kill()} }
if (Test-Path $log) {
  $lines=@(Select-String -LiteralPath $log -Pattern 'smoke:|flares:|countermeasures:|WP4|panicked at|DeviceLost|Validation Error' | ForEach-Object { $_.Line })
  $lines | Set-Content (Join-Path $out 'wp4.txt')
  $lines | Select-Object -First 150
}
Get-ChildItem $out -Filter *.png | ForEach-Object { Write-Host $_.FullName }
