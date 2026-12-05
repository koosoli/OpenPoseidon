# ROAD-WEAR / RAIN-WET GPU cost: arms in A B B A order (x Reps), one fixed freefly pose, N shots each; prints
# the median GPU frame, 3D colour pass and terrain colour of the engine log's last 8 GPU windows per run.
# Run under the EXCLUSIVE game lock (timings):
#   LOCK_OWNER=road-rain-bench bash scripts/with-game-lock.sh powershell -File scripts/Bench-RoadRain.ps1 -Out D:\...\bench
# -ArmList 'name=K=V,K=V;name2=...' ('-' = no switch); -Rain: overcast/rain 1 from the start with the wetness forced to 1.
param([Parameter(Mandatory)][string]$Out, [string]$ArmList='off=-;on=WGR_ROAD_WEAR=1', [int]$Reps=1,
      [string]$Pose='4883.6 11660 1.6 171 -12', [switch]$Rain, [int]$First=75, [int]$Shots=8, [float]$Step=2,
      [string]$Exe='', [string]$GameDir='D:\SteamLibrary\steamapps\common\ARMA Cold War Assault')
$ErrorActionPreference='Stop'
if (!$env:LOCK_OWNER) {throw 'Use scripts/with-game-lock.sh'}
if (Get-Process OpenPoseidon -ErrorAction SilentlyContinue) {throw 'another OpenPoseidon is running: a timing run needs the machine'}
$root=Split-Path $PSScriptRoot -Parent
if (!$Exe) {$Exe=Join-Path $root 'dist\x64-win-rwdi\OpenPoseidon.exe'}
if (Test-Path $Out) {throw "$Out exists: pick a new -Out (nothing is deleted)"}
New-Item -ItemType Directory -Force $Out | Out-Null
$env:OP_GROVE_CACHE='D:\OPBuild\road-rain\gcache'
$env:OP_GROVE_GENERATE='0'
$env:POSEIDON_NO_LLM='1'
$env:POSEIDON_VSYNC='0'
$env:POSEIDON_FPS_CAP='0'
$env:WGR_GPU_REGIONS_ALL='1'
$env:POSEIDON_FREEFLY_AGL='1'
$env:POSEIDON_FREEFLY_DRIFT='0,0,0'
$switches=@('WGR_ROAD_WEAR','WGR_RAIN_WET_SURFACES','WGR_TERRAIN_PUDDLE_WETNESS')
$mission=Join-Path $Out 'road-rain.eden'
Copy-Item -Recurse (Join-Path $root 'dev-missions/road-rain.eden') $mission
$wx= if ($Rain) {'0 setOvercast 1;0 setRain 1'} else {'0 setOvercast 0;0 setRain 0'}
$sqm=Join-Path $mission 'mission.sqm'
$t=(Get-Content $sqm -Raw).Replace('@WEATHER@',$wx).Replace('@CARX@','4886.2').Replace('@CARZ@','11643').Replace('@CARAZ@','171')
[IO.File]::WriteAllText($sqm,$t)
[IO.File]::WriteAllText((Join-Path $mission 'shots.sqs'),"player setPos [4700, 3900, 0]`r`n")
$Arms=@($ArmList -split ';' | Where-Object {$_})
$order=@()
for ($r=1; $r -le $Reps; $r++) { $order += $Arms; $rev=@($Arms); [array]::Reverse($rev); $order += $rev }
$k=0
$pose=@($Pose -split '\s+' | Where-Object {$_})
foreach ($spec in $order) {
  $k++
  $arm,$envs=$spec.Split('=',2)
  foreach ($s in $switches) {Remove-Item "Env:$s" -ErrorAction SilentlyContinue}
  if ($Rain) {$env:WGR_TERRAIN_PUDDLE_WETNESS='1'}
  if ($envs -and $envs -ne '-') { foreach ($kv in $envs.Split(',')) { $a,$b=$kv.Split('=',2); Set-Item "Env:$a" $b } }
  $dir=Join-Path $Out ("{0:D2}_{1}" -f $k,$arm)
  $user=Join-Path $dir 'user'
  New-Item -ItemType Directory -Force $user | Out-Null
  $env:POSEIDON_USER_DIR=$user
  [IO.File]::WriteAllText((Join-Path $user 'graphics.cfg'), "qualityPreset=3;`nterrainDetail=4;`nmsaaSamples=4;`ndlssMode=-1;`nvsync=0;`nfpsCap=0;`n")
  $trig=@(); for ($i=0; $i -lt $Shots; $i++) { $trig += "$($First + $i*$Step)s:$dir\s$i.png" }
  $argv=@('--render=wgpu','--window','--width=1280','--height=720','--no-dev','-nosplash','--test-mission',('"'+$mission+'"'),
          '--test-world-freefly') + $pose + @('--auto-screenshot',('"'+($trig -join ',')+'"'),
          '--capture-metrics',('"'+(Join-Path $dir 'metrics.json')+'"'),'--log-file',('"'+(Join-Path $dir 'game.log')+'"'))
  @{exe=$Exe;exeHash=(Get-FileHash $Exe).Hash;dllHash=(Get-FileHash (Join-Path (Split-Path $Exe) 'wgpu_renderer.dll')).Hash;
    head=(& git -C $root rev-parse HEAD);arm=$spec;rain=[bool]$Rain;pose=$Pose} | ConvertTo-Json | Set-Content (Join-Path $dir 'provenance.json')
  $p=Start-Process -FilePath $Exe -WorkingDirectory $GameDir -WindowStyle Hidden -PassThru -ArgumentList $argv `
       -RedirectStandardOutput (Join-Path $dir 'out.txt') -RedirectStandardError (Join-Path $dir 'err.txt')
  $deadline=(Get-Date).AddSeconds($First + $Shots*$Step + 90)
  while (!$p.HasExited) {
    if (@(Get-Process OpenPoseidon -ErrorAction SilentlyContinue | Where-Object {$_.Id -ne $p.Id}).Count -gt 0) {'other game' | Add-Content (Join-Path $dir 'CONTENDED')}
    if ((Get-Date) -gt $deadline) { Stop-Process -Id $p.Id -Force; break }
    if (Test-Path (Join-Path $dir "s$($Shots-1).png")) { Start-Sleep 2; Stop-Process -Id $p.Id -Force -ErrorAction SilentlyContinue; break }
    Start-Sleep -Seconds 2
  }
  # --capture-metrics keeps only the last shot (one file per run without POSEIDON_FREEFLY_POSES); the engine log's
  # periodic GPU windows are the samples: the last 8 "Lighting GPU ms ... frame=", "Segment GPU ms ... colour_pass="
  # (the 3D colour pass, where the roads and vehicles draw) and "Terrain GPU ms ... colour=".
  $log=Get-Content (Join-Path $dir 'game.log') -Raw
  $pick={ param($re) @([regex]::Matches($log,$re) | ForEach-Object {[double]$_.Groups[1].Value} | Select-Object -Last 8) }
  $vals=& $pick 'Lighting GPU ms:.*?frame=([0-9.]+)'
  $cps=& $pick 'Segment GPU ms:.*?colour_pass=([0-9.]+)'
  $tcs=& $pick 'Terrain GPU ms:.*?colour=([0-9.]+)'
  $medf={ param($a) if ($a.Count) {($a | Sort-Object)[[int][math]::Floor($a.Count/2)]} else {-1} }
  $med=& $medf $vals
  "{0} {1}: 3D colour pass median {2:N3} ms, terrain colour {3:N3} ms" -f $k,$arm,(& $medf $cps),(& $medf $tcs) | Tee-Object -Append (Join-Path $Out 'summary.txt')
  "{0} {1}: GPU frame median {2:N3} ms over {3} log windows ({4})" -f $k,$arm,$med,$vals.Count,(($vals | ForEach-Object {'{0:N2}' -f $_}) -join ' ') | Tee-Object -Append (Join-Path $Out 'summary.txt')
  Start-Sleep -Seconds 3
}
