@echo off
setlocal
set "amwc_powershell="
for /f "delims=" %%P in ('%SystemRoot%\System32\where.exe pwsh.exe 2^>nul') do if not defined amwc_powershell set "amwc_powershell=%%P"
if defined amwc_powershell goto run
set "amwc_program_files=%ProgramW6432%"
if not defined amwc_program_files set "amwc_program_files=%ProgramFiles%"
if exist "%amwc_program_files%\PowerShell\7\pwsh.exe" set "amwc_powershell=%amwc_program_files%\PowerShell\7\pwsh.exe"
if not defined amwc_powershell set "amwc_powershell=%SystemRoot%\System32\WindowsPowerShell\v1.0\powershell.exe"
:run
"%amwc_powershell%" -NoLogo -NoProfile -ExecutionPolicy Bypass -File "%~dp0package.ps1" %*
exit /b %errorlevel%
