# Return the latest official test runtime to PowerShell callers.
param([string]$RuntimeDirectory = '')
$ErrorActionPreference = 'Stop'
$python = $env:AMWC_PYTHON
if (-not $python) {
    $python = Join-Path (Split-Path -Parent $PSScriptRoot) '.venv/Scripts/python.exe'
    if (-not (Test-Path -LiteralPath $python)) { $python = 'python' }
}
$arguments = @((Join-Path $PSScriptRoot 'obs_test_runtime.py'), '--json')
if ($RuntimeDirectory) { $arguments += @('--runtime', $RuntimeDirectory) }
$path = & $python @arguments
if ($LASTEXITCODE) { throw 'Could not select the latest official OBS test runtime.' }
ConvertFrom-Json -InputObject $path
