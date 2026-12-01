# SPDX-License-Identifier: GPL-2.0-or-later
# Standalone developer diagnostic; the OBS plugin never launches this tool.
param([ValidateRange(0,86400)][int]$Seconds=0,
      [ValidateRange(1,60)][int]$Interval=5,
      [ValidateRange(0,2147483647)][int]$ProcessId=0,
      [string]$OutputDirectory='', [switch]$WithTrace,
      [ValidateSet('Light','Gpu','Power','PowerStacks')][string]$TraceDetail='Light', [switch]$SkipGpuCounters,
      [switch]$SaveTraceOnMark, [switch]$PlatformPolicy)
$ErrorActionPreference='Stop'
if($PlatformPolicy) {
    if(-not $PSBoundParameters.ContainsKey('TraceDetail')){$TraceDetail='Power'}
    if($TraceDetail -notin @('Power','PowerStacks')){throw '-PlatformPolicy requires Power or PowerStacks; it cannot be combined with the GPU/all-purpose profile.'}
    . (Join-Path $PSScriptRoot 'platform-diagnostics.ps1')
}
if(-not $OutputDirectory) {
    $base=$PSScriptRoot
    if(Test-Path -LiteralPath (Join-Path (Split-Path -Parent $PSScriptRoot) 'CMakeLists.txt')) { $base=Split-Path -Parent $PSScriptRoot }
    $OutputDirectory=Join-Path $base ('diagnostics/session-'+(Get-Date -Format 'yyyyMMdd-HHmmss-fff'))
}
$amwcDir=[IO.Path]::GetFullPath($OutputDirectory)
if(Test-Path -LiteralPath $amwcDir) { throw 'Use a new output directory.' }
New-Item -ItemType Directory -Path $amwcDir | Out-Null
$amwcSampler=$null; $amwcTrace=$false; $amwcTracePart=0
$amwcSchedulingCounters=($TraceDetail -in @('Power','PowerStacks'))
$amwcInstance='AMWC-'+[Guid]::NewGuid().ToString('N')
$amwcStartedUtc=[DateTime]::UtcNow
$amwcPlatformState=@{}; $amwcPlatformProviders=@(); $amwcPlatformProviderCount=0
if($PlatformPolicy) {
    $amwcPlatformProviders=@(Get-PlatformProviderMetadata)
    $amwcPlatformProviders | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath (Join-Path $amwcDir 'platform-providers.json') -Encoding UTF8
}
function Copy-PowerTraceProfile([string]$Source, [string]$Destination, [bool]$ParkingStacks) {
    # One maintained base profile. Never broaden keywords or collect all stacks.
    if(Test-Path -LiteralPath $Destination) { throw 'Refusing to overwrite a trace profile.' }
    if(-not $ParkingStacks) { Copy-Item -LiteralPath $Source -Destination $Destination; return }
    $profile=New-Object Xml.XmlDocument
    $profile.PreserveWhitespace=$true
    $profile.Load($Source)
    $provider=$profile.SelectSingleNode('//EventProvider[@Id="AMWCProcessorPower"]')
    if(-not $provider -or $provider.GetAttribute('Name') -ne 'Microsoft-Windows-Kernel-Processor-Power' -or
        $profile.SelectNodes('//StackFilters|//StackEventNameFilters|//StackKeywordLevelFilter|//Stacks|//EventProvider[@Stack="true"]').Count) {
        throw 'Unexpected base profile; refusing to enable unbounded stack collection.'
    }
    $provider.SetAttribute('Stack','true')
    $filter=$profile.CreateElement('StackFilters')
    $filter.SetAttribute('FilterIn','true')
    $event=$profile.CreateElement('EventId')
    $event.SetAttribute('Value','132')
    $filter.AppendChild($event) | Out-Null
    $provider.AppendChild($filter) | Out-Null
    $profile.Save($Destination)
}
$amwcTraceProfiles=@(switch($TraceDetail) {
    'Gpu' {'GeneralProfile';'GPU'}
    {$_ -in @('Power','PowerStacks')} {
        # Keep the exact recording profile with the evidence, including for recovery.
        $profileCopy=Join-Path $amwcDir 'scheduling-power.wprp'
        Copy-PowerTraceProfile (Join-Path $PSScriptRoot 'scheduling-power.wprp') $profileCopy ($TraceDetail -eq 'PowerStacks')
        if($PlatformPolicy) {
            $amwcPlatformProviderCount=Add-PlatformTraceProviders $profileCopy $amwcPlatformProviders $amwcInstance
            if(-not $amwcPlatformProviderCount){Write-Warning 'No supported platform providers were found; Windows power events are still available.'}
        }
        $profileCopy+'!AMWCSchedulingPower.Light'
    }
    default {'GeneralProfile.Light'}
})
$amwcClock=[Diagnostics.Stopwatch]::StartNew()
$amwcShell=Join-Path $PSHOME 'powershell.exe'
if(-not(Test-Path -LiteralPath $amwcShell)) { $amwcShell=Join-Path $PSHOME 'pwsh.exe' }
$amwcWpr=Join-Path $env:SystemRoot 'System32\wpr.exe'
function Mark([string]$kind) {
    try {
        [ordered]@{utc=[DateTime]::UtcNow.ToString('o');elapsed=$amwcClock.Elapsed.TotalSeconds;event=$kind} |
            ConvertTo-Json -Compress | Add-Content -LiteralPath (Join-Path $amwcDir 'markers.jsonl') -Encoding UTF8
    } catch {Write-Warning ('Marker could not be saved: '+$_.Exception.Message)}
    Write-Output ('Marked: '+$kind)
}
function TraceStart {
    if($script:amwcTrace) { return }
    $principal=New-Object Security.Principal.WindowsPrincipal([Security.Principal.WindowsIdentity]::GetCurrent())
    if(-not $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
        Mark 'trace-unavailable-not-administrator'
        Write-Warning 'Windows requires an administrator terminal for WPR. Counters continue. No automatic elevation.'; return
    }
    if(-not(Test-Path -LiteralPath $amwcWpr)) { Mark 'trace-unavailable-wpr-missing'; return }
    # Memory/circular mode; never cancel or stop the default/another WPR session.
    $wprArguments=@()
    foreach($profile in $amwcTraceProfiles){$wprArguments+=@('-start',$profile)}
    $wprArguments+=@('-instancename',$amwcInstance)
    Mark 'trace-start-requested'
    & $amwcWpr @wprArguments >> (Join-Path $amwcDir 'wpr.txt') 2>&1
    if($LASTEXITCODE -eq 0) {
        $script:amwcTrace=$true; Mark 'trace-started'
        [IO.File]::WriteAllText((Join-Path $amwcDir 'trace-recovery.txt'),
            ('If the console was forcibly closed, use an administrator terminal to save ONLY this session:'+[Environment]::NewLine+
             'wpr -stop "'+(Join-Path $amwcDir 'recovered.etl')+'" -skipPdbGen -instancename '+$amwcInstance))
    } else {
        Mark 'trace-start-failed'
        # Clean up a possible partial start, exclusively in our unique instance.
        & $amwcWpr -cancel -instancename $amwcInstance >> (Join-Path $amwcDir 'wpr.txt') 2>&1
        Write-Warning 'WPR start failed; see wpr.txt. No other recording was cancelled.'
    }
}
function TraceStop {
    if(-not $script:amwcTrace) { return }
    $file=Join-Path $amwcDir ('system-'+$script:amwcTracePart+'.etl')
    Mark 'trace-stop-requested'
    & $amwcWpr -stop $file -skipPdbGen -compress -instancename $amwcInstance >> (Join-Path $amwcDir 'wpr.txt') 2>&1
    if($LASTEXITCODE -eq 0) { $script:amwcTrace=$false; ++$script:amwcTracePart; Mark 'trace-saved' }
    else { Mark 'trace-stop-failed'; Write-Warning 'WPR did not confirm stop; follow trace-recovery.txt. The tool will not cancel another trace.' }
}
function MarkStutter {
    Mark 'user-stutter'
    if($SaveTraceOnMark -and $script:amwcTrace) {
        # Stop the rolling trace immediately so a later S cannot overwrite the
        # incident. Counters and external hardware logging continue independently.
        Write-Output 'Saving the current trace now; counters continue. T starts another trace; S ends collection.'
        TraceStop
    }
}
function DumpObs {
    $exe=Join-Path $PSScriptRoot 'amwc-hang-dump.exe'
    if(-not(Test-Path -LiteralPath $exe)) { $exe=Join-Path (Split-Path -Parent $PSScriptRoot) 'build/windows/Release/amwc-hang-dump.exe' }
    if(-not(Test-Path -LiteralPath $exe)) { Write-Warning 'amwc-hang-dump.exe missing. Use the diagnostic bundle or build that target.'; return }
    $candidates=@(Get-Process -Name obs64 -ErrorAction SilentlyContinue)
    if($ProcessId) { $candidates=@($candidates | Where-Object {$_.Id -eq $ProcessId}) }
    if($candidates.Count -ne 1) { Write-Warning 'Expected one OBS process. Restart this tool with -ProcessId when several copies are open.'; return }
    Mark 'dump-start-observer-pause'
    $folder=Join-Path $amwcDir ('dump-'+(Get-Date -Format 'yyyyMMdd-HHmmss-fff'))
    & $exe ([string]$candidates[0].Id) $folder
    if($LASTEXITCODE -eq 0) { Mark 'dump-complete' } else { Mark 'dump-incomplete-see-output' }
}
try {
    [ordered]@{startedUtc=[DateTime]::UtcNow.ToString('o');launcherPid=$PID;interval=$Interval;seconds=$Seconds;
        traceInstance=$amwcInstance;traceDetail=$TraceDetail;traceProfiles=$amwcTraceProfiles;gpuCounters=(-not $SkipGpuCounters);
        schedulingCounters=$amwcSchedulingCounters;saveTraceOnMark=[bool]$SaveTraceOnMark;
        platformPolicyRequested=[bool]$PlatformPolicy;platformProviderCount=$amwcPlatformProviderCount;
        platformHeartbeatIntervalSeconds=if($PlatformPolicy){1}else{$null};
        parkingHintStacksRequested=($TraceDetail -eq 'PowerStacks');
        stackProvider=if($TraceDetail -eq 'PowerStacks'){'Microsoft-Windows-Kernel-Processor-Power'}else{$null};
        stackEventIds=if($TraceDetail -eq 'PowerStacks'){@(132)}else{@()};
        obsProcessId=$ProcessId;pluginIsNotModified=$true;noNetworkActions=$true} |
        ConvertTo-Json | Set-Content -LiteralPath (Join-Path $amwcDir 'session.json') -Encoding UTF8
    if($TraceDetail -eq 'PowerStacks') {
        # Public Windows manifest, saved once before sampling. This is evidence
        # of the local schema, not proof that an event or a stack was captured.
        $metadata=$null
        try {
            $metadata=New-Object Diagnostics.Eventing.Reader.ProviderMetadata('Microsoft-Windows-Kernel-Processor-Power')
            @($metadata.Events | Where-Object {$_.Id -eq 132} | ForEach-Object {
                [ordered]@{provider=$metadata.Name;providerId=$metadata.Id;id=$_.Id;version=$_.Version;
                    task=$_.Task.Name;opcode=$_.Opcode.Name;template=$_.Template}
            }) | ConvertTo-Json -Depth 5 | Set-Content -LiteralPath (Join-Path $amwcDir 'parking-hint-schema.json') -Encoding UTF8
        } catch { Write-Warning ('Parking event manifest could not be saved: '+$_.Exception.Message) }
        finally { if($metadata){$metadata.Dispose()} }
    }
    if($PlatformPolicy) {
        Initialize-PlatformPowerApi
        Save-PlatformContext (Join-Path $amwcDir 'platform-start.json') -IncludeDevicePaths
    }
    # Initial snapshot only, outside the hot sampling path. Never read credentials/configuration/command lines.
    $sys=[ordered]@{os=Get-CimInstance Win32_OperatingSystem | Select-Object Caption,Version,BuildNumber,LastBootUpTime;
        gpu=Get-CimInstance Win32_VideoController | Select-Object Name,DriverVersion,DriverDate;
        cpu=Get-CimInstance Win32_Processor | Select-Object Name,NumberOfLogicalProcessors;
        battery=Get-CimInstance Win32_Battery | Select-Object BatteryStatus,EstimatedChargeRemaining;
        powerScheme=(& powercfg /getactivescheme);obsProcesses=@(Get-Process -Name obs64 -ErrorAction SilentlyContinue | Select-Object Id,StartTime,Path);captureServices=@(Get-Service -Name 'CaptureService*' -ErrorAction SilentlyContinue | Select-Object Name,Status)}
    $sys | ConvertTo-Json -Depth 4 | Set-Content -LiteralPath (Join-Path $amwcDir 'environment.json') -Encoding UTF8
    $scriptPath=Join-Path $PSScriptRoot 'collect-system-performance.ps1'
    $counterDir=Join-Path $amwcDir 'counters'
    $arguments='-NoProfile -ExecutionPolicy Bypass -File "'+$scriptPath+'" -Seconds 0 -Interval '+$Interval+' -OutputDirectory "'+$counterDir+'" -StopFile "'+(Join-Path $amwcDir 'STOP')+'"'
    if($SkipGpuCounters){$arguments+=' -SkipGpuCounters'}
    if($amwcSchedulingCounters){$arguments+=' -SchedulingCounters'}
    $amwcSampler=Start-Process -FilePath $amwcShell -ArgumentList $arguments -WindowStyle Hidden -PassThru -RedirectStandardOutput (Join-Path $amwcDir 'counter-launcher.txt') -RedirectStandardError (Join-Path $amwcDir 'counter-launcher-errors.txt')
    if($WithTrace) { TraceStart }
    Mark 'started'
    $amwcRunStartedElapsed=$amwcClock.Elapsed.TotalSeconds
    Write-Output "Evidence: $amwcDir"
    Write-Output ('WPR profiles: '+($amwcTraceProfiles -join ', ')+'. GPU stacks require -TraceDetail Gpu and can add substantial overhead.')
    if($TraceDetail -eq 'PowerStacks') {
        Write-Output 'Requested stacks: Kernel-Processor-Power event 132 only. ETL inspection must confirm actual stacks; trace-started alone does not.'
    }
    if($PlatformPolicy) {
        Write-Output ('Platform providers requested: '+$amwcPlatformProviderCount+'. Separate 16 MiB circular buffer; provider presence does not prove useful policy events.')
        Write-Output 'Platform heartbeat runs in this launcher, independently of Get-Counter. Raw TCC/ICCmax/PL4/VR telemetry is not provided by Windows SDK APIs.'
    }
    Write-Output '[M] mark a stutter  [D] OBS thread dumps (brief observer pause)  [T] start/save WPR trace  [S] stop and save'
    if($SaveTraceOnMark) { Write-Output 'M also stops/saves WPR immediately. Press M as soon as the stall recovers; do not wait minutes. Counters keep running.' }
    Write-Output 'Enable/stop OBS-source detailed diagnostics separately in its properties. This tool never starts streaming or changes FPS/bitrate.'
    while(-not $Seconds -or ($amwcClock.Elapsed.TotalSeconds - $amwcRunStartedElapsed) -lt $Seconds) {
        if(Test-Path -LiteralPath (Join-Path $amwcDir 'STOP')) { break }
        if($PlatformPolicy){Write-PlatformHeartbeat $amwcDir $amwcClock $amwcPlatformState}
        $amwcSampler.Refresh()
        if($amwcSampler.HasExited) { throw 'Counter sampler exited. See counter-launcher-errors.txt and counters/completed.json.' }
        if(-not [Console]::IsInputRedirected -and [Console]::KeyAvailable) {
            $key=[Console]::ReadKey($true).Key
            if($key -eq 'S') { break }
            if($key -eq 'M') { MarkStutter }
            if($key -eq 'D') { DumpObs }
            if($key -eq 'T') { if($amwcTrace){TraceStop}else{TraceStart} }
        }
        Start-Sleep -Milliseconds 200
    }
} finally {
    Mark 'stopping'
    $amwcStoppedUtc=[DateTime]::UtcNow
    if($PlatformPolicy){try {Close-PlatformHeartbeat $amwcPlatformState} catch {Write-Warning ('Heartbeat close failed: '+$_.Exception.Message)}}
    [IO.File]::WriteAllText((Join-Path $amwcDir 'STOP'),'manual stop')
    if($amwcSampler) {
        $counterDir=Join-Path $amwcDir 'counters'
        if(Test-Path -LiteralPath $counterDir) { [IO.File]::WriteAllText((Join-Path $counterDir 'STOP'),'manual stop') }
    }
    # Preserve the ring before waiting on a potentially blocked Get-Counter.
    TraceStop
    if($amwcSampler -and -not $amwcSampler.WaitForExit(20000)) { Write-Warning 'Counter provider is still returning. STOP is pending; no process was forcibly terminated.' }
    if($PlatformPolicy) {
        # Queries and event-log formatting only after recording has ended.
        try {
            Save-PlatformContext (Join-Path $amwcDir 'platform-end.json')
            Save-PlatformEventLogs (Join-Path $amwcDir 'platform-event-logs.json') $amwcStartedUtc $amwcStoppedUtc
        } catch {Write-Warning ('Platform final snapshot incomplete: '+$_.Exception.Message)}
    }
    [ordered]@{stoppedUtc=[DateTime]::UtcNow.ToString('o');traceStillActive=$amwcTrace;
        counterStillActive=if($amwcSampler){-not $amwcSampler.HasExited}else{$false}} |
        ConvertTo-Json | Set-Content -LiteralPath (Join-Path $amwcDir 'completed.json') -Encoding UTF8
    Write-Output "Saved: $amwcDir"
}
