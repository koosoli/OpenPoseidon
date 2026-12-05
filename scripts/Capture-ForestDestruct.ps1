# FOREST-DESTRUCT harness: trees inside an Everon forest block fall (dev-missions/forest-destruct.eden): an empty M1
# pushed into the forest's south edge, eight 120 mm shells inside it, an AI M113 along the edge, a save at the end.
# -Load runs dev-missions/forest-destruct-load.eden instead, which loads that save (same -User directory);
# -Mission forest-destruct-perf / forest-destruct-loadperf: the cost runs (triPerfStats lines in the log).
# Writes the mission's triScreenshot frames, the engine log and an mp4 of the f<k> frames into
# build/forest-destruct/<tag>/ and prints the FD lines (felled trees, tank / APC positions, save/load results).
# Run under the game lock:
#   LOCK_KIND=exclusive LOCK_OWNER=forest-destruct bash scripts/with-game-lock.sh powershell -File scripts/Capture-ForestDestruct.ps1 -Tag on
# -Set 'OP_FOREST_DESTRUCT=0' sets environment levers for this run only.
param([string]$Tag='on', [string]$Set='', [string]$Exe='', [switch]$Load, [string]$Mission='', [string]$User='', [string]$Shots='',
      [string]$Camera='5085 4160 9 34 -4', [int]$TimeoutS=300,
      [string]$GameDir='D:\SteamLibrary\steamapps\common\ARMA Cold War Assault')
$ErrorActionPreference='Stop'
if (!$env:LOCK_OWNER) {throw 'Use scripts/with-game-lock.sh'}
$root=Split-Path $PSScriptRoot -Parent
if (!$Exe) {$Exe=Join-Path $root 'dist\x64-win-rwdi\OpenPoseidon.exe'}
$out=Join-Path $root "build/forest-destruct/$Tag"
if (Test-Path $out) {Remove-Item -Recurse -Force $out}
New-Item -ItemType Directory -Force $out | Out-Null
if (!$User) {$User=Join-Path $out 'user'}
New-Item -ItemType Directory -Force $User | Out-Null
$env:POSEIDON_USER_DIR=$User
$env:TRI_OUTPUT_DIR=$out
$env:POSEIDON_FREEFLY_AGL='1'
$cfg=Join-Path $User 'graphics.cfg'
if (!(Test-Path $cfg)) {
  [IO.File]::WriteAllText($cfg, "qualityPreset=3;`nterrainDetail=4;`nmsaaSamples=4;`ndlssMode=-1;`nvsync=0;`nfpsCap=0;`n")
}
foreach ($kv in ($Set -split ';' | Where-Object {$_})) {
  $k,$v=$kv -split '=',2
  Set-Item -Path ("Env:" + $k.Trim()) -Value $v.Trim()
}
if (!$Mission) {$Mission=$(if ($Load) {'forest-destruct-load'} else {'forest-destruct'})}
$missionDir=Join-Path $root "dev-missions/$Mission.eden"
$log=Join-Path $out 'engine.log'
$pose=@($Camera -split '\s+' | Where-Object {$_})
$argv=@('--render','wgpu','--window','--no-dev','--width','1280','--height','720',
        '--test-mission',('"'+$missionDir+'"'),'--test-world-freefly') + $pose + @('--log-file',('"'+$log+'"'))
# -Shots '70s:loaded,90s:loaded2': app-time screenshots into the output folder (the last one ends the game): a load
# replaces the mission's script, so a load run takes its after-load frames this way
if ($Shots) {
  $spec=(($Shots -split ',') | ForEach-Object { $t,$n=$_ -split ':',2; "$t" + ':' + (Join-Path $out "$n.png") }) -join ','
  $argv+=@('--auto-screenshot',('"'+$spec+'"'))
}
@{exe=$Exe;exeTime=(Get-Item $Exe).LastWriteTime.ToString('o');dllTime=(Get-Item (Join-Path (Split-Path $Exe) 'wgpu_renderer.dll')).LastWriteTime.ToString('o');
  head=(& git -C $root rev-parse HEAD);set=$Set;camera=$Camera;argv=$argv} | ConvertTo-Json | Set-Content (Join-Path $out 'provenance.json')
$p=Start-Process -FilePath $Exe -WorkingDirectory $GameDir -WindowStyle Hidden -PassThru -ArgumentList $argv `
     -RedirectStandardOutput (Join-Path $out 'stdout.txt') -RedirectStandardError (Join-Path $out 'stderr.txt')
$null=$p.Handle
try {
  if (!$p.WaitForExit($TimeoutS*1000)) {Write-Warning "Forest capture $Tag timed out"}
} finally { if (!$p.HasExited) {$p.Kill()} }
if (Test-Path $log) {
  Select-String -LiteralPath $log -Pattern 'FD |FOREST-DESTRUCT|triPerfStats|Validation Error|panicked at|DeviceLost|triForestDestruct|JIP: ' |
    ForEach-Object { $_.Line } | Select-Object -First 60
}
# the clip: f<k> frames in order, 5 fps (one frame per 0.2 s of mission time)
# triScreenshot names files <index>_<name>.png
$frames=@(Get-ChildItem $out -Filter '*_f*.png' -ErrorAction SilentlyContinue | Where-Object { $_.BaseName -match '^\d+_f\d+$' } |
  Sort-Object { [int]($_.BaseName -split '_')[0] })
if ($frames.Count -gt 4) {
  $ff=& python -c "import imageio_ffmpeg;print(imageio_ffmpeg.get_ffmpeg_exe())"
  $seq=Join-Path $out 'seq'
  New-Item -ItemType Directory -Force $seq | Out-Null
  for ($i=0; $i -lt $frames.Count; $i++) { Copy-Item $frames[$i].FullName (Join-Path $seq ('{0:D4}.png' -f $i)) }
  $mp4=Join-Path $out "forest-destruct-$Tag.mp4"
  & $ff -y -loglevel error -framerate 5 -i (Join-Path $seq '%04d.png') -vf 'scale=1280:-2,format=yuv420p' -c:v libx264 -crf 20 $mp4
  Write-Host "clip: $mp4 ($($frames.Count) frames)"
}
Get-ChildItem $out -Filter '*.png' | Where-Object { $_.BaseName -notmatch '^\d+_f\d+$' } | ForEach-Object { Write-Host $_.FullName }
