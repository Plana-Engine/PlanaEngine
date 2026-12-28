@echo off
rem Installs missing build tools, builds what changed, then opens the Editor. "run_plana.bat <game>" opens a game of games\ in it.
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0scripts\dev\open_editor.ps1" %*
set "CODE=%ERRORLEVEL%"
if not "%CODE%"=="0" pause
exit /b %CODE%
