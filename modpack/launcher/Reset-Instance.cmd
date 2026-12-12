@echo off
setlocal
set "PSModulePath="
powershell.exe -NoProfile -STA -ExecutionPolicy Bypass -File "%~dp0Instance.ps1" -Reset %*
set "result=%errorlevel%"
echo.
pause
exit /b %result%
