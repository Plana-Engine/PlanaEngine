@echo off
setlocal
cd /d "%~dp0"

if "%~1"=="" (
    powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0scripts\launcher.ps1"
    if errorlevel 1 pause
    exit /b %ERRORLEVEL%
)

set "FIRST_ARG=%~1"
if /i "%FIRST_ARG%"=="-Action" goto :run_launcher
if /i "%FIRST_ARG%"=="-NonInteractive" goto :run_launcher

set "EXE_PATH=%~dp0build\windows-debug\bin\plana.exe"
rem Builds windows-debug when plana.exe is missing or older than the sources (e.g. after git pull).
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0scripts\launcher.ps1" -Action build-if-stale
if errorlevel 1 (
    echo.
    echo [PlanaEngine] Build failed.
    pause
    exit /b 1
)

"%EXE_PATH%" %*
exit /b %ERRORLEVEL%

:run_launcher
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0scripts\launcher.ps1" %*
exit /b %ERRORLEVEL%
