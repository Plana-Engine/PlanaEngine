@echo off
rem Creates or updates the Visual Studio solution of the engine, games, tools and tests, and opens it.
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0scripts\dev\open_solution.ps1"
if errorlevel 1 pause
