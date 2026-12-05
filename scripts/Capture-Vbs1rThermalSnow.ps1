# VBS1R-THERMAL / VBS1R-THAW: every A/B in ONE game run (dev-missions/vbs1r-thermal-snow.eden): the thermal
# imager on Everon's cafe street by day and night (men, a corpse, running vehicles, a cold tank, a burning
# wreck; white and black hot), then 15 cm of lying snow dry, and raining-melting at t=0 / 30 / 60 s, and
# the same rain with the melt look off. Fixed freefly camera, 1280x720 windowed. Screenshots and a per-
# frame GPU trace (total + 56 tonemap resolve, where the thermal display is timed) go to
# build/vbs1r-thermal/<tag>/; the windows between the mission's marks are summarised.
# Run under the game lock:
#   LOCK_OWNER=vbs1r-thermal bash scripts/with-game-lock.sh powershell -File scripts/Capture-Vbs1rThermalSnow.ps1
param([string]$Tag='ab', [string]$Set='', [string]$Exe='',
      [string]$Camera='5101 3986 52 205 -50',
      [string]$LookAt='5078 3963 19',
      [string]$GameDir='D:\SteamLibrary\steamapps\common\ARMA Cold War Assault')
$ErrorActionPreference='Stop'
if (!$env:LOCK_OWNER) {throw 'Use scripts/with-game-lock.sh'}
if (Get-Process OpenPoseidon -ErrorAction SilentlyContinue) {throw 'A game instance is already running'}
$root=Split-Path $PSScriptRoot -Parent
if (!$Exe) {$Exe=Join-Path $root 'dist\x64-win-rwdi\OpenPoseidon.exe'}
$out=Join-Path $root "build/vbs1r-thermal/$Tag"
if (Test-Path $out) {Remove-Item -Recurse -Force $out}
$user=Join-Path $out 'user'
New-Item -ItemType Directory -Force $user | Out-Null
$env:POSEIDON_USER_DIR=$user
$env:TRI_OUTPUT_DIR=$out
[IO.File]::WriteAllText((Join-Path $user 'graphics.cfg'), "qualityPreset=3;`nterrainDetail=4;`nmsaaSamples=4;`ndlssMode=-1;`nvsync=0;`nfpsCap=0;`n")
$env:POSEIDON_WIND_OVERRIDE='2 90 0'
$env:POSEIDON_SNOW_TEST_DEPTH='0.15'
$env:WGR_GPU_TRACE_REGIONS='56'
$env:WGR_GROUND_DENTS_TRACE='1'
foreach ($kv in ($Set -split ';' | Where-Object {$_})) {
  $k,$v=$kv -split '=',2
  Set-Item -Path ("Env:" + $k.Trim()) -Value $v.Trim()
}
$mission=Join-Path $root 'dev-missions/vbs1r-thermal-snow.eden'
$log=Join-Path $out 'engine.log'
$err=Join-Path $out 'stderr.txt'
$pose=@($Camera -split '\s+' | Where-Object {$_})
$argv=@('--render','wgpu','--window','--no-dev','--width','1280','--height','720',
        '--test-mission',('"'+$mission+'"'),'--test-world-freefly') + $pose + @('--test-world-look-at') + @($LookAt -split '\s+' | Where-Object {$_}) + @('--log-file',('"'+$log+'"'))
@{exe=$Exe;exeHash=(Get-FileHash $Exe).Hash;dllHash=(Get-FileHash (Join-Path (Split-Path $Exe) 'wgpu_renderer.dll')).Hash;
  head=(& git -C $root rev-parse HEAD);set=$Set;camera=$Camera;argv=$argv} | ConvertTo-Json | Set-Content (Join-Path $out 'provenance.json')
$p=Start-Process -FilePath $Exe -WorkingDirectory $GameDir -WindowStyle Hidden -PassThru -ArgumentList $argv `
     -RedirectStandardOutput (Join-Path $out 'stdout.txt') -RedirectStandardError $err
$null=$p.Handle
try {
  if (!$p.WaitForExit(360000)) {throw "Capture $Tag timed out"}
} finally { if (!$p.HasExited) {$p.Kill()} }
if (Select-String -LiteralPath $log -Pattern 'Validation Error|panicked at|DeviceLost' -Quiet) {Write-Host "RENDERER ERROR in $Tag (see engine.log)"}
$rows=@(Select-String -LiteralPath $err -Pattern '^GPU_TRACE t=(\d+) total=([-0-9.]+) 56=([-0-9.]+)' | ForEach-Object {
  $g=$_.Matches[0].Groups
  [pscustomobject]@{t=[double]$g[1].Value;total=[double]$g[2].Value;tone=[double]$g[3].Value}
})
$marks=@{}
Select-String -LiteralPath $err -Pattern '^TUNE_MARK t=(\d+) name=(mark_\w+)' | ForEach-Object {
  $marks[$_.Matches[0].Groups[2].Value]=[double]$_.Matches[0].Groups[1].Value }
function Med($xs) { $s=@($xs | Sort-Object); if ($s.Count) {$s[[int][math]::Floor($s.Count/2)]} else {-1} }
$summary=foreach ($m in 'mark_day_off','mark_day_on','mark_night_off','mark_night_on','mark_snow_dry','mark_melt_on','mark_melt_off') {
  if (!$marks.ContainsKey($m)) { [pscustomobject]@{window=$m;frames=0;total_med=-1;tone_med=-1}; continue }
  $t0=$marks[$m]+500; $t1=$marks[$m]+4500
  $r=@($rows | Where-Object {$_.t -ge $t0 -and $_.t -lt $t1})
  [pscustomobject]@{window=$m;frames=$r.Count;total_med=Med($r.total);tone_med=Med($r.tone)}
}
$summary | Format-Table -AutoSize | Out-String | Tee-Object (Join-Path $out 'summary.txt')
Select-String -LiteralPath $log -Pattern 'thermal: |VBS1R|Winter snow' | Select-Object -First 12 | ForEach-Object {Write-Host $_.Line}
Get-ChildItem $out -Filter *.png | ForEach-Object { Write-Host $_.FullName }
