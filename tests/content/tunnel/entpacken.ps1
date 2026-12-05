# Build-ZIP (GitHub Actions) in einen eigenen Ordner entpacken, vom Testwaechter (TEST=entpacken).
#   ZIP=<pfad der zip>  ZIEL=<ordner, relativ zu _OpenPoseidon-Tunnel oder absolut>
# Nur exe, dll, OpenAL und BUILT-FROM (keine PDBs); stempelt DEPLOYED-FROM.txt. Ersetzt nie den Ordner bin\ des
# Eigentuemers -- dafuer gibt es scripts\Deploy.ps1 bzw. den bewussten Schritt danach.
param([string]$JobFile)
$ErrorActionPreference = 'Continue'
$here = $PSScriptRoot
$job = @{ TAG = 'entpacken' }
foreach ($l in (Get-Content $JobFile)) { if ($l -match '^\s*([A-Z_]+)\s*=\s*(.*)$') { $job[$Matches[1]] = $Matches[2].Trim() } }
$res = Join-Path $here ('ergebnis\' + $job.TAG); New-Item -ItemType Directory -Force $res | Out-Null
$out = Join-Path $res 'ergebnis.txt'
function Res($s) { $line = "$(Get-Date -Format 'HH:mm:ss') $s"; Add-Content $out $line; Add-Content (Join-Path $here 'go.status') $line }
Set-Content $out "Entpacken $(Get-Date -Format s)"
$ziel = if ([IO.Path]::IsPathRooted($job.ZIEL)) { $job.ZIEL } else { Join-Path $here $job.ZIEL }
if ((Split-Path $ziel -Leaf) -eq 'bin') { Res 'FAIL  ZIEL bin ist der Ordner des Eigentuemers'; Res 'ENDE  Entpacken'; exit 1 }
New-Item -ItemType Directory -Force $ziel | Out-Null
Add-Type -AssemblyName System.IO.Compression.FileSystem
try {
    if ($job.ALLES -eq '1') {
        # ALLES=1 (21.11.): die ganze ZIP auspacken (Probe eines Weitergabe-Pakets wie beim Empfaenger), dann Ende
        if (Test-Path $ziel) { Get-ChildItem $ziel | Remove-Item -Recurse -Force }
        [IO.Compression.ZipFile]::ExtractToDirectory($job.ZIP, $ziel)
        Res "PASS  $(@(Get-ChildItem $ziel -Recurse -File).Count) Dateien nach $ziel"; Res 'ENDE  Entpacken'; exit 0
    }
    $z = [IO.Compression.ZipFile]::OpenRead($job.ZIP)
    $n = 0
    foreach ($e in $z.Entries) {
        if ($e.Name -in @('OpenPoseidon.exe', 'wgpu_renderer.dll', 'OpenAL32.dll', 'BUILT-FROM.txt')) {
            [IO.Compression.ZipFileExtensions]::ExtractToFile($e, (Join-Path $ziel $e.Name), $true); $n++
        }
    }
    $z.Dispose()
    $bf = Get-Content (Join-Path $ziel 'BUILT-FROM.txt') -ErrorAction SilentlyContinue
    $br = ($bf | Where-Object { $_ -like 'branch=*' }) -replace 'branch=', ''
    $co = ($bf | Where-Object { $_ -like 'commit=*' }) -replace 'commit=', ''
    Set-Content (Join-Path $ziel 'DEPLOYED-FROM.txt') "$br $co $(Get-Date -Format yyyy-MM-dd_HH:mm) github-actions-zip"
    Res "PASS  $n Dateien nach $ziel ($br $co)"
} catch { Res "FAIL  $($_.Exception.Message)" }
Res 'ENDE  Entpacken'
