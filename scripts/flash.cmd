@echo off
rem Runs flash.ps1 without changing the PowerShell settings of this PC.
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0flash.ps1" %*
