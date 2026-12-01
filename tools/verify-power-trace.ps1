# SPDX-License-Identifier: GPL-2.0-or-later
#Requires -Version 7.0
# Offline only. Dependencies are optional and never loaded by the OBS plugin.
[CmdletBinding()]
param([Parameter(Mandatory)][string]$Trace,
      [string]$OutputDirectory='', [string]$TraceProcessorRoot='',
      [double]$StartSeconds=0, [double]$EndSeconds=[double]::NaN)
$ErrorActionPreference='Stop'
if(-not [Environment]::Is64BitProcess){throw 'Use PowerShell 7 x64.'}
$amwcRoot=Split-Path -Parent $PSScriptRoot
$lock=Get-Content -LiteralPath (Join-Path $amwcRoot 'dependency-lock.json') -Raw | ConvertFrom-Json
$version=$lock.analysis.traceProcessor.version
$toolkitVersion=$lock.analysis.traceProcessor.toolkitVersion
if(-not $TraceProcessorRoot){$TraceProcessorRoot=Join-Path $amwcRoot ('.deps/tooling/traceprocessor-'+$version)}
$references=@()
foreach($part in @('Processing','Metadata','Processes','Cpu')) {
    $path=Join-Path $TraceProcessorRoot ('microsoft.windows.eventtracing.'+$part.ToLowerInvariant()+'.'+$version+'/lib/netstandard2.0/Microsoft.Windows.EventTracing.'+$part+'.dll')
    if(-not(Test-Path -LiteralPath $path)){throw ('Missing optional Microsoft TraceProcessor SDK: '+$path+'. See docs/diagnostics.md.')}
    [Reflection.Assembly]::LoadFrom($path) | Out-Null
    $references+=$path
}
$toolkit=Join-Path $TraceProcessorRoot ('microsoft.windows.eventtracing.processing.toolkit.'+$toolkitVersion+'/build/x64/wpt')
$catalog=Join-Path $TraceProcessorRoot ('microsoft.windows.eventtracing.processing.toolkit.'+$toolkitVersion+'/build/any/wpt/Catalog')
if(-not(Test-Path -LiteralPath $toolkit) -or -not(Test-Path -LiteralPath $catalog)){throw 'TraceProcessor native toolkit/catalog missing.'}
$references+=@(Get-ChildItem -LiteralPath (Join-Path $PSHOME 'ref') -Filter '*.dll' | Select-Object -ExpandProperty FullName)
Add-Type -Path (Join-Path $PSScriptRoot 'PowerTraceVerifier.cs') -ReferencedAssemblies $references
$Trace=(Resolve-Path -LiteralPath $Trace).Path
if(-not $OutputDirectory){$OutputDirectory=Join-Path (Split-Path -Parent $Trace) ('stack-check-'+(Get-Date -Format 'yyyyMMdd-HHmmss-fff'))}
if(Test-Path -LiteralPath $OutputDirectory){throw 'Use a new output directory; existing evidence is never overwritten.'}
New-Item -ItemType Directory -Path $OutputDirectory | Out-Null
$process=[Diagnostics.Process]::GetCurrentProcess()
$previousPriority=$process.PriorityClass
try {
    $process.PriorityClass=[Diagnostics.ProcessPriorityClass]::BelowNormal
    $result=[PowerTraceVerifier]::Run($Trace,$toolkit,$catalog,$StartSeconds,$EndSeconds)
    $result | ConvertTo-Json -Depth 12 | Set-Content -LiteralPath (Join-Path $OutputDirectory 'result.json') -Encoding utf8
    [ordered]@{trace=$Trace;sha256=(Get-FileHash -LiteralPath $Trace -Algorithm SHA256).Hash;
        traceProcessorVersion=$version;toolkitVersion=$toolkitVersion;
        analyzedUtc=[DateTime]::UtcNow.ToString('o');offline=$true;symbolsDownloaded=$false} |
        ConvertTo-Json | Set-Content -LiteralPath (Join-Path $OutputDirectory 'input.json') -Encoding utf8
    Write-Output ('Coverage passed: '+$result.CoveragePassed+'; target events: '+$result.TargetEventsInWindow+
        '; with addresses: '+$result.EventsWithAddresses+'; status: '+$result.StackStatus)
    Write-Output ('Saved: '+[IO.Path]::GetFullPath($OutputDirectory))
} finally { $process.PriorityClass=$previousPriority; $process.Dispose() }
exit $result.ExitCode
