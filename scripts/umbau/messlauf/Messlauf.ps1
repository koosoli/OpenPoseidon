# WGPU-Umbau Messgeruest (Paket 0, 18.11.2026). Fuehrt einen Messplan (JSON) aus:
#   Arme abwechselnd, Wiederholungen, mehrere Szenen und Aufloesungen, eigener Benutzerordner je Arm.
# Das Spielerprofil (%APPDATA%\CWR\graphics.cfg) wird NUR gelesen: jeder Arm bekommt eine Kopie in
# <Umbau>\user\<arm>\graphics.cfg, darin die im Plan genannten Felder ersetzt (POSEIDON_USER_DIR).
# Vor dem ersten Lauf: Build-Stempel pruefen (BUILT-FROM.txt == expectCommit, exe+dll vorhanden).
# Ergebnis: <Umbau>\mess\<plan>\  (Logs, Bilder, manifest.csv, profil_spieler.cfg)
# Aufruf: powershell -ExecutionPolicy Bypass -File Messlauf.ps1 -Plan <plan.json>
param([Parameter(Mandatory = $true)][string]$Plan)
$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent (Split-Path -Parent $MyInvocation.MyCommand.Path)  # _OpenPoseidon-Umbau
if (-not (Test-Path (Join-Path $here 'watch_umbau.ps1'))) { $here = Split-Path -Parent $MyInvocation.MyCommand.Path }
$root = Split-Path $here
$game = Join-Path $root 'Remastered'
$mods = Join-Path $root 'Mods'
$p = Get-Content $Plan -Raw | ConvertFrom-Json
$out = Join-Path $here ("mess\" + $p.name)
New-Item -ItemType Directory -Force -Path $out | Out-Null
$status = Join-Path $out 'status.txt'
function St($m) { $l = "{0} {1}" -f (Get-Date -Format 'yyyy-MM-dd HH:mm:ss'), $m; Add-Content $status $l; Write-Host $l }

# Missionsordner: Dokumente liegen seit 11.11. auf H:
$mis = $null
foreach ($c in @((Join-Path ([Environment]::GetFolderPath('MyDocuments')) 'Cold War Assault\missions'),
                 (Join-Path $env:USERPROFILE 'Documents\Cold War Assault\missions'),
                 'H:\Users\Oliver\Documents\Cold War Assault\missions')) {
  if ($c -and (Test-Path $c)) { $mis = $c; break }
}
if (-not $mis) { St 'FEHLER: Missionsordner nicht gefunden'; exit 2 }
St "plan $($p.name), missionen $mis"

# Build-Stempel
function CheckBuild($b, $expect) {
  $dir = Join-Path $here $b
  foreach ($f in 'OpenPoseidon.exe', 'wgpu_renderer.dll', 'BUILT-FROM.txt') {
    if (-not (Test-Path (Join-Path $dir $f))) { St "FEHLER: $b\$f fehlt"; exit 3 }
  }
  $c = (Get-Content (Join-Path $dir 'BUILT-FROM.txt') | Where-Object { $_ -match '^commit=' }) -replace '^commit=', ''
  if ($expect -and ($c -ne $expect)) { St "FEHLER: $b ist $c, erwartet $expect"; exit 3 }
  St "build $b = $c"
}
CheckBuild $p.build $p.expectCommit
if ($p.calib) { CheckBuild $p.calib.build $p.calib.expectCommit }

# Spielerprofil lesen (nie schreiben)
$ownerCfg = Join-Path $env:APPDATA 'CWR\graphics.cfg'
if (-not (Test-Path $ownerCfg)) { St "FEHLER: $ownerCfg fehlt"; exit 4 }
Copy-Item $ownerCfg (Join-Path $out 'profil_spieler.cfg') -Force
$base = Get-Content $ownerCfg

function UserDir($armId, $cfg) {
  $d = Join-Path $here ("user\" + $armId)
  New-Item -ItemType Directory -Force -Path $d | Out-Null
  $lines = @($base)
  if ($cfg) {
    foreach ($prop in $cfg.PSObject.Properties) {
      $k = $prop.Name; $v = [string]$prop.Value; $hit = $false
      for ($i = 0; $i -lt $lines.Count; $i++) {
        if ($lines[$i] -match ("^\s*" + [regex]::Escape($k) + "\s*=")) { $lines[$i] = "$k=$v;"; $hit = $true }
      }
      if (-not $hit) { $lines += "$k=$v;" }
    }
  }
  [IO.File]::WriteAllText((Join-Path $d 'graphics.cfg'), (($lines -join "`r`n") + "`r`n"))
  return $d
}

$manifest = Join-Path $out 'manifest.csv'
if (-not (Test-Path $manifest)) { Add-Content $manifest 'start,ende,sekunden,exit,build,szene,aufloesung,arm,lauf,log' }

function RunOne($build, $scene, $res, $arm, $rep) {
  $w, $h = $res -split 'x'
  $tag = "{0}_{1}_{2}_r{3}" -f $scene.id, $res, $arm.id, $rep
  if ($build -ne $p.build) { $tag = "eich_" + $tag }
  if ($arm.build) { $build = [string]$arm.build }   # Arm-Feld build: anderer Build-Ordner fuer diesen Arm
  $log = Join-Path $out ($tag + '.log')
  if ((Test-Path $log) -and ((Get-Item $log).Length -gt 20000) -and -not $p.overwrite) { St "uebersprungen (vorhanden) $tag"; return }
  # Umgebung: gemeinsam, dann Arm
  $saved = @{}
  $envs = @{}
  if ($p.commonEnv) { foreach ($e in $p.commonEnv.PSObject.Properties) { $envs[$e.Name] = [string]$e.Value } }
  if ($arm.env) { foreach ($e in $arm.env.PSObject.Properties) { $envs[$e.Name] = [string]$e.Value } }
  $envs['POSEIDON_USER_DIR'] = (UserDir $arm.id $arm.cfg)
  foreach ($k in $envs.Keys) { $saved[$k] = [Environment]::GetEnvironmentVariable($k); [Environment]::SetEnvironmentVariable($k, $envs[$k]) }
  $render = if ($arm.render) { [string]$arm.render } else { 'wgpu' }   # Arm-Feld render: wgpu (Standard) oder gl33
  $argv = @('--render', $render, '--window', '--width', $w, '--height', $h, '-nosplash')
  if ($scene.mod) { $argv += @('--mods-dir', "`"$mods`"", '--mod', "`"$($scene.mod)`"") }
  $argv += @('--test-mission', "`"$(Join-Path $mis $scene.mission)`"", '--timeout', [string]$scene.timeout, '--log-file', "`"$log`"")
  if ($scene.shots) {
    $sd = Join-Path $out ("shots\" + $tag); New-Item -ItemType Directory -Force -Path $sd | Out-Null
    $spec = (($scene.shots -split ',') | ForEach-Object { "{0}:{1}\{2}.png" -f $_.Trim(), $sd, ($_.Trim() -replace 's$', '') }) -join ','
    $argv += @('--auto-screenshot', "`"$spec`"")
  }
  $exe = Join-Path $here ($build + '\OpenPoseidon.exe')
  $t0 = Get-Date
  St "start $tag"
  $proc = Start-Process -FilePath $exe -ArgumentList $argv -WorkingDirectory $game -PassThru
  $limit = [int]$scene.timeout + 240
  if (-not $proc.WaitForExit($limit * 1000)) {
    St "haengeschutz: $tag nach $limit s beendet"
    Stop-Process -Id $proc.Id -Force -ErrorAction SilentlyContinue
    Start-Sleep 5
  }
  $sec = [int]((Get-Date) - $t0).TotalSeconds
  $code = if ($proc.HasExited) { $proc.ExitCode } else { -1 }
  foreach ($k in $saved.Keys) { [Environment]::SetEnvironmentVariable($k, $saved[$k]) }
  Add-Content $manifest ("{0},{1},{2},{3},{4},{5},{6},{7},{8},{9}" -f $t0.ToString('s'), (Get-Date).ToString('s'), $sec, $code, $build, $scene.id, $res, $arm.id, $rep, (Split-Path $log -Leaf))
  St "ende $tag ($sec s, exit $code)"
  if (Test-Path (Join-Path $here 'STOP-MESSLAUF')) { St 'STOP-MESSLAUF gefunden, Abbruch'; exit 5 }
}

function Calib($when) {
  if (-not $p.calib) { return }
  $sc = $p.scenes | Where-Object { $_.id -eq $p.calib.scene } | Select-Object -First 1
  $arm = [pscustomobject]@{ id = "eich$when"; env = $null; cfg = $null }
  RunOne $p.calib.build $sc $p.calib.res $arm 1
}

Calib 'a'
for ($rep = 1; $rep -le [int]$p.reps; $rep++) {
  foreach ($sc in $p.scenes) {
    $resList = if ($sc.resolutions) { $sc.resolutions } else { $p.resolutions }
    foreach ($res in $resList) {
      $arms = @($p.arms)
      if ($rep % 2 -eq 0) { [array]::Reverse($arms) }   # Reihenfolge je Runde drehen (Waerme-/Drift-Ausgleich)
      foreach ($arm in $arms) {
        if ($arm.scenes -and -not (@($arm.scenes) -contains $sc.id)) { continue }   # Arm nur fuer bestimmte Szenen
        RunOne $p.build $sc $res $arm $rep
      }
    }
  }
}
Calib 'b'
St 'fertig'
exit 0
