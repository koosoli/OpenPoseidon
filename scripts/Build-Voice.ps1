# Stages the local Paradee voice into dist\...\assets\voice (owner, 2026-11-01: "make Puck the default voice for
# conquest mode"). Nothing here is in git: each file is downloaded once at a pinned revision, checked against its
# SHA-256 and cached under build\voice-cache.
#
#   assets\voice\paradee\paradee_int8.onnx   Paradee-8M v1.2, Sahil Mahendrakar, Apache-2.0 (8.5 MB, all voices)
#   assets\voice\paradee\us_gold.json        misaki's American dictionary, hexgrad, Apache-2.0 (3.0 MB)
#   assets\voice\paradee\us_silver.json      (3.1 MB)
#   assets\voice\onnxruntime\onnxruntime.dll ONNX Runtime 1.31.0 CPU, Microsoft, MIT (17 MB), loaded at run time
#
# The engine (engine\Poseidon\Dev\NpcChat\NpcChatParadee.cpp) finds them by these paths beside the exe; without
# them the Paradee voice reports itself not installed and Windows voices speak.
param([string]$Preset = 'win-x64-clang-rwdi')
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
$suffix = ($Preset -split '-')[-1]
$dist = Join-Path $root "dist\x64-win-$suffix\assets\voice"
$cache = Join-Path $root 'build\voice-cache'
New-Item -ItemType Directory -Force $cache | Out-Null

$hf = 'https://huggingface.co/sahilmahendrakar/Paradee-8M-v1.2/resolve/ed2934d4df8a4fd891e29584c5e1104649409765'
$misaki = 'https://raw.githubusercontent.com/hexgrad/misaki/fba1236595f2d2bf21d414ba6e57d25256afada3'
$ortZip = 'https://github.com/microsoft/onnxruntime/releases/download/v1.31.0/onnxruntime-win-x64-1.31.0.zip'

$files = @(
    @{Url = "$hf/onnx/paradee_int8.onnx"; Name = 'paradee_int8.onnx'; Sha = 'a6989796692ac173597e15d405c971989202d5c73cfad65f22e90bd7b6c97da1'; To = 'paradee'},
    @{Url = "$hf/LICENSE"; Name = 'LICENSE-paradee.txt'; Sha = 'cfc7749b96f63bd31c3c42b5c471bf756814053e847c10f3eb003417bc523d30'; To = 'paradee'},
    @{Url = "$misaki/misaki/data/us_gold.json"; Name = 'us_gold.json'; Sha = 'dc414872a49a28ae6c141463d502fd945f3b2fde040484fdc47d00cc4612686f'; To = 'paradee'},
    @{Url = "$misaki/misaki/data/us_silver.json"; Name = 'us_silver.json'; Sha = 'de8f67be911bb6c659187b4a65fd966b6a30e56350e0f790d763210b053ac475'; To = 'paradee'},
    @{Url = "$misaki/LICENSE"; Name = 'LICENSE-misaki.txt'; Sha = 'c71d239df91726fc519c6eb72d318ec65820627232b2f796219e87dcf35d0ab4'; To = 'paradee'},
    @{Url = $ortZip; Name = 'onnxruntime-win-x64-1.31.0.zip'; Sha = '3958d8a44984160692c1b4ffd0de3cb48f8c39f9d34bb31e433db06e30b82195'; To = $null}
)

function Get-Pinned($f) {
    $path = Join-Path $cache $f.Name
    if ((Test-Path -LiteralPath $path) -and (Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash -eq $f.Sha) {
        return $path
    }
    Write-Host "Downloading $($f.Name)"
    $ProgressPreference = 'SilentlyContinue'
    for ($try = 1; $try -le 3; $try++) {
        try { Invoke-WebRequest -Uri $f.Url -OutFile $path -UseBasicParsing; break }
        catch { if ($try -eq 3) { throw }; Start-Sleep -Seconds 3 }
    }
    $hash = (Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash
    if ($hash -ne $f.Sha) {
        Remove-Item -LiteralPath $path -Force
        throw "SHA-256 mismatch for $($f.Name): got $hash, pinned $($f.Sha)"
    }
    return $path
}

foreach ($sub in 'paradee', 'onnxruntime') { New-Item -ItemType Directory -Force (Join-Path $dist $sub) | Out-Null }
foreach ($f in $files) {
    $path = Get-Pinned $f
    if ($f.To) { Copy-Item -LiteralPath $path -Destination (Join-Path $dist "$($f.To)\$($f.Name)") -Force }
}

# ONNX Runtime: the CPU DLL and its notices out of the release zip (the CUDA/provider DLLs are not needed)
$zip = Join-Path $cache 'onnxruntime-win-x64-1.31.0.zip'
Add-Type -AssemblyName System.IO.Compression.FileSystem
$archive = [IO.Compression.ZipFile]::OpenRead($zip)
try {
    foreach ($want in @('lib/onnxruntime.dll', 'LICENSE', 'ThirdPartyNotices.txt')) {
        $entry = $archive.Entries | Where-Object { $_.FullName -eq "onnxruntime-win-x64-1.31.0/$want" }
        if (!$entry) { throw "onnxruntime zip has no $want" }
        $name = Split-Path $want -Leaf
        if ($name -eq 'LICENSE') { $name = 'LICENSE-onnxruntime.txt' }
        [IO.Compression.ZipFileExtensions]::ExtractToFile($entry, (Join-Path $dist "onnxruntime\$name"), $true)
    }
}
finally { $archive.Dispose() }
$dll = Join-Path $dist 'onnxruntime\onnxruntime.dll'
if ((Get-FileHash -LiteralPath $dll -Algorithm SHA256).Hash -ne '0c42dc4e278f0968fdf9ebf1b1e54a74c657a9942e70803e453c91993451cf4c') {
    throw 'onnxruntime.dll does not match the pinned 1.31.0 build'
}
$total = (Get-ChildItem -LiteralPath $dist -Recurse -File | Measure-Object Length -Sum).Sum / 1MB
Write-Host ("Staged the Paradee voice: {0} ({1:N1} MB)" -f $dist, $total)
