param([string]$Preset='win-x64-clang-rwdi', [string]$Python='python', [switch]$Rebuild,
      [string]$Tools='',
      [string]$Converted=$(if ($env:OP_FAB_CONVERTED) {Join-Path $env:OP_FAB_CONVERTED 'trees'} else {'D:\OpenPoseidonAssets\fab\converted\trees'}),
      [string]$Out='')
# Stage the @OP_FabTrees pack (FAB-TREES): the Quixel Megaplants trees' FORM -- their wind joints as trunk and limbs,
# their twigs' placements as sprays -- meshed by PoseidonTools' tree generator with OUR leaf and bark (owner,
# 2026-11-06: "Megaplants-Form, eigene Texturen"). The form is Fab Standard License content, so the development guidelines rule 1g:
# the repository holds only the COMPILED archive (content/fab-packs/fab-trees/AddOns/op_fab_trees.pbo: ODOL models
# stamped op_licence=fab-standard, DXT PAAs, prefix op_fab_trees, all of which PoseidonTools refuses to unpack or
# export) and LICENSE-FAB.md; a normal build copies it into dist. Opt-in at run time with OP_FAB_TREES=1.
#
# -Rebuild (owner's machine only) recompiles that archive from convert_fab_trees.py's output in $Converted
# (trees.json, one skeleton JSON per variant, one twig card PNG per species -- none of it ever in git):
#     python scripts/default-content/convert_fab_trees.py --assets D:\OpenPoseidonAssets\fab --out <converted>
#     .\scripts\Build-FabTrees.ps1 -Rebuild -Tools <PoseidonTools.exe> [-Converted <converted>] [-Out <pack dir>]
# -Out defaults to content/fab-packs/fab-trees (the committed pack); the test watcher passes its own packs folder.
$ErrorActionPreference='Stop'
if ($Preset -notmatch '^win-x64-clang-(rwdi|rel|dbg)$') {throw 'Unsupported content staging preset'}
$root=Split-Path $PSScriptRoot -Parent
$suffix=($Preset -split '-')[-1]
$source=Join-Path $root 'content/fab-packs/fab-trees'
if (!$Out) {$Out=$source}
$pack=Join-Path $root "dist/x64-win-$suffix/assets/Mods/@OP_FabTrees"
if (!$Tools) {$Tools=Join-Path $root "dist/x64-win-$suffix/PoseidonTools.exe"}
$prefix='op_fab_trees'

function Invoke-Tools([string[]]$ToolArgs) {
    # Windows PowerShell turns a native program's stderr line into a terminating error under 'Stop'
    $saved = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    $output = & $Tools @ToolArgs 2>&1 | ForEach-Object { "$_" }
    $code = $LASTEXITCODE
    $ErrorActionPreference = $saved
    if ($code -ne 0) {throw "PoseidonTools $($ToolArgs[0..1] -join ' ') failed ($code): $($output | Select-Object -Last 8 | Out-String)"}
    return $output
}

if ($Rebuild) {
    $list=Join-Path $Converted 'trees.json'
    if (!(Test-Path -LiteralPath $list)) {throw "No converted Fab trees at $Converted (run convert_fab_trees.py)"}
    if (!(Test-Path -LiteralPath $Tools)) {throw "PoseidonTools not found at $Tools (build it, or pass -Tools)"}
    $trees=Get-Content -LiteralPath $list -Raw | ConvertFrom-Json
    $stage=Join-Path ([IO.Path]::GetTempPath()) ("op_fab_trees_" + [Guid]::NewGuid().ToString('N').Substring(0, 8))
    New-Item -ItemType Directory -Force $stage | Out-Null
    try {
        $bark=Join-Path $root 'content/default-packs/visual/tree-bark'
        $manifest=Join-Path $stage 'models.json'
        $report=@()
        foreach ($t in $trees.trees) {
            $toolArgs=@('tree', 'generate', '--preset', $t.preset, '--name', $t.name, '--height', [string]$t.height,
                        '--prefix', $prefix, '-o', $stage,
                        '--leaf-texture', (Join-Path $Converted $t.card),
                        '--bark-texture', (Join-Path $bark "$($t.bark).png"), '--bark-normal', (Join-Path $bark "$($t.bark)-normal.png"),
                        '--manifest', $manifest, '--source', $t.source, '--optin', 'OP_FAB_TREES',
                        '--licence', 'fab-standard', '--report', (Join-Path $stage "$($t.name).report.json"))
            if ($t.corners) {$toolArgs += @('--corners', [string]$t.corners)}
            # the card is cropped to the twig's leaves: its stem sits below (or beside) the sheet
            if ($t.anchor) {$toolArgs += @('--leaf-anchor', [string]$t.anchor[0], [string]$t.anchor[1])}
            # widened toward the stock tree's crown (a Megaplants tree is forest-grown, a third as wide)
            if ($t.spread -and $t.spread -ne 1) {$toolArgs += @('--spread', [string]$t.spread)}
            foreach ($s in $t.skeletons) {$toolArgs += @('--skeleton', (Join-Path $Converted $s))}
            Invoke-Tools $toolArgs | ForEach-Object { Write-Host "  $_" }
            $report += Get-Content -LiteralPath (Join-Path $stage "$($t.name).report.json") -Raw
            Remove-Item -LiteralPath (Join-Path $stage "$($t.name).report.json")
        }
        # compiled only (rule 1g, EULA 4(c)): every MLOD the generator wrote becomes ODOL in place
        foreach ($p3d in Get-ChildItem -LiteralPath $stage -Filter '*.p3d') {
            $odol=Join-Path $stage ($p3d.BaseName + '.odol.p3d')
            Invoke-Tools @('model', 'convert', $p3d.FullName, $odol) | Out-Null
            Move-Item -LiteralPath $odol -Destination $p3d.FullName -Force
        }
        New-Item -ItemType Directory -Force (Join-Path $Out 'AddOns') | Out-Null
        Invoke-Tools @('pbo', 'pack', $stage, (Join-Path $Out "AddOns/$prefix.pbo"), '--prefix', $prefix) | Out-Null
        # what the pack costs, per species and LOD, beside it (numbers only: no Fab content)
        "[`n" + ($report -join ",`n") + "`n]" | Set-Content -LiteralPath (Join-Path $Out 'trees-report.json')
        if ($Out -ne $source) {
            foreach ($f in @('mod.json', 'LICENSE-FAB.md')) {Copy-Item -LiteralPath (Join-Path $source $f) -Destination (Join-Path $Out $f) -Force}
        }
        Write-Host ("Compiled {0} Fab trees into {1} ({2:N1} MB)" -f @($trees.trees).Count, (Join-Path $Out "AddOns/$prefix.pbo"),
                    ((Get-Item -LiteralPath (Join-Path $Out "AddOns/$prefix.pbo")).Length / 1MB))
    } finally {
        Remove-Item -LiteralPath $stage -Recurse -Force -ErrorAction SilentlyContinue
    }
    if ($Out -ne $source) {return}
}
$archive=Join-Path $source "AddOns/$prefix.pbo"
if (!(Test-Path -LiteralPath $archive)) {Write-Warning "No compiled Fab trees pack at $archive -- skipped"; return}
New-Item -ItemType Directory -Force (Join-Path $pack 'AddOns') | Out-Null
Copy-Item -LiteralPath $archive -Destination (Join-Path $pack "AddOns/$prefix.pbo") -Force
foreach ($f in @('mod.json', 'LICENSE-FAB.md')) {Copy-Item -LiteralPath (Join-Path $source $f) -Destination (Join-Path $pack $f) -Force}
Write-Host "Staged the Fab trees: $pack"
