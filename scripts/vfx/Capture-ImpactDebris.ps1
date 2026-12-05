# IMPACT-001 (VFX project): look and cost of the impact debris. Runs dev-missions/impact-debris.eden
# (rounds of every class, a sustained burst, a hand grenade and a 120 mm shell into the Morton cafe facade),
# a fixed freefly camera 1.5 m above the ground in front of the facade, 1280x720 windowed (the development guidelines 1e). Writes the
# mission's triScreenshot frames, the GPU frame totals (GPU_TRACE) and the log into
# build/impact-debris/<tag>/ and prints the frame-time medians per phase.
# Run under the game lock, once per arm:
#   LOCK_OWNER=vfx-impact bash scripts/with-game-lock.sh powershell -File scripts/vfx/Capture-ImpactDebris.ps1 -Tag new
#   ... -Tag old -Set 'WGR_DEBRIS=0;POSEIDON_WALL_WEAR=0'
param([string]$Tag='new', [string]$Set='', [string]$Exe='',
      [string]$Camera='5082.85 3983.8 1.7 60 -2', [int]$FpsCap=0,
      [string]$GameDir='D:\SteamLibrary\steamapps\common\ARMA Cold War Assault')
$ErrorActionPreference='Stop'
if (!$env:LOCK_OWNER) {throw 'Use scripts/with-game-lock.sh'}
if (Get-Process OpenPoseidon -ErrorAction SilentlyContinue) {throw 'A game instance is already running'}
$root=Split-Path (Split-Path $PSScriptRoot -Parent) -Parent
if (!$Exe) {$Exe=Join-Path $root 'dist\x64-win-rwdi\OpenPoseidon.exe'}
$out=Join-Path $root "build/impact-debris/$Tag"
if (Test-Path $out) {Remove-Item -Recurse -Force $out}
$user=Join-Path $out 'user'
New-Item -ItemType Directory -Force $user | Out-Null
$env:POSEIDON_USER_DIR=$user
$env:TRI_OUTPUT_DIR=$out
[IO.File]::WriteAllText((Join-Path $user 'graphics.cfg'), "qualityPreset=3;`nterrainDetail=4;`nmsaaSamples=4;`ndlssMode=-1;`nvsync=0;`nfpsCap=$FpsCap;`n")
$env:POSEIDON_WIND_OVERRIDE='2 90 0'
$env:WGR_GPU_TRACE_REGIONS='89'
$env:POSEIDON_FREEFLY_AGL='1'
foreach ($kv in ($Set -split ';' | Where-Object {$_})) {
  $k,$v=$kv -split '=',2
  Set-Item -Path ("Env:" + $k.Trim()) -Value $v.Trim()
}
$mission=Join-Path $root 'dev-missions/impact-debris.eden'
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
  if (!$p.WaitForExit(240000)) {throw "Impact capture $Tag timed out"}
  if (Select-String -LiteralPath $log -Pattern 'Validation Error|panicked at|DeviceLost' -Quiet) {throw "Renderer error in $Tag"}
} finally { if (!$p.HasExited) {$p.Kill()} }
$rows=@(Select-String -LiteralPath $err -Pattern '^GPU_TRACE t=(\d+) total=([-0-9.]+)' | ForEach-Object {
  $g=$_.Matches[0].Groups; [pscustomobject]@{t=[double]$g[1].Value;total=[double]$g[2].Value} })
function Med($xs) { $s=@($xs | Sort-Object); if ($s.Count) {$s[[int][math]::Floor($s.Count/2)]} else {-1} }
function P95($xs) { $s=@($xs | Sort-Object); if ($s.Count) {$s[[int][math]::Floor($s.Count*0.95)]} else {-1} }
if ($rows.Count) {
  $t0=$rows[0].t
  $phases=[ordered]@{ 'quiet 2-8 s'=@($rows | Where-Object {$_.t -ge $t0+2000 -and $_.t -lt $t0+8000});
                      'firing 8-22 s'=@($rows | Where-Object {$_.t -ge $t0+8000 -and $_.t -lt $t0+22000});
                      'blast+rest 22-60 s'=@($rows | Where-Object {$_.t -ge $t0+22000 -and $_.t -lt $t0+60000}) }
  $summary=foreach ($w in $phases.Keys) { $r=$phases[$w]
    [pscustomobject]@{phase=$w;frames=$r.Count;gpu_med_ms=Med($r.total);gpu_p95_ms=P95($r.total)} }
  $summary | Format-Table -AutoSize | Out-String | Tee-Object (Join-Path $out 'summary.txt')
}
(Select-String -LiteralPath $log -Pattern 'Debris: .*|Breach: .*|Wall wear: .*' | ForEach-Object {$_.Matches[0].Value}) -join "`n" | Tee-Object (Join-Path $out 'events.txt')
Get-ChildItem $out -Filter *.png | ForEach-Object { Write-Host $_.FullName }
