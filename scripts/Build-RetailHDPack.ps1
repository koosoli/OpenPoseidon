<#
.SYNOPSIS  Build the separate @OP_RetailHD pack (upscaled retail building textures) from the installed retail game.
.DESCRIPTION
    The output is derived from Bohemia Interactive data and is APL-SA, not GPL (docs/licensing/RETAIL-DERIVED-ASSETS.md).
    It goes to dist/<cfg>/retail-hd/@OP_RetailHD, outside dist/assets, so Package-Share.ps1 never picks it up, and
    it is not in the default pack list. Nothing is uploaded. -Zip also writes OP_RetailHD-<version>.zip next to it.
    The pack holds ONLY the Bohemia-derived textures (co, nohq, arh) and its own op_retail_hd\materials-extra.json,
    which the engine merges over @OP_VisualUpgrade's materials.json (PACK-MATERIAL-EXTRAS). Mount it beside
    @OP_VisualUpgrade; no GPL/CC0 content of ours is copied into it.
#>
param(
    [string]$Preset = 'win-x64-clang-rwdi',
    [string]$Python = 'python',
    [string]$RetailDir = 'D:\SteamLibrary\steamapps\common\ARMA Cold War Assault',
    [switch]$Zip
)

$ErrorActionPreference = 'Stop'
if ($Preset -notmatch '^win-x64-clang-(rwdi|rel|dbg)$') { throw 'Unsupported content staging preset' }
$root = Split-Path $PSScriptRoot -Parent
$dist = Join-Path $root "dist/x64-win-$($Matches[1])"
$tools = Join-Path $dist 'PoseidonTools.exe'
$retailArchive = Join-Path $RetailDir 'Dta/Data.pbo'
foreach ($file in $tools, $retailArchive) {
    if (!(Test-Path -LiteralPath $file -PathType Leaf)) { throw "Missing input: $file" }
}

$visual = Join-Path $root 'content/default-packs/visual'
# ROOF-RELIEF (2026-11-24): the retail roofs with their original albedo plus relief derived from their own tile
# outlines (bake_retail_roof_relief.py); the earlier upscale set (retail-building-upscales.json) is no longer built:
# its pier and boards would override @OP_FabBuildings, and the owner wants the roofs' original look.
$spec = Join-Path $visual 'retail-roof-relief.json'
$prefix = 'op_retail_hd'
$catalog = [ordered]@{ api = 1; materials = @() }
$sets = (Get-Content -LiteralPath $spec -Raw | ConvertFrom-Json).sets
$workRoot = Join-Path $root 'build/local-retail-buildings'
New-Item -ItemType Directory -Force $workRoot | Out-Null
$workRoot = (Resolve-Path -LiteralPath $workRoot).Path
$work = Join-Path $workRoot ([guid]::NewGuid().ToString('N'))
$inputs = Join-Path $work 'inputs'
$output = Join-Path $work 'generated'
$stage = Join-Path $work 'pack'
New-Item -ItemType Directory -Force $inputs, $output, $stage | Out-Null

try {
    foreach ($set in $sets) {
        $file = [IO.Path]::GetFileName($set.source)
        $archive = Join-Path $RetailDir ($set.sourceArchive -replace '\\', '/')
        & $tools pbo extract $archive $inputs --filter $file
        $found = Get-ChildItem -LiteralPath $inputs -Recurse -File -Filter $file | Select-Object -First 1
        if ($LASTEXITCODE -ne 0 -or !$found) { throw "Retail entry missing: $file in $archive" }
        $stem = [IO.Path]::GetFileNameWithoutExtension($file)
        & $tools image convert $found.FullName "$inputs/$stem.png"
        if ($LASTEXITCODE -ne 0) { throw "Retail texture decode failed: $file" }
    }
    & $Python "$PSScriptRoot/default-content/bake_retail_roof_relief.py" --spec $spec --inputs $inputs --out $output
    if ($LASTEXITCODE -ne 0) { throw 'Retail building texture bake failed' }

    foreach ($set in $sets) {
        # arh: AO / roughness / height for the OFP-MATERIALS specular lane, bound by name beside the normal
        foreach ($map in @(@('co','DXT1'), @('nohq','DXT5'), @('arh','DXT5'))) {
            $name = "$($set.name)_$($map[0])"
            & $tools image convert "$output/$name.png" "$stage/$name.paa" --format $map[1]
            if ($LASTEXITCODE -ne 0) { throw "PAA encoding failed: $name" }
        }
        $catalog.materials += [ordered]@{
            source = $set.source
            sourceArchive = $set.sourceArchive
            albedo = "$prefix\$($set.name)_co.paa"
            normal = "$prefix\$($set.name)_nohq.paa"
            upgradeSwitch = 'WGR_ROOF_RELIEF'
            pom = $true
        }
    }
    [IO.File]::WriteAllText("$stage/materials-extra.json", ($catalog | ConvertTo-Json -Depth 7))

    # OFP-GROUND-PBR (2026-11-28): every retail ground layer of the OFP islands gets an ARH and a _nohq derived from
    # its own image (bake_retail_ground_pbr.py), as ground\<retail path>_arh.paa / _nohq.paa; the engine binds them by
    # the layer's retail path (TerrainWgpu.cpp, WGR_OFP_GROUND_PBR). Cached by the baker's and the spec's hash, so a
    # deploy only re-derives (~1-2 min) when either changed.
    $groundSpec = Join-Path $visual 'retail-ground-pbr.json'
    $groundBaker = "$PSScriptRoot/default-content/bake_retail_ground_pbr.py"
    $hash = (Get-FileHash -Algorithm SHA256 -InputStream ([IO.MemoryStream]::new(
        [Text.Encoding]::UTF8.GetBytes((Get-Content -LiteralPath $groundBaker -Raw) + (Get-Content -LiteralPath $groundSpec -Raw) + $RetailDir)))).Hash.Substring(0, 16)
    $groundCacheRoot = Join-Path $root 'build/local-retail-ground'
    $groundCache = Join-Path $groundCacheRoot $hash
    if (!(Test-Path -LiteralPath (Join-Path $groundCache 'ground/index.json'))) {
        if (Test-Path -LiteralPath $groundCacheRoot) { Remove-Item -LiteralPath $groundCacheRoot -Recurse -Force }
        New-Item -ItemType Directory -Force $groundCache | Out-Null
        & $Python $groundBaker --tools $tools --retail $RetailDir --spec $groundSpec --out $groundCache --work $workRoot --jobs 6
        if ($LASTEXITCODE -ne 0) { Remove-Item -LiteralPath $groundCache -Recurse -Force; throw 'Retail ground PBR bake failed' }
    }
    Copy-Item -LiteralPath (Join-Path $groundCache 'ground') -Destination (Join-Path $stage 'ground') -Recurse -Force
    & $tools pbo pack $stage "$work/$prefix.pbo" --prefix $prefix
    if ($LASTEXITCODE -ne 0) { throw 'Retail HD pack failed' }

    # Outside dist/assets on purpose: the share script copies dist/assets, and this pack is APL-SA.
    $outRoot = Join-Path $dist 'retail-hd'
    $localPack = Join-Path $outRoot '@OP_RetailHD'
    if (Test-Path -LiteralPath $localPack) { Remove-Item -LiteralPath $localPack -Recurse -Force }
    New-Item -ItemType Directory -Force (Join-Path $localPack 'AddOns') | Out-Null
    Move-Item -LiteralPath "$work/$prefix.pbo" -Destination "$localPack/AddOns/$prefix.pbo" -Force
    $src = Join-Path $root 'content/retail-hd'
    foreach ($f in 'mod.json', 'LICENSE-APL-SA.txt', 'CREDITS.md') { Copy-Item -LiteralPath "$src/$f" -Destination "$localPack/$f" -Force }
    $version = (Get-Content -LiteralPath "$src/mod.json" -Raw | ConvertFrom-Json).version
    if ($Zip) {
        $zipPath = Join-Path $outRoot "OP_RetailHD-$version.zip"
        if (Test-Path -LiteralPath $zipPath) { Remove-Item -LiteralPath $zipPath -Force }
        Compress-Archive -LiteralPath $localPack -DestinationPath $zipPath
        Write-Host "Release zip (local only, not uploaded): $zipPath"
    }
    Write-Host ('Use OpenPoseidon.exe --mod "{0}" with the retail game data, beside @OP_VisualUpgrade (not instead of it).' -f $localPack)
}
finally {
    $resolved = (Resolve-Path -LiteralPath $work).Path
    if ((Split-Path -Parent $resolved) -eq $workRoot) {
        Remove-Item -LiteralPath $resolved -Recurse -Force
    }
}
