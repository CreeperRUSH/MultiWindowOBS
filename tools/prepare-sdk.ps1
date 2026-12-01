# Development only. Uses the official source/CMake Development installation.
# Does not inspect installed DLL exports or modify an OBS installation.
param([string]$CMake = 'cmake', [string]$WindowsSdk = '')
. (Join-Path $PSScriptRoot 'console-output.ps1')
$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'
function Get-AmwcSha256([string]$Path) {
    $stream = [System.IO.File]::OpenRead($Path)
    $algorithm = [System.Security.Cryptography.SHA256]::Create()
    try { return [System.BitConverter]::ToString($algorithm.ComputeHash($stream)).Replace('-', '').ToLowerInvariant() }
    finally { $algorithm.Dispose(); $stream.Dispose() }
}

$amwcConsoleState = $null
$amwcSavedOutputEncoding = $OutputEncoding
try {
    $amwcConsoleState = Enter-AmwcUtf8Console
    $OutputEncoding = New-Object System.Text.UTF8Encoding($false)
    $amwcRoot = Split-Path -Parent $PSScriptRoot
    $amwcLock = Get-Content -LiteralPath (Join-Path $amwcRoot 'dependency-lock.json') -Raw -Encoding UTF8 | ConvertFrom-Json
    $amwcTag = $amwcLock.obs.tag
    if (-not $WindowsSdk) { $WindowsSdk = $amwcLock.toolchain.windowsSdk }
    $amwcWork = Join-Path $amwcRoot '.deps/obs' 
    $amwcArchive = Join-Path $amwcWork ('OBS-Studio-'+$amwcTag+'-Sources.tar.gz')
    $amwcSource = Join-Path $amwcWork ('obs-studio-'+$amwcTag+'-sources')
    $amwcBuild = Join-Path $amwcRoot ('build/obs-sdk/' + $amwcTag)
    $amwcSdk = Join-Path (Join-Path $amwcRoot $amwcLock.obs.sdkDirectory) $amwcTag
    $amwcExpectedHash = $amwcLock.obs.sourceArchiveSha256
    New-Item -ItemType Directory -Path $amwcWork -Force | Out-Null
    if (-not (Test-Path -LiteralPath $amwcArchive)) {
        $amwcPartial = $amwcArchive + '.' + [Guid]::NewGuid().ToString('N') + '.partial'
        Invoke-WebRequest -UseBasicParsing -Uri ($amwcLock.obs.repository+'/releases/download/'+$amwcTag+'/OBS-Studio-'+$amwcTag+'-Sources.tar.gz') -OutFile $amwcPartial
        if ((Get-AmwcSha256 $amwcPartial) -ne $amwcExpectedHash) { throw 'Downloaded OBS source checksum mismatch' }
        [System.IO.File]::Move($amwcPartial, $amwcArchive)
    }
    if ((Get-AmwcSha256 $amwcArchive) -ne $amwcExpectedHash) { throw 'OBS source checksum mismatch' }
    if (-not (Test-Path -LiteralPath (Join-Path $amwcSource 'CMakeLists.txt'))) {
        Push-Location $amwcWork
        try { & $CMake -E tar xf $amwcArchive; if ($LASTEXITCODE) { throw 'Source extraction failed' } }
        finally { Pop-Location }
    }
    & $CMake -S $amwcSource -B $amwcBuild -G $amwcLock.toolchain.generator -A x64 "-DCMAKE_SYSTEM_VERSION=$WindowsSdk" "-DOBS_VERSION_OVERRIDE=$amwcTag" '-DENABLE_PLUGINS=OFF' '-DENABLE_FRONTEND=OFF' '-DENABLE_SCRIPTING=OFF' '-DENABLE_BROWSER=OFF'
    if ($LASTEXITCODE) { throw 'SDK configure failed' }
    # Same Development package path used by the official template. The plugin only
    # links OBS::libobs; the SDK also contains frontend files which it does not use.
    & $CMake --build $amwcBuild --config Release --target obs-frontend-api --parallel 4
    if ($LASTEXITCODE) { throw 'SDK build failed' }
    & $CMake --install $amwcBuild --component Development --config Release --prefix $amwcSdk
    if ($LASTEXITCODE) { throw 'SDK install failed' }
    $amwcManifest = [ordered]@{
        obsTag=$amwcTag; obsCommit=$amwcLock.obs.commit
        sourceArchiveSha256=$amwcExpectedHash; component='Development'; architecture='x64'
        configuration='Release'; windowsSdk=$WindowsSdk; sdkDirectory=$amwcSdk
        obsImportLibrarySha256=(Get-AmwcSha256 (Join-Path $amwcSdk 'lib/obs.lib'))
        method='Official unmodified source build and CMake installation; no DLL export reconstruction'
    }
    $amwcManifest | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $amwcSdk 'sdk-provenance.json') -Encoding utf8
    Write-Output "SDK ready: $amwcSdk"
} finally {
    $OutputEncoding = $amwcSavedOutputEncoding
    Exit-AmwcUtf8Console $amwcConsoleState
}
