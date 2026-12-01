# SPDX-License-Identifier: GPL-2.0-or-later
# Exercise delayed delivery without querying live counters or touching OBS.
param([string]$OutputDirectory='')
$ErrorActionPreference='Stop'
$amwcRoot=Split-Path -Parent $PSScriptRoot
if(-not $OutputDirectory){$OutputDirectory=Join-Path $amwcRoot 'build/system-performance-tests'}
$amwcTestRun=Join-Path $OutputDirectory ([Guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $amwcTestRun -Force | Out-Null
function Assert-True($condition,[string]$message) {if(-not $condition){throw $message}}
$amwcDiscoveryRequests=New-Object 'Collections.Generic.List[string]'
function Get-Counter {
    [CmdletBinding()]
    param($Counter,$SampleInterval,$MaxSamples,[switch]$Continuous,[string]$ListSet)
    if($ListSet) {
        $amwcDiscoveryRequests.Add($ListSet)
        if($ListSet -eq 'Hyper-V Hypervisor Root Virtual Processor') {throw 'Fixture: root counters unavailable'}
        $names=if($ListSet -eq 'Processor Information') {
            'Parking Status';'% Processor Performance';'% Idle Time';'Processor Frequency';'Performance Limit Flags'
        } else { '% Total Run Time';'% Guest Run Time';'% Hypervisor Run Time' }
        return [pscustomobject]@{Paths=@($names | ForEach-Object {'\'+$ListSet+'(*)\'+$_})}
    }
    $samples=@(
        [pscustomobject]@{Path='\\test-host\Processor(_Total)\% Processor Time';Status=0;CookedValue=42.0},
        [pscustomobject]@{Path='\\test-host\Memory\Available MBytes';Status=5;CookedValue=0.0}
    )
    if($Counter -contains '\Processor Information(*)\Parking Status') {
        $samples+=@(
            [pscustomobject]@{Path='\\test-host\Processor Information(0,0)\Parking Status';Status=0;CookedValue=0.0},
            [pscustomobject]@{Path='\\test-host\Processor Information(0,0)\Processor Frequency';Status=5;CookedValue=0.0},
            [pscustomobject]@{Path='\\test-host\Hyper-V Hypervisor Logical Processor(0)\% Total Run Time';Status=0;CookedValue=81.0}
        )
    }
    [pscustomobject]@{Timestamp=[DateTime]::UtcNow.AddSeconds(-20);CounterSamples=$samples}
}
function Get-Process {
    param([int]$Id)
    [pscustomobject]@{Id=123;ProcessName='fixture';StartTime=[DateTime]::UtcNow.AddMinutes(-1);
        TotalProcessorTime=[TimeSpan]::FromSeconds(2);PrivateMemorySize64=1234;WorkingSet64=2048;HandleCount=5}
}
$amwcBefore=[DateTime]::UtcNow
& (Join-Path $amwcRoot 'tools/collect-system-performance.ps1') -Seconds 1 -Interval 1 -OutputDirectory (Join-Path $amwcTestRun 'samples') | Out-Null
$amwcAfter=[DateTime]::UtcNow
$amwcSampleDir=Join-Path $amwcTestRun 'samples'
$manifest=Get-Content -LiteralPath (Join-Path $amwcSampleDir 'session.json') -Raw | ConvertFrom-Json
$row=Get-Content -LiteralPath (Join-Path $amwcSampleDir 'samples-0.jsonl') -Raw | ConvertFrom-Json
$done=Get-Content -LiteralPath (Join-Path $amwcSampleDir 'completed.json') -Raw | ConvertFrom-Json
Assert-True ($manifest.interval -eq 1 -and $manifest.seconds -eq 1 -and $manifest.collectorPid -eq $PID) 'Session metadata does not identify the sample settings and collector'
$provider=([DateTime]$row.utc).ToUniversalTime()
$received=([DateTime]$row.receivedUtc).ToUniversalTime()
Assert-True ($received -ge $amwcBefore -and $received -le $amwcAfter) 'Delivery timestamp is not actual receipt time'
Assert-True (($received-$provider).TotalSeconds -ge 19) 'Provider timestamp was replaced with receipt time'
Assert-True ($row.deliveryDelayMs -ge 19000) 'Delayed delivery was hidden'
Assert-True ($row.timing.delayedOrDiscontinuous -and $row.timing.flags -contains 'late-delivery') 'Late sample was not explicitly flagged'
$timingErrors=$null;$timingTokens=$null
$timingAst=[Management.Automation.Language.Parser]::ParseFile((Join-Path $amwcRoot 'tools/collect-system-performance.ps1'),[ref]$timingTokens,[ref]$timingErrors)
$timingFunction=$timingAst.Find({param($node) $node -is [Management.Automation.Language.FunctionDefinitionAst] -and $node.Name -eq 'Get-SampleTiming'},$false)
. ([scriptblock]::Create($timingFunction.Extent.Text))
$fixtureTime=[DateTime]'2026-10-28T00:00:00Z'
$previous=[pscustomobject]@{ProviderUtc=$fixtureTime;ReceivedUtc=$fixtureTime.AddMilliseconds(10);Elapsed=10.0}
$normal=Get-SampleTiming $fixtureTime.AddSeconds(1) $fixtureTime.AddSeconds(1.01) 11.0 $previous 1
Assert-True (-not $normal.delayedOrDiscontinuous -and $normal.flags.Count -eq 0) 'Regular sample falsely marked as late'
$gap=Get-SampleTiming $fixtureTime.AddSeconds(20) $fixtureTime.AddSeconds(34.01) 44.0 $previous 1
foreach($flag in @('late-delivery','provider-gap','delivery-gap')){Assert-True ($gap.flags -contains $flag) ('Missing timing flag '+$flag)}
$jump=Get-SampleTiming $fixtureTime.AddSeconds(5) $fixtureTime.AddSeconds(5.01) 11.0 $previous 1
Assert-True ($jump.flags -contains 'wall-clock-discontinuity') 'Wall clock jump mistaken for a monotonic sampling delay'
$future=Get-SampleTiming $fixtureTime.AddSeconds(20) $fixtureTime 11.0 $previous 1
Assert-True ($future.flags -contains 'future-provider-time') 'Future timestamp accepted as timely'
$backward=Get-SampleTiming $fixtureTime.AddSeconds(-1) $fixtureTime.AddSeconds(1) 11.0 $previous 1
Assert-True ($backward.flags -contains 'non-monotonic-time') 'Backward provider timestamp accepted'
Assert-True ($row.elapsed -ge 0 -and $row.elapsed -le $done.elapsed) 'Delivery elapsed time is not monotonic'
Assert-True (([DateTime]$row.processSnapshotStartedUtc).ToUniversalTime() -ge $received) 'Process snapshot was backdated'
Assert-True (([DateTime]$row.processSnapshotCompletedUtc) -ge ([DateTime]$row.processSnapshotStartedUtc)) 'Process snapshot completion missing'
Assert-True ($row.processSnapshotCompletedElapsed -ge $row.elapsed) 'Process snapshot monotonic clock missing'
Assert-True ($row.values.'\processor(_total)\% processor time' -eq 42) 'Counter value changed'
Assert-True ($row.invalid.'\memory\available mbytes' -eq '5') 'Invalid counter status was lost'
Assert-True ($done.samples -eq 1 -and -not $done.error) 'Collector did not shut down normally'
& (Join-Path $amwcRoot 'tools/collect-system-performance.ps1') -Seconds 1 -Interval 1 -SkipGpuCounters -OutputDirectory (Join-Path $amwcTestRun 'no-gpu') | Out-Null
$light=Get-Content -LiteralPath (Join-Path $amwcTestRun 'no-gpu/session.json') -Raw | ConvertFrom-Json
Assert-True (-not $light.gpuCounters) 'GPU counter opt-out was not recorded'
Assert-True (@($light.counters | Where-Object {$_ -like '\GPU *'}).Count -eq 0) 'GPU providers are still queried after opt-out'
Assert-True (@($light.counters | Where-Object {$_ -like '\Processor*'}).Count -gt 0) 'CPU counters were removed with GPU providers'
Assert-True (-not $light.schedulingCounters -and $amwcDiscoveryRequests.Count -eq 0) 'Default collection queried optional scheduling providers'
& (Join-Path $amwcRoot 'tools/collect-system-performance.ps1') -Seconds 1 -Interval 1 -SkipGpuCounters -SchedulingCounters -OutputDirectory (Join-Path $amwcTestRun 'scheduling') | Out-Null
$power=Get-Content -LiteralPath (Join-Path $amwcTestRun 'scheduling/session.json') -Raw | ConvertFrom-Json
$powerRow=Get-Content -LiteralPath (Join-Path $amwcTestRun 'scheduling/samples-0.jsonl') -Raw | ConvertFrom-Json
Assert-True ($power.schedulingCounters -and $amwcDiscoveryRequests.Count -eq 3) 'Optional sets must be discovered once per session'
Assert-True ($power.counters -contains '\Processor Information(*)\Parking Status') 'Parking counter was not selected'
Assert-True ($power.counters -notcontains '\Processor Information(_Total)\% Processor Performance') 'Wildcard performance counter was queried twice'
Assert-True ($power.counters -notcontains '\Processor Information(*)\% Performance Limit') 'Unsupported counter was queried'
Assert-True (@($power.counters | Where-Object {$_ -like '\Hyper-V Hypervisor Root*'}).Count -eq 0) 'Missing Hyper-V set was still queried'
$rootAvailability=@($power.schedulingCounterAvailability | Where-Object {$_.set -eq 'Hyper-V Hypervisor Root Virtual Processor'})[0]
Assert-True ($rootAvailability.missing.Count -eq 3 -and $rootAvailability.error) 'Missing provider was not recorded'
Assert-True ($null -ne $powerRow.values.'\processor information(0,0)\parking status' -and $powerRow.values.'\processor information(0,0)\parking status' -eq 0) 'Valid zero parking state was removed'
Assert-True ($powerRow.invalid.'\processor information(0,0)\processor frequency' -eq '5') 'Invalid frequency was not distinguished from zero'
Assert-True ($null -eq $powerRow.values.'\processor information(0,0)\processor frequency') 'Invalid frequency was reported as zero'
Assert-True ($powerRow.values.'\hyper-v hypervisor logical processor(0)\% total run time' -eq 81) 'Hyper-V runtime value changed'
# A save-only power provider was the original evidence gap. Validate runtime
# capture and the actual WPR parser without starting a system recording.
$profilePath=Join-Path $amwcRoot 'tools/scheduling-power.wprp'
$profile=[xml](Get-Content -LiteralPath $profilePath -Raw)
$processorProvider=$profile.SelectSingleNode('//EventProvider[@Name="Microsoft-Windows-Kernel-Processor-Power"]')
Assert-True ($processorProvider.GetAttribute('CaptureStateOnly') -ne 'true') 'Processor power events only collected at start/save'
$processorMask=[Convert]::ToUInt64(($processorProvider.Keywords.Keyword.Value -replace '^0x',''),16)
# Diag includes ParkCore/UnparkCore and thermal/parking limits; Algorithm and
# Profiles retain parking-selection and policy changes. Per-CPU Perf transitions
# drowned out these events in the actual 30-second preflight trace.
Assert-True (($processorMask -band 0x62) -eq 0x62) 'Parking, thermal or policy events were removed'
Assert-True (($processorMask -band 0x1) -eq 0) 'High-frequency CPU performance transitions flood the power ring'
$kernelProvider=$profile.SelectSingleNode('//EventProvider[@Name="Microsoft-Windows-Kernel-Power"]')
Assert-True ($kernelProvider.GetAttribute('CaptureStateOnly') -ne 'true') 'Kernel power changes must be recorded during the session'
Assert-True ($null -ne $kernelProvider.Keywords) 'Unbounded kernel power keywords flood the event ring'
$kernelMask=[Convert]::ToUInt64(($kernelProvider.Keywords.Keyword.Value -replace '^0x',''),16)
Assert-True (($kernelMask -band 0xca3) -eq 0xca3) 'Thermal, power-setting or light diagnostic events were removed'
Assert-True (($kernelMask -band 0x411c) -eq 0) 'Timer, device or verbose kernel power traffic was enabled'
foreach($name in @('Microsoft-Windows-Kernel-Processor-Power','Microsoft-Windows-Kernel-Power')) {
    $provider=$profile.SelectSingleNode('//EventProvider[@Name="'+$name+'"]')
    Assert-True ($provider.GetAttribute('NonPagedMemory') -eq 'true') 'Kernel provider cannot use paged buffers'
    Assert-True ($provider.GetAttribute('Strict') -eq 'true') 'Missing required power provider must fail trace startup'
}
foreach($keyword in @('CSwitch','ReadyThread','IdleStates','CpuConfig')) {
    Assert-True ($null -ne $profile.SelectSingleNode('//SystemProvider/Keywords/Keyword[@Value="'+$keyword+'"]')) ('Missing scheduling event: '+$keyword)
}
$wpr=Join-Path $env:SystemRoot 'System32/wpr.exe'
if(Test-Path -LiteralPath $wpr) {
    & $wpr -profiledetails ($profilePath+'!AMWCSchedulingPower.Light') > (Join-Path $amwcTestRun 'wpr-profile-validation.txt') 2>&1
    Assert-True ($LASTEXITCODE -eq 0) 'Windows WPR rejected the recording profile'
}
# Execute only the marker handler with fake trace operations. Never start WPR
# or the launcher while checking preservation and the unchanged default mode.
$parseErrors=$null; $tokens=$null
$launcherAst=[Management.Automation.Language.Parser]::ParseFile((Join-Path $amwcRoot 'tools/diagnose-stutter.ps1'),[ref]$tokens,[ref]$parseErrors)
Assert-True ($parseErrors.Count -eq 0) 'Launcher syntax error'
$copyFunction=$launcherAst.Find({param($node) $node -is [Management.Automation.Language.FunctionDefinitionAst] -and $node.Name -eq 'Copy-PowerTraceProfile'},$false)
. ([scriptblock]::Create($copyFunction.Extent.Text))
$plainCopy=Join-Path $amwcTestRun 'power.wprp'
$stackCopy=Join-Path $amwcTestRun 'power-stacks.wprp'
Copy-PowerTraceProfile $profilePath $plainCopy $false
Copy-PowerTraceProfile $profilePath $stackCopy $true
Assert-True ((Get-FileHash -LiteralPath $plainCopy).Hash -eq (Get-FileHash -LiteralPath $profilePath).Hash) 'Ordinary Power mode changed'
$stackProfile=[xml](Get-Content -LiteralPath $stackCopy -Raw)
$enabled=@($stackProfile.SelectNodes('//EventProvider[@Stack="true"]'))
Assert-True ($enabled.Count -eq 1 -and $enabled[0].Name -eq 'Microsoft-Windows-Kernel-Processor-Power') 'Stacks enabled on unrelated providers'
$filter=$enabled[0].StackFilters
Assert-True ($filter.FilterIn -eq 'true' -and @($filter.EventId).Count -eq 1 -and $filter.EventId.Value -eq '132') 'Parking stack filter is unbounded or targets the wrong event'
Assert-True ($stackProfile.SelectNodes('//SystemProvider/Stacks|//EventFilters').Count -eq 0) 'Stacks expanded to all scheduling events or other power evidence was removed'
# Removing the sole stack addition must recover the same base configuration.
$enabled[0].RemoveAttribute('Stack')
$enabled[0].RemoveChild($filter) | Out-Null
Assert-True ($stackProfile.OuterXml -eq $profile.OuterXml) 'Stack mode changed buffer sizes, runtime masks or capture-state configuration'
$rejected=$false
try {Copy-PowerTraceProfile $profilePath $stackCopy $true} catch {$rejected=$true}
Assert-True $rejected 'Existing evidence profile was overwritten'
$badBase=Join-Path $amwcTestRun 'unbounded-base.wprp'
$bad=[xml](Get-Content -LiteralPath $profilePath -Raw)
$bad.SelectSingleNode('//EventProvider').SetAttribute('Stack','true')
$bad.Save($badBase)
$rejected=$false
try {Copy-PowerTraceProfile $badBase (Join-Path $amwcTestRun 'should-not-exist.wprp') $true} catch {$rejected=$true}
Assert-True ($rejected -and -not (Test-Path -LiteralPath (Join-Path $amwcTestRun 'should-not-exist.wprp'))) 'An unbounded base was accepted'
if(Test-Path -LiteralPath $wpr) {
    & $wpr -profiledetails ($stackCopy+'!AMWCSchedulingPower.Light') > (Join-Path $amwcTestRun 'wpr-stack-profile-validation.txt') 2>&1
    Assert-True ($LASTEXITCODE -eq 0) 'Windows WPR rejected the targeted stack profile'
}
$markerFunction=$launcherAst.Find({param($node) $node -is [Management.Automation.Language.FunctionDefinitionAst] -and $node.Name -eq 'MarkStutter'},$false)
. ([scriptblock]::Create($markerFunction.Extent.Text))
$amwcActions=New-Object 'Collections.Generic.List[string]'
function Mark([string]$kind) {$amwcActions.Add($kind)}
function TraceStop {$amwcActions.Add('save');$script:amwcTrace=$false}
$SaveTraceOnMark=$false; $script:amwcTrace=$true
MarkStutter
Assert-True ($amwcActions.Count -eq 1 -and $script:amwcTrace) 'Default marker stopped a trace'
$SaveTraceOnMark=$true; $amwcActions.Clear()
MarkStutter | Out-Null
Assert-True (($amwcActions -join ',') -eq 'user-stutter,save' -and -not $script:amwcTrace) 'Marker failed to preserve the active trace'
$amwcActions.Clear()
MarkStutter | Out-Null
Assert-True (($amwcActions -join ',') -eq 'user-stutter') 'Repeated marker tried to save a stopped trace'
Write-Output 'System diagnostics tests passed: timestamps, optional scheduling counters, unavailable providers, valid zero/invalid values, default opt-out, bounded parking stacks, evidence preservation, and both WPR profiles.'

# Platform collection is explicit and uses a separate bounded ring. Test the
# generator and timer without querying firmware, starting WPR or changing policy.
. (Join-Path $amwcRoot 'tools/platform-diagnostics.ps1')
$definitions=@(Get-PlatformProviderDefinitions)
Assert-True ($definitions.Count -eq 4) 'Platform provider set changed without test review'
Assert-True (@($definitions | Where-Object {$_.Name -eq 'EsifUmdf2EtwProvider' -and $_.Mask -eq '0x4880003'}).Count -eq 1) 'Active DTT participant provider/categories missing'
$fixtureProviders=@($definitions | ForEach-Object {[pscustomobject]@{name=$_.Name;id=$_.Id;requestedMask=$_.Mask;available=$true}})
$platformCopy=Join-Path $amwcTestRun 'platform.wprp'
Copy-PowerTraceProfile $profilePath $platformCopy $false
$count=Add-PlatformTraceProviders $platformCopy $fixtureProviders 'test-instance'
Assert-True ($count -eq 4) 'Platform providers not all attached'
$platform=[xml](Get-Content -LiteralPath $platformCopy -Raw)
$ring=$platform.SelectSingleNode('//EventCollector[@Id="AMWCPlatformEvents"]')
Assert-True ($ring.BufferSize.Value -eq '512' -and $ring.Buffers.Value -eq '32') 'Platform ring is unbounded or changed'
Assert-True ($platform.SelectNodes('//EventCollectorId[@Value="AMWCPlatformEvents"]/EventProviders/EventProviderId').Count -eq 4) 'Platform ring wiring is incomplete'
foreach($name in @('AMWCSystem','AMWCPowerEvents','AMWCScheduling','AMWCProcessorPower','AMWCKernelPower','AMWCUserPower')) {
    Assert-True ($platform.SelectSingleNode('//*[@Id="'+$name+'"]').OuterXml -eq $profile.SelectSingleNode('//*[@Id="'+$name+'"]').OuterXml) ('Platform mode changed base '+$name)
}
Assert-True ($platform.SelectNodes('//EventProvider[@Stack="true"]|//SystemProvider/Stacks').Count -eq 0) 'Platform text capture enabled high-frequency stacks'
$rejected=$false
try {Add-PlatformTraceProviders $platformCopy $fixtureProviders 'again' | Out-Null} catch {$rejected=$true}
Assert-True $rejected 'Duplicate collector was accepted'
$emptyCopy=Join-Path $amwcTestRun 'platform-unavailable.wprp'
Copy-PowerTraceProfile $profilePath $emptyCopy $false
Assert-True ((Add-PlatformTraceProviders $emptyCopy @() 'none') -eq 0) 'Missing providers fabricated capture support'
Assert-True ((Get-FileHash -LiteralPath $emptyCopy).Hash -eq (Get-FileHash -LiteralPath $profilePath).Hash) 'Missing platform provider changed base recording'
if(Test-Path -LiteralPath $wpr) {
    & $wpr -profiledetails ($platformCopy+'!AMWCSchedulingPower.Light') > (Join-Path $amwcTestRun 'wpr-platform-profile-validation.txt') 2>&1
    Assert-True ($LASTEXITCODE -eq 0) 'Windows WPR rejected the platform profile'
}
function Read-PlatformPowerStatus {return [ordered]@{available=$false;error=5}}
$heartbeat=Join-Path $amwcTestRun 'heartbeat';New-Item -ItemType Directory -Path $heartbeat | Out-Null
$state=@{};$clock=[Diagnostics.Stopwatch]::StartNew()
Write-PlatformHeartbeat $heartbeat $clock $state
$state.lastElapsed=$clock.Elapsed.TotalSeconds-2;$state.bytes=524288
Write-PlatformHeartbeat $heartbeat $clock $state
Close-PlatformHeartbeat $state
$beat=Get-Content -LiteralPath (Join-Path $heartbeat 'platform-heartbeat-1.jsonl') -Raw | ConvertFrom-Json
Assert-True ($beat.late -and $beat.gapMs -ge 1900) 'Launcher sampling gap was hidden'
Assert-True (-not $beat.power.available -and $null -eq $beat.power.acLineStatus) 'Unavailable AC status became an observed zero'
Assert-True (-not $state.ContainsKey('writer')) 'Heartbeat file was left open'
Write-Output 'Platform diagnostics tests passed: provider selection, missing provider, separate bounded ring, base preservation, WPR parsing, heartbeat gaps, unavailable status, clean close.'

# A stalled counter must not postpone saving the circular trace for 20 seconds.
$PlatformPolicy=$false
$amwcDir=Join-Path $amwcTestRun 'stop-order';New-Item -ItemType Directory -Path (Join-Path $amwcDir 'counters') -Force | Out-Null
$amwcActions.Clear();$script:amwcTrace=$true
$amwcSampler=[pscustomobject]@{HasExited=$false}
$amwcSampler | Add-Member -MemberType ScriptMethod -Name WaitForExit -Value {param($timeout) $amwcActions.Add('wait-counter');$this.HasExited=$true;return $true}
$stopAst=$launcherAst.Find({param($node) $node -is [Management.Automation.Language.TryStatementAst] -and $null -ne $node.Finally -and $node.Finally.Extent.Text -match 'WaitForExit'},$false)
Assert-True ($null -ne $stopAst) 'Recorder shutdown not found'
. ([scriptblock]::Create(($stopAst.Finally.Statements | ForEach-Object {$_.Extent.Text}) -join [Environment]::NewLine)) | Out-Null
Assert-True (($amwcActions -join ',') -eq 'stopping,save,wait-counter') 'Counter shutdown delay can overwrite incident trace before save'
Assert-True ((Test-Path -LiteralPath (Join-Path $amwcDir 'STOP')) -and (Test-Path -LiteralPath (Join-Path $amwcDir 'counters/STOP'))) 'Stop requests missing'
Write-Output 'Recorder shutdown test passed: preserve ETL before waiting for counters.'

# Snapshot failures and empty queries must remain distinct from measured values.
$observed=Invoke-PlatformRead {[ordered]@{value=0}}
$missing=Invoke-PlatformRead {throw 'test unavailable'}
$empty=Invoke-PlatformRead {}
Assert-True ($observed.status -eq 'observed' -and $observed.data[0].value -eq 0) 'Valid zero was lost in snapshot'
Assert-True ($missing.status -eq 'unavailable' -and $missing.data.Count -eq 0 -and $missing.error -eq 'test unavailable') 'Snapshot failure became a reading'
Assert-True ($empty.status -eq 'no-data' -and $empty.data.Count -eq 0) 'Empty snapshot became a reading'
Write-Output 'Platform snapshot tests passed: observed zero, unavailable, and empty results remain distinct.'
