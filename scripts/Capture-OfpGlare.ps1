# OFP-GLARE A/B: several Everon poses in ONE launch, with the OFP-GLARE switches (WGR_VEG_SPEC, WGR_DEFAULT_SPEC) off or on.
#   LOCK_KIND=shared LOCK_OWNER=ofp-glare bash scripts/with-game-lock.sh powershell -File scripts/Capture-OfpGlare.ps1 -Spec 1 -Tag ab
# -Multi 'X Z Y AZ EL HOUR;...' (shot k at pose k); -Bench takes N metric-only shots at the first pose for GPU ms; -Dlss runs DLSS Quality.
param([string]$Multi='', [string]$Tag='ab', [int]$Spec=0, [switch]$Dlss, [switch]$OfpTrees, [switch]$Still, [switch]$NoDlss, [string]$Agl='0', [int]$Burst=1, [string]$Mission='',
      [string]$Exe='D:\OPBuild\ofp-glare-dist\OpenPoseidon.exe', [string]$Out='D:\OPBuild\ofp-glare\out',
      [string]$GameDir='D:\SteamLibrary\steamapps\common\ARMA Cold War Assault', [int]$TimeoutS=420)
$ErrorActionPreference='Stop'
if (!$env:LOCK_OWNER) {throw 'Use scripts/with-game-lock.sh'}
if (!$Mission) { $Mission=Join-Path $PSScriptRoot 'ofp-glare\ofp_glare.eden' }
$tag="$Tag-spec$Spec"
$dir=Join-Path $Out $tag; if (Test-Path $dir) {Remove-Item -Recurse -Force $dir}; New-Item -ItemType Directory -Force $dir | Out-Null
$dl=($Dlss -and !$NoDlss); $user=Join-Path $Out $(if ($dl) {'user-dlss'} else {'user-nodlss'}); New-Item -ItemType Directory -Force $user | Out-Null
$env:POSEIDON_USER_DIR=$user
$env:OP_GROVE_CACHE='D:\OPBuild\ofp-glare\gcache'; $env:OP_GROVE_GENERATE='0'
$env:POSEIDON_FREEFLY_AGL=$Agl; $env:POSEIDON_NO_LLM='1'
$env:WGR_VEG_SPEC=[string]$Spec; $env:WGR_DEFAULT_SPEC=[string]$Spec; $env:WGR_GROVE_LEAF_SPEC='1'
if ($Still) { $env:POSEIDON_VEG_SWAY='0'; $env:POSEIDON_WIND_OVERRIDE='0 0 0' }  # frozen air: pixel diffs are the glint only
if ($OfpTrees) { $env:OP_GROVE_TREES='0'; $env:OP_GROVE_SINGLES='0'; $env:OP_FOREST_TREES='0'; $env:OP_TREES='0'; $env:OP_FAB_FOREST='0' }  # OFP's own / SWV vegetation instead of Grove
$cfg=Join-Path $user 'graphics.cfg'
if (!(Test-Path $cfg)) { [IO.File]::WriteAllText($cfg,"qualityPreset=3;`nterrainDetail=4;`nmsaaSamples=1;`n$(if ($dl) {"dlssMode=1;`nupscalerQuality=67;"} else {"dlssMode=-1;"})`nvsync=0;`nfpsCap=0;`n") }
$list=@($Multi -split ';' | Where-Object {$_.Trim()})
$p=@($list[0].Trim() -split '\s+')
if ($list.Count -gt 1) { $env:POSEIDON_FREEFLY_POSES=(($list[1..($list.Count-1)]) -join ';') }
$n=[Math]::Max($list.Count,$Burst)
$shots=@(); for ($i=0;$i -lt $n;$i++) { $t=$(if ($list.Count -gt 1) {60+20*$i} else {60+0.5*$i}); $shots+=("{0}s:{1}" -f $t,(Join-Path $dir ("shot$i.png"))) }
$q='"'
$argv=@('-C',($q+$GameDir+$q),'--render=wgpu','--window','--width=1280','--height=720','--dev','-nosplash',
  '--test-mission',($q+$Mission+$q),'--test-world-hour',[string]$p[5],'--test-world-freefly',$p[0],$p[1],$p[2],$p[3],$p[4],
  '--auto-screenshot',($q+($shots -join ',')+$q),'--capture-metrics',($q+(Join-Path $dir 'metrics.json')+$q),
  '--log-file',($q+(Join-Path $dir 'game.log')+$q))
@{exe=$Exe;exeTime=(Get-Item $Exe).LastWriteTime.ToString('o');dllTime=(Get-Item (Join-Path (Split-Path $Exe) 'wgpu_renderer.dll')).LastWriteTime.ToString('o');argv=$argv} |
  ConvertTo-Json | Set-Content (Join-Path $dir 'provenance.json')
$pr=Start-Process -FilePath $Exe -WorkingDirectory $GameDir -WindowStyle Hidden -PassThru -ArgumentList $argv
$null=$pr.Handle
try { if (!$pr.WaitForExit($TimeoutS*1000)) {Write-Warning "$tag timed out"} } finally { if (!$pr.HasExited) {$pr.Kill()} }
Get-ChildItem $dir -Filter '*.png' | ForEach-Object { $_.FullName }
