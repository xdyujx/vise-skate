@echo off
rem vise-skate: developer setup (all paths, generators, Rust runtime + plugin build, install). Double-click it; no terminal needed.
rem Extra switches (e.g. -Demo) are passed to setup-gui.ps1.
start "" powershell.exe -NoProfile -STA -ExecutionPolicy Bypass -WindowStyle Hidden -File "%~dp0setup-gui.ps1" -Mode Dev %*
