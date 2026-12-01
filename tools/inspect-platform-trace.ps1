# SPDX-License-Identifier: GPL-2.0-or-later
#Requires -Version 7.0
[CmdletBinding()]
param([Parameter(Mandatory)][string]$Trace,[string]$OutputDirectory='',[string]$ProviderMetadata='',[string]$TraceProcessorRoot='')
$ErrorActionPreference='Stop'
if(-not [Environment]::Is64BitProcess){throw 'Use PowerShell 7 x64.'}
$amwcRoot=Split-Path -Parent $PSScriptRoot
. (Join-Path $PSScriptRoot 'platform-diagnostics.ps1')
$lock=Get-Content -LiteralPath (Join-Path $amwcRoot 'dependency-lock.json') -Raw | ConvertFrom-Json
$version=$lock.analysis.traceProcessor.version;$toolkitVersion=$lock.analysis.traceProcessor.toolkitVersion
if(-not $TraceProcessorRoot){$TraceProcessorRoot=Join-Path $amwcRoot ('.deps/tooling/traceprocessor-'+$version)}
$references=@()
foreach($part in @('Processing','Metadata')) {
    $path=Join-Path $TraceProcessorRoot ('microsoft.windows.eventtracing.'+$part.ToLowerInvariant()+'.'+$version+'/lib/netstandard2.0/Microsoft.Windows.EventTracing.'+$part+'.dll')
    if(-not(Test-Path -LiteralPath $path)){throw ('Missing optional Microsoft TraceProcessor SDK: '+$path+'. See docs/diagnostics.md.')}
    [Reflection.Assembly]::LoadFrom($path) | Out-Null;$references+=$path
}
$toolkit=Join-Path $TraceProcessorRoot ('microsoft.windows.eventtracing.processing.toolkit.'+$toolkitVersion+'/build/x64/wpt')
$catalog=Join-Path $TraceProcessorRoot ('microsoft.windows.eventtracing.processing.toolkit.'+$toolkitVersion+'/build/any/wpt/Catalog')
if(-not(Test-Path -LiteralPath $toolkit) -or -not(Test-Path -LiteralPath $catalog)){throw 'TraceProcessor toolkit/catalog missing.'}
$references+=@(Get-ChildItem -LiteralPath (Join-Path $PSHOME 'ref') -Filter '*.dll' | Select-Object -ExpandProperty FullName)
Add-Type -Path (Join-Path $PSScriptRoot 'PlatformTraceInspector.cs') -ReferencedAssemblies $references
$Trace=(Resolve-Path -LiteralPath $Trace).Path
if(-not $ProviderMetadata){$ProviderMetadata=Join-Path (Split-Path -Parent $Trace) 'platform-providers.json'}
$metadata=@()
if(Test-Path -LiteralPath $ProviderMetadata){$metadata=@(Get-Content -LiteralPath $ProviderMetadata -Raw | ConvertFrom-Json)}
$providers=@(foreach($definition in Get-PlatformProviderDefinitions) {
    $provider=New-Object PlatformTraceInspector+Provider
    $provider.Name=$definition.Name;$provider.Id=$definition.Id
    $record=@($metadata | Where-Object {$_.id -eq $definition.Id -and $_.name -eq $definition.Name})
    if($record.Count -eq 1) {
        $provider.Requested=[bool]$record[0].available
        $event=@($record[0].events | Where-Object {$_.id -eq 0 -and $_.version -eq 0})
        if($event.Count -eq 1) {
            $template=[xml]$event[0].template
            $fields=@($template.DocumentElement.ChildNodes | Where-Object {$_.NodeType -eq 'Element'})
            $provider.StringSchemaVerified=$fields.Count -eq 1 -and $fields[0].LocalName -eq 'data' -and $fields[0].GetAttribute('inType') -eq 'win:UnicodeString' -and
                -not $fields[0].HasAttribute('count') -and -not $fields[0].HasAttribute('length')
        }
    }
    $provider
})
if(-not $OutputDirectory){$OutputDirectory=Join-Path (Split-Path -Parent $Trace) ('platform-check-'+(Get-Date -Format 'yyyyMMdd-HHmmss-fff'))}
if(Test-Path -LiteralPath $OutputDirectory){throw 'Use a new output directory.'}
New-Item -ItemType Directory -Path $OutputDirectory | Out-Null
$process=[Diagnostics.Process]::GetCurrentProcess();$previousPriority=$process.PriorityClass
try {
    $process.PriorityClass=[Diagnostics.ProcessPriorityClass]::BelowNormal
    $result=[PlatformTraceInspector]::Run($Trace,$toolkit,$catalog,(Join-Path $OutputDirectory 'platform-events.csv'),$providers)
    $result | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath (Join-Path $OutputDirectory 'result.json') -Encoding UTF8
    [ordered]@{trace=$Trace;sha256=(Get-FileHash -LiteralPath $Trace).Hash;schemaPath=$ProviderMetadata;
        schemaSha256=if(Test-Path -LiteralPath $ProviderMetadata){(Get-FileHash -LiteralPath $ProviderMetadata).Hash}else{$null};
        sdk=$version;toolkit=$toolkitVersion;offline=$true;analyzedUtc=[DateTime]::UtcNow.ToString('o')} |
        ConvertTo-Json | Set-Content -LiteralPath (Join-Path $OutputDirectory 'input.json') -Encoding UTF8
    Write-Output ('Platform event status: '+$result.Status)
    foreach($provider in $result.Providers){Write-Output ($provider.Name+': '+$provider.Count+' events; '+$provider.TextEvents+' decoded text events')}
    Write-Output ('Saved: '+[IO.Path]::GetFullPath($OutputDirectory))
} finally {$process.PriorityClass=$previousPriority;$process.Dispose()}
exit $result.ExitCode
