@echo off
rem WGPU-Umbau Paket 5: Nachweis --timeout im Spiel (Build bin_b034caf). Everon-Flug mit 45 s, Gefecht mit 60 s;
rem beide Missionen laufen laenger, das Spiel muss mit der Log-Zeile "--timeout: ... closing" sauber enden. Ca. 4 Min.
setlocal
set "HERE=%~dp0"
powershell -NoProfile -ExecutionPolicy Bypass -File "%HERE%messlauf\Messlauf.ps1" -Plan "%HERE%messlauf\p5_timeout.json"
endlocal
