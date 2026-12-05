param([string]$Preset='win-x64-clang-rwdi', [string]$Python='python',
      # PTREE-001: 'poseidontools' grows the trees with dist\PoseidonTools.exe `tree generate` instead of generate_trees.py
      [ValidateSet('python','poseidontools')][string]$Generator=$(if ($env:OP_TREE_GENERATOR) {$env:OP_TREE_GENERATOR} else {'poseidontools'}))
# Stage the @OP_ForestUpgrade default content pack (Wald-Upgrade W6): our own trees for the stock str* models,
# listed in the pack's own op_forest_upgrade\models.json, on by default since 2026-11-05 (OP_TREES=0 keeps the stock trees). Python
# (scripts/default-content/build_forest_upgrade.py; numpy, Pillow, python-lzo optional), no PoseidonTools.
# Called by Build-DefaultContent.ps1; Deploy.ps1 installs the result.
$ErrorActionPreference='Stop'
if ($Preset -notmatch '^win-x64-clang-(rwdi|rel|dbg)$') {throw 'Unsupported content staging preset'}
$root=Split-Path $PSScriptRoot -Parent
$suffix=($Preset -split '-')[-1]
$pack=Join-Path $root "dist/x64-win-$suffix/assets/Mods/@OP_ForestUpgrade"
$work=Join-Path $root 'build/forest-upgrade'
$extra=@()
if ($Generator -eq 'poseidontools') {$extra=@('--generator','poseidontools','--tools',(Join-Path $root "dist/x64-win-$suffix/PoseidonTools.exe"))}
& $Python "$PSScriptRoot/default-content/build_forest_upgrade.py" --out $pack --work $work @extra
if ($LASTEXITCODE -ne 0) {throw 'Forest upgrade packaging failed'}
Write-Host "Staged the forest upgrade: $pack"
