# Kept for the Build.ps1 -LocalRetailBuildingTextures flag: forwards to the @OP_RetailHD pack builder.
param(
    [string]$Preset = 'win-x64-clang-rwdi',
    [string]$Python = 'python',
    [Parameter(Mandatory)][string]$RetailDir
)
& "$PSScriptRoot/Build-RetailHDPack.ps1" -Preset $Preset -Python $Python -RetailDir $RetailDir
