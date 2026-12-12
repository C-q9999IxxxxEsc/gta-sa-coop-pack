@echo off
setlocal
set "PSModulePath="
start "" powershell.exe -NoProfile -STA -WindowStyle Hidden -ExecutionPolicy Bypass -File "%~dp0Launcher.ps1" %*
exit /b 0
