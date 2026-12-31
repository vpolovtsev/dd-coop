@echo off
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0scripts\release_refresh.ps1" %*
pause
