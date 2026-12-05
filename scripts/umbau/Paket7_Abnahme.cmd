@echo off
rem WGPU-Umbau Paket 7: Abnahme mit dem Gesamt-Build bin_70299cc. Gefecht, Everon-Flug, Big Shell, 21 Peugeots
rem (Spiegelungen, endet per --timeout), 1920 + 2560, Profil TAAU 67 mit MSAA aus gegen MSAA 8x, je 2 Laeufe. Ca. 1,5 Std.
setlocal
set "HERE=%~dp0"
powershell -NoProfile -ExecutionPolicy Bypass -File "%HERE%messlauf\Messlauf.ps1" -Plan "%HERE%messlauf\p7_abnahme.json"
endlocal
