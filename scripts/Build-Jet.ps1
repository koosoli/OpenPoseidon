param([string]$Preset='win-x64-clang-rwdi', [string]$Python='python', [string]$GameDir, [string]$BuildDir, [string]$Dist)
# Stage the @OP_Jet default content pack: the F-16C (OP_F16) on the retail Su-25's levels (generate_jet.py, from the
# retail AddOns\su25.pbo su25.p3d read with PoseidonFormats and content/default-packs/jet/source/f16), packed as
# assets/Mods/@OP_Jet/AddOns/op_jet.pbo (prefix "op_jet"). The source is export_f16_plane.py's from make_f16.py (our
# re-implementation of SmartImposter's procedural F-16C, MIT): regenerate it with Blender only when the model changes.
# -BuildDir / -Dist: a build outside build/<preset> and its dist (default build/<preset>, dist/x64-win-<suffix>).
$ErrorActionPreference='Stop'
if ($Preset -notmatch '^win-x64-clang-(rwdi|rel|dbg)$') {throw 'Unsupported content staging preset'}
. (Join-Path $PSScriptRoot 'CwaCommon.ps1')
$root=Split-Path $PSScriptRoot -Parent
$suffix=($Preset -split '-')[-1]
if (!$GameDir) {$GameDir=Get-CwaRetailDir}
$su25=Join-Path $GameDir 'AddOns/su25.pbo'
if (!$GameDir -or !(Test-Path -LiteralPath $su25)) {throw 'The retail game (AddOns\su25.pbo) is needed: pass -GameDir'}
if (!$BuildDir) {$BuildDir=Join-Path $root "build/$Preset"}
if (!$Dist) {$Dist=Join-Path $root "dist/x64-win-$suffix"}
$source=Join-Path $root 'content/default-packs/jet'
$work=Join-Path $root 'build/jet'
$retail=Join-Path $work 'retail'
$generated=Join-Path $work 'generated'
$stage=Join-Path $work 'pack-source'
$pack=Join-Path $Dist 'assets/Mods/@OP_Jet'
$tools=Join-Path $Dist 'PoseidonTools.exe'
$dll=Join-Path $BuildDir 'engine/PoseidonFormats/PoseidonFormats.dll'
if (!(Test-Path -LiteralPath $tools)) {throw 'Build PoseidonTools before packaging the jet'}
if (!(Test-Path -LiteralPath $dll)) {
    & cmake --build $BuildDir --target PoseidonFormatsDLL
    if ($LASTEXITCODE -ne 0 -or !(Test-Path -LiteralPath $dll)) {throw 'Could not build PoseidonFormatsDLL for the jet'}
}
foreach ($dir in @($retail, $generated, $stage)) {if (Test-Path -LiteralPath $dir) {Remove-Item -LiteralPath $dir -Recurse -Force}}
New-Item -ItemType Directory -Force $retail, $generated, $stage, (Join-Path $pack 'AddOns') | Out-Null
& $tools pbo extract -f 'su25.p3d' $su25 $retail | Out-Null
if (!(Test-Path -LiteralPath (Join-Path $retail 'su25.p3d'))) {throw 'Retail model not found: su25\su25.p3d'}
& $Python "$PSScriptRoot/default-content/f16/generate_jet.py" --retail $retail --dll $dll --out $generated --source (Join-Path $source 'source')
if ($LASTEXITCODE -ne 0) {throw 'Jet generation failed'}
$expected=@('config.cpp', 'f16.p3d')
Copy-Item -LiteralPath "$generated/config.cpp" -Destination "$stage/config.cpp"
Copy-Item -LiteralPath "$generated/f16.p3d" -Destination "$stage/f16.p3d"
$textures=Get-Content -LiteralPath "$generated/jet.textures.json" -Raw | ConvertFrom-Json
foreach ($format in @('DXT1','DXT5')) {
    foreach ($name in $textures.$format) {
        & $tools image convert "$generated/$name.png" "$stage/$name.paa" --format $format
        if ($LASTEXITCODE -ne 0) {throw "PAA encoding failed: $name"}
        $expected+="$name.paa"
    }
}
foreach ($file in Get-ChildItem -LiteralPath $stage -Force) {
    if ($file.PSIsContainer -or $file.Name -notin $expected) {throw "Unexpected jet staging file: $($file.FullName)"}
}
& $tools pbo pack $stage "$pack/AddOns/op_jet.pbo" --prefix op_jet
if ($LASTEXITCODE -ne 0) {throw 'Jet packaging failed'}
Copy-Item -LiteralPath "$source/mod.json" -Destination "$pack/mod.json" -Force
Write-Host "Staged the jet: $pack"
