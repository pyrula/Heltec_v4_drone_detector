@echo off
rem Runs test.ps1 without changing the PowerShell settings of this PC.
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0test.ps1" %*
