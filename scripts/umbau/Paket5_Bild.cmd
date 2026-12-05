@echo off
rem WGPU-Umbau Paket 5: Bildvergleiche. Big Shell WGPU gegen GL33 (Sandduenen), Everon Gras-Mittelring
rem WGR_GRASS_MID_LOD_PX 0 / 0.1 (Standard) / 0.5 (Gras-Striche). Build bin_33c7807, je 2 Laeufe, ca. 30 Min.
setlocal
set "HERE=%~dp0"
powershell -NoProfile -ExecutionPolicy Bypass -File "%HERE%messlauf\Messlauf.ps1" -Plan "%HERE%messlauf\p5_bild.json"
endlocal
