@echo off
rem Runs build.ps1 without changing the PowerShell settings of this PC.
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0build.ps1" %*
