# Shared by the packaging and SDK entry points. Compatible with Windows PowerShell 5.1.
function Get-AmwcPowerShell {
    # Match package.cmd: PATH first, then the standard x64 install, then 5.1.
    $modern = Get-Command 'pwsh.exe' -CommandType Application -ErrorAction SilentlyContinue | Select-Object -First 1
    if ($modern) { return $modern.Source }
    $programFiles = $env:ProgramW6432
    if (-not $programFiles) { $programFiles = $env:ProgramFiles }
    if ($programFiles) {
        $modernPath = Join-Path $programFiles 'PowerShell/7/pwsh.exe'
        if (Test-Path -LiteralPath $modernPath -PathType Leaf) { return $modernPath }
    }
    return (Join-Path $env:SystemRoot 'System32/WindowsPowerShell/v1.0/powershell.exe')
}

function Enter-AmwcUtf8Console {
    $state = @{ Input = [Console]::InputEncoding; Output = [Console]::OutputEncoding }
    $utf8 = New-Object System.Text.UTF8Encoding($false)
    try {
        # OutputEncoding controls native stdout/stderr decoding; $OutputEncoding
        # alone only controls text sent TO native programs through a pipeline.
        [Console]::InputEncoding = $utf8
        [Console]::OutputEncoding = $utf8
    } catch {
        Exit-AmwcUtf8Console $state
        throw
    }
    return $state
}

function Exit-AmwcUtf8Console($State) {
    if ($State) {
        [Console]::InputEncoding = $State.Input
        [Console]::OutputEncoding = $State.Output
    }
}

function Invoke-AmwcLoggedCommand([string]$Executable, [string[]]$Arguments, [string]$LogPath) {
    $command = Get-Command $Executable -CommandType Application -ErrorAction Stop | Select-Object -First 1
    $consoleState = Enter-AmwcUtf8Console
    $writer = $null
    $utf8 = New-Object System.Text.UTF8Encoding($false)
    $OutputEncoding = $utf8
    $savedPreference = $ErrorActionPreference
    try {
        # Tee-Object in Windows PowerShell 5.1 writes UTF-16 and has no encoding
        # parameter. Write UTF-8 explicitly while preserving live console output.
        $writer = New-Object System.IO.StreamWriter($LogPath, $false, $utf8)
        $writer.AutoFlush = $true
        # Native stderr becomes ErrorRecord in 5.1, including successful unittest
        # output. Use the process exit code, rather than the presence of stderr.
        $ErrorActionPreference = 'Continue'
        $PSNativeCommandUseErrorActionPreference = $false
        & $command.Source @Arguments 2>&1 | ForEach-Object {
            $line = $_.ToString()
            try { $writer.WriteLine($line) } catch { throw }
            $line
        }
        $commandExit = $LASTEXITCODE
    } finally {
        $ErrorActionPreference = $savedPreference
        try { if ($writer) { $writer.Dispose() } }
        finally { Exit-AmwcUtf8Console $consoleState }
    }
    if ($commandExit -ne 0) { throw "$Executable failed (exit $commandExit). See $LogPath" }
}
