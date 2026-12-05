@echo off
rem WGPU-Umbau: Einbruch 98 -> 73 fps seit 04.11. mittags - Code oder Rechner?
rem Alter Build bin_ee4b0dd (04.11. vormittags 98 fps im Gefecht) gegen bin_18f6636, abwechselnd, gleiches Profil.
rem Dritter Arm neux: bin_18f6636 mit allen schaltbaren Neuerungen seit ee4b0dd aus (WGR_CLOUD_COMPOSITE_MS=0,
rem WGR_CLOUD_SUN_ANGULAR_RADIUS=0.266, WGR_GI_VOXEL=0, WGR_SSGI=0, WGR_GI_SUN=0).
rem Gefecht + Big Shell 1920x1080 je 2x pro Arm. Ca. 50 Min. Ergebnis: logs\rg_*.log
setlocal
set "HERE=%~dp0"
set "GAME=H:\SteamLibrary\steamapps\common\ARMA Cold War Assault\Remastered"
set "MIS=%USERPROFILE%\Documents\Cold War Assault\missions"
set "MODDIR=H:\SteamLibrary\steamapps\common\ARMA Cold War Assault\Mods"
set POSEIDON_FPS_CAP=0
set POSEIDON_VSYNC=0
set WGR_FRAME_STATS=1
cd /d "%GAME%"
for %%I in (1 2) do (
  call :flug rg_ge_alt_%%I bin_ee4b0dd
  call :flug rg_ge_neu_%%I bin_18f6636
  call :neux
  call :flug rg_ge_neux_%%I bin_18f6636
  call :neun
  call :flugbs rg_bs_alt_%%I bin_ee4b0dd
  call :flugbs rg_bs_neu_%%I bin_18f6636
  call :neux
  call :flugbs rg_bs_neux_%%I bin_18f6636
  call :neun
)
cd /d "%HERE%"
echo Fertig.
endlocal
goto :eof

:neux
set WGR_CLOUD_COMPOSITE_MS=0
set WGR_CLOUD_SUN_ANGULAR_RADIUS=0.266
set WGR_GI_VOXEL=0
set WGR_SSGI=0
set WGR_GI_SUN=0
goto :eof

:neun
set WGR_CLOUD_COMPOSITE_MS=
set WGR_CLOUD_SUN_ANGULAR_RADIUS=
set WGR_GI_VOXEL=
set WGR_SSGI=
set WGR_GI_SUN=
goto :eof

:flug
echo %1 ...
start "" /wait "%HERE%%2\OpenPoseidon.exe" --render wgpu --window --width 1920 --height 1080 -nosplash --test-mission "%MIS%\EveronGefecht.eden" --timeout 220 --log-file "%HERE%logs\%1.log"
goto :eof

:flugbs
echo %1 Big Shell ...
start "" /wait "%HERE%%2\OpenPoseidon.exe" --render wgpu --window --width 1920 --height 1080 -nosplash --mods-dir "%MODDIR%" --mod "@MGS2_BigShell_Original" --test-mission "%MIS%\BigShellFlug.Intro" --timeout 260 --log-file "%HERE%logs\%1.log"
goto :eof
