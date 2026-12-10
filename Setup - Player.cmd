@echo off
rem vise-skate: player setup (pick your GTA VI folder and Skate 3 disc, press Install). Double-click it; no terminal needed.
rem Extra switches (e.g. -Demo) are passed to setup-gui.ps1.
start "" powershell.exe -NoProfile -STA -ExecutionPolicy Bypass -WindowStyle Hidden -File "%~dp0setup-gui.ps1" -Mode Player %*
