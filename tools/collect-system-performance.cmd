@echo off
setlocal
rem Execution policy applies only to this diagnostic process.
"%SystemRoot%\System32\WindowsPowerShell\v1.0\powershell.exe" -NoLogo -NoProfile -ExecutionPolicy Bypass -File "%~dp0collect-system-performance.ps1" %*
exit /b %errorlevel%
