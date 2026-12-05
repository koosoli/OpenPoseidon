# GGX-GROUND-ALL A/B captures (derived from Capture-OfpMaterials.ps1).
# facade, a vehicle close-up, a road and the ground; Nogova forest edges -- each in sun, then in rain. Windowed
# 1280x720 under wgpu, a fixed freefly camera the SQS re-poses. Nothing is written into the game folder or the owner's
# settings: POSEIDON_USER_DIR is a private folder, the Grove cache a private copy (OP_GROVE_GENERATE=0).
#   LOCK_KIND=shared LOCK_OWNER=ofp-materials bash scripts/with-game-lock.sh powershell -File scripts/Capture-OfpMaterials.ps1 -Tag off
#   ... -Tag full -Set 'WGR_OFP_MATERIALS=1;WGR_GGX_ALL=1'
# -Bench: no SQS; one static pose (-Camera), --auto-screenshot at -BenchSeconds with --capture-metrics, for the AB/BA
# GPU timing (run it under the EXCLUSIVE lock).
# -Mission <name>: another pose mission (dev-missions/<name>.<world>, bench: <name>-bench.<world>), e.g. ofp-ground-pbr.
# -World reforger: native Reforger Everon (the load canary's mission), one -Camera pose, --auto-screenshot at
#  -BenchSeconds (with -Bench also the metrics).
param([string]$Tag='off', [ValidateSet('eden','noe','reforger')][string]$World='eden', [string]$Set='', [string]$Exe='',
      [string]$Mission='ground-gloss', [string]$ReforgerRoot='C:\Program Files (x86)\Steam\steamapps\common\Arma Reforger',
      [switch]$Bench, [switch]$Scout, [switch]$Dlss, [string[]]$Mod=@(), [string]$Camera='5092 4075 26 262 -4', [int]$BenchSeconds=45, [int]$TimeoutSec=360,
      [string]$Out='D:\OpenPoseidonAssets\captures\ground-gloss\raw',
      [string]$GroveCache='D:\OPBuild\ground-gloss\gcache',
      [string]$GameDir='D:\SteamLibrary\steamapps\common\ARMA Cold War Assault')
$ErrorActionPreference='Stop'
if (!$env:LOCK_OWNER) {throw 'Use scripts/with-game-lock.sh'}
$root=Split-Path $PSScriptRoot -Parent
if (!$Exe) {$Exe=Join-Path $root 'dist\x64-win-rwdi\OpenPoseidon.exe'}
$dir=Join-Path $Out "$World-$Tag"
if (Test-Path $dir) {Remove-Item -Recurse -Force $dir}
$user=Join-Path $dir 'user'
New-Item -ItemType Directory -Force $user | Out-Null
$env:POSEIDON_USER_DIR=$user
$env:TRI_OUTPUT_DIR=$dir
$env:OP_GROVE_CACHE=$GroveCache
$env:OP_GROVE_GENERATE='0'
[IO.File]::WriteAllText((Join-Path $user 'graphics.cfg'), "qualityPreset=3;`nterrainDetail=4;`nmsaaSamples=4;`ndlssMode=$(if($Dlss){1}else{-1});`n$(if($Dlss){"upscalerQuality=67;`n"})vsync=0;`n")
foreach ($k in @('WGR_OFP_MATERIALS','WGR_GGX_ALL','WGR_GGX_GROUND','WGR_GGX_GROUND_ALL','WGR_OFP_MATERIALS_DEBUG','WGR_OFP_GROUND_PBR')) {Remove-Item "Env:$k" -ErrorAction SilentlyContinue}
foreach ($kv in ($Set -split ';' | Where-Object {$_})) {
  $k,$v=$kv -split '=',2
  Set-Item -Path ("Env:" + $k.Trim()) -Value $v.Trim()
}
$mission = if ($Bench) {"$Mission-bench.$World"} else {"$Mission$(if($Scout){"-scout"}).$World"}
$missionDir=Join-Path $root "dev-missions/$mission"
if ($World -eq 'reforger') {$missionDir=Join-Path $root 'tests\canary\missions\reforger.Eden'}
$log=Join-Path $dir 'engine.log'
$pose=@($Camera -split '\s+' | Where-Object {$_})
$argv=@('--render','wgpu','--window','--no-dev','--width','1280','--height','720',
        '--test-mission',('"'+$missionDir+'"'),'--test-world-freefly') + $pose + @('--log-file',('"'+$log+'"'))
if ($World -eq 'reforger') {
  $argv += @('--test-world', ('"' + (Join-Path $ReforgerRoot 'addons') + '"'), '--reforger-world', 'worlds/eden')
  if (!$Bench) {$argv += @('--auto-screenshot', ('"' + "${BenchSeconds}s:" + (Join-Path $dir 'reforger.png') + '"'))}
}
foreach ($m in $Mod) {$argv += @('--mod', ('"' + $m + '"'))}
if ($Bench) {
  $argv += @('--auto-screenshot', ('"' + "${BenchSeconds}s:" + (Join-Path $dir 'bench.png') + '"'),
             '--capture-metrics', ('"' + (Join-Path $dir 'metrics.json') + '"'))
}
@{exe=$Exe;exeHash=(Get-FileHash $Exe).Hash;dllHash=(Get-FileHash (Join-Path (Split-Path $Exe) 'wgpu_renderer.dll')).Hash;
  exeTime=(Get-Item $Exe).LastWriteTime.ToString('o');head=(& git -C $root rev-parse HEAD);dirty=(& git -C $root status --porcelain -uno);
  set=$Set;world=$World;bench=[bool]$Bench;argv=$argv} | ConvertTo-Json | Set-Content (Join-Path $dir 'provenance.json')
$p=Start-Process -FilePath $Exe -WorkingDirectory $GameDir -WindowStyle Hidden -PassThru -ArgumentList $argv `
     -RedirectStandardOutput (Join-Path $dir 'stdout.txt') -RedirectStandardError (Join-Path $dir 'stderr.txt')
$null=$p.Handle
try {
  $limit = if ($Bench -or $World -eq 'reforger') {$BenchSeconds + 90} else {$TimeoutSec}
  if ($Bench -or $World -eq 'reforger') {
    $deadline=(Get-Date).AddSeconds($limit)
    $done = if ($Bench) {'metrics.json'} else {'reforger.png'}
    while (!$p.HasExited -and (Get-Date) -lt $deadline -and !(Test-Path (Join-Path $dir $done))) {Start-Sleep -Milliseconds 500}
    Start-Sleep -Seconds 2
  } elseif (!$p.WaitForExit($limit*1000)) {Write-Host "OFP-materials capture $Tag timed out"}
} finally { if (!$p.HasExited) {$p.Kill()} }
if (Test-Path $log) {
  Select-String -LiteralPath $log -Pattern 'OFP-MATERIALS|OFP ground PBR|Validation Error|panicked at|DeviceLost|shader' |
    ForEach-Object {$_.Line} | Select-Object -First 40 | Tee-Object (Join-Path $dir 'ofp-log.txt')
}
Get-ChildItem $dir -Recurse -Filter *.png | ForEach-Object { Write-Host $_.FullName }
