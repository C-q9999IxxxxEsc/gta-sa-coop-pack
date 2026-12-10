@echo off
setlocal
set "PSModulePath="
powershell.exe -NoProfile -STA -ExecutionPolicy Bypass -File "%~dp0Install.ps1" -Uninstall %*
set "result=%errorlevel%"
echo.
pause
exit /b %result%
