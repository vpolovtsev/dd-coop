@echo off
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0scripts\release_install.ps1" %*
pause
