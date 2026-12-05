# SSS-ALL A/B captures (dev-missions/sss-all.eden/shots.sqs): a facade with window sills, a soldier, a vehicle, a Grove
# tree near and mid on Everon at 16:00; -World reforger takes one native Reforger Eden pose instead. Windowed 1280x720
# under wgpu, a fixed freefly camera. Run even look captures under the EXCLUSIVE lock: two game instances do not fit
# in 16 GB (2026-11-26: one OOM abort and one driver-compiler crash beside another agent's game). Nothing is written into the game folder or the owner's settings: POSEIDON_USER_DIR
# is a private folder, the Grove cache a private copy (OP_GROVE_GENERATE=0).
#   LOCK_OWNER=sss-all bash scripts/with-game-lock.sh powershell -File scripts/Capture-SssAll.ps1 -Tag off -Set 'WGR_SSS_ALL=0'
#   ... -Tag on -Set 'WGR_SSS_ALL=1'   (SSS-ALL is opt-in)        ... -Dlss: DLSS Quality instead of native
# -Bench: no SQS; one static pose (-Camera), --capture-metrics at -BenchSeconds (run it under the EXCLUSIVE lock).
param([string]$Tag='on', [ValidateSet('eden','reforger')][string]$World='eden', [string]$Set='', [string]$Exe='',
      [switch]$Bench, [switch]$Dlss, [string]$Camera='5092 4075 26 180 -4', [int]$BenchSeconds=40, [int]$TimeoutSec=420,
      [string]$Out='D:\OpenPoseidonAssets\captures\sss-all\raw',
      [string]$GroveCache='D:\OPBuild\sss-all\gcache',
      [string]$ReforgerRoot='C:\Program Files (x86)\Steam\steamapps\common\Arma Reforger',
      [string]$GameDir='D:\SteamLibrary\steamapps\common\ARMA Cold War Assault')
$ErrorActionPreference='Stop'
if (!$env:LOCK_OWNER) {throw 'Use scripts/with-game-lock.sh'}
$root=Split-Path $PSScriptRoot -Parent
if (!$Exe) {$Exe=Join-Path $root 'dist\x64-win-rwdi\OpenPoseidon.exe'}
$dir=Join-Path $Out "$World-$Tag$(if ($Dlss) {'-dlss'})"
if (Test-Path $dir) {Remove-Item -Recurse -Force $dir}
$user=Join-Path $dir 'user'
New-Item -ItemType Directory -Force $user | Out-Null
$env:POSEIDON_USER_DIR=$user
$env:TRI_OUTPUT_DIR=$dir
$env:OP_GROVE_CACHE=$GroveCache
$env:OP_GROVE_GENERATE='0'
# The wgpu pipeline cache defaults to the owner's %LOCALAPPDATA%\OpenPoseidon: keep ours private.
$env:WGR_PIPELINE_CACHE_DIR='D:\OPBuild\sss-all\pcache'
$env:POSEIDON_FREEFLY_AGL='0'
$env:POSEIDON_NO_LLM='1'
# Native arms force DLSS off (dlssMode=-1 alone still lets an exe with nvngx_dlss.dll beside it run DLSS Quality).
if ($Dlss) {Remove-Item Env:WGR_DLSS -ErrorAction SilentlyContinue} else {$env:WGR_DLSS='0'}
$up = if ($Dlss) {"dlssMode=1;`nupscalerQuality=67;`nmsaaSamples=1;"} else {"dlssMode=-1;`nmsaaSamples=4;"}
[IO.File]::WriteAllText((Join-Path $user 'graphics.cfg'), "qualityPreset=3;`nterrainDetail=4;`n$up`nvsync=0;`nfpsCap=0;`n")
foreach ($k in @('WGR_SSS_ALL','WGR_SSS_ALL_THICKNESS','WGR_SSS_ALL_SLOPE','WGR_SSS_ALL_LEAF','WGR_SSS_BEND')) {Remove-Item "Env:$k" -ErrorAction SilentlyContinue}
foreach ($kv in ($Set -split ';' | Where-Object {$_})) {
  $k,$v=$kv -split '=',2
  Set-Item -Path ("Env:" + $k.Trim()) -Value $v.Trim()
}
$log=Join-Path $dir 'engine.log'
$q='"'
if ($World -eq 'reforger') {
  # `village` of scripts/reforger-pc/poses.txt (absolute altitude), looking down into the village street.
  $pose=@($(if ($Camera -eq '5092 4075 26 180 -4') {'5092.61 3995.64 18.3 200.9 -13.5'} else {$Camera}) -split '\s+' | Where-Object {$_})
  $argv=@('--render','wgpu','--window','--dev','--width','1280','--height','720',
          '--test-mission',($q+(Join-Path $root 'tests\canary\missions\reforger.Eden')+$q),
          '--test-world',($q+(Join-Path $ReforgerRoot 'addons')+$q),'--reforger-world','worlds/eden',
          '--test-world-freefly') + $pose + @('--log-file',($q+$log+$q))
  if (!$Bench) {
    $shots=@(); for ($i=0;$i -lt 4;$i++) { $shots+=("{0}s:{1}" -f (70+0.25*$i),(Join-Path $dir ("reforger_$i.png"))) }
    $argv += @('--auto-screenshot', ($q + ($shots -join ',') + $q))
  }
} else {
  $mission = if ($Bench) {'sss-all-bench.eden'} else {'sss-all.eden'}
  $pose=@($Camera -split '\s+' | Where-Object {$_})
  $argv=@('--render','wgpu','--window','--dev','--width','1280','--height','720',
          '--test-mission',($q+(Join-Path $root "dev-missions/$mission")+$q),'--test-world-freefly') + $pose + @('--log-file',($q+$log+$q))
}
if ($Bench) {
  $argv += @('--auto-screenshot', ($q + "${BenchSeconds}s:" + (Join-Path $dir 'bench.png') + $q),
             '--capture-metrics', ($q + (Join-Path $dir 'metrics.json') + $q))
}
@{exe=$Exe;exeHash=(Get-FileHash $Exe).Hash;dllHash=(Get-FileHash (Join-Path (Split-Path $Exe) 'wgpu_renderer.dll')).Hash;
  exeTime=(Get-Item $Exe).LastWriteTime.ToString('o');head=(& git -C $root rev-parse HEAD);dirty=(& git -C $root status --porcelain -uno);
  set=$Set;world=$World;bench=[bool]$Bench;dlss=[bool]$Dlss;argv=$argv} | ConvertTo-Json | Set-Content (Join-Path $dir 'provenance.json')
$p=Start-Process -FilePath $Exe -WorkingDirectory $GameDir -WindowStyle Hidden -PassThru -ArgumentList $argv `
     -RedirectStandardOutput (Join-Path $dir 'stdout.txt') -RedirectStandardError (Join-Path $dir 'stderr.txt')
$null=$p.Handle
try {
  if ($Bench -or $World -eq 'reforger') {
    $want = if ($Bench) {Join-Path $dir 'metrics.json'} else {Join-Path $dir 'reforger_3.png'}
    $deadline=(Get-Date).AddSeconds($TimeoutSec)
    while (!$p.HasExited -and (Get-Date) -lt $deadline -and !(Test-Path $want)) {Start-Sleep -Milliseconds 500}
    Start-Sleep -Seconds 2
  } elseif (!$p.WaitForExit($TimeoutSec*1000)) {Write-Host "SSS-ALL capture $Tag timed out"}
} finally { if (!$p.HasExited) {$p.Kill()} }
Get-Content (Join-Path $dir 'stderr.txt') -ErrorAction SilentlyContinue | Select-String 'SSS-BEND|SSS-ALL|panicked|Validation' | Select-Object -First 10 | ForEach-Object {$_.Line}
if (Test-Path $log) {
  Select-String -LiteralPath $log -Pattern 'SSS-BEND|Validation Error|panicked at|DeviceLost|DLSS feature|DLSS status' |
    ForEach-Object {$_.Line} | Select-Object -First 20
}
Get-ChildItem $dir -Recurse -Filter *.png | ForEach-Object { Write-Host $_.FullName }
