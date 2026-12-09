@echo off
rem Double-click to set up an Aequa MX Bikes server. Windows blocks double-clicked .ps1 files,
rem so this runs aequa-setup.ps1 for you.
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0aequa-setup.ps1" %*
pause
