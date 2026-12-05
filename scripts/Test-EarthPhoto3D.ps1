param([string]$Compiler='clang-cl',[string]$VcpkgDirectory='')
$ErrorActionPreference='Stop'
$repo=Split-Path $PSScriptRoot -Parent
if(!$VcpkgDirectory){$VcpkgDirectory=Join-Path $repo 'build/win-x64-clang-rwdi/vcpkg_installed/x64-windows-clang'}
if(!(Test-Path -LiteralPath (Join-Path $VcpkgDirectory 'lib/cjson.lib'))){throw 'Pass the existing configured build vcpkg directory; no dependency installation is performed'}
$output=Join-Path $repo 'build/earth-photo3d'
$null=New-Item -ItemType Directory -Force -Path $output
$exe=Join-Path $output 'earth-photo3d-test.exe'
$savedPath=$env:PATH
Push-Location $output
try {
 & $Compiler /nologo /std:c++20 /EHsc /MD /D_CRT_SECURE_NO_WARNINGS /DPOSEIDON_EARTH_STANDALONE_TEST /DWGR_STATIC ('/I'+(Join-Path $repo 'engine/WgpuRenderer/include')) ('/I'+(Join-Path $repo 'engine')) ('/I'+(Join-Path $VcpkgDirectory 'include')) `
  ('/Fe'+$exe) (Join-Path $repo 'tests/unit/engine/WgpuRenderer/test_earth_photo3d.cpp') (Join-Path $repo 'engine/WgpuRenderer/EarthPhoto3D.cpp') `
  (Join-Path $VcpkgDirectory 'lib/cjson.lib') (Join-Path $VcpkgDirectory 'lib/libcurl.lib') (Join-Path $VcpkgDirectory 'lib/zs.lib') bcrypt.lib advapi32.lib crypt32.lib secur32.lib ws2_32.lib iphlpapi.lib
 if($LASTEXITCODE-ne0){throw 'Earth photo 3D test compilation failed'}
 $env:PATH=(Join-Path $VcpkgDirectory 'bin')+';'+$env:PATH
 & $exe
 if($LASTEXITCODE-ne0){throw 'Earth photo 3D tests failed'}
} finally {$env:PATH=$savedPath;Pop-Location}
