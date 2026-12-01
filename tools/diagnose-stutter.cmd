@echo off
setlocal
"%SystemRoot%\System32\WindowsPowerShell\v1.0\powershell.exe" -NoLogo -NoProfile -ExecutionPolicy Bypass -File "%~dp0diagnose-stutter.ps1" %*
set "amwc_result=%errorlevel%"
pause
exit /b %amwc_result%
