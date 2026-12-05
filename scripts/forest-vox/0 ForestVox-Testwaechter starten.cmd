@echo off
rem FOREST-VOX Testwaechter starten (einmal doppelklicken, Fenster minimiert lassen).
rem Er wartet auf request.txt in diesem Ordner und fuehrt dann go.ps1 aus. Siehe LIESMICH.txt.
start "forestvox-watch" /min powershell -NoProfile -ExecutionPolicy Bypass -WindowStyle Minimized -File "%~dp0watch.ps1"
