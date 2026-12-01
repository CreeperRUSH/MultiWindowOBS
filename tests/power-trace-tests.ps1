# SPDX-License-Identifier: GPL-2.0-or-later
#Requires -Version 7.0
# SDK compilation and offline decoder tests; never starts a recording.
param([string]$TraceProcessorRoot='')
$ErrorActionPreference='Stop'
$root=Split-Path -Parent $PSScriptRoot
$lock=Get-Content -LiteralPath (Join-Path $root 'dependency-lock.json') -Raw | ConvertFrom-Json
$version=$lock.analysis.traceProcessor.version
if(-not $TraceProcessorRoot){$TraceProcessorRoot=Join-Path $root ('.deps/tooling/traceprocessor-'+$version)}
$references=@()
foreach($part in @('Processing','Metadata','Processes','Cpu')) {
    $path=Join-Path $TraceProcessorRoot ('microsoft.windows.eventtracing.'+$part.ToLowerInvariant()+'.'+$version+'/lib/netstandard2.0/Microsoft.Windows.EventTracing.'+$part+'.dll')
    [Reflection.Assembly]::LoadFrom($path) | Out-Null
    $references+=$path
}
$references+=@(Get-ChildItem -LiteralPath (Join-Path $PSHOME 'ref') -Filter '*.dll' | Select-Object -ExpandProperty FullName)
Add-Type -Path (Join-Path $root 'tools/PowerTraceVerifier.cs') -ReferencedAssemblies $references
function Assert-True($condition,[string]$message){if(-not $condition){throw $message}}

# Windows SDK layout: an eight-byte MatchId, then addresses. The top-bit-set
# kernel address must not become signed, round through JSON numbers or vanish.
$part=[PowerTraceVerifier]::DecodeStack([Convert]::FromHexString('080706050403020100563412F807FFFF3412000000000000'),64)
Assert-True ($part.MatchId -eq '0x0102030405060708') 'Stack match ID changed'
Assert-True (($part.Addresses -join ',') -eq '0xffff07f812345600,0x0000000000001234') '64-bit stack addresses lost precision or order'
$part32=[PowerTraceVerifier]::DecodeStack([Convert]::FromHexString('08070605040302017856341201000080'),32)
Assert-True (($part32.Addresses -join ',') -eq '0x12345678,0x80000001') '32-bit stack decoding failed'
$empty=[PowerTraceVerifier]::DecodeStack([byte[]]::new(8),64)
Assert-True ($empty.Addresses.Count -eq 0) 'Empty extended stack fabricated a frame'
foreach($size in @(0,7,9,15,17)) {
    $rejected=$false
    try {[PowerTraceVerifier]::DecodeStack([byte[]]::new($size),64) | Out-Null} catch {$rejected=$true}
    Assert-True $rejected ('Malformed stack was accepted: '+$size)
}
$rejected=$false
try {[PowerTraceVerifier]::DecodeStack([byte[]]::new(16),128) | Out-Null} catch {$rejected=$true}
Assert-True $rejected 'Unknown address width was accepted'
$hint=[PowerTraceVerifier+Hint]::new()
$hint.StackParts.Add([PowerTraceVerifier]::DecodeStack([byte[]]::new(16),64))
Assert-True ($hint.AddressCount -eq 0) 'A zero-only stack was treated as usable'
Assert-True ([PowerTraceVerifier]::Classify(0,0,0) -eq 'event-not-observed') 'No event was misreported as validation success'
Assert-True ([PowerTraceVerifier]::Classify(2,0,0) -eq 'event-observed-no-inline-stack') 'Missing stacks were hidden'
Assert-True ([PowerTraceVerifier]::Classify(2,1,0) -eq 'partial-stack-coverage') 'Partial stack coverage passed'
Assert-True ([PowerTraceVerifier]::Classify(2,2,1) -eq 'malformed-stack-data') 'Malformed stack was hidden by another valid part'
Assert-True ([PowerTraceVerifier]::Classify(2,2,0) -eq 'stack-addresses-observed') 'Valid stack coverage was rejected'
$roundTrip=$part | ConvertTo-Json -Depth 5 | ConvertFrom-Json
Assert-True ($roundTrip.Addresses[0] -eq '0xffff07f812345600') 'JSON changed a kernel address'
Write-Output 'Offline power trace tests passed: SDK compilation, 32/64-bit stacks, match IDs, malformed and empty stacks, evidence states, JSON precision.'

Add-Type -Path (Join-Path $root 'tools/PlatformTraceInspector.cs') -ReferencedAssemblies $references
$text=[PlatformTraceInspector]::DecodeText([Text.Encoding]::Unicode.GetBytes("policy=thermal; limit=25"+[char]0))
Assert-True ($text -eq 'policy=thermal; limit=25') 'Platform string payload changed'
foreach($hex in @('', '00', '4100', '000041000000', '00D80000')) {
    $rejected=$false
    try {[PlatformTraceInspector]::DecodeText([Convert]::FromHexString($hex)) | Out-Null} catch {$rejected=$true}
    Assert-True $rejected ('Malformed platform payload accepted: '+$hex)
}
Assert-True ([PlatformTraceInspector]::Classify(0,0,0,$false) -eq 'no-platform-events-observed') 'No platform events reported as success'
Assert-True ([PlatformTraceInspector]::Classify(1,0,0,$false) -eq 'events-without-verified-string-schema') 'Unknown schema reported as decoded text'
Assert-True ([PlatformTraceInspector]::Classify(1,1,0,$true) -eq 'incomplete-export-or-event-loss') 'Truncated evidence reported as complete'
Assert-True ([PlatformTraceInspector]::Classify(1,1,0,$false) -eq 'text-events-observed-review-content') 'Text observation misclassified'
Write-Output 'Platform trace tests passed: SDK compilation, exact string schema, malformed payloads and honest evidence states.'
