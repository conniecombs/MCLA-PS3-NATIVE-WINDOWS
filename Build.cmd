@echo off
setlocal
powershell.exe -NoProfile -ExecutionPolicy Bypass -STA -File "%~dp0Build.ps1" %*
set "rc=%errorlevel%"
if "%~1"=="" pause
exit /b %rc%
