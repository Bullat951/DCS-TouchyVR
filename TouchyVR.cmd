@echo off
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0TouchyVR.ps1" %*
if "%~1"=="" pause
