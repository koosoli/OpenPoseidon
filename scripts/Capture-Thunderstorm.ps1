# LIGHTNING-002: captures of a thunderstorm on Everon (dev-missions/thunderstorm.eden): a strike
# sequence (leader, return strokes, glow fade), the cloud lit from inside, the ground lit round the
# strike, by day or by night. Freefly 1280x720 windowed, through the game lock, one instance:
#   LOCK_KIND=shared LOCK_OWNER=thunderstorm bash scripts/with-game-lock.sh powershell -File scripts/Capture-Thunderstorm.ps1 -Hour 23
# -Exe picks the binary (the 2001 storm: an older build, or -Set 'POSEIDON_LIGHTNING=0'); -Set 'K=V;...'
# sets levers; -Strike 'x,z,t0,period,kind' aims the dev strike (kind 1 = to ground, 0 = in the cloud).
param([int]$Hour=14, [string]$Out='', [string]$Set='', [string]$Exe='', [string]$Strike='5092,1600,12,8,1',
      [float]$TimeScale=8, [string]$Camera='5092 4055 30 180 10', [switch]$NoStrike,
      [string]$GameDir='D:\SteamLibrary\steamapps\common\ARMA Cold War Assault')
$ErrorActionPreference='Stop'
if (!$env:LOCK_OWNER) {throw 'Use scripts/with-game-lock.sh'}
if (Get-Process OpenPoseidon -ErrorAction SilentlyContinue) {throw 'A game instance is already running'}
$root=Split-Path $PSScriptRoot -Parent
if (!$Exe) {$Exe=Join-Path $root 'dist\x64-win-rwdi\OpenPoseidon.exe'}
if (!$Out) {$Out=Join-Path $root "build/thunderstorm/h$Hour"}
if (Test-Path $Out) {Remove-Item -Recurse -Force $Out}
$user=Join-Path $Out 'user'
New-Item -ItemType Directory -Force $user | Out-Null
$env:POSEIDON_USER_DIR=$user
$env:TRI_OUTPUT_DIR=$Out
[IO.File]::WriteAllText((Join-Path $user 'graphics.cfg'), "qualityPreset=3;`nterrainDetail=4;`nmsaaSamples=4;`ndlssMode=-1;`nvsync=0;`n")
$env:POSEIDON_LIGHTNING_LOG='1'
$dump=Join-Path $Out 'thunder'
New-Item -ItemType Directory -Force $dump | Out-Null
$env:POSEIDON_THUNDER_DUMP=$dump
if (!$NoStrike) { $env:POSEIDON_LIGHTNING_TEST=$Strike; $env:POSEIDON_LIGHTNING_TIMESCALE="$TimeScale" }
foreach ($kv in ($Set -split ';' | Where-Object {$_})) {
  $k,$v=$kv -split '=',2
  Set-Item -Path ("Env:" + $k.Trim()) -Value $v.Trim()
}
$copy=Join-Path $Out 'thunderstorm.eden'
Copy-Item -Recurse (Join-Path $root 'dev-missions/thunderstorm.eden') $copy
$sqm=Join-Path $copy 'mission.sqm'
(Get-Content $sqm -Raw).Replace('hour=14;',"hour=$Hour;") | Set-Content $sqm -NoNewline
$log=Join-Path $Out 'engine.log'
$pose=@($Camera -split '\s+' | Where-Object {$_})
$argv=@('--render','wgpu','--window','--no-dev','--width','1280','--height','720',
        '--test-mission',('"'+$copy+'"'),'--test-world-freefly') + $pose + @('--log-file',('"'+$log+'"'))
@{exe=$Exe;exeHash=(Get-FileHash $Exe).Hash;dllHash=(Get-FileHash (Join-Path (Split-Path $Exe) 'wgpu_renderer.dll')).Hash;
  head=(& git -C $root rev-parse HEAD);hour=$Hour;set=$Set;strike=$Strike;camera=$Camera;argv=$argv} | ConvertTo-Json | Set-Content (Join-Path $Out 'provenance.json')
$p=Start-Process -FilePath $Exe -WorkingDirectory $GameDir -WindowStyle Hidden -PassThru -ArgumentList $argv `
     -RedirectStandardOutput (Join-Path $Out 'stdout.txt') -RedirectStandardError (Join-Path $Out 'stderr.txt')
$null=$p.Handle
try {
  if (!$p.WaitForExit(300000)) {throw "Thunderstorm capture h$Hour timed out"}
  if (Select-String -LiteralPath $log -Pattern 'Validation Error|panicked at|DeviceLost' -Quiet) {Write-Host "RENDERER ERROR in h$Hour"}
} finally { if (!$p.HasExited) {$p.Kill()} }
(Select-String -LiteralPath $log -Pattern 'Lightning: .*' | ForEach-Object {$_.Matches[0].Value}) -join "`n" | Write-Host
Get-ChildItem $Out -Filter *.png | Sort-Object LastWriteTime | ForEach-Object { Write-Host $_.FullName }
