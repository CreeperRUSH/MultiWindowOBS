@echo off
setlocal
rem This setting applies only to this PowerShell process, never to the registry.
"%SystemRoot%\System32\WindowsPowerShell\v1.0\powershell.exe" -NoLogo -NoProfile -ExecutionPolicy Bypass -File "%~dp0collect-obs-hang.ps1" %*
exit /b %errorlevel%
