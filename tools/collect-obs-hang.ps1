# Manual, local-only diagnostic. Run at the first frozen image, before closing OBS.
param([ValidateRange(0,2147483647)][int]$ProcessId=0,[string]$OutputDirectory='')
$ErrorActionPreference='Stop'
$amwcRoot=Split-Path -Parent $PSScriptRoot
$amwcExe=Join-Path $amwcRoot 'build/windows/Release/amwc-hang-dump.exe'
if(-not (Test-Path -LiteralPath $amwcExe)) { throw 'Build the amwc-hang-dump target before collecting evidence.' }
if($ProcessId) {
    $amwcProcess=Get-Process -Id $ProcessId
    if($amwcProcess.ProcessName -ne 'obs64') { throw 'The selected process is not obs64.exe.' }
} else {
    $amwcCandidates=@(Get-Process -Name obs64 -ErrorAction SilentlyContinue)
    if($amwcCandidates.Count -ne 1) { throw 'Expected one OBS process. Use -ProcessId when several copies are running.' }
    $amwcProcess=$amwcCandidates[0]
}
if(-not $OutputDirectory) {
    $amwcParent=Join-Path $amwcRoot 'validation/runs'
    New-Item -ItemType Directory -Path $amwcParent -Force | Out-Null
    $OutputDirectory=Join-Path $amwcParent ('hang-dump-'+(Get-Date -Format 'yyyyMMdd-HHmmss-fff')+'-'+$amwcProcess.Id)
}
$amwcOutput=[IO.Path]::GetFullPath($OutputDirectory)
Write-Output "Capturing OBS PID $($amwcProcess.Id) to $amwcOutput"
Write-Output 'Dumps remain local and can contain private data. OBS may pause briefly while each dump is written.'
& $amwcExe ([string]$amwcProcess.Id) $amwcOutput
if($LASTEXITCODE -ne 0) { throw "Collection incomplete. Keep any files already saved in $amwcOutput." }
# Use .NET directly: Get-FileHash may be unavailable in legacy PowerShell hosts.
$amwcHashes=@(Get-ChildItem -LiteralPath $amwcOutput -Filter '*.dmp' | ForEach-Object {
    $amwcFile=$_.FullName
    $amwcHash=[Security.Cryptography.SHA256]::Create()
    $amwcStream=$null
    try {
        $amwcStream=[IO.File]::OpenRead($amwcFile)
        [pscustomobject]@{Path=$amwcFile;Hash=[BitConverter]::ToString($amwcHash.ComputeHash($amwcStream)).Replace('-','').ToLowerInvariant()}
    } finally {
        if($amwcStream){$amwcStream.Dispose()}
        $amwcHash.Dispose()
    }
})
$amwcHashes | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $amwcOutput 'dump-hashes.json') -Encoding utf8
Write-Output 'Collection complete. Capture again if closing OBS subsequently hangs; use a new output directory.'
