param([string]$Preset='win-x64-clang-rwdi', [string]$Python='python')
# Stage the @OP_Battleship default content pack: a battleship of our own (generate_battleship.py builds it from code:
# hull lines, turrets, superstructure, procedural paint) as the ship OP_Battleship, with the New Jersey and the Kirov
# (Sketchfab, CC-BY: generate_sketchfab_ship.py from source/<ship>), packed as
# Mods/@OP_Battleship/AddOns/op_battleship.pbo (prefix "op_battleship"). Conquest's warships use it.
# Called by Build-DefaultContent.ps1; Deploy.ps1 installs the result.
$ErrorActionPreference='Stop'
if ($Preset -notmatch '^win-x64-clang-(rwdi|rel|dbg)$') {throw 'Unsupported content staging preset'}
$root=Split-Path $PSScriptRoot -Parent
$suffix=($Preset -split '-')[-1]
$source=Join-Path $root 'content/default-packs/battleship'
$generated=Join-Path $root 'build/battleship/generated'
$stage=Join-Path $root 'build/battleship/pack-source'
$pack=Join-Path $root "dist/x64-win-$suffix/assets/Mods/@OP_Battleship"
$tools=Join-Path $root "dist/x64-win-$suffix/PoseidonTools.exe"
if (!(Test-Path -LiteralPath $tools)) {throw 'Build PoseidonTools before packaging the battleship'}
# The warships' far LODs come from the MeshletLod simplifier (MESHLET stage 1, owner 2026-10-31 after the captures in
# design notes): fewer triangles at the same look.
$meshletLod=Join-Path $root "dist/x64-win-$suffix/OpenPoseidonMeshletLod.exe"
if (!(Test-Path -LiteralPath $meshletLod)) {throw 'Build OpenPoseidonMeshletLod before packaging the battleship'}
foreach ($dir in @($generated, $stage)) {if (Test-Path -LiteralPath $dir) {Remove-Item -LiteralPath $dir -Recurse -Force}}
New-Item -ItemType Directory -Force $generated, $stage, (Join-Path $pack 'AddOns') | Out-Null
# the Sketchfab warships (CC-BY, source/<ship>: export_sketchfab_ship.py) first: their classes go into the config
& $Python "$PSScriptRoot/default-content/generate_sketchfab_ship.py" --source "$source/source" --out $generated --auto-lod $meshletLod
if ($LASTEXITCODE -ne 0) {throw 'Warship generation failed'}
& $Python "$PSScriptRoot/default-content/generate_battleship.py" --out $generated --extra $generated
if ($LASTEXITCODE -ne 0) {throw 'Battleship generation failed'}
$expected=@('config.cpp')
Copy-Item -LiteralPath "$generated/config.cpp" -Destination "$stage/config.cpp"
foreach ($model in Get-ChildItem -LiteralPath $generated -Filter '*.p3d') {
    Copy-Item -LiteralPath $model.FullName -Destination "$stage/$($model.Name)"
    $expected+=$model.Name
}
foreach ($list in Get-ChildItem -LiteralPath $generated -Filter '*textures.json') {
    $textures=Get-Content -LiteralPath $list.FullName -Raw | ConvertFrom-Json
    foreach ($format in @('DXT1','DXT5')) {
        foreach ($name in $textures.$format) {
            & $tools image convert "$generated/$name.png" "$stage/$name.paa" --format $format
            if ($LASTEXITCODE -ne 0) {throw "PAA encoding failed: $name"}
            $expected+="$name.paa"
        }
    }
}
foreach ($file in Get-ChildItem -LiteralPath $stage -Force) {
    if ($file.PSIsContainer -or $file.Name -notin $expected) {throw "Unexpected battleship staging file: $($file.FullName)"}
}
& $tools pbo pack $stage "$pack/AddOns/op_battleship.pbo" --prefix op_battleship
if ($LASTEXITCODE -ne 0) {throw 'Battleship packaging failed'}
Copy-Item -LiteralPath "$source/mod.json" -Destination "$pack/mod.json" -Force
Write-Host "Staged the battleship: $pack"
