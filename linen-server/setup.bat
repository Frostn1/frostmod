@echo off
rem Double-click to set up a Linen MX Bikes server. Windows blocks double-clicked .ps1 files,
rem so this runs linen-setup.ps1 for you.
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0linen-setup.ps1" %*
pause
