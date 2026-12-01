# SPDX-License-Identifier: GPL-2.0-or-later
# Explicit, local-only system sampling. Not part of the plugin runtime.
param(
    [ValidateRange(0,86400)][int]$Seconds=60,
    [ValidateRange(1,60)][int]$Interval=5,
    [string]$OutputDirectory='',
    [string]$StopFile='', [switch]$SkipGpuCounters, [switch]$SchedulingCounters
)
$ErrorActionPreference='Stop'
function Get-SampleTiming([DateTime]$ProviderUtc, [DateTime]$ReceivedUtc, [double]$Elapsed,
    [object]$Previous, [int]$IntervalSeconds) {
    $delay=($ReceivedUtc-$ProviderUtc).TotalMilliseconds
    $providerGap=$null;$deliveryGap=$null;$clockDifference=$null;$flags=@()
    if($delay -gt $IntervalSeconds*1000){$flags+='late-delivery'}
    if($delay -lt -100){$flags+='future-provider-time'}
    if($null -ne $Previous) {
        $providerGap=($ProviderUtc-$Previous.ProviderUtc).TotalMilliseconds
        $deliveryGap=($Elapsed-$Previous.Elapsed)*1000
        $clockDifference=($ReceivedUtc-$Previous.ReceivedUtc).TotalMilliseconds-$deliveryGap
        if($providerGap -gt $IntervalSeconds*1500){$flags+='provider-gap'}
        if($deliveryGap -gt $IntervalSeconds*1500){$flags+='delivery-gap'}
        if($providerGap -lt 0 -or $deliveryGap -lt 0){$flags+='non-monotonic-time'}
        if([Math]::Abs($clockDifference) -gt 250){$flags+='wall-clock-discontinuity'}
    }
    [ordered]@{deliveryDelayMs=$delay;providerGapMs=$providerGap;deliveryGapMs=$deliveryGap;
        wallClockDifferenceMs=$clockDifference;flags=@($flags);
        delayedOrDiscontinuous=($flags.Count -gt 0)}
}
$amwcPreviousSample=$null
if(-not $OutputDirectory) {
    $base=$PSScriptRoot
    if(Test-Path -LiteralPath (Join-Path (Split-Path -Parent $PSScriptRoot) 'CMakeLists.txt')) { $base=Split-Path -Parent $PSScriptRoot }
    $OutputDirectory=Join-Path $base ('diagnostics/system-'+(Get-Date -Format 'yyyyMMdd-HHmmss-fff'))
}
$amwcOutput=[IO.Path]::GetFullPath($OutputDirectory)
if(Test-Path -LiteralPath $amwcOutput) { throw 'Choose a new output directory; previous evidence is never overwritten.' }
New-Item -ItemType Directory -Path $amwcOutput | Out-Null
$amwcCounters=@(
    '\Processor(*)\% Processor Time','\Processor(*)\% DPC Time','\Processor(*)\% Interrupt Time',
    '\Processor Information(_Total)\% Processor Performance','\System\Processor Queue Length',
    '\Memory\Available MBytes','\Memory\% Committed Bytes In Use','\Memory\Page Reads/sec','\Memory\Pages Input/sec',
    '\PhysicalDisk(*)\Avg. Disk sec/Transfer','\PhysicalDisk(*)\Current Disk Queue Length','\PhysicalDisk(*)\Disk Bytes/sec',
    '\Network Interface(*)\Bytes Total/sec','\Network Interface(*)\Packets Outbound Errors','\Network Interface(*)\Packets Received Errors',
    '\TCPv4\Segments Retransmitted/sec','\GPU Engine(*)\Utilization Percentage',
    '\GPU Adapter Memory(*)\Shared Usage','\GPU Adapter Memory(*)\Dedicated Usage'
)
if($SkipGpuCounters) { $amwcCounters=@($amwcCounters | Where-Object {$_ -notlike '\GPU *'}) }
$amwcSchedulingAvailability=@()
if($SchedulingCounters) {
    # Discover optional counters once. Unsupported sets stay explicitly missing;
    # do not repeatedly query them or report an unavailable counter as zero.
    $amwcSets=[ordered]@{
        'Processor Information'=@('Parking Status','% Processor Performance','% Idle Time',
            'Processor Frequency','% Performance Limit','Performance Limit Flags')
        'Hyper-V Hypervisor Logical Processor'=@('% Total Run Time','% Guest Run Time','% Hypervisor Run Time')
        'Hyper-V Hypervisor Root Virtual Processor'=@('% Total Run Time','% Guest Run Time','% Hypervisor Run Time')
    }
    foreach($setName in $amwcSets.Keys) {
        $requested=@($amwcSets[$setName] | ForEach-Object {'\'+$setName+'(*)\'+$_})
        $available=@(); $discoveryError=$null
        try {
            $paths=@((Get-Counter -ListSet $setName -ErrorAction Stop).Paths)
            $available=@($requested | Where-Object {$paths -contains $_})
        } catch { $discoveryError=$_.Exception.Message }
        $missing=@($requested | Where-Object {$available -notcontains $_})
        $amwcCounters+= $available
        $amwcSchedulingAvailability+= [ordered]@{set=$setName;available=$available;missing=$missing;error=$discoveryError}
        if($missing.Count) { Write-Warning ('Optional scheduling counters unavailable: '+$setName+'. See counters/session.json; missing is not zero.') }
    }
    # The per-core performance wildcard already includes _Total.
    if($amwcCounters -contains '\Processor Information(*)\% Processor Performance') {
        $amwcCounters=@($amwcCounters | Where-Object {$_ -ne '\Processor Information(_Total)\% Processor Performance'})
    }
}
$amwcStart=[DateTime]::UtcNow
$amwcClock=[Diagnostics.Stopwatch]::StartNew()
$amwcWriter=$null; $amwcPart=-1; $amwcBytes=0L; $amwcSamples=0L
$amwcLastProcesses=-10.0; $amwcReason='interrupted'; $amwcError=$null
$amwcEncoding=New-Object Text.UTF8Encoding($false)
$amwcManifest=[ordered]@{startedUtc=$amwcStart.ToString('o');seconds=$Seconds;interval=$Interval;
    maxParts=4;maxPartBytes=4194304;collectorPid=$PID;logicalProcessors=[Environment]::ProcessorCount;
    note='Explicit local sampling only. No packet payloads, command lines, screen capture, dumps or system changes. One-second averages cannot rule out short stalls.';
    timestampNote='utc is the provider sample time; receivedUtc/elapsed mark delivery. timing.flags marks late delivery, gaps and clock changes. Even unflagged samples are interval measurements, not atomic sensor readings. Process snapshots have separate start/end times.';
    gpuCounters=(-not $SkipGpuCounters);schedulingCounters=[bool]$SchedulingCounters;
    schedulingCounterAvailability=$amwcSchedulingAvailability;counters=$amwcCounters}
$amwcManifest | ConvertTo-Json -Depth 4 | Set-Content -LiteralPath (Join-Path $amwcOutput 'session.json') -Encoding UTF8
Write-Output "Collecting to $amwcOutput. Press Enter or Ctrl+C to stop, or create the file STOP in this directory."
$amwcOptions=@{Counter=$amwcCounters;SampleInterval=$Interval;ErrorAction='Continue'}
if($Seconds) { $amwcOptions.MaxSamples=[int][Math]::Ceiling($Seconds/[double]$Interval) } else { $amwcOptions.Continuous=$true }
try {
    if($StopFile -and (Test-Path -LiteralPath $StopFile)) { throw [OperationCanceledException]::new('manual-stop') }
    Get-Counter @amwcOptions 2>> (Join-Path $amwcOutput 'counter-errors.txt') | ForEach-Object {
        $amwcSample=$_
        # Providers can return much later than Timestamp. Record delivery before
        # formatting or querying processes, so a stalled query is not backdated.
        $amwcReceivedUtc=[DateTime]::UtcNow
        $amwcReceivedElapsed=$amwcClock.Elapsed.TotalSeconds
        $amwcProviderUtc=$amwcSample.Timestamp.ToUniversalTime()
        $amwcTiming=Get-SampleTiming $amwcProviderUtc $amwcReceivedUtc $amwcReceivedElapsed $amwcPreviousSample $Interval
        $amwcPreviousSample=[pscustomobject]@{ProviderUtc=$amwcProviderUtc;ReceivedUtc=$amwcReceivedUtc;Elapsed=$amwcReceivedElapsed}
        $amwcValues=[ordered]@{}; $amwcInvalid=[ordered]@{}
        foreach($entry in $amwcSample.CounterSamples) {
            # Remove computer name; retain individual GPU engine/PID identities.
            $key=$entry.Path -replace '^\\\\[^\\]+',''
            if($entry.Status -gt 1 -or [double]::IsNaN($entry.CookedValue) -or [double]::IsInfinity($entry.CookedValue)) {
                $amwcInvalid[$key]=[string]$entry.Status; continue
            }
            # Zero-utilisation GPU instances dominate wildcard enumeration.
            # Other zero counters remain explicit; missing/invalid is never zero.
            if($key -like '\gpu engine(*' -and $entry.CookedValue -eq 0) { continue }
            $amwcValues[$key]=[Math]::Round($entry.CookedValue,5)
        }
        $amwcRow=[ordered]@{utc=$amwcProviderUtc.ToString('o');receivedUtc=$amwcReceivedUtc.ToString('o');elapsed=$amwcReceivedElapsed;
            deliveryDelayMs=$amwcTiming.deliveryDelayMs;timing=$amwcTiming;
            values=$amwcValues;invalid=$amwcInvalid}
        if($amwcClock.Elapsed.TotalSeconds-$amwcLastProcesses -ge 10) {
            $amwcRow.processSnapshotStartedUtc=[DateTime]::UtcNow.ToString('o')
            $amwcRow.processes=@(Get-Process | ForEach-Object {
                # In catch, $_ is the ErrorRecord, not the enumerated process.
                $amwcProcess=$_
                try { [ordered]@{pid=$amwcProcess.Id;name=$amwcProcess.ProcessName;startedUtc=$amwcProcess.StartTime.ToUniversalTime().ToString('o');cpuSeconds=$amwcProcess.TotalProcessorTime.TotalSeconds;
                    privateBytes=$amwcProcess.PrivateMemorySize64;workingSetBytes=$amwcProcess.WorkingSet64;handles=$amwcProcess.HandleCount} }
                catch { [ordered]@{pid=$amwcProcess.Id;name=$amwcProcess.ProcessName;unavailable=$true} }
            })
            $amwcRow.processSnapshotCompletedUtc=[DateTime]::UtcNow.ToString('o')
            $amwcRow.processSnapshotCompletedElapsed=$amwcClock.Elapsed.TotalSeconds
            $amwcLastProcesses=$amwcRow.processSnapshotCompletedElapsed
        }
        $line=$amwcRow | ConvertTo-Json -Depth 6 -Compress
        $length=$amwcEncoding.GetByteCount($line)+2
        if($length -gt 4194304) { throw 'Single counter sample exceeded the 4 MiB limit.' }
        if(-not $amwcWriter -or $amwcBytes+$length -gt 4194304) {
            if($amwcWriter) { $amwcWriter.Dispose() }
            $amwcPart=($amwcPart+1)%4; $amwcBytes=0
            $amwcWriter=New-Object IO.StreamWriter((Join-Path $amwcOutput "samples-$amwcPart.jsonl"),$false,$amwcEncoding)
        }
        $amwcWriter.WriteLine($line); $amwcWriter.Flush(); $amwcBytes+=$length; ++$amwcSamples
        if($amwcSamples -eq 1) { [IO.File]::WriteAllText((Join-Path $amwcOutput 'READY'),[DateTime]::UtcNow.ToString('o')) }
        $amwcStop=(Test-Path -LiteralPath (Join-Path $amwcOutput 'STOP')) -or ($StopFile -and (Test-Path -LiteralPath $StopFile))
        try { if(-not [Console]::IsInputRedirected -and [Console]::KeyAvailable) { $amwcStop=$amwcStop -or ([Console]::ReadKey($true).Key -eq 'Enter') } } catch {}
        if($amwcStop) { throw [OperationCanceledException]::new('manual-stop') }
        # Errors are recorded separately; do not let an unavailable provider flood disk indefinitely.
        $errFile=Get-Item -LiteralPath (Join-Path $amwcOutput 'counter-errors.txt') -ErrorAction SilentlyContinue
        if($errFile -and $errFile.Length -gt 1048576) { throw 'Performance counter errors exceeded 1 MiB; stopping collection.' }
    }
    if(-not $amwcSamples) { throw 'No counter samples were returned. See counter-errors.txt.' }
    $amwcReason=if($Seconds){'duration'}else{'provider-ended'}
} catch [OperationCanceledException] {
    $amwcReason='manual-stop'
} catch {
    $amwcReason='error'; $amwcError=$_.ToString(); throw
} finally {
    if($amwcWriter) { $amwcWriter.Dispose() }
    [ordered]@{finishedUtc=[DateTime]::UtcNow.ToString('o');elapsed=$amwcClock.Elapsed.TotalSeconds;samples=$amwcSamples;
        reason=$amwcReason;error=$amwcError;collectorCpuSeconds=(Get-Process -Id $PID).TotalProcessorTime.TotalSeconds} |
        ConvertTo-Json -Depth 4 | Set-Content -LiteralPath (Join-Path $amwcOutput 'completed.json') -Encoding UTF8
}
