@echo off
setlocal
cd /d "%~dp0"

rem Opens the interactive launcher. Arguments go to scripts\dev\launcher.ps1 (-NonInteractive, -Action game:<name>).
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0scripts\dev\launcher.ps1" %*
if errorlevel 1 if "%~1"=="" pause
exit /b %ERRORLEVEL%
