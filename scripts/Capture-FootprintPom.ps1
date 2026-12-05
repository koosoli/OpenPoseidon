# FOOTPRINT-POM A/B: dev-missions/footprint-pom.eden on Everon, 1280x720 windowed, fixed freefly poses. Soldiers walk
# the airfield grass and the forest floor, an M1 drives past; at every pose the prints are switched off and on
# (triRenderTune footprint_pom: the SAME prints flat, then pressed) and one frame of each kept. GPU regions 31/32
# (terrain prepass / colour) and the frame total are traced every frame; the TUNE_MARK lines bound the windows.
# Run under the game lock (timing: exclusive):
#   LOCK_OWNER=footprint-pom bash scripts/with-game-lock.sh powershell -File scripts/Capture-FootprintPom.ps1 -Tag on -Set "WGR_FOOTPRINT_POM=1"
# Without WGR_FOOTPRINT_POM=1 the march is compiled out (today's shader): the cost baseline.
param([string]$Tag='on', [string]$Set='', [string]$Exe='', [int]$TimeoutSec=420,
      [string]$GameDir='D:\SteamLibrary\steamapps\common\ARMA Cold War Assault')
$ErrorActionPreference='Stop'
if (!$env:LOCK_OWNER) {throw 'Use scripts/with-game-lock.sh'}
if (Get-Process OpenPoseidon -ErrorAction SilentlyContinue) {throw 'A game instance is already running'}
$root=Split-Path $PSScriptRoot -Parent
if (!$Exe) {$Exe=Join-Path $root 'dist\x64-win-rwdi\OpenPoseidon.exe'}
$out=Join-Path $root "build/footprint-pom/$Tag"
if (Test-Path $out) {Remove-Item -Recurse -Force $out}
$user=Join-Path $out 'user'
New-Item -ItemType Directory -Force $user | Out-Null
$env:POSEIDON_USER_DIR=$user
$env:TRI_OUTPUT_DIR=$out
[IO.File]::WriteAllText((Join-Path $user 'graphics.cfg'), "qualityPreset=3;`nterrainDetail=4;`nmsaaSamples=4;`ndlssMode=-1;`nvsync=0;`nfpsCap=0;`n")
# prints live 120 s (shipped 10 s) so every pose sees them at full depth; grass blades off so the ground shows
$env:POSEIDON_MARK_TTL='120'
$env:WGR_GRASS='0'
# forest-load race (coordinator 2026-11-18): deterministic forests until the preparse fix lands
$env:POSEIDON_LOAD_PREPARSE='0'
# a private copy of the tree packs: a capture must never evict the player's generated trees
$env:OP_GROVE_CACHE=$(if ($env:FOOTPRINT_GROVE_CACHE) {$env:FOOTPRINT_GROVE_CACHE} else {'D:\OPBuild\footprint-pom\gcache'})
$env:OP_GROVE_GENERATE='0'
$env:WGR_GPU_TRACE_REGIONS='31,32'
$env:WGR_GROUND_DENTS_TRACE='1'
Remove-Item Env:WGR_FOOTPRINT_POM -ErrorAction SilentlyContinue
foreach ($kv in ($Set -split ';' | Where-Object {$_})) {
  $k,$v=$kv -split '=',2
  Set-Item -Path ("Env:" + $k.Trim()) -Value $v.Trim()
}
$mission=Join-Path $root 'dev-missions/footprint-pom.eden'
$log=Join-Path $out 'engine.log'
$err=Join-Path $out 'stderr.txt'
$argv=@('--render','wgpu','--window','--no-dev','--width','1280','--height','720',
        '--test-mission',('"'+$mission+'"'),'--test-world-freefly','4700','3880','60','0','-30','--log-file',('"'+$log+'"'))
@{exe=$Exe;exeTime=(Get-Item $Exe).LastWriteTime.ToString('o');exeHash=(Get-FileHash $Exe).Hash;
  dllHash=(Get-FileHash (Join-Path (Split-Path $Exe) 'wgpu_renderer.dll')).Hash;
  head=(& git -C $root rev-parse HEAD);set=$Set;argv=$argv} | ConvertTo-Json | Set-Content (Join-Path $out 'provenance.json')
$p=Start-Process -FilePath $Exe -WorkingDirectory $GameDir -WindowStyle Hidden -PassThru -ArgumentList $argv `
     -RedirectStandardOutput (Join-Path $out 'stdout.txt') -RedirectStandardError $err
$null=$p.Handle
try {
  if (!$p.WaitForExit($TimeoutSec*1000)) {Write-Host "Footprint capture $Tag timed out"}
} finally { if (!$p.HasExited) {$p.Kill()} }
if (Select-String -LiteralPath $log -Pattern 'Validation Error|panicked at|DeviceLost' -Quiet) {Write-Host "RENDERER ERROR in $Tag"}
# windows: from each footprint_pom switch to the next mark, the first 0.8 s dropped (pose change, upload)
$events=@(Select-String -LiteralPath $err -Pattern '^TUNE_MARK t=([0-9.]+) name=(\S+) value=(\S+)' | ForEach-Object {
  $g=$_.Matches[0].Groups; [pscustomobject]@{t=[double]$g[1].Value;name=$g[2].Value;value=$g[3].Value}})
$rows=@(Select-String -LiteralPath $err -Pattern '^GPU_TRACE t=([0-9.]+) total=([-0-9.]+) 31=([-0-9.]+) 32=([-0-9.]+)' | ForEach-Object {
  $g=$_.Matches[0].Groups; [pscustomobject]@{t=[double]$g[1].Value;total=[double]$g[2].Value;pre=[double]$g[3].Value;col=[double]$g[4].Value}})
function Med($xs) { $s=@($xs | Sort-Object); if ($s.Count) {$s[[int][math]::Floor($s.Count/2)]} else {-1} }
$shots=@(Get-ChildItem $out -Filter *.png | Sort-Object Name | ForEach-Object {$_.BaseName})
$summary=@()
$pose=0
for ($i=0; $i -lt $events.Count; $i++) {
  $e=$events[$i]
  if ($e.name -eq 'mark_pose') {$pose=[int][double]$e.value; continue}
  if ($e.name -ne 'footprint_pom' -or $pose -lt 1 -or $pose -gt 90) {continue}
  $end=if ($i+1 -lt $events.Count) {$events[$i+1].t} else {[double]::MaxValue}
  $w=@($rows | Where-Object {$_.t -gt $e.t+800 -and $_.t -lt $end-300})
  $summary+=[pscustomobject]@{pose=$pose;dents=$e.value;frames=$w.Count;terrain_colour=Med($w.col);terrain_prepass=Med($w.pre);total=Med($w.total)}
}
$summary | Format-Table -AutoSize | Out-String | Tee-Object (Join-Path $out 'summary.txt')
$summary | ConvertTo-Json | Set-Content (Join-Path $out 'summary.json')
Select-String -LiteralPath $err -Pattern '^GROUND_DENTS' | Select-Object -Last 5 | ForEach-Object {$_.Line}
Write-Host ("shots: " + ($shots -join ' '))
