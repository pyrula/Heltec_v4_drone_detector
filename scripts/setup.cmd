@echo off
rem Runs setup.ps1 without changing the PowerShell settings of this PC.
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0setup.ps1" %*
