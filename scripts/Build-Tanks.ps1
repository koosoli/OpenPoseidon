param([string]$Preset='win-x64-clang-rwdi', [string]$Python='python', [string]$GameDir)
# Stage the @OP_Tanks default content pack: better tank models in the retail tanks' places, every level of the retail
# model but the visual ones kept (generate_tank.py, from the retail data3d\<tank>.p3d read with PoseidonFormats and,
# when present, source/<tank>), packed as Mods/@OP_Tanks/AddOns/op_tanks.pbo (prefix "op_tanks"). Deploy.ps1 installs it.
$ErrorActionPreference='Stop'
if ($Preset -notmatch '^win-x64-clang-(rwdi|rel|dbg)$') {throw 'Unsupported content staging preset'}
. (Join-Path $PSScriptRoot 'CwaCommon.ps1')
$root=Split-Path $PSScriptRoot -Parent
$suffix=($Preset -split '-')[-1]
if (!$GameDir) {$GameDir=Get-CwaRetailDir}
if (!$GameDir -or !(Test-Path -LiteralPath (Join-Path $GameDir 'DTA/Data3D.pbo'))) {throw 'The retail game (DTA\Data3D.pbo) is needed: pass -GameDir'}
$source=Join-Path $root 'content/default-packs/tanks'
$retail=Join-Path $root 'build/tanks/retail'
$generated=Join-Path $root 'build/tanks/generated'
$stage=Join-Path $root 'build/tanks/pack-source'
$pack=Join-Path $root "dist/x64-win-$suffix/assets/Mods/@OP_Tanks"
$tools=Join-Path $root "dist/x64-win-$suffix/PoseidonTools.exe"
$dll=Join-Path $root "build/$Preset/engine/PoseidonFormats/PoseidonFormats.dll"
if (!(Test-Path -LiteralPath $tools)) {throw 'Build PoseidonTools before packaging the tanks'}
$pfSource=Join-Path $root 'engine/PoseidonFormats/PoseidonFormats.cpp'
if (!(Test-Path -LiteralPath $dll) -or (Get-Item -LiteralPath $dll).LastWriteTimeUtc -lt (Get-Item -LiteralPath $pfSource).LastWriteTimeUtc) {
    # (a build of PoseidonGame alone does not make it; the tanks need its pf_model_get_mass)
    & cmake --build (Join-Path $root "build/$Preset") --target PoseidonFormatsDLL
    if ($LASTEXITCODE -ne 0 -or !(Test-Path -LiteralPath $dll)) {throw 'Could not build PoseidonFormatsDLL for the tanks'}
}
foreach ($dir in @($retail, $generated, $stage)) {if (Test-Path -LiteralPath $dir) {Remove-Item -LiteralPath $dir -Recurse -Force}}
New-Item -ItemType Directory -Force $retail, $generated, $stage, (Join-Path $pack 'AddOns') | Out-Null
foreach ($model in @('t72.p3d', 'm60.p3d')) {
    & $tools pbo extract -f $model (Join-Path $GameDir 'DTA/Data3D.pbo') $retail | Out-Null
    if (!(Test-Path -LiteralPath (Join-Path $retail $model))) {throw "Retail model not found: data3d\$model"}
}
$sourceArgs=@()
if (Test-Path -LiteralPath (Join-Path $source 'source')) {$sourceArgs=@('--source', (Join-Path $source 'source'))}
& $Python "$PSScriptRoot/default-content/generate_tank.py" --retail $retail --dll $dll --out $generated @sourceArgs
if ($LASTEXITCODE -ne 0) {throw 'Tank generation failed'}
$expected=@('config.cpp')
Copy-Item -LiteralPath "$generated/config.cpp" -Destination "$stage/config.cpp"
foreach ($model in Get-ChildItem -LiteralPath $generated -Filter '*.p3d') {
    Copy-Item -LiteralPath $model.FullName -Destination "$stage/$($model.Name)"
    $expected+=$model.Name
}
$texturesJson="$generated/tanks.textures.json"
if (Test-Path -LiteralPath $texturesJson) {
    $textures=Get-Content -LiteralPath $texturesJson -Raw | ConvertFrom-Json
    foreach ($format in @('DXT1','DXT5')) {
        foreach ($name in $textures.$format) {
            & $tools image convert "$generated/$name.png" "$stage/$name.paa" --format $format
            if ($LASTEXITCODE -ne 0) {throw "PAA encoding failed: $name"}
            $expected+="$name.paa"
        }
    }
}
foreach ($file in Get-ChildItem -LiteralPath $stage -Force) {
    if ($file.PSIsContainer -or $file.Name -notin $expected) {throw "Unexpected tanks staging file: $($file.FullName)"}
}
& $tools pbo pack $stage "$pack/AddOns/op_tanks.pbo" --prefix op_tanks
if ($LASTEXITCODE -ne 0) {throw 'Tanks packaging failed'}
Copy-Item -LiteralPath "$source/mod.json" -Destination "$pack/mod.json" -Force
Write-Host "Staged the tanks: $pack"
