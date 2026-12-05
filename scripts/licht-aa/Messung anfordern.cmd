@echo off
rem Stellt einen kompletten Messauftrag ein: neuestes Gesamt-CI-ZIP aus incoming\ oder H:\Downloads II
rem nach bin\ entpacken, dann die volle A/B-Messung. Der Testwaechter muss laufen.
(
echo DEPLOY=1
echo TAG=voll-%DATE:~6,4%%DATE:~3,2%%DATE:~0,2%
) > "%~dp0request.txt"
echo Auftrag eingestellt. Fortschritt: watch.status und go.status in diesem Ordner.
pause
