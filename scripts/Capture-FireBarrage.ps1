# FIRE-FROXEL A/B: a two-salvo 120 mm barrage on Everon (dev-missions/fire-barrage.eden), a fixed
# freefly camera 80 m off, 1280x720 windowed. Writes the mission's triScreenshot frames (pre, 2 s and
# 5 s after salvo A, 2 / 8 / 23 / 38 s after salvo B) and a per-frame GPU trace of the fire and smoke rows
# (WGR_GPU_TRACE_REGIONS) into build/fire-barrage/<tag>/, and prints the medians.
# Run under the game lock:
#   LOCK_OWNER=fire-froxel bash scripts/with-game-lock.sh powershell -File scripts/Capture-FireBarrage.ps1 -Tag base
# -Set 'WGR_FIRE_FROXEL=1;WGR_FIRE=0' sets environment levers for this run only.
# -MissionName explosion-ab runs dev-missions/explosion-ab.eden instead (three in-run A/B arms set by triSetEnv; give it
# -TimeoutSec 330): its windows are the arms, not the summary below -- read the trace per arm.
param([string]$Tag='base', [string]$Set='', [string]$Exe='', [string]$MissionName='fire-barrage', [int]$TimeoutSec=240,
      [string]$Camera='5092 4075 26 180 -4', [int]$Hour=10, [int]$FpsCap=0,
      [string]$GameDir='D:\SteamLibrary\steamapps\common\ARMA Cold War Assault')
$ErrorActionPreference='Stop'
if (!$env:LOCK_OWNER) {throw 'Use scripts/with-game-lock.sh'}
if (Get-Process OpenPoseidon -ErrorAction SilentlyContinue) {throw 'A game instance is already running'}
$root=Split-Path $PSScriptRoot -Parent
if (!$Exe) {$Exe=Join-Path $root 'dist\x64-win-rwdi\OpenPoseidon.exe'}
$out=Join-Path $root "build/fire-barrage/$Tag"
if (Test-Path $out) {Remove-Item -Recurse -Force $out}
$user=Join-Path $out 'user'
New-Item -ItemType Directory -Force $user | Out-Null
$env:POSEIDON_USER_DIR=$user
$env:TRI_OUTPUT_DIR=$out
[IO.File]::WriteAllText((Join-Path $user 'graphics.cfg'), "qualityPreset=3;`nterrainDetail=4;`nmsaaSamples=4;`ndlssMode=-1;`nvsync=0;`nfpsCap=$FpsCap;`n")
$env:POSEIDON_WIND_OVERRIDE='3 90 0'
$env:WGR_GPU_TRACE_REGIONS='89,90,91'
foreach ($kv in ($Set -split ';' | Where-Object {$_})) {
  $k,$v=$kv -split '=',2
  Set-Item -Path ("Env:" + $k.Trim()) -Value $v.Trim()
}
$mission=Join-Path $root "dev-missions/$MissionName.eden"
if ($Hour -ne 10) {
  # the same mission at another hour (dusk or night: the flames' light on the scene shows)
  $copy=Join-Path $out 'fire-barrage.eden'
  Copy-Item -Recurse $mission $copy
  $sqm=Join-Path $copy 'mission.sqm'
  (Get-Content $sqm -Raw).Replace('hour=10;',"hour=$Hour;") | Set-Content $sqm -NoNewline
  $mission=$copy
}
$log=Join-Path $out 'engine.log'
$err=Join-Path $out 'stderr.txt'
$pose=@($Camera -split '\s+' | Where-Object {$_})
$argv=@('--render','wgpu','--window','--no-dev','--width','1280','--height','720',
        '--test-mission',('"'+$mission+'"'),'--test-world-freefly') + $pose + @('--log-file',('"'+$log+'"'))
@{exe=$Exe;exeHash=(Get-FileHash $Exe).Hash;dllHash=(Get-FileHash (Join-Path (Split-Path $Exe) 'wgpu_renderer.dll')).Hash;
  head=(& git -C $root rev-parse HEAD);set=$Set;camera=$Camera;argv=$argv} | ConvertTo-Json | Set-Content (Join-Path $out 'provenance.json')
$p=Start-Process -FilePath $Exe -WorkingDirectory $GameDir -WindowStyle Hidden -PassThru -ArgumentList $argv `
     -RedirectStandardOutput (Join-Path $out 'stdout.txt') -RedirectStandardError $err
$null=$p.Handle
try {
  if (!$p.WaitForExit($TimeoutSec*1000)) {throw "Barrage capture $Tag timed out"}
  if (Select-String -LiteralPath $log -Pattern 'Validation Error|panicked at|DeviceLost' -Quiet) {throw "Renderer error in $Tag"}
} finally { if (!$p.HasExited) {$p.Kill()} }
# The trace: every harvested frame, FrameTotal and the three rows (-1 = did not run that frame).
$rows=@(Select-String -LiteralPath $err -Pattern '^GPU_TRACE t=(\d+) total=([-0-9.]+) 89=([-0-9.]+) 90=([-0-9.]+) 91=([-0-9.]+)' | ForEach-Object {
  $g=$_.Matches[0].Groups
  [pscustomobject]@{t=[double]$g[1].Value;total=[double]$g[2].Value;sim=[double]$g[3].Value;march=[double]$g[4].Value;smoke=[double]$g[5].Value}
})
function Med($xs) { $s=@($xs | Sort-Object); if ($s.Count) {$s[[int][math]::Floor($s.Count/2)]} else {-1} }
function P95($xs) { $s=@($xs | Sort-Object); if ($s.Count) {$s[[int][math]::Floor($s.Count*0.95)]} else {-1} }
$fire=@($rows | Where-Object {$_.march -ge 0})
# the first fire frame; with the fire off (WGR_FIRE=0) salvo A lands ~51 s before the mission ends
$t0=if ($fire.Count) {$fire[0].t} elseif ($rows.Count) {$rows[-1].t - 51000} else {0}
$windows=[ordered]@{ 'before fire'=@($rows | Where-Object {$t0 -gt 0 -and $_.t -lt $t0 -and $_.t -gt $t0-5000});
                     'barrage 0-12 s'=@($rows | Where-Object {$t0 -gt 0 -and $_.t -ge $t0 -and $_.t -lt $t0+12000});
                     'smoke 12-30 s'=@($rows | Where-Object {$t0 -gt 0 -and $_.t -ge $t0+12000 -and $_.t -lt $t0+30000});
                     'tail 30-48 s'=@($rows | Where-Object {$t0 -gt 0 -and $_.t -ge $t0+30000 -and $_.t -lt $t0+48000}) }
$summary=foreach ($w in $windows.Keys) {
  $r=$windows[$w]
  # the solver steps at 60 Hz, not every frame: its cost is the mean per frame, not a median
  $n=[math]::Max(1,$r.Count)
  [pscustomobject]@{window=$w;frames=$r.Count;total_med=Med($r.total);total_mean=[math]::Round((($r.total | Measure-Object -Sum).Sum)/$n,3);total_p95=P95($r.total);
    sim_mean=[math]::Round((($r.sim | Where-Object {$_ -gt 0} | Measure-Object -Sum).Sum)/$n,3);march_med=Med(@($r.march | Where-Object {$_ -ge 0}));
    march_p95=P95(@($r.march | Where-Object {$_ -ge 0}));smoke_med=Med(@($r.smoke | Where-Object {$_ -ge 0}))}
}
$summary | Format-Table -AutoSize | Out-String | Tee-Object (Join-Path $out 'summary.txt')
$boxes=(Select-String -LiteralPath $log -Pattern 'Fire: \d+ reported, \d+ boxes.*' | ForEach-Object {$_.Matches[0].Value}) -join "`n"
Write-Host $boxes
Get-ChildItem $out -Filter *.png | ForEach-Object { Write-Host $_.FullName }
