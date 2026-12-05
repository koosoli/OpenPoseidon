@echo off
rem WGPU-Umbau Paket 1: neue Baseline mit dem Gesamt-Build bin_33c7807 (Messgeruest messlauf\Messlauf.ps1).
rem p1a: 1920x1080, Gefecht/Everon-Flug/Malden/Big Shell, je 3 Laeufe, Arme basis + diag, Eichlauf bin_ee4b0dd.
rem p1b: 2560x1080 + 5120x1440, je 2 Laeufe. Ca. 3 Std. Ergebnis: mess\p1a_*, mess\p1b_*
setlocal
set "HERE=%~dp0"
powershell -NoProfile -ExecutionPolicy Bypass -File "%HERE%messlauf\Messlauf.ps1" -Plan "%HERE%messlauf\p1a_baseline_1920.json"
if errorlevel 2 goto :eof
powershell -NoProfile -ExecutionPolicy Bypass -File "%HERE%messlauf\Messlauf.ps1" -Plan "%HERE%messlauf\p1b_baseline_hoch.json"
endlocal
