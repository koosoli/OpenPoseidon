@echo off
rem LICHT-AA Testwaechter starten (einmal doppelklicken, Fenster minimiert lassen).
rem Er wartet auf request.txt in diesem Ordner und fuehrt dann go.ps1 aus. Siehe LIESMICH.txt.
start "lichtaa-watch" /min powershell -NoProfile -ExecutionPolicy Bypass -WindowStyle Minimized -File "%~dp0watch.ps1"
