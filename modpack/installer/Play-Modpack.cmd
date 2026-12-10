@echo off
cd /d "%~dp0"
if not exist "gta_sa.exe" (
  echo GTA San Andreas was not found beside this launcher.
  pause
  exit /b 1
)
start "" "gta_sa.exe"
