@echo off
rem Startet einen Tunnel-Test sofort (der Waechter muss laufen). Ergebnis: ergebnis\<Datum-Uhrzeit>\ergebnis.txt
echo TAG=manuell-%DATE:~6,4%%DATE:~3,2%%DATE:~0,2%-%TIME:~0,2%%TIME:~3,2%> "%~dp0request.txt"
echo Auftrag gestellt. Der Waechter startet den Test, sobald kein anderes Spiel laeuft.
pause
