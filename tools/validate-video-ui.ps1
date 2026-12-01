# Development validation only. Uses a dedicated portable OBS profile and scene collection.
# Explicitly opens its main window. Audio only when -EnableAudio is specified.
param([ValidateRange(30,750)][int]$Seconds=300,[string]$EvidenceDirectory="",[switch]$EnableAudio,[switch]$CaptureCursor,[switch]$MatchMainWindow,[switch]$CompatibilityCapture,[string]$RuntimeDirectory="")
$ErrorActionPreference='Stop'
$amwcRoot=Split-Path -Parent $PSScriptRoot
$amwcEvidence=if($EvidenceDirectory) { [IO.Path]::GetFullPath($EvidenceDirectory) } else { Join-Path $amwcRoot ('validation/runs/ui-' + (Get-Date -Format 'yyyyMMdd-HHmmss-fff')) }
New-Item -ItemType Directory -Path $amwcEvidence -Force | Out-Null
$amwcFixtureExe=Join-Path $amwcRoot 'build/windows/Release/amwc-window-fixture.exe'
$amwcOfficial = & (Join-Path $PSScriptRoot 'test-runtime.ps1') -RuntimeDirectory $RuntimeDirectory
$amwcObsVersion = (Get-Item -LiteralPath (Join-Path $amwcOfficial 'bin/64bit/obs.dll')).VersionInfo.ProductVersion
$amwcRuntime = if ($RuntimeDirectory) { $amwcOfficial } else { Join-Path $amwcRoot ('build/obs-ui/' + $amwcObsVersion) }
$amwcInstalledPlugin = Join-Path $amwcRuntime 'plugins/app-multiwindow-capture/app-multiwindow-capture.dll'
$amwcUiObsDll = Join-Path $amwcRuntime 'bin/64bit/obs.dll'
if (-not (Test-Path -LiteralPath $amwcUiObsDll) -or (Get-Item -LiteralPath $amwcUiObsDll).VersionInfo.ProductVersion -ne $amwcObsVersion) {
    throw "Prepare the matching OBS $amwcObsVersion portable runtime at $amwcRuntime as described in docs/testing.md."
}
$amwcSceneFile=Join-Path $amwcRuntime 'config/obs-studio/basic/scenes/AMWC-Video.json'
if (-not (Test-Path -LiteralPath $amwcSceneFile) -or -not (Test-Path -LiteralPath $amwcInstalledPlugin)) {
    throw "Prepare the dedicated AMWC-Video portable collection and plugin in $amwcRuntime as described in docs/testing.md."
}
$amwcFixtureArgs=if($EnableAudio){@('--audio-test','--ui-metadata','--ui-stress')}else{@('--ui-stress','--no-audio')}
$amwcMonitorFile=Join-Path $amwcEvidence 'ui-fixture-monitor.txt'
# ArgumentList is joined by Start-Process; quote paths to support spaces.
$amwcFixtureArgs+=@('--monitor-output',('"' + $amwcMonitorFile + '"'))
$amwcFixture=Start-Process -FilePath $amwcFixtureExe -ArgumentList $amwcFixtureArgs -WorkingDirectory $amwcRoot -WindowStyle Hidden -PassThru
$amwcObs=$null
$amwcLog=$null
$amwcRows=@()
try {
    Start-Sleep -Milliseconds 1200
    $amwcFixture.Refresh()
    if($amwcFixture.HasExited) { throw 'Fixture exited before validation' }
    $amwcScene=Get-Content -LiteralPath $amwcSceneFile -Raw -Encoding utf8 | ConvertFrom-Json
    foreach($amwcGlobalAudio in @('DesktopAudioDevice1','DesktopAudioDevice2','AuxAudioDevice1','AuxAudioDevice2','AuxAudioDevice3','AuxAudioDevice4')) {
        if($amwcScene.$amwcGlobalAudio -and $amwcScene.$amwcGlobalAudio.id){throw 'Unexpected global audio input in isolated collection'}
    }
    if(($amwcScene.sources | Where-Object { $_.id -notin @('scene','application_multiwindow_capture') }).Count) { throw 'Unexpected source in isolated collection' }
    foreach($amwcSource in $amwcScene.sources) {
        if($amwcSource.id -eq 'application_multiwindow_capture') {
            $amwcSource.settings.path=$amwcFixture.Path
            $amwcSource.settings.title='AMWC UI Stability Root '+$amwcFixture.Id
            $amwcSource.settings.window_class='AMWC.CaptureFixture'
            $amwcSource.settings.monitor=(Get-Content -LiteralPath $amwcMonitorFile -Raw).Trim()
            $amwcSource.settings.reconnect=$true
            $amwcSource.settings | Add-Member -Force -NotePropertyName capture_cursor -NotePropertyValue ([bool]$CaptureCursor)
            $amwcSource.settings | Add-Member -Force -NotePropertyName target_mode -NotePropertyValue $(if($MatchMainWindow){1}else{0})
            $amwcSource.settings | Add-Member -Force -NotePropertyName match_priority -NotePropertyValue 0
            $amwcSource.settings | Add-Member -Force -NotePropertyName capture_method -NotePropertyValue $(if($CompatibilityCapture){1}else{0})
            $amwcSource.settings.audio_enabled=[bool]$EnableAudio
            if($EnableAudio) {
                $amwcSource.settings | Add-Member -Force -NotePropertyName audio_scope -NotePropertyValue 1
                $amwcSource.volume=1.0
            }
            $amwcSource.mixers=if($EnableAudio){1}else{0}
            $amwcSource.muted=-not $EnableAudio
        }
    }
    [IO.File]::WriteAllText($amwcSceneFile,($amwcScene | ConvertTo-Json -Depth 100),[Text.UTF8Encoding]::new($false))
    # OBS coalesces similar diagnostic lines even when their counters change.
    # The observation below requires the official unfiltered logging option.
    $amwcObs=Start-Process -FilePath (Join-Path $amwcRuntime 'bin/64bit/obs64.exe') -ArgumentList '--portable','--multi','--unfiltered_log','--profile','AMWC-Video','--collection','AMWC-Video','--disable-updater','--disable-missing-files-check' -WorkingDirectory (Join-Path $amwcRuntime 'bin/64bit') -WindowStyle Normal -PassThru
    $amwcReady=$false
    Write-Output 'Open this isolated source properties and click "开始详细诊断" within two minutes, then close the properties dialog. Diagnostics are deliberately not restored from settings.'
    $amwcDeadline=(Get-Date).AddSeconds(120)
    do {
        Start-Sleep -Milliseconds 500
        $amwcObs.Refresh()
        if($amwcObs.HasExited) { throw 'OBS exited during startup' }
        $amwcLog=Get-ChildItem -LiteralPath (Join-Path $amwcRuntime 'config/obs-studio/logs') -Filter '*.txt' | Sort-Object LastWriteTime -Descending | Select-Object -First 1
        $amwcReady=$amwcLog -and $amwcObs.MainWindowHandle -ne 0 -and (Select-String -LiteralPath $amwcLog.FullName -Pattern '\[amwc-video\].*ready=[1-9]' -Quiet)
    } until($amwcReady -or (Get-Date) -ge $amwcDeadline)
    if(-not $amwcReady) { throw 'No detailed capture sample within 120 seconds; explicitly start diagnostics in the isolated source properties' }
    if($EnableAudio) {
        $amwcAudioName=($amwcScene.sources | Where-Object {$_.id -eq 'application_multiwindow_capture'} | Select-Object -First 1).name
        & (Join-Path $amwcRoot 'build/windows/Release/amwc-obs-mixer-ui.exe') $amwcObs.Id $amwcAudioName *> (Join-Path $amwcEvidence 'mixer-ui.txt')
        if($LASTEXITCODE -ne 0){throw 'Could not verify standard mixer row through Windows accessibility'}
    }
    Write-Output "Visible OBS and captured images verified: $($amwcObs.MainWindowTitle)"
    for($amwcElapsed=0; $amwcElapsed -le $Seconds; $amwcElapsed+=15) {
        $amwcObs.Refresh(); $amwcFixture.Refresh()
        if($amwcObs.HasExited -or $amwcFixture.HasExited) { throw 'A validation process exited unexpectedly' }
        if(-not $amwcObs.Responding -or $amwcObs.MainWindowHandle -eq 0) {
            & (Join-Path $PSScriptRoot 'collect-obs-hang.ps1') -ProcessId $amwcObs.Id -OutputDirectory (Join-Path $amwcEvidence 'unresponsive-dumps')
            throw 'OBS visible window stopped responding; keep the saved thread dumps'
        }
        # A graphics thread can stop while Qt still processes window messages.
        $amwcProgress=Select-String -LiteralPath $amwcLog.FullName -Pattern '\[amwc-video\].*renders=([0-9]+)' | Select-Object -Last 1
        $amwcRenders=if($amwcProgress){[uint64]$amwcProgress.Matches[0].Groups[1].Value}else{0}
        if($amwcRows.Count -ge 2 -and $amwcRenders -eq $amwcRows[-1].Renders -and $amwcRenders -eq $amwcRows[-2].Renders) {
            & (Join-Path $PSScriptRoot 'collect-obs-hang.ps1') -ProcessId $amwcObs.Id -OutputDirectory (Join-Path $amwcEvidence 'no-render-progress-dumps')
            throw 'OBS source rendering did not advance over two observation intervals; keep the saved thread dumps'
        }
        $amwcRows += [pscustomobject]@{Seconds=$amwcElapsed;Renders=$amwcRenders;PrivateBytes=$amwcObs.PrivateMemorySize64;WorkingSet=$amwcObs.WorkingSet64;Handles=$amwcObs.HandleCount;Threads=$amwcObs.Threads.Count;Responding=$amwcObs.Responding;MainWindowHandle=$amwcObs.MainWindowHandle.ToInt64()}
        $amwcRows | Export-Csv -LiteralPath (Join-Path $amwcEvidence 'sdk-ui-resources.csv') -NoTypeInformation -Encoding utf8
        if($amwcElapsed -lt $Seconds) { Start-Sleep -Seconds 15 }
    }
    $null=$amwcObs.CloseMainWindow()
    if(-not $amwcObs.WaitForExit(15000)) {
        & (Join-Path $PSScriptRoot 'collect-obs-hang.ps1') -ProcessId $amwcObs.Id -OutputDirectory (Join-Path $amwcEvidence 'shutdown-dumps')
        throw 'Normal OBS shutdown did not complete; keep the saved thread dumps'
    }
    if($amwcObs.ExitCode -ne 0) { throw 'OBS exit code nonzero' }
    $amwcSummary=[ordered]@{ObsVersion=$amwcObsVersion;PluginSha256=(Get-FileHash -LiteralPath $amwcInstalledPlugin).Hash;DurationSeconds=$Seconds;CaptureCursor=[bool]$CaptureCursor;CompatibilityCapture=[bool]$CompatibilityCapture;MatchMainWindow=[bool]$MatchMainWindow;Samples=$amwcRows.Count;VisibleWindow=$true;InitialCapture=$true;AllResponding=$true;NormalExit=$true;ExitCode=$amwcObs.ExitCode;AudioTests=$(if($EnableAudio){'GUI source enabled; actual recording tested separately'}else{'NOT RUN'});ResourceVerdict='Observation only; use lifecycle regression for growth verdict';HandlesStart=$amwcRows[0].Handles;HandlesEnd=$amwcRows[-1].Handles;PrivateBytesStart=$amwcRows[0].PrivateBytes;PrivateBytesEnd=$amwcRows[-1].PrivateBytes}
    [IO.File]::WriteAllText((Join-Path $amwcEvidence 'sdk-ui-summary.json'),($amwcSummary | ConvertTo-Json),[Text.UTF8Encoding]::new($false))
    Write-Output "PASS visible OBS, initial capture, $Seconds second observation and normal shutdown; audio enabled=$EnableAudio; resource stability is a separate verdict"
} finally {
    if($amwcObs -and -not $amwcObs.HasExited) { $null=$amwcObs.CloseMainWindow() }
    if(-not $amwcFixture.HasExited) {
        $amwcStop=Start-Process -FilePath $amwcFixtureExe -ArgumentList '--stop',$amwcFixture.Id -WindowStyle Hidden -PassThru
        $null=$amwcStop.WaitForExit(5000)
        if(-not $amwcFixture.WaitForExit(5000)) { Write-Warning 'Fixture has not stopped' }
    }
    if($amwcLog) { Copy-Item -LiteralPath $amwcLog.FullName -Destination (Join-Path $amwcEvidence 'sdk-ui-obs.log') -Force }
}
