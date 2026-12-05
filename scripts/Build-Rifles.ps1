param([string]$Preset='win-x64-clang-rwdi', [string]$Python='python')
# Stage the @OP_Rifles default content pack: better rifle models in the retail rifles' places, aimed through their own
# iron sights (Sketchfab, CC-BY: generate_rifle.py from source/<rifle>), packed as Mods/@OP_Rifles/AddOns/op_rifles.pbo
# (prefix "op_rifles"). Called by Build-DefaultContent.ps1; Deploy.ps1 installs the result.
$ErrorActionPreference='Stop'
if ($Preset -notmatch '^win-x64-clang-(rwdi|rel|dbg)$') {throw 'Unsupported content staging preset'}
$root=Split-Path $PSScriptRoot -Parent
$suffix=($Preset -split '-')[-1]
$source=Join-Path $root 'content/default-packs/rifles'
$generated=Join-Path $root 'build/rifles/generated'
$stage=Join-Path $root 'build/rifles/pack-source'
$pack=Join-Path $root "dist/x64-win-$suffix/assets/Mods/@OP_Rifles"
$tools=Join-Path $root "dist/x64-win-$suffix/PoseidonTools.exe"
if (!(Test-Path -LiteralPath $tools)) {throw 'Build PoseidonTools before packaging the rifles'}
foreach ($dir in @($generated, $stage)) {if (Test-Path -LiteralPath $dir) {Remove-Item -LiteralPath $dir -Recurse -Force}}
New-Item -ItemType Directory -Force $generated, $stage, (Join-Path $pack 'AddOns') | Out-Null
& $Python "$PSScriptRoot/default-content/generate_rifle.py" --source "$source/source" --out $generated
if ($LASTEXITCODE -ne 0) {throw 'Rifle generation failed'}
$expected=@('config.cpp')
Copy-Item -LiteralPath "$generated/config.cpp" -Destination "$stage/config.cpp"
foreach ($model in Get-ChildItem -LiteralPath $generated -Filter '*.p3d') {
    Copy-Item -LiteralPath $model.FullName -Destination "$stage/$($model.Name)"
    $expected+=$model.Name
}
$textures=Get-Content -LiteralPath "$generated/rifles.textures.json" -Raw | ConvertFrom-Json
foreach ($format in @('DXT1','DXT5')) {
    foreach ($name in $textures.$format) {
        & $tools image convert "$generated/$name.png" "$stage/$name.paa" --format $format
        if ($LASTEXITCODE -ne 0) {throw "PAA encoding failed: $name"}
        $expected+="$name.paa"
    }
}
foreach ($file in Get-ChildItem -LiteralPath $stage -Force) {
    if ($file.PSIsContainer -or $file.Name -notin $expected) {throw "Unexpected rifles staging file: $($file.FullName)"}
}
& $tools pbo pack $stage "$pack/AddOns/op_rifles.pbo" --prefix op_rifles
if ($LASTEXITCODE -ne 0) {throw 'Rifles packaging failed'}
Copy-Item -LiteralPath "$source/mod.json" -Destination "$pack/mod.json" -Force
Write-Host "Staged the rifles: $pack"
