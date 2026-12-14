@echo off
rem Runs unit_build.ps1 without changing the PowerShell settings of this PC.
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0unit_build.ps1" %*
