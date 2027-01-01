@echo off
rem Installs Dwell for your Windows user: double-click this file. See install.ps1 for what it does.
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%~dp0install.ps1" %*
echo.
pause
