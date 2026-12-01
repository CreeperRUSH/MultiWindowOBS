# UTF-8 BOM is intentional: Windows PowerShell 5.1 must parse the Chinese literals.
param([string]$OutputDirectory = '')
$ErrorActionPreference = 'Stop'
$amwcRoot = Split-Path -Parent $PSScriptRoot
. (Join-Path $amwcRoot 'tools/console-output.ps1')
if (-not $OutputDirectory) { $OutputDirectory = Join-Path $amwcRoot 'build/console-output-tests' }
$amwcRun = Join-Path $OutputDirectory ([Guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $amwcRun -Force | Out-Null
$amwcOriginalInput = [Console]::InputEncoding
$amwcOriginalOutput = [Console]::OutputEncoding
$amwcOriginalPipeline = $OutputEncoding
$amwcStrictUtf8 = New-Object System.Text.UTF8Encoding($false, $true)
$amwcCmd = Join-Path $env:SystemRoot 'System32/cmd.exe'

function Assert-True($Condition, [string]$Message) {
    if (-not $Condition) { throw $Message }
}

function Assert-Restored([int]$CodePage) {
    Assert-True ([Console]::InputEncoding.CodePage -eq $CodePage) 'Console input encoding leaked'
    Assert-True ([Console]::OutputEncoding.CodePage -eq $CodePage) 'Console output encoding leaked'
    Assert-True ($OutputEncoding.CodePage -eq $amwcOriginalPipeline.CodePage) 'Pipeline encoding leaked'
}

function Assert-Log([string]$Path) {
    $bytes = [IO.File]::ReadAllBytes($Path)
    Assert-True (-not ($bytes[0] -eq 0xef -and $bytes[1] -eq 0xbb -and $bytes[2] -eq 0xbf)) 'Log has a BOM'
    $text = $amwcStrictUtf8.GetString($bytes)
    $lines = @($text.TrimEnd([char[]]"`r`n") -split '\r?\n')
    Assert-True ($lines.Count -eq 2) 'stdout/stderr were lost or duplicated'
    Assert-True ($lines -ccontains '标准输出：中文路径 编译成功') 'stdout was misdecoded'
    Assert-True ($lines -ccontains '标准错误：中文诊断 警告') 'stderr was misdecoded'
}

try {
    foreach ($codePage in @(936, 65001)) {
        [Console]::InputEncoding = [Text.Encoding]::GetEncoding($codePage)
        [Console]::OutputEncoding = [Text.Encoding]::GetEncoding($codePage)
        $state = Enter-AmwcUtf8Console
        try {
            Assert-True ([Console]::InputEncoding.CodePage -eq 65001) 'Input not set to UTF-8'
            Assert-True ([Console]::OutputEncoding.CodePage -eq 65001) 'Output not set to UTF-8'
        } finally { Exit-AmwcUtf8Console $state }
        Assert-Restored $codePage
        foreach ($exitCode in @(0, 7)) {
            # A real native child emits UTF-8 on both streams, independently of
            # the caller's initial code page. Keep generated fixtures in build/.
            $child = Join-Path $amwcRun "emit-$codePage-$exitCode.cmd"
            $batch = @('@echo off', 'chcp 65001 >nul',
                'echo 标准输出：中文路径 编译成功', '1>&2 echo 标准错误：中文诊断 警告', "exit /b $exitCode")
            [IO.File]::WriteAllText($child, (($batch -join "`r`n") + "`r`n"), $amwcStrictUtf8)
            $log = Join-Path $amwcRun "中文 日志-$codePage-$exitCode.log"
            $failed = $false
            try {
                $output = @(Invoke-AmwcLoggedCommand -Executable $amwcCmd -Arguments @(
                    '/d', '/c', $child) -LogPath $log)
            } catch {
                if ($exitCode -eq 0 -or $_.Exception.Message -notmatch '\(exit 7\)') { throw }
                $failed = $true
            }
            Assert-True ($failed -eq ($exitCode -ne 0)) 'Native exit code was not propagated'
            if ($exitCode -eq 0) {
                Assert-True ($output.Count -eq 2) 'Console output was lost or duplicated'
                Assert-True ($output -ccontains '标准输出：中文路径 编译成功') 'Live stdout was misdecoded'
                Assert-True ($output -ccontains '标准错误：中文诊断 警告') 'Live stderr was misdecoded'
            }
            Assert-Log $log
            Assert-Restored $codePage
        }
        $failed = $false
        try {
            Invoke-AmwcLoggedCommand -Executable $amwcCmd -Arguments @('/d', '/c', 'exit 0') `
                -LogPath (Join-Path $amwcRun 'missing-directory/output.log') | Out-Null
        } catch { $failed = $true }
        Assert-True $failed 'Invalid log path did not fail'
        Assert-Restored $codePage
        $failed = $false
        try {
            Invoke-AmwcLoggedCommand -Executable (Join-Path $amwcRun 'missing-tool.exe') -Arguments @() `
                -LogPath (Join-Path $amwcRun 'missing-tool.log') | Out-Null
        } catch { $failed = $true }
        Assert-True $failed 'Missing executable did not fail'
        Assert-Restored $codePage
    }
    Write-Output 'Console output tests passed (CP936/CP65001, stdout/stderr, UTF-8 logs, failure and restoration).'
} finally {
    [Console]::InputEncoding = $amwcOriginalInput
    [Console]::OutputEncoding = $amwcOriginalOutput
}
