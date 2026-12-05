@echo off
rem Tunnel-Testwaechter starten (einmal doppelklicken, Fenster minimiert lassen). Siehe LIESMICH.txt.
start "tunnel-watch" /min powershell -NoProfile -ExecutionPolicy Bypass -WindowStyle Minimized -File "%~dp0watch.ps1"
