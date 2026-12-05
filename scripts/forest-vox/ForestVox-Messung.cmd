@echo off
rem FOREST-VOX A/B-Messung: Doppelklick. Vorher das CI-ZIP des Branches MrDudeX-wgpu-forest-vox
rem nach .\bin neben dieser Datei entpacken. Dauert ca. 75-90 Minuten (60 Laeufe + Naht-Flug).
rem Bitte waehrenddessen die Maus nicht im Spielfenster bewegen.
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0ForestVox-Messung.ps1" %*
pause
