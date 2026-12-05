# SMOKE-WIND: smoke already in the air must follow a change of the wind. Runs
# dev-missions/smoke-wind.eden for one scenario (grenade | shell | wreck): the wind blows 5 m/s toward
# the east (screen-left), then turns to the west (screen-right); triScreenshot frames from 2 s before
# the turn to 16 s after it (t-2 .. t+16), freefly 1280x720 windowed, 60 m north of the smoke, ~9 m up (y is above sea level).
# Run under the game lock, one instance at a time:
#   LOCK_KIND=exclusive LOCK_OWNER=smoke-wind bash scripts/with-game-lock.sh powershell -File scripts/Capture-SmokeWind.ps1 -Scenario grenade
# -Out sets the capture folder (default build/smoke-wind/<scenario>); -Set 'ENV=1;...' sets levers.
param([ValidateSet('grenade','shell','wreck')][string]$Scenario='grenade', [string]$Out='', [string]$Set='', [string]$Exe='',
      [int]$Quality=3, [string]$Camera='5092 4055 27 180 -8',
      [string]$GameDir='D:\SteamLibrary\steamapps\common\ARMA Cold War Assault')
$ErrorActionPreference='Stop'
if (!$env:LOCK_OWNER) {throw 'Use scripts/with-game-lock.sh'}
if (Get-Process OpenPoseidon -ErrorAction SilentlyContinue) {throw 'A game instance is already running'}
$root=Split-Path $PSScriptRoot -Parent
if (!$Exe) {$Exe=Join-Path $root 'dist\x64-win-rwdi\OpenPoseidon.exe'}
if (!$Out) {$Out=Join-Path $root "build/smoke-wind/$Scenario"}
if (Test-Path $Out) {Remove-Item -Recurse -Force $Out}
$user=Join-Path $Out 'user'
New-Item -ItemType Directory -Force $user | Out-Null
$env:POSEIDON_USER_DIR=$user
$env:TRI_OUTPUT_DIR=$Out
[IO.File]::WriteAllText((Join-Path $user 'graphics.cfg'), "qualityPreset=$Quality;`nterrainDetail=$(if ($Quality -lt 3) {2} else {4});`nmsaaSamples=4;`ndlssMode=-1;`nvsync=0;`n")
Remove-Item Env:POSEIDON_WIND_OVERRIDE -ErrorAction SilentlyContinue
foreach ($kv in ($Set -split ';' | Where-Object {$_})) {
  $k,$v=$kv -split '=',2
  Set-Item -Path ("Env:" + $k.Trim()) -Value $v.Trim()
}
# the scenario is the mission script's first assignment: a copy per run
$copy=Join-Path $Out 'smoke-wind.eden'
Copy-Item -Recurse (Join-Path $root 'dev-missions/smoke-wind.eden') $copy
$sqs=Join-Path $copy 'smokewind.sqs'
(Get-Content $sqs -Raw).Replace('_scenario = "grenade"',"_scenario = ""$Scenario""") | Set-Content $sqs -NoNewline
$log=Join-Path $Out 'engine.log'
$pose=@($Camera -split '\s+' | Where-Object {$_})
$argv=@('--render','wgpu','--window','--no-dev','--width','1280','--height','720',
        '--test-mission',('"'+$copy+'"'),'--test-world-freefly') + $pose + @('--log-file',('"'+$log+'"'))
@{exe=$Exe;exeHash=(Get-FileHash $Exe).Hash;dllHash=(Get-FileHash (Join-Path (Split-Path $Exe) 'wgpu_renderer.dll')).Hash;
  head=(& git -C $root rev-parse HEAD);scenario=$Scenario;set=$Set;camera=$Camera;argv=$argv} | ConvertTo-Json | Set-Content (Join-Path $Out 'provenance.json')
$p=Start-Process -FilePath $Exe -WorkingDirectory $GameDir -WindowStyle Hidden -PassThru -ArgumentList $argv `
     -RedirectStandardOutput (Join-Path $Out 'stdout.txt') -RedirectStandardError (Join-Path $Out 'stderr.txt')
$null=$p.Handle
try {
  if (!$p.WaitForExit(240000)) {throw "Smoke-wind capture $Scenario timed out"}
  if (Select-String -LiteralPath $log -Pattern 'Validation Error|panicked at|DeviceLost' -Quiet) {throw "Renderer error in $Scenario"}
} finally { if (!$p.HasExited) {$p.Kill()} }
(Select-String -LiteralPath $log -Pattern 'Fire: \d+ reported, \d+ boxes.*' | ForEach-Object {$_.Matches[0].Value}) -join "`n" | Write-Host
Get-ChildItem $Out -Filter *.png | Sort-Object LastWriteTime | ForEach-Object { Write-Host $_.FullName }
