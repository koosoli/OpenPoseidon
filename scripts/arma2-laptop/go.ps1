# Arma 2 test harness (OpenPoseidon --arma2) on the laptop: plays every mission of a list for
# N seconds. Lives in <CWA>\_OpenPoseidon-Arma2 and is started by go.cmd or by the watcher
# (watch.ps1, request.txt). Settings in job.txt (KEY=value): DEPLOY, LIST, OUT, SECONDS, RENDER,
# SHOTS, EXTRA, EVAL, PERIOD, WAIT, QUIET, any OP_*/WGPU_*/WGR_*/POSEIDON_* variable. Mission
# lines may carry their own settings: 'mission|KEY=value|KEY=value'. Writes go.status,
# <OUT>\<mission>.log, screenshots (SHOTS=1) and <OUT>\exitcodes.txt. A file named STOP
# (stop.cmd) ends the run after the current mission.
param([string]$JobFile = 'job.txt')
$ErrorActionPreference = 'Stop'
$here = $PSScriptRoot
$game = 'C:\Program Files (x86)\Steam\steamapps\common\ARMA Cold War Assault\Remastered'
$a2   = 'C:\Program Files (x86)\Steam\steamapps\common\Arma 2'
$job = @{ WAIT='480'; QUIET='90'; DEPLOY='0'; LIST='missions_all.txt'; OUT='tests'; SECONDS='40'; RENDER='gl33'; EXTRA='--window'; SHOTS='0'; EVAL=''; PERIOD=''; LIMIT='' }
$jobPath = if ([IO.Path]::IsPathRooted($JobFile)) { $JobFile } else { Join-Path $here $JobFile }
if (Test-Path $jobPath) {
  Get-Content $jobPath | ForEach-Object { if ($_ -match '^\s*([A-Z0-9_]+)\s*=(.*)$') { $job[$matches[1]] = $matches[2].Trim() } }
}
$status = "$here\go.status"
function St($s) { "$(Get-Date -Format 'HH:mm:ss') $s" | Add-Content $status }
Set-Content $status "start $(Get-Date -Format s)"
Remove-Item "$here\STOP" -ErrorAction SilentlyContinue
# One game at a time (the development guidelines rule 0d): another session's or the owner's OpenPoseidon is
# waited for; the run starts after none has been seen for QUIET seconds. WAIT=0 gives up at once.
function Wait-GameFree {
  $quiet = [int]$job.QUIET; $deadline = (Get-Date).AddMinutes([int]$job.WAIT); $free = $null; $said = $false
  while ($true) {
    if (Test-Path "$here\STOP") { St 'STOPPED while waiting'; exit 1 }
    # leitstand rule 4: the iGPU fix (prio 3) goes first on this laptop -- its queue must be empty
    $igpu = Get-ChildItem (Join-Path (Split-Path $here) '_OpenPoseidon-ForestVox\queue') -File -ErrorAction SilentlyContinue
    if ((Get-Process OpenPoseidon -ErrorAction SilentlyContinue) -or $igpu) {
      $free = $null
      if (-not $said) { St 'BUSY: OpenPoseidon laeuft schon, warte'; $said = $true }
      if ((Get-Date) -gt $deadline) { St 'BUSY: gave up waiting'; exit 1 }
    } elseif (-not $free) { $free = Get-Date }
    elseif (((Get-Date) - $free).TotalSeconds -ge $quiet) { if ($said) { St 'free' }; return }
    Start-Sleep 5
  }
}
# DEPLOY=1: unpack the newest CI artifact zip (OpenPoseidon-Windows-MrDudeX-arma2-<sha>*.zip)
# from incoming\, this folder or the user's Downloads into bin\ and stamp bin\DEPLOYED-FROM.txt.
if ($job.DEPLOY -eq '1') {
  $dirs = @("$here\incoming", $here, (Join-Path $env:USERPROFILE 'Downloads')) | Where-Object { Test-Path $_ }
  $zipItem = $dirs | ForEach-Object { Get-ChildItem $_ -Filter 'OpenPoseidon-Windows-MrDudeX-arma2-*.zip' -ErrorAction SilentlyContinue } |
    Sort-Object LastWriteTime -Descending | Select-Object -First 1
  if (-not $zipItem) { St 'NO ZIP (OpenPoseidon-Windows-MrDudeX-arma2-*.zip in incoming, here or Downloads)'; exit 1 }
  Wait-GameFree
  $ex = Join-Path $here 'bin.new'
  Remove-Item $ex -Recurse -Force -ErrorAction SilentlyContinue
  St "deploy $($zipItem.FullName)"
  Expand-Archive $zipItem.FullName $ex -Force
  if (-not (Test-Path "$ex\OpenPoseidon.exe") -or -not (Test-Path "$ex\wgpu_renderer.dll")) { St 'ZIP INCOMPLETE'; exit 1 }
  $bin = Join-Path $here 'bin'
  New-Item -ItemType Directory -Force $bin | Out-Null
  $t = Get-Date
  Copy-Item "$ex\*" $bin -Recurse -Force
  foreach ($f in Get-ChildItem $bin -File) { $f.LastWriteTime = $t }
  Remove-Item $ex -Recurse -Force -ErrorAction SilentlyContinue
  $built = if (Test-Path "$bin\BUILT-FROM.txt") { Get-Content "$bin\BUILT-FROM.txt" } else { @() }
  ($built + "installed from $($zipItem.FullName) by _OpenPoseidon-Arma2\go.ps1" + "deployed=$(Get-Date -Format 'dd.MM.yyyy HH:mm')") | Set-Content "$bin\DEPLOYED-FROM.txt"
  St "DEPLOYED $(($built | Select-String 'commit=') -join ' ')"
}
# ENGINE=orig: the same list in the original game (Arma 2 OA with Arma 2's data, Combined
# Operations) for comparison, as the owner allowed on 2026-11-03: started, given SECONDS, then
# closed; its own report (.RPT) of each mission is copied to <OUT>\<mission>.rpt. Nothing in the
# game folders is changed: the profile lives in <here>\a2oa_profile. Mission lines are what
# playMission takes (an addon mission path, or a folder name under the profile's missions).
if ($job.ENGINE -eq 'orig') {
  $oa = 'C:\Program Files (x86)\Steam\steamapps\common\Arma 2 Operation Arrowhead 33930'
  $oaExe = Join-Path $oa 'ArmA2OA.exe'
  if (-not (Test-Path $oaExe)) { St "NO ORIGINAL EXE: $oaExe"; exit 1 }
  $prof = Join-Path $here 'a2oa_profile'
  New-Item -ItemType Directory -Force $prof | Out-Null
  $out = Join-Path $here $job.OUT
  New-Item -ItemType Directory -Force $out | Out-Null
  $missions = Get-Content (Join-Path $here $job.LIST) | Where-Object { $_.Trim() -ne '' -and -not $_.Trim().StartsWith('#') }
  $i = 0
  foreach ($line in $missions) {
    $i++
    if (Test-Path "$here\STOP") { St 'STOPPED'; break }
    # one game at a time (leitstand rule 4): another session's OpenPoseidon (the iGPU
    # measurements on this laptop) is waited for, as in the OpenPoseidon branch below
    Wait-GameFree
    $m = $line.Trim().Split('|')[0].Trim()
    $name = ($m -replace '[\\/:]', '_')
    St "[orig $i/$($missions.Count)] $m"
    Get-ChildItem $prof -Filter '*.rpt' -ErrorAction SilentlyContinue | Remove-Item -ErrorAction SilentlyContinue
    $camp = if ($job.CAMPAIGN) { $job.CAMPAIGN } else { '' }
    $pm = $m; if ($m -like '*::*') { $camp, $pm = $m -split '::', 2 }
    $init = "-init=playMission['$camp','$pm']"
    # AUTOTEST=<cfg>: the game's own -autotest instead of playMission (no briefing to click through)
    if ($job.AUTOTEST) { $init = "-autotest=$(Join-Path $here $job.AUTOTEST)" }
    $mods = "$a2;EXPANSION;ca"; if ($job.ORIGMOD) { $mods += ";" + (Join-Path $here $job.ORIGMOD) }
    $al = @("`"-mod=$mods`"", '-window', '-nosplash', '-showScriptErrors', '-noPause', "`"-profiles=$prof`"", '-name=OPTest', "`"$init`"")
    $sw = [Diagnostics.Stopwatch]::StartNew()
    $p = Start-Process -FilePath $oaExe -ArgumentList $al -WorkingDirectory $oa -PassThru
    $null = $p.Handle
    $exited = $p.WaitForExit(([int]$job.SECONDS + 90) * 1000)
    if (-not $exited) { $null = $p.CloseMainWindow(); if (-not $p.WaitForExit(15000)) { Stop-Process -Id $p.Id -Force -ErrorAction SilentlyContinue }; Start-Sleep 3 }
    $code = if ($exited) { $p.ExitCode } else { 'CLOSED' }
    $rpt = Get-ChildItem $prof -Filter '*.rpt' -Recurse -ErrorAction SilentlyContinue | Sort-Object LastWriteTime -Descending | Select-Object -First 1
    if (-not $rpt) { $rpt = Get-ChildItem (Join-Path $env:LOCALAPPDATA 'ArmA 2 OA') -Filter '*.rpt' -ErrorAction SilentlyContinue | Sort-Object LastWriteTime -Descending | Select-Object -First 1 }
    if ($rpt) { Copy-Item $rpt.FullName (Join-Path $out "$name.rpt") -Force }
    "$m`t$code`t$([int]$sw.Elapsed.TotalSeconds)`t$(if ($rpt) { $rpt.FullName } else { 'no rpt' })" | Add-Content (Join-Path $out 'exitcodes.txt')
    Start-Sleep 3
  }
  St 'DONE'
  exit 0
}
$exe = Join-Path $here 'bin\OpenPoseidon.exe'
if (-not (Test-Path $exe)) { St "NO EXE: $exe"; exit 1 }
if (-not $job.LIST -or $job.LIST -eq 'none') { St 'DONE (no list)'; exit 0 }
Wait-GameFree
St "exe $exe"
$out = Join-Path $here $job.OUT
New-Item -ItemType Directory -Force $out | Out-Null
$secs = [int]$job.SECONDS
$env:OP_A2_EVAL = $job.EVAL; $env:OP_A2_PERIOD = $job.PERIOD
foreach ($k in @($job.Keys)) { if ($k -like 'OP_*' -or $k -like 'WGPU_*' -or $k -like 'WGR_*' -or $k -like 'POSEIDON_*') { Set-Item "env:$k" $job[$k] } }
$missions = Get-Content (Join-Path $here $job.LIST) | Where-Object { $_.Trim() -ne '' -and -not $_.Trim().StartsWith('#') }
$i = 0
foreach ($line in $missions) {
  $i++
  if (Test-Path "$here\STOP") { St 'STOPPED'; break }
  if (Get-Process OpenPoseidon -ErrorAction SilentlyContinue) { Wait-GameFree }
  $parts = $line.Trim().Split('|'); $m = $parts[0].Trim(); $perMission = @{}
  foreach ($kv in $parts[1..($parts.Count)]) { if ($kv -match '^\s*([A-Z0-9_]+)\s*=(.*)$') { $perMission[$matches[1]] = $matches[2].Trim(); if ($matches[1] -ne 'SECONDS') { Set-Item "env:$($matches[1])" $matches[2].Trim() } } }
  $name = ($m -replace '[\\/:]', '_'); if ($perMission.Count -gt 0) { $name = "$name`_$i" }
  $log = Join-Path $out "$name.log"
  Remove-Item $log -ErrorAction SilentlyContinue
  St "[$i/$($missions.Count)] $m"
  $ms = if ($perMission.ContainsKey('SECONDS')) { [int]$perMission['SECONDS'] } else { $secs }
  $al = @('--arma2', "`"$a2`"", '--arma2-mission', "`"$m`"", '--arma2-test-seconds', "$ms", '--log-file', "`"$log`"")
  if ($job.RENDER -ne '') { $al += @('--render', $job.RENDER) }
  if ($job.EXTRA -ne '') { $al += $job.EXTRA.Split(' ') }
  if ($job.SHOTS -eq '1') { $env:OP_A2_SHOT = Join-Path $out $name } else { Remove-Item env:OP_A2_SHOT -ErrorAction SilentlyContinue }
  $sw = [Diagnostics.Stopwatch]::StartNew()
  $p = Start-Process -FilePath $exe -ArgumentList $al -WorkingDirectory $game -PassThru
  $null = $p.Handle
  $limit = if ($job.LIMIT -ne '') { [int]$job.LIMIT } else { $ms + 240 }
  $timedOut = -not $p.WaitForExit($limit * 1000)
  if ($timedOut) { Stop-Process -Id $p.Id -Force -ErrorAction SilentlyContinue; Start-Sleep 2 }
  $code = if ($timedOut) { 'TIMEOUT' } else { $p.ExitCode }
  "$m`t$code`t$([int]$sw.Elapsed.TotalSeconds)" | Add-Content (Join-Path $out 'exitcodes.txt')
  foreach ($k in $perMission.Keys) { if ($job.ContainsKey($k)) { Set-Item "env:$k" $job[$k] } else { Remove-Item "env:$k" -ErrorAction SilentlyContinue } }
  Start-Sleep 2
}
St 'DONE'
