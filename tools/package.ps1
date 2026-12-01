# Build/package development or stable releases. No OBS installation, recording or Git writes.
[CmdletBinding()]
param(
    [string]$CMake = '',
    [string]$Python = '',
    [string]$Evidence = '',
    [string]$ResultPath = '',
    [switch]$PinnedCMake,
    [ValidateSet('development', 'stable')][string]$ReleaseChannel = 'development',
    [string]$ReleaseVersion = '',
    [ValidateRange(1, 64)][int]$Jobs = 4,
    [switch]$NoPause
)
. (Join-Path $PSScriptRoot 'console-output.ps1')
$ErrorActionPreference = 'Stop'
$amwcExitCode = 1
$amwcChannel = $ReleaseChannel.ToLowerInvariant()
$amwcBuildLock = $null
$amwcConsoleState = $null
$amwcSavedOutputEncoding = $OutputEncoding
$amwcRoot = Split-Path -Parent $PSScriptRoot
$amwcUtf8 = New-Object System.Text.UTF8Encoding($false)
$amwcSavedEncoding = $env:PYTHONIOENCODING
$amwcSavedUtf8 = $env:PYTHONUTF8
$amwcSavedProgress = $ProgressPreference
$amwcLogs = New-Object 'System.Collections.Generic.List[string]'

function Get-AmwcSha256([string]$Path) {
    $stream = [System.IO.File]::OpenRead($Path)
    $algorithm = [System.Security.Cryptography.SHA256]::Create()
    try { return [System.BitConverter]::ToString($algorithm.ComputeHash($stream)).Replace('-', '').ToLowerInvariant() }
    finally { $algorithm.Dispose(); $stream.Dispose() }
}

function Resolve-Executable([string]$Candidate) {
    if (-not $Candidate) { return $null }
    if (Test-Path -LiteralPath $Candidate -PathType Leaf) {
        return (Resolve-Path -LiteralPath $Candidate).Path
    }
    $command = Get-Command $Candidate -CommandType Application -ErrorAction SilentlyContinue | Select-Object -First 1
    if ($command) { return $command.Source }
    return $null
}

function Assert-Toolchain($Lock) {
    if (-not [Environment]::Is64BitOperatingSystem) { throw 'Windows x64 is required.' }
    $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio/Installer/vswhere.exe'
    if (-not (Test-Path -LiteralPath $vswhere)) { throw 'Install Visual Studio Build Tools with tools/buildtools.vsconfig first.' }
    if ($Lock.toolchain.generator -notmatch '^Visual Studio (\d+) ') { throw 'Unsupported compiler generator in dependency-lock.json.' }
    $major = [int]$Matches[1]
    $range = '[' + $major + '.0,' + ($major + 1) + '.0)'
    $installation = & $vswhere -latest -products '*' -version $range -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
    if ($LASTEXITCODE -ne 0 -or -not $installation) { throw ('Install the C++ x64 tools required by ' + $Lock.toolchain.generator + '.') }
    $kits = Get-ItemProperty -LiteralPath 'HKLM:\SOFTWARE\Microsoft\Windows Kits\Installed Roots' -ErrorAction SilentlyContinue
    $kitsRoot = $kits.KitsRoot10
    if (-not $kitsRoot) { $kitsRoot = Join-Path ${env:ProgramFiles(x86)} 'Windows Kits/10' }
    $sdk = $Lock.toolchain.windowsSdk
    foreach ($relative in @("Include/$sdk/um/Windows.h", "Lib/$sdk/um/x64/kernel32.lib", "Lib/$sdk/ucrt/x64/ucrt.lib")) {
        if (-not (Test-Path -LiteralPath (Join-Path $kitsRoot $relative))) {
            throw ("Install Windows SDK $sdk with x64 libraries before restoring this project.")
        }
    }
    return $installation
}

function Restore-CMake($Lock) {
    $version = $Lock.toolchain.cmakeTested
    $name = 'cmake-' + $version + '-windows-x86_64'
    $tooling = Join-Path $amwcRoot '.deps/tooling'
    $archive = Join-Path $tooling ($name + '.zip')
    $destination = Join-Path $tooling $name
    New-Item -ItemType Directory -Path $tooling -Force | Out-Null
    if (-not (Test-Path -LiteralPath $archive)) {
        $url = $Lock.toolchain.cmakeRepository + '/releases/download/v' + $version + '/' + $name + '.zip'
        $partial = $archive + '.' + [Guid]::NewGuid().ToString('N') + '.partial'
        Write-Host "Restoring portable CMake from $url"
        Invoke-WebRequest -UseBasicParsing -Uri $url -OutFile $partial
        if ((Get-AmwcSha256 $partial) -ne $Lock.toolchain.cmakeArchiveSha256) { throw 'Downloaded CMake checksum mismatch.' }
        [System.IO.File]::Move($partial, $archive)
    }
    if ((Get-AmwcSha256 $archive) -ne $Lock.toolchain.cmakeArchiveSha256) { throw 'Cached CMake checksum mismatch.' }
    if (Test-Path -LiteralPath $destination) { throw "Incomplete CMake directory exists: $destination. Inspect it before retrying." }
    $extract = Join-Path $tooling ('cmake-extract-' + [Guid]::NewGuid().ToString('N'))
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    [System.IO.Compression.ZipFile]::ExtractToDirectory($archive, $extract)
    $from = (Resolve-Path -LiteralPath (Join-Path $extract $name)).Path
    $to = [System.IO.Path]::GetFullPath($destination)
    $boundary = [System.IO.Path]::GetFullPath($amwcRoot).TrimEnd('\') + '\'
    if (-not $from.StartsWith($boundary, [StringComparison]::OrdinalIgnoreCase) -or
        -not $to.StartsWith($boundary, [StringComparison]::OrdinalIgnoreCase)) { throw 'CMake extraction must stay inside this workspace.' }
    if (-not (Test-Path -LiteralPath (Join-Path $from 'bin/cmake.exe'))) { throw 'CMake archive has an unexpected layout.' }
    Move-Item -LiteralPath $from -Destination $to
    return (Join-Path $to 'bin/cmake.exe')
}

function Find-CMake($Lock) {
    if ($PinnedCMake) {
        if ($CMake) { throw 'Choose either -CMake or -PinnedCMake.' }
        $portable = Join-Path $amwcRoot ('.deps/tooling/cmake-' + $Lock.toolchain.cmakeTested + '-windows-x86_64/bin/cmake.exe')
        if (Test-Path -LiteralPath $portable -PathType Leaf) { return $portable }
        return Restore-CMake $Lock
    }
    $requested = $CMake
    if (-not $requested) { $requested = $env:AMWC_CMAKE }
    if ($requested) {
        $found = Resolve-Executable $requested
        if (-not $found) { throw "CMake not found: $requested" }
        return $found
    }
    $portable = Join-Path $amwcRoot ('.deps/tooling/cmake-' + $Lock.toolchain.cmakeTested + '-windows-x86_64/bin/cmake.exe')
    foreach ($candidate in @($portable, 'cmake.exe')) {
        $found = Resolve-Executable $candidate
        if ($found) { return $found }
    }
    $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio/Installer/vswhere.exe'
    if (Test-Path -LiteralPath $vswhere) {
        $vsPath = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
        if ($LASTEXITCODE -eq 0 -and $vsPath) {
            $found = Resolve-Executable (Join-Path $vsPath 'Common7/IDE/CommonExtensions/Microsoft/CMake/CMake/bin/cmake.exe')
            if ($found) { return $found }
        }
    }
    return Restore-CMake $Lock
}

function Find-Python($Lock) {
    $requested = $Python
    if (-not $requested) { $requested = $env:AMWC_PYTHON }
    $candidates = @()
    if ($requested) {
        $candidates = @($requested)
    } else {
        $candidates = @((Join-Path $amwcRoot '.venv/Scripts/python.exe'),
                        (Join-Path $amwcRoot '.deps/tooling/python/python.exe'), 'py.exe', 'python.exe', 'python3.exe')
        $localPython = Join-Path $env:LOCALAPPDATA 'Programs/Python'
        if (Test-Path -LiteralPath $localPython) {
            $candidates += @(Get-ChildItem -LiteralPath $localPython -Directory | Sort-Object Name -Descending |
                ForEach-Object { Join-Path $_.FullName 'python.exe' })
        }
    }
    foreach ($candidate in $candidates) {
        $found = Resolve-Executable $candidate
        if (-not $found -or $found -match '[\\/]WindowsApps[\\/]') { continue }
        $prefix = @()
        if ((Split-Path -Leaf $found) -ieq 'py.exe') { $prefix = @('-3') }
        $pythonVersion = & $found @prefix -c "import sys; print('.'.join(map(str, sys.version_info[:3])))"
        if ($LASTEXITCODE -eq 0 -and $pythonVersion -match '^\d+\.\d+\.\d+$' -and
            [version]$pythonVersion -ge [version]$Lock.toolchain.pythonMinimum) {
            return @{ Exe = $found; Prefix = $prefix; Version = $pythonVersion }
        }
    }
    throw ('Install Python >= ' + $Lock.toolchain.pythonMinimum + ', or pass -Python C:\path\python.exe. Store aliases are not used.')
}

function Invoke-Logged([string]$Name, [string]$Executable, [string[]]$Arguments) {
    $log = Join-Path $amwcRun ($Name + '.log')
    Write-Host "`n[$Name]"
    Invoke-AmwcLoggedCommand -Executable $Executable -Arguments $Arguments -LogPath $log
    $amwcLogs.Add($log)
}

function Write-Json([string]$Path, $Value) {
    [System.IO.File]::WriteAllText($Path, (($Value | ConvertTo-Json -Depth 12) + "`n"), $amwcUtf8)
}

Push-Location $amwcRoot
try {
    $amwcConsoleState = Enter-AmwcUtf8Console
    $OutputEncoding = $amwcUtf8
    $env:PYTHONIOENCODING = 'utf-8'
    $env:PYTHONUTF8 = '1'
    $ProgressPreference = 'SilentlyContinue'
    $amwcLock = Get-Content -LiteralPath 'dependency-lock.json' -Raw -Encoding UTF8 | ConvertFrom-Json
    New-Item -ItemType Directory -Path 'build' -Force | Out-Null
    try {
        $amwcBuildLock = [System.IO.File]::Open((Join-Path $amwcRoot 'build/package.lock'),
            [System.IO.FileMode]::OpenOrCreate, [System.IO.FileAccess]::ReadWrite, [System.IO.FileShare]::None)
    } catch { throw 'Cannot acquire build/package.lock. Close another packaging run, or check file permissions.' }
    $amwcRunId = [DateTime]::UtcNow.ToString('yyyyMMdd-HHmmssZ') + '-' + [Guid]::NewGuid().ToString('N').Substring(0, 8)
    $amwcRun = Join-Path $amwcRoot ('validation/runs/package-' + $amwcRunId)
    $amwcStage = Join-Path $amwcRoot ('build/stage/package-' + $amwcRunId)
    New-Item -ItemType Directory -Path $amwcRun | Out-Null
    Write-Host "Project: $amwcRoot"
    $amwcVersion = if ($ReleaseVersion) { $ReleaseVersion } else { $amwcLock.plugin.version }
    Write-Host ("Release channel: " + $amwcChannel + "; plugin version: " + $amwcVersion)
    Write-Host "Logs: $amwcRun"
    $amwcVs = Assert-Toolchain $amwcLock
    if ($ResultPath) {
        if (-not [IO.Path]::IsPathRooted($ResultPath)) { $ResultPath = Join-Path $amwcRoot $ResultPath }
        $ResultPath = [IO.Path]::GetFullPath($ResultPath)
        $boundary = [IO.Path]::GetFullPath($amwcRoot).TrimEnd('\') + '\'
        if (-not $ResultPath.StartsWith($boundary, [StringComparison]::OrdinalIgnoreCase) -or (Test-Path -LiteralPath $ResultPath)) {
            throw 'ResultPath must be a new file inside this workspace.'
        }
    }
    $amwcPowerShell = Get-AmwcPowerShell
    $amwcHostName = if ($PSVersionTable.PSEdition -eq 'Core') { 'pwsh.exe' } else { 'powershell.exe' }
    $amwcHostPath = Join-Path $PSHOME $amwcHostName
    Write-Host ("PowerShell: " + $PSVersionTable.PSVersion + "; host: " + $amwcHostPath)
    $amwcPy = Find-Python $amwcLock
    $amwcCmake = Find-CMake $amwcLock
    $amwcCtest = Join-Path (Split-Path -Parent $amwcCmake) 'ctest.exe'
    if (-not (Test-Path -LiteralPath $amwcCtest -PathType Leaf)) { throw 'ctest.exe must be installed beside cmake.exe.' }
    $amwcCmakeVersion = & $amwcCmake --version
    if ($LASTEXITCODE -ne 0 -or $amwcCmakeVersion[0] -notmatch '^cmake version (\d+\.\d+\.\d+)' -or
        [version]$Matches[1] -lt [version]$amwcLock.toolchain.cmakeMinimum) { throw 'CMake is older than the dependency manifest requires.' }
    if ($PinnedCMake -and [version]$Matches[1] -ne [version]$amwcLock.toolchain.cmakeTested) { throw 'Pinned CMake version differs from dependency-lock.json.' }
    Write-Json (Join-Path $amwcRun 'tools.json') ([ordered]@{
        cmake = $amwcCmake; cmakeVersion = $amwcCmakeVersion[0]
        python = $amwcPy.Exe; pythonVersion = $amwcPy.Version
        powershell = $amwcHostPath; powershellVersion = $PSVersionTable.PSVersion.ToString()
        childPowerShell = $amwcPowerShell
        generator = $amwcLock.toolchain.generator; windowsSdk = $amwcLock.toolchain.windowsSdk
    })
    $amwcLogs.Add((Join-Path $amwcRun 'tools.json'))
    $amwcSdk = Join-Path (Join-Path $amwcRoot $amwcLock.obs.sdkDirectory) $amwcLock.obs.tag
    $amwcSdkConfig = Join-Path $amwcSdk 'cmake/libobsConfig.cmake'
    $amwcSdkImport = Join-Path $amwcSdk 'lib/obs.lib'
    $amwcHeader = Join-Path $amwcRoot ('.deps/obs/obs-studio-' + $amwcLock.obs.tag + '-sources/libobs-winrt/winrt-capture.h')
    if (-not (Test-Path -LiteralPath $amwcSdkConfig) -or -not (Test-Path -LiteralPath $amwcSdkImport) -or
        -not (Test-Path -LiteralPath $amwcHeader)) {
        Invoke-Logged 'prepare-sdk' $amwcPowerShell @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File',
            (Join-Path $PSScriptRoot 'prepare-sdk.ps1'), '-CMake', $amwcCmake)
    }
    Invoke-Logged 'configure' $amwcCmake @('--preset', 'windows-tests', '-G', $amwcLock.toolchain.generator,
        '-DAMWC_BUILD_PLUGIN=ON', '-DAMWC_BUILD_OBS_PROBE=ON', '-DBUILD_TESTING=ON', '-DENABLE_QT=OFF', '-DENABLE_FRONTEND_API=OFF',
        ('-DAMWC_RELEASE_CHANNEL=' + $amwcChannel), ('-DAMWC_RELEASE_VERSION:STRING=' + $ReleaseVersion))
    Invoke-Logged 'build' $amwcCmake @('--build', '--preset', 'windows-tests', '--parallel', "$Jobs")
    $amwcJUnit = Join-Path $amwcRun 'ctest.xml'
    Invoke-Logged 'ctest' $amwcCtest @('--preset', 'windows-tests', '--output-junit', $amwcJUnit)
    [xml]$amwcTestResult = Get-Content -LiteralPath $amwcJUnit -Raw -Encoding UTF8
    if ([int]$amwcTestResult.testsuite.tests -lt 1 -or [int]$amwcTestResult.testsuite.failures -ne 0 -or
        [int]$amwcTestResult.testsuite.errors -ne 0 -or [int]$amwcTestResult.testsuite.disabled -ne 0) {
        throw 'CTest did not complete all enabled tests successfully.'
    }
    $amwcLogs.Add($amwcJUnit)
    Invoke-Logged 'package-tests' $amwcPy.Exe ($amwcPy.Prefix + @('tests/package-tests.py'))
    Invoke-Logged 'ci-release-tests' $amwcPy.Exe ($amwcPy.Prefix + @('tests/ci-release-tests.py'))
    Invoke-Logged 'obs-runtime-tests' $amwcPy.Exe ($amwcPy.Prefix + @('tests/obs-runtime-tests.py'))
    $amwcVcVersion = (Get-Content -LiteralPath (Join-Path $amwcVs 'VC/Auxiliary/Build/Microsoft.VCToolsVersion.default.txt') -Raw).Trim()
    $amwcDumpbin = Join-Path $amwcVs ('VC/Tools/MSVC/' + $amwcVcVersion + '/bin/Hostx64/x64/dumpbin.exe')
    $amwcAudit = Join-Path $amwcRun 'static'
    Invoke-Logged 'static-audit' $amwcPy.Exe ($amwcPy.Prefix + @('tools/audit-audio-static.py', '--dumpbin', $amwcDumpbin, '--output-dir', $amwcAudit))
    $amwcLogs.Add((Join-Path $amwcAudit 'static-audit.json'))
    $amwcLogs.Add((Join-Path $amwcAudit 'dll-imports.txt'))
    Invoke-Logged 'install-stage' $amwcCmake @('--install', 'build/windows', '--config', 'Release', '--prefix', $amwcStage)
    $amwcBuild = Get-Content -LiteralPath 'build/windows/generated/build-info.json' -Raw -Encoding UTF8 | ConvertFrom-Json
    if ($amwcBuild.releaseChannel -cne $amwcChannel -or $amwcBuild.pluginVersion -cne $amwcVersion) {
        throw 'Built plugin version/channel differs from requested release settings.'
    }
    $amwcDllHash = Get-AmwcSha256 (Join-Path $amwcRoot 'build/windows/Release/app-multiwindow-capture.dll')
    $amwcEvidenceFiles = @($amwcLogs | ForEach-Object {
        [ordered]@{ path = $_.Substring($amwcRoot.Length + 1).Replace('\', '/')
            sha256 = Get-AmwcSha256 $_ }
    })
    $amwcChecks = Join-Path $amwcRun 'build-checks.json'
    Write-Json $amwcChecks ([ordered]@{
        buildId = $amwcBuild.buildId; pluginVersion = $amwcBuild.pluginVersion; releaseChannel = $amwcChannel
        sourceSha256 = $amwcBuild.sourceSha256; pluginSha256 = $amwcDllHash
        validation = [ordered]@{ configure = 'passed'; compile = 'passed'; ctest = 'passed'; packagingTests = 'passed'
            ctestCount = [int]$amwcTestResult.testsuite.tests; staticAudit = 'passed'; ciReleaseTests = 'passed'; runtimeTests = 'not-run' }
        evidenceFiles = $amwcEvidenceFiles
    })
    $amwcOutput = Join-Path $amwcRoot ('dist/' + $amwcBuild.buildId + '-' + $amwcBuild.sourceSha256.Substring(0, 12) + '-' + $amwcRunId)
    $amwcArguments = $amwcPy.Prefix + @('tools/package-release.py', '--stage', $amwcStage, '--checks', $amwcChecks, '--output', $amwcOutput, '--release-channel', $amwcChannel)
    if ($ReleaseVersion) { $amwcArguments += @('--release-version', $ReleaseVersion) }
    if ($Evidence) { $amwcArguments += @('--evidence', (Resolve-Path -LiteralPath $Evidence).Path) }
    Invoke-Logged 'package-preflight' $amwcPy.Exe ($amwcArguments + @('--check-only'))
    Invoke-Logged 'package' $amwcPy.Exe $amwcArguments
    if ($ResultPath) {
        New-Item -ItemType Directory -Path (Split-Path -Parent $ResultPath) -Force | Out-Null
        Write-Json $ResultPath ([ordered]@{outputDirectory=$amwcOutput; checks=$amwcChecks; build=$amwcBuild})
    }
    Write-Host "`nCompleted: $amwcOutput"
    if ($amwcChannel -eq 'stable') {
        Write-Host 'Includes the Windows install ZIP, standalone plugin DLL and SHA256SUMS.txt.'
    } else {
        Write-Host 'Includes the Windows install, source and validation ZIPs, development manifest, notices and checksums.'
    }
    Write-Host 'Build checks passed. No OBS capture or recording was performed by this script.'
    $amwcExitCode = 0
} catch {
    Write-Host ("`nPackaging failed: " + $_.Exception.Message) -ForegroundColor Red
    Write-Host 'Existing distributions and the installed OBS were not changed. Inspect the run logs above.'
} finally {
    if ($amwcBuildLock) { $amwcBuildLock.Dispose() }
    $env:PYTHONIOENCODING = $amwcSavedEncoding
    $env:PYTHONUTF8 = $amwcSavedUtf8
    $ProgressPreference = $amwcSavedProgress
    Pop-Location
    try { if (-not $NoPause) { [void](Read-Host 'Press Enter to close') } }
    finally {
        $OutputEncoding = $amwcSavedOutputEncoding
        Exit-AmwcUtf8Console $amwcConsoleState
    }
}
exit $amwcExitCode
