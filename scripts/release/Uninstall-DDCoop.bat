@echo off
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0scripts\release_uninstall.ps1" %*
pause
