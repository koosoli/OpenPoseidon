@echo off
rem WGPU-Umbau Paket 2 (liegengebliebene Schalter: U1a/c/d im zeitlichen Pfad, U1b/f, E1 Schatten-Stufen)
rem und Paket 3 (Profil: TAAU 67 % mit MSAA 8/4/2/0 gegen FSR 1 67 % + MSAA 4). Build bin_33c7807.
rem Messgeruest messlauf\Messlauf.ps1, eigener Benutzerordner je Arm. Ca. 6-7 Std.
setlocal
set "HERE=%~dp0"
rem Vorweg p1c: Gefecht-Baseline mit der Messkopie EveronGefechtMess.eden (Spieler unverwundbar; im Original
rem stirbt der Spieler mit Build 33c7807 nach ~40 s und die Messung endet nach 6 statt 30 Fenstern).
powershell -NoProfile -ExecutionPolicy Bypass -File "%HERE%messlauf\Messlauf.ps1" -Plan "%HERE%messlauf\p1c_gefecht_1920.json"
if errorlevel 2 goto :eof
powershell -NoProfile -ExecutionPolicy Bypass -File "%HERE%messlauf\Messlauf.ps1" -Plan "%HERE%messlauf\p2_schalter.json"
if errorlevel 2 goto :eof
powershell -NoProfile -ExecutionPolicy Bypass -File "%HERE%messlauf\Messlauf.ps1" -Plan "%HERE%messlauf\p3_profile.json"
endlocal
