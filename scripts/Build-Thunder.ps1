param([string]$Preset='win-x64-clang-rwdi')
# Stage the @OP_Thunder default content pack: the thunder recordings (content/default-packs/thunder) and CfgOPThunder,
# packed as assets/Mods/@OP_Thunder/AddOns/op_thunder.pbo (prefix "op_thunder"). The oggs are committed (cut by
# scripts/default-content/make_thunder_bank.py from CC0 Freesound recordings, see source/CREDITS.md). Called by
# Build-DefaultContent.ps1.
$ErrorActionPreference='Stop'
if ($Preset -notmatch '^win-x64-clang-(rwdi|rel|dbg)$') {throw 'Unsupported content staging preset'}
$root=Split-Path $PSScriptRoot -Parent
$suffix=($Preset -split '-')[-1]
$source=Join-Path $root 'content/default-packs/thunder'
$stage=Join-Path $root 'build/thunder/pack-source'
$pack=Join-Path $root "dist/x64-win-$suffix/assets/Mods/@OP_Thunder"
$tools=Join-Path $root "dist/x64-win-$suffix/PoseidonTools.exe"
if (!(Test-Path -LiteralPath $tools)) {throw 'Build PoseidonTools before packaging the thunder'}
if (Test-Path -LiteralPath $stage) {Remove-Item -LiteralPath $stage -Recurse -Force}
New-Item -ItemType Directory -Force $stage, (Join-Path $pack 'AddOns') | Out-Null
Copy-Item -LiteralPath "$source/config.cpp" -Destination "$stage/config.cpp"
foreach ($file in Get-ChildItem -LiteralPath "$source/source" -Filter '*.ogg' -File) {
    Copy-Item -LiteralPath $file.FullName -Destination "$stage/$($file.Name)"
}
Copy-Item -LiteralPath "$source/source/CREDITS.md" -Destination "$stage/CREDITS.md"
& $tools pbo pack $stage "$pack/AddOns/op_thunder.pbo" --prefix op_thunder
if ($LASTEXITCODE -ne 0) {throw 'Thunder packaging failed'}
Copy-Item -LiteralPath "$source/mod.json" -Destination "$pack/mod.json" -Force
Write-Host "Staged the thunder recordings: $pack"
