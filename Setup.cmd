@echo off
rem vise-skate setup wizard: double-click to start (player setup). "Setup.cmd -Dev" opens the developer setup.
rem Other switches are passed to setup-gui.ps1 (-Demo, -Config <file>, ...).
start "" powershell.exe -NoProfile -STA -ExecutionPolicy Bypass -WindowStyle Hidden -File "%~dp0setup-gui.ps1" %*
