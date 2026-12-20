@echo off
setlocal
cd /d "%~dp0"

rem No arguments: build when the sources are newer, then open the Editor (scripts\dev\launcher.ps1 -Action editor).
rem "run_plana.bat menu" opens the interactive launcher; other arguments go to launcher.ps1 (-NonInteractive, -Action game:<name>).
set "LAUNCHER=%~dp0scripts\dev\launcher.ps1"
if "%~1"=="" goto editor
if /i "%~1"=="menu" goto menu
powershell -NoProfile -ExecutionPolicy Bypass -File "%LAUNCHER%" %*
exit /b %ERRORLEVEL%

:editor
powershell -NoProfile -ExecutionPolicy Bypass -File "%LAUNCHER%" -Action editor
goto done

:menu
powershell -NoProfile -ExecutionPolicy Bypass -File "%LAUNCHER%"

:done
set "CODE=%ERRORLEVEL%"
if not "%CODE%"=="0" pause
exit /b %CODE%
