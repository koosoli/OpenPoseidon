# VBS1R-RUTS A/B in ONE game run (dev-missions/vbs1r-ruts.eden): a truck and a tank drive three laps over a dry field with
# dust ruts and the dust coat OFF (before) then ON (after), then over soaked ground (the existing mud, control).
# Freefly, 1280x720 windowed, private user dir and Grove cache. Screenshots and a per-frame GPU trace go to
# build/vbs1r-ruts/<tag>/; each mark's window (0.5..3.5 s after it) is summarised. Run under the game lock:
#   LOCK_OWNER=vbs1r-ruts bash scripts/with-game-lock.sh powershell -File scripts/Capture-Vbs1rRuts.ps1 -GroveCache D:\OPBuild\vbs1r-ruts\gcache
param([string]$Tag='ab', [string]$Set='', [string]$Exe='', [string]$GroveCache='',
      [string]$GameDir='D:\SteamLibrary\steamapps\common\ARMA Cold War Assault')
$ErrorActionPreference='Stop'
if (!$env:LOCK_OWNER) {throw 'Use scripts/with-game-lock.sh'}
if (Get-Process OpenPoseidon -ErrorAction SilentlyContinue) {throw 'A game instance is already running'}
if (!$GroveCache) {throw 'Pass -GroveCache: a private directory, never the owner''s %LOCALAPPDATA% cache'}
$root=Split-Path $PSScriptRoot -Parent
if (!$Exe) {$Exe=Join-Path $root 'dist\x64-win-rwdi\OpenPoseidon.exe'}
$out=Join-Path $root "build/vbs1r-ruts/$Tag"
if (Test-Path $out) {Remove-Item -Recurse -Force $out}
$user=Join-Path $out 'user'
New-Item -ItemType Directory -Force $user | Out-Null
New-Item -ItemType Directory -Force $GroveCache | Out-Null
$env:POSEIDON_USER_DIR=$user
$env:OP_GROVE_CACHE=$GroveCache
$env:OP_GROVE_GENERATE='0'
$env:TRI_OUTPUT_DIR=$out
[IO.File]::WriteAllText((Join-Path $user 'graphics.cfg'), "qualityPreset=3;`nterrainDetail=4;`ndlssMode=-1;`nmsaaSamples=1;`nvsync=0;`nfpsCap=0;`n")
$env:POSEIDON_WIND_OVERRIDE='2 90 0'
$env:POSEIDON_MUD_ANY_SOIL='1'      # the wet arm runs on airfield grass; roads, water, snow and roofs stay excluded
$env:WGR_GPU_TRACE_REGIONS='56'
$env:WGR_GROUND_DENTS_TRACE='1'     # every triRenderTune prints a TUNE_MARK on the GPU_TRACE clock
foreach ($kv in ($Set -split ';' | Where-Object {$_})) {
  $k,$v=$kv -split '=',2
  Set-Item -Path ("Env:" + $k.Trim()) -Value $v.Trim()
}
$mission=Join-Path $root 'dev-missions/vbs1r-ruts.eden'
$log=Join-Path $out 'engine.log'
$err=Join-Path $out 'stderr.txt'
$argv=@('--render','wgpu','--window','--no-dev','--width','1280','--height','720',
        '--test-mission',('"'+$mission+'"'),'--test-world-freefly','6200','5860','60','0','-10','--log-file',('"'+$log+'"'))
@{exe=$Exe;exeHash=(Get-FileHash $Exe).Hash;dllHash=(Get-FileHash (Join-Path (Split-Path $Exe) 'wgpu_renderer.dll')).Hash;
  head=(& git -C $root rev-parse HEAD);set=$Set;argv=$argv} | ConvertTo-Json | Set-Content (Join-Path $out 'provenance.json')
$p=Start-Process -FilePath $Exe -WorkingDirectory $GameDir -WindowStyle Hidden -PassThru -ArgumentList $argv `
     -RedirectStandardOutput (Join-Path $out 'stdout.txt') -RedirectStandardError $err
$null=$p.Handle
try {
  if (!$p.WaitForExit(540000)) {Write-Host "run did not exit by itself; killing it"}
} finally { if (!$p.HasExited) {$p.Kill()} }
if (Select-String -LiteralPath $log -Pattern 'Validation Error|panicked at|DeviceLost' -Quiet) {Write-Host "RENDERER ERROR in $Tag (see engine.log)"}
$rows=@(Select-String -LiteralPath $err -Pattern '^GPU_TRACE t=(\d+) total=([-0-9.]+)' | ForEach-Object {
  $g=$_.Matches[0].Groups
  [pscustomobject]@{t=[double]$g[1].Value;total=[double]$g[2].Value}
})
$marks=@{}
Select-String -LiteralPath $err -Pattern '^TUNE_MARK t=(\d+) name=(mark_\w+)' | ForEach-Object {
  $marks[$_.Matches[0].Groups[2].Value]=[double]$_.Matches[0].Groups[1].Value }
function Med($xs) { $s=@($xs | Sort-Object); if ($s.Count) {$s[[int][math]::Floor($s.Count/2)]} else {-1} }
$summary=foreach ($m in 'mark_0','mark_1','mark_2') {
  if (!$marks.ContainsKey($m)) { [pscustomobject]@{window=$m;frames=0;total_med=-1}; continue }
  $t0=$marks[$m]+500; $t1=$marks[$m]+3500
  $r=@($rows | Where-Object {$_.t -ge $t0 -and $_.t -lt $t1})
  [pscustomobject]@{window=$m;frames=$r.Count;total_med=Med($r.total)}
}
$summary | Format-Table -AutoSize | Out-String | Tee-Object (Join-Path $out 'summary.txt')
Select-String -LiteralPath $log -Pattern 'RUTS arm|MUD_FAMILY|DLSS status' | Select-Object -First 8 | ForEach-Object {Write-Host $_.Line}
Get-ChildItem $out -Filter *.png -Recurse | ForEach-Object { Write-Host $_.FullName }
