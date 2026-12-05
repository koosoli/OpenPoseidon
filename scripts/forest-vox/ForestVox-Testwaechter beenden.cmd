@echo off
rem Testwaechter beenden (nach dem laufenden Auftrag) und den laufenden Auftrag abbrechen.
echo stop > "%~dp0STOP-WATCH"
echo stop > "%~dp0STOP"
